# Ethernet networking

The `net` feature adds a separate lwIP-based network service and the `net`
module to either board selection of the STM32 console. It is off by default
and independent of logging,
UART, and USB. No networking methods are added to the scheduler/platform API.
Networking supports IPv4 ARP, ping, DHCP/static addressing, and a single-client
TCP console port. IPv6, DNS, TLS, fragmentation/reassembly, and a general connection
API are not implemented yet. Besides DHCP, UDP serves fixed-port sockets
(`net::UdpSockets`, `lib/net/udp.h`) such as the [remote bus](../spec/io.md#io-018).

Initialize the additional pinned submodules and build:

```sh
git submodule update --init third_party/lwip third_party/lan8742
python3 tools/app.py setup build/net-h755 --app examples/stm32_console/network.io.yaml --board nucleo-h755zi-q
meson compile -C build/net-h755
# H563: use build/net-h563 and omit --board (or pass --board nucleo-h563zi).
```

Keep the regular HAL/CMSIS/USB dependency setup from [Boards](boards.md).
Use the chosen build directory's `flash`/`flash-openocd` target for programming.
Connect RJ45 CN14 to a LAN with DHCP and issue `net status` through UART or USB.
Link/address changes are also logged. If logging is disabled, the network still
works but status output is silent. H755 needs Ethernet jumpers JP6 and JP7 fitted;
H563 needs JP6. Retain stock RMII solder bridges. The PHY supplies the 50 MHz RMII
reference, independently of the internal HSI CPU clock.

The demo's configuration is passed to `net::Service` in
`platform/stm32/boards/network.hpp`, through a configuration factory invoked
in stage1. It defaults to DHCP and a locally administered MAC derived from the
MCU UID. For static addressing, supply a factory that sets `dhcp = false` and
the `address`, `netmask`, and `gateway` arrays; the
configuration defaults for static mode are 192.168.50.2/24 with no gateway.
Override `mac` if the deployment assigns MAC addresses; the UID hash is a demo
convention, not an assigned globally unique address. Hardware-init faults are
reported without preventing other modules from running; reset retries hardware
initialization. Cable/DHCP recovery is automatic.

`lib/net/service.h` is independent of Tasuki and lwIP headers. The application owns
its borrowed driver and clock and calls `init()`, `poll()`, and `snapshot()`.
One service may be active per process because NO_SYS lwIP has global state.
Initialization is single-use; destruction stops the interface. All service
access is serialized in one caller context, never from interrupts.
`lib/net/module.hpp` provides the thin Tasuki adapter and `net status` command.
The module polls every 1 ms, consumes at most four frames per invocation, runs
lwIP timeouts even without traffic, and samples link status every 250 ms.

lwIP 2.2.1 and LAN8742 are pinned submodules; the MAC drivers come from the
existing H5/H7 HAL. lwIP uses fixed static pools, including sixteen 1536-byte
RX pbufs and fixed 256/768/1600-byte allocation buckets, never libc allocation.
The driver uses eight RX descriptors, sixteen RX buffers for replacement, four
TX descriptors, and four TX buffers. Frames are copied between these DMA
buffers and lwIP; TX ownership lasts through completion. RX processing,
backpressure drops, reconnect teardown, and malformed packets cannot borrow
application storage. Interrupt handlers never call lwIP.

The H755 linker reserves 0x24070000–0x2407ffff for `.eth_dma`, avoiding DTCM,
UART DMA storage, and M4 memory. MPU region 7 marks it noncacheable, including
when D-cache is enabled. H563 uses ordinary SRAM with its current cache setup.
Keep these linker sections, H755's eight RX descriptors in the HAL config, and
board Ethernet setup after CubeMX regeneration. Pin/clock setup remains owned
by the example, not a board BSP. H755 RMII TXD1 is PB13; H563's is PB15.

Host tests use the real lwIP stack with fake Ethernet frames and a fake clock:

```sh
meson setup build/net --native-file meson/clang.ini -Dfeatures=net
meson test -C build/net --print-errorlogs
```

They cover ARP, ICMP echo, DHCP acquisition/retry and clock wrap, link changes,
RX budget, exhausted packet pools, bad frames, and unrelated-module operation
after hardware initialization failure. Allocator interception checks that stack
initialization, packet processing, and shutdown do not use the runtime heap.

On NUCLEO-H755ZI-Q, hardware checks passed for 100 Mbit full-duplex link,
DHCP, static IPv4, ping (including 1,400-byte payloads), cable reconnection,
and USB console port responsiveness. Static addressing was tested by overriding
the configuration in RAM before service initialization, using the board's
current DHCP lease address; a reset restored the default DHCP configuration.
The RX adapter treats a null chain head as a new packet: ST's HAL retains the
previous tail after delivery, so testing that tail would leak receive buffers.
H563 Ethernet has passed hardware checks for DHCP, 100 Mbit full-duplex link,
1,400-byte ping payloads, TCP commands, rejection of a second client, and TCP
reconnection, including DHCP recovery after physically unplugging Ethernet.
Static IPv4 remains to validate on H563 hardware.


With the `tcp` feature, both STM32 demos also give the console a TCP port,
**1000**. Connect using the address from
`net status`, for example:

```sh
nc 192.168.1.147 1000
# Then type help, net status, board timer 100000, etc.
```

Only one active client is accepted; additional clients are reset. Closing the
connection discards partial input and queued output. The next connection starts
fresh. Logs are shared across all subscribers, including commands entered on
UART or USB. Input uses the common line collector and dispatcher; the local
terminal supplies echo. This is plain TCP, not Telnet or TLS, and has no
authentication. Peer half-close also ends the connection, so keep the connection
open while waiting for command output.

Omitting the `tcp` feature removes this port from the console while retaining
networking. UART, USB, and logging remain independently selectable. The port
is the `tcp1000` node's `port` in the console application's description (`tasuki/lwip-tcp`,
`net::TcpStream`; [byte streams](../spec/io.md#io-015)). `lib/net/tcp_server.h`
exposes the Tasuki-independent, nonblocking `TcpServer` used by it. Its service
must outlive it (a server built with only a port checks lwIP's interface
instead); stop the server before stopping the service. Call both from the
same serialized context. It uses fixed 4 KiB input and 8 KiB output buffers;
TCP receive-window flow control handles full input buffers, and direct writes that exceed available room fail. The console waits for space
before delivering a log record to a connected TCP port.
No logs are saved for disconnected clients. lwIP has fixed pools for four simultaneous listeners (console, OTA, file
service and the stream bridge), five TCP PCBs (one connection per listener plus
one spare for handshakes), and 24 segments. The IO checker counts the
listeners in the description against this pool ([byte streams](../spec/io.md#io-015)).

Earlier H755 hardware checks passed for TCP `help`, `net status`, asynchronous
timer logs, rejection of a second client, and reconnect after an unfinished command.
Packet tests also cover a full receive window, complete-record output overflow,
peer FIN/reset, and link-loss recovery. H563 has build coverage, including TCP
without UART/USB/logging and networking without the TCP console port. Its UART
and USB console ports, Ethernet, and TCP console port also pass initial hardware bring-up checks.

## The full H563 console

For the full H563 console matching the H755 configuration:

```sh
python3 tools/app.py setup build/net-h563 --app examples/stm32_console/network.io.yaml
meson compile -C build/net-h563
meson compile -C build/net-h563 flash-openocd
```

Keep ST-LINK connected, connect CN13 USB-C for the independent USB console port,
and CN14 to a DHCP LAN. `net status` reports the address for `nc <address> 1000`.
Use `target/stm32h5x.cfg` for H563. Both boards may remain connected: select each
ST-LINK serial explicitly and give their OpenOCD servers separate ports, as
shown in [Testing](testing.md#h755-reliability-and-ab-hil). If GDB attachment cannot halt the old firmware,
issue `reset halt` through OpenOCD before attaching.
