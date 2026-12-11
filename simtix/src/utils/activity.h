/*
 * SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <liblv/statistics.h>

namespace simtix {

// Per-cycle activity of a pipeline stage or module. Exactly one counter
// advances per recorded cycle, so the three always sum to the cycles observed.
struct Activity : lv::stats::Group {
  Metric busy_cycles;
  Metric idle_cycles;
  Metric blocked_cycles;

  explicit Activity(const char *name = "activity")
      : Group(name),
        LV_STAT(busy_cycles, "Cycles in which work advanced"),
        LV_STAT(idle_cycles, "Cycles with no work held or offered"),
        LV_STAT(blocked_cycles, "Cycles holding work that did not advance") {}

  void Record(bool has_work, bool progressed) {
    if (progressed) {
      busy_cycles++;
    } else if (has_work) {
      blocked_cycles++;
    } else {
      idle_cycles++;
    }
  }
};

}  // namespace simtix
