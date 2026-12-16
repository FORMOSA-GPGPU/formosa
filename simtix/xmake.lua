-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local function use_lto(target)
  return target:is_plat("linux")
    and target:has_tool("cxx", "gcc", "gxx")
    and not is_mode("coverage")
end

target("simtix", function()
  set_kind("object")
  add_cxxflags("-fPIC")
  -- Keep interprocedural optimization in the loadable model. Fat objects
  -- let the C++ unit tests reuse machine code without repeating the LTO link.
  on_config(function(target)
    if use_lto(target) then
      target:add(
        "cxxflags",
        "-fno-semantic-interposition",
        "-fno-plt",
        "-flto=8",
        "-ffat-lto-objects",
        { force = true }
      )
    end
  end)
  -- Keep simulation fast; Debug/Coverage still retain symbols and assertions.
  set_optimize("fastest")
  add_files("src/**.cc")
  add_includedirs("src", { public = true })
  add_deps("libilha", "liblv", "softfloat", { public = true })
end)

target("simtix.native", function()
  add_rules("lv.native")
  add_deps("simtix")
  on_config(function(target)
    if use_lto(target) then target:add("shflags", "-flto=8", { force = true }) end
  end)
end)

target("simtix.lua_package", function()
  set_kind("phony")
  add_deps("simtix.native", { inherit = false })
  add_rules("lv.lua_package", { rootdir = "lua" })
end)

target("lv", function() add_deps("simtix.lua_package") end)

includes("tests/xmake.lua")
