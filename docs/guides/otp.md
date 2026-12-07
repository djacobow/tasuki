# OTP storage and validation

Backends include a persistent host model, a bank-B flash emulator, and the
STM32H5's real OTP (the H563, H533 and H503 share its 2 KiB OTP area). The real
adapter defaults to read-only. One explicitly authorized serial write and
permanent lock have been validated on the H563 DUT.
The complete hardware contract and qualification sequence are in
the [OTP service specification](../spec/services.md#svc-010)
and [STM32 OTP integration](../spec/stm32.md#stm32-015).

Use the host backend to try storing a serial number. See the
[record and cache contract](../spec/services.md#svc-011)
for the serial format, deduplication, and recovery after a failed lock.

## Composition

Link the Meson dependency `tasuki-file-otp` for the host model, or `tasuki-otp`
for the store and optional module with another driver. Within this repository,
the corresponding dependency variables are `file_otp_dep` and `otp_dep`.

```cpp
#include "otp/module.hpp"
#include "platform/host/otp.h"

namespace otp = tasuki::otp;
namespace host = tasuki::platform::host;

// The path and objects must outlive their borrowers. Create mode is exclusive:
// use OpenMode::existing to reopen this file on subsequent runs.
host::FileOtp backend("build/device.otp", host::FileOtp::OpenMode::create);
otp::Store store(backend.driver());
otp::Module<> provisioning(store);
```

Add `&provisioning` to the application's `ModuleList`. It scans during stage1;
other modules can read `store.serial()` in stage2. Without a scheduler, call
`store.init()` directly. `serial()` returns an optional borrowed string view;
a missing serial is valid empty storage, whereas `ready() == false` means the
store is unavailable. A view lasts until the next verified value change.

The module registers:

```text
otp serial
otp serial set "ABC 123" "ABC 123"
otp status
```

Both setter strings must match exactly. Quoting and escaping use the existing
command parser. The store works without logging or command dispatch; the module
still accepts commands in logging-disabled builds, with output elided.

## Persistent failure tests

```sh
meson test -C build/host otp --print-errorlogs
```

`FileOtp` opens only during initialization and exclusively locks its backing
file. Existing mode rejects missing or malformed files; create mode never
truncates an existing file. Files have a versioned 64-byte header and 32
128-byte physical images. Images track logical bytes, each halfword's write
state, and the permanent lock separately. Programmed `0xFFFF` data is consumed.

`fail_after(n)` injects a one-shot error after `n` durable mutation steps; zero
fails before any mutation. Each halfword persists intent, data, then completion;
the record's type halfword is last. The next step locks the row. Reopening a
file preserves every interrupted attempt. `inject_read_error()` models a
persistent per-halfword ECC failure. These APIs are fixture tools, not proof of
physical OTP behavior under power interruption.

`Store::snapshot()` reports used/appendable slots, anomalous earlier gaps,
invalid/unknown/unreadable records, the current serial's block and lock state,
and the last error's phase, block and status. An earlier gap is never reused.

## H563 bank-B emulator

Enable it explicitly on an H563 A/B build:

```sh
python3 tools/app.py setup build/boot-h563 --app examples/stm32_console/hil.io.yaml \
  --fixture bench-h563 --features otp-emulator
meson compile -C build/boot-h563
build/hil-venv/bin/python -B -m pytest tests/hil/nucleo-h563zi/test_otp.py \
  --hil --hil-config local/hil/nucleo-h563zi.toml -v
```

Neither OTP feature is selected by default. `otp-emulator` rejects builds without
`-Dbootloader=true` or with another board. Meson includes a separate composition
file; no conditional feature macros enter the application. HIL always installs
a factory image first and clears emulated records. Real OTP remains untouched.

`otp::FlashOtp` borrows a `boot::Flash` driver and a reserved sector base address.
The generated H563 layout exports `boot::kOtpEmulatorBase` (`0x08100000`) and
`boot::kOtpEmulatorSize` (8192 bytes). Metadata B remains at `0x08108000` and
application B at `0x0810A000`.

Each 256-byte physical slot contains a claim, a 64-byte record body, a commit,
and ten lock-attempt cells. Torn rows are consumed; a torn lock can retry in a
fresh cell of the same row. Valid records survive resets and A/B OTA. Only
factory main-flash mass erase clears the emulator; full storage never triggers
an erase. FileFlash tests enforce physical write-once addresses and inject torn
writes at every byte of every record phase.

Writes synchronously poll only operations accepted by their own driver. Each
flash-word wait is bounded to 100 ms and a finite poll count. A timeout disables
that emulator instance until reset and preserves its pending write buffer.
STM32 flash adapters retain shared peripheral ownership until the initiating
instance polls completion, even when hardware finishes earlier. Concurrent OTA
may cause an OTP request to return `busy`; the application can retry later.

Emulation establishes the record/service behavior, not the OTP fuse, MPU,
lock-option-byte, ECC/NMI, or physical power-cut behavior of the eventual real
OTP adapter.

Validation on NUCLEO-H563ZI covers serial commands on UART/USB/TCP, all 32 rows,
identical/full writes, confirmation rejection, reset retention, factory clearing,
torn-lock retry, byte-for-byte retention through A→B→A OTA, and serial writes
during both update directions. A busy request preserved the prior value while
OTA continued. Adjacent placeholder/metadata bytes remained unchanged. Physical
power-cut qualification is outside this validation.

The NUCLEO-H755ZI-Q has no OTP: the STM32H74x/H75x have no user OTP area, so
an H755 build rejects the `otp` feature (it needs a chip with OTP) and the
`otp-emulator` feature (it needs a board that reserves the emulator sector). A product on the H755 that needs provisioned identity would use
the host model's interface with a new backend (external memory, or a reserved
flash sector), not the H563 adapters.

## Real OTP: read-only first

Select the `otp` feature, with `-Dotp_programming=false`, on a board whose chip
has OTP (the H563, H533 or H503); it needs no bootloader.
The default programming setting is false. It prevents both data programming and
permanent lock changes at the driver boundary. All automated HIL runs reject a
build with real programming enabled, and the real-OTP test sends only read and
reset commands:

```sh
build/hil-venv/bin/python -B -m pytest tests/hil/<board>/test_otp_hardware.py \
  --hil --hil-config local/hil/<board>-otp.toml -v
```

Configure that local TOML to name the real-OTP build. As with other HIL tests,
factory provisioning replaces main flash but does not erase physical OTP.
Commands `otp status` and `otp serial` use the RAM cache. `otp_hw inspect <block>`
performs a guarded read and reports halfword counts, lock state and a fingerprint;
it does not expose unknown payload contents or write anything.

The H5 adapter checks the board's existing noncacheable/XN MPU mapping and
uses volatile 16-bit reads. Its NMI guard matches the OTP region and reported
address group, captures ECCDR before acknowledgement, and stays active through
the delayed exception. Programmed `0xFFFF` with no ECC indication is consumed;
only matching unwritten-cell indications classify a halfword as virgin. See
[ST's description of unwritten OTP reads](https://community.st.com/stm32-mcus-60/handling-ecc-errors-in-stm32h5-series-reading-unwritten-otp-and-flash-data-area-143933).

This DUT's read-only qualification found block 0 fully programmed and locked,
with contents not recognized by the new record format. Blocks 1–31 showed only
virgin halfwords, no locks and no read errors. Repeated scans and reset preserved
all fingerprints and locks. The subsequent explicitly authorized provisioning
stored `dave_nucleoh563_sn001` in block 1 at `0x08FFF040` and verified its
permanent lock. Block 0 and blocks 2–31 retained their fingerprints and locks.
The read-only firmware was restored; factory programming and reset preserved
the serial and all OTP fingerprints/locks (read-only HIL passed).

The NUCLEO-H533RE's read-only scan found all 32 blocks virgin, unlocked and
free of read errors, unchanged across repeated scans and reset: the virgin-cell
ECC classification (the `0x600` address-group bias) holds on that part too. The
H503 adapter is build-checked only; its reference manual (RM0492) is separate
from the H563/H533's (RM0481), so run the same read-only scan before relying
on it.

The hardware-validated provisioning path programs each
halfword once (type last), temporarily changes only the selected MPU region's
access permission, restores it, shares controller ownership with OTA/boot, and
checks effective OTPBLR_CUR locks without implicit reset. Further automated
hardware testing must use the read-only build and must not write or lock OTP.
Additional real writes require explicit user instruction. Physical power-cut
qualification remains deferred.
