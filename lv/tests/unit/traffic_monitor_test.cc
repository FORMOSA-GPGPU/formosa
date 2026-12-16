// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

// Checks what dbg/traffic_monitor.lua cannot: that dbg.TrafficMonitor
// allocates nothing for the requests in flight and the responses awaiting
// their effective times that fit the room it reserves, that it measures
// latencies at a time resolution coarser than a ps, that it counts a response
// that an annotated delay places later in the sampling interval it takes
// effect in, and that a transaction crossing two of its links is fatal. Lua
// builds each monitor through its binding, as ilha does, and C++ endpoints
// drive its links.

#include <liblv/binding.h>
#include <liblv/log.h>
#include <liblv/statistics.h>
#include <liblv/stats/sink.h>
#include <systemc.h>
#include <tlm.h>
#include <tlm_utils/simple_initiator_socket.h>
#include <tlm_utils/simple_target_socket.h>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <vector>

#include "lv/src/lv/bindings/dbg/pass_through.h"

namespace {
// Heap allocations that the simulation's thread makes while counting is on;
// the logging backend's thread allocates on its own, at its own pace.
std::size_t allocations = 0;
thread_local bool counting = false;
}  // namespace

void *operator new(std::size_t size) {
  if (counting) ++allocations;
  if (void *memory = std::malloc(size == 0 ? 1 : size)) return memory;
  throw std::bad_alloc();
}
void operator delete(void *memory) noexcept { std::free(memory); }
void operator delete(void *memory, std::size_t) noexcept { std::free(memory); }

namespace {
using lv::stats::Group;
using lv::stats::Integer;
using lv::stats::Real;

/** @brief Sends requests from the test and accepts every response. */
struct Initiator : sc_module {
  tlm_utils::simple_initiator_socket<Initiator> socket;
  int responses = 0;

  explicit Initiator(const sc_module_name &name)
      : sc_module(name), socket("socket") {
    socket.register_nb_transport_bw(this, &Initiator::Backward);
  }
  tlm::tlm_sync_enum Send(tlm::tlm_generic_payload &trans, sc_time delay) {
    tlm::tlm_phase phase = tlm::BEGIN_REQ;
    const tlm::tlm_sync_enum status =
        socket->nb_transport_fw(trans, phase, delay);
    if (status == tlm::TLM_COMPLETED) ++responses;
    return status;
  }
  tlm::tlm_sync_enum Backward(tlm::tlm_generic_payload &, tlm::tlm_phase &phase,
                              sc_time &) {
    ++responses;
    phase = tlm::END_RESP;
    return tlm::TLM_COMPLETED;
  }
};

/**
 * @brief Completes each request at once after @p added, or holds it until
 * the test responds, without allocating.
 */
struct Target : sc_module {
  tlm_utils::simple_target_socket<Target> socket;
  bool hold = false;
  sc_time added = SC_ZERO_TIME;
  std::array<tlm::tlm_generic_payload *, 16> held{};
  std::size_t count = 0;

  explicit Target(const sc_module_name &name)
      : sc_module(name), socket("socket") {
    socket.register_nb_transport_fw(this, &Target::Forward);
  }
  tlm::tlm_sync_enum Forward(tlm::tlm_generic_payload &trans,
                             tlm::tlm_phase &phase, sc_time &delay) {
    trans.set_response_status(tlm::TLM_OK_RESPONSE);
    if (hold) {
      held[count++] = &trans;
      phase = tlm::END_REQ;
      return tlm::TLM_UPDATED;
    }
    delay += added;
    return tlm::TLM_COMPLETED;
  }
  void Respond(std::size_t i, sc_time delay = SC_ZERO_TIME) {
    tlm::tlm_phase phase = tlm::BEGIN_RESP;
    socket->nb_transport_bw(*held[i], phase, delay);
  }
};

/** @brief Passes calls on between two sockets, as a mux passes a payload. */
struct Forwarder : sc_module {
  tlm_utils::simple_target_socket<Forwarder> in;
  tlm_utils::simple_initiator_socket<Forwarder> out;

  explicit Forwarder(const sc_module_name &name)
      : sc_module(name), in("in"), out("out") {
    in.register_nb_transport_fw(this, &Forwarder::Forward);
    out.register_nb_transport_bw(this, &Forwarder::Backward);
  }
  tlm::tlm_sync_enum Forward(tlm::tlm_generic_payload &trans,
                             tlm::tlm_phase &phase, sc_time &delay) {
    return out->nb_transport_fw(trans, phase, delay);
  }
  tlm::tlm_sync_enum Backward(tlm::tlm_generic_payload &trans,
                              tlm::tlm_phase &phase, sc_time &delay) {
    return in->nb_transport_bw(trans, phase, delay);
  }
};

/** @brief A payload with its own data, for a read or a write at @p addr. */
struct Payload {
  tlm::tlm_generic_payload trans;
  std::array<unsigned char, 4> data{};

  void Set(tlm::tlm_command command, uint64_t addr) {
    trans.set_command(command);
    trans.set_address(addr);
    trans.set_data_ptr(data.data());
    trans.set_data_length(data.size());
    trans.set_streaming_width(data.size());
    trans.set_byte_enable_ptr(nullptr);
    trans.set_response_status(tlm::TLM_INCOMPLETE_RESPONSE);
  }
};

/** @brief A dbg.TrafficMonitor that Lua built and holds as a global. */
struct Monitor {
  std::string name;
  dbg::PassThrough::TargetSocket *from;

  /** @brief Closes the monitor's next link with @p target. */
  void To(dbg::PassThrough::Target *target) const {
    auto &lua = lv::Runtime();
    lua["target"] = target;
    lua.safe_script(name + ".to = target");
  }
  Group stats() const { return lv::Runtime()[name]["stats"].get<Group>(); }
};

/** @brief Builds a monitor named @p name with the Lua @p ranges. */
Monitor MakeMonitor(const std::string &name, const std::string &ranges,
                    sc_clock &clock) {
  auto &lua = lv::Runtime();
  lua["clock"] = &clock;
  lua.safe_script(name + " = require('dbg').TrafficMonitor('" + name +
                  "', {ranges = " + ranges + "})\n" + name + ".clock = clock");
  return {name, lua[name]["from"].get<dbg::PassThrough::TargetSocket *>()};
}

Integer IntegerStat(const Group &group, const char *name) {
  return static_cast<Integer>(group.get(name));
}

Real RealStat(const Group &group, const char *name) {
  return static_cast<Real>(group.get(name));
}

// Rounds of eight requests in flight at once, half of them reads and half in
// "low", answered in the reverse order of their requests, every other response
// with an annotated delay that it takes effect after. The monitor's reserved
// room holds them from the first round on. A single delayed request goes
// first, so that what its response sets up once outside the monitor, such as
// dbg::PassThrough's warning about annotated delays, stays out of the count.
void check_allocations() {
  sc_clock clock("clock", 10, SC_NS);
  const Monitor monitor =
      MakeMonitor("monitor", "{{name = 'low', addr = 0, size = 0x100}}", clock);
  Initiator initiator("initiator");
  Target target("target");
  target.hold = true;
  initiator.socket.bind(*monitor.from);
  monitor.To(&target.socket);
  sc_start(SC_ZERO_TIME);

  constexpr int kInFlight = 8;
  constexpr int kRounds = 100;
  std::vector<Payload> payloads(kInFlight);
  auto round = [&](int in_flight) {
    for (int i = 0; i < in_flight; ++i) {
      payloads[i].Set(i % 2 ? tlm::TLM_WRITE_COMMAND : tlm::TLM_READ_COMMAND,
                      i < kInFlight / 2 ? 0x10 * i : 0x1000 + 0x10 * i);
      initiator.Send(payloads[i].trans, SC_ZERO_TIME);
    }
    for (int i = in_flight - 1; i >= 0; --i)
      target.Respond(i, i % 4 < 2 ? sc_time(i + 1, SC_NS) : SC_ZERO_TIME);
    target.count = 0;
    sc_start(10, SC_NS);
  };
  round(1);
  counting = true;
  for (int r = 0; r < kRounds; ++r) round(kInFlight);
  counting = false;

  const Group stats = monitor.stats();
  const Integer completed = 1 + kRounds * kInFlight;
  if (initiator.responses != completed ||
      IntegerStat(stats, "reads") + IntegerStat(stats, "writes") != completed) {
    LV_FATAL("Expected {} completed transactions, the initiator got {}",
             completed, initiator.responses);
  }
  if (IntegerStat(stats.sub_group("low"), "reads") != 1 + kRounds * 2) {
    LV_FATAL("The range 'low' counted {} reads",
             IntegerStat(stats.sub_group("low"), "reads"));
  }
  if (allocations != 0) {
    LV_FATAL("{} transactions allocated {} times", kRounds * kInFlight,
             allocations);
  }
}

// At a 10 ns resolution a ps is no SystemC time, but a 40 ns latency is
// still 40000 ps and two cycles of a 20 ns clock.
void check_coarse() {
  sc_set_time_resolution(10, SC_NS);
  sc_clock clock("clock", 20, SC_NS);
  const Monitor monitor = MakeMonitor("monitor", "{}", clock);
  Initiator initiator("initiator");
  Target target("target");
  target.added = sc_time(40, SC_NS);
  initiator.socket.bind(*monitor.from);
  monitor.To(&target.socket);
  sc_start(SC_ZERO_TIME);

  Payload payload;
  payload.Set(tlm::TLM_READ_COMMAND, 0x40);
  initiator.Send(payload.trans, SC_ZERO_TIME);
  sc_start(50, SC_NS);
  const Group stats = monitor.stats();
  if (IntegerStat(stats, "read_latency_ps") != 40000)
    LV_FATAL("A 40 ns read took {} ps", IntegerStat(stats, "read_latency_ps"));
  if (RealStat(stats, "read_latency") != 2)
    LV_FATAL("A 40 ns read took {} cycles", RealStat(stats, "read_latency"));
}

/** @brief Records every interval's values, as its selection reads them. */
struct RecordingSink : lv::stats::Sink {
  struct Record {
    sc_time begin;
    sc_time end;
    std::vector<Real> values;
  };
  std::optional<lv::stats::Selection> selection;
  std::vector<Record> samples;

  void open(const lv::stats::Selection &selected) override {
    selection = selected;
  }
  void emit(sc_time begin, sc_time end, const Group &delta) override {
    samples.push_back({begin, end, selection->values(delta)});
  }
};

// A read sent at 0 ns with 3 ns of annotated delay, which the target
// completes at once with 6 ns more, responds at 9 ns. Its response crosses the
// link at 0 ns but takes effect at 9 ns, so the interval [5, 10 ns) holds it.
void check_boundary() {
  sc_clock clock("clock", 5, SC_NS);
  const Monitor monitor = MakeMonitor("monitor", "{}", clock);
  Initiator initiator("initiator");
  Target target("target");
  target.added = sc_time(6, SC_NS);
  initiator.socket.bind(*monitor.from);
  monitor.To(&target.socket);
  // As in ilha, elaboration ends before sampling starts.
  sc_start(SC_ZERO_TIME);

  auto sink = std::make_shared<RecordingSink>();
  auto &lua = lv::Runtime();
  lua["root"] = monitor.stats();
  lua["clock"] = &clock;
  lua["sink"] = std::static_pointer_cast<lv::stats::Sink>(sink);
  lua.safe_script(
      "sampled = require('stats').Sampler(root, clock, {period_cycles = 1, "
      "select = "
      "{'reads', 'read_latency_ps'}})\nsampled:add_sink(sink)\n"
      "sampled:start()");
  Payload payload;
  payload.Set(tlm::TLM_READ_COMMAND, 0x40);
  initiator.Send(payload.trans, sc_time(3, SC_NS));
  sc_start(10, SC_NS);
  lua.safe_script("sampled:stop()");

  // The read and its 6 ns latency fall in the second interval only.
  if (sink->samples.size() < 2)
    LV_FATAL("Expected at least 2 samples, got {}", sink->samples.size());
  for (std::size_t i = 0; i < sink->samples.size(); ++i) {
    const auto &sample = sink->samples[i];
    const std::vector<Real> expected =
        i == 1 ? std::vector<Real>{1, 6000} : std::vector<Real>{0, 0};
    if (sample.begin != sc_time(5.0 * i, SC_NS) || sample.values != expected)
      LV_FATAL("Sample {} from {} holds {} reads and {} ps", i,
               sample.begin.to_string(), sample.values[0], sample.values[1]);
  }
}

// One monitor's two links on one path: the forwarder passes the payload from
// the first link to the second while it is still in flight on the first.
// LV_FATAL logs its message, which the test's pass_outputs match.
void check_series() {
  sc_clock clock("clock", 10, SC_NS);
  const Monitor monitor = MakeMonitor("monitor", "{}", clock);
  Initiator initiator("initiator");
  Forwarder forwarder("forwarder");
  Target target("target");
  initiator.socket.bind(*monitor.from);
  forwarder.out.bind(*monitor.from);
  monitor.To(&forwarder.in);
  monitor.To(&target.socket);
  sc_start(SC_ZERO_TIME);

  Payload payload;
  payload.Set(tlm::TLM_READ_COMMAND, 0x40);
  try {
    initiator.Send(payload.trans, SC_ZERO_TIME);
  } catch (const std::exception &) {
    return;
  }
  LV_FATAL("One transaction crossed two links of one monitor unnoticed");
}

}  // namespace

int sc_main(int argc, char *argv[]) {
  const std::string scenario = argc > 1 ? argv[1] : "";
  try {
    if (scenario == "allocations") {
      check_allocations();
    } else if (scenario == "coarse") {
      check_coarse();
    } else if (scenario == "boundary") {
      check_boundary();
    } else if (scenario == "series") {
      check_series();
    } else {
      std::cerr << "Unknown scenario: " << scenario << '\n';
      return 1;
    }
    std::cout << "Pass!\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
