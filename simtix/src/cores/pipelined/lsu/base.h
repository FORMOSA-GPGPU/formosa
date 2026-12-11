/*
 * SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <liblv/common/ip_extension.h>
#include <liblv/common/tlm_source.h>
#include <liblv/mm/static.h>
#include <liblv/statistics.h>
#include <systemc.h>
#include <tlm_core/tlm_1/tlm_req_rsp/tlm_channels/tlm_fifo/tlm_fifo.h>

#include <cassert>
#include <memory>
#include <sol/forward.hpp>
#include <vector>

#include "cores/pipelined/packet.h"
#include "tlm_extensions/atomic_extension.h"
#include "tlm_extensions/write_ack.h"
#include "utils/activity.h"

namespace simtix::pipelined {

class Lsu : public sc_module {
 public:
  using Target = lv::TlmSource::Target;

  sc_in<bool> SC_NAMED(clock);
  sc_port<tlm::tlm_fifo_get_if<Packet *>> SC_NAMED(lsu_req);
  sc_port<tlm::tlm_fifo_put_if<Packet *>> SC_NAMED(lsu_resp);

  explicit Lsu(const sc_module_name &name);
  virtual ~Lsu() = default;
  // Maximum resident warp instructions, independent of lane transactions.
  virtual size_t instruction_capacity() const = 0;
  virtual lv::stats::Group *stats() const { return &stats_; }

  // Lua bindings
  void set_target(lv::TlmSource::Target *target) {
    dmem_port_.set_target(target);
  }

 protected:
  // Tags a store with its warp ID so the cache can report its write ack.
  static void RequestWriteAck(tlm::tlm_generic_payload &trans,
                              WriteAckExtension &ext, uint32_t wid);
  // Counts on `packet` each response whose write ack is still pending.
  static void CountPendingWriteAck(const tlm::tlm_generic_payload &resp,
                                   Packet &packet);
  static void SetupAtomicExtensions(
      const Packet &packet, std::vector<std::unique_ptr<AtomicExtension>> &exts,
      std::vector<tlm::tlm_generic_payload> &trans, AtomicExtension::Op op);
  static void ClearAtomicExtensions(
      std::vector<tlm::tlm_generic_payload> &trans);
  // Implementations move packets and memory transactions through these, so
  // every LSU reports its activity the same way.
  Packet *AcceptRequest() {
    Packet *packet = lsu_req->get();
    ++in_flight_packets_;
    progressed_ = true;
    return packet;
  }
  void CompleteRequest(Packet *packet) {
    lsu_resp->put(packet);
    --in_flight_packets_;
    progressed_ = true;
  }
  void SendMemRequest(tlm::tlm_generic_payload *trans) {
    dmem_port_.req_port->write(trans);
    progressed_ = true;
  }
  tlm::tlm_generic_payload *ReceiveMemResponse() {
    auto *resp = dmem_port_.resp_port->read();
    progressed_ = true;
    return resp;
  }

  // Called once per cycle, after the activity, for per-cycle statistics.
  virtual void RecordCycle() {}

  lv::TlmSource dmem_port_;
  // Busy when a packet or memory transaction moved this cycle; blocked while
  // packets are held and none did, which includes waiting for memory.
  mutable Activity activity_;

 private:
  void RecordActivity();

  mutable lv::stats::Group stats_;
  uint32_t in_flight_packets_ = 0;
  bool progressed_ = false;
};

}  // namespace simtix::pipelined

// Lua factories return shared ownership of concrete implementations.
SOL_DERIVED_CLASSES(simtix::pipelined::Lsu);
