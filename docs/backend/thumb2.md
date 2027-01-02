# The Thumb-2 backend

`src/backend/thumb2/` — ARMv7E-M, which is the whole point of the
project: the emulator's own host is a Cortex-M.

It is a lowering of the shared IR and nothing else. `encode.c` spells
instructions, `ir_lower.c` turns one IR block into one host block, and
neither knows what guest it is working for: everything guest-specific
arrives through `emu_ir_target_t`. All four frontends reach it through
the one macro in `src/emu/emu_ir_jit.c`.

| frontend | run on a board under this backend |
|---|---|
| RV32 | yes — `isatest` (748 checks, every B instruction among them), CoreMark, `bench`, on the Nucleo-F746ZG |
| PowerPC e200z7 | yes — `alu`, `sys`, CoreMark, crypto and 600 generated cases, on the F746 |
| G4MH | yes — its small guest on the F746, the board and the host agreeing to the digit; three-PE `smp.bin` on the N6, its line exactly the model's |
| ARMv7-M | yes — all eight guests, both backends, on the F746, each with the host's retired count ([../frontend/armv7m.md](../frontend/armv7m.md#firmware)) |

---

## How it is checked

**It compiles only for ARM**, so the architecture suites, the guests and
the frontends' fuzzers say nothing about it: they run x86-64's. Validate by
flashing a guest and reading the UART. That has caught real defects that
every host suite passed: an inlined store that skipped the LR/SC
reservation break, a `CMP` that assembled as a different instruction, a
shift by zero that assembled as a shift by 32, and a compaction that
moved blocks with their chained jumps intact (below).

**One block at a time, it is a guest's work on the host** (2026-12-31,
`scripts/ir-guest.py`): fuzz-ir's inputs, the IR's passes, the register
allocator and this lowering are compiled for a Cortex-M as `ir-board.sh`
does, and run by our own emulated one -- the M7, the M33, and the M55, whose
image has the lowerings to Helium. Each input is interpreted as it was built
and after the passes, lowered, and what was emitted is *run*, by the
frontend's interpreter or by its JIT. Three ctests replay the regressions,
with 400 drawn inputs beside them (`ir-guest-m7`, `-m33`, `-m55`);
[../fuzzing.md](../fuzzing.md#the-same-replay-with-no-board) has what it
found and what it cannot. What it leaves to a board is what is between
blocks -- the dispatcher, chains, the cache's maintenance -- and time.

The *encoders* are a different matter, and are checked on a host twice:

- `scripts/t2-check-encodings.sh` compiles `encode.c` for the host —
  it is plain C that writes bytes — and compares what it emits with
  `arm-none-eabi-as`. `scripts/check-thumb2-vfp.sh` does the same for
  the FP forms.
- `tests/guest/armv7m/t2exec.c` compiles the same encoder into a
  Cortex-M guest, emits instructions into guest RAM and **branches to
  them**, on the ARMv7-M frontend. That frontend exists because of this.

Neither reaches `ir_lower.c`'s decisions — which registers, which
frame slot, which branch gets patched. `ir-guest.py`'s replay does.

**`emu_ir_can_lower` answers yes by default, and every yes is a
promise.** It has been broken three times, each found when a frontend
started asking: the rotations and the four value bit operations, then
the memory bit operations (`EMU_IR_BITOP_*`), which `lower_one` has never
lowered, then CLMUL and AESSB, which an M7 has no instruction for. G4MH
emitted the bit operations anyway and lost each block containing one at
emission; RV32 believed the yes for `clmul`, which GCC makes of
CoreMark's CRC loops, and CoreMark under the JIT was 32% slower here
with 910,195 instructions interpreted. Every operation `lower_one`
refuses is named now -- SELECT and POPCNT too, which nothing asks about
yet -- and a refusal of a promised one is counted and printed as
`unkept` ([../jit/README.md](../jit/README.md)), so the next one shows in
the run's own report.

## Registers and the frame

| | |
|---|---|
| `r4` | the `emu_cpu_t` pointer, callee-saved so it survives a helper |
| `r5` | the retired count the block returns |
| `r11` | the guest-RAM window's host address, loaded at the chain entry of a block with an inlined access ([below](#the-ram-windows-address-in-r11)) |
| (literals) | `t2_mem_stub`, the slow path every load and store shares, and `t2_ibtc_stub`, where a marked computed exit goes ([jit/README.md](../jit/README.md#computed-jumps-the-stub-emu_jit_ibtc)), each `LDR r12, =stub` then `BLX`/`BX r12`; the IBTC stub returns with `pop {r4-r11, pc}`, which is why every block's save set is the same, and `emu_ir_lower` checks it before sending an exit there |
| `sp` | the temp frame: every IR value has a home in it |
| `r0`–`r3`, `r12` | scratch, and the AAPCS argument registers |
| `r6`–`r10` | handed out by `emu_ir_regalloc`, on top of the frame |

**The guest register file stays in memory.** A guest register is one
`LDR.W`/`STR.W` off `r4`, and guest state is coherent at every point a
fault can be taken — a trap, an interrupt or a debugger read needs no
unwinding. Data processing and memory access use the 32-bit forms
throughout: allocated registers are frequently above `r7`, and a 16-bit
encoding handed one does not fail.

A **register cache** in `r8`–`r10` was built and measured **15.5%
slower**. Reads per block said it should win; it did not, because a
cached read is `MOV` where an uncached one is `LDR` — one instruction
either way — while write-through adds an instruction per write and three
more registers hit every PUSH/POP. The histogram that would have
predicted this exists now (`EMU_JIT_HOT_REG_STATS`): 88–93% of (block,
register) pairs are referenced once or twice, and pinning breaks even at
two.

The **register allocator** is a different thing and does pay, but only
when the value is used *in place*. The first version routed allocated
temps through `ld_operand`/`st_slot` exactly as x86-64 does and measured
worse: 6040 translations against 5943, 894 compactions against 828, and
410 buffer overflows where there had been 309. On x86-64 that
substitution turns an eight-byte `[rsp + disp32]` into a three-byte
`mov`; on Thumb-2 `LDR.W` and `MOV.W` are four bytes each and it is pure
cost. Computing *into* the allocated register is what pays, and pays more
than on x86-64, because Thumb-2 is three-address: an ADD with both
operands and its destination allocated is **one** instruction where the
frame needs four.

## Encoding hazards

An encoder whose wrong answers are other valid instructions needs its
**boundary** values tested, not its typical ones. Three defects, all at
an end of a range, none of which computed a wrong answer that any test
was looking at:

- **A register that does not fit assembles as a different instruction.**
  The 16-bit `CMP`/data-processing form encodes r0–r7;
  `emit_dp_reg(DP_CMP, R8, R1)` set a bit belonging to `rm` and became
  `CMP r0, r1`, so the loop cap never applied and chained loops ran
  unbounded — 3700 guest instructions per block entry where 64 was
  intended. It looked like extra throughput and was the interrupt-latency
  bound being thrown away.
- **`imm5 == 0` does not mean "no shift", and only `LSL` reads it that
  way.** `LSR #0` **is** `LSR #32`, `ASR #0` is `ASR #32`, `ROR #0` is
  `RRX`. RISC-V spells a move as `srli rd, rs, 0`, which assembled as a
  shift by 32. Rewriting the type to `LSL` is the fix; *skipping* the
  emit is not, because `rd` and `rm` differ and the move still has to
  happen. Invisible to x86-64, whose `shr r32, 0` is a genuine no-op.
- **Branch range is a silent cliff.** Loop chaining was once emitted only
  when the back edge fitted the 16-bit conditional branch (±254 bytes); a
  larger block stopped chaining rather than widening the encoding,
  costing 2.4× on the loops that crossed the line. Every branch this
  backend emits is the wide form now.
- **A VFP register's low bit sits apart from the rest, in a field of
  its own.** `t2_vfp3` put the destination's (D) at bit 6 of the second
  halfword, which is `sub` -- VADD with an odd destination was VSUB into
  the even register below. Every caller passed s0 until the vector
  lowering wanted more; `t2-check-encodings.sh` now asks the assembler
  with odd registers in all three fields, and the old placement fails
  it.

## The DSP operations in the IR

`EMU_IR_SMUL16`, `EMU_IR_QADD` and `EMU_IR_QSUB` (2026-12-04), which
PowerPC's SPE halfword lanes are built from
([frontend/ppc.md](../frontend/ppc.md#the-halfword-lanes-as-dsp-operations)),
are one instruction each here: `SMUL<x><y>`, the halves from the aux,
and `QADD rd, rm, rn` and `QSUB` -- whose operands the assembler orders
`rm, rn`, not as `SMUL`'s (`t2_qadd`, `t2_qsub`, held to the assembler
by `t2-check-encodings`). Both saturating forms set the sticky Q flag,
which no block reads without writing it first: the vector clip and the
DOT16 kernel both `MSR APSR_nzcvq` before theirs, and frontends do not
share blocks. On the board their test is fuzz-ir's corpus replayed by
`scripts/ir-board.sh`, the inputs that build one of the three.

## The guest's vector registers: the DSP extension

`EMU_IR_VOP` (an operation on whole guest vector registers, in the cpu
state) is lowered a word at a time with the DSP extension's SIMD within
a register: vs2's word in r0, vs1's in r1 or the scalar in r12 --
masked to the element and repeated across the word by two `ADD ... LSL`
-- the operation, then vd's bytes past vl kept. r3 holds a 256-byte
window of ones then zeros, less vl's bytes, so each word's mask is one
LDR from it (unaligned, which the M7 reads from normal memory) and the
keep is `AND`, `BIC`, `ORR`. At 8 and 16 bits: `UADD8`/`UADD16`,
`USUB8`/`USUB16` (RSUB with the operands swapped), `USUB` or `SSUB`
setting GE by lane and `SEL` for the minimum and maximum, `SMULBB` and
`SMULTT` packed by `PKHBT` for a 16-bit multiply. At 32: the ALU, a
compare and an `IT` for the minimum and maximum -- NZCV written, which
no IR instruction here carries to the next. A shift by a scalar at 16
bits takes each halfword from its own bits and packs them by `PKHBT`:
left, the low one shifted in place and the high one moved down first;
right, by the count plus 16, which brings each from the top of a
register down -- four instructions a word ([below](#the-halfword-shifts-and-the-unsigned-clip));
by a vector, and at 8 bits, [the shifts at every width](#the-shifts-at-every-width).
No 8-bit multiply: the frontend's helper. The averages under
rnu are the halving add (`UHADD8`/`16`, `SHADD8`/`16`, which truncate)
plus each lane's lost bit, `(a ^ b) & 1`, added with `UADD8`/`16` -- a
lane cannot carry out -- and at 32 bits `(a | b) - ((a ^ b) >> 1)`; the
multiply-adds are `MLA` and `MLS` at 32 bits, vd's word loaded first,
and narrower ones keep the helper: the 16-bit product needs the
register vd's word is in. vecbench on the F746 74.29 to 48.21; the
replay 5,604 compared clean, and with the lost bit dropped 64 different.

`vwmacc` from signed halfwords is what this host has instructions for:
a source word holds two elements whose products go to vd's next two
words, `SMLABB` and `SMLATT` each accumulating into the word it
replaces. Both products are formed before either is kept, in r2 and lr
-- lr is free inside a block, since every block pushes it and nothing in
the sequence calls -- leaving r0 and r1 for the masks and the old words.
The encodings, lr and r12 in each position, were checked against the
assembler. vecbench 48.21 to 37.68; the corpus replay clean in both its
halves, and the high element multiplied by SMLABB 77 different.

The narrowing shifts and the signed clip to halfwords go a word of vd
at a time from two source words: shifted by r12, for the clip rounded
up through lr, and packed by `PKHBT`. The clip saturates with
`SSAT #16`, and **Q is its vxsat**: cleared first (`MSR APSR_nzcvq`), the
tail's inputs zeroed by the word's mask -- a halfword's 0xFFFF
sign-extended by `SXTH` and `ASR #16` -- before the SSAT so that only an
active element can set it, read after into the saturation word and
cleared again. NZCV go with it, which no IR instruction carries. The
unsigned clip keeps the helper: USAT reads its 32-bit input as signed.
vecbench 37.68 to 27.54; the replay 7,900 clean, and with the tail not
zeroed 16 different.

**The other rounding modes**: an average's from the halving add (the
floor) and the lost bit -- at 32 bits the floor is one `ADD` with
`LSR`/`ASR #1` of a ^ b -- rne adding lb & floor, rdn nothing, rod an
`ORR`; the signed clip's per element, rod ORing in `CLZ`-tested "a bit
shifted out was set", rne adding v[d-1] where the bits below or the
shifted value's low bit are set. **The corpus could not test the clip's
modes**: a random word shifted by a few bits saturates to 16, which
hides its rounding, and no input of 12,003 told rod from rdn there --
the rod mutant ran clean on all three slices, and fuzzing for 300 s at
an x86 mutant of the same case found nothing either. `vecround.c`
(ties, small values) printed the host's checksum on the F746, and
`c8878003` and `6a173d2c` with rod's ORR or rne's low bit dropped. The
average's rne made rnu, 13 and 8 different in the replay.

Masked (`EMU_IR_VOPM`), a word's mask bits go to lr: the mask
register's byte holding the word's first element, shifted and cut to
the word's 1, 2 or 4 bits, then spread to its lanes -- negated for a
word; for halfwords and bytes multiplied by 0x8001 or 0x00204081, which
puts each bit at its own lane's bottom, ANDed with 0x00010001 or
0x01010101 and multiplied by 0xFFFF or 0xFF. ANDed into the word's
tail mask, it keeps a masked-off element's old value as the tail does;
a merge is `BIC`, `AND` and `ORR` between vs2's word and the source.
The replay 8,658 inputs clean in two halves. With the byte spread's
multiplier a bit off, 72 different in the second half -- the first
half's count was lost: `ir-board.sh` printed sixty differing cases and
cut the summary after them, and prints it always now -- and with the
mask not ANDed in, 306 and 317.

The narrowing forms take the same mask, after the shifts, where r2 and
lr are free. The widening one (signed halfwords) has its products in r2
and lr, so each 32-bit element's bit is tested in place -- `LDRB`, `TST`,
and under `IT EQ` a `MOV` clearing r0, that word's tail mask. **The
corpus never reached it**: no input of 12,667 differed with the `MOV`
made a `NOP`, in any slice. `tests/guest/vecmask.c` did: the host's
checksum on the F746, `0e09b928` with the `NOP`. The narrowing mask
dropped, 9 different in the replay.

**The 16-bit multiply-adds and the unsigned widening ones** are lowered
too. A 16-bit `vmacc` family's products are each lane's low 16 bits,
signed or not the same: `SMULBB` and `SMULTT`, packed by `PKHBT`, added
or subtracted by `UADD16`/`USUB16`. They need lr, so a masked
operation's element mask now comes after the operation (before only for
the merge, which chooses by it) -- which a 16-bit one needed anyway, the
mask's expansion using r2 where d is. `vwmaccu`, `vwmaccsu` and
`vwmaccus` from halfwords extend each with `UXTH`/`SXTH` (low) or
`LSR`/`ASR #16` (high) and `MLA`, through whichever of r1 and r12 holds
no operand. The replay, 12,667 inputs, clean; the high product from the
wrong half, 11 different in a slice, the unsigned operand sign-extended,
2. The forms from and to bytes, which this paragraph called more
registers than a block has free, are below.

### From bytes and to bytes

Lowered on 2026-12-06, each by giving up something the halfword forms
keep a register for.

**The widening multiply-adds from bytes** -- all four signs, `.vv` and
`.vx`, masked or not -- take a source word's four elements as two pairs
of halfwords, the even bytes by `SXTB16` or `UXTB16` and the odd ones
by the same with `ROR #8`, multiply each pair by `SMULBB` and `SMULTT`
(`SMULTB` against a scalar), pack the products' low halves by `PKHBT`
and add them to vd's two words by `UADD16`. `SMUL` reads halfwords
signed, and an unsigned byte is a positive halfword, so one sequence
serves every sign. Four extended pairs and four products leave no
register for the tail's merge, and there is none: **an element that
must not change -- past vl, or masked off -- has its vs2 byte cleared
first**, by the window's mask at vs2's width ANDed with the mask
register's bits spread to bytes, so its product is 0 and the add
keeps vd's element. Twenty instructions a source word.

**The narrowing shifts and clips to bytes** go an element at a time: a
source halfword loaded extended (`LDRSH` for the arithmetic shift and
the signed clip, `LDRH` for the others), shifted and rounded in 32 bits
by the halfword forms' own sequence (`vop_narrow_word`), the count
mod 16 in r12 (vs1's byte for `.wv`, read before vd's byte is written),
saturated by `SSAT` or `USAT #8` -- exact here: the value fits 17 bits
and is never negative for `USAT` -- and stored by `STRB`. **The
saturation and the store go under `IT NE`** on the element's byte of a
word mask, the tail's and v0's, so an element not written cannot set Q
either, which is vxsat as for halfwords; nothing is zeroed and nothing
merged. Ten to twenty instructions an element, by mode. Where vd starts
at vs2, element e is written at byte e after the halfword at 2e is
read, and the ones still to be read are at 2e + 2 and above.

New encoders, `LDRH`/`LDRSH` and `STRB` with an immediate, `SSAT` at
any width and `TST` with a modified immediate, are
`t2-check-encodings`' (163), as are the sequences with r12 and lr in
them and `ITT NE` around a conditional `SSAT` and `STRB`.

**On the N6 it also reaches Helium's byte clips, for the first time.**
`emu_ir_can_lower` answers by operation, and a clip's mode is in imm,
where it does not look: it may promise a form only if some path lowers
it at every mode. Helium has the clips at rnu and rdn alone, and the
DSP path had no byte forms, so a byte clip was the helper's on the N6
at every mode, and Helium's byte clips (faf9079), described as lowered,
had never run. Now the DSP path covers rne and rod: Helium takes the
unmasked clips at rnu and rdn, and the DSP path the rest and every
masked form.

**Checked on both boards.** `vecops` -- the four widening forms and the
eight narrowing ones at e8 under m1 and m2, masked forms among them,
each `vxrm`, vl at its edges -- prints the host's 36 checksums on the
F746 and the N6. Nine mutants on the F746 each change exactly the 8
lines those groups print and no other: the third product from the
wrong halves, the tail's bytes not cleared, the scalar extended with
the wrong sign, the mask not ANDed in; `SSAT #9`, the signed source
loaded unsigned, the count mod 32, the mask not ANDed in, and an
unconditional `SSAT` beside the conditional one -- which changes no
value, only Q, for an inactive element. On the N6, `SSAT #9` changes
all 8 lines -- rne and rod, and the masked clip at every mode -- and
Helium's byte clip one low at its maximum the 4 under rnu and rdn
alone, which is the routing above. fuzz-ir draws both forms, x86-64
lowering them, and the corpus replays through them on the F746 with
none of 25,294 inputs differing (25,153 compared); through the replay,
the widening's mask not applied differs in 202 inputs, and the
unconditional `SSAT` -- vxsat alone -- in 6.

**What it is worth**: vecbench has neither form, so a kernel was added
that has both, `blend` -- an 8-bit alpha blend, two `vwmaccu.vx` from
bytes and a `vnclipu.wi` back -- behind a bit its default leaves out
(`-DVECBENCH_ONLY=0x100`), so that the default's figures stay
comparable. At 2,000 rounds, host cycles a guest instruction, the
checksum the host's on each side:

| | before | after | wall clock |
|---|---|---|---|
| F746 | 664.18 | 57.28 | 10.41 s to 0.89 s |
| N6 | 308.17 | 31.14 | 1.76 s to 0.18 s |

The N6's before is Helium's widening and the helper's clip. The
default vecbench translates byte-identical code (61,388 bytes on the
F746, 45,292 on the N6) with every counter the same: the F746 at 4,000
rounds 15.30 to 15.24; the N6 at 400 rounds 16.04 to 16.16, 15.99 to
16.09 and 15.96 to 16.07 at three layout pads, and at 4,000 14.72 to
14.82. A PC profile of each (40,000 rounds) puts the difference inside
translated code, no emulator function's share moving; what moved is
`.text` and `.rodata` past the new code, 3,376 bytes, which a pad --
moving everything together -- cannot reproduce. Recorded, not chased.

### The compares into a mask

`EMU_IR_VCMP` (2026-12-12): `vmseq` to `vmsgt` into a mask register,
each active element's bit below vl, the rest of vd kept. A word of
vs2's group at a time, against vs1's word or the scalar repeated
across the word's lanes. At 8 and 16 bits a lane-wise subtraction sets
the GE flags, which are the comparison: `USUB8`/`USUB16` for a >= b
unsigned, `SSUB8`/`SSUB16` signed, one way round or the other, and for
EQ and NE `0 >= a ^ b` unsigned, lr holding the 0. `MRS` reads them,
and the lanes' GE bits -- 19:16 at 8 bits, 17 and 18 at 16 (GE[1] and
GE[2], one of each pair) -- go to their place in r2 by an `AND` and an
`ORR` with a shift (`t2_orr_shift`, new); LT, NE and GT are the
complements of GE, EQ and LE, so r2 is inverted once its word is
complete. At 32 bits a `CMP` and the element's bit ORed in under `IT`.
Five or six instructions a source word.

**A word of vd is written once its elements are read**: the bits below
vl are `~(-1 << usat(vl - 32j))` -- an `LSL` by 32 or more gives 0, and
`USAT` keeps a negative count from wrapping -- ANDed under a mask with
the mask register's word j, which lines up with vd's bit for bit;
`(old & ~bits) | (cmp & bits)`. vd may be the mask register, or the
first register of either source's group, which holds the elements of
word j and none past it when word j is written; the IR states it
(`emu_ir.h`) and the translator holds to it, leaving any other overlap
to the helper.

**Checked on the F746**: `t2-check-encodings` (185, the subtractions,
`MRS`, the shifted `ORR`, `ORR` under `IT LO` and `IT GT`, the keep's
`USAT`, `LSL` by a register and `BIC`); `tests/guest/veccmp.c` --
every compare and form at e8 from mf2 to m8, e16 and e32, plain and
masked, vd at v24, v0, vs2's first and vs1's first -- prints the host's
eleven checksums. (It had vd inside vs2's group too, reserved and
computed by the interpreter then; refused since 2026-12-23,
`probes/vec-overlap.S`.) Eight mutants each change exactly their lines: the GE bit's
place at 8 bits the five e8 groups, at 16 the three e16, LE made LT at
32 the three e32, lr not 0 the eight at 8 and 16, the mask ignored all
eleven, the second word of vd misplaced the three groups with one
(e8m4, e8m8, e16m8), no complement at 16 bits the three e16, and a
shift one place off where a word's bits move left the four whose bits
reach past GE's (e8m2, e8m4, e8m8, e16m8). The corpus replay, with
1,264 compares fuzz-ir drew, is in [validation.md](../validation.md).

### What is done with a mask, and the compares of floats

2026-12-23, the last of what a loop with a condition spells: the eight
mask logicals, `vcpop`, `vfirst`, `vid`, `viota` and the six
single-precision compares.

- **The logicals** (`EMU_IR_VMLOG`): a word of the mask at a time, one
  or two instructions -- `BIC` for `vmandn`, `ORN` for `vmorn`, `MVN`
  after the last three -- and kept as a compare's word is
  (`vcmp_keep`). Only the words vl can reach.
- **The scans** (`EMU_IR_VMSCAN`): each word's active bits, below vl and
  under v0. M-profile has no bit count, so `vcpop` counts within bytes
  by halves, sums the words -- at most 32 a byte -- and adds the four
  bytes once, by `USAD8` against 0. `vfirst` leaves at the first word
  that is not 0 with 32j in r2, for `RBIT` and `CLZ`; none leaves r0 at
  0, whose `CLZ` is 32, and r2 at -33.
- **`vid`** is `EMU_IR_VOP`'s V_ID: a constant a word, from the pool. On
  the N6 `VIDUP`, which moves its counter on by itself, so a group is
  one instruction a register.
- **`viota`**: an element at a time, `STR` post-indexed, the word's bits
  shifted out into C and counted by `ADC`; under a mask, `ITE CS` around
  the store and the step past it.
- **The compares of floats** (`EMU_IR_VFCMP`): `VCMP` for EQ and NE,
  which a quiet NaN leaves valid, `VCMPE` for the rest, under the
  conditions false when unordered (`MI`, `LS`, `GT`, `GE`), `NE` true.
  The answers go in at the top of r2 as it shifts right. An inactive
  element is skipped, not masked afterwards: comparing it would raise
  its NV.

On the N6 all but `vid` take the DSP and VFP path: a mask is 32-bit
words either way, and MVE's floats flush subnormals (below).

**Checked**: `tests/guest/vecmaskop.c` -- `vecmaskop` and, for the
floats, `vecmaskop-f` -- prints the host's `41388079` and `4dd76d05` on
the F746 and the N6. The corpus replay on the F746 holds 1,002 inputs
grown for these, none different, and finds each of thirteen mutants;
two of `VIDUP`'s change their lines of the guest on the N6. Three of the
thirteen went unseen at first: the replay's inputs had no first bit past
a mask's first word, and **it had never compared an FP flag**
([fuzzing.md](../fuzzing.md#the-ir-corpus-on-the-board)).

**What they are worth**: two kernels outside the benchmarks' defaults --
vecbench's `split` (`-DVECBENCH_ONLY=0x400`: two compares, `vmor`,
`vcpop`, `vfirst`, `viota` on bytes) and vfbench's `select`
(`-DVFBENCH_ONLY=0x80`: `vmflt`, a masked `vfrsub`, `vmfgt`,
`vfmerge`) -- 1,000 rounds, host cycles a guest instruction, the
checksums `246e754c` and `32333568` in each row:

| | F746 `split` | `select` | N6 `split` | `select` |
|---|---|---|---|---|
| 1d44bfd: the helper's | 146.61 | 232.32 | 192.91 | 191.47 |
| lowered | **29.43** | **88.93** | **26.28** | **82.51** |

Neither the default kernels nor vector CoreMark has one of these.

### The halfword shifts and the unsigned clip

Both lowered on 2026-12-04, from the corpus's x86-64-only list.
`vsll`, `vsrl` and `vsra.vx` at 16 bits: the count's low four bits in
r12, plus 16 for the right shifts, and a word is `LSL`/`LSR`/`ASR` by
register into r2 and r0 and a `PKHBT` -- r2 the low halfword's (moved
up 16 first for a right shift), r0 the high one's (moved down 16 first
for the left). `vnclipu.wx` to halfwords rounds as the signed clip does,
with a logical shift, and saturates with `USAT #16`, whose Q is vxsat as
`SSAT`'s is -- but `USAT` reads its input as signed, so an input with
its top bit set is halved first, by a shift of its own top bit: still
past 0xFFFF, so it saturates and sets Q. `USAT`'s encoding is MSR's
first halfword, told apart by the second's top bit; both forms, r12 and
lr in it, are `t2-check-encodings`'s (134).

**Checked on the F746**: `vecops` (every width and group, each `vxrm`,
counts past the width, masked forms, vl at its edges) prints the host's
36 checksums; with the arithmetic shift's low halfword made logical, 13
differ, with the unsigned clip's top-bit halving gone, 9. The 159
corpus inputs that build one replay with no difference. The N6 keeps
Helium's for the shifts and for the clip at rnu and rdn; at rne and rod
its clip takes this path, which only the F746 has run.

**The `.wv` narrowing forms** (`vnsrl`, `vnsra`, `vnclip` and `vnclipu.wv`
to halfwords), the same day: each element's count is vs1's halfword, and
it is loaded into r12 before each element -- `LDR` and `AND #31` for the
first of a word's two, `LDR` and `UBFX #16, #5` for the second -- since
the rounding takes every other free register. vs1's word is read before
vd's is written, which it may be. `vecops`, which has all four, was
their only test while x86-64 declined them -- the host's 36 checksums on
the F746, and 9 different with the second element's count from the low
halfword, 9 with the first's left unmasked. x86-64 lowers them since
2026-12-06 ([x86_64.md](x86_64.md)), so fuzz-ir draws them and the
replay asks: 161 corpus inputs build one, 139 compared with no
difference, and the same two mutants differ in 60 and 61 of them.

### The shifts at every width

By a vector of counts, and at 8 bits by a scalar, lowered on 2026-12-05
(`vop_shift_word`); vs1's word, which holds the counts, is reloaded for
each word, so it is written freely.

- **32 bits by a vector**: `AND #31` of the count, the word's shift.
- **16 bits by a vector**: both counts masked by one `AND` with
  0x000F000F. A register shift reads only its count's low byte, which is
  the low lane's; the high lane's is the word moved down 16. A left
  shift is the scalar form's, each count its own; a right one shifts
  the low halfword moved up, and the word, so each result is at the top
  of its register, and `PKHTB ..., ASR #16` packs the two -- six
  instructions a word.
- **8 bits by a scalar**: the word shifted, then the bits that crossed
  into a lane cleared by `BIC`. 0x01010101 shifted left by the count c,
  less 0x01010101, is each lane's low c bits: each lane holds 1 << c, so
  none borrows. `RBIT` of it is each lane's top c bits. The arithmetic
  shift is the logical one of the word biased by 0x80 a lane, then less
  0x80 >> c a lane by `USUB8`: for a byte s and c at most 7, (s + 128)
  >> c less 128 >> c is s >> c, rounded down. Five, six and ten
  instructions a word.
- **8 bits by a vector**: a lane at a time -- its count by `UBFX`, the
  lane by `UBFX` or `SBFX`, the shift, `BFI` back in place; each lane is
  read before it is written. Sixteen instructions a word.

`SBFX` and `PKHTB` are new encoders, both in `t2-check-encodings`
(139). The N6 keeps Helium's `VSHL` for unmasked shifts; its masked ones
take this path, which only the F746 has run.

**Checked**: on the F746 `vecops` -- every width and group, each
`vxrm`, counts past the width, a masked `.vx` and `.vv` -- prints the
host's 36 checksums. Eight mutants, one a sequence, each change the 12
lines of their width: the 32-bit count unmasked; the 16-bit counts
masked to five bits; the high lane shifted by the low lane's count; the
right shift's results packed by `PKHBT`; the 8-bit arithmetic shift
unbiased; the 8-bit right shift's mask not reversed; the 8-bit lane
taken unsigned for `SRA`; the 8-bit count four bits wide. fuzz-ir draws
them now that x86-64 lowers them too ([x86_64.md](x86_64.md#the-guests-vector-registers-sse2-and-sse41)):
after 593,829 runs 207 corpus inputs build one, and they replay on the
F746 with none differing (157 compared); through that replay the 8-bit
count four bits wide differs in 38 and the right shift packed by
`PKHBT` in 5.

A reduction (`EMU_IR_VRED`) goes a word of vs2's group at a time into r0,
its inactive lanes set to the identity -- cleared, set, or r12's signed
maximum or minimum -- and combined into r1 with the operation's
`vop_word`; then r1 rotated by 16 and by 8 and combined again, which
leaves lane 0 the whole reduction; then vs1's element 0; then lane 0
stored with a store of the result's width, skipped when vl is 0. The
widening sums add each lane extended with `SXTAB16`/`UXTAB16` from
bytes and `SXTAH`/`UXTAH` from halfwords, a word twice (unrotated, and
by 8 or 16). A strided access (`EMU_IR_VMEMS`) is a loop of
register-offset moves, r12 the window's host address and r3 the
element's offset in it, r2 its offset in the cpu, lr the end; the bounds
are x86-64's. A unit-stride access whose vl is short of its group took the same
loop at first, its stride the element's size: vector CoreMark on the
F746 from 4.3% more cycles than scalar to 0.3% fewer, but vecbench 0.5%
slower (25.44 to 25.57) -- about 90 bytes at every access, and an e8
group's last trip, up to 127 bytes, a byte a turn where the helper it
replaced had copied with `memcpy`. It is the bounds checks and a
`memcpy` call now: vecbench 24.98 at both layouts, 61,264 bytes
translated, vector CoreMark 0.1% under scalar; the replay, 12,920
inputs, clean.

**The first replay with them differed in 263 of 3,456 inputs**: the
loop's exit for vl 0 was a `B<c>.W`, and it was patched with `B.W`'s
fields alongside the loop's unconditional end -- which made it a `B.W`,
and every inline strided access jumped straight past itself. Each
branch is patched by its own kind now. With that, the corpus, 10,370
inputs in three slices, ran clean; the signed identity not set, 5
different in one slice, the stride never added, 44. The encodings --
these and the DSP ones the vector lowering had been checked against by
hand -- are `scripts/t2-check-encodings.sh`'s, a ctest now (72 match).

**The unrolled words cost vecbench nothing yet.** Its translations reach
53 KB of the 64 KB buffer, which read as a reason to loop over an m4 or
m8 group's words rather than unroll them. At a 32 KB buffer it runs at
27.43 cycles a guest instruction against 27.54, with 2 compactions, 15
blocks evicted and nothing given up on; at 48 KB, 26.64. The hot set
fits, and most of the 53 KB runs once. A PC profile of it
(`-DVECBENCH_ROUNDS=2000`) puts two thirds of the guest's time in
translated code, a sixth in the vector helper -- the strided load and
the last trip of each loop -- and a sixth in the console. The fifteen
encodings, r12 in every position, were checked against
arm-none-eabi-as before the first flash; one byte of the comment
beside them was not.

**The first board run lost 95 blocks** (`unkept`): `bisect_allows`, the
gate that allows one group of operations at a time for bisection,
answers false for anything it does not list, after `emu_ir_can_lower`
had promised the operation. Listed at its own level, 11.

On the F746, vecbench (`tests/guest/vecbench.c`, `-DRV32_EXT_ZVE32X=ON`)
under the JIT: 141.01 host cycles a guest instruction with every vector
operation the helper's, 134.22 lowered, the checksum the host's; the
code it translated 28,520 bytes to 36,280 -- a word is ten
instructions, unrolled, so an m8 operation is over a kilobyte. Before
this round's vector work (03044e9: vector instructions declined, a byte
loop an element) it was 441.55, slower than the interpreter's 424.22;
the interpreter is 226.46 now.

### Single precision: VFP

`EMU_IR_VFOP` is an element loop: r12 the vector file, r3 vl's bytes
(clamped to the group), r2 the element's offset, and for a masked
operation r1 the mask register's first word -- 32 elements at most --
shifted out a bit an element (`LSRS`, `BCC` past an inactive one); each
element `VLDR`s its sources, computes in s0 and `VSTR`s it. Under the
block's FPSCR -- round to nearest, default NaN -- the NaN is RISC-V's
canonical one and the flags are harvested at the exit with the scalar
FP's. All fifteen operations under RNE; the fused ones as the scalar
FMA: NEG_ADD picks `VFNMS`/`VFNMA`, NEG_MUL is `sub`, the addend in s0
(vd for `vfmacc`'s kin, vs2 for `vfmadd`'s). vfbench on the F746 125.63
to 33.26 host cycles a guest instruction, the same at a second layout
([frontend/rv32-vector.md](../frontend/rv32-vector.md#single-precision-under-the-jit)).
The corpus replay finds the product's sign inverted, a reversed
subtract and the mask's sense. Underflow is computed as for the scalar
operations (below).

### What a compiler emits: calls, element 0, and VFP's minimum

The rest GCC's own vector loops use (2026-12-23,
[frontend/rv32-vector.md](../frontend/rv32-vector.md#what-a-compiler-emits)):

- **`EMU_IR_VFN`** is a call -- or instructions, where vl is the whole
  group's ([below](#a-whole-group-in-line-the-rest-at-the-blocks-end)): r0 the
  vector file, r1 the operation's fields, r2 the scalar, r3 vl, to a C
  function that knows the operation from its address. The copies are word
  loops, because the N6's image
  links the libc whose `memcpy` is a byte a turn. **None of it is MVE on
  the N6**: GCC makes no vector instruction of these loops at -O2, nor
  at -O3, which was 4% slower on `vloops` (41.27 to 42.90); it would
  take intrinsics.
- **`EMU_IR_VTOX` and `XTOV`**: a load and an extension, a store unless
  vl is 0.
- **The minimum and maximum** (`vfp_minmax`): `VMINNM` and `VMAXNM`, which
  are RISC-V's but for two NaNs. A signalling NaN with a number gives
  the default NaN where RISC-V gives the number, so the answer is looked
  at only when it is a NaN: whichever operand is a number is moved in.
  NV is raised for the signalling one either way. They are FPv5's, which
  the M7 and the M55 have and the M4 has not: `MVFR2` says
  (`have_vminnm`), read once. It was the compiler that was asked at
  first, and GCC defines `__ARM_FEATURE_NUMERIC_MAXMIN` for none of the
  three: both boards declined the operation, and every check here passed
  on the helper until two mutants of this function changed nothing.
  `maxf` was 39.5 ms on the F746 then and is 10.7.
- **The sign operations**: `VABS` or `VMOV`, then `VNEG` under the sign of
  the other operand; `vfneg.v` and `vfabs.v`, one instruction.
- **To an integer** by `VCVTR`, or `VCVT` under RTZ; a NaN's answer, 0 on
  ARM, is put right after a `VCMP`. From one, `VCVT`.
- **The reductions** (`lower_vfred`): the elements in order, whatever the
  instruction asks, which `vfredusum` permits and `vfredosum` requires.

**Checked**: `vecgen`, `vecgen-f` and `vloops` print the host's lines on
the F746 and the N6; the corpus replay on the F746, 31,266 inputs, none
different, and with the minimum and maximum really lowered the 633
inputs that build one, none different; ten mutants, each found by it
-- a NaN's integer (6 inputs of 2,368), RTZ ignored (1), the sign
operations (37, 11), element 0 written at vl 0 (10), a mask read from v0
always (36), a scalar not passed (540), a reduction's mask inverted (8),
the minimum's two NaN repairs (12 and 8 of 633).

### A whole group in line, the rest at the block's end

In every turn but the last of a compiler's loop vl is the group's element
count, and the lowering asked about it at each word. Since 2026-12-28 it asks
once an instruction, and what follows is the straight line:

- **`EMU_IR_VOP`** (`vwhole_begin`, `vwhole_end`) is emitted for the whole
  group. Where vl is short, vd's bytes past it are saved before and put back
  after, by two calls that the whole group branches round. Not the clips,
  whose saturation would be the tail's too. A fractional LMUL is told to the
  lowering (`EMU_IR_VOP_FRAC`), or half a register would be a short vl every
  time. A group of two bytes, which no frontend makes, is part of a word and
  takes the calls: stored whole, it wrote over the halfword beside it, which
  the replay found and no guest could have.
- **`EMU_IR_VMEM`**: one compare for vl, one for the window, the address from
  r11, the registers' side by `LDRD` and `STRD`. The RAM's side stays a word
  at a time, since those two fault on an address that is not a word's.
- **`EMU_IR_VFN` as instructions** (`vfn_inlines`, `vfn_body`), up to 64 bytes
  written: the extensions, the widening and high products, the narrowing
  shifts by a constant, the slides by a constant and by one, a gather of one
  element, `vcompress` of up to eight, `vmv<n>r.v`; and `vslidedown` at vl 1,
  which is how GCC takes a vector's last element. A mask, a gather by
  indices, a count in a register and a short vl keep the call.
- **What is not the straight line comes after the block's return**
  (`cold_note`, `cold_flush`): a short vl's calls, the masked and partial
  copies, the helpers. Twenty-four a block; the next is emitted in place,
  behind a branch.
- **`vfncvt.rtz.x.f.w`** and its unsigned twin, C's `(int16_t)` of a float
  (`lower_vfncvt`): `VCVT.S16.F32 s, s, #0`, a conversion to a fixed point of
  sixteen bits, which saturates and raises what RISC-V has raised; a NaN's
  answer is put right after a `VCMP`. The other rounding modes are the
  helper's.

`vloops` at 400 rounds under the JIT, host cycles an instruction, every
loop's checksum and the retired count the same on each side:

| | F746 | N6 |
|---|---|---|
| e9b033c | 38.03 | 43.36 |
| now | **32.59** | **35.88** |
| the loops alone, now against before | 0.853 | 0.821 |

The most is won where a call was: on the F746 `ftopcm` 0.30 of its time,
`delta` 0.48, `palette` 0.54, `rev8` 0.66, `gray` 0.68, `deint` 0.70. On the
N6 it is these DSP forms that serve there too, since no Helium was written
for them. `vecbench`, whose operations were instructions already, is 26.17 to
26.46 on the N6.

**Checked**: `t2-check-encodings`, 225 instructions and 94 of MVE; the nine
vector guests print the host's lines on the N6, and seven of them on the F746;
the replay on the F746 of 16,000 inputs of `tests/ir-board/draw-vectors.py` and
of the corpus, 5,816, none different; fuzz-ir and rv32-vec clean.

### Vector loads and stores

`EMU_IR_VMEM`, as on x86-64: vl's bytes against the group's (`CMP`
r3), the window offset against its size less the group's, the guard
byte for a store, then the words -- unaligned, which
the M7 reads and writes for normal memory -- and the helper, with r0
the cpu and then the instruction, the address and vl, wherever not.
Listed in `bisect_allows` from the first: vecbench on the F746 under the
JIT 134.22 to 74.29, the code it translated 36,280 bytes to 47,424 --
an m8 access is 32 word moves, unrolled. The corpus replay compared
4,938 blocks with none different; the window check 4 bytes loose, 21
different, every one a VMEM block. With the vector unit off the RV32
CoreMark firmware is unchanged (10.75 both sides, two layouts), and the
code is not built (`EMU_IR_VECTOR`).

### A span: many accesses, checked once

`EMU_IR_SPAN` asks once for up to 255 bytes, `EMU_IR_SPAN_LD` and
`_ST` then ask nothing and cannot fail (`emu_ir.h` has the contract; the
68000's MOVEM is its one user, [../frontend/m68k.md](../frontend/m68k.md)).
Here the check is the window's compare for one access with the span's size
in place of the access's: the offset rotated right by the alignment, so that
a misaligned one is out of reach, `HI` against `(size - bytes) >> k`, and for
a store the guard byte. The host address is r11 plus the offset, in whatever
register the temp has; each access is one load or store at a constant offset
from it. Wherever not, the target's `span` is called, which gives an address
or stops the block. A block with a data TLB asks it every time: no frontend
that has one emits a span.

MOVEM on the F746, 2026-12-24: CoreMark at 96 KB from 18.91 to 16.95 host
cycles an instruction, its translations from 553 to 340.

### Helium (MVE) on the N6

The N6's Cortex-M55 has MVE: Q0-Q7, 128 bits, which are S0-S31 -- so a
block uses Q0-Q3, Q4-Q7 being the callee-saved S16-S31. Built where the
compiler targets it (`__ARM_FEATURE_MVE`) and used where MVFR1 says the
core implements it, read once; the M7's reads 0 there. Where it is, two
lowerings take MVE's road and the rest keeps the DSP extension's:

- **Unmasked single-width `EMU_IR_VOP`**, a register of the group at a
  time: vs2 in Q0, vs1 in Q1 or the scalar duplicated into it once
  (`VDUP`), vd's old value in Q2, the operation into Q0, then the tail's
  byte mask from the same window the DSP path reads (`VLDRB` into Q3)
  and Q0 = old ^ ((new ^ old) & mask) before `VSTRW`. Every width for
  the multiply and the shifts -- which the DSP path lacks at 8 bits, and
  for shifts below 32 -- a shift's count masked to the element and
  negated for a right one, `VSHL` shifting by a signed count; the
  averages under rnu and rdn (`VRHADD`, `VHADD`; rne and rod keep the
  DSP path); the multiply-adds as `VMUL` and `VADD`/`VSUB`.
- **`EMU_IR_VMEM`'s whole-group copy**, 16 bytes a pair: `VLDRB`/`VSTRB`
  on the RAM side, which takes any alignment, `VLDRW`/`VSTRW` on the
  register file's, from a register at vd.

The encoders (`t2_vldrw`, `t2_mve3` and the rest) are held to the
assembler for the M55 by `t2-check-encodings.sh`, Q7 and negative
offsets among them: 35 instructions, all right first time. vecbench on
the N6 under the JIT, 400 rounds, 25.02 and 24.99 host cycles an
instruction to **20.45 and 20.41** at two layouts, 18% fewer, the code it
translated 62,084 bytes to 47,700 and the checksum the host's. The baseline was
measured again from a worktree given the same ROM/RAM line: the first,
at 256 KiB of ROM, read 25.05 and 25.01.

**The reductions** (`lower_vred_mve`) are predicated across-vector
instructions into a general register that starts as vs1's element 0:
`VADDVA` adds the lanes in 32 bits -- the widening sums' arithmetic too
-- and `VMINV`/`VMAXV` take the extreme of the register's element and the
lanes. P0 is the register's active elements: `VCTP` of what vl leaves
it, and under a mask ANDed with the mask's bits, spread to P0's byte
bits by a 16-entry table at 16 and 32 bits (`mve_active`). Inactive
lanes take no part, so there is no identity to fill. AND, OR and XOR
have no MVE across-vector form and keep the DSP path. On vecbench they
are worth 0.2% (20.45 to 20.41, 20.41 to 20.39), because its
reductions run once a call, after the loop: the kernels' cost was the
loops, which a measurement of each kernel alone said
([frontend/rv32-vector.md](../frontend/rv32-vector.md#on-the-n6-by-kernel)).

**`tests/guest/vecops.c` checks it on the board**, and its first
version did not: every operation this covers, .vv and .vx, the
reductions plain and masked, masked operations and `vmerge`, at e8,
e16 and e32, m1, m2 and m8, vl at its edges, each vxrm, a line a group.
Run once a case, it printed the host's checksum on both boards and four
MVE mutants each changed it -- but on a board the buffer has compacted
before the run, so a block is translated on its eighth entry in one
context, vxrm is part of the context, and a case met its block six
times a context: only the first group ran translated. A mutant of the
16-bit mask spread changed nothing at all, which is how it showed; the
host's buffer never compacts, so its count of helper calls could not.
Each case runs ten times now, and the mutants hit exactly their groups:
the 16-bit spread all 12 e16 lines, the mask not applied all 36, the
signed widening sum made unsigned the 24 at e8 and e16, and the
reversed subtract, the tail window, a right shift not negated, the
store copy's register and the signed minimum each all 36. The N6 then
translated 3,529 blocks and interpreted 5.1M of 95.5M instructions.
**When vl fills the group there is no tail to keep**, which is every
trip of a strip-mined loop but its last: one compare sets Z, and each
register's blend -- vd's old value, the window's mask and three logic
operations, five instructions of nine -- is branched over on it, MVE's
operations writing no flags. vecbench 20.41 to 19.83 at both layouts.
Deciding "full" four bytes early is found, in the 12 lines whose vl
falls one 32-bit element short. The same skip on the F746's DSP path --
a compare a word against lr, since its operations write the flags --
gained nothing (17.99 to 17.98 and 17.99) for 2.5 KB more code: two
loads from DTCM and three ALU operations cost the M7 what a compare and
a taken branch do. Not kept.

**The widening multiply-adds and the narrowing shifts and clips** go
through the register file's memory, which MVE's widening loads and
narrowing stores read and write element for element in order:
`VLDRB.<S|U>16` and `VLDRH.<S|U>32` take 8 bytes of a source group to a
register of the wide width, and `VSTRB.16`/`VSTRH.32` store a wide
register's low halves -- where `VMULLB`/`VMULLT` and the narrowing
shifts work on even and odd lanes, not RISC-V's order. A widening
multiply-add is then `VMUL` and `VADD` at the wide width a register of
vd at a time, with the tail kept as above; a narrowing one shifts a
register of vs2 at the wide width (`VSHL` by the negated count, or
`VRSHL`, which rounds half up, for a clip under rnu), clamps a clip
with `VMIN`/`VMAX`, finds its saturated active lanes by comparing with
the unclamped value (`VCMP` into P0, ANDed with `VCTP`'s), and stores
the active elements by a predicated narrowing store. From and to 8 and
16 bits, every form; the clips under rnu and rdn, the DSP path keeping
rne and rod where it has them -- which for bytes it had not, so the
byte clips here were never promised and never ran until the DSP path
had them on 2026-12-06 ([from bytes and to bytes](#from-bytes-and-to-bytes)). vecbench 19.83 to 18.72 and 18.69; dot
13.5M cycles to 11.5M, clip 16.9M to 13.9M. Since the first MVE
lowering, 25.02 to 18.72: 25% fewer cycles.

The first board run of it differed in the e16 lines under rnu and rdn
alone: `t2_movs_imm8(T2_LR, 0)` -- the accumulator of saturated lanes,
zeroed -- emitted nothing, since MOVS's 16-bit form has no lr and the
encoder says so by returning false, which `(void)` threw away. lr kept
what it held, and vxsat read it as set. The 8-bit lines passed, so this
is the file's own trap a third time: an encoder whose refusal is not an
error. Four mutants of the new paths are each found: saturation never
recorded, the signed clip's maximum one low, `vwmaccsu`'s vs1 unsigned,
the count masked to the narrow width.

**The masked single-width operations and `vmerge`** (2026-12-12) take
`lower_vop_mve` too, with no window and no flag: r3 is vl itself, P0
each register's active elements -- below vl, their bit set
(`mve_active`, the reductions' own) -- and `VPSEL` keeps vd's old
value where P0 is clear. `vmerge` selects twice: vs1 over vs2 under the
mask's P0, then that over vd's old value under vl's. `emu_ir_can_lower`
promises a masked form where the DSP path has it or MVE has it at every
mode, as for unmasked ones -- which adds the 8-bit multiply and
multiply-adds, which were the helper's under a mask. The registers are
written one at a time, so `pool_check_reach` comes between them now,
masked or not: an m8 under a mask is eight of `mve_active`'s pooled
loads. Three mutants on the N6 -- the keep's `VPSEL` operands swapped,
the merge's swapped, and P0 from vl alone -- each change all 36 lines
of `vecops`, every width, group and vxrm.

**The compares into a mask in MVE** (`lower_vcmp_mve`): `VCMP` into
P0 a register at a time -- EQ and NE, CS and HI unsigned, GE, LT, GT
and LE signed, with a < b and a <= b unsigned as b > a and b >= a, the
operands swapped, the scalar duplicated into Q1 once -- then P0 to the
mask's bits: at 8 bits it is them (`VMRS`); at 16 and 32 a table of
each lane's bit in Q3, summed by a `VADDV` under `VPST`, to which a
lane P0 does not hold adds nothing. Each word of vd is kept as the DSP
path keeps it (`vcmp_keep`). Five mutants on the N6 each change exactly
their lines of `veccmp`: the unsigned operands not swapped all 11, the
8-bit `VMRS` replaced by the sum the five e8 lines, the tables swapped
the six at 16 and 32, `VPST` dropped the same six, and a register's
bits one place off the seven groups with more than one register to a
word.

**What they are worth**: vecbench's `absdiff` kernel (bit 9, outside the
default) -- two compares into v0, a masked `vrsub` and `vmerge` at e16
-- 2,000 rounds, host cycles a guest instruction, the host's checksum
`4c23a3fe` in each row:

| | F746 | N6 |
|---|---|---|
| 4724944: the compares the helper's | 163.71 | 235.18 |
| the compares the DSP path's (`EMU_IR_VCMP`) | **44.70** | 54.60 |
| the masked operations and `vmerge` in MVE | | 35.07 |
| the compares in MVE | | **26.78** |

The default vecbench, which has neither, translates the same code: on
the N6 at 4,000 rounds 14.85 to 14.75, on the F746 15.24 to 15.25.

**The masked widening and narrowing forms** (2027-01-01) take the unmasked ones' road
with `mve_active`'s P0 in place of the window and of `VCTP`: a multiply-add keeps vd's old
value where P0 is clear by `VPSEL`, a narrowing store is predicated as it was. `mve_active`
wants r1, r2 and lr, so the sources' addresses are made again for each register, and the
lanes that saturate gather in r0. No guest here is made of them.

#### Floats

MVE has single precision, and not RISC-V's: it rounds to nearest and flushes subnormals
whatever FPSCR says (`vfmul` of 0x3F7FFFFF and 0x00800000 gave 0 and UF). This page had
left it at that, tried on 2026-11-18 without a guard and worth "at most 5.6% of vfbench".
That was at the size of a test: guard and all, it is 7.7% of vfbench's default 20 rounds
(44.66 to 41.22), most of which are the translator's, and 27% of 3,000.

`lower_vfop_mve` makes a register of the group at once -- the elements that are active in
P0, the operation predicated, so that one that is not raises nothing -- and then reads
FPSCR. What it looks for depends on the operation (`vfop_mve_doubt`):

| | doubt |
|---|---|
| add, subtract, multiply, the fused forms | IDC, an operand flushed; UFC, a result |
| least and greatest, to an integer | IDC; IOC, a NaN, of which MVE makes another answer |
| the signs, from an integer | none |

Without one the register is stored. With one it is not, and it and those after it are done an
element at a time by VFP's loop, the one the M7 has, at the block's end (`cold_vfop`), under
FPSCR as it was before that register: MVE says UFC for every result that is tiny before it is
rounded, exact ones too, where RISC-V has a flag for those that are inexact and still tiny
after. Division and the square root are not MVE's.

A flag of the guest's own that is one of those sends every register of its kind to the loop
until the block's exit takes it. That is right, and slower.

**The compares** (`lower_vfcmp_mve`) are `VCMP` into P0, the bits gathered as the integers'
are. Less is greater with its operands changed over, since MVE's LT is "not GE" and true of a
NaN. And it signals for a quiet NaN whatever it asks, where RISC-V's equal and not equal do
not: for those two IOC is a doubt as well. The first draw of 3,024 inputs found that, twice.

On the N6 under the JIT, host cycles an instruction, checksums the same, 3,000 rounds:

| `vfbench` | before | now | |
|---|---|---|---|
| the default seven | 17.52 | **12.79** | -27.0% |
| `EMU_LAYOUT_PAD=1588` | 17.53 | **12.79** | -27.0% |
| `saxpy` | 55.98 | 33.46 | -40.2% |
| `dot` | 34.83 | 21.94 | -37.0% |
| `arith` | 12.45 | 9.52 | -23.5% |
| `norm`, a square root and a division | 18.84 | 16.52 | -12.3% |
| `clamp` | 78.84 | 40.60 | -48.5% |
| `horner` | 49.72 | 26.68 | -46.3% |
| `convert` | 9.25 | 7.37 | -20.3% |
| `select`, with the compares | 44.79 | 33.74 | -24.7% |

`vloops`, the C loops, 36.90 to 35.80 and 36.74 to 36.01 at the two layouts; `vecbench` 13.60
to 13.50. Where the numbers are made to be doubtful it costs: `vecmaskop-f`, whose compares
have NaNs in most of their groups, is 24.82 to 26.00.

`vecfp`, `vecround`, `vecops`, `vecmaskop-f`, `veccmp` and `fpedge-v` print on the N6 what
they printed before. In the replay on our own M55, 37,277 inputs, none different; what it took to
make that mean something is in
[../fuzzing.md](../fuzzing.md#vectors-of-floats-and-their-flags).

### The guest's own floating point

An ARM guest's VFP instruction on an ARM host is itself: `EMU_IR_NATIVE` has the
encoding in `imm`, and this backend runs it with the guest's registers in the host's
and the guest's FPSCR in the host's (`nat_emit`; 2027-01-01). Nothing is translated,
so nothing of the rounding, the NaNs, the flushing or the flags can be wrong, and the
opposite of what a RISC-V guest needs is true of each: no mode set, no harvest, no
second look at an underflow.

- **Registers.** d0-d7 are a caller's to lose and hold eight of the guest's doubles,
  which and which halves of each being known as the block is made (`g_nat`). An
  instruction names a register by double and half, so putting one elsewhere is four
  bits of its encoding. Every result goes to the cpu at once, a `VSTR`, so any of the
  eight can be forgotten at any time, and an FPUT of the IR's only marks a half as
  no longer there.
- **FPSCR** is loaded at a block's first and goes back to the cpu before what may look
  at it: an FGET of that word, an exit, a call. What follows in the C that the block
  returns to runs under the guest's modes until the slice ends, where the run's
  wrapper puts the caller's back (`ir_fp_mode_put`): none of it computes floats.
- **What else may come between two** is a list, `nat_before`: the moves and the integer
  arithmetic, which use r2, r3 and the flags at most. Anything that is not on it puts
  FPSCR back and forgets the registers; so one left off costs some loads.
- **An access off the fast path** is a call in the middle of it, so it goes through a stub
  that saves d0-d7 and the modes round the other one (`t2_mem_stub_fp`, in flash). Only a
  block that holds registers at that moment uses it.
- **An instruction that this unit has not got** is a call of the target's `native`: MVFR0
  to MVFR2 are asked, once (`nat_has`). On the F746 that is a double, which only an M55's
  guest has.
- **LTPSIZE goes with FPSCR, and the host has its own to keep** at 4 on the N6: put there for
  an M7's guest, which never sees it, and for an M55's whose own is another
  (`EMU_IR_NATIVE_LTP`), whose word then has the flags alone put back in it. On the F746,
  which has none, an M55's guest has it kept beside in the same way.

**Helium on a Cortex-M55 is the same** (2027-01-02), in two operations:

- `EMU_IR_NATIVE_V`, what computes (`nat_vector`). Its aux says which of Qd, Qn and Qm the
  encoding has, whether Qd is read, whether FPSCR is, and where a general register is. The eight Q
  registers are the same d0-d15, of which q0 to q3 are to lose, and each register is known by
  halves, as the scalars have them: a VFP instruction may read what a vector just made.
  `a` is which bytes of the vector may be written: what a VPT block and a loop's tail
  leave. That goes to the host's P0 and the instruction under a VPST, so the host's LTPSIZE is
  always 4. A comparison gives P0 back.
- `EMU_IR_NATIVE_VMEM`, an access of successive addresses, widening or interleaved too
  (`nat_vmem`): where all that it may ask for is in the RAM window and aligned, the same
  instruction with the host's address for its base; else the helper, behind the block's
  end (`cold_nat_vmem`), and the registers it loaded fetched again. What is written back
  to the base is the frontend's to compute.

On x86-64 both are calls, so that the frontend's half is asked by every host test
([fuzzing.md](../fuzzing.md#a-cortex-ms-own-floating-point)). On the N6 with no other guest than
ARMv8.1-M the IR's own vectors have then nobody to use them and are left out
(`EMU_IR_VECTOR`): 305,440 bytes of image, where 368 KB had been 1,280 too few.

What it is worth is in [armv7m.md](../frontend/armv7m.md#the-scalar-floating-point) and
[armv81m.md](../frontend/armv81m.md#measured).
fuzz-ir draws it on targets of its own, with a reference in integers
(`tests/fuzz/vfp_ref.h`, `mve_ref.h`), and `tests/ir-board/draw-native.py` draws for it
([fuzzing.md](../fuzzing.md#a-cortex-ms-own-floating-point)).

## The guest pc, stored lazily

**What a hot block spends was read off the board** (`-DEMU_JIT_DUMP=ON`
with `-DEMU_PC_PROFILE`, `scripts/board-jit-dump.py`, in
[../performance.md](../performance.md#what-the-hot-translated-code-is)):
vecbench's scalar checksum loop on the N6 -- `lw`, `rori`, `addi`, `xor`,
`bne` -- was about thirty Thumb-2 instructions an iteration, and six of
them stored the guest pc: `MOVW`/`MOVT`/`STR` at the loop's head, for
the load's slow path, and again before the loop bound's compare, for
the exit to the dispatcher it rarely takes.

So a constant `SETPC` emits nothing now. Its value is pending
(`g_pc_pending`), and goes to the cpu only where something can read it:
a helper's call, a memory access's slow path (`emit_mem_stub`, through
r0, which the stub ignores on entry), the vector accesses' helpers, a
GET of the register that is the pc -- and a PUT to that register drops
it, or a later store would overwrite what the PUT wrote. An exit stores
its own. A block begins with its own pc pending, which holds on every
way in (the dispatcher and a chained exit store it), so a loop's back
edge stores nothing: the bound's exit stores the start pc on its way
out, after the compare (`loop_back`).

On the F746, CoreMark under the JIT at two layouts, retired counts and
CRCs unchanged: RV32 10.81 to 10.27 (-5.0%), ARMv7-M 13.66 to 13.38
(-2.0%), G4MH 18.98 to 18.69 (-1.5%), PowerPC 17.68 to 17.65 (-0.1%).
On the N6 vecbench's scalar kernel 12.42 to 10.86, and vecbench 18.72
to 17.35. isatest passes; CoreMark x650 at 32 KB validates
(`0x25e3`, 239 compactions, 20.3 s). The corpus replay found two
mutants -- no store on a memory slow path (405 inputs of 3,615), none
before a helper (67) -- and two not at all: a block that does not start
with its pc pending, and a PUT to the pc that leaves an older one
pending. No input looped back into a block that reads the pc before
writing it, or wrote r15 while a pc was pending; frontends do neither,
and the IR allows both. Two inputs written for them
(`tests/fuzz/regressions/ir/lazy-pc-*`) find each.

## Underflow, as RISC-V raises it

VFP detects tininess before rounding and RISC-V after, so a product
that rounds up to +-2^-126 raised UF under the JIT and not interpreted
or on the host (`tests/guest/fpedge.c`, flags 3 against 1). Only that
result can differ, and at it either answer can be right -- 2^-126 -
2^-150, a tie on the subnormal grid, is tiny after rounding too -- so
the result alone cannot settle it.

So where the target can redo an operation in the guest's arithmetic
(its `vfop`, SoftFloat's for RV32, which needs F now and not Zve32f),
UF is not taken from FPSCR at all: the block's harvest masks UFC out
(`emit_fp_harvest`), and UF is computed where it can arise. VFP raises
it only from a multiply, a divide or a fused multiply-add -- a tiny sum
is exact -- and only with a result of magnitude 2^-126 or less, where
RISC-V's UF lies too. Each of those three now keeps its operands in
s0-s2 and its result in s3, compares the result with 2^-126 (shifted
left one, so the sign drops out, against 0x01000000), and at or below
it calls `t2_uf_fix` with a, b and c where the hard-float ABI passes
them: the operation redone, its UF handed to the guest through the
target's `fp_flags`, the result -- the same either way -- returned. The
vector element loop does the same, keeping its registers and the
scalar in s3 across the call. Targets whose guest detects tininess
before rounding (ARMv7-M, G4MH) set no `vfop` and keep FPSCR's UFC.

The first version read FPSCR before each of the three and rebuilt it
on the slow path: RV32 Whetstone on the F746 26.05 and 26.15 host
cycles an instruction to 27.14 and 26.90. Without that read, and with
the check on the result's core register: **26.67 and 26.72, 2.4% and
2.2%** -- the price of the exact flag; the module output and the
retired count unchanged. vfbench 34.45 to 36.16 (5.0%), the check in
its element loop. fpedge and fpedge-v print the host's flags on the
F746 and the N6 under the JIT; fptest's five kernels and vecfp are the
host's; the corpus replay clean.

## Calling convention

Cortex-M selects instruction set with the low bit of a branch target, so
a block address needs bit 0 set before it is called. That belongs in the
**framework**, which knows the host, not in the frontend, which knows the
guest. Getting it wrong faults on the first block entry rather than
computing anything wrong: the banner prints and nothing else.

## Committed code is not emission

**A compaction caused by a buffer overflow unlinked nothing**, and the
board hard-faulted on a branch to 0x7A4 bytes *below* the code buffer.

The emitter's branch patcher declines to write while the buffer has
overflowed — rightly, during emission, because the slot it was handed
may lie past the end. But the hooks the framework calls to link, unlink
and retire blocks went through that same patcher, and an overflow is
exactly when the framework compacts: the flag was still set, `unlink_all`
marked every chained exit unlinked and rewrote none of them, and the
survivors were then moved with jumps aimed at blocks that had just been
evicted. A relative branch moves with its block, so the target moved
too — out of the buffer.

It needs a block larger than `EMU_JIT_BLOCK_RESERVE`, because otherwise
the reserve triggers the compaction first and the flag is clear. That is
8192 bytes on a host, which no block reaches, so no host run had ever
overflowed — and 512 here, where every guest that fills the cache does.
A host runner built with this backend's reserve segfaults on the same
guest (x86-64's patcher carried the same guard), so it was never a
Thumb-2 defect, only one that could not be reached anywhere else.

**It was not a PowerPC defect either, though PowerPC found it.** RV32
CoreMark at 120 iterations overflows 982 times on the F746. Built from
the commit before the fix, in a worktree, it prints its banner and never
finishes; with the one fix applied to that tree it completes with
`crcfinal 0xd340`. The defect arrived with block chaining and was there
for three weeks. `isatest`, which is what a board run usually is, never
overflows the buffer and so could not meet it.

Two fixes, each sufficient alone and each reverted alone to show it:

- the framework reports an overflow by value and clears the emitter's
  flag when the attempt ends;
- the hooks use `t2_write_branch`, which does not consult it.
  `t2_patch_branch` is for a branch in the block being emitted and
  nothing else.

`emu_jit_invalidate_page` already cleared the flag by hand before
calling the same hooks, with a comment saying why. `compact()` called
them too and had no such line. **A fix applied at one of two call sites
is a note about where the other one is.**

How it was found is the reusable part: the stacked pc was in `.bss`, the
range checks on every block pointer and link patch had not fired, and
dumping the code buffer over gdb showed the last block entered ending in
`b.w` to an address outside it — while the block table said that exit
was *unlinked*. The table and the bytes disagreeing is the whole
diagnosis.

## Caches

The JIT writes instructions as data and branches to them. On a Cortex-M7
that needs a real clean-to-PoU and I-cache invalidate by address, not the
DSB/ISB that sufficed with no caches.

The framework calls `emu_jit_ops_t.sync` after every translation, after
a compaction and after patching a link; on this host that is
`t2_sync_code`, which issues the barriers itself and delegates the
maintenance to `board_sync_icache`. That split is deliberate: the
barriers are a property of the *host*, and whether there are caches to
maintain is a property of the **platform** — nothing in the compiler
flags distinguishes the parts, since `-mcpu=cortex-m4` and
`-mcpu=cortex-m7` both define `__ARM_ARCH_7EM__`. So `board_sync_icache`
is weak and a no-op, and the F746 overrides it.

**It was missing entirely, and this section described it anyway.** When
the hand-written translator was replaced by the IR backend, the new one
inherited `.sync = NULL` from a macro shared with x86-64 — whose caches
*are* coherent with instruction fetch, so the comment justifying it was
true where it was written and false where it was copied.

**What fails without it, and where.** On the F746 with nothing taken out of a shipped
build but the maintenance, nothing does: the buffer begins in DTCM
([placement](../jit/tuning.md)), which has no cache in front of it. CoreMark at a 16 KB
buffer, 170 compactions, is the same to the instruction with `board_sync_icache` empty.
Moved past it into SRAM1 (`-DEMU_LAYOUT_PAD_BSS=65536`), each piece taken out by itself:

| taken out | CoreMark | `remap` |
|---|---|---|
| all of it | does not finish | |
| the I-cache's invalidation | does not finish | |
| the D-cache's clean | does not finish | |
| after a translation | does not finish | |
| after a compaction | does not finish | |
| after a link is made (`ir_patch_link`) | does not finish | |
| after a block is retired (`ir_emit_jump`) | runs right | 659 rounds of 2,000 run the old page |
| nothing | runs right | runs right |

`remap` (`tests/guest/remap.c`) puts another physical page of code behind an address
that a block is linked to, and names that address alone in its `SFENCE.VMA`: no other
guest has a link into a page it retires. `scripts/check-icache-sync.sh` runs both guests from
SRAM1, and refuses to answer if the buffer is not there. A buffer larger than what the
core's state leaves of the 64 KB of DTCM has its end in SRAM1 in a shipped build too:
RV32's and G4MH's 64 KB by a little, PowerPC's and ARMv7-M's 96 KB by a third.

An earlier try, CoreMark with a 12 KB buffer and `.sync` back at `NULL`, 55,452
translations, had shown nothing either, and was written down as "this workload cannot
see it". It was not the workload that could not.

## Sizes

On a microcontroller the framework's tables are the guest's memory, so
they follow the target (`EMU_HOST_JIT_THUMB2`):

| | here | on a host |
|---|---|---|
| blocks, hash buckets | 256, 256 | 65,536 each |
| block reserve | 512 bytes | 8192 |
| code buffer | `EMU_JIT_CODE_BYTES`: 64 KB on the F746 (96 with PowerPC or ARMv7-M, 64 with G4MH), 128 on the N6, 32 elsewhere -- see `CMakeLists.txt` | 64 MB |
| IR instructions, temps per block | 512, 256 | 2048, 1024 |

On the F746 an RV32 JIT build at the 64 KB default has 111 KiB less
guest RAM than an interpreter one, 193 KiB against 304 at ce02bd0. At
32 KB the gap is 79 KiB: the buffer, plus about 47 KiB of tables and IR
storage that a JIT build pays at any size.

## Measured

Nucleo-F746ZG, 216 MHz, `RelWithDebInfo`, host cycles per guest
instruction. Each figure is the firmware's own count and agrees with a
wall clock on the host end of the UART.

RV32, CoreMark at 120 iterations (30,027,635 instructions) and `bench`,
at ce02bd0:

| | CoreMark | translations | guest RAM | `bench` |
|---|---|---|---|---|
| interpreter | **102.27** | — | 304 KiB | **91.87** |
| JIT, 32 KB | 107.00 | 41,989 | 225 KiB | 15.01 |
| JIT, 48 KB | 49.49 | 17,103 | 209 KiB | |
| JIT, 64 KB (RV32's default) | **14.55** | 333 | 193 KiB | |
| JIT, 96 KB | 14.59 | 297 | 161 KiB | 14.50 |

**CoreMark's translated working set fits 64 KB now**, and from there up
the JIT is 7.0× the interpreter. At 32 KB the cache is still a queue,
41,989 translations for a guest with a few hundred blocks, and the JIT
is 1.05× slower than interpreting. When this table was first written it
was 1.57× slower there, and needed 96 KB to fit at all (588
translations at 53.1). The cache did not change; the code that goes into
it shrank, as [Where the bytes go](#where-the-bytes-go) describes.
`bench` fits everywhere: 14,648 bytes. **64 KB is the default
because of this table**: it gives up nothing here and gives the guest
32 KiB that 96 KB took. PowerPC CoreMark is what it costs -- see
[../frontend/ppc.md](../frontend/ppc.md#what-it-is-worth).

From 48 KB up, 120 iterations finish inside CoreMark's ten seconds,
so the guest calls those runs invalid. The figure is the firmware's
count, the CRC is `0xd340` in every row, and the host's clock agrees
(2.00 s against the firmware's 2.03 at 96 KB). PowerPC on the same board
has the same shape with larger guests: see
[../frontend/ppc.md](../frontend/ppc.md) and
[../performance.md](../performance.md#on-the-board-at-ce02bd0).

**Any board figure from a run longer than 19.9 seconds, measured before
the counter was fixed, is a wrap short.** DWT CYCCNT is 32 bits and the
firmware subtracted an epoch from it, for the guest's clock and for the
performance figure alike. A PowerPC CoreMark run printed 42.0 cycles per
instruction — and the JIT 5× ahead of the interpreter — while taking
21.8 s against the interpreter's 12.3; the true figure is 393.4.
`emu_cycles.h` accumulates wrap-correct deltas into 64 bits now. The
tell, before the wall clock settled it, was a profile that priced a
translation at 105,000 cycles in one configuration and 865 in another.

## Where the bytes go

`-DEMU_JIT_BYTE_STATS=ON` prints emitted bytes per IR operation after a
run, on the board as on a host (`include/emu/emu_ir_bytes.h`). It had
been measured once on x86-64 and not kept, and nobody had measured this
backend at all -- while code size is the thing the cache, which is the
guest's RAM, pays for.

RV32 CoreMark x120 on the F746 at 96 KB, per translation:

| | bytes / guest insn | LOAD | STORE | GET | PUT | EXIT_IF |
|---|---|---|---|---|---|---|
| x86-64, for comparison | 59.3 | 100 | 104 | 7 | 7 | 42 |
| Thumb-2, as it was | **60.8** | 92 | 105 | 5 | 4 | 38 |
| Thumb-2, short encodings | **44.6** | 77 | 86 | 3 | 2 | 30 |
| ...and the one-compare window guard | **36.0** | 54 | 59 | 3 | 2 | 27 |
| ...and one RETIRE per stretch | **33.9** | 54 | 59 | 3 | 2 | 27 |
| ...and one shared slow path | **31.1** | 43 | 51 | 3 | 2 | 27 |
| ...and the host pointer from a pool | | 38 | 47 | | | |

**The encoders always chose the 32-bit form.** `MOV`, `CMP`, and the
loads and stores of the frame and of the guest register file were
`MOV.W`, `CMP.W`, `LDR.W` and `STR.W` whatever their operands, though
Thumb-2 has 16-bit encodings for all four: `MOV` and `CMP` for any pair
of registers but SP and PC, `LDR`/`STR` for a low register at a word
offset from SP (to 1020) or from a low base (to 124) -- which is every
frame slot a small block has and the head of every frontend's register
file, reached through r4. They choose by operand now, and an access's
displacement is one `ADDW`/`SUBW` rather than `MOVW` and an `ADD`, and
a trap check compares with an immediate zero rather than materialising
one.

**CMP is the one with a trap in it**: T1 holds two low registers and T2
any pair, UNPREDICTABLE when both are low, and T1 handed r8 is the
defect this file's encoding hazards already record. `t2exec` executes
every pairing with values for which a compare of the wrong registers
gives other flags, and checks each form's *length* as well as its
answer, so a fall back to 32 bits is seen too; a mutant using T1 for
every pair fails three cases by name, and one scaling the 16-bit
offset wrongly fails three more. `t2-check-encodings.sh` holds the new
forms to `arm-none-eabi-as`.

27% fewer bytes, and **CoreMark's working set went from not fitting the
96 KB default to fitting it with room** -- which is a cliff, not a
slope. CoreMark x650, the firmware's count, each against a worktree at
the commit before and agreeing with the host's clock:

| | translations | compactions | cycles / insn | wall |
|---|---|---|---|---|
| 96 KB, before | 29,862 | 816 | 26.86 | 19.92 s |
| 96 KB, after | **294** | **2** | **15.71** | **11.65 s** |
| 32 KB, before | 346,178 | 19,453 | 151.68 | 112.56 s |
| 32 KB, after | 299,402 | 15,273 | 135.82 | 100.73 s |

**1.71x at the default** and 1.12x at 32 KB, where the hot set still
does not fit and the JIT still loses to the interpreter. `isatest` on the
board: 748 checks, 1,129 of 65,829 interpreted, as before; `crcfinal
0x25e3` and "Correct operation validated" in every row.

**Then the window guard, which was a third of every access.** It
subtracted the window's base, compared with the limit, tested the
alignment and branched twice, with the base and the limit each a
`MOVW`/`MOVT`: 34 bytes on every load and store. Now the offset is
rotated right by log2(size) after the subtraction, which leaves an
aligned offset as offset >> k and carries a misaligned one's low bits to
the top, so one unsigned compare against size >> k is the bounds test and
the alignment test together -- and the access undoes the rotation with
`[host, r2, LSL #k]`. The base and the limit are modified immediates
when they encode (RV32's 0x80000000 and a 164 KiB window both do), the
branch into the slow path and the one over it are the 16-bit forms
because each target is a few instructions away, the frame is set up and
given back with 16-bit `SUB/ADD SP`, and the slow path loads its
arguments with `MOVS` and `ADD rd, SP, #imm` -- the flags being dead
before a call. 16 bytes of guard where there were 34.

x650 against a worktree at the commit before:

| | translations | cycles / insn | wall |
|---|---|---|---|
| 96 KB, before | 294 | 15.70 | 11.66 s |
| 96 KB, after | 281 | **14.29** | **10.61 s** |
| 32 KB, before | 299,402 | 135.82 | 100.62 s |
| 32 KB, after | 264,568 | **117.63** | **87.18 s** |
| interpreter, same tree | | 111.22 | 82.42 s |

At 32 KB the JIT is now within 6% of the interpreter, from 22% behind.
`t2exec` runs the guard sequence at every edge -- the first and last
aligned slot, one past the end, below the base, each misalignment, at
all three sizes -- and the shifted access; it is a copy of
`emit_fast_guard`'s sequence built from the same encoders, not the
function itself, so the board's `isatest` (748 checks, 1,129
interpreted, unchanged) is what holds the lowering to it.

**Then `RETIRE`, 11% of what was left**: one 4-byte add per guest
instruction. `pass_merge_retire` keeps one per stretch between
observation points, carrying the count of the ones it absorbed -- see
[../jit/README.md](../jit/README.md). 3,291 adds became 1,429; x650
14.29 → 13.94 at 96 KB and 117.63 → 115.24 at 32 KB, against a worktree
at the commit before.

**On the N6's Cortex-M55**, where CoreMark already fitted the 128 KB
buffer, the same changes are the executed code getting shorter: x1500
19.76 → 17.09 cycles an instruction, 12.41 s → 10.73 s, against the same
baseline ([../jit/tuning.md](../jit/tuning.md#the-n6)).

**The peripheral window is inlined too, once armed**: the same guard
with the base as the host address, plus a test of each read-only hole
on a store. `mmiobench` 2.5-7x per peripheral access; see
[../performance.md](../performance.md#driver-performance-the-passthrough-window).

**Then the slow path, shared.** Every access carried its own call into
the checked accessor -- the cpu into r0, the spec into r2, an
out-pointer into r3, `MOVW`/`MOVT`/`BLX`, a compare for the verdict --
22 bytes of a load's 54. It is one `t2_mem_stub` now, in the hot
section, reached by `BLX r11`: an access puts its spec in r2 (bit 7 for
a store), calls, and takes the exit on `NE`; the stub returns a load's
value in r0, which is where the inlined path leaves it too, so the
dead-store rule now holds across a load as it does for anything else.
r11 came from the block's second argument (`emu_jit_block_arg`) in a
`MOV` before the chain entry -- two bytes a block, inherited by a
chained one -- and was the allocator's sixth register given up; on
x86-64 the fourth was already worth only 0.6%, and the 32 KB figures
below include the loss. Since 2026-11-18 the call is `LDR r12, =stub`
and `BLX r12`, and r11 holds the RAM window's address
([below](#the-ram-windows-address-in-r11)).

x650 against a worktree at the commit before, under two function
layouts, because 7% is inside what layout alone does on this part:

| | translations | cycles / insn, default | `-falign-functions=32` |
|---|---|---|---|
| 32 KB, before | 256,320 | 117.31 | 115.06 |
| 32 KB, after | **239,432** | **109.17** | **109.30** |
| 96 KB, before / after | 286 / 296 | 14.02 / 14.02 | |
| interpreter, same tree | | 110.46 | |

The translation count does not depend on layout, and is what says the
change is real. **At 32 KB the JIT is level with the interpreter** -- it
was 22% behind before the short encodings -- and at 96 KB, where
CoreMark fits, a slow path that is rarely taken changes nothing. On
ARMv7-M CoreMark at 32 KB, 238.19 → 226.09 (one layout). isatest, mmiobench and
every ARMv7-M, G4MH and PowerPC board guest pass through it.

**Then the host pointer, from a pool per block.** Every inlined access
built the window's host address with `MOVW`/`MOVT`, eight bytes. It
cannot come from a shared slot, because a frontend may change the
window between translations without a flush -- ARMv7-M's is wherever
the stack is -- and each block's guard is baked against its own. So
each block carries its own copy after its last instruction, and an
access loads it with `LDR.W rt, [pc, #imm12]`: four bytes, and four a
block for the word plus two of alignment half the time. The same pool
takes the window's base and limit when they are not modified
immediates, which is ARMv7-M's stack window. A value that needs only
`MOVW` stays one, and nothing else is pooled: a constant used once
costs eight bytes either way, and a load where `MOVW`/`MOVT` had none.
A block with a single access pays that too, which is why the pool is
worth 4 bytes an access less 4 to 6 a block rather than 4 an access.

Two things it relies on. **Block starts stay word aligned**, at
translation and through compaction: `Align(pc, 4)` rounds a load at
2 mod 4 differently from one at 0 mod 4, so a block moved by a halfword
would load its neighbour's bytes. And **`LDR.W` reaches 4095 bytes
forward**, which the end of a block may not be within; once the oldest
load waiting on the pool is 3 KB back, the pool is laid down in line
behind a branch, and a load still out of reach refuses the block rather
than loading the wrong word. That leaves 1,023 bytes for the IR
instruction lowered when it is checked, under a comment saying no guest
had a block that long -- and an m8 vector operation is over a kilobyte.
`vecops` declined 163 blocks on the F746 and 54 on the N6; the vector
lowerings check the pool between words now (`pool_check_reach`, where
the branch over it disturbs nothing live), and the same tree with only
those checks declines 64 and 36. The byte narrowing, before it
checked, had added 12 to the F746's.
`t2exec` checks the load from both halfword alignments with a decoy
word beside the literal, and the patcher's refusals; a mutant that
forgets the alignment loads `0x5678bd00` and fails by name.

RV32 CoreMark x650 at 32 KB, `-DEMU_JIT_BYTE_STATS=ON`, against a
worktree at the commit before -- the table above is 96 KB x120, so
these are not a row of it:

| | bytes / guest insn | LOAD | STORE | translations | cycles / insn | wall |
|---|---|---|---|---|---|---|
| 32 KB, before | 32.12 | 43 | 51 | 239,432 | 109.40 | 81.00 s |
| 32 KB, after | **31.17** | **38** | **47** | **226,794** | **106.01** | **78.48 s** |
| 96 KB, before / after | | | | 296 / 296 | 14.16 / 13.95 | 10.48 / 10.31 s |

The translation count is the layout-free figure, and the wall clock
agrees with the cycle counter. At 96 KB, where CoreMark fits, nothing
is retranslated and the difference is within layout: what that says is
that a literal load is not slower than `MOVW`/`MOVT` on the M7. ARMv7-M
CoreMark x40 at 32 KB, where the window's base is pooled as well:
226.94 → 223.46, 22,779 → 22,357 translations. isatest, mmiobench,
`t2exec`, `itblock`, PowerPC `alu` and `mmu` and the G4MH guest all pass
through it on the board.

### What a block shares with the blocks already there

ARMv7-M's and PowerPC's CoreMark do not fit the 96 KB buffer, and the
question after the bytes per operation was whether a block entered
part-way through another holds a second copy of its tail. The stats
build answers it too: each block's guest end is the largest pc its
frontend wrote after an instruction, taken before the passes elide the
writes, and as each block enters the cache the framework finds the
largest stretch of its guest code already in a resident block of the
same context (`overlap` in the `-- bytes --` report). On the F746 at
96 KB:

| CoreMark | bytes / guest insn | blocks sharing code with a resident one | of them begun inside one | guest bytes already resident | host bytes, prorated |
|---|---|---|---|---|---|
| ARMv7-M x200 | 31.23 | 1,739 of 2,551 (68%) | 1,455 | 83,306 of 117,008 (71%) | ~888 KB of 1.34 MB (66%) |
| PowerPC x40 | 42.10 | 643 of 1,609 (40%) | 476 | 20,700 of 67,752 (31%) | ~239 KB of 753 KB (32%) |
| PowerPC x200 | 41.95 | 2,022 of 4,659 (43%) | 1,452 | 63,856 of 197,776 (32%) | ~741 KB of 2.19 MB (34%) |

**Two thirds of what ARMv7-M CoreMark translates is a copy of code
already in the buffer**, and a third of PowerPC's -- mostly blocks that
begin inside another and run through its tail. The bytes per operation
are not the lever there: LOAD is 21% of ARMv7-M's at 39 bytes each,
STORE 9% at 48, and no operation is a third. ARMv7-M's blocks are long
(16.5 guest instructions on average, 516 bytes) and entered at many
points -- loop heads, return addresses -- each entry a new block to its
end.

**So a block stops before a known entry** (`emu_jit_entry_known`): the
translator asks, before every instruction after its first, whether a
block begins at that pc in this context, or did until compaction
evicted it, and if so ends with a constant exit to it, which chains.
Not before a pc the thrash detector has given up on, which is
interpreted to its next jump and cannot be chained to. A block
translated before an entry inside it was seen keeps its copy; the next
translation of it stops there. On the F746 at 96 KB, the same stats
builds:

| CoreMark | translations | compactions | host cycles / insn | wall |
|---|---|---|---|---|
| ARMv7-M x200 | 2,596 to **577** | 32 to **2** | 30.78 to **17.62** | 7.82 to 4.46 s |
| PowerPC x40 | 1,659 to **412** | 14 to **2** | 32.37 to **20.94** | 1.79 to 1.16 s |
| PowerPC x200 | 4,780 to **412** | 40 to **2** | 34.40 to **19.10** | 9.51 to 5.29 s |

Both now fit. **But the stop splits a block a hot path ran straight
through**, and where the buffer already holds the working set that is
all it does. Four rules, against a worktree at dfb2362, CoreMark under
the JIT on the F746 at two `.text` offsets, the retired count and CRC
the same in every pair:

| stop before a known entry | RV32 (64 KB) | ARMv7-M | PowerPC | G4MH (64 KB) |
|---|---|---|---|---|
| always | +4.3% | **-42%** | **-35%** | +3.3% |
| only translating a pc evicted before | -0.4% | -17% | -34% | +13.7% |
| ...or anything once a pc was given up on | -0.4% | -18% | -34% | +13.7% |
| ...and never before a pc given up on | -0.4% | -38% | -34% | +13.7% |

RV32's and G4MH's CoreMarks fit their buffers, and the gate cost G4MH
35% more block entries. **The reason was the dispatcher's linking**, not
the stop: it linked only the exits of the block it had called, and when
that block chained into others the exit taken was a later one's, which
then went through the dispatcher on every pass -- the gate's split put a
G4MH loop in three blocks, each dispatched 92,000 times. Searching the
chain for the exit after every return found them, and doubled RV32's
and ARMv7-M's CoreMark times (about 550 cycles a dispatch); searching
only after a return through an unlinked exit, which the block now says
(`EMU_JIT_RET_UNLINKED`), made every frontend faster, the stop rules
unchanged, at both offsets and with the retired count and CRC the same:

| CoreMark under the JIT, F746 | before | the linking fixed | and the stop in all four |
|---|---|---|---|
| RV32 x120 | 13.90 | 12.79 (**-8.0%**) | 13.30 (-4.3%) |
| ARMv7-M x200 | 17.53 | 16.49 (**-5.9%**) | 16.49 |
| PowerPC x40 | 20.72 | 19.88 (**-4.1%**) | 19.88 |
| G4MH (CC-RH) | 21.91 | 21.13 (**-3.6%**) | 21.92 (+0.1%) |

Host cycles per guest instruction; block entries fell 5-12%. With the
linking right, the stop in RV32 and G4MH still costs about 4% on these
CoreMarks, which fit their 64 KB: G4MH's translations halved and its
entries stayed level, so what is lost is inside the split -- a chained
hop, and the register traffic the passes can no longer remove across
it. **Where the buffer does not hold the working set the stop is what
counts**, and the linking fix alone is worse than none -- wall clock on
the F746, the retired count and CRC the same across each row:

| at a smaller buffer | before | the linking fixed | and the stop in all four |
|---|---|---|---|
| RV32 CoreMark x650, 32 KB | 41.48 s | 46.66 s (+12.5%) | **33.70 s (-18.8%)** |
| G4MH CoreMark, 32 KB | 6.44 s | 6.81 s (+5.7%) | **5.87 s (-8.9%)** |
| RV32 Whetstone, 32 KB | 3.80 s | 4.47 s (+18%) | **2.08 s (-45%)** |
| RV32 Whetstone, 16 KB | 8.11 s | 8.15 s | 7.93 s (-2.2%) |
| RV32 Whetstone, 8 KB | 16.92 s | 12.88 s | 13.24 s (-22%) |

**So all four translators stop, always**: the one rule never slower
than no stop on any row measured, at the price of RV32's and G4MH's
4% on a CoreMark that fits. Why the linking alone costs RV32 and G4MH
under pressure -- more links (894 against 548 in Whetstone at 32 KB),
twice the evictions, twice the pcs given up on -- was not run down; with
the stop, compactions fall instead
(1,335 to 606 on RV32 CoreMark x650, 253 to 178 on G4MH's).

In the state that ships, with the stop (2026-11-21, F746 at 32 KB), the
search limited to the called block against the whole chain: CoreMark x120
22.65 against 15.75, so the search is 30% better; x2000 21.49 against 24.46,
12% worse; Whetstone 42.02 against 41.31. On the host with the board's
tables 70% of CoreMark's evictions, and 86% of Whetstone's, are translated
again within two compactions, linking or not: the working set goes round a
buffer too small for it, and the long run is where that costs
([../jit/tuning.md](../jit/tuning.md#a-long-run-at-32-kb-two-equilibria)).

**But a block does not stop in the middle of its own loop** (RV32,
`rv_ir_loop_ahead`, 2026-12-28). The interpreter hands over wherever it
stands, and a loop it had once left at its middle was two blocks from then
on. Where the block sets the FPU's mode the two cannot chain: `sumf`, a sum
of floats, went through the dispatcher twice a turn and took 2.2 times as
long. Where it is a vector loop the second block has to ask for the vtype
that the first one knew: `deint`, 1.36 times. So those two go on past a known
entry when the code comes back to the block's start within 32 instructions;
any other loop does so only while the buffer has never compacted
(`emu_jit_has_compacted`), since past that a second copy is paid for in
evictions. F746, 600 iterations of CoreMark, the retired count and CRC the
same along each row:

| host cycles an instruction | every loop stopped in | no loop stopped in | the rule |
|---|---|---|---|
| CoreMark, 64 KB | 8.02 | **7.45** | 7.61 |
| CoreMark, 32 KB | 21.43 | 27.47 | **15.28** |
| Dhrystone, 64 KB | 11.19 | 10.51 | **10.49** |
| Whetstone, 64 KB | 27.20 | **26.86** | |
| Whetstone, 32 KB | **43.60** | 45.27 | 44.63 |

CoreMark at 32 KB settles in one of two states whatever is changed
([../jit/tuning.md](../jit/tuning.md#a-long-run-at-32-kb-two-equilibria)):
15.28 is the good one, and the column before it says only that going on
everywhere does not reach it. The other three frontends still stop at every
known entry.

The scan adds a field to each block entry, which the 72-byte assertion
allows in a stats build only: the build measures bytes, not time.

## What the dumps found, and what came of it

`-DEMU_JIT_DUMP=ON` and `scripts/board-jit-dump.py --classes`
([../performance.md](../performance.md#what-the-hot-translated-code-is))
sorted every sample CoreMark spent in translated code on the F746 by
what the host instruction was doing. Four frontends, 2026-11-18, as a
share of the time in translated code:

| | RV32 | ARMv7-M | PowerPC | G4MH |
|---|---|---|---|---|
| in translated code, of the run | 65% | 72% | 78% | 66% |
| guest register loads and stores | 18% | 16% | 10% | 8% |
| frame loads and stores (spills) | 9% | 20% | 19% | 3% |
| the RAM window's guard | 12% | 8% | 6% | 6% |
| constants (`MOVW`/`MOVT`) | 11% | 11% | 8% | 14% |
| everything else, mostly arithmetic | 14% | 26% | 38% | 43% |

and the code behind the shares, read block by block:

- **A zero register was a register.** RV32's `c.mv` is `add rd, x0,
  rs2` and its `bnez` compares with x0; the GET of x0 was lowered to
  `MOVW rd, #0`, so `x + 0` was an add and every branch on zero a
  compare of two registers. `pass_reg_traffic` makes it a `CONST` now
  (`zero` in the `-- ir --` line), which `pass_fuse` folds.
- **A compare with a constant took a register for it** -- spilled to the
  frame and reloaded, in ARMv7-M's loop. A `CONST` whose one reader is
  an `EXIT_IF`'s or `SETCC`'s right operand, and that `CMP` or `CMN`
  encodes, is not emitted; the compare takes it (`kcmp_scan`).
- **A value in r0 reached only a left operand.** `str r0, [sp, #44]`
  then `ldr r1, [sp, #44]` ran all through ARMv7-M's and PowerPC's hot
  loops: the reload elision handed r0 to the next instruction's left
  operand only. `use_reg_b` hands it to the right one where the left did
  not go through r0, and the store is skipped where that reader is the
  only one (`reads_b_after_a`).
- **A mask whose complement encodes was materialised**: `0xFFFFFFF0`,
  every flag word's and PowerPC CR field's, was `MOVW`+`MOVT`+`AND`; it
  is `BIC #15` now, as `ORN` and `SUB` take an `ORI`'s and an `ADDI`'s.
- **G4MH's flags were built a bit at a time**: four flags, each `LSR`,
  `AND`, `LSL`, `ORR`, then the mask -- 22 instructions. A run of flags
  adjacent in the APSR and in the same order in the guest's word is one
  `UBFX` and one `BFI` straight into the loaded word: Z,S sit as the
  APSR's Z,N and OV,CY as V,C, so two runs, five instructions with the
  borrow's `EOR`. A condition is read with one `UBFX`.

CoreMark under the JIT on the F746, host cycles per guest instruction,
against the commit before (d488572), both layouts, retired counts and
CRCs equal:

| | before | after | |
|---|---|---|---|
| RV32 | 10.26 | 9.86 | -3.9% |
| ARMv7-M | 13.40 | 11.82 | -11.8% |
| PowerPC | 17.69 | 14.11 | -20.2% |
| G4MH | 18.74 | 15.74 | -16.0% |

What is left is mostly the flag ISAs' flags: PowerPC's `cmpwi` still
computes LT, GT and EQ as three compares and assembles the CR field
before a `bne` takes it apart again, and ARMv7-M stores four words of
lazy flag state at every flag-setting instruction. (Both went on
2026-11-20: CR is eight words, the flags one.)

### The RAM window's address in r11

Every inlined access loaded the window's host address from the literal
pool -- `LDR ip, [pc, #...]` -- and then accessed through it. It lives in
r11 now, loaded once at the chain entry of a block with an inlined
`LOAD` or `STORE`: past the entry a predecessor jumps to, so whatever it
left in r11 does not matter, and before the body, so a back edge does
not reload it. r11 held `t2_mem_stub` before; the stub and the IBTC's
are reached through a literal into r12, on the slow path and at a
computed exit, where the add from r11 was.

r11 could instead go back to the allocator, its sixth register. Both
were measured against the tree above:

| | above | r11 the RAM's | r11 allocated |
|---|---|---|---|
| RV32 | 9.86 | 9.49 (-3.8%) | 9.69 (-1.7%) |
| ARMv7-M | 11.82 | 11.45 (-3.1%) | 11.59 (-2.0%) |
| PowerPC | 14.11 | 13.68 (-3.1%) | 13.81 (-2.1%) |
| G4MH | 15.74 | 15.40 (-2.2%) | 15.76 (+0.1%) |

On the N6's M55 the two together, against the same commit before:
RV32 CoreMark 13.74 to 12.71 (-7.5%, -7.9% at the other layout), G4MH
25.26 to 19.67 (-22.1%, -22.5%), retired counts and CRCs equal.

### Then the flags

Three changes for what the flag ISAs still paid, two in the shared IR
and one in a frontend, each measured as the four frontends' CoreMark on
the F746 against the tree above, both layouts, retired counts and CRCs
equal:

- **A condition read straight from the subtract that set it**
  (`pass_cond_forward`): G4MH's `cmp r6, 0; bz` was SETF, then GETCOND
  loading the PSW back and extracting Z, then a compare of that with
  zero. A GETCOND after a FS_SUB SETF, nothing between that may write
  the flag word, is the compare of the subtract's operands -- only for
  the ten compare conditions, and only where the target maps every flag
  the condition reads (an unmapped V reads 0, and LT is then S alone).
  The SETF still runs: the flags are the guest's.
- **A branch on a compare's 0/1 is a branch on the compare**
  (`pass_fuse`): `EXIT_IF(x != 0)` where x is a single-use SETCC becomes
  `EXIT_IF` on the SETCC's condition, `== 0` on its inverse.
- **PowerPC's CR field from two compares** -- `2 << (lt + ne)`, less
  implying not equal, where it was three compares each shifted to its
  bit -- **and a branch on a field a compare just set compares the
  compare's operands** (`crbit_cmp`), unless a PUT of the CR or a helper
  came between.

| | above | flags | |
|---|---|---|---|
| RV32 | 9.49 | 9.49 | 0.0% |
| ARMv7-M | 11.45 | 11.47 | +0.2% (noise: the other layout 0.0%) |
| PowerPC | 13.68 | 13.28 | -2.9% |
| G4MH | 15.40 | 14.41 | -6.4% |

G4MH's run forwarded 110 conditions (`cond` in `-- ir --`). Neither RV32
nor ARMv7-M emits SETF or GETCOND -- ARMv7-M's flags are guest
registers and its branches compare them already -- so their rows are
the check that nothing else moved.

### And the spills

The allocator leaves a value read only by the next instruction to r0,
where the reload elision carries it for nothing -- and where that next
instruction did not take it from r0, it went to the frame and straight
back: a store's value, a load's address, a shift's count, a divide's or
a multiply-high's operands. `use_reg_fwd` takes each of them from r0
where nothing in the instruction has written r0 yet, and `takes_from_r0`
is the table the skipped store follows, line for line. And a register
shift masks its count with `AND #31`, one instruction where it was
`MOVW` and `AND`.

| | flags | spills | |
|---|---|---|---|
| RV32 | 9.49 | 9.23 | -2.7% |
| ARMv7-M | 11.47 | 11.31 | -1.4% |
| PowerPC | 13.28 | 12.46 | -6.2% |
| G4MH | 14.41 | 14.30 | -0.8% |

### PowerPC's CR field in one operation

`EMU_IR_CMP3`, a three-way compare -- 8, 4 or 2 for less, greater,
equal, signed or not -- is PowerPC's CR field less SO: on Thumb-2 `MOV
#2`, the `CMP`, then `IT LT; MOV #8` and `IT GT; MOV #4` (a MOV in an IT
block leaves the flags for the second), on x86-64 two `CMOV`s after one
`CMP`. It was two compares, an add and a register shift. PowerPC
CoreMark on the F746 12.47 to 11.36 (**-8.9%**) at both layouts, the
other three frontends -- which do not use it -- within 0.2%.

### The profile again, after all of it

The same dumps of the four CoreMarks with 59b72b2, as a share of the time
in translated code (the first reading in brackets):

| | RV32 | ARMv7-M | PowerPC | G4MH |
|---|---|---|---|---|
| guest register loads and stores | 22.8% (18) | 23.9% (16) | 11.1% (10) | 20.2% (8) |
| frame loads and stores | **1.0%** (9) | **5.0%** (20) | **4.9%** (19) | 1.0% (3) |
| the RAM window's guard | 8.5% (12) | 7.2% (8) | 6.1% (6) | 1.6% (6) |
| constants | 8.9% (11) | 9.7% (11) | 10.0% (8) | 5.2% (14) |
| arithmetic | 14.6% (14) | 27.2% (26) | 38.0% (38) | 28.5% (43) |

The spills are most of what went; the rest is shares rising as the
whole shrank. What it points at next: ARMv7-M's stores to the cpu --
17.2% of its time, four flag words at every flag-setting instruction --
and PowerPC's arithmetic, its CR field still built in IR. (Both went
on 2026-11-20.)

### By mnemonic: PowerPC and G4MH

The class table above put PowerPC's arithmetic at 38% and G4MH's at
28.5%; a class does not say which instruction. Dumps of df58293
(`-DEMU_JIT_DUMP=ON -DEMU_PC_PROFILE=8000`), samples in translated code
by host mnemonic:

| PowerPC (376 samples) | | G4MH (820) | |
|---|---|---|---|
| add | 10.3% | ldr | 18.3% |
| mov | 10.0% | **bfi** | **14.3%** |
| cmp | 10.0% | add | 9.0% |
| ldr | 8.3% | **mrs** | **6.8%** |
| sub, str | 7.7% each | mov | 6.4% |
| **rev, rev16** | **9.7%** | sub | 6.3% |
| orr | 4.7% | **ubfx** | **5.7%** |

**G4MH's is its SETF**: MRS, the PSW loaded, UBFX and BFI for Z,S then
OV,CY, the PSW stored -- ten instructions after each flag-setting add,
and 27% of its translated time before counting the PSW's share of the
loads. Counted
on the host, 392 SETFs survive the dead-flag pass in CoreMark's blocks
and only 52 of them for a load or store that might fault after them;
the rest are live at the block's exit, where an interrupt may read the
PSW. So moving them into the slow paths of accesses would save little;
only flags kept as their operands and derived when read would. What
was done instead is ARMv7-M's: the flags in a word of their own while
translated code runs, so a SETF is SUBS, MRS, an EOR for the borrow, an
AND and a store (`flags_alone`) -- G4MH CoreMark **11.3-11.5% faster**,
ARMv7-M's 6.6-7.1%
([../frontend/g4mh.md](../frontend/g4mh.md#the-flags-apart-from-the-psw-2026-11-21)).

Profiled again after that (G4MH CoreMark, 655 samples in translated
code), the SETF is still the most of it: `add` 11.0%, `and` 10.7%,
`sub` 8.9%, `eor` 8.7%, `mrs` 7.8%, `str` 8.5% -- the operation and its
recompute, the mask, the borrow, the APSR. **Computing the operation
flag-setting for its SETF, measured and not kept** (2026-11-21,
`wip/setf-fuse`): an ADD or SUB whose SETF of the same kind and
operands follows becomes ADDS or SUBS, and the SETF skips its own.
Looking at the next live instruction it fused 2 of the 392 SETFs --
the translators PUT the result in between -- and past those PUTs 208;
on the F746 G4MH CoreMark moved +0.24% / +0.16% and ARMv7-M's was
2.85% / 3.54% *slower*, which was not run down. What was left of the
SETF was the mask and the borrow. **The mask is gone** (2026-11-22):
the word's bits beside the four are undefined, and the SETF stores the
APSR as MRS gives it, Q and GE included -- every reader takes the four
alone, `EMU_JIT_DIFF` compares the word through their mask, and fuzz-ir
starts an alone target with junk beside them. G4MH CoreMark **1.67%
faster** at both layouts, ARMv7-M's 1.48% / 1.38%
([../frontend/g4mh.md](../frontend/g4mh.md#the-flags-apart-from-the-psw-2026-11-21)).
The borrow's EOR is left, and stays: holding CY inverted would put it
in every add's SETF instead, and G4MH CoreMark runs as many of each on
that path (2,586,876 adds and 2,628,151 subtracts, counted on the host
by an increment in x86-64's SETF, a measurement not kept). What was left
was another design, and is what there is now
([below](#the-flags-kept-in-the-apsr-2026-12-31)).

What the dump did show was two `mov`s before each `adds`: the SETF
lowering copied its operands into r0 and r1 whether or not they were
already in allocated registers. Taking them where they are (`use_reg`)
made G4MH CoreMark **1.6% / 1.7% faster** at two layouts (14.40 to 14.17
and 14.16), ARMv7-M, which had no SETF yet, within layout (+0.18%).

**PowerPC's `cmpw` is thirteen**: the three-way compare (six), the
summary overflow from XER (three), and the CR's read-modify-write for
the one field it changes (four). With a word a field (`crf[8]`,
[../frontend/ppc.md](../frontend/ppc.md#the-jit)) that is a store, and
PowerPC CoreMark is 6.1-6.3% faster. Its loads and stores swap bytes (rev, rev16: 9.7%), the price of
a big-endian guest in little-endian RAM; and the RAM window's guard is
6.6%.

Profiled again on 2026-11-22, at 400 iterations so that the run gives
the profile more than a few hundred samples (3,334 in translated code,
of 4,990; at 40 the run is 0.64 s of samples, the dumps' printing
taken out): `ldr` 11.9%, `mov` 8.8%, `add` 8.2%, `cmp` 8.0%, `str`
7.9%, `sub` 7.7%, `movw` 7.0%, byte swaps 9.0% (`rev` 6.3%, `rev16`
1.7%, `revsh` 1.0%); by class, ALU 33.1%, a block's frame -- the
nine-register push and its pop -- 9.1%, constants 8.8%, branches
8.6%, the RAM guard (`sub #0x80000000`, `ror #2`, the compare and
`bcs`) 6.5%. A `cmpwi` was still thirteen:

```
movw  r6, #0          @ the immediate, in a register
movw  r8, #2          @ CMP3: EQ, then LT or GT under IT
cmp   r7, r6
it lt ; movwlt r8, #8
it gt ; movwgt r8, #4
ldr.w r0, [r4, #168]  @ XER
str   r0, [sp, #40]   @   spilled
lsr   r0, r0, #31     @   SO
orr   r0, r8, r0
str.w r0, [r4, #164]  @ the field
```

The four for SO are gone: SO is in the context, a constant 0 in a
block built with it clear, and the two instructions that may set it end
such a block (PowerPC CoreMark 3.4-3.6% faster,
[../frontend/ppc.md](../frontend/ppc.md#what-it-is-worth)). So is the
`movw`: the compare by immediate (`kcmp_scan`) took a constant with one
reader, an EXIT_IF or a SETCC, and a `cmpwi`'s goes to CMP3 and to the
branch that compares the same operands. CMP3 is a reader now, and a
constant is folded when every one of its uses is such a compare,
counted against the IR's `uses` -- a reader the scan cannot see would
read a register nothing wrote. A `cmpwi` is seven: `movw #2`,
`cmp #imm`, the two predicated moves, the store. PowerPC CoreMark on
the F746 **0.49% / 0.58% faster**, RV32, ARMv7-M and G4MH within
±0.2%. The allocator runs before the scan, so a folded constant may
still hold a register it never fills -- and giving it back is not
worth it: with the scan run first and its constants skipped
(`emu_ir_regalloc_skip`, `wip/kcmp-no-register`), PowerPC CoreMark on
the F746 was **0.83% slower** at both layouts, and RV32's and G4MH's
translated code byte for byte the same (58,324 and 45,944 bytes, every
counter equal) -- the constants the scan folds are PowerPC's three-way
compares' alone (2026-11-29). Not kept.

Profiled again on 2026-11-28, after the SO context, the compare by
immediate and the cap's check (3,073 samples in translated code): the
frame fell to 7.3% and the retired count to 3.5%, and nothing large is
left but the byte swaps. Stores to the core state are the largest class,
10.8%: in the hottest block, 9.2% of the run, five stores -- three guest
registers, a CR field, the exit pc -- each a stall's worth of samples,
and structural while guest registers live in the core state between
blocks. Then byte swaps 8.6%, constants 8.6%, the RAM guard 7.3%, the
frame 7.3%, compares 7.2% (the cap's `cmp #128` at each chained exit
1.5% of it).

### The flags kept in the APSR (2026-12-31)

A guest's compare and its branch were two compares, SETF's for the word and
EXIT_IF's on the same operands; its add was three, the sum, the sum again for
its flags, and the compare of it with zero. Three things are done about it,
and none of them saves the guest's flags anywhere but in their word.

- **Whose flags the host's are is remembered** (`g_apsr`): of `a - b`, of
  `a + b`, of a result, or its N and Z alone. What a SETF stores with -- MRS,
  EOR, STR, UBFX, BFI -- writes none, and neither do most lowerings
  (`keeps_apsr`), so a SETF, EXIT_IF, SETCC or CMP3 of the same operands takes
  the flags that are there. `a - 5` and `a + -5` are one thing, but for 0 and
  the most negative.
- **The operation itself sets them where somebody wants them** (`apsr_wanted`,
  a few instructions ahead): ADDS for the add, ANDS for a mask that a branch
  asks about. And where what is there is nobody's, the sixteen-bit forms are
  free to use, which outside an IT block all write flags: `adds r0, #1`,
  `movs r2, #0`, `ands r0, r1`, `lsls`.
- **A SETF that only a side exit can show is made there** (`emu_ir_sink`).
  Compiled code is a compare, a branch, and the next compare, which writes the
  word over before anything reads it: the first word was for the branch's
  taken path alone, and is stored on that path, with the arithmetic that is
  for it. The passes help: a branch on an add's flags goes to the sum
  (`pass_cond_forward`), so that nothing reads the word at all.

An access is a barrier to the last of these, for this backend has no slow path
to make a write in. Registers' PUTs are not sunk: it saved a store and kept
the value's register longer, and CoreMark was no faster on four frontends.
Nor do the flags cross a chained exit: an interrupt taken between two blocks
would show the guest's handler a word nobody had stored.

Host cycles an instruction, CoreMark under the JIT on the F746, against
a72ec7b5; both layouts alike, output and retired counts the same:

| | before | after | | code |
|---|---|---|---|---|
| G4MH | 10.73 | 10.20 | **-4.9%** | 45,944 to 43,966 |
| ARMv7-M | 9.60 | 9.26 | **-3.5%** | 83,772 to 76,310 |
| 68000 | 12.83 | 12.39 | **-3.4%** | |
| ARMv8-M | 9.50 | 9.18 | **-3.4%** | |
| PowerPC | 8.03 | 7.79 | **-3.0%** | 73,152 to 69,456 |
| RV32 | 7.86 | 7.83 | -0.4% | 63,712 to 62,518 |

RV32 has no flags: what it gains is the short encodings. The 68000's is of 600
iterations; at 60, 1.3 seconds, it read 1% slower, which was the translator.

**What it broke, and what found it.** A code cache whose table filled before
its bytes ([../jit/tuning.md](../jit/tuning.md#framework-table-sizes)); on
x86-64, a value that the taken path alone had loaded, used after the exit
(ARMv7-M's `spwrite`, one line of it); and a condition taken from the sum when
the word had been written since the add (`flags-written-after-an-add`, five of
seven fuzzers in 70 seconds, after a whole ctest that was green); and a SETF
kept for an exit and made there over a later write of the whole word
(`test_sink_flag_word`), which showed only once the replay
[had its ADDs back](../fuzzing.md#a-replay-with-no-add-in-it).

**Checked**: `t2-check-encodings`, 263 instructions; the unit tests
`test_cond_forwarded_add`, `test_sink_places`, `test_sink_flag_word` and
`test_lower_sunk`; and
`ir-guest.py` on three cores, with inputs that are compares and side exits
(`tests/ir-board/draw-exits.py`): the flags of an operation, of its result, of
the same value against a number or its negation, and a branch on any of them.
The whole corpus on them and on the F746, none different. Of 274 mutants of the
new lines 118 live on 3,200 of those inputs: they lose a saving and no result,
or are CMP3's, which that draw has not and the corpus finds. One was neither, `a + 0x80000000` for `a - 0x80000000`, which are one
number with two Vs, and has its input now (`add-of-the-most-negative`).

### A loop's guest registers in host ones: measured, not kept

Not the whole-block register cache above, which lost 15.5%: a block
that branches back to its own start keeps its most used guest registers
in host registers for the loop -- loaded once before the body, read and
written as registers, written back at every exit, before a memory
access's slow path (whose accessor may enter an exception, which reads
them) and nowhere on a trap's way out, where the exception entry may
have written one itself (ARMv7-M's sp and lr). Blocks that call a
helper or touch the FP unit were left alone. The dumps had put its
ceiling low: only 14-33% of the time in translated code is in blocks
that loop on themselves, and guest register traffic there was 3-4% of
CoreMark's run.

Correct by the board's replay of the fuzz-ir corpus and by every
CoreMark's retired count and CRC, and on every frontend reached
(`loops N blocks` in the `-- ir --` report: 42 ARMv7-M blocks, 25 RV32,
14 PowerPC, 2 G4MH). Against the tree with r11 the RAM's:

| | r11 the RAM's | two cached, from the allocator | one cached, in lr |
|---|---|---|---|
| RV32 | 9.49 | 9.49 (0.0%) | 9.36 (-1.3%) |
| ARMv7-M | 11.45 | 11.87 (+3.6%) | 11.41 (-0.4%) |
| PowerPC | 13.68 | 14.03 (+2.5%) | 13.94 (+1.9%) |
| G4MH | 15.40 | 15.46 (+0.4%) | 15.44 (+0.3%) |

Two registers taken from the five the allocator has cost more spills
than they saved loads. One in lr costs the temps nothing -- lr is free
in a block's body except in the vector and FP lowerings, which such a
block does not have, and is reloaded after a slow path's call -- and
is still a loss on PowerPC, whose cached loops run few iterations an
entry and pay the load before and the store after for little between.
Kept on `wip/t2-loop-cache`.

### ARMv7-M's flag stores as STRD: measured, not kept

The profile above put ARMv7-M's stores to the cpu at 17.2% of its
translated time, and 47% of its PUTs are the flags: four adjacent words
(N, Z, C, V) written in a row, N and Z often the same value. A PUT
followed by a PUT of the next word was lowered as one STRD. ARMv7-M's
translated CoreMark went from 89,576 bytes to 86,988 (-2.9%), with the
same block entries, and ran **0.97% slower** at both layouts (11.29 to
11.40; RV32 unchanged at 9.22). Why was not measured: fewer bytes and
the same stores did not make less time, and what is left to try is
storing fewer of the four. Kept on `wip/t2-strd-flag-stores`.

## The guest-RAM window

A frontend may offer a window (`emu_ir_fastmem_t`) that a `LOAD` or
`STORE` can reach without calling a helper: one unsigned compare against
the window and an alignment test, then a plain access, with the checked
accessor as the slow path. **The frontend refuses whenever an access
could mean more than a move** — RV32 offers it only with PMP, paging and
Sdtrig all idle, because the inlined path writes guest RAM without
asking anyone.

That is the rule the hand-written backend learned on hardware and it
still holds: anything `rv_hart_load`/`rv_hart_store` does beyond the
access itself — a reservation, a permission, a translation — has to be
answered by whoever inlines the access. The peripheral window is the
second one (`emu_ir_ptwin_t`), offered only once a guest has made enough
passthrough accesses to pay for the bytes; see "Where the bytes go"
above.

**The image window is the third (`emu_ir_rom_window`), and here it is
not in line.** A load that misses the RAM window ends in the shared
memory stub, as before, and the block marks it `T2_MEM_ROM_OK` when it
was lowered with the window. The stub then tries the image first --
inside it and aligned, a move from the image's address in the board's
flash -- and calls the accessor otherwise. The mark is per access
because the window is only sound where the RAM window is: a block lowered
under PMP, paging or an MPU has its image reads checked as before.

It was in line first, as on x86-64 ([x86_64.md](x86_64.md#the-image-window)),
and was measured both ways. Host cycles per guest instruction, against a
worktree at the commit before, guest output identical in every row:

| | no window | in line | in the stub |
|---|---|---|---|
| F746 RV32 Dhrystone | 27.84 | 14.54 | **16.41** |
| F746 RV32 Whetstone | 40.41 | 32.94 | **32.96** |
| F746 RV32 CoreMark x120 | 14.66 | 14.51 | **14.56** |
| F746 ARMv7-M Dhrystone | 36.78 | 22.58 | **22.73** |
| F746 ARMv7-M CoreMark | 34.65 | 49.19 | **33.51** |
| F746 ARMv7-M crypto | 30.27 | 27.54 | **26.81** |
| F446 RV32 Dhrystone | 38.97 | 30.15 | **32.95** |

**In line is 9-13% faster on Dhrystone and 42% slower on ARMv7-M
CoreMark**, which reads a constant table in `.text` often enough to arm
and was already near the edge of its 96 KB cache: 26 bytes more on
every load took it from 1,653 translations to 3,615. In the stub a load
is 38 bytes armed or not -- CoreMark armed from the start is 31.38
bytes a guest instruction, as unarmed -- so the window cannot push a
working set out of the cache. The stub was kept for that.

`isatest` passes its 896 checks. CoreMark x650 at 32 KB still validates
(`crcfinal 0x25e3`, 8,485 compactions, 78.7 s by the host against 79.8
by the firmware). ARMv7-M's `t2exec`, `itblock` and `nvic` print what
they printed before.

**And the flush that arms it is worth more than the arming.** With the
window from the start, so that there is nothing to arm, RV32 Dhrystone
runs at 19.19. With one flush forced after start-up and nothing else
changed, 15.96. Arming by use flushes at about that point, and the
steady-state loop is retranslated into an empty buffer, in order; that
is most of the difference between 16.41 and 19.19. It was a question
about layout, not about the window: the start of the buffer was the 9 KB
of it in DTCM, and with the buffer placed first in DTCM the flush no
longer matters (14.33 from the start, 14.41 armed;
[../performance.md](../performance.md#the-jit-buffer-in-dtcm)).

**An access may be predicated** (`emu_ir_mem_if`, the `c` operand), for
ARMv7-M's loads and stores inside an IT block: `CMP` of the predicate
against zero and a `BEQ.W` round everything the access emits -- guard,
inlined path and helper call alike -- placed after the address is in r1
so the reload elision still reaches operand `a`. Six bytes, and the
predicate's load where it has no register -- only where a frontend asks
for it.

## The data TLB probe

Below M-mode the frontend offers a table instead of a window
(`emu_ir_dtlb_t`; [x86_64.md](x86_64.md#the-data-tlb-probe) has the
idea). With the address in r1, and r0, r2 and r12 free until the slow
path:

    tst.w r1, #size-1 ; bne slow
    (store) ldrb r0, [r4, #guard] ; cmp r0, #0 ; bne slow
    lsr.w r2, r1, #12 ; and.w r0, r2, #mask
    add.w r0, r4, r0, lsl #4
    ldr.w r12, [r0, #table + tag] ; cmp r12, r2 ; bne slow
    ldr.w r12, [r0, #table + addend]
    ldr rt, [r12, r1]

The window's rotate-and-compare cannot serve here, because the tag has
to be compared whole; alignment is its own `TST`. On the F746, measured
on sv32bench with `-DEMU_JIT_BYTE_STATS=ON`: a load 40 bytes against
the window's 35, a store 49 against 44. The hart's table sits about
1.5 KB in, inside `LDR.W`'s 4095 -- the probe moves the base into r0
when it does not, so a larger hart costs two instructions rather than
a wrong offset. `add.w r0, r4, r0, lsl #4` is `eb04 1000` by the
assembler, which is what `t2_add_lsl` emits: its shift splits imm3:imm2
like every other here.

What it bought, with the paged kernel's 4.2x gap on the host as the
figure to beat:

| sv32bench, translated | parent | data TLB |
|---|---|---|
| F746, paged | 142.15 cycles/insn, 5.58 s | **9.47**, 0.36 s |
| F746, bare | 8.18 | 8.22 |
| N6, paged | 108.70, 1.56 s | **13.92**, 0.18 s |
| N6, bare | 12.09 | 12.09 |

The seconds are from the host end of the UART. Bare does not use the
table, and 8.18 against 8.22 is inside what moving `.bss` alone does
to the parent (13.88-14.17 on CoreMark, `-DEMU_LAYOUT_PAD_BSS`). Three
mutants of this probe -- no alignment test, no reservation guard, the
store reading the load tag -- each fail isatest on the board by name.

## History: the framework port

Porting onto the shared IR framework cost 4× at first, in four separate
ways, while every suite passed throughout: CoreMark went 79,502 ticks to
321,035 with `isatest` still passing. The causes, in order of size, were
a gate copied from the x86-64 backend that sent everything after the
first PMP entry to the interpreter, overflowed blocks being treated as
declined, a direct-mapped hash, and six indirect calls per dispatch.
Each is written up in [../jit/README.md](../jit/README.md).

Inlining the emitters was **neutral** (LTO already did it). Do not
re-try it.
