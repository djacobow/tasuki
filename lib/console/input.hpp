#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

#include "core/platform/platform.hpp"

namespace tasuki::console {


  // Keep an extra byte so the dispatcher can diagnose an overlength line.
  struct Line {
    std::array<char, 257> bytes{};
    std::size_t size = 0;

    std::string_view view() const { return {bytes.data(), size}; }
  };

  // A complete line from a console and the session it runs in: the session
  // of the stream it arrived on, with that connection (empty for a console
  // without sessions).
  struct InputLine {
    Line line;
    core::ReplyTo reply_to;  // the session the line runs in
  };

  // Line collection from a byte stream, in task context: CR, LF and CRLF end
  // a line (CRLF once, even split between chunks), backspace and DEL edit it,
  // and an overlength line stays one rejected line through its terminator.
  // Tokenization and dispatch belong to the command dispatcher.
  class Input {
   public:
    struct Consumed {
      std::size_t bytes;
      bool complete;
    };

    // Consumes bytes up to and including the first line terminator, leaving
    // the rest to the caller; complete unless that line was discarded. A
    // partial line persists across calls.
    Consumed consume(std::span<const char> bytes, Line& line) {
      for (std::size_t i = 0; i < bytes.size(); ++i) {
        const auto end = Receive(bytes[i], line);
        if (end != End::none) {
          return {i + 1, end == End::complete};
        }
      }
      return {bytes.size(), false};
    }

    // A receive error (framing, overrun) invalidates the current line,
    // through its terminator, so a damaged command never runs.
    void error() {
      if (!discard_) {
        ++dropped_;
      }
      discard_ = true;
    }

    // Lost input (an overrun, reported once by its own notice): discards
    // the line through its terminator, like error() but not counted.
    void skip() { discard_ = true; }

    // Whether the line being received is being discarded.
    bool skipping() const { return discard_; }

    // A new session: do not combine old input with a new connection.
    void reset() {
      line_ = {};
      previous_cr_ = discard_ = false;
    }

    // The line being typed, for echo.
    Line preview() const { return discard_ ? Line{} : line_; }

    std::uint32_t take_dropped() { return std::exchange(dropped_, 0); }

   private:
    enum class End { none, discarded, complete };

    End Receive(char byte, Line& out) {
      if (byte == '\n' && previous_cr_) {
        previous_cr_ = false;
        return End::none;
      }
      previous_cr_ = byte == '\r';
      if (byte == '\r' || byte == '\n') {
        const bool complete = !discard_;
        if (complete) {
          out = line_;
        }
        line_.size = 0;
        discard_ = false;
        return complete ? End::complete : End::discarded;
      }
      if (byte == '\b' || byte == '\x7f') {
        // Once overlength, retain the rejection marker through Return.
        if (!discard_ && line_.size && line_.size < line_.bytes.size()) {
          --line_.size;
        }
      } else if (!discard_ && line_.size < line_.bytes.size()) {
        line_.bytes[line_.size++] = byte;
      }
      return End::none;
    }

    Line line_;
    bool previous_cr_ = false, discard_ = false;
    std::uint32_t dropped_ = 0;
  };

  // Single-threaded terminal presentation. Erase/redraw around asynchronous log
  // output so that an unfinished command stays visible below the log records.
  // Requires an ANSI terminal; keep input within its width (no wrapped-line
  // editor).
  class LineDisplay {
   public:
    LineDisplay(void* context, void (*write)(void*, std::string_view))
        : context_(context), write_(write) {}

    void show(const Line& line) {
      if (shown_.view() == line.view()) {
        return;
      }
      if (line.view().starts_with(shown_.view())) {
        // Appending input needs only the new bytes, not an erase and redraw
        // of the entire line at every polling tick.
        auto suffix = line.view();
        suffix.remove_prefix(shown_.size);
        WriteVisible(suffix);
        shown_ = line;
        return;
      }
      before_log();
      shown_ = line;
      after_log();
    }

    void clear() { show(Line{}); }

    // Forget presentation from a disconnected session without writing output.
    void reset() { shown_ = {}; }

    void before_log() {
      if (shown_.size) {
        write_(context_, kErase);
      }
    }

    // Bytes before_log() writes now. The redraw after the record is
    // best-effort and not counted.
    std::size_t before_log_size() const {
      return shown_.size ? kErase.size() : 0;
    }

    void after_log() { WriteVisible(shown_.view()); }

   private:
    static constexpr std::string_view kErase = "\r\x1b[2K";

    void WriteVisible(std::string_view text) {
      // Echo printable ASCII only; typed terminal escapes must not move the
      // cursor.
      if (text.empty()) {
        return;
      }
      Line visible;
      visible.size = text.size();
      for (std::size_t i = 0; i < text.size(); ++i) {
        visible.bytes[i] = text[i] < ' ' || text[i] > '~' ? '?' : text[i];
      }
      write_(context_, visible.view());
    }

    void* context_;
    void (*write_)(void*, std::string_view);
    Line shown_;
  };


}  // namespace tasuki::console
