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
#include "io_streams/fake_stream.hpp"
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
                         "Reply in two lines, with between in the middle")};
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

    core::Status Arm(std::chrono::microseconds delay) {
      const auto reply = this->scheduler().reply_to();
      if (request.reporting() || (request.armed() && !request.same(reply))) {
        return core::Status::busy;
      }
      request.arm(reply);
      return this->template timer<&Alarm::Fired>(delay);
    }

    void Fired() {  // interrupt context
      request.fired();
      (void)this->scheduler().template schedule<&Alarm::Report>(*this, 0us);
    }

    void Report() {
      if (!request.ready()) {
        (void)this->scheduler().template schedule<&Alarm::Report>(*this, 1ms);
        return;
      }
      {
        auto in = this->scheduler().enter(request.reply());
        I_("Timer fired");
      }
      request.done();
    }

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
                                          tasuki::console::Format::session)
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
      return {&console.session(index), stream.connection};
    }

    void Run(std::vector<std::function<void()>> actions) {
      script.actions = std::move(actions);
      REQUIRE(app.run() == core::Status::ok);
    }
  };

  // The messages of an output's log lines, in order, without the log prefix
  // (and location), the session format's "! " or line end; other text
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

  // Whether a line is a standard log line (it starts with the timestamp).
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
               CHECK(reply.session->connection() == bench.a.connection);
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
  // Standard lines (about 60 bytes), so the listing outgrows the room.
  Bench bench(false, tasuki::console::Format::standard);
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
    "the session format: the command marked, its reply bare, its errors "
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
  bench.a.type("log format standard\nprobe say\n");
  bench.b.type("probe say\n");
  bench.Run({{},
             {},
             {},
             [&] {
               CHECK(Prefixed(LineOf(bench.a.output, "Log format standard")));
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
               CHECK(bench.console.session(0).level() == core::Level::error);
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
               CHECK(bench.console.session(0).level() == core::Level::info);
               CHECK(Count(Messages(bench.a.output), "a diagnostic warning") ==
                     1);
             }});
}

TEST_CASE("log commands outside a session are refused") {
  Bench bench;
  bench.Run({{}, [&] {
               CHECK(bench.console.command_source().dispatch(
                         "log level debug") == core::Status::invalid_context);
               CHECK(bench.console.session(0).level() == core::Level::info);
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
        &core::kSessionFormat}) {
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
  // The standard format is the log line as it has always been.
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
  // The session format: a reply bare, its warnings marked; diagnostic
  // lines standard.
  auto session = [](const core::LogRecord& record, core::LineKind kind) {
    core::LogScratch scratch;
    std::string line;
    for (const auto piece :
         core::kSessionFormat.format(record, kind, scratch).view()) {
      line += piece;
    }
    return line;
  };
  CHECK(session(plain, core::LineKind::reply) == "Application 0.1\r\n");
  CHECK(session(located, core::LineKind::reply) == "! Application 0.1\r\n");
  CHECK(session(located, core::LineKind::diagnostic) == text);
}

namespace {
  // A stand-in for a generated gen::Io: the `console` node's ports and
  // format, as tools/tasuki_io/gen_cpp.py emits them.
  struct DescribedIo {
    std::array<tasuki::io::stream::Stream, 2> console_ports;
    static constexpr auto console_format = std::string_view{"standard"};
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
  CHECK(&console.session(0).formatter() == &core::kLogFormat);
  CHECK(&console.session(1).formatter() == &core::kLogFormat);
}
