// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

// Checks that stats.JsonLinesSink writes its header and rows, the gate
// included, from storage it reserved when sampling started. Runs as the
// jsonl_allocations scenario of lv-stats-sampler-test.

#include <liblv/binding.h>
#include <liblv/log.h>
#include <liblv/statistics.h>
#include <systemc.h>
#include <unistd.h>

#include <cstddef>
#include <cstdio>
#include <fstream>
#include <string>

#include "stats_sampler.h"

namespace {
using lv::stats::Group;
using lv::stats::Integer;
using lv::stats::Metric;
using lv::stats::Real;

/** @brief Counts rising edges, under a name as long as a model's. */
SC_MODULE(Counter) {
  sc_in<bool> clock;
  Group stats{"PipelinedCore"};
  Metric edges{&stats, "edges", ""};

  SC_CTOR(Counter) {
    SC_METHOD(OnEdge);
    sensitive << clock.pos();
    dont_initialize();
  }
  void OnEdge() { ++edges; }
};

void run(const std::string &script) { lv::Runtime().safe_script(script); }
}  // namespace

void stats_test::check_jsonl_allocations() {
  sc_clock clock("clock", 10, SC_NS);
  Counter counter("counter");
  counter.clock(clock);
  Group root("root");
  root.add_sub_group(&counter.stats);
  Metric idle(&root, "idle", "");
  // idle never changes, so every row writes null.
  root.add_formula<Integer>("per_idle", "", (counter.edges + 1) / idle);
  root.add_formula<Real>("per_edge", "", counter.edges / counter.edges);
  char path[] = "/tmp/lv_jsonl_XXXXXX";
  const int fd = mkstemp(path);
  if (fd < 0) LV_FATAL("Cannot create {}", path);
  close(fd);
  auto &lua = lv::Runtime();
  lua["root"] = root;
  lua["clock"] = &clock;
  lua["path"] = std::string(path);
  run(R"(jsonl = require("stats").JsonLinesSink(clock, {
    path = path, gate = { "PipelinedCore.edges" } }))");
  const std::size_t allocated = count_sampling_allocations(
      [] {
        run(R"(written = require("stats").Sampler(root, clock, { period_cycles = 1,
          select = { "PipelinedCore.edges", "per_idle", "per_edge" } })
        written:add_sink(jsonl)
        written:start())");
      },
      sc_time(200, SC_NS));
  run("written:stop()");
  std::ifstream file(path);
  std::size_t lines = 0;
  for (std::string line; std::getline(file, line);) ++lines;
  std::remove(path);
  // A header and a row per cycle: the gate let every interval through.
  if (lines < 20) LV_FATAL("Expected a row every cycle, got {} lines", lines);
  if (allocated != 0) {
    LV_FATAL("JSON Lines sampling allocated {} times", allocated);
  }
}
