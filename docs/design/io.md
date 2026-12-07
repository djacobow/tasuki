# Tasuki IO layer: detailed design

Status: design rationale, reviewed 2026-11-26 and revised 2026-11-27 to
describe what was built. Phases 1 to 6 are implemented. The
[specification](../spec/io.md) states the built behavior and wins where the
two differ. Parts of the original design that were not built, or were built
differently, are collected in
[original design intent not yet built](#original-design-intent-not-yet-built),
and the specification's
[not yet implemented](../spec/io.md#not-yet-implemented) list names them too.

This document describes `tasuki::io`, a typed description language and a
generated C++ composition layer for board IO, built on the existing
[SPI/I2C HAL](../spec/platforms.md#spi-and-i2c-hal).

## Contents

- [Goals and non-goals](#goals-and-non-goals)
- [Lessons from earlier IO configuration](#lessons-from-earlier-io-configuration)
- [Architecture overview](#architecture-overview)
- [The description language](#the-description-language)
- [Bindings](#bindings)
- [Static checking](#static-checking)
- [Runtime: interfaces and providers](#runtime-interfaces-and-providers)
- [Runtime: bridges](#runtime-bridges)
- [Runtime: lifecycle, readiness and recovery](#runtime-lifecycle-readiness-and-recovery)
- [Runtime: the signal layer](#runtime-the-signal-layer)
- [Runtime: byte streams](#runtime-byte-streams)
- [Generated code](#generated-code)
- [The elaborated model and tooling](#the-elaborated-model-and-tooling)
- [Host, fake and SIL builds](#host-fake-and-sil-builds)
- [Worked example](#worked-example)
- [Alternatives considered](#alternatives-considered)
- [Phasing](#phasing)
- [Original design intent not yet built](#original-design-intent-not-yet-built)
- [Decisions](#decisions)
- [Open questions](#open-questions)
- [Two-board fixture](#two-board-fixture)

## Goals and non-goals

### Goals

1. **One checked description of a board's IO.** It covers MCU peripherals,
   external chips, the buses connecting them, and the named application
   signals. Every reference is typed and resolved before any C++ is generated.
   Errors point at a file and line.
2. **Device and signal layers are separate.** The device layer describes
   hardware: chips, buses, pins, channels. The signal layer sits strictly on
   top of it. It describes named, unit-bearing application values bound to
   device channels. Devices never refer to signals.
3. **Bridges are uniform.** A driver talks to an *interface* (I2C, SPI, GPIO,
   analog channel...). It does not talk to a controller. Anything that provides
   that interface can back the driver: an MCU peripheral, bit-banged pins, a
   SPI-to-I2C bridge chip, a 10BASE-T1S remote node, or another Tasuki board
   over Ethernet. A bridge is simply a device that consumes one interface and
   provides another. Nesting depth is arbitrary.
4. **Fits Tasuki conventions.** C++20, no heap, no exceptions, passive
   constructors, explicit init, nonblocking async operations with the
   [F3 contract](fundamentals.md#f3-async-operation-and-ownership-contract),
   `core::StateMachine` for long operations, and
   [F5](fundamentals.md#f5-composition-mechanism): the generator emits data and
   declarations, never behavior.
5. **One machine-readable model for every tool.** Protobuf generation,
   schematic comparison, telemetry and signal tracing all read the same
   versioned, elaborated JSON model, rather than each tool reverse-engineering
   a generator's private data.

### Non-goals (initially)

- Runtime-discovered topology (hot-plug or enumeration). The topology is fixed
  at build time. *Presence* of a node may be decided at runtime (see
  [variants](#presence-and-variants)).
- Pin-mux, alternate-function and clock-tree configuration of the MCU itself
  (**decided**). Board code (Cube output, `board_config.h`, board wrapper
  types) keeps that job. Alternate-function tables are specific to each chip
  and package and would need a large table per MCU family.
  - The description only *claims* pins and peripheral instances, by name, so
    the checker can detect conflicts.
  - The per-MCU resource table is just a list of valid pin names and
    peripheral instances. It says nothing about which pin can serve which
    function. Whether a pin can actually be SCL for I2C1 remains a board-code
    responsibility, checked on hardware.
- Target/slave modes for SPI and I2C. They are out of scope, as in the HAL.
- Preemptive or blocking access. Everything stays cooperative and async.

## Lessons from earlier IO configuration

This design draws on experience with an earlier YAML-driven IO configuration
generator for embedded firmware.

**What worked and must be kept:**

- **Transport-blind chip drivers.** One sensor-board description (an
  expander, ADCs and environmental sensors) was reused unchanged on boards
  where its bus was an SPI-to-I2C bridge, an MCU I2C controller, or a remote
  node over single-pair Ethernet. Devices name only the bus.
- **Two-stage scaling** (raw to pin volts, then pin volts to engineering
  units) with declarative conversion and filter names.
- **Presence variants** that cascade through references.
- **Freshness tracking**: knowing when each signal was last updated.
- **One description driving several consumers** (C tables, a JSON name map,
  protobuf, alerts, telemetry).

**What went wrong, and the design rule each problem implies:**

| Problem | Design rule here |
| --- | --- |
| Peripheral and signal namespaces were interleaved. Chip selects, mux lines and interrupt lines were output/input signals referenced by device configs, so init order had to be phased by hand. | Devices consume *lines and channels*, never signals. Signals reference devices and nothing references signals. Init order is a topological sort of the device graph. |
| The set of transports was closed. Each bridge kind was another field on the bus record, with an "exactly one of" check, a feature macro and an if-chain in dispatch. | Interfaces are open: any binding may `provide: i2c`. Dispatch goes through the existing `hal::Device` operations table, with no transport enum. |
| Only one bridge hop was in the graph. A remote node implicitly used whatever network driver was linked, and a bridge named a raw peripheral register block. | Every hop is a node. A bridge *consumes* an interface instance from the graph, so chains of any depth are explicit and checkable. |
| "Bridged" meant one bridge chip. Latency differences were handled with per-target defines and a fixed timeout floor for the slowest transport. | Providers declare **capabilities and costs** (latency, maximum transfer, NACK fidelity, completion context). The checker uses them for capability matching and the per-bus sampling budget. |
| Bridge quirks leaked into the driver API (special idempotent-write and side-effect-free-read calls). | Drivers state their *requirements* in the binding (for example "needs repeated START"). Bridges absorb their quirks internally or fail the build check. |
| Bus readiness was implicit. A remote bus was handed out untried and the application re-ran a device's init on the first tick; bridge recovery used a hard-coded step list. | `io::Runtime` tracks each provider's health and a readiness generation. When a provider recovers, its consumers are invalidated and re-establish their device state. Order comes from the graph. |
| Field names inside per-type data blocks and cross-references were unchecked, left to the C compiler or silently set to zero. Address and pin collisions went undetected. | Every property has a schema. Every reference is resolved and type-checked. Resource conflicts are build errors. |
| Merging concatenated lists, had no delete, and dropped source locations; provenance tools re-parsed raw YAML text with regexes. | Overlays use explicit operations. Every value carries its source location into the elaborated model. |
| Raw C expressions sat in YAML strings (`m: (((1.7288f - 0.4f) / 2.048f))`). | A small, side-effect-free expression language with units is evaluated by the checker to constants. |
| Signal enum order came from a sort by type string, so adding a signal renumbered everything, including positional protobuf field numbers. | Stable identities: declaration order plus a committed ID lock file. The checker refuses silent renumbering. |
| The generator and runtime hard-coded per-driver knowledge (special-cased fields, provenance field-name guesses, per-input-type switches, lists of "digital" types). | All per-type knowledge lives in that type's binding, and tools read it from the model. |
| Scalar reads returned 0 on failure, and freshness was a separate call. A signal that had *never* been read successfully reported its age as time since boot, which looks like a real (old) reading. Staleness thresholds were baked into the description. | Reads return a `Sample`: the last attempt's status, plus an *optional* last good reading with its age. A never-read signal has no reading and so no age. Freshness policy (how old is too old) belongs to the caller. |
| A remote autonomous sampler could not coexist with request/response I2C on the same node. | Remote autonomous sampling is a separate *provided interface* (channels), mutually exclusive with `i2c` on the same node; see [bridges](#remote-autonomous-sampling). |

## Architecture overview

```
 ┌───────────────────────────────────────────────────────────────┐
 │ Application modules                                           │
 │   InputRef<Kelvin> board_temp;  OutputRef<bool> heater_on;    │
 ├───────────────────────────────────────────────────────────────┤
 │ Signal layer  (tasuki::io::Signals)                           │
 │   binding to a channel, conversion pipeline, units, filter,   │
 │   sample periods, last good reading + age, stable IDs         │
 ├───────────────────────────────────────────────────────────────┤
 │ Channel interfaces (tasuki::io)                               │
 │ gpio::Line gpio::Pin analog::In analog::Out stream::Stream    │
 ├───────────────────────────────────────────────────────────────┤
 │ Device layer: drivers and bridges (tasuki::drivers, io)       │
 │   Mcp3425  Nca9555  Mcp4728  RemoteBus  BitBangI2c            │
 │   each CONSUMES interfaces and PROVIDES interfaces            │
 ├───────────────────────────────────────────────────────────────┤
 │ Transport interfaces (tasuki::hal, tasuki::net)               │
 │   i2c::Device  spi::Device  net::Datagram                     │
 ├───────────────────────────────────────────────────────────────┤
 │ Platform providers (tasuki::platform::*)                      │
 │   stm32::I2cController  stm32::Gpio  UartStream  lwIP UDP/TCP │
 └───────────────────────────────────────────────────────────────┘
```

The core abstraction is a directed acyclic graph of **nodes**.

- **Node:** an instance of a binding (`compatible`).
- **Consumed port:** an interface instance that the node needs, such as an
  I2C attachment at an address, a SPI attachment with a chip select, a GPIO
  line, or a datagram endpoint.
- **Provided port:** an interface instance that the node offers to other
  nodes. Examples: an I2C bus, a set of GPIO lines, a set of analog channels.

An MCU I2C controller is a node that consumes pins and provides `i2c`. An
SC18IS604 (a design-validation case, not built) consumes `spi` (and optionally a reset `gpio-out` and an IRQ
`gpio-in`), and provides `i2c` plus six GPIO lines. An MCP3425 consumes `i2c`
and provides one `analog-in` channel. A signal consumes a channel and is a
leaf.

There is no special "bus" or "bridge" category. Both are ordinary
consume/provide relationships. This one decision removes most of the special
cases listed above.

## The description language

### Surface syntax

Descriptions are **strict YAML**, parsed by a loader that:

- keeps file, line and column for every scalar and mapping;
- rejects duplicate keys, YAML anchors, aliases and merge keys (`<<`), tags,
  and implicit type coercions such as `no`, `on` or `0o17`. Scalars are typed
  by the binding, not by YAML guessing;
- accepts only top-level keys known to the schema. An unknown key is an
  error, not a place to park anchors.

The [alternatives](#alternatives-considered) section explains why this is YAML
and not DTS, CUE or a Python DSL. The surface syntax is deliberately thin: the
checker works on an intermediate representation (IR), so a second front end
could be added later without touching the checker or the generator.

### Files

| File | Contents |
| --- | --- |
| A YAML block comment at the top of each driver or platform header (e.g. `lib/drivers/mcp3425.h`, `platform/stm32/bus/driver.h`); see [Bindings](#bindings) | One binding per compatible: schema, consumed/provided ports, capabilities, driver type. Shared by all boards. |
| `lib/io/interfaces.yaml` | Interface kinds and their attachment schemas (`i2c`, `spi`, `gpio`, `analog-in`, ...). |
| `lib/io/units.yaml`, `lib/io/conversions.yaml` | Unit dimensions and the conversion/filter library signatures. |
| `platform/stm32/boards/<board>/board.io.yaml` | The MCU node and on-board devices. |
| `<component>.io.yaml` | Reusable device subgraphs, for example a sensor daughterboard. They are parameterized by the ports they attach to. |
| `<app>/app.io.yaml` | The top-level description: includes, instantiations, overlays, signals. |
| `<app>/io.lock` | Committed stable IDs (see [stable identity](#stable-identity)). |

### Nodes

```yaml
schema: tasuki-io/1
include:
  - platform/stm32/boards/nucleo-h563zi/board.io.yaml

devices:
  i2c1:                              # node label: unique, [a-z][a-z0-9_]*
    compatible: st/stm32-i2c
    instance: I2C1                   # checked against the MCU resource table
    scl: PB8
    sda: PB9
    rate: 100 kHz
    recovery: true                   # supplies bus-clear GPIO hooks

  adc0:
    compatible: microchip/mcp3425
    bus: i2c1 @ 0x68                 # consumed port "bus": i2c, address 0x68
    gain: 1

  oled:
    compatible: solomon/ssd1306
    bus: i2c1 @ 0x3c
```

The `<port>: <provider> @ <attachment>` form is shorthand. The long form is:

```yaml
    bus: {from: i2c1, address: 0x68}
```

A compatible is written `vendor/part`, not Zephyr's `vendor,part`. A comma
would end the value inside a flow mapping (`{compatible: microchip,mcp3425,
...}` splits at the comma), so every compact device line would need quotes.

The attachment schema (`address` for I2C; `cs`, `mode` and `rate` for SPI)
comes from the interface definition. A provider that offers several ports of
the same kind uses a dotted name: `bridge0.i2c`, `exp0.gpio.3`,
`adc_mux.ch.2`. A numeric last segment selects one line or channel of an
indexed port, and a pin name selects a named line (`mcu.PD14`). Brackets
(`gpio[3]`) are not used: inside a `{...}` flow mapping YAML would need them
quoted.

### Units and expressions

Quantities are written with units: `100 kHz`, `10 ms`, `3.3 V`, `115 kohm`,
`25 degC`. The checker knows each unit's dimension and scale. A property
declared as `frequency` rejects `10 ms`.

Expressions are a pure subset: `+ - * /`, parentheses, unit-bearing literals,
references to constant properties (`$vref`), and a few functions (`min`,
`max`, `clamp`, `abs`). They are evaluated at check time to exact rationals, then
emitted as `constexpr` values. Any expression whose value cannot be known at
check time is an error. Raw C is never pasted into output.

```yaml
    convert:
      - linear: {gain: (1.7288 V - 0.4 V) / 2.048 V, offset: 0.4 V}
```

### Reusable subgraphs (components)

Components replace an include-and-redefine-the-bus trick with explicit
parameters:

```yaml
# components/sensor_board.io.yaml
component: sensor_board
params:
  bus: {interface: i2c}             # the only thing the board must supply
  irq: {interface: gpio-in, optional: true}

devices:
  exp:   {compatible: nxp/nca9555,   bus: $bus @ 0x20, irq: $irq}
  adc_a: {compatible: ti/ads7138,    bus: $bus @ 0x10}
  rh:    {compatible: ti/hdc3020,    bus: $bus @ 0x44}
  baro:  {compatible: st/lps22hh,    bus: $bus @ 0x5c}

signals:
  diff_press_Pa:
    from: adc_a.ch.0
    unit: Pa
    convert:
      - sdp816_pa: {vdd: 3.1448 V, scale: 133 Pa, range: [-125 Pa, 125 Pa]}
```

Using a component:

```yaml
instances:
  sensors:
    component: components/sensor_board.io.yaml
    bus: bridge0.i2c                # or i2c1, or e2b_sensors.i2c, or remote0.i2c
```

Labels inside an instance are scoped as `sensors.exp`, `sensors.adc_a`, and so on.
Parameters are typed, so passing an SPI port where `bus: {interface: i2c}`
is expected is a build error.

Not built yet: components hold `devices` and `instances` only. The
`signals:` block above, with names prefixed by the instance
(`sensors.diff_press_Pa`) unless the component declares
`export_signals: bare`, is design intent; see
[description language](#description-language-extensions).

### Overlays

Overlays are explicit, ordered operations on labelled nodes. There is no
implicit deep merge.

```yaml
overlays:
  - set:    {node: i2c1, rate: 400 kHz}
  - delete: {node: oled}                 # dependants must also be deleted,
                                         # or the check fails
  - replace:
      node: sensors.baro
      with: {compatible: st/lps22df, bus: $bus @ 0x5c}
  - set:    {signal: sensors.diff_press_Pa, filter: {ewma: {alpha: 1/8}}}
```

`set` refuses keys that the node's binding does not declare. `delete` of a
node that is still referenced is an error that names every remaining
reference. Each overlay records its location, so the elaborated model can
report "defined at X, modified at Y". An overlay may carry a build-time
`when:`.

Not built yet: overlays act on nodes only; the `set: {signal: ...}` form
above is design intent (see
[description language](#description-language-extensions)).

### Presence and variants

Three overlapping mechanisms are common for this: a `disable` flag,
board-version filters and runtime instance variants. They become one predicate, `when:`, over two
kinds of variable:

- **Build-time selectors** (`board_rev`, Meson `features`). A false predicate
  removes the node from the model entirely.
- **Runtime variants** (for example an instance-ID strap read at boot).
  The node is compiled in, and its presence is decided at init.

```yaml
variables:
  board_rev: {kind: build, values: [a, b, c]}
  zone:      {kind: runtime, values: [north, south], source: board.strap}

devices:
  heater_dac:
    compatible: microchip/mcp4728
    bus: i2c2 @ 0x60
    when: board_rev >= b and zone == north
```

Presence propagates along the graph. A node is present only if its own
predicate holds and every *required* consumed port's provider is present. The
checker computes each node's effective predicate and reports it. A signal
whose source can be absent must be declared `optional: true`, otherwise the
build fails. This makes "this signal may disappear on rev A" a visible
decision.

Built: build-time selectors, presence propagation, `optional` signals, and
the check over every runtime-variant combination. Not built yet: nothing
reads a runtime variable on the target, so a node with a residual runtime
predicate cannot yet be made absent at init; see
[runtime variants](#runtime-variants-at-init).

## Bindings

A binding is the single source of truth for a node type. Every tool reads it,
so nothing has to hard-code per-driver knowledge again.

A binding is YAML embedded in a block comment in the C++ header it
describes, so a driver and its binding cannot drift apart or be found in
different places:

- **Marker.** The block opens with a line that is exactly
  `/* tasuki-io-binding/1`, which is both the marker and the format version.
  The YAML follows at column 1, and `*/` closes the block on its own line.
- **Formatting guards.** The block must sit between `// clang-format off` and
  `// clang-format on`. The repository's Google-based style reflows long
  comment lines, which would corrupt the YAML. The checker rejects a block
  without the guards, and a test confirms that clang-format leaves guarded
  blocks unchanged.
- **Several per header.** A header may hold several bindings;
  `platform/stm32/bus/driver.h` holds both `st/stm32-i2c` and `st/stm32-spi`.
- **Derived header.** `driver.header` defaults to the containing header's
  include path: relative to `lib/` for libraries, otherwise to the
  repository root.
- **Errors use header line numbers.** Diagnostics point at the header's own
  lines.

A `constexpr` string was considered instead of a comment. It adds escaping
and gives the generator nothing: the checker is Python and cannot evaluate
C++.

```cpp
// Hypothetical binding: the SC18IS604 is a design-validation case, and no
// driver or header for it exists.
#pragma once

// clang-format off
/* tasuki-io-binding/1
compatible: nxp/sc18is604
description: SPI to I2C bridge with 6 GPIO
driver:
  type: tasuki::drivers::Sc18is604        # C++ type the generator instantiates
  dependency: tasuki-drivers              # Meson dependency name

properties:
  i2c_rate: {type: frequency, enum: [369 kHz, 197 kHz, 100 kHz, 7.2 kHz], default: 100 kHz}

consumes:
  bus:
    interface: spi
    attachment: {mode: {enum: [0, 3]}, rate: {max: 1.2 MHz}}   # narrows the interface's fields
  reset:                                  # active low; polarity is the driver's business
    interface: gpio-out
    optional: true
    without: [hardware_reset]
    requires: {line: immediate}
  irq:
    interface: gpio-in
    optional: true
    without: [irq_completion]             # falls back to polling the status register

provides:
  i2c:
    interface: i2c
    capabilities:
      rate: $i2c_rate
      max_write: 96 bytes
      max_read: 96 bytes
      repeated_start: write_then_read_only   # no read-then-write, no >2 phases
      probe: true
      completion: interrupt                  # completes from SPI IRQ chain
      latency_per_transaction: 150 us        # at 100 kHz
      latency_per_byte: 95 us
  gpio:
    interface: gpio
    count: 6
    capabilities: {line: deferred, switchable: true, open_drain: true}  # each access is a bus transaction
*/
// clang-format on
```

```cpp
// lib/drivers/mcp3425.h
#pragma once

// clang-format off
/* tasuki-io-binding/1
compatible: microchip/mcp3425
description: Microchip MCP3425 16-bit delta-sigma ADC with internal 2.048 V reference.
driver:
  type: tasuki::drivers::Mcp3425
  dependency: tasuki-drivers
  init: "{$bus.device}"                   # brace initializer the generator emits
properties:
  gain:       {type: int, enum: [1], default: 1, description: The driver fixes gain 1 (configuration 0x88).}
  resolution: {type: int, enum: [16], default: 16, description: The driver fixes 16-bit conversions.}
consumes:
  bus:
    interface: i2c
    attachment: {address: {min: 0x68, max: 0x6f}}
    requires: {max_rate: 400 kHz, max_write: 1 byte, max_read: 3 bytes}
provides:
  ch:
    interface: analog-in
    count: 1
    capabilities:
      bits: $resolution
      signed: true
      full_scale: 2.048 V / $gain
      conversion_time: 1 / 15 Hz
      sample_transactions: 15             # bus cost of one sample (check 11)
      sample_bytes: 43 bytes
*/
// clang-format on
```

Interface definitions live in `lib/io/interfaces.yaml`. Each one states
its attachment schema, its capability vocabulary, and how a consumer's
`requires` is checked against a provider's `capabilities`. For example
`max_write` is a numeric `<=`, and `repeated_start` is an ordered enum
`none < write_then_read_only < full`.

The binding loader (`tools/tasuki_io/bindings.py`) checks the schema of
bindings themselves: known keys, property specs, and ports against
`interfaces.yaml`. Bindings are code: a change to one is
reviewed and tested like a driver change.

## Static checking

The checker (`tools/io_check.py`, package `tools/tasuki_io/`) runs at Meson
build time. Its errors are compiler-style: `app.io.yaml:41:9: error: ...`
followed by notes pointing at related locations. It runs in this order, and each stage only runs if the
previous one passed:

1. **Parse.** Strict YAML, known top-level keys, no anchors or duplicates.
2. **Schema.** Every node property is checked against its binding: type, unit
   dimension, range, enum, and required/optional. Unknown properties are
   errors.
3. **Resolve.** Includes, component instantiation, overlays, label scoping,
   and evaluation of expressions and `when:` predicates. The output is the IR:
   a fully explicit node and signal graph in which every value carries a
   source location.
4. **Typing.** Each consumed port must be connected to a provided port of the
   same interface kind. Attachment fields are validated by the interface
   schema (for example a 7-bit I2C address in 0x08 to 0x77, as in the HAL).
5. **Graph.** Each edge points from a **consumer to the provider it
   depends on** (`adc0 → i2c1`, `sensors.exp → bridge0 → spi1`). The graph must
   be acyclic: bridge chains are fine, but a bridge that is ultimately its
   own transport is not. Every node must reach a platform root by following
   edges.

   **Init order is provider-first.** A node appears only after every
   provider it consumes, *including optional ports that are connected*.
   Among nodes whose providers are all placed, the order is declaration
   order. That gives a deterministic, stable order, so an unrelated node
   (`adc0`) may come before a bridge (`bridge0`). The only requirement is
   that each bridge precedes its own consumers. The same order is used for
   C++ member declaration, `init()`, and the first tick. Deinit and shutdown
   use the reverse order.
6. **Capabilities.** For every edge, the consumer's `requires` must be
   satisfied by the provider's `capabilities`, using the interface's
   comparison rules. Size limits use two binding fields:
   - `requires.max_write`/`max_read` is the largest single action the driver
     issues and cannot split. The provider must satisfy `>=`.
   - `chunk: {write: {min: N}}` (not built; see
     [transport queries](#transport-capability-query-and-transfer-splitting))
     would declare that the driver splits larger payloads itself, adapting
     to `Device::capabilities()` at runtime.

   Example: an SSD1306 that sends 129-byte page writes on a bridge with
   `max_write: 96 bytes` is an error. With `chunk:` its binding could
   instead declare `chunk: {write: {min: 17}}` (one control byte plus a
   16-byte segment).
7. **Resources and attachment multiplicity.** Each interface declares, in
   `lib/io/interfaces.yaml`, how many consumers one provided port admits:

   | Multiplicity | Interfaces | Rule |
   | --- | --- | --- |
   | `multi_drop` | `i2c`, `spi`, `datagram` | Any number of consumers, each with a distinct attachment key (I2C address span, SPI chip select, UDP port). |
   | `exclusive` | `gpio-out`, `gpio` (bidirectional), `analog-out`, `stream` | Exactly one consumer: a device, *or* one `out`/`inout` signal. |
   | `shared_read` | `gpio-in`, `analog-in` | Several readers are allowed only when *every* reader declares `shared: true`. A device consumer and a signal may then observe the same channel. The provider samples once and fans out. |
   | `shared_read` with `capacity` | `ip` | Several consumers, at most the provider's `listeners` capability (lwIP's TCP listener pool). |

   The `quantity` and `configurable` interfaces, and exclusive groups that
   count as one consumer, are not built; see
   [signal layer additions](#signal-layer-additions).

   An I2C attachment occupies an **address span**, not one address. The
   binding's consumed port declares `span: K` beside its
   `attachment: {address: {min: lo, max: hi}}`, where `span` defaults to 1.
   A 24C16-style EEPROM, for example, declares `span: 8`.
   Spans on one bus must not overlap.

   Beyond attachments, exclusive resources must not be claimed twice:
   - MCU pins and peripheral instances, from the MCU resource table;
   - I2C addresses per provided bus, including the device's whole address
     range where a chip uses several addresses;
   - SPI chip-select lines;
   - expander lines.

   DMA streams and channels and IRQ vectors are not claimed (they stay in
   board code); see [resource claims](#dma-and-irq-resource-claims).

   Two signals on one output line is an error, which catches two LEDs
   accidentally described on the same pin.

   **Optional consumed ports.** A binding may mark a consumed port
   `optional: true`.
   - If it is not connected, the generator passes an empty handle, which
     returns `unavailable`. The binding must declare which features become
     unavailable (`without: [irq_wakeup]`), so the report can list them.
   - A connected optional port still orders init (check 5) and still claims
     resources (this check).
   - Presence (check 9) treats a connected optional port whose provider is
     absent the same as an unconnected one. The consumer stays present and
     runs without that feature, instead of becoming absent.
8. **Line timing classes.** A consumer that declares `line: immediate` (a
   SPI CS, the pins of a bit-banged I2C, a reset pulse with a timing
   requirement) cannot be connected to a provider whose lines are `deferred`
   (expander pins behind a bus). This is the formal version of "you can't put
   a chip select on an I2C expander", which is otherwise discovered only at
   runtime.
9. **Presence.** Effective predicates are computed. Every non-optional signal
   must be present under every variant combination. Overlays may not leave
   dangling references in any combination.
   - **Enumeration.** The checker enumerates all combinations exhaustively,
     with no sampling or heuristics. The product of the variables' value
     counts is capped at 4,096. A larger space is a build error naming the
     variables, not a partial check. Runtime variables only enumerate within
     the build combination being built.
   - **Modes.** An `inout` signal's `initial:` must be `in` (starting as an
     output would need a drive level, which is application policy), and the
     provider must declare `switchable: true`. Exclusive groups are not
     built.
   - **Runtime variants** are only checked, not yet evaluated on the
     target. The intended latching at init is described under
     [runtime variants](#runtime-variants-at-init).
10. **Units and conversions.** Each signal's conversion pipeline must type-check
    dimensionally: channel output unit, then each stage's input and output, then
    the signal's declared `unit`. Arguments are checked against the conversion
    library's signatures.
11. **Sampling budget.** For each I2C bus, the checker sums the sampled
    channels' rates times their bus cost (the driver's declared
    `sample_transactions` and `sample_bytes` at the bus rate, plus the
    provider's `latency_per_transaction`). It warns above 50% and fails
    above 80% of the bus's time, and it rejects a channel sampled faster
    than its `conversion_time`. This replaces per-target rate hacks with a
    visible calculation, and the report shows the numbers. The design's
    unit was the [serialization domain](#serialization-domains), which is
    not built; see [domains and leases](#serialization-domains-and-leases).
12. **Identity.** Stable IDs are compared against `io.lock` (see below).

Each rule has unit tests: a good description that passes and a minimal bad one
that fails with the expected message. They live under `tests/io_check/`.

### Stable identity

Every node and signal has a **path** (`sensors.diff_press_Pa`) and an
**ID** (`u16`). IDs are allocated on first appearance and recorded in
`io.lock`, with separate ID spaces for nodes and signals:

```yaml
# io.lock: written by `tools/io_check.py check ... --update-lock`, committed
lock: tasuki-io-lock/1
nodes:
  mcu: 1
  i2c1: 2
signals:
  board_temp_C: 1
  sensors.diff_press_Pa: 2
retired:                 # never reused
  nodes: [7, 9]
```

The rules:

- A build fails if a present node or signal has no lock entry, unless
  `--update-lock` is passed. CI never passes it, so additions and renames
  always arrive as a reviewed lock diff.
- IDs are never reused: removing an entry by hand means adding its ID to
  `retired`.
- A locked path that is absent from a build is **not** an error. One lock
  serves every build variant, such as both boards, and a node may exist on
  only one of them. (An earlier draft made this an error; that would fail
  every single-board build.)
- Wire protocols, telemetry, logs and `io.json` use IDs, so adding a signal
  never renumbers others. Renames need an explicit `renamed_from:`, which
  keeps the ID.

The C++ enum order is declaration order. Nothing on the wire depends on it.

## Runtime: interfaces and providers

### Starting point

The new layer started from these pieces, which existed at `3e3bf7f`. The
last column records what became of each.

| Existed at `3e3bf7f` | Where | Outcome |
| --- | --- | --- |
| `hal::Device<Action>`, `Callback`, `Result`, `Completion` | `lib/hal/transaction.hpp` | Kept unchanged as the driver-facing transport handle |
| `hal::Controller<Backend, Timing, Critical, N>` | `lib/hal/controller.hpp` | Kept as the MCU I2C/SPI provider |
| `hal::Registry`, `hal::BusRegistry` | `lib/hal/registry.hpp` | Replaced by generated wiring and `io::Runtime` init, then removed (no backward compatibility; see the plan's decision P4) |
| `hal::I2cModule<Event, Buses...>` (`i2c scan/reset/stats`) | `lib/hal/adapters/i2c_module.hpp` | Replaced by `io scan/reset/stats`, then removed at the end of phase 3 |
| Task-time bus lease (`acquire`/`release`) | `examples/stm32_console/i2c_probe.hpp` (`app::I2cBus`) | Kept per provider: every I2C provider (`stm32::I2cController`, `BitBangI2c`, `RemoteBus`) has `acquire`/`release`, which `io scan`/`io reset` and the remote-bus server use. Domain leases are [not built](#serialization-domains-and-leases). |
| STM32 I2C/SPI backends, `I2cRecoveryPins`, `PinIdentity`, `pend()` | `platform/stm32/bus/driver.h`, `platform/stm32/families/stm32h5/bus.h`, `platform/stm32/families/stm32h7/bus.h` | MCU I2C providers, generated as `stm32::I2cController` (SPI has a binding but no generated provider). `I2cRecoveryPins` still supplies bus-clear recovery through `hal::i2c::BusClearPins` (`lib/hal/i2c/bus_clear.h`); it did not become a `gpio::Line`. |
| Fake buses and simulated interrupt domain | `platform/fake/bus.hpp`, `platform/detail/synchronized.hpp` | Host providers. The completion relay is a scheduler timer on every platform. |
| `drivers::Mcp3425`, `drivers::Ssd1306` + `Ssd1306Module` | `lib/drivers/` | First bound drivers |
| F5 composition (Meson feature entries, `Components`) | `examples/stm32_console/meson.build`, `composition.hpp.in` | Target for generated member declarations |

Everything else in this document is new: the description language and
checker, `gpio::Line`/`gpio::Pin`, channel interfaces, `io::Runtime`, the
completion relay, readiness generations, bridges, the remote-bus protocol
and the signal layer.

### Reusing the existing HAL handles

The existing `hal::Device<Action>` is already the right seam. It is a copyable
`{void* owner, size_t index, const Operations*}` handle, and its `start()`
admission, borrowed-buffer, exactly-once completion and no-queue contract are
already specified and tested. This design **keeps `hal::i2c::Device` and
`hal::spi::Device` as the driver-facing handle**, unchanged. It is the
function-pointer, runtime-swappable boundary that F3 calls for.

Drivers such as `drivers::Mcp3425` therefore need no change. What changes is
who implements `Device::Operations`:

| Provider | Implements `i2c::Device::Operations` by |
| --- | --- |
| `stm32::I2cController` (`platform/stm32/bus/i2c_controller.hpp`), wrapping `hal::Controller` over the STM32 backend | Existing MCU path, IRQ-driven (unchanged). |
| `BitBangI2c` (`platform/stm32/bus/bitbang.hpp`): `hal::Controller` with the `hal::i2c::BitBang<Lines, Timing>` backend | Tasuki timer steps on two immediate open-drain lines. |
| `drivers::Sc18is604` (design case, not built) | Translating each action list into SPI transactions on its consumed `spi::Device`. |
| `drivers::Ad330x` (E2B; design case, not built) | Encoding FIFO_WRITE frames on a consumed `net::L2Endpoint`. |
| `io::RemoteBus` (`lib/io/remote/client.hpp`) | Encoding the [Tasuki remote-bus protocol](#tasuki-remote-bus-protocol) on a consumed `net::Datagram`. |
| `platform::fake::ScriptedBus` | Scripted host tests (`platform/fake/bus.hpp`). |

The registry-time address table also stays. Each provider is templated on the
number of attached devices `N`, receives its device table (the I2C addresses,
`{{{0x68}, {0x3c}}}`) from the generator, and keeps statistics. The checker has already rejected
duplicate addresses. The runtime check remains as a cheap backstop.

### Small additions to the transport contract

1. **Completion context: unchanged.** The HAL contract stays exactly as
   [specified](../spec/platforms.md#completion-contract): the callback runs
   in interrupt context, in the serialized interrupt domain shared with the
   HAL timer, and may chain the next `start()`. Every provider must satisfy
   that contract, including bridges whose upstream completes elsewhere.
   - A bridge whose upstream completes in that interrupt domain (the
     SC18IS604 from the SPI IRQ, bit-banged I2C from the timer IRQ) completes
     downstream directly from the upstream callback.
   - A bridge whose upstream completes in **task context** (the remote bridge,
     whose replies arrive from the network task) must **hand off before
     completing**. As built, `io::RemoteBus` keeps the result in its own
     staging and arms a 1 µs scheduler timer from its tick. The timer
     callback runs in the HAL interrupt domain (TIM2 on STM32, the simulated
     domain of `platform/detail/synchronized.hpp` on host) and calls the
     consumer (`lib/io/remote/client.hpp`). A provider has at most one
     transaction in flight, so one pending timer per bridge is enough and
     there is no queue.
   - The design's dedicated relay, an otherwise-unused NVIC vector pended
     with `NVIC_SetPendingIRQ`, was not built; see
     [completion relay](#completion-relay-interrupt).

   Consumers therefore keep a single rule: callbacks are interrupt context.
   Bindings still record each provider's *upstream* context, for latency
   diagnostics only.
2. **Capabilities query (not built).** The design adds
   `Device::capabilities()`, returning a `constexpr` struct for generic
   tools; see
   [transport queries](#transport-capability-query-and-transfer-splitting).
3. **Deadlines.** The rules below make one deadline cover one whole
   transaction, owned by the provider the driver called:
   - **What it covers.** A transaction's deadline is end-to-end: from
     acceptance by `start()` until the downstream completion is delivered. It
     covers all transport hops, bridge steps and device time. There is exactly
     one deadline per downstream transaction.
   - **Who computes it.** The provider whose `start()` the driver called (the
     *top provider*), once, at acceptance:
     `deadline = now + budget + allowance`.
     - `budget` is the driver's explicit timeout, or the HAL's existing
       automatic estimate (the pauses plus `max(10 ms, 4 × wire time + 1 ms)`)
       when none is given.
     - `allowance` is fixed per provider. It is zero for MCU controllers
       and bit-banged I2C, so their behavior is unchanged, and 50 ms for
       `io::RemoteBus`. The design's static `overhead(actions)`, computed
       from the action list and the declared `latency` capabilities down the
       bridge chain, is [not built](#deadline-allowance-from-declared-latency).

     The provider never tries to measure how much of the budget the device
     used. The driver states how long it is willing to wait for the device,
     and the provider adds a fixed allowance for the path it knows it adds.
   - **Who enforces it.** Only the top provider enforces the downstream
     deadline. A bridge gives each upstream sub-transaction its own deadline,
     no later than the remaining downstream deadline.
   - **At expiry.**
     - The bridge completes downstream with `timeout` as soon as no borrowed
       downstream buffer is in use. Bridges stage payloads in their own
       buffers, so that is immediate.
     - The bridge stays `busy` until the upstream has also released its
       staging buffers. Late upstream replies are discarded by sequence
       number.
     - If writes may have reached the device, the status is `uncertain`
       instead of `timeout` (see below).
   - **What it replaces.** This removes the need for a blanket timeout
     floor sized for the slowest transport. Driver timeouts remain
     device-time budgets, and the transport allowance is explicit per
     provider.
4. **New status values.** `unavailable` (provider not ready, or a link is
   down) and `uncertain` (a write may or may not have reached the device, for
   example a remote link lost after send). Drivers must not blindly replay a
   transaction that completed with `uncertain`.

### GPIO: two line classes

Tasuki had no GPIO abstraction before this layer. The new one must handle MCU pins
(cheap, synchronous, ISR-safe) and expander pins (each access is a bus
transaction) without hiding that difference.

- **`gpio::Line` (immediate):** only MCU pins and similar memory-mapped
  sources provide it (`stm32::Gpio`, `Mcu::line<'E', 11>()`). SPI chip
  selects, bit-banged buses and recovery pins require immediate lines. The
  STM32 backends' existing `PinIdentity` and `I2cRecoveryPins` hooks were
  kept as they are: I2C bus-clear recovery still drives its pins through
  `hal::i2c::BusClearPins`, not through `gpio::Line`.

  | Operation | Contexts | Guarantee |
  | --- | --- | --- |
  | `set(Level)` (high releases an open-drain line) | Task and interrupt | One atomic register write (STM32 `BSRR`); no read-modify-write, no lock, no wait. Safe against concurrent `set` of *other* lines on the same port. |
  | `get() -> Level` | Task and interrupt | One register read (`IDR`); no debouncing or filtering. |
  | `configure(Mode)` | **Task context only**, with no transaction using the line | May read-modify-write mode, pull and AF registers inside a short critical section. Not callable from interrupts. |

  Here *bounded cost* means a fixed number of register accesses that never
  wait on hardware state. Anything that needs timing, such as a pulse width,
  a bus-clear clock or a bit-bang half period, is sequenced by the
  *consumer's* state machine with timer callbacks, exactly as the existing
  I2C bus-clear recovery is (at least 5 µs phases, timer steps at least
  10 µs apart). The line itself never delays.

  A line is exclusively owned by one consumer (check 7), so two consumers
  never race on one line. A consumer that switches a line between modes, as
  I2C recovery switches from alternate function to open-drain GPIO, does so
  only from task context and only while it holds that line's peripheral
  quiesced. This is what the `enter`/`leave` hooks of
  `hal::i2c::BusClearPins`, which `I2cRecoveryPins` implements, already do.
- **`gpio::Pin` (deferred):** a latched shadow model.
  - `write(Level)` records the request and returns at once; the provider's
    tick flushes it. The NCA9555 writes all pending output changes in
    one transaction. A generic `gpio::Group` write across pins is not built.
  - `read()` returns a `Sample`: the last attempt's status and the last good
    level with its age.
  - `pending()` lets a consumer wait until a write has reached hardware.
  - `set_direction(Direction, optional<Level>)` is the deferred
    direction change that `inout` signals use. It is offered only by
    providers whose binding declares `switchable: true`. An immediate
    `gpio::Line` implements the same request with its task-context
    `configure()`, writing the level before enabling the output driver.
  - After provider recovery, the provider re-applies the last **commanded**
    state, not a default. It never chooses a "safe" value on its own; that is
    [application policy](#output-safety-is-application-policy).

  The reverse, a deferred pin where an immediate line is required, is
  forbidden by check 8. No line-to-pin adapter was needed: the signal layer
  accepts either kind of channel.

### Analog and quantity channels

- **`analog::In`** produces a raw code plus channel metadata: bits,
  signedness, full-scale voltage (from the binding and properties), and the
  sample timestamp and status. The provider's tick does the sampling; reads
  return the latest sample. Conversion to volts uses the metadata, so no
  per-input-type switch statements are needed.
- **`analog::Out`** accepts a code, with deferred semantics like
  `gpio::Pin`: `pending()` until hardware holds it, and `readback()` for the
  code last read back. Signals with a `unit:` convert to a code themselves.
- Not built yet: **`quantity::In<Unit>`**, for sensors that report
  engineering units themselves (HDC3020 humidity and temperature, LPS22
  pressure), and further kinds (`counter::In`, `frequency::In`, `pwm::Out`).
  Each would be one entry in `interfaces.yaml` and one small C++ interface;
  see [signal layer additions](#signal-layer-additions).

All channel handles follow the same pattern as `hal::Device`: a copyable
`{owner, index, ops}` value with function-pointer dispatch. That keeps
drivers swappable without virtual functions and matches F3's rule.

### Driver shape

Drivers keep the recommended `request / tick / result / reset` shape. As
built, a generated node is a class with a passive constructor taking its
consumed ports (from the binding's `driver.init` template), plus optional
lifecycle hooks that `io::Runtime` finds by name:

```cpp
// lib/drivers/mcp3425.h (abridged)
class Mcp3425 {
 public:
  explicit Mcp3425(const hal::i2c::Device& device);  // passive: no hardware access

  hal::Status request();                    // start one conversion
  void tick(std::uint64_t now);             // advances its StateMachine
  std::optional<Sample> result() const;

  // Provided port, as a handle; usable before init (passive).
  io::analog::In channel(std::size_t index);
};
```

The runtime calls each hook only if the type has it: `validate()`,
`init(scheduler)` or `init()`, `tick(now)`, `faulted()` (health),
`statistics()` (`io stats`), `invalidate()` (a provider recovered) and, for
I2C providers, `acquire`/`release`, `probe` and `reset`. Properties reach a
driver as template or constructor arguments through the binding's
`driver.type` and `driver.init` templates, not as a `Config` struct, and
readiness is computed by the runtime from `faulted()` rather than exposed by
the driver as a `Readiness` value (see [readiness](#readiness)).

Generated code only constructs and wires drivers; it never calls driver
internals. A driver that is not yet ported can be wrapped by a thin adapter.

## Runtime: bridges

A bridge is a driver that consumes a transport and provides another one. The
design must cover four bridge kinds, each validated against a real case:

| Bridge | Consumes | Provides | Notes |
| --- | --- | --- | --- |
| Bit-banged I2C | 2 × `gpio::Line` (immediate, open-drain), a timer | `i2c` | Runs in timer callbacks, like the existing bus-clear sequence. Completion context: timer IRQ. |
| SC18IS604 | `spi`, optional reset/IRQ lines | `i2c`, 6 × `gpio::Pin` | Multi-step sequence per I2C transaction: write buffer, trigger, poll or IRQ, read status, read buffer. |
| AD330x E2B | `net::L2Endpoint` (EtherType 0xAAC5) | `i2c`, *or* `analog::In` set (SMC mode) | Must synthesize NACK detection from status registers and reconfigure after node power loss. |
| Tasuki remote bus | `net::Datagram` (UDP) | `i2c`, `spi`, `gpio::Pin` | Our own protocol for reaching another Tasuki board's buses. |

**Plan versus validation case.** Only bit-banged I2C and the Tasuki remote bus
were planned for implementation, and both are built. The SC18IS604 and AD330x rows are
**design-validation cases**: the abstractions must be able to express them.
They are not scheduled. Hardware validation of bridging uses the local two-board
setup described under [the remote-bus protocol](#tasuki-remote-bus-protocol).

### Translation model

A bridge provider owns one `core::StateMachine` per in-flight transaction (in
practice one, since providers do not queue). A typical sequence:

1. `start()` validates the action list against the bridge's capabilities,
   claims the bridge (or returns `busy`), copies addressing and arms the
   deadline. It never blocks.
2. The state machine issues upstream transactions. Each upstream completion
   callback advances it: synchronously in the callback for IRQ-chained
   bridges like the SC18IS604, or by scheduling the bridge's task when the
   next step needs task context or a delay.
3. Bridge-specific semantics are resolved inside the bridge:
   - E2B: snapshot `NUM_TRANS`, send, poll status until the count advances,
     then map NACK bits.
   - SC18IS604: read I2C status and distinguish device NACK from bridge
     failure.
   - Remote: wait for the matching reply sequence.
4. Exactly one downstream completion is delivered, with the original borrowed
   action span, once no borrowed downstream buffer is in use. It is delivered
   in the HAL interrupt domain: directly, if the last upstream step completed
   there, or otherwise through the completion relay, a 1 µs scheduler timer
   (see [completion context](#small-additions-to-the-transport-contract)).

The F3 rule "completion is the release point" applies at every level. A bridge
never completes downstream while an upstream transaction still holds a buffer
the downstream caller lent it. The E2B and SC18IS604 bridges stage payloads in
their own buffers, sized by their `max_write`/`max_read` capabilities. The
remote bridge serializes into its own datagram buffer.

### Serialization domains

Not built: this section is design intent. What exists is a task-time lease
per I2C provider (`acquire`/`release`), and the sampling budget is computed
per bus. See [domains and leases](#serialization-domains-and-leases).

A lock is needed per bridge, not per bus peripheral: with several tasks
sampling, a transaction slipped in between steps makes the
node's status belong to someone else. The model makes this explicit.

- Every provider belongs to a **serialization domain**. An MCU controller is
  its own domain. A bridge's provided bus is a domain whose operations each
  hold the bridge's upstream attachment for their whole multi-step sequence.
  The bridge does this internally, using an upstream **lease**.
- **Leases** generalize the existing `I2cBus::acquire/release`. A lease is a
  task-time claim on a domain that spans a *sequence* of transactions, for
  example a conversion wait or a scan. While a lease is held, `start()` from
  any other holder returns `busy`. The domain is computed by the checker. A
  driver asks for `device.lease()` and gets the right domain without knowing
  whether it is bridged.
- The sampling-budget check (rule 11) works per domain, which is exactly the
  resource that bridges make scarce.

### Remote autonomous sampling

The AD3301's SMC runs a stored I2C transaction table and pushes results
upstream. It cannot coexist with request/response I2C on the same node,
because the transaction counter and FIFO cannot be shared. The model handles
this as an **alternative set of provided ports**:

```yaml
provides:
  one_of:
    - i2c:      {interface: i2c, capabilities: {max_write: 32 bytes}}
    - sampled:  {interface: analog-in, count: dynamic, mode: offloaded}
```

In `sampled` mode, the downstream chip drivers do not run on the MCU. Their
bindings declare an `offload` recipe: the transaction list and the decoding of
the result bytes. The bridge programs the node with that recipe, and the
signals bind to `e2b_sensors.sampled.N`. Choosing a mode is a build-time
choice. This is an extension point only; nothing in phases 1 to 4 depends on
it.

### Tasuki remote-bus protocol

This is a small request/response protocol over UDP. One Tasuki board runs
`io::RemoteBusServer`, which exposes some of its provided ports, listed in its
description. Another board uses `io::RemoteBus` as the provider of the served
I2C bus and lines (a served SPI bus is designed but not built); the host
client is `tools/tasuki_io/remote.py`.

- **Frame:** `version u8 | kind u8 | flags u8 | session u16 | seq u16 | port u16 |
  op u8 | len u16 | payload | trailer_len u8 | trailer`, then CRC32 (in
  addition to the UDP checksum).
- **Operations:** `xfer` (an encoded action list: phase kinds, lengths, write
  bytes), `probe`, `reset`, `gpio_write`, `gpio_read`, `gpio_direction`,
  `describe` (returns the
  served ports and their capabilities, so the client can check them against
  its own description at link-up; as built, it checks the I2C rate).
- **Ordering and failure:**
  - One outstanding request per port, and each request is idempotency-tagged
    by `seq`. The server keeps the last reply per port and resends it for a
    duplicate `seq`, so retransmission never replays a write.
  - Client timeouts produce `timeout` if nothing was acknowledged, or
    `uncertain` if a send succeeded but no reply arrived.
  - A `session` change (server reboot), or three expired requests in a row,
    takes the link down: the provider reports `faulted()` and `start()`
    returns `unavailable`. When the link is back, the runtime bumps its
    readiness generation and invalidates its consumers.
- **Security: out of scope (decided).** No authentication, encryption or
  replay protection is designed here. Two placeholders keep it possible
  without a format break:
  - **In the frame:** `flags` bit 0 (`trailer_is_auth`) and the `trailer`
    are reserved. Version 1 always sends `flags = 0` and `trailer_len = 0`.
    Receivers reject nonzero values with an `unsupported` reply, never by
    silently ignoring them. A later version could carry a MAC or tag in the
    trailer.
  - **In the graph:** the remote bridge *consumes* a `net::Datagram` port.
    It does not open sockets itself. A future secured transport is just
    another node providing `net::Datagram` (for example `secure-datagram`
    consuming a plain UDP endpoint), inserted between the bridge and lwIP.
    It needs no changes to the bridge, drivers or signals.

**Hardware setup.** The local fixture is a NUCLEO-H563ZI and a
NUCLEO-H755ZI-Q on the same Ethernet LAN; see [the fixture](#two-board-fixture).
Each board already has a real I2C device:

- the H563 has the MCP3425 on I2C1;
- the H755 has the SSD1306 on I2C1.

So both directions can be tested:

- The H563 runs `RemoteBusServer`. The H755 reaches the MCP3425 through
  `io::RemoteBus` and runs the same MCP3425 driver and checks as the
  direct-bus HIL case, so the direct and remote results can be compared.
- The H755 serves its SSD1306 to the H563. Its 129-byte page writes exercise
  larger transfers and check `max_write` handling.

The HIL harness's two-board configuration is `tests/hil/pair.toml` (see
`tests/hil/pair.toml.example`), which names one single-board configuration
per board. Board addresses come from DHCP, so the harness reads them from
each board's `net status` and never hard-codes them.

Host tests (`tests/io_remote/`) run the server and client over an in-process
UDP loopback, and check frames against the Python reference codec.

## Runtime: lifecycle, readiness and recovery

### Readiness

`io::Runtime` (`lib/io/runtime.hpp`) derives each member's health; drivers
do not expose a readiness value of their own:

```cpp
enum class Health : std::uint8_t { absent, down, ready, faulted };
```

- A member is `ready` when it initialized and its `faulted()` (if it has
  one) is false, and `faulted` when `faulted()` is true or its validate or
  init failed. A member left uninitialized because a provider it depends on
  failed is `down`. `absent` is reserved for runtime-variant presence and is
  not produced yet.
- The runtime keeps a **generation** per member, incremented every time the
  member becomes `ready` (1 after init).
- From the second generation on, which means a recovery, every direct
  consumer of that member (from the generated `kEdges`) gets
  `invalidate()`, and re-establishes its device state on its next ticks.
  The NCA9555 rewrites its commanded state; the MCP4728 re-applies its
  commanded codes. This one rule replaces hard-coded recovery step lists,
  special "untried" states for remote buses and application-level retries
  of chip init.

The design's richer per-node `Readiness {health, generation}`, with
`initializing` and `degraded` states and consumers that drop to `down`
while a provider is away, was not built; see
[node readiness](#node-readiness-states).

### io::Runtime module

The generated composition includes one `io::Runtime` scheduler module, a
normal Tasuki module with an instance name (default `io`). It is responsible
for:

- `init()`, at stage 1: `validate()` on every member, then `init(scheduler)`
  or `init()` in provider-first order (check 5), with failure isolation (see
  [byte streams](#composition-and-lifecycle)). This is all passive
  configuration; no hardware transfer happens during module init, as in the
  I2C module it replaced.
- A fixed 1 ms periodic task that ticks each member that has `tick(now)`,
  in init order, then the signals. Nodes that need a faster response can
  schedule their own task or timer. The design's tick rate generated from
  the fastest requirement was not built; see
  [runtime tick rate](#runtime-tick-rate).
- Readiness generations and automatic recovery (below).
- Commands, one set for every board:
  - `io tree`: graph order, lock IDs, health and generation;
  - `io stats`: transfer counters, remote round trips, and achieved signal
    sample rates;
  - `io signals`, `io read <signal>`, `io write <signal> <value>`,
    `io mode <signal> [in | out <value>]`;
  - `io scan [bus]`: works on any I2C provider, including bit-banged and
    remote buses, and replaced `hal::I2cModule`;
  - `io reset [bus]`.

The scheduler sees no dynamic registration: node types and counts are fixed
by the runtime's template parameter pack, and the node table is generated
`constexpr` data.

### Recovery

Recovery policy lives with the node that owns the resource.

- An MCU or bit-banged I2C controller uses its existing bus-clear `reset()`.
- The remote bus recovers its own link (rediscovery and `describe`), so its
  nodes set `auto_reset: off`.
- Drivers such as the NCA9555 and MCP4728 retry after 100 ms on their own
  and report `faulted()` meanwhile.

As built, `io::Runtime` resets a faulted I2C provider automatically, through
the same leased path as `io reset`: the first attempt is immediate, then the
backoff doubles from 100 ms to 5 s, starting afresh after each recovery. A
node sets its own policy with `auto_reset: {backoff: <time>, max: <time>}`
(carried in `NodeInfo::backoff_ms` and `max_backoff_ms`), or turns it off
with `auto_reset: off`. A bus held low at startup is the first case of this
policy. Consistent with the HAL, nothing ever silently replays an
interrupted transaction.

These rules hold as built:

- **Ownership.** `reset()` is only called by `io::Runtime`, or by the
  `io reset` command routed through it. Drivers never reset their
  providers.
- **No interleaving.** A reset leases the bus first, so it never lands in
  the middle of a client's transaction sequence.

The design's failure-counting policy (`recovery: {after_failures: 3,
backoff: 100 ms..5 s}`), failure attribution between device and transport,
and one recovery at a time per bridge chain were not built; see
[recovery policy](#failure-counting-recovery-policy).

## Runtime: the signal layer

Signals are the only things application code normally touches. They are
strictly above the device layer: a signal names a channel, and no device can
name a signal.

### Declaration

```yaml
signals:
  board_temp_C:
    from: adc0.ch.0                      # analog::In
    unit: degC
    convert:
      - divider: {r_top: 10 kohm, r_bottom: unknown, v_ref: 3.3 V}  # volts -> ohms
      - ntc_beta: {r0: 10 kohm, t0: 25 degC, beta: 3950 K}
    filter: {ewma: {alpha: 1/16, max_step: 5 degC}}
    sample: {period: 100 ms}
    range: [-40 degC, 125 degC]           # out of range sets status, not clamped

  heater_on:
    to: exp0.gpio.3                      # gpio::Pin (deferred)
    kind: bool                            # native type bool, via polarity
    active: low                           # true drives the line low

  door_switch:
    from: mcu.PC13                        # gpio::Line
    kind: level                           # native type gpio::Level, no polarity

  adc_raw_ch2:
    from: adc_a.ch.2
    kind: uint                            # native: raw code, exactly as sampled

  valve_pct:
    to: dac0.ch.1
    unit: percent
    convert:
      - linear: {gain: (1.7288 V - 0.4 V) / 100 percent, offset: 0.4 V}
    limit: [0 percent, 100 percent]
    readback: true                        # provider can report the actual output

  sense_bus:
    at: mcu.PB2                           # gpio::Line, direction inout
    kind: level
    modes: [in, out]
    initial: in                           # mode at init; no output value implied

# One configurable channel, two functions: separate signals, one exclusive group.
  ch0_volts:
    from: aio0.ch.0                      # aio0 provides a `configurable` channel
    function: analog-in
    unit: V
  ch0_current:
    to: aio0.ch.0
    function: analog-out
    unit: mA

groups:
  ch0_function:
    exclusive: [ch0_volts, ch0_current]
    initial: ch0_volts
```

Not built yet in this example: the `uint`/`int` raw form is built, but
configurable channels (`function:`) and `groups:` are design intent; see
[signal layer additions](#signal-layer-additions). The built set of keys is
in the [specification](../spec/io.md#signals).

### Direction and mode

All signals share **one namespace**: one declaration map, one ID space in
`io.lock`, one descriptor table and one set of tools. A signal's
**direction** is fixed in the description and encoded in its C++ handle
type. Only `inout` signals have a **mode** that changes at runtime.

| Direction | Declared by | Handle | `read()` returns | `write()` |
| --- | --- | --- | --- | --- |
| `in` | `from:` | `InputRef<T>` | Sampled value | Does not compile |
| `out` | `to:` | `OutputRef<T>` | Last *confirmed* write | Yes |
| `inout` | `at:` plus `modes:` | `InoutRef<T>` | Sampled value in `in` mode, last confirmed write in `out` mode | Only in `out` mode; otherwise `wrong_mode` |

An explicit `direction:` key is allowed, but it must agree with
`from:`/`to:`/`at:`. Every signal is readable; only `out` and `inout`
signals are writable. Device-layer lines consumed by drivers (chip selects,
resets) are not signals and are unaffected by any of this.

**Mode rules for `inout` signals:**

- **Declared modes only.** `modes:` lists the allowed modes and `initial:`
  selects the mode at init; as built it must be `in`. The checker verifies that the provider supports
  switching direction at runtime (`directions: [in, out]` with
  `switchable: true` in its binding).
- **One native kind across modes.** A mode change never changes the
  signal's `kind`, unit or conversion pipeline, so D2's "one exact native
  kind" still holds. A conversion used by an `inout` quantity must therefore
  be invertible (see readback below).
- **Mode changes are requests.**
  - `set_mode(ref, Mode::in)` and `set_mode(ref, Mode::out, value)` are
    called from task context. Switching to `out` *requires* the output
    value. There is no implicit or default drive level; choosing one is
    application policy (D5).
  - They return `ok` when accepted, `busy` while a previous mode change is
    still pending, `invalid_argument` for an undeclared mode, or
    `unavailable`.
  - The provider applies the change like a deferred write, and `pending()`
    reports it. `mode(ref)` returns `{commanded, confirmed}`.
- **Glitch-free ordering.** On a switch to `out`, the provider writes the
  output value before enabling the driver. On a switch to `in`, it disables
  the driver first. Every built provider (MCU lines, the NCA9555, the remote
  bus's lines) guarantees this; the `glitch_free: false` capability for one
  that cannot is not built.
- **Readings restart on a mode change.** A confirmed mode change clears
  `last`, because a sampled input and a commanded output are different
  facts. Age then starts again from the first reading in the new mode, so no
  reading carries over with a misleading age.
- **Recovery** re-applies the last *commanded* mode and value, just as for
  outputs. The runtime never picks a mode of its own.
- **Telemetry and tools** see `direction` per signal, plus the confirmed
  mode of each `inout` signal as part of its sample.

**Exclusive groups (software-configurable channels; not built).** Some chips let one
channel act as an ADC input, a DAC output or a GPIO. Each function is a
separate signal with its own fixed direction, kind and unit, bound to the
same channel with a `function:`. The signals are placed in a `groups:` entry
with `exclusive:` members:

- At most one member is **active**. `initial:` names the member that is
  active at init. `io.select(group, member)` switches it: from task context,
  deferred, and following the same request and ordering rules as
  `set_mode`. Selecting an output member takes its output value, as
  `set_mode` does.
- An inactive member reads `status = inactive`, keeping its last reading
  (which goes on ageing). Writes to it return `wrong_mode`.
- Group changes clear `last` on the newly active member, as mode changes do.
- The provider's binding declares the functions the channel supports
  (`interface: configurable, functions: [analog-in, analog-out, gpio-in,
  gpio-out]`), and the checker verifies each member's `function:`.

### Readback

`out` and `inout` signals may declare `readback: true` when their provider
declares the `readback` capability. Examples are a GPIO input register
behind a driven pin, a DAC's output-register read, or an expander's
input-port read of an output pin. Readback is a **view**, not a different
signal:

- `io.read_back(ref) -> Sample<T>` returns the *observed* value, sampled on
  the signal's `sample:` period, with the usual `status`/`last`/age rules.
  `read()` keeps returning the confirmed commanded value.
- For `quantity` outputs, readback converts the provider's raw value back
  through the inverse pipeline. Every stage must declare an inverse in
  `lib/io/conversions.yaml`, or the check fails. (The design's fallback, a
  `read_back_raw()` view for pipelines without inverses, is not built.)
- Comparing commanded with observed values (for example a shorted output or
  a stuck valve) is application policy. The layer only reports both.

### Value kinds and views

Every signal has exactly one **native kind**. Its value is stored and
delivered as that kind, without passing through a float.

| `kind:` | Native C++ type | Typical source |
| --- | --- | --- |
| `level` | `gpio::Level` (`low`, `high`) | A GPIO line read or written as an electrical state |
| `bool` | `bool` | A GPIO line with declared polarity (`active: low/high`); logical asserted/deasserted |
| `uint` | `std::uint32_t` | A raw ADC code, a counter, a register field |
| `int` | `std::int32_t` | A signed raw code (for example MCP3425 output) |
| `enum` (not built) | A generated `enum class` | Multi-state inputs (selector switches, multi-pin states); values listed in the description |
| `quantity` | `units::Quantity<Dim, float>` | Converted analog values, sensor readings in engineering units |

The kind is inferred where it is unambiguous:

- a GPIO source with `active:` gives `bool`; without it, `level`;
- an `analog::In` source with no `convert:` gives `uint` or `int`, by the
  channel's signedness;
- any `convert:` pipeline gives `quantity`.

An explicit `kind:` that contradicts the source is a check error.

**Views** are additional, read-only representations derived from the native
value. Each is available only where it makes sense, and the checker enforces
this:

| View | Available for | Meaning |
| --- | --- | --- |
| `raw` | Any signal from an `analog::In` | The channel's integer code before conversion (`uint`/`int`) |
| `volts` | `analog::In` sources with full-scale metadata | Pin voltage as `Quantity<Voltage, float>` |
| `float` | `quantity`, and `uint`/`int` signals that declare `scale:` | Unit-bearing float value |
| `level` | `bool` GPIO signals | Electrical level before polarity |
| `readback` | `out`/`inout` signals declaring `readback: true` | Observed output value; see [readback](#readback) |

So a `bool` signal has no float view. A raw `uint` ADC signal has a `raw`
view, plus a `float` view only if the description gives it an explicit
`scale:` (the `scale:` view is not built yet).

### C++ API

The generator emits a `constexpr` descriptor table (`kSignals`) and typed
handles in `gen::signals`. A handle holds the signal's index in that table;
its first template argument is the native type, so typed reads are exact, and
its second is the set of views (`io::views::...` flags) it offers. Reads and
writes go through the generated `io::Signals` member, `io.signals`:

```cpp
namespace app::gen::signals {
  using namespace tasuki::io;
  inline constexpr InputRef<units::Kelvin, views::floating> board_temp_C{0};
  inline constexpr OutputRef<bool, views::level> heater_on{1};
  inline constexpr InputRef<gpio::Level, 0u> door_switch{2};
  inline constexpr InputRef<std::uint32_t, views::raw | views::volts> adc_raw_ch2{3};
  inline constexpr InoutRef<gpio::Level, 0u> sense_bus{5};
}

// Application module: native, exact types.
auto t = io.signals.read(signals::board_temp_C);   // io::Sample<units::Kelvin>
if (t.last && t.last->age < 2'000'000) { use(t.last->value); }  // caller's freshness policy (us)

auto code = io.signals.read(signals::adc_raw_ch2); // io::Sample<std::uint32_t>

io.signals.write(signals::heater_on, true);        // returns io::Status; deferred commit
// io.signals.write(signals::door_switch, ...);    // compile error: input signal

io.signals.set_mode(signals::sense_bus, io::Mode::out, gpio::Level::low);  // value required
auto m = io.signals.mode(signals::sense_bus);      // {commanded, confirmed}

// Views: only compile when the handle carries that view.
auto v = io.signals.read_volts(signals::adc_raw_ch2);   // Sample<units::Volts>
// io.signals.read_level(signals::door_switch);         // compile error: no level view
```

```cpp
template <typename T>
struct Reading {
  T value;
  core::Time age;            // microseconds since acquisition, at the moment of read()
};

template <typename T>
struct Sample {
  // Outcome of the most recent acquisition attempt:
  //   ok, not_attempted, device_error, out_of_range, absent, inactive
  SampleStatus status = SampleStatus::not_attempted;
  // Most recent *successful* reading. Empty until the first success.
  std::optional<Reading<T>> last;
};
```

**Age, not staleness.** The abstraction exposes age and leaves judgement to
the caller. There is no `stale_after:` property and no `stale` status. Each
consumer decides how old is too old for its own purpose. A control loop, a
display and telemetry may reasonably choose different limits for the same
signal. The rules are:

- **Never read means no age.** A signal that has never been acquired
  successfully has `last == std::nullopt`. No value or age exists to misuse,
  so a never-read signal can no longer masquerade as a reading taken at boot.
  Code must test `last` before using `last->value` or `last->age`. (A
  convenience `io.age(id)` with the same meaning was designed but not
  built.)
- **Last attempt and last good are separate.** `status` reports the most
  recent attempt, while `last` keeps the last good reading. A failing sensor
  therefore shows `status == device_error` with `last` still holding the
  previous value and a growing age. Callers can tell "failing now" from
  "never worked".
  - `not_attempted` means no acquisition has been tried yet, for example
    before the signal's first sample period.
  - `absent` means the source is not present in this variant (check 9) or
    is currently unavailable.
- **Out-of-range readings are not good readings.** A converted value outside
  the declared `range:` sets `status = out_of_range` and does not replace
  `last`. The raw and volts views still show the offending acquisition for
  diagnosis.
- **Age is measured from acquisition, not from read.** The timestamp is the
  moment the provider captured the value, using the transaction's completion
  time or the provider's own sample timestamp. It is not when the signal
  layer copied it, and not when the application read it. For autonomous or
  offloaded providers, the provider supplies the capture time.
- **Recovery and reset.** Provider recovery does not clear `last`: the
  reading simply keeps ageing until a new success. Nothing persists across
  MCU reset, so every signal starts empty at boot.
- **Outputs.** `read()` of an output signal reports the last *committed*
  value, with its age measured from when the provider confirmed the write.
  A pending write is shown separately (`pending()`), and an output never
  written has `last == std::nullopt`.

**Untyped access** is for the console, telemetry, logging and SIL injection.
It uses a tagged union over the native kinds:

```cpp
using Value = std::variant<gpio::Level, bool, std::uint32_t, std::int32_t,
                           QuantityValue>;     // {float si}; the descriptor has the unit

// `index` is the signal's position in kSignals; find(path) looks it up.
io::Sample<Value> io.signals.read_any(std::size_t index);   // same status/last semantics
Status io.signals.write_any(std::size_t index, const Value& value);
// Rejects a kind mismatch (invalid_argument), an `in` signal
// (invalid_argument), and an inout signal not in `out` mode (wrong_mode).
```

The design also had an `EnumValue` alternative for the `enum` kind, and
`wrong_mode` for an inactive group member; neither is built.

`wrong_mode` and `inactive` are signal-layer statuses in `io::Status` and
`io::SampleStatus`. They are not added to the transport-level `hal::Status`.

`std::variant` is used deliberately here. It is allocation-free and
exception-free in this usage: access goes through `std::visit` or
`std::get_if`, never the throwing `std::get`. The alternatives are all
trivially copyable, so the variant never becomes valueless. The descriptor
records each signal's kind, so `read_any` produces the native alternative
and console or telemetry formatting follows from the variant.

- Units are a small zero-cost `Quantity<Dimension, Rep>` type with `float`
  as the representation for `quantity` signals. Unit mismatches are compile
  errors in application code, as they already are in the description. This is
  deliberately minimal (SI base dimensions, a few derived units, no runtime
  cost); it is not `mp-units`, though it could later be swapped for it.
- Integer kinds are never silently widened to float. Arithmetic on raw codes
  is the application's choice, and the `float` view is opt-in.

### Sampling

The signal layer, not each chip driver, owns *when* channels are sampled.

- As built, `io::Signals::tick(now)` runs on the runtime's 1 ms tick and
  acquires each signal whose `sample.period` is due: an MCU line by one
  register read, an expander pin from its provider's sample cache, an
  analog channel by `request()` and a later `result()`. A busy converter
  (or a bus leased by `io scan`) is retried on the next tick.
- The load is bounded by check 11, per bus. `io stats` reports each input's
  achieved rate against its declared rate, so a slow bridge shows up as a
  measured shortfall rather than silently stale data.
- Not built: a generated **sampling plan** grouped by serialization domain
  that orders requests to balance load, and autonomous providers (MCU ADC
  with DMA, SMC offload) that push samples into the signal's cache; see
  [sampling plan](#sampling-plan).

### Conversions and filters

- Conversions and filters are a library of C++ `constexpr`-configurable
  function objects. Their signatures (input unit, output unit, typed
  arguments) are declared in `lib/io/conversions.yaml`, and a host test checks
  each declaration against the C++ implementation.
- Each signal's pipeline is generated as one template instance,
  `io::convert::Run<Divider{...}, NtcBeta{...}>` (`lib/io/convert.hpp`),
  with the constexpr stage arguments as template arguments; the signal's
  descriptor points at it. Within a pipeline the stages are statically
  dispatched and inlinable, with no `switch` on a conversion enum.
- Not built yet: calibration overrides (per-unit gain and offset from OTP or
  a file), designed as a pipeline stage that reads a store and is declared
  in the description.

### Output safety is application policy

The signal layer does not apply "safe" values when a provider is lost, and
it has no `safe:` property (**decided**). Deciding what an output should do
when its device disappears, or at startup before the application is ready,
belongs to application state machines. They can observe the conditions they
need:

- `Sample::status` / `Status::unavailable` on reads and writes;
- the provider's health and generation, from `io::Runtime`'s
  `health(member)` and `generation(member)`.

Designed but not built: a link from each output's descriptor to its
provider's readiness, and readiness-change events posted to the scheduler;
see [node readiness](#node-readiness-states).

The device layer does one thing on its own: after a provider recovers, it
re-applies the **last commanded** state of its deferred pins and analog
outputs (see [GPIO](#gpio-two-line-classes)). That restores what the
application last asked for; it does not choose a value of its own. An output
never written since boot stays at the hardware reset state.

### Synthetic signals

Not built yet (design intent). Firmware-produced values (a synthetic store) are signals with
`from: synthetic`. Application code writes them through an
`io::SyntheticRef<T>`. Everything else treats them like hardware inputs:
telemetry, age reporting and alerts.

## Runtime: byte streams

Phase 6. UART, USB CDC and TCP all carry raw bytes, and before this phase
each had its own console transport with its own input buffering and output
framing (the specification has what was built: [byte streams](../spec/io.md#byte-streams)). A byte stream becomes one more IO interface: providers are
the UARTs, the USB device and TCP listeners; consumers are consoles, serial
device drivers and bridges, which never know which kind of port they have.

### `io::stream::Stream`

A copyable `{owner, index, ops}` handle, task context only. Providers buffer
in their interrupts or network callbacks; nothing here waits.

| Operation | Meaning |
| --- | --- |
| `peek() -> span<const uint8_t>` | The oldest unread bytes, contiguous (may be less than all that is buffered). |
| `consume(n)` | Releases `n` peeked bytes (and opens a TCP window). |
| `write(pieces) -> bool` | Copies every piece before returning, or none: a log line or reply is never split. False when it does not fit (counted as a dropped frame). |
| `writable() -> size_t` | Bytes that a write would accept now. |
| `connection() -> uint32` | 0 while nothing is connected; a new value on every connection, link reset or line reconfiguration. Buffers are flushed at a change, so a consumer that sees a new session starts afresh (a console resets its line editor). A UART is session 1 from init. |
| `configure(LineSettings)` | Baud, data bits, parity, stop bits; only where the provider declares `configurable`. Not built yet. |
| `counters()` | Bytes in and out, dropped input bytes, dropped output frames, line errors (framing, overrun, parity). |
| `echo() -> bool` | Whether the far end is a terminal that expects device echo (added while building). |

Input overflow drops bytes and counts them; it never blocks the sender.
There is no flow control at first; RTS/CTS and RS-485 direction control are
capabilities a later UART provider can add.

### Interface and providers

`stream` is **exclusive**: one consumer per port. Its capabilities are
`rx_buffer` and `tx_buffer` (information), `max_write` (largest atomic
write), `connections` (`fixed` for a UART, `transient` for USB and TCP),
`echo` (the far end is a terminal expecting device echo), and for UARTs
`baud`; a `configurable` capability would come with `configure()`.
Consumers require buffer sizes, a `max_write` and, for devices, a baud.

| Provider | Binding | Notes |
| --- | --- | --- |
| STM32 U(S)ART | `st/stm32-usart` gains a driver | RX interrupt per byte into a ring; TX DMA from the existing double buffer. USART3 through the board's hooks; other instances need board traits, as for I2C. |
| STM32 USB CDC | `st/stm32-usb` gains a driver | Wraps the existing CDC transport; a session starts when the host opens the port. |
| TCP listener | `tasuki/lwip-tcp`, one node per listening port, on the `ip` port of the lwIP node | Wraps `net::TcpServer` (one client; a second is reset). A session per connection. |
| Host | None: `host::StdioStream` (`platform/host/stdio_stream.hpp`); tests: `tests/io_streams/fake_stream.hpp` | The host console over stdin/stdout, and in-process test ports. Hand-composed, not described. |

### Hardware validation without wiring

The host is the far end: a board bridges a TCP listener to its USB CDC
port, and on the host `socat` (or the test itself) echoes the USB serial
device back. Bytes sent to the board over TCP come back over TCP only if
they crossed both stream providers and the bridge twice. The ST-LINK UART
stays the console, so the existing HIL harness keeps working.

### Consumers

- **Console** (`tasuki/console`): consumes any subset of stream ports
  (`port0` to `port3`, each optional). It is one command source and one log
  subscriber: every log line goes to every connected port, and each port has
  its own line editor and echo, so a command typed on the USB port and one
  typed over TCP are both accepted, and either session can come and go. It
  is today's `console::Module` behavior over any ports, so the three
  transport-specific consoles collapse into one.
- **Serial devices** (not built yet): drivers that consume a port and
  require a baud, for example a line-oriented device (NMEA GPS) or Modbus
  RTU.
- **Bridges**: `tasuki/stream-bridge` copies bytes both ways between two
  ports (a TCP listener to a UART is ser2net). Not built yet: the remote bus
  serving a stream port the same way it serves I2C (serial over the LAN).

### Composition and lifecycle

The console stays a hand-composed application module, constructed from
handles the generated aggregate provides, as the SSD1306 display module is
built from a generated device handle (decided with the user). The
description still has a `tasuki/console` node: it has no driver, so it gets
no member, but the checker sees it consume its ports (a stream port has one
consumer) and the graph shows it. For it, `io.hpp` adds a data member,
`std::array<io::stream::Stream, N> console_ports{usart3.stream(), tcp1000.stream()}`,
listing the present ports, and the composition builds `DescribedConsole<Event, Platform, gen::Io>
terminal{platform, io}`, which reads those ports and the node's `format`. Which ports a build has is decided in one place, the
description (`when:` on the `uart`, `usb` and `tcp` features); the meson
components shrink to that one console member.

Consoles carry the logs that report IO faults, which collided with the
runtime's original all-or-nothing initialization: a failing sensor bus must not take
the console down with it. The runtime uses **failure isolation**: a node
whose init fails is reported and left down, together with the nodes that
depend on it (transitively, from `kEdges`); every other node initializes,
and the runtime's own init succeeds. `io tree` shows the failed node and
the nodes left down because of it. The console's stream provider starts in
the runtime's stage 1, which runs before the other modules' stage 1, so it
is up before the first module logs anything that matters, and the logger
already buffers records from before that.

## Generated code

The generator (`tools/tasuki_io/gen_cpp.py`) reads the **checked IR** only, never the
YAML. It stays inside F5's boundary. It emits exactly what the existing
`examples/stm32_console/meson.build` composition already emits: includes,
member declarations with brace initializers (for example
`I2cBus i2c1{platform};` and `Display display{i2c1, I2cBus::device<1>(i2c1)};`)
and `constexpr` data; the application's feature table adds the one
module-list entry, `io.runtime`. It emits **no constructors, member
functions or other function bodies**. A brace initializer that passes
references and generated constants is selection and wiring, not behavior;
all logic stays in the hand-written driver and runtime types.

| Output | Contents |
| --- | --- |
| `io.hpp` | One header: consumer device indexes, the node table (`kNodes`, init order with lock IDs) and edges (`kEdges`), signal descriptors (`kSignals`) and typed `gen::signals` handles, and the aggregate `gen::Io`: one member per present node that has a driver, in provider-first order, each with a brace initializer, plus the signal state and the `io::Runtime` member. No constructor. The application holds it as one F5 member (`gen::Io io{platform};`). |
| `io.json` | The [elaborated model](#the-elaborated-model-and-tooling). |
| `io_report.txt` | Human-readable summary: init order, connections, pin and instance claims, signals, per-bus sampling budget, absent nodes and signals. |
| `io.dot`, `io.mmd` | The graph for Graphviz and Mermaid. |
| `io.d` | Depfile for Meson: every input, every scanned header and the checker's own source. |

**Provenance header.** Every generated output records the inputs it was
generated from:
- C++ headers and text reports start with a comment block naming the
  generator and listing the repository-relative path of every input. That
  covers each description, include, component and binding, plus
  `lib/io/units.yaml`, `interfaces.yaml`, `conversions.yaml` (when there
  are signals) and `io.lock`. The depfile lists a superset.
- `io.json` cannot hold comments, so it carries the same list in
  `_meta.inputs`.
- Paths are sorted, and the header has no timestamps or absolute paths, so
  identical inputs produce byte-identical outputs.

### Composition sketch

```cpp
// GENERATED from app.io.yaml. Do not edit.
// An aggregate: no constructor, no member functions. Order is provider-first,
// so each default member initializer only names earlier members. Constructors
// are passive; handle creation (`bind`, `device<>`) takes addresses only.
namespace gen {
  struct Io {
    Platform& platform;                              // supplied by aggregate init
    board::I2c1 i2c1{platform};                      // hand-written board wrapper
    board::Spi1 spi1{platform};
    drivers::Mcp3425 adc0{board::I2c1::device<0>(i2c1), kAdc0};
    drivers::Sc18is604 bridge0{board::Spi1::device<0>(spi1), kBridge0};
    drivers::Nca9555 sam_exp{drivers::Sc18is604::i2c<0>(bridge0), kSamExp};
    drivers::Ads7138 sam_adc_a{drivers::Sc18is604::i2c<1>(bridge0), kSamAdcA};
    io::Runtime<Topology, board::I2c1, board::Spi1, drivers::Mcp3425,
                drivers::Sc18is604, drivers::Nca9555, drivers::Ads7138>
        runtime{"io", i2c1, spi1, adc0, bridge0, sam_exp, sam_adc_a};
  };
}  // namespace gen
```

The generated header as built is shown in the
[specification](../spec/io.md#generated-code-and-runtime): the runtime takes
the node table and edges as arguments, and MCU controllers are generic
templates over board traits.

The application's F5 feature table gets one `io` entry with member
`gen::Io io{platform};` and module `io.runtime`. `gen::Io` is generated at
*build* time by a `custom_target`, so a change to a description rebuilds it
without reconfiguring. That is also why it is one aggregate the existing
`Components` struct holds as a single member, rather than text spliced into
`composition.hpp.in`, which is produced at configure time.

IRQ routing for MCU providers stays in per-feature C++ sources selected by
Meson, as F5 requires. Board traits (`board::io::I2C1Traits` in
`platform/stm32/boards/i2c1.hpp`) stay hand-written, because they carry
board-validated timing values (TIMINGR) that the description only
references; the board description lists their header under `headers:`. The
topology tables `io::Runtime` uses (init order, edges, recovery policies) are
`constexpr` data in `io.hpp`; the traversal logic lives in hand-written
`lib/io` code.

### Meson integration

As built, the STM32 console (`examples/stm32_console/meson.build`) runs the
checker and generator as one `custom_target` with a depfile:

```meson
io_outputs = custom_target('io-check',
  input: [io_description, 'io.lock'],
  output: ['io_report.txt', 'io.dot', 'io.mmd', 'io.hpp', 'io.json'],
  depfile: 'io.d',
  command: [python, files('../../tools/io_check.py'), 'check', '@INPUT0@',
    '--bindings', io_binding_dirs,
    '--set', 'board=' + board, '--set', 'features=' + ','.join(features),
    '--lock', '@INPUT1@', ..., '--cpp', '@OUTPUT3@', '--namespace', 'app',
    '--depfile', '@DEPFILE@'])
firmware = executable('stm32-console', ['appmain.cpp', io_outputs[3]] + ..., ...)
```

- The binding directories come from `lib/io/bindings.txt` plus the MCU's
  own `platform/` directory.
- Not built yet: a reusable Meson helper for other applications, and
  recording the IO model's hash in the resolved feature list written beside
  the firmware (F5), so that a HIL result records which topology was built.
- Bindings name their Meson dependencies, so the generator could report
  "node `bridge0` requires dependency `tasuki-drivers`" (not built). It does
  not add dependencies itself, because selection stays in Meson.

## The elaborated model and tooling

`io.json` is the contract for every tool. It has its own JSON Schema
(`lib/io/schema/model.schema.json`) and a format tag (`_meta.format:
tasuki-io-model/1`). The target contents are:

- nodes: path, compatible, resolved properties with units, consumed and
  provided port edges, effective presence predicate, init index,
  serialization domain;
- signals: ID, path, unit, value kind, source or destination channel, the
  full conversion pipeline with constants, sample period, and
  presence;
- source locations for **every** value, with the list of overlays that
  touched it;
- the resource map (pins, addresses, chip selects, DMA, IRQs) and the budget
  report;
- metadata: git hash, board, features, `io.lock` hash.

As built, it holds the inputs (`_meta.inputs`), the build (board and
features), nodes (path, ID, compatible, init index, presence, properties,
connections), signals (including pipeline, filter, range and views) and the
per-bus sampling budget. Per-value source locations, the resource map and
the git and lock hashes are not in it yet.

`tools/tasuki_io/elaborated.py` loads it into typed dataclasses.
Downstream generators (protobuf, telemetry, alerts, schematic comparison,
signal graph) consume that module and nothing else. Because each binding
states which property is the "device" and which is the "channel", schematic
location keys can be derived generically.

## Host, fake and SIL builds

- **Same description, different providers.** A host build applies a platform
  overlay (`platform/host/io.yaml`) that maps each MCU-root compatible to a
  fake provider: `st/stm32-i2c` to `fake/i2c-script`, MCU GPIO to
  `fake/gpio`. Chip drivers and bridges above them are the *real* drivers.
  This means bridge state machines are tested on the host against scripted
  upstream behavior, including injected NACK, timeout, and node-lost-config
  cases. Not built: host tests use their own descriptions
  (`tests/io/app.io.yaml`, `tests/io_remote/*.io.yaml`) with `test/...`
  bindings for fake providers; see
  [host builds](#host-platform-overlay-and-sil-injection).
- **Signal injection for SIL** (not built yet) would work at the signal
  layer by ID: inject raw, volts or converted values, with explicit source
  precedence. One documented rule would replace two competing SIL
  semantics. See [host builds](#host-platform-overlay-and-sil-injection).
- **Remote-bus loopback**: the host tests run `io::RemoteBusServer` against a
  simulated I2C bus and an `io::RemoteBus` client over an in-process UDP
  loopback (`tests/io_remote/`). This gives end-to-end tests of the remote
  protocol without hardware.

## Worked example

This sketch extends the NUCLEO-H563 console's MCP3425 and SSD1306 on I2C1
with a sensor board behind an SC18IS604 on SPI1 (a design
validation case; no SC18IS604 binding exists). The real description is
`examples/stm32_console/app.io.yaml`.

```yaml
# app.io.yaml (sketch)
schema: tasuki-io/1
include: [../../platform/stm32/boards/nucleo-h563zi/board.io.yaml]   # defines i2c1, spi1, mcu

devices:
  adc0: {compatible: microchip/mcp3425, bus: i2c1 @ 0x68}
  oled: {compatible: solomon/ssd1306,   bus: i2c1 @ 0x3c, when: features has ssd1306}

  bridge0:
    compatible: nxp/sc18is604
    bus: {from: spi1, cs: mcu.PD14, mode: 3, rate: 1 MHz}
    reset: mcu.PF3
    irq: mcu.PF4
    i2c_rate: 100 kHz

instances:
  sensors:
    component: components/sensor_board.io.yaml
    bus: bridge0.i2c
    irq: bridge0.gpio.0

signals:
  probe_V:
    from: adc0.ch.0
    unit: V
    sample: {period: 100 ms}
```

What the checker would report (`io_report.txt`, abbreviated and
illustrative; the real report's layout is in the
[specification](../spec/io.md#checker-and-outputs)). The init order is
provider-first: `adc0` and `oled` depend only on `i2c1`, so they keep their
declaration position ahead of `bridge0`. Every `sensors.*` node follows
`bridge0`, which it consumes.

```
init order: mcu, i2c1, spi1, adc0, oled, bridge0, sensors.exp, sensors.adc_a, sensors.rh, sensors.baro
sampling budget (per bus):
  i2c1           2 devices   load 1.2%   (probe_V 10 Hz)
  bridge0.i2c    4 devices   load 31.0%  (sensors.* 52 transactions/s @ ~6 ms)   ok (<50%)
resources: PB8 PB9 -> i2c1; PA5 PB5 PG9 -> spi1; PD14 -> bridge0.cs; PF3 PF4 -> bridge0
presence: oled when features has ssd1306
```

Moving the sensor board to MCU I2C2 is a one-line change, `bus: i2c2`. Moving it
behind a second Tasuki board is `bus: remote0.i2c` plus a `remote0` node. The
component file, the drivers and the signal names stay the same, and the
checker recomputes the budget for the new bus.

## Alternatives considered

**Zephyr devicetree (DTS + YAML bindings, `python-devicetree`/edtlib).**
- For: mature, well known, has bindings, labels, overlays and
  `/delete-node/`. Its consumer/provider pattern (controller nodes, phandles,
  specifier cells) is close to what we need.
- Against:
  - It has no first-class signal layer. Signals would have to be
    `zephyr,user` properties or a separate format, which recreates the device
    and signal blur.
  - Phandle-plus-cells encoding is awkward for typed attachments and has no
    units.
  - Its tree shape (child-of-bus) does not express a bridge that consumes
    several upstream ports.
  - Capability matching and budget checks would still be custom work.
- Decision: **borrow its concepts and vocabulary** (`compatible`, bindings,
  labels, overlays, `status`/presence), not its syntax.

**CUE.**
- For: excellent at exactly the schema, constraint and unification checks
  described here, with strong errors.
- Against: a Go toolchain dependency, a learning curve, and graph-level checks
  (acyclicity, budgets, line timing classes) would still be Python.
- Decision: kept as a possible *front end* later. The IR boundary makes that
  cheap.

**Python DSL (descriptions as Python code).**
- For: maximum expressiveness, no parser.
- Against: descriptions become programs. They are harder to check
  exhaustively, harder for non-programmers to review, and harder to keep
  source locations meaningful.
- Decision: rejected for descriptions. Python remains the checker's
  implementation language.

**KDL / TOML / a custom grammar.**
- KDL fits node graphs nicely but is unfamiliar. TOML is poor for nested
  graphs. A custom grammar would mean maintaining a parser and editor support.
- Decision: strict YAML wins on familiarity and tooling (editor schema support
  through the JSON Schema). Its usual footguns are removed by the strict
  loader.

**Template-only C++ composition, with no external language.**
- For: the compiler would do all the checking.
- Against: resource conflicts, presence enumeration, budgets and tool export
  are painful or impossible in `constexpr`, and error messages would be
  template backtraces.
- Decision: the generated C++ keeps `static_assert` backstops (unique
  addresses, interface kinds), but the primary checker is external.

## Phasing

Each phase is independently useful and shippable, with host tests first and
hardware validation stated explicitly per [AGENTS.md](../../AGENTS.md).

1. **Language and checker, no codegen.**
   - Strict loader, binding schema, IR, checks 1 to 7 and 12.
   - Bindings for `st/stm32-i2c`, `st/stm32-spi`, `microchip/mcp3425` and
     `solomon/ssd1306`.
   - A description of the current H563/H755 console that reproduces today's
     hard-coded `I2cBus` address table (`{0x68, 0x3c}`).
   - Golden-error tests.
2. **Composition codegen for existing drivers.**
   - Generate `gen::Io` for the existing I2C wiring.
   - Replace the hand-written device tables in `examples/stm32_console`.
   - `io::Runtime` with readiness, `io tree` and `io scan`, absorbing
     `hal::I2cModule`.
   - Validation: host tests, both ARM builds, and the existing I2C HIL cases
     unchanged.
3. **GPIO interfaces and the first bridge.**
   - `gpio::Line`/`gpio::Pin`, check 8, `drivers::Nca9555`, and
     bit-banged I2C (`BitBangI2c`; needs no new hardware: two Nucleo pins plus
     the MCP3425).
   - Readiness generations and recovery.
   - HIL: the same MCP3425 HIL suite over the bit-banged bus.
4. **Signal layer.**
   - Units, conversions, pipelines, `Sample<T>`, the sampling plan and check
     11, `io.lock`, and `io.json` with the Python model package.
5. **Remote bus.**
   - The Tasuki remote-bus protocol, server and the `io::RemoteBus` client
     (I2C and MCU lines), with the security placeholders only.
   - Host loopback tests, then HIL on the local H563 + H755 Ethernet fixture,
     which needs a two-board configuration in the HIL harness.
   - Then a served SPI bus, if a SPI device is available on the serving board
     (not built).
6. **Byte streams.**
   - The `stream` interface and `io::stream::Stream`; UART, USB CDC and TCP
     providers; one console over any ports; `tasuki/stream-bridge`. See
     [byte streams](#runtime-byte-streams).

**Not scheduled:** SC18IS604, AD330x E2B and SMC offload. They stay in this
document only as design-validation cases for the bridge abstractions.

All six phases are built. Items they named that were built differently or
left out (the readiness states, failure-counting recovery, the sampling
plan, and phase 5's served SPI bus) are listed in the next section.

## Original design intent not yet built

These parts of the design were not built, or were built in a simpler form.
They remain reasonable future directions. Each entry says what was planned,
what exists instead, and what building it would take. The specification's
[not yet implemented](../spec/io.md#not-yet-implemented) list names the
same items.

### Node readiness states

- **Planned.** Every node exposes `io::Readiness {health, generation}` with
  `Health {absent, down, initializing, ready, degraded, faulted}`. A consumer
  records its providers' generations at init, drops to `down` when a
  provider leaves `ready` or changes generation, and re-initializes when it
  is back. Output descriptors link to their provider's readiness, and the
  runtime posts readiness-change events to the scheduler.
- **Built instead.** `Health {absent, down, ready, faulted}`, derived by
  `io::Runtime` from init results and each member's `faulted()`. The runtime
  keeps the generations and calls `invalidate()` on direct consumers when a
  provider recovers. `absent` is never produced. Applications can query
  `health(member)` and `generation(member)`.
- **Needed.** A use for `initializing` and `degraded` (for example a remote
  link up but with a mismatched `describe`), transitive invalidation down a
  bridge chain, a member-to-signal link in `kSignals`, and an event type the
  runtime posts on health changes.

### Failure-counting recovery policy

- **Planned.** `recovery: {after_failures: 3, backoff: 100 ms..5 s}` per
  node. Failures are attributed by layer (`nack`, `response_mismatch` to the
  consumer; `timeout`, `hardware_error`, `unavailable`, `uncertain` to the
  top provider), counted consecutively, and reset by any success. Recovering
  a node first drives its consumers to `down`; if a node and an upstream
  provider both qualify, the upstream one wins. A bridge's `reset()` pulses
  its reset line and reconfigures the chip.
- **Built instead.** Recovery is triggered by a provider's own `faulted()`
  state, not by counting completions. Faulted I2C providers are reset
  through the leased `io reset` path with a doubling backoff, set per node
  by `auto_reset: {backoff, max}` or disabled with `auto_reset: off`.
  Drivers such as the NCA9555 retry on their own.
- **Needed.** Per-node failure counters fed from completion statuses, the
  attribution rule in the providers, a consumer drain before `reset()`, and
  an ordering rule across a chain. It matters once there is a bridge whose
  failures can be either upstream or downstream.

### Runtime tick rate

- **Planned.** The runtime's tick period is generated from the fastest
  requirement in the description.
- **Built instead.** A fixed 1 ms task; nodes that need faster response use
  their own timers (bit-banged I2C steps on Tasuki timers).
- **Needed.** A per-binding tick requirement and a generated period, if a
  build ever needs a slower tick to save power or a faster one for a
  driver.

### Completion relay interrupt

- **Planned.** One otherwise-unused NVIC vector, at the priority of TIM2 and
  the bus IRQs, pended with `NVIC_SetPendingIRQ`, with one result slot per
  task-context bridge.
- **Built instead.** `io::RemoteBus`, the only task-context bridge, arms a
  1 µs scheduler timer whose callback runs in the HAL interrupt domain.
- **Needed.** Nothing unless the timer's latency or its use of a timer slot
  becomes a problem; a dedicated vector would then need a per-board choice
  of a free IRQ.

### Transport capability query and transfer splitting

- **Planned.** `Device::capabilities()` returns a `constexpr` struct (max
  write and read, repeated-start class, latency estimate) for generic tools
  and for drivers that split transfers. A binding's `chunk: {write: {min:
  N}}` lets a driver adapt to a provider's limit, so the checker accepts it
  on any provider with `max_write >= N`.
- **Built instead.** Capabilities live only in bindings and the checker.
  Drivers state fixed `max_write`/`max_read` requirements.
- **Needed.** A capabilities entry in `hal::Device`'s operations table,
  filled by each provider, and the `chunk` field in the binding schema and
  check 6.

### Deadline allowance from declared latency

- **Planned.** The top provider adds a static `overhead(actions)`, computed
  from the action list and the `latency_per_transaction` and
  `latency_per_byte` capabilities summed down the bridge chain.
- **Built instead.** A fixed allowance per provider: none for MCU and
  bit-banged I2C, 50 ms for the remote bus. On the H755 the bit-banged bus
  is slow enough that the SSD1306's fixed page deadline fails.
- **Needed.** Latency figures for the built providers, and a generated or
  runtime per-provider overhead function used at `start()`.

### Serialization domains and leases

- **Planned.** Every provider belongs to a serialization domain computed by
  the checker. A driver calls `device.lease()` to hold its domain across a
  sequence of transactions without knowing whether it is bridged, and the
  sampling budget (check 11) is computed per domain.
- **Built instead.** Each I2C provider has a task-time `acquire`/`release`
  lease, used by `io scan`, `io reset` and the remote-bus server. Drivers
  whose operations are single transactions take no lease. Check 11 sums
  load per bus.
- **Needed.** A bridge that multiplexes several downstream transactions over
  one upstream attachment (an SC18IS604, say), a `lease()` on the device
  handle that resolves to the right domain, and domain records in the model.

### Sampling plan

- **Planned.** A generated sampling plan, grouped by serialization domain,
  that spreads requests to balance load. Autonomous providers (an MCU ADC
  with DMA, SMC offload) push samples into the signal cache instead, and
  `io stats` reports achieved against declared rate per domain.
- **Built instead.** Each signal is polled when its period is due, on the
  runtime's 1 ms tick; `io stats` reports achieved rate per signal.
- **Needed.** Domains (above), a plan table in `io.hpp`, and a push path
  from providers into `SignalState`.

### Signal layer additions

- **Planned and not built:** the `enum` kind (and an `EnumValue`
  alternative in `io::Value`); exclusive groups with `io.select(group,
  member)` and `configurable` channels (`function:`); `quantity::In` for
  sensors that report engineering units, and further channel kinds
  (`counter`, `frequency`, `pwm`); synthetic signals (`from: synthetic`,
  `io::SyntheticRef<T>`); the `scale:` float view of raw codes;
  calibration stages; `io.age(id)`; `read_back_raw()` for outputs whose
  pipeline has no inverse; `inout` signals starting in `out` mode; and a
  `glitch_free: false` provider capability.
- **Built instead.** The kinds `level`, `bool`, `uint`, `int` and
  `quantity`; fixed-direction and `inout` signals starting `in`; views
  `raw`, `volts`, `floating`, `level` and `readback`; readback requires
  inverses. Callers read `Sample::last->age` directly.
- **Needed.** Each item is a checker rule, a descriptor field and a
  `Signals` method; groups and configurable channels also need a driver for
  a chip that has them.

### Runtime variants at init

- **Planned.** `io::Runtime` reads each runtime variable once, during
  `init()` and before any node initializes, and the value holds until
  reset. Nodes whose predicate is false become `absent`, their handles
  return `unavailable`, and dependants are `absent` too. A failed read or an
  undeclared value fails `init()` with a named error; there is no default.
- **Built instead.** Runtime variables are declared and check 9 enumerates
  every combination, but residual predicates are not evaluated on the
  target.
- **Needed.** A source binding for each variable (a strap read), generated
  residual predicates per node, and the runtime's `absent` handling.

### DMA and IRQ resource claims

- **Planned.** Check 7 also claims DMA streams and channels and IRQ
  vectors, so two nodes cannot use the same one.
- **Built instead.** Only MCU pins, peripheral instances, attachment keys
  and lines are claimed; DMA and IRQ assignment stays in board code.
- **Needed.** DMA and IRQ entries in the MCU resource tables and in the
  bindings of nodes that use them.

### Description language extensions

- **Planned.** Signals inside components, prefixed by the instance name
  unless the component declares `export_signals: bare`, and signal
  overlays (`set: {signal: ..., filter: ...}`).
- **Built instead.** Components hold devices and instances only; overlays
  act on nodes.
- **Needed.** Signal scoping in the resolver and an overlay target for
  signals.

### Host platform overlay and SIL injection

- **Planned.** A host build applies `platform/host/io.yaml` to an
  application's own description, mapping MCU-root compatibles to fake
  providers, so the real drivers and bridges run against scripted buses.
  SIL tests inject raw, volts or converted values by signal ID, with an
  explicit source precedence.
- **Built instead.** Host tests use their own descriptions with `test/...`
  bindings (`tests/io/app.io.yaml`, `tests/io_remote/*.io.yaml`). There is
  no injection API.
- **Needed.** Fake-provider bindings that match the MCU providers' ports,
  the overlay file, and an injection entry point in `io::Signals`.

### Other items

- **GPIO:** a generic `gpio::Group` write that coalesces several pins.
- **Remote bus:** a served SPI bus (`RemoteSpi`), authenticated frames in
  the reserved trailer, serving expander pins, and more than one bus per
  server.
- **Streams:** `configure(LineSettings)`, flow control, RS-485 direction,
  UART instances other than USART3, serial-device drivers, and serving a
  stream over the remote bus.
- **Tooling:** per-value source locations, the resource map and git and
  lock hashes in `io.json`; a reusable Meson helper; and the IO model hash
  in the firmware's resolved feature list.

## Decisions

Recorded from review on 2026-11-26.

| # | Question | Decision |
| --- | --- | --- |
| D1 | MCU resource modelling | **Pins and peripheral instances are claimed only, for conflict checking.** No pin-mux, AF or clock generation; that stays in board code. |
| D2 | Signal representation | **Each signal has an exact native kind** (`level`, `bool`, `uint`, `int`, `enum`, `quantity`). Float is a *view*, present only for `quantity` signals and for integer signals with an explicit `scale:`. Untyped access uses a `std::variant` tagged union. |
| D3 | Remote protocol security | **Out of scope.** Only placeholders: reserved frame flag and trailer, and a `net::Datagram` consumed port that a future secure transport node could provide. |
| D4 | Compatibility with earlier configuration | **None.** No converter from other description formats. Bridging is validated on the local H563 + H755 Ethernet fixture. |
| D5 | Output safety | **Application state machines.** The signal layer has no `safe:` values. The device layer only re-applies the last commanded state after recovery. Amended: an output may declare a start level (`initial:`), applied at startup with on-chip pins before any device, for board and fixture wiring such as a device's power switch (docs/spec/io.md, "Start levels and on-chip pins first"). |
| D6 | Binding location | **Next to each driver.** Each binding is a YAML block comment inside the header it describes (`lib/drivers/mcp3425.h` embeds `microchip/mcp3425`); MCU pin tables sit in each chip's `platform.h`. Only cross-cutting definitions (interface kinds, units, conversion signatures, schemas) live in `lib/io/`. The checker finds bindings only in the directories the build passes with `--bindings` (those listed in `lib/io/bindings.txt` plus the MCU's own), not a global search path; duplicate compatibles are an error. `tools/io_check.py list-bindings` prints the full set. |
| D7 | Freshness | **Expose age, not staleness.** No `stale_after:` or `stale` status. `Sample` carries the last attempt's status and an `std::optional` last good reading with its age. A never-read signal has no reading and no age. See [C++ API](#c-api). |
| D8 | Signal direction | **One namespace, fixed direction.** Inputs and outputs share one declaration map, ID space and descriptor table. Direction (`in`, `out`, `inout`) is fixed and encoded in the handle type, so writing an input is a compile error. Only `inout` signals have a mutable mode, as a deferred, task-context request that cannot change the native kind. Configurable channels use exclusive groups of fixed-direction signals. Outputs may expose a `readback` view. See [Direction and mode](#direction-and-mode). |

## Open questions

None remaining. The fixture details from the former open question are now
recorded below.

## Two-board fixture

Recorded on 2026-11-26 from the running boards, using read-only console
commands (`net status`, `help`) over each ST-LINK UART at 1 Mbaud, 8N1.

| Board | ST-LINK serial | USB CDC console (serial) | IP (DHCP) | MAC | I2C device | Identified by |
| --- | --- | --- | --- | --- | --- | --- |
| NUCLEO-H563ZI | `0043001A3433510E37363934` | `Tasuki H563 console` (`0064004D3332511138363236`) | 192.168.1.207 | 02:00:3d:14:5b:ab | MCP3425 @ 0x68, I2C1 | `adc` command module present |
| NUCLEO-H755ZI-Q | `002E002D3234510233353533` | `Tasuki H755 console` (`001C00373233510C33373736`) | 192.168.1.147 | 02:00:44:06:41:41 | SSD1306 @ 0x3c, I2C1; NCA9555 @ 0x20, I2C4 | `display` command module present; user confirmed H755 |

- **Since recording.** The H563's `adc` command module was later replaced
  by the `io` runtime and the `probe_V` signal (`io read probe_V`), and
  `i2c scan` by `io scan i2c1`. The table above is kept as recorded.
- **Network.** Both boards and the host (`enp1s0`, 192.168.1.16) are on one
  switched /24 LAN with gateway 192.168.1.1, at 100M full duplex. There is no
  point-to-point cable. Addresses are DHCP-assigned and may change; the
  stable identities are the ST-LINK serials and the MACs.
- **Firmware at recording.** Both boards ran `cca30ac` (dirty), with about
  33 days of uptime.
- **NCA9555 expander (H755, added 2026-11-26).**
  - Connected to I2C4 on PF14 (SCL) / PF15 (SDA), AF4.
  - A2..A0 are strapped low, so the address is 0x20, confirmed by `io scan
    i2c4`.
  - P1.0 and P1.3 are joined through 500 ohm, for loopback tests. This was
    measured on the board: driving P1.0 low pulls P1.3 low and nothing else,
    though P1.2 was first reported. `exp loopback 8 11` passes. INT is not
    wired.
  - PF14/PF15 are on CN10 at D4/D2 (confirmed by the user).
  - Build feature: `nca9555`.
- **MCU line pair (H755, added 2026-11-26).**
  - PA8 and PE11 are joined through a resistor.
  - Verified before use with OpenOCD register pokes on the halted M7: each
    pin, driven low, high and low, was read back on the other.
  - Build feature: `gpio-loopback` (since replaced by the `bench-h755` test
    fixture's `line-loopback` fact, docs/design/targets.md); command:
    `wire loopback`.
  - The header positions were in doubt: D6 is PA8, per the user.
- **Host access.** The ST-LINK UARTs
  (`/dev/serial/by-id/usb-STMicroelectronics_STLINK-V3_<serial>-if02`, 1 Mbaud)
  are world-accessible. The Tasuki USB CDC consoles
  (`/dev/serial/by-id/usb-Tasuki_Tasuki_<board>_console_<serial>-if00`) are
  `root:dialout 0660`, so they need `dialout` membership in the current login
  session. Both console paths were checked against `net status` and agree
  on the board-to-address mapping.
