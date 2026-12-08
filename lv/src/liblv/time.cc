// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <liblv/time.h>

#include <cmath>
#include <utility>

namespace {

const auto &start_time() {
  static const auto t = std::chrono::steady_clock::now();
  return t;
}

}  // namespace

namespace lv {

void initialize_elapsed_time() { (void)start_time(); }

std::chrono::steady_clock::duration elapsed_duration() {
  return std::chrono::steady_clock::now() - start_time();
}

std::chrono::seconds elapsed_time() {
  return std::chrono::duration_cast<std::chrono::seconds>(elapsed_duration());
}

uint64_t whole_ns(const sc_core::sc_time &time) {
  // Time zero needs no scale. SystemC reports a change of resolution at time
  // zero, before the change applies, so a scale read then would be stale.
  if (time.value() == 0) return 0;
  // A nonzero time exists only once the resolution is fixed, so the scale is
  // computed once. A resolution finer than 1 ns has whole ticks per ns; a
  // coarser one has whole ns per tick, and no tick in sc_time(1, SC_NS).
  static const auto scale = [] {
    const double tick_ns = sc_core::sc_get_time_resolution().to_seconds() * 1e9;
    return tick_ns < 1
               ? std::pair<uint64_t, uint64_t>{std::llround(1 / tick_ns), 1}
               : std::pair<uint64_t, uint64_t>{1, std::llround(tick_ns)};
  }();
  return time.value() / scale.first * scale.second;
}

}  // namespace lv
