// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <liblv/schema.h>
#include <systemc.h>
#include <tlm.h>
#include <tlm_utils/multi_passthrough_initiator_socket.h>
#include <tlm_utils/multi_passthrough_target_socket.h>
#include <tlm_utils/peq_with_cb_and_phase.h>

#include <cstdint>
#include <deque>
#include <optional>
#include <unordered_map>
#include <vector>

namespace nic::detail {

struct AddressMapEntry {
  uint64_t addr = 0;
  uint64_t size = 0;
  bool subtract_start_addr = true;
  // clang-format off
  LV_SCHEMA_SHARED(nic, AddressMapEntry,
                   LV_FIELD(addr, "Start address"),
                   LV_FIELD(size, "Size in bytes (non-zero)"),
                   LV_FIELD(subtract_start_addr,
                            "Translate requests to target-local addresses"))
  // clang-format on
};

// Keep LuaJIT's exact uint64_t memory-map values local to this schema; ordinary
// LV_SCHEMA fields use Lua numbers, which cannot represent every 64-bit
// address.
AddressMapEntry sol_lua_get(sol::types<AddressMapEntry>, lua_State *state,
                            int index, sol::stack::record &tracking);

struct XBarTiming {
  sc_time period = SC_ZERO_TIME;
  int forward_cycles = 0;
  int response_cycles = 0;
  int bytes_per_cycle = 0;
  // clang-format off
  LV_SCHEMA_SHARED(nic, XBarTiming,
            LV_FIELD(period, "Fabric clock period (positive); edges start at time zero"),
            LV_FIELD(forward_cycles, "Fixed request latency in cycles, excluding data transfer"),
            LV_FIELD(response_cycles, "Fixed response latency in cycles, excluding data transfer"),
            LV_FIELD(bytes_per_cycle, "Data bytes per cycle per port and direction (positive)"))
  // clang-format on
};

// Buffered transport shared by Router and XBar. An optional XBar timing
// model arbitrates between ready input FIFO heads; the socket queues at the far
// end of the fabric still enforce TLM request and response exclusion.
class AddressRouter : public sc_module {
 public:
  using Payload = tlm::tlm_generic_payload;
  using TargetSocket =
      tlm_utils::multi_passthrough_target_socket<AddressRouter>;
  using InitiatorSocket =
      tlm_utils::multi_passthrough_initiator_socket<AddressRouter>;

  TargetSocket from;
  InitiatorSocket to;

  AddressRouter(const sc_module_name &name, unsigned int num_masters,
                const std::vector<AddressMapEntry> &addr_map,
                std::optional<XBarTiming> timing = std::nullopt);

 private:
  struct Region {
    AddressMapEntry map;
    int target;
  };
  enum class Direction { Request, Response };
  // Lives in the nonblocking transaction or on the waiting b_transport stack.
  struct Transfer {
    Payload *payload = nullptr;
    size_t destination = 0;
    Transfer *next = nullptr;
    sc_event *granted = nullptr;
    sc_time arrival_delay;
    Transfer *predecessor = nullptr;
    Transfer *prev_request = nullptr;
    Transfer *next_request = nullptr;
  };
  struct Transaction {
    int master;
    int target;
    uint64_t local_address;
    Payload *downstream = nullptr;
    bool request_ended = false;
    Transfer transfer{};
  };

  struct Channel {
    Transfer *head = nullptr;
    Transfer *tail = nullptr;
    size_t next_source = 0;
    sc_time send_free, receive_free;
  };

  struct Port {
    // Read and write transfers arbitrate independently in each direction.
    Channel read, write;
    Channel &channel(const Payload &payload) {
      return payload.is_write() ? write : read;
    }
    // Master side only: requests in issue order until presented to the target.
    Transfer *last_request = nullptr;
    void TrackRequest(Transfer &request);
    // TLM request/response exclusion is shared by both channels.
    std::deque<Payload *> pending;
    Payload *active = nullptr;
  };

  struct Access {
    explicit Access(const Payload &trans);
    bool ConflictsWith(const Access &other) const;
    uint64_t first, last;
    bool write;
  };

  // Annotation-only b_transport returns before the modeled arrival. Its
  // caller may immediately reuse the payload, so retain only these values.
  struct AnnotatedRequest {
    const Port *master;
    Access access;
    sc_time arrival;
  };
  std::vector<AnnotatedRequest> annotated_requests_;
  sc_time OrderAnnotatedRequest(const Port &master, const Payload &payload,
                                sc_time delay);

  const std::optional<XBarTiming> timing_;
  // Socket bindings determine the size at construction.
  std::vector<Port> masters_, targets_;
  std::vector<Region> regions_;
  std::unordered_map<Payload *, Transaction> transactions_;
  tlm_utils::peq_with_cb_and_phase<AddressRouter> events_;

  sc_event arbitrate_;
  size_t waiting_ = 0;
  void QueueTransfer(Channel &source, Transfer &transfer);
  bool DeferIfDependent(Transfer &request);
  void RetireRequest(Port &master, Transfer &request);
  void Arbitrate();
  void GrantReady(std::vector<Port> &sources, std::vector<Port> &destinations,
                  Direction direction, Channel Port::*channel, sc_time &next);
  sc_time TransferDelay(Channel &source, Channel &destination,
                        Direction direction, const Payload &payload,
                        sc_time delay);
  void BlockingTransfer(Port &source, std::vector<Port> &destinations,
                        size_t dest, Direction direction, Payload &payload,
                        sc_time &delay);
  void end_of_elaboration() override;
  const Region *Route(const Payload &trans, bool debug) const;
  const Region *RouteRequest(Payload &trans) const;
  tlm::tlm_sync_enum Forward(int master, Payload &trans, tlm::tlm_phase &phase,
                             sc_time &delay);
  tlm::tlm_sync_enum Backward(int target, Payload &trans, tlm::tlm_phase &phase,
                              sc_time &delay);
  void Process(Payload &trans, const tlm::tlm_phase &phase);
  void QueueRequest(Payload &trans);
  void StartRequest(int target);
  void EndRequest(Payload &trans);
  void CompleteTarget(Payload &trans);
  void QueueResponse(Payload &trans);
  void StartResponse(int master);
  void Blocking(int master, Payload &trans, sc_time &delay);
  unsigned int Debug(int master, Payload &trans);
  bool Dmi(int master, Payload &trans, tlm::tlm_dmi &dmi);
  void Invalidate(int target, sc_dt::uint64 start, sc_dt::uint64 end);
};

}  // namespace nic::detail
