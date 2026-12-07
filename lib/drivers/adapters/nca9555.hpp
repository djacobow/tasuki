#pragma once

#include <array>
#include <chrono>
#include <cinttypes>
#include <optional>

#include "core/schedule/module.hpp"
#include "core/state_machine/state_machine.hpp"
#include "io/gpio.hpp"

namespace tasuki::drivers {


  // Console commands for an I/O expander that provides io::gpio::Pin lines
  // (drivers::Nca9555). The expander itself is a generated gen::Io member
  // ticked by the io runtime; this module only submits pin requests, reports
  // state, and runs `loopback`. Lines are 0-15: 0-7 = P0.0-P0.7, 8-15 =
  // P1.0-P1.7. Constructors are passive; the expander outlives the module.
  //
  // `loopback <out> <in>` checks two lines joined by a resistor: for each
  // order it makes <in> an input and drives <out> low, high and low, and
  // requires each level on <in> from a sample taken after the write was
  // confirmed. It then swaps the roles and finally returns both lines to
  // inputs. Each step has a 200 ms deadline.
  template <typename Event, typename Platform, typename Expander>
  class ExpanderModule
      : public core::Module<ExpanderModule<Event, Platform, Expander>, Event> {
    using Base = core::Module<ExpanderModule<Event, Platform, Expander>, Event>;
    using Level = io::gpio::Level;
    using Direction = io::gpio::Direction;
    static constexpr core::Time kStepDeadlineUs = 200000;
    static constexpr std::size_t kLines = Expander::kLines;

   public:
    ExpanderModule(Platform& platform, Expander& expander,
                   const char* name = nullptr)
        : Base(name), platform_(platform), expander_(expander) {}

    static constexpr const char* name() { return "exp"; }

    static constexpr auto tasks() {
      return std::array{
          TASUKI_PERIODIC(ExpanderModule, Tick, std::chrono::milliseconds{1})};
    }

    static constexpr auto commands() {
      return std::array{
          TASUKI_COMMAND(ExpanderModule, Status, "status",
                         "Show expander health and every line"),
          TASUKI_COMMAND(ExpanderModule, Dir, "dir",
                         "Set a line's direction (output needs a level)",
                         core::arg("line").range(0u, 15u),
                         core::arg("direction"), core::arg("level")),
          TASUKI_COMMAND(ExpanderModule, Write, "write",
                         "Set an output line's level",
                         core::arg("line").range(0u, 15u), core::arg("level")),
          TASUKI_COMMAND(ExpanderModule, Read, "read",
                         "Show a line's last sample and its age",
                         core::arg("line").range(0u, 15u)),
          TASUKI_COMMAND(ExpanderModule, Loopback, "loopback",
                         "Check two lines joined by a resistor, both ways",
                         core::arg("out").range(0u, 15u),
                         core::arg("in").range(0u, 15u))};
    }

    core::Status Status() {
      I_("expander {}, generation {}",
         expander_.faulted() ? "faulted"
         : expander_.ready() ? "ready"
                             : "starting",
         expander_.generation());
      for (std::size_t port = 0; port < 2; ++port) {
        std::array<char, 9> directions{}, levels{};
        for (std::size_t bit = 0; bit < 8; ++bit) {
          const auto pin = expander_.pin(port * 8 + 7 - bit);
          const auto direction = pin.direction();
          directions[bit] = !direction                       ? '?'
                            : *direction == Direction::input ? 'i'
                                                             : 'o';
          const auto sample = pin.read();
          levels[bit] = !sample.last                        ? '?'
                        : sample.last->level == Level::high ? '1'
                                                            : '0';
        }
        I_("P{}.7-0 direction {} level {}", static_cast<unsigned>(port),
           directions.data(), levels.data());
      }
      return core::Status::ok;
    }

    core::Status Dir(std::uint8_t line, Direction direction,
                     std::optional<Level> level) {
      if (Busy()) {
        return core::Status::busy;
      }
      return Map(expander_.pin(line).set_direction(direction, level));
    }

    core::Status Write(std::uint8_t line, Level level) {
      if (Busy()) {
        return core::Status::busy;
      }
      return Map(expander_.pin(line).write(level));
    }

    core::Status Read(std::uint8_t line) {
      const auto sample = expander_.pin(line).read();
      if (!sample.last) {
        I_("P{}.{} never sampled ({})", line / 8u, line % 8u,
           enum_name(sample.status));
        return core::Status::ok;
      }
      I_("P{}.{} {}, {} us old (last attempt {})", line / 8u, line % 8u,
         enum_name(sample.last->level),
         static_cast<std::uint32_t>(sample.last->age),
         enum_name(sample.status));
      return core::Status::ok;
    }

    core::Status Loopback(std::uint8_t out, std::uint8_t in) {
      if (out == in) {
        return core::Status::invalid_argument;
      }
      if (Busy()) {
        return core::Status::busy;
      }
      out_ = out;
      in_ = in;
      step_ = 0;
      failed_ = false;
      requested_ = true;
      request_.arm(this->scheduler().reply_to());
      return core::Status::ok;
    }

    // The loopback's result goes to whoever asked, once their stream has
    // room for it; the next loopback is busy until then.
    void Tick() {
      machine_.tick(*this, platform_.now());
      if (request_.reporting() && request_.ready(this->scheduler().now(), 2)) {
        auto in = this->scheduler().enter(request_.reply());
        Report();
        request_.done();
      }
    }

   private:
    // Loopback steps: for each order, drive low, high, low.
    static constexpr std::array<Level, 3> kPattern{Level::low, Level::high,
                                                   Level::low};
    static constexpr std::size_t kSteps = 2 * kPattern.size();

    enum class State : std::uint8_t { idle, settling, sampling };

    class Machine : public core::StateMachine<Machine, State, State::idle, 3> {
     public:
      void Step(State cs, State& ns, ExpanderModule& self, core::Time now) {
        switch (cs) {
          case State::idle:
            if (self.requested_) {
              self.requested_ = false;
              self.Begin(now);
              ns = State::settling;
            }
            break;
          case State::settling:
            if (!self.Driver().pending() && !self.Sensor().pending()) {
              self.confirmed_at_ = now;
              ns = State::sampling;
            } else if (now - self.started_at_ > kStepDeadlineUs) {
              self.Fail("write not confirmed");
              ns = State::idle;
            }
            break;
          case State::sampling:
            if (const auto reading = self.Sensor().read().last;
                reading && now - reading->age >= self.confirmed_at_) {
              const Level expected = kPattern[self.step_ % kPattern.size()];
              if (reading->level != expected) {
                self.Fail(enum_name(reading->level));
                ns = State::idle;
              } else if (++self.step_ == kSteps) {
                self.Finish();
                ns = State::idle;
              } else {
                self.Begin(now);
                ns = State::settling;
              }
            } else if (now - self.started_at_ > kStepDeadlineUs) {
              self.Fail("no fresh sample");
              ns = State::idle;
            }
            break;
        }
      }
    };

    bool Busy() const {
      return requested_ || machine_.state() != State::idle || !request_.idle();
    }

    // The first pattern drives out -> in, the second in -> out.
    unsigned DriverLine() const { return step_ < kPattern.size() ? out_ : in_; }

    unsigned SensorLine() const { return step_ < kPattern.size() ? in_ : out_; }

    io::gpio::Pin Driver() const { return expander_.pin(DriverLine()); }

    io::gpio::Pin Sensor() const { return expander_.pin(SensorLine()); }

    void Begin(core::Time now) {
      started_at_ = now;
      const Level level = kPattern[step_ % kPattern.size()];
      (void)Sensor().set_direction(Direction::input);
      (void)Driver().set_direction(Direction::output, level);
    }

    void Fail(const char* why) {
      why_ = why;
      failed_ = true;
      Finish();
    }

    void Finish() {
      (void)expander_.pin(out_).set_direction(Direction::input);
      (void)expander_.pin(in_).set_direction(Direction::input);
      request_.fired();
    }

    void Report() {
      if (failed_) {
        I_("loopback P{}.{}->P{}.{} step {}: fail ({})", DriverLine() / 8u,
           DriverLine() % 8u, SensorLine() / 8u, SensorLine() % 8u,
           static_cast<unsigned>(step_), why_);
      }
      I_("exp loopback {}<->{}: {}", static_cast<unsigned>(out_),
         static_cast<unsigned>(in_), failed_ ? "fail" : "pass");
    }

    static core::Status Map(hal::Status status) {
      return status == hal::Status::ok ? core::Status::ok
                                       : core::Status::invalid_argument;
    }

    Platform& platform_;
    Expander& expander_;
    Machine machine_;
    core::Time started_at_ = 0, confirmed_at_ = 0;
    std::uint8_t out_ = 0, in_ = 0;
    std::size_t step_ = 0;
    bool requested_ = false, failed_ = false;
    const char* why_ = "";
    core::ReplyRequest request_;  // who asked for the loopback
  };


}  // namespace tasuki::drivers
