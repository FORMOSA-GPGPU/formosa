-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local stats = require("stats")
local addr = require("ilha.addr_map")

---@class ilha.system_config
local SystemConfig = {
  dram_config = require("lv.util").runfile("configs/dram/apccas2026-lpddr4.json"),
  clock_period_ns = addr.clock_period_ns,
  -- CP implementation policy belongs to this platform, not the generic runner.
  cp = {
    instruction_cost_cycles = 0.59746,
    quantum_cycles = 16,
    local_memory_latency_cycles = 0.59746,
  },
  num_sm = 1,
  threads_per_warp = 4,
  warps_per_core = 16,
  wg_resident_limit = 8,
  stack_remap_entries = 8,
  -- 0 selects threads_per_core; positive values explicitly override it.
  stack_remap_group_size = 0,
  shared_cache = {
    cache_size_bytes = 0x20000,
    ways = 8,
    mshr_entries = 16,
    write_hit_policy = "WriteBack",
    atomic_linearization = true,
    set_index_function = "ipoly",
  },
  cache_block_size = 64,
  -- System address ranges the SM D-caches bypass; empty selects the platform's
  -- defaults. The shared cache takes none: every master reaches DDR through it,
  -- so its lines are never stale.
  non_cacheable_regions = {},
  -- Perfetto tracks to record when lv is built with Perfetto. None of them
  -- changes simulated timing.
  trace = {
    -- Each Host command, decoded from the scratch link; false keeps the
    -- watcher off the link.
    commands = false,
    -- Each host_dma and device_dma transfer.
    dma = true,
    -- Each flush or invalidate an SM's cache controllers perform.
    cache_operations = true,
    -- Each work group's stay in a resident slot of an SM, and each run of time
    -- in which an SM's core has an active warp.
    wg_slots = true,
    -- Statistics of the reads and writes that leave each pipelined SM's data
    -- cache and that reach DRAM, by memory region, for stats to sample; false
    -- keeps their monitors off the links.
    traffic = false,
    -- Interval counter tracks. false also disables sampling from an earlier override.
    ---@type false|stats.Sampler.Param
    stats = false,
    -- The same intervals as JSON Lines: { path, gate? }, where gate lists
    -- patterns of statistics of which one must change for an interval to be
    -- written. Needs stats; false writes none.
    ---@type false|{ path: string, gate?: string[] }
    stats_jsonl = false,
  },
}
-- Each outstanding primary miss reserves a write-buffer entry for its dirty
-- victim. A reservation never takes the last entry, so one entry beyond the
-- MSHR count lets every MSHR entry reserve one. More entries let more victim
-- writes overlap refills, which interleaves reads and writes on the DRAM bus
-- and slows streaming writes.
SystemConfig.shared_cache.write_buffer_entries = SystemConfig.shared_cache.mshr_entries + 1
SystemConfig.__index = SystemConfig

--- APCCAS2026 is the complete default configuration. Runners apply file and
--- command-line overrides to this singleton before constructing one system.
---@class ilha.config
local Config = {
  ---@type ilha.system_config
  system = SystemConfig,
  sm = {
    module = "simtix.pipelined_sm",
    ---@type simtix.pipelined_sm.param
    param = {
      dcache = {
        cache_size_bytes = 0x4000,
        write_hit_policy = "WriteThrough",
        mshr_entries = 8,
        -- Safe only while requests to one address stay in issue order until
        -- served. The bank and SM muxes preserve order; fab_sys preserves
        -- it for overlapping ranges from the same source to the same target,
        -- and L2 serves every request on its cached path (tag array, MSHR),
        -- which keeps same-line order.
        allow_same_line_bypass_overlap = true,
      },
    },
  },
}

local function copy(value)
  if type(value) ~= "table" then return value end
  local result = {}
  for key, item in pairs(value) do
    result[key] = copy(item)
  end
  return result
end

local function is_power_of_two(value)
  if value <= 0 or value % 1 ~= 0 then return false end
  while value > 1 and value % 2 == 0 do
    value = value / 2
  end
  return value == 1
end

local function is_array(value)
  if #value == 0 then return false end
  for key in pairs(value) do
    if type(key) ~= "number" then return false end
  end
  return true
end

-- A table replacing a scalar has no nested defaults to check against during merge.
local introduced = setmetatable({}, { __mode = "k" })

local function merge(target, overrides, path, allow_new)
  for key, value in pairs(overrides) do
    local current = rawget(target, key)
    assert(allow_new or current ~= nil, "unknown Ilha configuration field: " .. path .. key)
    if
      type(current) == "table"
      and type(value) == "table"
      and not is_array(current)
      and not is_array(value)
    then
      merge(current, value, path .. key .. ".", allow_new or introduced[current])
    else
      target[key] = copy(value)
      if type(value) == "table" and type(current) ~= "table" then introduced[target[key]] = true end
    end
  end
end

function SystemConfig:threads_per_core() return self.threads_per_warp * self.warps_per_core end

function SystemConfig:effective_stack_remap_group_size()
  return self.stack_remap_group_size ~= 0 and self.stack_remap_group_size or self:threads_per_core()
end

--- First global-allocation address, published to firmware and HAL in SystemInfo.
--- Firmware gives every resident work-group slot a threads_per_core stack.
---@param address_map? ilha.addr_map Address map that places the stacks; ilha.addr_map by default
---@return integer
function SystemConfig:global_alloc_base(address_map)
  local map = address_map or addr
  local stacks = self.num_sm
    * self.wg_resident_limit
    * self:threads_per_core()
    * map.per_thread_stack_size
  local align = map.global_alloc_align
  return math.ceil((map.stack_base + stacks) / align) * align
end

--- Device-address regions whose memory traffic is counted apart: the
--- work-group stacks and the global allocations after them.
---@param address_map? ilha.addr_map Address map that places them; ilha.addr_map by default
---@return {name: string, addr: integer, size: integer}[]
function SystemConfig:memory_regions(address_map)
  local map = address_map or addr
  local global_alloc_base = self:global_alloc_base(map)
  return {
    { name = "stack", addr = map.stack_base, size = global_alloc_base - map.stack_base },
    {
      name = "global",
      addr = global_alloc_base,
      size = map.global_mem_base + map.global_mem_size - global_alloc_base,
    },
  }
end

--- Regions for the SM D-caches, in system addresses.
---@return {addr: integer, size: integer}[]
function SystemConfig:effective_non_cacheable_regions()
  if #self.non_cacheable_regions > 0 then return self.non_cacheable_regions end
  return {
    { addr = addr.sm_printbuf_base, size = addr.sm_printbuf_window },
    { addr = addr.noncache_region_base, size = addr.noncache_region_size },
  }
end

---@return simtix.Cache.Param
function SystemConfig:shared_cache_param()
  local param = copy(self.shared_cache)
  param.block_size_bytes = self.cache_block_size
  return param
end

function SystemConfig:validate()
  for _, field in ipairs({ "instruction_cost_cycles", "quantum_cycles" }) do
    local value = self.cp[field]
    assert(
      type(value) == "number" and value > 0 and value < math.huge,
      "system.cp." .. field .. " must be positive"
    )
  end
  assert(
    self.cp.local_memory_latency_cycles >= 0 and self.cp.local_memory_latency_cycles < math.huge,
    "system.cp.local_memory_latency_cycles must be nonnegative"
  )
  assert(
    self.num_sm >= 1
      and self.num_sm <= addr.sm_mmio_aperture / addr.sm_mmio_stride
      and self.num_sm % 1 == 0,
    "system.num_sm must fit the fixed SM MMIO aperture"
  )
  assert(self.threads_per_warp > 0 and self.warps_per_core > 0)
  for name, enabled in pairs(self.trace) do
    if name ~= "stats" and name ~= "stats_jsonl" then
      assert(type(enabled) == "boolean", "system.trace." .. name .. " must be a boolean")
    end
  end
  local sampling = self.trace.stats
  if sampling ~= false then
    assert(type(sampling) == "table", "system.trace.stats must be false or a table")
    stats.Sampler.validate(sampling)
  end
  local jsonl = self.trace.stats_jsonl
  if jsonl ~= false then
    assert(type(jsonl) == "table", "system.trace.stats_jsonl must be false or a table")
    assert(sampling ~= false, "system.trace.stats_jsonl needs system.trace.stats")
    stats.JsonLinesSink.validate(jsonl)
  end
  local group_size = self:effective_stack_remap_group_size()
  assert(is_power_of_two(group_size), "system.stack_remap_group_size must be a power of two")
  assert(
    self:threads_per_core() % group_size == 0,
    "system.stack_remap_group_size must divide threads_per_core"
  )
  assert(
    self.stack_remap_entries >= self.wg_resident_limit,
    "system.stack_remap_entries must be >= wg_resident_limit"
  )
  assert(
    self.stack_remap_entries <= addr.stack_remap_max_entries,
    "system.stack_remap_entries must not exceed the MMIO ABI maximum"
  )
  assert(
    self:global_alloc_base() < addr.global_mem_base + addr.global_mem_size,
    "system.num_sm * wg_resident_limit * threads_per_core stacks must leave global memory"
  )
end

---@return dma.DMA.Param
function SystemConfig:dma_param()
  return {
    fifo_size = 2,
    port0_block_size_bytes = self.cache_block_size,
    port1_block_size_bytes = self.cache_block_size,
    max_outstanding = 32,
    pftrace = self.trace.dma,
  }
end

---@param overrides {system?: ilha.system_config, sm?: {module?: string, param?: table<string, any>}}
---@return ilha.config
function Config:override(overrides)
  for key in pairs(overrides) do
    assert(key == "system" or key == "sm", "unknown Ilha configuration field: " .. key)
  end
  if overrides.system then merge(self.system, overrides.system, "system.", false) end
  if overrides.sm then
    for key in pairs(overrides.sm) do
      assert(key == "module" or key == "param", "unknown Ilha configuration field: sm." .. key)
    end
    if overrides.sm.module and overrides.sm.module ~= self.sm.module then self.sm.param = {} end
    if overrides.sm.module then self.sm.module = overrides.sm.module end
    if overrides.sm.param then merge(self.sm.param, overrides.sm.param, "sm.param.", true) end
  end
  return self
end

function Config:validate()
  self.system:validate()
  assert(type(self.sm.module) == "string" and self.sm.module ~= "", "sm.module is required")
  assert(type(self.sm.param) == "table", "sm.param must be a table")
end

return Config
