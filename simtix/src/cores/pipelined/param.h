/*
 * SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <liblv/schema.h>

#include <optional>

#include "cores/pipelined/ghost_param.h"

namespace simtix::pipelined {

class PipelinedCore;

struct Param {
  uint32_t fetch_width = 2;
  uint32_t decode_width = 2;
  uint32_t num_subcores = 2;

  // Frontend
  uint32_t num_fetch_filter_entries = 8;
  bool enable_iwis = true;

  // Ghost scheduler
  bool enable_ghost_scheduler = false;
  GhostParam ghost_param;

  bool pftrace = false;
  // Emit heartbeat every N retired warp instructions; 0 disables it.
  uint64_t heartbeat_frequency = 0;
  std::optional<std::string_view> konata_trace_out = std::nullopt;

  /**
   * @name Backend function units
   * Each unit issues one batch per cycle. A warp takes
   * ceil(num_lanes / parallel_width) batches, including masked-off lanes.
   * With no stalls the last batch leaves latency cycles after it enters.
   * @{
   */
  uint64_t alu_latency = 4;
  std::optional<uint32_t> alu_parallel_width;
  uint64_t mdu_latency = 8;
  std::optional<uint32_t> mdu_parallel_width;
  uint64_t fpu_latency = 15;
  std::optional<uint32_t> fpu_parallel_width;
  /** @} */

  std::optional<uint32_t> max_inflight_mem;

  // clang-format off
  LV_SCHEMA(PipelinedCore, Param,
      LV_FIELD(fetch_width, "Number of fetch requests per cycle"),
      LV_FIELD(decode_width, "Number of decoders"),
      LV_FIELD(num_subcores, "Number of subcores or warp schedulers"),
      LV_FIELD(num_fetch_filter_entries,
               "Number of fetch ring entries: fetch groups in flight until "
               "their first instruction is broadcast"),
      LV_FIELD(enable_iwis, "Whether or not to enable IWIS"),
      LV_FIELD(enable_ghost_scheduler,
               "Whether or not to enable out-of-order ghost scheduler"),
      LV_FIELD(ghost_param, "GhOST scheduler parameters"),
      LV_FIELD(pftrace, "Whether to enable Perfetto trace or not"),
      LV_FIELD(heartbeat_frequency,
               "Heartbeat interval in retired warp instructions. Set to 0 to "
               "disable."),
      LV_FIELD(konata_trace_out, "The path to the Konata trace output file"),
      LV_FIELD(alu_latency, "ALU cycles for one batch of lanes"),
      LV_FIELD(alu_parallel_width,
               "Lanes the ALU accepts per cycle. Defaults to the warp "
               "width."),
      LV_FIELD(mdu_latency, "MDU cycles for one batch of lanes"),
      LV_FIELD(mdu_parallel_width,
               "Lanes the MDU accepts per cycle. Defaults to the warp "
               "width."),
      LV_FIELD(fpu_latency, "FPU cycles for one batch of lanes"),
      LV_FIELD(fpu_parallel_width,
               "Lanes the FPU accepts per cycle. Defaults to the warp "
               "width."),
      LV_FIELD(max_inflight_mem,
               "Maximum memory instructions per backend between issue and "
               "commit. Defaults to the LSU instruction capacity plus its "
               "request FIFO depth. Set to 0 to disable."))
  // clang-format on
};

}  // namespace simtix::pipelined
