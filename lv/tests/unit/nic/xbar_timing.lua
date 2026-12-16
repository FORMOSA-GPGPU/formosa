-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local dbg = require("dbg")
local nic = require("nic")
local sc = require("sc")
local simple = require("simple")

local function ns(value) return sc.time(value, sc.time_unit.NS) end
local function until_ns(value) sc.start(ns(value) - sc.time_stamp()) end
local clock = sc.clock("clock", ns(10))
local xbar = nic.XBar("xbar", 4, { { addr = 0, size = 256 }, { addr = 256, size = 256 } }, {
  period = ns(10),
  forward_cycles = 1,
  response_cycles = 1,
  bytes_per_cycle = 16,
})
local a, b = simple.OutstandingInitiator("a"), simple.OutstandingInitiator("b")
a.target, b.target = xbar.core_side, xbar.core_side
local c = simple.OutstandingInitiator("c")
c.target = xbar.core_side
local debugger = dbg.TransportProbe("debugger")
debugger.target = xbar.core_side
local memories = {}
for i = 1, 2 do
  memories[i] = simple.Memory("mem" .. i, { size = 256, latency = 0 })
  memories[i].clock = clock
  xbar.mem_side[i].target = memories[i].port
end

local lt = nic.XBar("lt", 1, { { addr = 0, size = 256 } }, {
  period = ns(10),
  forward_cycles = 2,
  response_cycles = 3,
  bytes_per_cycle = 8,
})
local probe = dbg.TransportProbe("probe")
local target = dbg.TestMemory("target", { size = 256, read_latency = ns(7) })
probe.target, lt.mem_side[1].target = lt.core_side, target.port
sc.start(sc.ZERO_TIME)

local data = {}
for i = 1, 64 do
  data[i] = i
end
-- Offered at 3 ns, the 64-byte write takes eight beats and arrives at 110 ns.
local write = probe:blocking({ command = "write", data = data, delay_ns = 3 })
assert(write.response == "TLM_OK_RESPONSE" and math.abs(write.delay_ns - 140) < 1e-6)
local overlap = probe:blocking({ addr = 63, data = { 0 }, delay_ns = 3 })
assert(overlap.response == "TLM_OK_RESPONSE" and math.abs(overlap.delay_ns - 160) < 1e-6)
assert(target.last_arrival / ns(1) == 110, "overlapping read passed the write at the target")
-- The next read can pass both at the target, even though its response queues behind the first read.
local adjacent = probe:blocking({ addr = 64, data = { 0, 0, 0, 0, 0, 0, 0, 0, 0 }, delay_ns = 3 })
assert(target.last_arrival / ns(1) == 40, "adjacent read stalled behind the write")
assert(adjacent.response == "TLM_OK_RESPONSE" and math.abs(adjacent.delay_ns - 180) < 1e-6)
assert(adjacent.elapsed_ns == 0 and not adjacent.dmi_allowed)
assert(not probe:request_dmi({ addr = 0 }).granted and target.dmi_requests == 0)
local debug_write = debugger:debug({ command = "write", addr = 256, data = { 42 } })
assert(debug_write.count == 1 and debug_write.elapsed_ns == 0)
assert(memories[2]:read_bytes(0, 1)[1] == 42)

local count = 0
local function completed() return a:completed_count() + b:completed_count() end
local function expect_at(time, n)
  until_ns(time - 1)
  assert(completed() == count, "early response before " .. time .. " ns")
  until_ns(time + 1)
  count = count + n
  assert(completed() == count, "missing response at " .. time .. " ns")
end

-- A dependent read issued at 31 ns must wait for the edge at 40.
a:add_payload({ addr = 0, size = 4 })
expect_at(30, 1)
a:add_payload({ addr = 0, size = 64 })
expect_at(100, 1)

-- Four cache lines sharing one target return at one line per four cycles.
until_ns(200)
for _ = 1, 2 do
  a:add_payload({ addr = 0, size = 64 })
  b:add_payload({ addr = 64, size = 64 })
end
for time = 260, 380, 40 do
  expect_at(time, 1)
end

-- Disjoint master/target pairs proceed together. Responses from two targets
-- to the same master still share that master's return bandwidth.
until_ns(400)
a:add_payload({ addr = 0, size = 64 })
b:add_payload({ addr = 256, size = 64 })
expect_at(460, 2)
until_ns(500)
a:add_payload({ addr = 0, size = 64 })
a:add_payload({ addr = 256, size = 64 })
expect_at(560, 1)
expect_at(600, 1)

-- Writes consume request bandwidth. Check when bytes become visible at the
-- target as well as when the short acknowledgements reach the initiators.
until_ns(700)
a:add_payload({ addr = 0, data = data })
b:add_payload({ addr = 64, data = data })
local function bytes_written()
  return memories[1]:read_bytes(0, 1)[1] + memories[1]:read_bytes(64, 1)[1]
end
until_ns(749)
assert(bytes_written() == 0)
until_ns(751)
assert(bytes_written() == 1)
expect_at(760, 1)
until_ns(791)
assert(bytes_written() == 2)
expect_at(800, 1)

-- The read address can pass while write data is in flight. The write
-- acknowledgement can then pass while read data is returning.
until_ns(900)
a:add_payload({ addr = 64, data = data })
until_ns(920)
a:add_payload({ addr = 0, size = 64 })
expect_at(960, 1)
expect_at(980, 1)

-- B must finish issuing to X before it can compete for Y. While B waits,
-- C can use idle Y. Check visibility at each output, independent of responses.
until_ns(1000)
a:add_payload({ addr = 128, data = data })
until_ns(1001)
b:add_payload({ addr = 192, data = data })
until_ns(1002)
b:add_payload({ addr = 384, data = { 11 } })
until_ns(1003)
c:add_payload({ addr = 448, data = { 22 } })
until_ns(1031)
assert(memories[2]:read_bytes(192, 1)[1] == 22, "C waited behind an ineligible B")
assert(memories[2]:read_bytes(128, 1)[1] == 0, "B bypassed its own FIFO head")
until_ns(1091)
assert(memories[1]:read_bytes(192, 1)[1] == 1)
assert(memories[2]:read_bytes(128, 1)[1] == 0, "B used two outputs concurrently")
until_ns(1101)
assert(memories[2]:read_bytes(128, 1)[1] == 11)
until_ns(1121)
assert(completed() == count + 3 and c:completed_count() == 1)

-- A different master may read the old value while A's overlapping wide
-- write is still crossing the fabric. The order guarantee is per master.
until_ns(1200)
local replacement = {}
for i = 1, 64 do
  replacement[i] = 100 + i
end
a:add_payload({ addr = 0, data = replacement })
until_ns(1210)
c:add_payload({ addr = 4, size = 4 })
until_ns(1241)
local independent_read = assert(c:get_read_data(), "different master's read stalled")
assert(independent_read[1] == 5, "different master's read waited for the write")
until_ns(1261)
assert(memories[1]:read_bytes(4, 1)[1] == 105)

-- The read crosses both writes. Delivering the first one alone is insufficient.
until_ns(1300)
c:add_payload({ addr = 64, data = data })
c:add_payload({ addr = 64, data = replacement })
c:add_payload({ addr = 68, size = 4 })
until_ns(1421)
local after_both = assert(c:get_read_data(), "dependent read did not complete")
assert(after_both[1] == 105, "read passed the second overlapping write")
print("Pass!")
