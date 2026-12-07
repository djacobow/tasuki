"""C++ generation from a checked model (io.hpp).

Following fundamentals F5, the output holds declarations and constant data
only (no function bodies):

    namespace <ns>::gen {
      inline constexpr std::size_t kAdc0Bus = 0;          // consumer indexes
      inline constexpr std::array<tasuki::io::NodeInfo, 5> kNodes{...};
      struct Io {                                          // an aggregate
        using I2c1 = <driver type>;
        Platform& platform;
        I2c1 i2c1{<driver init>};                          // provider-first
        tasuki::io::Runtime<Event, Platform, I2c1> runtime{"io", kNodes, kEdges, platform, i2c1};
      };
    }

With signals, the namespace also holds `kSignals` (descriptors) and
`signals::<name>` typed handles, and `Io` holds the provider channels, the
signal state and `io::Signals<Platform> signals`, which the runtime ticks.

An application holds one, built at startup so its mostly-zero members do not
become a .data image (`core::Static<gen::Io> io{platform};`; plain
`gen::Io io{platform};` also works), and
registers `io.runtime`.
Members exist only for nodes whose binding names a driver with an `init`
template; `Event` and `Platform` resolve in the application's namespace.

Driver templates substitute:
    $property     the node's property as a C++ literal (quantities as integers
                  in SI units, e.g. 80 kHz -> 80000; symbols as written)
    $port.count   number of consumers attached to a provided port
    $port.table   their attachment keys in index order, e.g. {0x68}, {0x3c}
    $pin.port     for a pin property, its port letter (PB8 -> B)
    $pin.index    for a pin property, its index (PB8 -> 8)
    $port.size    like count, but 0 is allowed (a provider with no attachments)
    $port.bus     for a `whole: true` consumed bus, io::BusPort::of(provider),
                  or {} when the optional port is unconnected
    $port.device  for a consumed port, the handle from the provider member:
                  I2c4::device<kExp0Bus>(i2c4), Mcu::line<'E', 11>() for a
                  named MCU line, exp0.pin(8) for an indexed line
    $path         the node path as a string literal
"""
from __future__ import annotations

from fractions import Fraction
import re

from .diagnostics import error
from .model import DEFAULT_RECOVERY, Model, recovery_policy
from .provenance import header, inputs
from .units import Quantity

_TEMPLATE = re.compile(r"\$([a-z_][a-z0-9_]*)(?:\.([a-z_]+))?")


def camel(path: str) -> str:
    return "".join(part[:1].upper() + part[1:] for part in re.split(r"[._]", path) if part)


def identifier(path: str) -> str:
    return path.replace(".", "_")


def literal(value, location) -> str:
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, Fraction):
        if value.denominator != 1:
            raise error(location, f"{value} is not an integer; C++ templates need integers")
        return str(value.numerator)
    if isinstance(value, Quantity):
        if value.value.denominator != 1:
            raise error(location, f"{float(value.value):g} (SI) is not an integer; express "
                        "the property so its SI value is whole")
        return str(value.value.numerator)
    return str(value)


def attachments(model: Model, node: str, port: str) -> list[tuple[str, str, object]]:
    """(consumer path, consumer port, key value) in index order: consumer init order."""
    result = []
    for path in model.order:
        for connection in model.devices[path].connections.values():
            provider = connection.provider
            if provider and provider.node == node and provider.port == port:
                if model.devices[path].binding.consumes[connection.port].whole:
                    continue  # takes the bus as a whole: not in its device table
                interface = model.interfaces[model.devices[node].binding.provides[port].interface]
                key = connection.attachment.get(interface.key) if interface.key else None
                result.append((path, connection.port, key))
    return result


def _key(value) -> str:
    if isinstance(value, int) and not isinstance(value, bool):
        return f"{{0x{value:02x}}}"
    return "{" + str(value) + "}"


def substitute(model: Model, path: str, template: str) -> str:
    device = model.devices[path]
    location = device.binding.driver.location

    def replace(match: re.Match) -> str:
        name, attribute = match.group(1), match.group(2)
        if attribute is None:
            if name == "path":
                return '"' + path + '"'
            return literal(device.properties[name], location)
        if attribute == "device":
            return _device_handle(model, path, name, location)
        if attribute == "bus":
            return _bus_port(model, path, name, location)
        if attribute in ("provider", "type", "slot"):
            return _provider_part(model, path, name, attribute, location)
        if attribute in ("port", "index"):
            spec = device.binding.properties.get(name)
            if spec is None or spec.type != "pin":
                raise error(location, f"'${name}.{attribute}' needs a pin property")
            pin = device.properties[name]  # e.g. PB8
            return pin[1] if attribute == "port" else str(int(pin[2:]))
        if name not in device.binding.provides:
            raise error(location, f"driver template names unknown port '{name}'")
        users = attachments(model, path, name)
        if attribute == "size":
            return str(len(users))
        if attribute == "count":
            if not users:
                raise error(device.node.location, f"'{path}.{name}' has no attached devices, "
                            "but its driver needs at least one; gate the node with when:")
            return str(len(users))
        interface = model.interfaces[device.binding.provides[name].interface]
        if interface.name == "spi":  # each device's configuration, by chip select
            return ", ".join(_spi_config(model, consumer, port, location)
                             for consumer, port, _ in users)
        if interface.key != "address":  # plain keys (UDP ports): no wrapper type
            return ", ".join(str(key) for _, _, key in users)
        return ", ".join(_key(key) for _, _, key in users)

    return _TEMPLATE.sub(replace, template)


def _device_handle(model: Model, path: str, port: str, location) -> str:
    """`$port.device`: the handle a consumer gets from its provider member."""
    device = model.devices[path]
    if port not in device.binding.consumes:
        raise error(location, f"driver template names unknown consumed port '{port}'")
    connection = device.connections.get(port)
    if connection is None or connection.provider is None:
        if device.binding.consumes[port].optional:
            return "{}"  # an empty handle: the feature is unavailable
        raise error(device.node.location, f"'{path}.{port}' is not connected, but its driver "
                    "needs it")
    target = connection.provider
    provider = target.node
    driver = model.devices[provider].binding.driver
    if driver is None or driver.init is None:
        raise error(device.node.location, f"'{path}.{port}' is connected to '{provider}', "
                    "which has no generated C++ object to take a handle from")
    if target.line is not None:  # a named MCU line, e.g. PE11
        return f"{camel(provider)}::line<'{target.line[1]}', {int(target.line[2:])}>()"
    if target.index is not None:  # an indexed line, e.g. an expander pin
        return f"{identifier(provider)}.pin({target.index})"
    provided = model.devices[provider].binding.provides[target.port]
    if model.interfaces[provided.interface].multiplicity != "multi_drop":
        return f"{identifier(provider)}.{target.port}()"  # a whole port: stream()
    return (f"{camel(provider)}::device<k{camel(path)}{camel(port)}>"
            f"({identifier(provider)})")


def _provider_part(model: Model, path: str, port: str, attribute: str, location) -> str:
    """`$port.provider` (the provider member), `.type` (its type alias) and
    `.slot` (this consumer's index constant on it), for a driver that needs
    the provider itself, as an SD card needs its SPI controller to change
    rate and reset the bus."""
    device = model.devices[path]
    if port not in device.binding.consumes:
        raise error(location, f"driver template names unknown consumed port '{port}'")
    connection = device.connections.get(port)
    if connection is None or connection.provider is None:
        raise error(device.node.location, f"'{path}.{port}' is not connected, but its driver "
                    "needs its provider")
    provider = connection.provider.node
    if model.devices[provider].binding.driver is None:
        raise error(device.node.location, f"'{path}.{port}' is connected to '{provider}', "
                    "which has no generated C++ object")
    if attribute == "provider":
        return identifier(provider)
    if attribute == "type":
        return camel(provider)
    return f"k{camel(path)}{camel(port)}"


def _spi_config(model: Model, consumer: str, port: str, location) -> str:
    """One SPI device's configuration from its attachment: chip select (active
    low, the SPI convention), maximum rate, mode and bit order."""
    attachment = model.devices[consumer].connections[port].attachment
    line = str(attachment["cs"]).rsplit(".", 1)[-1]  # mcu.gpio.PD14 -> PD14
    rate = literal(attachment["rate"], location)
    lsb = "true" if attachment.get("order") == "lsb" else "false"
    return (f"{{{{GPIO{line[1]}, GPIO_PIN_{int(line[2:])}, false}}, {rate}, "
            f"{attachment['mode']}, {lsb}}}")


def _bus_port(model: Model, path: str, port: str, location) -> str:
    """`$port.bus`: a whole-bus consumer's type-erased handle to its provider."""
    device = model.devices[path]
    consumed = device.binding.consumes.get(port)
    if consumed is None or not consumed.whole:
        raise error(location, f"'${port}.bus' needs a consumed port with whole: true")
    connection = device.connections.get(port)
    if connection is None or connection.provider is None:
        return "{}"
    return f"tasuki::io::BusPort::of({identifier(connection.provider.node)})"


def generate(model: Model, ids: dict[str, int], namespace: str, lock_path: str | None,
             signal_ids: dict[str, int] | None = None) -> str:
    members = [path for path in model.order
               if model.devices[path].binding.driver is not None
               and model.devices[path].binding.driver.init is not None]
    used = inputs(model) + ([lock_path] if lock_path else [])
    out = [header("cpp", sorted(used), "//"), "#pragma once\n\n",
           "#include <array>\n#include <cstddef>\n#include <cstdint>\n#include <string_view>\n\n",
           '#include "io/runtime.hpp"\n']
    if any(d.binding.handles for d in model.devices.values()):
        out.append('#include "io/stream.hpp"\n')
    if model.signals:
        out.append('#include "io/signal.hpp"\n')
        if any(signal.stages for signal in model.signals.values()):
            out.append('#include "io/convert.hpp"\n')
    includes: list[str] = []
    for path in members:
        driver = model.devices[path].binding.driver
        for name in [driver.header] + driver.includes:
            if name not in includes:
                includes.append(name)
    for name in model.description.headers + includes:
        out.append(f'#include "{name}"\n')
    out.append(f"\nnamespace {namespace}::gen {{\n\n")
    out.append("  // Device index of each consumer on its provider (attachment order).\n")
    for path in members:
        for port, provided in model.devices[path].binding.provides.items():
            if model.interfaces[provided.interface].multiplicity != "multi_drop":
                continue  # one consumer: no device table
            for index, (consumer, consumer_port, key) in enumerate(attachments(model, path, port)):
                shown = f" @ 0x{key:02x}" if isinstance(key, int) else ""
                out.append(f"  inline constexpr std::size_t k{camel(consumer)}"
                           f"{camel(consumer_port)} = {index};  // {path}.{port}{shown}\n")
    out.append("\n  // Every node present in this build, in init order.\n")
    out.append(f"  inline constexpr std::array<tasuki::io::NodeInfo, {len(model.order)}> "
               "kNodes{{\n")
    for path in model.order:
        device = model.devices[path]
        member = str(members.index(path)) if path in members else \
            "tasuki::io::NodeInfo::kNoMember"
        entry = device.node.entries.get("auto_reset")
        backoff, cap, attempts = recovery_policy(entry.value) if entry else DEFAULT_RECOVERY
        out.append(f'      {{"{path}", "{device.compatible}", {ids.get(path, 0)}, {member}, '
                   f'{backoff}, {cap}, {attempts}}},\n')
    out.append("  }};\n\n")
    edges = sorted({(members.index(path), members.index(connection.provider.node))
                    for path in members
                    for connection in model.devices[path].connections.values()
                    if connection.provider and connection.provider.node in members})
    out.append("  // Member dependencies (consumer, provider), for readiness propagation.\n")
    out.append(f"  inline constexpr std::array<tasuki::io::Edge, {len(edges)}> kEdges{{{{")
    out.append("".join(f"{{{c}, {p}}}, " for c, p in edges).rstrip(", ") + "}};\n\n")
    if model.signals:
        out.append(_signal_table(model, signal_ids or {}))
    out.append("  // Hold one in the application (`core::Static<gen::Io> io{platform};`,\n"
               "  // core/foundation/startup.hpp) and register `io.runtime`. Members are\n"
               "  // declared provider-first.\n")
    out.append("  struct Io {\n")
    for path in members:
        out.append(f"    using {camel(path)} = "
                   f"{substitute(model, path, model.devices[path].binding.driver.type)};\n")
    out.append("\n    Platform& platform;\n")
    for path in members:
        init = substitute(model, path, model.devices[path].binding.driver.init)
        out.append(f"    {camel(path)} {identifier(path)}{init};\n")
    types = "".join(f", {camel(path)}" for path in members)
    names = "".join(f", {identifier(path)}" for path in members)
    signals_arg = ""
    for path, device in model.devices.items():
        if not device.binding.handles:
            continue
        ports = [name for name, connection in device.connections.items()
                 if connection.provider is not None]
        out.append(f"    // Handles for the application's `{path}` ({device.compatible}).\n")
        out.append(f"    std::array<tasuki::io::stream::Stream, {len(ports)}> "
                   f"{identifier(path)}_ports{{{{")
        out.append(", ".join(_device_handle(model, path, name, device.binding.location)
                             for name in ports) + "}};\n")
        # Its properties, for the application to pass on (a console's format).
        for name, spec in device.binding.properties.items():
            if name not in device.properties:
                continue
            value = device.properties[name]
            shown = (f'std::string_view{{"{value}"}}' if spec.type in ("enum", "string")
                     else literal(value, device.binding.location))
            out.append(f"    static constexpr auto {identifier(path)}_{name} = {shown};\n")
    if model.signals:
        count = len(model.signals)
        out.append(f"    std::array<tasuki::io::Channel, {count}> channels{{{{\n")
        for signal in model.signals.values():
            out.append(f"        tasuki::io::Channel{{{_channel(model, signal)}}},  // "
                       f"{signal.path}\n")
        out.append("    }};\n")
        out.append(f"    std::array<tasuki::io::SignalState, {count}> signal_state{{}};\n")
        out.append("    tasuki::io::Signals<Platform> signals{kSignals, channels, signal_state, "
                   "platform};\n")
        signals_arg = ", &signals"
    out.append(f"    tasuki::io::Runtime<Event, Platform{types}> runtime{{\"io\", kNodes, kEdges, "
               f"platform{signals_arg}{names}}};\n")
    out.append("  };\n\n")
    out.append(f"}}  // namespace {namespace}::gen\n")
    return "".join(out)


# ----- signals ---------------------------------------------------------------
_KINDS = {"level": "level", "bool": "boolean", "uint": "uint", "int": "sint",
          "quantity": "quantity"}
_REFS = {"in": "InputRef", "out": "OutputRef", "inout": "InoutRef"}
_VIEWS = {"raw": "raw", "volts": "volts", "float": "floating", "level": "level",
          "readback": "readback"}


def _native(signal) -> str:
    from .conversions import dimension_cpp
    if signal.kind == "quantity":
        return f"tasuki::io::units::Quantity<{dimension_cpp(signal.unit.dimension)}>"
    return {"level": "tasuki::io::gpio::Level", "bool": "bool", "uint": "std::uint32_t",
            "int": "std::int32_t"}[signal.kind]


def _views(signal) -> str:
    names = [f"tasuki::io::views::{_VIEWS[view]}" for view in signal.views]
    return " | ".join(names) if names else "0u"


def _float(value) -> str:
    from .conversions import float_cpp
    return float_cpp(Fraction(value))


def _signal_table(model: Model, signal_ids: dict[str, int]) -> str:
    out = ["  // Signals in declaration order; handles index this table.\n",
           f"  inline constexpr std::array<tasuki::io::SignalInfo, {len(model.signals)}> "
           "kSignals{{\n"]
    for signal in model.signals.values():
        fields = [f'.path = "{signal.path}"', f".id = {signal_ids.get(signal.path, 0)}",
                  f".direction = tasuki::io::Direction::{signal.direction}",
                  f".kind = tasuki::io::Kind::{_KINDS[signal.kind]}"]
        if signal.period is not None:
            fields.append(f".period_us = {round(signal.period * 1000000)}")
        fields.append(f".views = {_views(signal)}")
        if signal.active_low:
            fields.append(".active_low = true")
        mode = signal.line_mode
        if mode is None and signal.direction == "out" and signal.interface == "gpio":
            mode = "output"
        if mode is not None:
            fields += [".configure_line = true", f".line_mode = tasuki::io::gpio::Mode::{mode}"]
        if signal.channel.line is not None:  # an on-chip (MCU) line
            fields.append(".early = true")
        if signal.start is not None:
            fields += [".has_initial = true", f".initial = {'true' if signal.start else 'false'}"]
        if signal.settle:
            fields.append(f".settle_us = {round(signal.settle * 1000000)}")
        if signal.volts_per_code is not None and signal.interface != "gpio":
            fields.append(f".volts_per_code = {_float(signal.volts_per_code)}")
        if signal.stages:
            stages = ", ".join(stage.cpp() for stage in signal.stages)
            fields.append(f".convert = &tasuki::io::convert::Run<{stages}>")
            if signal.interface == "analog-out" and signal.readback:
                fields.append(f".inverse = &tasuki::io::convert::Inverse<{stages}>")
        if signal.max_code is not None:
            fields.append(f".max_code = {signal.max_code}")
        if signal.filter is not None:
            values = signal.filter.values
            fields += [".filtered = true", f".alpha = {_float(values['alpha'] or 0)}",
                       f".max_step = {_float(values['max_step'] or 0)}"]
        if signal.range is not None:
            fields += [".has_range = true", f".range_low = {_float(signal.range[0])}",
                       f".range_high = {_float(signal.range[1])}"]
        if signal.unit is not None:
            fields += [f'.unit = "{signal.unit_name}"',
                       f".unit_scale = {_float(signal.unit.scale)}",
                       f".unit_offset = {_float(signal.unit.offset)}"]
        out.append("      {" + ", ".join(fields) + "},\n")
    out.append("  }};\n\n")
    out.append("  // Typed signal handles: the direction is the type, T the native kind.\n")
    out.append("  namespace signals {\n")
    for signal in model.signals.values():
        ref = _REFS[signal.direction]
        out.append(f"    inline constexpr tasuki::io::{ref}<{_native(signal)}, {_views(signal)}> "
                   f"{identifier(signal.path)}{{{signal.index}}};\n")
    out.append("  }  // namespace signals\n\n")
    return "".join(out)


def _channel(model: Model, signal) -> str:
    target = signal.channel
    provider = target.node
    driver = model.devices[provider].binding.driver
    if driver is None or driver.init is None:
        raise error(signal.location, f"signal '{signal.path}' uses '{provider}', which has no "
                    "generated C++ object to take a channel from")
    if target.line is not None:
        return f"{camel(provider)}::line<'{target.line[1]}', {int(target.line[2:])}>()"
    method = "pin" if signal.interface == "gpio" else "channel"
    return f"{identifier(provider)}.{method}({target.index or 0})"
