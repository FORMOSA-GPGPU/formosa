// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <formosa_addr_map.h>
#include <stdbool.h>

#include "command_packet.h"

// Shared by command processors when executing an ABI v3 memory-copy packet.
static inline bool fsa_range_in_window(uint64_t addr, uint64_t size,
                                       uint64_t base, uint64_t length) {
  return size != 0 && addr >= base && addr - base < length &&
         size <= length - (addr - base);
}

// Payload windows exclude work-group records, firmware staging and stacks.
static inline bool fsa_payload_range(uint64_t addr, uint64_t size,
                                     uint64_t heap_base) {
  return fsa_range_in_window(addr, size, FSA_ONCHIP_GMEM_BASE,
                             FSA_ONCHIP_GMEM_SIZE) ||
         fsa_range_in_window(addr, size, FSA_NONCACHE_ALLOC_BASE,
                             FSA_NONCACHE_ALLOC_SIZE) ||
         fsa_range_in_window(
             addr, size, heap_base,
             (uint64_t)FSA_GLOBAL_MEM_BASE + FSA_GLOBAL_MEM_SIZE - heap_base);
}

static inline FsaCompletionResult fsa_validate_copy(const MemoryCopyPacket *p,
                                                    uint64_t heap_base) {
  const bool src_device = p->src_domain == kFsaMemoryDomainDevice;
  const bool dst_device = p->dst_domain == kFsaMemoryDomainDevice;
  if (!((p->src_domain == kFsaMemoryDomainHost && dst_device) ||
        (src_device && (dst_device || p->dst_domain == kFsaMemoryDomainHost))))
    return kFsaMemoryCopyStatusInvalidDomainPair;
  if (p->size == 0) return FSA_COMPLETION_RESULT_SUCCESS;
  if ((src_device ? p->dst_addr : p->src_addr) == 0)
    return kFsaMemoryCopyStatusInvalidAddress;
  if (p->size > INT64_MAX ||
      (src_device && !fsa_payload_range(p->src_addr, p->size, heap_base)) ||
      (dst_device && !fsa_payload_range(p->dst_addr, p->size, heap_base)))
    return kFsaMemoryCopyStatusInvalidRange;
  if (src_device && dst_device && p->src_addr < p->dst_addr + p->size &&
      p->dst_addr < p->src_addr + p->size)
    return kFsaMemoryCopyStatusOverlap;
  return FSA_COMPLETION_RESULT_SUCCESS;
}
