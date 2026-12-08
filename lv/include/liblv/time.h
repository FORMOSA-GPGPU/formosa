/*
 * SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <sysc/kernel/sc_time.h>

#include <chrono>
#include <cstdint>

namespace lv {

void initialize_elapsed_time();
std::chrono::steady_clock::duration elapsed_duration();
std::chrono::seconds elapsed_time();

/**
 * @brief Simulated @p time in whole ns, truncated, whether SystemC's time
 * resolution is finer or coarser than 1 ns. Time zero is 0 even while the
 * resolution changes.
 */
uint64_t whole_ns(const sc_core::sc_time &time);

}  // namespace lv
