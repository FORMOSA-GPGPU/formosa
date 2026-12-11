-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local Config = require("ilha.config")
local addr = require("ilha.addr_map")
local BankedCache = require("simtix.banked_cache")

local function copy(value)
  if type(value) ~= "table" then return value end
  local result = {}
  for key, item in pairs(value) do
    result[key] = copy(item)
  end
  return result
end
local function sequence(size, first, stride)
  local data = {}
  for i = 0, size - 1 do
    data[#data + 1] = (first + i * stride) % 256
  end
  return data
end

local function assert_bytes_equal(actual, expected, label)
  assert(actual ~= nil, "missing data: " .. label)
  assert(
    #actual == #expected,
    string.format("%s: size mismatch got=%d expected=%d", label, #actual, #expected)
  )

  for i = 1, #expected do
    assert(
      actual[i] == expected[i],
      string.format(
        "%s: byte %d mismatch got=0x%02x expected=0x%02x",
        label,
        i,
        actual[i],
        expected[i]
      )
    )
  end
end

local period = sc.time(1, sc.time_unit.NS)
local clock = sc.clock("clock", period)

-- Compose the ilha-configured L1 D, SM Mux, fab_sys-style XBar and L2.
-- The tested DDR addresses become offsets: L2 caches the normal case and
-- bypasses the translated sm_printbuf window.
local function build(label)
  local initiator = simple.OutstandingInitiator(label .. "_initiator")
  -- Complete the copied L1 D parameters as simtix/lua/pipelined_sm.lua does.
  -- Bank and source counts keep the BankedCache defaults; a line still maps
  -- to one bank.
  local dcache = copy(Config.sm.param.dcache)
  assert(dcache.allow_same_line_bypass_overlap, "ilha L1 D is expected to enable overlap")
  dcache.write_hit_policy = dcache.write_hit_policy or "WriteThrough"
  dcache.block_size_bytes = dcache.block_size_bytes or Config.system.cache_block_size
  dcache.non_cacheable_regions = copy(Config.system:effective_non_cacheable_regions())
  dcache.victim_buffer_entries = dcache.victim_buffer_entries or dcache.mshr_entries
  dcache.controller_pftrace = false
  local l1 = BankedCache(label .. "_l1", dcache)
  local mmio = simple.Initiator(label .. "_mmio")
  mmio.target = l1.mmio_port
  local mux = simple.Mux(label .. "_mux", { fifo_size = 32 })
  local xbar = nic.XBar(label .. "_xbar", 1, {
    { addr = addr.global_mem_base, size = addr.global_mem_size },
  }, { period = period, forward_cycles = 3, response_cycles = 1, bytes_per_cycle = 16 })
  local l2_param = copy(Config.system:shared_cache_param())
  l2_param.mshr_entries = 1
  l2_param.mshr_subentries = 2
  local l2 = simtix.Cache(label .. "_l2", l2_param)
  local memory = simple.Memory(label .. "_memory", {
    size = 0x20000,
    latency = 40,
    fifo_size = 1,
  })
  initiator.target = l1.port
  l1.target = mux.from
  mux.to = xbar.core_side
  xbar.mem_side[1].target = l2.port
  l2.target = memory.port
  l1.clock = clock
  mmio.clock = clock
  l2.clock = clock
  memory.clock = clock
  return {
    initiator = initiator,
    mmio = mmio,
    l1 = l1,
    l2 = l2,
    memory = memory,
    mux = mux,
    xbar = xbar,
  }
end

local ordering = build("ord")
local source = ordering.initiator

local function snapshot_counters()
  local l1 = ordering.l1.stats:dump_toml()
  local l2 = ordering.l2.stats:dump_toml()
  -- Use the same section lookup as lv/tests/unit/statistics.lua.
  local function value(dump, path)
    local section = path:gsub("([^%w])", "%%%1")
    local record = assert(dump:match("%[" .. section .. "%]([^%[]*)"), path)
    return assert(tonumber(record:match("\nval = ([^\n]+)")), path)
  end
  return {
    l1_cached = value(l1, "ord_l1.total_cacheable_requests"),
    l1_bypass = value(l1, "ord_l1.total_non_cacheable_requests"),
    l2_cached = value(l2, "ord_l2.total_cacheable_requests"),
    l2_bypass = value(l2, "ord_l2.total_non_cacheable_requests"),
    primary = value(l2, "ord_l2.primary_misses"),
    secondary = value(l2, "ord_l2.secondary_misses"),
  }
end

local function wait_completed(target, label)
  for _ = 1, 2048 do
    if source:completed_count() == target then return end
    sc.start(period)
  end
  error(label .. " timed out")
end

local function check_chain(label, payloads, expected_reads, route, miss_state)
  local before = snapshot_counters()
  local target = source:completed_count() + #payloads
  for _, payload in ipairs(payloads) do
    source:add_payload(payload)
  end
  wait_completed(target, label)
  -- On this same-line path L2 replies in application order and L1 queues
  -- replies FIFO; OutstandingInitiator does not promise this for other paths.
  for i, expected in ipairs(expected_reads) do
    assert_bytes_equal(source:get_read_data(), expected, label .. " read " .. i)
  end
  assert(source:get_read_data() == nil, label .. " extra read response")

  local delta = snapshot_counters()
  for key, previous in pairs(before) do
    delta[key] = delta[key] - previous
  end
  assert(delta.l1_cached == 0 and delta.l1_bypass == #payloads, label .. " L1 bypass route")
  local cached = route == "cached" and #payloads or 0
  assert(
    delta.l2_cached == cached and delta.l2_bypass == #payloads - cached,
    label .. " L2 " .. route .. " route"
  )
  if miss_state == "cold" then
    assert(delta.primary == 1, label .. " must allocate one primary miss")
    -- A merged request reached L2 before the first refill completed. This
    -- proves L1 overlap without depending on a fixed number of cycles saved.
    assert(delta.secondary >= 1, label .. " must merge a secondary miss to prove L1 overlap")
  elseif miss_state == "warm" then
    assert(delta.primary == 0 and delta.secondary == 0, label .. " must stay warm")
  end
  print(
    string.format(
      "[COUNTERS] %s L1_bypass=%d L2_cached=%d L2_bypass=%d primary=%d secondary=%d",
      label,
      delta.l1_bypass,
      delta.l2_cached,
      delta.l2_bypass,
      delta.primary,
      delta.secondary
    )
  )

  -- Snapshot the four-operation chain before this separate final-state read.
  local final_read = payloads[#payloads]
  source:add_payload(final_read)
  wait_completed(target + 1, label .. " final readback")
  assert_bytes_equal(
    source:get_read_data(),
    expected_reads[#expected_reads],
    label .. " final readback"
  )
  assert(source:get_read_data() == nil, label .. " extra final response")
end

local function check_same_address(label, address, seed, route, miss_state)
  local first = sequence(4, 0x10 * seed, seed)
  local second = sequence(4, 0x10 * (seed + 1), seed + 1)
  check_chain(label, {
    { addr = address, data = first },
    { addr = address, size = 4 },
    { addr = address, data = second },
    { addr = address, size = 4 },
  }, { first, second }, route, miss_state)
end

-- Four queued requests put pressure on two MSHR targets. Their data values
-- check W-R and R-W order; direct W-W order is covered by
-- TestCachedSameAddressOrderDuringMiss in cache_module_hazard_test.cc.
local cached_address = addr.noncache_region_base + 0x40
check_same_address("cached cold", cached_address, 1, "cached", "cold")
check_same_address("cached warm", cached_address, 3, "cached", "warm")

local partial_address = addr.noncache_region_base + 0xc0
local wide = { 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17 }
local upper = { 0x20, 0x21, 0x22, 0x23 }
check_chain("partial overlap", {
  { addr = partial_address, data = wide },
  { addr = partial_address + 4, size = 4 },
  { addr = partial_address + 4, data = upper },
  { addr = partial_address, size = 8 },
}, {
  { 0x14, 0x15, 0x16, 0x17 },
  { 0x10, 0x11, 0x12, 0x13, 0x20, 0x21, 0x22, 0x23 },
}, "cached")

-- A 32-byte write needs two fabric beats. A following read of any of
-- those bytes must see the write, including when its start address differs.
for _, offset in ipairs({ 0, 4 }) do
  local address = addr.noncache_region_base + 0x100 + offset * 64
  local data = sequence(32, 1, 1)
  check_chain("two-beat write, read offset " .. offset, {
    { addr = address, data = data },
    { addr = address + offset, size = 4 },
  }, { sequence(4, offset + 1, 1) }, "cached", "cold")
end

local bypass_address = addr.global_mem_base + addr.sm_printbuf_base
assert(
  bypass_address >= addr.noncache_region_base
    and bypass_address < addr.noncache_region_base + addr.noncache_region_size,
  "L2 bypass word must lie in the L1 non-cacheable region"
)
-- This checks the translated bypass route and values. FIFO memory does not
-- prove L2 serialization: TestSameLineBypassOverlap's default-off unit case
-- protects that behavior; ilha L2 leaves overlap at the Cache schema default.
check_same_address("L2 bypass", bypass_address, 5, "bypass")
print("[PASS] composed bypass ordering, overlap, routes and final values verified")
