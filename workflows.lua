-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

---@alias ConfigValue string|boolean|string[]

---@class Component
---@field paths string[] File globs owned by this component.
---@field depends string[]? Components whose changes can affect this component.

---@alias BuildOptions table<string, ConfigValue>
---@alias BuildProfile BuildOptions Complete, non-additive Xmake options for a build profile.

---@class TestSuite
---@field depends string[] Components whose changes require this suite.
---@field build_options BuildOptions? Arrays use set union, booleans use OR, and scalar values must match.
---@field selectors string[] Native target/case globs; suite membership is defined here, not in test groups.

---@class Workflow
---@field description string Human-readable integration workflow.
---@field test_suites string[] Test suites requested by this workflow.
---@field install boolean? Build and install this workflow before tests are run explicitly.

---@class WorkflowConfig
---@field components table<string, Component>
---@field build_profiles table<string, BuildProfile>
---@field test_suites table<string, TestSuite>
---@field workflows table<string, Workflow>

---@alias SimtixSmModel "pipelined_sm"|"atomic_sm"
---@alias SimtixTestSystem "opencl"|"kernel-sim"

---@param name string
---@return Component
local function make_lv_binding_component(name)
  return {
    paths = { "lv/src/lv/bindings/" .. name .. "/**" },
    depends = { "lv.liblv", "lv.bindings.build", "lv.device" },
  }
end

---@type table<SimtixTestSystem, { depends: string[] }>
local simtix_test_systems = {
  opencl = {
    depends = { "formosa-pocl", "tests.opencl" },
  },
  ["kernel-sim"] = {
    depends = { "tests.kernel-sim" },
  },
}

---@param test_system SimtixTestSystem
---@param sm_model SimtixSmModel
---@return TestSuite
local function make_simtix_sm_test_suite(test_system, sm_model)
  local system = assert(simtix_test_systems[test_system])
  local depends = { "simtix." .. sm_model }
  for _, component in ipairs(system.depends) do
    depends[#depends + 1] = component
  end

  return {
    depends = depends,
    selectors = test_system == "kernel-sim" and { "kernel-sim-*/simtix." .. sm_model }
      or { "opencl-*/**simtix." .. sm_model },
  }
end

---@param sm_model SimtixSmModel
---@param extra_test_suites string[]?
---@return Workflow
local function make_simtix_sm_workflow(sm_model, extra_test_suites)
  local test_suites = {
    "simtix.decode.unit",
    "opencl.simtix." .. sm_model,
    "opencl.validation",
    "kernel-sim.simtix." .. sm_model,
  }
  for _, suite in ipairs(extra_test_suites or {}) do
    test_suites[#test_suites + 1] = suite
  end

  local display_name = (sm_model:gsub("_sm$", " SM"))
  local test_scope = "integration"
  for _, suite in ipairs(test_suites) do
    if suite:match("%.unit$") then
      test_scope = "unit and integration"
      break
    end
  end
  return {
    description = "Validate the simtix " .. display_name .. " with " .. test_scope .. " tests.",
    test_suites = test_suites,
  }
end

---@type WorkflowConfig
local config = {
  components = {
    ["ilha.platform"] = {
      paths = {
        "ilha/xmake.lua",
        "ilha/daemon.lua",
        "ilha/qemu.lua",
        "tools/qemu-guest.nix",
        "ilha/configs/**",
        "ilha/include/**",
        "ilha/lua/**",
        "ilha/platform-data/**",
        "ilha/scripts/**",
        "ilha/src/**",
        "ilha/tests/**",
      },
      -- ilha.command_packet_abi carries hal/src/hal/command_packet.h, preprocessed
      -- for the LuaJIT FFI at build time.
      depends = {
        "lv.liblv",
        "lv.lua",
        "lv.bindings.build",
        "lv.bindings.nic",
        "lv.bindings.stats",
        "hal",
      },
    },
    ["repo.build"] = {
      paths = {
        "xmake.lua",
        "formosa-sdk-xmake.lua",
        "tests/xmake.lua",
        "third-party/xmake.lua",
      },
    },
    ["repo.environment"] = {
      paths = {
        "flake.nix",
        "flake.lock",
        "lv/shell.nix",
      },
    },
    ["lv.build"] = {
      paths = {
        "xmake.lua",
        "lv/xmake.lua",
        "third-party/xmake.lua",
        "xmake/rules/lv/**",
        "xmake/modules/lv/**",
        "xmake/modules/testing.lua",
        "xmake/rules/workflow/**",
        "xmake/rules/riscv/**",
        "tests/xmake.lua",
      },
      depends = { "repo.build", "repo.environment" },
    },
    ["lv.device"] = {
      paths = { "lv/device/**" },
    },
    ["lv.liblv"] = {
      paths = {
        "lv/include/liblv/**",
        "lv/src/liblv/**",
      },
      depends = { "lv.build", "libcomm", "third-party.perfetto" },
    },
    ["lv.bindings.build"] = {
      paths = {
        "lv/xmake.lua",
        "lv/lv_docgen.lua.in",
        "lv/lv_preload.lua.in",
        "lv/src/lv/bindings/docgen.cc",
        "lv/src/lv/bindings/exit_hook.cc",
        "lv/src/lv/bindings/trace/**",
      },
      depends = { "lv.build" },
    },
    ["lv.executable"] = {
      paths = {
        "lv/src/lv/main.cc",
      },
      depends = { "lv.liblv", "lv.bindings.build" },
    },
    ["lv.lua"] = {
      paths = {
        "lv/lua/**",
      },
      depends = { "lv.liblv" },
    },
    ["lv.bindings.log"] = {
      paths = { "lv/src/lv/bindings/log.cc" },
      depends = { "lv.liblv", "lv.bindings.build" },
    },
    ["lv.bindings.cp"] = make_lv_binding_component("cp"),
    ["lv.bindings.dbg"] = make_lv_binding_component("dbg"),
    ["lv.bindings.dma"] = make_lv_binding_component("dma"),
    ["lv.bindings.dramsys"] = make_lv_binding_component("dramsys"),
    ["lv.bindings.ipc"] = make_lv_binding_component("ipc"),
    ["lv.bindings.vfio_user"] = {
      paths = { "lv/src/lv/bindings/vfio_user/**" },
      depends = { "lv.liblv", "lv.bindings.build", "lv.device", "third-party.libvfio-user" },
    },
    ["lv.bindings.nic"] = make_lv_binding_component("nic"),
    ["lv.bindings.simple"] = make_lv_binding_component("simple"),
    ["lv.bindings.stats"] = make_lv_binding_component("stats"),
    ["lv.bindings.systemc"] = make_lv_binding_component("systemc"),
    ["lv.bindings.workload"] = make_lv_binding_component("workload"),
    ["lv.tests.unit"] = {
      paths = { "lv/tests/**" },
      depends = {
        "lv.device",
        "lv.executable",
        "lv.bindings.log",
        "lv.bindings.cp",
        "lv.bindings.dbg",
        "lv.bindings.dma",
        "lv.bindings.dramsys",
        "lv.bindings.ipc",
        "lv.bindings.vfio_user",
        "lv.bindings.nic",
        "lv.bindings.simple",
        "lv.bindings.stats",
        "lv.bindings.systemc",
        "lv.bindings.workload",
      },
    },
    ["simtix.common"] = {
      paths = {
        "simtix/xmake.lua",
        "simtix/lua/simtix/init.lua",
        "simtix/src/konata/**",
        "simtix/src/tlm_extensions/**",
      },
      depends = { "ilha.platform", "lv.liblv", "repo.build", "repo.environment" },
    },
    ["simtix.utils"] = {
      paths = { "simtix/src/utils/**" },
      depends = { "simtix.common" },
    },
    ["simtix.cache"] = {
      paths = { "simtix/src/cache/**" },
      depends = { "simtix.common", "simtix.utils" },
    },
    ["simtix.core_base"] = {
      paths = {
        "simtix/src/cores/*.h",
        "simtix/src/cores/*.cc",
        "simtix/src/cores/sched/**",
      },
      depends = { "simtix.common" },
    },
    ["simtix.atomic_core"] = {
      paths = { "simtix/src/cores/atomic/**" },
      depends = { "simtix.core_base" },
    },
    ["simtix.pipelined_core"] = {
      paths = { "simtix/src/cores/pipelined/**" },
      depends = { "simtix.core_base", "simtix.utils" },
    },
    ["simtix.scalar_core"] = {
      paths = { "simtix/src/cores/scalar/**" },
      depends = { "simtix.core_base" },
    },
    ["simtix.mem"] = {
      paths = { "simtix/src/mem/**" },
      depends = { "simtix.common" },
    },
    ["simtix.atomic_sm"] = {
      paths = { "simtix/lua/simtix/atomic_sm.lua" },
      depends = {
        "simtix.atomic_core",
        "simtix.cache",
        "simtix.mem",
        "lv.lua",
        "ilha.platform",
        "lv.bindings.nic",
        "lv.bindings.simple",
      },
    },
    ["simtix.bank_totals"] = {
      paths = { "simtix/lua/simtix/bank_totals.lua" },
      depends = { "lv.lua" },
    },
    ["simtix.banked_memory"] = {
      paths = { "simtix/lua/simtix/banked_memory.lua" },
      depends = { "simtix.mem", "simtix.bank_totals", "lv.lua", "lv.bindings.nic" },
    },
    ["simtix.banked_cache"] = {
      paths = { "simtix/lua/simtix/banked_cache.lua" },
      depends = {
        "simtix.cache",
        "simtix.bank_totals",
        "lv.lua",
        "ilha.platform",
        "lv.bindings.nic",
        "lv.bindings.simple",
      },
    },
    ["simtix.pipelined_sm"] = {
      paths = { "simtix/lua/simtix/pipelined_sm.lua" },
      depends = {
        "simtix.pipelined_core",
        "simtix.banked_cache",
        "simtix.banked_memory",
        "lv.lua",
        "ilha.platform",
        "lv.bindings.nic",
        "lv.bindings.simple",
      },
    },
    ["simtix.tests.build"] = {
      paths = { "simtix/tests/xmake.lua" },
    },
    ["simtix.tests.fetch_entry"] = {
      paths = { "simtix/tests/fetch_entry_test.cc" },
      depends = { "simtix.tests.build" },
    },
    ["simtix.tests.decode"] = {
      paths = { "simtix/tests/decode/**" },
      depends = { "simtix.tests.build" },
    },
    ["simtix.tests.pipelined_core"] = {
      paths = { "simtix/tests/pipelined_core/**" },
      depends = { "simtix.tests.build" },
    },
    ["simtix.tests.cache"] = {
      paths = { "simtix/tests/cache/**" },
      depends = { "simtix.tests.build" },
    },
    ["simtix.tests.utils"] = {
      paths = { "simtix/tests/utils/**" },
      depends = { "simtix.tests.build" },
    },
    ["simtix.tests.mem"] = {
      paths = { "simtix/tests/mem/**" },
      depends = { "simtix.tests.build" },
    },
    ["simtix.tests.sm"] = {
      paths = { "simtix/tests/sm/**" },
      depends = { "simtix.tests.build" },
    },
    ["tests.cp.common"] = {
      paths = {
        "tests/cp/xmake.lua",
        "tests/cp/build.lua",
        "tests/cp/lua/cp_test/system.lua",
        "tests/cp/lua/cp_test/platform.lua",
        "tests/cp/lua/cp_test/memory_policy.lua",
        "tests/cp/README.md",
        "tests/cp/lua/cp_test/benchmark/check.lua",
        "tests/cp/lua/cp_test/riscv-test/check.lua",
        "tests/cp/runtime_test.lua",
        "tests/cp/runtime/**",
        "tests/cp/riscv-test/**",
        "tests/cp/interrupt/**",
        "tests/cp/prog0/**",
        "tests/cp/benchmark/**",
        "tests/cp/coremark/**",
        "tests/cp/dhrystone/**",
        "fw/nanolibc/c/string.c",
        "fw/nanolibc/c/include/**",
        "fw/tinyprintf/**",
        "third-party/riscv-tests",
        "third-party/riscv-tests/**",
      },
      depends = {
        "lv.executable",
        "lv.lua",
        "lv.bindings.dbg",
        "lv.bindings.nic",
        "lv.bindings.simple",
        "lv.bindings.systemc",
        "lv.bindings.workload",
      },
    },
    ["tests.baremetal-freertos"] = {
      paths = {
        "tests/baremetal-freertos/**",
        "fw/tinyprintf/**",
        "third-party/FreeRTOS-Kernel",
        "third-party/FreeRTOS-Kernel/**",
      },
      depends = { "tests.cp.common" },
    },
    ["tests.simtix.scalar_core"] = {
      paths = {
        "tests/cp/lua/cp_test/cores/simtix/scalar_core.lua",
      },
      depends = { "tests.cp.common" },
    },
    ["tests.cp.fast_iss"] = {
      paths = { "tests/cp/lua/cp_test/cores/cp/fast_iss.lua" },
      depends = { "tests.cp.common", "lv.bindings.cp" },
    },
    ["tests.cp.command_processor"] = {
      paths = {
        "tests/cp/lua/cp_test/cores/cp/command_processor.lua",
      },
      depends = { "tests.cp.common", "lv.bindings.cp" },
    },
    ["tests.plic"] = {
      paths = {
        "tests/plic/**",
      },
      depends = { "tests.cp.command_processor", "lv.device" },
    },
    ["libcomm"] = {
      paths = {
        "libcomm/xmake.lua",
        "libcomm/example/**",
        "libcomm/include/**",
        "libcomm/shell.nix",
      },
      depends = { "repo.build", "repo.environment" },
    },
    ["libcomm.tests"] = {
      paths = { "libcomm/tests/**" },
    },
    ["third-party.libvfio-user"] = {
      paths = {
        "third-party/libvfio-user",
        "third-party/libvfio-user/**",
      },
      depends = { "repo.build" },
    },
    ["third-party.perfetto"] = {
      paths = {
        "third-party/perfetto-sdk.nix",
        "third-party/perfetto-version.nix",
      },
      depends = { "repo.build", "repo.environment" },
    },
    ["fw"] = {
      paths = {
        "fw/xmake.lua",
        "fw/*.c",
        "fw/*.h",
        "fw/freertos/**",
        "fw/nanolibc/**",
        "fw/rom/**",
        "fw/tinyprintf/**",
        "hal/src/hal/cp_memory_copy_validation.h",
      },
      depends = { "repo.build", "repo.environment", "lv.device" },
    },
    ["fw.tests"] = {
      paths = { "fw/tests/**" },
    },
    ["hal"] = {
      paths = {
        "hal/xmake.lua",
        "hal/cmake/**",
        "hal/default.nix",
        "hal/include/**",
        "hal/src/**",
      },
      depends = { "fw", "libcomm" },
    },
    ["hal.tests"] = {
      paths = { "hal/tests/**" },
    },
    ["tests.hal"] = {
      paths = { "tests/hal/**" },
      depends = { "hal", "hal.tests" },
    },
    ["tests.ipc"] = {
      paths = { "tests/ipc/**" },
      depends = { "lv.liblv", "libcomm" },
    },
    ["tests.pfreader"] = {
      paths = { "tests/pfreader/**" },
      depends = { "lv.executable", "lv.bindings.workload", "lv.device" },
    },
    ["simtsim"] = {
      paths = { "simtsim/**" },
      depends = { "repo.environment" },
    },
    ["formosa-llvm"] = {
      paths = { "formosa-llvm/**" },
      depends = { "repo.build", "repo.environment" },
    },
    ["formosa-pocl"] = {
      paths = { "formosa-pocl/**" },
      depends = { "formosa-llvm", "fw", "hal" },
    },
    ["tests.opencl"] = {
      paths = {
        "tests/opencl/**",
      },
      depends = { "formosa-pocl", "ilha.platform" },
    },
    ["formosa-mesa"] = {
      paths = { "formosa-mesa/**" },
      depends = { "formosa-llvm", "formosa-pocl", "hal", "repo.environment" },
    },
    ["tests.vulkan"] = {
      paths = { "tests/vulkan/**", "tests/opencl/run_opencl.lua" },
      depends = { "formosa-mesa", "ilha.platform", "lv.executable" },
    },
    ["tests.kernel-sim"] = {
      paths = { "tests/kernel-sim/**" },
    },
  },
  build_profiles = {
    debug = { mode = "debug" },
    coverage = { mode = "coverage" },
    release = { mode = "release" },
  },
  test_suites = {
    ["vulkan.simtix.atomic_sm"] = {
      depends = { "tests.vulkan", "simtix.atomic_sm" },
      build_options = { ["vulkan-tests"] = true },
      selectors = { "vulkan-compute/*/simtix.atomic_sm" },
    },
    ["vulkan.simtix.pipelined_sm"] = {
      depends = { "tests.vulkan", "simtix.pipelined_sm" },
      build_options = { ["vulkan-tests"] = true },
      selectors = { "vulkan-compute/*/simtix.pipelined_sm" },
    },
    ["opencl.validation"] = {
      depends = { "tests.opencl" },
      selectors = { "opencl-*-validation/validation" },
    },
    ["simtix.sm.integration"] = {
      depends = {
        "simtix.atomic_sm",
        "simtix.pipelined_sm",
        "simtix.tests.sm",
        "lv.executable",
        "lv.lua",
        "lv.bindings.simple",
        "lv.bindings.systemc",
      },
      selectors = { "lv/simtix/sm/**" },
    },
    ["opencl.simtix.pipelined_sm"] = make_simtix_sm_test_suite("opencl", "pipelined_sm"),
    ["opencl.simtix.atomic_sm"] = make_simtix_sm_test_suite("opencl", "atomic_sm"),
    ["kernel-sim.simtix.pipelined_sm"] = make_simtix_sm_test_suite("kernel-sim", "pipelined_sm"),
    ["kernel-sim.simtix.atomic_sm"] = make_simtix_sm_test_suite("kernel-sim", "atomic_sm"),
    ["simtix.decode.unit"] = {
      depends = { "simtix.core_base", "simtix.tests.decode" },
      selectors = { "simtix-decode-test/*" },
    },
    ["simtix.pipelined_core.unit"] = {
      depends = {
        "simtix.pipelined_core",
        "simtix.tests.pipelined_core",
        "simtix.tests.fetch_entry",
        "lv.executable",
        "lv.lua",
        "lv.bindings.simple",
        "lv.bindings.systemc",
      },

      selectors = {
        "lv/simtix/pipelined_core/**",
        "simtix-pipelined-abort-test/*",
        "simtix-fetch-entry-test/pipelined",
      },
    },
    ["simtix.cache.unit"] = {
      depends = {
        "simtix.cache",
        "simtix.banked_cache",
        "simtix.tests.cache",
        "lv.executable",
        "lv.bindings.simple",
        "lv.bindings.systemc",
        "ilha.platform",
      },
      selectors = {
        "lv/simtix/cache/**",
        "simtix-cache-*/*",
        -- Composed L1 D bypass ordering; registered with the ilha tests.
        "lv/ilha/dcache_bypass_order",
      },
    },
    ["simtix.utils.unit"] = {
      depends = {
        "simtix.utils",
        "simtix.tests.utils",
        "lv.executable",
        "lv.bindings.systemc",
      },
      selectors = { "lv/simtix/utils/**" },
    },
    ["simtix.mem.unit"] = {
      depends = {
        "simtix.banked_memory",
        "simtix.tests.mem",
        "lv.executable",
        "lv.bindings.simple",
        "lv.bindings.systemc",
      },
      selectors = { "lv/simtix/mem/**" },
    },
    ["simtix.scalar_core"] = {
      depends = {
        "tests.baremetal-freertos",
        "simtix.scalar_core",
        "tests.simtix.scalar_core",
        "simtix.tests.fetch_entry",
        "lv.executable",
        "lv.bindings.simple",
        "lv.bindings.systemc",
        "lv.bindings.workload",
      },

      selectors = {
        "scalar-riscv-test*/simtix.scalar_core",
        "simtix-fetch-entry-test/scalar",
        "cp-*/simtix.scalar_core",
        "lv/cp/**",
        "baremetal-demo/simtix.scalar_core",
        "freertos-demo/simtix.scalar_core",
      },
    },
    ["fw.unit"] = {
      depends = { "fw", "fw.tests" },

      selectors = { "fw-*-test/test" },
    },
    ["hal.unit"] = {
      depends = { "hal", "hal.tests" },
      build_options = { ["install-targets"] = { "formosa-sdk" } },
      selectors = { "hal-unit-test.lv/*" },
    },
    ["libcomm.unit"] = {
      depends = { "libcomm", "libcomm.tests" },

      selectors = { "libcomm-unit-test/*", "libcomm-install-test/*" },
    },
    ["lv.unit"] = {
      depends = { "lv.tests.unit" },
      build_options = { ["lv-enable-docgen"] = true, ["lv-enable-perfetto"] = true },
      selectors = {
        "lv/unit/**",
        "lv/docgen",
        "lv-log-test/*",
        "lv-statistics-test/*",
        "lv-schema-test/*",
        "lv-trace-test/*",
        "lv-stats-sampler-test/*",
        "lv-traffic-monitor-test/*",
        "lv-address-router-test/*",
        "lv-axi-test/**",
        "lv-axi-rejection-test/**",
      },
    },
    ["ilha.unit"] = {
      depends = { "ilha.platform" },

      selectors = { "lv/ilha/**", "ilha-platform-data-test/*" },
    },
    ["ilha.integration"] = {
      depends = {
        "ilha.platform",
        "simtix.atomic_sm",
        "simtix.pipelined_sm",
        "simtix.pipelined_core",
        "lv.executable",
        "lv.lua",
        "lv.bindings.cp",
        "lv.bindings.dma",
        "lv.bindings.dramsys",
        "lv.bindings.ipc",
        "lv.bindings.simple",
        "lv.bindings.systemc",
        "lv.bindings.workload",
      },
      selectors = { "lv/ilha/integration/**", "ilha-system-test/*" },
    },
    -- QEMU guest runs against the device on a PCI bus; they need the dev shell's
    -- guest, and KVM to run fast.
    ["ilha.qemu"] = {
      depends = { "ilha.platform", "lv.bindings.vfio_user" },
      selectors = { "qemu-ilha-test/*" },
    },
    ["hal.simtsim"] = {
      depends = { "hal", "tests.hal" },
      selectors = { "hal-integration-test.simtsim/*" },
    },
    ["opencl.simtsim"] = {
      depends = { "tests.opencl" },
      selectors = { "simtsim-opencl-*/**" },
    },
    ["hal.qemu"] = {
      depends = { "hal", "hal.tests", "tests.hal", "ilha.platform", "lv.bindings.vfio_user" },
      selectors = { "hal-integration-test.pci/*" },
    },
    ["opencl.qemu"] = {
      depends = {
        "formosa-pocl",
        "tests.opencl",
        "simtix.atomic_sm",
        "simtix.pipelined_sm",
        "hal",
        "ilha.platform",
        "lv.bindings.vfio_user",
      },
      selectors = { "qemu-opencl-*/**" },
    },
    ["lv.bindings"] = {
      depends = {
        "tests.baremetal-freertos",
        "lv.tests.unit",
        "tests.cp.command_processor",
        "tests.cp.fast_iss",
        "tests.plic",
        "tests.ipc",
        "tests.pfreader",
      },
      build_options = { ["lv-enable-perfetto"] = true },
      selectors = {
        "lv/unit/**",
        "lv/docgen",
        "lv-log-test/*",
        "lv-statistics-test/*",
        "lv-schema-test/*",
        "lv-trace-test/*",
        "lv-stats-sampler-test/*",
        "lv-traffic-monitor-test/*",
        "lv-address-router-test/*",
        "lv-axi-test/**",
        "lv-axi-rejection-test/**",
        "lv/cp/**",
        "baremetal-demo/cp.command_processor",
        "freertos-demo/cp.command_processor",
        "scalar-riscv-test*/cp.command_processor",
        "cp-*/cp.command_processor",
        "scalar-riscv-test*/cp.fast_iss",
        "cp-*/cp.fast_iss",
        "pfreader-test/*",
        "ipc-test/*",
        "ipc-synchronous-test/*",
      },
    },
    ["hal.daemon"] = {
      -- The daemon tests run the ilha system, and trace-invariance its tracing.
      depends = { "hal", "hal.tests", "tests.hal", "ilha.platform" },

      selectors = { "hal-integration-test.lv/*" },
    },
    ["hal.integration"] = {
      depends = { "hal", "hal.tests", "tests.hal" },
      selectors = { "hal-*.lv/*" },
    },
  },
  workflows = {
    vulkan = {
      description = "Validate Vulkan compute with both Simtix SM models.",
      test_suites = { "vulkan.simtix.atomic_sm", "vulkan.simtix.pipelined_sm" },
    },
    simtsim = {
      description = "Validate the SIMTSim REAL backend with HAL and OpenCL workloads.",
      test_suites = { "hal.simtsim", "opencl.simtsim" },
    },
    hal = {
      description = "Validate firmware, HAL, libcomm, and HAL daemon behavior.",
      test_suites = { "fw.unit", "hal.unit", "libcomm.unit", "hal.daemon", "hal.qemu" },
    },
    lv = {
      description = "Validate the complete Lunaverse runtime and bindings.",
      test_suites = { "lv.unit" },
    },
    ["simtix.pipelined_sm"] = make_simtix_sm_workflow(
      "pipelined_sm",
      { "simtix.pipelined_core.unit", "ilha.integration", "simtix.sm.integration" }
    ),
    ["ilha.platform"] = {
      description = "Validate the Ilha platform configuration, bindings, work-group lifecycle, and SM composition.",
      test_suites = {
        "ilha.unit",
        "ilha.integration",
        "ilha.qemu",
        "hal.qemu",
        "simtix.sm.integration",
      },
    },
    ["simtix.atomic_sm"] = make_simtix_sm_workflow("atomic_sm", { "simtix.sm.integration" }),
    ["simtix.cache"] = {
      description = "Validate the simtix cache model with unit and integration tests.",
      test_suites = {
        "simtix.cache.unit",
        "opencl.simtix.atomic_sm",
        "opencl.simtix.pipelined_sm",
        "kernel-sim.simtix.atomic_sm",
        "kernel-sim.simtix.pipelined_sm",
      },
    },
    ["simtix.scalar_core"] = {
      description = "Validate the simtix scalar core with the CPU test programs.",
      test_suites = {
        "simtix.decode.unit",
        "simtix.scalar_core",
      },
    },
    ["opencl"] = {
      description = "Validate the OpenCL tests and software stack.",
      install = true,
      test_suites = {
        "opencl.simtix.pipelined_sm",
        "opencl.simtix.atomic_sm",
        "opencl.validation",
        "opencl.qemu",
        "hal.unit",
      },
    },
  },
}

if
  (get_config("plat") or os.host()) == "linux" and (get_config("arch") or os.arch()) == "x86_64"
then
  -- Both the static and shared HAL link the SIMTSim package on x86_64 Linux.
  table.insert(config.components.hal.depends, "simtsim")
else
  config.workflows.simtsim = nil
  config.test_suites["hal.simtsim"] = nil
  config.test_suites["opencl.simtsim"] = nil
  -- QEMU drives the device over Linux VFIO from an x86_64 guest.
  local qemu_suites = { ["ilha.qemu"] = true, ["hal.qemu"] = true, ["opencl.qemu"] = true }
  for name in pairs(qemu_suites) do
    config.test_suites[name] = nil
  end
  for _, workflow in pairs(config.workflows) do
    for index = #workflow.test_suites, 1, -1 do
      if qemu_suites[workflow.test_suites[index]] then table.remove(workflow.test_suites, index) end
    end
  end
end

function main() return config end
