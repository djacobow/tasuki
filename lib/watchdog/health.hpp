#pragma once

#include <array>
#include <chrono>
#include <span>
#include <string_view>

#include "confirmation.h"
#include "core/schedule/module.hpp"
#include "util/crc32.h"
#include "util/fault.h"
#include "util/version.h"
#include "watchdog.hpp"

namespace tasuki::watchdog {


  // Watchdog supervision as a scheduler module: a heartbeat task and a
  // task-progress check feed the hardware watchdog through Controller, failures
  // are retained across reset, and an optional confirmation callback approves
  // a trial image after it has stayed healthy.
  //
  // Hardware supplies the board's reliability services as static members:
  //   using Watchdog = ...;                      // driver() ->
  //   watchdog::Driver static bool prepare_health(const util::Version&);  //
  //   true after IWDG reset
  //   [[noreturn]] static void initialization_failed();
  //   static util::fault::Record& retained_fault();
  //   static void record_failure(util::fault::Data);
  //   static util::crc32::Backend crc32_backend();
  //
  // Construction is passive. early() (from the composition's early hook,
  // before clock/peripheral setup) binds the scheduler progress source and
  // starts the watchdog; a start failure is terminal.
  template <typename Event, typename Platform, typename Hardware>
  class HealthModule
      : public core::Module<HealthModule<Event, Platform, Hardware>, Event> {
    using Self = HealthModule<Event, Platform, Hardware>;
    static constexpr auto kWatchdogTimeout = std::chrono::seconds{5};
    static constexpr auto kHealthPeriod = std::chrono::milliseconds{100};
    static constexpr auto kHeartbeatPeriod = std::chrono::milliseconds{100};
    static constexpr auto kHeartbeatMaxAge = std::chrono::seconds{1};
    static constexpr auto kProgressAllowance = std::chrono::milliseconds{100};
    static constexpr auto kConfirmationDelay = std::chrono::seconds{5};

   public:
    // version is recorded with every retained failure; borrowed, so it must
    // outlive the module (normally the build's version-stamp constant).
    HealthModule(Platform& platform, const util::Version& version,
                 const char* name = nullptr)
        : HealthModule(platform, version, watchdog::Check{}, name) {}

    // An application check is borrowed for the lifetime of the module. Its
    // callback reads status without doing any of the supervised work.
    HealthModule(Platform& platform, const util::Version& version,
                 watchdog::Check application_check, const char* name = nullptr)
        : core::Module<Self, Event>(name),
          platform_(platform),
          version_(version),
          checks_{{{"heartbeat", this,
                    [](void* p) {
                      return static_cast<Self*>(p)->HeartbeatHealth();
                    }},
                   {"task_progress", this,
                    [](void* p) {
                      return static_cast<Self*>(p)->ProgressHealth();
                    }},
                   application_check}},
          controller_(hardware_.driver(),
                      std::span(checks_).first(application_check.test ? 3 : 2),
                      {this, [](void* p, const Failure& f) {
                         static_cast<Self*>(p)->Record(
                             f, util::fault::Kind::watchdog);
                       }}) {}

    static constexpr const char* name() { return "health"; }

    static constexpr auto tasks() {
      return std::array{
          TASUKI_PERIODIC(HealthModule, Heartbeat, kHeartbeatPeriod),
          TASUKI_PERIODIC(HealthModule, Check, kHealthPeriod)};
    }

    static constexpr auto commands() {
      return std::array{TASUKI_COMMAND(HealthModule, Status, "status",
                                       "Watchdog and confirmation health"),
                        TASUKI_COMMAND(HealthModule, Fault, "fault",
                                       "Show retained failure diagnostics"),
                        TASUKI_COMMAND(HealthModule, Clear, "clear",
                                       "Clear retained failure diagnostics"),
                        TASUKI_COMMAND(HealthModule, Crc, "crc",
                                       "Compare hardware and software CRC32",
                                       core::arg("text"))};
    }

    template <typename Scheduler>
    void attach_progress(Scheduler& scheduler) {
      scheduler_ = &scheduler;
      progress_ = [](void* p) {
        return check_progress(
            static_cast<Scheduler*>(p)->progress(),
            std::chrono::duration_cast<std::chrono::microseconds>(
                kProgressAllowance)
                .count());
      };
    }

    void confirmation(void* context, core::Status (*confirm)(void*)) {
      confirms_image_ = confirm != nullptr;
      confirmation_.callback(context, confirm);
    }

    core::Status early_start() {
      watchdog_reset_ = Hardware::prepare_health(version_);
      return controller_.start(kWatchdogTimeout);
    }

    // Composition's early hook, before HAL/clock setup: bind the progress
    // source, then start the watchdog. A start failure is terminal.
    template <typename Scheduler>
    void early(Scheduler& scheduler) {
      attach_progress(scheduler);
      if (const auto status = early_start(); status != core::Status::ok) {
        initialization_failed(status);
      }
    }

    // Safe before HAL/clock setup; no timer/logger prerequisite.
    [[noreturn]] void initialization_failed(core::Status status,
                                            const char* module = "core") {
      Record({status, "initialization", module},
             util::fault::Kind::initialization);
      Hardware::initialization_failed();
    }

    core::Status init(core::InitStage stage) {
      if (stage == core::InitStage::stage1) {
        last_heartbeat_ = platform_.now();
        if (controller_.state() != Controller::State::running) {
          return core::Status::initialization_failed;
        }
      } else {
        if (watchdog_reset_) {
          W_("Previous reset: IWDG");
        }
        FaultReport();
      }
      return core::Status::ok;
    }

   private:
    void Heartbeat() { last_heartbeat_ = platform_.now(); }

    Failure HeartbeatHealth() {
      if (!dispatching_) {
        return {};
      }
      const auto maximum =
          std::chrono::duration_cast<std::chrono::microseconds>(
              kHeartbeatMaxAge)
              .count();
      return platform_.now() - last_heartbeat_ >
                     static_cast<core::Time>(maximum)
                 ? Failure{core::Status::health_failed}
                 : Failure{};
    }

    Failure ProgressHealth() {
      if (!dispatching_) {
        return {};
      }
      return progress_ ? progress_(scheduler_)
                       : Failure{core::Status::not_running};
    }

    void Check() {
      if (!dispatching_) {
        last_heartbeat_ = platform_.now();
        dispatching_ = true;
      }
      controller_.tick();
      const auto previous = confirmation_.state();
      auto confirmed = confirmation_.tick(
          platform_.now(), controller_.state() == Controller::State::running);
      if (controller_.state() != Controller::State::running) {
        if (!reported_) {
          reported_ = true;
          E_("Watchdog latched: {} {}.{}", controller_.failure().check,
             controller_.failure().module, controller_.failure().task);
        }
        return;
      }
      if (confirmed != core::Status::ok) {
        initialization_failed(confirmed, "boot");
      }
      if (previous != Confirmation::State::confirmed &&
          confirmation_.state() == Confirmation::State::confirmed) {
        if (confirms_image_) {
          I_("Healthy for five seconds; image confirmed");
        } else {
          I_("Healthy for five seconds");
        }
      }
    }

    void Record(const Failure& failure, util::fault::Kind kind) {
      util::fault::Data data;
      data.kind = kind;
      data.version = version_;
      data.status = static_cast<std::uint32_t>(failure.status);
      util::fault::copy_name(data.check, failure.check);
      util::fault::copy_name(data.module,
                             failure.module ? failure.module : "core");
      util::fault::copy_name(data.task, failure.task);
      data.expected = failure.expected;
      data.completed = failure.completed;
      Hardware::record_failure(data);
    }

    core::Status Status() {
      I_("Watchdog {}; confirmation {}",
         controller_.state() == Controller::State::running ? "running"
                                                           : "latched",
         !confirms_image_ ? "not configured"
         : confirmation_.state() == Confirmation::State::confirmed ? "confirmed"
                                                                   : "waiting");
      const auto& application = checks_.back();
      if (application.test) {
        const auto result = application.test(application.context);
        I_("{}: {}", application.name, enum_name(result.status));
        return result.status;
      }
      return core::Status::ok;
    }

    // `health fault`: the report, listed a line at a time
    // (SchedulerInterface::list()).
    core::Status Fault() {
      return this->scheduler().template list<&HealthModule::FaultReport>(*this);
    }

    // Report the retained failure at boot (stage2) and for `health fault`.
    // The raw registers come first; the decoded lines follow and only add to
    // them (scripts and tests match the raw lines).
    void FaultReport() {
      util::fault::Data data;
      if (!util::fault::read(Hardware::retained_fault(), data)) {
        I_("No retained failure");
        return;
      }
      W_("Retained failure: {} {}.{} status {}", data.check, data.module,
         data.task, enum_name(static_cast<core::Status>(data.status)));
      if (data.expected || data.completed) {
        W_("Task runs: expected {} completed {}", data.expected,
           data.completed);
      }
      W_("CFSR={08x} HFSR={08x} SP={08x}", data.cfsr, data.hfsr, data.stack);
      std::array<char, 96> names{};
      if (const auto bits = FaultBits(data, names); !bits.empty()) {
        W_("Fault bits: {}", bits);
      }
      // The address registers hold a real address only while CFSR says so.
      if (data.cfsr & kMmarValid) {
        W_("MemManage address {08x}", data.mmfar);
      }
      if (data.cfsr & kBfarValid) {
        W_("Bus fault address {08x}", data.bfar);
      }
      if (data.frame_valid) {
        W_("Frame PC={08x} LR={08x} xPSR={08x}", data.frame[6], data.frame[5],
           data.frame[7]);
        W_("Frame R0={08x} R1={08x} R2={08x} R3={08x} R12={08x} "
           "EXC_RETURN={08x}",
           data.frame[0], data.frame[1], data.frame[2], data.frame[3],
           data.frame[4], data.exc_return);
      } else {
        W_("Exception frame unavailable");
      }
      ReportVersion(data);
    }

    // Which image failed: a record survives an update, so it may name the
    // image before this one.
    void ReportVersion(const util::fault::Data& data) {
      const auto& v = data.version;
      // Used only by the log calls, which -Dlogging=false removes.
      [[maybe_unused]] const char* note =
          SameVersion(v, version_) ? "" : " (not this image)";
      [[maybe_unused]] const char* dirty = v.dirty ? " dirty" : "";
      if (v.build == util::Version::kLocal) {
        W_("Failed in {}.{}.local; Git {}{}; installation {}{}", v.major,
           v.minor, v.commit, dirty, data.installation, note);
      } else {
        W_("Failed in {}.{}.{}; Git {}{}; installation {}{}", v.major, v.minor,
           v.build, v.commit, dirty, data.installation, note);
      }
    }

    static bool SameVersion(const util::Version& a, const util::Version& b) {
      return a.major == b.major && a.minor == b.minor && a.build == b.build &&
             a.dirty == b.dirty &&
             std::string_view(a.commit) == std::string_view(b.commit);
    }

    // The set bits of the Cortex-M fault status registers by their
    // architecture names: CFSR's MemManage (bits 0-7), BusFault (8-15) and
    // UsageFault (16-31) fields, then HFSR. Names that do not fit are left
    // out; the raw registers are always logged too.
    struct FaultBit {
      std::uint32_t mask;
      std::string_view name;
    };

    static constexpr std::uint32_t kMmarValid = 1u << 7;
    static constexpr std::uint32_t kBfarValid = 1u << 15;
    static constexpr std::array kCfsrBits{
        FaultBit{1u << 0, "IACCVIOL"},   FaultBit{1u << 1, "DACCVIOL"},
        FaultBit{1u << 3, "MUNSTKERR"},  FaultBit{1u << 4, "MSTKERR"},
        FaultBit{1u << 5, "MLSPERR"},    FaultBit{1u << 8, "IBUSERR"},
        FaultBit{1u << 9, "PRECISERR"},  FaultBit{1u << 10, "IMPRECISERR"},
        FaultBit{1u << 11, "UNSTKERR"},  FaultBit{1u << 12, "STKERR"},
        FaultBit{1u << 13, "LSPERR"},    FaultBit{1u << 16, "UNDEFINSTR"},
        FaultBit{1u << 17, "INVSTATE"},  FaultBit{1u << 18, "INVPC"},
        FaultBit{1u << 19, "NOCP"},      FaultBit{1u << 20, "STKOF"},
        FaultBit{1u << 24, "UNALIGNED"}, FaultBit{1u << 25, "DIVBYZERO"}};
    static constexpr std::array kHfsrBits{FaultBit{1u << 1, "VECTTBL"},
                                          FaultBit{1u << 30, "FORCED"},
                                          FaultBit{1u << 31, "DEBUGEVT"}};

    template <std::size_t N>
    static std::string_view FaultBits(const util::fault::Data& data,
                                      std::array<char, N>& out) {
      std::size_t size = 0;
      const auto add = [&](std::string_view name) {
        const std::size_t gap = size ? 1 : 0;
        if (size + gap + name.size() > out.size()) {
          return;
        }
        if (gap) {
          out[size++] = ' ';
        }
        for (const char c : name) {
          out[size++] = c;
        }
      };
      for (const auto& bit : kCfsrBits) {
        if (data.cfsr & bit.mask) {
          add(bit.name);
        }
      }
      for (const auto& bit : kHfsrBits) {
        if (data.hfsr & bit.mask) {
          add(bit.name);
        }
      }
      return {out.data(), size};
    }

    core::Status Crc(std::string_view text) {
      const auto bytes = std::as_bytes(std::span(text.data(), text.size()));
      const util::crc32::Service service(Hardware::crc32_backend());
      const auto value = service.calculate(bytes);
      const auto split = bytes.size() / 2;
      const auto incremental = service.update(
          service.calculate(bytes.first(split)), bytes.subspan(split));
      if (value != util::crc32::calculate(bytes) || value != incremental) {
        return core::Status::checksum_error;
      }
      I_("CRC32 {08x} (hardware/software/incremental agree)", value);
      return core::Status::ok;
    }

    core::Status Clear() {
      util::fault::clear(Hardware::retained_fault());
      I_("Retained failure cleared");
      return core::Status::ok;
    }

    Platform& platform_;
    const util::Version& version_;
    typename Hardware::Watchdog hardware_;
    std::array<watchdog::Check, 3> checks_;
    Controller controller_;
    void* scheduler_ = nullptr;
    Failure (*progress_)(void*) = nullptr;
    Confirmation confirmation_{kConfirmationDelay};
    core::Time last_heartbeat_ = 0;
    bool watchdog_reset_ = false;
    bool dispatching_ = false, reported_ = false, confirms_image_ = false;
  };


}  // namespace tasuki::watchdog
