# STM32 memory and allocation

Start with the build's [memory reports](#build-reports) to find the largest
static allocations and remaining stack headroom. The [STM32 memory contract](../spec/stm32.md#stm32-006)
defines the stack bounds, reserved regions and heap trap.

## What the binary audit found

The earlier H755 full console had linked libc allocation and C++ exception
support despite compiling application code with exceptions disabled. A live
`board stats` call grew its heap by **744 bytes**: the average column used
floating-point `printf`. Runtime `string_view::substr` checks and libstdc++'s
assertion reporter also pulled in exception support, including a constructor
that attempted to allocate an emergency exception pool.

The console now uses nonthrowing view operations after checking bounds.
STM32 compilation disables libstdc++'s optional assertion reporter in libraries
as well as application sources; Tasuki's explicit validation and the existing
C-assert policy remain unchanged. Statistics print a one-decimal average using
integer arithmetic, rounded half up. The underlying counters and `average()`
accessor retain their precision.

**Linked allocation functions are not proof that allocation happens.** Full
newlib includes possible allocating paths within formatted I/O, including
floating-point conversion. Tasuki no longer uses it: logs and every other text
(signal values, displays) go through `core::format_to`
(`lib/core/format/format.hpp`), which is bounded and allocation-free, so no
image links a printf. Replacing `vsnprintf` saved 22 to 36 KiB of flash per
image (newlib's printf, its floating-point conversion and locale data) and
about 390 bytes of RAM. Keep it that way: an application calling `snprintf`
links all of it back. The formatter avoids `std::string_view::substr`, whose
range check would link exception support (above). The networking module uses
statically reserved lwIP pools, not the libc heap.

## Initialized data and placement

A static object whose members all have constexpr constructors is
constant-initialized: the whole object, buffers and counters included, becomes
an image in `.data`, stored in flash and copied to RAM at every boot, even when
almost all of it is zeros. An aggregate (such as the generated `gen::Io`)
stays there even with a non-constant member, which is written on top of the
image at runtime. The console example's composed `Components` made the H755
image's `.data` 30.6 KiB, 96% zeros. `core::Static<T>`
(`lib/core/foundation/startup.hpp`), a class derived from `T` with a
non-constexpr constructor, makes such an object dynamically initialized: it
lives in zeroed `.bss` and only its non-zero members are written when static
constructors run. It stays the object itself, so its address and its members'
addresses remain constants that other static objects can hold (a reference to
separately built storage would not be one, and objects capturing a member's
address would then be initialized at runtime, in no defined order across
files). The examples hold their composition and `gen::Io` this way. Measured
`.data`: the H755 console 30,588 to 2,652 bytes, the H563 console 31,676 to
2,652, the H503 console 12,356 to 2,572 (of 128 KiB flash), blinky and storage
about 5.1 to 2.3 KiB; code grew by 16 to 72 bytes. A newly composed object
should be held the same way; `arm-none-eabi-nm -S --size-sort` shows large
`D` symbols.

Placement on the H755 (audited at the same time): the stack and control
state stay in DTCM (126 KiB, a third used by statics); DMA buffers are
already in AXI SRAM (`.dma_tx`: the UART output buffers and SD staging;
`.lwip_bss`: lwIP pools; `.eth_dma`). The only sizable buffer left in DTCM is
the logger's record queue (about 5 KiB). Module buffers sit inside the
composed objects with their control state, so moving them would mean
splitting objects; with DTCM two thirds free that is not worth doing yet.

## Build reports

ARM board builds automatically produce reports under `tools/memory/` in their
build directory; in an app build (docs/spec/apps.md) that is Tasuki's part,
`subprojects/tasuki/tools/memory/`. Tasuki's own builds can refresh them
explicitly with `meson compile -C build/arm memory-report`.

There is one JSON report per executable: standalone/A/B application, bootloader,
and sleeping M4 as applicable. Reports include each linker memory region's use
(read from the image's `.map` beside it), stack bounds and capacity, minimum
headroom, heap reservation, linked allocation symbols, and direct calls to
allocation functions. A region's use counts code and constants where they run,
initialized data both in RAM and in the flash it is copied from, and
zero-initialized data in RAM; the stack is not included, since it takes the
rest of its RAM region. `memory-summary.md` beside the reports puts every image
of the build in one Markdown table, titled with the board, fixture and
features; CI adds each ARM build directory's table to its job summary and
uploads the reports. `tools/memory_report.py` can also inspect a separately
built consumer ELF with `--elf`, `--output`, and optional `--map`/`--nm`/`--objdump`
paths, and combine reports with `--summary <reports...> --output <file>`.
Custom cross files must identify the matching `nm` and `objdump` tools.

Budgets are checked at link time, not estimated before building. Each linker
memory region rejects an image that does not fit, and each board's linker
script asserts that static data leaves at least `_Min_Stack_Size` for the
stack. Feature costs on the H563 add up to within about 1 KiB (the base console
build, with only its UART port, is about 91 KiB of flash and 22 KiB of RAM; `net` adds 35 KiB and
78 KiB, `usb` 22 KiB and 12 KiB), so a configure-time estimate is possible;
it is left until a part small enough to need one (a small G0) is added.

This is a static audit, not a proof about indirect calls or third-party private
allocators. The no-heap `_sbrk` implementation and runtime checks provide the
complementary evidence. Bootloader and application allocation counters have
independent lifetimes; one image's zero counter does not audit the other.

## Stack and hardware checks

Each reset handler calls `tasuki_stack_paint` immediately after setting MSP (and
MSPLIM on H563), before stack-using initialization calls or constructors. It
fills only the linked stack with `0xa5a5a5a5`, using no stack itself. Preserve
this startup call, the linker symbols/minimum assertion, and the zero heap
setting when regenerating CubeMX files. H755 standalone M7 startup also allows
M4 time to paint its larger SRAM stack before entering stop; preserve the
extended, bounded dual-core handshake budget.

The [HIL suites](testing.md) check startup and UART/USB/TCP statistics, commands,
timers and network traffic with zero heap requests, then deliberately verify
that `_sbrk` rejects a request. Bidirectional OTA checks capture the stack and
heap counters in the uploading image before reboot and again after each
destination boots. Per-test `*-memory.json` and
`*-stack.bin` artifacts retain the results.

Measured on 2026-09-21 on the connected Nucleo boards with the full A/B console, UART/USB/TCP
commands, 1,400-byte pings, and updates in both directions:

| Image | Available stack (bytes) | Largest observed overwrite (bytes) |
| --- | ---: | ---: |
| H563 application | 501,016 | 2,664 |
| H563 bootloader | 652,344 | 2,840 |
| H755 application | 17,200 | 3,520 |
| H755 bootloader | 128,056 | 3,520 |

These runs recorded zero heap requests in both application slots and both
bootloaders. Separate H755 standalone checks observed 2,424 of 36,880 stack
bytes, and five consecutive software-reset startups passed after extending the
M4 handshake wait. The sleeping M4 has 294,864 stack bytes and no linked
allocator; its stack watermark was not measured on hardware.

A watermark measures overwritten memory. It can miss stack-pointer excursions
that leave bytes untouched and does not establish a worst-case bound for all
future inputs or interrupts. Measure representative loads and retain margin;
use the linker minimum to reject clearly undersized builds. Tests that inject
faults may also use scratch RAM, so their watermarks need separate interpretation.

The initial H755 SD/FatFs plus network-console build used 84,952 bytes of ordinary
DTCM statics/alignment, 2,048 bytes for retained faults/emergency stack, and
left 44,072 bytes for the M7 stack. AXI SRAM holds 44,544 bytes of lwIP pools,
16,384 bytes of UART DMA buffers and 31,648 bytes of Ethernet storage. The
read-only filesystem HIL workload observed 3,480 stack bytes and zero heap
attempts. These measurements apply to this configuration, not every feature
combination or a worst-case execution path.

The subsequent H755 create/readback/remove HIL cycle observed 4,064 stack
bytes out of the same 44,072-byte region and zero heap attempts. This is
higher than the read-only workload above, but still a measured workload
rather than a worst-case bound.

After incremental SD response reads replaced the fixed capture window, the
H755 DMA configuration leaves 56,360 bytes for the DTCM stack (72,664 bytes
of ordinary statics/alignment). Two aligned 512-byte SPI DMA staging buffers
add 1,024 bytes in AXI SRAM, keeping caller buffers valid even in DTCM.
Read-only filesystem HIL observed 3,328 stack bytes; create/readback/remove
observed 4,024. Both recorded zero heap attempts. These are measured workloads,
not worst-case bounds. Broader bulk-data relocation remains a TODO.
