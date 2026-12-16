// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <liblv/binding.h>
#include <liblv/log.h>
#include <liblv/schema.h>
#include <liblv/statistics.h>
#include <systemc.h>
#include <tlm.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pass_through.h"

namespace dbg {

namespace {

using lv::stats::Expr;
using lv::stats::Group;
using lv::stats::Integer;
using lv::stats::Real;

// Statistics group of the transactions outside every named range.
constexpr const char *kOtherRange = "other";

// Requests in flight and responses awaiting their effective times that the
// monitor makes room for per link before the first of them arrives.
constexpr size_t kReservedPerLink = 64;

/**
 * @brief A map whose entries share one vector instead of a node each.
 *
 * A lookup scans the entries, which stays cheap for the few dozen requests a
 * monitor holds in flight. Neither insertion nor removal allocates while the
 * entries fit the reserved capacity; past it, the vector grows as usual.
 * Removal moves the last entry into the removed one's place, so the entries
 * keep no order.
 */
template <typename Key, typename Value>
class FlatMap {
 public:
  using value_type = std::pair<Key, Value>;
  using iterator = typename std::vector<value_type>::iterator;

  void reserve(size_t count) { entries_.reserve(count); }
  iterator end() { return entries_.end(); }

  iterator find(const Key &key) {
    return std::find_if(entries_.begin(), entries_.end(),
                        [&key](const value_type &entry) {
                          return entry.first == key;
                        });
  }

  /** @brief Inserts @p value under @p key unless the key is present. */
  std::pair<iterator, bool> try_emplace(const Key &key, const Value &value) {
    const iterator it = find(key);
    if (it != end()) return {it, false};
    entries_.emplace_back(key, value);
    return {std::prev(entries_.end()), true};
  }

  /** @brief Removes the entry at @p it, moving the last entry into its place.
   */
  void erase(iterator it) {
    if (it != std::prev(entries_.end())) *it = std::move(entries_.back());
    entries_.pop_back();
  }

 private:
  std::vector<value_type> entries_;
};

/**
 * @brief Counts the reads and writes that complete across its TLM links, by
 * named address range.
 *
 * The monitor sits on one link, or on several parallel links that it counts
 * together, such as the links of several initiators to one banked memory. A
 * transaction may cross only one of a monitor's links: one that reaches a
 * second link while still in flight on the first is fatal, so points along one
 * path take separate monitors.
 *
 * Each range has a statistics group, named after it, below the monitor's
 * group, which holds the sums over every range; transactions outside every
 * range count in the group "other". Without ranges, the monitor's group counts
 * every transaction itself and has no sub-groups. A transaction counts in the
 * range that holds its address once its response takes effect: its response
 * crosses its link as BEGIN_RESP, or as TLM_COMPLETED returned for BEGIN_REQ,
 * and its count, bytes and latency change at that call's effective time, after
 * its annotated delay. The latency runs from the request's effective time to
 * the response's, and the clock's period turns it into cycles. A response
 * whose effective time the simulation never reaches is not counted.
 *
 * Calls pass through dbg::PassThrough, so inserting the monitor consumes no
 * simulated time; a DMI request through it is refused. Its n-th incoming link
 * continues to the n-th target given to set_to(). At the end of elaboration,
 * the monitor makes room for kReservedPerLink requests in flight and as many
 * responses awaiting their effective times per link; within that room it
 * allocates no memory, and past it its storage grows at each new peak.
 */
class TrafficMonitor : public sc_module {
 public:
  /** @brief Target socket type that the outgoing socket binds to. */
  using Target = PassThrough::Target;

  /** @brief A named address range, as seen on the link. */
  struct Range {
    std::string name;
    uint64_t addr = 0;
    uint64_t size = 0;
    // clang-format off
    LV_SCHEMA(TrafficMonitor, Range,
              LV_FIELD(name, "Statistics group of the range"),
              LV_FIELD(addr, "First address of the range, as seen on the link"),
              LV_FIELD(size, "Size of the range in bytes (non-zero)"))
    // clang-format on
  };

  /** @brief The ranges that the monitor counts separately. */
  struct Param {
    std::vector<Range> ranges;
    // clang-format off
    LV_SCHEMA(TrafficMonitor, Param,
              LV_FIELD(ranges,
                       "Disjoint address ranges, each with its own statistics "
                       "group; the group 'other' counts the rest. Without "
                       "ranges, the monitor's group counts everything"))
    // clang-format on
  };

  /**
   * @brief Create a monitor.
   *
   * @param name Module name, which also names its statistics group.
   * @param param Named address ranges.
   */
  TrafficMonitor(const sc_module_name &name, const Param &param);

  /** @brief Return the incoming socket that initiators bind to. */
  PassThrough::TargetSocket *from() { return &link_.from; }

  /**
   * @brief Close the next link with a target.
   *
   * @param target Target socket that receives the calls of the initiator
   *     bound to `from` in the same order.
   */
  void set_to(Target *target) { link_.bind(target); }

  /** @brief Return the first target given to set_to(), or nullptr. */
  Target *to() const { return link_.target(); }

  /**
   * @brief Count latencies in cycles of @p clock.
   *
   * @param clock The clock whose period a cycle lasts.
   */
  void set_clock(sc_clock *clock);

  /** @brief Return the clock given to set_clock(), or nullptr. */
  sc_clock *clock() const { return clock_; }

  /** @brief Return the statistics group; copies share its statistics. */
  lv::stats::Group stats() const {
    return totals_ ? lv::stats::Group(*totals_)
                   : lv::stats::Group(range_stats_.front());
  }

 private:
  /**
   * @brief Read and write latencies in cycles of the monitor's clock.
   *
   * Over a sampling interval, a latency sum covers the transactions that
   * completed in it, each with its whole latency, even the part before the
   * interval began.
   */
  struct CycleFormulas {
    lv::stats::Group::Formula<lv::stats::Real> read_latency;
    lv::stats::Group::Formula<lv::stats::Real> write_latency;
    lv::stats::Group::Formula<lv::stats::Real> avg_read_latency;
    lv::stats::Group::Formula<lv::stats::Real> avg_write_latency;

    explicit CycleFormulas(lv::stats::Group *group);
    /** @brief Defines the formulas over the counts of @p group. */
    void Define(const lv::stats::Group &group, lv::stats::Real cycle_ps);
  };

  /** @brief The transactions one address range carried. */
  struct RangeStats : lv::stats::Group {
    Metric reads;
    Metric writes;
    Metric read_bytes;
    Metric write_bytes;
    Metric read_latency_ps;
    Metric write_latency_ps;
    CycleFormulas cycles;

    explicit RangeStats(const char *name);
  };

  /** @brief The monitor's group: the sums over its ranges, then the ranges. */
  struct TotalStats : lv::stats::Group {
    Formula<Integer> reads;
    Formula<Integer> writes;
    Formula<Integer> read_bytes;
    Formula<Integer> write_bytes;
    Formula<Integer> read_latency_ps;
    Formula<Integer> write_latency_ps;
    CycleFormulas cycles;

    explicit TotalStats(const char *name);
  };

  /** @brief A request whose response has not crossed the link yet. */
  struct Pending {
    RangeStats *range;
    bool is_read;
    lv::stats::Integer bytes;
    sc_time begin;
  };
  using PendingMap = FlatMap<const tlm::tlm_generic_payload *, Pending>;

  /** @brief A transaction whose response takes effect at @p at. */
  struct Completion {
    sc_time at;
    RangeStats *range;
    bool is_read;
    lv::stats::Integer bytes;
    lv::stats::Integer latency_ps;
  };
  /** @brief Orders the heap of completions by effective time, earliest first.
   */
  static bool Later(const Completion &a, const Completion &b) {
    return a.at > b.at;
  }

  void end_of_elaboration() override;
  void Observe(tlm::tlm_generic_payload &trans, const tlm::tlm_phase &phase,
               std::optional<tlm::tlm_sync_enum> status, const sc_time &at);
  void Request(tlm::tlm_generic_payload &trans, const sc_time &at);
  void Complete(tlm::tlm_generic_payload &trans, const sc_time &at);
  /** @brief Counts the completions whose effective time has come. */
  void Settle();
  static void Count(const Completion &completion);
  RangeStats *Classify(uint64_t addr);

  std::vector<Range> ranges_;
  // The sums over the named ranges and "other"; none without named ranges.
  std::optional<TotalStats> totals_;
  // One per range in ranges_ order, then "other", or without named ranges the
  // monitor's own group; a deque keeps each in place.
  std::deque<RangeStats> range_stats_;
  // Requests in flight, by payload: a payload is in flight at most once.
  PendingMap pending_;
  // Responses that take effect later, a heap by effective time; settle_ fires
  // at the earliest.
  std::vector<Completion> due_;
  sc_event settle_;
  sc_clock *clock_ = nullptr;
  PassThrough link_;
};

TrafficMonitor::CycleFormulas::CycleFormulas(Group *group)
    : read_latency(group, "read_latency",
                   "read_latency_ps in cycles of the clock. Over an interval, "
                   "divided by its cycles, it approaches the reads in flight "
                   "only while reads are short against the interval"),
      write_latency(group, "write_latency",
                    "write_latency_ps in cycles of the clock. Over an "
                    "interval, divided by its cycles, it approaches the writes "
                    "in flight only while writes are short against the "
                    "interval"),
      avg_read_latency(group, "avg_read_latency",
                       "Average cycles from a read's request to its response, "
                       "over the reads that completed"),
      avg_write_latency(group, "avg_write_latency",
                        "Average cycles from a write's request to its "
                        "response, over the writes that completed") {}

void TrafficMonitor::CycleFormulas::Define(const Group &group, Real cycle_ps) {
  const Expr reads = group.get("reads");
  const Expr writes = group.get("writes");
  const Expr read_ps = group.get("read_latency_ps");
  const Expr write_ps = group.get("write_latency_ps");
  read_latency = read_ps / cycle_ps;
  write_latency = write_ps / cycle_ps;
  avg_read_latency = read_ps / reads / cycle_ps;
  avg_write_latency = write_ps / writes / cycle_ps;
}

TrafficMonitor::RangeStats::RangeStats(const char *name)
    : Group(name),
      LV_STAT(reads, "Reads whose response took effect"),
      LV_STAT(writes, "Writes whose response took effect"),
      LV_STAT(read_bytes, "Bytes of the reads whose response took effect"),
      LV_STAT(write_bytes, "Bytes of the writes whose response took effect"),
      LV_STAT(read_latency_ps,
              "Sum over those reads of the time from request to response, "
              "annotated delays included (ps)"),
      LV_STAT(write_latency_ps,
              "Sum over those writes of the time from request to response, "
              "annotated delays included (ps)"),
      cycles(this) {}

TrafficMonitor::TotalStats::TotalStats(const char *name)
    : Group(name),
      LV_STAT(reads, "Reads whose response took effect, in every range"),
      LV_STAT(writes, "Writes whose response took effect, in every range"),
      LV_STAT(read_bytes, "Bytes of those reads, in every range"),
      LV_STAT(write_bytes, "Bytes of those writes, in every range"),
      LV_STAT(read_latency_ps,
              "Sum over those reads of the time from request to response, "
              "annotated delays included (ps)"),
      LV_STAT(write_latency_ps,
              "Sum over those writes of the time from request to response, "
              "annotated delays included (ps)"),
      cycles(this) {}

TrafficMonitor::TrafficMonitor(const sc_module_name &name, const Param &param)
    : sc_module(name),
      ranges_(param.ranges),
      link_(
          "link",
          [this](tlm::tlm_generic_payload &trans, const tlm::tlm_phase &phase,
                 std::optional<tlm::tlm_sync_enum> status, const sc_time &at) {
            Observe(trans, phase, status, at);
          }) {
  SC_METHOD(Settle);
  sensitive << settle_;
  dont_initialize();
  for (const auto &range : ranges_) {
    if (range.name == kOtherRange) {
      LV_FATAL("{}: the range name '{}' is reserved", this->name(),
               kOtherRange);
    }
    if (range.size == 0 || range.addr + (range.size - 1) < range.addr) {
      LV_FATAL("{}: range '{}' must be non-empty and must not wrap",
               this->name(), range.name);
    }
  }
  std::vector<const Range *> sorted;
  for (const auto &range : ranges_) sorted.push_back(&range);
  std::sort(sorted.begin(), sorted.end(), [](const Range *a, const Range *b) {
    return a->addr < b->addr;
  });
  for (size_t i = 1; i < sorted.size(); ++i) {
    const Range &previous = *sorted[i - 1];
    if (sorted[i]->addr - previous.addr < previous.size) {
      LV_FATAL("{}: ranges '{}' and '{}' overlap", this->name(), previous.name,
               sorted[i]->name);
    }
  }
  if (ranges_.empty()) {
    range_stats_.emplace_back(name);
    return;
  }
  totals_.emplace(name);
  // Group registration rejects empty, duplicate and malformed names.
  for (const auto &range : ranges_) {
    range_stats_.emplace_back(range.name.c_str());
    totals_->add_sub_group(&range_stats_.back());
  }
  range_stats_.emplace_back(kOtherRange);
  totals_->add_sub_group(&range_stats_.back());

  // Named lookups keep each range's name in the formulas.
  auto total = [this](const char *stat) {
    Expr expr = range_stats_.front().get(stat);
    for (size_t i = 1; i < range_stats_.size(); ++i) {
      expr = expr + range_stats_[i].get(stat);
    }
    return expr;
  };
  totals_->reads = total("reads");
  totals_->writes = total("writes");
  totals_->read_bytes = total("read_bytes");
  totals_->write_bytes = total("write_bytes");
  totals_->read_latency_ps = total("read_latency_ps");
  totals_->write_latency_ps = total("write_latency_ps");
}

void TrafficMonitor::set_clock(sc_clock *clock) {
  if (clock == nullptr) LV_FATAL("{}: needs a clock", name());
  clock_ = clock;
  const Real cycle_ps = clock->period().to_seconds() * 1e12;
  for (auto &range : range_stats_) range.cycles.Define(range, cycle_ps);
  if (totals_) totals_->cycles.Define(*totals_, cycle_ps);
}

void TrafficMonitor::end_of_elaboration() {
  if (clock_ == nullptr) {
    LV_FATAL("{}: needs a clock to count latencies in cycles", name());
  }
  const size_t reserved = kReservedPerLink * link_.from.size();
  pending_.reserve(reserved);
  due_.reserve(reserved);
}

void TrafficMonitor::Observe(tlm::tlm_generic_payload &trans,
                             const tlm::tlm_phase &phase,
                             std::optional<tlm::tlm_sync_enum> status,
                             const sc_time &at) {
  if (!status) {
    // A call: BEGIN_REQ goes forward and BEGIN_RESP backward.
    if (phase == tlm::BEGIN_REQ) {
      Request(trans, at);
    } else if (phase == tlm::BEGIN_RESP) {
      Complete(trans, at);
    }
  } else if (*status == tlm::TLM_UPDATED) {
    // A return that carries a later phase: the target responded at once.
    if (phase == tlm::BEGIN_RESP) Complete(trans, at);
  } else if (*status == tlm::TLM_COMPLETED) {
    // TLM_COMPLETED for BEGIN_REQ, or b_transport, implies the response;
    // for a later phase, the transaction has already responded.
    if (phase == tlm::BEGIN_REQ) Complete(trans, at);
  }
}

void TrafficMonitor::Request(tlm::tlm_generic_payload &trans,
                             const sc_time &at) {
  if (!trans.is_read() && !trans.is_write()) return;
  const Pending pending{Classify(trans.get_address()), trans.is_read(),
                        static_cast<Integer>(trans.get_data_length()), at};
  if (!pending_.try_emplace(&trans, pending).second) {
    LV_FATAL(
        "{}: request {:#x} arrived while its payload is still in flight "
        "across this monitor; a transaction may cross only one of a "
        "monitor's links, so points along one path take separate monitors",
        name(), trans.get_address());
  }
}

void TrafficMonitor::Complete(tlm::tlm_generic_payload &trans,
                              const sc_time &at) {
  const auto it = pending_.find(&trans);
  if (it == pending_.end()) {
    // An ignored command has no request to complete.
    if (!trans.is_read() && !trans.is_write()) return;
    LV_FATAL("{}: response {:#x} without a request", name(),
             trans.get_address());
  }
  const Pending pending = it->second;
  pending_.erase(it);
  // In ps whatever the time resolution, which may be coarser than a ps.
  const auto latency_ps = static_cast<Integer>(
      std::llround((at - pending.begin).to_seconds() * 1e12));
  const Completion completion{at, pending.range, pending.is_read, pending.bytes,
                              latency_ps};
  const sc_time now = sc_time_stamp();
  if (at <= now) {
    Count(completion);
    return;
  }
  // An annotated delay places the response later: count it then, in the
  // interval it takes effect in. A later notification keeps the earlier one.
  due_.push_back(completion);
  std::push_heap(due_.begin(), due_.end(), Later);
  settle_.notify(at - now);
}

void TrafficMonitor::Settle() {
  const sc_time now = sc_time_stamp();
  while (!due_.empty() && due_.front().at <= now) {
    std::pop_heap(due_.begin(), due_.end(), Later);
    Count(due_.back());
    due_.pop_back();
  }
  if (!due_.empty()) settle_.notify(due_.front().at - now);
}

void TrafficMonitor::Count(const Completion &completion) {
  RangeStats &range = *completion.range;
  if (completion.is_read) {
    range.reads++;
    range.read_bytes += completion.bytes;
    range.read_latency_ps += completion.latency_ps;
  } else {
    range.writes++;
    range.write_bytes += completion.bytes;
    range.write_latency_ps += completion.latency_ps;
  }
}

TrafficMonitor::RangeStats *TrafficMonitor::Classify(uint64_t addr) {
  for (size_t i = 0; i < ranges_.size(); ++i) {
    if (addr - ranges_[i].addr < ranges_[i].size) return &range_stats_[i];
  }
  return &range_stats_.back();
}

LV_BINDING(dbg, TrafficMonitor)
    .constructor(
        [](const char *name, const TrafficMonitor::Param &param) {
          return std::make_shared<TrafficMonitor>(name, param);
        },
        lv::params("name", "param"),
        lv::doc("Create a transparent monitor that counts the reads and "
                "writes completing across its links, their bytes and their "
                "latency, in total and per named address range"))
    .property("from", &TrafficMonitor::from,
              lv::doc("Incoming TLM target socket; each initiator bound to it "
                      "opens a link, and a transaction may cross only one "
                      "link of the monitor"))
    .property("to", &TrafficMonitor::to, &TrafficMonitor::set_to,
              lv::doc("Outgoing TLM target of the next link, in the order the "
                      "initiators bound to from"))
    .property("clock", &TrafficMonitor::clock, &TrafficMonitor::set_clock,
              lv::doc("Clock whose cycles the latency formulas count; "
                      "required"))
    .property("stats", &TrafficMonitor::stats,
              lv::doc("Statistics group: the sums over every range, then one "
                      "sub-group per range and 'other'; without ranges, the "
                      "counts themselves"));

}  // namespace
}  // namespace dbg
