// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <simtsim/real.h>

#include "cp_memory_copy_validation.h"

namespace formosa::real::simtsim {

constexpr uint32_t kThreadsPerWarp = 4;
constexpr uint32_t kWarpsPerCore = 16;
constexpr uint64_t kBackingSize =
    uint64_t{FSA_GLOBAL_MEM_BASE} + FSA_GLOBAL_MEM_SIZE;
// The single active group occupies the first stack slot, as in firmware.
constexpr uint64_t kThreadsPerSm = kThreadsPerWarp * kWarpsPerCore;
constexpr uint64_t kStackEnd =
    FSA_STACK_BASE + kThreadsPerSm * FSA_PER_THREAD_STACK_SIZE;
constexpr uint64_t kGlobalAllocBase =
    FSA_ADDR_ALIGN_UP(kStackEnd, FSA_GLOBAL_ALLOC_ALIGN);
static_assert(FSA_STACK_BASE % (kStackEnd - FSA_STACK_BASE) == 0);
static_assert(kStackEnd <= kGlobalAllocBase);

inline bool in_range(uint64_t address, uint64_t size, uint64_t base,
                     uint64_t length) {
  return fsa_range_in_window(address, size, base, length);
}

inline bool payload_range(uint64_t address, uint64_t size) {
  return fsa_payload_range(address, size, kGlobalAllocBase);
}

FsaCompletionResult dispatch_kernel(SimtsimLoadedDevice *engine,
                                    uint8_t *memory,
                                    const KernelDispatchPacket &packet);

}  // namespace formosa::real::simtsim
