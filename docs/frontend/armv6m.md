# The ARMv6-M frontend

A Cortex-M0+: ARMv6-M with the unprivileged extension, the eight-region
MPU, VTOR and SysTick. It is **a core model over the ARMv7-M frontend's
sources** (`include/armv7m/`, `src/frontend/armv7m/`), as
[ARMv8-M](armv8m.md) is, and the first that has less instead of more: what
it leaves out is asked in front of the shared decoder and interpreter
(`armv6m_has16`, `armv6m_has32`), its System Control Space is a list of
which registers there are (`armv6m.c`), and the rest is behind
`armv7m_is_v6(c)`, a constant in a build that has no other Cortex-M.
[armv7m.md](armv7m.md) describes everything shared.

```sh
cmake -B build/m0 -DEMU_PLATFORM=host \
      -DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV6M=ON
cmake --build build/m0
./build/m0/emu-host --frontend armv6m --jit build/m0/guest/armv6m-coremark.bin
```

**`--frontend armv6m` has to be said** in a runner that has another
Cortex-M: their ELFs carry one machine number, and `armv7m` is asked first.
A guest's image is at `0x0800_0000` and its RAM at `0x2000_0000`.

| Area | State |
|---|---|
| The 16-bit Thumb instructions, less IT, CBZ and CBNZ; BL, MSR, MRS, DSB, DMB, ISB | implemented; every other 32-bit encoding is UNDEFINED |
| HardFault for every fault; lockup by Table B1-7; SVC where SVCall cannot preempt | implemented |
| NVIC: 32 interrupts, four priorities; SVCall, PendSV and SysTick, whose priorities have two bits too | implemented |
| PMSAv6: 8 regions of 256 bytes and up, subregions, HFNMIENA | implemented |
| Unprivileged threads, both stacks, VTOR | implemented |
| BASEPRI, FAULTMASK, LDREX, a divide, floating point, CFSR and the other fault registers | absent, as on the core |
| The Micro Trace Buffer, which a program or a debugger sets up | implemented: [trace.md](../trace.md#the-cortex-m0s-trace-buffer) |
| The debug registers, the single-cycle I/O port | not modelled |

## What holds it, with no part to ask

**There is no ARMv6-M board here**, and the Cortex-M7, M33 and M55 frontends
are each held to their part's own answers. In place of one:

- **The manual's tables, written out as tables** (`test_armv6m.c`, from ARM
  DDI 0419E): each of the 59,392 halfwords that are an instruction alone, and
  1.15 million pairs, against both the decoder and the interpreter, which read
  the encodings apart; every word of the System Control Space, read and
  written; every entry of the lockup table.
- **The ARMv7-M core, which was held to a Cortex-M7.** What both have they do
  alike, step for step on random operands (`test_as_armv7m`), with the
  Cortex-M7's unaligned accesses set to trap.
- **An MPU reference written apart** (`fuzz-armv6m-mpu`) and the two backends
  against each other (`fuzz-armv6m-jit`), below.
- `tests/guest/armv7m/v6m.c`, a program of what this core does otherwise than
  the others, and the shared guests built `-mcpu=cortex-m0plus`: CoreMark's
  own checksum, Dhrystone, and AES and SHA-256 against their published
  vectors.

- **GdbTrace**, whose reader of a trace buffer was written for boards, for the
  MTB (`tests/armv6m-mtb/`).

So what is shared with the Cortex-M7 is as good as that frontend's, and
**what is this core's alone is one reading of one manual**.

## Where the manual leaves a choice

| | here |
|---|---|
| a byte or halfword access to the System Control Space, UNPREDICTABLE | refused: a HardFault at the access, which says where it was made |
| a should-be bit wrong in MSR, MRS, DSB, DMB or ISB | UNDEFINED, as a Cortex-M7 has it |
| CPS of anything but PRIMASK | UNDEFINED |
| the other UNPREDICTABLE forms: a list of no registers, a high-register form of two low ones | what the Cortex-M7 answered to the same encoding |
| APSR written by MSR | N, Z, C and V alone: the pseudocode writes bits 31 to 27, and there is no Q for the last |
| a store into no memory | a HardFault at the store |
| a vector's address | VTOR plus the offset, as the pseudocode has it; the parts asked put it in with an OR |
| SYST_CALIB, ACTLR | zero |

## The translator

ARMv7-M's, unchanged but for one line. It keeps memory accesses out of line
where a program has set `UNALIGN_TRP`, so that the trap is asked; on ARMv6-M
that is no switch but the rule, and out of line for it every guest would pay a
call for each access. The inline path's own guard sends an address that is
not aligned to the helper, which refuses it: `v6m.c` moves a load off its
alignment in a loop that has run fifty times.

## Measured

On the F746, CoreMark built for `cortex-m0plus` at -O2, by the counter and
by the host's clock:

| | host cycles an instruction | wall |
|---|---|---|
| translated, 96 KB of buffer, x200 | 9.23 | 3.19 s |
| interpreted, x40 | 99.27 | 6.89 s |

An iteration is 378,000 of its instructions, against 278,000 of ARMv7-M's:
its instructions are cheaper to emulate and there are more of them, so the
JIT runs an iteration in 3.49 M cycles for ARMv7-M's 2.74 M. Translated it
was 11.99 with the block table that the others have, which its short blocks
fill before the buffer ([tuning.md](../jit/tuning.md#framework-table-sizes)).

**The trace buffer, left alone, costs the F746 nothing**: the two figures were 9.22 and 99.78
before it was written. On the RP2350 they are 12.20 and 143.14, and 11.84 and 140.10 before, as
they are again with it compiled out (`EMU_ARMV7M_TU=0`: 11.85 and 140.09): the same translations,
and a difference that board makes of which functions
share a set of its cache ([rp2350](../rp2350/README.md#the-flash-is-what-matters)).

The `v6m` guest, 10,584 instructions, prints on the F746 what it prints on a
host, with the JIT and without.

The Cortex-M7's and the Cortex-M33's figures did not move for it: 9.85 and
136.46, 9.81 and 152.45 host cycles an instruction on the F746, translated and
interpreted, within 0.03% at two layouts each. In a firmware for one of
them `armv7m_is_v6` is a constant.

## Fuzzing

`fuzz-armv6m-jit` is fuzz-armv7m-jit for this core, its configuration word
less what the core is without; its seeds and its dictionary are ARMv7-M's in
sixteen-bit instructions. `fuzz-armv6m-mpu` holds the MPU to the ARMv6-M
manual's pseudocode ([fuzzing.md](../fuzzing.md#protection-armv7-m-and-armv8-m)).
Neither found a difference: 39,221 programs compared, and 454,084 instructions
against the reference; and 52,180 programs since the trace buffer is among what they
are given.
