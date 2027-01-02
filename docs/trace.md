# Trace units

A RISC-V trace peripheral, and the Cortex-Ms': the ETM and the units beside it of an M7,
an M33 and an M55, and the trace buffer of an M0+, which a debugger reads as a board's
([TODO.md](TODO.md) has what is left). They capture a guest's execution --
the instructions, the memory accesses. This page is the design, written before
the code, and the status of each stage.

## The documents

In `docs/riscv/`, as released:

| document | what it defines |
|---|---|
| `riscv-trace-spec-v2.1.pdf` | **E-Trace**, Efficient Trace for RISC-V 2.1: the encoder's packets (chapter 7), data trace (8), the reference algorithm (9), the parameters and their discovery (9.4), a decoder in pseudocode (10), worked examples with their packets (11, 12), and the extensions that supersede the support and format 1/2 packets (13, 14) |
| `RISC-V-Trace-Control-Interface.pdf` | **TCI** 1.0, ratified: the memory-mapped registers of an encoder (`trTeControl`, `trTeImpl`, `trTeInstFeatures`, ...), a RAM sink (`trRamControl`, `trRamStart`, `trRamLimit`, `trRamWP`), a funnel; a minimal implementation (11.1), reset and discovery (11.2), enabling and disabling (11.3) |
| `riscv-e-trace-encap-v1.0.pdf` | how a packet is framed in a sink: a header byte (length, flow, extend), an optional source ID and timestamp, the payload |
| `riscv-hart-trace-interface.pdf` | **RHTI** 1.0, ratified: the hart-to-encoder interface E-Trace 2.1 moved its signals to -- `itype`, `iretire`, ..., and `trigger[2:0]`, what Sdtrig's trace actions do and when (2.2.4) |

The ARM side has ETMv4's architecture specification, ETMv4.0 to 4.6
(`docs/arm/IHI0064H_b_etm_v4_architecture_specification.pdf`): the elements (chapter 5), the packets (6), the registers (7), examples
of trace (appendix A). The ETM-M7's Technical Reference Manual
([DDI0494](https://support.arm.com/documentation/ddi0494/d)) is web pages alone,
with no file to keep; what an M7's was built with is [in its own
registers](#what-the-m7s-was-built-with). The units beside it are in the
ARMv7-M manual (DDI 0403E: the ITM C1.7, the DWT C1.8, the TPIU C1.10, and
their packets, appendix D4) and in the Cortex-M7's
(`docs/arm/DDI0489F_cortex_m7_trm.pdf`, chapters 9 to 13). The frames in which
a TPIU puts two sources on one wire, 16 bytes with the source's number among
them, are CoreSight's
(`docs/arm/IHI0029G_coresight_v3_0_architecture_specification.pdf`, chapter
D4, with an example of one).

## RISC-V: E-Trace through the Trace Control Interface

**What the guest sees.** One trace encoder per hart and one RAM sink,
in the RV32 map beside the CLINT and the APLIC (`rv_memmap.h`):

```
0x0D00_0000 + 0x1000 n   trace encoder of hart n   TCI chapter 6
0x0D01_0000              RAM sink                  TCI chapter 7, SMEM mode:
                                                   packets written into guest
                                                   memory between trRamStart
                                                   and trRamLimit
```

A program -- or a debugger, through the same addresses -- discovers the
components by `trTeImpl`/`trRamImpl`, activates and enables them,
points the sink at a buffer in its own RAM, and sets `trTeInstTracing`.
The minimal implementation of TCI 11.1 is the target: what is WARL and
not implemented reads back as its one legal value, as a debugger
expects to discover it.

**The encoder** is the reference algorithm (E-Trace chapter 9) for a
single-retirement hart, with the parameters fixed and discoverable at
their defaults:

- instruction trace, and [data trace](#stage-3-data-trace) with
  `-DRV32_ETRACE_DATA=ON`; `iaddress_lsb_p` 1 (the C extension), `notime_p` and `nocontext_p` 1, no branch predictor, no
  jump target cache, no implicit return (`return_stack_size_p`,
  `call_counter_size_p` 0, so `irreport` always equals `updiscon`);
- formats 1 and 2 with `irdepth` zero bits wide, which is chapter 14's
  `irets` too, and chapter 7's support packet, which the reference
  decoder reads; chapter 13's Standard Support Packet, which supersedes
  it, with `-DRV32_ETRACE_STD_SUPPORT=ON`
  ([below](#the-standard-support-packet));
- sign-based compression of every packet, as chapter 7 recommends;
- framed by the encapsulation: one header byte, no source ID (one
  encoder a sink, `trTeSrcBits` 0), no timestamp;
- a resync by packet count (`trTeInstSyncMode` 1).

**Where it is fed from.** The hart-to-encoder interface (RHTI) is the
hart reporting each retired instruction with its type -- nothing, a
trap, a return from one, a branch taken or not, an uninferable jump --
its size and privilege, and a trap's cause and value. The interpreter
has all of it at retirement. An encoder that is tracing makes the hart
take one slow path (the `fetch_guard` pattern: one branch for every
feature off the fast path, CLAUDE.md's 9.3% rule), and that path calls
the encoder; an encoder that is not costs nothing.

**The JIT, in two stages.**

1. *Standing aside*: while any encoder is tracing, the hart's blocks do
   not run -- the dispatcher runs the interpreter, which feeds the
   encoder exactly. Correct and slow, and the reference the second
   stage is tested against.
2. *Translated code reporting*: a block built while tracing (its
   context says so, so untraced code is unchanged) reports each control
   transfer it makes -- a conditional branch's outcome, a jump's target
   -- and the encoder walks the static code from where the hart was to
   it, as the decoder does: the algorithm needs only branches,
   uninferable targets, traps and the instruction before each, all
   recoverable from the image. The two stages must emit the same
   packets for the same run. [Stage 2](#stage-2-translated-code-reporting)
   says what it became, and why the records are not buffered.

**Data trace** (a load's or store's address and value) is the "memory
accesses" of the request, and [the third stage](#stage-3-data-trace).
**Register values** have no E-Trace packet, a CSR's written value
excepted; what a debugger reconstructs from instruction and data trace
is the standard's answer, and the emulator's own `--trace` is there for
the rest.

**How it is checked.** The specification names reference
implementations of both ends, the Siemens models in its own repository
(`referenceFlow/`, BSD-2; `scripts/fetch-etrace-ref.sh` fetches them at
a pinned commit into `build/`, never into this tree), and they are the
oracle, as Spike is for instructions. `tests/trace/etrace_check.py` runs
a guest with `EMU_ETRACE_RHTI` set, so the encoder also logs the rows it
was fed (host builds only), and asks: does the reference encoder, fed
those rows, write the same packets -- header bits 6:5 aside, which the
encapsulation calls flow and the older reference flow uses for a
message type -- and does the reference decoder turn this encoder's
packets back into the rows' retired addresses? The packet layouts are
the ones the reference flow reads: formats 1 and 2 with `irdepth`, zero
bits wide here and so chapter 14's too, and chapter 7's support packet,
which chapter 13 deprecates (chapter 13's is checked against its table
and translated, [below](#the-standard-support-packet)). Then the usual:
mutants of the encoder, and the JIT's second stage against the first.

The rows follow the reference flow's convention for Spike's commit log:
a row per instruction at its fetch, its branch outcome from the next
pc; an exception on the instruction's own row, `iretire` 0 except for
`ecall` and `ebreak`; an interrupt as a row of its own, `iretire` 0, at
the address it interrupted; `mret` and `sret` as uninferable jumps
(itype 6), the one discontinuity the reference encoder reports at
`itype_width_p` 3. Under the JIT a store or an AMO that turns tracing
on or off ends its block there (stage 2), so the trace starts and stops
at the instruction after it, as interpreted. In stage 1 tracing turned
on from translated code started when control was next back in the
dispatcher -- the block and whatever it was chained to ran on as built
-- three instructions later in the `etrace` guest.

### Stage 1: what it does, and how it was checked

`rv_trace.c` is the encoder and the sink; the hart reports through
`rv_trace_fetch` (from the guarded fetch) and `rv_trace_trap` (from
`rv_hart_trap`), both cold and out of line. The `etrace` guest
(`tests/guest/etrace.c`) drives it as a debugger would and traces
branches both ways, calls and returns through registers, ecalls, an
illegal instruction, a software interrupt in the middle of a loop, and
a stretch of U-mode entered by `mret` and left by `ecall`: 3,598 rows,
243 packets, 1,008 bytes (the guest as it was then; stage 2 added to
it). `tests/trace/etrace_check.py` asks four things, and all four hold,
interpreted and under the JIT:

1. the reference encoder, fed the same rows, writes the same 243
   packets (header bits 6:5 aside);
2. the reference decoder turns them back into the rows' 3,597 retired
   addresses, in order;
3. every packet kind is there -- support, sync, trap, branch map,
   address (`f33 f30 f31 f1 f2`: 2, 15, 5, 119, 102);
4. the rows are a window of the interpreter's own per-instruction trace
   (a runner built `-DEMU_ENABLE_TRACE=ON`), exactly: nothing the hart
   ran is missing, nothing is invented.

ctest: `guest-etrace`, `guest-etrace-jit`, and `etrace-reference`
(labels `fast;oracle`), skipped -- not passed -- without the reference
flow. Fourteen deliberate defects, each run through the check: twelve
caught (the branch map's sense, a sync's branch bit, the resync count
never reset, the compression, a branch packet's address made full, the
updiscon bit, `mret` and `c.jr` as plain instructions, a branch's
outcome reversed, the final support packet, the privilege change, the
full branch map); the other two are conventions both encoders and the
decoder read alike -- `ecall` reported as not retired, and an interrupt
row's address, which only a trap straight after another trap packs.

Two things the first run taught. The reference decoder reads the
program through `objdump`'s text and knows no B extension (`sh2add`
stopped it), so the guest is built `rv32imac_zicsr`. And a timer
interrupt cannot land in a trace this short on the host, where `mtime`
moves between run slices: the guest raises a software interrupt (MSIP),
taken at the next instruction on the host and on a board alike.

**On the F746** the `etrace` guest's trace is byte for byte the host's,
interpreted and under the JIT (whose trace starts later, as above).
What it costs code that never traces, against 7306336: RV32 CoreMark
under the JIT 8.40 to 8.42 (+0.24%) and interpreted 96.69 to 97.03
(+0.35%), at both layouts, retired counts and CRCs the same; ITCM in
the default (network) firmware 16,248 to 16,296 bytes of 16,384. The
hart is the size it was: the two flags sit in padding, and with them
at the struct's end, and a pointer, the JIT was 0.48% slower. LTO had
inlined the hook into the interpreter's loop, 88 bytes past ITCM,
until it was marked cold.

### Stage 2: translated code reporting

**What a traced block does.** `rv_ir.c` reads `RV_ETRACE_ON` at
translation -- and `rv_jit_ctx_key` carries it as bit 43, so a block
built to report is entered only while tracing and one built not to only
while not. Such a block calls `rv_trace_jit(pc, v)` before each control
transfer: before a conditional branch's exit with the outcome (a
`SETCC` on the branch's own operands), before `jal`'s with its target,
before `jalr`'s with the computed one. Nothing else in the block
changes, and a block built while not tracing has not a byte more.

**What the encoder does with a report.** It walks the image from where
the hart was (`walk_pc`) to the report's pc, opening each instruction
as the interpreter's fetch hook would have -- reading it through the
current translation, so with the privilege it ran at -- and takes the
next pc from the report. Between reports the hart went straight on,
since every transfer reports: a block that ends at its length cap, at
a declined instruction or before a known entry says nothing, and the
next walk goes through. Three other things end a walk where they
happen:

- **an interpreted instruction**: the fetch hook walks up to it first;
- **a trap**: `rv_trace_trap` walks up to the trapping pc, and for an
  exception opens that instruction too, as the interpreter's fetch did
  before it raised the exception (where the fetch itself failed, the
  halfwords read 0 on both paths, and the row is the same);
- **tracing stopped by a store in a block**: the walk goes up to the
  store, which is opened and, as from the interpreter, never retired.

A walk only goes forwards, and not far: one that would go backwards or
further than 256 KB, or that steps over the pc it walks to, has lost
its place, counts it (`lost`) and makes no rows, and the next report
starts afresh. It was a count of instructions at first, and the first
mutant -- a branch's outcome reversed -- wrote 65,536 rows a report,
2.8 GB before the reference encoder had read them.

And two things say where the next walk begins (`rv_trace_resume`):
the end of a trap's entry, once the pc is the handler's -- a second
call in `rv_hart_trap`, because the walk before it must use the
privilege the trap is about to change -- and the JIT's `after_interp`,
once the interpreter has run.

**Where tracing starts and stops.** A store or an AMO that changes
`trTeControl`'s tracing ends its block at the instruction after it
(`ir_stop_after` in `rv_ir.c`: the helpers compare `etrace` before and
after the access, one load and a compare on a path that is already a
call): the block was built for the other state, and running on -- or
on through its chains, or through `emu_jit_ibtc` into a block built
to report -- would start the trace late or report into a stopped one.
The instruction completed, so pc moves past it and it is charged as
retired, a unit of the budget and `minstret`, its block's `RETIRE`
being skipped. So the trace starts and stops exactly where the
interpreter's does, and the three -- interpreted, stage 1 under the
JIT, stage 2 -- write the same rows and the same sink.

**The hold.** And tracing starts with `RV_ETRACE_HOLD`, which is
`jit_blocked`: the dispatcher interprets until `after_interp` says
where the hart is. Without it the dispatcher would enter a block built
to report straight after the store -- on the host, where the JIT
translates on first sight until its buffer first compacts, that is
the next dispatch -- and its first report would arrive with no walk to
make. It costs one interpreted instruction a start, and it covers the
writers that end no block: a debugger's write through the gdb stub,
between runs, and a vector store. A report that still finds the walk
unknown is counted as lost and starts the walk at itself.

**Why reports and not a buffer.** The design above had blocks append
records to a buffer the encoder drained between blocks. The IR has no
store to host memory -- an append is a helper call either way -- and a
drain later than the report would walk the image under whatever
translation and privilege the hart had by then: after an `mret`, a
trap, a `satp` write. Consumed as it arrives, a report walks exactly
what ran; there is nothing to flush before a trap, an interpreted
instruction or a register access, and no order to keep.

**How it was checked.** The `etrace` guest gained what a block can meet,
in loops hot enough to be translated: tracing started by a store in a
loop and stopped by an AMO in one (`te_in_loop`, `te_amo_loop`), then a
second session started by an AMO and stopped by a store, so each writer
starts one; a load at an address nothing answers on one iteration, in
the middle of its block, and a software interrupt raised by a block's
store -- with a CSR read after the store in the same `asm`, which the
translator declines, so the block ends there and the interrupt is
taken where the interpreter takes it (`work2`); and `spin()`, run before
tracing and again while tracing with no PMP write between, so a block
built not to report is there to be wrongly found. The guest's ecalls
and its illegal CSR access cannot test this: SYSTEM instructions are
declined, and their traps are always the interpreter's.

A host build logs each session's rows to a file of its own and prints a
summary line at each stop, counting what ended walks, so a run shows it
reached them: under the JIT, session 1's 9,785 rows are 9,439 walked
from 3,218 reports, its walks ended by 1 exception, 2 interrupts and a
stop; session 2's 1,981 are all walked; interpreted, every count is 0.
`etrace_check.py` checks each session -- the reference encoder writes
the same packets (303 and 28), the reference decoder recovers every
retired address, the rows are a window of the interpreter's own
per-instruction trace, session 2's after session 1's -- and with
`--jit` a fifth thing: the same guest with `EMU_ETRACE_STAND_ASIDE` set
(stage 1, host builds only) and without the JIT writes the same rows,
the same sink and the same retired count. Stage 2's trace is the
interpreter's, byte for byte. ctest `etrace-reference-jit` runs it, and
its pattern requires the walks to have met an exception, an interrupt
and a stop.

Twenty-two mutants, each one line of stage 2 broken, are all caught: the
branch outcome reversed, a not-taken successor at +4 for a compressed
branch, a jump's target ignored, an exception's instruction not opened
or an interrupt's opened, a stop that walks nothing or leaves its store
unopened, a resume that leaves the walk unknown or is never made (after
the interpreter, at a trap's entry), each of the three reports removed,
the context key without the tracing bit, no hold at a start, a
compressed branch's offset bit 5 misplaced, the fetch hook not catching
up, a store or an AMO that changes `trTeControl` not ending its block,
and that end not charged, not counted in `minstret`, or always 4 bytes
long. The context key, the hold and the AMO's end survived the first
versions of the guest, which gained `spin()` traced and untraced, and
the AMO-started second session, for them; and the reversed branch, the
first time, walked past every report into the image 65,536 rows at a
time and wrote 2.8 GB of log -- the walk is bounded since, and the check
stops at the first lost one.

On the F746 (2026-12-04) both backends write the host's 50-line sink
byte for byte and retire its 53,925 instructions; the JIT's run made
103 translations and interpreted 349 instructions, so the traced loops
ran translated.

**What it costs, and what it buys.** Code that never traces pays
nothing measurable: RV32 CoreMark on the F746 against stage 1 (1ed5be1),
under the JIT 8.41 to 8.41 and 8.42 to 8.41 at the two layouts,
interpreted 97.02 to 97.04 and 97.03 to 97.04, retired counts and CRCs
the same; the default (network) firmware's ITCM 16,296 to 16,328 bytes
of 16,384. Two placements had to be found first. The walk decoded a
compressed branch's offset with `rv_decode_expand_c`, which the
interpreter's loop inlines; given a second caller, LTO put `expand_q0`
out in flash and the interpreter was 14.8% slower at both layouts, until
the offset was decoded in place. And `rv_jit_count`, called once a block,
had moved 28 bytes to 4 mod 8 in ITCM: 0.36% under the JIT at five
layouts -- both `.text` pads, ITCM +32, `.bss` +64, guest RAM +32, and
the old tree with the trace unit's 32 new bytes added changed nothing --
until it was aligned to 8.

What it buys is less than the JIT's speed suggests. `etrace-long` (the
same guest, 1.9M instructions traced) costs the host 512.6M instructions
under stage 2, 630.2M under stage 1 and 675.0M interpreted, by callgrind:
1.23x fewer than stage 1. Translated code is 2-3% of stage 2's host
instructions and the trace unit about 90% -- `encode` 27%, the row
bookkeeping (`open_insn`, `retire`, `push`) 21%, the walk about 20%,
`emit` 6% -- so the reference algorithm, run row by row, was then the
cost of tracing, on both stages ([taken down since](#what-the-encoder-costs)).
The F746 said the same:
`etrace-long` traced is 362.37 host cycles a guest instruction under the
JIT and 444.91 interpreted (3.15 s and 3.86 s by the host's clock),
1.23x, the same 514-line sink as the host from both, and 1,907,119
retired by all three.

### What the encoder costs

Stage 2 left the reference algorithm as the cost of tracing. It was
chapter 9's flowchart as written: fifteen conditions computed for every
row, three 16-byte rows shifted down a pipeline, a loop a bit for each
packet field, and every step a call -- GCC compiled what only the cold
entry points reach as a chain of out-of-line functions. Nearly every row
sends nothing. What it is now:

- **One test for a quiet row.** Each row's class -- privilege,
  qualified, an exception or interrupt, an uninferable jump, a branch
  taken or not -- is a byte, and the last three rows' are a word
  (`win`), shifted as each row is pushed. A row sends nothing when the
  window holds one privilege and none of the classes the algorithm acts
  on, resync is not due and the branch map not full: a mask, a compare
  and two counters, each term one of `encode_slow`'s tests negated.
  Such a row changes nothing but the branch map. `trap_reported` is
  read only after an exception's row, never quiet; `updiscon` is read
  only at stop, and is false whenever a row is quiet, because the row
  after one that set it is an exception, at another privilege, or after
  the packet that made resync overdue -- never quiet itself.
- **A ring, not a pipeline.** Row k of a session is at `pipe[k & 3]`,
  the three the algorithm reads and the one being filled; each is
  written where it stays.
- **Packets a word at a time**: `put` ORs a field in at its offset, and
  `emit` sign-extends the payload from its last bit and keeps what lies
  below the highest bit that differs from it, plus one -- held to the
  bit-by-bit code it replaced on 4,000,000 random packets of every
  length from 1 to 127 bits.
- **The work in hot functions behind cold entry points.** The entry
  points stay cold, so the interpreter's loop and its trap path, which
  call them, are compiled as before; each hands its work to a hot,
  out-of-line function (`trace_fetch`, `trace_report`, `catch_up`) in
  which the row path inlines. The entry points made hot alone were worth
  1.0-1.4%.

`etrace-long` traced, against stage 2 as committed (1fa545d):

| | host instructions (callgrind) | F746, host cycles an instruction | F746, wall |
|---|---|---|---|
| interpreted | 637.5M to 485.7M (-23.8%) | 444.91 to 304.66 (-31.5%) | 3.86 to 2.64 s |
| under the JIT | 448.5M to 291.4M (-35.0%) | 362.37 to 221.34 (-38.9%) | 3.15 to 1.93 s |

The JIT is 1.38x the interpreter traced, where it was 1.23x. The
interpreter's own guarded path -- `fetch_check`, the compressed
expansion it repeats each time, the cold half of `interp_run` -- is now
most of an interpreted run's cost, and the walk and the row path most of
the JIT's: about 130 host instructions a walked row, spread across its
bookkeeping, since a walk averages two rows and a straight run of plain
rows has nothing to skip. Untraced code is unchanged: RV32 CoreMark
by callgrind +0.00% both ways; on the F746 against 1fa545d, under the
JIT 8.41 to 8.41 at both layouts and interpreted 97.04 to 97.03 at both,
retired counts and CRCs the same, the default firmware's ITCM 16,328
bytes as before.

**How it was checked**: the five checks on both backends, the F746's
sinks the host's on both, and 19 mutants of the new code through
`etrace_check.py --jit` -- each term of the quiet test made to accept a
row it should not, the branch map's bit, the class table, the ring's
slots, the packing's spill, its compression, its sign extension, the
walk left on after a fetch. Sixteen caught; three cannot change a
packet: the final branch packet read from either of two slots that hold
the same row at stop, a spill test off by one where no packet has a
field ending at bit 64 (the random packing check catches it), and a
clear of `updiscon` at stop, the argument above, which was then
removed. The privilege term survived the first run: privilege changes
at a trap, never quiet, or at an `mret`, which sends only with branches
pending, and the guest had none there; `to_user` runs three branches
before its `mret` now, and the mutant writes 303 packets where the
reference writes 304.

**Tried since, not kept (2026-12-04).** A `retire` that skips the push
and the encode for a plain row into a window of three plain rows at its
privilege -- the one case where the two change only the row count --
ran for 280,000 of etrace-long's 1.4 million rows, loops branching every
few instructions, and its test cost more than it saved: 492.7 to 497.9
million host instructions interpreted, 293.6 to 295.1 under the JIT.
Where a traced run goes now (callgrind on a `-g` build): interpreted,
the encoder 33% -- 125 host instructions a row, the quiet test 12, the
class window 10, the row's length and type 18, the call's frame 14, the
halfword reads 9 -- and the interpreter's guarded path 27%, with the
compressed expansion 6% and `fetch_check` 5%: on the host, GCC moves the
whole iteration after a taken guard into a cold copy of the loop.
Under the JIT the walk is 62% (`catch_up` 118 million and
`trace_report` 63 million of 294 million). What the F746 spends in each
wants a PC profile of a traced firmware (`-DEMU_PC_PROFILE`), not the
host's.

**The F746's profile, and a regression it found (2026-12-05).**
etrace-long traced, sampled a millisecond apart (2,839 samples
interpreted, 2,177 under the JIT):

| | interpreted | under the JIT |
|---|---|---|
| the encoder: the walk, the row path, the packets | 33% | 52% |
| the interpreter's loop, and its guarded fetch | 36%, 7% | 2% |
| translated code | -- | 4% |
| the console | 13% | 17% |

**The console is in every traced figure here.** The guest prints its
sink, 35.5 KB at 921,600 baud: 0.39 s of a 2.1-2.8 s run, the same on
both sides of every A/B above, so a percentage there understates the
change to the encoder by that much.

**The encoder ran from flash**, behind the M7's 4 KB I-cache. In ITCM
-- `catch_up`, `trace_fetch`, `trace_report` and `open_insn`, room made
by taking the C loop kernels out, which this guest never makes -- the
JIT's run was 6.0% faster (242.03 to 227.55 host cycles an instruction,
against a firmware with the kernels out alone) and the interpreter's
3.0% slower. Not kept then: the default firmware had 688 bytes of ITCM
free, and the walk is about a kilobyte. It is there now; the
interpreter's loss came back with it, and went once the entry point
joined it (below).

**Since 01d9402 the walk called `open_insn` once a row.** At 7be6f50,
where the 221.34 above was measured, `walk_one` was a function of its
own with `open_insn` inside it; the profile at HEAD had `catch_up` with
`walk_one` inside, calling `open_insn`. etrace-long under the JIT, by
commit, on the F746: 7be6f50 221.40, e824ad5 221.40, **01d9402 241.91**,
87bbabc 242.95. 01d9402 added Sdtrig's trace actions, and
`rv_trace_trigger` became a third caller of `open_insn` and of `retire`;
GCC for the M7 then chose otherwise, and x86-64's did not (+0.44% by
callgrind). The commit measured untraced CoreMark and the trace's bytes,
and nothing asked what tracing then cost.

Fixed: `open_insn` is inlined by force, and `walk_one` placed by host
(`WALK_ONE`) -- a function of its own on ARM, inlined on x86-64. Each
is the other's worse choice: inlined into `catch_up` and `trace_report`
on the M7, 230.79; out of line on x86-64, 5.8% more host instructions
under the JIT. And the notify bit left `push`: every row loaded its
trigger byte and ORed `CLS_NTF` into the window, for the one row in a
session that has it -- 1.1% of the host instructions interpreted, 1.8%
under the JIT. `rv_trace_trigger` retires the row it marks, with the
successor the next fetch or the trap would have given it, and puts the
bit into the window itself; two mutants (the bit left out, the row
left open) fail the reference checks on both backends.

On 7be6f50's guest, against 7be6f50: under the JIT on the F746 221.35
against 221.40; by callgrind -1.48% under the JIT and +0.44%
interpreted. Interpreted on the F746, 313.12 against 304.72 at the
default layout -- and 301.50 against 305.02 and 300.74 against 305.45
with `.text` moved 512 and 1,588 bytes: the new firmware follows the
layout and the old does not (`interp_run`'s registers moved with 01d9402's
fetch guard), and at two layouts of three the new one is faster.
Untraced, by callgrind: CoreMark +0.00% both ways, Dhrystone -0.00%
interpreted, +0.13% under the JIT (it reads the clock: 4 instructions
apart). With the CSR write also out of the interpreter's loop, as
committed ([jit/README.md](jit/README.md)), etrace-long's own guest
reads 218.97 under the JIT, and 308.99 and 299.47 interpreted with
`.text` at 0 and 512 bytes; the sinks are the host's on both backends.

**The walk in ITCM (2026-12-06).** With RV32's CSR write out of the
interpreter's loop the default firmware had 3,048 bytes of ITCM free,
and the walk -- `walk_one`, `catch_up`, `trace_report`, `trace_fetch`,
1,626 bytes -- went in, in a sub-section the linker scripts place after
everything else there (`EMU_HOT_TEXT_LATE`, emu_types.h), so that what
an untraced run fetches from ITCM keeps its address. That alone made the
JIT's run 3.6% faster and the interpreter's 0.6% *slower*, as the
experiment above had: a fresh PC profile had the 16-byte
`rv_trace_fetch` -- the cold entry point between the interpreter's loop
and the walk, left in flash -- at 3.1% of the interpreter's samples by
itself. ITCM is at 0 and flash 128 MB away, so every traced instruction
went through a veneer out to it and another back. Placed beside the
walk, still cold for its callers (`EMU_IN_HOT_TEXT_LATE`), with
`rv_trace_jit` and the JIT's `rv_ir_trace_helper`, on the F746:

| etrace-long, F746 | before | walk | walk and entries | |
|---|---|---|---|---|
| under the JIT | 218.98 | 211.06 | 205.31 | -6.2% |
| under the JIT, `.text` +512 | 217.97 | | 205.15 | -5.9% |
| interpreted | 309.04 | 311.02 | 292.60 | -5.3% |
| interpreted, `.text` +512 | 300.02 | | 289.24 | -3.6% |
| interpreted, ITCM +32 | 308.02 | | 290.47 | -5.7% |

Untraced RV32 CoreMark at `.text` 0 and 64: 8.41 and 8.41 under the JIT,
96.69 to 96.70 and 96.71 interpreted, retired counts and CRCs the same.
The default firmware's ITCM is 15,008 bytes of 16,384. On the N6, whose
M55 has a 32 KB I-cache, the same sub-section of its ITCM: traced under
the JIT 290.84 to 291.74 (+0.31%), interpreted 386.23 to 371.56 (-3.8%),
untraced CoreMark 11.85 to 11.83 and 119.17 to 117.63 -- one layout,
the N6 having no pad. A traced run there is mostly the console: 0.39 s
of a 0.93 s run. Every sink is the host's, on both boards and both
backends. On the host nothing changes: the attributes name a section
only where a platform has one, and the runner's `.text` is the same
byte for byte.

### The Standard Support Packet

Chapter 13 (Standard Support Packet v1.0, ratified) replaces chapter
7's support packet, whose option fields were each implementation's own,
with a fixed 42-bit layout that also carries what a self-hosted decoder
cannot discover: the optional modes, `time_width`, `f0s_width`, the
return stack, predictor and cache sizes, whether the Implicit Return and
MMA/CAS extensions are implemented. "If this extension is implemented,
the protocol version must be 2.1 or higher; if the protocol version is
2.1 or higher, this extension must be implemented."

`-DRV32_ETRACE_STD_SUPPORT=ON` sends it, and `trTeImpl` says protocol
2.1. **Which field values say 2.1 neither document gives**: chapter 2
of the same E-Trace 2.1, and its sources at the pinned commit, still
require `trTeProtocolMajor` 0 "to indicate this version (2.0.x)" and
`trTeProtocolMinor` 0, and the TCI defers to the protocol's
specification. Read here as Major 0, Minor 1 -- the 2.0.x numbering
carried on -- and to be changed if the specification says otherwise.
OFF by default, because the reference decoder reads chapter 7's form
only.

Every field is 0 here but `ienable` and `qual_status`: no optional mode,
no time, no return stack, predictor or cache, no data trace, resync on
(`trTeInstSyncMode` 1), `iret_ext` 0 (`irdepth`, zero bits wide). After
compression the two forms differ only where `encoder_mode` grew from one
bit to two: a start is `1f` in both, a stop `4f` in chapter 7's and
`8f 00` in chapter 13's.

**How it is checked.** No reference reads it, so `etrace_check.py
--std-support` reads each one from chapter 13's table -- every field
what this encoder can say, the bytes those fields compressed -- and
rewrites it in chapter 7's form, after which the reference encoder and
decoder check everything else as before; the guest prints `trTeImpl`
(`te=`), and the protocol must be 0.1 with the option and 0.0 without.
A host build takes `EMU_ETRACE_STD_SUPPORT=0` or `1` from the
environment over its own setting, so ctest `etrace-reference-std` and
the plain checks run both forms from one runner. Eight mutants --
`encoder_mode` a bit, `qual_status` not sent, the form never chosen,
`ienable` always set, the protocol in the major field, always 0.1,
never 0.1, the switch ignored -- all caught. A wrong width for any field
past `qual_status` cannot show: they are all 0, and compress away. On
the F746 a firmware built with the option writes the host's sink, byte
for byte.

### Sdtrig's trace actions

**What the documents say.** mcontrol's `action` (debug specification
1.0, table 5.4) has three values for trace: 2 trace-on, 3 trace-off,
4 trace-notify. The TCI (6.2.1, table 18) has on and off set and clear
`trTeInstTracing` while `trTeInstTrigEnable` -- `trTeControl` bit 11,
writable now -- is set, and notify, while tracing, report "the current
PC". RHTI 1.0 (2.2.4) says when: the hart signals them on `trigger[2:0]`
"on the same cycle as the instruction which caused the trigger is
retired"; tracing "starts from the oldest instruction retired in the
cycle that Trace-on is asserted, and stops following the newest
instruction retired in the cycle that Trace-off is asserted", so "if
tracing is enabled and trace-off occurs on the cycle before trace-on,
then tracing will continue unimpeded"; and "the trigger signals are
only considered when an instruction retires".

**What the emulator does** (`rv_trig.c`, `rv_trace_trigger`):

- `action` keeps 0, 2, 3 and 4. 1, entering debug mode, needs `dmode`
  and a debug module; it and 5 to 15 read back 0, as Spike's
  `legalize_action` has them (`probes/sdtrig-action.S`, held to Spike).
- A trace action fires whatever `mstatus.MIE` is. The reentrancy rule
  (debug specification 5.4) is the breakpoint's, which could overwrite
  its own handler's `mepc`; Spike's `allow_action` asks it of action 0
  alone. The guest traces with MIE clear.
- A match adds the action to `trig_fire`, a byte in `trig_active`'s
  padding (the hart is 18,112 bytes, as before). The next fetch
  (`rv_trig_fetch`, which took the execute check's place on the guarded
  fetch) gives it to the encoder: that is when the instruction is known
  to have retired. An exception drops it, since the instruction did not
  retire -- an `ecall`'s too, though E-Trace counts the `ecall` retired
  with its exception; an interrupt, taken between instructions, gives
  it first. While anything is armed or pending the JIT stands aside
  (`jit_blocked`), as it does for breakpoints.
- One instruction a cycle here, so: trace-on traces from the
  instruction that fired it, opened from the image as its fetch would
  have opened it, at the privilege it ran at. Trace-off retires its
  instruction as the last and holds the stop for one instruction, which
  either fires trace-on -- tracing goes on, nothing is sent -- or does
  not, and tracing stops with that one opened and never retired, as a
  store to `trTeControl` stops it. Both on one instruction while off:
  that one alone. A stop held when a trap comes is made before it, and
  the trap is not traced.
- Notify marks the row, and the algorithm's `er_n` reports it in a
  format 1 or 2 whose notify bit is not the address's top -- except
  straight after an uninferable discontinuity, which reports the row
  anyway: there 7.6.2's case 4 has the bit equal to the top
  ("subsequent executions with notify == address[MSB] (because they
  would have been reported anyway as a result of the JALR)"). That
  exception is a reading of the specification's prose; the reference
  encoder has the flag and never sets it.

**The end of a session, corrected.** Sessions that triggers stop end
where no session had before: at its only instruction, at a jump's
target, at a notification. The reference encoder's `close()`, which
`stop()` followed, encodes the last row and then always sends its
address again, with `ended_rep`. Where the last encode had just
reported that row, that is one address twice, and the reference
decoder, which steps before it compares, takes the second for another
arrival and follows the program to find it: from a one-instruction
session it ran on through the function's return, 4 addresses decoded
where 1 retired. 7.5.1 has the encoder "report the address of the
final traced instruction, and follow this with" the support packet,
`ended_ntr` when that report "would have been issued anyway because of
an uninferable PC discontinuity". So `stop()` sends the address only if
the last encode did not, and says `ended_ntr` after a report the
discontinuity made. The decoder needs that in 7.5.1's own example, a
loop's label reached in line and then again by a `jalr`, tracing
stopped there the second time (`trig_j`): with `ended_rep` it stops at
the first. Every session before these ends on a row nothing reported,
and is encoded as it was.

**How it is checked.** `tests/trace/etrace_ref.py` runs the reference
encoder unchanged but for the rows' `trigger` column, read as the
notify flag it already had (case 4's exception included), and for the
end above. The `etrace` guest adds six sessions that triggers start and
stop -- on an instruction, a store and a load; notifications in line
and at a `jalr`'s target; off then on at once; on and off at once; off
before an exception, before an interrupt, and at the loop's label the
second time -- two triggers that must start nothing (`trTeInstTrigEnable`
clear; a load that faults) and one disarmed by the next instruction
with its stop held. Beside the same packets and every retired address
decoded, `etrace_check.py` asks:

- that each trigger session's first and last decoded addresses -- the
  reference decoder's reading of the packets, not the rows -- are the
  labels the guest names, and that it carries the notifications the
  guest names: 5 in line and none at the `jalr`'s target, and 1 at
  another's end;
- the number of sessions: a refused trigger, or a trace-off that does
  not wait for the next instruction, makes one more;
- what `mcontrol` kept of actions 1, 2, 3, 4, 5 and 15 (0 2 3 4 0 0),
  and that `trTeInstTrigEnable` is still set at the end.

Twelve mutants, all caught: trace actions under the MIE rule, an
exception keeping them, an interrupt dropping them, no hold, the enable
ignored, trace-on from the next instruction, notify ignored, the end
reported twice, never `ended_ntr`, action 1 kept, a held stop not
keeping the fetch path armed -- which passed until the guest disarmed a
trigger with its stop held -- and the resumed walk not taken back,
which only `--jit` sees, where `rv_trace_resume` runs between slices.

**On the F746** the guest's sink is the host's, byte for byte, on both
backends. What it costs code that never arms a trigger, RV32 CoreMark
against 2f95a05 at two layouts: under the JIT 8.41 to 8.43 and 8.42
(+0.24%, +0.12%), interpreted 97.03 to 96.90 at both (-0.13%); retired
counts and CRCs the same.

Not done: the other trigger types that carry an action -- `icount`,
`itrigger`, `etrigger`, `tmexttrigger`; Sdtrig here is `mcontrol`
alone -- and the TCI's external trigger inputs and outputs. What the
actions do to data trace (`trTeDataTrigEnable`) is
[below](#what-triggers-do-to-it). Action 1 waits for a debug module. Nor is there a source
ID or a funnel, which bring several harts' traces to one sink: with
[several harts](frontend/rv32.md#more-than-one-hart) each has an encoder of its
own, at the same address, with its own buffer.

### Stage 3: data trace

`-DRV32_ETRACE_DATA=ON` gives the encoder data trace: `trTeDataControl` at
offset `0x010`, `trTeImpl` saying protocol 2.1, and a packet for each
access the hart makes while `trTeDataTracing` is set. OFF by default: the
instruction trace's packets gain a bit each (below), which the reference
decoder's own configuration has to know. A host runner has the code
whatever the option says, and takes `EMU_ETRACE_DATA=0` or `1` from the
environment over it, as for the Standard Support Packet; a firmware has it
only with the option.

**Whose packets.** E-Trace 2.1 has two sets: chapter 8's, and chapter 15's,
the ratified MMA and CAS extension, which supersedes them. Chapter 8 says
of itself that it does not do for a hart with Zcmp, Zacas or the vector
extension, whose instructions make several accesses or compare before they
write, and this hart has Zacas always and vectors by option: so chapter
15's, and `mmacas_ext` 1 in the support packet, which is then chapter 13's
(the older one has no field for any of this). The two sets hold the same
fields behind different formats, which is what lets the reference encoder
of chapter 8 check this one.

With data trace in the encoder every packet begins with a type bit: 0 for
the instruction trace's, 1 for the data trace's, "unified" as chapter 15
has it, whether or not data trace is on just then.

| `trTeDataControl` | here |
|---|---|
| `trTeDataImplemented` | 1 |
| `trTeDataTracing`, `trTeDataTrigEnable` | implemented |
| `trTeDataStallOrOverflow` | the overflow: the sink, full and told to stop, lost a data packet; cleared by a 1 written to it, by `trTeEnable` going from 0 to 1 and by a reset of the encoder |
| `trTeDataStallEna`, `trTeDataDrop`, `trTeDataDropEna` | 0: the sink takes a packet at once |
| `trTeDataNoValue`, `trTeDataNoAddr` | either; of both at once, the first is kept |
| `trTeDataAddrCompress` | none, or differential (any other value written reads back as that) |

What is reported, each access as the program made it: a load's value as
memory gave it and a store's as it was written; an atomic as one access,
the value that was there and the operand (`amocas.d`'s eight bytes, which
make `data_width_p` 64 without the D extension too); a compare-and-swap that failed
and a store-conditional that failed, as such; `fld` and `fsd` as one of
eight bytes; a vector load or store element by element and `cbo.zero` word
by word, as multiple memory accesses (MMA); and a CSR instruction, its
number, the value it had and the operand. An access that trapped is not
reported -- the elements a vector instruction completed before one that
trapped are.

**Compression.** With `trTeDataAddrCompress` set a packet's address goes
whole or as the difference from the last address of the same size, its
values whole, as an XOR with the last value of that size or as a
difference from it, "depending on whichever results in the most efficient
representation" (8.1.3). The encoder makes each form that is allowed and
sends the shortest, the least compressed of two as short. After a
synchronisation -- a support packet, or the instruction trace's format 3 --
the last ones are forgotten and the first of each size goes whole.

Four places where the document leaves a choice, and what was taken:

- an atomic's operand is compressed as its value is, which is what the
  tables and the reference encoder do, though 8.2.3 calls the field
  uncompressed;
- a CSR's number is always sent, and whole: no table is without it, so
  `trTeDataNoAddr` leaves it;
- a store-conditional that failed has a table without values alone, and has
  that layout whatever the options;
- a failed compare-and-swap, or store-conditional, with no address has no
  table: the packet ends where its address would begin.

#### What triggers do to it

`trTeDataTrigEnable` gives Sdtrig's trace-on and trace-off to data trace,
by the rules of [the instruction trace](#sdtrigs-trace-actions): it starts
with the instruction that fired trace-on and ends with the one that fired
trace-off, unless the next turns it on again. The access is made before the
instruction retires and its trigger is acted on, so while a trigger is
armed the hart's accesses are kept, up to 128 of an instruction, and
written or dropped once that is known. One exception is the standard's
(RHTI 2.4.1): an instruction that makes several accesses does not start a
trace, which begins with the next. Where one trigger moves both traces, one
support packet says so.

#### Translated code

Translated code stands aside while data trace is on, as in the first stage
of the instruction trace: it makes its loads and stores itself, and each
would need a call for its packet. On code traced for its instructions the
interpreter takes 1.4 times what translated code does on the F746
([what the encoder costs](#what-the-encoder-costs)), and a data packet costs
more than either, so there is little to win by it. A trace armed by a
trigger and not started runs translated, as it did.

**What it costs.** Nothing to a firmware built without the option: RV32
CoreMark on the F746 at 7.60 host cycles an instruction under the JIT,
before and after, and 96.48 to 96.50 interpreted. In a host runner, which has
the code, +0.06% of its host instructions interpreted and none under the
JIT. A traced access is some 800 host instructions on x86-64 (callgrind,
3,718 packets of `etrace-data.c`): up to four packets are made for the one
that is sent.

#### How it was checked

`tests/guest/etrace-data.c` makes every kind of access the hart has, at
every size, aligned and not, in eighteen sessions: each option of the
register, triggers that start and stop each trace, data trace turned on in
the middle of an instruction trace, and a sink too small.
`tests/trace/etrace_data_check.py` (ctest `etrace-data-spike`) decodes them
with a decoder written from chapter 15's tables, and holds them to four
others:

1. **Spike** runs the same image, and its commit log gives each access its
   address and what was stored; what was loaded, what an atomic found and
   what a CSR held come from the memory and registers kept from that log.
   4,433 accesses, the same in the same order.
2. **Every shorter form**: each packet is made again in every form the
   tables allow, and none is shorter (9,575 tried).
3. **Siemens' reference encoder** for chapter 8, in its uncompressed modes,
   given the accesses chapter 8 has: decoded, the same (1,485). Not in its
   compressed ones, where it marks the first packet of each size as
   compressed, against 8.1.3.
4. **The other backend**: the same bytes in the sink.

The instruction trace beside it is held to the reference flow as before
(ctest `etrace-reference-data`), its type bit taken off, and the support
packets are read field by field. On the F746 the guest prints what the host
does, byte for byte, on both backends.

Every line of the encoder's data trace was broken in turn against those
checks (780 mutants, 100 of them left, 21 of those in the
instruction trace's own trigger function, which it goes through). What the first run let live was mostly in the
check: that a support packet says something new, and how many there are;
that the instruction trace, too, starts where a trigger says; an XOR
against a value from before a synchronisation, which only values chosen to
make it shorter show; a sink's bytes in memory once the encoder is off.
Two lines were found to do nothing, and went; and three mutants of one
condition, which could not be false, stood over a mistake older than the
data trace: the instruction trace's own flag of a trace lost was cleared as
tracing started, where the TCI clears it as the encoder is enabled. A
configuration did as much: built without the D extension, `amocas.d` sent
its eight bytes in a field of four.

What none of this can see is a misreading of chapter 15 that both decoder
and encoder share where chapter 8 has no such packet: the atomics' layout
for a failed compare, the MMA formats and the CSRs'. Nor is a trigger's own
CSR's operand compared (42 accesses): on Spike the guest writes 0 there.

## ARMv7-M: the ETM

The M7's ETM is ETMv4 (ETM-M7), instruction trace only, its registers at
`0xE004_1000` in the PPB -- the frontend's own space, as the SCS is --
and its output through the TPIU to the trace pins: the M7 has no on-chip
trace buffer, and the emulated one has none either. Its sink is the host's end of
those pins ([stage 5](#stage-5-the-etm-and-the-formatter)).

### What the M7's was built with

Read through the probe from the F746 (2026-12-29), and decoded with 7.3 of
IHI0064:

| register | value | what it says |
|---|---|---|
| `TRCPIDR0`-`2` | `75`, `B9`, `0B` | Arm's part 975, revision 0 |
| `TRCIDR1` | `4100F400` | ETMv4.0 |
| `TRCIDR0` | `080006E1` | instruction trace, with conditional instructions traced as passed or failed, branch broadcast, cycle counts and a return stack; two events; a timestamp of 64 bits; **no data trace** |
| `TRCIDR2` | `00000004` | addresses of 32 bits; no context identifier; a cycle counter of 12 bits |
| `TRCIDR3` | `07090004` | Thread and Handler; it may stall the core; a fixed synchronization period; a cycle threshold of 4 or more |
| `TRCIDR4` | `00114000` | no address comparator of its own: four inputs from the DWT's; two pairs of resource selectors, one single-shot control |
| `TRCIDR5` | `90C70002` | two external inputs, one counter, no sequencer, a trace ID of 7 bits |
| `TRCIDR8`, `12` | 1, 1 | a speculation depth of 1, one conditional key |

So a guest's ETM traces its instructions. Data trace is a choice of who builds
an M7 (DDI 0489F, "ETM instruction and data trace"), and this one was built
without.

### The accesses: the DWT, through the ITM

The memory accesses of the request have a way of their own, which this part
does have, read the same day:

| unit | register | what it says |
|---|---|---|
| DWT | `DWT_CTRL` `40000001` | four comparators; trace packets, the cycle counter and the profiling counters all there |
| ITM | `ITM_TCR` `0` | there, and off |
| TPIU | `TYPE` `CA1` | the SWO in both of its codings, and the parallel port |
| FPB | `FP_CTRL` `10000081` | version 2, eight breakpoints, none on a literal |

A comparator matches an address, or a range by its mask, and an access there is
a packet of its value, with its address or the pc of what made it. The DWT also
samples the pc, and says when an exception is entered, left and returned to.
The ITM carries those beside the words that a program writes to its stimulus
ports, with timestamps; the TPIU puts them on the SWO, in its formatter's
frames when the ETM's are there too.

What this does not give is **the values of the registers**: nothing in an M7
traces one that is not stored. A guest can write it to a stimulus port.

**So the DWT, the ITM and the TPIU come first**: the ETM's packets leave by the
same TPIU, the comparators are the ETM's own inputs, and the SWO that the
ST-LINK reads is the oracle for both.

### Stage 4: the DWT, the ITM and the TPIU, and the pin

```sh
emu-host --gdb 1234 --swo 3344 program.elf
gdbtrace program.elf --remote 127.0.0.1:1234 --no-load \
         --swo 127.0.0.1:3344 --swo-config --cpu-hz 1000000
```

The three units are at their own addresses (`armv7m_tu.c`), for the guest to
set up or for a debugger, and `--swo` is their pin: with a number, a port of
localhost's on which the bytes are those a probe's server gives; with a name, a
file of them, which GdbTrace reads again by `--swo-file`. GdbTrace knows of no
emulator in this: it writes the registers it would write on a board. `--cpu-hz
1000000` is this emulator's clock, an instruction a microsecond.

| what | how it is made | the JIT |
|---|---|---|
| text and words on the stimulus ports | a store, from translated code too | runs |
| exceptions entered, left and returned to | by the core as it takes them | runs, without timestamps |
| the same with local timestamps | kept until the block has counted its instructions ([stage 6](#stage-6-translated-code-tells-the-etm)) | runs |
| values and addresses of a comparator's accesses, its matches | the core stepped an instruction at a time | stands aside |
| samples of the pc, a match of the cycle counter | the core stopped at each moment that counts | stands aside |

**The time is instructions retired**, as SysTick's is, so what a debugger shows
as a duration is a count of instructions. A block of translated code writes its
count down when it ends, so an access that needs the time -- `CYCCNT`, a
register being set up, a port whose words are stamped -- is refused once inside
of one, and the instruction made again with the count known
(`ARMV7M_X_AGAIN`). Both backends give the same bytes.

**Nothing is lost.** The part drops packets when its pin is slower than what is
said and puts an Overflow in their place; the emulator waits for whoever reads,
and the guest, whose clock is its instructions, does not see it. What leaves
before anybody has come is kept, up to a megabyte.

Not modelled: global timestamps; the DWT's counters of lost cycles, which are
storage and never overflow, an instruction being one cycle. What a comparator's
functions 4 to 7 ask for is a debug event, [DebugMonitor's or the
debugger's](frontend/armv7m.md#breakpoints-and-debugmonitor). A sample of a core asleep does not come, WFI ending at once.

**How it was checked.** The F746 first, before the emulator had a line of it:
`swo.c` sets the units up in 169 ways and OpenOCD has the ST-LINK read the pin.
Of its 856 lines three are answered otherwise here, on purpose and by name
(`run.py`'s `PERMITTED`): two of a core asleep, and one of a unit turned off
while it had packets waiting, which the part then sends when it is turned on
again. On both backends, ctest `armv7m-board-swo`. It is where the manual is
silent that the part was worth asking: a comparator sees the bytes of an access
that are in its first word and no others; several that match say one address
and one value between them, each from the lowest that asks; an exception's own
stacking is seen, with the pc of the last instruction before it.

**More than half of those lines came second**, and were what the mutants asked for: of 882
of `armv7m_tu.c`'s, 253 passed the first 384 lines. Put to the board, their
questions found five things that the emulator had wrong:

- a mask takes the low bits of the address or of the pc, and not the
  comparator's: with one of those bits set, or bit 0 of a pc, it matches nothing
  (72 lines of `address-masked`);
- a return says to where it goes *before* the pcs and values of the words it
  loads -- and after their addresses;
- a byte or a halfword written to a register of the units writes the word, the
  rest of it 0;
- `TPIU_CSPSR` takes 1, 2 or 4 pins and is 0 for any other;
- `TPIU_ITCTRL` has two bits.

What the board cannot say -- a time in instructions, what a debugger's own access
finds, functions 4 to 7 -- is `test_armv7m_tu`'s, by bytes written from the
manual.

Then GdbTrace itself (`tests/armv7m-swo/check.py`, ctest
`armv7m-swo-gdbtrace`, where it is installed), on a program that says how much
it does: 41 lines of text, 41 values of a variable and who wrote them, as many
interrupts as its handler counted, 2,000 instructions apart, and a function's
share of the samples, three times another's; live, and from a file. **A
duration it gives for an exception is not to be believed**: a local timestamp
is of the packets before it, and GdbTrace takes each packet's time from the
timestamp before, so handlers of 5 instructions read 65 on average. The bytes
have the 5, and a board's would be read the same way.

What it cost the firmware is [with the
interpreter's figures](frontend/armv7m.md#the-trace-units-cost).

### Stage 5: the ETM, and the formatter

```sh
emu-host --gdb 1234 --swo 3344 program.elf
gdbtrace program.elf --remote 127.0.0.1:1234 --no-load \
         --swo 127.0.0.1:3344 --etm-config --etm-port swo --etm-stall --cpu-hz 1000000

emu-host --gdb 1234 --trace-port 3344 program.elf
gdbtrace program.elf --remote 127.0.0.1:1234 --no-load \
         --trace 127.0.0.1:3344 --swo-config --etm-config --cpu-hz 1000000
```

The ETM is at its own address, the page behind the TPIU's (`armv7m_etm.c`), and says
every branch that is taken or not, every exception, and where each went: from
those and the program's image GdbTrace has the instructions, the calls, the
coverage and the times. `--swo` is the one pin that the ST-LINK reads;
`--trace-port` is the port of four, for which GdbTrace's option is `--trace`.

**The formatter** puts two streams on either: frames of 16 bytes, the ETM's and the
ITM's, each byte with its stream's number known (IHI 0029, chapter D4). So one
capture has the instructions, a program's text and a variable's values. On the pin
it is `TPIU_FFCR`'s to ask for, and without it the ETM's bytes go nowhere, as on the
part. The parallel port has it always, and a full synchronization in front of the
first frame and at each of the DWT's; the pin has none, an F746's never showing one.

**A stop is not the end of a trace.** The ETM holds up to 24 branches for one
packet, and a frame leaves when it is full: both stay as they are while a debugger
has the core stopped, which is what the part does, and what is behind them pushes
them out. GdbTrace knows (it turns the ETM off, and writes eight words to a
stimulus port); on the parallel port it does not, and the last instructions
are missing until more is run. Only when the program is over, at its last `BKPT`,
is the rest sent, padded. The first version sent it at every stop: a debugger with a
breakpoint set steps near it, each step had a frame to itself, 1.37 MB for
101 KB of trace, and GdbTrace, which finds where frames begin by the ITM's bytes in 64
of them, never found any.

**The clock is instructions**, one a cycle, so a cycle count in this trace counts
instructions, and nothing is ever lost: there is no Overflow packet, and
`TRCSTALLCTLR` has nothing to do. A timestamp is 0, the part's own answer. The JIT
stood aside while the ETM was on until
[stage 6](#stage-6-translated-code-tells-the-etm).

**How it was checked.** The F746 first again, whose ST-LINK reads the formatted pin:
`etm.c` asks 903 questions, and of its 2,357 lines 2,352 are the same from the board and
from the emulator, on both backends; the five others are
[permitted by name](#the-cortex-m33s-and-the-m55s) (ctest
`armv7m-board-etm`). The ST-LINK loses bytes of a capture now and then, a
line's or a hundred's, never the same ones: `run.py` is given another until one is
whole. What the manual leaves to the part, and it said:

- the first packets are a synchronization, the trace's parameters, "on" and an
  address of 32 bits with its context; and again after each 1,024 bytes;
- it speculates by one: a branch is certain when the next is there, or when a
  `Commit` says so at the end;
- its return stack is two deep, an exception empties it, and a call that is the first
  branch of a trace does not go in it, the trace's beginning or after a filter had it off
  (asked on 2026-12-30, for an M33's sake; the emulator had it go in);
- filtered, it goes on past the last instruction it was to trace, to the next branch or
  exception, taken or not: without one a reader could not tell how far the
  program went (IHI 0064's appendix D says why);
- an event is said behind the address that the branch before it went to, or that the
  trace begins at;
- an exception's type is its number up to 23 and `200H` more than the
  interrupt's above; one that is tail-chained comes from `FFFFFFFEH`;
- the FPU's registers put away late, for a handler that uses it, are an exception
  of their own, `19H`, which returns to where it was;
- its cycle counter has 12 bits, and a count that they do not hold is "not known";
- to a trace of conditional instructions a `PLD` or a `PLI` is no load;
- with `TRCTRACEIDR` at 0 nothing comes;
- its registers are not written while it is on.

**What is not the part's**, and is not compared: which atoms share a packet, and
where among them a cycle count, a timestamp, a synchronization or what came of a
conditional instruction falls, which on the part is a matter of its buffer and of
cycles (`etm.py` merges the atoms, and
`loosely` compares what a test of the time has and not where); that the M7, running
two instructions at once, has both where a comparator has one, so that a trace
begins or ends an instruction away from here (asked at each of 22 places: 18 of 44
windows of one instruction, and none of 22 of two); and that its single-shot
control acts one or two pairs behind its comparator, an instruction here.

What the part cannot be asked is held to IHI 0064 a byte at a time (`test_etm_*`,
`test_armv7m_tu.c`): how many instructions a count is of, here where a cycle is one,
and that each packet is the shortest that says it -- every pattern of up to seven
branches, and an address by each of its forms.
Broken a line at a time (`scripts/mutate-file.py`), the ETM's file is caught by one
or the other in 1,065 of 1,122 ways; the 57 left are sizes of arrays, loops a turn too
long over a table's end, values that nothing gives, and a few in stage 6's part that
another line does over again or that the fuzzer's inputs catch.

Then GdbTrace, headless (`tests/armv7m-swo/instructions.py`, in ctest
`armv7m-swo-gdbtrace`): the same program as stage 4's, by the pin, by the port and
from a file. It has every one of the 172,615 instructions that the emulator counted, none
unknown and no gap, up to the call that it stopped in; 86 interrupts, as many as
the handler counted; and each function's calls, as many as the program makes.

### Stage 6: translated code tells the ETM

An instruction trace is of branches: what is between two of them, a reader has from the
program. So a block translated while the ETM is on calls it at each
(`armv7m_etm_branch`, `armv7m_etm_atom`), by the kind of branch -- direct, with a
link, to an address from a register or from memory, an ISB, or one not taken --
and the ETM counts for itself what was run since the last, from there to here in the
program (`between`). A block is for that and for no other time: that the ETM is told is a
bit of its context (`ARMV7M_CTX_TRACED`), and a program nobody traces runs the
blocks it always had.

| while the ETM is on | the JIT |
|---|---|
| instructions, with or without cycle counts, timestamps, broadcast, the return stack | tells it |
| the DWT's packets of exceptions, with their times | tells it |
| conditional instructions traced as passed or failed | stands aside |
| an address or a data comparator of the DWT's: a window, an event | stands aside |
| an event or a filter that the ETM's counter decides, or an event that is always so | stands aside: there is something to say at each instruction |

**An exception's packet waits for its time.** Stage 4 had the core stepped as soon
as exceptions were stamped, a block not knowing the time before it ends. The packets
are kept now (`late_what`), eight of them, and said when the block has written its
count down. What a store to a stimulus port says is behind them.

**How it was checked.** `test_etm_in_blocks` runs every kind of branch 200 times under
each of seven sets of options, by the interpreter and by the JIT, and wants the same bytes, the
same count retired, and fewer than one instruction in 60 left to the interpreter. The
F746's answers and GdbTrace's reading, stages 4's and 5's, are replayed under the JIT as
before. And the fuzzer: `fuzz-armv7m-jit` turns the units on by a bit of its
configuration, with options drawn beside it, and holds the two traces to the same bytes, the ITM's and
the ETM's each by itself ([fuzzing.md](fuzzing.md#the-trace-of-the-cortex-ms)). It found three things,
two of them older than this stage and in nothing that a test had compared:

- an interrupt that the JIT's dispatcher takes, between two blocks, had its packet stamped
  one instruction early;
- the instruction before such an interrupt was told to the ETM twice, when the interpreter
  had made it;
- a lockup, at a pc that no branch went to, was told as a branch.

**What it is worth**: CoreMark, 11,144,365 instructions with the ETM on from the first
to the last, cycles counted and times given, is 8.35 G host instructions interpreted
(callgrind, x86-64) and 1.63 G translated: 750 an instruction and 146, 5.1 times fewer. Each
is 6.7 MB of trace. They are not the same bytes, and hold the same: 2,336,279 branches and
1,114 SysTicks, which translated code takes at its block's end, a few branches later.

**What it costs a guest that is not traced**: on the F746, CoreMark under the JIT is 10.00
cycles an instruction and was 9.96, at each of two layouts, with the same 492 translations and
the same 55,637,066 instructions; the 0.4% is not explained. Interpreted, nothing (135.79 and
135.81 before, 135.89 and 135.79 after, at the two layouts).

### The Cortex-M33's and the M55's

Both parts have one, and since 2026-12-30 so have the emulated cores: the same file
(`armv7m_etm.c`), with what the two do otherwise, and the DWT's comparators and the ITM
beside it. The questions put to the F746 were put to an RP2350's M33 and an STM32N657's M55,
and then those of `etm8.S`: when an exception that is let in comes, the Security Extension's
calls, and ARMv8.1-M's loops.

| | questions | lines | the same, to the letter | permitted, each by its exact answer |
|---|---|---|---|---|
| M7 | 903 | 2,357 | 2,352 | 5 |
| M33 | 1,057 | 2,851 | 2,739 | 112 |
| M55 | 1,183 | 3,230 | 3,199 | 31 |

by the interpreter and by translated code alike (ctest `armv7m-board-etm`,
`armv8m-tz-board-etm`, `armv81m-tz-board-etm`, and each `-jit`).

**A permitted line** is in `etm-permitted.txt` with what makes one answer of the other, and
the sum of the emulator's answer: that answer and no other passes, so what is permitted once
does not hide the next defect. `run.py` works the reason out of the two traces, and permits
nothing by itself. An exception that the part takes some instructions later (61 lines), two
instructions done at once with a window's edge between them (58), a synchronization where the
part's port asks for one (23), the same past a branch (4), the last of a trace lost with the
unit switched off (2).

Neither board has a wire for the trace. The program takes its own into
its memory and prints it: from the TPIU's FIFO by a DMA channel on the RP2350
(`rp2350_pin.c`), by the ETR on the N6 (`n6_pin.c`), both in the Secure state.

| register | M7 | M33 | M55 | |
|---|---|---|---|---|
| `TRCIDR1` | `4100F400` | `4100F422` | `4100F454` | ETMv4.0, v4.2, v4.5 |
| `TRCIDR0` | `080006E1` | `280006E1` | `280006E1` | `COMMOPT`: a cycle count has no number of commits in it |
| `TRCIDR3` | `07090004` | `0F090004` | `0F090004` | the trace can stall the core |
| `TRCIDR4` | `00114000` | `00114000` | `00118000` | four of the DWT's comparators, and eight |
| `TRCIDR5` | `90C70002` | `90C70004` | `90C70884` | more external inputs |
| `TRCIDR8` | 1 | 0 | 0 | they do not speculate |

They have the M7's packets, and they do these otherwise. Each is both parts', but where one is
named:

1. **Nothing is speculative**: no `spec` in the trace's parameters and no `Commit` packet. A
   reader that takes a cycle count for the M7's reads the count itself as a number of commits,
   and so did `etm.py` until it was told (`commits`).
2. **A trace begins an instruction later**: at the call behind the ISB that follows the
   ETM's being turned on, where the M7's begins at the ISB.
3. **An address in another mode is one packet**, 32 bits and the context, at each exception's
   entry and return. The M7 sends the address in its shortest form and the context behind it.
4. **After each ISB the context is said again**, though it is the same.
5. **The return stack lives through an exception**, where the M7's is emptied. It is two deep,
   and the first branch of a trace does not go in it, as there.
6. **The FPU's registers put away late are no exception**: the `19H` of the M7 is not there.
7. **Behind a filter, addresses keep their short forms**: the M7 says all of an address at
   each "on", these what has changed since the last.
8. **Conditional instructions**: the M55 sends a `Conditional Flush` (`43H`) behind the
   trace's parameters, the M33 and the M7 do not.
9. **An interrupt pended by a store, a DSB and an ISB** is taken behind the ISB by the M33,
   before it by the M55 and the M7.
10. **Their comparators are pairs**, the second being the end of what the first begins, and
    what the ETM hears is the second's: `etm.c`'s `watch()` has both kinds. What they say by
    themselves is [below](#their-dwts-comparators).

And what only they have:

11. **A loop's end is a branch** (M55): `LE` and `LETP` are direct branches, taken while there
    are turns left; `WLS` and `WLSTP` one that is taken where there are none; `DLS`, `LCTP`
    and the branch futures are none.
12. **A call into the other state, and the return from it, are branches like any other**: to an
    address, and to `FNC_RETURN` and then to where the caller goes on. Nothing in the trace
    says which state an address is of.
13. **BX, BLX, TBB and ISB are what they are whatever their should-be bits say**, which these
    two cores do not look at. The boards were not asked; the fuzzer was, the first time it ran.

**What an M55 refuses in an IT block** came of the same questions, an instruction there being
one that a trace of conditions tells of. Each of 740 words was put in one (`in-it.py`):
55 may be there, and the rest is UNDEFINED **where the condition does not hold too** -- all of
MVE but its moves of a register's lanes, half precision, `VSEL` and the rest of FP's
unconditional ones, `CSEL` and its kin, the loops but `LCTP`, `CSDB`
(`armv81m_not_in_it`). The emulator had run them. The M33 refuses none of the 34 it was asked.

**Translated code** tells the ETM as the M7's does ([stage 6](#stage-6-translated-code-tells-the-etm)),
and the loops and the return to the Secure state with it. A block that is traced stops where a
store of its own raises an exception that is taken at once: the rest of it would have come before,
which nobody could tell but a trace. That is the M7's too now, and four of its lines asked for it.

**What it costs a guest that is not traced**, on the F746, CoreMark, host cycles an
instruction, against 936e3026:

| | before | as first written | shipped |
|---|---|---|---|
| Cortex-M7, interpreted | 135.84 | 135.75 | 135.88 |
| Cortex-M33, interpreted | 146.00 | 204.84 | **150.16** |
| Cortex-M33 with TrustZone, interpreted | 164.00 | 165.59 | **161.96** |
| Cortex-M55, interpreted | 161.92 | 183.27 | **164.06** |
| Cortex-M7, under the JIT | 13.26 | 13.31 | 13.14 |
| Cortex-M33, under the JIT | 12.90 | 12.99 | 12.99 |
| Cortex-M55, under the JIT | 14.48 | -- | 14.55 |

None of the units' code runs there. What it had moved was the compiler's choice of what goes in
the run loop, and so in ITCM: `step` had been left in flash. The loop is a function of its own now
(`stretch`), with nothing in it of what is asked once a run, and that is what gave most of it back;
the M33's 2.8% is still there and is not explained to the end ([lessons.md](lessons.md#what-the-trace-cost-two-cores-that-had-none)).
The N6's firmware had no room for the units with ARMv8.1-M or with TrustZone until 2027-01-02, when
the vectors run as themselves left 72 KB of it ([stm32n6/README.md](stm32n6/README.md)).

**Four things that asking them needed**, none in a manual that was read:

- The RP2350's M33 waits for ever when `TRCSTALLCTLR` has it wait for the trace, though
  `TRCIDR3` says that it can; not even a reset let it go, until the probe had cleared the
  register. The two boards run without it, and lose nothing.
- The N6's trace has a clock of its own, off out of reset (`RCC_MISCENR.DBGEN`), which the probe's
  tools turn on: the harness does so itself now.
- The N6's debug logic is reset by no pin: a run cut short left a flush in progress, and
  then a core that the probe could not reach. `CDBGRSTREQ`, in the debug port, is what
  resets it (`scripts/n6-free.sh`).
- The N6's DTCM has to be written before it is read, and by whole words: the question that
  writes code into a buffer by halfwords stopped the core, or did not, by what had been there
  before. `n6_start.S` clears all of it now, and not `.bss` alone.

#### Their DWT's comparators

They are not the M7's registers (2027-01-02). `DWT_FUNCTIONn` has what is
compared (`MATCH`), what to do about it (`ACTION`) and how wide it is (`DATAVSIZE`), and two
comparators in a row make one thing between them: a range, whose end the second has, or a value
at an address, where the value is the second's. The manual leaves open how an instruction's
accesses are cut up and which of several matches is told, so the two parts were asked before the
emulator had a line of it: `swo8.c`, 1,812 lines of an RP2350's M33 and 2,585 of an STM32N657's
M55. **All of both are given back to the letter**, by either backend (ctest
`{armv8m,armv8m-tz,armv81m,armv81m-tz}-board-swo` and `-jit`). Where the two differ:

| | M33 | M55 |
|---|---|---|
| comparators | 4, of which 3 alone compares values | 8, of which 1 and 3 do. 4 to 7 set `MATCHED` and put nothing in the trace, and those told to give the value match nothing |
| an access | a piece of the bus: a store by naturally aligned pieces; a load by the byte, the aligned halfword or the whole word, read over for what is not aligned | up to 8 bytes: a word wherever it is, LDRD, two of an LDM from its first register, half a vector, two of a gather |
| the value told | the whole piece | the bytes that matched and no more, by the word; three are two packets |
| a value is compared | at each place of its own size in the piece | there too, but never for an access that starts at no such place; and under a mask (`DWT_VMASKn`) |
| "it matched", when an address and a value both say so | twice | once an access |
| a refused access | matches by its address, not by its value | a store matches; a load does not |
| a STREX that fails | not seen | seen, and its value told |

And what they have in common:

- An access has one packet of each kind at most, with the number of the lowest comparator that
  asks: the pc, "matched", the address, "matched" of a value, the value, in that order.
- An instruction that matches by its pc and its first access are one event.
- A pc told for the sake of a range, and an address, have the bytes in which they differ from the
  range's end: 1, 2 or 4. Any other pc has its four.
- A range of pcs is told at the first instruction executed in it, and again once it has been left.
  The parts tell the second instruction too where it is issued with the first, and here none is:
  the questions have an ISB between the two, or a range of one instruction.
- Both of a range have `DATAVSIZE` 0; both of a value at an address have the same, or neither matches.
- A value is compared byte by byte with the bytes of `DWT_COMPn` that have the same place in a word.
- An exception's frame is seen: its stores with the address that it returns to as their pc, its
  loads with the `EXC_RETURN`. The read of the vector table is not seen; a register of the PPB is.

`ACTION` 1 is [a debug event](frontend/armv7m.md#breakpoints-and-debugmonitor). The
M55's performance counters have its comparators' matches as events, of accesses too, one an
access (`pmu.c`'s `match-data`). While one watches, the core is run an instruction at a time, as
the M7's.

### The Cortex-M0+'s trace buffer

It has no ETM and no pin. What it may be built with is an MTB, which writes where the program
went into the guest's own RAM: two words each time the pc goes anywhere but to the next
instruction, where from and where to. Whoever has the code has every instruction of it. It is
emulated (2027-01-02, `armv6m_mtb.c`) from ARM DDI 0486B, at `0xF000_0000`, where NXP's Kinetis L
have theirs, and the ROM table that names it is two pages on: GdbTrace finds it there, as it does
on a part.

- All four registers: a buffer of 16 bytes to the whole of the RAM, going round
  (`MASTER.MASK`, `POSITION.WRAP`), and a watermark that stops the trace (`AUTOSTOP`) or the core
  (`AUTOHALT`).
- The bits that say why: the first packet since the trace was turned on, an exception's entry
  (from where it returns to) and its return, which is two packets, the second of them from the
  `EXC_RETURN`.
- **The core stops for a debugger alone**, the one that `--gdb` lets in: `HALTREQ` with nobody
  there stays set and stops nothing. So the run loop has a reason more to come back,
  `EMU_RUN_BREAKPOINT`, and a target's `debugged` hook is told who comes and goes
  ([gdb.md](gdb.md)).
- While it traces the core is run an instruction at a time and translated code stands aside. A
  guest that leaves it alone pays for a test at a run's start and at an exception's ends; what
  that is on a board is [in the frontend's page](frontend/armv6m.md#measured).

The packets are written through the guest's bus, so a packet over translated code discards it.

**There is no part behind it**, and this is one reading of one manual. What it leaves open, and
what is done here, is at the head of `armv6m_mtb.c`. What holds it:

| | |
|---|---|
| `test_armv6m_mtb.c` | each register and each packet that the manual describes; 300 programs of random branches and interrupts, whose every pc is rebuilt from the packets alone and compared with the same run untraced |
| ctest `armv6m-mtb-gdbtrace`, `-jit` | GdbTrace, whose reader of an MTB was written for boards, halting the core at each full buffer: as many instructions as the guest's SysTick counted, with no gap between two buffers |
| `guest-armv6m-mtb-both` | a program that reads its own trace, by both backends |
| `fuzz-armv6m-jit` | the buffer turned on and off by the program in the middle of a block, and by the configuration word ([fuzzing.md](fuzzing.md#the-trace-of-the-cortex-ms)) |

### The oracle

**The boards, through gdbtrace.** This page said until
2026-12-29 that no board could be asked: the Nucleo's ST-LINK carries SWO
alone, not the parallel trace port. gdbtrace's documentation has a way on
three of them, and the F746's is what stages 4 and 5 were held to:

| board | core | the way out |
|---|---|---|
| F746 | M7, ETMv4 | the SWO pin, the core stalled to the pin's rate (`--etm-port swo --etm-stall`) |
| N6 | M55, ETMv4.5 | the part's ETR, into a buffer in its RAM (`--etm-port etr`) |
| RP2350 | M33, ETMv4.2 | the TPIU's capture FIFO, emptied into RAM by a DMA channel (`--etm-port etr`) |

It decodes them itself, and holds its decoder to OpenCSD's. The F446's is ETMv3,
another protocol, and so is the L476RG's.

**GdbTrace on a Nucleo-L476RG** (2026-12-30; GdbTrace at `8c7b21b`, a Cortex-M4
r0p1 at 16 MHz, ETMv3.5 by the SWO pin). The F446's tests given to this board, the
acceptance, the faults and the semihosting, these two by both of OpenOCD's ways to
the ST-LINK: 35 pass and one is skipped, Keil's pack for the part not being here.
598,238 instructions were read back with no error of the decoder and no overflow;
665 calls of a function that goes round once more at each call were each counted
right; a range's trace is OpenCSD's, instruction for instruction. Counted,
conditional and watched stops were right too. What came of it:

- **a hardware breakpoint too many loses the target.** The core has six
  comparators: gdb answers `^running` to the resume and then, the server having
  refused the seventh, `^error` with the same number. The second answer was dropped,
  and the target, which had not moved, was shown running for good. Seen here, and
  nothing in it is this board's;
- the option bytes of an STM32L4 were not decoded, which it said;
- there was no configuration, example or test for the board.

All three are in GdbTrace since the same day (`16c45da`, `3837f29`): a refused resume
is a stop that says why, and the L4's option bytes are read as RM0351 has them (3.7.8
to 3.7.16), never written.

**GdbTrace on two boards that have no trace** (2026-12-30; GdbTrace at `3837f29`): an
STM32VLDISCOVERY, a Cortex-M3 r1p1 (STM32F100RB) behind an ST-LINK/V1, and a Nucleo-L031K6, a
Cortex-M0+ r0p1. Neither core has an ETM, an MTB or a pin for the ITM, and each part has 8 KB of
RAM. What is asked of an F072's M0 was asked of both, and the faults and the semihosting: 27
tests of the M3 pass and 31 of the M0+. Each board had its own program back after it, read and
compared. What came of it:

- **the RAM's log of the tasks was read after the RAM had been written over.** With no source
  of trace, the trace was never joined to the session, did not hear that the part had been
  programmed, and gave the tasks names from where the flash loader had been;
- **a breakpoint on the second half of a word does not stop where the first half has one**: this
  M3's FPB (version 1) compares words, and the two ask for one comparator to do both. Stopping on
  a fault is a breakpoint on each handler where the probe keeps no vector catch, and of two short
  handlers side by side the second stopped nothing, without a word. The M0+ does stop;
- an ST-LINK/V1 has no serial number that is text, does not drive NRST, and the kernel takes it
  for a disk: the configuration names it by its USB number and resets by the core;
- from a stop to the next is 0.22 s on the L031, whose link OpenOCD keeps at 240 kHz, against
  0.11 s on the F100, at 1 MHz: a breakpoint that only says something, and goes on, says it
  three times in 1.5 s there, where the test wanted five;
- a probe that is no longer plugged in was said to be another program's;
- the option bytes of an F1 and of an L0 were not decoded.

All of it is in GdbTrace since 2026-12-31 (`d0a477d`, `99e2791`, `8e6e45a`), each correction with
its test.

## Stages

| stage | what | status |
|---|---|---|
| 1 | RISC-V instruction trace: TCI encoder and RAM sink, the reference algorithm, the interpreter feeding it, the JIT standing aside | done, [below](#stage-1-what-it-does-and-how-it-was-checked) (2026-11-30) |
| 2 | RV32's translated code reporting its transfers, the encoder walking the image, against stage 1 | done, [above](#stage-2-translated-code-reporting) (2026-12-02) |
| -- | Sdtrig's trace actions, and the end of a session as 7.5.1 has it | done, [above](#sdtrigs-trace-actions) (2026-12-04) |
| 3 | RISC-V data trace: chapter 15's packets, the interpreter feeding it, the JIT standing aside | done, [above](#stage-3-data-trace) (2026-12-28) |
| 4 | ARMv7-M's DWT, ITM and TPIU: the accesses, the exceptions, the pc's samples and a program's own words | done, [above](#stage-4-the-dwt-the-itm-and-the-tpiu-and-the-pin) (2026-12-29) |
| 5 | ETMv4 for ARMv7-M: instruction trace, as the M7's own, and the TPIU's formatter; the JIT standing aside | done, [above](#stage-5-the-etm-and-the-formatter) (2026-12-29) |
| 6 | ARMv7-M's translated code telling the ETM of its branches | done, [above](#stage-6-translated-code-tells-the-etm) (2026-12-30) |
| -- | the Cortex-M33's and M55's units, and their DWT's comparators | done, [above](#the-cortex-m33s-and-the-m55s) (2027-01-02) |
| -- | the Cortex-M0+'s trace buffer | done, [above](#the-cortex-m0s-trace-buffer) (2027-01-02) |
