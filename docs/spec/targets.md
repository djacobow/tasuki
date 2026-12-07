# Targets

Part of the [specifications](README.md). The rationale, the alternatives
considered and the phased plan are in [the targets design](../design/targets.md).

## Contents

- [TGT-001 Scope](#tgt-001)
- [TGT-002 Description files](#tgt-002)
- [TGT-003 Families](#tgt-003)
- [TGT-004 Chips](#tgt-004)
- [TGT-005 Boards](#tgt-005)
- [TGT-006 Board builds](#tgt-006)
- [TGT-007 Flash layouts](#tgt-007)
- [TGT-008 Fixtures](#tgt-008)
  - [TGT-009 Bench fixture catalog](#tgt-009)
  - [TGT-010 Glossary](#tgt-010)
- [TGT-011 Features](#tgt-011)
  - [TGT-012 Build feature catalog](#tgt-012)
- [TGT-013 Resolution](#tgt-013)
- [TGT-014 Tools and generated outputs](#tgt-014)

<a name="scope"></a>
<a name="tgt-001"></a>

## TGT-001 Scope

<a name="tgt-001-01" href="#tgt-001-01">TGT-001-01</a> A target is what a build runs on. Tasuki describes it in layers, each written
once and naming only what it adds:

| ID | Layer | Example | Owns | Where |
| --- | --- | --- | --- | --- |
| <a name="tgt-001-02" href="#tgt-001-02">TGT-001-02</a> | Family | `stm32h5` | Platform adapter, vendor package, programmer | `targets/families/<family>.yaml` |
| <a name="tgt-001-03" href="#tgt-001-03">TGT-001-03</a> | Chip | `stm32h533re` | Cores, CMSIS define, flash and RAM, peripherals, pins, MCU binding | `targets/chips/<chip>.yaml` |
| <a name="tgt-001-04" href="#tgt-001-04">TGT-001-04</a> | Board | `nucleo-h533re` | Chip, LEDs and button, console ports, features, bootloader policy, board code | `platform/<vendor>/boards/<board>/board.yaml` |
| <a name="tgt-001-05" href="#tgt-001-05">TGT-001-05</a> | Fixture | `bench-h755` | A board plus what is wired to it | `targets/fixtures/<fixture>.yaml` |

<a name="tgt-001-06" href="#tgt-001-06">TGT-001-06</a> Features (`targets/features.yaml`) state what they need from a target. An
application's [`target:` section](apps.md#app-004) selects a board,
fixture and features.

<a name="description-files"></a>
<a name="tgt-002"></a>

## TGT-002 Description files

- <a name="tgt-002-01" href="#tgt-002-01">TGT-002-01</a> Descriptions use the IO layer's strict YAML subset and units
  ([IO descriptions](io.md)). Each starts with `schema: tasuki-<kind>/1`.
- <a name="tgt-002-02" href="#tgt-002-02">TGT-002-02</a> Unknown keys are errors. Every problem found is reported, with its file and
  line, before the build is configured.
- <a name="tgt-002-03" href="#tgt-002-03">TGT-002-03</a> A description's name must match its file name (families, chips, fixtures)
  or its directory name (boards).
- <a name="tgt-002-04" href="#tgt-002-04">TGT-002-04</a> Cross-references are checked: a chip's family, a board's chip, a fixture's
  board, every feature a board names, and every board a feature names must
  exist.
- <a name="tgt-002-05" href="#tgt-002-05">TGT-002-05</a> Adding a board, or a chip of a known family, is adding files. Shared Meson,
  C++ and test tables must not list boards or chips.

<a name="families"></a>
<a name="tgt-003"></a>

## TGT-003 Families

```yaml
schema: tasuki-family/1
family: stm32h5
platform: platform/stm32/families/stm32h5  # platform adapter, CMSIS and HAL Meson files
vendor: third_party/STM32CubeH5
programmer: stm32h5             # tools/flash.py --family
```

<a name="tgt-003-01" href="#tgt-003-01">TGT-003-01</a> All four keys are required. A new family needs new platform code; nothing
else about a family is configured.

<a name="chips"></a>
<a name="tgt-004"></a>

## TGT-004 Chips

```yaml
schema: tasuki-chip/1
chip: stm32h533re
family: stm32h5
cores:
  main: {cpu: cortex-m33, fpu: fpv5-sp-d16, max_clock: 250 MHz}
cmsis: {define: STM32H533xx}
memory:
  flash: {base: 0x08000000, size: 512 KiB, banks: 2, sector: 8 KiB,
          program_unit: 16 bytes, operation_timeout: 1 s}
  ram:
    - {name: sram, base: 0x20000000, size: 272 KiB}
peripherals: [I2C1, USART2, USB_DRD_FS, IWDG, TIM2, OTP]   # abridged
pins: [PA0-PA15, PB0-PB8, PB10, PB12-PB15, PC0-PC15, PD2, PH0-PH1]
io:                              # the MCU binding the IO checker reads
  compatible: st/stm32h533re
  driver: {type: tasuki::platform::stm32::Gpio, header: platform/stm32/gpio.hpp, init: "{}"}
  gpio: {line: immediate, switchable: true, open_drain: true, readback: true, glitch_free: true}
```

- <a name="tgt-004-01" href="#tgt-004-01">TGT-004-01</a> `cores` must contain `main`, the application core; other cores are named
  by a board's bootloader policy. `cpu` is one of `cortex-m0plus`,
  `cortex-m4`, `cortex-m7`, `cortex-m33`; `fpu` is one of `none`,
  `fpv4-sp-d16`, `fpv5-sp-d16`, `fpv5-d16`. They give the compiler flags and
  float ABI.
- <a name="tgt-004-02" href="#tgt-004-02">TGT-004-02</a> `cmsis.define` selects the device header (`STM32H533xx` gives
  `stm32h533xx.h`).
- <a name="tgt-004-03" href="#tgt-004-03">TGT-004-03</a> `memory.flash`: 1 or 2 banks, and the size must be whole sectors in each
  bank. The flash layout rule reads it.
- <a name="tgt-004-04" href="#tgt-004-04">TGT-004-04</a> `peripherals` lists instance names that features can require (`ETH`,
  `IWDG`, `OTP`). List a peripheral only when the chip has it and its family
  has an adapter for it. Code still tests peripheral presence through CMSIS
  (`#if defined(I2C3)`).
- <a name="tgt-004-05" href="#tgt-004-05">TGT-004-05</a> `io`, when present, is the MCU binding for IO descriptions, and its
  `compatible` must be `st/<chip>`. The build and the IO checker share one
  model of each chip.

<a name="boards"></a>
<a name="tgt-005"></a>

## TGT-005 Boards

<a name="tgt-005-01" href="#tgt-005-01">TGT-005-01</a> A board is one directory: a Tasuki board's is
`platform/<vendor>/boards/<board>/`, and an app may keep its own board's in
its own project ([an app's own board](apps.md#app-010)). It holds
`board.yaml`, `board.io.yaml` (required), the board's CubeMX script
(`cubemx.txt`) and its code.

```yaml
schema: tasuki-board/1
board: nucleo-h533re
chip: stm32h533re
leds:
  - {name: LD2, pin: PA5, active: high}
button: {name: B1, pin: PC13, active: high}
console:
  vcp: {instance: USART2, tx: PA2, rx: PA3}   # the ST-LINK virtual COM port
  usb: {instance: USB_DRD_FS}
features:
  unsupported:
    sd: no SD fixture or board code
bootloader: false                # or a policy mapping, below
build: {...}                     # see Board builds
```

- <a name="tgt-005-02" href="#tgt-005-02">TGT-005-02</a> `leds`, `button`, `bootloader` and `build` are required. `active` is
  `high` or `low`.
- <a name="tgt-005-03" href="#tgt-005-03">TGT-005-03</a> Console ports: every board names its ST-LINK UART port `vcp`. The H5
  bootloader logs on it when it is USART1, USART2 or USART3.
- <a name="tgt-005-04" href="#tgt-005-04">TGT-005-04</a> `board.io.yaml` describes the board's buses and parts. Buses that only an
  app's or fixture's devices use are `optional`; a part soldered to the board
  (a product board's display) is not, and turns on its features for every
  app on the board ([features from devices](apps.md#app-005)).
- <a name="tgt-005-05" href="#tgt-005-05">TGT-005-05</a> A board does not choose features: which to use is the app's decision.
  Each entry under the optional `features.unsupported` refuses that feature
  on this board, with the reason given. `features.default` is an error.
- <a name="tgt-005-06" href="#tgt-005-06">TGT-005-06</a> `bootloader: false` means the board has no A/B layout, so it refuses
  `-Dbootloader=true` and every feature that needs a bootloader.
  `bootloader: true` is an error: an A/B board gives a policy mapping, which
  the [flash layout rule](#tgt-007) reads:

  ```yaml
  bootloader:
    reservation: 32 KiB      # bootloader code-size limit (required)
    product: 0x563           # package product ID (required)
    otp_emulator: 8 KiB      # bank-B OTP emulator sector (optional)
    second_core: m4          # a second core's fixed image at bank B's start (optional)
  ```

  <a name="tgt-005-07" href="#tgt-005-07">TGT-005-07</a> `second_core` must name one of the chip's cores.

<a name="board-builds"></a>
<a name="tgt-006"></a>

## TGT-006 Board builds

<a name="tgt-006-01" href="#tgt-006-01">TGT-006-01</a> A board's code is built from the `build:` section of its `board.yaml`. Paths
are relative to the board directory:

```yaml
build:
  hal: [cortex, icache, rcc, rcc_ex, flash, flash_ex, gpio, dma, dma_ex, pwr, pwr_ex, exti,
        uart, uart_ex]                 # the family's HAL components main.c needs
  sources: [Core/Src/main.c, Core/Src/stm32h5xx_it.c, Core/Src/stm32h5xx_hal_msp.c,
            Core/Src/syscalls.c, console.cpp]
  includes: [., Core/Inc]
  startup: startup_stm32h533xx.s       # required; the bootloader uses it too
  linker_script: STM32H533xx_FLASH.ld  # required
  system_source: Core/Src/system_stm32h5xx.c   # optional; its vector-table line is patched
  features:                            # parts added when a feature is selected
    usb: {hal: [pcd, pcd_ex, ll_usb], sources: [usb/usb_device.c], includes: [usb]}
```

- <a name="tgt-006-02" href="#tgt-006-02">TGT-006-02</a> Every listed file and directory must exist, and every feature named under
  `features` must be known.
- <a name="tgt-006-03" href="#tgt-006-03">TGT-006-03</a> A feature part takes the same `hal`, `sources`, `includes` and `defines`
  keys as the base part.
- <a name="tgt-006-04" href="#tgt-006-04">TGT-006-04</a> The resolved build is the startup file, the base part, then each selected
  feature's part. Defines apply to the whole firmware.
- <a name="tgt-006-05" href="#tgt-006-05">TGT-006-05</a> The chip's memory map reaches C and C++ as `TASUKI_FLASH_BASE`,
  `TASUKI_FLASH_SIZE`, `TASUKI_FLASH_BANK_SIZE`, `TASUKI_FLASH_SECTOR_SIZE`,
  `TASUKI_RAM_BASE` and `TASUKI_RAM_END` (the first RAM region), so family
  code names no part's numbers (`platform/stm32/families/stm32h5/memory_map.h`).
- <a name="tgt-006-06" href="#tgt-006-06">TGT-006-06</a> `platform/stm32/boards/meson.build` is the one recipe for every board. It
  adds what every board of a family gets: the family's platform library, HAL
  driver and fault handlers, the console, and the Tasuki dependency of each
  selected feature (the USB console port, the Ethernet driver). A HAL component
  the family does not provide is a configure error.
- <a name="tgt-006-07" href="#tgt-006-07">TGT-006-07</a> What a description cannot say goes in an optional `meson.build` in a
  Tasuki board's directory. The recipe runs it after resolving the
  description, and it may add to `board_sources`, `firmware_deps` and
  `firmware_images`. An app's own board has none; its code reaches the
  recipe as dependencies ([an app's own board](apps.md#app-010)).

<a name="flash-layouts"></a>
<a name="tgt-007"></a>

## TGT-007 Flash layouts

<a name="tgt-007-01" href="#tgt-007-01">TGT-007-01</a> An A/B layout is computed from three inputs:

| ID | Input | Belongs to |
| --- | --- | --- |
| <a name="tgt-007-02" href="#tgt-007-02">TGT-007-02</a> | Flash base, size, banks, sector size, programming unit, operation timeout | The chip (`memory.flash`) |
| <a name="tgt-007-03" href="#tgt-007-03">TGT-007-03</a> | Bootloader reservation, product ID, OTP-emulator size, second-core image | The board's `bootloader:` policy |
| <a name="tgt-007-04" href="#tgt-007-04">TGT-007-04</a> | The scheme | The rule below (`boot_layout()` in `tools/tasuki_io/targets.py`) |

<a name="tgt-007-05" href="#tgt-007-05">TGT-007-05</a> The rule:

1. <a name="tgt-007-06" href="#tgt-007-06">TGT-007-06</a> The chip must have two banks; a single-bank split is not built.
2. <a name="tgt-007-07" href="#tgt-007-07">TGT-007-07</a> The bootloader area is the reservation rounded up to whole sectors.
3. <a name="tgt-007-08" href="#tgt-007-08">TGT-007-08</a> Each bank holds a metadata sector after that area, then one image slot
   running to the end of the bank.
4. <a name="tgt-007-09" href="#tgt-007-09">TGT-007-09</a> Bank B's leading area, the same size as the bootloader area, holds the
   OTP emulator or the second core's image (one sector). Each must fit in it.

<a name="tgt-007-10" href="#tgt-007-10">TGT-007-10</a> `tools/target.py check` applies the rule to every board with a policy and
reports a layout that cannot work. `tools/boot_layout.py --board <board>`
writes `layout.json` (with the flash base, bank size and RAM range, which
`tools/factory.py` checks images against), `layout.h` and the linker
scripts. A board on the same chip gets the same layout by reusing the
policy.

<a name="tgt-007-11" href="#tgt-007-11">TGT-007-11</a> The bootloader is a family program, `apps/bootloader/stm32h5/`, for every
H5 board with a policy, Tasuki's or an app's: the board supplies its startup
and system files and its log UART. A board needing its own bootloader keeps
it in `apps/bootloader/<board>/` (the dual-core NUCLEO-H755ZI-Q).

<a name="fixtures"></a>
<a name="tgt-008"></a>

## TGT-008 Fixtures

<a name="tgt-008-01" href="#tgt-008-01">TGT-008-01</a> A fixture is a board plus what is attached to it on a test bench:

```yaml
schema: tasuki-fixture/1
fixture: bench-h755
board: nucleo-h755zi-q
io: bench-h755.io.yaml        # optional: the attached devices (an IO description)
has: [sd-card, ethernet]      # optional: facts no binding expresses
```

```yaml
# bench-h755.io.yaml
schema: tasuki-io/1
devices:
  exp0: {compatible: nxp/nca9555, bus: i2c4 @ 0x20}
  wire0: {compatible: tasuki/line-loopback, a: mcu.PA8, b: mcu.PE11}
  oled: {compatible: solomon/ssd1306, bus: i2c1 @ 0x3c}
  sd0: {compatible: tasuki/sd-spi, bus: {from: spi1, cs: mcu.PD14, mode: 0, rate: 400 kHz}}
```

- <a name="tgt-008-02" href="#tgt-008-02">TGT-008-02</a> A build selects a fixture with `--fixture <name>` (`target.fixture`,
  `-Dfixture=`). The fixture must be on the selected board.
- <a name="tgt-008-03" href="#tgt-008-03">TGT-008-03</a> **Attached hardware lives in the fixture.** Every device wired to a bench
  that has a binding is described in the fixture's `io` file, never in an
  application. That file joins the description after the board's IO file
  and before the application's devices, and it may include another fixture's
  IO file (a pair fixture includes its board's bench).
- <a name="tgt-008-04" href="#tgt-008-04">TGT-008-04</a> **Its devices imply their features,** as an app's devices do: building with
  `bench-h755` turns on `ssd1306` and `sd`
  ([applications](apps.md#app-005)).
- <a name="tgt-008-05" href="#tgt-008-05">TGT-008-05</a> **Facts** are what tests (`build_config.require_fixture`) and an app's
  composition key on. They are `has` plus one per described device, named by
  its compatible's model (`solomon/ssd1306` gives `ssd1306`, `tasuki/sd-spi`
  gives `sd-spi`); a device reached through a remote bus gives
  `remote-<model>` instead. `has` holds only facts no binding expresses: a
  card in a reader (`sd-card`), a cable (`ethernet`).
- <a name="tgt-008-06" href="#tgt-008-06">TGT-008-06</a> **`peer`** names the other board of a two-board bench. The pair fixtures
  (`pair-h563`, `pair-h755`) each include their board's bench and add the
  remote bus to the peer, so no description tests which board it is built
  for.
- <a name="tgt-008-07" href="#tgt-008-07">TGT-008-07</a> Which physical unit, probe serial and host paths a bench uses stay in
  untracked local HIL configuration (`local/hil/`).

<a name="the-fixtures"></a>
<a name="tgt-009"></a>

### TGT-009 Bench fixture catalog

| ID | Fixture | Devices |
| --- | --- | --- |
| <a name="tgt-009-01" href="#tgt-009-01">TGT-009-01</a> | `bench-h563` | MCP3425 at 0x68 on I2C1 (and its `probe_V` signal); SD reader on SPI1 |
| <a name="tgt-009-02" href="#tgt-009-02">TGT-009-02</a> | `bench-h755` | NCA9555 on I2C4, PA8–PE11 loopback resistor, SSD1306 on I2C1, SD reader on SPI1 |
| <a name="tgt-009-03" href="#tgt-009-03">TGT-009-03</a> | `bench-h503`, `bench-h533` | SSD1306 on I2C1 |
| <a name="tgt-009-04" href="#tgt-009-04">TGT-009-04</a> | `pair-h563`, `pair-h755` | Their board's bench, plus the remote bus to the other board |
| <a name="tgt-009-05" href="#tgt-009-05">TGT-009-05</a> | `bench-g0b1` | Nothing attached |

<a name="tgt-009-06" href="#tgt-009-06">TGT-009-06</a> Every fixture sets the
app's `console` node's `format` to `timestamped`
([IO-015-19](io.md#io-015-19)), the line format the HIL suites read, so an app
built with a fixture has a `console` node.

<a name="glossary"></a>
<a name="tgt-010"></a>

### TGT-010 Glossary

- <a name="tgt-010-01" href="#tgt-010-01">TGT-010-01</a> **Feature:** software compiled into a build (`sd`, `net`, `ssd1306`),
  from `targets/features.yaml`. Selected by the app, its devices or the
  command line.
- <a name="tgt-010-02" href="#tgt-010-02">TGT-010-02</a> **Binding:** what a device's `compatible` names: its driver, interfaces
  and properties ([IO descriptions](io.md)).
- <a name="tgt-010-03" href="#tgt-010-03">TGT-010-03</a> **Implied feature:** a feature a binding needs (`implied_by`), turned on
  by a device being present.
- <a name="tgt-010-04" href="#tgt-010-04">TGT-010-04</a> **Fixture:** a test bench: a board, the devices attached to it, and facts.
- <a name="tgt-010-05" href="#tgt-010-05">TGT-010-05</a> **Fact:** something a fixture has that tests and compositions ask about:
  each described device's model, plus `has`.
- <a name="tgt-010-06" href="#tgt-010-06">TGT-010-06</a> **Variant:** another description beside an app's `app.io.yaml`
  ([applications](apps.md#app-007)).

<a name="features"></a>
<a name="tgt-011"></a>

## TGT-011 Features

<a name="tgt-011-01" href="#tgt-011-01">TGT-011-01</a> `targets/features.yaml` (`schema: tasuki-features/1`) lists every feature,
in resolved order, and what each needs:

| ID | Key | Meaning |
| --- | --- | --- |
| <a name="tgt-011-02" href="#tgt-011-02">TGT-011-02</a> | `stm32: true` | Needs an STM32 build |
| <a name="tgt-011-03" href="#tgt-011-03">TGT-011-03</a> | `requires: {features: [...], peripherals: [...]}` | Named features, which resolution adds, and chip peripherals that must exist (STM32 only) |
| <a name="tgt-011-04" href="#tgt-011-04">TGT-011-04</a> | `stm32_requires: {features: [...]}` | Features added only on STM32 builds |
| <a name="tgt-011-05" href="#tgt-011-05">TGT-011-05</a> | `requires_any: [[a], [b, c]]` | At least one group, all of whose features are selected |
| <a name="tgt-011-06" href="#tgt-011-06">TGT-011-06</a> | `conflicts: [...]` | Features that cannot be selected with this one |
| <a name="tgt-011-07" href="#tgt-011-07">TGT-011-07</a> | `bootloader: true` | Needs `-Dbootloader=true` |
| <a name="tgt-011-08" href="#tgt-011-08">TGT-011-08</a> | `boards: [...]` | Only these boards. Use it only for what a description cannot state yet |
| <a name="tgt-011-09" href="#tgt-011-09">TGT-011-09</a> | `implied_by: [compatible, ...]` | Bindings whose devices turn this feature on ([applications](apps.md#app-005)) |

<a name="tgt-011-10" href="#tgt-011-10">TGT-011-10</a> A feature states requirements on the target, not lists of boards: `net`
requires the `ETH` peripheral, and `otp` requires `OTP`. A feature the
target cannot meet is refused with a reason, for example `Feature net needs
ETH; stm32h533re has none`.

<a name="the-features"></a>
<a name="tgt-012"></a>

### TGT-012 Build feature catalog

| ID | Feature | Provides | Needs |
| --- | --- | --- | --- |
| <a name="tgt-012-01" href="#tgt-012-01">TGT-012-01</a> | `uart` | The ST-LINK UART as a console port (`vcp` stream; USART3 on the H563 and H755) | STM32 |
| <a name="tgt-012-02" href="#tgt-012-02">TGT-012-02</a> | `usb` | USB CDC as a console port (`usb` stream) and USB middleware | STM32 |
| <a name="tgt-012-03" href="#tgt-012-03">TGT-012-03</a> | `net` | lwIP service and library | ETH on STM32 |
| <a name="tgt-012-04" href="#tgt-012-04">TGT-012-04</a> | `tcp` | TCP 1000 as a console port (`tcp1000` stream) | `net` |
| <a name="tgt-012-05" href="#tgt-012-05">TGT-012-05</a> | `health` | Watchdog, health checks and retained faults | STM32 with IWDG |
| <a name="tgt-012-06" href="#tgt-012-06">TGT-012-06</a> | `machine-check` | [Incremental register, RAM and flash tests](services.md#svc-002) | H503, H533 and H563 Nucleo |
| <a name="tgt-012-07" href="#tgt-012-07">TGT-012-07</a> | `sd` | SPI1 SD card session and `sd` diagnostic commands | STM32 |
| <a name="tgt-012-08" href="#tgt-012-08">TGT-012-08</a> | `sd-dma` | DMA for SD payloads | `sd` |
| <a name="tgt-012-09" href="#tgt-012-09">TGT-012-09</a> | `fatfs` | FatFs library; on STM32 the `fs` module on the SD card | `sd` on STM32 |
| <a name="tgt-012-10" href="#tgt-012-10">TGT-012-10</a> | `file-transfer` | Files and directories on TCP port 1002 | STM32, `net,fatfs` |
| <a name="tgt-012-11" href="#tgt-012-11">TGT-012-11</a> | `ssd1306` | 128×64 I2C display and shared bus diagnostics | STM32 |
| <a name="tgt-012-12" href="#tgt-012-12">TGT-012-12</a> | `remote-bus` | Serve I2C1 and LD3 over UDP and use the other board's ([remote bus](io.md#io-018)) | STM32, `net` |
| <a name="tgt-012-13" href="#tgt-012-13">TGT-012-13</a> | `stream-bridge` | TCP 2000 bridged to the USB port, which then is no console port ([byte streams](io.md#io-015)) | STM32, `net,usb` |
| <a name="tgt-012-14" href="#tgt-012-14">TGT-012-14</a> | `ota` | Firmware updates; over TCP with `net`, from an SD file with `fatfs` | `-Dbootloader=true`, and `net` or `fatfs` |
| <a name="tgt-012-15" href="#tgt-012-15">TGT-012-15</a> | `otp-emulator` | OTP commands on the bank-B flash emulator | H563, `-Dbootloader=true`, excludes `otp` |
| <a name="tgt-012-16" href="#tgt-012-16">TGT-012-16</a> | `otp` | OTP commands on the chip's own OTP (read-only unless `otp_programming`) | a chip with OTP: the H563, H533 and H503 |

<a name="resolution"></a>
<a name="tgt-013"></a>

## TGT-013 Resolution

<a name="tgt-013-01" href="#tgt-013-01">TGT-013-01</a> A build request is a platform, a board (STM32), a fixture, a feature list and
the bootloader flag. Resolution:

1. <a name="tgt-013-02" href="#tgt-013-02">TGT-013-02</a> The requested names are the whole list: nothing is added by default.
   Each must be a known feature (`default` is an error).
2. <a name="tgt-013-03" href="#tgt-013-03">TGT-013-03</a> Each feature's required features (`requires`, and `stm32_requires` on
   STM32) are added, transitively, and recorded as "required by" the
   feature that needed them.
3. <a name="tgt-013-04" href="#tgt-013-04">TGT-013-04</a> Features are put in the order of `targets/features.yaml`.
4. <a name="tgt-013-05" href="#tgt-013-05">TGT-013-05</a> Every selected feature's rules are checked: `stm32`, `boards`, the board's
   `unsupported`, required peripherals, `requires_any`, `conflicts` and
   `bootloader`.
5. <a name="tgt-013-06" href="#tgt-013-06">TGT-013-06</a> The bootloader flag needs a board with a bootloader policy. A fixture
   needs an STM32 build on its own board.

<a name="tgt-013-07" href="#tgt-013-07">TGT-013-07</a> Every problem is reported together, and any problem fails the configure.
Each resolved feature carries its source: "required by tcp", or what the
request said (`target.features`, a device, `--features`, `-Dfeatures`).
Tasuki's own builds take the request from `-Dfeatures`; app builds from the
app ([applications](apps.md#app-006)).

<a name="tools-and-generated-outputs"></a>
<a name="tgt-014"></a>

## TGT-014 Tools and generated outputs

- <a name="tgt-014-01" href="#tgt-014-01">TGT-014-01</a> `tools/target.py check`: loads and cross-checks every description and
  every board's flash layout.
- <a name="tgt-014-02" href="#tgt-014-02">TGT-014-02</a> `tools/target.py list`: each board's chip, vendor package, console ports,
  bootloader, fixtures, and each feature it refuses with the reason.
- <a name="tgt-014-03" href="#tgt-014-03">TGT-014-03</a> `tools/target.py meson`: resolves a build and prints `key value` lines for
  Meson (platform, chip, CPU flags, float ABI, CMSIS define, programmer,
  features and their sources, fixture and its facts and IO file, and the board's directory, IO
  file, linker script, system source and resolved build parts). Configure
  fails with its diagnostics. `--app` resolves an
  [application](apps.md#app-006) instead.
- <a name="tgt-014-04" href="#tgt-014-04">TGT-014-04</a> `tools/target.py header`: writes `target.hpp`, the board's C++ facts:
  `target::kBoard`, `kChip`, `kLedCount`, `kLedsActiveHigh`,
  `kButtonActiveHigh`, and the `TARGET_LED_PORTS`, `TARGET_LED_PINS`,
  `TARGET_BUTTON_PORT` and `TARGET_BUTTON_PIN` macros. Include it after the
  device HAL header.
- <a name="tgt-014-05" href="#tgt-014-05">TGT-014-05</a> The Meson `board` option is a free string checked by the tool. Empty means
  an application description's board, or `nucleo-h563zi` for Tasuki's own
  builds.
