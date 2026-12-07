#pragma once

#include "drivers/debug_display.hpp"
#include "drivers/ssd1306.h"

namespace tasuki::drivers {

  // Optional SSD1306 module. Bus supplies task-time acquire()/release().
  // Bus/device outlive the module; do not destroy it during pending I/O.
  // Automatic failures silently disable live mode; manual requests log errors.
  // Commands submit work; the task sends one page at a time.
  // DebugDisplay submits automatic frames; manual commands pause that view.
  template <typename Bus, typename Event = core::NoEvent>
  class Ssd1306Module : public core::Module<Ssd1306Module<Bus, Event>, Event> {
   public:
    Ssd1306Module(Bus& bus, const hal::i2c::Device& device,
                  const char* name = nullptr)
        : core::Module<Ssd1306Module<Bus, Event>, Event>(name),
          bus_(bus),
          panel_(device) {}

    static constexpr const char* name() { return "display"; }

    static constexpr auto tasks() {
      return std::array{
          TASUKI_PERIODIC(Ssd1306Module, Tick, std::chrono::milliseconds{1})};
    }

    static constexpr auto commands() {
      return std::array{
          TASUKI_COMMAND(Ssd1306Module, Init, "init",
                         "Initialize 128x64 SSD1306"),
          TASUKI_COMMAND(Ssd1306Module, Text, "text",
                         "Show one ASCII line (up to 21 characters)",
                         core::arg("text")),
          TASUKI_COMMAND(Ssd1306Module, Pattern, "pattern",
                         "Show border and checkerboard test pattern"),
          TASUKI_COMMAND(Ssd1306Module, Clear, "clear", "Clear display"),
          TASUKI_COMMAND(Ssd1306Module, Live, "live",
                         "Enable/disable automatic status display",
                         core::arg("enabled").friendly())};
    }

    bool live() const { return live_; }

    core::Status Live(bool enabled) {
      live_ = enabled;
      I_("Live display {}", enabled ? "on" : "off");
      return core::Status::ok;
    }

    // Consume the borrowed rows now; only the panel's owned framebuffer is
    // retained for asynchronous I2C. First automatic request initializes;
    // the next 1 Hz invocation draws a frame. Errors disable live updates.
    core::Status show(const tasuki::drivers::DisplayLines& frame) {
      if (!Acquire()) {
        return core::Status::busy;
      }
      quiet_ = true;
      if (!panel_.initialized()) {
        return Submit(panel_.initialize());
      }
      (void)panel_.fill(false);
      for (std::size_t row = 0; row < frame.size(); ++row) {
        const auto end = std::find(frame[row].begin(), frame[row].end(), '\0');
        const std::string_view text(
            frame[row].data(),
            std::min<std::size_t>(kDisplayColumns, end - frame[row].begin()));
        const auto status = panel_.text(0, row * 8, text);
        if (status != hal::Status::ok) {
          bus_.release();
          return core::Status::invalid_argument;
        }
      }
      return Submit(panel_.refresh());
    }

    core::Status Init() {
      live_ = false;
      if (!Acquire()) {
        return core::Status::busy;
      }
      quiet_ = false;
      return Submit(panel_.initialize());
    }

    core::Status Text(std::string_view text) {
      live_ = false;
      if (text.size() > 21 ||
          std::any_of(text.begin(), text.end(),
                      [](unsigned char c) { return c < 32 || c > 126; })) {
        return core::Status::invalid_argument;
      }
      if (!Acquire()) {
        return core::Status::busy;
      }
      (void)panel_.fill(false);
      quiet_ = false;
      (void)panel_.text(0, 0, text);
      return Submit(panel_.refresh());
    }

    core::Status Pattern() {
      live_ = false;
      if (!Acquire()) {
        return core::Status::busy;
      }
      (void)panel_.fill(false);
      quiet_ = false;
      for (std::size_t y = 0; y < 64; ++y) {
        for (std::size_t x = 0; x < 128; ++x) {
          const bool white =
              !x || !y || x == 127 || y == 63 || ((x / 8 + y / 8) % 2 == 0);
          (void)panel_.pixel(x, y, white);
        }
      }
      return Submit(panel_.refresh());
    }

    core::Status Clear() {
      live_ = false;
      if (!Acquire()) {
        return core::Status::busy;
      }
      (void)panel_.fill(false);
      quiet_ = false;
      return Submit(panel_.refresh());
    }

    // The bus is released as soon as the panel finishes; a command's result
    // then goes to whoever gave it, once their stream has room (or
    // core::ReplyRequest::kWait has passed), so a console nobody reads
    // never holds the bus. The automatic display (show()) reports nothing.
    void Tick() {
      panel_.tick();
      if (pending_ && panel_.result()) {
        pending_ = false;
        bus_.release();
        result_ = *panel_.result();
        if (result_ != tasuki::hal::Status::ok) {
          live_ = false;
        }
        if (quiet_) {
          request_.done();
        } else {
          (void)request_.fired();
        }
      }
      if (request_.reporting() && request_.ready(this->scheduler().now())) {
        {
          auto in = this->scheduler().enter(request_.reply());
          if (result_ == tasuki::hal::Status::ok) {
            I_("SSD1306 update complete");
          } else {
            E_("SSD1306: {}", enum_name(result_));
          }
        }
        request_.done();
      }
    }

   private:
    // Busy while the panel works and while a command's result waits for
    // its requester.
    bool Acquire() {
      return !pending_ && !request_.reporting() && bus_.acquire();
    }

    core::Status Submit(tasuki::hal::Status status) {
      if (status != tasuki::hal::Status::ok) {
        bus_.release();
        live_ = false;
        return core::Status::not_running;
      }
      pending_ = true;
      if (!quiet_) {
        request_.arm(this->scheduler().reply_to());
      }
      return core::Status::ok;
    }

    Bus& bus_;
    tasuki::drivers::Ssd1306 panel_;
    bool pending_ = false, live_ = true, quiet_ = false;
    tasuki::hal::Status result_ = tasuki::hal::Status::ok;  // the last update's
    core::ReplyRequest request_;  // who gave the command being shown
  };
}  // namespace tasuki::drivers
