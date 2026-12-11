// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <liblv/binding.h>
#include <liblv/log.h>
#include <liblv/stats/sink.h>
#include <systemc.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lv::stats {
namespace {

// Quotes text as a JSON string, so any registered name keeps a line valid.
void AppendJsonString(std::string &out, const std::string &text) {
  out += '"';
  for (const char c : text) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      fmt::format_to(std::back_inserter(out), "\\u{:04x}",
                     static_cast<unsigned>(c));
    } else {
      out += c;
    }
  }
  out += '"';
}
}  // namespace

/**
 * @brief Writes intervals as JSON Lines: a header with the cycles of a clock
 * in the first interval and the paths of the outputs, then one object per
 * interval with its first cycle and a value per output, null where the value
 * is missing.
 *
 * With gate patterns, an interval is written only when a gate output is
 * nonzero or missing; other intervals are dropped. A sink writes the intervals
 * of one sampler, and a failed write is fatal.
 */
class JsonLinesSink final : public Sink {
 public:
  struct Param {
    std::string path;
    std::vector<std::string> gate;
    LV_SCHEMA(JsonLinesSink, Param, LV_FIELD(path, "File to write"),
              LV_FIELD(gate,
                       "Statistics paths of which one must change "
                       "for an interval to be written"))
  };

  JsonLinesSink(sc_clock *clock, const Param &param)
      : path_(param.path), gate_(param.gate) {
    if (!clock) LV_FATAL("JSON Lines sink {} needs a clock", path_);
    clock_period_ = clock->period();
  }

  // Sampling ended without close(); nothing is left to report a failure to.
  ~JsonLinesSink() override {
    if (file_) std::fclose(file_);
  }

  void open(const Selection &selection) override {
    // Its header lists the outputs of the sampler that opened it.
    if (selection_)
      LV_FATAL("A JSON Lines sink belongs to one sampler: {}", path_);
    selection_ = selection;
    const auto &outputs = selection.outputs();
    if (!gate_.empty()) {
      // A capture holds only the selected statistics, so the gate cannot
      // reach a statistic that is not written.
      const auto gate = selection.capture().select(gate_);
      for (const auto &gated : gate.outputs()) {
        for (size_t i = 0; i < outputs.size(); ++i) {
          if (outputs[i].path == gated.path) gated_.push_back(i);
        }
      }
      // An empty gate writes every interval, which a gate that matched
      // nothing must not turn into.
      if (gated_.empty()) {
        LV_FATAL("JSON Lines gate of {} matches no statistic: {}", path_,
                 fmt::format("{}", fmt::join(gate_, ", ")));
      }
    }
    file_ = std::fopen(path_.c_str(), "w");
    if (!file_) LV_FATAL("Cannot write statistics to {}", path_);
    // stdio would allocate its buffer on the first write, inside sampling.
    std::setvbuf(file_, buffer_.data(), _IOFBF, buffer_.size());
    header_tail_ = ",\"channels\":[";
    for (size_t i = 0; i < outputs.size(); ++i) {
      header_tail_ += i ? ",{\"path\":" : "{\"path\":";
      AppendJsonString(header_tail_, outputs[i].path);
      header_tail_ += '}';
    }
    header_tail_ += "]}\n";
    // Sampling callbacks reuse these buffers, so they allocate nothing.
    values_.reserve(outputs.size());
    const size_t header = kHeaderHead.size() + kMaxDigits + header_tail_.size();
    const size_t row = kRowHead.size() + kMaxDigits + kRowMid.size() +
                       outputs.size() * (kMaxValue + 1) + kRowTail.size();
    line_.reserve(std::max(header, row));
  }

  void emit(sc_time begin, sc_time end, const Group &delta) override {
    if (!file_) return;
    // The first interval spans a whole period unless sampling ended in it.
    if (!header_written_) WriteHeader(Cycles(end - begin));
    selection_->values(delta, values_);
    if (!Passes()) return;
    line_ = kRowHead;
    fmt::format_to(std::back_inserter(line_), "{}", Cycles(begin));
    line_ += kRowMid;
    for (size_t i = 0; i < values_.size(); ++i) {
      if (i) line_ += ',';
      if (std::isnan(values_[i])) {
        line_ += "null";
      } else {
        fmt::format_to(std::back_inserter(line_), "{}", values_[i]);
      }
    }
    line_ += kRowTail;
    Write();
  }

  void close() override {
    if (!file_) return;
    if (!header_written_) WriteHeader(0);
    const bool closed = std::fclose(file_) == 0;
    file_ = nullptr;
    if (!closed) LV_FATAL("Cannot finish statistics in {}", path_);
  }

 private:
  static constexpr std::string_view kHeaderHead = "{\"period_cycles\":";
  static constexpr std::string_view kRowHead = "{\"begin\":";
  static constexpr std::string_view kRowMid = ",\"values\":[";
  static constexpr std::string_view kRowTail = "]}\n";
  // Widest uint64_t, and widest shortest round-trip double such as
  // -2.2250738585072014e-308.
  static constexpr size_t kMaxDigits = 20, kMaxValue = 24;

  uint64_t Cycles(sc_time time) const {
    return time.value() / clock_period_.value();
  }

  void WriteHeader(uint64_t period_cycles) {
    line_ = kHeaderHead;
    fmt::format_to(std::back_inserter(line_), "{}", period_cycles);
    line_ += header_tail_;
    Write();
    header_written_ = true;
  }

  void Write() {
    if (std::fputs(line_.c_str(), file_) == EOF)
      LV_FATAL("Cannot write statistics to {}", path_);
  }

  bool Passes() const {
    if (gated_.empty()) return true;
    for (const size_t i : gated_) {
      if (std::isnan(values_[i]) || values_[i] != 0) return true;
    }
    return false;
  }

  std::string path_;
  sc_time clock_period_;
  std::vector<std::string> gate_;
  std::optional<Selection> selection_;
  std::vector<size_t> gated_;
  std::vector<Real> values_;
  std::string header_tail_;
  bool header_written_ = false;
  std::array<char, BUFSIZ> buffer_;
  // Declared after buffer_, so the destructor closes it first.
  std::FILE *file_ = nullptr;
  std::string line_;
};

static void Validate(const sol::table &config) {
  for (const auto &[key, value] : config) {
    if (key.get_type() != sol::type::string)
      LV_FATAL("JSON Lines sink options must be named");
    const auto name = key.as<std::string>();
    if (name != "path" && name != "gate")
      LV_FATAL("Unknown JSON Lines sink option '{}'", name);
  }
  const sol::object path = config["path"];
  if (path.get_type() != sol::type::string || path.as<std::string>().empty())
    LV_FATAL("JSON Lines sink path must name a file");
  const sol::object gate = config["gate"];
  if (!gate.valid()) return;
  if (gate.get_type() != sol::type::table)
    LV_FATAL("JSON Lines sink gate must be an array of paths");
  // Entries that the schema parser would skip are rejected, not dropped.
  const auto list = gate.as<sol::table>();
  const auto size = list.size();
  size_t count = 0;
  for (const auto &[key, entry] : list) {
    const auto i = key.get_type() == sol::type::number ? key.as<double>() : 0;
    if (i < 1 || i > size || i != std::floor(i) ||
        entry.get_type() != sol::type::string ||
        entry.as<std::string>().empty())
      LV_FATAL("Invalid path in JSON Lines sink gate");
    ++count;
  }
  if (count != size) LV_FATAL("Invalid JSON Lines sink gate array");
}

JsonLinesSink::Param sol_lua_get(sol::types<JsonLinesSink::Param>, lua_State *L,
                                 int index, sol::stack::record &tracking) {
  tracking.use(1);
  if (!lua_istable(L, index))
    LV_FATAL("A JSON Lines sink needs a parameter table");
  sol::table config(L, index);
  Validate(config);
  return lv::generic_parser<JsonLinesSink::Param>(config);
}

LV_BINDING_WITH_BASES(stats, JsonLinesSink, Sink)
    .set("validate", &Validate)
    // A Sink, as stats.Sampler:add_sink takes, not a derived userdata.
    .constructor(
        [](sc_clock *clock,
           const JsonLinesSink::Param &param) -> std::shared_ptr<Sink> {
          return std::make_shared<JsonLinesSink>(clock, param);
        },
        lv::params("clock", "param"),
        lv::doc("A stats.Sampler sink that writes JSON Lines to param.path: a "
                "header with period_cycles, the clock cycles of the first "
                "interval, and each output's path, then {begin, values} per "
                "interval, begin in cycles of the clock and null for a "
                "missing value. A sink serves one sampler. With param.gate "
                "patterns, as for stats.Group:select, an interval is written "
                "only when one of the statistics they select changed or is "
                "missing."));

}  // namespace lv::stats
