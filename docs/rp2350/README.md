# Platform: RP2350 (Waveshare RP2350-Zero)

Two Cortex-M33 at 150 MHz, of which one is used; 520 KB of SRAM; no flash
on the die, but 4 MB of QSPI flash beside it, executed in place through a
16 KB cache. The first board here that is not an STM32, so also the first
with no vendor HAL: the registers come from the Pico SDK's headers
([`cmake/pico-sdk.cmake`](../../cmake/pico-sdk.cmake) fetches them), and the
start-up code, the clock tree, the console and the link script are
[`src/platform/rp2350/`](../../src/platform/rp2350/)'s. What it shares with
the others is [`src/platform/mcu/`](../../src/platform/mcu/).

Every frontend runs on it, on both backends, and the default JIT buffer is
128 KB, which holds every frontend's CoreMark, the 68000's with 12 KB to spare.

Reference: the *RP2350 Datasheet* (Raspberry Pi), cited by section in the
code.

## Building, flashing, the console

```sh
cmake -B build/rp2350 -DEMU_PLATFORM=rp2350 \
      -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake \
      -DRV32_GUEST=rp2350drv
cmake --build build/rp2350 --target flash
scripts/board-run.py build/rp2350 8       # flash, run, print the console
```

**The board has no debugger**: a CMSIS-DAP probe is wired to its SWCLK and
SWDIO pads (a second RP2350-Zero running Raspberry Pi's `debugprobe` will
do: GP2 and GP3). Its reset pin is not brought out, so a reset goes over SWD.

**The part needs Raspberry Pi's OpenOCD.** The released 0.12.0 knows
neither its debug port nor its flash. [GdbTrace](https://github.com/lfazio/gdbtrace)
builds it (`tools/build_openocd_rp.sh`) and has the board's configuration
(`configs/rp2350-zero.cfg`); `scripts/rp2350-openocd.sh` finds both, in
`tools/gdbtrace` or where `GDBTRACE` says, and is what the `flash` and
`gdbserver` targets call. `-DEMU_PROBE=<serial>` names the probe where there
are several.

| | |
|---|---|
| `scripts/rp2350-openocd.sh flash ELF` | program, verify, run |
| `scripts/rp2350-openocd.sh server` | gdb on 3333 (core 0) and 3334 (core 1) |
| `scripts/rp2350-openocd.sh rescue` | a core SWD cannot reach any more |
| `scripts/gdbtrace-rp2350.sh` | build, program, and debug under GdbTrace |
| `BOARD_PLATFORM=rp2350 scripts/board-measure.sh NAME SECS -D...` | one line of figures, as for the other boards |

**The console is memory, not a wire.** The board brings no UART out to the
probe, so the firmware writes a 4 KB ring in SRAM, in SEGGER's RTT layout,
and the probe reads it while the core runs; what is typed goes the other way
through 256 bytes. A full ring waits 100 ms for a reader, once, and then
drops: a board running alone must not stop at its banner. There is no
network for the same reason (`EMU_NET` is off here).

A restart is `reset halt` and then a resume, never OpenOCD's `reset run`,
which lets the cores go one after the other and leaves core 1 in the boot
ROM for good.

## Memory

| address | what |
|---|---|
| `0x1000_0000` | flash: the vectors, the `IMAGE_DEF` block the boot ROM looks for in the first 4 KB, the code, the guest image |
| `0x2000_0000` | 512 KB of SRAM striped over eight banks: the firmware's data, the translated code, the guest's RAM -- 318 KB with the JIT, 498 without; 259 with [both cores](#both-cores) |
| `0x2008_0000`, `0x2008_1000` | two banks of 4 KB: the runner's stack, and the interrupts' of core 0 |

What the guest sees is every platform's map ([memory.md](../memory.md)):
its image at `0x2000_0000`, its RAM at `0x8000_0000`, and the peripherals at
the addresses the datasheet prints.

## Peripherals and interrupts

The guest finds the part as `main()` finds it in a program built with the
SDK: every block out of reset, the crystal and both PLLs running, `clk_peri`,
`clk_usb`, `clk_adc` and the timers' microsecond on. It may write the drivers'
blocks -- UART, SPI, I2C, ADC, PWM, the timers, PIO, DMA, USB, HSTX, SHA-256,
the pads and the GPIO, with the XOR, SET and CLR aliases -- and only read what
would take the emulator down with it: the clocks and PLLs, the flash's
controller and pads, the power manager, the watchdog, SYSCFG
(`g_periph_map` in `platform.c`). A refused write is the guest's access
fault. Not mapped at all: OTP, whose writes are for ever, and the debugger's
window.

RESETS is the guest's, although it could stop the PLLs: it is one register
for every block, and a driver that cannot reset its own peripheral is none.

**An interrupt's source number is the number the datasheet prints** (3.2),
and every line is bridged but those of what the guest may not write: a new
driver needs no change here. Under RV32 one line is out of reach, 0
(`TIMER0_IRQ_0`), because an APLIC has no source 0; use the timer's other
three. As on the STM32s a line is masked at entry until the guest clears its
pending bit.

`tests/guest/rp2350drv.c` drives nine of these: the chip's identity, TIMER0
against the guest's own clock, a GPIO, SHA-256 of "abc", a PIO program, UART1
looped back with the time its characters take, I2C0's reset, a refused write
to the clocks, and 120 alarms through the APLIC. 82 checks on each backend.

`seed` (Zkr) is answered by the part's generator with its own checks on, a
block of 192 bits in about a millisecond. The datasheet's sampling period of
20 to 25 clocks for a short chain is refused by those checks 40 times of 40
here; 200 never, in 1,200 blocks.

## The flash is what matters

Translated code runs from SRAM, and an interpreter's loop fits the 16 KB
cache. The translator does not fit it: a guest of 624 instructions, 22
blocks, misses 25,000 times. So the format of a miss decides what a
translation costs, and the boot ROM leaves the slowest that works
everywhere: it tries quad reads, this board's chip (a Puya P25Q32, JEDEC
`85 60 16`) ships with its QE bit clear, and it falls back to two wires at
50 MHz. `flash_init` sets QE, volatile, and asks for four wires at 75 MHz
with no command byte; checked against 32 words read before, and put back as
it was if one differs.

| | two wires, 50 MHz | four, 75 MHz |
|---|---|---|
| a miss of 8 bytes, core cycles | about 170 | 56; 32 when it follows on |
| `hello`, the whole run | 4.6 M cycles | 2.6 M (the F746: 1.95 M at 216 MHz) |
| RV32 CoreMark, JIT, 128 KB | 11.75 | **11.45** |
| the same, 32 KB, evicting | 49.58 | **37.18** |
| the same, interpreted | 124.01 | **123.41** |

**Neither the interpreter nor the JIT's framework is worth moving to SRAM**
(measured, `-DEMU_INTERP_TEXT_SECTION=.hot` and
`-DEMU_HOT_TEXT_SECTION=.hot`): the interpreter is 2% slower there, and the
framework 0.4% faster for 7 KB of guest RAM. **That 0.4% is of one link.** Two
days later it was 3.8%, for ARMv7-M: what follows.

**The JIT's figure moves 3.5% with what is next to what in the flash.**
ARMv7-M's CoreMark went from 12.04 to 12.47 in one commit out of the sixteen
measured (3f9efd2), which changed nothing that CoreMark runs: what a return
that stops has loaded, and parts of system registers. Moving everything along
by 256 to 2,048 bytes (`EMU_LAYOUT_PAD`) changes the earlier one's by 0.01 at
most, so it is not where the code is but which of its functions share a set of
the 16 KB cache. With the framework in SRAM they are 11.89 and 12.00. A figure from here is good to 4% unless it was taken that
way; the counters are not touched by it.

**An interpreter that nearly fills that cache moves too.** ARMv8-M with
TrustZone read 196.9 cycles an instruction before the second core was written
and 209.1 after, on the same work: 135 reads of the cache an instruction in
both, and 0.25 misses in one and 0.46 in the other, by the cache's own counters
over three seconds in the middle of each run (`XIP_CTR_HIT` and `XIP_CTR_ACC`,
which stop at 2^32 rather than wrap: a whole run fills both). At 56 cycles a
miss that is the difference. RV32's interpreter, smaller, was 123.0 and 123.2.

## Measured

2026-12-24, RelWithDebInfo, 150 MHz, host cycles an instruction; each run
valid by CoreMark's own rules unless said, and timed from the host too.

| CoreMark | JIT, 128 KB | code, translations | interpreted |
|---|---|---|---|
| RV32 | **11.45** (x600, 11.5 s) | 64,956 bytes, 263 | 123.4 |
| ARMv7-M | **12.04** (x400, 8.9 s); 12.47 since 3f9efd2, [by its layout](#the-flash-is-what-matters) | 95,828, 539 | 176.2 |
| ARMv8-M, this part's own core | **12.76** (x300, 7.1 s) | 94,128, 516 | 189.4 |
| ARMv8-M with TrustZone | **13.74** (x300, 7.7 s) | 97,920, 516 | 207.1 |
| PowerPC | **13.71** (x40, 1.1 s) | 75,416, 341 | 154.2 |
| G4MH | **15.20** (x40, 2.2 s) | 47,904, 325 | 108.7 |
| 68000 | **15.31** (x300, 9.6 s) | 119,320, 297 | 207.7 |

The JIT's rows shorter than ten seconds print "Errors detected" for that
alone; their CRCs are the interpreter's and the other boards' for as many
iterations. RV32's long check at 32 KB, x1600: 99.2 s and 400,134,067
instructions, past the cycle counter's wrap at 28.6 s, 59,022 translations
and 556 compactions, valid, `crcfinal 0xa14c`. `isatest` passes on both
backends.

The driver guest's interrupts come at the latest 62 µs after their alarm
interpreted, and 848 under the JIT: the run loop's slice is 4,096 guest
instructions, and an interrupt reaches the core between two
([jit/tuning.md](../jit/tuning.md) has the F746's).

## Both cores

By default the second core stays in the boot ROM. `-DEMU_OS_SMP=ON` with a
frontend of two cores puts an emulated one on each:
[os.md](../os.md#on-the-rp2350s-two-cores) has how, and what it is worth, 1.64
times on two RV32 harts under the JIT. What is this part's in it:

- **Core 1 is sent out of the boot ROM** by its six words (`smp.c`), from a
  reset of its own (PSM), since a debugger may have started the firmware again
  with that core in the last one's. Where the debugger started it in the ROM's
  place, core 1 still waits for the redundancy coprocessor's salt, which core
  0's boot ROM gives both; given twice it is a fault, so it is asked first
  whether it is there (3.6.3.1).
- **SIO's FIFO is the kernel's**, for one core to have the other yield; the
  doorbells were not taken because a guest can reach them.
- **Core 0 does not sleep**: its cycle counter is the guest's clock.
- **An interrupt of a device's comes to one core**, the one whose NVIC has the
  line enabled: core 0 at first, then whichever emulated core last cleared it.
- **Each core has 64 KB for translated code** and its own table of blocks, and
  the guest 259 KB of RAM under RV32 for one core's 318.

## Limits

- **No uploads**: a new guest is a new firmware. The flash arena the other
  boards write uploads to is declined (`board_arena_*`), and nothing here
  carries TFTP.
- **The RISC-V cores are not used.** The part can boot on two Hazard3
  instead of its M33s; this firmware is Arm.
- **One board, one flash chip.** A chip that refuses the faster read is
  left as the boot ROM had it: with the sampling point set wrong on purpose
  the comparison fails, the old format is put back, and the board starts.
