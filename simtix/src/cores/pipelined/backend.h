/*
 * SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <systemc.h>
#include <tlm_core/tlm_1/tlm_req_rsp/tlm_1_interfaces/tlm_core_ifs.h>
#include <tlm_core/tlm_1/tlm_req_rsp/tlm_channels/tlm_fifo/tlm_fifo.h>

#include <cassert>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "cores/pipelined/arbitrator/base.h"
#include "cores/pipelined/lsu/base.h"
#include "cores/pipelined/packet.h"
#include "cores/pipelined/param.h"
#include "cores/pipelined/scoreboard.h"
#include "cores/pipelined/stats.h"
#include "cores/sched/sched.h"
#include "cores/thread_stack_pool.h"
#include "cores/warp_lane_state.h"
#include "cores/warp_mask.h"
#include "konata/konata.h"
#include "utils/activity.h"
#include "utils/delay_queue.h"

namespace simtix::pipelined {

class ToBackendIntf : public ToArbitratorIntf {
 public:
  virtual ~ToBackendIntf() = default;
  virtual const WarpMask &active_warps() const = 0;
  virtual void NotifyBarrier(uint32_t wid, uint64_t wpc) = 0;
  virtual void NotifyEcall(uint32_t wid, uint64_t wpc) = 0;
  virtual void NotifyException(uint32_t wid, uint64_t wpc, uint64_t cause,
                               uint64_t tval) = 0;
  virtual void NotifyAborted(uint32_t wid) = 0;
  virtual void NoteFlush(uint32_t wid, FlushReason reason, uint64_t wpc,
                         uint64_t producer_id) = 0;
  // At X2 the ID matches the pending instruction, even if memory operations
  // or writeback remain. A resumed barrier releases the hold without an ID.
  virtual void NotifyControlResolved(uint32_t wid,
                                     std::optional<uint64_t> unique_id) = 0;
  virtual void RequestSchedulerFlush(uint32_t wid) = 0;
  virtual void CaptureThreadMask(Packet *packet) = 0;
  virtual void Redirect(uint32_t wid, uint64_t wpc) = 0;
  virtual void FreePacket(Packet *packet) = 0;
  virtual konata::KonataTracer<Packet> *tracer() = 0;
  virtual Stats *stats() = 0;

  // CSRs
  virtual std::vector<uint64_t> &ptpc() = 0;
  virtual std::vector<uint8_t> &ptpri() = 0;
  virtual std::vector<uint8_t> &ptfrm() = 0;
  virtual std::vector<uint8_t> &ptfflags() = 0;
  virtual std::vector<uint64_t> &ptlocalid() = 0;
  virtual std::vector<uint32_t> &cwid() = 0;
  virtual std::vector<uint64_t> &mepc() = 0;
  virtual std::vector<uint64_t> &mcause() = 0;
  virtual std::vector<uint64_t> &mtval() = 0;
  virtual std::vector<uint64_t> &mscratch() = 0;
  virtual std::vector<uint64_t> &minstret() = 0;
  virtual std::vector<uint64_t> &xsgsize() = 0;
  virtual std::vector<uint64_t> &xgroupid() = 0;
  virtual std::vector<uint64_t> &xlocalsize() = 0;
  virtual std::vector<uint64_t> &xglobaloffset() = 0;
  virtual uint64_t mcycle() const = 0;
};

class Backend : public sc_module {
 public:
  sc_in<bool> SC_NAMED(clock);
  sc_vector<sc_port<tlm::tlm_get_peek_if<Packet *>>> SC_NAMED(from_frontend);

  Backend(const sc_module_name &name, const ArchParam &p, const Param &pp,
          const uint32_t subcore_id, ToBackendIntf *core)
      : sc_module(name),
        from_frontend("from_frontend", p.num_warps / pp.num_subcores),
        num_warps_(p.num_warps),
        num_local_warps_(p.num_warps / pp.num_subcores),
        num_lanes_(p.num_lanes),
        num_subcores_(pp.num_subcores),
        subcore_id_(subcore_id),
        core_(core),
        thread_stack_pool_(p.thread_stack_pool),
        ready_warps_(false, p.num_warps),
        issue_suppressed_warps_(false, p.num_warps),
        max_inflight_mem_override_(pp.max_inflight_mem),
        scoreboard_(num_local_warps_, pp.num_subcores),
        inflight_counter_(num_local_warps_),
        lane_state_(num_local_warps_, p.num_lanes),
        pending_ecall_wpc_(num_local_warps_),
        pending_barrier_wpc_(num_local_warps_),
        pending_exceptions_(num_local_warps_),
        pending_aborts_(false, num_local_warps_),
        pending_write_acks_(num_local_warps_),
        alu_delay_q_("alu_delay_q_", pp.alu_latency, 1,
                     BatchesPerInstruction("alu", pp.alu_parallel_width)),
        mdu_delay_q_("mdu_delay_q_", pp.mdu_latency, 1,
                     BatchesPerInstruction("mdu", pp.mdu_parallel_width)),
        fpu_delay_q_("fpu_delay_q_", pp.fpu_latency, 1,
                     BatchesPerInstruction("fpu", pp.fpu_parallel_width)),
        stats_(name) {
    internal::ValidateThreadStackPoolLayout(thread_stack_pool_,
                                            uint64_t{num_warps_} * num_lanes_);
    SC_METHOD(Tick);
    sensitive << clock.pos();
  }

  using Target = lv::TlmSource::Target;
  void set_target(Target *target) {
    target_ = target;
    if (lsu_) {
      lsu_->set_target(target);
    }
  }

  void arbitrator_init(sol::function arbitrator_init) {
    arbitrator_init_ = std::move(arbitrator_init);
  }

  void lsu_init(sol::function lsu_init) { lsu_init_ = std::move(lsu_init); }

  void sched_init(sol::function sched_init) {
    sched_init_ = std::move(sched_init);
  }

  void before_end_of_elaboration() override {
    arbitrator_ =
        arbitrator_init_("arbitrator").get<std::shared_ptr<ArbitratorIntf>>();
    arbitrator_init_ = sol::lua_nil;
    arbitrator_->set_core(core_);
    arbitrator_->clock.bind(clock);
    arbitrator_->operand_collect_req.bind(collect_q_);
    arbitrator_->operand_collect_resp.bind(execute1_q_);
    arbitrator_->writeback_req.bind(writeback_q_);
    arbitrator_->writeback_resp.bind(retire_q_);
    if (arbitrator_->stats()) {
      stats_.add_sub_group(arbitrator_->stats());
    }

    lsu_ = lsu_init_("lsu").get<std::shared_ptr<Lsu>>();
    lsu_init_ = sol::lua_nil;
    lsu_->clock.bind(clock);
    lsu_->lsu_req.bind(lsu_req_q_);
    lsu_->lsu_resp.bind(lsu_resp_q_);
    // tlm_fifo::size() is negative for an unbounded FIFO.
    assert(lsu_req_q_.size() > 0);
    scoreboard_.set_max_inflight_mem(max_inflight_mem_override_.value_or(
        lsu_->instruction_capacity() + lsu_req_q_.size()));
    if (lsu_->stats()) {
      stats_.add_sub_group(lsu_->stats());
    }
    if (target_) {
      lsu_->set_target(target_);
    }

    alu_delay_q_.clock.bind(clock);
    alu_delay_q_.req_q.bind(alu_req_q_);
    alu_delay_q_.resp_q.bind(alu_resp_q_);

    mdu_delay_q_.clock.bind(clock);
    mdu_delay_q_.req_q.bind(mdu_req_q_);
    mdu_delay_q_.resp_q.bind(mdu_resp_q_);

    fpu_delay_q_.clock.bind(clock);
    fpu_delay_q_.req_q.bind(fpu_req_q_);
    fpu_delay_q_.resp_q.bind(fpu_resp_q_);

    sched_ = sched_init_("sched").get<std::shared_ptr<WarpSched>>();
    sched_init_ = sol::lua_nil;

    core_->stats()->add_sub_group(&stats_);
  }

  Scoreboard *scoreboard() { return &scoreboard_; }

  void ResetLaneState(uint32_t wid) { lane_state_.Reset(get_local_wid(wid)); }

  // Releases the warp's lanes waiting at the barrier and redirects fetch to the
  // PC arbitrated among its runnable lanes.
  void ResumeFromBarrier(uint32_t wid);

  bool LaneRunnable(uint32_t wid, uint32_t lane) const {
    return lane_state_.LaneRunnable(get_local_wid(wid), lane);
  }

  // Reports the aborted warp through NotifyAborted once the instructions it
  // issued have retired and their writes are performed, dropping any trap
  // they raised.
  void Abort(uint32_t wid) { pending_aborts_[get_local_wid(wid)] = 1; }

  // Called by the core once memory performs a write of `wid` that the cache
  // answered early.
  void ReceiveWriteAck(uint32_t wid) {
    const uint32_t local_wid = get_local_wid(wid);
    --pending_write_acks_[local_wid];
    CheckWriteAckBalance(local_wid);
  }

 private:
  // The full warp occupies the unit, including masked-off lanes.
  uint64_t BatchesPerInstruction(const char *unit,
                                 std::optional<uint32_t> parallel_width) const {
    const uint64_t width = parallel_width.value_or(num_lanes_);
    if (width == 0) {
      LV_FATAL("{}: {}_parallel_width must be positive.", name(), unit);
    }
    return (num_lanes_ + width - 1) / width;
  }

  void Tick() {
    issue_suppressed_warps_ = 0;
    tick_ = {};
    ObserveOperandCollect();
    ProcessPendingAborts();
    ProcessPendingExceptions();
    ProcessWarpStates();
    KonataRetire();
    Retire();
    Writeback();
    Execute2();
    Execute1();
    Issue();
    RecordActivity();
  }

  void Issue();
  void Execute1();
  void Execute2();
  void Writeback();
  void Retire();
  void ProcessWarpStates();
  void ProcessPendingAborts();
  void ProcessPendingExceptions();
  void KonataRetire();
  bool WritesPerformed(uint32_t local_wid) const;
  void CheckWriteAckBalance(uint32_t local_wid) const;

  // The operand collector is a replaceable module, so its activity is derived
  // from the packets entering and leaving it rather than from its internals.
  void ObserveOperandCollect();
  void RecordActivity();
  bool PutToFunctionUnit(uint32_t fuid, tlm::tlm_fifo<Packet *> *req_q,
                         Packet *packet);

  void UpdateReadyWarps();
  void UpdatePC(Packet *packet);
  uint64_t ArbitratePC(uint32_t wid);
  void ExecuteCsrOp(Packet *packet);
  void UpdateFflags(Packet *packet);
  void UpdatePri(Packet *packet);
  void FlushPacket(Packet *packet, FlushReason reason);
  void RetirePacket(Packet *packet);

  uint32_t get_local_wid(uint32_t wid) const { return wid / num_subcores_; }
  uint32_t get_wid(uint32_t local_wid) const {
    return local_wid * num_subcores_ + subcore_id_;
  }

  const uint32_t num_warps_;
  const uint32_t num_local_warps_;
  const uint32_t num_lanes_;
  const uint32_t num_subcores_;
  const uint32_t subcore_id_;
  ToBackendIntf *const core_;
  const ThreadStackPoolLayout thread_stack_pool_;

  sc_bv_base ready_warps_;

  tlm::tlm_fifo<Packet *> SC_NAMED(collect_q_, 2);
  tlm::tlm_fifo<Packet *> SC_NAMED(execute1_q_, 2);
  tlm::tlm_fifo<Packet *> SC_NAMED(execute2_q_, 2);
  tlm::tlm_fifo<Packet *> SC_NAMED(writeback_q_, 2);
  tlm::tlm_fifo<Packet *> SC_NAMED(retire_q_, 2);

  DelayQueue<Packet *> alu_delay_q_;
  DelayQueue<Packet *> mdu_delay_q_;
  DelayQueue<Packet *> fpu_delay_q_;
  tlm::tlm_fifo<Packet *> SC_NAMED(alu_req_q_, 2);
  tlm::tlm_fifo<Packet *> SC_NAMED(alu_resp_q_, 2);
  tlm::tlm_fifo<Packet *> SC_NAMED(mdu_req_q_, 2);
  tlm::tlm_fifo<Packet *> SC_NAMED(mdu_resp_q_, 2);
  tlm::tlm_fifo<Packet *> SC_NAMED(fpu_req_q_, 2);
  tlm::tlm_fifo<Packet *> SC_NAMED(fpu_resp_q_, 2);

  tlm::tlm_fifo<Packet *> SC_NAMED(lsu_req_q_, 2);
  tlm::tlm_fifo<Packet *> SC_NAMED(lsu_resp_q_, 2);

  // Function units for writeback arbitration
  enum FunctionUnit : uint32_t { kAlu, kMdu, kFpu, kLsu, kNumFunctionUnits };
  uint32_t prioritized_fu_ = 0;
  std::vector<tlm::tlm_fifo<Packet *> *> fus_{&alu_resp_q_, &mdu_resp_q_,
                                              &fpu_resp_q_, &lsu_resp_q_};

  const std::optional<size_t> max_inflight_mem_override_;

  // What each stage saw and did in the current tick; see RecordActivity.
  struct TickActivity {
    bool issue_has_work = false;
    bool issued = false;
    bool collect_had_work = false;
    bool collected = false;
    bool execute1_has_work = false;
    bool execute1_moved = false;
    bool execute2_has_work = false;
    bool execute2_moved = false;
    bool fu_had_work[kNumFunctionUnits] = {};
    bool fu_result_ready[kNumFunctionUnits] = {};
    bool fu_result_taken[kNumFunctionUnits] = {};
    bool writeback_moved = false;
  } tick_;
  // Packets issued but not yet delivered to Execute1, and Execute1 queue
  // occupancy after this tick's read, to detect the collector's deliveries.
  uint32_t collect_in_flight_ = 0;
  int execute1_q_used_ = 0;
  // Packets inside each function unit.
  uint32_t fu_in_flight_[kNumFunctionUnits] = {};

  Scoreboard scoreboard_;
  std::shared_ptr<WarpSched> sched_;
  std::shared_ptr<ArbitratorIntf> arbitrator_;
  std::shared_ptr<Lsu> lsu_;

  sol::function arbitrator_init_;
  sol::function lsu_init_;
  sol::function sched_init_;
  Target *target_ = nullptr;

  struct PendingException {
    bool valid = false;
    uint64_t wpc = 0;
    uint64_t cause = 0;
    uint64_t tval = 0;
  };

  std::vector<uint32_t> inflight_counter_;
  WarpLaneState lane_state_;
  std::vector<uint64_t> pending_ecall_wpc_;
  std::vector<uint64_t> pending_barrier_wpc_;

  // Deferred non-ECALL trap state for each warp.
  std::vector<PendingException> pending_exceptions_;
  // Aborted warps whose issued instructions have not all retired yet.
  sc_bv_base pending_aborts_;
  // Write acks each warp still awaits: retired instructions add theirs and
  // the core subtracts each arriving ack. Signed because an ack may arrive
  // before its instruction retires.
  std::vector<int64_t> pending_write_acks_;

  struct RetireEntry {
    bool is_flush = false;
    FlushReason flush_reason = FlushReason::kUnknown;
    Packet *packet = nullptr;
  };
  std::vector<RetireEntry> retire_pool_;
  sc_bv_base issue_suppressed_warps_;

  struct Stats : lv::stats::Group {
    explicit Stats(const char *name)
        : Group(name),
          activity("activity"),
          issue("issue"),
          collect("collect"),
          execute1("execute1"),
          execute2("execute2"),
          alu("alu"),
          mdu("mdu"),
          fpu("fpu"),
          writeback("writeback") {
      for (auto *stage : {&issue, &collect, &execute1, &execute2, &alu, &mdu,
                          &fpu, &writeback}) {
        activity.add_sub_group(stage);
      }
      add_sub_group(&activity);
    }
    // Per-stage activity. A function unit computing a result is busy; it is
    // blocked only while a finished result waits for writeback. The LSU
    // reports its own activity.
    lv::stats::Group activity;
    Activity issue;
    Activity collect;
    Activity execute1;
    Activity execute2;
    Activity alu;
    Activity mdu;
    Activity fpu;
    Activity writeback;
  } mutable stats_;
};
}  // namespace simtix::pipelined
