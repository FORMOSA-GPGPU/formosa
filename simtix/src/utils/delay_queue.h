/*
 * SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <systemc.h>
#include <tlm_core/tlm_1/tlm_req_rsp/tlm_1_interfaces/tlm_core_ifs.h>

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "liblv/output.h"

namespace simtix {

// Cycle-accurate delay line between req_q and resp_q.
// Each item occupies batches_per_item consecutive batches. Without stalls,
// the last batch leaves latency + (batches_per_item - 1) * ticks_per_batch
// cycles after acceptance. Only that batch needs space downstream.
template <typename T>
class DelayQueue : public sc_module {
 public:
  sc_in<bool> SC_NAMED(clock);
  sc_port<tlm::tlm_nonblocking_get_if<T>> SC_NAMED(req_q);
  sc_port<tlm::tlm_nonblocking_put_if<T>> SC_NAMED(resp_q);

  DelayQueue(const sc_module_name &name, uint64_t latency,
             uint64_t ticks_per_batch, uint64_t batches_per_item = 1)
      : sc_module(name),
        latency_(latency),
        ticks_per_batch_(ticks_per_batch),
        batches_per_item_(batches_per_item),
        capacity_(ticks_per_batch == 0 ? 0 : latency / ticks_per_batch) {
    if (latency_ == 0 || ticks_per_batch_ == 0 || batches_per_item_ == 0) {
      LV_FATAL(
          "latency, ticks_per_batch and batches_per_item must be positive. "
          "latency={}, ticks_per_batch={}, batches_per_item={}",
          latency_, ticks_per_batch_, batches_per_item_);
    }
    if (latency_ % ticks_per_batch_ != 0) {
      LV_FATAL("latency must be a multiple of ticks_per_batch.");
    }
    queue_.reserve(capacity_);
    SC_METHOD(Tick);
    sensitive << clock.pos();
  }

 private:
  void Tick() {
    // A departing batch frees a slot for input in the same cycle.
    if (out_cnt_ < ticks_per_batch_ - 1) {
      ++out_cnt_;
    } else if (!queue_.empty() &&
               glb_cnt_ >= queue_.front().expected_output_time) {
      const auto &data = queue_.front().data;
      if (!data || resp_q->nb_put(*data)) {
        queue_.erase(queue_.begin());
        out_cnt_ = 0;
      }
    }

    if (in_cnt_ < ticks_per_batch_ - 1) {
      ++in_cnt_;
    } else if (queue_.size() < capacity_) {
      IssueBatch();
    }
    ++glb_cnt_;
  }

  void IssueBatch() {
    if (remaining_batches_ == 0) {
      if (!req_q->nb_get(current_)) return;
      remaining_batches_ = batches_per_item_;
    }
    queue_.push_back({std::nullopt, glb_cnt_ + latency_});
    --remaining_batches_;
    if (remaining_batches_ == 0) {
      queue_.back().data.emplace(std::move(current_));
    }
    in_cnt_ = 0;
  }

  struct QueueItem {
    std::optional<T> data;  // Only the final batch carries the item.
    uint64_t expected_output_time;
  };
  const uint64_t latency_;
  const uint64_t ticks_per_batch_;
  const uint64_t batches_per_item_;
  const uint64_t capacity_;  // In-flight batches.
  std::vector<QueueItem> queue_;
  T current_{};
  uint64_t remaining_batches_ = 0;
  uint64_t glb_cnt_ = 0;
  uint64_t in_cnt_ = 0;
  uint64_t out_cnt_ = 0;
};

}  // namespace simtix
