// io::Runtime lifecycle and commands, and a generated gen::Io aggregate
// (tests/io/app.io.yaml -> io.hpp) compiled and run on the host.
#include "io/runtime.hpp"

#include <algorithm>
#include <string>
#include <vector>

#include "core/command/command.hpp"
#include "drivers/mcp3425.h"
#include "hal/controller.hpp"
#include "io.hpp"
#include "named_bus.hpp"
#include "platform/fake/bus.hpp"
#include "support.hpp"

namespace core = tasuki::core;
namespace hal = tasuki::hal;
namespace io = tasuki::io;
namespace test = testing;

namespace {
  std::vector<std::string> calls;  // lifecycle calls, in order

  struct Node {
    std::string label;
    hal::Status validate_status = hal::Status::ok;
    hal::Status init_status = hal::Status::ok;
    bool stuck = false;

    hal::Status validate() const {
      calls.push_back("validate " + label);
      return validate_status;
    }

    hal::Status init(core::SchedulerInterface<test::Event>&) {
      calls.push_back("init " + label);
      return init_status;
    }

    void deinit() { calls.push_back("deinit " + label); }

    bool faulted() const { return stuck; }
  };

  // A node with no lifecycle hooks at all.
  struct Bare {};

  constexpr std::array<io::NodeInfo, 4> kTable{{
      {"a", "test/a", 1, 0},
      {"mcu", "test/mcu", 2, io::NodeInfo::kNoMember},
      {"bare", "test/bare", 3, 1},
      {"b", "test/b", 4, 2},
  }};

  // Init only: the scheduler is destroyed on return, so callers must not run
  // tasks or commands that log afterwards.
  template <typename Runtime>
  core::Status Init(Runtime& runtime) {
    test::Fake platform;
    auto scheduler =
        core::make_scheduler<test::Event>(platform, core::ModuleList{&runtime});
    return scheduler.init();
  }
}  // namespace

TEST_CASE("io runtime validates every node before initializing in order") {
  test::Fake platform;
  calls.clear();
  Node a{"a"}, b{"b"};
  Bare bare;
  io::Runtime<test::Event, test::Fake, Node, Bare, Node> runtime{
      "io", kTable, {}, platform, a, bare, b};
  REQUIRE(Init(runtime) == core::Status::ok);
  CHECK(calls == std::vector<std::string>{"validate a", "validate b", "init a",
                                          "init b"});
  CHECK_FALSE(runtime.initialization_failure());
  CHECK(runtime.health(0) == io::Health::ready);
  CHECK(runtime.health(1) == io::Health::ready);  // no hooks: ready once placed
  b.stuck = true;
  CHECK(runtime.health(2) == io::Health::faulted);
}

TEST_CASE("io runtime leaves a node that fails validation down, alone") {
  test::Fake platform;
  calls.clear();
  Node a{"a"}, b{"b"};
  b.validate_status = hal::Status::invalid_argument;
  Bare bare;
  io::Runtime<test::Event, test::Fake, Node, Bare, Node> runtime{
      "io", kTable, {}, platform, a, bare, b};
  REQUIRE(Init(runtime) == core::Status::ok);
  CHECK(calls ==
        std::vector<std::string>{"validate a", "validate b", "init a"});
  REQUIRE(runtime.initialization_failure());
  CHECK(runtime.initialization_failure()->member == 2);
  CHECK(runtime.initialization_failure()->status ==
        hal::Status::invalid_argument);
  CHECK(runtime.health(0) == io::Health::ready);
  CHECK(runtime.health(2) == io::Health::faulted);
}

TEST_CASE("io runtime isolates a failed node and the nodes that need it") {
  test::Fake platform;
  calls.clear();
  // b fails; c needs b and d needs c (down too); a and e are independent.
  Node a{"a"}, b{"b"}, c{"c"}, d{"d"}, e{"e"};
  b.init_status = hal::Status::initialization_failed;
  constexpr std::array<io::NodeInfo, 5> table{{{"a", "test/a", 1, 0},
                                               {"b", "test/b", 2, 1},
                                               {"c", "test/c", 3, 2},
                                               {"d", "test/d", 4, 3},
                                               {"e", "test/e", 5, 4}}};
  constexpr std::array<io::Edge, 2> edges{{{2, 1}, {3, 2}}};
  io::Runtime<test::Event, test::Fake, Node, Node, Node, Node, Node> runtime{
      "io", table, edges, platform, a, b, c, d, e};
  REQUIRE(Init(runtime) == core::Status::ok);  // the rest of the IO works
  CHECK(calls == std::vector<std::string>{
                     "validate a", "validate b", "validate c", "validate d",
                     "validate e", "init a", "init b", "init e"});
  CHECK(runtime.initialization_failure()->member == 1);
  CHECK(runtime.health(0) == io::Health::ready);
  CHECK(runtime.health(1) == io::Health::faulted);
  CHECK(runtime.health(2) == io::Health::down);
  CHECK(runtime.health(3) == io::Health::down);
  CHECK(runtime.health(4) == io::Health::ready);
  runtime.shutdown();  // reverse order, initialized members only
  CHECK(std::vector<std::string>(calls.end() - 2, calls.end()) ==
        std::vector<std::string>{"deinit e", "deinit a"});
}

TEST_CASE("io runtime keeps a working HAL controller when another fails") {
  test::Fake platform;
  namespace fake = tasuki::platform::fake;
  namespace spi = hal::spi;
  fake::BusClock<> clock;
  fake::BusCritical ca, cb;
  fake::SpiBus a, b;
  using Bus =
      hal::Controller<fake::SpiBus, fake::BusClock<>, fake::BusCritical, 1>;
  Bus first{a, clock, ca, {{{1, 100000}}}},
      second{b, clock, cb, {{{2, 100000}}}};
  b.initialization_result = hal::Status::initialization_failed;
  constexpr std::array<io::NodeInfo, 2> table{
      {{"spi_a", "test/spi", 1, 0}, {"spi_b", "test/spi", 2, 1}}};
  io::Runtime<test::Event, test::Fake, Bus, Bus> runtime{
      "io", table, {}, platform, first, second};
  REQUIRE(Init(runtime) == core::Status::ok);
  CHECK(runtime.initialization_failure()->member == 1);
  CHECK(runtime.initialization_failure()->status ==
        hal::Status::initialization_failed);
  CHECK_FALSE(a.disabled);  // still working
  CHECK(b.disabled);        // the controller quiesces its own failed init
  CHECK(runtime.health(0) == io::Health::ready);
  CHECK(runtime.health(1) == io::Health::faulted);
  runtime.shutdown();
  CHECK(a.disabled);
  spi::Completion done;
  const std::array actions{spi::idle_clocks(80)};
  CHECK(done.start(first.device<0>(), actions) == hal::Status::not_initialized);
}

namespace {
  constexpr std::array<io::NodeInfo, 3> kBuses{{
      {"mcu", "test/mcu", 1, io::NodeInfo::kNoMember},
      {"i2c1", "test/i2c", 2, 0},
      {"i2c4", "test/i2c", 3, 1},
  }};

  template <typename Runtime>
  void Ticks(Runtime& runtime, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
      runtime.Tick();
    }
  }
}  // namespace

TEST_CASE("io scan maps every I2C bus, or one by path") {
  test::Fake platform;
  test::NamedBus first{"I2C1"}, second{"I2C4"};
  second.responding = 0x20;
  io::Runtime<test::Event, test::Fake, test::NamedBus, test::NamedBus> runtime{
      "io", kBuses, {}, platform, first, second};
  test::Sink sink;
  auto logger =
      core::make_logger(platform, core::SubscriberList{sink.subscriber()});
  auto scheduler = core::make_scheduler<test::Event>(
      platform, core::ModuleList{&runtime}, logger);
  REQUIRE(scheduler.init() == core::Status::ok);
  REQUIRE(runtime.Scan(std::nullopt) == core::Status::ok);
  REQUIRE(runtime.Scan(std::nullopt) == core::Status::busy);
  CHECK(first.leased);
  CHECK(second.leased);
  Ticks(runtime, 260);         // 112 probes and 10 map lines per bus
  while (logger.dispatch()) {  // drain the fixed record buffer
  }
  CHECK_FALSE(first.leased);
  CHECK_FALSE(second.leased);
  CHECK(first.addresses.size() == 112);
  CHECK(second.addresses.size() == 112);
  CHECK(second.addresses.back() == 0x77);
  // One bus by node path; the other is never leased or probed.
  REQUIRE(runtime.Scan(std::string_view{"i2c4"}) == core::Status::ok);
  CHECK_FALSE(first.leased);
  Ticks(runtime, 135);
  while (logger.dispatch()) {
  }
  CHECK(first.probes == 112);
  CHECK(second.probes == 224);
  CHECK(runtime.Scan(std::string_view{"spi1"}) ==
        core::Status::invalid_argument);
  CHECK(runtime.Scan(std::string_view{"mcu"}) ==
        core::Status::invalid_argument);
  while (logger.dispatch()) {
  }
#if TASUKI_LOGGING
  auto logged = [&](const std::string& text) {
    return std::any_of(sink.records.begin(), sink.records.end(),
                       [&](const auto& record) {
                         return record.message.find(text) != std::string::npos;
                       });
  };
  CHECK(logged("I2C1 ACK map (7-bit; reserved addresses not probed)"));
  CHECK(logged("I2C4 ACK map"));
  CHECK(logged("20 *"));
  CHECK(logged("60                 *"));
  CHECK(logged("I2C scan complete"));
  CHECK(logged("no I2C bus spi1"));
#endif
}

// IO-012-17: a bus is free again once its probes end, before its map is
// printed, so a requester slow to read the map holds no bus.
TEST_CASE("io scan releases each bus before printing its map") {
  test::Fake platform;
  test::NamedBus first{"I2C1"}, second{"I2C4"};
  io::Runtime<test::Event, test::Fake, test::NamedBus, test::NamedBus> runtime{
      "io", kBuses, {}, platform, first, second};
  auto scheduler =
      core::make_scheduler<test::Event>(platform, core::ModuleList{&runtime});
  REQUIRE(scheduler.init() == core::Status::ok);
  REQUIRE(runtime.Scan(std::nullopt) == core::Status::ok);
  for (int tick = 0; tick < 200 && first.probes < 112; ++tick) {
    runtime.Tick();
  }
  REQUIRE(first.probes == 112);
  runtime.Tick();  // the last probe's result: on to the map
  CHECK_FALSE(first.leased);
  CHECK(second.leased);
  CHECK(second.probes == 0);
  Ticks(runtime, 135);
  CHECK_FALSE(second.leased);
  CHECK(second.probes == 112);
}

namespace {
  // A console port whose room the test sets, counting the lines it takes.
  struct Requester {
    std::size_t room = 4096, lines = 0;
    core::ConsolePort port{this, &kOperations};

    static Requester& Self(void* owner) {
      return *static_cast<Requester*>(owner);
    }

    static const core::ConsolePort::Operations kOperations;
  };

  const core::ConsolePort::Operations Requester::kOperations{
      [](void*) -> std::uint32_t { return 1; },
      [](void* owner, const core::LogRecord&, std::uint32_t, core::Pace) {
        auto& self = Self(owner);
        if (self.room < 64) {
          return core::Status::full;
        }
        ++self.lines;
        return core::Status::ok;
      },
      [](void*, const core::LogRecord&) -> std::size_t { return 64; },
      [](void* owner, std::uint32_t) { return Self(owner).room; }};
}  // namespace

// IO-012-17: a requester that stops reading holds no bus once its probes
// end; its map waits for room.
TEST_CASE("io scan frees a bus whose requester has no room for its map") {
  test::Fake platform;
  test::NamedBus first{"I2C1"}, second{"I2C4"};
  io::Runtime<test::Event, test::Fake, test::NamedBus, test::NamedBus> runtime{
      "io", kBuses, {}, platform, first, second};
  test::Sink sink;
  auto logger =
      core::make_logger(platform, core::SubscriberList{sink.subscriber()});
  auto scheduler = core::make_scheduler<test::Event>(
      platform, core::ModuleList{&runtime}, logger);
  REQUIRE(scheduler.init() == core::Status::ok);
  Requester requester;
  {
    auto in = scheduler.enter({&requester.port, 1});
    REQUIRE(runtime.Scan(std::string_view{"i2c1"}) == core::Status::ok);
  }
  for (int tick = 0; tick < 200 && first.probes < 112; ++tick) {
    runtime.Tick();
  }
  REQUIRE(first.probes == 112);  // the last one's result not yet taken
  requester.room = 0;
  runtime.Tick();
  CHECK_FALSE(first.leased);
  REQUIRE(first.acquire());  // another client takes the idle bus
  first.release();
  CHECK(requester.lines == 0);
  requester.room = 4096;
  Ticks(runtime, 20);
#if TASUKI_LOGGING
  CHECK(requester.lines == 11);  // the map's ten lines and the end
#endif
  CHECK(first.probes == 112);
}

TEST_CASE("io stats marks counters beyond 32 bits") {
  test::Fake platform;
  test::NamedBus first{"I2C1"}, second{"I2C4"};
  first.counters.read_attempts = std::uint64_t{UINT32_MAX} + 1;
  io::Runtime<test::Event, test::Fake, test::NamedBus, test::NamedBus> runtime{
      "io", kBuses, {}, platform, first, second};
  test::Sink sink;
  auto logger =
      core::make_logger(platform, core::SubscriberList{sink.subscriber()});
  auto scheduler = core::make_scheduler<test::Event>(
      platform, core::ModuleList{&runtime}, logger);
  REQUIRE(scheduler.init() == core::Status::ok);
  // The report itself: the command lists it as a job (scheduler not
  // running here).
  runtime.StatsReport();
  while (logger.dispatch()) {
  }
#if TASUKI_LOGGING
  CHECK(
      std::any_of(sink.records.begin(), sink.records.end(), [](const auto& r) {
        return r.message.find("i2c1: reads=4294967295+") != std::string::npos;
      }));
#endif
}

TEST_CASE("io scan rolls back leases when a later bus is busy") {
  test::Fake platform;
  test::NamedBus first{"I2C1"}, second{"I2C4"};
  io::Runtime<test::Event, test::Fake, test::NamedBus, test::NamedBus> runtime{
      "io", kBuses, {}, platform, first, second};
  // The scheduler outlives every Tick: the runtime logs through it.
  auto scheduler =
      core::make_scheduler<test::Event>(platform, core::ModuleList{&runtime});
  REQUIRE(scheduler.init() == core::Status::ok);
  second.leased = true;  // a client sequence holds I2C4
  REQUIRE(runtime.Scan(std::nullopt) == core::Status::busy);
  CHECK_FALSE(first.leased);
  CHECK(first.probes == 0);
  second.leased = false;
  first.fail_at = 9;  // an error aborts that bus and moves on
  REQUIRE(runtime.Scan(std::nullopt) == core::Status::ok);
  Ticks(runtime, 135);  // 112 probes and the map on I2C4
  CHECK(first.probes == 2);
  CHECK(second.probes == 112);
  CHECK_FALSE(first.leased);
}

TEST_CASE("io scan retries a probe while another client's transfer is busy") {
  test::Fake platform;
  test::NamedBus first{"I2C1"}, second{"I2C4"};
  second.busy = 3;  // an expander transfer occupies the controller briefly
  io::Runtime<test::Event, test::Fake, test::NamedBus, test::NamedBus> runtime{
      "io", kBuses, {}, platform, first, second};
  auto scheduler =
      core::make_scheduler<test::Event>(platform, core::ModuleList{&runtime});
  REQUIRE(scheduler.init() == core::Status::ok);
  REQUIRE(runtime.Scan(std::string_view{"i2c4"}) == core::Status::ok);
  Ticks(runtime, 145);
  CHECK(second.probes == 112);  // no address skipped, scan not aborted
  CHECK(second.addresses.front() == 8);
  CHECK_FALSE(second.leased);
}

TEST_CASE("io runtime defers startup recovery of a faulted bus to its task") {
  test::Fake platform;
  test::NamedBus first{"I2C1"}, second{"I2C4"};
  second.stuck = true;
  io::Runtime<test::Event, test::Fake, test::NamedBus, test::NamedBus> runtime{
      "io", kBuses, {}, platform, first, second};
  // The scheduler outlives every Tick: the runtime logs through it.
  auto scheduler =
      core::make_scheduler<test::Event>(platform, core::ModuleList{&runtime});
  REQUIRE(scheduler.init() == core::Status::ok);
  CHECK(second.resets == 0);  // nothing runs during module init
  CHECK_FALSE(second.leased);
  Ticks(runtime, 1);  // the policy reserves only the faulted bus
  CHECK(second.leased);
  CHECK_FALSE(first.leased);
  CHECK(runtime.Scan(std::nullopt) == core::Status::busy);
  Ticks(runtime, 3);
  CHECK(second.resets == 1);
  CHECK(first.resets == 0);
  CHECK_FALSE(second.leased);
  CHECK(runtime.generation(1) == 1);  // ready for the first time
  REQUIRE(runtime.Reset(std::string_view{"i2c1"}) == core::Status::ok);
  Ticks(runtime, 2);
  CHECK(first.resets == 1);
}

namespace {
  // A consumer that counts invalidations from its provider's recovery.
  struct Consumer {
    std::size_t invalidations = 0;

    void invalidate() { ++invalidations; }
  };

  constexpr std::array<io::NodeInfo, 3> kRecovering{{
      {"i2c1", "test/i2c", 1, 0},
      {"exp0", "test/expander", 2, 1},
      {"i2c4", "test/i2c", 3, 2, 0, 0},  // auto_reset: off
  }};
  constexpr std::array<io::Edge, 1> kConsumes{{{1, 0}}};
}  // namespace

TEST_CASE(
    "io runtime recovers a faulted bus with backoff and invalidates "
    "consumers") {
  test::Fake platform;
  test::NamedBus bus{"I2C1"}, manual{"I2C4"};
  Consumer consumer;
  io::Runtime<test::Event, test::Fake, test::NamedBus, Consumer, test::NamedBus>
      runtime{"io", kRecovering, kConsumes, platform, bus, consumer, manual};
  auto scheduler =
      core::make_scheduler<test::Event>(platform, core::ModuleList{&runtime});
  REQUIRE(scheduler.init() == core::Status::ok);
  auto run = [&](std::size_t ms) {
    for (std::size_t i = 0; i < ms; ++i) {
      platform.advance(1000);
      runtime.Tick();
    }
  };
  run(2);
  CHECK(runtime.generation(0) == 1);
  CHECK(runtime.generation(1) == 1);
  CHECK(consumer.invalidations == 0);  // first readiness is not a recovery

  // The bus faults; resets fail twice before one succeeds. Attempts are 100
  // and then 200 ms apart.
  bus.stuck = true;
  bus.failing_resets = 2;
  run(5);
  CHECK(bus.resets == 1);
  run(90);
  CHECK(bus.resets == 1);  // backing off
  run(20);
  CHECK(bus.resets == 2);
  run(180);
  CHECK(bus.resets == 2);
  run(40);
  CHECK(bus.resets == 3);
  CHECK_FALSE(bus.stuck);
  run(2);
  CHECK(runtime.generation(0) == 2);
  CHECK(consumer.invalidations == 1);

  // A recovered bus starts its backoff again from 100 ms.
  bus.stuck = true;
  run(5);
  CHECK(bus.resets == 4);
  run(2);
  CHECK(runtime.generation(0) == 3);
  CHECK(consumer.invalidations == 2);

  // auto_reset: off leaves a faulted bus to the operator.
  manual.stuck = true;
  run(500);
  CHECK(manual.resets == 0);
  CHECK(runtime.health(2) == io::Health::faulted);
}

TEST_CASE("generated gen::Io wires providers and device indexes") {
  using Io = testing_io::gen::Io;
  STATIC_REQUIRE(testing_io::gen::kAdc0Bus == 0);
  STATIC_REQUIRE(testing_io::gen::kOledBus == 1);
  STATIC_REQUIRE(Io::Bus::kRateHz == 400000);  // 400 kHz from the description
  STATIC_REQUIRE(testing_io::gen::kNodes.size() == 6);
  STATIC_REQUIRE(testing_io::gen::kNodes[0].member == 0);  // fake MCU lines
  STATIC_REQUIRE(testing_io::gen::kNodes[1].member == 1);

  test::Fake platform;
  Io generated{platform};
  CHECK(generated.bus.devices()[0].value == 0x68);
  CHECK(generated.bus.devices()[1].value == 0x3c);
  // Consumers take handles by generated index; the driver API is unchanged.
  tasuki::drivers::Mcp3425 adc{
      Io::Bus::device<testing_io::gen::kAdc0Bus>(generated.bus)};
  CHECK_FALSE(adc.busy());

  testing_io::calls.clear();
  test::Sink sink;
  auto logger =
      core::make_logger(platform, core::SubscriberList{sink.subscriber()});
  auto modules = core::ModuleList{&generated.runtime};
  auto scheduler = core::make_scheduler<test::Event>(platform, modules, logger);
  // Binding checks the module's command table ("io tree", "io stats").
  core::CommandDispatcher<test::Event, decltype(modules)> dispatcher{modules,
                                                                     scheduler};
  REQUIRE(scheduler.init() == core::Status::ok);
  REQUIRE(dispatcher.bind_sources(core::CommandSourceList{}) ==
          core::Status::ok);
  CHECK(testing_io::calls == std::vector<std::string>{"validate", "init"});
  CHECK(generated.bus.initialized);
  generated.bus.counters.completed = 7;
  // Reports run directly: their commands list them as jobs, and dispatch
  // needs a running scheduler.
  generated.runtime.TreeReport();
  generated.runtime.StatsReport();
  while (logger.dispatch()) {
  }
#if TASUKI_LOGGING
  auto logged = [&](const std::string& text) {
    return std::any_of(sink.records.begin(), sink.records.end(),
                       [&](const auto& record) {
                         return record.message.find(text) != std::string::npos;
                       });
  };
  CHECK(logged("6 IO nodes in init order"));
  CHECK(logged("#0 id 0 mcu test/fake-mcu ready"));
  CHECK(logged("#1 id 0 bus test/fake-i2c ready"));
  CHECK(logged("bus: reads=0 writes=0 completed=7"));
#endif
}

TEST_CASE("generated signals sample, write and answer the console") {
  using Io = testing_io::gen::Io;
  namespace signals = testing_io::gen::signals;
  namespace gpio = io::gpio;
  STATIC_REQUIRE(testing_io::gen::kSignals.size() == 7);
  STATIC_REQUIRE(testing_io::gen::kSignals[6].max_code == 4095);
  STATIC_REQUIRE(std::is_same_v<decltype(signals::supply_V)::value_type,
                                io::units::Volts>);
  STATIC_REQUIRE(std::is_same_v<decltype(signals::board_temp)::value_type,
                                io::units::Kelvin>);
  STATIC_REQUIRE(
      std::is_same_v<decltype(signals::adc_code)::value_type, std::int32_t>);

  test::Fake platform;
  Io generated{platform};
  testing_io::fake_lines = {};
  testing_io::fake_lines[0].input = gpio::Level::high;
  test::Sink sink;
  auto logger =
      core::make_logger(platform, core::SubscriberList{sink.subscriber()});
  auto modules = core::ModuleList{&generated.runtime};
  auto scheduler = core::make_scheduler<test::Event>(platform, modules, logger);
  core::CommandDispatcher<test::Event, decltype(modules)> dispatcher{modules,
                                                                     scheduler};
  REQUIRE(scheduler.init() == core::Status::ok);
  REQUIRE(dispatcher.bind_sources(core::CommandSourceList{}) ==
          core::Status::ok);
  // init() applied the button's pull-up and put the inout line in input.
  CHECK(testing_io::fake_lines[0].mode == gpio::Mode::pull_up);
  CHECK(generated.signals.mode(signals::probe).confirmed == io::Mode::in);
  CHECK_FALSE(generated.signals.read(signals::button).last);
  CHECK(generated.runtime.Read("button") == core::Status::ok);  // never read

  platform.advance(1000);
  generated.runtime.Tick();
  REQUIRE(generated.signals.read(signals::button).last);
  CHECK(generated.signals.read(signals::button).last->value ==
        gpio::Level::high);
  // Conversions requested on the first tick finish on the provider's time.
  REQUIRE(generated.sensor.requested[0]);
  generated.sensor.finish(0, 1500, platform.now());  // 1.5 V, x2
  generated.sensor.finish(1, 1650, platform.now());  // divider midpoint
  generated.runtime.Tick();
  CHECK(std::abs(generated.signals.read(signals::supply_V).last->value.si() -
                 3.0f) < 1e-4f);
  CHECK(std::abs(io::units::to_celsius(
                     generated.signals.read(signals::board_temp).last->value) -
                 25.0f) < 0.01f);
  CHECK(generated.signals.read_raw(signals::supply_V).last->value == 1500);

  REQUIRE(generated.signals.write(signals::lamp, true) == io::Status::ok);
  CHECK(testing_io::fake_lines[1].latch == gpio::Level::low);  // active low
  CHECK(generated.runtime.Write("lamp", "off") == core::Status::ok);
  CHECK(testing_io::fake_lines[1].latch == gpio::Level::high);
  CHECK(generated.runtime.Write("lamp", "maybe") ==
        core::Status::invalid_argument);
  CHECK(generated.runtime.Write("button", "high") ==
        core::Status::invalid_argument);
  CHECK(generated.runtime.ModeCommand("probe", "out", std::nullopt) ==
        core::Status::invalid_argument);  // out needs its level
  CHECK(generated.runtime.ModeCommand("probe", "out", "high") ==
        core::Status::ok);
  CHECK(testing_io::fake_lines[2].mode == gpio::Mode::output);
  CHECK(generated.runtime.Read("supply_V") == core::Status::ok);
  CHECK(generated.runtime.Read("board_temp") == core::Status::ok);
  CHECK(generated.runtime.Read("lamp") == core::Status::ok);
  CHECK(generated.runtime.Read("probe") == core::Status::ok);
  CHECK(generated.runtime.Read("nope") == core::Status::invalid_argument);
  // A DAC output from the console, in its display unit (mV): 1.5 V is code
  // 1500 at 1 mV per code; outside its range it is rejected.
  CHECK(generated.runtime.Write("bias_mV", "1500") == core::Status::ok);
  CHECK(generated.signals.pending(signals::bias_mV));
  CHECK(generated.runtime.Write("bias_mV", "3500.5") ==
        core::Status::invalid_argument);
  CHECK(generated.runtime.Write("bias_mV", "1.5e3") ==
        core::Status::invalid_argument);
  generated.runtime.SignalsReport();
  // Eleven button samples 10 ms apart: 100 Hz achieved and declared.
  for (int i = 0; i < 10; ++i) {
    platform.advance(10000);
    generated.runtime.Tick();
  }
  generated.runtime.StatsReport();
  while (logger.dispatch()) {
  }
#if TASUKI_LOGGING
  auto logged = [&](const std::string& text) {
    return std::any_of(sink.records.begin(), sink.records.end(),
                       [&](const auto& record) {
                         return record.message.find(text) != std::string::npos;
                       });
  };
  CHECK(logged("button: never read (not_attempted)"));
  CHECK(logged("supply_V: 3.00000 V, "));
  CHECK(logged("board_temp: 25.0000 degC, "));
  CHECK(logged("lamp: false, "));
  CHECK(logged("lamp readback: "));
  CHECK(logged("probe mode: commanded out, confirmed out"));
  CHECK(logged("no signal nope"));
  CHECK(logged("adc_code id 0 in sint - (not_attempted)"));
  CHECK(logged("lamp: cannot parse 'maybe' as boolean"));
  CHECK(logged("button: 100.0/s of 100.0/s declared, samples=11 failures=0"));
#endif
}
