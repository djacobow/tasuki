# Boards

What each supported board provides, how to build the console example for it,
and how its console, clocks and USB are set up. Programming is in
[Programming STM32 boards](programming.md); the support matrix is in the
[STM32 specification](../spec/stm32.md#stm32-003).

## Building for a board

The board console firmware is the full console example, an app with its own
Meson project ([applications spec](../spec/apps.md)); `tools/app.py` configures it for
a board and Tasuki builds it as a subproject:

```sh
git submodule update --init third_party/STM32_USB_Device_Library
python3 tools/app.py setup build/console --app examples/stm32_console/console.io.yaml \
  --board nucleo-h563zi    # or another --board; --fixture, --features ...
meson compile -C build/console
```

Every board builds the same `stm32-console` app. Its ELF, HEX and BIN (and,
with the bootloader, slot B, the update package and the factory image) are
copied to the top of the build directory (`build/console/stm32-console.elf`);
`build/console/build-config.json` records where each artifact was built,
including the link maps ([what Tasuki builds](../spec/apps.md#app-009)). The board-specific CubeMX files and peripheral glue live in
`platform/stm32/boards/<board>/`; their Meson files contribute sources,
dependencies, compiler definitions, and a linker script to the firmware.
`tools/app.py setup` with another `--board` switches a build directory's board
(it configures the directory afresh; initialize the board's vendor submodules
first).

## NUCLEO-H503RB and NUCLEO-H533RE

The NUCLEO-H503RB (`--board nucleo-h503rb`, `platform/stm32/boards/nucleo-h503rb/`) has 128 KiB
of flash and 32 KiB of RAM. It supports the `uart` and `usb` features
and `ssd1306`, without a bootloader: the console ports are the ST-LINK
virtual COM port (USART3, PA4 TX / PA3 RX, 1,000,000 baud, GPDMA1 channel 0
transmit, as on the H563) and the USB-C port, and the SSD1306 is on I2C1,
PB6 SCL / PB7 SDA, at 0x3c. Its one user LED is `board led 1`. Both ports
have 1 KiB output buffers to fit the RAM (`kTxCapacity`, and `kUsbTxCapacity`
matched by the `usb` node's `tx_buffer` in its `board.io.yaml`).

```sh
python3 tools/app.py setup build/h503 --app examples/stm32_console/console.io.yaml \
  --board nucleo-h503rb --fixture bench-h503 --probe-serial <ST-LINK-serial>
meson compile -C build/h503 flash-openocd
```

The NUCLEO-H533RE (`--board nucleo-h533re`, the same MB1814 board with an
STM32H533RE: 512 KiB flash, 272 KiB RAM) is set up the same way, with the
same `uart`, `usb` and `ssd1306` support and 4 KiB output buffers; its UART
console port is USART2 (PA2 TX / PA3 RX), the board's default ST-LINK virtual COM
port. Each bench's SSD1306 is described by its fixture (`--fixture
bench-h503` or `bench-h533`), which also turns on `ssd1306`. The H533's
ST-LINK reports USB product ID `0483:3754`, which needs its own udev rule
next to the `374e` one the other boards use.

## NUCLEO-G0B1RE

The NUCLEO-G0B1RE (`--board nucleo-g0b1re`, `platform/stm32/boards/nucleo-g0b1re/`,
an STM32G0B1RE: Cortex-M0+, 512 KiB flash, 144 KiB RAM) is the first ARMv6-M
target. Its console has one port, the ST-LINK virtual COM
port (feature `uart`), USART2 PA2 TX / PA3 RX at 1,000,000 baud with DMA1 channel 1 transmit,
and nothing else yet: no USB connector, I2C, health or bootloader. The console
and logs run on hardware and pass the board's HIL suite
([STM32-003-14](../spec/stm32.md#stm32-003-14)). The board's probe is an older
ST-LINK/V2.1 (USB ID `0483:374b`): on Linux, OpenOCD needs a udev rule for it,
like the STLINK-V3's. Its vendor package is
the `third_party/STM32CubeG0` submodule (initialize `Drivers/CMSIS/Device/ST/STM32G0xx`
and `Drivers/STM32G0xx_HAL_Driver` inside it). Read-modify-write atomics, which
the M0+ cannot do in hardware, come from `platform/stm32/families/stm32g0/atomic.c` (PRIMASK
critical sections).

```sh
python3 tools/app.py setup build/g0 --app examples/stm32_console --board nucleo-g0b1re \
  --features uart
meson compile -C build/g0
```

## NUCLEO-H563ZI

Both boards run the same console commands: `help`,
`board led <1|2|3> <on|off|toggle>`, `board button`, `board stats`,
`board timer <microseconds>`, `board version`, and `board reset`.
LEDs are PB0/PF4/PG4 and the button is PC13. USART3 uses PD8 TX / PD9 RX at
1,000,000 baud, 8N1, no flow control; disable terminal local echo.

RX uses the hardware FIFO and one-byte interrupts into a 1 KiB ring that the
console parses in task context. TX uses GPDMA1 Channel 0
with the USART3 TX request, normal memory-to-peripheral byte transfers, and
completion/error interrupts. Two 4 KiB ping-pong buffers live in normal SRAM;
GPDMA and SRAM clocks remain enabled during shallow sleep. Echo, line-oriented
logs, whole-frame overflow drops, DMA statistics, and immediate reset match H755.
The internal 64 MHz HSI drives PLL1 (M=16/N=125/P=2), giving nominal 250 MHz CPU,
62.5 MHz PCLK1, and a 125 MHz TIM2 kernel divided down to 1 MHz. No external
crystal is required. Both console targets retain full newlib; statistics use integer decimal formatting
to avoid its allocating floating-point formatting path.
H563 also provides the same independent USB CDC console port on
**CN13 (USB Type-C)**, using PA11/PA12 and the USB DRD FS controller. Keep ST-LINK
connected for power/debugging and connect CN13 to a USB host with a data cable.
The Linux device identifies as `usb-Tasuki_Tasuki_H563_console_*-if00`.
Open with DTR asserted and terminal local echo disabled; USB baud settings are
ignored. The `uart` and `usb` features select either, both, or neither
port, independently of logging.

USB uses HSI48 with CRS synchronized to USB SOF, IRQ priority 6, and five
single-buffer endpoint allocations in packet memory (PMA). Transfers are
interrupt-driven, without DMA. The board glue retains the reset-state USB-C
sink terminations through UCPD dead-battery mode; no Power Delivery stack or
source power switch is enabled. Keep PA9/PA10 and PB13/PB14 reserved for the
board's Type-C attachment circuitry. See ST's
[NUCLEO-H563ZI manual](https://www.st.com/resource/en/user_manual/dm00936683.pdf).

Unlike H755 OTG FS, H563 DRD FS has no VBUS disconnect interrupt. Suspend clears
unfinished input and queued output; DTR is retained for normal host resume.
Bus reset and DTR deassertion also clear those buffers and start a new connection. Physical reconnect and USB-C
attachment in both cable orientations have passed hardware checks.
H563 hardware bring-up has verified HSI boot, UART/USB commands and logging,
TX DMA, all three LEDs, button press/release, the 200 ms timer command, DHCP,
large-packet ping, and the TCP console port. Software reset recovers UART/USB and
DHCP/TCP operation.

The CubeMX project is `platform/stm32/boards/nucleo-h563zi/nucleo-h563zi.ioc`
(STM32H563ZIT6), written by `python3 tools/cubemx.py configure nucleo-h563zi`
from the committed script `cubemx.txt` in the same directory; `tools/cubemx.py
generate nucleo-h563zi` regenerates `Core/` from it, keeping USER CODE blocks.
Change the script rather than editing the `.ioc` in the GUI. Every board works
this way; the dual-core NUCLEO-H755ZI-Q's script
assigns its pins and peripherals to the Cortex-M7, and `cubemx.py` regenerates
both `CM7/Core` and `CM4/Core`. Its `Common/Src` system file and each core's
startup file and linker script carry Tasuki changes and are not regenerated;
its `stm32h7xx_hal_conf.h` is compiled through a copy with `ETH_RX_DESC_CNT`
set to 8 (the board directory's `meson.build`). Keep generated
Core sources, the startup assembly, and the FLASH linker script in Git. Copied drivers and generated CMake files are ignored;
Meson owns the build. After CubeMX regeneration, update the example's HAL dependency
selection if enabled peripherals change. Run builds through Meson to keep all outputs
under the repository's `build/` directory.

The generated `Core/Src/main.c` includes the C-compatible `appmain.h` and calls
`appmain()` from a CubeMX USER CODE section after peripheral initialization.
The shared `examples/stm32_console/appmain.cpp` instantiates the selected
components, logger, and Application at file scope and calls
`application.run()`. Application owns the scheduler and dispatcher.
Each target supplies `board_config.h` and `console.cpp`
for its platform, LED/button access, DMA storage/cache handling, and timer clock.
The modules, logger, scheduler, dispatcher, and port buffers live at file
scope. Their constructors store references and metadata; UART/USB/network setup
runs in stage1. Application binds command sources after both initialization
stages succeed; `Board` only provides board commands.
The platform timer is initialized after CubeMX peripheral setup and before
scheduler initialization. The stack uses all main SRAM above static data, with MSPLIM guarding that
boundary. The linker checks at least 64 KiB of headroom rather than limiting the
stack to that size. Heap growth is disabled. See [STM32 memory](memory.md) for
allocation auditing and stack watermarking. GCC's `.su` reports are emitted
beside the example's object files. C++ exceptions and RTTI are disabled. The example
and the ARM core compile check allow hosted headers: ST's umbrella header
includes `math.h`, and GCC 13's `<chrono>` requires this mode. They still target
newlib without host/OS APIs; these headers do not themselves require allocation.
The STM32 adapter remains compiled in freestanding mode. The firmware disables
standard-library runtime assertions to avoid their allocating stdio error path;
host tests retain them.

`tasuki::platform::stm32h5::Platform` owns TIM2 and compare channel 1. Call
`init(timer_kernel_hz)` after clock setup, then forward `TIM2_IRQHandler()` to
`interrupt()`. The frequency must divide exactly to 1 MHz. The example derives
it from the APB1 configuration with TIMPRE disabled. Reserve TIM2 in future
CubeMX configurations and leave the clock tree unchanged while Tasuki runs.

The 32-bit hardware count is extended to 64-bit microseconds with the overflow
interrupt. Long timers use intermediate compare deadlines. Critical sections
save/restore PRIMASK and can nest; do not mask interrupts for an entire counter
period (about 71 minutes), or call Tasuki from NMI/HardFault handlers. Logging
from an ISR receives the `core.interrupt` context automatically.

Idle uses shallow WFI sleep with TIM2's sleep clock enabled, or polls when a
module declines sleep. Deep sleep/Stop modes are not supported. The final idle
check and WFI run with interrupts masked to avoid a lost wakeup; pending enabled
interrupts wake the core before their handlers run, as described in
[Arm's power-management guidance](https://documentation-service.arm.com/static/5ef9ff27cafe527e86f55b47).
SysTick remains the HAL timebase and may wake the CPU every millisecond.
Embedded `stop()` is a no-op. Host register-model tests exercise the adapter's
timer and interrupt logic. Initial H563 hardware checks passed; precision timing,
extended sleep/wake behavior, and injected-error stress remain in TODO.md.

## STM32H755 console (M7) and sleeping M4

The CubeMX project in `platform/stm32/boards/nucleo-h755zi-q/` builds two hard-float images,
using the pinned STM32CubeH7 **v1.13.0** HAL and CMSIS without a board BSP:

```sh
git submodule update --init third_party/STM32CubeH7
git -C third_party/STM32CubeH7 submodule update --init --recursive \
  Drivers/CMSIS/Device/ST/STM32H7xx Drivers/STM32H7xx_HAL_Driver
git submodule update --init third_party/STM32_USB_Device_Library
export PATH="$PWD/tools/external/arm-gnu-toolchain-15.2.rel1-x86_64-arm-none-eabi/bin:$PATH"
python3 tools/app.py setup build/h755 --app examples/stm32_console/console.io.yaml \
  --board nucleo-h755zi-q
meson compile -C build/h755
```

| Core | Image | Flash base |
| --- | --- | --- |
| M7 | `build/h755/stm32-console.elf` (with `.hex` and `.bin`) | `0x08000000` |
| M4 | `second_core` in `build/h755/build-config.json` (`stm32h755-sleep-m4.elf`) | `0x08100000` |

`build-config.json` gives each image's path, and the map files'. Program
both images and use the matching flash boot addresses with both cores enabled.
The M7 waits for the M4 to enter Stop during CubeMX's HSEM boot handshake, then
releases it after clock setup. The M4 finishes HAL initialization, disables its
SysTick, and remains in shallow WFI sleep. See ST's
[dual-core architecture note](https://www.st.com/resource/en/application_note/an5557-stm32h745755-and-stm32h747757-lines-dualcore-architecture-stmicroelectronics.pdf)
for the separate core power domains. Tasuki runs only on M7; its critical sections
do not synchronize shared state with M4.

Connect USART3 **PD8 TX / PD9 RX**, **1,000,000 baud, 8N1**, no flow control.
Disable local echo in the terminal: the console echoes input itself. CR, LF, and CRLF terminate input:

```text
help
board led 1 on
board led 2 toggle
board led 3 off
board button
board stats
board timer 1000000
log level warning
log format timestamped
board reset
```

`board timer <microseconds>` starts a one-shot Tasuki timer with a positive
unsigned decimal delay. Its interrupt-time callback schedules a task, which
answers `Timer fired` on the port that started the timer. Issuing the command
again from the same port moves the pending timer; another port gets `busy`
until its `Timer fired` is out. Invalid, zero, or overflowing arguments are
rejected. This command is shared by the H755 and H563 console builds.

`log level` and `log format` change only the port you type them on, until it
reconnects: the lowest level of log line it shows (`debug` to `fatal`; your
own replies always show), and whether replies come bare (`plain`, the
default) or as full log lines (`timestamped`). See
[SVC-003-05](../spec/services.md#svc-003-05).

`board version` prints the application major/minor/build, Git commit and dirty
flag. Local build numbers appear as `local`; see [version identity checks](testing.md#version-identity-checks).

`board reset` takes no arguments and immediately resets the MCU (both cores),
discarding pending logs/output. The board module calls `platform.reset()` directly;
the scheduler does not manage reset. Host/fake platforms return `Status::unsupported`.

LEDs are LD1/PB0, LD2/PE1, and LD3/PB14; BTN1 is PC13 and reports its raw level.
Both H563 and H755 use the shared UART stream: interrupts put received bytes
into a 1 KiB ring; the console's 1 ms task collects lines from it and dispatches
one per invocation. The hardware FIFO absorbs short interrupt-masked intervals at
1 Mb/s. Each command may contain up to 256 bytes before its terminator. A full
ring drops and counts new bytes (reported by `board stats`); sustained input still
needs sender pacing. FIFO setup runs during module stage1, after CubeMX setup,
so regeneration cannot silently disable it. H563 hardware validation passed
580 unpaced commands, including repeated 16-line, 4,112-byte bursts and
overlength rejection followed by a valid command. H755 now has current
UART burst and UART/USB/TCP hardware coverage after the static-storage,
FIFO/queue, Meson board/component selection, convenience-API, and
Application-composition changes. H563 hardware smoke tests also passed after the Application-composition
migration: UART/USB/TCP commands, timers, statistics, LED command acknowledgements,
button reads, large-packet ping, TCP reconnect, and software-reset recovery.
Overlength lines are rejected and UART errors discard input through the next
terminator. Dropped input is reported via logging.
Log calls queue records immediately with timestamps, severity, module, and
handler names. Scheduler idle time delivers them to subscribers, which append
CRLF. With `-Dlogging=false`, commands still execute but help and log output are silent. There is no exit command on embedded.

USART3 output (logs and echo) uses DMA1 Stream 0, memory-to-peripheral, with
normal byte transfers and the USART3 TX request. DMA completion enables the
USART3 transmission-complete interrupt, which releases the transmitted buffer
and starts pending output. Two 8 KiB ping-pong buffers live in DMA-accessible
AXI SRAM (`.dma_tx`); the linker section must be retained after CubeMX regeneration.
The driver cleans transmitted cache lines if D-cache is enabled. DMA and AXI SRAM
clocks remain enabled during shallow sleep. RX still uses one-byte interrupts.
Output never waits for space: a complete display/log frame (up to 768 bytes) is
dropped if it cannot fit. Transfer errors discard queued output with uncertain
progress. `board stats` reports three rows per console port: received and
sent bytes and dropped input bytes; dropped writes, line errors and log lines
dropped for lack of room (what a port does then is its `overflow` policy,
[IO-015-03](../spec/io.md#io-015-03)); and replies over budget and replies
discarded ([IO-015-16](../spec/io.md#io-015-16),
[IO-015-17](../spec/io.md#io-015-17)).
Both boards leave HAL's half-transfer interrupt enabled. Do not disable it by
rewriting the DMA control register after starting a transfer: hardware can clear
`EN` between the read and write, and the stale write can restart an exhausted
H563 GPDMA transfer with a user-setting error. The HAL half-transfer callback is
otherwise a no-op.

The [pytest HIL suite](testing.md) includes UART burst/max-length/overflow
recovery and transmit-counter checks. Each selected test begins with factory
programming; its transcripts and counters are saved under `build/hil/`. Keep
other UART readers and debuggers detached. The suite also checks USB and TCP;
physical LED/button validation remains separate.

The H755 also exposes a USB CDC ACM console port on **CN13 (Micro-AB)**. Connect a
USB data cable there and keep ST-LINK connected for power/debugging. On Linux,
select `/dev/serial/by-id/usb-Tasuki_Tasuki_H755_console_*-if00` (typically a
second `/dev/ttyACM*`). Open it with a serial terminal that asserts DTR; its baud
setting is ignored. Disable local echo. It is a second console session beside USART3's
([IO-015-20](../spec/io.md#io-015-20)): the same commands and diagnostic
log, but its own partly typed line, echo, replies and `log` settings.
Avoid opening multiple readers on the same port: they compete for received bytes.

A quick word on terms. A *stream* is just bytes, from a UART, a USB serial
port or a TCP connection. The ports you give the console (`port0` to `port3`)
are its *console ports*, and each has a *session*, your conversation on that
port, with its own half-typed line, replies and `log` settings. The *console* is the one thing behind all of
them: it runs commands from a single command table and sends log lines to
every port.

UART, USB and TCP are byte-stream ports of one console module, `terminal`
(`console::Console`, `lib/console/console.hpp`), with a console session per
port; [IO-015-20](../spec/io.md#io-015-20) defines the terms. It registers one logger
subscriber and one command source with the shared dispatcher and polls its
ports round robin in one scheduled task. The `board` module provides hardware
commands and does not forward port input/output.

Select ports independently with the `uart`, `usb` and `tcp` features; see
[Features and fixtures](features.md).

Application wiring registers modules, subscribers, and sources explicitly.
The shared example generates these lists for the selected components; the
corresponding manual setup is:

```cpp
auto modules = core::ModuleList{&board, &terminal};
auto subscribers = core::SubscriberList{terminal.subscriber()};
auto logger = core::make_logger(platform, subscribers);
auto sources = core::CommandSourceList{terminal.command_source()};
auto application = core::make_application<Event>(platform, modules, logger, sources);
// In the entry point, after all borrowed objects have been constructed:
const auto status = application.run();
```

Include `core/schedule/application.hpp`. Application owns the scheduler and
optional dispatcher and binds sources after successful stage2 completion, before
dispatch. No wiring module or reserved module name is needed. Logging and sources
can each be omitted independently. Use `application.scheduler()` for scheduling
and statistics, and Application for init/run. See the
[application guide](applications.md) for periodic task declarations
and the [counter](../../examples/counter/README.md) example. Explicit scheduler/dispatcher wiring remains
available for custom composition.

`CommandSource` submits complete lines through `dispatch()`; the dispatcher owns
the only tokenizer. An unregistered source returns `Status::not_running`.
Registration borrows the dispatcher, which must outlive all submissions. Sources
submit from scheduled callbacks, never interrupts. An empty `CommandSourceList{}`
is valid; the existing direct `dispatcher.dispatch(line)` API remains available.

For example, `python3 tools/app.py setup build/h755 --app examples/stm32_console
--board nucleo-h755zi-q --features usb,health` builds the console with only its
USB port.
Disabled ports are absent from the console's ports and from the build.
The always-present board commands live in `platform/stm32/boards/board.hpp`.
There are no feature preprocessor branches in the application.

`examples/stm32_console/meson.build` (the app's own project) generates
`build/<configuration>/composition.hpp` from
`composition.hpp.in`. This small header selects component members and creates a
`stm32::Console` group. The library group supplies module/subscriber/source lists,
statistics routing, and reverse-order console shutdown. It owns no ports. `appmain.cpp` constructs the resulting `Components`
aggregate; every constructor remains passive. Module initialization still runs
all stage1 callbacks before any stage2 callback, and Application binds command
sources after successful completion of stage2. Shutdown stops TCP before its network service. To add a console port, give
the `console` node in `app.io.yaml` another port; to add a component, add its
selection/registration in this Meson file. Do not edit the generated header. The `logging` option remains independent.
USB middleware is omitted when USB is disabled. CubeMX's existing USART3/DMA
peripheral initialization remains, but no UART console port RX/TX is started when UART
is disabled. The same options apply to H563 using `build/arm`.
These options are independent of `-Dlogging=false`.

USB output reuses the bounded ping-pong buffer helper with two 4 KiB buffers.
The USB peripheral moves data through its FIFO in interrupts, without DMA or
heap allocation (H563 uses packet memory rather than a FIFO). `board stats`
includes the USB port's byte and drop counters. Output while unconfigured or DTR-low is discarded; backpressure drops whole new frames when
buffers fill. DTR deassertion, bus reset, and disconnect clear unfinished input
and queued USB output. UART remains available independently.

`platform/stm32/console/usb/` owns the USB stream provider, CDC glue, and descriptors.
Both boards use ST's USB Device Library **v2.11.3**, pinned as a shared submodule
under `third_party/STM32_USB_Device_Library` rather than depending on CubeH7.
Each board's `usb/` directory (`platform/stm32/boards/nucleo-h563zi/usb/`,
`platform/stm32/boards/nucleo-h755zi-q/CM7/usb/`) supplies its controller-specific setup.
H755 configures USB2 OTG FS, PA9 VBUS sensing,
PA11/PA12 data pins, IRQ priority 6, and HSI48 with USB2 SOF synchronization via
CRS. These pins must remain reserved. This setup is application-owned rather
than CubeMX-generated: do not generate a second USB stack or duplicate IRQ/
callbacks. Meson enables the HAL PCD component, so CubeMX regeneration does not
need to enable it in the generated HAL configuration. The demo uses ST's
example VID/PID `0483:5740` and a per-chip serial number.

The M7 uses the shared H5/H7 TIM2 adapter at 1 MHz and shallow sleep. TIM2 belongs
exclusively to Tasuki. The example uses the internal 64 MHz HSI RC oscillator, with PLL M=4/N=50/P=2
for a nominal 400 MHz M7 and 50 MHz TIM2 kernel clock. UART baud and timer accuracy
follow HSI accuracy; no external clock or solder-bridge changes are needed. Direct-SMPS
power configuration is retained. The M7 stack uses all remaining DTCM, with a 16 KiB minimum-headroom check. M7 logging uses full newlib from the toolchain: newlib-nano misread `%llu`
arguments and caused a hardware-confirmed HardFault in the log subscriber. The
M4 retains newlib-nano. All images reject heap growth. Built-in statistics avoid
floating-point formatting; see the [allocation audit](memory.md) for the
remaining libc paths and application-format limitations.
Core-specific Meson flags select M7 double-precision and M4 single-precision FPUs,
and explicitly locate each core's vector table in its own flash bank.

Keep the `.ioc`, `Common/`, both `Core/` trees, and flash linker scripts when
regenerating. CubeMX CMake/IDE files, copied `Drivers/`, and SRAM linker scripts
are ignored. Preserve the `USER CODE` hooks and the M7 stack setting. These images
have been programmed and verified through OpenOCD/GDB. Initial hardware checks
confirmed dual-core startup, M4 sleep, M7 scheduler idle, and approximate TIM2
rate; remaining validation is tracked in [TODO.md](../../TODO.md).

### Debugging the H755

Start OpenOCD with both cores and hardware reset configured:

```sh
~/install/stmicro/openocd/bin/openocd \
  -f interface/stlink-dap.cfg -c 'transport select dapdirect_swd' \
  -c 'set DUAL_BANK 1; set DUAL_CORE 1' -f target/stm32h7x.cfg \
  -c 'reset_config srst_only srst_nogate connect_assert_srst'
arm-none-eabi-gdb build/h755/stm32-console.elf
```

In GDB, use `target extended-remote localhost:3333`, `bt`, and `continue`.
The M4 is on port 3334 with its own ELF. Stop this OpenOCD instance before using
programming targets, which need exclusive access to the ST-LINK probe.

Initial hardware debugging found two independent faults: newlib-nano misparsed
`%llu` in logging, and the original 25 MHz HSE assumption produced approximately
320 kbaud from the board's default 8 MHz ST-LINK clock. M7 now uses full newlib and
the clock configuration uses the internal 64 MHz HSI oscillator at the application
owner’s preference. Selecting the fitted X2 crystal
instead requires the solder-bridge/capacitor configuration in UM2408 section 7.9.1,
plus corresponding 25 MHz crystal-mode firmware settings.

## Console line editing

The console echoes the pending line on each port whose stream expects echo
(the UART and USB ports) from its scheduled input task. Newly appended characters are written once, rather than redrawing
the whole line at every poll; edits and intervening logs still redraw as needed.
Return clears that line with an ANSI erase-line sequence, then logs `> command` before
dispatch. Backspace/Delete remove the last character. Incoming logs temporarily
clear and redraw unfinished input. This is a single-line editor: use an ANSI
terminal and keep input within the terminal width. Echo remains available without
logging; the `> command` line is a session line, written to that port alone
([IO-015-16](../spec/io.md#io-015-16)), and is absent without logging.

## Console library

Shared console helpers live in `lib/console/` under `tasuki::console`, with an
explicit `console_dep` Meson dependency for console ports and their tests.
`Input` collects lines; `LineDisplay` handles terminal presentation through a
borrowed callback context; `BufferedOutput` manages bounded asynchronous output
for UART DMA and USB. `Module<Derived, Event>` supplies the common 1 ms task,
dropped-input reporting, command logging/dispatch, and source/subscriber
registration. `Console<Event, Platform, N>` (module `terminal`) runs one console
over up to four byte-stream ports through `StreamSet`, with a console session,
line collection and echo per port; the ports' providers keep their own
connections and transfer behavior.

The application owns the UART, USB and TCP stream providers.
UART/USB C callbacks keep only routing pointers, detached after hardware is
quiesced. USB rejects concurrent activation and repeated initialization; failed
initialization releases the route. lwIP's process-wide stack remains a library
constraint, not a shared singleton abstraction for the ports.

TCP input is a ring buffer. The console inspects a contiguous span and consumes
only through the first completed line, with a 256-byte budget per invocation.
Remaining commands stay in the ring for later invocations; a partial line stays
in `Input`. CRLF works across chunk and ring boundaries. Receive-window credit
is returned only for consumed bytes, and consumption no longer shifts the
remaining buffer. Tests cover command bursts, partial tails, ring wrap, and USB
callback ownership across failed initialization, stop, and a new instance.
