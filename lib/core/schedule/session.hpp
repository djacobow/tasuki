#pragma once

#include <atomic>
#include <cstdint>

#include "core/logging/log.hpp"
#include "core/logging/log_format.hpp"
#include "core/platform/platform.hpp"
#include "core/schedule/job.hpp"

namespace tasuki::core {


  // How a session write treats a line its stream has no room for now
  // (docs/design/sessions.md).
  enum class Pace : std::uint8_t {
    now,   // a command's reply or best-effort output: dropped and marked
    wait,  // a job's line: refused (Status::full) and nothing marked, so the
           // job can write it again once there is room
  };

  // A console session as the core sees it (docs/design/sessions.md): the
  // command context of one console stream, a fixed object its console owns
  // and outlives every handle to. Output logged in the session (I_ and
  // friends while it is current) goes to its stream alone, written whole,
  // through the operations below. Task context only.
  class Session {
   public:
    struct Operations {
      // The stream's current connection; 0 while nothing is connected.
      std::uint32_t (*connection)(void* owner);
      // Writes the record whole if connection is still the stream's
      // connection: ok; full when it does not fit now (with Pace::now,
      // dropped and marked); disconnected when the connection has changed
      // (discarded and counted).
      Status (*write)(void* owner, const LogRecord& record,
                      std::uint32_t connection, Pace pace);
      // Bytes the record takes on the stream, and bytes one write can take
      // now on connection (0 once it has changed).
      std::size_t (*size)(void* owner, const LogRecord& record);
      std::size_t (*room)(void* owner, std::uint32_t connection);
    };

    // Longest message a session line carries (longer ones are truncated),
    // as the default logger's records.
    static constexpr std::size_t kMessageSize = 128;

    // Most bytes one line takes with any Tasuki formatter: prefix, message,
    // source location and line end. ReplyTo::ready() waits for this much
    // per line.
    static constexpr std::size_t kLineBound = 256;

    Session(void* owner, const Operations* operations)
        : owner_(owner), operations_(operations) {}

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    std::uint32_t connection() const { return operations_->connection(owner_); }

    Status write(const LogRecord& record, std::uint32_t connection,
                 Pace pace) const {
      return operations_->write(owner_, record, connection, pace);
    }

    std::size_t size(const LogRecord& record) const {
      return operations_->size(owner_, record);
    }

    std::size_t room(std::uint32_t connection) const {
      return operations_->room(owner_, connection);
    }

    // The session's log level (info by default): the lowest severity of
    // diagnostic line its stream shows. Of its own output, only D_ is ever
    // hidden, unless the level is debug.
    Level level() const { return level_; }

    void level(Level level) { level_ = level; }

    // How its stream writes lines (IO-015-19); kSessionFormat by default.
    const LogFormatter& formatter() const { return *formatter_; }

    void formatter(const LogFormatter& formatter) { formatter_ = &formatter; }

   private:
    template <typename, typename, typename, typename, std::size_t, std::size_t>
    friend class Scheduler;

    void* owner_;
    const Operations* operations_;
    const LogFormatter* formatter_ = &kSessionFormat;
    Level level_ = Level::info;
    Listing listing_;  // the session's report in progress, if any
  };

  inline bool ReplyTo::expired() const {
    return session != nullptr && session->connection() != connection;
  }

  inline bool ReplyTo::ready(std::size_t lines) const {
    return session == nullptr || expired() ||
           session->room(connection) >= lines * Session::kLineBound;
  }

  // Work a command sets off that reports back later (docs/design/
  // sessions.md, "Reply handles"): the requester's handle and the request's
  // state, so a later command cannot take over an earlier caller's reply.
  // idle -> armed (arm(), task context) -> reporting (fired(), from any
  // context, including the interrupt a timer fires in) -> idle (done()).
  // Report in task context: wait until ready(), then `auto in =
  // scheduler().enter(request.reply());` and log the result.
  class ReplyRequest {
   public:
    enum class State : std::uint8_t { idle, armed, reporting };

    State state() const { return state_.load(std::memory_order_acquire); }

    bool idle() const { return state() == State::idle; }

    bool armed() const { return state() == State::armed; }

    bool reporting() const { return state() == State::reporting; }

    const ReplyTo& reply() const { return reply_; }

    // Whether reply is the requester this request already answers.
    bool same(const ReplyTo& reply) const { return reply == reply_; }

    // Accept a request from reply's requester (empty outside a session).
    void arm(const ReplyTo& reply) {
      reply_ = reply;
      state_.store(State::armed, std::memory_order_release);
    }

    // The work finished: its report is due.
    void fired() {
      auto expected = State::armed;
      state_.compare_exchange_strong(expected, State::reporting,
                                     std::memory_order_acq_rel);
    }

    // The result has been reported (or the request abandoned).
    void done() {
      reply_ = {};
      state_.store(State::idle, std::memory_order_release);
    }

    // Room for that many result lines on the requester's stream, or no one
    // left to tell (empty or expired): report now.
    bool ready(std::size_t lines = 1) const { return reply_.ready(lines); }

   private:
    std::atomic<State> state_{State::idle};
    ReplyTo reply_{};
  };


}  // namespace tasuki::core
