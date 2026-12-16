# Lunaverse Modules

Reference for authoring, binding, and validating Lunaverse modules.

## Decision tree

Select the first viable route:

1. **Lua composition** — assemble existing Lunaverse modules in Lua
2. **thin binding** — expose existing SystemC/C++ via `LV_BINDING` and `LV_SCHEMA`
3. **Verilated RTL** — SystemVerilog RTL wrapped in an `sc_module`; see [verilated-rtl.md](verilated-rtl.md)
4. **native SystemC** — implement a new in-tree model

## Placement

- **Generic component**: `lv/src/lv/bindings/<scope>/`
- **GPGPU arch**: `simtix/src/<area>/`
- **Lua composite**: `$project/lua/<scope>/` → `require("<scope>")` via the `lv.lua_package` rule
- **Formosa system wiring**: `ilha/lua/ilha/`

## Canonical examples

Inspect these files for conventions and patterns:

| Pattern | Reference Path |
| :--- | :--- |
| Lua composition | `simtix/lua/simtix/banked_memory.lua` |
| Lua hierarchy | `simtix/lua/simtix/pipelined_sm.lua` |
| native SystemC | `lv/src/lv/bindings/simple/constant_table.cc` |
| thin binding | `lv/src/lv/bindings/dramsys/dramsys.cc` + `lv/tests/unit/dramsys/dramsys.lua` |
| RTL source | `lv/src/lv/bindings/simple/vclint.sv` |
| Verilated wrapper | `lv/src/lv/bindings/simple/vclint.cc` + `lv/tests/unit/simple/vclint.lua` |
| Verilated time | `lv/src/liblv/vl_time.cc` |
| Lua test registration | `lv/tests/xmake.lua` |
| Native binding target | `simtix/xmake.lua` (`simtix.native`) |
| Generated API | `.cache/lv_meta/<scope>/native.lua` |

## Gotchas

- Keep a Lua-only binding's class and implementation in one `.cc`; add a header
  when another C++ translation unit consumes the type.
- New `.cc` must belong to the owning Xmake target, including through its existing source glob.
- Use `lv.native` for `<scope>.native`. Make the Lua package depend on it with `{ inherit = false }` and add the package as a dependency of `lv`.
- Lua classes that own a SystemC hierarchy use `require("lv.sc_module").wrap`
- Constructors are name-first

## Definition of Done

A Lunaverse module is complete when:

- [ ] builds
- [ ] constructible from Lua
- [ ] required configuration is exposed
- [ ] required ports/signals are exposed
- [ ] appears in generated Lua API
