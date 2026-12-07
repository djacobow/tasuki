# Testing

C++ tests use Catch2 and run through Meson. Python checks use pytest, including
factory/package tooling, programming plans, host process behavior, consumer
builds, and [board-specific hardware-in-the-loop tests](../spec/stm32.md#stm32-014).

## Portable tests

Install the Python test dependencies into your development environment:

```sh
export UV_CACHE_DIR="$PWD/build/uv-cache"
uv venv build/venv
source build/venv/bin/activate
uv pip install meson ninja -r requirements-test.txt
meson test -C build/host --print-errorlogs
python3 -B -m pytest -q
```

Meson supplies the built executables to the host process tests and runs the
example-apps test (`tests/apps`), which builds each host example as its own
project. A direct pytest run executes portable tooling tests; checks needing a
Meson-built executable skip.
It does not import Watcher or access hardware. Fixture-generating scripts remain
build tools rather than collected tests. CI installs the same pinned pytest.

To build the host example apps directly:

```sh
python3 -B -m pytest tests/apps/test_apps.py --app-work build/apps-pytest
```

The STM32 examples (blinky, storage) are built in CI through `tools/app.py`
on every board that supports them; build one locally the same way
([blinky](../../examples/blinky/README.md)).

Use `python -B` to keep Python bytecode out of the source tree. pytest's cache
lives under `build/pytest-cache/`. pytest imports test files in importlib mode
(`pytest.ini`), so test files in different directories may share a name; a
test file never imports another test file, and helpers shared between them
live in `*_cases.py` modules that the directory puts on `sys.path`.

## H563 HIL prerequisites

The opt-in [TCP file-transfer test](file-transfer.md) is available for either
board with an SD card and the `file-transfer` feature. Set
`TASUKI_HIL_FILE_TRANSFER=1` and select `tests/hil/nucleo-h563zi/test_files.py` (or the
H755 equivalent). It factory-provisions firmware, creates uniquely named
temporary files, verifies binary upload/download on rw/ro mounts, validates the
uploaded OTA package without installing it, and checks disconnect/checksum
cleanup. It removes its successful test file and unmounts afterward; a failing
test may leave its uniquely named file for inspection. Real OTP is never written.

- NUCLEO-H563ZI connected through ST-LINK (SWD and its UART).
- CN13 USB-C data connection to the host.
- CN14 Ethernet connected to a DHCP LAN reachable from the host.
- ARM compiler, GDB, OpenOCD, Python 3.11+, and the pinned HIL dependencies.
- A console example build for the board with the bootloader, UART, USB,
  networking and the TCP console port (the `hil` variant).

Every selected hardware test **mass-erases main flash and programs/verifies the
factory image** before it runs. This includes filtered and single-test runs;
there is no reuse-installed-firmware option. Factory provisioning clears both
slots and metadata, installs confirmed A, invalidates the old retained fault
record in RAM, clears bank-B emulated OTP, and leaves real OTP untouched. Closing
other UART/USB terminals and TCP clients avoids competing readers or
the TCP console port's single-client limit.

```sh
export UV_CACHE_DIR="$PWD/build/uv-cache"
uv venv build/hil-venv
# Reinstall Watcher to honor commit-pin changes even with the same package version.
uv pip install --python build/hil-venv/bin/python --reinstall-package watcher \
  -r requirements-hil.txt

export PATH="$PWD/tools/external/arm-gnu-toolchain-15.2.rel1-x86_64-arm-none-eabi/bin:$PATH"
python3 tools/app.py setup build/boot-h563 --app examples/stm32_console/hil.io.yaml \
  --fixture bench-h563 --probe-serial <ST-LINK-serial>
cp tests/hil/nucleo-h563zi.toml.example local/hil/nucleo-h563zi.toml
```

HIL configurations name one bench's probes, serial devices and paths, so they
are local files: keep them in `local/` (`local/hil/<board>.toml`), which git
ignores and no build step deletes. `build/` is not the place: it can be
removed and regenerated at any time.

Edit `local/hil/nucleo-h563zi.toml` with the board's ST-LINK serial
(`probe_serial`), the ST-LINK UART and Tasuki USB paths from
`/dev/serial/by-id/`, the build directory, and GDB path. Use
`/dev/serial/by-id/` paths rather than numbered `ttyACM` devices. The HIL
fixtures require the features the `hil` variant selects (they read the
build's `build-config.json`, which records every artifact's path) and the
board's bench fixture, which adds attached devices such as the SD reader and
makes the console write every line in the timestamped log format the checks
read ([TGT-009-06](../spec/targets.md#tgt-009-06)). The suite
recompiles the selected build before programming, so the factory HEX, both
slot ELFs and OTA package match.

### Bringing a bench up

The suite uses an OpenOCD server that is already running for its board; it
does not start one, or stop another debugger. `tools/hil.py` checks the
bench and starts it:

```sh
python3 tools/hil.py status                    # attached ST-LINKs, their configurations, servers
python3 tools/hil.py up local/hil/nucleo-h563zi.toml   # or: up nucleo-h563zi
python3 tools/hil.py down nucleo-h563zi        # when finished
```

`up` refuses, with the fix, when:

- the ARM compiler on `PATH` is not the one the build was configured with,
  or there is none (the suite recompiles the build, and Meson finds the
  compiler on `PATH`);
- the configuration names no `probe_serial`, that ST-LINK is not attached,
  or the build's `probe_serial` option differs;
- the build is not configured for the configuration's board, has no
  `build-config.json` at its top, or the configuration's GDB is missing.

It then starts OpenOCD for that ST-LINK on the configuration's `gdb_port` and
`tcl_port` (defaults 3333 and 6666; no GDB port for a configuration without
`gdb`, and never a telnet port), waits until it answers, and logs to
`build/hil/openocd-<board>.log`. A server already answering on the Tcl port
is left alone. `up local/hil/pair.toml` brings up both boards of the pair.
Close GDB sessions before running a suite.

Several boards may stay attached: each configuration names its own ST-LINK
and ports, so their servers run side by side. Run the suites themselves one
board at a time. H563 and H755 have separate suites; the runner skips tests
for the other board. Select `tests/hil/nucleo-h563zi` or
`tests/hil/nucleo-h755zi-q` when running a single board suite.

To start a server by hand instead (an H5 board; see `tools/flash.py`'s
`openocd_target` for the H7's extra settings):

```sh
~/install/stmicro/openocd/bin/openocd \
  -f interface/stlink-dap.cfg -c 'transport select dapdirect_swd' \
  -c 'adapter serial <ST-LINK-serial>' \
  -f target/stm32h5x.cfg -c 'adapter speed 1800' \
  -c 'reset_config srst_only srst_nogate connect_assert_srst' \
  -c 'gdb_port 3333' -c 'tcl_port 6666' -c 'telnet_port disabled'
```

```sh
build/hil-venv/bin/python -B -m pytest --hil --hil-config local/hil/nucleo-h563zi.toml \
  tests/hil -q --junitxml=build/hil/results.xml

# Shorter selections still start each test from factory firmware:
build/hil-venv/bin/python -B -m pytest --hil --hil-config local/hil/nucleo-h563zi.toml \
  tests/hil -m 'not slow' -q
build/hil-venv/bin/python -B -m pytest --hil --hil-config local/hil/nucleo-h563zi.toml \
  tests/hil/nucleo-h563zi/test_watchdog.py -q
```

### NUCLEO-H503RB and NUCLEO-H533RE

The small boards have a USB-only suite (`tests/hil/small_cases.py`, run from
`tests/hil/nucleo-h503rb/test_h503.py` or `tests/hil/nucleo-h533re/test_h533.py`):
console commands and the timer, the button and LED signals, health (watchdog
status, hardware CRC, and a fault and a watchdog hang each captured and
retained across the reset they cause), a USB command burst, software reset
with USB re-enumeration, and the bench SSD1306's I2C transfer counts (what the
panel shows still needs a person to look). The build needs the USB console port,
health and the bench fixture; no bootloader, UART, network or GDB is used. The
health checks provoke their fault through OpenOCD: stop at the health
heartbeat (an ordinary task, so interrupts are enabled), plant an instruction
in RAM (`udf`, or a branch to itself) and resume there; the capture code's
`bkpt` is stepped over so the reset follows. Each test mass-erases main flash
and installs the console ELF. The UART console port is present in the image but
untested here.

```sh
python3 tools/app.py setup build/hil-h533 --app examples/stm32_console/console.io.yaml \
  --board nucleo-h533re --fixture bench-h533 --features otp \
  --probe-serial <ST-LINK-serial>
cp tests/hil/nucleo-h533re.toml.example local/hil/nucleo-h533re.toml   # then edit
python3 tools/hil.py up nucleo-h533re
build/hil-venv/bin/python -B -m pytest --hil --hil-config local/hil/nucleo-h533re.toml \
  tests/hil/nucleo-h533re -q
```

### NUCLEO-G0B1RE

The G0 has no user USB connector, so its suite (`tests/hil/nucleo-g0b1re/test_g0.py`,
also from `small_cases.py`) talks to the UART console port on the ST-LINK's virtual
COM port: commands and the timer, the button and LED signals, bursts of 16
commands, and software reset. There's no health module on the G0 yet, so
there are no fault or watchdog cases. Bursts stay at 16 commands, as in the
H563's UART stress test: the UART has no flow control, and a longer burst
arrives faster than its replies can drain, so the log queue drops some (and
counts them).

```sh
python3 tools/app.py setup build/hil-g0 --app examples/stm32_console/app.io.yaml \
  --board nucleo-g0b1re --fixture bench-g0b1 --features uart --probe-serial <ST-LINK-serial>
cp tests/hil/nucleo-g0b1re.toml.example local/hil/nucleo-g0b1re.toml   # then edit
python3 tools/hil.py up nucleo-g0b1re
build/hil-venv/bin/python -B -m pytest --hil --hil-config local/hil/nucleo-g0b1re.toml \
  tests/hil/nucleo-g0b1re -q
```

The USB console port is flow controlled: when its 512-byte receive ring cannot take
another 64-byte packet, the device NAKs the host until the console has consumed
input, so nothing is dropped. The burst test sends 34 commands (476 bytes,
within the ring) and then 200 (2,800 bytes), and checks that every command is
answered and no input is counted as dropped.

One fixture owns board access for the run. HIL rejects pytest-xdist and holds
an exclusive lock per board against concurrent runs of that board in this
checkout. Tests execute
serially and must not depend on their order. Missing prerequisites or failed
programming are setup errors, not skipped tests. Ordinary CI runs portable
checks only; HIL requires explicit selection and the physical board.

## Coverage and diagnostics

| Tests | Checks |
| --- | --- |
| Console | UART/USB/TCP commands and timers, software reset, USB reconnect, application/bootloader version identity |
| Network | 1,400-byte ping and repeated TCP reconnect |
| UART | Two stress cycles: bursts, maximum-length lines, recovery, TX counters |
| Faults | UsageFault, BusFault, MemManage and HardFault frame/CRC/status; valid PSP, stack-limit overflow, inaccessible PSP; reset with core debugging disabled |
| Watchdog | Latched task-progress failure; startup-hang capture and rollback of unconfirmed B; interrupt-masked hang resets without a new frame |
| OTA | Disabled listener, corrupt chunk, disconnect/timeout/disable/reset/link-loss interruption, restart from zero, pending-image replacement, A-to-B-to-A updates with concurrent timers |
| Boot metadata | Journal rollover and sector reclamation; both eligible images failing CRC, reset loop and factory recovery |

Watcher manages asynchronous text streams and their cleanup. Binary OTA keeps
its protocol client; byte-level UART stress uses a helper under `tests/hil/nucleo-h563zi/`
with an exclusive UART lease. GDB experiments stop at known execution points
and preserve fault records before resuming reset. Teardown releases connections
and resets the board, including after a failed assertion. A subsequent test
always reprograms factory state.

Artifacts live under `build/hil/`: a build log, a manifest with the HIL
configuration, the build's resolved features and SHA-256 artifact hashes, per-test raw port transcripts, OpenOCD/GDB logs, retained records,
and the requested JUnit report. Fixed artifact paths describe the latest run;
archive that directory before another run if its evidence needs preserving.
The unattended fault test disables core debugging while leaving ST-LINK physically
connected. Link-loss injection powers down the Ethernet PHY through its management
register; it does not unplug the cable. Physical power interruption remains
deferred; reset tests do not substitute for power-cut qualification. Cable-unplug
tests, LED appearance and button presses are not automated by this suite. H755
uses the separate suite below for reliability and, with a bootloader build, A/B OTA.

## Version identity checks

Application major/minor come from the top-level Meson project version. Bootloader
major/minor use `boot_version_major` and `boot_version_minor`. Both stamps include
the Git commit, dirty flag, and `version_build`; its local default is `4294967295`,
displayed as `local`. `board version` prints application identity, and the
bootloader prints its identity on UART before selecting an image.

CI passes `GITHUB_RUN_NUMBER` as `-Dversion_build` and checks the generated
application and bootloader JSON stamps against the OTA header:

```sh
python tools/verify_version.py --build build/boot --number "$GITHUB_RUN_NUMBER"
```

Portable `version-tool` tests exercise clean/dirty Git state, local/CI build
numbers, invalid values and artifact mismatches. A separate build can override
bootloader major/minor to verify they remain independent of application versions.

### Facts a bench lacks right now

A fixture names a bench's intended hardware. When something is temporarily
missing, such as the SD card while it sits in another board's reader, list
the fact in the local HIL TOML and the tests that need it skip, saying so:

```toml
absent = ["sd-card"]
```

### OTP emulator selection

`tests/hil/nucleo-h563zi/test_otp.py` requires the `otp-emulator` feature; it skips when
that backend is absent. It covers all console ports, exact deduplication,
confirmation rejection, reset retention, exhaustion, factory clearing, torn-lock
recovery, bidirectional OTA retention and serial writes during OTA. Emulator
fault injection is separate from physical OTP and power-interruption validation.

### Real OTP is read-only in automation

The DUT may already contain records or device keys. Each H5 board's
`test_otp_hardware.py` (cases in `tests/hil/otp_cases.py`) runs only with the
real backend (the `otp` feature) and compares per-block read classifications,
fingerprints and locks across repeated reads and reset. It makes no assumption
of virgin contents and never sends serial setters or lock requests. HIL rejects
`otp_programming=true` for every suite. Initial physical write/lock qualification
is separate, deliberate work; after that validation succeeds, all subsequent
automated real-OTP checks remain read-only. Use emulators for mutation tests.

### Two-board remote bus

`tests/hil/pair/test_remote.py` uses both boards at once: each serves its I2C1
and LD3 over UDP and uses the other's ([remote bus](../spec/io.md#io-018)).
Configure a HIL build per board with the `hil` variant and the board's pair
fixture (`--fixture pair-h563` or `pair-h755`, which add the remote bus to
the other board and turn on `remote-bus`), and a single-board HIL TOML for
each, then copy
[`pair.toml.example`](../../tests/hil/pair.toml.example) to `local/hil/pair.toml`
naming those two TOML files. Start both OpenOCD servers, then:

```sh
python3 tools/hil.py up local/hil/pair.toml
build/hil-venv/bin/python -B -m pytest --hil --hil-pair local/hil/pair.toml \
  tests/hil/pair -q
```

The fixture builds and factory-programs both boards for every case. Board
addresses are read from `net status`; the client finds its server by UDP
broadcast on the shared LAN. The cases check discovery, the H563's MCP3425
read from the H755 against the direct read (2 LSB), SSD1306 page writes from
the H563, LD3 driven remotely with readback (and the H563's IDR), and recovery
after a debugger reset of the server board. They print round-trip latency.
Without `--hil-pair` the pair cases skip.

### Byte-stream bridge

`tests/hil/nucleo-h563zi/test_streams.py` needs an H563 HIL build with the
`stream-bridge` feature (TCP 2000 bridged to the USB port; the console keeps
USART3 and TCP 1000) and `socat` on the host. Configure it like the other HIL
builds with `stream-bridge` added to `-Dfeatures=`, point a single-board HIL
TOML at it, and run that file. The fixture runs
`socat <usb device>,raw,echo=0 PIPE` to echo the USB serial device; the test
sends 16 KiB to TCP 2000 and expects it back intact, and checks the console ports on
USART3 and TCP 1000 at once. Other suites assume USB is a console port, so run
them on a build without `stream-bridge`.

### IO devices and signals

These tests run through the `io` runtime's commands
([IO specification](../spec/io.md)). Each needs its bench: build with the board's
fixture (`-Dfixture=bench-h563` or `bench-h755`, [targets](../spec/targets.md#tgt-008)),
whose facts `build-config.json` records. A test whose fact the build's
fixture lacks skips and names it.
Select them by file as for the bridge.

| Test | Board, fixture fact | Wiring | Checks |
| --- | --- | --- | --- |
| `nucleo-h563zi/test_signals.py`, `nucleo-h755zi-q/test_signals.py` | both, none extra (fixture `bench-h563` for the probe case) | User button B1 and LD1-LD3 | The button reads low; each LED written with `io write` reads back through its input register; `probe_V` (H563) gives fresh readings in range |
| `nucleo-h563zi/test_i2c.py` | H563, fixture with `mcp3425` | MCP3425 at 0x68 on PB8/PB9 | Three resets and scans of `i2c1` with 30 fresh `probe_V` readings; recovery of a deliberately interrupted read by `io reset` and by the runtime on its own |
| `nucleo-h755zi-q/test_expander.py` | H755, fixture with `nca9555` | NCA9555 at 0x20 on I2C4 (PF14/PF15); P1.0 and P1.3 joined through 500 ohm | Scan and `io tree`; five `exp loopback 8 11` passes; single-step direction and level changes; lines released to inputs |
| `nucleo-h755zi-q/test_lines.py` | H755, fixture with `line-loopback` | PA8 and PE11 joined through a resistor | Ten `wire loopback` passes on MCU `io::gpio::Line`s, then both lines read high as inputs |
| `nucleo-h755zi-q/test_display.py` | H755, `ssd1306` | SSD1306 at 0x3c on I2C1 | Display commands and the bus counters in `io stats` (see [SSD1306](ssd1306.md)); the picture itself needs a person |

`tests/hil/signal_cases.py` holds the button, LED and fresh-probe helpers both
suites share. Only one of the two joined lines is driven at a time in the
loopback tests, so the resistor limits any current.

### H755 reliability and A/B HIL

The H755 suite covers the M7 console and sleeping M4, with networking, UART and
USB enabled. It has its own A/B tests and does not run H563 OTP tests. For a
standalone build, set up `build/net-h755` with
`python3 tools/app.py setup build/net-h755 --app examples/stm32_console/network.io.yaml --board nucleo-h755zi-q --probe-serial <H755-ST-LINK-serial>`
(features `uart,usb,health,net,tcp`, no bootloader), and copy
[`nucleo-h755zi-q.toml.example`](../../tests/hil/nucleo-h755zi-q.toml.example) to `local/hil/nucleo-h755zi-q.toml`.
Fill in that board's stable serial paths and toolchain path. The fixture verifies
that the Meson board/options and probe selection match its configuration.

For A/B coverage, configure `build/boot-h755` the same way with the `hil`
variant (`hil.io.yaml`, which adds `ota` and the bootloader); set `build = "build/boot-h755"` and `bootloader = true` in the
local HIL TOML. The suite then provisions `factory.hex`, including the fixed M4,
and records the bootloader, both M7 ELFs, package, and factory image in its
artifact manifest. A/B cases skip for a standalone configuration.

Give its configuration ports apart from the H563's (`gdb_port = 3335`,
`tcl_port = 6668`), then:

```sh
python3 tools/hil.py up nucleo-h755zi-q
build/hil-venv/bin/python -B -m pytest --hil \
  --hil-config local/hil/nucleo-h755zi-q.toml tests/hil/nucleo-h755zi-q -q
```

GDB ports 3335/3336 address M7/M4. The suite uses M7 port 3335 and Tcl port 6668;
the H563 server can remain connected on its separate ports. HIL sessions remain
serialized by the shared board lock. Every H755 test erases main flash and
programs/verifies both core images, then clears retained fault RAM. It never
programs OTP or changes option bytes. The artifact manifest includes both ELFs.

Tests cover UART/USB/TCP commands, hardware/software/incremental CRC agreement,
large-packet ping, reconnect/reset, UART bursts, basic and floating-point fault
frames, configurable exceptions, retained health failures, startup failure/hang,
and interrupt-masked watchdog reset. H755 IWDG1 has no early-warning interrupt:
an arbitrary hang resets without a captured frame; a cooperative health failure
can still be recorded before feeding stops.

The A/B cases exercise confirmed A/B startup, bidirectional OTA with concurrent
timers, trial-watchdog rollback, corrupt-confirmed fallback, both-images-invalid
reset/factory recovery, and a bootloader hang. They seed a full metadata sector
in each direction to force runtime checkpoint/reclamation, and compare both
fixed-image sectors before and after OTA. `ota-timing.log` and
`journal-timing.log` under each test's artifact directory record host-observed
command round-trip times; these include network/host overhead and are not direct
scheduler latency measurements. The watchdog still enforces task progress.

Physical power cuts, actual flash ECC injection, and cache-enabled flash-operation
qualification remain separate work; simulated torn-write tests do not replace
those hardware checks.

### Heap and stack checks

Both board suites include `test_memory.py`. It checks zero `_sbrk` requests at
startup and after UART/USB/TCP command/statistics traffic and Ethernet load,
then verifies explicit heap denial. OTA tests also record the uploading image's
watermark/counters before reboot and both destination slots after startup. Artifacts include `*-memory.json` and
raw `*-stack.bin` dumps. See [STM32 memory](memory.md) for the policy and limits
of binary inspection and watermark measurements.

## Optional SPI SD fixture

Build either Nucleo console example with the `sd` feature to include `sd probe`.
`tests/hil/nucleo-h563zi/test_spi.py` and `tests/hil/nucleo-h755zi-q/test_sd.py` share the cases
in `tests/hil/sd_cases.py`, with board-specific HIL configurations. SPI1 uses
PA5/PG9/PB5 on H563 or PA5/PA6/PB5 on H755 for SCK/MISO/MOSI, with PD14 GPIO CS
on both. The suite checks five full read-only inspections: startup, CSD/CID, CRC-checked repeated
sector reads at 250 kHz/1 MHz, and partition/filesystem identification, followed
by health/fault queries. It expects a card supporting at least 1 MHz.
With the `fatfs` feature, the same HIL file also checks read-only mount, listing,
missing-file errors, media reservation, unmount/remount and watchdog health.
The `storage` host test exercises actual FatFs over a synthetic file image plus
scripted async SD completion/error paths. See [storage](storage.md).
The portable `sd-inspect` test covers wire decoding and malformed on-card data.
The read-only cases factory-provision main flash through the normal HIL fixture
and never write the card or real OTP. The separate `test_create_file_opt_in`
case requires `TASUKI_HIL_SD_WRITE_PATH=new-unique-name.txt`; it creates that
new file, refuses overwrite, syncs/closes, remounts and verifies the contents.
It then removes its newly created file and verifies absence after remounting,
including read-only/root-directory rejection checks. A used name is an error,
not permission to replace or remove an existing file. Real OTP remains untouched. See [SPI/I2C](spi-i2c.md) for wiring and scope.
The `sd-dma` feature (in the storage profile) moves payloads by DMA; omitting it keeps the
interrupt-only path. The inspection case verifies nonzero DMA chunk/byte
counts when enabled and zero counts when disabled.

With `-Dbootloader=true`, `TASUKI_HIL_SD_UPDATE_PATH=/app_h563.ota` (or another
compatible package path) enables the file-update A→B→A case. It reads the
supplied package without modifying the card, independently reconstructs both
images, compares flash before/after preparation, checks exclusive updater and
filesystem ownership, installs both directions with concurrent TCP timers,
and verifies the installed bytes and trial confirmation. Full-flash snapshots
use bounded 256 KiB debug reads so a slower ST-LINK link does not exceed the
per-request timeout. First-install stack/heap inspection uses the known
factory ELF; later images may come from an older compatible package.
`TASUKI_HIL_SD_FOREIGN_PATH=/application.ota` separately opts into rejection
of a package for the other product, with reservation cleanup checks.

The portable `hal` test covers both buses using scripted backends, including
callback chaining, stale alarms, contention, and concurrent result publication.

Watchdog progress fault injection selects its target by module and task name,
not registration index, so optional application modules do not redirect the
fault. It uses debugger memory expressions without calling target functions or
requiring a Python-enabled ARM GDB.

### SD timeout injection (opt-in)

`TASUKI_HIL_SD_FAULT=1` enables
`tests/hil/nucleo-h563zi/test_sd_timeout.py` or `tests/hil/nucleo-h755zi-q/test_sd_timeout.py`
with the matching board configuration and an `sd-dma` build. Both use
`tests/hil/sd_timeout_cases.py`; only the debugger target, DMA request injection
and register addresses differ.
It factory-programs the board and interrupts a read-only sector transfer by
redirecting its DMA request through GDB. It checks timeout cleanup, disabled
DMA/interrupts, released CS, the unavailable-card latch, and explicit reset.
It then attempts card initialization once and records whether it succeeded.
This deliberately leaves a card mid-block; manual SD power cycling may be
needed before or after the test. Keep it out of unattended suites. No SD or
OTP writes are performed.

The H755 SSD1306 fixture uses PB8/PB9 with a 128×64 panel at 0x3c. With
`ssd1306` selected, run `tests/hil/nucleo-h755zi-q/test_display.py` through the normal
`--hil --hil-config ...` workflow. It starts from a factory image, checks automatic startup, then pauses the
status renderer to scan and exercise clear/pattern/text over UART and USB.
It verifies the paused counters stay unchanged and live mode resumes at 1 Hz. Visual
confirmation remains a separate manual check.

### Example apps and Tasuki pins

The examples under `examples/` are apps with their own Meson projects; their
`subprojects/tasuki` is a symlink to this repository, so they always build
against the current checkout (`tests/apps` for the host examples, and CI's
blinky and storage steps for the STM32 ones). A project of your own pins
Tasuki with a wrap: set `revision` to a full commit hash that has been pushed,
and keep upgrades pinned to commits rather than branches.

CI also compiles file-transfer and SSD1306 integration on both boards, with
ADC/display sharing on H563. Keep this integration coverage updated when adding
features; portable algorithm tests alone do not compile board composition.
