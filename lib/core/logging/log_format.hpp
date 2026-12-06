#pragma once

#include <array>
#include <cstdint>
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


}  // namespace tasuki::core
