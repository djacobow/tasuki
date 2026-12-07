#pragma once

#include <cstddef>
#include <cstdint>

#include "core/foundation/types.hpp"
#include "timer_callback.hpp"

namespace tasuki::core {


  // All modules finish stage1 before any module begins stage2.
  enum class InitStage { stage1, stage2 };
  // Repeat cadence is based on scheduled time, not callback completion.
  enum class Mode { once, repeat };

  // Application timer callbacks run in interrupt context (see TimerCallback).

  enum class CallbackKind {
    outside,
    initialization,
    task,
    event,
    command,
    logging,
    idle,
    job
  };

  // A console port's core object (core/schedule/session.hpp).
  class ConsolePort;

  // Where the current work's replies belong: a console session, named by
  // its console port and the connection it was captured on. Empty outside a
  // session (initialization, tasks, events, interrupts); expired once the
  // port's connection has changed, so a reply can never reach a later
  // connection.
  struct ReplyTo {
    ConsolePort* port = nullptr;
    std::uint32_t connection = 0;

    bool empty() const { return port == nullptr; }

    // Defined with ConsolePort (core/schedule/session.hpp).
    bool expired() const;

    // Whether the port's stream has room for that many lines now (or
    // there is no one to reply to: empty or expired), so a task can write a
    // delayed result whole instead of losing it.
    bool ready(std::size_t lines = 1) const;

    friend bool operator==(const ReplyTo&, const ReplyTo&) = default;
  };

  // Borrowed names used for log attribution; strings must outlive their use.
  // reply: the session the work runs in, if any (docs/design/sessions.md).
  struct Context {
    const char* module = "core";
    const char* task = "init";
    CallbackKind kind = CallbackKind::outside;
    const void* scheduler = nullptr;
    ReplyTo reply{};
  };

  // CRTP defaults and the contract shared by concrete platform adapters.
  // Derived supplies a monotonic now(), nesting enter()/leave() critical
  // sections, interrupt/context queries, and one asynchronous timer with
  // arm()/disarm(). arm(delay, callback, argument) replaces the pending timer;
  // even delay zero invokes the callback later in interrupt context, never
  // inline in arm(). quiesce() cancels and waits for callbacks, and must be
  // called outside an ISR. sequence()/notify() retain work notifications.
  // idle(deadline, sleep, observed) must avoid waiting if a notification
  // occurred after observed was sampled. The platform and any mutex it returns
  // must outlive all their users.
  template <typename Derived>
  class Platform {
    struct NoMutex {
      bool try_lock() { return false; }

      void unlock() {}
    };

   public:
    using Callback = void (*)(void*);

    // Application-facing hardware reset, independent of scheduler lifecycle.
    // Supported targets reset immediately without returning or draining logs.
    // Host/fake defaults leave all state unchanged.
    Status reset() { return Status::unsupported; }

    // A false result forces awake waiting. True still requires every module to
    // agree.
    bool can_sleep() const { return true; }

    // False makes scheduler stop requests successful no-ops while running.
    bool can_stop() const { return true; }

    // nullptr selects critical sections; otherwise provide try_lock()/unlock().
    NoMutex* queue_mutex() { return nullptr; }

   protected:
    ~Platform() = default;
  };

  // Scope-bound critical section. Nesting is delegated to the platform.
  template <typename P>
  class Guard {
   public:
    explicit Guard(P& platform) : platform_(platform) { platform_.enter(); }

    ~Guard() { platform_.leave(); }

    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

   private:
    P& platform_;
  };

  // Temporarily attribute callbacks/logs to a module and restore the prior
  // context.
  template <typename P>
  class ContextGuard {
   public:
    ContextGuard(P& platform, const Context& context)
        : platform_(platform), previous_(platform.context()) {
      platform.context(context);
    }

    ~ContextGuard() { platform_.context(previous_); }

    ContextGuard(const ContextGuard&) = delete;
    ContextGuard& operator=(const ContextGuard&) = delete;

   private:
    P& platform_;
    Context previous_;
  };

  // Saturating deadline addition, reserving kForever for the no-deadline
  // sentinel.
  constexpr Time After(Time now, Time delay) {
    return delay >= kForever - now ? kForever - 1 : now + delay;
  }


}  // namespace tasuki::core
