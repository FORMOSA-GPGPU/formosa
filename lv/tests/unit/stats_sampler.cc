// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

// Checks where stats.Sampler places its interval boundaries. Lua builds the
// samplers, as ilha does, and C++ sinks record what they receive.

#include "stats_sampler.h"

#include <liblv/binding.h>
#include <liblv/log.h>
#include <liblv/statistics.h>
#include <liblv/stats/sink.h>
#include <systemc.h>

#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <vector>

namespace {
// Heap allocations made while counting is on.
std::size_t allocations = 0;
bool counting = false;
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
using lv::stats::Metric;
using lv::stats::Real;

/** @brief Records every interval a sampler sends, as the selection reads it. */
struct RecordingSink : lv::stats::Sink {
  struct Record {
    sc_time begin;
    sc_time end;
    std::vector<Real> values;
  };
  std::string name;
  std::optional<lv::stats::Selection> selection;
  std::vector<Record> samples;
  int opened = 0;
  int closed = 0;

  explicit RecordingSink(std::string name) : name(std::move(name)) {}
  void open(const lv::stats::Selection &selected) override {
    selection = selected;
    ++opened;
  }
  void emit(sc_time begin, sc_time end, const Group &delta) override {
    samples.push_back({begin, end, selection->values(delta)});
  }
  void close() override { ++closed; }
};

/** @brief Expected samples: interval bounds in ns and one value per output. */
struct Expected {
  double begin_ns;
  double end_ns;
  std::vector<Real> values;
};

void expect_samples(const RecordingSink &sink,
                    const std::vector<Expected> &expected) {
  if (sink.samples.size() != expected.size()) {
    LV_FATAL("{}: expected {} samples, got {}", sink.name, expected.size(),
             sink.samples.size());
  }
  for (size_t i = 0; i < expected.size(); ++i) {
    const auto &got = sink.samples[i];
    const auto &want = expected[i];
    if (got.begin != sc_time(want.begin_ns, SC_NS) ||
        got.end != sc_time(want.end_ns, SC_NS)) {
      LV_FATAL("{} sample {}: expected [{} ns, {} ns), got [{}, {})", sink.name,
               i, want.begin_ns, want.end_ns, got.begin.to_string(),
               got.end.to_string());
    }
    if (got.values.size() != want.values.size()) {
      LV_FATAL("{} sample {}: expected {} values, got {}", sink.name, i,
               want.values.size(), got.values.size());
    }
    for (size_t v = 0; v < want.values.size(); ++v) {
      if (got.values[v] != want.values[v]) {
        LV_FATAL("{} sample {} output {}: expected {}, got {}", sink.name, i,
                 sink.selection->outputs()[v].path, want.values[v],
                 got.values[v]);
      }
    }
  }
}

/** @brief Builds a sampler in Lua, as ilha does, with @p sink. */
void make_sampler(const std::string &name, const Group &root, sc_clock &clock,
                  uint64_t cycles, const std::string &select,
                  const std::shared_ptr<lv::stats::Sink> &sink) {
  auto &lua = lv::Runtime();
  lua["root"] = root;
  lua["clock"] = &clock;
  lua["sink"] = sink;
  lua["cycles"] = cycles;
  lua.safe_script(name +
                  " = require('stats').Sampler(root, clock, {period_cycles = " +
                  "cycles, select = " + select + "})\n" + name +
                  ":add_sink(sink)\n" + name + ":start()");
}

void run(const std::string &script) { lv::Runtime().safe_script(script); }

/**
 * @brief Counts each rising edge twice: at the edge and one delta cycle later.
 */
SC_MODULE(Ticker) {
  sc_in<bool> clock;
  sc_event delta;
  Group stats{"ticker"};
  Metric edges{&stats, "edges", ""};
  Metric deltas{&stats, "deltas", ""};

  SC_CTOR(Ticker) {
    SC_METHOD(OnEdge);
    sensitive << clock.pos();
    dont_initialize();
    SC_METHOD(OnDelta);
    sensitive << delta;
    dont_initialize();
  }
  void OnEdge() {
    ++edges;
    delta.notify(SC_ZERO_TIME);
  }
  void OnDelta() { ++deltas; }
};

// A boundary covers every update before it, including later delta cycles,
// and none at its own time. Samplers with different periods run side by side,
// and overlapping patterns sample each statistic once, in pattern order.
void check_boundaries() {
  sc_clock clock("clock", 10, SC_NS);
  Ticker ticker("ticker");
  ticker.clock(clock);
  ticker.stats.add_formula<Real>("ratio", "", ticker.deltas / ticker.edges);
  // As in ilha, a first run ends elaboration before sampling starts.
  sc_start(10, SC_NS);
  auto every_four = std::make_shared<RecordingSink>("every_four");
  auto every_three = std::make_shared<RecordingSink>("every_three");
  make_sampler("every_four", ticker.stats, clock, 4, R"({"edges", "*"})",
               every_four);
  make_sampler("every_three", ticker.stats, clock, 3, R"({"edges"})",
               every_three);
  sc_start(100, SC_NS);
  sc_stop();

  const std::vector<std::string> paths{"edges", "deltas", "ratio"};
  const auto &outputs = every_four->selection->outputs();
  if (outputs.size() != paths.size())
    LV_FATAL("Sampler selected {} outputs", outputs.size());
  for (size_t i = 0; i < paths.size(); ++i) {
    if (outputs[i].path != paths[i])
      LV_FATAL("Output {} is {}", i, outputs[i].path);
  }
  // Rising edges at 0, 10, ..., 100 ns; the run stops before the edge at 110.
  expect_samples(
      *every_four,
      {{10, 50, {4, 4, 1}}, {50, 90, {4, 4, 1}}, {90, 110, {2, 2, 1}}});
  expect_samples(
      *every_three,
      {{10, 40, {3}}, {40, 70, {3}}, {70, 100, {3}}, {100, 110, {1}}});
  for (const auto *sink : {every_four.get(), every_three.get()}) {
    if (sink->opened != 1 || sink->closed != 1)
      LV_FATAL("{} opened {} and closed {} times", sink->name, sink->opened,
               sink->closed);
  }
}

// stop() ends sampling with a last interval, once. A period that SystemC time
// cannot add to the start has no boundary, so its only interval is the last.
void check_stop() {
  sc_clock clock("clock", 10, SC_NS);
  Ticker ticker("ticker");
  ticker.clock(clock);
  sc_start(10, SC_NS);
  auto stopped = std::make_shared<RecordingSink>("stopped");
  auto unbounded = std::make_shared<RecordingSink>("unbounded");
  make_sampler("stopped", ticker.stats, clock, 3, R"({"edges"})", stopped);
  const auto longest =
      std::numeric_limits<sc_time::value_type>::max() / clock.period().value();
  make_sampler("longest", ticker.stats, clock, longest, R"({"edges"})",
               unbounded);
  sc_start(45, SC_NS);
  run("stopped:stop()\nstopped:stop()\nlongest:stop()");
  sc_start(100, SC_NS);
  sc_stop();
  expect_samples(*stopped, {{10, 40, {3}}, {40, 55, {2}}});
  if (stopped->closed != 1) LV_FATAL("Sink closed {} times", stopped->closed);
  expect_samples(*unbounded, {{10, 55, {5}}});
}

void expect_reached(const RecordingSink &sink) {
  for (const auto &sample : sink.samples) {
    if (sample.end > sc_time_stamp()) {
      LV_FATAL("{} sampled up to {} at {}", sink.name, sample.end.to_string(),
               sc_time_stamp().to_string());
    }
  }
}

// sc_start() may return before the next pending activity. A boundary is
// sampled only once SystemC reaches it, so a statistic changed between
// sc_start() calls counts toward the boundaries after it. The last interval
// also holds the changes at its end, whether or not that is a boundary.
void check_finite() {
  sc_clock clock("clock", 10, SC_NS);
  Ticker ticker("ticker");
  ticker.clock(clock);
  Group root("root");
  root.add_sub_group(&ticker.stats);
  Metric extra(&root, "extra", "");
  auto stopped = std::make_shared<RecordingSink>("stopped");
  auto continued = std::make_shared<RecordingSink>("continued");
  make_sampler("stopping", root, clock, 1, R"({"ticker.edges", "extra"})",
               stopped);
  make_sampler("continuing", root, clock, 1, R"({"ticker.edges", "extra"})",
               continued);
  sc_start(13, SC_NS);
  expect_reached(*stopped);
  expect_reached(*continued);
  extra.set(100);
  sc_start(4, SC_NS);
  expect_reached(*continued);
  run("stopping:stop()");
  // The edge at 10 ns belongs to the interval from 10 ns.
  expect_samples(*stopped, {{0, 10, {1, 0}}, {10, 17, {1, 100}}});
  sc_start(3, SC_NS);
  expect_reached(*continued);
  extra.set(200);
  run("continuing:stop()");
  // The run returned at 20 ns before its edge; the change there is in.
  expect_samples(*continued, {{0, 10, {1, 0}}, {10, 20, {1, 200}}});
}
/** @brief Turns allocation counting on or off when its stage arrives. */
struct CountingSwitch : sc_core::sc_stage_callback_if {
  explicit CountingSwitch(bool on) : on(on) {}
  void stage_callback(const sc_core::sc_stage &) override { counting = on; }
  bool on;
};

/**
 * @brief Reads every interval into storage reserved when sampling starts, and
 * looks one statistic up in it, as a sink may within emit().
 */
struct ReadingSink : lv::stats::Sink {
  std::optional<lv::stats::Selection> selection;
  std::vector<Real> values;
  int samples = 0;
  int mismatches = 0;
  void open(const lv::stats::Selection &selected) override {
    selection = selected;
    values.reserve(selected.outputs().size());
  }
  void emit(sc_time, sc_time, const Group &delta) override {
    selection->values(delta, values);
    // The keys fit in std::string's own storage, and the statistic's full
    // name, which does not, is composed only when printed.
    const auto edges = delta.sub_group("PipelinedCore").get("edges");
    if (static_cast<Integer>(edges) != values[0]) ++mismatches;
    ++samples;
  }
};

// Every interval reuses the storage the sampler set up when it started, also
// when an integer formula divides by zero and when a sink looks a statistic
// up in the interval.
void check_allocations() {
  sc_clock clock("clock", 10, SC_NS);
  Ticker ticker("ticker");
  ticker.clock(clock);
  // A name as long as a model's.
  ticker.stats.set_name("PipelinedCore");
  Group root("root");
  root.add_sub_group(&ticker.stats);
  Metric idle(&root, "idle", "");
  // idle never changes, so every interval divides by zero.
  root.add_formula<Integer>("per_idle", "", (ticker.edges + 1) / idle);
  root.add_formula<Real>("per_edge", "", ticker.deltas / ticker.edges);
  auto sink = std::make_shared<ReadingSink>();
  const std::size_t allocated = stats_test::count_sampling_allocations(
      [&] {
        make_sampler("sampled", root, clock, 1,
                     R"({"PipelinedCore.edges", "per_idle", "per_edge"})",
                     sink);
      },
      sc_time(200, SC_NS));
  if (sink->samples < 19) {
    LV_FATAL("Expected a sample every cycle, got {} in 20 cycles",
             sink->samples);
  }
  if (sink->values.size() != 3 || !std::isnan(sink->values[1]))
    LV_FATAL("The formula over zero did not give NaN");
  if (sink->mismatches != 0)
    LV_FATAL("{} lookups read another interval", sink->mismatches);
  if (allocated != 0) {
    LV_FATAL("{} samples allocated {} times", sink->samples, allocated);
  }
  run("sampled:stop()");
}

/** @brief Holds what @p kind takes from the first interval past emit(). */
struct KeepingSink : lv::stats::Sink {
  explicit KeepingSink(std::string kind) : kind(std::move(kind)) {}
  std::string kind;
  std::optional<lv::stats::Expr> expr;
  std::optional<Group> group;
  std::optional<lv::stats::Selection> selection;
  void emit(sc_time, sc_time, const Group &delta) override {
    if (kind == "get") {
      expr = delta.sub_group("ticker").get("edges");
    } else if (kind == "sub_group") {
      group = delta.sub_group("ticker");
    } else if (kind == "select") {
      selection = delta.select({"**"});
    } else {
      LV_FATAL("Unknown kind of handle: {}", kind);
    }
  }
};

// The sampler overwrites one delta every interval, so a sink that holds a
// handle into it past emit() is fatal. LV_FATAL logs the message, which names
// the sampler, and the test's expected output holds it.
void check_kept(const std::string &kind) {
  sc_clock clock("clock", 10, SC_NS);
  Ticker ticker("ticker");
  ticker.clock(clock);
  Group root("root");
  root.add_sub_group(&ticker.stats);
  // No boundary before stop(), whose last interval SystemC does not see.
  make_sampler("kept", root, clock, 1000, R"({"ticker.edges"})",
               std::make_shared<KeepingSink>(kind));
  sc_start(30, SC_NS);
  try {
    run("kept:stop()");
  } catch (const std::exception &) {
    return;
  }
  LV_FATAL("A sink held {} past emit() unnoticed", kind);
}
}  // namespace

// SystemC calls stage callbacks in registration order, so two switches around
// the samplers' callbacks count only what sampling allocates.
std::size_t stats_test::count_sampling_allocations(
    const std::function<void()> &start, sc_time duration) {
  CountingSwitch on(true);
  CountingSwitch off(false);
  allocations = 0;
  sc_core::sc_register_stage_callback(on, sc_core::SC_PRE_TIMESTEP);
  start();
  sc_core::sc_register_stage_callback(off, sc_core::SC_PRE_TIMESTEP);
  sc_start(duration);
  counting = false;
  sc_core::sc_unregister_stage_callback(on, sc_core::SC_PRE_TIMESTEP);
  sc_core::sc_unregister_stage_callback(off, sc_core::SC_PRE_TIMESTEP);
  return allocations;
}

int sc_main(int argc, char *argv[]) {
  const std::string scenario = argc > 1 ? argv[1] : "";
  try {
    run("require('stats')");
    if (scenario == "boundaries") {
      check_boundaries();
    } else if (scenario == "stop") {
      check_stop();
    } else if (scenario == "finite") {
      check_finite();
    } else if (scenario == "allocations") {
      check_allocations();
    } else if (scenario == "jsonl_allocations") {
      stats_test::check_jsonl_allocations();
    } else if (scenario.rfind("kept_", 0) == 0) {
      check_kept(scenario.substr(5));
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
