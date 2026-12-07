# Programming STM32 boards

Every STM32 build that makes firmware has three programming targets. In an
app build the app's `meson.build` defines them from the `programming_commands`
Tasuki exports ([applications spec](../spec/apps.md#app-009)):

```sh
meson compile -C build/blinky flash-plan     # build, then print both commands; no hardware
meson compile -C build/blinky flash          # STM32CubeProgrammer
meson compile -C build/blinky flash-openocd  # OpenOCD
```

Each builds its images first, then runs `tools/flash.py`. Programming uses
ST-LINK over SWD, connects under hardware reset (connect the probe's NRST),
writes and verifies each image, then resets to run. Flash addresses come from
the images. The targets never change option bytes and never run as part of a
normal build or test.

**Which images.** Without the bootloader, the app's `<app>.elf`; programming
erases only the sectors it writes. With `bootloader=true`, the factory image
(`factory.hex`: the bootloader, a confirmed slot A and its metadata), after
erasing all main flash. OTP is never erased. On the NUCLEO-H755ZI-Q the
sleeping M4's image is included (inside `factory.hex` with the bootloader,
as a second ELF without), so both cores are programmed in one invocation
before the reset; set
both cores' boot addresses as described under
[the H755 console](boards.md#stm32h755-console-m7-and-sleeping-m4).

**Which probe.** The ST-LINK serial comes only from the Meson option
`probe_serial`, fixed when the build is configured: nothing is looked up
when a target runs, and no target, board or HIL file supplies it. Set it at
setup or later:

```sh
python3 tools/app.py setup build/blinky --app examples/blinky --board nucleo-h533re \
  --probe-serial 003400453434511534313937
```

Like any Meson option it persists across reconfigures (a later `tools/app.py
setup` lists it among the options it keeps), and `meson configure
build/blinky -Dtasuki:probe_serial=...` sets it too. Tasuki's own builds have
no programming targets. The commands name the probe (`sn=<serial>` for
CubeProgrammer, `adapter serial <serial>` for OpenOCD).

Before programming, `tools/flash.py` checks the attached ST-LINKs (on Linux,
through `/sys/bus/usb/devices`):

- A build that names a probe that is not attached is refused.
- A build that names no probe is refused when more than one ST-LINK is
  attached, since each tool would program whichever it finds first. With one
  attached, it programs that one.

`flash-plan` prints the same finding as a note and still prints the
commands. A HIL configuration's `probe_serial` (`local/hil/<board>.toml`) is
not used for programming; `tools/hil.py up` and the harness check that it
matches the build's option ([testing](testing.md#bringing-a-bench-up)).

**Which tools.** `STM32_Programmer_CLI` and `openocd` are found from the
`cubeprogrammer` and `openocd` options if set, then under
`~/install/stmicro/STM32CubeProgrammer/bin` (also
`~/install/STM32CubeProgrammer/bin`) and `~/install/stmicro/openocd/bin`, then
on `PATH`:

```sh
python3 tools/app.py setup build/blinky --app examples/blinky \
  --openocd /path/to/openocd --cubeprogrammer /path/to/STM32_Programmer_CLI
```

OpenOCD needs ST's H5/H7/G0 target scripts and the `stlink-dap` interface; use
the installed ST distribution for H5 support. `flash-plan` never contacts
hardware and prints both commands even when the tools are not installed, so
it also works on CI. Command construction is tested automatically. OpenOCD
and GDB programming and image verification have been exercised on the H5 and
H7 boards; that does not certify every programmer backend or probe
configuration.

## Try a TCP firmware update

On a NUCLEO-H563ZI with Ethernet, use the full console's HIL variant for a
factory image with health checks, the bootloader, and OTA. Initialize its
[network dependencies](networking.md) and the USB device library first.

```sh
python3 tools/app.py setup build/boot --app examples/stm32_console/hil.io.yaml
meson compile -C build/boot flash-plan
```

The plan selects `factory.hex`. Factory programming erases main flash
and installs a confirmed slot A. When ready, use the programming target
for your probe. On the UART console port, check `boot status`, obtain the
board's address with `net status`, then enter `ota enable`. From the host,
using the address the board reported:

```sh
python3 tools/ota.py 192.168.1.207 build/boot/application.ota --reboot
```

After reboot, use `boot status` to see the new slot and its confirmation
after five healthy seconds. See [OTA and trial boot](../spec/services.md#svc-004)
for image eligibility, interrupted transfers and rollback.
