// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
// SPDX-License-Identifier: Apache-2.0

#include <liblv/binding.h>
#include <liblv/common/tlm_sink.h>
#include <liblv/log.h>
#include <systemc.h>

#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string_view>

#include "cores/pipelined/arbitrator/simple.h"
#include "cores/pipelined/lsu/coalescing_outstanding.h"
#include "cores/pipelined/lsu/simple.h"
#include "cores/pipelined/pipelined_core.h"
#include "cores/sched/lrr.h"
#include "tlm_extensions/write_ack.h"

namespace {

using ilha::WarpCtrlCommand;
using namespace simtix::pipelined;  // NOLINT

simtix::ArchParam Arch() {
  simtix::ArchParam arch;
  arch.num_warps = 2;
  arch.num_lanes = 1;
  return arch;
}

Param Pipeline(bool ghost) {
  Param param;
  param.num_subcores = 1;
  param.enable_ghost_scheduler = ghost;
  return param;
}

class AbortTest : public sc_module {
 public:
  AbortTest(const sc_module_name &name, bool ghost, bool coalescing)
      : sc_module(name),
        clock_("clock", sc_time(1, SC_NS)),
        imem_("imem"),
        dmem_("dmem"),
        core_("core", Arch(), Pipeline(ghost)) {
    core_.clock.bind(clock_);
    core_.set_imem(&imem_.port);
    lua_.set_function("scheduler", []() -> std::shared_ptr<simtix::WarpSched> {
      return std::make_shared<simtix::Lrr>(Arch().num_warps);
    });
    lua_.set_function("lsu",
                      [coalescing](const char *name) -> std::shared_ptr<Lsu> {
                        if (coalescing) {
                          return std::make_shared<CoalescingOutstandingLsu>(
                              name, Arch(), CoalescingOutstandingLsu::Param{});
                        }
                        return std::make_shared<SimpleLsu>(name, Arch());
                      });
    lua_.set_function("arbitrator",
                      [](const char *name) -> std::shared_ptr<ArbitratorIntf> {
                        return std::make_shared<SimpleArbitrator>(name, Arch());
                      });
    auto *backend = core_.subcores().value()[0];
    backend->sched_init(lua_["scheduler"]);
    backend->lsu_init(lua_["lsu"]);
    backend->arbitrator_init(lua_["arbitrator"]);
    backend->set_target(&dmem_.port);
    SC_THREAD(ServeInstructions);
    SC_THREAD(ServeData);
    SC_THREAD(Run);
    SC_METHOD(CheckStates);
    sensitive << core_.idle_mask_changed_event()
              << core_.active_mask_changed_event()
              << core_.barrier_mask_changed_event()
              << core_.exception_mask_changed_event();
  }

  bool failed() const { return failed_; }

 private:
  static constexpr uint64_t kLoadPC = 0x100;
  static constexpr uint64_t kExitPC = 0x200;
  static constexpr uint64_t kBarrierPC = 0x300;
  static constexpr uint64_t kHintsPC = 0x400;
  static constexpr uint64_t kStorePC = 0x500;
  static constexpr uint64_t kStoreTrapPC = 0x600;
  static constexpr uint64_t kStoreLoopPC = 0x700;

  void CheckStates() {
    for (unsigned wid = 0; wid < Arch().num_warps; ++wid) {
      const unsigned states = core_.idle_mask()[wid].to_bool() +
                              core_.active_mask()[wid].to_bool() +
                              core_.barrier_mask()[wid].to_bool() +
                              core_.exception_mask()[wid].to_bool();
      Check(states == 1, "warp state must remain one-hot I/A/B/E");
    }
  }

  void Check(bool condition, const char *message) {
    if (!condition) {
      failed_ = true;
      std::cerr << sc_time_stamp() << ": " << message << '\n';
    }
  }

  void Step(unsigned cycles) {
    for (unsigned i = 0; i < cycles; ++i) wait(clock_.posedge_event());
  }

  template <typename Predicate>
  bool Until(Predicate predicate) {
    for (unsigned i = 0; i < 200; ++i) {
      if (predicate()) return true;
      Step(1);
    }
    return predicate();
  }

  static sc_bv_base Mask(unsigned wid) {
    sc_bv_base mask(false, Arch().num_warps);
    mask[wid] = 1;
    return mask;
  }

  void ServeInstructions() {
    while (true) {
      auto *trans = imem_.req_port->read();
      for (unsigned i = 0; i < trans->get_data_length(); ++i) {
        const auto addr = trans->get_address() + i;
        const auto pc = addr & ~uint64_t{3};
        uint32_t word = 0x00000013;                // nop
        if (pc == kLoadPC) word = 0x00003083;      // ld x1, 0(x0)
        if (pc == kLoadPC + 4) word = 0xffffffff;  // illegal
        if (pc == kExitPC) word = 0x00000073;      // ecall
        if (pc == kBarrierPC) word = 0x0000102b;   // fsa.bar 0, 0
        // NTL.P1, NTL.PALL, NTL.S1 and NTL.ALL, followed by ECALL.
        if (pc >= kHintsPC && pc < kHintsPC + 16) {
          word = 0x00200033 + ((pc - kHintsPC) / 4 << 20);
        }
        if (pc == kHintsPC + 16) word = 0x00000073;
        // Each store program starts with sw x0, 0(x0).
        if (pc == kStorePC || pc == kStoreTrapPC || pc == kStoreLoopPC) {
          word = 0x00002023;
        }
        if (pc == kStorePC + 4) word = 0x04002023;      // sw x0, 64(x0)
        if (pc == kStorePC + 8) word = 0x00000073;      // ecall
        if (pc == kStoreTrapPC + 4) word = 0xffffffff;  // illegal
        if (pc == kStoreLoopPC + 4) word = 0x0000006f;  // j .
        trans->get_data_ptr()[i] = word >> (8 * (addr % 4));
      }
      trans->set_response_status(tlm::TLM_OK_RESPONSE);
      imem_.resp_port->write(trans);
    }
  }

  // Withholds loads; answers stores early, as a write-through cache would.
  void ServeData() {
    while (true) {
      auto *trans = dmem_.req_port->read();
      if (trans->is_read()) {
        Check(pending_ == nullptr, "expected one outstanding load");
        pending_ = trans;
        continue;
      }
      ++stores_;
      if (hold_stores_) {
        held_store_ = trans;
      } else {
        RespondAckPending(trans);
      }
    }
  }

  void RespondAckPending(tlm::tlm_generic_payload *trans) {
    auto *ext = trans->get_extension<simtix::WriteAckExtension>();
    Check(ext != nullptr && ext->tag == 0, "store must ask for its write ack");
    if (ext != nullptr) ext->ack_pending = true;
    trans->set_response_status(tlm::TLM_OK_RESPONSE);
    dmem_.resp_port->write(trans);
  }

  void AckWrite() {
    const bool put = core_.write_ack()->nb_put(0);
    Check(put, "write-ack channel rejected an ack");
  }

  bool UntilIdle() {
    return Until([this] {
      return core_.idle_mask()[0].to_bool();
    });
  }

  bool UntilTrapped() {
    return Until([this] {
      return core_.exception_mask()[0].to_bool();
    });
  }

  // A warp leaves A only after memory performs its writes. Warp 0 starts in
  // E and each case leaves it there or idle.
  void TestWriteAcks() {
    core_.warp_cmd->put(WarpCtrlCommand::Release(Mask(0)));
    Check(UntilIdle(), "warp 0 did not release");

    core_.warp_cmd->put(WarpCtrlCommand::Activate(Mask(0), kStorePC, 0, 0));
    Check(Until([this] {
            return stores_ == 2;
          }),
          "stores did not issue");
    Step(32);
    Check(!core_.exception_mask()[0].to_bool(),
          "ECALL published before memory performed its writes");
    AckWrite();
    Step(32);
    Check(!core_.exception_mask()[0].to_bool(),
          "ECALL published while one write ack was still pending");
    AckWrite();
    Check(UntilTrapped() && core_.warp_ctrl()->mcause()[0] == 11,
          "ECALL not published once its writes were performed");

    core_.warp_cmd->put(WarpCtrlCommand::Release(Mask(0)));
    Check(UntilIdle(), "warp 0 did not release");
    core_.warp_cmd->put(WarpCtrlCommand::Activate(Mask(0), kStoreTrapPC, 0, 0));
    Check(Until([this] {
            return stores_ == 3;
          }),
          "trap store did not issue");
    Step(32);
    Check(!core_.exception_mask()[0].to_bool(),
          "trap published before memory performed its write");
    AckWrite();
    Check(UntilTrapped(), "trap not published once its write was performed");

    // A write ack may overtake the response that announced it.
    core_.warp_cmd->put(WarpCtrlCommand::Release(Mask(0)));
    Check(UntilIdle(), "warp 0 did not release");
    hold_stores_ = true;
    core_.warp_cmd->put(WarpCtrlCommand::Activate(Mask(0), kStoreTrapPC, 0, 0));
    Check(Until([this] {
            return held_store_ != nullptr;
          }),
          "held store did not issue");
    AckWrite();
    Step(8);
    RespondAckPending(held_store_);
    held_store_ = nullptr;
    hold_stores_ = false;
    Check(UntilTrapped(),
          "trap not published when the write ack preceded the response");

    core_.warp_cmd->put(WarpCtrlCommand::Release(Mask(0)));
    Check(UntilIdle(), "warp 0 did not release");
    core_.warp_cmd->put(WarpCtrlCommand::Activate(Mask(0), kStoreLoopPC, 0, 0));
    Check(Until([this] {
            return stores_ == 5;
          }),
          "loop store did not issue");
    core_.warp_cmd->put(WarpCtrlCommand::Abort(Mask(0)));
    Step(32);
    Check(!core_.idle_mask()[0].to_bool(),
          "aborted warp became idle with a write ack still pending");
    AckWrite();
    Check(UntilIdle(),
          "aborted warp did not become idle once its write was performed");
  }

  // An ack to a drained warp has no write to match. It must be reported at
  // once, before a write of the warp ID's next use can cancel it. Calls the
  // backend directly so the test can catch the fatal error.
  void TestExcessWriteAck() {
    Check(core_.idle_mask()[0].to_bool(), "warp 0 must be idle");
    bool threw = false;
    try {
      core_.subcores().value()[0]->ReceiveWriteAck(0);
    } catch (const lv::fatal_error &) {
      threw = true;
    }
    Check(threw, "excess write ack to a drained warp was not reported");
  }

  void Run() {
    core_.warp_cmd->put(WarpCtrlCommand::Activate(Mask(0), kLoadPC, 0, 0));
    Check(core_.active_mask()[0].to_bool(),
          "Activate returned before applying its control effects");
    if (!Until([this] {
          return pending_ != nullptr;
        })) {
      Check(false, "load did not reach memory");
      sc_stop();
      return;
    }
    // Let the illegal instruction reach the backend, its exception pending
    // behind the withheld load.
    Step(32);
    Check(core_.active_mask()[0].to_bool(), "load must keep warp 0 active");
    core_.warp_cmd->put(WarpCtrlCommand::Abort(Mask(0)));
    Step(4);
    Check(core_.active_mask()[0].to_bool(),
          "aborting warp must retain A until draining completes");
    Check(!core_.idle_mask()[0].to_bool(),
          "aborted warp became idle before its memory response drained");

    // A different warp's command must not wait for warp 0 to drain.
    core_.warp_cmd->put(WarpCtrlCommand::Activate(Mask(1), kExitPC, 0, 0));
    if (!Until([this] {
          return core_.exception_mask()[1].to_bool();
        })) {
      Check(false, "unrelated warp command stalled behind the aborted warp");
      sc_stop();
      return;
    }
    Check(core_.warp_ctrl()->mcause()[1] == 11,
          "unrelated warp must complete by ecall");
    Check(!core_.idle_mask()[0].to_bool(),
          "aborted warp became idle while its load was still withheld");

    std::memset(pending_->get_data_ptr(), 0, pending_->get_data_length());
    pending_->set_response_status(tlm::TLM_OK_RESPONSE);
    dmem_.resp_port->write(pending_);
    pending_ = nullptr;
    Check(Until([this] {
            return core_.idle_mask()[0].to_bool();
          }),
          "aborted warp did not become idle after draining");
    Check(!core_.exception_mask()[0].to_bool(),
          "aborted warp published its old pending exception");
    core_.warp_cmd->put(WarpCtrlCommand::Release(Mask(1)));
    Check(Until([this] {
            return core_.idle_mask()[1].to_bool();
          }),
          "released warp did not become idle");
    core_.warp_cmd->put(WarpCtrlCommand::Activate(Mask(1), kBarrierPC, 0, 0));
    Check(Until([this] {
            return core_.barrier_mask()[1].to_bool();
          }),
          "warp did not reach barrier");
    core_.warp_cmd->put(WarpCtrlCommand::Abort(Mask(1)));
    Check(Until([this] {
            return core_.idle_mask()[1].to_bool();
          }),
          "barrier warp did not become idle after abort");
    core_.warp_cmd->put(WarpCtrlCommand::Activate(Mask(1), kExitPC, 0, 0));
    Check(Until([this] {
            return core_.exception_mask()[1].to_bool();
          }),
          "warp did not reach exception");
    // Abort a warp that is already in E.
    core_.warp_cmd->put(WarpCtrlCommand::Abort(Mask(1)));
    Check(core_.exception_mask()[1].to_bool(),
          "Abort must leave an already trapped warp for Release");
    core_.warp_cmd->put(WarpCtrlCommand::Release(Mask(1)));
    Check(Until([this] {
            return core_.idle_mask()[1].to_bool();
          }),
          "exception warp did not become idle after abort");
    core_.warp_cmd->put(WarpCtrlCommand::Activate(Mask(0), kExitPC, 0, 0));
    Check(Until([this] {
            return core_.exception_mask()[0].to_bool();
          }),
          "drained warp could not be reused");
    Check(core_.warp_ctrl()->mcause()[0] == 11,
          "reused warp inherited an old exception");
    // No-effect instructions must retire too: otherwise ECALL cannot drain,
    // and releasing/restarting the same warp cannot complete.
    for (unsigned repeat = 0; repeat < 2; ++repeat) {
      core_.warp_cmd->put(WarpCtrlCommand::Release(Mask(0)));
      Check(Until([this] {
              return core_.idle_mask()[0].to_bool();
            }),
            "hint warp did not release");
      core_.warp_cmd->put(WarpCtrlCommand::Activate(Mask(0), kHintsPC, 0, 0));
      if (!Until([this] {
            return core_.exception_mask()[0].to_bool();
          })) {
        Check(false, "no-effect instructions prevented ECALL from draining");
        sc_stop();
        return;
      }
      Check(core_.warp_ctrl()->mcause()[0] == 11 &&
                core_.warp_ctrl()->mepc()[0] == kHintsPC + 16,
            "hint program must complete at its final ECALL");
    }
    TestWriteAcks();
    TestExcessWriteAck();
    sc_stop();
  }

  sol::state lua_;
  sc_clock clock_;
  lv::TlmSink imem_;
  lv::TlmSink dmem_;
  PipelinedCore core_;
  tlm::tlm_generic_payload *pending_ = nullptr;
  tlm::tlm_generic_payload *held_store_ = nullptr;
  unsigned stores_ = 0;
  bool hold_stores_ = false;
  bool failed_ = false;
};

}  // namespace

int sc_main(int argc, char *argv[]) {
  bool ghost = false;
  bool coalescing = false;
  for (int i = 1; i < argc; ++i) {
    ghost |= std::string_view(argv[i]) == "ghost";
    coalescing |= std::string_view(argv[i]) == "coalescing";
  }
  AbortTest test("test", ghost, coalescing);
  sc_start();
  return test.failed() ? 1 : 0;
}
