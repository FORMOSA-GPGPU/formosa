// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

// Checks what the Lua trace API writes by decoding the trace file that
// lv::trace::Finish() completes.

#include <liblv/binding.h>
#include <liblv/log.h>
#include <liblv/stats/sink.h>
#include <liblv/trace.h>
#include <systemc.h>
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "perfetto.h"

namespace {

using perfetto::protos::pbzero::DebugAnnotation;
using perfetto::protos::pbzero::Trace;
using perfetto::protos::pbzero::TracePacket;
using perfetto::protos::pbzero::TrackDescriptor;
using perfetto::protos::pbzero::TrackEvent;

void Check(bool condition, const std::string &message) {
  if (!condition) throw std::runtime_error(message);
}

// The scenario's steps, run 10 ns apart. liblv has no `sc` module, so the
// test advances simulated time between steps.
const std::vector<const char *> kSteps = {
    R"(
      local trace = require("trace")
      track = trace.Track("events", false)
      trace.event_begin(track, "test", "plain")

      -- Parent names built at run time, so that Lua may collect them before
      -- the next track names the same parent.
      local function join(a, b) return a .. b end
      first = trace.Track("first", false, join("gro", "up"))
      collectgarbage("collect")
      for i = 1, 10000 do local _ = join("filler", tostring(i)) end
      second = trace.Track("second", false, join("gr", "oup"))
      joined = trace.Track("joined", false, "Cpp")
    )",
    R"(
      local trace = require("trace")
      trace.event_end(track)
      trace.event_begin(track, "test", "with_args", {
        { "ratio", 0.5 }, { "count", 3 }, { "skipped", nil }, { "label", "cmd" },
        { "flag", true }, { "neg", -7 },
      })
    )",
    R"(
      local trace = require("trace")
      trace.event_end(track)
      trace.event_instant(track, "test", "instant", { { "addr", 0x1000 } })

      local function rejects(args)
        return not pcall(trace.event_instant, track, "test", "bad", args)
      end
      assert(rejects({ { 2, 3 } }), "accepted a non-string key")
      assert(rejects({ { "bad", {} } }), "accepted a table value")
      assert(rejects({ bad = 1 }), "accepted a key = value field")
      assert(rejects({ "flat" }), "accepted an argument that is not a pair")
    )",
};

struct IntervalSink final : lv::stats::Sink {
  std::optional<lv::stats::Selection> selected;
  size_t intervals = 0;
  bool closed = false;
  void open(const lv::stats::Selection &selection) override {
    Check(!selected && selection.outputs().size() == 1 &&
              selection.outputs()[0].path == "twice",
          "wrong sink selection");
    selected = selection;
  }
  void emit(sc_time begin, sc_time end,
            const lv::stats::Group &delta) override {
    const sc_time edges[]{SC_ZERO_TIME, sc_time(10, SC_NS), sc_time(20, SC_NS),
                          sc_time(25, SC_NS)};
    Check(!closed && intervals < 3 && begin == edges[intervals] &&
              end == edges[intervals + 1],
          "wrong sink interval");
    const int expected = intervals == 2 ? 7 : 0;
    Check(selected && selected->values(delta).at(0) == 2 * expected &&
              static_cast<int64_t>(delta.get("tail")) == expected,
          "sink lost the formula or its dependency in the delta group");
    ++intervals;
  }
  void close() override {
    Check(!closed && intervals == 3, "sink closed twice or missed an interval");
    closed = true;
  }
};

// Runs the scenario and completes its trace.
void RunScenario(const std::string &prefix) {
  auto &lua = lv::Runtime();
  lua["output_prefix"] = prefix;
  // Before the first track, which starts tracing.
  lua.safe_script("require('trace').settings.output_prefix = output_prefix");
  // The C++ macros share the Lua bindings' writer.
  const auto cpp = lv::trace::CreateSubTrackWithName("Cpp", "cpp", false);
  LV_TRACE_INSTANT(cpp, "test", "cpp_instant",
                   LV_TRACE_ARG("addr", uint64_t{0x1000}),
                   LV_TRACE_ARG("label", "cmd"));
  sc_clock clock("clock", sc_time(10, SC_NS));
  lv::stats::Group root("root");
  lv::stats::Metric count(&root, "sampled_count", "Counted events");
  lv::stats::Metric tail(&root, "tail", "");
  tail += 19;  // Distinguish the delta from the live or captured total.
  // Registered in the reverse of the order they are selected in.
  lv::stats::Group tree("tree"), sm("SM0"), core("core");
  root.add_sub_group(&tree);
  tree.add_sub_group(&sm);
  sm.add_sub_group(&core);
  lv::stats::Metric earlier(&core, "earlier", "");
  lv::stats::Metric later(&core, "later", "");
  // Two sinks of one sampler each receive every interval.
  auto observer = std::make_shared<IntervalSink>();
  auto second = std::make_shared<IntervalSink>();
  lua["observer"] = std::shared_ptr<lv::stats::Sink>(observer);
  lua["second"] = std::shared_ptr<lv::stats::Sink>(second);
  lua["root"] = root;
  lua["clock"] = &clock;
  lua.safe_script(R"(
    local trace = require("trace")
    local stats = require("stats")
    root:add_real_formula("twice", "Events counted twice", root:get("tail") * 2)
    observing = stats.Sampler(root, clock, {period_cycles = 1, select = {"**"}, exclude = {"sampled*", "tail", "tree.**"}})
    observing:add_sink(observer)
    observing:add_sink(second)
    observing:start()
    local config = {period_cycles = 1, select = {"sampled_count", "twice"}}
    sampler = stats.Sampler(root, clock, config)
    sampler:add_sink(trace.CounterSink())
    partial = stats.Sampler(root, clock, {period_cycles = 10, select = {"tail"}})
    partial:add_sink(trace.CounterSink())
    grouped = stats.Sampler(root, clock, {period_cycles = 10, select = {"**.later", "**.earlier"}})
    grouped:add_sink(trace.CounterSink())
    sampler:start()
    partial:start()
    grouped:start()
  )");
  for (size_t step = 0; step < kSteps.size(); ++step) {
    if (step > 0) sc_start(10, SC_NS);
    count += step + 1;
    lua.safe_script(kSteps[step]);
  }
  lua.safe_script("sampler:stop()");
  sc_start(5, SC_NS);
  tail += 7;
  sc_stop();
  Check(observer->closed && second->closed,
        "simulation stop did not close every sink");
  lua.safe_script(
      "observing:stop(); observing, observer, second, sampler, partial, "
      "grouped, clock, root = nil; "
      "collectgarbage('collect')");
  lv::trace::Finish();
}

// A time resolution coarser than 1 ns still gives whole-ns timestamps, and a
// pattern that matches nothing only warns. SystemC fixes its resolution before
// any time exists, so this runs on its own.
void RunCoarse(const std::string &prefix) {
  auto &lua = lv::Runtime();
  lua["output_prefix"] = prefix;
  lua.safe_script("require('trace').settings.output_prefix = output_prefix");
  sc_clock clock("clock", sc_time(20, SC_NS));
  lv::stats::Group root("coarse");
  lv::stats::Metric count(&root, "count", "");
  lua["root"] = root;
  lua["clock"] = &clock;
  lua.safe_script(R"(
    local trace = require("trace")
    local stats = require("stats")
    coarse = stats.Sampler(root, clock, {period_cycles = 1, select = {"missing*", "count"}})
    coarse:add_sink(trace.CounterSink())
    coarse:start()
  )");
  // Each interval's change differs, so each one is written.
  for (int interval = 1; interval <= 3; ++interval) {
    count += interval;
    sc_start(20, SC_NS);
  }
  lua.safe_script(
      "coarse:stop(); coarse, clock, root = nil; collectgarbage('collect')");
  lv::trace::Finish();
}

struct Event {
  uint64_t ts;
  int type;
  std::string name;
  // Annotations in trace order, as name and printed value.
  std::vector<std::pair<std::string, std::string>> args;
  double counter = 0;
};

std::string Value(const DebugAnnotation::Decoder &arg) {
  if (arg.has_int_value()) return "int:" + std::to_string(arg.int_value());
  if (arg.has_uint_value()) return "uint:" + std::to_string(arg.uint_value());
  if (arg.has_double_value()) {
    return "double:" + std::to_string(arg.double_value());
  }
  if (arg.has_bool_value()) {
    return std::string("bool:") + (arg.bool_value() ? "true" : "false");
  }
  if (arg.has_string_value())
    return "string:" + arg.string_value().ToStdString();
  return "?";
}

std::string ReadFile(const std::string &path) {
  std::ifstream file(path, std::ios::binary);
  Check(file.good(), "no trace at " + path);
  return std::string((std::istreambuf_iterator<char>(file)),
                     std::istreambuf_iterator<char>());
}

struct TrackInfo {
  uint64_t uuid;
  uint64_t parent;
  std::string name, description;
  // Whether it shows its children in the order of their ranks.
  bool ordered = false;
  std::optional<int32_t> rank;
};

std::vector<TrackInfo> ReadTracks(const std::string &path) {
  const std::string data = ReadFile(path);
  Trace::Decoder trace(data);
  std::vector<TrackInfo> tracks;
  for (auto it = trace.packet(); it; ++it) {
    TracePacket::Decoder packet(*it);
    if (!packet.has_track_descriptor()) continue;
    TrackDescriptor::Decoder track(packet.track_descriptor());
    tracks.push_back({track.uuid(), track.parent_uuid(),
                      track.name().ToStdString(),
                      track.description().ToStdString(),
                      track.child_ordering() == TrackDescriptor::EXPLICIT,
                      track.has_sibling_order_rank()
                          ? std::optional<int32_t>(track.sibling_order_rank())
                          : std::nullopt});
  }
  return tracks;
}

// Decodes the events on the track named `track_name`.
std::vector<Event> ReadEvents(const std::string &path,
                              const std::string &track_name) {
  const std::string data = ReadFile(path);
  Trace::Decoder trace(data);
  std::map<uint64_t, std::string> track_names;
  std::vector<std::pair<uint64_t, Event>> events;
  for (auto it = trace.packet(); it; ++it) {
    TracePacket::Decoder packet(*it);
    if (packet.has_track_descriptor()) {
      TrackDescriptor::Decoder track(packet.track_descriptor());
      track_names[track.uuid()] = track.name().ToStdString();
    }
    if (packet.has_track_event()) {
      TrackEvent::Decoder event(packet.track_event());
      Event out{
          packet.timestamp(), event.type(), event.name().ToStdString(), {}};
      out.counter = event.double_counter_value();
      for (auto a = event.debug_annotations(); a; ++a) {
        DebugAnnotation::Decoder arg(*a);
        out.args.emplace_back(arg.name().ToStdString(), Value(arg));
      }
      events.emplace_back(event.track_uuid(), std::move(out));
    }
  }
  std::vector<Event> found;
  for (auto &[uuid, event] : events) {
    if (track_names[uuid] == track_name) found.push_back(std::move(event));
  }
  return found;
}

void CheckArguments(const std::vector<Event> &events) {
  Check(events.size() == 5,
        "expected 5 events, got " + std::to_string(events.size()));
  const auto &plain = events[0];
  Check(plain.name == "plain" && plain.ts == 0 &&
            plain.type == TrackEvent::TYPE_SLICE_BEGIN && plain.args.empty(),
        "an event without arguments changed");

  const auto &with_args = events[2];
  const std::vector<std::pair<std::string, std::string>> expected{
      {"ratio", "double:0.500000"},
      {"count", "int:3"},
      {"label", "string:cmd"},
      {"flag", "bool:true"},
      {"neg", "int:-7"}};
  Check(with_args.name == "with_args" && with_args.ts == 10 &&
            with_args.args == expected,
        "slice arguments were not kept in order with their types, or a nil "
        "value was not skipped");

  const auto &instant = events[4];
  Check(instant.name == "instant" && instant.ts == 20 &&
            instant.type == TrackEvent::TYPE_INSTANT &&
            instant.args ==
                std::vector<std::pair<std::string, std::string>>{
                    {"addr", "int:4096"}},
        "instant arguments were lost");
}

void CheckTrackDescriptors(const std::vector<TrackInfo> &tracks) {
  std::map<std::string, std::vector<TrackInfo>> named;
  for (const auto &track : tracks) named[track.name].push_back(track);
  for (const char *name :
       {"group", "Cpp", "Lua", "first", "second", "joined", "cpp", "events"}) {
    Check(named[name].size() == 1, std::string("expected one track named ") +
                                       name + ", got " +
                                       std::to_string(named[name].size()));
  }
  const auto &description = named.at("twice").at(0).description;
  Check(description.find("Events counted twice") != std::string::npos &&
            description.find("(root.tail * 2)") != std::string::npos,
        "formula track lost the model's description or expression");
  Check(named.at("sampled_count").at(0).description == "Counted events",
        "counter track lost its description");
  const auto uuid = [&](const char *name) {
    return named[name][0].uuid;
  };
  const auto parent = [&](const char *name) {
    return named[name][0].parent;
  };
  Check(parent("first") == uuid("group") && parent("second") == uuid("group"),
        "tracks naming the same parent were split");
  Check(parent("joined") == uuid("Cpp") && parent("cpp") == uuid("Cpp"),
        "a Lua track did not join the parent of a C++ track");
  Check(parent("events") == uuid("Lua"),
        "a track without a parent left the Lua group");

  // A counter sink nests a track per stats group under its own Statistics
  // track, and each track shows its children in the order of the patterns
  // that selected them, not by name or registration.
  const auto by_uuid = [&](uint64_t id) -> const TrackInfo & {
    for (const auto &track : tracks)
      if (track.uuid == id) return track;
    throw std::runtime_error("no track with uuid " + std::to_string(id));
  };
  const auto &later = named.at("later").at(0);
  const auto &earlier = named.at("earlier").at(0);
  const auto &core = by_uuid(later.parent);
  const auto &sm = by_uuid(core.parent);
  const auto &tree = by_uuid(sm.parent);
  const auto &statistics = by_uuid(tree.parent);
  Check(earlier.parent == core.uuid && core.name == "core" &&
            sm.name == "SM0" && tree.name == "tree" &&
            statistics.name == "Statistics" && statistics.parent == 0,
        "sampled tracks are not nested by stats group under Statistics");
  Check(statistics.ordered && tree.ordered && sm.ordered && core.ordered &&
            later.rank == 0 && earlier.rank == 1,
        "sampled tracks do not follow the order of the select patterns");
}

void CheckCppArguments(const std::vector<Event> &events) {
  const std::vector<std::pair<std::string, std::string>> expected{
      {"addr", "uint:4096"}, {"label", "string:cmd"}};
  Check(events.size() == 1 && events[0].name == "cpp_instant" &&
            events[0].type == TrackEvent::TYPE_INSTANT &&
            events[0].args == expected,
        "C++ instant arguments changed");
}

}  // namespace

int sc_main(int argc, char *argv[]) {
#if !ENABLE_PERFETTO
  std::cout << "Pass! Perfetto is disabled, so there is no trace to check.\n";
  return 0;
#endif
  const std::string scenario = argc > 1 ? argv[1] : "";
  if (scenario == "coarse") sc_set_time_resolution(10, SC_NS);
  const std::string prefix = (std::filesystem::temp_directory_path() /
                              ("lv-trace-test-" + std::to_string(getpid())))
                                 .string();
  const std::string path = prefix + ".pftrace";
  try {
    if (scenario == "coarse") {
      RunCoarse(prefix);
      const auto samples = ReadEvents(path, "count");
      Check(samples.size() == 3 && samples[0].ts == 0 &&
                samples[0].counter == 1 && samples[1].ts == 20 &&
                samples[1].counter == 2 && samples[2].ts == 40 &&
                samples[2].counter == 3,
            "a 10 ns resolution did not give whole-ns interval starts");
      std::filesystem::remove(path);
      std::cout << "Pass!\n";
      return 0;
    }
    RunScenario(prefix);
    CheckArguments(ReadEvents(path, "events"));
    CheckCppArguments(ReadEvents(path, "cpp"));
    CheckTrackDescriptors(ReadTracks(path));
    const auto tail = ReadEvents(path, "tail");
    Check(ReadEvents(path, "twice").size() == 1, "unchanged counter repeated");
    Check(tail.size() == 1 && tail[0].ts == 0 && tail[0].counter == 7,
          "a stop before the first boundary must flush the final state");
    const auto samples = ReadEvents(path, "sampled_count");
    Check(samples.size() == 2 && samples[0].ts == 0 &&
              samples[0].counter == 1 && samples[1].ts == 10 &&
              samples[1].counter == 5,
          "intervals must exclude activity at intermediate boundaries and "
          "include it at stop");
    std::filesystem::remove(path);
    std::cout << "Pass!\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    std::filesystem::remove(path);
    return 1;
  }
}
