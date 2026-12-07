"""HIL never runs without explicit selection, configuration and factory flashing."""
import fcntl
import json
import hashlib
from pathlib import Path
import re
import socket
import subprocess
import sys
import tomllib

import pytest

# pytest's importlib mode leaves sys.path alone: put this directory's helpers
# (build_config, board, *_cases) on it for the board directories' tests.
sys.path.insert(0, str(Path(__file__).resolve().parent))

import build_config  # noqa: E402
from board import Board, ROOT  # noqa: E402


def require_openocd(config, path):
    """Fail early, with the fix, when the board's OpenOCD server is not up."""
    port = config.get('tcl_port', 6666)
    try:
        socket.create_connection(('localhost', port), timeout=2).close()
    except OSError:
        pytest.fail(f'No OpenOCD answers on Tcl port {port}; start it with '
                    f'python3 tools/hil.py up {path} (docs/guides/testing.md)')


@pytest.fixture(scope='session')
def hil_config(request):
    if not request.config.getoption('--hil'):
        pytest.fail('HIL requires --hil')
    path = request.config.getoption('--hil-config')
    if not path:
        pytest.fail('HIL requires --hil-config with UART, USB, build and GDB paths')
    if hasattr(request.config, 'workerinput') or request.config.getoption('numprocesses', default=0):
        pytest.fail('One board requires serial test execution; do not use pytest-xdist')
    config = tomllib.loads(Path(path).read_text())
    build_config.ABSENT = set(config.get('absent', []))
    keys = ((build_config.console_transport(config), 'build') if build_config.small(config)
            else ('uart', 'usb', 'build', 'gdb'))
    for key in keys:
        if key not in config:
            pytest.fail(f'Missing HIL configuration: {key}')
    build = Path(config['build']).resolve()
    options = build_config.options(build)
    board_name = build_config.board_name(config)
    if board_name not in build_config.FAMILIES:
        pytest.fail('HIL supports ' + ' or '.join(build_config.FAMILIES))
    if not build_config.load(build).get('fixture'):
        # The fixture also sets the console's format to the standard log line,
        # which every check reads (docs/spec/targets.md, TGT-009-06).
        pytest.fail(f'HIL build requires its bench fixture; configure with --fixture '
                    f'bench-{board_name[7:11]}')
    bootloader = config.get('bootloader', board_name == 'nucleo-h563zi')
    for key, value in dict(board=board_name, bootloader=bootloader).items():
        if options.get(key) != value:
            pytest.fail(f'HIL build requires {key}={value}')
    if not build_config.load(build).get('logging', True):
        # Every check reads command replies, which are log calls.
        pytest.fail('HIL build requires logging; configure without --no-logging')
    if build_config.small(config) and build_config.console_transport(config) == 'uart':
        if 'uart' not in build_config.features(build):
            pytest.fail('HIL build requires the uart feature; configure with tools/app.py setup '
                        f'BUILD --app examples/stm32_console/app.io.yaml --board {board_name} '
                        f'--fixture bench-{board_name[7:11]} --features uart')
    elif build_config.small(config):
        # The USB console (software) and the bench's SSD1306 (its fixture).
        if 'usb' not in build_config.features(build) or \
                'ssd1306' not in build_config.fixture_has(build):
            pytest.fail('HIL build requires the usb feature and its bench fixture; configure '
                        'with tools/app.py setup BUILD --app examples/stm32_console/console.io.yaml '
                        f'--board {board_name} --fixture bench-{board_name[7:11]}')
    else:
        # The console example's hil variant selects these (with bootloader=true).
        required = {'usb', 'net', 'tcp'} | ({'ota'} if bootloader else set())
        missing = required - build_config.features(build)
        if missing:
            pytest.fail(f'HIL build requires features {",".join(sorted(missing))}; configure '
                        'with tools/app.py setup BUILD --app examples/stm32_console/hil.io.yaml '
                        f'--fixture bench-{board_name[7:11]}')
    if options.get('otp_programming', False):
        pytest.fail('Automated HIL forbids real OTP programming; use -Dotp_programming=false')
    require_openocd(config, path)
    if config.get('probe_serial') and options.get('probe_serial') != config['probe_serial']:
        pytest.fail('Meson probe_serial must match HIL probe_serial')
    # Hold ownership before building/flashing, through every teardown. Each
    # board has its own lock, so different boards can run at once (each with
    # its own OpenOCD ports).
    output = ROOT / 'build/hil'
    output.mkdir(parents=True, exist_ok=True)
    with (output / f'board-{board_name}.lock').open('w') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            pytest.fail('Another HIL session owns this board')
        with (output / 'build.log').open('w') as log:
            subprocess.run(['meson', 'compile', '-C', str(build)], check=True, stdout=log, stderr=subprocess.STDOUT)
        # Every image the run may program or inspect, by artifact name
        # (build-config.json records the paths).
        names = (('factory', 'firmware', 'slot_b', 'package', 'bootloader')
                 if config.get('bootloader', board_name == 'nucleo-h563zi') else ('firmware',))
        names += ('second_core',) if board_name == 'nucleo-h755zi-q' else ()
        images = {name: build_config.artifact(build, name) for name in names}
        for image in images.values():
            if not image.is_file():
                pytest.fail(f'Missing firmware artifact: {image}')
        manifest = dict(config=config, build=build_config.load(build),
            artifacts={name: hashlib.sha256(image.read_bytes()).hexdigest()
            for name, image in images.items()})
        (output / 'manifest.json').write_text(json.dumps(manifest, indent=2))
        yield config


@pytest.fixture
def board(hil_config, request):
    output = ROOT / 'build/hil' / re.sub(r'[^a-zA-Z0-9_.-]', '_', request.node.nodeid)
    output.mkdir(parents=True, exist_ok=True)
    selected = build_config.board_name(hil_config)
    if selected not in request.node.path.parts:
        pytest.skip(f'requires {request.node.path.parent.name} board')
    device = Board(hil_config, output)
    try:
        device.factory()
        yield device
    finally:
        try:
            # Release any debugger halt; leave the installed image running.
            device.control('reset run')
        finally:
            device.close()


@pytest.fixture(scope='session')
def pair_config(request):
    """Both boards of the two-board fixture (tests/hil/pair.toml.example)."""
    if not request.config.getoption('--hil'):
        pytest.fail('HIL requires --hil')
    path = request.config.getoption('--hil-pair')
    if not path:
        pytest.skip('two-board HIL requires --hil-pair')
    pair = tomllib.loads(Path(path).read_text())
    configs = {}
    # Roles are the remote-bus server names (targets/fixtures/pair-*.io.yaml).
    for name, expected in (('h563', 'nucleo-h563zi'), ('h755', 'nucleo-h755zi-q')):
        if name not in pair.get('boards', {}):
            pytest.fail(f'--hil-pair must name boards.{name}')
        config = tomllib.loads(Path(pair['boards'][name]).read_text())
        if config.get('board') != expected:
            pytest.fail(f'{pair["boards"][name]} is not the {name} configuration')
        build = Path(config['build']).resolve()
        fixture = f'pair-{name}'
        if build_config.load(build).get('fixture') != fixture:
            pytest.fail(f'{name} build requires the {fixture} fixture; configure with '
                        'tools/app.py setup BUILD --app examples/stm32_console/hil.io.yaml '
                        f'--board {expected} --fixture {fixture}')
        require_openocd(config, path)
        configs[name] = config
    output = ROOT / 'build/hil'
    output.mkdir(parents=True, exist_ok=True)
    with (output / 'pair.lock').open('w') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            pytest.fail('Another HIL session owns the boards')
        for name, config in configs.items():
            with (output / f'build-{name}.log').open('w') as log:
                subprocess.run(['meson', 'compile', '-C', str(Path(config['build']).resolve())],
                               check=True, stdout=log, stderr=subprocess.STDOUT)
        yield configs


@pytest.fixture
def pair(pair_config, request):
    """Both boards, factory-programmed, keyed by name; addresses come from net status."""
    base = ROOT / 'build/hil' / re.sub(r'[^a-zA-Z0-9_.-]', '_', request.node.nodeid)
    boards = {}
    try:
        for name, config in pair_config.items():
            output = base / name
            output.mkdir(parents=True, exist_ok=True)
            boards[name] = Board(config, output)
            boards[name].factory()
        yield boards
    finally:
        for device in boards.values():
            try:
                device.control('reset run')
            finally:
                device.close()
