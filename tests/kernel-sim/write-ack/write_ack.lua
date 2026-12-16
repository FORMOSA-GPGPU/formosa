-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

local dbg = require("dbg")
local lv = require("lv")
local sc = require("sc")

-- A work-group's stores go to two D-cache banks while L2 answers slowly. The
-- host must see the work-group complete only after L2 has answered both, so
-- every bank must report its write acks to the core. The two work-groups
-- store in opposite orders, so each bank in turn holds the last write.

local ffi = require("ffi")
local util = require("lv.util")

---@type kernel-sim.runtime
local ksim = require("kernel-sim.runtime")

local args = { ... }
local lsu = table.remove(args, 1)
local config = require("ilha.config")
config:override({ sm = { module = "simtix.pipelined_sm", param = { lsu = lsu } } })

local block = config.system.cache_block_size
-- Cacheable, above this kernel's image. The D-cache interleaves its banks by
-- line, so consecutive lines go to different banks.
local lines = { 0x18000, 0x18000 + block }

local function now() return sc.time_stamp() / sc.time(1, sc.time_unit.NS) end

-- L2 response times of each work-group's stores, keyed by group id.
local responses = {}
local watcher -- Held so the probe outlives the constructor call.
local system = require("kernel-sim.system")("write_ack.lua", args, {
  memory = { latency = 100 },
  probe = function(memory_port)
    watcher = dbg.AccessWatcher("l2_writes", {
      watch = { { addr = lines[1], size = 2 * block } },
      on_write = function(_, data)
        local group = data[1] - 1
        responses[group] = responses[group] or {}
        table.insert(responses[group], now())
      end,
    })
    watcher.to = memory_port
    return watcher.from
  end,
})

ffi.cdef([[
typedef struct {
  uint64_t first;
  uint64_t second;
} kargs_t;
]])
local kargs_addr = ksim.scratch_base
ksim.upload_data(system, kargs_addr, ffi.new("kargs_t", lines))

local infos = ksim.run_kernel(
  system,
  util.runfile("bin/write-ack." .. lsu .. ".kernel-sim.elf"),
  kargs_addr,
  2,
  1
)
assert(#infos == 2, "missing work-group completions")
for i, info in ipairs(infos) do
  local group = i - 1
  assert(info.status == 0, string.format("work-group %d failed: status=%d", group, info.status))
  local answered = 0
  for _, time in ipairs(responses[group] or {}) do
    if time <= info.completed_at then answered = answered + 1 end
  end
  assert(
    answered == 2,
    string.format(
      "work-group %d completed at %d ns, when L2 had answered %d of its 2 stores",
      group,
      info.completed_at,
      answered
    )
  )
end

lv.info("Write-ack completion PASS: " .. lsu)
