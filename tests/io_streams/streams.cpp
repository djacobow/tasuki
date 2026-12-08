// io::stream::Ring and console::Console over several ports.
#include <algorithm>

#include "console/console.hpp"
#include "core/command/command.hpp"
#include "fake_stream.hpp"
#include "support.hpp"

namespace core = tasuki::core;
namespace io = tasuki::io;
namespace test = testing;
using testing_streams::FakeStream;

TEST_CASE("the ring passes bytes in order, wraps and counts overflow") {
  io::stream::Ring<8> ring;
  CHECK(ring.peek().empty());
  for (char c : std::string_view{"abcdef"}) {
    REQUIRE(ring.push(c));
  }
  CHECK(std::string_view(ring.peek().data(), ring.peek().size()) == "abcdef");
  ring.consume(4);
  for (char c : std::string_view{"ghij"}) {
    REQUIRE(ring.push(c));
  }
  // Contiguous runs: "efgh" to the end of storage, then "ij".
  CHECK(std::string_view(ring.peek().data(), ring.peek().size()) == "efgh");
  ring.consume(4);
  CHECK(std::string_view(ring.peek().data(), ring.peek().size()) == "ij");
  for (int i = 0; i < 6; ++i) {
    REQUIRE(ring.push('x'));
  }
  CHECK_FALSE(ring.push('y'));  // full: dropped, never blocking
  CHECK(ring.dropped() == 1);
  ring.consume(1);  // "i" gone: "j" and six x, contiguous from slot 1
  CHECK(ring.peek().size() == 7);
  ring.consume(100);  // more than buffered: clamps to what is there
  CHECK(ring.peek().empty());
  REQUIRE(ring.push('z'));
  ring.clear();
  CHECK(ring.peek().empty());
}

namespace {

  // The next complete line's text, or "<none>".
  template <typename Console>
  std::string NextLine(Console& console) {
    auto input = console.get_line();
    return input ? std::string(input->line.view()) : std::string("<none>");
  }

  core::LogRecord Record(std::string_view message) {
    return {0, core::Level::info, "test", "task", message};
  }
}  // namespace

TEST_CASE("one console takes lines from every port and logs to all of them") {
  test::Fake platform;
  FakeStream uart, tcp;
  tcp.echo = false;
  tasuki::console::Console<test::Event, test::Fake, 2> console{
      platform, {uart.stream(), tcp.stream()}};
  CHECK_FALSE(console.get_line());
  uart.type("he");
  CHECK_FALSE(console.get_line());
  CHECK(uart.output == "he");  // a terminal: echoed as typed
  tcp.type("stats\r\n");
  CHECK(NextLine(console) == "stats");
  CHECK(tcp.output.empty());  // the TCP client echoes locally
  uart.type("lp\r");
  CHECK(NextLine(console) == "help");
  // A log line goes to every connected port, around the typed line.
  uart.output.clear();
  uart.type("ve");
  CHECK_FALSE(console.get_line());
  console.output(Record("hello"));
  CHECK(tcp.output.find("hello\r\n") != std::string::npos);
  // UART: the partial "ve" is erased, the log written, then "ve" redrawn.
  const auto erased = uart.output.find("\r\x1b[2K");
  const auto logged = uart.output.find("hello\r\n");
  REQUIRE(erased != std::string::npos);
  REQUIRE(logged != std::string::npos);
  CHECK(erased < logged);
  CHECK(uart.output.ends_with("ve"));
}

TEST_CASE(
    "a new connection drops the partial line; a disconnected stream is "
    "skipped") {
  test::Fake platform;
  FakeStream usb, tcp;
  tasuki::console::Console<test::Event, test::Fake, 2> console{
      platform, {usb.stream(), tcp.stream()}};
  tcp.type("rese");
  CHECK_FALSE(console.get_line());
  tcp.reconnect();
  tcp.type("t\n");
  CHECK(NextLine(console) == "t");  // not "reset"
  usb.connection = 0;               // unplugged
  usb.output.clear();
  console.output(Record("x"));
  CHECK(usb.output.empty());
  CHECK(usb.counters.tx_dropped == 0);  // not even attempted
}

TEST_CASE("warnings show where they were logged, unless turned off") {
  test::Fake platform;
  FakeStream tcp;
  tcp.echo = false;
  tasuki::console::Console<test::Event, test::Fake, 1> console{
      platform, {tcp.stream()}, tasuki::console::Format::timestamped};
  core::LogRecord record{0, core::Level::warning, "test", "task", "careful"};
  record.location = {"careful.cpp", 12};
  console.output(record);
  CHECK(tcp.output.ends_with("careful (careful.cpp:12)\r\n"));
  tcp.output.clear();
  console.locations(false);
  console.output(record);
  CHECK(tcp.output.ends_with(": careful\r\n"));
  tcp.output.clear();
  console.output(Record("plain"));  // no location: nothing added
  CHECK(tcp.output.ends_with(": plain\r\n"));
}

TEST_CASE("a log line that does not fit is dropped whole") {
  test::Fake platform;
  FakeStream uart;
  uart.capacity = 10;
  tasuki::console::Console<test::Event, test::Fake, 1> console{platform,
                                                               {uart.stream()}};
  console.output(Record("a message longer than ten bytes"));
  CHECK(uart.output.empty());  // never a fragment
  CHECK(console.dropped_lines(0) == 1);
}

TEST_CASE("ports are polled round robin, one line per tick") {
  test::Fake platform;
  FakeStream a, b;
  tasuki::console::Console<test::Event, test::Fake, 2> console{
      platform, {a.stream(), b.stream()}};
  a.type("a1\na2\n");
  b.type("b1\n");
  std::vector<std::string> lines;
  while (auto input = console.get_line()) {
    lines.emplace_back(input->line.view());
  }
  CHECK(lines == std::vector<std::string>{"a1", "b1", "a2"});
}

TEST_CASE("a console with no ports is valid") {
  test::Fake platform;
  tasuki::console::Console<test::Event, test::Fake, 0> console{platform, {}};
  CHECK_FALSE(console.get_line());
  console.output(Record("nobody listens"));
}

#include "io/stream_bridge.hpp"

TEST_CASE("a bridge copies both ways and waits while a side is full or gone") {
  FakeStream tcp, usb;
  tcp.echo = false;
  tasuki::io::StreamBridge bridge{tcp.stream(), usb.stream()};
  tcp.type("hello");
  usb.type("world");
  bridge.tick(0);
  CHECK(usb.output == "hello");
  CHECK(tcp.output == "world");
  CHECK(bridge.a_to_b() == 5);
  CHECK(bridge.b_to_a() == 5);
  // The destination is full: the bytes wait in the source, not lost.
  usb.capacity = usb.output.size() + 3;
  tcp.type("abcdef");
  bridge.tick(0);
  CHECK(usb.output == "helloabc");
  usb.capacity = 4096;
  bridge.tick(0);
  CHECK(usb.output == "helloabcdef");
  // Disconnected: nothing is written until it is back.
  tcp.connection = 0;
  usb.type("later");
  bridge.tick(0);
  CHECK(tcp.output == "world");
  tcp.connection = 7;
  bridge.tick(0);
  CHECK(tcp.output == "worldlater");
}

TEST_CASE("a receive error on a port discards the line being typed") {
  test::Fake platform;
  FakeStream uart;
  tasuki::console::Console<test::Event, test::Fake, 1> console{platform,
                                                               {uart.stream()}};
  uart.type("board led ");
  CHECK_FALSE(console.get_line());
  ++uart.counters.line_errors;  // a framing error in the next bytes
  uart.type("1 on\nhelp\n");
  CHECK(NextLine(console) == "help");  // "board led 1 on" never ran
  CHECK(console.take_dropped() == 1);
}

// IO-015-03, IO-015-12: a diagnostic line is never waited for.
TEST_CASE("a port without room loses a log line; the others still get it") {
  test::Fake platform;
  FakeStream usb, uart;
  uart.delivery.overflow = tasuki::io::stream::Overflow::drop;
  tasuki::console::Console<test::Event, test::Fake, 2> console{
      platform, {usb.stream(), uart.stream()}};
  const auto record = Record("hello");
  console.output(record);
  const auto line = usb.output.size();  // what one record takes
  usb.output.clear();
  uart.output.clear();
  uart.capacity = line - 1;  // the slow port is busy
  console.output(record);
  CHECK(usb.output.ends_with("hello\r\n"));
  CHECK(uart.output.empty());
  CHECK(console.dropped_lines(1) == 1);
  uart.capacity = 4096;
  console.output(Record("next"));
  CHECK(uart.output.ends_with(": next\r\n"));
  CHECK(uart.output.find("dropped") == std::string::npos);  // quietly
  // A shown input line is erased first, so the erase must fit too.
  usb.type("ab");
  CHECK_FALSE(console.get_line());  // echoes "ab", no complete line
  usb.capacity = usb.output.size() + line;
  console.output(record);
  CHECK(console.dropped_lines(0) == 1);
  usb.capacity += 5;
  console.output(record);
  CHECK(usb.output.find("hello") != std::string::npos);
}

TEST_CASE("a marking port says how many bytes it dropped once it has room") {
  test::Fake platform;
  FakeStream usb, uart;
  uart.echo = false;
  REQUIRE(uart.delivery.overflow == tasuki::io::stream::Overflow::mark);
  tasuki::console::Console<test::Event, test::Fake, 2> console{
      platform, {usb.stream(), uart.stream()}};
  const auto first = Record("first");
  console.output(first);
  const auto line = uart.output.size();
  uart.output.clear();
  uart.capacity = 0;
  console.output(first);
  console.output(Record("other"));
  CHECK(uart.output.empty());
  CHECK(console.dropped_lines(1) == 2);
  const std::string marker =
      "<< " + std::to_string(2 * line) + " bytes dropped >>\r\n";
  // The marker goes before the next line, and both need room.
  uart.capacity = marker.size() + line;
  console.output(Record("third"));
  CHECK(uart.output.starts_with(marker));
  CHECK(uart.output.ends_with(": third\r\n"));
  // With no further log line, polling writes the marker once there is room.
  uart.output.clear();
  uart.capacity = 0;
  console.output(Record("fifth"));  // as long as "first"
  CHECK_FALSE(console.get_line());
  CHECK(uart.output.empty());
  uart.capacity = 4096;
  CHECK_FALSE(console.get_line());
  const std::string single =
      "<< " + std::to_string(line) + " bytes dropped >>\r\n";
  CHECK(uart.output == single);
  CHECK_FALSE(console.get_line());
  CHECK(uart.output == single);  // once
}

// IO-015-08, IO-015-18: recovering from an input overrun reads within the
// same per-poll bound as a line, so a flooded port never holds up another.
TEST_CASE("overrun recovery reads at most 512 bytes of a port per poll") {
  test::Fake platform;
  testing_streams::BasicFakeStream<1024> uart;
  FakeStream tcp;
  uart.echo = tcp.echo = false;
  tasuki::console::Console<test::Event, test::Fake, 2> console{
      platform, {uart.stream(), tcp.stream()}};
  std::size_t most = 0;
  auto poll = [&] {
    const auto before = uart.consumed;
    auto line = NextLine(console);
    most = std::max(most, uart.consumed - before);
    return line;
  };
  CHECK(poll() == "<none>");          // both connections start
  uart.type(std::string(1100, 'x'));  // 1024 held, 76 dropped, no line end
  tcp.type("help\n");
  CHECK(poll() == "help");
  CHECK(poll() == "<none>");  // the rest of what was held
  uart.type(std::string(600, 'y') + "\nnext\n");
  std::string line = "<none>";
  for (int n = 0; n < 4 && line == "<none>"; ++n) {
    line = poll();
  }
  CHECK(line == "next");
  CHECK(most == 512);
  CHECK(uart.output == "<< input overrun: 1701 bytes discarded >>\r\n");
}

namespace {
  // A 1 KiB port (the STM32 console UART's input) that has just lost one
  // byte past 1024 held, and a poll that records the most bytes it read.
  struct Flooded {
    test::Fake platform;
    testing_streams::BasicFakeStream<1024> uart;
    tasuki::console::Console<test::Event, test::Fake, 1> console{
        platform, {(uart.echo = false, uart.stream())}};
    std::size_t most = 0;

    Flooded() {
      CHECK(Poll() == "<none>");  // the connection starts
      uart.type(std::string(1025, 'x'));
    }

    std::string Poll() {
      const auto before = uart.consumed;
      auto line = NextLine(console);
      most = std::max(most, uart.consumed - before);
      return line;
    }
  };
}  // namespace

// IO-015-18: input that arrives while the held bytes are being discarded
// is not mistaken for them; the damaged line ends at its own line end.
TEST_CASE("a command sent during overrun recovery survives") {
  Flooded port;
  CHECK(port.Poll() == "<none>");  // 512 of the 1024 held
  port.uart.type("\rnext\r");
  CHECK(port.Poll() == "<none>");  // the other 512
  CHECK(port.Poll() == "next");
  CHECK(port.Poll() == "<none>");
  CHECK(port.uart.output == "<< input overrun: 1026 bytes discarded >>\r\n");
  CHECK(port.most == 512);
}

// IO-015-18: the damaged line's CRLF ends it once, even split between polls.
TEST_CASE("an overrun's CRLF split at the poll limit ends the line once") {
  for (const std::size_t filler : {510u, 511u}) {
    CAPTURE(filler);
    Flooded port;
    CHECK(port.Poll() == "<none>");
    CHECK(port.Poll() == "<none>");  // the held bytes are gone
    port.uart.type(std::string(filler, 'y') + "\r\nnext\n");
    CHECK(port.Poll() == "<none>");  // the poll limit ends at the CR or LF
    CHECK(port.Poll() == "next");
    // The held bytes, the byte lost, the filler and the CR.
    CHECK(port.uart.output ==
          "<< input overrun: " + std::to_string(1025 + filler + 1) +
              " bytes discarded >>\r\n");
    CHECK(port.most == 512);
  }
}
