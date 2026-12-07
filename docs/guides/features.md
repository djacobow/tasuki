# Features and fixtures

How to choose what a build contains. The rules are in the
[applications](../spec/apps.md#app-006) and
[targets](../spec/targets.md) specifications; the features themselves, and
what each needs, are listed in
[the targets specification](../spec/targets.md#tgt-012).

## Where a build's features come from

Features select libraries and components. A build has the features its app
asks for and nothing more:

- **The app's description:** `target.features`, plus the features its devices
  imply (a `st/stm32-usart` console port implies `uart`).
- **`tools/app.py setup --features`:** adds features for one build. Nothing
  removes one: to build less, change the description or choose a variant.
- **Required features are added:** `tcp` brings `net`, `fatfs` brings `sd` on
  STM32.

Setup prints each feature and its source. For example, running
`python3 tools/app.py setup build/h563-hil --app examples/stm32_console/hil.io.yaml` prints
the following report.

```text
Features for stm32_console/hil.io.yaml:
  uart    target.features
  usb     target.features
  net     target.features
  tcp     target.features
  health  target.features
  ota     target.features
```

A feature the board cannot support stops setup, with every problem listed,
for example `Feature net needs ETH; stm32h503rb has none`. `python3
tools/target.py list` shows the boards and what each refuses, and `python3
tools/target.py check` checks every description.

## The console example's variants

The console example's own feature list is empty, so `--features` names a
combination exactly. Its variants, other descriptions beside its
`app.io.yaml` ([variants](../spec/apps.md#app-007)), name the usual sets:

```sh
python3 tools/app.py setup build/h563-storage --app examples/stm32_console/storage.io.yaml --fixture bench-h563
python3 tools/app.py setup build/h563-mix --app examples/stm32_console --features uart,health,net
```

<!-- Generate the table with python3 tools/docs/console_variants.py -->

| Variant | Requested features | A/B bootloader |
| --- | --- | --- |
| `bitbang.io.yaml` | None | No |
| `console.io.yaml` | `uart`, `usb`, `health` | No |
| `full.io.yaml` | `uart`, `usb`, `health`, `net`, `tcp`, `sd`, `sd-dma`, `fatfs`, `file-transfer`, `ota` | Yes |
| `hil.io.yaml` | `uart`, `usb`, `health`, `net`, `tcp`, `ota` | Yes |
| `network.io.yaml` | `uart`, `usb`, `health`, `net`, `tcp` | No |
| `storage.io.yaml` | `uart`, `usb`, `health`, `sd`, `sd-dma`, `fatfs` | No |

The H563 and H755 hardware test suites use `hil.io.yaml`. The
`bitbang.io.yaml` overlay runs I2C1 in software on the same pins.

Tasuki's own builds have no description: `-Dfeatures=` is their whole list.

To include the [machine checks](../spec/services.md#svc-002) on the H563
console example, build with a UART port and use `machine status` to see sweep progress.

```sh
python3 tools/app.py setup build/machine --app examples/stm32_console --features uart,machine-check
meson compile -C build/machine
```

For shorter slices, this example uses 64-byte RAM chunks and one flash CRC
per 256 bytes. Pass the sizes after `--` and use `board stats` to read the maximum
`machine/Check` duration under your application's load.

```sh
python3 tools/app.py setup build/machine --app examples/stm32_console --features uart,machine-check -- \
  -Dtasuki:machine_check_ram_bytes=64 -Dtasuki:machine_check_flash_bytes=256
meson compile -C build/machine
```

## Test benches are fixtures

Hardware wired to a test bench is not a feature. It is described by a
fixture in `targets/fixtures/` (`target.fixture` or `tools/app.py
--fixture`), whose devices turn on the features they need: building with
`--fixture bench-h755` turns on `ssd1306` and `sd`. The fixtures and their
devices are listed in
[the targets specification](../spec/targets.md#tgt-009). A fixture
must be on the selected board.

The console example chooses the modules that drive the devices by the
fixture's facts, and the HIL tests skip what the build's fixture lacks.

`board`, `fixture` and `bootloader` are separate options: they change
layout, linking or attached hardware, not just which components are built.
`otp_programming` also stays separate, as an explicit switch for permanent
writes.

## What the build records

An app build writes `build-config.json` at the top of its build directory
(`build/h563-storage/build-config.json`) when it is configured. It records
the app, board, bootloader, logging, the resolved features and where each
came from, the fixture and its facts, and every artifact's path
(`artifacts`; [what Tasuki builds](../spec/apps.md#app-009)).
Tools and the HIL harness read it; the harness also copies it into
`build/hil/manifest.json` with each run.

The build also checks the app's IO description on every build, generates
`io.hpp` (`gen::Io`), and writes `io_report.txt`, `io.dot`, `io.mmd`,
`io.json` and, when Graphviz is installed, `io.svg`. A description error
fails the build ([IO descriptions](../spec/io.md)).

## Old build directories

A build directory set up before the current options fails to regenerate
with `Unknown options` (the removed `networking`, `fatfs`, `uart_console`,
`usb_console`, `tcp_console`, `spi_sd_probe`, `spi_sd_dma`, `i2c_adc_probe`
and `otp_backend`) or with an unknown `default` feature. Set it up again with
`tools/app.py setup` (an app) or `-Dfeatures=` naming the features (Tasuki's
own builds). A build directory set up before `build-config.json` moved to
its top has none there until it is set up again.
