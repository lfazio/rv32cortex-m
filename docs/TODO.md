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
decided against; the rounds of 2026-12-24, 2026-12-26 and 2026-12-29 took
off everything that was neither.

## Testing

- [ ] **Spike as a third side** for the RV32 fuzzers, so that a mistake both
      backends share is seen (set aside until late in the project,
      2026-10-26).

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
- [ ] **The vector extension past Zve32f**: Zve64x/f/d, then V and its
      `misa` bit ([frontend/rv32-vector.md](frontend/rv32-vector.md)), wanted
      2026-12-29, after SPE2.1; the
      UDB and Sail configurations wait for an arch-test pin with vector
      suites.

## PowerPC

- [ ] **SPE2.1**, the MPC5675K's own core's vector unit (the e200z760n3's,
      where this frontend is an e200z759n3 with SPE 1.1 and EFPU2): byte and
      doubleword elements, dot products, 768 mnemonics more. Wanted
      2026-12-29, in progress on `wip/spe2`. The documents: its core manual
      (`docs/ppc/e200z760RM.pdf`, a download that is not tracked, which lists
      SPE2.1 as one-line tables), the definitions (`docs/nxp/SPE2PIM.pdf`,
      Rev. 1.0-2, which is tracked: pseudo-code and no encodings), and the
      encodings are binutils' (`as -mspe2`, `objdump -M spe,spe2`). That core
      has 64 TLB entries where this one has 32, and another rule for what is
      unaligned.
- [ ] Use CTU and FlexPWM to implement the MPC5675K's GTM equivalent, and
      plug it into the PCIe framework.

## armvX-m

- [ ] **The trace buffer in the JIT, for the Cortex-M7's ETM**: the ETM
      itself is [done](trace.md#stage-5-the-etm-and-the-formatter), and
      GdbTrace reads it, but the JIT stands aside while it is on. What is
      left is translated code that reports its branches, as RV32's does for
      E-Trace ([stage 2](trace.md#stage-2-translated-code-reporting)).

## m68k

- [ ] **The Atari ST on a board**: a display, a disk and the RAM. The
      processor runs on all four
      ([frontend/m68k.md](frontend/m68k.md#the-translator)).

## RH850 / G4MH

- [ ] **TAUD on the RH850/U2B6**, built on the STM32 timers that remain
      free and plugged into the PCIe framework. The
      [clocks](frontend/g4mh.md#the-clocks) and the
      [ports](frontend/g4mh.md#the-ports) it would sit between are in; the
      ports have no source yet for a timer's output, or for any alternative
      function but the ECM's.
- [ ] **An emulated GTM** for the STM32F746ZG and the STM32N657, plugged
      into the PCIe framework.
