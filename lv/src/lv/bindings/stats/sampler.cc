// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <liblv/binding.h>
#include <liblv/stats/sink.h>

#include <cmath>
#include <memory>
#include <optional>
#include <systemc>
#include <vector>

namespace lv::stats {
constexpr unsigned stages = sc_core::SC_PRE_TIMESTEP | sc_core::SC_PRE_STOP |
                            sc_core::SC_POST_END_OF_SIMULATION;

/// Delivers interval groups without scheduling activity in the simulation.
class Sampler final : private sc_core::sc_stage_callback_if {
 public:
  struct Param {
    int64_t period_cycles = 0;
    std::vector<std::string> select, exclude;
    LV_SCHEMA(Sampler, Param,
              LV_FIELD(period_cycles, "System clock cycles per interval"),
              LV_FIELD(select, "Statistics paths to sample"),
              LV_FIELD(exclude, "Statistics paths to omit from output"))
  };

  Sampler(const Group &root, sc_core::sc_clock *clock, const Param &param)
      : root_(root), param_(param) {
    if (!clock) LV_FATAL("Statistics sampling requires a clock");
    const auto cycles = param.period_cycles;
    if (cycles <= 0 ||
        clock->period().value() > sc_core::sc_max_time().value() / cycles)
      LV_FATAL("Invalid statistics sampling period: {} cycles", cycles);
    period_ = sc_core::sc_time::from_value(clock->period().value() * cycles);
  }
  Sampler(const Sampler &) = delete;
  Sampler &operator=(const Sampler &) = delete;
  ~Sampler() override {
    if (registered_) sc_core::sc_unregister_stage_callback(*this, stages);
  }

  /** @brief Every sink receives every interval, in the order they were added.
   */
  void add_sink(std::shared_ptr<Sink> sink) {
    if (selection_)
      LV_FATAL("Statistics sampling cannot add a sink once started");
    sinks_.push_back(std::move(sink));
  }

  void start() {
    if (selection_) LV_FATAL("Statistics sampling already started");
    if (sinks_.empty()) LV_FATAL("Statistics sampling requires a sink");
    selection_ = root_.select(param_.select, param_.exclude);
    previous_ = selection_->capture();
    pending_ = selection_->capture();
    delta_ = selection_->capture();
    for (const auto &sink : sinks_) sink->open(*selection_);
    begin_ = sc_core::sc_time_stamp();
    if (period_ <= sc_core::sc_max_time() - begin_) next_ = begin_ + period_;
    sc_core::sc_register_stage_callback(*this, stages);
    registered_ = true;
  }

  void stop() {
    if (!registered_) return;
    sample(true);
    sc_core::sc_unregister_stage_callback(*this, stages);
    registered_ = false;
  }

 private:
  void emit(sc_core::sc_time end, const Group &current) {
    current.subtract_into(*previous_, *delta_);
    // Every interval overwrites the same delta, so nothing may hold it, or a
    // handle into it, once a sink returns.
    for (size_t i = 0; i < sinks_.size(); ++i) {
      sinks_[i]->emit(begin_, end, *delta_);
      if (delta_->data_.use_count() != 1) {
        LV_FATAL(
            "Sink {} of the statistics sampler of {} every {} cycles, "
            "selecting {}, kept the interval past emit()",
            i, root_.name(), param_.period_cycles,
            fmt::format("{}", fmt::join(param_.select, ", ")));
      }
    }
    begin_ = end;
  }

  // Boundaries inside an idle gap all observe the same pending snapshot.
  void sample(bool final) {
    if (finished_) return;
    const auto now = sc_core::sc_time_stamp();
    if (ready_) {
      while (next_ && (*next_ < now || (!final && *next_ == now))) {
        emit(*next_, ready_ ? *pending_ : *previous_);
        if (ready_) std::swap(pending_, previous_);
        ready_ = false;
        next_.reset();
        if (period_ <= sc_core::sc_max_time() - begin_)
          next_ = begin_ + period_;
      }
    }
    if (final) {
      if (begin_ < now) {
        selection_->read_into(*pending_);
        emit(now, *pending_);
      }
      finished_ = true;
      for (const auto &sink : sinks_) sink->close();
    } else {
      ready_ =
          next_ && (!sc_core::sc_pending_activity_at_future_time() ||
                    *next_ - now <= sc_core::sc_time_to_pending_activity());
      if (ready_) selection_->read_into(*pending_);
    }
  }

  void stage_callback(const sc_core::sc_stage &stage) override {
    sample(stage != sc_core::SC_PRE_TIMESTEP);
  }

  Group root_;
  Param param_;
  std::vector<std::shared_ptr<Sink>> sinks_;
  sc_core::sc_time period_, begin_;
  std::optional<sc_core::sc_time> next_;
  std::optional<Selection> selection_;
  std::optional<Group> previous_, pending_, delta_;
  bool ready_ = false, finished_ = false, registered_ = false;
};

static void Validate(const sol::table &config) {
  for (const auto &[key, value] : config) {
    if (key.get_type() != sol::type::string)
      LV_FATAL("Statistics sampling options must be named");
    const auto name = key.as<std::string>();
    if (name != "period_cycles" && name != "select" && name != "exclude")
      LV_FATAL("Unknown statistics sampling option '{}'", name);
  }
  const sol::object period = config["period_cycles"];
  const double cycles =
      period.get_type() == sol::type::number ? period.as<double>() : 0;
  if (!(cycles > 0 && cycles < 0x1p63 && std::floor(cycles) == cycles))
    LV_FATAL("Statistics period_cycles must be a positive integer");
  for (const auto name : {"select", "exclude"}) {
    const sol::object paths = config[name];
    const bool required = std::string_view(name) == "select";
    if (!required && !paths.valid()) continue;
    if (paths.get_type() != sol::type::table)
      LV_FATAL("Statistics {} must be an array of paths", name);
    const auto list = paths.as<sol::table>();
    const auto size = list.size();
    size_t count = 0;
    for (const auto &[key, path] : list) {
      const auto i = key.get_type() == sol::type::number ? key.as<double>() : 0;
      if (i < 1 || i > size || i != std::floor(i) ||
          path.get_type() != sol::type::string ||
          path.as<std::string>().empty())
        LV_FATAL("Invalid path in statistics {}", name);
      ++count;
    }
    if ((required && !size) || count != size)
      LV_FATAL("Invalid statistics {} array", name);
  }
}

// Validate required fields before the schema parser converts Lua numbers.
Sampler::Param sol_lua_get(sol::types<Sampler::Param>, lua_State *L, int index,
                           sol::stack::record &tracking) {
  tracking.use(1);
  if (!lua_istable(L, index))
    LV_FATAL("Statistics sampling needs a parameter table");
  sol::table config(L, index);
  Validate(config);
  return lv::generic_parser<Sampler::Param>(config);
}

LV_BINDING(stats, Sink);

LV_BINDING(stats, Sampler)
    .set("validate", &Validate)
    .constructor<const Group &, sc_core::sc_clock *, const Sampler::Param &>(
        lv::params("root", "clock", "param"),
        lv::doc("Sample selected statistics over each interval of the given "
                "clock cycles."))
    .method("add_sink", &Sampler::add_sink, lv::params("sink"),
            lv::doc("Send each interval to a sink as well, before start()."))
    .method("start", &Sampler::start, lv::doc("Take the initial snapshot."))
    .method("stop", &Sampler::stop,
            lv::doc("Include activity through the current time."));
}  // namespace lv::stats
