#pragma once

#include <array>
#include <chrono>

#include "core/schedule/module.hpp"
#include "drivers/line_loopback.hpp"

namespace tasuki::drivers {


  // `wire` commands over a generated LineLoopback (ticked by the io runtime):
  // `wire loopback` runs it and logs the outcome; `wire read` shows both
  // levels. Constructors are passive; the loopback outlives the module.
  template <typename Event>
  class WireModule : public core::Module<WireModule<Event>, Event> {
    using Base = core::Module<WireModule<Event>, Event>;

   public:
    explicit WireModule(LineLoopback& loopback, const char* name = nullptr)
        : Base(name), loopback_(loopback) {}

    static constexpr const char* name() { return "wire"; }

    static constexpr auto tasks() {
      return std::array{
          TASUKI_PERIODIC(WireModule, Tick, std::chrono::milliseconds{1})};
    }

    static constexpr auto commands() {
      return std::array{
          TASUKI_COMMAND(WireModule, Loopback, "loopback",
                         "Drive each line of the pair and read the other"),
          TASUKI_COMMAND(WireModule, Read, "read", "Show both lines' levels")};
    }

    core::Status Loopback() {
      if (loopback_.request() != hal::Status::ok) {
        return core::Status::busy;
      }
      pending_ = true;
      request_.arm(this->scheduler().reply_to());
      return core::Status::ok;
    }

    core::Status Read() {
      I_("wire a={} b={}", enum_name(loopback_.a()), enum_name(loopback_.b()));
      return core::Status::ok;
    }

    // The result goes to whoever asked, once their stream has room.
    void Tick() {
      if (!pending_ || loopback_.busy() || !request_.ready()) {
        return;
      }
      pending_ = false;
      auto in = this->scheduler().enter(request_.reply());
      if (const auto result = loopback_.result(); result && result->passed) {
        I_("wire loopback: pass");
      } else if (result) {
        I_("wire loopback: fail at step {} (drive {}, expected {}, read {})",
           static_cast<unsigned>(result->step), result->step < 3 ? "a" : "b",
           enum_name(result->expected), enum_name(result->observed));
      }
      request_.done();
    }

   private:
    LineLoopback& loopback_;
    bool pending_ = false;
    core::ReplyRequest request_;  // who asked for the loopback
  };


}  // namespace tasuki::drivers
