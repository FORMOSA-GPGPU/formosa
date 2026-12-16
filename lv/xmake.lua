-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

for name, description in pairs({
  ["lv-enable-perfetto"] = "LV Perfetto tracing: auto follows workflow (otherwise n); y/n override.",
  ["lv-enable-docgen"] = "Generate LV Lua API metadata: auto follows workflow (otherwise y); y/n override.",
}) do
  option(name, function()
    set_default("auto")
    set_values("auto", "y", "n")
    set_showmenu(true)
    set_description(description)
  end)
end

target("liblv", function()
  set_kind("shared")
  add_rpathdirs("@loader_path")
  set_basename("lv")
  add_files("src/liblv/**.cc")
  add_defines(
    "SOL_EXCEPTIONS_SAFE_PROPAGATION=1",
    "SOL_EXCEPTIONS_ALWAYS_UNSAFE=1",
    { public = true }
  )
  on_load(function(target)
    import("lv.layout").runtime_defines(target)
    if import("workflow.backends.xmake").enabled("lv-enable-perfetto", false) then
      target:add("defines", "ENABLE_PERFETTO=true", { public = true })
    end
  end)
  add_includedirs("include", { public = true })
  add_packages("perfetto", { public = true })
  add_deps("systemc", "fmt", "quill", "tomlplusplus", "sol2", "libcomm", { public = true })
  if is_mode("debug", "coverage") then
    add_defines(
      "QUILL_COMPILE_ACTIVE_LOG_LEVEL=QUILL_COMPILE_ACTIVE_LOG_LEVEL_TRACE_L3",
      { public = true }
    )
  else
    add_defines(
      "QUILL_COMPILE_ACTIVE_LOG_LEVEL=QUILL_COMPILE_ACTIVE_LOG_LEVEL_INFO",
      { public = true }
    )
  end
end)

target("Vvclint", function()
  add_cxxflags("-fPIC")
  add_rules("verilator.static", "build.no-coverage")
  set_toolchains("verilator")
  add_files("src/lv/bindings/simple/vclint.sv")
  add_values("verilator.flags", "--top-module", "vclint")
  on_load(function(target)
    -- RTL parameters share the maintained offsets with native and guest code.
    local header =
      io.readfile(path.join(target:scriptdir(), "device/include/lv/mmio/simple/clint.h"))
    for _, register in ipairs({ "MTIMECMP", "MTIME" }) do
      local offset = assert(
        header:match("#define LV_CLINT_" .. register .. "_OFFSET (0x%x+)"),
        "Missing numeric LV_CLINT_" .. register .. "_OFFSET"
      )
      target:add("values", "verilator.flags", "-G" .. register .. "_OFFSET=" .. offset)
    end
  end)
  before_prepare(function(target)
    import("core.project.depend")
    -- The native Verilator rule tracks RTL inputs, but not parameter headers.
    local header = path.join(target:scriptdir(), "device/include/lv/mmio/simple/clint.h")
    depend.on_changed(
      function() os.tryrm(path.join(target:autogendir(), "rules/verilator/Vvclint.cmake")) end,
      {
        files = { header },
        values = target:values("verilator.flags"),
        dependfile = target:dependfile(header),
      }
    )
  end)
  add_defines("VL_TIME_STAMP64", { public = true })
  set_policy("build.fence", true)
  on_config(function(target)
    -- The bundled rule defaults generated C++ to C++20; LV uses C++17.
    target:set("languages", "c++17")
  end)
end)

local native_modules = {}
local function native(scope, deps, sources)
  local name = scope .. ".native"
  table.insert(native_modules, name)
  target(name, function()
    add_rules("lv.native")
    add_files("src/lv/bindings/" .. (sources or (scope .. "/**.cc")))
    if deps then add_deps(table.unpack(deps)) end
  end)
end

native("lv", nil, "*.cc")
native("sc", nil, "systemc/**.cc")
native("simple", { "lv.device", "elfio", "Vvclint" })
native("stats")
native("trace")
native("nic")
native("cp")
native("dma", { "lv.device" })
native("ipc")
native("dbg", { "elfio" })
native("workload", { "elfio" })
native("dramsys", { "dramsys" })
target(
  "dramsys.native",
  function() add_defines('DRAMSYS_RESOURCE_DIR="third-party/DRAMSys/configs"') end
)
if is_plat("linux") then native("vfio_user", { "libvfio-user" }) end

target("lv.lua_package", function()
  add_deps(native_modules, { inherit = false })
  set_kind("phony")
  add_rules("lv.lua_package", { rootdir = "lua" })
end)

target("lv", function()
  set_kind("binary")
  set_default(true)
  add_files("src/lv/main.cc")
  add_deps("liblv", "argparse", "lv.lua_package")
  -- The shared SystemC kernel resolves sc_main in the host executable.
  add_cxxflags("-fvisibility=default", { force = true })
  on_load(function(target) import("workflow.backends.xmake").selected() end)
  add_configfiles("lv_preload.lua.in", "lv_docgen.lua.in")
  on_config(function(target)
    import("lv.layout")
    local dir = layout.directories().lua
    local out = path.join(layout.runtime_root(), dir)
    local modules = {}
    for _, dep in ipairs(target:orderdeps()) do
      if dep:rule("lv.native") then table.insert(modules, string.format("%q", dep:name())) end
    end
    table.sort(modules)
    target:set("configdir", out)
    target:set("configvar", "LV_NATIVE_MODULES", table.concat(modules, ", "))
    target:add("installfiles", path.join(out, "lv_preload.lua"), { prefixdir = dir })
    target:add("installfiles", path.join(out, "lv_docgen.lua"), { prefixdir = dir })
  end)
end)

includes("tests/xmake.lua")

target("lv-docgen", function()
  set_kind("phony")
  add_deps("lv")
  on_load(
    function(target)
      target:set("default", import("workflow.backends.xmake").enabled("lv-enable-docgen", true))
    end
  )
  on_build(function(target)
    import("core.project.depend")
    import("lib.detect.find_tool")
    local outputdir = path.join(os.projectdir(), ".cache/lv_meta")
    local driver = target:dep("lv")
    local binary = driver:targetfile()
    local script = path.join(driver:configdir(), "lv_docgen.lua")
    local outputs = {}
    local inputs = {
      binary,
      driver:dep("liblv"):targetfile(),
      path.join(target:scriptdir(), "xmake.lua"),
      script,
      path.join(driver:configdir(), "lv_preload.lua"),
    }
    for _, dep in ipairs(driver:orderdeps()) do
      if dep:rule("lv.native") then
        table.insert(inputs, dep:targetfile())
        local scope = dep:data("lv.native.scope")
        outputs[path.join(outputdir, scope, "native.lua")] = scope
      end
    end
    local missing = false
    for file in pairs(outputs) do
      if not os.isfile(file) then missing = true end
    end
    depend.on_changed(function()
      os.tryrm(path.join(outputdir, "lv_api.lua"))
      local docs = {}
      for file, scope in pairs(outputs) do
        docs[file] = os.iorunv(binary, { "--log-level=error", script, "--scope", scope })
      end
      for file, contents in pairs(docs) do
        os.mkdir(path.directory(file))
        if not os.isfile(file) or io.readfile(file) ~= contents then
          io.writefile(file, contents)
        end
      end
      for _, file in ipairs(os.files(path.join(outputdir, "*/native.lua"))) do
        if not outputs[file] then os.rm(file) end
      end
      local lua_ls = find_tool("lua-language-server")
      if lua_ls then os.vrunv(lua_ls.program, { "--check", outputdir }) end
    end, {
      files = inputs,
      -- The editor cache is shared by every build directory in this worktree.
      dependfile = path.join(outputdir, ".docgen.d"),
      values = { path.absolute(binary) },
      changed = target:is_rebuilt() or missing,
    })
  end)
end)
