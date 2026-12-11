// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include "address_router.h"

#include <liblv/log.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace nic::detail {
namespace {
// Private events_ tags. Process() resumes the indicated step when it is due.
// The target completed BEGIN_REQ and its annotated delay has elapsed.
TLM_DECLARE_EXTENDED_PHASE(TargetCompleted);
// The delay returned by the target for END_RESP has elapsed. Copy its response.
TLM_DECLARE_EXTENDED_PHASE(ResponseReady);
// The fabric transfer has finished. Queue the payload on the receiving side.
TLM_DECLARE_EXTENDED_PHASE(RequestArrived);
TLM_DECLARE_EXTENDED_PHASE(ResponseArrived);

// Advance both ports' next-free timestamps and return the delay from now
// until the whole payload arrives, including the fixed pipeline latency.
[[nodiscard]] sc_time ReservePortsAndGetArrivalDelay(
    const XBarTiming &timing, sc_time &source_free_at, sc_time &dest_free_at,
    unsigned bytes, int latency_cycles, sc_time delay) {
  const auto now = sc_time_stamp();
  auto start = std::max({now + delay, source_free_at, dest_free_at});
  const auto remainder = start.value() % timing.period.value();
  if (remainder)
    start += sc_time::from_value(timing.period.value() - remainder);
  const unsigned width = timing.bytes_per_cycle;
  const unsigned beats = bytes / width + (bytes % width != 0);
  // A control-only message uses one issue slot. Fixed pipeline latency
  // delays delivery but can overlap the following transfer.
  const auto ports_free_at = start + timing.period * std::max(1u, beats);
  source_free_at = ports_free_at;
  dest_free_at = ports_free_at;
  return (start - now) +
         timing.period * (static_cast<uint64_t>(latency_cycles) + beats);
}

unsigned AddressSpan(const AddressRouter::Payload &payload) {
  const auto width = payload.get_streaming_width();
  const auto bytes = payload.get_data_length();
  return width ? std::min(bytes, width) : bytes;
}

// A temporally decoupled caller may arrive ahead of kernel time. Synchronize
// a blocking thread before arbitration so another master can use the port
// while this one is in flight. Out-of-kernel probes use annotated time.
void SynchronizeBlocking(sc_time &delay) {
  if (delay != SC_ZERO_TIME && sc_get_status() == SC_RUNNING &&
      sc_get_current_process_handle().proc_kind() == SC_THREAD_PROC_) {
    wait(delay);
    delay = SC_ZERO_TIME;
  }
}

// This metadata belongs only to this hop. Initiators may retire their buffers
// at upstream completion, while a target can retain its copy beyond END_RESP.
struct DownstreamState : tlm::tlm_extension<DownstreamState> {
  AddressRouter::Payload *original = nullptr;
  tlm::tlm_extension_base *clone() const override { return nullptr; }
  void copy_from(const tlm::tlm_extension_base &) override {}
  void free() override {}  // Embedded in the downstream payload.
};

struct DownstreamCopy : AddressRouter::Payload {
  explicit DownstreamCopy(tlm::tlm_mm_interface *mm)
      : tlm_generic_payload(mm) {}
  ~DownstreamCopy() override { free_all_extensions(); }
  DownstreamState state;
  std::vector<unsigned char> buffers;
  DownstreamCopy *next = nullptr;
};

// A target may retain a copy beyond END_RESP. Only the final release() makes
// its storage available for the next hop, including across nested routers.
class DownstreamCopies : public tlm::tlm_mm_interface {
 public:
  DownstreamCopy *Acquire() {
    auto *copy = available_;
    if (copy)
      available_ = copy->next;
    else
      copy = &slots_.emplace_back(this);
    copy->acquire();
    return copy;
  }

 private:
  void free(AddressRouter::Payload *payload) override {
    auto *copy = static_cast<DownstreamCopy *>(payload);
    copy->free_all_extensions();
    copy->next = available_;
    available_ = copy;
  }

  std::deque<DownstreamCopy> slots_;
  DownstreamCopy *available_ = nullptr;
};

AddressRouter::Payload *CopyManagedRequest(AddressRouter::Payload &original,
                                           uint64_t address,
                                           bool debug = false) {
  static DownstreamCopies copies;
  auto *copy = copies.Acquire();
  const size_t data = original.get_data_ptr() ? original.get_data_length() : 0;
  const size_t enables = !debug && original.get_byte_enable_ptr()
                             ? original.get_byte_enable_length()
                             : 0;
  if (copy->buffers.size() < data + enables)
    copy->buffers.resize(data + enables);
  copy->set_data_ptr(data ? copy->buffers.data() : nullptr);
  copy->set_byte_enable_ptr(enables ? copy->buffers.data() + data : nullptr);
  copy->deep_copy_from(original);
  if (debug) {
    // Only command, address, data length, and data pointer are required for
    // debug transport. Old timed byte-enable arrays may no longer be valid;
    // leaving the destination pointer null prevents deep_copy_from reading
    // them.
    copy->set_byte_enable_length(0);
    copy->set_streaming_width(copy->get_data_length());
  }
  copy->set_dmi_allowed(false);
  copy->set_address(address);
  copy->state.original = &original;
  copy->set_extension(&copy->state);
  return copy;
}

void CopyResponse(AddressRouter::Payload &original,
                  AddressRouter::Payload &copy,
                  bool use_byte_enable_on_read = true) {
  original.update_original_from(copy, use_byte_enable_on_read);
  // No backward callback is legal after downstream completion. Detach the
  // original before retiring it; retained copies need only their own state.
  copy.get_extension<DownstreamState>()->original = nullptr;
  copy.release();
}

uint64_t MapInteger(const sol::table &table, const char *key) {
  sol::object value = table[key];
  if (value.is<double>()) {
    const auto number = value.as<double>();
    if (number >= 0 && number < std::ldexp(1.0, 64) &&
        std::floor(number) == number) {
      return static_cast<uint64_t>(number);
    }
  } else if (value.valid()) {
    sol::state_view lua(table.lua_state());
    sol::table ffi = lua["require"]("ffi");
    if (ffi["istype"]("uint64_t", value).get<bool>()) {
      uint64_t result;
      std::memcpy(&result, value.pointer(), sizeof(result));
      return result;
    }
  }
  LV_FATAL("Memory-map {} must be an unsigned integer or uint64_t cdata", key);
  return 0;
}
}  // namespace

AddressMapEntry sol_lua_get(sol::types<AddressMapEntry>, lua_State *state,
                            int index, sol::stack::record &tracking) {
  sol::table table(state, index);
  tracking.use(1);
  auto entry = lv::generic_parser<AddressMapEntry>(table);
  entry.addr = MapInteger(table, "addr");
  entry.size = MapInteger(table, "size");
  return entry;
}

AddressRouter::AddressRouter(const sc_module_name &name,
                             unsigned int num_masters,
                             const std::vector<AddressMapEntry> &addr_map,
                             std::optional<XBarTiming> timing)
    : sc_module(name),
      from("from"),
      to("to"),
      timing_(timing),
      masters_(num_masters),
      targets_(addr_map.size()),
      events_("events", this, &AddressRouter::Process) {
  if (num_masters == 0 || addr_map.empty()) {
    LV_FATAL("{} requires at least one master and one address region",
             this->name());
  }
  if (timing_ &&
      (timing_->period == SC_ZERO_TIME || timing_->bytes_per_cycle <= 0 ||
       timing_->forward_cycles < 0 || timing_->response_cycles < 0)) {
    LV_FATAL(
        "{}: timing requires positive period and bytes_per_cycle and "
        "non-negative forward_cycles and response_cycles",
        this->name());
  }
  for (size_t i = 0; i < addr_map.size(); ++i) {
    const auto &entry = addr_map[i];
    if (entry.size == 0 ||
        entry.size - 1 > std::numeric_limits<uint64_t>::max() - entry.addr) {
      LV_FATAL("{}: invalid address region {:#x}:{:#x}", this->name(),
               entry.addr, entry.size);
    }
    regions_.push_back({entry, static_cast<int>(i)});
  }
  std::sort(regions_.begin(), regions_.end(),
            [](const Region &a, const Region &b) {
              return a.map.addr < b.map.addr;
            });
  for (size_t i = 1; i < regions_.size(); ++i) {
    const auto &prev = regions_[i - 1].map;
    if (regions_[i].map.addr - prev.addr < prev.size) {
      LV_FATAL("{}: overlapping address regions", this->name());
    }
  }

  if (timing_) {
    SC_METHOD(Arbitrate);
    sensitive << arbitrate_;
    dont_initialize();
  }

  from.register_nb_transport_fw(this, &AddressRouter::Forward);
  from.register_b_transport(this, &AddressRouter::Blocking);
  from.register_transport_dbg(this, &AddressRouter::Debug);
  from.register_get_direct_mem_ptr(this, &AddressRouter::Dmi);
  to.register_nb_transport_bw(this, &AddressRouter::Backward);
  to.register_invalidate_direct_mem_ptr(this, &AddressRouter::Invalidate);
}

sc_time AddressRouter::TransferDelay(Channel &source, Channel &destination,
                                     Direction direction, const Payload &trans,
                                     sc_time delay) {
  const bool request = direction == Direction::Request;
  const bool has_data = request ? trans.is_write() : trans.is_read();
  return ReservePortsAndGetArrivalDelay(
      *timing_, source.send_free, destination.receive_free,
      has_data ? trans.get_data_length() : 0,
      request ? timing_->forward_cycles : timing_->response_cycles, delay);
}

void AddressRouter::QueueTransfer(Channel &source, Transfer &transfer) {
  if (source.tail)
    source.tail->next = &transfer;
  else
    source.head = &transfer;
  source.tail = &transfer;
  ++waiting_;
  arbitrate_.notify(SC_ZERO_TIME);
}

AddressRouter::Access::Access(const Payload &trans)
    : first(trans.get_address()),
      last(first + (AddressSpan(trans) - 1)),
      write(trans.is_write()) {}

// RouteRequest already verified each nonempty span fits in one region.
// Overlapping system addresses therefore always select the same target.
bool AddressRouter::Access::ConflictsWith(const Access &other) const {
  return (write || other.write) && first <= other.last && other.first <= last;
}

sc_time AddressRouter::OrderAnnotatedRequest(const Port &master,
                                             const Payload &payload,
                                             sc_time delay) {
  const auto now = sc_time_stamp();
  const Access access(payload);
  auto arrival = now + delay;
  // A target sees the synchronous calls in issue order, so equal effective
  // arrival times suffice. Only clamp delivery, leaving both channels free.
  for (const auto &prior : annotated_requests_) {
    if (prior.master == &master && access.ConflictsWith(prior.access))
      arrival = std::max(arrival, prior.arrival);
  }

  // Probes can issue repeatedly without advancing kernel time. A later
  // access covering the same bytes can replace the older dependency.
  auto obsolete = [&](const AnnotatedRequest &prior) {
    const auto next_issue =
        std::min(prior.master->read.send_free, prior.master->write.send_free);
    if (prior.arrival <= std::max(now, next_issue)) return true;
    return prior.master == &master && (access.write || !prior.access.write) &&
           access.first <= prior.access.first &&
           prior.access.last <= access.last && prior.arrival <= arrival;
  };
  annotated_requests_.erase(std::remove_if(annotated_requests_.begin(),
                                           annotated_requests_.end(), obsolete),
                            annotated_requests_.end());
  if (arrival > now) annotated_requests_.push_back({&master, access, arrival});
  return arrival - now;
}

void AddressRouter::Port::TrackRequest(Transfer &request) {
  request.prev_request = last_request;
  if (last_request) last_request->next_request = &request;
  last_request = &request;
}

// Check at delivery: independent channels can still carry the two transfers
// concurrently. Only their presentation order at the target is constrained.
bool AddressRouter::DeferIfDependent(Transfer &request) {
  if (!request.prev_request) return false;
  const Access access(*request.payload);
  for (auto *older = request.prev_request; older; older = older->prev_request) {
    if (older->destination == request.destination &&
        access.ConflictsWith(Access(*older->payload))) {
      request.predecessor = older;
      return true;
    }
  }
  return false;
}

void AddressRouter::RetireRequest(Port &master, Transfer &request) {
  auto *next = request.next_request;
  if (request.prev_request) request.prev_request->next_request = next;
  if (next)
    next->prev_request = request.prev_request;
  else
    master.last_request = request.prev_request;
  request.prev_request = request.next_request = nullptr;
  for (auto *later = next; later; later = later->next_request) {
    if (later->predecessor != &request) continue;
    later->predecessor = nullptr;
    if (later->granted)
      later->granted->notify(SC_ZERO_TIME);
    else
      events_.notify(*later->payload, RequestArrived, SC_ZERO_TIME);
  }
}

void AddressRouter::Arbitrate() {
  if (!waiting_) return;
  const auto now = sc_time_stamp();
  const auto off_edge = now.value() % timing_->period.value();
  if (off_edge) {
    arbitrate_.notify(sc_time::from_value(timing_->period.value() - off_edge));
    return;
  }
  auto next = sc_max_time();
  for (auto channel : {&Port::read, &Port::write}) {
    GrantReady(masters_, targets_, Direction::Request, channel, next);
    GrantReady(targets_, masters_, Direction::Response, channel, next);
  }
  if (waiting_ && next != sc_max_time()) arbitrate_.notify(next - now);
}

void AddressRouter::GrantReady(std::vector<Port> &sources,
                               std::vector<Port> &destinations,
                               Direction direction, Channel Port::*channel,
                               sc_time &next) {
  const auto now = sc_time_stamp();
  for (size_t d = 0; d < destinations.size(); ++d) {
    // A pending socket handshake wakes the arbiter when it ends.
    if (destinations[d].active) continue;
    auto &dest = destinations[d].*channel;
    for (size_t i = 0; i < sources.size(); ++i) {
      const auto index = (dest.next_source + i) % sources.size();
      auto &src = sources[index].*channel;
      auto *head = src.head;
      if (!head || head->destination != d) continue;
      const auto ready = std::max(src.send_free, dest.receive_free);
      if (ready > now) {
        next = std::min(next, ready);
        continue;
      }
      src.head = head->next;
      if (!src.head) src.tail = nullptr;
      head->next = nullptr;
      --waiting_;
      dest.next_source = (index + 1) % sources.size();
      head->arrival_delay =
          TransferDelay(src, dest, direction, *head->payload, SC_ZERO_TIME);
      // The next FIFO head may target an output already visited on this edge.
      next = std::min(next, src.send_free);
      if (head->granted)
        head->granted->notify(SC_ZERO_TIME);
      else
        events_.notify(*head->payload,
                       direction == Direction::Request
                           ? tlm::tlm_phase(RequestArrived)
                           : tlm::tlm_phase(ResponseArrived),
                       head->arrival_delay);
      break;
    }
  }
}

void AddressRouter::BlockingTransfer(Port &source,
                                     std::vector<Port> &destinations,
                                     size_t dest, Direction direction,
                                     Payload &payload, sc_time &delay) {
  auto &channel = source.channel(payload);
  // Synchronous probes outside a simulation thread can only annotate time.
  if (sc_get_status() != SC_RUNNING ||
      sc_get_current_process_handle().proc_kind() != SC_THREAD_PROC_) {
    delay = TransferDelay(channel, destinations[dest].channel(payload),
                          direction, payload, delay);
    if (direction == Direction::Request)
      delay = OrderAnnotatedRequest(source, payload, delay);
    return;
  }
  SynchronizeBlocking(delay);
  sc_event granted;
  Transfer transfer{&payload, dest, nullptr, &granted, SC_ZERO_TIME};
  const bool request = direction == Direction::Request;
  if (request) source.TrackRequest(transfer);
  QueueTransfer(channel, transfer);
  try {
    wait(granted);
    if (request) {
      if (transfer.arrival_delay != SC_ZERO_TIME) wait(transfer.arrival_delay);
      while (DeferIfDependent(transfer)) wait(granted);
      RetireRequest(source, transfer);
      delay = SC_ZERO_TIME;
      return;
    }
  } catch (...) {
    if (request) RetireRequest(source, transfer);
    throw;
  }
  delay = transfer.arrival_delay;
}

void AddressRouter::end_of_elaboration() {
  if (from.size() != masters_.size() || to.size() != targets_.size()) {
    LV_FATAL(
        "{}: expected {} master bindings and {} target bindings, got {} "
        "and {} (targets must follow address-map order)",
        name(), masters_.size(), targets_.size(), from.size(), to.size());
  }
}

const AddressRouter::Region *AddressRouter::Route(const Payload &trans,
                                                  bool debug) const {
  const auto addr = trans.get_address();
  auto it = std::upper_bound(regions_.begin(), regions_.end(), addr,
                             [](uint64_t address, const Region &region) {
                               return address < region.map.addr;
                             });
  if (it == regions_.begin()) return nullptr;
  --it;
  const auto offset = addr - it->map.addr;
  // Streaming transfers touch only one streaming window. Subtraction avoids
  // overflow even for maps whose last byte is UINT64_MAX.
  const auto length = debug ? trans.get_data_length() : AddressSpan(trans);
  if (length == 0 || offset >= it->map.size || length > it->map.size - offset) {
    return nullptr;
  }
  return &*it;
}

const AddressRouter::Region *AddressRouter::RouteRequest(Payload &trans) const {
  const auto *region = Route(trans, false);
  if (!region) {
    trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
  } else if (trans.get_byte_enable_ptr() &&
             trans.get_byte_enable_length() == 0) {
    // A non-null, empty mask is malformed. Copying zero bytes would turn it
    // into a null mask and enable every byte at the target.
    trans.set_response_status(tlm::TLM_BYTE_ENABLE_ERROR_RESPONSE);
  } else {
    return region;
  }
  trans.set_dmi_allowed(false);
  return nullptr;
}

tlm::tlm_sync_enum AddressRouter::Forward(int master, Payload &trans,
                                          tlm::tlm_phase &phase,
                                          sc_time &delay) {
  if (phase == tlm::BEGIN_REQ) {
    const auto *region = RouteRequest(trans);
    const auto address = trans.get_address();
    Transaction state{master, region ? region->target : -1, address};
    if (region && region->map.subtract_start_addr) {
      state.local_address -= region->map.addr;
    }
    if (!transactions_.emplace(&trans, state).second) {
      LV_FATAL("{}: payload reused before transaction completion", name());
    }
    trans.acquire();
    events_.notify(trans, phase, delay);
    return tlm::TLM_ACCEPTED;
  }
  if (phase == tlm::END_RESP) {
    events_.notify(trans, phase, delay);
    return tlm::TLM_COMPLETED;
  }
  LV_FATAL("{}: illegal forward phase", name());
  return tlm::TLM_COMPLETED;
}

tlm::tlm_sync_enum AddressRouter::Backward(int target, Payload &trans,
                                           tlm::tlm_phase &phase,
                                           sc_time &delay) {
  const auto *reference = trans.get_extension<DownstreamState>();
  if (!reference || !reference->original ||
      (phase != tlm::END_REQ && phase != tlm::BEGIN_RESP)) {
    LV_FATAL("{}: illegal backward phase or payload", name());
  }
  const auto &state = transactions_.at(reference->original);
  if (state.target != target || state.downstream != &trans) {
    LV_FATAL("{}: illegal backward phase or target", name());
  }
  events_.notify(*reference->original, phase, delay);
  return tlm::TLM_ACCEPTED;
}

void AddressRouter::Process(Payload &trans, const tlm::tlm_phase &phase) {
  auto &state = transactions_.at(&trans);
  if (phase == tlm::BEGIN_REQ) {
    // Acknowledge asynchronously: existing TlmSource registers its pending
    // request only after nb_transport_fw returns.
    tlm::tlm_phase end = tlm::END_REQ;
    sc_time delay = SC_ZERO_TIME;
    from[state.master]->nb_transport_bw(trans, end, delay);
    if (state.target < 0) {
      QueueResponse(trans);
    } else if (timing_) {
      state.transfer.payload = &trans;
      state.transfer.destination = state.target;
      auto &master = masters_[state.master];
      master.TrackRequest(state.transfer);
      QueueTransfer(master.channel(trans), state.transfer);
    } else {
      QueueRequest(trans);
    }
  } else if (phase == RequestArrived) {
    if (!DeferIfDependent(state.transfer)) QueueRequest(trans);
  } else if (phase == tlm::END_REQ) {
    EndRequest(trans);
  } else if (phase == tlm::BEGIN_RESP || phase == TargetCompleted) {
    EndRequest(trans);
    sc_time delay = SC_ZERO_TIME;
    if (phase == tlm::BEGIN_RESP) {
      tlm::tlm_phase end = tlm::END_RESP;
      to[state.target]->nb_transport_fw(*state.downstream, end, delay);
    }
    // Buffer the response here, retaining the payload until the upstream
    // handshake ends. A slow master need not hold a target's response channel.
    if (delay == SC_ZERO_TIME) {
      CompleteTarget(trans);
    } else {
      events_.notify(trans, ResponseReady, delay);
    }
  } else if (phase == ResponseReady) {
    CompleteTarget(trans);
  } else if (phase == ResponseArrived) {
    QueueResponse(trans);
  } else if (phase == tlm::END_RESP) {
    const int master = state.master;
    masters_[master].active = nullptr;
    transactions_.erase(&trans);
    trans.release();
    StartResponse(master);
    if (waiting_) arbitrate_.notify(SC_ZERO_TIME);
  }
}

void AddressRouter::QueueRequest(Payload &trans) {
  const int target = transactions_.at(&trans).target;
  targets_[target].pending.push_back(&trans);
  StartRequest(target);
}

void AddressRouter::StartRequest(int target) {
  auto &port = targets_[target];
  if (port.active || port.pending.empty()) return;
  auto *trans = port.pending.front();
  port.pending.pop_front();
  port.active = trans;
  auto &state = transactions_.at(trans);
  state.downstream = CopyManagedRequest(*trans, state.local_address);
  tlm::tlm_phase phase = tlm::BEGIN_REQ;
  sc_time delay = SC_ZERO_TIME;
  const auto status =
      to[target]->nb_transport_fw(*state.downstream, phase, delay);
  if (timing_) RetireRequest(masters_[state.master], state.transfer);
  if (status == tlm::TLM_COMPLETED) {
    events_.notify(*trans, TargetCompleted, delay);
  } else if (status == tlm::TLM_UPDATED) {
    if (phase != tlm::END_REQ && phase != tlm::BEGIN_RESP) {
      LV_FATAL("{}: illegal target phase update", name());
    }
    events_.notify(*trans, phase, delay);
  }
}

void AddressRouter::EndRequest(Payload &trans) {
  auto &state = transactions_.at(&trans);
  if (state.request_ended) return;
  state.request_ended = true;
  targets_[state.target].active = nullptr;
  StartRequest(state.target);
  if (waiting_) arbitrate_.notify(SC_ZERO_TIME);
}

void AddressRouter::CompleteTarget(Payload &trans) {
  auto &state = transactions_.at(&trans);
  CopyResponse(trans, *state.downstream);
  state.downstream = nullptr;
  if (timing_) {
    trans.set_dmi_allowed(false);
    state.transfer.destination = state.master;
    QueueTransfer(targets_[state.target].channel(trans), state.transfer);
  } else {
    QueueResponse(trans);
  }
}

void AddressRouter::QueueResponse(Payload &trans) {
  const int master = transactions_.at(&trans).master;
  masters_[master].pending.push_back(&trans);
  StartResponse(master);
}

void AddressRouter::StartResponse(int master) {
  auto &port = masters_[master];
  if (port.active || port.pending.empty()) return;
  auto *trans = port.pending.front();
  port.pending.pop_front();
  port.active = trans;
  tlm::tlm_phase phase = tlm::BEGIN_RESP;
  sc_time delay = SC_ZERO_TIME;
  const auto status = from[master]->nb_transport_bw(*trans, phase, delay);
  if (status == tlm::TLM_COMPLETED ||
      (status == tlm::TLM_UPDATED && phase == tlm::END_RESP)) {
    events_.notify(*trans, tlm::END_RESP, delay);
  } else if (status != tlm::TLM_ACCEPTED) {
    LV_FATAL("{}: illegal initiator response update", name());
  }
}

void AddressRouter::Blocking(int master, Payload &trans, sc_time &delay) {
  trans.set_dmi_allowed(false);
  const auto *region = RouteRequest(trans);
  if (!region) return;
  const auto address = trans.get_address() -
                       (region->map.subtract_start_addr ? region->map.addr : 0);
  if (timing_) {
    BlockingTransfer(masters_[master], targets_, region->target,
                     Direction::Request, trans, delay);
    SynchronizeBlocking(delay);
  }
  auto *copy = CopyManagedRequest(trans, address);
  to[region->target]->b_transport(*copy, delay);
  CopyResponse(trans, *copy);
  if (timing_) {
    BlockingTransfer(targets_[region->target], masters_, master,
                     Direction::Response, trans, delay);
    trans.set_dmi_allowed(false);
  }
}

unsigned int AddressRouter::Debug(int, Payload &trans) {
  const auto *region = Route(trans, true);
  if (!region) {
    trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
    trans.set_dmi_allowed(false);
    return 0;
  }
  const auto address = trans.get_address() -
                       (region->map.subtract_start_addr ? region->map.addr : 0);
  auto *copy = CopyManagedRequest(trans, address, true);
  const auto result = to[region->target]->transport_dbg(*copy);
  CopyResponse(trans, *copy, false);
  if (timing_) trans.set_dmi_allowed(false);
  return result;
}

bool AddressRouter::Dmi(int, Payload &trans, tlm::tlm_dmi &dmi) {
  trans.set_dmi_allowed(false);
  if (timing_) {
    dmi.init();
    return false;
  }
  // A DMI query describes an address, not a transfer. Its data length may be 0.
  const auto address = trans.get_address();
  const Region *region = nullptr;
  for (const auto &candidate : regions_) {
    if (address >= candidate.map.addr &&
        address - candidate.map.addr < candidate.map.size) {
      region = &candidate;
      break;
    }
  }
  if (!region) return false;
  const auto offset = region->map.subtract_start_addr ? region->map.addr : 0;
  const auto first = region->map.addr - offset;
  const auto last = first + region->map.size - 1;
  trans.set_address(address - offset);
  const bool granted = to[region->target]->get_direct_mem_ptr(trans, dmi);
  trans.set_address(address);
  const auto start = std::max<uint64_t>(first, dmi.get_start_address());
  const auto finish = std::min<uint64_t>(last, dmi.get_end_address());
  if (start > finish || address - offset < start || address - offset > finish) {
    trans.set_dmi_allowed(false);
    return false;
  }
  if (granted) {
    if (!dmi.get_dmi_ptr()) {
      trans.set_dmi_allowed(false);
      return false;
    }
    // The pointer denotes the first byte of the grant, which clipping can move.
    dmi.set_dmi_ptr(dmi.get_dmi_ptr() + start - dmi.get_start_address());
  }
  dmi.set_start_address(start + offset);
  dmi.set_end_address(finish + offset);
  trans.set_dmi_allowed(granted);
  return granted;
}

void AddressRouter::Invalidate(int target, sc_dt::uint64 start,
                               sc_dt::uint64 end) {
  if (start > end) return;
  for (const auto &region : regions_) {
    if (region.target != target) continue;
    const auto offset = region.map.subtract_start_addr ? region.map.addr : 0;
    const auto first = region.map.addr - offset;
    const auto last = first + region.map.size - 1;
    const auto clipped_start = std::max<uint64_t>(first, start);
    const auto clipped_end = std::min<uint64_t>(last, end);
    if (clipped_start > clipped_end) continue;
    // Grants are not tracked per master: conservatively notify every master.
    for (unsigned master = 0; master < from.size(); ++master) {
      from[master]->invalidate_direct_mem_ptr(clipped_start + offset,
                                              clipped_end + offset);
    }
  }
}

}  // namespace nic::detail
