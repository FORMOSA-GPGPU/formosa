-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
-- SPDX-License-Identifier: Apache-2.0
--
-- System override used by `xmake perf --insight`: sample every System statistic
-- into a JSON Lines time series for the Formosa Insights viewer. Passed through
-- run_opencl.lua --system-config; benchmark.lua sets the output path and period.

local path = assert(os.getenv("FORMOSA_STATS_SERIES"), "FORMOSA_STATS_SERIES must be set")
local period = tonumber(os.getenv("FORMOSA_STATS_SERIES_PERIOD") or "1024")

return {
  trace = {
    stats = {
      period_cycles = period,
      -- Each period's change; the viewer derives every share from these counts.
      select = { "**" },
      -- Ratio formulas by name: patterns cannot tell a formula from a counter.
      exclude = {
        "**.*_ratio",
        "**.*_rate",
        "**.ipc",
        "**.avg_*",
        "**.*util*",
        "**.*_efficiency",
        "**.instr_sharing_opp",
        -- Per-warp and per-lane arrays: the viewer draws whole cores.
        "**.warp_instret",
        "**.lane_instret",
        "**.committed_*_instr",
        "**.*_instr_time",
        -- Sums of other sampled counters.
        "**.total_*_instr",
        "**.instr_control_flow_flushed",
        -- Lane requests by kind: the viewer draws only their total.
        "**.lsu.*_lane_reqs",
        -- Whole-cache and whole-memory totals: the viewer sums the banks.
        "SM*.DCache.total_*",
        "SM*.DCache.*_misses",
        "SM*.LocalMem.total_*",
        "SM*.LocalMem.fifo_full_events",
        -- Stage-level collect activity: the viewer draws operand collection
        -- per read collect unit (arbitrator.read_cu_*), which the pipelined
        -- arbitrator reports. An arbitrator without them, such as the simple
        -- one, would leave the OC node empty until this line is removed.
        "**.activity.collect.*",
      },
    },
    stats_jsonl = {
      path = path,
      -- Keep only periods in which some core ran; boot and host-side waits
      -- would otherwise dominate the file, above all at small periods.
      gate = { "SM*.PipelinedCore.active_cycles" },
    },
  },
}
