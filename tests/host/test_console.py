"""Check interactive dispatch, explicit shutdown, and EOF without shutdown."""
import re
import subprocess
import pytest


def test_output(request):
    executable = request.config.getoption("--test-binary")
    if not executable:
        pytest.skip("Meson supplies --test-binary")
    result = subprocess.run(
        [executable],
        input='help\nconsole echo "Hello World"\nconsole exit extra\n'
              'log format timestamped\nconsole echo again\nconsole exit\n',
        text=True, capture_output=True, timeout=5, check=True)
    if request.config.getoption('--test-logging') == 'enabled':
        lines = result.stdout.splitlines()
        # The plain format (docs/spec/io.md, IO-015-19): the command marked
        # "> ", its reply bare, its errors marked "! "; the startup line is
        # a diagnostic line, in the timestamped format.
        assert re.match(r'^\[\d{3}:\d{2}:\d{2}:\d{2}\.\d{3}\] I console\.init {10}: ',
                        lines[0]), lines[0]
        for expected in ['> help', 'console:', '> console echo "Hello World"',
                         'Hello World', '> log format timestamped']:
            assert expected in lines, result.stdout
        assert any(line.startswith('! console exit: ') and
                   line.endswith('(status invalid_argument)') for line in lines), result.stdout
        # From its reply on, every line has the log prefix.
        timestamped = lines[lines.index('> log format timestamped') + 1:]
        for context, message in [('terminal.LogFormat', 'Log format timestamped'),
                                 ('console.Echo', 'again'), ('console.Exit', 'Exiting')]:
            assert any(line.endswith(f'{context:<22}: {message}') for line in timestamped), \
                result.stdout
        for line in timestamped:
            assert re.match(r'^\[\d{3}:\d{2}:\d{2}:\d{2}\.\d{3}\] [DIWEF] .{22}: ', line), line
    else:
        assert not result.stdout, result.stdout
    # EOF is deliberately not an exit signal. Close stdin and verify it stays alive,
    # then terminate externally for cleanup; a timeout is the expected observation.
    process = subprocess.Popen([executable], stdin=subprocess.DEVNULL,
                               stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    try:
        try:
            process.wait(timeout=0.3)
        except subprocess.TimeoutExpired:
            pass
        else:
            raise AssertionError(f'EOF stopped console: {process.returncode}')
    finally:
        process.terminate()
        process.communicate(timeout=5)
