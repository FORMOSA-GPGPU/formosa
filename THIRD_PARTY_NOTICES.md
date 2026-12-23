# Third-Party Notices

<!--
SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University

SPDX-License-Identifier: Apache-2.0
-->

<!-- REUSE-IgnoreStart -->

This repository contains third-party code and benchmark material. The FORMOSA
license does not replace those upstream licenses. Keep upstream copyright,
license, and attribution notices when redistributing source or binaries.

## Vendored third-party directories and submodules

The following vendored directories are distributed with their own license
notices. Keep the referenced license files when redistributing this repository
or binaries built from it.

| Path | License notice |
| --- | --- |
| `third-party/Catch2` | See `third-party/Catch2/LICENSE.txt`. |
| `third-party/DRAMSys` | See `third-party/DRAMSys/LICENSE.txt`. |
| `third-party/FreeRTOS-Kernel` | See `third-party/FreeRTOS-Kernel/LICENSE.md`; nested portable ports may carry additional notices. |
| `third-party/argparse` | See `third-party/argparse/LICENSE`. |
| `third-party/elfio` | See `third-party/elfio/LICENSE.txt`. |
| `third-party/fmt` | See `third-party/fmt/LICENSE`. |
| `third-party/glm` | See `third-party/glm/copying.txt`. |
| `third-party/libvfio-user` | See `third-party/libvfio-user/LICENSE`. |
| `third-party/quill` | See `third-party/quill/LICENSE`. |
| `third-party/riscv-opcodes` | See `third-party/riscv-opcodes/LICENSE`. |
| `third-party/riscv-tests` | See `third-party/riscv-tests/LICENSE`; nested `env` content may carry additional notices. |
| `third-party/softfloat` | See `third-party/softfloat/COPYING.txt`. |
| `third-party/sol2` | See `third-party/sol2/LICENSE.txt`. |
| `third-party/stb` | `stb_image.h` and `stb_image_write.h` carry their own notice text and are available under either MIT License or public domain/Unlicense terms, at the recipient's option. |
| `third-party/systemc` | See `third-party/systemc/LICENSE` and `third-party/systemc/NOTICE`. |
| `third-party/tomlplusplus` | See `third-party/tomlplusplus/LICENSE`. |

## Fetched third-party sources

These sources are not kept in the repository. The Nix dev shell fetches them,
and binaries built from them carry their license.

| Source | License notice |
| --- | --- |
| Perfetto C++ SDK, built by `third-party/perfetto-sdk.nix` and linked into FORMOSA binaries | Apache-2.0; see `share/licenses/perfetto/LICENSE` in the Nix package output. |
| SIMTSim CPU AOT library, built by `simtsim/default.nix` | Apache-2.0. See `share/licenses/simtsim/LICENSE` and `NOTICE` in the SIMTSim package. |
| fmt and Berkeley SoftFloat, linked into the SIMTSim CPU AOT library | See `share/licenses/simtsim/fmt/LICENSE` and `share/licenses/simtsim/softfloat/COPYING.txt` in the SIMTSim package. |

## In-Tree Third-Party and Adapted Source Files

Some third-party or adapted source files are kept directly in FORMOSA source
directories instead of under `third-party/`. Keep their file-level notices when
redistributing source or binaries.

| FORMOSA path | Source / attribution | License / notice |
| --- | --- | --- |
| `fw/freertos` | FreeRTOS RISC-V port/configuration material. Several files retain Amazon.com, Inc. copyright notices. | MIT, as indicated by the file-level `SPDX-License-Identifier: MIT` notices. |
| `tests/baremetal-freertos/portable` | FreeRTOS RISC-V portable layer material. | MIT, as indicated by the file-level `SPDX-License-Identifier: MIT` notices. |
| `tests/baremetal-freertos/freertos_demo/FreeRTOSConfig.h` | FreeRTOS configuration header derived from Amazon FreeRTOS material. | The file retains the upstream Amazon.com, Inc. copyright and license notice. |
| `fw/nanolibc/c` and `fw/nanolibc/cxx` | nanolibc files carrying Google LLC copyright notices. | Apache-2.0, as stated in the file headers. |
| `fw/tinyprintf` | tinyprintf by Kustaa Nyholm, originally published by Spare Time Labs at `http://www.sparetimelabs.com/tinyprintf/tinyprintf.php`. The `cjlano/tinyprintf` distribution preserves the project with LGPL-2.1-or-later and BSD-new license options. | FORMOSA uses tinyprintf under the BSD-new option; see `fw/tinyprintf/LICENSE.BSD-new`. The source files also retain the original LGPL-2.1-or-later notice from the upstream dual-license source. |
| `simtix/src/cores/encoding.h` | Auto-generated RISC-V CSR encoding header from `riscv-opcodes`. | BSD-3-Clause with RISC-V International copyright, as stated in the file header. |
| `tests/kernel-sim/riscv-test/zfinx/test_macros.h` | FP test macros adapted from [riscv-tests at `1eb47d9`](https://github.com/riscv-software-src/riscv-tests/blob/1eb47d946c55f55cab8653c224c2993acc0276bd/isa/macros/scalar/test_macros.h) to keep FP operands in integer registers (Zfinx/Zdinx). | Retain the Regents of the University of California's redistribution conditions and disclaimer in `tests/kernel-sim/riscv-test/zfinx/LICENSE`, along with the file-level attribution. |

## CPU benchmark tests

| FORMOSA path | Source / attribution | License / notice |
| --- | --- | --- |
| `tests/cp/coremark/upstream` | Unmodified CoreMark benchmark files from [EEMBC CoreMark at `1f483d5`](https://github.com/eembc/coremark/tree/1f483d5b8316753a742cbf5590caf5bd0a4e4777), copyright 2018 Embedded Microprocessor Benchmark Consortium. | Apache-2.0 source notices and the CoreMark acceptable use agreement are retained in `tests/cp/coremark/upstream/LICENSE.md`. CoreMark is a registered trademark of EEMBC; retain the upstream reporting rules when publishing scores. |
| `tests/cp/dhrystone/main.c` and `third-party/riscv-tests/benchmarks/dhrystone` | Dhrystone C 2.2 from [riscv-tests at `1eb47d9`](https://github.com/riscv-software-src/riscv-tests/tree/1eb47d946c55f55cab8653c224c2993acc0276bd/benchmarks/dhrystone), based on Reinhold P. Weicker's Dhrystone 2.1 and Steven Pemberton's 2.2 packaging. The local `main.c` adapts initialization, timing, reporting, and validation. | Retain the Regents of the University of California's redistribution conditions and disclaimer in `tests/cp/dhrystone/LICENSE`, along with the upstream file-level attribution. |

FORMOSA's CPU test runtime, benchmark integration, and CoreMark port files use
Apache-2.0. Their license does not replace the upstream notices above.

## OpenCL benchmark tests

Rodinia input fixtures and NN dataset generation material came through the
Vortex OpenCL tests.

| FORMOSA path | Source / attribution | License / notice |
| --- | --- | --- |
| `tests/opencl/rodinia` | Rodinia 3.1 subset from [yuhc/gpu-rodinia at `9c10d3e`](https://github.com/yuhc/gpu-rodinia/tree/9c10d3ea16ddba2ba057cc3951a9efc4c2cc18a4), with Myocyte data from [HPC-FAIR/rodinia_3.1 at `2feb92e`](https://github.com/HPC-FAIR/rodinia_3.1/tree/2feb92e26a10c435d68fe301e29715a05cc1f070). | Retain `LICENSE`, `data/LICENSE`, and file-level notices, including Northwestern University BSD terms and AMD license/export notices. |
| `tests/opencl/parboil` | Parboil 2.5 subset from [yuhc/gpu-parboil at `ccf3d31`](https://github.com/yuhc/gpu-parboil/tree/ccf3d3126f1754ca85528722f4ced5894ccb852b). | Illinois/NCSA terms in `LICENSE`. SpMV's Matrix Market I/O helpers retain NIST attribution; distribute the complete supplemental `NIST_NOTICE.txt` with source and binaries. |
| `tests/opencl/shoc` | SHOC serial OpenCL benchmarks from [vetter/shoc at `00b25e2`](https://github.com/vetter/shoc/tree/00b25e2751dde4f1d7c595cadbb7fdb0873257b0). | Retain the BSD terms in `LICENSE.txt` and `LICENSE-CUDPP.txt`, plus file-level notices. |
| `tests/opencl/rodinia/bfs/graph*.txt` | Rodinia BFS fixtures previously distributed through Vortex `tests/opencl/bfs`. | Retain Rodinia's UVA BSD-like notice and Vortex attribution for the inherited material. |
| `tests/opencl/rodinia/gaussian/matrix*.txt` | Rodinia Gaussian fixtures previously distributed through Vortex `tests/opencl/guassian`. | Retain Rodinia's UVA BSD-like notice and Vortex attribution for the inherited material. |
| `tests/opencl/rodinia/nn/cane*.db`, `filelist.txt`, and `inputgen` | Rodinia Nearest Neighbor data and generator previously distributed through Vortex `tests/opencl/nearn`. | Retain Rodinia's UVA BSD-like notice and Vortex attribution. |

Vortex is licensed under Apache-2.0. FORMOSA's CMake integration, input
generators, and validation helpers use Apache-2.0; upstream notices remain
applicable to the imported material.

The complete benchmark inventory, excluded source licenses, and local porting
changes are documented in [the OpenCL suite README](tests/opencl/README.md).

Rodinia 3.1 is distributed under a 3-clause BSD-like license by the University
of Virginia. The license requires retaining the copyright notice, conditions,
and disclaimer in source redistributions, reproducing them in documentation or
other materials for binary redistributions, and not using the University of
Virginia, the Department of Computer Science, or contributor names to endorse
derived products without prior written permission.
<!-- REUSE-IgnoreEnd -->
