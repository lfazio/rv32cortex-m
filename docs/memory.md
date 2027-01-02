# ROM, RAM and flash

Who owns the backing store for guest memory, and why the answer is "the
platform" rather than "the frontend".

The short version: **a frontend describes an address map; a platform
provides the memory behind it.** Flash in particular is where code is
*executed from*, so on a microcontroller it is the host part's own flash
holding the guest image — served read-only, costing no SRAM at all.
Backing an architectural flash size with `.bss` is how the G4MH frontend
came to need 3.44 MiB on a part with 320 KiB.

---

## The three kinds of region

`emu_bus` knows three, and the difference is enforced on every access:

| | added by | writable | backed by |
|---|---|---|---|
| ROM | `emu_bus_add_rom` | no — a store faults | host flash, or any const buffer |
| RAM | `emu_bus_add_ram` | yes | host SRAM |
| MMIO | `emu_bus_add_mmio` | via callbacks | a device |

A zero-length region is rejected, which matters more than it sounds:
several bugs here have been "the size was computed as zero and the region
silently did not exist".

**How a read gets there.** The bus caches the last region of each kind
it served, so most accesses are a compare and a load instead of a walk
of the table. Fetches have their own cache. RAM has one that reads and
writes share, tested inline by every `emu_bus_read` and `emu_bus_write`.
ROM has a read-only one, tested first thing in the read slow path. ROM
cannot share RAM's cache, because writes use that cache and a ROM region
in it would let an inlined store write the image.

Until October 2026 ROM had no cache at all, so every read of `.rodata`
walked the table. A comment above the RAM cache had said since the
first commit that ROM was "cached for reads only", while the code nine
lines below it cached RAM alone. Under the x86-64 JIT that walk was
38.9% of Dhrystone's host instructions and 21.9% of Whetstone's. With
the read-only cache, Dhrystone's JIT run is 8.9% fewer host instructions
and 7.8% fewer cycles on the F746. Guests that do not read their image
in a loop, such as CoreMark and `bench`, are unchanged.

The read-only cache is not tested inline, by measurement: in
`emu_bus_read` it cost ARMv7-M's interpreted CoreMark 0.85%, all of it in
the interpreter's run loop, whose code changed around the larger inline
paths. So an interpreter's read of the image still pays a call into the
slow path, and a compare there.

**Under the JIT a read of the image is a move**, once the guest has
shown it reads its image in its loops: the image window
([backend/x86_64.md](backend/x86_64.md#the-image-window),
[backend/thumb2.md](backend/thumb2.md#the-guest-ram-window)). That took
another 25.9% off Dhrystone's host instructions on x86-64, and on the
F746 Dhrystone runs at 16.41 host cycles an instruction where it ran at
31.37 before either change. ARMv7-M uses the same window.

## RV32

Laid out the way a microcontroller is: code and constants execute from
flash, writable data lives in RAM.

```
0x2000_0000  ROM   the guest image, executed in place from the host's flash
0x4000_0000  pass  the ARM's own peripherals, identity-mapped
0x8000_0000  RAM   .data, .bss and the stack: whatever SRAM the firmware
                   does not use
```

`.text` and `.rodata` are linked at `EMU_GUEST_ROM_BASE`; `.data` has its
run address in RAM and its initialiser at a load address in flash, and
the guest's own `start.S` copies it across — as any crt0 does. The
image is therefore one blob, mapped read-only wherever it already lives,
and it costs the guest no RAM however large it is: that is what lets an
architecture test needing 345 KiB run on a part with 264 KiB of guest
RAM.

**The emulator does not know where the read-only part ends, and no
longer needs to.** It used to: the guest was linked entirely in RAM, the
image was split at `__guest_ro_end`, and the firmware served one half
from flash and installed the other. That put the guest's initialisation
in the loader, and the split was lossy for half the guests — three bytes
wherever `.rodata` ended unaligned — while a comment said the build
checked it. A fragile invariant is a prompt to ask why anything depends
on it.

The host cannot prove the copy loop works, by construction: it loads the
whole blob into RAM, so `.data` is already where it runs. The board is
the test — CoreMark's CRC there would change on zeroed `.data`.

RAM comes from the linker script (`__guest_ram_start` / `__guest_ram_end`)
— whatever the firmware does not use — not from a `.bss` array. That is
the property worth copying: the size is a link-time fact about the part,
not a number compiled into the emulator. A guest is told how much it has
at reset.

Two things that have bitten here, both recorded in CLAUDE.md:

- **`build_address_space()` reads `g_img_*`, and `main()` was setting
  them afterwards.** With them zero the ROM region is zero-length,
  `emu_bus_add` rejects it, and the firmware halts before its first guest
  instruction. Moving a value from link time to run time moves every
  reader of it into an ordering that nothing checks.
- **Rebuilding the bus drops the frontend's devices.** `start_guest()`
  begins with `emu_bus_init()`, which clears the region table, so the
  frontend's `add_shared_devices` / `add_core_devices` have to run again
  every time.

## PowerPC

One flat image at `0x8000_0000`, in RAM — the 64 KiB-aligned address
IVPR needs, with the vectors first. It is loaded as an **ELF**, on the
host and in the firmware alike, because which instruction encoding it is
in is a flag on its segment ([frontend/ppc.md](frontend/ppc.md)); `.bss`
is not in the file and `crt0.S` zeroes it.

The stack is the loader's to give: `r1` arrives pointing at the top of
RAM. The guests' link script used to name that address, which is right
on one machine — a megabyte on the host, a fifth of that on the F746 —
and the first `stwu` landed outside RAM on the other.

Unlike RV32, the image occupies guest RAM here. Linking it for
execute-in-place from the host's flash is the obvious next step and has
not been done.

## G4MH

The U2B6's map is much larger than any part this runs on:

| region | on the part | backed here | how |
|---|---|---|---|
| code flash `0x0000_0000` | 3 MiB | **nothing** | the platform supplies it |
| cluster RAM `0xFE00_0000` | 384 KiB | `G4MH_CRAM_KIB`, default 128 on a host and 32 on a board | `.bss` |
| local RAM `0xFDE0_0000` | 64 KiB per PE | `G4MH_LRAM_KIB`, default 64 on a host and 16 on a board | `.bss` per PE |

The architectural sizes stay in `g4mh_memmap.h` as `*_SIZE`, because they
describe the part. What a build allocates is `*_BACKED`, from the CMake
options. The two are deliberately different numbers, and a `#error`
catches a configuration asking for more than the part has.

**Flash is not a trade-off, it is a different thing.** A platform says
where it lives:

```c
void g4mh_set_flash(const void *base, uint32_t size, bool writable);
```

- The **firmware** passes the guest image in its own flash, read-only.
  That costs no SRAM, and read-only is the model rather than a limitation:
  there is no flash sequencer here, and a guest writing its own code is
  doing something a real part refuses. Passing `writable = false` makes it
  fault instead of silently succeeding.
- The **host runner** does not call it and gets a writable arena of
  `G4MH_FLASH_KIB` (256 KiB), because its ELF loader writes the image
  straight into guest memory.

Firmware builds set `G4MH_FLASH_KIB=0`, so the arena does not exist at
all — `#if G4MH_FLASH_BACKED > 0u` compiles it out rather than allocating
zero bytes and hoping.

Measured, F746, `-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON`:

| | `.bss` | links |
|---|---|---|
| before | 3.44 MiB + firmware | no — `cannot move location counter backwards` |
| after | 320 KiB total, 192 of it CRAM + LRAM | yes |

## ARMv7-M

**The M7's own map, as the F746 has it** (RM0385 2.2,
`include/armv7m/armv7m_memmap.h`), so that a program linked for the
part runs as linked:

```
0x0000_0000  ITCM   16 KiB, executable RAM, out of the front of guest RAM
0x0800_0000  FLASH  the image, read-only, executed in place
0x2000_0000  RAM    the DTCM's 64 KiB, then the SRAMs, contiguous as on
                    the part, for as much as the platform gives
0x4000_0000  pass   the ARM's own peripherals, identity-mapped
0xE000_0000  SCS    NVIC, SysTick, SCB, MPU: the frontend's
```

It is the one frontend with a map of its own: `emu_cpu_ops_t::guest_map`
(`emu_guest_map_t`, in `emu_memmap.h`) says where the image, RAM and a
TCM go, and the platform builds the address space, places the image,
takes uploads and tells gdb its flash from it (`emu_guest_map()`). NULL
is the shared map, which the other three keep. The ITCM is the first
16 KiB of the RAM the platform gives, mapped at zero and cleared with
every guest, so the frontend owns no memory -- the rule below -- and the
guest's RAM is what is left, from `0x2000_0000`. The host runner moves it
with `--ram-base ADDR`, for an image linked for another part's: `run.py`
does for the STM32N6's (`0x2410_0000`).

Until 2026-11-08 an ARMv7-M guest had the shared map: its image at
`0x2000_0000`, where the M7 has its DTCM, and its RAM at `0x8000_0000`,
where it has external memory. Moving it moved every ARMv7-M link script
(`tests/guest/armv7m/guest.ld`, `tests/armv7m-diff/emu.ld`, which is now
`board.ld`'s map with the board's 320 KiB) and fuzz-armv7m-jit's
machine; `guest-armv7m-tcm-both` runs code from the ITCM, rewrites it
and runs it again, and writes the DTCM's edges.

The TCMs are RAM like any other here -- the emulator has no wait states
to model -- and on the F746 the guest's are host SRAM: the host's own
ITCM and DTCM hold the emulator's loop and its translated code.

## 68000

The bare board's map is `include/m68k/m68k_memmap.h`: ROM at zero, where
the vectors are, and RAM at `0x800000`. The Atari ST takes the platform's
one RAM region off the bus at start-up and maps it again in pieces: the
first 2 KB for the supervisor, the rest as plain RAM, and what its memory
controller has been told is there laid over both
([frontend/atarist.md](frontend/atarist.md)). It owns no memory either. An
Amiga shares the same region out: chip memory first, then the slow, a 3000's
own, and a board of what is left ([frontend/amiga.md](frontend/amiga.md)).

## The room left on each board

As `build-matrix.sh` links them on 2026-12-24, the N6's on 2027-01-02, each with its
default guest.
The guest's RAM is what the firmware does not use; under 8 KiB of it nothing
links.

| row | the image | the guest's RAM | what is nearly full |
|---|---|---|---|
| `f446-rv32` | 214,444 of 512 KB | 33,840 bytes | the RAM: 32 KB of code buffer |
| `f446-g4`, interpreted | 102,620 | 54,904 | |
| `f446-net`, interpreted | 228,244 | 85,768 | |
| `f746-rv32`, with the network | 298,848 of 1 MB | 163,552 | **ITCM: 14,992 of 16,384** |
| `f746-eth`, over its own Ethernet | 308,560 | 151,432 | |
| `f746-usb`, over its own USB | 313,320 | 146,016 | ITCM: 15,048 |
| `f746-g4`, with the network | 233,020 | 103,728 | **ITCM: 14,784** |
| `n6-rv32` | 264,064 of 280 KB | 1,420,288 | ROM: 92% |
| `n6-usb`, over its own USB | 331,904 of 344 KB | 1,377,280 | ROM: 94% |
| `n6-zve32f-net`, over its own Ethernet | 433,248 of 432 KB (442,368) | 1,372,160 | **ROM: 97.9%**, the emulator's RAM 88% |
| `n6-armv8m-tz` | 303,680 of 310 KB | 1,420,288 | ROM: 96% |
| `n6-armv81m-tz` | 382,848 of 384 KB | 1,420,288 | ROM: 97% |
| `n6-armv81m-tz-net`, with the network | 446,112 of 437 KB (447,488) | 1,372,160 | **ROM: 99.7%**, the emulator's RAM 97.8% |
| `rp2350-rv32` | 229,140 of 4 MB | 326,264 | |

Three are walls: the next thing placed in the F746's ITCM may not fit, and a
build with the network off, some 1 KB lighter there, does not show it; the N6 with
ARMv8.1-M, TrustZone and the network has 1,376 bytes of ROM and 1,696 of RAM; and
the N6 with the vector unit and the network has 9,120 bytes of ROM left, and
10,088 of RAM. Twice what the emulator holds went to the top of the guest's memory
for it, where the JIT's buffer is: on 2026-12-29 the network's 24 KB of buffers
(`.netram`), the vector permutations as instructions having put it 17,216 past its
ROM, and on 2027-01-01 the table of the JIT's blocks (`.jittab`, 18 KB), Helium's
floats having put it 3,424 past. The second cost RV32 CoreMark 0.4 to 0.6% under the JIT
(10.38 to 10.42 host cycles an instruction, and 10.37 to 10.43 at another layout), and
twice that while it had moved the buffer. What is left there for a third is the
translator's own block, 10 KB. The
F746's is a wall for a build type too: all of these are the default's,
`RelWithDebInfo`, and at `Release`'s `-O3` what goes in ITCM is 20,400 bytes
with RV32 and 17,008 with G4MH, which do not link (2026-12-28). The
line between its ROM and RAM is the build's to move (`EMU_N6_ROM_KIB`).

## The rule

When adding a frontend, ask what its regions are *backed by* before
writing the sizes down. A frontend that allocates its own memory map
works on a host and cannot be ported, and nothing will tell you until
someone tries the firmware build — which is why
`-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON` is the contract check.

---

## Byte order

Three of the four frontends are little-endian and every host is
little-endian, so for a long time the bus composed bytes in host order
and was never wrong. PowerPC is big-endian, which makes it a real
question, and the answer is a split rather than a switch:

| region kind | swapped? | why |
|---|---|---|
| RAM, ROM | **yes** | the guest's image is in the guest's byte order, and these compose bytes into a value |
| MMIO | no | a device callback hands back a *value*; no bytes were composed |
| PASSTHRU | no | a real peripheral register holds a value, read natively |
| instruction fetch | **yes** | instructions are in the image like anything else |

Getting the split wrong is silent either way. Swap the whole bus and
every timer and UART register reads byte-reversed; swap nothing and a
big-endian guest's own data is garbage. `test_bus_big_endian` checks both
directions, and both were confirmed by breaking them — 6 failures for no
swap, 1 for swapping MMIO too.

`emu_bus_set_big_endian()` is how a frontend declares it, once, at init.
It is a property of the guest architecture, not of a region or a
platform.

**It costs a little-endian build nothing**, which matters because
CLAUDE.md's standing rule is that anything on the access path is paid by
every guest whether it uses the feature or not. `EMU_BUS_ANY_BE` is
derived from the frontends selected, so the test compiles away entirely.
Verified by inspection rather than asserted: `emu_bus.c` compiled with
`-DEMU_GUEST_ARCH_PPC=0` contains **zero** byte-swap instructions, and two
with it set.

**The JIT has to keep the same split, and it has two paths to keep it
on.** A translated block may read guest RAM directly, through a window
that is bytes on a little-endian host; so for a big-endian guest an IR
`LOAD` means *the bytes as the host reads them*, and the translator
follows it with a byte swap. Outside the window the backend calls the
frontend's accessor, which goes through the bus — and the bus has
already swapped, for RAM, and has not, for a device. So that accessor
swaps what the bus returned, in order that the IR's swap undoes it: one
rule on both paths, and a device register read from translated code
comes out as the value the device holds.
