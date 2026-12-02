-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

-- A work-group completes only after L2 answers the stores it sent through
-- every D-cache bank. The atomic SM has no write-ack path to check.
for _, lsu in ipairs({ "simple", "coalescing_outstanding" }) do
  target("kernel-sim-write-ack-" .. lsu, function()
    add_rules("kernel-sim.elf", "lv.test", "linker.link_scripts")
    set_filename("write-ack." .. lsu .. ".kernel-sim.elf")
    add_files("stores.S", "../common/link.ld")
    add_tests("simtix.pipelined_sm", {
      runargs = { path.join(os.scriptdir(), "write_ack.lua"), lsu, "--sm", "simtix.pipelined_sm" },
      run_timeout = 30000,
    })
  end)
end
