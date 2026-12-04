# Trace units

What [TODO.md](TODO.md) asks for, twice: a RISC-V trace peripheral and
an ARMv7-M ETM, each with "the trace buffer in the JIT", capturing a
guest's execution -- the instructions, the registers, the memory
accesses. This page is the design, written before the code, and the
status of each stage.

## The documents

In `docs/riscv/`, as released:

| document | what it defines |
|---|---|
| `riscv-trace-spec-v2.1.pdf` | **E-Trace**, Efficient Trace for RISC-V 2.1: the encoder's packets (chapter 7), data trace (8), the reference algorithm (9), the parameters and their discovery (9.4), a decoder in pseudocode (10), worked examples with their packets (11, 12), and the extensions that supersede the support and format 1/2 packets (13, 14) |
| `RISC-V-Trace-Control-Interface.pdf` | **TCI** 1.0, ratified: the memory-mapped registers of an encoder (`trTeControl`, `trTeImpl`, `trTeInstFeatures`, ...), a RAM sink (`trRamControl`, `trRamStart`, `trRamLimit`, `trRamWP`), a funnel; a minimal implementation (11.1), reset and discovery (11.2), enabling and disabling (11.3) |
| `riscv-e-trace-encap-v1.0.pdf` | how a packet is framed in a sink: a header byte (length, flow, extend), an optional source ID and timestamp, the payload |

The ARM side needs ETMv4's architecture specification (IHI0064) and the
Cortex-M7 TRM's ETM chapter; neither is in `docs/arm/` yet.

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

- instruction trace only at first; `iaddress_lsb_p` 1 (the C
  extension), `notime_p` and `nocontext_p` 1, no branch predictor, no
  jump target cache, no implicit return (`return_stack_size_p`,
  `call_counter_size_p` 0, so `irreport` always equals `updiscon`);
- packets in their current forms: the standard support packet (chapter
  13) and formats 1 and 2 with `irets` (chapter 14), which supersede the
  deprecated tables of chapter 7;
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

**Data trace** (E-Trace chapter 8: a load's or store's address and
value) is the "memory accesses" of the request, and a third stage.
**Register values** have no E-Trace packet; what a debugger reconstructs
from instruction and data trace is the standard's answer, and the
emulator's own `--trace` is there for the rest.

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
which chapter 13 deprecates. Then the usual: mutants of the encoder,
and the JIT's second stage against the first.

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
`emit` 6% -- so the reference algorithm, run row by row, is now the cost
of tracing, on both stages (docs/TODO.md). The F746 says the same:
`etrace-long` traced is 362.37 host cycles a guest instruction under the
JIT and 444.91 interpreted (3.15 s and 3.86 s by the host's clock),
1.23x, the same 514-line sink as the host from both, and 1,907,119
retired by all three.

## ARMv7-M: the ETM

The M7's ETM is ETMv4 (ETM-M7), instruction trace only, its registers at
`0xE004_1000` in the PPB -- the frontend's own space, as the SCS is --
and its output through the TPIU to the trace pins: the M7 has no on-chip
trace buffer. So the emulated one needs a sink the guest can read, a
CoreSight TMC in ETB mode at an address of the frontend's choosing, or a
host-side capture. The breakpoint unit (the FPB at `0xE000_2000`, the
"BPU" of the request) and the ETM's registers belong in the core's
state, as TODO.md says, and the trace stream is ETMv4's packets -- trace
info, trace on, addresses, atoms (E and N), exceptions -- from the same
retirement points as RISC-V's.

**The oracle is the open question.** The F746 has the real ETM, but its
Nucleo's ST-LINK carries SWO alone, not the parallel trace port, so the
board cannot be asked for an ETM capture without another probe; the
N6's Cortex-M55 is ETMv4 too, and whether its trace buffer can be read
through this probe is to be found out. Without a capture the
specification's own decoding rules are the reference, which is the
weaker position this project avoids where a board can answer.

## Stages

| stage | what | status |
|---|---|---|
| 1 | RISC-V instruction trace: TCI encoder and RAM sink, the reference algorithm, the interpreter feeding it, the JIT standing aside | done, [below](#stage-1-what-it-does-and-how-it-was-checked) (2026-11-30) |
| 2 | RV32's translated code reporting its transfers, the encoder walking the image, against stage 1 | done, [above](#stage-2-translated-code-reporting) (2026-12-02) |
| 3 | RISC-V data trace | -- |
| 4 | ETMv4 for ARMv7-M, after IHI0064 and an answer to the oracle question | designed |
