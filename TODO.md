# Follow-up work

Completed validation entries describe their respective phases. The H755 parity
section supersedes older H755 hardware deferrals; remaining gaps are explicit.

Earlier storage and display measurements are in the [validation record](docs/design/reviews/storage-display-validation-2026-11-30.md).

Latest regression: [2026-09-23 HIL record](docs/design/reviews/hil-review-2026-09-23.md):
65 passing H563/H755 cases and three pinned hardware starter smoke checks.
This supersedes older H755 device-starter deferrals. H755 storage-starter
hardware testing still requires a card; SD DMA timeout injection was deferred.

## Configuration and build structure

Built on the `config-structure` branch from three proposals in the design
documents.

- [x] Simpler feature selection: two sources (the app's `target.features`
  and the devices present for the build, derived to a fixed point), an
  additive `--features`, requirements always added, no board defaults,
  profiles or `derive_features`, and every feature's source reported
  ([apps design](docs/design/apps.md#proposal-simpler-feature-selection)).
- [x] One way to build for a board: Tasuki's own build for developing
  Tasuki only, `tools/app.py` flags instead of `-Dtasuki:` options, images
  copied to the top of the app's build directory, artifact paths in
  `build-config.json`, and app-build commands throughout the docs
  ([apps design](docs/design/apps.md#proposal-one-way-to-build-for-a-board)).
- [x] Bench hardware in fixtures: attached devices described in fixture IO
  files and implying their features, facts computed from devices with `has:`
  only for what has no binding, the two-board pair as fixtures with a peer,
  and one glossary
  ([targets design](docs/design/targets.md#proposal-bench-hardware-in-fixtures)).

## Bootloader and reliability

- [x] Implement SD-file OTA preparation/install using the existing package:
  `ota init <path>` validates without flash changes and reserves the open file;
  `ota install` writes/verifies/commits, with explicit reboot afterward. Release
  reservations on success, failure or disable after I/O ownership returns.
  Design: [STM32 spec](docs/spec/stm32.md#sd-file-update-workflow).
  H755 HIL passed A→B→A using the supplied older package, with byte-exact
  installed-image comparisons, unchanged flash during preparation, read-only
  mount enforcement, failed-open/disable cleanup, TCP exclusion, healthy
  watchdog and both trial confirmations. Installs took 21.99/21.80 seconds;
  692 concurrent timers had a maximum 26.25 ms host-observed round-trip.
  ASan/UBSan 33/33, targeted TSan 3/3, logging-disabled reliability/storage,
  formatting and lint passed. H563/H755 A/B builds and an H755 SD updater
  build without networking passed. H563 DMA SD OTA subsequently passed A→B→A
  with both trial boots confirmed and both installed images byte-exact.
  Full-flash comparisons used 256 KiB debug reads (one 2 MiB H563 read exceeds
  the control timeout). Installs took 37.31/37.34 seconds; 1,184 concurrent
  timers had a maximum 24.49 ms host round-trip. Stack painting observed
  3,912/490,224 bytes and zero heap attempts. An initial CMD0 failure stopped
  before DMA/OTA; reseating the wiring restored repeated CRC-checked reads.
  Physical power-cut/card-removal qualification remains outstanding. SD OTA
  tests made no SD or OTP writes; only the separate DMA write test used a
  temporary SD file.

### Completed

- [x] H563 bootloader with fixed 32 KiB reservation, redundant metadata, equal 984 KiB A/B slots, CRC verification, one-trial policy, and explicit durable/idempotent confirmation.
- [x] Factory HEX/programming targets: erase main flash, preserve OTP, install confirmed A. Compile STM32 sources with `-Os` and debug information.
- [x] Link the same objects for A/B and build a paired relocation package; validate exact reconstruction and execute both slots on H563.
- [x] Injected software/hardware CRC and flash drivers; invalidate H563 ICACHE after flash mutations before readback.
- [x] Cooperative TCP OTA on port 1001, application enable/disable/status, Python uploader and optional reboot. Binary updates remain separate from text consoles.
- [x] H563 validation: trial rejection, confirmation, corrupted-confirmed-image fallback, repeated A/B resets, and four TCP uploads in both directions. Uploads took about 35.5 s with 670 concurrent console timer checks (maximum 13 ms response).
- [x] Host tests for journal power-loss boundaries, fragmented uploads, CRC rejection, disconnect/abort paths, failed-final-commit recovery, and persisted file-backed OTA/boot/confirmation.
- [x] FileFlash for host/fake simulations: raw persistent files, erase/program rules, injected clock, close/reopen tests. Does not model hardware latency or STM32 ECC.
- [x] Watchdog controller, injected IWDG driver, scheduler-progress snapshots, and retained-fault record foundations; integration work follows below.

### Startup and runtime health

- [x] Start H563 IWDG before clock/peripheral/module initialization; reset on explicit init failure and let startup hangs expire.
- [x] Feed only after heartbeat and every active repeating task's progress checks; latch failures and preserve their diagnostics across reset.
- [x] Automatically confirm a trial after five seconds of healthy scheduling; USB/Ethernet/DHCP availability must not gate confirmation.
- [x] Validate H563 debugger freeze, latched task-rate failure, an interrupt-enabled runtime hang, early-warning exception-frame/CRC capture, natural watchdog reset, retained reporting, and automatic trial confirmation.
- [x] Stall H563 trial B in SystemClock_Config before clock setup: verify IWDG early-warning frame/CRC, natural reset, rejection of unconfirmed B, and healthy confirmed-A fallback.
- [x] Add H563 interrupt-masked-hang assertions (reset without a new frame), valid PSP, inaccessible PSP, stack-limit faults, and fault recovery with core debugging disabled. ST-LINK stays physically connected. Fix frame validation to reject CFSR.STKOF; hardware verifies invalid frames are not copied.
- [x] Report retained watchdog/init failures on startup and provide health status/fault/clear commands.
- [x] Integrate H563 application HardFault/BusFault/MemManage/UsageFault handlers with retained capture; trigger all four CPU faults on hardware and verify type/status bits, frame PC, CRC, reset and next-boot reporting. Add tests/hil/nucleo-h563zi/test_faults.py for repeatable injection. ASan 24/24, format/lint, H563 boot/standalone/starter builds pass.
- [x] IWDG validation: ASan 24/24, fake 18/18, formatting/lint, H563 boot/standalone and H755 builds; OTA with the watchdog active and automatic confirmation on H563. H755 hardware remains deferred.

### H755 reliability parity

- [x] Share the application health module through board-provided CRC/watchdog/fault adapters. Start M7 IWDG1 before clock/peripheral initialization; M4 continues to sleep. H755 has no IWDG early-warning IRQ, so arbitrary hangs reset without a captured frame.
- [x] Reserve 2 KiB of DTCM for retained faults and the exception stack. Hardware testing found a byte-written record lost a magic byte across reset; publish full 32-bit words with magic last. Basic and floating-point frames now survive reset and validate their CRC.
- [x] Exercise UART/USB/TCP commands and hardware/software/incremental CRC, DHCP/large-packet ping/TCP reconnect, software reset and USB recovery, all four CPU faults, latched task-progress failure, interrupt-masked/startup hangs, and explicit initialization failure on H755.
- [x] H755 reliability HIL: 15 cases passed across the main run and focused reruns, including a debugger pause longer than the IWDG timeout. The first UART stress run exposed bounded TX overflow; increase H755 ping-pong buffers to 8 KiB each (H563 stays at 4 KiB). Two repeated runs then delivered all 1,160 burst replies with zero dropped frames or DMA errors. No new visual LED/button, physical cable/power-cut, or standalone-starter hardware validation.
- [x] Parity regression: host 27/27, ASan/UBSan 27/27, fake 21/21, logging-disabled 28/28, TSan 26/26, GCC 13 28/28; portable Python 18 passed with 5 opt-in skips, H563/H755 standalone starter builds, formatting/lint, H563 OTP/boot firmware, H755 full/none/UART/USB configurations, and both programming plans passed. H563 was not reflashed; a read-only network query verified its existing OTP serial remained `dave_nucleoh563_sn001`.
- [x] Implement the H755 A/B layout: one 128 KiB sector each for the bootloader (32 KiB code limit) and fixed factory-programmed M4, one metadata sector per bank, and equal 768 KiB M7 slots. Factory HEX contains both cores; OTA preserves both fixed-image sectors. IWDG starts in the bootloader and continues through application handoff.
- [x] Add injected H7 flash operations with 32-byte programming, version-2 journal encoding, file-backed geometry tests and torn-write/checkpoint/erase simulations. Runtime reclamation checkpoints in the executing bank and erases only the inactive bank; checkpoint exhaustion returns `full` without resetting. Boot maintenance restores checkpoint space. Preserve H563's version-1 encoding and the 100 ms task-progress allowance.
- [x] Full H755 A/B HIL: 23/23 passed in one run. Covers UART/USB/TCP, CRC, network/reset recovery, retained CPU faults, startup/runtime/bootloader watchdog hangs, failed-trial rollback, corrupt-confirmed fallback, both-images-invalid reset/factory recovery, confirmed B startup, bidirectional OTA and runtime journal reclamation in both slots. Both fixed-image sectors retain their hashes through OTA. UART stress delivered 1,160/1,160 replies without drops or DMA errors. OTA had 207 concurrent timers with maximum 26 ms host round-trip; journal rollover had 265 timers with maxima 7 ms (A) and 5 ms (B). These are host-observed times, not direct scheduler latency measurements; task-health checks remained active with the unchanged 100 ms allowance. The final rebuilt firmware/package/factory bytes match those tested. Bootloader is 20,896 of its 32,768-byte code limit. Left H755 running confirmed A.
- [x] H755 A/B software regression: host 27/27, ASan/UBSan 27/27, fake 21/21, logging-disabled 28/28, TSan 26/26, GCC 13 28/28; portable Python 19 passed (5 opt-in skips), all three standalone starter builds, format/lint, H563 OTP/boot build, H755 standalone transport combinations, and both programming plans passed. A fresh H755 A/B build verified application/bootloader/package CI build-number propagation. H563 was not reflashed and real OTP was untouched.
- [x] H755 OTP: decided against. The STM32H74x/H75x have no user OTP area,
  so the `otp-emulator` and `otp-h563` features stay H563-only
  (targets/features.yaml `boards:`) and docs/guides/otp.md says so; an H755 product
  needing provisioned identity would use the host model or a new backend.

### Remaining qualification and follow-ups

- [x] Generate independent bootloader/application stamps, print boot identity and expose board version. Local CI-equivalent host/ARM builds verified build 12345 and independent boot version 7.9; GitHub workflow now checks both stamps and the OTA package.
- [x] Verify version propagation on GitHub: run 35531195219 passed all four jobs, including application/bootloader/OTA build 26 identity checks.
- [x] Fix CI blockers: use an explicit constexpr intermediate for GCC 13 command macros in templated modules, and declare the host I/O helper as a Meson test dependency so test-only builds produce it.
- [x] H563 journal rollover/reclamation, both-images-invalid reset loop/factory recovery, and OTA timeout/disable/reset/PHY-link-loss/replacement tests. All 26 HIL cases passed across the main run and focused completion runs after fixing a GDB file-local-symbol lookup in the PHY test helper. Includes 1,160 UART burst replies without drops/errors, bidirectional OTA with concurrent timers, and startup trial rollback. Host tests also cover abort/disable during every flash phase, including an outstanding journal commit-marker write.
- [x] Qualification matrix: host 26/26, ASan/UBSan 26/26, fake 20/20, logging-disabled 27/27, TSan 25/25, formatting/lint, H563/H755 firmware and both standalone starters pass. H755 bootloader integration and hardware testing remain deferred.
- [x] Specify append-only OTP records, RAM cache, serial validation/confirmation commands, permanent locking and lock-only retry. Record backend contracts, file format, bank-B emulator layout and phased tests in PROJECT.md.
- [x] Implement OTP Store/module and persistent host FileOtp with halfword/commit/lock failure injection and reopen tests. Includes confirmation commands, RAM-cache/lock-only behavior, corruption/unknown/ECC handling, and all 99 simulated interruption boundaries. Validation: 13 OTP cases / 1,620 assertions; full host 27/27, ASan/UBSan 27/27, fake 21/21, logging-disabled 28/28, TSan 26/26, GCC 13 28/28; formatting/lint and H563/H755 ARM builds passed. That phase used host models only; no hardware was flashed or tested and real OTP was untouched.
- [x] Implement the 8 KiB bank-B FlashOtp emulator, explicit Meson selection and shared H563 flash ownership. Validation: 18 OTP cases / 9,053 assertions, including 112 torn-write/reopen cases, lock exhaustion, ECC, busy and timeout paths; full host 27/27, ASan/UBSan 27/27, fake 21/21, logging-disabled 28/28, TSan 26/26, GCC 13 28/28. H563/H755 builds, H563 programming plan, formatting/lint passed. Seven selected H563 HIL checks passed: serial over UART/USB/TCP, deduplication/confirmation, reset retention, 32-row exhaustion, factory clearing, torn-lock retry, A/B OTA retention, writes during OTA, console/timer/watchdog-status smoke. Dumps verified adjacent reserved/metadata bytes unchanged; a busy OTA-time request preserved the prior serial. That emulator phase left real OTP untouched; physical power cuts and H755 hardware remain deferred.
- [x] Implement the H563 OTP adapter with guarded halfword reads, delayed ECC/NMI acknowledgement, scoped MPU permissions and shared controller ownership. Provisioning is disabled by default; automated HIL rejects programming-enabled builds. Read-only DUT qualification found block 0 programmed/locked and blocks 1–31 virgin/unlocked, stable across repeated scans/reset and regression tests. No real OTP writes or lock changes were performed during that read-only phase.
- [x] Perform the explicitly approved real-OTP write/lock validation: stored `dave_nucleoh563_sn001` in block 1 at `0x08FFF040`, verified all 32 halfwords programmed and the effective permanent lock. Block 0 and blocks 2–31 retained their fingerprints and locks. Restored read-only firmware and passed read-only HIL with serial/fingerprint/lock retention through factory programming and reset. All further automated real-OTP tests must remain read-only; further real writes require explicit user instruction. Physical power-cut tests remain deferred.
- [x] Final OTP regression: host 27/27, ASan/UBSan 27/27, fake 21/21, logging-disabled 28/28, TSan 26/26, GCC 13 28/28, networking 28/28; portable Python 18 passed (5 opt-in skips), three standalone starters, formatting/lint, H563/H755 ARM builds and console variants, and programming plans passed. Full H563 HIL with the flash emulator passed 30 tests (real-OTP-only test skipped); the separate real-OTP read-only HIL test passed, preserving the serial and every block fingerprint/lock. Left the DUT on provisioning-disabled real-OTP firmware. H755 hardware and physical power-cut testing remain deferred.
- [ ] Add device-key OTP record types and their provisioning policy later; serial number is the only initial payload.
- [x] Add the CRTP state-machine helper with deferred hooks, dwell/per-state statistics, read-only snapshots, and unit tests; convert the OTA Engine using a private nested machine.
- [x] Convert the journal, OTA writer/package reader/protocol, watchdog controller/confirmation, host FileFlash, and scheduler lifecycle to the shared state-machine helper. Keep state enums and implementation classes nested; derived status snapshots and persistent image metadata remain data. Validation: host 25/25, ASan/UBSan 25/25, fake 19/19, logging-disabled 26/26, TSan 24/24; H563/H755 ARM builds, format/lint, and H563 HIL 13/13 passed. Bootloader is 18,224 bytes of its 32 KiB reservation. H755 hardware remains deferred.

## IO layer

Design: [docs/design/io.md](docs/design/io.md). Plan and per-phase exit
criteria: [docs/design/io-plan.md](docs/design/io-plan.md).

- [x] Phase 0: design and implementation plan reviewed and committed.
- [x] Phase 1: description language and checker (no firmware change). Spec: [docs/spec/io.md](docs/spec/io.md).
  Strict YAML subset, exact units, bindings embedded in driver headers, descriptions with components/overlays/`when:`,
  checks 1-7 and 12, `io.lock`, report/dot/Mermaid/optional SVG with provenance headers, depfile, and a build-time
  check of the STM32 console description. Validation: host 47/47 (io_check 68 tests, 216 subtests, plus 800k-input
  differential fuzz against PyYAML during development), format/lint, fresh H563/H755/default ARM builds with GCC 15.2;
  seeded description error fails the H563 build. No firmware change; no hardware testing.
  Open: verify the H563 and H755 pin lists (now in targets/chips/) against the datasheets; the H503's follows DS14053.
- [x] Phase 2: generated composition for the existing I2C devices; remove `hal::Registry`/`BusRegistry`.
  `gen::Io` (io.hpp) builds the STM32 I2C controller and device table from the description, with `k<Device><Port>`
  indexes for the app modules; `io` runtime module (provider-first init with rollback, `io tree`, `io stats`);
  board traits for I2C1 and a description/TIMINGR rate static_assert. Validation: host 48/48, ASan/UBSan 47/47,
  TSan 46/46, fake 39/39, logging-disabled 48/48, format/lint; fresh H563/H755 standalone, A/B and UART-only ARM
  builds (about +2.2 KB flash per board). HIL: H563 test_i2c.py 2/2 (scans, 30 conversions, interrupted-read
  recovery) and H755 test_display.py 1/1 on the hil profile; `io tree`/`io stats` checked on both boards.
  Deferred to phase 3: `io scan`/`io reset` (with I2cModule removal) and generated consumer drivers.
- [x] Phase 3: GPIO lines/pins, readiness and recovery, bit-banged I2C on H563 PB8/PB9; remove `I2cModule`.
  io::gpio::Pin (expander) and io::gpio::Line (MCU pins, PA8-PE11 loopback on the H755) with the line-class check;
  bit-banged I2C swapped in by the graph (H563 MCP3425 suite passes unchanged; too slow for H755 display pages);
  readiness generations with consumer invalidation and automatic bus recovery (`auto_reset`); `i2c` commands
  replaced by `io scan/reset/stats`. Not done: generated MCP3425/SSD1306 consumers (still app modules; the MCP3425 became generated in phase 4).
- [x] Phase 3a: NCA9555 driver and HIL. Expander connected on the H755: I2C4 PF14/PF15, address 0x20 (A2..A0 low),
  P1.0 and P1.3 joined through 500 ohm (measured), INT unwired; `io scan i2c4` ACKs 0x20. Generated `exp0` member with
  deferred io::gpio::Pin lines; H755 test_expander.py passes (`exp loopback 8 11` both ways, recovery rewrite).
- [x] Phase 4: signal layer on the button, LEDs and MCP3425; remove `AdcProbe`.
  C++ units and conversion pipelines (dimension errors fail to compile), `conversions.yaml` with a generated
  signature test, signals in descriptions (checks 9-11, signal IDs in `io.lock`, `io.json` with schema and typed
  loader), `io::Signals` with never-read semantics, polarity, deferred confirmation, inout modes, views and untyped
  access; `io signals/read/write/mode` and achieved rates in `io stats`. Board signals: button and LD1-LD3 on both
  boards, `probe_V` (MCP3425, generated member) on H563; `adc sample` removed after matching `probe_V`.
  Open: groups, enum kind, synthetic signals, `scale:` view, runtime-variable latching.
- [x] Analog outputs: `io::analog::Out`, quantity and raw-code output signals with range checks and inverse-pipeline
  readback; `drivers::Mcp4728` (`microchip/mcp4728`). No MCP4728 on the fixtures: checker and host
  tests only (configuration, generated code, driver against a simulated device).
- [x] Phase 5: remote bus over UDP; HIL on the H563 + H755 fixture.
  `net::Datagram` and lwIP UDP sockets; wire format v1 with a Python reference and shared vectors;
  `RemoteBusServer` and the `RemoteBus` provider (discovery, describe, retransmission without replay, `uncertain`,
  restart detection, interrupt-context completion via a scheduler timer); feature `remote-bus`. Two-board HIL
  (`--hil-pair`): discovery, remote MCP3425 equal to direct, remote SSD1306 pages, remote LD3 with readback, server
  reset recovered. Open: RemoteSpi, authenticated frames, serving expander pins.
- [x] Phase 6: byte streams. `io::stream::Port`; USART3, USB CDC and TCP listener providers; one console over any
  subset of ports (from the description's `console` node and generated `console_ports`); per-node failure isolation
  in `io::Runtime`; `tasuki/stream-bridge` with a TCP 2000 to USB build looped back by socat on the host. HIL:
  existing console/memory/UART stress cases unchanged on both boards; 16 KiB bridged intact.
  Open: remote bus serving a stream, other UART instances, line settings/flow control, serial devices.

## Console sessions

Built on the `sessions` branch from the [sessions design](docs/design/sessions.md).

- [x] Phases 0 to 4: renames, session plumbing, session output (each port's
  replies to that port alone, reply budgets, listings, delayed results),
  drop-and-mark diagnostic lines, and per-session `log level` and
  `log format` with the plain format as the default.
- [ ] One-output build for small boards (no per-session state), deferred
  until a board needs the RAM
  ([design](docs/design/sessions.md#small-boards-one-output)).
- [ ] Per-session command subsets, for example a TCP session limited to some
  modules' commands: a session setting like `log format`, keeping one command
  table rather than one console per stream.

## Test organization

- [x] Keep Catch2 C++ tests and migrate Python tooling/process/starter runners to pytest; install the pinned test dependency in CI.
- [x] Group H563 console/network/UART/fault/watchdog/OTA tests under tests/hil with shared ownership, factory programming before every selected test, artifacts and JUnit reporting. All 13 HIL cases passed against the published Watcher pin; host 24/24, ASan 24/24, fake 18/18, logging-disabled 25/25, both ARM starters, format and lint passed.
- [x] Fix Watcher's serial read timeout being treated as EOF; publish 3f5ce6a with two PTY regression cases (37 tests passed, one optional skip), and pin the fix for HIL.
- [ ] Add a dedicated physical HIL CI runner once its board/probe/network ownership is arranged; ordinary GitHub CI remains hardware-free.
- [ ] Speed up the full validation run (about 1.5 hours today: host, fake,
  no-logging and Python suites, the ARM build matrix, then HIL one board at a
  time, most of it the H755 and H563 suites).
  - Build: reuse configured build directories and a compiler cache instead of
    setting each up from scratch, and build the ARM matrix's independent
    targets in parallel.
  - Host: run the host, fake and no-logging suites and the Python tests side
    by side.
  - HIL: run the boards in parallel. Each board already has its own probe,
    OpenOCD ports and serial devices; what needs checking first is shared
    resources (USB hub bandwidth and resets, the bench network and DHCP, the
    pair fixtures' links between boards, host CPU for flashing and log
    capture) and per-board build and artifact directories. Until then, HIL
    runs stay one board at a time.
  - Within a board: find the slowest cases (factory programming before every
    test, long bursts, reset waits) and whether some can share one
    programming.

## Existing work

- [x] Add capacity-first application factories and document the raw-handler token-limit migration; keep explicit handler-name extraction tests.
- [x] Reflash and verify the final H563 image; pass another 120 command checks across UART/USB/TCP, two runs of the checked-in UART stress tool (1,160 burst commands), 1,400-byte ping, TCP reconnect, and software-reset recovery. All transmit counters remained clean; no visual LED/button confirmation in this run.
- [x] Fix the UART DMA completion race: a post-start control-register read/modify/write could re-enable an exhausted H563 GPDMA transfer (captured HAL_DMA_ERROR_USE). Leave HAL half-transfer handling enabled on both boards; reduce echo pressure by appending only new input bytes.
- [x] Repeat H563 hardware validation: the baseline failed 8/10 cycles; with both UART fixes, all 10 cycles passed 1,200 UART/USB/TCP command checks and 5,800 unpaced burst commands, with zero dropped frames/transmit errors. Add tests/hil/nucleo-h563zi/uart_stress.py for repeatable UART regression checks. H755 remains build-tested only, with hardware testing deferred.

- [x] Default event-free modules/factories to NoEvent; add named application capacities and full logger constraints.
- [x] Compact command metadata into one shared static table per module and emit one specific diagnostic per adapter failure. With six typed parameters, 32-bit/float bounds and variant policies, at `88f03b5`, the H563 debug (-O0) full network-console image shrank by 7,016 flash bytes (text+data: 332,292 to 325,276) and 64 bytes of static RAM. ARM metadata: 28 bytes per argument, 32 bytes per compact command. Build measurement only.
- [x] Pin both starters to the NoEvent, named-capacity, and compact-command implementation commit.
- [x] Add enum-backed command choices, inferred from TASUKI_ENUM or explicit label/value tables, using exact/unique-prefix lazy matching.
- [x] Flash H563 and verify typed/enum command parsing with 114 UART/USB/TCP checks, then Ethernet ping, TCP reconnect, and software-reset recovery. No visual LED confirmation in this run.

- [x] Implement typed command adapters in PROJECT.md: signature-derived count/types, trailing optional arguments, bounded numeric parsers, strict/friendly booleans, thin TASUKI_COMMAND registration, and argument-aware help/errors.
- [x] Smoke-test Application composition on H563: UART/USB/TCP commands, timers, button reads, LED command acknowledgements, statistics, large ping, TCP reconnect, and software-reset recovery.
- [x] Add passive Application composition with post-init command binding and declarative periodic tasks with compile-time intervals and explicit overrides.
- [x] Pin both starters to the tested application/console API commit.
- [x] Replace enum events with allocation-free std::variant payloads, typed TASUKI_EVENT registration, and an explicit visitor fallback; preserve interrupt-safe copied broadcast delivery.
- [x] Pin both starters to the variant-event implementation commit.
- [x] Add clang-format configuration consistent with PROJECT.md and a formatting check.
- [x] Add cppcheck configuration and a lint command; integrate both checks into CI.
- [x] Implement the STM32H563 platform, CubeMX startup/linker integration, and Tasuki LED example.
- [x] Bring H563 to H755 console parity with shared commands, UART echo, TX DMA, and reset.
- [x] Validate H563 HSI boot, physical LEDs/button, UART commands, TX DMA, software reset, and 200 ms timer completion on NUCLEO-H563ZI.
- [x] MISRA-friendly log formatting: `core::format_to`
  (`lib/core/format/format.hpp`) replaces C varargs and `vsnprintf` in logging
  and every `snprintf` in the libraries and examples. Format strings use `{}`
  placeholders checked at compile time (count, spec, hex only for integers);
  formatting is bounded, allocation-free and interrupt-safe; no image links a
  printf. Flash fell 22 to 36 KiB per image. Records still carry text,
  formatted at the call site; deferred formatting (arguments stored, text made
  at dispatch) was set aside because records with many arguments would grow.
- [x] Add STM32 UART command input using application-owned line buffering (H755 M7).
- [x] Add STM32H755 support with pinned CubeH7 HAL, M7 console, and sleeping M4 image.
- [x] Confirm H755 dual-core startup, M4 sleep, M7 scheduler idle, and approximate TIM2 rate through OpenOCD/GDB.
- [x] Diagnose H755 newlib-nano `%llu` log-formatting HardFault; use toolchain full newlib for M7.
- [x] Audit STM32 ELF allocation paths and embedded formatting: H755 statistics previously grew the heap by 744 bytes. Remove floating-point statistics formatting and exception-pool startup dependencies; reject `_sbrk`, report allocation call sites at build time, and check zero heap requests on both boards. See [memory policy and audit](docs/guides/memory.md).
- [x] Diagnose H755 clock mismatch (25 MHz assumed, 8 MHz measured); confirm 8 MHz ST-LINK rate, then select internal HSI and correct PLL settings as requested.
- [x] Add H755 USB CDC command/log console; verify enumeration, commands, and DTR session reset on hardware.
- [x] Validate H755 USB cable unplug/replug and command recovery (user hardware check).
- [x] Add shared board timer command and verify 200 ms completion on H755 hardware.
- [x] Bring H563 USB console to H755 feature parity using shared CDC middleware and transport code.
- [x] Validate H563 USB enumeration, commands/logging, DTR reopen, and recovery after software reset.
- [x] Validate H563 USB-C attachment in both orientations and command recovery after physical reconnect.
- [x] Add standalone lwIP IPv4 service, STM32 Ethernet drivers, and optional net module.
- [x] Validate H755 DHCP/static addressing, ping, cable reconnect, and USB console responsiveness on hardware.
- [x] Validate H563 DHCP, large-packet ping, and single-client TCP console on hardware.
- [x] Validate H563 DHCP/TCP recovery after Ethernet cable reconnection.
- [x] Add a single-client TCP console on port 1000 with independent command/log registration.
- [x] Multiple TCP listeners: each port is its own `net::TcpServer` (the
  console on 1000, the stream bridge on 2000, OTA on 1001, file transfer),
  and the IO layer counts them against lwIP's listener pool.
- [ ] Several simultaneous connections per TCP listener (today a second client
  is reset): deferred until there is a use; each extra connection would cost
  about 12 KiB of RAM with today's buffers, and the console and IO layer would
  need to expose several stream sessions from one node.

- [x] Extract shared console helpers and CRTP module; make USB application-owned and consume TCP input in bounded chunks.

- [x] Fix the original H563 startup stack overflow by reserving 64 KiB; later move application objects to static storage.
- [x] Give the H563 stack all remaining contiguous SRAM above statics, with a 64 KiB minimum-headroom assertion rather than a fixed reservation. Add startup painting and hardware watermark checks; measurements are workload evidence, not worst-case qualification.
- [x] Hardware-test the current H755 firmware over UART, USB, and TCP, including static storage, FIFO/16-line input, Meson board/component selection, bound timers, and reusable command binding. Current reliability bring-up supersedes the earlier hardware deferral; standalone starter hardware testing remains outstanding.
- [x] Give H755 M7/M4 stacks their remaining contiguous RAM, remove the heap reservation, and retain minimum-headroom assertions. The full A/B M7 console has 17,200 stack bytes; Cortex-M7 has no MSPLIM guard. Revisit DTCM/AXI buffer placement before growing static allocations; see the measured workloads in [memory policy and audit](docs/guides/memory.md).

- [x] Fix H563 UART burst overruns with hardware FIFO reception and a 16-line queue; validated 580 unpaced commands at 1 Mb/s, including 4,112-byte bursts and overlength recovery.

- [x] Consolidate STM32 examples into one Meson-selected board target (H563 default, H755 with sleeping M4) and remove application feature-selection macros.
- [x] Add task helpers, exact chrono delays, object-bound timers, reusable stage2 command binding, and retained initialization diagnostics.
- [x] Add a standalone host/fake application starter, exported Meson dependencies, and consumer build tests.
- [x] Validate the updated H563 firmware over UART/USB/TCP, including the bound timer command, Ethernet, and reset recovery.

- [x] Add ready-made host stdout subscriber and status-to-exit-code runner.
- [x] Promote STM32 console transports/commands and Nucleo board support to reusable dependencies; add the C++ Console group.
- [x] Add a standalone H563/H755 device starter and CI consumer-build/programming-plan checks.
- [x] Organize the documentation into hello, logging/commands, hardware console, and custom-component levels.
- [x] Validate the reusable console on H563 over UART/USB/TCP, including Ethernet ping and reset recovery; validate the standalone device starter's periodic worker, commands, and reset over UART. H755 has build/programming-plan coverage only for these changes.
- [x] Add tasuki::util for CRC, version identity, and retained-fault records.
- [x] Add software CRC32 with injected hardware support and H563 hardware CRC implementation.
- [x] Add injected SPI/I2C HALs with callback completion, polling helper, aliased registries, per-controller ownership, statistics, fake backends, and H563/H755 IRQ adapters. [API guide](docs/guides/spi-i2c.md). Initial validation: H563 read-only SD startup/OCR passed five times at 250 kHz; H755 bus adapters were build-tested only in that phase. Later SPI/DMA hardware results are recorded below.
- [x] Remove task-index assumptions from watchdog HIL fault injection. H563 now locates `health.Heartbeat` by name and passes with the optional SD module; H755 uses the same helper but has not been hardware-rerun for this test change.
- [x] Validate H563 I2C1 PB8/PB9 with MCP3425 at 0x68: three address scans and 30 one-shot conversions, watchdog/fault and zero-heap checks passed. Optional `i2c_adc_probe` fixture provides `i2c scan`, `i2c stats`, and `adc sample`.
- [x] H755 SPI1 SD fixture on PA5/PA6/PB5, PD14 GPIO CS. Share the SD/FatFs
  code and HIL cases; five read-only probes (60 CRC-checked sector reads),
  mount/list/error/remount checks passed. Move fixed lwIP pools to AXI SRAM,
  preserving 44,072 bytes of DTCM stack (3,480 observed, zero heap attempts).
  H755 console/network/reset HIL passed 4/4; ASan/UBSan 33/33, both A/B
  builds, H755 standalone build, format/lint passed. No card or OTP writes.
- [x] H755 opt-in SD write HIL: create/sync/close/remount/exact readback,
  overwrite refusal, read-only write/remove refusal, removal and absence
  after remount passed. Only the uniquely named test file was created/removed;
  zero heap attempts, 4,064 observed stack bytes, healthy watchdog/no retained
  fault. No OTP writes; power-loss/media-removal qualification remains open.
- [x] Replace fixed-window SD reads with bounded incremental response/token
  handling and exact payload reads; shared probe/transport buffer is 516 bytes.
- [x] Add optional H755 SPI1 RX/TX DMA for SD payloads without changing the
  portable transaction API. Private AXI staging preserves DTCM buffer support.
  H755 SD HIL 3/3 and console/network HIL 4/4 passed. Five identical probes
  used 4,103 SPI/DMA IRQ entries versus 45,915 without DMA; create/remove took
  93/50 ms after incremental reads. ASan/UBSan 33/33, targeted TSan 3/3,
  H563/H755 A/B builds, format/lint passed; H563 was not reflashed.
- [x] Add H563 SPI1 DMA with GPDMA1 channels 1/2 and private SRAM staging;
  UART retains channel 0. Read-only SD/filesystem HIL passed, including five
  probes/60 CRC-checked sector reads (30,720 DMA bytes, 7,113 IRQ entries).
  Temporary-file create/readback/remove and rejection of the H755 package
  passed; observed stack peaks 3,568/4,016 bytes with zero heap attempts.
  H563 console/network/reset HIL 6/6, ASan/UBSan 33/33, portable Python
  21 passed (5 opt-in skips), H563/H755 A/B builds, the H563 IRQ-only
  no-networking build, formatting and lint passed. No I2C DMA work is planned.
- [x] Latch failed SD sessions until explicit reinitialization, preserve buffer
  ownership through timeout cleanup, and add `sd reset` plus failure diagnostics.
  Host tests cover read-phase timeouts, failed cleanup, caller abandonment and
  no write replay; ASan/UBSan 33/33 and targeted TSan HAL/storage 2/2 passed.
  Both ARM A/B builds pass. H563 read-only DMA timeout HIL passed: both
  channels disabled, SPI requests/IRQs off, CS released, readiness latched off,
  no idle traffic, and explicit controller reset successful. One subsequent
  card probe failed at CMD0; this interrupted card needs a power cycle.
  H755 subsequently passed read-only SD/filesystem HIL 2/2 and timeout
  injection 1/1: both DMA streams disabled, SPI requests/IRQs off, CS high,
  unchanged idle counters, explicit reset successful; the single subsequent
  CMD0 probe failed and the card needs a power cycle on this board too.
- [x] Capture file and line number for errors and warnings, so that the logger
  can (optionally) choose to display them: `W_`, `E_` and `F_` record
  `LogRecord::location` (`__FILE_NAME__` and line); `core::LogLocation` shows it
  as ` (file.cpp:123)` after the message, on the console (`locations(false)`
  turns it off) and the host stdout sink.

## For STM32

- [x] Guard programming against the wrong probe: `tools/flash.py` refuses to
  program when the build names no `probe_serial` and more than one ST-LINK is
  attached, or names one that is not attached; `flash-plan` prints a note
  instead (docs/guides/programming.md). `tools/hil.py up` makes the same
  check before starting OpenOCD.
- [ ] H503 OTP: run the read-only OTP scan (tests/hil/nucleo-h503rb/
  test_otp_hardware.py, a build with `otp`) before relying on the adapter;
  the H503's reference manual (RM0492) is not the H563/H533's (RM0481).
- [x] Bring up the NUCLEO-H503RB (`-Dboard=nucleo-h503rb`): USB CDC console and the
  SSD1306 on I2C1 PB6/PB7, checked by hand on hardware.
- [x] H503 follow-up: run the HIL suite (tests/hil/nucleo-h503rb) on the board:
  7/7 twice on 2026-11-30 with `-k "not display"`. The bench has no SSD1306
  now, so its build keeps the panel on a dead bus (automatic I2C resets give
  up after three). Done before:
  the USART3 ST-LINK console (PA4 TX / PA3 RX), the suite itself, and health
  (IWDG, retained faults, hardware CRC; on by default, about 4 KiB of RAM left
  for the stack); no bootloader by decision (target design, boot options; the
  resident updater item covers small-part updates). The `st/stm32h503rb` pin
  list follows DS14053 (no PB9 or PB11).
- [ ] H503: run `test_display` with an SSD1306 attached.
- [x] Health on the H533 and H503: the boards use the H5 reliability adapter
  (`board::reliability`) and enable `health` by default. The small-board HIL
  suite checks watchdog status, hardware CRC, and a usage fault and an IWDG
  early-warning capture retained across reset (H533: 8/8, twice).
- [ ] The H5 flash driver (`platform/stm32/families/stm32h5/reliability.cpp`
  `Flash`) hard-codes the H563's 2 MiB range and 1 MiB bank boundary; take
  them from the chip description before a smaller H5 part uses it (a
  bootloader, OTA or the OTP emulator on the H533).
- [x] Bring up the NUCLEO-H533RE (`-Dboard=nucleo-h533re`, `-Dfixture=bench-h533`)
  from target files and a board directory: USB CDC console and the SSD1306 on
  I2C1 PB6/PB7, checked by hand on hardware.
- [x] H503 and H533: CubeMX `.ioc` projects from committed scripts and
  regenerated `Core/` (`tools/cubemx.py`, target design phase 3).
- [x] H503 and H533: the UART consoles (USART3 / USART2, CubeMX-configured
  with GPDMA transmit); tested on the H533.
- [x] H503 and H533: USB console and SSD1306 HIL suite (tests/hil/small_cases.py);
  run on the H533 (5/5, three times) and on the H503 (all but the display
  test; see above).
- [x] Apps (docs/design/apps.md): every example is an app (blinky, counter,
  storage, the host examples and the full console example, with the
  bootloader), tools/app.py configures them, HIL and CI use the app layout,
  and the `examples` option is gone (`stm32_support` means board support).
- [x] SD card IO binding: the card is described in IO rather than hard-wired.
  `st/stm32-spi` generates an `stm32::SpiController`
  (`platform/stm32/bus/spi_controller.hpp`, board traits
  `board::io::SPI1Traits` in `platform/stm32/boards/spi1.hpp` over each board's
  `spi_board.h`) with each device's chip select, rate, mode and bit order;
  `hal::Controller::reconfigure()` changes a device's rate between
  transactions. `tasuki/sd-spi` (`lib/storage/sd/card.hpp`) generates a
  `storage::sd::SpiCard` owning the session (the generator's `.provider`,
  `.type` and `.slot` template attributes give a driver its provider). The
  storage and console examples declare `sd0` in `app.io.yaml`, route SPI1 and
  DMA interrupts to `io.spi1` and probe through `io.sd0`; `sd` follows from the
  node; `sd_card.hpp` is gone. Read-only SD HIL passed on the H563 and the
  H755 with SD DMA.
- [x] H755 SD with a card: initialization had failed at the second CMD55,
  right after the first ACMD41 (the card browning out as its initialization
  current rose). The bench's SD reader had no 3.3 V supply (disconnected to
  make room for the NCA9555); with it reconnected, the read-only SD cases pass
  on the H755 with SD DMA. The initializer now reports the bytes read after
  its last command and its ACMD41 count, which is what found this.
- [x] H755 bench: the NCA9555 expander is powered from PG8 (its 3.3 V went to
  the SD reader). The bench's IO declares it (`exp0_power`, start level on,
  10 ms settle); on-chip pins now start before any device, outputs may
  declare start levels and settle times (docs/spec/io.md), and
  `PinLine::Set` enables the port clock, so a level set before configure()
  reaches a port nothing has clocked yet.
- [x] Each board is one directory, `platform/stm32/boards/<board>/` (was
  `platform/stm32/nucleo/`): its description `board.yaml` (was
  `targets/boards/<board>.yaml`, now without `directory:`/`io:`), `board.io.yaml`,
  the CubeMX script `cubemx.txt` (was `tools/cubemx/<board>.txt`) and its code.
  The Meson dependency is `tasuki-board` (was `tasuki-nucleo`).
- [x] Boards are built from their descriptions: `board.yaml`'s `build:` section
  (HAL components, sources, includes, defines, linker script, the CubeMX system
  file to patch, and per-feature parts) and one recipe in
  `platform/stm32/boards/meson.build`; the per-board meson.build files are gone
  except the H755's, which builds the M4 image and patches hal_conf.h
  (docs/spec/targets.md, "Board builds").
- [x] Out-of-tree boards: an app names its own board directory by path
  (`target.board: boards/acme-h533`); its code travels to Tasuki as the
  `tasuki-board-firmware` and `tasuki-board-boot` dependencies, and the H5
  bootloader is a family program (docs/spec/apps.md#an-apps-own-board). The
  tasuki-app repository is the worked example, checked on a NUCLEO-H533RE.
- [ ] App boards, follow-ups: a chip the app describes itself; dual-core
  boards; a board directory shared as its own subproject; a helper that
  initializes only the vendor submodules a board needs (tasuki-app lists
  them by hand).
- [ ] The A/B glue apps copy (`Boot` and `Ota` in examples/stm32_console's
  boot.hpp and ota.hpp, also copied by tasuki-app) belongs in a library.
- [x] Layout consistency: the family adapters sit under their vendor
  (`platform/stm32h5` -> `platform/stm32/families/stm32h5`, likewise h7 and g0),
  so vendor, family and board code are one tree; `platform/stm32/meson.build`
  builds it. The STM32 TIM2 helpers moved from `platform/detail/stm32_tim2*.hpp`
  to `platform/stm32/detail/tim2*.hpp` (`platform/detail` keeps only the
  host/fake `synchronized.hpp`), and the USB device library's Meson file to
  `platform/stm32/usb/`.
- [x] Board-support modules out of `platform/stm32/console/`: `board.hpp`
  (board commands), `health.hpp`, `network.hpp` and `sd_card.hpp` bind library
  modules to a board's hardware and are used by every STM32 example, so they
  moved to `platform/stm32/boards/` beside `appmain.h` and `i2c1.hpp`;
  `console/` keeps the console group and the UART and USB streams.
  (`sd_card.hpp` has since been replaced by the generated SD card.)
- [x] HIL: `pytest tests/hil` collects every board directory at once. pytest
  runs in importlib mode (pytest.ini), so test files in different directories
  may share a name; helpers shared between test files live in `*_cases.py`
  modules (`tests/io_check/model_cases.py` took the io_check tests' helpers,
  which had been imported from other test files).
- [x] USB CDC console flow control: after each OUT packet the endpoint is
  re-armed only if the 512-byte ring can take another 64-byte packet;
  otherwise the host is NAKed until the console consumes input
  (`UsbDeviceResumeReceive`), so a fast host is held off instead of losing
  bytes. The small-board burst test sends 2,800 bytes and expects every
  command answered and nothing dropped.
- [x] H563 and H755 CubeMX projects come from scripts (tools/cubemx/), like the
  small boards. Generated code is functionally unchanged: the hand-written
  DMA init in both is now CubeMX's own, the H755's DMA sleep clocks moved to
  a USER CODE block, and its ETH_RX_DESC_CNT of 8 is applied by the build
  (a sed copy of hal_conf.h) instead of a hand edit.
- [x] Target configuration, phases 1-4 (docs/design/targets.md): chip, board
  and fixture descriptions in targets/, resolved by tools/target.py; the H533
  added mostly by files; CubeMX scripts for the small boards; boot options
  for small parts measured, and the H503 kept without a bootloader. Phase 5:
  the NUCLEO-G0B1RE UART console builds (Cortex-M0+, not run on hardware).
  Phase 6: per-region memory reports and a build summary, published by CI.
  Phase 7: the NUCLEO-G0B1RE console and logs run on hardware (UART on the
  ST-LINK VCP) and pass tests/hil/nucleo-g0b1re (2026-12-05). Bring-up found
  the shared TIM2 init could take UIF from its forced update after clearing
  SR, storming the update interrupt before the platform was ready; URS now
  keeps UG from setting UIF.
- [x] Burst regressions since fb830a4 (log records held until every port has
  room), found by the 2026-12-05 H563/H755 HIL runs: with the UART open as
  well, USB bursts waited on the 1 Mbaud UART until the log queue filled and
  dropped replies for USB too. Ports now take an `overflow` policy
  (IO-015-03): by default (`mark`) a nearly full queue spills past the slow
  port, which later writes `<< N bytes dropped >>`. The scheduler also asked
  the logger whether it was ready on every pass, formatting the held record
  each time, so a held record kept tasks late and the logger from its turn
  (on the H755, until the watchdog reset the board); it now asks only when
  the logger could take the turn. The H563 (33) and H755 (30) suites pass
  (2026-12-06), including the H755's UART stress bursts.
- [ ] G0 at the bench: press B1 and watch `io read button` go true; check LD4
  lights for `board led 1 on` (HIL checks the readback only).
- [ ] G0: stack guard (MPU region), HardFault-only fault record and health,
  unaligned-access audit, I2C and the shared bus driver, USB on PA11/PA12.
- [x] The STM32 bootloaders build with `-Dlogging=false` (they named
  `core::Context` without including it); CI builds the combination, and
  disabled log statements no longer warn "statement has no effect".
- [ ] Resident updater (single slot, UART receive): build it when a part needs
  field updates but cannot hold two images (target design, boot options).

- [x] Add optional TCP file upload/download on port 1002, with a Python client,
  create-only rw uploads, ro/rw downloads, filesystem reservation, bounded
  chunks, size/CRC validation, timeout and partial-file cleanup. H563 HIL
  uploaded a 290,114-byte OTA package, downloaded matching bytes on both mount
  modes, validated it through `ota init` without installing it, and checked
  existing-file protection, competing-client/lease rejection, disconnect,
  checksum and idle-timeout cleanup. Basic ls/rm/mkdir/rmdir also passed,
  including ro and nonempty-directory rejection. Temporary files/directories
  were removed. Observed
  stack watermark 4,360/473,776 bytes; zero heap attempts. ASan/UBSan 43/43,
  fake/no-logging 37/37 and both A/B ARM builds passed. H755 file transfers are
  build-tested only; physical power-cut/card-removal qualification is deferred.
  See [TCP file transfers](docs/guides/file-transfer.md).

- [x] Audit H755 data placement (docs/guides/memory.md, "Initialized data and
  placement"). DMA buffers were already in AXI SRAM and DTCM is two thirds
  free, so nothing moved; the logger queue (~5 KiB) is the one sizable DTCM
  buffer, and module buffers live inside composed objects with their control
  state. The audit found the composed objects constant-initialized into
  `.data` (96% zeros): `core::Static<T>` now builds them in `.bss` at startup,
  saving about 28 KiB of flash on the H755 and H563 consoles and 9.5 KiB on
  the H503.
- [x] Implement H563 A/B flash layout; see bootloader and reliability above.
- [x] Implement H563 bootloader selection by installation order and CRC-valid eligibility.
- [x] Implement cooperative inactive-slot OTA with chunk/final CRC, injected flash driver, and explicit flash layout.
- [x] Expand H563 `sd probe` with CSD/CID, CRC16-checked CMD17 reads, repeated 250 kHz/1 MHz comparisons, and read-only MBR/FAT BPB inspection. Five HIL probes passed (60 sector reads); connected 32 GB card reports FAT32, 32 KiB clusters. No card writes or filesystem mount.
- [x] Add read-only FatFs as a pinned submodule, injected block-device/volume APIs, file-backed host tests and an optional serialized filesystem module.
- [x] Add opt-in read-write mounting and new-file creation with sync/close,
  injected write/sync callbacks, host file writes and SPI response checks.
  H563 creation/remount/readback and overwrite refusal passed; 69 original-file
  read checks still pass with matching saved content samples. Two empty files
  from the initial busy-release diagnosis remain on the card; see storage docs.
- [x] Add `fs rm` / `Volume::remove`: files only, read-write mounts, copied
  command paths, metadata sync and open-handle/reentry protection. ASan/UBSan
  and logging-disabled storage tests passed; H563 create/remove/remount HIL
  passed with only its newly created temporary file removed.
- [x] Add timer-driven I2C GPIO bus clear, explicit `i2c reset`, deferred
  startup recovery, immutable controller-level address probing, and visible
  counter overflow. Move MCP3425 into `tasuki-drivers`.
- [x] H563 I2C HIL passed 2/2: three scans and 30 conversions, plus a real
  interrupted MCP3425 read recovered through both `i2c reset` and MCU startup.
  The injection verified SDA held low with MCU outputs released. No transaction
  timeouts, retained fault or heap attempts; observed stack use was 2,808 bytes.
- [x] Add an asynchronous SSD1306 128x64 driver with injected I2C, fixed
  framebuffer, 6x8 text, and an optional display module. H755 PB8/PB9 scan
  finds 0x3c; initialization/page-write commands exercised on hardware.
  See [display](docs/guides/ssd1306.md).
- [x] User visually confirmed the H755 OLED displays "Tasuki H755"
  (2026-09-23).
- [x] Add an automatic 1 Hz debug-display module with uptime, application
  rows, serial/version fields, manual pause/resume, and silent disable on
  absent/failed display initialization. H755 HIL verified automatic startup,
  paused counters, resumed full frames and zero new bus errors/timeouts.
  Silent absent-panel behavior is host-tested, not physical-disconnect tested.

- [x] Add task-only nested `yield()`, one eligible callback per call, bounded depth, context diagnostics and elapsed/self/nested accounting.
- [x] Integrate FatFs through a serialized filesystem worker and asynchronous SD reader that yields while waiting. Same-volume nested calls and competing requests fail immediately. See [storage](docs/guides/storage.md).

- [x] Validate H563 read-only FatFs mount/list, missing-file errors, media reservation,
  unmount/remount and watchdog health. Both SPI HIL cases passed; stack watermark
  2,936 bytes and zero heap requests after filesystem work on the initially
  empty card. No card writes.
- [x] Validate populated-card reads on H563: 69 read requests across six files,
  subdirectories, long filename, 512-byte sector and 32 KiB cluster boundaries,
  4 KiB previews, EOF and past-EOF handling; repeated/overlapping reads agree.
  Watchdog/fault checks passed. Host tests retain fragmented-file coverage.

- [x] Replace the fixed SD write delay with bounded SPI response polling,
  preserving CS, the original deadline, normal cleanup and per-window counters.
- [x] Extract SD initialization into `lib/storage/sd/initializer.h`: injected SPI
  handle, nonblocking request/tick/result, bounded idle retries, reusable
  completion and diagnostics. Keep board configuration and read-only
  inspection in the example. ASan/UBSan 33/33, H563 A/B build, format/lint and
  read-only H563 SD/filesystem HIL 2/2 passed; no card or OTP writes.
- [x] Add a cooperative wait helper that retains timeout/stop errors while
  pumping until peripheral-buffer ownership returns; add scheduler/watchdog
  integration coverage for suspended-task counters and progress grace.
  See [cooperative waiting](docs/guides/yield.md#waiting-for-buffer-release).

## Hardware qualification

Work that needs hands, fixtures or fault-injection hardware rather than code:
cutting power, pulling cables or cards, looking at a display, or a bench part
that is not wired yet. Software follow-ups stay in their sections above.

- [ ] Physical power-interruption qualification (needs someone to cut power):
  H755 and H563 A/B updates, the boot journal and OTP writes. Reset injection
  and the host flash models do not replace power-cut tests.
- [ ] Qualify H755 actual flash ECC injection and cache-enabled flash operations.
  Runtime checkpoint exhaustion/recovery has host-model coverage; hardware
  currently exercises reclamation in both directions.
- [ ] Stress injected H563 UART errors and DMA overflow/recovery, precision timing, and extended sleep/wake behavior; burst and overlength recovery checks already pass.
- [ ] Complete H755 injected USART3/DMA error recovery, physical LED/button confirmation, timing-accuracy, and extended sleep/wake hardware validation. Current command and burst checks do not cover those physical/fault-injection cases.
- [ ] Validate H755 USB sustained backpressure recovery on hardware.
- [ ] Stress H563 USB backpressure and host suspend/resume on hardware.
- [ ] Validate H563 static IPv4 on hardware.
- [ ] Extend H755 I2C qualification beyond SSD1306 writes (repeated START,
  stretching, bus clear), and qualify additional SPI modes/speeds.
- [ ] Qualify SPI DMA with D-cache enabled, injected timeout/error cleanup, card removal and recovery
  from an interrupted data block. An aborted DMA read during bring-up left this
  card sending the remainder of its block; repeated probes eventually restored
  it, but one-shot reinitialization after that fault is not guaranteed.
- [ ] Qualify write power-loss/media-removal behavior; add
  multiblock writes and further file operations separately.
- [ ] Qualify physical I2C clock stretching and repeated START with suitable
  fixtures; H755 SSD1306 writes do not exercise these cases.
- [x] Visually inspect SSD1306 test-pattern pixels and screen-edge coverage: checked by eye on the bench (2026-11-29), and the pattern looks right.
- [ ] Validate card-removal recovery, fragmented files on hardware, independent
  source-file comparisons and larger directory workloads.
