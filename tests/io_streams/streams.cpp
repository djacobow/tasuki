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
  tasuki::console::Line line;
  CHECK_FALSE(console.poll_line(line));
  uart.type("he");
  CHECK_FALSE(console.poll_line(line));
  CHECK(uart.output == "he");  // a terminal: echoed as typed
  tcp.type("stats\r\n");
  REQUIRE(console.poll_line(line));
  CHECK(line.view() == "stats");
  CHECK(tcp.output.empty());  // the TCP client echoes locally
  uart.type("lp\r");
  REQUIRE(console.poll_line(line));
  CHECK(line.view() == "help");
  // A log line goes to every connected port, around the typed line.
  uart.output.clear();
  uart.type("ve");
  CHECK_FALSE(console.poll_line(line));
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
  tasuki::console::Line line;
  tcp.type("rese");
  CHECK_FALSE(console.poll_line(line));
  tcp.reconnect();
  tcp.type("t\n");
  REQUIRE(console.poll_line(line));
  CHECK(line.view() == "t");  // not "reset"
  usb.connection = 0;         // unplugged
  usb.output.clear();
  console.output(Record("x"));
  CHECK(usb.output.empty());
  CHECK(usb.counters.tx_dropped == 0);  // not even attempted
}

TEST_CASE("warnings show where they were logged, unless turned off") {
  test::Fake platform;
  FakeStream tcp;
  tcp.echo = false;
  tasuki::console::Console<test::Event, test::Fake, 1> console{platform,
                                                               {tcp.stream()}};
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
  tasuki::console::Line line;
  a.type("a1\na2\n");
  b.type("b1\n");
  std::vector<std::string> lines;
  while (console.poll_line(line)) {
    lines.emplace_back(line.view());
  }
  CHECK(lines == std::vector<std::string>{"a1", "b1", "a2"});
}

TEST_CASE("a console with no ports is valid") {
  test::Fake platform;
  tasuki::console::Console<test::Event, test::Fake, 0> console{platform, {}};
  tasuki::console::Line line;
  CHECK_FALSE(console.poll_line(line));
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
  tasuki::console::Line line;
  uart.type("board led ");
  CHECK_FALSE(console.poll_line(line));
  ++uart.counters.line_errors;  // a framing error in the next bytes
  uart.type("1 on\nhelp\n");
  REQUIRE(console.poll_line(line));
  CHECK(line.view() == "help");  // "board led 1 on" never ran
  CHECK(console.take_dropped() == 1);
}

TEST_CASE("the console is ready for a record only when every port has room") {
  test::Fake platform;
  FakeStream uart, usb;
  tasuki::console::Console<test::Event, test::Fake, 2> console{
      platform, {uart.stream(), usb.stream()}};
  const auto record = Record("hello");
  console.output(record);
  const auto line = uart.output.size();  // what one record takes
  uart.output.clear();
  usb.output.clear();
  usb.capacity = line - 1;
  CHECK_FALSE(console.ready(record));
  usb.capacity = line;
  CHECK(console.ready(record));
  // An unconnected port never holds records back.
  usb.capacity = 0;
  usb.connection = 0;
  CHECK(console.ready(record));
  // A shown input line is erased first, so the erase must fit too.
  usb.connection = 1;
  usb.capacity = line;
  uart.capacity = line;
  uart.type("ab");
  tasuki::console::Line typed;
  CHECK_FALSE(console.poll_line(typed));  // echoes "ab", no complete line
  uart.capacity = uart.output.size() + line;
  CHECK_FALSE(console.ready(record));
  uart.capacity += 5;
  CHECK(console.ready(record));
}

TEST_CASE("a lossy port never holds records back and drops what does not fit") {
  test::Fake platform;
  FakeStream uart, usb;
  usb.delivery.lossy = true;
  usb.capacity = 0;  // a host that is not reading
  tasuki::console::Console<test::Event, test::Fake, 2> console{
      platform, {uart.stream(), usb.stream()}};
  const auto record = Record("hello");
  CHECK(console.ready(record));
  console.output(record);
  CHECK(uart.output.ends_with("hello\r\n"));
  CHECK(usb.output.empty());
  CHECK(console.dropped_lines(1) == 1);
}

// IO-015-03, IO-015-11..13: what a port without room does once the log
// queue is full.
TEST_CASE("a full log queue spills past ports that may drop, not hold ones") {
  test::Fake platform;
  FakeStream usb, uart;
  uart.delivery.overflow = tasuki::io::stream::Overflow::drop;
  tasuki::console::Console<test::Event, test::Fake, 2> console{
      platform, {usb.stream(), uart.stream()}};
  const auto record = Record("hello");
  uart.capacity = 0;                          // the slow port is busy
  CHECK_FALSE(console.ready(record, false));  // room may come: wait
  CHECK(console.ready(record, true));         // the queue is full: spill
  console.output(record);
  CHECK(usb.output.ends_with("hello\r\n"));
  CHECK(uart.output.empty());
  CHECK(console.dropped_lines(1) == 1);
  uart.capacity = 4096;
  console.output(Record("next"));
  CHECK(uart.output.ends_with(": next\r\n"));
  CHECK(uart.output.find("dropped") == std::string::npos);  // quietly
  // A hold port waits even then; the logger drops new records instead.
  uart.delivery.overflow = tasuki::io::stream::Overflow::hold;
  tasuki::console::Console<test::Event, test::Fake, 2> holding{
      platform, {usb.stream(), uart.stream()}};
  uart.capacity = uart.output.size();
  CHECK_FALSE(holding.ready(record, true));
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
  CHECK(console.ready(first, true));
  console.output(first);
  console.output(Record("other"));
  CHECK(uart.output.empty());
  CHECK(console.dropped_lines(1) == 2);
  const std::string marker =
      "<< " + std::to_string(2 * line) + " bytes dropped >>\r\n";
  // The marker goes before the next line, and both need room.
  uart.capacity = line;
  CHECK_FALSE(console.ready(first, false));
  uart.capacity = marker.size() + line;
  CHECK(console.ready(first, false));
  console.output(Record("third"));
  CHECK(uart.output.starts_with(marker));
  CHECK(uart.output.ends_with(": third\r\n"));
  // With no further log line, polling writes the marker once there is room.
  uart.output.clear();
  uart.capacity = 0;
  console.output(Record("fifth"));  // as long as "first"
  tasuki::console::Line typed;
  CHECK_FALSE(console.poll_line(typed));
  CHECK(uart.output.empty());
  uart.capacity = 4096;
  CHECK_FALSE(console.poll_line(typed));
  const std::string single =
      "<< " + std::to_string(line) + " bytes dropped >>\r\n";
  CHECK(uart.output == single);
  CHECK_FALSE(console.poll_line(typed));
  CHECK(uart.output == single);  // once
}
