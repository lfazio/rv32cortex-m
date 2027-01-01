# rv32cortex-m

A retargetable 32-bit ISA emulator whose host is an **ARM Cortex-M
microcontroller**, with the emulated guest driving the host's **real
peripherals** through an identity-mapped passthrough window.

Four guest architectures (RISC-V RV32, Renesas RH850 G4MH, NXP PowerPC
e200z7 and ARM Cortex-M), each with an interpreter and a JIT; two JIT
backends (Thumb-2 and x86-64) behind one shared IR; and four platforms
(a native host runner and STM32F4/F7/N6 firmware).
Validated against the official
[RISC-V Architecture Test Suite](https://github.com/riscv/riscv-arch-test)
at **659/659** -- **672/672** for the default build, whose misaligned
accesses complete and so qualify for four more suites -- and the
Berkeley `riscv-tests` at **77/77**, on hardware
as well as on a host. The RV32 core implements the **RVI20U32** profile
and every extension it lists as optional, boots Linux 6.12 under
OpenSBI, and is described extension by extension -- including the
mandatory lists of RVA20 and RVA22, which are 64-bit only and which it
meets read for RV32 --
in [docs/frontend/rv32.md](docs/frontend/rv32.md#profiles).

The ARMv7-M frontend began as a way to make the **Thumb-2 backend
testable without hardware** — `tests/guest/armv7m/t2exec.c` compiles the
real encoder into a Cortex-M guest, emits instructions into guest RAM
and executes them — and is now a complete ARMv7E-M + FPv5-SP core with a
JIT, **checked against a real Cortex-M7** rather than another emulator:
the same test programs run as guests and as native Nucleo-F746ZG
firmware, and every difference is the emulator's. See
[docs/frontend/armv7m.md](docs/frontend/armv7m.md). A Cortex-M33
(ARMv8-M Mainline) runs from the same sources, held to an RP2350's in the
same way: [docs/frontend/armv8m.md](docs/frontend/armv8m.md) -- and with
TrustZone, both states: [docs/frontend/armv8m-tz.md](docs/frontend/armv8m-tz.md). So does a
Cortex-M55 (ARMv8.1-M with Helium), held to an STM32N6's:
[docs/frontend/armv81m.md](docs/frontend/armv81m.md), and its TrustZone:
[docs/frontend/armv81m-tz.md](docs/frontend/armv81m-tz.md). And a
Cortex-M0+ (ARMv6-M), with no part here to hold it to:
[docs/frontend/armv6m.md](docs/frontend/armv6m.md).

---

**Every build gate, and which combinations are checked, is in [BUILD.md](BUILD.md)** — with `scripts/build-matrix.sh` to build
all of them. Two configurations had stopped compiling before it
existed.

## The idea

The emulator turns an ARM Cortex-M part into a RISC-V machine. The
interesting part is not the interpreter — it is the memory map:

```
guest 0x4000_0000..0x5FFF_FFFF   ─── identity map ───▶   STM32 APB1/APB2/AHB1/AHB2
```

That range is where a RISC-V platform leaves room for memory-mapped I/O,
and also exactly where the STM32 puts its peripherals. Mapping it
one-to-one means **a guest driver uses the addresses printed in the
vendor reference manual**, with no translation to reason about.

The consequence is the design's main idea:

> **Peripheral drivers live in the guest, not in the emulator.**

The emulator contains no GPIO driver, no UART driver, no SPI driver. It
forwards loads and stores. Porting to a new microcontroller means writing
a clock setup, a linker script and a region table — not a new driver
stack. [`tests/guest/stm32drv.c`](tests/guest/stm32drv.c) is a working
demonstration: GPIO and USART drivers written entirely as RISC-V guest
code, driving real silicon.

Three axes, independent of each other:

| axis | what it decides | selected by |
|---|---|---|
| platform | where it runs | `EMU_PLATFORM=host\|stm32f446\|stm32f746\|stm32n6\|rp2350` |
| frontend | what it emulates | `EMU_GUEST_ARCH_RV32`, `EMU_GUEST_ARCH_G4MH`, `EMU_GUEST_ARCH_PPC`, `EMU_GUEST_ARCH_ARMV7M`, `EMU_GUEST_ARCH_ARMV8M`, `EMU_GUEST_ARCH_ARMV8M_TZ`, `EMU_GUEST_ARCH_ARMV81M`, `EMU_GUEST_ARCH_ARMV81M_TZ`, `EMU_GUEST_ARCH_ARMV6M`, `EMU_GUEST_ARCH_M68K` |
| backend | how it executes | `EMU_JIT=ON\|OFF`, `--jit` on the host runner |

---

## Building

### Prerequisites

Debian or Ubuntu package names. Only the first row is required: each of
the others adds a part, and the build skips that part, saying so, when
the tool is missing.

| for | install |
|---|---|
| the host runner and its tests | `cmake`, `gcc`, `python3` |
| RV32 guest images | `gcc-riscv64-unknown-elf`, `picolibc-riscv64-unknown-elf` |
| ARMv7-M guests, and every firmware | `gcc-arm-none-eabi`, `picolibc-arm-none-eabi` |
| PowerPC guests | `gcc-powerpc64-linux-gnu`; `clang` for the FP unit's builds |
| 68000 guests | `gcc-m68k-linux-gnu`, or `scripts/fetch-m68k-tools.sh` |
| a ROM for the Ataris and the Amigas | `scripts/fetch-emutos.sh`, which wants `curl` and `unzip` |
| the 68000's single-step tests | `scripts/fetch-m68000-tests.sh`, which wants `curl`; 132 MB, unpacked |
| the Atari ST's colours by the pixel | `scripts/fetch-mpp.sh`, which wants `curl`, and the 68000's assembler |
| flashing a Nucleo board | `probe-rs` (`cargo install probe-rs-tools`); the N6 also needs STM32CubeIDE |
| flashing the RP2350 | a CMSIS-DAP probe, and Raspberry Pi's OpenOCD, which gdbtrace's `tools/build_openocd_rp.sh` builds |
| DOOM's host stage | `gcc-multilib` (it runs `gcc -m32`) |
| a window for DOOM, Quake, the Ataris and the Amigas | `libsdl3-dev`; without it a run has no window, and `--fb-dump` writes the last frame |
| Linux | `gcc-riscv64-linux-gnu`, `dtc`, `cpio` |
| fuzzing | `clang` |
| debugging | `gdb-multiarch` |
| G4MH guests | Renesas CC-RH ([docs/renesas/Dockerfile](docs/renesas/Dockerfile)); the committed images run without it |

The RISC-V suites fetch Sail, and `scripts/fetch-spike.sh` builds
Spike, into `build/`.

### Host — development and both test suites

```sh
cmake -B build/host -DEMU_PLATFORM=host -DCMAKE_BUILD_TYPE=Release
cmake --build build/host -j
ctest --test-dir build/host -L fast
```

**The host builds every frontend**: one `emu-host` runs an RV32, G4MH,
PowerPC, Cortex-M or 68000 guest, choosing from the image's ELF
header or `--frontend NAME` -- which ARMv6-M and ARMv8-M always need, their
ELFs being ARMv7-M ones to look at. A flat `.bin` carries no architecture and runs as
RV32 unless `--frontend` says otherwise. Turn one off by name --
`-DEMU_GUEST_ARCH_PPC=OFF`, and likewise for the others; a build
directory configured before this
keeps what its cache says, so start one fresh. Firmware builds RV32
alone unless told otherwise. Each frontend has its own page under
[docs/frontend/](docs/frontend/).

### Firmware — Nucleo-F746ZG, Nucleo-F446RE, Nucleo-N657X0-Q, RP2350-Zero

```sh
cmake -B build/f746 -DEMU_PLATFORM=stm32f746 \
      -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake \
      -DRV32_GUEST=isatest
cmake --build build/f746 --target flash        # probe-rs over ST-LINK
```

`EMU_PLATFORM` picks the CPU, the FPU and the vendor pack:
`stm32f746`, `stm32f446`, `stm32n6` or `rp2350`, each with the same two
commands.
The build type is left at its default, RelWithDebInfo (`-O2`), which is
what every board figure was measured with. **The N6 refuses Release**:
at `-O3` GCC 15's MVE vectoriser emits loads the assembler rejects, and
the image would not fit the 207 KB its boot ROM loads anyway.

- **More than one probe attached:** name the board's with
  `-DEMU_PROBE=VID:PID:serial` (`probe-rs list`). Without it the flash
  target waits for an interactive choice it can never get.
- **The N6** has no internal flash: `flash` loads the image into RAM
  through ST-LINK_gdbserver from STM32CubeIDE, found at configure time,
  and starts it on the core. Jumper JP2 (BOOT1) at 2-3, development boot
  -- see [docs/stm32n6/](docs/stm32n6/README.md).
- **The RP2350** (Waveshare's RP2350-Zero) has no debugger and no serial
  port of its own: a CMSIS-DAP probe is wired to its SWD pads, `flash`
  goes through Raspberry Pi's OpenOCD, which
  [GdbTrace](https://github.com/lfazio/gdbtrace) builds, and the console
  is memory the probe reads. `scripts/board-run.py BUILD SECONDS` flashes
  it and prints what it says -- see [docs/rp2350/](docs/rp2350/README.md).

Console of the Nucleos: the ST-LINK virtual COM port at **921600 8N1** -- USART3 on the
F746ZG (a Nucleo-144 wires the VCP to PD8/PD9), USART2 on the F446RE,
USART1 on the N6. Open it by id, not by number: with two boards
attached the `ttyACM` numbers swap when a probe re-enumerates.

```sh
picocom -b 921600 /dev/serial/by-id/usb-STMicroelectronics_*-if0[12]
```

On the F746 the network is **on by default**, so that port carries IP
rather than text once the banner is out: the console becomes telnet, gdb
listens on 1234 and guest images go up by TFTP, all over PPP on the same
wire (SLIP with `-DEMU_NET_LINK=slip`). With `-DEMU_NET_LINK=eth` they
go over the board's own RJ45 instead, with `usb` over its own USB connector, where
the PC finds a network card, and that port stays a console. See
[docs/network.md](docs/network.md); build `-DEMU_NET=OFF` for a plain
serial console, which is what the board figures in
[docs/jit/tuning.md](docs/jit/tuning.md) were measured with.

```sh
./scripts/ppp-up.sh              # after the board says "net ... on this port"
telnet 192.168.7.2
```

The `flash` targets pass `--connect-under-reset` always, because this
firmware never idles and a plain attach races it. **A failed flash leaves
the previous firmware running**, which reports a plausible result for a
change that was never loaded — read the flash log before believing a
board result.

### Options

`-DRV32_GUEST=` selects the embedded guest image by the name of its
`.bin` under `tests/guest`: `isatest` (the default), `hello`, `bench`,
`coremark`, `dhrystone`, `whetstone`, `fptest`, `crypto`, `atomics`,
`mmiobench`, `stm32drv`, `irqtest`, `cmsistest`, `sv32bench-bare`,
`sv32bench-paged`, `remap`; `fbtest` and `virtiotest` want devices the host has
and the boards do not. A PowerPC firmware takes `-DPPC_GUEST=` instead
(`alu`, `sys`, `mmu`, `coremark`, `crypto`, `dhrystone`, `whetstone`,
`intc`, `swt`, `smp` ...: the `ppc-*.img` names).

| Option | Default | Effect |
|---|---|---|
| `EMU_JIT` | `ON`; `OFF` on an F446 with G4MH | The JIT. `OFF` is smaller, and is how a suspected JIT bug is isolated. |
| `EMU_JIT_CODE_BYTES` | per board | Code cache, on a microcontroller: on the F746 64 KB, or 96 KB with PowerPC or ARMv7-M compiled in (and 64 again with G4MH); 128 on the N6; 32 on the F446. **The dominant performance term, and a threshold rather than a dial**: below a guest's translated working set the JIT is *slower* than the interpreter -- see [docs/jit/tuning.md](docs/jit/tuning.md). A host has 64 MB. |
| `EMU_JIT_BLOCKS` | 256 | Blocks a microcontroller's JIT keeps track of, a power of two, 76 bytes of RAM each; 512 with ARMv6-M compiled in and a buffer over 64 KB ([tuning.md](docs/jit/tuning.md#framework-table-sizes)) |
| `EMU_JIT_LOOP_CAP` | `128` | Guest instructions per block entry: an interrupt-latency knob, not a throughput one. |
| `EMU_NET` | `ON` on the F746, `OFF` elsewhere | lwIP over PPP (or SLIP, `EMU_NET_LINK`) on the console UART: telnet, gdb and TFTP. **The UART stops being a console** -- `OFF` gets it back, and `EMU_NET_LINK=eth`, the board's own Ethernet (the N6's default link), and `usb`, a network card on its own USB connector, never take it. |
| `EMU_VIRTIO` | `ON` on the host, `OFF` elsewhere | virtio-mmio devices. On the F746 and the N6, a network card for the guest on the emulator's own link, `EMU_NET_LINK=eth` or `usb`, and the controller of a USB device where the link is not USB; for 5.5 to 14 KB of ROM and 15 to 20 KB of RAM ([docs/virtio.md](docs/virtio.md)) |
| `EMU_ENABLE_TRACE` | `OFF` | Per-instruction trace hook. Slow, and the fastest way to find where execution diverges. |
| `RV32_EXT_PMP` / `RV32_EXT_SDTRIG` | `ON` | Each costs a little even unused; `OFF` removes it. |
| `RV32_EXT_ZK` | `ON` | The scalar cryptography, Zkn and Zks ([docs/frontend/rv32.md](docs/frontend/rv32.md#scalar-cryptography-zkn-and-zks)); needs Zbb and Zbc. Under the JIT on x86-64, AES-NI and PCLMULQDQ where the CPU has them (`EMU_HOST_CRYPTO=0` declines them). |
| `RV32_EXT_ZKR` | `ON`, `OFF` on the F446 | Zkr, the `seed` CSR ([docs/frontend/rv32.md](docs/frontend/rv32.md#zkr-the-entropy-source)): its bits are the host's RDSEED, or `getrandom(2)` where the CPU has none or `EMU_HOST_RDSEED=0` says so, and the F746's and N6's RNG through the HAL. The F446 has no RNG. |
| `RV32_EXT_ZVE32X`, `_ZVE32F`, `_ZVE64X`, `_ZVE64D`, `RV32_EXT_V` | `OFF` | The vector unit, VLEN 128, each step over the ones before it: 32-bit integers, single precision, 64-bit integers, doubles, and the whole of V ([docs/frontend/rv32-vector.md](docs/frontend/rv32-vector.md)). |
| `EMU_NATIVE_COREMARK` | `OFF` | Run CoreMark natively on the ARM instead of the emulator, for the baseline. |
| `EMU_SDL` | `OFF` | Show the guest framebuffer in an SDL3 window, and feed the keyboard and mouse devices from it. Needs `sdl3` via pkg-config; off by default so a host without it still builds. |
| `EMU_SDL_SCALE` | auto | Window scale, stepped down until the window fits a conventional screen -- 3x suits 320x200 and 1x suits the 1024x768 default. Set it to override either way. |
| `EMU_DOOM` | `OFF` | Fetch and build DOOM as a guest. The fetch is large -- the WAD is compiled in as a C array -- so a checkout that does not ask for it does not pay. |
| `EMU_GUEST_RAM_KIB` | `48`; `32` on the F446 | Guest RAM region the images are linked against, so a guest whose `.data` and `.bss` do not fit fails to link. A ceiling, not a guest's need: a board gives the guest what its firmware leaves (33.7 KiB on the F446), and `start.S` checks the guest fits that, printing a line and exiting with status 224 if not. DOOM needs `8192`; below that its rv32 image is skipped with a message naming this flag. |
| `EMU_FUZZ` | `OFF` | libFuzzer targets in `tests/fuzz`, with the whole tree under ASan and UBSan. Needs clang and the host platform, and a build directory of its own: `scripts/fuzz.sh` makes one. See [docs/fuzzing.md](docs/fuzzing.md). |
| `EMU_SPIKE` | `build/spike` | With `EMU_FUZZ`: where `scripts/fetch-spike.sh` installed Spike, for `fuzz-rv32-spike` and `fuzz-rv32-vm-spike`. Neither is built without it. |
| `RV_GUEST_MARCH` | see below | Guest ISA. A **cache variable**, so pass it explicitly when changing it. |

Guest images are built
`rv32imafc_zicsr_zifencei_zicbom_zicboz_zba_zbb_zbc_zbs_zacas`. `Zcb` is
supported by the emulator but deliberately absent there — compressed
guest code is *slower* to interpret, not faster. So are Zicond, Zihpm,
Zalasr, Zawrs and the two hint extensions, which the core implements and
no guest but the self-test uses -- the scalar crypto, Zkn and Zks, among
them: the march decides what the compiler
emits for *every* guest, and every published retired count with it. See
[docs/frontend/rv32.md](docs/frontend/rv32.md).

**`EMU_JIT_CODE_BYTES`, `RV_GUEST_MARCH` and `COREMARK_ITERATIONS` are
cache variables and silently outlive the build directory they were set
in.** Check `CMakeCache.txt` before quoting any measurement;
`scripts/report-figures.sh` prints them beside the numbers.

### Vendor driver pack

The firmware uses ST's own code wherever it exists — CMSIS-Core, ST's CMSIS
device layer (register definitions, `startup_stm32f446xx.s`,
`system_stm32f4xx.c`) and the STM32Cube HAL for clock, GPIO and USART bring-up.
Nothing reimplements a peripheral the vendor already supports.

These are fetched at configure time from ST's modular repositories, and
lwIP from its own when the network is on (the F746's default), tinyusb when it
goes over USB. To build
offline, point at a directory of local checkouts named `cmsis_core`,
`cmsis_device_<family>` and `stm32<family>xx_hal_driver` -- `f4`, `f7`
or `n6`; the names are this build's, underscored, even where ST's N6
repositories use hyphens -- `lwip` and `tinyusb`:

```sh
cmake -B build/f746 ... -DSTM32CUBE_LOCAL_DIR=/path/to/checkouts
```

---

## Running

```sh
./build/host/emu-host build/host/guest/isatest.bin
./build/host/emu-host --jit --quiet build/host/guest/isatest.bin
./build/host/emu-host --frontend g4mh --load 0x80000000 tests/guest/g4mh/guest.bin
./build/host/emu-host --jit build/host/guest/ppc-coremark.elf
```

`emu-host` picks a frontend from `--frontend`, else from the image's ELF
`e_machine`, else the first compiled in. A flat binary says nothing about
its architecture, so it gets the default -- nor about its address: the
G4MH guests are linked for 0x80000000, and loaded anywhere else they run
without printing. `--jit` selects the translating
backend for any frontend; without it, the interpreter.

Read the report at the end of a run before believing it. It says how
many instructions were translated, how many were interpreted, and how
many translation attempts were declined or overflowed — and a backend
that declines everything passes every test while proving nothing.

Useful flags: `--dump` (register file on exit), `--max-insn N`,
`--trace-skip`/`--trace-count` (with `-DEMU_ENABLE_TRACE=ON`), `--gdb`
(RSP stub on :1234, waits for a client), `--fb-dump FILE` (the last
frame a guest presented, as a PPM at exit -- the picture from a run
with no window), `--swo PORT|FILE` (an ARMv7-M guest's trace pin, for a
debugger that reads a board's, GdbTrace for one: docs/trace.md) and
`--trace-port PORT|FILE` (its parallel trace port),
`--pins-udp HOST:PORT` (what a G4MH guest puts on its
part's port pins, a datagram a change: docs/network.md), `--nmi-at N` (assert the NMI pin once N instructions
have retired: G4MH's FENMI, ARMv7-M's NMI; a frontend without the pin
says so). On the F746, `-DEMU_NMI_BUTTON=ON` makes the user button the
pin, and `-DEMU_WFI_CHECK=ON` times a WFI from inside the firmware on
its first park, as `scripts/check-wfi-attach.sh` asks
(docs/stm32f446/README.md).

### Games

DOOM runs as a guest on three frontends. It is **fetched, never
vendored**: DOOM is GPL-2.0 and this tree is Apache-2.0, so nothing of
it lives here and `tests/guest/doom.cmake` is a recipe rather than a
copy. The platform layer it needs lives in the DOOM port beside the
video driver, for the same reason.

**One script per frontend.** For RV32 it fetches the port, runs the
host stage that bakes its tables and shrinks the WAD (`gcc -m32`, so
gcc-multilib), builds the image and the runner, and prints the command
to run them:

```sh
# RISC-V
scripts/rv32-build-doom.sh              # or: <doom-src-dir> [out.bin]
./build/doom/emu-host --jit --ram 0x2000000 --timer-hz 6 \
                      build/doom/guest/doom.bin

# RH850 G4MH -- needs Renesas CC-RH, the only compiler that emits G4MH
cmake --build build/doom --target guest-doom-g4mh
./build/doom/emu-host --frontend g4mh --load 0x80000000 --ram 0x4000000 \
                      --jit --timer-hz 6 build/doom/guest/doom-g4mh.bin

# NXP e200z7 -- Debian's powerpc64 cross compiler, and a runtime built once
scripts/ppc-build-runtime.sh                  # picolibc + compiler-rt
scripts/ppc-build-doom.sh build/doom/doom-src
./build/doom/emu-host --jit --ram 0x2000000 --timer-hz 6 \
                      build/guest/doom-ppc.elf
```

The PowerPC runtime is two libraries this tree fetches and builds but
never vendors, and neither is GPL: picolibc (BSD) and LLVM
compiler-rt's builtins (Apache-2.0 with the LLVM exception), standing
in for the 32-bit `libgcc` the cross compiler does not ship. Where clang
can target the core's FPU it also builds picolibc a second time for it,
in `build/ppc-runtime/efpu2/`; and once the runtime is there, a
configure builds `ppc-dhrystone` and `ppc-whetstone` too.

`--timer-hz` is the dial worth knowing. The guest renders a few frames a
second while `mtime` and the LTSC run at wall-clock, so DOOM advances
many world-tics per drawn frame and plays absurdly fast; dividing its
clock trades simulated time for playability.

The RV32 build is `tests/guest/doom.cmake` underneath, with `EMU_DOOM=ON`
and `EMU_GUEST_RAM_KIB=8192`; `DOOM_BUILD` picks the directory, and an
existing checkout can be passed instead of fetching. The G4MH and
PowerPC builds use the source the RV32 one fetched, `build/doom/doom-src`.

**Status.** All three run it: start-up, level load and rendering,
with the framebuffer's own frame counter agreeing with the guest's.
PowerPC is the first big-endian target the port has had; what that
took is in [docs/games.md](docs/games.md#doom-on-powerpc).

Getting G4MH there needed four fixes in the *generation* stage rather
than the emulator, and all four were invisible on x86 -- the baked
texture arrays were two bytes short of what the struct's padding
requires, the shrunken WAD renumbered lumps that the baked tables index
by number, packed them at odd offsets that a target trapping on
misaligned access cannot read, and stripped 99 of the 138 sprites
`R_InitSpriteDefs` insists on. A second frontend is what found them.

Quake runs the same way, with the game data supplied rather than
fetched: id Software made the shareware `pak0.pak` freely
redistributable and it is still not this repository's to ship.

```sh
scripts/rv32-build-quake.sh - /path/to/pak0.pak   # `-`: fetch the port
./build/quake/emu-host --jit --ram 0x4000000 build/quake/guest/quake.bin
```

That is `tests/guest/quake.cmake` with `EMU_QUAKE=ON`, `QUAKE_PAK`,
`EMU_GUEST_ROM_MIB=32` and `EMU_GUEST_RAM_KIB=32768`, the same arguments
as the other two frontends' scripts; `QUAKE_BUILD` picks the directory.

The scripts check that the file is a PAK -- the shareware one is
18,689,235 bytes and begins with `PACK` -- because a download that saved
a web page instead builds, links and runs, and Quake stops at "is not a
packfile" without drawing a frame, so no window opens.

Neither size is optional. The PAK is 18.7 MiB and lands in `.rodata`,
so the default 16 MiB flash window cannot hold the image; and Quake's
heap is a 16 MiB static array, so `.bss` comes to about 17.5 MiB. The
build checks both and skips with a message naming the flag, rather than
failing at the link on `region overflowed`.

All three frontends run it, at 800x600:

```sh
# RH850 G4MH -- needs Renesas CC-RH
scripts/g4mh-build-quake.sh <quake-src> /path/to/pak0.pak
./build/quake/emu-host --frontend g4mh --load 0x80000000 --ram 0x4000000 \
                       --jit build/quake-g4mh.bin

# NXP e200z7 -- clang for the core's FPU, and the runtime DOOM uses
scripts/ppc-build-runtime.sh
scripts/ppc-build-quake.sh <quake-src> /path/to/pak0.pak
./build/quake/emu-host --jit --ram 0x4000000 build/guest/quake-ppc.elf
```

The PowerPC build is clang's by default, because the e200z7's FPU is
EFPU2 and GCC no longer emits it: built soft-float, 63% of what Quake
executed was compiler-rt's float routines. `PPC_FPU=soft` builds with
GCC anyway ([docs/games.md](docs/games.md#quake-on-powerpc)).

**Status.** rv32 plays: 339 files from the PAK, console, surface cache,
`demo1.dem` loaded and running, frames the framebuffer counts, no trap
across four billion instructions. G4MH reaches the same point -- it
initialises, loads the demo and names the level -- and its build takes
the PAK in through the linker rather than the compiler, because 18.7 MB
as a C array is 93 MB of source and CC-RH runs out of memory on it.
PowerPC plays the demo through the Necropolis at 14.5 frames a second
on the x86-64 JIT, against RV32's 17.3.

There is no sound on any of them: the port's audio path is a syscall
belonging to another board, and this one has no audio device.

### Linux

Linux 6.12 boots on the RV32 frontend, through OpenSBI, with Sv32
paging and userspace in U-mode. Neither is fetched by the build: the
first command clones OpenSBI and boots it alone, the second the kernel,
once.

```sh
./scripts/run-opensbi.sh                         # OpenSBI, into build/opensbi
git clone --depth 1 --branch v6.12 https://github.com/torvalds/linux.git build/linux/linux
```

Then two targets, because there are two different guests behind the
same kernel:

```sh
cmake --build build/host --target linux         # built-in initramfs
cmake --build build/host --target linux-shell   # a root filesystem, to a prompt
```

`linux` runs a static `-nostdlib` init that prints and exits. It is
self-contained -- no root filesystem to supply -- and it is what
exercises Sv32 and the U-mode boundary.

`linux-shell` boots a real root filesystem on virtio-blk to a login
prompt you can type at (`root`, no password). Point it at one first;
this build cannot produce a root filesystem and does not try:

```sh
cmake -B build/host -DEMU_LINUX_ROOTFS=/path/to/core-image-minimal.ext4
```

A Yocto `core-image-minimal` for `MACHINE=qemuriscv32` (poky
**scarthgap**) is what this was tested against. Yocto's *own* kernel is
6.6 and does not work here -- the APLIC driver landed in 6.10 -- so it
is Yocto's root filesystem on the 6.12 kernel `scripts/run-linux.sh`
builds, and that pairing is the one that reaches a shell.

Both targets go through [`scripts/run-linux.sh`](scripts/run-linux.sh),
which builds init, the kernel and OpenSBI before it runs anything;
`LINUX_SRC`, `LINUX_BOOTARGS`, `LINUX_DISK`, `LINUX_MAXINSN`,
`LINUX_JIT` and `LINUX_ZBB` override the pieces, `LINUX_CPUS=4` gives the
machine as many processors, and `LINUX_EMU_ARGS` is
more options for the runner. Ctrl-C ends the emulator; it does not reach
the guest.

In a build with `-DEMU_SDL=ON` the machine has a screen, a keyboard and a
mouse, and the kernel's console is in a window as well as in the terminal
([docs/linux.md](docs/linux.md#the-display)). `LINUX_DISPLAY=1` or `0`
says so to the script by hand.

**On an Amiga 4000**, too, with a 68040 and no Kickstart
([docs/linux.md](docs/linux.md#linux-on-the-m68k)); it wants
`gcc-m68k-linux-gnu`, or `scripts/fetch-m68k-tools.sh`:

```sh
cmake --build build/host --target linux-m68k
```

On RV32, expect under a minute: **44 s to the login prompt**, translated, on
an x86-64 host. It was 109 s, then 64 as other work landed; the data
and fetch tables below M-mode and a 64 MB code buffer took it here
([docs/linux.md](docs/linux.md#benchmarks)).

It used to be over fifteen minutes, and this paragraph used to call the
udev stall "an open question, not a speed problem, and no amount of
translator work will move it". It was three problems, two of them the
translator's: the JIT flushed its whole cache every time Linux turned
the FP unit off and on around a trap; its block table filled at 8192
blocks while the code buffer was a fifth used; and virtio-blk never
answered the GET_ID request udev sends to read the disk's serial. The
first two are fixed in the JIT and the third in
`src/emu/virtio/virtio_tinyemu.c`; the measurements are in
[docs/linux.md](docs/linux.md#the-udev-stall).

`LINUX_JIT=0` interprets instead of translating, which is what to do
when a boot misbehaves and the question is whether the translator is
why.

The machine those targets describe can also be driven by hand:

```sh
dtc -I dts -O dtb -o rv32-emu.dtb boot/rv32-emu.dts
./build/host/emu-host --supervisor --dtb rv32-emu.dtb \
                      --virtio-input --9p share:/path/to/dir <image>
```

| flag | what it does |
|---|---|
| `--supervisor` | delivers external interrupts to S-mode, where an OS under OpenSBI runs. Without it every register reads correctly and the interrupt arrives where nothing is listening. |
| `--virtio-input` | a virtio keyboard and mouse, for a driver to bind to. The simple polled devices stay; both see the same events. |
| `--usb PORT[:full]` | a USB device's controller, for a guest that is the device; the PC is at the other end of USB/IP on this port of localhost ([docs/virtio.md](docs/virtio.md#the-usb-device)) |
| `--9p [TAG:]DIR` | a host directory as a filesystem: `mount -t 9p -o trans=virtio,version=9p2000.L TAG /mnt` |

Devices land at `0x1000_1000` upwards, `0x1000` apart, on interrupts
from 1, **in the order the options ask for them**. The device tree has
to agree and nothing checks that it does -- they are two descriptions
of one machine, and disagreeing is silent.

The virtio devices themselves are TinyEMU's, vendored under
[third_party/tinyemu/](third_party/tinyemu/README.md) with three patches;
the porting layer is four functions. The USB device's controller is ours.

### The G4MH toolchain

CC-RH is the only compiler that emits G4MH and a checkout cannot assume
it. Three scripts build guests with it, and all take the shared start-up in
`tests/guest/g4mh/crt0.asm` -- a vector table, `gp`/`ep`, zeroed `.bss`
and `PSW.CU0`, every line of which is there because something failed
without it:

```sh
scripts/g4mh-build-guest.sh tests/guest/g4mh/barrier3.c   # one C guest
scripts/g4mh-build-doom.sh  <doom-src> [out.bin]          # what the target runs
scripts/g4mh-build-coremark.sh build/<dir>/coremark-src   # the benchmark, x40
scripts/g4mh-check-encodings.sh                           # assemble, print fields
```

`g4mh-check-encodings.sh` is the second encoder, and **the only thing
here that can say a hand-written opcode constant is wrong**. Run it
before writing one.

`g4mh-sweep` is the other direction -- what the frontend cannot *name*,
counted over a real image and ordered by how often it occurs:

```sh
cmake --build build/doom --target g4mh-sweep
./build/doom/g4mh-sweep build/doom/guest/doom-g4mh.bin 0x80000000
```

Read the slots and not the total: a flat image is code and data
together, so a real gap recurs at one sub-opcode and noise is scattered
singletons. And a `.short` is a *candidate*, not a defect -- confirm it
by executing the encoding, because this disassembler has printed
`.short` for instructions the interpreter handles correctly. The
reverse error is the dangerous one and the sweep cannot see it: a slot
it names can still be decoded wrongly.

### Watching it run

```
  guest  310.4  host 5408.2  ratio 17.42  cyc 2483.5  c/g  8.00  br  878.0  miss 10.29 M/s | jit 3572 blk 3572 built  2917 KiB 14,749,991 exec
```

A performance line on stderr, rewritten in place twice a second, and a
whole-run average at exit. Shown automatically on a terminal, and with
`--rate` when output is redirected -- no special build, and no pty
trick.

`ratio` is host instructions per guest instruction, which is what a
translation change moves; `c/g` is the same in cycles. After the bar:
blocks resident in the JIT, translations so far, the code they occupy,
and block entries so far. The host columns
come from `perf_event_open` and need `kernel.perf_event_paranoid` at 2
or lower; anything derived from a counter that is not there shows a
dash rather than a number, because zero is a measurement and "the host
executed nothing" cannot be true.

Figures and what they have already disproved are in
[docs/performance.md](docs/performance.md).

### Validation

```sh
./scripts/run-arch-test.sh      # official riscv-arch-test, 659/659
./scripts/run-arch-test.sh --misaligned  # the default build: 672/672
./scripts/run-riscv-tests.sh    # Berkeley suite, 77/77
./scripts/fetch-spike.sh && ./scripts/run-probe.py tests/arch-test/probes/zalasr.S
                                # a probe against Sail and Spike, where no suite exists
./scripts/build-matrix.sh --test # every configuration that should build, and its ctest
./scripts/report-figures.sh     # every quoted figure, regenerated
./scripts/check-doc-flags.sh    # every build flag named in the docs exists
./scripts/t2-check-encodings.sh # Thumb-2 emitters against arm-none-eabi-as
./scripts/callgrind-ab.sh OLD NEW  # host instructions of two runners, guest by guest;
                                # build both -DEMU_LTO_PARTITION=one
EMU_PROBE=<probe> ./scripts/board-measure.sh NAME 90 -DRV32_GUEST=coremark
                                # one firmware built, flashed and run: one line of figures
```

Both RISC-V suites also run against translated code:
`EMU_EXTRA_ARGS=--jit` for the first, and `EMU_HOST` naming a wrapper
that adds `--jit` for the second.

The other frontends have no reference model, so each is held against
something that is not this code. G4MH: Renesas' own assembler as a
second encoder, and compiled guests. ARMv7-M: **a real Cortex-M7** — the
same programs run on the Nucleo-F746ZG and on the emulator
(`tests/armv7m-diff/`), and ARMv8-M against an RP2350's Cortex-M33 with
them. PowerPC: binutils for every encoding, a Python
model on unbounded integers, and exact rational arithmetic for the FP
unit (`tests/ppc-check/`), all three in `ctest`.

**Run both suites.** They cover different things, and a regression that
only the Berkeley suite catches will sit unnoticed if only arch-test is
run — which is exactly what happened to `rv32mi/csr` when F was added.
It runs the other way too: four `ExceptionsSv` tests failed for six days
while riscv-tests stayed at 77/77, because its guests never make a
misaligned access.

`run-arch-test.sh` **builds its own runner**, into `build/arch-test-host`
and with `-DRV32_MISALIGNED=OFF`. That is not a spare copy: the suite
validates the core against `tests/arch-test/*/{*.yaml,sail.json}`, which
declare that this core reports misaligned accesses rather than splitting
them, and the emulator's own default is the opposite because picolibc
needs it. `--misaligned` runs the other build, into
`build/arch-test-host-misaligned`, against a description *derived* from
that one by `tests/arch-test/derive-misaligned.py` -- the two differ in
one property, so one is generated from the other rather than kept by
hand. Set `EMU_HOST` to test a binary built elsewhere, and match the
config yourself if you do.

### Debugging

```sh
cmake --build build/f746 --target gdbserver   # OpenOCD on :3333
gdb-multiarch build/f746/src/platform/stm32f746/emu-stm32f746.elf \
  -ex 'target extended-remote :3333'
```

Or under [GdbTrace](https://github.com/lfazio/gdbtrace), a Cortex-M
debugger with trace, on gdb -- the submodule at `tools/gdbtrace`
(`git submodule update --init --recursive tools/gdbtrace`; the scripts
make its virtualenv on first use): run-control, the
STM32F746's peripherals decoded from ST's SVD (STM32CubeIDE's, found
where it installs), FreeRTOS's tasks, and memory read while the
firmware runs. It configures and builds `build/f746` if needed -- and
rebuilds it anyway, so what it programs is this tree's -- then programs
and verifies the ELF, attaching under reset, and stops at the reset
vector; after a rebuild, Ctrl+R in the window programs it again.
`EMU_PROBE` picks the board's ST-LINK, and gdbtrace's options follow:

```sh
scripts/gdbtrace-f746.sh                  # program, verify, debug
scripts/gdbtrace-f746.sh --no-load        # attach to what is running
scripts/gdbtrace-f746.sh --batch --go     # a flasher: program, verify, run, quit
```

`scripts/gdbtrace-rp2350.sh` is the same for the RP2350, its console in
GdbTrace's Terminal view.

Its MCP server, for an agent debugging the firmware: `scripts/gdbtrace-mcp.sh`
runs it from the submodule, rooted at this tree, so the paths its tools
take are this tree's (`claude mcp add gdbtrace -e STLINK_SERIAL=<serial> --
scripts/gdbtrace-mcp.sh`; `--check` reports the environment).

That debugs the *emulator*. To debug the **guest**, use the built-in RSP
stub: `emu-host --gdb`, then `target remote :1234`. It serves all four
frontends, and `scripts/gdb-check.sh` attaches a real gdb to each. Two
connections, two different programs -- [docs/gdb.md](docs/gdb.md) has
the rest, including the three RSP mistakes that fail by hanging rather
than erroring.

The host `gdb` on Debian is x86-only; use `gdb-multiarch`, or
`probe-rs gdb`.

- `emu-host --dump` prints the full guest register file on exit.
- A `HardFault` on the ARM side usually means the passthrough window let
  a guest access reach an address the ARM bus rejects — the region table
  is where to look. An unimplemented address in that window makes the AHB
  signal an error, which kills the *emulator*, not the guest.

---

## Repository layout

```
include/emu/      the frontend contract, and the ISA-agnostic runtime's API
include/<isa>/    one frontend's headers: rv32, g4mh, ppc, armv7m, m68k
src/emu/          bus, passthrough, console, ELF loader, gdb stub, registry;
                  the IR, the JIT framework and the glue between them
src/backend/      IR -> host code: thumb2/, x86_64/; common/, the IR interpreter
src/frontend/
  rv32/           hart, CSRs, PMP, Sv32, decoder, interpreter, translator,
                  CLINT, APLIC; softfloat/, Berkeley SoftFloat, which every
                  frontend's FP unit uses
  g4mh/           core, decoder, interpreter, translator, MPU, INTC, timers
  ppc/            core, decoder, disassembler, interpreter, translator,
                  the embedded FP unit, the MMU
  armv7m/         core, decoder, disassembler, interpreter, translator,
                  exceptions, NVIC; ARMv6-M's (armv6m.c), ARMv8-M's (armv8m_exc.c),
                  TrustZone's (armv8m_tz*.c) and ARMv8.1-M's, with MVE
                  (armv81m*.c)
  m68k/           core, decoder, disassembler, interpreter, translator,
                  MC68901
    st/           the Atari ST, TT and Falcon round it, each a frontend
    amiga/        the Commodore Amigas, one frontend
src/platform/
  common/         the session and run loop every platform shares
  host/           native runner (frontend-neutral)
  mcu/            what every microcontroller shares
  stm32/          and what the STM32s do
  stm32f446/ stm32f746/ stm32n6/ rp2350/   firmware: clocks, linker scripts,
                  vendor glue
src/net/          lwIP over SLIP, PPP, Ethernet or USB: telnet, gdb, TFTP
tests/
  unit/           host unit tests, per layer and per frontend
  guest/          programs that run inside the emulator
  arch-test/      DUT description for the official RISC-V suite
  armv7m-diff/    one program, on a Cortex-M7 and on the emulator
  ppc-check/      the PowerPC decoder, semantics and FP unit, each against
                  something that is not this code
scripts/          validation runners, the build matrix, encoder checks
docs/<vendor>/    reference documentation
```

Guest images (`tests/guest/`):

| Image | Purpose |
|---|---|
| `isatest` | RV32 self-test, including traps and CBO |
| `hello`   | smallest useful guest; confirms the console path |
| `bench`   | compute-bound workload for throughput measurement |
| `stm32drv`| GPIO and USART2 drivers written as guest code |
| `rp2350drv`| the RP2350's timer, GPIO, SHA-256, PIO, UART and I2C driven by guest code, and a hundred of its interrupts through the APLIC |
| `irqtest` | a real peripheral interrupt taken by guest code |
| `cmsistest`| the same interrupt through the CMSIS-Core shim |
| `fptest`  | floating point, and deliberately no PMP |
| `mmiobench`| driver-shaped workload for the passthrough window |
| `coremark`| CoreMark, fetched from upstream and built for RV32 |
| `dhrystone`| netlib's Dhrystone 2.1. Its clock is the CLINT's, which is the wall clock on the host and on the board, so its figure is this emulator's throughput and moves with the machine's load — see [docs/performance.md](docs/performance.md#dhrystone-and-whetstone-and-which-clock-they-read) |
| `whetstone`| Whetstone 1.2, single precision — the floating-point counterpart. Same clock, and its rate depends on `WHET_LOOPS`. `whetstone-digest` is the same at LOOP 10 with upstream's per-module reports, which ctest holds equal to the e200z7's |
| `atomics` | the A extension, LR/SC and the AMOs |
| `crypto`  | TinyCrypt AES-128 and SHA-256 against their published vectors — a real library, checked against FIPS rather than against itself |
| `fbtest`  | the framebuffer device |
| `virtiotest`| drives a virtio queue to completion and waits for the interrupt; needs `--virtio-console`, `--disk` or `--net` |
| `vnet` | a station on a network over virtio-net, for `scripts/vnet-check.py`; needs `--net link`, or a board |
| `vusb` | a serial port on a USB cable over the emulator's USB device, for `scripts/vusb-check.py`; needs `--usb`, or a board |
| `sv32bench-bare` / `sv32bench-paged` | one source built twice, differing in one `-D`: the same kernel in M-mode under Bare and in S-mode under Sv32 with PMP armed. What the inlined memory path is worth, and the only coverage of a *translated* block below M-mode |
| `smp`, `smp-long` | two to four harts, for `--cores N`: reservations, the AMOs, fences, code that one writes and another runs, an address that is another function on each |
| `smpwork` | the same work for as many harts as there are: what a second core is worth |
| `remap` | another physical page of code behind an address that a block is linked to, and `SFENCE.VMA` for that address alone: the page's blocks retired one at a time, and on the F746 the cache maintenance of it (`scripts/check-icache-sync.sh`) |

ARMv7-M guests are separate, in `tests/guest/armv7m/`, because they are
built with the ARM toolchain rather than the RISC-V one and run on the
`armv7m` frontend:

| Image | Purpose |
|---|---|
| `hello` | hand-written assembly, 16-bit encodings only; the first thing that ran |
| `alu` | compiled C; found three decode defects the assembly could not |
| `itblock` | IT, ITT, ITE, ITTTT and the in-block flag rule |
| `nvic` | SysTick, exception entry and return, PRIMASK, an external source |
| `t2exec` | **the real Thumb-2 encoder, emitting into RAM and executing it** |
| `mmiobench` | a driver's accesses to GPIOB against the same code on RAM, timed by TIM2, and the read-only holes checked before and after the JIT inlines the peripheral window; its checks are the board's |
| `coremark`, `dhrystone`, `crypto` | the shared benchmarks, timed by SysTick -- which lands an interrupt in compiled code thousands of times a run |
| `smp`, `smp-long`, `smpwork` | the second core, `--cores 2`, started as an RP2350's is: exclusives, the spinlocks, FIFO and doorbells between the two, one's code rewritten by the other; and the same work for one or two |
| `stklim` | ARMv8-M's stack limits: twelve instructions that move sp, under none, one they meet and one they break |

The same sources are built for a Cortex-M33 as `armv8m-*`, for
`--frontend armv8m`, and for a Cortex-M55 as `armv81m-*`, for `--frontend
armv81m`, with `vloops` besides: RV32's vectorised loops, for Helium. The
Cortex-M33's run on `--frontend armv8m-tz` as well, in the Secure state all
along, and `armv8m-tzone` on it alone: a Secure program with gates and a
Non-secure one that calls them, in one image; `armv8m-tzone-sram` is that again,
linked in RAM for `--part rp2350`. The Cortex-M55's do the same
on `--frontend armv81m-tz`, with `armv81m-tzone`. For a Cortex-M0+ they are
`armv6m-*`, for `--frontend armv6m`, less the four that need an
instruction or a fault register of ARMv7-M's, and
with `v6m`: what that core does otherwise.

Instruction-level conformance is not a guest: it is
`tests/armv7m-diff/run.py`, which runs generated instructions, raw
encodings and a system-level suite on the board and on the emulator and
compares them.

PowerPC guests are in `tests/guest/ppc/`, run on the `ppc` frontend, and
are loaded as ELF — the image's segment flag is what says whether it is
VLE or Book E:

| Image | Purpose |
|---|---|
| `isatest.bin` | hand-written VLE: the 16-bit forms and what only VLE has. A flat image, so it needs `--load 0x80000000` |
| `ppc-alu` | compiled C against values computed in Python: the forms a compiler reaches for unasked |
| `ppc-sys` | the system level, 184 checks with the manual's section beside each: interrupts, privilege, SPRs, reservations, timers, the FP interrupts |
| `ppc-mmu` | the MMU, 239 checks: the TLB programmed as an MPC57xx start-up does, then translation, address spaces, permissions, the TLB interrupts, per-page VLE and byte order, and the JIT's view of each |
| `ppc-smp`, `ppc-smp-vle` | the MPC5675K's second core: held until the SSCM's key sequence starts it, atomics and reservations between the two, a TLB each; and a start in VLE |
| `ppc-intc` | the MPC5675K's interrupt controller and system timer, 49 checks: a compare match through the software vector handshake and a C ISR, one priority preempting another, priority masking, the hardware vector, and a `wait` only the timer can end |
| `ppc-park` | a `wait` that nothing may end |
| `ppc-coremark`, `ppc-crypto` | the shared benchmarks, with a decrementer interrupt landing in compiled code throughout |
| `ppc-dhrystone`, `ppc-whetstone` | the other two, built where `scripts/ppc-build-runtime.sh` has been run: Dhrystone by GCC, Whetstone by clang for the FPU against the EFPU2 picolibc. Timed by the time base, which counts instructions |
| `ppc-efpu2` | the FP unit as clang uses it, 2,475 checks against an exact model |
| `ppc-coremark-tlb`, `ppc-coremark-tlbmiss` | CoreMark under a TLB the start-up programs, and under one a miss handler refills a page at a time |

---

## Documentation

| | |
|---|---|
| [docs/Architecture.md](docs/Architecture.md) | the three axes and the frontend contract |
| [docs/frontend/rv32.md](docs/frontend/rv32.md) | RV32 scope, memory map, floating point |
| [docs/frontend/g4mh.md](docs/frontend/g4mh.md) | G4MH scope, and what is *not* verified |
| [docs/frontend/ppc.md](docs/frontend/ppc.md) | e200z7 scope, the decoder, FP unit, MMU and JIT, and how each is checked without an e200 |
| [docs/frontend/armv7m.md](docs/frontend/armv7m.md) | ARMv7-M scope, the board-differential suites, the JIT |
| [docs/frontend/armv6m.md](docs/frontend/armv6m.md) | ARMv6-M: the Cortex-M0+, what holds it with no part to ask, and where its manual leaves a choice |
| [docs/frontend/armv8m.md](docs/frontend/armv8m.md) | ARMv8-M: what a Cortex-M33 does that a Cortex-M7 does not, and how it was asked |
| [docs/frontend/armv8m-tz.md](docs/frontend/armv8m-tz.md) | the same with TrustZone: the two states, the attribution unit, the gates, what an RP2350's answered in its Secure state |
| [docs/frontend/armv81m.md](docs/frontend/armv81m.md) | ARMv8.1-M: the Cortex-M55 with Helium, what an STM32N6's answered, its JIT |
| [docs/frontend/armv81m-tz.md](docs/frontend/armv81m-tz.md) | the Cortex-M55 with TrustZone: what ARMv8.1-M adds to it, and where the M55 does otherwise than the M33 |
| [docs/frontend/m68k.md](docs/frontend/m68k.md) | the 68000: scope, choices where the manuals are silent, what holds it |
| [docs/frontend/m68020.md](docs/frontend/m68020.md) | the 68020 and the 68030, its MMU, and how each is checked without one |
| [docs/frontend/m68040.md](docs/frontend/m68040.md) | the 68040: its MMU, its floating-point unit and what that leaves to software, and what the manual leaves open |
| [docs/frontend/m68881.md](docs/frontend/m68881.md) | the 68881 and 68882: the arithmetic, the interface registers, what the manual leaves open |
| [docs/frontend/atarist.md](docs/frontend/atarist.md) | the Atari ST: running it, its keys and disks, what it has, the games played |
| [docs/frontend/ataritt.md](docs/frontend/ataritt.md) | the Atari TT030: its picture, disk, clock and serial ports, and what the manual leaves open |
| [docs/frontend/atarifalcon.md](docs/frontend/atarifalcon.md) | the Atari Falcon030: its picture, sound matrix, DSP and disks, and by which document each is known |
| [docs/frontend/amiga.md](docs/frontend/amiga.md) | the Commodore Amiga, from the 1000 to the 4000: running a Kickstart, its keys and disks, what each model has, what the manuals leave open |
| [docs/frontend/dsp56001.md](docs/frontend/dsp56001.md) | the DSP56001: what it has, how it runs, what holds it |
| [docs/backend/thumb2.md](docs/backend/thumb2.md) | the ARMv7E-M emitter, and what it measures on the board |
| [docs/backend/x86_64.md](docs/backend/x86_64.md) | the x86-64 emitter, which exists for coverage |
| [docs/jit/README.md](docs/jit/README.md) | the IR pipeline, block model, FP policy |
| [docs/jit/staleness.md](docs/jit/staleness.md) | what a translated block bakes in |
| [docs/jit/tuning.md](docs/jit/tuning.md) | every knob, what it is worth, what can see it |
| [docs/jit/floating-point.md](docs/jit/floating-point.md) | host FPU or SoftFloat, and the NaN and flag rules that decide |
| [docs/validation.md](docs/validation.md) | the suites, and the bugs they caught |
| [docs/performance.md](docs/performance.md) | the measured figures |
| [docs/memory.md](docs/memory.md) | ROM, RAM and flash: who backs what, and why the platform does |
| [docs/os.md](docs/os.md) | FreeRTOS on every platform: a task per emulated core, synchronised every quantum -- in parallel on a multicore host |
| [docs/gdb.md](docs/gdb.md) | the guest stub and the emulator stub -- two connections, different programs |
| [docs/network.md](docs/network.md) | the board over IP: telnet, gdb and TFTP, and what the handover costs |
| [docs/virtio.md](docs/virtio.md) | the devices that a guest finds on the host and on a board alike |
| [docs/linux.md](docs/linux.md) | Linux: on RV32, OpenSBI, the kernel, a distribution to a login prompt, and what the JIT had to learn for it; and on an Amiga 4000 |
| [docs/games.md](docs/games.md) | DOOM and Quake as guests: the framebuffer and input, and which frontends run them |
| [docs/porting.md](docs/porting.md) | porting to another target |
| [docs/TODO.md](docs/TODO.md) | open work |
| [docs/host/](docs/host/README.md), [docs/stm32f446/](docs/stm32f446/README.md), [docs/stm32n6/](docs/stm32n6/README.md), [docs/rp2350/](docs/rp2350/README.md) | per-platform and per-platform/frontend notes |
| [BUILD.md](BUILD.md) | every build gate, and which combinations are checked |

Working notes — what has bitten, and will again — are in
[CLAUDE.md](CLAUDE.md), as rules, and in
[docs/lessons.md](docs/lessons.md) at full length.

---

## Licence

Apache-2.0. Vendor code fetched at build time keeps its own licences
(ST and Raspberry Pi: BSD-3-Clause; ARM CMSIS: Apache-2.0).
