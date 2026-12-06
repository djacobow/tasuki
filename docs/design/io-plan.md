# Tasuki IO layer: implementation plan

Status: phases 0 to 6 **done** (2026-11-27); each phase records its outcome
and its deviations from the steps as written. This plan implements
[the IO design](io.md).
Phase numbers match the design's [Phasing](io.md#phasing) section; this
document breaks each phase into commits, tests and exit criteria.

## Contents

- [Ground rules](#ground-rules)
- [Decisions](#decisions)
- [Phase 0: land the design](#phase-0-land-the-design)
- [Phase 1: language and checker](#phase-1-language-and-checker)
- [Phase 2: generated composition for existing I2C devices](#phase-2-generated-composition-for-existing-i2c-devices)
- [Phase 3: GPIO, readiness and bit-banged I2C](#phase-3-gpio-readiness-and-bit-banged-i2c)
- [Phase 3a: NCA9555 (when connected)](#phase-3a-nca9555-when-connected)
- [Phase 4: signal layer](#phase-4-signal-layer)
- [Phase 5: remote bus](#phase-5-remote-bus)
- [Phase 6: byte streams](#phase-6-byte-streams)
- [Cross-cutting work](#cross-cutting-work)
- [Hardware available](#hardware-available)
- [Risks](#risks)

## Ground rules

- **Each phase ends shippable.** Every phase leaves `main` with all tests,
  format and lint passing, both ARM boards building, and the existing HIL
  cases still passing. No phase leaves a half-migrated example behind.
- **One commit per numbered step**, unless a step is trivially small. Each
  commit body carries the validation summary that AGENTS.md requires.
  Host tests, ARM builds, programming-plan checks and hardware testing are
  reported separately, and any hardware gap is stated.
- **Tests before migration.** New library code lands with host tests
  (Catch2 for C++ under `tests/io*/`, pytest for Python under
  `tests/io_check/`) before any example depends on it.
- **The spec follows the code.** A new owning spec, `docs/spec/io.md`, is
  created in phase 1 and grows with each phase. It is added to the PROJECT.md
  specification map. `io.md` stays the design rationale; the spec states the
  contracts that are actually implemented.
- **No real OTP writes, and no SD writes outside the existing opt-in
  cases.** HIL runs follow the existing harness rules.
- **No backward compatibility (P4).** When the IO layer replaces an API,
  delete the old one, along with its docs and tests, in the same phase. There
  are no deprecation shims or aliases, except the temporary command names
  P2 keeps for HIL verification.

## Decisions

Decided 2026-11-26.

| # | Question | Decision |
| --- | --- | --- |
| P1 | YAML parser for the checker | **A strict-subset parser using only the Python standard library.** It covers block and flow mappings and sequences, plain and quoted scalars, and comments. Anchors, aliases, merge keys, tags, implicit typing and duplicate keys are rejected. The scope is frozen in `docs/spec/io.md`, and every rejected construct is tested. If it proves inadequate, a pinned PyYAML or ruamel.yaml front end can replace it behind the same IR. |
| P2 | Console command compatibility | **Keep `i2c scan/reset/stats` until phase 3's HIL passes, and `adc sample` until phase 4's signal comparison passes**, so each migration is verified against unchanged expectations. Then remove them, and switch the HIL tests to `io ...`. This is a validation aid, not a compatibility promise. |
| P3 | How a remote-bus client finds its server | **UDP broadcast discovery by node name**, with a configured IP as an override, because the fixture boards use DHCP. |
| P4 | Old HAL wiring helpers | **Remove `hal::Registry`, `hal::BusRegistry` and `hal::I2cModule`** once the IO layer replaces them. Backward compatibility is not a goal while the project is this immature: APIs may change freely when something better replaces them. |

## Phase 0: land the design

1. Commit `docs/design/io.md` and this plan. Link both from
   `docs/design/` and `TODO.md`, and add an "IO layer" section to `TODO.md`
   with one checkbox per phase.

**Exit:** the design and plan are reviewed and committed. No code.

## Phase 1: language and checker

**Goal.** A checker that validates real descriptions of both Nucleo console
builds and fails with compiler-style errors. No C++ is generated yet.

**Layout.**

```
tools/tasuki_io/              # Python package, standard library only (not `io`: avoids shadowing the stdlib module)
  cli.py                      # entry point, run as `python3 tools/io_check.py check|report|list-bindings`
  yaml_strict.py              # strict-subset parser with locations
  diagnostics.py              # Diagnostic(file, line, col, message, notes)
  units.py                    # quantities, dimensions, exact rationals
  expr.py                     # pure expression evaluator
  bindings.py                 # binding + interface loading and schema checks
  resolve.py                  # includes, components, overlays, when:, IR
  checks/                     # one module per numbered check
  ir.py                       # the IR dataclasses
lib/io/
  interfaces.yaml  units.yaml  schema/binding.schema.json  meson.build
tests/io_check/               # pytest: good/bad description pairs, golden errors
```

**Steps.**

1. **Strict YAML parser and diagnostics.**
   - Location-carrying nodes.
   - Rejects anchors, aliases, merge keys, tags, duplicate keys and tabs.
   - Every scalar is a string; typing comes from bindings.
   - Tests include a corpus of rejected inputs, each with its expected
     `file:line:col`.
2. **Units and expressions.**
   - `lib/io/units.yaml` with SI base dimensions plus the units used in
     the design (Hz, s, V, A, ohm, K, degC, Pa, percent, bytes).
   - Quantity literals (`100 kHz`) and the pure expression language,
     evaluated with `fractions.Fraction`.
   - Tests cover dimension errors, overflow, division by zero, and
     unknown units.
3. **Interfaces and bindings.**
   - `lib/io/interfaces.yaml` defines `i2c`, `spi`, `gpio-in`, `gpio-out`,
     `gpio` and `analog-in`, with attachment schemas, capability vocabularies
     and comparison rules.
   - A binding loader that checks bindings themselves. The published JSON
     Schema is for editor support; the checker does not need `jsonschema`.
   - Discovery from the directories of the selected Meson dependencies.
     Duplicate compatibles are an error.
4. **First bindings and MCU resource tables.**
   - Bindings are embedded as YAML block comments in the headers they
     describe.
   - `platform/stm32/bus/driver.h` embeds `st/stm32-i2c` and `st/stm32-spi`.
   - `lib/drivers/mcp3425.h` and `lib/drivers/ssd1306.h` embed their parts.
   - `platform/stm32/families/stm32h5/platform.h` and `platform/stm32/families/stm32h7/platform.h` embed
     `st/stm32h563zi` and `st/stm32h755zi`: valid pin names and peripheral
     instances only (decision D1). These moved to the chip descriptions in
     `targets/chips/` later (docs/design/targets.md).
5. **Resolution to IR.**
   - Includes, components with typed parameters, labels and scoping,
     explicit overlays, and build-time `when:` predicates.
   - Every IR value records its source location and the overlays that
     touched it.
6. **Checks 1 to 7.**
   - Parse, schema, resolve, typing, graph with provider-first order,
     capabilities with `chunk`, and resources with multiplicity, address
     spans and optional ports.
   - Each check has at least one passing and one failing golden case.
7. **Check 12 and `io.lock`.**
   - ID allocation, retirement, `renamed_from:` and the `--update-lock` flow.
   - Signals are not implemented yet, so this step covers node IDs only.
     Signal IDs follow in phase 4 with the same code.
8. **Real descriptions.**
   - `platform/stm32/boards/nucleo-h563zi/board.io.yaml` and `nucleo-h755zi-q/board.io.yaml`.
   - `examples/stm32_console/app.io.yaml`, using `when: features has
     i2c-adc` and `features has ssd1306` to reproduce today's hard-coded
     `{0x68, 0x3c}` table.
   - A test asserts that the IR's I2C1 attachments equal the C++ table, so
     the two cannot drift before phase 2 replaces the table.
9. **Meson and CI.**
   - A `custom_target` runs `check` and writes `io_report.txt`, with a
     depfile listing every description and binding.
   - `io_report.txt` is the first generated output, so it introduces the
     shared provenance header (see the design's
     [generated code](io.md#generated-code) section). The header names the
     generator and lists every input path, from the same list as the
     depfile. A test checks that the header list equals the depfile's.
   - It is wired into the STM32 example build, so a broken description
     fails `meson compile`.
   - `tests/io_check` is registered as a `unit` suite test, following
     `tests/programming`.
   - CI gets nothing new: the existing host and ARM jobs run it.
10. **Spec.** Create `docs/spec/io.md` covering the language, bindings and
    the checks implemented so far, and add it to the PROJECT.md
    specification map.

**Exit criteria.**
- `meson test` covers the checker on host.
- Both ARM console builds run the checker and fail on a seeded error. This is
  checked by a test that copies a description and introduces an address
  collision.
- No firmware change.

**Validation:** host tests, both ARM builds. Hardware: none needed, since
firmware is unchanged.

**Phase 1 outcome (2026-11-26).** Done; see [docs/spec/io.md](../spec/io.md).
Deviations from the steps above, all reflected in the design document:
- Bindings are YAML block comments inside the driver headers, not separate
  files (review request).
- Compatibles are written `vendor/part`, because a comma splits values in
  YAML flow mappings.
- Line indexes are written `gpio.2`, because brackets need quoting in flow
  mappings.
- Include paths may use `$board`-style build variables.
- A locked path absent from a build is not an error, because one lock serves
  both boards.
- The checker package is `tools/tasuki_io`, which avoids shadowing Python's
  `io` module.
- Graph outputs (`io.dot`, `io.mmd`, optional `io.svg`) were added on
  request.
- The provenance header lists the inputs used; the depfile lists every input
  scanned.

## Phase 2: generated composition for existing I2C devices

**Goal.** The console's I2C wiring comes from the description. Firmware
behavior and the HIL results are unchanged.

**Steps.**

1. **`lib/io` runtime skeleton.**
   - `io::Health`, `io::Readiness`, the node concept (passive constructor,
     `readiness()`, `tick(now)`).
   - The `io::Runtime<Topology, Nodes...>` module: provider-first `init`,
     ordered tick, readiness snapshot, with no recovery yet.
   - Host tests with fake nodes: ordering, init failure rollback, and
     construction-order independence (file-scope instances).
   - Port `BusRegistry`'s guarantees into `io::Runtime::init()`:
     validate everything before touching hardware, run all-or-nothing init
     with rollback of providers already initialized, and report the failing
     entry. Move its tests from `tests/hal/hal.cpp` to `tests/io/`.
     *Superseded in phase 6:* init isolates failures instead. A node whose
     validate or init fails is left down with health `faulted`, every node
     that depends on it (through the generated edges) is left down with
     health `down` and is never initialized, and every other node
     initializes; nothing already initialized is rolled back. The failed
     node's own controller is responsible for quiescing its partial setup.
     `tests/io/runtime.cpp` covers this, including `shutdown()`.
2. **Board provider wrappers.**
   - Move `app::I2cBus` from `examples/stm32_console/i2c_probe.hpp` into a
     reusable `board::I2c1` per Nucleo under `platform/stm32/boards/<board>/`.
   - Its device count and address table become template parameters that
     the generator supplies (`std::array<I2cConfig, N>`), instead of the
     literal `{{0x68}, {0x3c}}`.
   - The task-time lease stays as is. It becomes a domain lease in phase 3.
3. **Driver adaptation.**
   - `drivers::Mcp3425` and `Ssd1306` gain a `Config` struct and the node
     interface (`readiness()`, `tick()`).
   - Their public APIs may change where the node interface makes that
     cleaner. `AdcProbe`, `Display` and their tests are updated in the same
     commit.
   - Driver behavior must not change. `tests/mcp3425` and `tests/ssd1306`
     keep every existing case, with only construction code adapted.
4. **Generator.**
   - `tasuki_io gen-cpp` reads only the IR and emits `io_config.hpp` (configs,
     topology tables, init order) and `io_composition.hpp` (the `gen::Io`
     aggregate).
   - Both headers start with the provenance header.
   - Golden-file tests for the generated text.
   - A compile test that instantiates the generated aggregate on host with
     fake providers.
5. **`io` commands.**
   - `io tree`, `io stats [node]`, `io scan <port>` and `io reset <node>`,
     implemented in `io::Runtime` over any `i2c` provider.
   - `i2c scan/reset/stats` remain, as thin aliases (decision P2).
6. **Migrate `examples/stm32_console`.**
   - The `i2c-bus`, `i2c-adc` and `ssd1306` feature entries become one
     `io` entry (`gen::Io io{platform};`, module `io.runtime`).
   - `AdcProbe` and `Display` take their device handles from `io`.
   - The IRQ source `irqs/i2c.cpp` keeps routing to the board wrapper.
7. **Remove `hal::Registry` and `hal::BusRegistry`** (P4). Today only
   `tests/hal/hal.cpp` and `docs/guides/spi-i2c.md` use them. The duplicate-identity,
   duplicate-CS and duplicate-address rules now live in checker check 7, with
   runtime backstops in the providers.
8. **Docs.** Update the spec, `docs/guides/spi-i2c.md` (wiring now generated),
   `docs/reference.md` (build features), and add a tutorial,
   `docs/tutorial/05-io.md`: describe a board, check it, use a device.

**Exit criteria.**
- The host, ASan/UBSan, TSan, fake and logging-disabled suites pass.
- Both H563/H755 standalone and A/B builds and the starter builds pass.
- HIL passes unchanged: `tests/hil/nucleo-h563zi/test_i2c.py` (scan, 30
  conversions, recovery) on H563, and the SSD1306 cases on H755.
- `io tree` and `io scan i2c1` are checked by hand on both boards and
  recorded in the commit.

**Phase 2 outcome (2026-11-26).** See
[generated code and runtime](../spec/io.md#generated-code-and-runtime).
Deviations from the steps above:
- **Generated code wires providers, not consumers.** The generator builds the
  I2C controller and its device table and emits `k<Device><Port>` indexes.
  `AdcProbe` and the display module still construct their drivers from those
  handles, so `Mcp3425` and `Ssd1306` need no node interface yet. Generating
  consumer drivers waits until a driver needs readiness or recovery
  (phase 3).
- **`io scan`/`io reset` move to phase 3** together with removing
  `I2cModule`. Phase 2 adds `io tree` and `io stats`; `I2cModule` keeps the
  scan/reset commands but no longer initializes buses.
- **Board traits are named `board::io::<instance>Traits`,** because CMSIS
  defines `I2C1` as a macro.
- **Rate cross-check.** The description's rate is a template argument that
  must equal the traits' TIMINGR-derived rate (a `static_assert`).
- **Feature gate.** I2C1 is gated by an overlay on `i2c-adc`/`ssd1306`, so
  builds without them never touch the peripheral.

**Pulled forward from phase 3 (2026-11-26),** when the NCA9555 was
connected:
- `io scan [bus]` / `io reset [bus]` over every I2C provider, and startup
  recovery, now live in `io::Runtime`. `I2cModule` keeps only the
  I2C1-specific `i2c` commands until step 8 below.
- I2C4 on the H755 (`I2C4Traits`, feature `nca9555`).
- `optional: true` devices are pruned when unused, so board files can
  describe every bus.

## Phase 3: GPIO, readiness and bit-banged I2C

**Goal.** Line classes, readiness generations and recovery, and the first
bridge provider, validated on hardware without rewiring.

**Steps.**

1. **`gpio::Line`.**
   - Interface and contexts table as in the design.
   - The STM32 implementation, `platform/stm32/gpio.h`: `BSRR`/`IDR`, with
     task-only `configure()`.
   - A fake line with a shared-wire model (open-drain wired-AND) for host
     tests.
   - Reimplement `I2cRecoveryPins` over `gpio::Line`. The existing recovery
     host suite must pass unchanged.
2. **`gpio::Pin` and `gpio::Group`.**
   - The deferred shadow model, `pending()`, generations, and
     re-application of the commanded state.
   - The Line-to-Pin adapter, and `request_direction`.
   - A fake deferred expander (latency and failure injection) for host
     tests.
3. **Binding and check 8.**
   - `platform/stm32/gpio.h` embedding `st/stm32-gpio` (immediate,
     switchable).
   - Check 8 with golden cases, for example a chip select on a deferred pin.
4. **Readiness generations and recovery.**
   - Implemented in `io::Runtime`: failure attribution, consecutive
     counters, `recovery:` policy and backoff, upstream-first recovery, and
     driving consumers `down` before `reset()`.
   - Host tests use fake providers that fail on schedule.
5. **Domain leases.**
   - The checker computes serialization domains, and `device.lease()`
     returns the right one.
   - The console's existing scan-versus-conversion exclusion moves onto it.
6. **`drivers::BitBangI2c`.**
   - Consumes two immediate open-drain lines and the HAL timer. It provides
     `i2c` through `Device::Operations`.
   - A `StateMachine` stepped from timer callbacks, with half-period phases
     of at least 10 µs as in bus-clear recovery, for about 10 kHz SCL
     initially.
   - It supports clock stretching (wait for SCL release within the
     deadline), START, repeated START, STOP, ACK/NACK and probe.
   - Host tests run against a simulated I2C target on fake lines: MCP3425
     register behavior, NACK, held-low SDA, and stretching timeout.
7. **Hardware path without rewiring.**
   - A build-time overlay, `examples/stm32_console/bitbang.io.yaml`, deletes
     `i2c1` and adds `bitbang0` on PB8/PB9.
   - The MCP3425 is re-pointed with one `bus:` line. Check 7 guarantees
     I2C1 and the bit-bang provider can never both claim PB8/PB9.
   - Select it with a new feature, `i2c-bitbang`.
8. **Retire the old command names** (P2, P4): delete
   `lib/hal/adapters/i2c_module.hpp` and the `i2c` aliases, then update the
   HIL tests to `io scan`/`io reset`/`io stats`. `adc sample` stays until
   phase 4. Do this only after the phase's HIL has passed with
   the old names.

**Exit criteria.**
- The host suites pass, including the bit-bang target simulation.
- Both ARM builds pass, plus an H563 build with `i2c-bitbang`.
- **HIL on H563:** the existing MCP3425 suite (scans, 30 conversions,
  interrupted-read recovery) passes over the bit-banged bus, with timing
  margins and achieved SCL recorded. The direct-bus suite still passes on
  the default build.
- **Not covered by hardware:** deferred pins on a real expander. They are
  host-tested here, and exercised on hardware through phase 3a once the
  NCA9555 is connected, and through `RemoteGpio` in phase 5.

## Phase 3a: NCA9555 (when connected)

This phase is independent of phases 4 and 5 and can be done whenever the
expander is wired up. It needs phase 3's `gpio::Pin` and readiness work.

1. **Record the fixture.** Note which board and bus the expander is on, its
   address, the pins in use and any loopback wiring in the
   [fixture section](io.md#two-board-fixture). Confirm it with a read-only
   `io scan`.
2. **Driver.**
   - `lib/drivers/nca9555.h` with its embedded binding: it consumes `i2c` and
     an optional interrupt `gpio-in`, and provides 16 deferred `gpio` pins
     that are `switchable`.
   - Coalesced flushes per port, re-application of commanded state after
     recovery, and the interrupt used to trigger a read, not as data.
   - Host tests against a simulated NCA9555 register model.
3. **HIL.**
   - Output writes with readback through the input port.
   - `inout` mode switching on an expander pin.
   - Recovery after a forced bus fault, checking that commanded outputs are
     restored.
   - If two expander pins are looped together: a write on one observed on
     the other through the deferred read path, with measured latency.
   - Once phase 5 exists, the same pins through `RemoteGpio` from the other
     board.

**Phase 3 outcome (2026-11-26).** Done, in this order:
1. expander pins (3a);
2. bit-banged I2C;
3. MCU lines;
4. readiness generations and recovery;
5. `I2cModule` removal.

Deviations from the steps above:
- **Domain leases (step 5)** are not separate: providers keep their own
  task-time lease, and single-transaction clients (the expander) take none.
  Bus tools retry `busy` instead.
- **Bit-bang hardware test** reused the existing PB8/PB9 MCP3425 fixture,
  through an overlay feature.
- **Recovery policy** is the `auto_reset` node entry. Failures are not
  attributed per consumer; a provider is recovered when it reports
  `faulted()`.

## Phase 4: signal layer

**Goal.** Typed signals on the real boards: button, LEDs and MCP3425.

**Steps.**

1. **Units in C++.** `units::Quantity<Dim, float>`, a few derived units,
   compile-time dimension checks, and host tests including negative compile
   tests through `try-compile`-style Meson checks.
2. **Conversion and filter library.**
   - `lib/io/conversions.yaml` declares signatures and inverses. The C++
     function objects live in `lib/io/convert/`.
   - A host test checks every YAML signature against the C++ types
     (generated test table).
   - Start with: `linear`, `divider`, `ntc_beta`, `scale`, and `ewma`.
3. **Signal core.**
   - Descriptors, `Reading`/`Sample` (D7), `InputRef`/`OutputRef`/`InoutRef`
     (D8), `read`/`write`/`set_mode`/`mode`/`select`, `read_any`/`write_any`
     with the `Value` variant, and the readback and raw/volts views.
   - Host tests cover every row of the design's status, mode and group
     rules, never-read signals, and mode-change clearing.
4. **Sampling plan.**
   - The generated per-domain plan and the signal-layer sampling task.
   - Check 11 (budget), with the report showing load per domain.
   - `io stats` shows achieved against declared rate.
5. **Checks 9 (full) and 10.** Runtime-variant enumeration with the 4,096
   cap, latching at init, groups and modes. Dimensional checks of the
   pipelines.
6. **Signal IDs in `io.lock`, `io.json` and the model package.**
   - `io.json` follows `lib/io/schema/model.schema.json`.
   - The Python package `tasuki_io.model` (`tools/tasuki_io/model.py`) loads
     it into typed dataclasses.
   - A round-trip test covers both.
7. **Console.** `io read <signal>`, `io write <signal> <value>`,
   `io mode <signal> [in|out <value>]`.
8. **Board signals.** Describe the user button (`level`), the LEDs (`bool`,
   `out`, readback through `IDR`) and `probe_V` (MCP3425, `quantity`, V).
   `board led`/`button` stay as they are.

**Exit criteria.**
- Host suites and both ARM builds pass.
- HIL on both boards: `io read` of the button, `io write` plus readback of
  each LED, and on H563 `io read probe_V` (unfiltered) agreeing with
  `adc sample` within 2 LSB (125 µV) on a steady input.
- After that comparison passes, `AdcProbe` and `adc sample` are deleted
  (P2, P4), and the ADC HIL case switches to `io read probe_V`.
- A test that reads a signal before its first sample gets no reading and no
  age.

**Phase 4 outcome (2026-11-27).** Done; see
[the specification](../spec/io.md#signals). On the H563, `io read probe_V`
and `adc sample` agreed on a steady 1.6305 V input (medians of ten reads
equal, within the 125 µV limit), after which `AdcProbe` was deleted and the
I2C HIL cases moved to `probe_V`. A read 7 ms after a startup recovery
showed `never read (not_attempted)` on hardware; host tests cover it
deterministically.

Deviations from the steps above:
- **Conversions** live in one header, `lib/io/convert.hpp`, not a
  `convert/` directory. Each stage is a structural aggregate of SI floats,
  so the pipeline is a template argument list (`Run<Divider{...},
  NtcBeta{...}>`) that `static_assert`s its dimension chain. The signature
  test is generated by `io_check.py signatures`.
- **The model package** is `tasuki_io.elaborated`, because
  `tasuki_io.model` is already the checker's model.
- **Sampling plan:** each signal is scheduled on its own period by the
  signal store's tick; there is no precomputed per-domain slot table.
  Check 11 computes load per bus from new `analog-in` capabilities
  (`sample_transactions`, `sample_bytes`) and the bus rate; GPIO lines cost
  nothing (register reads or provider caches).
- **Check 9** enumerates runtime variants for signals against their
  providers, but runtime variables are not yet latched by the runtime, and
  groups (and the `configurable` interface they need) are not implemented:
  no provider has configurable channels.
- **Not implemented:** groups, `enum` kind, synthetic signals, quantity
  outputs (no `analog-out` provider; added after phase 5 with the MCP4728,
  see [analog outputs](../spec/io.md#analog-outputs)), the `scale:` float view, calibration,
  signal overlays and signals in components.
- **The MCP3425** became a generated `gen::Io` member providing
  `io::analog::In`; it holds no bus lease, and a conversion rejected as busy
  during `io scan` is retried by the signal layer.
- **`io` is in every console build**, since the board signals exist on
  every board.

## Phase 5: remote bus

**Goal.** One board's MCP3425 and LEDs used by the other over Ethernet, with
the same drivers.

**Steps.**

1. **`net::Datagram`.**
   - The interface (`send`, receive callback, local and peer endpoints).
   - An lwIP UDP implementation in `lib/net`; `LWIP_UDP` is already on,
     and `MEMP_NUM_UDP_PCB` must be checked against usage.
   - A host loopback implementation.
2. **Protocol codec.**
   - `lib/io/remote/protocol.h`: frames, CRC32, operations and the reserved
     security fields (D3).
   - A Python reference encoder in `tools/tasuki_io/remote.py` for cross-checks and
     host tooling.
   - Tests: round trips, malformed frames, nonzero reserved fields rejected
     with `unsupported`, and table-driven fuzz cases.
3. **`io::CompletionRelay`.**
   - Host: the simulated interrupt.
   - STM32: choose one unused NVIC vector per family, at TIM2's priority.
     Record it in `docs/spec/stm32.md` and `platforms.md`.
   - Host tests deliver relay completions concurrently with module
     callbacks under TSan.
4. **`RemoteBusServer` module.**
   - Serves ports named in the description: one outstanding request per
     port, and a last-reply cache keyed by `seq` for duplicates.
   - Owns its leases on the local providers.
5. **`RemoteI2c` and `RemoteGpio` providers.**
   - `describe` handshake checked against the client's description.
   - Session tracking, which drives readiness generations.
   - The deadline model from the design, with `uncertain` after send, and
     delivery through `CompletionRelay`.
   - Broadcast discovery (P3).
6. **Host end-to-end.** Two `io::Runtime` instances in one test process over
   loopback datagrams, running the real MCP3425 driver against a fake
   server-side target. Cases cover timeout, duplicate, server restart and
   `uncertain`.
7. **HIL harness for two boards.**
   - `tests/hil/pair.toml.example` names both boards by ST-LINK serial
     ([fixture](io.md#two-board-fixture)).
   - Addresses are discovered with `net status` over the UART, never
     hard-coded.
   - Programming both boards reuses the existing per-board flows.
8. **HIL cases.**
   - **H755 reads H563's MCP3425 remotely.** The same 30-conversion checks
     run as the direct case, and values are compared against a direct read
     on H563.
   - **H563 drives H755's SSD1306 remotely.** The panel init and full-frame
     page writes check status and `max_write` chunking. Visual
     qualification is not claimed.
   - **`RemoteGpio`:** toggle an LED on the other board and confirm through
     readback.
   - **Server restart:** reset the server board through the debugger. The
     client goes `unavailable`, then recovers on the new session.

**Exit criteria.**
- Host suites, including TSan relay tests, pass, and both ARM builds pass.
- All four HIL cases pass on the H563 + H755 fixture, with latency per
  transaction recorded in the commit and fed back into the remote binding's
  `latency` capability.

**Phase 5 outcome (2026-11-27).** Done; see
[the specification](../spec/io.md#remote-bus). All five two-board cases pass
on the LAN fixture, with discovery by broadcast and addresses read from `net
status`. Round trips: H755→H563 3.4 ms average (6 ms max); H563→H755 with
129-byte SSD1306 pages 5.1 ms average (18 ms max). The binding's
`latency_per_transaction` capability is 2 ms, used by check 11.

Deviations from the steps above:
- **`io::CompletionRelay`** is not a dedicated NVIC vector: each client arms
  a 1 µs scheduler timer, whose callback runs in the same serialized HAL
  interrupt domain on every platform, so no vector is reserved.
- **`net::Datagram`** is a pull interface (`receive()` from a bounded queue)
  rather than a receive callback, so nothing runs inside lwIP's callbacks
  but a copy.
- **The server** owns a lease only for the length of each I2C operation, and
  serves MCU lines only (not expander pins). Each board both serves and
  uses the other's bus; `led3` gives way to the served LD3.
- **The host test** runs both boards' generated aggregates on one fake
  platform: the client's runtime under the scheduler, the server's ticked by
  a driver module (a scheduler cannot hold two `io` modules, and a fake
  platform allows one scheduler run).
- **`hal::Controller::transfer(address, ...)`** was added for forwarding.

## Phase 6: byte streams

**Goal.** UART, USB CDC and TCP are one `stream` interface
([design](io.md#runtime-byte-streams)); the description chooses the consoles,
and serial devices and bridges attach to any stream port.

**Done ahead of the phase (claims only).** Both board descriptions list
`usart3` and `usb` as claim-only nodes gated by the `uart` and `usb`
features ([spec](../spec/io.md#byte-streams)).

**Steps.**

1. **`io::stream::Stream` and the `stream` interface**, with a host loopback
   provider and a stdio provider. Host tests: atomic writes, overflow
   counting, sessions and flushing.
2. **Providers.** The STM32 U(S)ART driver behind `st/stm32-usart` (board
   traits for USART3 on both boards), USB CDC behind `st/stm32-usb`, and
   `tasuki/lwip-tcp` listeners. Each takes its logic from today's transport,
   which then goes away.
3. **One console over any subset of ports**, replacing the UART, USB and
   TCP console classes: one command source and log subscriber, a line
   editor per port. The description's `tasuki/console` node (no driver)
   reserves its ports; `io.hpp` adds `console_ports` (handles of the present
   ports), from which the composition constructs the console.
4. **Failure isolation in `io::Runtime`**: a failed node and its dependents
   stay down, everything else initializes; `io tree` shows why.
5. **A bridge, looped back by the host.** `tasuki/stream-bridge` from a TCP
   listener to the USB CDC port; the host echoes the USB serial device with
   `socat`, so TCP bytes return only through both providers and the bridge.
   Then the remote bus serving a stream port.

**Exit criteria.**
- Host suites and every ARM build pass; consoles come from the description.
- The existing UART, USB and TCP console HIL tests pass unchanged on both
  boards (they are the regression for step 3).
- On hardware: bytes through the TCP-to-USB bridge and back via the host's
  echo, a console on UART and TCP at once, and a failing IO node (an absent
  device) that leaves the console running.

**Phase 6 outcome (2026-11-27).** Steps 1 to 5 done; see
[the specification](../spec/io.md#byte-streams). The console's UART, USB and
TCP ports are generated providers under one console, and the existing UART,
USB, TCP, memory and stress HIL cases pass unchanged on both boards. The
bridge build moved 16 KiB from TCP 2000 through the USB port and the host's
socat echo and back, intact, in 0.14 s.

Deviations from the steps above:
- **The console stays hand-composed** (decided with the user): the
  description's `tasuki/console` node has `handles: true` and no driver;
  `io.hpp` gives `console_ports`, and the composition builds the console.
- **TCP listeners** are nodes on a shared `ip` port of the lwIP node
  (`tasuki/lwip`, formerly `tasuki/lwip-udp`), so the ETH instance is claimed
  once.
- **Overlays gained a build-time `when:`**, which the bridge build uses to
  give USB to the bridge instead of the console.
- **The console's line collection no longer masks interrupts**: input now
  arrives through provider rings, and masking during parsing let the H755's
  UART overrun at 1 Mbaud (found by the stress test).
- **Binding directories** are listed once, in `lib/io/bindings.txt`.
- **Not done:** the remote bus serving a stream port, other UART instances,
  line settings and flow control. Failure isolation is host-tested only; no
  fixture node fails initialization on hardware.

## Cross-cutting work

| Item | When |
| --- | --- |
| `docs/spec/io.md`, the owning spec, updated in the same commit as each contract | Every phase |
| PROJECT.md specification map and namespace table (`tasuki::io`) | Phase 1 (spec) and phase 2 (namespace) |
| `docs/spec/platforms.md`: GPIO line contract; `CompletionRelay` requirement | Phases 3 and 5 |
| `docs/spec/stm32.md`: GPIO backend; relay vector selection | Phases 3 and 5 |
| Tutorial `docs/tutorial/05-io.md`, extended per phase | Phases 2 to 5 |
| Starter pins bumped and starter builds checked (as in `3e3bf7f`) | End of each phase |
| `TODO.md` IO section checkboxes and validation notes | Every phase |
| `fundamentals.md` note: generated `gen::Io` aggregate as the F5-compliant pattern | Phase 2 |

## Hardware available

| Need | H563 | H755 |
| --- | --- | --- |
| I2C device | MCP3425 @ 0x68 on I2C1 (PB8/PB9) | SSD1306 @ 0x3c on I2C1 |
| Digital input | User button | User button |
| Digital outputs with readback | User LEDs | User LEDs |
| Ethernet | Same LAN, DHCP | Same LAN, DHCP |
| Not available | SC18IS604, AD330x, configurable-I/O chip | Same |
| Connected since (phase 3a) | | NCA9555 @ 0x20 on I2C4 (PF14/PF15), P1.0 and P1.3 joined |

Bus scans on 2026-11-26 found only the MCP3425 (0x68) on the H563's I2C1 and
the SSD1306 (0x3c) on the H755's I2C1. NCA9555 addresses (0x20–0x27) do not
collide with either.

Since [phase 3a](#phase-3a-nca9555-when-connected), deferred expander pins,
including direction changes, run on hardware (`exp loopback` on the H755);
`inout` signal mode switching on an expander is still **host-tested only**.
Exclusive groups and configurable channels remain host-only, since no
configurable-I/O chip is planned.
Mode switching on MCU pins can be exercised on hardware: a spare header pin
in `inout` mode, observed through readback.

## Risks

- **TIM2 timer budget.** Bit-banged I2C and the sampling plan both use
  scheduler timers, and the HAL already budgets two per controller. Count
  timers in phase 3 and raise `Capacities::timers` explicitly.
- **Phase 2 is the riskiest refactor.** It touches the two working I2C
  examples on both boards. Keep step 6 to one commit that changes no
  behavior, and keep HIL expectations unchanged until phase 3.
- **The strict YAML parser (P1)** must stay a deliberate subset. Its scope is
  frozen in `docs/spec/io.md` and every rejected construct is tested, so it
  does not grow into a partial YAML implementation.
- **Remote latency on a shared LAN.** The fixture shares the house network,
  so latency figures from HIL are indicative, not bounds. The budget check
  uses declared latency; recorded measurements only inform it.
