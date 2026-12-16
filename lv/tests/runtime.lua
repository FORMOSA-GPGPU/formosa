-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

-- Only native bindings are ready at startup. Public scopes stay local.
for _, scope in ipairs({ "lv", "sc", "stats", "simple", "dramsys" }) do
  assert(type(package.loaded[scope .. ".native"]) == "table", scope)
  assert(package.loaded[scope] == nil and rawget(_G, scope) == nil, scope)
end

assert(package.loaded["lv.sc_module"] == nil)

local simple = require("simple")
local memory = simple.Memory("memory", { size = 4096 })
assert(memory.stats:dump_toml():find("memory"))
assert(package.loaded.stats == nil)

local dramsys = require("dramsys")
assert(dramsys == require("dramsys"))
assert(dramsys == package.loaded["dramsys.native"])
assert(rawget(_G, "dramsys") == nil)

local util = require("lv.util")
assert(type(require("lv.sc_module")) == "table")
assert(rawget(_G, "sc") == nil)

local configs = util.runfile("third-party/DRAMSys/configs")
assert(dramsys.RESOURCE_DIR == configs)
local config = assert(io.open(configs .. "/ddr4-example.json", "r"))
assert(config:read("*a"):find("memspec", 1, true))
config:close()
print("LV resources OK")
