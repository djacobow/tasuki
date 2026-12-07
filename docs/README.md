# Documentation

Tasuki's documents come in four kinds. Each kind links only to kinds it
depends on: tutorials and guides rely on the specifications for what Tasuki
does, and never on the design documents for why.

New to Tasuki? Start with [tutorial 1](tutorial/01-hello.md), which runs
on your computer and shows how an app fits together.

## Learn by building an application

1. [Run Hello](tutorial/01-hello.md) on your computer to see how a module,
   platform and Application fit together.
2. [Create your own project](../examples/counter/README.md#start-your-own-project-from-it)
   and change a task's period. Prove its timing with a fake clock.
3. [Add a console command](tutorial/02-logging-and-commands.md) on your
   computer or [blink an LED and read a button](tutorial/03-hardware-console.md)
   on a Nucleo board.

Once your app runs, [give it health and fault capture](tutorial/06-health-and-updates.md),
[add a device](tutorial/05-io.md),
[bring up your board](guides/own-board.md), or
[write a custom component](tutorial/04-custom-components.md).

## Guides

How to do one thing, once you know the basics.

| Guide | For |
| --- | --- |
| [Writing an application](guides/applications.md) | Task helpers, time units, periodic tasks, composition and failure diagnostics |
| [Core API](guides/core-api.md) | Modules, logging, commands, events, capacities, enums and the fake platform in detail |
| [Features and fixtures](guides/features.md) | Choosing what a build contains, variants, and test benches |
| [Boards](guides/boards.md) | Each supported board: building for it, its console, clocks and USB |
| [Your own board](guides/own-board.md) | A board in your project instead of in Tasuki: copying one, the rules, A/B |
| [Programming STM32 boards](guides/programming.md) | `flash`, `flash-openocd` and `flash-plan`: which images, probe and tools |
| [Ethernet networking](guides/networking.md) | The `net` and `tcp` features, addressing and the TCP console port |
| [Testing](guides/testing.md) | Host tests and the hardware-in-the-loop suites, including bench bring-up with `tools/hil.py` |
| [Building and checking Tasuki](guides/building.md) | Tasuki's own build, formatting, lint, the ARM compile check and sanitizers |
| [STM32 memory and allocation](guides/memory.md) | Stack policy, the heap trap and the allocation audit |
| [Task yielding](guides/yield.md) | `scheduler().yield()` and waiting inside a task |
| [SPI and I2C](guides/spi-i2c.md) | Device drivers and bus wiring below the IO description |
| [SSD1306 display](guides/ssd1306.md) | The display feature and its commands |
| [FAT storage](guides/storage.md) | The SD card, the block-device API and the `fs` commands |
| [TCP files and directories](guides/file-transfer.md) | The file service on TCP port 1002 |
| [OTP storage](guides/otp.md) | OTP records, the host and emulated backends and the chips' real OTP |

## Specifications

What Tasuki does: the contracts the tutorials and guides rely on. Start from
the [specification map](spec/README.md); the concept and core are in
[PROJECT.md](../PROJECT.md).

## Design documents (working on Tasuki)

Why Tasuki is the way it is: the rationale, the alternatives considered,
phased plans and open questions, in [`design/`](design/). They are for people
working on Tasuki itself; where one and a specification differ, the
specification wins. Dated reviews and validation records are kept in
`design/reviews/` as snapshots: they are not updated afterwards and often no
longer match the implementation.

## Rules for these documents

- A tutorial or guide links to specifications, other guides, examples and
  code, never into `design/`. A specification may point to its design
  document for the rationale. Only design documents and TODO.md link into
  `design/reviews/`.
- A behavior is specified once, in its specification; guides link to it
  rather than restating it.
- The [documentation tests](../tests/docs/test_docs.py) check relative links,
  anchors, allowed link destinations, and the section and clause IDs in each specification. They also compare Tutorial 1
  with the Hello example and the features guide with the resolver and console
  variant descriptions. Meson runs these checks in the host unit suite.
