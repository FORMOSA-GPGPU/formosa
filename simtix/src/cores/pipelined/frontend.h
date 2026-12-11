/*
 * SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <liblv/common/tlm_source.h>
#include <systemc.h>
#include <tlm_core/tlm_1/tlm_req_rsp/tlm_1_interfaces/tlm_core_ifs.h>
#include <tlm_core/tlm_1/tlm_req_rsp/tlm_channels/tlm_fifo/tlm_fifo.h>
#include <tlm_core/tlm_2/tlm_generic_payload/tlm_gp.h>

#include <memory>
#include <vector>

#include "cores/pipelined/fetch_entry.h"
#include "cores/pipelined/packet.h"
#include "cores/pipelined/param.h"
#include "cores/pipelined/stats.h"
#include "cores/warp_mask.h"
#include "konata/konata.h"
#include "utils/activity.h"

namespace simtix::pipelined {

class ToFrontendIntf {
 protected:
  virtual ~ToFrontendIntf() = default;
  virtual const WarpMask &active_warps() const = 0;
  virtual Packet *AllocatePacket() = 0;
  virtual void FreePacket(Packet *packet) = 0;
  virtual konata::KonataTracer<Packet> *tracer() = 0;
  virtual Stats *stats() = 0;
  friend class Frontend;
};

class Frontend : public sc_module {
 public:
  using Target = lv::TlmSource::Target;

  sc_in<bool> clock;
  sc_vector<sc_export<tlm::tlm_get_peek_if<Packet *>>> to_backend;

  Frontend(const sc_module_name &name, const ArchParam &param,
           const Param &pipe_param, ToFrontendIntf *core)
      : sc_module(name),
        to_backend("to_backend", param.num_warps),
        num_warps_(param.num_warps),
        fetch_width_(pipe_param.fetch_width),
        decode_width_(pipe_param.decode_width),
        enable_iwis_(pipe_param.enable_iwis),
        core_(core),
        prioritized_(0),
        imem_port_("imem_port"),
        fetch_q_("fetch_q", fetch_width_ * 2),
        decode_q_("decode_q", decode_width_ * 2),
        fetch_pc_(num_warps_),
        next_pc_(num_warps_),
        starving_warps_(true, num_warps_),
        issuing_warps_(false, num_warps_),
        capacious_warps_(false, num_warps_),
        pending_flush_mask_(false, num_warps_),
        pending_flush_reason_(num_warps_, FlushReason::kUnknown),
        pending_flush_wpc_(num_warps_, 0),
        last_invalidation_reason_(num_warps_, FlushReason::kUnknown),
        last_invalidation_wpc_(num_warps_, 0),
        pending_edge_valid_(num_warps_, false),
        pending_edge_producer_id_(num_warps_, 0),
        pending_edge_target_wpc_(num_warps_, 0),
        ibuffer_("ibuffer") {
    core_->stats()->add_sub_group(&stats_);
    ibuffer_.init(param.num_warps, [this](const char *name, size_t id) {
      return new IBuffer(name, fetch_width_ * 3);
    });
    to_backend.bind(ibuffer_);

    SC_METHOD(Tick);
    sensitive << clock.pos();

    SC_METHOD(CollectReadyFetchEntries);

    SC_METHOD(UpdateFetchPC);
    sensitive << update_fetch_pc_;
    dont_initialize();

    SC_METHOD(ExecutePendingFlushes);
    sensitive << flush_event_;
    dont_initialize();

    fetch_ring_.reserve(pipe_param.num_fetch_filter_entries);
    for (uint32_t i = 0; i < pipe_param.num_fetch_filter_entries; ++i) {
      fetch_ring_.emplace_back(std::make_unique<FetchEntry>(fetch_width_));
    }

    eligible_warps_.push_back(&starving_warps_);
    // TODO: issuing warps should be prioritized in IWIS, however, fronetend
    // test indicates that if issuing warps are considiered first, it may lead
    // to huge pipeline stall when fetch width is larger than the per-subcore
    // issue width, which is 1.
    //
    // Include "issuing_warps_" only when IWIS is enabled
    if (enable_iwis_) {
      eligible_warps_.push_back(&issuing_warps_);
    }

    for (uint32_t i = 0; i < num_warps_; ++i) {
      sc_spawn_options opts;
      opts.spawn_method();
      // ok_to_put is data read event
      opts.set_sensitivity(&ibuffer_[i].ok_to_put());
      opts.dont_initialize();
      sc_spawn(sc_bind(&Frontend::OnIssue, this, i),
               sc_gen_unique_name("OnIssue"), &opts);
    }
  }

  void NoteFlush(uint32_t wid, FlushReason reason, uint64_t wpc,
                 uint64_t producer_id);

  void Flush(uint32_t wid) {
    pending_flush_mask_[wid] = 1;
    flush_event_.notify(SC_ZERO_TIME);
  }

  void SyncPC(uint32_t wid) {
    if (core_->active_warps().val()[wid]) {
      fetch_pc_[wid] = next_pc_[wid];
    } else {
      assert(0);
    }
  }

  void Redirect(uint32_t wid, uint64_t wpc) {
    if (core_->active_warps().val()[wid]) {
      Packet *packet = nullptr;
      // An apparently empty FIFO can still have a same-cycle pending write.
      if (ibuffer_[wid].nb_peek(packet) && packet->wpc == wpc) {
        return;
      }

      Restart(wid, wpc);
    }
  }

  // Fetch the warp from wpc afresh, dropping its I-Buffer. Unlike Redirect,
  // it does not wait for a next PC that may have been dropped while the warp
  // was inactive.
  void Restart(uint32_t wid, uint64_t wpc) {
    next_pc_[wid] = wpc;
    fetch_pc_[wid] = wpc;
    Flush(wid);
  }

  void set_target(lv::TlmSource::Target *target) {
    imem_port_.set_target(target);
  }

 private:
  friend class FrontendTester;

  void Tick() {
    tick_ = {};
    // Reads of the previous cycle have marked their warps by now; PCGen
    // clears the marks again.
    tick_.ibuffer_drained = issuing_warps_.or_reduce() == 1;
    Broadcast();
    Decode();
    Fetch();
    PCGen();
    RecordActivity();
  }

  void RecordActivity() {
    stats_.fetch.Record(tick_.fetch_has_work, tick_.fetch_moved);
    stats_.decode.Record(tick_.decode_has_work, tick_.decode_moved);
    stats_.ibuffer.Record(tick_.ibuffer_holds, tick_.ibuffer_drained);
  }

  void PCGen();
  void Fetch();
  void Decode();
  void Broadcast();

  void CollectReadyFetchEntries();
  void UpdateFetchPC();
  void ExecutePendingFlushes();
  void OnIssue(uint32_t wid) { issuing_warps_[wid] = 1; }
  void TryLinkRedirectTarget(uint32_t wid, Packet *consumer);

  enum class AdmitOrigin : uint8_t { kStarving, kIssuing };

  void GenerateFetchRequest(uint32_t wid, AdmitOrigin origin);

  class IBuffer : public tlm::tlm_fifo<Packet *> {
   public:
    using tlm::tlm_fifo<Packet *>::tlm_fifo;

    // Physical slots unoccupied after this delta's reads and writes; reserve
    // later fetches with it, but admit writes via nb_can_put(). Recheck on
    // SystemC upgrades: protected-state semantics can change and still build.
    int num_unoccupied() const { return size() - buffer.used(); }
  };

  // Convert (align/round) a fetch PC to the fetch group's base address.
  inline constexpr uint64_t ToFetchGroupAddress(uint64_t pc) const {
    return pc & ~(fetch_width_ * 4 - 1);
  }

  // Fetch only if the whole group fits in the I-buffer, so a warp stalled at
  // issue cannot block Broadcast for the warps behind it.
  bool FetchGroupFits(uint32_t wid) const {
    const uint64_t fg_end =
        ToFetchGroupAddress(fetch_pc_[wid]) + fetch_width_ * 4;
    const uint64_t num_unoccupied = ibuffer_[wid].num_unoccupied();
    return fg_end <= next_pc_[wid] + num_unoccupied * 4;
  }

  FetchEntry &FetchEntryAt(uint64_t ptr) const {
    return *fetch_ring_[ptr % fetch_ring_.size()];
  }

  bool IsFetchGroupInFlight(uint64_t fg_addr) const;

  const uint32_t num_warps_;
  const uint32_t fetch_width_;
  const uint32_t decode_width_;
  const bool enable_iwis_;
  ToFrontendIntf *const core_;

  // Fetch ring: the in-flight fetch groups in allocation order, with
  // retire <= deliver <= send <= alloc. The pointers count up and never wrap.
  //   [send, alloc)     not sent to imem yet
  //   [deliver, alloc)  not in fetch_q_ yet
  //   [retire, alloc)   first word not broadcast yet: the IWIS fetch filter
  std::vector<std::unique_ptr<FetchEntry>> fetch_ring_;
  uint64_t alloc_ptr_ = 0;
  uint64_t send_ptr_ = 0;
  uint64_t deliver_ptr_ = 0;
  uint64_t retire_ptr_ = 0;
  lv::TlmSource imem_port_;

  // Pipelined registers
  sc_fifo<Packet *> fetch_q_;
  tlm::tlm_fifo<Packet *> decode_q_;

  // IWIS fetch PC arbitration
  uint32_t prioritized_;
  std::vector<uint64_t> fetch_pc_;
  std::vector<uint64_t> next_pc_;

  // This class is used to notify the UpdateFetchPC process with two arguments:
  // wid and fg_addr.
  class {
   public:
    void notify(uint32_t wid, uint64_t fg_addr) {
      wid_ = wid;
      fg_addr_ = fg_addr;
      default_event_.notify(SC_ZERO_TIME);
    }
    operator sc_event &() { return default_event_; }

    uint32_t wid() const { return wid_; }
    uint64_t fg_addr() const { return fg_addr_; }

   private:
    uint32_t wid_;
    uint64_t fg_addr_;
    sc_event default_event_;
  } update_fetch_pc_;

  sc_bv_base starving_warps_;
  sc_bv_base issuing_warps_;
  sc_bv_base capacious_warps_;
  std::vector<sc_bv_base *> eligible_warps_;

  // This sc_event + sc_bv_base is used to flush the ibuffer in the next delta
  // cycle
  sc_event flush_event_;
  sc_bv_base pending_flush_mask_;
  std::vector<FlushReason> pending_flush_reason_;
  std::vector<uint64_t> pending_flush_wpc_;
  std::vector<FlushReason> last_invalidation_reason_;
  std::vector<uint64_t> last_invalidation_wpc_;

  std::vector<bool> pending_edge_valid_;
  std::vector<uint64_t> pending_edge_producer_id_;
  std::vector<uint64_t> pending_edge_target_wpc_;

  sc_vector<IBuffer> ibuffer_;

  // What each stage saw and did in the current tick.
  struct TickActivity {
    bool fetch_has_work = false;
    bool fetch_moved = false;
    bool decode_has_work = false;
    bool decode_moved = false;
    bool ibuffer_holds = false;
    bool ibuffer_drained = false;
  } tick_;

  struct Stats : lv::stats::Group {
    Stats()
        : Group("frontend"),
          activity("activity"),
          fetch("fetch"),
          decode("decode"),
          ibuffer("ibuffer"),
          LV_STAT(ibuffer_occupancy_sum,
                  "Sum over cycles of the instructions held in the I-buffers "
                  "of active warps"),
          LV_STAT(ibuffer_warp_cycles,
                  "Sum over cycles of the active warps whose I-buffers were "
                  "counted") {
      for (auto *stage : {&fetch, &decode, &ibuffer}) {
        activity.add_sub_group(stage);
      }
      add_sub_group(&activity);
    }
    // Fetch covers PC generation through the fetched group's arrival, so it
    // is blocked while waiting for instruction memory. The I-buffers are busy
    // when an instruction left one of them, blocked while they hold
    // instructions and none left, and idle when every one is empty.
    lv::stats::Group activity;
    Activity fetch;
    Activity decode;
    Activity ibuffer;
    Metric ibuffer_occupancy_sum;
    Metric ibuffer_warp_cycles;
  } stats_;
};

}  // namespace simtix::pipelined
