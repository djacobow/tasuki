#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

#include "core/platform/platform.hpp"

namespace tasuki::core {


  template <typename Event, typename Modules, typename Logging, typename P,
            std::size_t EventCapacity, std::size_t TimerCapacity>
  class Scheduler;

  // What a job step reports when it returns.
  enum class JobStep {
    done,      // finished: the job is no longer active
    more,      // more to do: run another step on a later background turn
    log_full,  // more to do once the log queue has room again; no turn
               // until then
  };

  // What one step may do now. log_room() is how many records it can log
  // without the queue dropping any (unlimited without a buffering logger),
  // less a quarter of the queue kept free for other logging. Records logged
  // elsewhere meanwhile share that room.
  class JobTurn {
   public:
    static constexpr std::size_t kUnlimited =
        std::numeric_limits<std::size_t>::max();

    explicit constexpr JobTurn(std::size_t log_room) : log_room_(log_room) {}

    std::size_t log_room() const { return log_room_; }

   private:
    std::size_t log_room_;
  };

  // A resumable piece of task-context work that runs one step per spare
  // turn until it reports done: a long listing printed as the log drains,
  // for example. scheduler().start(job) makes it active and returns; the
  // scheduler then gives the active jobs, together, one place in the
  // background rotation (see PROJECT.md "Dispatch ordering"), round robin
  // among them. A step must bound its own work; it runs with interrupts
  // enabled, cannot yield and sees log_room() for its turn.
  //
  // The job, its context and its state belong to whoever starts it (usually
  // a module member); nothing is allocated. It must outlive its activity:
  // until it reports done, is cancelled, or the scheduler stops.
  class Job {
   public:
    using Step = JobStep (*)(void* context, const JobTurn& turn);

    // module/name label the step's log records (as a task's do).
    constexpr Job(void* context, Step step, const char* module,
                  const char* name)
        : context_(context), step_(step), module_(module), name_(name) {}

    // Job::bind<&Owner::Method>(owner, module, name): Method is
    // JobStep (Owner::*)(const JobTurn&).
    template <auto Method, typename Owner>
    static constexpr Job bind(Owner& owner, const char* module,
                              const char* name) {
      return Job(
          &owner,
          [](void* context, const JobTurn& turn) {
            return (static_cast<Owner*>(context)->*Method)(turn);
          },
          module, name);
    }

    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;

    // True from start() until the job reports done, is cancelled or the
    // scheduler stops. Task context.
    bool active() const { return active_; }

    const char* name() const { return name_; }

   private:
    template <typename, typename, typename, typename, std::size_t, std::size_t>
    friend class Scheduler;

    void* context_;
    Step step_;
    const char* module_;
    const char* name_;
    Job* next_ = nullptr;  // the scheduler's queue of linked jobs
    bool linked_ = false;  // in that queue (or being stepped)
    bool active_ = false;  // should run
    bool stepping_ = false;
    bool waiting_log_ = false;      // reported log_full; runnable once room
    std::uint32_t generation_ = 0;  // bumped by each start()
    ReplyTo reply_{};               // the starter's session, for every step
  };


}  // namespace tasuki::core
