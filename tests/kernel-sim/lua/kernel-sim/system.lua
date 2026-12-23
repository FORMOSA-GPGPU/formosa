-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local dbg = require("dbg")
local sc = require("sc")
local simple = require("simple")
local stats = require("stats")
local argparse = require("argparse")
local ConfigCli = require("ilha.config_cli")

---@class kernel-sim.system
---@field num_threads integer
---@field stats stats.Group
---@field protected _initiator simple.Initiator
---@field protected _tick_agent dbg.TickAgent
---@field protected _period sc.time
---@field protected _clock sc.clock
---@field protected _reset_n sc.signal
---@field protected _mem simple.Memory
---@field protected _sm ilha.system.sm
---@field protected _config ilha.system_config
---@field protected _mem_size integer
---@field protected _dump? string Prefix of the per-launch testbench files; nil disables dumping.
---@field protected _num_launches integer
local System = {}
System.__index = System

---@class kernel-sim.system.options
---@field memory? table Parameters of the `simple.Memory`, over the defaults.
---@field probe? fun(memory_port: sc.Socket): sc.Socket Puts a component between the SM and memory: given the memory's port, returns the port the SM targets.

---@param prog_name string
---@param args string[]
---@param opts? kernel-sim.system.options
---@return kernel-sim.system
function System.new(prog_name, args, opts)
  opts = opts or {}
  local parser = argparse(prog_name)
  ConfigCli.add_options(parser)
  parser:option("--num_warps", "Number of warps"):convert(tonumber)
  parser:option("--num_lanes", "Number of lanes"):convert(tonumber)
  parser:option("--seed", "Random seed (default: os.time())"):convert(tonumber)
  parser
    :option("--dump", "Write <prefix>.<n>.{image,launch,golden,dequeue}.hex for the n-th launch")
    :argname("<prefix>")
  local param = parser:parse(args)
  local seed = param.seed or os.time()
  math.randomseed(seed)
  -- %.17g round-trips any double, so the printed seed replays the run.
  print(string.format("kernel-sim seed: %.17g", seed))

  ---@type kernel-sim.system
  local self = setmetatable({}, System --[[@as table]])
  self._initiator = simple.Initiator("initiator")
  self._tick_agent = dbg.TickAgent("tick_agent", function() end)
  self._period = sc.time(10, sc.time_unit.NS)
  self._clock = sc.clock("clock", self._period)
  self._reset_n = sc.signal("reset_n")

  local mem_param = { size = 0x40000, latency = 0 }
  for key, value in pairs(opts.memory or {}) do
    mem_param[key] = value
  end
  self._mem = simple.Memory("mem", mem_param)
  self._mem_size = mem_param.size
  self._dump = param.dump
  self._num_launches = 0

  --- Configure the SM based on the provided parameters and base configuration
  local config = ConfigCli.load(param, {
    system = { warps_per_core = param.num_warps, threads_per_warp = param.num_lanes },
  })
  -- The runtime writes scratch/info (see kernel-sim.runtime layout) straight
  -- into memory, so the SM must not cache them whatever the files configure.
  local scratch = { addr = 0x23000, size = 0x1d000 }
  local regions = config.system.non_cacheable_regions
  local covered = false
  for _, region in ipairs(regions) do
    covered = covered
      or region.addr <= scratch.addr and region.addr + region.size >= scratch.addr + scratch.size
  end
  if not covered then
    config:override({ system = { non_cacheable_regions = { scratch, unpack(regions) } } })
  end
  self._config = config.system

  ---@type ilha.system.sm_ctor
  local make_sm = require(config.sm.module)
  self._sm = make_sm("SM0", {
    id = 0,
    config = self._config,
    address_map = require("ilha.addr_map"),
    params = config.sm.param,
  })
  self._sm.clock = self._clock

  self._initiator.clock = self._clock
  self._tick_agent.clock = self._clock
  self._initiator.target = self._sm.port

  self._mem.clock = self._clock
  self._sm.target = opts.probe and opts.probe(self._mem.port) or self._mem.port

  self.num_threads = self._config:threads_per_core()
  self.stats = stats.Group("kernel-sim")

  if self._sm.stats then self.stats:add_sub_group(self._sm.stats) end

  if self._mem.stats then self.stats:add_sub_group(self._mem.stats) end

  self._reset_n:write(false)
  sc.start(5 * self._period)
  self._reset_n:write(true)

  return self
end

---@param elf workload.ELF
function System:load_elf(elf) self._mem:load_elf(elf) end

---@param addr integer
---@param bytes string
function System:write_bytes(addr, bytes)
  local byte_arr = {}
  for i = 1, #bytes do
    byte_arr[i] = string.byte(bytes, i)
  end
  self._mem:write_bytes(addr, byte_arr)
end

---@param addr integer
---@param size integer
---@return string
function System:read_bytes(addr, size)
  local byte_arr = self._mem:read_bytes(addr, size)
  return string.char(unpack(byte_arr))
end

local hex_byte = {}
for i = 0, 255 do
  hex_byte[i] = string.format("%02x", i)
end

--- Writes one `$readmemh` word per line.
---@param path string
---@param lines string[]
local function write_hex(path, lines)
  local file = assert(io.open(path, "w"))
  file:write(table.concat(lines, "\n"), "\n")
  file:close()
end

--- Dumps the whole memory as 512-bit `$readmemh` words: line i holds bytes
--- [64i, 64i + 64), with byte 64i + k at bits [8k + 7:8k].
---@param self kernel-sim.system
---@param path string
local function dump_memory(self, path)
  local bytes = self._mem:read_bytes(0, self._mem_size)
  local lines, word = {}, {}
  for base = 0, self._mem_size - 1, 64 do
    for k = 0, 63 do
      word[64 - k] = hex_byte[bytes[base + k + 1]]
    end
    lines[#lines + 1] = table.concat(word)
  end
  write_hex(path, lines)
end

-- Little-endian bytes to a hex string, exact for all 64 bits.
local function bytes_to_hex(bytes)
  local digits = {}
  for i = #bytes, 1, -1 do
    digits[#digits + 1] = hex_byte[bytes[i]]
  end
  return table.concat(digits)
end

local function bytes_to_u64(bytes)
  local value = 0
  for i = 8, 1, -1 do
    value = value * 256 + bytes[i]
  end
  return value
end

---@class kernel-sim.dequeue_info
---@field status integer
---@field kernel_pc integer
---@field info_ptr integer
---@field mcause integer
---@field mepc integer
---@field mtval integer
---@field completed_at number Simulation time, in ns, when the host saw the completion

---@param kernel_pc integer
---@param info_ptr integer
---@param group_size integer
---@return kernel-sim.dequeue_info dequeue_info
function System:launch(kernel_pc, info_ptr, group_size)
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

  local function read_dequeue_info(wgi_base)
    -- Capture the WGI-visible trap result before acknowledging DEQ_VALID.
    local fields = {
      { name = "status", offset = 0x28 },
      { name = "kernel_pc", offset = 0x30 },
      { name = "info_ptr", offset = 0x38 },
      { name = "mcause", offset = 0x40 },
      { name = "mepc", offset = 0x48 },
      { name = "mtval", offset = 0x50 },
    }
    for _, field in ipairs(fields) do
      self._initiator:add_payload({ addr = wgi_base + field.offset, size = 8 })
    end

    local bytes_arr = {}
    self._tick_agent.cb = function()
      local bytes = self._initiator:get_read_data()
      if bytes ~= nil then
        table.insert(bytes_arr, bytes)
        if #bytes_arr == #fields then
          sc.pause()
          self._tick_agent.cb = function() end
        end
      end
    end
    sc.start()

    local info, hex = {}, {}
    for i, field in ipairs(fields) do
      assert(bytes_arr[i] ~= nil, "missing dequeue field " .. field.name)
      info[field.name] = bytes_to_u64(bytes_arr[i])
      hex[field.name] = bytes_to_hex(bytes_arr[i])
    end
    return info, hex
  end

  local wgi_base = require("ilha.addr_map").wgi_csr_base

  local dump = self._dump and string.format("%s.%d.", self._dump, self._num_launches)
  self._num_launches = self._num_launches + 1
  if dump then
    dump_memory(self, dump .. "image.hex")
    local launch = {
      string.format("%016x", kernel_pc),
      string.format("%016x", group_size),
      string.format("%016x", info_ptr),
    }
    write_hex(dump .. "launch.hex", launch)
  end

  self._initiator:add_payload(create_write_payload(wgi_base + 0x08, kernel_pc))
  self._initiator:add_payload(create_write_payload(wgi_base + 0x10, info_ptr))
  self._initiator:add_payload(create_write_payload(wgi_base + 0x18, group_size))
  self._initiator:add_payload(create_write_payload(wgi_base + 0x0, 1))
  self._initiator:add_payload({ addr = wgi_base + 0x20, value = 1, poll = true })
  sc.start()
  -- The initiator pauses the simulation on the poll that sees DEQ_VALID.
  local completed_at = sc.time_stamp() / sc.time(1, sc.time_unit.NS)

  local dequeue_info, dequeue_hex = read_dequeue_info(wgi_base)
  dequeue_info.completed_at = completed_at
  if dump then
    dump_memory(self, dump .. "golden.hex")
    local h = dequeue_hex
    write_hex(dump .. "dequeue.hex", { h.status, h.mcause, h.mepc, h.mtval })
  end

  -- Ack the completion
  self._initiator:add_payload(create_write_payload(wgi_base + 0x20, 0))
  -- Wait for DEQ_VALID to clear so a following launch starts from a clean slot.
  self._initiator:add_payload({ addr = wgi_base + 0x20, value = 0, poll = true })
  sc.start()

  return dequeue_info
end

setmetatable(System --[[@as table]], {
  __call = function(cls, ...) --Call constructor
    return cls.new(...)
  end,
})

return System
