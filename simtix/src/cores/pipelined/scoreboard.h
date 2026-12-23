/*
 * SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <systemc.h>

#include <functional>

#include "cores/pipelined/packet.h"

namespace simtix::pipelined {

enum class IssueStallReason {
  kNone,
  kControlHazard,
  kDataHazard,
  kMemoryLimit,
};

class Scoreboard {
 public:
  using ChangeCallback = std::function<void(uint32_t wid)>;

  Scoreboard(uint32_t num_warps_per_subcores, uint32_t num_subcores,
             size_t max_inflight_mem = 0)
      : num_subcores_(num_subcores),
        max_inflight_mem_(max_inflight_mem),
        control_busy_(num_warps_per_subcores, false),
        rd_busy_(num_warps_per_subcores * 32, false),
        fpu_inflight_(num_warps_per_subcores, 0),
        fcsr_busy_(num_warps_per_subcores, false) {}

  bool CanIssue(const Packet *packet,
                IssueStallReason *stall_reason = nullptr) const {
    uint32_t local_wid = get_local_wid(packet->wid);

    if (control_busy_[local_wid]) {
      if (stall_reason) *stall_reason = IssueStallReason::kControlHazard;
      return false;
    }

    if (is_being_written(local_wid, packet->instr.rs1()) ||
        is_being_written(local_wid, packet->instr.rs2()) ||
        is_being_written(local_wid, packet->instr.rs3()) ||
        is_being_written(local_wid, packet->instr.rd())) {
      if (stall_reason) *stall_reason = IssueStallReason::kDataHazard;
      return false;
    }

    // Matches an FPU that reads frm on acceptance and accrues fflags at
    // writeback: an fcsr instruction waits for every older FPU instruction and
    // fcsr instruction, and an FPU instruction waits for older fcsr ones.
    // Serializing fcsr instructions keeps fcsr_busy_ a single bit.
    if ((is_fcsr(packet->instr) &&
         (fcsr_busy_[local_wid] || fpu_inflight_[local_wid] != 0)) ||
        (fcsr_busy_[local_wid] && packet->instr.is_floating_point_op())) {
      if (stall_reason) *stall_reason = IssueStallReason::kDataHazard;
      return false;
    }

    if (max_inflight_mem_ != 0 && packet->instr.is_memory_access() &&
        inflight_mem_ >= max_inflight_mem_) {
      if (stall_reason) *stall_reason = IssueStallReason::kMemoryLimit;
      return false;
    }

    if (stall_reason) *stall_reason = IssueStallReason::kNone;
    return true;
  }

  void Issue(const Packet *packet) {
    update_scoreboard(packet, true);
    if (on_change_) on_change_(packet->wid);
  }

  void Commit(const Packet *packet) {
    update_scoreboard(packet, false);
    if (on_change_) on_change_(packet->wid);
  }

  void set_on_change(ChangeCallback on_change) {
    on_change_ = std::move(on_change);
  }

  void set_max_inflight_mem(size_t limit) { max_inflight_mem_ = limit; }

 private:
  inline uint32_t get_local_wid(uint32_t wid) const {
    return wid / num_subcores_;
  }

  inline bool is_being_written(uint32_t local_wid, uint32_t rid) const {
    return rid != Instr::kNullReg && rid != 0 && rd_busy_[local_wid * 32 + rid];
  }

  void update_scoreboard(const Packet *packet, bool flag) {
    uint32_t local_wid = get_local_wid(packet->wid);

    if (packet->instr.rd() != Instr::kNullReg && packet->instr.rd() != 0) {
      rd_busy_[local_wid * 32 + packet->instr.rd()] = flag;
    }

    // Both control transfers and scheduling operations must resolve before the
    // warp can issue another instruction.
    if (packet->instr.is_cti() || packet->instr.affects_scheduling()) {
      control_busy_[local_wid] = flag;
    }

    if (packet->instr.is_memory_access()) {
      flag ? ++inflight_mem_ : --inflight_mem_;
    }

    if (packet->instr.is_floating_point_op()) {
      flag ? ++fpu_inflight_[local_wid] : --fpu_inflight_[local_wid];
    }

    if (is_fcsr(packet->instr)) {
      fcsr_busy_[local_wid] = flag;
    }
  }

  // CSR instructions that access frm or fflags.
  static bool is_fcsr(const Instr &instr) {
    return instr.is_csr() &&
           (instr.csr() == CSR_FFLAGS || instr.csr() == CSR_FRM ||
            instr.csr() == CSR_FCSR);
  }

  const uint32_t num_subcores_;
  size_t max_inflight_mem_;
  size_t inflight_mem_ = 0;

  std::vector<bool> control_busy_;
  std::vector<bool> rd_busy_;
  std::vector<uint32_t> fpu_inflight_;
  std::vector<bool> fcsr_busy_;
  ChangeCallback on_change_;
};
}  // namespace simtix::pipelined
