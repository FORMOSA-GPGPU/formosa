-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local dbg = require("dbg")
local ilha = require("ilha")
local sc = require("sc")
local simple = require("simple")
local trace = require("trace")
local bit = require("bit")

trace.settings.streaming = true
trace.settings.file_write_period_ms = 1000
trace.settings.flush_period_ms = 250
trace.settings.flush_period_sc_time = sc.time(100, sc.time_unit.US)
trace.settings.buffer_size_kb = 16384
trace.settings.output_prefix = "WGInitializer"

local track = trace.Track("scenario", false)

local wg_resident_limit = 3

local threads_per_warp = 32
local warps_per_core = 32
local period = sc.time(1, sc.time_unit.NS)
local clock = sc.clock("clock", period)
local initiator = simple.Initiator("initiator")
local tick_agent = dbg.TickAgent("tick_agent", function() end)
local wg_initializer = ilha.WGInitializer("wg_initializer", {
  wg_resident_limit = wg_resident_limit,
  threads_per_warp = threads_per_warp,
  warps_per_core = warps_per_core,
  pftrace = false,
})
local core = ilha.StubWarpCtrl("stub_core", {
  warps_per_core = warps_per_core,
})
core.clock = clock
initiator.clock = clock
tick_agent.clock = clock
wg_initializer.warp_ctrl_target = core

initiator.target = wg_initializer.port

local function create_write_payload(addr, raw_data)
  local size = 8
  local data = {}
  for _ = 1, size do
    local byte = bit.band(raw_data, 0xff)
    table.insert(data, byte)
    raw_data = bit.arshift(raw_data, 8) -- Shift right by 8 bits
  end
  return { addr = addr, data = data } -- write payload
end

local function create_read_payload(addr)
  return { addr = addr, size = 8 } -- read payload
end

local function get_read_bytes_to_int(bytes)
  local return_value = 0
  local read_data = bytes
  if read_data == nil then
    return nil -- No data available
  end
  for i = 1, 8 do
    local byte = read_data[i]
    if byte < 0 or byte > 255 then error("Byte value out of range: " .. byte) end
    return_value = return_value + byte * (256 ^ (i - 1)) -- Convert byte to integer
  end
  return return_value
end

local function wait_until(addr, value)
  initiator:add_payload({
    poll = true,
    addr = addr,
    value = value,
  })
  sc.start()
end

local function test_hw_info_csr_read()
  print("--- Testing HW Info CSR Read ---")

  local hwinfo_tbl = {
    { addr = 0x58, expected = wg_resident_limit }, -- wg_resident_limit
  }
  for _, entry in ipairs(hwinfo_tbl) do
    initiator:add_payload(create_read_payload(entry.addr))
  end

  local results = {}
  tick_agent.cb = function()
    local data = initiator:get_read_data()
    if data ~= nil then
      table.insert(results, data)
      if #results == #hwinfo_tbl then
        sc.pause()
        tick_agent.cb = function() end
      end
    end
  end

  sc.start()

  for i, entry in ipairs(hwinfo_tbl) do
    local data = results[i]
    assert(data ~= nil, "Expected read data but got nil")
    local value = get_read_bytes_to_int(data)
    print(
      string.format(
        "Read HW Info CSR at 0x%02x: expected %d, got %d",
        entry.addr,
        entry.expected,
        value
      )
    )
    assert(
      value == entry.expected,
      string.format("Expected %d, got %d for addr 0x%02x", entry.expected, value, entry.addr)
    )
  end
end

local function test_scenario(scenario_name)
  trace.event_begin(track, "WGInitializer", scenario_name)
  print("--- Testing Scenario: " .. scenario_name .. " ---")
  core:set_scenario(scenario_name)

  -- Start simulation
  wait_until(0x0, 0)

  -- Enqueue a workgroup
  initiator:add_payload(create_write_payload(0x8, 0x1000)) -- EnqPC
  initiator:add_payload(create_write_payload(0x10, 0x2000)) -- EnqInfoPtr
  initiator:add_payload(create_write_payload(0x18, 256)) -- EnqWGSize
  initiator:add_payload(create_write_payload(0x0, 1)) -- EnqValid

  if scenario_name == "MultipleDispatch" then
    wait_until(0x0, 0)
    -- Enqueue another workgroup
    initiator:add_payload(create_write_payload(0x8, 0x3000)) -- EnqPC
    initiator:add_payload(create_write_payload(0x10, 0x4000)) -- EnqInfoPtr
    initiator:add_payload(create_write_payload(0x18, threads_per_warp * warps_per_core)) -- EnqWGSize
    initiator:add_payload(create_write_payload(0x0, 1)) -- EnqValid
  end

  local num_wgs = (scenario_name == "MultipleDispatch") and 2 or 1

  -- Wait for the deque to complete
  for i = 1, num_wgs do
    print("Waiting for dequeue " .. i .. " of " .. num_wgs)
    wait_until(0x20, 1)

    -- Check the dequeue status
    initiator:add_payload(create_read_payload(0x28))
    initiator:add_payload(create_read_payload(0x30))
    initiator:add_payload(create_read_payload(0x38))
    initiator:add_payload(create_read_payload(0x40))
    initiator:add_payload(create_read_payload(0x48))
    initiator:add_payload(create_read_payload(0x50))

    -- Run until we got 6 results
    local bytes_arr = {}
    tick_agent.cb = function()
      local bytes = initiator:get_read_data()
      if bytes ~= nil then
        table.insert(bytes_arr, bytes)
        if #bytes_arr == 6 then
          sc.pause()
          tick_agent.cb = function() end
        end
      end
    end
    sc.start()

    local status = get_read_bytes_to_int(bytes_arr[1])
    local kernel_pc = get_read_bytes_to_int(bytes_arr[2])
    local info_ptr = get_read_bytes_to_int(bytes_arr[3])
    local mcause = get_read_bytes_to_int(bytes_arr[4])
    local mepc = get_read_bytes_to_int(bytes_arr[5])
    local mtval = get_read_bytes_to_int(bytes_arr[6])
    print("Dequeue Info:")
    print("  Status: " .. status)
    print("  Kernel PC: " .. kernel_pc)
    print("  Info Ptr: " .. info_ptr)
    print("  mcause: " .. mcause)
    print("  mepc: " .. mepc)
    print("  mtval: " .. mtval)

    if
      scenario_name == "AllEcall"
      or scenario_name == "AllBarrier"
      or scenario_name == "CannotRelease"
      or scenario_name == "CannotResume"
      or scenario_name == "CannotActivate"
    then
      assert(status == 0, "Expected status 0 for " .. scenario_name .. " scenario, got " .. status)
      assert(kernel_pc == 0x1000, "Expected kernel PC 0x1000, got " .. kernel_pc)
      assert(info_ptr == 0x2000, "Expected info_ptr 0x2000, got " .. info_ptr)
      assert(mcause == 11)
    elseif scenario_name == "MixedError" then
      assert(status == 1, "Expected status 1 for MixedError scenario, got " .. status)
      assert(mcause == 2, "Expected mcause 2 for MixedError scenario, got " .. mcause)
    elseif scenario_name == "MultipleDispatch" then
      assert(status == 0, "Expected status 0 for MultipleDispatch scenario, got " .. status)
      assert(mcause == 11)
    end

    initiator:add_payload(create_write_payload(0x20, 0)) -- Ack
    wait_until(0x20, 0)
  end

  trace.event_end(track)
  print("--- End Scenario: " .. scenario_name .. " ---\n")
end

test_hw_info_csr_read()

test_scenario("AllEcall")
test_scenario("AllBarrier")
test_scenario("MixedError")
test_scenario("MultipleDispatch")
test_scenario("CannotActivate")
test_scenario("CannotRelease")
test_scenario("CannotResume")

-- Hold dequeue acknowledgements until its FIFO fills. Other warps must
-- complete while the initializer is blocked publishing an earlier result.
core:set_scenario("StaggeredEcall")
local group_count = 8
for i = 1, group_count do
  initiator:add_payload(create_write_payload(0x8, 0x1000))
  initiator:add_payload(create_write_payload(0x10, 0x2000 + i))
  initiator:add_payload(create_write_payload(0x18, threads_per_warp))
  initiator:add_payload(create_write_payload(0x0, 1))
  sc.start(sc.time(30, sc.time_unit.NS))
end
sc.start(sc.time(2000, sc.time_unit.NS))

local function read_csr(addr)
  initiator:add_payload(create_read_payload(addr))
  sc.start(sc.time(20, sc.time_unit.NS))
  local bytes = assert(initiator:get_read_data(), "CSR read did not complete")
  return get_read_bytes_to_int(bytes)
end

local seen = {}
for _ = 1, group_count do
  local ready = false
  for _ = 1, 100 do
    if read_csr(0x20) == 1 then
      ready = true
      break
    end
  end
  assert(ready, "work-group completion lost under dequeue backpressure")
  assert(read_csr(0x28) == 0, "work-group failed")
  local id = read_csr(0x38) - 0x2000
  assert(id >= 1 and id <= group_count and not seen[id], "unexpected or duplicate work-group")
  seen[id] = true
  initiator:add_payload(create_write_payload(0x20, 0))
  sc.start(sc.time(20, sc.time_unit.NS))
end
assert(read_csr(0x20) == 0, "unexpected extra completion")

-- The stub keeps aborted warps out of idle for 500 ns, as a draining core
-- does. The trapping work-group must not retire before then.
core:set_scenario("SlowAbort")
initiator:add_payload(create_write_payload(0x8, 0x1000))
initiator:add_payload(create_write_payload(0x10, 0x2000))
initiator:add_payload(create_write_payload(0x18, 256))
initiator:add_payload(create_write_payload(0x0, 1))
sc.start(sc.time(200, sc.time_unit.NS))
assert(read_csr(0x20) == 0, "work-group retired before its aborted warps stopped")
local retired = false
for _ = 1, 100 do
  if read_csr(0x20) == 1 then
    retired = true
    break
  end
end
assert(retired, "work-group did not retire after its aborted warps stopped")
assert(read_csr(0x28) == 1, "work-group did not report its trap")
assert(read_csr(0x40) == 2, "work-group did not report the illegal instruction")
initiator:add_payload(create_write_payload(0x20, 0))
sc.start(sc.time(20, sc.time_unit.NS))
assert(read_csr(0x20) == 0, "unexpected extra completion")

-- Released warps likewise reach I 500 ns after acceptance, and a normally
-- completing work-group must not retire before then.
core:set_scenario("SlowRelease")
initiator:add_payload(create_write_payload(0x8, 0x1000))
initiator:add_payload(create_write_payload(0x10, 0x3000))
initiator:add_payload(create_write_payload(0x18, 256))
initiator:add_payload(create_write_payload(0x0, 1))
sc.start(sc.time(200, sc.time_unit.NS))
assert(read_csr(0x20) == 0, "work-group retired before Release completed")
retired = false
for _ = 1, 100 do
  if read_csr(0x20) == 1 then
    retired = true
    break
  end
end
assert(retired, "work-group did not retire after Release completed")
assert(read_csr(0x28) == 0, "normal work-group reported failure")
assert(read_csr(0x40) == 11, "normal work-group lost its ecall")
initiator:add_payload(create_write_payload(0x20, 0))
sc.start(sc.time(20, sc.time_unit.NS))
assert(read_csr(0x20) == 0, "unexpected extra completion")

-- A refused command must not hold up work that needs none. After accepting a
-- Release, the stub refuses commands for 1000 ns while the released warps
-- reach I after 500 ns. The first work-group must retire meanwhile.
core:set_scenario("RefuseAfterRelease")
local start = sc.time_stamp()
initiator:add_payload(create_write_payload(0x8, 0x1000))
initiator:add_payload(create_write_payload(0x10, 0x4000))
initiator:add_payload(create_write_payload(0x18, 256))
initiator:add_payload(create_write_payload(0x0, 1))
-- Its warps exit by ecall after 100 ns, and the stub then accepts the Release.
sc.start(sc.time(200, sc.time_unit.NS))
initiator:add_payload(create_write_payload(0x8, 0x1000))
initiator:add_payload(create_write_payload(0x10, 0x5000))
initiator:add_payload(create_write_payload(0x18, 256))
initiator:add_payload(create_write_payload(0x0, 1))
local function wait_retired(id)
  for _ = 1, 150 do
    if read_csr(0x20) == 1 then
      assert(read_csr(0x38) == id, "work-groups retired out of order")
      assert(read_csr(0x28) == 0, "normal work-group reported failure")
      return
    end
  end
  error("work-group did not retire")
end
wait_retired(0x4000)
assert(
  sc.time_stamp() - start < sc.time(1000, sc.time_unit.NS),
  "work-group retired only once the core accepted commands again"
)
initiator:add_payload(create_write_payload(0x20, 0))
sc.start(sc.time(20, sc.time_unit.NS))
wait_retired(0x5000)
initiator:add_payload(create_write_payload(0x20, 0))
sc.start(sc.time(20, sc.time_unit.NS))
assert(read_csr(0x20) == 0, "unexpected extra completion")

-- Each stop lasts 500 ns from its own Release. The two warps exit about
-- 100 ns apart, so they reach I at about 600 and 700 ns, and the work-group
-- must wait for the second.
core:set_scenario("StaggeredSlowRelease")
initiator:add_payload(create_write_payload(0x8, 0x1000))
initiator:add_payload(create_write_payload(0x10, 0x6000))
initiator:add_payload(create_write_payload(0x18, 2 * threads_per_warp))
initiator:add_payload(create_write_payload(0x0, 1))
sc.start(sc.time(640, sc.time_unit.NS))
assert(read_csr(0x20) == 0, "work-group retired before its later-released warp stopped")
wait_retired(0x6000)
assert(read_csr(0x40) == 11, "normal work-group lost its ecall")
initiator:add_payload(create_write_payload(0x20, 0))
sc.start(sc.time(20, sc.time_unit.NS))
assert(read_csr(0x20) == 0, "unexpected extra completion")

-- A work-group that traps while only some of its warps are activated retires
-- once those stop, and its other warps are never activated. The first
-- work-group holds 24 of the 32 warps, so the second gets 8 of its 16 before
-- one of them traps. The first then exits while the aborted warps drain.
core:set_scenario("PartialTrap")
initiator:add_payload(create_write_payload(0x8, 0x1000))
initiator:add_payload(create_write_payload(0x10, 0x7000))
initiator:add_payload(create_write_payload(0x18, 24 * threads_per_warp))
initiator:add_payload(create_write_payload(0x0, 1))
sc.start(sc.time(30, sc.time_unit.NS))
initiator:add_payload(create_write_payload(0x8, 0x1000))
initiator:add_payload(create_write_payload(0x10, 0x8000))
initiator:add_payload(create_write_payload(0x18, 16 * threads_per_warp))
initiator:add_payload(create_write_payload(0x0, 1))
wait_retired(0x7000)
initiator:add_payload(create_write_payload(0x20, 0))
sc.start(sc.time(20, sc.time_unit.NS))
retired = false
for _ = 1, 100 do
  if read_csr(0x20) == 1 then
    retired = true
    break
  end
end
assert(retired, "partly activated work-group did not retire after its trap")
assert(read_csr(0x38) == 0x8000, "work-groups retired out of order")
assert(read_csr(0x28) == 1, "partly activated work-group did not report its trap")
assert(read_csr(0x40) == 2, "partly activated work-group did not report the illegal instruction")
initiator:add_payload(create_write_payload(0x20, 0))
sc.start(sc.time(20, sc.time_unit.NS))
-- No warp may still belong to the trapped work-group.
initiator:add_payload(create_write_payload(0x8, 0x1000))
initiator:add_payload(create_write_payload(0x10, 0x9000))
initiator:add_payload(create_write_payload(0x18, warps_per_core * threads_per_warp))
initiator:add_payload(create_write_payload(0x0, 1))
wait_retired(0x9000)
initiator:add_payload(create_write_payload(0x20, 0))
sc.start(sc.time(20, sc.time_unit.NS))
assert(read_csr(0x20) == 0, "unexpected extra completion")

-- The stub refuses the Release and Abort that a trap calls for, and another
-- warp of the work-group traps meanwhile. That warp must be released instead
-- of aborted, and the work-group must report the earlier trap.
core:set_scenario("CannotAbort")
initiator:add_payload(create_write_payload(0x8, 0x1000))
initiator:add_payload(create_write_payload(0x10, 0xa000))
initiator:add_payload(create_write_payload(0x18, 256))
initiator:add_payload(create_write_payload(0x0, 1))
retired = false
for _ = 1, 100 do
  if read_csr(0x20) == 1 then
    retired = true
    break
  end
end
assert(retired, "work-group did not retire after its refused commands")
assert(read_csr(0x38) == 0xa000, "unexpected work-group retired")
assert(read_csr(0x28) == 1, "work-group did not report its trap")
assert(read_csr(0x40) == 2, "work-group did not report its first trap")
initiator:add_payload(create_write_payload(0x20, 0))
sc.start(sc.time(20, sc.time_unit.NS))
assert(read_csr(0x20) == 0, "unexpected extra completion")
print("Pass!")
