-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

-- Export sc_main to SystemC and use the native code from the fat objects.
local function test_binary()
  set_kind("binary")
  add_cxxflags("-fvisibility=default", { force = true })
  if is_plat("linux") then add_ldflags("-fno-lto") end
end

target("simtix-decode-test", function()
  test_binary()
  add_files("decode/decode_test.cc")
  add_deps("simtix", "catch2")
  add_tests("test", { run_timeout = 30000 })
end)

target("simtix-fetch-entry-test", function()
  test_binary()
  add_files("fetch_entry_test.cc")
  add_deps("simtix", "catch2")
  for _, core in ipairs({ "pipelined", "scalar" }) do
    add_tests(core, { runargs = { "[" .. core .. "]" } })
  end
end)

target("simtix-pipelined-abort-test", function()
  test_binary()
  add_files("pipelined_core/abort_test.cc")
  add_deps("simtix")
  add_tests("normal", { run_timeout = 10000 })
  add_tests("ghost", { runargs = { "ghost" }, run_timeout = 10000 })
  add_tests("coalescing", { runargs = { "coalescing" }, run_timeout = 10000 })
end)

target("lv", function()
  local function case(name, script, args)
    add_tests("simtix/" .. name, {
      runargs = table.join({ path.join(os.scriptdir(), script) }, args or {}),
      rundir = path.join(os.scriptdir(), path.directory(script)),
      run_timeout = 30000,
    })
  end
  local function core(name, script, args)
    case("pipelined_core/" .. name, "pipelined_core/" .. script .. ".lua", args)
  end
  core("stack_remap_table", "stack_remap_table")
  core("ghost_scheduler_ooo", "ghost_scheduler")
  core("coalescing_lsu_outstanding", "lsu_outstanding")
  core("frontend_restart", "frontend_restart")
  for _, unit in ipairs({ "alu", "mdu", "fpu" }) do
    core("fu_width/" .. unit, "fu_width", { unit })
  end
  core(
    "frontend/full_ring",
    "frontend",
    { "--fetch-width", "1", "--num-fetch-filter-entries", "2", "--total-issued", "100" }
  )
  for _, nw in ipairs({ 8, 16, 32 }) do
    for _, ns in ipairs({ 1, 2, 4 }) do
      local args = { "--num-warps", tostring(nw), "--num-subcores", tostring(ns) }
      core(string.format("scoreboard/w%d_s%d", nw, ns), "scoreboard", args)
      for _, width in ipairs({ 1, 2, 4 }) do
        for _, iwis in ipairs({ false, true }) do
          core(
            string.format("frontend/w%d_s%d_f%d", nw, ns, width) .. (iwis and "_iwis" or ""),
            "frontend",
            table.join(args, {
              "--fetch-width",
              tostring(width),
              "--decode-width",
              tostring(width),
              "--total-issued",
              "100",
            }, iwis and { "--enable-iwis" } or {})
          )
        end
      end
      for _, lanes in ipairs({ 4, 32 }) do
        core(
          string.format("simple_arbitrator/w%d_s%d_l%d", nw, ns, lanes),
          "arbitrator",
          table.join(
            args,
            { "--num-lanes", tostring(lanes), "--total-issued", "100", "--arbitrator", "simple" }
          )
        )
      end
    end
  end
  for _, nw in ipairs({ 4, 8, 16, 32 }) do
    for _, ns in ipairs({ 1, 2, 4, 8 }) do
      for _, nl in ipairs({ 4, 32 }) do
        for _, arch in ipairs({ "Baseline", "DuplicateSRF" }) do
          for _, banks in ipairs({ 1, 2, 4 }) do
            for _, rcu in ipairs({ 2, 4, 8 }) do
              for _, wcu in ipairs({ 1, 2 }) do
                if nw % ns == 0 and banks * ns <= nw and rcu <= banks and wcu <= banks then
                  for _, sp in ipairs({ 0, 1, 2 }) do
                    for _, rp in ipairs(sp == 0 and { 1, 2, 3 } or { 0 }) do
                      for _, wp in ipairs(sp == 0 and { 1, 2 } or { 0 }) do
                        local name = string.format(
                          "pipelined_arbitrator/w%d_s%d_l%d_rcu%d_wcu%d_b%d_sp%d_rp%d_wp%d_%s",
                          nw,
                          ns,
                          nl,
                          rcu,
                          wcu,
                          banks,
                          sp,
                          rp,
                          wp,
                          arch
                        )
                        core(name, "arbitrator", {
                          "--num-warps",
                          tostring(nw),
                          "--num-subcores",
                          tostring(ns),
                          "--num-lanes",
                          tostring(nl),
                          "--num-read-collect-units",
                          tostring(rcu),
                          "--num-write-collect-units",
                          tostring(wcu),
                          "--num-regfile-banks",
                          tostring(banks),
                          "--num-shared-ports",
                          tostring(sp),
                          "--num-read-ports",
                          tostring(rp),
                          "--num-write-ports",
                          tostring(wp),
                          "--total-issued",
                          "100",
                          "--arbitrator",
                          "pipelined",
                          "--arbitrator-config",
                          arch,
                        })
                      end
                    end
                  end
                end
              end
            end
          end
        end
      end
    end
  end
  -- With one read port, younger units often finish collecting first.
  core("pipelined_arbitrator/in_order_wait", "arbitrator", {
    "--num-warps",
    "16",
    "--num-subcores",
    "1",
    "--num-read-collect-units",
    "2",
    "--num-regfile-banks",
    "2",
    "--num-read-ports",
    "1",
    "--total-issued",
    "1000",
    "--arbitrator",
    "pipelined",
    "--seed",
    "1",
    "--unbounded-output",
  })
  for _, lsu in ipairs({ "simple", "coalescing_outstanding" }) do
    for _, lanes in ipairs({ 4, 8, 32, 64 }) do
      core(
        string.format("lsu/%s/l%d", lsu, lanes),
        "lsu",
        { "--lsu", lsu, "--num-lanes", tostring(lanes), "--total-iter", "1000" }
      )
    end
  end
  for _, sm in ipairs({ "atomic", "pipelined" }) do
    case("sm/map/" .. sm, "sm/sm_map.lua", { "simtix." .. sm .. "_sm" })
  end
  for _, variant in ipairs({ "default", "core", "four", "writeback" }) do
    case("sm/config/pipelined/" .. variant, "sm/sm_config.lua", { variant })
  end
  local function delay_queue(latency, ticks, batches, fill)
    local name = string.format("l%d_ti%d", latency, ticks)
    local args = { "--latency", tostring(latency), "--ticks-per-output", tostring(ticks) }
    if batches > 1 then
      name = name .. "_b" .. batches
      args = table.join(args, { "--batches", tostring(batches) })
    end
    if fill then
      name = "fill_" .. name
      table.insert(args, "--fill")
    end
    case("utils/delay_queue/" .. name, "utils/delay_queue.lua", args)
  end
  for lat = 1, 16 do
    for ticks = 1, lat do
      if lat % ticks == 0 then delay_queue(lat, ticks, 1) end
    end
    for _, batches in ipairs({ 2, 3, 7 }) do
      delay_queue(lat, 1, batches)
    end
  end
  for _, lat in ipairs({ 1, 4, 15 }) do
    for _, batches in ipairs({ 1, 2, 3, 7 }) do
      delay_queue(lat, 1, batches, true)
    end
  end
  delay_queue(6, 2, 3)
  delay_queue(6, 2, 3, true)
  for _, name in ipairs({ "read", "non_cacheable", "flush", "invalidate" }) do
    case("cache/" .. name, "cache/cache_" .. name .. ".lua")
  end
  case("cache/banked", "cache/banked_cache.lua")
  case("cache/banked_mmio", "cache/banked_cache_mmio.lua")
  case("mem/banked", "mem/banked_memory.lua")
  for _, name in ipairs({ "write", "random" }) do
    for _, repl in ipairs(name == "write" and { "fifo", "lru" } or { "fifo", "lru", "random" }) do
      for _, hit in ipairs({ "WriteBack", "WriteThrough" }) do
        for _, miss in ipairs({ "WriteAllocate", "WriteNoAllocate" }) do
          case(
            "cache/" .. name .. "/" .. table.concat({ repl, hit, miss }, "_"),
            "cache/cache_" .. name .. ".lua",
            { "--replacement_policy", repl, "--write_hit_policy", hit, "--write_miss_policy", miss }
          )
        end
      end
    end
  end
end)

for _, name in ipairs({
  "tag_array",
  "data_array",
  "mem_payload",
  "param",
  "mshr_file",
  "mshr_file_module",
  "write_buffer_module",
  "cache_module_basic",
  "cache_module_memory_response",
  "cache_module_hazard",
  "cache_module_atomic",
  "cache_module_command",
  "cache_module_watchdog",
}) do
  target("simtix-cache-" .. name, function()
    test_binary()
    add_files("cache/" .. name .. "_test.cc")
    add_deps("simtix")
    if not name:find("module", 1, true) then add_deps("catch2") end
    add_tests("test", { run_timeout = 30000 })
  end)
end
