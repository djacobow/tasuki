# FAT storage

Start with a local card and the `fs` commands below. To access the mounted
card from a computer, follow the [TCP file service guide](file-transfer.md).

Select the `fatfs` feature and initialize the pinned submodule:

```sh
git submodule update --init third_party/fatfs
meson configure build/host -Dfeatures=fatfs
meson test -C build/host storage --print-errorlogs
```

`tasuki-storage` provides an application-owned `storage::Volume` and optional
`storage::Module<Event>` command worker. Both receive a borrowed
`storage::BlockDevice`; neither depends on STM32 or a particular bus. The module's
commands route as `fs`. For more than one volume, name each instance, e.g.
`storage::Module<Event> card(sd, "sd"), internal(flash, "flash");`, and use
`sd mount`, `flash ls /` and so on. Each instance serializes only its own requests.
`tasuki-file-block` supplies a host file backend opened read-only by default (`open(path, true)` opts into writes).
The source is FatFs R0.16 patch 2 from the Zephyr mirror, pinned as a submodule.
Only its generic filesystem and Unicode sources are compiled; no Zephyr runtime
or disk driver is used.

Check the [filesystem limits](../spec/services.md#svc-015) when
selecting a card or choosing a filename.

## Ownership and cooperative execution

Construction only stores dependencies. `Volume::attach()` explicitly reserves
a numbered drive. FatFs's C disk API has no context argument, so a small fixed
registry maps drive numbers to borrowed block devices; it does not own a
singleton volume or card. Destruction releases registration. The device must
outlive its volume, and destruction must wait for operations to unwind.

Mounting acquires the device until unmount. The volume permits one open file or
directory. Calls use one execution thread; nested access to the same volume
returns `FR_LOCKED` immediately. Do not bypass the wrapper with direct FatFs
calls. This prevents a yielded task from waiting on its suspended ancestor.

The block device's read operation is synchronous from FatFs's perspective.
The SD adapter starts an asynchronous HAL transfer and calls
`scheduler().yield()` while it is pending. Each yield runs at most one eligible
task. Interrupts continue normally. An accepted transfer must finish or time out
before borrowed buffers can be released, even when the scheduler is stopping.
A fake adapter must advance time in its pump; yield itself does not advance time.
See [cooperative task yielding](../../PROJECT.md#core-006).

Block-device `read`, `write`, `sync` and `acquire` return a `core::Status` cause
rather than a flag: `not_running` (not ready or not acquired), `busy` (already
acquired), `invalid_argument` (bad range or size), or a device failure such as
`timeout` or `io_error`. The FatFs bridge maps these once to FatFs results; direct
consumers see the cause. The SD session maps HAL transfer failures the same way.

The command module copies arguments and schedules a one-shot worker. It returns
between directory entries and 16-byte preview records so logging/events can
drain. Slow filesystem work is not registered as a periodic watchdog heartbeat.
Commands return acceptance status immediately; completion/errors are logged later.
One request may be active at a time; another returns `busy`.

## Nucleo SD example

Use SPI1 with GPIO-controlled CS: H563 uses PA5/PG9/PB5 for SCK/MISO/MOSI;
H755 uses PA5/PA6/PB5. Both use PD14 for CS. Build the console example's
`storage` variant (the `sd`, `sd-dma` and `fatfs` features) for
`nucleo-h563zi` or `nucleo-h755zi-q`. See [SPI/I2C](spi-i2c.md) for the bus
contract.

```sh
python3 tools/app.py setup build/spi-h563 --app examples/stm32_console/storage.io.yaml --fixture bench-h563
meson compile -C build/spi-h563
```

After programming, issue:

```text
sd probe
fs mount
fs ls
fs ls "some directory"
fs read "some file.txt"
fs read "some file.txt" 512 128
fs unmount
```

`sd probe` initializes and validates the card before mount. A mounted volume
rejects another probe until unmounted. Listing stops after 256 entries.
Read emits hex/ASCII, defaults to offset zero and 128 bytes, and accepts 1–4096
bytes per request. It never sends binary file contents directly to a console port.

The initialized-card transport uses CMD17 and verifies each sector's CRC16.
It reads R1 and the data token incrementally, then clocks only the 512-byte
payload and CRC. The shared `lib/storage/sd/read.h` sequence needs a 516-byte
buffer, retains CS across all phases, and rejects a bad response before reading
the payload. A missing token is bounded by the transaction deadline. Both boards use
DMA for sector payloads with the `sd-dma` feature (without it, interrupts);
H563 uses GPDMA1 channels 1/2 and private SRAM staging. Both still use 1 MHz, single-block transfers.
Multiblock transfers and higher-speed qualification remain future work.
Only SDHC/SDXC cards are supported.
On a read failure, unmount and run `sd probe` again before remounting.
There is no hot-plug automount or card-detect pin contract.

### Reusable SD initialization

`lib/storage/sd/initializer.h` provides `tasuki::storage::sd::Initializer`,
independently of FatFs or an application module. It uses `tasuki-hal` and the
shared state-machine helper; construction only stores a SPI device handle.

```cpp
namespace sd = tasuki::storage::sd;
sd::Initializer initializer{spi_device};
// After power has settled, configure mode 0, 8-bit MSB-first, SCK <=400 kHz.
auto status = initializer.request();
// In a periodic task, while retaining exclusive use of the card:
initializer.tick();
if (auto result = initializer.result()) {
  // Check result->status; result->ocr and result->command aid diagnostics.
}
```

`request()` rejects overlap with `busy`; `result()` remains empty until the
accepted operation completes, and remains available until another request.
Keep the initializer and bus alive and stationary until completion. No method
waits for an interrupt; HAL callbacks only publish transfer completion.
The sequence supplies 80 clocks with CS inactive, CMD0/CMD8,
CMD55/ACMD41 until ready, and CMD58 to check power-up and SDHC/SDXC addressing.
Commands are separated by eight clocks with CS inactive. Each HAL transfer has
a 250 ms timeout, and ACMD41 is limited to 1,000 idle responses; the overall
elapsed limit depends on task cadence. Legacy SDSC cards are rejected.

The caller owns power settling, SPI configuration, bus exclusion and any data
rate changes after success. Initialization does not determine capacity: read
CMD9 and decode its CSD with `sd::card()` before constructing `sd::Transport`.
The example retains that step, CID reporting, repeated sector comparisons and
partition inspection. No initialization operation writes card sectors.

Extraction validation: ASan/UBSan passed 33/33, formatting and cppcheck passed,
and the H563 A/B images built. Host tests cover delayed completion, restart,
command framing, response offsets, idle retry exhaustion, invalid voltage
echo/OCR, immediate rejection and failure at every transfer. H563 read-only
HIL passed both cases: five probes, CRC-checked repeated sector reads,
filesystem mount/list/missing-file handling and remount. Watchdog and retained
fault checks passed, with zero heap attempts and 3,576 observed stack bytes
(not a worst-case bound). No card or OTP writes; H755 was not flashed.

### SD session

`lib/storage/sd/session.h` provides `tasuki::storage::sd::Session`: the whole card
lifecycle over an injected SPI device, with no logging and no board code. It
initializes the card, reads the CSD, switches to its 1 MHz data rate and then
exposes the card through `block_device()` for FatFs. `request()` and `reset()`
return `busy` while a probe or reset runs or while the block device is leased;
a failed probe, read or write clears readiness until the next `request()`.

```cpp
namespace sd = tasuki::storage::sd;
sd::Session session{spi_device,
                    {&board, SetRate, ActualRate},      // Speed hooks
                    {&controller, StartControllerReset}, // Reset hook
                    {&module, YieldToScheduler}};        // Transport pump
(void)session.request();
// From a periodic task:
session.tick();
if (session.ready()) {
  storage::Module<Event> fs(session.block_device());  // or Volume directly
}
```

An optional `Session::Observer` receives progress and failures, and may run
further reads after the CSD. The Nucleo example's `sd` module is exactly that:
it supplies SPI1 pins, clocks and DMA, and its observer reports the CID,
compares repeated CRC-checked reads at 250 kHz and 1 MHz, and walks the
partition table. Host tests drive the session against a model card
(`tests/sd_inspect/session.cpp`).

## Opt-in file creation

```text
fs unmount
fs mount rw
fs create "new-file.txt" "Hello from Tasuki"
fs unmount
fs mount
fs read "new-file.txt"
```

`fs mount` and `fs mount ro` mount read-only. Changing mode requires unmounting
first. The C++ API is `Volume::mount(bool writable = false)`; write mounts
require injected `write` and `sync` callbacks. Read-only protection is enforced
both in the wrapper and the FatFs disk bridge, even with a write-capable device.

`Volume::create(path)` uses `FA_CREATE_NEW`: existing files are never truncated.
`write(bytes, count)` reports the actual count (including short writes on full
media); `sync()` and `close()` report errors. The console command copies up to
128 bytes of text, creates a new file, writes, syncs and closes before logging
success. It adds no newline. Failure may leave an empty or partial new file;
creation is not an atomic transaction, and there is no automatic deletion,
overwrite, retry or power-loss guarantee. This phase does not expose append,
rename or formatting commands. With no RTC, FatFs uses the fixed date
in `lib/storage/config.h`.

The SD writer sends CMD24, checks R1 before sending the token/data/CRC16,
checks the data-response token, and polls eight-byte ready windows with CS held.
The final byte must be 0xff; earlier bytes can straddle busy release. Polling
stops immediately on readiness, then requires clean CMD13 status. The original
one-second HAL deadline bounds the whole command/data/poll transaction and is
never restarted by polling. No fixed programming delay remains. Failures
invalidate the example's media readiness; unmount/probe/remount before retrying.
The caller still busy-waits through yield: this improves latency, not sleeping
power consumption. Other tasks can run during the wait.

Protocol reference: [Elm-Chan's SD SPI write sequence](https://elm-chan.org/docs/mmc/mmc_e.html).
The SPI response-check action inspects already received bytes while CS remains
asserted and aborts later actions on mismatch.

## Removing files

```text
fs unmount
fs mount rw
fs rm "some directory/file.txt"
```

`fs rm` removes one file, including its long name and allocated clusters; it
does not accept directories or perform recursive deletion. Read-only mounts
return `write_protected`, missing files return `no_file`, and directories
return `denied` (the root path may return `invalid_name`). The C++ operation is
`Volume::remove(path)`. Open file/directory handles and nested operations are
rejected as `locked`.

The worker owns a copy of the path and reports completion asynchronously.
Lookup and unlink share one volume guard across yielded work. FatFs flushes
metadata and calls the device's sync hook before success. As with creation,
a write/sync failure can leave an operation partially applied; there is no undo
or power-loss guarantee.

## Firmware installation from SD

Enable `bootloader=true` and the `sd`, `fatfs` and `ota` features. Networking is
optional. The same `application.ota` package generated for TCP works from a
file, for either destination slot. Copy it to the SD card with a host reader,
safely eject the card, then reconnect it to the board.

```text
sd probe
fs mount
ota init "/application.ota"
ota status
# Wait for "OTA SD prepared" before installing.
ota install
# Wait for "OTA SD done: ok" before resetting.
board reset
```

`ota init` requires an existing read-only mount. If mounted read-write, first
`fs unmount`, then `fs mount`. Preparation validates the header, complete block
structure, exact file length and reconstructed destination-image CRC without
changing flash. It reports version, product/layout, image/package sizes and
slot, and keeps the file reserved indefinitely. It does not require or imply
`ota enable`, which still gates TCP uploads.

A second init, competing filesystem commands and TCP uploads return busy while
reserved. Conversely, an active TCP update prevents preparation. `ota disable`
abandons the prepared/active update and disables network uploads. Cleanup runs
in the worker after pending I/O releases its buffers. Success, failure and
abandonment release the reservation; failed attempts require a fresh init.
File reads and close finish before the last payload is submitted for flash
verification/commit. The volume remains reserved until installation ends.
A disable arriving after the durable commit cannot undo the completed install.

`ota install` rereads the header, streams bounded chunks when the engine is
ready, verifies the installed CRC from flash, and commits a pending trial image.
It never resets automatically. The current application continues to run, and
normal A/B trial confirmation/rollback rules apply after `board reset`.
`ota status` retains the SD path, phase, progress and result after cleanup.
The source file is never modified or removed. Media-removal recovery is still
subject to the underlying SD driver's qualification limits.

`lib/update/file.h` exposes the reusable worker and `lib/storage/read_file.h` its
borrowed I/O contract. Source operations may yield but must return only after
releasing borrowed I/O buffers. `storage::Module::read_file()` supplies the
FatFs adapter and excludes both queued and executing filesystem commands.
The optional `update::Module<Event, true>` adds the command handlers and a
one-shot file worker; flash-engine polling remains periodic. Keep all owners
stationary and alive through cleanup. Host tests exercise real file-backed
FatFs and FileFlash, malformed packages, partial reads, reservation conflicts,
read/seek/close errors, cancellation and protocol exclusion.

Hardware test (explicitly opts into replacing the inactive firmware slot,
without writing SD files or OTP):

```sh
TASUKI_HIL_SD_UPDATE_PATH=/application.ota build/hil-venv/bin/python -B -m pytest \
  --hil --hil-config local/hil/nucleo-h755zi-q-spi.toml \
  tests/hil/nucleo-h755zi-q/test_sd.py -k sd_update_opt_in
```

Copy a compatible paired A/B package first; it may be an older build. The case
starts from a factory image, reads the supplied package through the text file
preview command, independently reconstructs both images and compares installed
flash byte-for-byte. It checks that preparation leaves flash unchanged and
installs/boots/confirms A→B→A with concurrent console timers. H563 uses the shared case in
`tests/hil/nucleo-h563zi/test_spi.py`, with its own build/package/config.

## Failure and explicit recovery

There are no automatic retries or recovery commands. After a transfer timeout,
HAL cleanup must finish before the SD call returns and releases its buffers.
Cleanup failure faults the SPI controller; successful cleanup only establishes
that the bus and borrowed buffers are safe to reuse. It does not establish the
card's protocol state.

`storage::sd::Transport::failed()` latches after an accepted-transfer error,
bad response/CRC, or abandoning a started sequence. Later reads and writes on
that instance fail without bus traffic. Inspect `status()` for the failure;
`aborted` means the caller's pump abandoned the SD sequence, after waiting for
any accepted HAL transfer. This adds no HAL cancellation API. Invalid arguments,
reentry, and preflight abandonment before bus activity do not poison a usable
transport. Reconstruct it only after explicit card initialization. Failed reads
may have copied earlier sectors; discard their output. Failed writes may have
changed media and must not be replayed automatically.

The example marks the block device unavailable after a failed I/O. Release
any OTA file reservation (`ota disable`, then wait for cleanup) and unmount
before attempting recovery:

```text
fs unmount
sd reset
# Wait for SPI1 reset: ok. The card is still unavailable.
sd probe
# Only after SD ready:
fs mount
```

`sd reset` repairs the controller only; `sd probe` attempts initialization and
read-only inspection once. Both reject leased/mounted media. `sd stats` reports
controller fault, card readiness, and the last SD error. A failed probe leaves
readiness false and may require a physical card power cycle. No speculative
clocks are sent to finish an interrupted block, because an interrupted write
could otherwise be completed unintentionally. Application policy chooses when
to retry or power-cycle; the library does neither automatically.

<a name="h563-dma-follow-up"></a>
<a name="h563-injected-dma-timeout-and-explicit-recovery"></a>
<a name="h755-timeout-follow-up"></a>

## Validation

See the [board support and validation matrix](../spec/stm32.md#stm32-003)
for hardware coverage and the [testing guide](testing.md) to run the suites.
