// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include "cores/pipelined/backend.h"

#include <fmt/ostream.h>
#include <liblv/binding.h>

#include <cassert>

#include "cores/exec_context.h"
#include "cores/formosa.h"
#include "cores/pipelined/konata_labels.h"
#include "cores/thread_stack_pool.h"

#define WITH_TRACER(code)            \
  do {                               \
    if (auto *t = core_->tracer()) { \
      t->code;                       \
    }                                \
  } while (0)

namespace simtix::pipelined {

namespace {

uint32_t CountBits(const sc_bv_base &bits, uint32_t width) {
  uint32_t count = 0;
  for (uint32_t i = 0; i < width; ++i) count += bits[i] == 1;
  return count;
}

/**
 * Decode mtval for traps observed by the pipelined backend.
 *
 * - ECALL reports zero.
 * - Illegal instructions report the raw instruction word.
 * - Instruction-address misalignment reports the first active lane's misaligned
 * target address.
 * - Load/store address misalignment reports the first active lane's
 *   misaligned effective address.
 */
uint64_t DecodeTrapVal(const Packet *packet, uint32_t num_lanes) {
  switch (GetException(packet->flag)) {
    case ExecFlag::ECALL:
      return 0;
    case ExecFlag::ILLEGAL:
      return packet->iword;
    case ExecFlag::INSTR_ADDR_MISALIGNED:
      for (uint32_t i = 0; i < num_lanes; ++i) {
        if (packet->tmask[i] == 1 && packet->addr_buf[i] % 4 != 0) {
          return packet->addr_buf[i];
        }
      }
      return 0;
    case ExecFlag::LOAD_ADDR_MISALIGNED:
    case ExecFlag::STORE_ADDR_MISALIGNED: {
      uint32_t alignment = GetMemSize(packet->flag);
      for (uint32_t i = 0; i < num_lanes; ++i) {
        if (packet->tmask[i] == 1 && packet->addr_buf[i] % alignment != 0) {
          return packet->addr_buf[i];
        }
      }
      return 0;
    }
    default:
      return 0;
  }
}

}  // namespace

void Backend::Issue() {
  if (!sched_) {
    assert(0);  // scheduler is not set!
  }

  UpdateReadyWarps();

  if (!core_->active_warps().val().or_reduce()) {
    // no active warps
    return;
  }

  auto *stats = core_->stats();
  stats->scheduler_cycles++;
  stats->ready_warp_count_sum += CountBits(ready_warps_, num_warps_);

  if (ready_warps_ == 0) {
    stats->no_ready_warp_stall_cycles++;
    return;
  }

  if (!collect_q_.nb_can_put()) {
    stats->collect_queue_full_stall_cycles++;
    return;
  }

  uint32_t wid = sched_->SelectWarp(ready_warps_);
  stats->issue_cycles++;
  tick_.issued = true;
  Packet *packet = from_frontend[get_local_wid(wid)]->get();
  WITH_TRACER(StartStage(packet, 0, "Is"));

  // A zero tmask means capture is pending. GhOST captures at in-order
  // dispatch and guarantees a nonzero mask; PacketPool resets it on release.
  if (packet->tmask == 0) {
    core_->CaptureThreadMask(packet);
  }

  WITH_TRACER(AddComment(
      packet, fmt::format("tmask = {}\\n", fmt::streamed(packet->tmask))));

  // TODO: This is primarily resulted by the resolved branch plus immediate
  // issue. To fix this, either prevent from issuing the same warp as the one
  // that commits a branch, or clear the scoreboard 1 cycle after the flush.
  if (packet->tmask == 0) {
    FlushPacket(packet, FlushReason::kMisc);
    return;
  }

  scoreboard_.Issue(packet);
  collect_q_.nb_put(packet);
  ++collect_in_flight_;
  inflight_counter_[get_local_wid(packet->wid)]++;
}

void Backend::ObserveOperandCollect() {
  // Puts become readable one delta later, so the growth since the last tick's
  // read is what the collector delivered in the previous cycle.
  const int delivered = execute1_q_.used() - execute1_q_used_;
  assert(delivered >= 0 &&
         static_cast<uint32_t>(delivered) <= collect_in_flight_);
  tick_.collect_had_work = collect_in_flight_ > 0;
  tick_.collected = delivered > 0;
  collect_in_flight_ -= delivered;
}

bool Backend::PutToFunctionUnit(uint32_t fuid, tlm::tlm_fifo<Packet *> *req_q,
                                Packet *packet) {
  if (!req_q->nb_put(packet)) {
    return false;
  }
  ++fu_in_flight_[fuid];
  return true;
}

void Backend::RecordActivity() {
  execute1_q_used_ = execute1_q_.used();

  stats_.issue.Record(tick_.issue_has_work, tick_.issued);
  stats_.collect.Record(tick_.collect_had_work, tick_.collected);
  stats_.execute1.Record(tick_.execute1_has_work, tick_.execute1_moved);
  stats_.execute2.Record(tick_.execute2_has_work, tick_.execute2_moved);

  Activity *const units[] = {&stats_.alu, &stats_.mdu, &stats_.fpu};
  bool result_ready = false;
  for (uint32_t fuid = 0; fuid < kNumFunctionUnits; ++fuid) {
    result_ready |= tick_.fu_result_ready[fuid];
    if (fuid == kLsu) continue;
    const bool has_work = tick_.fu_had_work[fuid] || fu_in_flight_[fuid] > 0;
    const bool result_waits =
        tick_.fu_result_ready[fuid] && !tick_.fu_result_taken[fuid];
    units[fuid]->Record(has_work, has_work && !result_waits);
  }

  // Writeback counts finished results entering writeback_q_ only: busy when
  // one enters, blocked when one waits on a full queue. The arbitrator's
  // writes and retirement are outside it.
  stats_.writeback.Record(result_ready, tick_.writeback_moved);
}

void Backend::Execute1() {
  tick_.execute1_has_work = execute1_q_.nb_can_get();
  if (!execute1_q_.nb_can_get() || !execute2_q_.nb_can_put()) {
    return;
  }

  tick_.execute1_moved = true;
  Packet *packet = execute1_q_.get();
  WITH_TRACER(StartStage(packet, 0, "X1"));

  ExecContext ctx = {
      .pc = packet->wpc,
      .tmask = packet->tmask,
      .rs1_data = packet->rs1_data.data(),
      .rs2_data = packet->rs2_data.data(),
      .rs3_data = packet->rs3_data.data(),
      .dynamic_rm = &core_->ptfrm()[packet->wid * num_lanes_],
      .num_lanes = num_lanes_,
      .rd_data = packet->data_buf.data(),
      .next_pc = packet->addr_buf.data(),
      .mem = {.addr = packet->addr_buf.data(), .data = packet->data_buf.data()},
      .csr = {.addr = &packet->csr_buf, .data = packet->data_buf.data()},
      .pri = &packet->pri_buf,
      .fflags = packet->fflags_buf.data(),
  };
  packet->flag = simtix::Execute(&ctx, packet->instr);
  // Packets are only flushed at issue, so every store checked here writes.
  internal::CheckThreadStackWrites(
      thread_stack_pool_, uint64_t{num_warps_} * num_lanes_, packet->flag,
      packet->tmask, packet->addr_buf, packet->wid, core_->cwid()[packet->wid],
      packet->wpc);
  packet->timestamp = sc_time_stamp();
  execute2_q_.put(packet);
}

void Backend::Execute2() {
  Packet *packet = nullptr;
  if (!execute2_q_.nb_peek(packet)) {
    return;
  }
  tick_.execute2_has_work = true;

  uint32_t wid = packet->wid;
  ExecFlag flag = packet->flag;
  // No execution effects remain after X1; retire at X2.
  bool retire = (flag == ExecFlag::NONE);

  if (HasFlag(flag, ExecFlag::RD_DATA)) {
    // Route the packet to the function unit selected by its flags. FPU and MDU
    // have dedicated selectors; everything else (including JAL and JALR) falls
    // back to the ALU.
    if (HasFlag(flag, ExecFlag::FPU)) {
      if (!PutToFunctionUnit(kFpu, &fpu_req_q_, packet)) {
        return;
      }
    } else if (HasFlag(flag, ExecFlag::MDU)) {
      if (!PutToFunctionUnit(kMdu, &mdu_req_q_, packet)) {
        return;
      }
    } else {
      if (!PutToFunctionUnit(kAlu, &alu_req_q_, packet)) {
        return;
      }
    }
  }

  if (HasFlag(flag, ExecFlag::NEXT_PC)) {
    UpdatePC(packet);
    bool is_uncond_jump = HasFlag(flag, ExecFlag::RD_DATA);
    // If this instruction is not a JAL or JALR, it can be retired directly
    // after updating PC.
    retire = !is_uncond_jump;
  }

  // Load, store, and atomic instructions go to LSU.
  if (HasFlag(flag, ExecFlag::ATOMIC | ExecFlag::FENCE)) {
    if (!PutToFunctionUnit(kLsu, &lsu_req_q_, packet)) {
      return;
    }
  }

  if (HasFlag(flag, ExecFlag::LOAD)) {
    if (!PutToFunctionUnit(kLsu, &lsu_req_q_, packet)) {
      return;
    }
  }

  if (HasFlag(flag, ExecFlag::STORE)) {
    if (!PutToFunctionUnit(kLsu, &lsu_req_q_, packet)) {
      return;
    }
  }

  // CSR instructions goes to ALU after executing the CSR operation.
  if (HasFlag(flag, ExecFlag::CSR)) {
    if (!PutToFunctionUnit(kAlu, &alu_req_q_, packet)) {
      return;
    }
    ExecuteCsrOp(packet);
  }

  // Accrue floating point exceptions
  if (HasFlag(flag, ExecFlag::FP_EXC)) {
    UpdateFflags(packet);
  }

  // Priority instructions retire directly after updating the priority.
  if (HasFlag(flag, ExecFlag::PRIORITY)) {
    UpdatePri(packet);
    // Only pri.lower and pri.reset require PC arbitration and redirection
    if (GetPriOp(flag) == ExecFlag::PRI_LOWER ||
        GetPriOp(flag) == ExecFlag::PRI_RESET) {
      uint64_t next_pc = ArbitratePC(packet->wid);
      core_->NoteFlush(packet->wid, FlushReason::kMisc, next_pc, 0);
      core_->Redirect(packet->wid, next_pc);
      issue_suppressed_warps_[packet->wid] = 1;
    }
    retire = true;
  }

  if (HasFlag(flag, ExecFlag::BARRIER)) {
    uint32_t local_wid = get_local_wid(packet->wid);
    pending_barrier_wpc_[local_wid] = packet->wpc;
    if (auto earlier_pc = lane_state_.ArriveBarrier(
            local_wid, packet->tmask, packet->wpc, packet->instr.imm() == 1)) {
      LV_WARNING(
          "{}: warp {} has lanes waiting at different barriers "
          "(pc {:#x} and {:#x})",
          name(), packet->wid, *earlier_pc, packet->wpc);
    }
    retire = true;
  }

  if (HasFlag(flag, ExecFlag::ECALL)) {
    uint32_t local_wid = get_local_wid(packet->wid);
    pending_ecall_wpc_[local_wid] = packet->wpc;
    lane_state_.Exit(local_wid, packet->tmask);
    retire = true;
  }

  // A lane-state change may leave other lanes runnable. Only those lanes need
  // a new PC now; a stopped warp waits for drain in ProcessWarpStates.
  if ((HasFlag(flag, ExecFlag::BARRIER) || HasFlag(flag, ExecFlag::ECALL)) &&
      lane_state_.HasRunnableLanes(get_local_wid(packet->wid))) {
    uint64_t next_pc = ArbitratePC(packet->wid);
    core_->NoteFlush(packet->wid, FlushReason::kMisc, next_pc, 0);
    core_->Redirect(packet->wid, next_pc);
    issue_suppressed_warps_[packet->wid] = 1;
  }

  if (HasException(flag) && !HasFlag(flag, ExecFlag::ECALL)) {
    uint32_t local_wid = get_local_wid(packet->wid);
    auto &pending_exception = pending_exceptions_[local_wid];
    if (!pending_exception.valid) {
      // Freeze the warp at the first observed non-ECALL exception, then wait
      // until all older in-flight work drains before transitioning warp state.
      pending_exception.valid = true;
      pending_exception.wpc = packet->wpc;
      pending_exception.cause = DecodeExceptionCause(flag);
      pending_exception.tval = DecodeTrapVal(packet, num_lanes_);
    }
    retire = true;
  }

  // Keep dispatch stopped while every lane is waiting at a barrier or has
  // exited, including the drain interval before the warp state is published.
  // The scheduler owns the blocking policy and matches this ID against its
  // pending instruction; execution does not need to repeat that classification.
  if (lane_state_.HasRunnableLanes(get_local_wid(packet->wid))) {
    core_->NotifyControlResolved(packet->wid, packet->unique_id);
  }

  WITH_TRACER(StartStage(packet, 0, "X2"));
  execute2_q_.get();
  tick_.execute2_moved = true;

  if (retire) {
    scoreboard_.Commit(packet);
    RetirePacket(packet);
  }
}

void Backend::Writeback() {
  for (uint32_t fuid = 0; fuid < fus_.size(); ++fuid) {
    tick_.fu_had_work[fuid] = fu_in_flight_[fuid] > 0;
    tick_.fu_result_ready[fuid] = fus_[fuid]->nb_can_get();
  }

  if (!writeback_q_.nb_can_put()) {
    return;
  }

  // Choose a function unit for writeback in round-robin order
  Packet *packet = nullptr;
  for (uint32_t i = 0; i < fus_.size(); ++i) {
    uint32_t fuid = (prioritized_fu_ + i) % fus_.size();
    if (fus_[fuid]->nb_get(packet)) {
      writeback_q_.put(packet);
      prioritized_fu_ = (fuid + 1) % fus_.size();
      tick_.fu_result_taken[fuid] = true;
      tick_.writeback_moved = true;
      --fu_in_flight_[fuid];
      break;
    }
  }
}

void Backend::Retire() {
  Packet *packet = nullptr;
  if (retire_q_.nb_get(packet)) {
    scoreboard_.Commit(packet);
    RetirePacket(packet);
    WITH_TRACER(StartStage(packet, 0, "Cm"));
  }
}

void Backend::ProcessPendingAborts() {
  // Report an aborted warp once nothing it issued is in flight, dropping any
  // trap still pending for it.
  for (uint32_t local_wid = 0; local_wid < num_local_warps_; ++local_wid) {
    if (!pending_aborts_[local_wid].to_bool() ||
        inflight_counter_[local_wid] != 0 || !WritesPerformed(local_wid)) {
      continue;
    }

    pending_aborts_[local_wid] = 0;
    pending_exceptions_[local_wid].valid = false;
    lane_state_.Reset(local_wid);
    core_->NotifyAborted(get_wid(local_wid));
  }
}

void Backend::ProcessPendingExceptions() {
  // Notify exceptions only when
  // 1. Any thread in this warp reaches the exception state
  // 2. There is not any inflight instruction for this warp
  // 3. Memory has performed every write of this warp
  const auto &active_warps = core_->active_warps().val();

  for (uint32_t local_wid = 0; local_wid < num_local_warps_; ++local_wid) {
    uint32_t wid = get_wid(local_wid);
    bool is_active = active_warps[wid] == 1;
    auto &pending_exception = pending_exceptions_[local_wid];

    if (pending_exception.valid && inflight_counter_[local_wid] == 0 &&
        WritesPerformed(local_wid)) {
      if (is_active) {
        core_->NotifyException(wid, pending_exception.wpc,
                               pending_exception.cause, pending_exception.tval);
      }

      // Clear any lower-priority pending state after the warp's final trap is
      // resolved so later passes do not try to transition it again.
      pending_exception.valid = false;
      lane_state_.Reset(local_wid);
    }
  }
}

void Backend::ProcessWarpStates() {
  const auto &active_warps = core_->active_warps().val();

  for (uint32_t local_wid = 0; local_wid < num_local_warps_; ++local_wid) {
    uint32_t wid = get_wid(local_wid);
    // Publish lane-state changes only after older work drains. Non-ECALL
    // exceptions take priority; inactive warps retain exits across barriers.
    if (active_warps[wid] == 0 || inflight_counter_[local_wid] != 0 ||
        pending_exceptions_[local_wid].valid) {
      continue;
    }

    if (lane_state_.AllExited(local_wid)) {
      // An exited warp's writes must be visible to whoever observes its exit.
      if (WritesPerformed(local_wid)) {
        core_->NotifyEcall(wid, pending_ecall_wpc_[local_wid]);
      }
    } else if (lane_state_.BarrierReady(local_wid)) {
      if (lane_state_.IsWarpBarrier(local_wid)) {
        ResumeFromBarrier(wid);
      } else {
        core_->NotifyBarrier(wid, pending_barrier_wpc_[local_wid]);
      }
    }
  }
}

void Backend::KonataRetire() {
  for (const auto &entry : retire_pool_) {
    if (entry.is_flush) {
      WITH_TRACER(ArchitecturalFlush(entry.packet,
                                     KonataFlushLabel(entry.flush_reason)));
    } else {
      WITH_TRACER(Retire(entry.packet));
    }
    core_->FreePacket(entry.packet);
  }
  retire_pool_.clear();
}

void Backend::UpdateReadyWarps() {
  auto *stats = core_->stats();
  const auto &active_warps = core_->active_warps().val();

  ready_warps_ = 0;
  bool has_scoreboard_blocked_warp = false;
  uint32_t scheduler_eligible_warps = 0;
  uint32_t frontend_starved_warps = 0;

  bool has_control_hazards = false;
  bool has_data_hazards = false;
  bool has_memory_limit = false;

  for (uint32_t local_wid = 0; local_wid < num_local_warps_; ++local_wid) {
    uint32_t wid = get_wid(local_wid);
    bool is_active = active_warps[wid] == 1;
    bool has_runnable_lanes = lane_state_.HasRunnableLanes(local_wid);
    bool is_exception = pending_exceptions_[local_wid].valid;
    bool is_suppressed = issue_suppressed_warps_[wid] == 1;

    // Only active warps with runnable lanes, no pending trap, and no issue
    // suppression are eligible to participate in this scheduler cycle.
    if (is_active && has_runnable_lanes && !is_exception && !is_suppressed) {
      ++scheduler_eligible_warps;

      // Furthermore, the first instruction in the ibuffer must be ready (i.e.,
      // has no dependencies)
      Packet *packet = nullptr;
      bool has_packet = from_frontend[local_wid]->nb_peek(packet);
      IssueStallReason reason = IssueStallReason::kNone;
      bool can_issue = has_packet && scoreboard_.CanIssue(packet, &reason);
      ready_warps_[wid] = can_issue;

      if (!has_packet) {
        ++frontend_starved_warps;
      }

      if (has_packet && !can_issue) {
        has_scoreboard_blocked_warp = true;
        has_control_hazards |= reason == IssueStallReason::kControlHazard;
        has_data_hazards |= reason == IssueStallReason::kDataHazard;
        has_memory_limit |= reason == IssueStallReason::kMemoryLimit;
      }
    }
  }
  stats->frontend_starved_warp_count_sum += frontend_starved_warps;
  tick_.issue_has_work = scheduler_eligible_warps > frontend_starved_warps;

  // A frontend-starvation stall is a cycle in which there is at least one
  // scheduler-eligible warp, but every eligible warp lacks an instruction in
  // its I-buffer.
  if (scheduler_eligible_warps > 0 &&
      frontend_starved_warps == scheduler_eligible_warps) {
    stats->frontend_starvation_stall_cycles++;
  }

  // Count no-ready cycles where frontend starvation is present, including
  // mixed cycles in which other eligible warps are scoreboard-blocked.
  if (ready_warps_ == 0 && frontend_starved_warps > 0) {
    stats->frontend_starvation_exposed_stall_cycles++;
  }

  if (ready_warps_ == 0 && has_scoreboard_blocked_warp) {
    stats->scoreboard_stall_cycles++;
    stats->scoreboard_stall_with_control_hazard_cycles += has_control_hazards;
    stats->scoreboard_stall_with_data_hazard_cycles += has_data_hazards;
    stats->scoreboard_stall_with_memory_limit_cycles += has_memory_limit;
  }
}

void Backend::UpdatePC(Packet *packet) {
  uint64_t *pwpc = &core_->ptpc()[packet->wid * num_lanes_];
  for (uint32_t i = 0; i < num_lanes_; ++i) {
    if (packet->tmask[i] == 1) {
      pwpc[i] = packet->addr_buf[i];
    }
  }
  uint64_t wpc = ArbitratePC(packet->wid);
  const FlushReason reason = ClassifyRedirectReason(*packet, num_lanes_);
  // Skip Konata dependency arrows for branch/jalr divergence (one producer
  // would otherwise need to fan out to multiple targets).
  const uint64_t producer_id =
      reason == FlushReason::kBranchDivergence ? 0 : packet->unique_id;
  core_->NoteFlush(packet->wid, reason, wpc, producer_id);
  core_->Redirect(packet->wid, wpc);
  issue_suppressed_warps_[packet->wid] = 1;
}

void Backend::ResumeFromBarrier(uint32_t wid) {
  lane_state_.ClearBarrier(get_local_wid(wid));
  core_->NotifyControlResolved(wid, std::nullopt);
  // Lanes that exited or waited elsewhere may have run last, so the frontend's
  // next PC can be on no released lane's path.
  uint64_t next_pc = ArbitratePC(wid);
  core_->NoteFlush(wid, FlushReason::kMisc, next_pc, 0);
  core_->Redirect(wid, next_pc);
  issue_suppressed_warps_[wid] = 1;
}

uint64_t Backend::ArbitratePC(uint32_t wid) {
  bool found = false;
  uint32_t local_wid = get_local_wid(wid);
  uint32_t lane_id = 0;
  uint8_t max_pri = 0;
  uint8_t *pwpri = &core_->ptpri()[wid * num_lanes_];
  for (uint32_t i = 0; i < num_lanes_; ++i) {
    if (!lane_state_.LaneRunnable(local_wid, i)) {
      continue;
    }

    if (!found || pwpri[i] > max_pri) {
      found = true;
      lane_id = i;
      max_pri = pwpri[i];
    }
  }
  assert(found);
  return core_->ptpc()[wid * num_lanes_ + lane_id];
}

void Backend::ExecuteCsrOp(Packet *packet) {
  ExecFlag op = GetCsrOp(packet->flag);
  uint32_t wid = packet->wid;
  for (uint32_t i = 0; i < num_lanes_; ++i) {
    if (packet->tmask[i] == 1) {
      uint64_t old_val = 0;
      uint64_t mask = packet->data_buf[i];

      auto apply_op = [&](uint64_t current) {
        if (op == ExecFlag::CSRRW) return mask;
        if (op == ExecFlag::CSRRS) return current | mask;
        if (op == ExecFlag::CSRRC) return current & ~mask;
        return current;
      };

      switch (packet->csr_buf) {
        case CSR_CYCLE:
        case CSR_MCYCLE:
          old_val = core_->mcycle();
          break;
        case CSR_MHARTID:
          old_val = core_->cwid()[wid] * num_lanes_ + i;
          break;
        case CSR_MSCRATCH:
          old_val = core_->mscratch()[wid];
          core_->mscratch()[wid] = apply_op(old_val);
          break;
        case CSR_MCAUSE:
          old_val = core_->mcause()[wid];
          core_->mcause()[wid] = apply_op(old_val);
          break;
        case CSR_MEPC:
          old_val = core_->mepc()[wid];
          core_->mepc()[wid] = apply_op(old_val);
          break;
        case CSR_MTVAL:
          old_val = core_->mtval()[wid];
          core_->mtval()[wid] = apply_op(old_val);
          break;
        case CSR_MINSTRET:
          old_val = core_->minstret()[wid];
          core_->minstret()[wid] = apply_op(old_val);
          break;
        case CSR_FFLAGS:
          old_val = core_->ptfflags()[wid * num_lanes_ + i] & 0x1f;
          core_->ptfflags()[wid * num_lanes_ + i] = apply_op(old_val) & 0x1f;
          break;
        case CSR_FRM:
          old_val = core_->ptfrm()[wid * num_lanes_ + i] & 0x7;
          core_->ptfrm()[wid * num_lanes_ + i] = apply_op(old_val) & 0x7;
          break;
        case CSR_FCSR: {
          old_val = (core_->ptfrm()[wid * num_lanes_ + i] << 5) |
                    (core_->ptfflags()[wid * num_lanes_ + i] & 0x1f);
          uint64_t new_val = apply_op(old_val);
          core_->ptfrm()[wid * num_lanes_ + i] = (new_val >> 5) & 0x7;
          core_->ptfflags()[wid * num_lanes_ + i] = new_val & 0x1f;
          break;
        }
        case CSR_XWID:
          old_val = wid;
          break;
        case CSR_XACTIVEMASK:
          for (uint32_t lane = 0; lane < std::min(num_lanes_, 64u); ++lane) {
            if (packet->tmask[lane] == 1) old_val |= uint64_t{1} << lane;
          }
          break;
        case CSR_XLANEID:
          old_val = i;
          break;
        case CSR_XLANES:
          old_val = num_lanes_;
          break;
        case CSR_XSGSIZE:
          old_val = core_->xsgsize()[wid];
          core_->xsgsize()[wid] = apply_op(old_val);
          break;
        case CSR_XLOCALID_X:
        case CSR_XLOCALID_Y:
        case CSR_XLOCALID_Z: {
          uint32_t idx =
              (wid * num_lanes_ + i) * 3 + packet->csr_buf - CSR_XLOCALID_X;
          old_val = core_->ptlocalid()[idx];
          core_->ptlocalid()[idx] = apply_op(old_val);
          break;
        }
        case CSR_XGROUPID_X:
        case CSR_XGROUPID_Y:
        case CSR_XGROUPID_Z: {
          uint32_t idx = wid * 3 + packet->csr_buf - CSR_XGROUPID_X;
          old_val = core_->xgroupid()[idx];
          core_->xgroupid()[idx] = apply_op(old_val);
          break;
        }
        case CSR_XLOCALSIZE_X:
        case CSR_XLOCALSIZE_Y:
        case CSR_XLOCALSIZE_Z: {
          uint32_t idx = wid * 3 + packet->csr_buf - CSR_XLOCALSIZE_X;
          old_val = core_->xlocalsize()[idx];
          core_->xlocalsize()[idx] = apply_op(old_val);
          break;
        }
        case CSR_XGLOBALOFFSET_X:
        case CSR_XGLOBALOFFSET_Y:
        case CSR_XGLOBALOFFSET_Z: {
          uint32_t idx = wid * 3 + packet->csr_buf - CSR_XGLOBALOFFSET_X;
          old_val = core_->xglobaloffset()[idx];
          core_->xglobaloffset()[idx] = apply_op(old_val);
          break;
        }
        default:
          LV_FATAL("Unsupported CSR address: {:#x}", packet->csr_buf);
          break;
      }
      packet->data_buf[i] = old_val;
    }
  }
}

void Backend::UpdateFflags(Packet *packet) {
  uint8_t *pwfflags = &core_->ptfflags()[packet->wid * num_lanes_];
  for (uint32_t i = 0; i < num_lanes_; ++i) {
    if (packet->tmask[i] == 1) {
      pwfflags[i] |= packet->fflags_buf[i] & 0x1f;
    }
  }
}

void Backend::UpdatePri(Packet *packet) {
  ExecFlag op = GetPriOp(packet->flag);
  int8_t factor = op != ExecFlag::PRI_RESET;
  int8_t sign = op == ExecFlag::PRI_RAISE ? 1 : -1;
  uint8_t *pwpri = &core_->ptpri()[packet->wid * num_lanes_];
  for (uint32_t i = 0; i < num_lanes_; ++i) {
    if (packet->tmask[i] == 1) {
      pwpri[i] = factor * (pwpri[i] + sign * packet->pri_buf);
    }
  }
}

// Whether memory has performed every write the warp's retired instructions
// were answered early for. Call only once the warp has no inflight
// instruction.
bool Backend::WritesPerformed(uint32_t local_wid) const {
  assert(inflight_counter_[local_wid] == 0);
  assert(pending_write_acks_[local_wid] >= 0);
  return pending_write_acks_[local_wid] == 0;
}

// Once the warp has no inflight instruction, every response has been counted,
// so a negative balance is an ack without a write rather than one that
// overtook its retire. Checked after every ack and retire, so the excess
// cannot cancel a write of the warp ID's next use.
void Backend::CheckWriteAckBalance(uint32_t local_wid) const {
  const int64_t pending = pending_write_acks_[local_wid];
  if (inflight_counter_[local_wid] == 0 && pending < 0) {
    LV_FATAL("{}: warp {} received {} write ack(s) without a pending write",
             name(), get_wid(local_wid), -pending);
  }
}

void Backend::FlushPacket(Packet *packet, FlushReason reason) {
  if (!packet->is_shared) {
    core_->stats()->RecordInvalidation(reason);
  }
  retire_pool_.push_back(
      {.is_flush = true, .flush_reason = reason, .packet = packet});
}

void Backend::RetirePacket(Packet *packet) {
  uint32_t wid = packet->wid;
  ExecFlag flag = packet->flag;
  const uint32_t local_wid = get_local_wid(wid);
  inflight_counter_[local_wid]--;
  pending_write_acks_[local_wid] += packet->pending_write_acks;
  CheckWriteAckBalance(local_wid);
  retire_pool_.push_back({.is_flush = false, .packet = packet});

  // Pre-calculate flags to avoid redundant function calls
  bool has_rd_data = HasFlag(flag, ExecFlag::RD_DATA);
  bool has_next_pc = HasFlag(flag, ExecFlag::NEXT_PC);
  bool is_arithmetic = (has_rd_data && !has_next_pc);
  bool is_cond_branch = (has_next_pc && !has_rd_data);
  bool is_uncond_jump = (has_next_pc && has_rd_data);
  bool is_load = HasFlag(flag, ExecFlag::LOAD);
  bool is_store = HasFlag(flag, ExecFlag::STORE);
  bool is_amo = HasFlag(flag, ExecFlag::ATOMIC);
  bool is_csr = HasFlag(flag, ExecFlag::CSR);
  bool is_fp = HasFlag(flag, ExecFlag::FPU);
  bool is_priority = HasFlag(flag, ExecFlag::PRIORITY);
  bool is_barrier = HasFlag(flag, ExecFlag::BARRIER);
  bool is_ecall = HasFlag(flag, ExecFlag::ECALL);
  bool is_fence = HasFlag(flag, ExecFlag::FENCE);
  bool is_custom = (is_priority || is_barrier);
  bool is_stack = packet->is_stack_access;

  pipelined::Stats *stats = core_->stats();
  uint64_t elapsed = (sc_time_stamp() - packet->timestamp).value();

  // 1. Control Flow & Arithmetic (Mutually Exclusive Logic)
  stats->committed_arithmetic_instr[wid] += is_arithmetic;
  stats->arithmetic_instr_time[wid] += is_arithmetic * elapsed;

  stats->committed_cond_branch_instr[wid] += is_cond_branch;
  stats->cond_branch_instr_time[wid] += is_cond_branch * elapsed;

  stats->committed_uncond_jump_instr[wid] += is_uncond_jump;
  stats->uncond_jump_instr_time[wid] += is_uncond_jump * elapsed;

  // 2. Memory Operations
  stats->committed_load_instr[wid] += is_load;
  stats->load_instr_time[wid] += is_load * elapsed;

  stats->committed_non_stack_load_instr[wid] += is_load * !is_stack;
  stats->non_stack_load_instr_time[wid] += is_load * !is_stack * elapsed;

  stats->committed_stack_load_instr[wid] += is_load * is_stack;
  stats->stack_load_instr_time[wid] += is_load * is_stack * elapsed;

  stats->committed_store_instr[wid] += is_store;
  stats->store_instr_time[wid] += is_store * elapsed;

  stats->committed_non_stack_store_instr[wid] += is_store * !is_stack;
  stats->non_stack_store_instr_time[wid] += is_store * !is_stack * elapsed;

  stats->committed_stack_store_instr[wid] += is_store * is_stack;
  stats->stack_store_instr_time[wid] += is_store * is_stack * elapsed;

  stats->committed_amo_instr[wid] += is_amo;
  stats->amo_instr_time[wid] += is_amo * elapsed;

  // 3. System Instructions (Consolidated)
  bool is_system = (is_csr || is_ecall || is_fence);
  stats->committed_system_instr[wid] += is_system;
  stats->system_instr_time[wid] += is_system * elapsed;
  stats->committed_fence_instr[wid] += is_fence;
  stats->fence_instr_time[wid] += is_fence * elapsed;

  // 4. Floating Point & Custom
  stats->committed_fp_instr[wid] += is_fp;
  stats->fp_instr_time[wid] += is_fp * elapsed;

  stats->committed_custom_instr[wid] += is_custom;
  stats->custom_instr_time[wid] += is_custom * elapsed;

  core_->minstret()[wid]++;
  core_->stats()->warp_instret[wid]++;
  for (uint32_t i = 0; i < num_lanes_; ++i) {
    if (packet->tmask[i]) {
      core_->stats()->lane_instret[i]++;
    }
  }
}

#undef WITH_TRACER

LV_BINDING(simtix, Backend)
    .method("sched_init", &Backend::sched_init,
            lv::params(
                lv::param("sched_init",
                          lv::lua_type("fun(name: string): simtix.WarpSched"))),
            lv::doc("Register the scheduler factory"))
    .method("arbitrator_init", &Backend::arbitrator_init,
            lv::params(lv::param(
                "arbitrator_init",
                lv::lua_type("fun(name: string): simtix.ArbitratorIntf"))),
            lv::doc("Register the arbitrator factory"))
    .method("lsu_init", &Backend::lsu_init,
            lv::params(lv::param(
                "lsu_init", lv::lua_type("fun(name: string): simtix.Lsu"))),
            lv::doc("Register the LSU factory"))
    .property("dmem", &Backend::set_target, lv::doc("Data memory target"));

}  // namespace simtix::pipelined
