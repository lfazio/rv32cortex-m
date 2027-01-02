# The ARMv8.1-M frontend

ARMv8.1-M Mainline as a Cortex-M55 has it: Helium (MVE, integer and
floating point), the low-overhead loops and their tail predication, and an
FPU in half, single and double precision -- without the Security Extension.
It is **a third core over the ARMv7-M frontend's sources**, as
[ARMv8-M](armv8m.md) is the second: what the M33 adds to the M7 this one
has as well, and what is its own is behind `armv7m_is_v81(c)`, a constant in
a build with no other Cortex-M. [armv7m.md](armv7m.md) describes everything
shared.

```sh
cmake -B build/m55 -DEMU_PLATFORM=host \
      -DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV81M=ON
cmake --build build/m55
./build/m55/emu-host --frontend armv81m --jit build/m55/guest/armv81m-vloops.bin
```

**`--frontend armv81m` has to be said** in a runner with another Cortex-M in
it, their ELF machine number being the same. The image is at `0x0800_0000`
and the RAM at `0x2000_0000`.

| Area | State |
|---|---|
| Everything ARMv8-M's frontend has | implemented |
| DLS, WLS, LE, DLSTP, WLSTP, LETP, LCTP, VCTP | implemented |
| CSEL, CSINC, CSINV, CSNEG, CLRM, the long shifts, `VLDR`/`VSTR` of system registers | implemented |
| MVE: 198 encodings of 147 operations, VPT blocks, ECI | implemented |
| Scalar half, single and double precision | implemented (`armv81m_fp.c`, over SoftFloat) |
| PMSAv8 with PXN, 16 regions; 208 interrupt lines | implemented |
| The branch-future instructions (BF, BFX, BFL, BFCSEL) | NOPs, as the M55 has them |
| Pointer authentication | absent: the M55 has none |
| The Security Extension, and what is only its: VLLDM, VLSTM, VSCCLRM, FPCXT | absent: UNDEFINED, as in the M55's Non-secure state. With it: [armv81m-tz.md](armv81m-tz.md) |
| The performance counters | implemented, but for their interrupt: [below](#the-performance-counters) |
| RAS, the registers of the caches, of the tightly coupled memories and of the power | [as registers](#the-registers-of-its-own): nothing comes of what is written in them |
| The ETM, the DWT's comparators and the ITM | the M7's ([trace.md](../trace.md#stage-5-the-etm-and-the-formatter)), with [what the M55 does otherwise](../trace.md#the-cortex-m33s-and-the-m55s), asked of the N6 |
| The DWT's comparators of an access's address or value, and of ranges | [the M55's own](../trace.md#their-dwts-comparators), asked of the N6 |
| The FPB, DebugMonitor and its steps | the M7's, with [what the M55 does otherwise](armv7m.md#breakpoints-and-debugmonitor), asked of the N6 (`dbg.c`) |

## Where it is

| file | what |
|---|---|
| `armv81m_decode.c` | which MVE instruction a word is, and which should-be bits do not matter |
| `armv81m_mve.inc` | the table: **written by `scripts/mve-table.py`**, which also makes the harness's cases; ctest `mve-table` holds one to the other |
| `armv81m.c` | the scalar instructions, the loops, the coprocessor space |
| `armv81m_mve.c` | the vectors |
| `armv81m_pmu.c` | the performance counters, RAS, and the page at `0xE001E000` |
| `armv81m_fp.c` | floating point in three widths |
| `armv81m_ir.c` | the translator |
| `armv81m_disasm.c` | the text, held to binutils by ctest `mve-disasm` |

A word is looked for among the rows that five of its bits leave: about eight
of the 198 for a vector instruction, three for a scalar floating-point one,
which is none of them. All of the table was read for each at first, and on
the N6 that was 15% of the vector loops' time.

## The reference: an STM32N6's Cortex-M55

`tests/armv7m-diff/run.py --board n6` runs the harness from AXISRAM2 in the
Non-secure state, behind a Secure stub. The part answers for itself in
places, which the harness has to keep out of the way: an access to its
external memories never ends, one to a Secure alias is a SecureFault, and
DTCM nobody has written is an ECC error.

| suite | asked | differ, interpreted and under the JIT |
|---|---|---|
| `sys`: `sys.c`, `sysret.h`, `sys8.h`, and `sys81.h`'s of what is this core's alone | 457 | 0 |
| every form, with one field at a time made wrong (`forms.py`, `forms81.py`) | 4,874 | 0 |
| `mve` (`mvegen.py`): each row many times over, inside loops and VPT blocks, its accesses running off the end of memory | 16,824 | 0 |
| the same with one bit wrong that tells a row from another (`near`) | 4,345 | 0 |
| the scalar floating point the M33 has not | 4,800 | 0 |
| `raw`: random words of the coprocessor space | 6,000 | 0 |
| `cases`: ARMv7-M's generated instructions | 2,500 | 0 |
| VIWDUP and VDWDUP given any two numbers (`mvegen.py --ramps`) | 18,884 | 0 |
| `pmu`: what the performance counters count, and how the registers of the last two sections below answer | 1,084 | 0 |
| `swo`: the DWT, the ITM and the TPIU ([trace.md](../trace.md#their-dwts-comparators)) | 2,585 | 0 |

2026-12-24, `pmu` and VIWDUP's on 2027-01-01, and `swo` the day after. Eleven runs are kept with their answers
(`answers/m55-*.tar.xz`, 23,073 of them) and asked by ctest on both backends, `armv81m-board-*`. The
decoder and the interpreter are held equal over the encodings the three
cores share, 259,385,344 of them (`test_decode_agrees_on_undefined`).

### What it answered that the Cortex-M33 does not

| | Cortex-M33 | Cortex-M55 |
|---|---|---|
| should-be bits | ignores all but five | ignores four of those as well (`armv81m_canonical`), and every one of the new instructions' |
| `REV`, `CLZ`, `RBIT` whose two copies of Rm differ | runs | UNDEFINSTR where the unused one is sp or the pc |
| a store into no memory | precise | imprecise, as on the M7: a frame's and the lazy save's too |
| the order a frame is pushed in | the pc and xPSR first | r0 upwards, to the first word refused |
| a return with something pending | reads the pc and xPSR first | takes it at once |
| the FP registers as a return stops | zero, unless CP10 is refused | zero if any had been loaded |
| a byte or halfword of a system register | keeps the other bytes, but in the MPU, the SAU and FPCAR | zeroes them |
| FPSCR's bits from a frame | `F7C0009F` | `FFCF009F` |
| the interrupt lines | 64 by ICTR | 208 implemented, of which the part wires 195 |

And of what is new:

- **A vector access is done two beats at a time**, or one where each beat has
  addresses of its own. One that faults partway has stored or loaded what
  came before, and says so in ECI, which the exception stacks.
- A vector load cannot name the pc for its base, nor sp for one it writes
  back.
- A VPT inside a VPT block is not predicated by it. The moves between a lane
  and a general register, and VLD2 to VST4, run there unpredicated and the
  block stays where it is.
- `VLDM` of more registers than there are moves those there are, and the base
  by the low six bits of its length.
- An encoding that only the Secure state has is UNDEFINSTR with the FPU off,
  where every neighbour of it is NOCP.
- A write to CCR is not seen by the next instruction without a barrier: a
  divide by zero straight after `DIV_0_TRP` was set did not trap.
- **VIWDUP and VDWDUP given what the manual forbids** -- an offset that is no
  multiple of the step, or past the end -- make half of the ramp at once from
  the offset that half begins at. How many steps there are to the end is looked
  at in its low four bits alone; the size comes off at that step, and again a
  whole size further, which is given up where the offset was past the end and
  the end is near (`ramp`, `armv81m_mve.c`). Not asked: one that an exception
  had stopped halfway through a half.

**One of its answers is not modelled**: *when an imprecise error comes*. A
frame pushed over the end of memory pends a BusFault, and whether that is taken
before the handler of the exception or after changed with where the linker had
put the same test. The model has one order, the M7's: the exception, then the
fault.

A branch to `0xF0000000` is refused by the part with nothing in CFSR because it
is a SecureFault: that is the Security Extension's, and the frontend that has
it agrees ([armv81m-tz.md](armv81m-tz.md), `tz-no-code`).

### The performance counters

Eight of 16 bits, and `PMU_CCNTR`, which is the DWT's `CYCCNT` by another name
and with a second pair of enables. **What each event counts was asked of the
part** (`pmu.c`), an instruction or a few at a time, one of each row of the MVE
table in each size among them, and it is not always what the name says:

- An instruction that its IT condition skips is retired; one that faults is not.
  A load, a store or a return that is skipped is none of those.
- A load into the pc is a branch and no load, **unless at least two other registers
  are loaded with it**: then it is both. An ISB is a branch, immediate and
  taken. `LE` is no immediate branch, and DLS, LCTP and the branch-future
  instructions are branches.
- `POP {pc}` and `POP {r4, pc}` count as a return **only where they are skipped**, and
  `POP {r4, r5, pc}` always. Without writeback none is one.
- PLD, TT, a store that the exclusive monitor refuses: load, load, nothing.
- VMLA is no multiply-accumulate and VRMLALDAVH no reduction. A widening
  VSHLLI by 0 (VMOVL) is no integer operation, nor are VMOVN, VPSEL and VMULLP.
- `VLDRW`, `VSTRD` and their kin by a vector of addresses **with writeback**
  are vector instructions and no loads or stores at all.
- An access of a vector is unaligned by half a vector: of halves of four bytes,
  an address 1 to 3 past a multiple of eight is, and 5 to 7 is not.
- `MVE_PRED` counts the halves of a vector that lost a byte to a VPT block or a
  loop's tail, up to two an instruction; and VMOV to a lane has always two.
- With `PMU_CTRL.FZO`, one counter that has overflowed stops the others, and not
  the cycles; nor do the cycles, overflowing, stop them.
- A byte or a halfword written zeroes the rest of the register.

`INST_RETIRED` and `CPU_CYCLES` are counted by the number, and translated code runs on
under them; a cycle is an instruction, as everywhere here. Any other event has each
instruction looked at before it is run, so **the JIT stands aside while one counts**
(`test_armv81m_pmu.c`).

They count 0 here: what is of the pipeline, the memories and the caches, the debug
and trace units' events but the DWT's matches, and `LE_CANCEL`. Returns are all
counted, where the part leaves out those it had predicted.

An overflow whose interrupt is on (`PMU_INTENSET`) pends DebugMonitor, with `DFSR.PMU`,
where DEMCR.MON_EN is set, and waits if it cannot be taken; with MON_EN clear it sets its
flag and nothing more (`pmu-*`, [dbg.c](armv7m.md#breakpoints-and-debugmonitor)). The
counters that are kept by the number are told when the first of them will overflow, so
that a run is cut there and translated code still runs under them
(`armv81m_pmu_until`).

### The registers of its own

| where | what |
|---|---|
| `0xE0005000`, `ERR*0` | one record, with no error in it; its address can be written |
| `RFSR`, `ACTLR`, `CPPWR` | kept, in the bits that the part keeps. Coprocessor 11's bits of CPPWR are 10's |
| `0xE001E000`: `MSCR`, `PFCR`, `ITCMCR`, `DTCMCR`, `PAHBCR`, `CPDLPSTATE`, `DPDLPSTATE`, `EVENTMASKA`, `CFGINFOSEL` | the same, with the STM32N6's values out of reset |
| the same page: the error banks, the direct access to the caches, the gates of the two memories | the Secure state's alone ([armv81m-tz.md](armv81m-tz.md)) |

Nothing comes of any of it: there is no cache and no error to record, and a memory
that `ITCMCR` turns off is there still.

## The JIT

LTPSIZE, whether a VPT block is open, and whether a floating-point
instruction would find its unit on and its context made are **in a block's
context** (`ARMV81M_CTX_*`), so that a block's code asks none of it. An
instruction that changes one leaves by a jump to the block for the other
context; one the translator gave to the interpreter is asked afterwards
whether it did (`a7_ir_step81`).

- Lowered to the IR: the loops, CSEL and its family, CLRM, the long shifts by
  a constant, VMOV between a vector's words and general registers, VCTP and VPNOT.
- **On a Cortex-M55 a vector instruction is itself** (`as_it_is`, `access`): 118 of the
  table's operations, whatever they compute, and the accesses of successive addresses, which
  may widen, narrow or interleave. The block says which bytes each may write, from a loop's
  tail and a VPT block's P0, and nothing else
  ([backend/thumb2.md](../backend/thumb2.md#the-guests-own-floating-point)).
- On a host without them, the IR's own vectors do what they can outside a VPT block: the plain
  loads and stores, the integer arithmetic and logic, shifts, constants, VCMP and VPSEL, and the
  sums across a vector. The rest is the interpreter's function, called with the decoding
  done: the saturating ones, floating point, everything in a VPT block.
- **A VPT block is made with the instruction that opens it**, as an IT block is: which members
  are left of its masks is known then, and VPR is written behind each, where an
  interrupt or a fault looks for it. Where fewer instructions are left of a block
  than it may need, it is the next one's (`A7_MAX_GROUP`).
- The scalar floating point as on the other two cores, in its three widths
  ([armv7m.md](armv7m.md#the-scalar-floating-point)).
- A step of the interpreter: the accesses that gather and scatter, and an access
  that is not aligned or not in RAM.

The report after a run names them (`-- armv7m translator`).

**`vecmix.py` is what holds it**, [`fpmix`](armv7m.md#the-scalar-floating-point)'s for
vectors: every encoding of the table that computes, in rows, in VPT blocks and in
tail-predicated loops, between scalars in the same registers and accesses of every kind,
some of them written back, not aligned or refused. Nothing in it says what an answer is:
the board's are each instruction alone, in `tests/armv7m-diff`, and here the two backends have to
agree: 160 blocks on the host (`guest-armv81m-vecmix-both`), and 192 more, in six images, translated
on the N6 and interpreted on the host, none differing. `test_armv81m_native.c` asks the
table: each operation is run from two states that agree only in the registers that its shape
says it reads. It found FPSCR missing from the conversions of fixed point, which the last
three seeds on the N6 that differed had been about.

The IR's vectors are on the F746 loops of an element at a time, and on x86-64 SSE
([backend/thumb2.md](../backend/thumb2.md)).

## Guests

Those of ARMv7-M, built `-mcpu=cortex-m55`, and `armv81m-vloops`: 39 loops in
C, in three images -- GCC with Helium, GCC without, and clang, which
vectorises nearly all of them where GCC 15 does about fifteen. The two with
vectors have to print the third's sums (`guest-armv81m-vloops*`).

## Measured

2026-12-25, RelWithDebInfo, host cycles an instruction, on the F746 at 216
MHz with a 96 KB code buffer and on the N6, whose own Cortex-M55 it is, with
128 KB. The interpreted runs retire as many instructions as the translated
ones and print the same sums.

| | F746, JIT | interpreted | N6, JIT | interpreted |
|---|---|---|---|---|
| CoreMark, x600 and x60 | **9.88** | 162.6 | **13.84**; 13.20 on 2027-01-02 | 187.8; 186.7 |
| `vloops`, 4 rounds, GCC with Helium | 112.7 | 252.9 | 87.7 | 250.8 |
| the same without Helium | 107.7 | | 78.4 | |
| the same by clang | 132.4 | | 124.1 | |

CoreMark has no vector in it, and is as fast as on the other two cores
(ARMv7-M 9.87, ARMv8-M 9.82, the same day). An instruction of `vloops` with
Helium does more than one without, so its rows are not to be read down.

**Four rounds measure the translator.** At 100 (`-DVLOOPS_ROUNDS=100`) on the
N6 the blocks are made once and the three images can be compared by time:

| `vloops`, 100 rounds, N6, JIT | time | instructions | cycles each |
|---|---|---|---|
| GCC with Helium | 3.44 s | 13.51 M | 152.3 |
| GCC without | 3.47 s | 15.33 M | 135.3 |
| clang with Helium | 3.54 s | 7.52 M | 280.4 |

The same time three times. The first was profiled: 8.8% of it is translated
code, and nearly all the rest **the scalar floating point**, stepped by the
interpreter for about 1,000 cycles an instruction.

Translated since 2027-01-01, and the vectors run as themselves since 2027-01-02, against
the commit before both (4c8b72af):

| `vloops`, 100 rounds, N6, JIT | before | the scalars | and the vectors | cycles each |
|---|---|---|---|---|
| GCC with Helium | 3.51 s | 0.78 s | **0.48 s** | 21.0 |
| GCC without | 3.59 s | 0.48 s | **0.49 s** | 19.1 |
| clang with Helium | 3.33 s | 2.24 s | **0.55 s** | 44.1 |

With the scalars alone Helium lost: each vector of floats was a call of the
interpreter's function. Those gone, it was 1.26 s and 14% of it translated code; most of the
rest were the accesses that widen, interleave or are in a VPT block, a step each, and those gone
it is 0.55. What is left is spread thin: 29% of it translated code, the console, and 58,000
conditional returns (`poplt {pc}`), which the translator gives to the interpreter. An instruction with Helium does more
than one without, so the last column is not to be read down: the first two images do the same
work in the same time, as they did at 3.5 s.

Two things the figures found. The decoder looked through its 198 rows for
each word that is not a vector instruction, a scalar floating-point one among
them, 15% of the time on the N6; five bits of the word choose the rows now
(`vloops` interpreted, 291.4 to 271.1). And GCC had left the interpreter's
`step` out of the run loop, in flash, for this core alone: forced into it,
CoreMark interpreted went from 229.2 to 162.6 on the F746 and from 211.3 to
187.8 on the N6 (`STEP_INLINE`).

## Fuzzing

`fuzz-armv81m-jit` writes vector programs where random words hardly ever are
one, and starts them in a loop's last turn, in a VPT block or with beats
already done; `fuzz-armv81m-mpu` is ARMv8-M's with sixteen regions, PXN and
imprecise stores ([fuzzing.md](../fuzzing.md)).
