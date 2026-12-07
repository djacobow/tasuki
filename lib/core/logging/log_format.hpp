#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "core/format/format.hpp"
#include "core/logging/log.hpp"

namespace tasuki::core {


  // An average with one decimal place, rounded half up, for log arguments
  // (`I_("{} us", LogAverage(total, count))`), using bounded integer
  // arithmetic: no floating point, and no overflow of total * 10.
  class LogAverage {
   public:
    LogAverage(std::uint64_t total, std::uint64_t count) {
      whole_ = count ? total / count : 0;
      const auto remainder = count ? total % count : 0;
      std::uint64_t fraction = 0;
      if (count) {
        // Compute (10 * remainder) / count and its remainder by bounded
        // additions. Even UINT64_MAX-sized counters cannot overflow.
        for (std::uint32_t i = 0; i < 10; ++i) {
          if (fraction >= count - remainder) {
            fraction -= count - remainder;
            ++digit_;
          } else {
            fraction += remainder;
          }
        }
        if (fraction >= count / 2 + count % 2) {
          ++digit_;
        }
        if (digit_ == 10) {
          digit_ = 0;
          ++whole_;
        }
      }
    }

    void format(FormatSink& sink) const {
      std::array<char, 24> text{};
      const auto result = format_to(text, "{}.{}", whole_, digit_);
      sink.put(std::string_view(text.data(), result.length));
    }

   private:
    std::uint64_t whole_ = 0;
    std::uint32_t digit_ = 0;
  };

  // Optional subscriber-side presentation of a record's source location, as
  // " (file.cpp:123)" to follow the message, or empty when the record has
  // none (only W_, E_ and F_ record one). The view borrows fixed storage.
  class LogLocation {
   public:
    explicit LogLocation(const LogRecord& record) {
      if (record.location.file) {
        size_ = format_to(bytes_, " ({}:{})", record.location.file,
                          record.location.line)
                    .length;
      }
    }

    std::string_view view() const { return {bytes_.data(), size_}; }

    // view().size() without formatting (a subscriber's room check).
    static std::size_t size(const LogRecord& record) {
      if (!record.location.file) {
        return 0;
      }
      std::size_t file = 0;
      while (record.location.file[file]) {
        ++file;
      }
      // " (" file ":" line ")", cut to the storage like format_to.
      const std::size_t full = file + Digits(record.location.line) + 4;
      return full < kCapacity ? full : kCapacity - 1;
    }

   private:
    static constexpr std::size_t kCapacity = 64;

    static std::size_t Digits(std::uint32_t value) {
      std::size_t digits = 1;
      while (value >= 10) {
        value /= 10;
        ++digits;
      }
      return digits;
    }

    std::array<char, kCapacity> bytes_{};
    std::size_t size_ = 0;
  };

  // Optional subscriber-side presentation; buffered records retain full names
  // and microsecond timestamps. Days have at least three digits, milliseconds
  // truncate sub-millisecond time. Context is left aligned and ellipsized to
  // ContextWidth. The returned view borrows this object's fixed storage. No
  // line ending included.
  template <std::size_t ContextWidth = 22>
  class LogPrefix {
    static_assert(ContextWidth >= 3 && ContextWidth <= 256);

   public:
    explicit LogPrefix(const LogRecord& record) {
      std::array<char, ContextWidth + 1> context{};
      const auto named =
          format_to(context, "{}.{}", record.module, record.task);
      if (named.truncated) {
        for (auto i = ContextWidth - 3; i < ContextWidth; ++i) {
          context[i] = '.';
        }
      }
      const std::string_view name(
          context.data(), named.truncated ? ContextWidth : named.length);
      const auto milliseconds = record.timestamp / 1000;
      const auto seconds = milliseconds / 1000;
      const auto minutes = seconds / 60;
      const auto hours = minutes / 60;
      // Even the largest uint64 microsecond timestamp fits in 32-bit days.
      size_ = format_to(bytes_, "[{03}:{02}:{02}:{02}.{03}] {} ",
                        static_cast<std::uint32_t>(hours / 24),
                        static_cast<std::uint32_t>(hours % 24),
                        static_cast<std::uint32_t>(minutes % 60),
                        static_cast<std::uint32_t>(seconds % 60),
                        static_cast<std::uint32_t>(milliseconds % 1000),
                        "DIWEF"[static_cast<std::size_t>(record.severity)])
                  .length;
      // The context, left aligned in ContextWidth columns, then ": ".
      for (const char c : name) {
        bytes_[size_++] = c;
      }
      for (auto i = name.size(); i < ContextWidth; ++i) {
        bytes_[size_++] = ' ';
      }
      bytes_[size_++] = ':';
      bytes_[size_++] = ' ';
    }

    std::string_view view() const { return {bytes_.data(), size_}; }

    // view().size() without formatting (a subscriber's room check):
    // "[" days ":hh:mm:ss.mmm] L " (days at least three digits), the
    // context column and ": ".
    static std::size_t size(const LogRecord& record) {
      constexpr Time kThousandDays = Time{1000} * 24 * 3600 * 1000000;
      std::size_t days = 3;
      if (record.timestamp >= kThousandDays) {
        for (auto count = record.timestamp / (kThousandDays / 1000);
             count >= 1000; count /= 10) {
          ++days;
        }
      }
      return days + 18 + ContextWidth + 2;
    }

   private:
    std::array<char, ContextWidth + 40> bytes_{};
    std::size_t size_ = 0;
  };

  // Whom a written line is for: the session whose command it answers, or
  // everyone, as a diagnostic line (docs/design/sessions.md, "Formatters").
  enum class LineKind : std::uint8_t { reply, diagnostic };

  // A formatted line as pieces, written together (never split); they borrow
  // the record and a LogScratch.
  struct LogLine {
    std::array<std::string_view, 4> pieces{};
    std::size_t count = 0;

    std::span<const std::string_view> view() const {
      return {pieces.data(), count};
    }
  };

  // Storage a formatter's pieces borrow: enough for a LogPrefix and a
  // LogLocation.
  struct LogScratch {
    std::array<char, 128> bytes{};
  };

  // Turns a record into the line an output writes, line ending included.
  // size() is the length format() produces, without formatting: an output
  // checks its room with it. Each console output has one; switching is
  // choosing another constant.
  struct LogFormatter {
    std::size_t (*size)(const LogRecord&, LineKind);
    LogLine (*format)(const LogRecord&, LineKind, LogScratch&);
  };

  namespace detail {
    // The standard log line, for replies and diagnostic lines alike:
    // LogPrefix, the message, the LogLocation if Locations, and "\r\n".
    template <bool Locations>
    struct StandardLogFormat {
      static std::size_t Size(const LogRecord& record, LineKind) {
        return LogPrefix<>::size(record) + record.message.size() +
               (Locations ? LogLocation::size(record) : 0) + 2;
      }

      static LogLine Format(const LogRecord& record, LineKind,
                            LogScratch& scratch) {
        LogLine line;
        std::size_t used = 0;
        auto keep = [&](std::string_view text) {
          for (const char c : text) {
            scratch.bytes[used++] = c;
          }
          return std::string_view(scratch.bytes.data() + used - text.size(),
                                  text.size());
        };
        line.pieces[line.count++] = keep(LogPrefix<>(record).view());
        line.pieces[line.count++] = record.message;
        if constexpr (Locations) {
          if (record.location.file) {
            line.pieces[line.count++] = keep(LogLocation(record).view());
          }
        }
        line.pieces[line.count++] = "\r\n";
        return line;
      }
    };

    // The session format: a reply's lines bare, its warnings, errors and
    // fatal lines after "! "; diagnostic lines as the standard log line, so
    // they never read as part of a reply.
    struct SessionFormat {
      static bool Marked(const LogRecord& record) {
        return record.severity >= Level::warning;
      }

      static std::size_t Size(const LogRecord& record, LineKind kind) {
        if (kind == LineKind::diagnostic) {
          return StandardLogFormat<true>::Size(record, kind);
        }
        return (Marked(record) ? 2 : 0) + record.message.size() + 2;
      }

      static LogLine Format(const LogRecord& record, LineKind kind,
                            LogScratch& scratch) {
        if (kind == LineKind::diagnostic) {
          return StandardLogFormat<true>::Format(record, kind, scratch);
        }
        LogLine line;
        if (Marked(record)) {
          line.pieces[line.count++] = "! ";
        }
        line.pieces[line.count++] = record.message;
        line.pieces[line.count++] = "\r\n";
        return line;
      }
    };
  }  // namespace detail

  // Today's log line: timestamp, severity, context, message and, for W_, E_
  // and F_, where it was logged; and the same without the location.
  inline constexpr LogFormatter kLogFormat{
      detail::StandardLogFormat<true>::Size,
      detail::StandardLogFormat<true>::Format};
  inline constexpr LogFormatter kLogFormatWithoutLocations{
      detail::StandardLogFormat<false>::Size,
      detail::StandardLogFormat<false>::Format};

  // A console session's default (docs/spec/io.md, IO-015-19): a reply bare,
  // its warnings and errors marked "! ", diagnostic lines as kLogFormat.
  inline constexpr LogFormatter kSessionFormat{detail::SessionFormat::Size,
                                               detail::SessionFormat::Format};

}  // namespace tasuki::core
