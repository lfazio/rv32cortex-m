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

**How it will be checked.** Writing the reference is its first test:
`tests/trace/etrace_decode.py`, the decoder of chapter 10 written from
its pseudocode, decodes a sink's contents with the guest's ELF into the
sequence of retired addresses, and that sequence is compared with the
emulator's own (`--trace`, or a retirement log) -- for guests that
branch, call through registers, take traps and interrupts, and change
privilege. Chapter 12's worked fragments, with their packets, are
fixtures for both directions. Then the usual: mutants of the encoder,
and the JIT's second stage against the first.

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
| 1 | RISC-V instruction trace: TCI encoder and RAM sink, the reference algorithm, the interpreter feeding it, the JIT standing aside; the decoder from chapter 10 | designed |
| 2 | the trace buffer in RV32's JIT, against stage 1 | designed |
| 3 | RISC-V data trace | -- |
| 4 | ETMv4 for ARMv7-M, after IHI0064 and an answer to the oracle question | designed |
