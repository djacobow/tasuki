#pragma once


#include <concepts>

#include "core/command/source.hpp"
#include "core/schedule/module.hpp"
#include "input.hpp"

namespace tasuki::console {


  // Shared console task and registration. Derived supplies name(),
  // get_line() (std::optional<InputLine>: the next complete line and its
  // session), take_dropped(), output(LogRecord), and optionally replied(),
  // called once the line's command has returned, and ready(LogRecord, bool
  // pressed), which holds records in the log queue until it is true
  // (core::Subscriber).
  // Transport work stays in Derived; tokenization remains exclusively in
  // CommandDispatcher. One line per invocation, polled every millisecond once
  // dispatch starts.
  template <typename Derived, typename Event>
  class Module : public core::Module<Derived, Event> {
   public:
    static constexpr auto tasks() {
      return std::array{core::periodic_task<Derived>(
          "input", static_cast<void (Derived::*)()>(&Module::Poll),
          std::chrono::milliseconds{1})};
    }

    core::CommandSource& command_source() { return source_; }

    core::Subscriber subscriber() {
      core::Subscriber result{static_cast<Derived*>(this),
                              [](void* context, const core::LogRecord& record) {
                                static_cast<Derived*>(context)->output(record);
                              }};
      if constexpr (requires(Derived & d, const core::LogRecord& r) {
                      { d.ready(r, true) } -> std::same_as<bool>;
                    }) {
        result.ready = [](void* context, const core::LogRecord& record,
                          bool pressed) {
          return static_cast<Derived*>(context)->ready(record, pressed);
        };
      }
      return result;
    }

   protected:
    Module() = default;

    // Optional borrowed instance name; see core::Module.
    explicit Module(const char* name) : core::Module<Derived, Event>(name) {}

   private:
    void Poll() {
      auto& transport = static_cast<Derived&>(*this);
      [[maybe_unused]] const auto dropped = transport.take_dropped();
      if (dropped) {
        W_("Dropped {} input lines/errors", dropped);
      }
      const auto input = transport.get_line();
      if (!input) {
        return;
      }
      // The line's echo, dispatch and command run in the session it came
      // from (docs/design/sessions.md).
      {
        auto in = this->scheduler().enter(input->session);
        if (input->line.size) {
          I_("> {}", input->line.view());
        }
        source_.dispatch(input->line.view());
      }
      if constexpr (requires { transport.replied(); }) {
        transport.replied();
      }
    }

    core::CommandSource source_;
  };


}  // namespace tasuki::console
