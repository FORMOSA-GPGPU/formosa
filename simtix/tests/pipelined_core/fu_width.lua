-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local ilha = require("ilha")
local sc = require("sc")
local simple = require("simple")
local simtix = require("simtix")

-- Run one instruction and ecall on two otherwise identical cores. Comparing
-- active cycles cancels the common fetch, issue and retirement delays.
local unit = ...
local instructions = {
  alu = { 0x93, 0, 0, 0 }, -- addi x1, x0, 0
  mdu = { 0xb3, 0, 0, 2 }, -- mul x1, x0, x0
  fpu = { 0xd3, 0, 0, 0 }, -- fadd.s f1, f0, f0
}
local op = assert(instructions[unit])
local arch = { num_warps = 4, num_lanes = 5 }
local period = sc.time(1, sc.time_unit.NS)
local clock = sc.clock("clock", period)

local function launch(name, width)
  local core = simtix.PipelinedCore(name, arch, {
    num_subcores = 1,
    [unit .. "_parallel_width"] = width,
  })
  local imem = simple.Memory(name .. "_imem", { size = 0x4000, latency = 2 })
  local dmem = simple.Memory(name .. "_dmem", { size = 64, latency = 0 })
  local subcore = core.subcores[1]
  subcore:sched_init(function() return simtix.Lrr(arch) end)
  subcore:lsu_init(function(n) return simtix.SimpleLsu(n, arch) end)
  subcore:arbitrator_init(function(n) return simtix.SimpleArbitrator(n, arch) end)
  core.clock, imem.clock, dmem.clock = clock, clock, clock
  core.imem, subcore.dmem = imem.port, dmem.port

  local wgi = ilha.WGInitializer(name .. "_wgi", {
    warps_per_core = arch.num_warps,
    threads_per_warp = arch.num_lanes,
    wg_resident_limit = 1,
  })
  local host = simple.Initiator(name .. "_host")
  host.clock, host.target, wgi.warp_ctrl_target = clock, wgi.port, core.warp_ctrl
  imem:write_bytes(0x100, { op[1], op[2], op[3], op[4], 0x73, 0, 0, 0 })
  host:add_payload({ addr = 0x08, data = { 0, 1, 0, 0, 0, 0, 0, 0 } }) -- PC
  host:add_payload({ addr = 0x18, data = { arch.num_lanes, 0, 0, 0, 0, 0, 0, 0 } })
  host:add_payload({ addr = 0x00, data = { 1, 0, 0, 0, 0, 0, 0, 0 } }) -- launch
  return { core = core, imem = imem, dmem = dmem, wgi = wgi, host = host }
end

local function active_cycles(system)
  local dump = system.core.stats:dump_toml()
  local function metric(name)
    local record = assert(dump:match("%[[%w_.]*%." .. name .. "%]([^%[]*)"))
    return assert(tonumber(record:match("\nval = ([^\n]+)")))
  end
  assert(metric("total_instret") == 2, "expected the test instruction and ecall to retire")
  return metric("active_cycles")
end

local full = launch("full")
local narrow = launch("narrow", 2)
sc.start(200 * period)
-- Five lanes require three batches at width two and one at the default width.
assert(active_cycles(narrow) - active_cycles(full) == 2, unit .. " failed to issue three batches")
