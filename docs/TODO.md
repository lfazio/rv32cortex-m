# Open work

Only what is still to do. Finished work is described in the document it
changed -- a frontend's in [frontend/](frontend/), the JIT's in
[jit/](jit/README.md), the scheduler's in [os.md](os.md), Linux's in
[linux.md](linux.md), the games' in [games.md](games.md), the N6 port's
in [stm32n6/](stm32n6/README.md) -- and what was learned the hard way
is in CLAUDE.md, as rules, and [lessons.md](lessons.md) at length.
Status lines here are claims about the code, so they go stale:
`scripts/report-figures.sh` regenerates the ones a host can check, and
anything measured on hardware carries the commit it was measured at.

## Needs a board

- [ ] **Board figures that predate `emu_cycles.h`**: any from a run
      longer than 19.9 s at 216 MHz (23.9 s on the F446) is a whole wrap
      short. The second half of `performance.md` and both `stm32f446/`
      pages have not been measured again, and are marked as history.

## Testing

What the fuzzers do not reach yet ([fuzzing.md](fuzzing.md)):

- [ ] **Instruction streams**: Spike as a third side for RV32 (set aside
      until late in the project, 2026-10-26); timers, and whether an ISB
      or an interrupt raised by a store is honoured in time
      ([fuzzing.md](fuzzing.md#devices-and-interrupts)); on RV32, code
      rewritten without a seed to start from: `fence.i` made to discard
      nothing was not found in 300 s
      ([fuzzing.md](fuzzing.md#programs-that-rewrite-themselves)).
- [ ] **The IR**: the blocks past a lowering's 64 exits, which neither
      backend compares (84 of the corpus on the host; on the board 80
      of 26,195, 2026-12-12, where "past a table" counted the constant
      pool's reach too until the vector lowerings checked it: 185 of
      25,294 before, 2026-12-06) -- and
      whether a real block reaches it, a 64-instruction
      RV32 block of nearly nothing but accesses and branches, interpreted
      for good once refused; inputs only a fuzzer guided by the Thumb-2
      lowering would build; `pass_mac`, which x86-64 does not lower; the
      FP exception flags of anything but a compare of floats, which the
      reference does not compute (a block whose only FP is compares is
      held to them, `fe_exact`).
- [ ] **Translation and protection**: PowerPC VLE pages, `lwarx`/`stwcx.`,
      `dcbz` and the cache instructions under the MMU, and a TLB change on
      one core retiring another's blocks; RV32 compressed code, and
      anything but loads and stores, in `fuzz-rv32-vm`; G4MH's MPU on a
      second core (a harness that keeps the first core's blocks);
      ARMv7-M's exception frames, whose stack `fuzz-armv7m-mpu` keeps open
      (the board's stacking answers are held by
      `test_stacking_board_answers` instead).
- [ ] **What arrives from outside the guest**: TFTP's packet parsing and
      SLIP's framing (lwIP's code), and virtio-9p, whose fuzzing would be
      the host filesystem's -- a scratch directory in a mount namespace
      would make it safe.
- [ ] **ARMv7-M on the board**: the corpus's sequences -- each encoding
      is asked alone, in the harness's state, not in the program that
      reached it ([fuzzing.md](fuzzing.md#the-corpus-on-the-board)).

## JIT

- [ ] **PowerPC's interpreter 0.6-1.0% slower with CR as fields**
      ([frontend/ppc.md](frontend/ppc.md#the-jit)), on the M7 only:
      callgrind counts fewer host instructions, and the field's offset
      and shift decoded once made it slower still
      (`wip/ppc-bc-decoded-field`). Untried: a `bc` handler per field,
      its word at a constant offset as CR's was; or a PC profile of
      both builds (`-DEMU_PC_PROFILE`) to see which lines grew.
- [ ] **G4MH's arithmetic after the flags**: profiled, the SETF is still
      the most of it (add, and, sub, eor, mrs: 47% of the samples);
      reusing the operation's flags was not worth it
      ([backend/thumb2.md](backend/thumb2.md#by-mnemonic-powerpc-and-g4mh)).
      The mask went on 2026-11-22 (1.67% on G4MH, 1.4% on ARMv7-M).
      The borrow's EOR stays: a word holding CY inverted would move it
      to every add's SETF, and counted on the host the SETFs taking the
      fast path are as many of each (2,586,876 adds, 2,628,151
      subtracts in CoreMark's 21.9M instructions). What is left is
      another design: the flags kept in the APSR between instructions,
      the MRS and the store paid only where something else needs it.
- [ ] **PowerPC's translated time, what is left** (profiled again
      2026-11-28, after the SO context, the compare by immediate and the
      cap's check: [backend/thumb2.md](backend/thumb2.md#by-mnemonic-powerpc-and-g4mh)):
      spread thin -- stores to the core state 10.8% (guest registers,
      CR fields, the exit pc: structural, a register cache across
      blocks having lost 15.5%), byte swaps 8.6%, constants 8.6%, the
      RAM guard 7.3%, a block's frame 7.3%, compares 7.2% (the cap's own
      `cmp #128` 1.5%). Only the byte swaps are one large thing, and
      only RAM kept in the host's order for words (an address XOR for
      halves and bytes) would drop them -- measured at about 2% at best
      on CoreMark under the JIT (each swap 3.9% of the run, the words'
      saved and the bytes' `eor` added; [frontend/ppc.md](frontend/ppc.md#the-jit)),
      against a change to every memory path: not built. The swaps that
      cancel inside a block, counted (`-DEMU_JIT_LOOP_CENSUS=ON`,
      [frontend/ppc.md](frontend/ppc.md#the-jit)): 0.19% of CoreMark's,
      so nothing there, but 26.7% of Dhrystone's -- stores of a
      constant and words stored back as loaded, its record copies.
      Folding `BSWAP(BSWAP(x))` and a swap of a constant expression is
      a small pass, estimated at 0.7% of Dhrystone under the JIT and
      unmeasured. A guard shared by the accesses
      on one base would reach only a fifth of them (21-22% of accesses
      follow one on the same base in their block, four in five stores):
      at most 1.3%, not built.
- [ ] **The loop cap's check, what is left**
      ([jit/README.md](jit/README.md#the-loop-cap-checked-in-translated-code-emu_jit_cap_state)):
      RV32 x2000 at 32 KB pays 1.2% for a check that is off there. Profiled (2026-11-28), it is the
      dispatcher's own time, 403 samples to 483, spread over the loop's
      loads of `hot` rather than the new lines: the compiler's allocation
      of the whole loop. Not fixed by a per-core flag and the set-up out
      of line (ARMv7-M +1.8%, RV32 and PowerPC two points worse) nor by
      marking the two tests unlikely (ARMv7-M -0.6%, RV32 +0.95%:
      `wip/jit-cap-unlikely`). (ARMv7-M has a horizon now and is 3.74%
      faster for it, so only RV32's case is left.) The F446's 32 KB
      default gets none of it. Two mutants no
      host test sees: the stub ignoring the interrupt flag, and the limit
      ignoring the budget.
- [ ] **The peripheral window for PowerPC**, only for a little-endian
      window it does not have (inlined on Thumb-2 for RV32, ARMv7-M and
      G4MH: [performance.md](performance.md#driver-performance-the-passthrough-window),
      [frontend/g4mh.md](frontend/g4mh.md#the-peripheral-window)).
- [ ] **The thrash policy's two equilibria**
      ([jit/tuning.md](jit/tuning.md#a-long-run-at-32-kb-two-equilibria)):
      RV32 CoreMark x2000 at 32 KB on the F746 runs at 16 host cycles an
      instruction for 163M instructions and at 28-31 for the next 290M,
      the same work in every iteration. Backing off the retry, forgetting
      a quarter at a time and never forgetting each won one regime and lost
      another (`wip/jit-thrash-retry-variants`), and a hill climb keeping
      the better mark set lost too, by translations and by time
      (`wip/jit-thrash-retry-keep`). Left: a period that does not start at
      a forget, or a cost model the host can reproduce -- and the host
      has none: with the board's tables at 40-56 KB its x2000 degrades
      evenly, never switching. On the board (2026-11-22) the hill climb
      by time made RV32 x2000 23% faster and PowerPC CoreMark x400 10%
      slower at 32 KB; judging the second half of each period changed
      nothing (`wip/jit-thrash-retry-settled`). At 3e0df70 the
      x2000 run was 26.45 where 3fb2264 was 24.16: the inline dot
      kernels' bytes, now emitted only in a 64 KB buffer (24.46 with
      the rule; [jit/tuning.md](jit/tuning.md#a-long-run-at-32-kb-two-equilibria)).
      The rule holds on the F446, whose default buffer is 32 KB: with it
      and the cap's check's rule both off, CoreMark x120 was 10% slower
      and x2000 31% (2026-11-28, [jit/tuning.md](jit/tuning.md#a-long-run-at-32-kb-two-equilibria)).
- [ ] **Why the dispatcher's linking fix alone is slower under
      pressure**: without the stop before a known entry it cost RV32
      CoreMark x650 12.5% at 32 KB, G4MH's 5.7% and RV32 Whetstone 18%
      (894 links against 548, twice the evictions). Nothing ships in that
      state, but whatever retention does wrong with more chained blocks
      may cost the stop's figures too
      ([backend/thumb2.md](backend/thumb2.md#what-a-block-shares-with-the-blocks-already-there)).
      Measured in the shipped state (with the stop, 2026-11-21), F746 at
      32 KB, the link search limited to the called block against it:
      CoreMark x120 22.65 against 15.75 -- the fix 30% better -- but
      x2000 21.49 against 24.46 -- 12% worse -- and Whetstone 42.02
      against 41.31. On the host at the board's tables, 70% of
      CoreMark's evictions (86% of Whetstone's) are translated again
      within two compactions, linking or not: the working set cycles
      through a buffer too small for it. The long run is where the fix
      costs, which is where the two equilibria live.
- [ ] **At 8 KB the JIT is still slower than the interpreter** on
      Whetstone (8.67 s against 6.23), most of it interpreted (8.6M of
      10.7M instructions); never forgetting the thrash marks helped there
      (8.07 s) and cost 16 KB 20%
      ([jit/tuning.md](jit/tuning.md#emu_jit_hot_threshold--translating-only-hot-code)).
- [ ] **Why an ITCM move costs ARMv7-M's JIT build 1.4-1.9%**: the six
      helpers and `rd_u`/`wr_u` each did, so the last are placed only where
      there is no JIT ([frontend/armv7m.md](frontend/armv7m.md#what-the-board-corrected)).
      What the interpreter's profile leaves: the loop's state, pending and
      Thumb-bit tests, and the fetch's MPU and execute-never test.
- [ ] **ITCM headroom on the F746** (2026-12-06): the RV32 network
      firmware, the default build, is at 15,008 of 16,384 bytes of ITCM
      with the cap's check and E-Trace's walk in -- it was 440 bytes past
      from 01d9402 to dacf782, unseen by builds with the network off; the
      next thing placed there may not fit. Without the network RV32's is
      13,944; G4MH's, its C kernels in flash, has 2.4 KB (85%, 91% with
      the network). The N6's ROM
      has room since its JIT buffer left AXISRAM2 (85% for the default
      build, 87% with the network, which fits now).
- [ ] **DBG_SLEEP on the F446, what is not shown**: its firmware sets
      it now, as the F746's does (`board_dbg_sleep_on`), and a quarter of
      a second of WFI counts 44,999,958 cycles at 180 MHz, the probe
      reading the parked core -- but the check's clear at boot does not
      take there: DBGMCU_CR reads back 0x27, the probe's value, after
      the write of 0 and a DSB. So that the firmware's line, and not the
      probe's, keeps the clocks is unshown on the F446 until something
      clears the register as a power-on does
      ([stm32f446/README.md](stm32f446/README.md)). And with the counter
      running in Sleep, the park loop could sleep with lwIP up on the
      F746 too (`board_idle`), untried over SLIP.

## Linux

From the last measurements in [linux.md](linux.md).

- [ ] **FENCE.I flushes the whole cache**, not worth making local yet
      (at most 0.3 s of a 3.15 s boot, [linux.md](linux.md#fencei-what-it-costs-and-where-it-comes-from)):
      it would take invalidation by physical page and every write path
      tracked, DMA and inlined M-mode stores included.
- [ ] **Every process translates its own copy of libc.** The key is
      satp, so identical physical pages in two address spaces are two sets
      of blocks; keying on the physical page would share them, at the cost
      of a translation on every lookup.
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

## Guests

- [ ] **ARMv7-M**, from [frontend/armv7m.md](frontend/armv7m.md#not-done):
      the whole F746 firmware as a guest (it needs an STM32F746 machine
      model, which is a direction change), the IR and register allocator
      executed in a guest, and the board's answers kept as fixtures.

## RV32

- [ ] **The vector unit's SIMD lowering, what is next**
      ([backend/thumb2.md](backend/thumb2.md#the-guests-vector-registers-the-dsp-extension)):
      what GCC's own vector loops say is slowest against the scalar
      loop ([what a compiler emits](frontend/rv32-vector.md#what-a-compiler-emits)):
      the permutations and byte widening as instructions instead of a
      call (`vrgather`, `vrgatherei16`, `vzext`, `vwaddu.wv`: `deint`,
      `palette`, `delta`, `fir8` and `gray` are 2 to 2.5 times the
      scalar loop on the F746; Helium has `VLDRB` gathers and `VMOVL`), then
      segment loads and stores, `vfncvt.rtz` and `vfwcvt`, and `vluxei`,
      `vlm.v` and `vsm.v`. Still the helper's on every backend and in no
      loop here: `vdiv` and `vrem`, `vadc` and `vmadc`, the saturating
      adds, `vsmul`, `vfclass` and the estimates, fault-only-first;
      on the N6's Helium the masked widening and narrowing forms, which
      keep the DSP path. A loop over an m4 or m8 group's words on Thumb-2
      matters only where the buffer is under 32 KB, which no firmware
      with the vector unit has (F746 64 KB, N6 128 KB): vecbench is
      15.25 host cycles an instruction at 64 KB, 39.41 at 16 KB and
      685.14 at 8 KB, and of its 62,152 bytes translated the 77
      accesses (`EMU_IR_VMEM`) are 29% and the 38 operations 25%, the
      m4 ones a few of them (2026-12-12) -- the accesses' copies first,
      if ever. Measure on `vloops`, a compiler's code, and not on the
      kernels written for an operation.
- [ ] Implement the Risc-V trace peripheral, and the trace buffer in the
      JIT. The trace peripheral should be able to capture the execution
      of a guest program, including the instructions executed, the value
      of registers, and any memory accesses. Stages 1 and 2 are done
      ([trace.md](trace.md#stage-2-translated-code-reporting)): E-Trace
      instruction trace through the Trace Control Interface and a RAM
      sink, held to the specification's reference flow, fed by the
      interpreter or by translated code reporting its transfers; and
      Sdtrig's trace actions on `mcontrol`
      ([trace.md](trace.md#sdtrigs-trace-actions)). Left: the actions of
      the trigger types Sdtrig does not have here (`icount`, `itrigger`,
      `etrigger`, `tmexttrigger`), the TCI's external trigger inputs and
      outputs, and whether real silicon's notify bit after an uninferable
      jump is the address's top, as 7.6.2's case 4 reads; which `trTeImpl` values say
      protocol 2.1 -- chapter 2 has 0.0 for 2.0.x and chapter 13 ties
      2.1 to the Standard Support Packet without saying, so
      `RV32_ETRACE_STD_SUPPORT` reads it as 0.1
      ([trace.md](trace.md#the-standard-support-packet)); what tracing
      still costs -- an interpreted run's is the encoder's 125 host
      instructions a row, spread thin, and the interpreter's guarded
      path, a translated run's the walk, about 130 a row; a fast path
      for plain rows did not pay (2026-12-04,
      [trace.md](trace.md#what-the-encoder-costs));
      stage 3, data trace (E-Trace chapter 8); a source ID and a funnel for more
      than one hart; and the 0.24-0.35% the untraced RV32 CoreMark pays
      on the F746 for the hook's place in ITCM. No Debug
      Module (Sdext, DMI, system bus access): a debugger reaches the TCI
      through the gdb stub's memory accesses.
- [ ] **The vector extension past Zve32f**: Zve64x/f/d, then V and its
      `misa` bit ([frontend/rv32-vector.md](frontend/rv32-vector.md)); the
      UDB and Sail configurations wait for an arch-test pin with vector
      suites.
- [ ] **SM4's affine maps with GFNI**: `gf2p8affineqb` would do each of
      `sm4ed`'s and `sm4ks`'s maps in one instruction
      ([backend/x86_64.md](backend/x86_64.md#aes-ni-and-pclmulqdq)), but
      no CPU here has GFNI to test it on.
- [ ] Propose a plan to extend rv32 to handle rv64, and implement it. The plan should include a way to
      handle the 64-bit registers in the IR and the JIT, and a way to
      handle the 64-bit memory accesses in the frontend and the JIT.
- [ ] Implement the profiles: RVI20, RVA20 (in riscv-spec.pdf)

## PowerPC

- [ ] **SPE under the JIT, what is left** ([frontend/ppc.md](frontend/ppc.md#the-spe-under-the-jit)):
      spebench runs at 19.13 host cycles an instruction on the F746, from
      496 through the step helper (2026-11-29), and the rest of the
      integer SPE since (spedsp -50.8% host instructions, 2026-12-04).
      Still in `ppc_ir_spe`: the `evfs*`, and every load and store under
      a TLB, where an E page reverses each element (a page window that
      knows its byte order would let them in). The halfword lanes are
      `SMUL16`, `QADD` and `QSUB` now
      ([frontend/ppc.md](frontend/ppc.md#the-halfword-lanes-as-dsp-operations)),
      eight IR operations for `evmhossfaaw`'s; the unsigned saturating
      forms keep their sequences, and MVE on the N6 could do both lanes
      at once. And PowerPC CoreMark under the JIT, which runs no SPE,
      is 0.21-0.31% slower for it (against 280e5ad).
- [ ] **SPE2.1**, the MPC5675K's e200z760n3 version (byte and
      doubleword elements, ~530 mnemonics): its manual,
      `docs/ppc/e200z760RM.pdf`, lists it only as one-line tables; the
      definitions are `docs/nxp/SPE2PIM.pdf`, NXP's SPE2 Programming
      Interface Manual (Rev. 1.0-2: pseudo-code for 853 intrinsics, SPE
      1.1's among them, and no encodings), and the encodings are
      binutils' (`as -mspe2`, `objdump -Mspe2`). It waits on whether to
      model the e200z760n3 at all (below).
- [ ] **Anything to compare it with.** No e200 is attached and no
      other emulator is consulted, so a shared misreading of the manual
      is invisible to every check there is. SPEPEM is a second document
      for the SPE, and disagrees with the core's manual on the guarded
      fractional MACs' -1.0 squared and on `evmwssfaa`'s saturation
      ([frontend/ppc.md](frontend/ppc.md#the-rest-of-the-spe)): only
      silicon can say which it does. The only second document,
      the MPC5675K reference manual, agrees on the MMU except where it
      describes a different core: its e200z7 has 64 TLB entries and
      SPE2.1 (its own manual is `docs/ppc/e200z760RM.pdf` now), this
      frontend's e200z759n3 32 and EFPU2
      ([frontend/ppc.md](frontend/ppc.md#the-mmu)). Whether to model the
      MPC5675K's core, whose peripherals are already here, is open.
- [ ] Use CTU and FlexPWM to implement the MPC5675K's GTM equivalent, and
      plug it into the PCIe framework.

## armvX-m

- [ ] Implement the ETMv3/v4 trace unit, and the trace buffer in the JIT.
      The ETM should be able to capture the execution of a guest program,
      including the instructions executed, the value of registers, and any
      memory accesses. BPU and all the trace unit's registers are in the
      core state, and the trace buffer is in the JIT. Designed in [trace.md](trace.md#armv7-m-the-etm):
      ETMv4, as the M7's; it waits for IHI0064 in `docs/arm/` and for an
      oracle -- the Nucleo's ST-LINK has no parallel trace port.
- [ ] Implement neon extensions if available
- [ ] **ARMv6-M in the ARMv7-M frontend**, which becomes armvX-m.
- [ ] **ARMv8-M in the armvX-m frontend**, with the N657's own map as
      ARMv7-M has the F746's (`emu_cpu_ops_t::guest_map`,
      [memory.md](memory.md#armv7-m)): its TCMs, its flash, its SRAM.

## m68k

- [ ] Documents: @docs/motorola
- [ ] https://fr.wikipedia.org/wiki/Atari_ST
- [ ] https://fr.wikipedia.org/wiki/Amiga_3000
- [ ] https://fr.wikipedia.org/wiki/Motorola_68881
- [ ] **The 680x0 frontend**, which is the only one that has not been
      started. The first step is to read the manuals and write a
      description of what the guest sees, and what the host must do to
      make it happen. The second step is to implement the interpreter,
      which is the only part that can be tested without a board. The
      third step is to implement the JIT, which is the only part that
      can be tested with a board. The fourth step is to implement the
      MMU, which is the only part that can be tested with a board. The
      fifth step is to implement the peripherals, which are the only
      parts that can be tested with a board.
- [ ] Emulate an atari 1040STE, with its 68000 CPU, its MC68901 MFP and two 6850 ACIAs (the 8520 CIA is the Amiga's), and an optional 68881 FPU. The emulator should be able to run TOS and GEM applications, and should support the following features:
  - [ ] Memory mapping: The emulator should map the Atari's memory layout, including RAM, ROM, and I/O registers.
  - [ ] CPU emulation: The emulator should accurately emulate the 68000 CPU, including its instruction set, addressing modes, and exception handling.
  - [ ] FPU emulation: The emulator should accurately emulate the 68881 FPU, including its instruction set and exception handling.
  - [ ] MFP emulation: The emulator should accurately emulate the MC68901, including its timers, interrupts, and I/O port, and the ACIAs behind it with the keyboard's 6301.
  - [ ] Video emulation: The emulator should accurately emulate the Atari's video hardware, including its display modes, color palette, and raster interrupts.
  - [ ] Sound emulation: The emulator should accurately emulate the Atari's sound hardware, including its audio channels and sound effects.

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
      debug level -- `DBTRAP`, `DBRET`, `DBPC`, `DBPSW` -- which no manual
      in `docs/renesas/` describes, the E2 emulator manual (R20UT3538)
      included; it needs a description of the G4MH's debug functions
      themselves.
- [ ] **An emulated GTM** for the STM32F746ZG and the STM32N657, plugged
      into the PCIe framework.
- [ ] **The readings only an RH850 can settle.** Every G4MH result rests
      on Renesas' documents, cross-checked where a second one exists
      ([frontend/g4mh.md](frontend/g4mh.md#what-rests-on-the-manuals-alone));
      what none settles: a read-modify-write refused for both read and
      write setting both detail bits, DISPOSE's order, LD.DW's odd
      register in MEI, `SVLOCK` binding `LDM.MP`, and the reserved
      encodings. A U2B board, asked the way `tests/armv7m-diff/` asks
      the F746, is the way to close it.
