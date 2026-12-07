"""Small boards: one console, and on the H5s the bench's SSD1306.

The NUCLEO-H503RB and NUCLEO-H533RE are tested through their USB CDC
console, the NUCLEO-G0B1RE through its ST-LINK UART (board.console, opened
by board.console_ready; build_config.console_transport): no network,
bootloader or GDB. Each test starts from a mass erase and the console image
(board.factory). Health faults are provoked through OpenOCD (halt, plant an
instruction in RAM, resume there) and read back over the console after the
reset. The SSD1306 checks are I2C transport counts; what the panel shows
still needs a person to look.
"""
import binascii
import re
import shutil
import subprocess
import time

from board import ROOT

import build_config
import usb_cases


def _port(board):
    """The console port the transport is on (examples/stm32_console/app.io.yaml):
    the UART is port0, USB port1."""
    return 0 if build_config.console_transport(board.config) == 'uart' else 1


def port_counters(board, stream):
    """The console port's rx bytes and dropped input bytes from board stats
    (its first row; the second must show no dropped writes or line errors)."""
    port = _port(board)
    match = board.query(stream, 'board stats',
                        rf'console port{port}: rx (\d+) tx \d+ bytes, (\d+) dropped input bytes')
    errors = stream.watch_for(rf'console port{port}: (\d+) dropped writes, (\d+) line errors')
    assert errors.group(1, 2) == ('0', '0'), errors[0]
    return int(match[1]), int(match[2])


def check_commands(board):
    usb = board.console
    board.query(usb, 'help', 'list all commands')
    board.query(usb, 'board version', 'Application ')
    board.query(usb, 'board timer 200000', 'Timer fired', timeout=5)
    board.query(usb, 'board led 1 toggle', 'LED 1')
    board.query(usb, 'board button', 'Button')
    rx, dropped = port_counters(board, usb)
    assert rx > 0 and dropped == 0


def check_signals(board, button_kind='level', released='low'):
    """B1 reads as not pressed, and the user LED follows writes. The H5
    boards declare the button without a polarity, so it is a level that
    reads low; the G0 declares it active low, so it is a boolean that reads
    false (each board's board.io.yaml)."""
    usb = board.console
    board.query(usb, 'io signals', rf'button id \d+ in {button_kind} ')
    board.query(usb, 'io read button', rf'button: {released}, \d+ us old \(last attempt ok\)')
    for state in ('true', 'false', 'true', 'false'):
        board.query(usb, f'io write led1 {state}', re.escape(f'> io write led1 {state}'))
        time.sleep(0.25)  # two readback periods
        board.query(usb, 'io read led1', rf'led1 readback: {state}, \d+ us old')


def check_burst(board):
    usb_cases.check_burst(board, board.usb)


def check_uart_burst(board):
    """Bursts of 16 back-to-back commands over the UART, as on the H563
    (tests/hil/nucleo-h563zi/uart_stress.py).

    The UART has no flow control. Commands arrive faster than their echoes
    and replies drain at 1 Mbaud; the console takes the next line only once a
    whole reply fits (docs/spec/io.md, IO-015-17), so a burst this size waits
    in the input buffer and every command is answered.
    """
    uart = board.console
    command = b'board version\r'
    uart.drain()
    for _ in range(5):
        uart.send(raw=command * 16)
        for _ in range(16):
            uart.watch_for(r'board\.Version\s*: Application ', timeout=5)
        assert port_counters(board, uart)[1] == 0
    board.query(uart, 'board timer 10000', 'Timer fired')


def check_health(board):
    """The watchdog runs, nothing is retained, and hardware CRC agrees."""
    usb = board.console
    board.query(usb, 'health status', 'Watchdog running')
    board.query(usb, 'health fault', 'No retained failure')
    for text in ['', '123456789', 'x' * 117]:
        expected = binascii.crc32(text.encode())
        board.query(usb, f'health crc "{text}"', f'CRC32 {expected:08x} .*agree')


# RAM for a planted instruction: inside the 2 KiB fault/exception-stack
# reserve at the start of SRAM, which nothing uses until a fault.
PLANT = 0x20000400


def _heartbeat(board):
    """Address of the health module's heartbeat task: an ordinary task, so a
    stop there has interrupts enabled (as tests/hil/board.py's GDB
    experiments use it on the H563 and H755)."""
    nm = shutil.which('arm-none-eabi-nm') or str(
        ROOT / 'tools/external/arm-gnu-toolchain-15.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-nm')
    symbols = subprocess.run([nm, '-C', str(board.artifact('firmware'))],
                             capture_output=True, text=True, check=True).stdout
    for line in symbols.splitlines():
        if 'HealthModule<' in line and line.endswith('::Heartbeat()'):
            return int(line.split()[0], 16)
    raise AssertionError('no health heartbeat symbol in the firmware')


def _run_planted(board, halfword, bkpt_required=True):
    """Stop at the heartbeat (interrupts enabled there; a halt at an arbitrary
    point usually lands in the idle sleep, with PRIMASK set), plant one
    instruction in RAM and run it as thread code. Then let the fault path
    finish: with a debugger attached the capture code stops at `bkpt` after
    saving the record (as tests/hil/board.py fault_experiment expects), so
    step over it and resume into the reset. A watchdog capture can lose that
    race (the IWDG may expire between the early warning's save and its
    `bkpt`), so there the reset alone is accepted: the record is saved first."""
    board.console.close()
    board.usb = board.uart = board.console = None
    heartbeat = _heartbeat(board)
    board.control(f'halt; bp {heartbeat:#x} 2 hw; resume')
    board.control('wait_halt 5000')
    board.control(f'rbp {heartbeat:#x}')
    primask = board.control('reg primask')
    assert primask.strip().endswith('0x00'), primask
    board.control(f'mwh {PLANT:#x} {halfword:#x}; reg pc {PLANT:#x}; resume')
    try:
        board.control('wait_halt 15000')
    except RuntimeError:
        if bkpt_required:
            raise
        return
    pc = int(re.search(r'0x[0-9a-fA-F]+', board.control('reg pc'))[0], 16)
    instruction = int(board.control(f'read_memory {pc:#x} 16 1').split()[-1], 0)
    assert instruction == 0xbe00, f'halted at {pc:#x} on {instruction:#06x}, not the capture bkpt'
    board.control(f'reg pc {pc + 2:#x}; resume')


def check_fault_capture(board):
    """A fault (UDF in a task: a usage fault, whose handler Tasuki enables) is
    captured and retained across the reset it causes."""
    _run_planted(board, 0xde00)  # udf #0
    usb = board.console_ready()
    board.query(usb, 'health fault', 'Retained failure: usage_fault')
    board.query(usb, 'health clear', 'cleared')
    board.query(usb, 'health fault', 'No retained failure')


def check_watchdog_capture(board):
    """A hang with interrupts enabled stops the watchdog feed; its early-warning
    interrupt captures the frame before the reset."""
    _run_planted(board, 0xe7fe, bkpt_required=False)  # b . (spin; branches to itself)
    usb = board.console_ready()
    board.query(usb, 'health fault', 'iwdg_early_warning')
    board.query(usb, 'health clear', 'cleared')


def check_reset_and_reconnect(board):
    """`board reset` restarts the MCU and the console answers again. USB
    re-enumerates, so a reconnect shows the reset. The ST-LINK UART stays
    open across it, so there the fresh startup banner on the same stream is
    the proof (a reconnect alone would pass if nothing reset)."""
    console = board.console
    if build_config.console_transport(board.config) == 'uart':
        console.drain()
        console.send(raw=b'board reset\r')
        console.watch_for(r'board\.init\s*: Tasuki STM32\w+; type help', timeout=5)
    else:
        console.send(raw=b'board reset\r')
        time.sleep(0.5)
        board.console_ready()
    board.query(board.console, 'board timer 10000', 'Timer fired')


def check_display(board, label):
    usb = board.console

    def counters():
        match = board.query(usb, 'io stats',
                            r'i2c1: reads=0 writes=(\d+) completed=(\d+) failed=(\d+) timeouts=(\d+)')
        return tuple(int(match[i]) for i in range(1, 5))

    # The status view starts at boot: one initialization plus 1 Hz frames.
    # These boards are ready within a second of reset, so wait for them.
    deadline = time.monotonic() + 5
    while counters()[0] < 34:
        assert time.monotonic() < deadline, counters()
        time.sleep(0.5)
    board.query(usb, 'display live off', 'Live display off')
    time.sleep(.25)  # let an accepted page sequence finish
    board.query(usb, 'io scan i2c1', r'I2C1.*scan|I2C1.*ACK', timeout=10)
    usb.watch_for(r'30 .*\*', timeout=5)  # 0x3c answers
    usb.watch_for(r'I2C scan complete', timeout=5)
    before = counters()

    def update(command):
        board.query(usb, command, re.escape('> ' + command))
        match = usb.watch_for(r'SSD1306 update complete|status busy|SSD1306: .*', timeout=5)
        assert match[0] == 'SSD1306 update complete'

    update('display init')
    for _ in range(5):
        update('display pattern')
        update('display clear')
        update(f'display text "Tasuki {label}"')
    after = counters()
    assert after[0] - before[0] == 258  # as on the H755: same driver and panel
    assert after[2:] == (111, 0)  # only the 111 unoccupied scan addresses NACK
    time.sleep(1.2)  # manual commands paused live updates
    assert counters() == after
    board.query(usb, 'display live on', 'Live display on')
    time.sleep(3.25)
    board.query(usb, 'display live off', 'Live display off')
    time.sleep(.25)
    resumed = counters()
    assert resumed[0] - after[0] in (48, 64)  # three or four 1 Hz frames
    assert resumed[2:] == after[2:]
    board.query(usb, 'display live on', 'Live display on')
