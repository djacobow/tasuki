# Console sessions: per-port commands and replies

**Status: built (phases 0 to 4, 2026-12-07), revised after a third review
of the implementation.** The behavior is specified in the documents named
under [Specification changes](#specification-changes); this document keeps the
reasoning, the alternatives and the phased plan, and the phase notes record
where the build departs from the plan. [Review changes](#review-changes) lists
what each review changed. The one-output build for small boards is
deferred.

## Contents

- [The problem](#the-problem)
- [Goals and non-goals](#goals-and-non-goals)
- [Terms](#terms)
- [Model: sessions, replies and the diagnostic log](#model-sessions-replies-and-the-diagnostic-log)
- [Where output goes](#where-output-goes)
- [Session scope](#session-scope)
- [Reply handles and asynchronous work](#reply-handles-and-asynchronous-work)
- [Delayed results](#delayed-results)
- [What accepting a command guarantees](#what-accepting-a-command-guarantees)
- [Falling behind on input](#falling-behind-on-input)
- [Formatters](#formatters)
- [Jobs and help](#jobs-and-help)
- [Small boards: one output](#small-boards-one-output)
- [What gets simpler](#what-gets-simpler)
- [Phasing and acceptance tests](#phasing-and-acceptance-tests)
- [Specification changes](#specification-changes)
- [Alternatives considered](#alternatives-considered)
- [Review changes](#review-changes)
- [Open questions](#open-questions)

## The problem

A console has up to four ports (UART, USB, TCP), and today they share one
command stream and one output stream. A command handler answers with the log
macros (`I_("Application {}", version)`), so its reply is a log record: it goes
through the logger's bounded queue and is broadcast to every connected port.
Everyone sees every command (`> board version`) and every reply.

Making broadcast logging carry replies reliably has cost a lot of machinery
(fb830a4, 3800f49, 626da0c):

- the logger's ready check, so a record waits until every port has room;
- jobs (`help`, listings) that wait for log queue room;
- per-port `overflow` policies (`hold`, `drop`, `mark`) and the queue's
  "pressed" threshold, so one slow port does not starve the others;
- a scheduler special case so the ready check does not starve tasks.

Even with all of it, whether the person who typed a command sees the answer
depends on the slowest port, the queue size and the other ports' traffic. On
the H563 and H755 benches a USB burst lost replies to the 1 Mbaud UART until
626da0c.

## Goals and non-goals

Goals:

- A command's reply goes to the port that sent it, and only that port's room
  limits it. A slow UART has no say in whether a USB caller gets its answer.
- A command that is accepted gets its whole bounded reply (see [What accepting
  a command guarantees](#what-accepting-a-command-guarantees)).
- One shared diagnostic log stays broadcast and never holds anything up: a
  port that falls behind drops lines and marks the gap.
- Handlers keep using `I_`, `W_`, `E_` and friends; the audience is decided by
  where the code runs, not by severity.
- Work a command sets off (timers, state machines) can report back to the
  requester, explicitly, in task context.
- No heap, and little extra RAM: the H503 and G0 have 32 KiB and 144 KiB.

Non-goals:

- Concurrent execution within a command. Commands stay synchronous; long
  output stays a job.
- A shell (pipes, redirection, per-session environment).
- Authentication or per-session permissions.

## Terms

Today "port" means a stream handle (`io::stream::Port`), the console's stream
slots (`port0..port3`) and, loosely, the hardware; "session" means a
connection number (`Port::session()`); "source" means where commands come from.
This design uses, and phase 0 renames the code to (the specification's terms
are [IO-015-20](../spec/io.md#io-015-20)):

| Term | Means | Today |
| --- | --- | --- |
| Port | the endpoint that provides a stream: hardware, or a network listener | the `vcp` UART, the `usb` CDC device, `tcp1000` (IO nodes and their providers) |
| Stream | the byte stream a port provides, with an input and an output half | `io::stream::Port` (the handle) |
| Input, output | the stream's receive and transmit halves | `peek()`/`consume()`; `write()`, `writable()` |
| Connection | one attachment of a far end, numbered; 0 while nothing is attached | `Port::session()` |
| Session | a console's command context on one stream: input line, echo, output sink, formatter, log level, job slot | per-port state in `console::PortSet` |
| Command source | where the dispatcher gets command lines: each session is one | `core::CommandSource` |

The stream's halves are "input" and "output" rather than "source" and "sink",
so that "source" keeps one meaning (command source).

Phase 0 renamed the stream layer: `io::stream::Port` is `io::stream::Stream`,
`session()` is `connection()` (on streams and `net::TcpServer`), the stream
capability `sessions: fixed | connections` is `connections: fixed |
transient`, and the console's `PortSet` is `StreamSet`. Two uses of "port"
stay, because they are the IO description language's own term (IO-006): a
node's `provides:` and `consumes:` entries are its ports, so the console's
`port0..port3` and the generated `<node>_ports` keep their names, as does
`board stats`' `console port0:` line, which names those slots.

## Model: sessions, replies and the diagnostic log

A **session** is a console's command context on one stream: its line input
and echo (today's per-port state in `PortSet`), its output sink and formatter,
its log level and its job slot. There is one session per console stream,
constructed with the console. A session's **connection number** is its
stream's `connection()` (today's `Port::session()`), which changes on every
connect, reset or USB reopen.

There are two audiences:

| Output | Seen by | Back-pressure | Made by |
| --- | --- | --- | --- |
| Session output | the session that ran the command | that session's port only; bounded replies are guaranteed | any log macro inside a session |
| Diagnostic log | every port, filtered by each session's level | none: per-port drop and mark | any log macro outside a session; `GI_`, `GW_`, `GE_` anywhere |

Other sessions do not see a session's commands or replies. Something every
operator should see is logged globally, explicitly.

## Where output goes

The macros keep their names and expansion (`this->scheduler().log(...)`).
Routing is decided in `Scheduler::LogArgs` from the current context, which
gains a session pointer:

```cpp
struct Context {
  const char* module = "core";
  const char* task = "init";
  CallbackKind kind = CallbackKind::outside;
  const void* scheduler = nullptr;
  console::Session* session = nullptr;  // new: set while a session's work runs
};
```

| Macro | Inside a session | Outside a session |
| --- | --- | --- |
| `D_` | session, if its level shows debug | diagnostic log |
| `I_`, `W_`, `E_`, `F_` | session | diagnostic log |
| `GI_`, `GW_`, `GE_` (new) | diagnostic log | diagnostic log |

The audience follows where the code runs, never the severity. `E_` is often
ordinary command feedback: the SD update command uses it to tell the caller to
remount a volume read-only (`lib/update/module.hpp`). That belongs to the
requester, with the requester's delivery guarantee, not broadcast to unrelated
operators and exposed to diagnostic-log loss. A fault other operators should see
is logged with `GE_` (or `GW_`), explicitly, possibly alongside the requester's
own `E_`.

Interrupts never have a session: `in_interrupt()` contexts always log to the
diagnostic log, whatever context they interrupted.

There is no `GF_`: a fatal condition other operators must see is a `GE_`, and
`F_` inside a session reaches the requester.

**Command sources without a session.** Every command source in the firmware is
a console reading a stream (`console::Console`, `stm32::UartConsole`, the host
stdio console), so each gets sessions. A source without one (today: the host
tests that call a bare `core::CommandSource`'s `dispatch()`; later perhaps a
startup script or a UDP command socket) runs its commands outside a session,
so their output goes to the diagnostic log, as all command output does today.
Those tests keep working unchanged; such a source can be given a session when
it has its own reply path.

A **session's log level** filters the diagnostic log lines that reach its port
(default info). Its own command output is not filtered except `D_`, so a quiet
session (`log level warning`, say) still sees its replies.

## Session scope

The session starts when the console selects a session's input line, not in
`Invoke`. Before phase 1, `PortSet::poll_line` returned only the text, and
`console::Module::Poll` logs `> command` before dispatching it; a session set in
`Invoke` would miss that echo.

- `get_line()` returns the line together with its session
  (`std::optional<console::InputLine>`; phase 1 replaced `poll_line(Line&)`).
- `Module::Poll` enters the session (a scope guard on `Context::session`)
  before logging `> command`, so the echo is session output, and stays in it
  through dispatch, the handler and any error report.
- `Invoke` keeps the session it finds in the context.

| Where the code runs | Session |
| --- | --- |
| A line's echo, dispatch and handler | implicit: entered by the console when it selects the line |
| A job the command starts | implicit: the job records the session when started and restores it on every step |
| A task that delivers a reply for asynchronous work | explicit: entered from a reply handle |
| An interrupt (including every timer callback) | never |
| A periodic task, event or callback with no request behind it | none: diagnostic log |

## Reply handles and asynchronous work

```cpp
class ReplyTo {               // copyable, a few words
 public:
  Scope enter() const;        // RAII: this session for the scope, task context only
  bool expired() const;
  // ...
 private:
  Session* session_ = nullptr;
  std::uint32_t connection_ = 0;  // the port's session() at capture
};

ReplyTo reply = scheduler().reply_to();  // empty outside a session
```

### Handle rules

- A handle captured outside a session is **empty**: entering it enters
  nothing, and output goes to the diagnostic log. Work that began without a
  requester keeps logging globally.
- A handle whose session's connection number has changed (disconnect,
  reconnect, reset) is **expired**. Entering it enters a discarding scope:
  output in that scope is dropped, even if another session or connection is
  active, and is counted. A command from an old USB connection never prints
  into a new one, directly or through the broadcast.
- `enter()` is task context only, like the stream port API (IO-015-02).
- Sessions are fixed objects, one per port, so a handle never dangles.
- Each request stores its own handle, and keeps it until its result is
  delivered or discarded ([Delayed results](#delayed-results)). A request slot
  stays busy until then, and the next request for it is rejected (`busy`).

### The connection is checked at every write

Checking the connection when a scope is entered is not enough: USB can reset
and reopen between `enter()` and a write, or between two lines of one
synchronous reply, and today's USB `write()` accepts whichever connection is
open at that moment. So the expected connection travels with the output:

- The console captures the connection number when it selects an input line;
  the session scope, a job started in it and a reply handle all carry that
  number, not just the session.
- A stream's `write()` takes the expected connection, and the provider commits
  the write only if it is still the current connection, checked under the
  provider's own guard (for USB, together with the reset flag its interrupt
  sets). A mismatch writes nothing and reports the connection as gone; the
  session counts the line as discarded.
- Diagnostic lines are written with "any connection": they go to whoever is
  attached.

### Timers: capture when arming, reply from a task

Timer callbacks run in interrupt context (CORE-019-08), and the stream port API
is task context only, so a timer reply cannot be written from the callback. The
handle is captured when the timer is armed; the interrupt callback only moves
the request on; the result is delivered in task context as a [delayed
result](#delayed-results), with the connection checked at the write.

The handle belongs to the request, and the request has states, so a later
command can never redirect an earlier caller's reply:

| `board timer` request | Arm from the same connection | Arm from another session | Timer fires |
| --- | --- | --- | --- |
| idle | armed, with this handle | armed, with this handle | (cannot happen) |
| armed | replaces the due time (CORE-019-05), keeps the handle | `busy` | reporting: the result "Timer fired" goes out to the stored handle |
| reporting | `busy` | `busy` | (cannot happen) |

The request returns to idle once its result is delivered or discarded. Without
the reporting state, B could arm between A's timer firing and A's report
running, overwrite the handle, and receive "Timer fired" for a timer that had
not fired; the host test covers exactly that ordering.

```cpp
core::Status Timer(std::uint32_t delay) {
  if (request_.reporting() ||
      (request_.armed() && !request_.same_connection(scheduler().reply_to()))) {
    return core::Status::busy;
  }
  request_.arm(scheduler().reply_to());           // handle captured here
  return this->template timer<&Board::TimerFired>(core::Microseconds{delay});
}

void TimerFired() {                                // interrupt context
  request_.fired();                                // armed -> reporting
  (void)scheduler().template schedule<&Board::ReportTimer>(*this, 0ms);
}

void ReportTimer() {                               // task context
  request_.result("Timer fired");                  // delayed result; idle once
}                                                  // delivered or discarded
```

A helper (`ReplyRequest`, say) packages the handle, the states and the result
slot; the same type serves state machines below.

### State machines

A state machine stores a request (handle, states, result slot) and reports
from its task-context steps: progress through the entered handle, the final
outcome as the request's delayed result.

```cpp
// handler (in a session)
if (!request_.idle()) return core::Status::busy;
request_.arm(scheduler().reply_to());
// later, in the module's task-context step
if (auto in = request_.enter(); progress) {
  I_("Scanned {} of {}", done, total);            // best effort
}
if (finished) {
  request_.result("Scan found {} devices", count); // delivered exactly once
}
```

### Current cases

| Command or source | Later output | Under this plan |
| --- | --- | --- |
| `board timer` (`platform/stm32/boards/board.hpp`) | "Timer fired", today logged from the timer interrupt | handle captured when arming; reply from a scheduled task |
| `help` and listings (`lib/core/command/command.hpp`) | job steps | implicit, through the job |
| `storage` requests (`lib/storage/module.hpp`) | "Filesystem request complete", mount state | handle in the request |
| OTA from SD (`lib/update/module.hpp`), when started by command | progress, result, `E_` instructions to the caller | handle in the request; `GE_` for faults others should see |
| OTA over TCP | progress and result | no session: diagnostic log |
| I2C bus recovery, SD probing, health checks | events | no session: diagnostic log |
| `board version`, `board led`, `io read` and other short replies | synchronous | implicit, within the reply budget |
| `board stats`, `health fault` and other multiline reports | synchronous today; `board stats` is 22 lines and 2,263 bytes on the H755, `health fault` about 1 KiB with the log formatter | resumable jobs |

Phase 2 starts with a full inventory: every module timer, event and state
machine a command can set off, and every command whose worst-case output, with
either formatter, can exceed the smallest reply budget. Those become jobs.

## Delayed results

The admission check reserves room for a reply when a command starts. By the
time a timer fires or an SD operation completes, later commands and diagnostic
lines may have used that room, so a delayed reply needs its own rule.

- **The result.** A request retains one bounded **terminal result**: one line,
  within the reply budget, formatted into storage held with the request. The
  request stays busy until the result is delivered or discarded.
- **Delivery.** In task context, the result is written when the session's
  output accepts the whole line on the expected connection, and retried, like
  a job's next line, until it is accepted (delivered once) or the connection
  expires (discarded and counted). It is a one-line reply job owned by the
  request; it does not take the session's command job slot.
- **Progress.** Lines before the result (`Scanned 10 of 40`) are best effort:
  written if they fit on the expected connection, otherwise dropped and marked
  on the session.

Retaining the result costs one line of storage per request slot (at most the
budget, usually far less); modules with several request slots size it once.

## What accepting a command guarantees

A port's transmit buffer can already be full when a short command arrives (the
H503's is 1 KiB). Under plain drop-and-mark, a command could change device
state while its caller receives only a dropped-byte count. The USB burst test
expects one answer for each of 200 commands, and that expectation stays.

**Rule: a session dispatches its next command only when its stream's output
has room for a bounded reply.** Each port has a reply budget, a property of its
node (default: half its transmit buffer, at most the console's `max_write`), so
the H503's 1 KiB USB buffer and the H755's 8 KiB UART buffer each get a budget
that suits them. Until the output has that much room, the console leaves the
session's next line unread in the stream's input:

- USB and TCP are flow controlled, so the sender is paused (USB NAKs, TCP's
  window closes) and nothing is lost.
- A UART has no flow control: a sender that keeps typing while replies cannot
  drain overflows the receive ring. The session recovers as in [Falling behind
  on input](#falling-behind-on-input). The command that was accepted still gets
  its reply.
- Other sessions are unaffected.

A synchronous command's output must fit the budget; anything longer is a job.
The budget counts everything written for the command: the accepted-command
echo, each line's formatter prefix and markers, and the line endings, as the
session's formatter `size()` reports them. Output past the budget is dropped
and marked on the session and counted as a budget overrun in the session's
counters. A host test runs every command at the smallest supported budget with
both formatters and fails on any overrun, so a handler that breaks the rule
is caught before it reaches a board.

Session output is formatted by the session's [formatter](#formatters) straight
into its stream's transmit frame. No new buffer per session.

Ordering changes slightly: a session line is written at once, while a
diagnostic log line raised during the same command (a driver's `W_` outside the
session, or a `GE_`) goes through the logger's queue and may appear after the
reply.

## Falling behind on input

If a far end sends faster than its commands can be answered, no buffering
helps; the session notes that it fell behind and starts again from a whole
line. The console already watches a stream's line-error count and discards the
line being typed (`Input::error()`); overrun works the same way:

1. **Detect:** the stream's dropped-input count (`rx_dropped`) has grown since
   the session last looked.
2. **Recover:** discard everything the stream's input holds, then everything up
   to the next line ending, so the session resumes on a whole line, never the
   tail of one.
3. **Report:** once, as session output (`<< input overrun: N bytes discarded
   >>`), and in the session's `board stats` counters.

Commands already accepted keep their guarantee. USB and TCP are flow
controlled, so in practice only a UART overruns.

## Formatters

Each session's output has its own formatter, which turns a record into the
line written to the stream. Two come with Tasuki:

- **The session formatter** (default for sessions): mostly plain. The accepted
  command line is marked `> `, a reply's lines are bare, a reply's warnings and
  errors are marked `! `, and diagnostic lines reaching the session keep the
  full log prefix, so asynchronous events never look like part of a reply:

  ```
  > board version
  Application 0.1.local; Git 1cb66cf… dirty
  > sd update fw.bin
  ! SD update requires a read-only mount; unmount a read-write volume
  [000:00:01:20.583] W net.poll              : link down
  ```

- **The standard log formatter** (today's `LogPrefix` and `LogLocation`:
  timestamp, level, context, message and, for `W_`, `E_` and `F_`, the source
  location) for every record. It reproduces today's lines exactly. The
  diagnostic log on ports without a session uses it, and the HIL bench
  fixtures select it for their sessions, so test patterns
  (`board\.Version\s*: Application`) keep working unchanged.

```cpp
struct Formatter {
  enum class Kind { reply, diagnostic };
  // Bytes format() would write: the output's room check.
  std::size_t (*size)(const LogRecord&, Kind);
  // The line as pieces, written atomically; storage lives in `scratch`.
  Pieces (*format)(const LogRecord&, Kind, Scratch& scratch);
};
```

- The kind lets one formatter treat replies and diagnostic lines differently:
  a plain formatter can print a reply bare (`Application 0.1.local; Git …`)
  and keep the prefix on diagnostic lines, so the two stay easy to tell apart.
- `size()` must equal the length `format()` produces (the room check depends on
  it); a host test checks each formatter against its output, as
  `LogPrefix::size` is checked today.
- A port's node names its default formatter; a console command switches a
  session's formatter at run time. A formatter is a pointer to constant
  operations, so switching costs nothing.
- Neither formatter writes a completion line (`ok`, `! busy`) after a reply,
  and the interface cannot: it sees records, not commands, and a successful
  command may write none. If HIL tests later need to know where a reply ends,
  the interface gains an explicit end-of-command event (when a synchronous
  command returns, with its status; when a job finishes), and a test
  formatter selected by the bench fixtures writes the line.
- The log prefix costs about 47 bytes a line, a large share of a small reply
  budget and of a UART's time, another reason the session default is plain.

## Jobs and help

- **Units.** A job's turn (`JobTurn`) states the session port's room in bytes.
  A job formats its next line, writes it only if the port accepts the complete
  line, and advances its cursor only then; otherwise it waits for room and
  retries the same line. Nothing is skipped and nothing is split.
- **One command job per session.** Each session has its own job slot and, for
  help, its own help cursor. (Delayed results are one-line reply jobs owned by
  their requests and do not use this slot.) Session A stalled halfway through `help` does not make
  B's `help` busy: B runs its own listing. A second job command in the same
  session returns `busy`, as CORE-028-06 says for the dispatcher today.
- **Disconnect.** A connection change on the session cancels its job and
  releases its cursor; nothing is printed into the new connection.
- **Sessionless jobs** (started outside a session) keep the simpler global
  check: room in the diagnostic log's queue.

## Small boards: one output

The H503 (32 KiB RAM, about 23.9 KiB already used by the HIL image) and similar
parts may not afford a session per stream, a help cursor and job slot per
session, formatting scratch and result storage per request. They can build the
console with **one output**: the session and the diagnostic log are the same
thing, as today.

- Command output goes into the logger like any other record, and the logger's
  output is the board's single console stream (or every stream, broadcast as
  today if there is more than one).
- There is no session state, no reply budget and no intake pause; `GI_` and
  friends are plain log calls; a reply handle is always empty, so delayed
  results go to the log.
- The choice is a build option of the console (decided with the board's or
  application's memory budget), so the routing code and per-session storage
  compile out. Host tests build both modes; phase 2 measures the session mode's
  RAM on the H503 and G0 before choosing their defaults.

Behavior a one-output console keeps from today, including the readiness
machinery that phase 3 removes from the session mode, is decided in phase 3: a
single output has no slow port to wait for, so drop-and-mark may suffice there
too.

## What gets simpler

Once replies stop going through the logger, the diagnostic log no longer needs
to wait for anyone, and most of the readiness machinery can go:

| Today | After |
| --- | --- |
| `Subscriber::ready`, `Logger::ready`, `LogService::ready` | removed: the logger delivers whenever it has a turn |
| `Overflow::hold` and the pressed threshold (IO-015-11, `kPressedRoom`) | removed: every port drops and marks diagnostic lines |
| Scheduler: ready check only when nothing is due, `log_held` sleep handling | removed: the logger is a plain background source again |
| Jobs waiting for log queue room | jobs wait for their session port's room; sessionless jobs keep the global check |
| One help cursor in the dispatcher | one per session |

## Phasing and acceptance tests

Each phase builds, passes the host suites and is run on every attached HIL
board before the next starts.

0. **Renames.** The [terms](#terms) above: `io::stream::Port` to a stream
   handle, `Port::session()` to `connection()`, the console's stream slots,
   `PortSet`, and the specs, bindings, IO descriptions and tests that name
   them. No behavior change.
1. **Session plumbing.** A `Session` per console stream (in `StreamSet`'s
   per-stream state); `get_line()` returns the line and its session;
   `Module::Poll` enters it before the echo; `Context::reply` and
   `scheduler().enter()`; jobs record and restore it; interrupts never see
   one; `ReplyTo` with empty and expired handles. No behavior change: session
   output still goes to the logger. (Built: the one-output option moved to
   phase 2, where the per-session storage it compiles out arrives; phase 1
   adds a session object per stream and a handle per context and job.)
2. **Session output.** The console's one-output build option (no sessions:
   today's behavior), measured against the session mode's RAM on the H503 and
   G0. `LogArgs` routes by the table above; `GI_`, `GW_`,
   `GE_`; the session sink, per-port reply budget, intake pause and input
   overrun recovery; formatters, with the standard log formatter for every
   session until phase 4; per-session job slots and help cursors; jobs in
   bytes; the expected connection checked by providers at each write;
   `ReplyRequest` with delayed results; timer replies through a task; requests
   in the modules from the inventory; `board stats` and the other multiline
   reports as jobs. Audit the HIL suites for commands sent on one port whose
   reply is read on another, and change them.

   Built, with these differences from the plan:

   - **Listings instead of per-report cursors.** `core::Listing` runs a report
     as a job by calling it again each step and skipping the lines earlier
     steps delivered (CORE-014-07). Help, `board stats`, `health fault`,
     `io tree/stats/signals`, `otp status`, `machine status` and
     `net status` became listings with no cursor of their own; each session
     has one listing and the scheduler one. Jobs learn whether a line fit from
     each log call's status (`full`), not from a byte count in `JobTurn`.
   - **Delayed results wait instead of being retained.** A request reports
     only once `ReplyTo::ready(lines)` says the requester's stream has room
     (`ConsolePort::kLineBound` per line), so nothing needs storing: `board timer`
     reschedules its report task, storage, SD updates and io scan/reset step
     only when their lines fit, and the loopbacks and SSD1306 hold their
     result. io scan's map goes out a line per step. The SD probe example's
     lines come from the card session's callbacks and go best effort.
   - **Budgets set by providers.** Half the transmit buffer, at most 768 bytes
     (512 on the H503; 4096 on TCP), computed by each provider rather than a
     node property.
   - **One-output option deferred.** Sessions cost 384 bytes of RAM on the G0
     HIL image (data+bss 19,664 to 20,048) and 512 on the H503 (23,760 to
     24,272), about 300 of it per-session state a one-output build would
     remove. Neither board needs that, so the option is left for a board
     that does; [Small boards](#small-boards-one-output) still describes it.
   - **Only the standard formatter** existed until phase 4.
3. **Simplify logging.** Remove the ready check, `hold`, the pressed threshold
   and the scheduler special case; diagnostic lines are drop-and-mark on every
   port. (Built: `Subscriber::ready`, `Logger::ready`, `kPressedRoom`, the
   scheduler's `ForegroundDue` gate and held-record sleep rule are gone, as is
   the ports' `lossy` property, which nothing needs once no port waits;
   IO-015-11 is retired.)
4. **Session settings.** A `log level` command per session (the global
   logger's minimum stays as the floor at enqueue), a command to switch a
   session's formatter, and a mostly plain formatter as the default for
   sessions (the bench fixtures select the timestamped log formatter).

   Built: `log level` and `log format` (`console::Console`, routed `log`),
   the plain format (`core::kPlainFormat`, first called the session format)
   as the default, and the formatter and level held by the console port
   (`core::ConsolePort`, first called `core::Session`). Differences from the
   plan:

   - **Settings last one connection.** A new connection on the stream (TCP,
     a USB reopen) starts again with the console's format and level info, so
     the next person to connect does not inherit them. The UART's connection
     never changes, so its settings last until reset.
   - **The format is a console node property.** `format: plain|timestamped`
     (first spelled `session|standard`)
     on `tasuki/console`; the generator writes a handles node's properties
     beside its ports (`console_format`), and every bench fixture sets
     `standard` with an overlay. The G0 gained a fixture (`bench-g0b1`,
     nothing attached) for it, and the HIL harness now requires a fixture.
   - **Commands on `Console`, not the console base.** Programs that group
     several console modules (`stm32::Console`) would otherwise register
     the `log` route twice; `UartConsole` and other standalone consoles have
     no `log` commands.

Acceptance tests, host first:

- **Two sessions, the reason for the design (first test of phase 2).** Stall
  session A halfway through `help` (its port has no room). Run `board version`
  on B: B gets its echo and reply exactly once, and A sees neither. Give A room:
  its listing resumes at the next line, with nothing skipped or repeated.
- **Timer reply isolation.** Fire A's `board timer` while B's command is
  running: only A gets "Timer fired"; B sees nothing.
- **Timer re-arm ordering.** A's timer fires; before its report task runs, B
  arms a timer: B gets `busy`, A gets "Timer fired" once, B nothing. Repeat
  with A re-arming from the same connection while armed: the due time moves
  and one report follows.
- **Expired handle.** Arm A's timer, reconnect A's port, fire: the reply is
  discarded and counted; neither the new connection nor B receives it.
- **Reset between enter and write.** Enter A's handle, reset and reopen A's USB
  connection, then write: nothing reaches the new connection. Likewise between
  two lines of a synchronous reply.
- **Delayed result under a full output.** Accept a command on A, fill A's
  output, complete the operation, then drain A: the result arrives exactly
  once, and the request is free again.
- **Smallest budget.** Every command, at the smallest supported budget, with
  both formatters: no overrun; `board stats` and `health fault` arrive whole as
  jobs.
- **Bounded reply.** With A's output full, send a command on A: it is not
  dispatched until the budget fits, then its whole reply arrives.
- **Input overrun.** Overflow A's input mid-line: the rest is discarded up to the
  next line ending, A gets one overrun notice, and the next whole line runs.
- **Formatters.** Each formatter's `size()` equals its output for replies and
  diagnostic lines; the standard log formatter reproduces today's lines
  exactly; the session formatter marks input `> ` and reply warnings and errors
  `! `, and keeps the prefix on diagnostic lines.
- **Audience.** `E_` in a handler reaches only its session; `GE_` reaches every
  port; an `E_` from an interrupt reaches every port.
- **Hardware.** `test_usb_burst` (H563, H755), the small-board burst cases, the
  UART stress bursts (intake pause on a port without flow control), and the
  reset and reconnect cases.

## Specification changes

| Spec | Change |
| --- | --- |
| [IO-015](../spec/io.md#io-015) byte streams | the [terms](#terms) (phase 0); IO-015-03 and IO-015-11..14 rewritten for drop-and-mark diagnostic lines; console sessions, per-port reply budget, intake pause, input overrun recovery, formatters |
| CORE-019-08 (PROJECT.md) | unchanged; cited for timer replies through a task |
| CORE-023-03 (PROJECT.md) | the logger without ready checks |
| CORE-024 record and delivery contract (PROJECT.md) | routing by context; `GI_`, `GW_`, `GE_`; interrupts always global |
| CORE-014 jobs and CORE-028-06 help (PROJECT.md) | job turns in bytes; one command job and one help cursor per session; reply jobs for delayed results; cancelled on disconnect |
| CORE-019-05 timers (PROJECT.md) | unchanged; the request states above decide what a second `board timer` does |
| [IO-015-02](../spec/io.md#io-015-02) stream API | `write()` takes the expected connection; providers check it when committing |
| Board commands | `board stats` (and the other reports the inventory finds) become jobs |
| Console commands | `> command` is session output; `log level` per session |

## Alternatives considered

- **Route by severity** (the first draft: `E_` and `F_` always global). Rejected
  in review: `E_` carries ordinary command feedback, which would be broadcast
  to unrelated operators and lose the requester's delivery guarantee.
- **Fall back to the global log on an expired handle** (the first draft).
  Rejected in review: a reply would reach a new connection through the
  broadcast.
- **Write timer replies from the callback** (the first draft's
  `in_session<>`). Rejected in review: timer callbacks run in interrupt
  context and the stream API is task context only.
- **Plain drop-and-mark for replies** (the first draft). Rejected in review: an
  accepted command could change state while its caller got only a byte count.
  Reserving reply room before dispatch keeps one answer per accepted command.
- **An explicit output parameter for every handler** (`out.print(...)`). Clear,
  but every command in the tree changes, and code shared between commands and
  other contexts needs two forms. Routing by context keeps the macros working
  and leaves an explicit API possible later.
- **Implicit inheritance into timers and events.** Anything a command armed
  would carry its session into every later step, including periodic work that
  outlives the request. Rejected for explicit capture.
- **Coroutines.** A coroutine's promise could carry the session across
  `co_await`. It would mean rewriting the state machines as coroutines with
  statically sized frames. Too large for this alone.
- **Keep broadcast replies and tune the logger** (what 626da0c does). It works
  on the benches but leaves every reply dependent on the slowest port and the
  queue size.

## Review changes

The first review (2026-12-06) agreed with per-session replies and one shared
diagnostic log, and changed:

1. Expired reply handles discard their output instead of falling back to the
   global log.
2. Timer replies are delivered from a task: capture when arming, schedule a
   task from the interrupt callback, validate when writing.
3. Accepting a command guarantees its bounded reply: the console dispatches a
   session's next line only when the port has room for the reply budget. Jobs
   count bytes and advance only after a complete line is accepted.
4. The audience is chosen independently of severity: every macro inside a
   session goes to the session; `GI_`, `GW_` and `GE_` are the explicit global
   forms. This reverses the first draft's "`E_` and `F_` always global".

It also asked that session scope start when the console selects the input line
(before the `> command` echo), that each session get its own help cursor, and
that the first acceptance test be the two-session help stall.

Follow-up discussion settled: a session that falls behind on input discards
the rest and resumes on a whole line, with one notice; reply budgets are per
port; each session's output has its own formatter; the [terms](#terms), with a rename phase (0) before the rest; no
`GF_`; command sources without a session log to the diagnostic log; and
sessions default to a mostly plain session formatter (`> ` input, bare
replies, `! ` warnings and errors, prefixed diagnostic lines), with the
standard log formatter selected by the HIL benches. The SSD1306 debug display
is a status renderer fed by its own callback, not a log consumer, and is
unaffected.

Second review (2026-12-06) changed:

1. A request keeps its reply handle until its result is delivered or
   discarded; `board timer` has idle, armed and reporting states, so a second
   arm cannot redirect a fired timer's report.
2. The expected connection travels with session output and is checked by the
   provider when each write commits, not only when a scope is entered.
3. `board stats` (2,263 bytes on the H755) and other multiline reports become
   jobs; the budget counts the echo, prefixes and line endings; a host test
   checks every command at the smallest budget with both formatters.
4. Delayed replies retain one bounded terminal result per request, retried in
   task context until delivered or expired; progress lines are best effort.

It also noted that the formatter interface cannot add a completion line; that
claim is replaced by an explicit end-of-command event, added only if needed.

The third review ([2026-12-07](reviews/sessions-2026-12-07.md), of the built
branch) kept the routing model and changed:

1. Erasing the line shown while a command was typed counts against its reply
   budget, so a reply within the budget always fits the room seen at
   admission.
2. `ReplyRequest::accept()` admits a request, and work that completes from an
   interrupt accepts and replaces its work under one platform guard; a report
   is scheduled only when `fired()` moved the request on.
3. Hardware is released when the work finishes, before its result waits for
   the requester (the SSD1306's bus, each bus of `io scan` and `io reset`),
   and a result waits for room `ReplyRequest::kWait` (2 s) at most, then goes
   out best effort. This replaces "wait instead of retain" without limit
   (phase 2): an unread console can no longer hold a bus, a volume or an
   update.
4. A module stays busy until its result is out, not only while its hardware
   works (`wire loopback`).
5. Echo, erase and redraw are written for the input's connection, so a typed
   line never reaches the next one.
6. `board stats` shows each port in three rows short enough to arrive whole.

A follow-up pass on those fixes added: the line after an input overrun notice
waits until a whole reply budget fits again, since the notice takes room;
a listing left by an ended connection gives way to the port's new session at
once; and the host tests that check output run only with logging.

It also renamed `core::Session` to `core::ConsolePort` (the object outlives
connections; a session is one connection on it), `InputLine::session` to
`reply_to`, `ReplyTo::session` to `port`, and the formats `session|standard`
to `plain|timestamped`.

The follow-up review ([2026-12-07](reviews/sessions-follow-up-2026-12-07.md))
raised three more, now settled:

- **No attached logger is a null sink.** Commands still run, but nothing they
  log reaches a port, replies included (CORE-023-02). The alternative,
  replies independent of logging, was rejected: a build without a logger
  should stay silent.
- **Overrun recovery shares the per-poll input bound.** Flushing the stream
  and skipping to the next line end read at most 512 bytes a poll, like a
  line, and continue at the next poll, so a flooded port never delays
  another (IO-015-08, IO-015-18).
- **A listing keeps one layout.** Retries skip rows by position, so a report
  must not insert rows as state changes. `machine status` now ends with a
  result row, passing or the failure, instead of prefixing a failure
  (CORE-014-07).

A review of those fixes ([2026-12-08](reviews/sessions-2026-12-08.md)) found
edges in them:

- **Recovery discards what was held, not what arrives.** Flushing until the
  stream looked empty also swallowed input that came in meanwhile, including
  the damaged line's end and the next command. Streams that count dropped
  input now report `readable()`; the console discards exactly that count,
  then lets the line parser discard the rest of the damaged line, so a split
  CRLF counts once. The invariant is that a line with a gap never runs; a
  race that miscounts only discards more. Precise recovery is not a goal:
  the operator sees the notice and retypes.
- **Bus work never waits for output.** `io scan` and `io reset` probe and
  reset every tick and release each bus as its hardware work ends; only the
  reporting states wait for the requester's room (IO-012-17).
- **The automatic machine-check report leads with its error,** so a nearly
  full logger keeps it; the interactive listing keeps its five-row layout.
- CORE-023-02 now says no *log record* reaches a port without a logger; a
  terminal's echo of typed input is not one.

## Open questions

None at present.
