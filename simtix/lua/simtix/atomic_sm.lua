-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local ilha = require("ilha")
local nic = require("nic")
local simple = require("simple")
local stats = require("stats")
local simtix = require("simtix.native")

---@class simtix.atomic_sm : ilha.system.sm
---@field protected _clock sc.clock
---@field protected _id integer
---@field protected _sc_module sc.Module
---@field protected _router nic.Router
---@field protected _core simtix.AtomicCore
---@field protected _dmem_xbar nic.Router
---@field protected _local_mem simtix.AtomicMemory
---@field protected _l1cache simtix.Cache
---@field protected _icache_controller ilha.CacheController
---@field protected _dcache_controller ilha.CacheController
---@field protected _wg_init ilha.WGInitializer
---@field protected _core_info simple.ConstantTable
---@field protected _stack_remap simple.DummyTarget
---@overload fun(name: string, options: ilha.system.sm_options): simtix.atomic_sm
local AtomicSM = {}

---@param name string
---@param options ilha.system.sm_options
---@return simtix.atomic_sm
function AtomicSM.new(name, options)
  local id, config = options.id, options.config
  local addr = assert(options.address_map, "SM address_map is required")
  -- The L1 bypasses the system's regions; an older file would otherwise lose its own.
  assert(
    (options.params or {}).non_cacheable_regions == nil,
    "AtomicSM: set system.non_cacheable_regions (--system-config), not "
      .. "sm.param.non_cacheable_regions; the system's regions apply to every SM's L1 "
      .. "and to the shared L2"
  )
  ---@type simtix.atomic_sm
  local self = setmetatable({}, AtomicSM --[[@as table]])
  self._id = id
  local threads_per_core = config:threads_per_core()

  -- Child names are local to this hierarchy-aware SM instance.
  self._core = simtix.AtomicCore("AtomicCore", {
    num_warps = config.warps_per_core,
    num_lanes = config.threads_per_warp,
    -- The runtime gives each thread its own slot of the stack pool.
    thread_stack_pool = {
      base = addr.stack_base,
      size = config:global_alloc_base(addr) - addr.stack_base,
      slot_size = addr.per_thread_stack_size,
    },
  })

  self._l1cache = simtix.Cache("L1Cache", {
    write_hit_policy = "WriteThrough",
    cache_size_bytes = 0x1000,
    block_size_bytes = config.cache_block_size,
    non_cacheable_regions = config:effective_non_cacheable_regions(),
  })
  local lmem_window = addr.lmem_window
  self._dmem_xbar = nic.Router("DMemXBar", {
    { addr = 0x0, size = addr.lmem_size }, -- usable local memory
    {
      addr = lmem_window,
      size = (addr.max_size - lmem_window + 1),
      subtract_start_addr = false,
    }, -- system map identity
  })
  self._local_mem = simtix.AtomicMemory("LocalMem", {
    size = addr.lmem_size,
  })

  self._icache_controller = ilha.CacheController("ICacheController", {
    verbose = false,
    num_banks = 0,
    -- No cache sits behind it, so its commands are not operations to trace.
    pftrace = false,
  })
  self._dcache_controller = ilha.CacheController("DCacheController", {
    verbose = false,
    num_banks = 1,
    pftrace = config.trace.cache_operations,
  })
  self._dcache_controller.bank = self._l1cache.cmd_port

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

  -- MMIO compatibility; AtomicCore ignores stack-remap descriptors.
  self._stack_remap = simple.DummyTarget("StackRemapTable", {})

  self._router = nic.Router("SMRouter", {
    { addr = addr.wgi_csr_base, size = addr.wgi_csr_size }, -- WGInit
    { addr = addr.icache_csr_base, size = addr.cache_csr_size }, -- CacheController (I-Cache)
    { addr = addr.dcache_csr_base, size = addr.cache_csr_size }, -- L1Cache (D-Cache)
    { addr = addr.core_csr_base, size = addr.core_csr_size }, -- Core Info Read-only
    {
      addr = addr.stack_remap_csr_base,
      size = addr.stack_remap_csr_size,
    }, -- Stack remap descriptors
  })

  self._router.to[1].target = self._wg_init.port
  self._router.to[2].target = self._icache_controller.mmio_port
  self._router.to[3].target = self._dcache_controller.mmio_port
  self._router.to[4].target = self._core_info.port
  self._router.to[5].target = self._stack_remap.port

  self._core.target = self._dmem_xbar.from
  self._dmem_xbar.to[1].target = self._local_mem.port
  self._dmem_xbar.to[2].target = self._l1cache.port
  self._core:sched_init(
    function(name)
      return simtix.Lrr({
        num_warps = config.warps_per_core,
      })
    end
  )
  self._wg_init.warp_ctrl_target = self._core.warp_ctrl

  self.stats = stats.Group(name)
  self.stats:add_sub_group(self._core.stats)
  self.stats:add_sub_group(self._l1cache.stats)

  return self
end

function AtomicSM:set_clock(clock)
  self._clock = clock
  self._core.clock = clock
  self._icache_controller.clock = clock
  self._dcache_controller.clock = clock
  self._l1cache.clock = clock
  self._local_mem.clock = clock
end

function AtomicSM:set_target(target) self._l1cache.target = target end

function AtomicSM:get_port() return self._router.from end

function AtomicSM:__index(key)
  if key == "port" then
    return self:get_port()
  elseif key == "clock" then
    return self._clock
  else
    return AtomicSM[key]
  end
end

function AtomicSM:__newindex(key, value)
  if key == "target" then
    self:set_target(value)
  elseif key == "clock" then
    self:set_clock(value)
  else
    rawset(self, key, value)
  end
end

setmetatable(AtomicSM --[[@as table]], {
  __call = function(cls, ...) --Call constructor
    return cls.new(...)
  end,
})

return require("lv.sc_module").wrap(AtomicSM) --[[@as simtix.atomic_sm]]
