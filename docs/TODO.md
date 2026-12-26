# Open work

What is still wanted, and nothing else. Finished work is described in the
document it changed -- a frontend's in [frontend/](frontend/), the JIT's in
[jit/](jit/README.md), the scheduler's in [os.md](os.md), Linux's in
[linux.md](linux.md), the games' in [games.md](games.md), a board's under its
name -- and what was learned the hard way is in CLAUDE.md, as rules, and
[lessons.md](lessons.md) at length.

**A limit is not open work.** What was measured and found not worth doing,
or cannot be settled with what is here, is recorded where it belongs and is
not listed: what the fuzzers do not reach
([fuzzing.md](fuzzing.md#what-none-of-them-reaches)), what the code
generators leave ([backend/thumb2.md](backend/thumb2.md),
[jit/tuning.md](jit/tuning.md),
[jit/autovectorisation.md](jit/autovectorisation.md#phases)), what only an
RH850 or an e200 could say
([frontend/g4mh.md](frontend/g4mh.md#what-rests-on-the-manuals-alone),
[frontend/ppc.md](frontend/ppc.md#not-done)), and the room left on each
board ([memory.md](memory.md#the-room-left-on-each-board)). An item goes on
this list when someone wants it done, and comes off it when it is done or
decided against; the rounds of 2026-12-24 and 2026-12-26 took off everything
that was neither.

## Testing

- [ ] **Spike as a third side** for the RV32 fuzzers, so that a mistake both
      backends share is seen (set aside until late in the project,
      2026-10-26).

## Linux

- [ ] **A display under Linux.** The framebuffer device exists
      ([games.md](games.md)); nothing in the device tree describes it.

## Platforms

- [ ] **A tinyusb network device over USB**
      (https://github.com/hathach/tinyusb): lwIP runs on a FreeRTOS task
      of its own ([network.md](network.md#on-a-task-of-its-own)), which a
      USB device's events would wake.
- [ ] **PCIe over USB**: the design of an emulated PCIe peripheral
      reached over USB, and of a PCIe-over-USB device firmware deployed
      on each board to exercise the peripherals it has. The use case is:
      develop firmware on pc while using real peripherals on boards.

## RV32

- [ ] **rv64**: propose a plan to extend rv32 to handle it, and implement
      it. The plan should include a way to handle the 64-bit registers in
      the IR and the JIT, and a way to handle the 64-bit memory accesses
      in the frontend and the JIT. The RVA profiles wait for it: RVI20U32
      is implemented, and RVA20 and RVA22 are defined for 64 bits alone
      ([frontend/rv32.md](frontend/rv32.md#profiles)).
- [ ] **The vector permutations and byte widening as instructions** instead
      of a call (`vrgather`, `vrgatherei16`, `vzext`, `vwaddu.wv`): `deint`,
      `palette`, `delta`, `fir8` and `gray` are 2 to 2.5 times the scalar
      loop on the F746, and Helium has `VLDRB` gathers and `VMOVL`. Then
      what GCC's own loops still call: `vfncvt.rtz`, the segment loads and
      stores, `vluxei16`
      ([what a compiler emits](frontend/rv32-vector.md#what-a-compiler-emits)).
      Measure on `vloops`, a compiler's code.
- [ ] **The vector extension past Zve32f**: Zve64x/f/d, then V and its
      `misa` bit ([frontend/rv32-vector.md](frontend/rv32-vector.md)); the
      UDB and Sail configurations wait for an arch-test pin with vector
      suites.
- [ ] **The RISC-V trace peripheral's data trace** (E-Trace chapter 8, stage 3
      of [trace.md](trace.md#stages)): the registers and the accesses the
      request names. The instruction trace is done, from both backends.

## PowerPC

- [ ] **The MPC5675K's own core, and SPE2.1**: whether to model the
      e200z760n3, whose peripherals are already here, is open. It has 64
      TLB entries where this frontend's e200z759n3 has 32, and SPE2.1
      where this one has SPE 1.1 and EFPU2: byte and doubleword elements,
      ~530 mnemonics. The documents are in the tree: its core manual
      (`docs/ppc/e200z760RM.pdf`, which lists SPE2.1 as one-line tables),
      the definitions (`docs/nxp/SPE2PIM.pdf`, Rev. 1.0-2: pseudo-code for
      853 intrinsics, no encodings), and the encodings are binutils' (`as
      -mspe2`, `objdump -Mspe2`).
- [ ] Use CTU and FlexPWM to implement the MPC5675K's GTM equivalent, and
      plug it into the PCIe framework.

## armvX-m

- [ ] **ARMv6-M in the ARMv7-M frontend**, which becomes armvX-m.
- [ ] **The ETMv3/v4 trace unit, and the trace buffer in the JIT**:
      capture a guest's execution -- its instructions, the values of its
      registers, its memory accesses -- with the BPU's and the trace
      unit's registers in the core state and the buffer in the JIT.
      Designed ([trace.md](trace.md#armv7-m-the-etm)): ETMv4, as the
      M7's, from the retirement points E-Trace's stage 2 reports. It waits
      for IHI0064 in `docs/arm/` and for an oracle -- the Nucleo's ST-LINK
      has no parallel trace port, and whether the N6's trace buffer can be
      read through its probe has not been asked.

## m68k

Every machine that was asked for is in, each with a page that says what it
lacks: the [Atari ST](frontend/atarist.md), [TT](frontend/ataritt.md) and
[Falcon](frontend/atarifalcon.md), and the [Amigas](frontend/amiga.md), with
the [68881 and 68882](frontend/m68881.md).

- [ ] **The Atari ST on a board**: a display, a disk and the RAM. The
      processor runs on all four
      ([frontend/m68k.md](frontend/m68k.md#the-translator)).
- [ ] **The 68040**, for the Amiga 4000/040 (the 4000 that is in is the
      4000/030): MOVE16, CINV and CPUSH, its own MMU, and the FPU's
      instructions it leaves to software. Its manual is in `docs/motorola/`.

## RH850 / G4MH

- [ ] **Simple drivers for the RH850/U2B6**, from its reference manual
      (LTSC, OSTM, KCRC and WDTB are done: [frontend/g4mh.md](frontend/g4mh.md)):
  - [ ] Option bytes, and their effect on the clocks and start-up. They
        sit in flash at a defined address.
  - [ ] The clock tree.
  - [ ] GPIO/ON (section 2), emulated on top of the STM32 GPIO HAL, the
        state of each output sent over a UDP/IP connection.
  - [ ] The ECM (section 56), so a guest can configure what each error
        does and a WDTB error can reach FENMI.
- [ ] **TAUD on the RH850/U2B6**, built on the STM32 timers that remain
      free and plugged into the PCIe framework.
- [ ] **The G4MH's guest modes and `GMCFG`** (section 3, the CPU system),
      which the two virtualization manuals in `docs/renesas/` describe.
- [ ] **An emulated GTM** for the STM32F746ZG and the STM32N657, plugged
      into the PCIe framework.
