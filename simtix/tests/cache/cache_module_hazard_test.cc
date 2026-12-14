// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include "cache_module_test_common.h"

namespace {

class CacheModuleHazardTestRunner : public CacheModuleTestRunnerBase {
 public:
  explicit CacheModuleHazardTestRunner(sc_core::sc_module_name name)
      : CacheModuleTestRunnerBase(name),
        mshr_deadlock_bench_(
            "mshr_deadlock_bench",
            MakeParam(WriteMissPolicy::kWriteAllocate,
                      WriteHitPolicy::kWriteThrough, 1, 1, 1, 2, 1)),
        write_resp_hol_bench_("write_resp_hol_bench",
                              [] {
                                Param param =
                                    MakeParam(WriteMissPolicy::kWriteNoAllocate,
                                              WriteHitPolicy::kWriteThrough, 1,
                                              3, 1, 1, 2);
                                param.non_cacheable_regions.push_back(
                                    {.addr = 0x1000, .size = 0x1000});
                                return param;
                              }()),
        write_buffer_pressure_bench_(
            "write_buffer_pressure_bench",
            MakeParam(WriteMissPolicy::kWriteNoAllocate,
                      WriteHitPolicy::kWriteThrough, 1, 2, 1, 1, 2)),
        response_capacity_bench_(
            "response_capacity_bench",
            [] {
              Param param =
                  MakeParam(WriteMissPolicy::kWriteNoAllocate,
                            WriteHitPolicy::kWriteThrough, 1, 17, 1, 1, 2);
              param.non_cacheable_regions.push_back(
                  {.addr = 0x1000, .size = 0x1000});
              return param;
            }()),
        dirty_refill_deadlock_bench_(
            "dirty_refill_deadlock_bench",
            [] {
              Param param =
                  MakeParam(WriteMissPolicy::kWriteAllocate,
                            WriteHitPolicy::kWriteBack, 1, 8, 1, 2, 2);
              param.cache_size_bytes = 128;
              return param;
            }()),
        reserved_write_buffer_bench_(
            "reserved_write_buffer_bench",
            MakeParam(WriteMissPolicy::kWriteNoAllocate,
                      WriteHitPolicy::kWriteBack, 1, 2, 1, 2, 1)),
        replay_hazard_refill_bench_(
            "replay_hazard_refill_bench",
            [] {
              auto param =
                  MakeParam(WriteMissPolicy::kWriteAllocate,
                            WriteHitPolicy::kWriteThrough, 1, 4, 2, 1, 2);
              param.non_cacheable_regions.push_back(
                  {.addr = 0x100, .size = 16});
              return param;
            }()),
        replay_visibility_bench_(
            "replay_visibility_bench",
            MakeParam(WriteMissPolicy::kWriteAllocate,
                      WriteHitPolicy::kWriteThrough, 1, 2, 1, 2, 2)),
        tag_priority_bench_(
            "tag_priority_bench",
            MakeParam(WriteMissPolicy::kWriteAllocate,
                      WriteHitPolicy::kWriteThrough, 1, 3, 1, 4)),
        write_hazard_wt_wa_bench_(
            "write_hazard_wt_wa_bench",
            MakeParam(WriteMissPolicy::kWriteAllocate,
                      WriteHitPolicy::kWriteThrough, 1, 2, 1, 4, 2)),
        write_hazard_wb_wa_bench_(
            "write_hazard_wb_wa_bench",
            MakeParam(WriteMissPolicy::kWriteAllocate,
                      WriteHitPolicy::kWriteBack, 1, 2, 1, 4, 2)),
        write_hazard_wt_wna_bench_(
            "write_hazard_wt_wna_bench",
            MakeParam(WriteMissPolicy::kWriteNoAllocate,
                      WriteHitPolicy::kWriteThrough, 1, 2, 1, 4, 2)),
        write_hazard_wb_wna_bench_(
            "write_hazard_wb_wna_bench",
            MakeParam(WriteMissPolicy::kWriteNoAllocate,
                      WriteHitPolicy::kWriteBack, 1, 2, 1, 4, 2)),
        wna_stalled_hazard_bench_(
            "wna_stalled_hazard_bench",
            MakeParam(WriteMissPolicy::kWriteNoAllocate,
                      WriteHitPolicy::kWriteThrough, 1, 2, 1, 4, 2)),
        same_line_bypass_overlap_on_bench_(
            "same_line_bypass_overlap_on_bench",
            [] {
              auto param =
                  MakeParam(WriteMissPolicy::kWriteNoAllocate,
                            WriteHitPolicy::kWriteThrough, 1, 4, 1, 2, 2);
              param.non_cacheable_regions.push_back(
                  {.addr = 0x1000, .size = 0x1000});
              param.allow_same_line_bypass_overlap = true;
              return param;
            }()),
        packet_pool_overlap_bench_(
            "packet_pool_overlap_bench",
            [] {
              auto param =
                  MakeParam(WriteMissPolicy::kWriteNoAllocate,
                            WriteHitPolicy::kWriteThrough, 1, 4, 1, 2, 4);
              param.non_cacheable_regions.push_back(
                  {.addr = 0x1000, .size = 0x1000});
              param.allow_same_line_bypass_overlap = true;
              return param;
            }()),
        cached_same_address_bench_(
            "cached_same_address_bench",
            [] {
              auto param = MakeParam(WriteMissPolicy::kWriteAllocate,
                                     WriteHitPolicy::kWriteBack, 1, 2, 3, 4, 2);
              param.atomic_linearization = true;
              return param;
            }()),
        same_line_bypass_overlap_off_bench_(
            "same_line_bypass_overlap_off_bench",
            [] {
              auto param =
                  MakeParam(WriteMissPolicy::kWriteNoAllocate,
                            WriteHitPolicy::kWriteThrough, 1, 4, 1, 2, 2);
              param.non_cacheable_regions.push_back(
                  {.addr = 0x1000, .size = 0x1000});
              return param;
            }()),
        dirty_victim_stalled_hazard_bench_(
            "dirty_victim_stalled_hazard_bench",
            MakeParam(WriteMissPolicy::kWriteAllocate,
                      WriteHitPolicy::kWriteBack, 1, 2, 1, 4, 2)),
        wna_pending_refill_wt_bench_(
            "wna_pending_refill_wt_bench",
            MakeParam(WriteMissPolicy::kWriteNoAllocate,
                      WriteHitPolicy::kWriteThrough, 1, 2, 2, 4, 2)),
        wna_pending_refill_wb_bench_(
            "wna_pending_refill_wb_bench",
            MakeParam(WriteMissPolicy::kWriteNoAllocate,
                      WriteHitPolicy::kWriteBack, 1, 2, 2, 4, 2)),
        wna_subentry_full_bench_(
            "wna_subentry_full_bench",
            MakeParam(WriteMissPolicy::kWriteNoAllocate,
                      WriteHitPolicy::kWriteThrough, 1, 2, 1, 4, 2)),
        wna_single_replay_bench_(
            "wna_single_replay_bench",
            MakeParam(WriteMissPolicy::kWriteNoAllocate,
                      WriteHitPolicy::kWriteThrough, 1, 2, 1, 4, 1)),
        replay_order_wa_bench_(
            "replay_order_wa_bench",
            MakeStalledDataStageParam(WriteMissPolicy::kWriteAllocate, 2)),
        replay_order_wna_bench_(
            "replay_order_wna_bench",
            MakeStalledDataStageParam(WriteMissPolicy::kWriteNoAllocate, 2)),
        refill_eviction_bench_(
            "refill_eviction_bench",
            MakeStalledDataStageParam(WriteMissPolicy::kWriteAllocate, 1)) {
    SC_THREAD(Run);
  }

 private:
  void Run() {
    mshr_deadlock_bench_.clock_.write(false);
    write_resp_hol_bench_.clock_.write(false);
    write_buffer_pressure_bench_.clock_.write(false);
    response_capacity_bench_.clock_.write(false);
    dirty_refill_deadlock_bench_.clock_.write(false);
    reserved_write_buffer_bench_.clock_.write(false);
    replay_hazard_refill_bench_.clock_.write(false);
    replay_visibility_bench_.clock_.write(false);
    tag_priority_bench_.clock_.write(false);
    write_hazard_wt_wa_bench_.clock_.write(false);
    write_hazard_wb_wa_bench_.clock_.write(false);
    write_hazard_wt_wna_bench_.clock_.write(false);
    write_hazard_wb_wna_bench_.clock_.write(false);
    wna_stalled_hazard_bench_.clock_.write(false);
    dirty_victim_stalled_hazard_bench_.clock_.write(false);
    wna_pending_refill_wt_bench_.clock_.write(false);
    wna_pending_refill_wb_bench_.clock_.write(false);
    wna_subentry_full_bench_.clock_.write(false);
    wna_single_replay_bench_.clock_.write(false);
    replay_order_wa_bench_.clock_.write(false);
    replay_order_wna_bench_.clock_.write(false);
    refill_eviction_bench_.clock_.write(false);
    same_line_bypass_overlap_on_bench_.clock_.write(false);
    same_line_bypass_overlap_off_bench_.clock_.write(false);
    packet_pool_overlap_bench_.clock_.write(false);
    cached_same_address_bench_.clock_.write(false);
    wait(sc_core::SC_ZERO_TIME);

    RunBench("mshr_deadlock_bench", [this] {
      TestMshrFullPipelineRefillDeadlock();
    });
    RunBench("write_resp_hol_bench", [this] {
      TestWriteResponseProgressWithBlockedRefills();
    });
    RunBench("response_capacity_bench", [this] {
      TestMemResponseReservations(response_capacity_bench_, 19);
    });
    RunBench("write_buffer_pressure_bench", [this] {
      TestWriteBufferPressureDefersMshrReads();
    });
    RunBench("dirty_refill_deadlock_bench", [this] {
      TestDirtyRefillsMakeForwardProgressUnderWriteBufferPressure();
    });
    RunBench("reserved_write_buffer_bench", [this] {
      TestVictimReservationsLeaveAWriteBufferEntry();
    });
    RunBench("replay_hazard_refill_bench", [this] {
      TestBlockedReplayPreventsYoungerRefillEviction();
    });
    RunBench("replay_visibility_bench", [this] {
      TestRefillWaitsForReplayVisibility();
    });
    RunBench("tag_priority_bench", [this] {
      TestTagStagePriority();
    });
    RunBench("write_hazard_wt_wa_bench", [this] {
      TestReadMissObservesOlderSameLineWrite(write_hazard_wt_wa_bench_,
                                             WriteMissPolicy::kWriteAllocate,
                                             WriteHitPolicy::kWriteThrough);
    });
    RunBench("write_hazard_wb_wa_bench", [this] {
      TestReadMissObservesOlderSameLineWrite(write_hazard_wb_wa_bench_,
                                             WriteMissPolicy::kWriteAllocate,
                                             WriteHitPolicy::kWriteBack);
    });
    RunBench("write_hazard_wt_wna_bench", [this] {
      TestReadMissObservesOlderSameLineWrite(write_hazard_wt_wna_bench_,
                                             WriteMissPolicy::kWriteNoAllocate,
                                             WriteHitPolicy::kWriteThrough);
    });
    RunBench("write_hazard_wb_wna_bench", [this] {
      TestReadMissObservesOlderSameLineWrite(write_hazard_wb_wna_bench_,
                                             WriteMissPolicy::kWriteNoAllocate,
                                             WriteHitPolicy::kWriteBack);
    });
    RunBench("wna_stalled_hazard_bench", [this] {
      TestWriteNoAllocateStalledMissFencesSameLineRead();
    });
    RunBench("dirty_victim_stalled_hazard_bench", [this] {
      TestDirtyVictimStalledWritebackFencesSameLineRead();
    });
    RunBench("wna_pending_refill_wt_bench", [this] {
      TestWriteNoAllocateMissObservedAfterPendingRefill(
          wna_pending_refill_wt_bench_, WriteHitPolicy::kWriteThrough);
    });
    RunBench("wna_pending_refill_wb_bench", [this] {
      TestWriteNoAllocateMissObservedAfterPendingRefill(
          wna_pending_refill_wb_bench_, WriteHitPolicy::kWriteBack);
    });
    RunBench("wna_subentry_full_bench", [this] {
      TestWriteNoAllocateMissObservedAfterPendingRefill(
          wna_subentry_full_bench_, WriteHitPolicy::kWriteThrough);
    });
    RunBench("wna_single_replay_bench", [this] {
      TestWriteNoAllocateMissObservedAfterPendingRefill(
          wna_single_replay_bench_, WriteHitPolicy::kWriteThrough);
    });
    RunBench("replay_order_wa_bench", [this] {
      TestYoungerWriteCannotPassUnreplayedWrite(replay_order_wa_bench_);
    });
    RunBench("replay_order_wna_bench", [this] {
      TestYoungerWriteCannotPassUnreplayedWrite(replay_order_wna_bench_);
    });
    RunBench("refill_eviction_bench", [this] {
      TestYoungerRefillCannotEvictUnreplayedLine();
    });

    RunBench("same_line_bypass_overlap", [this] {
      TestSameLineBypassOverlap();
    });
    RunBench("packet_pool_overlap_bench", [this] {
      TestOverlapBurstDoesNotGrowPacketPool();
    });
    RunBench("cached_same_address_bench", [this] {
      TestCachedSameAddressOrderDuringMiss();
    });

    sc_core::sc_stop();
  }

  // Overlap keeps more same-line bypass packets live at once. The packet pool
  // must already hold them, so accepting requests does not allocate.
  void TestOverlapBurstDoesNotGrowPacketPool() {
    auto &bench = packet_pool_overlap_bench_;
    CacheModuleTester view(bench.cache_);
    const size_t pool_size = view.PacketPoolSize();
    const size_t request_begin = bench.memory_.request_count();
    const size_t response_begin = bench.core_.response_count();
    constexpr size_t kRequests = 16;
    // Response slots (MSHR entries plus pipeline queue size) cap the
    // requests in flight; hold all of them.
    constexpr size_t kHeldRequests = 8;
    for (size_t i = 0; i < kRequests; ++i) {
      bench.core_.SendRead(0x1000 + (i % 4) * 4, 4);
    }
    Expect(bench.WaitForMemoryRequests(request_begin + kHeldRequests, 64),
           "same-line bypass reads overlap up to the response slots");
    for (size_t cycle = 0; cycle < 16; ++cycle) bench.AdvanceCycle();
    for (size_t i = 0; i < kRequests; ++i) {
      if (!bench.WaitForMemoryRequests(request_begin + i + 1, 64)) break;
      bench.memory_.RespondAt(request_begin + i, Sequence(4, 0x20));
    }
    Expect(bench.WaitForCoreResponses(response_begin + kRequests, 128),
           "every overlapped bypass read completes");
    Expect(view.PacketPoolSize() == pool_size,
           "an overlap burst does not grow the packet pool");
  }

  // L1 same-line bypass overlap relies on the next cache keeping requests to
  // one address in arrival order. The ilha L2 serves the runtime region on its
  // cached path, so check that path while the line misses.
  void TestCachedSameAddressOrderDuringMiss() {
    auto &bench = cached_same_address_bench_;
    const auto old_line = Sequence(16, 0x10);
    const auto first_data = Sequence(4, 0x40);
    const auto second_data = Sequence(4, 0x80);

    // Send the second request while the first one's refill is outstanding,
    // then return the refill. Each case uses its own set, so no case evicts
    // another case's dirty line.
    auto issue_pair = [&](uint64_t address, bool first_is_write,
                          bool second_is_write, std::string_view message) {
      const size_t request_begin = bench.memory_.request_count();
      const size_t response_begin = bench.core_.response_count();
      auto send = [&](bool is_write, const std::vector<uint8_t> &data) {
        return is_write ? bench.core_.SendWrite(address, data)
                        : bench.core_.SendRead(address, 4);
      };
      auto *first = send(first_is_write, first_data);
      const bool missed = bench.WaitForMemoryRequests(request_begin + 1, 32);
      auto *second = send(second_is_write, second_data);
      for (size_t cycle = 0; cycle < 8; ++cycle) bench.AdvanceCycle();
      if (missed) bench.memory_.RespondAt(request_begin, old_line);
      Expect(missed && bench.WaitForCoreResponses(response_begin + 2, 64) &&
                 bench.core_.HasResponse(first) &&
                 bench.core_.HasResponse(second),
             message);
      return std::pair{first, second};
    };
    auto read_back = [&](uint64_t address) {
      const size_t response_begin = bench.core_.response_count();
      auto *read = bench.core_.SendRead(address, 4);
      bench.WaitForCoreResponses(response_begin + 1, 32);
      return bench.core_.HasResponse(read) ? PayloadData(read)
                                           : std::vector<uint8_t>{};
    };

    {
      auto [read, write] = issue_pair(0x04, false, true, "read then write");
      Expect(PayloadData(read) == Slice(old_line, 4, 4),
             "a read returns the value from before a younger same-address "
             "write");
      Expect(read_back(0x04) == second_data,
             "the younger write is applied after the read");
    }
    {
      auto [write, read] = issue_pair(0x14, true, false, "write then read");
      Expect(PayloadData(read) == first_data,
             "a read returns the value of an older same-address write");
    }
    {
      issue_pair(0x24, true, true, "write then write");
      Expect(read_back(0x24) == second_data,
             "same-address writes apply in arrival order");
    }
  }

  void TestSameLineBypassOverlap() {
    const auto first_data = Sequence(4, 0x20);
    const auto second_data = Sequence(4, 0x60);
    const auto operand = U32Bytes(1);

    // Give the cache time to issue a request it should be holding back, then
    // check that the memory side has seen only the expected requests.
    auto expect_held = [&](CacheBench &bench, size_t expected_requests,
                           std::string_view message) {
      for (size_t i = 0; i < 16; ++i) bench.AdvanceCycle();
      Expect(bench.memory_.request_count() == expected_requests, message);
    };

    // Respond to the first request before waiting for the second, so this
    // drain also works while same-line bypass requests are serialized. Write
    // payloads already hold their data and ignore the response data.
    auto drain = [&](CacheBench &bench, size_t begin, size_t responses,
                     tlm::tlm_generic_payload *first,
                     tlm::tlm_generic_payload *second,
                     std::string_view message) {
      if (bench.memory_.request_count() <= begin) {
        Expect(false, message);
        return;
      }
      bench.memory_.RespondAt(begin, first_data);
      if (!bench.WaitForMemoryRequests(begin + 2, 64)) {
        Expect(false, message);
        return;
      }
      bench.memory_.RespondAt(begin + 1, second_data);
      Expect(bench.WaitForCoreResponses(responses + 2, 64) &&
                 bench.core_.HasResponse(first) &&
                 bench.core_.HasResponse(second) &&
                 PayloadData(first) == first_data &&
                 PayloadData(second) == second_data,
             message);
    };

    // Two same-line non-atomic bypass requests overlap and reach memory in
    // issue order; each read gets its own response data.
    auto expect_overlap = [&](bool first_is_write, bool second_is_write,
                              std::string_view message) {
      auto &bench = same_line_bypass_overlap_on_bench_;
      const size_t begin = bench.memory_.request_count();
      const size_t responses = bench.core_.response_count();
      auto send = [&](bool is_write, uint64_t address,
                      const std::vector<uint8_t> &data) {
        return is_write ? bench.core_.SendWrite(address, data)
                        : bench.core_.SendRead(address, 4);
      };
      auto expect_request = [&](size_t index, bool is_write, uint64_t address,
                                const std::vector<uint8_t> &data) {
        if (is_write) {
          ExpectWriteRequest(bench, index, address, data, message);
        } else {
          ExpectReadRequest(bench, index, address, 4, message);
        }
      };
      auto *first = send(first_is_write, 0x1000, first_data);
      auto *second = send(second_is_write, 0x1004, second_data);
      const bool overlapped = bench.WaitForMemoryRequests(begin + 2, 32);
      Expect(overlapped, message);
      if (overlapped) {
        expect_request(begin, first_is_write, 0x1000, first_data);
        expect_request(begin + 1, second_is_write, 0x1004, second_data);
      }
      // Drain a serialized second request too, so later cases start clean.
      drain(bench, begin, responses, first, second, message);
    };

    expect_overlap(false, false, "same-line bypass read overlaps a read");
    expect_overlap(true, false, "same-line bypass read overlaps a write");
    expect_overlap(false, true, "same-line bypass write overlaps a read");
    expect_overlap(true, true, "same-line bypass write overlaps a write");

    {
      auto &bench = same_line_bypass_overlap_off_bench_;
      const size_t begin = bench.memory_.request_count();
      const size_t responses = bench.core_.response_count();
      auto *first = bench.core_.SendRead(0x1000, 4);
      auto *second = bench.core_.SendRead(0x1004, 4);
      bench.WaitForMemoryRequests(begin + 1, 32);
      expect_held(bench, begin + 1,
                  "default keeps same-line bypass requests serialized");
      drain(bench, begin, responses, first, second,
            "default same-line bypass reads complete");
    }

    {
      auto &bench = same_line_bypass_overlap_on_bench_;
      const size_t begin = bench.memory_.request_count();
      const size_t responses = bench.core_.response_count();
      auto *first = bench.core_.SendRead(0x1000, 4);
      auto *second = bench.core_.SendAtomic(0x1004, operand,
                                            simtix::AtomicExtension::Op::kAdd);
      bench.WaitForMemoryRequests(begin + 1, 32);
      expect_held(bench, begin + 1,
                  "a same-line bypass atomic waits for an older bypass read");
      drain(bench, begin, responses, first, second,
            "same-line bypass read and atomic complete");
    }

    {
      auto &bench = same_line_bypass_overlap_on_bench_;
      const size_t begin = bench.memory_.request_count();
      const size_t responses = bench.core_.response_count();
      auto *first = bench.core_.SendAtomic(0x1000, operand,
                                           simtix::AtomicExtension::Op::kAdd);
      auto *second = bench.core_.SendRead(0x1004, 4);
      bench.WaitForMemoryRequests(begin + 1, 32);
      expect_held(bench, begin + 1,
                  "a same-line bypass read waits for an older bypass atomic");
      drain(bench, begin, responses, first, second,
            "the read issues after the older atomic completes");
    }

    // Hold the atomic response to check forwarding order; the memory mock
    // does not execute the atomic operation.
    {
      auto &bench = same_line_bypass_overlap_on_bench_;
      const size_t begin = bench.memory_.request_count();
      const size_t responses = bench.core_.response_count();
      auto *atomic = bench.core_.SendAtomic(0x1000, operand,
                                            simtix::AtomicExtension::Op::kAdd);
      const bool issued = bench.WaitForMemoryRequests(begin + 1, 32);
      Expect(issued, "the older bypass atomic reaches memory");
      if (!issued) return;
      Expect(bench.memory_.RequestHasAtomicExtension(begin),
             "the older request retains its atomic metadata");
      auto *write = bench.core_.SendWrite(0x1000, second_data);
      expect_held(bench, begin + 1,
                  "a same-address bypass write waits for an older atomic");
      drain(bench, begin, responses, atomic, write,
            "the write completes after the older atomic is released");
      ExpectWriteRequest(bench, begin + 1, 0x1000, second_data,
                         "the released bypass write preserves its request");
    }

    // Both completion orders matter: an atomic must wait even when the only
    // remaining older same-line request is a write.
    for (bool read_completes_first : {false, true}) {
      auto &bench = same_line_bypass_overlap_on_bench_;
      const size_t begin = bench.memory_.request_count();
      const size_t responses = bench.core_.response_count();
      auto *read = bench.core_.SendRead(0x1000, 4);
      auto *write = bench.core_.SendWrite(0x1004, second_data);
      if (!bench.WaitForMemoryRequests(begin + 2, 32)) {
        Expect(false, "the read and write issue before the atomic");
        return;
      }
      auto *atomic = bench.core_.SendAtomic(0x1008, operand,
                                            simtix::AtomicExtension::Op::kAdd);
      expect_held(
          bench, begin + 2,
          "a same-line bypass atomic waits for the older read and write");
      if (read_completes_first) {
        bench.memory_.RespondAt(begin, first_data);
      } else {
        bench.memory_.RespondAt(begin + 1);
      }
      Expect(bench.WaitForCoreResponses(responses + 1, 64),
             "one of the older bypass requests completes");
      Expect(bench.core_.HasResponse(read_completes_first ? read : write),
             "the selected older bypass request has responded");
      expect_held(
          bench, begin + 2,
          read_completes_first
              ? "the atomic waits for the remaining same-line bypass write"
              : "the atomic waits for the remaining same-line bypass read");
      if (read_completes_first) {
        bench.memory_.RespondAt(begin + 1);
      } else {
        bench.memory_.RespondAt(begin, first_data);
      }
      const bool issued = bench.WaitForMemoryRequests(begin + 3, 64);
      Expect(issued, "the atomic issues after both older requests complete");
      if (!issued) return;
      bench.memory_.RespondAt(begin + 2, U32Bytes(7));
      Expect(bench.WaitForCoreResponses(responses + 3, 64) &&
                 bench.core_.HasResponse(read) &&
                 bench.core_.HasResponse(write) &&
                 bench.core_.HasResponse(atomic) &&
                 PayloadData(read) == first_data,
             "the read, write and atomic all complete");
    }
  }

  void TestMshrFullPipelineRefillDeadlock() {
    CacheModuleTester view(mshr_deadlock_bench_.cache_);
    const auto block_a = Sequence(16, 0x20);

    auto *first = mshr_deadlock_bench_.core_.SendRead(0x00, 4);
    Expect(mshr_deadlock_bench_.WaitForMemoryRequests(1),
           "deadlock regression first read miss reaches memory");
    ExpectReadRequest(mshr_deadlock_bench_, 0, 0x00, 16,
                      "deadlock regression first miss issues a block read");

    mshr_deadlock_bench_.core_.SendRead(0x10, 4);
    mshr_deadlock_bench_.core_.SendRead(0x20, 4);
    for (size_t i = 0; i < 8; ++i) {
      mshr_deadlock_bench_.AdvanceCycle();
    }

    auto mshr = view.Mshr();
    Expect(mshr.pending_refill_entries == 1,
           "deadlock regression keeps the only MSHR entry occupied");
    Expect(mshr_deadlock_bench_.memory_.request_count() == 1,
           "deadlock regression has no spare MSHR entry for later misses");

    mshr_deadlock_bench_.memory_.RespondAt(0, block_a);
    for (size_t i = 0; i < 32; ++i) {
      mshr_deadlock_bench_.AdvanceCycle();
    }

    Expect(mshr_deadlock_bench_.core_.HasResponse(first),
           "refill must make progress even when MSHR is full and later misses "
           "are already in the pipeline");
    Expect(mshr_deadlock_bench_.memory_.request_count() >= 2,
           "a later miss should issue after the first refill frees the MSHR");
    auto queues = view.Queues();
    Expect(queues.mem_resp == 0,
           "refill response should not remain stuck in the memory response "
           "queue");
  }

  void TestWriteResponseProgressWithBlockedRefills() {
    CacheModuleTester view(write_resp_hol_bench_.cache_);
    const auto refill_block = Sequence(16, 0x80);

    auto *read = write_resp_hol_bench_.core_.SendRead(0x40, 4);
    auto *second_read = write_resp_hol_bench_.core_.SendRead(0x60, 4);
    auto *third_read = write_resp_hol_bench_.core_.SendRead(0x80, 4);
    Expect(write_resp_hol_bench_.WaitForMemoryRequests(3, 32),
           "head-of-line regression read misses reach memory");
    ExpectReadRequest(write_resp_hol_bench_, 0, 0x40, 16,
                      "head-of-line regression first read miss is block "
                      "aligned");
    ExpectReadRequest(write_resp_hol_bench_, 1, 0x60, 16,
                      "head-of-line regression second read miss is block "
                      "aligned");

    write_resp_hol_bench_.core_.SendWrite(0x00, Sequence(4, 0x10));
    Expect(write_resp_hol_bench_.WaitForMemoryRequests(4, 32),
           "head-of-line regression first write reaches memory");
    ExpectWriteRequest(write_resp_hol_bench_, 3, 0x00,
                       LineWriteData(16, 0, Sequence(4, 0x10)),
                       "head-of-line regression first write is line masked",
                       LineWriteMask(16, 0, 4));

    write_resp_hol_bench_.core_.SendWrite(0x10, Sequence(4, 0x20));
    write_resp_hol_bench_.core_.SendWrite(0x20, Sequence(4, 0x30));
    bool write_buffer_input_full = false;
    for (size_t cycle = 0; cycle < 32; ++cycle) {
      const auto queues = view.Queues();
      if (queues.write_buffer_mem_req == 2) {
        write_buffer_input_full = true;
        break;
      }
      write_resp_hol_bench_.AdvanceCycle();
    }
    Expect(write_buffer_input_full,
           "head-of-line regression fills the cache-to-write-buffer queue");
    Expect(write_resp_hol_bench_.memory_.request_count() == 4,
           "queued writes wait for the only write-buffer entry");

    write_resp_hol_bench_.core_.SendWrite(0x30, Sequence(4, 0x40));
    write_resp_hol_bench_.core_.SendWrite(0x50, Sequence(4, 0x50));
    bool tag_pipeline_full = false;
    for (size_t cycle = 0; cycle < 32; ++cycle) {
      const auto queues = view.Queues();
      if (queues.tag_array_resp == 2) {
        tag_pipeline_full = true;
        break;
      }
      write_resp_hol_bench_.AdvanceCycle();
    }
    Expect(tag_pipeline_full,
           "head-of-line regression fills the tag-to-data pipeline");

    write_resp_hol_bench_.memory_.RespondAt(0, refill_block);
    write_resp_hol_bench_.memory_.RespondAt(1, refill_block);
    bool refill_responses_blocked = false;
    for (size_t cycle = 0; cycle < 32; ++cycle) {
      const auto queues = view.Queues();
      if (queues.mem_resp == 2 && queues.tag_array_resp == 2) {
        refill_responses_blocked = true;
        break;
      }
      write_resp_hol_bench_.AdvanceCycle();
    }
    Expect(refill_responses_blocked,
           "refills remain queued while tag output is full");

    // The third refill must stay ahead of the write ACK in the response FIFO.
    write_resp_hol_bench_.memory_.RespondAt(2, refill_block);
    write_resp_hol_bench_.memory_.RespondAt(3);
    auto *source = write_resp_hol_bench_.cache_.source();
    for (size_t delta = 0; delta < 8 && source->resp_port->num_available() < 2;
         ++delta) {
      wait(sc_core::SC_ZERO_TIME);
    }
    Expect(
        source->resp_port->num_available() == 2,
        "blocked refill and write ACK are both present in the response FIFO");
    tlm::tlm_generic_payload *head = nullptr;
    Expect(source->peek_resp_port->nb_peek(head) &&
               head == write_resp_hol_bench_.memory_.request(2),
           "blocked refill precedes the write ACK");

    view.AcceptMemResponse();
    wait(sc_core::SC_ZERO_TIME);
    Expect(view.Queues().mem_resp == 3 &&
               view.Queues().mem_response_slots_in_use == 3,
           "third refill occupies its reserved response slot");
    Expect(source->resp_port->num_available() == 1 &&
               source->peek_resp_port->nb_peek(head) &&
               head == write_resp_hol_bench_.memory_.request(3),
           "receiving the refill exposes the following ACK without reordering");

    view.AcceptMemResponse();
    wait(sc_core::SC_ZERO_TIME);
    Expect(view.Queues().write_buffer_mem_resp == 1,
           "following write ACK is routed exactly once");
    Expect(
        source->resp_port->num_available() == 0 && view.Queues().mem_resp == 3,
        "write ACK retires while the retained refill still waits");

    Expect(write_resp_hol_bench_.WaitForMemoryRequests(5, 32),
           "write ACK progresses independently of blocked refills and frees "
           "a write-buffer entry");

    size_t next_response = 4;
    bool drained = false;
    for (size_t cycle = 0; cycle < 256; ++cycle) {
      while (next_response < write_resp_hol_bench_.memory_.request_count()) {
        write_resp_hol_bench_.memory_.RespondAt(next_response++);
      }
      write_resp_hol_bench_.AdvanceCycle();
      const auto queues = view.Queues();
      const auto writes = view.WriteBufferState();
      if (write_resp_hol_bench_.core_.response_count() == 8 &&
          queues.mem_response_slots_in_use == 0 && queues.mem_resp == 0 &&
          queues.mem_inflight_packets == 0 &&
          queues.write_buffer_mem_req == 0 &&
          queues.write_buffer_mem_req_out == 0 &&
          queues.write_buffer_mem_resp == 0 && writes.pending_entries == 0 &&
          writes.inflight_entries == 0) {
        drained = true;
        break;
      }
    }
    Expect(drained,
           "retained refills and writes drain with all credits returned");
    for (auto *response : {read, second_read, third_read}) {
      Expect(write_resp_hol_bench_.core_.HasResponse(response) &&
                 PayloadData(response) == Slice(refill_block, 0, 4),
             "retained refill delivers the original read data");
    }
    if (drained) {
      TestMemResponseReservations(write_resp_hol_bench_, 5);
    }
  }

  void TestMemResponseReservations(CacheBench &bench, size_t credits) {
    CacheModuleTester view(bench.cache_);
    const size_t request_begin = bench.memory_.request_count();
    const size_t response_begin = bench.core_.response_count();
    std::vector<tlm::tlm_generic_payload *> requests;
    for (size_t i = 0; i <= credits; ++i) {
      const uint64_t address = 0x1000 + i * 16;
      requests.push_back(i == 0 || i == credits
                             ? bench.core_.SendWrite(
                                   address, Sequence(4, i == 0 ? 0x80 : 0xA0))
                             : bench.core_.SendRead(address, 4));
    }
    Expect(bench.WaitForMemoryRequests(request_begin + credits, 128),
           "bypass requests reserve the available response descriptors");
    Expect(bench.memory_.request(request_begin)->is_write() &&
               bench.memory_.RequestData(request_begin) == Sequence(4, 0x80),
           "uncached write uses the credited bypass path with original data");
    for (size_t cycle = 0; cycle < 16; ++cycle) {
      bench.AdvanceCycle();
    }
    Expect(bench.memory_.request_count() == request_begin + credits &&
               view.Queues().mem_response_slots_in_use == credits &&
               view.Queues().bypass_req == 1,
           "no-credit bypass write remains queued without memory side effects");

    bench.core_.SendWrite(0x90, Sequence(4, 0x70));
    Expect(
        bench.WaitForMemoryRequests(request_begin + credits + 1, 64),
        "write-buffer requests can issue while data-response credits are full");
    Expect(bench.memory_.request(request_begin + credits)->is_write(),
           "the write, not the unreserved bypass, uses the memory output");
    Expect(bench.WaitForCoreResponses(response_begin + 1, 32),
           "write acceptance returns its normal core response");

    for (size_t remaining = credits; remaining > 0; --remaining) {
      const size_t i = remaining - 1;
      bench.memory_.RespondAtWithStatus(
          request_begin + i,
          i == 1 ? tlm::TLM_GENERIC_ERROR_RESPONSE : tlm::TLM_OK_RESPONSE,
          Sequence(4, static_cast<uint8_t>(0x80 + i)));
    }
    bench.memory_.RespondAt(request_begin + credits);
    // TlmSource's default response FIFO holds 16 entries. Exercise its retry
    // path with a write ACK that cannot initially enter that FIFO.
    const size_t visible_responses = std::min<size_t>(credits + 1, 16);
    for (size_t delta = 0;
         delta < 8 &&
         bench.cache_.source()->resp_port->num_available() < visible_responses;
         ++delta) {
      wait(sc_core::SC_ZERO_TIME);
    }
    Expect(
        bench.cache_.source()->resp_port->num_available() == visible_responses,
        "reserved replies fill the bounded transport FIFO");
    for (size_t i = 0; i <= credits; ++i) {
      for (size_t delta = 0; delta < 8 && !view.HasMemoryResponse(); ++delta) {
        wait(sc_core::SC_ZERO_TIME);
      }
      view.AcceptMemResponse();
      wait(sc_core::SC_ZERO_TIME);
    }
    Expect(view.Queues().mem_resp == static_cast<int>(credits) &&
               view.Queues().mem_response_slots_in_use == credits &&
               view.Queues().write_buffer_mem_resp == 1 &&
               bench.cache_.source()->resp_port->num_available() == 0,
           "bounded data-response storage allows the following ACK to retire");

    Expect(bench.WaitForMemoryRequests(request_begin + credits + 2, 128),
           "a consumed response returns a credit to the queued bypass");
    Expect(bench.memory_.request(request_begin + credits + 1)->is_write() &&
               bench.memory_.RequestData(request_begin + credits + 1) ==
                   Sequence(4, 0xA0),
           "queued uncached write issues with its original data after credit "
           "return");
    bench.memory_.RespondAt(request_begin + credits + 1, Sequence(4, 0xA0));
    Expect(bench.WaitForCoreResponses(response_begin + credits + 2, 256),
           "all credited bypass responses reach the core");
    for (size_t j = 0; j < credits; ++j) {
      const size_t i = credits - j - 1;
      Expect(
          bench.core_.response(response_begin + 1 + j) == requests[i],
          "buffered bypass responses retain their return order and identity");
      Expect(
          requests[i]->get_response_status() ==
              (i == 1 ? tlm::TLM_GENERIC_ERROR_RESPONSE : tlm::TLM_OK_RESPONSE),
          "buffered bypass response preserves the memory status");
      if (i != 1) {
        Expect(PayloadData(requests[i]) ==
                   Sequence(4, static_cast<uint8_t>(0x80 + i)),
               "buffered bypass response preserves the memory data");
      }
    }
    Expect(
        bench.core_.response(response_begin + credits + 1) == requests.back() &&
            requests.back()->get_response_status() == tlm::TLM_OK_RESPONSE &&
            PayloadData(requests.back()) == Sequence(4, 0xA0),
        "the queued bypass completes once its reservation becomes available");
    const auto queues = view.Queues();
    Expect(queues.mem_resp == 0 && queues.mem_response_slots_in_use == 0 &&
               queues.mem_inflight_packets == 0,
           "bypass completion returns every response reservation");
  }

  void TestWriteBufferPressureDefersMshrReads() {
    CacheModuleTester view(write_buffer_pressure_bench_.cache_);

    write_buffer_pressure_bench_.core_.SendWrite(0x00, Sequence(4, 0x10));
    Expect(write_buffer_pressure_bench_.WaitForMemoryRequests(1),
           "pressure regression first write reaches memory");
    ExpectWriteRequest(write_buffer_pressure_bench_, 0, 0x00,
                       LineWriteData(16, 0, Sequence(4, 0x10)),
                       "pressure regression first write is line masked",
                       LineWriteMask(16, 0, 4));

    write_buffer_pressure_bench_.core_.SendWrite(0x10, Sequence(4, 0x20));
    bool write_buffer_input_blocked = false;
    for (size_t cycle = 0; cycle < 16; ++cycle) {
      const auto queues = view.Queues();
      const auto write_buffer = view.WriteBufferState();
      if (queues.write_buffer_mem_req == 1 &&
          write_buffer.inflight_entries == write_buffer.capacity) {
        write_buffer_input_blocked = true;
        break;
      }
      write_buffer_pressure_bench_.AdvanceCycle();
    }
    Expect(write_buffer_input_blocked,
           "pressure regression creates cache-to-write-buffer backpressure");
    Expect(write_buffer_pressure_bench_.memory_.request_count() == 1,
           "pressure regression second write waits for a write-buffer entry");

    write_buffer_pressure_bench_.core_.SendRead(0x40, 4);
    bool mshr_read_deferred = false;
    for (size_t cycle = 0; cycle < 16; ++cycle) {
      write_buffer_pressure_bench_.AdvanceCycle();
      const auto queues = view.Queues();
      if (queues.mshr_file_mem_req == 1 &&
          write_buffer_pressure_bench_.memory_.request_count() == 1) {
        mshr_read_deferred = true;
        break;
      }
      if (write_buffer_pressure_bench_.memory_.request_count() > 1) {
        break;
      }
    }
    Expect(mshr_read_deferred,
           "pressure regression defers MSHR reads while write-buffer input is "
           "backpressured");

    write_buffer_pressure_bench_.memory_.RespondAt(0);
    Expect(write_buffer_pressure_bench_.WaitForMemoryRequests(2, 32),
           "pressure regression write response frees the blocked write");
    ExpectWriteRequest(write_buffer_pressure_bench_, 1, 0x10,
                       LineWriteData(16, 0, Sequence(4, 0x20)),
                       "pressure regression waiting write issues before read",
                       LineWriteMask(16, 0, 4));
    Expect(write_buffer_pressure_bench_.WaitForMemoryRequests(3, 32),
           "pressure regression deferred read eventually reaches memory");
    ExpectReadRequest(write_buffer_pressure_bench_, 2, 0x40, 16,
                      "pressure regression read is issued after write-buffer "
                      "pressure clears");
  }

  void TestDirtyRefillsMakeForwardProgressUnderWriteBufferPressure() {
    CacheBench &bench = dirty_refill_deadlock_bench_;
    constexpr size_t kLineCount = 8;
    constexpr uint64_t kReplacementOffset = 0x80;

    for (size_t line = 0; line < kLineCount; ++line) {
      const uint64_t address = line * 16;
      (void)FillAndDirtyLine(bench, address,
                             Sequence(16, static_cast<uint8_t>(0x10 + line)), 0,
                             Sequence(4, static_cast<uint8_t>(0x80 + line)));
    }

    const size_t request_begin = bench.memory_.request_count();
    const size_t response_begin = bench.core_.response_count();
    for (size_t line = 0; line < kLineCount; ++line) {
      const uint64_t address = kReplacementOffset + line * 16;
      bench.core_.SendRead(address, 4);
    }

    size_t next_response = request_begin;
    size_t previous_request_count = request_begin;
    size_t stable_request_cycles = 0;
    bool responder_started = false;
    for (size_t cycle = 0; cycle < 512; ++cycle) {
      const size_t request_count = bench.memory_.request_count();
      if (!responder_started) {
        if (request_count == previous_request_count) {
          ++stable_request_cycles;
        } else {
          stable_request_cycles = 0;
          previous_request_count = request_count;
        }
        responder_started = request_count >= request_begin + kLineCount ||
                            stable_request_cycles >= 8;
      }

      while (responder_started &&
             next_response < bench.memory_.request_count()) {
        auto *request = bench.memory_.request(next_response);
        if (request->is_read()) {
          const uint8_t first =
              static_cast<uint8_t>(0x40 + (request->get_address() / 16));
          bench.memory_.RespondAt(next_response, Sequence(16, first));
        } else {
          bench.memory_.RespondAt(next_response);
        }
        ++next_response;
      }

      if (bench.core_.response_count() >= response_begin + kLineCount) {
        break;
      }
      bench.AdvanceCycle();
    }

    Expect(bench.core_.response_count() >= response_begin + kLineCount,
           "all dirty refills complete with ordered memory responses under "
           "write-buffer pressure");
  }

  // A write-back, write-no-allocate cache shares its write buffer between
  // dirty-victim reservations and write misses. If read misses could reserve
  // every entry, a write miss would wait in the data stage for an entry that
  // only their refills free, while the refills wait behind it in the
  // tag-to-data queue.
  void TestVictimReservationsLeaveAWriteBufferEntry() {
    CacheBench &bench = reserved_write_buffer_bench_;
    constexpr size_t kRequestCount = 4;
    const size_t request_begin = bench.memory_.request_count();
    const size_t response_begin = bench.core_.response_count();
    bench.core_.SendRead(0x00, 4);
    bench.core_.SendRead(0x10, 4);
    bench.core_.SendWrite(0x20, Sequence(4, 0x20));
    bench.core_.SendWrite(0x30, Sequence(4, 0x30));

    // Hold memory until both write misses have reached the data stage.
    for (size_t cycle = 0; cycle < 16; ++cycle) {
      bench.AdvanceCycle();
    }

    size_t next_response = request_begin;
    for (size_t cycle = 0; cycle < 256; ++cycle) {
      while (next_response < bench.memory_.request_count()) {
        auto *request = bench.memory_.request(next_response);
        if (request->is_read()) {
          bench.memory_.RespondAt(next_response, Sequence(16, 0x40));
        } else {
          bench.memory_.RespondAt(next_response);
        }
        ++next_response;
      }
      if (bench.core_.response_count() >= response_begin + kRequestCount) {
        break;
      }
      bench.AdvanceCycle();
    }

    Expect(bench.core_.response_count() >= response_begin + kRequestCount,
           "write misses complete while read misses hold victim "
           "reservations");
  }

  void TestBlockedReplayPreventsYoungerRefillEviction() {
    CacheModuleTester view(replay_hazard_refill_bench_.cache_);
    const auto block_a = Sequence(16, 0x10);
    const auto block_b = Sequence(16, 0x60);
    const auto block_c = Sequence(16, 0x70);
    const auto block_d = Sequence(16, 0x80);
    const auto patch = Sequence(4, 0xA0);

    auto *write_a = replay_hazard_refill_bench_.core_.SendWrite(0x04, patch);
    auto *read_a = replay_hazard_refill_bench_.core_.SendRead(0x04, 4);
    (void)read_a;
    Expect(replay_hazard_refill_bench_.WaitForMemoryRequests(1, 32),
           "first same-line miss reaches memory");
    ExpectReadRequest(replay_hazard_refill_bench_, 0, 0x00, 16,
                      "same-line replay regression first miss is block "
                      "aligned");

    auto *read_b = replay_hazard_refill_bench_.core_.SendRead(0x40, 4);
    (void)read_b;
    Expect(replay_hazard_refill_bench_.WaitForMemoryRequests(2, 32),
           "younger same-set miss reaches memory");
    ExpectReadRequest(replay_hazard_refill_bench_, 1, 0x40, 16,
                      "younger same-set miss is block aligned");

    auto *bypass = replay_hazard_refill_bench_.core_.SendAtomic(
        0x100, U32Bytes(1), simtix::AtomicExtension::Op::kAdd);
    Expect(replay_hazard_refill_bench_.WaitForMemoryRequests(3, 32),
           "non-cacheable atomic reaches memory before the replay write");
    auto *read_c = replay_hazard_refill_bench_.core_.SendRead(0x80, 4);
    auto *read_d = replay_hazard_refill_bench_.core_.SendRead(0xc0, 4);
    Expect(replay_hazard_refill_bench_.WaitForMemoryRequests(5, 32),
           "more same-set misses reach memory than pipeline response slots");

    replay_hazard_refill_bench_.memory_.RespondAt(0, block_a);
    Expect(replay_hazard_refill_bench_.WaitForCoreResponses(1, 32),
           "first write replay responds to the core");
    Expect(replay_hazard_refill_bench_.core_.HasResponse(write_a),
           "first write replay response is observed");
    Expect(replay_hazard_refill_bench_.WaitForMemoryRequests(6, 32),
           "write-through replay emits a writeback request");
    ExpectWriteRequest(replay_hazard_refill_bench_, 5, 0x00,
                       LineWriteData(16, 4, patch),
                       "write-through replay emits the patched line write",
                       LineWriteMask(16, 4, patch.size()));

    replay_hazard_refill_bench_.memory_.RespondAt(1, block_b);
    bool younger_refill_waits = false;
    for (size_t cycle = 0; cycle < 16; ++cycle) {
      const auto queues = view.Queues();
      if (queues.mem_resp == 1 &&
          !replay_hazard_refill_bench_.core_.HasResponse(read_a)) {
        younger_refill_waits = true;
        break;
      }
      replay_hazard_refill_bench_.AdvanceCycle();
    }
    Expect(younger_refill_waits,
           "younger same-set refill waits while same-line replay is blocked "
           "by the write-through response");

    // A bypass response and more refills arrive before the write ack. They
    // must not block the ack needed to release the older same-line replay.
    replay_hazard_refill_bench_.memory_.RespondAt(2, U32Bytes(7));
    replay_hazard_refill_bench_.memory_.RespondAt(3, block_c);
    replay_hazard_refill_bench_.memory_.RespondAt(4, block_d);
    replay_hazard_refill_bench_.memory_.RespondAt(5);
    Expect(replay_hazard_refill_bench_.WaitForCoreResponses(6, 128),
           "refills and bypass response cannot hide the replay's write ack");
    Expect(replay_hazard_refill_bench_.core_.HasResponse(read_a),
           "blocked same-line replay response is observed");
    Expect(PayloadData(read_a) == patch,
           "blocked same-line replay observes the older write replay");
    Expect(replay_hazard_refill_bench_.core_.HasResponse(read_b),
           "younger same-set refill response is observed");
    Expect(PayloadData(read_b) == Slice(block_b, 0, 4),
           "younger same-set refill returns its block data");
    Expect(replay_hazard_refill_bench_.core_.HasResponse(bypass),
           "bypass response completes despite the blocked refill");
    Expect(PayloadData(bypass) == U32Bytes(7),
           "bypass response preserves the returned atomic value");
    Expect(replay_hazard_refill_bench_.core_.HasResponse(read_c) &&
               replay_hazard_refill_bench_.core_.HasResponse(read_d),
           "all younger same-set refills complete");
    Expect(PayloadData(read_c) == Slice(block_c, 0, 4) &&
               PayloadData(read_d) == Slice(block_d, 0, 4),
           "all younger refills preserve their response data");
  }

  void TestRefillWaitsForReplayVisibility() {
    const auto block_a = Sequence(16, 0x30);
    const auto block_b = Sequence(16, 0x70);

    auto *read_a = replay_visibility_bench_.core_.SendRead(0x00, 4);
    auto *read_b = replay_visibility_bench_.core_.SendRead(0x40, 4);
    Expect(replay_visibility_bench_.WaitForMemoryRequests(2, 32),
           "same-set replay visibility regression misses reach memory");
    ExpectReadRequest(replay_visibility_bench_, 0, 0x00, 16,
                      "first same-set miss is block aligned");
    ExpectReadRequest(replay_visibility_bench_, 1, 0x40, 16,
                      "second same-set miss is block aligned");

    replay_visibility_bench_.memory_.RespondAt(0, block_a);
    replay_visibility_bench_.memory_.RespondAt(1, block_b);
    Expect(replay_visibility_bench_.WaitForCoreResponses(2, 64),
           "same-set refills wait for replay visibility before replacement");
    Expect(replay_visibility_bench_.core_.HasResponse(read_a),
           "first same-set replay response is observed");
    Expect(PayloadData(read_a) == Slice(block_a, 0, 4),
           "first same-set replay returns its block data");
    Expect(replay_visibility_bench_.core_.HasResponse(read_b),
           "second same-set replay response is observed");
    Expect(PayloadData(read_b) == Slice(block_b, 0, 4),
           "second same-set replay returns its block data");
  }

  void TestTagStagePriority() {
    CacheModuleTester view(tag_priority_bench_.cache_);
    const auto block_a = Sequence(16, 0x30);
    const auto block_b = Sequence(16, 0x50);

    auto *read_a = tag_priority_bench_.core_.SendRead(0x00, 4);
    auto *read_b = tag_priority_bench_.core_.SendRead(0x10, 4);
    (void)read_a;
    (void)read_b;
    Expect(tag_priority_bench_.WaitForMemoryRequests(2),
           "two independent read misses reach memory");
    ExpectReadRequest(tag_priority_bench_, 0, 0x00, 16,
                      "first priority read miss issues a block read");
    ExpectReadRequest(tag_priority_bench_, 1, 0x10, 16,
                      "second priority read miss issues a block read");

    tag_priority_bench_.memory_.RespondAt(0, block_a);
    tag_priority_bench_.memory_.RespondAt(1, block_b);
    tag_priority_bench_.core_.SendRead(0x20, 4);

    tag_priority_bench_.AdvanceCycle();
    tag_priority_bench_.AdvanceCycle();
    auto queues = view.Queues();
    Expect(queues.mem_resp == 1, "first refill waits in memory response queue");
    Expect(queues.core_req == 1,
           "new core request waits in core request queue");

    tag_priority_bench_.AdvanceCycle();
    queues = view.Queues();
    Expect(queues.tag_array_resp == 1,
           "first refill occupies the tag-to-data pipeline queue");
    Expect(queues.mem_resp == 1 && queues.mem_response_slots_in_use == 1,
           "second response occupies its reserved slot as first refill is "
           "consumed");
    Expect(queues.core_req == 1, "core request waits behind refill priority");

    tag_priority_bench_.AdvanceCycle();
    // Refill completion now publishes replay only after the data stage has
    // committed or cancelled its victim reservation.
    tag_priority_bench_.AdvanceCycle();
    queues = view.Queues();
    Expect(queues.mshr_file_replay == 1,
           "first refill completion produces a replay candidate");
    Expect(queues.mem_resp == 1,
           "second refill is queued before replay arbitration");
    Expect(queues.core_req == 1,
           "core request is queued before replay arbitration");

    tag_priority_bench_.AdvanceCycle();
    queues = view.Queues();
    Expect(queues.tag_array_resp == 1,
           "replay enters the tag-to-data pipeline after first refill commits");
    Expect(queues.mshr_file_replay == 0,
           "replay is consumed before refill and core request");
    Expect(queues.mem_resp == 1,
           "second refill remains queued when replay has priority");
    Expect(queues.core_req == 1,
           "core request remains queued when replay has priority");

    tag_priority_bench_.AdvanceCycle();
    queues = view.Queues();
    Expect(queues.core_resp == 1,
           "replay reaches the core-response queue before later traffic");
    Expect(queues.mem_resp == 1,
           "second refill remains queued while replay leaves data stage");
    Expect(queues.core_req == 1,
           "core request remains queued while replay leaves data stage");

    tag_priority_bench_.AdvanceCycle();
    queues = view.Queues();
    Expect(queues.tag_array_resp == 1,
           "second refill enters the tag-to-data pipeline after replay");
    Expect(queues.mem_resp == 0,
           "second refill is consumed before the waiting core request");
    Expect(queues.core_req == 1,
           "core request still waits while refill has priority");
  }

  std::optional<size_t> FindReadRequest(CacheBench &bench, size_t begin_index,
                                        uint64_t address, size_t size) {
    for (size_t index = begin_index; index < bench.memory_.request_count();
         ++index) {
      tlm::tlm_generic_payload *request = bench.memory_.request(index);
      if (request->is_read() && request->get_address() == address &&
          request->get_data_length() == size) {
        return index;
      }
    }
    return std::nullopt;
  }

  std::optional<size_t> FindWriteRequest(CacheBench &bench, size_t begin_index,
                                         uint64_t address, size_t size) {
    for (size_t index = begin_index; index < bench.memory_.request_count();
         ++index) {
      tlm::tlm_generic_payload *request = bench.memory_.request(index);
      if (request->is_write() && request->get_address() == address &&
          request->get_data_length() == size) {
        return index;
      }
    }
    return std::nullopt;
  }

  void CompleteReadAfterOlderSameLineWrite(
      CacheBench &bench, size_t write_request_index,
      tlm::tlm_generic_payload *read, size_t read_response_count,
      const std::vector<uint8_t> &old_block,
      const std::vector<uint8_t> &patched_block,
      const std::vector<uint8_t> &expected_read_data) {
    const uint64_t line_address = 0x00;
    const size_t block_size = old_block.size();
    const size_t read_request_begin = bench.memory_.request_count();
    bool read_request_responded = false;

    for (size_t cycle = 0; cycle < 12; ++cycle) {
      if (bench.core_.HasResponse(read)) {
        bench.memory_.RespondAt(write_request_index);
        Expect(PayloadData(read) == expected_read_data,
               "read forwarded before write ack observes older write");
        return;
      }

      const auto read_request =
          FindReadRequest(bench, read_request_begin, line_address, block_size);
      if (read_request.has_value()) {
        bench.memory_.RespondAt(*read_request, old_block);
        read_request_responded = true;
        break;
      }

      bench.AdvanceCycle();
    }

    bench.memory_.RespondAt(write_request_index);
    if (!read_request_responded) {
      for (size_t cycle = 0; cycle < 32; ++cycle) {
        if (bench.core_.HasResponse(read)) {
          break;
        }

        const auto read_request = FindReadRequest(bench, read_request_begin,
                                                  line_address, block_size);
        if (read_request.has_value()) {
          bench.memory_.RespondAt(*read_request, patched_block);
          read_request_responded = true;
          break;
        }

        bench.AdvanceCycle();
      }
    }

    Expect(bench.WaitForCoreResponses(read_response_count + 1, 64),
           "same-line read after older write returns to the core");
    Expect(bench.core_.HasResponse(read),
           "same-line read after older write response is observed");
    Expect(PayloadData(read) == expected_read_data,
           "same-line read after older write observes the written bytes");
  }

  void EvictLineWithRead(CacheBench &bench, uint64_t replacement_address,
                         const std::vector<uint8_t> &replacement_block) {
    const size_t request_index = bench.memory_.request_count();
    const size_t response_count = bench.core_.response_count();
    auto *replacement = bench.core_.SendRead(replacement_address, 4);

    Expect(bench.WaitForMemoryRequests(request_index + 1),
           "replacement read miss reaches memory");
    ExpectReadRequest(bench, request_index, replacement_address,
                      replacement_block.size(),
                      "replacement read miss issues a block read");

    bench.memory_.RespondAt(request_index, replacement_block);
    Expect(bench.WaitForCoreResponses(response_count + 1, 32),
           "replacement read response returns to core");
    Expect(bench.core_.HasResponse(replacement),
           "replacement read response is observed");
  }

  void TestReadMissObservesOlderSameLineWrite(CacheBench &bench,
                                              WriteMissPolicy write_miss_policy,
                                              WriteHitPolicy write_hit_policy) {
    const uint64_t line_address = 0x00;
    const uint64_t write_address = 0x04;
    const uint64_t replacement_address = 0x40;
    const auto old_block = Sequence(16, 0x10);
    const auto patch = Sequence(4, 0xA0);
    const auto patched_block = WithPatch(old_block, 4, patch);
    const auto replacement_block = Sequence(16, 0x50);

    size_t write_request_index = 0;

    if (write_miss_policy == WriteMissPolicy::kWriteNoAllocate) {
      write_request_index = bench.memory_.request_count();
      const size_t write_response_count = bench.core_.response_count();
      auto *write = bench.core_.SendWrite(write_address, patch);

      Expect(bench.WaitForCoreResponses(write_response_count + 1, 32),
             "write-no-allocate miss responds to the core");
      Expect(bench.core_.HasResponse(write),
             "write-no-allocate write response is observed");
      Expect(bench.WaitForMemoryRequests(write_request_index + 1),
             "write-no-allocate miss reaches memory");
      ExpectWriteRequest(bench, write_request_index, line_address,
                         LineWriteData(16, 4, patch),
                         "write-no-allocate miss emits the older write",
                         LineWriteMask(16, 4, patch.size()));
    } else {
      FillLineWithRead(bench, line_address, old_block);

      const size_t write_response_count = bench.core_.response_count();
      write_request_index = bench.memory_.request_count();
      auto *write = bench.core_.SendWrite(write_address, patch);
      Expect(bench.WaitForCoreResponses(write_response_count + 1, 32),
             "write hit responds to the core");
      Expect(bench.core_.HasResponse(write), "write hit response is observed");

      if (write_hit_policy == WriteHitPolicy::kWriteThrough) {
        Expect(bench.WaitForMemoryRequests(write_request_index + 1),
               "write-through hit reaches memory");
        ExpectWriteRequest(bench, write_request_index, line_address,
                           LineWriteData(16, 4, patch),
                           "write-through hit emits the older write",
                           LineWriteMask(16, 4, patch.size()));
        EvictLineWithRead(bench, replacement_address, replacement_block);
      } else {
        write_request_index = bench.memory_.request_count() + 1;
        EvictLineWithRead(bench, replacement_address, replacement_block);
        Expect(bench.WaitForMemoryRequests(write_request_index + 1, 32),
               "dirty victim writeback reaches memory");
        ExpectWriteRequest(bench, write_request_index, line_address,
                           patched_block,
                           "dirty victim writeback emits the older write",
                           AllEnabledMask(patched_block.size()));
      }
    }

    const size_t read_response_count = bench.core_.response_count();
    auto *read = bench.core_.SendRead(write_address, patch.size());
    CompleteReadAfterOlderSameLineWrite(bench, write_request_index, read,
                                        read_response_count, old_block,
                                        patched_block, patch);
  }

  void TestWriteNoAllocateStalledMissFencesSameLineRead() {
    CacheBench &bench = wna_stalled_hazard_bench_;
    CacheModuleTester view(bench.cache_);
    const uint64_t line_address = 0x00;
    const uint64_t write_address = 0x04;
    const auto old_block = Sequence(16, 0x10);
    const auto patch = Sequence(4, 0xA0);

    auto *write = bench.core_.SendWrite(write_address, patch);
    bool write_reached_data_stage = false;
    for (size_t cycle = 0; cycle < 16; ++cycle) {
      bench.AdvanceCycle();
      if (view.Queues().tag_array_resp == 1) {
        write_reached_data_stage = true;
        break;
      }
    }
    Expect(write_reached_data_stage,
           "write-no-allocate miss reaches the data-stage queue");

    view.FillCoreResponseQueueWithTestPackets(0x1000);
    const size_t request_begin = bench.memory_.request_count();
    const size_t response_begin = bench.core_.response_count();
    auto *read = bench.core_.SendRead(write_address, patch.size());
    wait(sc_core::SC_ZERO_TIME);

    view.AcceptCoreRequest();
    view.AccessDataArrayStage();
    view.AccessTagArrayStage();
    view.SendMemRequest();

    bool early_read_responded = false;
    const auto early_read =
        FindReadRequest(bench, request_begin, line_address, old_block.size());
    if (early_read.has_value()) {
      bench.memory_.RespondAt(*early_read, old_block);
      early_read_responded = true;
    }

    view.ClearCoreResponseQueue();

    std::optional<size_t> write_request;
    for (size_t cycle = 0; cycle < 64; ++cycle) {
      write_request = FindWriteRequest(bench, request_begin, line_address,
                                       old_block.size());
      if (write_request.has_value()) {
        break;
      }
      bench.AdvanceCycle();
    }
    Expect(write_request.has_value(),
           "stalled write-no-allocate miss eventually reaches memory");
    if (write_request.has_value()) {
      ExpectWriteRequest(bench, *write_request, line_address,
                         LineWriteData(old_block.size(), 4, patch),
                         "stalled write-no-allocate miss emits older write",
                         LineWriteMask(old_block.size(), 4, patch.size()));
      bench.memory_.RespondAt(*write_request);
    }

    if (!early_read_responded) {
      for (size_t cycle = 0; cycle < 64; ++cycle) {
        const auto read_request = FindReadRequest(
            bench, request_begin, line_address, old_block.size());
        if (read_request.has_value()) {
          bench.memory_.RespondAt(*read_request,
                                  WithPatch(old_block, 4, patch));
          break;
        }
        bench.AdvanceCycle();
      }
    }

    Expect(bench.WaitForCoreResponses(response_begin + 2, 64),
           "same-line read after stalled write-no-allocate miss returns");
    Expect(bench.core_.HasResponse(write),
           "stalled write-no-allocate core write response is observed");
    Expect(bench.core_.HasResponse(read),
           "same-line read after stalled write-no-allocate miss is observed");
    Expect(PayloadData(read) == patch,
           "same-line read after stalled write-no-allocate miss is not stale");
  }

  void TestDirtyVictimStalledWritebackFencesSameLineRead() {
    CacheBench &bench = dirty_victim_stalled_hazard_bench_;
    CacheModuleTester view(bench.cache_);
    const uint64_t victim_address = 0x00;
    const uint64_t replacement_address = 0x40;
    const auto old_block = Sequence(16, 0x20);
    const auto patch = Sequence(4, 0xB0);
    const auto dirty_block = WithPatch(old_block, 4, patch);
    const auto replacement_block = Sequence(16, 0x60);

    FillLineWithRead(bench, victim_address, old_block);

    auto *write = bench.core_.SendWrite(victim_address + 4, patch);
    Expect(bench.WaitForCoreResponses(2, 32),
           "dirty-victim setup write hit returns to core");
    Expect(bench.core_.HasResponse(write),
           "dirty-victim setup write response is observed");

    auto *replacement = bench.core_.SendRead(replacement_address, 4);
    const size_t replacement_request = bench.memory_.request_count();
    Expect(bench.WaitForMemoryRequests(replacement_request + 1, 32),
           "dirty-victim replacement miss reaches memory");
    ExpectReadRequest(bench, replacement_request, replacement_address, 16,
                      "dirty-victim replacement miss issues a block read");
    bench.memory_.RespondAt(replacement_request, replacement_block);

    bool refill_reached_data_stage = false;
    for (size_t cycle = 0; cycle < 16; ++cycle) {
      bench.AdvanceCycle();
      if (view.Queues().tag_array_resp == 1) {
        refill_reached_data_stage = true;
        break;
      }
    }
    Expect(refill_reached_data_stage,
           "dirty-victim refill reaches the data-stage queue");

    view.FillWriteBufferInputQueueWithTestPackets(0x2000);
    const size_t request_begin = bench.memory_.request_count();
    const size_t response_begin = bench.core_.response_count();
    auto *read = bench.core_.SendRead(victim_address + 4, patch.size());
    wait(sc_core::SC_ZERO_TIME);

    view.AcceptCoreRequest();
    view.AccessDataArrayStage();
    view.AccessTagArrayStage();
    view.SendMemRequest();

    bool early_read_responded = false;
    const auto early_read =
        FindReadRequest(bench, request_begin, victim_address, old_block.size());
    if (early_read.has_value()) {
      bench.memory_.RespondAt(*early_read, old_block);
      early_read_responded = true;
    }

    view.ClearWriteBufferInputQueue();

    std::optional<size_t> writeback_request;
    for (size_t cycle = 0; cycle < 64; ++cycle) {
      writeback_request = FindWriteRequest(bench, request_begin, victim_address,
                                           old_block.size());
      if (writeback_request.has_value()) {
        break;
      }
      bench.AdvanceCycle();
    }
    Expect(writeback_request.has_value(),
           "stalled dirty-victim writeback eventually reaches memory");
    if (writeback_request.has_value()) {
      ExpectWriteRequest(bench, *writeback_request, victim_address, dirty_block,
                         "stalled dirty-victim writeback emits older data",
                         AllEnabledMask(dirty_block.size()));
      bench.memory_.RespondAt(*writeback_request);
    }

    if (!early_read_responded) {
      for (size_t cycle = 0; cycle < 64; ++cycle) {
        const auto read_request = FindReadRequest(
            bench, request_begin, victim_address, old_block.size());
        if (read_request.has_value()) {
          bench.memory_.RespondAt(*read_request, dirty_block);
          break;
        }
        bench.AdvanceCycle();
      }
    }

    Expect(bench.WaitForCoreResponses(response_begin + 2, 64),
           "same-line read after stalled dirty-victim writeback returns");
    Expect(bench.core_.HasResponse(replacement),
           "dirty-victim replacement response is observed");
    Expect(bench.core_.HasResponse(read),
           "same-line read after stalled dirty-victim writeback is observed");
    Expect(PayloadData(read) == patch,
           "same-line read after stalled dirty-victim writeback is not stale");
  }

  void TestWriteNoAllocateMissObservedAfterPendingRefill(
      CacheBench &bench, WriteHitPolicy write_hit_policy) {
    const uint64_t line_address = 0x00;
    const uint64_t access_address = 0x04;
    const auto old_block = Sequence(16, 0x10);
    const auto patch = Sequence(4, 0xA0);

    auto *older_read = bench.core_.SendRead(access_address, patch.size());
    Expect(bench.WaitForMemoryRequests(1),
           "read miss before the write reaches memory");
    ExpectReadRequest(bench, 0, line_address, old_block.size(),
                      "read miss before the write issues a block read");

    auto *write = bench.core_.SendWrite(access_address, patch);
    for (size_t cycle = 0; cycle < 16; ++cycle) {
      bench.AdvanceCycle();
    }
    Expect(bench.memory_.request_count() == 1,
           "write does not reach memory ahead of the pending refill");

    // Memory served the read first, so the refill carries the pre-write line.
    bench.memory_.RespondAt(0, old_block);
    for (size_t cycle = 0; cycle < 16; ++cycle) {
      bench.AdvanceCycle();
    }

    // Ack the write only after the refill had every chance to install.
    const auto line_writes = DrainWriteRequests(bench, 1, line_address);
    if (write_hit_policy == WriteHitPolicy::kWriteThrough) {
      Expect(line_writes.size() == 1,
             "write-through write reaches memory once after the refill");
      if (!line_writes.empty()) {
        ExpectObservedWrite(line_writes.front(), 4, patch,
                            "write-through write carries the written bytes");
      }
    } else {
      Expect(line_writes.empty(),
             "write-back write stays in the cache after the refill");
    }

    Expect(bench.core_.HasResponse(older_read),
           "read miss before the write responds to the core");
    Expect(PayloadData(older_read) == Slice(old_block, 4, patch.size()),
           "read miss before the write does not observe the younger write");
    Expect(bench.core_.HasResponse(write), "write response is observed");

    auto *younger_read = bench.core_.SendRead(access_address, patch.size());
    for (size_t cycle = 0; cycle < 32 && !bench.core_.HasResponse(younger_read);
         ++cycle) {
      bench.AdvanceCycle();
    }
    Expect(bench.core_.HasResponse(younger_read),
           "read after the completed write responds to the core");
    Expect(PayloadData(younger_read) == patch,
           "read after the completed write observes the written bytes");
  }

  /**
   * @brief Build a cache whose tag stage can run ahead of a stalled data stage.
   *
   * The queues hold more than a blocker and one refill, so a tag-stage update
   * can precede the refill's data-stage handling by several cycles.
   */
  static Param MakeStalledDataStageParam(WriteMissPolicy write_miss_policy,
                                         size_t mshr_subentries) {
    Param param = MakeParam(write_miss_policy, WriteHitPolicy::kWriteThrough, 1,
                            2, mshr_subentries, 1, kStalledDataStageQueueSize);
    param.cache_size_bytes = 128;
    return param;
  }

  /** @brief Install the lines later written by StallDataStage. */
  void FillDataStageBlockerLines(CacheBench &bench) {
    for (size_t index = 0; index < kDataStageBlockerWrites; ++index) {
      FillLineWithRead(bench, kDataStageBlockerBase + index * 0x10,
                       Sequence(16, 0x20));
    }
  }

  /**
   * @brief Stall the data stage until the blocking writes are acknowledged.
   *
   * One write-through hit occupies the only write-buffer entry, others fill the
   * write-buffer input queue, and the last one waits at the data-stage head.
   */
  void StallDataStage(CacheBench &bench) {
    CacheModuleTester view(bench.cache_);
    for (size_t index = 0; index < kDataStageBlockerWrites; ++index) {
      bench.core_.SendWrite(kDataStageBlockerBase + index * 0x10,
                            Sequence(4, 0x40));
      for (size_t cycle = 0; cycle < 8; ++cycle) {
        bench.AdvanceCycle();
      }
    }
    Expect(view.Queues().tag_array_resp == 1,
           "blocking write waits at the data-stage head");
    Expect(view.Queues().write_buffer_mem_req == kStalledDataStageQueueSize,
           "blocking writes fill the write-buffer input queue");
  }

  /** @brief Memory write contents captured before the cache reclaims them. */
  struct ObservedWrite {
    std::vector<uint8_t> data;
    std::vector<uint8_t> byte_enable;
  };

  void ExpectObservedWrite(const ObservedWrite &write, size_t offset,
                           const std::vector<uint8_t> &patch,
                           std::string_view message) {
    Expect(write.data == LineWriteData(write.data.size(), offset, patch),
           message);
    Expect(write.byte_enable ==
               LineWriteMask(write.data.size(), offset, patch.size()),
           message);
  }

  /**
   * @brief Acknowledge memory writes as they arrive.
   *
   * @return Writes that targeted `line_address`, in memory arrival order.
   */
  std::vector<ObservedWrite> DrainWriteRequests(CacheBench &bench,
                                                size_t begin_index,
                                                uint64_t line_address) {
    std::vector<ObservedWrite> line_writes;
    size_t next_request = begin_index;
    for (size_t cycle = 0; cycle < 128; ++cycle) {
      for (; next_request < bench.memory_.request_count(); ++next_request) {
        tlm::tlm_generic_payload *request = bench.memory_.request(next_request);
        if (!request->is_write()) {
          continue;
        }
        if (request->get_address() == line_address) {
          const uint8_t *byte_enable = request->get_byte_enable_ptr();
          line_writes.push_back(
              {PayloadData(request),
               byte_enable == nullptr
                   ? std::vector<uint8_t>{}
                   : std::vector<uint8_t>(
                         byte_enable,
                         byte_enable + request->get_byte_enable_length())});
        }
        bench.memory_.RespondAt(next_request);
      }
      bench.AdvanceCycle();
    }
    return line_writes;
  }

  void TestYoungerWriteCannotPassUnreplayedWrite(CacheBench &bench) {
    CacheModuleTester view(bench.cache_);
    const uint64_t line_address = 0x00;
    const uint64_t access_address = 0x04;
    const auto old_block = Sequence(16, 0x10);
    const auto older_patch = Sequence(4, 0xA0);
    const auto younger_patch = Sequence(4, 0xC0);

    FillDataStageBlockerLines(bench);
    const size_t refill_request = bench.memory_.request_count();
    auto *older_read = bench.core_.SendRead(access_address, older_patch.size());
    Expect(bench.WaitForMemoryRequests(refill_request + 1),
           "read miss reaches memory");

    auto *older_write = bench.core_.SendWrite(access_address, older_patch);
    for (size_t cycle = 0; cycle < 8; ++cycle) {
      bench.AdvanceCycle();
    }
    Expect(view.Mshr().tracked_sub_entries == 2,
           "older write waits in the MSHR entry of the read miss");

    StallDataStage(bench);

    // The full MSHR entry holds this write in the core queue until the refill
    // installs its tag.
    auto *younger_write = bench.core_.SendWrite(access_address, younger_patch);
    for (size_t cycle = 0; cycle < 8; ++cycle) {
      bench.AdvanceCycle();
    }
    bench.memory_.RespondAt(refill_request, old_block);
    for (size_t cycle = 0; cycle < 16; ++cycle) {
      bench.AdvanceCycle();
    }

    const auto line_writes =
        DrainWriteRequests(bench, refill_request + 1, line_address);
    Expect(bench.core_.HasResponse(older_read), "older read responds");
    Expect(PayloadData(older_read) == Slice(old_block, 4, older_patch.size()),
           "older read does not observe a younger write");
    Expect(bench.core_.HasResponse(older_write), "older write responds");
    Expect(bench.core_.HasResponse(younger_write), "younger write responds");

    Expect(line_writes.size() == 2, "both writes reach memory");
    if (line_writes.size() == 2) {
      ExpectObservedWrite(line_writes[0], 4, older_patch,
                          "older write reaches memory first");
      ExpectObservedWrite(line_writes[1], 4, younger_patch,
                          "younger write reaches memory last");
    }

    auto *younger_read =
        bench.core_.SendRead(access_address, younger_patch.size());
    for (size_t cycle = 0; cycle < 32 && !bench.core_.HasResponse(younger_read);
         ++cycle) {
      bench.AdvanceCycle();
    }
    Expect(bench.core_.HasResponse(younger_read), "younger read responds");
    Expect(PayloadData(younger_read) == younger_patch,
           "younger read observes the youngest write");
  }

  void TestYoungerRefillCannotEvictUnreplayedLine() {
    CacheBench &bench = refill_eviction_bench_;
    CacheModuleTester view(bench.cache_);
    // Both lines share a set of the direct-mapped cache.
    const uint64_t first_address = 0x04;
    const uint64_t second_address = 0x84;
    const auto first_block = Sequence(16, 0x10);
    const auto second_block = Sequence(16, 0x60);

    FillDataStageBlockerLines(bench);
    const size_t first_request = bench.memory_.request_count();
    auto *first_read = bench.core_.SendRead(first_address, 4);
    Expect(bench.WaitForMemoryRequests(first_request + 1),
           "first read miss reaches memory");
    auto *second_read = bench.core_.SendRead(second_address, 4);
    Expect(bench.WaitForMemoryRequests(first_request + 2),
           "second read miss reaches memory");

    StallDataStage(bench);

    bench.memory_.RespondAt(first_request, first_block);
    bench.memory_.RespondAt(first_request + 1, second_block);
    for (size_t cycle = 0; cycle < 16; ++cycle) {
      bench.AdvanceCycle();
    }

    // Replays assume their line stays installed, so stop here on a regression
    // to report it instead of aborting every remaining bench on that assertion.
    const bool first_line_cached = view.CachedLine(first_address).has_value();
    Expect(first_line_cached,
           "refill keeps the installed line until its read replays");
    if (!first_line_cached) {
      return;
    }

    DrainWriteRequests(bench, first_request + 2, 0x00);
    Expect(bench.core_.HasResponse(first_read), "first read responds");
    Expect(PayloadData(first_read) == Slice(first_block, 4, 4),
           "first read returns its refilled line");
    Expect(bench.core_.HasResponse(second_read), "second read responds");
    Expect(PayloadData(second_read) == Slice(second_block, 4, 4),
           "second read returns its refilled line");
  }

  static constexpr size_t kStalledDataStageQueueSize = 3;
  // One inflight write, a full write-buffer input queue, and the data-stage
  // head.
  static constexpr size_t kDataStageBlockerWrites =
      kStalledDataStageQueueSize + 2;
  static constexpr uint64_t kDataStageBlockerBase = 0x10;

  CacheBench mshr_deadlock_bench_;
  CacheBench write_resp_hol_bench_;
  CacheBench write_buffer_pressure_bench_;
  CacheBench response_capacity_bench_;
  CacheBench dirty_refill_deadlock_bench_;
  CacheBench reserved_write_buffer_bench_;
  CacheBench replay_hazard_refill_bench_;
  CacheBench replay_visibility_bench_;
  CacheBench tag_priority_bench_;
  CacheBench write_hazard_wt_wa_bench_;
  CacheBench write_hazard_wb_wa_bench_;
  CacheBench write_hazard_wt_wna_bench_;
  CacheBench write_hazard_wb_wna_bench_;
  CacheBench wna_stalled_hazard_bench_;
  CacheBench same_line_bypass_overlap_on_bench_;
  CacheBench packet_pool_overlap_bench_;
  CacheBench cached_same_address_bench_;
  CacheBench same_line_bypass_overlap_off_bench_;
  CacheBench dirty_victim_stalled_hazard_bench_;
  CacheBench wna_pending_refill_wt_bench_;
  CacheBench wna_pending_refill_wb_bench_;
  CacheBench wna_subentry_full_bench_;
  CacheBench wna_single_replay_bench_;
  CacheBench replay_order_wa_bench_;
  CacheBench replay_order_wna_bench_;
  CacheBench refill_eviction_bench_;
};

}  // namespace

int sc_main(int, char *[]) {
  CacheModuleHazardTestRunner tester("tester");
  sc_core::sc_start();
  return tester.failed() ? 1 : 0;
}
