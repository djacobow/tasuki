# SPI and I2C

**Who needs this.** An application that describes its hardware in an
[IO description](../tutorial/05-io.md) never touches this layer: it names buses and chips,
and reads and writes signals. This document is for two other readers:

- **Driver authors** adding a chip: read
  [Device driver interface](#device-driver-interface), then
  [Add a new part](../tutorial/05-io.md#add-a-new-part) for the binding that makes the
  driver usable from a description.
- **Platform and board authors**, and applications wired without a
  description: read [Application wiring](#application-wiring) and
  [STM32 integration](#stm32-integration).

The fixture sections record how the hardware is set up and what has been
qualified on it.

The allocation-free `tasuki-hal` dependency provides controller/master SPI and
I2C transactions. It is separate from the scheduler: applications inject bus
backends, synchronization, and timing. SPI uses eight-bit words; I2C uses
**unshifted seven-bit addresses from 0x08 through 0x77**.

The [SPI and I2C HAL contract](../spec/platforms.md#plat-006) defines transfer ownership, completion and timeout behavior.

## Device driver interface

A portable driver holds a borrowed `hal::spi::Device` or `hal::i2c::Device`.
It need not know the concrete controller or the application's alias enum.

```cpp
#include "hal/spi/action.hpp"
namespace hal = tasuki::hal;
namespace spi = hal::spi;

// These objects belong to the driver and survive the entire transfer.
std::array<std::uint8_t, 1> command{0x9f};
std::array<std::uint8_t, 3> reply{};
std::array actions{spi::write(command), spi::read(reply)};
spi::Completion completion;

// `device` is supplied by application wiring.
auto status = completion.start(device, actions, std::chrono::milliseconds{10});
// Later, from a task:
if (auto result = completion.result()) {
  // result->status, result->completed_actions, result->actions
}
```

Alternatively, pass `spi::Callback::bind<&Driver::Completed>(*this)` to
`device.start()`. `Completed(const spi::Result&)` runs in interrupt context,
possibly before `start()` returns. Rejected submissions never invoke it. The
polling helper publishes immediate rejection as a ready result and never loses
an early completion. One task owns each helper; an interrupt publishes its
result. Reusing a pending helper returns `busy` without replacing its result.

The caller owns descriptors and buffers until completion. Do not change TX data
or descriptors, or access RX data, while pending. The callback receives the
original references and may reuse them to start another transaction immediately.
An exchange requires equal-length, nonoverlapping TX/RX buffers.

SPI actions are `write`, `read` (fill byte defaults to 0xff), `exchange`,
`pause(chrono_duration)`, and `check_response(bytes, expected, mask, idle)`.
The response check scans at most 32 previously received bytes, skips leading
idle bytes (default 0xff), and compares the first response under the mask
(default 0xff). Mismatch or no response ends the transaction with
`response_mismatch`; subsequent actions never start. It performs no bus I/O.
`poll_response(window, expected, mask=0xff, fill=0xff)` repeatedly clocks a
borrowed 1–32-byte receive window until its **last** byte matches under the mask.
It keeps CS asserted and requires an explicit transaction timeout; the deadline
never restarts. Each window counts as a read attempt, but successful polling
completes one logical action. Backend errors abort immediately.
`read_until(response, idle=0xff, maximum_bytes=0)` reads one byte at a time
until it differs from `idle`, preserving subsequent payload bytes for the next
action. The response span must contain exactly one byte. An explicit transaction
timeout is required; a nonzero byte limit also bounds the search, returning
`response_mismatch` on exhaustion. A zero limit relies on the deadline.
CS stays asserted across the list, including pauses and polling.
`idle_clocks(80)` is a standalone transaction: MOSI high, CS inactive, positive
multiple of eight clock cycles. Idle clocks count as a transaction, not a
read/write action. There is no internal transaction queue, retry or cancellation.

I2C data actions are `write` and `read`. Every action starts an addressed phase,
including repeated START between consecutive writes or consecutive reads. Only
the last action ends with STOP. Register addresses, if needed, are ordinary
bytes in the caller's write buffer.

`controller.probe(i2c::Address{0x68}, callback, optional_timeout)` probes any
valid seven-bit address without registering it or changing configured devices.
It uses the same controller exclusion, deadline, IRQ callback and cleanup rules
as other transactions. The address is copied; completion references a static
one-action descriptor. Probe counters belong to the controller, not a registered
device. A standalone `i2c::probe()` action can also target a registered device
through its ordinary handle. It sends an address in the write direction, then STOP,
without a data byte. Completion reports `ok` for ACK or `nack` for an absent
responder. Other errors remain errors, not evidence of absence. Probes count
as transactions but not read/write actions; ordinary empty reads/writes are
still invalid. Do not combine a probe with other actions. Scans exclude the
reserved address ranges, and a successful probe identifies a responder, not
its device model.


## Application wiring

### With an IO description

Most applications describe their buses and chips in an
[IO description](../spec/io.md) ([tutorial](../tutorial/05-io.md)) and get the wiring
generated:

- `gen::Io` holds one provider object per controller, with the device table
  taken from the description, and one driver object per chip.
- `gen::k<Device><Port>` constants give each consumer its handle index.
- The checker rejects duplicate pins, chip selects and I2C addresses before
  the build. Separate controllers can use the same I2C address.
- The `io` runtime module ([`lib/io/runtime.hpp`](../../lib/io/runtime.hpp))
  validates every node before any hardware setup, then initializes providers
  before the chips that use them. A node that fails, and every node that
  depends on it, is reported and left faulted; every other node still starts.
- The runtime resets a faulted I2C bus automatically, with a doubling backoff,
  including a bus held low at startup. When a bus recovers, the chips on it
  are told to re-establish their device state.

Board-specific facts stay in board code: the peripheral, IRQ numbers, kernel
clock, TIMINGR and pin setup are C++ traits such as
[`platform/stm32/boards/i2c1.hpp`](../../platform/stm32/boards/i2c1.hpp), which the
board's `board.io.yaml` names through `headers:`. Interrupt handlers are still
written by hand and call the generated member, for example
`components.io.i2c1.interrupt()` in `examples/stm32_console/irqs/i2c.cpp`.

### Hand-wired

Without a description, `hal::Controller<Backend, Timing, Critical, N>`
owns one physical bus's state and device configurations. Its constructor is
passive. Call `init()` before using its handles; with the Tasuki clock, start
transfers only after the scheduler is running.

Use `controller.device<0>()` after construction, or the static
`ControllerType::bind<0>(controller)` when wiring references without accessing
an unconstructed dependency, and pass the handles to drivers directly. A handle
remains borrowed: all controllers, backends, clocks and callback targets must
outlive their operations. Quiesce interrupts before destroying any of them.
Initialization and wiring are task-context operations performed before
transfers are allowed. Initializing attached devices, and resetting a faulted
controller, are then the application's job.

### Common to both

`hal::TasukiClock` in `lib/hal/adapters/tasuki.hpp` adapts scheduler timers. It can be
constructed with a platform reference alone and bound to a scheduler during
initialization, avoiding constructor prerequisites. Budget up to two pending
Tasuki timers per active controller, in addition to other application timers.
Timer exhaustion rejects a new request or aborts an accepted one safely.

Timeouts use exact, positive chrono durations. The automatic timeout is the
sum of pauses plus `max(10 ms, 4 * estimated wire time + 1 ms)`. Reset defaults
to 100 ms. Fractional microseconds and arithmetic overflow are rejected.
Controller `reset(callback, optional_timeout)` is asynchronous and does not
cancel active work: it returns `busy` while a transaction is pending.

Statistics are task-context-only synchronized samples of saturating 64-bit
counters; fields do not form an atomic multi-counter snapshot. Device and
controller snapshots/clears have independent epochs. Cleanup failure preserves
the original error and faults the controller until reset succeeds. The
controller's `faulted()` flag and cleanup/reset counters expose this condition.

## STM32 integration

Include `platform/stm32/families/stm32h5/bus.h` or `platform/stm32/families/stm32h7/bus.h`. These supply
`SpiBus`, `I2cBus`, `SpiConfig`, `I2cConfig`, `BusHardware`, and `BusCritical`.
The backends use CMSIS register definitions and bounded interrupt handlers;
they do not require the vendor SPI/I2C HAL source files.

The application supplies the peripheral pointer, IRQ numbers, GPIO-CS device
configuration, and clock configuration. `BusHardware::prepare` sets up clocks
and pins during task-time initialization. `reset` performs a bounded RCC reset
pulse, including after partial initialization; it must not poll or invoke
callbacks. For I2C, `idle` samples SCL and SDA. I2C also requires a board-validated
TIMINGR value and effective bus rate.

SPI selects a prescaler whose actual frequency does not exceed the requested
maximum. Supply the actual kernel clock frequency. GPIO chip selects are under
the backend's control. Larger SPI and I2C actions are split into hardware-sized
chunks without changing their public action boundaries.

Route the selected SPI IRQ, or both I2C event/error IRQs, to
`controller.interrupt()`. Use the same preemption priority as the timer IRQ;
the backends select the lowest priority, matching Tasuki TIM2. Different IRQs
must not concurrently execute this controller's completion delivery. IRQ wrappers
refer to explicit application-owned controller instances; there is no global
active-bus singleton.

Cleanup uses a peripheral reset rather than the vendor's polling SPI abort.
This stops IRQ-driven access to borrowed buffers without waiting. A low I2C line leaves the controller faulted after cleanup. There is no
implicit transaction retry. Explicit asynchronous `reset()` can recover the bus
when the board supplies `I2cRecoveryPins::operations()` as the optional final
`I2cBus` constructor argument. These pins must be the bus's actual, exclusively
owned SCL/SDA pins, with clocks/pulls/alternate functions prepared by board code.

Recovery disables the peripheral, temporarily selects open-drain GPIO, sends
up to nine recovery clocks if SDA is held low, then attempts STOP and checks
both lines. All outputs either pull low or release; they never drive high.
Low/high/setup/bus-free phases last at least 5 us; the controller advances the
machine with timer notifications at least 10 us apart, so other tasks and
interrupts continue. A stretched/held-low SCL waits for release within the
original reset deadline (default 100 ms). Nine clocks without SDA release
returns `faulted`; a deadline or timer-arm failure returns `timeout` or
`timer_error`. Every exit releases GPIO and restores the alternate function.
A healthy bus needs no recovery pulses. See [NXP UM10204, bus clear](https://www.nxp.com/docs/en/user-guide/UM10204.pdf).

The backend's bounded `reset()`/`finish()` and the board RCC-reset hook remain
nonblocking register operations. Optional `start_reset()`, `poll_reset(now)` and
`abort_reset()` hooks supply the longer recovery sequence to `Controller`.
The separate reset deadline remains armed throughout; failed recovery leaves
the controller faulted. Without supplied GPIO hooks, reset only reinitializes
the peripheral and checks idle, as before.

With recovery hooks, a low line at `init()` leaves an initialized but faulted
controller, so recovery can run after scheduler timers become available.
`needs_reset()` exposes this backend condition. The `io` runtime gives such a
bus one deferred startup reset from its first task; no transfer or GPIO pulse
runs during constructors or module initialization. Hand-wired applications
must explicitly submit reset when `faulted()` is true.
I2C remains interrupt-driven. The shared SPI backend accepts an optional injected
DMA engine; without one it retains the FIFO/interrupt path. H755's `Spi1Dma`
uses DMA1 stream 1 RX and stream 2 TX (DMAMUX requests 37/38), with FIFO enabled
and byte-sized transfers. Reserve both streams and route their IRQs to the
same controller as SPI1. UART's stream 0 remains independent.

Actions of at least 32 bytes use DMA in chunks of up to 512 bytes. Smaller
commands, token polling and tails use interrupts. The engine owns aligned TX/RX
staging in AXI SRAM: application spans may still reside in DTCM, which DMA1
cannot access. TX is copied/cleaned before starting; RX is invalidated/copied
only after both streams and SPI complete. Completion/timeout cleanup disables
DMA requests, stops both streams, deasserts CS and resets SPI. A failed stop
faults the controller; private staging prevents DMA retaining borrowed caller
buffers. Do not destroy/reuse the engine or its staging until it is quiescent.
H563's `Spi1Dma` uses GPDMA1 channel 1 RX and channel 2 TX (requests 6/7),
with byte-sized single beats and two private 512-byte buffers in ordinary
nonsecure SRAM. UART retains channel 0. Both DMA IRQs route to the SPI
controller. Stop suspends an enabled channel and waits for quiescence before
resetting that channel, with bounded polling; it never resets the DMA controller.
See [RM0481](https://www.st.com/resource/en/reference_manual/dm00733993.pdf)
for the GPDMA suspend/reset sequence.

## Nucleo SD fixture and validation

An SD card is an IO node (`tasuki/sd-spi`, `lib/storage/sd/card.hpp`) on an
SPI bus, with its chip select, mode 0 and its startup rate (at most 400 kHz)
as the attachment:

```yaml
devices:
  sd0: {compatible: tasuki/sd-spi, bus: {from: spi1, cs: mcu.PD14, mode: 0, rate: 400 kHz}}
```

The generator builds the bus as an `stm32::SpiController` (each attached
device's chip select, rate, mode and bit order; `dma: true` on the bus node
selects its DMA engine) and the card as a `storage::sd::SpiCard`, which owns
the `storage::sd::Session`, changes its device's rate between transactions
and resets the bus; the io runtime initializes and ticks both. The
application routes the bus's interrupts (SPI1, and its DMA channels) to the
controller (`io.spi1.interrupt()`), probes the card with
`io.sd0.session().request()` and passes `io.sd0.block_device()` to the
filesystem. The `sd` feature follows from the node (`implied_by`).

Select the bench that describes the SD reader. For example, configure the H563
with `python3 tools/app.py setup build/sd-h563 --app examples/stm32_console/console.io.yaml --fixture bench-h563`.
For H755, also pass `--board nucleo-h755zi-q` and select `--fixture bench-h755`. Both use SPI1 on PA5 SCK, PB5 MOSI and PD14 GPIO CS.
MISO is PG9 on H563 and PA6 on H755, selected by the board's `spi_board.h`
(SPI1's traits are in `platform/stm32/boards/spi1.hpp`).
The H755 AF5 assignments are listed in the [ST datasheet](https://www.st.com/resource/en/datasheet/stm32h755zi.pdf).
The kernel
clock is HSI/CKPER. Startup uses 250 kHz, and sector verification also uses
1 MHz (below the card's CSD maximum). The application must not assign these
pins or change CKPER to another source while using the fixture.

Run `sd probe` on a console port. It performs the SD v2 startup sequence, reports
OCR, reads CSD/CID (capacity, maximum clock, manufacturer ID, product, revision,
serial and manufacture date), and uses CMD17 for single-sector reads. The
current fixture requires SDHC/SDXC with CSD v2 and 512-byte block addressing;
older SDSC cards are reported as unsupported.

Every register/data block is checked with SD's CRC16. Sector 0 and each ordinary
primary partition's first sector are read three times at 250 kHz and three
at 1 MHz, comparing all 512 bytes against the slow baseline. MBR partition
ranges and overlaps are checked against card capacity. FAT12/16/32 is identified
from validated BPB geometry and cluster count, not a textual filesystem label.
A filesystem directly in sector 0 is also recognized. exFAT is reported as a
signature hint only; GPT and extended partition traversal are not implemented.
Unknown or malformed layouts are reported without attempting to mount them.

The `sd probe` command remains a read-only diagnostic. No sector
writes, formatting, mounting, directory traversal or filesystem consistency
checks occur within the probe. The optional `fatfs` feature adds a separate
[filesystem worker](storage.md) with `fs mount/ls/read/create/rm/unmount`. The fixed SPI action-list API keeps CS asserted for the command
and data capture. `lib/storage/sd/read.h` builds a shared sequence that reads R1
(with an eight-byte response bound), waits for the data token, rejects bad
responses before payload transfer, then reads only the payload and CRC. The
module's receive buffer is 516 bytes; the transaction deadline still bounds
an absent response. Both boards use DMA for sector payloads with the
`sd-dma` feature (on in the `storage` and `full` profiles);
omit the `sd-dma` feature to compare the interrupt-only path.
`sd stats` reports SPI/DMA IRQ entries, backend polls, DMA chunks and bytes
since startup (32-bit counters wrap; compare unsigned deltas). Poll counts are
not a CPU utilization measurement. A private fixture backend config copy allows speed
changes only between completed operations without introducing a general HAL
reconfiguration API.

`tests/sd_inspect/` tests CRC vectors, corrupt/truncated/error responses, CSD
capacity overflow, FAT type boundaries, invalid BPBs, partition bounds and
overlap. The formats follow the [SD physical-layer specification](https://www.sdcard.org/downloads/pls/)
and [Microsoft FAT specification](https://www.scs.stanford.edu/~zyedidia/docs/_other/fat.pdf).

`tests/hil/nucleo-h563zi/test_spi.py` requires this build option and a connected card.
Like other HIL cases, it factory-provisions main flash first. The inspection
and read-only filesystem cases never write the card or real OTP. A separate
file-creation case requires explicit opt-in; see [storage](storage.md). The
fixture card is an `SE32G` (manufacturer `0x03`, 30,436 MiB, maximum clock
25 MHz) with one FAT32 MBR partition.

Hardware coverage: repeated complete inspections at 250 kHz and 1 MHz pass on
both H563 and H755, as do the read-only filesystem case and, on H755, the
opt-in create/readback/remove cycle ([storage validation](storage.md#validation)).
Other SPI modes, rates above 1 MHz, signal integrity, media removal and write
power-loss behavior are unqualified. H755 I2C1 has
[SSD1306 scan and page-write coverage](ssd1306.md); H755 stuck-bus recovery is
unqualified.

## MCP3425 on the H563 bench

The NUCLEO-H563ZI's bench fixture (`bench-h563`) wires an MCP3425; build the
console example for that board with `--fixture bench-h563`. Connect I2C1 PB8 SCL,
PB9 SDA, common ground and suitable power to the MCP3425; external pull-ups
must bring both bus lines high. The pins use AF4 open-drain, with no internal
pull-ups. The ADC is `adc0` in `targets/fixtures/bench-h563.io.yaml`, on the
board's `i2c1` node (`platform/stm32/boards/nucleo-h563zi/board.io.yaml`). The board
traits in `platform/stm32/boards/i2c1.hpp` select HSI 64 MHz for I2C1 and
conservative Standard-mode TIMINGR `0xf0421317` (an 80 kHz nominal rate, SCL
below 100 kHz; waveform/rise-time qualification is not claimed). The checker
rejects a second claim on PB8/PB9 or I2C1.

Bus commands come from the `io` runtime ([IO specification](../spec/io.md)).
- `io scan [bus]`: address-only probes of `0x08`–`0x77` on every I2C bus, or
  the named node (`io scan i2c1`).
  - A 16-column, 8-row ACK map uses spaced hexadecimal column labels, `*` for
    ACK and a blank otherwise. Reserved positions remain blank.
  - Each bus has its own named map.
  - A bus error aborts that bus's scan explicitly, and scanning continues
    with the remaining buses.
  - A probe rejected as `busy` by another client's transfer is retried.
  - Only one scan or reset runs at a time.
- `io reset [bus]`: asynchronously recover every I2C bus, or the named one,
  and report a named outcome for each. Active client leases cause `busy`.
  The runtime also resets a faulted bus automatically, with a doubling
  backoff (`auto_reset`).
- `io read probe_V`: the MCP3425's latest 16-bit, gain-1 conversion in volts,
  with its age; the `probe_V` signal samples it every 200 ms through the io
  runtime (see [signals](../spec/io.md#io-016)). No scheduler task blocks.
- `io stats`: read/write/transaction/error counters for every IO node that
  keeps them, labelled by node path. Values above `UINT32_MAX` display as
  `4294967295+`; counters retain their full 64-bit values.
  Scan NACKs count as failed transactions, so they are expected in this output.

The `io` runtime initializes the buses, recovers faulted ones, and reserves
them for a scan, rolling back partial reservations on `busy`. The MCP3425 is
a generated `io` member, and the `probe_V` signal samples it: each transfer
is a single transaction and holds no lease across the conversion (a one-shot
conversion is unaffected by other traffic in between). A transfer rejected
as `busy`, during a scan for example, is retried by the signal layer on a
later tick. There is no separate ADC module or `adc sample` command.

`lib/drivers/mcp3425.h` provides the board-independent `drivers::Mcp3425` reader
through the `tasuki-drivers` Meson dependency (which depends on `tasuki-hal`),
using an injected `i2c::Device`. Its constructor is passive. One task calls
`request()`, then `tick(monotonic_microseconds)`, and inspects `result()`.
The reader owns its transaction buffers, starts a one-shot with `0x88`, checks
configuration readback, and polls ready at five-millisecond intervals. Bus
transactions have a ten-millisecond timeout; the conversion budget is 250 ms.
An expired conversion never releases buffers still owned by a HAL transaction.
There are no automatic error retries. Keep the reader alive until completion.

The fixture uses **seven-bit address `0x68`**, encoded on the wire as `0xd0`
(write) or `0xd1` (read). Sample scaling is 62.5 uV/LSB, truncated toward zero
for integer microvolts. See the [Microchip MCP3425 datasheet](https://ww1.microchip.com/downloads/aemDocuments/documents/OTH/ProductDocuments/DataSheets/22072b.pdf).

`tests/mcp3425/` exercises signed endpoints, repeated conversions, busy
responses, configuration mismatch, write/read NACKs, transfer and conversion
timeouts, and buffer lifetime. The host recovery suite covers SDA release after
0/1/3/9 clocks, failure after nine clocks, delayed/held-low SCL, timer failure,
abort at each waveform phase, reset reuse, probe/device address isolation, and
per-controller counters.

`tests/hil/nucleo-h563zi/test_i2c.py` factory-provisions main flash, then:
- resets and scans `i2c1` three times, checking that `0x68` acknowledges,
  and takes ten fresh `probe_V` readings after each scan (30 in all), with a
  running watchdog, no retained failure, no transaction timeouts and a
  stack/heap check at the end. Absent addresses count as failed transactions,
  so `io stats` failures are expected;
- interrupts an MCP3425 read so the ADC holds SDA low, checks that the MCU
  outputs are released, and recovers with `io reset`;
- interrupts a read again and checks that the runtime recovers the bus by
  itself, with no command.

It neither writes the SD card nor programs OTP. Repeated START,
physical clock stretching, higher bus rates and ADC accuracy against a
calibrated source still require separate hardware qualification.

Fake backends in `platform/fake/bus.hpp` accept borrowed scripts and record
fixed-capacity traces. `BusClock::take_due()` separates timer selection from
invocation so tests can deliberately deliver a stale alarm. Invoke callbacks in
the fake platform's interrupt domain. The fake controller lock and publication
tests also exercise concurrent host threads.

## Timeout cleanup and explicit recovery

A failed or timed-out transaction completes exactly once after bounded
cleanup. SPI disables DMA requests/interrupts, stops both DMA directions,
deasserts every CS and resets the peripheral. Completion returns the borrowed
buffers even when cleanup fails: DMA adapters must isolate them with private
staging. A cleanup failure faults the controller and rejects later starts;
only an explicitly requested successful controller `reset()` clears that fault.
Successful cleanup makes the bus reusable but does not establish the attached
device's protocol state. Neither the HAL nor the SD layer retries transfers.

SD I/O failure invalidates card readiness. Application policy decides whether
to attempt recovery; an interrupted write has an uncertain outcome and must
not be replayed automatically. Release the filesystem/OTA reservation, request
`sd reset` (SPI controller only), then `sd probe` (one card initialization and
read-only inspection), and finally `fs mount`. Reset and probe reject mounted
or otherwise leased media. A failed probe leaves the card unavailable; it may
require a physical card power cycle. No automatic recovery clocks or commands
are issued after a failed SD transfer.
