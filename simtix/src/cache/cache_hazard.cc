// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <cassert>

#include "cache.h"

namespace simtix::cache {

namespace {

// Victim reservations hold escapes only in write-back caches, the only ones
// with dirty lines.
[[maybe_unused]] size_t DirtyVictimEscapes(const Param &p) {
  return p.write_hit_policy == WriteHitPolicy::kWriteBack
             ? p.victim_buffer_entries
             : 0;
}

/**
 * @brief Upper bound on lines with an active escape hazard in one cache.
 *
 * From increment to decrement, each escape occupies one finite slot: a memory
 * response credit, the bypass, tag, core-response or write-buffer input FIFO,
 * a write-buffer entry, or a dirty victim reservation. Update this sum when an
 * escape gains a new holder.
 *
 * @param p Cache parameters.
 * @return Maximum number of distinct lines in line_escape_hazards_.
 */
[[maybe_unused]] size_t MaxEscapeLines(const Param &p) {
  const size_t queue = p.pipeline_queue_size;
  const size_t response_credits = p.mshr_entries + queue;
  return response_credits + 4 * queue + p.write_buffer_entries +
         DirtyVictimEscapes(p);
}

/**
 * @brief Upper bound on active escapes on one line.
 *
 * A non-cacheable line holds only bypass escapes: response credits plus the
 * bypass, tag and core-response FIFOs. A cacheable line holds write and victim
 * escapes: the tag and write-buffer input FIFOs, write-buffer entries and
 * dirty victim reservations. A forwarded atomic to a cacheable line issues
 * only after the line drains, so it is then the line's only escape.
 *
 * @param p Cache parameters.
 * @return Maximum LineEscapeHazard::total.
 */
[[maybe_unused]] size_t MaxEscapesPerLine(const Param &p) {
  const size_t queue = p.pipeline_queue_size;
  const size_t bypass = p.mshr_entries + 4 * queue;
  const size_t cached =
      2 * queue + p.write_buffer_entries + DirtyVictimEscapes(p);
  return std::max(bypass, cached);
}

}  // namespace

/**
 * @brief Check whether an escape-path operation is active for a line.
 *
 * @param line_address Cache-line address to query.
 * @return true while a bypass or write-buffer request for the line is still in
 * flight.
 */
bool Cache::HasLineEscapeHazard(uint64_t line_address) const {
  const auto hazard = line_escape_hazards_.find(line_address);
  return hazard != line_escape_hazards_.end() && hazard->second.total != 0;
}

/**
 * @brief Check whether a packet must wait for older same-line escape traffic.
 *
 * @param packet Core-origin packet candidate for the tag-array path.
 * @return true when the packet's cache line has an active escape hazard.
 */
bool Cache::ShouldStallForLineEscapeHazard(const Packet *packet) const {
  assert(packet != nullptr);
  return HasLineEscapeHazard(ToLineAddress(packet->GetAddress()));
}

/**
 * @brief Check whether a bypass request must wait for older same-line escape
 * traffic.
 *
 * @param packet Core bypass request at the head of the core queue.
 * @return true when its line has an active escape hazard, unless
 * allow_same_line_bypass_overlap is set, the packet is not atomic, and every
 * active escape on the line is a non-atomic bypass request.
 */
bool Cache::ShouldStallBypassRequestForLineEscapeHazard(
    const Packet *packet) const {
  assert(packet != nullptr);
  const auto hazard =
      line_escape_hazards_.find(ToLineAddress(packet->GetAddress()));
  if (hazard == line_escape_hazards_.end()) return false;
  const bool only_non_atomic_bypass_active =
      hazard->second.non_atomic_bypass == hazard->second.total;
  const bool may_overlap = config_.allow_same_line_bypass_overlap &&
                           !packet->is_atomic && only_non_atomic_bypass_active;
  return !may_overlap;
}

void Cache::IncrementLineEscapeHazardForLine(uint64_t line_address) {
  auto &hazard = line_escape_hazards_[line_address];
  const size_t count = ++hazard.total;
  assert(line_escape_hazards_.size() <= MaxEscapeLines(config_));
  assert(hazard.total <= MaxEscapesPerLine(config_));
  MarkProgress("hazard_increment");
  SIMTIX_CACHE_LOG_DEBUG(name(), cache_log::Category::kHazard,
                         "event=increment reason=escape_begin pkt=none "
                         "line={:#x} count={}",
                         line_address, count);
}

/**
 * @brief Track a new escape-path operation until its response returns.
 *
 * @param packet Bypass or write-buffer packet that names the affected line.
 */
void Cache::IncrementLineEscapeHazard(const Packet *packet) {
  assert(packet != nullptr);
  const uint64_t line_address = ToLineAddress(packet->GetAddress());
  auto &hazard = line_escape_hazards_[line_address];
  const size_t count = ++hazard.total;
  if (packet->type == PacketType::kBypassCoreReq && !packet->is_atomic) {
    ++hazard.non_atomic_bypass;
  }
  assert(line_escape_hazards_.size() <= MaxEscapeLines(config_));
  assert(hazard.total <= MaxEscapesPerLine(config_));
  MarkProgress("hazard_increment");
  SIMTIX_CACHE_LOG_DEBUG(
      name(), cache_log::Category::kHazard,
      "event=increment reason=escape_begin pkt={} parent={} type={} cmd={} "
      "addr={:#x} line={:#x} count={}",
      packet->unique_id, cache_log::PacketParentId(packet),
      cache_log::PacketTypeName(packet->type),
      cache_log::PacketCommandName(packet), cache_log::PacketAddress(packet),
      line_address, count);
}

void Cache::DecrementLineEscapeHazardForLine(uint64_t line_address) {
  auto hazard = line_escape_hazards_.find(line_address);
  assert(hazard != line_escape_hazards_.end());
  assert(hazard->second.total > 0);
  --hazard->second.total;
  assert(hazard->second.non_atomic_bypass <= hazard->second.total);
  const size_t count = hazard->second.total;
  if (hazard->second.total == 0) {
    line_escape_hazards_.erase(hazard);
  }
  MarkProgress("hazard_decrement");
  SIMTIX_CACHE_LOG_DEBUG(name(), cache_log::Category::kHazard,
                         "event=decrement reason=escape_done pkt=none "
                         "line={:#x} count={}",
                         line_address, count);
}

/**
 * @brief Release one completed escape-path operation for its cache line.
 *
 * @param packet Completed bypass or write-buffer packet.
 */
void Cache::DecrementLineEscapeHazard(const Packet *packet) {
  assert(packet != nullptr);
  const uint64_t line_address = ToLineAddress(packet->GetAddress());
  auto hazard = line_escape_hazards_.find(line_address);
  assert(hazard != line_escape_hazards_.end());
  assert(hazard->second.total > 0);
  // The packet became kBypassCoreResp since the increment; is_atomic is
  // unchanged.
  if (packet->type == PacketType::kBypassCoreResp && !packet->is_atomic) {
    assert(hazard->second.non_atomic_bypass > 0);
    --hazard->second.non_atomic_bypass;
  }
  --hazard->second.total;
  assert(hazard->second.non_atomic_bypass <= hazard->second.total);
  const size_t count = hazard->second.total;
  if (hazard->second.total == 0) {
    line_escape_hazards_.erase(hazard);
  }
  MarkProgress("hazard_decrement");
  SIMTIX_CACHE_LOG_DEBUG(
      name(), cache_log::Category::kHazard,
      "event=decrement reason=escape_done pkt={} parent={} type={} cmd={} "
      "addr={:#x} line={:#x} count={}",
      packet->unique_id, cache_log::PacketParentId(packet),
      cache_log::PacketTypeName(packet->type),
      cache_log::PacketCommandName(packet), cache_log::PacketAddress(packet),
      line_address, count);
}

}  // namespace simtix::cache
