subdir('catch2')
# Shared fixtures remain in tests/support.hpp.
test_support_dep = declare_dependency(include_directories: include_directories('.'),
  dependencies: [fake_dep, catch_dep])
subdir('core')
subdir('format')
subdir('consumers')
subdir('instances')
subdir('health')
subdir('lifecycle')
subdir('yield')
subdir('hal')
subdir('io')
subdir('io_signals')
subdir('io_remote')
subdir('io_streams')
subdir('sessions')
subdir('mcp3425')
subdir('mcp4728')
subdir('nca9555')
subdir('bitbang')
subdir('gpio')
subdir('ssd1306')
subdir('sd_inspect')
subdir('state_machine')
subdir('reliability')
subdir('machine_check')
subdir('otp')
subdir('events')
subdir('commands')
subdir('console_input')
subdir('usb_console')
subdir('uart_output')
subdir('timers')
subdir('logging')
subdir('stm32h5')
# TSan owns allocator interceptors; other configurations test allocation.
if not get_option('b_sanitize').contains('thread')
  subdir('allocation')
endif
if platform == 'host'
  subdir('host')
endif
subdir('examples')
subdir('programming')
subdir('docs')
subdir('io_check')
subdir('targets')
subdir('collection')
if 'net' in features
  subdir('network')
endif

subdir('usability')
subdir('application')
subdir('console_library')
if platform == 'host' and get_option('b_sanitize') == 'none'
  # The host example apps, built as their own projects (docs/spec/apps.md).
  subdir('apps')
endif

if 'fatfs' in features
  subdir('storage')
endif
