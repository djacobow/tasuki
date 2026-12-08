# Utilities, functions, and portable services

Part of the [specifications](README.md), which lists them all and how they
relate to the design documents.

## Contents

- [SVC-001 Scope](#svc-001)
- [SVC-002 Machine checks](#svc-002)
- [SVC-003 Optional networking](#svc-003)
- [SVC-004 Bootloader, OTA, and reliability services](#svc-004)
  - [SVC-005 Versions, compatibility and persistent boot state](#svc-005)
  - [SVC-006 CRC service](#svc-006)
  - [SVC-007 Watchdog and application health](#svc-007)
  - [SVC-008 Retained fault diagnostics](#svc-008)
  - [SVC-009 OTA engine and streaming](#svc-009)
- [SVC-010 OTP storage](#svc-010)
  - [SVC-011 Records and cached access](#svc-011)
  - [SVC-012 OTP console commands](#svc-012)
  - [SVC-013 OTP storage implementation](#svc-013)
  - [SVC-014 Command adaptation and composition](#svc-014)
- [SVC-015 Filesystem service](#svc-015)
- [SVC-016 TCP file transfers](#svc-016)
  - [SVC-017 File transfer wire format (version 1)](#svc-017)
- [SVC-018 SSD1306 display](#svc-018)

<a name="scope"></a>
<a name="svc-001"></a>

## SVC-001 Scope

<a name="svc-001-01" href="#svc-001-01">SVC-001-01</a> These components sit outside the scheduler. Their service contracts remain
portable through dependency injection. The currently supported hardware bindings
are listed in the [STM32 support matrix](stm32.md#stm32-003).

<a name="machine-checks"></a>
<a name="svc-002"></a>

## SVC-002 Machine checks

<a name="svc-002-01" href="#svc-002-01">SVC-002-01</a> The optional `machine-check` feature builds the self-test support and seals the
application image. The STM32 console example registers the `machine` module
when selected. Other apps register
`tasuki::machine_check::Module<tasuki::platform::stm32h5::MachineCheck, Event>`
with their scheduler. The module runs one phase per background turn, cycling through
registers, RAM and flash with a minimum of 10 ms between actual starts.
Normal work can delay any slice indefinitely. Compare snapshots from an
independent normal task to supervise progress.
`machine status` reports the phase, dispatched slices and successful register
passes. For RAM and flash it reports the address of the next chunk, successful
chunks and completed sweeps since reset. Its last row is the result, passing or
the failure, so the report keeps one layout as a listing
([CORE-014-07](../../PROJECT.md#core-014-07)). At the first failure the module
logs the error first, then the progress rows, so a logger short of room keeps
the record that names the failure
([CORE-023-03](../../PROJECT.md#core-023-03)). A mismatch or read failure stops the
scan and preserves the failing phase, status and cursor until reset.

<a name="svc-002-02" href="#svc-002-02">SVC-002-02</a> `machine.snapshot()` returns those values by copy. To supervise a background
checker, take a baseline at startup, then sample from an independent task at
the longest interval your application allows without a slice. For example,
with a 100 ms allowance, keep `previous = machine.snapshot()` across calls
and run this in the supervisor every 100 ms:

```cpp
const auto current = machine.snapshot();
const auto activity = current.activity_since(previous);
previous = current;
if (activity == tasuki::machine_check::Activity::starved) {
  report_starvation();  // Application policy.
}
```

| ID | Activity in the observation interval | Meaning |
| --- | --- | --- |
| <a name="svc-002-03" href="#svc-002-03">SVC-002-03</a> | `starved` | Zero slices ran in the interval, including when the checker has yet to run its first slice. |
| <a name="svc-002-04" href="#svc-002-04">SVC-002-04</a> | `deferred` | The checker ran, but no area advanced. A busy flash reader can produce this result. |
| <a name="svc-002-05" href="#svc-002-05">SVC-002-05</a> | `advancing` | At least one register pass, RAM or flash chunk, or sweep completed. |
| <a name="svc-002-06" href="#svc-002-06">SVC-002-06</a> | `failed` | A fault is latched. Inspect `failure` and `failed_check`. |

<a name="svc-002-07" href="#svc-002-07">SVC-002-07</a> Before the first dispatch, `slices` is zero. The difference between slice
counts gives the dispatch rate over a known interval. Compare individual
chunk and sweep counters to detect a single area falling behind, even when
the cursor returns to the same address. Apps that schedule slices themselves
can call `Scan<Backend>::tick(backend)` in their background task and use
`scan.snapshot()` from another cooperative task. This portable snapshot
reports offsets. The module also resolves them to `ram_address` and
`flash_address`. Take snapshots between slices on the same dispatcher.

<a name="svc-002-08" href="#svc-002-08">SVC-002-08</a> When the STM32 console example also includes `health`, it passes
`machine.health_check()` to the health module constructor. Other apps can
wire the same check. `health status` includes the machine-check result.
Before each feed, the watchdog checks for a latched fault. A failure blocks
trial confirmation, records the failing phase and status in retained memory,
and stops watchdog feeds. Busy slices are retried. A full RAM sweep can
extend beyond the normal trial confirmation delay. Starvation alone does not
block trial confirmation or watchdog feeds. Applications can impose a coverage policy.

- <a name="svc-002-09" href="#svc-002-09">SVC-002-09</a> **Registers.** The Cortex-M33 adapter writes register-specific patterns and
  their complements to R0–R12, LR and S0–S31, then checks every readback.
  It masks configurable interrupts across both patterns and restores the
  caller's interrupt mask. A pending
  lazy FP save defers the check. SP, PC and special registers are outside
  the pattern test.
- <a name="svc-002-10" href="#svc-002-10">SVC-002-10</a> **RAM.** On the H503, H533 and H563 Nucleo boards the checker walks from
  `_sdata` through static data and unused stack. Each slice takes up to the
  configured RAM chunk size. It masks configurable interrupts, makes and cross-checks two
  complementary copies in reserved scratch RAM, runs word-oriented March C-minus,
  restores and verifies the words even after a mismatch, and restores PRIMASK.
  The range ends below the sampled MSP by the configured stack guard, rounded
  down to a word boundary, to protect working frames and exception entry. The retained fault area, emergency stack and DMA storage
  precede the checked range. Place additional DMA or asynchronously accessed
  staging buffers in static storage with `TASUKI_MACHINE_CHECK_EXCLUDE`
  from `platform/stm32/machine_check/exclude.h`. This section is NOLOAD;
  initialize its contents before use. An NMI that returns must access only
  storage safe during the test. March exercises transitions and coupling
  within each chunk. To shorten interrupt latency, reduce the RAM chunk
  size. Each chunk must be restored before an interrupt handler can safely
  read or update its contents.
- <a name="svc-002-11" href="#svc-002-11">SVC-002-11</a> **Flash.** Each slice checks one configured block against its indexed CRC-32/ISO-HDLC
  using the H5 flash reader for both data and expected CRC. The reads and CRC
  calculation leave interrupts enabled during normal task execution. A busy controller
  defers the slice with its cursor intact. The post-link step covers the
  contiguous load image from the vector table through code, constants, padding
  and initialized RAM's flash copy, including a short final block. Four-byte
  little-endian entries follow the payload. A standalone image carries one
  table. Both A/B images carry the same pair of independently computed tables;
  the executing bank selects the matching one. A changed active table entry
  is detected when its block is checked.

<a name="svc-002-12" href="#svc-002-12">SVC-002-12</a> The following Tasuki Meson options take byte counts.

| ID | Option | Default | Supported values |
| --- | --- | ---: | --- |
| <a name="svc-002-13" href="#svc-002-13">SVC-002-13</a> | `machine_check_ram_bytes` | 1024 | Positive multiple of four. Two backups of this size must fit in the board's RAM alongside the application and its minimum stack. |
| <a name="svc-002-14" href="#svc-002-14">SVC-002-14</a> | `machine_check_flash_bytes` | 2048 | From one byte through the size of the linked flash region or A/B slot. The image and its tables must fit that region. |
| <a name="svc-002-15" href="#svc-002-15">SVC-002-15</a> | `machine_check_stack_guard_bytes` | 1024 | At least the H5 adapter's 1 KiB working and exception margin, and smaller than the linked stack. The remaining headroom is checked against the live MSP each RAM slice. |

<a name="svc-002-16" href="#svc-002-16">SVC-002-16</a> The linker reserves the two RAM backups outside the sweep. The flash phase
reuses that workspace to read successive portions of a single CRC block within
one task call. Each table occupies `4 × ceil(image_bytes / machine_check_flash_bytes)`
bytes, including an entry for a short final block. With the default blocks,
one table takes about 1/512 of the covered image. Larger RAM
chunks increase the interrupt-masked interval. Larger flash blocks reduce the
table size and increase the work in a flash slice.

<a name="svc-002-17" href="#svc-002-17">SVC-002-17</a> The sub-millisecond slice duration is a measurement target. `board stats`
reports the maximum elapsed time for `machine/Check` in microseconds,
including interrupts. This statistic combines all three phases. On a
Nucleo-H563ZI running the standalone UART console with health enabled,
the default 1 KiB RAM chunks and 2 KiB flash blocks
recorded a 665 µs maximum over 4,708 calls. That run used a 1536-byte stack
guard and completed two RAM sweeps and 41 flash sweeps. A separate run with
64-byte RAM chunks and 256-byte flash blocks recorded a 104 µs maximum over
30,685 calls. Injecting a bad first CRC entry exercised watchdog latching
and retained fault reporting after reset.

<a name="svc-002-18" href="#svc-002-18">SVC-002-18</a> To measure RAM interrupt latency on the same H563, a bench image read the
1 MHz TIM2 counter immediately after `cpsid i` and immediately before
restoring PRIMASK. It also sampled immediately outside those instructions.
Over two RAM sweeps with the default 1 KiB stack guard, the 1,252 full
1 KiB chunks held interrupts masked for 130–131 µs (130.1 µs mean).
The outer samples also peaked at 131 µs. With 256-byte RAM chunks, a
second two-sweep run measured 33–34 µs across 5,024 full chunks. These
figures include backup, March C-minus, restoration and verification.

<a name="svc-002-19" href="#svc-002-19">SVC-002-19</a> For another chip, implement the backend's register,
RAM-slice and flash-slice operations, supply its safe memory ranges and flash
reader, and enable its board after checking stack, DMA, cache and interrupt
behavior. The March routine, indexed CRC comparison and scheduler module are
shared.

<a name="optional-networking"></a>
<a name="svc-003"></a>

## SVC-003 Optional networking

<a name="svc-003-01" href="#svc-003-01">SVC-003-01</a> Networking lives outside core in `tasuki::net`, with pinned lwIP 2.2.1 in
NO_SYS mode. An application-owned service takes a driver and monotonic clock;
a thin CRTP module polls every 1 ms, processing at most four received frames
and servicing stack timeouts. PHY link polling occurs every 250 ms. Interrupts
never call lwIP. All packet and stack allocation uses fixed preallocated pools.
The first milestone supports Ethernet/ARP, IPv4, ICMP ping, UDP for DHCP, and
DHCP or application-configured static addressing. TCP provides a single-client
nonblocking byte-stream server for the console. IPv6, DNS, fragmentation, TLS,
and a general multi-client connection API are deferred. Future application
networking uses this separate library rather than extending SchedulerInterface.
Hardware-init failure leaves the remaining application operational and requires
reset to retry. Cable and DHCP recovery are automatic. `net status` reports link,
addressing, and counters. The `net` build feature is off by default, and builds
without it need no networking submodules.

<a name="svc-003-02" href="#svc-003-02">SVC-003-02</a> The optional TCP console port (`net::TcpStream`, `lib/net/tcp_stream.h`) is a
byte stream served by the shared console alongside UART and USB, and listens on
port 1000 by default. A second connection is
reset while the first remains active. All commands use the existing dispatcher;
TCP callbacks only buffer bytes. Disconnect, peer FIN, or link loss discards
partial input and queued output; half-close is not supported. The next client
is a new connection, so its console session starts afresh (IO-015-20). Fixed 4 KiB RX and 8 KiB TX buffers bound storage. RX uses
TCP flow control. A direct TCP write that exceeds available space fails as a
unit. Its reply budget is 4 KiB; console output follows the
[byte-stream contract](io.md#io-015).
Disconnected output is not retained. The protocol is plain TCP, without Telnet
negotiation, authentication, or encryption, and relies on local terminal echo.
Omitting the `tcp` feature removes the TCP console port without disabling networking, UART, or USB.


<a name="svc-003-03" href="#svc-003-03">SVC-003-03</a> Shared port-agnostic console helpers belong in `lib/console/`, namespace
`tasuki::console`, with an explicit Meson dependency. `BufferedOutput` serves
asynchronous UART/USB transmission. A common CRTP console module handles task
scheduling, dropped-line reporting, command logging/dispatch, and independent
source/subscriber registration. `console::Console<Event, Platform, N>` (module
name `terminal`) serves any subset of `io::stream::Stream` byte streams through
`console::StreamSet`; stream providers retain connection, echo, and I/O rules.
Prefer application ownership and borrowed callback contexts over singleton
objects. HAL/middleware APIs without user context may use a minimal callback
routing pointer, with teardown quiescing hardware before detaching it. lwIP's
global stack constraint does not justify a generic singleton guard.
The console processes at most one completed line per invocation and at most 512
input bytes per port, so a full-length command line is taken in one call. It consumes borrowed spans without shifting remaining bytes. Bytes
after a newline remain for subsequent commands, partial lines persist between
invocations, and CRLF may cross chunk boundaries. No additional TCP command
queue is required.

<a name="svc-003-04" href="#svc-003-04">SVC-003-04</a> Each stream of a `console::Console` is a console port (`core::ConsolePort`,
[CORE-005-03](../../PROJECT.md#core-005-03)). A console module's `get_line()`
returns the next complete line (`std::optional<console::InputLine>`) with its
session as `reply_to`: the port of the stream it came from and that stream's
current connection; the console module enters that session before logging the `> line` record and
keeps it through dispatch and the command, so the echo and the command's
replies go to that stream alone ([IO-015-16](io.md#io-015-16)). It takes a
line only while the stream has room for a whole reply (IO-015-17), and
`replied()` (optional for other console modules) ends the reply's budget once
the command returns.

<a name="svc-003-05" href="#svc-003-05">SVC-003-05</a> `console::Console` has two commands, routed `log` whatever the module's
name, so a program has one `Console`. Each changes the settings of the session
it runs in, until that session's stream connects again
([IO-015-19](io.md#io-015-19)): `log level LEVEL` (`debug`, `info`,
`warning`, `error` or `fatal`) sets the lowest diagnostic level its port shows,
and `log format FORMAT` (`plain` or `timestamped`) its formatter; each replies
with the new setting, already in effect. Outside a session they fail with
`invalid_context`.

<a name="bootloader-ota-and-reliability-services"></a>
<a name="svc-004"></a>

## SVC-004 Bootloader, OTA, and reliability services

<a name="svc-004-01" href="#svc-004-01">SVC-004-01</a> Bootloader/OTA integration supports H563 and H755 M7, with host/fake tests.
H755 keeps the factory-installed M4 image fixed during M7 OTA. Components are optional,
allocation-free, and use injected platform services. Standalone applications
remain supported; boot control reports `unsupported` without a bootloader,
and OTA is unavailable. See the [STM32 flash layout](stm32.md#stm32-008)
and [platform/file flash contract](platforms.md#plat-027)
for hardware integration and simulation.

<a name="versions-compatibility-and-persistent-boot-state"></a>
<a name="svc-005"></a>

### SVC-005 Versions, compatibility and persistent boot state

<a name="svc-005-01" href="#svc-005-01">SVC-005-01</a> Application and bootloader have independent version stamps containing uint32_t
major/minor/build, Git commit ID, and dirty-tree flag. Major/minor are defined in
the application's top-level meson.build. CI supplies build through a Meson
option; local builds use reserved UINT32_MAX and display `local`. Omit timestamps
by default for reproducibility. Bootloader major/minor use the boot_version_major
and boot_version_minor options; version_build applies to both components. The
board version command prints application identity; the bootloader prints its own
identity on UART. CI checks generated stamps and the packaged OTA identity against
its build number. Images carry an application-defined product ID
and flash-layout revision; updater and bootloader reject mismatches. Use a
versioned image format with space for future signing; v1 integrity uses CRC only.

<a name="svc-005-02" href="#svc-005-02">SVC-005-02</a> The journal stores complete boot-state snapshots in append-only CRC-protected
records. Program the commit marker last in its own flash programming unit.
Preserve a valid committed snapshot while reclaiming either region. A separate
record sequence orders journal snapshots. A device-local uint64_t installation
counter advances only when a fully verified installation commits; aborted
uploads do not consume a number. Preserve it when replacing pending images or
erasing the inactive slot. Reject counter exhaustion rather than wrapping.

<a name="svc-005-03" href="#svc-005-03">SVC-005-03</a> Boot preference follows installation order, not firmware version. Reinstalling
identical or older firmware is a new installation. New OTA installations get
one trial. Durably mark the trial started before jumping; any reset before
confirmation, including power loss before the jump, rejects that installation.
Do not automatically retry it. The application explicitly applies its health
policy and calls confirm_image(). Confirmation is bounded and synchronous:
success means durable confirmation has been verified. It is idempotent without
another write when already confirmed. Errors are returned for application retry.

<a name="svc-005-04" href="#svc-005-04">SVC-005-04</a> Read and CRC-verify the full selected image from flash on every boot, including
confirmed images. A failed CRC prohibits booting it. Try another eligible image
only after validating it; rejected trials remain ineligible. If neither image
is eligible/valid, or no committed metadata state is recoverable, record the
failure, attempt bounded UART diagnostics, wait one second, and reset.

<a name="svc-005-05" href="#svc-005-05">SVC-005-05</a> ST-LINK installation erases all main flash and installs bootloader, a confirmed
application, and fresh metadata/history. OTP is untouched. Ordinary OTA never
rewrites the bootloader. Emergency application-driven bootloader rewriting is a
future possibility, not a safe or implemented v1 update path.

<a name="svc-005-06" href="#svc-005-06">SVC-005-06</a> The bootloader stays small. Reuse Tasuki services where helpful, including the
logger with explicit draining. UART only, matching application UART/baud, with
bounded best-effort output; UART failure never blocks a valid boot. No USB,
networking or command dispatcher is required in the bootloader.

<a name="crc-service"></a>
<a name="svc-006"></a>

### SVC-006 CRC service

<a name="svc-006-01" href="#svc-006-01">SVC-006-01</a> Use CRC-32/ISO-HDLC matching Python binascii.crc32() for chunks, images, and
metadata. Polynomial 0x04C11DB7 (reflected 0xEDB88320), initial internal register
0xFFFFFFFF, reflected input/output, final XOR 0xFFFFFFFF; `123456789` checks to
0xCBF43926 and empty input checks to zero. External incremental state follows
binascii's initial-zero convention. Each caller owns its state. Foreground
updates may use injected hardware; interrupt callers use software without
waiting for the peripheral. Updates synchronously process caller-bounded byte
spans, accepting arbitrary lengths/alignment. Test incremental partitions,
interleaved callers, and exact hardware/software agreement.

<a name="watchdog-and-application-health"></a>
<a name="svc-007"></a>

### SVC-007 Watchdog and application health

<a name="svc-007-01" href="#svc-007-01">SVC-007-01</a> `watchdog::HealthModule<Event, Platform, Hardware>` (`lib/watchdog/health.hpp`) is
the scheduler module applications register: heartbeat and task-progress checks,
retained failures, trial-image confirmation and the `health` commands. Hardware
is a policy type with static reliability services (watchdog driver, retained
fault record, failure recording, CRC backend); `platform/stm32/boards/health.hpp`
supplies the Nucleo one as `stm32::Health<Event>`. Host tests use an in-memory
policy (`tests/health`).

<a name="svc-007-02" href="#svc-007-02">SVC-007-02</a> Provide an optional generic watchdog module with injected hardware support
(STM32 IWDG). Start explicitly. Named application-provided checks run before
hardware enable and before every task-driven feed. First check/feed failure
latches its identity/status and prevents further feeds until reset, even if the
condition recovers. Failed pre-start checks also latch without enabling hardware.
Timeout and check/feed period are explicit chrono durations. Configure IWDG to
freeze while a debugger halts the CPU.

<a name="svc-007-03" href="#svc-007-03">SVC-007-03</a> In addition to the independent heartbeat, check every active repeating normal task's
completed count against its actual cadence: every iteration due more than the
completion allowance ago must have completed. Expose scheduler progress data to
an optional health helper, handling initial delays, cancellation, period changes,
rescheduling, statistics resets, and the checking task's unfinished invocation.
Resetting diagnostic statistics must not hide progress deficits. Latch failures
with task/module identity and expected/actual counts. This policy is optional
application health checking, not an unconditional core scheduler overload policy.

<a name="retained-fault-diagnostics"></a>
<a name="svc-008"></a>

### SVC-008 Retained fault diagnostics

<a name="svc-008-01" href="#svc-008-01">SVC-008-01</a> Reserve one fixed RAM record shared by bootloader/application, excluded from
startup clearing. Begin with magic, then format version, size, data, and CRC.
Store image identity and copied names/data, not pointers into an old image.
Latest failure wins. The application reads and explicitly acknowledges/clears
the record; the bootloader preserves it. Reset retention is supported; power-loss
retention is not promised.

<a name="svc-008-02" href="#svc-008-02">SVC-008-02</a> Capture HardFault, MemManage, BusFault, and UsageFault frames/status registers.
Validate frame accessibility and avoid logging from fault context. Reject frames
when exception stacking or a hardware stack-limit check failed, even when the
reported stack pointer is inside RAM. Preserve fault status without copying an
invalid frame. Record first,
then break if debugger control is enabled; otherwise reset. Resuming that
breakpoint proceeds to reset. Watchdog failures use the same retained record.

<a name="ota-engine-and-streaming"></a>
<a name="svc-009"></a>

### SVC-009 OTA engine and streaming

<a name="svc-009-01" href="#svc-009-01">SVC-009-01</a> Keep three distinct state-machine levels: transport chunks (initial maximum
1 KiB, one outstanding, CRC checked before use), package blocks with local
relocation records, and platform flash operations. Arbitrary transport boundaries
may split package records or contain multiple pieces; retain unconsumed bytes.
Do not buffer the whole image or relocation table.

<a name="svc-009-02" href="#svc-009-02">SVC-009-02</a> Durably invalidate the destination before its first erase. Erase only sectors
needed by the incoming image, one at a time as required; wait for completion
before programming that sector. Program in hardware write units and yield
between bounded steps. Pad a final partial write unit with 0xFF, excluding that
padding from the declared image CRC. Finally read flash incrementally to verify
the expected installed CRC before committing eligibility/installation counter.

<a name="svc-009-03" href="#svc-009-03">SVC-009-03</a> OTA is disabled initially and application-controlled. The console example exposes
`ota enable`, `ota disable`, and `ota status`; enablement is not retained across
reset. Require a confirmed running image before accepting uploads, preserving
its fallback while a trial runs. Accept unlimited replacement uploads before
reboot; replace only the inactive slot. Disabling an idle updater does not
invalidate an already completed installation.

<a name="svc-009-04" href="#svc-009-04">SVC-009-04</a> The host polls readiness, sends an offset/chunk/CRC, and waits while the target
processes it. Advertise limits and expected offset; no blocking flash work in
status handling. Reject a bad chunk CRC before programming and allow resending
that chunk. Flash erase/program errors or final readback CRC mismatch abort the
installation. Disconnect, explicit abort, disable during upload, or inactivity
timeout aborts without resume. New attempts restart from the beginning. An
in-flight hardware operation may finish before storage is reused. Host inactivity
timeout defaults to configurable 30 s, including partial chunks; device-side
erase/program/verification time does not count against it.

<a name="svc-009-05" href="#svc-009-05">SVC-009-05</a> Use versioned binary framing with explicit bounded lengths, fixed byte order,
and sequential offsets on a dedicated configurable TCP port (default 1001).
Allow one client connection and provision lwIP for OTA plus the existing port-1000
console port. Binary OTA never travels over the UART console port. Future console base64
or SD-card adapters feed the same transport-independent engine.

<a name="svc-009-06" href="#svc-009-06">SVC-009-06</a> A Python uploader takes target address and image path and reports progress and
errors. Optional --reboot sends a protocol request only after successful install
commit. An application-provided callback accepts/declines it; decline leaves the
image installed/pending and is reported distinctly. Reboot does not confirm it.

<a name="otp-storage-agreed-behavior-and-implementation-design"></a>
<a name="svc-010"></a>

## SVC-010 OTP storage

<a name="svc-010-01" href="#svc-010-01">SVC-010-01</a> Implementation status: the record codec, Store, optional module/commands and
persistent host FileOtp and injected bank-B FlashOtp emulator are implemented.
See [OTP usage guide](../guides/otp.md) for composition and test usage. H563 emulator HIL
covers factory/reset retention and bidirectional OTA. The real H563 OTP backend
is implemented with provisioning disabled by default. Guarded read/NMI behavior
has been tested on a previously provisioned H563. One explicitly authorized
write stored `dave_nucleoh563_sn001` in block 1 and verified its permanent lock;
all other blocks retained their fingerprints and locks. Read-only firmware was
restored and HIL verified retention through factory programming and reset.
The same adapter serves the H533 and H503; a read-only scan passed on the H533.
Further automated real OTP tests are read-only. Physical power-cut qualification remains deferred.

<a name="svc-010-02" href="#svc-010-02">SVC-010-02</a> Provide an optional OTP service outside the scheduler core, with injected
platform storage and CRC support. Constructors remain passive. During stage1,
the module initializes its injected backend, scans storage and populates
fixed-size RAM storage. It has no initialization dependency on other modules;
its backend and CRC support must be usable within its own stage1. Its stage2 is
a no-op. After successful stage1, the cache is available to every module during
stage2 without depending on module registration order.

<a name="svc-010-03" href="#svc-010-03">SVC-010-03</a> Begin with a persistent host file backend, following the FileFlash approach, so
development and repeatable tests consume no real OTP capacity.

<a name="svc-010-04" href="#svc-010-04">SVC-010-04</a> Read and write APIs are restricted to the scheduler thread, including module
initialization callbacks. No interrupt-context or concurrent host-thread access
is supported. Writes synchronously program and read back one block, verify the
record, and return the result; no background task or asynchronous completion API
is required for these infrequent provisioning operations.

<a name="records-and-cached-access"></a>
<a name="svc-011"></a>

### SVC-011 Records and cached access

<a name="svc-011-01" href="#svc-011-01">SVC-011-01</a> Treat the available OTP storage as ordered, fixed-size slots, with exactly one
record per hardware block. On H563 this gives 32 slots of 64 bytes each. Each
record structure occupies the entire block; do not pack multiple records into
one block or span a record across blocks. Each record has a type identifier,
size, and CRC32 header followed by its payload. The H563 record layout is:

| ID | Offset | Field | Size |
| --- | --- | --- | --- |
| <a name="svc-011-02" href="#svc-011-02">SVC-011-02</a> | 0 | Type identifier: enum class with std::uint16_t underlying type | 2 bytes |
| <a name="svc-011-03" href="#svc-011-03">SVC-011-03</a> | 2 | Payload length: std::uint16_t, counting payload bytes only | 2 bytes |
| <a name="svc-011-04" href="#svc-011-04">SVC-011-04</a> | 4 | CRC32: std::uint32_t | 4 bytes |
| <a name="svc-011-05" href="#svc-011-05">SVC-011-05</a> | 8 | Payload | 56 bytes |

<a name="svc-011-06" href="#svc-011-06">SVC-011-06</a> The record totals 64 bytes. CRC32 uses the existing Tasuki CRC32 convention
and covers the type, payload length, and all 56 payload bytes, in stored order,
excluding the CRC field itself. Fill unused payload bytes with 0xFF before
calculating the CRC using the intended final type identifier.

<a name="svc-011-07" href="#svc-011-07">SVC-011-07</a> Reserve type 0xFFFF as invalid/unwritten. Program the length, payload, and CRC
before programming the type field last as the completion marker. A record is
accepted only when its completion marker, length, CRC, and supported payload
validation pass. A type field still at 0xFFFF does not prove the block is unused:
partially programmed contents elsewhere in the block consume it. Unknown types
other than 0xFFFF remain subject to the skip-and-consume policy below. Readback
verification after the final type write is required before reporting success or
updating the RAM cache.

<a name="svc-011-08" href="#svc-011-08">SVC-011-08</a> Permanently lock each successfully programmed and verified block as part of the
write operation; locking is not deferred to a separate provisioning API. Verify
the lock before returning success for a newly written record. Each record uses
an entire block, so there is no remaining space in that block to preserve for
future writes. If record verification succeeds but permanent locking fails,
return an error and expose the verified new value in the RAM cache. The block
remains consumed. This keeps runtime reads consistent with the valid record
that initialization would find after reboot; do not fall back to the previous
value solely because locking failed.

<a name="svc-011-09" href="#svc-011-09">SVC-011-09</a> Initialization scans every potential slot, validates records, and loads valid
supported data into RAM. For a repeated type, the valid record later in physical
slot order replaces the earlier cached value. An invalid later record must not
replace a valid earlier value. Unknown record types do not fail initialization:
skip their contents and treat their blocks as consumed, preserving compatibility
with data written by newer firmware. Initialization also accepts a valid but
unlocked record, for example after a reset between programming and locking.
Cache its value, block identity and lock state, but do not program or lock OTP
during initialization. A later identical write retries only that block's lock.
Startup scanning is read-only with respect to OTP contents and permanent locks.
Record validity and precedence depend on contents, CRC and physical slot order,
not the lock bit. A valid unlocked record is usable; a locked corrupt record is
not. Consult lock state for locking/verification and to exclude locked blocks
from write candidates; being unlocked does not establish that a block is unused.
Public read accessors use the RAM cache rather than rereading OTP.

<a name="svc-011-10" href="#svc-011-10">SVC-011-10</a> If a block has a genuine recoverable ECC read error, record the problem, treat
the block as consumed, and continue scanning. It must not replace an earlier
valid cached record or become a write candidate. Failure to initialize or access
the backend as a whole fails module initialization. Expected ECC indications
from never-written OTP are distinct from genuine per-block read errors.

<a name="svc-011-11" href="#svc-011-11">SVC-011-11</a> For every supported record type, compare a requested write with the current
valid cached record of that type. If the type, payload length, and payload bytes
are identical and its block is locked, return success without programming or
consuming a block. If the valid cached record is unlocked, whether from a failed
lock operation or the initialization scan, an identical write retries only the
permanent lock on that existing block and verifies it. Do not rewrite data or consume another slot; return
success once locking is verified, otherwise return the lock error and retain
the verified cached value. These rules apply to all types, not only serial
numbers, and require no free slots. Compare contents rather than relying on
CRC equality. Deterministic padding and CRC make identical content an identical
stored row.

<a name="svc-011-12" href="#svc-011-12">SVC-011-12</a> Changed records append immediately after the highest consumed block, starting
at block zero when none have been consumed. Normal operation must use consecutive
blocks and create no gaps. A partial or failed write consumes its block rather
than creating a reusable gap. If externally produced contents contain an earlier
unused gap, do not backfill it: physical slot order must continue to represent
write order. Records never update a previously written record in place.
Distinguish never-used storage from a used slot containing invalid or partially
written data. A partially written or corrupt
block is consumed permanently and must never be reused. Initialization skips
such records and retains the latest earlier valid value for each type.

<a name="svc-011-13" href="#svc-011-13">SVC-011-13</a> After programming a record, read it back and verify it before updating the RAM
cache. If verification fails, return an error, preserve the previous cached
value, and leave the affected block consumed. A subsequent write uses a fresh
block. If a changed value needs a new record and no never-used block remains,
return core::Status::full without changing the RAM cache. Identical writes
consume no storage when all blocks are used, and succeed if the existing block
is already locked or the lock-only retry succeeds.

<a name="svc-011-14" href="#svc-011-14">SVC-011-14</a> The first and only implemented payload type is a serial number: ASCII text up
to the maximum payload capacity. Device keys and additional types remain future
work. On H563 the serial number may occupy all 56 payload bytes. The payload
length field gives its character count; no NUL terminator is stored. The RAM
accessor returns std::optional<std::string_view>, referring to the RAM cache.
If no valid serial-number record exists, initialization still succeeds and the
accessor returns std::nullopt. The application decides whether provisioning is
required. Accept 1 through 56 printable ASCII characters
(bytes 0x20 through 0x7E inclusive), including spaces. Preserve characters exactly;
do not trim whitespace. Reject empty strings, overlength values, control
characters (including NUL and DEL), and non-ASCII bytes before programming or
consuming a slot. Apply the same serial-number validation during initialization
before accepting a stored record into the RAM cache.

<a name="demo-commands"></a>
<a name="svc-012"></a>

### SVC-012 OTP console commands

<a name="svc-012-01" href="#svc-012-01">SVC-012-01</a> Provide commands to show the cached serial number and report the backend,
consumed/remaining slots and error counts. Setting the serial number uses an
explicit serial set subcommand with two required string arguments: the proposed
serial number and its confirmation. Compare the parsed strings exactly,
including whitespace and case. If they differ, return core::Status::invalid_argument
without programming data, retrying a lock, consuming a slot or changing the RAM
cache. Matching values must still pass the normal serial-number validation.
There is no single-argument setter shortcut.

<a name="svc-012-02" href="#svc-012-02">SVC-012-02</a> The setter is otp serial set "ABC 123" "ABC 123". The command namespace is
otp, separate from ota firmware updates. The read/status commands are otp serial
and otp status. The serial command adapter handles the explicit set form as
described below, using the existing dispatcher tokens.

<a name="implementation-design"></a>
<a name="svc-013"></a>

### SVC-013 OTP storage implementation

<a name="svc-013-01" href="#svc-013-01">SVC-013-01</a> Keep the storage service in tasuki::otp (otp/), independent of the scheduler,
logger, commands and STM32 HAL. Provide otp::Module<Event = core::NoEvent> as a
thin optional Tasuki adapter. It owns no peripheral or global singleton: the
application constructs a backend, a Store with a borrowed driver and optional
CRC service, and then the module referring to that Store. Constructors only
store configuration/references. Module stage1 calls Store::init(); stage2 does
nothing. No periodic task is needed.

<a name="svc-013-02" href="#svc-013-02">SVC-013-02</a> Use the existing borrowed context/function-pointer DI idiom, without virtual
methods or heap allocation. The initial supported geometry is 32 blocks of
64 bytes; an incompatible backend fails initialization before any mutation.
Keep the geometry reported by the backend so another target's adapter cannot
silently inherit H563 assumptions. Not every part has OTP: the STM32H755 has
no user OTP area, so an H755 build rejects the OTP features; the H5 parts
(H563, H533, H503) share one adapter.

<a name="svc-013-03" href="#svc-013-03">SVC-013-03</a> The driver provides these synchronous operations:

- <a name="svc-013-04" href="#svc-013-04">SVC-013-04</a> init(): prepare/open the backend and validate its geometry.
- <a name="svc-013-05" href="#svc-013-05">SVC-013-05</a> inspect(block, result): return the 64 logical bytes, lock state and an enum
  describing unused, consumed/readable, or consumed/unreadable storage. A
  recoverable block error is represented in that result; a non-ok operation
  status means the backend could not reliably inspect storage.
- <a name="svc-013-06" href="#svc-013-06">SVC-013-06</a> program(block, record): program one fresh logical record, with the type field
  committed last. Return status and an attempted flag. Busy/rejected operations
  that never touch storage do not consume the next block. Once programming may
  have started, a failed attempt consumes it. No automatic data-write retries.
- <a name="svc-013-07" href="#svc-013-07">SVC-013-07</a> lock(block): idempotently apply the permanent lock. Store then inspects the
  block to verify the actual lock state; issuing a lock request is not proof.

<a name="svc-013-08" href="#svc-013-08">SVC-013-08</a> The backend owns physical programming order and the distinction between virgin,
programmed and unreadable storage. The Store owns record validation, CRC, append
position, equality checks and the RAM cache. There is no erase or arbitrary
reprogram operation in the public OTP driver. It does not expose raw mapped OTP
pointers to callers.

<a name="svc-013-09" href="#svc-013-09">SVC-013-09</a> Use explicit little-endian encoding rather than writing a compiler-dependent
struct representation. Define serial_number = 1 in the record type enum and
reserve 0xFFFF as the uncommitted value. Other identifiers are unknown types.
Verify the header offsets and 64-byte total at compile time. Check payload
length before using it; validate CRC over bytes 0..3 and 8..63, then validate
the supported payload. Require canonical 0xFF padding. All-zero, malformed,
uncommitted and checksum-invalid records are consumed but not cached.

<a name="svc-013-10" href="#svc-013-10">SVC-013-10</a> Store exposes init(), ready(), serial(), set_serial(string_view), and snapshot().
Before successful initialization, serial() returns nullopt and set_serial()
returns not_running; ready() distinguishes this from an initialized device with
no serial number. Repeated successful init returns already_initialized; an init
failure leaves the service unavailable. Returned serial views borrow fixed RAM
storage and are valid until the next verified value change or Store destruction.
Lock-only retries and identical no-op writes do not invalidate a view. Never
return a view into driver staging storage or mapped OTP.

<a name="svc-013-11" href="#svc-013-11">SVC-013-11</a> Stage a proposed value before mutation, including when it aliases the current
cached string. Invalid input and full/busy rejections leave cache and append
position unchanged. A failed programming/readback attempt leaves the previous
cache intact and consumes its target when the backend reports an attempt. A
verified new value replaces the cache before lock completion; lock failure is
reported separately without hiding that value. A reset during an operation may
leave a valid unlocked record; the next scan is authoritative.

<a name="svc-013-12" href="#svc-013-12">SVC-013-12</a> Use existing core::Status values: invalid_argument for bad values/confirmation,
full for exhausted append space, busy for unavailable shared hardware, io_error
for read/program/lock failures, timeout for bounded operation timeouts, and
checksum_error for mismatching record verification. Invalid backend geometry or
host-file format is incompatible. Status snapshots identify the failing phase
(scan, program, verify, lock), block and status so an io_error is diagnosable.
Error returns after mutation are explicitly not rollback guarantees.

<a name="svc-013-13" href="#svc-013-13">SVC-013-13</a> Snapshots use fixed-size value types, including backend identity, readiness,
consumed blocks, remaining appendable slots, invalid/unknown/unreadable block
counts, latest record's block/lock state, and saturating operation-error counters.
Report an anomalous earlier gap as unavailable for append, not free capacity.
An expected unwritten-OTP ECC indication is not counted as a genuine read error.
Counters are diagnostic data, not a tick-driven state machine.

<a name="command-adaptation-and-composition"></a>
<a name="svc-014"></a>

### SVC-014 Command adaptation and composition

<a name="svc-014-01" href="#svc-014-01">SVC-014-01</a> Keep the command dispatcher unchanged. Register otp serial as a raw-arguments
command adapter, with a normal typed no-argument otp status command. Serial
accepts exactly zero arguments (read) or three arguments (literal set, value,
confirmation). Validate this grammar and exact string equality before calling
Store::set_serial. All strings come from the existing dispatcher tokenizer;
there is no second splitting/quoting implementation. Do not accept a single-value
shortcut. Help explicitly prints both forms and the confirmation requirement.

<a name="svc-014-02" href="#svc-014-02">SVC-014-02</a> The adapter is the only raw command boundary; service accessors/setters remain
typed. Include quoted spaces, escaped quotes, and maximum-length serial numbers
in command tests. Two maximally escaped 56-byte serials fit in the default
256-byte line buffer and the command uses five tokens, within the default eight.
Keep logging/command availability orthogonal to the Store and backend.

<a name="svc-014-03" href="#svc-014-03">SVC-014-03</a> Use Meson composition files to select none, host file, H563 flash emulator or
H563 hardware backend; never silently fall back between them. On the H563, the
console example's OTP testing selects the emulator explicitly. Real OTP
programming is a separate deliberate qualification step, after host and emulator
coverage. (The H755 has no OTP to
adapt.) File paths and injected objects outlive their
borrowers and remain valid for file-scope construction.

<a name="filesystem-service"></a>
<a name="svc-015"></a>

## SVC-015 Filesystem service

<a name="svc-015-01" href="#svc-015-01">SVC-015-01</a> The optional `lib/storage/` component owns no hardware. Its injected block-device
contract supplies readiness, capacity, synchronous reads and an exclusive mount
lease. An adapter may implement a synchronous read by pumping asynchronous HAL
completion with task-only yield. Accepted I/O must complete or time out before
borrowed buffers are released. All volumes are accessed on one execution thread;
same-volume re-entry fails immediately rather than waiting.

<a name="svc-015-02" href="#svc-015-02">SVC-015-02</a> FatFs is a pinned submodule, configured without heap allocation. Mounts are
read-only by default; an explicit read-write mount requires injected write/sync
callbacks. New-file creation never overwrites an existing file. Removal requires a
read-write mount, rejects directories, holds the volume guard across lookup and
unlink, and reports success only after metadata synchronization.
Application-owned volumes attach explicitly to a fixed C-ABI drive registry.
The optional module serializes requests in a one-shot worker and returns between
output records. Paths are copied before command dispatch returns. The initial
commands mount, unmount, list, preview, create and remove files; FAT12/16/32 and 512-byte sectors
are supported. The configuration permits four volumes, UTF-8 long filenames
and 32-bit sector addresses. Paths are volume-relative and limited to 255 bytes.
Drive prefixes and embedded NULs are invalid. Long-name buffers use the calling
stack. Formatting and exFAT are unsupported. See [storage](../guides/storage.md)
for setup and usage.

<a name="tcp-file-transfers"></a>
<a name="svc-016"></a>

## SVC-016 TCP file transfers

<a name="svc-016-01" href="#svc-016-01">SVC-016-01</a> The file service listens on TCP port 1002. Uploads, file removal, directory
creation and empty-directory removal require a read-write mount. Downloads
and directory listing accept either mount mode. Uploads use create-only
semantics. See the [file transfer guide](../guides/file-transfer.md) for client commands.

<a name="svc-016-02" href="#svc-016-02">SVC-016-02</a> One connection and one transfer are supported at a time. A transfer reserves
the filesystem against console commands and SD OTA until completion or cleanup.
Media I/O runs from a self-rearming task, allowing the underlying SD driver to
yield. No ISR performs filesystem operations. The TCP adapter copies and
consumes input before entering filesystem calls; borrowed network buffers never
survive a yield. A second client is rejected by the existing TCP server.

<a name="svc-016-03" href="#svc-016-03">SVC-016-03</a> Each upload chunk is acknowledged after writing it. Final success follows
size/CRC validation, sync and close. CRC32 checks the bytes passed to the
filesystem; use a download comparison or `ota init` to verify stored contents.
Downloads finish with a size/CRC acknowledgment after close. Chunk size is
1024 bytes; the last chunk may be shorter. Buffers are fixed, with no heap.

<a name="svc-016-04" href="#svc-016-04">SVC-016-04</a> Disconnect, protocol error, checksum failure, or 30 seconds without progress
aborts an unfinished transfer. Cleanup closes its file, removes a partial
upload, then releases the filesystem reservation. It never removes a file
whose create request was rejected. Cleanup failure is reported as
`cleanup_failed` and logged; a remaining file needs explicit `fs rm` on a
writable mount. Retries never overwrite it. Power loss cannot run cleanup;
FAT writes are not atomic. A disconnect after durable completion can leave a
complete file whose success acknowledgment the host did not receive.

<a name="svc-016-05" href="#svc-016-05">SVC-016-05</a> The inactivity deadline excludes time inside synchronous filesystem operations,
which have their own device timeouts. There are no automatic retries or resume.
Owners stopping the reusable module must call `stop()` and continue scheduler
dispatch until `stopped()` before destroying it or its filesystem. STM32 demo
shutdown remains terminal; normal transfers complete while the scheduler runs.

<a name="file-transfer-wire-format-version-1"></a>
<a name="svc-017"></a>

### SVC-017 File transfer wire format (version 1)

<a name="svc-017-01" href="#svc-017-01">SVC-017-01</a> All fields are unsigned 32-bit little-endian integers. A request or response
has a 24-byte header followed by up to 1024 payload bytes:

| ID | Offset | Request | Response |
| --- | --- | --- | --- |
| <a name="svc-017-02" href="#svc-017-02">SVC-017-02</a> | 0 | Magic `0x46534f44` (`DOSF`) | Same |
| <a name="svc-017-03" href="#svc-017-03">SVC-017-03</a> | 4 | Version `1` | Same |
| <a name="svc-017-04" href="#svc-017-04">SVC-017-04</a> | 8 | Operation | Status |
| <a name="svc-017-05" href="#svc-017-05">SVC-017-05</a> | 12 | Payload length | Payload length |
| <a name="svc-017-06" href="#svc-017-06">SVC-017-06</a> | 16 | Argument 0 | Offset, or total size for begin |
| <a name="svc-017-07" href="#svc-017-07">SVC-017-07</a> | 20 | Argument 1 | Running/final CRC32 |

<a name="svc-017-08" href="#svc-017-08">SVC-017-08</a> Send one request and wait for its complete response before sending another.
The parser accepts arbitrary TCP fragmentation. CRC is CRC-32/ISO-HDLC, with
initial value zero, matching Python `binascii.crc32`; empty files have CRC zero.

| ID | Operation | Payload | Argument 0 | Argument 1 |
| --- | --- | --- | --- | --- |
| <a name="svc-017-09" href="#svc-017-09">SVC-017-09</a> | 1: upload | UTF-8 path, 1–255 bytes, no NUL | Total file bytes | Expected CRC32 |
| <a name="svc-017-10" href="#svc-017-10">SVC-017-10</a> | 2: write | 1–1024 binary bytes | Current offset | 0 |
| <a name="svc-017-11" href="#svc-017-11">SVC-017-11</a> | 3: finish upload | Empty | 0 | 0 |
| <a name="svc-017-12" href="#svc-017-12">SVC-017-12</a> | 4: download | Path | 0 | 0 |
| <a name="svc-017-13" href="#svc-017-13">SVC-017-13</a> | 5: read | Empty | 0 | 0 |
| <a name="svc-017-14" href="#svc-017-14">SVC-017-14</a> | 6: list directory | Path (`/` for root) | 0 | 0 |
| <a name="svc-017-15" href="#svc-017-15">SVC-017-15</a> | 7: next directory entry | Empty | 0 | 0 |
| <a name="svc-017-16" href="#svc-017-16">SVC-017-16</a> | 8: remove file | Path | 0 | 0 |
| <a name="svc-017-17" href="#svc-017-17">SVC-017-17</a> | 9: create directory | Path | 0 | 0 |
| <a name="svc-017-18" href="#svc-017-18">SVC-017-18</a> | 10: remove empty directory | Path | 0 | 0 |

<a name="svc-017-19" href="#svc-017-19">SVC-017-19</a> Begin replies contain the total size and zero CRC. Write replies contain the
next offset and running CRC. Read replies contain up to 1024 bytes, the next
offset and running CRC. After receiving all file bytes, send one more read:
its empty reply confirms close/release and contains final size and CRC. Upload
finish similarly returns final size/CRC only after sync and close.

<a name="svc-017-20" href="#svc-017-20">SVC-017-20</a> Directory begin and mutation replies have empty payloads and zero offset/CRC.
Each `next` reply carries one entry: little-endian u32 kind (0=file, 1=directory),
u32 byte size, then the UTF-8 name without NUL. Directory sizes are not useful
and should be ignored. Header offset/CRC remain zero. An empty payload ends the
listing after close/release. Listing holds the filesystem lease across pages;
disconnect, invalid requests, and idle timeout close it and release the lease.
The Python listing iterator must be exhausted or its socket closed.

<a name="svc-017-21" href="#svc-017-21">SVC-017-21</a> Statuses: 0 `ok`, 1 `invalid`, 2 `busy`, 3 `not_ready`, 4 `read_only`,
5 `exists`, 6 `not_found`, 7 `io_error`, 8 `checksum_error`, 9 `timeout`,
10 `cleanup_failed`, 11 `denied` (wrong object type, nonempty directory, or
FatFs access denial). Close the connection on any error. Disconnect is also
how a client aborts an active transfer. This lab service has no authentication
or encryption, like the existing TCP console port and OTA transport.

<a name="ssd1306-display"></a>
<a name="svc-018"></a>

## SVC-018 SSD1306 display

<a name="svc-018-01" href="#svc-018-01">SVC-018-01</a> The reusable `drivers::Ssd1306` driver takes a HAL I2C device and owns a fixed
128×64 framebuffer. Requests progress through an asynchronous state machine;
callers tick it until completion and retain the driver throughout pending I/O.
Drawing is rejected during updates. The optional STM32 `ssd1306` feature adds
automatic 1 Hz status rendering alongside manual initialization, text,
test-pattern and clear commands, sharing the I2C controller's lease.
The status view quietly disables itself if initialization or transfer fails;
manual commands pause it until `display live on`. See [SSD1306](../guides/ssd1306.md).
