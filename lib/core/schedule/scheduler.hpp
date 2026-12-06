#pragma once

#include <algorithm>
#include <array>
#include <cstring>
#include <type_traits>
#include <utility>

#include "core/logging/log_format.hpp"
#include "core/queue/queue.hpp"
#include "core/schedule/module.hpp"
#include "core/state_machine/state_machine.hpp"
#include "progress.h"

namespace tasuki::core {


  // Completed task iterations since reset, in microseconds; min/max/average
  // are zero before the first completion. Wait runs from eligibility (the due
  // time) to the actual start, so for a normal task it is its lateness. Only
  // normal tasks count late starts. Name pointers are borrowed from the
  // registered module/task descriptors.
  struct TaskStatistics {
    const char* module = "";
    const char* task = "";
    std::uint64_t executions = 0;
    std::uint64_t late_starts = 0;
    Time min_duration = 0;
    Time max_duration = 0;
    Time total_duration = 0;
    // Elapsed duration includes nested tasks. Self time excludes them but still
    // includes interrupt time and any busy waiting in this callback.
    Time total_self_duration = 0;
    Time total_nested_duration = 0;

    Time total_wait = 0;
    Time max_wait = 0;
    // Absolute timestamps. kForever marks no start or no pending deadline.
    Time last_start = kForever;
    Time next_eligible = kForever;
    TaskClass task_class = TaskClass::normal;
    bool scheduled = false;
    bool executing = false;

    double average() const {
      return executions ? static_cast<double>(total_duration) /
                              static_cast<double>(executions)
                        : 0;
    }
  };

  // Copyable diagnostic snapshot; task entries remain in registration order.
  template <std::size_t Tasks>
  struct Statistics {
    std::array<TaskStatistics, Tasks> tasks;
    std::uint64_t event_overflows = 0;
    std::uint64_t timer_overflows = 0;
    std::uint64_t invalid_yields = 0;
    std::uint64_t yield_depth_errors = 0;
    Time now = 0;
  };

  // First initialization failure. module==nullptr denotes registration
  // validation (stage is then irrelevant). Names are borrowed. Available even
  // without logging, and retained after subsequent init/run attempts.
  struct InitializationFailure {
    Status status = Status::ok;
    const char* module = nullptr;
    InitStage stage = InitStage::stage1;
  };

  // Fixed-storage cooperative scheduler. Prefer make_scheduler() for deduction.
  // Event is the application's payload variant. ModuleList determines
  // module/task capacity. Logging is an optional borrowed service; the
  // scheduler owns no log buffers. Platform, modules, logger and name strings
  // must outlive this object. At least one module is required; task arrays may
  // be empty. One thread owns init()/run()/destruction; these are never ISR
  // entry points.
  template <typename Event, typename Modules, typename Logging, typename P,
            std::size_t EventCapacity = 32, std::size_t TimerCapacity = 16>
  class Scheduler;

  template <typename Event, typename P, typename... Modules, typename Logging,
            std::size_t EventCapacity, std::size_t TimerCapacity>
  class Scheduler<Event, ModuleList<Modules...>, Logging, P, EventCapacity,
                  TimerCapacity>
      final : public SchedulerInterface<Event> {
    static constexpr bool kHasLogging = !std::is_same_v<Logging, NoLogging>;
    static constexpr std::size_t kTasks =
        (std::tuple_size_v<decltype(Modules::tasks())> + ... + 0);
    static_assert(sizeof...(Modules) > 0);
    enum class State {
      fresh,
      initializing,
      ready,
      running,
      stopping,
      stopped,
      failed
    };

    // Lifecycle transitions run under the existing platform guard. Each tick
    // is a lifecycle request, not a task-dispatch iteration.
    class Lifecycle
        : public StateMachine<Lifecycle, State, State::fresh,
                              static_cast<std::size_t>(State::failed) + 1> {
      friend class StateMachine<Lifecycle, State, State::fresh,
                                static_cast<std::size_t>(State::failed) + 1>;

     public:
      enum class Request { initialize, ready, fail, run, stop, stopped };

     private:
      void Step(State cs, State& ns, Request request) {
        switch (cs) {
          case State::fresh:
            if (request == Request::initialize) {
              ns = State::initializing;
            }
            break;
          case State::initializing:
            if (request == Request::ready) {
              ns = State::ready;
            } else if (request == Request::fail) {
              ns = State::failed;
            }
            break;
          case State::ready:
            if (request == Request::run) {
              ns = State::running;
            }
            break;
          case State::running:
            if (request == Request::stop) {
              ns = State::stopping;
            }
            break;
          case State::stopping:
            if (request == Request::stopped) {
              ns = State::stopped;
            }
            break;
          case State::stopped:
          case State::failed:
            break;
        }
      }
    };

    struct Registration {
      void* object = nullptr;
      // Type default until init() reads the instance name.
      const char* name = "";
      const char* (*instance_name)(const void*) = nullptr;
      void (*bind)(void*, SchedulerInterface<Event>&) = nullptr;
      Status (*init)(void*, InitStage) = nullptr;
      void (*event)(void*, const Event&) = nullptr;
      bool (*sleep)(void*) = nullptr;
    };

    struct Task {
      void* module = nullptr;
      const char* module_name = "";
      void* object = nullptr;
      void (*invoke)(void*, std::size_t) = nullptr;
      std::size_t index = 0;
      const char* name = "";
      bool active = false;
      bool executing = false;
      TaskClass task_class = TaskClass::normal;
      Time last_start = kForever;
      Mode mode = Mode::once;
      Time interval = 0;
      Time due = 0;
      Time default_period = 0;
      bool explicitly_scheduled = false;
      Time first_due = 0;
      std::uint64_t completed = 0;
      std::uint64_t generation = 0;
    };

    struct EventRecord {
      Event value{};
      void* sender{};
      Time due{};
    };

    struct Timer {
      bool active = false;
      Time due = 0;
      TimerCallback callback = nullptr;
    };

   public:
    using SchedulerInterface<Event>::timer;
    using SchedulerInterface<Event>::post;
    using SchedulerInterface<Event>::cancel_timer;

    // Store references and static descriptors only; binding and callbacks wait
    // for init(), after all application objects have been constructed.
    Scheduler(P& platform, ModuleList<Modules...> modules, Logging logging = {},
              std::size_t yield_depth = 4)
        : platform_(platform), logging_(logging), yield_limit_(yield_depth) {
      this->bind(*this);
      std::apply([&](auto*... module) { (Register(module), ...); },
                 modules.items);
    }

    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;

    // Quiesce platform callbacks before releasing scheduler-owned storage.
    ~Scheduler() { platform_.quiesce(); }

    // Validate registration, then run stage1 for every module followed by
    // stage2. First failure is terminal: discard queued tasks/events and flush
    // logs. Successful initialization is never repeated; later calls report an
    // error.
    [[nodiscard]] Status init() {
      {
        Guard guard(platform_);
        if (lifecycle_.state() == State::failed) {
          return failure_;
        }
        if (lifecycle_.state() != State::fresh) {
          return Status::already_initialized;
        }
        (void)lifecycle_.tick(Lifecycle::Request::initialize);
      }
      Status status = Validate();
      if (status == Status::ok) {
        for (const auto& module : modules_) {
          module.bind(module.object, *this);
        }
        {
          Guard guard(platform_);
          for (auto& task : tasks_) {
            if (task.default_period && !task.explicitly_scheduled) {
              task.active = true;
              task.mode = Mode::repeat;
              task.interval = task.due = task.default_period;
            }
          }
        }
        for (auto stage : {InitStage::stage1, InitStage::stage2}) {
          for (const auto& module : modules_) {
            ContextGuard context(
                platform_,
                {module.name, "init", CallbackKind::initialization, this});
            status = module.init(module.object, stage);
            if (status != Status::ok) {
              Guard guard(platform_);
              initialization_failure_ = {status, module.name, stage};
              break;
            }
          }
          if (status != Status::ok) {
            break;
          }
        }
      }
      {
        Guard guard(platform_);
        if (status == Status::ok) {
          (void)lifecycle_.tick(Lifecycle::Request::ready);
        } else {
          (void)lifecycle_.tick(Lifecycle::Request::fail);
          failure_ = status;
          initialization_failure_.status = status;
          for (auto& task : tasks_) {
            task.active = false;
          }
          event_count_ = 0;
          DropJobs();
        }
      }
      if constexpr (kHasLogging) {
        if (status != Status::ok) {
          const auto failure = initialization_failure();
          // Subscriber delivery remains outside scheduler locks. Failed
          // transports may not deliver this; the snapshot is always retained.
          this->log(Level::error, "Initialization failed: {} ({}, stage {})",
                    enum_name(status),
                    failure.module ? failure.module : "registration",
                    failure.module
                        ? (failure.stage == InitStage::stage1 ? 1u : 2u)
                        : 0u);
          logging_.flush();
        }
      }
      return status;
    }

    [[nodiscard]] InitializationFailure initialization_failure() {
      Guard guard(platform_);
      return initialization_failure_;
    }

    // Single-use dispatch loop; initialize automatically when still fresh.
    // Due tasks/events run earliest-first, with unspecified tie order.
    // Normal repeats retain overdue iterations. In spare time, dispatch one
    // background task or log record, rotating among eligible sources. Idle
    // considers both task and timer deadlines and sleeps only when every module
    // permits it. A supported stop waits for active callbacks, discards work,
    // then flushes logs.
    [[nodiscard]] Status run() {
      bool initialize = false;
      {
        Guard guard(platform_);
        if (used_) {
          return Status::already_run;
        }
        used_ = true;
        if (lifecycle_.state() == State::failed) {
          return failure_;
        }
        if (lifecycle_.state() != State::fresh &&
            lifecycle_.state() != State::ready) {
          return Status::busy;
        }
        initialize = lifecycle_.state() == State::fresh;
      }
      if (initialize) {
        Status status = init();
        if (status != Status::ok) {
          return status;
        }
      }
      {
        Guard guard(platform_);
        (void)lifecycle_.tick(Lifecycle::Request::run);
        Time start = platform_.now();
        for (auto& task : tasks_) {
          if (task.active) {
            task.due = After(start, task.interval);
            task.first_due = task.due;
          }
        }
      }
      while (true) {
        auto observed = platform_.sequence();
        std::size_t task_index = kTasks;
        EventRecord event;
        bool has_event = false;
        [[maybe_unused]] bool deliver_log = false;
        Job* job = nullptr;
        // Subscriber ready checks run here, outside the guard. Only this loop
        // removes records and room only grows meanwhile, so a true answer
        // still holds when the record is delivered below. They format the
        // oldest record, so they run only when the logger could take this
        // turn: with a task or event due, that runs instead (and this pass
        // does not idle), and checking every pass would slow every task while
        // a record is held, keeping tasks due and the logger from its turn.
        bool log_ready = false;
        [[maybe_unused]] bool log_held = false;
        if constexpr (kHasLogging) {
          if (!ForegroundDue()) {
            log_ready = logging_.ready();
            log_held = !log_ready && !logging_.empty();
          }
        }
        Time scheduled = 0;
        std::uint64_t generation = 0;
        {
          Guard guard(platform_);
          if (stop_requested_) {
            break;
          }
          Time now = platform_.now();
          Time earliest = kForever;
          for (std::size_t index = 0; index < kTasks; ++index) {
            if (tasks_[index].task_class == TaskClass::normal &&
                tasks_[index].active && tasks_[index].due <= now &&
                tasks_[index].due < earliest) {
              earliest = tasks_[index].due;
              task_index = index;
            }
          }
          std::size_t event_index = event_count_;
          for (std::size_t index = 0; index < event_count_; ++index) {
            if (events_[index].due <= now && events_[index].due < earliest) {
              earliest = events_[index].due;
              event_index = index;
            }
          }
          if (event_index < event_count_) {
            event = events_[event_index];
            events_[event_index] = events_[--event_count_];
            has_event = true;
            task_index = kTasks;
          } else {
            if (task_index == kTasks) {
              task_index = SelectBackground(now, log_ready);
              deliver_log = task_index == kTasks;
              if (task_index == kJobSlot) {
                job = TakeJob();
              }
            }
            if (task_index < kTasks) {
              TakeTask(task_index, scheduled, generation);
            }
          }
        }
        if (has_event) {
          for (const auto& module : modules_) {
            if (module.object == event.sender) {
              continue;
            }
            ContextGuard context(platform_, {module.name, "on_event",
                                             CallbackKind::event, this});
            module.event(module.object, event.value);
          }
          continue;
        }
        if (task_index < kTasks) {
          RunTask(task_index, scheduled, generation);
          continue;
        }
        if (job) {
          StepJob(*job);
          continue;
        }
        if constexpr (kHasLogging) {
          if (deliver_log) {
            (void)logging_.dispatch();  // Selected because a record is ready.
            continue;
          }
        }
        bool sleep = platform_.can_sleep();
        for (const auto& module : modules_) {
          ContextGuard context(
              platform_, {module.name, "can_sleep", CallbackKind::idle, this});
          if (!module.sleep(module.object)) {
            sleep = false;
          }
        }
        Time deadline = kForever;
        {
          Guard guard(platform_);
          if (stop_requested_) {
            continue;
          }
          // A record queued since this pass began prevents sleep. Records
          // held for a full port wait like any other work instead: the
          // port's transfer completion notifies the platform, so idle()
          // returns as soon as room appears.
          if constexpr (kHasLogging) {
            if (!log_held && !logging_.empty()) {
              continue;
            }
          }
          for (const auto& task : tasks_) {
            if (task.active && task.due < deadline) {
              deadline = task.due;
            }
          }
          timers_[TimerCapacity] = {deadline != kForever, deadline, nullptr};
          for (const auto& timer : timers_) {
            if (timer.active && timer.due < deadline) {
              deadline = timer.due;
            }
          }
          Rearm();
        }
        platform_.idle(deadline, sleep, observed);
      }
      {
        Guard guard(platform_);
        (void)lifecycle_.tick(Lifecycle::Request::stop);
        for (auto& timer : timers_) {
          timer.active = false;
        }
        platform_.disarm();
        for (auto& task : tasks_) {
          task.active = false;
        }
        event_count_ = 0;
        DropJobs();
      }
      platform_.quiesce();
      if constexpr (kHasLogging) {
        logging_.flush();
      }
      {
        Guard guard(platform_);
        (void)lifecycle_.tick(Lifecycle::Request::stopped);
      }
      return Status::ok;
    }

    // Nested dispatch on the same C++ stack. Context identity is per execution
    // thread on host/fake; hardware also rejects every exception/ISR context.
    Status yield() {
      std::size_t selected = kTasks;
      Time scheduled = 0;
      std::uint64_t generation = 0;
      {
        Guard guard(platform_);
        const auto context = platform_.context();
        if (platform_.in_interrupt() || context.kind != CallbackKind::task ||
            context.scheduler != this) {
          ++statistics_.invalid_yields;
          return Status::invalid_context;
        }
        if (stop_requested_ || lifecycle_.state() != State::running) {
          return Status::not_running;
        }
        const auto now = platform_.now();
        Time earliest = kForever;
        for (std::size_t i = 0; i < kTasks; ++i) {
          const auto& task = tasks_[i];
          if (task.task_class == TaskClass::normal && task.active &&
              !task.executing && task.due <= now && task.due < earliest) {
            earliest = task.due;
            selected = i;
          }
        }
        if (selected == kTasks) {
          return Status::empty;
        }
        if (task_depth_ >= yield_limit_) {
          ++statistics_.yield_depth_errors;
          return Status::depth_limit;
        }
        TakeTask(selected, scheduled, generation);
      }
      RunTask(selected, scheduled, generation);
      return Status::ok;
    }

    // ISR-safe cooperative request; does not interrupt the current callback or
    // partially delivered broadcast. Platforms may make this a successful
    // no-op.
    Status stop() {
      Guard guard(platform_);
      if (lifecycle_.state() != State::running) {
        return Status::not_running;
      }
      if (platform_.can_stop()) {
        stop_requested_ = true;
        platform_.notify();
      }
      return Status::ok;
    }

    // Queue a timestamped broadcast. sender, if supplied, must be registered
    // and is excluded from reception. Queue overflow increments
    // event_overflows.
    Status post(const Event& value, void* sender = nullptr) {
      Guard guard(platform_);
      if (!AcceptsWork()) {
        return Status::not_running;
      }
      if (value.valueless_by_exception()) {
        return Status::invalid_argument;
      }
      if (sender && !Contains(sender)) {
        return Status::not_found;
      }
      if (event_count_ == EventCapacity) {
        ++statistics_.event_overflows;
        return Status::full;
      }
      events_[event_count_++] = {value, sender, platform_.now()};
      platform_.notify();
      return Status::ok;
    }

    // ISR-safe cancellation of a pending callback, identified by function
    // pointer.
    Status cancel_timer(const TimerCallback& callback) {
      Guard guard(platform_);
      if (lifecycle_.state() != State::running) {
        return Status::not_running;
      }
      for (std::size_t index = 0; index < TimerCapacity; ++index) {
        if (timers_[index].active && timers_[index].callback == callback) {
          timers_[index].active = false;
          Rearm();
          platform_.notify();
          return Status::ok;
        }
      }
      return Status::not_found;
    }

    // Synchronized copy, available in every lifecycle state, including from
    // ISRs. Callers own the values, but module/task name strings remain
    // borrowed.
    Statistics<kTasks> snapshot() {
      Guard guard(platform_);
      auto result = statistics_;
      result.now = platform_.now();
      for (std::size_t i = 0; i < kTasks; ++i) {
        const auto& task = tasks_[i];
        auto& status = result.tasks[i];
        status.task_class = task.task_class;
        status.executing = task.executing;
        status.scheduled = task.active;
        status.last_start = task.last_start;
        if (task.active && lifecycle_.state() == State::running) {
          status.next_eligible = task.due;
        }
      }
      return result;
    }

    // Health snapshots do not share counters with reset_statistics(). The
    // currently executing callback is not complete yet; callers allow an
    // explicit completion grace instead of counting it early.
    Progress<kTasks> progress() {
      Guard guard(platform_);
      Progress<kTasks> result;
      result.running = lifecycle_.state() == State::running;
      result.now = platform_.now();
      for (std::size_t i = 0; i < kTasks; ++i) {
        const auto& task = tasks_[i];
        result.tasks[i] = {task.module_name,
                           task.name,
                           task.active && task.mode == Mode::repeat,
                           task.first_due,
                           task.interval,
                           task.completed,
                           task.generation,
                           task.task_class};
      }
      return result;
    }

    // Reset timing/counters while retaining names, pending work, buffered logs
    // and the logger's own counters (logger.reset() clears those). An
    // in-progress task records its whole iteration when it subsequently
    // finishes.
    void reset_statistics() {
      Guard guard(platform_);
      statistics_ = {};
      for (std::size_t index = 0; index < kTasks; ++index) {
        statistics_.tasks[index].module = tasks_[index].module_name;
        statistics_.tasks[index].task = tasks_[index].name;
      }
    }

    // Queue an info-level snapshot table; it may be filtered, truncated or
    // dropped.
    void log_statistics() {
#if TASUKI_LOGGING
      auto stats = snapshot();
      this->log(Level::info,
                "Module/task | calls late | wait max avg | duration min max "
                "avg | self-total nested-total (us)");
      for (const auto& task : stats.tasks) {
        this->log(Level::info, "{}/{}{} | {} {} | {} {} | {} {} {} | {} {}",
                  task.module, task.task,
                  task.task_class == TaskClass::background ? " (bg)" : "",
                  task.executions, task.late_starts, task.max_wait,
                  LogAverage(task.total_wait, task.executions),
                  task.min_duration, task.max_duration,
                  LogAverage(task.total_duration, task.executions),
                  task.total_self_duration, task.total_nested_duration);
      }
      if constexpr (requires { logging_.counters(); }) {
        const auto logs = logging_.counters();
        this->log(Level::info,
                  "Logs (bg, since logger reset): delivered {} wait max {} us "
                  "delivery total {} us dropped {}",
                  logs.delivered, logs.max_wait, logs.total_delivery,
                  logs.dropped);
      }
      this->log(Level::info,
                "Overflow events={} timers={}; yield context={} depth={}",
                stats.event_overflows, stats.timer_overflows,
                stats.invalid_yields, stats.yield_depth_errors);
#endif
    }

   private:
    friend class SchedulerInterface<Event>;

    // Multiplex a positive-delay callback over the one platform timer. Reached
    // only through SchedulerInterface::timer after chrono conversion. Safe from
    // interrupts, but rejected before run(). Replacing a callback needs no new
    // slot; a new callback at capacity fails and increments timer_overflows.
    Status TimerSlot(Time delay, const TimerCallback& callback) {
      Guard guard(platform_);
      if (lifecycle_.state() != State::running) {
        return Status::not_running;
      }
      if (!delay || !callback) {
        return Status::invalid_argument;
      }
      std::size_t slot = TimerCapacity;
      for (std::size_t index = 0; index < TimerCapacity; ++index) {
        if (timers_[index].active && timers_[index].callback == callback) {
          slot = index;
          break;
        }
        if (!timers_[index].active) {
          slot = index;
        }
      }
      if (slot == TimerCapacity) {
        ++statistics_.timer_overflows;
        return Status::full;
      }
      timers_[slot] = {true, After(platform_.now(), delay), callback};
      Rearm();
      platform_.notify();
      return Status::ok;
    }

    struct Frame {
      Time nested = 0;
    };

    // Whether a normal task or an event is due, so this pass runs it rather
    // than a background turn. Takes the guard.
    bool ForegroundDue() {
      Guard guard(platform_);
      const Time now = platform_.now();
      for (std::size_t index = 0; index < kTasks; ++index) {
        if (tasks_[index].task_class == TaskClass::normal &&
            tasks_[index].active && tasks_[index].due <= now) {
          return true;
        }
      }
      for (std::size_t index = 0; index < event_count_; ++index) {
        if (events_[index].due <= now) {
          return true;
        }
      }
      return false;
    }

    // Caller holds the guard. Slot kTasks represents the logger, eligible when
    // its oldest record is ready for every subscriber, and kJobSlot the active
    // jobs together; kJobSlot + 1 means idle. Resume the scan after the last
    // source that took a turn.
    std::size_t SelectBackground(Time now, bool log_ready) {
      constexpr std::size_t slots = kJobSlot + 1;
      auto index = next_background_;
      for (std::size_t visited = 0; visited < slots; ++visited) {
        const auto next = index == kJobSlot ? 0 : index + 1;
        if (index == kJobSlot) {
          if (JobEligible()) {
            next_background_ = next;
            return index;
          }
        } else if (index < kTasks) {
          const auto& task = tasks_[index];
          if (task.task_class == TaskClass::background && task.active &&
              task.due <= now) {
            next_background_ = next;
            return index;
          }
        } else if (log_ready) {
          next_background_ = next;
          return index;
        }
        index = next;
      }
      return slots;
    }

    // Jobs (core/schedule/job.hpp). A singly linked FIFO of the jobs started
    // and not yet unlinked; a stepped job is taken off the front and, still
    // active, goes back on the end, so active jobs take turns. Cancelled and
    // finished jobs are unlinked lazily. Task context only; the guard keeps
    // snapshots and interrupts' notify() consistent.
    static constexpr std::size_t kJobSlot = kTasks + 1;

    // A job waiting for room runs again once the line it was refused fits
    // its session's stream (or, outside a session, the log queue has room).
    // A job whose session's connection has changed is taken, to be dropped.
    bool Runnable(const Job& job) {
      if (!job.active_) {
        return false;
      }
      if (job.reply_.empty()) {
        return !job.waiting_log_ || LogRoom() > 0;
      }
      return !job.waiting_log_ || job.reply_.expired() ||
             job.reply_.session->room(job.reply_.connection) >= job.needed_;
    }

    // Caller holds the guard.
    bool JobEligible() {
      for (auto* job = jobs_head_; job; job = job->next_) {
        if (Runnable(*job)) {
          return true;
        }
      }
      return false;
    }

    // Caller holds the guard: unlink and return the first runnable job,
    // dropping inactive ones it passes.
    Job* TakeJob() {
      Job* previous = nullptr;
      for (auto* job = jobs_head_; job;) {
        auto* next = job->next_;
        if (!job->active_ || Runnable(*job)) {
          (previous ? previous->next_ : jobs_head_) = next;
          if (jobs_tail_ == job) {
            jobs_tail_ = previous;
          }
          job->next_ = nullptr;
          if (job->active_) {
            job->stepping_ = true;  // stays linked_ while it steps
            return job;
          }
          job->linked_ = false;
        } else {
          previous = job;
        }
        job = next;
      }
      return nullptr;
    }

    // Caller holds the guard.
    void AppendJob(Job& job) {
      job.next_ = nullptr;
      (jobs_tail_ ? jobs_tail_->next_ : jobs_head_) = &job;
      jobs_tail_ = &job;
      job.linked_ = true;
    }

    // A job started in a session ends, without another step, once that
    // session's connection changes: nothing reaches the new connection.
    void StepJob(Job& job) {
      std::uint32_t generation;
      {
        Guard guard(platform_);
        generation = job.generation_;
      }
      const bool expired = job.reply_.expired();
      const JobTurn turn(job.reply_.empty() ? LogRoom() : JobTurn::kUnlimited);
      JobStep result = JobStep::done;
      if (!expired) {
        ContextGuard context(platform_, {job.module_, job.name_,
                                         CallbackKind::job, this, job.reply_});
        auto* outer = stepping_;
        stepping_ = &job;
        job.needed_ = 0;
        result = job.step_(job.context_, turn);
        stepping_ = outer;
      }
      Guard guard(platform_);
      job.stepping_ = false;
      if (job.generation_ == generation) {
        // Not cancelled and restarted meanwhile: the step's answer stands.
        if (result == JobStep::done) {
          job.active_ = false;
        }
        job.waiting_log_ = job.active_ && result == JobStep::log_full;
      }
      if (job.active_ && !stop_requested_) {
        AppendJob(job);
      } else {
        job.active_ = false;
        job.linked_ = false;
      }
    }

    // Caller holds the guard: stop and initialization failure discard jobs.
    void DropJobs() {
      for (auto* job = jobs_head_; job;) {
        auto* next = job->next_;
        job->next_ = nullptr;
        job->active_ = job->linked_ = job->waiting_log_ = false;
        job = next;
      }
      jobs_head_ = jobs_tail_ = nullptr;
    }

    // What a job step may log: the queue's free records less a quarter of
    // its capacity, kept for everyone else (a command's reply while a
    // listing prints).
    std::size_t LogRoom() {
      if constexpr (kHasLogging) {
        const auto room = logging_.room();
        const auto reserve = logging_.capacity() / 4;
        return room > reserve ? room - reserve : 0;
      } else {
        return JobTurn::kUnlimited;
      }
    }

   public:
    // SchedulerInterface::list(): the current session's listing, or the
    // scheduler's own outside a session.
    Status StartListing(void* owner, Listing::Report report,
                        std::uint32_t argument) {
      if (platform_.in_interrupt()) {
        return Status::invalid_context;
      }
      const auto context = platform_.context();
      Listing& listing =
          context.reply.empty() ? listing_ : context.reply.session->listing_;
      if (listing.active()) {
        return Status::busy;
      }
      listing.owner_ = owner;
      listing.report_ = report;
      listing.argument_ = argument;
      listing.delivered_ = 0;
      listing.job_.module_ = context.module;
      listing.job_.name_ = context.task;
      return StartJob(listing.job_);
    }

    // SchedulerInterface::start(Job&) and cancel(Job&).
    Status StartJob(Job& job) {
      if (platform_.in_interrupt()) {
        return Status::invalid_context;
      }
      Guard guard(platform_);
      if (!AcceptsWork() || stop_requested_) {
        return Status::not_running;
      }
      if (job.active_) {
        return Status::busy;
      }
      job.active_ = true;
      job.waiting_log_ = false;
      job.reply_ = CurrentReply();  // steps run in the starter's session
      ++job.generation_;
      if (!job.linked_) {
        AppendJob(job);
      }
      platform_.notify();
      return Status::ok;
    }

    Status CancelJob(Job& job) {
      if (platform_.in_interrupt()) {
        return Status::invalid_context;
      }
      Guard guard(platform_);
      if (!job.active_) {
        return Status::not_found;
      }
      job.active_ = false;
      ++job.generation_;
      return Status::ok;
    }

   private:
    // Caller holds the platform guard. Rescheduling/cancellation during the
    // callback wins through the existing generation mechanism.
    void TakeTask(std::size_t index, Time& scheduled,
                  std::uint64_t& generation) {
      auto& task = tasks_[index];
      scheduled = task.due;
      generation = task.generation;
      task.executing = true;
      if (task.mode == Mode::once) {
        task.active = false;
      } else if (task.task_class == TaskClass::normal) {
        task.due = After(task.due, task.interval);
      }
    }

    void RunTask(std::size_t index, Time scheduled, std::uint64_t generation) {
      auto& task = tasks_[index];
      Frame frame;
      auto* parent = frame_;
      frame_ = &frame;
      ++task_depth_;
      Time start;
      {
        Guard guard(platform_);
        task.last_start = start = platform_.now();
        if (task.task_class == TaskClass::background &&
            task.mode == Mode::repeat && task.generation == generation) {
          task.due = After(start, task.interval);
        }
      }
      {
        ContextGuard context(
            platform_, {task.module_name, task.name, CallbackKind::task, this});
        task.invoke(task.object, task.index);
      }
      const Time duration = platform_.now() - start;
      --task_depth_;
      frame_ = parent;
      if (parent) {
        parent->nested += duration;
      }
      Guard guard(platform_);
      task.executing = false;
      auto& stats = statistics_.tasks[index];
      if (task.generation == generation) {
        ++task.completed;
      }
      if (!stats.executions || duration < stats.min_duration) {
        stats.min_duration = duration;
      }
      if (duration > stats.max_duration) {
        stats.max_duration = duration;
      }
      ++stats.executions;
      stats.total_duration += duration;
      stats.total_self_duration += duration - frame.nested;
      stats.total_nested_duration += frame.nested;
      const auto wait = start - scheduled;
      stats.total_wait += wait;
      stats.max_wait = std::max(stats.max_wait, wait);
      if (task.task_class == TaskClass::normal && wait) {
        ++stats.late_starts;
      }
    }

    bool AcceptsWork() const {
      return lifecycle_.state() == State::fresh ||
             lifecycle_.state() == State::initializing ||
             lifecycle_.state() == State::ready ||
             lifecycle_.state() == State::running;
    }

    bool Contains(void* module) const {
      for (const auto& entry : modules_) {
        if (entry.object == module) {
          return true;
        }
      }
      return false;
    }

    template <typename M>
      requires ModuleFor<M, Event>
    void Register(M* module) {
      if (!module) {
        registration_error_ = true;
        return;
      }
      modules_[module_count_++] = {
          module,
          M::name(),
          [](const void* self) {
            return static_cast<const M*>(self)->module_name();
          },
          [](void* self, SchedulerInterface<Event>& scheduler) {
            static_cast<M*>(self)->bind(scheduler);
          },
          [](void* self, InitStage stage) {
            return static_cast<M*>(self)->initialize(stage);
          },
          [](void* self, const Event& event) {
            static_cast<M*>(self)->receive(event);
          },
          [](void* self) { return static_cast<M*>(self)->permits_sleep(); }};
      constexpr auto descriptors = M::tasks();
      for (std::size_t index = 0; index < descriptors.size(); ++index) {
        tasks_[task_count_] = {
            module,
            M::name(),
            module,
            [](void* object, std::size_t slot) {
              constexpr auto tasks = M::tasks();
              (static_cast<M*>(object)->*tasks[slot].callback)();
            },
            index,
            descriptors[index].name};
        tasks_[task_count_].task_class = descriptors[index].task_class;
        tasks_[task_count_].default_period = descriptors[index].period;
        statistics_.tasks[task_count_++] = {M::name(), descriptors[index].name};
        if (!descriptors[index].callback ||
            descriptors[index].period == kForever) {
          registration_error_ = true;
        }
        for (std::size_t previous = 0; previous < index; ++previous) {
          if (descriptors[previous].callback == descriptors[index].callback) {
            registration_error_ = true;
          }
        }
      }
    }

    Status Validate() {
      if constexpr (kHasLogging) {
        if (!logging_.uses_platform(platform_)) {
          return Status::invalid_argument;
        }
      }
      if (registration_error_) {
        return Status::invalid_argument;
      }
      // All modules are constructed by init(); only now read instance names.
      Guard guard(platform_);
      for (std::size_t index = 0; index < module_count_; ++index) {
        auto& module = modules_[index];
        module.name = module.instance_name(module.object);
        if (!module.name || !*module.name) {
          return Status::invalid_argument;
        }
        for (std::size_t previous = 0; previous < index; ++previous) {
          if (EqualName(module.name, modules_[previous].name)) {
            return Status::duplicate_name;
          }
        }
      }
      for (std::size_t index = 0; index < kTasks; ++index) {
        for (const auto& module : modules_) {
          if (module.object == tasks_[index].module) {
            tasks_[index].module_name = module.name;
            statistics_.tasks[index].module = module.name;
          }
        }
      }
      for (std::size_t index = 0; index < kTasks; ++index) {
        if (!tasks_[index].name || !*tasks_[index].name) {
          return Status::invalid_argument;
        }
        for (std::size_t previous = 0; previous < index; ++previous) {
          if (tasks_[index].module == tasks_[previous].module &&
              std::strcmp(tasks_[index].name, tasks_[previous].name) == 0) {
            return Status::duplicate_name;
          }
        }
      }
      return Status::ok;
    }

    Status ScheduleSlot(void* module, std::size_t index, Time delay,
                        Mode mode) {
      Guard guard(platform_);
      if (!AcceptsWork()) {
        return Status::not_running;
      }
      if (mode == Mode::repeat && !delay) {
        return Status::invalid_argument;
      }
      for (auto& task : tasks_) {
        if (task.module == module && task.index == index) {
          task.active = true;
          task.explicitly_scheduled = true;
          task.interval = delay;
          task.mode = mode;
          task.due = lifecycle_.state() == State::running
                         ? After(platform_.now(), delay)
                         : delay;
          task.first_due = task.due;
          task.completed = 0;
          ++task.generation;
          platform_.notify();
          return Status::ok;
        }
      }
      return Status::not_found;
    }

    Status CancelSlot(void* module, std::size_t index) {
      if (platform_.in_interrupt()) {
        return Status::invalid_argument;
      }
      Guard guard(platform_);
      if (!AcceptsWork()) {
        return Status::not_running;
      }
      for (auto& task : tasks_) {
        if (task.module == module && task.index == index) {
          if (!task.active) {
            return Status::not_found;
          }
          task.active = false;
          task.explicitly_scheduled = true;
          ++task.generation;
          platform_.notify();
          return Status::ok;
        }
      }
      return Status::not_found;
    }

    Status Invoke(Context context, Status (*callback)(void*), void* argument) {
      if (platform_.in_interrupt()) {
        return Status::invalid_argument;
      }
      {
        Guard guard(platform_);
        if (lifecycle_.state() != State::running) {
          return Status::not_running;
        }
      }
      context.kind = CallbackKind::command;
      context.scheduler = this;
      context.reply = CurrentReply();  // a command keeps its line's session
      ContextGuard guard(platform_, context);
      return callback(argument);
    }

    // SchedulerInterface::reply_to() and enter().
    ReplyTo CurrentReply() const {
      return platform_.in_interrupt() ? ReplyTo{} : platform_.context().reply;
    }

    void Reply(const ReplyTo& reply) {
      if (platform_.in_interrupt()) {
        return;
      }
      auto context = platform_.context();
      context.reply = reply;
      platform_.context(context);
    }

    // Routes a log call by where it runs (core/logging/log.hpp): the
    // current session's stream, or the diagnostic log. A job's line that
    // does not fit is refused (full) rather than dropped, so the job can
    // log it again; a listing's step skips the lines earlier steps
    // delivered and stops at the first refused one (core::Listing).
    Status LogArgs(Audience audience, Level level, SourceLocation location,
                   const FormatArgs& message) {
      if (platform_.in_interrupt()) {
        return logging_.write(level, location, message);
      }
      const auto context = platform_.context();
      Job* job = context.kind == CallbackKind::job ? stepping_ : nullptr;
      Listing* listing = job ? job->listing_ : nullptr;
      if (listing) {
        if (listing->line_++ < listing->delivered_) {
          return Status::ok;
        }
        if (listing->stopped_) {
          return Status::full;
        }
      }
      Status status;
      if (audience == Audience::context && !context.reply.empty()) {
        status = SessionWrite(context, level, location, message, job);
      } else if (job && LogRoom() == 0) {
        status = Status::full;
      } else {
        status = logging_.write(level, location, message);
      }
      if (listing) {
        if (status == Status::full) {
          listing->stopped_ = true;
        } else {
          ++listing->delivered_;
        }
      }
      return status;
    }

    // The session shows its own output from info up (D_ only when its level
    // is debug); a job's line waits for room, anything else is written now
    // or dropped and marked.
    Status SessionWrite(const Context& context, Level level,
                        SourceLocation location, const FormatArgs& message,
                        Job* job) {
      auto& session = *context.reply.session;
      if (level == Level::debug && session.level() != Level::debug) {
        return Status::ok;
      }
      std::array<char, Session::kMessageSize> text;
      const auto formatted = format_to(text, message);
      const LogRecord record{platform_.now(),
                             level,
                             context.module,
                             context.task,
                             {text.data(), formatted.length},
                             location};
      const auto status = session.write(record, context.reply.connection,
                                        job ? Pace::wait : Pace::now);
      if (status == Status::full && job) {
        job->needed_ = session.size(record);
      }
      return status == Status::ok && formatted.truncated ? Status::truncated
                                                         : status;
    }

    // Called under the platform guard; the final slot is the scheduler's own
    // wake timer.
    void Rearm() {
      Time earliest = kForever;
      for (const auto& timer : timers_) {
        if (timer.active && timer.due < earliest) {
          earliest = timer.due;
        }
      }
      if (earliest == kForever) {
        platform_.disarm();
        return;
      }
      Time now = platform_.now();
      platform_.arm(
          earliest > now ? earliest - now : 0,
          [](void* self) { static_cast<Scheduler*>(self)->Fire(); }, this);
    }

    // Platform interrupt callback: remove each due timer before invoking it so
    // callbacks can safely rearm/cancel timers. User code runs outside our
    // guard.
    void Fire() {
      while (true) {
        TimerCallback callback = nullptr;
        {
          Guard guard(platform_);
          if (lifecycle_.state() != State::running) {
            return;
          }
          std::size_t slot = timers_.size();
          Time earliest = kForever;
          Time now = platform_.now();
          for (std::size_t index = 0; index < timers_.size(); ++index) {
            if (timers_[index].active && timers_[index].due <= now &&
                timers_[index].due < earliest) {
              earliest = timers_[index].due;
              slot = index;
            }
          }
          if (slot == timers_.size()) {
            Rearm();
            break;
          }
          callback = timers_[slot].callback;
          timers_[slot].active = false;
        }
        if (callback) {
          callback();
        }
        platform_.notify();
      }
    }

    Frame* frame_ = nullptr;
    std::size_t task_depth_ = 0;
    std::size_t next_background_ = 0;
    Job* jobs_head_ = nullptr;
    Job* jobs_tail_ = nullptr;
    Job* stepping_ = nullptr;  // the job whose step is running
    Listing listing_;          // reports run outside a session
    P& platform_;
    [[no_unique_address]] Logging logging_;
    std::array<Registration, sizeof...(Modules)> modules_{};
    std::array<Task, kTasks> tasks_{};
    std::array<EventRecord, EventCapacity> events_{};
    std::array<Timer, TimerCapacity + 1> timers_{};
    Statistics<kTasks> statistics_{};
    std::size_t module_count_ = 0, task_count_ = 0, event_count_ = 0;
    bool registration_error_ = false, used_ = false, stop_requested_ = false;
    const std::size_t yield_limit_;
    Lifecycle lifecycle_;
    Status failure_ = Status::initialization_failed;
    InitializationFailure initialization_failure_;
  };

  // Deduce module/platform types; optional sizes are event and timer slots.
  // With no logger there is no logging storage or work. An attached logger is
  // borrowed and must use the same platform and outlive the scheduler.
  template <typename Event = NoEvent, std::size_t Events = 32,
            std::size_t Timers = 16, typename P, typename... Modules>
  auto make_scheduler(P& platform, ModuleList<Modules...> modules,
                      std::size_t yield_depth = 4) {
    return Scheduler<Event, ModuleList<Modules...>, NoLogging, P, Events,
                     Timers>(platform, modules, {}, yield_depth);
  }

  template <typename Event = NoEvent, std::size_t Events = 32,
            std::size_t Timers = 16, typename P, typename... Modules,
            typename L>
    requires LoggerFor<L, P>
  auto make_scheduler(P& platform, ModuleList<Modules...> modules, L& logger,
                      std::size_t yield_depth = 4) {
#if TASUKI_LOGGING
    return Scheduler<Event, ModuleList<Modules...>, LogService<L>, P, Events,
                     Timers>(platform, modules, LogService<L>(logger),
                             yield_depth);
#else
    (void)logger;
    return make_scheduler<Event, Events, Timers>(platform, modules,
                                                 yield_depth);
#endif
  }


}  // namespace tasuki::core
