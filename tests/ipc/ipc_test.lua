-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local dbg = require("dbg")
local ipc = require("ipc")
local sc = require("sc")
local simple = require("simple")

-- ipc_test.lua
--
-- Agent utilizes libcomm V2 and can handle bi-directional transactions (full duplex), which is
-- tested using this script. Both device side and host side perform the same task of copying memory
-- blocks from [addr] to [128 + addr]. They test different transaction sizes, ranging from 1 byte to
-- 64 bytes, incremented by the power of 2, as specified by `sizes`. At the end of the test, both
-- device and host expect that their memory contains duplicated data at [addr] and [128 + addr], as
-- they are already moved by each other. The host annotates its copies of 8 bytes or more and clears
-- the 16-byte copy's annotation with an empty one; the device checks that exactly the others carry
-- their annotation, and that the host's last write, to 128, carries none: the copies' annotations
-- replaced the one the host sent for 128 first.

local args = { ... }
local agent_socket_path = os.tmpname()
local U = require("posix.unistd")

local function test_dev(ready_fd)
  local sizes = { 1, 2, 4, 8, 16, 32, 64 }
  local resp_cnt = 0

  local period = sc.time(10, sc.time_unit.NS)
  local clock = sc.clock("clock", period)

  local initiator = simple.Initiator("initiator")
  initiator.clock = clock

  local agent = ipc.Agent("agent", {
    socket_path = agent_socket_path,
    timeout_ms = 1000,
    debug = false,
    probe_hook = function()
      -- Add read payloads when the agent is probed.
      for _, size in ipairs(sizes) do
        initiator:add_payload({ addr = size, size = size })
      end
    end,
  })

  local memory = simple.Memory("memory", {
    latency = 2,
    size = 256,
  })
  memory.clock = clock

  -- Fill the memory with random data
  memory:write_bytes(
    0,
    (function()
      local bytes = {}
      for i = 1, 256 do
        bytes[i] = math.random(0, 255)
      end
      return bytes
    end)()
  )

  local tick_agent = dbg.TickAgent("tick_agent", function()
    local bytes = initiator:get_read_data()
    if bytes ~= nil then
      -- Once read, copy the data to 128 + addr with write payloads
      local addr = 128 + #bytes
      initiator:add_payload({ addr = addr, data = bytes })
      resp_cnt = resp_cnt + 1
    end

    if resp_cnt == #sizes then
      local terminate = { addr = 0, data = {} }
      initiator:add_payload(terminate)
      resp_cnt = -1
    end
  end)

  tick_agent.clock = clock

  -- The host's writes cross this watcher, which records what each one carries.
  local annotations = {}
  local watcher = dbg.AccessWatcher("watcher", {
    watch = { { addr = 128, size = 128 } },
    on_write = function(addr, _, _, annotation) annotations[addr] = annotation or false end,
  })

  initiator.target = agent.port
  agent.target = watcher.from
  watcher.to = memory.port
  assert(U.write(ready_fd, "1"), "failed to signal that the agent is ready")
  U.close(ready_fd)

  sc.start()

  -- sc.start returns after host issues the Terminate command
  local m = memory:read_bytes(0, 256)
  for i = 1, 127 do
    local addr = i + 1 -- Lua table index starts from 1
    print(string.format("Dev:  0x%02x: 0x%02x == 0x%02x", i, m[addr], m[128 + addr]))
    if m[addr] ~= m[128 + addr] then return false end
  end
  for _, size in ipairs(sizes) do
    local want = size >= 8 and size ~= 16 and ("copy " .. size) or false
    if annotations[128 + size] ~= want then
      print(
        string.format(
          "Dev:  write to 0x%02x carried %s, want %s",
          128 + size,
          tostring(annotations[128 + size]),
          tostring(want)
        )
      )
      return false
    end
  end
  if annotations[128] ~= false then
    print("Dev:  the write to 0x80 carried " .. tostring(annotations[128]) .. ", want nothing")
    return false
  end

  print("Dev: pass!!")
  return true
end

local function test_host(ready_fd)
  local ready = U.read(ready_fd, 1)
  U.close(ready_fd)
  if ready ~= "1" then return false end

  local test_program = args[1]
  local exit_code = os.execute(string.format("%s %s", test_program, agent_socket_path))
  return exit_code == 0
end

local ready_r, ready_w = U.pipe()
local childpid = U.fork()
if childpid == 0 then
  -- Child
  U.close(ready_w)
  assert(test_host(ready_r), "Host test failed")
else
  -- Parent
  U.close(ready_r)
  assert(test_dev(ready_w), "Device test failed")
  -- If parent isn't failing, return the child's return value so that child's return value can be
  -- reflected on the parent process.
  local _, _, ret = require("posix.sys.wait").wait(childpid)
  return ret
end
