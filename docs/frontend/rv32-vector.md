# RV32: the vector unit

`src/frontend/rv32/rv_vec.c`, VLEN 128 (Zvl128b), in five steps that a
build chooses between, each an extension a guest can be told about:

| options, each with those above it | the unit | in the ISA string |
|---|---|---|
| `-DRV32_EXT_ZVE32X=ON` | integers to 32 bits | `zve32x` |
| `-DRV32_EXT_ZVE32F=ON` (needs F) | single precision | `zve32f` |
| `-DRV32_EXT_ZVE64X=ON` (with Zve32f or without) | integers to 64 bits | `zve64x`, `zve64f` |
| `-DRV32_EXT_ZVE64D=ON` (needs D) | double precision | `zve64d` |
| `-DRV32_EXT_V=ON` | what V alone has: `vmulh*` and `vsmul` at SEW 64 | `v`, and `misa.V` |

**Off by default**: 512 bytes of registers a hart, and its code in every
board's firmware, where the N6 has a few hundred bytes to spare.

## The target, and the order

V on RV32 needs ELEN 64 and floating point. The embedded subsets were the
way there:

1. **Zve32x** -- integer, ELEN 32, VLEN 128 (Zvl128b). *Done.*
2. **Zve32f** -- single-precision FP on top, through the scalar unit's
   SoftFloat as F's are. *Done* (below): `-DRV32_EXT_ZVE32F=ON`, with
   Zve32x and F, named `zve32f_zve32x_zvl128b`.
3. **Zve64x, Zve64f, Zve64d** -- 64-bit elements. *Done*
   ([below](#64-bit-elements)): `-DRV32_EXT_ZVE64X=ON`,
   `-DRV32_EXT_ZVE64D=ON`.
4. **V**, and the `misa` bit. *Done*: `-DRV32_EXT_V=ON`. The UDB and Sail
   configurations of the architecture tests do not name it: the pinned
   suite has no vector directory to run.

VLEN is 128 on every platform: 512 bytes of registers a hart, which the
boards can afford, and what Spike calls `zvl128b`.

## What is in

| | |
|---|---|
| state | 32 registers of 16 bytes, adjacent; `vl`, `vtype` (top bit vill), `vstart`, `vxrm`, `vxsat`; `mstatus.VS`, with SD summarising it beside FS, VS Initial at reset as FS is |
| CSRs | `vstart`, `vxsat`, `vxrm`, `vcsr`, `vl`, `vtype`, `vlenb`: every one refused while VS is Off |
| configuration | `vsetvli`, `vsetivli`, `vsetvl`: the three AVL rules; vill with vl 0 for SEW past ELEN, LMUL 1/16, a fractional LMUL too small for SEW (mf8 holds nothing at ELEN 32, and SEW 8 at 64) and reserved bits; and for rs1 and rd both x0 with a new VLMAX, which the specification reserves and Spike sets vill for |
| loads and stores | unit-stride, strided, indexed (ordered and unordered), mask (`vlm`, `vsm`), whole-register, fault-only-first, and the segment form of each but mask and whole-register; EEW 8, 16, 32, and at ELEN 64 data of 64, but no index: on RV32 an address has 32 bits, and Spike refuses it; masked |
| integer | `vadd`, `vsub`, `vrsub`, `vand`, `vor`, `vxor`, `vsll`, `vsrl`, `vsra`, `vminu`, `vmin`, `vmaxu`, `vmax`; the eight compares into masks; `vmerge`, `vmv.v.*`; `vadc`, `vmadc`, `vsbc`, `vmsbc`; `vmul`, `vmulh`, `vmulhu`, `vmulhsu`, `vdiv`, `vdivu`, `vrem`, `vremu` (the scalar rules for zero and overflow); `vmacc`, `vnmsac`, `vmadd`, `vnmsub`; `vzext` and `vsext` (vf2, vf4; vf8 at ELEN 64) |
| widening and narrowing | `vwaddu` ... `vwsub.w`, `vwmulu`, `vwmulsu`, `vwmul`, `vwmaccu`, `vwmacc`, `vwmaccus`, `vwmaccsu`; `vnsrl`, `vnsra` -- SEW 8 and 16, and at ELEN 64 32, where 2 * SEW fits ELEN |
| fixed point | `vsaddu`, `vsadd`, `vssubu`, `vssub`, `vaaddu`, `vaadd`, `vasubu`, `vasub`, `vsmul`, `vssrl`, `vssra`, `vnclipu`, `vnclip`: the four `vxrm` modes, `vxsat` sticky |
| permutation | `vslideup`, `vslidedown`, `vslide1up`, `vslide1down`, `vrgather`, `vrgatherei16`, `vcompress`, `vmv1r` / `2r` / `4r` / `8r` |
| masks and moves | the eight mask-logical operations, `vcpop`, `vfirst`, `vmsbf`, `vmsif`, `vmsof`, `viota`, `vid`, `vmv.x.s`, `vmv.s.x` |
| reductions | the eight single-width integer ones, `vwredsumu`, `vwredsum` |

Elements run from `vstart` to `vl`; tail and masked-off elements are left
undisturbed, which the agnostic policies also permit.

### Zve32f: single precision

`-DRV32_EXT_ZVE32F=ON` (it needs `RV32_EXT_ZVE32X` and `RV32_EXT_F`) adds
OPFVV and OPFVF: `vfadd`, `vfsub`, `vfrsub`, `vfmul`, `vfdiv`, `vfrdiv`,
`vfsqrt`, `vfmin`, `vfmax`, the three sign injections, the eight fused
multiply-adds, the six compares into masks, `vfclass`, `vfmerge`,
`vfmv.v.f`, `vfmv.f.s`, `vfmv.s.f`, `vfslide1up`, `vfslide1down`,
`vfredusum`, `vfredosum`, `vfredmin`, `vfredmax`, `vfrec7`, `vfrsqrt7`,
and the conversions Zve32f has: the six single-width `vfcvt`, and at SEW
16 `vfwcvt.f.x[u].v` (int16 to single) and `vfncvt.x[u].f.w` and its rtz
forms (single to int16, saturating as Spike's `f32_to_i16` does). The
rest -- half precision, every widening FP operation, anything with a
64-bit element -- is refused, as it is outside Zve32f.

Each element goes through `rv_vf32` in `rv_fpu.c`, which calls the
functions the scalar instructions call (`f_fma32`, `f_minmax32`,
`f_cmp32`, `f_to_int`): one set of NaN, flag and rounding rules. Writing
it found a scalar defect -- `fmadd` of 0 * inf + qNaN left NV clear
(`probes/fmanv.S`) -- and the refactor another: `fle.s` with a reserved
funct3 was refused only when no operand was a NaN.

Spike's choices, which the probes compare: **FS off or an invalid frm
refuses every vector FP instruction**, `vfmv.f.s` and `vfmv.s.f` too,
though they round nothing; fflags accrue as the scalar ones do, FS going
Dirty when they change; `vfredusum` adds in element order, as
`vfredosum`. The 7-bit estimates' tables are the specification's, entry
j the estimate at its bucket's midpoint rounded to nearest
(`test_vfp_estimate_tables` regenerates both); `probes/vec-fp.S` asks
Spike about every operation on 32 pairs of special values under each
rounding mode, and `probes/vec-fp2.S` about every table entry, at
several exponents, with subnormal inputs and results and the overflow
of a tiny input's reciprocal under each mode. Both pass on both
backends. On the F746, `tests/guest/vecfp.c` -- the same C on an M7,
whose comparisons a flush-to-zero FPU would get wrong for subnormals --
prints the host's checksum interpreted and under the JIT.

Under the JIT the arithmetic is translated -- add, subtract, multiply,
divide, square root and the eight fused multiply-adds (`EMU_IR_VFOP`,
[below](#single-precision-under-the-jit)); min and max, the compares,
the conversions, the FP reductions, `vfmv` and the estimates are the
vector helper's call.

**Where the specification lets an implementation choose, this one
chooses as Spike does**, which is what the probes compare against:

- **arithmetic from a nonzero `vstart` is refused** (illegal
  instruction), `vmv.x.s` and `vcpop` included. Only an access can be
  stopped part way, so only an access resumes, from the element or the
  segment that faulted;
- **every vector instruction that runs marks VS Dirty** -- a store and
  a scalar result too -- because each writes `vstart`;
- **a segment stopped by a fault keeps the fields before the one that
  faulted**, in that segment, and fault-only-first shortens `vl` at a
  fault in any field past segment 0;
- the register-group overlaps the specification reserves are refused
  as Spike's `require_noover` and `is_overlapped_widen` refuse them:
  a widening destination may hold a narrower source only as its
  highest-numbered part, of a whole register or more, a narrowing
  destination may be the lowest register of its wider source, a mask
  the first register of the group it is computed from, and `viota`'s
  destination may not hold its source at all.

### 64-bit elements

**The rules are written once.** `rv_vec_el.inc` is OP-V's arithmetic on
elements of up to `VE_BITS` bits, and `rv_vec.c` includes it with 32 and,
where ELEN is 64, again with 64: which forms there are, which groups may
meet and what a masked element keeps are the same text, and an 8-, 16- or
32-bit element is still worked in one register of a 32-bit host. A scalar
of `.vx` is sign-extended to 64 bits. Doubles go through `rv_vf64`, which
calls the scalar D instructions' functions as `rv_vf32` calls F's.

What Spike decides, and this follows: `vmulh`, `vmulhu`, `vmulhsu` and
`vsmul` at SEW 64 are V's alone; an index of 64 bits is refused on RV32;
the conversions between singles and 64-bit integers need Zve64f, and
whatever has a double in it Zve64d. One answer is not Spike's: a
`vfredusum` or `vfwredusum` with no element active returns its scalar as it is, where
Spike makes a NaN of it canonical, and the specification permits either.

`tests/guest/vecall.c` runs every encoding of OP-V and of the vector
accesses there is and prints a checksum a line: 1,018 lines, the same as
Spike's on both backends, and under the JIT on the F746 and on the N6 the
same as the host's (V, `-DVECALL_CASES=4 -DVECALL_REPS=10`, 80.8 M
instructions in 106 s and in 53, 2026-12-30).
`probes/vec-e64-fault.S` and `probes/vec-fp-e64.S` ask Spike the rest, and
`scripts/fuzz.sh SECS rv32-v` holds one backend to the other.

Under the JIT an instruction at SEW 64 is a call of `rv_hart_vec`, but for
what is the same done to its words: a unit-stride or whole-register access
of doublewords is `EMU_IR_VMEM` of twice as many words, and unmasked
`vand`, `vor`, `vxor` and `vmv.v` with a vector, or with an immediate of 0
or -1, `EMU_IR_VOP` at 32 bits (`rv_ir_vec64`). The 18 loops of
`tests/guest/vloops64.h`, 100 rounds, in millions of host instructions
(callgrind, x86-64), before that, with it, and built without vectors:

| loop | all by the helper | now | scalar |
|---|---|---|---|
| `addl` | 43.2 | 19.2 | 13.4 |
| `dotl` | 24.4 | 24.1 | 11.4 |
| `clampl` | 49.2 | 32.9 | 12.4 |
| `addd` | 48.0 | 24.0 | 65.7 |
| `axpyd` | 61.4 | 37.2 | 78.3 |
| `sumd` | 66.0 | 66.0 | 65.9 |
| `dtoi` | 44.0 | 35.8 | 47.0 |

Two elements a register do not pay for a call: a loop of 64-bit integers is
still 1.4 to 2.9 times slower with vectors than without, and one of doubles,
which a scalar core here computes by SoftFloat too, up to 2.9 times faster
(`maxd`). On the F746 under the JIT, 400 rounds, in ms:

| loop | with vectors | without | | loop | with vectors | without |
|---|---|---|---|---|---|---|
| `addl` | 262 | 126 | | `addd` | 597 | 1,478 |
| `scalel` | 532 | 153 | | `axpyd` | 1,152 | 2,007 |
| `suml` | 481 | 71 | | `fmad` | 640 | 1,130 |
| `dotl` | 551 | 85 | | `divd` | 699 | 1,580 |
| `q31` | 916 | 94 | | `sumd` | 1,507 | 1,502 |
| `maxl` | 307 | 73 | | `dotd` | 703 | 1,420 |
| `clampl` | 815 | 105 | | `maxd` | 460 | 1,236 |
| `countl` | 312 | 93 | | `ftod` | 2,145 | 1,685 |
| `itod` | 934 | 1,104 | | `dtoi` | 1,003 | 1,210 |

All of them take 14.0 s against 15.2: the doubles pay for the integers, which
are 2 to 10 times slower than the scalar loop. A guest whose 64-bit integers
matter is better compiled for Zve32f, whose vectors do not hold them.

**What the wider elements cost those who do not have them**: Zve32f's
firmware is 364 bytes smaller than at 0f78e1a4, its 39 loops 32.64 to 32.52
host cycles an instruction under the JIT, 247.83 to 250.79 interpreted (40
rounds). V's firmware is 20 KB larger than Zve32f's.

## The two backends

**One implementation, `rv_hart_vec`, for both.** The interpreter calls
it for OP-V and for the vector widths (0, 5, 6, 7) of LOAD-FP and
STORE-FP, before anything asks about FS -- the vector unit is gated by
VS. The translator emits a call to it for every vector instruction
(`rv_ir_vec_helper`, through EMU_IR_HELPER_TRAP), ahead of the FP
group's FS gate. It used to decline OP-V, which ended the block at each
vector instruction: a vector loop was a block per instruction, and
vecbench interpreted 67,390 instructions and entered 54,386 blocks under
the JIT. With the helper it interprets 6 and enters 4,307, and runs in
9.3% fewer host instructions (248.5M to 225.4M, callgrind). Nothing a
block is specialised on is vector state: vtype, vl and vstart are read
by the helper at run time.

**Accesses that only touch plain RAM are copied** (`vmem_direct`):
unit-stride, strided, segment, mask and whole-register accesses whose
bytes all lie in one RAM region, with no PMP, no translation and no
trigger armed -- where nothing can refuse an element, so the semantics
left are which bytes move. One `memcpy` where the elements are
contiguous and all active, an element at a time where not. An indexed
access asks once too, its extent a pass over the active indices
(`vmem_indexed`). Anything else -- PMP on, a range past RAM's end -- goes an
element at a time through `rv_hart_load` and `rv_hart_store`, which say
what refused and where. A store breaks an LR reservation on any word of
its range. **Elements are one host load each** on a little-endian host,
which every host here is, where they were a byte loop. Together, on
vecbench: interpreted 278.5M host instructions to 122.9M, under the JIT
225.4M to 69.7M -- 3.6x fewer than the JIT that declined.

**The arithmetic is lowered with the host's SIMD** where the block
knows vtype: after a `vsetvli` or `vsetivli` it lowered itself, which
puts vl, vtype and a zero vstart in the hart and vl in rd as IR
operations (`rv_ir_vset`; vl = AVL less `(AVL - VLMAX) & -(AVL >
VLMAX)`, RISC-V having no select). From there to the block's end
nothing can change vtype -- it has no CSR write, a CSR write ends the
block, and the helper's `vsetvl` makes the block forget it -- and
vstart stays 0. Unmasked `vadd`, `vsub`, `vrsub`, `vand`, `vor`,
`vxor`, `vminu`, `vmin`, `vmaxu`, `vmax`, `vmul`, `vsll`, `vsrl`,
`vsra`, `vmv.v`, `vmacc`, `vnmsac`, `vmadd`, `vnmsub`, `vaaddu` and
`vaadd`, and the widening `vwmaccu`, `vwmacc`,
`vwmaccsu`, `vwmaccus` -- at LMUL 1 to 4, vd's group disjoint from the
sources -- and the narrowing `vnsrl`, `vnsra`, `vnclipu` and
`vnclip`, by one count (.wx, .wi), vd disjoint from vs2's
group or at its start, become `EMU_IR_VOP` when the backend says it
lowers that form (`emu_ir_can_lower`), and VS is marked Dirty at the
block's first; the rest stays the helper. vxrm is in the block's
context (bits 42:41), as frm is: the averages' and clips' rounding is
resolved at translation -- the mode goes in the operation's imm
(`EMU_IR_VOP_RM`), every mode on both hosts -- and a vxrm write is a CSR
write, which ends the block. rnu alone was lowered until
`tests/guest/vecround.c`: every average and clip under each mode on
ties, one checksum interpreted, translated, and on the F746. VS off is in the block's context
(`rv_jit_ctx_key` bit 40), as FS off is, because the inline vsetvli has
no test of its own. The x86-64 lowering is SSE2 and SSE4.1
([backend/x86_64.md](../backend/x86_64.md#the-guests-vector-registers-sse2-and-sse41));
Thumb-2's is the DSP extension's SIMD within a register
([backend/thumb2.md](../backend/thumb2.md#the-guests-vector-registers-the-dsp-extension)).

**Masked, the single-width forms are inline too** (`EMU_IR_VOPM`): each
element's bit in v0, read from the register as the operation runs,
keeps vd's old element where it is clear -- mask undisturbed, which
`ma` permits -- and `vmerge.vvm`, `.vxm` and `.vim` are its merge, the
source where the bit is set and vs2 where not. A masked operation
whose vd is v0 is reserved, and declined. The widening and narrowing
forms are masked too, the bit by vd's element (twice the width for a
widening one), and a masked-off clip element cannot set vxsat.
`tests/guest/vecmask.c` runs them all under masks of both values in
every byte: one checksum interpreted, translated, and on the F746.
Which forms a host lowers differed when this was written: Thumb-2 had
no 8-bit widening, no narrowing to bytes and no unsigned clip, and has
all three now ([backend/thumb2.md](../backend/thumb2.md#from-bytes-and-to-bytes)),
masked as well. vecbench has no masked operation, and
on the F746 its figure moved only with the layout: 27.85 with the same
translated code, 28.02 and 27.67 with the code moved 1 KB and 2.8 KB.

**The compares into masks are inline too** (`EMU_IR_VCMP`, since
2026-12-12): `vmseq`, `vmsne`, `vmsltu`, `vmslt`, `vmsleu`, `vmsle`,
`vmsgtu` and `vmsgt`, each in the forms it has, plain and under v0.
Bit i of vd for each active element below vl, the rest of vd kept --
a mask's tail is agnostic, and undisturbed is what Spike and the
interpreter leave. vd may be v0 under its own mask, or the first
register of either source's group: RISC-V lets a mask be written over
the lowest-numbered part of a wider source, which is what lets a
lowering write vd a word at a time once that word's elements are read.
Any other overlap -- vd inside a group past its first register -- is
reserved, and the helper's illegal instruction (`rv_ir_vcmp`). Until then a masked operation in
compiled code followed a helper call almost always: v0 comes from a
compare. `tests/guest/veccmp.c` runs every form at e8 (mf2 to m8),
e16 and e32, vd at v24, at v0, at vs2 and at vs1: one checksum a group, interpreted, translated, and on both
boards. vecbench's `absdiff` kernel (`-DVECBENCH_ONLY=0x200`, outside
the default) -- two `vmslt.vx` into v0, a masked `vrsub` and a
`vmerge` at e16 -- is 163.71 to 44.70 host cycles a guest instruction
on the F746, and 235.18 to 26.78 on the N6, where the masked
operations and the compares are Helium's
([backend/thumb2.md](../backend/thumb2.md#helium-mve-on-the-n6)).

**And what is done with a mask** (2026-12-23): `vmand` and the other
seven logicals (`EMU_IR_VMLOG`), `vcpop.m` and `vfirst.m`
(`EMU_IR_VMSCAN`, which answers in an x register), `vid.v`
(`EMU_IR_VOP`'s V_ID), `viota.m` (`EMU_IR_VIOTA`), and the
single-precision compares `vmfeq` to `vmfge` (`EMU_IR_VFCMP`), each
under v0 where the instruction may be. `rv_ir_vmask` names them one by
one; `vmsbf`, `vmsif`, `vmsof` and the scalar moves of the same opcode
came with [the rest a compiler emits](#what-a-compiler-emits). A float compare raises invalid for a signalling NaN
and, but for `vmfeq` and `vmfne`, a quiet one -- from an active element
alone. `tests/guest/vecmaskop.c` runs them all, at vl 0, 1 and either
side of a register's and the group's end, with one bit walked through
each end of each word: a random mask has its first bit in its first
word, always. On the F746 a loop that finds and numbers the fields in a
line is 146.61 to 29.43 host cycles a guest instruction, and one that
clamps floats by compares 232.32 to 88.93
([backend/thumb2.md](../backend/thumb2.md#what-is-done-with-a-mask-and-the-compares-of-floats)).

**Three reserved overlaps ran** until the same day: every compare,
integer or float, with its mask inside a source group past the first
register, and `viota.m` with vs2 inside vd's group. The interpreter
computed them, element by element over a source it was writing, and this
file said both that and that reserved overlaps are refused. A mutant of
the translator's own check is what found it: with the check gone,
nothing changed. Spike refuses them (`VI_CHECK_MSS`,
`require_noover`), and so does `rv_vec.c` now (`overlaps_mask`), held by
`probes/vec-overlap.S` and `vec-fp-overlap.S`.

**Reductions and strided accesses are inline too.** The eight
single-width reductions and the two widening sums, masked or not, become
`EMU_IR_VRED` wherever the block knows vtype: vd's element 0 from vs1's
and every active element of vs2's group, vd any register -- v0 under a
mask included, which a reduction may write -- and nothing written when
vl is 0. A widening sum from e32 (its 64 bits are past ELEN) and a
misaligned vs2 stay the helper's illegal instruction. Unmasked strided
loads and stores of one field become `EMU_IR_VMEMS`: inline when the
stride is under 2^24 either way and the first and last elements lie in
the RAM window -- every element between lies on the line between them
-- and the helper otherwise, which rebuilds the instruction from the
op's imm (vd, rs1, rs2), so a fault is rv_hart_vec's. vecbench under the
JIT on the host: 12.9M to 11.9M host instructions, the vector helper
1.26M to 0.14M of them; on the F746 27.85 to 25.44, the checksum the
host's.

**On the F746**, vecbench, host cycles a guest instruction, the checksum
the host's in every row:

| | interpreted | JIT |
|---|---|---|
| 03044e9: vector instructions declined, a byte loop an element | 424.22 | 441.55 |
| 0b2d2d1: the helper under the JIT, plain-RAM accesses copied | 226.46 | 141.01 |
| the arithmetic lowered with the DSP extension | | 134.22 |
| unit-stride loads and stores inline (`EMU_IR_VMEM`) | | 74.29 |
| the averaging adds under rnu, the multiply-adds | | 48.21 |
| the widening multiply-adds | | 37.68 |
| the narrowing shifts and clip | | 27.54 |
| masked operations (vecbench has none); 27.67 to 28.02 at three layouts | | 27.85 |
| reductions and strided accesses (`EMU_IR_VRED`, `EMU_IR_VMEMS`); the same at two layouts | | 25.44 |
| a short last trip inline: 62,728 bytes translated against 56,104, every access carrying it | | 25.57 |
| the short trip a `memcpy` call instead of an element loop: 61,264 bytes, the same at two layouts | | 24.98 |

**From and to bytes**, the last of the widening and narrowing forms,
since 2026-12-06 on both boards ([backend/thumb2.md](../backend/thumb2.md#from-bytes-and-to-bytes)):
vecbench's `blend` kernel (`-DVECBENCH_ONLY=0x100`, outside the
default, which these rows measure), two `vwmaccu.vx` from bytes and a
`vnclipu.wi` back, 664.18 to 57.28 host cycles a guest instruction on
the F746 and 308.17 to 31.14 on the N6, where the clip had been the
helper's.

**Unit-stride loads and stores are inline too** (`rv_ir_vmem`): an
access of one field, in a block that knows vtype and has the
RAM window, becomes `EMU_IR_VMEM`. Where vl's bytes fill the group --
VLMAX elements of EEW, 2 to 128 bytes -- and the whole group lies in
the window, the backend copies it between RAM and the registers; where
vl is short of the group but not 0 -- the last trip of a strip-mined
loop -- and its bytes lie in the window, it calls `memcpy` for vl's
bytes; anything else -- vl 0, an address
outside, a store while an LR reservation is outstanding -- calls the
vector helper, which faults as the interpreter does. Under a mask every
length is a call, of a loop over the active elements
(`emu_ir_vmem_masked`). A build that traps misaligned elements keeps
the helper. vecbench
under the JIT on the host: 59.0M host instructions to 39.6M.

vecbench under the JIT, one binary, callgrind: the helper alone
(`EMU_HOST_SIMD=0`) 67.6M host instructions, SSE2 64.6M, SSE4.1 59.0M,
the same checksum each; 39.6M with the accesses inline (below), 22.2M
with the averages and the multiply-adds, 17.7M with the widening
multiply-adds, 12.9M with the narrowing clip. A clip that saturates an
active element sets vxsat through the target's saturation word
(`emu_ir_target_t::vsat_offset`). What was left by a profile on the
F746 (`-DVECBENCH_ROUNDS=800 -DEMU_PC_PROFILE=8000`) after the widening
step was the clip, first; then the reductions and the strided load,
both lowered since.

**Whole-register accesses are inline too** -- `vl<n>re<eew>.v` and
`vs<n>r.v`, which a compiler spills and reloads through. They move a
fixed group whatever vtype and vl are, so they need no vset in the
block, but they do need vstart 0, which a block cannot assume at its
start: it can begin at an access resumed after a fault. So the block
tracks it (`g_vstart0`): known after an inline vset or any vector helper
that returned. `vec-ramend.S`'s `s8` resumes a whole-register load at
vstart 2, and an inline copy that took vstart for 0 fails it.

**On code a compiler wrote** (`coremark-v`: CoreMark with
`-march=..._zve32x`, 56 vector instructions -- 16-bit unit-stride loads
and stores, whole-register spills, `vmv.v.x`, `vadd`, `vmul.vx`, `vid`)
the CRCs are the scalar build's, 0x72be at 2 iterations and 0xd340 at
120, on both backends on the host and on the F746, and
`guest-coremark-v-both` holds the two backends to one output. At 120
iterations on the F746 it was 0.25% more cycles than the scalar build
interpreted and 4.3% under the JIT. That was put down to the inline
vsetvli and tail masks, from a host profile at 2 iterations in which
the vector helper was 4,654 host instructions -- start-up, not the
loops. At 60 iterations the helper was 3.0M of 175.2M, the whole of the
gap to scalar's 172.3M, and a histogram of what it was called for named
two things: the last trip of each row's loop, a `vle16`/`vse16` with vl
short of the group (8,642 calls), and a whole-register load at a
block's start, where vstart is not known (960). The first is inline now
(above); for the second the translator passes vl as the group's count
where vstart is 0 at run time and 0 where it is not, which only the
helper takes (`vec-ramend.S`'s `s8`, a resumed load, fails without it).
Host instructions under the JIT 175.2M to 172.5M, against scalar's
172.3M with 0.8% more guest instructions; on the F746, ratio times
retired, 316.8M cycles against scalar's 317.7M, 0.3% fewer -- from 4.3%
more -- the same at two layouts. The inline vsetvli was left as it is:
the vector code has 0.3% left to give.

### Single precision under the JIT

**`EMU_IR_VFOP`**: OPFVV and OPFVF's add, subtract (each way round),
multiply, divide (each way round), square root and the eight fused
multiply-adds, masked or not, where the block knows vtype, SEW is 32,
FS is on and frm is valid -- all four in the block's context, so they
hold whenever it runs. The element is the target's `vfop`, which for
RV32 is `rv_vf32`, the helper's own arithmetic: the IR interpreter and
EMU_JIT_DIFF use it as the reference, and so does a backend for what
it has no instructions for (`emu_ir_vfop_call`).

- **x86-64**: packed singles in SSE under round-to-nearest, a register
  of the group at a time; lanes past vl or masked off are made 1.0 in
  each source, so they raise nothing, and a NaN lane the canonical NaN
  (`CMPUNORDPS`). The fused forms and every other mode go to
  `emu_ir_vfop_call`, a call per instruction: a fused multiply-add from
  SSE alone rounds twice, and FMA3 -- one rounding -- is absent on this
  project's x86 host (an Ivy Bridge), where a lowering of it could not
  be run.
- **Thumb-2**: an element loop in VFP under the block's FPSCR -- round
  to nearest, default NaN, which is RISC-V's canonical one -- all
  fifteen operations, the fused ones by `VFMA`, `VFMS`, `VFNMA` and
  `VFNMS` as the scalar FMA picks them; another mode is the helper's.
  An inactive element is skipped, so it raises nothing. VFP detects
  tininess before rounding, so UF is computed instead, as for the
  scalar operations ([backend/thumb2.md](../backend/thumb2.md#underflow-as-risc-v-raises-it)):
  `fpedge-v`'s `vfmul.vv` and `vfmacc.vv` on a product just below
  2^-126 raise NX alone on the F746 under the JIT, as interpreted and
  on the host. It costs vfbench 5.0% (34.45 to 36.16): the check is in
  the element loop.

`tests/guest/vfbench.c` -- saxpy, a dot product, arithmetic, a
normalisation by square root and divide, a clamp, Horner's rule by
`vfmadd`, the conversions -- under the JIT: on the host, callgrind,
39.06M host instructions with the helper, 24.98M lowered in SSE, 24.66M
with the fused forms through `emu_ir_vfop_call` (whose own loop is 7%
of it: SoftFloat's fused multiply-add is the rest). On the F746, 160
rounds, host cycles a guest instruction, checksum `63a4f3b8` in every
row, the host's:

| | layout 0 | `EMU_LAYOUT_PAD=1588` |
|---|---|---|
| 0796713: the vector FP the helper's | 125.63 | 125.48 |
| `EMU_IR_VFOP` lowered in VFP | 33.26 | 33.22 |

`vecfp` -- every operation on special values under each mode -- prints
the host's checksum on the F746 under the JIT too.

**A block knows vtype from an inline `vsetvli` or `vsetivli`** before
the instruction; one that begins after them sent every vector
instruction to the helper until [the guard](#what-a-compiler-emits),
and its first still goes there. `fpedge-v` met it twice: a case run once, after the
code buffer had compacted, waited for the hot threshold and was
interpreted; and a case whose `vsetivli` followed a CSR write -- which
the translator declines -- was interpreted with it, the declined pc's
batch carrying on past the `vsetivli`, so the block that held the
operation began without it. Both printed RISC-V's flags on the board,
which read as a lowering without the deviation until the helper's calls
were counted.

**The guard was first measured and not kept** (2026-11-18): with it
written, the vector helper's calls under the JIT on coremark-v,
vecbench, vfbench, vecops, vecfp, vecmask, vecround and fpedge-v were
the same but for vecfp's 70 to 64, and host instructions rose by the
guard's cost. "Real code does not begin blocks there often enough", this
file said, of eight guests of which one is a compiler's. Of the 39 loops
GCC vectorised, three have their `vsetvli` outside the loop.

**On the N6, Helium** (MVE, the M55's 128-bit unit) lowers the unmasked
single-width operations and the whole-group copies 16 bytes an
instruction, where the F746's DSP extension does 4: vecbench under the
JIT 25.02 to 20.45 host cycles an instruction
([backend/thumb2.md](../backend/thumb2.md#helium-mve-on-the-n6)). Single
precision too since 2027-01-01, a register at a time where no subnormal is
in the way: vfbench 17.52 to 12.79
([backend/thumb2.md](../backend/thumb2.md#floats)).
`tests/guest/vecops.c` (`guest-vecops-both`) runs every operation it
covers -- and the reductions, masked operations and `vmerge`, and at
e8 and e16 under m1 and m2 the widening multiply-adds and narrowing
shifts and clips, vxsat folded after each case -- at every width, at
m1, m2 and m8 and vl's edges, under each vxrm, ten times a case so that
a board's JIT translates it; the host's checksum, `8257058f`, is the
N6's and the F746's under the JIT.

### What a compiler emits

Everything above was chosen from kernels written with intrinsics, which
hold the operations their author thought of. `tests/guest/vloops.c`
(2026-12-23) is 39 plain C loops -- pixels, samples, matrices, searches,
reversals, conversions -- that GCC vectorises itself at -O3, and under
the JIT they called the vector helper **46,284 times** for four rounds.
It was not what the list had next: `vrgather` and `vrgatherei16` for
whatever is reversed or permuted, `vmv.x.s` and `vmv.s.x` around every
reduction, `vsext` and `vzext`, `vwadd.wv`, `vmv<n>r.v`, `vfredosum`,
`vfmin`, the conversions. Lowering those left 23,576, nearly all of
them instructions already lowered: in loops whose `vsetvli` GCC had put
outside, on loads of half a register or less, and on the masked form of
something lowered plain.

- **A C function each** (`EMU_IR_VFN`, `emu_ir_vfn.c`), called with the
  register file, the operation's fields, the scalar and vl: the
  extensions, the widening and high-half arithmetic, the narrowing
  shifts where no instruction does it, slides, gathers, `vcompress`,
  `vmsbf` and its two siblings, `vmv<n>r.v`. It is the helper's work
  without the helper's decoding: which operation, width, group and
  overlap were settled when the block was translated. The IR's own
  reference, and both backends', so what holds it to the architecture is
  `vecgen` and Spike (below).
- **Inline**: element 0 in and out (`EMU_IR_VTOX`, `EMU_IR_XTOV`), the
  single-precision minimum, maximum, sign operations and conversions
  (`EMU_IR_VFOP`'s MIN to FROM_U) and reductions (`EMU_IR_VFRED`) --
  a call on x86-64, VFP on Thumb-2.
- **Fractional groups and masks in `EMU_IR_VMEM`.**
- **A guard for vtype** (`rv_ir_vec_guess`), where the block does not
  know it: vtype still what it was at translation and vstart 0, or the
  block leaves at that instruction. Never at the block's first: left at
  its own start, a block would be entered there again for ever. Where
  the instruction cannot be lowered even so, the guard is taken back
  with it. *This was measured and not kept on 2026-11-18*, when no guest
  here began a block after its `vsetvli` and the guard was all cost;
  `deint`, `mat4` and `rev32` do.

What was left was 1,580 calls: `vfncvt.rtz.x.f.w` (532), segment loads and
stores (508), `vluxei16` (276), an instruction first in its block (116),
`vlm.v` (96), a `vmv.v.i` (48). The first three went on 2026-12-28:

- **`vfncvt.rtz.x.f.w` and `xu` to sixteen bits** are `EMU_IR_VFOP`'s `TO_I16`
  and `TO_U16`, whose destination is half of its source's group.
- **A segment or an indexed access, unmasked, is decoded once**
  (`rv_ir_vplain`): what the decoder would find, and might refuse, is found at
  translation, and the block calls `rv_hart_vec_plain` with a word that says
  the shape. It asks once whether the whole access lies in plain RAM and
  moves the elements by a loop of their width; if not, the helper does it an
  element at a time and says what refused.
- **`csrr rd, vlenb`**, which GCC writes in front of some loops, is a constant
  and no longer ends the block.

And the permutations and the widening from bytes, which were C functions
called for a register's worth of work, are instructions on Thumb-2 where vl is
the whole group ([backend/thumb2.md](../backend/thumb2.md#a-whole-group-in-line-the-rest-at-the-blocks-end)).

**Also the helper's, on every backend, and
in none of these loops**: `vdiv` and `vrem`, `vadc` and `vmadc`, the
saturating adds, `vsmul`, `vfwcvt`, `vfclass` and the estimates, `vsm.v`, the
fault-only-first loads. Nor is a group of m4 or m8 walked by a loop on Thumb-2,
which matters only under a 32 KB buffer (vecbench 15.25 host cycles an
instruction at 64 KB, 39.41 at 16), and no firmware with the vector unit has
one. On the boards, 40 rounds, 4,104,354
instructions, every loop's checksum the scalar image's:

| | F746 | | N6 | |
|---|---|---|---|---|
| | cycles an instruction | the loops, ms | cycles an instruction | the loops, ms |
| 8fc5cce | 109.46 | 1,878 | 89.73 | 523 |
| now | **33.92** | **491** | **39.20** | **192** |
| the same source without the vector unit | 18.91 | 592 | 23.73 | 257 |

And since 2026-12-28, at 400 rounds (`-DVLOOPS_ROUNDS=400`;
`-DVLOOPS_ONLY=deint` builds one loop alone, for a profile), where less of the
time is the translator's:

| | F746 | | N6 | |
|---|---|---|---|---|
| | cycles an instruction | the loops, ms | cycles an instruction | the loops, ms |
| e9b033c | 38.03 | 4,995 | 43.36 | 2,040 |
| now | **32.59** | **4,261** | **35.88** | **1,674** |
| the same source without the vector unit | 18.71 | 5,840 | 22.57 | 2,523 |

`vfbench`, which nothing here was for, is 52.38 to 37.31 on the F746 and
57.02 to 42.48 on the N6; `vecbench` is the same on both (25.34 and
25.25, 26.32 and 26.17). So vector code is ahead of scalar in total for
the first time, by 17% and 25%, and by 27% and 34% now. Not everywhere: on
the F746 `deint` is 2.1 times the scalar loop, `fir8` 1.7, `bswap` 1.6, `gray`
and `palette` 1.5 -- a permutation is an instruction of the guest and a load
and a store of ours for each element, where the scalar loop is a few
translated instructions -- and `itof`, `ftoi`, `pcmtof`, `ftopcm`, `maxf` and
`fminmax` are 3.2 to 3.9 times faster than it.

### On the N6, by kernel

A PC profile cannot name the guest kernel translated code belongs to,
so `-DVECBENCH_ONLY=<mask>` runs vecbench's kernels one at a time. On
the N6 under the JIT, 400 rounds, host cycles less the 3.2M every run
pays (`-DVECBENCH_ONLY=0`): add with its scalar checksum loop 29.7M,
the narrowing clip 13.7M, avg 11.2M, dot (a widening multiply-add and
a reduction) 10.3M, max 8.3M, axpy 7.3M, the strided gather 4.1M, copy
3.4M -- 91.2M against the whole run's 94.4M. The PC profile
(`board-pc-profile.py --capture`, the N6 printing its samples after the
run) put 88% of the run in translated code, the dispatcher at 6% and
the vector helper at 0.06%. With the widening multiply-add and the
narrowing clip in MVE, dot is 8.3M and clip 10.7M, net; vecbench 18.72. vecbench takes any round count now: its lengths shrink with
the round modulo 64, where they ran negative past a third of N, so a
run of 400 rounds trapped on the host -- the checksum of up to 64
rounds is what it was.

**Built only where something emits them**: the IR's vector operations,
their reference and both lowerings are under `EMU_IR_VECTOR`, which CMake
sets on every host build and on a board only with the vector unit.
Without it the N6's image was 384 bytes past its ROM.

`fuzz-rv32-jit` built with the unit (`scripts/fuzz.sh SECS rv32-vec`)
compares the vector registers and CSRs; its first four minutes found an
OPFVV instruction lowered as `vadd.vx` (above, in
[fuzzing.md](../fuzzing.md#what-it-found)), and ten more minutes, 242,141
programs compared, nothing. Its seeds find three mutants in seconds:
the SSE tail mask a byte late, vl left unclamped to VLMAX, a `.vi`
immediate taken unsigned (`scripts/fuzz-mutant.sh`).

## How it is checked

No arch-test suite at the current pin has a vector directory, so seven
probes, three more of the floating point (`vec-fp`, `vec-fp2`,
`vec-fp-overlap`) and two of 64-bit elements (`vec-e64-fault`,
`vec-fp-e64`), each against Spike with the unit the build has, interpreted
and under the JIT. Each folds every result into a scalar register by a whole-register
store and scalar rotate-xor, so the check does not lean on what it
checks:

- `vec-int.S`: configuration, the accesses but segments, the
  single-width ALU, multiply, divide, masks, reductions, and a set of
  illegal encodings;
- `vec-int2.S`: carries, saturation and `vxsat`, averaging, `vsmul`,
  the scaling shifts and narrowing clips under each `vxrm`, widening,
  extension, slides (offsets past `vl` and of 2^32 - 1, in place,
  masked), gathers (indices past VLMAX), `vrgatherei16`, `vcompress`,
  whole-register moves at vl 0, the widening reductions, segment loads
  and stores of every kind, a load from a nonzero `vstart`, and 22
  illegal cases -- the reserved overlaps, `vadc` with vm 1, arithmetic
  from vstart 1, `vlm` with nf 1;
- `vec-fault.S`: a locked PMP entry makes a 16-byte hole, and loads and
  stores whose elements fall in it -- unit-stride, strided, indexed,
  masked with the first faulting element off, segments faulting at a
  first and at a second field -- report the cause, the address and the
  `vstart`, and restart from it with the base moved; fault-only-first
  shortens `vl` past element 0 and traps at it;
- `vec-ramend.S`: accesses at the end of RAM with no PMP, where the
  direct path is open: one that ends exactly at the end copies, one
  that runs past it faults at the first element outside, a store having
  written the ones before, a segment its first field;
- `vec-overlap.S`: which overlaps of a mask with a group are refused,
  the traps as a bit a case, and every register after each;
- `vec-vtype.S`: routines that never set vtype, each called until it is
  translated and then under everything its guard assumes -- another SEW,
  another LMUL, vill, a nonzero vstart, VS off and Initial -- and as it
  was first called again;
- `vec-config.S`: every vtype by `vsetvl`, `vsetvli` and `vsetivli`, the
  scalar results into x1 and into x0, and a mask in memory at 14 lengths.

**And everything there is to ask**: `tests/guest/vecall.c` walks OP-V by
funct3, funct6 and, where vs1 names the operation, vs1, and the accesses by
width, mode, fields and mew. Each of its 1,018 lines is an encoding's:
- 16 cases that run (64 of floating point) at each SEW and any LMUL, masked or not, whose
  operands are the corners of their type and, half the time, something to
  one another -- equal, the least integer beside -1, a zero beside an
  infinity, a wide element that clips to one past an end; in one of eight
  vstart is written first, and in one of eight VS and FS are Initial, and
  must be Dirty after if anything moved;
- and for every vtype 32 instructions with vl 0 and other registers, which
  run and do nothing or are refused: 237,000 are, each where Spike refuses
  it.

What a load or store does by its short ways -- the copy of a run of plain
RAM, and the call translated code makes for one -- is `test_rv_vec.c`'s:
60,000 random ones around the ends of RAMs, a ROM, a device and holes, each
made an element at a time too, and the registers, the memory, the trap,
`vstart`, the reservation and what the device was asked compared.
`test_lowered`, beside it, says which of the whole-register accesses and of the
instructions at SEW 64 stay in translated code and which go to the
helper: the answer is the same either way, and nothing else would tell. With
these every line of `rv_vec.c`, of `rv_vec_el.inc` and of what `rv_ir.c` does with
doublewords has been broken in turn; what lives gives the same answer.

**Two generated guests and Spike.** `tests/guest/vecgen.c` writes its own
instruction words: 97 operations, 69 of them integer, at every SEW and
LMUL, masked and not, with registers drawn so that groups meet in the
ways the specification permits and the ways it reserves -- 931 cases of
those are refused. A line an operation, the same interpreted, translated,
on the F746 and the N6, **and on Spike** (`same-as-spike.py`; ctest
`guest-vecgen-spike` and `-f-spike`, skipped without one), which is what
two backends calling one C function cannot say of themselves. The
vector helper is called for the 931 and no other. And
`vloops-check.py` holds the vector image of `vloops.c` to the scalar
image of the same source, a loop at a time.

ctest registers them only where the option is on, and the matrix's
`host-zve32x` row is where it is on.

The first runs found two defects of this unit's own: `vsetvl` kept vl
where Spike sets vill, for the case the specification reserves, and
`vzext`/`vsext` read their factor one place off, so vf2 copied its
source. **17 mutants of `rv_vec.c` are each found** by the probes
(`scripts/probe-mutant.sh`), in the register for their group: the first
stage's four (an arithmetic shift made logical, a signed minimum
reduction made unsigned, a masked load ignoring its mask, `vmerge`
choosing the other way), and this stage's thirteen -- `rne` and `rod`
rounding broken, the carry-in dropped, a widening multiply's signs
swapped, segment fields interleaved wrongly, fault-only-first keeping
`vl`, a fault leaving `vstart` 0, a gather bounded by vl instead of
VLMAX, `vcompress` writing in place, `vxsat` never set by `vnclip`,
`vslideup` writing below its offset, and the widening and narrowing
overlap exceptions each refused. Two survived on the first try: `vslideup` writing below
its offset, because every element it zeroed was already zero in the
probe's data -- each `vslideup` destination now starts at 0xF9 -- and an
overlap mutant that turned out equivalent, replaced by one that is not.
Five more hold the direct path: ignoring `vstart`, ignoring the mask,
a strided access taken as unit-stride, a segment's field from the
wrong register, the region check 8 bytes loose -- each found. Refusing
an access that ends exactly at the region's end is equivalent: the
per-element path gives the same answer, slower.

`test_lower_vfop` runs `EMU_IR_VFOP` lowered on x86-64 against a
reading element by element in the host's scalar SSE with MXCSR set to
the mode -- the fused forms rounded once by rounding to odd -- on
special values and random bits in active and inactive lanes alike, and
the interpreter's reference beside it for all fifteen operations, which
tests which operand is which. Five mutants are each found: inactive
lanes left as they are (a flag from a lane past vl), no NaN
canonicalisation, a reversed subtract not reversed, the mask ignored,
the reference writing masked lanes; reading the addend from the wrong
register was found only once the reference was run for the operations
x86-64 does not lower in SSE. fuzz-ir builds `EMU_IR_VFOP` blocks
against a reference in C floats (`f_vfop`), on the same FPU -- so it sees
how an operation is lowered, not how it rounds -- and on the F746 its
corpus through the Thumb-2 lowering (`scripts/ir-board.sh`, 14,457
inputs, none different) finds three mutants: the fused product's sign
inverted (131 inputs of 3,615), a reversed subtract (64) and the mask's
sense (167). What compares the rounding and the flags with RISC-V's is
`rv32-vec`, the interpreter's SoftFloat against the compiled code: three
minutes, 11,914 programs clean, and SSE's subtract made an add found at
input #39,144. `guest-vfbench-both` holds the two backends to one
checksum, `guest-fpedge-v` to RISC-V's flags at the underflow edge.

`guest-vecbench-both` runs `tests/guest/vecbench.c` -- integer vector
kernels written with the RVV intrinsics: add, multiply-add, a widening
dot product, a byte copy, rounding averages, a narrowing clip, a
max reduction, a strided gather -- on both backends and requires the
same output and count.
