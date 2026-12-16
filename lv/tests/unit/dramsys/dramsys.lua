-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local dbg = require("dbg")
local dramsys = require("dramsys")
local sc = require("sc")
local bit = require("bit")

-- Testing DRAMSys
local dut = dramsys.DRAMSys("dram", {
  config = dramsys.RESOURCE_DIR .. "/ddr3-gem5-se.json",
})

-- Peak bandwidth: clock rate x data rate x device width x devices per rank,
-- by HBM pseudo-channels and by channels. DDR3-1600 with eight x8 devices
-- per rank: 800 MHz x 2 x 1 B x 8.
local function expect_bandwidth(memory, expected, what)
  assert(
    math.abs(memory.max_bandwidth - expected) < 1,
    string.format("%s: max_bandwidth %s, expected %s", what, memory.max_bandwidth, expected)
  )
end
expect_bandwidth(dut, 12.8e9, "DDR3")

-- A DRAMSys whose memory spec and address mapping come from the resource
-- directory, recording no database; a debugger binds its port.
local debuggers = {}
local function make_memory(name, memspec, addressmapping)
  local path = os.tmpname()
  local file = assert(io.open(path, "w"))
  local resource = dramsys.RESOURCE_DIR .. "/"
  file:write(
    string.format(
      [[{"simulation": {"addressmapping": "%s", "mcconfig": "%s", "memspec": "%s",
    "simconfig": {"DatabaseRecording": false}, "simulationid": "%s"}}]],
      resource .. "addressmapping/" .. addressmapping,
      resource .. "mcconfig/fr_fcfs.json",
      resource .. "memspec/" .. memspec,
      name
    )
  )
  file:close()
  local ok, memory = pcall(dramsys.DRAMSys, name, { config = path })
  os.remove(path)
  assert(ok, tostring(memory))
  local debugger = dbg.MemoryDebugger(name .. "_md")
  debugger.target = memory.port
  table.insert(debuggers, debugger)
  return memory
end
-- HBM2 at 1 GHz with two 64-bit pseudo-channels: 1 GHz x 2 x 8 B x 2.
expect_bandwidth(make_memory("hbm2", "HBM2.json", "am_hbm2_16Gb-8H_pc_brc.json"), 32e9, "HBM2")
-- Four 64-bit WideIO2-400 channels: 400 MHz x 2 x 8 B x 4.
expect_bandwidth(
  make_memory("wideio2", "JEDEC_4x64_2Gb_WIDEIO2-400_64bit.json", "am_wideio2_4x64_4x2Gb_brc.json"),
  25.6e9,
  "WideIO2"
)

-- Use MemoryDebugger for reading/writing DRAMSys
local md = dbg.MemoryDebugger("md")
md.target = dut.port

sc.start(sc.ZERO_TIME)

-- Generate 100 write data
local size = 100
local write_data = {}
for _ = 1, size do
  local byte = bit.band(math.random(0, 0xff), 0xff) -- Make sure byte is 8-bit wide
  table.insert(write_data, byte)
end

-- Make sure size of write data is correct
assert(size == #write_data)

-- Write the data to the memory via WriteBytes, at an unaligned address and
-- across 64-byte boundaries: only DRAMSys's timed path requires alignment.
local addr = 0x1003
assert(md:write_bytes(addr, write_data) == size, "DRAMSys did not take the whole debug write")

-- Read the data back via ReadBytes
local read_data = md:read_bytes(addr, size)

-- Size must match
assert(#read_data == #write_data, "Size of read_data and write_data must match")

-- Content must match
for i, _ in ipairs(read_data) do
  assert(read_data[i] == write_data[i], "Content of read_data and write_data must match")
  print(string.format("0x%02x == 0x%02x", read_data[i], write_data[i]))
end

print("Pass!")
