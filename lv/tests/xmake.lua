-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

-- SystemC resolves sc_main from each test binary, also in release builds.
add_cxxflags("-fvisibility=default", { force = true })

target("dbg.native", function()
  add_files(
    "unit/dbg/pass_through_tester.cc",
    "unit/dbg/offset_clock.cc",
    "unit/dbg/test_memory.cc",
    "unit/dbg/transport_probe.cc"
  )
  add_includedirs("$(projectdir)")
end)

-- Each FastISS case runs unit/cp/fast_iss.lua in its own process. Timing
-- cases sweep Q and each cost; interrupt cases put the timer edge just
-- before, at and after the first quantum boundary.
local fast_iss_cases = {}
for _, q in ipairs({ 1, 4, 16, 64 }) do
  fast_iss_cases["timing-q" .. q] = { "--q", tostring(q) }
  for _, boundary in ipairs({ -1, 0, 1 }) do
    fast_iss_cases["interrupt-q" .. q .. "-boundary" .. boundary] =
      { "--irq", "--q", tostring(q), "--boundary", tostring(boundary) }
  end
end
for _, slope in ipairs({ "cost", "fetch", "read", "write" }) do
  fast_iss_cases["timing-" .. slope] = { "--" .. slope, "15000" }
end
fast_iss_cases["interrupt-fractional"] =
  { "--irq", "--cost", "3333", "--fetch", "2222", "--read", "4444", "--write", "5555" }
fast_iss_cases["private-policy"] = { "--excluded" }
fast_iss_cases["read-only-dmi"] = { "--read-only" }
fast_iss_cases["no-dmi"] = { "--no-dmi" }
fast_iss_cases["compressed"] = { "--compressed" }
fast_iss_cases["ebreak"] = { "--ebreak" }

target("lv", function()
  add_tests("docgen", {
    runargs = { "--docgen" },
    pass_outputs = ".*%-%-%-@meta.*",
    run_timeout = 30000,
  })
  local multi_case = { ["systemc/ports"] = true, ["cp/fast_iss"] = true }
  for _, script in ipairs(os.files("unit/**.lua")) do
    local case = path.relative(script, "unit"):gsub("%.lua$", "")
    if path.filename(script) ~= "xmake.lua" and not multi_case[case] then
      add_tests("unit/" .. case, {
        runargs = { path.absolute(script) },
        run_timeout = 30000,
      })
    end
  end
  for _, scenario in ipairs({
    "missing-input",
    "missing-output",
    "duplicate-input",
    "duplicate-output",
    "multiple-writers",
    "late",
  }) do
    add_tests("unit/systemc/ports/" .. scenario, {
      runargs = { path.join(os.scriptdir(), "unit/systemc/ports.lua"), scenario },
      run_timeout = 30000,
    })
  end
  local fast_iss = path.join(os.scriptdir(), "unit/cp/fast_iss.lua")
  add_tests("unit/nic/address_router/missing", {
    runargs = { path.join(os.scriptdir(), "unit/nic/address_router.lua"), "missing" },
    run_timeout = 30000,
  })
  for name, args in pairs(fast_iss_cases) do
    add_tests("unit/cp/fast_iss/" .. name, {
      runargs = table.join({ fast_iss }, args),
      run_timeout = 30000,
    })
  end
  add_tests("unit/runtime", {
    runargs = { path.join(os.scriptdir(), "runtime.lua") },
    pass_outputs = ".*LV resources OK.*",
  })
end)

includes("unit/axi/xmake.lua")

target("lv-log-test", function()
  set_kind("binary")
  add_files("unit/log/log_test.cc")
  add_deps("liblv")
  add_tests("log", { pass_outputs = ".*ALL_OK.*", run_timeout = 30000 })
  add_tests("coarse", { runargs = { "coarse" }, pass_outputs = ".*ALL_OK.*", run_timeout = 30000 })
end)

target("lv-statistics-test", function()
  set_kind("binary")
  add_files("unit/statistics.cc")
  add_deps("lv.lua_package", { inherit = false })
  add_deps("liblv")
  add_tests("test", { run_timeout = 30000 })
end)

target("lv-schema-test", function()
  set_kind("binary")
  add_files("unit/schema_test.cc")
  add_deps("liblv")
  add_tests("test", { run_timeout = 30000 })
end)

target("lv-trace-test", function()
  set_kind("binary")
  add_files("unit/trace_test.cc")
  add_deps("lv.lua_package", { inherit = false })
  add_deps("liblv")
  add_tests("test", { run_timeout = 30000 })
  add_tests("coarse", { runargs = { "coarse" }, run_timeout = 30000 })
end)

target("lv-stats-sampler-test", function()
  set_kind("binary")
  add_files("unit/stats_sampler.cc", "unit/stats_json_lines_sink.cc")
  add_deps("lv.lua_package", { inherit = false })
  add_deps("liblv")
  for _, scenario in ipairs({ "boundaries", "stop", "finite", "allocations", "jsonl_allocations" }) do
    add_tests(scenario, { runargs = { scenario }, run_timeout = 30000 })
  end
  for _, kind in ipairs({ "get", "sub_group", "select" }) do
    add_tests("kept_" .. kind, {
      runargs = { "kept_" .. kind },
      pass_outputs = ".*Sink 0 of the statistics sampler of root every 1000 cycles, "
        .. "selecting ticker%.edges, kept the interval past emit%(%).*Pass!.*",
      run_timeout = 30000,
    })
  end
end)

-- dbg::TrafficMonitor checks that its Lua tests cannot make: allocations once
-- requests in flight peak, a coarse time resolution, the sampling interval of
-- a delayed response, and a transaction crossing two of its links.
target("lv-traffic-monitor-test", function()
  set_kind("binary")
  add_files("unit/traffic_monitor_test.cc")
  add_includedirs("$(projectdir)")
  add_deps("lv.lua_package", { inherit = false })
  add_deps("liblv")
  for _, scenario in ipairs({ "allocations", "coarse", "boundary" }) do
    add_tests(scenario, { runargs = { scenario }, run_timeout = 30000 })
  end
  add_tests("series", {
    runargs = { "series" },
    pass_outputs = ".*request 0x40 arrived while its payload is still in flight across this "
      .. "monitor; a transaction may cross only one of a monitor's links.*Pass!.*",
    run_timeout = 30000,
  })
end)

target("lv-address-router-test", function()
  set_kind("binary")
  add_files(
    "unit/nic/address_router_test.cc",
    "$(projectdir)/lv/src/lv/bindings/nic/address_router.cc"
  )
  add_includedirs("$(projectdir)")
  add_deps("liblv")
  for _, case in ipairs({ "protocol", "empty", "zero", "overflow", "overlap", "masters" }) do
    add_tests(case, { runargs = case ~= "protocol" and { case } or {}, run_timeout = 30000 })
  end
end)
