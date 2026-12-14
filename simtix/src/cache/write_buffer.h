/*
 * SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <systemc.h>
#include <tlm_core/tlm_1/tlm_req_rsp/tlm_1_interfaces/tlm_fifo_ifs.h>

#include <cstddef>
#include <vector>

#include "cache/packet.h"
#include "cache/param.h"

namespace simtix::cache {

class PacketLifecycleIntf;

/**
 * @brief Fixed-capacity buffer for the memory writes a cache issues.
 *
 * Writes from `write_buffer_in` take an entry in arrival order. A caller can
 * also reserve an entry ahead of time for a write it may produce later, such
 * as the dirty victim of a refill: a reserved entry is kept from
 * `write_buffer_in`, so the reserved write never waits behind other writes.
 * Entries issue to memory in the order their writes arrive and stay occupied
 * until the memory response.
 */
class WriteBuffer : public sc_core::sc_module {
  friend class CacheModuleTester;

 public:
  WriteBuffer(sc_module_name name, const Param &param,
              PacketLifecycleIntf &packet_lifecycle);
  ~WriteBuffer() override;

  /**
   * @brief Check whether any entry holds a write.
   *
   * Reserved entries hold no write yet, so they do not count.
   */
  bool HasPendingWork() const;
  size_t PendingEntryCount() const;
  size_t InflightEntryCount() const;
  size_t ReservedEntryCount() const;

  /**
   * @brief Reserve one entry for a write the caller may produce later.
   *
   * A reservation never takes the last entry. Writes from `write_buffer_in`
   * can then always take an entry once the occupied ones drain, so they
   * cannot wait forever on reservations whose holders wait behind them.
   *
   * @return true when an entry was reserved.
   */
  bool TryReserve();

  /**
   * @brief Fill a reserved entry with a write.
   * @param packet Cache-owned memory write request.
   */
  void CommitReservation(Packet *packet);

  /** @brief Release a reserved entry that the holder does not need. */
  void CancelReservation();

  sc_in<bool> SC_NAMED(clock);
  sc_port<tlm::tlm_fifo_get_if<Packet *>> SC_NAMED(write_buffer_in);
  sc_port<tlm::tlm_fifo_put_if<Packet *>> SC_NAMED(mem_req_out);
  sc_port<tlm::tlm_fifo_get_if<Packet *>> SC_NAMED(mem_resp_in);

 private:
  void Tick();
  void ProcessWriteRequest();
  void ProcessMemReq();
  void ProcessMemResp();
  bool HasFreeEntry() const;
  size_t Occupancy() const;
  void CheckInvariants() const;

  const Param config_;
  PacketLifecycleIntf &packet_lifecycle_;

  size_t reserved_entries_ = 0;

  // Queue to store pending payloads that have been accepted but not yet sent
  // out as memory requests. This ensures in-order issue of memory requests.
  std::vector<Packet *> pending_entries_;

  std::vector<Packet *> inflight_entries_;
};

}  // namespace simtix::cache
