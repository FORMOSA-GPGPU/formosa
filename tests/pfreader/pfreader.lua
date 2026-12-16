-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local cp = require("cp")
local dbg = require("dbg")
local nic = require("nic")
local sc = require("sc")
local simple = require("simple")
local trace = require("trace")
local workload = require("workload")

local args = { ... }

trace.settings.streaming = true
trace.settings.file_write_period_ms = 1000
trace.settings.flush_period_ms = 250
trace.settings.flush_period_sc_time = sc.time(100, sc.time_unit.US)
trace.settings.buffer_size_kb = 16384
trace.settings.output_prefix = "cp"

local tb = trace.Track("tb", false)

local cpu = cp.CommandProcessor("cp", 0, { core_trace = false })

local mem_size = 0x200000
local cp_csr_size = 0x38
local cp_csr_base = mem_size + 0x8 * 4 + 0x4
local mem = simple.Memory("memory", {
  size = mem_size,
  latency = 1,
  fifo_size = 1,
  trace = false,
})

local md = dbg.MemoryDebugger("md")

local xbar = nic.XBar("xbar", 2, {
  { addr = 0x0, size = mem_size },
  { addr = mem_size, size = 0x8 * 3 },
  { addr = mem_size + 0x8 * 3, size = 0x4 },
  { addr = cp_csr_base, size = cp_csr_size },
})

local printbuf = simple.PrintBuf("printbuf", 1)
local cp_csr = simple.Memory("cp_csr", { size = cp_csr_size })

local pfreader = simple.PerfettoReader("PerfettoReader", {
  { type = 0, track_name = "SliceTrack", content_name = { "First slice", "Second slice" } },
  { type = 1, track_name = "InstantTrack", content_name = { "First instant", "Second instance" } },
  { type = 2, track_name = "CounterTrack" },
})

local period = sc.time(10, sc.time_unit.NS)
local clock = sc.clock("clock", period)

print("Bind ports")
cpu.clock = clock
mem.clock = clock
printbuf.clock = clock
cp_csr.clock = clock

xbar.mem_side[1].target = mem.port
xbar.mem_side[2].target = pfreader.slave_port
xbar.mem_side[3].target = printbuf.port
xbar.mem_side[4].target = cp_csr.port
cpu.target = xbar.core_side
md.target = xbar.core_side

-- Bind interrupt source
local sig = sc.signal("int")
local gnd = sc.signal("null")
gnd:write(false)
cpu.ext_int(sig)
cpu.sw_int(gnd)
cpu.timer_int(gnd)

local elf = workload.ELF(args[1])
print("Load elf to mem")
sc.start(sc.ZERO_TIME)
assert(md:load_elf(elf))
print("Set PC")
cpu:set_pc(elf.entry)

print("Start simulation")
trace.event_instant(tb, "tb", "Start simulation")
-- Allow the unoptimized guest to finish its shared-driver calls. The test also
-- requires the final "[CP] End" line, so a truncated run cannot pass silently.
sc.start(16 * 1024 * period)
trace.event_instant(tb, "tb", "End sim")

print("End sim")
