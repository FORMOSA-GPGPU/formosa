<!--
SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University

SPDX-License-Identifier: Apache-2.0
-->

# Contributing to lv

Use the repository-root development environment and Xmake workflow:

```sh
nix develop
xmake f -m debug --workflow=lv
xmake
xmake test
```

`xmake test` builds the dependencies required by its selected cases. To select
SystemC cases, use `xmake test 'lv/unit/systemc/**'`.

For lv coverage in a separate output directory:

```sh
xmake f -m coverage -o build-lv-coverage --workflow=lv
xmake test
gcovr --root . --filter lv/ --html-details -o build-lv-coverage/coverage.html build-lv-coverage
```

This measures the lv workflow; the complete product regression is documented
in the [contributor guide](../CONTRIBUTING.md#development-workflows).

## Lua packages and bindings

Run simulation scripts with `lv`. Import each scope where you use it, including
in composite modules. Bindings no longer create globals. Native classes and
Lua composites share a public table.

```lua
local sc = require("sc")
local simple = require("simple")

local memory = simple.Memory("memory", { size = 4096 })
print(memory.stats:dump_toml())

local simtix = require("simtix")
local core = simtix.PipelinedCore
local sm = simtix.PipelinedSM
```

Before running a script, the driver loads every `lv.native` target in its
dependency graph. This registers all built-in TLM extensions before SystemC
sizes the extension array of the first payload. It also registers methods
across scopes, so the example can call `memory.stats:dump_toml()` directly.
Public Lua packages and composites load on demand. To use the `stats` table
itself, import it with `local stats = require("stats")`.

Out-of-tree Lua C modules can still load on demand through `LUA_CPATH`.
Use `LV_RUNTIMEPATH` for their Lua sources. If a module registers new TLM
extensions, import it before constructing any modules that might allocate
payloads, including pooled or queued transactions.

### Adding a scope

1. Register classes with `LV_BINDING(foo, Class)` and functions or constants
   with `LV_SCOPE(foo)` (formerly `LV_MODULE`). All registrations for `foo`
   belong to the same `foo.native` shared library.
2. Apply `add_rules("lv.native")` to `foo.native`. Xmake generates
   `luaopen_foo_native` and links the shared LV runtime and SystemC kernel.
   In [lv/xmake.lua](xmake.lua), use the local `native` helper. For a separate
   project, follow [simtix/xmake.lua](../simtix/xmake.lua). The Lua package
   depends on its native targets with `{ inherit = false }`, and `lv` depends
   on the package.
3. In `lua/foo/init.lua`, return `require("foo.native")`. Add any Lua
   constructors to that table before returning it, as in
   [simtix/init.lua](../simtix/lua/simtix/init.lua). A component that needs
   its own native types can import `foo.native` directly to avoid a cycle
   through `foo/init.lua`. Import other scopes by their public names.

Use `add_rules("lv.lua_package", { rootdir = "lua" })` on the package target.
Its root contains one directory per scope. Keep entry points and build
scripts outside this root. Lua-only modules also work directly, for example
`require("cp_test.system")` for the [CP test harness](../tests/cp/lua/cp_test/system.lua).

The build and install layouts match. `bin/lv` looks for Lua sources under
`share/lv/lua` and shared objects under `lib/lv/lua`, relative to the prefix.
For `require("foo")`, `foo/init.lua` imports `foo.native`. Lua reuses the
cached module if the driver already loaded `foo/native.so`. `LV_RUNTIMEPATH`
prepends additional Lua source directories.

When a `std::shared_ptr<T>` crosses native scopes, share sol2's destructor
instantiation through `liblv`. Follow the `sc_clock` example in
[binding.h](include/liblv/binding.h) and [binding.cc](src/liblv/binding.cc).
The pinned sol2 uses that function address to check userdata identity.

### Editor support

`lv --docgen` loads all native targets included in the build and writes the
complete API to stdout. `xmake build lv-docgen` generates
`.cache/lv_meta/<scope>/native.lua` per scope. The root `.luarc.json` uses
this stable directory for any build directory. LuaLS reads the composite
constructors from the Lua sources under `lua/<scope>/`. Its module search
prefers `?/init.lua` so that a test script named `simple.lua` cannot shadow
the public `simple` scope.

VS Code users can install the
[Lua extension](https://marketplace.visualstudio.com/items?itemName=sumneko.lua).

Before committing, run `pre-commit run --all-files` in the development
environment. Use `pre-commit install` to enable the hooks for future commits.
