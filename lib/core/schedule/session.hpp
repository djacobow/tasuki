#pragma once

#include <cstdint>

#include "core/logging/log.hpp"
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

    // The lowest severity of its own output the session shows; only D_ is
    // ever below it (info by default).
    Level level() const { return level_; }

    void level(Level level) { level_ = level; }

   private:
    template <typename, typename, typename, typename, std::size_t, std::size_t>
    friend class Scheduler;

    void* owner_;
    const Operations* operations_;
    Level level_ = Level::info;
    Listing listing_;  // the session's report in progress, if any
  };

  inline bool ReplyTo::expired() const {
    return session != nullptr && session->connection() != connection;
  }


}  // namespace tasuki::core
