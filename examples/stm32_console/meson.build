# The full STM32 console as an app (docs/spec/apps.md). Unlike blinky, it
# composes itself from the resolved features: its module list
# (composition.hpp) and interrupt-route sources depend on them, so it reads
# the target tools/app.py resolved (machine-file properties in
# BUILD/tasuki-target.ini) before handing its sources to Tasuki, which links
# the libraries and builds the images.
#
#   python3 tools/app.py setup build/console --app examples/stm32_console[/VARIANT.io.yaml] \
#       [--board ...] [--fixture ...] [--features uart,usb,...] [--bootloader]
#   meson compile -C build/console
project('stm32-console', ['c', 'cpp'], meson_version: '>=1.3',
  default_options: ['cpp_std=c++20', 'cpp_eh=none', 'warning_level=3', 'buildtype=debug'])
if meson.get_external_property('tasuki_platform', '') == ''
  error('Configure this example with tools/app.py setup (it resolves the target)')
endif
board = meson.get_external_property('tasuki_target_board')
platform = meson.get_external_property('tasuki_platform')
features = meson.get_external_property('tasuki_features')
fixture_has = meson.get_external_property('tasuki_fixture_has')
bootloader = meson.get_external_property('tasuki_bootloader')

# One entry per component, in declaration order (later members may refer to
# earlier ones). Components come from the resolved feature list, plus boot
# with the bootloader and ota-net when both ota and net are selected.
# Fields: sources, include, members, modules, consoles, and one-line calls for
# the composition's early/failure/stop hooks. Behavior belongs in the C++
# types; Tasuki links the libraries each feature needs.
sd_dma = 'sd-dma' in features
# Bench hardware comes from the fixture: its facts name the devices it
# describes (targets/fixtures, docs/spec/targets.md#fixtures). The SD card
# and its filesystem need a fixture with a reader.
has_sd = 'sd-spi' in fixture_has
if ('sd' in features or 'fatfs' in features) and not has_sd
  error('The sd and fatfs features need an SD card reader: build with a fixture that ' +
        'describes one (--fixture bench-h563 or bench-h755)')
endif
file_ota = 'ota' in features and 'fatfs' in features
components = {
  # gen::Io comes from app.io.yaml (io.hpp). Its `io` runtime initializes and
  # recovers the buses the selected devices use, and provides io tree/stats/
  # scan/reset; it registers before any module using those buses.
  'io': {'include': ['io.hpp'],
    'members': ['gen::Io io{platform};'],
    'modules': ['io.runtime'],
    'stop': ['io.runtime.shutdown();'],
  },
  # One console over every byte-stream port the description gives it
  # (app.io.yaml `console`: USART3, USB, TCP 1000, each with its feature).
  'console': {
    'include': ['console/console.hpp'],
    'members': ['tasuki::console::Console<Event, Platform, std::tuple_size_v<decltype(gen::Io::console_ports)>> terminal{platform, io.console_ports, tasuki::console::format_named(gen::Io::console_format)};'],
    'consoles': ['terminal'],
  },
  # I2C1 users: IRQ routing and the I2cBus alias. Bus commands are `io
  # scan/reset/stats` from the io runtime.
  'i2c-bus': {
    'sources': ['irqs/i2c.cpp'],
    'include': ['i2c_probe.hpp'],
  },
  # Bench hardware from the fixture (targets/fixtures), keyed by its facts. The
  # MCP3425 is a gen::Io member read through the probe_V signal (`io read
  # probe_V`), so it needs no component of its own.
  'mcp3425': {},
  'ssd1306': {
    'include': ['display.hpp', 'debug_display.hpp'],
    'members': ['Display display{io.i2c1, I2cBus::device<gen::kOledBus>(io.i2c1)};',
                'DebugDisplay debug_display{platform, display, tasuki::build::kApplicationVersion, {nullptr, DebugDisplayLine}};'],
    'modules': ['display', 'debug_display'],
  },
  'nca9555': {
    'sources': ['irqs/i2c4.cpp'],
    'include': ['expander.hpp'],
    'members': ['Expander exp{platform, io.exp0};'],
    'modules': ['exp'],
  },
  'line-loopback': {
    'include': ['wire.hpp'],
    'members': ['Wire wire{io.wire0};'],
    'modules': ['wire'],
  },
  # Remote bus: the generated nodes need no component; the H563 adds a
  # display module for the H755's panel (named `display`, so not combined
  # with a local ssd1306 on the same board).
  'remote-ssd1306': {
    'include': ['remote_display.hpp'],
    'members': ['RemoteDisplay remote_display{io.h755, gen::Io::H755::device<gen::kRoledBus>(io.h755)};'],
    'modules': ['remote_display'],
  },
  # The SD card is a gen::Io member (the fixture's `sd0`, SPI1 DMA with
  # sd-dma); this adds its read-only `sd` diagnostics and the IRQ routes.
  'sd': {
    'sources': ['irqs/sd.cpp'] + (sd_dma ? ['irqs/sd_dma_' + platform + '.cpp'] : []),
    'include': ['sd_probe.hpp'],
    'members': ['SdProbe sd{io.sd0};'],
    'modules': ['sd'],
  },
  'fatfs': {'include': ['storage/module.hpp'],
    'members': ['tasuki::storage::Module<Event> filesystem{sd.block_device()};'],
    'modules': ['filesystem'],
  },
  'health': {
    'include': ['platform/stm32/boards/health.hpp', 'util/version_stamp.h'],
    'members': ['stm32::Health<Event> health{platform, tasuki::build::kApplicationVersion'
                + ('machine-check' in features ? ', machine.health_check()' : '') + '};'],
    'modules': ['health'],
    'early': (bootloader ? ['boot.attach(health);'] : [])
             + ['health.early(scheduler);'],
    'failure': ['health.initialization_failed(status, module);'],
  },
  'machine-check': {
    'include': ['machine_check/module.hpp', 'platform/stm32/families/stm32h5/machine_check.h'],
    'members': ['tasuki::machine_check::Module<tasuki::platform::stm32h5::MachineCheck, Event> machine{};'],
    'modules': ['machine'],
  },
  'boot': {
    'include': ['boot.hpp'], 'members': ['Boot boot{platform};'],
    'modules': ['boot'],
  },
  'otp-emulator': {'include': ['otp.hpp'], 'members': ['Otp otp{platform};'],
    'modules': ['otp.module'],
  },
  'otp': {'include': ['otp_hardware.hpp'],
    # Tasuki defines TASUKI_OTP_PROGRAMMING from its explicit otp_programming
    # option (never set for automated HIL).
    'members': ['HardwareOtp otp{platform, TASUKI_OTP_PROGRAMMING != 0};'],
    'modules': ['otp.module', 'otp'],
  },
  'ota': {'include': ['ota.hpp'],
    'members': [file_ota ? 'Ota<true> ota{platform, filesystem.read_file()};'
                         : 'Ota<> ota{platform};'],
    'modules': ['ota.module'],
  },
  'net': {
    'include': ['platform/stm32/boards/network.hpp'],
    'members': ['stm32::Network<Event> network{platform};'],
    'modules': ['network.module'], 'stop': ['network.stop();'],
  },
  'ota-net': {'include': ['ota_network.hpp'],
    'members': ['OtaNetwork ota_network{platform, network.service, ota};'],
    'stop': ['ota_network.stop();'],
  },
  'file-transfer': {
    'include': ['net/file_transfer.hpp'],
    'members': ['tasuki::net::FileTransferModule<Platform, Event> files{platform, network.service, filesystem.file_access()};'],
    'modules': ['files'],
  },
  # The uart, usb and tcp features select the console's ports in the
  # description (gen::Io members); only the UART sources are linked here.
  'tcp': {},
  'uart': {},
  'usb': {},
}
component_order = ['io', 'console', 'i2c-bus', 'mcp3425', 'ssd1306', 'nca9555', 'line-loopback', 'remote-ssd1306', 'sd', 'fatfs', 'machine-check', 'health', 'boot', 'otp-emulator',
                   'otp', 'ota', 'net', 'ota-net', 'file-transfer', 'tcp', 'uart', 'usb']
# Software features select their components; bench devices select theirs by
# the fixture facts they give (a display's component needs the display).
selected = bootloader ? ['boot'] : []
foreach name : features
  if name != 'ssd1306'
    selected += name
  endif
endforeach
foreach fact : fixture_has
  if fact in ['mcp3425', 'nca9555', 'line-loopback', 'ssd1306', 'remote-ssd1306']
    selected += fact
  endif
endforeach
selected += ('mcp3425' in selected or 'ssd1306' in selected) ? ['i2c-bus'] : []
selected += ['io', 'console']  # board signals and the console exist on every build
selected += 'ota' in features and 'net' in features ? ['ota-net'] : []

component_includes = []
component_members = []
component_consoles = []
component_modules = []
component_stop = []
component_early = []
component_failure = []
component_sources = []
foreach name : component_order
  if name not in selected
    continue
  endif
  entry = components[name]
  component_sources += files(entry.get('sources', []))
  foreach header : entry.get('include', [])
    component_includes += '#include "' + header + '"'
  endforeach
  foreach member : entry.get('members', [])
    component_members += '    ' + member
  endforeach
  foreach module : entry.get('modules', [])
    component_modules += ', ' + module
  endforeach
  component_consoles += entry.get('consoles', [])
  foreach call : entry.get('early', [])
    component_early += '      ' + call
  endforeach
  foreach call : entry.get('failure', [])
    component_failure += '      ' + call
  endforeach
  # Stop in reverse declaration order.
  foreach call : entry.get('stop', [])
    component_stop = ['      ' + call] + component_stop
  endforeach
endforeach
composition = configuration_data()
composition.set('INCLUDES', '\n'.join(component_includes))
composition.set('MEMBERS', '\n'.join(component_members))
composition.set('CONSOLES', ', '.join(component_consoles))
composition.set('MODULES', ''.join(component_modules))
composition.set('STOP', '\n'.join(component_stop))
composition.set('EARLY', '\n'.join(component_early))
composition.set('FAILURE', '\n'.join(component_failure))
configure_file(input: 'composition.hpp.in', output: 'composition.hpp', configuration: composition)

# The IO description: app.io.yaml, or the variant tools/app.py was given
# (hil.io.yaml, bitbang.io.yaml...). Tasuki adds the board's and fixture's.
io_description = meson.get_external_property('tasuki_description',
  meson.current_source_dir() / 'app.io.yaml')
meson.override_dependency('tasuki-app', declare_dependency(
  sources: files('appmain.cpp') + component_sources,
  include_directories: include_directories('.')))
# An app's own board (docs/spec/apps.md#an-apps-own-board): its code goes to
# Tasuki as dependencies. Nothing happens for a Tasuki board.
if meson.get_external_property('tasuki_board_directory', '') != ''
  foreach part : ['firmware', 'boot']
    meson.override_dependency('tasuki-board-' + part, declare_dependency(
      sources: files(meson.get_external_property('tasuki_board_' + part + '_sources')),
      include_directories: include_directories(
        meson.get_external_property('tasuki_board_includes'))))
  endforeach
endif
tasuki = subproject('tasuki', default_options: [
  'app_name=stm32-console',
  'app_description=' + io_description,
])
# The images (or program) also at the top of this build directory.
foreach image : tasuki.get_variable('app_images')
  custom_target(input: image, output: '@PLAINNAME@',
    command: tasuki.get_variable('app_image_copy'), build_by_default: true)
endforeach
# build-config.json: what was built, and every artifact's path.
configure_file(input: tasuki.get_variable('app_build_config'),
  output: 'build-config.json', copy: true)
foreach name, command : tasuki.get_variable('programming_commands')
  run_target(name, command: command)
endforeach
