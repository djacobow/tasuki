"""Target descriptions: loading, cross-checks, feature resolution, Meson output."""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import textwrap
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

from tasuki_io import targets  # noqa: E402
from tasuki_io.bindings import discover, load_chip, load_interfaces  # noqa: E402
from tasuki_io.diagnostics import IoError  # noqa: E402

WORK = ROOT / "build" / "targets_test"
LOADED = targets.load()
BOARD_FILES = sorted((ROOT / "platform").glob("*/boards/*/board.yaml"))
BUILD_KEYS = ("board_linker_script ", "board_system_source ", "board_startup ", "board_hal ",
              "board_sources ", "board_includes ", "board_defines ", "memory_define ")


def resolve(platform, board, features, bootloader=False):
    return targets.resolve(LOADED, platform, board, features, bootloader)


def problems(platform, board, features, bootloader=False):
    try:
        resolve(platform, board, features, bootloader)
    except IoError as problem:
        return str(problem)
    raise AssertionError("expected the request to be rejected")


class Descriptions(unittest.TestCase):
    def test_repository_descriptions(self):
        # Every description file loads; adding a board adds files, not test edits.
        for kind, loaded in (("chips", LOADED.chips), ("families", LOADED.families)):
            files = {path.stem for path in (ROOT / "targets" / kind).glob("*.yaml")}
            self.assertEqual(set(loaded), files)
        boards = {path.parent.name for path in BOARD_FILES}
        self.assertEqual(set(LOADED.boards), boards)
        h563 = LOADED.boards["nucleo-h563zi"]
        self.assertEqual(h563.directory, "platform/stm32/boards/nucleo-h563zi")
        self.assertEqual(h563.io, "platform/stm32/boards/nucleo-h563zi/board.io.yaml")
        self.assertLessEqual({"nucleo-h503rb", "nucleo-h563zi", "nucleo-h755zi-q"},
                             set(LOADED.boards))
        h755 = LOADED.chips["stm32h755zi"]
        self.assertEqual(h755.flash.sector, 128 * 1024)
        self.assertEqual(h755.flash.program_unit, 32)
        self.assertEqual([r.name for r in h755.ram], ["dtcm", "axi"])
        self.assertEqual(LOADED.chips["stm32h503rb"].flash.size, 128 * 1024)

    def test_feature_order_matches_the_build(self):
        self.assertEqual(list(LOADED.features)[:5], ["uart", "usb", "net", "tcp", "health"])
        self.assertEqual(list(LOADED.features)[8:10], ["file-transfer", "ssd1306"])
        for bench in ("i2c-adc", "nca9555", "gpio-loopback"):
            self.assertNotIn(bench, LOADED.features)  # fixture facts now


class Resolution(unittest.TestCase):
    def test_nothing_by_default(self):
        """A build has the features it names, and nothing more."""
        self.assertEqual(resolve("stm32", "nucleo-h563zi", []).features, [])
        self.assertEqual(resolve("host", None, []).features, [])
        self.assertIn("`default` was removed", problems("stm32", "nucleo-h563zi", ["default"]))

    def test_required_features_are_added_with_their_source(self):
        """APP-006-05: required features are added transitively."""
        result = resolve("stm32", "nucleo-h563zi", ["tcp", "fatfs"])
        self.assertEqual(result.features, ["net", "tcp", "sd", "fatfs"])
        self.assertEqual(result.sources["net"], "required by tcp")
        self.assertEqual(result.sources["sd"], "required by fatfs")
        self.assertEqual(result.sources["tcp"], "requested")
        chained = resolve("stm32", "nucleo-h563zi", ["file-transfer"])
        self.assertEqual(chained.sources["sd"], "required by fatfs")
        self.assertEqual(chained.sources["fatfs"], "required by file-transfer")
        # stm32_requires only on STM32: a host fatfs build needs no sd.
        self.assertEqual(resolve("host", None, ["fatfs"]).features, ["fatfs"])
        lines = targets.meson_lines(LOADED, result)
        self.assertIn("feature_source net required by tcp", lines)

    def test_board_lists_what_it_refuses(self):
        refused = targets.unavailable(LOADED, LOADED.boards["nucleo-h503rb"])
        self.assertEqual(refused["net"], "stm32h503rb has no ETH")
        self.assertEqual(refused["sd"], "no SD fixture or board code")
        self.assertEqual(refused["ota"], "needs a bootloader layout")
        self.assertNotIn("otp", refused)

    def test_resolved_order_ignores_request_order(self):
        result = resolve("stm32", "nucleo-h563zi", ["ssd1306", "tcp", "net", "uart"])
        self.assertEqual(result.features, ["uart", "net", "tcp", "ssd1306"])
        self.assertEqual(result.platform, "stm32h5")

    def test_host_builds(self):
        self.assertEqual(resolve("host", None, ["net", "tcp", "fatfs"]).features,
                         ["net", "tcp", "fatfs"])  # fatfs needs sd only on STM32
        self.assertIn("requires an STM32 build", problems("host", None, ["uart"]))

    def test_rules(self):
        cases = [
            (("stm32", "nucleo-h563zi", ["tcp"]), None),     # net is added
            (("stm32", "nucleo-h503rb", ["fatfs"]), "sd is not supported on nucleo-h503rb"),
            (("stm32", "nucleo-h755zi-q", ["otp"], True), "needs OTP; stm32h755zi has none"),
            (("stm32", "nucleo-h563zi", ["ota", "net"], True), None),
            (("stm32", "nucleo-h563zi", ["ota"], True), "Feature ota needs one of: net or fatfs"),
            (("stm32", "nucleo-h563zi", ["ota", "net"]), "requires -Dbootloader=true"),
            (("stm32", "nucleo-h563zi", ["otp-emulator", "otp"], True),
             "otp-emulator and otp are mutually exclusive"),
            (("stm32", "nucleo-h503rb", ["net"]), "Feature net needs ETH; stm32h503rb has none"),
            (("stm32", "nucleo-h503rb", ["uart", "usb", "ssd1306"]), None),
            (("stm32", "nucleo-h503rb", ["health"]), None),
            (("stm32", "nucleo-h503rb", ["otp"]), None),
            (("stm32", "nucleo-h533re", ["otp"]), None),
            (("stm32", "nucleo-h503rb", ["sd"]), "not supported on nucleo-h503rb: no SD fixture"),
            (("stm32", "nucleo-h503rb", ["usb"], True), "nucleo-h503rb has no bootloader"),
            (("stm32", "nucleo-g0b1re", ["usb"]), "not supported on nucleo-g0b1re: no user USB"),
            (("stm32", "nucleo-g0b1re", ["net"]), "Feature net needs ETH; stm32g0b1re has none"),
            (("stm32", "nucleo-g0b1re", ["uart"]), None),
            (("stm32", "nucleo-x", ["uart"]), "unknown board 'nucleo-x'"),
        ]
        for request, expected in cases:
            with self.subTest(request=request):
                if expected is None:
                    resolve(*request)
                else:
                    self.assertIn(expected, problems(*request))

    def test_every_problem_is_reported(self):
        text = problems("stm32", "nucleo-h503rb", ["sd", "net"], True)
        for part in ("no bootloader", "sd is not supported", "needs ETH"):
            self.assertIn(part, text)


class Fixtures(unittest.TestCase):
    def test_repository_fixtures(self):
        files = {path.stem for path in (ROOT / "targets/fixtures").glob("*.yaml")
                 if not path.name.endswith(".io.yaml")}
        self.assertEqual(set(LOADED.fixtures), files)
        self.assertLessEqual({"bench-h503", "bench-h563", "bench-h755"}, set(LOADED.fixtures))
        h755 = LOADED.fixtures["bench-h755"]
        self.assertEqual(h755.board, "nucleo-h755zi-q")
        self.assertEqual(h755.has, ["sd-card", "ethernet"])
        # Facts from the described devices, then `has`; the pair's remote
        # devices give remote-<model>.
        self.assertLessEqual({"nca9555", "line-loopback", "ssd1306", "sd-spi", "sd-card"},
                             set(h755.facts))
        pair = LOADED.fixtures["pair-h563"]
        self.assertEqual(pair.peer, "nucleo-h755zi-q")
        self.assertIn("mcp3425", pair.facts)              # its own bench, included
        self.assertIn("remote-ssd1306", pair.facts)       # the H755's display
        self.assertNotIn("ssd1306", pair.facts)
        self.assertEqual(h755.io, ROOT / "targets/fixtures/bench-h755.io.yaml")
        self.assertEqual(LOADED.fixtures["bench-h503"].facts, ["ssd1306"])
        self.assertEqual(LOADED.fixtures["bench-g0b1"].board, "nucleo-g0b1re")
        # Every bench prints replies as standard log lines (TGT-009-06); the
        # pairs include theirs.
        for name, fixture in LOADED.fixtures.items():
            with self.subTest(name):
                text = fixture.io.read_text()
                if name.startswith("pair-"):
                    self.assertIn(f"include: [bench-{name[5:]}.io.yaml]", text)
                else:
                    self.assertIn("- set: {node: console, format: timestamped}", text)

    def test_resolution(self):
        result = targets.resolve(LOADED, "stm32", "nucleo-h563zi", ["uart"], False,
                                 "bench-h563")
        lines = targets.meson_lines(LOADED, result)
        self.assertIn("fixture bench-h563", lines)
        self.assertIn(f"fixture_io {ROOT / 'targets/fixtures/bench-h563.io.yaml'}", lines)
        self.assertIn("fixture_has mcp3425", lines)

    def test_rejected(self):
        for args, expected in (
                (("stm32", "nucleo-h563zi", [], False, "bench-h755"),
                 "fixture bench-h755 is on nucleo-h755zi-q, not nucleo-h563zi"),
                (("stm32", "nucleo-h563zi", [], False, "bench-x"), "unknown fixture 'bench-x'"),
                (("host", None, [], False, "bench-h563"), "needs an STM32 build")):
            with self.subTest(args=args):
                with self.assertRaises(IoError) as raised:
                    targets.resolve(LOADED, *args)
                self.assertIn(expected, str(raised.exception))


class MesonOutput(unittest.TestCase):
    def lines(self, board, features=("uart", "usb", "health")):
        resolved = resolve("stm32", board, list(features))
        return [line for line in targets.meson_lines(LOADED, resolved)
                if not line.startswith(("input ", "board_io ", "feature_source ") + BUILD_KEYS)]

    def build(self, board, features):
        resolved = resolve("stm32", board, list(features))
        return [line for line in targets.meson_lines(LOADED, resolved)
                if line.startswith(BUILD_KEYS)]

    def test_h563(self):
        self.assertEqual(self.lines("nucleo-h563zi"), [
            "platform stm32h5", "feature uart", "feature usb", "feature health",
            "cpu_flag -mcpu=cortex-m33", "cpu_flag -mfpu=fpv5-sp-d16", "float_abi hard",
            "board nucleo-h563zi", "cmsis_define STM32H563xx", "board_directory platform/stm32/boards/nucleo-h563zi",
            "chip stm32h563zi", "programmer stm32h5"])

    def test_board_build(self):
        # The base part, then each selected feature's part; nothing for others.
        lines = self.build("nucleo-h563zi", ("uart", "net"))
        self.assertEqual([line for line in lines
                          if not line.startswith(("board_hal ", "memory_define "))], [
            "board_linker_script STM32H563xx_FLASH.ld",
            "board_system_source Core/Src/system_stm32h5xx.c",
            "board_startup startup_stm32h563xx.s",
            "board_sources startup_stm32h563xx.s",
            "board_sources Core/Src/main.c", "board_sources Core/Src/stm32h5xx_it.c",
            "board_sources Core/Src/stm32h5xx_hal_msp.c", "board_sources Core/Src/syscalls.c",
            "board_sources console.cpp",
            "board_sources ethernet/ethernet_board.cpp",
            "board_includes .", "board_includes Core/Inc", "board_includes ethernet",
            "board_defines ETH_RX_DESC_CNT=8"])
        self.assertEqual(lines.count("board_hal eth"), 1)
        self.assertNotIn("board_sources usb/usb_device.c", lines)
        h755 = self.build("nucleo-h755zi-q", ("uart",))
        self.assertIn("board_defines CORE_CM7", h755)
        self.assertFalse(any(line.startswith("board_system_source") for line in h755))

    def test_memory_defines(self):
        """The chip's memory map, for family code that must not name a part's numbers."""
        lines = [line for line in self.build("nucleo-h533re", ("uart",))
                 if line.startswith("memory_define ")]
        self.assertEqual(lines, [
            "memory_define TASUKI_FLASH_BASE=0x08000000u", "memory_define TASUKI_FLASH_SIZE=0x80000u",
            "memory_define TASUKI_FLASH_BANK_SIZE=0x40000u", "memory_define TASUKI_FLASH_SECTOR_SIZE=0x2000u",
            "memory_define TASUKI_RAM_BASE=0x20000000u", "memory_define TASUKI_RAM_END=0x20044000u"])
        h563 = self.build("nucleo-h563zi", ("uart",))
        self.assertIn("memory_define TASUKI_FLASH_BANK_SIZE=0x100000u", h563)
        self.assertIn("memory_define TASUKI_RAM_END=0x200a0000u", h563)

    def test_h755_and_h503(self):
        self.assertIn("cpu_flag -mcpu=cortex-m7", self.lines("nucleo-h755zi-q"))
        self.assertIn("cmsis_define STM32H503xx", self.lines("nucleo-h503rb"))

    def test_g0b1re_soft_float(self):
        self.assertEqual(self.lines("nucleo-g0b1re", ["uart"]), [
            "platform stm32g0", "feature uart", "cpu_flag -mcpu=cortex-m0plus", "float_abi soft",
            "board nucleo-g0b1re", "cmsis_define STM32G0B1xx", "board_directory platform/stm32/boards/nucleo-g0b1re",
            "chip stm32g0b1re", "programmer stm32g0"])

    def test_inputs_name_every_description(self):
        resolved = resolve("host", None, [])
        inputs = [line for line in targets.meson_lines(LOADED, resolved)
                  if line.startswith("input ")]
        expected = [f"input {path}" for directory in ("families", "chips", "fixtures")
                    for path in sorted((ROOT / "targets" / directory).glob("*.yaml"))]
        expected += [f"input {path}" for path in BOARD_FILES]
        self.assertEqual(sorted(inputs), sorted(expected + [f"input {ROOT / 'targets/features.yaml'}"]))


class Header(unittest.TestCase):
    def test_h563(self):
        text = targets.header(LOADED, "nucleo-h563zi")
        self.assertIn('inline constexpr const char* kBoard = "nucleo-h563zi";', text)
        self.assertIn("inline constexpr std::size_t kLedCount = 3;", text)
        self.assertIn("#define TARGET_LED_PORTS GPIOB, GPIOF, GPIOG", text)
        self.assertIn("#define TARGET_LED_PINS GPIO_PIN_0, GPIO_PIN_4, GPIO_PIN_4", text)
        self.assertIn("#define TARGET_BUTTON_PORT GPIOC", text)
        self.assertTrue(text.endswith("\n"))

    def test_h503_has_one_led(self):
        text = targets.header(LOADED, "nucleo-h503rb")
        self.assertIn("kLedCount = 1;", text)
        self.assertIn("#define TARGET_LED_PINS GPIO_PIN_5", text)


class BootLayouts(unittest.TestCase):
    """A/B layouts follow from the chip's flash and the board's policy."""

    def layout(self, board):
        board = LOADED.boards[board]
        return targets.boot_layout(LOADED.chips[board.chip], board.bootloader)

    def test_h563(self):
        layout = self.layout("nucleo-h563zi")
        self.assertEqual(layout["metadata"], [0x08008000, 0x08108000])
        self.assertEqual(layout["slots"], [0x0800A000, 0x0810A000])
        self.assertEqual(layout["slot_size"], 1007616)
        self.assertEqual((layout["write_size"], layout["operation_timeout_us"]), (16, 1000000))
        self.assertEqual((layout["otp_emulator_base"], layout["otp_emulator_size"]),
                         (0x08100000, 8192))

    def test_h755_rounds_the_bootloader_area_to_a_sector(self):
        layout = self.layout("nucleo-h755zi-q")
        self.assertEqual(layout["boot_erase_reservation"], 128 * 1024)
        self.assertEqual(layout["slots"], [0x08040000, 0x08140000])
        self.assertEqual(layout["second_core_address"], 0x08100000)
        self.assertEqual((layout["write_size"], layout["operation_timeout_us"]), (32, 5000000))

    def test_rule_limits(self):
        h503 = LOADED.chips["stm32h503rb"]
        # Two 64 KiB banks: a 32 KiB bootloader area leaves a 24 KiB slot.
        self.assertEqual(targets.boot_layout(h503, targets.BootPolicy(32 * 1024, 0x503))
                         ["slot_size"], 24 * 1024)
        with self.assertRaisesRegex(ValueError, "leave no room for a slot"):
            targets.boot_layout(h503, targets.BootPolicy(56 * 1024, 0x503))
        with self.assertRaisesRegex(ValueError, "leading area is smaller"):
            targets.boot_layout(h503, targets.BootPolicy(8 * 1024, 0x503, otp_emulator=16384))

    def test_board_without_policy(self):
        self.assertIsNone(LOADED.boards["nucleo-h503rb"].bootloader)


class ChipBindings(unittest.TestCase):
    """Chip descriptions carry the MCU bindings the IO checker uses."""

    def test_discovered_from_targets_chips(self):
        interfaces = load_interfaces()
        found = discover([ROOT / "targets/chips"], interfaces)
        chips = {f"st/{path.stem}" for path in (ROOT / "targets/chips").glob("*.yaml")}
        self.assertEqual(set(found), chips)
        h503 = found["st/stm32h503rb"]
        self.assertEqual(len(h503.pins), 49)
        self.assertNotIn("PB9", h503.pins)
        self.assertIn("I3C1", h503.instances)
        self.assertEqual(h503.path, "targets/chips/stm32h503rb.yaml")
        self.assertEqual(h503.driver.type, "tasuki::platform::stm32::Gpio")

    def test_errors_point_into_the_chip_file(self):
        text = (ROOT / "targets/chips/stm32h503rb.yaml").read_text().replace("PD2,", "PD99X,")
        path = WORK / "chips" / "stm32h503rb.yaml"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
        with self.assertRaises(IoError) as raised:
            load_chip(path, load_interfaces())
        line = next(n for n, row in enumerate(text.splitlines(), 1) if row.startswith("pins:"))
        self.assertIn(f"stm32h503rb.yaml:{line}:", str(raised.exception))
        self.assertIn("invalid pin 'PD99X'", str(raised.exception))


class InvalidDescriptions(unittest.TestCase):
    def tree(self, replace):
        """A copy of targets/ and the board directories, with some files
        replaced ({'targets/chips/x.yaml': text}) or removed (None)."""
        root = WORK / "tree"
        shutil.rmtree(root, ignore_errors=True)
        shutil.copytree(ROOT / "targets", root / "targets")
        for path in BOARD_FILES:   # whole directories: descriptions name their files
            shutil.copytree(path.parent, root / path.parent.relative_to(ROOT),
                            ignore=shutil.ignore_patterns("Drivers", "cmake"))
        for name, text in replace.items():
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            if text is None:
                path.unlink()
            else:
                path.write_text(textwrap.dedent(text).lstrip("\n"))
        return root

    def failure(self, name, text):
        with self.assertRaises(IoError) as raised:
            root = self.tree({name: text})
            targets.load(root / "targets", root / "platform")
        return str(raised.exception)

    def test_unknown_key(self):
        text = (ROOT / "targets/families/stm32h5.yaml").read_text() + "colour: blue\n"
        self.assertIn("unknown key 'colour'", self.failure("targets/families/stm32h5.yaml", text))

    def test_name_must_match_file(self):
        text = (ROOT / "targets/families/stm32h5.yaml").read_text().replace(
            "family: stm32h5", "family: stm32h6")
        self.assertIn("must match the file name", self.failure("targets/families/stm32h5.yaml", text))

    def test_unknown_chip_and_board_directory(self):
        board = "platform/stm32/boards/nucleo-h503rb/board.yaml"
        text = (ROOT / board).read_text()
        self.assertIn("unknown chip 'stm32h504rb'", self.failure(
            board, text.replace("chip: stm32h503rb", "chip: stm32h504rb")))
        self.assertIn("must match the directory name 'nucleo-h503rb'", self.failure(
            board, text.replace("board: nucleo-h503rb", "board: nucleo-h504rb")))
        self.assertIn("has no board.io.yaml", self.failure(
            "platform/stm32/boards/nucleo-h503rb/board.io.yaml", None))

    def test_unknown_cpu(self):
        text = (ROOT / "targets/chips/stm32h503rb.yaml").read_text().replace(
            "cortex-m33", "cortex-m55")
        self.assertIn("unknown cpu 'cortex-m55'", self.failure("targets/chips/stm32h503rb.yaml", text))

    def test_io_compatible_names_the_chip(self):
        text = (ROOT / "targets/chips/stm32h503rb.yaml").read_text().replace(
            "compatible: st/stm32h503rb", "compatible: st/stm32h503cb")
        self.assertIn("io.compatible must be 'st/stm32h503rb'",
                      self.failure("targets/chips/stm32h503rb.yaml", text))

    def test_fixture_on_unknown_board(self):
        text = (ROOT / "targets/fixtures/bench-h503.yaml").read_text().replace(
            "board: nucleo-h503rb", "board: nucleo-h504rb")
        self.assertIn("unknown board 'nucleo-h504rb'",
                      self.failure("targets/fixtures/bench-h503.yaml", text))

    def test_bootloader_true_needs_a_policy(self):
        board = "platform/stm32/boards/nucleo-h503rb/board.yaml"
        text = (ROOT / board).read_text().replace("bootloader: false", "bootloader: true")
        self.assertIn("needs a policy mapping", self.failure(board, text))

    def test_board_build(self):
        board = "platform/stm32/boards/nucleo-h503rb/board.yaml"
        text = (ROOT / board).read_text()
        self.assertIn("'Core/Src/missing.c' does not exist", self.failure(
            board, text.replace("Core/Src/syscalls.c", "Core/Src/missing.c")))
        self.assertIn("'NOWHERE.ld' does not exist", self.failure(
            board, text.replace("linker_script: STM32H503xx_FLASH.ld", "linker_script: NOWHERE.ld")))
        self.assertIn("names unknown feature 'usb2'", self.failure(
            board, text.replace("    usb: {hal:", "    usb2: {hal:")))
        self.assertIn("board needs 'build'", self.failure(board, text[:text.index("\nbuild:")] + "\n"))

    def test_flash_geometry(self):
        text = (ROOT / "targets/chips/stm32h503rb.yaml").read_text().replace(
            "sector: 8 KiB", "sector: 48 KiB")
        self.assertIn("whole sectors", self.failure("targets/chips/stm32h503rb.yaml", text))


if __name__ == "__main__":
    unittest.main()


class Listing(unittest.TestCase):
    def test_list_describes_what_a_board_offers(self):
        sys.path.insert(0, str(ROOT / "tools"))
        import target  # tools/target.py
        lines = target.describe(LOADED, LOADED.boards["nucleo-h533re"])
        self.assertEqual(lines[0], "nucleo-h533re: stm32h533re (stm32h5, third_party/STM32CubeH5)")
        self.assertIn("    console ports: vcp USART2 (PA2 TX / PA3 RX), usb USB_DRD_FS", lines)
        self.assertIn("    bootloader: none", lines)
        self.assertIn("    no net: stm32h533re has no ETH", lines)
        self.assertIn("    fixtures: bench-h533", lines)
        h563 = target.describe(LOADED, LOADED.boards["nucleo-h563zi"])
        self.assertIn("    bootloader: A/B, 32 KiB bootloader", h563)


class Applications(unittest.TestCase):
    """App descriptions (docs/spec/apps.md): target: and features from devices."""

    def write(self, text):
        import tempfile
        directory = Path(tempfile.mkdtemp())
        path = directory / "app.io.yaml"
        path.write_text(textwrap.dedent(text))
        self.addCleanup(shutil.rmtree, directory)
        return path

    def test_target_section(self):
        path = self.write("""\
            schema: tasuki-io/1
            target: {board: nucleo-h533re, fixture: bench-h533, features: [health]}
            """)
        request = targets.app_request(path)
        self.assertEqual((request.platform, request.board, request.fixture, request.features),
                         ("stm32", "nucleo-h533re", "bench-h533", ["health"]))
        host = targets.app_request(self.write("schema: tasuki-io/1\ntarget: {platform: host}\n"))
        self.assertEqual((host.platform, host.board), ("host", None))

    def test_target_is_required_and_checked(self):
        with self.assertRaises(IoError):
            targets.app_request(self.write("schema: tasuki-io/1\n"))
        with self.assertRaises(IoError):
            targets.app_request(self.write("schema: tasuki-io/1\ntarget: {board: x, colour: red}\n"))

    def test_features_follow_devices_and_references(self):
        path = self.write("""\
            schema: tasuki-io/1
            target: {board: nucleo-h533re}
            devices:
              console: {compatible: tasuki/console, port0: vcp, port1: usb}
              oled: {compatible: solomon/ssd1306, bus: i2c1 @ 0x3c}
            """)
        board = LOADED.boards["nucleo-h533re"]
        implied = targets.implied_features(LOADED, path, board, None)
        self.assertEqual(list(implied), ["uart", "usb", "ssd1306"])
        self.assertEqual(implied["uart"], "implied by vcp (st/stm32-usart), via console")
        self.assertEqual(implied["ssd1306"], "implied by oled (solomon/ssd1306)")
        console_only = self.write("""\
            schema: tasuki-io/1
            target: {board: nucleo-h533re}
            devices:
              console: {compatible: tasuki/console, port0: vcp}
            """)
        self.assertEqual(list(targets.implied_features(LOADED, console_only, board, None)),
                         ["uart"])

    def test_derivation_follows_when_and_overlays(self):
        """Devices a `when:` removes need nothing; overlays that apply count."""
        path = self.write("""\
            schema: tasuki-io/1
            target: {board: nucleo-h533re}
            devices:
              console: {compatible: tasuki/console}
              oled: {compatible: solomon/ssd1306, bus: i2c1 @ 0x3c, when: features has ssd1306}
            overlays:
              - set: {node: console, port1: usb}
                when: features has usb
            """)
        board = LOADED.boards["nucleo-h533re"]
        self.assertEqual(targets.implied_features(LOADED, path, board, None), {})
        implied = targets.implied_features(LOADED, path, board, None, ["usb", "ssd1306"])
        self.assertEqual(implied["usb"], "implied by usb (st/stm32-usb), via console")
        self.assertEqual(implied["ssd1306"], "implied by oled (solomon/ssd1306)")

    def test_fixture_devices_imply_features(self):
        path = self.write("""\
            schema: tasuki-io/1
            target: {board: nucleo-h533re}
            devices:
              console: {compatible: tasuki/console, port0: vcp}
            """)
        implied = targets.implied_features(LOADED, path, LOADED.boards["nucleo-h533re"],
                                           LOADED.fixtures["bench-h533"])
        self.assertEqual(list(implied), ["uart", "ssd1306"])

    def test_derive_features_was_removed(self):
        with self.assertRaises(IoError) as raised:
            targets.app_request(self.write(
                "schema: tasuki-io/1\ntarget: {board: nucleo-h533re, derive_features: false}\n"))
        self.assertIn("derive_features was removed", str(raised.exception))

    def test_a_variant_includes_the_app_devices(self):
        app = self.write("""\
            schema: tasuki-io/1
            target: {board: nucleo-h533re}
            devices:
              console: {compatible: tasuki/console, port0: vcp}
            """)
        variant = app.parent / "extra.io.yaml"
        variant.write_text("schema: tasuki-io/1\n"
                           "target: {board: nucleo-h533re, features: [health]}\n"
                           "include: [app.io.yaml]\n")
        self.assertEqual(targets.app_request(variant).features, ["health"])
        self.assertEqual(list(targets.implied_features(LOADED, variant,
                                                       LOADED.boards["nucleo-h533re"], None)),
                         ["uart"])

    def test_cli_resolves_and_overrides(self):
        sys.path.insert(0, str(ROOT / "tools"))
        import argparse
        import target  # tools/target.py
        path = self.write("""\
            schema: tasuki-io/1
            target: {board: nucleo-h533re}
            devices:
              console: {compatible: tasuki/console, port0: vcp}
            """)
        args = argparse.Namespace(app=path, board="", fixture="", features="",
                                  bootloader=False)
        lines = target.app_lines(LOADED, args)
        self.assertIn("board nucleo-h533re", lines)
        self.assertIn("feature uart", lines)
        self.assertIn("implied uart", lines)
        self.assertIn("feature_source uart implied by vcp (st/stm32-usart), via console", lines)
        # --features adds: the device's uart stays, health joins it.
        args.features = "health"
        lines = target.app_lines(LOADED, args)
        self.assertIn("feature uart", lines)
        self.assertIn("feature_source health --features", lines)
        args.features = ""
        args.board = "nucleo-g0b1re"
        self.assertIn("board nucleo-g0b1re", target.app_lines(LOADED, args))


def own_board(name="acme-h533"):
    """An app with its own board: a copy of the NUCLEO-H533RE's directory,
    renamed, under build/targets_test/own-board/."""
    app = WORK / "own-board" / name
    if app.exists():
        shutil.rmtree(app)
    board = app / "boards" / name
    shutil.copytree(ROOT / "platform/stm32/boards/nucleo-h533re", board)
    text = (board / "board.yaml").read_text().replace("board: nucleo-h533re", f"board: {name}")
    (board / "board.yaml").write_text(text)
    (app / "app.io.yaml").write_text(textwrap.dedent(f"""\
        schema: tasuki-io/1
        target: {{board: boards/{name}}}
        devices:
          console: {{compatible: tasuki/console, port0: vcp}}
        """))
    return app, board


class OwnBoards(unittest.TestCase):
    """An app's own board: a board directory named by path (docs/spec/apps.md)."""

    def test_loaded_beside_tasukis(self):
        _app, board = own_board()
        loaded = targets.load(boards=[board])
        self.assertIn("acme-h533", loaded.boards)
        own = loaded.boards["acme-h533"]
        self.assertFalse(own.in_tasuki)
        self.assertEqual(own.directory, str(board))
        self.assertTrue(loaded.boards["nucleo-h533re"].in_tasuki)
        self.assertIn(board / "board.io.yaml", loaded.inputs)
        self.assertEqual(targets.board_name("boards/acme-h533/"), "acme-h533")
        self.assertEqual(targets.board_name("nucleo-h533re"), "nucleo-h533re")

    def test_name_of_a_tasuki_board_is_refused(self):
        _app, board = own_board("nucleo-h533re")
        with self.assertRaisesRegex(IoError, "name of a Tasuki board"):
            targets.load(boards=[board])

    def test_directory_needs_board_yaml(self):
        with self.assertRaisesRegex(IoError, "has no board.yaml"):
            targets.load(boards=[WORK / "own-board" / "nowhere"])

    def test_description_names_it_by_path(self):
        app, board = own_board()
        request = targets.app_request(app / "app.io.yaml")
        self.assertEqual((request.board, request.board_directory), ("acme-h533", board))
        import target  # tools/target.py
        lines = target.app_lines(targets.load(boards=[board]), argparse.Namespace(
            app=app / "app.io.yaml", board=None, fixture="", features="", bootloader=False))
        self.assertIn("board acme-h533", lines)
        self.assertIn(f"board_directory {board}", lines)
        self.assertIn("feature uart", lines)

    def test_on_board_devices_imply_their_features(self):
        """A product board's own parts count; its `optional` buses do not."""
        app, board = own_board()
        io = board / "board.io.yaml"
        io.write_text(io.read_text().replace(
            "signals:", "  oled: {compatible: solomon/ssd1306, bus: i2c1 @ 0x3c}\nsignals:", 1))
        loaded = targets.load(boards=[board])
        implied = targets.implied_features(loaded, app / "app.io.yaml",
                                           loaded.boards["acme-h533"], None)
        self.assertEqual(implied["ssd1306"], "implied by oled (solomon/ssd1306)")
        self.assertEqual(implied["uart"], "implied by vcp (st/stm32-usart), via console")
        plain = targets.implied_features(LOADED, app / "app.io.yaml",
                                         LOADED.boards["nucleo-h533re"], None)
        self.assertEqual(list(plain), ["uart"])   # its i2c1 is optional: nothing

    def test_cli_with_a_board_directory(self):
        app, board = own_board()
        out = subprocess.run([sys.executable, "-B", str(ROOT / "tools/target.py"), "meson",
                              "--platform", "stm32", "--app", str(app / "app.io.yaml")],
                             capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stderr)
        self.assertIn("board acme-h533", out.stdout.splitlines())
        header = WORK / "own-board" / "target.hpp"
        out = subprocess.run([sys.executable, "-B", str(ROOT / "tools/target.py"), "header",
                              "--board", str(board), "--output", str(header)],
                             capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stderr)
        self.assertIn("acme-h533", header.read_text())


class AppSetup(unittest.TestCase):
    """tools/app.py: the board cross file that gives every project the core's flags."""

    def test_board_cross_file(self):
        sys.path.insert(0, str(ROOT / "tools"))
        import app  # tools/app.py
        text = app.cross_file("nucleo-g0b1re", LOADED)
        self.assertIn("c_args = ['-mcpu=cortex-m0plus', '-mthumb', '-mfloat-abi=soft']", text)
        self.assertIn("cpp_link_args = ['-mcpu=cortex-m0plus', '-mthumb', '-mfloat-abi=soft']",
                      text)
        self.assertIn("tasuki_board = 'nucleo-g0b1re'", text)
        h563 = app.cross_file("nucleo-h563zi", LOADED)
        self.assertIn("'-mfpu=fpv5-sp-d16'", h563)
        self.assertIn("'-mfloat-abi=hard'", h563)

    def test_kept_options(self):
        """A reconfigure names each Tasuki option it keeps at a non-default value."""
        import json
        import tempfile
        sys.path.insert(0, str(ROOT / "tools"))
        import app  # tools/app.py
        self.assertEqual(app.option_defaults()["version_build"], "4294967295")
        with tempfile.TemporaryDirectory() as work:
            build = Path(work)
            (build / "meson-info").mkdir()
            (build / "meson-info/intro-buildoptions.json").write_text(json.dumps([
                {"name": "tasuki:probe_serial", "value": "ABC"},
                {"name": "tasuki:logging", "value": False},
                {"name": "tasuki:otp_programming", "value": True},
                {"name": "tasuki:openocd", "value": ""},           # the default
                {"name": "tasuki:board", "value": "nucleo-h563zi"},  # set every time
                {"name": "buildtype", "value": "release"}]))       # not Tasuki's
            args = argparse.Namespace(probe_serial=None, logging=None, openocd=None,
                                      cubeprogrammer=None, version_build=None, meson=[])
            self.assertEqual(app.kept_options(build, args),
                             ["--probe-serial ABC", "--no-logging",
                              "-Dtasuki:otp_programming=true"])
            args.probe_serial = "XYZ"
            args.meson = ["-Dtasuki:otp_programming=false"]
            self.assertEqual(app.kept_options(build, args), ["--no-logging"])
