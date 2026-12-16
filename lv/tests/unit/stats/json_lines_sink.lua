-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local sc = require("sc")
local simple = require("simple")
local stats = require("stats")

-- stats.JsonLinesSink writes a header with the period in cycles and each
-- output as JSON strings, then one row per interval from its first cycle, and
-- drops the intervals in which no statistic of its gate patterns moved.

local ns = sc.time_unit.NS
local clock = sc.clock("clock", sc.time(10, ns))
local memory = simple.Memory("memory", { size = 64, latency = 1 })
local initiator = simple.Initiator("initiator")
memory.clock = clock
initiator.clock = clock
initiator.target = memory.port

-- A name that JSON must escape, on a formula that never moves.
local root = stats.Group("root")
local odd = 'count"q\\\n'
root:add_sub_group(memory.stats)
root:add_integer_formula(odd, "Twice the reads", memory.stats:get("total_reads") * 2)
-- Patterns match as fnmatch does, where a backslash escapes.
local odd_pattern = odd:gsub("\\", "\\\\")

local function sampler(gate)
  local path = os.tmpname()
  local s = stats.Sampler(
    root,
    clock,
    { period_cycles = 2, select = { odd_pattern, "memory.total_writes" } }
  )
  s:add_sink(stats.JsonLinesSink(clock, { path = path, gate = gate }))
  s:start()
  return path
end
local every_path = sampler({})
local quiet_path = sampler({ odd_pattern })
local busy_path = sampler({ "memory.*_writes" })
-- A gate that matches no statistic is an error, not a gate that writes every
-- interval.
assert(not pcall(sampler, { "memory.no_*" }), "a gate that matched nothing was accepted")

-- A sink serves one sampler: a second cannot open it, and the first keeps
-- its file.
local shared_path = os.tmpname()
local shared = stats.JsonLinesSink(clock, { path = shared_path })
local first = stats.Sampler(root, clock, { period_cycles = 2, select = { "memory.total_writes" } })
first:add_sink(shared)
first:start()
local second = stats.Sampler(root, clock, { period_cycles = 2, select = { odd_pattern } })
second:add_sink(shared)
assert(not pcall(function() second:start() end), "a second sampler opened a shared sink")

-- One write, in the first period only.
initiator:add_payload({ addr = 4, data = { 1, 0, 0, 0 } })
sc.start(sc.time(95, ns))
sc.stop()

local function lines(path)
  local result = {}
  for line in io.lines(path) do
    table.insert(result, line)
  end
  os.remove(path)
  return result
end

local header = '{"period_cycles":2,"channels":['
  .. '{"path":"count\\"q\\\\\\u000a"},'
  .. '{"path":"memory.total_writes"}]}'

local every = lines(every_path)
assert(every[1] == header, "unexpected header: " .. tostring(every[1]))
assert(every[2] == '{"begin":0,"values":[0,1]}', "first period: " .. tostring(every[2]))
assert(every[3] == '{"begin":2,"values":[0,0]}', "second period: " .. tostring(every[3]))
-- Nine cycles and a half: four whole periods, then the last up to the stop.
assert(#every == 6, "expected five periods, got " .. (#every - 1))
assert(every[6] == '{"begin":8,"values":[0,0]}', "last period: " .. every[6])

local quiet = lines(quiet_path)
assert(#quiet == 1, "a gate that never moved wrote " .. (#quiet - 1) .. " rows")

local busy = lines(busy_path)
assert(#busy == 2 and busy[2] == every[2], "the gate kept " .. (#busy - 1) .. " rows")

local shared_rows = lines(shared_path)
assert(
  shared_rows[1] == '{"period_cycles":2,"channels":[{"path":"memory.total_writes"}]}',
  "shared sink header: " .. tostring(shared_rows[1])
)
assert(#shared_rows == 6 and shared_rows[2] == '{"begin":0,"values":[1]}', "shared sink rows")

print("Pass!")
