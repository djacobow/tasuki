#include "console/module.hpp"
#include "core/schedule/application.hpp"
#include "platform/stm32/console/console.hpp"
#include "support.hpp"

namespace core = tasuki::core;
namespace console = tasuki::console;
namespace stm32 = tasuki::platform::stm32;
namespace test = testing;

namespace {
  struct State {
    bool initialized = false;
    std::uint32_t output = 0;
    std::vector<int>& stops;
    int id;
  };

  // One console module type; the two instances are told apart by name.
  class Recording : public console::Module<Recording, test::Event> {
   public:
    Recording(State& state, const char* name)
        : console::Module<Recording, test::Event>(name), state_(state) {}

    static constexpr const char* name() { return "serial"; }

    core::Status init(core::InitStage stage) {
      if (stage == core::InitStage::stage1) {
        state_.initialized = true;
      }
      return core::Status::ok;
    }

    void stop() { state_.stops.push_back(state_.id); }

    std::optional<console::InputLine> get_line() { return std::nullopt; }

    std::uint32_t take_dropped() { return 0; }

    void output(const core::LogRecord&) { ++state_.output; }

   private:
    State& state_;
  };
}  // namespace

TEST_CASE(
    "console group registers transports independently and stops in reverse "
    "order") {
  test::Fake platform;
  std::vector<int> stops;
  State first{false, 0, stops, 1}, second{false, 0, stops, 2};
  Recording one(first, "first");
  Recording two(second, "second");
  stm32::Console group{one, two};
  CHECK_FALSE(first.initialized);
  CHECK_FALSE(second.initialized);
  test::TestModule controller;
  auto logger = core::make_logger(platform, group.subscribers());
  auto app = core::make_application<test::Event>(
      platform, group.modules(controller), logger, group.sources());
  controller.first_action = [&] {
    CHECK(first.initialized);
    CHECK(second.initialized);
    CHECK(one.command_source().dispatch("help") == core::Status::ok);
    // Both sources reach the one dispatcher, whose help listing (a job)
    // is still printing.
    CHECK(two.command_source().dispatch("help") == core::Status::busy);
    group.log_statistics(app.scheduler());
    CHECK(app.scheduler().stop() == core::Status::ok);
  };
  CHECK(app.scheduler().schedule<&test::TestModule::first>(
            controller, std::chrono::microseconds{1}) == core::Status::ok);
  CHECK(app.run() == core::Status::ok);
  CHECK(first.output == second.output);
  CHECK((first.output > 0) == bool(TASUKI_LOGGING));
  group.stop();
  CHECK(stops == std::vector<int>{2, 1});
}

TEST_CASE(
    "empty console group leaves ordinary modules usable without logging or "
    "inputs") {
  test::Fake platform;
  test::TestModule module;
  stm32::Console group{};
  auto app =
      core::make_application<test::Event>(platform, group.modules(module));
  STATIC_REQUIRE(std::tuple_size_v<decltype(group.sources().items)> == 0);
  module.first_action = [&] {
    CHECK(app.scheduler().stop() == core::Status::ok);
  };
  CHECK(app.scheduler().schedule<&test::TestModule::first>(
            module, std::chrono::microseconds{0}) == core::Status::ok);
  CHECK(app.run() == core::Status::ok);
  group.stop();
}
