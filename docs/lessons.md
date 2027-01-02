# Lessons, in full

Every lesson [CLAUDE.md](../CLAUDE.md) keeps as a rule of a line or two,
here at its full length: what happened, the numbers, the false starts,
and the instrument that finally told the truth. In the order they were
found, as they were written at the time -- so a figure here is as of
its entry, and the current one is in the document the entry names.
CLAUDE.md groups the rules by theme; search this file for the symbol a
rule names to find its story.

## In the order found


One entry per defect, in the order they were found. Reference material --
what is implemented, what the figures are, how a block is specialised --
lives in [docs/](Architecture.md); what is here is only what was
*learned the hard way*, with the number or symbol that proves it.

If you read nothing else, read these seven. Each has cost more than one
session, and every one of them recurred:

1. **A trap only reports if something catches it.** Unimplemented
   encodings raise an exception, which in a flat guest with no vector
   table lands on ordinary code twenty bytes further on and carries on
   silently. "Raises an exception rather than a silent wrong answer" is a
   claim about the *guest*, not the emulator.
2. **One weak test is worse than none.** Five of them, listed below,
   passed against the bug they covered.
3. **Identical counters mean the code never ran**, not that nothing
   regressed. A perfect null result is the loudest signal here.
4. **Every translate-time read of mutable hart state is a staleness bug
   until proven otherwise** -- and too coarse a flush is as wrong as too
   narrow, and quieter.
5. **Measure; do not reason.** Interpreter-in-SRAM, the register cache
   and the shifted-operand fusion were all built on sound arguments and
   all measured worse.
6. **A flag or invariant quoted in prose is not a tested thing.** Two
   documented build options named variables that did not exist;
   `scripts/check-doc-flags.sh` exists because of it. Four more existed
   and were read by nothing.
7. **A figure that is too good is the instrument, until a second clock
   agrees.** A board run reported the JIT 5x ahead of the interpreter
   while taking nearly twice as long by the wall clock.

- **Extensions sharing an opcode slot must be decoded in one place.** Zbb's
  `min`/`max` and Zbc's `clmul` share funct7 0x05; a separate `else if` later in
  the chain is unreachable and every `clmul` raised illegal-instruction.
- **Put the common case first in decode.** Zbb tests placed ahead of
  `SLLI`/`SRLI` made every shift pay an extra compare and cost more than Zbb
  saved.
- **In the JIT, what you decline costs more than what you translate badly.**
  Ending a block for an untranslatable instruction fragments hot code. Route it
  through a helper call instead — `jit_helper_alu` exists for exactly this.
- **NaN-boxing is a change to F, not an addition beside it.** Adding D
  widens the register file to 64 bits, and from that moment a
  single-precision value has to carry all-ones in its upper half or be
  read as the canonical NaN. Every F operation is affected, in both
  directions, and the failures do not point at the instruction that got
  it wrong: the *next* reader of the register sees a NaN, so
  `F-fsub.s` fails because something else wrote badly. Two live cases
  after the obvious ones were converted -- the fused multiply-adds
  wrote `h->f[rd]` raw, and `FMV.X.W` must move the low half **raw**
  rather than through the unboxing accessor, because moving bits is
  the whole instruction. Route every read and write through one pair
  of accessors; the compiler will not find the ones you miss.

  It also cost the JIT its two exceptions for a while. `FLW`/`FSW` and
  `FMV.X.W`/`FMV.W.X` were lowered natively through `EMU_IR_FGET`/
  `FPUT`, which move 32 bits and cannot box -- **93 of 378 tests**.
  They went to the helper with the rest of the FP work, which was the
  same conclusion as the entry below reached for the arithmetic, from
  the same evidence. They are lowered again now that `EMU_IR_FP_BOX`
  gives the IR a way to *say* which of them boxes; see the boxing entry
  two below, and note that the answer is not the same for all four.
- **There is one FP implementation, and both backends reach it.**
  SoftFloat is the FP unit -- not an option, and a missing checkout is a
  configure error rather than a fallback. Everything that rounds,
  classifies or reports a flag goes to `rv_hart_fp`, from the
  interpreter and from the JIT alike -- with one bounded exception, the
  IEEE-exact arithmetic, which is the entry after next and had to earn
  it.

  This replaced an arrangement where the JIT emitted host FP
  instructions, which was a *second* implementation of semantics the
  core already owns, and the two disagreed exactly where the
  architecture is fussiest -- NaN propagation, subnormals, and which of
  fflags an operation may raise. rv32i/F: interpreter 78/78, JIT 55/78,
  same binary. Routing the arithmetic to the helper made it 78/78 both
  ways, and the JIT is still ahead of the interpreter on FP work
  (fptest x5: 38ms against 54ms) because the block stays whole and only
  the arithmetic becomes a call. To make it faster, bring operations
  back one at a time, each measured against the F suite -- not the whole
  table on the argument that the host has an FPU.

  **The option that hid this named a variable that does not exist.**
  These notes named the option `EMU_FPU_SOFTFLOAT` against a real
  `RV32_FPU_SOFTFLOAT`, defaulting to OFF. (Both names are history now:
  SoftFloat is mandatory and neither option exists.) So every default build had an
  FP unit failing two thirds of the F suite, and the documented way to
  check that theory changed nothing and reported nothing -- which reads
  as "SoftFloat makes no difference" rather than as a typo. A build flag
  quoted in prose is not a tested thing; paste it from `CMakeLists.txt`.
- **The 23 failures above were never about arithmetic, and finding that
  out is what let `fmul.s` come back.** Add, subtract, multiply, divide
  and square root are the operations IEEE 754 specifies *exactly*, so a
  compliant host computes the same bits SoftFloat does. What differed
  was the two things *around* the operation, and each is a few
  instructions once it is written down rather than assumed:

  - **NaN.** RISC-V has one NaN and x86 has payloads. Every arithmetic
    result needs `ucomiss r,r` and a not-taken branch to `0x7FC00000`.
    Use the *unordered* compare: COMISS raises invalid for a quiet NaN
    and would manufacture a flag the operation did not raise.
  - **flags.** MXCSR framed per block, mapped through a table, handed
    over once at the exit -- which already existed and was correct.

  Whetstone 120ms to 74ms across six steps, while CoreMark stays at 8ms
  and Dhrystone reports 2128.3 to the digit -- which is what says blocks
  with no float pay nothing. Policy, the full table and the boxing rules
  are in [`docs/jit/floating-point.md`](jit/floating-point.md).

  **What each step was worth is its dynamic frequency, and that has to
  be measured too.** Histogramming 500k instructions from the middle of
  a run gave FP at 14.2%, and the gains fell out in frequency order:

  | | share of executed | gain |
  |---|---|---|
  | `fmul.s` | 4.33% | 15% |
  | `fsub.s` | 2.32% | 12% |
  | `fadd.s` | 1.49% | 9% |
  | `fdiv.s` | 0.15% | **0%** |
  | `fsqrt.s` | 0.087% | **0%** |

  The last two are below the floor, and by the time `fsqrt.s` was
  reached that was *predicted from the histogram before it was timed* --
  which is the useful part. Both are kept: each is one case, each is
  covered by arch tests that fail without the canonicalisation, and
  division and square root are the two most expensive SoftFloat
  operations. But no guest here can measure them and quoting a figure
  would be noise with a number on it. **Ask the histogram which
  instruction to do next**, exactly as the pair stats answered the
  fusion question -- and accept the answer when it says "none".

  **Emitted code grew while the clock fell** -- 158,208 bytes to 164,572
  -- because a native FP sequence is longer than a call and the call was
  the expensive part. "Code size sets performance" is a statement about
  the 12 KB Thumb-2 cache, not about JITs.

  Five things about doing it are worth keeping.

  **`xlat` and `interp` cannot see this A/B, because a helper call is a
  translation and so is a native lowering.** Both arms reported
  `xlat 4229 interp 2558` to the digit -- which by this file's own rule
  reads as "the code never ran", and it took a counter in the emission
  path to say 210 `fmul.s` were being lowered. The rule needs its
  corollary: before believing a null result, check that the
  **instrument can represent the difference**. Same shape as the
  disassembler that reported zero FP instructions in a hard-float build.

  **A block that sets a mode must state it, not derive it.** The MXCSR
  the block runs under was built by masking the *caller's*, which got
  the sticky bits and the rounding right and left FTZ and DAZ to
  whatever the process happened to be running under. That is `0x1F80`
  for a plain C program and is not for one linked against a library
  that sets FTZ. It is a constant now.

  **A stride that is right by not being used is not right.**
  `rv_freg_offset` returned `offsetof(f) + n * 4` and stayed that way
  when D widened `f` to 64 bits -- invisible for exactly as long as
  nothing emitted an `FGET`, which was the whole of that period. It is
  `sizeof f[0]` now.

  **Under about 10%, best-of-five is not a measurement.** Five samples
  had Dhrystone -- which contains no floating point at all -- moving
  77ms to 71ms between two binaries differing only in FP lowering, and
  that 8% would have been reported as a win. Fifteen samples in three
  interleaved rounds gives 72-74 for both, and the guest-side figure is
  2128.3 either way. Interleave the rounds and check a guest that
  *cannot* be affected; layout noise here is the +/-3% already recorded
  above.
- **NaN boxing is per instruction, not a property of the register
  file.** With FLEN 64 a single carries all-ones in its upper half, and
  `EMU_IR_FP_BOX` in `aux` is what lets `FGET`/`FPUT` say so -- without
  it they move 32 bits and every FP load, store and move has to go to
  the helper. The asymmetry is the architecture's and is easy to get
  backwards: `FLW` and `FMV.W.X` **write** boxed, `FSW` and `FMV.X.W`
  **read raw**, because a store moves bits and putting it through the
  unboxing read would write a canonical NaN to memory. Dropping the box
  is 87 of 378 architecture tests; the earlier attempt that had no way
  to express it was 93.
- **`MOVS` on a low register writes N and Z.** Zeroing a result register
  between `VMRS APSR_nzcv` and the `IT` that tests it destroys the comparison:
  Z ends up set and N clear, so `EQ` is always true, `MI` always false and `LS`
  always true. Set the false value up *before* the compare.
- **ARM and RISC-V order the FP exception flags in reverse.** ARM is
  `IOC,DZC,OFC,UFC,IXC` from bit 0, RISC-V is `NX,UF,OF,DZ,NV`, so `RBIT` plus
  `LSR #27` converts between them. The JIT also needs `FPSCR.DN` set (ARM's
  default NaN is RISC-V's canonical NaN) and `FZ` clear (RISC-V wants real
  subnormals). `RMM` has no ARM rounding mode and stays on the helper.
- **JIT fast paths bypass the C helpers and their side effects.** The inlined
  store had to drop the LR/SC reservation by hand, and had to be abandoned
  entirely once PMP is active, because it writes guest RAM without checking.
  Both were found on hardware, not by the x86 suites. When adding anything that
  `rv_hart_load`/`rv_hart_store` does beyond the access itself, ask what the
  inlined path does about it.
- **A helper call is a translation; declining is not.** `FMIN`/`FMAX` and
  `FCLASS` have no ARMv7-M equivalent, but routing them to `rv_hart_fp` still
  keeps the block whole -- worth 24 interpreted instructions and 23 dispatches
  on the self-test. Open-coding costs 25-35 emitted instructions each in the
  code cache, which sets performance more than the translator does, and makes
  a second copy of semantics the core owns. Reach for the helper first.
- **`pmp_active` is true below M-mode whether or not a PMP entry exists**,
  because `rv_pmp_refresh` tests the privilege before it looks at any
  entry. So the inlined memory path is off for *every* operating system,
  and for two independent reasons -- paging and this -- which makes
  "add an inline TLB probe" a mis-scoped fix: it leaves the second gate
  shut and changes nothing. Anything inlined below M has to answer both
  questions, virtual-to-physical *and* permitted-or-not.

  What the gate is worth is `tests/guest/sv32bench.c`, one source built
  twice from one `-D`: the same kernel in M-mode under Bare and in
  S-mode under an identity-mapped Sv32. Identical retired counts and
  block entries, so it isolates the per-access call -- **JIT 21 ms
  against 85 ms, 4.0x**.

  **This entry said 4.0x was the ceiling and not the prize, and the
  prize was all of it.** The argument: the interpreter pays 2.7x across
  the same move while inlining nothing, so most of the gap must be
  translation and permission work a probe would still do. A cache does
  that work per *page*, not per access; built (`rv_dtlb.c`), the paged
  run is 21.4 ms against bare's 21.5, and 142 to 9.5 host cycles an
  instruction on the F746. The interpreter's 2.7x was mostly its fetch
  path, which a data table does not touch. Callgrind would have said
  so before the estimate was written: 31.6% of the paged run was
  `rv_pmp_check`, 19.5% `rv_mmu_translate`, 10% translated code. **An
  estimate built from two backends' totals is a guess about how each
  total divides** -- split it by function first.
- **Inlining a memory access is only sound while nothing can deny it.** That
  holds in M-mode with no locked PMP entry, and stops holding below M, where
  matching no entry *denies* rather than permits. `pmp_active` therefore
  depends on `h->priv`, not only on the entry configuration, and anything
  changing the privilege level must call `rv_pmp_refresh`. The same flag
  gates the interpreter's skip of `rv_pmp_check`, so getting it wrong permits
  accesses that should fault -- in both backends. Snapshotting it in the JIT
  also snapshots privilege, which is what stops a block built for M-mode
  running below M: privilege only *drops* through `MRET`, a SYSTEM
  instruction the translator declines, so it lands on the interpreter
  fallback where the snapshot is checked.
- **Every translate-time read of mutable hart state is a staleness bug
  until proven otherwise.** One rule, five separate defects, and the
  reference sweep now lives in
  [`docs/jit/staleness.md`](jit/staleness.md). What to carry in your
  head:

  | read at translation | outcome |
  |---|---|
  | `fcsr` frm, for `rm=dyn` | wrong for RMM -- fixed |
  | `mstatus.FS` (`h_fs_off`) | unchecked for OP-FP, stale for loads/stores -- fixed |
  | `pmp_active` + `rv_pmp_simple` bounds | **permission bypass** -- fixed |
  | `satp` / page mappings | needs `vm_gen`; satp alone would miss an edited PTE |
  | bus regions, `g_pt_armed`, guest bytes | safe: fixed at init, or they flush |

  Four things generalise from the five:

  - **A translate-time legality check is only half a guard; the block
    outlives it.** `mstatus.FS` was consulted when translating FP loads
    and stores on the reasoning that refusing to translate while FS is
    Off was enough. It is not: a block built while FS was on keeps
    executing after the guest turns the FPU off, so three instructions
    that must raise illegal-instruction ran silently.
  - **Watching a flag is not watching the configuration.** The PMP flush
    compared `pmp_active`, but what a block bakes in is the *bounds*
    `rv_pmp_simple` reported. Locking a second entry leaves the flag true
    while the one-entry assumption it encodes stops holding. Snapshot
    what was baked, not what enabled it. Same shape as watching `satp`
    instead of the mappings.
  - **Too coarse is as wrong as too narrow, and quieter.** Keeping the
    whole two-bit FS field rather than its off-ness means every FP
    operation -- which moves FS Clean to Dirty as a side effect --
    flushes the code cache. That is a correctness-preserving way to have
    no JIT, and no test of correctness would notice. `test_jit_generation_key`
    checks both directions; both were confirmed by breaking them (10
    failures narrow, 2 coarse). **There is a third way to be wrong: the
    right state in the wrong key** -- see "Identity and invalidation"
    below, which is where FS off-ness and frm went in the end.
  - **Re-derive on the interpreter fallback, never per dispatch.** frm,
    `mstatus.FS` and PMP all move only through a CSR write, and the
    translator declines `SYSTEM`, so the fallback is the single place any
    of them can change -- and it is where the check is *correct*.
    CoreMark enters blocks 2.9M times a run. Moving the PMP check off the
    dispatch path measured neutral, so the branch was predicting well;
    correctness was the reason, not speed.

  All of the first three were invisible to both host suites, because
  neither ran the JIT, and each needed a hardware test with the fix
  reverted to prove.

  `frm` deserves its own note: `dyn` is resolved at translation, not at
  run time, which is what lets `RMM` be declined to the helper -- ARM has
  no ties-away mode, and the old run-time table silently mapped it to
  `RN`. `g_frm_specialised` skips the flush entirely for guests with no
  `dyn` FP.
- **ARM and RISC-V float-to-int agree except on NaN.** Both saturate
  out-of-range to the target's limit, both raise invalid doing so, and
  neither adds inexact. Only NaN differs: ARM gives 0, RISC-V gives the
  *maximum*. `VCMP` of the operand against itself is unordered exactly for
  NaN, so `IT VS` / `MOV` patches it in seven instructions. Use `VCVTR`, not
  `VCVT` -- the latter forces round-toward-zero regardless of FPSCR.
- **One weak test is worse than none, because it reads as coverage.**
  This is the most-repeated mistake in this file. Every one of these
  existed, named the right thing, and passed against the bug it nominally
  covered:

  | test | why it passed anyway |
  |---|---|
  | every double-precision test, against `SUBF.D` with its operands reversed | `CHECK_EQ` casts to `uint32_t`, and 2.0 against -2.0 differs in the *high* word |
  | `isatest`'s single `FCVT.W.S`, `10.0` with `rtz` | passes whether or not the NaN fixup exists, and NaN is the *whole* difficulty |
  | `test_lower_zero_register` | does `GET r0` then `PUT r0`; the bug needs the other order. Two lines apart |
  | `test_lower_flags` | only ever expected S/V/C **clear**, so a flag emitter that clobbered them looked right |
  | the `CMOVF.S` test | mirrored the compare and the select, so an inverted implementation cancelled out |
  | the G4MH FP encodings | all used fcbit 0, the one value where the right and wrong field splits coincide |

  The last one is the newest and the least obvious, because the test
  was not weak -- the **harness** was. `CHECK_EQ(got, want)` casts both
  sides to `uint32_t`, which is written down in the macro and is
  therefore not a compiler warning. Twelve assertions about doubles and
  register pairs were comparing low halves, and the A/B that found it
  was a break I expected to fail and that did not. `CHECK_EQ64` exists
  now. **When an assertion is about something wider than the harness's
  native width, check the harness before trusting the green.**

  Three rules fall out.

  **When the whole difficulty of a change is one input, test that
  input.** Not a representative one -- the awkward one. NaN for a
  conversion, `cond=15` for a four-bit field, `-1` for a split immediate,
  `0` and `32` for a shift amount.

  **Never assert a value the implementation computed.** That is how the
  `CMOVF` test came to encode the bug as the expectation.

  **Proving the new path even *runs* is a separate question.** Force it
  back to the old behaviour and diff a counter: `interp ... fell back`
  (112 against 134), `diff_checked` (53 checked, 27 declined),
  translations, ticks. Identical counters mean the code never ran, not
  that nothing regressed -- and a *perfect* null result across a change
  that should have moved something is the loudest signal in this file.

  The corresponding discipline for a fix: **confirm it by reverting it**
  with the new test in place, and check the failure names the mechanism.
  An A/B that only half-reverts reads as a passing test -- disabling one
  of the translator's two fetch-permission sites still gave a clean
  243/243, because the instruction was 32-bit and the second site caught
  it.
- **`EMU_JIT_CODE_BYTES` dominates JIT performance, and at the 12 KB
  default the JIT *loses to the interpreter*.** CoreMark's translated
  working set is ~48 KB; the interpreter is 10,691,637 ticks and the JIT
  at 12 KB is 10,850,998. Guest RAM pays one for one. Full sweep in
  [`docs/jit/tuning.md`](jit/tuning.md).
- **CMake cache variables silently outlive the tree you set them in.** Every
  performance figure in this repo had been measured with a 48 KB code cache
  inherited from an old build directory while the declared default was 12 KB;
  `rm -rf build/` and the numbers changed by 68% with no code change. Before
  quoting a measurement, check `CMakeCache.txt` for what actually built it --
  `EMU_JIT_CODE_BYTES`, `RV_GUEST_MARCH` and `COREMARK_ITERATIONS` are all
  cache variables and all change the result.

  **The same trap without CMake: a stale *binary* at the path a script
  defaults to.** `scripts/run-riscv-tests.sh` falls back to
  `build/host/emu-host`, which no other workflow rebuilds, so a whole
  session's "77/77" was measured against a three-day-old binary while the
  tree it was supposedly testing scored 73/77. Nothing was wrong with the
  script and nothing warned. **`ls -la` the runner before believing a
  suite result**, or rebuild it in the same command; and when a
  before/after comparison uses two build directories, check that the
  "before" one is the commit you think it is -- a `git worktree` at a
  named commit is the only version of that comparison that cannot lie.

  **Third instance, and this one accused a change that was innocent.**
  `cmake --build build/host --target emu-host` does not rebuild the
  guests, and `ctest` runs them: after a session of emulator work,
  `guest-virtiotest-net` failed against a `virtiotest.bin` from three
  days earlier, while the same test passed in a worktree at the commit
  before. That reads as "the last commit broke it" and is the opposite
  -- the *old* artefact was the broken one. A `cmake --build` with no
  `--target` made it 16/16 and the rebuilt image was byte-identical to
  the worktree's, which is what settled it.

  The general rule the three share: **name the artefact, not the
  target, when deciding whether a result is current.** `md5sum` across
  the two trees localises a disagreement to the emulator or the guest
  in one command, and crossing them -- old emulator with new guest,
  new emulator with old guest -- says which of the two changed
  behaviour without reading a line of either.
- **A test whose pass condition is "nothing failed" also passes when
  nothing ran.** The PowerPC guest's exit status is its count of failed
  checks, so zero is both outcomes. When the execute-in-place change moved
  the default load address out from under it, the guest stopped after 212
  instructions, printed none of its output, and the test passed for three
  commits. It requires `PPC-ISATEST-END` now -- the line the guest prints
  when it reaches the end -- which makes *running* a precondition of
  passing, and reverting the fix turns a silent pass into "Required
  regular expression not found".

  Two rules. **Assert something only a completed run can produce**, not
  the absence of a failure: `PASS_REGULAR_EXPRESSION` on a terminator
  costs one line. And **changing a default changes every caller that
  relied on it** -- the flag removal was correct for `tests/guest`, which
  really did become execute-in-place, and wrong for the two suites whose
  images are still linked to run from RAM *and write to their own image*.
  Ask which callers were depending on the old value, not whether the new
  one is better.
- **`RV_JIT_LOOP_CAP` is an interrupt-latency knob, and CoreMark cannot
  see it** -- its loops end on unchainable branches, so the cap is not
  what exits them. `mmiobench` sees it clearly. Each doubling returns
  half the previous one and doubles worst-case latency, so 128 is the
  knee. **Do not tune a knob on a workload that cannot observe it**;
  figures in [`docs/jit/tuning.md`](jit/tuning.md).
- **A register that does not fit a Thumb-2 encoding assembles as a different
  instruction, not an error.** The 16-bit `CMP`/data-processing form encodes
  r0-r7; `emit_dp_reg(DP_CMP, R8, R1)` set a bit belonging to `rm` and became
  `CMP r0, r1`, so `RV_JIT_LOOP_CAP` never applied and chained loops ran
  unbounded -- 3700 guest instructions per block entry where 64 was intended.
  It looked like extra throughput and was the interrupt-latency bound being
  thrown away. Use `emit_cmp_hi` for r8 and above. Nothing computed a wrong
  answer, so no test caught it.
- **Branch range is a silent cliff.** Loop chaining was emitted only when the
  back edge fitted the 16-bit conditional branch (+/-254 bytes); a larger
  block stopped chaining rather than widening the encoding, costing 2.4x on
  the loops that crossed the line. `emit_bcond_back` picks the encoding by
  reach, so the common case still gets the short form.
- **Inlining the peripheral window is worth 2.2-3.1x to drivers and -53% to
  compute, so the guest arms it.** The emitted test is ~18 bytes per load and
  ~48 per store; always-on grew CoreMark's image past the 48 KB code cache and
  doubled evictions. `pt_note` counts passthrough accesses through the helper
  and flushes once at `RV_JIT_PT_ARM_AT`. Flushing from inside a helper is
  safe -- the running block stays intact and only the next translation reuses
  its memory -- and a pending-flush flag tested per dispatch would put the
  cost back on the hot path.
- **Scan the bus once per flush, not once per block.** The region scan sat in
  `translate()`, so a workload that re-translates hard (CoreMark: 26575
  evictions) paid a bus walk per block and 8% overall. The region table is
  fixed before execution and anything changing it flushes.
- **Reserved peripheral addresses are not a harmless near miss.** An
  unimplemented address in the passthrough window makes the AHB signal an
  error, which is a HardFault in the *emulator*, not a fault delivered to the
  guest: the firmware dies rather than the test failing. Every hole in the
  STM32 policy table begins just above reserved space, so there is no register
  immediately below one to probe with. Test the window with registers that
  exist.
- **`add_custom_command(DEPENDS <target>)` is ordering, not staleness.** The
  guest image was staged with a target-only dependency, so the copy ran once
  and never again: editing a guest source rebuilt the `.bin`, left the staged
  copy alone, and produced firmware carrying the *previous* guest. Nothing
  failed. Name the file and the target.
- **"Declined", "overflowed" and "cache full" are three outcomes, and
  collapsing any two of them is pathological.** Both halves of this were
  found separately, years apart, in the same shape:
  - sharing a recovery path between "nothing translatable here" and
    "cache full" made every interpreted `div` flush the code cache;
  - returning NULL for a block that *overran the buffer*, exactly as for
    one the translator declined, made the interpreter run one instruction
    and the same oversized block be translated and thrown away again --
    957 times in one CoreMark run, with translation reaching 65% of all
    host cycles.

  They are counted now, not reasoned about. `overflow` and `declined` are
  in the stats line.
- **The JIT was only ever kept off the x86 host by nobody selecting it.**
  `RV_ENABLE_JIT` defaults to a `__thumb2__` test, but CMake defined it
  unconditionally from `EMU_JIT`, so the host build compiled a Thumb-2
  emitter and the *only* thing preventing a jump into it was that
  `src/platform/host/main.c` happened never to set `rv_backend`. Moving
  backend selection into the frontend — where it belongs, because it is a
  property of the frontend and not of a platform's `main()` — turned that
  latent trap into an immediate segfault on the first guest instruction.
  `rv_config.h` now reconciles "asked for" with "possible" and forces 0 off
  ARM. A capability that depends on nobody exercising it is not a
  capability that is off.
- **A halt can arrive from outside the execute switch.** The syscall hook
  calls `ops->halt` to implement `exit()`, so the run loop has to test
  `EMU_STATE_HALTED` at the top and not only where the halt instruction is
  decoded. The G4MH interpreter did the latter, so an `exit()` was followed
  by whatever instruction came next — which in the test happened to be a
  `HALT`, so the core stopped anyway and returned the *wrong reason*.
  Nothing computed a wrong answer; the run reason was simply a lie.
- **ACT's `--extensions` selects test suites by *directory name*, not by
  required extension.** `generate_test_dict` globs `tests/*/<name>/*.S`, so
  `U` matches nothing and silently builds nothing -- which is why declaring
  U-mode to UDB and Sail changed the results not at all. The U-mode PMP
  tests live in `tests/priv/pmp/pmp32/**PMPU**`. What a test *requires* is
  declared in its own `REQUIRED_EXTENSIONS` header and checked against the
  UDB config by `select_tests`; naming a suite on the command line only
  offers it. Four rounds of guessing the flag would have been one round of
  reading `framework/src/act/parse_test_constraints.py`.
- **The PMP lock bit says who an entry applies to, not whether it is in
  force.** `L` clear means the entry is invisible to M-mode; below M it
  binds exactly as a locked one does. `rv_pmp_check` read it alone --
  "unlocked, therefore permitted" -- which is right in M-mode and denies
  every U-mode access matching an unlocked entry, i.e. the usual background
  region. Consult `L` only together with the privilege level.
- **Anything on the fetch path is paid per instruction by every guest, so
  give the features one branch, not one each.** The PMP execute check
  measured **9.3%** on CoreMark -- which never arms PMP -- as its own
  `RV_UNLIKELY(h->pmp_active)` test next to Sdtrig's `trig_active` one.
  Folding both behind a single `h->fetch_guard` (maintained by the two
  refresh functions, the only writers of the flags it combines) brought
  that to **2.7%**, at the noise floor. The second halfword needs its own
  check only when `pc & 2`, because every PMP bound is 4-byte aligned.
  Measured on the interpreter (`-DEMU_JIT=OFF`), which is where a fetch
  cost lands -- the JIT pays it once per *translation*.

  **And folding them created derived state, which `rv_hart_reset` then
  cleared the inputs of without recomputing.** The invariant is that
  only `rv_hart_refresh_fetch_guard` writes the word; reset sets
  `pmp_active`, `trig_active` and `vm_active` to false *by hand*, so the
  guard kept the previous guest's value. Harmless in that direction --
  the interpreter takes the slow path, finds every flag false and
  permits -- and fatal to the JIT, because `rv_jit_bind` points the
  framework's `blocked` at exactly this word. Every guest uploaded after
  one that armed PMP therefore ran **entirely interpreted, for ever**:
  `hello` after `isatest` moved `interp` by 618, its whole retired
  count, with `blks/xlat` and `blk entr` unmoved. Fixed, it is 22 blocks
  and 30. **When a value summarises others, the code that clears the
  others by hand is where it goes stale** -- same shape as `mstatus.SD`
  two entries down, which is computed on read for this reason.
- **A no-op A/B reports zero failures, which reads exactly like a fix
  that was not needed.** Reverting the guard recompute above appeared to
  change nothing; the replacement string assumed the call sat before the
  closing brace and matched nothing at all. An A/B script must **assert
  its own match count** before rebuilding. This file already says a
  perfect null result is its loudest signal; the corollary is that the
  first thing to suspect on seeing one is the instrument.
- **Disable every site, and confirm the failure names the mechanism.**
  The half-revert case from the weak-test entry above, concretely: the
  translator checks fetch permission at two sites, one per halfword, and
  disabling the first alone gave a clean 243/243 because the instruction
  was 32-bit and the second site caught it. With both disabled,
  `pmpx-exec-noeffect` returned `0xBAD` -- the store really had run
  inside a no-execute region, which is the mechanism, not just a failure.
- **Execute permission was never checked at all.** `RV_ACC_FETCH` existed
  and was passed only to Sdtrig; no caller ever handed it to
  `rv_pmp_check`. Grep for the enumerator, not for the feature. The check
  belongs per *halfword*, which gets the straddle rule for a 32-bit
  instruction crossing a region boundary for free.
- **`1u << 32` decoded the widest PMP region as the narrowest.** NAPOT with
  `pmpaddr` all ones is a shift by 32 -- undefined, and in practice 1, so
  the permit-everything entry that `riscv-tests` installs became four bytes
  at the top of memory. Invisible in M-mode, where matching nothing
  permits; fatal in U-mode, where it does not. The whole encoding reaches
  sizes that overflow 32 bits, so `pmp_range` does the arithmetic in 64 and
  saturates.
- **U-mode turns three latent M-mode bugs into failures at once.** All
  three above sat in shipped, suite-passing code because every M-mode path
  through them ends in "matching nothing permits". Any privilege work
  should assume the PMP code is wrong until the privileged tests say
  otherwise -- and they will not run until the suite is *named* correctly.
- **`&&label` is not a resume address.** Handing the address of a C label
  to a trap handler looks equivalent to a label inside an asm block and is
  not: the compiler owns basic-block layout, and here it placed the
  label's block *ahead* of the faulting call, so resuming there re-ran the
  fault -- forever. Emit the label between two instructions in the asm, as
  `call_stub` and `call_may_fault` do.
- **Entering S-mode by `mret` and leaving by `ecall` destroys the caller's
  frame.** The callee's prologue runs and its epilogue never does, so `sp`
  comes back low and every callee-saved register still holds the callee's
  value. It does not present as a stack bug -- it presents as the test
  suite restarting from the top. `enter_smode` saves sp and s0-s11 to a
  global and reloads them at the resume label, reloading the base address
  with `la` because the operand register is caller-saved too.
- **A reserved-encoding test can pass against an implementation that never
  heard of the rule.** `W` without `R` faults at the *leaf* level either
  way, because a PTE with neither R nor X is by definition a pointer and
  there is no level below the last. Only at the root does the check
  discriminate: skip it and the walk follows a perfectly good table and
  the access succeeds. Put the encoding where the two behaviours differ.
- **A block backend may retire more than its budget, and one caller's
  arithmetic could not survive that.** The host runner sized each slice as
  `max_insn - total`; the JIT overshoots because it can only stop between
  blocks, so `total` passed the cap, the unsigned subtraction went below
  zero, and the loop never ended -- the guest ran on correctly while the
  cap silently stopped existing. Reachable only by the two riscv-tests
  that *depend* on the cap to terminate, and invisible for the life of the
  project because the interpreter lands on it exactly. Compare
  `total >= max_insn`, never a budget that has to reach zero.
- **The x86-64 JIT is for coverage, and its stats line is what proves it.**
  A backend that declines everything and falls back passes every test while
  proving nothing, so the host runner prints `xlat/entries/interp`. First
  run said `interp 7807` of 8527 -- 92% interpreted, because compressed
  encodings were skipped and `isatest` locks a PMP entry early, after which
  `fetch_guard` sends *everything* to the interpreter. On CoreMark, which
  arms nothing, it is 42026 of 520078. Read the ratio before believing a
  pass.
- **The MCU's JIT tuning is wrong for a host, in the direction that hides
  bugs.** `RV_JIT_CODE_SIZE` 12 KB and `RV_JIT_MAX_BLOCKS` 256 exist
  because on a microcontroller those bytes are the guest's; on a host they
  made CoreMark flush 19 times per run, and constant retranslation is
  exactly what would mask a translator bug behind a fresh translation. The
  x86-64 backend sets its own sizes.
- **Porting the Thumb-2 backend onto the shared framework cost 4x, in four
  separate ways, and every suite passed throughout.** CoreMark went 79,502
  ticks to 321,035 while `isatest` stayed 296/296 and riscv-tests 77/77.
  What the *stats line* said, in order of size:
  - **`interp 14660` against 341.** `may_run` was copied from the x86-64
    backend, which declines under PMP and paging because it implements
    neither. Thumb-2 implements both -- it checks fetch permission per
    halfword while translating, walks the page tables, and snapshots the
    PMP configuration, `satp` and `vm_gen` -- so it must gate on
    `trig_active` alone. Gating on `fetch_guard` costs correctness nothing
    and coverage everything: `isatest` arms PMP early, so the whole rest
    of the run interpreted.
  - **`overflow 957`, and translation was 65% of all host cycles.** The
    three-outcomes entry above, found again from the other end.
  - **A direct-mapped hash hides blocks rather than costing a probe.** The
    table is far larger than the live set, which makes one entry per
    bucket look adequate; a collision instead makes the loser unreachable
    while it still holds its code and its slot, so two hot blocks
    retranslate each other every time round the loop. 1977 translations
    against 1465. Keep the chain.
  - **+129 cycles per dispatch for six indirect calls.** `pc`, `state`,
    `generation` and `may_run` as `emu_jit_ops_t` callbacks read better
    and cost 4.99M of the 7.03M host cycles the framework added: the loop
    runs once per block entry, and an M7 cannot predict an indirect call.
    They are pointers in `emu_jit_hot_t` now, bound once per
    `emu_jit_run`, which is four loads. This is not the layout guess the
    `pc` callback was written to avoid -- the frontend states where each
    value lives, once, in `bind`.

  Result 95,107 ticks, ~16-20% above the pre-framework backend, which is
  the price of the shared dispatch loop and is real. Inlining the emitters
  was **neutral** (LTO already did it); do not re-try it.
- **A host calling convention belongs in the framework, not the
  frontend.** Cortex-M selects instruction set with the low bit of a
  branch target, so a block address needs bit 0 set before it is called.
  The framework knows the host; the frontend knows the guest. Getting it
  wrong faults on the first block entry rather than computing anything
  wrong -- the banner printed and nothing else.
- **Framework table sizes have to follow the target.** 8192 blocks and an
  8192-entry hash cost a host nothing and are 192 KB of `.bss` on a part
  with 320 KB, where those bytes are the guest's. Keyed on
  `EMU_HOST_JIT_THUMB2` now: 256/256/12 KB there, the host figures otherwise.
- **System V wants rsp 16-byte aligned at a `call`.** Entry leaves it 8
  past, two pushes bring it back to 8, so the block prologue needs one more
  8. Getting it wrong does not fault in the emitted code -- it faults
  inside whatever libc routine a helper eventually reaches that uses an
  aligned SSE store.
- **`jalr rd, rs1` may name the same register twice.** Compute the target
  before writing the link, or `jalr ra, ra` -- an indirect call through a
  saved pointer -- jumps to the return address it just wrote.
- **Sv32 goes behind `vm_active`, folded into `fetch_guard`.** Translation
  is on the fetch and access paths, the two places this repo has measured
  as the most expensive to touch, so it is gated exactly as PMP is: false
  whenever satp is Bare or every relevant privilege is M. Interpreter
  CoreMark was unchanged by adding it, because CoreMark never enables
  paging and pays one already-existing branch.
- **`satp.PPN` is 20 bits here, not the 22 Sv32 defines.** The field is
  WARL and its width follows the *physical* address space; this bus is
  32-bit, so a page number is PA[31:12]. Masking to 22 does not widen
  anything -- the walk shifts the PPN back up and silently drops the top
  two bits -- it just lets satp report a root table the walk cannot reach.
  `sv32_satp_access_test` writes all-ones and checks the readback.
- **`mstatus.SD` has to be computed on read, not stored.** It summarises
  the extension-state fields, so storing it means every write to FS has to
  remember to maintain it, and the one place that cannot forget is the
  read. Two Sv tests check it and nothing before them did.
- **A 32-bit instruction can straddle a page.** Both halves are fetched,
  and with paging the second may be in a different page that is not
  mapped, so it needs its own translation -- but only when
  `pc & 0xFFF == 0xFFE`, which keeps it off the common path. The same
  applies in the JIT's translator, which walks exactly as the interpreter
  does or it compiles whatever physical memory sits at the virtual address.
- **JIT blocks are keyed on virtual addresses, so a mapping change
  invalidates them even when satp does not move.** Editing a PTE and
  issuing `SFENCE.VMA` is exactly that case, which is why `rv_mmu_flush`
  bumps a generation counter the JIT snapshots. Watching satp alone would
  miss it -- the same shape as watching `pmp_active` instead of the PMP
  entries.
- **Declaring an extension to UDB and to Sail are two separate jobs, and
  the Sail half can make the golden model disagree about correct
  behaviour.** `sail.json` had `medeleg.delegatable_bits = 0x0`, exactly
  right while there was no S-mode. Left at zero once S exists, the
  reference takes in M-mode every trap the emulator correctly delegates to
  S, and eight PMPU tests fail on the one field that is right -- the
  signature's handler mode. Keep both masks equal to `MEDELEG_WMASK` and
  `MIDELEG_WMASK`. A config value meaning "this cannot happen" stops being
  a safe default the moment it can.
- **UDB names every parameter it wants, so let it.** Adding S asked for 25;
  fill them from an existing config that already has S
  (`udb-*/.data/cfgs/rv32-riscv-tests.yaml`) rather than guessing schemas.
  It also caught `MCOUNTENABLE_EN` still declared all-false from when
  `mcounteren` was hardwired zero for want of a lower privilege level --
  true when written, and not since U-mode.
- **A prose description of a mechanism is not the mechanism, and a flag
  nothing reads is the marker of a missing one.** The Thumb-2 JIT writes
  instructions as data and branches to them, which on an M7 needs a
  clean-to-PoU and an I-cache invalidate by address. `emu_jit_ops_t.sync`
  exists for exactly that and the framework calls it after every
  translation -- and the IR backend set it to **NULL for both hosts**,
  carrying a comment that justified it for x86-64, whose caches *are*
  coherent with instruction fetch. True where it was written, false where
  the macro was later shared with Thumb-2. Fifth thing the framework port
  dropped.

  Two documents described the maintenance as though it were there, and
  `RV_ARM_HAS_CACHES` was still defined by the F746's CMakeLists and
  defaulted in `rv_config.h` -- **read by nothing**, because the
  hand-written translator that read it had been deleted. Grep for the
  *readers* of a flag; this file already says that about struct fields
  and it is the same rule.

  **It has not been shown to fail, and I claimed it would.** CoreMark on
  the F746 with `.sync` back at `NULL`, at a length CoreMark calls valid
  -- 25 iterations, 12 seconds, **55,452 translations into 12 KB with
  55,441 evictions**, 1.18M block entries -- came out *identical* to the
  fixed build: same `crcfinal 0xa69a`, same "Correct operation
  validated", same 6,270,382 retired, no trap. The maintenance is kept
  because the architecture requires it and costs nothing measurable,
  **not** because a failure was reproduced.

  And the first attempt at that A/B was worthless and was quoted anyway.
  It ran the default 2 iterations, which CoreMark rejects outright --
  *"Must execute for at least 10 secs for a valid result"* -- and printed
  "Errors detected", which reads as a miscompile and is not: the x86-64
  host prints it too on the same ELF, because it is the iteration count
  and not the answer. `time_in_secs` returned 0 for the same reason,
  976,788 ticks over `EE_TICKS_PER_SEC` 1e6 truncating to zero. **A
  benchmark that declares its own result invalid is not evidence in
  either direction**; read the run before drawing from it. Raising
  `COREMARK_ITERATIONS` to 25 is what made it a measurement -- and, being
  twelve times longer, a far better test of the thing being A/B'd.

  Why it does not fire is unestablished; the plausible reason is that a
  12 KB buffer against a 16 KB I-cache loses the stale lines to ordinary
  pressure before the address is re-entered, which is a property of two
  sizes rather than a guarantee. The lesson is the one this file already
  states in the other direction: **an A/B that shows nothing is a result
  about the workload, not a verdict on the change** -- and a fix whose
  justification is architectural should say so instead of asserting a
  failure nobody has seen. The first version of this entry asserted one.

  The fix splits along the line the deleted flag's own comment named: the
  barriers are a property of the *host* and live in `t2_sync_code`, while
  whether there are caches to maintain is a property of the **platform**
  -- `-mcpu=cortex-m4` and `-mcpu=cortex-m7` both define
  `__ARM_ARCH_7EM__`, so nothing in the compiler flags can decide it.
  `board_sync_icache` is weak and a no-op; the F746 overrides it. Check
  the *disassembly* of both images, not the source: the F746 emits
  DCCMVAU then ICIMVAU looping by the 32-byte line, and the F446 emits
  `dsb; isb; bx lr` with the weak default vanished.
- **Porting to a Cortex-M7 is mostly about the two things the M4 does not
  have: caches and a DWT lock.** The JIT writes instructions as data and
  branches to them, which needs a real clean-to-PoU and I-cache invalidate
  by address, not the DSB/ISB that sufficed with no caches -- getting it
  wrong executes arbitrary bytes rather than producing a wrong answer.
  `RV_ARM_HAS_CACHES` is set by the platform because nothing in the
  compiler flags distinguishes the parts: `-mcpu=cortex-m4` and
  `-mcpu=cortex-m7` both define `__ARM_ARCH_7EM__`. And the M7 implements
  the optional DWT software lock, so `DWT->LAR = 0xC5ACCE55` has to come
  before enabling CYCCNT; without it the writes are discarded silently, the
  cycle counter never runs, and every guest timer interrupt stops -- which
  is exactly how it presented (`timer-fired` and `timer-cause`, nothing
  else).
- **The other F7 differences are the ones that fail loudly, and so cost
  nothing.** `USART_TypeDef` splits F4's `DR` into `RDR`/`TDR`, which does
  not compile. The ones that would have been silent are in the HAL config:
  F4 spells the flash accelerator `INSTRUCTION_CACHE_ENABLE` /
  `DATA_CACHE_ENABLE` and F7 spells it `ART_ACCELERATOR_ENABLE`, so a
  renamed F4 `hal_conf.h` leaves the accelerator off with nothing to show
  for it. Do not rename the vendor config; start from the family's own
  template.
- **The peripheral policy table survived the move, and that is a checked
  result rather than luck.** PWR, RCC and the flash interface sit at
  identical addresses in RM0390 and RM0385, and everything the F7 adds
  falls inside spans that were already read-write. Check the boundary
  table before assuming this again for another part.
- **`set(STM32CUBE_FAMILY ...)` has to precede the `include()`.** After it,
  the pack has already been chosen and fetched, so the line is a no-op that
  reads exactly like a fix.
- **A failing arch test may be the Sail config, not the emulator.** ACT runs the
  golden model to bake expected values into each test, so a wrong `sail.json`
  produces wrong expectations. `amocas` failed for three sessions because guest
  RAM declared `atomic_support: AMOArithmetic`, which excludes CAS, so Sail
  *trapped* and the signatures recorded the trap. When targeted checks say an
  instruction is right and the suite disagrees, run
  `sail_riscv_sim --config <sail.json> --trace-instr` on the same ELF and diff
  against `emu-host --trace-count N`; a jump to `Mtrampoline` in the reference
  is the tell.
- **Compressed guest code is slower to interpret, not faster.** Enabling Zcb in
  guest codegen cost ~9% on CoreMark at an identical instruction count: the
  compiler swapped 32-bit encodings for Zcb ones, each of which now pays an RVC
  expansion. Supporting Zcb in the *emulator* is a small win (38.0 vs 39.2
  cyc/insn); it is the *guest* march that costs. Toggle `RV32_EXT_ZCB` against
  a fixed guest binary to separate the two.
- **Instruction fusion is the wrong target; the register-file round trip
  is the right one.** Measured with `-DEMU_PAIR_STATS=ON`, which
  histograms adjacent *executed* instruction pairs on the interpreter:

  | guest | pairs | dependent | of which dead | addr-gen -> mem |
  |---|---|---|---|---|
  | CoreMark | 443k | 28.3% | 5.5% | 2.9% |
  | bench | 1.12M | 24.5% | 10.4% | 0.3% |
  | mmiobench | 1.21M | 33.3% | 0.1% | 0.0% |
  | isatest | 7.0k | 50.2% | 17.5% | 1.1% |

  The textbook RISC-V fusions are **not there**: `lui`+`addi` is 0.2% of
  CoreMark pairs and `auipc`+`addi` is 0.00%, because the guest is built
  `-O2` for a small target where constants fit the 12-bit immediate and
  globals go through gp. Address-generation feeding a load or store --
  the other classic, and the one Thumb-2's `LDR Rt,[Rn,Rm,LSL #n]` would
  serve -- is 0.0-2.9%. Neither justifies lookahead machinery in the
  translator.

  What *is* large is that a quarter to a third of adjacent pairs are data
  dependent, and with the register file in memory each one emits
  `STR Rx,[r4,#n]` followed immediately by `LDR Rx,[r4,#n]` of the same
  slot. Dropping the reload saves one instruction; when the intermediate
  is dead in the block, dropping the store too saves two. At ~4.5 host
  instructions per guest instruction that is **5-7% of executed host
  instructions and a similar share of code size** -- and code size is the
  dominant term, so it counts twice.

  This is a peephole with a scratch-register tracking window, not fusion.
  It is also *not* the register cache below: that pre-loaded at block
  entry and wrote through, paying a setup load and three callee-saved
  registers per PUSH/POP. This pays nothing -- it declines to emit a load
  whose value is already in the register. The window has to reset at every
  helper call (r0-r3 clobbered) and at every block boundary, and blocks
  average 4.12 guest instructions, so the figures above are a ceiling.
- **The ARM shifted-operand fusion was built, measured and reverted.**
  Every 32-bit data-processing instruction on ARM carries a shift on its
  second operand, so folding a shift into the ALU op that consumes it is
  one instruction instead of two -- and it fires on nothing. Measured
  with `-DEMU_PAIR_STATS=ON` on CoreMark *after* building it:

  | pair | share |
  |---|---|
  | `srai`+`andi` | 1.32% -- and `andi` is an immediate form, so the shift feeds operand *a*, which ARM cannot fold |
  | `srai`+`srai` | 1.32% |
  | `add`+`srai` | 1.32% -- the shift is the consumer, not the producer |

  A single-use immediate shift feeding the *second* operand of a
  register-register ALU instruction is essentially absent. The fusion
  was correct on hardware (296/296) and changed the translation and
  compaction counts not at all -- byte-identical, because it never
  fired -- while CoreMark went 771,100 to 849,822 ticks, a 10%
  regression still unexplained. Reverted.

  The mistake was extrapolating from "ARM has a shifted operand" to
  "there will be shifts to fold". The histogram was already in the tree
  and answers it in one run. **Run the pair stats before writing the
  encoder, not after.**
- **What the pair histogram actually says about CoreMark** (518,206
  instructions, 440,934 adjacent pairs): **29.6% are data dependent**, of
  which 5.7% have a dead intermediate, and address-generation feeding a
  memory access is 2.9%. That 29.6% is the number worth attacking, and
  it is what the reload elision and the x86 memory operand take -- both
  without any pattern matching, for 6.1% of emitted code size on x86-64
  and 771,100 from 963,899 ticks on ARM. The textbook fusions are not
  there: `lui`+`addi` 0.2%, `auipc`+`addi` 0.00%.
- **The board's tick counter is exactly deterministic, and the ±10% I
  blamed on it was build-to-build code layout.** The same CoreMark binary
  reflashed and rerun three times gave 847,616 ticks every time, to the
  digit, with identical translation and compaction counts. So the earlier
  reading of 771,100 against 849,822 was not noise: those were different
  emulator binaries, and one of them -- the reverted shifted-operand
  fusion -- emitted *byte-identical* guest translations. The only thing
  left that can move a byte-identical translation by 10% is where the
  emulator's own hot loop lands in flash. Read that as **layout is worth
  up to 10% on this part, not the ±3% recorded above**, and as: never
  attribute a difference to noise without rerunning the same binary,
  which costs one reflash.
- **A register allocator buys nothing on a host where a move and a memory
  access are the same size, unless the value is used *in place*.** The
  first Thumb-2 version routed allocated temps through `ld_operand` and
  `st_slot` exactly as x86-64 does, and measured **worse**: 6040
  translations against 5943, 894 compactions against 828, and 410 buffer
  overflows where there had been 309. On x86-64 that substitution turns
  an eight-byte `[rsp + disp32]` into a three-byte `mov` and is most of
  the win; on Thumb-2 `LDR.W` and `MOV.W` are four bytes each and it is
  pure cost -- a wider PUSH, the load detour a helper's out-pointer
  needs, and nothing on the other side. Computing into the allocated
  register instead is what pays, and pays far more than on x86-64,
  because Thumb-2 is three-address: an ADD with both operands and its
  destination allocated is **one** instruction where the frame needs
  four. Same allocator, same block, 4596 translations and 522
  compactions, 788,181 ticks. The mistake was assuming a win transfers
  between hosts because the analysis does.
- **Four registers is most of what there is to get, and the fourth is
  nearly free to give up.** Sweeping the x86-64 allocator over CoreMark:
  0 registers 173,828 bytes of emitted code, 1 → 167,492, 2 → 164,120,
  3 → 162,836, 4 → 161,932. The first register is 3.6% and the fourth is
  0.6%. Live sets in these blocks are small, which is what 4.12 guest
  instructions a block should predict -- so do not go looking for more
  registers before looking for longer blocks.
- **A hand-encoded ModRM will not tell you the register did not fit.**
  `ld_slot`/`st_slot` built the byte as `0x84 | (reg << 3)` for the
  three scratch registers they were written for. Handed r12 the fourth
  bit fell off the top of the three-bit field and `mov r12d, [rsp+n]`
  assembled as `mov esp, [rsp+n]` -- the block loaded a guest value into
  its own stack pointer and did not fault until the return. The same
  shape as the 16-bit Thumb-2 `CMP` that became a different instruction.
  Encoders that take a register parameter belong in `encode.c`, where
  the REX/high-register logic is written once.
- **An IR pass that rewrites the IR must honour every guest invariant
  the lowerings do, and being right in all three backends does not help
  when the thing that is wrong runs before them.**
  `pass_reg_traffic` forwards a guest register's value from the temp
  that last wrote it, so a `GET` becomes a `MOV` instead of a reload.
  It tracked **x0**. Every lowering -- the IR interpreter, x86-64 and
  Thumb-2 -- consults `reg_is_zero` and correctly discards a write to
  x0 and answers a read with a constant; the pass never saw the target
  at all, so it recorded the discarded write and rewrote the next read
  into a `MOV` of it. All three then faithfully compiled a guest
  reading its own thrown-away result where the architecture guarantees
  zero. Writing x0 is not a corner case: every discarded result and
  every canonical NOP is one. **36 of 39 `I` tests and 3 of 8 `M`.**

  Three things about finding it are worth keeping.

  **The differential checker cannot see it, by construction.**
  `ir_diff_ref` runs `emu_ir_interp` on the *optimised* IR, so
  reference and compiled code were wrong identically and agreed
  perfectly. A checker that compares two consumers of a bad input
  validates the consumers, not the input -- and its silence read
  exactly like a clean bill of health. It also declines any block
  holding a store, which is most of an architecture test, so "declined
  everything" and "agreed with everything" were the same silence.
  `diff_checked`/`diff_declined` are in the stats line now: the first
  run said 53 checked, 27 declined, and that number is what turned the
  silence into evidence.

  **`test_lower_zero_register` existed, covered x0, and passed
  throughout.** It does `GET r0` and *then* `PUT r0`; the bug needs the
  other order. One weak test is worse than none, again -- and here the
  distance between the passing test and the failing case was the order
  of two lines. `test_zero_register_write_then_read` is the same test
  with the writes first, and it was confirmed by reverting the fix.

  **Bisecting the passes found it in four runs; reading them did not.**
  `EMU_IR_PASSES` as a temporary bitmask over the four passes said
  `pass_reg_traffic` alone reproduced it and the other three were
  clean. Before that, two plausible readings of the code -- a missing
  invalidation on LOAD/STORE, and the allocator claiming x0 -- were
  both wrong. The optimiser is four passes and an A/B is one rebuild.
- **The IR path has no `generation`, and floating point is the first
  thing that would need one.** `rv_jit_bind` fills in `pc`, `state` and
  `blocked` and leaves `generation` unset, which is correct today for a
  reason worth stating: the only mutable hart state the IR translator
  reads is what `fetch_guard` already covers, and it *declines to run at
  all* when PMP, paging or Sdtrig are armed rather than tracking them.
  Nothing it emits is specialised on anything.

  Emitting the FP class breaks that. A block is specialised on `frm` --
  the IR resolves "dynamic" at translation, deliberately, so a backend
  can decline a mode it lacks -- and a block containing an FP load or an
  OP-FP is only legal while `mstatus.FS` is on. Both are exactly the
  shape already recorded above for the hand-written backend: **a
  translate-time legality check is only half a guard; the block outlives
  it**, and a block built while FS was on keeps executing after the
  guest turns the FPU off, so instructions that must raise
  illegal-instruction run silently.

  It got one: `rv_ir_gen_key` folded frm, FS off-ness and `vm_gen`
  into a word that `after_interp` refreshes and `bind` points
  `generation` at. Re-derived on the interpreter fallback rather than in
  `generation` itself, because that is read on every block entry and
  CoreMark enters blocks 2.9M times a run. **frm and FS have since moved
  to the block's context** -- they decide what a block is for, not
  whether it is still valid, and as part of the generation they flushed
  the cache twice per Linux system call. See "Identity and invalidation"
  below.

  **The key can be wrong in two opposite directions and only one of them
  is a wrong answer.** Too narrow -- missing frm, say -- leaves blocks
  running that were specialised on state the guest has changed. Too
  coarse is the subtler one: keeping the whole two-bit FS field rather
  than its off-ness means every FP operation, which moves FS from Clean
  to Dirty as a side effect, flushes the code cache. That is a
  correctness-preserving way to have no JIT, and no test of correctness
  would notice. `test_jit_generation_key` checks both, and both were
  confirmed by breaking them: 10 failures narrow, 2 failures coarse.
  Accrued fflags share fcsr with frm and must *not* flush; that is
  checked too. Since the move it checks the context as well: FS back
  in the generation is 1 failure, FS out of the context is 3.
- **`isatest` cannot measure JIT coverage, because it arms PMP early.**
  Confirmed on the board, same firmware, one guest apart: `isatest`
  interprets 14,700 of 45,399 instructions (32%), `bench` interprets
  40,521 of 1,274,518 (**3.2%**). `rv_jit_bind` points the framework's
  `blocked` at `h->fetch_guard`, so once a PMP entry is locked
  everything downstream goes to the interpreter whatever the backend
  could have lowered. (`blocked` is Sdtrig alone now; see the line near
  the top of this file for what that changed on the host.)

  That is why three consecutive changes here -- floating-point emission,
  then Thumb-2 helper calls -- each produced a board run whose counters
  were *identical to the digit* to the run before. The changes were
  fine; the guest could not see them. Use `bench` or `coremark` to
  measure translation on this host, and read `isatest` only as a
  correctness check.

  Which leaves a real question, not yet answered: whether the IR path
  should gate on `fetch_guard` at all. It was inherited from the x86-64
  backend, which declines PMP and paging because it implements neither
  -- but the IR path's memory operations go through `rv_ir_load` and
  `rv_ir_store`, the same checked accessors the interpreter uses, so PMP
  is enforced either way. Fetch permission is the part that would still
  need doing. Do not just relax it.
- **A capability query is worth nothing to a backend that cannot emit the
  fallback.** `emu_ir_can_lower` exists so a frontend can turn an
  operation a host lacks into a helper call rather than a declined
  block. The Thumb-2 IR backend answers it honestly -- it declines
  FMIN/FMAX, the comparisons, the conversions -- and then declines
  `EMU_IR_HELPER_TRAP` as well, so every one of those answers costs the
  whole block anyway. The mechanism is a no-op there.

  It presented as a *perfect* null result: flashing the board after
  wiring the frontend to emit floating point gave `xlat 170` and
  `interp 14700`, identical to the previous run to the digit, with the
  test still passing 296/296. Identical numbers are not "no regression",
  they are "the code never ran" -- and on the host the same commit moved
  an F architecture test from 452 interpreted to 275. Two hosts
  disagreeing that completely is the tell.

  Lowering `EMU_IR_HELPER` and `EMU_IR_HELPER_TRAP` on Thumb-2 is the
  fix and is not hard: r0 the cpu, r1 and r2 the arguments, `t2_call`,
  then compare and take the existing conditional exit -- the same shape
  as the LOAD and STORE calls already beside it.
- **A guest-register cache in r8-r10 was tried and is 15.5% slower.** Reads per
  block said it should win; it did not, because a cached read is `MOV` where an
  uncached one is `LDR` -- one instruction either way -- while write-through
  adds an instruction per write and three more registers hit every PUSH/POP.
  Do not retry without a cost model, not just a frequency count.

  **The cost model exists now, and it says no on both hosts.**
  `EMU_JIT_HOT_REG_STATS` had been an option *nothing read* -- declared
  in CMakeLists, defaulted in `rv_config.h`, consulted nowhere -- so the
  histogram two documents called "the thing that would answer it" had
  never been written. Written, over the IR after the optimiser, so it
  measures what a backend actually has to emit: **88-93% of (block,
  register) pairs are referenced once or twice**, and pinning costs an
  entry load and an exit store, so it breaks even at two. Only 7.4%
  (CoreMark), 11.5% (Dhrystone) and 19.1% (bench) can pay at all.

  **What survives is writes, 1.5-2.2 to one** -- which is precisely the
  traffic a cache cannot help, and is why the Thumb-2 attempt lost.
  `pass_reg_traffic` has already taken the redundant reads; what is
  left is stores a short block must make before it exits. There is no
  small hot set either: the busiest register is 9-15% and the top eight
  reach 46-69%. Full table in
[`docs/performance.md`](performance.md#what-the-50x-was).

  Two things about the instrument, both this file's own rules again.
  **It reported `x0` as the busiest register in every guest** at 19-24%
  of references -- a GET of x0 survives the passes deliberately and
  every backend answers it with a constant, so a quarter of the
  histogram was a bucket that cannot be optimised, and a pinned x0
  would have looked like the obvious first move. Check that a
  histogram's buckets hold only the thing you are looking for, not just
  that they can represent it. And it is weighted **per translation, not
  per block entry**, which is stated in the header: that cannot rescue
  a negative result, because benefit and cost both scale with entries,
  but it would have to be fixed before believing a positive one.
- **`-Os` is 33% smaller and 8.8% slower** on the F446. The ART accelerator is
  not the binding constraint, so the code-density argument does not pay. Use
  `MinSizeRel` only when flash is actually scarce.
- **The JIT's block dispatch is already cheap.** The prologue is `PUSH {r4-r7,lr}`
  plus a `MOV`, and the hash lookup is a shift, mask, load and compare -- a
  last-block cache in front of it measured 1.2% slower. What is left in block
  entry needs chaining across loop back edges, not micro-optimisation.
- **Sdtrig costs the interpreter 14.8 cyc/insn and PMP 3.2** -- 46% together,
  measured by compiling each out. Hoisting the `trig_active` load into a local
  made it *worse*; the cost is the `TRAP` call site in the fetch sequence, not
  the load. Adding anything to the fetch or access path is paid by every
  instruction whether the feature is used or not, so measure the interpreter
  after doing so, not only the JIT.
- **`emu_fault_t` and `rv_exc_t` are both `uint32_t`, and the compiler will
  not tell you when you mix them.** Splitting the bus out of the RISC-V
  frontend changed its success value from `RV_EXC_NONE` (0xFFFFFFFF) to
  `EMU_FAULT_NONE` (0), and every unconverted `!= RV_EXC_NONE` then read
  *every successful load* as a fault returning cause 0, i.e. instruction
  address misaligned. The guest ran 200k instructions and printed nothing.
  Grep for the call, not for the constant: `emu_bus_read|emu_bus_write|
  emu_bus_fetch16` has fifteen call sites and enumerating them is the check.
- **A failed flash leaves the previous firmware running, which is worse
  than a failed build.** `probe-rs` could not attach -- "Connecting to
  the chip was unsuccessful / Timeout occurred during operation" -- and
  the next test then exercised the *old* image while looking like it
  exercised the new one. The board reports a plausible result, so the
  conclusion is "the change does not work" about a change that was never
  loaded. This firmware never idles: it runs a guest flat out and parks
  in `__WFI` with interrupts arriving, so the debug port is contended
  from reset onwards and a plain attach races it.
  `--connect-under-reset` costs nothing on an idle board and is the
  default in both `flash` targets now. Two full debugging rounds went
  into the network stack before anyone read the flash log.
- **A failed attach can silence a *different* board, and it reads as a
  firmware regression.** The entry above is about the flash that does
  not take; this is about what the attempt costs everything else.

  Two probes were plugged in. `make flash` hung, because `EMU_PROBE` was
  empty and `probe-rs` was waiting for an interactive choice it could
  never get through `USES_TERMINAL` -- so the first attempt burned six
  minutes producing nothing. Naming the probe by serial got past that
  and then failed to attach twice, under reset and without. After those
  two failures the F746's ST-LINK **dropped off USB**: `/dev/ttyACM1`
  vanished and the probe re-enumerated with a new device number.

  From then on the **N6** printed nothing. Not the guest, not the
  banner, not the one line its board prints before any guest exists --
  a board that had been running Linux to userspace an hour earlier, on
  firmware whose console path nothing had touched. Every run after that
  looked like a firmware regression, and there were fresh commits to
  blame it on.

  **Read the peripheral before suspecting the code.** Over gdb, in one
  session: `HAL_UART_Init` returns `HAL_OK`, `CR1` is 0xD (UE, TE, RE),
  `BRR` is 217 for 921600 on a 200 MHz PCLK2, `ISR` has TEACK and REACK,
  and the console pins come out of `HAL_GPIO_Init` with
  `MODER 0xFFFFEBFF` and `AFRL 0x07700000` -- PE5 and PE6 on AF7,
  exactly right. A UART that is configured, enabled and muxed while
  nothing arrives is a *wire* fault, and the registers say so in about
  four minutes.

  **What settles it is a worktree, and nothing else can.** Build the
  firmware from a commit before the changes, in a `git worktree`, and
  run it on the same wire: equally silent clears every commit at once.
  This file already says a worktree at a named commit is the only
  version of a before/after comparison that cannot lie; here it is the
  only version that can exonerate one. Guessing from the diff cannot,
  because the diff *did* touch that board's start-up.

  A replug fixed it. **And it happened again an hour later, from
  ordinary use** -- no failed flash that time, just a run of
  ST-LINK_gdbserver load-and-detach cycles, after which the same board
  went silent again and a replug restored it. So the trigger is not
  "a failed attach" but *attaching repeatedly*, which is what debugging
  a board consists of.

  Treat it as a consumable: when the console stops and the firmware did
  not change in a way that could explain it, replug before doing
  anything else.

  **Or check which board you are listening to.** With the F746 and the
  N6 both attached, a few failed OpenOCD attaches made the F746's ST-LINK
  re-enumerate and the two `ttyACM` numbers *swapped*: a known-good
  firmware then "printed nothing" on `/dev/ttyACM0`, which was the N6.
  Open consoles by `/dev/serial/by-id/...`, never by number. The cost of being wrong about that is thirty seconds;
  the cost of being wrong the other way was most of a session. And set
  `EMU_PROBE` when more than one probe is attached, which is what
  started the first occurrence.
- **`if(TARGET ...)` only sees targets already defined.** The firmware
  asked `if(TARGET guest-${RV32_GUEST})` from a directory added *before*
  `tests/guest`, so the answer was always no and every configure warned
  that the link would fail. It never did -- `guest_image.S` carries an
  `OBJECT_DEPENDS` on the staged files, which is the dependency that
  matters. A warning that is always wrong is worse than none: it is the
  one that teaches you to skip reading them, and it was still being
  printed while a real problem was being hunted.
- **lwIP ships a `CMakeLists.txt`, unlike the Cube packs, and its
  `Filelists.cmake` opens with `include_guard(GLOBAL)`.** So
  `FetchContent_MakeAvailable` configures it as a subdirectory, that
  include runs first, and the project's own `include()` of the same file
  silently does nothing -- every `lwip*_SRCS` comes out empty and the
  library is built from whatever was named explicitly. Here that was one
  file, and it presented as a hundred undefined references to functions
  whose sources were plainly sitting in `_deps`. `SOURCE_SUBDIR` naming
  a directory that does not exist is the documented "populate, do not
  configure".
- **Text and SLIP cannot share a wire, so the handover has to be
  one-way and announced.** `emu_net_init()` gives the UART to the IP
  stack and never takes it back; the last two lines it prints are
  whether the stack started and what address to telnet to. Framing
  around the text instead would make a corrupted stream
  indistinguishable from a working one, and the failure that produces --
  a board that never answers a ping -- says nothing about why. The cost
  is real and worth stating: after the handover the firmware has **no
  channel to report its own failure on**, so anything that breaks the
  stack breaks the only way of hearing about it.
- **At 921600 the UART must be interrupt-driven or the protocol cannot
  work at all.** A byte lands every 10.8 us, this family's USART holds
  exactly one, and the run loop reaches the port once per guest slice --
  thousands of instructions apart. Polling loses most of every frame.
  The two families differ in how an overrun is dismissed (F7 writes
  `ICR`, F4 reads `SR` then `DR`) and leaving `ORE` latched stops
  reception *permanently* rather than dropping one byte. Measured
  working: `rx drops 0` across a full `isatest` run.
- **The host end of the wire has two settings that fail silently, and
  both cost a day.** `slattach -s 921600` does not work: net-tools maps
  `-s` through a fixed table of `Bxxx` constants that stops short of it,
  and rather than falling back it fails the open outright -- `tty_open:
  cannot set 921600 bps!` -- so no interface is created. That one at
  least says so. The other does not: **slattach clears `CSIZE` without
  setting it**, so the line comes up at **cs5**, and five data bits
  against the board's eight means every frame misassembles and SLIP
  discards all of it. `stty raw` does not touch `CSIZE` either, so the
  obvious thing to try changes nothing.

  What makes it expensive is that the board looks broken and every check
  on the board passes. Pins, AF7, `RCC` enables, `BRR`, the PLL, even a
  breakpoint on `board_console_putc` showing it called with a real
  character -- all correct, while the host reads a dozen bytes of
  garbage. Two things nearly sent it further wrong: `TC` and `TXE` are
  **set out of reset**, so they never prove a transmission; and a byte
  count that does not change with the sampling rate is *not* a baud
  mismatch, which is what a mismatch would look like. `scripts/slip-up.sh`
  sets the line with `stty` before and after slattach and prints what it
  ended up with, because a mis-framed line is otherwise silent.
- **A firmware that has given its console away cannot report its own
  failure, so `fatal_halt` must not mask interrupts.** `emu_net_init()`
  hands the UART to SLIP, after which everything printed goes to a ring
  drained by telnet. Halting with `__disable_irq()` therefore writes the
  reason into memory nobody can reach: the board answers no ping, no
  telnet and no TFTP, and presents as a dead link. It halted with "could
  not build the guest address space" sitting in the ring, and the hour
  that followed went on the network. With the stack up, spin on
  `emu_net_poll()` instead -- nothing else runs, which is the point, and
  a client can still connect and collect the reason. This is the cost
  `emu_net.h` warns about, made concrete.
- **`build_address_space()` reads `g_img_*`, and main() was setting them
  afterwards.** That is what a run-time-replaceable image costs: the
  function used to read the `.incbin` symbols and so was correct wherever
  it was called from, and now it depends on two variables assigned
  thirty lines later. With them zero the ROM region is zero-length,
  `emu_bus_add` rejects anything under 4 bytes, and the firmware halts
  before its first guest instruction. Moving a value from link time to
  run time moves every reader of it into an ordering that nothing checks.
- **Rebuilding the bus drops the frontend's devices.** `start_guest()`
  begins with `emu_bus_init()`, which clears the region table, so a
  reload that did not re-add the CLINT and the APLIC would take them
  away from a guest that had them a moment earlier. Registering them in
  `main()` was correct only while the bus was built exactly once -- the
  same shape as the two above: code that was right when something
  happened once, left alone when it started happening twice.
- **A guest that cannot initialise itself is a core image, not a guest.**
  `.data` used to be installed by the *firmware*: the image was split at
  `__guest_ro_end` and `start_guest()` memcpy'd the writable half into
  the base of guest RAM before entry. It worked, and it put the guest's
  initialisation in the loader -- so an image could not be loaded as one
  blob and run, and the split it forced is the subject of the entry
  below, which cost three bytes wherever `.rodata` ended unaligned.

  `start.S` copies it now, from `__data_lma` to `__data_start`, the way
  any crt0 does. That needed a real LMA: the link script has a ROM region
  at `EMU_GUEST_ROM_BASE` and every output section is `AT> ROM`, so the
  load addresses accumulate there while the run addresses stay in RAM,
  and `objcopy -O binary` -- which lays out by LMA -- produces the same
  blob it always did.

  **The host had to grow the ROM window for this, and that is the
  portability point.** The firmware has mapped the whole image read-only
  at 0x2000_0000 since it existed, because a guest linked for
  execute-in-place reads its constants there; the host never needed it
  while the emulator installed `.data`. Without it a guest now faults in
  its own first loop, before it has anything to report with.

  **The host cannot prove this works, by construction.** It loads the
  whole blob into RAM, so `.data` is already at its run address and the
  copy is redundant -- a broken loop passes. The F746 is the test,
  because there the firmware zeroes guest RAM and nothing else: CoreMark
  came back with the same `crcfinal 0x72be` and `retired` moved 518,206
  to 518,250, the +44 being the copy. Zeroed `.data` would have changed
  the CRC.

  The `.ro`/`.rw` split still exists and its *purpose has narrowed*: it
  is now only a placement optimisation, telling the firmware where to
  stop serving flash and start serving SRAM, worth 140 KiB of 345 on the
  largest architecture tests. Nothing depends on it for correctness any
  more.

- **The guest image split was lossy for half the guests, and the comment
  claiming otherwise was load-bearing.** `guest_image.S` states that the
  `.ro` and `.rw` halves concatenate to the unsplit `.bin` "which the
  build checks". The build checked nothing, and it was false for two of
  four guests: `hello` came out 393 + 4 against a 400-byte binary. The
  `. = ALIGN(4)` that sets `__guest_ro_end` sits *between* output
  sections, so it moves the location counter without padding `.rodata`
  itself, and `objcopy -j .text -j .rodata` emits the section's own
  extent. The three lost bytes put `.data` below where the guest reads
  it -- and the guest runs anyway, on zeros, which is why nothing
  noticed. It bites only when `.rodata` happens to end unaligned:
  `coremark` and `isatest` are aligned by luck and were byte-exact. The
  `ALIGN` is now *inside* the section, and the build really does compare
  `cat ro rw` against the binary. **A comment asserting an invariant is
  where to look first when something downstream is three bytes wrong.**

  **The split itself is gone now, and that is the better fix.** It
  existed because the guest was linked entirely in RAM, so the firmware
  had to be told how much of the image was read-only in order to serve
  that much from flash. Linking `.text`/`.rodata` at
  `EMU_GUEST_ROM_BASE` and letting the guest's own `start.S` copy
  `.data` from `__data_lma` removes the question: flash is flash, RAM is
  RAM, an upload is one file and the exactness invariant has nothing
  left to be wrong about. **A fragile invariant is a prompt to ask why
  anything depends on it** -- this one had already survived being
  documented, being found false, and being given a build-time check.
- **`imm5 == 0` does not mean "no shift", and only `LSL` reads it that
  way.** ARM spends the otherwise-useless encoding on the amount `imm5`
  cannot hold: `LSR #0` **is** `LSR #32`, `ASR #0` is `ASR #32`, and
  `ROR #0` is `RRX`. So a shift by zero -- which RISC-V spells
  `srli`/`srai rd, rs, 0` and means as a move -- assembled as a shift
  by 32 and gave zero or a sign extension. Rewriting the type to `LSL`
  is the fix; *skipping* the emit is not, because `rd` and `rm` differ
  and the move still has to happen.

  Invisible to x86-64, whose `shr r32, 0` is a genuine no-op, and so to
  both host suites. The board found it: `I-srli-00` and `I-srai-00`
  shift by zero 17 and 16 times, and were the only two failures in
  39. This is the **second** defect in the same twelve-line function --
  the comment beside it records an imm3:imm2 split that came out as a
  shift by zero. An encoder whose wrong answers are other valid
  instructions needs its *boundary* values tested, not its typical
  ones; both bugs are at an end of the range.
- **`__WFI` stops the clock lwIP tells the time by.** `sys_now()` comes
  from `board_cycles()`, which is DWT CYCCNT -- a counter of *processor*
  cycles. The park loop waited in `__WFI`, which gates the processor
  clock, so the stack's notion of time nearly stopped: measured across
  29 seconds of wall time parked, lwIP's clock advanced **1.74 seconds,
  about 6% of real time**.

  Every timeout in the stack is slowed by that factor. It became fatal
  in TFTP, whose 10-second session timeout then needs ~3 minutes of wall
  time -- so a client killed mid-transfer wedged every later upload
  behind "Only one connection at a time" until the board was reset,
  which is how it presented and cost a whole debugging pass. A TCP
  retransmission or an ARP entry ageing out is equally late and would
  present as a mysteriously sluggish link rather than as a stopped
  clock. The park loop no longer sleeps while the stack is up; a
  free-running TIM would be the better answer if it ever needs to again,
  because a peripheral keeps its clock through Sleep where CYCCNT does
  not.

  Two things about finding it are worth keeping. **`sys_timeout()`
  asserts and then returns**, so a timer that fails to register is
  simply absent -- which is indistinguishable from one that is armed and
  never due, and sent the first diagnosis at `MEMP_NUM_SYS_TIMEOUT`
  (raised to +4 anyway, since running that pool to the edge is what
  makes a leak fatal). And **a watchdog gated on the wrong observable is
  a watchdog that never fires**: the first version keyed on this file's
  own `g_busy`, but lwIP refuses a request inside `tftp_recv()` before
  `ctx->open()` is ever reached, so whether the server is stuck is not
  something those callbacks can see. It sat silent through a board
  refusing every upload. Trigger on idleness, which is observable, and
  rebuild unconditionally -- an idle server costs a `udp_remove` and a
  `udp_new`, so it is cheaper to rebuild than to know whether you had to.
- **Flash programming has an alignment rule, and pbuf shape was hiding
  it.** Every TFTP upload to the F746 failed the moment the link became
  PPP, with `Error code 2: error writing file` at the client and
  `upload failed` on the board -- which is also what a *full arena*
  looks like, and that has its own recovery, so the obvious reading was
  the wrong one.

  One diagnostic settled it: `addr=0x080401de len=34 halerr=0x00000004`.
  PGPERR is a programming *parallelism* error, and the address is not
  word-aligned -- `FLASH_TYPEPROGRAM_WORD` requires 4-byte alignment on
  this part and programs nothing otherwise. 478 + 34 = 512, so a
  512-byte TFTP block was arriving as a **pbuf chain** and the write
  callback fired once per segment.

  **The bug was always there; SLIP's frames just happened to arrive
  whole.** A word-at-a-time loop starting from whatever address a
  network callback hands over is correct only by luck of segmentation,
  and changing the link layer changed the luck. Bytes until aligned,
  words while there are four, bytes for the tail -- byte programming is
  valid at any address and each byte is its own location, so a later
  call finishing a word this one started still programs erased cells.

  Two things generalise. **"Upload failed" naming no mechanism is why
  this looked like the arena**: the failure report now carries the
  address and the HAL error, because a refused program and a full arena
  need opposite responses -- retry never fixes the first. And **a
  transport change can surface a latent bug in code that does not
  mention the transport**; the flash path had not been touched, and
  `.itcm` was byte-identical between the two builds, which is evidence
  that the *change* was innocent and none at all that the *code* was.

- **A recovery path wired to one of two symmetric cases recovers from
  the one that does not happen.** The flash arena filling up is the
  *expected* failure -- there is no length in a TFTP request, so running
  out is how the end is discovered -- and the recovery is to erase and
  let the client retry. It was wired for the `rom` half only. The client
  sends rom then ram, so the transfer that runs off the end is almost
  always the **second**: the rom half still fits at the address
  `begin()` handed out. Every retry then re-sent a rom half that fitted
  and a ram half that did not, failing identically for ever, and the
  board needed a power cycle to take another image. It presents as a
  dead server rather than a full one -- three retries, three identical
  `error writing file`. Surfaced only by running the suite far enough to
  fill the arena, about twenty tests.

  Its neighbour is still open and has the same shape: lwIP's TFTP
  server keeps **one** session and never reclaims it, so a client killed
  mid-transfer wedges every later upload behind "Only one connection at
  a time is supported" until reset. The shim's 8-second backoff assumes
  the session ages out. It does not.
- **A reload that only the run loop can see never happens.** `g_reload`
  was checked between guest slices, which is exactly when a harness is
  *not* uploading: it runs a test, waits for it to halt and report, then
  pushes the next one. By then the run loop has exited and the firmware
  is parked in `__WFI`. Both transfers completed, the server said so,
  and nothing happened -- the most convincing kind of failure, because
  every visible signal is success. The park loop takes an image too now,
  and both paths go through one `take_uploaded_image()`.
- **An application timeout needs a slot lwIP does not reserve.**
  `MEMP_NUM_SYS_TIMEOUT` defaults to `LWIP_NUM_SYS_TIMEOUT_INTERNAL`,
  which counts the stack's own timers and nothing an application
  registers, so starting the TFTP server overflows it. The failure
  arrives long after the cause: the server comes up, announces itself,
  and the *first transfer* dies with `sys_timeout: timeout != NULL, pool
  MEMP_SYS_TIMEOUT is empty` -- a message about memory pools, while
  debugging a file transfer. Write it as
  `(LWIP_NUM_SYS_TIMEOUT_INTERNAL + 1)`; the macro is undefined at that
  point in `lwipopts.h` and expands later, which is the documented idiom
  rather than an accident.
- **The uploaded `.data` was being zeroed by the reload that installed
  it.** The writable half went straight into guest RAM, and
  `start_guest()` clears RAM beyond the image -- deliberately, so one
  test cannot pass on state another wrote. Both halves go to the flash
  arena now, back to back, which also makes an uploaded image identical
  in shape to the baked-in one. Most of the guests in the tree have an
  empty `.rw`, so the obvious thing to test an upload with cannot see
  this. **`coremark` is currently the only one that can** -- 24 bytes --
  and `hello`, which this entry used to name for its four bytes of
  `.data`, has none any more. Check `wc -c` on the `.rw` half before
  trusting an upload test; a guest with an empty one exercises the rom
  path twice and the bug not at all.
- **The gdb stub debugs the guest, and its split is the same one the
  tree already uses.** `src/emu/emu_gdb.c` is the RSP protocol with no
  ISA in it; a frontend supplies one `emu_gdb_target_t` saying how many
  registers gdb expects, in what order, and which is the pc. That order
  is not a choice -- gdb's `g` packet is a fixed per-architecture
  concatenation (rv32: x0..x31 then pc, 32-bit, **little-endian by
  byte**) and it does not ask. Getting it wrong yields an `info
  registers` that is plausible and entirely wrong, so check it against
  the board's own state dump rather than against itself.

  Three things in RSP that fail by hanging rather than erroring: the
  checksum is a modulo-256 sum of the body and gdb silently retries a
  bad one; `c` and `s` must **not** be answered until the guest actually
  stops, or gdb believes it halted where it already was; and Ctrl-C
  arrives as a bare 0x03 *outside* any packet, so a stub that only looks
  for `$` makes ^C do nothing at all.

  Breakpoints are a pc list, not a patched trap instruction. Patching is
  what real silicon needs and is wrong here twice over: the read-only
  half of a guest image is served from the board's flash, and a patched
  instruction is invisible to the JIT until the block is retranslated.
- **"Unimplemented raises RIE, which is a clean report rather than a
  silent wrong answer" was false for the whole life of the G4MH
  frontend.** A trap only reports if something catches it. A flat test
  guest has no vector table, so `G4MH_EXC_RIE` sends the pc to
  `RBASE + 0x60` -- which in a flat image is an ordinary instruction
  *inside the same function*, about twenty bytes further on. Execution
  carries on with the unimplemented instruction skipped and nothing
  written anywhere. That is precisely the silent wrong answer the design
  was meant to rule out, and it is worse than a hang because the guest
  keeps producing plausible output.

  It presented as arithmetic: `puthex` printed `1c 05 02 ff fc f9 f6 f3`
  where `31 32 33 34 61 62 63 64` was wanted -- an arithmetic sequence
  stepping by -3, which reads as a broken expression rather than a
  missing instruction. Three sessions went on bisecting the *expression*
  with single-purpose guests, ruling out the variable shift, the
  conditional select and the subtract direction, all of which were
  correct. What found it in one run was `-DEMU_ENABLE_TRACE=ON`: the pc
  jumped 0x52 to 0x60 without `retired` advancing, and an instruction
  that changes the pc without retiring is a trap, not an instruction.

  **Read the pc deltas in a trace, not the disassembly.** The
  disassembler prints `.short` for anything it does not know, which looks
  like a disassembler gap and not a decoder gap -- and it is
  independently behind the interpreter, so it also prints confident
  nonsense (`movhi` for a perfectly well executed `DISPOSE`). The trace
  is trustworthy about *addresses* and unreliable about names.
- **The forms a compiler emits are not the forms a manual chapter is
  organised around, and the hand-written tests all used the other one.**
  `SHR reg1, reg2` was implemented and `SHR reg1, reg2, reg3` was not;
  CC-RH emits the three-operand form for every `v >> n`. Likewise `DIV`
  was there and `DIVQ` -- which is *the same instruction* with a shorter
  cycle count, and is what CC-RH emits for `a / b` -- was not. Both slots
  differ from the implemented one by a single sub-opcode bit, which is
  exactly how they were missed: 0x080 against 0x082, 0x2C0 against 0x2FC.

  The general rule this repo already knows, in a new place: **an ISA that
  varies one bit of a sub-opcode to mean "and also write reg3" will not
  tell you when you implement one half of the pair.** Enumerate the slot.
  `scripts/g4mh-check-encodings.sh` answers it in one run and is how all
  six constants here were obtained -- including the confirmation that
  `CMOV`'s condition really is `(sub >> 1) & 0xF`, which only `cond=15`
  (sub 0x33E) can settle, because every smaller condition is consistent
  with the three-bit reading too.
- **The e200z7 frontend proved the rule above a second time, and the
  count is now G4MH 3, PowerPC 4.** It had 353 passing unit checks and
  had **never executed a program**; one 300-line assembly guest
  (`tests/guest/ppc/isatest.S`) found four defects in an afternoon.
  Full write-up in [`docs/frontend/ppc.md`](frontend/ppc.md); what
  generalises:

  - **A mode flag whose only writer is a unit test is not a mode flag.**
    `vle` defaulted to Book E and the sole assignment in the tree was a
    unit test reaching into the struct, so the whole 16-bit half of the
    interpreter was unreachable by any guest. Every `se_` test passed.
    Grep for the *writers* of a mode, not for its readers.
  - **Enumerate the slot, against the assembler** -- the same rule G4MH
    taught, and both holes here sat *between* implemented neighbours:
    `se_cmpli` between `se_addi` and `se_subi`, `se_bgeni` between
    `se_bclri` and `se_bseti`, `se_srawi` between `se_srwi` and
    `se_slwi`. And `e_add2i.` is XO 0x11, not the 0x10 the group's start
    suggests, so a guessed base shifts every entry by one.
  - **A two-bit field read as one bit aliases half the instructions onto
    the other half.** `e_bc`'s BO32 selects true/false/`bdnz`/`bdz`;
    only its low bit was read, so `e_bdnz` decoded as `e_bge` and a
    counted loop never terminated. Silent wrong answer, not a trap.
  - **Give the guest a vector table on day one.** All four defects
    presented as "runs to the instruction cap with no output", because
    with IVPR and the IVORs zero a trap vectors to address 0 -- the
    guest's own entry point. Each needed a trace build and a manual
    bisection. The guest now prints `TRAP at pc=...` and exits 99, which
    `objdump` turns into an instruction in one step. **This is the third
    time this file has recorded that lesson; write the handler first.**

    **Fourth time, on G4MH, and the table is worth more than the
    report.** Every CC-RH-built guest now carries a 512-byte vector
    table, and writing it immediately found *three wrong vectors in the
    emulator*: MIP/MDP at 0x30 where FETRAP lives, MAE at 0x60 where RIE
    lives, and the unknown-cause fallback at 0x90 where MIP/MDP lives.
    Each sent an exception to **another exception's handler** rather
    than to nowhere, which is the worst shape available -- the handler
    exists, so the guest runs it and carries on reporting the wrong
    cause instead of failing where the mistake is. Nothing in the tree
    could have seen it, because no guest had a table to see it with.

    Two things generalise past the vectors.

    **Read the vendor's own startup before writing your own.** The
    layout came from the U2B manual's table 3.106 *cross-checked against
    the vector table in Renesas' Y-ASK-RH850U2B board package*, and the
    cross-check is what caught the three. The package also documents a
    `SYNCI` after the reset branch (technical update TN-RH8-B0183B/E:
    without it the lockstep checker core reads an uninitialised
    register) -- a fact no manual chapter would have offered. It is
    proprietary ("no other uses are authorized"), so read it for facts
    and copy nothing.

    **A vector table is an instrument, and the obvious version cannot
    measure anything.** Every FE cause reaches the same reporting code,
    so a vector sent to the *wrong* slot prints identically to one sent
    to the right slot: the first version would have passed against all
    three bugs. Each slot now records **which slot it is** in r19 before
    branching, at a cost of 4 of its 16 bytes, and only then does
    reverting MDP visibly turn `#00000090` into `#00000030`. Same rule
    as the FP histogram and the coverage script -- check that the
    instrument can represent the difference before believing it.
  - **A test declared is not a test that can run.** `ctest` in a
    PowerPC-only tree queued three RISC-V tests, because they were gated
    on the guest *image* existing rather than on the RV32 frontend being
    compiled in -- the images build whenever the RISC-V toolchain is
    present, independent of the frontend. Found only by running `ctest`
    in a configuration nobody had run it in.
  - **An expectation written from the shape of a number will disagree
    with a correct implementation.** `0xFFFFFF9C / 7` is `0x24924916`;
    the test said `0x24924924`, a plausible repeating pattern, and was
    the last of 29 checks to fail once the emulator was right.
- **A barrier is worth nothing to an emulator that has no concurrency;
  an instruction-sync is worth correctness.** Asked whether G4MH's
  `SYNC*` should lower to host barriers, the split is three-to-one and it
  is about the execution model, not about cost. `SYNCE`/`SYNCM`/`SYNCP`
  order memory and exceptions, and every guest core here runs on the
  *one* host thread switched at a quantum -- the guest already has a
  total order over its own accesses, so a `DMB` or an `MFENCE` prevents
  no reordering that can happen. They stay no-ops until this grows
  threads.

  `SYNCI` is not a barrier. It says the guest wrote instructions, so a
  translating backend's blocks are stale, and **the host equivalent is
  not an instruction at all** -- it is discarding translations. RV32 has
  said exactly this since it was written (`FENCE` free, `FENCE.I` an
  invalidation); G4MH had neither and its JIT ran code the guest had
  replaced.

  **Every G4MH `CACHE` operation is the instruction cache** -- table 2.7
  is CHBII, CIBII, CFALI, CISTI, CILDI and nothing else -- so it means
  the same thing. It deliberately does *not* go through
  `emu_cache_ops_t`: that is for RV32's `cbo.*`, which is D-cache
  coherency with a real DMA engine and translates the guest address to
  the host line backing it. Maintaining a host I-cache for bytes the
  host is not executing would be a plausible-looking no-op.

  The two things that cost the time were both about the test, not the
  fix. **The obvious self-modifying-code test proved nothing twice.**
  It first patched an instruction at entry+2, which was never a *block
  start*, so the second entry compiled the already-patched bytes and
  both backends agreed. Then it forced the interpreter by assigning
  `g4mh_backend` before `load_and_run` -- and `emu_core_open` runs the
  frontend's init, which assigns the backend itself, so both passes ran
  the JIT and the test compared it against itself. A one-line probe
  printing `backend->name` and the translation count is what turned
  "passes" into "never ran". **When a test compares two backends, print
  which two it actually used.** The performance-counter test in the same
  file had the identical defect.

- **A device can accept every write and do nothing, and no register is
  wrong.** The first virtio guest spoke the legacy transport -- QUEUE_PFN,
  a guest page size, one page holding all three rings -- at a device
  that reports version 2. Every status write landed, the queue reported
  its maximum size, the feature words read back, and `QueueNotify` then
  did *nothing whatever*, because the device was reading ring addresses
  the driver had never set.

  The lesson is about what a register read can prove. Identity registers
  told me the device was there and wired; they cannot tell me the
  driver and the device agree about where the rings are. **The only
  thing that can is waiting for a completion** -- which is why the test
  asserts the used ring advanced and names the descriptor, rather than
  only that an interrupt arrived.

  Check the version before writing the driver. Both transports live in
  the same register block and differ by which offsets are real.
- **A suite passing is a statement about what it covers, and I checked
  the wrong two.** Placing `.tdata`/`.tbss` in output sections of their
  own put an *empty* `.tbss` before an `ALIGN(8)`'d `.tdata`, so
  `__bss_start` came out below `__data_end` and the start-up copied and
  zeroed overlapping ranges. Every guest that links `tests/guest/start.S`
  stopped running -- CoreMark, Dhrystone, bench, crypto -- trapping to
  an mtvec of zero and spinning silently.

  arch-test (378/378) and riscv-tests (77/77) passed throughout, and I
  ran both and believed them. **Their guests bring their own start-up
  and never link that script.** The guests that do link it are the ones
  nobody runs in a suite, so the one change that could break them was
  the one the suites could not see.

  The fix is to put `.tdata` inside `.data` and `.tbss` at the head of
  `.bss`: contiguous and in order, which the compiler needs because it
  addresses both from one base, and with the bounding symbols left in
  the sections that are actually copied and zeroed.
- **A failing build reads exactly like a passing A/B, and `grep -c`
  hides it.** Three bisection steps of the above measured a binary
  built before any of the changes, because `cmake --build ... | grep -cE
  ' error'` swallowed the failure and the stale `.bin` was still at the
  path the runner defaults to. Two of those steps pointed at innocent
  files.

  This file already says to `ls -la` the runner before believing a suite
  result. The same rule for a bisection: **assert the build succeeded
  before believing the run**, and check the artefact's timestamp moved.
  A step that cannot fail loudly is a step that will mislead quietly.
- **arch-test validates a machine against a *description* of that
  machine, so changing a default silently invalidates the description.**
  `RV32_MISALIGNED` became ON by default in 38a8fd1, for a good reason
  -- picolibc's word-at-a-time `strcmp` reads `lw` straight off an odd
  pointer -- while `tests/arch-test/*/{*.yaml,sail.json}` both declare
  `MISALIGNED_LDST: false`, "this core reports misaligned accesses
  rather than splitting them". From that commit the emulator was no
  longer the core its own config described, and the four `ExceptionsSv`
  tests failed with *"DUT generated too many traps"*.

  **Nothing said so for six days.** The suite kept reporting 378/378
  because `scripts/run-arch-test.sh` defaults to `build/host/emu-host`,
  which no other workflow rebuilds -- the stale-binary trap already
  recorded above, hit again and hiding a real regression rather than
  merely a stale pass. It surfaced only because the binary was rebuilt
  before a routine suite run; `ls -la` on it read September 9 against a
  September 15 tree.

  The script builds its own runner now, with the flag the config
  requires, in the same command as the tests -- so the two cannot drift
  apart and there is no path for a stale one to be used. `EMU_HOST`
  still overrides for bisecting.

  Three things generalise. **A build option that changes architectural
  behaviour has a second home** -- the DUT description -- and changing
  one without the other produces a failure that looks like an emulator
  bug and is a disagreement about what the machine is. **A suite result
  is only about the binary that produced it**, which is why "run both
  suites" is not enough on its own: riscv-tests passed 77/77 throughout,
  because its guests never make a misaligned access. And bisecting this
  took six steps of about a minute each, because the failing ELF
  self-checks and prints its own verdict -- **run the artefact directly
  rather than the harness around it** when a suite has one failing case.
- **Measure before attributing, even when the theory is good.** The
  host/guest instruction ratio on Quake is ~47, far above what a
  translated block should cost, and the obvious explanation was
  SoftFloat: this tree routes every FP operation through it unless a
  backend lowers it natively, and Quake is full of them. I said so.

  Dhrystone contains no floating point at all and measures **52.6**,
  worse than Quake's 46.6; Whetstone is the most FP-heavy of the three
  and measures **34.2**, the best. The theory is refuted in both
  directions by one run each, and the same numbers say the native FP
  lowering is working -- otherwise Whetstone would be the worst rather
  than the best.

  The instrument that settled it did not exist an hour earlier, which
  is the other half: a ratio nobody can see is a question nobody can
  answer, and the line that shows it took less time than the argument
  about what it would show.

  **The second conclusion was reasoning, and a later run broke it.** At
  ce02bd0 Whetstone is the *worst* of the three -- 26.06 against
  Dhrystone's 21.40 and Quake's 16.57 -- and its arithmetic is not the
  reason. Callgrind put 21.9% of its host instructions in the checked
  load: newlib's float constants sit in the read-only image, and the
  JIT inlines guest RAM and nothing else. The first conclusion, about
  SoftFloat, still holds, because Quake is still the cheapest. **An
  ordering of three totals cannot say which part of each total moved**;
  a profile split by function can.
- **A guest that runs is worth more than a suite that passes, when the
  suite shares an author with the thing it tests.** G4MH's unit tests are
  hand-assembled halfword arrays, deliberately not sharing an encoder
  with the interpreter -- and they still could not find any of this,
  because they exercise the encodings someone thought to write. One
  compiled 90-line C guest found three defects in a row: the three-operand
  shifts, then `DIVQ`, then `DIVH`. Run `docs/renesas`' CC-RH over
  something real before believing a coverage claim.
- **The G4MH interpreter was unreachable from the host, so "the JIT
  agrees with the interpreter" had never been checked.** `--jit` was
  parsed inside `#if EMU_GUEST_ARCH_RV32`, and `g4mh_ops_init` assigned the
  JIT unconditionally, so a G4MH-only build *rejected the option* and ran
  translated whatever was asked. Both backends now come from the host's
  choice, as RV32's already did. This matters more for G4MH than for
  RV32, which has three reference models to disagree with: here the
  interpreter is the only statement of what an answer should be, and a
  run that silently translated cannot be diffed against one that did not.
  The first thing the fix bought was evidence, and it was the useful
  kind -- both backends produced the *same* wrong bytes, which is what
  said the defect was in shared semantics and not in the translator.
- **`emu_ir_jit.c` defines both frontends' backends from one macro, and
  it lived in the RV32-only source block.** So a G4MH-only tree left
  `g4mh_backend_jit` undefined against a frontend that referenced it
  unconditionally -- a link error, which is the good outcome. It is in
  the shared block now with the two host emitters, all of which guard
  themselves on the host they emit for. The rule: **a file whose contents
  are selected by host belongs beside the other files selected by host,
  not under whichever frontend happened to need it first.**
- **A threshold field that counts what is *allowed* is off by one from
  one that counts what is masked, and both readings look right.** G4MH's
  `PLMR.PLM` and `PSW.EIMASK` are the number of acceptable priorities:
  `p < value`, so `PLM = 1` accepts priority 0 alone and `PLM = 0`
  accepts nothing. Reading them as "mask `p <= value`" -- which the
  prose "masks the interrupt whose priority is lower than or equal to
  the set value" invites -- is wrong at every level and admits priority
  63, which the architecture never acknowledges. The manual's own value
  table is the thing to read, not its sentence.

  The same change had to be made in **two** places, because this
  frontend keeps a separate copy of the run loop's interrupt check for
  the JIT. That is now the second time (FE delivery was the first), so
  the entry below is not a one-off: **grep for the other copy before
  believing an interrupt change is done.**
- **The G4MH JIT has its own interrupt path, so anything added to the
  interpreter's is absent from it.** `g4mh_jit_take_irq` is a separate
  copy of the run loop's interrupt check. Adding FE-level delivery for
  the TPTM to the interpreter left the JIT -- which is the *default*
  backend -- taking none at all. Exactly the performance-counter defect
  one entry up, found within the same week, and the reason the test
  caught it is worth more than the fix: it asserts the **cause
  register**, not that a handler ran. The zeros between a flat guest's
  vectors run through to whatever comes next, so an unrelated exception
  lands on the same handler and sets the same register. Three earlier
  versions of that test passed against three different bugs -- a
  misaligned word store to a halfword register, `RESBANK` written where
  `DI` was meant, and PSW.ID masking the channel -- each of which
  vectored somewhere and fell through to the handler being watched.
- **A test that is timing-dependent will eventually fail against a
  correct implementation, and be believed.** G4MH's cross-core
  reservation test assumed core 0's `SNOOZE` handed the quantum over in
  time for core 1's store to land *between* the `LDL.W` and the `STC.W`.
  At a four-instruction quantum core 1 got to its store first, so the
  reservation was taken afterwards and `STC.W` correctly succeeded --
  and the test reported the emulator broken. Two flags in the guest make
  the order explicit, and it now runs at quanta 1, 4 and 64. **If a
  multicore test does not pass at every quantum, it is testing the
  scheduler.**
- **`#if PE_COUNT > 1` tests had never run**, the default being 1 --
  which is now the fourth instance in this file of a capability nobody
  exercised (VLE mode, the IMR register, the RISC-V JIT off ARM, this).
  The first run of them found three defects. **When a feature is behind
  a count or a flag, build the other value in CI or accept that it does
  not work.**
- **A design note saying "raise it to 24" is not a raise.**
  `docs/host/g4mh/multicore.md` had said exactly that about
  `EMU_MAX_REGIONS` since the multicore design was written; nothing did
  it, so `-DG4MH_PE_COUNT=3` failed at start-up with *"could not bring up
  3 g4mh cores"* -- a message about cores, for a full region table, which
  sent the investigation at the scheduler. The default is computed from
  the PE count now and the runner prints the region count beside the
  failure. Prose that tells a future maintainer to change a constant is a
  constant that will not be changed.
- **A test guarded by `#if` on a build constant can assert nothing, and
  the run still says it passed.** The MPU's out-of-range MPIDX guard is
  unreachable at 32 entries -- the field is five bits, so every value is
  a valid entry -- and the first test for it was wrapped in
  `#if G4MH_MPU_ENTRIES <= 31`, which is *false* at the default. It
  compiled to nothing. The A/B that should have caught it reported
  **0 failures**, which is the same signal as "the fix does not matter"
  and had to be chased.

  The second version ran, in a `-DG4MH_MPU_ENTRIES=8` build, and still
  passed with the guard removed -- because it checked one neighbour and
  the corruption landed on another: `mpla[N]` off the end of its array
  lands on `mpua[0]`, and the test read back `mpla[5]`. **When asserting
  that something does not corrupt state, snapshot all of it**, not the
  one field the bug seemed likely to hit. Third version: 2 failures.

  Two rules. **A conditional test is a test you have to prove compiles
  in some configuration you actually run**, and if that configuration is
  not the default, run it. And an A/B returning 0 failures means the
  test did not execute at least as often as it means the code was
  already right.
- **When a manual says two registers are views of one thing, hold one
  thing.** G4MH's INTC kept `eic[]` and `imr[]` as separate arrays, and
  the manual is explicit that IMRm "is an aggregation of the EIMK bits
  from the EIC registers" and that a write to either is reflected in the
  other. Two stores of one architectural bit went the way they always
  do: `imr[]` was written by the guest, **never read when choosing a
  channel**, and reset to 0 against an architectural FFFF_FFFFH -- so
  masking through IMRm did nothing and unmasking through it skipped the
  host-line callback. Same for EEICn, which is EICn with six priority
  bits instead of four and was returning zero.

  The tell was there to be read: a register the code *stores* and never
  *consults* is either dead or a bug, and grepping for the reads of
  `imr[]` finds nothing. **Grep for the readers of every field you
  store.**

  It also cost a real defect at the boundary: IMRn is at
  `+1000H + 04H*n` for n = 1..31, so offset 0x1000 is IMR0's slot and
  belongs to INTC1 -- biasing the index to make 0x1000 mean IMR1 aliases
  every register onto its neighbour. Written, caught by re-reading the
  address line, and now covered.
- **A replace-by-range edit deletes whatever else was in the range, and
  checking that your new text landed does not check that.** Rewriting one
  entry in `docs/TODO.md` as `s[:start] + new + s[end:]`, with `start`
  and `end` found by searching for two markers, removed **99 lines**
  between them -- the whole virtio section, written and committed the
  same day. Every check afterwards passed: the new text was present, the
  file was still there, the commit succeeded. Nobody greps for what they
  did not intend to write.

  Two habits. **Replace the smallest unique string, not a span between
  markers** -- an exact-match replace of one block cannot swallow a
  neighbour. And when a span really must go, **assert the shape**: line
  count before and after, or a `grep -c` of a word that must survive.
  `git show <commit>:<file> | wc -l` against the working copy takes one
  command and is the only thing that would have caught this.

- **`git checkout -- <file>` discards uncommitted work, and there is no
  undo.** Used it to unwind a one-line A/B and lost an entire
  uncommitted rewrite of `g4mh_intc.c`; the build then reported success
  because the *test binary* was stale from the A/B build, so the failure
  looked like the fix not working rather than the source being gone.
  **Copy the file to the scratchpad before an A/B and restore from
  that**, and never point `git checkout` at a file with uncommitted work
  in it.
- **A `default:` that declines is a list a new operation falls off,
  silently.** Adding the immediate ALU forms to the IR meant touching
  three such lists per backend -- `lower_one`'s switch, `emu_ir_can_lower`
  and Thumb-2's `bisect_allows` -- and missing any one of them costs the
  whole block, because a declined operation is not translated badly, it
  is not translated at all. Missing `bisect_allows` alone took the F746
  from 171 blocks and 14,693 interpreted instructions to 144 and
  **37,634**; missing the lowering on x86-64 took CoreMark from 350
  blocks and 23,133 to 208 and **423,764**, 82% of the run. Every test
  passed each time, because declining is *correct*: it is a
  correctness-preserving way to have no JIT, and no test of correctness
  can see it.

  The two backends also answered `emu_ir_can_lower` opposite ways --
  x86-64 `default: false`, Thumb-2 `default: true` -- and emu_ir.h calls
  answering true a promise. Thumb-2 was promising ROTL, ROTLI and the
  four value bit operations, all of which its `lower_one` refuses. It
  cost nothing while only frontends asked, because they ask about the FP
  class; it stopped being free the moment an IR pass started asking.

  **What caught all of it was reporting the counters.**
  `emu_ir_opt_stats_t` had no reader at all -- the one caller passed NULL
  -- so a pass that never fires and a pass that does not pay were
  indistinguishable. Before adding an optimisation, make its effect
  observable; the fix is `emu_ir_opt_totals`.
- **`EMU_JIT_CODE_BYTES` reached only the translator that no longer
  exists.** It fed `RV_JIT_CODE_SIZE`, and the IR backend that replaced
  the hand-written one sizes its static buffer from
  `EMU_IR_JIT_STATIC_BYTES`, which nothing set. So the knob this file
  describes as dominating JIT performance did **nothing** for years of
  commits: `-DEMU_JIT_CODE_BYTES=32768` reported `code 1728/12288` and
  figures identical to the digit, which is the null result this file
  says to distrust. Wired up, `bench` on the F746 went 1,185,619,446
  host cycles to 181,029,971 -- **6.55x** -- because at 12 KB every
  translation evicted another and the working set is 26,828 bytes. The
  default is 32 KB now. **When a subsystem is replaced, grep for the
  readers of the options that configured the old one.**
- **A `memset` that is one line in a function that moves does not move
  with it.** Unifying the two runners' bring-up left guest RAM unzeroed
  on the board, and the guest did not fail -- it produced *nothing*, on a
  board whose console had already been handed to PPP, so there was not
  even a message to read. The same restructuring dropped `emu_uart_init`
  the same way, and that one failed two ctest cases with no output at
  all. Both are part of bringing a guest up, so both live in
  `emu_session_start` now where a caller cannot forget them.
- **The macro that builds both IR backends has now dropped three hooks,
  and each was invisible until something needed it.** `.sync` was the
  first (I-cache maintenance, NULL for both hosts with a comment that
  was true only for x86-64). `.after_interp` is the third, and it is the
  one that mattered most: the frontend supplied it, `emu_ir_frontend_t`
  declared it, and the macro never forwarded it into `emu_jit_ops_t`. So
  `jit_gen` -- the generation key carrying frm, `mstatus.FS` and
  `vm_gen` -- was only ever sampled in `bind`, **once per run slice**,
  and every staleness protection this file describes at length was inert
  on the IR path. A block could outlive what it baked in for a whole
  budget.

  Nothing failed, because the window is small and the guests that would
  notice were the ones the JIT declined to run. It surfaced only when
  the JIT was allowed under PMP and a test written for exactly that
  case -- isatest's `pmpx-exec-noeffect`, which runs code once to get a
  cached block and *then* protects it -- reported that the store had
  run inside a no-execute region.

  **When a struct is filled by a macro, the missing field is invisible
  at both ends**: the frontend sees its hook assigned, the framework
  sees a NULL it is designed to tolerate. Grep the macro for every
  member of the struct it builds, not the callers for the hook.
- **A flag says a feature is on; it does not say what the feature
  says.** `pmp_active` was in the generation key's inputs by way of
  `fetch_guard`, and the PMP *configuration* was in nothing -- so arming
  a no-execute region over an already-translated block left the block
  runnable. This file already states the rule for `satp` versus the
  mappings and for `pmp_active` versus the bounds; the third instance
  is that a translator which checks a permission has to invalidate on
  the permission changing, and the counter for that belongs on the CSR
  writes that alter an entry, not on `rv_pmp_refresh` -- which is also
  called on every privilege change and would flush thousands of times a
  second under an operating system.
- **Identity and invalidation are different questions, and conflating
  them costs the whole cache.** Privilege and address space decide what
  a block *is for*; changing them does not make existing blocks wrong.
  Put them in the generation and every trap, return and context switch
  flushes everything -- 129,293 flushes and 952,308 translations across
  one Linux boot, which made the JIT slower than no JIT. Put them in
  the block's key and blocks from every world coexist. The key must be
  exact rather than hashed, or a block can be entered under a context
  it was not built for; and it must be mixed into the *hash* as well as
  compared, or every context collides in one bucket and lookup walks
  the chain.

  **Second instance, in the same two functions: the FP unit's
  state.** FS off-ness and frm were in `rv_ir_gen_key`, directly
  below a comment stating the rule they broke. The argument for it was
  that "trap entry does not touch FS", which is true of the hardware
  and false of the guest: Linux clears `sstatus.FS` in its trap handler
  and restores it before `sret`, so every system call from a process
  that had used a float flushed twice. Booting a root filesystem,
  **21,949 of 22,126 flushes** were FS, the cache held a median of 438
  blocks against ~7,000 while the kernel booted, and a 15-minute run
  never reached the login prompt.
  Moved to the context, which had to widen to 64 bits because satp and
  the privilege fill 32. **When a key is full, the next thing that
  belongs in it goes into the other key**, and that is the moment to
  widen rather than to reason about why the other key is acceptable.

  The framework test that guards the width (`test_blocks_are_per_context`)
  catches a 32-bit context anywhere on the path from `hot.context` to the
  table -- 5 failures -- and **does not** catch a truncation in lookup's
  compare alone, because the hash still sees both words and the two
  contexts never share a bucket. That is written down in the test rather
  than papered over: catching it needs two contexts that collide in the
  hash, which means copying the hash into the test.
- **A capability macro that depends on include order is worse than no
  macro.** `G4MH_HAVE_JIT` was defined in `g4mh_cpu.h` from
  `EMU_HOST_JIT_X86_64`, which `emu/emu_jit.h` defines -- and
  `g4mh_frontend.c` included `emu_jit.h` on the line *after* `g4mh_cpu.h`.
  So the header saw the macro undefined, declared no backend, and the
  frontend quietly ran interpreted while every build succeeded. Two unit
  tests caught it only because they assert the translation counter moves.
  A header that tests a capability must include whatever defines it.
- **A measurement is only as good as the instrument, and this tree's
  disassembler has no FP.** Asked whether host-FP lowering in the JIT
  was worth building, the honest first step was to measure how much FP
  a guest actually executes -- so a trace of Whetstone was histogrammed
  by mnemonic. It reported **zero** floating-point instructions, which
  reads as "there is nothing to accelerate, do not build it".
  `rv_disasm` simply does not decode OP-FP: every one of them printed
  as `illegal`. In the hard-float build that was **30,000 of 50,000
  sampled, 60%**. The instrument said zero and the answer was most of
  the window.

  Two rules. **Check that the histogram's buckets can represent the
  thing you are looking for** -- a category that is structurally
  unreachable reads exactly like a category that is empty. And the
  disassembler is *not* a decoder: this file already records it
  printing confident nonsense for G4MH, and here the same gap turned
  into a performance conclusion that would have closed the question
  the wrong way.
- **`char` is signed on x86 and unsigned on ARM and RISC-V, and code
  written for the first stores negative numbers in it.** DOOM's
  `ticcmd_t` keeps movement as `char forwardmove` and `char sidemove`,
  so on this target -25 became 231 and -24 became 232: the opposite
  direction at roughly ten times the speed. `-fsigned-char`.

  **It presented as input being mis-mapped, and cost three layers of
  fruitless reading on that theory** -- SDL scancodes, the SDL-to-evdev
  table, the evdev-to-DOOM table -- every one of which was correct. What
  settled it in one run was asking the guest what it had actually
  received: LEFT arrived as 0xac, ALT as 0xb8, RIGHT as 0xae, each press
  cleanly paired with its release. Reading the code proved nothing; one
  line of logging from inside the guest proved everything.

  The tell was there from the first report and was not read: **forward
  and strafe-right worked perfectly** while back and strafe-left were
  reversed *and* fast. A wrong lookup table does not get half its
  entries right, and "same axis, opposite sign, much faster" is what a
  lost sign bit in an 8-bit field looks like. When half of a symmetric
  thing works, suspect arithmetic rather than mapping.
- **Semihosting must not outrank a guest that brought its own kernel,
  and when it does it imitates success.** `emu_guest_syscall` answers
  `write` and `exit` for bare-metal guests; the interpreter consulted it
  for *every* ECALL, at any privilege. So a Linux process calling
  write(2) -- which traps from U-mode -- was answered by the emulator,
  and the kernel never saw the call. M-mode only now: an S-mode ECALL is
  an SBI call and belongs to the firmware.

  Every symptom said "working": the hook returns the length it was
  given, so write() reported every byte written; it ignores the
  descriptor, so `write(-1, ...)` succeeded too; and it reads the buffer
  with a **physical** bus access, which under Sv32 is not where a user
  pointer points, so the read faults on the first byte and prints
  nothing. Userspace was mute while every call returned success.

  **Four correct deductions from a lying instrument.** The transmit
  interrupt was ruled out by counting (requested 3 times a boot, all
  start-up probe), the tty layer by going round it (/dev/kmsg behaved
  identically), an early exit by burning 85 seconds of guest time, and
  process-context printk by a `pr_emerg` in `do_group_exit` that
  printed perfectly. All four were sound and all four were about the
  wrong thing.

  What broke it was **testing the instrument**, which this file already
  demands: `write(-1, buf, 29)` must return -EBADF, and returned 29. The
  contradiction it had been producing -- "the write succeeds" against
  "the kernel function it must go through is never entered" -- is the
  shape of a lying instrument, not of a strange kernel. When two
  measurements cannot both be true, suspect the thing doing the
  measuring before the thing being measured.

  A corollary about reading a disassembly: init's syscall wrapper
  compiled *correctly* -- `bltz a0` right after the `ecall` -- so the
  wrapper was exonerated by inspection and was still reporting a wrong
  answer, because the wrongness was a whole layer below it. Reading the
  code proved the code; only running it proved the behaviour.
- **Half of a Linux boot was one instruction, and the counter that
  would have said so was three layers down.** A third of the guest's
  instructions were interpreted, which reads as "the translator refuses
  a lot of this kernel". It refuses **one thing**: `rdtime`, executed
  **335,195,899 times** in a 2e9-instruction boot -- 99.2% of all CSR
  accesses -- because the kernel polls it in delay loops. Lowering
  *reads* of `time` took the boot from 137s to **80s**, halving both
  interpreted instructions (674.6M to 358.1M) and block entries (685.8M
  to 366.6M).

  **Getting there took three instruments, each refuting the last.**
  `declined` said translation attempts were 99.7% of interpreted
  instructions -- true, and the negative cache that fixed it bought
  1.42x. Then a histogram of *why* blocks declined said SYSTEM was
  90.8%, which reads as trap-entry CSR churn. Only a histogram of
  *which CSR* showed it was a single counter in a spin loop. Two of my
  three readings along the way were wrong, and each was wrong because
  the bucket was too coarse to distinguish the cases.

  The same run settled a hypothesis worth keeping dead: `fetch` failed
  **once** in the whole boot, so the translator's page walk is not
  stricter than the interpreter's.

  **Why the fix is three lines of conditions rather than "lower CSR
  access".** The translator declining SYSTEM is a *designed* invariant,
  not an omission: it is what makes the interpreter fallback the single
  place frm, `mstatus.FS`, the PMP configuration and satp can change,
  and therefore the only place the generation key has to be
  re-derived. Lowering a CSR *write* breaks it, and the failure is the
  staleness class this file has five entries about. So: reads only
  (CSRRW always writes); `time` and `timeh` only -- **not `cycle` or
  `instret`, which a block cannot read correctly at all**, because it
  accumulates retirements and commits them at the end, so a mid-block
  read sees a stale count; and HELPER_TRAP rather than HELPER, because
  reading `time` below M faults unless counteren allows it and
  counteren can change under a block.

  The general lesson is the one about dynamic frequency, in a new
  place: **ask which instruction, not which class.** "SYSTEM is 90.8%
  of declines" and "one counter is 99.2% of CSR executions" point at
  completely different fixes, and only the second is true.

- **A translator asked the same question 636 million times.**
  `declined` -- a translation attempt that produced nothing -- was the
  largest single term in a Linux boot: 636.8M against 638.7M
  interpreted instructions, **99.7%**, because the dispatch loop asked
  at every pass. Why a pc declines is a property of the code there, so
  the second answer costs what the first did and *is* the first.
  Remembering refusals, keyed on (pc, context), took the boot from
  210/207s to 148/146s -- **1.42x** -- with `translations` unchanged at
  ~1.025M across 134,860 flushes, which is the number that says nothing
  legitimate was suppressed.

  Invalidate with an epoch bump, not a memset: every path that can
  change the answer reaches `emu_jit_flush`, and that runs 129,285
  times a boot, so clearing the table there would add a cost
  proportional to the one being removed. Do not remember an *overflow*
  -- nothing is wrong with that pc, and conflating the two is the
  three-outcomes defect this file already records twice.

  **The counter was sitting in the stats line for months.** It was
  printed, it was documented as "the JIT attempts a full translation
  before almost every interpreted instruction and gets nothing back",
  and the figure quoted beside it was a guess (~230M) that nobody had
  re-counted. The fix is small; what was missing was reading the number
  that was already there.

  And the *test* for it found two defects in the fix, both of which
  passing-looking work would have shipped:

  **A stub-driven test asserted nothing at all**, because `emu_jit_run`
  hands the whole budget to the interpreter when no code buffer is
  installed. Ten checks failed at once -- and only because they were
  equalities. `declined` staying *small* is exactly what a JIT that was
  never entered produces, so a bound would have passed.

  **A direct-mapped table masking the low bits collides
  systematically.** `(pc >> 1) & (SIZE - 1)` reads bits 1..10 only, so
  any two pcs 0x800 apart evict each other -- which is every pair of
  declined addresses at the same offset in different pages, i.e. the
  shape guest code has. Multiply and take the *high* bits so every
  input bit reaches the slot. Two addresses 0x1000 apart caught it;
  typical ones would not have.

- **A short block still beats interpreting, so refusing one is a loss.**
  Lowering FENCE took Linux block entries from 100M to 180M, because
  instructions that had been interpreted started landing in
  one-instruction blocks -- and a dispatch is ~80 cycles. The obvious
  conclusion was to refuse blocks below some length and let the
  batched fallback take them. Measured on Dhrystone: minimum 1 is
  0.044s, 2 is 0.071, 3 is 0.138, 4 is 0.305, 6 is 0.643. Monotonic,
  and by a factor of fifteen at the end.

  The reasoning compared a short block against *free*. What actually
  happens instead is that those instructions are interpreted, and even
  a one-instruction block beats the interpreter by enough to pay for
  its own dispatch. **Block entries fell as intended and the clock rose
  anyway** -- which is the signature of an optimisation whose metric is
  not the cost.
- **A trap is not always an instruction the interpreter ran.** The
  JIT's context carries the privilege, and it was refreshed only on the
  interpreter fallback, on the argument -- in a comment beside the code
  -- that privilege moves only on traps and xRETs, "both of which the
  translator declines". ECALL is declined. A load that faults is not:
  `rv_ir_load` calls `rv_hart_trap` from inside the block, and the
  interrupt hook does the same between blocks. The dispatch then looked
  the handler up under the context it had trapped *from* and filed the
  handler's first block there, where the lower mode could later find it
  and run machine-mode code from a page it may not fetch. Linux never
  showed it, because its vector starts with `csrrw`, which declines.

  `rv_hart_trap` refreshes the context now, beside the PMP and MMU
  refreshes that were already there for the same reason. isatest's
  `jit-ctx-fetch-tval` is the consequence, not just the mechanism: with
  the fix reverted, S-mode's fetch fault on the denied stub arrives at
  **0x20001008 instead of 0x20001000**, under `--jit` only. The first
  version of that test was assembled compressed and failed at +4 rather
  than the +8 its own comment predicted -- the right failure for the
  wrong reason in the comment, caught by reading the address rather than
  the verdict.

- **"Waiting, not grinding" is a measurement, and the udev stall was
  both.** docs/TODO.md said a udev worker on vda "blocks for ~1170
  guest-seconds", that the guest was "waiting on something that never
  completes rather than grinding -- which makes it a device question,
  not a JIT one", and that no translator work would move it. Nothing
  had been measured. It was three defects, and boot to a login prompt
  went from over 900 s to 109 s:

  | | 8192 blocks | 65536 blocks |
  |---|---|---|
  | FS out of the generation | 202 s | 188 s |
  | ...and GET_ID answered | 202 s | 109 s |

  The JIT flushing on every FS flip (the entry above), the block table
  filling at 8192 while the code buffer was a fifth used (2,578
  compactions, translation 81% of host time), and **virtio-blk dropping
  GET_ID**: TinyEMU lets every request type but IN and OUT fall through
  a `default: break;`, Linux sends one to read `/sys/block/vda/serial`,
  and the worker blocked until `udevadm settle` gave up at 120 s.

  Three things generalise.

  **Two bottlenecks the same size hide each other.** With the request
  dropped, udev ends when the timeout does however fast the CPU runs;
  with 8192 blocks the CPU work takes about as long as the timeout.
  Each fix alone measured 202 s -- a perfect null result, twice, for two
  changes that were both right. This file says an A/B that shows
  nothing is a result about the workload; the specific form here is
  that it can be a result about *the other bottleneck*. What separated
  them was the telemetry's guest rate: **executing at 4.8 M/s and idle
  at 0.1 M/s are different stalls**, and the same boot had both, one
  after the other.

  **Read the columns before reading the numbers.** The live line's
  `jit` is resident blocks and `blk` is cumulative translations; read
  the other way round, the first telemetry looked like a cache
  growing, and it was a cache being wiped. `src/platform/host/board.c`
  names them; ten seconds there would have saved the first wrong
  theory.

  **And quote a distribution, not a line.** `jit` is a snapshot of a
  cache that was being emptied thousands of times a second, so one
  line can land just after a flush: "as few as 5 blocks" went into
  four documents from the worst line of one paste, and the true
  minimum over the run was 0 -- which is as meaningless. The median was
  438. The last line of a run is worse again, because its rates cover a
  partial period. Every figure in this entry is a median over the run,
  first and last lines dropped.

  **A device that drops what it does not recognise fails as a hang in
  the guest, and the guest cannot say why.** No status, no used-ring
  entry, no interrupt: the driver waits in the kernel and every
  register reads correctly. Unknown requests complete with UNSUPP now.
  The vendored file stays byte-identical -- `virtio_tinyemu.c`
  `#include`s it and wraps one function, so an update is still a copy
  and a reshaped upstream fails to compile rather than silently
  bypassing the wrapper. The probe that found it was one `fprintf` in
  the `default:` case: **type 8, once per boot**.

- **A suite of instructions cannot see the encodings that are not
  instructions, and that is where the ARMv7-M core was wrong.** The
  interpreter matched a Cortex-M7 on 38,000 generated cases and 33
  system tests, and then the first 6,000 *raw* encodings run on the
  board (`tests/armv7m-diff/rawgen.py`) differed on 465. The manual
  calls a wrong should-be bit UNPREDICTABLE; the M7 raises UNDEFINSTR
  for every one asked -- except a hint, which runs, and VRINT's bit 7,
  which it ignores. No reading of the manual could have produced that
  table. The structured decoder was then held to the interpreter by a
  property test over all 402,712,576 encodings, which found twelve
  slots where the two disagreed. **An assembler only writes valid
  instructions, so a generator built on one tests the valid half.**

  And the harness lied once, in the usual way: a raw case marked its
  base register as an address to be printed relative to the image, and
  `ldrd r0, r1, [r1]` loads a *value* into it -- so a correct load
  differed by exactly 0xA0000000, the distance between the two images'
  RAM. A difference that is a round number between two address maps is
  the instrument.
- **Profile before choosing what to make faster; the obvious target was
  the smallest.** The ARMv7-M JIT packed N, Z, C and V into xPSR after
  every flag-setting instruction, seventeen IR operations each, and
  splitting them into four lazily-read words was clearly the thing to
  do. It bought 3.7%. Callgrind then said a loop ticking SysTick once per
  retired instruction, per block, was **16% of all host instructions**;
  a subtraction for the blocks that do not wrap took CoreMark from 1,943
  to 1,446 ms, and inlining RAM access -- 44% of host instructions were
  the checked load and store -- to 707. Both were visible in the first
  profile, which was taken after the flag work rather than before it.
- **Measure; do not reason about performance.** Interpreter-in-SRAM was
  *slower*, lazy-IRQ was neutral, and the `clmul` fix was 1.3% when the real
  cost was 4.12-instruction blocks. Layout noise is ±3% on the host; on the
  board it has been measured at 10%, and the counter itself is exact -- see
  the entry above before calling a difference noise.
- Guest images link `-nostdlib`; there is no libc. The **core** must not call
  libm either, which is why `fsqrt` is Newton-Raphson rather than `sqrt()`.
- **`-ffp-contract=fast` silently breaks the fused multiply-add's own
  error term, and only on hosts that have an FMA.** `rv_hart_fp`
  recovers a product's rounding error with 2Product/2Sum so an FMA
  rounds once, and that is exact only if `a * b - p` is evaluated as
  written. GCC's default fuses precisely that expression into a single
  instruction wherever one exists, so the error computes as zero and the
  result rounds twice. The linked F746 firmware had **eleven**
  `VFMA`/`VFNMS` inside `rv_hart_fp`; x86-64 has no FMA in this build and
  was correct, which is why no host suite ever saw it. Fixed with
  `set_source_files_properties(... -ffp-contract=off)` on `rv_fpu.c`.

  The lesson generalises past this file: **any algorithm that depends on
  an intermediate being exactly the rounded value needs contraction
  off**, and nothing warns you. It is not a wrong answer you can grep
  for — it is a last-bit difference that only appears on one of the two
  machines you build for.

  Two things about finding it are worth keeping. It was invisible to
  every unit test and both suites, and was caught only by
  `tests/guest/fptest.c` running the *same guest binary* on the host and
  the board and disagreeing — a differential check across
  implementations, not against an expectation. And `fptest` reports a
  checksum **per kernel** rather than one total, which is what turned
  "the two disagree" into "the disagreement is in the one kernel that
  compiles to an `fmadd.s`" in a single board run instead of five
  bisecting reflashes.

  The unit test added alongside (`test_fma_rounds_once`) pins the
  semantics but has **not** been shown to catch this: rebuilding
  `rv_fpu.c` with `-ffp-contract=fast -mfma` emitted no FMA on x86-64
  anyway, so the A/B was inconclusive rather than passing. `fptest` on
  hardware is the thing that would notice a regression.
- **The FPU uses `float` only.** `double` on an M4F is libgcc soft-float: 17 KiB
  of firmware to emulate a single-precision FPU on a part that has one. Flags
  and rounding come from `<fenv.h>` (in libm on both glibc and newlib); the
  fused multiply-adds need 2Product/2Sum to round once.
- Enabling `F` forces `Zcf` on RV32: `C@2.0` is defined to include the
  compressed FP load/stores, and UDB rejects the config without it.
- CoreMark's `core_main.c` defines `main()`; `-Dmain=...` must be scoped to that
  file or it renames the firmware's entry point.
- **A 32-bit cycle counter less an epoch is a whole wrap short for any
  run longer than one wrap, and still a plausible number.** DWT CYCCNT
  wraps every 19.9 s at 216 MHz. The firmware took *both* its clocks
  that way -- the guest's time base, and the host-cycle total behind
  "host cycles per guest instruction" -- on all three boards.

  It was found the worst way: I measured the SETPC pass on the F746,
  got PowerPC CoreMark going from 117.2 cycles an instruction to 42.0
  against an interpreter at 222.3, wrote in the commit message that
  2.8x was "far more than the size saved" and "has not been
  established", and **committed and pushed it anyway**. Both runs were
  a wrap short: 472.1 and 393.4, which is 16.7% and the JIT 1.77x
  *slower* than the interpreter. A result I could not explain was a
  result I had not got.

  The tell was sitting in the profile taken to explain it: translation
  cost 105,000 cycles a block at 64 KB and 865 at 32 KB. What settled
  it was a second clock -- the wall time of the same run, taken on the
  host end of the UART: 21.9 s for the "5x faster" JIT against 12.3 s
  for the interpreter.

  The guest saw it too, and said so in its own way: RV32 CoreMark at
  120 iterations ran 24.99 s and reported 5.47 s to itself, then
  declared its result invalid -- *"Must execute for at least 10 secs"*
  -- which this file already records as a thing that looks like a
  miscompile and is not.

  `emu_cycles.h` accumulates wrap-correct deltas into 64 bits.
  `src/net/net.c` had done exactly that for lwIP's clock all along, with
  a comment explaining the wrap; nobody read it across. The host runner
  had the same arithmetic over microseconds and wrapped at 71.6 minutes.

  Rules. **Time a board run from the host end as well**, and distrust
  the firmware's figure until the two agree. **Any board figure from
  before this is suspect if its run was long**, and the documents do
  not record run lengths. And when a measurement cannot be explained,
  that is the finding -- do not attach it to a change and ship it.

- **A sweep taken with a broken instrument does not merely have wrong
  numbers, it points the wrong way.** Before the counter was fixed, a
  sweep of PowerPC's block-length cap said 16 instructions made
  CoreMark *eight times slower* than 64 (337 against "42"). Measured
  properly it is 15% faster (335 against 393). The decision would have
  been the opposite one.

- **A hook on committed code must not consult the emitter's state.**
  When a translation overflowed the code buffer, `compact()` ran with
  the emitter's overflow flag still set; `unlink_all` went through each
  host's link hook; the hook reached the emitter's branch patcher; and
  the patcher declines to write while that flag is up. So every chained
  exit was marked unlinked and none was rewritten, and the survivors
  were moved with jumps into blocks that had just been evicted. On the
  F746: `b.w` to 0x7A4 bytes *below* the code buffer.

  Four things about it.

  **It could only happen on a microcontroller.** It needs a block
  larger than `EMU_JIT_BLOCK_RESERVE` -- 512 bytes there, 8192 on a
  host, which no block reaches -- so the overflow path had never run
  under any host suite. A host runner built with the board's sizes
  (`CMAKE_C_FLAGS` defining `EMU_JIT_BLOCK_RESERVE=512u`,
  `EMU_HOST_JIT_CODE_BYTES=32768u`, `EMU_JIT_MAX_BLOCKS=256u`,
  `EMU_JIT_HASH_SIZE=256u`) segfaulted at once: x86-64's patcher had
  the same guard. **The host's JIT sizes hide every eviction path.**

  **`isatest` could not see it**, and neither could CoreMark at two
  iterations: neither overflows the buffer.

  **It was RV32's defect as much as PowerPC's, and I said otherwise.**
  PowerPC found it, and I wrote in a commit message and in a test
  comment that RV32's short blocks "rarely" overflowed. That was a
  guess about something countable. RV32 CoreMark at 120 iterations
  overflows 982 times; built in a worktree from the commit before the
  fix it prints its banner and never finishes, and with the one fix
  cherry-picked onto that tree it completes. **Do not write "rarely"
  for something you can count.**

  **The same hazard had already been fixed at the other call site.**
  `emu_jit_invalidate_page` clears the flag by hand before calling the
  same hooks, under a comment explaining exactly why. `compact()` calls
  them too and had no such line. A fix applied at one of two call sites
  is a note about where the other one is: grep for the callers of what
  you just protected.

  How it was found is reusable: the stacked pc was in `.bss`, range
  checks on every block pointer and link patch had not fired, and a
  dump of the code buffer and the block table over gdb showed a block
  whose table entry said *unlinked* and whose bytes said `b.w`
  somewhere else. When the bookkeeping and the bytes disagree, that is
  the whole diagnosis.

- **A table that drops its Nth entry in silence is a wrong program
  waiting for an Nth entry.** Both backends kept 64 exit patch sites
  per block and did not record a 65th -- whose jump then kept its zero
  displacement and went to the next instruction, so the exit did not
  leave. Found by reading `note_exit` for another reason; no guest here
  has such a block (the counters are identical with the block refused),
  and one that did would have run on past a taken branch.

- **Ask which suite can see a rule broken, by breaking it.** With the
  dead-store pass no longer treating a load as an observer of the pc,
  riscv-tests still passed 77/77 under the JIT. `isatest` failed; the
  unit tests failed; and the PowerPC system guest **passed**, because
  every fault it took was the *first* instruction of a stub -- where a
  block starts, and the pc is right whatever the block does about it.
  It takes them two instructions in now, and reports
  `load-mid-srr0 got 80001878 want 80001880` against the same mutation.
  A test that puts the interesting event at a block boundary cannot see
  a translator's mistakes about the middle of one.

- **An answer that defaults to "no" is a silent decline.** x86-64's
  `emu_ir_can_lower` did not name the byte swaps, the leading-zero
  count or the high multiplies it lowers, so the PowerPC translator
  routed 165 of 1,332 instructions to its helper while every test
  passed. Same shape as Thumb-2's default-"yes" promising operations it
  refuses, from the other side; both defaults are answers.

- **`set_image` is called on a reload and never on the first start.**
  The PowerPC frontend chose its instruction encoding there and so
  decoded every first image as VLE. The image reaches `boot` through
  `emu_boot_info_t` now. G4MH depends on the reload-only behaviour, so
  it could not simply be called earlier.

- **A firmware handed an argument its own parser rejects is a brick.**
  `board_argv` passed `--jit` unconditionally and the parser refuses it
  in a build without a JIT, so every `-DEMU_JIT=OFF` image returned
  from `main` into the reset handler and hard-faulted before the
  console existed. The build matrix had a row for that configuration,
  added the last time it failed to *compile*, and it was green.
  **A row that builds is not a row that runs.**

- **Adding a table entry must not replace its neighbour.** IVPR was
  missing from the PowerPC SPR table; the edit that added it overwrote
  ESR's slot. `mfspr rN, ESR` then raised an illegal instruction inside
  the interrupt handlers, which recursed. The test that wanted IVPR
  passed.

- **An oracle is code too.** The first run of the EFPU checker reported
  40 wrong square roots and the emulator was right: the Python model's
  scaling was too coarse to round correctly. And a checker cannot catch
  what both sides took from the same sentence of the manual, which is
  everything about a frontend with no hardware to compare against --
  say so wherever a result is quoted.

- **Random operands plus a table of special values still miss
  *relations*.** Breaking the PowerPC translator's carry for a
  subtract-from-immediate (`>=` for `>`) passed 6,000 random cases: it
  only differs when the register *equals* the immediate. Likewise
  `INT_MIN / -1`, a zero divisor, equal compares. Mutation testing is
  what finds the class; put the relation in on purpose.

- **A mutation driver restores whatever its backup was.** The scripts
  that break the PowerPC sources and rebuild restore each file from a
  copy taken when the script was written. One of those copies was
  older than the tree; running it would have reverted the interpreter's
  decode cache and reported success. `cmp` the backups
  against the tree before every run, or take them inside the run.

- **For every build option, grep for a reader of the macro it becomes.**
  `EMU_JIT_LOOP_CHAIN`, `EMU_JIT_INLINE_PERIPH`, `EMU_JIT_ELIDE_LD` and
  `EMU_JIT_ELIDE_ST` were declared, forwarded, defaulted under long
  notes -- and read by nothing since the IR backends replaced the
  translator they configured. This file said to do exactly this when
  `EMU_JIT_CODE_BYTES` was found inert, and it was done for that one
  option. Four of fifty-two; they are gone.

- **A null result tests a hypothesis too.** PowerPC CoreMark at 96 KB
  ended with 68,668 of 98,304 bytes in use behind 15,309 translations,
  which reads exactly like a full 256-entry block table. With 1024
  entries the translation and compaction counts were identical to the
  digit on three runs -- so the table was never the limit, and that is
  a fact rather than a failed experiment. Identical counters mean the
  code never ran; sometimes that is the answer.

- **The host's guest clock is the wall clock, and a quarter of
  `docs/performance.md` said otherwise for a month.** It was a count of
  retired instructions until September, under which a self-timing
  benchmark reported the same rate on both backends "to the digit" --
  and an earlier entry in this file quotes Dhrystone's 2128.3 as proof
  that an FP change cost integer code nothing. That was a valid
  instrument *then*. Under the wall clock the same figure moves with
  the machine's load. Use `retired` for a reproducible quantity.

- **An extension made of hints is implemented by being *claimed*, and
  the interpreter is the one place that does not change.** Zihintpause
  and Zihintntl are encodings the base ISA already executes -- a FENCE,
  and ADDs into x0 -- so "implemented" and "absent" run identically.
  What differs is everything around the core: the disassembler's name,
  the UDB and Sail declarations, the ISA string, and a test that asserts
  *no trap and the right length*. `isatest` sums an `addi` after each of
  the nine hints: a 16-bit `c.ntl.*` read as 32 bits swallows the next
  instruction and the total comes out short, with nothing trapping.

  **And its suite was two directories.** ACT selects by directory name,
  which this file has said since U-mode; `Zihintntl` has four tests and
  `ZihintntlZca` -- the compressed forms, the half a decoder gets wrong
  -- has four more that naming the first does not offer. Listing the
  checkout to find that turned up **fifteen further suites this core is
  eligible for that had never been named: 99 tests, of which 13
  failed.** A 378/378 that had stood for months was a statement about
  thirty directory names. The next entry is what they were.

- **Thirteen failures in suites nobody had named, and every one was the
  emulator.** This file's reflex for a failing architecture test is to
  suspect the Sail config, with three entries to justify it. None of
  these was that. Each test prints its own diagnosis -- expected cause,
  actual cause, the register and both values -- and reading those took
  less time than forming a theory would have:

  | what was wrong | found by | also held by |
  |---|---|---|
  | **the JIT deleted a load nothing read** | `pmpsm_cfg_A_tor_zero`, under `--jit` only | `isatest`: the APLIC claim, a faulting load |
  | `pmpaddr` stored 32 bits; this bus allows 30 | `pmpsm_grain`, `_grain_check`, `_csr_walk-1`, `-5` | `pmpaddr-30-bits` |
  | `fld`/`fsd` at 4 mod 8 never raised misaligned | `pmpf_cfg_wr`, `pmpzcd_legal_lxwr` | nothing in the default build |
  | a failing `sc.w` never reached the bus | `sv32_exceptions_Zalrsc_{M,S,U}mode` | `sc-nowhere` |
  | cbo.clean/flush/inval took a virtual address to the bus | `sv32_zicbom_exceptions_{S,U}mode` | `s-cbo-paged` |
  | ...and skipped PMP | `pmpzicbo_cbo_wr_01`, `sv32_pmp_on_pa_zicbom_{S,U}mode` | `s-cbo-straddle` |
  | `menvcfg`/`senvcfg` were consulted by nothing | **no architecture test** | `s-cbo-*`, six checks |
  | FIOM writable, CBIE held its reserved value | **no architecture test**; found by asking Sail | `menvcfg-warl` |
  | PMP matched an access by its first byte only | **no architecture test** | `s-cbo-straddle-refused` |

  The table is measured, not remembered: each fix was reverted alone
  and the 490 tests and `isatest` run against it on both backends.
  Three rows have no architecture test at all, which is the same lesson
  one level down -- 490 is a statement about 45 directory names.

  **The first row is the one to carry.** `pass_dead_values` decided
  what was removable from a list of operations *with* an effect, and
  `LOAD` was not on it. A load whose destination register was
  overwritten later in the block -- with no load, store, helper or exit
  between, since any of those keeps the first write alive -- was never
  executed. It did not fault, which is what the test saw. And on a
  device it did not read, where reading is how an interrupt is
  acknowledged or a flag cleared: `(void)UART->DR; return 0;` compiles
  to exactly that shape. In a project whose first line says the guest
  drives the host's real peripherals. `isatest` now discards an APLIC
  claim that way and checks the interrupt was acknowledged; with the
  fix reverted it stays pending, under `--jit` only.

  Three things about it generalise.

  **It had never fired, in either direction.** Ten guests -- CoreMark,
  bench, mmiobench, the driver and interrupt tests among them -- emit
  byte-identical code with loads removable and with loads kept. So the
  optimisation had bought nothing, ever, and the defect had bitten
  nothing, yet. A removal that never fires is not a safe removal; it is
  an untested one.

  **A list of exceptions fails open.** "Everything is removable except
  these" loses an operation by omission, silently, and the omitted one
  was the most effectful in the set. It is a list of the *pure*
  operations now, so one nobody has thought about is kept, and
  `test_only_pure_ops_are_removable` offers every operation in the
  enumeration unread -- with its own copy of the list, on purpose. Same
  rule as the `default:` that declines, pointed the other way: choose
  the default by which mistake is survivable.

  **And "consulted by nothing" was greppable.** `ENVCFG_CBIE`,
  `ENVCFG_CBCFE` and `ENVCFG_CBZE` appeared in exactly one expression:
  the mask of which bits may be written. Two registers were stored,
  read back and reset correctly, and every cache-block operation ran at
  every privilege regardless. This file says to grep for the readers of
  a field three separate times.

- **How an access is carried out is not what the access is.** `fld`
  and `fsd` are two word accesses here because the bus is 32 bits
  wide, and each word checked its own alignment -- so eight bytes at an
  address that is 4 mod 8 passed both, on a core built to *report*
  misaligned accesses. Under PMP it took an access fault where the
  architecture says address-misaligned. Same shape in the PMP check
  itself, which found the entry for an access by its first byte: right
  for four bytes against four-byte entries, and wrong for a 32-byte
  cache block that begins below an entry and runs into it. Both were
  invisible while every access was a word. **When a wider access is
  built out of narrower ones, the checks that belong to the whole do
  not happen by themselves.**

  **The same rule had a third instance, and it was the default build.**
  With `RV32_MISALIGNED=ON` a misaligned word was translated once, at
  its first byte, and then read or written as four physically
  contiguous bytes. Across a page boundary under Sv32 that is the tail
  of one frame and the head of *whatever frame follows it*, not of the
  page the guest mapped next -- and no fault when the next page is not
  mapped at all. Under Linux, from user mode: a store across the
  boundary into a page not yet touched put two bytes in the first page
  and two in the process's own `.bss`, **on the counter of the test
  that was checking it** (`0x0000a1b7 checks`). `fsd` had the half-store
  form of it. All three are one checked access now, split per page.
  The architecture suite could not see any of this: its description of
  the core says misaligned accesses trap, and it runs that build.

- **A failing operation still has to be asked whether it could have
  succeeded.** `sc.w` with no reservation returns 1 and stores nothing,
  so it never reached the bus -- and an address with no memory behind
  it, which any store reports as an access fault, came back as an
  ordinary lost reservation. Translation and PMP were already checked
  before the reservation, for this reason; the bus was the third thing
  that can refuse and the one that was skipped. The early return was
  the optimisation and the bug.

- **The measurement answered a question nobody had asked, which is the
  usual way.** Asked what Zicond is worth in a guest's `-march`: nothing
  on CoreMark (four `czero` sites, 15 executions in 518,236), and
  **`bench` 20% slower under the JIT**. The compiler pairs `czero` with
  `bexti`; the translator declines `bexti`; 32,768 instructions went to
  the interpreter and block entries rose 2.9x. So the finding was not
  about Zicond. A count of executed instructions *by extension* -- now
  part of `-DEMU_PAIR_STATS=ON` -- then said that on the default guests
  nearly everything the JIT hands back is the B extension: 23,061 of
  CoreMark's 23,339 interpreted instructions, 120,111 of Dhrystone's
  120,566, 331,550 in a Linux boot. `rv_ir.c` lowers `rori` and declines
  the rest, and most of the rest is `sh1add`: a shift and an add.

  This file already says to ask which instruction rather than which
  class, and that what is declined costs more than what is translated
  badly. Both were true of a hole that had been there since the
  extension was. **`interp` in the stats line was the symptom for
  months; what was missing was its breakdown.** It is lowered now; see
  the next entry.

  Two things about the instrument. **Run it where it is exact and
  cheap.** It counts what the interpreter executes, so under `--jit` it
  is exactly the set the translator declines, in twenty seconds of a
  Linux boot. Interpreted, the same boot had not reached userspace
  after several minutes -- the guest's clock is the wall clock, so a
  slower emulator takes more timer ticks and executes *more
  instructions* to do the same work. And it settled a question
  `run-linux.sh` had carried in a comment since Zbb was declared to the
  kernel -- "consistent with the alternatives patching, and equally with
  nothing being patched" -- in one run.

- **A capability the old translator had is not a capability the new one
  has.** The hand-written Thumb-2 translator lowered Zbb, and
  `docs/performance.md` says what it was worth: 307,128 fallbacks to 89
  on CoreMark. The IR that replaced it lowered `rori` and nothing else
  from the four extensions, and that stood for months while every suite
  passed, because declining is correct. Lowered now -- open-coded from
  operations both backends lower, with one helper for the rare and the
  loop-shaped -- CoreMark interprets **1 instruction where it
  interpreted 23,339**, and on the F746 it went 172.3 to 140.0 host
  cycles an instruction at 32 KB and 47.6 to 31.1 at 96 KB, with
  `crcfinal` unchanged.

  This file already says, of `EMU_JIT_CODE_BYTES`, to grep for the
  readers of a replaced subsystem's options. The same holds for its
  *measured wins*: each is a line in an old document saying what the
  old code bought, and each is a check the new code has to pass. Read
  them as a list when the replacement lands, not one at a time when a
  benchmark happens to ask.

- **Two instruments had their names fixed and not their inputs.** The
  pair histogram's kind keeps *what a fusion would match on* -- and kept
  one bit of funct7, bit 30, from the day it was written. Two later
  fixes to its printed names compared that bit against 0x01, 0x05 and
  0x20, and `>> 2` of it against the FP function codes, so neither took
  effect: `mul` still printed as `add`, `sub` as `mul`, every OP-FP as
  `fadd.s`, and the Zba table was indexed at funct3 1, 3 and 5 where
  the instructions are 2, 4 and 6. The disassembler's `srli` slot named
  `rev8` as `bexti` and `bexti` as `bclri` -- the names that funct7
  has under *slli*. Both surfaced from adding the rows for instructions
  that were about to be lowered, and neither changed a single aggregate
  figure: 29.63% dependent pairs before and after. **A fix to how a
  value is read has to be checked against how the value is made** --
  print the row the fix was for, and a name that cannot appear is the
  tell.

- **A debugger is a test harness for everything around the core, and
  the first real one found three defects in a morning.** Writing gdb
  targets for ARMv7-M and PowerPC, and a script that attaches
  gdb-multiarch to each frontend:

  - the stub encoded every register **little-endian**, which was right
    for every target until there was a big-endian one;
  - the stop reply sent the pc as register `nregs - 1`, which is the pc
    for RV32 and **`fp` for G4MH** -- and xpsr, xer for the new two;
  - every ARMv7-M **ELF** took its vector table from `e_entry` and ran
    0 to 2 instructions from a garbage address. ctest ran the `.bin`s.

  The second had shipped with G4MH's target and nothing looked wrong:
  gdb 17, still lacking the pc, fetched the whole register file and
  overwrote the bogus `fp`. So the obvious check -- read a register,
  flush gdb's cache, read it again -- **passes against the bug**, and so
  does writing a register and reading it back against a byte-swapped
  encoding. The checks that can fail compare with something the stub
  did not produce: the pc at a breakpoint with the ELF's symbol, and the
  number in the stop reply with gdb's own `maint print remote-registers`.
  Each was confirmed by reverting its fix.

  And building every frontend into one runner -- no matrix row did --
  failed 20 tests that pass alone: a flat image carries no architecture,
  so `armv7m-*.bin` ran as RV32. **A test that only passes in the
  configuration it was written in is a test of that configuration**;
  `host-all` is a row now.

  **And the build matrix had its own stale cache.** It reuses
  `build/mx-<row>`, and `host-both` -- "the default" -- still held
  `EMU_MAX_REGIONS=16` from before the table was sized per frontend
  (27 now), so it could not start a G4MH guest: "could not bring the
  cores up", the third time that message has meant a full region table.
  Every matrix run passed it, because no test in that row ran a G4MH
  guest until `gdb-check` did. The script removes each row's cache
  before configuring now. This file's rule about cache variables
  outliving the tree applies to the tool written to check the tree.

- **A hook the contract calls optional is optional at every caller,
  and the one that forgot is found by the first frontend without it.**
  The boards' clock hook called `ops->set_time` unconditionally; the
  host runner had always tested it for NULL. RV32, G4MH and PowerPC all
  supply it, so it held until ARMv7-M -- whose SysTick counts retired
  instructions and needs no clock -- ran on the F746: the guest printed
  its whole result, then the firmware branched to address 0 at the end
  of the slice. `monitor halt` and `bt` over the probe named the line in
  one step, which beat any theory about the guest. When a frontend
  reaches a platform for the first time, grep the platform for
  `ops->` and check every call against the contract's "may be NULL".

- **A property no guest output can show has to be asserted where it
  is made.** Moving each emulated core onto its own FreeRTOS task kept
  the round's order -- core 0, 1, 2 -- by relying on a cooperative
  scheduler running released tasks in release order. Two mutants broke
  that order (core 0 last; cores 1 and 2 swapped) and `barrier3`'s
  output, its `--dump` *and* its full instruction trace stayed
  byte-identical at quanta 1, 4 and 64: a multicore test is written to
  give the same answer at any interleaving, and running core 0 last is a
  rotation of the round, which for that guest is the same sequence. The
  only thing that can see it is the scheduler itself, so each core
  records its position and the coordinator asserts it every round --
  which both mutants trip. Same family as "identical counters mean the
  code never ran": `os 3 cores as tasks, 302 rounds` is what said the
  identical output came through the tasks at all.

- **Adding code can cost 9% without running any of it.** The FreeRTOS
  firmware ran CoreMark at 152.8 host cycles an instruction against the
  previous commit's 140.0, with identical translation counts. Moving the
  task stack out of `.bss` (it had pushed the JIT buffer out of the DTCM)
  changed nothing. What settled it was **the same binary with the
  scheduler bypassed**: 152.0 -- so the kernel costs 0.5%, and the rest is
  that linking it moved the hot functions 456 bytes in flash. This file
  already says layout is worth up to 10% here; the method worth keeping
  is the A/B that holds the layout fixed and toggles only the behaviour,
  because comparing against the previous commit cannot separate the two.
  The control was rebuilt from a worktree at that commit and reproduced
  the morning's figures to the digit, which is what made the comparison
  mean anything.

- **A test of "choose again when this changes" needs the change to be
  the only thing that happens.** The PowerPC interpreter picks its
  identity or translating loop where a stretch begins, and a TLB change
  sets `irq_dirty` to end the stretch. Deleting that line passed all 149
  checks of the MMU guest on both backends: every test reached its first
  translated fetch through an `mtmsr`, an `rfi` or an interrupt, and
  each of those ends a stretch for reasons of its own. The case that
  needs the line -- write the TLB, branch straight into the new mapping
  -- then failed against the *correct* emulator in its first version,
  because the 4 GB reset entry still covered the target and the
  lowest-numbered entry wins. **In a TLB test, a mapping is invisible
  while a lower-numbered entry covers its address.**

  Two more from the same work, both the weak-test rule again. `dcbz`
  had ignored rB since it was written -- its decode never set the
  indexed flag -- and its one test, `dcbz 0, r3`, checked the vector
  and ESR and not DEAR, which said 0. **A test of a fault checks the
  address, not just that it faulted.** And `check.py` filed the TLB
  instructions as "the MMU this model does not have"; with that gone,
  objdump named XO 978 `tlbld` (the 603e's) under the Book E options and
  the first-name-wins rule threw it away. **An oracle's exception list
  is a claim about the model, and goes stale with it.**

- **An instruction count on x86-64 cannot see register allocation on
  the Cortex-M7, and the interpreter's loop is where that lives.**
  Moving PowerPC's inner loop into a `stretch()` helper taking `&reason`
  and `&stop` -- to inline it once per MMU mode -- measured +0.10% by
  callgrind and **+10% on the F746**, 224-231 against 242-256 host
  cycles an instruction across three `-falign-functions` layouts each,
  so not placement. Three plausible causes were each measured and
  dropped: the MMU's own tests compiled out moved the board run by under
  0.01%; 1.2 KB of TLB code LTO had inlined into the switch was not it;
  padding the old struct so guest RAM moved by the same 416 bytes
  reproduced the old figure to the digit. Bisecting by *file* found it
  in two runs -- everything but `ppc_interp.c` was 216.96 -- and the
  loop back in its old shape is 223.8-231.0. Two rules: **a change to
  an interpreter's loop is measured on the board**, whatever callgrind
  says; and **when the ratios of different binaries agree to two
  decimals, read the raw cycle counts** -- 253.11 twice was 3,080,576,778
  against 3,080,582,934, which is a result, not an instrument fault.

- **Running cores in parallel turned five quiet assumptions into
  failures, and three of them were mine.** The SMP host port
  ([docs/os.md](os.md#smp-on-the-host)), in the order they bit:

  - **Thread-local is per-thread *initialisation* too.** Making the JIT's
    state `_Thread_local` gave each core its own cache -- and only the
    thread that ran the backend's init a code buffer. The framework reads
    "no buffer" as "run the interpreter", so cores 1 and 2 would have
    been interpreted for the whole run with every check passing. They
    map their own on their first slice now.
  - **TLS comes out of the thread's stack.** 4.9 MB of it, mostly the
    block table, and `pthread_create` refused a 32 KB idle task with
    EINVAL. Big per-core tables are allocated; TLS is 69 KB.
  - **Two reads of one value are two values.** LDL.W gave the program
    one read and the reservation another, so an increment landing
    between them was overwritten: 59,996 of 60,000. One read now.
  - **Every PE booted onto the same stack**, since multicore existed. A
    quantum boundary mid-call could already corrupt another PE's frame;
    `barrier3` never noticed because its `main` barely uses the stack.
  - **A check that reads only the digits.** `barrier3` "printed the
    right answer" for an afternoon as `0711072207` -- the runner loads
    at 0x20000000, CC-RH links at 0x80000000, and every string read as
    nothing. The ctest entries assert the whole line now.

  And the instrument lied once in the usual way: a mutation driver
  killed by its own timeout never reached its final rebuild, so the next
  run's *baseline* was the previous mutant and read as a broken
  emulator. Rebuild before the baseline, not only after a mutant.

  **And the parallel run was slower than the serial one until a syscall
  count said why.** At the default quantum the JIT went 0.88x: spinning
  waits and signal-free idle yields, both reasoned out, bought 1.09x
  between them. `strace -c` then showed some 260 system calls a round,
  87 of them `pthread_sigmask` -- the kernel masks interrupts around
  every critical section, sometimes holding its locks -- and 71
  `sched_yield`s from the cores spinning on those locks meanwhile.
  Masking with a thread-local flag made it 2.06x. The first two changes
  were right and small; the third was the cost, and it was countable
  from the start.

- **A formatter can break a source whose binary is committed, and nothing
  notices.** clang-format read the `;` that starts a CC-RH inline-asm
  comment as the end of a C statement and moved each comment onto the
  next instruction, in `guest.c` and `barrier3.c` (1205abc). Neither has
  built since, and every run used the committed `.bin` from before --
  the hazard `g4mh-build-guest.sh` describes in its own header, with the
  `--check` that finds it in one command. Found a month later, when a
  new guest needed the toolchain. The bodies are fenced with
  `clang-format off` now.

  **And two of the three fences did nothing.** `/* clang-format off --
  see guest.c */` carries its reason after the word, and clang-format
  recognises only the bare comment, so `barrier3.c` and `smp.c` were as
  exposed as before while reading as protected. A fence is checked by
  running the formatter through it -- `clang-format f.c | diff f.c -`
  must be empty -- not by reading it.

- **An out-parameter on a hot function is not free, and neither is a
  helper the compiler inlined into it.** A fault that crosses a page
  boundary has to report the second page's address, and the obvious
  place for that is a `uint32_t *tval` on `rv_hart_load` and
  `rv_hart_store`. Callgrind, which counts host instructions and so
  does not care about layout: **+1.3% on CoreMark**, all of it in those
  two functions -- the pointer and the original address both have to
  survive the cold calls, which is two more callee-saved registers on
  every access. Recording the address where the access is split, and
  applying it in `rv_hart_trap`, brought that to +0.5%. The rest was a
  `static` helper with one caller, reached once in a million calls and
  inlined anyway: its `uint64_t`, whose address is taken, became
  `rv_hart_load`'s stack frame. `EMU_COLD_NOINLINE`; 4,131,149 host
  instructions before and after, to the digit.

  The record in the hart is hidden state on the trap path, and is built
  not to go stale: it holds the address the access was *asked* for as
  well as where it was refused, and the trap applies it only if that is
  the address it was handed.

- **An LTO object has no code in it.** Asked whether `-ffp-contract=off`
  still did anything for `rv_fpu.c`, the comparison was `objdump -d` of
  the object with and without the flag: identical. So was the same
  comparison for the Cortex-M7 build -- **with the same checksum as the
  x86-64 one**, which is what gave it away. CMake builds these objects
  `-flto`; they hold bytecode, the disassembly is empty, and two empty
  disassemblies agree perfectly across architectures. Recompiled
  `-fno-lto`, with the instruction count asserted (1,587 and 1,697), the
  answer was the same and this time it was an answer. A perfect match
  is this file's loudest signal; a match *between two things that
  cannot be equal* is not even subtle.

- **A program with no C runtime has no global pointer.** The Linux test
  init is `-nostdlib` and had no writable globals, so nothing had ever
  set `gp`. Given a 64-byte buffer, the linker relaxed its address to
  an offset from `gp`, `gp` was zero, and init died of SIGSEGV at
  0xFFFFF840 -- on a plain byte store, two lines *above* the `cbo.zero`
  the test was about, under a kernel whose panic names the signal and
  nothing else. It read as the emulator refusing the new instruction.
  A temporary line in `rv_hart_trap` printing user-mode traps gave the
  pc, and the pc gave the instruction. **Print a line before each step
  of a test that can die**, and when the death is a signal, find the
  faulting pc before forming a theory about the instruction you meant
  to test.

- **Declaring an extension releases tests in suites that were already
  named.** Zicbop has three tests in its own directory, and naming it
  built six: `sv32_zicbop_{S,U}mode` and `pmpzicbo_prefetch` had been in
  `SvZicbo` and `PMPZicbo` -- both in the list -- filtered out by their
  own `REQUIRED_EXTENSIONS` against a description that did not have it.
  The two mechanisms are independent: the name offers, the description
  admits. A suite can be named and be silently short.

- **A comment about a default is checked by reading the default.**
  `rv_config.h` carried two blocks saying Zacas was off because it was
  unfinished -- one that `amocas.d` was not implemented, one that it was
  implemented and wrong -- and docs/TODO.md said "written and
  disabled", all above `#define RV_EXT_ZACAS 1` and a suite passing
  both Zacas tests. The cause had been found long before (the Sail
  config, recorded above) and the three descriptions outlived it. Same
  rule as a flag quoted in prose, pointing the other way: the prose
  said *broken* about something that worked.

- **An `#if` around a `default:` removes the default.** `rv_csr_read`
  ended in `default:` inside `#if RV_EXT_PMP`, because the PMP address
  registers were the only range of numbers it had to recognise. Built
  without PMP the switch had no default at all: a read of a CSR that
  does not exist fell out of it and returned **success**, with the value
  whatever the caller's stack held. Nothing saw it because nothing
  builds that configuration -- its unit tests did not even compile.
  `test_csr_absent` gives 4 failures with the guard put back, in a
  PMP-off tree, and passes either way in the default one, which is
  stated in the test rather than left to be discovered.

- **A struct the callee fills in part is uninitialised in the rest.**
  `emu_cpu_status_t` gained `faulted` for the frontend that halts on an
  instruction it cannot execute, with the contract saying the others
  "leave them clear". The callers pass a stack variable and RV32 and
  G4MH assigned the members they had always assigned, so **every RV32
  run ended with "core 0 stopped on an instruction it could not
  execute"** at a pc that changed between runs. Every ctest that ran a
  guest printed it and passed, because they look for `PASS`. It is
  cleared in `emu_core_status` now: one place, which a frontend cannot
  forget, instead of four that had to remember.

- **Restoring a file is a write, and the build has to see it as one.**
  A mutation driver put each source back with `shutil.copy2`, which
  preserves the modification time. The restored file was therefore
  *older* than the object built from the mutant, `make` rebuilt
  nothing, and from the fifth mutant on every result was that mutant
  plus all the earlier ones. This is the stale-artefact trap a fourth
  time, and the instrument built to avoid being fooled is the thing
  that was. What gave it away was a contradiction rather than a count:
  a mutation in the *translator* failing the *interpreter's* run. The
  driver gives a restored file a new mtime and asserts the binary was
  relinked before it believes a run.

- **A check named for a bug has to start from the value the bug
  destroys.** `hpm-write-high-keeps-low` wrote the high half of a
  counter and checked the low half was unchanged -- while the low half
  was zero, which is what a write that clears its neighbour leaves. The
  mutant that should have failed it failed two unrelated checks instead
  and that was the only sign. Same family as the reserved-encoding
  cases that all failed together because one test's store had changed
  the memory the next one checked: **reset what a case depends on
  inside the case**, or a failure names its neighbour.

- **Cold state goes at the end of a hot struct, and that is decided
  before measuring, not after.** Zihpm's counters are 352 bytes that
  almost no guest touches. They went beside `mcycle` and `minstret`,
  where they read best -- ahead of the FP registers, the state word, the
  fetch guard, the PMP and reservation state, every one of which moved
  by 352 bytes. This file records layout alone as worth 10% on the F746
  with byte-identical translations. Nothing was measured against the
  first placement; it was moved because the experiment that would have
  shown a difference cannot attribute it.

- **An instrument gets a reference table too.** Adding two mnemonics to
  the RV32 disassembler and printing them found three defects in what
  was already there: every mnemonic of eight characters or more ran
  into its first operand (`amoadd.wa0, a2, (a1)` -- the column padding
  was the only separator); `clmul` was decoded at funct3 0, which is
  reserved, so the real one printed `?zbb`; and an unrecognised funct7
  printed as the base operation, so `bclr` read as `sll`. Traces are
  histogrammed by mnemonic here to decide what to optimise.
  `test_disasm` holds 71 words to what binutils calls them, and nine
  reserved ones to `illegal`.

- **When there is no suite, ask the model directly.** Zawrs has no
  directory in riscv-arch-test, so nothing compared this core with Sail
  on it -- and "what does TW do to an instruction that might not wait"
  is exactly the kind of question two careful readings answer
  differently. `tests/arch-test/probes/zawrs.S` is seven cases read off
  the model's instruction trace: six agree, including the one that was
  in doubt (below M with TW set, `wrs.nto` is illegal *only* with a
  live reservation), and the seventh is a permitted difference that no
  self-checking test can hold. It turns "implemented as I read the
  specification" into "implemented as the reference model behaves" --
  and it is a test now: `ctest -L probe` runs every probe against Sail
  and Spike where they are installed, and skips rather than passes
  where they are not.

- **A second reference model is a second reading, and its
  configuration is part of its answer.** Spike (BSD-3; built by
  `scripts/fetch-spike.sh`, never vendored) was brought in for Zalasr,
  which no Sail release has. Its first three answers: Zalasr agreed on
  12 of 13 and the 13th is a choice the A extension leaves open (an SC
  after the hart's own store to the reserved word); on Zawrs it
  *disagreed with Sail*, trapping `wrs.nto` under TW with nothing
  reserved, as UDB's formal description also does -- a bound of zero is
  a legal reading; and on Sscofpmf it said S-mode's `scountovf` was 0
  where Sail and the emulator said 0x80. That last one was the
  invocation: Spike makes `mcounteren`'s counter bits writable only
  when Zicntr and Zihpm are in `--isa`, so its answer was about a
  machine with no counters. **When a model disagrees, read its CSR
  masks before its semantics**, exactly as this file says of
  `sail.json` -- and record a permitted difference in the probe
  (`probe-permitted:`), where the runner will fail anything that is
  not on the list.

- **A longer quantum is a coarser clock, and the workloads chosen to
  measure that could not see it.** The host's guest clock moves once
  per quantum. Raising the default from 4,096 to 32,768 for the SMP
  speedup (1.85x to 2.67x) was checked against a Linux kernel init, a
  contended guest and four single-core benchmarks -- all as fast or
  faster -- and written up as costing nothing. Then the build matrix
  failed `Zicntr-csrrc-00` and `-csrrs-00`, which read `time` twice
  about 11,000 instructions apart: pass at 8,192, fail from 11,000. None
  of the three timed anything short, so none could have failed.
  **Choose the measurement by what the change can break, then run the
  suites before writing the verdict** -- the doc said "nothing noticed"
  an hour before the suite did. The default is 32,768 only when cores
  really run in parallel, which is the case that pays for it.

- **A C library's thread pointer is start-up code, and ST's start-up
  does not have it.** picolibc keeps `errno` thread-local behind
  `__tls`; picolibc's crt0 sets it and ST's Reset_Handler does not, so
  on every board `errno` lived at address 8. Harmless where 8 is flash
  or empty ITCM -- which is why the F746 shipped -- and on the N6 it
  zeroed the `sub sp` at the head of `emu_jit_run`, so FreeRTOS never
  ran there. It presented as a port bug: banner, then a HardFault on a
  pc of 0 in the first JIT slice, with the task's SP drifted up into
  `emu_main`'s frame. Two A/Bs cleared the changes under suspicion; what
  found it was gdb -- break at the function's entry and after its
  prologue, see SP not move, dump ITCM, diff it against the ELF (one
  word), and set a hardware watchpoint on that word. **When code
  misbehaves on hardware, diff the code memory against the image before
  reasoning about the code.** And a TODO box was ticked on a misreading
  of "the board worked": ask what it ran, not whether it ran.

- **"Start operation achieved successfully" started nothing, for the
  whole life of the N6's `flash` target.** STM32_Programmer_CLI works on
  access port 0, which reaches the bus and not the Cortex-M55, so its
  `-g` was a request nobody received; and the image it wrote was the
  signed flash-boot one, 0x180400 below where the code is linked. The
  core sat in the boot ROM at 0x18003514 every time. The tell was
  available from the first run -- **ask the core where it is** (one gdb
  attach) before believing a tool that says it started it.
  `scripts/n6-load.sh` goes through ST-LINK_gdbserver on AP 1.

- **"The linker moved the hot path" was an explanation nobody had tested,
  and what it explained was a lucky number.** CoreMark on the F746 went
  140.0 to 152.8 across the FreeRTOS commit with identical translations,
  and placement took the blame. Shifting all of `.text` by up to 1.5 KB
  moved nothing; reordering functions with `-falign-functions` took the
  *old* tree from 140.0 to 148-149. The old figure was the outlier.
  What made order matter is that at 32 KB the board is translation-bound
  -- a tick-driven PC profile put 70% of samples in the translator and
  7.6% in translated code. **Before attributing a figure to layout, move
  the layout and see whether the figure follows** (`EMU_LAYOUT_PAD`),
  and **profile before choosing what to optimise**: the obvious next
  step, translating only hot code, was built on the same belief and
  bought nothing, because the code being retranslated was hot.

- **"Nothing is baked into a block" was true of the instructions and
  false of the fetch.** The G4MH translator's comment said it needed no
  generation because every lowered instruction reads only its operands.
  But translating a block answers "may this code execute" for all of it,
  and on G4MH the MPU answers that by mode and by area -- so user code
  ran from blocks built in supervisor mode, and from blocks built before
  an area lost its execute bit. **The fetch is a translate-time read of
  mutable state**; this file's staleness rule applies to it like any
  other.

  And the test for the context **passed with the context removed**, the
  first time. A decline recorded in user mode at the first instruction
  sat in the declined-pc cache, which -- without a context -- answered
  for the supervisor run as well; the supervisor block began one
  instruction later and the user run never reached it. **A cache in
  front of the thing under test can answer for it**: flush before the
  phase whose only protection is the mechanism being tested.

- **A contract every implementation met by being an interpreter.**
  `emu_cpu_ops_t::step` says "exactly one instruction", and all four
  frontends wrote it as `backend->run(cpu, 1)` -- exact for an
  interpreter, and under the JIT a block, or a chain of them. So gdb's
  `stepi` ran a block and a `continue` ran through breakpoints, and
  `gdb-check` passed throughout because it never passed `--jit`. Above
  the loop in `emu_gdb_run`, two comments described a block-at-a-time
  design that a later commit had replaced with always-step, leaving its
  helper defined and called by nothing; a compiler warning was the only
  sign. **When a test of a mechanism runs one backend, the claim is
  about that backend** -- the same shape as the guests that only ran
  `isatest` under PMP. Run against the commit before, the new checks
  fail on RV32 and PowerPC under the JIT and pass on ARMv7-M, whose step
  happened to call its interpreter. See [docs/gdb.md](gdb.md).

- **A size measured on one host is not a size on the other, and a size
  near the cache is a cliff.** "A memory access is a hundred bytes" was
  measured on x86-64, stood as the reason to change the Thumb-2 backend,
  and pointed at the slow path. The first measurement on Thumb-2 said
  something else as well: its emitters had always chosen the 32-bit
  `MOV`, `CMP`, `LDR` and `STR` whatever the operands. Choosing by
  operand took 60.8 bytes a guest instruction to 44.6 -- 27% -- and
  CoreMark's working set then fitted the 96 KB default, so translations
  fell from 29,862 to 294 and the run went **1.71x** faster; at 32 KB,
  where it still does not fit, the same change bought 1.12x. Size and
  time are not proportional near the cache's capacity, so **measure the
  size on the host that pays for it, before choosing which bytes to
  take** -- `-DEMU_JIT_BYTE_STATS=ON` prints it on the board.

- **A "before" build directory configured from the working tree is not
  a before.** Board runs flash with `cmake --build <dir> --target
  flash`, which rebuilds first -- so a baseline directory configured
  with `-S .` silently became the new code the moment the tree changed,
  and an A/B of the guard rewrite reported both arms at 14.29 with
  translation counts identical to the digit. This file's loudest signal
  again; the baseline has to come from a `git worktree` at the named
  commit, which reproduced the previous figures (15.70, 135.82) on the
  first run.

- **A check that runs before the thing it checks has switched on passes
  by not testing it.** `mmiobench` verifies the peripheral window's
  read-only holes, and it did so first thing -- before the JIT had seen
  enough passthrough accesses to inline the window. So against the
  inlined path it would have passed with the hole tests deleted: a
  board mutant doing exactly that fails only a *second* `verify()`, run
  after the kernels, and passes the first. When a mechanism arms on
  behaviour, run its checks after the behaviour.

- **What a build option costs is paid by every frontend it is compiled
  beside, and the default decides who notices.** With PowerPC compiled
  in, the bus tested the guest's byte order on every fetch and every RAM
  access, so the RV32 interpreter ran 6.1% slower in any build that also
  had PowerPC -- unseen for as long as PowerPC was off by default, and
  found the day the host default turned every frontend on, by
  measuring what RV32 paid for the company (callgrind: 65.15M host
  instructions alone, 69.15M with all four). The byte order lives in
  *which cache* an access hits now, not in a test on it, and PowerPC
  goes to its own cache directly: 65.30M, and PowerPC 5.6% faster too.
  **When a default changes, measure the configurations it now makes
  common.**

- **The commonest instruction in compiled G4MH code had no lowering, and
  the instrument that should have said so named it something else.**
  ADDI fell to the translator's `default`; `LD.HU disp16` was declined
  deliberately and never lowered. Between them 94% of what a G4MH DOOM
  run interpreted, and the run went 3.35x faster once both were lowered.
  The pair histogram had been built for exactly this and could not see
  it, twice over: its kind ignored `reg2 == 0`, so ZXB read as SATSUBR,
  and it counted *adjacent pairs* -- under a JIT the interpreted
  instructions come one at a time between blocks, so 36.8M of them made
  165,829 pairs. **Count single instructions to ask which one; count
  pairs only to ask what follows what.** And `declined ... (cached N)`
  with N in the tens of millions means one loop head declining forever,
  which a trace then names in one run.

- **A guest written for the interpreter cannot test a JIT's keys, and
  the fallback batch hides the one way it might have.** PowerPC's MMU
  guest had 150 checks, every one exact, and six of eight single-point
  defects in the new JIT-under-the-TLB machinery passed them: the
  interpreter re-checks the mode on every fetch, so no check ran one
  address twice under different conditions -- and a block only exists
  if something runs twice. Run, change one thing the block was built
  under, run again: that caught four more. The last two (MSR[IS] and
  MSR[PR] out of the context) still passed, because after an `rfi` the
  fallback interprets a *batch*, which ran into the target and checked
  the mode itself. **Only a call from a translated block goes through
  the dispatcher's lookup**, so the test has to loop first and call
  second. Same family as the IT-block fault test and the gdb stepi
  check: a mechanism is tested only on the path that reaches it.

- **MRET ran in S-mode and U-mode for as long as there were modes
  below M.** Its case in the interpreter had no privilege test at all,
  so from U with MPP = M it was machine mode for the asking. Both
  suites passed throughout and `isatest` never went below S, so nothing
  had executed MRET where it is illegal. It surfaced from a probe about
  something else: `sstvala.S` asks Sail and Spike what `stval` holds,
  and its `mret` case came back as a page fault from U. `umode.S` --
  every privileged instruction from U-mode -- then found WFI parking
  the hart there, and the two between them a 16-bit instruction's
  illegal trap naming its 32-bit expansion and triggers that read only
  their `m` bit. **A rule nobody has run from the side that must be
  refused is not implemented yet.** This file says to grep for the
  readers of a field and the callers of what you protected; for a
  privilege rule, run the instruction from every mode that may not,
  against something that is not this code.

- **A second core finds the state a first one never shared.** Two
  PowerPC cores run in parallel failed one run in five, and the new code
  was not why: the interpreter's decode cache was one array for both,
  so a core met its own pc and bytes in an entry whose decoded half the
  other had just rewritten (a `beq` raised illegal-instruction on core
  1), and the decoder built its X-form index on first use under a test
  of one entry -- which a second core saw true half way through the
  build. Then one in twenty: a `wait` from core 1's previous slice wrote
  WFI over the start the other core had just requested, and a parked
  core with interrupts off is never scheduled again. **Grep a frontend
  for file-scope mutable state before running it twice at once**, and
  run a parallel test forty times, not once: none of the three has a
  mutant that fails deterministically.

  Three costs from the same work, each measured before it was believed.
  **Retiring a TLB entry's blocks was slower than flushing them all**
  (2.41 s against 1.97 s) until blocks were indexed by page: the scan
  was 35% of host instructions at a refill every few hundred
  instructions. **A block entry growing from 72 bytes to 76** turned
  every lookup's index into a multiply, a million host instructions on
  PowerPC CoreMark. And **two cold paths LTO inlined into the
  interpreter's switch** cost every instruction two more -- the
  reservation code CoreMark never runs. Callgrind found all three; none
  was a guess that turned out right.

- **Two frontends running one program measure their compilers as well
  as the emulator.** PowerPC Quake took 2.8x RV32's guest instructions
  a frame, and the host profile could not say why -- translated code is
  `???` to callgrind. A trace binned by ELF symbol could, in one run:
  **63.2%** of what the guest executed was compiler-rt's float routines,
  `__addsf3` alone 35.1%, because the cross GCC can no longer emit the
  e200z7's FPU and builds soft-float. Clang's `-mefpu2` took that to
  0.1% and the game from 6.6 frames a second to 11.3 before the
  emulator changed at all. **Profile the guest by symbol before
  comparing frontends**, and read its compiler flags as part of the
  machine being measured: a soft-float build is a benchmark of the
  runtime library.

  The host profile was still the right second step, and it found the
  emulator's half: the block's FP helper decoded each instruction again
  (11.3% of host instructions) and the unit computed every operation
  through SoftFloat doubles (about four hundred host instructions).
  Its own helper, then exact results in integers, made it 14.5.

- **A 64-bit atomic is a library call on a Cortex-M, and the commit
  that added one was pushed without building a board.** `__atomic_load_n`
  on PowerPC's published platform clock (b9729d7) is a plain load on
  x86-64 and on ARMv7-M a call to libatomic's `__atomic_load_8`, which
  the firmware does not link -- so `f746-ppc`, the one board row with
  PowerPC in it, stopped linking, and nothing said so until unrelated
  work built it. The atomic is needed only where cores are threads
  (`EMU_SMP`); on a board they are tasks of one cooperative scheduler.
  The matrix row existed and was not run. **A change to a frontend is
  not finished until a board row that compiles it has linked** --
  `scripts/build-matrix.sh f746` is the few minutes that costs.

- **`-falign-functions` moves the emulator's code, and a translated
  guest runs from the JIT's.** A build able to start a second PowerPC
  core read 7.4-7.8% slower on crypto on the F746, at three function
  alignments -- consistent enough to call a cost. Removing the store
  guard, the one thing the second core adds to translated code, made it
  4% *slower* still. The core's state is 5,472 bytes of `.bss`, and
  `.bss` holds the code buffer, its tables and guest RAM: moving it
  alone (`-DEMU_LAYOUT_PAD_BSS`) spread a one-core build from 25.67 to
  28.74 with byte-identical translations, and the two-core figures sit
  inside that. Three layouts agreeing says something about the three
  layouts. **Move what the workload runs from** before calling a
  difference a cost -- for a translated guest, the buffer.

- **A suite whose cap exits 0 cannot fail a test that ends by looping.**
  64 of riscv-tests' 77 report from U-mode with an `ecall`; once the
  runner's exit call became M-mode only (1babe4e, for Linux), they
  trapped to their own handler, wrote the verdict to `tohost` and looped,
  and every one reached `--max-insn 2000000` and exited 0 -- pass or
  fail. For a month "77/77" meant 13 tests; with `ADD` broken, `rv32ui`
  reported 42 of 42. The script now requires a capped run to be parked
  in `write_tohost` and reads the verdict from `gp`. This file already
  says a capped run is not a halted one; **a harness must treat the cap
  as a verdict of its own**, and a change to how a guest ends -- here,
  who answers an `ecall` -- must be followed by asking which suites
  ended that way.
- **A callback that means "done" and "given up" cannot commit.** lwIP's
  TFTP server calls `close()` when a transfer completes, when its timer
  gives up on the client, and from `tftp_cleanup()`, and says nothing
  about which; the board committed all three, so an upload abandoned
  after one block ran 512 bytes as a guest -- every first upload after a
  flash, because that one erased the arena, the board went deaf, and the
  client gave up. What decides it is the data: a transfer is complete
  when its last block was short. Found by the first test that pointed a
  client at the board and then stopped talking, which no harness does
  on purpose.
- **A test that needs root is a test nobody runs, and a recipe nobody
  runs is wrong.** The host's copy of the IP stack was built by the
  matrix and exercised by nothing, "because pppd needs root" -- and the
  documented `emu-host --ppp <guest>` did not work: `--ppp` took an
  optional operand, which cannot be told from the image, so it named
  the guest as its device and printed the usage. `unshare -rn` gives a
  network namespace where a TUN device needs no privilege, and SLIP
  over it reaches the same stack: `scripts/check-host-net.sh`, seven
  seconds, the `host-slip` row. Before calling a check impossible
  without privilege, ask which namespace the privilege is checked in.
- **A lesson learned in one frontend is not applied in the next.**
  RV32's fetch path cost 9.3% for one branch before it was folded behind
  `fetch_guard`. ARMv7-M, written after it, sent every fetched halfword
  through two out-of-line calls to ask the MPU -- off in every guest --
  whether the address was execute-never: **a third of the interpreter**
  on the F746, found by the first board profile. Inline, CoreMark went
  302.5 to 178.3 host cycles an instruction. Profile a new frontend's
  interpreter on the board before calling its cost per instruction a
  property of the ISA.
- **A check in front of a cache is tested only by an access that hits
  the cache.** The inline fetch answers from the bus's fetch cache and
  so tests execute-never itself. The board suite's case fetched from the
  peripherals, which no cache holds, so the checked path refused it
  either way -- and the inline test could be deleted with all 54 stored
  `sys` answers still matching. The only case it decides is a region
  that straddles the boundary, whose lower half fills the cache with all
  of it; `test_fetch_execute_never` builds one, and fails 5 checks
  without the test.
- **A platform that keeps its own copy of shared plumbing keeps the
  bugs the shared one fixed.** The F746 and the N6 stage the guest
  image through `cmake/guest-image.cmake`, which picks the frontend's
  image and its load address. The F446 kept a copy from before that
  function existed, which always took `RV32_GUEST` -- so every G4MH
  firmware for it embedded RV32's `isatest`, ran it as RH850 code from
  0x2000_0000 and faulted at its first fetch, and its page said the
  pair had "never run", as though for want of trying. The matrix had no
  F446 G4MH row, and the link failed anyway on memory, so nothing ever
  got far enough to show it. When a function is introduced to share
  something between platforms, grep every platform for the copy it
  replaces.
- **A run on an instruction clock must not depend on how it is sliced,
  and that is a property to test, not a window.** The PowerPC watchdog's
  writes recomputed the core's next timer stop without ending the
  interpreter's stretch, so enabling it -- a deadline moved *earlier* --
  was noticed when the stretch ran out by itself: the reset landed at
  retired 42,924 at `--quantum 512` and 43,000 at 4096, and the board
  agreed with the host at the default, which read as confirmation. A
  latency check could not find it: a stale bound that ends *early* is
  harmless, and one that ends late is caught only if the slice boundary
  falls outside the window -- the INTC guest's check caught the mutant
  at 4096 and passed at 512. `tests/guest/same-at-any-quantum.py` runs
  a guest at three quanta and requires the same output and retired
  count, which catches it wherever it lands. **Two runs agreeing is
  evidence only if they were sliced differently.**
- **A device that counts instructions reads a translated chain's start.**
  The PowerPC STM counts the core clock, which the JIT advances only
  when a chain of blocks returns to the dispatcher -- the chain's count
  is in a host register until then. Its first test timed 1,000 loop
  iterations and read **900**: a clock that is behind reads *short*,
  and a span shorter than the code that ran is the tell. The time base
  never showed it, because `mfspr` is declined and so ends the block.
  ARMv7-M's SysTick has the same shape. Read such a device after a
  declined instruction when a test wants the rate, and say in the
  frontend's notes that a translated read is up to a chain behind.

- **A decode cache pays where decoding is expensive, and on a Cortex-M7
  it was not; the I-cache was the cost nobody had measured.** ARMv7-M's
  interpreter decodes from raw halfwords, the profile said decode and
  execute were half its time, and PowerPC's decode cache is worth 35% --
  so a cache was the obvious lever, and docs/TODO.md called it that. It
  was built three ways and on the F746 it lost or tied every time --
  still 3% behind with the I-cache taken out of the question -- while
  callgrind said the 32-bit version saved 3.5% of host instructions: on
  the M7 a field is one `UBFX`, and a lookup and an indirect branch cost
  more than the compares they replace. What the same work found
  instead was that the 8.6 KB run loop, fetched from flash through a
  4 KB I-cache, was 11-17% of the run and all of its sensitivity to
  layout -- in ITCM the three alignments agree to a cycle. And the move
  is not portable: on the N6, whose 32 KB I-cache holds the loop, ITCM
  was 4.8% *slower*. **Before optimising the code an interpreter runs,
  move where it runs from**, and measure that on every part it goes to.

- **Shared state kept as a copy in every instance is written in one of
  them.** G4MH's INTC2 -- channels 32 and up, one for the system -- was
  the upper part of an array in every core's controller. Registers and
  the host's lines go through PE0's, so only PE0's copy was ever
  written; the search read it correctly, and the acknowledgement, the
  priority lookup and the wake-up notice for a channel bound to PE1 used
  PE1's own untouched copy. The interrupt was taken late, vectored by
  the reset priority and taken again. Nothing had a second core take a
  global channel. The tell is structural: **an array whose upper part
  only one instance's code path can reach is not per-instance state**.
  Hold it once and make every instance reach the same object, and the
  question of which copy is current disappears with the copies.

- **A signal's name is not where it goes.** The U2B's watchdog has an
  NMI mode, and the obvious model raises an NMI. WDTBnTNMI goes to the
  PIC's Hi-Z control for the motor timers; the error reaches a core only
  through WDTBnTRES and the ECM, whose reset configuration enables one
  thing -- error 228, WDTB0's, as an internal reset -- so out of reset
  WDTB1 and WDTB2 do nothing at all when they fail. Three tables in
  three chapters said so (the WDTB's signal list, the PIC's inputs, the
  ECM's `ECMIRCFG7` reset value), and none of them is in the WDTB
  section. **Before modelling what a signal does, look up what it is
  connected to**, and read the destination's reset configuration as
  part of the answer.

- **A cache that refuses silently is tested only by an entry it will
  hold.** The data TLB fills a page only when the whole page has one
  answer, and refusing is correct and invisible. Three of sixteen
  mutants passed the first version of its test, and in each case the
  fill was right: the reservation case used a global in a page holding
  a locked PMP entry from `test_pmp`, and the ROM case a constant in the
  image's last page, which the ROM window covers only in part. Both
  checks ran the slow path whatever the probe did. A fourth defect was
  the test's own: `extern const char _start[]` read as a word compiled
  to four byte accesses, because a `char` array is not known to be
  aligned, and one store became four faults. **Before believing a cache
  test, show the cache served it** -- `-- dtlb -- fills` is in the stats
  line for that.

- **Emitted code that grows is a regression only the largest workload
  can show, and under a wall clock it looks like the guest doing more.**
  The data TLB improved every figure measured -- sv32bench 4.2x, CoreMark
  as a Linux process 6.25x, the initramfs boot 2x -- and made Yocto's
  login prompt slower, 64 s to 91. Inlining the probe grew the average
  block from 645 bytes to 977, udev's ~50,000-block working set left the
  32 MB buffer, and compactions went from 8 to 282. The tell was not a
  JIT counter first: the guest *retired 55% more instructions* to reach
  the same prompt, because its clock is the host's and every second
  spent retranslating is a second of timer-driven work. Not contention
  either: pinned to an idle core it held. At 64 MB it is 48 s, against
  62.9 for the parent at the same size. **After a change that grows
  code, run the workload that fills the buffer, and read `compact`
  before reading the time.**

- **What the interpreter's CSR and SFENCE paths call ends up in its
  loop.** The TLB's flush functions, reached from `rv_csr_write` and the
  SFENCE.VMA case, were inlined by LTO into the RV32 interpreter, which
  is one function; its register allocator then gave the fetched
  halfword a stack slot, and an M-mode guest that never touches the
  table paid 2% (65.11M host instructions to 66.47M on CoreMark).
  `EMU_NOINLINE` on the three entry points: 64.96M. The same shape as
  PowerPC's reservation code in its switch, in the next frontend. **New
  code reachable from an interpreter's rare cases goes out of line by
  default**, and callgrind on an M-mode guest is the check.

- **Where an interpreter asks a cache is decided on the board, and the
  M7 charges for a loop's shape.** The fetch table's first version read
  instructions through a host pointer inside RV32's interpreter loop:
  callgrind on x86-64 called it free, and the F746 ran M-mode CoreMark
  21% slower -- the hit path's 16-bit expansion was a third call site
  of `rv_decode_expand_c`, LTO stopped inlining it, and every compressed
  instruction's decode left ITCM for flash through a veneer. Fixed that,
  7.7% remained with the loop the same size and placement immaterial;
  reverting `rv_interp.c` alone gave the parent's figure to two digits,
  which is what named the loop's *shape* -- labels into its decode, a
  local hoisted for them. The kept version changes only which functions
  the loop calls. **A new call site of something the loop inlines is a
  decision you are handing to LTO**: check `nm` for the symbol
  appearing, and measure an interpreter change on the board before
  believing a host count, as the PowerPC entry above already says.

- **A comment describing a cache is not the cache, and this one had
  been wrong since the first commit.** Above the bus's RAM cache it
  said ROM was "cached for reads only", installed by the read slow
  path. Nine lines below, the read slow path said "Only RAM is safe to
  cache", and cached RAM alone. It could not have done otherwise: reads
  and writes share that cache, so a ROM region in it would let an
  inlined store write the image. So every read of `.rodata`, on every
  frontend and both backends, walked the region table for two and a
  half months. Under the x86-64 JIT that was 38.9% of Dhrystone's host
  instructions, and 19,867 of 19,870 loads sampled there were string
  literals. A read-only cache of its own cut 8.9% of host instructions
  from the run, and 7.8% of cycles on the F746. **Read the code under a
  comment that names a mechanism**, the same rule as a flag quoted in
  prose.

  **And where it was first put cost every interpreter.** Tested inline
  in `emu_bus_read`, beside the RAM cache, it got twice the gain under
  the JIT. It also took 0.85% more host instructions on ARMv7-M's
  interpreted CoreMark, which barely reads its image, all of them in
  `armv7m_run`: two more inlined tests at every read site changed the
  loop's code. At the top of the out-of-line slow path, the inline
  paths are what they were, and no row of seventeen rose by more than
  0.001%. This is
  the previous entry's rule again, for a header rather than a call
  site: **an `ALWAYS_INLINE` in the bus is part of every interpreter
  loop.**

  **A counter costs everyone who never reads it.** The JIT's window
  over the image arms on a count of image reads, and the first place
  for the count was beside the cache, in the read slow path. That cost
  RV32's interpreted Dhrystone 0.31% of host instructions and ARMv7-M's
  JIT 1.39%, and neither of them ever reads it. Moved to RV32's JIT
  load helper, the one place whose blocks the count decides, both are
  0.00%. **Keep a count where its question is asked.**

- **A threshold protects only the guests that stay under it, and a cost
  paid in code is paid by the guest at its cache's edge.** On Thumb-2
  the image window was in line first: 26 bytes on every load, armed at
  4,096 image reads so that RV32 CoreMark, at 1,143, never paid. ARMv7-M
  CoreMark reads a constant table 57,512 times and arms. It was already
  filling its 96 KB, so translations went from 1,653 to 3,615 and it ran
  42% slower, while Dhrystone ran 38% faster on the same build. In the
  shared memory stub the window costs no bytes per load, and that
  CoreMark is 3% faster instead. **When a fast path's cost is code on a
  fixed cache, put it out of line before gating it.**

  **And the flush that armed it was worth more than the window.** With
  the window from the start, RV32 Dhrystone on the F746 ran at 19.19
  host cycles an instruction; armed by use, 16.41. That read as "arming
  matters" until one flush was forced into the always-on build and
  nothing else changed: 15.96. The flush retranslates the steady-state
  loop into an empty buffer, in order, and that was the difference. The
  first attempt to test it could not: it flushed on the same count,
  which the window had stopped feeding, so the flush never fired --
  translations 201, as with no flush, was what said so. **When a change
  includes a flush, measure what the flush alone does**, with a trigger
  that does not depend on the change.

- **A guest linked for more RAM than the board has runs off the end
  before it can say so.** Every guest was linked for the shared 48 KiB
  and the F446 leaves 33.7, so once `isatest`'s `.bss` reached 44 KiB --
  11 of them padding around seven page-aligned tables -- it never
  reached `main` (the host shows it with `--ram 34504`: no output, the
  instruction cap), and the board's page said "no longer fits" while
  nothing failed. The F446's guests are linked for 32 KiB now, and
  `start.S` compares `__bss_end` with the sp it is handed before writing
  RAM: a guest that does not fit prints a line and exits 224.

  **The first version of that check was in the board's link script,
  and it was the wrong claim.** It compared the firmware's leftover RAM
  with `EMU_GUEST_RAM_KIB` and failed `f446-net`, whose IP stack leaves
  5.4 KiB -- where `hello` runs perfectly. The link region is a ceiling
  for every guest, not any guest's need; only the guest knows its own.
  (And GNU ld evaluates both sides of `||`, so `DEFINED(x) || x` is an
  undefined-symbol error, which is how `f446-g4` failed; use `PROVIDE`.)

  **Packing the tables then failed `sv32-4k-write` on every backend,
  and the test was wrong, not the layout.** It stores through `VA_RW`
  and reads the page underneath by name: one location by two names,
  and the compiler is told about neither. In one struct GCC hoisted
  the load above the store, which it may; as separate arrays it had
  happened not to. **Memory a test reaches through a translation is
  volatile**, because the alias is made by the MMU and no compiler can
  see it. A layout change is a test of every such assumption at once.

  And the 4 KiB stack every guest assumed was measured for the first
  time: `stack-depth` paints the window and finds the deepest write,
  116 bytes. It reads 0x800 against a 2 KiB burn and fails a 4 KiB one,
  which is what makes 116 believable.

- **The first fuzzer found the reference wrong first, and three more
  things no suite could see.** `fuzz-rv32-jit` runs the same bytes on
  the interpreter and the x86-64 JIT and compares everything; the
  details are in [docs/fuzzing.md](fuzzing.md). What generalises:

  - **The oracle is a reading too.** The first disagreement was
    minstret after a faulting load, and the *interpreter* was wrong --
    it counted every trap, ECALL and interrupt entry as retired. Sail
    and Spike settled it in one probe; reasoning about which backend to
    fix would have fixed the right one by luck.
  - **A translator that reads a field as an index translates the
    reserved values.** LOAD's spec was built from `f3 & 3`, so LD, LWU
    and funct3 7 became real loads, and funct3 4-7 stores became SB, SH
    and SW; JALR never looked at funct3. The interpreter's `default:`
    trapped on all of them. A suite of valid instructions cannot see
    this, which is the raw-encoding lesson from ARMv7-M, again.
  - **A decision taken before the information it needs is a defect
    waiting for the case.** Both backends fixed a block's chainability
    in the prologue and learnt it wrote an f register while lowering
    the body, so a float-move block left by a chained exit, skipped the
    tail that marks FS dirty, and an OS would not have saved the
    register. `isatest` holds it for the board, which shares the bug.
  - **A comment saying callers guarantee alignment is a claim about
    every caller.** With misaligned accesses on by default, the bus cast
    odd addresses to `uint16_t *`; UBSan said so on the first FLH that
    tried. And a 1% callgrind rise I put down to the fix's memcpy
    stayed with the old bus restored: it was LTO partitioning, which a
    change to RV32 files had moved under ARMv7-M's interpreter. **Bisect
    an attribution by reverting the suspect alone** before writing it
    into a comment -- it went into three.
  - **And the harness lied twice before it told the truth.** UBSan's
    `function` check reads a signature word ahead of every indirect
    callee, and a JIT block has none, so the first input faulted in the
    sanitizer. A register variable read after a call -- `check()` takes
    a0 for its own argument -- reported the name string's address as a
    JALR's link on both backends. Test the instrument on a case whose
    answer you know: a 2 KiB stack burn, a mutant, a revert.

- **A filter that keeps a harness safe also decides what it can never
  ask.** rawgen's filter kept every ARMv7-M operand in r0-r12, because
  an arbitrary write to sp or pc wanders off -- so no encoding naming
  either had been put to the board, and the frontend executed all 557
  that `--regs` then found the M7 refuses: `bfi pc` wrote an odd pc,
  `add.w r0, pc, #8` added. `fuzz-armv7m-jit` found it through UBSan,
  not a divergence -- both backends agreed, which is what a shared
  reference error looks like. G4MH's and PowerPC's fuzzers found one
  defect each: UB in G4MH's interpreter, and a cycle PowerPC's JIT did
  not charge for an interrupt, which its time base counts.

  **The board's table is not the manual's.** The M7 raises UNDEFINSTR
  for every UNPREDICTABLE register choice it was asked but three, which
  it executes: an LDM of one register, an LDM writing back over a base
  in its list, and REV or CLZ with their two Rm copies differing. A rule
  transcribed from the pseudocode would have been wrong both ways, so
  ask, and keep the answers (`test_sp_pc_board_answers`) where a host
  run can hold them. Ask the dangerous ones last: a load into sp that
  the board executed would have ended the run, and the emulator, which
  did execute it, stopped there instead.

  The rules cost the interpreter 2.3% on CoreMark (3.6% in one
  partition) and the JIT nothing. Three attempts at cheaper each read
  dearer -- out of line, forced inline, a pre-filter -- which is the
  same lesson as RV32's minstret fix: **measure every variant**, since
  at this size the compiler's choices move a row as much as the code.

- **The emulator was too strict as often as too lax, and the IT block
  was all strictness.** Asked about the 16-bit forms naming sp and pc,
  the F746 refused `cmp pc, r1`, `cmp r0, pc` and `blx pc`, which the
  frontend executed -- and *ran* `itt al`, which the frontend refused.
  That one refusal had hidden the rest: four cases about branches inside
  an IT block all "agreed" that something was UNDEFINED, because the
  emulator never got past their first halfword. Asked properly -- every
  mask of IT AL, firstcond 1111, and sequences built so a `mov` shows
  which way a branch went, six repetitions so the flags differ -- the
  M7 runs every IT encoding, lets an inner IT replace the block, runs
  B\<cond\> and CBZ inside a block on their own condition whatever the
  block's, and ends the block on any instruction that can write the pc
  -- taken, not taken, or skipped by the block's condition, so the
  instruction after a skipped `bx` runs outside the block and sets
  flags. It is the encoding that ends it, not what it did. The
  frontend refused all of it, under a comment that called each case
  UNPREDICTABLE "and reported rather than given an answer".

  Two things about the instrument, which failed first. The harness
  resumed a faulting probe four bytes on, which inside a one-halfword
  probe is the middle of the next instruction: both the board and the
  emulator ran off the end of the first faulting case, and the run said
  "board ran 1". And the first sequences ended their branches on the
  next member, so a taken branch and an untaken one looked the same --
  **when asking which way something went, make the two ways leave
  different state.** An ITE whose else-member writes r0, after a branch
  that skips it, is what separated "the branch obeys the block" from
  "the branch ignores it", and an instruction placed after a taken
  branch is what showed the block had ended: left running, the
  emulator's harness ran its next store conditionally and bus-faulted.

- **Callgrind said 2.3%, the board 10.3%, and both were right about
  their own machine.** ARMv7-M's sp/pc rules were written as inline
  predicates, measured on x86-64, committed with that figure -- and
  the F746, asked later, ran interpreted CoreMark at 158.27 host cycles
  an instruction against 143.44 before. `arm-none-eabi-nm` on the two
  firmwares said why in one command: `armv7m_dp_regs_ok` and
  `t32_dp_plain` had become functions in flash, called from the loop in
  ITCM through veneers, where before the plain-immediate handler had
  been inlined into it. x86-64 has no ITCM, no flash and no veneer, so
  no instruction count there could show it. Forcing the common test
  inline and the rules out of line won back most of it (153.69); the
  rest a PC profile spread across the loop, unchanged handlers included,
  which is code shape. And the profile reader's first version read the
  count and the samples in two probe attaches, each a reset, so the
  start-up had zeroed the samples by the second: 96% of them at address
  0. **One attach, one read**, when the target restarts on release.

- **A differential fuzzer cannot see what both of its sides share, and
  the seed written to reach a device found what the comparison could
  not.** Mapping each frontend's interrupt controller into the fuzzers
  needed programs that reach it, so 24 were written, and each was run
  alone with `FUZZ_SHOW=1` to see that it did what it said. G4MH's
  `plmr-lowered` -- a channel refused by PLMR after EI, then admitted
  by an LDSR lowering PLMR -- compared perfectly and took no interrupt.
  Nothing was wrong with either backend: `g4mh_sr_write` dirtied the
  interrupt check for PSW alone, so a ceiling lowered through PLMR,
  ISPR or INTCFG was never looked at again, and the manual says the
  very next instruction sees it. Both backends run LDSR in the
  interpreter, which is exactly why the comparison agreed.

  Three things about the instrument, each of which reads as a result.
  **What can legally differ has to be noticed as it happens**, not
  guessed from the end state: an interrupt a store makes deliverable is
  taken at the next instruction interpreted and at a block boundary
  translated, so the wrapper between the bus and each device asks the
  core, after every write, whether it would now take one, and sets the
  run aside before anything is compared -- or before the "ran past"
  check, which a late interrupt would otherwise trip. **The obvious
  check of a seed can be the broken part**: the first look at
  ARMv7-M's seven read their code as the configuration word, because
  `objcopy` writing to `/dev/stdout` truncated the four bytes already
  in the file. And **a stats line that counts the thing is how a
  silent failure shows**: `fuzz.sh` linked the seeds through gcc
  drivers whose default scripts put `.text` in a `flash` region, every
  one failed, and the first five-minute run said 0 of 37,617 compared
  runs had touched a device.

- **A block one core built ran on another, and the comparison that
  found it took one seed.** The fuzz targets got a second core, taking
  turns with the first on one thread -- which is how `--serial` and every
  board with more than one core run them, sharing one table of blocks.
  G4MH's translator inlines the region the stack is in by its host
  address, and a U2B program keeps its stack in local RAM through the
  SELF window: one guest address, a different memory on each PE. The
  block's context was the user-mode bit alone, so PE1 looked up the loop
  PE0 had translated and summed PE0's stack -- 0x501 where 0x510 was
  right, one cold iteration on its own memory and fifteen on PE0's.

  Nothing in the tree could have seen it, and not for want of
  multicore tests: the SMP guests take the stack the boot protocol
  hands them, in shared RAM, where every PE's window is the same memory.
  **A per-core alias is only tested by a program that uses it the way
  the part's own software would**, and the stack is the first thing a
  U2B program puts there. The fix is the rule already in this file --
  what a block is *for* goes in its context -- with the PE added; the
  SMP guest under `--serial --jit` translates 123 blocks where it
  translated 62, at the same retired count.

  And PowerPC's second core ran nothing at first, with every comparison
  agreeing: a core other than 0 comes out of reset held until another
  core starts it, and the harness had not started it. `FUZZ_SHOW=1`
  showed `core1.pc` at the reset address. **Agreement between two sides
  of a core that never ran is agreement about its reset state.**

- **A permitted difference stays permitted only while nothing
  computes with it.** The RV32 fuzz target allowed mstatus.FS to be
  dirtier under the JIT, because the privileged spec lets an
  implementation report Dirty when nothing changed, and the JIT marked
  every block holding an FP operation Dirty on every exit -- including a
  side exit taken before the FP instruction. Then a fuzzed program
  cleared bit 13 with `csrrc`: Dirty became Clean, Initial became Off,
  and the comparison saw Clean against Off, from which FP instructions
  trap on one side and run on the other. Both readings were legal; the
  difference between them was not one any rule about FS alone could
  absorb.

  It surfaced as a mutant "found by fuzzing", which is the second
  lesson: **a find is the mutant's only if the unmutated build does not
  make it too.** fuzz-mutant.sh replays every find on the restored
  build now, and the first verdict that would have been reported as a
  success was this.

  Making the JIT precise also exposed the interpreter: it left FS Clean
  when a compare or a conversion to integer raised a flag, and a probe
  (`probes/fsdirty.S`) had Sail and Spike both going Dirty -- and
  disagreeing with each other only when fflags did not change, which
  "potentially modified" admits both ways. Both backends now mark FS
  where the state changes: an f register written, at a block's first
  write (a later one implies it ran), or fflags changed. Marking at
  every write cost Whetstone under the JIT 3.00% of host instructions;
  at the first, 0.38%.

- **A rule the manual states per instruction cannot be enforced per
  value.** ARMv7-M's exception return is a property of the instruction
  that writes the pc -- BX, LDR, POP and LDM return; MOV pc, ADD pc and
  BLX branch -- but the run loop recognised EXC_RETURN by its value,
  before the fetch, whatever had written it. The status table said
  "implemented from the manual's pseudocode; not asked of the board",
  and the last session had already found the same mistake from the
  other end (a vector shaped like EXC_RETURN, fixed with a flag the
  producers set). Asked, the F746 branched for all three and took
  IACCVIOL. The emulator hung, and not where it was wrong: `mov pc, lr`
  with an FP frame's 0xFFFFFFE9 became a "return" to 0xFFFFFFE8, which
  is invalid, so INVPC deactivated SVCall under its own handler, and
  the test's recovery -- written for the board's behaviour -- looped.
  **A value-shaped check needs every producer to say whether it meant
  it**: the three writers now set the flag the vector and the frame
  already set.

  The board's first answer also looked like a quirk: it stacked
  0xFFFFFFE8, not the 0xFFFFFFF8 branched to. A scan of ten targets
  from both modes stacked each exactly; lr had been 0xFFFFFFE9 because
  earlier tests had used the FPU. **A strange number from the reference
  is a question about the test's own state first.**

- **A dictionary gives the words; the seeds give the sentence.** Without
  the hand-written device seeds no fuzzer found a device mutant in
  300 s, so each target got a libFuzzer dictionary of the instructions
  that reach its devices. Sixteen sessions later the dictionaries had
  multiplied the compared runs that touched a device (RV32 from 10 to
  855 in one pair) and produced the only runs that took an interrupt
  -- and found nothing. Then the dictionaries' own composed sequence,
  the proof that the tokens fit together, turned out to pass under the
  mutant it was meant to catch: it ended at the enable, the rest of the
  program was the ECALL fill, which the JIT also runs in the
  interpreter, and the interpreter took the interrupt on both sides.
  One translated instruction after the enable and the backends
  disagreed. **A test input is checked against the mutant it is for**,
  not only against the unmutated build; the fixed tokens still found
  nothing in another eight sessions. Reach is not detection: the
  relation the mutant hides behind -- enable, then translated code --
  has to be in the input, and four tokens in order with nothing between
  them that traps is a sentence random mutation does not write in five
  minutes.

- **A value read once for a span is stale for every write inside it.**
  A translated IT block read xPSR at the IT instruction and, around
  every member that accessed memory, put that value back with the
  member's ITSTATE -- so that a fault inside the block would stack the
  right state. A member before the access that wrote xPSR itself
  (SMLABT setting Q) was undone at the access, in the live register and
  in the stacked frame alike. It needed a Q-setter, an IT block and a
  memory access in one block; the fuzzer found it during the dictionary
  sessions, in an input with no device in it, where a fault made the
  stacked copy differ. The `itblock` guest now checks Q across an
  access, and on the F746 it fails with the old translator.

- **A run that never finishes may be a cliff, not a hang -- and size the
  working set before changing the policy.** Whetstone did not finish in
  120 s on the F746 at a 32 KB code cache and ran in 1.65 s at 64 KB;
  CoreMark at 32 KB completed with 8,485 compactions, so "eviction" was
  not the answer by itself. A host runner with the board's tables
  reproduced it in five seconds (1.9 MIPS, 516,732 translations). Two
  readings of compaction's histogram were wrong in turn -- first that
  the hottest bin overflowed the budget and nothing was kept, then that
  the running loop was evicted for want of counts, which keeping the
  youngest blocks would cure: it tripled the compactions and cured
  nothing. Logging every translation's pc and length answered it: one
  cycle of 68 blocks, 57.6 KB of x86-64 against a 24 KB budget, each
  block translated 6,400 times. No order of eviction holds a cyclic set
  larger than the cache; only translating less of it can, and that is
  the fix the TODO now describes.

  The fix took three tries, each measured on the host with the board's
  tables. Giving up on a pc after it had been evicted four times took
  Whetstone at 32 KB from 1.9 to 24 MIPS -- and no further, because the
  fallback interpreted a *batch* of instructions, the batch stopped
  mid-block, and the dispatcher translated a new block from there:
  1,412 marks for a cycle of 68 blocks. Interpreting to the first jump
  instead brought translations from 19,666 to 4,350 and the speed only
  to the interpreter's, because the cycle's blocks reach the limit
  together and were all given up. Four marks per compaction let it stop
  when the rest fitted: 42 MIPS, and on the F746 4.06 s where it had not
  finished, CoreMark x650 at 32 KB 78 s to 44. **A remedy that acts on
  everything that qualifies at once overshoots when everything
  qualifies at once**; and the fallback's own side effects -- where it
  leaves the pc -- are part of the load it was meant to relieve.

- **A build setting that changes the layout is measured as a layout
  change, and the hazard it insures against is tested before every
  build pays for it.** One LTO partition was the TODO's answer to a
  1.07% move of ARMv7-M's interpreter for a change to RV32 files. On
  the host it is a different program -- ARMv7-M's interpreter 5.5-5.9%
  fewer instructions, RV32's 0.2-0.5% more -- and a link of 29.6 s
  instead of 5.5. The hazard did not recur in four A/Bs built both ways
  (two ARMv7-M-only commits, cold code added to RV32 and to G4MH): no
  other frontend's row moved by more than 0.09%. So it became what an
  A/B builds, `-DEMU_LTO_PARTITION=one`, with `callgrind-ab.sh` printing
  each side's -- not the default. On the F746 it read within 1.3% on
  four rows and 17.5% slower on RV32 Dhrystone under the JIT, with the
  same translations and flushes; `EMU_LAYOUT_PAD_BSS` moved that figure
  between 19.90 and 16.53 and left the default build's alone. One
  partition orders `.bss` differently, and the placement of something
  in it is worth 21% on that row, twice what this file had said layout
  could do.

- **A reference that declines what it does not model checks only what
  is left, and modelling more is a test of the checker.** `fuzz-ir`
  needed `emu_ir_interp` to run the IR before the passes, so it had to
  model everything a block holds -- and it had never had ADDI, ANDI,
  ORI, XORI, the rotates or the multiplies. Every block holding one, which
  is most of them, had been declined by `EMU_JIT_DIFF` for as long as it
  existed. Given them, the checker reported mismatches on guests that are
  right, and each was the checker: a block closing on itself ran once in
  the reference and to the loop cap in compiled code (HEAD already
  reported these on CoreMark, on loops with no ADDI); the framework put
  back only the integer registers and the pc, so the FP registers and
  mstatus the reference wrote were still there when the compiled block
  ran, and Whetstone's `__kernel_cosf` took the other branch; and the
  reference read isatest's APLIC claim register before the compiled code
  did, which then read 0. Its counters were not even printed: the line
  went when the board's and the host's reports became one, and three
  documents went on quoting it. And no build-matrix row built the
  option: the first that did found the unit tests no longer linked.

  The fuzzer itself found three in its first twenty minutes of runs. Two were the
  reference -- a NaN that was the host's instead of the canonical one
  both lowerings produce, and `-(int32_t)` of INT_MIN -- and one a pass:
  a read of the register that is the pc forwarded across a SETPC, after
  which `pass_dead_puts`, seeing no read of the pc, deleted the SETPC.
  No frontend reads r15 twice across a SETPC today; `emu_ir.h` says a
  register may be the pc, and that is a promise to the next frontend.
  **A contract is tested by building what it allows, not what today's
  callers happen to emit.**

  And the first mutants said as much about the generator as about the
  code. A zero-register mutant that took the check out of one side of
  the pass changed nothing, because the other side still refused; a
  window guard bounded by the last aligned slot instead of the last byte
  is the same test whenever the window's size is a multiple of four, so
  it could not be found until the machine had RAM of 4,093 bytes in a
  buffer that ends there. **A mutant not found is first a question
  about the mutant.**

- **A guest with no clock can run the board's.** ARMv7-M's peripheral
  window was RV32's change in three lines, and measuring it was the
  work: in this emulator SysTick counts instructions, so a guest's
  timings of its own kernels are equal by construction. The guest
  starts TIM2 through the window it is measuring and reads it around
  each kernel -- 5.5x to 13x on GPIOB, the RAM controls within 3%. And
  the checks ask for BFAR, not only for a fault: with the backend's
  hole tests removed, a store that should have faulted left BFAR
  holding the previous round's address, which a count of faults alone
  would have taken for this one. **A fault test checks the address**,
  again.

- **A comment that names a limit is half a rule: read what the code
  does at the limit.** `rv_mmu.c` said the top two bits of a PPN
  "cannot address anything here", and masked them -- so a PTE naming
  8 GiB up read the page 8 GiB down. Every suite passed, because no
  suite's page table names memory a 32-bit bus does not have, and the
  interpreter-against-JIT fuzzer could not see it, because both backends
  walk with the same code. A reference written from the spec, sharing
  nothing with `rv_mmu.c`, said "access fault" in its first minute,
  and Sail and Spike agreed (`sv32ppn.S`).

  It also asked two questions the spec leaves open, and the probe is
  how they were answered rather than argued: whether a page table may
  sit in a device -- Spike's walk reads it, as this core's does; Sail's
  refuses it, so it is the platform's to say -- and which part of a
  split access reports first. **Where the models disagree with each
  other, the difference is permitted, in the probe, in writing**; where
  they agree, the emulator moves.

  The second defect came only after the generator was made to reach
  RAM untranslated: an M-mode access half inside an unlocked PMP entry
  went through, because the hart skipped PMP in M whenever nothing was
  locked -- "an unlocked entry does not restrict M", which the spec's
  matching rule, stated first, contradicts for an access straddling one.
  The shortcut was right for every aligned word, which is why the fix
  kept it for them. Two mutants had gone unfound for the same reason
  the defect had: the addresses an M-mode access used were the ones the
  page tables were built for, which are not RAM untranslated. **A
  generator's address choices decide which half of the machine it
  tests.** And the isatest check written for it first passed against the
  defect: C split the known-misaligned word load into two halfwords,
  neither half inside the entry. A test of an access shape is written in
  assembly.

- **Pin what every block touches; the linker's order is not a
  placement.** One LTO partition made RV32 Dhrystone under the JIT
  read 19.30 host cycles an instruction against 16.42, and a 256-byte
  shift of `.bss` brought it back -- 21%, twice what this tree said
  layout was worth on the board. Moving the guest's RAM alone, five
  ways, moved nothing. `nm` on the two builds had the answer: the
  default put the hart in the DTCM by luck, and one partition, ordering
  `.bss` with the code buffer first, filled the DTCM with it and left
  the hart in SRAM1, behind a 4 KB D-cache that translated code goes
  through for every guest register. The shift had only moved which
  cache sets the hart shared. Pinned, it read 16.19-16.25 at every
  shift, and the wall clock agreed.

  The linker script had a `.dtcm` block for exactly this, with a
  comment predicting "the day the hart struct or the JIT code cache
  slid past the boundary into SRAM1" -- and nothing was ever put in it.
  **A placement the source never asks for is an accident that has not
  happened yet**: all four frontends' core state now asks
  (`EMU_HOT_DATA`), and in the default build nothing moved, which is
  what an accident that had not happened looks like.

- **Writing the reference is the first test it runs.** fuzz-g4mh-mpu's
  reference was written from the U2B manual's protection section, its
  cause table and the instruction pages, one rule at a time beside the
  code that should keep it -- and that found every defect it has: cause
  codes that were not the table's (MIP `30H` for `90H`, MDP `31H` for
  `91H`, MAE `62H` for `C0H`, FETRAP moved to `90H` "because it
  collides with nothing" when the collision was with this file's own
  wrong MDP), no detail in FEIC's top half, a doubleword checked a word
  at a time, a fetch checked at its first halfword, SET1's Z moved
  before its refused store, POPSP loading sp, CAXI setting no flags.
  When it first ran it found none of the core's -- it found its own
  harness starting the cores from the reference's finished registers,
  and the disassembler printing POPSP as `di`. Then every fix, reverted,
  was found in seconds to two minutes (24 mutants). **A reference earns
  its keep twice: once in the reading, and once in the mutants that
  show the run would have caught each reading's absence.**

  Two of the defects sat under comments that argued them away. The
  fetch: "every MPU bound is 4-byte aligned ... so the straddle case
  ... cannot happen for a halfword-aligned pc" -- a 32-bit instruction
  at `...E` crosses a word boundary, and the comment's own premise is
  the boundary. FETRAP: a constant chosen to avoid another is a reason
  to check the other against the table first.

- **A suspicion read from code is a question for the board, not a
  fix.** ARMv7-M's `mpu_permits` checks an access's first address only,
  and the ARM ARM says an unaligned access faults at "the actual
  address that faulted". The F746, asked across a region's end into one
  that refuses it, faulted at the first refused byte and had written a
  store's bytes before it -- and so had the emulator, interpreted and
  translated, because the interpreter already splits an unaligned
  access into bytes before the check, as MemU does. fuzz-armv7m-mpu
  then found nothing, which is a result only because fifteen mutants of
  the rules it holds were each found. **A null result is the mutants'
  to vouch for.**

- **An unpinned checkout is a configuration nobody chose.** The build
  matrix, run from a fresh worktree to keep this tree free, failed
  arch-test-I in seven rows. Nothing in the change touched RV32: the
  worktree had cloned riscv-arch-test anew, at a head committed that
  morning, whose framework refuses Sail older than 0.16, and this host
  has 0.13.1. The main tree's checkout was from August and every figure
  quoted here came from it. `run-arch-test.sh` fetches that commit now
  (`ARCH_TEST_REF`) and warns when a checkout is anything else. **A
  third-party input is pinned the day it is first used, or a fresh tree
  is a different experiment.**

- **A harness's own steps follow the core's conventions, or they test
  the harness.** Every early report from fuzz-ppc-tlb and fuzz-rv32-vm
  was the harness: `ppc_spr_write` returns `PPC_EXC_NONE`, which is
  0xFFFFFFFF, and a check for zero aborted on every success; the same
  call, made after a run had left the core in user mode, was refused as
  privileged while the reference counted the PID as written; RV32's
  ECALL hook, which ends a run, writes its result to a0; and a fence
  after every run -- harmless to correctness -- moved the JIT's
  generation each time, so no block was ever entered twice. That last
  one reported nothing at all: the stats line said 76,295 translations
  and 76,295 block entries. **A staleness test shows reuse in its
  counters, or it has not asked** -- the same rule as a cache test that
  must hit the cache.

  And a mutant reported "pre-existing" four times over -- the unmutated
  core failing the mutant's input -- and each time it was the harness
  again: a run whose own store rewrote a live PTE, with no fence before
  the next fetch, where the spec lets either mapping answer and the two
  backends chose differently; a megapage over RAM that reached the
  M-mode trampoline the reference did not know was memory; and a new
  step that wrote an entry over the code without the rule that keeps
  code the identity, so the cores ran RAM while the reference ran the
  slot. The driver's replay on the unmutated build is what told these
  from findings; the reference now aborts with "the harness let slot
  code translate" rather than reporting a disagreement.

- **A return that restores state from a register restores only what the
  manual names, and a register user code may write is an input to every
  instruction that reads it.** G4MH's CTRET put all of CTPSW into PSW.
  The manual restores PSW's five flags; CTPSW is a UM register; so user
  code could load it with 0 and CTRET into supervisor mode. Nothing had
  noticed because nothing checked privilege anywhere -- LDSR could
  write PSW's UM bit directly -- and the first privilege check written
  (for LDSR) is what made the second door visible. **When privilege
  arrives, list every instruction that writes the mode bit and every
  register it reads from.**

- **A field's top bits may live in another field.** CACHE's cacheop is
  seven bits, and its top two are reg2's low two: the interpreter
  decoded reg2 `0x1C` alone, so four of the five cache operations were
  reserved instructions. Its comment listed all five by name, from the
  manual's table -- correct prose over a decode that reached one. CC-RH
  settled it in one line (`cache 0x20, [r6]` is reg2 29). This is
  "enumerate the slot against the vendor's assembler" again, for an
  instruction whose slot the comment said it had read.

- **A cause that is a range is a range at every reader.** UCPOP is `80H`
  to `82H`, one per coprocessor. `g4mh_exc_is_fe` and `handler_address`
  listed `80H`, the only one anything raised, so the first `81H` -- an
  FXU register read with CU1 clear, which arrived with the permission
  check -- was taken at EI level and vectored to SYSERR's slot. The
  test that found it was a row of the permission table written as data.

- **A second path to an array goes through the first path's function.**
  LDM.MP loads MPU entries "regardless of the value of MPIDX", so it
  was written to the entry array directly -- and so skipped everything
  the window's write does: the masks (an entry held bits an LDSR of the
  same word drops), the generation (a translated block kept running
  after LDM.MP took execute away), and later SVLOCK. Its own unit test
  asserted the unmasked words: a value the implementation computed.
  `g4mh_mpu_entry_write` is now the one function both reach.

- **Two documents from one vendor are still two readings.** The G4MH
  frontend was built from the U2B hardware manual; the virtualization
  manual restates the same CPU system. Held against each other: FPE and
  FXE are EI level in both tables (this frontend took them at FE level,
  and no test asked which save registers an FP exception used); MDP's
  MS bit is "a misaligned access" in one and "LD.DW or ST.DW at a word
  boundary" in the other, which is the only case MS can occur here at
  all; and MCR.OV is "includes" in both register descriptions and
  "crosses" in both results tables, which is the reading kept. Where
  they agree word for word (MEI, the permissions) the agreement rules
  out a transcription, not a misreading. And a chip's manual can
  describe a different core than the one modelled: the MPC5675K's e200z7
  has 64 TLB entries, the e200z759n3 this PowerPC frontend follows 32.

- **The board answers what was asked, and the next question is in the
  answer.** Asked for BFAR when an unaligned load runs off the end of
  RAM, the F746 said: the first byte outside, as the emulator had it.
  Asked the same of a store, it said something nobody had asked: the
  fault is imprecise -- IMPRECISERR, no BFAR, taken later -- and the
  emulator had raised every store's bus error precisely at the store.
  Modelling it on two backends was the work: the interpreter takes a
  pending fault between instructions and the JIT between blocks, and a
  trapping helper stops a block *before* its instruction retires. The
  store helper now runs its instruction again through the interpreter,
  counts it and stops the block; the interpreter fallback had to be
  taught the same, which fuzz-armv7m-jit showed within the hour (68
  instructions apart). **An asynchronous event made deterministic must
  be made so on every path that can raise it.**

- **A test that enables what it never set up makes every later result
  depend on the layout.** `sys.c`'s `t_ids` wrote `0xFFFFFFFF` to CCR to
  see which bits stick; on the M7 that turns on both caches without
  invalidating them. The board had logged one value twice in every run
  since -- a write lost in the D-cache when CCR was put back -- and that
  was read as a board quirk. Adding tests 1,000 lines further down then
  hung the board in a HardFault loop at the middle of a `bl` inside
  `t_ids`: the I-cache's contents, whatever they were, ran as code at
  that layout. The console, polled and stuck behind a looping fault,
  showed only the first line, which pointed at the wrong test; `gdb`
  through probe-rs showed the frame, and the stacked pc being half an
  instruction showed it was not code anyone wrote. **A difference that
  every run shows is a defect until it is explained, and "the board
  hangs after the first test" is a question for the core, not the
  console.**

- **A privilege check is a rare path, and a rare path inlined is paid
  by every instruction.** G4MH's LDSR permission check, written in the
  interpreter's switch, and GCC splitting `g4mh_sr_write` to put its
  head at every caller, grew the run loop by 1.5 KB; CoreMark, which
  executes none of it, read 2.2% slower interpreted on the F746 at three
  layouts -- the loop sits in ITCM, so moving `.text` could not move it,
  and the number not following the pad was the sign it was code. Out of
  line (`g4mh_ldsr`, `g4mh_stsr`, `cache_op`, `EMU_NOINLINE` on the
  write), 0.4%. The JIT's figure did follow the pad (-0.4% to +2.8%):
  the same A/B, two different answers, told apart only by moving the
  layout. This is the `EMU_NOINLINE` rule again, for a check this
  session added on purpose.

- **Code that sets a status bit no test reads is a reading nobody has
  checked.** The ARMv7-M frontend set STKERR, MSTKERR, UNSTKERR and
  MUNSTKERR on paths no unit test, fuzzer or board test reached --
  `fuzz-armv7m-mpu` keeps its stack in a region every access may use,
  so that every fault can be stacked, which is exactly the filter that
  made a stacking fault impossible to ask. Asked, the F746 disagreed
  three ways: a frame pushed into nothing is a store's bus error,
  imprecise, and the exception it was for is entered anyway (STKERR is
  never set); a frame is checked by the MPU with the privilege of the
  code it belongs to, pushed and popped; and a frame that cannot be
  popped is a tail-chain leaving it where it was, where the frontend
  pushed one of its own and the recovery looped. What it had half
  right -- a refused frame's MemManage against the original -- is the
  ordinary ranking of two pending exceptions, which the code had
  replaced by a comparison with the interrupted priority alone. **Grep
  for the readers of a status bit as for a flag's; a bit with none is
  untested behaviour, and the filter that keeps a harness safe is where
  to look for it.** And the harness's own reading was wrong once on the
  way: `MSR faultmask, 0` is ignored at priority -1, which FAULTMASK
  sets, so the test never cleared it and the next SVC locked the core
  up -- in the emulator, which said "an instruction it could not
  execute" at a perfectly good `msr`. And code no benchmark runs still
  cost one: the fix made `return_fault` small enough to inline into
  `armv7m_exc_return`, itself inlined into the run loop, and LTO moved
  `t32_dp_reg` out to keep the loop's size -- interpreted CoreMark 1.5%
  slower on the F746 at three layouts, back within layout noise with
  the rare paths `EMU_NOINLINE`. The loop's call list before and after
  (`objdump` of `armv7m_run`, its `bl` targets counted) said which
  handler had left.

- **The input nobody fuzzed held the worst defects in the tree.** Four
  targets for what arrives from outside the guest -- an image, gdb's
  packets, a TFTP or gdb upload, a guest's virtio rings -- found sixteen
  defects, ten by running and six while being written, against eighteen
  in all the CPU targets before them. Three are memory corruption a
  peer on the board's link could cause: `qSupported`'s reply overran a
  64-byte stack buffer on *every* gdb connection to a board, because
  the only configurations ever tested lacked either the target
  description (test_gdb) or the flash ops (gdb-check, with no network);
  `m0,80000080` doubled its length past 32 bits and wrote hex past a
  1 KB stack buffer; and an upload could commit an image longer than
  the arena, which on the F746 ends where flash does. The same `2u * n`
  was in `M` as well, and wrote 490 bytes of an earlier packet's
  leftovers from a 19-byte one -- found by reading, since the fuzzer
  needed a length of 0x80000000 *and* a long hex packet before it.
  What made the targets work: an oracle that counts something only the
  bug changes (bytes of guest memory written per packet, a reload per
  completed upload, every byte of every buffer against a shadow);
  inputs that carry a checksum and a command, or a driver's whole
  request, since random bytes reach neither; and state reset per input
  -- `emu_image.c` and `net_tftp.c` keep theirs in statics with no
  reset, so the target `#include`s them. And one decision: TinyEMU's
  chain walkers, which a self-linked descriptor sent round for ever, are
  `static` and can only be patched; the patch is kept beside the file.
  **Fuzz the bytes that cross a trust boundary first; they were the
  last.**

- **Give the next change to the copy before writing it twice.** G4MH's
  JIT had its own copy of interrupt acceptance, and three features had
  each landed in the interpreter's and been found missing from it; the
  register banks would have been the fourth. They went into one
  function both call, `g4mh_cpu_take_eiint`, written first -- and FENMI
  into `g4mh_cpu_take_fe` the same way. Writing the banks from the
  manual found what nothing had read: every system register was stored
  as written (PSW.CU2 settable, RBASE movable, PID read 0 because
  nothing set it), EIRET and FERET jumped to an odd saved PC, CHBII and
  CFALI never saw their address, and FEINT set PSW.EP, which an
  interrupt clears -- no test had looked at EP after one. And one of
  sixteen mutants survived a test that called `g4mh_resbank` directly:
  MEI is decoded from the faulting *instruction*, so only a guest
  running RESBANK could see its row was missing. **A field derived from
  the instruction is tested by an instruction.**

- **The product manual's limitations section was the FPU's
  specification.** Writing the FXU from R01UH0923EJ0130 3.2.6.2 meant
  reading 3.2.6.1, which it repeats for the FPU -- and the FPU broke it
  nine ways, each under a comment that said otherwise or called the
  answer unknowable. An invalid result was RISC-V's canonical
  `7FC0 0000H` ("payload propagation is unverified") where table 3.128
  says `7FFF FFFFH`, and says which quiet NaN wins; a NaN converted to
  an integer was `7FFF FFFFH` where it is the most negative one; MAXF
  and MINF flushed subnormals and raised E, which the manual exempts,
  and chose between zeros by sign where it names an operand; subnormal
  results were never flushed, tininess was detected after rounding, and
  FN did nothing; FPSR's cause bits were rewritten by every instruction
  where they change only on an exception; FPEPC was never written;
  FPSR came out of reset 0 under a comment saying FS was set out of
  reset; and FPST, FPCC and FPCFG were plain storage under a comment
  saying `g4mh_sr_read` routed them. One element, `g4mh_fp.c`, does all
  of it for both units. The instrument that should have seen part of it
  could not: the instruction-coverage script counted every result but
  RIE as executed, and out of reset CU0 is clear, so every FP
  instruction was UCPOP before it was decoded -- the declined CVTF.HS
  and CVTF.SH sat in its 251/251. With the coprocessors on, the commit
  before scores 249 of 310. Of 66 mutants of the work, 61 were found at
  once; three more once a test asserted what the first set only implied
  -- a comparison's signalling NaN, FXXP accumulating, and *where* FXE
  went: without its vector it reached a HALT through 0x10's NOPs, and
  the test had checked only that the run stopped -- one once a NaN met a
  CMPF.S4 fcond above 7, and one, FXINFO's write guard, was equivalent
  and went. And the board found a cost no FXU instruction caused: JIT
  CoreMark 2.7% slower, consistent across five layouts each side, with
  identical translations -- and 1.9% with the FXU compiled out. The PC
  profile said `g4mh_jit_count` had become a function of its own, called
  from flash once a block: LTO had stopped inlining the framework's
  per-block hooks into the backend's wrappers, a decision the added code
  tipped. Forced inline, with the interrupt acceptance out of line, the
  row is faster than before at every layout and a tenth as
  layout-sensitive. **Where a manual has a section on what the product
  does where the standard is silent, that is the specification: read it
  before writing "unverified". A coverage instrument must get past the
  gate it is measuring behind. And a hook called once a block is not
  LTO's to decide.**

- **Read the harness before saying what it cannot ask.** Asked to check
  the PowerPC frontend's byte order without a GPL emulator, I widened
  `cases.py` to a little-endian alias page -- and wrote, in a commit,
  its docs and a lesson, that nothing had ever run one because
  fuzz-ppc-tlb "clears `MAS2[E]` in every entry it writes". It clears
  the bit only on the entries over its code and vectors (`make_safe`),
  so the program it runs is itself; its data pages keep E, and its
  reference already modelled the byte order, the misaligned assembly
  and the straddle's DSI, with a count of little-endian accesses in its
  stats line. One line read out of its function -- `*m2 &= ~(... |
  PPC_MAS2_E)` -- became a claim about the whole harness, and the
  claim went into four documents before the function was read. The new
  cases were still worth having (the byte-reversed, indexed and
  reservation forms and VLE on such a page, in ctest), but the finding
  was not a finding. **A grep hit is a line, not a behaviour: read the
  function it is in before it becomes a sentence.**

- **A key the framework keeps once was handed per core.** G4MH's JIT
  generation was a field of each PE, and the framework compares the
  one it is given with the one it last saw, flushing on a difference.
  Where the PEs take turns on one thread -- `--serial`, a board -- they
  share a table of blocks and that one comparison, so as soon as one PE
  wrote an MPU register its counter was ahead and every switch to
  another PE flushed every block: 19 flushes in 2,416 instructions of
  `test_mc_one_generation`, against 3 without the write. No guest had
  written the MPU, and the TODO's measurement said "none today" for
  that reason. PowerPC had made its counter one for all cores for
  exactly this; G4MH's is the same now, atomic for `EMU_SMP`, and in
  hot data beside the cores. The test is a difference -- the run with
  the write against the run with two NOPs in its place -- because
  bringing the PEs up flushes too, and an absolute bound written first
  failed against the fix. **What the framework holds once must be handed
  to it once: a per-core value in a per-thread slot is a value that
  changes at every switch.**

- **An attribute that did nothing was credited with a gain.** The FXU
  commit said G4MH's per-block JIT hooks were "forced inline", and the
  board said the row was faster. `nm` on that very firmware showed both
  hooks still functions behind 4-byte wrappers: `EMU_ALWAYS_INLINE`
  does not reach through the frontend's function pointer, and the gain
  came from the same change's other half, a smaller `take_irq`. Checked
  across the other frontends, the shape was everywhere -- a tail branch
  in flash into a hook in flash, once a block -- and the framework had
  the remedy for half of it already: an `irq_pending` flag it tests
  inline, which RV32, PowerPC and ARMv7-M bound and G4MH did not. With
  that bound and the `count` hooks in ITCM, CoreMark under the JIT is
  1.4% (ARMv7-M) to 6.3% (G4MH) faster at every layout. And one figure
  looked like a defect: G4MH retired 25 more instructions -- its
  CoreMark prints a speed measured by a timer that follows the host's
  clock, and a faster firmware prints a longer number. **Read `nm`
  after an attribute, not only before; and where a frontend differs
  from the other three, ask why before working around it.**

- **A wrong decode that declines is invisible.** The PowerPC cases
  call a routine on a little-endian page, which the core fetches
  word-swapped. Breaking the interpreter's swap failed them at once;
  breaking the JIT translator's passed all 3,000, with 142 fewer block
  entries. The unswapped `add` was an invalid word, so the translator
  declined the routine and the interpreter, which still swapped, ran it
  right. Rewritten with `addi 5,3,-15560`, whose reversal is
  `addi 6,3,-23752` -- valid, and different -- the JIT mutant fails.
  **When the mistake under test would produce garbage, choose the input
  whose garbage is still an instruction: a JIT falls back from what it
  cannot read, and the fallback hides it.**

- **The M7's lazy save answers two questions from two times.** The
  deferred FP half (`sys.c` `lazy-*`) went straight to the bus; asked,
  the board took the exception from MMRDY -- what could be taken when
  the space was reserved -- and decided LSPACT from now: kept for a
  retry only if a MemManage could be taken at that moment. Five cases
  fit that and no simpler rule; `lazy-mm-disabled` and
  `lazy-mm-on-at-save` take the same FORCED HardFault at the same
  instruction and differ only in LSPACT, the one place the M7 departs
  from ARMv8-M's pseudocode, which the first version followed. The
  second run was there because the first had a case where the two
  readings agreed. **When a rule may come from recorded state or
  current state, ask a case where only one of them changed.**

- **An optimisation the manual permits is visible through state the
  stack does not hold.** The frontend never tail-chained: a return
  popped the frame, and the pending exception pushed it again. 109
  board tests agreed, since the frame pushed is the frame popped -- but
  the push also reserves the FP half again, and the one case that read
  FPCCR in the chained handler saw LSPACT set where the board had it
  clear. The same run showed a MemManage pended while disabled being
  taken by the frontend and left waiting by the board. And the unit
  test's first tail-chain check passed with the LR assignment deleted:
  it returned through LR, which already held the EXC_RETURN. **A
  "permitted" implementation choice is still the board's to answer;
  and a check starts from a value the bug would leave, not the value
  it computes.**

- **A read straight after a write measured the pipeline, not the
  register.** The first FPCCR probe set every status bit, read
  `c000017b`, cleared them, and read `c0000001`: LSPACT, apparently,
  could be set and never cleared -- while the lazy handlers in the same
  image cleared it every time. With a barrier before each read, every
  bit is writable; without one, LSPACT reads its old value beside every
  other bit's new one (`c000017a` right after setting them all). The
  emulator had taken the manual's mask, and would have been "fixed" to
  the hazard. **Read a control register back after a barrier, and when
  one probe contradicts another in the same image, suspect the probe
  that has no barrier.**

- **A flush worth 17% was an address.** "One flush after start-up
  makes RV32 Dhrystone 17% faster" read as a question about translation
  order -- the steady-state loop retranslated in order, away from
  start-up's blocks. Re-measured against the pinned layout it was still
  there, and larger on a longer run, so not a start-up cost. The code
  buffer began 9,008 bytes before the end of the DTCM, after the JIT's
  tables, and the flush put the loop in those 9 KB; moved wholly into
  SRAM1 by a pad, the flush was worth 1.5%. On the way, a PC-profile
  build compared against a plain one said "a fixed tenth of a second":
  the profile's 32 KB of samples had moved the buffer out of the DTCM
  and erased what it was profiling. Placed first in the DTCM, the buffer
  is worth 3.5-6.8% to three frontends' CoreMark and the flush nothing.
  **A layout control comes before a mechanism: move the thing, see
  whether the effect follows -- and a profiling build is a different
  layout, so read `nm` for where the hot things went.**

- **Pinning trades one memory between its users.** With the buffer
  first, the JIT's tables went behind the D-cache and RV32 CoreMark
  moved 2.7% with `.bss`. Pinning the 18 KB block array cured that and
  cost PowerPC and ARMv7-M, whose larger working sets wanted those 18 KB
  as code; pinning only the 1.3 KB of hash tables, which every
  unchained dispatch reads, kept both. **What goes in a TCM is chosen
  per byte, on every frontend: one row's best is another's loss.**

- **A slow control says the loop is not translated.** The first board
  run of G4MH's peripheral window said 1.3-1.6x, where RV32 and ARMv7-M
  had 2.5-13x. The RAM controls were the tell: 280,000 TIM2 ticks per
  thousand accesses, ten times what a translated loop costs. The JIT's
  `interp` line said 400,875 of 1.3M instructions fell back -- CC-RH
  writes every counted loop with LOOP, which the translator declined,
  so each iteration was a block entry and an interpreted instruction.
  The same line, in every G4MH CoreMark run anyone had made, said
  1,057,113 of 21.9M: ZXB, MULH, ZXH and a far jump, each ending its
  block. Lowered, CoreMark under the JIT took half the cycles (44.15
  to 22.47 on the F746), and the window, measured again, was 2.5-4.2x.
  **Read a JIT run's fallback count before its figure, and a
  benchmark's control before its ratio: when the control is slow, the
  thing under test is not what is being measured.**

- **A histogram that names by opcode sends you to the instruction
  already fixed.** With LOOP and the extensions lowered, 86% of what
  CoreMark still declined was "mulhi" -- lowered an hour before, and
  the unit test said translated. The kind was the 0x37 slot alone,
  where reg2 == 0 is LOOP or the 48-bit JMP disp32 by one bit of the
  second halfword; a trace of the guest said `jmp disp32[r1]`. The
  instrument names them apart now. **When an instrument says a fixed
  thing still happens, ask the program what instruction it ran.**

- **Measure the call before lowering it, and where it goes.** The TODO
  said to measure what PowerPC's FP helper call costs before writing a
  lowering. Asked the way an A/B asks -- one more call of the same
  shape per FP instruction, with the block's shape held equal (a
  second *trapping* call broke a per-block limit first and measured the
  interpreter) -- it was 55 cycles on the F746, 11% of Whetstone. The
  3.7 KB it called into was in flash, and moving that to ITCM was worth
  17%: more than the call, for an attribute. **The cost of a call on
  the M7 is mostly where its callee runs from; check `nm` for the
  callee's address before writing the code that removes the call.**

- **Samples in flash are not samples waiting on flash.** A PC profile
  put 22% of ARMv7-M's interpreted CoreMark in helpers the ITCM loop
  reaches through veneers into flash, which read as the "code shape"
  half of the sp/pc rules' 7.1%. All eight moved into ITCM, `nm`
  confirming it: no change, 154.88 against 154.52 -- the 4 KB I-cache
  already held them. PowerPC's FP path, the same move the same day, was
  worth 17%, because Whetstone's working set did not fit beside the
  JIT's. **An address says where code is, not what fetching it costs:
  move it and measure before crediting the memory.**

- **A stale build's disassembler named the wrong instruction.** What
  G4MH CoreMark still declined sat at sub-opcode 0x160, and a trace said
  `ei`, so EI was lowered -- and the count did not move. The trace came
  from `build/mx-host-trace`, a matrix row built from an older commit,
  whose disassembler still decoded that slot by bit 15; the instruction
  was JARL [reg1], reg3, and today's disassembler printed `.short` for
  it. **Name the artefact before reading what it says, and when a fix
  for what the instrument named does not move the count, ask the
  encoding, not the mnemonic.**

- **The JIT counted every interrupt it took.** The dispatcher charged a
  retired instruction for each `take_irq`, as its contract said, and
  RV32's and PowerPC's interpreters do the same -- ARMv7-M's and G4MH's
  do not. A G4MH unit test asserting the retired count found it (8
  against 7), and then ARMv7-M CoreMark explained itself: 11,145,477
  under the JIT, 11,144,363 interpreted, a difference that had been on
  the board's summary line all day, one per SysTick. The fuzzers set
  interrupt-taking runs aside, so nothing compared it. **When two
  backends' counts differ, the difference is a finding until each unit
  of it is accounted for -- and a convention one frontend chose is not
  the framework's to assume for the others.**

- **An exit is linked the second time it is followed.** A test that an
  EI's exit does not chain -- so an interrupt it unmasks is not
  overtaken by the next block -- passed with the exit made chainable:
  the dispatcher drops its record of the previous block after
  translating, so a link is made on the second traversal and used on
  the third. Run four times round a LOOP, the chained version ran the
  guarded add once too often. **A test of what a chain skips needs the
  edge followed three times before the event.**

- **A device off the bus still writes RAM.** A reload rebuilt the bus
  from empty and never put the virtio devices back, which was in the
  TODO as "the uploaded guest finds no device". Writing the test showed
  the other half: TinyEMU's devices reach guest memory through their
  own map, not through the bus, so a keyboard nobody could address any
  more still had the old guest's event queue, and a key press after the
  reload wrote into the new guest's RAM. The fix maps the devices again
  and resets each, as a driver does at probe; the unit test compares all
  of RAM around a key press, and the network check uploads a guest that
  drives a device, twice. **Removing a device's address does not remove
  its reach: a reload resets what it keeps.**

- **The firmware's `memset` was a byte loop, chosen by a flag nobody
  set for it.** The toolchain file puts `-Os` in the default flags,
  every firmware build's `-O2` comes after it and wins for the
  compiler -- and the `-Os` still reaches the link, where it picks
  picolibc's size variant. A PC profile of PowerPC CoreMark put 10% in
  four instructions of `memset`, called by `ppc_decode` to clear 32
  bytes on every miss of the board's 64-entry decode cache; a struct
  assignment compiled to the same call, which an identical figure
  (203.39 twice) said before the disassembly did. Eight word stores
  took the interpreter 25%. **A library is part of the configuration:
  read which multilib a build linked, and a hot path's disassembly for
  the calls the compiler made on its behalf.**

- **A fuzzer of random words cannot spell a long opcode.** PowerPC's
  four FP operations got a helper each, and the JIT-against-interpreter
  fuzzer, run on mutants of them -- operands swapped, a subtraction
  computed as an addition, rd's top bit dropped, a round interrupt
  naming this instruction instead of the next -- found none in 180 s
  apiece: a random word is efsadd about once in 130,000, and its block
  is then cut short by whatever random word follows. A seed with the
  four in the middle of a block found three before fuzzing began.
  **When a new path arrives, run its mutants against the fuzzer before
  trusting a clean run, and give the fuzzer the instruction if it
  cannot say it.**

- **A profiled firmware is a different program for the JIT.** The PC
  profile's 32 KB of samples come out of guest RAM, and PowerPC
  CoreMark under the JIT ran at 65.32 host cycles an instruction
  profiled against 37.66 plain, 68 compactions against 40 -- so the
  first reading, "the JIT halves over a long run", was the profile.
  **Take where the time goes from the profile and how much from the
  plain build, and check the two agree on the counters first.** (They
  agree now -- 410 translations each, 19.97 against 19.96 -- with the
  buffer first in DTCM in both; less guest RAM alone moves nothing.)

- **A locked-up core can still be asked.** The last unasked branch of
  the lazy save was a lockup, put off because it means locking the
  board up on purpose. A locked-up M7 answers the probe without a
  reset, so the test runs after everything else and `run.py` reads the
  status registers once the console says it is about to: FORCED and
  IACCVIOL, neither modelled. The first reading had FORCED already set
  by the `udf` that started the test, so whether the lockup set it was
  invisible until the handler cleared what the setup left; and
  IACCVIOL was one reading until four more lockups, each a define away,
  said it belongs to this one alone. **Clear what the setup leaves in a
  status register before asking what the event sets, and vary the
  conditions until one bit has a single cause.**

- **A capture printed at the end cannot time an event in the middle.**
  The first presses of the NMI button were made after watching
  `board-run.py`'s output for the banner -- which it writes only once
  the run is over -- so every press landed on a parked firmware, and
  the WFI that parked it was also why the probe could not attach. Two
  wrong diagnoses followed from one timing mistake: "a running
  firmware cannot be attached" and "the press is never polled". The
  hook belongs in the script that owns the console (`BOARD_AT`), and a
  second guest that waits rather than runs found the real defect:
  G4MH's FENMI did not wake a HALT. **Put the event where the
  behaviours differ, and time it from the thing that sees the run.**

- **A run's total counts the budget, not the instructions.** Asking
  G4MH's mmiobench for its refused stores meant a handler that steps
  over them instead of halting, and the first host run retired
  1,344,477 interpreted and 1,344,461 under the JIT: 16, the stores
  stepped over. Every core's `retired` agreed -- the counters the
  fuzzers compare -- because the difference was in what `run` reports:
  RV32's, PowerPC's and G4MH's interpreters charge an exception one
  unit, so a fault that faults again still ends a slice, and a block
  that trapped partway returned only what it had retired. RV32 and
  PowerPC guests written to step over 100 loads were 98 and 100 short;
  ARMv7-M's mmiobench the same 16, through a different door -- an
  imprecise store retires, counted by the helper that finishes it after
  the block has stopped. Nothing had compared those totals across a
  resumed trap, because every guest's handler halted. **Two backends
  agree on a number only where a test has made the event they could
  disagree about; a handler that halts is a test that never asks what
  comes after.**

- **A library change is a layout change.** Linking picolibc's speed
  variant made every JIT faster and PowerPC's interpreter 3.9% slower
  at both `.text` offsets tried -- which looked like the library until
  the map showed the new `memcpy` and `memset` are assembly in a plain
  `.text`, placed before every `.text.*`, so the whole emulator moved
  1,588 bytes and PowerPC's run loop lives in flash. The old tree moved
  by `EMU_LAYOUT_PAD=1588` read 158.32 against 158.24. Two offsets 64
  bytes apart test a small shift, not the one the change made. **Find
  how far a change moved the code, and move the "before" by as much.**

- **A guest's figure is about the commit that ran it.** ARMv7-M's
  mmiobench was recorded as 208 checks, 0 failures, at 7223b08; the
  next commit made a store's bus error imprecise, as the M7's is, and
  from then on the guest's hole checks -- a precise BusFault, BFAR the
  address -- failed 96 times on the board on both backends, and its
  handler skipped the instruction after each refused store. Nothing ran
  it until G4MH's mmiobench was given the same checks and its
  ARMv7-M sibling was run beside it. **When a frontend's behaviour
  changes, rerun every guest that asserts it, not only the suite that
  prompted the change.**

- **A buffer that does not hold its working set may be holding
  copies.** ARMv7-M and PowerPC CoreMark overflowed their 96 KB, and the
  bytes per IR operation said nothing was to blame: LOAD was 21%. Asked
  instead what each new block shared with the resident ones, the stats
  build said two thirds of ARMv7-M's translated bytes and a third of
  PowerPC's were code already in the buffer -- blocks entered part-way
  through another and running on through its tail. Stopping before a
  known entry made both fit: 2,596 translations to 577, 42% faster. And
  the same stop cost RV32 4.3% and G4MH 3.3%, whose CoreMarks fitted and
  only had their hot blocks split. Three gates were measured to keep one
  rule for all four; each kept RV32 whole and cost G4MH 13.7%, for a
  reason not found. **Ask what fills a cache before how big each thing
  in it is, and measure a fix where the problem is absent as well as
  where it is.**

- **A fuzzer's safety rule is a test it never runs.** fuzz-armv7m-jit
  put its program in ROM so that self-modifying code, which an
  interpreter and a translator may legally disagree on, could not
  arise -- and ARMv7-M's frontend claims to detect it exactly, which no
  test had asked. Given the program in RAM, the first seed found the
  block that made a store running its own rewritten instruction stale;
  the fix -- stop the block and rerun the store -- then reran the store
  from memory, and the corpus found a store that had rewritten itself
  running as what it wrote. **When a claim is exactly the thing a
  harness excludes, remove the exclusion for that claim.**

- **Writing the reference finds what running it would.** fuzz-telnet's
  reference was RFC 854, and the first line of its command state -- IAC
  IAC is the data byte 255 -- disagreed with the console, which read it
  as a command with an option byte and lost the next byte too, under a
  comment saying everything but WILL/WONT/DO/DONT ends at once. The
  first run found it in a second. A mutant it could not find -- the
  output ring overwriting its oldest byte -- needed 4 KiB of output that
  no input short enough to fuzz could spell; an operation writing one
  byte many times found it in two seconds. **A mutant not found may be
  out of reach, not unnoticed: give the fuzzer the word it lacks.**

- **A regression input is about the map it was written for.** Moving
  fuzz-armv7m-jit to the M7's addresses left eight of its nine saved
  inputs doing what they did, and one -- a vector table built at the old
  RAM base by an absolute `mov` -- retiring 6 instructions where it had
  retired 145, still passing, no longer asking its question. Comparing
  each input's retired count before and after the move is what showed
  it, and one immediate rebased it. **Before moving a harness, record
  what each saved input does, and compare after.**

- **The dispatcher knows the block it called, not the one that
  returned.** `link_exit` pointed an exit of the block the dispatcher
  had entered at the block about to run -- right while blocks ran
  alone, wrong once the first chained into others, where the exit taken
  was a later block's and was never linked: it went through the
  dispatcher on every pass. A stop gated to blocks translated after an
  eviction cut a G4MH loop into three blocks, each dispatched 92,000
  times, and that cost -- 35% more block entries, 13.7% -- was put down
  to the gate for a whole round. The fix, a search through the chain
  for the exit, passed every host suite and doubled RV32's and ARMv7-M's
  CoreMark times on the F746, about 550 host cycles a dispatch: nearly
  every return is a computed exit or a chain that met the loop cap, and
  each searched eight blocks for nothing. Searching only after a return
  through an unlinked exit -- the block sets a bit in the count it
  returns, six bytes on Thumb-2 -- made all four frontends 3.6-8.0%
  faster with the stop rules unchanged, and the search ran once or
  twice an edge (`missed 1` in RV32's run). **A cost the dispatcher pays
  per return is paid by every block: make the one return that can use
  the work say so, and measure the fix on the board before trusting a
  host suite that passed it.**

- **A rule chosen where its problem is absent is chosen on nothing.**
  The stop before a known entry was left out of RV32's and G4MH's
  translators because their CoreMarks fit 64 KB, where it only split
  blocks, about 4%. At 32 KB -- the size the board's JIT validation runs
  at -- it was worth 18.8% to RV32's CoreMark x650, 8.9% to G4MH's and
  45% to RV32's Whetstone, and the linking fix without it was 12.5% and
  5.7% slower than no fix at all, which no 64 KB row could show. With
  it, every row measured was at least as fast as before, so all four
  frontends stop. **Measure a cache policy where the cache is short as
  well as where it is not, and choose on both.**

- **A register only a power-on reset clears is set by whoever wrote it
  last -- the probe included.** The question was what DBGMCU_CR.DBG_SLEEP
  changes, so that every F746 firmware could set it. With it set, CYCCNT
  ran at the core's clock through a WFI, read through the probe. The
  control -- the commit before, which never sets it -- was reachable
  parked too, CYCCNT at 216.3 MHz, as if the bit did nothing. It was set
  all along: DBGMCU_CR survives every reset but power-on, a firmware
  that cleared it at boot found 0x7 there, and found 0x7 again after the
  probe's reads, because probe-rs sets DBG_SLEEP, DBG_STOP and
  DBG_STANDBY whenever it attaches. The answer came from inside the
  firmware, with no probe in the loop: in the park loop, a quarter of a
  second of WFI by SysTick's millisecond counted 53,999,852 cycles with
  the bit set; cleared, SysTick still woke the core 250 times, CYCCNT
  counted 43,558, only the time awake, and the probe could not connect
  -- the failure the TODO had described, and lwIP's 6% once. Even that
  was read wrong first: a one-second version printed its second line
  more than a second after the run's end, which board-run.py no longer
  captures, and read as "SysTick never woke it". (A version in
  board_hw_init printed nothing at all, for a reason not looked into.)
  The check build now clears the register at boot, as a power-on would,
  and a firmware without its line fails `check-wfi-attach.sh`. **When
  the instrument can write the thing
  under test, measure from where it cannot -- and a control that passes
  where it should fail is the instrument first.**

- **A capture that ends on a result must ask whose result it is.**
  board-run.py stops a second after `emu-result`. The flash target
  starts the firmware, and the script resets it again under
  `--connect-under-reset`; RV32 CoreMark, 1.75 s, finished the first run
  in between, with its banner already cleared from the line -- so the
  capture held that run's whole result, then the real run's banner, and
  ended a second later: "did not finish", a row lost from an A/B. The
  capture now ends only on a result after the last banner, and drops
  what came before it. **A run started twice is two runs: key the end
  on the start.**

- **A property of a register holds at every writer of it.** The
  fuzz-armv7m-jit corpus on the F746 differed in two encodings, both
  `ADD.W sp, sp, Rm` with a shift the manual calls UNPREDICTABLE, which
  the M7 executes. Asking what they wrote to sp, sp saved and put back
  around each, showed something no corpus case could: an odd value
  written to sp lands with bits [1:0] clear -- through MOV, ADD, ADDW,
  SUB, MOV.W, `ldr.w sp`, and the writeback of a load or store through
  sp, every one asked. The frontend masked them in MSR's path, the one
  writer the manual's register description names, and nowhere else.
  The fix is one function in each backend (`sp_write`, and `wreg` at
  translation, which spares sp plus a multiple of four); the three
  mutants of the interpreter and decoder fail the unit test, and the
  two of the translator fail the guest under the JIT, each at the case
  it breaks.
  **When the board answers a question about a register, ask every
  instruction that can write it -- grep for the writers, as for the
  readers of a flag.**

- **When seven variants of one fix read from -4.7% to +5.5%, the
  figure is not about the fix.** Masking sp's low bits in ARMv7-M's
  interpreter cost interpreted CoreMark 1% on the F746 while callgrind
  said 1.1% fewer host instructions. `nm` explained the first variant
  -- `t32_dp_reg` had left the ITCM loop for flash -- and the second
  kept the loop's shape exactly and still read 1%, at six ITCM offsets
  (a new instrument, `-DEMU_LAYOUT_PAD_ITCM`; the 0/64 pads move flash,
  not the loop). A PC profile then found the 32-bit compares on the
  sp/pc slow path -- their "no destination" is pc -- and every attempt
  to take them off it moved a handler out of the loop instead, from
  +1.9% to +5.5%; placing the flash helpers in ITCM gave -4.7% with the
  fix and +1.8% without, and cost the JIT 1.5% both ways. The shipped
  variant is the best of those that leave the JIT untouched, measured
  as the exact binary that ships, and the rest is a TODO. **Record each
  variant's figure and its `nm`; ship on the default backend's number;
  and when a figure follows LTO's placement, say so rather than call it
  the change's cost.**

- **A test for the rare case must not match a common one.** ARMv7-M's
  interpreter sends any data-processing encoding that names sp or pc to
  an out-of-line rule, and a 32-bit TST, TEQ, CMN or CMP encodes "no
  destination" as pc -- so every compare took the slow path, two calls
  out of the ITCM into flash, for as long as the rules had existed. It
  showed only in a PC profile taken for something else. Keeping the
  compares off it (and the hot handlers in the loop, and six helpers in
  ITCM) made interpreted CoreMark 2.6-4.7% faster. **When a fast path is
  guarded by a test on fields, ask which common encodings the test
  matches by accident.**

- **A reference's budget is part of its answer.** The probe holding RV32's
  new S-boxes to Sail and Spike first read every register as differing,
  the emulator's as zero and the two models' as disagreeing with each
  other: run-probe.py stopped Sail after 5,000 instructions, of a loop of
  10,000, and its default emulator was a stale build without the
  instructions. With Sail's limit the emulator's (100,000) and the
  current runner, all eight sums agreed on all three. **Before reading a
  three-way difference as a finding, check each side ran to the end of
  the same program.**

- **The same bit on two parts is two questions.** DBGMCU_CR.DBG_SLEEP
  decides on the F746 whether a WFI stops the cycle counter (43,558
  cycles in 250 ms without it, 54M with); on the N6's Cortex-M55 the
  counter ran 150M through the same WFI either way, the probe reached
  the parked core, and the bit read back 0 after the firmware set it.
  Setting it there would have been a line that does nothing. **Port a
  measured fact, not the line that came of it.**

- **A capability query's default is a promise to every operation added
  after it.** RV32's `clmul` went to `EMU_IR_CLMUL` wherever
  `emu_ir_can_lower` said yes, and Thumb-2's query ends in `default:
  return true`: CLMUL and AESSB were not named, so it promised both and
  its lowering refused them, losing every block that held one. GCC turns
  CoreMark's CRC loops into `clmul`, so on the F746 910,195 instructions
  fell back to the interpreter where 1 had, and CoreMark under the JIT
  was 32% slower -- with the whole host matrix green, because x86-64
  lowers both. The board A/B saw it as `same no (retired)` and the
  `interp` line; the third time this default has lied. Thumb-2 names
  all four operations its lowering refuses now, and a refusal of a
  promised operation is counted (`emu_ir_note_refused`), printed as
  `unkept` with the first operation's number, and marked by
  `board-ab.sh` -- a mutant with CLMUL's case removed printed `unkept 55
  ... (first op 38)`. **Make a broken promise loud on the host that
  breaks it, since only that host can.**

- **Code in the block spends the block's budget, not only its bytes.**
  PowerPC's efsmul cost a call into the FP unit on every instruction,
  about 55 cycles on the F746 before any arithmetic, so the obvious move
  was to compute the common case in IR and call only for the rest. It
  was correct -- a seed of its edges, six mutants found -- and Whetstone
  under the JIT was 19% slower: an efsmul took about 60 IR temps,
  Thumb-2 gives a block 256 and stops with 96 to spare, so blocks were
  cut after three FP instructions and block entries rose 38%. The same
  arithmetic in C at the top of the helper, which the call reaches
  anyway, was 15.1% faster: the general rounding and SPEFSCR's
  bookkeeping were the cost, not the call. **Before inlining, measure
  which part of the call's cost the inlining removes, on the host with
  the smallest block.**

- **One family is three peripheral lists.** Zkr's `seed` was to read
  "the STM32's RNG through the HAL", and the code was written once, in
  the file all three parts share. The F746 and the N6 linked; the F446
  did not, because RM0390's part has no RNG -- the HAL's driver had no
  `RNG` to name. The shared code now leaves it out where CMSIS defines
  no `RNG`, and Zkr defaults off on that part rather than advertising a
  source that would read DEAD. **Check each part's peripheral list
  before writing shared code for "the STM32"** -- and build every part,
  since only the one without it says so.

- **Mark the counter after every test to find where two runs part.**
  isatest retired 168 more instructions under the JIT than interpreted,
  unexplained in validation.md since October, and the gap moved with
  the layout (147 to 182) as tests were added. Reading `minstret` after
  each of its 38 tests, on both backends, put all of it in the two tests
  that wait for a timer interrupt: each wait ran 11 more iterations
  under the JIT, which takes an asynchronous interrupt at a block
  boundary -- permitted, and already a rule. **A whole-run difference is
  one number; a mark per test makes it a list with a name in it.**

- **An unfound mutant is first asked whether it can differ.** Of eight
  mutants of PowerPC's add fast case, one stayed unfound: the sticky
  bit ORed into the shifted operand instead of borrowed. The code's own
  comment said ORing could carry into the guard bit; the arithmetic
  says it cannot -- the two differ only when the operand is odd, and a
  carry needs the difference's six low bits all ones, which makes it
  even -- so the mutant is equivalent and the comment was wrong.
  Another, the exponent bound, was unfound because no case reached it:
  the seed's exponent-254 sums carried in the integer sum or rounded to
  2^127, where the wrong bound is right; a tie into overflow found it
  at once. **Before adding inputs for an unfound mutant, work out
  whether any input can tell it apart -- then find the one that does.**
  (efsdiv's fast case brought two more, worked out before running: a
  zero remainder leaves the quotient divisible by 4, so a term ORing its
  low bit into the sticky bit can never be set, and no quotient of
  normals carries into the next binade, so its exponent bound may be
  254 as well as 253. The first was taken out of the code; the second
  went unfound in 120 s, as it had to.)

- **A derivation asserts it reproduces the data it came from.** SM4's
  S-box as AES's between two affine maps was derived in a script, and
  the first thing it checks is that SM4's algebraic form gives the
  published table. It failed at once: a search had found the circulant
  map, but printed its rotation direction as `<lambda>`, and the script
  assumed left where it was right (0xA7 to the right is 0xCB to the
  left). Every later step -- the isomorphism, the composition on all 256
  bytes -- asserts too, and the tables the lowering reads are checked
  against the script by ctest. **Assert each step of a derivation
  against the data, not only its final answer.**

- **A placement can be made per build.** Putting ARMv7-M's `rd_u` and
  `wr_u` in ITCM made interpreted CoreMark 1.3-3.0% faster and the JIT
  1.9% slower -- the second ITCM move to cost the JIT about that much
  for no reason found; forcing them inline was worse for both. A build
  without a JIT runs nothing but the interpreter, so the placement now
  depends on `EMU_HAVE_JIT`: the interpreter-only firmware takes the
  gain and the JIT firmware is the very code it was measured as.
  **When a change helps one configuration and costs another, ask
  whether it can be the first's alone before choosing.**

- **Code that moves cannot hold a relative reference to code that does
  not.** x86-64's memory slow paths were shortened by calling a shared
  stub with a `call rel32` from a page in front of the code buffer. It
  passed both RISC-V suites under the JIT, a Linux boot and four
  fuzzers -- none of which compacts at the host's 64 MB buffer -- and
  segfaulted a Linux boot at 4 MB, because compaction moves blocks and a
  relative call moves with them. The stubs are called absolutely now,
  from a page below 4 GB. And because nothing on the host compacted, the
  matrix has a row that does (`host-evict`, 256 KB), which fails the
  relative version in six tests. **Before emitting anything
  position-dependent into a block, ask what moves blocks -- and make
  sure some test runs where it does.**

- **An option measured useless may be an option built wrong.** The hot
  threshold had been measured once and kept off: no workload gained. It
  interpreted cold code one instruction at a time, so every pc came
  back to be counted and the middle of a block could cross first --
  translations *rose* with the threshold (279 to 1,060 on host
  CoreMark), and Whetstone at 16 KB took twice as long. Interpreting to
  the first jump, as the given-up pcs already were, counts only block
  heads: translations fall, CoreMark at 32 KB is a third faster, and
  the default stays 1 only because a buffer that fits pays a warm-up.
  **Before writing off a knob, read the counter it was meant to move --
  here, translations -- and check it moved the right way.**

- **A fallback that calls the interpreter once an instruction pays a
  second interpreter.** Cold and given-up code was interpreted to its
  first jump one call at a time -- the only way to see the jump -- and
  each call paid the interpreter's entry: 103 host instructions an
  interpreted instruction against the interpreter's own 66, on 70% of
  Whetstone at 16 KB. The same lesson had been learnt for the declined
  fallback (`run_interp_batch`), and came back through a new path that
  needed to stop at a jump. Remembering how far each pc ran last time
  made it one call and a step: 74, and Whetstone at 16 KB went from
  slower than the interpreter (7.56 s against 6.23) to faster (5.99),
  with the threshold armed only once a compaction says the buffer is
  short. **Profile the fallback by host instructions per guest
  instruction, against the interpreter's own figure.**

- **What every translator meant by a construct is a contract, and a
  feature that reads it differently opts in.** A computed exit was the
  way back to the dispatcher, and some translators used one on purpose:
  G4MH's EI and ARMv7-M's ISB leave through an exit to a value so that
  the interrupt they let in is taken before the next instruction. The
  computed jumps' stub first sent every computed exit on, and EI's
  interrupt came a block late -- caught by a unit test written for EI
  long before (test_g4mh's "EI four times"). Now a translator marks the
  plain jumps (`EMU_IR_EXIT_JUMP`) and an unmarked exit means what it
  always meant. **Before giving an old construct a new meaning, grep for
  every writer and ask what each meant by it.**

- **A table filled on every dispatch is paid by every frontend, used or
  not.** The stub's table was first filled for every block the
  dispatcher ran: PowerPC CoreMark paid 362,586 fills for 85,851
  computed exits, and a build whose PowerPC jumps were not even marked
  -- counters identical to the old tree's -- ran 6.8% slower on the
  F746, the fill and the index two calls out of the dispatcher (the PC
  profile named both). Filled only after the stub missed, PowerPC's
  Whetstone is faster where it had been 1.6% slower. **Profile a
  feature with its users switched off: the cost that remains is the
  one everyone pays.**

- **A test whose event is caught by something else cannot see the
  thing under test.** `isbpend.S` pended PendSV with a store and then
  ran an ISB, to hold the ISB to the dispatcher -- and passed with the
  ISB's exit marked a plain jump, because the store sat in a block of
  its own, branched round, whose exit already returned to the
  dispatcher, which took the interrupt there. With the store made
  conditional in an IT block, one block with the ISB, the mutant fails.
  **Run the mutant against the test before believing it reaches the
  mechanism; and read the counters -- `ibtc 0` said the stub had never
  run.**

- **An exit the backend could have chained but was never asked to is a
  dispatch on every pass.** The dispatcher's share of PowerPC Whetstone
  was blamed on returns; counted by why each entry happened, half was,
  and the rest were blocks out of their two chain slots and blocks that
  stopped at their 64-instruction cap and fell off their end -- a
  constant target the translator never turned into an exit, in all four
  frontends. Four slots in the bytes two took, and the last pc write
  made an exit: CoreMark 6.6-13.8% faster on all four, Whetstone 15.7%.
  **Before designing for the dispatch you expected, histogram the
  dispatches by cause.**

- **A wait on a process name waits on everything that names it.** A
  board batch queued behind another with `while pgrep -f other.sh` --
  and a second loop of the same shape, mine, watching for the first to
  end -- each found the other's command line, which named the script,
  and the board sat idle for an hour; the queue behind them waited on
  the second loop in turn. **Wait on what a run writes, its output or a
  file it creates, not on a name another waiter will carry.**

- **The lever on the list is a hypothesis; the profile is the list.**
  ARMv7-M's interpreter sat 2.4% above its old figure, and the one lever
  not tried since was a decode cache -- three forms of which had lost
  before. A PC profile put the decode at about 11% and the loop's own
  per-instruction tests at about 40%, two of them a field assembled to
  be tested for zero and a mode read before the pc it gated. Two
  one-line changes made it 3.1% faster, past the old figure. **Profile
  the thing before building the fix it was assumed to need.**

- **A placement measured as a loss is a loss for the code that was
  measured.** PowerPC's interpreter was the one loop left in flash on
  the F746: moved to ITCM at c7b4c5a it read 2-5% slower, because
  `ppc_run` called `ppc_exec`, the decoder and the accessors for every
  instruction, each through a veneer. By 235e345 LTO had inlined the
  execute switch, and a PC profile put 100% of the interpreter's samples
  in flash; the same move was then 7.5-8.9% faster at three layouts.
  Nothing had re-asked, because the docs said "not kept". The same
  profile showed the decode functions at a sixth of the samples, which
  read as decode being slow; it was the decode cache missing -- 64
  entries indexed by `pc >> 1`, so Book E's 4-byte instructions used
  every other one. 256 entries with an index that numbers consecutive
  instructions apart, `pc >> 1 ^ pc >> 2`, was 16-17% more, and the
  round 26%. **Re-measure a rejected change when the code it was
  measured against has changed shape, and read a hot decoder as a cache
  question first.**

- **An `else` after the cases you lower takes every case you did not
  list.** The first vector lowering in rv_ir.c mapped OP-V's funct6 to
  an operation: if funct3 was OPMVV or OPMVX it looked up the multiply,
  and otherwise it read the OPI table -- written for funct3 0, 3 and 4.
  Funct3 1 and 5 are OPFVV and OPFVF, floating point, which Zve32x does
  not have and must raise illegal instruction; funct6 0 there is
  `vfadd`, and it was lowered as `vadd.vx`, the block running on where
  the interpreter trapped. Every probe passed: they hold the instructions
  that exist, and asked nothing of the ones that do not. The JIT fuzzer,
  given the vector unit and four seeds, found it in four minutes.
  **Name the values a branch is for, and send the rest where the
  unknown goes.**

- **A gate that defaults to false is a list of what may run, and a new
  operation is not on it.** Thumb-2's lowering lets one group of
  operations through at a time for bisection (`bisect_allows`,
  `T2_BISECT`), answering false for anything it does not name. The new
  `EMU_IR_VOP` had a case in `emu_ir_can_lower` -- which said yes -- and
  in `lower_one`, and none in the gate, so the first vecbench run on the
  F746 printed the right checksum, ran slower than the helper path, and
  said `unkept 95`: every block holding one built, optimised and thrown
  away. The counter that makes a broken promise visible is what named
  it. **Grep for every switch over the enumeration when adding a
  member, the debugging ones too.**

- **A table in a quoted string ends at the first quote in its rows.**
  build-matrix.sh keeps its configurations in one single-quoted shell
  string, and a row's description with an apostrophe ended it: the rest
  of the table ran as commands, "helper: not found" the only symptom,
  and every row after it was never built. Fixed once this round
  (host-evict's "stubs'"), it came back two commits later in a new
  row's "JIT's". **A format that one character breaks gets a test that
  reads it whole**: `build-matrix-table` requires --list to reach the
  last row.

- **An index past a row is undefined even where the next row is the
  memory you meant.** The vector registers are `uint8_t v[32][16]`, and
  a group of eight runs 128 bytes from its first. The unit test for the
  inline vector load passed in the RelWithDebInfo build and failed four
  cases in the Release one -- every case of more than one register --
  while the lowering was right: the test's own reference helper wrote
  `m->v[vd][i]` with i up to 127, and at -O3 GCC took the row's bound as
  a fact. rv_vec.c's element pointer was `&h->v[0][0] + n`, the same
  thing said differently, and vmv<n>r copied from `h->v[vd]` across rows.
  All go through `(uint8_t *)h->v` now, which reaches the whole object
  as bytes. **A test that passes in one build type has said something
  about that build type; run the suite where -O3 is.**

- **A board change is a change to every board.** The Thumb-2 lowering
  of the vector operations went into every Thumb-2 firmware, the vector
  unit or not, and the N6 -- whose image the boot ROM loads, with a few
  hundred bytes to spare since the speed libc was declined there --
  stopped linking, 384 bytes over. Found because the N6 rows were built
  before the commit, not by any test of the work. The operations, their
  reference and both lowerings are under `EMU_IR_VECTOR` now: on for a
  host, on a board only with a vector unit. **Build the boards a change
  does not mean to touch.**

- **An option the parser keeps is not an option until something reads
  it.** `--timer-hz` divides the host's guest clock, and README and
  games.md send DOOM's players to it (`--timer-hz 6`). When the board
  and the host came to share one `main()` (4d69448), its parse moved
  into `emu_args_t::timer_div`, and the host's `g_timer_div` -- the only
  thing the clock divides by -- was left at its initialiser. For three
  months the flag parsed, printed in `--help`, and did nothing; the help
  line also called a divisor "ticks per second". `check-doc-flags.sh`
  asks about `-D` flags, not runtime ones. Found by reading the reader
  while fixing a test that needed the flag. A count of readers over
  every field of `emu_args_t` found no other. `guest-timer-hz-divided`
  asks CoreMark's own tick count with the clock in seconds -- 0, where
  the wall clock gives 11,168 -- and fails with the assignment removed.
  **Grep for the reader of a parsed value, not only the parse.**

- **A guest that prints the time retires more for a longer number.**
  `guest-coremark-v-both` holds the two backends to one output and one
  retired count, with CoreMark's timing lines ignored -- the guest's
  clock is the wall clock. It passed alone and failed two runs of three
  under `ctest -j16`: 514,011 retired interpreted, 513,996 translated,
  because a run slowed by the load had a longer tick count to format.
  Ignoring a line ignores its text, not what it cost to produce. With
  `--timer-hz 1000000` the clock is in seconds and reads 0 for the run,
  and nothing is ignored. **Whatever a run's count depends on is an
  input; give a comparison the same inputs, the clock included.**

- **A capped listing must print its verdict after the cap.**
  `ir-board.sh` showed the first sixty of the replay's lines, which is
  where a summary of a clean run sits -- and where the cases of a
  failing one go first: with a Thumb-2 mutant, the line saying how many
  differed came after sixty of them and was cut, and the grep for it
  printed nothing for a run that had found 72. The summary lines are
  printed whatever the count now.

- **A lesson kept in a comment protects only the code under it.**
  Thumb-2's exit table records whether each branch is conditional,
  under a comment saying why: a `B<c>.W` patched with `B.W`'s fields
  lands "somewhere plausible instead of somewhere right". The strided
  access's own lowering had two local branches -- the conditional exit
  for vl 0 and the unconditional end of its inline path -- and patched
  both in one loop as unconditional. The conditional one became a plain
  `B.W`, and every inline strided access on the board jumped past
  itself: 263 of 3,456 replayed inputs different, the registers or RAM
  exactly as they had been. No host suite executes Thumb-2; the corpus
  replay found it on its first run. **Patch a branch by the kind it was
  emitted as, recorded where it was emitted.**

- **A seed takes one trap, at its end.** `reduce-and-stride.S` put the
  reserved widening sum from e32 among its reductions, to check that it
  reached the helper's illegal instruction. It did, and the trap ended
  the run: `FUZZ_SHOW=1` said 30 instructions had retired of 52, and the
  vl-0 reduction and every strided access after it -- what the seed was
  for -- never ran. Both backends agreed, so nothing else would have
  said so. The reserved case is a seed of its own now.

- **An encoding check nobody runs checks nothing.**
  `scripts/t2-check-encodings.sh` compared the backend's encodings with
  arm-none-eabi-as, and was run by hand when someone remembered; the
  vector lowering's fifteen DSP forms had been checked once, in a
  scratch file. It holds them and the extend-and-add forms now, and is
  the ctest `t2-check-encodings` wherever the assembler is installed.

- **A profile of a run too short for its loops measures the start.**
  Vector CoreMark was 4.3% slower than scalar under the JIT on the F746,
  and a host profile at 2 iterations put the vector helper at 4,654
  host instructions -- idle -- so the gap was put down to the inline
  vsetvli and tail masks, and "a cheaper vsetvli and tail" went on the
  list. At 60 iterations the helper was 3.0M of 175.2M, the whole gap,
  and a histogram of its instructions named the short last trip of each
  row's loop and a whole-register load at block starts. Both inline, the
  gap closed to 0.3% the other way, with the vsetvli untouched. **Profile
  at the size the figure was taken at, and count what the slow path is
  called for before naming it.**

- **A rounding difference needs a tie, and random data has none.** The
  Thumb-2 clip's rod and rne passed the corpus replay with their own
  instructions removed: a random 32-bit element shifted by a few bits
  saturates to 16 bits, and saturation hides the rounding. fuzz-ir drew
  every mode, biased the count small, and 300 s of fuzzing at an x86
  mutant of exactly that case found nothing. A twenty-line kernel of
  small values with exact halves -- `vecround.c` -- told every mode
  apart on both hosts and the board. **Where a difference lives on a
  relation (a tie, an equality, a boundary), construct the relation;
  coverage feedback cannot see it.**

- **A mask built from data is all ones until the data says otherwise.**
  `masked.S` computed its widening operation's mask with
  `vmsne.vi v0, v9, 0`; the fuzzer starts v9 from a pattern with no zero
  element, so every bit was set and masked was unmasked -- a mutant that
  ignored the mask passed the seed, and fuzzing found it at input
  #7515. A mask the seed means to test is written as a constant of both
  values (`0xA5`). The same week, Thumb-2's masked widening was reached
  by no corpus input at all; `vecmask.c` puts fixed masks in front of
  it on the board. **An input is checked against the mutant it is
  for** (the dictionary lesson, again).

- **An order of tests is a rule.** The fused multiply-add asked "is any
  operand a NaN?" before "is this zero times infinity?", so
  0 * inf + qNaN gave the canonical NaN with NV clear. IEEE leaves the
  flag to the implementation; RISC-V's F chapter requires it, and Sail
  and Spike both set it (`probes/fmanv.S`, single and double). Every
  architecture test passed, the JIT reached the same code, and the
  fuzzers compare the two backends with each other -- so the one place
  it could show was an oracle, asked about the relation directly.
  Found while writing the vector unit's FMA, by reading the scalar one
  to share it. **When two checks can both match, which runs first is a
  behaviour: test the overlap.**

- **A checksum linear over XOR cancels a uniform error.** The vector
  probes folded each result word into a register by rotating it five
  bits and XORing the word in. Over a fold of 32 words a constant error
  in every word -- a wrong sign, a wrong exponent -- arrives once at
  every rotation, and the 32 rotations of a constant XOR to zero when it
  has an even number of bits set; over 128 words, always. It surfaced
  when `vec-fp2.S`'s s1 and s2 folded to the same value from results
  that differed in every word by one constant, on both the emulator and
  Spike. A multiply by an odd constant in the fold, and an exponent
  error that would have passed is found in five registers. Six probes
  had used it since the vector unit began; all still pass. **A check
  built from XOR and rotation is a linear map; give it a non-linear
  step, and test it with the error it is for.**

- **A reference that runs on the host under test shares its FPU.**
  Thumb-2's native FP passed every board check there was: the corpus
  replay compares compiled code with the IR interpreter, which computes
  a float on the same M7, with the same VFP. VFP detects tininess before
  rounding and RISC-V after, so a product that rounds to 2^-126 from
  below raised UF under the JIT and NX alone everywhere else -- found
  only by writing a guest of exactly that value and reading its flags on
  the board beside the host (`tests/guest/fpedge.c`), while planning the
  vector FP lowering, which would have inherited it. **A differential
  check whose two sides compute with one unit tests the unit's
  agreement with itself.**

- **A guest written for a lowering must be shown to reach it.**
  `fpedge-v` asks the vector unit the underflow edge that fpedge asks
  the scalar one, so that the F746 would show whether the new VFP
  lowering shared the deviation. Its first two board runs printed
  RISC-V's flags under the JIT -- which read as "the vector lowering
  does not have it" -- and neither had run the lowering. The first
  ran each case once, after the code buffer had compacted, so every case
  waited for the hot threshold and was interpreted. The second repeated
  them, and they still went to the helper: each began with `fsrm` and a
  write to fflags, CSR writes the translator declines, and the declined
  pc's batch of interpreted instructions ran on past the `vsetivli`
  behind them -- so the block holding the operation began without
  vtype, and a block that has not set vtype sends vector instructions to
  the helper. A print in the translator named `g_vt` unknown at each;
  callgrind's count of `rv_hart_vec` calls was the instrument after.
  With the CSR writes out of the repeated loop the board printed UF
  (flags 3), as the scalar path does. **Before reading a guest's output
  as a verdict on a lowering, count the calls of the path it replaces.**

- **A VFP register's low bit is a field apart, and the even registers
  cannot see where it went.** `t2_vfp3` placed the destination's D bit
  at bit 6 of the second halfword -- `sub` -- not of the first. Every
  scalar caller passed s0, so it emitted correct code for as long as
  this backend had FP; the vector lowering wanted s1-s3, and with an odd
  destination VADD would have been VSUB into the register below. Found
  by adding the VFP instructions to `t2-check-encodings.sh` with odd
  registers in every field before writing the lowering -- the third
  time this encoder family has had a register's low bit in the wrong
  place (N was the first). **An encoder's register fields are tested at
  odd values, in every position, against the assembler.**

- **What reaches the JIT on the host is not what reaches it on a
  board.** `vecops` was written after fpedge-v's lesson, and its reach
  was checked -- on the host, by counting the vector helper's calls
  (1,584 for 8,856 cases). On the boards it printed the host's checksum
  and four MVE mutants changed it, and only its first group had run
  translated: a board's buffer has compacted before the run starts, and
  from then a block is translated on its eighth entry in one context;
  vxrm is part of the context, and each case met its block six times a
  context. The mutants had been caught in that first group, and the
  per-group lines, a running checksum, all differed after it. A mutant
  of the 16-bit mask spread changed nothing, and a line per group with
  its own checksum then showed a mask mutant reaching one line of 36.
  The host's 64 MB buffer never compacts, so nothing the host counted
  could show it. Each case runs ten times now and each mutant hits
  exactly its groups. **Show a board run reached the code on the board:
  a mutant that changes the lines it should, each line its own
  checksum.**

- **An encoder that refuses says so in a return value, and `(void)`
  makes the refusal silent.** `t2_movs_imm8` encodes MOVS's 16-bit form,
  which has no lr; it returns false for one and emits nothing. The MVE
  narrowing clip zeroed its saturation accumulator, lr, through it and
  cast the answer away, so lr kept whatever it held and vxsat was set by
  it. The N6's first run of `vecops` differed in exactly the e16 lines
  under rnu and rdn -- the 8-bit ones passed -- and the code read right.
  This file's third register that does not fit a form (`CMP r8` was the
  first). **Never discard an encoder's "could not": use the form that
  takes every register, or check.**

- **A corpus grown on one lowering cannot ask what only another one
  gets wrong.** The Thumb-2 backend's lazy guest pc passed the board
  replay of 14,457 inputs, and two of its four mutants went unseen: no
  input looped back into a block that reads the pc before writing it,
  or wrote r15 while a pc was pending. The corpus is grown by fuzzing
  on the host, whose lowering stores the pc eagerly and so behaves the
  same with or without either property -- coverage there never pointed
  at them. Two inputs written by hand to the generator's byte layout
  find both. **When a board-only lowering adds a state the host's does
  not have, write the inputs for it; the corpus will not.**

- **A reference checked only where the lowering runs is checked only
  there.** `test_lower_vfop` compared the interpreter's reference with
  a reading of its own only for the operations x86-64 lowers in SSE,
  so the fused forms -- the ones that read vd -- went unchecked, and a
  mutant reading the addend from vs2 passed. Run for all fifteen, it
  fails at once.

- **A diagnostic printed during a run is sampled with the run.** The
  JIT dump's snapshots, printed before each compaction so that a sample
  could be put in the code it was taken in, took seconds each at 921600
  baud, and the tick went on sampling: PowerPC's 8,000 samples came back
  0.3% in translated code, G4MH's 0.0%, most of them the UART's wait.
  The figures looked like a finding -- a JIT that hardly runs its own
  code. The firmware puts the sample count back after a snapshot now.
  **Before reading a profile, ask what else the core was doing while it
  was taken -- the instrument's own printing first.**

- **Sort the profile by what each instruction does before choosing
  what to build.** The proposal was a loop-scoped register cache and
  the RAM window's address in a register, from one vecbench loop. The
  same dump over all four frontends' CoreMark, every sample put in a
  kind -- guest register traffic, spills, guard, constants, arithmetic
  -- put register traffic in self-looping blocks at 3-4% of the run and
  the flag ISAs' arithmetic, mostly building flags, at 26-43% of the
  time in translated code. Five small changes it pointed at took 4-20%;
  the cache, built anyway and measured two ways, was a loss on PowerPC
  and at most 1.3% elsewhere, and is not kept. **One hot block shows
  what is possible; the share by kind across all of them says what is
  worth it.**

- **A register given to a cache is taken from the allocator.** The
  loop cache in the top two of the five allocator registers broke even
  on RV32 and cost ARMv7-M 3.6% and PowerPC 2.5%, whose blocks already
  spill (20% of their translated time in frame traffic). Given lr
  instead, which the allocator never has, it cost the temps nothing and
  still lost on PowerPC: its cached loops run few iterations an entry,
  and pay a load before and a store after for little between. r11 went
  the other way: given back to the allocator it was worth 0-2%, holding
  the RAM window's address 2.2-3.8%. **Price a register by the best
  other use of it, measured.**

- **A driver killed by its reader never runs its EXIT trap.** The first
  `ir-board-mutant.sh` printed its verdict, then a second line, and
  restored the source from an `EXIT` trap. Its caller read the verdict
  with `| head -1`, which closed the pipe; the driver died of SIGPIPE at
  the second line, and a shell does not run an EXIT trap on a death by
  an untrapped signal. Nine mutants of the Thumb-2 lowering stacked in
  one file over ninety minutes of board time, and the verdicts read
  well: 1,201 inputs different, then 1,220, 1,336, 1,336, 1,346... Two
  pairs identical was the tell -- the existing rule, identical counters
  mean the code never ran -- and a diff of the worktree showed all nine
  edits. The driver restores before it prints now, and traps HUP and
  PIPE as well. **Do the irreversible-if-skipped step before anything
  that can fail on the way out.**

- **A reset that leaves a field hands the next user the last one's.**
  `emu_ir_reset` cleared a block's count, temps and windows and left its
  `start_pc`. Every frontend sets it after the reset, so nothing showed
  until a unit test of the loop recogniser set it to 0x1000: the next
  test that lowered and ran a block ending in an exit to 0x1000 got a
  back edge, its block retired nothing, and the loop cap -- which counts
  retired instructions -- never tripped. The unit tests hung inside
  generated code, where a debugger shows no frame; bisecting the
  worktrees named the change, and the test's own setting named the
  field. `emu_ir_reset` clears it now. **A reset clears every field a
  user may set, or says which it keeps.**

- **A kernel that leaves the last iteration to the scalar body must
  leave it one that completes.** The loop kernels run every iteration
  but the last, so that the registers each iteration writes -- a
  product, a loaded byte, the flags -- end as the scalar loop leaves
  them, without the kernel computing any. fuzz-ir found the hole in its
  first minutes with the generator built for it: an array ending one
  element short of the RAM window, the scalar iteration trapping at its
  load before writing r6, and r6 holding not the previous iteration's
  product, as the loop as built leaves it, but the value from before the
  kernel. The kernel checks the window for the body's iteration too. **A
  remainder that can fault is not a remainder.**

- **Measure the call with its work taken out.** The dot-product kernel
  made RV32 CoreMark on the F746 2.2% slower, which read as a kernel
  slower than the loop it replaced. The same firmware with a kernel that
  returned at once measured the same 9.42: the call itself, about 100
  cycles a block entry, was all of it, and the work saved roughly what
  it cost. Six iterations an entry do not pay for a call; strcpy's
  fifteen bytes a call did (Dhrystone 19% faster). **Separate a
  mechanism's fixed cost from its marginal one before judging either.**

- **The third list, again.** `EMU_IR_KERNEL` was in the Thumb-2
  backend's capability answer and its lowering, and not in
  `bisect_allows`, so the first board run declined every block with a
  kernel: RV32 CoreMark 78% slower, `declined 2 (cached 345598)`, while
  the host suites -- which lower on x86-64 -- all passed. The capability
  answer now asks `bisect_allows` for the kernel as it does for CMP3, so
  the two cannot disagree for either; the other operations still rely
  on someone remembering. **Read a new operation's first board run's
  `declined` line before its figure.**

- **Move the memory the change moved.** With the kernels' commit
  PowerPC CoreMark, which ran no kernel, measured 0.8% slower at both of
  the A/B's layouts -- which shift flash. Shifting ITCM by four amounts,
  and the guest's RAM by four, left the old tree between 11.36 and
  11.40; shifting `.bss` by the 10 KB the new tables had added to it
  made the old tree 11.67, 2.7% slower, and by 4 KB 11.41. The same
  IR, the same blocks and entries, 192 bytes of translated code
  different only through the addresses it named. **The pad that answers
  is the one for the memory the change grew.**

- **A table sized on a host is a board's RAM.** 64 kernel descriptors
  and the recogniser's two arrays were 10 KB of `.bss`: nothing on the
  F746, and on the F446, whose guest gets what the firmware leaves, a
  third of the guest's RAM (30,640 bytes to 20,384) -- seen only by
  linking it and reading `__guest_ram_start`. The table is 16 entries
  now (guests make 2 to 4), one array went into the other's padding, and
  the F446, where they were never measured, leaves the kernels off.

- **Cut a long run at several lengths before calling it a steady
  state.** RV32 CoreMark x2000 at 32 KB ran at 24.16 host cycles an
  instruction against x650's 16.40, which read as something
  accumulating -- a table filling, a list growing. Cut at six lengths
  with `-DEMU_MAX_INSN`, the run was 16 for 163M instructions, 28-31 for
  the next 290M, and 20.6 for the last 50M: two equilibria of the thrash
  marks, entered and left with the same work in every iteration. The
  host, with its own tables, showed the same switching, and with the
  board's showed none. Three alternative policies each won one regime
  and lost another. **An average over a run is a mixture until the
  intervals agree.**

- **A word a tool searches the console for is reserved.** The inline
  dot product's report line read "...iterations in loops the backend
  emitted". board-run.py takes the run's banner to be the *last*
  "backend " in the capture, so it found that line, after `-- done --`,
  reported "the run did not finish inside the capture", and the A/B
  printed no figure for the one row the change was for. The run was
  fine; the line says "emitted inline" now. **A new console line is
  read by every script that reads the console -- grep them for what
  they search.**

- **A control differs in more than the variable.** PowerPC CoreMark
  was 0.44% slower with the inline dot product, though it emitted none of
  its two (byte-swapped) dot kernels. A control -- the same tree with dot
  kernels off -- measured 11.46 against 11.51, at both layouts, and I
  took the skipped kernels for the cost and had the pass ask the backend
  before inserting one. With no kernel made at all, PowerPC measured
  11.49 and 11.51: the control's code differed too, and the difference
  was layout. **A control isolates the variable only if its binary
  differs in nothing else; when it cannot, a figure that survives the
  variable's removal was never the variable's.**

- **A model reads state the way the IR does.** fuzz-ir's helper for a
  strided vector access read its stride register as `r[n]`; the IR's
  GET of the same register went through the target's `reg_offset`. The
  same, on every target until one put a register elsewhere -- ARMv7-M's
  flag word at r12 -- and then the inline path and the helper disagreed
  on the first run. **A harness's shortcut through the layout is an
  assumption every new target can break; take the target's own path.**

- **A design measured slower may be its lowering.** ARMv7-M's flags as
  one word written by SETF were 1.6-2.0% slower on the F746 than four
  lazy words, and it read as MRS being dear on an M7. The G4MH dump of
  the same day showed two MOVs before every SETF's ADDS -- operands
  copied into r0 and r1 that were already in registers. Without them the
  flag word was 0.62% faster than the four words. **Before a measurement
  condemns a design, read the code it was measured with.**

- **A recorded trade-off is a hypothesis.** PowerPC's CR was one word
  because "splitting it would make the common case cheap and the
  architectural case a reassembly" -- reasoned, not measured, and the
  cheap common case was the point: a word a field made PowerPC CoreMark
  6.2-6.4% faster on the F746 under the JIT. The reassembly did cost,
  in the interpreter -- not by running but by being there: the pack and
  unpack inlined into the loop in ITCM made it 3% slower at five
  layouts, and out of line 0.6-1.0%. **A comment that weighs two costs
  is a measurement nobody took; and the rare case's cost may be its
  size in the hot loop, not its time.**

- **A pass pattern without a fail pattern passes a failing run.**
  PowerPC's isatest prints its end marker whatever its checks found;
  its two ctests matched only the marker, and with CR's fields packed in
  the wrong order they passed with "FAIL cr7 field numbering" printed
  above it. Three mutants survived that way. **A guest that reports
  FAIL and then finishes needs a test that reads the FAIL.**

- **A board row links with its own guest.** The loop kernels' commit was
  checked on the F446 (it linked) and run on the N6 -- with Dhrystone,
  for its figure. The N6's ROM holds the guest, and the default build
  carries isatest, which is larger: it had overflowed by 8,096 bytes
  since that commit, and by 13,536 a day later, while every N6 figure in
  the docs was real. **Link each board's matrix rows, not the
  configuration a measurement used.**

- **A limit fixed twice by hand is a limit waiting for its third.** The
  console formats into 192 bytes and vsnprintf cuts the rest in
  silence. The banner was cut once the ISA string grew, the `-- ir --`
  report once it grew three counters; each time the call was split and
  the limit stayed a thing to remember. The third was the JIT
  statistics' interp, declined and blk entr lines, one call: a CoreMark
  x2000 run at 32 KB reached 129,471,838 interpreted instructions, the
  call 192 characters, and its last newline went -- the thrash line
  printed on the end of the blk entr line, where a grep for `^  thrash`
  found nothing and read as a run that never thrashed. That was nearly
  the conclusion of an experiment. The console now ends a cut line with
  `[cut]`, and `scripts/check-console-width.py` (ctest `console-width`)
  computes each literal format's widest output -- ten characters a
  `%u` -- against the buffer's size read from `emu_console.c`; it found
  a second call that could reach 195. **When a limit has been hit
  twice, compute it, and make the third time loud.**

- **A pass gated on the backend changes the IR every later pass
  reads.** ARMv7-M's mapped dot product, made recognisable by trying
  both factor orders, became a kernel on the host -- 98,031 iterations
  -- and the F746 board A/B came back flat, with no `kernels` line in
  the capture at all. On the host's report `mac 0`, on the board's
  `mac 7`: `pass_mac` asks the backend whether it lowers a MAC, x86-64
  says no and Thumb-2 yes, and it ran before the loop recogniser, which
  looks for the MUL and the ADD that MAC replaces. ARMv7-M's `mla`
  leaves its product nowhere else, so its multiply had one use and was
  fused; RV32's and PowerPC's also write the product to a register,
  so theirs never were, and every check of the kernels so far -- all on
  those two -- had passed. With `pass_mac` after the recogniser the
  board made the kernel, 493,773 iterations inline, CoreMark 1.2-1.7%
  faster. A host run built with the board's JIT sizes still made it,
  which ruled out block boundaries before the two reports were read side
  by side. **Every capability query in a shared pass is a place the host
  and the board run different optimisers; a figure that should have
  moved and did not is read in the board's own counters first.**

- **A mutant of one half of a pair can disable the other.** G4MH's
  flags are packed into the PSW before a helper and unpacked after,
  and the unpack does nothing when the flags are already apart. Removing
  the pack around SET1 therefore removed the unpack too: what was lost
  was not the flags the helper read but the Z it wrote. The test
  written for the pack -- CY from a compare before SET1 must survive it
  -- passed against that mutant; a branch on Z straight after SET1
  failed it. And the run wrapper's pack could not be seen by any test
  that ended at a HALT, because the interpreter packs before running
  one: it took a run stopped by its budget inside a translated loop.
  **Test a crossing from both sides -- what the C reads and what it
  writes -- and end the test where only the crossing can have put the
  value.**

- **A signal-driven scheduler's tick reaches whatever its thread
  calls.** Quake on RV32 opened no window under Wayland: SDL printed
  "Wayland display connection closed by server (fatal)" and the protocol
  trace showed no error from the compositor, only the connection ending
  10 ms after the window was made. Draining SDL's events between frames
  as well as at them changed nothing. A ten-line SDL program opened its
  window on the same desktop; given a 1 kHz SIGALRM, as the host's
  FreeRTOS POSIX port sends the running task's thread, it failed
  identically, with SA_RESTART or without, and with the signal blocked
  around its SDL calls it drew all sixty frames. The emulator's guest
  runs in such a task, and the display is called from it. **When a
  library fails only inside the emulator, rebuild the emulator's
  conditions around a minimal user of the library -- its threads, its
  signals -- before reading the library.**

- **A recipe that works only in the tree it was written in has a step
  nobody wrote down.** The README's Linux targets, run from a fresh
  clone, built a kernel that hung after OpenSBI without printing a line
  for 20e9 instructions; the same emulator booted the old tree's kernel
  in 118M. The old tree had been given a 32-bit `.config` by hand, once,
  and `olddefconfig` on a fresh one takes RISC-V's default, rv64. With
  `rv32_defconfig` the build then stopped at a Kconfig prompt for an
  hour: the script's own edits to `.config` brought in a NEW symbol the
  old tree had answered by hand too. The same pass found the README's
  G4MH run line naming a file that does not exist and leaving out the
  load address it needs, its arch-test counts two suites behind, and no
  list of what to install. **Validate a recipe from a fresh checkout, as
  written, before calling it documentation.**

- **A promise one backend keeps by construction is untested where only
  that backend runs.** Thumb-2's fast SETF ended in an AND clearing the
  APSR's Q and GE, so that the flag word held the four flags alone; the
  AND went (1.4-1.7% of CoreMark on two frontends), and the bits beside
  the flags became undefined. Every reader was read for whether it
  trusted them clear, and none did -- but nothing would have said so:
  x86-64's SETF writes the four alone, so on the host the word was
  clean whatever the readers did, and removing ARMv7-M's `0xF0000000`
  from its xPSR merge passed every host suite. One unit test,
  `test_jit_flags_pack_ignores_the_rest`, sets every bit beside the
  flags and packs. Its first version set OV and Z with the junk and
  cleared the other two, and a G4MH pack that took junk for OV passed
  it -- junk can only be seen through a flag it should leave clear --
  so it has two cases now, each flag clear in one. fuzz-ir's alone
  targets start with junk beside their flags as well, and on the F746
  the Thumb-2 replay does too. **When a contract is loosened, make the
  input the old contract excluded, on the host, where the backend that
  never produces it runs.**

- **A check made at every exit past a threshold is a check at every
  exit.** The loop cap's check moved into translated code as a test of
  the count at each chained exit, and past 128 the count only grew: every
  exit after the first called the stub -- 3.5M calls for RV32 CoreMark's
  30M instructions, 25% slower on the F746. Carried off and reset at each
  check, it ran 131,114 times and the figure was 5.8% faster. **Count the
  calls of anything made conditional on a running total.**

- **A latency a knob is said to bound is a latency to measure.**
  `EMU_JIT_LOOP_CAP` was "an interrupt-latency knob, 128 the knee" for
  years, from a throughput sweep and a halving argument. Timed by
  `irqtest` (TIM6's counter read in the handler), the worst wait was
  28 µs interpreted and 52 µs under the JIT, where 128 instructions are
  6 µs: the interrupt reaches the hart between the run loop's slices.
  **Before trading against a bound, find out what sets it.**

- **A count hook that fires a timer is the timer.** Deferring the count
  hook to a longer limit looked like bookkeeping; PowerPC's advances the
  time base and every device on it, and `guest-ppc-swt-jit` failed its
  `timeout-latency` check. ARMv7-M's runs SysTick. The frontends whose
  hook raises interrupts say so (`count_events`). **Read what a hook
  does before deciding when it may run.**

- **A placement chosen for one firmware's room is paid by every
  firmware.** G4MH's F746 build did not link with the loop cap's check:
  112 bytes too many for its ITCM. Moved to flash for all, the check was
  worth 2.3% on RV32 CoreMark and 3.1% on PowerPC's, where in ITCM it was
  5.7% and 6.0% -- and only G4MH's firmware lacked the room. The
  placement is per build now (`EMU_JIT_CAP_HOT`). And the failure was a
  board row nobody had linked: only the default build was, before an
  hour of A/B. **Link every board's every frontend before measuring,
  and fix a lack of room where it is, not everywhere.** And link the
  default build with them: the twelve I linked had the network off, the
  configuration measurements use, and the default -- RV32 with the
  network, whose uploads' flash programming lives in ITCM -- was 56
  bytes past it, found only when a script built `build/f746`. Its
  cache still said `EMU_JIT_CAP_HOT=ON` from the configure that was
  right before, which is why the placement is computed now, never
  cached.

- **Code a frontend never runs can still cost it, through the loop it
  shares.** ARMv7-M takes none of the cap's check -- its blocks byte for
  byte the same, its dispatches doing none of the new work -- and its
  CoreMark was 1.2% slower, at every ITCM shift from 4 to 256 bytes where
  the old firmware did not move at all; taking the new work out of the
  dispatcher's loop made it 1.8%. **A change to a shared hot loop is
  measured on every user of the loop, and a cost that follows the change
  through every layout is the change's.** It went when ARMv7-M used
  what the loop had been reshaped for: SysTick's next tick as the
  check's horizon (`a7_count_horizon`), and its CoreMark was 3.74%
  faster than with the check unused (2026-11-29). Three attempts to
  make the unused check cheaper had each failed.

- **A manual's overview is not its contents.** TODO.md and the PowerPC
  notes said the e200z759n3 manual "gives EFPU2 alone" where the
  MPC5675K's lists SPE, and the SPE item opened with "first the question
  of which core". The manual's chapter 6 is the SPE APU, version 1.1:
  about 170 instructions, a page each with RTL and encoding -- 8,800
  lines of its text. The claim was read off the overview's feature list
  (EFPU2 is named there; the SPE chapter is not), and I repeated it in a
  commit while adding the e200z760n3's manual, whose SPE2.1 is defined
  only as tables, before counting the older manual's `ev*` pages.
  **Grep the whole document for the instructions before saying it lacks
  them** (`ev[a-z]+ +rD,` in the text: 167 pages).

- **A relation named in one harness's docstring is not in the next one
  built on it.** `tests/ppc-check/cases.py` says, in its first screen,
  that a divide's INT_MIN over -1 has to be put in on purpose, because
  6,000 random cases agreed with a broken translator. `spe.py` imports
  that harness, and its first run of 46 mutants missed three: SPE's
  `0x80000000 / -1`, its zero over zero, and an unsigned saturating
  difference of exactly -1 -- all three relations, none a value a table
  of specials holds. The model had agreed with the code on 16,000 cases
  before the mutants ran. **Read the relations the old harness lists,
  and put each into the new one before trusting a clean run** --
  `at_boundary` and the divide's lanes in `spe.py` now, and the three
  rerun are found.

- **A model's mask wider than the rule agrees with the code until an
  input sets the bits it wrongly clears.** `efpu.py`'s `STATUS`, the
  SPEFSCR bits an FP instruction replaces, was `0xFF000000 | ...` --
  the H bits and, beside them, SOVH and OVH, the SPE's integer-overflow
  summary, which only `mtspr` clears. ppc_fpu.c had it right, and 1.36M
  vectors agreed, because none of them set SOVH or OVH: nothing wrote
  them until the SPE did. The vector half's generator put them in, and
  with the old mask 1,737 of 74,048 scalar vectors disagree. **When a
  register gains writers, give every model of it inputs with their
  bits set** -- a fifth of `efpu.py`'s vectors carry SOVH, OVH, SOV
  and OV now.

- **A pad cannot see an order.** The SPE left PowerPC's interpreted
  CoreMark 2.8-3.0% slower on the F746 while running none of it, and
  three placements made it so, found one at a time: a case in the hot
  switch that reorganised `ppc_run` (860 bytes in ITCM), a second caller
  that sent the FP unit's helpers out of line to flash, and -- the last
  1.9%, which followed the change through every `EMU_LAYOUT_PAD_ITCM`
  and no `.bss` pad -- LTO putting `ppc_run` in front of `ppc_load` and
  `ppc_store` in ITCM. A PC profile put the time at `ppc_load`'s entry,
  its code identical; a uniform shift moves every function together and
  keeps their order, so it read as "the code's". Placing the helpers
  first by name took it back (-1.55%). **When a difference survives
  every pad, compare the order of the hot functions, not only their
  bytes** -- and a placement LTO chooses is one an unrelated change can
  undo.

- **A surviving mutant may be a line that does nothing.** The ARMv7-M
  horizon's notes said four mutants passed every test -- the interrupt
  flag set by a write to SYST_CSR, RVR or CVR, each removed, and the
  horizon one instruction late -- and TODO.md asked for a latency test
  to hold the flags. The test was written (`systick-*-late` in the nvic
  guest: the tick 80 instructions late at worst under the JIT) and the
  three flag mutants still passed it, at 80. `scs_write`, which every
  SCS write goes through before `word_write`, sets the flag first, for
  enables and priorities; the three lines under it were mine, from the
  session before, and could change nothing. Breaking `scs_write`'s
  line instead: 380 and 356 instructions late, on the host and on the
  F746, and the test fails. The horizon's mutant was real, but no
  latency at the check's granularity shows it (a check every 128 meets
  the limit exactly only by chance); `test_systick_horizon` holds the
  horizon to the interpreter's count to the tick instead. **Before
  writing the test a surviving mutant asks for, read the path for
  another line that does what it did -- and break that one.**

- **A count applied when a chain returns is not applied at a block's
  end.** The latency test's first draft set SysTick 16M instructions
  away, ran a 16-instruction loop "for a block boundary", then changed
  RVR -- and under the JIT the counter reloaded with the new RVR,
  fired in the warm-up, and the handler recorded nothing. `a7_count`
  runs in the dispatcher, after a chain, up to 512 instructions; the
  comment above it said "a block". So SYST_CVR read in a chain is the
  value at its dispatch, and a reload the count crosses takes RVR as it
  is then. The guest waits for CVR to move now, which is the reload
  itself, and the comment says chain.

- **A stepped instruction is decoded every time it runs.** The SPE went
  under the JIT through the step helper, "the interpreter's own code
  inside the block", and the cost was never measured because no program
  used it. spebench, the first that does, ran on the F746 at 496 host
  cycles an instruction under the JIT and 236 interpreted: the JIT 2.1
  times *slower*. The PC profile put half the time in the decoder --
  `d_ev`'s search, and `d_4`'s scalar EFPU table searched first -- which
  the interpreter pays once a pc through its decode cache and the step
  helper pays every time. Decoding at translation and passing the
  fields (`ppc_ir_spe`) gave 197; the lane operations, the doubleword
  accesses and the multiplies as IR, 19.13. **A path the JIT reaches
  through the interpreter has to be measured as the JIT runs it.**

- **The seventh missing name in x86-64's `emu_ir_can_lower`.** The
  translator asked whether it could lower MUL before building the SPE's
  halfword multiplies, and x86-64 said no: `lower_one` has had MUL since
  the first IR, and its list never named it, because every frontend
  emits MUL without asking. All forty multiplies went to the helper on
  the host and none on the F746, the output the same, every test green;
  the stats line said `helper EV:12` where 8 was expected, and a debug
  print of what reached the helper named the two. **Read the stats line
  against what was expected before reading the time.**

- **A list of what may set a flag is a list a writer falls off.**
  PowerPC blocks built with XER[SO] clear end before the instructions
  that may set it -- the OE forms and `mtxer`, as `sets_so` listed them
  and as the seed written with it tested. `e_lmvsprw` restores CR, LR,
  CTR and XER from memory; a block went on past it and a compare in it
  took SO as 0. fuzz-ppc-jit found it in five minutes, fuzzing the SPE's
  translation, and the input diverges on the tree before that work too.
  The interpreter has two writers of XER, `ppc_spr_write` and the
  overflow path; grep for the field's writers, not for the instructions
  someone remembered.

- **A field added at a hot struct's end moves everything after it.**
  E-Trace's two flags and a pointer went at the end of `rv_hart_t`, as
  "cold state goes at the end" says, and RV32 CoreMark under the JIT
  was 0.48% slower on the F746 at both layouts with tracing off: the
  hart grew, and the JIT's buffer, placed after the core state in
  DTCM, moved. The two bytes of padding after `data_guard` held the
  flags, the pointer became the trace module's own, the hart's size
  and address were `nm`'s same 0xEA8 at 0x20000D70 again, and the cost
  halved (0.24%). **Look for padding before growing a struct the
  layout depends on; compare its size with `nm -S`.** The same change
  showed the LTO rule once more: the hook's body, inlined into the
  interpreter's loop, put the default firmware 88 bytes past ITCM until
  it was `EMU_COLD_NOINLINE`.

- **An oracle can need permission the code does not.** The E-Trace
  reference flow is Python fetched from the specification's repository,
  and the auto-mode classifier refused to run it as untrusted code; the
  stage waited on a wip branch until the user approved it, as Spike was
  approved. Its first run found nothing in the encoder -- 236 packets
  the same -- and two things about the test: the decoder knows no B
  extension, and a timer interrupt cannot fall in a trace shorter than
  one of the host's run slices.

- **A trap a guest takes with `ecall` or an illegal CSR is the
  interpreter's.** E-Trace's stage 2 walks the image between the
  reports translated code makes, and a trap ends a walk; the stage-1
  guest's four traps were two ecalls, an illegal CSR access and the
  U-mode ecall, all SYSTEM instructions the translator declines, and
  its interrupt was raised in an `if` that ran once and was never
  translated. The new summary line said so on the first run: under the
  JIT, walks ended by 0 exceptions. A load at an address nothing
  answers, on one iteration of a hot loop, faults in the middle of a
  block; that is `etrace.c`'s `work2`. **To test a trap inside
  translated code, fault an ordinary instruction in a loop, and count
  where it was taken.**

- **An interrupt a block's store raises is taken at the block's end;
  the interpreter takes it at the next instruction.** Both are
  permitted, and they make two different runs, so a test comparing a
  JIT's trace with the interpreter's must put them at one place:
  `work2` follows the MSIP store with a CSR read the translator
  declines, in the same `asm` so the compiler puts nothing between
  them, and both take the interrupt at the read. And a state change a
  store makes inside a block -- tracing turned on -- reaches the
  dispatcher only when control does: the block and its chains run on
  as built, which is why tracing starts with a hold until the
  interpreter has said where the hart is.

- **A pure function a guest calls twice with one argument is called
  once.** Two of stage 2's mutants survived: dropping tracing from the
  JIT's context, because `to_user`'s PMP writes flush every block, so
  nothing built untraced was still there when traced code ran; and
  dropping the hold, because a CSR instruction, always interpreted,
  followed the start. A `spin()` run before tracing and again while
  tracing, with no PMP write between, was to catch the first -- and the
  rows went from 7,997 to 7,998 where 1,800 were due: GCC saw a pure
  function called with one constant and kept the first call's result.
  Its count is a volatile read now, and the mutant is caught. **When a
  row count does not move by what the change should add, the code did
  not run; read the disassembly for the call.**

- **A helper that decodes for a cold path must not call the hot path's
  decoder.** Stage 2's walk took a compressed branch's offset from
  `rv_decode_expand_c`, which the interpreter's loop inlines; with a
  second caller LTO kept `expand_q0` -- `c.lw`, `c.sw`, `c.addi4spn` --
  out of the loop, in flash behind a veneer, inlined `rv_csr_write` and
  `rv_hart_amocas_d` into ITCM instead, and RV32 CoreMark interpreted
  was 14.8% slower on the F746 at both layouts, the JIT unmoved. `nm`
  showed `interp_run` 2,672 bytes larger and two veneers gone. Marking
  the two rare functions `EMU_NOINLINE` brought `interp_run` within 198
  bytes and left `expand_q0` out; decoding the CB offset in place, held
  to the expansion over all 4,096 `c.beqz` and `c.bnez` encodings, gave
  back the same 9,528 bytes and the same ITCM, and the out-of-line marks
  came off again. The rule was already here; the instance is that the
  new caller was in a file the loop never reaches.

- **A specification's flowchart, transcribed, is run in full for every
  row.** E-Trace's encoder was chapter 9 as drawn: fifteen conditions
  computed a row, three 16-byte rows shifted down a pipeline, a loop a
  bit for each packet field -- `encode` 72 host instructions a row, and
  the trace unit 90% of a traced run, where nearly every row sends
  nothing. One test whose terms are the slow path's conditions negated
  (a byte of class a row, three in a word), a ring written in place and
  packets packed a word at a time took a traced run on the F746 from
  362 to 221 host cycles an instruction under the JIT, 445 to 305
  interpreted, packets byte for byte the same. Making the cold entry
  points hot was worth 1.0-1.4% of it; a line-level profile of an
  `-O3 -g` build of the same configuration said where the rest was --
  the quiet test's own loads, the window's shift, the retire's type --
  where the per-function one had said only `encode`. **Find the case
  that does nothing, and make it one test.**

- **A fast path is mutated term by term, and a term no mutant can see
  is an argument to write down or a line to remove.** The quiet test's
  privilege term survived: privilege changes at a trap, which is never
  quiet, or at an `mret`, which sends a packet only with branches in the
  map, and the guest's `mret` had none -- three branches before it, and
  the mutant cost a packet. A clear of `updiscon` at stop survived
  because it could not matter: the row after one that sets it is an
  exception, at another privilege, or follows the packet a due resync
  sent, so a quiet row never finds it set. It is gone, and the reason
  is beside the test.

- **A second document is a second reading, and its first page can
  disagree.** The SPE was written from the e200z759n3 manual's RTL,
  `spe.py`'s model too; spedsp's references were written from the SPE
  Programming Environments Manual instead, and on the first instruction
  read the two said different things: SPEPEM's x-sf keeps 32 bits of a
  halfword product and sign-extends them, so a guarded MAC's -1.0
  squared is -1.0, where the core's `EXTS(prod || 0)` keeps the guard
  bit and makes it +1.0. Then `evmwssfaa`: the core's manual saturates
  the 64-bit sum and sets OV for it, in its RTL and its prose; SPEPEM
  does neither. And SPEPEM's `evsubfusiaaw` extends its two words two
  ways, a typo. It also settled one reading the core's manual had left
  to inference -- `brinc`'s `a | (¬mask)`, printed without the
  negation there. **Where two documents disagree, follow the one for
  the core modelled, write the difference down, and name the silicon
  that would settle it.**

- **A mixed random run spreads one mnemonic's corner thin.** `spe.py`
  draws 200 mnemonics into 3,000 cases, about fifteen each, and puts
  -1.0 into an operand's lane one time in sixteen; `evmwhssf`'s
  saturation in the high lane needs it in both, and 8,000 mixed cases
  met it none -- the mutant that dropped it survived. The arithmetic
  class alone, 4,000 cases, caught it six times; a ctest runs that
  class by itself now, and the injection picks the whole word for the
  word multiplies. **Count a corner's expected hits before trusting a
  mixed run with it.**

- **A check two layers make survives a mutant of either.** The SPE's
  word and halfword loads went inline only aligned to their width, and
  the mutant that checked bit 0 alone survived a test written for it:
  the backends' inline guard tests each access's own alignment, which
  for these forms is the instruction's, and sent the access to the slow
  path anyway. Only the doubleword forms, two word accesses aligned to
  four, depend on the frontend's check -- and spebench's alignment test
  caught the mutant there.

- **A reference is tested where its authors ran it.** E-Trace's
  reference encoder ends a session in `close()`: it encodes the last
  row, then sends that row's address again whatever the encode sent,
  with `ended_rep`. Stage 1 followed it, and "the same packets as the
  reference" held for every session, because every session ended on a
  row nothing had reported -- the instruction before a store to
  `trTeControl`. Sdtrig's trace-off ends one anywhere: on a session's
  only instruction, whose sync had reported it, the reference decoder
  read the second report as a second arrival and followed the program
  through a return, 4 addresses where 1 had retired. The decoder, the
  other end of the same reference flow, was what saw it; 7.5.1 says
  the address goes once, then `ended_ntr` if a discontinuity had sent
  it anyway, and only `ended_ntr` decodes 7.5.1's own loop. The same
  encoder has a notify flag and sets it false for every row: its input
  has no trigger column. **Read a reference model for the paths its
  own traces never take, and keep a second check -- here the decoder --
  that does not share the first's reading.**

- **An event that waits for the next instruction keeps the path that
  delivers it open.** A trace-off holds its stop one instruction, in
  case that one turns tracing back on; the next fetch delivers it, but
  only while `trig_active` keeps the fetch path calling the trigger
  module. Computed from the armed triggers alone, it fell when the
  instruction after the trace-off disarmed them, and tracing ran on
  until a trigger was armed again. The mutant passed every session
  until the guest disarmed a trigger with its stop held; `trig_active`
  counts pending signals and a held stop now.

- **A count is of what the printer can name.** Asked how many of
  fuzz-ir's 20,051 corpus inputs built one of the new DSP operations
  after 508,256 runs, the dump said none: the operations were there,
  printed `?` by `emu_ir_op_name`, whose table nobody had extended --
  and `emu_ir_bytes.c` kept a second copy of it, as incomplete. An input
  written to draw the kind showed the `?`s. There is one table now and a
  test that every operation has a name. **When a count of something new
  is zero, make one by hand and look at how it prints.**

- **A change is measured on the path it changes, not only on the
  default build's.** Sdtrig's trace actions (01d9402) were checked
  against the reference flow, on the board's sink, and by untraced
  CoreMark on both backends, all unchanged. Three commits later a PC
  profile taken for another question showed the walk calling
  `open_insn` once a traced row: `rv_trace_trigger` had become its
  third caller, and GCC for the M7 stopped inlining it -- etrace-long
  traced under the JIT 221.40 to 241.91 host cycles an instruction,
  bisected on the board to that commit. x86-64's GCC still inlined it
  (+0.44% by callgrind), and each fix was the other host's loss: the
  walk out of line cost x86-64 5.8%, inlined it cost the M7 3.7%; so
  `WALK_ONE` places it by host. **A commit that adds a caller to a hot
  path's inline function measures that path, on the board, with the
  figure it was last quoted at.**

- **The default firmware is linked by the commit that changes the
  loop, every time.** Sdtrig's trace actions (01d9402) were measured on
  the F746 with `board-measure.sh`, which builds with the network off,
  and the firmware the board ships -- RV32 with the network, whose
  uploads' flash programming shares ITCM with the interpreter -- was 440
  bytes past ITCM from then on, through three more commits, until a
  link check made for another change failed. The lesson had been
  written once already, at 56 bytes. What took the room: the fetch
  guard's new callee, `rv_trig_fetch`, had one caller, so LTO inlined
  it, `rv_trig_check` with it, into `interp_run` (112 bytes, out of line
  again); and the CSR write, inlined whole into the loop since it too
  has one caller, had grown with each CSR given a rule. Out of line,
  `interp_run` is 3.7 KB smaller, RV32 CoreMark on the F746 8.42 to
  8.41 under the JIT and 96.90 to 96.69 interpreted at two layouts, and
  the network firmware has the room for the loop cap's check again.
  **A function with one caller in the loop is inlined into it whatever
  it costs: mark the rare ones `EMU_NOINLINE` when they are written,
  and run `build-matrix.sh f746` before a commit that touches a
  frontend's interpreter.**

- **A row that links may not start, and a share counted by hand is
  spent by whoever is next.** The bus's region table is sized as the
  platform's share plus the frontend's, both written in CMakeLists.txt
  (166768a, the third time a full table had read as "could not bring
  the cores up"). The N6's share said 16 and its table needed 18 -- 15
  policy windows, the RAM, the image, the console -- which worked
  because RV32's share was 6 and it used 4. E-Trace's encoder and sink
  (1ed5be1, 2026-11-30) took the two, and from then on the N6 started no
  RV32 guest -- the devices are mapped before an image is read, and
  etrace-long stopped at "could not bring the cores up". `build-matrix.sh n6` built its rows every time;
  nothing ran one until the walk's ITCM placement was to be measured
  there, six days later. Now each board's platform.c asserts at compile
  time that its table, the three base regions and the frontend's share
  fit (`BOARD_REGIONS_FIT`; the old 16 stops the build), and
  `test_devices_fit_their_share` holds each frontend to its own share
  (`_regions_rv32` and the rest) -- not to the build's largest, which in
  the default host build is G4MH's 26 for all four and held nothing: a
  mutant cutting RV32's share to 5 passed it until each had its own.
  **A budget split between two owners is checked against each owner's
  count where that count is known: the board's at its compile, the
  frontend's in a host test.**

- **Code moved to fast memory takes the calls into it along, or pays
  them twice.** E-Trace's walk -- 1,626 bytes the profile put at a third
  of a traced run on the F746 interpreted and half under the JIT -- went
  into ITCM once the CSR write had made room, in a sub-section after
  everything an untraced run fetches there. The JIT's run was 3.6%
  faster and the interpreter's 0.6% *slower*: the walk's entry points
  are cold for their callers, 16 bytes each, and had stayed in flash,
  so the interpreter, in ITCM, reached the walk, in ITCM, through a
  function 128 MB away -- a veneer out and a veneer back, every traced
  instruction; the profile had put 3.1% of the samples in that one
  16-byte function. Placed with the walk and still cold
  (`EMU_IN_HOT_TEXT_LATE`), the traced run was 6.2% faster under the
  JIT and 5.3% interpreted, faster at every layout tried, untraced
  CoreMark within 0.02%. An experiment the day before had moved the
  walk without them and recorded the interpreter 3% slower without
  asking why.
  **Place a path, not a function: read the profile for every hop
  between the caller's memory and the callee's.**

- **A relation put into a generator is put in whole.** x86-64 lowers the
  `.wv` narrowing forms now, a lane at a time, so fuzz-ir draws them; a
  mutant dropping the round-to-even term's v[c] went unfound for 120 s.
  The `.wx` form's draw already had the known remedy, a count of 0 to 3
  half the time, and giving `.wv`'s vs1 the same found nothing in another
  120 s: a random 32-bit value shifted by 2 is far outside 16 bits, the
  clip saturates, and saturation hides the rounding -- the second half of
  the same relation, which `docs/fuzzing.md` had recorded as the reason
  no fuzzing reached it. With one value below 256 moved into vs2's group
  half the time as well, the mutant diverged in 85 s, and the `.wx`
  form's own rne mutant, not found in 120 s without it, in 63 s. **A tie
  is a property of the operands together: make every operand it depends
  on small, not the one that was easiest to reach.**

- **A count of what was not tested is split by its reasons before it is
  read.** fuzz-ir printed one number, "not lowered", and the board's
  replay had 3,154 of 24,237 -- recorded since its first run as "what
  Thumb-2 refuses and x86-64 lowers", the replay's blind spot, and left
  there. Split by the lowering's own account of each refusal, it was
  2,945 blocks of four operations no frontend emits (Zbs's `BSET` and
  siblings, which RV32 open-codes because Thumb-2 refuses them), drawn
  by the generator on the board anyway; on the host 634 of 718 were
  memory bit operations drawn on targets with no flags, which x86-64
  rightly refuses. Two generator lines, and the board compares 99.0% of
  the corpus instead of 86.8%. The first attempt at the split asked
  `emu_ir_can_lower` which instruction it declined, and it named
  `CONST`: it answers only what frontends ask. **Ask the thing that
  refused why it refused; a classifier built from a second component's
  answers classifies that component.**

- **A margin justified by nothing being that big binds whatever comes
  later.** A Thumb-2 block keeps its constant pool at its end and
  lays it down early once the oldest load waiting on it is 3,072 bytes
  back, leaving 1,023 of `LDR.W`'s reach for the IR instruction being
  lowered -- "no guest here has a block that long", the comment said,
  "which is why it is a margin and not a measurement". The vector
  lowerings came after it: an m8 single-width operation is 32 words of
  ten instructions or more, and behind a pooled load its block lost the
  literal and was refused. That went into `declined`, which counts
  every refusal, where vecops' 163 on the F746 read as the harness's own;
  and into fuzz-ir's "past a table", where the board's 185 had just been
  recorded as the 64-exit table. The byte narrowing, up to 2.5 KB for an
  m2 group, added 12 to vecops' count, and that difference, read against
  HEAD's count rather than alone, is what showed it. With the pool
  checked between words, HEAD's tree declines 64 on the F746 and 36 on
  the N6 instead of 163 and 54, and 111 of the replay's 185 compare.
  **When a comment justifies a limit by the absence of something, grep
  for what has been added since; and split a refusal count before
  naming its cause.**

- **A lowering behind a promise that cannot be made never runs.**
  `emu_ir_can_lower` answers by operation; a clip's rounding mode is in
  the instruction's immediate, where it does not look, so it may promise
  a clip only if some path lowers it at all four modes. Helium has the
  clips at rnu and rdn; for halfwords the DSP path had rne and rod, and
  for bytes it had nothing -- so a byte clip was the helper's on the N6
  at every mode, and Helium's byte clips, written in faf9079 and
  described as lowered beside the rest ("from and to 8 and 16 bits,
  every form"), were never once reached. That commit's clip mutants
  were found -- at 16 bits, the only width a clip could run at. Lowering bytes on the DSP path made the
  promise possible, and a mutant of Helium's byte clip then changed
  exactly the lines under rnu and rdn. **Trace a new path back through
  every gate in front of it, the admission included, and show a mutant
  of it found on the board.**

## G4MH, from the frontend's scope notes
Moved to [`docs/frontend/g4mh.md`](frontend/g4mh.md) -- what is
implemented, what is not, and what is *simplified* is project status
rather than a lesson, and it was 170 lines of this file.

The two things from it that belong here, because they are how the
mistakes get made rather than what the mistakes were:

- **A length decoder that answers from a rule of thumb will not tell
  you about the slot the rule is wrong for.** `g4mh_insn_len` said "op6
  below 0x30 is 16 bits", which is true of every G4MH encoding except
  `JR`/`JARL disp32` -- 48 bits at op6 0x17, sharing MULH imm5's slot.
  So the second stage never ran, `g4mh_insn_is_48` was never asked
  about the case it had always handled, the two halfwords past the
  first read as zero, and the jump went to `pc + 0`. **An infinite
  loop, not a wrong answer**, in a fully-written implementation that
  had never once executed. The comment naming the slot was accurate;
  the code it described was unreachable.

  Two things generalise. **When a decoder is staged, the first stage's
  shortcut is where the exceptions hide** -- it is the one that answers
  before it has the bits that would tell it otherwise. And the same
  rule was spelled a second time in `g4mh_is_16bit`, which is how they
  came apart; it defers now, and a property test asserts the two agree
  across all 65536 first halfwords. That test exists because nothing
  downstream can see the divergence today -- the JIT declines that
  opcode for other reasons -- and a capability that depends on nobody
  exercising it is not a capability.
- **An ISA that reuses a register field as an opcode extension will not
  tell you when you ignore it.** `reg2 == 0` is an opcode extension
  throughout G4MH: `CALLT` hides in the `MOV imm5` slot, `DISPOSE` in
  `MOVHI`/`SATSUBI`, `MOV imm32` in `MOVEA`, `JMP disp32` in `MULHI`,
  `JR disp32` in `MULH imm5`, `PREPARE` in `JR`. Decoding on the opcode
  alone made six unimplemented instructions retire silently as writes
  into r0. Before adding an encoding, grep the manual for every
  instruction sharing its opcode -- **and its width**: a shared opcode
  can hold instructions of different lengths, and a wrong length is not a
  wrong answer, it is a desynchronised instruction stream.

  **It happened a third time, and this one degraded rather than
  failed.** The same field distinguishes the link forms from the ones
  that update a pointer: sub-opcodes 0x370-0x37A are LDL/STC at
  `reg2` 0-1, `[reg1]+` at 2-3 and `[reg1]-` at 4-5, with the low bit
  choosing zero- over sign-extension. Matching on `sub` alone ran every
  `ld.w [rN]+, rM` as `LDL.W`: it loaded the correct word, took a
  reservation nobody asked for, and **never advanced the pointer**. No
  trap, no wrong arithmetic -- a loop over an array just re-read element
  0 for ever. CC-RH emits it for every such loop, so this was reachable
  by the first compiled guest that walked memory, and `barrier3`
  reported three cores' results as `PE0=7 PE1=7 PE2=7` when the slots
  really held 7, 107 and 207. **Three cores that had all run correctly,
  reported through one pointer that never moved.**

  Two things about finding it. The trace said `.short 0x17e6, 0x037a`,
  which reads as a disassembler gap and hid the store for a whole
  session -- the disassembler is not a decoder, again, and it now knows
  the slot. And the wrong suspect looked far better than the right one:
  the visible symptom was `pe * 100` coming out 0, so `MULHI` was
  blamed, checked against CC-RH, and found correct. What settled it was
  reading the *post*-state in the trace rather than the disassembly --
  `tp` went 7 to 0x64 across the multiply, so the multiply was right and
  the value was being lost afterwards.
- **`reg2 == 0` as an opcode extension, fifth instance, and this one
  stopped every compiled C guest.** `Bcond disp17` shares op 0x3F with
  `LD.HU disp16`; the interpreter tested only w1's bit 0 -- true, and
  not sufficient -- so every long conditional branch decoded as a load
  through whatever register the *condition field* named. CC-RH emits
  that form for any `if` whose target is out of the 9-bit branch's
  reach, which is ordinary compiled code, so nothing linked against the
  C library could run: `sprintf` died 762 instructions in.

  **It is not a wrong answer, it is a wrong trap**, and that is what
  made it findable: MAE and MDP at addresses like `0xFFFFFE68`, which
  is a register plus a sign-extended branch displacement read as an
  address. Print MEA in the vector table -- a protection trap naming
  only its pc says an access was refused without saying what was
  reached for, and the two are rarely near each other.

  Three things generalise past the slot.

  **A branch's second halfword is a displacement, so it must be
  classified before anything that switches on it.** The IR tests the FP
  group as `w1 & 0x7FF >= 0x400`; a backward branch has w1 near 0xFFFF
  and landed in that range, while a forward one with a small
  displacement fell through and worked. **Forward and backward failed
  independently**, which reads as a half-working implementation rather
  than a misplaced test.

  **The sign lives in w0, not in the displacement halfword** -- so a
  forward-only test passes against an implementation that gets every
  backward branch wrong. When the whole difficulty is one input, test
  that input.

  **Three sites, not one.** Interpreter, IR translator and
  disassembler; the first two are separate copies in this frontend and
  that is now the third time it has bitten. The unit test runs the same
  program on both backends for exactly that reason -- and asserts the
  *encoding* against CC-RH's bytes separately from the behaviour,
  because a macro bug and an emulator bug fail identically from the
  outside and a round went on confusing the two.
- **A second target is the only audit a data format gets.** DOOM's
  baked tables had been generated, shipped and played for a whole
  session on RV32 while carrying four defects, every one of which x86
  and RISC-V forgive and an RH850 does not:

  | defect | why the first target did not care |
  |---|---|
  | baked texture arrays two bytes short | the generator hand-counted a 14-byte header where the struct pads to 16; the host's linker aligns the next array, so the overrun reads padding |
  | lumps packed at odd offsets | DOOM reads WAD structures in place; x86 does misaligned loads in hardware |
  | the shrinker renumbered lumps | the tables index lumps *by number*, and the numbers still happened to resolve |
  | 99 of 138 sprites stripped | `R_InitSpriteDefs` walks all of `sprnames` and dies on the first with no lumps |

  The last one is the sharpest: the sprite list was built from
  `ADD_SPRITE` lines the generator prints *as it plays*, so it records
  what one play-through touched. Which sprite it then dies on is an
  accident of ordering -- MISF, the rocket launcher's muzzle flash,
  because you would have to fire one during generation. **A list
  derived from observing a program is not a list of what the program
  requires.**

  None of the four announced itself. Three presented as a fault at an
  address (`0x49420411` is a patch index and the two ASCII bytes of the
  next array), and the fourth as a missing sprite in a WAD that
  contained it.

  **The third target was the first big-endian one, and audited the
  code rather than the data.** `NAME4` was written for G4MH to read a
  lump name a byte at a time, little-endian by construction, under a
  comment saying both sides of every comparison go through it.
  `W_CheckNumForName` put only one side through it and read the other
  as a native `int` -- equal on every little-endian target, and on
  PowerPC no lookup ever matched. **A fix made for one target's rule
  can be written in another target's assumption**, and the comment
  claiming symmetry is where to look.
- **"Runs to the instruction cap" is not "works", and the difference
  was two billion instructions.** With the clock dead, DOOM printed
  every line of its start-up, loaded E1M1 and then span for ever --
  `TryRunTics` waits for time to move before it will run a tic. No
  trap, no error, full output.

  The cause was a hook nothing calls: the LTSC was wired into the
  frontend's `advance_time`, which takes a tick delta, while the host
  runner drives guest time *absolutely* through `set_time` -- as it has
  driven the CLINT all along. `advance_time` on a frontend is reached
  by no caller in this tree.

  **Ask the device, not the program.** A ten-line guest that starts the
  counter and reads it twice answered it in one run, after the trace
  and the game had said nothing. And the regression test drives the
  *frontend op*, not the device: the device was correct throughout, so
  a test calling it directly passes against the bug -- which is this
  file's own rule about testing the thing that was actually wrong.
- **`.short` from the disassembler is not evidence of a decoder gap,
  and treating it as one costs sessions.** This file already says the
  disassembler is not a decoder; the sharper form is that its output
  *cannot distinguish* the two, so a trace full of `.short` reads as
  "unimplemented" when the interpreter has been executing it correctly
  all along. `g4mh-sweep` histograms them over a real image and each
  candidate is then confirmed by executing it with the RIE vector
  armed. Of three gaps in DOOM's `.text` -- the bit operations and MUL
  imm9, 779 sites -- **all three decoded correctly and none trapped**.

  The limit is worth stating because it is the dangerous direction: a
  slot the disassembler *names* can still be decoded wrongly, and the
  sweep cannot see that at all. Bcond disp17 was exactly that case.
- **There is a second encoder, and it is the only thing that can say a
  hand-written opcode constant is wrong.** `scripts/g4mh-check-encodings.sh`
  assembles with Renesas CC-RH and prints the fields this frontend
  decodes them into. Run it *before* writing a constant. It found
  `CMPF.S`'s field split on its first run, and every constant added
  since came from it.
- **A tool that silently drops a class of input reads as the input
  being unsupported -- and that reading gets written down.** The same
  script has now dropped three classes by parsing its listing too
  narrowly: 16-bit encodings (it matched only 8 hex digits), then
  48-bit ones (4 or 8, where those are 12), then anything on a
  continuation line (it demanded a numeric line-number column, and
  CC-RH lists the 48-bit forms under `--`). A dropped line and a
  rejected instruction look identical -- both are absent -- so the
  second of those became a *documented blocker*: "CC-RH's assembler
  does not accept `LD.DW`/`ST.DW`, so their encodings are not guessed
  at". It accepts them, and the encodings were a five-minute check
  behind a regex. When a tool reports that something is unsupported,
  confirm it *said so* rather than merely failing to mention it.
- **An invalidation has a scope, and a cache each core keeps for itself
  has to honour it.** Writing what each frontend's sync instruction
  discards, to fuzz self-modifying code, put three behaviours side by
  side: RV32's FENCE.I and G4MH's SYNCI asked every core to discard its
  blocks, PowerPC's `icbi` only the core that ran it. For the first two
  that is more than the architecture asks -- each is local, and a hart
  that wants another's code runs its own. For `icbi` it was less: it
  invalidates the block in every processor's instruction cache, and Book
  II 1.8 has the program waiting for the writer's flag run an `isync`
  and nothing else. Cores on one thread share the block table and could
  not show it; under `EMU_SMP` each has its own, and a check in `ppc-smp`
  read 49 stale answers of 50.

  Half a fix would have passed for one: asking every core is not enough,
  because a core looks for the request when its slice starts, tens of
  thousands of instructions apart. `isync` has to look. Reverting either
  half fails the check in 40 runs of 40, which is why both are known to
  be needed.

  No fuzzer could have found it: the harness runs its cores in turn on
  one thread. The question that did -- what does this instruction reach?
  -- is worth asking of every maintenance instruction before a second
  core exists.
- **A budget of one is not a small budget.** Judging self-modifying code
  needs the interpreter's side to run an instruction at a time, and the
  first thing that reported was a disagreement on a seed that had passed
  for weeks: a WFI that is the last instruction of its budget returns
  BUDGET, not WFI, and with a budget of 1 every one is. The harness asks
  the core whether it is parked now (`fz_next_t::parked`). A disagreement
  in the first minute of a new harness is the harness until shown
  otherwise.
- **A seed that found nothing under its own mutant was read as the
  fuzzer's reach.** `smc-synci.asm` was written so that a translation
  kept past G4MH's SYNCI or CACHE would show, and both mutants were
  reported "found, by fuzzing", at inputs 860 and 3,442, in seconds. The
  inputs were the seed with a byte or two changed. Replayed alone, the
  seed agreed with either sync discarding nothing, and disagreed only
  with both off: its `stsr eipc, r20` wrote over the register the
  rewritten ADDI had been summing into, so the wrong sum lived for a few
  instructions, and its CACHE only ever followed an instruction the
  translator refuses, which is interpreted and so right. "Found by
  fuzzing" beside "found by an input it started from" on the other
  frontends was the tell: a seed written for a mutant should be the
  second. Replay each seed on each mutant it is for, one at a time, and
  follow the wrong value to where the harness looks.
- **The interpreter computed what it should have refused, and the
  translator's comment said so.** Lowering the float compares
  (2026-12-23), the translator copied the integer ones' rule: a mask may
  be written over the first register of its source group, and any other
  overlap goes to the helper. A mutant that dropped the rule changed
  nothing, in the unit tests, the guests or the fuzzer. The helper
  computed the overlap element by element, reading a source it was
  writing, and so did the lowering, near enough. `rv32-vector.md` said
  that in one place and, in another, that reserved overlaps are refused
  as Spike refuses them; `veccmp.c` had a case for it, asserting that
  both backends computed the same wrong thing. Spike's
  `VI_CHECK_MSS` settles it, and a probe that takes a bit a case for the
  trap showed all three at once: the integer compares, the float ones,
  and `viota.m` with its source inside its destination. The first
  reading of `rv_vec.c` had put the integer compares among those that
  checked -- the check read was `vmadc`'s, forty lines from where it was
  looked for. The probe did not care what had been read.
- **The harness had the answer and did not compare it.** Two mutants of
  the Thumb-2 float compares survived the F746's replay: `VCMPE` made
  `VCMP`, and the block no longer counted as one with FP, which leaves
  its flags unread. The first guess was the corpus, so the generator was
  taught to make a compare of quiet NaNs; 14 such inputs later they
  still survived. `fuzz_ir.c` accumulated the flags in `fe` and said, in
  the comment over `same()`, that `fe` alone was not compared -- the
  reference's arithmetic is the host's FPU and has no flags to give. For
  a compare it can have them exactly. A block with no other FP is held to
  them now, and the two mutants fall. When a mutant survives an input
  built for it, stop building inputs and follow the wrong value to the
  comparison.
- **A relation drawn a piece at a time is never drawn.** fuzz-ir's masks
  were made sparse half the time, their first words cleared by a random
  count, at a random width, group and vl. A `vfirst` that counts each
  word from 0 is right whenever the first bit is in the first word; to
  see it wrong takes 128 elements, vl covering them, no mask in the way
  and the first word clear. 504 replayed inputs had none, and a minute's
  fuzzing on x86-64 did not find the like. One byte that asks for all of
  it did, at input 114,740. The guest had the same hole, and has a last
  group that walks one bit through each end of each word.
- **A new guest overwrote an old one.** `cat > tests/guest/vecmask.c`
  created the file it was meant to and replaced the committed guest of
  that name, which tests the masked widening and narrowing forms.
  Nothing said so: the build passed, with the wrong program under the
  right name. `git status` a few minutes before showed nothing
  uncommitted in it, so it came back whole from HEAD and the new guest
  is `vecmaskop.c`. Ask whether a path exists before creating it, and
  read `git status` for a modified file where a new one was meant.
- **Running two suites at once to save time made one fail.** The ctests
  of three build trees ran side by side and `arch-test-I` failed in one.
  Alone, it passed. `run-arch-test.sh` keeps one suite directory for
  every tree, `build/arch-test`, and empties its run directory as it
  starts. Trees are independent only where their tests write inside
  them. The script takes a lock beside that directory since 2026-12-29,
  so that a matrix's rows can go side by side: two runs started together
  passed, one 3 s behind the other.
- **A replay of nothing was clean.** The whole corpus was to go through
  the F746 last; `cp dir/*` of 26,000 files failed with its message
  among others, the directory stayed empty, and `ir-board.sh` built a
  firmware with no input, reached `IR-BOARD-END` with "differ 0", and
  said clean, exit 0. "0 s" was the tell. It refuses an empty corpus
  now.
- **The list of what to lower next was not what a compiler emits.**
  `docs/TODO.md` had the vector unit's next operations in an order taken
  from the opcode map and from kernels written with intrinsics, and said
  that no compiled guest used any of them. Thirty-nine plain C loops
  given to GCC at -O3 (`vloops.c`, 2026-12-23) used most of what was
  left, and called the vector helper 46,284 times under the JIT.
  Lowering the operations halved that. Of the 23,576 left, 21,000 were
  not a missing operation at all but a missing form of one: `vadd` and
  `vle16` and their like, lowered for weeks, in loops whose `vsetvli` GCC
  had moved outside, or on groups of half a register. Write the program in the
  language its users write, and count what it calls, before choosing.
- **`interp` did not move, and the first reading was that it had.** The
  report of the first round said the interpreter's share was "down to
  3,928". The binary from before prints 3,928 too: a vector instruction
  left to the helper is a call from translated code, and counts as
  translated. What shows it is a count at the helper -- a breakpoint on
  `rv_hart_vec` with an ignore count, or by instruction.
- **"Not kept" was a measurement of guests that could not show it.** A
  guard on vtype had been written, measured on eight guests and removed:
  helper calls the same, host instructions up by the guard. "Real code
  does not begin blocks there often enough", the document said. Seven of
  the eight guests were written by hand, with a `vsetvli` beside every
  operation. Three of GCC's 39 loops keep it outside, and `mat4`, which is
  one, went from 209 ms to 29 on the F746 with this round's lowerings,
  none of which it could have used without the guard. Record what a null result was
  measured on; it is the first thing to ask of it later.
- **Two backends that call one function agree.** The new operations are C
  functions which the interpreter of the IR, x86-64 and Thumb-2 all call,
  so the differential tests hold the call and not the arithmetic. What
  holds that is a model written apart (`vfn_mine`, `vf_ref.h`), the same
  source compiled without vectors, and Spike: `vecgen` writes its own
  instruction words, prints a line an operation, and `same-as-spike.py`
  wants Spike's 166 lines.
- **A comparison of two empty files is equal.** The first comparison with
  Spike said "interp = Spike" for both guests. Every file it compared had
  no lines: the shell's hook had emptied them on the way through `sort`.
  The count, printed above each verdict, was 0. A comparison asserts how
  much it compared.
- **Exit 0 was `tail`'s.** `fuzz.sh ... ; tail -3 log` reports `tail`, and
  a run that had stopped at a buffer overflow was announced as passed.
  The same day a build of a target that does not exist was hidden by the
  `grep` after it, and 180 tests passed against the binary from before.
  Print the status of the thing itself, before anything reads its log.
- **Every probe ended at the harness's cap, and none said so.** A probe
  writes `tohost` and loops; the emulator does not watch `tohost`, so
  `--max-insn` ends every run. One that needed 600,000 instructions read
  as a five-way disagreement with Spike. The first fix failed any run
  that reached the cap, which is all of them. What tells a finished probe
  is that it has parked: `run-probe.py` runs it 1,000 instructions longer
  and wants the same registers.
- **The timing build linked, and the row's own did not.** The N6's
  firmware with `vloops` in it fitted, was measured, and was the figure
  quoted; with the default guest it was 1,472 bytes past its ROM. Rule
  and row both existed ("with the row's own guest"). The matrix is run
  before the figure is believed, not after. It had no row for the N6 with
  floating-point vectors, or with those and the network, whose ROM and
  RAM together leave 10 KiB of 511: it has one now.
- **A sentence about the compiler, written from what it could do.** The
  backend's page said GCC makes Helium code of the new functions. A count
  of the vector instructions in the image, taken to put a number in that
  sentence, was 0 of 3,100, and -O3 made it no more and 4% slower.
- **Two boards declined an operation and every check passed on the
  helper.** Thumb-2's float minimum and maximum were gated on
  `__ARM_FEATURE_NUMERIC_MAXMIN`, which GCC defines for neither the M7
  nor the M55, both of which have `VMINNM`. `emu_ir_can_lower` said no,
  the translator kept its helper, the fuzzer's generator drew something
  else, and 31,266 replayed inputs, a generated guest and 39 loops came
  back right on both boards. The page describing the lowering was
  written meanwhile. A mutant of it changed nothing over 2,368 inputs;
  the first explanation was too few inputs, so it had every one with a
  minimum in it, 633, and then a guest with signalling NaNs against
  numbers in every line, and changed nothing in either. It was the
  second null result, not the first, that asked whether the code ran.
  The loops' table had said it an hour earlier: `maxf` 1.2 times faster
  where its neighbours were 3 and 9. Ask the core what it has
  (`MVFR2`), have the harness name what it leaves out, and read a
  speed-up that is missing as a lowering that is.
- **Gods stopped at an address no ST has a register at.** It reads
  `FF8265`, the STE's fine scroll, to learn which machine it is on; the
  model gave a bus error for a register that was not there, the game had
  no handler, and its pc ended in data. The chip select covers the whole
  block, so the read completes with whatever the bus holds. The same page
  of the map has places that do give a bus error, which is how a TOS finds
  a blitter or a clock, so the rule is the select's, chip by chip.
- **The trigger did nothing, and the stick worked.** The keyboard's
  processor reads the trigger of port 1 and the mouse's right button on
  one wire. While the mouse is on, it is a mouse button; only the command
  that turns the mouse off makes it a trigger. The model sent it as the
  joystick's, always, which is what a reader of the joystick's half of the
  protocol writes.
- **A machine that keeps the wall's time ran twice too fast, with a window
  only.** The FreeRTOS port's millisecond signal ended each `nanosleep`
  early, and the pacing took the call's return for the time having passed.
  Without a window it had been run `--warp`. `clock_nanosleep` to an
  absolute time, in a loop, does not care how often it is woken.
- **Every test of the 68000's translator ended by writing the flags.** One
  test runs each of its 46,083 instructions on both backends in five kinds
  of memory and compares registers, memory, clock periods and accesses. It
  found nothing, and then mutation took the flags out of MULU and of MOVEQ
  and it still found nothing: each program ended at `STOP #$2700`, whose
  operand is SR. The fuzzer's ended the same way. SR is stored first now.
  The other half came from the same kind of run: the flags each
  instruction *started* with were the low bits of its own operation word,
  a convenient number that is different for each. Bit 4 is X, and bit 4 of
  every ADDX and SUBX is 0. The registers were small, because they are
  indices and shift counts too, and with small registers EXT.L from a byte
  is EXT.L from a word. A test of values now takes 700 words through every
  pair of ten awkward ones. None of this found a defect in the translator,
  which is not something the first test could have said.
- **The interpreter was compared with itself, twice.** Once in the unit
  tests: they share one code buffer, a test before had made it 64 KB, and
  a buffer that has compacted has new code wait until it is hot. 59
  instructions of the first round were translated. And once in ctest: the
  script that compares a guest's output on two backends dropped every line
  that starts with a space, to be rid of the emulator's own report, and
  the guests print their results indented.
- **An instruction made twice.** A block that finds in the middle of an
  instruction that it has to stop gives the whole of it to the
  interpreter. A device must not be asked again, so the interpreter gets
  the answers in the order they came. A long word half in RAM and half in
  a device, then a store to nowhere: the RAM's half went the bus's slow
  way and was noted, and the second time was in the bus's cache, which
  notes and asks nothing. Its note was still first in the queue when the
  device's half came, did not match, and the device was asked again. The
  seeds found it in 45 seconds. The queue is searched forward now: an
  answer nobody came for is one memory gave.
- **The table of pages was tested before there was one.** A block of the
  68000's stores to RAM by itself through a table, once some code in RAM
  has been translated; until then there is nothing to protect and it uses
  a window. The test for "a page written, then run, then written" had its
  loop in ROM and its routine in the page, so the first store, the one
  that mattered, went by the window. Taking the protection out altogether
  passed. It calls a routine elsewhere in RAM first now.
- **+2% that was -6%.** The cost of the translator to the interpreter was
  noted as two per cent, from two runners as they happened to have been
  built. Both sides built alike from named commits said six per cent the
  other way on the same two games.
- **Six mutants "not found" by a fuzzer that had not started.** The
  verdict was printed with its reason beside it, `(exit 127)`: the shell's
  for a program it cannot find. `FUZZ_BUILD` had been given as a relative
  path, and `fuzz.sh` changes directory before it runs. A clean run ends
  with 0, so any other status without a finding is now "the run failed;
  nothing was measured", and the path is made absolute. Run again, all six
  were found, in 5 to 10 seconds each.
- **Ctrl-C did not stop a guest with a window, under a comment saying it
  always does.** `board.c` leaves ISIG on for that and says why. SDL takes
  SIGINT and SIGTERM when it starts and turns them into the window's close
  button, which stops the display and lets the guest go on. Nothing built
  `EMU_SDL` in the matrix, and every trial run had been ended by
  `--max-insn`. It was found by telling somebody how to quit, and then
  trying it. `window-ends` asks at a terminal, on SDL's dummy drivers.
- **What was left of a game was not what I was about to write.** The
  sentence said the chips' own work, video and sound. The profile, asked
  before it was committed, gave them a quarter, and as much or more to a
  program reading a chip's register: a call from the block, the bus's
  check, its search and its slow path, near 400 host instructions for one
  byte, 140 of them the chip's. And that was not the game either. Those
  20 M instructions are EmuTOS waiting for a disk: Frontier asks a chip 155
  times in a thousand instructions there and once in a thousand when it
  flies. The 40 M after them, one profile less the other, are the picture,
  the timers, and in *Gods* ten thousand interrupts a second. (Which was
  "1.5 M MOVEP" for ten minutes, from a counter of everything a block hands
  over; the histogram said half of them were RTE.) Ask what the program is
  doing in the stretch that is measured.
- **92,076 cases that two backends and a fuzzer had agreed on.** The 68000
  had 2.4 M checks, 230,000 runs of one backend against the other and a
  fuzzer, and one thing to read, the manual. SingleStepTests is 317,500
  single instructions from a model of the part's microcode. 36,470 differed
  in which half of a long word goes first, which the manual does not say,
  and all 55,606 that end in an address error, where it says "unpredictable".
  Six more were in lines the manual has: ANDI.L and BTST's periods, a
  divide's, LINK A7, CHK's flags, a DBcc to an odd address. The rules came
  out of the data by tabulating one column against the addressing mode, and
  the ones that did not fit were each a rule of their own (MOVE.W to -(An)
  stacks the *next* instruction's word). Each was written for every case and
  checked over every case; there is no list of exceptions.
- **The guest that went on from the frame's pc.** `sys` skipped a refused
  access by returning from its handler, since the pc in the frame was the
  next instruction's: a choice of this emulator's, in the range the manual
  allows, and noted as "the one a handler that skips the instruction wants".
  `cdiff.py` read the same pc to find the instruction before it. With the
  68000's own pc one ran the end of its instruction as a program and halted,
  and the other called GCC's mistake the emulator's. Both name where to go
  on, or look on both sides of the pc, now.
- **`(uint32_t)-2`, added to 64 bits.** A divide's time has a term that is
  two less for two positives. The 317,500 cases passed, on both backends:
  the runner took the difference of two clocks as 32 bits. The unit test
  beside it reads the clock with `CHECK_EQ64` and said `0x100000094`. The
  rule about a harness narrower than the value was already in CLAUDE.md. The
  runner now counts in 64, and was seen to fail, 179 cases, before the fix.
- **Zero differences under the JIT, at the first attempt**, is the result
  to doubt. The runner says who ran each case since: a block by itself
  189,881, the interpreter called from one 127,619, nobody outside of one.
- **0.7% more code, 12% more time.** What the cases changed made the
  translated CoreMark 816 bytes larger on the F746, and at 96 KB it went from
  354 translations to 553. At 128 KB, where it fits, it is 0.5%. 680 of the
  bytes were the word MOVEM reads too many, in the epilogue of every
  function. Reading a byte of it, to save the test for an odd address and the
  swap, saved 8: the Thumb-2 check has the alignment in its mask, for
  nothing. It was put back. What paid was one check for the whole list
  (`EMU_IR_SPAN`, the same day): 5,180 bytes less at 128 KB, 340
  translations at 96 KB, and 16.95 host cycles an instruction against 18.91.
- **A corpus chosen for spans that held almost none.** The replay of the
  fuzzer's corpus on the F746 was clean, 3,419 inputs, and seven mutants of
  the new Thumb-2 lowering were to be asked of the inputs that build a span.
  Two in a row changed nothing. The script that picked the inputs had copied
  none -- a listing filtered on its way through a hook -- and the next line,
  meant to show one, ran `fuzz-ir ""/directory`: libFuzzer took the empty
  directory for a corpus and filled it with 773 inputs of its own. Counted
  properly, 45 of the 3,419 had a span, so the clean replay had said little
  either. 720 written to the generator's layout, each with a span, found five
  of the seven; the two others only choose the slow path where the fast one
  would do. Count what an input set holds of the thing it is for, in the
  program that reads it, before believing what it does not find.
- **A guard that guards nothing in the model.** fuzz-ir had a store guard
  that sends an inlined store to the target's function, whose store was the
  same write: a lowering that forgot to ask was right. It had been written
  down, as "invisible to its model", for a month. Two lines made it lower the
  guard, as a store drops a reservation: 14 inputs of 720.
- **A report that had been promised.** The plan for the loop kernels said a
  run prints the loops it saw, by kernel and by refusal; the counters were
  there from the first day, read by a unit test and a fuzzer. Asked for by
  the user, it took an hour, and the first thing it said was that 13 of RV32
  CoreMark's 25 loops, and 24 of the 68000's 33, are refused for an exit
  before their back edge.

## 2026-12-24: Gods at half the cost, and the picture that was the RAM

*Gods* being played went from 81 host instructions an instruction to 42
under the JIT, in five commits (`c005a38` to `808e8eb`).

- **The window was the host's framebuffer.** A 68000 block reaches one
  region by itself, "the largest RAM there is". On the host runner that was
  the picture, 3 MB at `0x30000000`, where 24 bits of address do not reach;
  the guest's RAM is 1 MB. Every load and store of a bare-board guest had
  been a call since the translator was written. All the tests passed: a call
  is right, and that is what makes it invisible. It was found by taking a
  documentation table again instead of copying it: `crypto` and CoreMark
  were 6-7% *slower* after a branch that made the game twice as fast.
  Corrected, crypto is 66.0 M host instructions for 194.7 M, CoreMark 35.8
  for 58.1. Two things would have shown it on the first day: a counter of
  the plain memory a block did not reach (the report has one now), and the
  ratio, 2.6 for crypto where RV32, PowerPC and ARMv7-M have 8.3, 9.2 and 11.
- **The wrong cause, fixed and tested.** The counts by page said that the
  slow accesses were all to `8ff000`, the last page of the RAM, and the
  table of pages does refuse the last page of a region. So the probe was
  rewritten to need no promise about the page after, with a test of every
  offset at a page's end, all of it correct -- and crypto went from 208 M to
  232 M. The program does not use the table at all. One breakpoint in the
  slow path, printing the core's state and the regions, took a minute and
  had the answer. Look at the state where the thing goes
  wrong before writing the fix for a reason that would explain it. The
  rewrite cost *Gods* 0.5% and is not kept.
- **A contract that only a chained program tests.** The exit stub takes the
  pc in `eax`. Nothing said so, and a lowering that stored the pc from the
  register it was in left another value there. Unit tests, SingleStepTests
  and fuzz-ir run a block and leave it; the stub's lookup is only used where
  one block follows another. A game's picture showed it.
- **The cause written in the list was not the cause.** `TODO.md` and the
  68000's page had *Gods* slow for its ten thousand interrupts a second,
  "with one MOVEP and an RTE in each", both stepped by the interpreter. The
  profile gave the interpreter 48,000 instructions of 40 million, under 1%.
  The time was in the flags, in the slow paths standing in the way, in a
  loop that waits and in the picture. The list also said that `--warp` draws
  every frame; it draws one in eight.
- **A loop that waits has a test by time.** Making its turns at once is only
  right if it stops where the turns one by one would have: fourteen loops
  are held to the interpreter at every deadline, and the machine, asked for
  its events at its deadlines, to one asked at every cycle.
- **`perf` can be throttled and not say it.** At one sample in 100,003
  instructions the kernel dropped a third of them; the shares were still
  usable and the total was not. The totals are counted, not sampled.

## 2026-12-24: the blitter, and the ROM that draws with it

- **What a case does not use holds noise.** The manual gives a line of one
  word its first mask and says the last is not used. The test of 6,000
  random rectangles knew that, worked out one mask for such a line, and
  wrote it in both registers to have them tidy: the one mutant of 24 that
  survived used the last. The registers no word of the line uses are random
  now, and it is seen in the first rectangles.
- **A line nothing drives has a level.** An ST without a blitter has the
  MFP's input for it open, which reads high. Written with the blitter, its
  reset drove the line low for a machine that has none. The blitter's own
  tests all have one and could not ask; an older test, of what the MFP's
  register reads with nothing connected (`F9`), did.
- **A game asks the ROM which machine it is on.** *Ishar II* and *III*
  write to the STE's sound chip if the ROM says it is 1.06 or later, and
  the 256 KB EmuTOS says 2.06. The same disks run with the 192 KB one,
  which says 1.04. Before looking for a defect in the machine, try the ROM
  the program was sold with.
- **Somebody else's code is the better test of a chip.** Atari's own ROMs
  draw the desktop with the blitter when they are told to, and without it
  when there is none. One session with each, and the two pictures are the
  same to the pixel: 133,644 words over which its author's reading of the
  manual and this one's agree.

## 2026-12-24: the STE's sound, and what Atari's ROM says of its machine

- **The ROM is a document.** The article the DMA sound was written from has
  the Microwire's data register shift out and come back as it was. EmuTOS
  hung at its first volume: it waits for that register to read zero. TOS
  2.06 does the same, and its data has a one below the last bit its mask
  sends, put there to be the last to leave. The mask does come back, which
  is what Atari's own handbook waits for. Nobody's description had both.
- **What it does without a guard works.** TOS 2.06 asks for a Mega STE's
  parts one at a time, each with a handler for the bus error in place, then
  writes the density register at `FF860E` before every disk command with
  none. Plain STEs were sold that ROM, so the address answers on them. Two
  bombs under the logo were the whole symptom.
- **A wrong model can be what makes a program work.** The memory controller
  repeated a small bank where an ST's does, on an STE too. TOS 2.06 knows
  one from the other and looks at 256 and 512 KB, found no repeat, took 1 MB
  for 4 and put its stack where there was nothing. Corrected, TOS 1.02 and
  1.04, which had reached their desktops on the STE, show a black screen
  there with less than 4 MB: they look 512 and 1,024 bytes on, as on an ST,
  and an STE answers "4 MB" whatever it has. Atari sold it with TOS 1.06.
  The machine's report now says what a ROM took the memory for.
- **A test from the data sheet, not from the formula.** The tone controls
  were a filter added to the sound, under a comment that had them "near
  their full 12 dB" at the frequencies the sheet gives. The first test held
  them to what the formula should give at 0 Hz and at 25 kHz and argued
  about tolerances. Held to the sheet, with a sine at 100 Hz and one at 10
  kHz, 12 dB up was 11.4 and 12 dB down was 7.2: a cut is a boost's curve
  turned over, and its filter turns at another frequency.
- **A driver that builds a tree for each mutant tests few.** 55 mutants
  were going to take over an hour, each a build from nothing: the variable
  meant to let ccache find them, written before `cmake ... && cmake --build
  ...`, was the first command's alone. Trees that stay built, one file
  compiled again for each and no link-time optimisation: eight in 12 s. The
  driver checks that the program was linked again, or a mutant that was
  never built reads as one that survived.
- **Five survived that the test could have seen**, each a moment nobody had
  looked at: a mono sound stopped between the two samples of a word and
  started again, the wire between two bits, RESET while a sound plays, a
  write to the counter while it counts, one button of two let go. A device
  is tested where it is idle first, and that is where it is simplest.

## 2026-12-24: disks that are somebody's files

- **What a generator cannot spell, by its mutants.** Once the one defect it
  found was out, `fuzz-floppy` agreed with the controller over 128,000
  inputs, and 12 of 54 mutants survived it. One was a line whose loss
  reaches nothing worse. The others were questions nobody had asked. A
  damaged byte was any value, where an end off by one needs one more or one
  less. The masks of the bits that change repeated every eight bytes, and
  every sector's size is a multiple of eight, so a mask read from the wrong
  sector was the right one. The sectors' data always followed the track's
  image, where real files have it inside. How long a sector took was not
  asked. A record for track 86, one past the last, was left to chance, and
  chance had not made it in 35,000 inputs.
- **The input is the program's, but the reference is the file's.** The first
  damaged disks crashed the harness and not the reader: the reference went
  on writing where the undamaged description had said.
- **A file mapped where the memory was.** A disk whose file must not be
  written starts as a private copy; at the first write the copy goes to a
  file beside it, which is mapped at the same address. The machine keeps its
  pointer, nothing has to be saved at the end, and a run that is killed has
  lost nothing. It needs to be told before the first byte changes, not
  after: that is the only thing the contract gained (`disk_written`).

## 2026-12-24: a picture drawn as the beam goes

- **A program timed on the machine is a reference, and it outranks a rule.**
  Nobody here has an ST. Zerkman's MPP viewer writes 48 to 56 colours into
  each line by counting cycles, and its converter says which pixel each of
  those writes is for, by numbers its author found on the machines. Run on
  the emulator with a picture of noise, one such routine holds the
  interrupt's entry, every instruction's time, the bus cycle of the second
  word of a MOVEM, the blitter's, the fetches and the shifter, to one pixel
  of 64,000. The first run was wrong by a constant 4 to 12 pixels, and that
  was the test: its start-up began the display routine in the middle of a
  frame, which the viewer never does.
- **It also refused a simplification the tests had agreed to.** The place
  that ends a line's picture for the last time was asked at one rate and
  obeyed at all three. The articles' pseudo-code gives it one rate at a
  time, a mutant of the exception survived, so the exception went, from the
  machine, from the model beside it and from the test, and all three agreed.
  Mode 3 did not: 18,304 pixels below the line that opens the lower border,
  whose 60 Hz lies over that place, and which has 230 bytes like the others.
  A survivor is a question for the reference before it is a line to remove.
- **Ask a deadline what it promises.** `st_video_due` says when the video next
  matters, and `test_deadlines` held it by its effect: the same interrupts at
  the same cycles as from a machine looked at every cycle, in 160 set-ups.
  Five mutants of it survived. Asked directly instead, at 8,000 random moments
  after a few writes of the rate, against stepping the machine to what does
  come next, it was wrong in three ways: late for a picture that only its
  line's end ends, late for a line never asked about its successor, and 29
  lines early for one asked twice, at two rates. Each needs a rate changed at
  one place in a line and a counter waiting for the next, which is what an
  overscan routine is. The flag that said a line had been asked was the cause
  of two, and is gone: how far the beam is says it.
- **An early deadline is a cost and a late one a defect**, so the two want
  two checks. Late is never allowed. Early is allowed only where the answer
  can still change, a frame's end; everywhere else it has to be exact, or a
  mutant that answers "now" passes and the machine crawls.
- **Three conditions in front of a fast path, and two did nothing.** A write
  to the palette that no one will see skips the beam; it also asked that no
  blit was going on and that no event was late. Both mutants survived, since
  a frame that starts within the blit's 256 cycles has 34 lines before its
  first pixel. Fewer conditions, and the loading phase 0.5% faster.

## 2026-12-24: a board that is not an STM32

- **A memory's timing is tested out of order, or it is not tested.** The
  RP2350 reads its flash through a controller, and the start-up code changed
  that controller to a faster format, read 32 words and compared them with
  what the slow format had given. All 32 were right, and the firmware locked
  up on the first jump. Reads that follow on are one transaction on the
  wires: the check had asked for one address and 128 bytes, where code asks
  for a new address at each jump, and the time the chip wants between two
  transactions had been left at none. The vectors' cache lines held
  `000000088ccccccc`. The words are compared in an order now in which none
  follows the last, and the boot ROM's deselect time is kept.
- **Look at the state where it goes wrong before fixing what would explain
  it**, again. Two rounds went to waits and barriers around the register
  writes, which were sound arguments about a different fault. What settled it
  was reading 160 KB of the flash through the probe twice, through the cache
  and around it, against the image: around it, all of it right; through it,
  four lines wrong, and which four said that single reads failed.
- **A deadline compared for equality is checked after it is set.** The
  RP2350's alarm fires when the timer *equals* it. The guest's handler set
  the next one 500 us on from the last, and under the JIT the first time
  through took longer than that, since it was being translated: the moment
  had passed, and the next match was 71 minutes away. Interpreted, 100
  interrupts of 100; under the JIT, 2. The driver is what was wrong, and
  would be on the real part behind a long enough interrupt: it reads the
  timer after writing the alarm and sets it again if it is late.
- **A first time through is not the time of the thing.** 25 characters at
  115200 baud took 4.7 ms under the JIT where they last 2.2, most of it the
  translating of the loop that sent them. The guest does it twice and
  measures the second; it says both.
- **A test written for the source it had.** `isatest` took any answer of
  Zkr's `seed` but WAIT for its sixteen bits. The specification has a third,
  BIST: a self-test said no, once, and the caller asks again. No STM32 had
  ever given it, and the RP2350's generator checks its own output and does.
- **A datasheet's setting is measured on the part.** The generator samples a
  ring oscillator every N clocks, and the datasheet suggests 20 to 25 for
  the chain used here. Its own checks refuse 40 blocks of 40 at 25, 2 of 300
  at 100, and none of 1,200 at 200, over the four chains.
- **"No control block found" contains "control block found".** The runner
  looked for the words of a failure, found none it knew, and went on to read
  a console that was not there. It looks for the words of success now, in the
  case OpenOCD writes them.
- **What runs from a flash behind a cache pays for its breadth.** Translated
  code and the interpreter's loop fit the RP2350's 16 KB cache, and the
  translator does not: a 624-instruction guest of 22 blocks missed 25,000
  times. Reading the flash twice as wide and half as fast again took that run
  from 4.6 M cycles to 2.6 M, and CoreMark in a buffer that holds it from
  11.75 cycles an instruction to 11.45.

## 2026-12-24: closing what was open

- **A table made smaller to save RAM is measured before it is shipped.** The
  F446's guest was 132 bytes short of `isatest`, and the declined pcs' table
  took 12 KB of the part's 128. A quarter of its entries looked like the
  answer. CoreMark went from 33.79 to 50.54
  cycles an instruction, Whetstone from 72.53 to 99.96, since the counts of
  misses and evictions live in the same slots and a slot has one tenant. The
  entry was cut from 12 bytes to 8 instead, and nothing moved.
- **A test of a collision needs more keys than slots.** An entry holds 16
  bits of its context's hash now, and a mutant that dropped them passed the
  test of "declines are per context", which used two contexts: two of them
  land in two of 1,024 slots. With 4,096 contexts on one pc it fails at once.
- **Two rows that agree to the instruction may be timing the same crash.**
  callgrind's ARMv7-M rows read identical on two runners, 1,032,089 retired
  each, because the images were linked for an older memory map and both
  sides ran into a lockup. The output's hash agreed as well: both said so.
  The script refuses a guest that stopped now.
- **A harness's defaults are part of what it asks.** The system suite passed
  114 of 114 against the F746 when it was last recorded; asked again, 25 differed, and not
  one was the emulator's. The runner's RAM is 1 MiB unless told, the board's
  is 320 KiB, and the tests that read past the end of memory were reading
  memory. A comparison states the machine it is about.
- **Answers that cost a board are kept where the test is.** They had lived in
  a build directory, one `rm -rf` from gone, and the page that
  said so gave the reason as 3 MB. Compressed, a thousand of each suite is
  296 KB, and ctest asks them in a second.
- **What the host declines, no host test sees**, a second time: `pass_mac`
  makes the Cortex-M's MLA, x86-64 declined it, and the fuzzer ran 5.6 M
  blocks without the pass once firing. The host lowers it now for the tests
  alone. Offered to every guest it cost G4MH CoreMark 1.1%, which is why the
  switch is there and why it says why. And its generator had two of the three
  forms: the third, a product less a value, is the one the pass must refuse,
  and a mutant that took it lived 60 s; drawn, it was found at input 5,165.
- **A clock that has not started measures nothing.** FENCE.I was "about 10%
  of a boot" by the time the kernel prints. By the wall it is 47%: nearly
  every one of the 3,042 flushes falls in ten million instructions during
  which the kernel's clock moves less than 0.23 s. Cutting the run at eight
  lengths said where they were.
- **An estimate in a list is a debt with interest.** "0.7% of Dhrystone" for a
  fold of byte swaps had been carried since 2026-11-29. Built, it gave 0.3 to
  0.5. The list went from 64 boxes to 27 in this round, and most of the 37
  were not work that got done: they were limits, estimates and facts, written
  down where they belong. A list of open work holds what someone wants done,
  or it only grows.
- **"Somebody else tests that" is a claim to check.** A sentence saying lwIP's
  own project fuzzes TFTP and SLIP was written from its having a `test/fuzz`;
  a grep of that directory finds neither word.
- **"100% tests passed" counts the tests that did not run.** The round's last
  matrix said "ok (tests pass)" for two rows, and 22 of their 193 tests had
  been skipped: the references they ask -- Spike, SingleStepTests, EmuTOS,
  the E-Trace model, MPP -- are fetched into a tree's own `build/`, and this
  was a worktree that had none. They included the 68000's 317,500 cases, in a
  round that had changed how x86-64 multiplies. Linked in and run, all pass;
  the matrix prints the count of skipped tests now.

## 2026-12-24: a second Cortex-M from the first one's sources

- **The successor does not refuse what its elder did.** The F746 raises
  UNDEFINSTR for a should-be bit that is wrong, everywhere it was asked, and
  the expectation was that a Cortex-M33 would too. It ignores nearly all
  of them, runs `LDR r1, [r1], #4` and leaves the base in r1, extracts what there is
  of a bitfield past bit 31, takes an empty register list for nothing to do,
  and refuses the one malformed hint the M7 runs. `LDRD` of one register twice it
  refuses as the M7 does, so no rule covers the lot: `forms.py` makes one
  field wrong at a time and then all of them, 2,107 forms. A new core of a
  known family is asked everything its elder was.
- **The board's suites run the interpreter.** All 9,429 of the M33's
  answers agreed and the decoder still had five mistakes in it, since only
  the translator and the disassembler ask it. The unit test that holds the two
  readings equal over all 402,712,576 encodings found them.
- **A stack limit is a fault on a register write.** Translated code can
  refuse an access, whose helper returns a verdict, and has nowhere to refuse
  `sub sp, #16`. Testing the limit in every block that moves sp would have
  been paid by every guest, and nearly none sets one. So whether a limit is
  set is a bit of the block's context: without it nothing is asked, with it
  each such instruction is the interpreter's. The bit is identity, not
  invalidation: a scheduler that sets PSPLIM at each switch would otherwise
  discard every translation at each.
- **The base register of a random case is an address, and addresses are the
  linker's.** 60 of 28,000 cases differed, every one a register that held
  a pointer into a buffer placed at one address in the board's image and at
  another in the emulator's. The first idea was to mask pointers, which is
  a filter that would hide a real difference in the same register. The images
  were linked alike instead.
- **A null result had two holes in it.** fuzz-armv8m-mpu agreed over 638,000
  instructions on its first long run. Two of eighteen mutants passed as well:
  a region's limit read as exclusive, and TT's answer for an address in two
  regions. Overlapping the regions on purpose found neither. Each needs
  three things at once -- the MPU on with a default map, or no code runs;
  privileged code; and the one address in 32 at a region's end -- and each
  was drawn by a different step. One step draws them together now, and both
  are found by eight or nine seeds of ten in 4,000 runs.
- **The harness's own memory is memory.** The same fuzzer's first
  disagreement was a load of its vector table: the reference said zeroes,
  having no copy of it. In ARMv7-M the harness's region wins over any the
  input makes, being the highest numbered; PMSAv8 has no such rank, and an
  address in two regions is refused. What had kept the harness safe was
  a rule of the architecture being replaced.
- **A guest that prints a latency differs between backends by design.**
  `nvic` and `dhrystone` compared unequal under the JIT on ARMv8-M, and so
  they do on ARMv7-M, where nobody had asked: the test there judges each run
  on its own verdict.
- **A table written from memory is wrong in the rows one is sure of.** The
  page on this core said that a load writing back its own base keeps the
  loaded value, and that `LDRD` of one register twice runs. The decoder's
  own comments, written with the answers in view, say the opposite of both.
  Read each row back from the code that passes the test.
- **The cause that explains it is still a guess.** ARMv8-M's interpreter was
  13% behind ARMv7-M's on the F746, and `nm` showed `t32_ldst`, every 32-bit
  load and store, in flash on one side only. Forced into the loop, it gave
  160.6 to 159.7. The board's PC profile said `step`: a test after every
  instruction for a retry only a refused one needs, on `&hw` and `&w1`,
  which had both living on the stack. Moved to the refused path it read
  178.8, since the compiler took the room as a reason to put all of
  `exec16` in flash. Forced in as well: 150.5, and 149.7 with `t32_dual`.
  Three builds of five would have been the wrong one to stop at.
- **A build row nobody rebuilt says nothing.** `host-jitdiff` had not linked
  since the 68000's single-step tool was written, and once it linked a unit
  test failed that the last round had written without this option in mind.
  Both were in `main`, under a matrix whose rows had been run by name that
  day. All of it is run before a merge.
- **A test's window is a window.** `host-sdl` failed one test of forty under
  load and passed it four times after. Its runs open real SDL windows, in
  whatever desktop the tests were started from -- 16 connections to its
  compositor in that test alone; closing one, or typing, is input. Whether that was it cannot be said: the matrix had thrown the
  output away. Tests get SDL's dummy drivers now, and failures are printed
  into the log.

## 2026-12-24: Helium, asked of an STM32N6

- **The part answers before the core does.** Before a single instruction
  could be compared, the N6 had to be kept from answering for itself. A read
  of an external memory nobody has set up never ends, and a software reset
  does not clear the bus it hangs; a stray access to a Secure alias is a
  SecureFault and not the bus error the test was for; DTCM nobody has
  written is an ECC error. The harness maps its own three ranges and leaves
  the rest unmapped, and its Secure half turns the alias's fault back into
  the one it stands for.
- **A harness must not run on what it tests.** Its copy loops had been
  compiled into DLS and LE, which mean something else while a case leaves
  LTPSIZE set. It is built for a core without them.
- **A control that reads zero as well proves nothing.** Two suites with no
  difference were taken for agreement until a deliberately wrong answer was
  put in, and that read zero too: the run had failed and the comparison was
  with the outputs of the last one. Delete the outputs first.
- **A table written from prose goes to an assembler before it goes to a
  board.** 198 rows were typed in from the manual's encoding diagrams.
  binutils refused or renamed a few of them, the sign bit of a lane's move
  among them, in a second; the board would have said "undefined" and left the
  reason to be found.
- **One bit wrong is a question of its own.** Random words that fit a row ask
  what the row does. Flipping each bit that tells the row from its neighbours
  asks whether the core looks at it, and six of them it does not.
- **A fault is put partway through.** A vector access that fails at its first
  lane says nothing of how many lanes are done together. Off the end of memory
  at each of its lanes in turn, it says two beats, and one where each beat has
  addresses of its own.
- **An even draw is not a fair one.** The translator's fuzzer picked evenly
  among 198 rows and found 26 of 44 faults put in on purpose: the loads, the
  stores and the writes to lr that a loop depends on are a few rows. Weighted,
  it found all but one. **And one build asked all 44**, each fault switched on
  by an environment variable, in parallel, where a build for each would
  have taken an evening.
- **A fault nothing finds may be in a line nothing reaches.** Three of the
  last four were in checks the decoder had already made. The lines went.
- **Which compiler is part of what a compiled test asks.** The same 39 loops:
  GCC 15 vectorises about fifteen, clang nearly all and with tail predication.
- **A comparison keyed by name keeps one line a name.** The system suite asks
  tables in a loop, each row printed under one name, and `run.py` read them
  into a dictionary: 127 of 362 lines had never been compared, on the M33
  either, whose fixture was a passing test. What gave it away was two
  counts printed side by side, "tests 235" and "362 lines". Print how many
  were compared and how many there were.
- **The time of an asynchronous error is not an answer.** One image had the
  BusFault of a frame's store taken before the SVC whose frame it was, another
  after. The first was written down as the core's rule, and the next change
  to the test broke it by moving the code. It is documented as open.
- **A barrier the elders did not need.** Straight after CCR.DIV_0_TRP was set,
  a divide by zero did not trap on the M55. It does on the M7 and the M33,
  where the test had been written without the barrier the manual asks for.
- **The profile said the decoder.** 198 rows looked through once for each word
  "and then remembered" is right about the instructions that are there, and
  wrong about a cache of 64 and about scalar floating point, which matches
  none and reads them all. It was 15% of the N6's time in the vector loops.
  Five bits of the word choose the rows now.
- **A short run is a run of the translator.** 39 loops at 4 rounds read 88
  host cycles an instruction, at 100 rounds 152: the first is mostly blocks
  being made, and the second showed what the vectors had hidden, that nine
  tenths of the time goes to scalar floating point, stepped. And the report
  had counted a vector operation done by a call as lowered.
- **The compiler's silence is not a promise.** The run loop of the three
  Cortex-M cores is one source, and `step` was in it, in ITCM, for the first
  two because GCC chose to. For the third GCC chose otherwise, and nobody had
  asked: 229 host cycles an instruction on the F746 where its elder has 150
  is what asked. Forced in, 163. Forced in for all three, ARMv8-M's went 536
  bytes past ITCM in a Release build, and in RelWithDebInfo, which is what is
  measured, it fitted. And the macro first written round it, `EMU_ENABLE_JIT`, does not
  exist: undefined is 0, and the rule would have held everywhere without a
  word. Grep for a macro's definition before testing it.

### 2026-12-25: a priority is part of what a block is for

- **A fetch permission has as many inputs as the rule that gives it.** A
  Cortex-M block's context had the mode and the privilege, because "which MPU
  permissions a fetch is checked against" depends on them. It depends on the
  priority too: with HFNMIENA clear the MPU says nothing in a HardFault's
  handler, an NMI's, or under FAULTMASK. So a function called there was
  translated, rightly, and then found by SVCall's handler, whose mode and
  privilege are the same and which the MPU refuses it. Reading the predicate
  the fetch goes through, term by term, against the key would have shown it
  the day the key was written; what showed it was writing the Security
  Extension's, where the priority has a state. On all three Cortex-M
  frontends, since the first.
- **The test failed at first for the wrong reason and then passed for one.**
  With NMI left out of the new bit the guest still passed: SVCall had already
  been refused the address, the JIT remembers a pc it cannot translate, and
  the NMI ran it interpreted. The allowed caller goes first now, and the MPU
  is written before each group, which forgets the refusals.
- **A register write that changes the key ends the block.** A store turning the
  MPU on inside the HardFault handler left the block, and those it jumped to,
  under the context from before, and the next translation was filed under it
  (`armv7m_scs_wrote`). And the store that stops a block is made again by the
  interpreter, from an instruction read again -- which the store may just have
  made unreadable: it is read first (`mpu_ctrl` at the guest's end, one
  instruction late without).

### 2026-12-25: TrustZone, asked of an RP2350

- **Questions made for one core's extension were the best the others had
  had.** TrustZone's frames can be refused in more ways than one, and the suite
  asked what is in the registers when a return stops, in which order a frame is
  read, what a byte written to a system register does. Nothing in those
  questions needs TrustZone, so they were put to the M7, the M33 and the M55
  without it: 86 lines each, and the three frontends wrong on 44, 41 and 24.
  Then four more, on every core: MMFAR and BFAR are one register, which keeps
  its first address; a branch to nowhere with bit 0 clear is the fetch's fault
  before it is EPSR.T's; RETTOBASE is not what the manual's sentence reads like
  on the M7; and the M7 never executes from `0xE0000000` up, whatever a region
  says. The suites those cores passed had asked none of it.
- **An inference held for the registers it was made from.** The M33 keeps the
  other bytes of a system register when one is written: so did each of those
  asked first. The Security Extension's own were asked later, and zero them; so
  do the MPU's.
- **A reset written through a second view undid the first's.** `clean()`, which
  every test of the suite starts from, wrote FPCCR from the Secure side and
  then through the Non-secure alias. LSPEN is one bit for both, and the second
  write cleared it. Three tests named for the lazy save had never had one, on
  the part or here, and all 3,404 lines agreed. Mutants did not say so either:
  a line nothing runs is one survivor among a hundred that change nothing. The
  coverage of a run did, which lists those lines and no others.
- **The probe is part of the state a core is asked in.** DebugMonitor's active
  bit was refused to the Non-secure state, and its priority read as zero, which
  went into the M33's table as the core's. It is the Secure state's because the
  probe had set DEMCR.SDME. And ICSR said an interrupt was pending in every
  answer of the M7: number 81, the FPU's own, which the harness's arithmetic
  had raised.
- **The moment of an imprecise error can be pinned.** It had moved with the
  linker's placing of the test and been written down as unanswerable. Aligned to
  32 bytes, the test's code gives one answer in every image. That makes a
  comparison possible; it does not make the answer the core's rule.
- **Sixty mutants in one build.** Each fault behind one environment variable
  read at start, one binary, many processes at a time. It is what made it cheap
  to widen the input and ask all of them again.
- **A reference has rules nobody asked it about.** `fuzz-armv81m-mpu` had run
  clean when its reference was found to call a refused store to the
  core's own registers late, as a store to memory is. The M55 says at once, and
  so did the frontend; the input had never aimed one there. A change of an
  unrelated rule in the frontend made the two disagree, and the reference was
  the side that was wrong.
- **A comment said that a Secure handler finds r0 to r3 cleared; the code and
  the M33 have it that it does not.** The function under it was right, having
  been corrected by an answer; the sentence at the top of the file was from the
  manual's first reading.
- **A test compiled only with another frontend's option has not run.** The
  agreement of the decoder and the interpreter over all encodings was extended
  to this core by adding a row to `test_armv7m.c`, which a build of
  TrustZone alone does not compile, and which the build with every frontend had
  not been asked since. 201 encodings differed the first time: BXNS, BLXNS, TTA
  and TTAT, which the translator leaves to the interpreter and says so now.
- **A script's variable is every function's.** The speed of the three elder
  cores before and after was to be twelve runs; the function that made one set
  `j`, the loop's own variable, and half of the interpreted rows would have been
  the JIT's under an interpreter's name. What showed it was a directory called
  `new-ARMV7M-ON`. `local` first.
- **A result to test is paid for by those who can never get another.** Under
  TrustZone a return can be refused before the POP that makes it has happened,
  so the function that writes a loaded pc was made to answer. On a core without
  it the answer is a constant -- but the function was kept out of line, being
  rare, and its caller tested the answer and kept a base register to put back.
  ARMv8-M's interpreter was 6.2% slower on the F746. The first explanation was
  wrong: GCC had moved `t32_dp_register` to flash between the two builds, a
  whole class of instructions, and forcing it back in changed nothing (159.3,
  159.7); nor did moving the loop by 8, 16 and 32 bytes, by 0.02. Building the
  commits between named the first, and its diff the function. With the test in a
  forced inline that is constant elsewhere, 153.6.
- **A function GCC inlined for one core it may call for the next: again.** The
  interpreter's `step`, forced into the loop for ARMv8.1-M before this, was
  out of it for this core, 229.9 cycles for 170.1. The macro named the one core
  it had been seen on.
- **Copies of the tree in `/tmp` are copies in memory.** Fourteen of them, 356 MB
  each, on a machine with little left, and three firmware builds took forty
  minutes where they take two. `free -g` and the load average are read before
  parallel builds, and a copy leaves `docs/` behind.

### 2026-12-25: TrustZone, asked of an STM32N6

- **A set of questions that finds nothing is vouched for by faults.** 1,511
  lines about what ARMv8.1-M adds agreed with the Cortex-M55 at the first run.
  27 faults, each a line of the new code broken, one build and a variable to
  choose: 25 found. One of the two left was the test's. An unprivileged caller
  comes in by a gate, SG reads the word on top of the Secure stack with that
  caller's privilege, and the suite's MPU refused the unprivileged caller the
  gate itself, so the case ended a step before what it was named for, with the
  same exception number in both answers. The gate has a region of its own now.
- **A fix made in one register write and not in its twin.** A store to
  FPCCR changes whether a vector instruction finds its context made, which is
  in the key of a block; the plain core's write stops the block
  (`smc_stop`), and TrustZone's registers, which are banked and written in a
  file of their own, did not. The
  fuzzer found it in its first minute, and not from a seed written for the new
  core: from one that its elder had been given for the same reason.
- **What an elder answered is asked again of the younger behind a gate.** The
  M55's 16,900 stored answers were taken in the Non-secure state. A small
  Secure half that opens everything and leaves (`--behind-gate`) lets the
  frontend with TrustZone be asked them all, with no board. It found nothing
  in the frontend and two things in the gate: its stack was at an address the
  other boards have RAM at, and it had made two of the sixteen words of
  interrupts Non-secure, so three questions about line 100 and up were
  answered by a different exception.
- **299 differences were a program from the day before.** The comparison was
  given an emulator built before the core learned what the suite now asks.
  `run.py` takes a path, and says nothing of its age: rebuild it by name first.
- **A guest's expectation can be one core's.** `armv8m-tzone` compiled for the
  M55 failed one line of eight, 200 times: ICSR tells a Non-secure reader the
  number of the Secure interrupt that is pending on the M33, and 1 on the M55.
  The suite had asked it of both and the frontend had it right; the guest had
  been written from the first answer.
- **`#ifdef __ARM_ARCH_8_1M_MAIN__` is false for every core.** GCC 15 defines
  `__ARM_ARCH_8M_MAIN__` for a Cortex-M55 and tells the two apart by nothing
  but its extensions (`__ARM_FEATURE_MVE`). The build was clean and the test
  failed as before. `gcc -dM -E -x c /dev/null` for both, and `diff`.
- **libFuzzer's `-fork` crashed in its own merge** (`RunOneMergeJob`), which
  reads like a finding. As many processes as cores, each with its own seed, do
  the same work and fail on their own.

### 2026-12-25: the 68881

- **A table folded into a rule is held to the whole table.** The manual's
  table 8-2 has 38 operations by six kinds of operand. Taken as a time from
  register to register plus one number for the operand's format, it fits in
  72 bytes, and the unit test had three of its entries: one from a register,
  one packed, one of a store. All three were right, and of the five columns
  from memory the packed one alone was: the four others want 27, 19, 25 and
  23 periods for an operation of one operand and two more for one of two, and
  the rule had the mean, 28, 20, 26 and 24, one period out in all 152
  entries. A script read the table out of the manual's text and compared it;
  the 38 rows are in the test now (`test_periods`).
- **Dialogues written by hand test the dialogues their author thought of.**
  The coprocessor is a peripheral on a 68000: a program writes a command
  word, reads what is wanted, gives it. The unit test had a page of such
  exchanges, each answer from the manual, and passed; of 538 mutants of the
  file, 168 lived -- the third long word of an operand, FMOVEM of all eight,
  a register read by the byte, an exception met by a store. The check of the
  arithmetic had 590,000 cases that never came near the registers. Its tool
  plays the 68000's program as well now, on a bus of 16 bits and of 32 in
  turn, and complains where the two ways differ: one loop, and with the
  widths and the violations added to the unit test 70 of 550 were left.
  Eight of the 70 were holes: an FMOVEM of an empty list read before its
  response, a FRESTORE in the middle of a dialogue, a frame put back through
  the registers whose operand nobody compared, FPIAR written a byte at a
  time. Of the 62 left now 26 are times of encodings the manual gives none
  for, and 36 lines that change nothing. Nothing was wrong in the code;
  nobody had known.
- **A figure read off a listing that was cut is a wrong figure**: this entry,
  CLAUDE.md and the 68881's page said for one commit (b6c0822) that 28
  mutants were left, "all but one of them times". The run's own last line
  said 70, and had been printed by then. Quote a tool's total, not a count
  of the lines that were on the screen.
- **A tool that did not start printed nothing, and the script said how long it
  took.** `taskset: Permission denied`, three files in 0 s each: the summary
  line was `tail -n 1` of the log, whatever it was. A run of 0 s has not run.
- **An expected value was typed from the shape of a number again**: the double
  of sin 2 + 0.1 in the Atari's test program, written before it was worked
  out. Caught by reading it, before the program ran; it had been one of six,
  and the other five were right.

### 2026-12-25: the 68020 and the 68030

- **What an instruction had already done is in the frame, or is done twice.**
  A 68030 that meets a page fault keeps its inner state in the stack frame
  and goes on. The emulator runs the instruction again, so it has to say in
  that frame what must not be done again. Three things were missing, each
  right in every test of one fault. `ADD.L D0,(A0)` over two pages, the
  second read-only: the write's first half was made, the second faulted, and
  the instruction run again read its operand with half the sum in it. The
  reads an instruction was given are in the frame now. A handler may make
  the refused half of an access itself and clear DF: that was taken for the
  whole access. And FMOVEM started over where MOVEM went on.
- **A storm finds what no single fault does.** The model's cases had passed
  with a flat memory. `later.py --storm` runs the same 160,000 cases a seed
  while every page comes and goes, the handler answering from nothing but
  the frame, and wants the same registers and memory at the end. It found
  those three and a fourth: three bytes at a page's end read as four. It
  needs no new expectation, only the ones there were.
- **And a handler that repairs everything cannot see what should not have
  happened.** The storm's makes the page valid whatever the frame says, so a
  write reported as a read, a fault nothing asked for, or a function code
  one out ended with the right memory. Of 607 mutants of the file, 153
  lived through it and the unit test together. What was missing was plain:
  each word of a fault's frame asserted, a device that refuses, ports of 8
  and 16 bits, the translation cache's entry 0, `PMOVE` to TC followed by an
  access in the same run. 72 are left, each read: initial values never
  used, bounds a slot past the end, a frame's fields that nothing defines.
- **What fits a host does not say where it goes on a board.** The later
  parts' loop asked for the F746's ITCM as the 68000's does, and is 38 KB
  with what it has inlined, for 16. Found by linking it, the day it was
  finished and not the day someone wanted it (`f746-m68020`).

### 2026-12-25: the Atari TT

- **An access the processor makes for itself has its own function code.** The
  TT's first 2 KB and its chips are for the supervisor, by the function code
  of the bus cycle, and that was the program's here. A 68030's table search
  is made as the supervisor whatever program it is for, and TOS 3's tables
  are in those 2 KB. No test of the processor could see it, the machine
  being the only one who refuses (`bus_fc`).
- **A chip's select is in the machine's map, not in its list of registers.**
  The SCU answers to `8E1F` and has eight registers, the picture from `8200`
  to `8263`. Both were found by asking every address of the page against the
  map of the manual's fifth section, and not by any ROM.
- **An expectation written for one machine's frame is about that machine.**
  The test program's "60 frames in a second" and the time it gave the
  Microwire's mask to come round were the ST's. A mono TT has 71.6 frames,
  and a 32 MHz 68030 reads the mask before it has moved.
- **A table of constants is asserted cell by cell.** 242 mutants of the six
  files lived the first time, 107 of them in the picture's. The frames'
  lengths were asserted, and every mode's pixels against a model; and 17
  mutants moved the picture by one line or one period in its frame and
  passed, because nobody had asked where it was. No document has the numbers
  either: they are a choice, and a choice is a thing to write down and hold
  (`k_mode`; the table in ataritt.md).
- **The same range written in three places survives every mutant of each.**
  A read, a write and the word's other half each asked whether the address
  was the clock's. Written once (`odd_chip`), the test noticed. Three more
  lines went the same way: a loop that cleared what a `memset` had, an event
  asked for twice.
- **A small array filled on the stack met GCC 16**: it writes the bytes of
  `{1, 2, 3, 4, 5}` with a long word at an odd address, on a 68000, where it
  is an address error. The program's arrays are `static`; the compiler was
  told `-m68000`.
- **A script shared by two machines is run for both.** `boot-emutos.py` learnt
  to make the TT's hard disk and wrote it for the ST too, into the folder
  one test makes read-only on purpose. The filter the ST's tests were run
  with did not have that one; the whole suite did.

### 2026-12-25: the Atari Falcon

- **A ROM's own tables are the oracle nobody has to trust.** Atari's drafts
  give the VIDEL no clocks, and describe a chip that was not made. TOS 4.04
  has the registers of 98 modes, and the documentation of VsetMode and
  VgetSize says what each number looks like. From the two: how many clocks a
  count is, the 64 clocks and 16 pixels before the first pixel, which bit is
  which crystal. And they are the test: the registers from the ROM, the
  expectation from the mode's number, every pixel of every mode
  (`falcon_modes.h`).
- **Two readings by one author agree on the author's mistakes.** The DSP's C
  and its Python model agreed over 1.2 million cases that a modulo of an
  address outside its buffer, moved by nought, comes back into it. The
  manual works that example out, with numbers. A second model finds slips --
  it found DO's push before its count, and the reserved forms -- and a
  manual's worked examples find misreadings: run both.
- **A printed table read by a machine is checked with the formula that made
  it.** The DSP's two ROMs are in the data sheet, whose scan's text gives
  443 rows of the 512: 144 with a letter for a digit and 42 with a wrong
  digit or a wrong address. The ROMs are a sine and two companding laws, and
  are made by them (`table_word`), with rows of the paper in the test.
- **A chip's boot ROM is a program with a listing.** The shortcut that loads
  the DSP from its host port was timed by running the listing's words on the
  same DSP, and left the same registers behind once that was compared.
- **A program that goes through the system's own calls asks what the
  registers' tests do not.** Every unit test of the matrix passed with a DSP
  that echoed a word, and not a pair, late: left for right. The program
  plays a ramp through Devconnect and looks at what comes back.
- **Compare with the sibling that is right.** A sound shorter than the
  Falcon's FIFO was fetched whole at once and its frame's end came before
  its interrupt line had ever gone up. The STE's code raises it first, with
  a comment that says why, and had been copied without either.
- **What a channel keeps shows only when it is stopped and started again.**
  Half of a mono pair, "a frame has begun", a word on its way by a clock that
  is no longer its own: three defects, none of which a sound that is played
  once can have.
- **A port answers over its whole select.** EmuTOS moves IDE's words by long
  words, so half of them go to `F00002`, which the register list does not
  have.
- **A clock that has two readers has a unit.** The blitter told its time in
  the processor's periods, which were the bus's on an ST. On a Falcon they
  are not.
- **A shortcut that only saves time is held by a time.** Every mutant of the
  DSP's skipped waiting loops passed, the loop being right without it, until
  the test asked how long sixteen emulated seconds take.
- **A test that waits for what may never come has to fail, not hang** -- and a
  tool that kills a slow run has to know slow from hung. `mutate-file.py`
  counted 20 seconds as "noticed"; the picture's test takes 7 alone and 24
  beside others, so a busy machine could have reported every mutant dead.
  It has five times what the unbroken file takes there and then, and what
  runs out of it is counted apart ("late").
- **A survivor of a random test may be a thin sample.** The DSP's mutants ran
  against 2,000 cases of its second model, and 89 lived; LSL had been drawn
  three times. With 60,000 cases 14 of the 89 died, without a line of test
  written. Before calling a survivor a hole or a line that does nothing, ask
  how often what it breaks was drawn.
- **A write that brings everything up to date hides what a read alone would
  show.** Every question about the sound's position came after a write, and
  each write runs the matrix up to now, so a position that a read did not
  bring up to date was never seen. The test that found it reads, and nothing
  else, for 20 ms.
- **What starts by itself is late by as long as nobody looks.** A DSP that
  opens its serial port was noticed when something else happened: at once with
  a sound playing, after up to 10 ms without. The tests all had a sound
  playing. The DSP's run comes back at that write now, and the test measures
  the first word's moment with everything else still.
- **The last of a thing and the first are two cases each.** A frame of nothing
  that is given an end while it is asked for, one pair alone, a slot that is
  loaded because of what the last one delivered: the sound played right for
  as long as there was more of it than fits the FIFO.
- **A figure put together from pieces of logs is a figure nobody measured.**
  The Falcon's mutants were added up from runs over parts of files, some of
  them before the last change. The page says what one run over each file as it
  is printed.
- **A script is a module to its neighbours.** A scratch file named `dis.py`
  was imported by Python's own `inspect` from the script beside it, and ran:
  it edits sources. Its assertion stopped it. Scripts that change things do
  not have a standard module's name, and do so under `__main__`.
- **What passes alone and fails in company has an inheritance.** The ST, the
  TT and the Falcon are one `st_t`, and `aliased`, which says that an ST's
  memory register folds its RAM, was cleared by the ST's own path and by no
  other. The Falcon's blitter then read zeros, in the whole run of the unit
  tests and not in its own. A user starts one machine a process, so nobody
  could have met it; the fixture leaves the field set now, as an ST can. In
  the same run `test_devices_fit_their_share` failed for a frontend that its
  table did not name, which is what that table is for.

### 2026-12-26: the Commodore Amiga

- **A machine that is one static struct remembers the one before.** Three
  times: a picture half drawn (`shown`), the capacitor of the sound's filter,
  and where the last system had put its memory board, with which the next
  machine refused to start ("the bus has no room for an Amiga"). Each was one
  more line that cleared one more field, until the test asked the whole
  question: start each model after each other one, used, and compare the
  struct a byte at a time with one started first (`test_again`). Booting
  clears the lot now and says again what the machine is, and there is no
  field to forget.
- **A processor that may only have even slots can wait for ever.** The manual
  gives the 68000 the even ones, and the Copper has any even one it asks for:
  a list of random words that never waits had the emulator in a loop no
  budget ends. The A500's logic, whose equations are printed, looks at one
  line and at nothing else, so a processor that has missed its slot has the
  first that nobody has. Found by a test that filled every register with
  noise, to dirty a machine for something else.
- **An expectation from the manual's figures finds what two models share.**
  Every line of an NTSC picture was 227 slots, here and in the test's own
  table. The test of the pace asked for the frame's time as the manual has it
  in microseconds, and that was 0.2% off: every other line has 228.
- **A driver that works asks only what it asks.** The 3000's Kickstarts, 2.04
  and 3.2, read and wrote its disk through a WD33C93A that gave a combined command's status in place of the
  last byte, and that read its own number from a register which by then held
  something else. The chip's own test, from its data sheet, found both.
- **A lazily run master of the bus stays close to the one it runs beside.** The
  chips are brought up to now when they are asked something. A blitter that is
  behind reads memory that the processor has written since, so what the
  processor may write unseen is bounded by the next event, and the events have
  to be on a cycle that the processor can stop at.
- **A clock moved inside translated code is lost if the block has it in a
  register.** The wait that a device adds is put in the state, and the block
  wrote its own count over it at its end.
- **What is brought up to now when it is asked is the same whatever the
  stride.** The way to ask it: noise in every register and a Copper's list of
  random writes, the whole struct compared after going on by a slot at a time
  and by up to 300. The Copper cleared requests in INTREQ that a voice or a CIA
  had not made yet, being where the last line had left it: the request then
  came after the write that answered it. And beside it, no request may come
  before the moment the processor was told to stop at: a voice's was up to a
  line late, for the word that Agnus was still to bring (`test_strides`).
- **What is due in the slot the bus is in already is still due.** An access that
  waited for the bus had taken the chips past an event, which "run up to
  there" then found nothing to do for.
- **Every other frame of an interlaced picture is always the same field.** The
  runner draws one frame in so many; with an even number the other field was
  never seen. The one before the one shown is drawn too.
- **A checker that allows more than the rule holds nothing.** The disks' cells
  were asked for no more than four noughts in a row where the recording has
  three at most, and one clock in the wrong place passed.
- **A test's own waiting is what a mutation run costs.** One loop waited up to
  4,000,000 turns for a chip that answers in a few; the test took 20 s, and
  each mutant as long or five times that. With 40,000 it takes 0.4 s. Bound a
  wait by what it waits for.
- **Writing the page is a test.** How is the left Amiga key typed? It could not
  be: the window knew no Windows key. And a directory of disks was one of
  Atari's alone. Both work in every test there is, which hands the machine its
  keys and its disk by another way in.
- **A real game finds what tests by the machine's author do not.** Five of
  them, on the 500. *Xenon 2* stopped at once: its protection writes to the
  ROM, which here was a bus error, and no test had written there. Then it
  loaded itself over the vectors: the address comes out of an instruction it
  overwrites just ahead of itself, and a 68000 runs what it had fetched. The
  test of such stores existed (`test_writes_ahead`), had counted what the
  emulator did, and called it right: 8 turns where a 68000 makes 6. The answer
  had been in the building since 2026-12-24: SingleStepTests' cases end with
  the two words in the queue, and the page said they were "left out of it".
  **A column left out of a comparison is a question with an answer nobody has
  read**; aimed at (`held`), it settled every kind of store.
- **A click that does nothing is a pointer that is not there.** Two games of one
  maker ignored the button in their menus while the pointer followed the
  mouse, which looks like a defect of the port. A breakpoint on who reads the
  button, then the game's own code, showed it read, noted, and dropped: the
  arrow's tip was two lines above the box. And TOS 4.04 that "would not start
  a program" had been given a desktop file with a short line. Read what the
  program compares before touching the device.
- **A slowdown of a commit that changes nothing executed is the link's**: 3.5%
  on the RP2350, found by building sixteen commits. A uniform pad did not move
  it, which had cleared "the layout" too early: what matters behind a cache is
  which functions share a set, and a pad moves them all together
  ([rp2350](rp2350/README.md#the-flash-is-what-matters)).
- **A test that brings the device up to now before it touches it cannot see that
  the device does not.** The 8520's model ran the chip at the end of each pass
  of time, and the write that no longer did so itself passed 160,000 steps: a
  program writes long after anybody looked. One pass in three leaves the chip
  late now (`pass`, `test_mos8520.c`).
- **The prediction again.** Whether a voice's word will interrupt
  (`amiga_audio_turns`) was held by its effect and let five of five mutants
  live; asked at each word of the model it lets none. So was the 8520's timer B
  counting an A that comes round once, "never" in place of its moment
  (`test_told`).
- **207 mutants of 309 left were the wrong test's**: the clocks have a test of
  their own, and the run named the default. 23 with it. A listing that long is
  the instrument until the test named in it is read.

## The 68040 (2026-12-26)

- **The software a part was made with is the best reader of what it says.** A
  68040 hands a sine or a denormalized operand to a handler in a frame whose
  fields its manual draws by halves. Motorola's package for that reads the
  frame, changes it and gives it back, so it was made the guest: assembled from
  NetBSD's copy, 376,000 cases, each answer against the 68881's exact ones. It
  found what two readings of the manual, by one author, had agreed on: which
  frame is the short one (the package grows it itself), the condition codes a
  refused result leaves, a signalling NaN stored quiet; and in the 68881, four
  constants of its ROM, which Motorola's own tables have by rounding mode, and
  an FMOVECR that overflowed. The licence is in each file; it is fetched and
  never in the tree.
- **A new neighbour changes the draw, and old defects come up.** The checker
  chooses among the instructions there are. With the 68040's added, the same
  seed gave other cases: MOVEM whose displacement was on an absent page was gone
  on from where it had never begun, and LINK, pushing over its own displacement,
  read it again. Both were the 68020's and 68030's, 960,000 cases old. Change
  the seed on purpose, now and then.
- **What is pushed is popped with the same table.** Format 9 is 20 bytes; it was
  pushed as 8 and RTE took 20. Every test of the exception looked at the frame,
  every test of RTE built its own.
- **A table nobody asks is wrong.** The 68040's times were a rule with
  exceptions, and three spot checks passed. All 165 rows of the manual's tables
  typed into the test: a dozen forms wrong (bit fields on a register, TAS, LEA
  with a displacement, MOVE16, CAS).
- **Mutants say which questions are missing, not that there are defects.** 693
  of the floating-point unit, 48 left: the least and the greatest denormalized
  operand, the sticky bit alone, an exponent of exactly 4000H, the low half of a
  frame's first word, the package's own inexactness on FCMP. 25 of them were
  such; asked, the unit had every one right, and what failed was one
  expectation. The 23 that are left change nothing.
- **Two clocks that push each other: ask which is ahead.** A CIA's timer read 0
  round 1,500 turns of a loop on the 68040, and 606 on the 68030. The access to
  a register moves the Amiga's bus on by a slot at least; the processor was
  charged only what was over two slots, since a 68000's instruction has its four
  periods in it already. A 25 MHz one has done with the instruction in one to
  six of the fourteen. Each write put the chips further ahead, by 24,000 slots
  in the ROM's test, and "now" is the later of the two: their time stood still
  until the processor had caught up. The 1200, 3000 and 4000 had it since they
  were made, and Kickstart, EmuTOS and the test ROM ran on it. The test writes
  to the chips as fast as the processor can, and asks nothing but which is where
  (`test_no_faster`).
- **"A collision costs a translation, not a wrong answer" is two claims.** The
  68000's marks of translated code on a board are for 256 KB of 16 MB, and the
  comment over them said what a store that hits for another address costs. It
  did not say what it takes away: the page's marks are cleared once its blocks
  are gone, and the blocks that went were the store's address's alone. The
  other's stayed, unmarked, and the next store over them changed nothing. No
  board here has two pieces of RAM that far apart and nothing failed; it was
  read while moving the marks to physical addresses for the 68040, and the test
  takes ten turns of two routines (`test_same_mark_twice`, 50 for 60).

## The 68020, the 68030 and the 68040, translated (2026-12-27)

- **What a block gives back is right, slow, and heard of by nobody.** Every
  instruction can be handed to the interpreter from inside a block, so a
  translator that hands back everything passes every case of the model, the
  storms of page faults and the fuzzer. Of 731 mutants of `m68020_ir.c` and `m68020_ir_fp.c`
  355 lived, most of them that: a condition the wrong way round, and the bit
  field was the interpreter's. `m68020_ordinary.h` names 385 instructions that a
  program is made of, held to the assembler, and `test_m68020_ir` asks of each,
  on each part, that a block ran it, that nothing was handed back, and that the
  second time no access was a call. The arithmetic's short way the same: 120 of
  705, all but a few a number refused that need not be. The test has both what
  the short way must say when it says yes -- the long way's result, to the byte
  of the unit -- and a list of what it may refuse. 32 left, which change nothing.
- **A table that is filled by a tool is empty when the tool fails.** The first
  run of that list said `0 failures`: the assembler had refused two lines, so
  no words were written, and `ORI.B #0,D0` was translated a thousand times
  without a fault. The test counts each one's words now.
- **A read made the short way still has to be said to have been made.** The
  frame of a refused write holds what the instruction's reads were given, for
  the second time round. The interpreter's quick path to RAM left the note out,
  and a bit field that ran over the end of memory was changed twice. Found by the fuzzer, in its first
  hour (`read-before-a-refused-write`).
- **Asking for a page is something a page can tell.** A floating-point store
  asked for its page, then found that it had to report and store nothing. The
  page was marked used and modified for a write that never was, in translated
  code alone. What is asked is asked once there is something to put there
  (`fp-store-that-reports-touched-its-page`).
- **Memory that a device model answers for is memory to a block that knows.**
  On a TT and a Falcon the first 2 KB are the supervisor's, a device on the bus
  that asks who is there. The 68000's translator had been told of it for the ST
  and the later parts' machines had not told theirs: 11.6 M of 40 M instructions
  of TOS left translated code for a variable at `$4BA`. Every picture was right.
- **Clearing a core restarts its count of what is stale.** The unit tests' bench
  clears the whole processor before a case. The generation went back to 0 with
  it, equal to one a block of the case before had been made under, and that
  block ran. A test that puts a state back keeps the generation
  (`as_it_was`, `m68k_bench.h`).
- **Decode before the call, not in it.** Floating point stepped by the
  interpreter from a block ran at 10 M instructions a second, against 13
  interpreted with no block at all: the entry and the decoding cost more than
  the addition. Decoded at translation, with the operand found by the block, 23;
  with a short way for ordinary numbers, 39 to 46.
- **Two roundings of a last bit.** Of what a sum shifts out only whether it was
  anything matters, so it is kept as a bit; that bit added in the wrong place is
  one unit in the last place of the other operand, and a tie is no longer one.
  Random numbers do not do this: a power of two less half a unit of itself does,
  65 places apart, every mantissa of all ones or a single one (`test_quick_sums`).
  And a result is told to be too small before it is rounded and not after.
- **Machines that are not made alike are asked about one by one.** The TT and the
  Falcon went to the interpreter by a line of their own each, `m68020_run_until`,
  while the ST and the Amigas asked which backend there was. One function answers
  for all four now (`m68k_ops_until`).
- **A control register at 0 is one of its values.** The ordinary instructions
  ran by both backends with FPCR 0, and agreed. Every command of the unit's with
  any FPCR did not: translated code noted where an instruction was (FPIAR) when
  only the branch on unordered was enabled, the interpreter and the
  coprocessor's dialogue only for the arithmetic's exceptions. Three places had
  the mask written out, one of them otherwise; it has a name now
  (`M68K_FPEXC_ARITHMETIC`).
- **Random words behind an instruction hide what two of them have to be
  together.** CHK of a bound, a divide that just overflows, a list with the
  base in it, a field whose last byte is over the page: written down as
  relations, with pages that come and go and a deadline in the middle of a
  block, they took the 176 mutants that every operation word with random
  words behind it had left to 101.
- **`memcmp` of a structure compares what nobody wrote.** A register of the
  68881's is ten bytes in sixteen. Two tests passed in every Release build and
  failed in the Debug one that the mutants are made in: the other six were the
  stack's. Which is also how `mutate-file.py` refuses to begin ("the unbroken
  file fails"), and a pass over 176 mutants had asked nothing.
- **A test of staleness may have been made fresh by something else.** A store of
  the unit's over the instruction behind it is a call, and the block has to stop
  there. The test passed with the check for it taken out: the program's first
  block in RAM empties the table, so the second block was made after the store
  and was right. It runs both until nothing more is translated now, and only then
  writes (`test_store_ahead`; the mutant fails six checks).
- **A block that is left at every turn costs more than the turn.** Four games on
  an Amiga 1200, 5,000 pictures each, `--jit` against interpreted: one took 22.4
  seconds for 18.9, another 26.3 for 23.8. Every picture, period and
  count was right. 44.6 M of 143 M instructions of one were an access to a chip that
  ended its block: three instructions that wait for the blitter, translated, and
  the way out and in again was the cost. The interpreter goes on with such a loop
  for twice as many instructions each time it comes back (`to_a_device`).
- **What says "a few instructions ago" has to be a count that is kept.** That
  shortcut knew a waiting loop by `retired`, which inside a chain of blocks is
  what it was at the chain's start; so a loop of 300 instructions that touches a
  chip once a turn was taken for one now and then. The pictures were right and
  the games faster. The test that asks how many instructions the interpreter was
  given said 210 where 163 were due (`test_waiting`). The clock is exact there,
  and is what it goes by.
- **The cause that fits is a hypothesis too, and the knob is what tells.** With
  that shortcut a Falcon's start was 9% slower, and the wrong count explained it
  so well that it was put right first: 12.5 seconds after, 12.7 before, 11.6
  without the shortcut. How long a turn may be was the answer: its loop is
  between 12 and 20 periods, and dearer interpreted than left at each turn; the
  games' are shorter. At 16 the Falcon loses nothing and the games keep what
  they had gained.
- **What is written down at the end of a run is what is there at the end.**
  `--fb-dump` kept where the last picture's pixels were, and a TT clears them for
  its next one: a dump at any multiple of eight pictures was black, and a TOS
  3.06 that was at its desktop looked dead, interpreted and translated alike. The
  runner copies a picture when it is shown now (`high-resolution.py`). Beside it,
  one picture in eight being shown under `--warp`, an interlaced one always had
  the same field, and every other line black: it is one in seven.
- **An estimate that only has to be large enough is asked whether it is.** A
  block leaves room before a deadline for the longest an instruction may take
  that the interpreter runs (`m68020_ir_most`). Seven of its mutants made that
  too short and lived, FMOVEM taken for another command among them: ten
  instructions had been run against each deadline, and in no one of them did it
  matter. Every instruction that the sweep makes is held to its estimate now
  (`in_its_time`), and none was over it. What is left makes it longer.
- **A program for the part that no one here wrote finds what a whole suite was
  written round.** Linux on an Amiga 4000 was three things in a day. A RESET
  that puts the ROM back at address 0 leaves the word behind it in the
  processor, and every way to start an Amiga again is that instruction and a
  jump; from the chip memory all four processors ran the ROM's bytes for the
  jump. The Kickstarts do it from the ROM, where it cannot be seen. It was the
  kernel's stand-in, written to ask the loader, that looped (`m68k_keep_next`,
  `test_reset_from_chip`).
- **A flush at every change of the tables is a translator slower than the
  interpreter.** Each PFLUSH of a 68040 discarded every block, which was right
  and passed everything: 640,000 cases with every page coming and going, the
  fuzzer, and a Kickstart that sets its tables once. Linux makes 5,993 of them on
  its way to the end of a few programs, and took 19.7 seconds translated against
  8.6 interpreted, 628,412 blocks made for 58,508. A block is for the root it was
  made under now, and a change has the pages that blocks came from looked at: 9
  of the 5,993 had moved one. 6.6 seconds. What says that memory may be elsewhere
  is not what says that code is, and the difference can be asked
  (`m68k_code_tables`, `m68040_still`, `test_two_users`).
- **A test of a stale thing needs the thing to be right first.** The case for a
  root written with the last user's pages still in the cache passed with the
  check for it taken out: the block it would have run had been made for a page
  that had moved since, so it was discarded for another reason. It runs each
  user's program again, and only then changes the root.
- **A count expected from the code alone is one short.** Three discards were
  due and four came: the first block after a reset is made for a new bus as well
  as for new RAM. The counter was right; it is read from the second block on.
- **A stricter core is an audit of what the others forgave.** The first guest on
  the Cortex-M0+ frontend that was compiled C stopped after eight instructions,
  a HardFault in its own start-up: `.data`'s copy in flash began where `.text`
  happened to end, at a halfword, and `start.S` copies by words. ARMv7-M and
  ARMv8-M do that access, slower, and nobody had seen it.
  `guest.ld` aligns the end of `.text` now. The same core found nothing wrong in
  the decoder or the interpreter, which three boards had been through.
- **A count of runs is not a count of questions.** `fuzz-armv6m-mpu` agreed with
  its reference over 454,084 instructions, and then every line of the MPU's
  check was broken in turn and the fuzzer asked to notice, 12,000 runs each from
  an empty corpus: 27 of 86 lived, among them one that made every region twice
  its size. libFuzzer begins with inputs of a few bytes: 12,000 are 18,000 steps
  and, with a step added that aims at a region's end, 16 to 37 refused data
  accesses. 500 files of 700 random bytes, a corpus that costs nothing to make,
  are 32,000 steps with 854 and take five seconds; 17 lived, and each is a line
  of another core's, an address with no memory behind it, or the priority's,
  which other tests hold. Print what the run did beside how often it ran. And of
  the instructions fetched in the first long run, 59% ended in a HardFault that
  was not the MPU's: an access that is not aligned faults first on that core.
- **Two sizes and one set of counters: the limit is somewhere else.** ARMv6-M's
  CoreMark on the F746 compacted its code buffer 44 times at 96 KB, 18 at 112 and
  18 at 128, with 729 translations both times and 84 KB in use. That is what a
  buffer looks like that is not what is full: the block table was, at 256
  entries, because sixteen-bit code has shorter blocks. The page on tuning had
  said "the block table is not the limit on the board", which had been measured,
  on three other frontends. With 512 it is 9.33 host cycles an instruction for
  11.99 -- and PowerPC 5.6% slower, so the default is that frontend's alone
  (`EMU_JIT_BLOCKS`).
- **A register left out as a detail was the answer to who is interrupted.**
  FEINT had a pending bit for the TPTM and none of FEINC's three registers, under
  a comment that they "would be modelling the manual rather than the part". The
  ECM needs FEINT too, and its section led to FEINC's: `FEINTMSK` is 7 out of
  reset, so nothing raises FEINT until a program says so, and `FEINTF` is a
  level, which a handler clears or is entered again. The TPTM's test had passed
  for months on a guest that did neither and could not have run on the part. The
  same section corrected the list of what was wanted: an error reaches FEINT, not
  FENMI, although the ECM's own pages call the signal `INTECMNMI`.
- **A table in a manual is a test before it is code.** The ECM's table 56.11 is
  320 rows of eight functions. The device has it as one mask and ten exceptions;
  the test has it as 320 bytes that a script read from the manual's text, and asks
  each error for each function three times. The first run disagreed on 27, all of
  them the test's: a note under the table that four errors have one of the three
  triggers only. Written by hand from the same reading, both would have been
  wrong alike.
- **A test calls the hook that the platform calls.** The contract has two for
  the time, `set_time` and `advance_time`, and a platform uses one. The LTSC had
  been wired to the second alone, and DOOM waited for it through two billion
  instructions; it was given both, with a comment that told the story. The TPTM
  came after that comment and was wired to the second alone: it never moved on a
  host or on any board, and its seven tests passed, each calling
  `advance_time`. There is one function behind both now (`devices_to`), which
  is what the first time should have ended in. It came out while the clocks were
  given to each device: the list of who counts what had one that was never told.
- **A file whose mutants live is a file to read again.** 144 of the TPTM's 248
  survived, against 20 and 25 of its neighbours', and the first thought was of
  tests to write. The registers were read again instead, beside the figures, and
  seven things were wrong: a restart reloaded where the manual has it go on, the
  up timers' interrupts were on channels that belong to others, a byte written to
  the second byte of a register was lost and one to the first cleared both, the
  level that `UICFG` makes of an interrupt was a pulse, a line was raised again at
  every update that found it high, the divider's phase was kept across a start,
  and the global channels were not there. Tests written from the code would have
  held every one of them in place.
- **A model that is clocked says what a formula hides at its first term.** The OS
  timer's interrupts are an arithmetic sequence, and its first term was `CMP`
  where the period is `CMP + 1`: the counter arrives at zero, and the interrupt is
  the count that leaves it. The tests looked at whole microseconds, 80 counts, and
  a hundred periods in, where one count is nothing. Written as "each clock: if
  zero, interrupt and reload, else less one", the model cannot be written the
  other way, and figure 34.8, a timer of period one, shows it to the eye. The same
  models found the watchdog closing its window before the first trigger, in the
  one start mode that nothing could ask for until the option bytes were there,
  and an interrupt due after the overflow raised by a stride that passed both.
- **What is done once a slice is measured too.** The ECM, the clock tree and the
  ports each came with their tests, their mutants and a firmware that linked, and
  the A/B on the board was left for the last of them. It said +1.5% on G4MH
  CoreMark under the JIT, at both layouts. The first explanation was arithmetic
  and fitted to the cycle: 0.18 cycles an instruction, 4,096 instructions a
  slice, 740 cycles, and `count` had ten 64-bit divisions in it. Taking them out
  gave back 0.05 of the 0.18. Only then were the commits measured one by one --
  0.02 the ECM, 0.09 the clocks, 0.07 the ports -- which said that no line was at
  fault: every device was brought to the time at every slice, for a guest that
  has no timer. The question that mattered was which of them could say something
  by itself, and the answer is four kinds of timer; for the rest the time is
  kept, and applied when somebody looks. 11.73, where it had been 11.84 before
  any of the three. A sum that fits to the cycle is still a hypothesis: the
  bisection took four minutes.
- **A mutant is judged by the test as it was last built.** The ports' first 56
  survivors had real holes among them, and tests were written for those. The
  second run had 60, some in the very lines that the tests were for, among them a
  comparison turned round whose register the test wrote and read
  back. `mutate-file.py` compiles its mutant and links it with the build's own
  objects, and the build's object of the test was from before. It builds the tree
  first now, and nine of the 60 died of it. What gave it away was a mutant that
  could not have lived.
- **The usual case is asked for once.** Thumb-2's vector lowering kept what lies
  past vl by masking each word, five instructions of every nine, because a short
  vl is legal. In a compiler's loop it happens once, in the last turn. Asked once
  an instruction, with the tail saved before and put back after by two calls that
  the whole group branches round, the word is its load, its operation and its
  store. The calls went after the block's return, where they cost no fetch. The
  same for the functions the permutations were: a call was some forty cycles
  before its first element. `vloops` went from 38.03 host cycles an instruction to
  32.59 on the F746, and from 43.36 to 35.88 on the N6, which had been thought to
  need its own Helium forms for it.
- **One loop out of 39 said what the total did not.** With every lowering in,
  `sumf`, which none of them touched, was 2.2 times slower in some builds and not
  in others. The interpreter had once handed over in the middle of the loop, a
  block began there, and from then on the block from the loop's head stopped
  before it. Two blocks chain, except those that set the FPU's mode, which leave
  through the dispatcher. The first remedy was never to stop in a loop, and it
  was right in the build at hand and in CoreMark at 64 KB, 7% faster. At 32 KB
  CoreMark was 28% slower: a second copy of a loop is paid for in evictions. The
  second remedy, only for loops of floats once the buffer had been full, gave
  that back and lost `deint`, whose second block has to ask for the vtype again.
  Each was found by printing every loop beside the build before, and by the size
  that the change was not for.
- **A generator that writes constants asks the optimiser and not the backend.**
  fuzz-ir set vl by an immediate, as the first test of a vector operation had. The
  passes knew the value, the lowering took it as known, and 5,816 inputs replayed
  on the board had not one where Thumb-2 compared vl with the group's at run time.
  With the count, the address and the scalar in registers, 1,500 inputs found a
  group of two bytes stored as four: no frontend makes one, the contract allows
  it, and the next frontend would have.
- **The firmware that CMake does not build.** `ir-board.sh` compiles its own list
  of files. The day `EMU_JIT_BLOCKS` moved from a header to an option, it stopped
  compiling, and nothing said so until somebody wanted it. A test builds it now,
  without a board. The same day `build-matrix.sh rv32-zve` said that all was well
  after building nothing, there being no such row; it names the error now.
- **Three survivors of one condition.** Each line of E-Trace's data trace was
  broken in turn, and the lines around it that it had moved. `if ((te_control &
  TE_ENABLE) != 0)` lived through all its mutants: it stood where tracing starts,
  and tracing does not start in an encoder that is not enabled. It guarded the
  clearing of the flag that says a trace was lost. The TCI clears that flag "at TE
  reset or when the trace is enabled (trTeEnable set to 1)": the right question,
  three lines too late, so a trigger that stopped the trace and started it again
  took the flag with it, and a debugger would not have known. The data trace's
  own flag, written four weeks later beside it from the same table, was right. Nobody
  had read the two together.
- **Eight builds of one feature.** The data trace passed everything in the build
  it was written in. Built without D, its check failed: `data_width_p` had been
  "64 with D, or 32", and `amocas.d` needs no D to move eight bytes. Without F,
  the guest set mstatus.FS, which a hart with no F may keep or not, and Spike and
  this one chose differently. Without Sdtrig, a symbol that the check looks up was
  optimised out, and `guest-etrace`, which needs the triggers, was run all the
  same and failed. Each took a minute to see. None of the three was in the
  matrix.
- **The console that was not being read.** `etrace-data` prints 50 KB as fast as
  the line takes it. `board-run.py` started the reset, waited for the tool, and
  read. The board was running long before probe-rs had finished saying so, the
  kernel's buffer for the line holds 4 KB, and what was lost was the beginning:
  no banner, no RAM size, "the run did not finish". It had worked the first time,
  on a machine less busy. Three tries in a row failed the same way while eight
  builds ran beside them, which is what said that it was the host.
- **"Gods does not run on the Falcon."** It ran for forty seconds. TOS 4.04 keeps the
  68030's translation tables at `000700`, *Gods* puts its code there, and the
  processor went on with what it remembered of them, 89 million instructions,
  until it wanted a page it had not got. Then a bus error, and another in
  taking it, and "a bus or address error while taking one", which is true of
  every way a 68030 can die and helped nobody. Two things tell this one from
  the rest at that moment, that the MMU is on and that the address has no
  translation, so the message asks them and says what to add to the command
  line. A crash that a person will meet by playing is worth the ten lines that
  name it.
- **BUM COPY.** *International Karate +* on the same machine said that it was a pirate's
  copy. It catches every exception with one handler, and that handler's words
  are about the only cause its author expected. The one it had was a read of
  `FC0008`: it takes its random numbers from the ST's ROM. A message is the opinion
  of whoever wrote the handler; the frame on the stack has the address.
- **A test that spells a register with the code's own macro.** G4MH's `PMCTRLn` has
  the event in bits 15:8. The header had it in 7:1, the tests of the counters
  built their word with `G4MH_PMCTRL_CND_SH`, and both had passed since they were
  written, while a guest written from the manual counted nothing. What found it
  was a second event to add, and the table open beside the header for that. The
  words in the new tests are the manual's, in hexadecimal.
- **The right words on the wrong line.** Three mutants of `cause_name` lived under a
  test that asked for each name in the whole of what a stopped core prints: with
  the case broken into `case 0`, the name was printed all the same, by EIIC,
  which was 0. It asks for the register's own line now.
- **Virtualization was the default.** The option byte that turns it on is set, for
  three cores of the six, in the flash of every part that ships. The frontend
  followed it, and 222 checks of the unit tests failed at once, each of a core
  that had been the unvirtualized one without saying so. A default is read in the
  product's manual, which is not where the feature is described.
- **0.7% that was 7.9%.** Virtualization made CoreMark, which has none, 0.7% slower
  under the JIT on the F746, with the same translated code and the same counters.
  The first idea was where the buffer had moved, by 16 bytes: the old tree was
  given the same 16 bytes and lost nothing. Callgrind named a function that nobody
  suspects, `g4mh_ops_status`, the state a core tells the run loop once a slice.
  A line of it asked whether any interrupt could still wake
  the core, by looking at 1,024 channels; the new modes had made the look at each a
  little dearer. The answer is read of a core that is parked, and it was worked
  out for one that runs, since October. Asked of the parked alone, CoreMark is at
  10.80 cycles an instruction for 11.72. Looking for a tenth of the cost had
  found the rest of it.
- **The hypervisor that gained nothing by being translated.** Its two guests agreed to
  the instruction on both backends, 34 checks, and on the board the JIT took 203
  cycles an instruction for the interpreter's 211. No test asks that. A guest's MPU
  areas are written at each change of guest, and any write to an area discarded
  every block, a rule from the day when nothing here had an MPU to write. What a
  block takes for granted is that it might be fetched; its data is asked for at
  each access. So the write now says whether it changed that. The guest had to be
  told too: its areas were "everything but one word", with execute permission,
  and no area of data can be recognised by somebody who has declared none.
- **Seeds that were whole on the desk and in pieces in the corpus.** The three seeds
  of a hypervisor had been run one by one and read, each reaching the interrupt
  it was written for. Then a fourth was to be written, for the MPU, and its
  subroutine was at 256 bytes, which is where `fuzz.sh` cuts: it was made to feed
  a guest's image in slices, and a seed went the same way, a program in one
  file and its vectors in the next. Fuzzed for minutes on eight processors, none of
  the four had been in the corpus. The new one is found now by a mutant of the
  rule it is for, through the script and not beside it.
- **Three rows for what one build had passed.** 474 tests agreed, the board did, and
  the matrix failed three rows of G4MH's: with three cores, a test of "one
  generation for all" made its change by writing MPM, which had since moved from
  what discards blocks to what a block is found by, and measured nothing; with 8
  MPU entries for 32, a test and the hypervisor put the host's from the eighth up.
  All were the tests', none the emulator's: one asked by a road that no longer
  led there, the others were written with one configuration open.
- **The whole matrix found what its parts had not.** Before a merge, 72 rows, three
  at a time: three failed. One, the build without `-O`, on a test's own clock,
  97 s of work where 100 were allowed. One had not linked since 5bc32b7c, whose
  tool for the later 68000s became a client of the JIT and had no answer to
  `EMU_JIT_DIFF`'s report, as the tool beside it had. And the N6 with the vector unit
  and the network was 17 KB past its ROM from the day the vector permutations
  became instructions: they were measured on both boards, with the network off.
  The commits had each run the rows they were thought to touch. What found room
  was not smaller code: 24 KB of the network's buffers were in the memory that code
  and RAM share, on a part whose guest has 1.4 MB. A section that nothing zeroes is
  not `.bss` moved, though: each of the five was asked who writes it first, and lwIP
  has a switch for it, `MEMP_MEM_INIT`.
- **The tool that would not link had been hiding what it would have said.** Linked
  again, `host-jitdiff` failed six of 439 tests, all of Amigas with a 68000: two
  instructions more or less than the interpreter's, and another picture. The
  default build had none of it. The check runs a new block on the IR's interpreter
  before the compiled code, and lets it read what is in the block's window of
  memory. A 68000's block has the interpreter do an instruction by a LOAD of
  address 1, odd so that no inlined access takes it, and on an Amiga memory starts
  at 0: the reference took it for a byte of RAM and had the instruction done,
  before the compiled code did it again. An ST's window starts past its first
  2 KB, which is why nothing had said so. It reads now only where the compiled
  code would have without a call, alignment and all.

## The Cortex-M7's trace units (2026-12-29)

- **The board had agreed with all it was asked.** The F746 was asked before the
  emulator had a line of these units, 384 lines, and the code written from its
  answers gave every one of them back. Broken line by line, 253 mutants of 882
  gave them back too. Half did nothing but look more often than was needed. The
  others were each a question nobody had put: every comparator with a mask had been
  given an address with those bits clear, every register had been written as a
  word, no pc had been watched in a handler, no exception's packets had stood
  beside its frame's. Put to the board, in five seconds, they found the emulator
  wrong in five ways. A comparator with a bit set under its mask matches nothing at
  all, where the code had masked both sides, as anybody would. A return says where
  it goes before it says what it loaded. A byte written to a register clears the
  other three. Tests written from the code would have held all five in place.
- **A question asked of nobody cost 7%.** An access under watch has to be told
  whole, and the interpreter makes an unaligned one a byte at a time, so `rd_u` and
  `wr_u` were given a test in front of that loop. CoreMark's interpreter went from
  136.4 to 145.6 cycles an instruction on the F746, Dhrystone's from 159.5 to 171.7,
  with nothing watched and hardly an unaligned access in either. The test was not
  the cost: with it, GCC put the byte loop inside both functions, and they grew in
  the loop that calls them. Out of line (`rd_parts`, `wr_parts`) they are 135.7 and
  158.9, and ARMv8-M's, which has no such units, went from 152.5 to 145.9: the
  loop had been there to take out all along.
- **Somebody knocked, and it was not the debugger.** GdbTrace opens the gdb port to
  see that something listens, closes it, and has gdb open it again. The emulator
  holds the guest until a debugger comes; one came and left, so the guest was let
  go and had run to its end when gdb arrived. It said "Connection timed out", which
  is what a port that nobody answers says too. A client is one that has said
  something now (`said_something`).
- **Five instructions that took 65.** GdbTrace gave the handlers of a guest that
  length, with a period that was right to the instruction. The bytes were read by
  hand: a local timestamp follows the packets it is the time of (D4.2.4), and the
  tool gives a packet the time of the last one before it, so an entry has the time
  of whatever was said before the exception. The emulator was right and has
  been left so; the figure is named in [trace.md](trace.md) as one not to believe.
- **Kinder than the part, and unreadable.** The TPIU sends a frame of 16 bytes when it
  is full, and the emulator sent what there was, padded, at each end of a run, so that
  whoever stopped the core had it all. 1,118 lines of the F746's agreed, a frame's
  padding being nobody's bytes. GdbTrace had not one instruction. With a breakpoint set
  the stub steps where one could be, every step was an end of a run, and 101 KB of
  trace went out in 1.37 MB of frames: GdbTrace finds where frames begin by the ITM's
  bytes in 64 of them, asks for 64 such bytes, and there were eight. Its own source
  said how the part has it, measured on an F746: the last frame waits for what
  is behind it, whatever FFCR is told, and a debugger pushes. Now a stop
  sends nothing and the program's end does (`test_held`).
- **A note that explained a difference away.** "The M7 takes a pair whole at a
  comparator that starts or stops the trace" stood in trace.md for what the F746's
  ETM did and the emulator did not. It was half of it. A mutant that left a
  `Commit` too many had survived, the question written for it traced a block of eight
  NOPs, and the board had a branch taken there, where there is none: filtered, the
  trace goes on to the next branch, for its reader counts by branches. Appendix D of
  IHI 0064 has a page on it. The emulator stopped at once, and whoever reads by
  the branches had nothing of the block. Asked then with a window at each of 22 places, the
  board agreed at once on 2,375 lines, which was too good: the comparator was off,
  and 132 questions had "nothing" for an answer on both sides. Turned on, 57 lines
  differed: the pair, which is the part's own time (windows of one
  instruction differ where it is one of two, and windows of both never), and the
  single-shot control's. And an event
  came before the address of the branch in front of it as well, which no
  question had asked (`e.open`, `let_address`, `windows` in `etm.S`).
- **An instruction left out twice.** `spe2.py` asks each mnemonic that has a page,
  and had a list of two that it did not, with a reason: `evsubfaddwxss`, whose
  page has one name in its title and another in its text. It was missing from the
  table too, and nothing said so. The sweep of the words did, which has no list of
  names: 589,824 words given to `ppc-dis` and to objdump. Before it, `check.py` had
  said "0 apart" of the same core, and that was too good: `ppc-dis` was built
  without `PPC_SPE2`, and the two agreed about SPE 1.1. And the sweep compared
  operands as numbers with the `r` taken off, so that a register 5 was the
  same as an immediate 5.
- **`fuzz.sh ppc` no longer started.** Hand-written seeds had been cut at 256
  bytes, their handlers apart, so a check was added that a seed fits one input.
  PowerPC's `*-edges` seeds are 64-byte cases made to be cut, over the
  length together, and the script refused them and stopped: `ppc`, and `all`, which
  goes through it; the commit had run the target it was for (fb40d90e). It was found
  the same day by adding a target beside it, and by nothing else. What is changed for one
  target is run for each that shares the line.
- **The lowest by minus one, once more.** `INT64_MIN / -1` is in `cases.py`'s
  docstring, was missing from `spe.py`, and was missing from `spe2.py`, which draws
  its operands in a function of its own. Two mutants of the doubleword divide lived.
  It is drawn in three cases of ten of each divide now, and not by chance.
- **The manual, executed.** A reading of 934 pages of pseudo-code by whoever wrote the
  C would have been wrong where the C was. pdftohtml gives each word's place and size,
  which is what tells a subscript from a factor and an `else` from its `if`, and the
  pages can be parsed and run. 143 of them did not then agree with their own prose, with
  their figure or with seven sisters: a word's bits for a halfword's result, four
  products of which one is added twice. Each has its reason in `ERRATA`, and the C is
  held to what is left. It is still one book: no part was asked.
- **The RAM's end, on the board.** The checks of a doubleword at each byte short of the
  RAM's end passed on the host at every size tried, with the end taken for the next
  4 KB above the stack, and the F746 refused the first of them nine times where none
  was due: its guest has 128 KB and 128 bytes. The figure beside it, 145.68 cycles an
  instruction, was the time of printing failures. Then the end was looked for, word
  by word until one is refused, and came out a word short: GCC had made the loop an
  `lwzu`, and one that is refused does not move its register, while the handler goes on
  behind it. DEAR has the address.
- **The tests were not clean either.** The fuzzers' tree builds everything under ASan
  and UBSan, and the unit tests in it had never been run. The first stopped in a
  table's row whose memory it skipped a line later; then a string's fifth byte, of
  `"rts"`; then a halfword read at an odd address by the bus, which read as a defect of
  the 68030's fetch, and was a test that had added one to the pc to have an address
  error. A jump to an odd address is the jump's fault there, and the pc is
  never odd: the test takes a bus error by an instruction now. `fuzz.sh unit` runs
  the 55, a process each, and `all` ends with it.

## The vector extension past Zve32f (2026-12-30)

- **1,018 lines the same as Spike's, and INT_MIN / -1 was not in them.**
  `vecall.c` walks every encoding there is, 16 random cases a line, and agreed
  with Spike at each of six levels. Then the arithmetic's lines were broken in
  turn, and the overflow of a signed division, which stops the host, was one of
  118 that lived. The generator had the corners of each type and drew them for
  each operand by itself: that the two meet in one element is rare, and it has to
  be with a legal vtype, legal registers and the element active. So
  `relate` makes some elements something to the other operand. In a third of the
  cases that left 105, the division still among them, and the instrument was
  suspected: was the mutation compiled in at all? The md5 of the two runners said
  that it was, and the cases printed one by one that no legal one had the pair.
  Half of the elements in half of the cases have it, and `ends` makes what a clip
  is to be fall on the end of its range, or one past it.
- **What is refused was asked by the way.** Whether an encoding may have these
  registers under this vtype is a conjunction of five conditions, and a random
  case that breaks one has mostly broken another. With vl 0 an instruction runs and
  does nothing, or traps, so 32 of them fit a row and need no state compared but
  where they trapped: 237,000 refusals at each of which Spike refuses too, a register
  at a time off its group's first (`rows`). A rule that matters to one register at two
  of the 22 vtypes is still a matter of luck there: `vrgatherei16`'s group of indices taken
  half as large lived, and has four rows of its own.
- **A test of two ways that share a line.** `test_rv_vec.c` makes each access by
  the copy and an element at a time and compares everything, and found that a
  reservation in the last word of the address space was not broken
  by a vector store: `resv_addr + 4` is 0 there. And a mutant that skipped the
  whole of a store while a reservation stood passed it, 60,000 times: that
  test is in front of both ways. The access is made a third time with no
  reservation now, and may differ from the second by the reservation alone. In the
  build that refuses misaligned accesses it went the same way: "misaligned, not
  this way" made "misaligned, done" is again in front of both, 4,960 faults were not
  taken by either, and the line the test prints had the number. What must fault is worked
  out from the addresses now (`off`), and asked of neither.
- **A mutant that lived named the row above it.** The scalar functions the vector
  unit shares had been cut in two for it, and of the 166 mutants of the lines
  that changed, 19 lived; `rv32ud` had not been asked, and then it was asked wrong: a test
  of that suite which fails loops in its handler and is capped, and a capped run
  exits 0, as `run-riscv-tests.sh` has said for months. By gp, 11 more died. One
  of the rest was `rm > 2` made `rm > 3`, a compare of doubles that is reserved. Rather than
  that one, `fp-words.S` asks all the words OP-FP and the multiply-adds have:
  the compare was right, and 327 others ran that are none -- `fsqrt.s` with
  any rs2, and, with rm 5 or 6, or 7 and such an frm, the square roots, the four
  `fmadd.s` and most conversions. Six places had the test of the rounding
  mode and nine had not; it is asked in one now, before any of them. And a unit test had
  asked FSQRT with an rs2 of 2 since it was written, and thrown away what the call returned.
  The check costs nothing that the F746 shows: Whetstone 26.81 and 26.78 cycles an
  instruction under the JIT, and interpreted, at three layouts, 127.6, 128.6 and
  132.0 before and 128.6, 129.0 and 130.7 after.
- **Given back, it has the right answer.** What the translator does with
  doublewords had 21 mutants alive under 1,018 lines from both backends, most of
  which made it leave an instruction to the helper, or take one with
  registers that are no group's first, which `vecall` had in no translated
  block. `test_lowered` reads the IR: 36 words of the assembler's, and for each
  whether a copy or an operation is there, on what immediate, and that VS is
  marked. Two live, the same bytes copied as halfwords or as words, and an operand
  that nothing reads.
- **A register nobody had set.** To have rs1 other than x11, `vecall` took any
  of the 32 with whatever it held, and lines of `.vx` differed from Spike's: what a
  simulator leaves in a register at reset is its own. The stub sets those that are
  read.
- **The same freedom, a second time.** `vfredusum` with no element active may copy a
  NaN or make it canonical, and Spike does the other; it was left out by its
  funct6. With another draw, and at one of the six levels alone, the widening
  form met it (`vfwredusum`). The case was looked at -- v0's low bits, and a
  signalling NaN in vs1 -- before it was left out too.
- **Two elements a register.** 64-bit integers are 2 to 10 times slower on the
  F746 with vectors than without, each instruction being a call for two elements a
  register, while doubles are up to 2.7 times faster, since both ways call
  SoftFloat. It is what a compiler is not told by `-march`: for such a guest the unit
  is better without its last step.

## Spike beside the interpreter (2026-12-30)

- **What both backends had wrong alike.** `fuzz-rv32-jit` compares the JIT with
  the interpreter, and a CSR's rule is one C function to both. With a hart of
  Spike's stepped beside it (`fuzz-rv32-spike`), eleven things differed, and the
  nine that Sail could be asked about it had Spike's way, each in code that arch-test's 544, riscv-tests'
  suite and `isatest` pass: fcsr read with the FPU off, MPP holding mode 2, a
  refused CBO naming its block and not rs1, and the rest of the table in
  [fuzzing.md](fuzzing.md#spike-as-a-third-side-rv32). `isatest` asserted one of them,
  `s-cbo-paged-hole-tval`, in the wrong sense: whoever writes the code writes
  the expectation.
- **The reference had the same author.** `rv32_ref.h` is a walk written from the
  specification to hold `rv_mmu.c`, sharing nothing with it but who wrote it.
  Of an access over two pages both translated the whole first and asked PMP and
  the bus afterwards, and `fuzz-rv32-vm` agreed for as long as there was one. Spike did
  not, and the probe written to ask (`misaligned.S`) had Sail against us as
  well: what refuses the first page is reported before anything of the second is
  looked at.
- **Our own arithmetic, compared with itself.** The first run agreed on all of the
  floating point, which was too good: Spike's library and this executable both
  have SoftFloat, by the same names, and the dynamic linker takes the
  executable's. Hiding every symbol broke AddressSanitizer's `operator delete`;
  hiding `libemucore.a`'s is enough, and a test asks `nm` that no `f32_` is
  exported (`fuzz-rv32-spike-softfloat`).
- **A target that did not exist.** `fuzz-rv32-vm-spike` was conditional on
  `RV32_EXT_SV32` and `RV32_EXT_S`, which are macros and no options of
  CMake's: undefined, false, and nothing said. The build passed by not having it.
- **Three permits hid three defects.** Where the specification leaves a choice, the
  harness gives Spike our answer and goes on. Each named input was then replayed on
  the interpreter from before the fixes, in a worktree, and three of the twelve said
  nothing: the permit for a reserved mode of stvec took any value of stvec, the
  one for pmpcfg any word with W and not R in it, and the one that ends a run
  after a misaligned access to a device any such access, the CLINT's included.
  Each asks now for the one difference it is for.
- **53 million instructions, and then six inputs.** Fourteen processes had run a
  minute with nothing left to report when a mutant, mepc's bottom bit kept, was not
  found in 40 s. Of the bytes that spell a `csrw` few have a source with an odd
  number in it. A program that writes four patterns to each CSR and sets and
  clears bits of it is 400 bytes; it found the mutant, and in the unbroken tree
  that FIOM read zero and that medeleg's bit 0 did not.
- **Sail had been told.** FIOM was made read-only zero in this tree because Sail read it so.
  Sail reads `sail.json`, and `writable_fiom: false` was in it by our hand,
  over a comment that called the register "a core that does not match its own
  description". The sentence that allows it says "if satp.MODE is read-only zero";
  it was true of the hart that the line was written for, before Sv32.
- **The unit tests did not link in Debug.** `trunc`, in a test of doubles, is an
  instruction at -O2 and libm's without. The worktree that reverted each fix
  was the first Debug build since.

## The M7's trace, from translated code

Stage 6 of [trace.md](trace.md): the ETM told of each branch by the block that takes it,
where the JIT stood aside before.

- **Two defects that the work only walked past.** The F746 had answered 2,182 questions about
  its trace units and the emulator gave each answer back. They are asked with the interpreter
  running, since the units kept the JIT out; the interrupts that the JIT's dispatcher takes
  between two blocks were asked by nothing, and their exception packets were stamped with the
  count of one instruction before. `fuzz-armv7m-jit` ran the same programs with the trace on
  and off and never looked at the trace. Told to compare the two backends' by the byte, it had
  that within minutes, then the instruction before the interrupt, told to the ETM by the
  interpreter and again by the dispatcher (`etm-interrupt-by-the-dispatcher`,
  `dwt-interrupt-a-step-early`), then a lockup told as a branch to `0xEFFFFFFE`
  (`etm-told-of-a-lockup`).
- **62 of 121 mutants of a file whose tests were green.** Each test had a program of a few
  branches and one set of options. One program with every kind of branch, one to the next
  instruction and one in an IT block among them, under seven sets of options, left 17
  (`test_etm_in_blocks`); a table of 31 settings of the filters, each with what it must do, "in
  translated code" or "aside", holds the shortcut that decides it (`test_etm_when_aside`).
  Most of what is left is a line that does nothing.
- **The two traces of one program are not the same bytes**: CoreMark's part at byte 8,728,
  where the first SysTick is taken at its block's end. "The same but for the interrupts" was the
  explanation at hand, and was counted before it was written down: 2,336,279 branches and 1,114
  exceptions in each.

## Two more parts asked about their trace

The ETMs of an RP2350's M33 and an STM32N657's M55, with the 858 questions that the F746 had
answered ([trace.md](trace.md#the-cortex-m33s-and-the-m55s)).

- **Neither board has a wire for it.** Each takes its own trace into its memory and prints it
  after. Everything that went wrong was in that road and nothing in the ETMs. The M33, told
  to wait for the trace as the M7 is, stopped at question 381 and stayed stopped through a
  reset, until the probe wrote 0 to `TRCPRGCTLR` and `TRCSTALLCTLR`; its `TRCIDR3` says that
  it can wait. The bytes of one question lay in the ETM's own buffer while the ITM's word for
  the next went by, and were read as the next one's: flushed before the word and after it.
- **The N6 stopped at one question or ran past it**, from one run to the next: the one that writes
  a stretch of code into a buffer, a halfword at a time, and calls it (`over`). DTCM has ECC, and
  the halfword of a word that nothing has written since the power came on is an error when it
  is read. The start-up cleared `.bss`, and this buffer is in a section beside it.
- **A core that nothing reached.** Killed in the middle, the N6 came back from the reset pin with
  its trace buffer's flush still in progress, and another time with no core for any
  tool, whatever was reset or plugged again. The debug logic has a reset of its own, which
  the debug port asks for with one bit, and no tool of ST's sets it. ST's OpenOCD writes the
  register when told to (`scripts/n6-free.sh`).
- **26 lines that were the reader's.** "commit 29916" in the M33's tests of cycle counts looked like a part that speculates deeply. `TRCIDR0` was in the same capture, among
  the first lines, with a bit that the M7's has not: the count has no commit field. Told so, those
  lines were the M7's to the letter.
- **The M7 was wrong too.** On both new parts the last return of a trace has its address, though
  the return stack should have had it. The explanation, that the call which a trace begins with
  is not pushed, was put to the three as more questions. The two did as explained -- and
  so did the F746, on which the emulator failed each: its traces begin at an ISB, so that
  the first branch was no call wherever the return stack had been asked about.
- **A first answer that went missing.** One capture of two from the F746 had 2,181 lines for 2,182,
  "differ 0". The tool compared what the board had said and did not mention what it had not; it
  does now. The bytes were there: the probe had begun to listen four bytes into a frame, and the
  reader threw away the rest of it.
- **The other suites were asked again, for a start-up changed under them**, and the RP2350's
  system suite had 4 lines of 332 wrong and TrustZone's 2,656 of 4,637. Not for the change: the
  suite from before it had the same. ICSR said that an interrupt was pending, NVIC which
  (25), and the part's FIFO between its two cores why: a word of the other core's, which `reset
  halt` does not take away. The start-up empties it, and was tried with the FIFO's error mark
  set on purpose.

## The trace of the emulated M33 and M55

The ETM of ARMv8-M's cores, held to the answers of the RP2350 and the N6 ([trace.md](trace.md#the-cortex-m33s-and-the-m55s)),
and then told by translated code.

- **2,357, 2,851 and 3,230 lines given back, by both backends, and the first minute of a
  fuzzer found the interpreter wrong.** An M33 does not look at most should-be bits; the
  decoder has known since it was asked, 2,107 forms of it. The ETM reads the encodings again, by
  itself, for what is a branch, and had the M7's masks: a `BX` with a low bit set was run as a
  branch and traced as none. The two backends differed because translated code tells the ETM from
  what the decoder said. None of the 1,183 questions has a wrong bit in it, being written by an
  assembler. A second reader of the encodings needs the first one's exceptions
  (`armv8m_canonical`), or to be given its answer.
- **The same run found an array's end passed by a copy of no bytes.** `VLDM` of a list that
  begins past S31 moves no register, and the `memcpy` of nothing had `&c->s[36]` for its
  address. Undefined, if nothing was read or written; the M55's other targets had not come to
  it.
- **A store that raises an exception ends its block, if somebody is reading the order.** An
  interrupt that a block's own store pends is taken at the block's end, which the
  architecture permits and nothing in the registers shows. In a trace the instructions behind
  the store come before the exception, and four lines of the M7's answers differed. Traced
  blocks stop there (`raised`); the others go on as they did.
- **What may differ is written with its exact answer, or it hides the next difference.** 148
  lines of the 8,438 are not the part's. Each is in `etm-permitted.txt` with the reason
  and with what the emulator says, to the byte; a permitted line that changes is a
  failure as any other is. "Permitted: this question" would have kept the BX quiet, had one been
  asked there.
- **An IT block's refusals were a list of three kinds in the code, and 740 words asked one at a time
  found 55 that may be there.** The rest is UNDEFINED where the condition does not hold as well,
  which no test of an instruction's result can see: it was the trace of conditions that had
  a question about it (`in-it.py`).
- **The N6's trace buffer goes on from where a run cut short had left it**, so that a program of
  another size read the last one's trace as its own. The buffer has a fixed address now
  (`n6_s.ld`).
- **376 mutants of the unit, and two of the 14 that lived were code to take out**: a flag
  cleared twice, a term that is always so. The rest asked for what ARMv8-M and the M55 add
  to each kind of instruction (`test_kinds`, `test_selects`) and for one thing of the M7's: an FPU's state put
  away late, with nothing traced (`test_etm_lazy`).

## GdbTrace on two boards without a trace

An STM32F100 behind an ST-LINK/V1 and an STM32L031 ([trace.md](trace.md#the-oracle)).

- **The card was not the one it was said to be**, nor was the other, and the parts said so:
  `DBGMCU_IDCODE` gave an F100 for an F103 and an L031 for an L011. The first's own program
  puts its stack at `20005000H`, past its 8 KB, and faults as it starts; it was put back as it
  was. Read the part's number before its manual.
- **Two breakpoints in one word stop on the first alone.** The FPB of this Cortex-M3 (version 1)
  compares words and says which half; two comparators on one word do not add up. The
  probe's software gave both as set. Stopping on a fault put one on each handler, of which two
  are 2 bytes apart in the demo, and the fault in the second ran on without a word. Seen only by asking
  whether it stopped, not whether it was set.
- **A thing joined only where it had something to do missed what it was told there.** The trace
  was joined to the session if there was a trace. It is also what forgets the log of the tasks
  when the part is programmed, and with no trace it did not hear of it: the names of tasks were
  read from where the flash loader had been, and were its code.
- **An OpenOCD configuration that names no probe takes the first there is**: `stlink-v1.cfg` opened
  a Nucleo beside it. By its USB number, then, since the V1's serial number is not text. And a
  probe unplugged between two runs was "taken by another program": what was
  searched for was the absence of an answer, and an absent probe has the same.

## What the trace cost two cores that had none

The units had been measured on the M7 when they were its own ([frontend/armv7m.md](frontend/armv7m.md#the-trace-units-cost)),
and nothing was thought to be left to measure when the M33 and the M55 were given them.

- **A feature given to a second core is measured on the second core.** ARMv8-M's interpreter had
  gone from 146.00 host cycles an instruction to 204.84 on the F746 and ARMv8.1-M's from 161.92
  to 183.27, with every host test green and callgrind having no word for it: GCC had left
  `step` out of the run loop, in flash. It was looked at as the last thing before a merge.
- **Forcing pieces of it back moved the figure and did not settle it.** `step` forced
  inline, 154.02; the exception's trace out of line, 153.28; the stack limit's question
  forced in, 150.09, and with that and a question moved the M55 went from 165.89 to 172.09, `t32_dual_excl`
  having come into its loop and the shifts gone out; the exception's return out of the loop, 155.86. Each is
  the compiler's answer to a different question. What it had been asked was in the loop's
  own function: whether a unit watches, which mode it is in, a count written down and the budget cut
  to one. None of it is asked once an instruction. Moved around the loop (`armv7m_run`,
  `stretch`), with the one word a trap has for it (`raised`), M33 150.16, M55 164.06, the M7
  135.88 for 135.84 and TrustZone's M33 161.96 for 164.00, with the M33's `step` left to GCC as before.
- **A pad says what it is not.** The new state had moved the guest's RAM by 776 bytes; the old firmware
  with as many bytes of padding reads 145.99 and 161.92, so that was not it, and a profile
  (at 154.19) shows the difference spread over the whole loop: `armv7m_in_it` 1.98% to 3.68%, `t16_ldst`
  2.63% to 3.82%. The 2.8% that is left to the M33 is not explained to the end: with the
  units compiled out of the same source, before `raised`, it read 148.48.
- **A question asked of each instruction to refuse 55 words**: "is it in an IT block, and is it
  one that may not be there?" stood in front of all of an M55's own. It is asked now of
  those that ARMv8.1-M adds (`armv81m_claims`).
- **An image with no room says so on the day it is built, and in no other**: the units are
  1 to 19 KB too many for the N6 with ARMv8.1-M or TrustZone, and are left out there. Only the matrix's
  rows for that board said it.
- **A test that compares two backends does not see what neither does.** Two calls taken out by
  mutants, from the entry to an exception and from its return, passed: both backends say it
  by the same function. The bytes of a whole exception are written out now (`test_exception`).

## The nine small ones

Nine items of [TODO.md](TODO.md) marked *Small*, asked for in one list on 2026-12-30.

- **"This workload cannot see it" was about the memory, not the workload.** The JIT's cache
  maintenance had been taken out of an F746 once, CoreMark had run the same, and the note said that the
  workload could not see it. The buffer is in DTCM, which has no cache; from SRAM1 the same CoreMark
  does not finish without any one of five pieces. Ask what stands between the test and the thing
  tested before asking for a harder test.
- **One of the six was seen by no guest there was.** The jump written over a retired block needs a
  block linked into a page that is retired by itself, and isatest, which has an `SFENCE.VMA`, passes
  without it. `remap` was written for it: 659 of 2,000 rounds ran the page from before. Mutating each
  call of a function, and not the function, is what said that a test was missing.
- **A cause written down beside a count was never counted.** `EMU_JIT_DIFF` declined four fifths of
  ARMv7-M's blocks "because they load literals", in a document, and the list of things to do
  repeated it. A counter in each refusal said 2 of 414. It was the flags, which
  a change for speed had moved to a word of their own (10a02b7d), out of what the checker keeps:
  it had declined every compare since, and its silence read as agreement, with "checked N" in the
  statistics for whoever would look.
- **A checker that prints and goes on fails nobody.** Each of the tests of the `host-jitdiff` row looks
  for its own words. The run ends at the first disagreement now, on a host.
- **What a guest does after the test is part of the test.** `remap` printed that it was right and then
  returned to an address of S-mode's, for ever: its `asm` goes to another mode and back, and said
  that it changed two registers. `sv32bench` said the same, and had been lucky.
- **A 7.5% was where the linker had put something.** The frontend contract, measured against the code
  before the split, came out slower on one row until the data was put at one address in both
  ([Architecture.md](Architecture.md)). The figure to report was that there is none.
- **A register that gdb has not been told of is a variable of gdb's.** `set $mas1 = 5` and `p $mas1`
  agree on any target at all, with nothing sent. The check for PowerPC's 97 asks the target's own
  packets, and a register that has bits which cannot be written.
- **Two iterations of a benchmark were a run of the translator**, for the third time: the 68000's
  CoreMark at 96 KB read 126 host cycles an instruction, and 15.6 at 60 iterations. The caps being
  compared would have been the translator's.
- **What is to be done may be described wrongly by whoever wrote it down.** The list had G4MH's data
  access errors as "a SYSERR and no alarm", and our own page as well. The part's manual has them as no
  exception: an error of the ECM's, 255, that a guest is told of by the interrupt if it asked for it,
  and a load that reads 0. The code followed the page, and so did its tests. Go to the manual before
  the list.
- **A mutant that lives in a line just written may be the defect.** Changing the end of a range in
  `m68k_dma_near` was noticed by nothing, because a blitter started over its own instruction already
  changed how long that instruction was taken to be: the line was wrong either way (`run_at`).
- **"Kept and does nothing" was about the emulator, and read as the part's.** `CCR.BFHFNMIGN` works on
  the M7. Nobody had asked, because a suite that is one run cannot ask what stops the core; a reset for
  each case through the probe, half a second each, was all it took
  ([frontend/armv7m.md](frontend/armv7m.md#where-no-fault-can-be-taken)).
- **The N6 differed on 31 cases of 621, and on none.** All 31 were the questions'. What a
  refused load leaves in its register is what was on the bus; a refused return read a frame that the
  stack happened to hold; an address was the compiler's to choose; and the N6's
  start leaves PRIMASK set, so that every SVC was a HardFault. What is left to chance in a question is
  answered by chance: name the buffer, write the frame, set the masks.
- **Writing the mutants is asking which questions are missing.** Two of the lines had none that could
  tell: whether BFHFNMIGN covers a frame that the MPU refuses, and a refused return with no vector to go
  to. Asked of the three parts, the first found the M7 stopping inside the exception, where we stopped
  before it.

## More than one core, everywhere, and on a board

RV32's harts, a second core for every Cortex-M, and an emulated core on each of the RP2350's two:
2026-12-31. [os.md](os.md#on-the-rp2350s-two-cores), [frontend/rv32.md](frontend/rv32.md#more-than-one-hart)
and [frontend/armv7m.md](frontend/armv7m.md#two-cores) say what there is.

- **A second core is the only audit that "shared" gets.** The image was on the first hart's bus alone, since
  every guest before had run from RAM, which every bus had; so were the block between two Cortex-Ms and
  virtio. Each showed as a fault at the first instruction or access of the second, and none as a wrong value.
- **What a core holds while it sleeps is paid by the others.** An LR whose SC was branched over kept a
  reservation in a hart that then waited in WFI, and every store of the other three went under a lock for as
  long as it did. The answer was right, so only the time could say (`test_guard`).
- **A test of two cores needs them to meet.** Peterson's lock without its fence failed once in 500,000
  rounds; two stores and two loads at a moment both have agreed on, one meeting in four. A test that passes
  without the fence is a test of the scheduler.
- **A variable left over from the case before made four harts' pages the same page**, and "each its own"
  passed with the hart's number taken out of a block's context. A test of what differs checks first that it
  does.
- **A speed-up above the number of cores is the quantum.** Four harts were 4.43 times one: one ran slices of
  4,096 and four of 32,768, and the longer slice alone was worth 1.28. At one quantum for all it is 3.18.
- **Ask the part before the model is finished.** 59 lines asked of the RP2350 while the emulator's half was
  being written corrected its boot ROM's answers to a wrong word, the FIFO's flags and the monitor's granule,
  each of which had been read from the datasheet and would have been tested against the same reading.
- **A question for two cores was the first to see a mistake about one.** Writing ICPR while an interrupt's
  line is up leaves it pending; on every Cortex-M here it cleared it, since the first. No device of a guest
  had held its line that long; a FIFO with a word in it does. The F746 said the same when it was asked.
- **What is pending and enabled by nobody is asked about at every instruction** unless something remembers
  that the answer was no: the interpreter ran at half its speed behind one such line, with every test
  green. And the first correction forgot the way out that finds nothing pending at all, which no test
  saw and callgrind did (+13.6%).
- **A handler that repairs a fault hides the bug that made it.** The guest had an STREX whose status register
  was its operand, which the core refuses; its fault handler stepped over it, and a lock was never taken.
- **What a sibling has, ask of each sibling.** Three cores of the family looked at what the other core had
  left before they read their pending bits, and the one with TrustZone, whose SCS is a file of its own, did
  not. The unit test ran the same questions on all six and it was the only one to differ.
- **A bound asked after the read is a read out of bounds** that no output shows: a line's number past the last
  indexed the table and was refused in the same condition, one term later (`drive`).
- **A mutant judged by interpreted runs alone lives in all that only translated code does.** 201 of 621
  survived the first time; 152 with a judge that passed `--jit` and tests for what the first list had shown,
  and 109 where the cores are threads.
- **An operation that is atomic on the host is atomic on that host.** `amocas.d` compared and swapped eight
  bytes on x86-64, and fell through to two loads and two stores on anything else, under an `#if` that
  said so and that nobody had built. The first run on two real Cortex-M33 lost one addition in 2,000.
- **A kernel's question may be a critical section.** `xTaskGetSchedulerState()` reads a variable with one core
  and takes the kernel's locks with several; asked in the tick's handler, its end let the interrupts in, and
  the kernel's assertion came from a function that had nothing to do with it. What found it was the core's
  own state read through the probe: stopped in exception 15.
- **What clears a mailbox at start-up must run before anybody can write to it.** The core that starts second
  drained its FIFO after the first had begun to ask it to yield.
- **Two sleepers are two task switches.** A round's barrier cost 4,300 cycles on the RP2350, a tenth of the
  round, because each side slept on it; looking 4,096 times first costs nothing there, where nobody else
  wants the core, and is 5.5% of the time. On a host that shares its processors it stays off.
- **A lock taken by a thread may be asked for by an interrupt**, on a microcontroller, in the core that holds
  it: owned and recursive is not enough, since between taking it and counting it the owner's own handler finds
  it half taken. It is held with interrupts masked.
- **A secret that may be written once is asked for before it is written.** Core 1 waits in the boot ROM for the
  redundancy coprocessor's salt. A test loaded by a debugger has to give it; a firmware that the boot ROM
  started has it already, and a second one is a fault: the test's five lines, copied, would have stopped
  the board at each start but the debugger's.
- **What only a board of two cores compiles, nobody had compiled**: an include inside another core's `#if`,
  a declaration shared only where ARMv8-M is, a clock of 64 bits that wants libatomic. Five rows of the
  matrix, one a frontend, because each of the three was in another.
- **An emulated device and the real one may want the same address.** The Cortex-M pair is the RP2350's, and on
  the RP2350 the platform had passed the part's own block through. Refusing an overlap is right
  (`emu_bus_add`); what gives way is said by whoever needs it, and by no more than it needs, or the guest
  loses its pins.
- **A counter that has moved leaves its readers behind, and they still compile.** The number that says every
  block is wrong became one for both Cortex-Ms and a variable of its own; the field stayed in the core, moved
  by nobody. The fuzzers read it to know that a write to a system register comes into force at the next
  barrier, and with it standing still they called that a disagreement of the two backends: a write to CCR
  that turns on the trap of a division by zero, eight instructions before one. The field is only there with one
  core now, and taking it away found a third reader by itself.
- **A fuzzer that does not link is silent.** The floppy's stands in for the machine around the controller, one
  function at a time; the controller was given two more to call (afad46a4), and the archive brought the real
  machine in beside the stand-in. `fuzz.sh floppy` says so to whoever asks for that one. The matrix has a
  row that links them all.
- **What a function has to forget is tested by using it before.** `emu_bus_clear` empties the bus's memory of
  where it was last, and 20,000 maps compared word by word passed without that: nothing had been read before
  the clearing (`test_bus_clear`, by its mutants).
- **A cache in front of the flash is one more layout.** The interpreter of ARMv8-M with TrustZone was 6% slower
  on the RP2350 with its loop's instructions the same but for the offsets of fields. Asked of the cache's own counters: as
  many reads an instruction, and twice the misses. They stop at 2^32 and do not wrap, so a whole run reads as
  full and says nothing; three seconds of it do.
- **A short run of a fuzzer is not the same run twice**, whatever `-seed=1` says: libFuzzer follows addresses,
  which move. One of PowerPC's TLB expected at least one of a rare fault in 20,000 inputs and had 4 to 17,
  and none one time. Ask for the rare thing three times over, or do not ask.
- **What a tool finds in memory may be the last run's.** The RP2350's console is a block that the probe looks
  for in SRAM, and `board-run.py` gave it 256 bytes to look in. The firmware before had its own 92 bytes on, and that
  one was found, empty: the board ran and said nothing, four times of four after that firmware and never after
  another. The address is in the image; it looks there alone now.
- **A backend that no host runs is a guest that some host does.** From August to December the Thumb-2 lowering
  was "not exercised by any host suite", and each of the notes that said so named a board. The project emulates a
  Cortex-M7, an M33 and an M55, each held to the real one. The lowering compiled as their guest, 32,272 blocks
  are built, lowered and run on each (`ir-guest.py`), and Helium's lowerings had a corpus for the
  first time. What it costs is one of the two readings: the frontend and the lowering are by one author, and a
  mistake that both make is the board's to find.
- **A port is a resource that two rows of a matrix share.** One `gdb-check` in forty rows met another on the port it
  had drawn by its pid; the runner said so and went on without a stub, gdb was refused, and the row was red for
  nothing of the tree's. A test that takes something the machine has one of asks again when it is taken
  (`gdb-check.sh`).
- **A value loaded on one path is there on one path.** The x86-64 lowering remembers which value its scratch
  register was last loaded with, and saves the next instruction's load. Writes for a side exit's taken path were made to
  be emitted on that path alone (`lower_sunk`), and what they loaded was remembered on the other: a
  write behind the exit stored the compare's operand (ARMv7-M's `spwrite`, one line of it). All the unit
  tests passed, and so did 1,501 inputs drawn for side exits; the one that fails is a block with more values than registers, where the last
  value the exit writes is the first that is read behind it, and that read is itself not for an exit alone
  (`test_lower_sunk`, r15).
- **Two variables for one fact are forgotten one at a time.** `pass_cond_forward` kept the SETF and, beside it, the
  sum that its flags are of. A write to the flag word cleared the first. A condition on the carry looked at the
  second (`flags-written-after-an-add`). 460 ctests and 32,272 replayed blocks were green; five of seven fuzzers
  had it in 70 seconds.
- **A cache with two limits is full at either, and a compaction frees both.** The block table and the code buffer: `compact()`
  was called when either was short of room and counted bytes. It took code that is a few per cent smaller to
  fill the table first, and then every block was discarded: an optimisation that was 5% slower. The
  counters said it (`xlat` 989 for 481, `flushes`).
- **All or none of the hottest bin is none.** Blocks are kept by powers of two of their use, and a working set
  that does not fit is in one bin. Taking what there is room for of it made RV32's CoreMark 21% faster in 32 KB on the F746,
  ARMv7-M's 29% and PowerPC's 45%. The hot threshold, the chain's heat and the thrashing marks had each been
  measured on top of it as it was.
- **A condition met by the way is not met by those who go another.** The 64-bit cycle count wants reading once a wrap; the
  run loop's clock hook read it, behind a test for the frontend's own hook, and ARMv7-M has none. 40 seconds were
  0.9 and the ratio 1.79. "Time it from the host end too" has been a rule here since the first time,
  and the script printed both and compared neither: it does now (`CLOCKS DISAGREE`).
- **Before drawing more, ask how many of the inputs get there.** Mutants of a line survived 1,500 inputs, then
  4,000; a trap in place of the line said that 2 slices of 25 inputs in 12 reached it, and reading the draw then
  said why: most of its numbers are ones that no instruction can hold.
- **A case added at the end of a list of cases takes the list with it.** The generator of `fuzz-ir` left four
  operations out of what a board builds: an `#if` round the `return` under them. The sixteen above, ADD to ZEXT16, fell into the
  same `return`. For 25 days no block of the replay on the F746 had an ADD of two registers in it, and
  nothing said so: fewer operations are fewer refusals, and "none different" was true. An input
  written by hand for one mutant showed it, building one block on the host and another in the replay. With it put
  right the first 3,226 inputs had a defect in them. A replay says how many of each operation it
  compared now, and 200 inputs with none of one are not clean ("identical counters mean the code never ran", once more).
- **The word that a move is over may be written another way.** Writes were kept for a later exit where the next SETF
  wrote over their bits. On a target whose flags are a register of the guest's a PUT writes over them as well: for x86-64,
  which moves PUTs too, it was looked at; Thumb-2 moves none, and there it was not even seen (`emu_ir_sink`).
- **What was measured and given up is asked again when the measure was a short one.** "MVE's single precision was
  tried and taken out: at most 5.6% of vfbench", on 2026-11-18, and it stood in the list as a thing hardly worth its
  guard. With the guard it is 27% of vfbench at 3,000 rounds. At the guest's 20 rounds, its default, the same two
  firmwares are 44.66 and 41.22, 7.7%: most of that run is the translator's. The third benchmark
  here whose default size was one for a test (`VLOOPS_ROUNDS`, the 68000's CoreMark).
- **A way out for odd data is drawn odd data.** Helium's floats go back to an element at a time where FPSCR
  has a doubt, and 37,140 blocks agreed. How many had asked? With the group begun again at its first register, 7 of an
  ordinary draw of 1,262 and 20 of the corpus's 31,266 see it; of 400 drawn for it, 15 (`draw-floats.py`). The count is asked with each
  line broken, on each set of inputs. The first version of this lesson said that the corpus had agreed with no way out at all:
  written from memory, and run before it was committed, 494 of its inputs do not.
- **A reference that says nothing of a thing leaves it to everybody else, and nobody else asked.** The replay took a
  vector's arithmetic from C's floats, with a comment that it sees no flags. The line that puts FPSCR back before the
  second try could go: none of 31,266 blocks replayed was different, and `vecfp`, which folds fflags, printed the same sum on the
  N6. Two hundred lines of integers give the answer and the flags; the host's own FPU holds them over a million cases, and one of
  the four mutants of those lines lived until a product was made that is tiny before rounding and not after.
- **A lowering is paid for in room by the board that has none.** Flags in the APSR were measured on three boards,
  replayed on three cores and pushed, and `n6-armv81m-tz` had not linked since: 160 bytes to spare before it, 4,736
  short after. Helium's floats took two more rows with them, found by building the tightest first. The fifth time here.
  `build-matrix.sh n6` is seven rows; it goes with every change to `src/backend/thumb2/`.
- **Moving a table moves what is beside it.** The table of the JIT's blocks went to the memory where its buffer is, above
  it, and the buffer slid 20 KB down: CoreMark 0.8% slower and `vfbench` 1.0%. The table below and the buffer at the address it had:
  0.4% and nothing.
- **What one backend's measure threw out is asked of the other before it stays there.** Writes of guest state that
  only a side exit can show were moved to the exit, flags and registers alike. On the F746 the registers' were no
  faster on four frontends and were taken out, with the reason beside it; x86-64 kept them, and the list had "callgrind
  of the host, before and after" as a thing to do if there was time. The whole matrix's one red row, `host-evict`, was a
  clock two ticks out, because code 1 to 9% larger had filled a 256 KB buffer that it used to fit. Then the count was
  taken: RV32 CoreMark +2.6%, PowerPC's +1.2%. Three causes, and each needed the last one gone to be seen: the
  registers; PowerPC's CR field at the offset where the others have their flags, moved as if it were flags, +1.0% of
  what its translated code runs; and every exit looking through the block for what was kept for it, in blocks where nothing
  was. Both are 0.00% now, and ARMv7-M went from -1.65% to -2.37%.
- **Two readings late by the same amount agree.** `guest-armv6m-coremark-both` asked for the same ticks from both backends
  and had them, so a comment said that they "must". SysTick read in translated code is its value where the chain began: both
  readings were two instructions late, one at each end. Where the buffer has compacted between the two the second is the
  interpreter's, and exact. At 20 sizes of the buffer on four cores 57 runs of 80 are 2 apart, and it was so before any
  of this work. The ticks may be a block apart now, 64 where a lost interrupt is 10,000, and the retired count not one.
- **A comment that says the link would fail is asked of the linker.** The F746 keeps uploaded guests in flash from
  sector 5 on, 0x08040000, and the note above the constant was written for a firmware of 124 KiB: a larger one "runs out
  of room and the link fails instead". Nothing told the linker so, whose flash is the part's whole megabyte. At 310 KiB the
  last 50 were in sector 5, and nothing showed it, since the arena is erased only when it is full and a flash leaves it
  as it was: the check of the network, run dozens of times over PPP and Ethernet, had each time started in what was left.
  The first time that it was full was the day of the USB link, which read as the USB's fault -- a board that answers
  a ping and dies at the first block of an upload. The fault's own registers said a wild address, in `memp_free`, out
  of a table that is `const`; the flash read back and compared with the image said the rest in one line. The end of the
  image is the linker's to give now, and ten uploads in a row, past the erase, are the check.
- **A frame lost between two ends is counted by one of them.** Of 320 pings in bursts of eight, 241 came back from the
  F746 over USB at 12 Mb/s. A transfer of that size takes 1.7 ms to leave, twice that with as much coming in, and the board
  gives up on a frame after 2: written down in a comment, made 5, flashed, and exactly as many were lost.
  The PC's `tx_dropped` had gone up by as many each time. Linux's driver keeps one frame for the next transfer, and
  drops it for the one behind where a transfer holds one alone; with room for two, none of 480. The 5 went back to 2.
- **A pin that a PHY has answers for the PHY.** Is there a PC at the other end of a USB cable? D+ and D- read through the
  GPIO with a pull one way and then the other would say, and read 1 with D+ driven to 0. With the PHY powered they are
  its own. Turned off first, the same four readings said "nobody", and a cable was asked for.
- **A server of ours answers at once, and a real one does not.** The guest with a network card of its own asked for an
  address and had it, on the host, in a millisecond, and on the board from a router never: "nobody gives one". The ring's
  counts, read through the probe, had frames both ways. Made to print what it received, the guest had an offer each
  time within 10 ms -- and its confirmation 2.04 s after asking for it, the router looking first whether the address is free,
  where the guest began again after 2.00 (and after 1, the first time, which hid the 2). RFC 2131 says four. Made of
  numbers of one's own, a time to wait is a guess at somebody else's.
- **A cache variable that did nothing does something the day that it is read.** What did virtio cost a board? 16 bytes of
  flash, said the two builds side by side: the one "without" had `EMU_VIRTIO=ON` in its cache since the day that it
  was made, from a default that no board had ever looked at. Turned off for real, 5.5 KB and 15 of RAM. And the
  host, where the option was to be believed, had never linked without it: three files called the devices whatever it said.
- **A check of what fits counts what was there when it was written.** The F746 with both of its virtio devices linked,
  started its network, answered pings and said, in the middle of its banner, "could not bring the cores up": the region
  table was one short, for the fifth time. `BOARD_REGIONS_FIT` had been made for the fourth and is an assertion at build
  time; it adds up the board's windows, the base regions and the frontend's, and the two virtio devices are none of
  those. What read as "the PC sees no USB device" was no guest at all, and the banner, which I had read for its lines
  about virtio and the network, had said so the whole time. They are in the sum now, and the sum failed to compile until the table
  was larger.
- **An answer is to the question that was asked, or to the next one.** A PC waits five seconds for a USB device's
  answer and then asks something else. The guest may have been about to answer: it has not read that there is a new
  request, and the controller, which has one endpoint for all of them, would send the old answer to the new question. Each
  request is numbered where it arrives, the answer carries the number, and one with an old number is given back
  undone. Writing the unit test found the half that the number does not cover by itself: a request that the
  controller has and that nobody has looked at is not numbered yet, so what has happened is asked first, each time.
- **A return value of somebody else's that says it failed has to get as far as somebody.** TinyEMU walks a chain of
  descriptors and copies; where a descriptor points at no memory its innermost copy returns -1, and the walker goes on and
  returns 0. Its own devices do not look at either. Ours did, and sent the PC the last transfer's bytes as if
  they had been the guest's. A test with a buffer at an address where there is nothing was written to see "failed", and
  saw "done".
- **The second frontend's option is not the only one that a host says no to.** Before writing half precision's multiply-adds
  I read what the translator does with the double ones, and it did nothing: the case takes the opcode, resolves the rounding
  mode, asks whether the host has a multiply-add, and reads three singles. The two bits that say "double" are beside
  the opcode and nobody looked. On x86-64 the answer to that question was no, "deliberately", so every suite, both
  fuzzers and 544 architecture tests ran the helper and agreed; on a board it was yes, and each operand, a
  double in a register, was no boxed single and so a NaN. Any C program of doubles that GCC contracts would have said
  so. isatest asks it now, and said seven times of seven on the F746. But the host is where it is asked every day: the
  backend does one now with what every x86-64 has. My first version used FMA3, and passed: this machine has none,
  the block was declined as before, and the mutant that put the bug back said "not found". The documentation
  said already that the Ivy Bridge has no FMA3.
- **A narrower arithmetic is the wider one, if it is rounded right.** Zfh was written the way the other two precisions
  are: SoftFloat has the functions, and there were sixteen of its files. It passed everything, and then the N6's row with
  the network and the vector floats would not link, by 1,184 bytes. My first thought was for what else
  could go. But a half widens to a single exactly, and the trouble with computing there is only that the result is
  rounded twice. If the first time it is not rounded but cut, and its last bit set when anything was lost, then the second
  rounding sees all that it has to. That holds in five modes and for the flags, and for the fused one, where "compute in the
  wider one and convert" is wrong without it. One case is not covered by cutting towards zero: x - x is -0 where the mode
  is downwards, so there the first step goes downwards too, and one is taken back from a negative result. The
  exact model of integers, written before for the other implementation, said yes to 9.4 million cases in the first run and no
  to each of the six ways I tried to break it. The two conversions that are only exact had nothing that looked at the flags an
  instruction before had left, which two of its mutants said.
- **What the interpreter inlines, a CSR makes longer.** The reading of CSRs is part of RV32's loop, since a guest's clock
  is one. Two cases more in that switch for Sstc, and the whole of `interp_run` came out 112 bytes longer with
  its registers dealt differently: 0.4% of CoreMark interpreted on the F746, for a guest that never reads
  one. Out of line it is 0.24%. The third form, no case at all and a question in the `default:`, makes the function shorter by 68
  bytes than the second and runs 0.4% slower. None of that could be said from the code.
- **A test for the JIT is asked for only where there is one.** The USB device's four tests were registered side by side, two
  of them with `--jit`, and passed in every build I had made. Two rows of the matrix have `-DEMU_JIT=OFF`; there the
  runner refuses the option, never opens its port, and the test said "connection refused" after five seconds, which
  reads as a fault of the network. It is what `board_argv` had done to the boards, and the same answer: the question
  is put behind `if(EMU_JIT)`.
- **A reset is not a start.** SYSRESETREQ was to begin the guest again, and the code that begins one was there: reset, boot,
  run. I asked the F746 first, 103 lines of what a program finds afterwards, and some were not what a start gives:
  the trace units had not been reset. TRCENA, the DWT's comparators, the ITM's ports, the lock that the
  program had opened, all stood, and CYCCNT had gone on counting; the manual says, register by register, that a power-on
  resets them and that a "Local reset" need not, which I had read as "a reset does". The DWT even has the reset itself
  in its stream, as an entry to exception 1. And a condition I had added to the run loop for two cores lived through its
  mutant: the frontend says of every core that it has stopped when one has asked, so that the line did nothing. It is gone.
- **A permission that is remembered is asked how far it goes.** The RP2350 says itself whose some addresses are, beside the
  core, and the core here remembers the last answer as wide as it holds, so as not to ask for each access. I put 18 faults in that
  table. The part's 62 new answers and a fuzzer with the datasheet's table in its reference found 13, and the four others that
  matter all made the remembered range too wide. An access in it goes straight to the bus; where the bus has nothing the long way
  is taken after all, and that one asks again. So a hole in the wall between the two states is seen only when there is memory on
  both sides of the line, and a part has no memory there. A test that reads the two bounds found each at once. And my first
  question to the part stopped it: with SAU_CTRL.ALLNS set to see what TT says, the program that asked was Non-secure memory
  itself, run by the Secure state.
- **A register may hold what happened to the part.** The M55's own registers were scanned once, to see which bits stay, and
  then asked again by the test that was to be kept. Two answers had changed: the address of its error record, which had
  taken 32 bits the first time, took none, and the register that says which records have an error read 1. The N6 had
  found a real error in its memory between the two runs, as it may in RAM that nobody has written, and a record that holds an
  error keeps its address. The banks beside it hold such errors since longer. The test clears the record before each
  question and prints of the banks only what it has written itself, and even so the harness said "r4 is not zero"
  in a mask of the registers, from the value read before. And one thing I had not asked and had written
  down as if I had: that a byte written to those registers is ignored. It zeroes the rest of the word.
- **A name in a table of events is not what is counted.** The names of the M55's performance events read as their own
  definition. The part was asked first, an instruction or a few at a time, 1,082 questions, and among the answers: POP
  into the pc is a return where its condition skips it, and where it returns only if two other registers came with it; VMLA is no multiply-accumulate; a gather
  that writes its addresses back is no load. A model written from the names would have had each of them wrong, and a test
  written beside it would have agreed.
- **A count beside the one in question is a question too.** 290 of 1,136 mutants of the M55's performance counters lived
  through 939 questions put to the part and the unit tests. Most of them were the addresses of unaligned accesses, which a
  hundred more questions settled, all answered as the emulator did. What was wrong was found by something else: to check
  one line that only the Secure state reaches, VSCCLRM's, the loads were counted as well in a test that runs the whole
  harness, and the part had three more a run than we had, and one more an exception. It was the harness's own POP, of
  nine registers: with two others beside the pc it counts as a load and as a return, with one it does not, and every list
  that I had asked had been as short as could be written. A long stretch of ordinary code, counted by both, asks what
  nobody thought of.
- **Right on both backends may be stepped on both.** The scalar floating point was put into translated code, and a guest of 160
  random blocks printed the same lines from the interpreter, from the JIT and from two boards. A script then read what the
  translator itself had counted, and two things were not translated at all. On the M55 each IT block with a double in it was
  given back, 518 times where the M33's had 3: an IT block is decoded by a function of its own, and that one knew no doubles.
  And a program built for the M33 had each of its instructions stepped when it was run on the M55: it writes FPSCR as an M33 has
  it, which leaves LTPSIZE at 0, and I had lowered where it was 4. Nothing that a guest prints can say so. The script is a test
  now, with the list of what may be stepped (`fp-lowered.py`), and in the fuzzer a call for an instruction that the unit
  has is a difference on a Cortex-M.
- **To run an instruction is more than to ask whether it runs.** The translator asks the interpreter which encodings are
  instructions, by running each once and putting the registers back. For VMRS of ARMv8.1-M's other registers that was not enough:
  to read one of them changes CONTROL. What is asked in that way is only what touches the registers that are put back.
- **A reference that ran out of time agrees with all that do.** `mutate-file.py` compares what a guest prints under each mutant with what it
  prints under none. Its limit was a fixed one, the new guest took longer, and the unbroken run had printed nothing that was
  kept, as each mutant's: all of them "survived". It gives the unbroken file ten minutes and stops if that is not enough, and a
  mutant five times what that one took.
- **A generator and its reader drift apart in silence.** The inputs for the guest's floating point are written by a script that has
  to know how many bytes the fuzzer takes for each instruction, and for one kind it wrote one too few. From there on each input was
  read as something else. Three replays said "clean", on the emulated Cortex-Ms and on the F746, and 83 of 385 mutants of the
  lowering lived, which I had begun to explain one by one. What showed it was a count of what an input has in it once it
  has been read: two and a half instructions of the thirty that the script had drawn. With the bytes right the same replays were
  asked again, and were clean again, which says that the code was right and the first answer nothing.
- **What a host has not, it can still call.** The vector instructions of an ARMv8.1-M guest are run as themselves on the N6, and
  x86-64 first answered that it could not lower them, so that no host test met the frontend's half of it. The first seed on
  the board found that a VPT was emitted with its masks: the block takes its members apart and asks each with a predicate of its
  own, and the next instructions had two. x86-64 lowers the operation as a call of the interpreter's function now, and every seed
  of random blocks asks the frontend's half on the host, before it goes to the board.
- **The instruction itself is the smallest lowering.** What the IR has for vectors is 72 KB of the N6's image, for a guest
  that has other registers, other tails and other rules for a float. For the one guest whose instructions the host has, the
  operation is its encoding with other register numbers. It was faster, 0.56 s for 2.24, and it had nothing to get wrong about
  what is computed, and with the IR's vectors gone from that image there was room for the trace units that had been left out
  for 1.2 KB. And each half of it was found by asking the profile again, not by going on with the list: after
  the arithmetic, 14% of the time was translated code and most of the rest the accesses, which I had put last.
- **A handler that steps over an instruction has to know which.** To ask for accesses that are refused, the random blocks use an
  address where there is nothing, and the handler goes on behind the access. For a store that is the wrong place: its error comes
  when it is done, so what was stepped over was the next instruction, which put the address right again, and the one after, the count of
  a loop. Both backends ran that loop to the end of the run and agreed. Only loads go there now.


## The comparators of two more cores

The M33's and the M55's comparators of an access's address and value, 2027-01-02: asked of both parts first, 4,397 lines
of them, and then written ([trace.md](trace.md#their-dwts-comparators)).

- **A clock that the harness needs is the harness's to turn on.** The N6 answered every question with nothing. The trace
  units were on, as far as their registers said, and the same harness had been given the ETM's trace three days before. The
  part's trace has a clock of its own, `RCC_MISCENR.DBGEN`, which was off and which nothing of ours had ever turned on: it
  had worked because something else had. The harness turns it on by itself now.
- **What a part does at once is two to whoever counts one at a time.** The manual says a range of pcs is told at the first
  instruction that is executed in it, and both parts told two. It was not a second rule: the two instructions had been issued
  together. With an ISB between them, or a range of one instruction, the answers are the manual's, and the model that had been
  about to grow a special case has none.
- **A question that is asked too fast is answered in part.** The first answers lost packets where an LDM of four or a floating-point frame had each
  word told, and the part puts an Overflow there. The questions were made to ask less at once and to wait, and not the
  comparison to forgive.
- **A deduction is a hypothesis until something can refuse it.** 74 of 324 mutants of the lowering of Helium's accesses had
  lived through 2,000 replayed inputs. Two of them took a load of a register from the file out, and a store back. In the
  fuzzer's core those registers lay out of a VLDRW's reach, so that the lowering took its other way, by halves, and the
  first was never run. I wrote down that in the real core they are near, that every guest therefore takes a way no replay had
  ever tried, and that the other could go; and wrote the assertion that says so. It did not compile. The
  registers were 664 bytes from the core's start, behind the NVIC's arrays: the far way was the one that
  guests took, the replay had been right by accident, and it was the near one that nothing used. The registers went in front of the
  arrays, which makes one instruction of two at each vector written, and the far way went.
- **What is counted is counted where it happens.** The M55's performance counters have each comparator's match as an event. They asked the
  DWT before each instruction whether its pc matched, which was all that could match when they were written. The comparators of accesses came,
  the trace was right to the letter, and the counters stood at 0 for them; a look for the readers of "matched" found it, and two questions
  put to the part.
- **A reference to a manual is a claim like another.** The packets were said to be "appendix E's", which is where I remembered them; that chapter
  is the pseudocode's, and they are in F1.
- **What a unit has is asked of units that are not here.** `nat_has` says from three feature registers whether this host's FPU has an
  instruction, and 41 mutants of it lived through every replay on an emulated M33 and an M55: one has no doubles and the other
  has everything. The question is a function of the registers and the instruction, so it went into a file of its own, and a host asks it of 165
  instructions and of units that replay nothing here, a Cortex-M4's and one of doubles without all of the halves. The table is binutils', which was right
  about neither end: it lets a single-precision unit have VFMA.F64, and an FPv4 one VMAXNM and VCVTA, and the manual has both the other way.
- **A list of writers, for the third time.** Helium's tail is how many lanes the last turn of a loop has, and it is lr. The translator keeps it
  for a block's vectors, and each instruction that writes lr makes it forget, but for DLSTP and WLSTP, which are not looked for among the
  vectors of a loop since that is where a loop begins. Random programs put one there. It had been so since the
  loops were translated.
- **Entered is not run.** An exception whose handler cannot be fetched is entered, and the core locks up there. The ETM is told of
  instructions when a block ends, by where it stopped, and where it stopped was an address that no instruction of had run.


## A Cortex-M0+'s trace buffer

2027-01-02 ([trace.md](trace.md#the-cortex-m0s-trace-buffer)). There is no part to ask, so what it is held by is GdbTrace, whose reader was written
for boards, and its own packets, from which the whole program has to come out again.

- **A fuzzer's new configuration bits went through an old mask.** The buffer was given thirteen bits of the configuration word,
  two configurations for each seed and a program that turns it on and off in the middle of a block. 44,729 inputs agreed, and I wrote
  that down. Then none of six mutants was found, one of them letting a block go on behind the STR that turns the trace on. An M0+ has less than its siblings, and a line written for that when the core was made kept five bits
  of the word and dropped the rest, mine with them. Two things had said so all along: "0 touched a device", printed for a seed made to touch one seven
  times, and r7, which did not have the buffer's address. A figure that says how many were compared is not one that says what of.
- **Memory that the debugger sets up is not the program's to clear.** The guest's buffer was in `.bss`. GdbTrace set the trace up before the
  first instruction, the start-up code cleared what it had written by then, and a packet of zeros is a branch from 0 to 0. It is in
  `.noinit`.
- **Two counts that differ by a little differ by something.** SysTick and the packets were 63 instructions apart in a hundred
  thousand, and 63 was the number of SVCs: this core retires one, and its SysTick has no tick for it. The test adds them, and says why.


## Breakpoints and DebugMonitor

2027-01-02 ([frontend/armv7m.md](frontend/armv7m.md#breakpoints-and-debugmonitor)). Three boards answered 90 to 122 lines a suite, and both backends
give them all back. What was wrong after that was in what boards cannot be asked.

- **A question about a debugger cannot be put through one.** The suite waits until its probe has gone, by DHCSR.C_DEBUGEN, since with it there a
  BKPT halts and DebugMonitor has nothing. So the vector catches, C_HALT and a stop on the program's own breakpoint are the gdb stub's here, and no
  answer of a part holds them. Of 513 mutants 135 lived through the suites, 31 of them in the one function that says which of DEMCR's
  bits catches which fault. I read the manuals' table again beside it: a frame that the MPU refuses is VC_INTERR's alone, and I had it VC_MMERR's
  too; a stack limit's UsageFault is VC_INTERR's, and it was nobody's; and a vector that cannot be read is VC_INTERR's, and it was VC_HARDERR's. The
  table is in the code as a table now, and the test sets each status bit by itself and asks each of the eight.
- **A stop asked for by the last instruction of a slice.** C_HALT written there was cleared by the function that reports it, since the run had ended
  for another reason, and the program went on. A budget of a hundred instructions never showed it, one of two did at once.
- **DAUTHCTRL is not the program's to leave.** With the Secure state's debugging forbidden, the next probe is refused the Secure memory that it loads
  into, and neither the reset pin nor CDBGRSTREQ gives it back: on the STM32N6 it took the power, on the RP2350 the rescue. Before that was understood,
  four runs of the N6 said nothing for a reason of their own, its ST-LINK's serial port having gone mute.
- **A state that says "held" is the run loop's to set, not a register's.** To have the core stop after one event, the state was set from where
  the event was, and a DEMCR written by a program in translated code, outside that loop, held the core for good. It is set only while the loop that takes it
  back is running (`running`).
- **Waiting for a probe to go is two million turns, and the emulator has none.** Each suite took 9 s there, and as the tool of 500 mutants that is
  the whole time. In the emulator's image it waits 32; and the suite ended in a loop, run to its 400 million. 36 s for the seven became 5.
- **A line that reads what it has not set is about the run before.** The first line of the suite read the state of the M7's FPB lock: open, each
  time it was asked, until it was asked after the suite that closes it, which a reset does not undo. It is closed and opened by the question now.
- **A priority is two numbers, and the suite had used one.** Every question of "can DebugMonitor be taken here?" had PRIGROUP at 0, and a mutant without
  the mask lived. Asked with the two a subpriority apart, all three parts go by the group; so did the model, from the manual alone.
