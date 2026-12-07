# Core API

How to use the core: modules, the scheduler and Application, logging,
commands, events, capacities and the fake platform. The contracts are in the
[concept and core specification](../../PROJECT.md); the
[application guide](applications.md) walks through writing an app.

## Application structure

Modules use `tasuki::core::Module<Derived, Event>`; platforms are statically bound.
There are no virtual methods in Tasuki. Modules receive a non-owning
`SchedulerInterface<Event>` reference backed by a fixed function-pointer table,
so module types do not depend on all other modules or scheduler capacities.

```cpp
namespace core = tasuki::core;
struct Ready {};
using Event = std::variant<Ready>;

class Blinker : public core::Module<Blinker, Event> {
 public:
  static constexpr const char* name() { return "blinker"; }

  static constexpr auto tasks() {
    return std::array{TASUKI_TASK(Blinker, tick)};
  }

  core::Status init(core::InitStage stage) {
    if (stage == core::InitStage::stage1) {
      return schedule<&Blinker::tick>(std::chrono::milliseconds{1}, core::Mode::repeat);
    }
    return core::Status::ok;
  }

  void tick() {
    scheduler().log(core::Level::info, "tick");
    (void)cancel<&Blinker::tick>();  // This example deliberately ignores cancellation status.
    scheduler().stop();
  }
};
```

Own the platform and modules for the scheduler's lifetime and complete their
construction before calling `init()` or `run()`. The scheduler constructor only
records references and static metadata; it does not initialize modules. Without
logging, use
`make_scheduler<Event>(platform, ModuleList{&one, &two})`. The optional numeric
template arguments now specify only event and timer slots, defaulting to `32, 16`.
Task storage is inferred from module descriptors.

To attach logging, include `core/logging/logger.hpp` and construct an application-owned
logger before the scheduler:

```cpp
auto logger = core::make_logger(
    platform, core::SubscriberList{core::Subscriber{nullptr, Output}});
auto scheduler = core::make_scheduler<Event>(platform, modules, logger);
```

The logger and scheduler must use the same platform.
Different platform types are rejected at compile time; different instances of the same type make scheduler `init()` return
`Status::invalid_argument` before any module initialization callback. This failure
is terminal and follows the normal initialization-failure cleanup and log flush.
There is no platform check when logging is compiled out.

`make_logger<32, 128>` controls
record capacity and message bytes (including the terminating NUL); subscriber
storage is inferred from the list. The logger and subscriber contexts must outlive
the scheduler. Do not move an attached logger. The scheduler stores only a borrowed
attachment, not the buffers. Use `logger.minimum(Level::debug)`,
`logger.counters()`, and `logger.reset()` for logging configuration and diagnostics.
Scheduler snapshots/resets cover task, event, and timer statistics separately.

See [hello.cpp](../../examples/hello/hello.cpp) for a complete program and
[system.cpp](../../examples/system/system.cpp) for repeating work, events, interrupt timers,
deferred task execution, and statistics output.

Modules, the platform, subscriber contexts, and module/task name strings must
outlive the scheduler. Do not move a bound module or scheduler. Each platform
instance serves one scheduler run; shutdown closes its interrupt domain and timer.
Run returns only after timer activity has stopped and queued logs have been flushed.
External producer threads must finish before destroying the platform. Log record
views are valid during the subscriber call; copy data needed for later output.
Subscribers append line endings themselves, as shown in the examples.
`SchedulerInterface::log()` takes a `core::Format` string
(`lib/core/format/format.hpp`), checked against its arguments at compile time:
the number of `{}` placeholders, the spec syntax, and hex only for integers. The
build verifies that a valid format compiles and bad ones do not
(`tests/format/meson.build`).

Module member functions can use `D_`, `I_`, `W_`, `E_`, and `F_` from
`lib/core/logging/log.hpp` for debug, info, warning, error, and fatal messages:

```cpp
I_("started");
W_("retry {} of {}", attempt, limit);
I_("status 0x{08x} on {}", status, name);
```

A placeholder is `{spec}`, with `{{` and `}}` for literal braces; the spec is
`[-][0][width][.precision][x|X]` (left-align, zero-pad, minimum width, maximum
string length, hexadecimal). Arguments may be integers of any width (64-bit
values print in full), `bool`, `char`, strings (`const char*`, arrays,
`std::string_view`), enums with an `enum_name()` (`lib/core/enum`), and types
with a `void format(core::FormatSink&) const` member, such as
`core::LogAverage`. Formatting is Tasuki's own (`core::format_to`): bounded,
allocation-free and safe in interrupts, without C varargs or the C formatted
I/O library (MISRA C++:2023 rules 21.10.1 and 30.0.1); no image links a
printf. Floating-point values are not supported; scale them to integers.

With logging enabled, these macros call `this->scheduler().log(...)` and return
its `Status`. They preserve format checking and evaluate arguments once. `F_`
only selects severity; it does not halt execution.

Where a line goes depends on where your code runs, not on its severity. In a
command (and anything the command starts), `I_` and friends reply to the
console port that typed it, and nobody else sees them. Everywhere else (tasks,
events, interrupts) they go to the buffered diagnostic log that every port
shows. When something matters to every operator, even inside a command, say
so with `GI_`, `GW_` or `GE_`:

```cpp
E_("unmount the volume first");          // the caller's problem
GE_("SD card removed during a write");   // everyone's
```

The [routing rules](../../PROJECT.md#core-024-18) and
[console sessions](../spec/io.md#io-015-16) have the details.
Outside module member functions, use `TASUKI_LOG(scheduler, Level::info, ...)`
for the same compile-time elision, or call `scheduler.log(...)` directly.

`W_`, `E_` and `F_` also record where they were called: `LogRecord::location`
holds the file's base name (`__FILE_NAME__` where the compiler has it) and the
line, at the cost of two arguments per call; `D_` and `I_` narrate and leave it
empty. Outside modules, `TASUKI_LOG_AT(scheduler, level, ...)` records it, or
pass `TASUKI_HERE` to `scheduler.log(level, TASUKI_HERE, format, ...)`.
Subscribers decide whether to show it: `core::LogLocation` formats it as
` (file.cpp:123)` to follow the message. The host stdout sink shows it, and
so does the console on timestamped log lines (a reply in the plain format
leaves it out); `console.locations(false)` turns it off on a console.

Logging is enabled by default and independent of commands. To build without it:

```sh
meson setup build/no-logging --native-file meson/clang.ini -Dlogging=false
meson test -C build/no-logging --print-errorlogs
```

In that configuration, the macros return `Status::ok` without evaluating any
arguments. Keep program state changes outside logging arguments. Direct `.log()`
calls also return `ok`, but C++ still evaluates their arguments. There are no log
buffers, formatting, or scheduler drain/flush hooks; the logger type becomes empty,
so applications can retain the same construction code. Without Meson, consistently
define `TASUKI_LOGGING=0` across all translation units (default is `1`).

An enabled build can also omit the logger attachment; calls then discard output
successfully. An attached logger delivers one record during idle time before the
scheduler checks due work again. Pending output prevents sleep, and enqueueing
notifies the platform, including from interrupts. Init failure and shutdown flush
remaining records. Logging counters and resets belong solely to the logger.

Commands run in either build: without logging, help, echo, and diagnostics are
silent, but handlers and their status results still work, including `console exit`.
Neither facility requires the other.

`Queue<T, N>` provides ordinary fixed storage. `ThreadSafeQueue<T, N, Platform>`
uses a suitable platform mutex or falls back to critical sections. All of its
operations are nonblocking. Mutations and `peek(out)` return `Status`; state
queries return `Result<T>` so a busy lock cannot be mistaken for an empty queue.
Elements must support default construction and assignment without allocation or
exceptions; interrupt callers must also keep element operations bounded.

`timer(delay, callback)` and `cancel_timer(callback)` accept `TimerCallback`:
a plain `void (*)()` function, a noncapturing lambda, or an object-bound member
callback. Plain functions use pointer identity; bound callbacks use the object
and member function. Modules can call `timer<&Type::Expired>(delay)` and
`cancel_timer<&Type::Expired>()` without a global owner pointer. Separate objects
can use the same member independently; repeated requests for one pair replace
its pending timer. Bound objects must outlive pending and in-flight callbacks.
Callback identity relies on distinct function addresses. Do not enable unsafe
linker folding such as `--icf=all`; this also affects plain function callbacks.
The supplied host and ARM builds do not request that option.

Timers still execute in interrupt context. Delays accept only integral chrono
durations (`core::Microseconds` for `Time` values); invalid conversions are rejected without changing
pending work. Zero timer delays are invalid. Valid pre-run timer requests return
`not_running`; pre-run *task* schedules are retained instead. See the
[application guide](applications.md) for examples and conversion rules.

`init()` and `run()` return statuses marked `[[nodiscard]]`.
`initialization_failure()` retains the first failure's status, module, and stage,
including with logging disabled; a null module identifies registration validation.
The STM32 application saves this snapshot and `app::last_status` before halting.

## Commands

Include `core/command/command.hpp` and expose a constexpr descriptor array:

```cpp
class Motor : public core::Module<Motor, Event> {
 public:
  static constexpr const char* name() { return "motor"; }

  static constexpr auto commands() {
    return std::array{
        TASUKI_COMMAND(Motor, SetSpeed, "speed", "Set motor speed",
                       core::arg("speed").range(0u, 100u))};
  }

  core::Status SetSpeed(std::uint32_t speed) {
    I_("requested speed: {}", speed);
    return core::Status::ok;
  }
};
```

`TASUKI_COMMAND` captures `SetSpeed` as both the member-function pointer and its
logging name. Logs from this handler identify `motor.SetSpeed`. Task and command
arrays default to empty; command-only modules need no task. `static constexpr
name()` is the default name for a type's instances. A type that can be registered
more than once forwards an instance name to the protected `core::Module(const
char*)` constructor, e.g. `Sensor left{"left"}, right{"right"}`; logs, statistics,
initialization failures and command routes then use `left`/`right`. Distinct
module types must have distinct default names (checked at compile time). Instance
names must be nonempty and unique ignoring ASCII case; the scheduler checks this
at `init()`, before any hook runs, and returns `duplicate_name`.

Construct `CommandDispatcher dispatcher(modules, scheduler)` using the same
`ModuleList` supplied to the scheduler. Call `dispatcher.dispatch(line)` from a
normal scheduled task or event callback, after initialization. The application
collects complete lines and serializes inputs. Interrupt-time dispatch is rejected,
and dispatch before `run()` or after shutdown returns `not_running`.

`motor speed 100` calls `SetSpeed` with just `100`. Matching ignores ASCII case:
an exact name wins, otherwise a unique prefix is accepted. Commands route by
instance name; override `static constexpr const char* command_prefix()` to give
every instance of a type one fixed route. Routes and command names allow ASCII
letters, digits, `_`, and `-`. Duplicate commands within a module, invalid callback
metadata and a fixed route of `help` fail compilation. Instance routes are checked
when sources are bound (`bind_sources()` or `validate()`): an invalid route returns
`invalid_argument`, a duplicate returns `duplicate_name`, and no source is bound.
`Application` performs that check before any module's `init()`.

Double quotes group whole arguments, including empty arguments; mixed forms such
as `ab"cd"` are invalid. Backslash escapes quotes and backslashes; other sequences
remain literal. Typed handlers receive converted values after argument-count,
type, and inclusive-range validation. Declare one `core::arg("name")` per
parameter; add `.min(value)`, `.max(value)`, or `.range(low, high)` for numeric
constraints. Trailing `std::optional<T>` arguments become `std::nullopt` when
omitted. Metadata mismatches fail compilation. The adapter supports integral
types, `float`, `double`, `bool`, enum choices, and borrowed `std::string_view`, plus trailing
optional forms. It consumes whole tokens and rejects numeric overflow, floating
underflow, NaN, and infinity. Integers accept decimal and explicit `0x`/`0b`
prefixes; leading zeros stay decimal. Floats accept decimal/scientific notation.

Strict booleans accept exactly `true` and `false`. `.friendly()` accepts
case-insensitive `true/false`, `1/0`, `on/off`, `yes/no`, `enable/disable`,
`high/low`, and `set/clear`; unknown values are rejected.

Enums declared with `TASUKI_ENUM` automatically provide choices for
`core::arg("mode")`, including `std::optional<Enum>` parameters. To customize
labels or select a subset, declare a static constexpr `std::array` of
`core::EnumChoice{"label", Enum::value}` and use `.choices<table>()` on the
argument. Actual enum values are preserved, including sparse/negative values.
Tables must be nonempty and names must be nonempty and unique ignoring case;
table/handler enum mismatches are compile errors. Distinct labels may alias the
same value. Matching uses the routing lazy matcher: exact matches win, otherwise
one unique case-insensitive prefix is accepted. Unknown choices return
`not_found`, ambiguous ones return `ambiguous_match`, and neither invokes the
handler. Quoted empty strings do not count as omitted optional arguments.
Help shows the choices and errors identify the failing argument.

Handlers needing custom syntax can instead receive `CommandArguments`, a
`std::span<const std::string_view>` valid only until they return, and validate
their own arguments. Register raw handlers without argument descriptors.
Typed text views have the same borrowed lifetime. Nested calls on the same dispatcher return `busy` and preserve
active views. Inputs need no terminating NUL; embedded NUL bytes are rejected.

Defaults are 256 input bytes and 8 tokens, counting the prefix and command.
To customize, use `CommandDispatcher<Event, decltype(modules), 512, 24>`.
Compile-time declarations allow at most six parameters, independently of the
dispatcher token capacity. A shared static table holds compact descriptors and
metadata only for actual parameters; help and dispatch reuse it. Numeric bounds
and choice policies share a variant, while type labels remain shared string pointers.
Range bounds are supported for integers up to 32 bits and `float`; unbounded
64-bit integer and `double` parsing remains available. These restrictions also
apply to optional parameters. The six-parameter limit does not restrict raw
handlers, which use the dispatcher token capacity. Overflows reject the complete line without invoking a handler. Specific results
are `parse_error`, `ambiguous_match`, `line_too_long`, and `too_many_arguments`;
unknown names return `not_found`. Handler results propagate unchanged. Typed
argument failures emit one specific diagnostic with the status, without a second
generic command-error line.

`help` lists the complete tree, short descriptions, and typed parameter
names/types (`<required>` or `[optional]`). `motor` or `motor help`
lists that module's commands; extra arguments to help are errors. All help and
errors use ordinary best-effort buffered logging under `core.command`. Output
buffer overflow and filtering apply just as for statistics tables; increase the
logger's capacity if the default cannot accommodate a full tree.

Build and run the host console example with:

```sh
python3 tools/app.py setup build/console --app examples/console
meson compile -C build/console
./build/console/console
# Try: help, console echo "Hello World", console exit
```

The hello and system examples keep their passive modules at file scope. Their
platform, logger, and scheduler remain local to `main()`: constructing the host
platform starts its timer thread, and local lifetimes keep startup and shutdown
explicit. The host console example keeps its platform, modules and stdin/stdout
stream (`platform/host/stdio_stream.hpp`) at file scope and builds its logger and
Application in `main()`; the stream's reader thread starts and joins in `main()`.

It runs the shared console (`terminal`) over stdin/stdout: the reader thread
copies stdin into a bounded ring, and the console's scheduled task dispatches
complete lines. `console exit` requests shutdown and log flushing. EOF only ends
input collection and does not stop the scheduler.

## Payload events

Declare an application variant and register only the payloads each module handles:

```cpp
#include <cinttypes>
#include "core/schedule/module.hpp"

namespace core = tasuki::core;

struct ButtonPressed { std::uint8_t button = 0; };
struct TemperatureChanged { float celsius = 0; };
using Event = std::variant<ButtonPressed, TemperatureChanged>;

struct Controller : core::Module<Controller, Event> {
  static constexpr const char* name() { return "controller"; }

  static constexpr auto events() {
    return std::tuple{TASUKI_EVENT(Controller, OnButton)};
  }

  void OnButton(const ButtonPressed& event) {
    I_("button {}", event.button);
  }
};

// From a module callback; excludes this module from the broadcast:
// scheduler().post(ButtonPressed{1}, this);
```

`TemperatureChanged` is ignored by this controller. To handle the full variant,
override `void on_event(const Event&)` and call `std::visit` instead of registering
`events()`. These two styles are mutually exclusive. Named handlers log under
`controller.OnButton`; a custom visitor logs under `controller.on_event`.

Posting copies the payload into the fixed-capacity event queue, including from
interrupts. Receivers borrow it only for the duration of their callback. Payloads
must be unique variant alternatives, trivially copyable and nonthrowing default/
copy constructible and copy assignable. The variant must be trivially copyable.
Use small owned payloads; views and pointers require separately managed lifetimes.
Queue storage scales with the largest alternative. Sender exclusion, unspecified
recipient ordering, and overflow reporting are unchanged. Use
`core::NoEvent` (an alias for `std::variant<std::monostate>`) for an application
with no events. `Module<Worker>`, `make_scheduler(...)`, and
`make_application(...)` default to that type.

## Named application capacities

```cpp
auto app = core::make_application<Event, core::Capacities{.events = 64}>(
    platform, modules, logger, sources);
```

The fields are `events`, `timers`, `line`, and `arguments`, defaulting to
32, 16, 256, and 8. `yield_depth` defaults to 4 active task callbacks
(including the outer task); values 0 or 1 disable nested task dispatch.
Command capacities apply only with command sources.
For event-free applications omit the event argument:
`make_application<core::Capacities{.events = 64}>(platform, modules)`.
Both capacity-first (optionally followed by Event) and Event-first forms are
available. Logger overloads enforce the complete
`LoggerFor<L, P>` contract. Low-level `make_scheduler` numeric capacities are unchanged.

## Command storage measurements

With the ARM toolchain and H563 debug (`-O0`) configuration, enabling logging,
UART, USB, networking, and TCP, commit `88f03b5` reduced ELF text+data from
332,292 to 325,276 bytes and BSS from 162,008 to 161,944 bytes. These are build
measurements, not hardware validation or release-optimization measurements.

Argument metadata is 28 bytes on ARM (previously 40); a compact command descriptor
is 32 bytes. The six-parameter declaration builder is 192 bytes, but the dispatcher
stores only the compact descriptors and actual argument entries. Help and dispatch
share those entries. Type labels remain shared string pointers: replacing them
with tags made individual records smaller but increased this firmware's code size.

## Migrating commands with many raw arguments

The default changed from 16 tokens to 8, **including raw `CommandArguments`
handlers**. Module and command names consume two tokens, so ten raw arguments
require at least `.arguments = 12` in the application's `Capacities`, or a token
capacity of 12 on a directly constructed `CommandDispatcher`. Otherwise dispatch
returns `too_many_arguments` without invoking the handler. Typed handlers remain
limited to six parameters even with a larger token buffer.

Bounds on 64-bit integer or `double` parameters are compile errors. Use a 32-bit
integer or `float`, or parse the wide value without bounds metadata and check its
range inside the handler.

## Named enums

`lib/core/enum/enum.h` generates scoped enums, `constexpr enum_name()` overloads,
and `enum_choices()` name/value tables
from a single list, with no allocation or separate string table to maintain:

```cpp
#define APP_STATES(X) X(idle) X(running) X(failed, 10)
TASUKI_ENUM(State, std::uint32_t, APP_STATES)
#undef APP_STATES
// enum_name(State::failed) returns "failed" (const char*).
```

Declare these at namespace scope. Lookup works through ADL; explicit sparse or
negative values are supported, duplicate-value aliases are not. Values without
a named enumerator return `"unknown"`. `tasuki::core::Status` uses this mechanism,
and command diagnostics print status names instead of numeric values.

## Log format

The timestamped log line is
`[ddd:hh:mm:ss.mmm] L module.function: message`,
with the context left aligned in 22 columns. Names longer than that are
ellipsized for display; records retain their full names. Days expand past three
digits after 999 days. `tasuki::core::LogPrefix<Width>` supplies the shared prefix
formatter; subscribers still choose the output and line ending. Warnings, errors
and fatal records end with their source location, ` (file.cpp:123)`
(`core::LogLocation`), which leaves the prefix and the message where they were.

A console writes diagnostic lines that way. A command's own reply is shorter
by default: the command line marked `> `, the reply bare, its warnings and
errors marked `! `. `log format timestamped` switches one session to the
timestamped line, and an app's `console` node can make that the default (the
bench fixtures do); see [IO-015-19](../spec/io.md#io-015-19).

Log arguments print 64-bit integers in full, in decimal or hex, so statistics
counters need no special handling; `core::LogAverage(total, count)` shows a
one-decimal average with integer arithmetic.

## Fake time and host interrupts

The fake platform defaults to automatic advancement. When idle it advances to the
next task or timer deadline. `Platform::Advancement::manual` in
`tasuki::platform::fake` lets a test advance time with `advance(microseconds)` or inject an interrupt explicitly. Due timer callbacks
run synchronously in simulated interrupt context before advancement returns.
An indefinite wait requires an external simulated interrupt in either mode.

Both platforms expose `interrupt(callback, context)` to test/application adapter
threads. It executes the handler synchronously, serialized with other handlers.
Callbacks can schedule tasks, post events, operate timers, and log. They must not
call `run()` or directly dispatch module callbacks. Nested interrupt injection is
rejected. Host timer expiry uses a dedicated thread and the same interrupt domain.

The internal idle/notification hooks use a retained generation counter. They are
platform implementation details, not an application wake API. Real-time host
blocking is not an MCU power state: both sleep and awake-wait use host notifications.
Fake-time tests distinguish and exercise both scheduler paths.

## SPI/I2C HAL

`tasuki-hal` exposes callback-based controller/master transactions, borrowed
aliased device handles, and a polling completion helper. SPI uses eight-bit
words and GPIO chip selects; I2C uses unshifted seven-bit addresses.
See [SPI/I2C API and wiring](spi-i2c.md) and the
[platform contract](../spec/platforms.md#plat-006).

## Background work

Use `TASUKI_BACKGROUND(Worker, Chunk)` for a task you schedule explicitly, or
`TASUKI_BACKGROUND_PERIODIC(Worker, Chunk, 10ms)` to run one bounded chunk
in spare time at least 10 ms after the preceding start. See
[dispatch ordering](../../PROJECT.md#core-013) and
[task timing statistics](../../PROJECT.md#core-015) for fairness
and for observing a task waiting for its first turn.

A command's reply has to fit its port's reply budget (half a kilobyte or so
on a small board). For anything longer, write the report as ordinary log
calls and list it: Tasuki runs it as a job and sends it a line at a time as
the port has room.

```cpp
core::Status List(core::CommandArguments) {
  return scheduler().list<&Lister::Rows>(*this);  // busy while one is going
}

void Rows() {
  for (std::size_t row = 0; row < 200; ++row) {
    I_("row {}", row);
  }
}
```

The built-in `help`, `board stats` and `io signals` work this way. For other
work you start from a command and finish in pieces, use a job: it needs no
task slot, and a step's `I_` returns `Status::full` when its line didn't fit,
so the step can stop there and return `JobStep::log_full` to try again once
there's room. See [listings and jobs](../../PROJECT.md#core-014).

## Cooperative task yielding

To wait inside a task, follow the [yield guide](yield.md). Consult the
[scheduler contract](../../PROJECT.md#core-006) for return values,
reentry and accounting. Compare self and nested durations when investigating
a long callback.

## Peripheral drivers

The optional `tasuki-drivers` dependency adds peripheral drivers over the HAL.
`lib/drivers/mcp3425.h` provides `tasuki::drivers::Mcp3425`. The H563 bench
fixture (`-Dfixture=bench-h563`) adds it to the description with the `probe_V` signal
(`io read probe_V`); the `io` runtime supplies `io scan`, `io stats`,
`io reset` and the signal commands. See [SPI/I2C](spi-i2c.md) for wiring and recovery
semantics.
