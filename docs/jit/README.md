# The JIT

Five documents:

- this one — the shared framework, the block model, and what the two
  emitters have in common
- [staleness.md](staleness.md) — what a translated block bakes in, and
  why every translate-time read of mutable guest state is a bug until
  proven otherwise
- [tuning.md](tuning.md) — the knobs, what each one is worth, and which
  workload can see it
- [floating-point.md](floating-point.md) — what goes to the host FPU,
  what goes to SoftFloat, and the NaN and flag rules that decide which
- [autovectorisation.md](autovectorisation.md) — guest scalar loops run
  by a kernel on the host's SIMD: the census that chose them, the two
  that are on and the two that did not pay

Emitter-specific notes live beside the code they describe:
[backend/thumb2.md](../backend/thumb2.md) and
[backend/x86_64.md](../backend/x86_64.md).

---

## The shape

A frontend never calls its interpreter directly; it goes through
[`emu_backend_t`](../../include/emu/emu_backend.h). `run` is budgeted
rather than free-running so a backend can execute a whole translated
block and report what it retired, and `invalidate` lets a guest's
"I rewrote code" and an image load discard translations.

Translation is a pipeline, not a switch statement per host:

```
frontend->translate()      guest instructions  ->  emu_ir
emu_ir_optimise()          the passes, host-independent
emu_ir_lower()             IR  ->  host code, per backend
```

| layer | owns | files |
|---|---|---|
| frontend | which guest instructions translate, and to what | `src/frontend/<isa>/<isa>_ir.c` |
| IR | the operations and the passes over them | `src/emu/emu_ir.c` |
| backend | how to spell an instruction, and the host ABI | `src/backend/thumb2/`, `src/backend/x86_64/` |
| framework | code buffer, block table, hash, chaining, compaction, dispatch, stats | `src/emu/emu_jit.c` |
| glue | binds a frontend to the host's emitter | `src/emu/emu_ir_jit.c` |

`src/backend/common/interp.c` is an IR *interpreter*, used as the
reference by `-DEMU_JIT_DIFF=ON`.

All five frontends — RV32, G4MH, ARMv7-M, PowerPC and the 68000 with
the 68020, the 68030 and the 68040 — have a translator,
and one macro in `emu_ir_jit.c` defines each one's backend for whichever
host is being built. **That macro is where a hook gets dropped**: it has
lost three at one time or another, `sync` and `after_interp` among them,
each invisible at both ends because the frontend saw its hook assigned
and the framework saw a NULL it is designed to tolerate. When a struct is
filled by a macro, grep the macro for every member of the struct.

The frontend states where its state lives, once, in `bind` —
`emu_jit_hot_t` then holds `pc`, `state`, `generation`, `context`,
`blocked` and `irq_pending` as *pointers*, not callbacks. That is not a
stylistic choice: as callbacks they cost 4.99M of the 7.03M host cycles
the framework added on a Cortex-M7, because the dispatch loop runs once
per block entry and an M7 cannot predict an indirect call.

A block is called with two arguments, the cpu and `emu_jit_block_arg`
-- a pointer the host backend chooses, for state every block needs and
none should pay bytes to materialise. Thumb-2's is the slow path all
its loads and stores share, kept in r11
([../backend/thumb2.md](../backend/thumb2.md#where-the-bytes-go));
x86-64 sets none and ignores it.

## What a frontend decides, per instruction

Three outcomes, and every frontend counts them:

- **lowered** to IR;
- **helper** — the interpreter's own single-instruction core, called
  from inside the block. A helper call is a translation; declining is
  not. Ending a block for an awkward instruction fragments hot code, and
  what is declined costs more than what is translated badly. A helper
  gets the cpu, two operands and, when the instruction's `aux` is
  non-zero, `aux` as a third argument (`emu_ir.h`) -- which is how
  PowerPC's FP helpers learn rd without unpacking anything;
- **declined** — the block ends and the interpreter runs the instruction
  from the dispatcher. Each frontend declines the instructions that
  change what a block may assume (a CSR write, an MSR write, a mode
  change), deliberately: it makes the interpreter fallback the one
  place that state can move, and so the one place the keys below have
  to be re-derived.

`emu_ir_can_lower` lets a frontend ask the host before emitting an
operation, and turn one the host lacks into a helper call. Two things
about it have bitten. It is worth nothing if the backend cannot emit the
fallback — Thumb-2 once declined `HELPER_TRAP` itself, so every "no"
cost the whole block. And **its default is an answer**: x86-64's says
no, and for a while did not name operations it lowers, so a frontend
sent them to the helper with every test passing; Thumb-2's says yes, and
has promised operations it refuses three times, which costs the block --
the last time CLMUL, and RV32 CoreMark under the JIT was 32% slower on
the F746 with every host suite green. So a backend reports each
refusal (`emu_ir_note_refused`), and one the query had promised is
counted: the run's `-- ir --` report prints it as `unkept`, with the
first operation's number in `emu_ir_op_t`, and `board-ab.sh` marks
that side of a row `UNKEPT`.

## Identity, validity and permission

Three different questions about an existing block, and conflating any
two of them has been measured:

| | question | what moves it | on a change |
|---|---|---|---|
| `context` | what is this block *for* | privilege, address space, FP unit on or off, rounding mode, encoding | blocks for every context coexist; the lookup simply finds another |
| `generation` | is anything still valid | PMP configuration, page tables, MPU registers | flush |
| `blocked` | may translated code run at all | Sdtrig | interpret until it clears |

Putting identity in the generation flushes the cache on every trap and
return: 129,293 flushes and 952,308 translations across one Linux boot,
which made the JIT slower than no JIT. The context is 64 bits, compared
exactly, and mixed into the hash. Details and the defects behind each
row are in [staleness.md](staleness.md).

## A budget is a floor, not a ceiling

A block backend may retire **more** than the budget it was given: it can
only stop between blocks. Any caller sizing the next slice as
`max_insn - total` will wrap when `total` passes the cap. Compare
`total >= max_insn`; never a budget that has to reach zero.

This was reachable only by the two riscv-tests that *depend* on the cap
to terminate, and was invisible for the life of the project because the
interpreter lands on the cap exactly.

## Three outcomes of a translation, not one

"Declined", "overflowed" and "cache full" are three different things and
collapsing any two of them is pathological:

- returning NULL for a block that overran the buffer, exactly as for one
  the translator declined, made the interpreter run one instruction and
  the same oversized block be translated and thrown away again — 957
  times in one CoreMark run, with translation reaching 65% of all host
  cycles;
- sharing a recovery path between "nothing translatable here" and "cache
  full" made every interpreted `div` flush the code cache.

A declined pc is **remembered** — keyed on pc and context, invalidated
by bumping an epoch on flush rather than by clearing a table — because
the second answer costs what the first did and is the first: 636.8M
translation attempts against 638.7M interpreted instructions in a Linux
boot, before. An overflow is not remembered; nothing is wrong with that
pc.

They are counted, not reasoned about. The stats line prints translations,
block entries, interpreted instructions, `declined` (and how many were
answered from memory) and `overflow`, and **that line is what proves a
pass means anything** — a backend that declines everything and falls
back passes every suite while proving nothing.

## Chaining, compaction and committed code

A block's exit to a constant target is emitted as a jump to the block's
own *unlinked* return -- its epilogue, with `EMU_JIT_RET_UNLINKED` set
in the count it returns -- and patched to land in the successor once
both exist and the edge has been taken (`EMU_JIT_MAX_CHAIN` exits per
block, four). **A link is made the second time an exit is followed**:
after translating a block the dispatcher forgets the one it came from,
since translating may have compacted, so the first traversal of an edge
translates and the second links.

**Four slots, and a block that stops without a jump exits to a
constant.** With two, a block whose conditional branches took both
left its own end unchained; and a block that stopped at its length cap,
before an instruction its translator declines or out of room, ended in
its last pc write and fell off its end to the dispatcher, constant
target and all. `pass_tail_exit` turns that last write into an exit
to the same constant, and the four slots cost nothing: an exit is a pc
and a 16-bit offset whose top bit says it is linked (`link_pc`,
`link_site`, `EMU_JIT_LINKED`), six bytes, so a block's entry stays
72. PowerPC Whetstone's five 64-instruction blocks in sqrtf and logf
had been 46,500 of its dispatches. Host block entries, before and
after (on top of the computed jumps' stub below):

| | before | after |
|---|---|---|
| RV32 CoreMark | 11,411 | 5,276 |
| ARMv7-M CoreMark | 209,482 | 87,256 |
| PowerPC CoreMark | 205,029 | 105,165 |
| PowerPC Whetstone | 116,253 | 71,872 |
| G4MH CoreMark | 351,541 | 177,767 |

Code grows 1-6% where the exits that used to fall to the epilogue now
carry a chained jump each (ARMv7-M CoreMark the most). On the F746,
host cycles an instruction, both layouts alike, the retired counts and
CRCs the same:

| | before | after | |
|---|---|---|---|
| RV32 CoreMark x120 | 12.50 | 10.78 | -13.8% |
| ARMv7-M CoreMark x200 | 15.52 | 13.60 | -12.4% |
| PowerPC CoreMark | 19.97 | 17.83 | -10.7% |
| G4MH CoreMark | 20.37 / 20.36 | 19.03 / 19.00 | -6.6%, -6.7% |
| PowerPC Whetstone | 34.69 | 29.24 | -15.7% (entries 346,375 to 81,348) |
| RV32 Whetstone | 26.34 | 26.08 | -1.0% |
| RV32 Dhrystone | 14.81 | 14.73 | |
| RV32 CoreMark x650 at 32 KB | 23.5 s | 20.9 s | valid, `crcfinal 0x25e3` |

**The dispatcher links only after a return that says so**, and then
searches the chain for the exit. It knows the block it called, not the
one that returned: when the first chained into others, the exit taken
may be a later block's, and linking only the called block's exits left
that later exit going through the dispatcher on every pass -- a G4MH
loop cut into three blocks dispatched each of them 92,000 times. So
`link_exit` asks the called block, then the blocks its linked exits
lead to, eight at most. Searched after every return, that cost about
550 host cycles a dispatch on the F746 and doubled RV32's and ARMv7-M's
CoreMark times, because nearly every return is a computed exit or a
chain that met the loop cap, with nothing to link. The flag costs six
bytes a block on Thumb-2 (`ORR.W`, `B` back to the tail) and the search
runs once or twice an edge: `links ... (missed N)` counts the searches
that found nothing. A link is made only within one context, and an
interrupt between the return and the next block forgets the block
(`test_chain_no_link_across_an_interrupt`). A chain never reaches the dispatcher, so each link carries the
same bound a self-loop does — `EMU_JIT_LOOP_CAP` retired instructions —
or nothing would check for a pending interrupt; an instruction that
must reach the dispatcher at once, as G4MH's EI must for what it
unmasks, exits to a target held in a value, which never chains -- and
is not marked a plain jump, so the stub below does not send it on.

### Computed jumps: the stub (`emu_jit_ibtc`)

**A return cannot be chained, and returns were most of the
dispatching.** On the host, the share of block entries that came back
through a computed exit -- a `jalr`, `blr`, `bx lr`, `jmp [lp]` -- was
200,168 of RV32 Dhrystone's 220,672, 201,063 of ARMv7-M's 241,530,
220,169 of PowerPC's 262,958, and 483,056 of G4MH CoreMark's 801,786.

So a translator marks the computed exits that are plain jumps
(`EMU_IR_EXIT_JUMP`: RV32's JALR; G4MH's JARL [reg1], JMP [reg1], JMP
disp32[reg1] and DISPOSE's return; PowerPC's `bclr` and `bcctr`;
ARMv7-M's interworking BX, POP and LDR pc, and TBB/TBH), and a backend
sends a chainable block's marked exit, its frame given back as a chained
exit's is, to a stub of its own: one per core on x86-64, in the memory
stubs' page; beside `t2_mem_stub` in ITCM on Thumb-2, reached through
a literal (r11 plus a constant until r11 took the RAM window's address). The stub hashes the target into a 64-entry table
(multiply, top six bits), compares the entry's pc with the target and
its context with the core's own -- read from the core's state, as the
dispatcher reads it, so a block that changed its context on the way out
finds nothing -- and the retired count with `EMU_JIT_LOOP_CAP`, as a
chained exit does. On a match it bumps the entry's block's hit count,
saturating, records the block, and jumps to its chain entry; otherwise
it returns as the block's tail would, and marks the table to be filled.

- **Opt in, never out.** Every computed exit meant "back to the
  dispatcher" before this existed, and some still must: G4MH's EI and
  ARMv7-M's ISB leave through one so that the interrupt they let in is
  taken before the next instruction, and ARMv7-M reads the pc back after
  the interpreter ran an instruction it cannot see into. Marked as jumps
  and sent on, EI's interrupt was taken a block late (test_g4mh's "EI
  four times").
- **Filled only after a miss.** The dispatcher fills the entry for the
  block it runs next after the stub's return said it missed. Filled at
  every dispatch, PowerPC CoreMark paid 362,586 fills for 85,851
  computed exits, and on the F746 a build whose PowerPC jumps were not
  even marked ran 6.8% slower (21.26 host cycles an instruction against
  19.91): the fill and the hash were calls out of the dispatcher.
- **Hit counts and the link search.** Compaction keeps blocks by the
  entries counted at lookup, and a block entered only from the stub
  would read as cold; the stub counts its entries too. And an unlinked
  exit in a block the stub entered is found only by a search starting
  there, so the dispatcher starts `link_exit` from the last such block.
- **Emptied wherever a block moves or goes**: a flush, a compaction, a
  retirement, an unchaining -- every empty entry aimed at the stub's own
  return, so even a false match only returns. And filled only for a
  block after the first of a call, so a caller running one block a call
  -- the gdb stub, unchained -- runs one block.

Host, after the change (block entries; the jumps the stub sent on):

| | entries before | after | sent on |
|---|---|---|---|
| RV32 Dhrystone | 220,672 | 70,611 | 190,049 |
| ARMv7-M CoreMark | 318,175 | 209,482 | 116,540 |
| PowerPC CoreMark | 286,144 | 205,029 | 82,645 |
| G4MH CoreMark | 801,783 | 351,543 | 458,907 |

On the F746 against 3ca1c74, host cycles an instruction under the JIT
at two `.text` layouts, the retired counts and CRCs the same:

| | before | after | |
|---|---|---|---|
| RV32 CoreMark x120 | 13.10 / 13.11 | 12.50 / 12.50 | -4.6% |
| ARMv7-M CoreMark x200 | 16.60 / 16.72 | 15.53 / 15.52 | -6.5%, -7.2% |
| PowerPC CoreMark | 20.06 / 20.06 | 19.97 / 19.97 | -0.45% |
| G4MH CoreMark | 22.00 / 22.02 | 20.37 / 20.36 | -7.4%, -7.5% |
| RV32 Dhrystone | 16.21 | 14.78 | -8.8% (entries 220,674 to 70,616) |
| ARMv7-M Dhrystone | 21.65 | 20.32 | -6.1% |
| PowerPC Whetstone | 35.01 | 34.69 | -0.9% |
| RV32 Whetstone | 26.86 | 26.35 | -1.9% |

CoreMark x650 at 32 KB, the run that compacts, 23.5 s and valid
(`crcfinal 0x25e3`), 1,115,988 jumps sent on.

The stats line reports it at the end of `blk entr` (`ibtc N`), and the
fuzzers' summary as "computed jumps sent on". No fuzzer's random words
reached it once filling waited for a miss; a seed in each frontend's
directory (`calls-and-returns`) does, and `returns-sharing-a-slot.S` puts two
return sites in one entry, which is the only way a stub that skipped
the pc compare shows. `isbpend.S` (`guest-armv7m-isbpend-both`) holds
ARMv7-M's ISB to the dispatcher; the fuzzers cannot, since they set
aside every run whose interrupt may land at different places.

An interrupt the dispatcher takes is counted as a retired instruction
only where the frontend's interpreter counts one: RV32's and PowerPC's
do, ARMv7-M's and G4MH's do not (`emu_ir_frontend_t::irq_not_retired`).
It was counted for all four, and ARMv7-M CoreMark retired 1,114 more
under the JIT than interpreted, a SysTick each.

**A block is charged what its interpreter would have charged**: what it
retired, plus what its helpers spent beside that
(`emu_jit_hot_t::charged`), and one when both are nothing. The budget's
units are the run's total -- `emu-result retired=`, the instruction cap,
a guest clock that counts instructions -- and the interpreters charge
more than a block returns in two places. RV32's, PowerPC's and G4MH's
charge an exception one unit, which is how a fault that faults again
still ends a slice; a block that trapped partway returned only the
instructions before the trap. And ARMv7-M's store with an imprecise bus
error retires, counted by the helper that re-runs it after its block
stopped before it. The architectural counts (`retired` in each core)
always agreed, which is why nothing compared these: G4MH's mmiobench,
once its refused stores were stepped over instead of halting, retired
1,344,477 interpreted and 1,344,461 under the JIT, one short for each,
and ARMv7-M's the same 16; RV32 and PowerPC guests stepping over 100
faulting loads 98 and 100 short (`test_block_charged_its_helpers`,
`test_refused_store_stepped_over`). Each frontend bumps its counter
where its helpers enter an exception, or finish an imprecise store;
interrupts are not counted there.

**And a block that retired nothing is charged one** -- the trap moved
the pc, and charging nothing would let a handler that faults at its own
vector spin the loop -- unless the frontend says nothing is safe
(`emu_jit_ops_t::fault_not_charged`). ARMv7-M does: its interpreter
charges a precise fault nothing, and a fault that cannot be taken locks
up. With the floor, a loop whose head is a faulting load retired 804
interpreted and 806 under the JIT, once for each time the dispatcher,
not a chain, entered that block; without it, 785 on both, and the run
that then points VTOR at a HardFault vector no region covers still
ends, in lockup (`guest-armv7m-faulthead-both`). Six minutes of
fuzz-armv7m-jit found nothing it lets spin.

**A translator may stop before a known entry** (`emu_jit_entry_known`):
during a translation, true for a pc a block begins at in the context
being translated, or did until compaction evicted it -- not one given up
on, which cannot be chained to. All four translators ask before every
instruction after the first, and end the block with a constant exit to
it; a third to two thirds of what ARMv7-M's and PowerPC's CoreMarks
translated at 96 KB had been a copy of code already in the buffer, and
both now fit, 42% and 35% faster on the F746. RV32's and G4MH's
CoreMarks fit their 64 KB, where the stop only splits blocks and costs
about 4%; at 32 KB it is worth 19% and 9%, and 45% to RV32's Whetstone
-- one rule, never slower than no stop on any row measured
([backend/thumb2.md](../backend/thumb2.md#what-a-block-shares-with-the-blocks-already-there)).
Counted as `entry stops` on the `blk entr` line.

When the buffer fills, or the table of blocks, `compact()` keeps the
blocks that have been looked up more than once, the hottest first, to
three quarters of either; slides them down, and drops the rest
([tuning.md](tuning.md#what-a-compaction-keeps)). **A
block entered through a chain is never looked up**, so it first gives
every block a linked exit leads to at least the count of the block
exiting to it (`EMU_JIT_CHAIN_HEAT`, on): without that the body of a
hot loop read as cold and was evicted while the block jumping into it
survived. Worth 6-7% and 11% of translations on the F746 at 96 KB; see
[tuning.md](tuning.md#retention-and-chained-blocks). Before
anything moves, **every chained exit is pointed back at its own
unlinked return**: a surviving block's jump otherwise lands in whatever
now occupies the bytes its successor had -- and pointed at the plain
tail instead, it would never say it was unlinked and never be linked
again.

That unlinking silently did nothing whenever the compaction was caused
by a translation *overflowing* the buffer — the hooks that rewrite
committed code went through the emitter's patcher, which refuses to
write while the overflow flag is up. It could only happen with a block
larger than the reserve, which means on a microcontroller and never on a
host; RV32 CoreMark at 120 iterations does not finish on the board when
built from the commit before the fix. The
account is in [backend/thumb2.md](../backend/thumb2.md); the rule is
that **a hook on committed code must not consult the emitter's state**,
and `test_overflow_compaction_unlinks` holds the framework to it with a
stub translator.

The hash is chained too, and has to be. The block table is far larger
than the live set, which makes one entry per bucket look adequate; a
collision instead makes the loser unreachable while it still holds its
code and its slot, so two hot blocks retranslate each other every time
round the loop.

### The loop cap, checked in translated code (`emu_jit_cap_state`)

A chain, or a block looping on itself, comes back to the dispatcher
once its count reaches `EMU_JIT_LOOP_CAP` (128), where interrupts are
taken, the budget, the state and the generation tested and the count
hook run. Counted by cause on the host, those returns were 85% of
PowerPC CoreMark's block entries and 79% of G4MH's; on the F746 the
dispatcher and the count hook were a fifth of PowerPC's run.

So past the cap the code asks first. A chained exit is `cmp r5, #128;
it hs; bl` to its block's trampoline (`ldr r12, =t2_cap_stub; bx r12`,
so lr still points into the block) and then the link as before; a
self-loop's back edge, once past the cap, stores the pc, gives back the
frame, calls the stub and takes the frame again. `t2_cap_stub` reads
the core's interrupt flag and comes back to the dispatcher if it is
set, or if the count with what it carried reaches `limit`; otherwise it
moves the count into `carried`, starts it at 0 and returns to go on.
The dispatcher sets `limit` before each block -- `EMU_JIT_CAP_OUTER`
(512), the call's budget, or the frontend's next timer, the nearest --
and adds `carried` back to what the block returns. The computed jumps'
stub makes the same check past the cap, out of line. x86-64 has the
same three sites, its stub in the page with the others. Resetting the
count is what makes it a check every 128 rather than at every exit past
the first, which cost RV32 CoreMark 25%: 3.5M checks for 30M
instructions.

Not everywhere:

- **A count hook that fires a timer** -- PowerPC's time base and its
  devices, ARMv7-M's SysTick -- is the timer (`count_events` in the
  target), and deferring it delayed PowerPC's watchdog enough for
  `guest-ppc-swt-jit` to fail. A frontend that says how far its next
  timer is (`count_horizon`: PowerPC's `ppc_jit_count_horizon`, from
  `ppc_cpu_clock_until`) bounds the limit by it, and a device that
  moves the deadline mid-block sets the interrupt flag already
  (`ppc_cpu_soc_changed`). ARMv7-M's is SysTick's next tick
  (`a7_count_horizon`), and every SCS write sets its flag (`scs_write`):
  a deadline moved sooner inside a chain is taken at most 80
  instructions late on both hosts, 380 without the flag (the nvic
  guest's `systick-*-late`).
- **A buffer under 64 KB** (`emu_jit_cap_min`): at 32 KB RV32 CoreMark
  x2000, which tips between two equilibria there
  ([tuning.md](tuning.md#a-long-run-at-32-kb-two-equilibria)), was 4.5%
  slower with it, and 10.5% with the checks counted as hits for
  compaction, which is not done. On the F446, whose default is 32 KB,
  turning this rule and the inline kernels' off made CoreMark x120 10%
  and x2000 31% slower.
- **A block that borrows FPSCR or MXCSR** leaves through its tail, so
  its self-loop returns as before; and a Thumb-2 block whose push is
  not r4-r11 and lr cannot take the stub's pop.

Where it lives matters as much: the stubs and the dispatcher's set-up go
in ITCM beside the dispatcher (`EMU_JIT_CAP_HOT`, decided at configure
after the platform's CMakeLists, not a cache option). In flash, RV32 and
PowerPC CoreMark gained 2.3% and 3.1%; in ITCM, as below. The F746's
16 KB also holds the interpreter, the dispatcher, the C loop kernels and,
with the network, the uploads' flash programming: the RV32 network
firmware -- the default build -- was 56 bytes past it and did not link
at ed0c41e, so it kept the check in flash until RV32's CSR write left
the interpreter's loop (`rv_csr_write`, `EMU_NOINLINE`, 2026-12-05):
`interp_run` 3.7 KB smaller, and that firmware's ITCM 13,336 bytes with
the check in -- 15,008 since E-Trace's walk joined it (docs/trace.md,
2026-12-06); G4MH's firmware, whose
CoreMark makes no kernel, moves its C kernels to flash instead
(`EMU_IR_KERNEL_HOT`) and has the check in ITCM, 11.96 to 11.76 (-1.7%).

| F746, CoreMark under the JIT, pad 0 / 64 | before | after | |
|---|---|---|---|
| RV32 | 8.91 / 8.90 | 8.40 / 8.40 | **-5.7% / -5.6%** |
| PowerPC | 10.24 / 10.23 | 9.63 / 9.63 | **-6.0% / -5.9%** |
| G4MH (in ITCM, its kernels out) | 12.36 / 12.36 | 11.76 / 11.76 | **-4.9% / -4.9%** |
| ARMv7-M (no check) | 10.03 / 10.03 | 10.15 / 10.16 | +1.2% / +1.3% |
| ARMv7-M, SysTick's next tick its horizon (2026-11-29) | 10.15 / 10.16 | 9.77 / 9.78 | **-3.74% / -3.74%** |

ARMv7-M's blocks are byte for byte the same and its dispatches do none
of the new work, yet it pays: main's ARMv7-M does not move with ITCM
shifted by 4 to 256 bytes (10.01-10.03), the new one is 10.15-10.16 at
every shift, and taking the set-up out of the dispatcher's loop made it
+1.8%; marking the two tests unlikely, -0.6% for it and +0.95% for
RV32. Profiled, it is the dispatcher's own time (403 samples to 483),
spread over the loop's loads rather than on the new lines -- the loop
changing shape -- and RV32 CoreMark
x2000 at 32 KB, where the check is off, pays the same 1.2% (24.20 to
24.50, the same 56,330 translations). ARMv7-M's went when it took the
check as well: `a7_count_horizon`, SysTick's next tick, is its outer
limit, and its CoreMark is 3.74% faster than with the check unused,
2.6% faster than before the check existed.

How it was checked, and what was not: the host suite, arch-test and
riscv-tests under the JIT, gdb-check and the four JIT fuzzers, clean;
on the F746 isatest and the four CoreMarks with their retired counts
and CRCs. The dispatcher forgetting `carried` fails
`guest-g4mh-mmiobench-both`. No host test sees the stub ignore the
interrupt flag -- nothing sets it mid-slice on one thread -- nor the
limit ignore the budget, which a correct chain overshoots by up to a
block past the 128 anyway; and on the board an interrupt waits for the
run loop's slice whatever the chain does (`irqtest`'s latency).

**Both are held since 2026-12-24.** A guest can raise an interrupt for
itself in the middle of a chain, with a store to the CLINT's `msip`:
`isatest` does, in a loop that chains and in one of computed jumps, and
wants the handler within the cap's 128 instructions and a block. The chained
exits' stub ignoring the flag is 98 turns late there and the computed
jumps' 97. The limit is asked directly, by `test_cap_limit`: the budget,
the horizon, a device's events with no horizon and the small buffer each
decide it in turn, and leaving any one of them out fails it.

**RV32 x2000 at 32 KB still pays 1.2% for a check that is off there.** It
is the compiler's allocation of the dispatcher's loop, spread over its
loads of `hot`. A per-core flag with the set-up out of line made ARMv7-M
1.8% slower and RV32 and PowerPC two points worse; marking the two tests
unlikely gained ARMv7-M 0.6% and lost RV32 0.95%
(`wip/jit-cap-unlikely`). Left as it is.

## The passes

`emu_ir_optimise` runs, in order: dead flags, register traffic (a `GET`
of a register the block has just written becomes a move), constant
fusion into the immediate forms, **dead stores**, dead values, multiply-
accumulate fusion, **retirement merging**, and a use count the backends
read. They are
host-independent by construction, and they see the guest only through
`emu_ir_target_t` — which matters, because a pass that rewrites the IR
has to honour every guest invariant the lowerings do. `pass_reg_traffic`
once forwarded a value "written" to RISC-V's `x0`; all three consumers
of the IR then faithfully compiled a guest reading its own discarded
result, and the differential checker agreed with all of them.

**A load or store can be predicated**, and the branch round it lives
*inside* the one IR instruction (`emu_ir_mem_if`: the predicate is the
`c` operand). A guest whose conditional instructions include memory
accesses -- ARMv7-M in an IT block -- cannot compute-then-select an
access the way it does everything else under a condition: the access
can fault, and a read can change a device. Making it a branch inside
the instruction means no pass has to know there is control flow in a
block at all; the passes already walk `c` for the multiply-adds, and
the dead-value pass keeps every access whatever its predicate. Clear
means *no access* -- `test_lower_predicated_memory` uses an address the
target refuses, so an access the predicate failed to stop traps --
and a skipped load's result is unspecified, for the frontend to select
against the old value.

**An operation is removable only if it is on a list of pure ones.**
The dead-value pass deletes anything whose result nothing reads, and it
used to decide that from a list of operations *with* an effect --
everything else could go. `LOAD` was not on it. A load whose
destination was overwritten later in the same block, with no load,
store, helper or exit in between, was therefore deleted: it did not
fault, and on a device it did not *read* -- where reading is how an
interrupt is acknowledged or a flag cleared, and `(void)UART->DR;
return 0;` is how a driver says so. Under a JIT built so a guest can
drive real peripherals.

Nothing in the tree had that shape: ten guests emit byte-identical code
with loads removable and with loads kept, so the optimisation had never
once fired on one and the fix costs nothing. It was found by an
architecture test from a suite nobody had named
(`pmpsm_cfg_A_tor_zero`: `lw a4, 0(zero)`, then `a4` loaded with an
address), which passed interpreted and failed translated. The list is
of the pure operations now, so one nobody has considered is kept, and
`test_only_pure_ops_are_removable` offers every operation in the
enumeration unread. The floating-point operations that raise flags are
kept for the same reason with a different effect.

**The pc is a register, and `SETPC` is the store that writes it.**
Frontends emit one after every guest instruction, because the pc must be
right wherever a fault can be taken and saying so every time is the
version that cannot be got wrong. Measured by emitted bytes per IR
operation, that was 19.3% of RV32 CoreMark's code and 13% of PowerPC's.
The dead-store pass takes it now, with the observer list it already had
— a load, a store, the memory bit operations and both helper calls can
fault or read the pc — and three differences from a register, each with
a test that fails without it:

- `EXIT` writes the pc itself, so it is an overwrite, not only an
  observation;
- `EXIT_IF` is neither: taken it writes the pc, not taken it falls
  through, so the question passes through it unchanged;
- a guest register can *be* the pc (ARMv7-M's r15), so a `GET` of the
  register whose slot is `pc_offset` is an observer.

| | emitted before | after | |
|---|---|---|---|
| RV32 CoreMark, x86-64 | 202,724 bytes | 176,584 | −12.9% |
| PowerPC CoreMark, x86-64 | 405,008 | 364,352 | −10.0% |
| RV32 CoreMark on the F746, 2 iterations | 501,578 ticks | 425,239 | −15.2% |
| RV32 `bench` on the F746 | 413.3 cycles/insn | 199.5 | 2.07× |
| PowerPC CoreMark on the F746 | 472.1 cycles/insn | 393.4 | −16.7% |

`bench` gains far more than the bytes saved because it sits at the edge
of what a 32 KB cache holds: translations fell from 3,563 to 1,873.

**`RETIRE` is the guest's instruction count, and the same observers
read it.** One per guest instruction, as with `SETPC`, and each an add
on the host. The count is read only where the block can be left -- a
trap out of a load or a helper, an exit, the loop cap a back edge tests
-- so `pass_merge_retire` keeps one per stretch between observation
points with `imm` the number it absorbed (0 meaning 1, which is what
every frontend still emits). Which RETIRE of a stretch carries the sum
does not matter, since nothing between them reads it; carrying one
*across* an observer would, and `test_retire_not_merged_across_an_observer`
has a case per observer. The observer list is one predicate now,
`op_observes_state`, shared with the dead-store pass -- two copies of
it were two lists to drift apart.

On the F746 it was 11% of emitted code once the accesses had shrunk:
3,291 adds became 1,429 on CoreMark, 36.0 → 33.9 bytes a guest
instruction, x650 14.29 → 13.94 cycles an instruction at 96 KB and
117.63 → 115.24 at 32 KB. Retired counts under the JIT are what they
were, to the instruction.

**Which suite could see the rule broken was worth a run of its own.**
With the observers no longer keeping a `SETPC` alive, riscv-tests still
pass 77/77 under the JIT. `isatest` fails, the unit tests fail — and the
PowerPC system guest *passed*, because every fault it took was the first
instruction of a block, where the pc is right by construction. It takes
them two instructions in now.

## Floating point

One implementation, SoftFloat, reached from the interpreter and from the
JIT alike — with one bounded exception that had to earn it: the five
operations IEEE 754 specifies exactly are lowered to the host FPU, with
the NaN canonicalisation and the flag hand-over written out. Policy, the
table of what each backend answers, and the measurements are in
[floating-point.md](floating-point.md). Only the RV32 translator emits
the FP class; G4MH, ARMv7-M and PowerPC send every FP instruction to
their helpers.

## Reading a coverage number

Read `interp` against the retired count before believing a passing
suite. `isatest` under the JIT interprets 2,710 of 96,995 instructions
(2026-10-25), and retires the same count on x86-64, the F746 and the
F446.

It used to interpret a third of them on the board, because it arms PMP
early and everything after that went to the interpreter — which is why
three consecutive changes each produced a board run whose counters were
identical to the digit to the run before. The changes were fine; the
guest could not see them. **Identical counters are not "no regression",
they are "the code never ran"**, and before believing a null result,
check that the instrument can represent the difference.
