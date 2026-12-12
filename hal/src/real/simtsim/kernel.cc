// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <cstring>

#include "real/simtsim/device.h"

namespace formosa::real::simtsim {
namespace {

FsaCompletionResult run(SimtsimLoadedDevice *engine, const uint8_t *memory,
                        const KernelDispatchPacket &p,
                        FsaKernelStatus &status) {
  constexpr uint16_t allowed_flags = FSA_KERNEL_DISPATCH_DIM_MASK |
                                     FSA_KERNEL_DISPATCH_HAS_PRINTF_META |
                                     FSA_KERNEL_DISPATCH_STACK_REMAP;
  const auto flags = p.dim_reserved0;
  const uint32_t dim = flags & FSA_KERNEL_DISPATCH_DIM_MASK;
  const uint64_t threads =
      uint64_t{p.local_size_x} * p.local_size_y * p.local_size_z;
  // Packet geometry errors take precedence over reading the argument prefix.
  if ((flags & ~allowed_flags) || !dim || !threads || threads > kThreadsPerSm ||
      !p.num_groups_x || !p.num_groups_y || !p.num_groups_z ||
      p.local_mem_size > FSA_LMEM_SIZE)
    return kFsaKernelCompletionBadDimension;

  uint64_t args = p.kernarg_address;
  FsaKernelDispatchPrintfMeta meta{};
  if (flags & FSA_KERNEL_DISPATCH_HAS_PRINTF_META) {
    if (!payload_range(args, sizeof(meta)))
      return kFsaKernelCompletionUnknownError;
    std::memcpy(&meta, memory + args, sizeof(meta));
    args += sizeof(meta);
  }

  const SimtsimKernelLaunch launch{
      .entry_pc = p.kernel_object,
      .work_dim = dim,
      .num_groups = {p.num_groups_x, p.num_groups_y, p.num_groups_z},
      .local_size = {p.local_size_x, p.local_size_y, p.local_size_z},
      .global_offset = {p.global_offset_x, p.global_offset_y,
                        p.global_offset_z},
      .trampoline_pc = p.kernel_trampoline,
      .args_addr = args,
      .local_mem_bytes = p.local_mem_size,
      .remap_stack = (flags & FSA_KERNEL_DISPATCH_STACK_REMAP) != 0,
      .printf_buffer_addr = meta.printf_buffer,
      .printf_position_addr = meta.printf_buffer_position,
      .printf_capacity = meta.printf_buffer_capacity,
  };
  SimtsimTrap trap{};
  const auto result =
      simtsim_launch_loaded_kernel(engine, &launch, &trap, nullptr);
  status = {trap.mcause, trap.mepc, trap.mtval};
  switch (result) {
    case SIMTSIM_RUN_OK:
      return FSA_COMPLETION_RESULT_SUCCESS;
    case SIMTSIM_RUN_GUEST_TRAP:
      return kFsaKernelCompletionException;
    case SIMTSIM_RUN_INVALID_GRID:
      return kFsaKernelCompletionBadDimension;
    case SIMTSIM_RUN_ENGINE_ERROR:
      return kFsaKernelCompletionUnknownError;
  }
  return kFsaKernelCompletionUnknownError;
}

}  // namespace

FsaCompletionResult dispatch_kernel(SimtsimLoadedDevice *engine,
                                    uint8_t *memory,
                                    const KernelDispatchPacket &packet) {
  if (packet.kernel_status &&
      !payload_range(packet.kernel_status, sizeof(FsaKernelStatus)))
    return kFsaKernelCompletionUnknownError;
  FsaKernelStatus status{};
  const auto result = run(engine, memory, packet, status);
  if (packet.kernel_status)
    std::memcpy(memory + packet.kernel_status, &status, sizeof(status));
  return result;
}

}  // namespace formosa::real::simtsim
