-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local sc = require("sc")

---@class ilha.system.sm
---@field port sc.Socket
---@field target sc.Socket
---@field clock sc.clock
---@field stats stats.Group | nil

---@class ilha.system.sm_options
---@field id integer
---@field config ilha.system_config
---@field address_map ilha.addr_map Platform-owned SM address map; required. Fields are inferred from ilha.addr_map's SSOT.
---@field params? table Model-specific parameters; treated as read-only.

---@alias ilha.system.sm_ctor fun(name: string, options: ilha.system.sm_options): ilha.system.sm

---@class ilha.system.opts
---@field host fun(): ilha.host.interface How the host reaches the device (see ilha.host)

---@class ilha.system
---@field protected _period sc.time
---@field protected _clock sc.clock
---@field protected _rst_n sc.signal
---@field protected _gnd sc.signal
---@field protected _cp cp.FastISS
---@field protected _clint simple.Clint
---@field protected _timer_irq sc.signal
---@field protected _msip_irq sc.signal
---@field protected _cp_rom simple.LtMemory
---@field protected _cp_printbuf simple.PrintBuf
---@field protected _cp_exit_code_register simple.ExitCodeRegister
---@field protected _cp_pfreader simple.PerfettoReader
---@field protected _system_info simple.ConstantTable
---@field protected _cp_tcm simple.LtMemory
---@field protected _fab_cp nic.XBar
---@field protected _fab_nexus nic.Router
---@field protected _sm ilha.system.sm[]
---@field protected _sm_printbuf simple.PrintBuf[]
---@field protected _host ilha.host.interface
---@field protected _host_dma dma.DMA
---@field protected _device_dma dma.DMA
---@field protected _scratch simple.Memory
---@field protected _scratch_watcher dbg.AccessWatcher|nil
---@field protected _command_trace ilha.command_trace|nil
---@field protected _sampler stats.Sampler|nil
---@field protected _fab_agent nic.XBar
---@field protected _aligner simple.BlockAligner
---@field protected _l2cache simtix.Cache
---@field protected _gmem simple.Memory
---@field protected _dram dramsys.DRAMSys
---@field protected _dram_traffic dbg.TrafficMonitor|nil In front of DRAM with system.trace.traffic.
---@field protected _fab_sys nic.XBar
---@field protected _sc_module sc.Module
---@field stats stats.Group
---@overload fun(name: string, config: ilha.config, opts: ilha.system.opts): ilha.system
local System = {}
System.__index = System

---@param name string
---@param config ilha.config
---@param opts ilha.system.opts
---@return ilha.system
-- `name` is consumed by lv.sc_module.wrap to name the backing SystemC module.
function System.new(name, config, opts)
  local cp = require("cp")
  local dma = require("dma")
  local dramsys = require("dramsys")
  local nic = require("nic")
  local simple = require("simple")
  local simtix = require("simtix")
  local stats = require("stats")
  local workload = require("workload")
  config:validate()
  local system = config.system
  local make_sm = require(config.sm.module)
  ---@type ilha.system
  local self = setmetatable({}, System --[[@as table]])

  local util = require("lv.util")
  self._period = sc.time(system.clock_period_ns, sc.time_unit.NS)
  self._clock = sc.clock("clock", self._period)
  self._rst_n = sc.signal("rst_n", true)
  self._gnd = sc.signal("gnd", false)

  -- Fixed address-map apertures (see ilha.addr_map / generated formosa_addr_map.h)
  local addr = require("ilha.addr_map")
  local rom_size = 0x200
  local cp_tcm_base = addr.cp_tcm_base
  local cp_tcm_size = addr.cp_tcm_size
  local clint_size = addr.clint_size
  local clint_base = addr.clint_base
  local host_dma_csr_base = addr.host_dma_csr_base
  local host_dma_csr_size = addr.host_dma_csr_size
  local device_dma_csr_base = addr.device_dma_csr_base
  local device_dma_csr_size = addr.device_dma_csr_size
  local cp_csr_size = addr.cp_csr_size
  local onchip_gmem_base = addr.onchip_gmem_base
  local onchip_gmem_size = addr.onchip_gmem_size
  local scratch_base = addr.scratch_base
  local scratch_size = addr.scratch_size
  local cmd_ring_base = addr.cmd_ring_base
  local max_size = addr.max_size
  local sm_mmio_base = addr.sm_mmio_base
  local sm_mmio_stride = addr.sm_mmio_stride
  local cp_printbuf_base = addr.cp_printbuf_base
  local cp_exit_base = addr.cp_exit_base
  local cp_pfreader_base = addr.cp_pfreader_base
  local max_pfreader_tracks = 7
    + addr.cp_kernel_state_buf_size
    + addr.sm_mmio_aperture / addr.sm_mmio_stride * (1 + system.wg_resident_limit)
  local pfreader_reserved_size = 0x8 * max_pfreader_tracks

  assert(system.num_sm * sm_mmio_stride <= addr.sm_mmio_aperture)
  -- pfreader sits in CP_CTRL; keep reserved max size inside the aperture path to SM MMIO
  assert(cp_pfreader_base + pfreader_reserved_size <= addr.sm_mmio_base)
  assert(cp_pfreader_base + pfreader_reserved_size <= host_dma_csr_base)
  assert(device_dma_csr_base + device_dma_csr_size <= cp_tcm_base)
  assert(addr.fsa_mmio_base + addr.mmio_size <= sm_mmio_base)

  -- Unified scratch SRAM covers CP CSR through the ABI scratch region.
  local scratch_mem_base = addr.cp_csr_base
  local scratch_mem_end = scratch_base + scratch_size
  local scratch_mem_size = scratch_mem_end - scratch_mem_base
  assert(addr.cp_csr_base + cp_csr_size <= scratch_mem_end)
  assert(scratch_mem_size > 0)

  -- ABI v3 scratch: command ring first at scratch base, then completion pool.
  local ring_bytes = addr.cmd_ring_entries * addr.cmd_packet_size
  local pool_bytes = addr.completion_pool_bytes
  assert(pool_bytes ~= nil and pool_bytes > 0, "completion_pool_bytes required")
  assert(scratch_size >= ring_bytes + pool_bytes)
  assert(cmd_ring_base % 64 == 0, "cmd_ring_base must be 64-byte aligned")
  assert(cmd_ring_base == scratch_base, "command ring must start at scratch base")
  assert(
    addr.completion_pool_base == cmd_ring_base + ring_bytes,
    "completion pool must follow command ring"
  )

  -- CP subsys
  self._cp = cp.FastISS("cp", 0, {
    instruction_cost = system.cp.instruction_cost_cycles * self._period,
    quantum = system.cp.quantum_cycles * self._period,
    local_regions = {
      { addr = 0, size = rom_size },
      { addr = cp_tcm_base, size = cp_tcm_size },
    },
  })
  local cp_memory_latency = system.cp.local_memory_latency_cycles * self._period
  self._clint = simple.Clint("clint", 1)
  self._cp_rom = simple.LtMemory("cp_rom", { size = rom_size, latency = cp_memory_latency })
  self._cp_printbuf = simple.PrintBuf("cp_printbuf", 1)
  self._cp_exit_code_register = simple.ExitCodeRegister("cp_exit_code_register")

  local sm_content_names = {}
  for i = 0, system.num_sm - 1 do
    table.insert(sm_content_names, string.format("SM%d", i))
  end
  local pfreader_tracks = {
    { type = 2, track_name = "ma_cmd_fetch" },
    { type = 2, track_name = "ma_kernel_state_buf_alloc" },
    { type = 2, track_name = "ma_wgi_buf_alloc" },
    { type = 2, track_name = "ma_sm_alloc" },
    { type = 2, track_name = "ma_sm_retire" },
    { type = 2, track_name = "ma_cache_start" },
    { type = 2, track_name = "ma_cache_retire" },
  }
  for i = 0, addr.cp_kernel_state_buf_size - 1 do
    table.insert(pfreader_tracks, {
      type = 0,
      track_name = string.format("kernel_state_buf[%d]", i),
      content_name = { "In use" },
    })
  end
  --- Construct per sm lmem tracks
  for i = 0, system.num_sm - 1 do
    table.insert(pfreader_tracks, {
      type = 2,
      track_name = string.format("sm%d_lmem", i),
    })
  end
  --- Construct wgi_buf tracks
  local wgi_buf_count = system.num_sm * system.wg_resident_limit
  for i = 0, wgi_buf_count - 1 do
    table.insert(pfreader_tracks, {
      type = 0,
      track_name = string.format("wgi_buf[%d]", i),
      content_name = { "In use" },
    })
  end
  assert(#pfreader_tracks <= max_pfreader_tracks)

  self._cp_pfreader = simple.PerfettoReader("cp_pfreader", pfreader_tracks)
  self._cp_tcm = simple.LtMemory("cp_tcm", { size = cp_tcm_size, latency = cp_memory_latency })

  -- fab_cp: CP-private regions, then one catch-all to the nexus.
  self._fab_cp = nic.XBar("fab_cp", 1, {
    { addr = 0x0, size = rom_size }, -- ROM payload
    { addr = cp_printbuf_base, size = 0x8 }, -- printbuf
    { addr = cp_exit_base, size = 0x8 }, -- exit code register
    { addr = cp_pfreader_base, size = pfreader_reserved_size }, -- pfreader (max tracks)
    { addr = host_dma_csr_base, size = host_dma_csr_size },
    { addr = device_dma_csr_base, size = device_dma_csr_size },
    { addr = cp_tcm_base, size = cp_tcm_size }, -- TCM
    {
      addr = clint_base,
      size = max_size - clint_base,
      subtract_start_addr = false,
    }, -- CLINT / scratch / SM / GMEM / DDR via nexus
  })

  -- fab_nexus: fixed apertures (no chain packing).
  -- Agent aperture keeps absolute addresses (subtract_start_addr=false)
  -- because fab_agent is shared with the host Agent path.
  -- SM MMIO windows subtract to a per-SM local 4 KiB view for the SM router.
  local fab_nexus_mmap = {
    {
      addr = clint_base,
      size = (addr.fsa_mmio_base + addr.mmio_size) - clint_base,
      subtract_start_addr = false,
    }, -- agent (CLINT + scratch)
  }
  for i = 0, system.num_sm - 1 do
    table.insert(fab_nexus_mmap, {
      addr = sm_mmio_base + i * sm_mmio_stride,
      size = sm_mmio_stride,
    })
  end
  -- System fabric (on-chip GMEM + DDR); identity addresses
  table.insert(fab_nexus_mmap, {
    addr = onchip_gmem_base,
    size = max_size,
    subtract_start_addr = false,
  })
  self._fab_nexus = nic.Router("fab_nexus", fab_nexus_mmap)

  local rom_elf = workload.ELF(util.runfile("bin/fwrom.elf"))
  self._cp_rom:load_elf(rom_elf)

  -- SM subsys
  self._sm = {}

  for i = 1, system.num_sm do
    local id = i - 1
    local sm = make_sm("SM" .. id, {
      id = id,
      config = system,
      params = config.sm.param,
      address_map = addr,
    })
    sm.clock = self._clock
    table.insert(self._sm, sm)
  end

  -- Agent subsys
  self._system_info = simple.ConstantTable("SystemInfo", {
    entries = {
      { addr = addr.system_info_off_abi_version, size = 8, value = addr.system_info_version },
      { addr = addr.system_info_off_length, size = 8, value = addr.system_info_length },
      { addr = addr.system_info_off_num_sm, size = 8, value = system.num_sm },
      { addr = addr.system_info_off_threads_per_warp, size = 8, value = system.threads_per_warp },
      { addr = addr.system_info_off_warps_per_core, size = 8, value = system.warps_per_core },
      { addr = addr.system_info_off_local_mem_size, size = 8, value = addr.lmem_size },
      {
        addr = addr.system_info_off_shared_cache_size,
        size = 8,
        value = system.shared_cache.cache_size_bytes,
      },
      { addr = addr.system_info_off_cache_block_size, size = 8, value = system.cache_block_size },
      {
        addr = addr.system_info_off_global_alloc_base,
        size = 8,
        value = system:global_alloc_base(),
      },
      -- mtime ticks once per cycle of the clock the CLINT runs on.
      {
        addr = addr.system_info_off_timebase_frequency,
        size = 8,
        value = math.floor(1e9 / system.clock_period_ns + 0.5),
      },
    },
  })
  self._host = assert(opts.host, "opts.host: a host interface from ilha.host")()
  -- Host memory, behind port 0, has no cache blocks and costs no simulated
  -- time, so only the device side's blocks split a host copy. Cutting at the
  -- host buffer's blocks too would make device traffic depend on where the
  -- host program's buffer happens to start.
  local host_dma_param = system:dma_param()
  host_dma_param.port0_block_size_bytes = 0
  self._host_dma = dma.DMA("host_dma", host_dma_param)
  self._device_dma = dma.DMA("device_dma", system:dma_param())
  local function u64_le(value)
    local bytes = {}
    for i = 1, 8 do
      bytes[i] = value % 256
      value = math.floor(value / 256)
    end
    return bytes
  end

  self._scratch = simple.Memory("scratch", { size = scratch_mem_size })
  local csr_off = addr.cp_csr_base - scratch_mem_base
  self._scratch:write_bytes(csr_off + 0x18, u64_le(cmd_ring_base)) -- CMD_RING_BASE
  self._scratch:write_bytes(csr_off + 0x20, u64_le(64)) -- CMD_SIZE
  self._scratch:write_bytes(csr_off + 0x28, u64_le(addr.cmd_ring_entries)) -- CMD_RING_SIZE
  local fab_agent_mmap = {
    { addr = clint_base, size = clint_size }, -- CLINT (reboot + timer)
    { addr = addr.system_info_base, size = addr.system_info_size }, -- hardware capabilities
    { addr = scratch_mem_base, size = scratch_mem_size }, -- scratch (CP CSR + ABI ring)
  }
  self._fab_agent = nic.XBar("fab_agent", 2, fab_agent_mmap)

  -- A PCI host reaches these windows through BAR0.
  local host_bar_end = addr.host_bar_base + addr.host_bar_size
  for _, window in ipairs(fab_agent_mmap) do
    assert(
      window.addr >= addr.host_bar_base and window.addr + window.size <= host_bar_end,
      "fab_agent window outside the host BAR"
    )
  end

  -- Global memories
  self._l2cache = simtix.Cache("L2Cache", system:shared_cache_param())
  self._aligner = simple.BlockAligner("Aligner" .. system.cache_block_size, system.cache_block_size)
  self._gmem = simple.Memory("gmem", { size = onchip_gmem_size })
  self._dram = dramsys.DRAMSys("dram", {
    config = system.dram_config,
  })
  -- fab_sys masters: nexus, SMs, host_dma.port1, device_dma.port0, device_dma.port1
  -- Model the GMEM/L2 link as a pipelined 128-bit fabric. The fixed
  -- delays approximate the request and response paths of the reference XBar.
  self._fab_sys = nic.XBar("fab_sys", 4 + system.num_sm, {
    { addr = onchip_gmem_base, size = onchip_gmem_size }, -- on-chip GMEM
    { addr = addr.global_mem_base, size = addr.global_mem_size }, -- DDR global
  }, {
    period = self._period,
    forward_cycles = 3,
    response_cycles = 1,
    bytes_per_cycle = 16,
  })
  -- connections
  self._timer_irq = sc.signal("timer_irq", false)
  self._msip_irq = sc.signal("msip_irq", false)
  self._clint.timer_irq[1](self._timer_irq)
  self._clint.msip_irq[1](self._msip_irq)
  self._cp.timer_int(self._timer_irq)
  self._cp.sw_int(self._msip_irq)
  self._cp.ext_int(self._gnd)
  self._cp.target = self._fab_cp.core_side

  self._fab_cp.mem_side[1].target = self._cp_rom.port
  self._fab_cp.mem_side[2].target = self._cp_printbuf.port
  self._fab_cp.mem_side[3].target = self._cp_exit_code_register.port
  self._fab_cp.mem_side[4].target = self._cp_pfreader.slave_port
  self._fab_cp.mem_side[5].target = self._host_dma.slave_port
  self._fab_cp.mem_side[6].target = self._device_dma.slave_port
  self._fab_cp.mem_side[7].target = self._cp_tcm.port
  self._fab_cp.mem_side[8].target = self._fab_nexus.from

  self._cp.clock = self._clock
  self._clint.clock = self._clock
  self._cp_printbuf.clock = self._clock

  -- sm subsys connections fab_nexus
  local sys_core_side = self._fab_sys.core_side
  self._fab_nexus.to[1].target = self._fab_agent.core_side
  for i = 1, system.num_sm do
    self._fab_nexus.to[1 + i].target = self._sm[i].port
  end
  self._fab_nexus.to[2 + system.num_sm].target = sys_core_side

  -- sm subsys connections
  for i = 1, system.num_sm do
    self._sm[i].target = sys_core_side
  end

  -- Shared fab_agent connections
  self._host.target = self._fab_agent.core_side
  self._host_dma.port1_target = sys_core_side
  self._device_dma.port0_target = sys_core_side
  self._device_dma.port1_target = sys_core_side
  self._fab_agent.mem_side[1].target = self._clint.port
  self._fab_agent.mem_side[2].target = self._system_info.port
  if system.trace.commands then
    local dbg = require("dbg")
    -- Host-command trace: decode the Host ABI traffic on the scratch link.
    -- The watcher forwards every transport call without consuming time.
    local command_trace = require("ilha.command_trace")({
      addr = addr,
      base = scratch_mem_base,
    })
    self._command_trace = command_trace
    self._scratch_watcher = dbg.AccessWatcher("scratch_watcher", {
      watch = command_trace:watch_ranges(),
      on_write = function(link_addr, data, enables, annotation)
        command_trace:on_write(link_addr, data, enables, annotation)
      end,
    })
    self._fab_agent.mem_side[3].target = self._scratch_watcher.from
    self._scratch_watcher.to = self._scratch.port
  else
    self._fab_agent.mem_side[3].target = self._scratch.port
  end
  self._scratch.clock = self._clock

  self._host_dma.port0_target = self._host.port

  self._fab_sys.mem_side[1].target = self._gmem.port
  self._fab_sys.mem_side[2].target = self._l2cache.port
  self._l2cache.target = self._aligner.from
  if system.trace.traffic then
    local dbg = require("dbg")
    -- What reaches DRAM, by memory region; DRAM sees DDR addresses from
    -- global_mem_base on.
    local ranges = {}
    for _, region in ipairs(system:memory_regions(addr)) do
      assert(
        region.addr >= addr.global_mem_base
          and region.addr + region.size <= addr.global_mem_base + addr.global_mem_size,
        "memory region " .. region.name .. " is outside DDR"
      )
      table.insert(ranges, {
        name = region.name,
        addr = region.addr - addr.global_mem_base,
        size = region.size,
      })
    end
    self._dram_traffic = dbg.TrafficMonitor("DRAMTraffic", { ranges = ranges })
    self._dram_traffic.clock = self._clock
    self._aligner.to = self._dram_traffic.from
    self._dram_traffic.to = self._dram.port
  else
    self._aligner.to = self._dram.port
  end
  self._gmem.clock = self._clock
  self._l2cache.clock = self._clock

  self.stats = stats.Group("System")
  self.stats:add_sub_group(self._cp.stats)
  for _, sm in ipairs(self._sm) do
    self.stats:add_sub_group(sm.stats)
  end
  self.stats:add_sub_group(self._l2cache.stats)
  if self._dram_traffic then
    local traffic = self._dram_traffic.stats
    -- DRAM's traffic in the system cycles its peak bandwidth takes to move it.
    local peak_bytes_per_cycle = self._dram.max_bandwidth * system.clock_period_ns * 1e-9
    local function peak_bandwidth_cycles(name, bytes, what)
      traffic:add_real_formula(
        name,
        "System cycles that DRAM's peak bandwidth takes to move "
          .. what
          .. " by the responses that took effect on its link; divided by an"
          .. " interval's cycles, their throughput as a share of the peak, not"
          .. " the bus's use",
        bytes / peak_bytes_per_cycle
      )
    end
    local read_bytes, write_bytes = traffic:get("read_bytes"), traffic:get("write_bytes")
    peak_bandwidth_cycles("read_peak_bandwidth_cycles", read_bytes, "the bytes read")
    peak_bandwidth_cycles("write_peak_bandwidth_cycles", write_bytes, "the bytes written")
    peak_bandwidth_cycles(
      "peak_bandwidth_cycles",
      read_bytes + write_bytes,
      "the bytes read and written"
    )
    self.stats:add_sub_group(traffic)
  end

  if system.trace.stats then
    local trace = require("trace")
    self._sampler = stats.Sampler(self.stats, self._clock, system.trace.stats)
    self._sampler:add_sink(trace.CounterSink())
    local jsonl = system.trace.stats_jsonl
    if jsonl then self._sampler:add_sink(stats.JsonLinesSink(self._clock, jsonl)) end
  end

  return self
end

function System:_initialize()
  self._rst_n:write(false)
  sc.start(5 * self._period)
  self._rst_n:write(true)
  -- Sampling leaves out the reset cycles.
  if self._sampler then self._sampler:start() end
  self._host:start()
end

---@param cycles integer
function System:start(cycles) sc.start(cycles * self._period) end

setmetatable(System --[[@as table]], {
  __call = function(cls, ...) return cls.new(...) end,
})

return require("lv.sc_module").wrap(System, {
  -- Starting simulation completes SystemC elaboration, so it must happen
  -- after the sc.Module constructor and its hierarchy scope have returned.
  after_construct = function(system) system:_initialize() end,
})
