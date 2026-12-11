/*
 * SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <ilha/cache_command.h>
#include <liblv/common/tlm_sink.h>
#include <liblv/common/tlm_source.h>
#include <systemc.h>
#include <tlm_core/tlm_1/tlm_req_rsp/tlm_channels/tlm_req_rsp_channels/tlm_req_rsp_channels.h>
#include <tlm_core/tlm_2/tlm_generic_payload/tlm_gp.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "cache/cache_log.h"
#include "cache/data_array.h"
#include "cache/mem_payload_pool.h"
#include "cache/mshr_file.h"
#include "cache/packet_lifecycle_intf.h"
#include "cache/packet_pool.h"
#include "cache/param.h"
#include "cache/stats.h"
#include "cache/tag_array.h"
#include "cache/victim_buffer.h"
#include "cache/write_buffer.h"
#include "tlm_extensions/write_ack.h"

namespace simtix::cache {

class Cache : public sc_module, public PacketLifecycleIntf {
  friend class CacheModuleTester;

 public:
  using CacheCommandChannel =
      tlm::tlm_req_rsp_channel<ilha::CacheCommand, bool>;

  sc_in<bool> SC_NAMED(clock);

  Cache(const sc_module_name &name, const Param &p);

  void set_clock(sc_clock *clk) { clock.bind(*clk); }

  // Core payloads, including bypass, must fit in one cache line.
  lv::TlmSink *sink() { return &sink_; }

  lv::TlmSource *source() { return &source_; }

  auto port() const { return &sink_.port; }

  tlm::tlm_master_if<ilha::CacheCommand, bool> *cmd_port() {
    return cmd_channel_.master_export.operator->();
  }

  lv::TlmSource::Target *target() const { return source_.target(); }

  void set_target(lv::TlmSource::Target *target) { source_.set_target(target); }

  void set_write_ack_target(WriteAckIf *target) {
    write_ack_port_.bind(*target);
  }

  lv::stats::Group stats() const { return stats_; }

  /**
   * @brief Allocate a packet with cache-owned memory payload storage.
   *
   * @return Packet wrapper with cache-owned payload storage.
   */
  Packet *AllocatePacketWithOwnedPayload() override {
    auto mem_payload = mem_payload_pool_.Acquire();
    return packet_pool_.Acquire(mem_payload);
  }

  /**
   * @brief Return a packet and any cache-owned payload to their pools.
   *
   * @param packet Packet previously allocated by this cache.
   */
  void ReleasePacket(Packet *packet) override {
    if (packet->payload_type() == PayloadType::kCorePayload) {
      packet_pool_.Release(packet);
    } else {
      mem_payload_pool_.Release(packet->GetCacheOwnedPayload());
      packet_pool_.Release(packet);
    }
  }

 private:
  enum class CommandOpcode : uint64_t {
    kNop = 0,
    kFlush = 1,
    kInvalidate = 2,
  };

  struct CommandSequencer {
    enum class Phase {
      kIdle,
      kWaitPipelineDrain,
      kScan,
      kWaitWritebackDrain,
      kComplete,
    };

    bool IsBusy() const { return phase != Phase::kIdle; }
    void Reset() {
      phase = Phase::kIdle;
      opcode = CommandOpcode::kNop;
      full_cache = false;
      scan_address = 0;
      end_address = 0;
      scan_index = 0;
      entry_count = 0;
    }
    void Start(CommandOpcode new_opcode, uint64_t address, uint64_t size,
               size_t block_size, size_t new_entry_count) {
      assert(!IsBusy());
      opcode = new_opcode;
      full_cache = size == 0;
      scan_index = 0;
      entry_count = new_entry_count;

      if (full_cache) {
        scan_address = 0;
        end_address = 0;
      } else {
        scan_address = address - (address % block_size);
        const uint64_t end = address + size;
        const uint64_t rounded =
            end + ((block_size - (end % block_size)) % block_size);
        end_address = rounded;
      }

      phase = opcode == CommandOpcode::kNop ? Phase::kComplete
                                            : Phase::kWaitPipelineDrain;
    }

    Phase phase = Phase::kIdle;
    CommandOpcode opcode = CommandOpcode::kNop;
    bool full_cache = false;
    uint64_t scan_address = 0;
    uint64_t end_address = 0;
    size_t scan_index = 0;
    size_t entry_count = 0;
  };

  // Sequences an atomic that the cache forwards to the next level instead of
  // performing it locally.
  struct AtomicSequencer {
    enum class Phase {
      kIdle,             ///< No forwarded atomic is being sequenced.
      kWaitBypassDrain,  ///< Drain older data-path work before a forwarded AMO.
      kFlushBypassLine,  ///< Write back and invalidate the local cache copy.
      kWaitBypassWriteback,  ///< Wait for writeback before forwarding the AMO.
      kWaitBypassResponse,   ///< Keep younger traffic behind the forwarded AMO.
    };

    bool IsBusy() const { return phase != Phase::kIdle; }
    void Reset() {
      phase = Phase::kIdle;
      packet = nullptr;
    }

    void Start(Packet *new_packet, Phase new_phase) {
      assert(!IsBusy());
      assert(new_packet != nullptr);
      phase = new_phase;
      packet = new_packet;
    }

    Phase phase = Phase::kIdle;
    Packet *packet = nullptr;
  };

  // Holds a linearized atomic from the data-stage cycle that reads and modifies
  // its value until the next one, which writes the value back. The write-back
  // must reach the data array before any packet behind the atomic, so it takes
  // that cycle ahead of the tag-array response queue; the data array has one
  // port.
  struct AtomicWriteLatch {
    bool IsBusy() const { return packet != nullptr; }

    Packet *packet = nullptr;
    std::array<uint8_t, sizeof(uint64_t)> new_value{};
  };

  struct WatchdogSnapshot {
    int core_req = 0;
    int core_resp = 0;
    int tag_array_resp = 0;
    int mshr_file_mem_req = 0;
    int mshr_file_refill_notify = 0;
    int mshr_file_replay = 0;
    int write_buffer_mem_req = 0;
    int write_buffer_mem_req_out = 0;
    int write_buffer_mem_resp = 0;
    int bypass_req = 0;
    int mem_resp = 0;
    size_t mem_inflight_packets = 0;
    size_t line_escape_hazards = 0;
    bool mshr_pending = false;
    bool mshr_replay = false;
    bool write_buffer_pending = false;
    size_t write_buffer_pending_entries = 0;
    size_t write_buffer_inflight_entries = 0;
    bool victim_buffer_pending = false;
    size_t victim_buffer_reserved_entries = 0;
    size_t victim_buffer_committed_entries = 0;
    size_t victim_buffer_inflight_entries = 0;
    bool atomic_busy = false;
    bool cmd_busy = false;
    CommandSequencer::Phase cmd_phase = CommandSequencer::Phase::kIdle;
    uint64_t cmd_active = 0;
    uint64_t cmd_scan_address = 0;
    size_t cmd_scan_index = 0;
  };

  struct DeadlockWatchdog {
    bool enabled = false;
    bool fatal = false;
    uint64_t threshold_cycles = 1000000;
    uint64_t stalled_cycles = 0;
    bool tripped = false;
    uint64_t last_progress_epoch = 0;
    const char *last_progress_reason = "init";
    const char *last_block_reason = "none";
    bool last_external_wait = false;
    bool tick_internal_block_seen = false;
    bool tick_external_block_seen = false;
    WatchdogSnapshot last_snapshot;
  };

  void Tick();
  void AcceptCoreRequest();
  unsigned int AcceptCoreRequestDbg(tlm::tlm_generic_payload &trans);
  void AcceptCommand();
  void AcceptMemResponse();
  void ValidateMemoryResponseOrFatal(
      const Packet *packet, const tlm::tlm_generic_payload *transaction) const;
  void AccessTagArrayStage();
  void AccessDataArrayStage();
  void SendCoreResponse();
  void SendMemRequest();

  // Helper
  void StartCommandSequencer();
  void AdvanceCommandSequencer();
  bool HasPendingPipelineWork() const;
  bool HasPendingDataPathWork() const;
  bool HasPendingCommandWritebackWork() const;
  bool TryAdvanceCommandScan();
  bool TryIssueLineWriteback(const TagArray::DirtyLine &line);
  bool IsNonCacheableRequest(const tlm::tlm_generic_payload &payload) const;
  bool IsAtomicRequest(const tlm::tlm_generic_payload &payload) const;
  bool IsValidAtomicRequest(const tlm::tlm_generic_payload &payload) const;
  Packet *AllocateCoreRequestPacket(tlm::tlm_generic_payload *payload);
  Packet *AllocateWriteBufferPacketFrom(const Packet *source_packet);
  Packet *AllocateVictimPacketFrom(const Packet *refill_packet);
  MshrFile::AcceptStatus TryAcceptMiss(Packet *packet,
                                       MshrFile::ProbeStatus probe);
  void RecordAcceptedMshrMiss(MshrFile::AcceptStatus status);
  Packet *SelectTagArrayPacket();
  uint64_t ToLineAddress(uint64_t address) const;
  bool TryRejectInvalidAtomicRequest(Packet *packet);
  void StartForwardedAtomic(Packet *packet);
  bool TryAdvanceAtomicTagStage();
  bool TryAdvanceAtomicDataStage();
  void LatchLinearizedAtomic(Packet *packet);
  bool TryWriteBackLinearizedAtomic();
  bool TryProcessDataArrayMiss(Packet *packet);
  bool TryProcessDataArrayHit(Packet *packet);
  bool HasLineEscapeHazard(uint64_t line_address) const;
  bool ShouldStallForLineEscapeHazard(const Packet *packet) const;
  bool ShouldStallBypassRequestForLineEscapeHazard(const Packet *packet) const;
  bool WriteBufferInputBackpressured() const;
  bool ShouldPrioritizeWriteBufferMemRequest() const;
  bool ShouldDeferMshrMemRequestForWriteBuffer() const;
  void IncrementLineEscapeHazardForLine(uint64_t line_address);
  void DecrementLineEscapeHazardForLine(uint64_t line_address);
  void IncrementLineEscapeHazard(const Packet *packet);
  void DecrementLineEscapeHazard(const Packet *packet);
  void LogPacketEvent(cache_log::Category category, const char *event,
                      const char *reason, const char *source,
                      const Packet *packet) const;
  void LogPacketTraceEvent(cache_log::Category category, const char *event,
                           const char *reason, const char *source,
                           const Packet *packet) const;
  void LogQueueSnapshot(cache_log::Category category, const char *event,
                        const char *reason) const;
  void LogRepeatedStall(const char *reason, uint64_t *counter);
  void BeginDeadlockWatchdogTick();
  void MarkProgress(const char *reason);
  void MarkBlockReason(const char *reason, bool external_wait);
  void CheckDeadlockWatchdog();
  void RecordActivity();
  WatchdogSnapshot MakeWatchdogSnapshot() const;
  bool HasWatchdogPendingWork(const WatchdogSnapshot &snapshot) const;
  static bool WatchdogSnapshotsEqual(const WatchdogSnapshot &lhs,
                                     const WatchdogSnapshot &rhs);
  static const char *CommandOpcodeName(CommandOpcode opcode);
  static const char *CommandPhaseName(CommandSequencer::Phase phase);

  // Configs
  const Param config_;
  const std::vector<NonCacheableEntry> non_cacheable_regions_;

  // Ports
  lv::TlmSink sink_;      // core side port
  lv::TlmSource source_;  // memory side port
  // Optional: unbound, this cache never reports write acks.
  sc_port<WriteAckIf, 1, SC_ZERO_OR_MORE_BOUND> SC_NAMED(write_ack_port_);
  mutable Stats stats_;

  // Cache packet
  PacketPool packet_pool_;
  MemPayloadPool mem_payload_pool_;
  std::unordered_map<tlm::tlm_generic_payload *, Packet *>
      mem_inflight_packets_;

  // Cache submodules
  TagArray tag_array_;
  DataArray data_array_;
  MshrFile mshr_file_;
  WriteBuffer write_buffer_;
  VictimBuffer victim_buffer_;

  // Pipelined queues
  tlm::tlm_fifo<Packet *> core_req_queue_;
  tlm::tlm_fifo<Packet *> core_resp_queue_;
  CacheCommandChannel cmd_channel_;

  tlm::tlm_fifo<Packet *> tag_array_resp_queue_;

  tlm::tlm_fifo<Packet *> mshr_file_mem_req_queue_;
  tlm::tlm_fifo<MshrFile::RefillNotify> mshr_file_refill_notify_queue_;
  tlm::tlm_fifo<Packet *> mshr_file_replay_queue_;

  tlm::tlm_fifo<Packet *> write_buffer_mem_req_queue_;
  tlm::tlm_fifo<Packet *> write_buffer_mem_req_out_queue_;
  tlm::tlm_fifo<Packet *> write_buffer_mem_resp_queue_;

  tlm::tlm_fifo<Packet *> victim_buffer_mem_req_out_queue_;
  tlm::tlm_fifo<Packet *> victim_buffer_mem_resp_queue_;

  tlm::tlm_fifo<Packet *> bypass_req_queue_;
  // Reserve one queue slot per issued MSHR read or bypass request until the tag
  // stage consumes its response. Inflight requests plus queued responses never
  // exceed this queue's capacity. Payload storage is owned by the requests.
  tlm::tlm_fifo<Packet *> mem_resp_queue_;
  size_t mem_response_slots_in_use_ = 0;

  AtomicSequencer atomic_sequencer_;
  AtomicWriteLatch atomic_write_latch_;

  // Cache maintenance
  CommandSequencer cmd_sequencer_;
  // Active maintenance command
  uint64_t cmd_active_ = 0;
  uint64_t cmd_addr_ = 0;
  uint64_t cmd_size_ = 0;
  CommandOpcode cmd_opcode_ = CommandOpcode::kNop;
  // Log counters for command sequencer phases
  // Tracks pipeline drain wait cycles
  uint64_t cmd_pipeline_wait_log_count_ = 0;
  // Tracks writeback drain wait cycles
  uint64_t cmd_writeback_wait_log_count_ = 0;

  uint64_t progress_epoch_ = 0;
  // Whether any stage advanced in the current tick; feeds the activity stats.
  bool tick_progressed_ = false;
  DeadlockWatchdog deadlock_watchdog_;
  bool defer_mshr_mem_req_for_write_buffer_ = false;
  // Active escape operations on one line; non_atomic_bypass counts the
  // subset that are non-atomic bypass requests.
  struct LineEscapeHazard {
    size_t total = 0;
    size_t non_atomic_bypass = 0;
  };
  std::unordered_map<uint64_t, LineEscapeHazard> line_escape_hazards_;
};

}  // namespace simtix::cache
