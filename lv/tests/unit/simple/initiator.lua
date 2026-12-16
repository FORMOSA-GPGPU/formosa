-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local sc = require("sc")
local simple = require("simple")

-- Check payload addresses near 2^31 and 2^32 through both initiators.
-- Also check that simple.Initiator matches the poll value 0x80000001.
-- Truncated addresses match no XBar window.

local period = sc.time(1, sc.time_unit.NS)
local clock = sc.clock("clock", period)

local bases = { 0x80000000, 0x100000000 }
local xbar = simple.XBar("xbar", 2, {
  { addr = bases[1], size = 0x100 },
  { addr = bases[2], size = 0x100 },
})
xbar.clock = clock

local memories = {}
for n in ipairs(bases) do
  memories[n] = simple.Memory("memory" .. n, { size = 0x100 })
  memories[n].clock = clock
  xbar.mem_side[n].target = memories[n].port
end

local blocking = simple.Initiator("blocking")
blocking.clock = clock
blocking.target = xbar.core_side[1].port
local outstanding = simple.OutstandingInitiator("outstanding")
outstanding.target = xbar.core_side[2].port
local initiators = { blocking, outstanding }

local function equal(actual, expected, what)
  assert(actual and #actual == #expected, what .. ": missing or wrong-sized data")
  for i, value in ipairs(expected) do
    assert(actual[i] == value, what .. ": wrong data")
  end
end

local function completed(count)
  for _ = 1, 1024 do
    if blocking:completed_count() == count and outstanding:completed_count() == count then
      return
    end
    sc.start(period)
  end
  error("timed out waiting for all responses")
end

sc.start(sc.ZERO_TIME)
for master, initiator in ipairs(initiators) do
  for target, base in ipairs(bases) do
    initiator:add_payload({ addr = base + 0x40 + master * 4, data = { master, target } })
  end
end
completed(2)
for master in ipairs(initiators) do
  for target in ipairs(bases) do
    equal(memories[target]:read_bytes(0x40 + master * 4, 2), { master, target }, "write")
  end
end

for master in ipairs(initiators) do
  for target in ipairs(bases) do
    memories[target]:write_bytes(0x80 + master * 4, { 0xa0 + master, 0xb0 + target })
  end
end
for master, initiator in ipairs(initiators) do
  for _, base in ipairs(bases) do
    initiator:add_payload({ addr = base + 0x80 + master * 4, size = 2 })
  end
end
completed(4)
-- OutstandingInitiator returns read data in response order.
for master, initiator in ipairs(initiators) do
  local seen = {}
  for _ in ipairs(bases) do
    local data = initiator:get_read_data()
    assert(data and #data == 2 and data[1] == 0xa0 + master, "read: missing or wrong data")
    local target = data[2] - 0xb0
    assert(bases[target] and not seen[target], "read: wrong data")
    seen[target] = true
  end
end

-- Poll pauses the simulation once the 64-bit word matches the value.
memories[2]:write_bytes(0xc0, { 0x01, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00 })
local start = sc.time_stamp() / period
blocking:add_payload({ poll = true, addr = bases[2] + 0xc0, value = 0x80000001 })
sc.start(1000 * period)
assert(sc.time_stamp() / period - start < 1000, "poll never matched")
