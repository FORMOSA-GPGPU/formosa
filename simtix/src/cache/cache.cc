// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include "cache.h"

#include <liblv/binding.h>
#include <liblv/output.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>

#include "tlm_extensions/atomic_extension.h"

namespace {

/**
 * @brief Copy a 32-bit scalar out of byte storage.
 *
 * @param data Source storage with at least four readable bytes.
 * @return Value copied from `data`.
 */
uint32_t LoadU32(const uint8_t *data) {
  uint32_t value = 0;
  std::memcpy(&value, data, sizeof(value));
  return value;
}

/**
 * @brief Copy a 64-bit scalar out of byte storage.
 *
 * @param data Source storage with at least eight readable bytes.
 * @return Value copied from `data`.
 */
uint64_t LoadU64(const uint8_t *data) {
  uint64_t value = 0;
  std::memcpy(&value, data, sizeof(value));
  return value;
}

/**
 * @brief Copy a 32-bit scalar into byte storage.
 *
 * @param data Destination storage with at least four writable bytes.
 * @param value Value to store.
 */
void StoreU32(uint8_t *data, uint32_t value) {
  std::memcpy(data, &value, sizeof(value));
}

/**
 * @brief Copy a 64-bit scalar into byte storage.
 *
 * @param data Destination storage with at least eight writable bytes.
 * @param value Value to store.
 */
void StoreU64(uint8_t *data, uint64_t value) {
  std::memcpy(data, &value, sizeof(value));
}

constexpr uint64_t kDefaultWatchdogCycles = 1000000;

bool EnvTruthy(const char *name) {
  const char *value = std::getenv(name);
  if (value == nullptr || value[0] == '\0') {
    return false;
  }
  std::string_view view(value);
  return view != "0" && view != "false" && view != "FALSE" && view != "off" &&
         view != "OFF";
}

uint64_t ParseWatchdogCycles() {
  const char *value = std::getenv("SIMTIX_CACHE_WATCHDOG_CYCLES");
  if (value == nullptr || value[0] == '\0') {
    return kDefaultWatchdogCycles;
  }

  char *end = nullptr;
  const unsigned long long parsed = std::strtoull(value, &end, 10);
  if (end == value || parsed == 0) {
    return kDefaultWatchdogCycles;
  }
  return static_cast<uint64_t>(parsed);
}

bool WatchdogFilterMatches(const char *module_name) {
  const char *filter = std::getenv("SIMTIX_CACHE_WATCHDOG_FILTER");
  if (filter == nullptr || filter[0] == '\0') {
    return true;
  }
  return module_name != nullptr &&
         std::string_view(module_name).find(filter) != std::string_view::npos;
}

/**
 * @brief Compute the result of a 32-bit atomic memory operation.
 *
 * @param op Atomic operation selected by the request extension.
 * @param old_value Value read from the cache line.
 * @param operand Operand carried by the atomic request.
 * @return New value to write back to the cache line.
 */
uint32_t ApplyAtomicOp32(simtix::AtomicExtension::Op op, uint32_t old_value,
                         uint32_t operand, uint64_t compare_value) {
  switch (op) {
    case simtix::AtomicExtension::Op::kSwap:
      return operand;
    case simtix::AtomicExtension::Op::kAdd:
      return old_value + operand;
    case simtix::AtomicExtension::Op::kXor:
      return old_value ^ operand;
    case simtix::AtomicExtension::Op::kAnd:
      return old_value & operand;
    case simtix::AtomicExtension::Op::kOr:
      return old_value | operand;
    case simtix::AtomicExtension::Op::kMin:
      return static_cast<uint32_t>(std::min(static_cast<int32_t>(old_value),
                                            static_cast<int32_t>(operand)));
    case simtix::AtomicExtension::Op::kMax:
      return static_cast<uint32_t>(std::max(static_cast<int32_t>(old_value),
                                            static_cast<int32_t>(operand)));
    case simtix::AtomicExtension::Op::kMinU:
      return std::min(old_value, operand);
    case simtix::AtomicExtension::Op::kMaxU:
      return std::max(old_value, operand);
    case simtix::AtomicExtension::Op::kCompareSwap:
      return old_value == static_cast<uint32_t>(compare_value) ? operand
                                                               : old_value;
  }
  return old_value;
}

/**
 * @brief Compute the result of a 64-bit atomic memory operation.
 *
 * @param op Atomic operation selected by the request extension.
 * @param old_value Value read from the cache line.
 * @param operand Operand carried by the atomic request.
 * @return New value to write back to the cache line.
 */
uint64_t ApplyAtomicOp64(simtix::AtomicExtension::Op op, uint64_t old_value,
                         uint64_t operand, uint64_t compare_value) {
  switch (op) {
    case simtix::AtomicExtension::Op::kSwap:
      return operand;
    case simtix::AtomicExtension::Op::kAdd:
      return old_value + operand;
    case simtix::AtomicExtension::Op::kXor:
      return old_value ^ operand;
    case simtix::AtomicExtension::Op::kAnd:
      return old_value & operand;
    case simtix::AtomicExtension::Op::kOr:
      return old_value | operand;
    case simtix::AtomicExtension::Op::kMin:
      return static_cast<uint64_t>(std::min(static_cast<int64_t>(old_value),
                                            static_cast<int64_t>(operand)));
    case simtix::AtomicExtension::Op::kMax:
      return static_cast<uint64_t>(std::max(static_cast<int64_t>(old_value),
                                            static_cast<int64_t>(operand)));
    case simtix::AtomicExtension::Op::kMinU:
      return std::min(old_value, operand);
    case simtix::AtomicExtension::Op::kMaxU:
      return std::max(old_value, operand);
    case simtix::AtomicExtension::Op::kCompareSwap:
      return old_value == compare_value ? operand : old_value;
  }
  return old_value;
}

}  // namespace

namespace simtix::cache {

namespace {

/**
 * @brief Upper bound on the packets one cache holds at once.
 *
 * Sums the capacity of every holder between packet acquire and release. A
 * packet that moves through several holders is counted in the one that bounds
 * it. Update this sum when a new holder of `Packet *` is added.
 *
 * @param p Cache parameters.
 * @return Packet count that the pool reserves at construction.
 */
size_t MaxLivePackets(const Param &p) {
  const size_t queue = p.pipeline_queue_size;
  // Core-request packets, from acceptance to the core response.
  // Core request, tag response, replay, bypass request and core response.
  const size_t core_queues = 5 * queue;
  // Requests holding a memory response slot, up to the response queue size.
  const size_t memory_responses = p.mshr_entries + queue;
  const size_t mshr_targets = p.mshr_entries * p.mshr_subentries;
  // Atomic sequencer and atomic write latch.
  const size_t atomic_holders = 2;
  // Cache-owned packets.
  const size_t refills = p.mshr_entries;
  // Write-buffer input queue and entries, dirty victims included.
  const size_t write_buffer = queue + p.write_buffer_entries;
  return core_queues + memory_responses + mshr_targets + atomic_holders +
         refills + write_buffer;
}

}  // namespace

Cache::Cache(const sc_module_name &name, const Param &p)
    : sc_module(name),
      config_(p),
      non_cacheable_regions_(p.non_cacheable_regions),
      sink_("sink",
            [this](tlm::tlm_generic_payload &trans) {
              return AcceptCoreRequestDbg(trans);
            }),
      source_("source"),
      stats_(name),
      packet_pool_(MaxLivePackets(p)),
      mem_payload_pool_(p.block_size_bytes),
      tag_array_(p),
      data_array_(p),
      mshr_file_("mshr_file", p, *this),
      write_buffer_("write_buffer", p, *this),
      core_req_queue_("core_req_queue", config_.pipeline_queue_size),
      core_resp_queue_("core_resp_queue", config_.pipeline_queue_size),
      cmd_channel_("cmd_channel", config_.pipeline_queue_size,
                   config_.pipeline_queue_size),
      tag_array_resp_queue_("tag_array_resp_queue",
                            config_.pipeline_queue_size),
      mshr_file_mem_req_queue_("mshr_file_mem_req_queue",
                               config_.pipeline_queue_size),
      mshr_file_refill_notify_queue_("mshr_file_refill_notify_queue",
                                     config_.pipeline_queue_size),
      mshr_file_replay_queue_("mshr_file_replay_queue",
                              config_.pipeline_queue_size),
      write_buffer_mem_req_queue_("write_buffer_mem_req_queue",
                                  config_.pipeline_queue_size),
      write_buffer_mem_req_out_queue_("write_buffer_mem_req_out_queue",
                                      config_.pipeline_queue_size),
      write_buffer_mem_resp_queue_("write_buffer_mem_resp_queue",
                                   config_.pipeline_queue_size),
      bypass_req_queue_("bypass_req_queue", config_.pipeline_queue_size),
      mem_resp_queue_("mem_resp_queue",
                      config_.mshr_entries + config_.pipeline_queue_size) {
  for (const auto &region : non_cacheable_regions_) {
    if (region.size == 0) {
      continue;
    }
    if (region.addr % config_.block_size_bytes != 0 ||
        region.size % config_.block_size_bytes != 0 ||
        region.size - 1 > std::numeric_limits<uint64_t>::max() - region.addr) {
      LV_FATAL(
          "Cache {}: non-cacheable region must contain whole cache "
          "lines without address overflow: addr={:#x}, size={}, "
          "block_size={}",
          this->name(), region.addr, region.size, config_.block_size_bytes);
    }
  }
  if (ReservesVictimEntries() && config_.write_buffer_entries < 2) {
    LV_FATAL(
        "Cache {}: a write-back cache needs at least two write buffer "
        "entries, since a dirty-victim reservation never takes the last one: "
        "write_buffer_entries={}",
        this->name(), config_.write_buffer_entries);
  }
  if (config_.atomic_linearization &&
      (config_.write_hit_policy != WriteHitPolicy::kWriteBack ||
       config_.write_miss_policy != WriteMissPolicy::kWriteAllocate)) {
    lv::Fatal(
        "Cache atomic_linearization currently requires WriteBack and "
        "WriteAllocate policies\n");
  }

  // Bind submodules to the cache-owned FIFOs before the first clock edge.
  mshr_file_.clock.bind(clock);
  mshr_file_.mshr_mem_req.bind(mshr_file_mem_req_queue_);
  mshr_file_.mshr_refill_notify.bind(mshr_file_refill_notify_queue_);
  mshr_file_.mshr_replay.bind(mshr_file_replay_queue_);
  write_buffer_.clock.bind(clock);
  write_buffer_.write_buffer_in.bind(write_buffer_mem_req_queue_);
  write_buffer_.mem_req_out.bind(write_buffer_mem_req_out_queue_);
  write_buffer_.mem_resp_in.bind(write_buffer_mem_resp_queue_);

  SC_METHOD(Tick);
  sensitive << clock.pos();
  dont_initialize();

  deadlock_watchdog_.enabled =
      EnvTruthy("SIMTIX_CACHE_WATCHDOG") && WatchdogFilterMatches(this->name());
  deadlock_watchdog_.fatal = EnvTruthy("SIMTIX_CACHE_WATCHDOG_FATAL");
  deadlock_watchdog_.threshold_cycles = ParseWatchdogCycles();
  deadlock_watchdog_.last_snapshot = MakeWatchdogSnapshot();
}

void Cache::Tick() {
  BeginDeadlockWatchdogTick();
  // Output stage
  SendCoreResponse();
  SendMemRequest();
  // Data Array stage
  AccessDataArrayStage();
  // A command must observe every earlier queue write, so it runs before the tag
  // stage adds this tick's packet.
  AdvanceCommandSequencer();
  // Tag Array stage
  AccessTagArrayStage();
  // Accept input
  AcceptCommand();
  AcceptCoreRequest();
  AcceptMemResponse();
  CheckDeadlockWatchdog();
  RecordActivity();
}

/**
 * @brief Check whether a core payload targets a non-cacheable region.
 *
 * @param payload Core-side TLM payload to inspect.
 * Regions contain whole lines and accepted requests cannot cross a line,
 * so the starting address determines cacheability for the entire payload.
 * @return true when the payload targets a configured non-cacheable region.
 */
bool Cache::IsNonCacheableRequest(
    const tlm::tlm_generic_payload &payload) const {
  const uint64_t address = payload.get_address();
  for (const auto &region : non_cacheable_regions_) {
    if (region.size == 0) {
      continue;
    }
    if (address >= region.addr && address - region.addr < region.size) {
      return true;
    }
  }
  return false;
}

/**
 * @brief Check whether a payload carries an atomic-operation extension.
 *
 * @param payload Core-side TLM payload to inspect.
 * @return true when an AtomicExtension is attached.
 */
bool Cache::IsAtomicRequest(const tlm::tlm_generic_payload &payload) const {
  simtix::AtomicExtension *ext = nullptr;
  payload.get_extension(ext);
  return ext != nullptr;
}

/**
 * @brief Validate the payload shape supported by the atomic sequencer.
 *
 * @param payload Atomic core-side TLM payload to validate.
 * @return true for supported 32-bit or 64-bit atomic read-modify-write
 * requests.
 */
bool Cache::IsValidAtomicRequest(
    const tlm::tlm_generic_payload &payload) const {
  const unsigned int length = payload.get_data_length();
  return payload.is_read() && payload.get_data_ptr() != nullptr &&
         payload.get_byte_enable_ptr() == nullptr &&
         (length == sizeof(uint32_t) || length == sizeof(uint64_t));
}

/**
 * @brief Allocate and classify a packet for a validated core request.
 *
 * @param payload Borrowed core-side TLM payload.
 * @return Packet with atomic metadata and cached/bypass routing initialized.
 */
Packet *Cache::AllocateCoreRequestPacket(tlm::tlm_generic_payload *payload) {
  auto *packet = packet_pool_.Acquire(payload);
  assert(packet != nullptr);
  packet->is_atomic = IsAtomicRequest(*payload);
  packet->is_non_cacheable = IsNonCacheableRequest(*payload);
  packet->type = (packet->is_non_cacheable ||
                  (packet->is_atomic && !config_.atomic_linearization))
                     ? PacketType::kBypassCoreReq
                     : PacketType::kCoreReq;
  return packet;
}

/**
 * @brief Forward a core-side debug transaction to the memory side.
 *
 * @param trans Core-side TLM payload received through the sink debug
 * transport.
 * @return Number of bytes transferred by the memory-side debug transport.
 */
unsigned int Cache::AcceptCoreRequestDbg(tlm::tlm_generic_payload &trans) {
  return source_.PutRequestDbg(trans);
}

void Cache::AcceptCoreRequest() {
  if (cmd_sequencer_.IsBusy()) {
    if (sink_.req_port->num_available() > 0) {
      MarkBlockReason("command_busy", false);
    }
    return;
  }
  if (sink_.req_port->num_available() <= 0) {
    // No request to accept, do nothing
    return;
  }
  if (!core_req_queue_.nb_can_put()) {
    MarkBlockReason("core_req_full", false);
    // No request to accept or core request queue is full, do nothing
    return;
  }

  // Accept a core request
  tlm::tlm_generic_payload *trans = nullptr;
  bool success = sink_.req_port->nb_read(trans);
  assert(success);
  assert(trans != nullptr);

  // Both cached accesses and escape hazards operate on a single cache line.
  // Validate before allocating a packet or allowing any memory side effects.
  const uint64_t address = trans->get_address();
  const size_t length = trans->get_data_length();
  if (length == 0 ||
      length > config_.block_size_bytes - address % config_.block_size_bytes ||
      length - 1 > std::numeric_limits<uint64_t>::max() - address) {
    LV_FATAL(
        "Cache {}: core request has zero length, crosses a cache line, or "
        "overflows the address range: addr={:#x}, length={}, block_size={}",
        name(), address, length, config_.block_size_bytes);
  }

  auto *packet = AllocateCoreRequestPacket(trans);

  // Count every accepted upstream demand request once in both the operation
  // and cache-routing breakdowns. Replays and cache-owned traffic never enter
  // through this path.
  if (packet->is_atomic) {
    stats_.total_atomics++;
  } else if (packet->is_write()) {
    stats_.total_writes++;
  } else {
    stats_.total_reads++;
  }

  if (packet->type == PacketType::kCoreReq) {
    stats_.total_cacheable_requests++;
  } else {
    assert(packet->type == PacketType::kBypassCoreReq);
    stats_.total_non_cacheable_requests++;
  }

  // Enqueue the packet to core request queue
  success = core_req_queue_.nb_put(packet);
  assert(success);
  MarkProgress("core_accept");
  LogPacketTraceEvent(cache_log::Category::kStage, "core_accept", "accepted",
                      "core_req_queue", packet);
}

/**
 * @brief Reject invalid responses for cache-owned memory transactions.
 *
 * Cache-owned reads and writes have no architectural error-return path. A
 * failed refill must not install its response buffer, and failed write-through
 * or victim writes must not silently lose data. Bypass requests retain explicit
 * TLM errors for the core, but an incomplete response is always a downstream
 * protocol violation.
 *
 * @param packet Inflight packet associated with the memory response.
 * @param transaction Completed downstream TLM transaction.
 */
void Cache::ValidateMemoryResponseOrFatal(
    const Packet *packet, const tlm::tlm_generic_payload *transaction) const {
  assert(packet != nullptr);
  assert(transaction != nullptr);
  assert(packet->GetTlmGp() == transaction);

  const tlm::tlm_response_status status = transaction->get_response_status();
  const bool is_bypass = packet->type == PacketType::kBypassCoreReq;
  if ((is_bypass && status != tlm::TLM_INCOMPLETE_RESPONSE) ||
      (!is_bypass && status == tlm::TLM_OK_RESPONSE)) {
    return;
  }

  const char *packet_type = cache_log::PacketTypeName(packet->type);
  const char *command = cache_log::PacketCommandName(packet);
  const std::string response = transaction->get_response_string();
  if (packet->mshr_id.has_value()) {
    lv::Fatal(
        "Cache '{}' received invalid memory response: packet={} type={} "
        "command={} address={:#x} size={} status={} ({}) mshr={}:{}\n",
        name(), packet->unique_id, packet_type, command,
        transaction->get_address(), transaction->get_data_length(),
        static_cast<int>(status), response, packet->mshr_id->index,
        packet->mshr_id->generation);
  }

  lv::Fatal(
      "Cache '{}' received invalid memory response: packet={} type={} "
      "command={} address={:#x} size={} status={} ({}) mshr=none\n",
      name(), packet->unique_id, packet_type, command,
      transaction->get_address(), transaction->get_data_length(),
      static_cast<int>(status), response);
}

void Cache::AcceptMemResponse() {
  if (source_.resp_port->num_available() <= 0) {
    if (!mem_inflight_packets_.empty()) {
      MarkBlockReason("memory_resp_wait", true);
    }
    // No response to accept, do nothing
    return;
  }

  tlm::tlm_generic_payload *peek_trans = nullptr;
  bool success = source_.peek_resp_port->nb_peek(peek_trans);
  assert(success);
  assert(peek_trans != nullptr);

  const auto peek_inflight = mem_inflight_packets_.find(peek_trans);
  assert(peek_inflight != mem_inflight_packets_.end());
  Packet *peek_packet = peek_inflight->second;
  assert(peek_packet != nullptr);
  ValidateMemoryResponseOrFatal(peek_packet, peek_trans);

  const bool write_buffer_response =
      peek_packet->type == PacketType::kMemWriteReq && peek_trans->is_write();
  if (write_buffer_response) {
    if (!write_buffer_mem_resp_queue_.nb_can_put()) {
      MarkBlockReason("write_buffer_mem_resp_full", false);
      LogPacketEvent(cache_log::Category::kMem, "blocked",
                     "write_buffer_mem_resp_full",
                     "write_buffer_mem_resp_queue", peek_packet);
      return;
    }
    if (peek_packet->write_ack_tag.has_value() &&
        !write_ack_port_->nb_can_put()) {
      MarkBlockReason("write_ack_full", true);
      LogPacketEvent(cache_log::Category::kMem, "blocked", "write_ack_full",
                     "write_ack_port", peek_packet);
      return;
    }
  }

  tlm::tlm_generic_payload *trans = nullptr;
  success = source_.resp_port->nb_read(trans);
  assert(success);
  assert(trans != nullptr);
  assert(trans == peek_trans);

  auto inflight = mem_inflight_packets_.find(trans);
  assert(inflight != mem_inflight_packets_.end());
  Packet *packet = inflight->second;
  assert(packet != nullptr);
  assert(packet->GetTlmGp() == trans);
  mem_inflight_packets_.erase(inflight);

  if (packet->type == PacketType::kBypassCoreReq) {
    packet->type = PacketType::kBypassCoreResp;
  } else if (trans->is_write()) {
    assert(packet->type == PacketType::kMemWriteReq);
    packet->type = PacketType::kMemWriteResp;
    if (packet->write_ack_tag.has_value()) {
      success = write_ack_port_->nb_put(*packet->write_ack_tag);
      assert(success);
    }
    LogPacketEvent(cache_log::Category::kMem, "response_route", "accepted",
                   "write_buffer_mem_resp_queue", packet);
    assert(write_buffer_mem_resp_queue_.nb_can_put());
    success = write_buffer_mem_resp_queue_.nb_put(packet);
    assert(success);
    DecrementLineEscapeHazard(packet);
    MarkProgress("mem_write_response_route");
    return;
  } else {
    assert(packet->type == PacketType::kMshrReadReq);
    packet->type = PacketType::kRefill;
    packet->GetCacheOwnedPayload()->PrepareRefillWrite();
  }

  // Every issued MSHR read/bypass request reserves a slot until the tag stage
  // consumes its response. Thus the transport head always has room here, even
  // when refill processing is blocked, exposing any following write ACK.
  assert(mem_response_slots_in_use_ > 0);
  assert(mem_resp_queue_.nb_can_put());
  success = mem_resp_queue_.nb_put(packet);
  assert(success);
  LogPacketEvent(cache_log::Category::kMem, "response_route", "accepted",
                 "mem_resp_queue", packet);
  MarkProgress("mem_response_route");
}

/**
 * @brief Convert a byte address to its cache-line address.
 *
 * @param address Byte address.
 * @return Zero-based cache-line address.
 */
uint64_t Cache::ToLineAddress(uint64_t address) const {
  return address / config_.block_size_bytes;
}

/**
 * @brief Check whether cache-to-write-buffer input is waiting for an entry.
 *
 * A full write buffer can make read refills impossible to drain when those
 * refills need write-through traffic to enter the same write buffer. While
 * this pressure exists, avoid sending more MSHR reads ahead of write-buffer
 * memory requests.
 *
 * Only entries that hold a write count. Reserved entries free only when
 * their refills reach the data stage, so counting them would hold back the
 * MSHR reads that free them.
 */
bool Cache::WriteBufferInputBackpressured() const {
  const size_t write_buffer_occupancy =
      write_buffer_.PendingEntryCount() + write_buffer_.InflightEntryCount();
  return write_buffer_mem_req_queue_.used() > 0 &&
         write_buffer_occupancy >= config_.write_buffer_entries;
}

bool Cache::ShouldPrioritizeWriteBufferMemRequest() const {
  return write_buffer_mem_req_out_queue_.used() > 0 &&
         (defer_mshr_mem_req_for_write_buffer_ ||
          WriteBufferInputBackpressured());
}

bool Cache::ShouldDeferMshrMemRequestForWriteBuffer() const {
  if (WriteBufferInputBackpressured()) {
    return true;
  }
  return defer_mshr_mem_req_for_write_buffer_ &&
         (write_buffer_mem_req_queue_.used() > 0 ||
          write_buffer_mem_req_out_queue_.used() > 0 ||
          write_buffer_.HasPendingWork());
}

/**
 * @brief Reject an unsupported atomic request before it enters the sequencer.
 *
 * @param packet Atomic core request at the head of the core request queue.
 * @return true when the packet was rejected or rejection is stalled by response
 * backpressure; false when the packet is valid and remains queued.
 */
bool Cache::TryRejectInvalidAtomicRequest(Packet *packet) {
  assert(packet != nullptr);
  assert(packet->type == PacketType::kCoreReq ||
         packet->type == PacketType::kBypassCoreReq);
  assert(packet->is_atomic);

  if (IsValidAtomicRequest(*packet->GetTlmGp())) {
    return false;
  }
  if (!core_resp_queue_.nb_can_put()) {
    MarkBlockReason("core_resp_backpressure", true);
    return true;
  }

  Packet *dequeued_packet = nullptr;
  const bool got_packet = core_req_queue_.nb_get(dequeued_packet);
  assert(got_packet);
  assert(dequeued_packet == packet);
  packet->GetTlmGp()->set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
  packet->type = PacketType::kCoreReq;
  const bool put_response = core_resp_queue_.nb_put(packet);
  assert(put_response);
  MarkProgress("atomic_reject_response");
  return true;
}

/**
 * @brief Select the next packet allowed to enter the tag-array stage.
 *
 * @return Selected packet, or nullptr when all candidates are blocked.
 */
Packet *Cache::SelectTagArrayPacket() {
  const bool tag_array_output_available = tag_array_resp_queue_.nb_can_put();

  Packet *packet = nullptr;
  bool success = false;
  bool replay_blocked_by_escape_hazard = false;

  // Tag-array arbitration is encoded by branch order.
  if (mshr_file_replay_queue_.nb_can_get()) {
    success = mshr_file_replay_queue_.nb_peek(packet);
    assert(success);
    assert(packet != nullptr);
    if (ShouldStallForLineEscapeHazard(packet)) {
      MarkBlockReason("escape_hazard", false);
      LogPacketEvent(cache_log::Category::kArb, "blocked", "escape_hazard",
                     "replay", packet);
      replay_blocked_by_escape_hazard = true;
    } else if (!tag_array_output_available) {
      MarkBlockReason("tag_output_full", false);
      LogPacketEvent(cache_log::Category::kArb, "blocked", "tag_output_full",
                     "replay", packet);
      return nullptr;
    } else {
      // Replay arbitration path.
      success = mshr_file_replay_queue_.nb_get(packet);
      assert(success);
      MarkProgress("tag_select_replay");
      LogPacketEvent(cache_log::Category::kArb, "selected", "none", "replay",
                     packet);
      return packet;
    }
  }

  Packet *mem_resp_packet = nullptr;
  if (mem_resp_queue_.nb_can_peek()) {
    success = mem_resp_queue_.nb_peek(mem_resp_packet);
    assert(success);
    assert(mem_resp_packet != nullptr);
    assert(mem_resp_packet->type == PacketType::kRefill ||
           mem_resp_packet->type == PacketType::kBypassCoreResp);
  }

  if (mem_resp_packet != nullptr &&
      mem_resp_packet->type == PacketType::kBypassCoreResp) {
    if (!tag_array_output_available) {
      MarkBlockReason("tag_output_full", false);
      LogPacketEvent(cache_log::Category::kArb, "blocked", "tag_output_full",
                     "bypass_response", mem_resp_packet);
      return nullptr;
    }

    success = mem_resp_queue_.nb_get(packet);
    assert(success);
    assert(packet == mem_resp_packet);
    assert(mem_response_slots_in_use_ > 0);
    --mem_response_slots_in_use_;
    MarkProgress("tag_select_bypass_response");
    LogPacketEvent(cache_log::Category::kArb, "selected", "none",
                   "bypass_response", packet);
    return packet;
  }

  if (replay_blocked_by_escape_hazard) {
    return nullptr;
  }

  if (mem_resp_packet != nullptr &&
      mem_resp_packet->type == PacketType::kRefill) {
    // Refill arbitration path.
    if (!tag_array_output_available) {
      MarkBlockReason("tag_output_full", false);
      LogPacketEvent(cache_log::Category::kArb, "blocked", "tag_output_full",
                     "refill", mem_resp_packet);
      return nullptr;
    }

    if (!mshr_file_refill_notify_queue_.nb_can_put()) {
      MarkBlockReason("refill_notify_full", false);
      LogPacketEvent(cache_log::Category::kArb, "blocked", "refill_notify_full",
                     "refill", mem_resp_packet);
      return nullptr;
    }

    LogPacketEvent(cache_log::Category::kArb, "selected", "none", "refill",
                   mem_resp_packet);
    return mem_resp_packet;
  }

  if (core_req_queue_.nb_can_get()) {
    // Core-request arbitration path.
    success = core_req_queue_.nb_peek(packet);
    assert(success);
    assert(packet != nullptr);

    if (atomic_sequencer_.IsBusy()) {
      MarkBlockReason("atomic_busy", false);
      LogPacketEvent(cache_log::Category::kArb, "blocked", "atomic_busy",
                     "core", packet);
      return nullptr;
    }

    if (packet->type == PacketType::kBypassCoreReq) {
      // Forwarding an AMO to the next cache level must not leave a dirty or
      // stale local copy of the same line. Reuse the atomic sequencer and the
      // maintenance writeback path; explicitly non-cacheable regions have no
      // local copy to reconcile.
      if (packet->is_atomic && !packet->is_non_cacheable) {
        if (!TryRejectInvalidAtomicRequest(packet))
          StartForwardedAtomic(packet);
        return nullptr;
      }
      if (ShouldStallBypassRequestForLineEscapeHazard(packet)) {
        MarkBlockReason("escape_hazard", false);
        LogPacketEvent(cache_log::Category::kArb, "blocked", "escape_hazard",
                       "bypass_request", packet);
        return nullptr;
      }
      if (!bypass_req_queue_.nb_can_put()) {
        MarkBlockReason("bypass_queue_full", false);
        LogPacketEvent(cache_log::Category::kArb, "blocked",
                       "bypass_queue_full", "bypass_request", packet);
        return nullptr;
      }

      success = core_req_queue_.nb_get(packet);
      assert(success);
      MarkProgress("tag_select_bypass_request");
      LogPacketEvent(cache_log::Category::kArb, "selected", "none",
                     "bypass_request", packet);
      return packet;
    }

    assert(packet->type == PacketType::kCoreReq);
    if (packet->is_atomic && TryRejectInvalidAtomicRequest(packet)) {
      LogPacketEvent(cache_log::Category::kArb, "blocked",
                     "atomic_reject_or_response_full", "core", packet);
      return nullptr;
    }

    if (ShouldStallForLineEscapeHazard(packet)) {
      MarkBlockReason("escape_hazard", false);
      LogPacketEvent(cache_log::Category::kArb, "blocked", "escape_hazard",
                     "core", packet);
      return nullptr;
    }

    if (!tag_array_output_available) {
      MarkBlockReason("tag_output_full", false);
      LogPacketEvent(cache_log::Category::kArb, "blocked", "tag_output_full",
                     "core", packet);
      return nullptr;
    }

    LogPacketEvent(cache_log::Category::kArb, "selected", "none", "core",
                   packet);
    return packet;
  }

  return nullptr;
}

void Cache::AccessTagArrayStage() {
  if (TryAdvanceAtomicTagStage()) {
    return;
  }

  Packet *tag_array_packet = SelectTagArrayPacket();
  if (tag_array_packet == nullptr) {
    return;
  }

  bool success = false;

  if (tag_array_packet->type == PacketType::kBypassCoreResp) {
    success = tag_array_resp_queue_.nb_put(tag_array_packet);
    assert(success);
    MarkProgress("tag_to_data_bypass_response");
    LogPacketTraceEvent(cache_log::Category::kStage, "tag_to_data", "bypass",
                        "tag_array", tag_array_packet);
    return;
  }

  if (tag_array_packet->type == PacketType::kBypassCoreReq) {
    IncrementLineEscapeHazard(tag_array_packet);
    success = bypass_req_queue_.nb_put(tag_array_packet);
    assert(success);
    MarkProgress("tag_to_mem_bypass_request");
    LogPacketTraceEvent(cache_log::Category::kStage, "tag_to_mem", "bypass",
                        "bypass_queue", tag_array_packet);
    return;
  }

  // Process the packet through tag array
  const TagArray::AccessStatus status = tag_array_.Process(tag_array_packet);
  if (tag_array_packet->type == PacketType::kRefill) {
    if (status == TagArray::AccessStatus::kNoVictim) {
      // No victim candidate can be evicted, so the refill cannot be processed
      // this cycle.
      MarkBlockReason("no_victim", false);
      LogPacketEvent(cache_log::Category::kArb, "blocked", "no_victim",
                     "refill", tag_array_packet);
      return;
    }
    assert(status == TagArray::AccessStatus::kHit);

    if (tag_array_packet->has_victim) {
      stats_.total_evictions++;
    }

    Packet *dequeued_packet = nullptr;
    success = mem_resp_queue_.nb_get(dequeued_packet);
    assert(success);
    assert(dequeued_packet == tag_array_packet);
    assert(mem_response_slots_in_use_ > 0);
    --mem_response_slots_in_use_;
    if (tag_array_packet->is_write() && tag_array_packet->is_victim_dirty) {
      IncrementLineEscapeHazardForLine(
          ToLineAddress(tag_array_packet->victim_address));
    }
  } else if (tag_array_packet->type == PacketType::kCoreReq) {
    if (status == TagArray::AccessStatus::kPendingReplay) {
      MarkBlockReason("pending_replay", false);
      LogPacketEvent(cache_log::Category::kArb, "blocked", "pending_replay",
                     "core", tag_array_packet);
      return;
    }
    assert(status == TagArray::AccessStatus::kHit ||
           status == TagArray::AccessStatus::kMiss);

    // The write-no-allocate check and MSHR admission share one probe.
    const std::optional<MshrFile::ProbeStatus> mshr_probe =
        status == TagArray::AccessStatus::kMiss
            ? std::make_optional(mshr_file_.ProbeMiss(*tag_array_packet))
            : std::nullopt;

    // A write-no-allocate miss may skip the MSHR only when the MSHR does not
    // track its line. A same-line refill in flight carries the pre-write line,
    // so that write must merge into the entry or wait to stay ordered with the
    // refill.
    const bool mshr_untracked_write_no_allocate_miss =
        status == TagArray::AccessStatus::kMiss &&
        tag_array_packet->is_write() &&
        config_.write_miss_policy == WriteMissPolicy::kWriteNoAllocate &&
        !MshrFile::HasLineEntry(*mshr_probe);

    // A write-allocate miss that overwrites its whole line needs none of the
    // old data, so it installs the line here instead of fetching it. As with
    // write-no-allocate, a same-line refill in flight keeps it in the MSHR.
    const bool fetchless_miss =
        status == TagArray::AccessStatus::kMiss &&
        tag_array_packet->is_write() &&
        config_.write_miss_policy == WriteMissPolicy::kWriteAllocate &&
        !MshrFile::HasLineEntry(*mshr_probe) &&
        WritesWholeLine(*tag_array_packet);
    if (fetchless_miss && !TryInstallFetchlessMiss(tag_array_packet)) {
      return;
    }

    if (status == TagArray::AccessStatus::kMiss &&
        !mshr_untracked_write_no_allocate_miss && !fetchless_miss) {
      const MshrFile::AcceptStatus accept_status =
          TryAcceptMiss(tag_array_packet, *mshr_probe);
      if (accept_status == MshrFile::AcceptStatus::kRejected) {
        LogPacketEvent(cache_log::Category::kArb, "blocked", "mshr_reject",
                       "core_miss", tag_array_packet);
        return;
      }
      RecordAcceptedMshrMiss(accept_status);
      Packet *dequeued_packet = nullptr;
      success = core_req_queue_.nb_get(dequeued_packet);
      assert(success);
      assert(dequeued_packet == tag_array_packet);
      MarkProgress("mshr_accept_core_miss");
      return;
    }

    const bool write_through_write =
        (status == TagArray::AccessStatus::kHit || fetchless_miss) &&
        tag_array_packet->is_write() &&
        config_.write_hit_policy == WriteHitPolicy::kWriteThrough;
    if (mshr_untracked_write_no_allocate_miss || write_through_write) {
      IncrementLineEscapeHazard(tag_array_packet);
    }

    if (status == TagArray::AccessStatus::kHit) {
      stats_.total_hits++;
    } else {
      stats_.total_misses++;
      if (fetchless_miss) {
        stats_.fetchless_misses++;
      }
    }

    Packet *dequeued_packet = nullptr;
    success = core_req_queue_.nb_get(dequeued_packet);
    assert(success);
    assert(dequeued_packet == tag_array_packet);
    MarkProgress("tag_accept_core_hit_or_wna");
  } else {
    assert(tag_array_packet->type == PacketType::kReplay);
    assert(status == TagArray::AccessStatus::kHit);
    if (tag_array_packet->is_write() &&
        config_.write_hit_policy == WriteHitPolicy::kWriteThrough) {
      IncrementLineEscapeHazard(tag_array_packet);
    }
  }

  // Enqueue the packet to tag array response queue
  success = tag_array_resp_queue_.nb_put(tag_array_packet);
  assert(success);
  MarkProgress("tag_to_data");
  LogPacketTraceEvent(cache_log::Category::kStage, "tag_to_data", "accepted",
                      "tag_array", tag_array_packet);
}

/**
 * @brief Allocate a cache-owned write-buffer packet from a write request.
 *
 * @param source_packet Core or replay write request packet to duplicate.
 * @return Cache-owned packet ready for the write buffer.
 */
Packet *Cache::AllocateWriteBufferPacketFrom(const Packet *source_packet) {
  assert(source_packet != nullptr);
  assert(source_packet->type == PacketType::kCoreReq ||
         source_packet->type == PacketType::kReplay);
  assert(source_packet->is_write());

  Packet *write_buffer_packet = AllocatePacketWithOwnedPayload();
  assert(write_buffer_packet != nullptr);
  write_buffer_packet->is_atomic = source_packet->is_atomic;
  SetTraceParent(write_buffer_packet, source_packet);
  write_buffer_packet->GetCacheOwnedPayload()->InitLineWriteFrom(
      *source_packet->GetTlmGp(), config_.block_size_bytes);
  write_buffer_packet->type = PacketType::kMemWriteReq;

  // The core is answered now, so report the write once memory acks it.
  auto *write_ack =
      source_packet->GetTlmGp()->get_extension<WriteAckExtension>();
  if (write_ack != nullptr && write_ack_port_.size() != 0) {
    write_ack->ack_pending = true;
    write_buffer_packet->write_ack_tag = write_ack->tag;
  }
  return write_buffer_packet;
}

/**
 * @brief Allocate a cache-owned packet for a dirty victim block.
 *
 * @param installing_packet Refill or fetchless write miss that evicted the
 * dirty victim.
 * @return Cache-owned full-line packet ready for the write buffer.
 */
Packet *Cache::AllocateVictimPacketFrom(const Packet *installing_packet) {
  assert(installing_packet != nullptr);
  assert(installing_packet->is_victim_dirty);
  assert(installing_packet->victim_address % config_.block_size_bytes == 0);

  Packet *victim_packet = AllocatePacketWithOwnedPayload();
  assert(victim_packet != nullptr);
  victim_packet->is_atomic = installing_packet->is_atomic;
  SetTraceParent(victim_packet, installing_packet);
  victim_packet->GetCacheOwnedPayload()->InitLineWrite(
      installing_packet->victim_address, config_.block_size_bytes);
  victim_packet->type = PacketType::kMemWriteReq;
  return victim_packet;
}

/**
 * @brief Check whether this cache reserves write-buffer entries for victims.
 *
 * Only a write-back cache has dirty lines to evict. There every refill holds
 * one reservation from its miss admission until the data stage.
 */
bool Cache::ReservesVictimEntries() const {
  return config_.write_hit_policy == WriteHitPolicy::kWriteBack;
}

/** @brief Check whether a write overwrites every byte of its cache line. */
bool Cache::WritesWholeLine(const Packet &packet) const {
  const tlm::tlm_generic_payload *gp = packet.GetTlmGp();
  return gp->get_address() % config_.block_size_bytes == 0 &&
         gp->get_data_length() == config_.block_size_bytes &&
         EnablesEveryByte(*gp);
}

/**
 * @brief Install the line of a whole-line write miss without reading it.
 *
 * The tag stage chooses the way, reserves a write-buffer entry when that way
 * holds a dirty line, and only then installs the line, so a stall leaves no
 * state behind. The installed line does not wait for replays because no MSHR
 * entry tracks it, and a write-back cache marks it dirty as for a write hit.
 *
 * @param packet Core write miss that covers its whole line.
 * @return true when the line was installed; false when the tag stage stalls.
 */
bool Cache::TryInstallFetchlessMiss(Packet *packet) {
  const std::optional<TagArray::InstallWay> way =
      tag_array_.SelectInstallWay(packet->GetAddress());
  if (!way) {
    MarkBlockReason("no_victim", false);
    LogPacketEvent(cache_log::Category::kArb, "blocked", "no_victim",
                   "fetchless_miss", packet);
    return false;
  }
  if (way->is_victim_dirty) {
    assert(ReservesVictimEntries());
    if (!write_buffer_.TryReserve()) {
      MarkBlockReason("victim_reservation_full", false);
      LogPacketEvent(cache_log::Category::kArb, "blocked",
                     "victim_reservation_full", "write_buffer", packet);
      return false;
    }
  }

  tag_array_.Install(
      packet, *way, /*await_replay=*/false,
      /*dirty=*/config_.write_hit_policy == WriteHitPolicy::kWriteBack);
  if (way->has_victim) {
    stats_.total_evictions++;
  }
  if (way->is_victim_dirty) {
    IncrementLineEscapeHazardForLine(ToLineAddress(way->victim_address));
  }
  return true;
}

/**
 * @brief Admit a cacheable miss with dirty-victim escape capacity.
 *
 * Secondary misses share the primary miss's refill. In a write-back cache, a
 * primary miss must reserve a write-buffer entry for the refill's possible
 * dirty victim before MSHR state or a memory request is created, so the refill
 * never waits for write-buffer space in the data stage.
 *
 * @param packet Core request that missed in the tag array.
 * @param probe MSHR probe of `packet` from the same tag-stage attempt.
 * @return MSHR admission result; rejection leaves the packet in its queue.
 */
MshrFile::AcceptStatus Cache::TryAcceptMiss(Packet *packet,
                                            MshrFile::ProbeStatus probe) {
  if (!MshrFile::IsAcceptable(probe)) {
    const char *reason = MshrFile::ProbeStatusName(probe);
    MarkBlockReason(reason, false);
    LogPacketEvent(cache_log::Category::kMshr, "blocked", reason, "mshr_file",
                   packet);
    return MshrFile::AcceptStatus::kRejected;
  }
  if (probe == MshrFile::ProbeStatus::kAcceptableSecondaryMiss) {
    return mshr_file_.TryAcceptMiss(packet);
  }
  if (!mshr_file_mem_req_queue_.nb_can_put()) {
    MarkBlockReason("mshr_mem_req_full", false);
    LogPacketEvent(cache_log::Category::kMshr, "blocked", "mshr_mem_req_full",
                   "mshr_file_mem_req_queue", packet);
    return MshrFile::AcceptStatus::kRejected;
  }
  if (ReservesVictimEntries()) {
    if (!write_buffer_.TryReserve()) {
      MarkBlockReason("victim_reservation_full", false);
      LogPacketEvent(cache_log::Category::kMshr, "blocked",
                     "victim_reservation_full", "write_buffer", packet);
      return MshrFile::AcceptStatus::kRejected;
    }
    LogPacketEvent(cache_log::Category::kMshr, "victim_reserve", "accepted",
                   "write_buffer", packet);
  }
  const MshrFile::AcceptStatus status = mshr_file_.TryAcceptMiss(packet);
  assert(status == MshrFile::AcceptStatus::kAcceptedPrimary);
  return status;
}

/** Record one successfully admitted MSHR miss. */
void Cache::RecordAcceptedMshrMiss(MshrFile::AcceptStatus status) {
  assert(status == MshrFile::AcceptStatus::kAcceptedPrimary ||
         status == MshrFile::AcceptStatus::kAcceptedSecondary);
  if (status == MshrFile::AcceptStatus::kAcceptedPrimary) {
    stats_.primary_misses++;
  } else {
    stats_.secondary_misses++;
  }
  stats_.total_misses++;
}

/**
 * @brief Start forwarding an atomic from the core request queue head.
 *
 * @param packet Atomic bypass request to dequeue and sequence.
 */
void Cache::StartForwardedAtomic(Packet *packet) {
  assert(packet != nullptr);
  assert(packet->type == PacketType::kBypassCoreReq);
  assert(packet->is_atomic);
  assert(!atomic_sequencer_.IsBusy());

  Packet *dequeued_packet = nullptr;
  const bool got_packet = core_req_queue_.nb_get(dequeued_packet);
  assert(got_packet);
  assert(dequeued_packet == packet);

  atomic_sequencer_.Start(packet, AtomicSequencer::Phase::kWaitBypassDrain);
  MarkProgress("atomic_start");
}

/**
 * @brief Advance the tag-array half of the atomic sequencer.
 *
 * @return true when the atomic sequencer occupied the tag stage.
 */
bool Cache::TryAdvanceAtomicTagStage() {
  if (!atomic_sequencer_.IsBusy()) {
    return false;
  }

  switch (atomic_sequencer_.phase) {
    case AtomicSequencer::Phase::kIdle:
      return false;
    case AtomicSequencer::Phase::kFlushBypassLine:
    case AtomicSequencer::Phase::kWaitBypassResponse:
      return false;
    case AtomicSequencer::Phase::kWaitBypassDrain:
      if (HasPendingDataPathWork()) {
        MarkBlockReason("atomic_bypass_drain", false);
        return false;
      }
      atomic_sequencer_.phase = AtomicSequencer::Phase::kFlushBypassLine;
      MarkProgress("atomic_bypass_drained");
      return false;
    case AtomicSequencer::Phase::kWaitBypassWriteback:
      if (ShouldStallForLineEscapeHazard(atomic_sequencer_.packet)) {
        MarkBlockReason("escape_hazard", false);
        return false;
      }
      if (!bypass_req_queue_.nb_can_put()) {
        MarkBlockReason("bypass_queue_full", false);
        return false;
      }
      IncrementLineEscapeHazard(atomic_sequencer_.packet);
      {
        const bool queued = bypass_req_queue_.nb_put(atomic_sequencer_.packet);
        assert(queued);
      }
      atomic_sequencer_.phase = AtomicSequencer::Phase::kWaitBypassResponse;
      MarkProgress("atomic_bypass_forwarded");
      return true;
  }
  return false;
}

/**
 * @brief Advance the data-array half of the atomic sequencer.
 *
 * @return true when the atomic sequencer occupied the data stage.
 */
bool Cache::TryAdvanceAtomicDataStage() {
  if (!atomic_sequencer_.IsBusy()) {
    return false;
  }

  Packet *packet = atomic_sequencer_.packet;
  assert(packet != nullptr);
  assert(packet->is_atomic);

  if (atomic_sequencer_.phase == AtomicSequencer::Phase::kFlushBypassLine) {
    assert(!HasPendingDataPathWork());
    if (!write_buffer_mem_req_queue_.nb_can_put()) return true;
    auto dirty = tag_array_.ProbeDirtyLine(packet->GetAddress());
    if (dirty) {
      const bool queued = TryIssueLineWriteback(*dirty);
      assert(queued);
    }
    tag_array_.InvalidateLine(packet->GetAddress());
    atomic_sequencer_.phase = AtomicSequencer::Phase::kWaitBypassWriteback;
    MarkProgress("atomic_bypass_line_invalidated");
    return true;
  }

  return false;
}

/**
 * @brief Read and modify a linearized atomic at the data-stage head.
 *
 * The atomic moves from the tag-array response queue to the write latch. The
 * payload takes the old value now because the operand is no longer needed.
 *
 * @param packet Atomic hit or replay at the tag-array response queue head.
 */
void Cache::LatchLinearizedAtomic(Packet *packet) {
  assert(packet != nullptr);
  assert(packet->type == PacketType::kCoreReq ||
         packet->type == PacketType::kReplay);
  assert(packet->is_atomic);
  assert(packet->location.has_value());
  assert(!atomic_write_latch_.IsBusy());

  // Nothing below can stall, so take the packet before changing its payload.
  Packet *dequeued_packet = nullptr;
  const bool got_packet = tag_array_resp_queue_.nb_get(dequeued_packet);
  assert(got_packet);
  assert(dequeued_packet == packet);

  const size_t size = packet->GetTlmGp()->get_data_length();
  std::array<uint8_t, sizeof(uint64_t)> old_value{};
  const bool read_ok = data_array_.ReadBytes(packet, old_value.data(), size);
  assert(read_ok);

  simtix::AtomicExtension *ext = nullptr;
  packet->GetTlmGp()->get_extension(ext);
  assert(ext != nullptr);
  uint8_t *payload_data = packet->GetTlmGp()->get_data_ptr();
  if (size == sizeof(uint32_t)) {
    StoreU32(atomic_write_latch_.new_value.data(),
             ApplyAtomicOp32(ext->op, LoadU32(old_value.data()),
                             LoadU32(payload_data), ext->compare_value));
  } else {
    assert(size == sizeof(uint64_t));
    StoreU64(atomic_write_latch_.new_value.data(),
             ApplyAtomicOp64(ext->op, LoadU64(old_value.data()),
                             LoadU64(payload_data), ext->compare_value));
  }
  std::memcpy(payload_data, old_value.data(), size);
  atomic_write_latch_.packet = packet;
  MarkProgress("atomic_read_old");
  LogPacketTraceEvent(cache_log::Category::kStage, "data_to_atomic_latch",
                      "read_old", "data_array", packet);
}

/**
 * @brief Write the latched linearized atomic back and respond to the core.
 *
 * @return true when the atomic left the latch; false when the core response
 * queue is full.
 */
bool Cache::TryWriteBackLinearizedAtomic() {
  Packet *packet = atomic_write_latch_.packet;
  assert(packet != nullptr);
  if (!core_resp_queue_.nb_can_put()) {
    MarkBlockReason("core_resp_backpressure", true);
    return false;
  }

  const size_t size = packet->GetTlmGp()->get_data_length();
  const bool write_ok = data_array_.WriteBytes(
      packet, atomic_write_latch_.new_value.data(), size);
  assert(write_ok);
  const bool put_response = core_resp_queue_.nb_put(packet);
  assert(put_response);
  atomic_write_latch_ = {};
  MarkProgress("atomic_write_response");
  LogPacketTraceEvent(cache_log::Category::kStage, "data_to_core_response",
                      "atomic", "data_array", packet);
  return true;
}

/**
 * @brief Handle a packet without a cache location in the data-array stage.
 *
 * @param packet Miss packet currently at the tag-array response queue head.
 * @return true when the packet advanced to its next queue; false when the data
 * stage must stall.
 */
bool Cache::TryProcessDataArrayMiss(Packet *packet) {
  assert(packet != nullptr);
  assert(!packet->location.has_value());

  bool success = false;

  if (packet->is_write() &&
      config_.write_miss_policy == WriteMissPolicy::kWriteNoAllocate) {
    // Write-no-allocate write miss packet
    if (!write_buffer_mem_req_queue_.nb_can_put()) {
      MarkBlockReason("write_buffer_mem_req_full", false);
      // Write buffer or core response request queue is full, stall the data
      // array stage
      return false;
    }
    if (!core_resp_queue_.nb_can_put()) {
      MarkBlockReason("core_resp_backpressure", true);
      // Write buffer or core response request queue is full, stall the data
      // array stage
      return false;
    }

    // Put the write request to write buffer for memory write and respond to
    // core with write completion
    Packet *write_buffer_packet = AllocateWriteBufferPacketFrom(packet);
    success = write_buffer_mem_req_queue_.nb_put(write_buffer_packet);
    assert(success);

    Packet *dequeued_packet = nullptr;
    success = tag_array_resp_queue_.nb_get(dequeued_packet);
    assert(success);
    assert(dequeued_packet == packet);
    success = core_resp_queue_.nb_put(packet);
    assert(success);
    MarkProgress("data_write_no_allocate");
    LogPacketTraceEvent(cache_log::Category::kStage, "data_to_core_response",
                        "write_no_allocate", "data_array", packet);
    return true;
  }

  if (packet->type == PacketType::kCoreReq) {
    assert(packet->is_write());
    assert(config_.write_miss_policy == WriteMissPolicy::kWriteNoAllocate);
  }

  lv::Fatal("Unexpected miss packet type in data array stage\n");
  return false;
}

/**
 * @brief Handle a packet with a cache location in the data-array stage.
 *
 * @param packet Hit or refill packet currently at the tag-array response queue
 * head.
 * @return true when the packet was consumed or advanced; false when the data
 * stage must stall.
 */
bool Cache::TryProcessDataArrayHit(Packet *packet) {
  assert(packet != nullptr);
  assert(packet->location.has_value());

  bool success = false;
  const bool is_refill_packet = packet->type == PacketType::kRefill;

  if (!is_refill_packet && !core_resp_queue_.nb_can_put()) {
    MarkBlockReason("core_resp_backpressure", true);
    // Core response request queue is full, stall the data array stage
    return false;
  }

  const bool is_write_through_packet =
      (packet->type == PacketType::kCoreReq ||
       packet->type == PacketType::kReplay) &&
      packet->is_write() &&
      config_.write_hit_policy == WriteHitPolicy::kWriteThrough;

  // A packet that installed its line over a dirty one writes the victim back:
  // a refill, or a fetchless write miss.
  const bool need_victim_packet = packet->is_write() && packet->is_victim_dirty;
  // A write-back refill holds a reservation from its miss admission. A
  // fetchless write miss knew its victim in the tag stage and holds one only
  // for a dirty victim.
  const bool holds_victim_reservation =
      is_refill_packet ? ReservesVictimEntries() : packet->is_victim_dirty;
  assert(!need_victim_packet || holds_victim_reservation);

  if (is_refill_packet && !mshr_file_refill_notify_queue_.nb_can_put()) {
    MarkBlockReason("refill_notify_full", false);
    LogPacketEvent(cache_log::Category::kMshr, "blocked", "refill_notify_full",
                   "mshr_file_refill_notify_queue", packet);
    return false;
  }

  if (is_write_through_packet) {
    if (!write_buffer_mem_req_queue_.nb_can_put()) {
      MarkBlockReason("write_buffer_mem_req_full", false);
      // Write buffer is full, stall the data array stage
      return false;
    }
  }

  // Process the hit packet through data array
  Packet *dequeued_packet = nullptr;
  success = tag_array_resp_queue_.nb_get(dequeued_packet);
  assert(success);
  assert(dequeued_packet == packet);

  Packet *victim_packet = nullptr;
  DataArray::VictimBuffer victim_buffer;
  if (need_victim_packet) {
    victim_packet = AllocateVictimPacketFrom(packet);
    MemPayload *victim_payload = victim_packet->GetCacheOwnedPayload();
    victim_buffer.data = victim_payload->buffer.data();
    victim_buffer.size = victim_payload->buffer.size();
  }

  const DataArray::ProcessResult data_result = data_array_.Process(
      packet, need_victim_packet ? &victim_buffer : nullptr);
  if (!data_result.ok) {
    assert(!data_result.victim_generated);
    if (victim_packet != nullptr) {
      ReleasePacket(victim_packet);
    }
    if (is_write_through_packet) {
      DecrementLineEscapeHazard(packet);
    }
    if (need_victim_packet) {
      DecrementLineEscapeHazardForLine(ToLineAddress(packet->victim_address));
    }
    if (holds_victim_reservation) {
      write_buffer_.CancelReservation();
      LogPacketEvent(cache_log::Category::kMshr, "victim_cancel",
                     "data_array_error", "write_buffer", packet);
    }

    if (is_refill_packet) {
      assert(packet->mshr_id.has_value());
      success = mshr_file_refill_notify_queue_.nb_put(
          {packet->GetAddress(), packet->unique_id, *packet->mshr_id});
      assert(success);
      LogPacketTraceEvent(cache_log::Category::kStage, "refill_error",
                          "data_array", "data_array", packet);
      ReleasePacket(packet);
      MarkProgress("refill_error");
      return true;
    }

    success = core_resp_queue_.nb_put(packet);
    assert(success);
    MarkProgress("data_array_error_response");
    LogPacketTraceEvent(cache_log::Category::kStage, "data_to_core_response",
                        "data_array_error", "data_array", packet);
    return true;
  }

  assert(need_victim_packet == data_result.victim_generated);
  if (is_write_through_packet) {
    // Write-through policy, duplicate the write packet to write buffer for
    // memory write only after the data-array write succeeds.
    Packet *write_buffer_packet = AllocateWriteBufferPacketFrom(packet);
    success = write_buffer_mem_req_queue_.nb_put(write_buffer_packet);
    assert(success);
  }

  // Data installation has resolved the worst case reserved before it.
  if (need_victim_packet) {
    assert(victim_packet != nullptr);
    assert(victim_buffer.address == packet->victim_address);
    write_buffer_.CommitReservation(victim_packet);
    LogPacketEvent(cache_log::Category::kMem, "victim_commit", "dirty_install",
                   "write_buffer", victim_packet);
  } else if (holds_victim_reservation) {
    write_buffer_.CancelReservation();
    LogPacketEvent(cache_log::Category::kMshr, "victim_cancel", "clean_install",
                   "write_buffer", packet);
  }

  if (is_refill_packet) {
    assert(packet->mshr_id.has_value());
    success = mshr_file_refill_notify_queue_.nb_put(
        {packet->GetAddress(), packet->unique_id, *packet->mshr_id});
    assert(success);
    MarkProgress("refill_notify_enqueue");
    // Refill packet is consumed after processing, release the packet
    LogPacketTraceEvent(cache_log::Category::kStage, "refill_complete",
                        "data_array", "data_array", packet);
    ReleasePacket(packet);
    MarkProgress("refill_complete");
    return true;
  }

  // Put the hit packet to core response queue
  success = core_resp_queue_.nb_put(packet);
  assert(success);
  MarkProgress("data_to_core_response");
  LogPacketTraceEvent(cache_log::Category::kStage, "data_to_core_response",
                      "hit", "data_array", packet);
  return true;
}

void Cache::AccessDataArrayStage() {
  if (atomic_write_latch_.IsBusy()) {
    (void)TryWriteBackLinearizedAtomic();
    return;
  }
  if (TryAdvanceAtomicDataStage()) {
    return;
  }

  if (!tag_array_resp_queue_.nb_can_peek()) {
    return;
  }

  Packet *packet = nullptr;
  bool success = tag_array_resp_queue_.nb_peek(packet);
  assert(success);
  assert(packet != nullptr);
  assert(packet->type == PacketType::kCoreReq ||
         packet->type == PacketType::kBypassCoreResp ||
         packet->type == PacketType::kRefill ||
         packet->type == PacketType::kReplay);

  if (packet->type == PacketType::kBypassCoreResp) {
    if (!core_resp_queue_.nb_can_put()) {
      MarkBlockReason("core_resp_backpressure", true);
      return;
    }

    Packet *dequeued_packet = nullptr;
    success = tag_array_resp_queue_.nb_get(dequeued_packet);
    assert(success);
    assert(dequeued_packet == packet);
    success = core_resp_queue_.nb_put(packet);
    assert(success);
    MarkProgress("data_bypass_to_core_response");
    LogPacketTraceEvent(cache_log::Category::kStage, "data_to_core_response",
                        "bypass", "data_array", packet);
    return;
  }

  // Refills also carry is_atomic, copied from the miss that allocated them.
  if ((packet->type == PacketType::kCoreReq ||
       packet->type == PacketType::kReplay) &&
      packet->is_atomic) {
    LatchLinearizedAtomic(packet);
    return;
  }

  // Without a cache location the packet leaves without touching the data
  // array.
  if (!packet->location.has_value()) {
    (void)TryProcessDataArrayMiss(packet);
    return;
  }

  (void)TryProcessDataArrayHit(packet);
}

void Cache::SendCoreResponse() {
  if (!core_resp_queue_.nb_can_get()) {
    // No response to send, do nothing
    return;
  }
  if (sink_.resp_port->num_free() <= 0) {
    MarkBlockReason("core_resp_backpressure", true);
    // No response to send or core cannot accept response, do nothing
    return;
  }

  Packet *packet = nullptr;
  bool success = core_resp_queue_.nb_get(packet);
  assert(success);
  assert(packet != nullptr);
  assert(packet->type == PacketType::kCoreReq ||
         packet->type == PacketType::kBypassCoreResp ||
         packet->type == PacketType::kReplay);

  // Convert the cache packet to tlm payload and send out through sink port
  tlm::tlm_generic_payload *trans = packet->GetTlmGp();
  if (packet->type != PacketType::kBypassCoreResp &&
      trans->get_response_status() == tlm::TLM_INCOMPLETE_RESPONSE) {
    // Cache-generated responses did not pass through memory, so mark them OK.
    // Bypass responses keep the status returned by memory. Locally rejected
    // requests keep their explicit error status.
    trans->set_response_status(tlm::TLM_OK_RESPONSE);
  }
  success = sink_.resp_port->nb_write(trans);
  assert(success);
  MarkProgress("core_response_sent");
  LogPacketTraceEvent(cache_log::Category::kStage, "core_response", "sent",
                      "core_resp_queue", packet);

  if (packet->type == PacketType::kBypassCoreResp) {
    DecrementLineEscapeHazard(packet);
    if (packet == atomic_sequencer_.packet) {
      assert(atomic_sequencer_.phase ==
             AtomicSequencer::Phase::kWaitBypassResponse);
      atomic_sequencer_.Reset();
    }
  }

  // Release the packet after sending out the response
  ReleasePacket(packet);
}

void Cache::SendMemRequest() {
  if (source_.req_port->num_free() <= 0) {
    if (bypass_req_queue_.nb_can_get() ||
        mshr_file_mem_req_queue_.nb_can_get() ||
        write_buffer_mem_req_out_queue_.nb_can_get()) {
      MarkBlockReason("memory_req_full", true);
    }
    // Memory cannot accept request, do nothing
    return;
  }

  Packet *packet = nullptr;
  const char *request_source = "none";
  bool success = false;

  // Requests in sink/core input stages do not reserve memory output slots.
  // Bypass requests with a response reservation take precedence over all other
  // request queues.
  // A continuously ready bypass queue can therefore starve the others.
  const size_t response_capacity = mem_resp_queue_.size();
  assert(mem_response_slots_in_use_ <= response_capacity);
  const bool response_slot_available =
      mem_response_slots_in_use_ < response_capacity;
  if (!response_slot_available && (bypass_req_queue_.nb_can_get() ||
                                   mshr_file_mem_req_queue_.nb_can_get())) {
    MarkBlockReason("mem_response_slots_full", false);
  }
  if (response_slot_available && bypass_req_queue_.nb_can_get()) {
    // Core-request bypass path.
    success = bypass_req_queue_.nb_get(packet);
    assert(success);
    request_source = "bypass";
  }

  if (packet == nullptr && ShouldPrioritizeWriteBufferMemRequest()) {
    // Write-buffer request under backpressure: send it before issuing more
    // MSHR reads so write responses can free write-buffer entries.
    success = write_buffer_mem_req_out_queue_.nb_get(packet);
    assert(success);
    request_source = "write_buffer";
    defer_mshr_mem_req_for_write_buffer_ = false;
  }

  if (packet == nullptr && response_slot_available &&
      mshr_file_mem_req_queue_.nb_can_get()) {
    if (ShouldDeferMshrMemRequestForWriteBuffer()) {
      defer_mshr_mem_req_for_write_buffer_ = true;
      MarkBlockReason("defer_mshr_for_write_buffer", false);
      LogPacketEvent(cache_log::Category::kMem, "blocked",
                     "defer_mshr_for_write_buffer", "mshr", nullptr);
      return;
    }
    // MSHR read-request arbitration path.
    success = mshr_file_mem_req_queue_.nb_get(packet);
    assert(success);
    request_source = "mshr";
  } else if (packet == nullptr &&
             write_buffer_mem_req_out_queue_.nb_can_get()) {
    // Write-buffer request arbitration path.
    success = write_buffer_mem_req_out_queue_.nb_get(packet);
    assert(success);
    request_source = "write_buffer";
    defer_mshr_mem_req_for_write_buffer_ = false;
  }

  if (packet == nullptr) {
    // No memory request to send, do nothing
    return;
  }

  // Convert the cache packet to tlm payload and send out through source port
  assert(packet->type == PacketType::kBypassCoreReq ||
         packet->type == PacketType::kMshrReadReq ||
         packet->type == PacketType::kMemWriteReq);
  tlm::tlm_generic_payload *trans = packet->GetTlmGp();
  if (packet->type == PacketType::kMshrReadReq ||
      packet->type == PacketType::kBypassCoreReq) {
    assert(response_slot_available);
    ++mem_response_slots_in_use_;
  }
  success = source_.req_port->nb_write(trans);
  assert(success);
  MarkProgress("mem_request_issue");
  LogPacketEvent(cache_log::Category::kMem, "request_issue", "sent",
                 request_source, packet);

  auto [_, inserted] = mem_inflight_packets_.emplace(trans, packet);
  assert(inserted);

  // Note that the packet cannot be released here because we need to keep track
  // of inflight memory requests for correct handling of memory responses. The
  // packet will be released by the refill path or write-buffer response path.
}

LV_BINDING(simtix, Cache)
    .constructor(
        [](const char *name, const Param &param) {
          return std::make_shared<Cache>(name, param);
        },
        lv::params("name", "param"),
        lv::doc("Create a cache module with the specified parameters"))
    .property("sink", &Cache::sink, lv::doc("Core-side TLM sink"))
    .property("source", &Cache::source, lv::doc("Memory-side TLM source"))
    .property("port", &Cache::port, lv::doc("Core-side request port"))
    .property("cmd_port", &Cache::cmd_port,
              lv::doc("Decoded cache-command request/completion interface"))
    .property("target", &Cache::target, &Cache::set_target,
              lv::doc("Memory-side target"))
    .property("write_ack_target", &Cache::set_write_ack_target,
              lv::doc("Channel that receives write-ack tags once memory acks "
                      "the writes this cache answered early"))
    .property("stats", &Cache::stats, lv::doc("Statistics group"))
    .property("clock", &Cache::set_clock, lv::doc("SystemC clock"));

}  // namespace simtix::cache
