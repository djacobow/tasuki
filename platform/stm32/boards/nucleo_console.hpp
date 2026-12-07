#pragma once

#include "console/console.hpp"
#include "core/foundation/startup.hpp"
#include "core/logging/logger.hpp"
#include "core/schedule/application.hpp"
#include "io.hpp"
#include "platform/stm32/boards/board.hpp"

// Optional Nucleo support for an app with generated IO and a console. The
// board's board_console.hpp includes this header only when the app uses it.
//
// Unlike the rest of platform/, this header depends on the app: it includes
// the app's generated io.hpp, owns its gen::Io, and fixes the module list
// (IO runtime, board commands, the app's modules, then the terminal). An app
// that needs a different list or startup composes Application itself
// (docs/spec/apps.md#optional-board-console-startup).
namespace board::console {


  inline Platform platform;
  inline tasuki::core::Static<app::gen::Io> io{platform};

  namespace detail {
    using Event = decltype(io.runtime)::EventType;
    inline tasuki::console::Console<
        Event, Platform, std::tuple_size_v<decltype(io.console_ports)>>
        terminal{platform, io.console_ports,
                 tasuki::console::format_named(app::gen::Io::console_format)};
    inline tasuki::platform::stm32::Board<Event> commands{
        platform, [](tasuki::core::SchedulerInterface<Event>& scheduler) {
          terminal.log_statistics(scheduler);
        }};
    inline auto logger = tasuki::core::make_logger(
        platform, tasuki::core::SubscriberList{terminal.subscriber()});
    inline volatile bool timer_active = false;
  }  // namespace detail

  template <typename... Modules>
  auto MakeApplication(Modules&... modules) {
    namespace core = tasuki::core;
    return core::make_application<detail::Event>(
        platform,
        core::ModuleList{&io.runtime, &detail::commands, &modules...,
                         &detail::terminal},
        detail::logger,
        core::CommandSourceList{detail::terminal.command_source()});
  }

  inline void TimerInterrupt() {
    if (detail::timer_active) {
      platform.interrupt();
    }
  }

  // Called by appmain() after CubeMX startup. All borrowed objects and the
  // application itself have static storage in the example firmware.
  template <typename Application>
  void Run(Application& application) {
    if (platform.init(TimerClock()) != tasuki::core::Status::ok) {
      Error_Handler();
      return;
    }
    detail::timer_active = true;
    (void)application.run();
    detail::terminal.stop();
    platform.quiesce();
    detail::timer_active = false;
    Error_Handler();
  }


}  // namespace board::console
