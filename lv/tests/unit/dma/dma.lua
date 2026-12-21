-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0
--
-- Dual-port DMA unit test.
--
-- Bench topology (one engine, two memories; built once per engine configuration):
--
--                  ┌───────────┐
--                  │ Initiator │  (programs CSR / polls STATUS)
--                  └─────┬─────┘
--                        │
--        ◄───┬───────────▼───────────┬───►  xbar
--            │           │           │
--       ┌────▼────┐ ┌────▼────┐ ┌────▼────┐
--       │   DMA   │ │  mem0   │ │  mem1   │
--       │ CSR@0x0 │ │ @0x100  │ │ @0x200  │
--       └─┬────┬──┘ └─────────┘ └─────────┘
--         │    │
--         │    └── port1 ──► xbar ──► mem1
--         └────── port0 ──► xbar ──► mem0
--
-- SIZE > 0: port0 → port1 (mem0 → mem1)
-- SIZE < 0: port1 → port0 (mem1 → mem0)
--
-- System-level Host/Device DMA are two instances of this class with different
-- port bindings; this test covers the dual-port engine itself.

local dma = require("dma")
local nic = require("nic")
local sc = require("sc")
local simple = require("simple")

local period = sc.time(10, sc.time_unit.NS)
local clock = sc.clock("clock", period)

-- A pipelined link: requests in flight overlap its latency, as on a system
-- fabric.
local link_timing = {
  period = period,
  forward_cycles = 3,
  response_cycles = 1,
  bytes_per_cycle = 16,
}

-- mem0 @0x100, mem1 @0x200, mem2 @0x300; 0x400 and above are unmapped.
-- `mem1_latency` makes mem1 slower than its neighbours. `mem1_size` leaves the
-- rest of mem1's window unbacked, so an access there fails after that latency.
local function make_bench(tag, engine_param, mem1_latency, mem1_size)
  local function mem_param(latency, size)
    return { size = size or 0x100, latency = latency, fifo_size = 1 }
  end
  local bench = {
    initiator = simple.Initiator(tag .. "_initiator"),
    engine = dma.DMA(tag .. "_dma", engine_param),
    mem0 = simple.Memory(tag .. "_mem0", mem_param(1)),
    mem1 = simple.Memory(tag .. "_mem1", mem_param(mem1_latency or 1, mem1_size)),
    mem2 = simple.Memory(tag .. "_mem2", mem_param(1)),
    xbar = nic.XBar(tag .. "_xbar", 3, {
      { addr = 0x0, size = 0x28 },
      { addr = 0x100, size = 0x100 },
      { addr = 0x200, size = 0x100 },
      { addr = 0x300, size = 0x100 },
    }, link_timing),
  }
  bench.initiator.clock = clock
  bench.mem0.clock = clock
  bench.mem1.clock = clock
  bench.mem2.clock = clock

  bench.xbar.mem_side[1].target = bench.engine.slave_port
  bench.xbar.mem_side[2].target = bench.mem0.port
  bench.xbar.mem_side[3].target = bench.mem1.port
  bench.xbar.mem_side[4].target = bench.mem2.port
  bench.engine.port0_target = bench.xbar.core_side
  bench.engine.port1_target = bench.xbar.core_side
  bench.initiator.target = bench.xbar.core_side
  return bench
end

-- The default engine moves whole 64-byte blocks.
local default = make_bench("default", { fifo_size = 4 })
-- The same block size on both ports.
local function blocks(size) return { port0_block_size_bytes = size, port1_block_size_bytes = size } end
local function with(param, extra)
  for key, value in pairs(extra) do
    param[key] = value
  end
  return param
end
-- Whole 32-byte blocks, for a platform with smaller cache blocks.
local small_block = make_bench("small_block", with(blocks(32), { fifo_size = 4 }))
-- 8-byte blocks cut a small copy into many transactions, with one or four in
-- flight; mem1 is slow so a transaction to it can finish after a later one to
-- mem2.
local serial = make_bench("serial", with(blocks(8), { fifo_size = 4 }), 20)
local deep = make_bench("deep", with(blocks(8), { fifo_size = 4, max_outstanding = 4 }), 20)
-- The in-flight limit has no upper bound; the port FIFOs grow with it.
local wider = make_bench("wider", with(blocks(8), { fifo_size = 4, max_outstanding = 32 }), 20)
-- Slow mem1 backs only 0x200-0x27f, so a read at 0x280 fails late.
local late = make_bench("late", with(blocks(8), { fifo_size = 4 }), 20, 0x80)
-- Port 0's memory has no blocks; port 1's has 64-byte blocks.
local unblocked_port0 = make_bench(
  "unblocked_port0",
  { fifo_size = 4, port0_block_size_bytes = 0, port1_block_size_bytes = 64 }
)

-- LV_FATAL rejects a negative block size, and two ports without blocks, which
-- leave a transaction unbounded.
assert(
  not pcall(dma.DMA, "bad_dma", { port0_block_size_bytes = 0, port1_block_size_bytes = 0 }),
  "two block sizes of 0 must be rejected"
)
assert(
  not pcall(dma.DMA, "bad_dma", { port0_block_size_bytes = -64 }),
  "a negative block size must be rejected"
)

-- Encode a Lua number as little-endian int64/uint64 without using 2^64
-- (IEEE doubles cannot represent all integers near 2^64).
local function u64_le(value)
  local lo
  local hi
  if value >= 0 then
    lo = value % 0x100000000
    hi = math.floor(value / 0x100000000) % 0x100000000
  else
    local n = -value
    lo = n % 0x100000000
    hi = math.floor(n / 0x100000000) % 0x100000000
    -- two's complement of (hi:lo)
    lo = (0x100000000 - lo) % 0x100000000
    if lo == 0 then
      hi = (0x100000000 - hi) % 0x100000000
    else
      hi = (0x100000000 - hi - 1) % 0x100000000
    end
  end
  local bytes = {}
  for i = 1, 4 do
    bytes[i] = lo % 256
    lo = math.floor(lo / 256)
  end
  for i = 5, 8 do
    bytes[i] = hi % 256
    hi = math.floor(hi / 256)
  end
  return bytes
end

-- Issue one request and run until the initiator completes it.
local function request(bench, payload)
  local target = bench.initiator:completed_count() + 1
  bench.initiator:add_payload(payload)
  for _ = 1, 100 do
    sc.start(period)
    if bench.initiator:completed_count() == target then return end
  end
  error("CSR request timed out")
end

local function read_csr(bench, addr)
  request(bench, { addr = addr, size = 8 })
  local data = bench.initiator:get_read_data()
  local value = 0
  local mul = 1
  for i = 1, 8 do
    value = value + data[i] * mul
    mul = mul * 256
  end
  return value
end

local function read_status(bench) return read_csr(bench, 0x20) end

local function assert_bytes(actual, expected, label)
  for i = 1, #expected do
    assert(
      actual[i] == expected[i],
      string.format(
        "%s byte mismatch at %d: got 0x%02x want 0x%02x",
        label,
        i,
        actual[i],
        expected[i]
      )
    )
  end
end

local function total_writes(memory)
  local record = memory.stats:dump_toml():match("total_writes%]([^%[]*)")
  assert(record, "missing total_writes")
  return tonumber(assert(record:match("\nval = ([^\n]+)")))
end

local STATUS_DONE = 2
local STATUS_BUS_ERROR = 3

-- Program one copy, poll until it leaves Busy and return the elapsed time.
local function run_copy(bench, addr0, addr1, size, want_status)
  want_status = want_status or STATUS_DONE
  request(bench, { addr = 0x08, data = u64_le(addr0) })
  request(bench, { addr = 0x10, data = u64_le(addr1) })
  request(bench, { addr = 0x18, data = u64_le(size) })
  local started = sc.time_stamp()
  request(bench, { addr = 0x00, data = u64_le(1) }) -- START
  local status
  for _ = 1, 1000 do
    status = read_status(bench)
    if status ~= 1 then break end -- leaves Busy
  end
  assert(
    status == want_status,
    string.format(
      "DMA ended with status %s, want %d (size %d)",
      tostring(status),
      want_status,
      size
    )
  )
  return sc.time_stamp() - started
end

local function pattern(size, seed)
  local bytes = {}
  for i = 1, size do
    bytes[i] = (i * 37 + seed) % 256
  end
  return bytes
end

local function slice(bytes, first, last)
  local out = {}
  for i = first, last do
    out[#out + 1] = bytes[i]
  end
  return out
end

local function zeros(size)
  local bytes = {}
  for i = 1, size do
    bytes[i] = 0
  end
  return bytes
end

-- Case 1: SIZE > 0, port0 → port1 (mem0 → mem1)
local pattern_fwd = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 }
default.mem0:write_bytes(0x0, pattern_fwd)
default.mem1:write_bytes(0x0, zeros(8))
run_copy(default, 0x100, 0x200, 8)
assert_bytes(default.mem1:read_bytes(0x0, 8), pattern_fwd, "positive SIZE mem1")

-- Case 2: SIZE < 0, port1 → port0 (mem1 → mem0)
local pattern_rev = { 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x01, 0x02 }
default.mem1:write_bytes(0x0, pattern_rev)
default.mem0:write_bytes(0x0, zeros(8))
run_copy(default, 0x100, 0x200, -8)
assert_bytes(default.mem0:read_bytes(0x0, 8), pattern_rev, "negative SIZE mem0")

-- Case 3: an aligned 128-byte copy takes one write per 64-byte block.
do
  local data = pattern(128, 3)
  default.mem0:write_bytes(0x0, data)
  default.mem1:write_bytes(0x0, zeros(128))
  local before = total_writes(default.mem1)
  run_copy(default, 0x100, 0x200, 128)
  assert_bytes(default.mem1:read_bytes(0x0, 128), data, "aligned copy")
  local writes = total_writes(default.mem1) - before
  assert(writes == 2, string.format("aligned copy took %d writes, want 2", writes))
end

-- Case 4: a transaction ends at the next 64-byte block boundary of either side.
-- src 0x110 (block offset 16), dst 0x230 (offset 48), 96 bytes:
-- 16 (dst block end), 32 (src block end), 32 (dst block end), 16 = 4 writes.
do
  local data = pattern(96, 7)
  default.mem0:write_bytes(0x10, data)
  default.mem1:write_bytes(0x00, pattern(0x100, 11))
  local guard_before = default.mem1:read_bytes(0x2f, 1)[1]
  local guard_after = default.mem1:read_bytes(0x90, 1)[1]
  local before = total_writes(default.mem1)
  run_copy(default, 0x110, 0x230, 96)
  assert_bytes(default.mem1:read_bytes(0x30, 96), data, "unaligned copy")
  assert(default.mem1:read_bytes(0x2f, 1)[1] == guard_before, "write before destination")
  assert(default.mem1:read_bytes(0x90, 1)[1] == guard_after, "write past destination")
  local writes = total_writes(default.mem1) - before
  assert(writes == 4, string.format("unaligned copy took %d writes, want 4", writes))
end

-- Case 4b: the configured block size, not 64 bytes, bounds each transaction.
-- src 0x110 (32-byte block offset 16), dst 0x200 (offset 0), 128 bytes: every
-- 32-byte block boundary on either side cuts a 16-byte write, 8 in all; with
-- 64-byte blocks the copy would take 6.
do
  local data = pattern(128, 13)
  small_block.mem0:write_bytes(0x10, data)
  small_block.mem1:write_bytes(0x00, zeros(128))
  local before = total_writes(small_block.mem1)
  run_copy(small_block, 0x110, 0x200, 128)
  assert_bytes(small_block.mem1:read_bytes(0x00, 128), data, "32-byte block copy")
  local writes = total_writes(small_block.mem1) - before
  assert(writes == 8, string.format("32-byte block copy took %d writes, want 8", writes))
end

-- Case 5: four transactions in flight overlap the link round trips that one in
-- flight waits for, so the same copy between fast memories finishes sooner.
do
  local elapsed = {}
  for _, bench in ipairs({ serial, deep }) do
    local data = pattern(128, 13)
    bench.mem0:write_bytes(0x0, data)
    elapsed[bench] = run_copy(bench, 0x100, 0x300, 128)
    assert_bytes(bench.mem2:read_bytes(0x0, 128), data, "pipelined copy")
  end
  assert(
    elapsed[deep] * (1 / 0.75) < elapsed[serial],
    string.format(
      "4 in flight took %s, 1 in flight %s",
      tostring(elapsed[deep]),
      tostring(elapsed[serial])
    )
  )
end

-- Case 6: responses out of order. The copy crosses from slow mem1 into fast
-- mem2, so transactions to mem2 complete before earlier ones to mem1;
-- each must still land at its own destination.
do
  -- Reads out of order: mem1/mem2 → mem0.
  local data = pattern(128, 17)
  deep.mem1:write_bytes(0xc0, slice(data, 1, 64))
  deep.mem2:write_bytes(0x00, slice(data, 65, 128))
  deep.mem0:write_bytes(0x0, zeros(128))
  run_copy(deep, 0x2c0, 0x100, 128)
  assert_bytes(deep.mem0:read_bytes(0x0, 128), data, "out-of-order reads")
  -- Writes out of order: mem0 → mem1/mem2.
  data = pattern(128, 19)
  deep.mem0:write_bytes(0x0, data)
  deep.mem1:write_bytes(0xc0, zeros(64))
  deep.mem2:write_bytes(0x00, zeros(64))
  run_copy(deep, 0x100, 0x2c0, 128)
  assert_bytes(deep.mem1:read_bytes(0xc0, 64), slice(data, 1, 64), "out-of-order writes")
  assert_bytes(deep.mem2:read_bytes(0x00, 64), slice(data, 65, 128), "out-of-order writes")
end

-- Case 7: a bus error with transactions in flight reports BUS_ERROR only once
-- the engine has stopped, so it takes the next copy's CSR writes and START at
-- once, and nothing of the failed copy leaks into the next one.
-- - write: the second write fails while reads from slow mem1 are still in
--   flight, and the next copy starts as soon as BUS_ERROR shows.
-- - read: the source runs past mem2 while writes to slow mem1 are still in
--   flight; none of them may land after BUS_ERROR shows.
local function copy_after_error(label)
  local data = pattern(128, 31)
  deep.mem0:write_bytes(0x80, data)
  deep.mem2:write_bytes(0x00, zeros(128))
  run_copy(deep, 0x180, 0x300, 128)
  assert_bytes(deep.mem2:read_bytes(0x00, 128), data, "copy after a " .. label .. " error")
end

do
  deep.mem1:write_bytes(0x0, pattern(128, 23))
  run_copy(deep, 0x200, 0x3f8, 128, STATUS_BUS_ERROR) -- destination runs past mem2
  copy_after_error("write")
end

do
  deep.mem2:write_bytes(0xe0, pattern(32, 29))
  run_copy(deep, 0x3e0, 0x200, 64, STATUS_BUS_ERROR) -- source runs past mem2
  local writes = total_writes(deep.mem1)
  request(deep, { addr = 0x08, data = u64_le(0x180) })
  assert(read_csr(deep, 0x08) == 0x180, "ADDR0 rejected after a read error")
  for _ = 1, 300 do
    sc.start(period)
  end
  assert(total_writes(deep.mem1) == writes, "a write landed after the read error was reported")
  copy_after_error("read")
end

-- Case 7b: the write fails first and a slow read fails afterwards. The read
-- side's error marker reaches the FIFO as it finishes, and BUS_ERROR waits for
-- it, so the next copy does not inherit it. The copy writes to unmapped 0x400
-- and reads 0x278 (backed) then 0x280 (past what slow mem1 backs).
do
  run_copy(late, 0x278, 0x400, 16, STATUS_BUS_ERROR)
  local data = pattern(8, 41)
  late.mem0:write_bytes(0x0, data)
  late.mem1:write_bytes(0x0, zeros(8))
  run_copy(late, 0x100, 0x200, 8)
  assert_bytes(late.mem1:read_bytes(0x0, 8), data, "copy after a late read error")
end

-- Case 8: the in-flight limit has no upper bound. With 32 in flight, a
-- 256-byte copy in 8-byte blocks into slow mem1 completes intact.
do
  local data = pattern(256, 37)
  wider.mem0:write_bytes(0x0, data)
  wider.mem1:write_bytes(0x0, zeros(256))
  run_copy(wider, 0x100, 0x200, 256)
  assert_bytes(wider.mem1:read_bytes(0x0, 256), data, "32 in flight")
end

-- Case 9: a port of block size 0 never cuts a copy; the other port's blocks
-- alone do, in either direction, so how its addresses sit in 64-byte blocks
-- changes nothing.
do
  -- port0 → port1: src 0x110 (offset 16 in a 64-byte block), dst 0x200
  -- (aligned), 128 bytes. One whole destination block per write: 2 writes,
  -- where cutting at port 0's blocks too would take 4 (48, 16, 48, 16).
  local data = pattern(128, 43)
  unblocked_port0.mem0:write_bytes(0x10, data)
  unblocked_port0.mem1:write_bytes(0x00, zeros(128))
  local before = total_writes(unblocked_port0.mem1)
  run_copy(unblocked_port0, 0x110, 0x200, 128)
  assert_bytes(unblocked_port0.mem1:read_bytes(0x00, 128), data, "unblocked source")
  local writes = total_writes(unblocked_port0.mem1) - before
  assert(writes == 2, string.format("unblocked source took %d writes, want 2", writes))

  -- port0 → port1 into dst 0x230 (offset 48), 96 bytes: port 1's blocks still
  -- cut 16, 64 and 16 bytes, 3 writes, where both ports' blocks cut 4.
  data = pattern(96, 47)
  unblocked_port0.mem0:write_bytes(0x10, data)
  unblocked_port0.mem1:write_bytes(0x00, zeros(0x100))
  before = total_writes(unblocked_port0.mem1)
  run_copy(unblocked_port0, 0x110, 0x230, 96)
  assert_bytes(unblocked_port0.mem1:read_bytes(0x30, 96), data, "unblocked source, offset dst")
  writes = total_writes(unblocked_port0.mem1) - before
  assert(writes == 3, string.format("unblocked source, offset dst took %d writes, want 3", writes))

  -- port1 → port0: src 0x200 (aligned), dst 0x110 (offset 16), 128 bytes.
  -- The block size follows the port, not the read or write side: 2 writes,
  -- one per source block; port 0's blocks would cut 3 (48, 64, 16).
  data = pattern(128, 53)
  unblocked_port0.mem1:write_bytes(0x00, data)
  unblocked_port0.mem0:write_bytes(0x00, zeros(0x100))
  before = total_writes(unblocked_port0.mem0)
  run_copy(unblocked_port0, 0x110, 0x200, -128)
  assert_bytes(unblocked_port0.mem0:read_bytes(0x10, 128), data, "unblocked destination")
  writes = total_writes(unblocked_port0.mem0) - before
  assert(writes == 2, string.format("unblocked destination took %d writes, want 2", writes))
end

print("dma unit test passed")
