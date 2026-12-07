"""The USB CDC console (console port1 in every HIL build): flow control under
bursts far beyond its receive ring. Shared by every board with USB."""


def port1_counters(board, usb):
    """USB console (port1) rx bytes and dropped input bytes from board stats."""
    match = board.query(usb, 'board stats',
                        r'console port1: rx (\d+) tx \d+ bytes, (\d+) dropped input bytes')
    errors = usb.watch_for(r'console port1: (\d+) dropped writes, (\d+) line errors')
    assert errors.group(1, 2) == ('0', '0'), errors[0]
    return int(match[1]), int(match[2])


def check_burst(board, usb):
    """Back-to-back commands over USB, far beyond the 512-byte receive ring.

    The USB port is flow controlled (usb.hpp): when the ring cannot take
    another 64-byte packet the device NAKs the host until the console has
    consumed input, so every command of a burst is answered and nothing is
    counted as dropped.
    """
    command = b'board version\r'
    usb.drain()
    for count in (34, 200):  # 476 bytes (fits the ring), then 2,800 bytes
        usb.send(raw=command * count)
        for _ in range(count):
            usb.watch_for(r'board\.Version\s*: Application ', timeout=5)
        assert port1_counters(board, usb)[1] == 0
    board.query(usb, 'board timer 10000', 'Timer fired')
