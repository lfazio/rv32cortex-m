# The G4MH frontend

`include/g4mh/` and `src/frontend/g4mh/` — Renesas RH850 G4MH, the second
frontend, which exists mainly to keep `emu_cpu_ops_t` honest: if a third
ISA needs something neither has, it belongs in the contract rather than
in a platform `#ifdef`.

## Running and debugging one

```sh
cmake -B build/g4 -DEMU_PLATFORM=host -DEMU_GUEST_ARCH_G4MH=ON
./build/g4/emu-host --frontend g4mh tests/guest/g4mh/guest.bin
./build/g4/emu-host --frontend g4mh --jit tests/guest/g4mh/guest.bin
```

`tests/guest/g4mh/` holds a CC-RH-built guest and its listing, so the one
cross-check this frontend has -- interpreter against JIT -- is
reproducible from the tree. `scripts/report-figures.sh` runs both and
prints them side by side.

`--gdb` works: `src/frontend/g4mh/g4mh_gdb.c` supplies the target
description, and the register layout was taken from gdb rather than
inferred (`maint print registers` under `set architecture v850:rh850`).
Two things about it are worth knowing before trusting a session -- gdb
carries `fp` as a *raw* register that the architecture does not have, so
it is reported as the EABI's r29; and gdb's v850 backend **rejects**
target-supplied registers, so its built-in numbering is the contract and
the served XML documents it without being able to enforce it.
`test_gdb_layout` is what holds the two together.

**Every stop reply named the wrong register until `pc_regno`.** The stub
expedited the pc as register `nregs - 1`, which here is `fp`, not the pc
at 64. gdb then lacked the pc, fetched the whole register file and so
overwrote the bogus `fp` -- nothing looked wrong, and the expedite never
saved a round trip. `scripts/gdb-check.sh` compares the number sent with
gdb's own.

---

**There is no reference model.** RV32 has riscv-arch-test, the Berkeley
suite and Sail to disagree with. G4MH has hand-written unit tests, a
second *encoder* (CC-RH), and a compiled guest — and nothing at all that
will tell you an **answer** is wrong. Treat any G4MH semantic result as
verified only as far as `tests/unit/test_g4mh.c` reaches.

Runs on a host and as firmware. What it *backs* of the U2B6's memory map
is a build setting -- 128 KiB of cluster RAM and 64 KiB of local RAM by
default on a host, 32 and 16 on a board, where those bytes are the code
cache's and the guest's -- and code flash supplied by the platform
rather than allocated. See [../memory.md](../memory.md), and
[../jit/tuning.md](../jit/tuning.md) for what the board sizes bought.
`scripts/g4mh-build-coremark.sh` builds CoreMark with CC-RH, from the
same port as every other frontend's: 21.9M instructions for 40
iterations, twice RV32's.


**Implemented.** Formats I and II (the 16-bit reg-reg and imm5 ALU),
III (`Bcond disp9`), IV (`SLD`/`SST` .B/.H/.W through EP), V (`JR`/`JARL
disp22` and `disp32`), VI (the imm16 ALU group), VII (`LD`/`ST` .B/.H/.W
`disp16`), VIII (the memory bit ops), `MOV imm32`, and the Format X
system group: `LDSR`, `STSR`, `TRAP`, `EIRET`/`FERET`/`CTRET`, `HALT`,
`DI`/`EI`, `CLL`, the register-form shifts, `MUL`/`MULU`, `DIV`/`DIVU`,
`SETF`, `CAXI`, `LDL.W`/`STC.W`, the swap and bit-search group.

Plus the set a compiler actually emits, added later: `PREPARE`/`DISPOSE`
with the full list12, `CALLT`, the unsigned loads `LD.BU`/`LD.HU` and
`SLD.BU`/`SLD.HU`, the branchless `CMOV`/`ADF`/`SBF`/`SASF`, `MAC`/`MACU`,
`BINS`, `ROTL`, `LOOP`, `PUSHSP`/`POPSP`, `JARL [reg1], reg3`, and
`JMP disp32`.

And the set a *compiled* guest needs, which is a different set again --
found by running one rather than by reading the manual: the three-operand
register shifts `SHR`/`SAR`/`SHL reg1, reg2, reg3`, the high-speed divides
`DIVQ`/`DIVQU`, the halfword divides `DIVH reg1, reg2, reg3` and `DIVHU`,
and the imm9 multiplies `MUL`/`MULU imm9, reg2, reg3`. Single-precision
floating point is implemented on SoftFloat behind `G4MH_EXT_FPU`.

Then the slots that had to be *enumerated* rather than extended:
`CLIP.B`/`.BU`/`.H`/`.HU`, the narrow atomics `LDL.BU`/`LDL.HU` and
`STC.B`/`STC.H`, `FETRAP`, `SYSCALL`, and `CACHE`/`PREF` as no-ops.
`RESBANK` restores from a register bank ([Register banks](#register-banks));
it used to report RIE, because running it as `DI` -- which is what
decoding on reg2 alone did -- was worse than saying so.

Everything else raises `G4MH_EXC_RIE` -- which is the correct report for
an unimplemented encoding **only if something catches it**. See the entry
below on what RIE actually does in a flat guest, because for the whole
life of this frontend it did not report anything at all.

**Not implemented, roughly in the order a real guest would miss them:**

| gap | why it matters |
|---|---|
| the `.S4` SIMD group and `LDV`/`STV`/`MOVV`/`SHFLV`/`TRFSRV` | 59 encodings taking `wreg` operands — a second register file, i.e. a coprocessor rather than a handful of instructions. Out of scope rather than missing |
| `DIVQ`/`DIVQU` with `reg2 == reg3` | the manual leaves the flags undefined there; this treats it as the ordinary case |

**`LDM.MP` and `STM.MP` are implemented**, and were the last two
encodings this frontend declined. They had been listed here as blocked on
the MPU, correctly: they move `MPLA`/`MPUA`/`MPAT` entries, and until an
access check consulted those registers, executing them would have moved
guest memory into state nothing enforced — which is worse than RIE
because it looks like it worked. The MPU enforces now, so they can.

`reg2` is `eh` and `reg3` is `et`, walked ascending "regardless of the
value of MPIDX" — so this is the one path that reaches the entry array
without the window, three words per entry, MPLA then MPUA then MPAT, with
the address running on across entries rather than restarting. `reg1`
keeps its value, which the manual states outright and which would
otherwise be inferred from the loop.

They were also the frontend's **first privilege check**: SV-privileged, so
`PSW.UM` set raises PIE (`A0H`, FE level, a code from the U2B hardware
manual: the software manual describes the instructions that raise it
without naming it). Every SV-privileged instruction and every system
register's permission is checked now ([Privilege](#privilege)).

**`PREPARE list12, imm5, imm32` is implemented** — the ISA's only 64-bit
encoding, and the last thing the length decoder could not reach.
`g4mh_insn_is_64` answers whether a *fourth* halfword follows, which
only `ff = 11` in this one instruction does.

Its encoding came from CC-RH, which had never been asked, because the
checking script capped its own listing regex at twelve hex digits and
so dropped every 64-bit line — **the fourth width that script has
silently swallowed**:

```
prepare 0x3, 4, 0x12345678  ->  82 07 7B 00 78 56 34 12
                                w0     w1     w2    w3
imm32 = (w3 << 16) | w2
```

One thing to know before writing a test against it: CC-RH's `imm5`
operand is a **byte** count and the field holds words, so
`prepare 0x3, 4` encodes 1, and `prepare 0xFFF, 31` warns "immediate
must be a multiple of 4" and encodes 7.

**Format XIV — the disp23 loads and stores, and `LD.DW`/`ST.DW` — are
implemented, in both backends.** They had been listed here as two
separate gaps, the second of them blocked on a claim that turned out to
be about this repository's own tooling rather than about CC-RH:

> `LD.DW` / `ST.DW`: CC-RH's assembler does not accept the mnemonics.

It accepts them. `scripts/g4mh-check-encodings.sh` was matching listing
lines of 4 or 8 hex digits with a numeric line-number column, and a
48-bit form is 12 digits on a continuation line marked `--`, so the
whole width came back empty — which is indistinguishable from an
assembler refusing the input. That is the third class of encoding this
script has silently dropped; its comment now enumerates all three.

The field split, which is the part worth writing down, came off the
bytes rather than off the manual's diagram:

```
ld.b 0x123456[r6],r7   ->   86 07 65 3D 68 24

w0   00000 11110x RRRRR      reg2 = 0, reg1 = base
w1   wwwww ddddddd ssss      reg3, disp[6:0], opcode
w2   DDDDDDDDDDDDDDDD        disp[22:7]
```

| `ssss` | op6 `0x3C` | op6 `0x3D` |
|---|---|---|
| `0x5` | `LD.B` | `LD.BU` |
| `0x7` | `LD.H` | `LD.HU` |
| `0x9` | `LD.W` | `LD.DW` |
| `0xD` | `ST.B` | `ST.H` |
| `0xF` | `ST.W` | `ST.DW` |

The manual draws the *aligned* forms with a five-bit opcode and six
displacement bits, because their `disp[0]` is architecturally zero:
`LD.DW` is `dddddd01001` where `LD.B` is `ddddddd0101`. Read as one
rule that bit is `disp[0]` for the byte forms and required-zero for the
rest, and setting it on an aligned form raises RIE — which is the
architectural report for a reserved encoding, and not the misaligned
address exception a uniform reading would eventually produce.

`LD.DW` masks `reg3` even, which the manual states and no assembler can
exercise (CC-RH aligns an odd operand down and warns). It is two word
accesses rather than one eight-byte one, because the caution under
`LD.DW` says no MAE occurs when the address is on a *word* boundary —
and both loads complete before either register is written, so a fault
on the second leaves the first intact. The JIT does the same, in the
same order, for the same reason.

`MOV imm32` is lowered by the JIT as well. It is in the same 48-bit
width and was ending a block at every large constant.

So are the memory bit operations, `SET1`/`NOT1`/`CLR1`/`TST1`, in both
encodings -- Format VIII's bit number in the opcode, Format IX's in a
register. One function, `g4mh_bitop`, is the instruction for the
interpreter and for the JIT's helper alike. The JIT emits `EMU_IR_BITOP`
where the backend lowers it (x86-64, one core at a time) and calls the
helper otherwise: on an SMP host, where `g4mh_bitop` is a host atomic and
a load-then-store would lose another core's store, and on Thumb-2, which
does not lower `EMU_IR_BITOP` at all. Before the helper the first case was
declined and the second lost its whole block at emission.

`tests/guest/g4mh/disp23.asm` is the end-to-end check, and the half
that is not this project's own encoder: CC-RH produces the bytes, the
emulator runs them, 8 checks and 0 failures on both backends.

## Guest RAM in the JIT

**A block stops before a known entry** (`emu_jit_entry_known`), as in
every frontend, ahead of the MPU's fetch check. CoreMark at 64 KB fits,
and there the stop costs 3.6%; at 32 KB it is 8.9% faster with it. The
13.7% a gated stop once seemed to cost was the dispatcher's linking,
which left a later block's exit unlinked
([../backend/thumb2.md](../backend/thumb2.md#what-a-block-shares-with-the-blocks-already-there)).

Every G4MH load and store under the JIT was a helper call until the IR
backends were given a RAM window for this frontend too: `g4mh_fast_mem`
offers the region the stack is in, as ARMv7-M's does, and a block then
accesses it inline. The helpers do three things beyond the bus, and each
is answered:

- **alignment** -- the backend's guard sends a misaligned access to the
  helper, which raises MAE with MEA set;
- **the MPU** -- no window while it is on, and MPM is in a block's key, so
  a block built with one is not found once the MPU is on; what a write to an
  area discards is [below](#mpu). **One counter for every PE** (`g4mh_jit_gen`), as PowerPC's is: it was a
  field of each core, and where the PEs take turns they share a table
  of blocks while the framework keeps one generation -- so once one PE
  wrote an MPU register, every switch between it and another flushed
  every block. `test_mc_one_generation`, three PEs at a quantum of 16:
  19 flushes against 3 without the write; now 5 against 4, the write's
  one. No guest wrote the MPU
  yet, which is why nothing had shown it; a write on one PE discards
  the others' blocks too, which is rare and correct. On the F746 with
  one PE, CoreMark under the JIT 50.59 to 50.83 and 50.46 to 50.48 at a
  second layout, interpreted 90.50 to 90.49: nothing;
- **reservations** -- a store must break any core's `LDL.W` reservation
  on its word. With one PE that is this core's own, and the store guard
  is `ll_valid`; `test_own_store_breaks_reservation` holds it, on both
  backends, and fails both its JIT checks with the guard removed. With
  more than one PE an inlined store would test before it stored, where
  the helper stores and then breaks -- the order that makes a racing
  `LDL.W` see the new value -- so stores always take the helper there
  (`fast_store_never`) and only loads are inlined.

  The guard is a byte, and on Thumb-2 it was read with a word load: the
  three bytes after the flag in the structure decided whether every
  store went to the slow path. It is `LDRB` now.
- **which PE** -- the window is the stack's region *by host address*,
  and a U2B program keeps its stack in local RAM through the SELF
  window: one guest address, a different memory on each PE. Where the
  PEs share a table of blocks (`--serial`, a board with more than one),
  PE1 found the loop PE0 had built and read PE0's stack. So with more
  than one PE the PE is part of a block's context
  (`g4mh_jit_ctx_refresh`), and each PE runs its own blocks. The guests
  in the tree keep their stacks in shared RAM, which is why nothing saw
  it until the two-PE fuzz target put a stack in local RAM
  (`test_mc_self_window_blocks`). The SMP guest under `--serial --jit`
  translates 123 blocks where it translated 62, at the same 46,551,936
  retired; on the F746 with three PEs (the `f746-g4-x3` flags,
  `-DG4MH_GUEST=smp`) it prints the host's line under the Thumb-2 JIT,
  in the same 123 translations.

G4MH DOOM under the x86-64 JIT, 300M instructions, five interleaved runs
each: 3.80 s to 3.55 s by median, about 7%. A helper call is cheap on a
host; on the F746 it is what the Thumb-2 window was built to avoid, and
the board's G4MH guest passes on both backends with it.

### What the translator declined

A G4MH DOOM run under the JIT interpreted **36.8M of 300M** instructions.
`-DEMU_PAIR_STATS=ON` said why once it could: 94% of them were two
instructions, ADDI and `LD.HU disp16`, in a 13-instruction rendering
loop that the two declines split into three blocks. **ADDI had no
lowering at all** -- opcode 0x30 fell to the translator's `default` --
and `LD.HU disp16` was declined deliberately, so that its displacement
could not be read as a sub-opcode, and then never lowered. Both are now:
2.54M interpreted, and the run **3.59 s → 1.07 s**, 3.35x, five
interleaved runs each. `test_addi_and_ldhu_disp16` takes the awkward
inputs on both backends -- a negative immediate, ADDI to r0 as a compare,
a halfword with bit 15 set at a negative displacement -- and asserts the
JIT translated them; a sign-extending LD.HU, a zero-extending ADDI and a
declined ADDI each fail it.

The instrument had to be fixed to say so. Its kind ignored `reg2 == 0`,
so every ZXB was counted as SATSUBR and every SWITCH as DIVH, and kept
five of the extended form's eleven sub-opcode bits; and a histogram of
*adjacent pairs* cannot answer "which instruction" under a JIT, where
what is interpreted comes one instruction at a time between blocks --
36.8M executed made 165,829 pairs. It counts every kind now, for every
frontend.

What is left at 0.85%: the link forms at sub-opcode 0x372, two `ext2fx`
forms, ZXB and a few others -- each below the floor this file's own
rule sets for chasing.

**CoreMark was a different program, and nobody had asked it.** Built by
CC-RH it interpreted **1,057,113 of 21.9M** instructions under the JIT,
in every run's `interp` line: ZXB 32.5%, MULH 24.5%, ZXH 21.3%, and
17.3% that the histogram called MULHI -- the slot's 48-bit `jmp
disp32[r1]`, a far jump CC-RH uses to reach a function, which the
instrument named by its opcode alone and now does not. Each of them
ended its block. And the driver-shaped guest written for the
peripheral window ([below](#the-peripheral-window)) interpreted
400,875 of 1.3M: **LOOP**, the decrement-and-branch CC-RH writes for
every counted loop, so that a loop body was a block entered once an
iteration with LOOP between.

Lowered now: ZXB, SXB, ZXH and SXH, which are the `reg2 == 0` halves of
the saturating slots (the saturating halves still decline); MULH in
both forms and MULHI, SUBR; LOOP, an ADD of -1 with its flags and a
backward exit; and the 48-bit JR/JARL disp32 and JMP disp32[reg1],
which had stayed on the interpreter "since they end a block anyway".
CoreMark interpreted **29,522** then: BN and BP, and 12,892 calls at
sub-opcode 0x160.

**The last of it** (2026-11-07). BN and BP branch on the sign alone, and
BV and BNV on the overflow alone, which the IR's ten conditions could
not say; it has `EMU_IR_C_MI`, `PL`, `VS` and `VC` now, in both backends
and the reference -- as flags S or V, comparing values the sign or
overflow of `a - b` -- so only BSA, on the saturation flag the IR does
not have, declines. The 0x160 calls were `JARL [reg1], reg3`, the
register-indirect call CoreMark makes through its list comparisons. A
trace from a stale build named them `ei` -- that build's disassembler
still decoded the slot by bit 15, the mistake `docs/lessons.md`
records for PUSHSP and POPSP -- and the disassembler here printed
`.short`; it names them now. DI
and EI are lowered too, through a helper that reads MCTL.UIC at run
time, and EI leaves its block by an exit whose target is a value, which
never chains, so the dispatcher takes what it unmasked at the next
instruction. CoreMark interprets **215**; on the F746 under the JIT
22.47 to **21.94** host cycles an instruction, 21.93 at a second
layout, the CRC the same. `test_jit_sign_overflow_jarl_ei` takes each
condition under the four settings of S and V, the call with reg1 and
reg3 apart and the same, and EI four times round a LOOP -- an exit is
linked only the second time it is followed, so the fourth is where a
chained EI shows; the 14 mutants in `tests/mutants/g4mh-jit-branches.py`
each fail it.

**And the JIT counted every interrupt it took as a retired
instruction**, where this interpreter, like ARMv7-M's, counts none: the
EI test retired 8 under the JIT against 7. The dispatcher's `take_irq`
path charged one for every frontend, which is what RV32's and
PowerPC's interpreters do; `emu_ir_frontend_t::irq_not_retired` now
says which. ARMv7-M CoreMark, whose SysTick counts instructions,
retired 11,145,477 under the JIT and 11,144,363 interpreted -- one per
SysTick -- and retires 11,144,363 on both, on the host and the board. On the
F746 under the JIT, CoreMark went **44.15 to 22.47** host cycles an
instruction (44.10 to 22.37 at a second layout), the CRC and the
retired count the same: 4.0x the interpreter's 90.51, where it had
been 2.0x. The three-PE SMP guest prints the host's line.
`test_jit_cc_rh_loops_and_extensions` runs each on both backends with
CC-RH's encodings and hand-worked results, the retired count compared
and the JIT handing the interpreter nothing but the HALT; the 19
mutants in `tests/mutants/g4mh-jit-ccrh.py` each fail it, after two
did not -- LOOP counted twice on its way out, which needed the retired
count, and the saturating forms lowered as the extensions, which
needed them in the test. fuzz-g4mh-jit, five minutes twice, no
divergence, and it finds a LOOP without its flags and a swapped
extension in seconds.

**And ROTL, 2026-12-29**, which no guest here had used: the hypervisor's
([below](#virtualization)) has a rotation written in C in its innermost loop,
and 51,190 of its 585,713 instructions were the interpreter's for it, a block
ended each. Lowered by either count, 1,839 are (`test_jit_rotl`).

### The flags apart from the PSW (2026-11-21)

**What it cost.** A flag-setting instruction whose flags are live -- at
a block's exit nearly always (87% of the SETFs the dead-flag pass
leaves in CoreMark, counted on the host) -- was a SETF: the operation
recomputed with ADDS or SUBS, MRS, the PSW loaded, Z,S and OV,CY moved
in with two UBFX/BFI pairs (an EOR for a subtract's borrow), and the PSW
stored. About eight instructions; with the PSW's loads, more than a
quarter of CoreMark's translated time on the F746
([../backend/thumb2.md](../backend/thumb2.md#by-mnemonic-powerpc-and-g4mh)).
The read-modify-write was there because the PSW holds the interrupt
disable and the mode, which the flags must not touch.

**What it is now** -- ARMv7-M's design for xPSR
([armv7m.md](armv7m.md#the-jit)), in two parts:

- **SETF without the read-modify-write, for both ISAs.** A target
  property, `flags_alone`, says the flag word holds the four flags and
  nothing else. Where all four are live, Thumb-2's SETF is SUBS, MRS, an
  EOR for a borrow, an AND with 0xF0000000 and the store. ARMv7-M's
  `jit_nzcv` had the property already: its CoreMark on the F746
  **6.1% faster** at both layouts (11.19 to 10.51).
- **G4MH's flags out of the PSW.** While translated code runs, Z, S, OV
  and CY live in `jit_flags`, in the APSR's places and nothing else, and
  `jit_split` says which copy is current. `g4mh_flags_pack` and
  `_unpack` sit at each crossing between translated code and C: `bind`
  unpacks; the interpreter fallback packs (`g4mh_interp_for_jit`) and
  `after_interp` unpacks; `ir_raise` packs for FEPSW/EIPSW and unpacks
  after; interrupt entry likewise; the helpers that compute flags (ADF,
  the bit operations, the FPU's -- TRFSR writes Z) pack and unpack
  around the C; the run and step wrappers pack on the way out; gdb reads
  a packed view, and a PSW written by gdb or a reset clears `jit_split`.
  SAT stays in the PSW: the saturating forms are declined. The 48-bit
  FXU forms read PSW's CU1 alone and need nothing.

| F746, CoreMark under the JIT | before | after | |
|---|---|---|---|
| G4MH, pad 0 / 64 | 14.21 / 14.20 | 12.57 / 12.60 | **-11.54% / -11.27%** |
| ARMv7-M, pad 0 / 64 | 11.12 / 11.05 | 10.33 / 10.32 | **-7.10% / -6.61%** |
| RV32, PowerPC | | | 0.00 to -0.28%: layout |

The estimate was about 5%; the PSW's loads were a larger part of the
translated time than the SETFs' own instructions.

**How it is checked.** Every crossing was removed in turn
(`unit-mutant.sh`, `fuzz-mutant.sh`), and each is caught by a test
written for it or by a fuzzer:
`test_jit_flags_whole_after_a_budget_stop` (the run wrapper: every
other test ends at an interpreted HALT, which packs first),
`test_jit_flags_across_a_raise` (FEPSW, and a handler's own flags),
`test_jit_flags_across_a_bitop_helper` (the MPU's path: SET1's Z must
reach translated code and CY survive it), fuzz-g4mh-jit and -mpu for the
ADF, FPU, interrupt and raise crossings. Two are not, by construction:
FE-level interrupt entry (FEINT and FENMI come from timers and pins,
between slices, where the PSW is current) and the step wrapper (a step
is interpreted). On the F746 the fuzz-ir corpus, 19,188 inputs through
the Thumb-2 lowering, none different; the G4MH guest and both ARMv7-M
guests print the same with the same retired counts, and `mmiobench`
differs only in its timings.

**And without the mask** (2026-11-22): the bits beside the four are
undefined now (`flags_alone`), and the SETF stores the APSR as MRS gives
it -- Q and GE with it -- where an AND cleared them: SUBS, MRS, the
borrow's EOR and the store. Every reader takes the four: `GETCOND`, the
partial SETF, `g4mh_flags_packed`, `EMU_JIT_DIFF` and fuzz-ir, whose
alone targets now start with junk beside their flags. No host suite
could tell a pack that trusted the word clean, since x86-64's SETF
writes the four alone: `test_jit_flags_pack_ignores_the_rest` sets
every other bit, each flag clear in one of two cases. G4MH CoreMark on
the F746 **1.67% faster** at both layouts (12.57 to 12.36), ARMv7-M's
1.48% / 1.38%. What is left of the SETF is the borrow's EOR.

## The peripheral window

**Inlined under the JIT once armed**, as RV32's and ARMv7-M's are:
`has_pt` beside `has_fast` in the translator, and `g4mh_jit_bind` arms
it once the core's bus has counted `EMU_JIT_PT_ARM_AT` accesses that
blocks left to the helper, flushing between slices. Stores keep the RAM
window's guard, which the backend tests first for both windows: with
one PE that is `ll_valid`, and with more than one it is never clear,
so only loads use the window there.

`tests/guest/g4mh/mmiobench.c`, CC-RH's build committed beside it, is
the RV32 and ARMv7-M guests' four kernels, each against GPIOB and
against a RAM word with the same code, timed by TIM2, which the guest
ungates and runs; BSRR's set and clear checked through ODR before the
kernels and after, on the helper's path and on the inlined one. **And
the stores the window refuses**, as the ARMv7-M guest asks them: the
read-only clock-tree hole (`rcc-clock`), its last word, the word above
it, and an address past the window. Each must set the ECM's flag of error 255,
which the guest clears again, and be [no exception](#ecm);
the store before it in its block made, and the add after
it run -- the refused store is second in its block, where a translator's
mistake about the middle would show. That none came is asked by a table of the
guest's own, at which it points EBASE and sets PSW.EBV
(`mmiobench.handlers.asm`, which
`g4mh-build-guest.sh` links when one sits beside the `.c`): every slot
forwards to crt0's, except MDP's, which counts and steps over the one store
`refused_store` makes and sends any other MDP to crt0's report. On the
host the window is memory, so the hole and BSRR checks fail there by
design, as the ARMv7-M guest's do; the store past the window is refused
there too, and passes on both backends. On the F746, 336 checks and no
failures on both backends (2026-12-31).

**Asking it found the JIT charging a block one unit short** for an
exception taken partway: 1,344,477 retired interpreted, 1,344,461 under
the JIT, one for each store stepped over -- the same in RV32, PowerPC
and ARMv7-M ([jit/README.md](../jit/README.md#chaining-compaction-and-committed-code)).
`ir_raise` counts each exception a helper enters (`ir_traps`), and the
dispatcher adds it; `test_refused_store_stepped_over` runs the shape on
both backends, and `test_refused_store_fault_loop` an MDP handler that
is itself a refused store, which must still use up the budget.

On the F746, TIM2 ticks per thousand accesses, both builds with LOOP
lowered -- without it the RAM controls were 280,000 and the window
measured 1.3-1.6x of an interpreted loop:

| kernel | helper | inlined | speedup | vs its RAM control |
|---|---|---|---|---|
| `read` | 117,917 | **42,126** | 2.80x | 1.17x |
| `write` | 100,389 | **32,045** | 3.13x | 1.20x |
| `rmw` | 228,481 | **54,500** | 4.19x | 1.21x |
| `poll` | 129,645 | **51,491** | 2.52x | 1.09x |

The same to 0.1% at a second `.bss` layout, 64 checks and no failures
in every run.

## The vector table

Every CC-RH-built guest carries one, built by
`scripts/g4mh-build-guest.sh` and linked first, because **a trap only
reports if something catches it**. RBASE resets to the load address, so
without a table a reserved instruction goes to load+0x60, which in a flat
image is ordinary code twenty bytes further on: execution carries on with
the faulting instruction skipped and nothing written anywhere. That has
cost this project three multi-session hunts across two frontends.

The layout is R01UH0923EJ0130 table 3.106, cross-checked against the
vector table in Renesas' own Y-ASK-RH850U2B board package — which is the
only reference implementation of it available, and which is *proprietary*
(“no other uses are authorized”), so it was read for facts and nothing
was copied.

| offset | | offset | |
|---|---|---|---|
| 0x000 | RESET | 0x090 | **MIP / MDP** |
| 0x010 | SYSERR | 0x0A0 | PIE |
| 0x020 | reserved | 0x0B0 | reserved (debug) |
| 0x030 | FETRAP | 0x0C0 | **MAE** |
| 0x040 | TRAP 0-15 | 0x0D0 | reserved |
| 0x050 | TRAP 16-31 | 0x0E0 | FENMI |
| 0x060 | RIE | 0x0F0 | FEINT |
| 0x070 | FPE / FXE (EI level) | 0x100 + p*0x10 | EIINT, priority p |
| 0x080 | UCPOP | | |

**Three of these were wrong in the emulator** and nothing had ever
noticed, because there was no guest with a table to notice with:

| | was | is |
|---|---|---|
| MIP / MDP | 0x030 — FETRAP's slot | 0x090 |
| MAE | 0x060 — RIE's slot | 0x0C0 |
| unknown cause | 0x090 — MIP/MDP's slot | 0x010 |

A wrong offset that lands on *another exception's* handler is the worst
shape this takes: the handler exists, so the guest runs it and carries on
reporting the wrong cause rather than failing where the mistake is.
SYSCALL never asks — it vectors through SCBP in the interpreter.

`test_exception_vector_offsets` pins all twelve.

Two details worth keeping from the Renesas table. It puts a `SYNCI`
after the reset branch, citing technical update TN-RH8-B0183B/E — without
it the lockstep checker core reads an uninitialised register. It is a
no-op here and is kept so the table is the shape a real guest has.
And **each slot records which slot it is** in r19 before branching: that
costs 4 bytes of a 16-byte entry and is the only reason the report can
tell a mis-mapped exception from a correctly mapped one. Without it every
FE cause reaches the same handler and prints identically, so the A/B that
proves the offsets — reverting MDP to 0x030 and watching `#00000090`
become `#00000030` — would have shown nothing at all.

The handler prints `!TRAP <cause> @<pc> #<slot>` and halts. Halting is
the point; carrying on is what made these invisible.

## SYNC*, CACHE, and what they are worth on a host

The question worth asking is whether these lower to host instructions.
For three of the four, the answer is a firm no, and the reason is the
execution model rather than the cost.

| guest | plausible host lowering | what it is actually worth |
|---|---|---|
| `SYNCE`, `SYNCM`, `SYNCP` | `DMB`/`DSB` on ARM, `MFENCE` on x86 | **nothing.** Every guest core runs on the *one* host thread, cooperatively, switched at a quantum boundary. The guest already has a total order over its own accesses, so there is no reordering for a fence to prevent |
| `SYNCI` | `ISB`, or an I-cache invalidate | **not an instruction at all** — it means the guest wrote code, so the *translated blocks* are stale |
| `CACHE` | `SCB_InvalidateICache_by_Addr` on the host address | same as `SYNCI`; see below |
| `PREF` | `PLD` | a hint with nothing to prefetch |

The barriers only stop being free if this ever runs guest cores on real
host threads. Until then, emitting one would be pure cost — and this is
the same conclusion the RV32 side reached and wrote down years earlier:
its MISC-MEM case says plain `FENCE` is architecturally a no-op *here*,
while `FENCE.I` "still matters, because a JIT backend must discard
translations for code the guest just wrote".

**G4MH had neither, and the JIT was running stale code.** Not
theoretically: `test_synci_discards_translations` patches one halfword of
itself and branches back through it, and the interpreter reported the new
value while the JIT reported the old one. `SYNCI` and `CACHE` now call
`g4mh_invalidate`.

Two details that decide the shape of the fix:

**Every G4MH cache operation is the instruction cache.** Table 2.7 is
CHBII, CIBII, CFALI, CISTI, CILDI — there is no data-cache operation in
the instruction at all. So this does *not* go through `emu_cache_ops_t`,
which exists for RV32's `cbo.*`: those are about D-cache coherency with a
real DMA engine, and they translate the guest address to the host line
backing it so a guest driver's clean reaches the memory an external
master reads. Doing that here would maintain a host I-cache for bytes the
host is not executing. The host I-cache that *does* matter is the one
holding the JIT's own emitted code, and the backend already handles that
when it writes a block.

**The flush is whole-cache, deliberately.** Two of the five operations
name a cache *index* rather than an address, so there is no range to be
narrow about; and these instructions are rare enough that the usual
warning — that too coarse an invalidation is a correctness-preserving way
to have no JIT — does not bite. `FENCE.I` on the RV32 side makes the same
choice for the same reason.

**Four of the five were reserved instructions.** cacheop is seven bits,
`ppPPPPP`, and its top two are reg2's low two: CACHE is reg2 `0x1C` to
`0x1F`, and CLL is the cacheop `1111110` inside it. Only `0x1C` was
decoded, so CIBII, CFALI, CISTI and CILDI raised RIE (CC-RH: `cache 0x20,
[r6]` is `E6EF6001`, reg2 29). CHBII and CIBII flush; CFALI, CISTI and
CILDI do nothing, there being no cache; an undefined cacheop is a NOP,
"privilege and memory protection" included; all but CHBII are SV
([Privilege](#privilege)).

### No instruction cache, by decision

Decided 2026-11-07, after the TODO had carried it as "a decision before
code". The U2B manual (3.2.5.2, 3.2.3.7) describes the cache whole:
16 KB, four ways in two groups chosen by the parity of address bits
24-12, LRU within a group, 32-byte lines whose data RAM orders halfwords
unlike memory (figure 3.31), ICTAGL's LPN/LRU/L/V, CISTI and CILDI
through ICTAGL/H and ICDATL/H, ICCTRL's ICHCLR, ICCFG and ICERR.

Two things stop a model being exact here, and either is enough:

- **Every fetch fills lines on the chip** -- every fetch from
  0-0FFF FFFFH -- and a model fed from the fetch path is a cost every
  instruction pays, which this emulator does not put there
  ([`emu_cpu.h`](../../include/emu/emu_cpu.h)). Without it, CILDI reads
  a line invalid where a real core reads the code it just ran.
- **ICTAGH's TAGECC and DATAECC** come from an ECC that no document in
  `docs/renesas/` defines.

A model updated only by the CACHE instructions -- tags, lock bits, data
copied at CFALI -- would answer a guest that checks its own locks, and
answer the rest plausibly and wrongly: the kind of result that reads as
coverage. So CFALI, CISTI and CILDI stay what they are above, checked
for privilege and (CFALI) against the MPU, and doing nothing else.
What would reopen it is a guest that depends on what a locked line
reads back, with an RH850 to say what it should be.

## Where an interrupt handler lives

Two methods, two overrides, and they answer different questions — the
frontend had one of the four and it was the wrong default.

| | address | indexed by |
|---|---|---|
| direct vector | `base + 0x100 + min(priority,15) * 0x10` | **priority** |
| direct vector, `RBASE.RINT`/`EBASE.RINT` set | `base + 0x100` | nothing — one vector for all |
| table reference, per-channel `EIC.EITB` | **the word read from** `INTBP + channel * 4` | **channel** |
| `RBASE.DV`/`EBASE.DV` set | forces direct vector, whatever the channel asks | — |

`base` is RBASE, or EBASE when `PSW.EBV` is set; both carry `DV` at bit 1
and `RINT` at bit 0, in the space the 512-byte alignment leaves free.

**Per-channel granularity exists only through the table**, and it is an
indirection rather than more landing pads: the offset selects a table
entry *holding* an address. The direct method is by priority and caps at
15, so priorities 16 and above share priority 15's slot however many
channels are configured. Reading `RINT` as "one vector per channel versus
one for all" is the easy mistake and produces 2048 vectors where the
architecture has 16.

This frontend vectored every EIINT to `base + 0x100` — which is what
`RINT` *selects*, not what the architecture does by default. So a guest
setting per-priority handlers had them all collapse onto the first,
silently, and `INTBP` was a register it could name and never read.

**A table read can fault, which is why `g4mh_cpu_irq_vector` returns a
bool.** The manual is specific: an MDP there cancels acceptance, sends no
response to the controller, and leaves the request pending to be taken
again after the protection handler returns. That forced the acknowledge
to move *after* the vector is resolved in both delivery paths — and there
are two, the interpreter's and `g4mh_ir.c`'s separate copy, which is the
third time that copy has needed the same change made twice.

## The instruction list

**Every G4MH instruction CC-RH can assemble, executed.**
`scripts/g4mh-instruction-coverage.sh` regenerates the table below: it
assembles `scripts/g4mh-all-instructions.asm` with CC-RH, runs each
encoding on its own image, and reads FEIC. RIE is 0x60, so a run either
retires the instruction or says `reserved instruction` about it.

The source list was derived from the manual rather than written by hand
-- appendix A of R01US0209EJ0220 pairs every mnemonic with its operand
forms, and those pairs were substituted with concrete registers. That is
the point: a hand-written list covers the encodings someone thought of,
which is the failure this frontend has already had three times.

**Two cheaper instruments were tried first and both lied**, in the same
direction and for the same reason -- they cannot represent the thing
being asked about, so a structurally unreachable answer read exactly like
an empty one:

| instrument | what it claimed | why |
|---|---|---|
| diff the manual against the disassembler | ~190 missing | it knows 74 mnemonics against the interpreter's far larger set |
| grep the frontend for mnemonics | the whole float-to-integer family missing | CEILF/FLOORF/ROUNDF/TRNCF share one encoding whose rounding comes from a nibble, so none of those names appears in the source |

And the third instrument lied too, until it was A/B'd: the first run of
the script itself reported **237 of 237 implemented, 0 RIE**, because
`--dump` writes to stderr and it was reading stdout. A perfect score is
the loudest signal in this project, so the fix was to break `BSW` on
purpose and check the report moved -- it did not, which is what found it.
It reports 1 RIE now with that break in place. **Do not trust a coverage
number that has never been shown to be able to fall.**

**And it could not see a coprocessor.** Out of reset `PSW.CU0` and
`CU1` are clear, so every FP and FXU instruction raised UCPOP before it
was decoded, and anything but RIE counted as executed: the scalar
`CVTF.HS` and `CVTF.SH`, which the FPU declined, sat in a 251/251. Each
image sets both bits by LDSR first now, and UCPOP counts against. Run
against the commit before the FXU, the same script reports 249 of 310,
those two among the 61; against this tree, 310 of 310.

### What is not in the list, and why

| absent | reason |
|---|---|
| `LDM.MP`, `STM.MP` | implemented, but **CC-RH V2.08 cannot assemble them** -- the manual marks them G4MH2-only (PID[31:24] = 07) and there is no `-Xcpu=g4mh2`. Their encodings are the only two here taken from the manual's opcode diagram alone, so they are covered by unit tests instead |
| `PUSHSP`, `POPSP` | implemented; CC-RH rejects both under every syntax tried, same class of gap |
| `RESBANK` | implemented with the register banks; it was the one RIE below until they were |

```
instruction                     encoding          status
----------------------------------------------------------
ld.b 0x10[r6],r8                06471000          ok
ld.b 0x1000[r6],r10             06570010          ok
ld.b [r6]+,r10                  E6177053          ok
ld.b [r6]-,r10                  E6277053          ok
ld.bu 0x10[r6],r8               86471100          ok
ld.bu 0x1000[r6],r10            86570110          ok
ld.bu [r6]+,r10                 E61F7053          ok
ld.bu [r6]-,r10                 E62F7053          ok
ld.dw 0x1000[r6],r10            A60709502000      ok
ld.h 0x10[r6],r8                26471000          ok
ld.h 0x1000[r6],r10             26570010          ok
ld.h [r6]+,r10                  E6177453          ok
ld.h [r6]-,r10                  E6277453          ok
ld.hu 0x10[r6],r8               E6471100          ok
ld.hu 0x1000[r6],r10            E6570110          ok
ld.hu [r6]+,r10                 E61F7453          ok
ld.hu [r6]-,r10                 E62F7453          ok
ld.w 0x10[r6],r8                26471100          ok
ld.w 0x1000[r6],r10             26570110          ok
ld.w [r6]+,r10                  E6177853          ok
ld.w [r6]-,r10                  E6277853          ok
sld.b 0x8[ep],r8                0843              ok
sld.bu 0x4[ep],r8               6440              ok
sld.h 0x8[ep],r8                0444              ok
sld.hu 0x4[ep],r8               7240              ok
sld.w 0x8[ep],r8                0445              ok
st.b r8,0x10[r6]                46471000          ok
st.b r10,0x1000[r6]             46570010          ok
st.b r10,[r6]+                  E6177253          ok
st.b r10,[r6]-                  E6277253          ok
st.dw r10,0x1000[r6]            A6070F502000      ok
st.h r8,0x10[r6]                66471000          ok
st.h r10,0x1000[r6]             66570010          ok
st.h r10,[r6]+                  E6177653          ok
st.h r10,[r6]-                  E6277653          ok
st.w r8,0x10[r6]                66471100          ok
st.w r10,0x1000[r6]             66570110          ok
st.w r10,[r6]+                  E6177A53          ok
st.w r10,[r6]-                  E6277A53          ok
sst.b r8,0x8[ep]                8843              ok
sst.h r8,0x8[ep]                8444              ok
sst.w r8,0x8[ep]                0545              ok
set1 3,0x10[r6]                 C61F1000          ok
set1 r8,[r6]                    E647E000          ok
tst1 3,0x10[r6]                 C6DF1000          ok
tst1 r8,[r6]                    E647E600          ok
caxi [r6],r8,r10                E647EE50          ok
ldl.bu [r6],r10                 E60F7053          ok
ldl.hu [r6],r10                 E60F7453          ok
ldl.w [r6],r10                  E6077853          ok
prepare 0x3,4                   82076100          ok
prepare 0x3,4,sp                82076300          ok
prepare     0x3,0x4,0x10        82076B001000      ok
prepare     0x3,0x4,0x100000    820773001000      ok
prepare     0x3,0x4,0x10000     820773000100      ok
stc.b r10,[r6]                  E6077253          ok
stc.h r10,[r6]                  E6077653          ok
stc.w r10,[r6]                  E6077A53          ok
mul r6,r8,r10                   E6472052          ok
mul 8,r8,r10                    E8474052          ok
mulh r6,r8                      E640              ok
mulh 4,r8                       E442              ok
mulhi 0x10,r6,r8                E6461000          ok
mulu r6,r8,r10                  E6472252          ok
mulu 8,r8,r10                   E8474252          ok
mac r6,r8,r10,r12               E647CC53          ok
macu r6,r8,r10,r12              E647EC53          ok
add r6,r8                       C641              ok
add 4,r8                        4442              ok
addi 0x10,r6,r8                 06461000          ok
cmp r6,r8                       E641              ok
cmp 4,r8                        6442              ok
mov r6,r8                       0640              ok
mov 4,r8                        0442              ok
movhi       0x1,zero,r6         40360100          ok
movea 0x10,r6,r8                26461000          ok
movhi 0x10,r6,r8                46461000          ok
sub r6,r8                       A641              ok
subr r6,r8                      8641              ok
adf 0x1,r6,r8,r10               E647A253          ok
sbf 0x1,r6,r8,r10               E6478253          ok
satadd r6,r8                    C640              ok
satadd 4,r8                     2442              ok
satadd r6,r8,r10                E647BA53          ok
satsub r6,r8                    A640              ok
satsub r6,r8,r10                E6479A53          ok
satsubi 0x10,r6,r8              66461000          ok
satsubr r6,r8                   8640              ok
and r6,r8                       4641              ok
andi 0x10,r6,r8                 C6461000          ok
not r6,r8                       2640              ok
or r6,r8                        0641              ok
ori 0x10,r6,r8                  86461000          ok
tst r6,r8                       6641              ok
xor r6,r8                       2641              ok
xori 0x10,r6,r8                 A6461000          ok
bsh r8,r10                      E0474253          ok
bsw r8,r10                      E0474053          ok
clip.b r6,r8                    E6470800          ok
clip.bu r6,r8                   E6470A00          ok
clip.h r6,r8                    E6470C00          ok
clip.hu r6,r8                   E6470E00          ok
cmov 0x1,r6,r8,r10              E6472253          ok
cmov 0x1,4,r8,r10               E4470253          ok
hsh r8,r10                      E0474653          ok
hsw r8,r10                      E0474453          ok
rotl 4,r8,r10                   E447C450          ok
rotl r6,r8,r10                  E647C650          ok
sar r6,r8                       E647A000          ok
sar 4,r8                        A442              ok
sar r6,r8,r10                   E647A250          ok
sasf 0x1,r8                     E1470002          ok
setf 0x1,r8                     E1470000          ok
shl r6,r8                       E647C000          ok
shl 4,r8                        C442              ok
shl r6,r8,r10                   E647C250          ok
shr r6,r8                       E6478000          ok
shr 4,r8                        8442              ok
shr r6,r8,r10                   E6478250          ok
sxb r6                          A600              ok
sxh r6                          E600              ok
zxb r6                          8600              ok
zxh r6                          C600              ok
sch0l r8,r10                    E0476453          ok
sch0r r8,r10                    E0476053          ok
sch1l r8,r10                    E0476653          ok
sch1r r8,r10                    E0476253          ok
div r6,r8,r10                   E647C052          ok
divh r6,r8                      4640              ok
divh r6,r8,r10                  E6478052          ok
divhu r6,r8,r10                 E6478252          ok
jarl _lbl,r6                    80370000          ok
jarl [r6],r10                   E6C76051          ok
jmp [r6]                        6600              ok
jmp 0x10[r6]                    E60610000000      ok
ctret                           E0074401          ok
eiret                           E0074801          ok
feret                           E0074A01          ok
trap 1                          E1070001          ok
switch r6                       4600              ok
syscall 1                       E1D76001          ok
di                              E0076001          ok
ei                              E0876001          ok
halt                            E0072001          ok
ldsr r8,0,0                     E8072000          ok
nop                             0000              ok
snooze                          E00F2001          ok
stsr 0,r8,0                     E0474000          ok
synce                           1D00              ok
synci                           1C00              ok
syncm                           1E00              ok
syncp                           1F00              ok
cache 0x0, [r6]                 E6E76001          ok
pref 0x0, [r6]                  E6DF6001          ok
absf.s r8,r10                   E0474854          ok
addf.s r6,r8,r10                E6476054          ok
ceilf.sl r8,r10                 E2474454          ok
ceilf.sul r8,r10                F2474454          ok
ceilf.suw r8,r10                F2474054          ok
ceilf.sw r8,r10                 E2474054          ok
cmovf.s 0,r6,r8,r10             E6470054          ok
cmpf.s 0x1,r6,r8,0              E837200C          ok
cvtf.hs r8,r10                  E2474254          ok
cvtf.ls r8,r10                  E1474254          ok
cvtf.sh r8,r10                  E3474254          ok
cvtf.sl r8,r10                  E4474454          ok
cvtf.sul r8,r10                 F4474454          ok
cvtf.suw r8,r10                 F4474054          ok
cvtf.sw r8,r10                  E4474054          ok
cvtf.uls r8,r10                 F1474254          ok
cvtf.uws r8,r10                 F0474254          ok
cvtf.ws r8,r10                  E0474254          ok
divf.s r6,r8,r10                E6476E54          ok
floorf.sl r8,r10                E3474454          ok
floorf.sul r8,r10               F3474454          ok
floorf.suw r8,r10               F3474054          ok
floorf.sw r8,r10                E3474054          ok
fmaf.s r6,r8,r10                E647E054          ok
fmsf.s r6,r8,r10                E647E254          ok
fnmaf.s r6,r8,r10               E647E454          ok
fnmsf.s r6,r8,r10               E647E654          ok
maxf.s r6,r8,r10                E6476854          ok
minf.s r6,r8,r10                E6476A54          ok
mulf.s r6,r8,r10                E6476454          ok
negf.s r8,r10                   E1474854          ok
recipf.s r8,r10                 E1474E54          ok
roundf.sl r8,r10                E0474454          ok
roundf.sul r8,r10               F0474454          ok
roundf.suw r8,r10               F0474054          ok
roundf.sw r8,r10                E0474054          ok
rsqrtf.s r8,r10                 E2474E54          ok
sqrtf.s r8,r10                  E0474E54          ok
subf.s r6,r8,r10                E6476254          ok
trfsr 0                         E0070004          ok
trncf.sl r8,r10                 E1474454          ok
trncf.sul r8,r10                F1474454          ok
trncf.suw r8,r10                F1474054          ok
trncf.sw r8,r10                 E1474054          ok
absf.d r8,r10                   E0475854          ok
addf.d r6,r8,r10                E6477054          ok
ceilf.dl r8,r10                 E2475454          ok
ceilf.dul r8,r10                F2475454          ok
ceilf.duw r8,r10                F2475054          ok
ceilf.dw r8,r10                 E2475054          ok
cmovf.d 0,r6,r8,r10             E6471054          ok
cmpf.d 0x1,r6,r8,0              E837300C          ok
cvtf.dl r8,r10                  E4475454          ok
cvtf.ds r8,r10                  E3475254          ok
cvtf.dul r8,r10                 F4475454          ok
cvtf.duw r8,r10                 F4475054          ok
cvtf.dw r8,r10                  E4475054          ok
cvtf.ld r8,r10                  E1475254          ok
cvtf.sd r8,r10                  E2475254          ok
cvtf.uld r8,r10                 F1475254          ok
cvtf.uwd r8,r10                 F0475254          ok
cvtf.wd r8,r10                  E0475254          ok
divf.d r6,r8,r10                E6477E54          ok
floorf.dl r8,r10                E3475454          ok
floorf.dul r8,r10               F3475454          ok
floorf.duw r8,r10               F3475054          ok
floorf.dw r8,r10                E3475054          ok
maxf.d r6,r8,r10                E6477854          ok
minf.d r6,r8,r10                E6477A54          ok
mulf.d r6,r8,r10                E6477454          ok
negf.d r8,r10                   E1475854          ok
recipf.d r8,r10                 E1475E54          ok
roundf.dl r8,r10                E0475454          ok
roundf.dul r8,r10               F0475454          ok
roundf.duw r8,r10               F0475054          ok
roundf.dw r8,r10                E0475054          ok
rsqrtf.d r8,r10                 E2475E54          ok
sqrtf.d r8,r10                  E0475E54          ok
subf.d r6,r8,r10                E6477254          ok
trncf.dl r8,r10                 E1475454          ok
trncf.dul r8,r10                F1475454          ok
trncf.duw r8,r10                F1475054          ok
trncf.dw r8,r10                 E1475054          ok
bins r6, 4, 8, r8               E647D8B0          ok
callt 5                         0502              ok
clr1 3, 0x10[r6]                C69F1000          ok
clr1 r8, [r6]                   E647E400          ok
not1 3, 0x10[r6]                C65F1000          ok
not1 r8, [r6]                   E647E200          ok
dispose 4, 0x3                  42066000          ok
dispose 4, 0x3, [r31]           42067F00          ok
divq r6, r8, r10                E647FC52          ok
divqu r6, r8, r10               E647FE52          ok
divu r6, r8, r10                E647C252          ok
fetrap 1                        4008              ok
resbank                         E0076081          ok
jr 0x10                         80071000          ok
absf.s4 wr6, wr10               F037A055          ok
negf.s4 wr6, wr10               F137A055          ok
sqrtf.s4 wr6, wr10              F237A055          ok
recipf.s4 wr6, wr10             F337A055          ok
rsqrtf.s4 wr6, wr10             F437A055          ok
roundf.sw4 wr6, wr10            E037A055          ok
roundf.suw4 wr6, wr10           E137A055          ok
trncf.sw4 wr6, wr10             E237A055          ok
trncf.suw4 wr6, wr10            E337A055          ok
ceilf.sw4 wr6, wr10             E437A055          ok
ceilf.suw4 wr6, wr10            E537A055          ok
floorf.sw4 wr6, wr10            E637A055          ok
floorf.suw4 wr6, wr10           E737A055          ok
cvtf.sw4 wr6, wr10              E837A055          ok
cvtf.suw4 wr6, wr10             E937A055          ok
cvtf.ws4 wr6, wr10              EA37A055          ok
cvtf.uws4 wr6, wr10             EB37A055          ok
cvtf.hs4 wr6, wr10              EC37A055          ok
cvtf.sh4 wr6, wr10              ED37A055          ok
flpv.s4 0, wr6, wr10            F837A055          ok
movv.w4 wr6, wr10               FE37A055          ok
trfsrv.w4 0, wr6                FF37A005          ok
addf.s4 wr7, wr6, wr10          E737A455          ok
subf.s4 wr7, wr6, wr10          E737A655          ok
mulf.s4 wr7, wr6, wr10          E737A855          ok
maxf.s4 wr7, wr6, wr10          E737AA55          ok
minf.s4 wr7, wr6, wr10          E737AC55          ok
divf.s4 wr7, wr6, wr10          E737AE55          ok
addrf.s4 wr7, wr6, wr10         E737B455          ok
subrf.s4 wr7, wr6, wr10         E737B655          ok
mulrf.s4 wr7, wr6, wr10         E737B855          ok
maxrf.s4 wr7, wr6, wr10         E737BA55          ok
minrf.s4 wr7, wr6, wr10         E737BC55          ok
addxf.s4 wr7, wr6, wr10         E737C455          ok
subxf.s4 wr7, wr6, wr10         E737C655          ok
mulxf.s4 wr7, wr6, wr10         E737C855          ok
addsubf.s4 wr7, wr6, wr10       E737D055          ok
subaddf.s4 wr7, wr6, wr10       E737D255          ok
addsubxf.s4 wr7, wr6, wr10      E737D455          ok
subaddxf.s4 wr7, wr6, wr10      E737D655          ok
addsubnf.s4 wr7, wr6, wr10      E737D855          ok
subaddnf.s4 wr7, wr6, wr10      E737DA55          ok
addsubnxf.s4 wr7, wr6, wr10     E737DC55          ok
subaddnxf.s4 wr7, wr6, wr10     E737DE55          ok
fmaf.s4 wr7, wr6, wr10          E737C054          ok
fmsf.s4 wr7, wr6, wr10          E737C254          ok
fnmaf.s4 wr7, wr6, wr10         E737C454          ok
fnmsf.s4 wr7, wr6, wr10         E737C654          ok
cmpf.s4 0, wr7, wr6, wr10       E7378055          ok
ldv.w 5, 8[r5], wr10            A507BD500800      ok
ldv.dw 1, 8[r5], wr10           A5073D530800      ok
ldv.qw -16[r5], wr10            A5079D52F0FF      ok
ldvz.h4 24[r5], wr10            A507DD531800      ok
stv.w 0, wr10, 12[r5]           A5071D520C00      ok
stv.dw 0, wr10, -24[r5]         A5079D53E8FF      ok
stv.qw wr10, 32[r5]             A507BD522000      ok
stvz.h4 wr10, 40[r5]            A507FD532800      ok
cmovf.w4 wr12, wr7, wr6, wr10   A7071D560C30      ok
shflv.w4 0x000, wr7, wr6, wr10  A7079D560030      ok

310 instructions: 310 executed, 0 raised RIE or UCPOP
```

## Floating point

Single **and** double precision, behind `G4MH_EXT_FPU`, on Berkeley
SoftFloat — the same library the RV32 side uses, for the reason
CLAUDE.md records: an FP unit built on the host's own instructions is a
second implementation of semantics that has to be exact, and the two
disagree exactly where the architecture is fussiest.

That this frontend has D where RV32 has only F is not a policy
difference. RH850 keeps doubles in general-register **pairs** — low 32
bits in rN, high in rN+1, N even, the same convention as `LD.DW` — so
the only new machinery is reading and writing two registers instead of
one. There is no separate register file to add.

**The `.D` sub-opcodes are the `.S` ones with bit 4 set**: `0x460`
ADDF.S is `0x470` ADDF.D, `0x448` is `0x458`, `0x420` CMPF.S is
`0x430`. Off CC-RH, and recorded as a fact about the encodings that
*exist* rather than as a rule for generating new ones — the fused
multiply-adds have no double form at all (CC-RH rejects `fmaf.d`), so
`0x4F0` is not FMAF.D and is not decoded. A test asserts that.

The four float-to-integer groups share one `reg1` encoding: the low
nibble selects the rounding (0 nearest, 1 truncate, 2 ceil, 3 floor,
4 whatever FPSR says) and bit 4 selects the unsigned form. Which
widths are involved comes from the sub-opcode — `0x440` single→word,
`0x444` single→long, `0x450` double→word, `0x454` double→long. The
half-precision conversions sit at `reg1` `0x02` (CVTF.HS, from reg2's
low half) and `0x03` (CVTF.SH, zero-extended) of `0x442`, off CC-RH.

### One element, two units

What one element does is `g4mh_fp.c`'s, and both the FPU and each of
the FXU's four ways call it: R01UH0923EJ0130 states the rules twice,
3.2.6.1 for FPSR and 3.2.6.2 for FXSR, in the same words.

- **NaNs**, from the product's own "Limitation on the Floating-Point
  Operation Result" (tables 3.128, 3.129, 3.134, 3.135): a signalling
  NaN anywhere, or an invalid operation on numbers, gives
  `7FFF FFFFH` (`7FFFFFFF FFFFFFFFH` for a double) — not IEEE's
  canonical `7FC0 0000H`, which this returned under a comment calling
  payloads unverified; otherwise the first quiet NaN by operand
  priority reg2, reg1, reg3, unchanged. A NaN converted to an integer
  is the most negative signed integer, or 0 unsigned; between
  precisions a quiet NaN keeps its sign and the top of its payload, a
  signalling one becomes the destination's invalid result with V.
- **Subnormal operands**: with FPSR.FS clear an unimplemented-operation
  exception (E), which has no enable bit and always traps; with FS set
  flushed to a zero of their sign, recorded in IF, and **inexact**
  unless the operation was invalid or a division by zero
  (3.2.6.1(6)(a)).
- **Subnormal results, judged before rounding**: E with FS clear; with
  FS set the value of table 3.126 — a zero, or ±2^Emin toward a
  directed rounding — with U and I, and under RN with FN set the nearer
  of zero and 2^Emin (table 3.127). SoftFloat is asked to detect
  tininess before rounding for each operation and put back after: the
  specialization this tree builds detects it after, for RISC-V.
- **Exempt from both**: MAXF, MINF, CMPF, ABSF, NEGF, CMOVF and CVTF.HS
  (3.2.6.1(8)(c),(d)). MAXF and MINF flushed and raised E here. Of two
  zeros MAXF returns reg2 and MINF reg1 (table 3.129 (c)) — an operand,
  not a sign rule, which is what this had.
- **An unsigned conversion of any negative number is invalid**, 0 with
  V — "−Normal: 0[V]" on every `.SUW`/`.DUW` page, −0.5 included.

**FPSR's cause bits change only when an exception is taken**, and then
hold everything detected, enabled or not: "the previous results are held
until the next enabled exception occurs" (3.2.6.1(7)). They were
rewritten by every FP instruction. Otherwise the preservation bits
accumulate; IF accumulates either way. FPEPC takes the faulting
instruction's address on FPE — it was never written — and CMPF writes no
CC bit when it takes its exception.

**FPSR comes out of reset `0022 0000H`**, FS set and bit 21 reading 1
(table 3.51); it came out 0, so every subnormal was E until a guest set
FS, while this file's comments said FS was set out of reset. Bits 21,
20 and 16 are read-only. **FPST, FPCC and FPCFG are windows onto FPSR**
(tables 3.53-3.55): each reads its bits from FPSR and writes them there.
They were stored on their own — FPCC never showed a comparison — under
a comment in `g4mh_types.h` saying they were routed.

`test_fp_rules` holds 39 cases to the tables on both backends, one
instruction a run with FPSR set first, and `test_fp_status_registers`
the reset value and the windows. One case is there for the
before-rounding detection alone: `2^-63 (1 + 2^-23)` times
`2^-63 (1 - 2^-23)` is `2^-126 (1 - 2^-46)`, which rounds to `2^-126`
— tiny before rounding, not after — found by an exact search over
mantissa pairs rather than by trying values.

Double precision costs the F746 firmware **9,680 bytes** — 129,560 to
139,240 of text — which is why CMakeLists.txt adds SoftFloat's f64
entry points only when this frontend's FPU is on. An RV32-only build
links none of them.

`tests/guest/g4mh/fpdouble.asm` is the end-to-end check: CC-RH's own
encodings, 8 checks and 0 failures on both backends.

**`CHECK_EQ` in the unit tests casts to `uint32_t`**, so every
assertion about a double compared only its low half. Six tests of the
arithmetic passed with `SUBF.D`'s operands reversed — 2.0 against -2.0
differ in the sign bit, which is the top of the *high* word. `CHECK_EQ64`
exists now; use it for anything wider than a register.

**A condition read from the compare that set it** (2026-11-18): a
GETCOND after a subtract's SETF, nothing between that may write the PSW,
is the compare of the subtract's operands (`pass_cond_forward` in the
shared IR), so `cmp r6, 0; bz` branches on r6 and 0 rather than loading
the PSW back for Z. The SETF still runs. CoreMark on the F746 6.4%
faster ([../backend/thumb2.md](../backend/thumb2.md#then-the-flags)).

## The FXU

The extended floating-point unit, R01US0209EJ0220 section 2.5: 32
registers of 128 bits, `wr0`-`wr31`, each four ways of single precision,
and 59 instructions, behind `G4MH_EXT_FXU` (which needs the FPU: a way
*is* an FPU element). **On the U2B6 only PE0 has one** — PID bit 11
(`0784 0F01H` against `0784 0701H`), and `PSW.CU1` fixed to 0 on the
other PEs, so there every FXU instruction is UCPOP 81H, as it is on PE0
until CU1 is set. Built without it, CU1 is fixed on every PE and the
encodings are RIE. The registers are the core's last field, 512 bytes a
PE.

**Every encoding came off CC-RH before it was written** — 81 forms,
the immediates included — and agreed with the manual's bit diagrams
throughout: the 32-bit forms are format M in the FPU's sub-opcode range
(the FMA family at `0x4C0`, CMPF.S4 at `0x580` with fcond in bits 4:1,
the rest at `0x5A0`-`0x5DE`, the one-operand group at `0x5A0` with its
operation in the wreg1 field), and `g4mh_fpu_exec` hands them on before
its CU0 check. The 48-bit ones — LDV, STV, LDVZ, STVZ, CMOVF.W4,
SHFLV.W4 — sit in `ST.H disp23`'s slot at `w1[4:0] = 11101B`: ST.H
with disp bit 0 set, which ST.H cannot have, and which was RIE.
SHFLV.W4 splits its immediate, bit 11 in `w1[5]` and bits 10:0 in w2.

| form | ways |
|---|---|
| plain | `w_n <- wreg2_n OP wreg1_n` |
| R (ADDRF ... MINRF) | `w3 = B3.B2, w2 = A3.A2, w1 = B1.B0, w0 = A1.A0` |
| X (ADDXF, SUBXF, MULXF) | `w_n <- wreg2_n OP wreg1_(n^1)` |
| ADDSUB / SUBADD | add in the odd ways and subtract in the even, or the reverse; X pairs as above, N negates each result that is not a NaN |

**Flags are kept per way.** Each way's element raises its own; their OR
goes to FXSR, and each way's to FXXC (on FXE, rewritten) or FXXP
(otherwise, accumulated), a byte a way. One FXE (`75H`, EI level, FPE's
vector `70H`) for the instruction if any way raised E or an enabled
exception, and then no way is written. FXSR is FPSR without the CC bits
and resets the same; FXST and FXCFG are its windows, FXINFO reads 3.

The loads and stores: a quad-word is 16-byte aligned (MAE otherwise —
only a double-word is let off with word alignment) and one 16-byte span
to the MPU (`g4mh_load_qw`, `g4mh_store_qw`); a double-word uses
`g4mh_load_dw`'s word alignment and span. The displacement's low bits
are opcode, fixed to zero by the access size, and RIE when set, as the
`disp23` forms' are. MEI has a row for each (table 3.38: LEN 6, the
vector register, DS 4 for a quad-word, ITYPE `11101B`, `11111B` for the
zero-extending halves).

**The JIT runs all of it through helpers**: the 32-bit forms through
the FPU's, which already took the whole sub-opcode range, the 48-bit
ones through `G4MH_IR_HELPER_FXU48`. Declined, each would have ended a
block, and vector code is loops of exactly these; the unit tests assert
the JIT ran each one without handing it to the interpreter.

`test_fxu_instructions` runs all 59, CC-RH's encodings with results
worked out by hand from the manual, on both backends;
`test_fxu_loads_stores` the memory forms and what they refuse,
`test_fxu_flags` the per-way flags and FXE, `test_fxu_unusable` UCPOP on
PE0 with CU1 clear and on a PE without the FXU, `test_fxu_registers`
the system registers. fuzz-g4mh-jit sets CU1 on PE0, fills the vector
registers and compares them, with a seed (`fxu.asm`) that runs a vector
kernel through both backends.

**What it costs, on the F746** (CoreMark, which runs no FP, against a
worktree at ac8d44f; the board's counter, the wall clock agreeing): the
firmware's text grows 5,376 bytes -- the FXU, the shared element and
SoftFloat's half-precision conversions -- its ITCM 112 and its `.bss`
512, the vector registers. Interpreted, 90.58 to 90.74 host cycles an
instruction: within layout. **Under the JIT it first cost 2.7%**, 51.72
to 53.11 as medians of five layouts each (`EMU_LAYOUT_PAD_BSS` 0, 512,
2048, `EMU_LAYOUT_PAD` 256, 1024), the two ranges apart -- with the same
525 translations and the same 33,452 bytes of code, and the FXU compiled
out still 52.70. A PC profile (`scripts/board-pc-profile.py`, which
prints raw addresses now with `--addresses`) found it: `g4mh_jit_count`
and `g4mh_jit_take_irq`, which the framework calls once a block through
the backend's wrappers, had been inlined into them by LTO and no longer
were, so every block paid a call into flash -- LTO's decision, tipped by
code CoreMark never runs. Splitting `take_irq` so its every-block half
was a few instructions gave 50.92, 51.08 and 50.99 at three layouts --
though `EMU_ALWAYS_INLINE` on the hooks, which that change also added,
inlined nothing: `nm` showed both still functions behind 4-byte
wrappers, the attribute does not reach through the frontend's function
pointer. **The fix that holds is the framework's own**: G4MH binds its
`irq_dirty` as `irq_pending`, which the dispatcher tests inline and
which every other frontend already bound, so `take_irq` is called only
when something may be pending; and the `count` hook and its wrapper are
in ITCM (`EMU_HOT_TEXT`), for every frontend ([../jit/tuning.md](../jit/tuning.md#the-hooks-a-block-calls)).
47.41, 47.67 and 47.36 at the same three layouts.

## The disassembler

`g4mh_disasm` takes the whole encoding — up to 64 bits — and its width
in bytes, so every form renders in full. That needed widening
`emu_cpu_ops_t.disasm` and `emu_trace_fn` together, which is why it was
a separate piece of work: it is the shared contract and all three
frontends.

**The encoding is passed by value, not fetched.** Handing the
disassembler the cpu so it can read as far as it likes is more general
and is wrong here twice over: it can disagree with what actually ran,
because the guest may have rewritten those bytes since, and it can
fault — turning a diagnostic into a second failure at the moment
something is already going wrong. The caller has the bytes; it fetched
them to execute them.

`len` is *derivable* from the value on this ISA, so it is not
information the function lacks. It is a **second opinion**: the caller
ran `g4mh_insn_len`/`is_48`/`is_64` to fetch the instruction, and a
disagreement means the caller and the decoder have diverged. That
prints `.short` with both numbers rather than an authoritative-looking
mnemonic.

What it must not do is *guess*, and it did. [lessons.md](../lessons.md) already records
this file printing "confident nonsense"; there was more of it, all in
slots where `reg2 == 0` selects a different instruction:

- **`jr` for the whole `0x3C`/`0x3D` slot** — `LD.BU`, all three
  `PREPARE`s and every `disp23` load and store, with a target computed
  from their operands. A reader chasing that goes looking for a
  control-flow bug in a load.
- **the `disp22` split in the wrong order.** High bits first:
  `w0[5:0]` is `disp[21:16]` and `w1[15:1]` is `disp[15:1]`. This file
  had low bits first, as RISC-V does it — which is the same mistake the
  interpreter records having made and fixed, left uncorrected here. It
  gives a plausible target for a small forward jump and garbage for
  everything else.
- **`mulh` and `mulhi` for `JR`/`JMP disp32`**, which share those two
  slots at `reg2 == 0`.
- **`st.h` for the FXU's loads and stores**, with an odd displacement:
  the disp23 group's `disp[0]` is opcode for all but the byte forms, so
  set it is the FXU's slot at `11101B` -- printed by name now -- or a
  reserved encoding, which printed as an instruction and prints
  `.short`, as the interpreter's RIE.

The rule this leaves: **the disassembler has to make the same
discrimination the interpreter does, in the same order.** It is not a
lookup table over opcodes, because the ISA is not one.

### `JR`/`JARL disp32` could never execute

Found by poking op6 `0x17` while testing the above, and it is the
worst class of defect this frontend records.

`JARL disp32, reg1` is `00000 010111 RRRRR` — reg2 zero, op6 `0x17`,
reg1 the link register, and reg1 zero makes it `JR`. It shares MULH
imm5's opcode and is **48 bits wide**. The interpreter has always known
that and carries a full implementation of both.

`g4mh_insn_len` answers from the first halfword and said 2 bytes for
every op6 below `0x30`. So the second stage never ran, `g4mh_insn_is_48`
— which has handled `0x17` since it was written — was never asked, `w1`
and `w2` read as zero, and the jump went to `pc + 0`. **An infinite
loop, not a wrong answer.** The comment naming the slot was accurate and
load-bearing and the code it described was unreachable.

`g4mh_is_16bit` had the same rule spelled a second way and is now one
line calling `g4mh_insn_len`. A property test asserts they agree across
all 65536 first halfwords — because what makes this a defect is the
duplication, and because nothing downstream can currently see the
divergence: the JIT's translator declines `0x17` for other reasons, so
a wrong answer there changes no result today.

## The inter-CPU peripherals

BARR, IPIR and TPTM are implemented, from the U2B hardware manual
(R01UH0923EJ0130) rather than the software manual — section 3.3 groups
them as one subsystem and they are one piece of work here for the same
reason: they share a shape.

| | base | what it is |
|---|---|---|
| BARR | `0xFFFB_8000` | hardware barrier, 16 channels |
| IPIR | `0xFFFB_9000` | inter-processor interrupts, 4 channels × 6 PEs |
| TPTM | `0xFFFB_B000` | per-PE timer set: 2 interval, 1 free-run, 2 up |

**BarrierSync is not an instruction**, and it is worth saying because it
is easy to go looking for an `HBARR` opcode. There is none: CC-RH
V2.08.00 rejects the mnemonic at `-Xcpu=g4mh`, which is its only valid
setting, and the manual lists BARR beside IPIR and the TPTM as modules
with register maps.

**Each has a *self* region** whose meaning is "the PE doing the access"
— "when PE1 accesses the IPI0REQS register, PE1 can also access the
IPI0REQ1 register". That costs almost nothing here because every core
already has its own bus, so a self region is an ordinary MMIO region
bound to a per-core port naming the PE, and the access path never learns
that multicore exists. It is the third use of that arrangement after
INTC1-self and LRAM-self, and it is what a bus per core buys.

Four rules that are easy to lose, each of which a test pins:

- **A write to `BRnCHKm` sets it whatever the value written**, while
  `BRnSYNCm` takes the value. Arriving at a barrier is a write, not a 1.
- **`BRnEN` has two different rules.** A PE that is not enabled may
  arrive and is ignored; but if the *whole* register is zero, the check
  bit cannot be set at all. Implementing only the first leaves a stale
  arrival on an unconfigured channel with nothing able to clear it.
- **The barrier is a level condition**, so a write to `BRnEN`
  re-evaluates it. Narrowing participation can complete a barrier.
- **IPIR's enable gates the transfer, not the request.** A request
  raised while the receiver has not enabled the sender is remembered in
  `REQ` and never arrives — not even once the enable is written, which
  is why the manual's bring-up sequence clears with `FCLR` first. That
  is the opposite of the barrier's behaviour on its enable, and the two
  sit ten lines apart in the code.

`TPTMSEL` (manual 6.3.15, at `<INTIF_base> + 0x200` = `0xFF09_0200`)
routes each PE's interval interrupt to EIINT31 or to FEINT, and **its
reset value selects FEINT** — so the default path is the FE one, once
`FEINTMSK` lets it through ([FEINC](#feinc)). That
needed an FE-level delivery: `g4mh_cpu_pending_fe` honours PSW.NP and
deliberately not PSW.ID, which is the whole point of the level.

**Both backends deliver it, and that was not free.** The JIT has its own
interrupt path, so the FEINT delivery added to the interpreter was
simply absent there — and the JIT is the default backend, so nothing
took an FEINT at all. Identical in shape to the performance-counter bug
(#38), found immediately after it, and caught only because the test
asserts the *cause register* rather than that a handler ran: the zeros
between the vectors run through to the same handler whatever exception
vectored there.

Not modelled, in all three: the guard registers
(`BRGPROT`/`IPIGPROT`/`TPTGPROT`), address EDC and data ECC, and the
debug-mode counter stop signals.

**The TPTM counts the core's clock**, 100 MHz out of reset and 400 geared
up ([the clocks](#the-clocks)). What section 3.7 asks of it, and what a
first reading had wrong until every one of its registers was put to a model
clocked a period at a time (`test_g4mh_tptm`, 300 programs of 120 accesses
of 8, 16 and 32 bits, at any stride):

- **A restart goes on from where the counter was stopped**, the divider's
  phase with it (figure 3.58), and starts one that is stopped. It reloaded a
  running one and left a stopped one alone.
- **The control registers are written by the byte.** The manual clears a flag
  by `CLR1`, a byte's instruction, and up timer 1's are in the second byte.
  Those writes were lost, and one to the first byte cleared both.
- **An up timer's interrupt is the compare value's and not the timer's**:
  `INTTPTMUn[i]` is one line for both timers, on 413 to 420 for PE0 and PE1,
  843 to 850 for the next two and 973 to 980 for the last. With `UICFG` it is
  a level, and a second match under it no other interrupt (table 3.205).
- **`TPTM_IRQ` is a line too**, high while a flag stands that `IIEN` enables.
  EIINT31 takes its edge and FEINT, "level" in table 6.12, its level: a
  handler that writes `FEINTC` before it clears the timer's flag finds
  FEINT's up again. The manual does not work that order out.
- **The global channels**: a timer that `UTRG` gives to `TPTMG0` or `TPTMG1`
  is started, restarted and stopped there, for every core at once, and by its
  own registers no longer.

Of 270 mutants of `g4mh_tptm.c` six are left, all a loop's bound one past an
array's end or a stride split elsewhere; 144 of 248 were, of the file before.

**The performance counters** (`g4mh_pm.c`): eight channels, `PMCTRLn` and
`PMCOUNTn` at selID 14, `PMSUBCNDn` beside them, and who else may reach a
channel in `PMUMCTRL` and `PMGMCTRL`. The bank file is 16 banks for them, 2 KiB
a PE, flat since the alternative is a switch on every `LDSR` and `STSR`.

What is counted is what an emulator can report honestly: cycles, which are
instructions here, instructions, and the exceptions it takes -- EIINT, FEINT,
the terminating ones, the resumable and pending ones, and the two kinds of
background interrupt, the four that have a channel or a guest to choose
narrowed by `PMSUBCNDn`. Cache misses, branch mispredictions and stalls have no
counterpart, and a guest tuning against a fabricated miss rate would be tuning
against nothing: a channel that selects one stays at 0.

**Nothing is paid an instruction.** `retired` is right on both backends
already, so a counter is brought up to it when something looks -- an `STSR`,
an `LDSR`, an exception, a change of mode -- and between two of those the
difference belongs to one mode. Ticking in the interpreter's retire path had
counted only *interpreted* instructions, 5 of seven for one backend and 2 for
the other, and once a slice, which came next, an `STSR` read the value of the
slice before. An `STSR` reads the count of the instructions in front of it now.

`PMCTRLn`'s fields were in the wrong places until 2026-12-29: `CEN` is bit 0
and `CND` bits 15:8, and the frontend had read the condition from bits 7:1, so
a guest written from the manual counted nothing and the test, written from the
code, passed (`test_events` and `test_a_span` have the manual's figures).

**Architectural features not modelled:**

- **Debug level.** No `DBPC`/`DBPSW`, `DBTRAP`/`DBRET` — the analogue of
  Sdtrig. No document in `docs/renesas/` describes them: the software
  manual never names them, and the E2 emulator manual (R20UT3538) is
  the probe's hardware -- connectors, setup, specifications -- and
  defers to device supplements. It waits for a description of the G4MH's
  debug functions, and so is a limit and no item of [TODO.md](../TODO.md).
- **The JIT's keys.** `g4mh_backend_jit` comes from the shared IR
  framework, on x86-64 (`emu-host --jit`) and on Thumb-2 alike. A block
  is keyed on PSW.UM -- and, while the MPU is on, on MPM, SPID and whether a
  guest asks -- and discarded where a write changes who may execute what,
  and the translator checks execute permission per instruction as the
  interpreter does. It bound neither until the question "can a cached
  block outlive the MPU" was asked and the answer was yes: code the MPU
  refused to user mode ran from a block translated in supervisor mode,
  or before its area lost the execute bit.
  `test_mpu_exec_permission_both_backends` fails against each of the
  three pieces removed alone.
- **An exception enters supervisor mode**, at either level, as
  R01UH0865EJ0140 2.1.3.3 says. Only SYSCALL cleared PSW.UM, so every
  other exception taken in user mode ran its handler as user -- and a
  fetch-protection fault then faulted again on its own handler.

  Run both and diff them. With no reference model, interpreter against
  JIT on the same guest is the only cross-check this frontend has --
  which is exactly how the CC-RH guest's `puthex` bug was established as
  shared semantics rather than a translator fault: both backends produced
  the *same* wrong bytes.

**Simplifications to be aware of before trusting a result:**

- The INTC is now the real thing: INTC1 (core-local, channels 0-31) at
  `0xFFFC_0000` SELF and `0xFFFC_4000` PE0, INTC2 (global, channels 32 up)
  at `0xFFF8_0000`, with the EICn bit layout from the U2B manual Section
  6.3. Modelled on the **U2B6**, which has three PEs -- the manual's base
  table runs to PE5 because the larger parts have six. The OS timers are
  the real ones now; see [the U2B peripherals](#the-u2b-peripherals).
  `EEIC`, the table reference method and `EIBD`'s PE binding are
  modelled; the binding groups (`EIBG`, `I2EIBG`) and `EIBD`'s guest
  machine field are stored and do not route.
- Exception vectors use the compact offsets in `handler_address()`; a real
  part's table is larger and `RBASE`/`EBASE` flag bits are masked off rather
  than honoured.
- Misaligned data accesses raise `MAE`. Most real G4MH parts permit them.
- `PID`, `HTCFG0` and `MCFG0` read as zero rather than identifying a part.

**The encodings are now checked against the manual, and the first pass was
wrong in six places.** `docs/renesas/rh850g4mh-users-manual-software.pdf`
(R01US0209EJ0220) is the authority; it settled that

- `LDSR` and `STSR` use their two register fields in *opposite* senses, so
  implementing one by analogy with the other gets it backwards;
- `JR`/`JARL disp22` carries its *high* displacement bits in the first
  halfword, the reverse of the RISC-V habit;
- G4MH has no `RETI` at all -- V850's single return was split into
  `EIRET`, `FERET` and `CTRET`, which name their level in the opcode
  rather than inferring it from PSW;
- sub-opcode 0x160 is shared by `DI`, `EI`, `PUSHSP`, `POPSP` and `CLL`,
  told apart by the whole reg2 field and not by its top bit;
- `HALT` and `SNOOZE` share 0x120;
- **reg2 == 0 is an opcode extension throughout.** `CALLT` hides in the
  `MOV imm5` slot, `DISPOSE` in `MOVHI`/`SATSUBI`, `MOV imm32` in `MOVEA`,
  `JMP disp32` in `MULHI`, `JR disp32` in `MULH imm5`, `PREPARE` in `JR`.
  Decoding on the opcode alone made six unimplemented instructions retire
  silently as writes into r0 instead of raising RIE -- which is far worse
  than not implementing them, because the guest gets a wrong answer rather
  than a clean exception. Every such slot now tests reg2.

The lesson generalises: **an ISA that reuses a register field as an opcode
extension will not tell you when you ignore it.** Before adding an
encoding, grep the manual for every instruction sharing its opcode, not
just the one being added.

**And it happened again, twice, in the same shape.** Adding the compiler
set found both:

- `SATADD imm5` never tested reg2, so half of every `CALLT` -- the half
  with bit 5 of the vector set, because the opcode's low bit *is*
  imm6[5] -- retired as a saturating add into r0. Discarded, call never
  made, nothing to show for it. Its neighbour `MOV imm5` had the check.
  One slot of a straddling pair being guarded is not the pair being
  guarded.
- **A shared opcode can hold two instructions of different lengths, and
  that is worse than two of the same length.** `g4mh_insn_is_48` answered
  "48-bit" for the whole of `0x37` with reg2 == 0 and for the whole of
  `0x3C`/`0x3D` with bit 0 of the second halfword set. `LOOP` is 32-bit
  and lives in the first; `PREPARE`'s short form is 32-bit and lives in
  the second, alongside 48-bit disp23 loads *and* a 64-bit `PREPARE`. A
  wrong length is not a wrong answer, it is a desynchronised instruction
  stream -- every instruction after it is garbage. The length decoder and
  the execute switch have to make the *same* test, and the only way to
  know is to enumerate everything in the slot including its width.

Both were invisible while the instructions raised RIE, which is the
argument for implementing a slot completely rather than one encoding of
it at a time.

**There is no reference model, but there is now a toolchain.** RV32 has
riscv-arch-test, the Berkeley suite and Sail to disagree with; G4MH still has
nothing that will tell you an *answer* is wrong. Its tests are hand-assembled
halfword arrays in `tests/unit/test_g4mh.c`, deliberately not sharing an
encoder with the interpreter — a shared one would pass while both were wrong
the same way. Treat any G4MH *semantic* result as verified only as far as
those tests reach.

**Encodings are a different matter, and are now checkable.** Renesas CC-RH
builds in the `ccrh:latest` image (`docs/renesas/Dockerfile`), and its
assembler is a second, independent encoder —
`scripts/g4mh-check-encodings.sh` assembles a set of instructions and prints
the fields this frontend decodes them into. **Run it before hand-writing an
opcode constant.**

It found a real bug on its first run. `CMPF.S` carries its condition in the
**reg3 field** and its target CC bit in the sub-opcode's low bits; this
frontend had the two the other way round, inferred from a manual diagram
that draws the field as `0FFFF` and names neither part:

```
cmpf.s 0x4, r6, r7, 3   E7372624   sub=0x426  reg3=4
cmpf.s 0xC, r6, r7, 5   E7372A64   sub=0x42A  reg3=12
```

The second settles it — `0xC` does not fit in three bits. Every
hand-written test passed either way, because they all used fcbit 0, where
the two readings coincide. `CMOVF.S` and `TRFSR` are genuinely the other
way round (fcbit in the sub-opcode, reg3 the destination), which is what
made the wrong reading look plausible.

The compiler is also worth using for what it *chooses*: `-Xcpu=g4mh
-Xfloat=fpu` on `a < b` emits `cmpf.s` / `trfsr` / `setf`, which is the
combination a guest will actually contain, and confirms the operand order
`reg2 < reg1` that the manual states and that is easy to implement
backwards.

## The U2B peripherals

Modelled from the RH850/U2B hardware manual (R01UH0923EJ0130) at the
U2B6's own addresses, so a vendor driver reaches them by the numbers it
was written against. Each is driven by the platform's time hooks where
it has a clock, and none is a host passthrough.

| section | device | units on the U2B6 | where |
|---|---|---|---|
| 2 | the ports | 17 groups with pins, 15 inside the part | `0xFFD9_0000`, and `0xFFDA_0000` for JP0 |
| 15 | the clock controller | 1 | `0xFF98_0000`, and `0xFF98_8000` for the always-on area |
| 33 | WDTB, the window watchdog | 3, one per PE | `0xFFBF_1000`, `0xFF89_9000`, `0xFFBF_1200`; channel 22 on its PE's INTC1 |
| 34 | OSTM, the OS timer | 3 | `0xFFBF_0000`, `0xFF89_A100`, `0xFFBF_0200`; INTC2 channels 360, 361, 841 |
| 44 | LTSC, the long-term system counter | 1 | `0xFFC7_8100` |
| 56 | ECM, the Error Control Module | 1, of two halves | `0xFFCC_D000`, `E000`, `F000`; channels 8 and 9 on each PE's INTC1, or FEINT |
| 57 | KCRC, the data CRC unit | 4 | `0xFFD4_0000` + 0x200 n for even n, `0xFFD8_E000` + 0x200 n for odd |
| 63.12 | the option bytes | 96 words | `0xFF32_0B00` |

### The ports

`g4mh_port.c`, section 2, with the pins and registers that the manual's
attachment gives the U2B6 in its 292 pin package. Every register is there --
the level, the direction, the function and its number, the pulls, open drain,
the inversion, and `PCRn_m`, which is the same bits a pin at a time -- behind
`PKCPROT` and `PWE`, and `PPRn` reads what is on the pin by the figures' own
gates: the port's register of an output unless `PBDC` has its input on, and
nothing of a pin given to a function that is not here.

**A pin goes out through `emu_pins.h`**, which knows no RH850: 16 pins a bank,
what is driven, and what a board says is on them. A frontend with pins has the
hook `emu_cpu_ops_t::pins`; two things are at the other end of it.

*A Nucleo's own pins*, through the STM32 HAL (`src/platform/stm32/pins.c`), at
the guest's store. They are those of Renesas's starter kit, so a program for
its lamp and its button has both:

| the U2B6's | F746 | F446 | N6 |
|---|---|---|---|
| P02_3, red | PB14, LD3 | | PG10, LD2 |
| P02_8, green | PB0, LD1 | PA5, LD2 | PG0, LD3 |
| P02_10, blue | PB7, LD2 | | PG8, LD1 |
| P14_0, the button | PC13 | PC13, low when pressed | PC13 |

The lamps are the link's activity lights until a guest makes one of those pins
an output. The button stays the NMI pin's in a `-DEMU_NMI_BUTTON=ON` build, and
the RP2350 board has nothing wired to be any of them. A guest that sets the
host's pins itself, through the passthrough window, does so as before: the two
are different programs' business, and nothing arbitrates between them.

*A datagram a change* over UDP, from any board with its link up and from
`emu-host --pins-udp HOST:PORT`: [network.md](../network.md#the-pins--udp-5850),
and `scripts/pins-watch.py` to read them.

**An error can turn an output off** without the program: `PSFC` names the
pins, `PSFTS`, `PSFTSE` and `PSFTSAE` which of the ECM's three triggers each
goes by. And `ERROROUT_C`, the checker's error output, is the one alternative
function with a source here, on P11_2, P12_8, P22_5 and P32_3.

Not modelled: every other alternative function; the noise filters and edge
detection of 2.7, and the external interrupts and `ERRORIN` inputs behind
them. The LVDS buffers' controls, the drive strength, the input type and the
pulls' voltage are kept and read back, and change nothing. A group that this
package does not have reads its reset values and ignores writes.

What it was held to: every register of every group against the attachment's
list, by script; 602 mutants of the file, of which those left change nothing; the pins against a second model written a pin at a time from
the same figures, 60,000 random steps with every register compared
(`test_g4mh_port`); a guest that asks its own pins (`tests/guest/g4mh/pins.c`,
ctest `guest-g4mh-pins`, both backends and the reports they make); and the
three Nucleos, where the F746's `MODER`, `ODR` and the N6's, read by the probe,
were the guest's, and the F746's PC13 driven by the probe was the guest's
button going down and up. The first two are one reading of the manual twice.

### The clocks

The clock controller (`g4mh_clock.c`) has the internal oscillator and the
emergency one, the main oscillator, the PLL and the SSCG, the selectors and
the dividers, each behind its key; and it is what turns the platform's
microseconds into every other device's counts. A device is told how many
periods of its own clock have gone by since the reset, and knows no
frequency:

| clock | out of reset | geared up | whose |
|---|---|---|---|
| CLK_CPU | 100 MHz | 400, or 320 or 240 by `CKDIVMD` | the TPTM |
| CLKC_HSB | 20 MHz | 80 | OSTM, LTSC |
| CLK_WDTB | 312.5 kHz | what `CKS_WDTC` selects: 10 MHz, 312.5 or 250 kHz | WDTB |
| CLK_ECMCNT | 10 MHz | the same | the ECM's delay timer |

**They are brought to the time only while one of them counts.** The platform
says the time once a slice, 4,096 instructions, and telling it to ten devices
by four clocks was 1,100 cycles of an M7: 2.3% of CoreMark translated, a guest
that has no timer running. Now the time is kept, and the devices are brought
to it when one is next read or written -- unless something runs that would
speak by itself: an OSTM, an interval or up timer of the TPTM, a watchdog, the
ECM's delay timer. The LTSC, the TPTM's free-running timer and an oscillator
that is starting are right whenever they are asked, and are asked by nobody
else (`something_counts`, `test_what_counts`). CoreMark on the F746 under the
JIT is 11.73 host cycles an instruction, against 11.84 before the ECM, the
clocks and the ports, and 12.01 with them told each time.

**And a core that runs is not asked what could wake it** (2026-12-29). The run
loop asks each core for its state once a slice, and part of the answer was
`wakeable`, for which every channel of both controllers is looked at.
It is read of a parked core alone, and is worked out for one alone now. That
was 11% of CoreMark's host instructions under the JIT, and 10.80 cycles an
instruction on the F746 are what is left of 11.72. It came with the
controllers' 1,024 channels (fbac11f), and was found when virtualization made
the look at each of them dearer, by 0.7% of CoreMark.

**The part starts from its internal oscillator**, and everything counts a
quarter as fast as a driver is written for until a program does figure 15.11:
the main oscillator, 5 ms, the PLL, 222 us after it, the divider lowered, the
two system clocks moved over, the divider raised again. `test_gear_up` is
that program, and has the counters say the frequency at each step.

A status register is not its control register: a selector told to take a clock
that does not run stays where it was, and moves when that clock is stable. The
manual says of it only that it "is not guaranteed", so a driver that forgot to
wait works here and may not on the part.

**Where an image starts says which reset it had.** In code flash it is the
part's: the option bytes are read, and the clocks are the internal
oscillator's. In RAM something has loaded it, and what loads a program on the
part has geared the clocks up before: so has this, and a guest linked for RAM
finds 80 MHz as it always has here. The rest is as the reset leaves it, the
watchdogs' clock among it.

Left out: the standby modes and their stop masks, kept and without effect;
the clock monitors (section 16); the SSCG's modulation, up to 5% of its
frequency; and SSCG1, the DFP's, which the U2B6 has not. **The emulator's
speed is not the guest's clock**: CLK_CPU is what the TPTM counts and not how
many instructions are run.

### The option bytes

Flash that the part reads at every reset, before the first instruction
(`g4mh_option.c`). They are a memory and no device: filled with a U2B6's
shipping values (table 63.48, which the test has whole from the manual's
text), written by the segment that a project's image has for them, read by the
reset, and read-only to a guest, the flash sequencer not being here.

| word | what it does |
|---|---|
| OPBT1, 26, 27 | the watchdogs: counting from the reset or from the first trigger, the fixed code or the varying one, and WDTB0's settings |
| OPBT3 | which cores there are; one that is disabled `BOOTCTRL` does not start |
| OPBT9 | which cores come out of the reset with virtualization on ([below](#virtualization)): PE0 to PE2, as shipped, and what `IHVCFG.IHVE` starts as |
| OPBT11 | the PLL started by the reset, which it is as shipped, and CLK_CPU's ratio |

The others are for what is not here or has no such choice: WDTBA's (OPBT0),
the FP-SIMD's enable (OPBT3), the crystal's
frequency, which changes no clock that is counted. The reset vectors are kept
and not looked at: an image's entry point is where it starts. And a segment
that falls in a RAM the frontend has is copied there on a board as well, where
the image is otherwise run from where it is (`emu_elf.c`, `in_other_ram`).

### OSTM

Three 32-bit timers on PCLK, CLKC_HSB (`g4mh_ostm.c`), counting down from
`CMP` in interval mode or up from zero in free-run compare mode, with the
start interrupt (`MD0`), the no-reload start (`MD2`), the forced restart
and OSTM0's toggling output bit. They replaced a stand-in at
`0xFFEC_0000` -- a 64-bit counter with a compare, raising channel 0 --
that no guest here used and no vendor driver could.

**The counter is computed from the time, not ticked.** While a unit
runs its value is a function of the time since it started, and its
interrupts are an arithmetic sequence from there -- the underflows, every
`CMP + 1` counts, or the matches, every 2^32. An update from the
platform counts the terms up to now and raises if the count moved, so a
read between updates is exact and a 53-second free-run period costs the
same as a microsecond one. Several interrupts due between two updates
are one edge; OSTM0's output bit counts them mod 2 and so comes out the
same however the platform slices time, which
`test_ostm_toggle_any_slicing` holds at steps of 1, 7 and 100 us.

One statement of the period serves both the count and the interrupts.
It was two at first, and the mutant that made the period `CMP` passed
the interval test: one period cannot tell 799 counts from 800, and the
counter still read right while only the interrupts drifted. The test
now looks a hundred periods in, where the counter is back at `CMP` and
the interrupt keeps its phase only with the reload counted.

**The first period is as long as the others.** The interrupt comes with the
count that leaves zero, the block diagram's "underflow", and not with the one
that arrives there: `CMP + 1` after the start, as figure 34.6 and table 34.19
have it. It was `CMP`, and with `CMP` = 0 and the start interrupt there were
two at once and OSTM0's output did not move (figures 34.8 and 34.12, which
`test_ostm_figures` goes through a clock at a time). And that output is made
from the interrupt: with `IE` clear it stands still.

The interrupts are INTC2 channels, so `EIBD` decides which core takes
each -- "one per core" is a convention of the software, not a wire. That
needed the controller to reach channel 841 and a second core to take a
global channel correctly; see [INTC1 / INTC2](#intc1--intc2).
`test_ostm_interrupt_taken` has a guest program take OSTM0's through the
core's vectoring and checks the cause register reads EIINT + 360.

| mutant | fails |
|---|---|
| interval period `CMP`, not `CMP + 1` | the interval test at three places, and the slicing one |
| a forced restart that honours `MD2` | the start-mode test |
| a free-run period of 2^31 | the free-run test's second match |
| the output toggled once an update, not once an event | the slicing test |
| `CMP` rewritten without rebasing | the free-run test's moved match |
| `advance_time` not reaching the timers | the guest-taken interrupt |
| the controller back at 128 channels | 19 checks |

OSTM1's and OSTM2's are errors to the [ECM](#ecm) as well, 80 and 81, and
OSTM0's output is the ECM's error output in its dynamic mode.

Not modelled: the PIC's simultaneous start (`OSTMnTSST`).

### WDTB

One window watchdog per PE (`g4mh_wdtb.c`): a 16-bit counter on
CLK_WDTB, overflowing after 2^9 to 2^16 counts, interrupting
(WDTBnTIT, channel 22 on its PE's INTC1) at 75% of that or at `WIS`,
and restarted only by the activation code written inside the window --
the last 25, 50, 75 or 100% of the interval, or from `WOST`. The fixed
code is ACH; the varying one (VAC) is ACH less a reference that follows
the expected code rotated, table 33.23, which the test walks.

**What an error does is the ECM's decision, and its default is
narrower than "the watchdog resets".** Overflow, a wrong code, a
trigger in the closed window and a changed setting all assert
WDTBnTRES to the [Error Control Module](#ecm), which raises an interrupt to
the cores it is configured for, an internal reset, both or neither. Its
reset configuration enables one thing: `ECMIRCFG7` resets to
0000 0010H, bit 4 of word 7, error **228 -- WDTB0's** -- is an internal
reset. WDTB1's and WDTB2's (260, 292) do nothing until software
configures the ECM, and no interrupt notification is enabled for any.
So a WDTB0 error left to itself stops every core and the run says `system
reset by WDTB0`; the other units latch, as the manual says a failed unit
does, and nothing else happens.

NMI mode (`ERM` = 0) changes none of this. It adds WDTBnTNMI, which
goes to the PIC's Hi-Z control for the motor timers' outputs, not to an
interrupt controller -- the name says NMI and the signal never reaches
a core. FENMI, the core's non-maskable interrupt, comes from the
external NMI pin through FENC ([FENMI](#fenmi)), which nothing here
drives yet.

[The option bytes](#the-option-bytes) choose the start mode and the code. In
default start mode the counter runs from the reset, its settings are fixed,
and **the window is open until the first trigger** (33.4.5): a unit that the
reset had started refused one that came early, which no program could meet
before the option bytes were here. `test_g4mh_timers` has the OSTM, the
watchdogs and the LTSC against models clocked a period at a time.

| mutant | fails |
|---|---|
| every unit's error a reset | WDTB1's overflow leaving the system running |
| the interrupt at half the interval | the 75% check, from just before it |
| the window fraction inverted | the window test and the WOST/WIS one |
| settings changeable after the first write | the locked-settings test, both halves |
| REF from the code written, not the one expected | the VAC walk's wrong code |
| a trigger that ignores the window | the window test and the WOST one |
| no latch after an error | the latch test |

### ECM

The Error Control Module (`g4mh_ecm.c`, section 56): every monitor of the
part reports to it by a number, 0 to 319 on the U2B6, and software says what
each error does -- an interrupt at EI or FE level to the cores it names, an
internal reset, the error output pin, a port's safe state, the start of a
timer that does one of the last if the handler does not stop it.

**The table is the device.** Table 56.11 has a row an error and a column a
function, and 144 of the 152 errors there are can do everything, but for a few
cells. `g4mh_ecm.c` has it as one mask of the errors and those exceptions;
`test_g4mh_ecm.c` has it whole, 320 bytes taken from the manual's text by a
script, and asks every error for every function: enabled, not enabled, and
masked.

**An interrupt of the ECM is never FENMI**, whatever `INTECMNMI` is called.
At EI level it is EIINT8 of each core that `ECMINCFGi_j` names -- EIINT9 of
the core whose own lock step failed -- and at FE level FEINT, which that
core's `FEINTMSK` still masks. The list of what was wanted here had FENMI in
it; figure 6.1 has the NMI pin alone behind that.

**It is two units**, a master and a checker, and what they are for is to
differ. An error reaches both; `ECMMESET` and `ECMCESET`, `ECLR` and the
triggers' are written apart, so between the two writes the halves disagree,
which is error 20: raised in each half that `ECMPEM` does not mask, once for
as long as its flag stands, and again if the flag is cleared and they still
differ.

**The error output** is low out of reset, and software clears it. After that
it is low while a flag that `ECMEMKj` lets through is set, and stays low when
the flag has gone until `ECLR` -- which `ECMEOCCFG` can hold off until so many
counts after the last error. A guest reads the master's in bit 0 of `ESSTR0`,
which is what the part's own loop back is for, and the checker's on whichever
of its [port pins](#the-ports) it has been given.

**The delay timer** counts CLK_ECMCNT, 10 MHz, from an interrupt of an error
that `ECMDTMCFGj` names, or from software, and at its compare value raises
error 11. An internal reset stops every core and the run says what asked:
`WDTB0`, `OSTM1`, `ECM delay timer`; the flags would say it to the program
after the reset, and there is none here.

What reports to it: the three watchdogs, OSTM1 and OSTM2, software by the
pseudo error registers -- the software alarms, 192 to 194 on a U2B6, are among
those -- and a core's data access that the bus refuses. The other monitors are
of things that do not fail in an emulator -- lock step, ECC, the clocks.

**A data access that the bus refuses is no exception.** "An error that is
detected externally to the CPU does not generate a SYSERR exception"
(R01UH0923EJ0130 3.2.4.1(2)(c)), and MDP is the MPU's word alone: what is told
is error 255 of the ECM, 287 of PE1 and 319 of PE2 (3.10.12), as an interrupt,
a reset or a flag, as the program has it, and the program goes on
(`g4mh_access_error`). Until 2026-12-31 it was an MDP here, "which is what a
part with an MPU over all of its memory would raise". What a load reads there
the manual does not say, and it is 0; a store is lost; LD.DW, ST.DW and the
quadwords ask each word by itself. A program that asks the ECM nothing hears
nothing, so what the runner says of a stopped guest has their number and the
last one's address. **A fetch** there is SYSERR `11H`, resumable (tables 3.104
and 3.257: "an unimplemented area is fetch accessed").
`test_access_errors` has each memory instruction on both backends,
`test_access_errors_told` the interrupt, fuzz-g4mh-mpu's reference the count,
the address and the 0 of each, and `mmiobench` the flag, on the F746 too.

The three error triggers turn off the outputs that ask for it in `PSFC`
([the ports](#the-ports)). Not modelled: the PIC's Hi-Z control, which has the
same triggers; the external error inputs.

Of 407 mutants of the file the tests leave the ones that change nothing: the
locks, which only an SMP host has, a loop's bound one past where the next
array begins, and constants equal in the bits that count.

### FEINC

What FEINT is asked by (6.3.18 to 6.3.20): each PE's `FEINTF` has a flag for
the ECM, for the TPTM and for the secure watchdog, `FEINTMSK` a mask of each
and `FEINTC` takes them back. **Out of reset all three are masked**, and FEINT
is a level: the core taking it clears nothing, so a handler that returns
without writing `FEINTC` is entered again.

For as long as the TPTM was the only source there was a pending bit and no
mask, under a comment that the registers "would be modelling the manual rather
than the part". A guest that started a TPTM and had never written `FEINTMSK`
was so given interrupts that the part keeps from it, and one that did not
clear the flag was let off (`test_tptm_interrupt_feint`, whose guest now says
what it wants; `test_ecm_interrupts`, whose handler is entered three times
because it clears the third).

### KCRC

A CRC engine with a programmable polynomial of 8, 15, 16, 32 or 64
bits, input and output reflection and an output XOR mask
(`g4mh_kcrc.c`). The state is the CRC register before the mask: a write
to `DOUTn` installs the initial value, each `DIN` write folds 8, 16 or
32 bits in, and a read of `DOUTn` applies the mask -- which is why
`DOUT0` reads 0 out of reset, with the register and the mask both at
FFFF_FFFFH.

Three things the manual says only by example:

- **A word is fed least significant byte first.** Its CCITT16 sequence
  writes 34333231H, 38373635H and 39H and gets 29B1H, the check value of
  "123456789".
- **CMD1 reflects each input byte and CMD0 the result** -- refin and
  refout.
- **CMD2 reflects the polynomial, the input and the output together**:
  the CRC32 row with the reversed polynomial EDB88320H and only CMD2
  has the same check value as the plain CRC32 row.

The test is table 57.15 itself: all eleven rows, from the polynomial,
mask, initial value and control word it lists, give its check value.
Each of the three facts was broken in turn and each failed the check
that names it, and nothing else:

| mutant | fails |
|---|---|
| words fed most significant byte first | the manual's word sequence alone |
| CMD2 left out of the input reflection | the CRC32-reversed row alone |
| the read without the mask | 14 checks |

## INTC1 / INTC2

Implemented from the RH850/U2B hardware manual R01UH0923EJ0130, tables
6.15 (EICn), 6.16 (IMRm), 6.20 (EEICn) and section 6.4.6 (priority).

**EICn, EEICn and IMRm are three windows onto one per-channel word, not
three registers**, and the manual says so:

- "All bits except EIP[5:4] of EEICn are shared with EICn."
- IMRm registers "are an aggregation of the EIMK bits from the EIC
  registers. Setting of the EIMK bit in the EIC register is reflected in
  this register. Also the setting of a bit in this register is reflected
  in the EIMK bit of the corresponding EIC register."

They were three separate stores here, and they disagreed in the
direction that matters: `imr[]` was written by the guest, **never
consulted when choosing a channel**, and reset to zero against an
architectural `FFFF_FFFFH`. A guest that masked a channel through IMRm
was not masked at all, and one that unmasked through IMRm never got the
host-line callback. The state is now held once, in EEICn's layout
because it is the superset, and the other two are computed.

What that fixed, each confirmed by reverting it:

| | was | is |
|---|---|---|
| IMRm | a dead array, reset 0 | the EIMK bits, reset FFFF_FFFFH |
| priority | 4 bits compared | 6 (EEICn.EIP[5:0]); 16 no longer ties with 0 |
| EEICn | read as zero | the canonical word |
| EICn 16-bit write | cleared EIP[5:4] | preserves them |
| EICT | writable | read-only, as the table says |
| EIOV | never set | set when an edge arrives with EIRF already 1 |
| EIRF on acknowledge | always cleared | cleared only in edge detection |
| IMRn address | — | `+1000H + 04H*n` for n=1..31; 0x1000 is IMR0's slot and belongs to INTC1 |

**INTC2 is held once, and every core reaches the same words.** It was
the upper part of an array in every core's controller, of which only
PE0's was ever written: registers and the host's lines go through PE0's.
So for a global channel bound to PE1 or PE2, three things went wrong at
once -- the core it was bound to was not told when it was raised (only
the raising controller's core was), its core vectored by the priority
and the method in its own untouched copy, and its acknowledgement
cleared that copy, so the request stayed set and was taken again. The
method is the costly one: each core vectors a table-reference interrupt
through its *own* INTBP, so a global channel can have a handler table
per core, and PE1 read EITB as its reset 0 and vectored directly, past
its table. Nothing tested a second core taking a global channel.
`g4mh_intc2_t` is the one copy now, and `test_intc_global_from_other_pe`
is that case, for channel 40 and for 841; against the commit before it
fails 5 checks, one per defect.

**The channel range is the U2B's, 0 to 1023**, which it had to be for
the devices this frontend models at their own numbers -- the OS timers
at 360, 361 and 841, the TPTM's up-timers from 413 -- where 128 had
covered only the host's interrupt numbers. INTC1 is 32 channels a PE
whatever the width, and INTC2 costs two words a channel once, about
8 KB -- measured on the F746 as guest RAM, 254 KiB to 246 interpreted
and 143 to 135 with the JIT. G4MH CoreMark there is unchanged by the
four commits that added KCRC, the controller, the OS timers and the
watchdogs: `crcfinal 0x65c5`, the same 525 translations, and 96.56 to
95.12 host cycles an instruction interpreted, 54.35 to 53.27 translated,
against a worktree at 1aead44. **Removing a counter nothing read**
(`cycles`, incremented on every instruction and exception entry) then
took it to 91.58 interpreted, from 95.00 at b52b828, and the F446 from
150.42 to 143.65; callgrind says 2.42% fewer host instructions
interpreted and 1.35% under the JIT, to the same retired count
(2026-10-26). The search for a pending channel walks two bitmaps of requested,
unmasked channels instead of the words, kept by the one function that
writes a channel word; `test_intc_pending_summary` holds them to the
words, and the search to a brute-force one through the register
windows, across 4,000 random steps through every way in. Each of four
mutants -- a bit never cleared, the news told to the raising core alone,
EIBD ignored, ties to the higher channel -- fails it or the PE1 case.

### The priority ceiling

The controller picks the highest-priority unmasked channel; the **core**
then decides whether to take it. U2B figure 3.17 is the shape: `ISPR`
*or* `PSW.EIMASK`, selected by `INTCFG.EPL`, and then `PLMR`, with a
mask from either refusing.

| | | |
|---|---|---|
| `PLMR.PLM` | both modes | admits `p < PLM`; resets to 16 |
| `ISPR` | `EPL = 0` | bit per level, set on acknowledge; any bit at a level ≤ `p` refuses |
| `PSW.EIMASK` | `EPL = 1` | admits `p < EIMASK`; acknowledge stores `p` |

**Both threshold fields count acceptable levels, not masked ones**, so
the test is `p < value` and not `p <= value`. Reading them the other way
is off by one at every level and admits priority 63, which the
architecture never acknowledges — `PLM = 1` accepts priority 0 alone and
`PLM = 0` accepts nothing (tables 3.49 and 3.52).

`EIRET` clears **the highest-priority bit set in ISPR** — the lowest bit
number — not one remembered from entry. That is what makes the bits the
nesting stack without the hardware storing one. It is conditional on
`PSW.EP` being clear *as EIRET executes*, which is the handler's EP
rather than the one being returned to, so the clear happens before the
PSW is restored.

Two edges that a straightforward reading gets wrong, both tested:
a priority of 16 or above **sets no ISPR bit** when acknowledged (note 4
to table 3.44) yet is refused while *any* bit is set (note 5); and
`INTCFG.ISPC` turns the automatic update off entirely, making ISPR
writable so software can run its own ceiling through PLMR.

`PLMR` resets to 16 and `INTCFG` to `000F0000H`. Leaving PLMR at zero —
which a `memset` would — masks every priority, so a guest that never
writes it would take no interrupt at all while every EIC register said
it should.

**An LDSR that lowers the ceiling is seen by the next instruction** —
"the new PLMR value is reflected in the instructions following that LDSR
instruction" — so `g4mh_sr_write` dirties the interrupt check for every
register of selID 2, not for PSW alone. Until 2026-10-26 it did the
latter, and a channel that an LDSR to PLMR, ISPR or INTCFG had just
admitted stayed pending until something unrelated looked again; a core
that halted next never took it. Both backends run LDSR in the
interpreter, so they agreed and the fuzzer could not see it — a seed
written for it did (`test_ldsr_lowers_ceiling`, 8 failures with the fix
reverted).

The ceiling is raised in **two** places, because this frontend keeps a
separate copy of the run loop's interrupt check for the JIT: the
interpreter's path and `g4mh_jit_take_irq`. That file has now needed the
same addition twice — FE-level delivery first, the ceiling second.

Level detection is implemented as a rule -- EIRF read-only, no
acknowledge clear -- but no modelled source sets EICT, so the path is
unreachable today. It is written down rather than left out so that a
level-sensitive device has somewhere to land.

## MPU

Implemented from R01UH0923EJ0130 section 3 "CPU System" -- tables 3.65
(MPM), 3.66 (MPCFG), 3.74-3.77 (MPLA/MPUA/MPAT/MPIDn) and the rules in
3.2.5.1(4) and (5). The virtualization manual R01UH0865EJ0140 gives the
same register map in its table 3.12 and defers every bit layout to the
above, which is why it alone is not enough to build from.

Thirty-two entries, each three registers reached through a **window**:
`MPIDX` selects the entry and `MPLA`/`MPUA`/`MPAT` refer to whichever one
that is. Same shape as the INTC's `EICn`/`EEICn`/`IMRm`, and held the
same way -- the entry array is the state, the system registers are a
view of one element.

An access must satisfy **two independent gates**, and this is the part a
mode-only model gets wrong:

| gate | what it is |
|---|---|
| mode | `SR`/`SW`/`SX` in supervisor, `UR`/`UW`/`UX` in user |
| SPID | `RMPIDn`/`WMPIDn` indexed by which `MPIDn` holds the accessing SPID, or bypassed by `RG`/`WG` |

Both must allow. Treating them as alternatives opens every area to every
master the moment `SW` is set -- the A/B for that is 8 failures.
`RMPIDn` covers *execution and reading together*, so there is no
`XMPIDn`; the mode group still keeps them apart, and an area that is
readable and not executable refuses a fetch.

Other rules worth stating because each has a test that fails without it:

- **`MPM.SVP` clear means "enable all accesses in SV mode"** -- all,
  fetch included, with no entry configured. A supervisor guest that never
  sets `SVP` runs unprotected however its entries look, which is the
  reset arrangement.
- **`MPUA` is inclusive and its low two bits read as 1**, and the *whole
  span* of an access must be inside. An access straddling the top is a
  violation even though its first byte is not.
- **Overlapping areas: permitted by any one of them is permitted.**
  Stopping at the first match would make entry order significant, which
  it is not.
- **Matching nothing denies.** The opposite of RISC-V PMP's M-mode rule,
  and worth stating because this project carries that habit: a guest that
  sets `MPM.MPE` with no entry covering its own code stops immediately.

Violations raise `MIP` on a fetch and `MDP` on an operand access, with
the address in `MEA`, and the cause as table 3.103 numbers it -- MIP
`90H`, MDP `91H` -- with table 3.115's detail in its top half: which
permission was refused in which mode (`UR`/`UW`/`SR`/`SW`, `UX`/`SX`),
`RMW` for SET1/NOT1/CLR1/CAXI and `BL` for PREPARE/DISPOSE/PUSHSP/POPSP.
The codes were `30H`/`31H` here, MAE `62H` for `C0H` and FETRAP `90H+n`
for `31H+n`, with no detail at all, until a reference was written from
the tables (`G4MH_EXC_CODE` reads the low half). A refused bit operation
or CAXI is refused with both permissions known and before Z moves: MDP
is resumable, so FEPSW must hold the PSW from before the instruction.

Rules the core had wrong until fuzz-g4mh-mpu's reference was written
from 3.2.5.1 ([docs/fuzzing.md](../fuzzing.md#protection-g4mh)):

- **An instruction executes only if every halfword of it is in an
  executable area** -- in two areas is fine, any part refused is MIP
  (3.2.5.1(3)(d)). The check was on the first halfword alone, argued
  safe because bounds are 4-byte aligned; a 32-bit instruction at `...E`
  crosses one regardless, and every 48-bit one spans two words.
  `g4mh_fetch_permitted` reads the length and asks for the rest, out of
  line behind the one `mpu_active` branch; the translator asks the same.
- **LD.DW and ST.DW are one eight-byte access to the MPU**: inside one
  area, never wrapping past `FFFF FFFFH` (tables 3.112, 3.114). Two word
  checks allowed a doubleword across two permitted areas, and a refused
  second word left ST.DW's first written. `g4mh_load_dw` and
  `g4mh_store_dw`; the JIT takes them by a helper while the MPU is on.
- **POPSP never loads sp** ("the sp is not loaded with the value that is
  read from memory"), so a POPSP stopped by an MDP re-executes; r3 was
  loaded and then overwritten at the end, which an MDP between the two
  left for the handler.
- **CAXI sets CY, OV, S and Z** from reg2 - token, as CMP. It set none.

### What it costs when off

One predicted branch on the fetch path and one per data access, testing
`mpu_active`, which is false until a guest sets `MPM.MPE`. Nothing else
may join it: the RISC-V side measured **9.3% of CoreMark** on an
unguarded second condition in the fetch sequence and had to fold two
flags into one `fetch_guard` to get it back.

The fetch check covers every halfword of the instruction, out of line
once `mpu_active` has said the MPU is on; the cost when it is off is the
one branch, as before.

`-DG4MH_EXT_MPU=0` compiles it out; `-DG4MH_MPU_ENTRIES=n` shrinks the
entry file. Both are C macros with defaults in `g4mh_config.h`, not CMake
options.

**The out-of-range `MPIDX` guard is unreachable at 32 entries** --
`MPIDX` is five bits and every value is then a valid entry -- so it is
tested in a `-DG4MH_MPU_ENTRIES=8` build, where removing it costs 2
failures. The first version of that test asserted nothing at all, being
`#if`-ed out in the default configuration, and the second checked the
wrong neighbour: with the guard removed `mpla[N]` runs off the end and
lands on `mpua[0]`, which the test never read. It now snapshots every
entry and requires that none moved.

### The setting check

A write to `MCC` computes `MCR` from `MCA`, `MCS` and `MCI` (3.2.5.1(6),
tables 3.67-3.71 and 3.116): the span `MCA` to `MCA + MCS - 1`, modulo
2^32, judged as an access would be -- one enabled area holding it, the
mode bit, the SPID gate with `MCI` as the SPID -- for both modes at
once, whatever `PSW.UM` is. `MCC` reads 0. `OV` marks a span "crossing
`0000 0000H` or `7FFF FFFFH`", read here as passing from `FFFF FFFFH` to
0 or from `7FFF FFFFH` to `8000 0000H`, the sense 3.2.5.1(3)(e) gives
"spans over"; `MCR`'s own table says "includes", which would make every
span starting at 0 an error. The manual is the only authority, and this
is a reading of it.

Writing the setting-check registers -- or `MPIDX` -- does not discard
translations. An OS calls the check per service request.

**Nor does an area of data** (2026-12-29). With the MPU on a block takes one
thing for granted, that its instructions might be fetched; each load and store
in it is a helper's, which asks. So a write to an entry discards blocks only if
the entry gives execute permission, before the write or after, and the write
changes to whom or where; and a write to `MPIDn` or `MPCFG.HBE` if the value is
another (`g4mh_mpu_fetch_moved`). An OS that gives each task its stack and its
data, and writes the same code's area again, discards nothing at a change of
task. Until then any of those writes did, right in every test and as dear as
not translating ([the hypervisor](#virtualization) went from 196 flushes to 8).
`test_what_discards` holds it from both sides: 20,000 writes at random, and
every fetch there is asked before and after each, so that none which changes an
answer keeps the blocks, and few of the others discard them.

### Not implemented

`MPBK` reads 0 (one bank, which is what `MPCFG.NBK` reports). `CFALI` does not load or
lock anything, there being no cache; but it and `CHBII` are checked
against the MPU, as a read of the 32-byte line their address falls in
(tables 3.111, 3.117) -- an MDP with MEA the line's start. Neither was:
the address never reached the cache operation.

## Register banks

R01UH0923EJ0130 3.2.4.5. An interrupt using the table reference method,
at a priority whose `RBCR0.BE` bit is set (bit 15 for 15 and up), saves
PC, PSW, EIIC, FPSR, r1-r19 and r30 -- or every general register, with
`RBCR0.MD` -- to memory below `RBIP`, bank `RBNR.BN` at
`RBIP - BN x 60H` (90H in mode 1), in table 3.109's order, and counts
it. `RESBANK` reads bank `BN - 1` back into EIPC, EIPSW, EIIC, FPSR and
the registers, and counts it off. The handler runs with PSW.ID as
`RBCR1.NC` says, so it can take higher interrupts at once.

| condition | what happens |
|---|---|
| BN above `INTCFG.ULNR`, or 63 | SYSERR 1CH, terminating: FEPC the interrupted pc, the interrupt held |
| the table read or a save refused by the MPU | MDP 95H, terminating, the interrupt held; MEI's type 10110B (save) where the table read's is 10101B |
| `RESBANK` with BN 0 | SYSERR 1DH, resumable: FEPC the `RESBANK` |
| `RESBANK` whose read is refused | MDP 91H, resumable, with `RESBANK`'s MEI row; nothing restored |

The save and restore are made as supervisor and checked by the MPU;
FPSR moves even with `PSW.CU0` clear, as the manual says. `RESBANK`
reads every word before it writes a register, so a fault leaves nothing
half restored -- the manual permits a partial restore there and asks
only that the instruction can run again. Writing `RBNR` with 16 or more
gives 16 (table 3.41).

**Both backends accept interrupts through one function now,
`g4mh_cpu_take_eiint`** (FE level: `g4mh_cpu_take_fe`). The JIT had its
own copy of the acceptance path, and three things -- FEINT delivery, the
ISPR ceiling, the table read before the acknowledgement -- had each been
added to the interpreter's and found missing from it; the bank would
have been a fourth. SYSERR is a range at every reader, 10H-1FH, as UCPOP
is 80H-82H. `test_register_bank_round_trip` runs a bank's whole life as a
guest on both backends; `test_register_bank_rules`,
`test_register_bank_mpu` and `test_resbank_mei` hold table 3.109, the
conditions and the faults (each of sixteen pieces reverted is found).

What it costs, on the F746 (CoreMark, which takes no interrupt, against
a worktree at e90c475; the board's counter, the wall clock agreeing):
91.64 to 90.58 host cycles an instruction interpreted and 52.22 to
51.83 under the JIT, the same retired count and CRC -- nothing; both
acceptance paths are out of line.

## FENMI

The non-maskable interrupt from the NMI pin (6.2.2; table 3.103), raised
through `g4mh_intc_raise_nmi`: FENC's `FENMIF.NMIF` is set and every PE
is asked. A PE takes it ahead of FEINT and whatever PSW.NP and ID say,
cause E0H at offset E0H, with NP and ID set and UM and EP clear; it is
not returnable. `FENMIC` clears NMIF.

**The pin is driven by `--nmi-at N`**: the shared run loop asserts it
through `emu_cpu_ops_t::set_nmi` once N instructions have retired,
clamping the slice so that the interpreter raises it at exactly that
count (the JIT may be a block past, which an asynchronous input
permits). `g4mh-nmi-pin` and `-jit` raise it at 500 in `guest.bin` and
require the crt0's report of cause E0H at slot E0H; each fails with the
hook removed or the clamp gone. **On the F746 the user button drives
it** (`-DEMU_NMI_BUTTON=ON`, [stm32f446/README.md](../stm32f446/README.md#interrupts)),
pressed through the probe by `scripts/check-nmi-button.sh` at
`guest.bin` parked in its final HALT -- which found that a pending
FENMI did not make a parked core wakeable. `g4mh_intc_wakeable` counted
unmasked channels only, and FENMI is masked at none, so
`emu_core_slice` never ran the core again and the press waited for ever;
one pending is a request HALT resumes on now (`test_fenmi_wakes_halt`,
both backends), and so is a FEINT that `FEINTMSK` lets through
(`test_feint_wakes_halt`).

**HALT ends on what is asked for, not on what can be taken**: "even if the
conditions (values of PSW.ID and PSW.NP) for acknowledging it are not
satisfied" (R01US0209EJ0220), and on a G4MH2 whatever ISPR, PLMR and
PSW.EIMASK say too (its note 1). The core then goes on behind the HALT, so a
loop of `di; halt` that looks at its flags turns. What does not end it is what
the controller does not ask: a channel whose `EIMK` is set, a FEINT that
`FEINTMSK` holds, a channel bound to another partition
(`g4mh_cpu_halt_ends`, `test_halt_ends_on_what_waits`: eleven cases, both
backends).

**EP is cleared by an interrupt** -- EIINT, FEINT, FENMI -- and set by
every other exception (3.2.4.1 caution 1). FEINT set it, so its handler
ran as if an exception were being serviced and an FERET from it would
not have told the interrupt controller the interrupt was done.

## The writable bits of the system registers

They were stored as written. Now PSW, EIPSW and FEPSW keep UM, CU0, CU1
where the PE has an FXU, EBV, NP, EP, ID and the flags, with EIMASK
only while `INTCFG.EPL` is set -- and clearing EPL clears EIMASK in all
three (table 3.11 note 1). CU2 is fixed to 0, and so is a CU bit whose
coprocessor the PE lacks: on the U2B6 only PE0 has the FXU, so on PE1
and PE2 an FXU instruction is always UCPOP 81H. RBASE, PID and PEID are
read-only; EBASE, INTBP, SCBP, CTBP, MCTL, SCCFG, INTCFG and the bank
registers keep their defined bits. PID is the U2B's, `0784 0F01H` on PE0
and `0784 0701H` on the others (table 3.256); it read 0.

EIRET, FERET and CTRET leave the saved PC's bit 0 behind: "even if it
is set to 1, the value transferred to the PC ... is 0" (tables 3.10,
3.12, 3.18). An LDSR of an odd value and a return fetched from an odd
address.

## MEI

What an MDP or MAE leaves for a handler emulating the access (tables
3.37 and 3.38): the instruction's length, the register it loads or
stores, the data size and signedness, which kind of instruction, and
read or write. It is written at exception entry from the instruction at
FEPC -- both exceptions are resumable, so that is the one that faulted
-- by `g4mh_mei`, a second decoder of the memory instructions only, on
the exception path: neither backend pays for it per access, and both
get it from one place. What the encoding cannot say is which register of
a block transfer was being moved when the word was refused, so PREPARE,
DISPOSE, PUSHSP and POPSP record it as they fault (`mei_reg`); POPSP's r3
is reported as 0 (note 3).

`test_mei` takes one of each memory instruction -- 69 encodings, the
FXU's nine included, all but the four CC-RH will not assemble taken from
CC-RH's listing -- through
the interpreter and the JIT, outside the MPU's one area for MDP and to a
misaligned address for MAE, and compares MEI with table 3.38's fields
packed by hand; fuzz-g4mh-mpu's reference computes it from what it
encoded. Readings, each in `g4mh_decode.c`: LD.DW and ST.DW with an odd
reg3 report the even register they use, and CAXI and the bit operations
report a read, as note 2 has it.

The table read of an interrupt using the table reference method has no
instruction: MDP `95H`, not `91H` (table 3.103), MEI LEN 0, word, ITYPE
`10101`. That read, and SYSCALL's, is made **as supervisor** whatever
PSW.UM was -- "the memory reads for table lookup during the SYSCALL
instruction are subject to memory protection with the supervisor
privilege" (R01US0209EJ0220), and table 3.76 note 2 says the same of
both -- so a table only SR may read is read from user mode, and a
refusal carries SR. Both were read in the mode the program was in, and
the interrupt's refusal was `91H` with no detail.

`MS` (bit 24 of MDP's cause) is set for LD.DW and ST.DW refused at a
word boundary that is not a doubleword one: the U2B's table 3.115 says
only "a misaligned access", which with MAE raised for every other one
would never occur; the virtualization manual's table 5.6 says when.

## Privilege

R01UH0923EJ0130 figure 3.3 and tables 3.3, 3.4 and 3.9, with the
permission of each system register from the tables of its group (3.43,
3.50, 3.57, 3.64, 3.78, 3.86, 3.94). User code could do anything here
until this: write `MPM` and turn the MPU off, write PSW's UM bit, `HALT`
the core, `EIRET` into supervisor mode.

- **LDSR and STSR**: a coprocessor register whose `PSW.CUn` is clear is
  `UCPOP` `80H+n` (FPSR, FPEPC, FPST, FPCC, FPCFG for CU0; the FXU's
  for CU1, in either mode), then an SV register in user mode is `PIE`.
  User mode may reach CTPC, CTPSW, CTBP, PEID, BMID, PSW, FPST, FPCC,
  FPCFG, the FXU's status registers, TSCOUNTL/H for reading, and a
  performance channel's registers once `PMUMCTRL` allows it; anything
  unlisted "is handled as having the SV permission". PSW's permission
  is per bit (table 3.14): user mode writes the five flags and nothing
  else, with no exception. `g4mh_sr_access`.
- **The SV-privileged instructions** raise `PIE` in user mode: `DI` and
  `EI` (unless `MCTL.UIC`), `HALT`, `EIRET`, `FERET`, `RESBANK` (before
  the RIE that says it is not modelled), `LDM.MP`, `STM.MP`, and every
  `CACHE` operation but CHBII.
- **`SVLOCK.SVL`** makes `SPID`, `MPM`, `MPLA`, `MPUA`, `MPAT`, `MPIDn`
  and `MPBK` ignore writes even from supervisor code, with no exception
  (3.2.2.5(5)); the setting check and `MPIDX` stay writable. `LDM.MP`
  is held to it too -- a reading: the manual names the registers, not
  the instructions.
- **`SPID`** is a register: five bits, written only with an identifier
  `SPIDLIST` lists (every one, here), and is in a block's key while the MPU
  is on, since the MPU's SPID group compares it. It reset to the
  core id and nothing could change it.

Found on the way, each with a test that fails without it:

- **CTRET restored all of PSW from CTPSW**, which is a UM register --
  so user code could load it with 0 and return into supervisor mode.
  It restores the five flags ("only the lower 5 bits of the PSW register
  are updated"), and CTPSW keeps five bits.
- **UCPOP `81H` was taken at EI level and vectored to SYSERR's slot**:
  `g4mh_exc_is_fe` and `handler_address` knew `80H` only.
- **FPE and FXE (`71H`, `75H`) are EI level**: EIPC, EIPSW, EIIC, NP
  kept. They were taken at FE level. The U2B's table 3.103 and the
  virtualization manual's table 4.5 agree.
- **LDM.MP wrote the entry array directly**: no masks, so an entry held
  bits an LDSR of the same word would have dropped, and no new
  generation, so a block translated before it kept running after it
  took execute away (`test_ldm_mp_discards_blocks`). It writes through
  the window's function now.

**What it costs, on the F746** (CoreMark, which runs none of it, against
a worktree at e8ae834; the board's counter, the wall clock agreeing):
written inline, LDSR's checks and a split `g4mh_sr_write` grew the
interpreter's loop by 1.5 KB and cost it 2.2% -- 91.20 to 93.20 host
cycles an instruction at three layouts, the loop being in ITCM where the
layout pad cannot move it. With LDSR, STSR and CACHE out of line
(`g4mh_ldsr`, `g4mh_stsr`, `cache_op`) it is 91.59, +0.4%, at two
layouts; one PIE site shared by every SV-only instruction changed
nothing (91.60) and was not kept. Under the JIT, 51.97 against the old
build's 51.59 to 52.20 at the same three layouts: inside layout.

`test_sr_permissions` holds 49 (register, mode, CU, PMUMCTRL) cases to
the tables, written as data; `test_privileged_instructions`, `test_svlock`,
`test_spid_register`, `test_ctret_restores_flags_only`,
`test_table_reads_as_supervisor` and `test_fp_exception_is_ei_level` the
rest, each on both backends. 28 mutants of this work, each a fix
reverted or a rule broken, were each failed by them
(`scripts/unit-mutant.sh`).

## Virtualization

R01UH0865EJ0140, chapters 2 to 6 for the core and R01UH0923EJ0130 for the two
interrupt controllers and the counters (`g4mh_hv.c`, 2026-12-29). A core has
three states: virtualization off, which is the core of every section above;
the **host's mode**, a hypervisor's; and the **guest's mode**, in which up to
eight guests take turns under a number of their own, `PSWH.GPID`.

**The part comes with it on.** `HVCFG.HVE` is set out of the reset on PE0, PE1
and PE2 by OPBT9's shipping value, so an ordinary program runs in the host's
mode, and the difference it can see is small: a protection violation of the
host's MPU entries has its own cause codes (`98H`, `99H` and `9DH` for `90H`,
`91H` and `95H`). The guests here run in it; the unit tests of the sections
above turn it off, and an image that has an OPBT9 of its own
([the option bytes](#the-option-bytes)) chooses.

| | |
|---|---|
| Registers | `HVCFG`, `GMCFG`, `PSWH`, `EIPSWH`, `FEPSWH`, `HVSB`, `DBGEN`, and selID 9, by which the host reaches the guest's twenty |
| Instructions | `HVTRAP vector5`; `LDM.GSR` and `STM.GSR`, the 36 registers of a guest's context; `EIRET` and `FERET`, which go to a guest where `EIPSWH.GM` or `FEPSWH.GM` says so |
| MPU | the entries from `MPCFG.HBE` up are the host's: a guest's access asks its own, and with `GMMPM.GMPE` the host's as well |
| Interrupts | a channel is a guest's by `EIBDn.GM` and `GPID`; it reaches its guest while that one runs, and another as a *background* interrupt to the host, if `EIBGn`, `FIBG` and `IHVCFG` allow |
| Exceptions | a guest's are its own, but for `HVTRAP`, FENMI and the host's interrupts, and for what `GMCFG` gives to the host: refusals by the guest's entries (`GMP`) or by the host's (`HMP`), and system errors (`GSYSE`) |
| Counters | one enable bit for the host and one a guest in each `PMCTRLn` |

**Twenty system registers are two each**, and an instruction never asks whose
it is using. The ones in use are always in the ordinary place, `psw`, `spid`,
MPM and `sr`; the other mode's wait in `sr[9]`, by the numbers the host knows
the guest's by, and the two sets change places when the mode does
(`g4mh_hv_enter`). So no path that an instruction runs has a test more than it
had, and what an unvirtualized core pays is a comparison an exception.

**What a refusal is called** depends on who refused, and both may: `91H` where
the guest's own entries refuse, whatever the host's say, and `99H` where the
host's alone do. Where an access is of several words or bytes the question is
the whole access's: a doubleword whose halves are refused one by each is the
guest's violation. An instruction is the exception, its halfwords being fetched
in turn: the first one refused says whose it is (`test_violations_shared`).

### What is not there

- **The debugger's half**: `DBGEN` keeps what is written, and there is nothing
  behind it.
- **The guards of the bus**, by which the part keeps a guest from another's
  peripherals: here what a guest may reach is the MPU's to say.

### What checks it

There is no board and no model but ours, so three readings of the manual were
made apart: the code; the unit tests, from the tables (`test_g4mh_hv.c`: the
priority of the seven interrupts over their masks, the 1,200 combinations of
the setting check, INTC1's access table, every register of selID 9); and
fuzz-g4mh-mpu's reference, which has the three modes, with entries written by
the host and by a guest ([fuzzing.md](../fuzzing.md#protection-g4mh)). The
interpreter and the JIT are held to each other by fuzz-g4mh-jit, half of whose
inputs may be virtualized, and five seeds, one a thing: a hypervisor's calls,
a guest's interrupt, a background one, the counters, the areas of the MPU.

**And a program**: `tests/guest/g4mh/hyper.c`, compiled by CC-RH, is a
hypervisor of 300 lines and its two guests. They give up the processor to each
other, raise each other's interrupts, which arrive in the background and change
who runs, and store where their own entries refuse, where the host's do, and
into a channel that is not theirs. Each computes a checksum, which has to be the
one the host gets from the same function by itself, and what each ran is counted
by a counter of its own: 142,549 instructions a guest, on both backends and on
the F746 (`guest-g4mh-hyper-both`).

```sh
./build/g4/emu-host --frontend g4mh --load 0x80000000 tests/guest/g4mh/hyper.bin
```

**A hypervisor under a JIT.** MPM, SPID and the mode change at every trap, and
are in a block's key. A change of guest writes the MPU's entries, and that
discarded every block: 196 times in that run, 2,931 blocks translated for
585,713 instructions, and on the F746 203 host cycles an instruction where the
interpreter takes 211. Now that an area which executes nothing discards nothing
([MPU](#mpu)), and with the guests' areas saying which is code, it is 8 times:
203 blocks, and 22.6 cycles an instruction.

What it costs a program that is not virtualized: nothing that is left. CoreMark
on the F746, which runs none of it, had gone from 11.72 host cycles an
instruction to 11.80 under the JIT and from 81.95 to 81.52 interpreted; looking
for the first found [something larger](#the-clocks), and it is 10.82 and
80.79 now, 10.80 and 80.78 at a second layout.

Of the mutants of what this changed, each line's operators, constants and
calls: 606 of `g4mh_hv.c` and 104 of `g4mh_pm.c`, 52 left; 652 in the other
files, 66 left, each read and either equal to the line it stands for or a cost
and no answer. Fuzz-g4mh-mpu's reference alone, given 500 files of random
bytes, finds 84 of the 104 of `g4mh_mpu.c` that compile, and what it leaves is
the setting check's edges, which the unit test has, and which writes discard
translations.
Readings, where the manual has more than one:

| reading | why |
|---|---|
| an exception to the host clears `PSWH.GM` and leaves `GPID` | table 4.5 names GM alone as changed |
| a host's EIINT that is masked keeps the guests' waiting | "host first" is the controller's rule, whatever the priority, and it reports one channel |
| `LDM.GSR` reads every word before it writes a register | the manual lets some have been loaded, and asks only that it can be run again |
| the `LDSR` that starts a counter is not counted, the one that stops it is | one of the two has to be, and `retired` moves behind the instruction |
| `IMSR` shows the first condition that keeps an interrupt, not all | tables 3.8 and 3.9 are read as an order |

## What rests on the manuals alone

No RH850 is attached, so every rule here is a reading of Renesas'
documents, and a misreading this code and its tests share is invisible
to every check. Three documents are in the tree: the U2B hardware
manual R01UH0923EJ0130, the G4MH software manual R01US0209EJ0220 (the
only one for instructions -- `rh850g4mh-users-manual-software.pdf` is
the same file), and the virtualization manuals R01UH0865EJ0140 and
R01US0432EJ0110, which restate the CPU system with a hypervisor added.
CC-RH checks encodings, not semantics. Where two documents could be
held against each other:

| reading | U2B | virtualization manual | held |
|---|---|---|---|
| MEI, every row this frontend implements | table 3.38 | table 3.47, identical | as both say |
| FPE and FXE are EI level | table 3.103 | table 4.5 | fixed to agree |
| MS for a doubleword at a word boundary | "a misaligned access" | table 5.6 note 5 names LD.DW/ST.DW | fixed to agree |
| `MCR.OV`: a span *crossing* `0000 0000H` or `7FFF FFFFH`, not one including either | register table says "includes", its results table "crosses" | the same split: "includes" in the register, "It crosses" in table 5.7 | crosses, as both results tables |
| a read-modify-write refused for read and write sets both bits | notes 1 and 2 of table 3.115 | notes 1 and 2 of table 5.6, identical | both bits: a reading neither settles |
| system register permissions | table 3.9 and its groups | table 3.1, identical | as both say |
| SYSCALL's and an interrupt's table read as supervisor | table 3.76 note 2 | -- | and the software manual's SYSCALL caution 2 |
| FP results on NaNs, subnormals and flushing | 3.2.6.1 for the FPU, 3.2.6.2 for the FXU, in the same words | -- | one implementation, `g4mh_fp.c` |

Where the FP rules are silent `g4mh_fp.c` chose, and says so: an
operand NaN is decided before an operand subnormal (so a signalling NaN
beside a subnormal is V, not E), FNMAF and FNMSF flush the fused result
before negating it as their pseudocode reads, RSQRTF rounds twice, and
an FXE rewrites FXXC whole. What only an RH850 can settle stays open: the
reading in the fifth row,
DISPOSE's order (r31 first, PREPARE's inverse, which its page does not
spell out), LD.DW's odd register in MEI, `SVLOCK` binding `LDM.MP`, and
what the core does with the encodings the manual calls reserved.
