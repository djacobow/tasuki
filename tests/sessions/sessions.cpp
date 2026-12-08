// Console sessions (docs/design/sessions.md): which session work runs in
// (CORE-005-03, CORE-014-06, SVC-003-04), and where its output goes
// (CORE-024): a session's lines to its own stream, diagnostic lines to all.

#include <chrono>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "console/console.hpp"
#include "core/logging/log_format.hpp"
#include "core/schedule/application.hpp"
#include "drivers/adapters/line_loopback.hpp"
#include "drivers/adapters/ssd1306.hpp"
#include "io_streams/fake_stream.hpp"
#include "machine_check/module.hpp"
#include "support.hpp"

namespace core = tasuki::core;
namespace test = testing;
using testing_streams::FakeStream;
using namespace std::chrono_literals;

namespace {
  // Records the session its command, job, task and timer callback see, and
  // logs for the audience tests.
  struct Probe : core::Module<Probe, test::Event> {
    static constexpr const char* name() { return "probe"; }

    static constexpr auto commands() {
      return std::array{
          TASUKI_COMMAND(Probe, Where, "where", "Record the session"),
          TASUKI_COMMAND(Probe, Later, "later", "Record it in a job"),
          TASUKI_COMMAND(Probe, Arm, "arm", "Record it in a timer"),
          TASUKI_COMMAND(Probe, Say, "say", "Reply with one line"),
          TASUKI_COMMAND(Probe, Warn, "warn", "Log an error both ways"),
          TASUKI_COMMAND(Probe, Many, "many", "Reply with many lines"),
          TASUKI_COMMAND(Probe, Count, "count", "List numbered lines"),
          TASUKI_COMMAND(Probe, Split, "split",
                         "Reply in two lines, with between in the middle"),
          TASUKI_COMMAND(Probe, Stats, "stats",
                         "List stats() as `board stats` does"),
          TASUKI_COMMAND(Probe, Fill, "fill",
                         "Reply with three 60-byte lines")};
    }

    static constexpr auto tasks() {
      return std::array{TASUKI_TASK(Probe, Tick)};
    }

    core::ReplyTo command, step, task, in_timer;
    std::function<void()> between;
    bool fired = false, ticked = false, stepped = false;
    int said = 0;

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

    core::Status Say(core::CommandArguments) {
      ++said;
      I_("said once");
      return core::Status::ok;
    }

    core::Status Warn(core::CommandArguments) {
      E_("for the caller");
      GE_("for everyone");
      return core::Status::ok;
    }

    core::Status Many(core::CommandArguments) {
      for (int line = 0; line < 8; ++line) {
        I_("line {} of a reply too long for its budget", line);
      }
      return core::Status::ok;
    }

    core::Status Split(core::CommandArguments) {
      I_("first half");
      if (between) {
        between();
      }
      I_("second half");
      return core::Status::ok;
    }

    core::Status Count(core::CommandArguments) {
      return this->scheduler().list<&Probe::CountReport>(*this, 12);
    }

    core::Status Fill(core::CommandArguments) {
      for (int line = 0; line < 3; ++line) {
        I_("{}",
           std::string_view{
               "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"});
      }
      return core::Status::ok;
    }

    core::Status Stats(core::CommandArguments) {
      return this->scheduler().list<&Probe::StatsReport>(*this, 0);
    }

    void StatsReport(std::uint32_t) {
      if (stats) {
        stats(this->scheduler());
      }
    }

    std::function<void(core::SchedulerInterface<test::Event>&)> stats;

    void CountReport(std::uint32_t lines) {
      for (std::uint32_t line = 0; line < lines; ++line) {
        I_("count {}", line);
      }
    }

    void Tick() {
      task = this->scheduler().reply_to();
      ticked = true;
    }

    void Fired() {  // interrupt context
      in_timer = this->scheduler().reply_to();
      E_("from an interrupt");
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

  // `board timer`'s pattern (platform/stm32/boards/board.hpp) on the host:
  // the requester captured when armed, "Timer fired" reported from a task
  // once its stream has room.
  struct Alarm : core::Module<Alarm, test::Event> {
    static constexpr const char* name() { return "alarm"; }

    static constexpr auto commands() {
      return std::array{TASUKI_COMMAND(Alarm, Soon, "soon", "Fire in 3 ms"),
                        TASUKI_COMMAND(Alarm, Late, "late", "Fire in 40 ms")};
    }

    static constexpr auto tasks() {
      return std::array{TASUKI_TASK(Alarm, Report)};
    }

    core::Status Soon(core::CommandArguments) { return Arm(3ms); }

    core::Status Late(core::CommandArguments) { return Arm(40ms); }

    // As platform/stm32/boards/board.hpp's `board timer`, without the guard
    // (the fake platform fires timers only between tasks).
    core::Status Arm(std::chrono::microseconds delay) {
      if (!request.accept(this->scheduler().reply_to())) {
        return core::Status::busy;
      }
      const auto status = this->template timer<&Alarm::Fired>(delay);
      if (status != core::Status::ok) {
        request.done();
      }
      return status;
    }

    void Fired() {  // interrupt context
      if (request.fired()) {
        (void)this->scheduler().template schedule<&Alarm::Report>(*this, 0us);
      }
    }

    void Report() {
      if (!request.reporting()) {
        return;
      }
      if (!request.ready(this->scheduler().now())) {
        (void)this->scheduler().template schedule<&Alarm::Report>(*this, 1ms);
        return;
      }
      {
        auto in = this->scheduler().enter(request.reply());
        I_("Timer fired");
      }
      ++reports;
      request.done();
    }

    std::size_t reports = 0;
    core::ReplyRequest request;
  };

  // Runs one action every 2 ms, then stops the scheduler: room for the
  // console to poll typed lines (every millisecond), run their commands and
  // step jobs in between. An empty action just waits.
  struct Script : core::Module<Script, test::Event> {
    static constexpr const char* name() { return "script"; }

    static constexpr auto tasks() {
      return std::array{
          core::periodic_task<Script>("step", &Script::Step, 2ms)};
    }

    std::vector<std::function<void()>> actions;
    std::size_t next = 0;

    void Step() {
      if (next < actions.size()) {
        if (actions[next]) {
          actions[next]();
        }
        ++next;
      } else {
        (void)this->scheduler().stop();
      }
    }
  };

  // Two quiet streams (no device echo, so their output is only lines), a
  // small reply budget on each.
  struct QuietStream : FakeStream {
    explicit QuietStream(bool echoes = false) {
      echo = echoes;
      delivery.reply_budget = 200;
    }
  };

  struct Bench {
    // echo: whether stream a echoes typed input, as a terminal's port does;
    // format: the sessions' line format.
    explicit Bench(bool echo = false, tasuki::console::Format format =
                                          tasuki::console::Format::plain)
        : echo_a(echo), format(format) {}

    bool echo_a;
    tasuki::console::Format format;
    test::Fake platform;
    QuietStream a{echo_a}, b;
    tasuki::console::Console<test::Event, test::Fake, 2> console{
        platform, {a.stream(), b.stream()}, format};
    Probe probe;
    Alarm alarm;
    Script script;
    decltype(core::make_logger(
        platform, core::SubscriberList{console.subscriber()})) logger{
        platform, core::SubscriberList{console.subscriber()}};
    decltype(core::make_application<test::Event>(
        platform, core::ModuleList{&console, &probe, &alarm, &script}, logger,
        core::CommandSourceList{console.command_source()})) app =
        core::make_application<test::Event>(
            platform, core::ModuleList{&console, &probe, &alarm, &script},
            logger, core::CommandSourceList{console.command_source()});

    core::ReplyTo SessionOf(std::size_t index, const FakeStream& stream) {
      return {&console.port(index), stream.connection};
    }

    void Run(std::vector<std::function<void()>> actions) {
      script.actions = std::move(actions);
      REQUIRE(app.run() == core::Status::ok);
    }
  };

  // The messages of an output's log lines, in order, without the log prefix
  // (and location), the plain format's "! " or line end; other text
  // (markers) as it is.
  std::vector<std::string> Messages(const std::string& output) {
    std::vector<std::string> messages;
    std::size_t start = 0;
    while (start < output.size()) {
      auto end = output.find("\r\n", start);
      if (end == std::string::npos) {
        end = output.size();
      }
      std::string line = output.substr(start, end - start);
      const auto colon = line.find(": ");
      if (line.starts_with("[") && colon != std::string::npos) {
        line = line.substr(colon + 2);
        const auto where = line.find(" (sessions.cpp:");
        if (where != std::string::npos) {
          line = line.substr(0, where);
        }
      } else if (line.starts_with("! ")) {
        line = line.substr(2);
      }
      messages.push_back(line);
      start = end + 2;
    }
    return messages;
  }

  // An output's lines as written, without line ends.
  std::vector<std::string> Lines(const std::string& output) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < output.size()) {
      auto end = output.find("\r\n", start);
      if (end == std::string::npos) {
        end = output.size();
      }
      lines.push_back(output.substr(start, end - start));
      start = end + 2;
    }
    return lines;
  }

  // Whether a line is a timestamped log line (it starts with the timestamp).
  bool Prefixed(const std::string& line) {
    return line.starts_with("[000:") && line.find("] ") == 17;
  }

  // The line whose message (as Messages() finds it) is text.
  std::string LineOf(const std::string& output, std::string_view text) {
    for (const auto& line : Lines(output)) {
      if (Messages(line + "\r\n").front() == text) {
        return line;
      }
    }
    return "";
  }

  std::size_t Count(const std::vector<std::string>& lines,
                    std::string_view text) {
    return static_cast<std::size_t>(
        std::count(lines.begin(), lines.end(), std::string(text)));
  }
}  // namespace

TEST_CASE("a command runs in the session of the stream its line came from") {
  Bench bench;
  bench.a.type("probe where\n");
  bench.Run({{},
             [&] {
               CHECK(bench.probe.command == bench.SessionOf(0, bench.a));
               bench.b.type("probe where\n");
             },
             {},
             [&] {
               CHECK(bench.probe.command == bench.SessionOf(1, bench.b));
               CHECK_FALSE(bench.probe.command == bench.SessionOf(0, bench.a));
             }});
}

TEST_CASE("a job keeps its starter's session; tasks and timers have none") {
  Bench bench;
  bench.a.type("probe later\nprobe arm\n");
  REQUIRE(bench.app.scheduler().schedule<&Probe::Tick>(bench.probe, 2ms) ==
          core::Status::ok);
  bench.Run({{},
             {},
             [&] {
               CHECK(bench.probe.stepped);
               CHECK(bench.probe.step == bench.SessionOf(0, bench.a));
               CHECK(bench.probe.ticked);
               CHECK(bench.probe.task.empty());
             },
             {},
             [&] {
               CHECK(bench.probe.fired);
               CHECK(bench.probe.in_timer.empty());  // never in an interrupt
             }});
}

TEST_CASE("a reply handle expires when its stream reconnects") {
  Bench bench;
  bench.a.type("probe where\n");
  bench.Run({{}, [&] {
               const auto reply = bench.probe.command;
               REQUIRE_FALSE(reply.empty());
               CHECK_FALSE(reply.expired());
               bench.a.reconnect();
               CHECK(reply.expired());
               CHECK(reply.port->connection() == bench.a.connection);
             }});
}

TEST_CASE("enter() runs a scope in a captured session and restores the last") {
  Bench bench;
  bench.a.type("probe where\n");
  bench.Run({{}, [&] {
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
             }});
}

#if TASUKI_LOGGING
// What sessions are for; without logging there is no output to route.
// The reason for sessions (docs/design/sessions.md, acceptance tests).
TEST_CASE("a stalled session neither delays nor sees another's command") {
  Bench bench;
  // B's help, with room to spare, is the whole listing.
  bench.b.type("help\n");
  std::vector<std::string> listing;
  bench.Run({{},
             {},
             {},
             {},
             [&] {
               listing = Messages(bench.b.output);
               bench.b.output.clear();
               // A has room for its reply budget, so it takes "help", but
               // not for the whole listing: it stalls part way.
               bench.a.capacity = 260;
               bench.a.type("help\n");
             },
             {},
             {},
             [&] {
               CHECK(Messages(bench.a.output).size() < listing.size());
               bench.b.type("probe say\n");
             },
             {},
             {},
             [&] {
               // B: its echo and reply, once; A: neither.
               CHECK(Messages(bench.b.output) ==
                     std::vector<std::string>{"> probe say", "said once"});
               CHECK(bench.probe.said == 1);
               CHECK(Count(Messages(bench.a.output), "said once") == 0);
               CHECK(Count(Messages(bench.a.output), "> probe say") == 0);
               bench.a.capacity = 8192;  // room again: A's listing resumes
             },
             {},
             {},
             {},
             {},
             [&] {
               auto a = Messages(bench.a.output);
               REQUIRE(a.size() == listing.size());
               CHECK(a == listing);  // nothing skipped or repeated
             }});
  REQUIRE(listing.size() > 4);
  CHECK(listing.front() == "> help");
}

TEST_CASE(
    "a session's output reaches it alone; global lines reach every port") {
  Bench bench;
  bench.a.type("probe warn\nprobe arm\n");
  bench.Run({{}, {}, {}, {}, [&] {
               const auto a = Messages(bench.a.output);
               const auto b = Messages(bench.b.output);
               CHECK(Count(a, "for the caller") == 1);  // E_ in a command
               CHECK(Count(b, "for the caller") == 0);
               CHECK(Count(a, "for everyone") == 1);  // GE_
               CHECK(Count(b, "for everyone") == 1);
               CHECK(Count(a, "from an interrupt") == 1);  // E_, no session
               CHECK(Count(b, "from an interrupt") == 1);
               CHECK(Count(b, "> probe warn") == 0);
             }});
}

TEST_CASE("a reply past its port's budget is dropped and marked") {
  Bench bench;
  bench.a.type("probe many\nprobe say\n");
  bench.Run(
      {{}, {}, {}, [&] {
         const auto a = Messages(bench.a.output);
         // Some lines went, the rest were dropped, and the next output
         // starts with the marker.
         CHECK(Count(a, "line 0 of a reply too long for its budget") == 1);
         CHECK(Count(a, "line 7 of a reply too long for its budget") == 0);
         const auto marker =
             std::find_if(a.begin(), a.end(), [](const auto& line) {
               return line.starts_with("<< ") &&
                      line.ends_with(" bytes dropped >>");
             });
         REQUIRE(marker != a.end());
         CHECK(*(marker + 1) == "> probe say");
         CHECK(Count(a, "said once") == 1);
       }});
}

TEST_CASE("a session takes its next line only once a whole reply fits") {
  Bench bench;
  bench.Run({{},
             [&] {
               bench.a.capacity = bench.a.output.size() + 150;  // < budget
               bench.a.type("probe say\n");
             },
             {},
             {},
             [&] {
               CHECK(bench.probe.said == 0);  // left unread
               CHECK(bench.a.output.empty());
               bench.a.capacity = 4096;
             },
             {},
             [&] {
               CHECK(bench.probe.said == 1);
               CHECK(Messages(bench.a.output) ==
                     std::vector<std::string>{"> probe say", "said once"});
             }});
}

TEST_CASE("a session's listing ends when its connection does") {
  // Timestamped lines (about 60 bytes), so the listing outgrows the room.
  Bench bench(false, tasuki::console::Format::timestamped);
  bench.Run({{},
             [&] {
               bench.a.capacity = 260;
               bench.a.type("probe count\n");
             },
             {},
             {},
             [&] {
               const auto a = Messages(bench.a.output);
               CHECK(Count(a, "count 0") == 1);
               CHECK(Count(a, "count 11") == 0);  // stalled
               bench.a.reconnect();
               bench.a.output.clear();
               bench.a.capacity = 8192;
             },
             {},
             {},
             [&] {
               CHECK(bench.a.output.empty());  // nothing for the new one
               bench.a.type("probe count\n");  // and the listing is free
             },
             {},
             {},
             {},
             [&] {
               const auto a = Messages(bench.a.output);
               CHECK(Count(a, "count 0") == 1);
               CHECK(Count(a, "count 11") == 1);
             }});
}

TEST_CASE("a line typed in pieces runs when the budget is a whole write") {
  // The STM32 UART's budget equals its largest write (768 bytes); a line
  // echoed as it arrives must still be taken (a bench regression).
  Bench bench(true);
  bench.a.max_write = 200;  // the budget
  bench.Run({{},
             [&] { bench.a.type("probe s"); },
             [&] { bench.a.type("ay\n"); },
             {},
             [&] { CHECK(bench.probe.said == 1); }});
}

TEST_CASE("a session recovers from input overrun at the next whole line") {
  Bench bench;
  bench.Run({{},
             [&] {
               // 70 bytes into a 64-byte input: 6 dropped, mid-line.
               bench.a.type(std::string(70, 'x'));
             },
             [&] { bench.a.type("tail\nprobe say\n"); },
             {},
             {},
             [&] {
               CHECK(bench.probe.said == 1);
               CHECK(Messages(bench.a.output) ==
                     std::vector<std::string>{
                         "<< input overrun: 75 bytes discarded >>",
                         "> probe say", "said once"});
             }});
}

TEST_CASE("nothing reaches a connection that began after the request") {
  Bench bench;
  core::Status late = core::Status::ok;
  bench.a.type("probe where\n");
  bench.Run({{},
             [&] {
               // Reset between entering a handle and writing.
               const auto reply = bench.probe.command;
               bench.a.reconnect();
               bench.a.output.clear();
               auto in = bench.app.scheduler().enter(reply);
               late = bench.app.scheduler().log(core::Level::info, "late");
               // And between two lines of one synchronous reply.
               bench.probe.between = [&] { bench.a.reconnect(); };
               bench.a.type("probe split\n");
             },
             {},
             {},
             [&] {
               CHECK(late == core::Status::disconnected);
               const auto a = Messages(bench.a.output);
               CHECK(Count(a, "late") == 0);
               CHECK(Count(a, "first half") == 1);
               CHECK(Count(a, "second half") == 0);
               CHECK(Count(Messages(bench.b.output), "second half") == 0);
             }});
}

TEST_CASE("a timer's reply goes to whoever armed it, from a task") {
  Bench bench;
  bench.a.type("alarm soon\n");
  bench.Run({{},
             [&] { bench.b.type("probe say\n"); },
             {},
             {},
             [&] {
               CHECK(Count(Messages(bench.a.output), "Timer fired") == 1);
               CHECK(Count(Messages(bench.b.output), "Timer fired") == 0);
               CHECK(bench.alarm.request.idle());
             }});
}

TEST_CASE("a fired timer's reply cannot be taken over before it is out") {
  Bench bench;
  auto& scheduler = bench.app.scheduler();
  bench.a.type("alarm late\n");
  bench.Run({{},
             [&] {
               REQUIRE(bench.alarm.request.armed());
               // A again, from the same connection, while armed: the due
               // time moves and one report follows.
               bench.a.type("alarm late\n");
             },
             {},
             [&] {
               // Fired, its report task not yet run: B is busy.
               bench.alarm.Fired();
               REQUIRE(bench.alarm.request.reporting());
               auto in = scheduler.enter(bench.SessionOf(1, bench.b));
               CHECK(bench.alarm.Arm(3ms) == core::Status::busy);
             },
             {},
             {},
             [&] {
               CHECK(Count(Messages(bench.a.output), "Timer fired") == 1);
               CHECK(Count(Messages(bench.b.output), "Timer fired") == 0);
               (void)scheduler.cancel_timer<&Alarm::Fired>(bench.alarm);
             }});
}

TEST_CASE("a timer's reply for a connection that has ended goes nowhere") {
  Bench bench;
  bench.a.type("alarm soon\n");
  bench.Run({{},
             [&] {
               bench.a.reconnect();
               bench.a.output.clear();
             },
             {},
             {},
             [&] {
               CHECK(bench.a.output.empty());
               CHECK(Count(Messages(bench.b.output), "Timer fired") == 0);
               CHECK(bench.alarm.request.idle());
             }});
}

TEST_CASE("a delayed result waits for room and arrives once") {
  Bench bench;
  bench.a.type("alarm late\n");
  std::vector<std::function<void()>> steps{
      {}, [&] {
        bench.a.capacity = bench.a.output.size() + 40;  // less than a line
      }};
  steps.resize(steps.size() + 25);  // 50 ms: past the 40 ms timer
  steps.push_back([&] {
    CHECK(Count(Messages(bench.a.output), "Timer fired") == 0);
    CHECK(bench.alarm.request.reporting());  // kept, not lost
    bench.a.capacity = 4096;
  });
  steps.resize(steps.size() + 2);
  steps.push_back([&] {
    CHECK(Count(Messages(bench.a.output), "Timer fired") == 1);
    CHECK(bench.alarm.request.idle());
  });
  bench.Run(std::move(steps));
}

TEST_CASE(
    "the plain format: the command marked, its reply bare, its errors "
    "marked, diagnostic lines prefixed") {
  Bench bench;
  bench.a.type("probe say\nprobe warn\n");
  bench.Run({{}, {}, {}, [&] {
               const auto a = Lines(bench.a.output);
               CHECK(Count(a, "> probe say") == 1);
               CHECK(Count(a, "said once") == 1);
               CHECK(Count(a, "! for the caller") == 1);  // E_ in a command
               CHECK(Prefixed(LineOf(bench.a.output, "for everyone")));  // GE_
               CHECK(Prefixed(LineOf(bench.b.output, "for everyone")));
             }});
}

TEST_CASE("log format changes one session's format until it reconnects") {
  Bench bench;
  bench.a.type("log format timestamped\nprobe say\n");
  bench.b.type("probe say\n");
  bench.Run({{},
             {},
             {},
             [&] {
               CHECK(
                   Prefixed(LineOf(bench.a.output, "Log format timestamped")));
               CHECK(Prefixed(LineOf(bench.a.output, "said once")));
               CHECK(Count(Lines(bench.b.output), "said once") == 1);  // bare
               bench.a.reconnect();
               bench.a.output.clear();
               bench.a.type("probe say\n");
             },
             {},
             [&] {
               // A new connection starts with the console's format.
               CHECK(Count(Lines(bench.a.output), "said once") == 1);
             }});
}

TEST_CASE(
    "log level hides diagnostic lines below it on that port only, never the "
    "session's own replies") {
  Bench bench;
  const core::LogRecord warning{0, core::Level::warning, "test", "task",
                                "a diagnostic warning"};
  const core::LogRecord error{0, core::Level::error, "test", "task",
                              "a diagnostic error"};
  bench.a.type("log level error\nprobe say\n");
  bench.Run({{},
             {},
             {},
             [&] {
               CHECK(bench.console.port(0).level() == core::Level::error);
               CHECK(Count(Lines(bench.a.output), "Log level error") == 1);
               CHECK(Count(Lines(bench.a.output), "said once") == 1);
               bench.console.output(warning);
               bench.console.output(error);
               const auto a = Messages(bench.a.output);
               const auto b = Messages(bench.b.output);
               CHECK(Count(a, "a diagnostic warning") == 0);
               CHECK(Count(a, "a diagnostic error") == 1);
               CHECK(Count(b, "a diagnostic warning") == 1);
               bench.a.reconnect();
             },
             {},
             [&] {
               // A new connection starts at info.
               bench.console.output(warning);  // after the connection check
               CHECK(bench.console.port(0).level() == core::Level::info);
               CHECK(Count(Messages(bench.a.output), "a diagnostic warning") ==
                     1);
             }});
}

TEST_CASE("log commands outside a session are refused") {
  Bench bench;
  bench.Run({{}, [&] {
               CHECK(bench.console.command_source().dispatch(
                         "log level debug") == core::Status::invalid_context);
               CHECK(bench.console.port(0).level() == core::Level::info);
             }});
}
#endif

TEST_CASE("each formatter's size is the length of what it formats") {
  const core::LogRecord plain{3'723'004'000, core::Level::info, "board",
                              "Version", "Application 0.1"};
  core::LogRecord located = plain;
  located.severity = core::Level::warning;
  located.location = {"careful.cpp", 1234};
  for (const auto* formatter :
       {&core::kLogFormat, &core::kLogFormatWithoutLocations,
        &core::kPlainFormat}) {
    for (const auto& record : {plain, located}) {
      for (const auto kind :
           {core::LineKind::reply, core::LineKind::diagnostic}) {
        core::LogScratch scratch;
        std::string text;
        for (const auto piece :
             formatter->format(record, kind, scratch).view()) {
          text += piece;
        }
        CHECK(formatter->size(record, kind) == text.size());
      }
    }
  }
  // The timestamped format is the log line as it has always been.
  core::LogScratch scratch;
  std::string text;
  for (const auto piece :
       core::kLogFormat.format(located, core::LineKind::reply, scratch)
           .view()) {
    text += piece;
  }
  CHECK(text ==
        "[000:01:02:03.004] W board.Version         : Application 0.1"
        " (careful.cpp:1234)\r\n");
  // The plain format: a reply bare, its warnings marked; diagnostic
  // lines timestamped.
  auto formatted = [](const core::LogRecord& record, core::LineKind kind) {
    core::LogScratch scratch;
    std::string line;
    for (const auto piece :
         core::kPlainFormat.format(record, kind, scratch).view()) {
      line += piece;
    }
    return line;
  };
  CHECK(formatted(plain, core::LineKind::reply) == "Application 0.1\r\n");
  CHECK(formatted(located, core::LineKind::reply) == "! Application 0.1\r\n");
  CHECK(formatted(located, core::LineKind::diagnostic) == text);
}

namespace {
  // A stand-in for a generated gen::Io: the `console` node's ports and
  // format, as tools/tasuki_io/gen_cpp.py emits them.
  struct DescribedIo {
    std::array<tasuki::io::stream::Stream, 2> console_ports;
    static constexpr auto console_format = std::string_view{"timestamped"};
  };
}  // namespace

// IO-015-19: a console built from a description takes its ports and format.
TEST_CASE("a described console takes its ports and format from the Io") {
  test::Fake platform;
  FakeStream a, b;
  const DescribedIo io{{a.stream(), b.stream()}};
  tasuki::console::DescribedConsole<test::Event, test::Fake, DescribedIo>
      console{platform, io};
  static_assert(
      std::is_same_v<decltype(console),
                     tasuki::console::Console<test::Event, test::Fake, 2>>);
  (void)console.get_line();  // a new connection applies the format
  CHECK(&console.port(0).formatter() == &core::kLogFormat);
  CHECK(&console.port(1).formatter() == &core::kLogFormat);
}

#if TASUKI_LOGGING
// The rest check what reaches each port; without logging nothing does.

// IO-015-16, IO-015-17: `board stats` shows each port's transport and reply
// counters in rows short enough to arrive whole, even at their widest.
TEST_CASE("console statistics rows keep every counter at its widest") {
  Bench bench;
  bench.a.counters.rx_bytes = 18446744073709551615u;
  bench.a.counters.tx_bytes = 10000000000000000000u;  // grows as it writes
  bench.a.counters.tx_dropped = 4294966295u;  // grows if a write is refused
  bench.a.counters.line_errors = 4294967295u;
  bench.probe.stats = [&](core::SchedulerInterface<test::Event>& scheduler) {
    bench.console.log_statistics(scheduler);
  };
  bench.a.type("probe stats\n");
  bench.Run({nullptr, nullptr, nullptr, nullptr, nullptr, nullptr});
  const auto lines = Lines(bench.a.output);
  auto row = [&](std::string_view start) {
    for (const auto& line : lines) {
      if (line.starts_with(start)) {
        return line;
      }
    }
    return std::string{};
  };
  const auto transport = row("console port0: rx ");
  CHECK(transport.starts_with("console port0: rx 18446744073709551615 tx 1"));
  // (The fake stream counts dropped input bytes in its own ring.)
  CHECK(transport.ends_with(" bytes, 0 dropped input bytes"));
  const auto writes = row("console port0: 42");
  CHECK(
      writes.ends_with(" dropped writes, 4294967295 line errors, 0 log lines"
                       " dropped"));
  CHECK(row("console port0: 0 replies") ==
        "console port0: 0 replies over budget, 0 replies discarded");
  CHECK(row("console port1: 0 replies") ==
        "console port1: 0 replies over budget, 0 replies discarded");
}

namespace {
  // Two pins joined by a wire: an input reads the other pin while that one
  // drives, otherwise its pull-up.
  struct Wire {
    static inline std::array<tasuki::io::gpio::Level, 2> latch{};
    static inline std::array<bool, 2> driving{};

    template <std::size_t I>
    struct Pin {
      static void Set(tasuki::io::gpio::Level level) { latch[I] = level; }

      static tasuki::io::gpio::Level Get() {
        if (driving[I]) {
          return latch[I];
        }
        return driving[1 - I] ? latch[1 - I] : tasuki::io::gpio::Level::high;
      }

      static tasuki::hal::Status Configure(tasuki::io::gpio::Mode mode) {
        driving[I] = mode == tasuki::io::gpio::Mode::output ||
                     mode == tasuki::io::gpio::Mode::open_drain;
        return tasuki::hal::Status::ok;
      }

      static constexpr tasuki::io::gpio::Line::Operations kOps{Set, Get,
                                                               Configure};
    };
  };

  // An I2C bus with one lease and transfers that finish when Complete()
  // is called (as tests/ssd1306 does).
  struct DisplayBus {
    std::span<const tasuki::hal::i2c::Action> pending;
    tasuki::hal::i2c::Callback callback;
    bool leased = false;

    bool acquire() {
      if (leased) {
        return false;
      }
      leased = true;
      return true;
    }

    void release() { leased = false; }

    static const tasuki::hal::i2c::Device::Operations& Operations() {
      static constexpr tasuki::hal::i2c::Device::Operations operations{
          [](void* p, std::size_t,
             std::span<const tasuki::hal::i2c::Action> actions,
             tasuki::hal::i2c::Callback callback,
             std::optional<tasuki::hal::Duration>) {
            auto& bus = *static_cast<DisplayBus*>(p);
            bus.pending = actions;
            bus.callback = callback;
            return tasuki::hal::Status::ok;
          },
          [](void*, std::size_t) { return tasuki::hal::Statistics{}; },
          [](void*, std::size_t) {}};
      return operations;
    }

    void Complete() {
      if (!pending.empty()) {
        const auto actions = pending;
        pending = {};
        callback({tasuki::hal::Status::ok, 1u, actions});
      }
    }

    tasuki::hal::i2c::Device device{this, 0, &Operations()};
  };

  // Two console ports and one device module, run by a script.
  template <typename Device>
  struct DeviceBench {
    template <typename... Args>
    explicit DeviceBench(Args&&... args) : device(args...) {}

    test::Fake platform;
    QuietStream a, b;
    tasuki::console::Console<test::Event, test::Fake, 2> console{
        platform, {a.stream(), b.stream()}};
    Device device;
    Script script;
    decltype(core::make_logger(
        platform, core::SubscriberList{console.subscriber()})) logger{
        platform, core::SubscriberList{console.subscriber()}};
    decltype(core::make_application<test::Event>(
        platform, core::ModuleList{&console, &device, &script}, logger,
        core::CommandSourceList{console.command_source()})) app =
        core::make_application<test::Event>(
            platform, core::ModuleList{&console, &device, &script}, logger,
            core::CommandSourceList{console.command_source()});

    void Run(std::vector<std::function<void()>> actions) {
      script.actions = std::move(actions);
      REQUIRE(app.run() == core::Status::ok);
    }
  };
}  // namespace

// CORE-005-04: a second caller is busy until the first caller's result is
// out, even after the pins have finished.
TEST_CASE("a wire loopback's result cannot be taken over before it is out") {
  tasuki::drivers::LineLoopback loopback{
      tasuki::io::gpio::Line{&Wire::Pin<0>::kOps},
      tasuki::io::gpio::Line{&Wire::Pin<1>::kOps}};
  REQUIRE(loopback.init() == tasuki::hal::Status::ok);
  DeviceBench<tasuki::drivers::WireModule<test::Event>> bench(loopback);
  auto finish = [&] {
    for (int step = 0; step < 20 && loopback.busy(); ++step) {
      loopback.tick(0);
    }
  };
  bench.a.type("wire loopback\n");
  bench.Run(
      {{},
       [&] {
         bench.a.capacity = bench.a.output.size();  // A reads nothing
         finish();
         REQUIRE_FALSE(loopback.busy());
         bench.b.type("wire loopback\n");
       },
       {},
       [&] {
         CHECK(bench.b.output.find("status busy") != std::string::npos);
         bench.a.capacity = 4096;
       },
       {},
       {},
       [&] {
         CHECK(Count(Messages(bench.a.output), "wire loopback: pass") == 1);
         CHECK(Count(Messages(bench.b.output), "wire loopback: pass") == 0);
       }});
}

// CORE-005-04: the display frees its bus when the panel finishes, while its
// result waits for a requester who is not reading.
TEST_CASE("a display result waiting for its requester holds no bus") {
  DisplayBus bus;
  DeviceBench<tasuki::drivers::Ssd1306Module<DisplayBus, test::Event>> bench(
      bus, bus.device);
  bench.a.type("display init\n");
  std::vector<std::function<void()>> steps{
      {}, [&] { bench.a.capacity = bench.a.output.size(); }};
  for (int step = 0; step < 30; ++step) {
    steps.push_back([&] { bus.Complete(); });
  }
  steps.push_back([&] {
    CHECK_FALSE(bus.leased);  // another client may take the bus
    CHECK(Count(Messages(bench.a.output), "SSD1306 update complete") == 0);
    bench.b.type("display clear\n");
  });
  steps.push_back({});
  steps.push_back([&] {
    CHECK(bench.b.output.find("status busy") != std::string::npos);
    bench.a.capacity = 4096;
  });
  steps.push_back({});
  steps.push_back([&] {
    CHECK(Count(Messages(bench.a.output), "SSD1306 update complete") == 1);
  });
  bench.Run(std::move(steps));
}

// CORE-005-04: a requester whose stream stays full is waited for
// ReplyRequest::kWait at most; the result is then dropped and marked.
TEST_CASE("a delayed result waits for an unread stream only so long") {
  Bench bench;
  bench.a.type("alarm late\n");
  std::vector<std::function<void()>> steps{
      {}, [&] { bench.a.capacity = bench.a.output.size(); }};
  steps.resize(steps.size() + 950);  // 1.9 s, the wait starting at 40 ms
  steps.push_back([&] { CHECK(bench.alarm.request.reporting()); });
  steps.resize(steps.size() + 100);  // past 2 s
  steps.push_back([&] {
    CHECK(bench.alarm.request.idle());
    CHECK(bench.alarm.reports == 1);
    CHECK(Count(Messages(bench.a.output), "Timer fired") == 0);
    bench.a.capacity = 4096;
  });
  steps.resize(steps.size() + 2);
  steps.push_back([&] {
    CHECK(bench.a.output.find("bytes dropped >>") != std::string::npos);
  });
  bench.Run(std::move(steps));
}

// CORE-005-04: a completion with nothing armed schedules no report, and a
// same-connection re-arm while the result is due is busy: one result.
TEST_CASE("a stale timer completion reports nothing") {
  Bench bench;
  auto& scheduler = bench.app.scheduler();
  bench.a.type("alarm late\n");
  std::vector<std::function<void()>> steps{
      {}, [&] {
        bench.a.capacity = bench.a.output.size();  // hold the report back
        bench.alarm.Fired();                       // expiry, early
        REQUIRE(bench.alarm.request.reporting());
        auto in = scheduler.enter(bench.SessionOf(0, bench.a));
        CHECK(bench.alarm.Arm(40ms) == core::Status::busy);
        bench.a.capacity = 4096;
      }};
  steps.resize(steps.size() + 30);  // past the real 40 ms expiry
  steps.push_back([&] {
    CHECK(bench.alarm.reports == 1);
    CHECK(Count(Messages(bench.a.output), "Timer fired") == 1);
    CHECK(bench.alarm.request.idle());
    CHECK_FALSE(bench.alarm.request.fired());  // nothing armed: no report
  });
  bench.Run(std::move(steps));
}

// IO-015-17: erasing the line shown while it was typed counts against the
// reply's budget, so a reply that fits the budget never meets a full port;
// one exactly the budget is over it by the erase, and counted so.
TEST_CASE("the erase of a shown line counts against the reply budget") {
  Bench bench(true);  // stream a echoes, as a terminal's port does
  bench.a.type("probe fi");
  bench.Run({{},
             [&] {
               // Room for exactly one budget (200 bytes) below the shown
               // line: the echo (14 bytes) and three 62-byte lines fill it.
               bench.a.capacity = bench.a.output.size() + 200;
               bench.a.type("ll\n");
             },
             {},
             [&] {
               CHECK(bench.console.replies_over_budget(0) == 1);
               CHECK(bench.a.counters.tx_dropped == 0);  // no write refused
             }});
}

// IO-015-23: a connection that changes in the middle of output gets none of
// the previous connection's partly typed line.
TEST_CASE("a redraw never carries a typed line to the next connection") {
  Bench bench(true);  // stream a echoes, as a terminal's port does
  bench.a.type("probe sa");
  bench.Run(
      {{},
       [&] {
         REQUIRE(bench.a.output.find("probe sa") != std::string::npos);
         bench.a.before_write = [&] {
           bench.a.reconnect();  // a USB reset during the next write
           bench.a.output.clear();
         };
         bench.b.type("probe warn\n");  // a line for every port
       },
       {},
       [&] { CHECK(bench.a.output.find("probe sa") == std::string::npos); }});
}

// IO-015-23: a new connection's listing does not wait for the previous
// connection's listing to notice that its connection has ended.
TEST_CASE("a new connection's listing takes over one left by the last") {
  Bench bench(false, tasuki::console::Format::timestamped);
  bench.Run({{},
             [&] {
               bench.a.capacity = 260;
               bench.a.type("probe count\n");
             },
             {},
             [&] {
               REQUIRE(Count(Messages(bench.a.output), "count 11") == 0);
               bench.a.reconnect();
               bench.a.output.clear();
               bench.a.capacity = 8192;
               // The new session lists before the old listing steps again.
               auto in =
                   bench.app.scheduler().enter(bench.SessionOf(0, bench.a));
               CHECK(bench.probe.Count({}) == core::Status::ok);
             },
             {},
             {},
             {},
             [&] {
               const auto a = Messages(bench.a.output);
               CHECK(Count(a, "count 0") == 1);
               CHECK(Count(a, "count 11") == 1);
             }});
}

// IO-015-17: the input overrun notice takes room, so the line after it
// waits until a whole reply fits again.
TEST_CASE("the line after an input overrun waits for a whole reply's room") {
  Bench bench;
  const std::string row(60, 'x');
  bench.Run({{},
             [&] {
               bench.a.capacity = bench.a.output.size() + 200;  // one budget
               bench.a.type(std::string(70, 'x'));  // 6 bytes dropped
             },
             [&] { bench.a.type("tail\nprobe fill\n"); },
             {},
             [&] {
               CHECK(bench.a.output.find("input overrun") != std::string::npos);
               CHECK(bench.a.output.find("> probe fill") == std::string::npos);
               bench.a.capacity = 4096;
             },
             {},
             {},
             [&] {
               CHECK(Count(Messages(bench.a.output), row) == 3);
               CHECK(bench.a.output.find("dropped >>") == std::string::npos);
             }});
}

namespace {
  // Machine checks whose result a test sets.
  struct Checks {
    static inline core::Status result = core::Status::ok;

    core::Status registers() const { return result; }

    std::uintptr_t ram_address(std::size_t offset) const { return offset; }

    std::uintptr_t flash_address(std::size_t offset) const { return offset; }

    tasuki::machine_check::Slice ram(std::size_t offset) const {
      return {result, offset ? 0u : 64u};
    }

    tasuki::machine_check::Slice flash(std::size_t offset) const {
      return {result, offset ? 0u : 256u};
    }
  };
}  // namespace

// CORE-014-07: a listing retried after a stall skips rows by position, so a
// report keeps its layout and a failure that happens mid-listing shows.
TEST_CASE("machine status shows a failure that happens while it waits") {
  namespace mc = tasuki::machine_check;
  Checks::result = core::Status::ok;
  DeviceBench<mc::Module<Checks, test::Event>> bench;
  // Once the first row is out, A stops reading and the checks fail.
  std::function<void()> watch = [&] {
    if (bench.a.output.find("Phase ") != std::string::npos) {
      bench.a.capacity = bench.a.output.size();
      Checks::result = core::Status::health_failed;
    } else {
      bench.a.before_write = watch;
    }
  };
  bench.a.before_write = watch;
  bench.a.type("machine status\n");
  std::vector<std::function<void()>> steps(30);
  steps.push_back([&] {
    REQUIRE(bench.device.scan().state() == mc::Phase::failed);
    bench.a.capacity = 4096;
  });
  steps.resize(steps.size() + 5);
  steps.push_back([&] {
    const auto a = Messages(bench.a.output);
    auto rows = [&](std::string_view text) {
      return std::count_if(a.begin(), a.end(), [&](const std::string& line) {
        return line.find(text) != std::string::npos;
      });
    };
    CHECK(rows("Phase ") == 1);
    CHECK(rows("Machine check failed") == 1);
    CHECK(rows("Machine check passing") == 0);
  });
  bench.Run(std::move(steps));
  Checks::result = core::Status::ok;
}
#endif  // TASUKI_LOGGING

// CORE-023-02: logging compiled in but no logger attached is a null sink;
// a command still runs, and no log record reaches its port, its reply
// included. A terminal's echo of what is typed is not a log record.
TEST_CASE("with no logger attached a command runs and logs nothing") {
  test::Fake platform;
  QuietStream a{true}, b;
  tasuki::console::Console<test::Event, test::Fake, 2> console{
      platform, {a.stream(), b.stream()}};
  Probe probe;
  Script script;
  auto app = core::make_application<test::Event>(
      platform, core::ModuleList{&console, &probe, &script},
      core::CommandSourceList{console.command_source()});
  script.actions = {{},
                    [&] { a.type("probe s"); },
                    [&] { a.type("ay\nprobe nothing\n"); },
                    {},
                    {},
                    [&] {
                      CHECK(probe.said == 1);
                      CHECK(a.output.find("probe s") != std::string::npos);
                      CHECK(a.output.find("said") == std::string::npos);
                      CHECK(a.output.find("> probe") == std::string::npos);
                      CHECK(a.output.find("nothing") == std::string::npos);
                      CHECK(b.output.empty());
                    }};
  REQUIRE(app.run() == core::Status::ok);
}
