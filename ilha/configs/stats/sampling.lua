-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

-- System overrides for --system-config: how each pipelined SM and the caches
-- use their time and the memory system, sampled every 1000 cycles.
return {
  trace = {
    -- The traffic monitors behind each SM's data cache and in front of DRAM.
    traffic = true,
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
        -- What leaves each SM's data cache and what reaches DRAM, in total and
        -- by memory region, what the subcores move to and from the local
        -- memory, and DRAM's traffic in cycles of its peak bandwidth.
        "SM*.DCacheTraffic.**.read_bytes",
        "SM*.DCacheTraffic.**.write_bytes",
        "SM*.DCacheTraffic.**.avg_read_latency",
        "SM*.DCacheTraffic.**.read_latency",
        "SM*.LocalMemTraffic.read_bytes",
        "SM*.LocalMemTraffic.write_bytes",
        "SM*.LocalMemTraffic.avg_read_latency",
        "SM*.LocalMemTraffic.read_latency",
        "DRAMTraffic.**.read_bytes",
        "DRAMTraffic.**.write_bytes",
        "DRAMTraffic.**.avg_read_latency",
        "DRAMTraffic.**.read_latency",
        "DRAMTraffic.*peak_bandwidth_cycles",
      },
    },
  },
}
