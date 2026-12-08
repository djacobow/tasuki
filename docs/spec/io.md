# IO descriptions

Part of the [specifications](README.md), which lists them all and how they
relate to the design documents.

## Contents

- [IO-001 Scope](#io-001)
- [IO-002 Files](#io-002)
- [IO-003 YAML subset](#io-003)
- [IO-004 Values, units and expressions](#io-004)
- [IO-005 Interfaces](#io-005)
- [IO-006 Bindings](#io-006)
- [IO-007 Descriptions](#io-007)
- [IO-008 References](#io-008)
- [IO-009 Checks](#io-009)
- [IO-010 Stable identities](#io-010)
- [IO-011 Checker and outputs](#io-011)
- [IO-012 Generated code and runtime](#io-012)
- [IO-013 GPIO pins and the NCA9555](#io-013)
- [IO-014 Bit-banged I2C](#io-014)
- [IO-015 Byte streams](#io-015)
- [IO-016 Signals](#io-016)
  - [IO-017 Analog outputs](#io-017)
- [IO-018 Remote bus](#io-018)
- [IO-019 IO implementation limits](#io-019)

<a name="scope"></a>
<a name="io-001"></a>

## IO-001 Scope

<a name="io-001-01" href="#io-001-01">IO-001-01</a> This specification states what is implemented. The rationale and the full
target design are in [the IO design](../design/io.md), and the remaining work
is in [the implementation plan](../design/io-plan.md). Phases 1 to 6 are
implemented. Descriptions are checked on every build. The STM32 console example's
providers (I2C controllers, the MCU's lines, the MCP3425 and NCA9555), their
device tables and indexes, and its [signals](#io-016) are generated from the
description.

<a name="files"></a>
<a name="io-002"></a>

## IO-002 Files

| ID | File | Role |
| --- | --- | --- |
| <a name="io-002-01" href="#io-002-01">IO-002-01</a> | `lib/io/units.yaml` | Dimensions, quantity type names and every accepted unit |
| <a name="io-002-02" href="#io-002-02">IO-002-02</a> | `lib/io/interfaces.yaml` | Interface kinds: multiplicity, attachment fields, capabilities, requirements |
| <a name="io-002-03" href="#io-002-03">IO-002-03</a> | C++ headers beside each driver or platform backend | Bindings, embedded as YAML block comments, in the directories `lib/io/bindings.txt` lists |
| <a name="io-002-04" href="#io-002-04">IO-002-04</a> | `targets/chips/*.yaml` | Chip descriptions ([targets](targets.md)); their `io`, `pins` and `peripherals` form each MCU binding |
| <a name="io-002-05" href="#io-002-05">IO-002-05</a> | `*.io.yaml` | Descriptions and components |
| <a name="io-002-06" href="#io-002-06">IO-002-06</a> | `lib/io/conversions.yaml` | Signal conversion and filter signatures (check 10) |
| <a name="io-002-07" href="#io-002-07">IO-002-07</a> | `lib/io/schema/model.schema.json` | JSON Schema of `io.json` |
| <a name="io-002-08" href="#io-002-08">IO-002-08</a> | `io.lock` | Stable node and signal IDs, committed beside the top-level description |
| <a name="io-002-09" href="#io-002-09">IO-002-09</a> | `tools/io_check.py`, `tools/tasuki_io/` | The checker (Python standard library only) |
| <a name="io-002-10" href="#io-002-10">IO-002-10</a> | `lib/io/units.hpp`, `convert.hpp`, `analog.hpp`, `signal.hpp` | C++ units, conversions, the analog channel handle and the signal store |
| <a name="io-002-11" href="#io-002-11">IO-002-11</a> | `lib/io/stream.hpp`, `stream_bridge.hpp`, `lib/console/console.hpp` | Byte-stream ports, the bridge, and the console over them |
| <a name="io-002-12" href="#io-002-12">IO-002-12</a> | `lib/net/datagram.h`, `lib/net/udp.h` | The datagram socket handle and its lwIP UDP provider |
| <a name="io-002-13" href="#io-002-13">IO-002-13</a> | `lib/io/remote/` | Remote-bus wire format, server and client providers |
| <a name="io-002-14" href="#io-002-14">IO-002-14</a> | `tools/tasuki_io/remote.py` | Python reference codec and host client for the remote bus |

<a name="io-002-15" href="#io-002-15">IO-002-15</a> Current bindings:
- <a name="io-002-16" href="#io-002-16">IO-002-16</a> `st/stm32-i2c` and `st/stm32-spi` in `platform/stm32/bus/driver.h`;
- <a name="io-002-17" href="#io-002-17">IO-002-17</a> the MCU binding named by `io.compatible` in each [chip description](../../targets/chips/);
- <a name="io-002-18" href="#io-002-18">IO-002-18</a> `microchip/mcp3425` in `lib/drivers/mcp3425.h` (a generated member whose
  channel is an `io::analog::In`);
- <a name="io-002-19" href="#io-002-19">IO-002-19</a> `microchip/mcp4728` in `lib/drivers/mcp4728.h` (four `io::analog::Out`
  channels; see [analog outputs](#io-017));
- <a name="io-002-20" href="#io-002-20">IO-002-20</a> `solomon/ssd1306` in `lib/drivers/ssd1306.h`;
- <a name="io-002-21" href="#io-002-21">IO-002-21</a> `nxp/nca9555`, `tasuki/line-loopback`, `tasuki/i2c-bitbang`, and the
  byte-stream, console, network and remote-bus bindings, in the sections
  below.

<a name="io-002-22" href="#io-002-22">IO-002-22</a> The MCU pin lists are marked unverified in their headers until they are
checked against the datasheets.

<a name="yaml-subset"></a>
<a name="io-003"></a>

## IO-003 YAML subset

<a name="io-003-01" href="#io-003-01">IO-003-01</a> Every IO file uses a strict YAML subset. Any document it accepts means the
same thing to an ordinary YAML 1.1 or 1.2 parser; a differential test checks
this against PyYAML when it is installed.

- <a name="io-003-02" href="#io-003-02">IO-003-02</a> **Accepted:**
  - <a name="io-003-03" href="#io-003-03">IO-003-03</a> one document;
  - <a name="io-003-04" href="#io-003-04">IO-003-04</a> block mappings and sequences, including a sequence at its parent key's
    indentation and compact mappings in sequence items;
  - <a name="io-003-05" href="#io-003-05">IO-003-05</a> flow mappings and sequences, which may span lines between tokens;
  - <a name="io-003-06" href="#io-003-06">IO-003-06</a> plain, single-quoted and double-quoted scalars (quoted scalars on one
    line);
  - <a name="io-003-07" href="#io-003-07">IO-003-07</a> comments.
- <a name="io-003-08" href="#io-003-08">IO-003-08</a> **All scalars are strings.** Types come from bindings, never from YAML's
  implicit typing: `yes` is not a boolean and `0x68` is not an integer until
  a property type says so.
- <a name="io-003-09" href="#io-003-09">IO-003-09</a> **Rejected, with a located error:**
  - <a name="io-003-10" href="#io-003-10">IO-003-10</a> anchors, aliases, tags and merge keys;
  - <a name="io-003-11" href="#io-003-11">IO-003-11</a> block scalars and complex keys;
  - <a name="io-003-12" href="#io-003-12">IO-003-12</a> document markers and directives;
  - <a name="io-003-13" href="#io-003-13">IO-003-13</a> tabs outside quotes;
  - <a name="io-003-14" href="#io-003-14">IO-003-14</a> duplicate keys (with a note at the first definition) and empty values.
- <a name="io-003-15" href="#io-003-15">IO-003-15</a> **Also rejected:** plain scalars that YAML would read differently. That
  covers a `: ` inside a value; a value starting with an indicator character
  (`, [ ] { } # : & * ! | > ? % @ backtick`); and, inside flow collections,
  values containing brackets, `?` or a parenthesised comma (quote these). An
  implicit flow key's `:` must be on the key's line.

<a name="values-units-and-expressions"></a>
<a name="io-004"></a>

## IO-004 Values, units and expressions

<a name="io-004-01" href="#io-004-01">IO-004-01</a> A **quantity** is an exact rational value in SI units with a dimension.
Literals are a number followed by an optional unit: `100 kHz`, `0x68`,
`0b1010`, `64_000_000`, `1e3`, `.5`, `3.3 V`. Units are exactly those listed
in `lib/io/units.yaml`; there is no automatic prefix machinery. Baud
(`Bd`, `kBd`, `MBd`) is a symbol rate, so it has the frequency dimension;
outputs show such values in the unit defined first for that scale (`1 MBd`
prints as `1 MHz`).

<a name="io-004-02" href="#io-004-02">IO-004-02</a> Expressions use `+ - * / ^`, parentheses, `min`, `max`, `clamp`, `abs`, and
`$name` references where the context allows them. Rules:
- <a name="io-004-03" href="#io-004-03">IO-004-03</a> Exponents are dimensionless integers within ±64.
- <a name="io-004-04" href="#io-004-04">IO-004-04</a> Every intermediate value is bounded by 2^96.
- <a name="io-004-05" href="#io-004-05">IO-004-05</a> Addition, subtraction and function arguments need matching dimensions.
- <a name="io-004-06" href="#io-004-06">IO-004-06</a> A unit follows a number, never a parenthesised expression.
- <a name="io-004-07" href="#io-004-07">IO-004-07</a> `degC` is affine. A lone literal (including a signed one, `-40 degC`) is
  an absolute temperature, or a difference where a property declares
  `difference: true`. Using `degC` in arithmetic is an error; use `K`.

<a name="io-004-08" href="#io-004-08">IO-004-08</a> **Property types** are `int`, `number`, `bool` (`true`/`false` only),
`string`, `enum` (ordered `values`, weakest first), `pin` (`PB8`),
`instance` (`I2C1`), `line` (a [line reference](#io-008)), and every
quantity name in `units.yaml` (`frequency`, `voltage`, `information`, …). A
spec may add `default`, `required`, `enum` (allowed values), `min`, `max` and
`description`.

<a name="interfaces"></a>
<a name="io-005"></a>

## IO-005 Interfaces

<a name="io-005-01" href="#io-005-01">IO-005-01</a> Each interface in `lib/io/interfaces.yaml` declares:

| ID | Field | Meaning |
| --- | --- | --- |
| <a name="io-005-02" href="#io-005-02">IO-005-02</a> | `multiplicity` | `multi_drop` (many consumers with distinct attachment keys), `exclusive` (one consumer), or `shared_read` (several, all `shared`) |
| <a name="io-005-03" href="#io-005-03">IO-005-03</a> | `attachment` | Property specs for the fields a consumer supplies when connecting |
| <a name="io-005-04" href="#io-005-04">IO-005-04</a> | `key` | The attachment field that must be unique per provided port (required for `multi_drop`) |
| <a name="io-005-05" href="#io-005-05">IO-005-05</a> | `capabilities` | Property specs a provider may declare |
| <a name="io-005-06" href="#io-005-06">IO-005-06</a> | `requirements` | What a consumer may require: `{capability, relation}` with relation `<=`, `>=` or `==` (provider relation required; enums compare by order) |
| <a name="io-005-07" href="#io-005-07">IO-005-07</a> | `satisfies` | Other interfaces whose consumers this one can serve; capabilities must match by name and type |
| <a name="io-005-08" href="#io-005-08">IO-005-08</a> | `capacity` | An `int` capability that bounds how many consumers one provided port admits (check 7) |

<a name="io-005-09" href="#io-005-09">IO-005-09</a> Defined: `i2c` (key `address`, 0x08–0x77), `spi` (key `cs`, a line; `mode`,
`rate`, `order`), `gpio` (satisfies `gpio-in` and `gpio-out`), `gpio-in`,
`gpio-out`, `analog-in`, `analog-out`, `stream`, `ip` (capacity `listeners`:
each consumer is one TCP listener) and `datagram`.

<a name="bindings"></a>
<a name="io-006"></a>

## IO-006 Bindings

<a name="io-006-01" href="#io-006-01">IO-006-01</a> A binding is YAML in a block comment in the header it describes:

```cpp
// clang-format off
/* tasuki-io-binding/1
compatible: microchip/mcp3425
...
*/
// clang-format on
```

<a name="io-006-02" href="#io-006-02">IO-006-02</a> MCU bindings are the exception: they come from the chip descriptions in
`targets/chips/` (also listed in `lib/io/bindings.txt`). A chip's `io`
section gives the compatible (`st/<chip>`), driver and GPIO capabilities; its
`pins` become the resource pins and the `gpio` port's named lines, and its
`peripherals` the instances. The checker reports problems at the chip file's
own lines, and the chip file appears in the provenance and depfile like a
header.

- <a name="io-006-03" href="#io-006-03">IO-006-03</a> **Block format.** The opening line is exactly `/* tasuki-io-binding/1`.
  The YAML follows at column 1, and `*/` closes the block alone on its line.
  Any other line mentioning `tasuki-io-binding` is an error.
- <a name="io-006-04" href="#io-006-04">IO-006-04</a> **Formatting guards.** The `// clang-format off/on` guards are required,
  because the repository style reflows long comments.
- <a name="io-006-05" href="#io-006-05">IO-006-05</a> **Several per header.** A header may hold several bindings.
- <a name="io-006-06" href="#io-006-06">IO-006-06</a> **Discovery.** Bindings are found by scanning `*.h`/`*.hpp` directly
  inside the directories the build passes. Duplicate compatibles are an
  error, with a note at the first definition.
- <a name="io-006-07" href="#io-006-07">IO-006-07</a> **Errors** use the header's own line numbers.

| ID | Key | Content |
| --- | --- | --- |
| <a name="io-006-08" href="#io-006-08">IO-006-08</a> | `compatible` | `vendor/part`, lowercase. A comma would split the value inside YAML flow mappings, so it is not used. |
| <a name="io-006-09" href="#io-006-09">IO-006-09</a> | `description` | Text |
| <a name="io-006-10" href="#io-006-10">IO-006-10</a> | `handles` | `true` for a binding without a driver whose module the application builds: the generator adds `<node>_ports`, the handles of its connected consumed ports (byte streams), and the node needs no platform root. |
| <a name="io-006-11" href="#io-006-11">IO-006-11</a> | `driver` | `{type, init?, header?, includes?, dependency?}`. `header` defaults to the containing file's include path (relative to `lib/`, otherwise the repository). `type` and `init` are C++ templates for [generated members](#io-012). |
| <a name="io-006-12" href="#io-006-12">IO-006-12</a> | `properties` | Property specs |
| <a name="io-006-13" href="#io-006-13">IO-006-13</a> | `consumes` | Ports: `interface`, `optional` (+ `without: [features]`), `shared` (shared_read only), `span` (I2C only, default 1), `whole` (a multi_drop bus as a whole, see [generated code](#io-012)), `attachment` (narrowing `min`/`max`/`enum`/`default` of interface fields), `requires` |
| <a name="io-006-14" href="#io-006-14">IO-006-14</a> | `provides` | Ports: `interface`, `count` (an int expression that may use `$properties`) or `names` (pin lists such as `PA0-PA15`), `capabilities` (values may use `$properties`) |
| <a name="io-006-15" href="#io-006-15">IO-006-15</a> | `resources` | MCU only: `pins` and `instances`. A binding with resources is a platform root. |

<a name="descriptions"></a>
<a name="io-007"></a>

## IO-007 Descriptions

<a name="io-007-01" href="#io-007-01">IO-007-01</a> A description starts with `schema: tasuki-io/1` and may contain:

- <a name="io-007-02" href="#io-007-02">IO-007-02</a> **`headers`:** C++ headers the generated code includes, such as board traits
  (`platform/stm32/boards/i2c1.hpp`) or the application's `Event` and
  `Platform` types (`application.h`).
- <a name="io-007-03" href="#io-007-03">IO-007-03</a> **`include`:** paths relative to the including file. They are loaded
  depth-first, each once, and cycles are errors that show the include chain.
  A path may contain `$name` for a scalar build variable, for example
  `../../platform/stm32/boards/$board/board.io.yaml`.
- <a name="io-007-04" href="#io-007-04">IO-007-04</a> **`variables`:** `{name: {kind: build|runtime, values: [...]}}`. Two build
  variables are built in: `board` (a symbol) and `features` (a list).
- <a name="io-007-05" href="#io-007-05">IO-007-05</a> **`devices`:** `{label: {compatible: vendor/part, when: <predicate>,
  renamed_from: <path>, optional: true, auto_reset: <policy>,
  <property>: <value>,
  <port>: <connection>}}`. An `optional` device is present only while
  another present node connects to it (or claims one of its lines). Unused
  optional devices are removed, transitively, before pins are claimed. Board
  files mark their buses optional, so an application builds only the buses
  its devices use.
  Labels match `[a-z][a-z0-9_]*`.
- <a name="io-007-06" href="#io-007-06">IO-007-06</a> **`instances`:** `{name: {component: path, when: ..., <param>:
  <reference>}}`.
- <a name="io-007-07" href="#io-007-07">IO-007-07</a> **`overlays`:** an ordered list, each item exactly one operation:
  - <a name="io-007-08" href="#io-007-08">IO-007-08</a> `set: {node: path, key: value...}` (cannot change `compatible`);
  - <a name="io-007-09" href="#io-007-09">IO-007-09</a> `delete: {node: path}`;
  - <a name="io-007-10" href="#io-007-10">IO-007-10</a> `replace: {node: path, with: {...}}`.

  <a name="io-007-11" href="#io-007-11">IO-007-11</a> An item may add `when:`, which must be decided at build time; the overlay
  applies only when it holds. Every value touched by an overlay records the
  overlay's location.

<a name="io-007-12" href="#io-007-12">IO-007-12</a> A **component** file starts with `component: <name>` and declares
`params: {name: {interface, optional}}`. It may contain `devices` and
`instances`, but not overlays. Nodes in an instance are named
`<instance>.<label>`. A component sees only its own labels and its
parameters (`$bus`), never the including file's labels.

<a name="io-007-13" href="#io-007-13">IO-007-13</a> **Predicates** (`when:`):
- <a name="io-007-14" href="#io-007-14">IO-007-14</a> Operators are `and`, `or`, `not`, parentheses, `true`/`false`,
  `==`/`!=`, the ordering comparisons (for declared ordered values), and
  `has` (for list variables).
- <a name="io-007-15" href="#io-007-15">IO-007-15</a> Values are checked against the declared values.
- <a name="io-007-16" href="#io-007-16">IO-007-16</a> Build variables come from `--set` and are substituted. A node whose
  predicate is false is absent from the build, with the reason recorded.
- <a name="io-007-17" href="#io-007-17">IO-007-17</a> A runtime variable remains as a residual predicate. Check 9 enumerates the
  runtime variants when checking presence; acting on them at run time (a node
  whose predicate is false at init becoming `absent`) is not implemented yet.

<a name="io-007-18" href="#io-007-18">IO-007-18</a> **Connections** are written as `provider` (or `provider @ key-value`, for
the interface's attachment key) or `{from: provider, <field>: value...}`.

<a name="references"></a>
<a name="io-008"></a>

## IO-008 References

<a name="io-008-01" href="#io-008-01">IO-008-01</a> A reference names a node, optionally a provided port, and optionally one
line: `i2c1`, `bridge.i2c`, `bridge.gpio.2`, `mcu.PD14`, or `$param`.
- <a name="io-008-02" href="#io-008-02">IO-008-02</a> **Node.** The node is the longest dotted prefix that names one.
- <a name="io-008-03" href="#io-008-03">IO-008-03</a> **Port.** A bare node selects its unique port of the needed interface;
  several matching ports must be named.
- <a name="io-008-04" href="#io-008-04">IO-008-04</a> **Line.** A numeric last segment selects an indexed line, checked against
  `count`. A pin name selects a named line. Brackets are not used.
- <a name="io-008-05" href="#io-008-05">IO-008-05</a> **GPIO consumers** must select one line.

<a name="checks"></a>
<a name="io-009"></a>

## IO-009 Checks

<a name="io-009-01" href="#io-009-01">IO-009-01</a> The checker reports every problem found at a stage before stopping. Errors
are compiler-style (`file:line:column: error:`), with notes.

| ID | # | Check | Rule |
| --- | --- | --- | --- |
| <a name="io-009-02" href="#io-009-02">IO-009-02</a> | 1 | Parse | The [YAML subset](#io-003) |
| <a name="io-009-03" href="#io-009-03">IO-009-03</a> | 2 | Schema | Each device entry is a declared property or consumed port; required properties and non-optional ports are present; values are typed; defaults are filled |
| <a name="io-009-04" href="#io-009-04">IO-009-04</a> | 3 | Resolve | Includes, components, overlays and predicates, as [above](#io-007) |
| <a name="io-009-05" href="#io-009-05">IO-009-05</a> | 4 | Typing | Each connection resolves to a provided port whose interface equals or satisfies the consumer's; attachment fields are known, typed and complete; line fields resolve to a line. An optional port whose provider is absent, or whose optional parameter is not supplied, stays unconnected. |
| <a name="io-009-06" href="#io-009-06">IO-009-06</a> | 5 | Graph | Edges run from consumer to provider, including MCU pin and instance claims. The graph is acyclic (a cycle is reported with its path), and every node reaches a platform root. Init order is provider-first, ties in declaration order. |
| <a name="io-009-07" href="#io-009-07">IO-009-07</a> | 6 | Capabilities | Each consumer requirement holds against the provider's declared capability; an undeclared capability fails |
| <a name="io-009-08" href="#io-009-08">IO-009-08</a> | 7 | Resources | Attachment keys are unique per provided port. I2C address spans must not overlap. An exclusive line has one consumer. Shared reads are allowed only when every reader declares `shared`. MCU pins (including chip selects and other line references) and peripheral instances are claimed once, and must exist on the description's single MCU node. Signals take part: an input reads its line or channel (shared only when every reader says `shared: true`), an output or inout signal owns it. A provided port whose interface has a `capacity` admits at most that many consumers (TCP listeners on the lwIP stack, for example). |
| <a name="io-009-09" href="#io-009-09">IO-009-09</a> | 8 | Line class | See [GPIO pins](#io-013) |
| <a name="io-009-10" href="#io-009-10">IO-009-10</a> | 9 | Presence | A signal whose channel's node is absent is an error, or absent itself when the signal is `optional: true`. Under every combination of runtime variables (at most 4,096, enumerated exhaustively), a present signal's provider is present. |
| <a name="io-009-11" href="#io-009-11">IO-009-11</a> | 10 | Units and conversions | Each quantity signal's pipeline types dimensionally from the channel (volts with full-scale metadata, otherwise raw codes) through every stage to its `unit`; arguments are typed against `conversions.yaml` |
| <a name="io-009-12" href="#io-009-12">IO-009-12</a> | 11 | Sampling | No analog channel is sampled faster than its `conversion_time`. Per bus, the sampled channels' cost (`sample_transactions` and `sample_bytes` at the bus rate, plus `latency_per_transaction`) times their rates warns above 50% and fails above 80% of the bus's time. |
| <a name="io-009-13" href="#io-009-13">IO-009-13</a> | 12 | Identity | See [stable identities](#io-010) |

<a name="stable-identities"></a>
<a name="io-010"></a>

## IO-010 Stable identities

<a name="io-010-01" href="#io-010-01">IO-010-01</a> Apps that need stable IDs across builds supply `io.lock`
(`lock: tasuki-io-lock/1`), which maps node paths to IDs from 1 to 65535.
Blinky omits this optional file. With a lock:
- <a name="io-010-02" href="#io-010-02">IO-010-02</a> **Every present node needs an ID.** A new node fails the check until
  `--update-lock` assigns one, so additions and renames arrive as a reviewed
  diff. CI never passes `--update-lock`.
- <a name="io-010-03" href="#io-010-03">IO-010-03</a> **IDs are never reused.** A new ID is above every assigned and retired ID.
  Removing an entry by hand requires listing its ID under `retired`.
- <a name="io-010-04" href="#io-010-04">IO-010-04</a> **Absent nodes keep their entries.** A locked node that is absent from a
  build is not an error, because one lock serves every build variant (both
  boards).
- <a name="io-010-05" href="#io-010-05">IO-010-05</a> **Renames keep the ID.** `renamed_from: <old path>` on a node moves the old
  path's ID to the new path.
- <a name="io-010-06" href="#io-010-06">IO-010-06</a> **Signals** have their own ID space under `signals:` (and `retired:
  signals:`), with the same rules.

<a name="checker-and-outputs"></a>
<a name="io-011"></a>

## IO-011 Checker and outputs

```sh
python3 tools/io_check.py check examples/stm32_console/app.io.yaml \
  --bindings platform/stm32/bus targets/chips lib/drivers \
    platform/stm32/console platform/stm32/console/usb lib/console \
  --set board=nucleo-h563zi --set features=uart,usb,ssd1306 \
  --include targets/fixtures/bench-h563.io.yaml \
  --lock examples/stm32_console/io.lock \
  --report io_report.txt --dot io.dot --mermaid io.mmd --json io.json \
  --depfile io.d
python3 tools/io_check.py list-bindings --bindings platform/stm32/bus lib/drivers
python3 tools/io_check.py signatures --out signatures.hpp
```

- <a name="io-011-01" href="#io-011-01">IO-011-01</a> **Exit status.** `check` exits 1, printing the diagnostics and a count on
  stderr. Outputs are written only after every check passes, and only when
  their content changes.
- <a name="io-011-02" href="#io-011-02">IO-011-02</a> **Warnings** (a sampling load above 50%) print to stderr and do not fail.
- <a name="io-011-03" href="#io-011-03">IO-011-03</a> **`io_report.txt`:** nodes in init order with IDs and residual predicates,
  connections with attachments, pin and instance claims, signals (index, ID,
  channel, direction, kind, unit, pipeline, period, views), the sampling
  budget per bus, and absent nodes and signals with reasons.
- <a name="io-011-04" href="#io-011-04">IO-011-04</a> **`io.json`:** the elaborated model for tools that should not re-run the
  checker (`lib/io/schema/model.schema.json`). `tools/tasuki_io/elaborated.py`
  loads it into typed dataclasses and rejects a mismatched document.
- <a name="io-011-05" href="#io-011-05">IO-011-05</a> **`signatures`** writes the C++ that checks every `conversions.yaml` entry
  against `lib/io/convert.hpp` (names, member order, dimensions, inverses);
  the `io-units` test compiles it.
- <a name="io-011-06" href="#io-011-06">IO-011-06</a> **`io.dot` and `io.mmd`:** the graph for Graphviz and Mermaid, drawn
  bottom to top. The MCU is highlighted, and absent nodes are dashed.
- <a name="io-011-07" href="#io-011-07">IO-011-07</a> **Provenance header.** Each output starts with a comment naming the
  generator and listing the sorted, repository-relative inputs it used: the
  descriptions, the headers of bindings in use, `units.yaml`,
  `interfaces.yaml`, `conversions.yaml` when there are signals, and the lock.
  `io.json` carries the same list in `_meta.inputs`. Identical inputs give
  identical bytes.
- <a name="io-011-08" href="#io-011-08">IO-011-08</a> **Depfile.** It lists a superset of those inputs: every scanned header and
  the checker's own source.

<a name="io-011-09" href="#io-011-09">IO-011-09</a> **Build integration:**
- <a name="io-011-10" href="#io-011-10">IO-011-10</a> The STM32 example (`examples/stm32_console/meson.build`) runs `check` as a
  default target, with the board's binding directories and the resolved
  feature list. A bad description fails `meson compile`, and edits to any
  listed input rerun it.
- <a name="io-011-11" href="#io-011-11">IO-011-11</a> `io.svg` is rendered from `io.dot` when Graphviz's `dot` is installed.
- <a name="io-011-12" href="#io-011-12">IO-011-12</a> Outputs are written beside the firmware, in an app build's
  `<build>/subprojects/tasuki/apps/app/`.
- <a name="io-011-13" href="#io-011-13">IO-011-13</a> The same target writes `io.hpp`, which the firmware compiles.
- <a name="io-011-14" href="#io-011-14">IO-011-14</a> Host builds run the checker's tests as the `io_check` test of the `unit`
  suite. The `io` test generates `tests/io/app.io.yaml` into a header with a fake provider,
  then compiles and runs it.

<a name="generated-code-and-runtime"></a>
<a name="io-012"></a>

## IO-012 Generated code and runtime

<a name="io-012-01" href="#io-012-01">IO-012-01</a> `check --cpp io.hpp --namespace app` writes one header. Following F5, it
holds declarations and constant data only, with no function bodies:

```cpp
namespace app::gen {
  inline constexpr std::size_t kAdc0Bus = 0;   // i2c1.i2c @ 0x68
  inline constexpr std::size_t kOledBus = 1;   // i2c1.i2c @ 0x3c
  inline constexpr std::array<tasuki::io::NodeInfo, 5> kNodes{...};
  inline constexpr std::array<tasuki::io::Edge, 1> kEdges{...};
  struct Io {
    using I2c1 = tasuki::platform::stm32::I2cController<Event, Platform,
                                                         board::io::I2C1Traits, 80000, 2>;
    Platform& platform;
    I2c1 i2c1{platform, {{{0x68}, {0x3c}}}};
    tasuki::io::Runtime<Event, Platform, I2c1> runtime{"io", kNodes, kEdges, platform, i2c1};
  };
}
```

- <a name="io-012-02" href="#io-012-02">IO-012-02</a> **Members.** A node gets a member only if its binding names a driver with
  an `init` template. Members are declared in provider-first order, so each
  initializer names only earlier members.
- <a name="io-012-03" href="#io-012-03">IO-012-03</a> **Templates.** `driver.type` and `driver.init` substitute `$property` (a C++
  literal: quantities become integers in SI units, so `80 kHz` becomes
  `80000`), `$port.count` (the number of attached consumers, at least one),
  `$port.size` (the same, but 0 is allowed), `$port.table` (their attachment
  keys in index order; I2C addresses wrapped as `{0x68}`, plain keys such as
  UDP ports bare), `$port.device` (for a consumed port, the handle from its
  provider member, for example `I2c4::device<kExp0Bus>(i2c4)`, or `{}` for an
  unconnected optional port), `$port.bus` (for a `whole: true` port,
  `io::BusPort::of(provider)` or `{}`) and `$path`. `Event` and `Platform`
  resolve in the application namespace.
- <a name="io-012-04" href="#io-012-04">IO-012-04</a> **Whole buses.** A consumed port with `whole: true` takes a multi_drop bus
  as a whole (the remote-bus server forwards any address). It has no
  attachment, is left out of the provider's device table and indexes, and
  only one such consumer may take a port.
- <a name="io-012-05" href="#io-012-05">IO-012-05</a> **Consumers.** A consumer whose binding has `driver.init` is generated too.
  `exp0` (`drivers::Nca9555`) is built from its I2C4 handle, after its
  provider.
- <a name="io-012-06" href="#io-012-06">IO-012-06</a> **Device indexes.** `k<Consumer><Port>` is the consumer's index on its
  provider, in consumer init order. App code passes it to the provider's
  `device<Index>()`.
- <a name="io-012-07" href="#io-012-07">IO-012-07</a> **`kNodes`** lists every present node in init order, with its lock ID and
  member index (`NodeInfo::kNoMember` for nodes without a C++ object, such
  as `console` or `oled`).
- <a name="io-012-08" href="#io-012-08">IO-012-08</a> **The application** holds a `gen::Io`, built at startup with
  `core::Static<gen::Io> io{platform};` so its mostly-zero buffers stay out
  of `.data` (plain
  `gen::Io io{platform};` works too, at that flash cost), and registers
  `io.runtime` before any module that uses the providers.

<a name="io-012-09" href="#io-012-09">IO-012-09</a> **`tasuki::io::Runtime`** (`lib/io/runtime.hpp`, Meson dependency
`tasuki-io`) is a scheduler module named `io`:
- <a name="io-012-10" href="#io-012-10">IO-012-10</a> **Ticks.** A 1 ms task calls `tick(now)` on every initialized member that
  has one, in init order, with the platform's microseconds (the runtime takes
  the platform: `Runtime<Event, Platform, Members...>`).
- <a name="io-012-11" href="#io-012-11">IO-012-11</a> **Init.** At stage 1 it calls `validate()` on every member, then
  `init(scheduler)` (or `init()`) in member order. Every hook is optional.
  Failures are isolated: a member whose validate or init fails is logged and
  left down (health `faulted`), and so is every member that depends on it
  through the generated edges (health `down`, logged as `x is down: it needs
  y`). Every other member initializes and the runtime's init succeeds, so a
  missing sensor does not take the console's ports with it. The first failure
  is kept (`initialization_failure()`). Only initialized members tick or
  recover. `shutdown()` deinitializes the initialized members in reverse
  order (the application's terminal stop path).
- <a name="io-012-12" href="#io-012-12">IO-012-12</a> **Commands:**
  - <a name="io-012-13" href="#io-012-13">IO-012-13</a> `io tree` lists every node with init index, lock ID, path, compatible and
    health (`ready`, `faulted` from the member's `faulted()`, `down`, or `-`
    for nodes without a member);
  - <a name="io-012-14" href="#io-012-14">IO-012-14</a> `io stats` prints transfer counters for members with `statistics()`;
  - <a name="io-012-15" href="#io-012-15">IO-012-15</a> `io scan [bus]` probes 0x08–0x77 on every I2C provider member, or on
    the named node, and prints an ACK map per bus;
  - <a name="io-012-16" href="#io-012-16">IO-012-16</a> `io reset [bus]` recovers every I2C provider, or the named one.

  <a name="io-012-17" href="#io-012-17">IO-012-17</a> An I2C provider is a member with `acquire`/`release`, `probe` and `reset`.
  A scan or reset leases every selected bus first, at task time, rolling back
  on `busy`, so a client's transaction sequence is never interleaved, and
  releases each bus once its probes or reset end, whatever room the
  requester's output has, before printing its map or result
  ([CORE-005-05](../../PROJECT.md#core-005-05)). Clients
  whose operations are single transactions (the expander) take no lease. A
  probe or reset rejected as `busy` by such a transfer is retried on later
  ticks, up to about one second. Output lines are `I2C1 ACK map …`,
  `I2C scan complete` and `I2C1 reset: ok`.
- <a name="io-012-18" href="#io-012-18">IO-012-18</a> **Readiness generations.** Every tick, a member that becomes ready
  (initialized and not `faulted()`) gets the next generation, and `io tree`
  shows it. From the second generation on, which means a recovery, every
  member that consumes it (the generated `kEdges` table) gets `invalidate()`.
  The NCA9555 then rewrites its commanded state.
- <a name="io-012-19" href="#io-012-19">IO-012-19</a> **Automatic recovery.** A faulted I2C provider is reset through the same
  leased path as `io reset`, logging `I2C1 faulted: automatic reset`.
  - <a name="io-012-20" href="#io-012-20">IO-012-20</a> The first attempt is immediate, then the backoff doubles from 100 ms to
    5 s, starting afresh after each recovery.
  - <a name="io-012-21" href="#io-012-21">IO-012-21</a> After three failed attempts it gives up, logging `I2C1 still faulted after
    3 automatic resets: giving up (io reset tries again)` once. A recovery, or
    an `io reset` of that bus, grants fresh attempts. Consumers see the bus
    faulted meanwhile; the SSD1306 module turns its live display off after
    the first failed automatic update, so later frames cost nothing.
  - <a name="io-012-22" href="#io-012-22">IO-012-22</a> A node sets its own policy with `auto_reset: {backoff: <time>, max:
    <time>, attempts: <1..254>}`, or turns it off with `auto_reset: off`.
  - <a name="io-012-23" href="#io-012-23">IO-012-23</a> A reset's bus clear never drives SCL high. While SCL is held low
    (a missing device on a bus without pull-ups) it polls ever more slowly,
    from 10 µs up to 1 ms, until the 100 ms reset deadline, so a dead bus
    costs about a hundred timer interrupts per attempt, not ten thousand.
  - <a name="io-012-24" href="#io-012-24">IO-012-24</a> A bus held low at startup is the first case of this policy; nothing runs
    during module initialization.

<a name="io-012-25" href="#io-012-25">IO-012-25</a> **STM32 I2C** (`st/stm32-i2c`) generates
`platform/stm32/bus/i2c_controller.hpp`'s `I2cController`:
- <a name="io-012-26" href="#io-012-26">IO-012-26</a> It is parameterized by board traits `board::io::<instance>Traits`, from a
  header the board description lists (`I2C1Traits` in
  `platform/stm32/boards/i2c1.hpp`; the plain `I2C1` is a CMSIS macro). The
  traits hold the peripheral, IRQs, pin setup, recovery pins, TIMINGR and its
  effective rate.
- <a name="io-012-27" href="#io-012-27">IO-012-27</a> It `static_assert`s that the description's rate equals the traits' rate.
- <a name="io-012-28" href="#io-012-28">IO-012-28</a> The console example routes I2C1's IRQs to `components.io.i2c1`, and on the H755
  with `nca9555`, I2C4's IRQs to `components.io.i2c4`. I2C4's traits are
  `I2C4Traits` in `platform/stm32/boards/nucleo-h755zi-q/i2c4.hpp` (PF14/PF15, AF4, its
  own kernel-clock selection). Bus commands are the runtime's `io scan`,
  `io reset` and `io stats`; the earlier `i2c` command module is removed.

<a name="gpio-pins-and-the-nca9555"></a>
<a name="io-013"></a>

## IO-013 GPIO pins and the NCA9555

<a name="io-013-01" href="#io-013-01">IO-013-01</a> **`tasuki::io::gpio::Pin`** (`lib/io/gpio.hpp`) is a deferred line, such as
an expander pin, as a copyable handle over function-pointer operations:
- <a name="io-013-02" href="#io-013-02">IO-013-02</a> **Requests.** `write(level)` and `set_direction(direction, level)` record a
  request from task context; switching to output requires the level. The
  provider's tick flushes requests, and `pending()` is true until hardware
  has confirmed them.
- <a name="io-013-03" href="#io-013-03">IO-013-03</a> **Reads.** `read()` returns a `Sample`: the last attempt's status and
  `last`, the last good `{level, age}`. `last` is empty until the first
  successful sample (D7).
- <a name="io-013-04" href="#io-013-04">IO-013-04</a> **Direction.** `direction()` is the confirmed direction, or empty while
  unknown.
- <a name="io-013-05" href="#io-013-05">IO-013-05</a> **Ordering and recovery.** Providers commit an output level before
  enabling the driver, and release a line to input before changing its
  output value. After a failure they re-apply the last commanded state,
  never a default.

<a name="io-013-06" href="#io-013-06">IO-013-06</a> **`tasuki::io::gpio::Line`** is an immediate line, such as an MCU pin:
- <a name="io-013-07" href="#io-013-07">IO-013-07</a> **Access.** `set(level)` and `get()` are single register accesses, safe
  from task or interrupt context and never waiting. `get()` reads the pin.
- <a name="io-013-08" href="#io-013-08">IO-013-08</a> **Configuration.** `configure(mode)` (`input`, `pull_up`, `pull_down`,
  `output`, `open_drain`) is task context only. Calling `set()` before
  `configure(output)` makes the line become an output at that level.
- <a name="io-013-09" href="#io-013-09">IO-013-09</a> **Provider.** The MCU node is a generated `tasuki::platform::stm32::Gpio`
  member. A consumer connected to `mcu.PE11` gets
  `Mcu::line<'E', 11>()`, built at compile time over BSRR/IDR.
- <a name="io-013-10" href="#io-013-10">IO-013-10</a> **Line class (check 8).** It is the ordinary capability check: a consumer
  that `requires: {line: immediate}` cannot connect to a provider that
  declares `line: deferred`, such as an expander pin.

<a name="io-013-11" href="#io-013-11">IO-013-11</a> **`drivers::LineLoopback`** (binding `tasuki/line-loopback`) consumes two
immediate lines joined by a resistor:
- <a name="io-013-12" href="#io-013-12">IO-013-12</a> **Check.** In each direction it makes one line a pulled-up input and drives
  the other low, high and low, reading each level one tick later.
- <a name="io-013-13" href="#io-013-13">IO-013-13</a> **Afterwards** it returns both lines to pulled-up inputs.
- <a name="io-013-14" href="#io-013-14">IO-013-14</a> **Wire fault.** A missing wire reads high at the first low step.

<a name="io-013-15" href="#io-013-15">IO-013-15</a> The `wire` module (`wire loopback`, `wire read`) drives it, present when the
fixture has `line-loopback` (`-Dfixture=bench-h755`).

<a name="io-013-16" href="#io-013-16">IO-013-16</a> **`drivers::Nca9555<Platform>`** (`lib/drivers/nca9555.h`, binding
`nxp/nca9555`) provides lines 0–15 (P0.0–P1.7):
- <a name="io-013-17" href="#io-013-17">IO-013-17</a> **Transfers.** One I2C transaction at a time, each a single transaction,
  so no bus lease; a `busy` controller is retried on the next tick.
- <a name="io-013-18" href="#io-013-18">IO-013-18</a> **Startup.** It writes the power-on state (all inputs, outputs high) to
  learn the hardware, and samples both input ports every 10 ms.
- <a name="io-013-19" href="#io-013-19">IO-013-19</a> **Failure.** A failed transfer marks it faulted, forgets the hardware
  state, and retries after 100 ms. The first success re-applies the
  commanded state and increments `generation()`.
- <a name="io-013-20" href="#io-013-20">IO-013-20</a> **Runtime hooks.** It exposes `faulted()` and `statistics()` to the
  runtime.

<a name="io-013-21" href="#io-013-21">IO-013-21</a> **`drivers::ExpanderModule`** (`lib/drivers/adapters/nca9555.hpp`, module
`exp`) provides:
- <a name="io-013-22" href="#io-013-22">IO-013-22</a> `exp status`: health, then each port's directions and levels;
- <a name="io-013-23" href="#io-013-23">IO-013-23</a> `exp dir`, `exp write`, `exp read`;
- <a name="io-013-24" href="#io-013-24">IO-013-24</a> `exp loopback <out> <in>`: for two lines joined by a resistor, drive low,
  high, low and check each level from a sample taken after the write was
  confirmed, in both directions, then return both lines to inputs; 200 ms
  per step.

<a name="io-013-25" href="#io-013-25">IO-013-25</a> The H755 bench fixture (`-Dfixture=bench-h755`, fact `nca9555`) adds it and
the `exp` module.

<a name="bit-banged-i2c"></a>
<a name="io-014"></a>

## IO-014 Bit-banged I2C

<a name="io-014-01" href="#io-014-01">IO-014-01</a> `hal::i2c::BitBang<Lines, Timing>` (`lib/hal/i2c/bitbang.hpp`) is an I2C
backend for the same `hal::Controller` as the hardware peripheral. Device
handles, deadlines, probe, statistics, leases, bus-clear recovery and the
`io` tools are therefore shared code, and only the wire engine differs:
- <a name="io-014-02" href="#io-014-02">IO-014-02</a> **Lines.** Two open-drain lines (`OpenDrainPin<'B', 8>` on STM32), only
  ever released or driven low.
- <a name="io-014-03" href="#io-014-03">IO-014-03</a> **Timing.** Each bit is three Tasuki timer steps:
  - <a name="io-014-04" href="#io-014-04">IO-014-04</a> `rise` releases SCL;
  - <a name="io-014-05" href="#io-014-05">IO-014-05</a> half a bit later, `fall` waits for SCL high (clock stretching), samples
    SDA and pulls SCL low;
  - <a name="io-014-06" href="#io-014-06">IO-014-06</a> 2 µs later, `hold` changes SDA. Many targets need at least 300 ns of
    data hold.
- <a name="io-014-07" href="#io-014-07">IO-014-07</a> **Protocol.** START, repeated START and STOP keep half-bit setup and hold.
  Each action is an addressed phase; only the last ends with STOP. A NACK
  ends the transaction with STOP and `nack`, and a released data bit read
  back low gives `arbitration_lost`.
- <a name="io-014-08" href="#io-014-08">IO-014-08</a> **Arming.** A timer is always armed with at least 2 µs of lead, retried on
  a fresh clock reading: the clock moves between reading it and arming.
- <a name="io-014-09" href="#io-014-09">IO-014-09</a> **Diagnostics.** `counters()` reports polls, steps, early wakes and the
  largest step lateness.

<a name="io-014-10" href="#io-014-10">IO-014-10</a> The binding `tasuki/i2c-bitbang` (`platform/stm32/bus/bitbang.hpp`, provider
`BitBangI2c`) takes `scl` and `sda` pins, `rate` (default 20 kHz, at most
40 kHz) and `name`, the bus name the commands print. Pin properties expose
`$pin.port` and `$pin.index` to driver templates.

<a name="io-014-11" href="#io-014-11">IO-014-11</a> **Swapping providers.** The console example's `bitbang` variant
(`examples/stm32_console/bitbang.io.yaml`, chosen with `tools/app.py setup
--app examples/stm32_console/bitbang.io.yaml`) includes the normal description
and replaces node `i2c1` with the bit-banged provider on the same pins.
Because the node keeps its label and lock ID, consumers, generated indexes
and commands are unchanged.

<a name="io-014-12" href="#io-014-12">IO-014-12</a> **Measured (2026-11-26):**
- <a name="io-014-13" href="#io-014-13">IO-014-13</a> **H563.** The unchanged `tests/hil/nucleo-h563zi/test_i2c.py` passes on the
  bit-banged bus: scans, 30 MCP3425 conversions, and command and startup
  recovery from a deliberately interrupted read.

  <a name="io-014-14" href="#io-014-14">IO-014-14</a> | Operation | Hardware I2C | Bit-banged |
  | --- | --- | --- |
  | `i2c scan` | 113 ms | 113 ms |
  | `adc sample` (before phase 4) | 63–65 ms | 67–69 ms |

  <a name="io-014-15" href="#io-014-15">IO-014-15</a> Those commands have since been replaced by `io scan i2c1` and
  `io read probe_V`.

  <a name="io-014-16" href="#io-014-16">IO-014-16</a> The scan is paced by the 1 ms tick, and the sample by the ADC's own
  conversion.
- <a name="io-014-17" href="#io-014-17">IO-014-17</a> **H755.** The M7 runs from the 64 MHz HSI. Timer-paced steps land 20–45 µs
  late, so the effective rate is near 9 kHz. A 129-byte SSD1306 page then
  needs about 130 ms, beyond the driver's fixed 100 ms per-page deadline:
  the display test fails on the bit-banged bus, and the CPU load also makes
  the expander on I2C4 time out once at boot. Short transfers and scans
  work. This is the case for deadlines that include transport overhead
  ([design](../design/io.md#small-additions-to-the-transport-contract)).

<a name="byte-streams"></a>
<a name="io-015"></a>

## IO-015 Byte streams

<a name="io-015-01" href="#io-015-01">IO-015-01</a> UART, USB CDC and TCP carry raw bytes through one interface, `stream`
(exclusive: one consumer per port). Providers are generated members;
consumers (the console, bridges, serial devices) never know which kind of
port they have.

<a name="io-015-20" href="#io-015-20">IO-015-20</a> **Console terms.** The rest of this section, and every other specification,
uses the terms in IO-015-21 to IO-015-24. Other things carry the name: the
`console` IO node describes which ports are console ports; `stm32::Console`
groups the console's modules in the STM32 example; `stm32::UartConsole` is a
standalone single-UART console for programs without a description;
`stm32_console` is the example application.

- <a name="io-015-21" href="#io-015-21">IO-015-21</a> A **stream** is the bytes a port (a UART, the USB device, a TCP
  listener) provides in each direction, with a connection number that changes
  whenever a new host connects (IO-015-01, IO-015-02). It has no notion of
  lines or commands.
- <a name="io-015-22" href="#io-015-22">IO-015-22</a> A **console port** is a port whose stream the description's
  `console` node consumes (`port0` to `port3`). It lasts as long as the
  console (`core::ConsolePort`), through every connection. Only console ports
  carry commands, replies and the diagnostic log (IO-015-15); every other
  stream belongs to its own consumer.
- <a name="io-015-23" href="#io-015-23">IO-015-23</a> A **console session** is one connection's conversation on a console
  port, named by the port and the connection (`core::ReplyTo`): the line being
  typed and its echo, where the reply to that line and any work it starts is
  written (IO-015-16), and the session's settings, its line format and log
  level (IO-015-19). A new connection on the port is a new session: the partly
  typed line is discarded, output still due to the previous connection is
  discarded (IO-015-16), a listing it left gives way to the new session's
  first one, echo, erase and redraw of a typed line go only to the
  connection it was typed on, and the settings return to the console's format
  and level info. A UART's one connection lasts until reset.
- <a name="io-015-24" href="#io-015-24">IO-015-24</a> The **console** is the one module that serves every session on its
  ports (IO-015-08). It takes a line from each port in turn, runs it from a
  command table shared by all sessions, and sends diagnostic log lines to
  every connected port, where each session's settings decide how they are
  shown.

```mermaid
flowchart LR
  L[Logger] -->|diagnostic lines| C
  subgraph C["Console: one command table"]
    S0["Session 0: format, level"]
    S1["Session 1: format, level"]
    S2["Session 2: format, level"]
  end
  S0 <-->|port0| U[UART stream]
  S1 <-->|port1| B[USB stream]
  S2 <-->|port2| T[TCP stream]
  X[Other stream] --- P[Bridge or protocol node]
```

<a name="io-015-15" href="#io-015-15">IO-015-15</a> A stream carries only what its one consumer writes. Commands, their
replies and the diagnostic log travel only on streams the console consumes
(IO-015-08); a stream given to a bridge or another protocol's node never
carries log output, and its bytes are never read as commands. Services that
own their transport outside the stream layer, such as OTA and file transfer
over TCP (IO-015-07), are separate from the console in the same way.

<a name="io-015-02" href="#io-015-02">IO-015-02</a> **`io::stream::Stream`** (`lib/io/stream.hpp`), a handle used in task context:
`peek()` (the oldest unread bytes, contiguous) and `consume(n)`;
`readable()`, every byte buffered, which a provider that counts dropped input
supplies (otherwise what `peek()` shows);
`write(pieces)`, all-or-nothing (a log line is never split), false when it
does not fit, and `write(pieces, connection)`, which writes only while that
connection is still current, checked by the provider as it commits the bytes
(USB checks its reset flag under the guard that commits the frame), so output
meant for one connection never reaches the next; `writable()`, the most one
write takes now, and `room_for(n)`;
`connection()`, 0 while nothing is connected and a new value on every connection
or reset, when buffers are flushed; `counters()` (bytes each way, dropped input
bytes, dropped writes, line errors); `echo()`, whether the far end is a
terminal that expects device echo; the node's delivery policy,
`overflow()` (IO-015-03); and `reply_budget()` (IO-015-17).

<a name="io-015-03" href="#io-015-03">IO-015-03</a> Diagnostic log lines (output outside any session, IO-015-16) never wait
for a port. The logger delivers each record in its turn
([CORE-023-03](../../PROJECT.md#core-023-03)), and the console writes it whole to
every connected port with room for it (plus the erase of a shown input line
and any pending drop marker); a port without room loses that line, and only
that port. Each port's `overflow` policy (`io::stream::Overflow`) says what
follows a loss:

| ID | `overflow` | A line the port has no room for |
| --- | --- | --- |
| <a name="io-015-11" href="#io-015-11">IO-015-11</a> | `hold` | Retired: ports no longer hold log lines back (the logger's ready check is gone; [IO-015-03](#io-015-03)). |
| <a name="io-015-12" href="#io-015-12">IO-015-12</a> | `drop` | is dropped on this port, quietly. |
| <a name="io-015-13" href="#io-015-13">IO-015-13</a> | `mark` (default) | is dropped, and the port then writes `<< N bytes dropped >>` (N counting the lost lines' bytes) as soon as it has room, before the next line or, with no next line, at the console's next input poll. |

<a name="io-015-14" href="#io-015-14">IO-015-14</a> Each port's lost lines are counted and shown by `board stats` ("log lines
dropped"). The UART and USB bindings take `overflow` (default `mark`); their
former `lossy` property is retired, since no port waits any more.
`io::stream::Ring<N>` is the interrupt-to-task input buffer providers use: a
full ring drops and counts, never blocks.

| ID | Provider | Binding (header) | Node | Notes |
| --- | --- | --- | --- | --- |
| <a name="io-015-04" href="#io-015-04">IO-015-04</a> | `stm32::UartStream` | `st/stm32-usart` (`platform/stm32/console/uart.hpp`) | `vcp` (each board's ST-LINK UART), feature `uart` | Board-selected USART and pins; RX interrupt into a 1 KiB ring, TX DMA double buffer; connection 1 from init; echo |
| <a name="io-015-05" href="#io-015-05">IO-015-05</a> | `stm32::UsbStream` | `st/stm32-usb` (`platform/stm32/console/usb/usb.hpp`) | `usb`, feature `usb` | CDC-ACM; a new connection per host open or reset; echo |
| <a name="io-015-06" href="#io-015-06">IO-015-06</a> | `net::TcpStream` | `tasuki/lwip-tcp` (`lib/net/tcp_stream.h`) | `tcp1000` (in `app.io.yaml`), feature `tcp` | One listener, one client; a new connection number per client; no echo (clients echo locally) |

<a name="io-015-07" href="#io-015-07">IO-015-07</a> TCP listeners consume the `ip` port of the lwIP node, `tasuki/lwip`
(`lib/net/udp.h`, node `net`), which also provides UDP sockets; it claims the
ETH instance once. Its `listeners: 4` capability matches lwIP's
`MEMP_NUM_TCP_PCB_LISTEN` (`lib/net/port/lwipopts.h`; `tcp_server.cpp` asserts
the value), so the checker rejects a description with a fifth listener.
Listeners outside the IO layer are described too, as driverless nodes that only
consume `ip`: `tasuki/ota-tcp` (`lib/net/update.h`, port 1001) and
`tasuki/file-transfer-tcp` (`lib/net/file_transfer.hpp`, port 1002). The
application still constructs those services itself, on the same port. The
STM32 example's `tcp1000`, `ota_tcp`, `files_tcp` and `tcp2000` use all four
when the `tcp`, `ota`, `file-transfer` and `stream-bridge` features are all
selected.

<a name="io-015-08" href="#io-015-08">IO-015-08</a> **The console** (`tasuki::console::Console<Event, Platform, N>`,
`lib/console/console.hpp`; terms in IO-015-20) works over any subset of ports: one command
source and log subscriber; diagnostic log lines to every connected port; per
port a console session (IO-015-16), its own line collection, echo (where
`echo()`), and a fresh line at each new connection; input polled round robin,
one line per tick and at most 512 input bytes per port per tick, input overrun
recovery (IO-015-18) included. The description's
`console` node (`tasuki/console`, `port0` to `port3`, all optional) has no
driver but `handles: true`, so the checker reserves its ports and the
generator adds `std::array<io::stream::Stream, N> console_ports` (the connected
ports, in port order) to `gen::Io`; every build from a description constructs its console
the same way, `console::DescribedConsole<Event, Platform, gen::Io> terminal{platform, io}`,
which takes the node's ports and `format` (IO-015-19) from `gen::Io`. The STM32 console's `console` takes `vcp` (each board
file's ST-LINK UART, named by role whatever its instance), `usb` and
`tcp1000` (the application's TCP port), each present with its feature. `stm32::UartConsole<Event>` remains
a standalone UART console for programs without a description.

<a name="io-015-16" href="#io-015-16">IO-015-16</a> **Console sessions.** Each console port (`core::ConsolePort`,
[PROJECT.md CORE-005-03](../../PROJECT.md#core-005-03)) has a session per
connection (IO-015-23), and a line typed on that port runs in it: its echo (`> command`), the command, any
job the command starts, and work that reports back through the session's
handle ([CORE-024](../../PROJECT.md#core-024)). What runs in a session is
written to that port alone, now, whole and on the connection the line came
from (IO-015-02): other ports do not see it, and a line for a connection that
has ended is discarded and counted ("replies discarded" in `board stats`). A
job's line that does not fit is refused, and the job waits until it does; any
other session line that does not fit is dropped and marked like a
diagnostic line under `mark` (IO-015-13).

<a name="io-015-17" href="#io-015-17">IO-015-17</a> **Reply budget.** Each port has a reply budget, `reply_budget()`:
half its transmit buffer, at most one write (768 bytes on the STM32 UART and
USB providers, 512 on the H503, whose buffers are 1 KiB; 4096 on TCP). A
session takes its next line only while its port has room for a whole budget,
so a command that is accepted gets its reply; until then the line stays
unread in the stream (USB and TCP then pause the sender). A command's
synchronous output may write at most the budget, counting its echo and, on a
port that echoes, the erase of the line shown while it was typed (at most 5
bytes); the rest is dropped, marked and counted ("replies over budget" in
`board stats`).
Longer output is a job: reports such as `help` and `board stats` are listings
([CORE-014-07](../../PROJECT.md#core-014-07)).

<a name="io-015-18" href="#io-015-18">IO-015-18</a> **Input overrun.** When a port's dropped-input count grows (a sender
without flow control outran its input buffer), bytes are missing where what
the stream held ends. The console discards exactly what the stream held when
it saw the loss (`readable()`, IO-015-02), then the rest of the line being
received through its line end (a CRLF counting once, even when split), so a
line with a gap never runs; it resumes at the next whole line, which may have
arrived during recovery, and writes `<< input overrun: N bytes discarded >>`
to that port once (N counting the dropped and discarded bytes). Recovery
reads within the same per-tick input bound as a line (IO-015-08) and
continues at the next tick. The line after the notice
waits, like any other, until a whole reply budget fits (IO-015-17). Commands
already accepted keep their replies.

<a name="io-015-19" href="#io-015-19">IO-015-19</a> **Formatters.** Each console session turns records into lines with its
formatter (`core::LogFormatter`, `lib/core/logging/log_format.hpp`), whose
`size()` is exactly the length `format()` produces, and filters diagnostic
lines by its log level (`core::ConsolePort::level()`, info by default): a port
shows only the diagnostic lines at or above its session's level, and the
logger's own minimum still applies first. A session's output is never
filtered by level, except `D_`, shown only at level debug.
The `plain` format (`core::kPlainFormat`), the default, writes a session line
bare (the command echo is `> command`) and marks warnings, errors and fatal
lines `! `; diagnostic lines get the timestamped log line. The `timestamped`
format (`core::kLogFormat`) writes the timestamped log line (timestamp,
severity, context, message and, for `W_`, `E_` and `F_`, the source location)
for both; `locations(false)` makes it `core::kLogFormatWithoutLocations`. The
`console` node's `format` property (`plain` or `timestamped`, default `plain`)
is each session's format at every new connection; the generator gives it to
the composition as `console_format`, and the bench fixtures set it to
`timestamped`
([TGT-009-06](targets.md#tgt-009-06)). A new connection also starts at level
info. `log level` and `log format` change one session's settings
([SVC-003-05](services.md#svc-003-05)).

<a name="io-015-09" href="#io-015-09">IO-015-09</a> **`io::StreamBridge`** (`tasuki/stream-bridge`, `lib/io/stream_bridge.hpp`)
copies bytes both ways between ports `a` and `b`, in atomic writes of up to
512 bytes that fit the destination; bytes wait in the source while the
destination is full or disconnected. The console example's `stream-bridge` feature
bridges `tcp2000` (TCP 2000) to `usb`; the console example's overlay that
gives the console its `usb` port applies only without `stream-bridge`
(`when: features has usb and not (features has stream-bridge)`), so the
console keeps `vcp` and `tcp1000`. On the fixture the host echoes the USB serial device with `socat
<device>,raw,echo=0 PIPE`, so TCP bytes return through both providers and the
bridge.

<a name="io-015-10" href="#io-015-10">IO-015-10</a> On H563 and H755, USART3 on PD8/PD9 is the ST-LINK virtual COM port; `baud`
records the rate board code sets (`main.c`), which the checker does not yet
compare. Serial devices with their own UART instances need further board
hooks.

<a name="signals"></a>
<a name="io-016"></a>

## IO-016 Signals

<a name="io-016-01" href="#io-016-01">IO-016-01</a> Signals are typed, named values above the device layer. A signal names one
provider channel; no device can name a signal. Descriptions declare them in a
top-level `signals:` map (names may carry unit suffixes, such as `probe_V`):

```yaml
signals:
  button: {from: mcu.PC13, sample: {period: 20 ms}}                  # in, level
  led1: {to: mcu.PB0, active: high, readback: true, sample: {period: 100 ms}}
  relay: {to: exp0.gpio.3, active: low}                              # out, bool
  sense: {at: exp0.gpio.4, modes: [in, out], initial: in, sample: {period: 50 ms}}
  probe_V: {from: adc0.ch.0, unit: V, sample: {period: 200 ms}}
  temp:
    from: adc0.ch.0
    unit: degC
    convert:
      - divider: {r_top: 10 kohm, r_bottom: unknown, v_ref: 2.048 V}
      - ntc_beta: {r0: 10 kohm, t0: 25 degC, beta: 3950 K}
    filter: {ewma: {alpha: 1/8, max_step: 2 K}}
    range: [-40 degC, 125 degC]
    sample: {period: 1 s}
```

<a name="io-016-02" href="#io-016-02">IO-016-02</a> **Direction** is fixed by the channel key and is the C++ handle type:
`from:` is `in` (`InputRef<T>`), `to:` is `out` (`OutputRef<T>`), and `at:`
is `inout` (`InoutRef<T>`), which also needs `modes: [in, out]` and
`initial: in` (an inout signal starts as an input; switch it with
`set_mode(out, value)`) and a provider declaring `switchable: true`. An
explicit `direction:` must agree.

<a name="io-016-03" href="#io-016-03">IO-016-03</a> **Start levels and on-chip pins first.** A GPIO output may declare
`initial:`, the level it is driven to at startup: `on` or `off` for a bool
signal, `high` or `low` for a level signal. On-chip (MCU) lines are set up
before any device initializes: their line modes, inout initial modes and
start levels are applied first (`Signals::init_early()`), so board and
fixture pins, such as a device's power switch or reset line, are in order
before devices are probed. An output with a start level may add `settle:`
(up to 100 ms), and devices wait for the longest settle before they
initialize, for a supply and its pull-ups to rise:

```yaml
signals:
  exp0_power: {to: mcu.PG8, active: high, initial: on, settle: 10 ms}
```

<a name="io-016-04" href="#io-016-04">IO-016-04</a> Signals on device channels (an expander pin) start after their provider,
as before. Outputs without `initial:` are not driven until written.

<a name="io-016-05" href="#io-016-05">IO-016-05</a> **Kinds** (one native C++ type each, never through a float):

| ID | Channel | Kind | C++ type |
| --- | --- | --- | --- |
| <a name="io-016-06" href="#io-016-06">IO-016-06</a> | GPIO line without `active:` | `level` | `io::gpio::Level` |
| <a name="io-016-07" href="#io-016-07">IO-016-07</a> | GPIO line with `active: low` or `high` | `bool` | `bool` (true is asserted) |
| <a name="io-016-08" href="#io-016-08">IO-016-08</a> | `analog-in`, no `unit:` or `convert:` | `int` (signed codes) or `uint` | `std::int32_t` / `std::uint32_t` |
| <a name="io-016-09" href="#io-016-09">IO-016-09</a> | `analog-in` with `unit:` (and optional `convert:`) | `quantity` | `io::units::Quantity<D>` (SI float) |

<a name="io-016-10" href="#io-016-10">IO-016-10</a> An explicit `kind:` that contradicts this is an error. The pipeline input is
volts when the channel declares `bits` and `full_scale` (code × full scale /
2^(bits−1) for signed channels, 2^bits otherwise), otherwise the raw code.

<a name="io-016-11" href="#io-016-11">IO-016-11</a> **Other keys:** `sample: {period}` (required for `in` and `inout`, and for
`readback`); `readback: true` (outputs; the provider must declare
`readback`); `mode:` (a line mode applied by the signal layer: `input`,
`pull_up`, `pull_down` for inputs, `output` or `open_drain` for outputs;
pulls need an immediate line); `range: [low, high]` in the signal's unit;
`filter:`; `shared: true` (inputs sharing a channel); `when:`, `optional:
true`, `renamed_from:` and `description:`.

<a name="io-016-12" href="#io-016-12">IO-016-12</a> **Conversions and filters** come from `lib/io/conversions.yaml`: `linear`
(gain, offset), `scale` (factor), `divider` (r_top, r_bottom, v_ref; exactly
one resistor is `unknown`), `ntc_beta` (r0, t0 absolute, beta), and the
filter `ewma` (alpha, max_step). Signatures may use dimension variables (`X`,
`Y`, and `S` for a filter's signal dimension) that the input and arguments
bind. Each stage is generated as a structural aggregate of SI floats and the
pipeline as `io::convert::Run<Stage{...}, ...>` (`lib/io/convert.hpp`),
which `static_assert`s that each stage's input is the previous output.

<a name="io-016-13" href="#io-016-13">IO-016-13</a> **Views** are read-only extras the handle type carries (`views::…` flags):
`raw` (the channel code) and `volts` for analog inputs with full-scale
metadata, `floating` for quantities, `level` for `bool` (before polarity),
and `readback` for outputs that declare it. `read_volts`, `read_raw`,
`read_level` and `read_back` compile only on handles with that view, and
writing an input does not compile.

<a name="io-016-14" href="#io-016-14">IO-016-14</a> **Generated code.** With signals, `io.hpp` adds `kSignals` (an
`io::SignalInfo` per signal), `gen::signals::<name>` handles, and in `Io` the
provider channels (`Mcu::line<'C', 13>()`, `exp0.pin(3)`, `adc0.channel(0)`),
the signal state and `io::Signals<Platform> signals`. The runtime calls
`signals.init_early()` before any device initializes (on-chip lines, then the
longest `settle`), `signals.init()` after every provider initialized (the
other signals' line modes, inout initial modes and start levels) and
`signals.tick(now)` after the providers each 1 ms.

<a name="io-016-15" href="#io-016-15">IO-016-15</a> **`io::Signals`** (`lib/io/signal.hpp`), task context only:
- <a name="io-016-16" href="#io-016-16">IO-016-16</a> **Reads.** `read(ref)` returns `Sample<T>{status, last}`. `status` is the
  most recent attempt (`ok`, `not_attempted`, `device_error`,
  `out_of_range`, `absent`, `inactive`); `last` is the most recent success
  with its age at the moment of `read()`, measured from the capture time the
  provider reports. A never-read signal has no `last`, so no value and no
  age (D7). A failing channel keeps `last`, which keeps ageing. An
  out-of-range value sets the status without replacing `last`; the raw view
  still shows it.
- <a name="io-016-17" href="#io-016-17">IO-016-17</a> **Sampling.** Each due signal is acquired on the tick: an MCU line by one
  register read, an expander pin from its provider's sample cache, an
  analog channel by `request()` and a later `result()`. A busy converter, or
  a conversion rejected as busy because the bus is leased (`io scan`), is
  retried on the next tick.
- <a name="io-016-18" href="#io-016-18">IO-016-18</a> **Writes.** `write(ref, value)` on an MCU line sets the level and, the
  first time, configures the line as an output, level first. On a deferred
  pin it is a request: `read()` keeps the last confirmed value and
  `pending()` is true until the provider confirms. An output never written
  has no `last` and stays at its hardware reset state.
- <a name="io-016-19" href="#io-016-19">IO-016-19</a> **Modes.** `set_mode(ref, Mode::in)` and `set_mode(ref, Mode::out,
  value)`; `out` without a value is `invalid_argument`. A second request
  while one is pending is `busy`. `mode(ref)` returns `{commanded,
  confirmed}`. A confirmed change clears `last`. `write` in `in` mode is
  `wrong_mode`.
- <a name="io-016-20" href="#io-016-20">IO-016-20</a> **Untyped access.** `read_any`, `write_any`, `set_mode_any` use
  `io::Value`, a `std::variant` of the native kinds (`QuantityValue` holds
  SI). A kind mismatch or an input is `invalid_argument`.

<a name="io-016-21" href="#io-016-21">IO-016-21</a> **Console** (`io` module):
- <a name="io-016-22" href="#io-016-22">IO-016-22</a> `io signals` lists every signal with ID, direction, kind and last value.
- <a name="io-016-23" href="#io-016-23">IO-016-23</a> `io read <signal>` prints the value in its display unit, its age and the
  last attempt's status (`probe_V: 1.63050 V, 43057 us old (last attempt
  ok)`, or `never read (not_attempted)`), plus readback and mode where they
  apply.
- <a name="io-016-24" href="#io-016-24">IO-016-24</a> `io write <signal> <value>` takes `low`/`high` for levels and
  `true`/`false` (or `on`/`off`, `1`/`0`) for bools.
- <a name="io-016-25" href="#io-016-25">IO-016-25</a> `io mode <signal> [in | out <value>]` shows or sets an inout mode.
- <a name="io-016-26" href="#io-016-26">IO-016-26</a> `io stats` adds each input's achieved sample rate against its declared one.

<a name="analog-outputs"></a>
<a name="io-017"></a>

### IO-017 Analog outputs

<a name="io-017-01" href="#io-017-01">IO-017-01</a> An `analog-out` channel (interface capabilities `bits`, `full_scale`,
`readback`; exclusive) takes `to:` signals only:
- <a name="io-017-02" href="#io-017-02">IO-017-02</a> without `unit:` the kind is `uint`: raw codes, rejected above
  `2^bits − 1`;
- <a name="io-017-03" href="#io-017-03">IO-017-03</a> with `unit:` it is a quantity. The pipeline runs from the signal's unit to
  the channel's volts (the reverse of an input), and must end in voltage. A
  written value outside `range:` is rejected, as is one whose code would be
  negative or above the maximum: values are never clamped. The code is
  `round(volts / (full_scale / 2^bits))`.
- <a name="io-017-04" href="#io-017-04">IO-017-04</a> `readback: true` (with `sample: {period}`) reads the code back through the
  inverse pipeline, so every stage must declare `inverse` in
  `conversions.yaml`. `read()` keeps the last confirmed commanded value;
  `read_back()` shows the quantized observed one.

```yaml
devices:
  dac0: {compatible: microchip/mcp4728, bus: i2c1 @ 0x60, gain: 2, full_scale: 4.096 V}
signals:
  valve_pct:
    to: dac0.ch.0
    unit: percent
    convert: [{linear: {gain: (1.7288 V - 0.4 V) / 100 percent, offset: 0.4 V}}]
    range: [0 percent, 100 percent]
    readback: true
    sample: {period: 100 ms}
```

<a name="io-017-05" href="#io-017-05">IO-017-05</a> `io::analog::Out` (`lib/io/analog.hpp`) is a deferred handle: `write(code)`
records a request, `pending()` is true until hardware holds it, and
`readback()` is the code last read back. `io write <signal> <value>` takes a
code for `uint` signals and a decimal in the display unit for quantities.

<a name="io-017-06" href="#io-017-06">IO-017-06</a> **`drivers::Mcp4728<Platform>`** (`microchip/mcp4728`):
properties `vref` (`internal` or `vdd`), `gain` (1 or 2) and `full_scale`
(2.048 V × gain with the internal reference, VDD otherwise; the checker
does not cross-check it against `vref` and `gain`). Its tick reads the
24-byte register stream and checks every header (channel, register select,
address bits) before trusting the device, sends one multi-write of every
channel whose commanded code differs from hardware (reference and gain bits,
power-down off, immediate update), and reads back every 100 ms. A failure
faults it, forgets what hardware holds and retries after 100 ms; recovery
(or `invalidate()`) re-applies the commanded codes. A channel never written
keeps its power-on value. EEPROM writes, address programming (which needs
LDAC timing) and power-down are not implemented; LDAC must be held low.
There is no MCP4728 on the fixtures: it is covered by the checker and host
tests only.

<a name="io-017-07" href="#io-017-07">IO-017-07</a> **The STM32 console example's signals:** both board descriptions declare `button`
(B1 on PC13, `level`, every 20 ms) and `led1`–`led3` (LD1–LD3, `bool`, active
high, readback every 100 ms); `board button` and `board led` still drive the
same pins directly. The H563 bench fixture (`bench-h563.io.yaml`) adds
`probe_V` (the MCP3425 in volts, every 200 ms), which replaced the `adc`
module's `adc sample`. On the 80 kHz I2C1, one MCP3425 sample costs 6.525 ms of bus time
(3.3% at 200 ms). The `io` runtime is now part of every console example build.

<a name="remote-bus"></a>
<a name="io-018"></a>

## IO-018 Remote bus

<a name="io-018-01" href="#io-018-01">IO-018-01</a> A board serves its I2C bus and some MCU lines to other boards over UDP, and
uses theirs as ordinary providers (design: "Tasuki remote-bus protocol").
The two-board bench describes both halves in its fixtures
(`targets/fixtures/pair-h563.io.yaml`, `pair-h755.io.yaml`); the nodes imply
the `remote-bus` feature.

```yaml
devices:
  net: {compatible: tasuki/lwip, instance: ETH, optional: true, when: features has net}
  serve563: {compatible: tasuki/remote-bus-server, name: h563, net: net @ 5701, i2c: i2c1, line0: mcu.PG4}
  # on the other board:
  h563: {compatible: tasuki/remote-bus, server: h563, rate: 80 kHz, net: net @ 5702, auto_reset: off}
  radc: {compatible: microchip/mcp3425, bus: h563 @ 0x68}
signals:
  remote_V: {from: radc.ch.0, unit: V, sample: {period: 200 ms}}
  remote_led: {to: h563.gpio.0, active: high, readback: true, sample: {period: 100 ms}}
```

<a name="io-018-02" href="#io-018-02">IO-018-02</a> **Datagrams.** `net::Datagram` (`lib/net/datagram.h`) is a socket handle
with no lwIP dependency, used in the network service's task context.
The lwIP node, `tasuki/lwip` (`net::UdpSockets`), gives each consumer a socket bound to
its port (the `datagram` interface, keyed by port), bound once the default
interface is up with an address, closed when it goes away, with a bounded
receive queue (two datagrams of up to 1280 bytes). IP fragmentation is off,
so a datagram must fit one frame.

<a name="io-018-03" href="#io-018-03">IO-018-03</a> **Wire format, version 1** (`lib/io/remote/protocol.hpp`, little-endian):
`version u8 | kind u8 | flags u8 | session u16 | seq u16 | port u16 | op u8 |
len u16 | payload | trailer_len u8 | trailer | crc32 u32`. Kinds are request,
reply, discover and announce; operations are describe, xfer (an action list
of writes with their bytes and reads with their lengths, on one address),
probe, reset, gpio_write, gpio_read and gpio_direction. A reply's first
payload byte is a `hal::Status` value, or a protocol error (`unsupported`,
`unknown_port`, `bad_request`). Version 1 sends `flags = 0` and no trailer;
a request or discover with either is answered `unsupported`, before anything
else in it is acted on (D3: the reserved authentication placeholder). `tools/tasuki_io/remote.py` is the reference;
`tests/io_remote/vectors.txt` holds frames both codecs must agree on.

<a name="io-018-04" href="#io-018-04">IO-018-04</a> **`io::RemoteBusServer`** (`tasuki/remote-bus-server`), a generated member:
- <a name="io-018-05" href="#io-018-05">IO-018-05</a> Port 1 is the served I2C bus, taken `whole` (any address, through
  `transfer(address, ...)`, under the bus lease); port 2 the served lines,
  `line0` to `line3` (MCU lines; a direction request latches the level
  before enabling the driver).
- <a name="io-018-06" href="#io-018-06">IO-018-06</a> It answers a broadcast discover carrying its `name` with an announce, and
  describe with its ports, the bus rate and 1024-byte limits.
- <a name="io-018-07" href="#io-018-07">IO-018-07</a> One outstanding request per port: a new sequence number while one is in
  flight is answered `busy`, a repeat of the last answered one gets the
  cached reply, so a retransmission never replays a write. A bus busy with
  another local client is retried for 20 ms.
- <a name="io-018-08" href="#io-018-08">IO-018-08</a> Its session is chosen from the clock at the first tick, so it changes
  across resets.

<a name="io-018-09" href="#io-018-09">IO-018-09</a> **`io::RemoteBus`** (`tasuki/remote-bus`), a generated provider of the
server's I2C bus (`device<Index>`, probe, reset, so `io scan/reset` work)
and four deferred lines (`pin(i)`):
- <a name="io-018-10" href="#io-018-10">IO-018-10</a> **Link.** A state machine discovers the server by broadcast (or uses
  `address`), checks the describe reply's I2C rate against `rate`, and is up
  until three requests in a row expire or a reply carries a new session.
  `faulted()` is true while down; the runtime's readiness generation then
  invalidates consumers. Recovery is its own, so nodes set `auto_reset: off`.
- <a name="io-018-11" href="#io-018-11">IO-018-11</a> **Transfers.** `start()` (task or interrupt context) checks 16 actions and
  1024 bytes each way, then returns ok, `busy` or `unavailable`. The tick
  sends it and retransmits with the same sequence number every 30 ms. The
  deadline is the driver's timeout (or the HAL estimate) plus 50 ms from
  acceptance; at expiry the status is `timeout`, or `uncertain` when the
  request carried a write and was sent. A server restart ends the request
  in flight the same way.
- <a name="io-018-12" href="#io-018-12">IO-018-12</a> **Completion** is delivered in interrupt context: the tick copies reply
  bytes into the caller's buffers and arms a 1 µs scheduler timer, whose
  callback (the HAL interrupt domain) calls the consumer.
- <a name="io-018-13" href="#io-018-13">IO-018-13</a> **Lines** are requests flushed one per round trip; read() returns the last
  sample, refreshed every 20 ms for lines in use. After a restart the last
  commanded direction and level are re-applied.
- <a name="io-018-14" href="#io-018-14">IO-018-14</a> `io stats` adds its round trips (count, average, maximum).

<a name="io-018-15" href="#io-018-15">IO-018-15</a> `hal::Status` gains `unavailable` (not ready, link down) and `uncertain` (a
write may or may not have arrived); drivers must not blindly replay an
`uncertain` transaction.

<a name="io-018-16" href="#io-018-16">IO-018-16</a> **The STM32 console example** (feature `remote-bus`, which needs `net`): each board
serves its I2C1 and LD3 (so its `led3` signal is absent) on UDP 5701, and
uses the other's from 5702. The H755 reads the H563's MCP3425 as `remote_V`
and drives the H563's LD3 as `remote_led`; the H563 drives the H755's SSD1306
with a second `display` module and the H755's LD3 as `remote_led755`.
Measured on the LAN fixture (2026-11-27): remote and direct MCP3425 medians
equal (1.630500 V); round trips H755→H563 average 3.4 ms (max 6 ms), H563→H755
with 129-byte panel pages average 5.1 ms (max 18 ms).

<a name="not-yet-implemented"></a>
<a name="io-019"></a>

## IO-019 IO implementation limits

<a name="io-019-01" href="#io-019-01">IO-019-01</a> The following are designed in
[io.md](../design/io.md#original-design-intent-not-yet-built) but not
implemented, and no current check enforces them:
- <a name="io-019-02" href="#io-019-02">IO-019-02</a> **Generated consumers (partly):** the expander and the MCP3425 are
  generated; the SSD1306 is still constructed by an application module from
  a generated device handle.
- <a name="io-019-03" href="#io-019-03">IO-019-03</a> **Remote bus:** SPI serving (`RemoteSpi`), signed or authenticated frames
  (the reserved trailer), serving expander pins, and serving more than one
  bus per server.
- <a name="io-019-04" href="#io-019-04">IO-019-04</a> **Runtime variables at runtime:** check 9 enumerates them, but nothing yet
  latches a runtime variable's value at init or makes nodes absent from it.
- <a name="io-019-05" href="#io-019-05">IO-019-05</a> **Signals:** exclusive groups and configurable channels, the `enum` kind,
  synthetic signals, the `scale:` float view of raw codes, calibration
  stages, signal overlays, signals inside components, and autonomous
  (provider-pushed) sampling.
- <a name="io-019-06" href="#io-019-06">IO-019-06</a> **Byte streams:** additional UART streams beyond the board-selected console port, line
  settings (`configure`), flow control, RS-485 direction, serial devices
  (a GPS, Modbus), and serving a stream over the remote bus.
- <a name="io-019-07" href="#io-019-07">IO-019-07</a> **Transfer splitting and capability queries:** the binding `chunk`
  field and `Device::capabilities()`. Drivers state fixed
  `max_write`/`max_read` requirements today.
- <a name="io-019-08" href="#io-019-08">IO-019-08</a> **Serialization domains:** `device.lease()` and checker-computed domains.
  Leases are per I2C provider (`acquire`/`release`), and the sampling
  budget (check 11) is per bus.
- <a name="io-019-09" href="#io-019-09">IO-019-09</a> **Sampling plan:** signals are polled when due on the 1 ms tick; there is
  no generated, load-balanced plan, and `io.age(id)` is not provided (use
  `Sample::last->age`).
- <a name="io-019-10" href="#io-019-10">IO-019-10</a> **Readiness and recovery:** the `initializing` and `degraded` health
  states and per-node `Readiness` values, readiness-change events,
  failure-counting recovery (`recovery: {after_failures, ...}`) with
  failure attribution, and deadline allowances computed from declared
  `latency` capabilities (the remote bus adds a fixed 50 ms).
- <a name="io-019-11" href="#io-019-11">IO-019-11</a> **Resource claims:** DMA streams and IRQ vectors are not claimed by
  check 7.
