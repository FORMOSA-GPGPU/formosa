<!--
SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University

SPDX-License-Identifier: Apache-2.0
-->

# FORMOSA HAL

The Hardware Abstraction Layer (HAL) and Real Embedded Abstraction Layer (REAL) for the FORMOSA platform.

# Project Layout

```
.
├── include/                     Public HAL headers
│   └── formosa-hal/             HAL header files
├── src/                         Source files for the HAL and REAL
│   ├── common/                  Common source files shared by different platforms
│   ├── hal/                     HAL source files
│   └── real/                    REAL source files and private `real.h`
└── test/                        Test suite for the driver
    └── lv/                      Tests for the lv
```

## REAL backends

One HAL build carries every REAL backend. `FORMOSA_REAL` names the one HAL
uses, read once, the first time HAL reaches the device in a process:

| `FORMOSA_REAL` | Device | Settings |
| --- | --- | --- |
| `lv` (default) | The lv simulator, over libcomm | `AGENT_SOCKET_PATH` |
| `pci` (Linux) | The device on a PCI bus, through VFIO | `FORMOSA_PCI_DEVICE` |
| `simtsim` (x86_64 Linux) | In-process SIMTSim, four lanes per guest warp | CPU AOT by default, or `SIMTSIM_CONFIG=aot,cuda` with a CUDA build |

`ilha/qemu.lua` sets `FORMOSA_REAL=pci` for the commands it runs in its guest,
so the same PoCL and test binaries run on either side. The guest uses the PoCL
in `FORMOSA_QEMU_POCL`, the dev shell's own by default. Test launchers that start
an lv fixture set `FORMOSA_REAL=lv` themselves.

With the standard x86_64 Linux SDK and its PoCL driver, run an existing
OpenCL host directly with `FORMOSA_REAL=simtsim ./my-opencl-program`.

On SIMTSim, `fsa_hal_time_ns()` reads the host monotonic clock in
nanoseconds. HAL wait deadlines and Mesa Vulkan timestamps use this clock,
so an interval around a dispatch can include translation, JIT compilation
and host scheduling. Use the HAL clock for elapsed time.

On CPU AOT, `rdcycle` measures simulated instruction progress and can be
used to compare work inside a kernel. On CUDA AOT, `rdcycle` reads the GPU
`globaltimer`, so its deltas measure elapsed time.

## Native build and tests

From the repository root in the development environment:

```sh
xmake f -m debug --workflow=hal
xmake test
```

## Install a local SDK

The standalone entry builds firmware and the host SDK without building lv:

```sh
xmake f -F formosa-sdk-xmake.lua -m release -o build-sdk --fw-enable-log=y
xmake -F formosa-sdk-xmake.lua formosa-sdk
xmake install -F formosa-sdk-xmake.lua -o "$PWD/outputs/sdk" formosa-sdk
```

Use an independent `XMAKE_CONFIGDIR` when keeping the full project configured
at the same time. `nix build .#hal` builds the SDK as a Nix package using this
native recipe. The shared PoCL, development shell and Docker environment use
that package; `nix build .#formosa-sdk-xmake` remains an alias of it.

The installed CMake target `Formosa::formosa-hal` links the static SDK and its
dependencies for consumers such as PoCL. The x86_64 Linux SDK also provides
`libformosa-hal.so` for Mesa, whose Meson build looks up HAL by library name.
The shared library records the SIMTSim dependency at link time.

## Develop with a local SIMTSim

The flake pins the upstream sources and builds the CPU library with CMake.
`nix build .#simtsim` builds and tests that library on x86_64 Linux.
To develop the library locally, run the following in an external SIMTSim
checkout of the `simtsim-src` revision from FORMOSA’s `flake.lock`.

```sh
export FORMOSA_SOURCE_DIR=/path/to/formosa
git submodule update --init third-party/fmt third-party/softfloat
nix develop "$FORMOSA_SOURCE_DIR#simtsim"
cmake -S . -B build-cpu-aot -G Ninja $cmakeFlags -DCMAKE_INSTALL_PREFIX="$PWD/outputs/simtsim"
cmake --build build-cpu-aot
ctest --test-dir build-cpu-aot --output-on-failure
cmake --install build-cpu-aot
```

For CUDA, use a SIMTSim checkout with REAL mapped memory support and add
`-DSIMTSIM_REAL_CUDA=ON` to the CMake command above. Run the linked host with
`FORMOSA_REAL=simtsim SIMTSIM_CONFIG=aot,cuda` on an NVIDIA GPU. SIMTSim
defaults to CPU AOT when `SIMTSIM_CONFIG` is unset.

In FORMOSA's `.envrc.local`, set `FORMOSA_SIMTSIM_PREFIX` to that absolute
install prefix and reload direnv. Configure the local SDK with the `xmake f`
command above (add `-c` when switching prefixes), then build and install it.
Its CMake export records the selected library for PoCL. Relink local PoCL
against that SDK as described below. For subsequent SIMTSim-only changes
that preserve the C ABI, reinstall the library at the same prefix and launch
the host again. The `.envrc.local` override applies to local SDK builds.
Plain `nix build .#hal` uses the flake-pinned library.

## Use the SDK with local PoCL

In the PoCL checkout's `.envrc.local`, set absolute paths:

```sh
export FORMOSA_SOURCE_DIR=/path/to/formosa
export FORMOSA_INSTALL_PREFIX=/path/to/formosa/outputs/sdk
export POCL_INSTALL_PREFIX=/path/to/pocl/outputs/out
```

Reload direnv there, check the local SDK override message, then rebuild/install:

```sh
cmake -S . -B build -G Ninja $cmakeFlags
cmake --build build --target install
```

In FORMOSA's `.envrc.local`, select that installed PoCL:

```sh
export FORMOSA_POCL_PREFIX=/path/to/pocl/outputs/out
```

Reload direnv and check the local PoCL override message. Existing OpenCL host
programs then use the new runtime without being recompiled:

```sh
./build/bin/run_opencl.lua ./build/bin/opencl-vecadd
```

Changing firmware requires rebuilding/installing the SDK and relinking/installing
PoCL before running again. Xmake does not edit either `.envrc.local` file.
