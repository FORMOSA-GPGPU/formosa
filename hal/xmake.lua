-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local with_simtsim = is_plat("linux") and is_arch("x86_64")
local simtsim_prefix = os.getenv("FORMOSA_SIMTSIM_PREFIX") or os.getenv("FORMOSA_DEFAULT_SIMTSIM")
if with_simtsim then
  add_requires("cmake::Simtsim", {
    alias = "simtsim",
    system = true,
    configs = {
      search_mode = "config",
      presets = {
        Simtsim_DIR = simtsim_prefix
            and ('"' .. path.join(simtsim_prefix, "lib/cmake/simtsim") .. '"')
          or nil,
        -- Xmake imports the probe's linker flags; its temporary depfile path is invalid here.
        CMAKE_LINK_DEPENDS_USE_LINKER = "OFF",
      },
      link_libraries = { "simtsim::real" },
      envs = { CMAKE_GENERATOR = "Unix Makefiles" },
    },
  })
end

-- Shared host/firmware protocol headers; no host library or firmware dependency.
target("hal.protocol", function()
  set_kind("headeronly")
  add_includedirs("include", "src/hal", { public = true })
  add_deps("lv.device", { public = true })
end)

target("falloc", function()
  set_kind("static")
  add_files("src/common/falloc/falloc.c")
  add_includedirs("src/common/falloc", { public = true })
  add_includedirs("include")
end)

-- Every REAL backend; FORMOSA_REAL picks one per process (src/real/real.cc).
target("formosa-real", function()
  set_kind("static")
  add_files("src/real/real.cc", "src/real/config.cc", "src/real/lv/lv-driver.cc")
  -- The device on a PCI bus (e.g. a QEMU guest), driven from user space
  -- through Linux VFIO.
  if is_plat("linux") then add_files("src/real/pci/pci-driver.cc") end
  if with_simtsim then
    add_files("src/real/simtsim/*.cc")
    add_deps("hal.protocol")
    add_packages("simtsim", { public = true })
    after_load(function(target)
      local library = table.wrap(target:pkg("simtsim"):get("libfiles"))[1]
      target:add("rpathdirs", path.directory(library), { public = true })
    end)
    add_defines("FORMOSA_HAVE_SIMTSIM")
  end
  add_includedirs("src")
  add_deps("libcomm", "falloc", "ilha-platform-data")
  add_cxxflags("-Wall", "-Wextra", "-Wno-unused-parameter", "-g")
end)

target("gpufw-embedded", function()
  set_kind("object")
  add_deps("gpufw.elf", { inherit = false })
  set_policy("build.fence", true)
  on_load(function(target)
    local directory = target:autogendir()
    local source = path.join(directory, "src/gpufw.elf.c")
    if not os.isfile(source) then
      os.mkdir(path.directory(source))
      io.writefile(source, "/* generated firmware bytes */\n")
    end
    target:add("files", source)
    target:add("includedirs", directory, { public = true })
  end)
  before_build(function(target)
    import("core.project.depend")
    local elf = target:dep("gpufw.elf"):targetfile()
    local directory = target:autogendir()
    local binary = path.join(directory, "gpufw.bin")
    local source = path.join(directory, "src/gpufw.elf.c")
    local header = path.join(directory, "gpufw.elf.h")
    local dependfile = path.join(directory, "gpufw.elf.c.d")
    os.mkdir(directory)
    depend.on_changed(function()
      os.mkdir(directory)
      os.vrunv("riscv64-none-elf-objcopy", { "-O", "binary", elf, binary })
      os.vrunv("xxd", { "-i", "-n", "gpufw_elf", binary }, { stdout = source })
      io.writefile(
        header,
        "#pragma once\nextern unsigned char gpufw_elf[];\nextern unsigned int gpufw_elf_len;\n"
      )
    end, {
      files = { elf },
      dependfile = dependfile,
      lastmtime = os.mtime(source),
    })
  end)
end)

-- Mesa links the SDK archives by name, so it needs a shared HAL to pull in SIMTSim.
local hal_kinds = with_simtsim and { "static", "shared" } or { "static" }
for _, kind in ipairs(hal_kinds) do
  target(kind == "static" and "formosa-hal" or "formosa-hal-shared", function()
    set_kind(kind)
    set_basename("formosa-hal")
    -- Xmake links by basename. Search the requested variant's directory before
    -- lib/, which may still contain libformosa-hal.so from an older build.
    if #hal_kinds > 1 then set_targetdir("$(builddir)", { libdir = "lib/" .. kind }) end
    add_files("src/hal/hal.cc")
    add_includedirs("include", { public = true })
    add_includedirs("src")
    add_headerfiles("include/(formosa-hal/**.h)")
    add_deps("formosa-real", "falloc", "ilha-platform-data")
    add_deps("gpufw-embedded", { inherit = false })
    after_load(
      function(target) target:add("includedirs", target:dep("gpufw-embedded"):autogendir()) end
    )
    add_cxxflags("-Wall", "-Wextra", "-Wno-unused-parameter", "-g")
    if kind == "shared" then add_shflags("-Wl,--exclude-libs,ALL") end
  end)
end

includes("tests/xmake.lua")

target("formosa-sdk", function()
  set_kind("phony")
  add_rules("workflow.install")
  add_deps("formosa-hal", "formosa-real", "falloc", "libcomm")
  if with_simtsim then add_deps("formosa-hal-shared") end
  on_install(function(target)
    import("target.action.install", { alias = "install_target" })
    for _, name in ipairs(table.wrap(target:get("deps"))) do
      install_target(target:dep(name), {
        installdir = target:installdir(),
        bindir = "bin",
        libdir = "lib",
        includedir = "include",
        packages = false,
      })
    end
    local directory = path.join(target:installdir(), "lib/cmake/Formosa")
    os.mkdir(directory)
    for _, name in ipairs({ "FormosaConfig.cmake", "FormosaConfigVersion.cmake" }) do
      os.cp(path.join(target:scriptdir(), "cmake", name), directory)
    end
    local metadata =
      io.readfile(path.join(target:scriptdir(), "cmake/FormosaTargets.install.cmake.in"))
    local library, link = "", ""
    if with_simtsim then
      local pkg = target:dep("formosa-real"):pkg("simtsim")
      library = table.wrap(pkg:get("libfiles"))[1]
      link = ";$<LINK_ONLY:simtsim::real>"
    end
    metadata = metadata:replace("@FORMOSA_SIMTSIM_LIBRARY@", library, { plain = true })
    metadata = metadata:replace("@FORMOSA_SIMTSIM_LINK@", link, { plain = true })
    local coverage = is_mode("coverage") and '  INTERFACE_LINK_OPTIONS "--coverage"\n' or ""
    for _, name in ipairs({ "FALLOC", "REAL", "HAL" }) do
      metadata =
        metadata:replace("@FORMOSA_" .. name .. "_COVERAGE@\n", name == "HAL" and coverage or "", {
          plain = true,
        })
    end
    -- C consumers and consumers using a different C++ standard library need
    -- the producer's runtime, including non-system library search paths.
    local runtime = ""
    local hal = target:dep("formosa-hal")
    local compiler = hal:compiler("cxx")
    if hal:has_tool("cxx", "gcc", "gxx") then
      local library = hal:is_plat("macosx") and "libstdc++.dylib" or "libstdc++.so"
      runtime = os.iorunv(compiler:program(), { "-print-file-name=" .. library }, {
        envs = compiler:runenvs(),
      }):trim()
      if not os.isfile(runtime) then runtime = "stdc++" end
    elseif hal:has_tool("cxx", "clang", "clangxx") then
      -- Clang's -print-file-name does not search its linker -L directories.
      -- A dry run exposes the actual stdlib selection without building a probe.
      local _, commands = os.iorunv(
        compiler:program(),
        table.join(compiler:compflags(), { "-###", "-x", "c++", os.nuldev(), "-o", os.nuldev() }),
        { envs = compiler:runenvs() }
      )
      local arguments = os.argv(commands)
      for _, argument in ipairs(arguments) do
        if argument == "-lc++" or argument == "-lstdc++" then runtime = argument:sub(3) end
      end
      local name = runtime
      for index, argument in ipairs(arguments) do
        local directory = argument == "-L" and arguments[index + 1] or argument:match("^%-L(.+)$")
        if directory and name ~= "" then
          local suffixes = hal:is_plat("macosx") and { ".tbd", ".dylib", ".a" } or { ".so", ".a" }
          for _, suffix in ipairs(suffixes) do
            local library = path.join(directory, "lib" .. name .. suffix)
            if os.isfile(library) then
              runtime = library
              break
            end
          end
          if path.is_absolute(runtime) then break end
        end
      end
    end
    metadata = metadata:replace("@FORMOSA_CXX_RUNTIME@", runtime, { plain = true })
    io.writefile(path.join(directory, "FormosaTargets.cmake"), metadata)
    print("Installed %s -> %s", target:name(), path.absolute(target:installdir()))
  end)
end)
