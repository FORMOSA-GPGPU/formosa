-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

-- The memory's statistics total its banks' statistics. The banks see
-- unequal traffic, so a total that misses a bank differs.

local BankedMemory = require("simtix.banked_memory")

local LINE = 64
local period = sc.time(1, sc.time_unit.NS)

local initiator = simple.Initiator("initiator")
local memory = BankedMemory("memory", {
  size = 4096,
  num_banks = 2,
  num_froms = 1,
  bank_line_size = LINE,
})
initiator.target = memory.port

local clock = sc.clock("clock", period)
initiator.clock = clock
memory.clock = clock

local function access(payload, label)
  local target = initiator:completed_count() + 1
  initiator:add_payload(payload)
  for _ = 1, 1024 do
    if initiator:completed_count() >= target then return end
    sc.start(period)
  end
  error(label .. " did not complete")
end

-- Bank 0 takes two writes and a read, bank 1 one read.
access({ addr = 0, data = { 1, 2, 3, 4 } }, "bank 0 write")
access({ addr = 2 * LINE, data = { 5, 6, 7, 8 } }, "bank 0 write")
access({ addr = 0, size = 4 }, "bank 0 read")
access({ addr = LINE, size = 4 }, "bank 1 read")

local function metric(toml, path)
  local section = path:gsub("([^%w])", "%%%1")
  local record = assert(toml:match("%[" .. section .. "%]([^%[]*)"), "missing " .. path)
  local value = assert(record:match("\nval = ([^\n]+)"), "missing value " .. path)
  return assert(tonumber(value), "non-numeric value " .. path)
end

local toml = memory.stats:dump_toml()
local expected = { total_reads = 2, total_writes = 2, total_requests = 4 }
for _, name in ipairs({ "total_reads", "total_writes", "total_requests", "fifo_full_events" }) do
  local banks = metric(toml, "memory.bank0." .. name) + metric(toml, "memory.bank1." .. name)
  local total = metric(toml, "memory." .. name)
  assert(total == banks, name .. ": total differs from the banks")
  if expected[name] then
    assert(total == expected[name], name .. ": expected " .. expected[name] .. ", got " .. total)
  end
end
assert(metric(toml, "memory.bank1.total_reads") == 1, "fixture must give bank 1 traffic")

print("Pass!")
