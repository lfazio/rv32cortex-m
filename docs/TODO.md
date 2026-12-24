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

Read against the tree and its history on 2026-12-23, at 45aeb2f. A few
pages keep a list of their own, for what concerns them alone:
[Architecture.md](Architecture.md#to-do),
[stm32f446/](stm32f446/README.md#to-do),
[frontend/armv7m.md](frontend/armv7m.md#not-done) and
[frontend/ppc.md](frontend/ppc.md#not-done).

## Needs a board

- [ ] **Board figures still to take again.** Any that predates
      `emu_cycles.h` (2026-10-10) and comes from a run longer than 19.9 s
      at 216 MHz, or 23.9 s on the F446, is a whole wrap short: what is
      left of them is [performance.md](performance.md) from "From the
      F446" to its end, and
      [stm32f446/rv32/](stm32f446/rv32/README.md), both marked as history
      and both of a translator that is gone. The F446's current table
      ([stm32f446/README.md](stm32f446/README.md#measured-on-the-ir-backends))
      is right about the clock and old about the JIT: 140.9 host cycles an
      instruction at its 32 KB default, where CoreMark x120 read 40.52 on
      2026-11-28 ([jit/tuning.md](jit/tuning.md#a-long-run-at-32-kb-two-equilibria)).

## Testing

What the fuzzers do not reach yet ([fuzzing.md](fuzzing.md)):

- [ ] **Instruction streams**: Spike as a third side for RV32 (set aside
      until late in the project, 2026-10-26); timers, and whether an ISB
      or an interrupt raised by a store is honoured in time
      ([fuzzing.md](fuzzing.md#devices-and-interrupts)); runs past 20,000
      instructions; a third core, and code one core rewrites while
      another runs it, the harness having one thread (`ppc-smp`'s
      `rewritten-by-core0` holds that for PowerPC). Self-modifying code
      is in the programs of all four since 2026-12-23, by its seeds:
      without them, RV32's `fence.i` made to discard nothing was not
      found in 300 s
      ([fuzzing.md](fuzzing.md#programs-that-rewrite-themselves)).
- [ ] **The IR**, after the replay of 2026-12-23 (31,266 inputs on the
      F746, 31,115 compared, none different): the 102 it did not lower,
      past the 64 exits a block may have, the constant pool's reach or
      the board's code buffer -- and whether a real block gets there, a
      64-instruction RV32 block of nearly nothing but accesses and
      branches, interpreted for good once refused; the operations a
      target declines, which the generator never draws there and the
      report's "left out" line names; inputs only a fuzzer guided by the
      Thumb-2 lowering would build; `pass_mac`, since x86-64 lowers no
      multiply-accumulate; and the FP flags of arithmetic -- the
      compares, minimum, maximum, sign operations and conversions are
      held to theirs (`fe_exact`).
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
- [ ] **PowerPC's translated time, what is left** (profiled 2026-11-28:
      [backend/thumb2.md](backend/thumb2.md#by-mnemonic-powerpc-and-g4mh)):
      spread thin -- stores to the core state 10.8% (structural: a
      register cache across blocks lost 15.5%), byte swaps 8.6%,
      constants 8.6%, the RAM guard 7.3%, a block's frame 7.3%, compares
      7.2%. Two ideas are costed and not built: RAM kept in the host's
      order for words, about 2% of CoreMark at best against a change to
      every memory path; and a guard shared by the accesses on one base,
      1.3% at most. One is small and unmeasured: folding
      `BSWAP(BSWAP(x))` and the swap of a constant, nothing on CoreMark
      (0.19% of its swaps) and an estimated 0.7% of Dhrystone (26.7% of
      them, its record copies)
      ([frontend/ppc.md](frontend/ppc.md#the-jit)).
- [ ] **The loop cap's check, what is left**
      ([jit/README.md](jit/README.md#the-loop-cap-checked-in-translated-code-emu_jit_cap_state)):
      RV32 x2000 at 32 KB pays 1.2% for a check that is off there. It is
      the dispatcher's own time (2026-11-28, 403 samples to 483), spread
      over the loop's loads of `hot`: the compiler's allocation of the
      whole loop. Neither a per-core flag with the set-up out of line
      (ARMv7-M +1.8%, RV32 and PowerPC two points worse) nor marking the
      two tests unlikely (ARMv7-M -0.6%, RV32 +0.95%:
      `wip/jit-cap-unlikely`) fixed it. The F446's 32 KB default gets
      nothing from the check. And two mutants no host test sees: the stub
      ignoring the interrupt flag, and the limit ignoring the budget.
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
- [ ] **The loop kernels, what is left**
      ([jit/autovectorisation.md](jit/autovectorisation.md#phases)): the
      copy to the NUL and the dot product are on, for three frontends.
      G4MH has none, a CC-RH loop not being one block, and its census is
      not taken (the script does not load its binary), nor DOOM's nor a
      Linux boot's; the element-wise maps (`matrix_add_const`) were not
      built, having the dot product's trip counts; the counted copy and
      the fill are built and off, not paying on the F746.

## Linux

From the last measurements in [linux.md](linux.md).

- [ ] **FENCE.I flushes the whole cache**, not worth making local yet
      (at most 0.3 s of what was a 3.15 s boot,
      [linux.md](linux.md#fencei-what-it-costs-and-where-it-comes-from)):
      it would take invalidation by physical page and every write path
      tracked, DMA and inlined M-mode stores included. The boot is 2.02 s
      since the data TLB and the fetch table, so its share has grown, and
      it has not been measured again.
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
- [ ] **Room on the boards**, as `build-matrix.sh` links them
      (2026-12-23). The F746's ITCM: 15,008 of 16,384 bytes in RV32's
      default build, with the network, and 14,976 in G4MH's; 13,944 and
      13,480 without it for RV32 and PowerPC. The next thing placed there
      may not fit, and a build with the network off does not show it. The
      N6's ROM: 87% in the default build, and 98% with the vector unit
      and the network, whose RAM is at 96%.
- [ ] **The F446 with the network leaves its guest 760 bytes of RAM**
      (`f446-net` in `build-matrix.sh`; it was 5.4 KiB), so it links and
      no guest here can start on it. It holds the JIT, with 32 KB of
      code, 18 KB of block table and 12 KB of declined pcs: such a build
      wants `-DEMU_JIT=OFF` or smaller tables, and a check at link time
      that a guest has room.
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

## Guests

- [ ] **ARMv7-M**, from [frontend/armv7m.md](frontend/armv7m.md#not-done):
      the whole F746 firmware as a guest (it needs an STM32F746 machine
      model, which is a direction change), the IR and register allocator
      executed in a guest, and the board's answers kept as fixtures.

## RV32

- [ ] **The vector unit's SIMD lowering, what is next**
      ([backend/thumb2.md](backend/thumb2.md#the-guests-vector-registers-the-dsp-extension)):
      what GCC's own vector loops say is slowest against the scalar loop
      ([what a compiler emits](frontend/rv32-vector.md#what-a-compiler-emits)).
      First, the permutations and byte widening as instructions instead
      of a call (`vrgather`, `vrgatherei16`, `vzext`, `vwaddu.wv`):
      `deint`, `palette`, `delta`, `fir8` and `gray` are 2 to 2.5 times
      the scalar loop on the F746, and Helium has `VLDRB` gathers and
      `VMOVL`. Then the 1,580 calls left in those loops: `vfncvt.rtz`
      (532), segment loads and stores (508), `vluxei16` (276), `vlm.v`
      (96). Measure on `vloops`, a compiler's code, and not on the
      kernels written for an operation.
  - [ ] Still the helper's on every backend, and in no loop here: `vdiv`
        and `vrem`, `vadc` and `vmadc`, the saturating adds, `vsmul`,
        `vfwcvt`, `vfclass` and the estimates, `vsm.v`, fault-only-first.
  - [ ] On the N6 the masked widening and narrowing forms keep the DSP
        path, and the floats VFP's: MVE flushes subnormals to zero
        whatever FPSCR says, for at most 5.6% of `vfbench`.
  - [ ] A loop over an m4 or m8 group's words on Thumb-2 matters only
        under a 32 KB buffer, which no firmware with the vector unit has
        (F746 64 KB, N6 128): vecbench is 15.25 host cycles an
        instruction at 64 KB, 39.41 at 16. The accesses' copies first, if
        ever.
- [ ] **The RISC-V trace peripheral, and the trace buffer in the JIT**:
      capture a guest's execution -- its instructions, the values of its
      registers, its memory accesses. Stages 1 and 2 are done
      ([trace.md](trace.md)): E-Trace instruction trace through the Trace
      Control Interface into RAM, from the interpreter and from translated
      code, held to the specification's reference flow, and Sdtrig's
      trace actions on `mcontrol`. There is no Debug Module (Sdext, DMI,
      system bus access): a debugger reaches the TCI through the gdb
      stub's memory accesses. Left:
  - [ ] Stage 3, data trace (E-Trace chapter 8): the registers and the
        accesses the request names.
  - [ ] A source ID and a funnel, for more than one hart.
  - [ ] The actions of the trigger types Sdtrig does not have here
        (`icount`, `itrigger`, `etrigger`, `tmexttrigger`), and the TCI's
        external trigger inputs and outputs
        ([trace.md](trace.md#sdtrigs-trace-actions)).
  - [ ] Two readings nothing settles: whether real silicon's notify bit
        after an uninferable jump is the address's top, as 7.6.2's case 4
        reads; and which `trTeImpl` values say protocol 2.1
        (`RV32_ETRACE_STD_SUPPORT` reads 0.1,
        [trace.md](trace.md#the-standard-support-packet)).
  - [ ] What it costs. Traced, spread thin, with no fast path that paid
        ([trace.md](trace.md#what-the-encoder-costs)); untraced, 0.24%
        of RV32 CoreMark on the F746 under the JIT and 0.35% interpreted,
        for the hook's place in ITCM.
- [ ] **The vector extension past Zve32f**: Zve64x/f/d, then V and its
      `misa` bit ([frontend/rv32-vector.md](frontend/rv32-vector.md)); the
      UDB and Sail configurations wait for an arch-test pin with vector
      suites.
- [ ] **SM4's affine maps with GFNI**: `gf2p8affineqb` would do each of
      `sm4ed`'s and `sm4ks`'s maps in one instruction
      ([backend/x86_64.md](backend/x86_64.md#aes-ni-and-pclmulqdq)), but
      no CPU here has GFNI to test it on.
- [ ] **rv64**: propose a plan to extend rv32 to handle it, and implement
      it. The plan should include a way to handle the 64-bit registers in
      the IR and the JIT, and a way to handle the 64-bit memory accesses
      in the frontend and the JIT. The RVA profiles wait for it: RVI20U32
      is implemented, and RVA20 and RVA22 are defined for 64 bits alone
      ([frontend/rv32.md](frontend/rv32.md#profiles)).

## PowerPC

- [ ] **SPE under the JIT, what is left** ([frontend/ppc.md](frontend/ppc.md#the-spe-under-the-jit)):
      in `ppc_ir_spe` still, decoded at translation and called, the
      `evfs*`, and every load and store under a TLB, where an E page
      reverses each element (a page window that knows its byte order
      would let them in). The halfword lanes' unsigned saturating forms
      keep their sequences, and MVE on the N6 could do both lanes at once
      ([frontend/ppc.md](frontend/ppc.md#the-halfword-lanes-as-dsp-operations)).
      PowerPC CoreMark under the JIT, which runs no SPE, is 0.21-0.31%
      slower for it (against 280e5ad).
- [ ] **The MPC5675K's own core, and SPE2.1**: whether to model the
      e200z760n3, whose peripherals are already here, is open. It has 64
      TLB entries where this frontend's e200z759n3 has 32, and SPE2.1
      where this one has SPE 1.1 and EFPU2: byte and doubleword elements,
      ~530 mnemonics. The documents are in the tree: its core manual
      (`docs/ppc/e200z760RM.pdf`, which lists SPE2.1 as one-line tables),
      the definitions (`docs/nxp/SPE2PIM.pdf`, Rev. 1.0-2: pseudo-code for
      853 intrinsics, no encodings), and the encodings are binutils' (`as
      -mspe2`, `objdump -Mspe2`).
- [ ] **Anything to compare it with.** No e200 is attached and no other
      emulator is consulted, so a shared misreading of the manual is
      invisible to every check there is. Two more documents have been read
      against the core's: the MPC5675K reference manual agrees on the MMU
      except where it describes its own core
      ([frontend/ppc.md](frontend/ppc.md#the-mmu)), and SPEPEM disagrees
      on the guarded fractional MACs' -1.0 squared and on `evmwssfaa`'s
      saturation ([frontend/ppc.md](frontend/ppc.md#the-rest-of-the-spe)):
      only silicon can say which it does.
- [ ] Use CTU and FlexPWM to implement the MPC5675K's GTM equivalent, and
      plug it into the PCIe framework.

## armvX-m

- [ ] **The ETMv3/v4 trace unit, and the trace buffer in the JIT**:
      capture a guest's execution -- its instructions, the values of its
      registers, its memory accesses -- with the BPU's and the trace
      unit's registers in the core state and the buffer in the JIT.
      Designed ([trace.md](trace.md#armv7-m-the-etm)): ETMv4, as the
      M7's, from the retirement points E-Trace's stage 2 reports. It waits
      for IHI0064 in `docs/arm/` and for an oracle -- the Nucleo's ST-LINK
      has no parallel trace port, and whether the N6's trace buffer can be
      read through its probe has not been asked.
- [ ] **Vectors on the armvX-m frontend**: NEON is the A and R profiles'.
      What an M core has is Helium (MVE), ARMv8.1-M's, so it comes with
      ARMv8-M below -- the IR's vector operations and their Helium
      lowering, built for RV32's V, are there to receive it.
- [ ] **ARMv6-M in the ARMv7-M frontend**, which becomes armvX-m.
- [ ] **ARMv8-M in the armvX-m frontend**, with the N657's own map as
      ARMv7-M has the F746's (`emu_cpu_ops_t::guest_map`,
      [memory.md](memory.md#armv7-m)): its TCMs, its flash, its SRAM.

## m68k

The manuals are in `docs/motorola/` (the 68000's user's manual, the
family's programmer's manual, and the 68020, 030, 040 and 060's). The
machines asked for:
[Atari ST](https://fr.wikipedia.org/wiki/Atari_ST) first, then
[Amiga 3000](https://fr.wikipedia.org/wiki/Amiga_3000), with the
[68881](https://fr.wikipedia.org/wiki/Motorola_68881).

- [ ] **The 68000 frontend**: the core is in, interpreted and translated
      ([frontend/m68k.md](frontend/m68k.md)). What is left:
  - [ ] What costs *Gods* its speed under the JIT, being played: 45 host
        instructions an instruction on `wip/x86-flags`, from 81. Of them
        43% are translated code, 23% the picture drawn (`draw`, every
        frame even under `--warp`), about 20% the ST's events; then MOVEP
        and RTE, still stepped. Before that branch is merged: the build
        matrix on its last two commits, `arch-test-I` of one row at a
        time, and its account in `backend/x86_64.md`, `frontend/m68k.md`
        and `lessons.md` (the exit stub takes the pc in `eax`, which only
        a chained program tests).
  - [ ] Loading a disk, two fifths of it a block asking a chip for a
        register: near 400 host instructions, 260 of them the way there
        through the bus. And the ST's first 2 KB, which a block asks a
        helper for each time (3.1 M loads of the 200 Hz clock in
        Frontier's first 20 M instructions).
  - [ ] Dhrystone as a guest: its report is in doubles, and the
        toolchain's libgcc is a 68020's. CoreMark runs.
  - [ ] What SingleStepTests has no case of
        ([frontend/m68k.md](frontend/m68k.md#what-holds-it)): bus errors,
        whose frames are the address errors' by analogy, a divide by zero's
        flags, interrupts and traces. No 68000 is attached.
  - [ ] The F446 and the N6: the F746 runs its guests, on both backends.
- [ ] **An Atari 1040STE**: the ST is in, with a disk, sound and the STE's
      video ([frontend/atarist.md](frontend/atarist.md)); EmuTOS, *Gods* and
      *Frontier* run. What is left:
  - [ ] The blitter, which TOS 1.02 and later use when there is one.
  - [ ] The STE's DMA sound, its Microwire volume and tone, and the
        joystick ports at `FF9200`.
  - [ ] Colours changed inside a line, and the left, right and upper
        borders: a picture drawn as the beam goes and not a line at a time.
  - [ ] `.MSA` images, and a `.STX`'s changes kept beside it.
  - [ ] A fuzz target for the `.STX` reader, which takes a file from
        outside; its unit test cuts and damages one.
  - [ ] An optional 68881.
  - [ ] The machine on a board: a display, a disk and the RAM.
- [ ] **The 68020 to 68040**, the Amiga 3000's 68030 among them: their
      addressing modes and frames, and the MMU.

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
- [ ] **The readings only an RH850 can settle.** Every G4MH result rests
      on Renesas' documents, cross-checked where a second one exists
      ([frontend/g4mh.md](frontend/g4mh.md#what-rests-on-the-manuals-alone));
      what none settles: a read-modify-write refused for both read and
      write setting both detail bits, DISPOSE's order, LD.DW's odd
      register in MEI, `SVLOCK` binding `LDM.MP`, and the reserved
      encodings. A U2B board, asked the way `tests/armv7m-diff/` asks
      the F746, is the way to close it.
