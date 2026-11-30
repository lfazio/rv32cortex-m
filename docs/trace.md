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
2. *The trace buffer in the JIT*: a block built while tracing (its
   context says so, so untraced code is unchanged) appends a record at
   each exit -- its start, the outcome of each conditional branch it
   passed, the target of a computed exit, a trap -- to a buffer in the
   core's state. The encoder consumes the records between blocks,
   walking the static code from each start as the decoder does: the
   algorithm needs only branches, uninferable targets, traps and the
   instruction before each, all recoverable from the image. The two
   stages must emit the same packets for the same run.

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
`itype_width_p` 3. Tracing turned on from translated code starts when
the block ends -- a start latency the decoder does not mind: under the
JIT the `etrace` guest's trace begins three instructions later.

### Stage 1: what it does, and how it was checked

`rv_trace.c` is the encoder and the sink; the hart reports through
`rv_trace_fetch` (from the guarded fetch) and `rv_trace_trap` (from
`rv_hart_trap`), both cold and out of line. The `etrace` guest
(`tests/guest/etrace.c`) drives it as a debugger would and traces
branches both ways, calls and returns through registers, ecalls, an
illegal instruction, a software interrupt in the middle of a loop, and
a stretch of U-mode entered by `mret` and left by `ecall`: 3,598 rows,
243 packets, 1,008 bytes. `tests/trace/etrace_check.py` asks four
things, and all four hold, interpreted and under the JIT:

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
| 2 | the trace buffer in RV32's JIT, against stage 1 | designed |
| 3 | RISC-V data trace | -- |
| 4 | ETMv4 for ARMv7-M, after IHI0064 and an answer to the oracle question | designed |
