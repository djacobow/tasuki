#pragma once

#include <algorithm>
#include <limits>

#include "core/logging/log.hpp"
#if TASUKI_LOGGING
#include "core/queue/queue.hpp"
#endif

namespace tasuki::core {


  // Application-owned bounded log buffer. MessageSize includes the terminating
  // NUL. Producers may run in interrupt context; delivery has one scheduler
  // consumer. Formatting happens at the call site, so arguments need not
  // survive delivery; core::format_to is bounded and allocation-free, with no
  // C library formatting, so it is safe in interrupts. Attach with
  // make_scheduler(..., logger), and keep this object and subscriber contexts
  // alive through shutdown. The scheduler only borrows this service.
  template <std::size_t Capacity, std::size_t MessageSize,
            std::size_t Subscribers, typename P>
  class Logger {
#if TASUKI_LOGGING
    static_assert(MessageSize > 0);

    struct Stored {
      Time timestamp{};
      Level severity{};
      SourceLocation location{};
      const char* module = nullptr;  // the caller's context names
      const char* task = nullptr;
      std::array<char, MessageSize> text{};
      std::size_t length{};
    };

   public:
    Logger(P& platform, SubscriberList<Subscribers> subscribers)
        : platform_(platform), subscribers_(subscribers) {}

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    // Checked by scheduler init before module callbacks. Types must match at
    // compile time; distinct instances of that type are rejected at runtime.
    bool uses_platform(const P& platform) const {
      return &platform_ == &platform;
    }

    // Filtered/no-subscriber calls return ok without queuing. full drops the
    // new record; truncated queues shortened text.
    Status write(Level level, SourceLocation location,
                 const FormatArgs& message) {
      Stored record;
      record.timestamp = platform_.now();
      const Context context = platform_.in_interrupt()
                                  ? Context{"core", "interrupt"}
                                  : platform_.context();
      record.module = context.module;
      record.task = context.task;
      record.severity = level;
      record.location = location;
      {
        Guard guard(platform_);
        if (level < minimum_ || Subscribers == 0) {
          return Status::ok;
        }
      }
      const auto formatted = format_to(record.text, message);
      const bool truncated = formatted.truncated;
      record.length = formatted.length;
      Guard guard(platform_);
      if (records_.full()) {
        ++counters_.dropped;
        return Status::full;
      }
      if (truncated) {
        ++counters_.truncated;
      }
      records_.push(record);
      platform_.notify();
      return truncated ? Status::truncated : Status::ok;
    }

    // Whether the oldest record can be delivered now: one is queued and every
    // subscriber with a ready check can take it. A record a subscriber is not
    // ready for stays queued; once the queue is nearly full, subscribers are
    // told so (pressed) and may take it by dropping it on their slow outputs
    // (Subscriber). A full queue drops new records (counted). Call outside
    // the scheduler guard.
    bool ready() {
      Stored record;
      bool pressed = false;
      {
        Guard guard(platform_);
        if (records_.peek(record) != Status::ok) {
          return false;
        }
        pressed = Capacity - records_.size() < kPressedRoom;
      }
      const LogRecord view = View(record);
      for (const auto& subscriber : subscribers_.items) {
        if (subscriber.ready &&
            !subscriber.ready(subscriber.context, view, pressed)) {
          return false;
        }
      }
      return true;
    }

    // Deliver one record to all subscribers outside the lock, ready or not;
    // false means empty.
    bool dispatch() {
      Stored record;
      {
        Guard guard(platform_);
        if (records_.pop(record) != Status::ok) {
          return false;
        }
      }
      const Time start = platform_.now();
      const LogRecord view = View(record);
      ContextGuard context(platform_,
                           {"core", "logging", CallbackKind::logging});
      for (const auto& subscriber : subscribers_.items) {
        if (subscriber.write) {
          subscriber.write(subscriber.context, view);
        }
      }
      const Time duration = platform_.now() - start;
      Guard guard(platform_);
      ++counters_.delivered;
      counters_.max_wait =
          std::max(counters_.max_wait, start - record.timestamp);
      counters_.total_delivery += duration;
      return true;
    }

    // Drain records during shutdown/init failure. Subscriber callbacks must
    // finish.
    void flush() {
      while (dispatch()) {
      }
    }

    // Default is info. Changing the threshold does not discard buffered
    // records.
    void minimum(Level level) {
      Guard guard(platform_);
      minimum_ = level;
    }

    bool empty() {
      Guard guard(platform_);
      return records_.empty();
    }

    // Records write() can still queue before it drops, and the total.
    std::size_t room() {
      Guard guard(platform_);
      return records_.capacity() - records_.size();
    }

    static constexpr std::size_t capacity() { return Capacity; }

    // Pressed below this much room: an eighth of the queue, at least one
    // record. New records keep some room while held ones spill, and jobs,
    // which stop a quarter short of full (core/schedule/job.hpp), never
    // press the queue by themselves.
    static constexpr std::size_t kPressedRoom =
        Capacity / 8 > 0 ? Capacity / 8 : 1;

    // Return a synchronized copy; the caller owns the result.
    LogCounters counters() {
      Guard guard(platform_);
      return counters_;
    }

    // Reset diagnostic counts only; retain queued records and the level
    // threshold.
    void reset() {
      Guard guard(platform_);
      counters_ = {};
    }

   private:
    static LogRecord View(const Stored& record) {
      return {record.timestamp,
              record.severity,
              record.module,
              record.task,
              {record.text.data(), record.length},
              record.location};
    }

    P& platform_;
    SubscriberList<Subscribers> subscribers_;
    Queue<Stored, Capacity> records_;
    Level minimum_ = Level::info;
    LogCounters counters_{};
#else
   public:
    Logger(P&, SubscriberList<Subscribers>) {}

    Status write(Level, SourceLocation, const FormatArgs&) {
      return Status::ok;
    }

    bool ready() { return false; }

    bool dispatch() { return false; }

    void flush() {}

    void minimum(Level) {}

    bool empty() { return true; }

    // Everything is discarded, so nothing is ever dropped for lack of room.
    std::size_t room() { return std::numeric_limits<std::size_t>::max(); }

    LogCounters counters() { return {}; }

    void reset() {}
#endif
  };

  // Deduce platform/subscriber types; sizes are records and bytes per message
  // (including terminating NUL). The disabled specialization has no storage.
  template <std::size_t Capacity = 32, std::size_t MessageSize = 128,
            typename P, std::size_t Subscribers>
  auto make_logger(P& platform, SubscriberList<Subscribers> subscribers) {
    return Logger<Capacity, MessageSize, Subscribers, P>(platform, subscribers);
  }


}  // namespace tasuki::core
