#pragma once

#include <array>
#include <concepts>
#include <limits>
#include <string_view>

#include "core/format/format.hpp"
#include "core/foundation/types.hpp"

// Non-Meson consumers default to logging enabled. This setting must agree
// across every translation unit in an application.
#ifndef TASUKI_LOGGING
#define TASUKI_LOGGING 1
#endif

// The source file of a log call: the base name where the compiler provides
// one (GCC 12+, Clang), so records carry no build-directory paths.
#if defined(__FILE_NAME__)
#define TASUKI_FILE_NAME __FILE_NAME__
#else
#define TASUKI_FILE_NAME __FILE__
#endif
#define TASUKI_HERE (::tasuki::core::SourceLocation{TASUKI_FILE_NAME, __LINE__})

// General shorthand and module severity aliases. Disabled macros evaluate
// neither the target nor any arguments; their result remains Status::ok.
// Enabled macros check the format string against the arguments at compile
// time (core::Format, lib/core/format/format.hpp: `I_("rate {} Hz", rate)`)
// and evaluate arguments once, even when filtered at runtime. F_ sets severity
// only; it never halts. W_, E_ and F_ also record where they were called
// (LogRecord::location), which output may show; D_ and I_ narrate and do not.
//
// Where a line goes follows where the code runs, never its severity
// (PROJECT.md, CORE-024): inside a console session (a command, a job it
// started, or a scope entered from its reply handle) D_ to F_ reply to that
// session alone; elsewhere, and always from an interrupt, they go to the
// diagnostic log every console port shows. GI_, GW_ and GE_ always go to the
// diagnostic log, for what every operator should see.
#if TASUKI_LOGGING
#define TASUKI_LOG(target, level, ...) ((target).log(level, __VA_ARGS__))
#define TASUKI_LOG_AT(target, level, ...) \
  ((target).log(level, TASUKI_HERE, __VA_ARGS__))
#define TASUKI_LOG_GLOBAL(target, level, ...) \
  ((target).log_global(level, __VA_ARGS__))
#define TASUKI_LOG_GLOBAL_AT(target, level, ...) \
  ((target).log_global(level, TASUKI_HERE, __VA_ARGS__))
#else
// A call rather than the bare value, so a disabled log statement is not
// flagged as having no effect (-Wunused-value).
#define TASUKI_LOG(target, level, ...) (::tasuki::core::LogDisabled())
#define TASUKI_LOG_AT(target, level, ...) (::tasuki::core::LogDisabled())
#define TASUKI_LOG_GLOBAL(target, level, ...) (::tasuki::core::LogDisabled())
#define TASUKI_LOG_GLOBAL_AT(target, level, ...) (::tasuki::core::LogDisabled())

namespace tasuki::core {
  constexpr Status LogDisabled() { return Status::ok; }
}  // namespace tasuki::core
#endif
#define D_(...) \
  TASUKI_LOG(this->scheduler(), ::tasuki::core::Level::debug, __VA_ARGS__)
#define I_(...) \
  TASUKI_LOG(this->scheduler(), ::tasuki::core::Level::info, __VA_ARGS__)
#define W_(...) \
  TASUKI_LOG_AT(this->scheduler(), ::tasuki::core::Level::warning, __VA_ARGS__)
#define E_(...) \
  TASUKI_LOG_AT(this->scheduler(), ::tasuki::core::Level::error, __VA_ARGS__)
#define F_(...) \
  TASUKI_LOG_AT(this->scheduler(), ::tasuki::core::Level::fatal, __VA_ARGS__)
#define GI_(...) \
  TASUKI_LOG_GLOBAL(this->scheduler(), ::tasuki::core::Level::info, __VA_ARGS__)
#define GW_(...)                                                          \
  TASUKI_LOG_GLOBAL_AT(this->scheduler(), ::tasuki::core::Level::warning, \
                       __VA_ARGS__)
#define GE_(...)                                                        \
  TASUKI_LOG_GLOBAL_AT(this->scheduler(), ::tasuki::core::Level::error, \
                       __VA_ARGS__)

namespace tasuki::core {


  // Ordered severity threshold; fatal has no special control-flow behavior.
  enum class Level { debug, info, warning, error, fatal };

  // Who a log call is for: whoever the current work answers to (its session,
  // or the diagnostic log outside one), or the diagnostic log always (GI_,
  // GW_, GE_).
  enum class Audience : std::uint8_t { context, global };

  // Where a log call was made (TASUKI_HERE); file is null when unknown. The
  // file name is a string literal with static storage.
  struct SourceLocation {
    const char* file = nullptr;
    std::uint32_t line = 0;
  };

  // Subscriber view of a buffered record. Timestamp is captured at the log
  // call; message storage is valid only for the duration of the subscriber
  // callback. Names are borrowed from registration or platform context.
  // Outputters supply the line ending; callers need not include one in the
  // format string.
  struct LogRecord {
    Time timestamp;
    Level severity;
    const char* module;
    const char* task;
    std::string_view message;
    SourceLocation location{};  // set by W_, E_ and F_; empty otherwise
  };

  // Non-owning output callback/context pair. The context must outlive the
  // logger. Delivery occurs in scheduler context, never synchronously from the
  // log caller. The optional ready check says whether write() could take this
  // record whole now; while any subscriber says no, the record stays queued.
  // Its flag (pressed) is true while the logger's queue is nearly full, so
  // new records are about to be dropped: a subscriber that may drop this
  // record on some of its outputs (a console port's overflow policy) says yes
  // then, and its write() drops it there. It must not write, and must say yes
  // to a record it could never take.
  struct Subscriber {
    void* context;
    void (*write)(void*, const LogRecord&);
    bool (*ready)(void*, const LogRecord&, bool pressed) = nullptr;
  };

  // Constructor arguments determine subscriber storage at compile time.
  template <std::size_t Size>
  struct SubscriberList {
    std::array<Subscriber, Size> items;

    template <typename... Items>
    explicit SubscriberList(Items... values) : items{values...} {}
  };

  template <typename... Items>
  SubscriberList(Items...) -> SubscriberList<sizeof...(Items)>;

  // Cumulative diagnostics until logger reset, including delivery time and
  // queue wait (from the record's timestamp) in microseconds.
  struct LogCounters {
    std::uint64_t dropped = 0;
    std::uint64_t truncated = 0;
    std::uint64_t delivered = 0;
    Time max_wait = 0;
    Time total_delivery = 0;
  };

  // Empty scheduler policy: no storage, formatting, idle work or shutdown work.
  struct NoLogging {
    static Status write(Level, SourceLocation, const FormatArgs&) {
      return Status::ok;
    }

    static bool dispatch() { return false; }

    static void flush() {}

    static bool empty() { return true; }
  };

  // Validate the complete borrowed logger contract at the factory boundary.
  template <typename L, typename P>
  concept LoggerFor =
      requires(L& logger, const P& platform, Level level,
               SourceLocation location, const FormatArgs& message) {
#if TASUKI_LOGGING
        { logger.uses_platform(platform) } -> std::same_as<bool>;
#endif
        { logger.write(level, location, message) } -> std::same_as<Status>;
        { logger.dispatch() } -> std::same_as<bool>;
        { logger.flush() } -> std::same_as<void>;
        { logger.empty() } -> std::same_as<bool>;
      };

  // Statically typed, non-owning attachment. The logger and scheduler must use
  // the same platform; the logger must outlive scheduler shutdown/destruction.
  template <typename L>
  class LogService {
   public:
    explicit LogService(L& logger) : logger_(logger) {}

    template <typename P>
    bool uses_platform(const P& platform) const {
      return logger_.uses_platform(platform);
    }

    Status write(Level level, SourceLocation location,
                 const FormatArgs& message) {
      return logger_.write(level, location, message);
    }

    bool dispatch() { return logger_.dispatch(); }

    // A record is queued and every subscriber can take it; loggers without
    // a ready check are ready whenever they hold a record.
    bool ready() {
      if constexpr (requires(L & logger) {
                      { logger.ready() } -> std::same_as<bool>;
                    }) {
        return logger_.ready();
      } else {
        return !logger_.empty();
      }
    }

    auto counters()
      requires requires(L& logger) {
                 { logger.counters() } -> std::same_as<LogCounters>;
               }
    {
      return logger_.counters();
    }

    void flush() { logger_.flush(); }

    bool empty() { return logger_.empty(); }

    // Records the queue holds in all; 0 for a logger that does not say.
    std::size_t capacity() {
      if constexpr (requires(L & logger) {
                      { logger.capacity() } -> std::convertible_to<std::size_t>;
                    }) {
        return logger_.capacity();
      } else {
        return 0;
      }
    }

    // Records that can still be queued; unlimited for a logger that does not
    // say.
    std::size_t room() {
      if constexpr (requires(L & logger) {
                      { logger.room() } -> std::convertible_to<std::size_t>;
                    }) {
        return logger_.room();
      } else {
        return std::numeric_limits<std::size_t>::max();
      }
    }

   private:
    L& logger_;
  };


}  // namespace tasuki::core
