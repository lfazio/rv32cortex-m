# The ARMv8-M frontend with TrustZone

A Cortex-M33 with its Security Extension: the core of
[armv8m.md](armv8m.md) and a second state beside the first, with its own
stacks, faults and system registers, and an attribution unit that says whose
memory is whose. It is **a frontend of its own**, `armv8m-tz`, over the same
sources, so that a build without it carries none of it.

```sh
cmake -B build/tz -DEMU_PLATFORM=host \
      -DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=ON
cmake --build build/tz
./build/tz/emu-host --frontend armv8m-tz --jit build/tz/guest/armv8m-tzone.bin
```

**`--frontend armv8m-tz` has to be said** in a runner with another Cortex-M.
The core starts in the Secure state with all of memory Secure, as the part
does. A program written for a core without the extension never leaves that
state and runs as it did: every `armv8m-*` guest is a test here too.

| Area | State |
|---|---|
| The two states: the banked stacks, limits, masks, CONTROL, system registers, SysTick and MPU; the Secure view of the other's at `0xE002_0000` | implemented |
| The SAU, 8 regions; SFSR and SFAR; the pages that belong to whoever asks | implemented |
| SG and the Non-secure callable regions, BXNS, BLXNS, FNC_RETURN | implemented |
| Exceptions of both states: NVIC_ITNS, PRIS, BFHFNMINS, EXC_RETURN's S, ES and DCRS, r4 to r11 and the integrity signature under a frame, the registers cleared | implemented |
| The FP context: NSACR, FPCCR's TS, S, LSPENS and CLRONRETS, VLSTM, VLLDM, the lazy save made for the other state | implemented |
| TT, TTT, TTA, TTAT | implemented |
| An IDAU, the part's own unit beside the SAU | the RP2350's, with `--part rp2350`: [below](#the-rp2350s-own-unit). Without it the attribution is the SAU's alone |
| Secure debug: DAUTHCTRL, DAUTHSTATUS, DEMCR.SDME, and DebugMonitor of either state | asked of the RP2350 and of the STM32N6 (`tz_dbg.c`): [below](#whose-debugmonitor-is) |
| The Security Extension of ARMv8.1-M | a frontend of its own: [armv81m-tz.md](armv81m-tz.md) |

## Where it is

| file | what |
|---|---|
| `armv8m_tz.c` | the exceptions, and the ways from one state to the other |
| `armv8m_tz_mem.c` | whose an address is, which of the two MPUs answers, TT |
| `armv8m_tz_scs.c` | the system registers: banked, shared, shared by the bit, or Secure alone |

Each is written from the pseudocode of the ARMv8-M manual (DDI 0553B.z), whose
names are in the comments. `armv7m_exc.c`'s functions go there at once for a
core that has the extension. The core's own fields are those of the state it is
in and `c->o` holds the other's, so changing state is an exchange, and an
access through the alias is made between two of them.

## The reference: the same RP2350

`tests/armv7m-diff/run.py --suite tz --board rp2350` builds one image of two
halves for the part and for the emulator, and starts it in the Secure state.
As for the other suites it is loaded into SRAM: **the part's flash is neither
read nor written**.

| suite | asked | differ, interpreted and under the JIT |
|---|---|---|
| `tz` (`tz*.c`): both states, and the part's own unit | 4,699 | 0 |
| `sys`, from the Non-secure state, behind a Secure half that opens the gate (`--behind-gate`) | 332 | 0 |
| `forms`, `raw`, `cases`, the same way | 4,107 | 0 |

2026-12-25, the last 62 on 2027-01-01. The answers are in `answers/m33-*.tar.xz`, and ctest replays them
with no board (`armv8m-tz-board-*`).

**The suite was written three times over.** 350 of its first 548 lines
differed. Then the lines of the three files were broken one at a time, and
what nothing noticed was mostly behaviour nobody had asked about: 2,646 more
lines, 305 of them different. Then the coverage of a run was read, which named
the lines never reached -- and one mistake in the suite: its reset
wrote FPCCR through both views, and the second write cleared LSPEN, which the
two states share. Three tests of the lazy save had never had one. What is
still not reached is guards against what no caller passes and the two functions
only the translator calls; the lockups, which end a run on the part, were asked
[apart](#where-no-fault-can-be-taken).

### What it answered

Where the manual leaves a choice, or where the first reading of it was wrong:

| | the Cortex-M33 |
|---|---|
| r0 to r3, r12 and the flags as a handler begins | zero for a Non-secure handler alone; a Secure one finds them as they were |
| a frame that cannot be read, beside something pending | the pc and xPSR are read before it looks for what is pending, the signature after; the registers hold what had been loaded by then, and the FP ones are cleared |
| EXC_RETURN's bits 23:7 | not looked at |
| r4 to r11 refused on the way to a Non-secure handler | the registers are not cleared; on a tail-chain they are |
| a vector that cannot be fetched | FORCED beside VECTTBL, but for the NMI's own |
| `BLXNS` past the stack limit | neither of its two words written |
| a refused FNC_RETURN by a `POP` | nothing of the `POP` has happened |
| `MSR SP_NS` below its limit | a UsageFault of the state that wrote it |
| the pages TT calls the asker's own | not the manual's list: without `0xE0003000` and `0xE0005000`, with four pages of trace |
| VLSTM | clears S0 to S15 with the save |
| a second fault with an address | see below |

**There are two fault address registers, not five.** The Secure MMFAR and SFAR
are one, the Non-secure MMFAR the other, and BFAR is the one of the state that
BFHFNMINS gives the bus's faults to. Each keeps the first address until its
valid bit is cleared, and a second fault does not set its own. The one that is
BFAR too follows the core's accesses while it holds nothing, so that it reads
as its own address (`tz-far`).

### Whose DebugMonitor is

The Secure state's (DEMCR.SDME), unless DAUTHCTRL forbids that state to be debugged
(`SPIDENSEL` set, `INTSPIDEN` clear): then it is the Non-secure one's, and the Secure state
has no debug event at all. `tests/armv7m-diff/tz_dbg.c`, the suite `tzdbg`, sets it both ways
by itself and asks the same: 122 lines of the RP2350's M33 and as many of the STM32N6's M55,
2027-01-02, all given back on both backends (ctest `*-tz-board-tzdbg`).

- **It does not change hands while it waits or is active**: SDME stays what it was.
- **A step into the Secure state is said after its SG**, where that state may not be
  stepped: the event is the BLX's target's, and the handler returns to Secure code that it
  has nothing of. None comes until the gate has returned.
- A breakpoint at a gate, or behind it, is nothing then; BKPT there is a HardFault.
- **What the Non-secure state may do with DEMCR where SDME is set is not the manual's**, by
  which all of DebugMonitor's bits are withheld from it. An M33 withholds nothing, MON_EN
  included; an M55 MON_EN alone, so that the Non-secure state can step and pend the Secure
  one's DebugMonitor.
- DSCSR reads as zero to a program, in either state, and is a debugger's.
- With `SPNIDENSEL` set, DAUTHSTATUS on an M33 still says that a trace is allowed if
  halting is, and on an M55 that it is not.

**DAUTHCTRL outlives the reset pin** on both parts: it took a power cycle on the STM32N6,
and the RP2350's rescue reset, before a probe could load Secure memory again.
`run.py` does either, before such a run and after it.

### Where no fault can be taken

`tests/armv7m-diff/lock.py`, which is described with
[ARMv7-M](armv7m.md#where-no-fault-can-be-taken): one case a run, through the
probe. 29 ways to go wrong, by the code of either state, from 13 places: the
thread, a HardFault, an NMI and FAULTMASK, in the state each belongs to, with
AIRCR.BFHFNMINS clear and set. 657 cases on the RP2350's M33 and the same 657 on
the STM32N6's M55, 2026-12-31. More than two in five lock the part up.

The manual had been read right but for two things, both on the M33:

- **a frame that the bus refuses, at a priority below zero with BFHFNMIGN set,
  is no lockup.** STKERR is said, the exception is entered, and its handler's own
  accesses down there are ignored as well. It holds for the frame alone: r4 to
  r11, pushed behind it on the way to a Non-secure handler, still stop the core.
  A frame that the MPU refuses does too, whatever the bit.
- **an NMI whose vector cannot be read says VECTTBL and no FORCED**, as the M55
  always does.

ARMv8-M's own core, which has one state, was wrong in the first as well, never
said FORCED beside VECTTBL, and stopped *before* the exception it could not
enter, where both parts say that it is active. It is asked the 100 cases that need no second state
(`--one-state`, the part's Secure one).

A Secure fetch of a device's memory is `INVTRAN` where the SAU gives that memory
to the other state, and IACCVIOL on an RP2350's own peripherals, which
[its IDAU](#the-rp2350s-own-unit) leaves out of the question. The case asks at
`0xA0000000`, which is nobody's.

## The RP2350's own unit

A part may say whose an address is beside the SAU, and the more restrictive of
the two wins; or that an address is *exempt*, and belongs to whoever asks. The
RP2350 has such a unit, hardwired (its datasheet, 10.2.2). `--part rp2350` puts
it there, and `-DEMU_GUEST_PART=rp2350` on a board:

| | |
|---|---|
| the boot ROM's first `0x4300` bytes | exempt: what both states call |
| the next, to `0x7DFF` | Non-secure to a fetch, exempt to a load |
| its last 512 | the gates: Secure, and callable where the SAU allows it |
| `0x40000000` to `0x5FFFFFFF`, and SIO at `0xD0000000` | exempt: the peripherals |
| all else | the SAU's to say |

So a Non-secure program reaches the peripherals with no region of the SAU spent
on them, which is what it is for. The ROM's part of the map is again at every
32 KB below `0x10000000`, and there an emulated core has its flash: **a program
of two states for this part is linked in RAM**, as `armv8m-tzone-sram` is
(`0x20010000`). At `0x08000000` its Secure half refuses the strings of the other,
rightly.

The part was asked (`tz_idau.c`): TT at 32 addresses under each thing the SAU can
say, all of the ROM by the 32 bytes and all of memory by the megabyte, and loads
and fetches by both states on either side of each limit. What the datasheet does
not say: the unit gives a number, 2, to the gates alone, and TT has no region of
the SAU to name for an exempt address. What a fetch alone is told, TT does not
know, as the datasheet has it.

## The JIT

**A block belongs to a state**, which is a bit of its context, and what
changes the state is the interpreter's: SG, BXNS, BLXNS, an exception. The
rest is three places that ask whose memory is whose. A fetch at a gate is
declined. The memory a Non-secure block reads and writes without a call ends
where the SAU's region does. A literal is read at translation only if the state
may. A write to the SAU discards the translations, as one to the MPU does.

A `BX` or a `POP` may be a function return, which reads the Secure stack and may
be refused, and an instruction that is refused has not happened. The block asks
before it writes anything, and the interpreter runs the whole instruction then
(`guard_fnc_return`).

## Guests

`armv8m-tzone` is two programs linked apart, as a product's would be: a Secure
half whose services are GCC's gates (`-mcmse`) and a Non-secure one linked
against the addresses of the gates and nothing else. It calls them two hundred
rounds: keyed hashes of its own memory and of what is not its, a callback, a
service interrupted by its caller's interrupt, which finds every register zero,
and three faults a round that the Secure half counts. Both backends print the
same and retire the same 333,847 instructions.

## Measured

2026-12-25, on the F746 at 216 MHz, RelWithDebInfo, host cycles an
instruction: CoreMark built for each core by the same compiler, in the Secure
state all along here, the output's checksum the same.

| CoreMark | JIT, 96 KB, x600 | interpreted, x40 |
|---|---|---|
| ARMv8-M with TrustZone | **10.01** | **171.6** |
| ARMv8-M | 9.28 | 152.5 |
| ARMv7-M | 9.33 | 136.4 |
| ARMv8.1-M | 9.91 | 162.6 |

And on the RP2350 itself at 150 MHz, whose two cores are what this models:
13.74 translated (x300, 128 KB) and 207.1 interpreted, where ARMv8-M is 12.76
and 189.4 ([rp2350/](../rp2350/README.md#measured)).

`armv8m-tzone` runs on the F746 on both backends, prints what it prints on the host
and retires as many instructions, in 0.34 s translated and 0.58 interpreted.

**What it cost the cores without it was a result.** A return may be refused
with TrustZone, so the function that writes a loaded pc was given an answer to
test, on every core, where only this one can say no: ARMv8-M interpreted went
from 149.9 to 159.2. The refusal is asked for in a forced inline that is
constant elsewhere, now (`bx_write_pc`), and the rest of the difference is what
GCC keeps in the loop: ARMv8-M is 1.7% slower than before this frontend,
ARMv7-M 4.1% faster, ARMv8.1-M the same. And as on the Cortex-M55 GCC had left
the interpreter's `step` out of this core's loop, in flash, for 229.9 cycles
(`STEP_INLINE`).

## Fuzzing

`fuzz-armv8m-tz-jit` runs a program of two halves, one a state's, on both
backends. `fuzz-armv8m-tz-mpu` holds the SAU, the two MPUs and TT to a
reference written apart ([fuzzing.md](../fuzzing.md#two-states-armv8-m-with-trustzone)).
