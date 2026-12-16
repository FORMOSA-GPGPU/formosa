// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <fmt/format.h>
#include <liblv/binding.h>
#include <liblv/log.h>
#include <liblv/stats/sink.h>
#include <liblv/trace.h>

#include <cmath>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "liblv/output.h"
#include "perfetto.h"

namespace lv::trace {

class LVDataSource : public perfetto::DataSource<LVDataSource> {
 public:
  // A burst of events, such as the track descriptors of a sampler, can fill
  // Perfetto's shared memory before its service, on another thread, drains
  // it. Wait for the service then, and drop data only if it frees no memory
  // for seconds.
  static constexpr perfetto::BufferExhaustedPolicy kBufferExhaustedPolicy =
      perfetto::BufferExhaustedPolicy::kStallThenDrop;
  void OnSetup(const SetupArgs &) override {}
  void OnStart(const StartArgs &) override {}
  void OnStop(const StopArgs &) override {}
};

}  // namespace lv::trace

PERFETTO_DECLARE_DATA_SOURCE_STATIC_MEMBERS(lv::trace::LVDataSource);
PERFETTO_DEFINE_DATA_SOURCE_STATIC_MEMBERS(lv::trace::LVDataSource);

namespace {

class TraceManager final {
 public:
  static void Initialize() {
    // Instanciate a static instance, calling the constructor on the first
    // reference. Destructor is called when program terminates.
    static TraceManager t;
  }

  // The manager, once a track has started tracing.
  static TraceManager *Started() { return started_; }

  // Stops tracing and writes the trace file. Returns how many times lv's trace
  // writer dropped data; later calls do nothing and return 0.
  uint64_t Finish() {
    if (finished_) return 0;
    finished_ = true;
    // lv writes its trace on this thread, so this writer's count covers it.
    // Data the tracing service loses later, in its central buffer, is not
    // counted.
    uint64_t drops = 0;
    lv::trace::LVDataSource::Trace(
        [&](lv::trace::LVDataSource::TraceContext ctx) {
          drops += ctx.drop_count();
          ctx.Flush();
        });
    // Stop tracing and read the trace data.
    session_->StopBlocking();

    if (!settings.streaming) {
      std::vector<char> trace_data(session_->ReadTraceBlocking());

      // Write the result into a file.
      std::ofstream output;
      output.open(CreateOutputPath(settings.output_prefix),
                  std::ios::out | std::ios::binary);
      output.write(trace_data.data(),
                   static_cast<std::streamsize>(trace_data.size()));
      output.close();
    }
    return drops;
  }

  static std::string DropWarning(uint64_t drops) {
    return fmt::format(
        "{}.pftrace is incomplete: lv's trace writer dropped data {} time(s) "
        "because Perfetto's shared memory buffer was full",
        settings.output_prefix, drops);
  }

  // Available settings.
  static struct Setting {
    bool streaming = true;
    uint32_t file_write_period_ms = 1000;
    uint32_t flush_period_ms = 250;
    sc_time flush_period_sc_time = SC_ZERO_TIME;  // No SystemC flush by default
    // Owned: Lua may collect the string it was set from.
    std::string output_prefix = "lv";
    uint32_t buffer_size_kb = 16384;
  } settings;

 private:
  SC_MODULE(Flusher) {
    SC_CTOR(Flusher, perfetto::TracingSession * session, sc_time period)
        : session_(session), period_(period) {
      SC_THREAD(Flush);
    }
    void Flush() {
      for (;;) {
        wait(period_);
        session_->FlushBlocking();
      }
    }
    perfetto::TracingSession *session_;
    sc_time period_;
  };

  TraceManager() {
    // Initialize Perfetto.
    perfetto::TracingInitArgs args;
    args.backends = perfetto::kInProcessBackend;
    perfetto::Tracing::Initialize(args);

    // Register our custom data source.
    perfetto::DataSourceDescriptor dsd;
    dsd.set_name("lv_source");
    lv::trace::LVDataSource::Register(dsd);

    // Configurations.
    perfetto::TraceConfig cfg;
    if (settings.streaming) {
      cfg.set_write_into_file(true);
      cfg.set_file_write_period_ms(settings.file_write_period_ms);
      // DISABLED refers to flushes before each file write; only in this mode
      // does Perfetto honour flush_period_ms.
      cfg.set_write_flush_mode(perfetto::TraceConfig::WRITE_FLUSH_DISABLED);
      cfg.set_flush_period_ms(settings.flush_period_ms);
      cfg.set_output_path(CreateOutputPath(settings.output_prefix));
    }

    auto *builtin = cfg.mutable_builtin_data_sources();
    builtin->set_disable_service_events(true);
    builtin->set_disable_clock_snapshotting(true);

    auto *buffer_cfg = cfg.add_buffers();
    buffer_cfg->set_size_kb(settings.buffer_size_kb);
    buffer_cfg->set_fill_policy(
        settings.streaming ? perfetto::TraceConfig::BufferConfig::RING_BUFFER
                           : perfetto::TraceConfig::BufferConfig::DISCARD);

    auto *ds_cfg = cfg.add_data_sources()->mutable_config();
    ds_cfg->set_name("lv_source");

    // Start tracing.
    session_ = perfetto::Tracing::NewTrace();
    session_->Setup(cfg);
    session_->StartBlocking();

    if (settings.streaming && settings.flush_period_sc_time != SC_ZERO_TIME) {
      // The flusher is a module, which SystemC creates only during
      // elaboration.
      if (sc_get_curr_simcontext()->elaboration_done()) {
        LV_WARNING(
            "Tracing started after elaboration, so it is not flushed every {} "
            "of simulated time",
            settings.flush_period_sc_time.to_string());
      } else {
        flusher_ = std::make_unique<Flusher>("flusher", session_.get(),
                                             settings.flush_period_sc_time);
      }
    }
    started_ = this;
  }

  // Completes the trace if lv::trace::Finish() was not called.
  ~TraceManager() {
    const uint64_t drops = Finish();
    if (drops != 0) {
      // This static is destroyed after the thread_local queue that Quill logs
      // through, so the warning bypasses the logger.
      fmt::print(stderr, "warning: {}\n", DropWarning(drops));
    }
  }

  static std::string CreateOutputPath(std::string_view prefix) {
    std::string output_path = fmt::format("{}.pftrace", prefix);
    try {
      if (std::filesystem::exists(output_path)) {
        std::filesystem::remove(output_path);
      }
    } catch (const std::filesystem::filesystem_error &err) {
    }
    return output_path;
  }

  static inline TraceManager *started_ = nullptr;
  std::unique_ptr<perfetto::TracingSession> session_;
  std::unique_ptr<Flusher> flusher_;
  bool finished_ = false;
};

TraceManager::Setting TraceManager::settings = TraceManager::Setting();

// Expose settings to the Lua interface.
void RegisterSettings() {
  using Setting = TraceManager::Setting;
  LV_BINDING(trace, Setting)
      .property("streaming", &Setting::streaming,
                lv::doc("Enable streaming trace writes."))
      .property("file_write_period_ms", &Setting::file_write_period_ms,
                lv::doc("Streaming file write period in milliseconds."))
      .property("flush_period_ms", &Setting::flush_period_ms,
                lv::doc("Perfetto flush period in milliseconds."))
      .property("flush_period_sc_time", &Setting::flush_period_sc_time,
                lv::doc("Optional SystemC-time flush period."))
      .property("output_prefix", &Setting::output_prefix,
                lv::doc("Trace output path prefix."))
      .property("buffer_size_kb", &Setting::buffer_size_kb,
                lv::doc("Trace buffer size in KiB."));

  LV_SCOPE(trace).value("settings", sol::var(std::ref(TraceManager::settings)),
                        lv::lua_type("trace.Setting"),
                        lv::doc("Global trace settings."));
}

// For globally unique UUID allocation.
uint64_t global_uuid = 1;

// Maps a parent track's name, such as a module's, to its UUID. The map owns
// the names: Lua passes views of strings that it may collect.
std::unordered_map<std::string, uint64_t> module_uuids;

uint64_t AllocateUuid() { return global_uuid++; }

// The rank of the next track under each track that shows its children in the
// order they were created.
std::unordered_map<uint64_t, int32_t> next_ranks;

// Writes the descriptor of a new track, under the track @p parent_uuid unless
// it is 0, and returns the new track's UUID. An empty description is left
// out. With @p ordered, the new track shows its children in the order they are
// created.
uint64_t WriteTrackDescriptor(std::string_view name, uint64_t parent_uuid,
                              bool is_counter, bool ordered,
                              std::string_view description = {}) {
  const uint64_t uuid = AllocateUuid();
  std::optional<int32_t> rank;
  if (const auto parent = next_ranks.find(parent_uuid);
      parent != next_ranks.end())
    rank = parent->second++;
  if (ordered) next_ranks.emplace(uuid, 0);
  lv::trace::LVDataSource::Trace(
      [&](lv::trace::LVDataSource::TraceContext ctx) {
        auto packet = ctx.NewTracePacket();
        packet->set_timestamp(0);
        auto *descriptor = packet->set_track_descriptor();
        if (parent_uuid != 0) descriptor->set_parent_uuid(parent_uuid);
        descriptor->set_uuid(uuid);
        descriptor->set_name(name.data(), name.size());
        if (!description.empty())
          descriptor->set_description(description.data(), description.size());
        if (is_counter) descriptor->set_counter();
        if (ordered) {
          descriptor->set_child_ordering(
              perfetto::protos::pbzero::TrackDescriptor::EXPLICIT);
        }
        if (rank) descriptor->set_sibling_order_rank(*rank);
      });
  return uuid;
}

uint64_t GetOrCreateMasterTrackUuid(std::string_view name) {
  auto it = module_uuids.find(std::string(name));
  if (it != module_uuids.end()) {
    return it->second;  // Track exists, return its uuid directly.
  }

  const uint64_t uuid = WriteTrackDescriptor(name, 0, false, false);
  module_uuids.emplace(name, uuid);

  // Flush to ensure track is created properly.
  lv::trace::LVDataSource::Trace([](lv::trace::LVDataSource::TraceContext ctx) {
    ctx.Flush();
  });
  return uuid;
}

}  // namespace

namespace lv::trace {

void Finish() {
  TraceManager *manager = TraceManager::Started();
  if (!manager) return;
  const uint64_t drops = manager->Finish();
  if (drops != 0) LV_WARNING("{}", TraceManager::DropWarning(drops));
}

Track CreateSubTrackWithName(std::string_view parent_name,
                             std::string_view name, bool is_counter) {
  if constexpr (!ENABLE_PERFETTO) return Track(false, false, 0);
  TraceManager::Initialize();
  // Tracks under the same name share one parent, which leaves their order to
  // the UI.
  return Track(
      true, is_counter,
      WriteTrackDescriptor(name, GetOrCreateMasterTrackUuid(parent_name),
                           is_counter, false));
}

Track NewModuleTrackImpl(sc_module *mod, std::string_view name,
                         bool is_counter) {
  return CreateSubTrackWithName(mod->name(), name, is_counter);
}

Track CreateTrack(std::string_view name) {
  if constexpr (!ENABLE_PERFETTO) return Track(false, false, 0);
  TraceManager::Initialize();
  return Track(true, false, WriteTrackDescriptor(name, 0, false, true));
}

Track CreateSubTrack(const Track &parent, std::string_view name,
                     bool is_counter, std::string_view description) {
  // Without Perfetto, or under a track Perfetto never saw, there is nothing
  // to attach to.
  if (parent.uuid() == 0) return Track(false, is_counter, 0);
  return Track(true, is_counter,
               WriteTrackDescriptor(name, parent.uuid(), is_counter,
                                    !is_counter, description));
}

namespace {

/**
 * @brief Writes each selected statistic as a counter track under a
 * "Statistics" track, with one level per stats group on its path.
 */
class CounterSink final : public stats::Sink {
 public:
  void open(const stats::Selection &selection) override {
    if (selection_) LV_FATAL("A counter sink belongs to one sampler");
    selection_ = selection;
    root_.emplace(CreateTrack("Statistics"));
    // Groups and statistics show in the order the outputs create them.
    for (const auto &output : selection.outputs()) {
      const Track *parent = &*root_;
      std::string key;
      for (const auto &group : output.groups) {
        key += group + ".";
        auto it = groups_.find(key);
        if (it == groups_.end())
          it =
              groups_.emplace(key, CreateSubTrack(*parent, group, false)).first;
        parent = &it->second;
      }
      std::string description = output.description;
      if (!output.formula.empty()) {
        if (!description.empty()) description += '\n';
        description += "Interval value = " + output.formula;
      }
      tracks_.push_back(
          CreateSubTrack(*parent, output.name, true, description));
    }
    // emit() alternates the two buffers.
    values_.reserve(tracks_.size());
    previous_.reserve(tracks_.size());
  }

  void emit(sc_time begin, sc_time, const stats::Group &delta) override {
    selection_->values(delta, values_);
    const auto timestamp = whole_ns(begin);
    for (size_t i = 0; i < values_.size(); ++i) {
      const auto value = values_[i];
      if (!previous_.empty() &&
          (previous_[i] == value ||
           (std::isnan(previous_[i]) && std::isnan(value))))
        continue;
      TraceCounter(tracks_[i], "stats", value, timestamp, {});
    }
    previous_.swap(values_);
  }

 private:
  std::optional<stats::Selection> selection_;
  std::optional<Track> root_;
  std::map<std::string, Track> groups_;
  std::vector<Track> tracks_;
  std::vector<double> previous_, values_;
};

template <typename Args>
void AddArgs(perfetto::protos::pbzero::TrackEvent *event, const Args &args) {
  for (const auto &[key, val] : args) {
    auto *arg = event->add_debug_annotations();
    arg->set_name(key.data(), key.size());

    std::visit(
        [&](auto &&v) {
          using T = std::decay_t<decltype(v)>;
          if constexpr (std::is_same_v<T, std::string>) {
            arg->set_string_value(v.data(), v.size());
          } else if constexpr (std::is_same_v<T, uint64_t>) {
            arg->set_uint_value(v);
          } else if constexpr (std::is_same_v<T, int64_t>) {
            arg->set_int_value(v);
          } else if constexpr (std::is_same_v<T, double>) {
            arg->set_double_value(v);
          } else if constexpr (std::is_same_v<T, bool>) {
            arg->set_bool_value(v);
          }
        },
        val);
  }
}

// Shared by the C++ macros and the Lua bindings, which hold their arguments in
// different containers. Callers check that the track is enabled.
template <typename Args>
void WriteSliceBegin(const Track &track, std::string_view category,
                     std::string_view name, uint64_t timestamp,
                     const Args &args) {
  lv::trace::LVDataSource::Trace(
      [&](lv::trace::LVDataSource::TraceContext ctx) {
        auto packet = ctx.NewTracePacket();
        packet->set_timestamp(timestamp);
        auto *event = packet->set_track_event();
        event->set_type(perfetto::protos::pbzero::TrackEvent::TYPE_SLICE_BEGIN);
        event->set_track_uuid(track.uuid());
        event->set_name(name.data(), name.size());
        event->add_categories(category.data(), category.size());
        AddArgs(event, args);
      });
}

template <typename Args>
void WriteInstant(const Track &track, std::string_view category,
                  std::string_view name, uint64_t timestamp, const Args &args) {
  lv::trace::LVDataSource::Trace(
      [&](lv::trace::LVDataSource::TraceContext ctx) {
        auto packet = ctx.NewTracePacket();
        packet->set_timestamp(timestamp);
        auto *event = packet->set_track_event();
        event->set_type(perfetto::protos::pbzero::TrackEvent::TYPE_INSTANT);
        event->set_track_uuid(track.uuid());
        event->add_categories(category.data(), category.size());
        event->set_name(name.data(), name.size());
        AddArgs(event, args);
      });
}

// Arguments come as an array of {key, value} pairs and are recorded in that
// order, which a Lua table's own keys would not keep. A pair whose value is nil
// is skipped. LuaJIT numbers are doubles; only exactly integral values become
// integers.
std::vector<std::pair<std::string, TraceArgType>> ToTraceArgs(
    const sol::table &table) {
  const size_t count = table.size();
  size_t fields = 0;
  for (const auto &field : table) {
    (void)field;
    ++fields;
  }
  if (fields != count) {
    LV_FATAL("trace arguments must be an array of {key, value} pairs");
  }
  std::vector<std::pair<std::string, TraceArgType>> entries;
  for (size_t i = 1; i <= count; ++i) {
    const sol::object entry = table[i];
    if (entry.get_type() != sol::type::table) {
      LV_FATAL("trace argument {} must be a {{key, value}} pair", i);
    }
    const sol::table pair = entry;
    const sol::object key = pair[1];
    const sol::object value = pair[2];
    if (key.get_type() != sol::type::string) {
      LV_FATAL("trace argument keys must be strings");
    }
    if (value.get_type() == sol::type::lua_nil) continue;
    TraceArgType arg;
    switch (value.get_type()) {
      case sol::type::string:
        arg = value.as<std::string>();
        break;
      case sol::type::boolean:
        arg = value.as<bool>();
        break;
      case sol::type::number: {
        const double number = value.as<double>();
        if (std::floor(number) == number && std::fabs(number) < 0x1p63) {
          arg = static_cast<int64_t>(number);
        } else {
          arg = number;
        }
        break;
      }
      default:
        LV_FATAL("trace argument '{}' must be a string, boolean or number",
                 key.as<std::string>());
    }
    entries.emplace_back(key.as<std::string>(), std::move(arg));
  }
  return entries;
}

}  // namespace

void TraceBeginImpl(const Track &track, std::string_view category,
                    std::string_view name, uint64_t timestamp,
                    std::initializer_list<TraceArg> args) {
  if (!track.enabled()) return;
  WriteSliceBegin(track, category, name, timestamp, args);
}

void TraceEndImpl(const Track &track, uint64_t timestamp) {
  if (!track.enabled()) return;
  lv::trace::LVDataSource::Trace(
      [&](lv::trace::LVDataSource::TraceContext ctx) {
        auto packet = ctx.NewTracePacket();
        packet->set_timestamp(timestamp);
        auto *event = packet->set_track_event();
        event->set_type(perfetto::protos::pbzero::TrackEvent::TYPE_SLICE_END);
        event->set_track_uuid(track.uuid());
      });
}

template <typename T>
void TraceCounter(const Track &track, std::string_view category, T val,
                  uint64_t timestamp, std::initializer_list<TraceArg> args) {
  static_assert(std::is_arithmetic_v<T>,
                "TraceCounter requires an arithmetic type");

  if (!track.enabled()) return;
  if (!track.is_counter()) {
    LV_WARNING("Track is not a counter track");
    return;
  }

  lv::trace::LVDataSource::Trace(
      [&](lv::trace::LVDataSource::TraceContext ctx) {
        auto packet = ctx.NewTracePacket();
        packet->set_timestamp(timestamp);
        auto *event = packet->set_track_event();
        event->set_type(perfetto::protos::pbzero::TrackEvent::TYPE_COUNTER);
        event->set_track_uuid(track.uuid());
        event->add_categories(category.data(), category.size());

        if constexpr (std::is_floating_point_v<T>) {
          event->set_double_counter_value(static_cast<double>(val));
        } else {
          event->set_counter_value(static_cast<int64_t>(val));
        }

        AddArgs(event, args);
      });
}

void TraceInstant(const Track &track, std::string_view category,
                  std::string_view name, uint64_t timestamp,
                  std::initializer_list<TraceArg> args) {
  if (!track.enabled()) return;
  WriteInstant(track, category, name, timestamp, args);
}

template void TraceCounter<int>(const Track &, std::string_view, int, uint64_t,
                                std::initializer_list<TraceArg>);
template void TraceCounter<uint32_t>(const Track &, std::string_view, uint32_t,
                                     uint64_t, std::initializer_list<TraceArg>);
template void TraceCounter<int64_t>(const Track &, std::string_view, int64_t,
                                    uint64_t, std::initializer_list<TraceArg>);
template void TraceCounter<uint64_t>(const Track &, std::string_view, uint64_t,
                                     uint64_t, std::initializer_list<TraceArg>);
template void TraceCounter<float>(const Track &, std::string_view, float,
                                  uint64_t, std::initializer_list<TraceArg>);
template void TraceCounter<double>(const Track &, std::string_view, double,
                                   uint64_t, std::initializer_list<TraceArg>);

void RegisterBindings() {
  RegisterSettings();
  LV_BINDING(trace, Track)
      .constructor(
          [](std::string_view name, bool is_counter) {
            return CreateSubTrackWithName("Lua", name, is_counter);
          },
          lv::params(lv::param("name"), lv::param("is_counter")),
          lv::doc("Create a Lua trace track."))
      .constructor(
          [](std::string_view name, bool is_counter, std::string_view parent) {
            return CreateSubTrackWithName(parent, name, is_counter);
          },
          lv::params(lv::param("name"), lv::param("is_counter"),
                     lv::param("parent")),
          lv::doc("Create a trace track under the named parent track, such as "
                  "a module's."));

  LV_SCOPE(trace)
      .function(
          "CounterSink",
          []() -> std::shared_ptr<stats::Sink> {
            return std::make_shared<CounterSink>();
          },
          lv::doc("Write interval statistics to Perfetto counter tracks."))
      .function(
          "event_begin",
          [](const Track &track, const char *category, const char *name) {
            LV_TRACE_BEGIN(track, category, name);
          },
          lv::params(lv::param("track"), lv::param("category"),
                     lv::param("name")),
          lv::doc("Begin a trace event on a track."))
      .function(
          "event_begin",
          [](const Track &track, const char *category, const char *name,
             const sol::table &args) {
            if (!track.enabled()) return;
            WriteSliceBegin(track, category, name, SC_TIMESTAMP_NS,
                            ToTraceArgs(args));
          },
          lv::params(lv::param("track"), lv::param("category"),
                     lv::param("name"), lv::param("args")),
          lv::doc(
              "Begin a trace event with arguments, an array of {key, value} "
              "pairs recorded in order; values are strings, booleans or "
              "numbers, and a pair with a nil value is skipped."))
      .function(
          "event_end",
          [](const Track &track) {
            LV_TRACE_END(track);
          },
          lv::params(lv::param("track")),
          lv::doc("End the current trace event on a track."))
      .function(
          "event_instant",
          [](const Track &track, const char *category, const char *name) {
            LV_TRACE_INSTANT(track, category, name);
          },
          lv::params(lv::param("track"), lv::param("category"),
                     lv::param("name")),
          lv::doc("Emit an instant trace event on a track."))
      .function(
          "event_instant",
          [](const Track &track, const char *category, const char *name,
             const sol::table &args) {
            if (!track.enabled()) return;
            WriteInstant(track, category, name, SC_TIMESTAMP_NS,
                         ToTraceArgs(args));
          },
          lv::params(lv::param("track"), lv::param("category"),
                     lv::param("name"), lv::param("args")),
          lv::doc("Emit an instant trace event with arguments, an array of "
                  "{key, value} pairs recorded in order; values are strings, "
                  "booleans or numbers, and a pair with a nil value is "
                  "skipped."));
}

}  // namespace lv::trace
