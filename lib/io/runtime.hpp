#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>

#include "core/enum/enum.h"
#include "core/format/format.hpp"
#include "core/schedule/module.hpp"
#include "core/state_machine/state_machine.hpp"
#include "hal/i2c/action.hpp"
#include "hal/status.h"
#include "hal/transaction.hpp"
#include "io/signal.hpp"

namespace tasuki::io {


#define TASUKI_IO_HEALTH_VALUES(X) \
  X(absent)                        \
  X(down)                          \
  X(ready)                         \
  X(faulted)
  TASUKI_ENUM(Health, std::uint8_t, TASUKI_IO_HEALTH_VALUES)
#undef TASUKI_IO_HEALTH_VALUES

  // One row per node present in the build, in init order (generated). Nodes
  // without C++ objects (an MCU, an unused bus) have member == kNoMember.
  struct NodeInfo {
    static constexpr std::uint16_t kNoMember = 0xffff;
    const char* path;
    const char* compatible;
    std::uint16_t id;      // io.lock identity
    std::uint16_t member;  // index into the Runtime's node pack
    // Automatic recovery of a faulted provider: first backoff and its cap,
    // doubling between attempts, and how many attempts before giving up
    // until the member recovers or `io reset` asks again. 0 disables it
    // (`auto_reset: off`).
    std::uint32_t backoff_ms = 100, max_backoff_ms = 5000;
    std::uint8_t attempts = 3;
  };

  // A generated dependency between two members: `consumer` uses `provider`.
  struct Edge {
    std::uint16_t consumer, provider;
  };

  struct InitFailure {
    std::size_t member;  // index into the node pack
    hal::Status status;
  };

  // The IO layer's scheduler module (default name "io"). It owns the
  // lifecycle of the generated provider objects; it does not own them.
  //
  // Admission: init() runs at stage1 only, before any transfer. It calls
  //   validate() on every node first, then init(scheduler) (or init()) in
  //   pack order, which the generator makes provider-first. Each hook is
  //   optional per node.
  // Failure: isolated per node. A node whose validate() or init() fails is
  //   logged and left down (health faulted), and so is every node that
  //   depends on it, directly or through others (from the generated edges;
  //   health down). Every other node initializes, and init succeeds, so a
  //   missing sensor never takes the console's ports with it.
  //   initialization_failure() keeps the first failure.
  // Execution: task context only; no interrupts are routed here. A 1 ms
  //   task ticks members that have tick(now), in init order, with the
  //   platform's monotonic microseconds.
  // Readiness: every tick, a member that becomes ready (initialized, not
  //   faulted) gets the next generation; consumers of a recovered provider
  //   are invalidate()d. Faulted I2C providers are reset automatically with
  //   a doubling backoff (NodeInfo::backoff_ms, 0 disables), which also
  //   covers a bus held low at startup.
  // Bus tools: `io scan [bus]` and `io reset [bus]` work on every member that
  //   is an I2C provider (acquire/release, probe, reset). Each request leases
  //   all selected buses at task time, rolling back on busy, so client
  //   sequences are never interleaved. A probe or reset rejected as busy by
  //   another client's in-flight transfer is retried on later ticks. A provider
  //   that is faulted after init (for example a held-low bus) gets one deferred
  //   startup reset.
  // Signals: when the generated aggregate has signals, the runtime calls
  //   their init() after every node initialized and ticks them after the
  //   nodes each 1 ms; `io signals|read|write|mode` reach them by path.
  // Lifetime: borrows the table, nodes and signals; all outlive the module.
  template <typename Event, typename Platform, typename... Nodes>
  class Runtime
      : public core::Module<Runtime<Event, Platform, Nodes...>, Event> {
    using Base = core::Module<Runtime<Event, Platform, Nodes...>, Event>;
    static constexpr std::size_t kCount = sizeof...(Nodes);
    static constexpr auto kProbeTimeout = std::chrono::milliseconds{10};
    static constexpr auto kResetTimeout = std::chrono::milliseconds{100};
    static constexpr std::size_t kBusyRetries = 1000;  // ticks, about 1 s

    template <typename Node>
    static constexpr bool kI2cBus =
        requires(Node & node, hal::i2c::Callback probe,
                 hal::Callback<hal::ResetResult> reset) {
          node.acquire();
          node.release();
          node.probe(hal::i2c::Address{0x08}, probe, std::nullopt);
          node.reset(reset, std::nullopt);
        };
    static constexpr std::array<bool, kCount> kI2cMembers{kI2cBus<Nodes>...};

   public:
    Runtime(const char* name, std::span<const NodeInfo> table,
            std::span<const Edge> edges, Platform& platform, Nodes&... nodes)
        : Runtime(name, table, edges, platform, nullptr, nodes...) {}

    Runtime(const char* name, std::span<const NodeInfo> table,
            std::span<const Edge> edges, Platform& platform,
            Signals<Platform>* signals, Nodes&... nodes)
        : Base(name),
          table_(table),
          edges_(edges),
          platform_(platform),
          signals_(signals),
          nodes_(&nodes...) {
      for (const auto& row : table_) {
        if (row.member < kCount) {
          backoff_ms_[row.member] = row.backoff_ms;
          max_attempts_[row.member] = row.attempts;
        }
      }
    }

    static constexpr const char* name() { return "io"; }

    static constexpr auto tasks() {
      return std::array{
          TASUKI_PERIODIC(Runtime, Tick, std::chrono::milliseconds{1})};
    }

    static constexpr auto commands() {
      return std::array{
          TASUKI_COMMAND(
              Runtime, Tree, "tree",
              "List IO nodes in init order with identity and health"),
          TASUKI_COMMAND(Runtime, Stats, "stats",
                         "Show transfer counters and achieved sample rates"),
          TASUKI_COMMAND(Runtime, Scan, "scan",
                         "Map ACK addresses on one or all I2C buses",
                         core::arg("bus")),
          TASUKI_COMMAND(Runtime, Reset, "reset",
                         "Recover one or all I2C buses", core::arg("bus")),
          TASUKI_COMMAND(Runtime, List, "signals",
                         "List signals with direction, kind and last value"),
          TASUKI_COMMAND(Runtime, Read, "read",
                         "Show a signal's last reading, age and status",
                         core::arg("signal")),
          TASUKI_COMMAND(
              Runtime, Write, "write",
              "Write an output signal (low/high, true/false, a code, "
              "or a value in its unit)",
              core::arg("signal"), core::arg("value")),
          TASUKI_COMMAND(Runtime, ModeCommand, "mode",
                         "Show or set an inout signal's mode (out needs a "
                         "value)",
                         core::arg("signal"), core::arg("mode"),
                         core::arg("value"))};
    }

    core::Status init(core::InitStage stage) {
      if (stage != core::InitStage::stage1) {
        return core::Status::ok;
      }
      failure_.reset();
      for (std::size_t index = 0; index < kCount; ++index) {
        Visit(index, [&](auto& node) {
          if constexpr (requires { node.validate(); }) {
            Failed(index, node.validate());
          }
        });
      }
      // On-chip GPIO before any device: board and fixture pins (a device's
      // power switch, a reset line) are in order before devices are probed.
      if (signals_) {
        // Wait for what the early pins switched on (bounded at 100 ms by the
        // checker): a busy wait, before the scheduler runs anything else. A
        // platform whose clock does not move by itself (the fake, in tests)
        // ends the wait after a million unchanged readings instead of hanging.
        const auto settle = signals_->init_early();
        const auto start = platform_.now();
        auto last = start;
        std::uint32_t unchanged = 0;
        while (settle && last - start < settle && unchanged < 1000000) {
          const auto now = platform_.now();
          unchanged = now == last ? unchanged + 1 : 0;
          last = now;
        }
      }
      // Members are in init (provider-first) order, so a provider's outcome
      // is known before its consumers are reached.
      for (std::size_t index = 0; index < kCount; ++index) {
        if (failed_[index]) {
          continue;
        }
        if (const auto provider = DownProvider(index)) {
          blocked_[index] = true;
          E_("{} is down: it needs {}", Path(index), Path(*provider));
          continue;
        }
        Visit(index, [&](auto& node) {
          hal::Status status = hal::Status::ok;
          if constexpr (requires { node.init(this->scheduler()); }) {
            status = node.init(this->scheduler());
          } else if constexpr (requires { node.init(); }) {
            status = node.init();
          }
          if (!Failed(index, status)) {
            initialized_[index] = true;
          }
        });
      }
      if (signals_) {
        signals_->init();
      }
      // Startup recovery is the policy's first case: a provider faulted
      // at init is reset from the first task tick, never during init.
      return core::Status::ok;
    }

    // Deinitializes every initialized member in reverse init order: the
    // application's terminal stop path. The runtime stays stopped.
    void shutdown() {
      for (std::size_t index = kCount; index-- > 0;) {
        if (initialized_[index]) {
          Visit(index, [](auto& node) {
            if constexpr (requires { node.deinit(); }) {
              node.deinit();
            }
          });
          initialized_[index] = false;
        }
      }
      stopped_ = true;
    }

    std::optional<InitFailure> initialization_failure() const {
      return failure_;
    }

    Health health(std::size_t member) const {
      if (member >= kCount || !initialized_[member]) {
        return member < kCount && failed_[member] ? Health::faulted
                                                  : Health::down;
      }
      bool faulted = false;
      Visit(member, [&](const auto& node) {
        if constexpr (requires { node.faulted(); }) {
          faulted = node.faulted();
        }
      });
      return faulted ? Health::faulted : Health::ready;
    }

    // tree, stats and signals: reports listed a line at a time
    // (SchedulerInterface::list()).
    core::Status Tree() {
      return this->scheduler().template list<&Runtime::TreeReport>(*this);
    }

    core::Status Stats() {
      return this->scheduler().template list<&Runtime::StatsReport>(*this);
    }

    core::Status List() {
      return this->scheduler().template list<&Runtime::SignalsReport>(*this);
    }

    void TreeReport() {
      I_("{} IO nodes in init order", static_cast<unsigned>(table_.size()));
      for (std::size_t index = 0; index < table_.size(); ++index) {
        const auto& row = table_[index];
        if (row.member == NodeInfo::kNoMember) {
          I_("#{} id {} {} {} -", static_cast<unsigned>(index),
             static_cast<unsigned>(row.id), row.path, row.compatible);
        } else {
          I_("#{} id {} {} {} {} gen {}", static_cast<unsigned>(index),
             static_cast<unsigned>(row.id), row.path, row.compatible,
             enum_name(health(row.member)), generation_[row.member]);
        }
      }
    }

    void StatsReport() {
      bool any = false;
      for (std::size_t index = 0; index < kCount; ++index) {
        Visit(index, [&](auto& node) {
          if constexpr (requires { node.statistics(); }) {
            any = true;
            [[maybe_unused]] const hal::Statistics s = node.statistics();
            I_("{}: reads={}{} writes={}{} completed={}"
               "{} failed={}{} timeouts={}{}",
               Path(index), Display(s.read_attempts), Over(s.read_attempts),
               Display(s.write_attempts), Over(s.write_attempts),
               Display(s.completed), Over(s.completed), Display(s.failed),
               Over(s.failed), Display(s.timed_out), Over(s.timed_out));
          }
          if constexpr (requires { node.round_trips(); }) {
            any = true;
            [[maybe_unused]] const auto& r = node.round_trips();
            I_("{}: round trips={} average={} us max={}"
               " us",
               Path(index), r.count,
               Display(r.count ? r.total_us / r.count : 0), r.max_us);
          }
        });
      }
      if (!any) {
        I_("no IO node keeps transfer counters");
      }
      for (std::size_t index = 0; signals_ && index < signals_->size();
           ++index) {
        const auto& info = signals_->info(index);
        const auto& state = signals_->state(index);
        if (info.period_us == 0 || info.direction != Direction::in) {
          continue;
        }
        // Achieved rate over the samples so far, against the declared one,
        // in tenths of a hertz (no floating-point printf).
        const core::Time span = state.captured_at - state.first_sample;
        [[maybe_unused]] const std::uint64_t achieved =
            state.samples > 1 && span ? (state.samples - 1) * 10000000ull / span
                                      : 0;
        [[maybe_unused]] const std::uint64_t declared =
            10000000ull / info.period_us;
        I_("{}: {}.{}/s of {}.{}"
           "/s declared, samples={} failures={}",
           info.path, Display(achieved / 10), Display(achieved % 10),
           Display(declared / 10), Display(declared % 10), state.samples,
           state.failures);
      }
    }

    // An absent `bus` selects every I2C provider; otherwise a node path.
    core::Status Scan(std::optional<std::string_view> bus) {
      return Select(bus, false);
    }

    core::Status Reset(std::optional<std::string_view> bus) {
      return Select(bus, true);
    }

    // Every 1 ms: initialized members with tick(now) run in init order;
    // readiness and recovery are evaluated; the bus tools advance. Nothing
    // runs after shutdown().
    void Tick() {
      if (!stopped_) {
        const core::Time now = platform_.now();
        for (std::size_t index = 0; index < kCount; ++index) {
          if (!initialized_[index]) {
            continue;
          }
          Visit(index, [&](auto& node) {
            if constexpr (requires { node.tick(now); }) {
              node.tick(now);
            }
          });
        }
        Readiness(now);
        if (signals_) {
          signals_->tick(now);
        }
      }
      // The bus tools report to whoever asked. Probing and resetting run
      // every tick whatever the requester's output, and release each bus as
      // its hardware work ends (IO-012-17); the steps that report (an error,
      // a reset result, a map line, the end) wait until the requester's
      // stream has room for what a step logs (at most two lines), so the
      // result is not lost to a full output, and after
      // core::ReplyRequest::kWait without room carry on best effort.
      if (tools_request_.idle()) {
        tools_.tick(*this);
      } else if (!Reports(tools_.state()) ||
                 tools_request_.ready(this->scheduler().now(), 2)) {
        auto in = this->scheduler().enter(tools_request_.reply());
        tools_.tick(*this);
      }
    }

    // ----- signal console -----------------------------------------------
    void SignalsReport() {
      if (!signals_ || signals_->size() == 0) {
        I_("no signals");
        return;
      }
      for (std::size_t index = 0; index < signals_->size(); ++index) {
        [[maybe_unused]] const auto& info = signals_->info(index);
        std::array<char, 32> value{};
        Show(index, signals_->read_any(index), value);
        I_("{} id {} {} {} {}", info.path, static_cast<unsigned>(info.id),
           enum_name(info.direction), enum_name(info.kind), value.data());
      }
    }

    core::Status Read(std::string_view path) {
      const auto index = Find(path);
      if (!index) {
        return core::Status::invalid_argument;
      }
      const auto& info = signals_->info(*index);
      const auto sample = signals_->read_any(*index);
      if (!sample.last) {
        I_("{}: never read ({})", info.path, enum_name(sample.status));
      } else {
        std::array<char, 32> value{};
        FormatValue(value.data(), value.size(), info, sample.last->value);
        I_("{}: {}, {} us old (last attempt {})", info.path, value.data(),
           Display(sample.last->age), enum_name(sample.status));
      }
      if (info.views & views::readback) {
        const auto observed = signals_->read_back_any(*index);
        std::array<char, 32> value{};
        Show(*index, observed, value);
        if (observed.last) {
          I_("{} readback: {}, {} us old (last attempt {})", info.path,
             value.data(), Display(observed.last->age),
             enum_name(observed.status));
        } else {
          I_("{} readback: {}", info.path, value.data());
        }
      }
      if (info.direction == Direction::inout) {
        [[maybe_unused]] const auto mode = signals_->mode_any(*index);
        I_("{} mode: commanded {}, confirmed {}", info.path,
           enum_name(mode.commanded),
           mode.confirmed ? enum_name(*mode.confirmed) : "unknown");
      }
      return core::Status::ok;
    }

    core::Status Write(std::string_view path, std::string_view text) {
      const auto index = Find(path);
      if (!index) {
        return core::Status::invalid_argument;
      }
      const auto value = Parse(signals_->info(*index), text);
      if (!value) {
        E_("{}: cannot parse '{}' as {}", signals_->info(*index).path, text,
           enum_name(signals_->info(*index).kind));
        return core::Status::invalid_argument;
      }
      return Report(signals_->info(*index).path,
                    signals_->write_any(*index, *value));
    }

    core::Status ModeCommand(std::string_view path,
                             std::optional<std::string_view> mode,
                             std::optional<std::string_view> text) {
      const auto index = Find(path);
      if (!index) {
        return core::Status::invalid_argument;
      }
      const auto& info = signals_->info(*index);
      if (!mode) {
        [[maybe_unused]] const auto state = signals_->mode_any(*index);
        I_("{} mode: commanded {}, confirmed {}", info.path,
           enum_name(state.commanded),
           state.confirmed ? enum_name(*state.confirmed) : "unknown");
        return core::Status::ok;
      }
      std::optional<Value> value;
      if (text) {
        value = Parse(info, *text);
        if (!value) {
          return core::Status::invalid_argument;
        }
      }
      if (*mode == "in") {
        return Report(info.path,
                      signals_->set_mode_any(*index, Mode::in, std::nullopt));
      }
      if (*mode == "out") {
        return Report(info.path,
                      signals_->set_mode_any(*index, Mode::out, value));
      }
      return core::Status::invalid_argument;
    }

    // Increments each time the member becomes ready again (1 after init).
    std::uint32_t generation(std::size_t member) const {
      return member < kCount ? generation_[member] : 0;
    }

   private:
    // Records an init or validation failure; true when `status` is one.
    bool Failed(std::size_t index, hal::Status status) {
      if (status == hal::Status::ok) {
        return false;
      }
      failed_[index] = true;
      if (!failure_) {
        failure_ = InitFailure{index, status};
      }
      E_("{} failed to initialize: {}", Path(index), enum_name(status));
      return true;
    }

    // A provider of `index` that failed or is itself down, if any.
    std::optional<std::size_t> DownProvider(std::size_t index) const {
      for (const auto& edge : edges_) {
        if (edge.consumer == index && edge.provider < kCount &&
            (failed_[edge.provider] || blocked_[edge.provider])) {
          return edge.provider;
        }
      }
      return std::nullopt;
    }

    std::optional<std::size_t> Find(std::string_view path) {
      const auto index = signals_ ? signals_->find(path) : std::nullopt;
      if (!index) {
        E_("no signal {}", path);
      }
      return index;
    }

    template <std::size_t N>
    void Show(std::size_t index, const io::Sample<Value>& sample,
              std::array<char, N>& out) const {
      if (sample.last) {
        FormatValue(out.data(), out.size(), signals_->info(index),
                    sample.last->value);
      } else {
        ::tasuki::core::format_to(out, "- ({})", enum_name(sample.status));
      }
    }

    static std::optional<Value> Parse(const SignalInfo& info,
                                      std::string_view text) {
      switch (info.kind) {
        case Kind::level:
          if (text == "low" || text == "0") {
            return Value{gpio::Level::low};
          }
          if (text == "high" || text == "1") {
            return Value{gpio::Level::high};
          }
          return std::nullopt;
        case Kind::boolean:
          if (text == "true" || text == "on" || text == "1") {
            return Value{true};
          }
          if (text == "false" || text == "off" || text == "0") {
            return Value{false};
          }
          return std::nullopt;
        case Kind::uint: {
          std::uint64_t value = 0;
          for (const char c : text) {
            if (c < '0' || c > '9' || value > 0xffffffffull / 10) {
              return std::nullopt;
            }
            value = value * 10 + static_cast<std::uint64_t>(c - '0');
          }
          if (text.empty() || value > 0xffffffffull) {
            return std::nullopt;
          }
          return Value{static_cast<std::uint32_t>(value)};
        }
        case Kind::quantity: {
          // A decimal in the signal's display unit, e.g. 1.25 for V.
          const auto shown = ParseDecimal(text);
          if (!shown) {
            return std::nullopt;
          }
          return Value{
              QuantityValue{*shown * info.unit_scale + info.unit_offset}};
        }
        default:
          return std::nullopt;  // no signed-integer outputs
      }
    }

    // [-]digits[.digits]: no exponent, no floating-point library parsing.
    static std::optional<float> ParseDecimal(std::string_view text) {
      bool negative = false, digits = false, point = false;
      float value = 0.0f, scale = 1.0f;
      std::size_t i = 0;
      if (i < text.size() && (text[i] == '-' || text[i] == '+')) {
        negative = text[i++] == '-';
      }
      for (; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '.' && !point) {
          point = true;
        } else if (c >= '0' && c <= '9') {
          digits = true;
          if (point) {
            scale /= 10.0f;
            value += static_cast<float>(c - '0') * scale;
          } else {
            value = value * 10.0f + static_cast<float>(c - '0');
          }
        } else {
          return std::nullopt;
        }
      }
      if (!digits) {
        return std::nullopt;
      }
      return negative ? -value : value;
    }

    core::Status Report([[maybe_unused]] const char* path, Status status) {
      if (status == Status::ok) {
        return core::Status::ok;
      }
      E_("{}: {}", path, enum_name(status));
      return status == Status::busy ? core::Status::busy
                                    : core::Status::invalid_argument;
    }

    // Readiness generations and the automatic recovery policy.
    //
    // A member is ready when initialized and not faulted(). Becoming ready
    // increments its generation; from the second generation on (a recovery),
    // every member that consumes it gets invalidate(), so it re-establishes
    // its device state. A faulted I2C provider with a nonzero backoff is
    // reset through the bus tools after that backoff, doubling up to the
    // cap, at most `attempts` times; a manual `io reset` and the automatic
    // one share the same path, and a manual one grants fresh attempts.
    void Readiness(core::Time now) {
      for (std::size_t index = 0; index < kCount; ++index) {
        const bool ready = health(index) == Health::ready;
        if (ready && !member_ready_[index]) {
          member_ready_[index] = true;
          if (++generation_[index] > 1) {
            Invalidate(index);
          }
          backoff_us_[index] = 0;  // a recovered member backs off afresh
          retry_at_[index] = 0;
          attempts_[index] = 0;
        } else if (!ready) {
          member_ready_[index] = false;
        }
        // Only initialized members recover; a member that failed to
        // initialize stays down until reset.
        if (!ready && initialized_[index] && kI2cMembers[index] &&
            backoff_ms_[index] && !requested_ && now >= retry_at_[index]) {
          if (attempts_[index] >= max_attempts_[index]) {
            if (attempts_[index] == max_attempts_[index]) {
              ++attempts_[index];  // say so once
              E_("{} still faulted after {} automatic resets: giving up "
                 "(io reset tries again)",
                 BusName(index), static_cast<unsigned>(max_attempts_[index]));
            }
            continue;
          }
          std::array<bool, kCount> one{};
          one[index] = true;
          if (Request(one, true) == core::Status::ok) {
            ++attempts_[index];
            const std::uint64_t first =
                std::uint64_t{backoff_ms_[index]} * 1000;
            const std::uint64_t cap = std::uint64_t{MaxBackoffMs(index)} * 1000;
            backoff_us_[index] = backoff_us_[index]
                                     ? std::min(backoff_us_[index] * 2, cap)
                                     : first;
            retry_at_[index] = now + backoff_us_[index];
            I_("{} faulted: automatic reset", BusName(index));
          }
        }
      }
    }

    void Invalidate(std::size_t provider) {
      for (const auto& edge : edges_) {
        if (edge.provider != provider || edge.consumer >= kCount) {
          continue;
        }
        Visit(edge.consumer, [](auto& node) {
          if constexpr (requires { node.invalidate(); }) {
            node.invalidate();
          }
        });
      }
    }

    std::uint32_t MaxBackoffMs(std::size_t member) const {
      for (const auto& row : table_) {
        if (row.member == member) {
          return row.max_backoff_ms;
        }
      }
      return 5000;
    }

    core::Status Select(std::optional<std::string_view> bus, bool reset) {
      std::array<bool, kCount> selected{};
      bool any = false;
      for (const auto& row : table_) {
        if (row.member == NodeInfo::kNoMember || !kI2cMembers[row.member]) {
          continue;
        }
        if (!bus || *bus == row.path) {
          selected[row.member] = any = true;
        }
      }
      if (!any) {
        E_("no I2C bus {}", bus ? *bus : std::string_view{});
        return core::Status::invalid_argument;
      }
      const auto status = Request(selected, reset);
      if (status == core::Status::ok && reset) {
        for (std::size_t index = 0; index < kCount; ++index) {
          if (selected[index]) {
            attempts_[index] = 0;  // automatic recovery may try again
            backoff_us_[index] = 0;
            retry_at_[index] = 0;
          }
        }
      }
      return status;
    }

    core::Status Request(const std::array<bool, kCount>& selected, bool reset) {
      if (requested_) {
        return core::Status::busy;
      }
      // Task-only, nonblocking reservation; roll back partial acquisition.
      for (std::size_t index = 0; index < kCount; ++index) {
        if (!selected[index]) {
          continue;
        }
        bool acquired = true;
        VisitBus(index, [&](auto& node) { acquired = node.acquire(); });
        if (!acquired) {
          for (std::size_t previous = 0; previous < index; ++previous) {
            if (selected[previous]) {
              VisitBus(previous, [](auto& node) { node.release(); });
            }
          }
          return core::Status::busy;
        }
      }
      selected_ = selected;
      held_ = selected;
      reset_requested_ = reset;
      requested_ = true;
      tools_request_.arm(this->scheduler().reply_to());
      return core::Status::ok;
    }

    // probing and resetting use the bus and log nothing; the rest of a
    // request's states report and use no bus.
    enum class State : std::uint8_t {
      idle,
      probing,
      resetting,
      printing,     // the map, a line per step
      scan_failed,  // the probe error, then the next bus
      reset_done,   // the reset result, then the next bus
    };

    static constexpr bool Reports(State state) {
      return state == State::printing || state == State::scan_failed ||
             state == State::reset_done;
    }

    class Tools : public core::StateMachine<Tools, State, State::idle, 6> {
     public:
      void Step(State cs, State& ns, Runtime& self) {
        switch (cs) {
          case State::idle:
            if (self.requested_) {
              self.bus_ = self.Next(0);
              self.BeginBus();
              ns = self.reset_requested_ ? State::resetting : State::probing;
            }
            break;
          case State::probing:
            if (self.ready_.load(std::memory_order_acquire)) {
              const auto status = self.completion_;
              if (self.RetryBusy(status)) {
                self.StartProbe();  // another client's transfer: same address
                break;
              }
              const bool error =
                  status != hal::Status::ok && status != hal::Status::nack;
              if (error) {
                self.ScanError(status);
              } else if (status == hal::Status::ok) {
                self.map_[self.address_] = '*';
              }
              if (!error && ++self.address_ == 0x78) {
                self.ReleaseBus(self.bus_);
                self.map_line_ = 0;
                ns = State::printing;
              } else if (error) {
                self.ReleaseBus(self.bus_);
                ns = State::scan_failed;
              } else {
                self.StartProbe();
              }
            }
            break;
          case State::resetting:
            if (self.ready_.load(std::memory_order_acquire)) {
              if (self.RetryBusy(self.completion_)) {
                self.BeginBus();
                break;
              }
              self.ReleaseBus(self.bus_);
              ns = State::reset_done;
            }
            break;
          case State::printing:
            self.PrintMapLine(self.map_line_);
            if (++self.map_line_ == kMapLines) {
              ns = self.NextBus();
            }
            break;
          case State::scan_failed:
            self.ScanError(self.completion_);
            ns = self.NextBus();
            break;
          case State::reset_done:
            self.ReportReset();
            ns = self.NextBus();
            break;
        }
      }
    };

    // After a bus's report: begins the next selected bus, or ends the
    // request.
    State NextBus() {
      bus_ = Next(bus_ + 1);
      if (bus_ == kCount) {
        Finish();
        return State::idle;
      }
      BeginBus();
      return reset_requested_ ? State::resetting : State::probing;
    }

    // `busy` means another client's transfer holds the controller (clients
    // with single-transaction operations, such as an expander, do not take
    // the lease). Retry the same step on later ticks, up to a bound.
    bool RetryBusy(hal::Status status) {
      if (status == hal::Status::busy && busy_retries_ < kBusyRetries) {
        ++busy_retries_;
        return true;
      }
      busy_retries_ = 0;
      return false;
    }

    std::size_t Next(std::size_t from) const {
      while (from < kCount && !selected_[from]) {
        ++from;
      }
      return from;
    }

    template <typename Function>
    void VisitBus(std::size_t target, Function function) {
      Visit(target, [&](auto& node) {
        if constexpr (kI2cBus<std::remove_cvref_t<decltype(node)>>) {
          function(node);
        }
      });
    }

    const char* BusName(std::size_t member) {
      const char* name = Path(member);
      VisitBus(member, [&](auto& node) {
        if constexpr (requires { node.name(); }) {
          name = node.name();
        }
      });
      return name;
    }

    void Publish(hal::Status status) {
      completion_ = status;
      ready_.store(true, std::memory_order_release);
    }

    void ProbeDone(const hal::i2c::Result& result) { Publish(result.status); }

    void ResetDone(const hal::ResetResult& result) { Publish(result.status); }

    void BeginBus() {
      map_.fill(' ');
      address_ = 8;
      if (!reset_requested_) {
        StartProbe();
        return;
      }
      ready_.store(false, std::memory_order_relaxed);
      VisitBus(bus_, [&](auto& node) {
        const auto status = node.reset(
            hal::Callback<hal::ResetResult>::template bind<&Runtime::ResetDone>(
                *this),
            kResetTimeout);
        if (status != hal::Status::ok) {
          Publish(status);
        }
      });
    }

    void StartProbe() {
      ready_.store(false, std::memory_order_relaxed);
      VisitBus(bus_, [&](auto& node) {
        const auto status = node.probe(
            hal::i2c::Address{address_},
            hal::i2c::Callback::template bind<&Runtime::ProbeDone>(*this),
            kProbeTimeout);
        if (status != hal::Status::ok) {
          Publish(status);
        }
      });
    }

    void ReportReset() {
      if (completion_ == hal::Status::ok) {
        I_("{} reset: ok", BusName(bus_));
      } else {
        E_("{} reset: {}", BusName(bus_), enum_name(completion_));
      }
    }

    // Releases a bus the request still holds.
    void ReleaseBus(std::size_t index) {
      if (index < kCount && held_[index]) {
        VisitBus(index, [](auto& node) { node.release(); });
        held_[index] = false;
      }
    }

    void Finish() {
      for (std::size_t index = 0; index < kCount; ++index) {
        ReleaseBus(index);
      }
      requested_ = false;
      I_("I2C {} complete", reset_requested_ ? "reset" : "scan");
      tools_request_.done();
    }

    void ScanError([[maybe_unused]] hal::Status status) {
      E_("{} scan aborted at 0x{02x}: {}", BusName(bus_),
         static_cast<std::uint32_t>(address_), enum_name(status));
    }

    // The bus's ACK map: a title, a column header and eight rows.
    static constexpr std::size_t kMapLines = 10;

    void PrintMapLine(std::size_t line) {
      if (line == 0) {
        I_("{} ACK map (7-bit; reserved addresses not probed)", BusName(bus_));
      } else if (line == 1) {
        I_("   0 1 2 3 4 5 6 7 8 9 a b c d e f");
      } else {
        const auto row = static_cast<std::uint32_t>(line - 2);
        std::array<char, 31> cells;
        cells.fill(' ');
        for (std::size_t column = 0; column < 16; ++column) {
          cells[column * 2] = map_[row * 16 + column];
        }
        I_("{02x} {}", row * 16, std::string_view(cells.data(), 31));
      }
    }

    const char* Path(std::size_t member) const {
      for (const auto& row : table_) {
        if (row.member == member) {
          return row.path;
        }
      }
      return "?";
    }

    template <typename Function>
    void Visit(std::size_t target, Function function) const {
      std::size_t index = 0;
      std::apply(
          [&](auto*... nodes) {
            ((index++ == target ? (void)function(*nodes) : (void)0), ...);
          },
          nodes_);
    }

    static std::uint32_t Display(std::uint64_t value) {
      return static_cast<std::uint32_t>(
          std::min(value, std::uint64_t{UINT32_MAX}));
    }

    static const char* Over(std::uint64_t value) {
      return value > UINT32_MAX ? "+" : "";
    }

    std::span<const NodeInfo> table_;
    std::span<const Edge> edges_;
    Platform& platform_;
    Signals<Platform>* signals_ = nullptr;
    std::tuple<Nodes*...> nodes_;
    std::array<bool, kCount> initialized_{}, failed_{}, blocked_{};
    bool stopped_ = false;
    std::optional<InitFailure> failure_;
    // Readiness and recovery state per member.
    std::array<bool, kCount> member_ready_{};
    std::array<std::uint32_t, kCount> generation_{}, backoff_ms_{};
    // Automatic resets since the member was last ready (one past the limit
    // once giving up has been logged), and the limit.
    std::array<std::uint8_t, kCount> attempts_{}, max_attempts_{};
    std::array<std::uint64_t, kCount> backoff_us_{}, retry_at_{};
    // Bus tools state (scan/reset); the state machine is the only transition.
    Tools tools_;
    std::array<bool, kCount> selected_{};
    std::array<bool, kCount> held_{};  // selected buses not yet released
    std::array<char, 128> map_{};
    std::size_t map_line_ = 0;          // the next map line to print
    core::ReplyRequest tools_request_;  // who asked for the scan or reset
    std::atomic<bool> ready_{false};
    hal::Status completion_ = hal::Status::ok;
    std::size_t bus_ = 0;
    std::uint8_t address_ = 8;
    std::size_t busy_retries_ = 0;
    bool requested_ = false, reset_requested_ = false;
  };


}  // namespace tasuki::io
