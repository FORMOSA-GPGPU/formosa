/*
 * SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <liblv/output.h>
#include <tlm_core/tlm_2/tlm_generic_payload/tlm_gp.h>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "cache/mem_payload.h"

namespace simtix::cache {

struct Location {
  size_t set = 0;
  size_t way = 0;
};

enum class PacketType {
  kUnused = 0,
  kBypassCoreReq,
  kBypassCoreResp,
  kCoreReq,
  kRefill,
  kReplay,
  kMshrReadReq,
  kMemWriteReq,
  kMemWriteResp,
};

/** @brief Generation-protected identity carried by an MSHR refill packet. */
struct MshrId {
  size_t index = 0;
  uint64_t generation = 0;

  bool operator==(const MshrId &other) const {
    return index == other.index && generation == other.generation;
  }
};

enum class PayloadType {
  kNone = 0,
  kCorePayload,
  kCacheOwnedPayload,
};

class Packet {
 public:
  size_t unique_id;

  // For debug and trace purposes, record the parent packet that derived this
  // packet.
  std::optional<size_t> trace_parent_id = std::nullopt;

  PacketType type = PacketType::kUnused;
  bool is_atomic = false;
  // Whether the address is in a non-cacheable region. A forwarded atomic to a
  // cacheable address is bypassed but stays false, since its line may be local.
  bool is_non_cacheable = false;

  // Data-array way that the tag stage assigned to this packet. Only the tag
  // array sets it; the tag lookup's hit or miss lives in
  // TagArray::AccessStatus and the stats, not here.
  //
  // Set: the data stage accesses this way.
  //   - A core or replay request that hit reads or writes the resident line.
  //   - A packet that installs a line writes the whole line there: a refill,
  //     or a write miss whose payload covers the whole line. When
  //     is_victim_dirty, the data stage first reads out the displaced line.
  //
  // Unset: the data stage leaves the data array alone. Either the packet has
  // not passed the tag stage yet, or the tag stage handled it without a way:
  //   - A bypass request or response.
  //   - A write-no-allocate miss, which leaves through the write buffer.
  //   - A miss held by the MSHR, which gets a way when it replays.
  std::optional<Location> location;
  // Whether installing this packet's line displaced a valid line, and whether
  // that victim line is dirty.
  bool has_victim = false;
  bool is_victim_dirty = false;
  uint64_t victim_address = 0;
  // Correlates a cache-owned read/refill packet with its logical MSHR entry.
  std::optional<MshrId> mshr_id = std::nullopt;
  // Whether no other packet of this MSHR entry follows this replay.
  bool is_last_replay = false;
  // Write-ack tag of the core write this memory write carries, if any.
  std::optional<uint64_t> write_ack_tag = std::nullopt;

  /**
   * @brief Return which payload storage currently backs this packet.
   *
   * @return Current payload ownership/type state.
   */
  PayloadType payload_type() const { return payload_type_; }

  /**
   * @brief Check whether the packet's TLM payload is a write transaction.
   *
   * @return true when the backing TLM payload is a write command.
   */
  bool is_write() const { return GetTlmGp()->is_write(); }

  /**
   * @brief Return the TLM generic payload carried by this packet.
   *
   * @return Pointer to the active TLM generic payload.
   */
  tlm::tlm_generic_payload *GetTlmGp() const {
    switch (payload_type_) {
      case PayloadType::kCorePayload:
        assert(core_payload_ != nullptr);
        if (core_payload_ == nullptr) {
          lv::Fatal("Core payload packet has null payload\n");
        }
        return core_payload_;
      case PayloadType::kCacheOwnedPayload:
        assert(cache_owned_payload_ != nullptr);
        if (cache_owned_payload_ == nullptr) {
          lv::Fatal("Cache-owned payload packet has null payload\n");
        }
        return &cache_owned_payload_->gp;
      case PayloadType::kNone:
        break;
    }

    assert(false && "Packet has no payload");
    lv::Fatal("Packet has no payload\n");
    return nullptr;
  }

  /**
   * @brief Return the byte address from the active TLM payload.
   *
   * @return Address carried by `GetTlmGp()`.
   */
  uint64_t GetAddress() const { return GetTlmGp()->get_address(); }

  /**
   * @brief Attach a borrowed core-owned TLM payload.
   *
   * @param payload Borrowed core-side payload.
   */
  void SetPayload(tlm::tlm_generic_payload *payload) {
    assert(payload != nullptr);
    payload_type_ = PayloadType::kCorePayload;
    core_payload_ = payload;
    cache_owned_payload_ = nullptr;
  }

  /**
   * @brief Attach a cache-owned memory payload.
   *
   * @param mem_payload Cache-owned payload storage.
   */
  void SetPayload(MemPayload *mem_payload) {
    assert(mem_payload != nullptr);
    payload_type_ = PayloadType::kCacheOwnedPayload;
    core_payload_ = nullptr;
    cache_owned_payload_ = mem_payload;
  }

  /**
   * @brief Return the cache-owned payload attached to this packet.
   *
   * @return Pointer to the active cache-owned payload.
   */
  MemPayload *GetCacheOwnedPayload() const {
    assert(payload_type_ == PayloadType::kCacheOwnedPayload);
    if (payload_type_ != PayloadType::kCacheOwnedPayload) {
      lv::Fatal("Packet does not own a cache payload\n");
    }
    assert(cache_owned_payload_ != nullptr);
    if (cache_owned_payload_ == nullptr) {
      lv::Fatal("Cache-owned payload packet has null payload\n");
    }
    return cache_owned_payload_;
  }

  /**
   * @brief Clear transient packet state before returning it to a pool.
   */
  void Reset() {
    unique_id = 0;
    trace_parent_id = std::nullopt;
    type = PacketType::kUnused;
    is_atomic = false;
    is_non_cacheable = false;
    payload_type_ = PayloadType::kNone;
    core_payload_ = nullptr;
    cache_owned_payload_ = nullptr;
    location.reset();
    has_victim = false;
    is_victim_dirty = false;
    victim_address = 0;
    mshr_id = std::nullopt;
    is_last_replay = false;
    write_ack_tag = std::nullopt;
  }

 private:
  PayloadType payload_type_ = PayloadType::kNone;
  tlm::tlm_generic_payload *core_payload_ = nullptr;
  MemPayload *cache_owned_payload_ = nullptr;
};

/**
 * @brief Check whether a payload enables every byte of its data.
 *
 * A byte-enable array shorter than the data repeats over it, so its first
 * min(byte-enable length, data length) entries cover every data byte.
 *
 * @param gp Payload to inspect.
 * @return true when the payload has no byte enables or enables every byte.
 */
inline bool EnablesEveryByte(const tlm::tlm_generic_payload &gp) {
  const unsigned char *byte_enable = gp.get_byte_enable_ptr();
  if (byte_enable == nullptr) {
    return true;
  }
  const size_t length =
      std::min<size_t>(gp.get_byte_enable_length(), gp.get_data_length());
  return std::all_of(byte_enable, byte_enable + length,
                     [](unsigned char enable) {
                       return enable == TLM_BYTE_ENABLED;
                     });
}

/**
 * @brief Record packet derivation for debug and trace consumers.
 *
 * @param child Derived packet.
 * @param parent Source packet that caused the derived transaction.
 */
inline void SetTraceParent(Packet *child, const Packet *parent) {
  assert(child != nullptr);
  assert(parent != nullptr);
  child->trace_parent_id = parent->unique_id;
}

}  // namespace simtix::cache
