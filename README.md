# Tasuki

A C++20 cooperative scheduler for embedded applications, with fixed storage,
run-to-completion callbacks, and optional logging, commands, and networking.
Host and fake-time platforms let you develop and test without hardware. On
STM32 Nucleo boards (H563, H755, H503, H533 and G0B1), Tasuki adds UART, USB
and TCP console ports, an A/B bootloader with firmware updates, and drivers for
the parts a board's description names.

*The name:* a tasuki (襷) is the cloth sash the runners of an ekiden, a
Japanese long-distance relay, hand to each other at every exchange. Tasuki's
tasks work the same way: each runs its leg and hands control on, cleanly and
on time, so the whole team gets there. (Called DaveOS until November 2026.)

## Getting started

Pick one. **If you are unsure, start on your computer.** Hello and Counter run
with a host compiler.

### On your computer

You need Meson (1.3 or newer), Ninja, Python 3 and a C++20 compiler. One way
to get Meson and Ninja, from this directory:

```sh
export UV_CACHE_DIR="$PWD/build/uv-cache"
uv venv build/venv
source build/venv/bin/activate
uv pip install meson ninja
```

Then build and run the first tutorial's program, an app like one of your
own:

```sh
python3 tools/app.py setup build/hello --app examples/hello
meson compile -C build/hello
./build/hello/hello          # prints "Hello, Tasuki!" and exits with 0
```

`tools/app.py setup` reads the app's `app.io.yaml`, which names its target
(here the host), and configures a Meson build for it; Tasuki builds as a
subproject of the app. [Tutorial 1](docs/tutorial/01-hello.md) explains the
pieces.

### On a Nucleo board

You also need the Arm GNU toolchain (`arm-none-eabi-gcc`), a supported
Nucleo board with its ST-LINK connected over USB, and OpenOCD or
STM32CubeProgrammer to program it. Start from
[the board tutorial](docs/tutorial/03-hardware-console.md), which builds
[blinky](examples/blinky/README.md) for your board; [Boards](docs/guides/boards.md)
lists what each board supports.

## Learn by building an application

1. [Run Hello](docs/tutorial/01-hello.md) on your computer to see how a module,
   platform and Application fit together.
2. [Create your own project](examples/counter/README.md#start-your-own-project-from-it)
   and change a task's period. Prove its timing with a fake clock.
3. [Add a console command](docs/tutorial/02-logging-and-commands.md) on your
   computer or [blink an LED and read a button](docs/tutorial/03-hardware-console.md)
   on a Nucleo board.

Once your app runs, [give it health and fault capture](docs/tutorial/06-health-and-updates.md),
[add a device](docs/tutorial/05-io.md),
[bring up your board](docs/guides/own-board.md), or
[write a custom component](docs/tutorial/04-custom-components.md).

## Examples

Each example is a standalone app. Start your own with
`python3 tools/app.py new ../my-app` (Counter), or add `--example blinky` for a Nucleo.

| Example | What it shows | Needs |
| --- | --- | --- |
| [hello](examples/hello/hello.cpp) | Tutorial 1's program | Your computer |
| [console](examples/console/console.cpp) | Logging and a command console on stdin/stdout | Your computer |
| [counter](examples/counter/README.md) | A module with its own fake-time test | Your computer |
| [system](examples/system/system.cpp) | Repeating work, events, interrupt timers, statistics | Your computer |
| [blinky](examples/blinky/README.md) | The smallest board app: an LED and a console on the UART | ARM toolchain, any supported board |
| [storage](examples/storage/README.md) | An SD card and FAT commands from the libraries | ARM toolchain, H563 or H755 with an SD reader |
| [stm32_console](examples/stm32_console/) | The full console: USB, Ethernet, OTA, displays, the HIL suites' firmware | ARM toolchain, a board |

## Documentation

[The documentation map](docs/README.md) lists everything, by kind:

- **Tutorials** ([docs/tutorial/](docs/tutorial/)): the hands-on lessons above.
- **Guides** ([docs/guides/](docs/guides/)): how to do one thing, such as
  [writing an app](docs/guides/applications.md), choosing
  [features and fixtures](docs/guides/features.md), building for and
  [programming](docs/guides/programming.md) a [board](docs/guides/boards.md),
  and [testing](docs/guides/testing.md), on the host and on hardware.
- **Specifications** ([docs/spec/](docs/spec/README.md)): what Tasuki does,
  the contracts the guides rely on. The concept and core are in
  [PROJECT.md](PROJECT.md).

Outstanding work and hardware validation are in [TODO.md](TODO.md).

## Working on Tasuki

Tasuki's own build compiles its libraries and runs its tests; it makes no
application program or firmware. With the tools above, plus pytest
(`uv pip install -r requirements-test.txt`):

```sh
meson setup build/host --native-file meson/clang.ini
meson compile -C build/host
meson test -C build/host --print-errorlogs
```

[Building and checking Tasuki](docs/guides/building.md) covers formatting,
lint, the ARM compile check and sanitizers, and the map lists the design
documents: the rationale and plans behind the specifications.

STM32 apps reuse our CubeMX-generated startup and peripheral support,
not ST's board BSP. HAL, USB middleware, and lwIP remain pinned submodules.

## Repository layout

- `lib/`: reusable libraries, with headers and implementations together by component.
- `platform/`: host, fake-time and STM32 adapters, including board support.
- `apps/bootloader/`: the H5 family bootloader (any H5 board with an A/B
  layout) and the dual-core H755's.
- `targets/`: family, chip and test-fixture descriptions that the build and IO
  checker read ([targets spec](docs/spec/targets.md)). A board's description
  lives in its board directory, `platform/stm32/boards/<board>/` (`board.yaml`,
  `board.io.yaml`, the CubeMX script `cubemx.txt` and the board code).
- `third_party/`: pinned vendor submodules; integration code stays in `lib/` or `platform/`.
- `examples/`: apps, each laid out as a project of your own would be (copy one
  to start), plus the full STM32 console example.
- `tests/`, `docs/`, `meson/` and `tools/`: validation, documentation, build
  configuration and tooling.

Library includes are relative to `lib/` (for example,
`#include "core/schedule/application.hpp"`); platform includes are relative to
the repository root. Meson dependencies supply both include roots.
