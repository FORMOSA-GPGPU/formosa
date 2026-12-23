<!--
SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University

SPDX-License-Identifier: Apache-2.0
-->

# ILHA

ILHA (Ilha Lua Hardware Architecture) composes Lunaverse modules and SM
implementations into the FORMOSA system platform. It owns system configuration,
the hardware/software address-map ABI, platform runfiles, and platform-specific
lv bindings. simtix owns the SM implementations.

## Choose a system configuration

After building the simulator and its platform runfiles, launch the daemon from
the build directory's `bin/` folder. The examples below use `build/`:

```bash
# APCCAS2026 defaults: one SM, 16 warps × 4 lanes, LPDDR4.
./build/bin/daemon.lua

# One larger SM: 32 warps × 32 lanes (1024 threads), LPDDR4-3200.
./build/bin/daemon.lua --config large_sm
```

[`lua/ilha/config.lua`](lua/ilha/config.lua) holds the APCCAS2026 defaults.
[`configs/apccas2026.lua`](configs/apccas2026.lua) returns `{}`; named and external
configuration files supply overrides to those defaults. For example:

```lua
-- experiment.lua
return {
  system = {
    num_sm = 2,
    threads_per_warp = 32,
    warps_per_core = 32,
    dram_config = "dram/experiment.json",
  },
  sm = {
    module = "simtix.pipelined_sm",
    param = {
      dcache = { cache_size_bytes = 0x8000 },
    },
  },
}
```

```bash
./build/bin/daemon.lua --config ./experiment.lua
```

`dram/experiment.json` resolves relative to `experiment.lua`. Use an existing
DRAMSys configuration and its referenced resources at that path.

## Override system and SM parameters separately

`system` controls system-wide configuration; `sm.module` selects the SM
implementation and `sm.param` holds its microarchitecture parameters.

```lua
-- system.lua: contents of the system block only.
return {
  num_sm = 2,
  clock_period_ns = 2.5,
}
```

```lua
-- sm.lua: parameters for the selected SM only.
---@type simtix.pipelined_sm.param
local param = {
  core = { num_subcores = 4 },
  icache = { replacement_policy = "lru" },
  dcache = { num_banks = 4, cache_size_bytes = 0x8000 },
}
return param
```

```bash
./build/bin/daemon.lua --config large_sm \
  --system-config ./system.lua \
  --sm simtix.pipelined_sm --sm-param ./sm.lua
```

[`lua/ilha/config_cli.lua`](lua/ilha/config_cli.lua) applies settings in this fixed order,
regardless of argument order:

```text
APCCAS2026 defaults → --config → --system-config → --sm → --sm-param
```

Named tables merge recursively; arrays replace the previous array. Changing
`sm.module` clears the old SM parameters. Each runner process configures one
system through the `ilha.config` singleton.

I-cache fields use `simtix.Cache.Param`; D-cache fields use
`simtix.banked_cache.param`. Unspecified component fields use `LV_SCHEMA`
defaults or the owning Lua composition's defaults. APCCAS2026 explicitly
selects its D-cache capacity, WriteThrough policy, and MSHR count in
`ilha.config`. L1 D-caches are not coherent with each other, so
`simtix.pipelined_sm` rejects a WriteBack D-cache when `num_sm` is above 1.
Parameter annotations provide LuaLS completion and navigation; system fields
are inferred from the defaults table. CacheController is wired inside the SM
and is not an `sm.param` field.

`system.non_cacheable_regions` is the only list of uncached ranges on the data
path: every SM's L1 D-cache and the shared L2 bypass it, and no SM takes
D-cache regions of its own in `sm.param`. An empty list selects the platform's
regions, the SM printf buffer and the non-cache DDR region; a list given in
`--config` or `--system-config` replaces them, so keep those two if the system
still needs them. Instruction fetch is separate: `simtix.pipelined_sm` takes
I-cache regions in `sm.param.icache.non_cacheable_regions`.

`system.shared_cache` holds the shared L2's `simtix.Cache.Param` fields. A
cache's write buffer holds both the writes it issues and the dirty victims it
evicts: in a write-back cache each outstanding primary miss reserves one entry
for its victim, and a reservation never takes the last entry, so a write-back
cache needs at least two entries and `mshr_entries + 1` to let every MSHR entry
reserve. `ilha.config` sets `system.shared_cache.write_buffer_entries` to
`mshr_entries + 1` (17) when it loads, so overriding `mshr_entries` alone keeps
17 entries; set `write_buffer_entries` along with it. A WriteBack D-cache in
`simtix.pipelined_sm` defaults to four MSHR entries and one write buffer entry
more than its MSHR count.

## Compose and run the system in Lua

A custom runner can apply overrides directly before constructing the system:

```lua
local sc = require("sc")
local Config = require("ilha.config")
local System = require("ilha.system")
local Host = require("ilha.host")

Config:override({
  system = { num_sm = 2 },
  sm = { param = { dcache = { cache_size_bytes = 0x8000 } } },
})

local system = System("System", Config, {
  host = Host.ipc("/tmp/formosa.sock"),
})
system:start(1000) -- simulation cycles
sc.stop()
```

Derived values are methods, so overrides need no separate recomputation:

```lua
local Config = require("ilha.config")
Config:override({ system = { threads_per_warp = 32, warps_per_core = 32 } })
assert(Config.system:threads_per_core() == 1024)
```

System validates the configuration, creates the shared fabric, memories, CP,
and host agent, and instantiates the selected SM for each ID. The SM constructor
receives only its system settings, parameters, and platform address map:

```lua
-- Equivalent to one SM construction inside ilha.system:
local make_sm = require(Config.sm.module)
local sm = make_sm("SM0", {
  id = 0,
  config = Config.system,
  params = Config.sm.param,
  address_map = require("ilha.addr_map"),
})
```

The atomic and pipelined Simtix compositions instantiate ILHA components,
so both require the `ilha.native` shared library at runtime.

## Trace host commands

When lv is built with Perfetto, `system.trace.commands = true` in a
`--system-config` file records these tracks without changing simulated timing:

| Track | Recorded by | One slice per |
|---|---|---|
| `Host commands/Kernels`, `Memory copies`, `Cache commands`, `Barriers` | `ilha.command_trace` on a `dbg.AccessWatcher` in front of `scratch` | Host command, from the CP consuming it to the CP publishing its completion |
| `Host commands/Submissions` | the same | Host doorbell (instant) |

A command slice starts when the CP's write advancing RD_PTR completes on the
scratch link, after the CP has read the packet, and ends when its write of the
command's completion slot completes there. It includes the firmware's own work
on the command: dispatching a kernel and retiring its last work-group, or, for
a memory copy, waiting for earlier kernels and cache commands, the cache
maintenance and the DMA transfer. The time a command waits in the ring shows as
the gap after its `Submissions` instant; the host noticing the completion is
not traced. The WG slot tracks show when work-groups run on each SM, and its
Active track when its core has an active warp.

A command slice is named by the `label` the host passed in
`FsaKernelLaunchInfo` or `FsaMemoryCopyInfo`, such as the kernel name, or else
by its type, such as `memcpy H2D` or `kernel 0x830030c0` (the kernel's
trampoline); sizes and geometry are its arguments.
Overlapping commands of one type open further lanes (`Cache commands #2`).
With `trace.commands = false`, the default, the watcher is not on the link.
The decoder reads packets through the LuaJIT FFI, from the declarations of
`hal/src/hal/command_packet.h` that `ilha.command_packet_abi` carries, preprocessed
at build time, so it holds no copy of the packet layout. `ilha.command_packet_abi`
also holds the constants the FFI cannot see: the bytes of the completion token
and slot fields, the result codes and the kernel dispatch flags.

The firmware phases of a command have their own switches, all true by
default:

| Track | Switch | Recorded by | One slice per |
|---|---|---|---|
| `host_dma/Transfer`, `device_dma/Transfer` | `trace.dma` | `dma.DMA` | DMA transfer; an empty transfer, an invalid descriptor and a bus error are instants |
| `…CacheController/Operations` | `trace.cache_operations` | `ilha.CacheController` | Flush or invalidate on one cache, including those a memory copy issues internally |
| `…wg_init/WG slot N` | `trace.wg_slots` | `ilha.WGInitializer` | Work group resident in that slot of one SM, from dispatch to completion |
| `…wg_init/Active` | `trace.wg_slots` | `ilha.WGInitializer` | Run of time in which the SM's core has an active warp; a warp waiting at a barrier or handling an ecall or exception is not active |

An Active slice is timed when the core's active mask changes, as the
work-group initializer sees it. The pipelined core counts `active_cycles` on
rising clock edges, and whether a change made at an edge precedes that count
depends on delta-cycle order, so each end of a slice may be one cycle off the
counted cycles: the slices add up to `active_cycles` within two cycles per
slice, plus the truncation of timestamps to whole ns.

Module-level Perfetto switches use `pftrace` (default: false). For example,
`dma.DMA("dma", { pftrace = true })` traces transfers. `simtix.BankedCache` passes
its `pftrace` to each cache bank, as `simtix.BankedMemory` does, and
`controller_pftrace` switches its maintenance controller's Operations track. In
the pipelined SM, `system.trace.cache_operations` sets `controller_pftrace` for
the D-cache composite. The system-level classification switches above and the
`lv-enable-perfetto` build option remain separate.

## Sample statistics over time

Pass `--system-config configs/stats/sampling.lua` for IPC, stall, memory and cache tracks
every 1000 system clock cycles. It also turns on `trace.traffic` for memory traffic tracks (see
[Count memory traffic](#count-memory-traffic)). A custom override can select other tracks.

```lua
return { trace = { stats = {
  period_cycles = 200,
  select = { "SM*.**.ipc", "L2Cache.total_misses" },
  exclude = { "SM1.**" },
} } }
```

Paths start below `System`. Wildcards match within a name. A `**` segment spans zero or more
levels. Optional `exclude` patterns hide matching outputs. Arrays are selected as a unit.
Perfetto shows one track per selected scalar or array element under `Statistics`, with one level
per stats group, such as `Statistics → SM0 → PipelinedCore → ipc`. Tracks follow the order of
the `select` patterns.

Sampling starts after reset. Each value is plotted at its interval start. Counters report
changes and formulas use those changes (IPC is retired instructions divided by active cycles).
Formula tracks show the expression. Undefined ratios and intervals crossing a reset give NaN.
An interval excludes its end, except the last includes activity through stop. Set `trace.stats = false` to disable sampling.

### Count memory traffic

No component's statistics count what crosses the memory links. With
`system.trace.traffic = true`, a `dbg.TrafficMonitor` sits between each
pipelined SM's `DCache` and its memory port, between its subcores and its
`LocalMem`, and between the L2's block aligner and DRAM. Their statistics join
the dump and can be sampled:

| Group | Counts |
|---|---|
| `SM<n>.DCacheTraffic` | What the data cache sends on, at SM addresses: misses, write-throughs, writebacks and uncached accesses |
| `SM<n>.LocalMemTraffic` | What the subcores read and write in the local memory, as their LSUs see it, waits for busy banks included; one monitor carries every subcore's link |
| `DRAMTraffic` | What reaches DRAM, at addresses from `global_mem_base` on |

Each monitor counts a read or write once its response takes effect, by its
TLM command: an atomic, which carries a read command, counts as one read,
while the local memory's banks count it as a read and a write. The data-cache
and DRAM monitors count it in the memory region holding its address.
`SystemConfig:memory_regions()` names the regions from `ilha.addr_map`:
`stack`, the work-group stacks from `stack_base`, and `global`, the global
allocations from `global_alloc_base` to the end of DDR; `other` counts the
rest, such as the uncached DDR region and on-chip GMEM. The local memory has
no fixed regions, so its monitor counts only in its own group. Each region's
group, and the monitor's group for all of them together, has:

| Statistic | Value | Sampled over an interval |
|---|---|---|
| `reads`, `writes` | Completed transactions | Those completed in the interval |
| `read_bytes`, `write_bytes` | Their bytes | Divided by the interval's cycles: bytes per cycle |
| `read_latency_ps`, `write_latency_ps` | Sum of their times from request to response, in ps | — |
| `read_latency`, `write_latency` | The same in system cycles | Divided by the interval's cycles: approaches the transactions in flight while they are short against the interval |
| `avg_read_latency`, `avg_write_latency` | Average cycles from request to response | Average over those completed in the interval |

A transaction counts when its response takes effect: when the response
crosses the link, after any delay annotated on that call, in the interval that
holds that time. A long transaction that crosses a boundary therefore adds its
whole latency to the later interval, so a latency per cycle only approaches the
transactions in flight; counting them exactly would take the sampler settling
the time in flight at each boundary. An interval lasts `period_cycles` cycles,
except the last, which ends when sampling stops.

`DRAMTraffic.peak_bandwidth_cycles` divides the bytes read and written by the
responses that took effect on DRAM's link by those that
`dramsys.DRAMSys.max_bandwidth`, the memory's peak over every channel, moves
per system cycle: the system cycles the peak bandwidth takes to move them.
Divided by an interval's cycles, it gives their throughput as a share of the
peak, which `read_peak_bandwidth_cycles` and `write_peak_bandwidth_cycles`
split into reads and writes. It does not measure the bus's use, which bursts,
refreshes and turnarounds raise.

The monitors pass every call on unchanged and consume no simulated time; the
HAL `trace-invariance` test checks that the other statistics stay identical.
With `trace.traffic = false`, the default, the monitors are not on the links.

## Keep software and hardware consistent

[`lua/ilha/addr_map.lua`](lua/ilha/addr_map.lua) owns the fixed platform address map and
platform ABI. Component register contracts live in lv's shared C headers.
Xmake's `ilha-platform-data` target invokes two Lua generators, including for
HAL/firmware-only builds:

```text
ilha/lua/ilha/addr_map.lua
  ├─ scripts/generate_header.lua → formosa_addr_map.h
  └─ scripts/generate_linker.lua → ilha_memory.ld
```

Xmake places the generated files in the target's autogen directory and supplies
that include path through its dependency. Changing an experimental configuration
does not change the fixed address-map ABI.

The address map also holds the default `clock_period_ns`, which `ilha.config`
uses. Firmware's FreeRTOS tick is built from the generated
`FSA_SYSTEM_FREQUENCY`, so a run that overrides `system.clock_period_ns`
changes the tick length; SystemInfo still reports that run's timebase.

Runtime capabilities come from the same settings that construct the hardware:

```text
Config.system.num_sm = 2
  ├─ System instantiates SM0 and SM1
  └─ SystemInfo.NUM_SM = 2 → HAL reads it when connecting
```

SystemInfo is a `simple.ConstantTable` on `fab_agent` at `0x60000`, accessible
to both the host and CP. ABI v1 contains version, length, SM count, warp/lane
counts, local-memory size, shared-cache size, cache-block size, the
global-allocation base, and the timebase frequency (CLINT `mtime` ticks per
second). Its valid length is `0x50`; each field is read
individually as an unsigned 64-bit little-endian value using generated offsets.
HAL validates version and length on connection; there is no
hardware-configuration environment dump.

Work-group stacks start at the fixed `stack_base`. Firmware gives every
resident work-group slot a stack for `threads_per_core` threads, so the system
reserves `num_sm × wg_resident_limit × threads_per_core × per_thread_stack_size`
bytes and starts global allocations at the next multiple of
`global_alloc_align` (`SystemConfig:global_alloc_base()`). SystemInfo reports
that base, so a larger configuration needs no address-map or SDK rebuild.

DMA offsets/status and CLINT offsets come from the headers under
`lv/device/include/lv/mmio/`. Software driver APIs live separately under
`lv/device/include/lv/drivers/`.
`formosa_addr_map.h` includes these contracts and retains the `FSA_DMA_*` and
`FSA_CLINT_*` compatibility names. The `lv.device` dependency supplies the
maintained headers; HAL/firmware builds need no lv executable or SystemC dependency.
