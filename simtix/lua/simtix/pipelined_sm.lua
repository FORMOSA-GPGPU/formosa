-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local dbg = require("dbg")
local ilha = require("ilha")
local nic = require("nic")
local simple = require("simple")
local stats = require("stats")
local simtix = require("simtix.native")

local BankedCache = require("simtix.banked_cache")
local BankedMemory = require("simtix.banked_memory")

---@class simtix.pipelined_sm.lsu_config
---@field num_inflight_slots? integer Maximum number of in-flight LSU instructions.

---@class simtix.pipelined_sm.param
---@field core? simtix.PipelinedCore.Param
---@field icache? simtix.Cache.Param
---@field dcache? simtix.banked_cache.param
---@field num_lmem_banks? integer
---@field scheduler? "lrr"|"gto"|"tl"
---@field scheduler_config? simtix.TwoLevel.Param
---@field lsu? "simple"|"coalescing_outstanding"
---@field lsu_config? simtix.pipelined_sm.lsu_config

---@class simtix.pipelined_sm.options : ilha.system.sm_options
---@field params? simtix.pipelined_sm.param Model-specific parameters; treated as read-only.

---@class simtix.pipelined_sm : ilha.system.sm
---@field protected _clock sc.clock
---@field protected _id integer
---@field protected _sc_module sc.Module
---@field protected _router nic.Router
---@field protected _core simtix.PipelinedCore
---@field protected _icache simtix.Cache
---@field protected _icache_controller ilha.CacheController
---@field protected _dcache simtix.BankedCache
---@field protected _dmem_xbars nic.Router[]
---@field protected _local_mem simtix.BankedMemory
---@field protected _mux simple.Mux
---@field protected _dcache_traffic dbg.TrafficMonitor|nil Between the data cache and the mux with system.trace.traffic.
---@field protected _local_mem_traffic dbg.TrafficMonitor|nil Between the subcores and the local memory with system.trace.traffic.
---@field protected _wg_init ilha.WGInitializer
---@field protected _core_info simple.ConstantTable
---@field protected _stack_remap simtix.StackRemapTable
---@overload fun(name: string, options: simtix.pipelined_sm.options): simtix.pipelined_sm
local PipelinedSM = {}

---@param name string
---@param options simtix.pipelined_sm.options
---@return simtix.pipelined_sm
function PipelinedSM.new(name, options)
  local id, config = options.id, options.config
  ---@type simtix.pipelined_sm.param
  local sm_param = options.params or {}
  local addr = assert(options.address_map, "SM address_map is required")
  ---@type simtix.pipelined_sm
  local self = setmetatable({}, PipelinedSM --[[@as table]])
  self._id = id
  local threads_per_core = config:threads_per_core()

  -- Instance defaults must not mutate parameters shared by callers.
  local function copy_parameters(source)
    local result = {}
    for key, value in pairs(source or {}) do
      result[key] = value
    end
    return result
  end
  ---@type simtix.Cache.Param
  local icache_param = copy_parameters(sm_param.icache)
  icache_param.block_size_bytes = icache_param.block_size_bytes or config.cache_block_size

  ---@type simtix.banked_cache.param
  local dcache_param = copy_parameters(sm_param.dcache)
  dcache_param.write_hit_policy = dcache_param.write_hit_policy or "WriteThrough"
  dcache_param.block_size_bytes = dcache_param.block_size_bytes or config.cache_block_size
  -- system.trace.cache_operations owns every cache controller's Operations track.
  assert(
    dcache_param.controller_pftrace == nil,
    "PipelinedSM: set system.trace.cache_operations, not sm.param.dcache.controller_pftrace"
  )
  dcache_param.controller_pftrace = config.trace.cache_operations
  dcache_param.non_cacheable_regions = config:effective_non_cacheable_regions()
  -- A write-back D-cache reserves one write-buffer entry per outstanding
  -- primary miss for its dirty victim, never the last entry, so give it one
  -- per MSHR entry plus that last one. Both counts go to the banks, so the
  -- buffer follows the MSHR count the banks use; four unless one is set.
  if dcache_param.write_hit_policy == "WriteBack" then
    dcache_param.mshr_entries = dcache_param.mshr_entries or 4
    dcache_param.write_buffer_entries = dcache_param.write_buffer_entries
      or dcache_param.mshr_entries + 1
  end
  -- L1 D-caches are not coherent with each other, so a write-back line would
  -- overwrite other SMs' updates to the same line, atomic results included.
  assert(
    config.num_sm == 1 or dcache_param.write_hit_policy ~= "WriteBack",
    "PipelinedSM: multiple SMs require WriteThrough L1 D-caches"
  )

  local core_param = {
    num_warps = config.warps_per_core,
    num_lanes = config.threads_per_warp,
    -- The runtime gives each thread its own slot of the stack pool.
    thread_stack_pool = {
      base = addr.stack_base,
      size = config:global_alloc_base(addr) - addr.stack_base,
      slot_size = addr.per_thread_stack_size,
    },
  }

  local pipe_param = copy_parameters(sm_param.core)

  -- Child names are local to this hierarchy-aware SM instance.
  self._core = simtix.PipelinedCore("PipelinedCore", core_param, pipe_param)
  local subcores = self._core.subcores
  local num_subcores = #subcores

  -- D-cache is mastered by every subcore.
  dcache_param.num_froms = num_subcores
  dcache_param.total_size = dcache_param.total_size or (addr.max_size + 1)
  dcache_param.num_banks = dcache_param.num_banks or num_subcores

  self._icache = simtix.Cache("ICache", icache_param)
  self._icache_controller = ilha.CacheController("ICacheController", {
    num_banks = 1,
    pftrace = config.trace.cache_operations,
  })
  self._icache_controller.bank = self._icache.cmd_port
  self._dcache = BankedCache("DCache", dcache_param)
  -- SM-private data map: LMEM, then identity map for on-chip GMEM / DDR.
  -- Cutover is local_mem_window (64 KiB), not sizeof usable LMEM (48 KiB).
  local lmem_window = addr.lmem_window
  self._dmem_xbars = {}
  for i = 1, num_subcores do
    self._dmem_xbars[i] = nic.Router("DMemXBar" .. (i - 1), {
      { addr = 0x0, size = addr.lmem_size }, -- usable local memory
      {
        addr = lmem_window,
        size = (addr.max_size - lmem_window + 1),
        subtract_start_addr = false,
      }, -- system map (GMEM @ 0x100000, DDR @ 0x80000000, ...)
    })
  end
  self._local_mem = BankedMemory("LocalMem", {
    size = addr.lmem_size,
    num_banks = sm_param.num_lmem_banks or num_subcores,
    num_froms = num_subcores,
    bank_line_size = dcache_param.block_size_bytes,
  })
  if config.trace.traffic then
    -- What the subcores read and write in the local memory, which has no
    -- fixed regions; each subcore's link passes through this one monitor.
    self._local_mem_traffic = dbg.TrafficMonitor("LocalMemTraffic", { ranges = {} })
  end

  self._mux = simple.Mux("Mux", { fifo_size = 32 })

  self._wg_init = ilha.WGInitializer("wg_init", {
    warps_per_core = config.warps_per_core,
    threads_per_warp = config.threads_per_warp,
    wg_resident_limit = config.wg_resident_limit,
    fifo_size = 4,
    pftrace = config.trace.wg_slots,
  })

  self._core_info = simple.ConstantTable("CoreInfo", {
    entries = {
      { addr = 0x00, size = 8, value = threads_per_core }, -- Max threads per core
      { addr = 0x08, size = 8, value = config.stack_remap_entries }, -- Stack remap entries
      { addr = 0x10, size = 8, value = config:effective_stack_remap_group_size() },
    },
  })

  local stack_remap = simtix.StackRemapTable("StackRemapTable", {
    entries = config.stack_remap_entries,
    region_size = addr.per_thread_stack_size * threads_per_core,
  })
  self._stack_remap = stack_remap

  self._router = nic.Router("SMRouter", {
    { addr = addr.wgi_csr_base, size = addr.wgi_csr_size }, -- WGInit
    { addr = addr.icache_csr_base, size = addr.cache_csr_size }, -- I-Cache
    { addr = addr.dcache_csr_base, size = addr.cache_csr_size }, -- D-Cache
    { addr = addr.core_csr_base, size = addr.core_csr_size }, -- Core Info Read-only
    {
      addr = addr.stack_remap_csr_base,
      size = addr.stack_remap_csr_size,
    }, -- Stack remap descriptors
  })

  -- Connections
  self._router.to[1].target = self._wg_init.port
  self._router.to[2].target = self._icache_controller.mmio_port
  self._router.to[3].target = self._dcache.mmio_port
  self._router.to[4].target = self._core_info.port
  self._router.to[5].target = self._stack_remap.mmio_port

  self._core.imem = self._icache.port

  -- Subcore (backends) configuration
  local scheduler = sm_param.scheduler or "tl"
  local scheduler_config = sm_param.scheduler_config or {}

  assert(
    scheduler == "tl" or next(scheduler_config) == nil,
    "sm.param.scheduler_config requires the tl scheduler"
  )
  local lsu_kind = sm_param.lsu or "coalescing_outstanding"
  local lsu_config = sm_param.lsu_config or {}

  assert(
    lsu_kind == "coalescing_outstanding" or next(lsu_config) == nil,
    "sm.param.lsu_config requires the coalescing_outstanding LSU"
  )
  for i, subcore in ipairs(subcores) do
    subcore:sched_init(function(name)
      if scheduler == "lrr" then
        return simtix.Lrr(core_param)
      elseif scheduler == "gto" then
        return simtix.Gto(core_param)
      elseif scheduler == "tl" then
        return simtix.TwoLevel(core_param, scheduler_config)
      else
        error("Unknown scheduler: " .. tostring(scheduler))
      end
    end)

    subcore:lsu_init(function(name)
      if lsu_kind == "simple" then return simtix.SimpleLsu(name, core_param) end

      local lsu_param = {
        cache_block_size = dcache_param.block_size_bytes,
        enable_stack_remap = true,
        granularity = 8,
        stack_group_size = config:effective_stack_remap_group_size(),
      }
      local lsu
      if lsu_kind == "coalescing_outstanding" then
        lsu_param.num_inflight_slots = lsu_config.num_inflight_slots
        lsu = simtix.CoalescingOutstandingLsu(name, core_param, lsu_param)
      else
        error("Unknown LSU: " .. tostring(lsu_kind))
      end
      lsu.stack_remap_table = stack_remap
      return lsu
    end)

    subcore:arbitrator_init(
      function(name)
        return simtix.PipelinedArbitrator(name, core_param, {
          num_read_collect_units = 4,
          num_write_collect_units = 1,
          rf_arch = "Baseline",
          num_regfile_banks = 4,
          num_subcores = num_subcores,
          num_shared_ports = 1,
          num_read_ports = 0,
          num_write_ports = 0,
          pftrace = false,
        })
      end
    )
    -- Each DMemXBar is a BankedCache master so address interleave happens
    -- before miss serialization. BankedCache muxes bank misses into one stream.
    local dmem_xbar = self._dmem_xbars[i]
    subcore.dmem = dmem_xbar.from
    local local_mem_traffic = self._local_mem_traffic
    if local_mem_traffic then
      -- The monitor's n-th incoming link continues to its n-th target.
      dmem_xbar.to[1].target = local_mem_traffic.from
      local_mem_traffic.to = self._local_mem.port
    else
      dmem_xbar.to[1].target = self._local_mem.port
    end
    dmem_xbar.to[2].target = self._dcache.port
  end

  self._wg_init.warp_ctrl_target = self._core.warp_ctrl

  -- Stats
  self.stats = stats.Group(name)
  self.stats:add_sub_group(self._core.stats)
  self.stats:add_sub_group(self._icache.stats)
  self.stats:add_sub_group(self._dcache.stats)
  self.stats:add_sub_group(self._local_mem.stats)
  if self._local_mem_traffic then self.stats:add_sub_group(self._local_mem_traffic.stats) end

  self._icache.target = self._mux.from
  if config.trace.traffic then
    -- What the data cache sends on, at SM addresses: misses, write-throughs,
    -- writebacks and uncached accesses, by memory region.
    self._dcache_traffic = dbg.TrafficMonitor("DCacheTraffic", {
      ranges = config:memory_regions(addr),
    })
    self._dcache.target = self._dcache_traffic.from
    self._dcache_traffic.to = self._mux.from
    self.stats:add_sub_group(self._dcache_traffic.stats)
  else
    self._dcache.target = self._mux.from
  end
  -- A warp exits only after the D-cache reports its write-through writes
  -- performed beyond it.
  self._dcache.write_ack_target = self._core.write_ack

  return self
end

function PipelinedSM:set_clock(clock)
  self._clock = clock
  self._core.clock = clock
  self._icache.clock = clock
  self._icache_controller.clock = clock
  self._dcache.clock = clock
  self._local_mem.clock = clock
  if self._dcache_traffic then self._dcache_traffic.clock = clock end
  if self._local_mem_traffic then self._local_mem_traffic.clock = clock end
end

function PipelinedSM:set_target(target) self._mux.to = target end

function PipelinedSM:get_port() return self._router.from end

function PipelinedSM:__index(key)
  if key == "port" then
    return self:get_port()
  elseif key == "clock" then
    return self._clock
  else
    return PipelinedSM[key]
  end
end

function PipelinedSM:__newindex(key, value)
  if key == "target" then
    self:set_target(value)
  elseif key == "clock" then
    self:set_clock(value)
  else
    rawset(self, key, value)
  end
end

setmetatable(PipelinedSM --[[@as table]], {
  __call = function(cls, ...) -- Call constructor
    return cls.new(...)
  end,
})

return require("lv.sc_module").wrap(PipelinedSM) --[[@as simtix.pipelined_sm]]
