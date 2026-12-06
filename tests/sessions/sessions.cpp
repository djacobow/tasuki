// Console sessions, phase 1 (docs/design/sessions.md): which session work runs
// in. Output routing is phase 2; here every line still goes to the logger.

#include <chrono>

#include "console/console.hpp"
#include "core/schedule/application.hpp"
#include "io_streams/fake_stream.hpp"
#include "support.hpp"

namespace core = tasuki::core;
namespace test = testing;
using testing_streams::FakeStream;
using namespace std::chrono_literals;

namespace {
  // Records the session its command, job, task and timer callback see.
  struct Probe : core::Module<Probe, test::Event> {
    static constexpr const char* name() { return "probe"; }

    static constexpr auto commands() {
      return std::array{
          TASUKI_COMMAND(Probe, Where, "where", "Record the session"),
          TASUKI_COMMAND(Probe, Later, "later", "Record it in a job"),
          TASUKI_COMMAND(Probe, Arm, "arm", "Record it in a timer")};
    }

    static constexpr auto tasks() {
      return std::array{TASUKI_TASK(Probe, Tick)};
    }

    core::ReplyTo command, step, task, in_timer;
    bool fired = false, ticked = false, stepped = false;

    core::Status Where(core::CommandArguments) {
      command = this->scheduler().reply_to();
      return core::Status::ok;
    }

    core::Status Later(core::CommandArguments) {
      return this->scheduler().start(job_);
    }

    core::Status Arm(core::CommandArguments) {
      return this->template timer<&Probe::Fired>(1ms);
    }

    void Tick() {
      task = this->scheduler().reply_to();
      ticked = true;
    }

    void Fired() {  // interrupt context
      in_timer = this->scheduler().reply_to();
      fired = true;
    }

   private:
    core::JobStep Step(const core::JobTurn&) {
      step = this->scheduler().reply_to();
      stepped = true;
      return core::JobStep::done;
    }

    core::Job job_ = core::Job::bind<&Probe::Step>(*this, "probe", "step");
  };

  struct Bench {
    test::Fake platform;
    FakeStream a, b;
    tasuki::console::Console<test::Event, test::Fake, 2> console{
        platform, {a.stream(), b.stream()}};
    Probe probe;
    test::TestModule controller;
    decltype(core::make_logger(
        platform, core::SubscriberList{console.subscriber()})) logger{
        platform, core::SubscriberList{console.subscriber()}};
    decltype(core::make_application<test::Event>(
        platform, core::ModuleList{&console, &probe, &controller}, logger,
        core::CommandSourceList{console.command_source()})) app =
        core::make_application<test::Event>(
            platform, core::ModuleList{&console, &probe, &controller}, logger,
            core::CommandSourceList{console.command_source()});

    core::ReplyTo SessionOf(std::size_t index, const FakeStream& stream) {
      return {&console.session(index), stream.connection};
    }

    // Runs the actions 5, 10 and 15 ms in, then stops: room for the console
    // to poll typed lines (every millisecond) and run their commands.
    void Run(std::function<void()> first, std::function<void()> second,
             std::function<void()> third = {}) {
      controller.first_action = std::move(first);
      controller.second_action = std::move(second);
      controller.third_action = [&, third = std::move(third)] {
        if (third) {
          third();
        }
        (void)app.scheduler().stop();
      };
      REQUIRE(app.scheduler().schedule<&test::TestModule::first>(
                  controller, 5ms) == core::Status::ok);
      REQUIRE(app.scheduler().schedule<&test::TestModule::second>(
                  controller, 10ms) == core::Status::ok);
      REQUIRE(app.scheduler().schedule<&test::TestModule::third>(
                  controller, 15ms) == core::Status::ok);
      REQUIRE(app.run() == core::Status::ok);
    }
  };
}  // namespace

TEST_CASE("a command runs in the session of the stream its line came from") {
  Bench bench;
  bench.a.type("probe where\n");
  bench.Run(
      [&] {
        CHECK(bench.probe.command == bench.SessionOf(0, bench.a));
        bench.b.type("probe where\n");
      },
      [&] {
        CHECK(bench.probe.command == bench.SessionOf(1, bench.b));
        CHECK_FALSE(bench.probe.command == bench.SessionOf(0, bench.a));
      });
}

TEST_CASE("a job keeps its starter's session; tasks and timers have none") {
  Bench bench;
  bench.a.type("probe later\nprobe arm\n");
  REQUIRE(bench.app.scheduler().schedule<&Probe::Tick>(bench.probe, 2ms) ==
          core::Status::ok);
  bench.Run(
      [&] {
        CHECK(bench.probe.stepped);
        CHECK(bench.probe.step == bench.SessionOf(0, bench.a));
        CHECK(bench.probe.ticked);
        CHECK(bench.probe.task.empty());
      },
      [&] {
        CHECK(bench.probe.fired);
        CHECK(bench.probe.in_timer.empty());  // interrupts never have a session
      });
}

TEST_CASE("a reply handle expires when its stream reconnects") {
  Bench bench;
  bench.a.type("probe where\n");
  bench.Run(
      [&] {
        const auto reply = bench.probe.command;
        REQUIRE_FALSE(reply.empty());
        CHECK_FALSE(reply.expired());
        bench.a.reconnect();
        CHECK(reply.expired());
        CHECK(reply.session->connection() == bench.a.connection);
      },
      [] {});
}

TEST_CASE("enter() runs a scope in a captured session and restores the last") {
  Bench bench;
  bench.a.type("probe where\n");
  bench.Run(
      [&] {
        auto& scheduler = bench.app.scheduler();
        CHECK(scheduler.reply_to().empty());  // a task: no session
        {
          auto in = scheduler.enter(bench.probe.command);
          CHECK(scheduler.reply_to() == bench.probe.command);
          {
            auto inner = scheduler.enter(bench.SessionOf(1, bench.b));
            CHECK(scheduler.reply_to() == bench.SessionOf(1, bench.b));
          }
          CHECK(scheduler.reply_to() == bench.probe.command);
        }
        CHECK(scheduler.reply_to().empty());
      },
      [] {});
}
