# TCP files and directories

The optional `file-transfer` feature adds a binary file service on TCP port
1002. It requires `net` and `fatfs`; it is independent of the TCP console port on
1000 and the flash OTA protocol on 1001. The full STM32 profile includes it.
The protocol and filesystem lease live in `lib/storage/`; the scheduler/TCP
adapter lives in `lib/net/file_transfer.hpp`.

## Usage

First initialize the card and mount it using the console:

```text
sd probe
fs mount rw
```

Upload a new file, then download it for an independent comparison:

```sh
python3 tools/files.py 192.168.1.207 put build/boot-h563/application.ota /test-image.ota
python3 tools/files.py 192.168.1.207 get /test-image.ota build/readback.ota
cmp build/boot-h563/application.ota build/readback.ota
```

Uploads require a read-write mount and never overwrite an existing path.
Downloads work on either read-only or read-write mounts. The host downloader
also refuses to overwrite an existing local file. Paths support spaces; quote
those arguments in the shell. Parent directories must already exist. The client also supports these basic
operations (no recursion, wildcards, overwrite, or automatic parent creation):

```sh
python3 tools/files.py 192.168.1.207 ls /
python3 tools/files.py 192.168.1.207 mkdir /updates
python3 tools/files.py 192.168.1.207 ls /updates
python3 tools/files.py 192.168.1.207 rm /updates/old.ota
python3 tools/files.py 192.168.1.207 rmdir /updates
```

`put` and `get` copy host→target and target→host respectively. `ls` prints
file/directory type, byte size, and name, and works on either mount mode.
`rm`, `mkdir`, and `rmdir` require rw. `rm` accepts files only; `rmdir` accepts
empty directories only. Metadata success follows FatFs synchronization;
mutations are not atomic against power loss and cannot be undone on disconnect.

For SD OTA, switch back to a read-only mount before preparing the package:

```text
fs unmount
fs mount
ota init /test-image.ota
```

Then use the existing `ota install` and explicit `board reset` workflow.
Uploading a file does not itself validate an OTA package, write MCU flash,
install firmware or reset the target.

## Ownership and failure

If a transfer fails, check the mount mode and destination path. If cleanup
left a partial upload, inspect it before removing it on a writable mount.
The [transfer contract](../spec/services.md#svc-016) defines
acknowledgment, cleanup and retry behavior.

## Wire format (version 1)

Implementing another client? Use the [wire format and operation codes](../spec/services.md#svc-017).

## Validation

See the [board support and validation matrix](../spec/stm32.md#stm32-003)
for hardware coverage and the [testing guide](testing.md) to run the suites.
