// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <liblv/statistics.h>
#include <sysc/kernel/sc_time.h>

namespace lv::stats {

/// Receives interval snapshots synchronously. Callbacks must not advance
/// simulation, modify model state, or call back into the sampler.
class Sink {
 public:
  virtual ~Sink() = default;
  /// Called once at start. Copy the selection handle to read outputs later.
  virtual void open(const Selection &) {}
  /// Delta covers [begin, end), including end only for the final interval.
  /// The sampler overwrites the same delta every interval, so the delta and
  /// every handle into it, from get(), sub_group() or select(), are valid only
  /// during emit(); holding one past it is fatal. A sink that needs a value
  /// later copies it, as Selection::values() does.
  virtual void emit(sc_core::sc_time begin, sc_core::sc_time end,
                    const Group &delta) = 0;
  /// Called at stop, after any final interval.
  virtual void close() {}
};

}  // namespace lv::stats
