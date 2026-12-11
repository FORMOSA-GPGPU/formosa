// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

// Shared by the scenarios of lv-stats-sampler-test, whose stats_sampler.cc
// counts the heap allocations of the whole binary.

#pragma once

#include <systemc.h>

#include <cstddef>
#include <functional>

namespace stats_test {

/**
 * @brief Calls @p start, which starts samplers, simulates @p duration and
 * returns how often the samplers' callbacks allocated, sinks included.
 */
std::size_t count_sampling_allocations(const std::function<void()> &start,
                                       sc_time duration);

void check_jsonl_allocations();

}  // namespace stats_test
