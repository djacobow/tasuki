"""Checks 2-7 on resolved descriptions, plus the dot/Mermaid graph views."""
from pathlib import Path
import shutil
import subprocess
import sys
import textwrap
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parent))

from tasuki_io.graph import dot, mermaid  # noqa: E402
from tasuki_io.units import format_quantity  # noqa: E402
from model_cases import failure, model  # noqa: E402

LISTENERS = """
    devices:
      net: {compatible: tasuki/lwip, instance: ETH}
      t1: {compatible: tasuki/lwip-tcp, port: 1000, net: net}
      ota: {compatible: tasuki/ota-tcp, net: net}
      files: {compatible: tasuki/file-transfer-tcp, net: net}
      t2: {compatible: tasuki/lwip-tcp, port: 2000, net: net}
    """


class Accepted(unittest.TestCase):
    def test_tcp_listeners_up_to_capacity(self):
        result = model(LISTENERS)
        self.assertEqual(result.devices["net"].capabilities["ip"]["listeners"], 4)

    def test_console_wiring(self):
        result = model("""
            devices:
              adc0: {compatible: microchip/mcp3425, bus: i2c1 @ 0x68}
              oled: {compatible: solomon/ssd1306, bus: i2c1 @ 0x3c}
              bridge: {compatible: test/bridge, bus: {from: spi1, cs: mcu.PD14, mode: 3, rate: 1 MHz}}
            """)
        self.assertEqual(result.order, ["mcu", "i2c1", "spi1", "adc0", "oled", "bridge"])
        self.assertEqual(result.roots, ["mcu"])
        i2c1 = result.devices["i2c1"]
        self.assertEqual(format_quantity(i2c1.properties["rate"]), "80 kHz")
        self.assertIs(i2c1.properties["recovery"], False)  # default filled in
        adc = result.devices["adc0"].connections["bus"]
        self.assertEqual((str(adc.provider), adc.attachment), ("i2c1.i2c", {"address": 0x68}))
        spi = result.devices["bridge"].connections["bus"]
        self.assertEqual(spi.attachment["cs"], "mcu.gpio.PD14")
        self.assertEqual(spi.attachment["order"], "msb")  # interface default
        self.assertEqual(format_quantity(result.devices["bridge"].capabilities["i2c"]["rate"]),
                         "100 kHz")
        edges = {(c, p) for c, p, _ in result.edges()}
        self.assertIn(("bridge", "mcu"), edges)  # the chip select is a dependency too

    def test_components_and_bridges(self):
        result = model("""
            devices:
              bridge: {compatible: test/bridge, bus: {from: spi1, cs: mcu.PD14, mode: 0, rate: 1 MHz}}
            instances:
              front: {component: sensors.io.yaml, bus: bridge.i2c, irq: bridge.gpio.2}
              back: {component: sensors.io.yaml, bus: i2c1}
            """, sensors_dot_io_dot_yaml="""
            component: sensors
            params:
              bus: {interface: i2c}
              irq: {interface: gpio-in, optional: true}
            devices:
              rh: {compatible: test/sensor, bus: $bus @ 0x40, irq: $irq}
            """)
        front = result.devices["front.rh"]
        self.assertEqual(str(front.connections["bus"].provider), "bridge.i2c")
        self.assertEqual(str(front.connections["irq"].provider), "bridge.gpio.2")
        back = result.devices["back.rh"]
        self.assertIsNone(back.connections["irq"].provider)  # optional parameter not given
        self.assertLess(result.order.index("bridge"), result.order.index("front.rh"))

    def test_optional_port_to_absent_provider(self):
        result = model("""
            devices:
              bridge: {compatible: test/bridge, bus: {from: spi1, cs: mcu.PD14, mode: 0, rate: 1 MHz}, when: board == nucleo-h755zi-q}
              rh: {compatible: test/sensor, bus: i2c1 @ 0x41, irq: bridge.gpio.0}
            """, {"board": "nucleo-h563zi"})
        connection = result.devices["rh"].connections["irq"]
        self.assertIsNone(connection.provider)
        self.assertIn("absent", connection.note)

    def test_optional_nodes_are_pruned_when_unused(self):
        result = model("""
            devices:
              b: {compatible: test/bridge, bus: {from: spi1, cs: mcu.PD14, mode: 0, rate: 1 MHz}, optional: true}
              spare: {compatible: st/stm32-i2c, instance: I2C2, scl: PB10, sda: PB11, rate: 100 kHz, optional: true}
            """)
        # Unused optional nodes vanish, transitively (the bridge's SPI use
        # does not keep it), and claim no pins.
        self.assertNotIn("spare", result.devices)
        self.assertNotIn("b", result.devices)
        self.assertEqual(result.description.removed["spare"].reason, "optional and unused")
        pins = {claim.key[-1] for device in result.devices.values() for claim in device.claims}
        self.assertNotIn("PB10", pins)
        used = model("""
            devices:
              b: {compatible: test/bridge, bus: {from: spi1, cs: mcu.PD14, mode: 0, rate: 1 MHz}, optional: true}
              s: {compatible: test/sensor, bus: b.i2c @ 0x40}
            """)
        self.assertIn("b", used.devices)  # a present consumer keeps it

    def test_auto_reset_policy(self):
        result = model("""
            overlays:
              - set: {node: i2c1, auto_reset: {backoff: 50 ms, max: 2 s, attempts: 5}}
              - set: {node: spi1, auto_reset: off}
            devices:
              a: {compatible: microchip/mcp3425, bus: i2c1 @ 0x68}
              b: {compatible: test/bridge, bus: {from: spi1, cs: mcu.PD14, mode: 0, rate: 1 MHz}}
            """)
        from tasuki_io.gen_cpp import generate
        text = generate(result, {}, "app", None)
        self.assertIn('{"i2c1", "st/stm32-i2c", 0, 1, 50, 2000, 5}', text)
        self.assertIn('{"spi1", "st/stm32-spi", 0, 2, 0, 0, 0}', text)
        # The SPI controller is generated with each device's configuration:
        # chip select (active low), rate, mode and bit order.
        self.assertIn("using Spi1 = tasuki::platform::stm32::SpiController<Event, Platform, "
                      "board::io::SPI1Traits, 1>;", text)
        self.assertIn("Spi1 spi1{platform, false, "
                      "{{{{GPIOD, GPIO_PIN_14, false}, 1000000, 0, false}}}};", text)
        self.assertIn('{"mcu", "st/stm32h563zi", 0, 0, 100, 5000, 3}', text)  # defaults

    def test_console_format(self):
        """A handles node's properties reach gen::Io beside its ports
        (docs/spec/io.md, IO-015-19): the console's format, plain unless
        set, as a fixture sets it."""
        from tasuki_io.gen_cpp import generate
        for setting, value in (("", "plain"), (", format: timestamped", "timestamped")):
            with self.subTest(value):
                result = model(f"""
                    devices:
                      a: {{compatible: microchip/mcp3425, bus: i2c1 @ 0x68}}
                      b: {{compatible: test/bridge, bus: {{from: spi1, cs: mcu.PD14, mode: 0, rate: 1 MHz}}}}
                      console: {{compatible: tasuki/console{setting}}}
                    """)
                self.assertIn("static constexpr auto console_format = "
                              f'std::string_view{{"{value}"}};',
                              generate(result, {}, "app", None))
        problem = failure("""
            devices:
              console: {compatible: tasuki/console, format: fancy}
            """)
        self.assertIn("fancy", str(problem))

    def test_sd_card_on_spi(self):
        result = model("""
            devices:
              a: {compatible: microchip/mcp3425, bus: i2c1 @ 0x68}
              sd0: {compatible: tasuki/sd-spi, bus: {from: spi1, cs: mcu.PD14, mode: 0, rate: 400 kHz}}
            """)
        from tasuki_io.gen_cpp import generate
        text = generate(result, {}, "app", None)
        self.assertIn("inline constexpr std::size_t kSd0Bus = 0;", text)
        # The card takes its controller itself (to change rate and reset).
        self.assertIn("using Sd0 = tasuki::storage::sd::SpiCard<Event, Spi1, kSd0Bus>;", text)
        self.assertIn("Sd0 sd0{spi1};", text)
        self.assertIn("Spi1 spi1{platform, false, "
                      "{{{{GPIOD, GPIO_PIN_14, false}, 400000, 0, false}}}};", text)
        for attachment, message in (("mode: 3, rate: 400 kHz", "mode"),
                                    ("mode: 0, rate: 1 MHz", "rate")):
            with self.subTest(attachment=attachment):
                problem = failure(f"""
                    devices:
                      sd0: {{compatible: tasuki/sd-spi, bus: {{from: spi1, cs: mcu.PD14, {attachment}}}}}
                    """)
                self.assertIn(message, str(problem))

    def test_auto_reset_errors(self):
        for policy, message in (("sometimes", "is 'off' or"),
                                ("{backoff: 5 s, max: 1 s}", "backoff exceeds max"),
                                ("{backoff: 0.5 ms}", "whole milliseconds"),
                                ("{attempts: 0}", "attempts must be"),
                                ("{attempts: many}", "attempts must be"),
                                ("{every: 1 s}", "unknown auto_reset key")):
            with self.subTest(policy):
                problem = failure(f"overlays:\n  - set: {{node: i2c1, auto_reset: {policy}}}\n")
                self.assertIn(message, str(problem))

    def test_graph_views(self):
        result = model("""
            devices:
              adc0: {compatible: microchip/mcp3425, bus: i2c1 @ 0x68}
              oled: {compatible: solomon/ssd1306, bus: i2c1 @ 0x3c, when: board == nucleo-h755zi-q}
            """, {"board": "nucleo-h563zi"})
        text = dot(result)
        self.assertTrue(text.startswith("// Generated by tools/tasuki_io (graph). Do not edit.\n"))
        self.assertIn("//   lib/drivers/mcp3425.h\n", text)
        self.assertNotIn("ssd1306.h", text)  # only bindings in use are listed
        self.assertIn('n_adc0 -> n_i2c1 [label="bus → i2c @ 0x68"]', text)
        self.assertIn("absent: when: board == nucleo-h755zi-q is false", text)
        self.assertEqual(text, dot(result))  # deterministic
        flow = mermaid(result)
        self.assertTrue(flow.startswith("%% Generated by tools/tasuki_io (graph)."))
        self.assertIn("flowchart BT", flow)
        self.assertIn('n_adc0 -->|"bus → i2c @ 0x68"| n_i2c1', flow)
        if shutil.which("dot"):
            subprocess.run(["dot", "-Tsvg"], input=text, text=True, check=True,
                           capture_output=True)


class Rejected(unittest.TestCase):
    CASES = {
        "unknown compatible": ("devices:\n  x: {compatible: acme/widget}\n",
                               "no binding for compatible 'acme/widget'"),
        "too many TCP listeners": (textwrap.dedent(LISTENERS).lstrip("\n")
                                   + "  t3: {compatible: tasuki/lwip-tcp, port: 3000, net: net}\n",
                                   "'net.ip' admits 4 consumers (listeners), but 5 use it: "
                                   "t1, ota, files, t2, t3"),
        "unknown entry": ("devices:\n  a: {compatible: microchip/mcp3425, bus: i2c1 @ 0x68, speed: 1}\n",
                          "has no property or port 'speed'"),
        "property type": ("overlays:\n  - set: {node: i2c1, rate: 80 ms}\n",
                          "expected frequency, got time"),
        "property range": ("overlays:\n  - set: {node: i2c1, rate: 2 MHz}\n",
                           "exceeds the maximum 1 MHz"),
        "missing required port": ("devices:\n  a: {compatible: microchip/mcp3425}\n",
                                  "must connect 'bus' (i2c)"),
        "unknown pin": ("overlays:\n  - set: {node: i2c1, scl: PZ1}\n",
                        "st/stm32h563zi has no pin 'PZ1'"),
        "unknown instance": ("overlays:\n  - set: {node: i2c1, instance: I2C9}\n",
                             "has no instance 'I2C9'"),
        "two MCUs": ("devices:\n  mcu2: {compatible: test/mcu}\n", "expected exactly one"),
        "unknown node": ("devices:\n  a: {compatible: microchip/mcp3425, bus: i2c9 @ 0x68}\n",
                         "unknown node 'i2c9'"),
        "absent provider": ("devices:\n  a: {compatible: microchip/mcp3425, bus: i2c1 @ 0x68}\n"
                            "overlays:\n  - delete: {node: i2c1}\n",
                            "'i2c1' is not present in this build"),
        "interface mismatch": ("devices:\n  a: {compatible: microchip/mcp3425, bus: spi1 @ 0x68}\n",
                               "provides no i2c ports"),
        "address outside part": ("devices:\n  a: {compatible: microchip/mcp3425, bus: i2c1 @ 0x50}\n",
                                 "below the minimum 104"),
        "address outside bus": ("devices:\n  a: {compatible: test/eeprom, bus: i2c1 @ 0x7f}\n",
                                "exceeds the maximum"),
        "unknown attachment field": ("devices:\n  a: {compatible: microchip/mcp3425, bus: {from: i2c1, address: 0x68, speed: 1}}\n",
                                     "attachment has no field 'speed'"),
        "missing attachment field": ("devices:\n  b: {compatible: test/bridge, bus: {from: spi1, mode: 0, rate: 1 MHz}}\n",
                                     "needs attachment field 'cs'"),
        "narrowed enum": ("devices:\n  b: {compatible: test/bridge, bus: {from: spi1, cs: mcu.PD14, mode: 1, rate: 1 MHz}}\n",
                          "1 is not one of: 0, 3"),
        "no key on gpio": ("devices:\n  l: {compatible: test/led, line: mcu.PA0 @ 1}\n",
                           "has no attachment key"),
        "line not chosen": ("devices:\n  l: {compatible: test/led, line: mcu}\n",
                            "choose a line of 'mcu.gpio'"),
        "line index range": ("devices:\n  b: {compatible: test/bridge, bus: {from: spi1, cs: mcu.PD14, mode: 0, rate: 1 MHz}}\n"
                             "  l: {compatible: test/led, line: b.gpio.6}\n", "index 6 is out of range"),
        "bad line name": ("devices:\n  l: {compatible: test/led, line: mcu.PZ9}\n",
                          "has no port or line 'PZ9'"),
        "rate too fast": ("overlays:\n  - set: {node: i2c1, rate: 1 MHz}\n"
                          "devices:\n  a: {compatible: microchip/mcp3425, bus: i2c1 @ 0x68}\n",
                          "requires rate <= 400 kHz; 'i2c1.i2c' has 1 MHz"),
        "write too large": ("devices:\n  b: {compatible: test/bridge, bus: {from: spi1, cs: mcu.PD14, mode: 0, rate: 1 MHz}}\n"
                            "  o: {compatible: solomon/ssd1306, bus: b.i2c @ 0x3c}\n",
                            "requires max_write >= 129 bytes; 'b.i2c' has 32 bytes"),
        "undeclared capability": ("devices:\n  n: {compatible: test/norate, bus: {from: spi1, cs: mcu.PD14, mode: 0, rate: 1 MHz}}\n"
                                  "  a: {compatible: microchip/mcp3425, bus: n.i2c @ 0x68}\n",
                                  "does not declare 'rate'"),
        "duplicate address": ("devices:\n  a: {compatible: microchip/mcp3425, bus: i2c1 @ 0x68}\n"
                              "  b: {compatible: microchip/mcp3425, bus: i2c1 @ 0x68}\n",
                              "I2C address 0x68 on 'i2c1.i2c' overlaps 'a'"),
        "pin used twice": ("devices:\n  i2c2: {compatible: st/stm32-i2c, instance: I2C2, scl: PB8, sda: PB11, rate: 100 kHz}\n",
                           "'mcu.PB8' is already used by 'i2c1.scl'"),
        "instance used twice": ("devices:\n  i2c2: {compatible: st/stm32-i2c, instance: I2C1, scl: PB10, sda: PB11, rate: 100 kHz}\n",
                                "already used by 'i2c1.instance'"),
        "chip select on a bus pin": ("devices:\n  b: {compatible: test/bridge, bus: {from: spi1, cs: mcu.PB9, mode: 0, rate: 1 MHz}}\n",
                                     "'mcu.PB9' is already used by 'i2c1.sda'"),
        "exclusive line": ("devices:\n  l1: {compatible: test/led, line: mcu.PA0}\n"
                           "  l2: {compatible: test/led, line: mcu.PA0}\n",
                           "'mcu.PA0' is already used by 'l1.line'"),
        "unshared read": ("devices:\n  s1: {compatible: test/sensor, bus: i2c1 @ 0x40, irq: mcu.PA1}\n"
                          "  s2: {compatible: test/sensor, bus: i2c1 @ 0x41, alert: mcu.PA1}\n",
                          "every reader of a shared input"),
        "deferred line where immediate is required": (
            "devices:\n  b: {compatible: test/bridge, bus: {from: spi1, cs: mcu.PD14, mode: 0, rate: 1 MHz}}\n"
            "  w: {compatible: tasuki/line-loopback, a: b.gpio.0, b: mcu.PA0}\n",
            "requires line >= immediate; 'b.gpio' has deferred"),
        "cycle": ("devices:\n  l1: {compatible: test/loop, up: l2.down @ 0x10}\n"
                  "  l2: {compatible: test/loop, up: l1.down @ 0x10}\n", "dependency cycle: l1 → l2 → l1"),
        "floating": ("devices:\n  f: {compatible: test/floating}\n", "not connected to the platform"),
    }

    def test_cases(self):
        for name, (app, message) in self.CASES.items():
            with self.subTest(name):
                problem = failure(app, {"board": "nucleo-h563zi"})
                diagnostic = problem.diagnostics[0]
                self.assertIsNotNone(diagnostic.location, str(problem))
                if message is not None:
                    self.assertIn(message, str(problem))

    def test_span_overlap(self):
        problem = failure("""
            devices:
              e: {compatible: test/eeprom, bus: i2c1 @ 0x50}
              s: {compatible: test/sensor, bus: i2c1 @ 0x40}
              t: {compatible: test/sensor, bus: {from: i2c1, address: 0x47}}
              u: {compatible: test/sensor, bus: i2c1 @ 0x47}
            """)
        self.assertIn("I2C address 0x47 on 'i2c1.i2c' overlaps 't'", str(problem))
        model("""
            devices:
              e: {compatible: test/eeprom, bus: i2c1 @ 0x50}
              s: {compatible: test/sensor, bus: i2c1 @ 0x47}
            """)  # 0x47 sits just below the EEPROM's 0x50-0x57: no overlap

    def test_component_scope(self):
        problem = failure("""
            instances:
              s: {component: c.io.yaml}
            """, c_dot_io_dot_yaml="""
            component: c
            devices:
              a: {compatible: microchip/mcp3425, bus: i2c1 @ 0x68}
            """)
        self.assertIn("components see only their own labels and parameters", str(problem))

    def test_parameter_interface(self):
        problem = failure("""
            instances:
              s: {component: c.io.yaml, bus: i2c1}
            """, c_dot_io_dot_yaml="""
            component: c
            params:
              bus: {interface: spi}
            devices:
              a: {compatible: microchip/mcp3425, bus: $bus @ 0x68}
            """)
        self.assertIn("parameter '$bus' is spi, but 'bus' needs i2c", str(problem))

    def test_errors_collected_across_nodes(self):
        problem = failure("""
            devices:
              a: {compatible: microchip/mcp3425, bus: i2c1 @ 0x68, x: 1}
              b: {compatible: solomon/ssd1306, bus: i2c1 @ 0x3c, y: 2}
            """)
        self.assertEqual(len(problem.diagnostics), 2)


if __name__ == "__main__":
    unittest.main()
