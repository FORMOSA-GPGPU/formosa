-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

-- System overrides for --system-config: how each pipelined SM and the caches
-- use their time and the memory system, sampled every 1000 cycles.
return {
  trace = {
    stats = {
      period_cycles = 1000,
      select = {
        "SM*.PipelinedCore.total_instret",
        "SM*.PipelinedCore.ipc",
        "SM*.PipelinedCore.issue_rate",
        "SM*.PipelinedCore.*_stall_ratio",
        "SM*.PipelinedCore.scoreboard_stall_with_*_ratio",
        "SM*.PipelinedCore.collect_queue_full_stall_cycles",
        "SM*.PipelinedCore.backends__*.lsu.total_stack_line_request",
        "SM*.PipelinedCore.backends__*.lsu.total_non_stack_line_request",
        "SM*.LocalMem.total_reads",
        "SM*.LocalMem.total_writes",
        "SM*.DCache.hit_rate",
        "SM*.DCache.total_misses",
        "L2Cache.hit_rate",
        "L2Cache.total_misses",
      },
    },
  },
}
