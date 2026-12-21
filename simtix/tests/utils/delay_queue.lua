-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local sc = require("sc")
local simtix = require("simtix")

local argparse = require("argparse")

-- Parameters
local parser = argparse("delay_queue.lua")
parser:option("--latency", "Cycles per batch through the queue"):default(8):convert(tonumber)
parser:option("--ticks-per-output", "Cycles between batches"):default(8):convert(tonumber)
parser:option("--batches", "Batches per item"):default(1):convert(tonumber)
parser:flag("--fill", "Check capacity with the output blocked")
parser:option("--total-issued", "Total number of items to issue"):default(1000):convert(tonumber)
parser:option("--seed", "Random seed"):default(48763):convert(tonumber)

local args = parser:parse({ ... })

local clock = sc.clock("clock", 10, sc.time_unit.NS)
local tester
if args.batches == 1 then
  tester = simtix.DelayQueueTester("tester", args.latency, args.ticks_per_output)
else
  tester = simtix.DelayQueueTester("tester", args.latency, args.ticks_per_output, args.batches)
end
tester.clock = clock
if args.fill then
  -- The head holds the last batch of one item. Later items can be partial.
  local slots = args.latency / args.ticks_per_output
  tester:fill(1 + math.ceil((slots - 1) / args.batches))
else
  tester:test(args.seed, args.total_issued)
end
print("Pass!")
