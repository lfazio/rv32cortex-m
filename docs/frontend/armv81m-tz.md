# The ARMv8.1-M frontend with TrustZone

A Cortex-M55 with its Security Extension: [armv81m.md](armv81m.md)'s core,
Helium and all, with the second state that [armv8m-tz.md](armv8m-tz.md)
describes, and what ARMv8.1-M adds where the two meet. It is **a frontend of
its own**, `armv81m-tz`, and no file is its own: both pages' sources, built
with both.

```sh
cmake -B build/m55tz -DEMU_PLATFORM=host \
      -DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=ON
cmake --build build/m55tz
./build/m55tz/emu-host --frontend armv81m-tz --jit build/m55tz/guest/armv81m-tzone.bin
```

**`--frontend armv81m-tz` has to be said** in a runner with another Cortex-M.
The core starts Secure with all of memory Secure, and a program written for a
Cortex-M55 without the extension never leaves that state: every `armv81m-*`
guest is a test here too.

| Area | State |
|---|---|
| Everything `armv81m` and `armv8m-tz` have | implemented |
| FPCXT_S and FPCXT_NS, by `VMRS`, `VMSR`, `VSTR` and `VLDR` | implemented |
| `VSCCLRM`; `VLSTM` and `VLLDM` of all 32 registers | implemented |
| VPR in an exception's frame, and in a lazy save made for the other state | implemented |
| `CCR.TRD`: a gate that looks at the Secure stack before it opens | implemented |
| The SAU's 8 regions; 16 regions in each MPU, with PXN | implemented |
| An IDAU | none, as in `armv8m-tz` |
| Secure debug | not modelled |
| Lockups | as the part's, one case a run ([armv8m-tz.md](armv8m-tz.md#where-no-fault-can-be-taken)) |
| The performance counters, and RAS and the other registers of its own | [armv81m.md](armv81m.md#the-performance-counters)'s, and [who sees them](#the-registers-of-its-own-from-the-two-states) |

## The reference: an STM32N6's Cortex-M55

`tests/armv7m-diff/run.py --suite tz --board n6` runs the suite of two halves
in the Secure state, from AXISRAM2 (`n6_tz.S`).

| suite | asked | differ, interpreted and under the JIT |
|---|---|---|
| `tz` (`tz*.c`): the RP2350's 4,637 questions, and `tz_v81.c`'s of what ARMv8.1-M adds and of the registers it has of its own | 6,306 | 0 |
| `sys`, from the Non-secure state behind a gate (`--behind-gate`) | 453 | 0 |
| `forms`, `f81`, `cases`, `mve`, `near`, `mem`, `scalar`, the same way | 16,447 | 0 |

2026-12-25. The answers are in `answers/m55-*.tar.xz` and ctest replays them
with no board, on both backends (`armv81m-tz-board-*`). Of `sys`'s 457 lines
four are left out by name (`--not stk-bus-svc` and three more): they are of
the moment at which a frame's bus error arrives, which
[armv81m.md](armv81m.md#what-it-answered-that-the-cortex-m33-does-not) says
is not modelled.

**`tz_v81.c`'s 1,511 questions found nothing the first time**, which vouches
for nothing. 27 faults put into the lines it is for were: 25 were found, one
showed that a question was not asked -- the unprivileged gate refused its own
caller, so the Secure stack it was to read never was -- and is found since.
The last makes no difference: which state's CP10 is looked at before a
return clears the FP registers.

### What it answered that the Cortex-M33 does not

| | Cortex-M33 | Cortex-M55 |
|---|---|---|
| r0 to r3, r12 and the flags as a Secure handler begins | as they were | zero, as for a Non-secure one |
| r4 to r11, once they are in a frame, to a Secure handler | zero | as they were |
| the FP registers once saved | zero | as they were, unless FPCCR.TS makes them Secure |
| a frame refused by the bus | the exception, then nothing | the exception, and the bus's error pending, which goes first if it outranks it |
| a vector that cannot be fetched | FORCED beside VECTTBL | VECTTBL alone |
| a return with something pending | reads the pc and xPSR first | takes it at once |
| a return refused among r4 to r11 | none of them loaded | those before it are |
| EXC_RETURN's bit 1 | refused if set | not looked at |
| the pages TT calls the asker's own | by the page | the megabyte at `0xE0000000`, all of it |
| the fault address registers | the one that is BFAR too follows the core's accesses | all keep what they have |
| `ICSR.VECTPENDING` to the Non-secure state, of a Secure interrupt | its number | 1 |
| `BXNS` and `BLXNS` of sp or the pc | run | UNDEFINSTR |

`SG` from Thread mode reads the word on top of the Secure stack it would use
**whether or not CCR.TRD is set**: one that cannot be read refuses the gate.
With TRD it refuses the main stack always, and the process stack where that
word is an exception frame's signature.

### The registers of its own, from the two states

36 of them written from the Secure state and from the Non-secure one with
AIRCR.BFHFNMINS clear and set (`tz81-own`, 2027-01-01):

| | Secure | Non-secure, BFHFNMINS set | and clear |
|---|---|---|---|
| RAS's record, `RFSR`, and the page at `0xE001E000` | seen | seen | zero, and writes ignored; but `ERRDEVID` and `CFGINFOSEL` |
| its error banks, its direct access to the caches, the gates of the two memories | seen | zero | zero |
| `ACTLR`, one each | `0803FCFC` can be written | `0803DCFC` | `0803DCFC` |
| `CPPWR`, which is one | both bits of a coprocessor | the first, unless the second is set | the same |
| the performance counters | seen | seen | seen |

`SE_CALL_S` and `SE_CALL_NS` count an SG that opens and a BLXNS that leaves, and
neither an SG met in the Secure state nor a BXNS (`tz81-counted`).

**What these hold on the part is the part's own history**: errors in the banks, and in
RAS a record of one, while which the address beside it cannot be written. The suite clears
the record first, and prints of the banks only what it wrote.

## The JIT

[armv81m.md](armv81m.md#the-jit)'s and
[armv8m-tz.md](armv8m-tz.md#the-jit)'s together. Each had its own reason to
stop a block, and one was in only one of them: a store to FPCCR changes
whether a vector instruction finds its FP context made, which a block is
translated for, and TrustZone's registers are a second copy of that write
that did not stop the block. `fuzz-armv81m-tz-jit` found it in its first
minute, from a seed of `armv81m`'s
(`regressions/armv81m-tz-jit/fpccr-written-mid-block`).

## Guests

`armv81m-tzone` is `armv8m-tzone`'s source for the Cortex-M55, whose gates
GCC writes with FPCXT, `VSCCLRM` and `CLRM` where the M33's clear a register
at a time. It
retires 282,452 instructions for 333,847.

## Measured

2026-12-25, RelWithDebInfo, host cycles an instruction, each beside the core
it is made from on the same day: CoreMark in the Secure state all along, the
checksums and the counts the same.

| CoreMark | F746, JIT, x200 | interpreted, x40 | N6, JIT, x200 | interpreted, x60 |
|---|---|---|---|---|
| **ARMv8.1-M with TrustZone** | 11.76 | 182.3 | 15.37 | 203.3 |
| ARMv8.1-M | 10.58 | 162.8 | 14.57 | 186.2 |
| ARMv8-M with TrustZone | 10.55 | 172.1 | | |
| ARMv8-M | 9.82 | 152.6 | | |

200 iterations are a third of the 600 that [armv81m.md](armv81m.md#measured)
gives, so more of each figure is the translator's own work. The second state
costs what it costs ARMv8-M: about 10% in translated code, 12% interpreted.

`armv81m-tzone` takes 0.35 s translated and 0.42 interpreted on the F746, 0.13
translated on the N6, whose own Cortex-M55 it is a model of there. `vloops` at
100 rounds on the N6 is 184.3 cycles an instruction for 158.1 without: it is
scalar floating point for the most part, stepped, and each such instruction asks
which state owns the FP context.

With a code buffer of 32 KB CoreMark x250 took 41.7 s on the F746 by the
host's clock, past the cycle counter's wrap, through 681 compactions and
35,772 translations; its checksums were right.

## Fuzzing

`fuzz-armv81m-tz-jit` and `fuzz-armv81m-tz-mpu`
([fuzzing.md](../fuzzing.md#armv81-m-with-trustzone)).
