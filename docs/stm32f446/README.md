# Platform: STM32F446 (Nucleo-F446RE)

Cortex-M4F at 180 MHz, 512 KiB flash, 128 KiB SRAM. The reason the project
exists: **the guest drives the host's real peripherals**, so peripheral
drivers live in the guest and not in the emulator. Adding a GPIO or UART
driver to `src/platform/` is almost always the wrong fix.

This was the first board and is no longer the usual one: the
Nucleo-F746ZG (`stm32f746`, a Cortex-M7 with caches and 320 KiB) is what
current figures are measured on, and the Nucleo-N657X0-Q (`stm32n6`) is
the third. What is on this page about the passthrough window and
interrupts holds for all three; what is measured is this part's, and
old.

Bring-up is entirely ST's driver pack — CMSIS device headers, ST's startup
and `system_stm32f4xx.c`, and the STM32Cube HAL for the clock tree, GPIO
and USART. Nothing here reimplements a peripheral the vendor already
supports.

Reference: [`docs/st/rm0390`](../st/), [`docs/arm/DDI0403E`](../arm/).

## Guest memory map

Common to every frontend ([`include/emu/emu_memmap.h`](../../include/emu/emu_memmap.h)):

| guest address | kind | what |
|---|---|---|
| `0x1000_0000` | MMIO | NS16550 console, bridged to USART2 |
| `0x2000_0000` | ROM | the guest image, execute-in-place from ARM flash |
| `0x4000_0000` | passthru | 1:1 onto the ARM peripheral space, 512 MiB |
| `0x8000_0000` | RAM | guest RAM carved out of ARM SRAM |

Each frontend adds the interrupt controller and timer its architecture
defines; see the per-frontend pages.

Guest RAM is not a fixed array. The linker script places it between the
firmware's `.bss` and the stack and gives it everything in between, so the
guest automatically receives all the SRAM the ARM side is not using.

## The passthrough window

Guest `0x4000_0000..0x5FFF_FFFF` maps one-to-one onto the STM32's own
peripheral space, and that is not a coincidence — it is exactly the range a
RISC-V platform leaves free for memory-mapped I/O. A guest driver therefore
uses the addresses printed in RM0390 with no translation to reason about.

Policy table in `src/platform/stm32f446/platform.c` (`g_periph_map`; each
board has its own). Only what would take the emulator down with the guest
is withheld:

| region | permission | why |
|---|---|---|
| APB1 to PWR | RW | timers, RTC, SPI2/3, USART2/3, UART4/5, I2C |
| PWR | **R** | dropping over-drive at 180 MHz stalls the core |
| rest of APB1, all APB2, GPIO, CRC | RW | |
| RCC CR/PLLCFGR/CFGR/CIR | **R** | reconfiguring the PLL kills the clock the emulator runs on |
| RCC resets and clock enables | RW | a driver must be able to ungate its own peripheral |
| flash interface | **R** | the flash controller can erase this firmware underneath us |
| BKPSRAM, DMA1/2, USB OTG HS, AHB2 | RW | |

Note what is deliberately *not* withheld: the rest of RCC. Denying clock
gating would push every driver back into the firmware.

**Reserved peripheral addresses are not a harmless near miss.** An
unimplemented address in the window makes the AHB signal an error, which is
a HardFault in the *emulator*, not a fault delivered to the guest — the
firmware dies rather than the test failing. Every hole in the table begins
just above reserved space, so there is no register immediately below one to
probe with. Test the window with registers that exist.

## No RNG, so no Zkr

RM0390's F446 has no RNG -- the F746 and the N6 do, and serve RISC-V's
`seed` from it through the HAL (`src/platform/stm32/board.c`). The
HAL's RNG driver does not compile for this part, so the shared code
leaves it out where CMSIS names no `RNG`, `board_entropy_source`
returns none, and `RV32_EXT_ZKR` defaults off here: a guest is not told
of an entropy source that would only ever read DEAD.

## Interrupts

An interrupt is the one thing the passthrough window cannot carry. A guest
driver reaches a peripheral by address, but when that peripheral raises an
interrupt the NVIC vectors into the *emulator*, with the guest nowhere in
sight.

The handshake is forced by one fact: nothing on the ARM side can service
the device — only the guest's driver knows how, and it will not run until
the emulator returns from the ISR. A level-triggered peripheral therefore
re-asserts the moment the handler exits. So the line is **masked on entry**
and stays masked until the guest says it has dealt with the device, which
it does by unmasking the source in its own controller; that reaches the
platform through `emu_cpu_ops_t::set_unmask_hook`.

A source number *is* the NVIC line number. A driver that would call
`HAL_NVIC_EnableIRQ(TIM6_DAC_IRQn)` writes that same 54 to its own
controller, and the two numbering spaces never have to be reconciled.

Adding a peripheral is one table entry (`g_bridged`) and one handler.

**The user button as the guest's NMI pin** (F746, `-DEMU_NMI_BUTTON=ON`,
off by default because it takes PC13 and the EXTI from the guest). B1
on PC13 raises EXTI13 on its rising edge; the handler notes the press,
and the run loop asserts the pin between slices, as `--nmi-at` does
(`emu_run_env_t::nmi_pending`) -- G4MH's FENMI, ARMv7-M's NMI. With it
armed, a core parked in WFI or HALT no longer ends the run: a press may
yet wake it. `scripts/check-nmi-button.sh` presses it without a finger,
by writing EXTI's SWIER through the probe mid-run (`board-run.py`'s
`BOARD_AT`), twice: into ARMv7-M CoreMark while it runs (it stops at
ipsr 2, its result unprinted), and into G4MH's test guest parked in its
final HALT, which reports FENMI, cause E0H. That second one found that
a pending FENMI did not make a parked G4MH core wakeable, so the press
waited for ever (`test_fenmi_wakes_halt`); with the idle rule taken out,
the run ends 0.01 s in, before the press. Not an ARMv7-M guest for it:
that frontend runs WFI as a NOP, which the architecture permits, so its
guests never park.

The probe has to reach a firmware in WFI for that, and could not: a
running emulator firmware is attached with `--connect-under-reset`
everywhere because neither probe-rs nor OpenOCD gets through while the
core waits in WFI with HCLK gated (OpenOCD reads CPUID as 0). **Every
F746 build sets DBGMCU_CR.DBG_SLEEP now**, in `board_hw_init`. Asked
from inside the firmware, in the park loop and with no probe attached
(`-DEMU_WFI_CHECK=ON`): with the bit set, a quarter of a second of WFI
by SysTick's millisecond counted 53,999,852 cycles; cleared, SysTick
still woke the core 250 times, CYCCNT counted 43,558 -- only the time
awake -- and the probe could not connect. The register is not the
firmware's alone -- only a power-on reset clears it, and probe-rs sets
it to 0x7 whenever it attaches -- so before, what a firmware did in
Sleep depended on what wrote it last: the commit before this, which
never sets it, passed a probe's check because the probe had. So the
check build clears the register at boot, as a power-on would, before
the firmware's own line sets it. `scripts/check-wfi-attach.sh [TREE]`
builds it, runs it to its park, wants the cycle count, then reads
DHCSR's S_SLEEP, CYCCNT twice four seconds apart and DBGMCU_CR through
the probe, without a reset; with the firmware's line removed it fails,
twice of two. The N6 needs no bit: its counter runs through a WFI
without one ([stm32n6/README.md](../stm32n6/README.md#wfi-keeps-its-clocks-here)).

**The F446 sets it too** (2026-11-28), from the same lines, which moved
to `src/platform/stm32/board.c` (`board_dbg_sleep_on`, `board_wfi_check`)
so that the two boards cannot drift, and `check-wfi-attach.sh TREE
stm32f446` asks it: a quarter of a second of WFI is 44,999,958 cycles at
180 MHz with 250 wake-ups, and the probe reads the parked core asleep
with CYCCNT at 181.5 MHz. What it does not show: the clear at boot does
not take on this part -- DBGMCU_CR reads back 0x27, the probe's value,
after the write of 0 and a DSB -- so the run cannot tell the firmware's
line from the probe's ([TODO](../TODO.md)).

## Cache maintenance

The M4 in the F446 has no data cache — only the ART flash accelerator,
which is transparent — so every maintenance operation is a no-op, which
both architectures permit. The code is written against `__DCACHE_PRESENT`
so the same file does the right thing on a Cortex-M7, where these become
real operations on the lines backing the guest block.

## Measured on the IR backends

Re-run at 919caab, under FreeRTOS -- the first time this part ran the
scheduler -- with the IR backends, the wrap-correct cycle counter and
`RelWithDebInfo`. RV32 CoreMark, 40 iterations, `crcfinal 0x65c5` in
every row. The interpreter's row stands; **the JIT's have halved and
more since**: at the default 32 KB, x120 is 40.52 and x2000 45.21
(2026-11-28, [../jit/tuning.md](../jit/tuning.md#a-long-run-at-32-kb-two-equilibria)):

| | guest RAM | host cycles / guest insn | translations | evicted |
|---|---|---|---|---|
| interpreter (`-DEMU_JIT=OFF`) | 114 KiB | 177.0 | | |
| JIT, 16 KB | 51 KiB | 221.4 | 23,930 | 23,901 |
| JIT, **32 KB** (the default) | 35 KiB | **140.9** | 13,966 | 13,900 |
| JIT, 48 KB | 19 KiB | 72.4 | 5,968 | 5,860 |

**At the default the JIT now wins**, 1.26x, where under the old
translator it lost at its 12 KB default. It is still a queue at 32 KB
-- CoreMark's working set does not fit -- and 48 KB halves the time
again for 16 KiB of guest RAM, which on this part is most of what the
guest has. The default stays: 35 KiB is already the smallest guest RAM
of any board, and the interpreter's 114 KiB is the alternative for a
guest that needs room more than speed.

The JIT's loop kernels ([../jit/autovectorisation.md](../jit/autovectorisation.md))
are off here (`EMU_IR_LOOP_SHAPE`): their table and the recogniser's
arrays are 4 KB of `.bss`, and the guest's RAM would go from 30,640
bytes to 26,648 for a gain measured on the F746 and the N6 only.

Correctness at the default: `isatest` **937 checks, 0 failures**, under
the JIT and the interpreter, with the host's retired counts to the
instruction (96,995 and 96,883; 2026-10-25). It had stopped fitting:
its Sv32, data-TLB and fetch-table tests took its `.bss` to 44 KiB,
11 of them alignment holes around seven pages of tables, while the
firmware left 33.7. Packed into one `.bss.pages` object, with the
fourth page of its pool cut to the 64 bytes anything reads, it ends
at 28.9 KiB, and its own `stack-depth` check says it uses 116 bytes of
stack. The guests here are linked for 32 KiB now (`EMU_GUEST_RAM_KIB`),
so one too big for this board fails to link, and `start.S` checks a
guest fits the RAM it is handed before it writes any, printing a line
and exiting 224 if not -- which is what an uploaded guest, or this board
with its IP stack, needs. That left 5.4 KiB then and leaves 760 bytes
now (2026-12-23, `f446-net`), too few for any guest here
([TODO](../TODO.md#platforms)).

From 3c80a96, before the tables grew: CoreMark
x150 "Correct operation validated" across 51,610 evictions, 28.6 s by
the host's clock against 29.2 s by the firmware's -- the counter wraps
at 23.9 s here, so the run crosses it. `hello` reports the main task's
stack at 1,336 of 4,096 bytes.

The 40-iteration runs are under CoreMark's 10 seconds and it prints
"Errors detected" with a correct CRC, as it does anywhere for a run
that short; x150 is the valid one.

The flash target took no `EMU_PROBE` until this run, which needed one
with three ST-LINKs attached. G4MH ran here for the first time the same
day, once the board staged its guest the shared way:
[g4mh/](g4mh/README.md).

## Measured, and settled

These are from this part, under the hand-written Thumb-2 translator that
the IR backends replaced. They are kept for what they decided, not as
current figures — current ones, from the F746, are in
[../jit/tuning.md](../jit/tuning.md).

- **The code cache dominates JIT performance, and a cache smaller than
  the working set is worse than no JIT at all.** CoreMark's translated
  working set was ~48 KB then. 12 KB: 10,850,998 ticks (8533
  compactions, 94240 evictions); 24 KB: 9,329,706; 32 KB: 8,525,192;
  48 KB: 6,463,217 (904); 64 KB: 5,148,168 (231). The interpreter was
  10,691,637 — so at 12 KB the JIT *lost*. Guest RAM pays one for one.
  The same is true today at 32 KB, with a working set nearer 83 KB.
- **`-Os` is 33% smaller and 8.8% slower.** The ART accelerator is not the
  binding constraint, so the code-density argument does not pay. Use
  `MinSizeRel` only when flash is actually scarce.
- **Layout is worth up to 10%.** Two emulator binaries with byte-identical
  translations have differed by that much, purely from where the hot
  loop landed in flash. The counter itself is exact; rerun the same
  binary before calling a difference noise.

## To do

- **DMA from a guest driver.** Zicbom translates guest addresses to the
  host addresses that actually back them, so a guest cleaning a DMA buffer
  cleans the right ARM cache lines — on a part that has a cache. Untested.

## Investigate

- **Whether the passthrough policy should be data rather than code.** It is
  a table already; making it a linker section would let a board be added
  without touching its `platform.c`.
- **Interrupt latency under the JIT, on this part.** Measured on the
  F746 it is the run loop's slice and not the loop cap's 128
  instructions: 52 µs under the JIT, 28 interpreted
  ([../jit/tuning.md](../jit/tuning.md)). `irqtest` has not been timed
  here.

## Discarded

- **Interpreter in SRAM** (`RV32_INTERP_IN_RAM`). Measured *slower*: 162 vs
  122 host cycles per guest instruction, while also taking 8 KiB from the
  guest. Executing from flash lets the M4 fetch over the I-bus while data
  goes to SRAM over the D-bus, and the ART keeps a hot loop effectively
  wait-state free; moving code into SRAM puts fetch and data on the same
  interface and serialises them. Kept as an option because that trade-off
  is part-specific.
- **Peripheral drivers in the firmware.** The whole design is the opposite.
