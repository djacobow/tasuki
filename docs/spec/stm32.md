# STM32 modules and board integration

Part of the [specifications](README.md), which lists them all and how they
relate to the design documents.

## Contents

- [STM32-001 Scope](#stm32-001)
- [STM32-002 SPI/I2C validation fixtures](#stm32-002)
- [STM32-003 Support and validation matrix](#stm32-003)
- [STM32-004 Remaining platform validation](#stm32-004)
- [STM32-005 Networking and application composition](#stm32-005)
  - [STM32-006 Stack and allocation](#stm32-006)
- [STM32-007 Console library and apps](#stm32-007)
- [STM32-008 Flash layout and executable images](#stm32-008)
  - [STM32-009 SD-file update workflow](#stm32-009)
  - [STM32-010 OTA package representation](#stm32-010)
- [STM32-011 Watchdog startup and application health](#stm32-011)
- [STM32-012 Fault-handler integration](#stm32-012)
- [STM32-013 Implementation and validation gates](#stm32-013)
- [STM32-014 Test organization and board-specific HIL](#stm32-014)
- [STM32-015 OTP integration](#stm32-015)
  - [STM32-016 Bank-B flash emulator](#stm32-016)
  - [STM32-017 H563 hardware adapter and ECC integration](#stm32-017)
  - [STM32-018 OTP qualification](#stm32-018)
- [STM32-019 H755 reliability binding](#stm32-019)
  - [STM32-020 H755 A/B layout](#stm32-020)
  - [STM32-021 H755 journal responsiveness](#stm32-021)
  - [STM32-022 H755 boot handoff analysis](#stm32-022)
  - [STM32-023 H755 A/B qualification](#stm32-023)
  - [STM32-024 H755 journal format and flash timing](#stm32-024)

<a name="scope"></a>
<a name="stm32-001"></a>

## STM32-001 Scope

<a name="stm32-001-01" href="#stm32-001-01">STM32-001-01</a> This document owns the hardware-specific integration. Portable algorithms and
modules retain their contracts in the [services specification](services.md).
The support matrix identifies which services have drivers for each family.

<a name="spii2c-validation-fixtures"></a>
<a name="stm32-002"></a>

## STM32-002 SPI/I2C validation fixtures

<a name="stm32-002-01" href="#stm32-002-01">STM32-002-01</a> The H755 bench fixture connects an SSD1306 to I2C1 on PB8/PB9. The 128×64 panel is at 0x3c,
without a reset GPIO. H755 scan and asynchronous page-write tests exercise the
shared I2C driver. Visual inspection confirmed "Tasuki H755" on the panel;
test-pattern inspection remains pending. See [SSD1306](../guides/ssd1306.md).

<a name="stm32-002-02" href="#stm32-002-02">STM32-002-02</a> The H563 bench connects the SD reader to the connector marked "SPI A".

| ID | Signal | MCU pin |
| --- | --- | --- |
| <a name="stm32-002-03" href="#stm32-002-03">STM32-002-03</a> | SCK | PA5 |
| <a name="stm32-002-04" href="#stm32-002-04">STM32-002-04</a> | MISO | PG9 |
| <a name="stm32-002-05" href="#stm32-002-05">STM32-002-05</a> | MOSI | PB5 |
| <a name="stm32-002-06" href="#stm32-002-06">STM32-002-06</a> | CS | PD14 |

<a name="stm32-002-07" href="#stm32-002-07">STM32-002-07</a> The CubeMX H563 device database confirms SPI1 with AF5 on these bus pins.
The optional `sd` feature's module uses HSI/CKPER, starting at 250 kHz and
checking sector reads at 1 MHz. Five complete read-only inspections passed,
including CSD/CID, OCR, and 60 CRC-checked sector reads across both rates.
The connected 32 GB card has a primary FAT32 partition at LBA 8192, with
32 KiB clusters. No card sectors were written and the filesystem was not
mounted. Other SPI modes, higher speeds and filesystem contents remain
unqualified by that inspection. The optional `fatfs` feature adds
[read-only filesystem commands](../guides/storage.md) after `sd probe`.
The subsequent filesystem HIL run mounted and listed the empty root,
checked errors and remounting, and retained healthy watchdog/fault status.
It made zero heap requests and used 2,936 bytes of the painted stack.
A later populated-card check passed 69 reads across six files, including
subdirectories, a long filename, sector/cluster boundaries and EOF behavior;
watchdog/fault checks stayed healthy. No card sectors were written. See the
[storage guide](../guides/storage.md#validation) for test instructions.
See [SPI/I2C](../guides/spi-i2c.md).
The optional filesystem now supports explicit read-write mounting and
create-only text files. H563 write/sync/close/remount/readback passed, with
overwrite refusal, healthy watchdog and zero heap requests; see the storage
notes for the initial busy-release fix and retained test files.
For the STM32H5 SPI backend, manage each attached device's CS as a GPIO output,
not through the SPI peripheral's hardware NSS output. The backend owns GPIO
assertion/deassertion according to the portable transaction and error-cleanup
contract. For this SD-card fixture, that GPIO is PD14.

<a name="stm32-002-08" href="#stm32-002-08">STM32-002-08</a> The H755 fixture uses SPI1 with PA5 SCK, PA6 MISO, PB5 MOSI (AF5), and PD14
GPIO CS. The same HSI/CKPER 64 MHz source yields 250 kHz startup and 1 MHz
reads. SPI1 is an `stm32::SpiController` (`platform/stm32/bus/spi_controller.hpp`)
over board-owned `board::io::SPI1Traits` (`platform/stm32/boards/spi1.hpp`:
clocks, pins, reset, DMA staging); the board's `spi_board.h` supplies the
family backend, DMA engine and MISO mapping. The controller sets up each
device's chip select and changes a device's rate between transactions
(`set_rate`, through `hal::Controller::reconfigure`). The initialization,
inspection and filesystem code is shared. H755's fixed
lwIP pools live in AXI SRAM to preserve DTCM stack headroom with this fixture.
Pin assignments follow the [STM32H755 datasheet](https://www.st.com/resource/en/datasheet/stm32h755zi.pdf).

<a name="stm32-002-09" href="#stm32-002-09">STM32-002-09</a> H563 I2C has been validated with an MCP3425 on PB8/PB9 at 0x68, including
scan, conversion and interrupted-read recovery. An SSD1306 display is not
available; repeated START and physical clock stretching remain unqualified.

<a name="stm32-002-10" href="#stm32-002-10">STM32-002-10</a> The portable API contract is in the
[SPI/I2C HAL section](platforms.md#plat-006).

<a name="support-and-validation-matrix"></a>
<a name="stm32-003"></a>

## STM32-003 Support and validation matrix

| ID | Component | H563 | H755 M7 / M4 |
| --- | --- | --- | --- |
| <a name="stm32-003-01" href="#stm32-003-01">STM32-003-01</a> | SPI/I2C HAL | IRQ adapters and optional SPI1 GPDMA payloads implemented; SD CRC-checked reads, read-only FatFs and temporary-file write/readback/remove tested; I2C MCP3425 scan/conversion and GPIO recovery tested | SPI SD initialization, CRC-checked 250 kHz/1 MHz reads, read-only FatFs and opt-in create/readback/remove HIL passed, including optional RX/TX DMA payloads; I2C SSD1306 ACK scanning and initialization/page writes tested, while reads, repeated START, clock stretching and recovery remain unqualified |
| <a name="stm32-003-02" href="#stm32-003-02">STM32-003-02</a> | Scheduler platform, TIM2, critical sections, sleep, reset | Implemented; hardware tested | M7 implemented; current console and reset paths hardware tested. M4 only performs boot synchronization and sleeps. |
| <a name="stm32-003-03" href="#stm32-003-03">STM32-003-03</a> | UART DMA/FIFO, USB CDC, board commands, shared console | Implemented; current HIL and earlier physical checks | Implemented; current UART/USB/TCP command and UART burst HIL. |
| <a name="stm32-003-04" href="#stm32-003-04">STM32-003-04</a> | lwIP Ethernet and TCP console port | Implemented; hardware tested | Implemented; DHCP, large-packet ping, TCP reconnect and reset HIL. |
| <a name="stm32-003-05" href="#stm32-003-05">STM32-003-05</a> | A/B bootloader, flash journal, OTA integration | Implemented; hardware HIL plus host fault models | Implemented; 23-case HIL covers A/B OTA, journal rollover, watchdog/fault recovery and invalid-image fallback. |
| <a name="stm32-003-06" href="#stm32-003-06">STM32-003-06</a> | SD-file OTA | DMA A→B→A, byte-exact flash verification, unchanged flash during preparation, trial boots and confirmation tested | Same A→B→A checks tested with DMA and a compatible older package |
| <a name="stm32-003-07" href="#stm32-003-07">STM32-003-07</a> | IWDG, startup/trial health policy, retained fault handlers | Implemented; hardware HIL | IWDG1, startup health, and retained fault capture implemented and hardware tested; no IWDG early-warning IRQ. Bootloader starts IWDG; the application confirms healthy trial boots. |
| <a name="stm32-003-08" href="#stm32-003-08">STM32-003-08</a> | TCP file service (port 1002) | Temporary-file upload/download, directory operations, mount-mode rejection and disconnect/timeout cleanup tested | Builds pass; file-service hardware testing remains pending. |
| <a name="stm32-003-09" href="#stm32-003-09">STM32-003-09</a> | SSD1306 and automatic status display | Adapter and ADC/display composition build; no attached-display hardware qualification | ACK scan and page writes tested; static text visually confirmed. Automatic startup, 1 Hz updates and manual pause/resume tested by HIL; full live-view appearance remains unconfirmed. |
| <a name="stm32-003-10" href="#stm32-003-10">STM32-003-10</a> | Real OTP and bank-B emulator | Implemented; emulator HIL, one authorized real write/lock, then read-only hardware checks | None: the part has no user OTP area. |

<a name="stm32-003-11" href="#stm32-003-11">STM32-003-11</a> **NUCLEO-H533RE** (STM32H533RE: 512 KiB flash, 272 KiB RAM) runs the same
UART and USB console ports and SSD1306 support as the H503. Its small-board HIL suite
and read-only OTP checks have run on hardware; it was added from target description files and a board directory
first copied from the H503's. Both small boards' `Core/` directories are now
generated by STM32CubeMX from committed scripts (`tools/cubemx.py`).

<a name="stm32-003-12" href="#stm32-003-12">STM32-003-12</a> **NUCLEO-H503RB** (Cortex-M33, 128 KiB flash, 32 KiB RAM) shares the H5
platform. Its USB CDC console port, board commands, I2C1 (PB6/PB7) scan and the
SSD1306 status display and text were checked by hand on hardware (the panel
visually confirmed). Its UART console port (USART3 on the ST-LINK virtual COM
port, 1 KiB output buffers) is build-checked only; the H533's identical
setup on USART2 was checked by hand on hardware (commands, a 40-command
burst with no drops or line errors, alongside the USB console port). It has no
networking, SD or bootloader support; health and OTP are shared H5 code. On 2026-11-30 the H503 passed all seven non-display small-board HIL cases
twice. The bench had no panel attached during those runs. The automated H503
display case still requires a run with the panel attached. The read-only area at
0x08FFF000 must be non-cacheable here too: the USB serial number reads the
unique ID, which bus-faults through the instruction cache.

<a name="stm32-003-13" href="#stm32-003-13">STM32-003-13</a> Host/file models validate portable behavior; they do not qualify physical flash,
ECC, or brownout behavior. Physical power-cut testing remains deferred. See
[TODO.md](../../TODO.md) for outstanding qualification and [testing instructions](../guides/testing.md)
for repeatable checks. Security work remains deferred.

<a name="stm32-003-14" href="#stm32-003-14">STM32-003-14</a> **NUCLEO-G0B1RE** (STM32G0B1RE: Cortex-M0+, 512 KiB flash, 144 KiB RAM)
supports the console and logs on USART2, the ST-LINK virtual COM port (PA2 TX /
PA3 RX, 1 Mbaud, DMA transmit), and the board's LED and button signals. On
2026-12-05 its small-board HIL suite (`tests/hil/nucleo-g0b1re/test_g0.py`:
commands and the timer, signals, 16-command UART bursts, software reset) passed
on hardware. Health, USB, I2C, A/B boot, Ethernet, SD and user OTP are
unavailable on this Tasuki target.

<a name="remaining-platform-validation"></a>
<a name="stm32-004"></a>

## STM32-004 Remaining platform validation

<a name="stm32-004-01" href="#stm32-004-01">STM32-004-01</a> The H563 and H755 M7 examples share the board console implementation: LED
control, button input, scheduler/DMA statistics, reset, UART echo, and formatted
logging. USART3 runs at 1 Mb/s on PD8/PD9 with interrupt-fed input and two
ping-pong TX DMA buffers (4 KiB each on H563, 8 KiB each on H755).
H755 needs the larger buffers for echoed input and log replies during 16-line,
maximum-length bursts; sustained input still requires pacing. H563 uses GPDMA1 Channel 0 and normal SRAM; H755 uses
DMA1 Stream 0 and AXI SRAM. Full buffers drop whole output frames and expose
counters. Both use internal HSI, TIM2 at 1 MHz, and shallow WFI sleep.
The STM32 console example's `board` module includes `board timer <microseconds>`: a positive
unsigned decimal delay starts a one-shot Tasuki timer, and `Timer fired` goes
to the session that started it, from a task. Who may start or re-arm it, and
when its result is delivered, follow
[CORE-005-04](../../PROJECT.md#core-005-04) and
[CORE-005-05](../../PROJECT.md#core-005-05).

<a name="stm32-004-02" href="#stm32-004-02">STM32-004-02</a> H563 LEDs are PB0/PF4/PG4; H755 LEDs are PB0/PE1/PB14. Both read PC13.
H563's CPU runs at nominal 250 MHz, H755 M7 at 400 MHz. H563 hardware checks
passed for boot, UART bursts and TX DMA, USB/TCP commands, timer completion,
Ethernet, and software-reset recovery. Earlier physical checks also confirmed
all LEDs, button press/release, USB-C orientations, and cable reconnection.
Injected UART/DMA errors, precision timing, and prolonged sleep/backpressure
stress remain outstanding. H755 additionally boots M4 into sleep. Its console example has passed
UART/USB/TCP, timer, CRC, Ethernet, reset, and fault/watchdog recovery checks
after the static-storage, FIFO, board/composition, and convenience-API changes. H563
smoke tests also passed after the Application migration: UART/USB/TCP commands,
timers, statistics, button reads, LED acknowledgements, large-packet ping, TCP
reconnect, and software-reset recovery; no new physical LED/button confirmation. See TODO.md for
remaining work. Shared code changes require both board selections to build.

<a name="stm32-004-03" href="#stm32-004-03">STM32-004-03</a> The application may call `platform.reset()` directly, independently of the
scheduler. STM32 H5/H7 request an immediate system reset without returning
(both cores on H755); no initialization, shutdown, or log drain is required.
Host/fake return `Status::unsupported` without changing state. Each STM32 board
module exposes this as `board reset` with no arguments.

<a name="networking-and-application-composition"></a>
<a name="stm32-005"></a>

## STM32-005 Networking and application composition

<a name="stm32-005-01" href="#stm32-005-01">STM32-005-01</a> Both STM32 board selections use ST HAL and LAN8742, with
fixed DMA buffers and board-specific RMII wiring. H755 hardware validation
passed for DHCP/static IPv4, ping, cable reconnection, and USB console port
responsiveness. H563 initial hardware validation passed for UART/USB commands,
TX DMA, LEDs/button, timer completion, reset, DHCP, ping, and TCP commands.
USB works in both USB-C orientations; USB/Ethernet recover after physical
reconnection. Its Cortex-M33 stack uses all remaining contiguous main SRAM,
with MSPLIM guarding the aligned end of static data. Long-lived STM32
application objects (modules, logger, scheduler, dispatcher, and port
buffers) have file-scope storage rooted in `examples/stm32_console/appmain.cpp`.
Components are selected by the `features` build option (see
[features and fixtures](../guides/features.md)), with no application
feature-selection preprocessor branches. A table in
`examples/stm32_console/meson.build` maps each selected feature to its
dependency, header, member declaration and module or console entries; the
generated `composition.hpp` contains only those declarations, registration lists
and one-line calls to each component's early, failure and stop methods. Interrupt
handlers are ordinary per-feature sources under `examples/stm32_console/irqs/`,
compiled only when their feature is selected. Disabled components have no
instances. The build records the resolved selection in `build-config.json`
beside the firmware. Reusable pieces live in libraries rather than the example:
`watchdog::HealthModule` (as `stm32::Health` for Nucleo), the SD session
`storage::sd::Session` with its generated owner `storage::sd::SpiCard` (an
`app.io.yaml` `tasuki/sd-spi` node on a generated `stm32::SpiController`). The example adds
board wiring, diagnostics such as the `sd` inspection commands, and composition;
[`examples/storage`](../../examples/storage/README.md) shows the
same libraries used without it.
Component constructors are passive; hardware setup remains in module init.
Both boards build one `stm32-console` application target. `platform=stm32` and
`board=nucleo-h563zi` (default) or `board=nucleo-h755zi-q` select board files under
`platform/stm32/boards/`, the platform adapter, HAL, CPU/ABI flags, startup,
and linker script. Both use `meson/stm32.ini`; H755 additionally builds its
sleeping M4 image with separate CPU flags. Both
generated `Core/Src/main.c` entry points include `appmain.h` and call `appmain()`
after CubeMX peripheral setup; `appmain()` initializes the platform and calls
`application.run()`. Hardware setup waits for initialization;
Application binds command sources after both initialization stages succeed. The [stack and allocation contract](#stm32-006) defines the memory layout.

<a name="stack-and-allocation"></a>
<a name="stm32-006"></a>

### STM32-006 Stack and allocation

<a name="stm32-006-01" href="#stm32-006-01">STM32-006-01</a> Each image gives its main stack all remaining space in its contiguous RAM
region, above static data. `_sstack` is the aligned end of static allocations;
`_estack` is the region's top. `_Min_Stack_Size` is a link-time minimum-headroom
check, not a fixed stack allocation. The linker reports static RAM usage without
adding that minimum to the total. Bootloader and application have separate
layouts and lifetimes; H755 M4 has its own RAM and stack.

<a name="stm32-006-02" href="#stm32-006-02">STM32-006-02</a> H563 uses its main SRAM region; H755 M7 uses DTCM. DMA buffers remain in the
appropriate separate SRAM regions. H755 also places lwIP's fixed packet pools
(`.bss.memp_memory_*`) in a dedicated `.lwip_bss` section in AXI SRAM. Startup
zeros that section before constructors on every boot. This preserves DTCM
stack headroom when SD/FatFs is enabled; the pools remain fixed storage, not a
runtime heap. Preserve both the linker section and startup clearing loop when
regenerating CubeMX files. One stack cannot span disjoint RAM banks.
The retained fault record and emergency exception stack remain separately
reserved below ordinary RAM. H563's MSPLIM guards `_sstack`; Cortex-M7/M4 do
not provide that guard.

<a name="stm32-006-03" href="#stm32-006-03">STM32-006-03</a> The CubeMX heap setting is zero. Meson excludes generated `sysmem.c` and links
`platform/stm32/memory/no_heap.c` for board applications and bootloaders. Its
`_sbrk` always returns failure with `ENOMEM`, including for a zero-size query.
There is no growing runtime heap. Debugger-visible `tasuki_heap_attempts` and
`tasuki_heap_last_request` record rejected calls without logging recursively.
These symbols are garbage-collected in an image that never references them:
since Tasuki formats text itself (no newlib printf), that is every Tasuki image,
not only the sleeping M4. The HIL memory check then records "no allocator
linked" instead of a zero count (`tests/hil/memory_cases.py`); an application
that links an allocating libc function brings the trap, and the check, back.

<a name="stm32-006-04" href="#stm32-006-04">STM32-006-04</a> For the map, symbol reports and stack-painting procedure, see the [memory guide](../guides/memory.md).

<a name="console-library-and-apps"></a>
<a name="stm32-007"></a>

## STM32-007 Console library and apps

<a name="stm32-007-01" href="#stm32-007-01">STM32-007-01</a> The USART3 and USB CDC byte-stream providers (`stm32::UartStream`,
`stm32::UsbStream`) and the Console group live in `platform/stm32/console`;
the board-support modules that bind library modules to a board's hardware
(Board commands in `board.hpp`, health hardware in `health.hpp`, Nucleo
network wiring in `network.hpp`) live
beside the board directories in `platform/stm32/boards/`. Both use namespace
`tasuki::platform::stm32`.
The console over byte-stream ports (`console::Console`, `console::StreamSet`),
the `console::Module` base and the input/output helpers live in `lib/console/`, namespace `tasuki::console`; the TCP listener
stream is `net::TcpStream` (`lib/net/tcp_stream.h`). Library code depends on
core/console/net and a consumer-supplied board contract, never on example
headers. A second active USART3/USB instance is rejected; C callback routing
pointers own no state. See [byte streams](io.md#io-015).

<a name="stm32-007-02" href="#stm32-007-02">STM32-007-02</a> The full STM32 example has one console over the ports its IO description
gives it (USART3, USB, TCP 1000, by feature): the providers are generated
`io` members, and the composition builds `console::DescribedConsole` from
the generated `gen::Io` (its `console_ports` and `console_format`). `stm32::UartConsole<Event>` is a standalone UART
console (it owns a `UartStream` and starts it at stage 1) for programs
without a description.

<a name="stm32-007-03" href="#stm32-007-03">STM32-007-03</a> `stm32::Console{...}` borrows any number of console modules. It provides
modules(other_modules...), subscribers(), sources(), log_statistics(), and
reverse-order stop(). It creates no scheduler/module of its own and reserves no
names. Network services remain separately owned and outlive their TCP ports.
The STM32 example's generated header selects objects; registration and console
shutdown use this library group.

<a name="stm32-007-04" href="#stm32-007-04">STM32-007-04</a> Configured Nucleo startup, linker scripts, and peripheral glue live in
`platform/stm32/boards/{h563,h755}`. App builds always have their dependencies;
`stm32_support=true` enables them in Tasuki's own build. Export `tasuki-board`, `tasuki-stm32-console`,
`tasuki-stm32-uart`, and conditional `tasuki-stm32-usb` Meson dependencies.
The board dependency propagates CPU/ABI and linker settings and compiles sources
in the consuming application. The consumer provides appmain.h/appmain(). H755
also provides a sleeping M4 image; programming must include both images.

<a name="stm32-007-05" href="#stm32-007-05">STM32-007-05</a> `examples/blinky` is a separate Meson project, laid out as a user's app: its
description (`app.io.yaml`, whose `target:` names the board), its
`appmain.cpp`, and a `meson.build` that hands both to Tasuki, which builds the
firmware ([applications spec](apps.md)). `tools/app.py setup` configures
it with a cross file carrying the board's CPU flags. It replaced the
`starters/stm32` library consumer, as `examples/storage` replaced the storage
starter. Startup uses our CubeMX configuration, not a board BSP. The examples
use a symlink to this repository instead of a pinned wrap.

<a name="stm32-007-06" href="#stm32-007-06">STM32-007-06</a> The documentation learning path has four levels: a small hello, logging and
commands, hardware console, and custom components. README links to these levels;
The guides in `docs/guides/` hold the detailed build, board, programming and API
instructions.
Validate actual host stdout/stderr/exit codes, common console registration and
reverse shutdown, existing USB/TCP behavior, and blinky's builds and
programming plans on every board. Hardware claims remain distinct from build coverage.

<a name="stm32-007-07" href="#stm32-007-07">STM32-007-07</a> The full console example has passed H563 UART/USB/TCP, Ethernet ping, timer,
and software-reset recovery checks. The standalone H563 starter has passed
periodic-worker, UART help/timer/statistics, and reset-recovery checks. The H755
full console example also has current hardware coverage. The former pinned H755
standalone device starter (replaced by blinky) passed periodic-worker, UART
help/timer and reset checks.
The pinned H563 storage starter passes read-only SD mount/list/unmount and
command/reset checks; H755 storage starter remains build/programming-plan only
without an attached card.

<a name="flash-layout-and-executable-images"></a>
<a name="stm32-008"></a>

## STM32-008 Flash layout and executable images

<a name="stm32-008-01" href="#stm32-008-01">STM32-008-01</a> Reserve 32 KiB (four 8 KiB sectors) for the bootloader, including room to grow.
Measure the feature-complete bootloader at `-Os` and fail the build if it exceeds
that fixed reservation; never silently move the application slots. H563 main
flash uses this arrangement:

| ID | Bank | Layout |
| --- | --- | --- |
| <a name="stm32-008-02" href="#stm32-008-02">STM32-008-02</a> | 1, 0x08000000 | bootloader, metadata A (8 KiB), application A |
| <a name="stm32-008-03" href="#stm32-008-03">STM32-008-03</a> | 2, 0x08100000 | placeholder equal to bootloader reservation, metadata B (8 KiB), application B |

<a name="stm32-008-04" href="#stm32-008-04">STM32-008-04</a> Metadata starts at 0x08008000 and 0x08108000; applications start at 0x0800A000
and 0x0810A000, each with 984 KiB capacity.

<a name="stm32-008-05" href="#stm32-008-05">STM32-008-05</a> On the NUCLEO-H563ZI, the console example's `bootloader=true` option selects the slot-A linker
script and builds `factory.hex` with the bootloader, confirmed A (installation
counter 1), and identical initial journal records in both metadata sectors.
Its programming targets mass-erase main flash before writing and verifying;
the default standalone example remains available with `bootloader=false`.
The example also links B from the same compiled objects and validates the paired
relocation package during every bootloader-enabled build. Bring-up commands
`boot status` and `boot confirm` expose the executing slot and explicit durable
confirmation; they are omitted from standalone builds.
On H563, flash completion includes ICACHE invalidation before readback: the
application can otherwise read cached erased metadata despite a successful
physical write. Boot-time reads alone do not cover this condition because the
minimal bootloader leaves ICACHE disabled.

<a name="stm32-008-06" href="#stm32-008-06">STM32-008-06</a> Application capacities and within-bank offsets are equal. No bank swapping is
used. Generate linker bounds, flash geometry and package metadata from one
layout definition. Enforce bounds before any erase/program operation. Metadata
A/B are a redundant journal of shared boot state, not exclusively per-slot
descriptors. Brief metadata-operation stalls are acceptable; bulk OTA must
yield to normal application work.

<a name="sd-file-update-workflow"></a>
<a name="stm32-009"></a>

### STM32-009 SD-file update workflow

<a name="stm32-009-01" href="#stm32-009-01">STM32-009-01</a> Reuse the existing OTA package format for SD files. The user mounts the
filesystem, runs `ota init <path>`, then `ota install`, and explicitly reboots
when installation succeeds, using the existing `board reset` command.
No automatic reboot is performed and no command rename is needed.

<a name="stm32-009-02" href="#stm32-009-02">STM32-009-02</a> `ota init <path>` requires an already mounted read-only filesystem. Reject
an unmounted or read-write-mounted volume without changing its mode or touching
flash; explain that the user must mount read-only (unmount first if necessary).

<a name="stm32-009-03" href="#stm32-009-03">STM32-009-03</a> `ota init <path>` cooperatively validates the complete package, including its
structure, target/layout compatibility and the reconstructed image CRC for the
destination slot, without erasing or programming flash. It prints package
information (version, target, size and destination) and prepares installation.
Successful preparation keeps the file open and reserves the filesystem. Close
the file after the last installation read, before submitting the final payload
to the engine; retain the filesystem reservation until installation finishes
or preparation is abandoned. This puts file read/close failures before commit. The prepared state has no
expiry: it may wait indefinitely for `ota install` or `ota disable`. Validation
and installation still use bounded I/O timeouts; the network inactivity timeout
must not expire an otherwise idle, prepared SD update. Other filesystem operations
return busy while reserved. A second `ota init` returns busy while a file is
prepared or installing; it never replaces the current selection. `ota disable`
abandons preparation and releases it before another file can be selected.

<a name="stm32-009-04" href="#stm32-009-04">STM32-009-04</a> `ota install` uses the existing updater to erase/program the inactive slot,
verify the installed image from flash, and commit it for trial boot. Release
the file and filesystem reservation on success and on any preparation or
installation failure. Cleanup must wait for accepted I/O to release borrowed
buffers; a timeout alone does not establish that ownership has returned.
A failed preparation/installation is no longer prepared: another attempt
requires `ota init <path>` again. Failure cleanup does not imply that a damaged
or removed card is immediately usable without recovery/remounting.

<a name="stm32-009-05" href="#stm32-009-05">STM32-009-05</a> `ota init <path>` itself authorizes the SD-file update; no preceding
`ota enable` is required. This does not enable network uploads, which retain
the explicit `ota enable` gate.

<a name="stm32-009-06" href="#stm32-009-06">STM32-009-06</a> SD preparation and TCP uploads share exclusive updater ownership. The first
accepted `ota init` or TCP upload reserves it, including the SD validation
phase. An active TCP upload makes `ota init` return busy; SD validation,
prepared state and installation reject incoming TCP uploads as busy until
ownership is released. Merely enabling network uploads does not reserve the
updater. Failed admission must release any partially acquired reservations.

<a name="stm32-009-07" href="#stm32-009-07">STM32-009-07</a> Extend `ota status` to report the update source, selected file path for SD,
phase (including validating, prepared, installing, done and failed), progress,
and last error. Successful preparation prints the image details once;
installation logs progress periodically rather than for every chunk. Keep a
copied diagnostic summary after success or failure without retaining the file
handle or filesystem reservation.

<a name="stm32-009-08" href="#stm32-009-08">STM32-009-08</a> The reusable `update::FileUpdate` uses an injected `storage::ReadFile` source
and the existing flash engine. It has no FatFs, network or platform dependency.
The filesystem module provides a reserved read-only file adapter; file work
runs in an optional one-shot OTA task because FatFs reads can yield. The engine
continues to tick independently. `Module<Event, true>` adds `init`/`install`;
the default module retains network-only commands. Example composition enables
SD updates when bootloader, SPI SD and FatFs are selected, independently of
networking. See the [support and validation matrix](#stm32-003) for board coverage.

<a name="ota-package-representation"></a>
<a name="stm32-010"></a>

### STM32-010 OTA package representation

<a name="stm32-010-01" href="#stm32-010-01">STM32-010-01</a> Prefer one package containing a base image, block-local relocation records,
and the expected installed CRC for each slot. Link the same objects at both
addresses and verify reconstructed outputs byte-for-byte against independent
links during packaging. Apply relocations on-device in the transport-independent
updater. Reject unsupported transforms. Correct startup/vector-table handling
and prove execution from both slots on H563. If this is too complex or fails
validation, use separate slot-specific images with explicit destination and
load-address metadata. The initial `-Os` full-console study is build evidence
only: 202,088 bytes and 1,545 word patches reconstructed the second link exactly.

<a name="watchdog-startup-and-application-health"></a>
<a name="stm32-011"></a>

## STM32-011 Watchdog startup and application health

<a name="stm32-011-01" href="#stm32-011-01">STM32-011-01</a> The console example starts the watchdog early enough to cover clock/peripheral setup and
module initialization, without depending on scheduler dispatch. Do not repeatedly
feed during initialization. Explicit init failure records diagnostics, attempts
bounded UART output, and resets; a hang expires the watchdog. One timeout covers
startup and normal execution; pre-start checks must be safe before module init.

<a name="stm32-011-02" href="#stm32-011-02">STM32-011-02</a> Keep these named constexpr durations near the top of the application file:
watchdog timeout 5 s; health-check/feed period 100 ms; heartbeat period 100 ms;
heartbeat maximum age 1 s; repeating-task completion allowance 100 ms; trial
confirmation delay 5 s. Confirm after five seconds of healthy scheduler operation;
USB attachment, Ethernet link and DHCP are not confirmation requirements.

<a name="stm32-011-03" href="#stm32-011-03">STM32-011-03</a> On H5 parts, enable the IWDG early-warning interrupt with a nominal 128 ms
remaining at the example's timeout. Capture the interrupted basic register frame
using the reserved fault stack and retained CRC-protected record. Preserve an
already-latched health failure while adding its frame. Do not feed or return;
let IWDG reset. If a debugger is attached, break before waiting for reset.
Interrupt masking or an unpreemptible handler may prevent capture; watchdog
reset must remain independent. Freeze the scheduler clock with IWDG during
debugger halts to avoid false task-progress failures after resuming.

<a name="fault-handler-integration"></a>
<a name="stm32-012"></a>

## STM32-012 Fault-handler integration

<a name="stm32-012-01" href="#stm32-012-01">STM32-012-01</a> H563 Nucleo board support supplies the assembly handlers and enables configurable
fault exceptions before application initialization. CubeMX USER CODE weak
pragmas keep generated fallback handlers from replacing the assembly entry points.
At the next boot (and on `health fault`), health reports the record:

- <a name="stm32-012-02" href="#stm32-012-02">STM32-012-02</a> the failure's identity and status, and for a late task how many runs were
  expected and completed;
- <a name="stm32-012-03" href="#stm32-012-03">STM32-012-03</a> CFSR, HFSR and the stack pointer in hex, then the names of their set bits
  (`Fault bits: UNDEFINSTR`);
- <a name="stm32-012-04" href="#stm32-012-04">STM32-012-04</a> MMFAR or BFAR, only while CFSR's MMARVALID or BFARVALID says the address is
  real;
- <a name="stm32-012-05" href="#stm32-012-05">STM32-012-05</a> the stacked frame (PC, LR, xPSR, then R0-R3, R12 and EXC_RETURN) when it was
  readable, or `Exception frame unavailable`;
- <a name="stm32-012-06" href="#stm32-012-06">STM32-012-06</a> the version, Git commit and installation of the image that failed, marked
  `(not this image)` when that is not the running image.

<a name="stm32-012-07" href="#stm32-012-07">STM32-012-07</a> `health clear` explicitly removes the record.

<a name="implementation-and-validation-gates"></a>
<a name="stm32-013"></a>

## STM32-013 Implementation and validation gates

<a name="stm32-013-01" href="#stm32-013-01">STM32-013-01</a> Implement CRC/version/flash/fault/watchdog foundations first, then the small
bootloader and measured layout, prove both slot executions, and add journal/OTA
integration. Power-loss tests interrupt every flash erase/program/commit boundary,
including journal rollover. Exercise corrupt images/metadata, trial rejection,
idempotent confirmation, older-version installs, replacement uploads and recovery.
Test malformed packages, relocation bounds, exact reconstruction, arbitrary TCP
fragmentation/coalescing, retries, abort/disable/disconnect/timeout, and reboot
refusal. Verify watchdog startup, latching, task rates, schedule changes, counter
resets, and retained diagnostics on host/fake.

<a name="stm32-013-02" href="#stm32-013-02">STM32-013-02</a> On H563 repeatedly test A/B updates, rollback, faults, early init hangs/errors,
debugger/watchdog behavior, and UART/USB/TCP responsiveness during OTA. Measure
bootloader size and metadata stalls against the 100 ms progress allowance. Run
all repository tests, formatting, lint and existing H563/H755 builds; identify
hardware-tested results separately. The H755 reliability suite also exercises A/B updates.

<a name="test-organization-and-board-specific-hil"></a>
<a name="stm32-014"></a>

## STM32-014 Test organization and board-specific HIL

<a name="stm32-014-01" href="#stm32-014-01">STM32-014-01</a> Keep Catch2 for C++ tests. Run Python tests through pytest, including Meson-driven
host process and consumer checks. Hardware tests live in board-specific directories under `tests/hil/`; the
paired H563/H755 suite lives in `tests/hil/pair`. Ordinary pytest collection
and normal CI exclude these suites. Explicit `--hil` selection requires a
local configuration, a matching build and the fixture required by that board.
The [testing guide](../guides/testing.md) describes bench setup.

<a name="stm32-014-02" href="#stm32-014-02">STM32-014-02</a> Every selected HIL test starts with a main-flash mass erase, factory programming
and verification (both core images for standalone H755), clearing the retained
RAM fault record as well. There is no
reuse-installed-image option. A shared fixture
owns the board, serializes access, builds matching artifacts, captures transcripts
and controls OpenOCD/GDB. Missing prerequisites and provisioning failures fail
setup. Tests must be independent of execution order; cleanup closes its serial and TCP connections
and resets the board even on failure. Store all generated artifacts under
build/. Watcher is a pinned test-only dependency for asynchronous text streams;
OTA binary protocol and byte-level UART stress retain appropriate direct I/O.

<a name="stm32-014-03" href="#stm32-014-03">STM32-014-03</a> Cover all three console ports, reset/reconnect, Ethernet ping, UART bursts,
CPU fault frames, watchdog failures, startup trial rollback, and bidirectional
OTA with concurrent command traffic. Also cover PSP and invalid-stack capture,
interrupt-masked watchdog reset, faults with core debugging disabled, journal
rollover, both-images-invalid recovery, and OTA timeout/disable/reset/link-loss
interruption and replacement. PHY power-down and CPU reset tests do not replace
physical cable-unplug or power-interruption qualification. Watcher fixes belong upstream with tests;
update the pinned published commit after validation.

<a name="otp-integration"></a>
<a name="stm32-015"></a>

## STM32-015 OTP integration

<a name="stm32-015-01" href="#stm32-015-01">STM32-015-01</a> After the host-file tests pass, implement a second test backend using flash in
the reserved bank-B placeholder. Use it to exercise the OTP module on H563 before
programming real OTP. This backend is part of the initial implementation plan.
Reserve one 8 KiB erase sector from the bank-B placeholder. Expose the same
32 logical 64-byte records as real H563 OTP; additional physical space within
that sector stores simulated permanent locks and interrupted-write tracking.
This allocation must not overlap boot metadata or either application slot and
must not change their sizes or addresses. The emulator's physical layout must
respect the underlying flash programming unit without reprogramming a unit to
simulate OTP's smaller writes. Records and simulated permanent locks survive
resets and OTA updates. Do not automatically erase the emulator during
initialization or when it becomes full. Existing factory programming clears it
as part of its main-flash mass erase; actual hardware OTP remains untouched by
factory programming. Keep emulated OTP programming and permanent-lock semantics
consistent with the host backend despite the underlying flash being erasable.

<a name="stm32-015-02" href="#stm32-015-02">STM32-015-02</a> Real H5 OTP support requires coordinated MPU/cache configuration and NMI
handling. Use the reference OTP driver and interrupt handler below to guide the
hardware adapter. The reference distinguishes 16-bit programming units from
64-byte lockable blocks; do not equate these sizes or silently assume the same
geometry on H755. Keep device geometry in the platform adapter.

<a name="stm32-015-03" href="#stm32-015-03">STM32-015-03</a> The NMI path must inspect FLASH ECC status and ECCDR, acknowledge ECCDETR as
required for reads of unwritten OTP, and preserve handling of genuine ECC errors
and unrelated NMIs. Integrate with the existing main-flash ECC handler rather
than installing competing NMI handlers. MPU configuration must coexist with
existing board memory attributes. Exact ECC classification and the hardware
sequence for applying and verifying permanent block locks require reference
verification; do not simply treat any ECC error as a free slot.

<a name="stm32-015-04" href="#stm32-015-04">STM32-015-04</a> References reviewed:

- <a name="stm32-015-05" href="#stm32-015-05">STM32-015-05</a> ST guidance: https://community.st.com/stm32-mcus-60/handling-ecc-errors-in-stm32h5-series-reading-unwritten-otp-and-flash-data-area-143933
- <a name="stm32-015-06" href="#stm32-015-06">STM32-015-06</a> Pinned STM32CubeH5 HAL: stm32h5xx_hal_flash.c (HAL_FLASH_OB_Launch),
  stm32h5xx_hal_flash_ex.c (OTP lock programming/current-state readback), and
  stm32h563xx.h (OTP geometry and ECC register fields).
- <a name="stm32-015-07" href="#stm32-015-07">STM32-015-07</a> RM0481, FLASH OTP access/read operations and OTPBLR/ECC register descriptions,
  for the real-adapter qualification checklist; emulator success is not a
  substitute for verifying those hardware semantics.

<a name="bank-b-flash-emulator"></a>
<a name="stm32-016"></a>

### STM32-016 Bank-B flash emulator

<a name="stm32-016-01" href="#stm32-016-01">STM32-016-01</a> Reserve 0x08100000..0x08101FFF, the first 8 KiB of the existing 32 KiB bank-B
placeholder. Generate/export the reservation from the same layout tooling as
boot metadata, with overlap/alignment assertions and programming-plan coverage.
The rest of the placeholder, metadata B at 0x08108000 and application B at
0x0810A000 remain unchanged. Require a compatible boot-layout build when this
backend is selected; do not assume a standalone firmware image reserves it.

<a name="stm32-016-02" href="#stm32-016-02">STM32-016-02</a> Use 32 physical slots of 256 bytes each. A slot contains:

| ID | Relative offset | Physical contents |
| --- | --- | --- |
| <a name="stm32-016-03" href="#stm32-016-03">STM32-016-03</a> | 0..15 | Claim marker identifying format and logical block, with integrity check |
| <a name="stm32-016-04" href="#stm32-016-04">STM32-016-04</a> | 16..79 | 64-byte record body, with the type field left at 0xFFFF |
| <a name="stm32-016-05" href="#stm32-016-05">STM32-016-05</a> | 80..95 | Commit marker containing final type and record identity/integrity check |
| <a name="stm32-016-06" href="#stm32-016-06">STM32-016-06</a> | 96..255 | Ten independent 16-byte lock-attempt cells |

<a name="stm32-016-07" href="#stm32-016-07">STM32-016-07</a> Write the claim first, then the body, then the commit marker. All-0xFF body
flash words carry no data and remain virgin; never program them merely as padding. Only a complete
valid commit marker supplies the type when reconstructing the logical record.
The service still sees the same 64-byte format and CRC convention; physical
markers are backend bookkeeping. A nonvirgin or ECC-damaged claim/body/commit
consumes the slot even when no valid record can be reconstructed. Unexpected
contents must never cause the emulator to erase itself.

<a name="stm32-016-08" href="#stm32-016-08">STM32-016-08</a> Successful locking appends one valid lock marker tied to that block. Torn lock
cells are consumed and a retry uses the next virgin lock cell, without changing
the logical record or consuming another logical block. Any valid lock marker
makes the block permanently locked. Exhausting the ten lock-attempt cells returns
io_error with lock-phase diagnostics; do not rewrite a physical flash word or
erase the sector to recover. This bound is an emulator implementation limit,
not a limit imposed on the Store API or a hardware OTP lock operation.

<a name="stm32-016-09" href="#stm32-016-09">STM32-016-09</a> Wrap the injected flash driver and poll only operations the emulator itself
started. Reject busy hardware before claiming a slot; never poll or clear another
owner's completion. Keep all waits bounded and leave interrupts enabled. The
emulator must coordinate with OTA/boot flash operations and use the existing
ICACHE invalidation/readback discipline. Do not feed the watchdog directly from
OTP code. The implementation bounds each flash-word wait to 100 ms and also
has a finite polling budget for a stalled clock. A timeout retains the write
buffer and makes that emulator instance unavailable until reset. Factory
main-flash mass erase is the only normal reset of this backend.

<a name="h563-hardware-adapter-and-ecc-integration"></a>
<a name="stm32-017"></a>

### STM32-017 H563 hardware adapter and ECC integration

<a name="stm32-017-01" href="#stm32-017-01">STM32-017-01</a> Real-DUT policy: this board may already be provisioned. Scan read-only and report
existing blocks and locks before proposing any new record. Preserve unfamiliar
records. After the initial explicitly approved write/lock validation, all
automated real-OTP tests are read-only. Further real writes require explicit user
instruction. Repeated writes/failure injection remain on FileOtp/FlashOtp. The
HIL runner rejects builds with `otp_programming=true`.

<a name="stm32-017-02" href="#stm32-017-02">STM32-017-02</a> On the qualified H563 and H533, ADDR_ECC identifies OTP 32-bit address groups as
`0x600 + (address - 0x08FFF000) / 4`; actual loads remain 16-bit. NMI delivery can
lag the load by several cycles. Keep the borrowed read context through ECC
status synchronization and acknowledgement, then remove it before returning.
Tests pin the region/bank/address matching and check both halfwords of every
OTP address group without broadening recovery to unrelated NMI sources.


<a name="stm32-017-03" href="#stm32-017-03">STM32-017-03</a> Use the existing Nucleo MPU mapping (region 0, 0x08FFF000..0x08FFFFFF,
non-cacheable, execute-never) as the starting point. It is currently read-only.
The board owns the mapping: the driver must request a scoped programming access
change and restore permissions on every exit rather than resetting unrelated MPU
regions or globally disabling the MPU for a whole scan/write. Preserve access
to engineering/calibration bytes. Barriers accompany permission changes.

<a name="stm32-017-04" href="#stm32-017-04">STM32-017-04</a> Read OTP through volatile 16-bit accesses only. Program length first, then every
remaining halfword other than type, and type last. Never program an OTP halfword
twice; 0xFFFF data still has programmed ECC state and must not be mistaken for
virgin storage. A locked blank block is consumed. A block with any programmed or
uncertain halfword is consumed. In the running process, retain consumption after
an attempted write even if subsequent readback fails.

<a name="stm32-017-05" href="#stm32-017-05">STM32-017-05</a> Centralize recovery of flash ECC NMIs. During an explicit read, publish a narrow
borrowed read context identifying main flash versus OTP and the address/unit
being read; remove it before returning. Inspect ECCDETR's ECCD, OTP/region and
address information and capture ECCDR before acknowledging the event. The OTP
path uses the documented unwritten-halfword indication to classify virgin reads;
other recoverable errors become block read failures. The proposed virgin test
requires a matching OTP read, ECCD and the full 16-bit all-ones failing datum;
all halfwords in an unlocked block must qualify as virgin. A halfword read
successfully without that indication is programmed even when its value is
0xFFFF. Confirm this classification against the target before enabling real OTP
writes; the public service consumes ambiguous blocks. Do not copy the reference's
broad ECCDR low-byte truth test as a blanket exception suppressor. An NMI outside
the matching guarded read retains the existing fault capture/reset behavior.
Clear relevant stale ECC flags before the next read, preserve diagnostics, and
avoid logging or dereferencing the failing location from NMI context.

<a name="stm32-017-06" href="#stm32-017-06">STM32-017-06</a> Peripherals cannot supply a historical record of a write attempt that leaves no
observable change. Do not claim that an all-ones data read alone proves a block
was never touched: classification must include ECC and lock evidence. Real-hardware
qualification must establish the supported interrupted-programming behavior;
ambiguous/damaged cells are never reused. Host failure injection does not replace
this qualification, and physical power-interruption testing remains deferred.

<a name="stm32-017-07" href="#stm32-017-07">STM32-017-07</a> For locks, first finish and verify data programming, then update only the selected
OTP lock bit while preserving existing locks and unrelated option bytes. The
pinned HAL programs OTPBLR_PRG and applies options using OPTSTART; it reads locks
from OTPBLR_CUR. Verify the effective lock there before reporting success, and
restore flash/option-register locking on every exit. A PRG-register write alone
is insufficient. Do not add an implicit MCU reset to the setter. If hardware
requires a reset to make the lock effective, bring that constraint back for a
behavior decision instead of silently changing the synchronous contract.

<a name="stm32-017-08" href="#stm32-017-08">STM32-017-08</a> The existing flash adapters and the new OTP adapter need shared controller
ownership for program/erase/option updates, including pending asynchronous OTA
operations. A separate driver object is not proof that the peripheral is free.
Busy rejection must not alter another owner's flags, permissions or lock state.
Test contention both while OTA writes B from A and writes A from B.

<a name="implementation-and-validation-sequence"></a>
<a name="stm32-018"></a>

### STM32-018 OTP qualification

<a name="stm32-018-01" href="#stm32-018-01">STM32-018-01</a> Qualification covers record encoding, reset/reopen behavior, emulator failure injection
and flash controller contention. Emulator qualification and physical fuse qualification
are recorded separately. The [integration design](../design/stm32-reliability.md#otp-implementation-sequence)
records the implementation sequence.

<a name="h755-reliability-binding"></a>
<a name="stm32-019"></a>

## STM32-019 H755 reliability binding

<a name="stm32-019-01" href="#stm32-019-01">STM32-019-01</a> The shared Health module uses the board-selected reliability adapter. H563 and
H755 configure watchdog/debug freeze, consume reset flags, record initialization
failures, and perform bounded emergency UART output/reset through their own
platform implementation. Constructors remain passive; `app_early_init()` starts
health checks and IWDG before clock/peripheral setup on either board.

<a name="stm32-019-02" href="#stm32-019-02">STM32-019-02</a> H755 M7 owns IWDG1; M4 remains asleep. Unlike H563, H755 IWDG has no early-warning
interrupt. A detected health failure is retained and feeding stops; an arbitrary
hang or interrupt-masked stall resets without a pre-reset frame. TIM2 and IWDG1
freeze together when M7 is halted by the debugger. Standalone builds report
confirmation as not configured and do not claim an image was confirmed.

<a name="stm32-019-03" href="#stm32-019-03">STM32-019-03</a> Reserve the first 2 KiB of M7 DTCM for a 256-byte retained record followed by the
emergency exception stack; exclude it from startup data/BSS initialization.
Assembly fault entries preserve the original MSP/PSP before switching stacks.
Validate stacking status, alignment, and RAM bounds before reading core registers;
these registers precede optional floating-point storage. DTCM bypasses the M7
cache. Publish the retained record in complete 32-bit stores, with magic last:
H755 bring-up observed byte-written magic lose its high byte at reset before
startup ran. Full-word publication is covered by fault/reset HIL.

<a name="stm32-019-04" href="#stm32-019-04">STM32-019-04</a> `health crc "text"` compares hardware, software and split incremental
CRC-32/ISO-HDLC results on both board selections. H7 enables CRC through AHB4;
interrupt callers of the CRC service continue to use its software fallback.

<a name="stm32-019-05" href="#stm32-019-05">STM32-019-05</a> Bootloader/OTA is integrated on both boards using the layouts below. The
STM32H755 has no user OTP area; OTP is H5-only.

<a name="agreed-h755-ab-layout"></a>
<a name="stm32-020"></a>

### STM32-020 H755 A/B layout

<a name="stm32-020-01" href="#stm32-020-01">STM32-020-01</a> Keep the sleeping M4 image at its existing boot address and preserve equal M7
application slots. Each bank has eight 128 KiB erase sectors:

| ID | Bank | Sector 0 (128 KiB) | Sector 1 (128 KiB) | Sectors 2–7 (768 KiB) |
| --- | --- | --- | --- | --- |
| <a name="stm32-020-02" href="#stm32-020-02">STM32-020-02</a> | 1 | M7 bootloader at 0x08000000 | Metadata A at 0x08020000 | Application A at 0x08040000 |
| <a name="stm32-020-03" href="#stm32-020-03">STM32-020-03</a> | 2 | Sleeping M4 at 0x08100000 | Metadata B at 0x08120000 | Application B at 0x08140000 |

<a name="stm32-020-04" href="#stm32-020-04">STM32-020-04</a> The bootloader keeps a 32 KiB code-size limit initially; the rest of its erase
sector stays reserved. The M4 image is fixed during OTA and can be replaced only
through factory programming. It is excluded from M7 OTA packages. OTA must never
erase either bank's sector 0. No bank swapping or boot-address option-byte
changes are planned.

<a name="stm32-020-05" href="#stm32-020-05">STM32-020-05</a> The H755 integration covers the M4 boot handshake, 32-byte flash program
units, commit-marker isolation, M7 cache maintenance, and bounded metadata work
while the application keeps running.
Existing H563 layouts and persisted formats must remain compatible. The layout
and fixed-M4 policy are implemented; qualification limits are tracked in TODO.md.

<a name="h755-journal-responsiveness"></a>
<a name="stm32-021"></a>

### STM32-021 H755 journal responsiveness

<a name="stm32-021-01" href="#stm32-021-01">STM32-021-01</a> Preserve the existing 100 ms task-progress allowance during runtime OTA and
metadata operations. Do not relax health checks or feed the watchdog blindly to
hide flash stalls. Journal reclamation must respect the executing application's
bank: no runtime erase of that bank's metadata sector. Schedule inactive-bank
erases cooperatively, avoid reads from a busy bank, and preserve a verified,
committed snapshot elsewhere before erasing the latest copy.

<a name="stm32-021-02" href="#stm32-021-02">STM32-021-02</a> Without an executing-bank constraint, the journal retains the H563 policy:
append to the newest sector and switch when full. H755 supplies that constraint:
append in the inactive bank; before reclaiming it, copy and verify the latest
record into a free checkpoint entry in the executing bank. During boot, prepare
checkpoint space for the selected application by preserving the latest record
in the other bank, then erasing the selected application bank's metadata sector
only when it is not blank. Bound scans and programming work too;
asynchronous erase alone does not establish responsiveness. Verify the timing
budget in both application slots, including journal rollover, with console and
health tasks running. Preserve crash consistency at every new checkpoint and
erase boundary in host fault-injection tests.

<a name="stm32-021-03" href="#stm32-021-03">STM32-021-03</a> If no safe runtime journal operation is possible within these constraints,
return an explicit update error and leave reboot under application control.
Do not silently erase the executing bank or reboot to make space. Preserve the
last committed metadata and follow the existing failed-update eligibility rules;
an error must not make a partial image bootable.

<a name="h755-boot-handoff-analysis"></a>
<a name="stm32-022"></a>

### STM32-022 H755 boot handoff analysis

<a name="stm32-022-01" href="#stm32-022-01">STM32-022-01</a> The current M7 application waits for M4 to enter STOP, configures clocks, then
releases M4 through HSEM. The bootloader must not perform that handshake and
then let the application repeat it. Leave M4 in its initial wait until
the selected application initializes it. Before handoff, disable both USART3 and
its APB clock: the boot UART clock otherwise keeps D2 awake and makes the
application's normal M4 STOP check fail. Preserve the standalone application's startup
path and avoid persistent handoff flags when hardware state suffices.

<a name="stm32-022-02" href="#stm32-022-02">STM32-022-02</a> Start IWDG1 early in the H755 bootloader, before peripheral initialization and
image selection/verification, so cold-boot hangs also reset. Carry the running
watchdog through handoff; the application must adopt it without assuming reset
state or an interval with watchdog protection disabled. Bootloader feeding must
reflect bounded forward progress, and application feeding must retain the
agreed health checks. This is not a separate trial-only watchdog. Waits for
flash completion or UART output must have deadlines rather than feed forever.
Preserve reset-cause evidence and the retained fault record through handoff so
the application can report the preceding failure. Verify debugger freeze and
watchdog expiry in the bootloader as well as during application initialization.

<a name="h755-ab-implementation-sequence"></a>
<a name="stm32-023"></a>

### STM32-023 H755 A/B qualification

<a name="stm32-023-01" href="#stm32-023-01">STM32-023-01</a> The H755 qualification sequence exercises both application slots, confirmation,
fallback, concurrent console traffic and journal reclamation. See the
[support matrix](#stm32-003) for completed checks and the
[integration design](../design/stm32-reliability.md#h755-ab-implementation-sequence) for the original plan.

<a name="h755-journal-format-and-flash-timing"></a>
<a name="stm32-024"></a>

### STM32-024 H755 journal format and flash timing

<a name="stm32-024-01" href="#stm32-024-01">STM32-024-01</a> Both journal formats occupy 256 bytes. H563 keeps format v1 unchanged, with CRC
at byte 236 and a 16-byte commit trailer at byte 240. H755 uses format v2, with
CRC at byte 220 and the final 32-byte commit unit at byte 224. The commit unit
contains the marker, duplicated sequence, complementary marker and 16 zero
padding bytes; validate all of it so a partially programmed trailer cannot
masquerade as a complete duplicate. The decoder accepts both versions; new
records use the platform's write granularity. Factory tooling agrees byte for
byte with these encodings.

<a name="stm32-024-02" href="#stm32-024-02">STM32-024-02</a> Scan identifying headers newest-first and fully validate only records that can
replace or conflict with the newest validated snapshot. This bounds normal
foreground scan work even when a sector is full. Free-entry searches inspect
the whole candidate before reuse; ECC/read errors make an entry unavailable.
The flash backend protects both sector-zero reservations, rejects active-bank
erases and active-image programming, and serializes instances until the owner
polls completion. Explicit validation reads guard data BusFaults to inspect ECC
status; unrelated faults retain the normal fault/reset path. Cache invalidation
after mutation precedes readback. Programming uses the controller/memory barriers
required before writing each 32-byte flash word.

<a name="stm32-024-03" href="#stm32-024-03">STM32-024-03</a> The layout supplies a flash-operation timeout: one second on H563, five seconds
on H755. This bounds cooperative flash waits and does not change the 100 ms
scheduler-progress allowance. Host console round-trip timing and watchdog task-progress checks assess runtime
responsiveness; they do not constitute direct CPU-stall measurements. Host models
cover interrupted checkpoint/commit/erase and exhaustion; hardware verifies
normal reclamation while commands and watchdog health checks continue.
