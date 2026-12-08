#pragma once

// clang-format off
/* tasuki-io-binding/1
# A console over up to four byte-stream ports (console::Console below). The
# application builds it from the generated <node>_ports handles (only the
# connected ports, in port order); the node reserves the ports, so no other
# consumer can take them. Its properties are generated as
# `<node>_<property>` constants beside the ports.
compatible: tasuki/console
description: One console (commands and logs) over any subset of byte-stream ports.
handles: true
properties:
  format: {type: enum, values: [plain, timestamped], default: plain, description: "How each session writes lines (docs/spec/io.md, IO-015-19): plain (a reply bare, its warnings and errors marked \"! \") or timestamped (the full log line, as the bench fixtures select); `log format` changes one session's."}
consumes:
  port0: {interface: stream, optional: true, without: [port0], requires: {max_write: 512 bytes}}
  port1: {interface: stream, optional: true, without: [port1], requires: {max_write: 512 bytes}}
  port2: {interface: stream, optional: true, without: [port2], requires: {max_write: 512 bytes}}
  port3: {interface: stream, optional: true, without: [port3], requires: {max_write: 512 bytes}}
*/
// clang-format on

#include <array>
#include <optional>
#include <span>
#include <utility>

#include "core/enum/enum.h"
#include "core/logging/log_format.hpp"
#include "core/schedule/session.hpp"
#include "io/stream.hpp"
#include "module.hpp"

namespace tasuki::console {

  // A console session's line format (docs/spec/io.md, IO-015-19): plain
  // (core::kPlainFormat) or the timestamped log line (core::kLogFormat).
#define TASUKI_CONSOLE_FORMATS(X) \
  X(plain)                        \
  X(timestamped)
  TASUKI_ENUM(Format, std::uint8_t, TASUKI_CONSOLE_FORMATS)
#undef TASUKI_CONSOLE_FORMATS

  // The format a name spells (the `tasuki/console` node's `format`
  // property, generated as a string); plain for anything else.
  constexpr Format format_named(std::string_view name) {
    for (const auto& choice : enum_choices(Format{})) {
      if (name == choice.name) {
        return choice.value;
      }
    }
    return Format::plain;
  }

  // The console behavior over any subset of byte-stream ports (UART, USB
  // CDC, TCP, ...; docs/spec/io.md "Byte streams"), without the module:
  // Console below, and standalone consoles that own their port, wrap it.
  // Terms (docs/spec/io.md, IO-015-20): a stream is a port's bytes; the
  // streams given to a console are its ports; each port has a console
  // session, its conversation; the console serves every session with one
  // command table and sends diagnostic lines to every port.
  //
  // Each stream has a console port (core::ConsolePort; docs/design/
  // sessions.md): a line typed there runs in it, and what the command logs
  // goes to that stream alone, written whole, now. A session takes its next
  // line only while its stream has room for a whole reply (the port's reply
  // budget), and a synchronous reply may write at most that much; the rest is
  // dropped and marked. Diagnostic log lines (output()) go to every connected
  // port, written atomically; a port that cannot take one loses it, marked
  // or not as its overflow policy says (io::stream::Overflow), and nothing
  // waits for it. Each port has its own line collection and, where the far end
  // is a terminal (Stream::echo), its own echo of the line being typed, kept
  // below other output. A stream whose connection changes (a TCP or USB
  // connection, a link reset) starts with an empty line. Input is polled
  // round robin, at most one complete line per call, and at most kPollBytes
  // per port per call, input overrun recovery included. Task context only.
  template <typename Platform, std::size_t N>
  class StreamSet {
   public:
    // Room for a whole command line (256 bytes) and its line end in one
    // call, so a 1 Mbaud UART's line is taken as fast as it arrives.
    static constexpr std::size_t kPollBytes = 512;

    // format: each session's format at every new connection.
    StreamSet(Platform& platform,
              const std::array<io::stream::Stream, N>& streams,
              Format format = Format::plain)
        : streams_(Make(platform, streams, std::make_index_sequence<N>{})) {
      for (auto& state : streams_) {
        state.initial = &formatter(format);
      }
    }

    StreamSet(const StreamSet&) = delete;
    StreamSet& operator=(const StreamSet&) = delete;

    // The next complete line, from the streams in turn, with the session of
    // the stream it came from; none when no stream has a whole line. A
    // stream whose output lacks room for a whole reply is passed over, its
    // input left unread. Also writes each pending dropped-bytes marker once
    // its port has room, so the gap shows even when no further lines come.
    // The returned line's reply is open until replied().
    std::optional<InputLine> get_line() {
      // One result, filled in place and returned by every path (so it is
      // not copied); a stream writes its line only once it is complete.
      std::optional<InputLine> input;
      if constexpr (N == 0) {
        return input;
      }
      replied();
      for (auto& state : streams_) {
        if (Connected(state)) {
          Notices(state);
        }
      }
      input.emplace();
      for (std::size_t n = 0; n < N; ++n) {
        const std::size_t index = next_ + n < N ? next_ + n : next_ + n - N;
        auto& state = streams_[index];
        if (Poll(state, input->line)) {
          next_ = index + 1 == N ? 0 : index + 1;
          input->reply_to = {&state.port, state.connection};
          state.replying = true;  // reply_used counts from Poll()'s clear
          return input;
        }
      }
      input.reset();
      return input;
    }

    // Ends the reply of the line get_line() returned: what its session
    // logs from now on (a job, a delayed result) is not counted against the
    // reply budget.
    void replied() {
      for (auto& state : streams_) {
        state.replying = false;
      }
    }

    // Writes the diagnostic record to every connected port whose session's
    // level shows it and that has room for it, after the marker of lines
    // that port lost before (Overflow::mark). A port without room loses the
    // line, and only that port: nothing waits for a slow port.
    void output(const core::LogRecord& record) {
      for (auto& state : streams_) {
        if (!Connected(state) || record.severity < state.port.level()) {
          continue;
        }
        const std::size_t size =
            state.port.formatter().size(record, core::LineKind::diagnostic);
        const Marker marker(state.lost_bytes);
        if (!state.stream.room_for(Erase(state) + marker.view().size() +
                                   size)) {
          Lose(state, size);
          continue;
        }
        (void)Write(state, marker, record, core::LineKind::diagnostic);
      }
    }

    // The console session of stream `index`.
    core::ConsolePort& port(std::size_t index) { return streams_[index].port; }

    // Log lines port `index` has lost for lack of room since startup.
    std::uint32_t dropped_lines(std::size_t index) const {
      return index < N ? streams_[index].lost_lines : 0;
    }

    // Reply lines port `index` dropped past its reply budget since startup.
    std::uint32_t replies_over_budget(std::size_t index) const {
      return index < N ? streams_[index].overruns : 0;
    }

    // The formatter a format names; the timestamped one with source
    // locations unless locations(false).
    const core::LogFormatter& formatter(Format format) const {
      if (format == Format::plain) {
        return core::kPlainFormat;
      }
      return locations_ ? core::kLogFormat : core::kLogFormatWithoutLocations;
    }

    // Whether the timestamped format shows records' source locations after
    // the message (on by default), for every session using it now or later.
    void locations(bool show) {
      locations_ = show;
      for (auto& state : streams_) {
        if (Timestamped(*state.initial)) {
          state.initial = &formatter(Format::timestamped);
        }
        if (Timestamped(state.port.formatter())) {
          state.port.formatter(formatter(Format::timestamped));
        }
      }
    }

    std::uint32_t take_dropped() {
      std::uint32_t dropped = 0;
      for (auto& state : streams_) {
        dropped += state.input.take_dropped();
      }
      return dropped;
    }

    template <typename Event>
    void log_statistics(
        [[maybe_unused]] core::SchedulerInterface<Event>& scheduler) {
      for (std::size_t index = 0; index < N; ++index) {
        [[maybe_unused]] const auto& state = streams_[index];
        [[maybe_unused]] const auto c = state.stream.counters();
        // Three short rows, each within a record's message even with every
        // counter at its widest (ConsolePort::kMessageSize).
        [[maybe_unused]] const auto port = static_cast<unsigned>(index);
        TASUKI_LOG(scheduler, core::Level::info,
                   "console port{}: rx {} tx {} bytes, {} dropped input bytes",
                   port, c.rx_bytes, c.tx_bytes, c.rx_dropped);
        TASUKI_LOG(scheduler, core::Level::info,
                   "console port{}: {} dropped writes, {} line errors, {} log"
                   " lines dropped",
                   port, c.tx_dropped, c.line_errors, state.lost_lines);
        TASUKI_LOG(scheduler, core::Level::info,
                   "console port{}: {} replies over budget, {} replies"
                   " discarded",
                   port, state.overruns, state.discarded);
      }
    }

   private:
    struct StreamState {
      StreamState(Platform&, io::stream::Stream handle)
          : stream(handle),
            // Echo, erase and redraw belong to the connection whose input
            // they show: refused once it has changed (IO-015-23), so a
            // partly typed line never reaches the next connection.
            display(this,
                    [](void* context, std::string_view text) {
                      auto& state = *static_cast<StreamState*>(context);
                      const std::array<std::string_view, 1> pieces{text};
                      (void)state.stream.write(pieces, state.connection);
                    }),
            port(this, &kPort) {}

      StreamState(const StreamState&) = delete;
      StreamState& operator=(const StreamState&) = delete;

      io::stream::Stream stream;
      Input input;
      LineDisplay display;
      core::ConsolePort port;  // this stream's console port and session
      // The session's formatter at each new connection.
      const core::LogFormatter* initial = &core::kPlainFormat;
      std::uint32_t connection = 0, line_errors = 0;
      // Bytes of lines lost since the last marker, and lines lost in all.
      std::uint32_t lost_bytes = 0, lost_lines = 0;
      // Session lines dropped past the reply budget, and lines discarded
      // because their connection had ended.
      std::uint32_t overruns = 0, discarded = 0;
      // The reply to the line get_line() last returned here, and its bytes.
      bool replying = false;
      std::size_t reply_used = 0;
      // Input overrun recovery: the stream's dropped-input count last seen,
      // bytes discarded so far, whether what the stream held is still being
      // flushed, whether input is being skipped to the next line end, and
      // the count for a notice not yet written. Recovery takes its bytes from
      // the same per-poll allowance as a line, so it may span polls.
      std::uint32_t rx_dropped = 0, discarding = 0, overrun = 0;
      bool flushing = false, skipping = false;
    };

    // "<< N bytes dropped >>" and a line end, or nothing for N = 0.
    class Marker {
     public:
      explicit Marker(std::uint32_t bytes) {
        if (bytes == 0) {
          return;
        }
        std::array<char, 10> digits{};
        std::size_t count = 0;
        do {
          digits[count++] = static_cast<char>('0' + bytes % 10);
          bytes /= 10;
        } while (bytes);
        Append("<< ");
        while (count) {
          text_[size_++] = digits[--count];
        }
        Append(" bytes dropped >>\r\n");
      }

      std::string_view view() const { return {text_.data(), size_}; }

     private:
      void Append(std::string_view piece) {
        for (const char c : piece) {
          text_[size_++] = c;
        }
      }

      std::array<char, 40> text_{};
      std::size_t size_ = 0;
    };

    // The port's operations (core::ConsolePort) on its stream.
    static StreamState& State(void* owner) {
      return *static_cast<StreamState*>(owner);
    }

    // A session line: written now if it fits (a synchronous reply within the
    // budget), otherwise dropped and marked; a job's line (Pace::wait) is
    // refused instead, unless it could never fit the budget.
    static core::Status SessionWrite(void* owner, const core::LogRecord& record,
                                     std::uint32_t connection,
                                     core::Pace pace) {
      auto& state = State(owner);
      if (!Connected(state) || state.connection != connection) {
        ++state.discarded;
        return core::Status::disconnected;
      }
      const std::size_t size =
          state.port.formatter().size(record, core::LineKind::reply);
      const std::size_t budget = state.stream.reply_budget();
      if (pace == core::Pace::now && state.replying &&
          state.reply_used + size > budget) {
        ++state.overruns;
        Mark(state, size);
        return core::Status::full;
      }
      const Marker marker(state.lost_bytes);
      if (!state.stream.room_for(Erase(state) + marker.view().size() + size)) {
        if (pace == core::Pace::wait && size <= budget) {
          return core::Status::full;
        }
        Mark(state, size);
        return core::Status::full;
      }
      if (!Write(state, marker, record, core::LineKind::reply)) {
        ++state.discarded;  // the provider found the connection gone
        return core::Status::disconnected;
      }
      if (state.replying) {
        state.reply_used += size;
      }
      return core::Status::ok;
    }

    static std::size_t SessionRoom(void* owner, std::uint32_t connection) {
      auto& state = State(owner);
      if (state.stream.connection() != connection) {
        return 0;
      }
      const std::size_t used =
          Erase(state) + Marker(state.lost_bytes).view().size();
      const std::size_t writable = state.stream.writable();
      return writable > used ? writable - used : 0;
    }

    static constexpr core::ConsolePort::Operations kPort{
        [](void* owner) { return State(owner).stream.connection(); },
        SessionWrite,
        [](void* owner, const core::LogRecord& record) {
          return State(owner).port.formatter().size(record,
                                                    core::LineKind::reply);
        },
        SessionRoom};

    static bool Timestamped(const core::LogFormatter& formatter) {
      return &formatter == &core::kLogFormat ||
             &formatter == &core::kLogFormatWithoutLocations;
    }

    static std::size_t Erase(const StreamState& state) {
      return state.stream.echo() ? state.display.before_log_size() : 0;
    }

    // Writes the marker and the formatted record whole, below the erase of a
    // shown input line; the caller has checked the room.
    static bool Write(StreamState& state, const Marker& marker,
                      const core::LogRecord& record, core::LineKind kind) {
      core::LogScratch scratch;
      const auto line = state.port.formatter().format(record, kind, scratch);
      std::array<std::string_view, 5> pieces{marker.view()};
      for (std::size_t index = 0; index < line.count; ++index) {
        pieces[1 + index] = line.pieces[index];
      }
      // A session line is for the connection its session is on; a
      // diagnostic line for whoever is connected.
      if (!Show(
              state,
              std::span<const std::string_view>(pieces.data(), 1 + line.count),
              kind == core::LineKind::reply ? state.connection : 0)) {
        return false;
      }
      state.lost_bytes = 0;
      return true;
    }

    // Writes whole pieces below the erase of a shown input line, then shows
    // the input line again.
    static bool Show(StreamState& state,
                     std::span<const std::string_view> pieces,
                     std::uint32_t connection = 0) {
      if (state.stream.echo()) {
        state.display.before_log();
      }
      const bool written = state.stream.write(pieces, connection);
      if (state.stream.echo()) {
        state.display.after_log();
      }
      return written;
    }

    // A diagnostic line the port has no room for: lost, and marked if the
    // port's overflow policy says so.
    static void Lose(StreamState& state, std::size_t size) {
      ++state.lost_lines;
      if (state.stream.overflow() == io::stream::Overflow::mark) {
        AddLost(state, size);
      }
    }

    // A session line that could not be written: always marked.
    static void Mark(StreamState& state, std::size_t size) {
      ++state.lost_lines;
      AddLost(state, size);
    }

    static void AddLost(StreamState& state, std::size_t size) {
      const std::uint32_t limit = 0xffffffffu - state.lost_bytes;
      state.lost_bytes +=
          size < limit ? static_cast<std::uint32_t>(size) : limit;
    }

    template <std::size_t... I>
    static std::array<StreamState, N> Make(
        Platform& platform, const std::array<io::stream::Stream, N>& streams,
        std::index_sequence<I...>) {
      return {StreamState{platform, streams[I]}...};
    }

    // Tracks the stream's connection; false while nothing is connected. A
    // new connection starts with the console's format and log level info.
    static bool Connected(StreamState& state) {
      const auto connection = state.stream.connection();
      if (connection != state.connection) {
        const auto counters = state.stream.counters();
        state.connection = connection;
        state.port.level(core::Level::info);
        state.port.formatter(*state.initial);
        state.input.reset();
        state.display.reset();
        state.lost_bytes = 0;
        state.replying = false;
        state.line_errors = counters.line_errors;
        state.rx_dropped = counters.rx_dropped;
        state.discarding = state.overrun = 0;
        state.flushing = state.skipping = false;
      }
      return connection != 0;
    }

    // Whether the stream's output has room for a whole reply, so the
    // session may take its next line. The budget alone: a provider's
    // writable() never exceeds its largest write, which the budget may
    // equal, and each line's write checks its own erase and marker.
    static bool CanReply(const StreamState& state) {
      return state.stream.room_for(state.stream.reply_budget());
    }

    static bool Poll(StreamState& state, Line& line) {
      if (!Connected(state) || !CanReply(state)) {
        return false;
      }
      const auto counters = state.stream.counters();
      // A receive error on the port discards the line being typed.
      if (counters.line_errors != state.line_errors) {
        state.line_errors = counters.line_errors;
        state.input.error();
      }
      // At most kPollBytes of input per call, recovery included, so one
      // port's overload never holds up the others (SVC-003-03).
      std::size_t budget = kPollBytes;
      // The far end sent more than the stream could buffer: everything it
      // holds goes, then everything up to the next line end, so the session
      // starts again on a whole line, and says so once.
      if (counters.rx_dropped != state.rx_dropped) {
        state.discarding += counters.rx_dropped - state.rx_dropped;
        state.rx_dropped = counters.rx_dropped;
        state.input.reset();
        state.flushing = state.skipping = true;
      }
      if (state.flushing) {
        if (!Flush(state, budget)) {
          return false;
        }
      }
      if (state.skipping) {
        if (!Skip(state, budget)) {
          return false;
        }
        Notices(state);  // before the line that follows
        // The notice took room CanReply() counted on: take the next line
        // only once a whole reply fits again (IO-015-17).
        if (!CanReply(state)) {
          return false;
        }
      }
      while (budget) {
        const auto bytes = state.stream.peek();
        if (bytes.empty()) {
          break;
        }
        const auto consumed = state.input.consume(
            bytes.first(bytes.size() < budget ? bytes.size() : budget), line);
        state.stream.consume(consumed.bytes);
        budget -= consumed.bytes;
        if (consumed.complete) {
          // Erasing the shown line is the reply's first output and counts
          // against its budget (IO-015-17), so what the command then writes
          // within the budget always fits the room CanReply() saw.
          state.reply_used = 0;
          if (state.stream.echo()) {
            state.reply_used = Erase(state);
            state.display.clear();
          }
          return true;
        }
        if (consumed.bytes == 0) {
          break;
        }
      }
      if (state.stream.echo()) {
        state.display.show(state.input.preview());
      }
      return false;
    }

    // Writes the stream's pending notices once it has room: the marker of
    // lines it lost, and the input overrun count.
    static void Notices(StreamState& state) {
      if (state.lost_bytes) {
        const Marker marker(state.lost_bytes);
        if (state.stream.room_for(Erase(state) + marker.view().size())) {
          const std::array<std::string_view, 1> pieces{marker.view()};
          (void)Show(state, pieces);
          state.lost_bytes = 0;
        }
      }
      if (state.overrun) {
        std::array<char, 64> text;
        const auto notice = core::format_to(
            text, "<< input overrun: {} bytes discarded >>\r\n", state.overrun);
        const std::array<std::string_view, 1> pieces{
            std::string_view(text.data(), notice.length)};
        if (state.stream.room_for(Erase(state) + notice.length)) {
          (void)Show(state, pieces, state.connection);
          state.overrun = 0;
        }
      }
    }

    // Discards what the stream holds, out of budget; false while the
    // budget ran out first.
    static bool Flush(StreamState& state, std::size_t& budget) {
      for (auto bytes = state.stream.peek(); !bytes.empty();
           bytes = state.stream.peek()) {
        if (budget == 0) {
          return false;
        }
        const std::size_t size = bytes.size() < budget ? bytes.size() : budget;
        state.discarding += static_cast<std::uint32_t>(size);
        state.stream.consume(size);
        budget -= size;
      }
      state.flushing = false;
      return true;
    }

    // Discards input through the next line end (and a "\n" right after a
    // "\r"), out of budget; false while none has arrived yet or the budget
    // ran out first.
    static bool Skip(StreamState& state, std::size_t& budget) {
      for (auto bytes = state.stream.peek(); !bytes.empty() && budget;
           bytes = state.stream.peek()) {
        if (bytes.size() > budget) {
          bytes = bytes.first(budget);
        }
        std::size_t end = 0;
        while (end < bytes.size() && bytes[end] != '\n' && bytes[end] != '\r') {
          ++end;
        }
        if (end == bytes.size()) {
          state.discarding += static_cast<std::uint32_t>(end);
          state.stream.consume(end);
          budget -= end;
          continue;
        }
        if (bytes[end] == '\r' && end + 1 < bytes.size() &&
            bytes[end + 1] == '\n') {
          ++end;
        }
        state.discarding += static_cast<std::uint32_t>(end + 1);
        state.stream.consume(end + 1);
        budget -= end + 1;
        state.overrun = state.discarding;
        state.discarding = 0;
        state.skipping = false;
        return true;
      }
      return false;
    }

    std::array<StreamState, N> streams_;
    std::size_t next_ = 0;
    bool locations_ = true;
  };

  // One console module (a command source and log subscriber) over any
  // subset of byte-stream ports. The ports' providers own the hardware and
  // outlive this module; stop() touches nothing. Its commands, `log level`
  // and `log format`, change the settings of the session they run in
  // (docs/spec/services.md, SVC-003-05), so a program has one Console.
  template <typename Event, typename Platform, std::size_t N>
  class Console final : public Module<Console<Event, Platform, N>, Event> {
    using Base = Module<Console<Event, Platform, N>, Event>;

   public:
    // format: each session's line format at every new connection (the
    // `tasuki/console` node's `format`).
    Console(Platform& platform,
            const std::array<io::stream::Stream, N>& streams,
            Format format = Format::plain, const char* name = nullptr)
        : Base(name), streams_(platform, streams, format) {}

    // The console an IO description gives (docs/spec/io.md, IO-015-19): the
    // generated gen::Io's `console` node ports and format. Every build from
    // a description constructs its console this way (DescribedConsole).
    template <typename Io>
      requires requires(const Io& io) {
                 io.console_ports;
                 Io::console_format;
               }
    Console(Platform& platform, const Io& io)
        : Console(platform, io.console_ports,
                  format_named(Io::console_format)) {}

    // "terminal": an application's own command module may be "console".
    static constexpr const char* name() { return "terminal"; }

    static constexpr const char* command_prefix() { return "log"; }

    static constexpr auto commands() {
      return std::array{
          TASUKI_COMMAND(Console, LogLevel, "level",
                         "Set the lowest log level this session shows",
                         core::arg("level")),
          TASUKI_COMMAND(Console, LogFormat, "format",
                         "Write this session's lines plain or as "
                         "timestamped log lines",
                         core::arg("format"))};
    }

    std::optional<InputLine> get_line() { return streams_.get_line(); }

    // The session lines from stream `index` run in.
    core::ConsolePort& port(std::size_t index) { return streams_.port(index); }

    void replied() { streams_.replied(); }

    void output(const core::LogRecord& record) { streams_.output(record); }

    std::uint32_t dropped_lines(std::size_t index) const {
      return streams_.dropped_lines(index);
    }

    std::uint32_t replies_over_budget(std::size_t index) const {
      return streams_.replies_over_budget(index);
    }

    // Show where warnings and errors were logged (" (file.cpp:123)" after the
    // message); on by default.
    void locations(bool show) { streams_.locations(show); }

    std::uint32_t take_dropped() { return streams_.take_dropped(); }

    void stop() {}

    void log_statistics(core::SchedulerInterface<Event>& scheduler) {
      streams_.log_statistics(scheduler);
    }

   private:
    // `log level LEVEL`: the session's level (core::ConsolePort::level()).
    core::Status LogLevel(core::Level level) {
      const auto reply = this->scheduler().reply_to();
      if (reply.empty()) {
        E_("Not in a console session");
        return core::Status::invalid_context;
      }
      reply.port->level(level);
      I_("Log level {}", core::enum_name(level));
      return core::Status::ok;
    }

    // `log format plain|timestamped`: the session's formatter; the reply is
    // already in the new format.
    core::Status LogFormat(Format format) {
      const auto reply = this->scheduler().reply_to();
      if (reply.empty()) {
        E_("Not in a console session");
        return core::Status::invalid_context;
      }
      reply.port->formatter(streams_.formatter(format));
      I_("Log format {}", enum_name(format));
      return core::Status::ok;
    }

    StreamSet<Platform, N> streams_;
  };

  // The Console for a generated gen::Io: as many ports as its `console`
  // node connects. Construct it from the platform and the Io.
  template <typename Event, typename Platform, typename Io>
  using DescribedConsole =
      Console<Event, Platform, std::tuple_size_v<decltype(Io::console_ports)>>;

}  // namespace tasuki::console
