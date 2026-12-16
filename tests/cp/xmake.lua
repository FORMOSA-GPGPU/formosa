-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

-- Register the platform module as a configuration input, not just a hook import.
includes("lua/cp_test/platform.lua")

target("cp_test.lua_package", function()
  set_kind("phony")
  add_rules("lv.lua_package", { rootdir = "lua" })
end)

target("lv", function() add_deps("cp_test.lua_package") end)

includes(
  "runtime/xmake.lua",
  "riscv-test/xmake.lua",
  "interrupt/xmake.lua",
  "prog0/xmake.lua",
  "benchmark/xmake.lua",
  "coremark/xmake.lua",
  "dhrystone/xmake.lua"
)
