# The ARMv8-M frontend

ARMv8-M Mainline as a Cortex-M33 has it -- DSP extension, FPv5-SP, an
eight-region PMSAv8 MPU, the stack limits -- without the Security
Extension; [armv8m-tz.md](armv8m-tz.md) is the same core with it. It is **a second core over the ARMv7-M frontend's sources**
(`include/armv7m/`, `src/frontend/armv7m/`), because it is the same
instruction set, register file, NVIC and SysTick; what is not ARMv7-M's is
in `armv8m_exc.c` and behind `armv7m_is_v8(c)`, a constant in a build that
has one of the two. [armv7m.md](armv7m.md) describes everything shared.

```sh
cmake -B build/m33 -DEMU_PLATFORM=host \
      -DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV8M=ON
cmake --build build/m33
./build/m33/emu-host --frontend armv8m --jit build/m33/guest/armv8m-coremark.bin
```

**`--frontend armv8m` has to be said** in a runner that has both: an ELF for
one and for the other carry the same machine number, and `armv7m` is asked
first. A guest's image is at `0x0800_0000` and its RAM at `0x2000_0000`, as
for ARMv7-M; there is no TCM.

| Area | State |
|---|---|
| The ARMv7E-M instructions, and LDA, STL, LDAEX, STLEX and their sizes, TT, TTT, SG | implemented |
| MSPLIM and PSPLIM, against every instruction that writes sp, an exception's entry and the lazy FP save | implemented |
| Exceptions: EXC_RETURN's new bits, the frame's order, precise store faults, INVPC, BFHFNMIGN, STKOFHFNMIGN, CLRONRET | implemented |
| PMSAv8: 8 regions of base and limit, MAIR held and not used | implemented |
| The identification registers | the M33 r1p0's, less the Security Extension and the coprocessors |
| The Security Extension: SAU, the banked registers, SG as a gate, BXNS, BLXNS, TTA | absent, as on a core built without it: SG is a NOP, the rest UNDEFINED. With it: [armv8m-tz.md](armv8m-tz.md) |
| The ETM, the DWT's comparators and the ITM | the M7's ([trace.md](../trace.md#stage-5-the-etm-and-the-formatter)), with [what the M33 does otherwise](../trace.md#the-cortex-m33s-and-the-m55s), asked of the RP2350 |
| The DWT's comparators of an access's address or value, and of ranges | [the M33's own](../trace.md#their-dwts-comparators), asked of the RP2350 |
| The FPB, DebugMonitor and its steps | the M7's, with [what the M33 does otherwise](armv7m.md#breakpoints-and-debugmonitor), asked of the RP2350 (`dbg.c`) |
| The RP2350's own coprocessors | not modelled |

## The reference: an RP2350's Cortex-M33

`tests/armv7m-diff/run.py --board rp2350` loads the same harness as for the
Cortex-M7 into the RP2350's SRAM, behind a 2 KB Secure stub that leaves the
core in the Non-secure state, and reads its answers through the probe. **The
part's flash is neither read nor written**, and a reset brings back what is
in it.

| suite | asked | differ, interpreted and under the JIT |
|---|---|---|
| `sys`: `sys.c`'s tests, `sysret.h`'s, and `sys8.h`'s of what ARMv8-M alone has | 332 | 0 |
| `forms` (`forms.py`): every instruction with one field at a time made wrong | 2,107 | 0 |
| sp and pc in each register field (`--regs`) | 1,079 | 0 |
| `raw`: random encodings and one-bit neighbours of real ones | 3,500 | 0 |
| `cases`: generated instructions | 2,500 | 0 |
| `swo`: the DWT, the ITM and the TPIU ([trace.md](../trace.md#their-dwts-comparators)) | 1,812 | 0 |

2026-12-24, `sys` on 2026-12-25, and `swo` on 2027-01-02. Five of those runs are kept with their answers
(`answers/m33-*.tar.xz`) and replayed by ctest with no board,
`armv8m-board-{sys,cases,raw,forms,swo}` and each with `-jit`.

The decoder and the interpreter, which read the encodings apart, are held
equal over all 402,712,576 of them, for this core as for the M7
(`test_decode_agrees_on_undefined`; `ARMV7M_UNDEF_FULL=1`, or `K/N` for one part of N).
**That found five mistakes in the decoder which no board suite could**,
since a board run is interpreted.

### What it answered that the Cortex-M7 does not

| | Cortex-M7 | Cortex-M33 |
|---|---|---|
| a should-be-zero or should-be-one bit that is not | UNDEFINSTR | ignored, but for five of them (`armv8m_canonical` has the list) |
| a hint with bit 13 set | runs | UNDEFINSTR |
| `SBFX`, `UBFX` past bit 31 | UNDEFINSTR | extracts what there is |
| `BFI`, `BFC` with msb below lsb | UNDEFINSTR | nothing |
| a load that writes back the base it loads, `LDRD` included | UNDEFINSTR | runs: the base is written last, and the loaded value lost |
| `LDRD` of one register twice | UNDEFINSTR | UNDEFINSTR |
| a store of its own base, written back, `STM` included | UNDEFINSTR | runs: the base is stored as it was |
| `STREX` with the status over the data or the base | UNDEFINSTR | runs, the status written last |
| `STM`, `PUSH` with an empty 16-bit list | UNDEFINSTR | nothing |
| `FSTMX`, `FLDMX` past d15 | UNDEFINSTR | runs: d16 and up are left alone, the base moves for them |
| sp or pc where the manual says UNPREDICTABLE | UNDEFINSTR | UNDEFINSTR, the same ones |
| a store into no memory | imprecise, after the instruction | precise, BFAR the address |
| a frame refused part way | written upwards from r0 | the pc and xPSR first, then r0 to lr, then the FP half |
| r0-r3, r12 and the flags as a handler begins | what they were | zero, a tail-chain's too |
| SPSEL written from Handler mode | ignored | kept |
| DebugMonitor's priority | writable | writable where DebugMonitor is the Non-secure state's, which DAUTHCTRL says ([armv8m-tz.md](armv8m-tz.md#whose-debugmonitor-is)); otherwise it reads as zero |
| ICSR.RETTOBASE | whether another exception is active besides the one handled: 0 in Thread mode | whether there is exactly one active: 1 in Thread mode with one left so |
| a second fault with an address, the first one's valid bit still set | that bit set too | not set |
| FPSCR in a new FP context | four of FPDSCR's bits | all of them |
| a return whose frame's FP half is due while the unit is off | NOCP, nothing loaded | NOCP, the basic frame loaded |
| a return with something pending | takes it at once | reads the pc and xPSR first |
| a byte or halfword of a system register | writes the whole register, what was stored turned to the lane | keeps the other bytes; zeroes them in the MPU, the SAU and FPCAR |
| `STIR` refused to unprivileged code | an imprecise error | a precise one |

An address in two MPU regions is refused, where on the M7 the higher number
wins, and TT answers it with nothing.

## The stack limits under the JIT

A write to sp below the limit of the stack in use is a UsageFault, STKOF,
with nothing written. Translated code has nothing to refuse a register write
with, so **whether a limit is set is a bit of a block's context**
(`ARMV8M_CTX_LIMIT`): a block made while there is none does not ask, and one
made under one leaves each instruction that writes sp to the interpreter,
from inside the block. Only MSR moves a limit, and MSR is declined. A guest
that sets none pays nothing; one that does pays a helper call for each
prologue and epilogue.

`tests/guest/armv7m/stklim.c` runs twelve instructions that move sp, each at
one address under no limit, one it lands on, one it breaks and none again,
300 times each. Three mutants fail it: the limit never asked, a writeback to
sp forgotten, the bit left out of the context.

## Measured

2026-12-24, on the F746 at 216 MHz, RelWithDebInfo, host cycles an
instruction; CoreMark built for each core by the same compiler, the output's
checksum the same.

| CoreMark | JIT, 96 KB, x600 | interpreted, x60 |
|---|---|---|
| ARMv8-M | **9.25** | **149.7** |
| ARMv7-M | 9.32 | 141.9 |

The interpreter was 13% behind when it first ran there, 160.6, over 4.8% on
the host. Two causes, each found in the firmware and not in the source: the
retry for the bits the M33 ignores was asked of every instruction and took
the address of its two halfwords, which kept them in memory; and with the
core's rules in them the largest functions of the loop were left in flash.
`exec16`, `exec32`, `t32_ldst`, `t32_dual` and `t16_misc` are forced into it
now. ARMv7-M's figures did not move. On 2026-12-25, with TrustZone's frontend
beside it, 9.28 and 152.5 ([armv8m-tz.md](armv8m-tz.md#measured)).

On the RP2350, a Cortex-M33 running a model of itself at 150 MHz, CoreMark is
12.76 translated (x300, 128 KB) and 189.4 interpreted
([rp2350/](../rp2350/README.md#measured)): 11.8 million instructions a second
of the 150 million it does without.

## Fuzzing

`fuzz-armv8m-jit` is fuzz-armv7m-jit for this core, with a limit under each
stack where the input asks; `fuzz-armv8m-mpu` holds PMSAv8, TT and TTT to a
reference written from `MPUCheck()` and `TTResp()`
([fuzzing.md](../fuzzing.md#protection-armv7-m-and-armv8-m)).

