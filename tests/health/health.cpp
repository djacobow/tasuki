#include "watchdog/health.hpp"

#include <cstdlib>

#include "core/command/command.hpp"
#include "machine_check/module.hpp"
#include "support.hpp"

namespace core = tasuki::core;
namespace util = tasuki::util;
namespace test = testing;

namespace {
  // Board reliability services modelled in memory.
  struct Hardware {
    struct Watchdog {
      tasuki::watchdog::Driver driver() {
        return {nullptr,
                [](void*, core::Time timeout) {
                  started = timeout;
                  return core::Status::ok;
                },
                [](void*) {
                  ++feeds;
                  return core::Status::ok;
                }};
      }
    };

    static inline core::Time started = 0;
    static inline int feeds = 0;
    static inline bool previous_reset = false;
    static inline util::fault::Record record{};

    static bool prepare_health(const util::Version&) { return previous_reset; }

    [[noreturn]] static void initialization_failed() { std::abort(); }

    static util::fault::Record& retained_fault() { return record; }

    static void record_failure(util::fault::Data data) {
      util::fault::save(record, data);
    }

    static util::crc32::Backend crc32_backend() { return {}; }

    static void Reset() {
      started = 0;
      feeds = 0;
      previous_reset = false;
      util::fault::clear(record);
    }
  };

  using Health =
      tasuki::watchdog::HealthModule<test::Event, test::Fake, Hardware>;
  constexpr util::Version kVersion{1, 2, 3};

  bool Logged(const std::vector<test::Record>& records, std::string_view text) {
    return std::any_of(records.begin(), records.end(),
                       [&](const auto& r) { return r.message == text; });
  }
}  // namespace

TEST_CASE("health module starts the watchdog, feeds it and confirms an image") {
  Hardware::Reset();
  Hardware::previous_reset = true;
  test::Fake platform;
  Health health(platform, kVersion);
  test::TestModule control;
  test::Sink sink;
  auto modules = core::ModuleList{&health, &control};
  auto logger =
      core::make_logger(platform, core::SubscriberList{sink.subscriber()});
  auto scheduler = core::make_scheduler<test::Event>(platform, modules, logger);
  int confirmations = 0;
  health.confirmation(&confirmations, [](void* p) {
    ++*static_cast<int*>(p);
    return core::Status::ok;
  });
  health.early(scheduler);
  CHECK(Hardware::started == 5000000);
  control.first_action = [&] { scheduler.stop(); };
  REQUIRE(scheduler.schedule<&test::TestModule::first>(
              control, std::chrono::seconds{6}) == core::Status::ok);
  REQUIRE(scheduler.run() == core::Status::ok);
  CHECK(Hardware::feeds > 0);
  CHECK(confirmations == 1);
#if TASUKI_LOGGING
  CHECK(Logged(sink.records, "Previous reset: IWDG"));
  CHECK(Logged(sink.records, "No retained failure"));
  CHECK(Logged(sink.records, "Healthy for five seconds; image confirmed"));
  CHECK(
      std::all_of(sink.records.begin(), sink.records.end(), [](const auto& r) {
        return r.module == "health" || r.module == "core";
      }));
#endif
}

TEST_CASE(
    "machine status exposes running addresses and health supervises a failed "
    "block") {
  using namespace std::chrono_literals;
  namespace mc = tasuki::machine_check;

  struct Backend {
    unsigned reads = 0;

    core::Status registers() const { return core::Status::ok; }

    std::uintptr_t ram_address(std::size_t offset) const {
      return 0x20000800 + offset;
    }

    std::uintptr_t flash_address(std::size_t offset) const {
      return 0x08000000 + offset;
    }

    mc::Slice ram(std::size_t offset) const {
      return {core::Status::ok, offset ? 0u : 64u};
    }

    mc::Slice flash(std::size_t offset) {
      return {++reads == 5 ? core::Status::checksum_error : core::Status::ok,
              offset + 256};
    }
  };

  Hardware::Reset();
  test::Fake platform;
  mc::Module<Backend, test::Event> machine;
  Health health(platform, kVersion, machine.health_check());
  test::TestModule control;
  test::Sink sink;
  auto modules = core::ModuleList{&machine, &health, &control};
  auto logger =
      core::make_logger(platform, core::SubscriberList{sink.subscriber()});
  auto scheduler = core::make_scheduler<test::Event>(platform, modules, logger);
  core::CommandDispatcher<test::Event, decltype(modules)> dispatcher{modules,
                                                                     scheduler};
  int confirmations = 0;
  health.confirmation(&confirmations, [](void* p) {
    ++*static_cast<int*>(p);
    return core::Status::ok;
  });
  health.early(scheduler);
  const auto initial = machine.snapshot();
  SECTION(
      "continuous normal work can confirm while the machine check is starved") {
    control.first_action = [&] {
      platform.advance(5000);
      REQUIRE(scheduler.schedule<&test::TestModule::first>(control, 0ms) ==
              core::Status::ok);
    };
    control.second_action = [&] { scheduler.stop(); };
    REQUIRE(scheduler.schedule<&test::TestModule::first>(control, 0ms) ==
            core::Status::ok);
    REQUIRE(scheduler.schedule<&test::TestModule::second>(control, 6s) ==
            core::Status::ok);
    REQUIRE(scheduler.run() == core::Status::ok);
    CHECK(machine.snapshot().slices == 0);
    CHECK(machine.snapshot().activity_since(initial) == mc::Activity::starved);
    CHECK(confirmations == 1);
    CHECK(Hardware::feeds > 1);
  }
  SECTION("a failed background slice prevents confirmation") {
    control.first_action = [&] {
      const auto current = machine.snapshot();
      CHECK(current.activity_since(initial) == mc::Activity::advancing);
      CHECK(current.slices == 4);
      CHECK(current.ram_address == 0x20000840);
      CHECK(current.flash_address == 0x08000100);
      CHECK(dispatcher.dispatch("machine status") == core::Status::ok);
      CHECK(dispatcher.dispatch("health status") == core::Status::ok);
    };
    control.second_action = [&] {
      const auto current = machine.snapshot();
      CHECK(current.activity_since(initial) == mc::Activity::failed);
      CHECK(current.failed_check == mc::Phase::flash);
      CHECK(current.flash_address == 0x08000400);
      CHECK(dispatcher.dispatch("machine status") ==
            core::Status::checksum_error);
      CHECK(dispatcher.dispatch("health status") ==
            core::Status::checksum_error);
      scheduler.stop();
    };
    REQUIRE(scheduler.schedule<&test::TestModule::first>(control, 45ms) ==
            core::Status::ok);
    REQUIRE(scheduler.schedule<&test::TestModule::second>(control, 6s) ==
            core::Status::ok);
    REQUIRE(scheduler.run() == core::Status::ok);
    CHECK(confirmations == 0);
    CHECK(Hardware::feeds == 1);
    util::fault::Data failure;
    REQUIRE(util::fault::read(Hardware::record, failure));
    CHECK(std::string_view(failure.check) == "machine_check");
    CHECK(std::string_view(failure.module) == "machine");
    CHECK(std::string_view(failure.task) == "flash");
    CHECK(failure.status ==
          static_cast<std::uint32_t>(core::Status::checksum_error));
#if TASUKI_LOGGING
    CHECK(Logged(sink.records, "Register passes 2"));
    CHECK(Logged(sink.records, "RAM 0x20000840, chunks 1, sweeps 0"));
    CHECK(Logged(sink.records, "Flash 0x08000100, chunks 1, sweeps 0"));
    CHECK(Logged(sink.records, "Flash 0x08000400, chunks 4, sweeps 0"));
    CHECK(Logged(sink.records, "machine_check: ok"));
    CHECK(Logged(sink.records, "machine_check: checksum_error"));
#endif
  }
}

TEST_CASE("health commands report, verify CRC and clear retained failures") {
  Hardware::Reset();
  util::fault::Data data;
  data.kind = util::fault::Kind::watchdog;
  data.status = static_cast<std::uint32_t>(core::Status::health_failed);
  util::fault::copy_name(data.check, "task_progress");
  util::fault::copy_name(data.module, "sensor");
  util::fault::copy_name(data.task, "Poll");
  data.expected = 10;
  data.completed = 8;
  Hardware::record_failure(data);
  test::Fake platform;
  Health health(platform, kVersion);
  test::TestModule control;
  test::Sink sink;
  auto modules = core::ModuleList{&health, &control};
  auto logger =
      core::make_logger(platform, core::SubscriberList{sink.subscriber()});
  auto scheduler = core::make_scheduler<test::Event>(platform, modules, logger);
  core::CommandDispatcher<test::Event, decltype(modules)> dispatcher{modules,
                                                                     scheduler};
  health.early(scheduler);
  control.first_action = [&] {
    CHECK(dispatcher.dispatch("health status") == core::Status::ok);
    CHECK(dispatcher.dispatch("health crc hello") == core::Status::ok);
    CHECK(dispatcher.dispatch("health clear") == core::Status::ok);
    CHECK(dispatcher.dispatch("health fault") == core::Status::ok);
  };
  // The fault report is listed as a job: room for it before stopping.
  control.second_action = [&] { scheduler.stop(); };
  REQUIRE(scheduler.schedule<&test::TestModule::first>(
              control, std::chrono::milliseconds{1}) == core::Status::ok);
  REQUIRE(scheduler.schedule<&test::TestModule::second>(
              control, std::chrono::milliseconds{20}) == core::Status::ok);
  REQUIRE(scheduler.run() == core::Status::ok);
  util::fault::Data after;
  CHECK_FALSE(util::fault::read(Hardware::record, after));
#if TASUKI_LOGGING
  // Stage2 reports the failure retained from before this "boot".
  CHECK(Logged(sink.records,
               "Retained failure: task_progress sensor.Poll status "
               "health_failed"));
  CHECK(Logged(sink.records, "Task runs: expected 10 completed 8"));
  // The record carries no version, so it is not this image's.
  CHECK(Logged(sink.records,
               "Failed in 0.0.local; Git ; installation 0 (not this image)"));
  CHECK(Logged(sink.records, "Exception frame unavailable"));
  CHECK(Logged(sink.records, "Watchdog running; confirmation not configured"));
  CHECK(Logged(sink.records,
               "CRC32 3610a686 (hardware/software/incremental agree)"));
  CHECK(Logged(sink.records, "Retained failure cleared"));
  CHECK(Logged(sink.records, "No retained failure"));
#endif
}

TEST_CASE("health decodes a retained exception record") {
  Hardware::Reset();
  util::fault::Data data;
  data.kind = util::fault::Kind::bus_fault;
  data.version = kVersion;
  data.installation = 7;
  data.status = static_cast<std::uint32_t>(core::Status::health_failed);
  util::fault::copy_name(data.check, "bus_fault");
  util::fault::copy_name(data.module, "core");
  util::fault::copy_name(data.task, "exception");
  data.cfsr = (1u << 9) | (1u << 15);  // PRECISERR, BFARVALID
  data.hfsr = 1u << 30;                // FORCED
  data.bfar = 0xfffffffc;
  data.mmfar = 0x12345678;  // MMARVALID is clear, so this is not reported
  data.stack = 0x2009fa60;
  data.exc_return = 0xffffffbc;
  data.frame = {1, 2, 3, 4, 5, 0x08000881, 0x08000906, 0x69000000};
  data.frame_valid = true;
  Hardware::record_failure(data);
  test::Fake platform;
  Health health(platform, kVersion);
  test::TestModule control;
  test::Sink sink;
  auto modules = core::ModuleList{&health, &control};
  auto logger =
      core::make_logger(platform, core::SubscriberList{sink.subscriber()});
  auto scheduler = core::make_scheduler<test::Event>(platform, modules, logger);
  health.early(scheduler);
  control.first_action = [&] { scheduler.stop(); };
  REQUIRE(scheduler.schedule<&test::TestModule::first>(
              control, std::chrono::milliseconds{1}) == core::Status::ok);
  REQUIRE(scheduler.run() == core::Status::ok);
#if TASUKI_LOGGING
  CHECK(Logged(sink.records,
               "Retained failure: bus_fault core.exception status "
               "health_failed"));
  CHECK(Logged(sink.records, "CFSR=00008200 HFSR=40000000 SP=2009fa60"));
  CHECK(Logged(sink.records, "Fault bits: PRECISERR FORCED"));
  CHECK(Logged(sink.records, "Bus fault address fffffffc"));
  CHECK_FALSE(
      std::any_of(sink.records.begin(), sink.records.end(), [](const auto& r) {
        return r.message.find("MemManage address") != std::string::npos;
      }));
  CHECK(Logged(sink.records, "Frame PC=08000906 LR=08000881 xPSR=69000000"));
  CHECK(Logged(sink.records,
               "Frame R0=00000001 R1=00000002 R2=00000003 R3=00000004 "
               "R12=00000005 EXC_RETURN=ffffffbc"));
  CHECK(Logged(sink.records, "Failed in 1.2.3; Git ; installation 7"));
  CHECK_FALSE(
      std::any_of(sink.records.begin(), sink.records.end(), [](const auto& r) {
        return r.message.find("Task runs") != std::string::npos;
      }));
#endif
}

// CORE-023-03: the automatic failure report queues its error first, so a
// logger with little room keeps the record that names the failure.
TEST_CASE("a machine-check failure's error survives a nearly full log") {
  using namespace std::chrono_literals;
  namespace mc = tasuki::machine_check;

  struct Backend {
    core::Status registers() const { return core::Status::health_failed; }

    std::uintptr_t ram_address(std::size_t offset) const { return offset; }

    std::uintptr_t flash_address(std::size_t offset) const { return offset; }

    mc::Slice ram(std::size_t) const { return {core::Status::ok, 0u}; }

    mc::Slice flash(std::size_t) const { return {core::Status::ok, 0u}; }
  };

  test::Fake platform;
  mc::Module<Backend, test::Event> machine;
  test::TestModule control;
  test::Sink sink;
  auto logger =
      core::make_logger<2>(platform, core::SubscriberList{sink.subscriber()});
  auto scheduler = core::make_scheduler<test::Event>(
      platform, core::ModuleList{&machine, &control}, logger);
  control.first_action = [&] { scheduler.stop(); };
  REQUIRE(scheduler.schedule<&test::TestModule::first>(control, 1s) ==
          core::Status::ok);
  REQUIRE(scheduler.run() == core::Status::ok);
  REQUIRE(machine.scan().state() == mc::Phase::failed);
#if TASUKI_LOGGING
  CHECK(std::any_of(
      sink.records.begin(), sink.records.end(), [](const test::Record& r) {
        return r.severity == core::Level::error &&
               r.message == "Machine check failed: registers (health_failed)";
      }));
#endif
}
