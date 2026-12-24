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
decided against; the round of 2026-12-24 took off everything that was
neither.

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
- [ ] **The RISC-V trace peripheral**: stages 1 and 2 are done
      ([trace.md](trace.md)), a guest's instructions from the interpreter
      and from translated code. Left:
  - [ ] Stage 3, data trace (E-Trace chapter 8): the registers and the
        accesses the request names.
  - [ ] A source ID and a funnel, for more than one hart.
  - [ ] The actions of the trigger types Sdtrig does not have here
        (`icount`, `itrigger`, `etrigger`, `tmexttrigger`), and the TCI's
        external trigger inputs and outputs
        ([trace.md](trace.md#sdtrigs-trace-actions)).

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
- [ ] **ARMv8.1-M: the Cortex-M55**, after the Cortex-M33, which is in
      ([frontend/armv8m.md](frontend/armv8m.md)): Helium (MVE), which the
      IR's vector operations and their Helium lowering, built for RV32's V,
      are there to receive; the low-overhead loops; the half precision its
      FPU adds; and the N657's own map, as ARMv7-M has the F746's
      (`emu_cpu_ops_t::guest_map`, [memory.md](memory.md#armv7-m)). The N6
      answers for it as the F746 and the RP2350 do for theirs.
- [ ] **The Security Extension (TrustZone) of ARMv8-M**, after Helium: the two
      states and their banked registers, the SAU, the gates (SG, BXNS,
      BLXNS), the secure exception frames and TT's secure answers. The RP2350's
      Cortex-M33 has it, and its harness starts in the Secure state already
      ([frontend/armv8m.md](frontend/armv8m.md)).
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

The manuals are in `docs/motorola/` (the 68000's user's manual, the
family's programmer's manual, and the 68020, 030, 040 and 060's). The
machines asked for: [Atari ST](https://fr.wikipedia.org/wiki/Atari_ST)
first, which is in ([frontend/atarist.md](frontend/atarist.md)), then the
Atari TT and Falcon and the Amiga 2000, 1200, 3000 and 4000, with the
[68881](https://fr.wikipedia.org/wiki/Motorola_68881).

- [ ] **The 68881**, optional on the Atari 1040STE.
- [ ] **The Atari ST on a board**: a display, a disk and the RAM. The
      processor runs on all four
      ([frontend/m68k.md](frontend/m68k.md#the-translator)).
- [ ] **The 68020 to 68040**: their addressing modes and frames, and the
      MMU. The TT, the Falcon and the Amiga 3000 want the 68030, the
      Amiga 1200 the 68EC020, the Amiga 4000 the 68030 or the 68040.
- [ ] **The Atari TT and the Atari Falcon**: the 68030 ones, with the TT's
      68882, the Falcon's DSP56001 and video, and TOS 3 and 4.
- [ ] **The Amiga 2000, 1200, 3000 and 4000**: the 2000 first, a 68000,
      with the original chips; then the 3000's ECS, and the 1200's and
      4000's AGA.

## RH850 / G4MH

- [ ] **Simple drivers for the RH850/U2B6**, from its reference manual
      (LTSC, OSTM, KCRC and WDTB are done: [frontend/g4mh.md](frontend/g4mh.md)):
  - [ ] Option bytes, and their effect on the clocks and start-up. They
        sit in flash at a defined address.
  - [ ] The clock tree.
  - [ ] GPIO/ON (section 2), emulated on top of the STM32 GPIO HAL, the
        state of each output sent over a UDP/IP connection.
  - [ ] The ECM (section 56), so a guest can configure what each error
        does and a WDTB error can reach FENMI. FENC's external NMI has
        a source now, `--nmi-at` and the F746's button.
- [ ] **TAUD on the RH850/U2B6**, built on the STM32 timers that remain
      free and plugged into the PCIe framework.
- [ ] **The G4MH and RH850 CPU system** (section 3), what is left: the
      guest modes and `GMCFG`, which the two virtualization manuals in
      `docs/renesas/` do describe; and the debug level -- `DBTRAP`,
      `DBRET`, `DBPC`, `DBPSW` -- which no manual there does, the E2
      emulator manual (R20UT3538) included: it needs a description of the
      G4MH's debug functions themselves.
- [ ] **An emulated GTM** for the STM32F746ZG and the STM32N657, plugged
      into the PCIe framework.
