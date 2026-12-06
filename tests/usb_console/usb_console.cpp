// stm32::UsbStream with the USB middleware stubbed: callback routing to one
// live provider, sessions, input through the stream, and receive flow
// control (the provider pauses reception when a packet would not fit).
#include "catch_amalgamated.hpp"
#include "platform/stm32/console/usb/usb.hpp"
#include "platform/stm32/console/usb/usb_device.h"

namespace {
  bool init_ok = true, ready = false;
  std::size_t starts = 0, stops = 0, resumes = 0;

  // What the device layer does with UsbReceive's answer: false leaves the
  // endpoint un-armed (paused) until UsbDeviceResumeReceive().
  bool paused = false;

  bool Feed(std::string_view bytes) {
    const bool room = UsbReceive(
        reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
    paused = paused || !room;
    return room;
  }

  std::string Read(tasuki::io::stream::Stream port) {
    std::string text;
    for (auto bytes = port.peek(); !bytes.empty(); bytes = port.peek()) {
      text.append(bytes.data(), bytes.size());
      port.consume(bytes.size());
    }
    return text;
  }
}  // namespace

extern "C" bool UsbDeviceInit() {
  ++starts;
  ready = init_ok;
  return init_ok;
}

extern "C" void UsbDeviceStop() {
  ++stops;
  ready = false;
}

extern "C" bool UsbDeviceReady() { return ready; }

extern "C" void UsbDeviceResumeReceive() {
  if (paused) {
    paused = false;
    ++resumes;
  }
}

extern "C" bool UsbDeviceTransmit(const std::uint8_t*, std::uint32_t) {
  return ready;
}

TEST_CASE("USB callback routing borrows one live application-owned provider") {
  board::Platform platform;
  starts = stops = 0;
  init_ok = true;
  tasuki::platform::stm32::UsbStream first(platform), second(platform);
  const auto port = first.stream();
  CHECK(port.connection() == 0);  // not started
  REQUIRE(first.init() == tasuki::hal::Status::ok);
  REQUIRE(first.init() != tasuki::hal::Status::ok);
  REQUIRE(second.init() != tasuki::hal::Status::ok);
  CHECK(starts == 1);
  const auto session = port.connection();
  CHECK(session != 0);
  Feed("first\n");
  CHECK(Read(port) == "first\n");
  CHECK(Read(second.stream()).empty());
  CHECK(port.write("out"));
  // A host reset is a new session: input from the old one is gone.
  Feed("stale");
  UsbSessionReset();
  CHECK(port.connection() != session);
  Feed("fresh\n");
  CHECK(Read(port) == "fresh\n");
  // Unplugged: no session, nothing written.
  ready = false;
  CHECK(port.connection() == 0);
  CHECK_FALSE(port.write("lost"));
  ready = true;
  first.deinit();
  Feed("unrouted\n");
  REQUIRE(second.init() == tasuki::hal::Status::ok);
  Feed("second\n");
  CHECK(Read(second.stream()) == "second\n");
  first.deinit();  // Stopping a former owner cannot stop the current owner.
  CHECK(stops == 1);
  second.deinit();
  CHECK(stops == 2);
  CHECK(port.counters().rx_bytes == 17);  // including "stale", later discarded
}

TEST_CASE("USB initialization failure releases the callback route") {
  board::Platform platform;
  init_ok = false;
  tasuki::platform::stm32::UsbStream failed(platform), next(platform);
  REQUIRE(failed.init() != tasuki::hal::Status::ok);
  init_ok = true;
  REQUIRE(failed.init() != tasuki::hal::Status::ok);
  REQUIRE(next.init() == tasuki::hal::Status::ok);
  failed.deinit();
  Feed("next\n");
  CHECK(Read(next.stream()) == "next\n");
}

TEST_CASE(
    "USB reception pauses before the ring overflows and resumes on room") {
  board::Platform platform;
  tasuki::platform::stm32::UsbStream usb(platform);
  REQUIRE(usb.init() == tasuki::hal::Status::ok);
  const auto port = usb.stream();
  REQUIRE(port.connection() != 0);
  paused = false;
  resumes = 0;
  // 64-byte packets into the 512-byte ring: after the seventh there is still
  // room for one more; the eighth fills it, and reception pauses.
  const std::string packet(64, 'x');
  std::size_t accepted = 0;
  while (!paused) {
    Feed(packet);
    ++accepted;
    REQUIRE(accepted <= 8);
  }
  CHECK(accepted == 8);
  CHECK(port.counters().rx_dropped == 0);
  // Consuming less than a packet's worth keeps reception paused.
  port.consume(10);
  CHECK(paused);
  // Room for a whole packet resumes it, once.
  port.consume(60);
  CHECK_FALSE(paused);
  CHECK(resumes == 1);
  port.consume(1000);
  CHECK(resumes == 1);
  // A host reset clears the ring and resumes a paused endpoint.
  while (!paused) {
    Feed(packet);
  }
  UsbSessionReset();
  CHECK(port.connection() != 0);
  CHECK_FALSE(paused);
  CHECK(resumes == 2);
  CHECK(port.counters().rx_dropped == 0);
  usb.deinit();
}
