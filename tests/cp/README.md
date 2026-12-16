<!--
SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
SPDX-License-Identifier: Apache-2.0
-->

# CPU test harness

Build and run every available adapter from the repository root, inside the
development shell:

```sh
xmake f -m release
xmake test -j8 'cp-*/**' 'scalar-riscv-test*/**' 'lv/cp/**'
```

Run individual programs using the lv executable from the same build:

```sh
./build/bin/lv tests/cp/riscv-test/run.lua -h
./build/bin/lv tests/cp/riscv-test/run.lua --core cp.command_processor
./build/bin/lv tests/cp/riscv-test/run.lua --core simtix.scalar_core
./build/bin/lv tests/cp/interrupt/run.lua --core cp.command_processor
./build/bin/lv tests/cp/prog0/run.lua --core simtix.scalar_core --golden tests/cp/prog0/rv64.golden
./build/bin/lv tests/cp/coremark/run.lua --core cp.command_processor
./build/bin/lv tests/cp/coremark/run.lua --core simtix.scalar_core --profile validation
./build/bin/lv tests/cp/dhrystone/run.lua --core simtix.scalar_core
```

`--core` is a Lua module name, passed directly to `require`. The runner finds
its ELF automatically. Use `--elf` for another ELF; the ISA test also needs a
matching `.tests` file beside it. Xmake runs these same scripts.
Xmake stages the default ELF/manifest runfiles during build, so direct lv execution
does not require `--elf` or an Xmake launcher. If using `xmake f -o <builddir>`,
use `<builddir>/bin/lv`.

`prog0` compares 45 memory words against the golden file passed with `--golden`.
Choose `rv32.golden` or `rv64.golden` to match the core. Its fixed
layout (code at zero, completion at `0x7ffc`, results at `0x8000`) is part of the
program: the AUIPC golden depends on instruction addresses. Supply a matching
golden file when using a custom ELF.

The platform uses `nic.XBar` and `simple.LtMemory`. Before simulation it loads
PT_LOAD **physical** addresses relative to `ram_base` into its owned RAM and zeros
BSS; CPU test images are identity-linked (virtual address equals physical address).
Custom images must follow the same bare-metal mapping. This intentionally uses
the memory loader rather than pre-elaboration debug transport: multi-socket
debug callbacks are connected only at elaboration. Runtime observations use the
debugger through the crossbar. `cp_test.memory_policy` excludes externally observed
mailboxes and interrupt probes from FastISS private run-ahead, even though RAM
can grant a larger DMI range.

## How it works

- [Core adapters](lua/cp_test/cores/) implement the [cp_test.core interface](lua/cp_test/system.lua)
  and use `lv.sc_module` to expose capabilities, ports, and `boot(entry)`.
- [cp_test.platform](lua/cp_test/platform.lua) defines the memory layout and reset duration in cycles.
- [cp_test.system](lua/cp_test/system.lua) builds memory, UART, and an optional CLINT, wires
  the core, and runs an ELF.
- Each program directory owns its sources, runner, and checker tests. Reusable
  Lua checkers live under `lua/cp_test/`. Programs select cores by capability.
  For example, `interrupt/` requires `has_ext_int`.
- `runtime/`: the bare-metal C runtime library, with startup, platform linking,
  UART `printf`/`vprintf`, and nanolibc string functions. Each ISA is compiled once
  and shared by its C test programs.
- `coremark/` and `dhrystone/` share the mailbox and linker fragment in `benchmark/`
  and the [benchmark checker](lua/cp_test/benchmark/check.lua).
- `runtime_test.lua` checks the shared execution lifecycle using synthetic programs.

The [bare-metal and FreeRTOS suite](../baremetal-freertos/README.md) shares these
core adapters and `system:run`. To use another board layout, pass a third argument
to `require("cp_test.system")(name, core_module, platform)` with `ram_base`, `ram_size`,
and `serial_base`. Optional fields are `clock_ns` (default 10), `reset_cycles`
(default 5), and `clint_base`. Without a layout, the system uses `cp_test.platform`.

## Add a core

1. Copy [a core adapter](lua/cp_test/cores/simtix/scalar_core.lua) into
   `lua/cp_test/cores/<scope>/<name>.lua` and wrap its native lv model.
   Set `isa`, `num_mem_ports`, `has_ext_int`, `has_sw_int`, `has_timer_int`,
   and `has_reset`.
2. Implement `clock`, `boot(entry)`, and either `mem_target` or
   `imem_target`/`dmem_target`. These port properties accept memory targets.
   Expose supported `ext_int`, `sw_int`, and `timer_int` inputs as `sc.BoolIn` ports;
   the system owns their signals and connects them with `core.ext_int(signal)`,
   for example. Boards using adapters directly must also bind unused supported
   interrupt inputs to a retained signal held low.
   Accept `reset_n` as an active-low reset signal, or ignore it if the model has
   no reset input (`has_reset = false`). The system owns the signal. For cores
   with `has_reset = true`, it holds reset low for `platform.reset_cycles` clock
   periods during boot; other cores boot without advancing simulation time.
   `boot(entry)` prepares the entry point or trampoline without advancing
   simulation or driving reset. It runs before the reset interval, so preparation
   must survive that reset. The run's cycle budget starts after boot completes.
3. Xmake discovers `lua/cp_test/cores/**/*.lua` and registers the compatible cases for each
   adapter. Keep this directory limited to `cp_test.core` adapters; put helpers outside
   it. Each program's `accepts` predicate owns its ISA/capability requirements;
   discovery does not add support for a new ELF architecture automatically.
   Rebuild and run with `--core <scope>.<name>`. The harness resolves this
   ID to `require("cp_test.cores.<scope>.<name>")`. Native types still come
   from `require("<scope>")`. Keep these imports after the Xmake metadata
   branch so the build can discover adapters without loading LV.

## Add a test program

1. Add `<program>/` with sources and a `run.lua` supporting `-h` and `--core`.
   Follow [the ISA runner](riscv-test/run.lua) to find its ELF.
2. Construct `require("cp_test.system")("test", args.core)`, then call
   `system:run(elf_path, check, options)`. The checker receives the system and
   elapsed cycles: return `nil` to continue, a truthy result to pass, or raise
   an error to fail. It can read memory or UART output.
3. Add the ELF build and test registration in `<program>/xmake.lua`, and include
   it from [xmake.lua](xmake.lua). Stage the default ELF runfile after build;
   [CoreMark](coremark/xmake.lua) provides an example. Its `accepts` predicate
   selects adapters compatible with this program's image and runner.

C programs use the `cp.runtime-image` rule to reuse startup, platform layout,
standard headers, and console/string support. See
[the standalone runtime test](runtime/xmake.lua) for a complete example.
The runtime initializes `gp`, `sp`, and BSS, calls `main`, then halts if it returns.
It supplies unsigned 64-bit division for printf on RV32.
It imposes no program completion or benchmark protocol; the program and its Lua
checker own that contract.

The benchmark mailbox occupies `0x8000..0x800b`, above the stack and below
text. Low RAM remains available for reset boot code; the benchmark linker
checks that the mailbox does not overlap the stack or text.

Update `workflows.lua` for CI coverage. Each program owns its result checks;
core adapters are shared across programs.
