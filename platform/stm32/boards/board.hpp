#pragma once


#include "board_config.h"
#include "core/schedule/module.hpp"
#include "util/version_stamp.h"

namespace tasuki::platform::stm32 {
  namespace core = tasuki::core;
  using Platform = board::Platform;

#define TASUKI_LED_ACTIONS(X) X(on) X(off) X(toggle)
  TASUKI_ENUM(LedAction, std::uint8_t, TASUKI_LED_ACTIONS)
#undef TASUKI_LED_ACTIONS

  template <typename Event>
  class Board final : public tasuki::core::Module<Board<Event>, Event> {
   public:
    Board(Platform& platform,
          void (*log_transports)(core::SchedulerInterface<Event>&),
          const char* name = nullptr)
        : core::Module<Board<Event>, Event>(name),
          platform_(platform),
          log_transports_(log_transports) {}

    static constexpr const char* name() { return "board"; }

    static constexpr auto commands() {
      return std::array{
          TASUKI_COMMAND(Board, Led, "led", "Set LED on/off or toggle",
                         core::arg("led").range(
                             1u, static_cast<unsigned>(board::kLedCount)),
                         core::arg("action")),
          TASUKI_COMMAND(Board, Button, "button", "Read button level"),
          TASUKI_COMMAND(Board, Version, "version",
                         "Show application build identity"),
          TASUKI_COMMAND(Board, Stats, "stats", "Log scheduler statistics"),
          TASUKI_COMMAND(Board, Timer, "timer", "Start a timer",
                         core::arg("microseconds").min(1u)),
          TASUKI_COMMAND(Board, Reset, "reset", "Reset the MCU immediately")};
    }

    core::Status init(core::InitStage stage) {
      if (stage == core::InitStage::stage1) {
        I_("Tasuki {}; type help", board::kName);
      }
      return core::Status::ok;
    }

   private:
    core::Status Version() {
      const auto& version = tasuki::build::kApplicationVersion;
      if (version.build == tasuki::util::Version::kLocal) {
        I_("Application {}.{}.local; Git {}{}", version.major, version.minor,
           version.commit, version.dirty ? " dirty" : "");
      } else {
        I_("Application {}.{}.{}; Git {}{}", version.major, version.minor,
           version.build, version.commit, version.dirty ? " dirty" : "");
      }
      return core::Status::ok;
    }

    core::Status Timer(std::uint32_t delay) {
      return this->template timer<&Board::TimerFired>(
          core::Microseconds{delay});
    }

    void TimerFired() { I_("Timer fired"); }

    core::Status Reset() { return platform_.reset(); }

    core::Status Led(std::uint8_t led, LedAction action) {
      const auto index = static_cast<std::size_t>(led - 1);
      if (action == LedAction::toggle) {
        board::ToggleLed(index);
      } else {
        board::SetLed(index, action == LedAction::on);
      }
      I_("LED {} {}", static_cast<std::uint32_t>(led), enum_name(action));
      return core::Status::ok;
    }

    core::Status Button() {
      [[maybe_unused]] auto state = board::ReadButton();
      I_("BTN1: {}", state ? "high" : "low");
      return core::Status::ok;
    }

    // A report too long for one reply: listed a line at a time
    // (SchedulerInterface::list()).
    core::Status Stats() {
      return this->scheduler().template list<&Board::StatsReport>(*this);
    }

    void StatsReport() {
      this->scheduler().log_statistics();
      log_transports_(this->scheduler());
    }

    Platform& platform_;
    void (*log_transports_)(core::SchedulerInterface<Event>&);
  };

}  // namespace tasuki::platform::stm32
