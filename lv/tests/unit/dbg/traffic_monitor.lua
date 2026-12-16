-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local dbg = require("dbg")
local sc = require("sc")

-- A TrafficMonitor counts each read and write in the range holding its
-- address, or in "other", once its response takes effect on any path the
-- target can answer on; without ranges, in its own group alone; and on
-- several links, the traffic of all of them. Its latency runs between the request's and the
-- response's effective times, annotated delays included; the latency formulas
-- count it in cycles of the monitor's clock. dbg/pass_through.lua checks that
-- the monitor passes every call on unchanged.

local CYCLE_NS = 2
local clock = sc.clock("clock", sc.time(CYCLE_NS, sc.time_unit.NS))
local RANGES = {
  { name = "low", addr = 0x100, size = 0x100 },
  { name = "high", addr = 0x1000, size = 0x10 },
}

-- Each case puts a monitor between the endpoints of a PassThroughTester whose
-- target answers on one path with the given latency.
local function make(name, param, ranges)
  local tester = dbg.PassThroughTester(name .. "_tester", param)
  local monitor = dbg.TrafficMonitor(name, { ranges = ranges or RANGES })
  monitor.clock = clock
  tester.to = monitor.from
  monitor.to = tester.from
  return { name = name, tester = tester, monitor = monitor }
end

-- Requests that the tester sends with 3 ns of annotated delay land in each
-- range: the first and last byte of "low" and "high", and just past "low".
local complete = make("complete", { mode = "complete", added_delay_ns = 6 })
local update = make("update", { mode = "update", added_delay_ns = 4 })
local later = make("later", { mode = "respond_later", response_latency_ns = 10 })
local whole = make("whole", { mode = "respond_later", response_latency_ns = 10 }, {})
-- One monitor on two links, which answer after 4 ns and 10 ns.
local pair = { name = "pair", monitor = dbg.TrafficMonitor("pair", { ranges = {} }) }
pair.monitor.clock = clock
pair.testers = {
  dbg.PassThroughTester("pair_tester0", { mode = "update", added_delay_ns = 4 }),
  dbg.PassThroughTester("pair_tester1", { mode = "respond_later", response_latency_ns = 10 }),
}
for _, tester in ipairs(pair.testers) do
  tester.to = pair.monitor.from
end
for _, tester in ipairs(pair.testers) do
  pair.monitor.to = tester.from
end

-- Ranges must be named, non-empty and disjoint, and leave "other" free.
local function rejects(ranges, case)
  local ok = pcall(function() dbg.TrafficMonitor("invalid_" .. case, { ranges = ranges }) end)
  assert(not ok, case .. " must be rejected")
end
rejects({ { name = "other", addr = 0, size = 1 } }, "reserved")
rejects({ { name = "empty", addr = 0, size = 0 } }, "empty")
rejects({
  { name = "a", addr = 0x100, size = 0x10 },
  { name = "b", addr = 0x10f, size = 0x10 },
}, "overlap")
rejects({
  { name = "a", addr = 0x100, size = 0x10 },
  { name = "a", addr = 0x200, size = 0x10 },
}, "duplicate")

sc.start(sc.ZERO_TIME)

-- A statistic's value, from the monitor's dump.
local function value(case, path)
  local section = case.name .. "." .. path
  local record =
    case.monitor.stats:dump_toml():match("%[" .. section:gsub("([^%w])", "%%%1") .. "%]([^%[]*)")
  assert(record, "missing statistic " .. section)
  local text = assert(record:match("\nval = ([^\n]+)"), "missing value " .. section)
  return tonumber(text)
end

local function check(result, what)
  assert(result.ok, what .. ": " .. result.reason)
  return result
end

local function settle(case, what)
  sc.start(sc.time(40, sc.time_unit.NS))
  check(case.tester:check_responses(), what .. " response")
end

local function expect(case, path, expected)
  local actual = value(case, path)
  assert(
    math.abs(actual - expected) < 1e-9,
    string.format("%s.%s: %s, expected %s", case.name, path, actual, expected)
  )
end

for _, case in ipairs({ complete, update, later, whole }) do
  local tester = case.tester
  check(tester:read({ addr = 0x100, data = { 0, 0, 0, 0 }, delay_ns = 3 }), "read at low")
  settle(case, "read at low")
  check(tester:write({ addr = 0x1ff, data = { 1 }, delay_ns = 3 }), "write at the end of low")
  settle(case, "write at the end of low")
  check(tester:read({ addr = 0x200, data = { 0, 0 }, delay_ns = 3 }), "read past low")
  settle(case, "read past low")
  check(tester:write({ addr = 0x100f, data = { 2 }, delay_ns = 3 }), "write at the end of high")
  settle(case, "write at the end of high")
end

for i, tester in ipairs(pair.testers) do
  check(tester:read({ addr = 0x100, data = { 0, 0, 0, 0 }, delay_ns = 3 }), "read on link " .. i)
  settle({ tester = tester }, "read on link " .. i)
end

-- b_transport answers after the target's added delay, and the write counts
-- once that delay has passed.
check(
  complete.tester:write_blocking({ addr = 0x1000, data = { 3, 4, 5 }, delay_ns = 7 }),
  "blocking write at high"
)
expect(complete, "high.writes", 1)
sc.start(sc.time(20, sc.time_unit.NS))

-- Latency in ns of each case's responses.
for _, case in ipairs({ { complete, 6 }, { update, 4 }, { later, 10 } }) do
  local c, ns = case[1], case[2]
  local ps = ns * 1000
  local cycles = ns / CYCLE_NS
  expect(c, "low.reads", 1)
  expect(c, "low.read_bytes", 4)
  expect(c, "low.read_latency_ps", ps)
  expect(c, "low.writes", 1)
  expect(c, "low.write_bytes", 1)
  expect(c, "low.write_latency_ps", ps)
  expect(c, "low.read_latency", cycles)
  expect(c, "low.avg_read_latency", cycles)
  expect(c, "other.reads", 1)
  expect(c, "other.read_bytes", 2)
  expect(c, "other.writes", 0)
  expect(c, "high.reads", 0)
  expect(c, "reads", 2)
  expect(c, "read_bytes", 6)
  expect(c, "read_latency_ps", 2 * ps)
  expect(c, "read_latency", 2 * cycles)
  expect(c, "avg_read_latency", cycles)
end
expect(update, "high.writes", 1)
expect(update, "high.write_bytes", 1)
expect(later, "write_latency", 2 * 10 / CYCLE_NS)
-- The blocking write adds to the complete case's writes in "high".
expect(complete, "high.writes", 2)
expect(complete, "high.write_bytes", 4)
expect(complete, "high.write_latency_ps", 2 * 6000)
expect(complete, "high.avg_write_latency", 6 / CYCLE_NS)
expect(complete, "writes", 3)
expect(complete, "write_bytes", 5)
expect(complete, "avg_write_latency", 6 / CYCLE_NS)
-- Without ranges, the monitor's group holds the counts and no sub-group.
expect(whole, "reads", 2)
expect(whole, "read_bytes", 6)
expect(whole, "writes", 2)
expect(whole, "write_bytes", 2)
expect(whole, "read_latency_ps", 2 * 10000)
expect(whole, "avg_read_latency", 10 / CYCLE_NS)
expect(whole, "write_latency", 2 * 10 / CYCLE_NS)
assert(
  not whole.monitor.stats:dump_toml():find("%[whole%.[%w_]+%."),
  "a monitor without ranges has sub-groups"
)
-- A monitor on two links counts the reads of both.
expect(pair, "reads", 2)
expect(pair, "read_bytes", 8)
expect(pair, "read_latency_ps", 4000 + 10000)
expect(pair, "avg_read_latency", (4 + 10) / 2 / CYCLE_NS)

print("Pass!")
