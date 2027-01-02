# rv32cortex-m — working notes

A retargetable 32-bit ISA emulator for ARM Cortex-M hosts. The guest drives
the host's real peripherals through an identity-mapped passthrough window, so
**peripheral drivers live in the guest, not in the emulator**. Keep it that
way: adding a GPIO or UART driver to `src/platform/` is almost always the
wrong fix.

## Layout

Detailed notes live under `docs/`, split by platform and by
platform/frontend pair — memory maps, peripheral policy, what has been
measured, and **to do / investigate / discarded** for each:
[`docs/Architecture.md`](docs/Architecture.md),
[`docs/frontend/`](docs/frontend/), [`docs/backend/`](docs/backend/),
[`docs/jit/`](docs/jit/README.md),
[`docs/host/`](docs/host/README.md),
[`docs/stm32f446/`](docs/stm32f446/README.md),
[`docs/stm32n6/`](docs/stm32n6/README.md),
[`docs/rp2350/`](docs/rp2350/README.md),
[`docs/linux.md`](docs/linux.md), [`docs/games.md`](docs/games.md),
[`docs/trace.md`](docs/trace.md), and
`docs/<platform>/<frontend>/README.md`. [`docs/TODO.md`](docs/TODO.md)
holds what someone wants done, and nothing else: what is done, and every
limit measured and left, is described where it belongs.
[`docs/lessons.md`](docs/lessons.md) is the full account of every rule at
the end of this file.

Three axes, independent of each other:

| axis | what it decides | selected by |
|---|---|---|
| platform | where it runs | `EMU_PLATFORM=host\|stm32f446\|stm32f746\|stm32n6\|rp2350` |
| frontend | what it emulates | `EMU_GUEST_ARCH_{RV32,G4MH,PPC,ARMV7M,ARMV8M,ARMV8M_TZ,ARMV81M,ARMV81M_TZ,ARMV6M,M68K}` |
| backend | how it executes | `EMU_JIT=ON\|OFF`; `--jit` on the host runner |

```
include/emu/   src/emu/          ISA-agnostic runtime: bus, regions,
                                 passthrough, NS16550 console, ELF loader,
                                 the frontend registry -- and the IR, the
                                 JIT framework and the glue between them
               src/backend/      IR -> host code: thumb2/, x86_64/
include/rv32/  src/frontend/rv32/  RISC-V RV32: hart, CSRs, decoder,
                                 interpreter, IR translator, CLINT, APLIC
include/g4mh/  src/frontend/g4mh/  Renesas RH850 G4MH: core, decoder,
                                 interpreter, IR translator, INTC
include/ppc/   src/frontend/ppc/   NXP e200z7: core, decoder, disassembler,
                                 interpreter, IR translator, EFPU2
include/armv7m/ src/frontend/armv7m/  ARMv7E-M: core, decoder, interpreter,
                                 IR translator, NVIC; and ARMv6-M
                                 (armv6m.c), ARMv8-M, the same with
                                 TrustZone (armv8m_tz*.c) and ARMv8.1-M
                                 (MVE), each a frontend of its own over them
include/m68k/  src/frontend/m68k/  MC68000: core, decoder, disassembler,
                                 interpreter, IR translator; the 68020's,
                                 68030's and 68040's (m68020_*.c); st/, the Atari
                                 ST, TT and Falcon, and amiga/, the Commodore
                                 Amigas, each a frontend of its own
               src/platform/     host runner; common/, mcu/ (every
                                 microcontroller), stm32/ and one directory
                                 per board
```

Every frontend has an interpreter and a translator to the shared IR;
there is no per-host translator anywhere.

**`include/emu/emu_cpu.h` is the contract**, and the note at the top of it is
the thing to read before adding a frontend or a member. The rule it lives by:
`run` executes a whole budget behind one indirect call and every other hook is
setup or fires on a trap. Nothing in that table may end up on a
per-instruction path — a single extra *direct* branch on the fetch path
measured 9.3% on CoreMark.

The frontends are symmetric. `rv32_frontend.c`, `g4mh_frontend.c`,
`ppc_frontend.c` and `armv7m_frontend.c` are the same file with different
contents, which is the intended shape: if a new one needs something none
has, it probably belongs in `emu_cpu_ops_t` rather than in a platform
`#ifdef`.

## Build, run, validate

All of it -- every configuration, every option, the console settings, the
network build -- is in [README.md](README.md) and under
[docs/](docs/Architecture.md). Do not duplicate it here; a recipe in two
places is a recipe that disagrees with itself, which is how this file
came to document an `RV32_PLATFORM` option that has never existed.

What belongs here is only what the recipes do not say:

```sh
./scripts/run-arch-test.sh      # 659/659; EMU_EXTRA_ARGS=--jit for the JIT
./scripts/run-arch-test.sh --misaligned  # 672/672: the *default* build
./scripts/run-riscv-tests.sh    # Berkeley suite, 77/77; EMU_HOST=<a wrapper
                                # adding --jit> for the JIT -- it takes no flag
./scripts/build-matrix.sh --test # every configuration, and its ctest
./scripts/report-figures.sh     # figures, with the cache vars that set them
./scripts/check-doc-flags.sh    # every -D flag in the docs exists
./scripts/check-console-width.py # every console format fits its buffer
./scripts/run-probe.py PROBE.S  # emulator vs Sail and Spike, for what no
                                # suite covers; scripts/fetch-spike.sh first
tests/guest/same-as-spike.py EMU BIN ELF END ISA  # a guest's printed
                                # lines, both backends against Spike's
tests/trace/etrace_data_check.py ...  # E-Trace's data trace against Spike's
                                # accesses, every shorter form and Siemens'
                                # encoder; etrace_check.py: the instructions'
./scripts/run-linux-m68k.sh EMU  # Linux on an Amiga 4000/040, to 73 checks of
                                # a first process of ours (docs/linux.md)
./scripts/gdb-check.sh BUILD    # a real gdb against each frontend's stub
./scripts/vusb-check.py run EMU VUSB.bin  # a guest that is a USB device, asked
                                # all a PC asks, over USB/IP; `tty /dev/ttyACM0`:
                                # a board's; vnet-check.py: a guest's network
./scripts/callgrind-ab.sh OLD NEW [ROW...]  # host instructions, two runners;
                                # exact, so one run a side; both built
                                # -DEMU_LTO_PARTITION=one
BOARD_SRC=<worktree> ./scripts/board-measure.sh NAME SECS -D...
                                # a firmware built from that tree, flashed,
                                # run: ratio, wall clock, translations, CRC
./scripts/board-pc-profile.py ELF  # where a -DEMU_PC_PROFILE=N firmware
                                # spent its time, by function and line
./scripts/board-jit-dump.py CAPTURE --classes  # with -DEMU_JIT_DUMP=ON:
                                # the time in translated code by block,
                                # and by what each host instruction does
./scripts/loop-census.py RUNNER GUEST.elf...  # a -DEMU_JIT_LOOP_CENSUS=ON
                                # runner: the loops worth a kernel, their
                                # trip counts and shapes
./scripts/fuzz.sh SECS [ISA|m68k-later|rv32-vec|rv32-v|ir|rv32-mmu|rv32-vm|rv32-spike|rv32-v-spike|rv32-vm-spike|g4mh-mpu|armv6m-mpu|armv7m-mpu|armv8m-mpu|armv8m-tz-mpu|armv8m-tz-idau-mpu|armv81m-mpu|armv81m-tz-mpu|armv8m-tz-etm|armv81m-tz-etm|ppc-spe2|ppc-tlb|elf|upload|floppy|gdb|virtio|virtio-board|telnet|dhcpd|unit|all]
                                # a frontend's interpreter against the
                                # x86-64 JIT, under ASan/UBSan; `ir`: random
                                # IR blocks, before the passes against the
                                # compiled code; `rv32-mmu`: Sv32, PMP and
                                # the data TLB against a walk from the spec;
                                # `rv32-vm`: the same in S/U code, fetch and
                                # the JIT's probe; `rv32-vec`: rv32 with
                                # Zve32f, `rv32-v` with V; `rv32*-spike`: the
                                # interpreter beside a hart of Spike's;
                                # `ppc-spe2`: ppc with
                                # SPE 2.1; `unit`: the unit tests, once, in
                                # that tree; `*-mpu`, `ppc-tlb`: an
                                # MPU or TLB against its manual, one
                                # instruction a step; `*-etm`: the trace of
                                # both backends, by the byte; `elf`, `upload`,
                                # `floppy`, `gdb`, `virtio`: what arrives
                                # from outside the guest; docs/fuzzing.md
./scripts/fuzz-mutant.sh SECS ISA FILE OLD NEW  # break a line on purpose
                                # and see whether that fuzzer notices
./scripts/unit-mutant.sh BUILD FILE OLD NEW  # the same, for the unit
                                # tests: a fix reverted, the failures named
./scripts/mutate-file.py BUILD FILE --guest G.elf  # every line of a
                                # file broken in turn; what nothing noticed;
                                # --test test_NAME: that unit test alone,
                                # and the next when given again;
                                # --again LOG: what survived before;
                                # --changed HEAD: the lines not committed yet;
                                # --in SRC.c: for a FILE it includes
./scripts/probe-mutant.sh BUILD FILE OLD NEW PROBE.S...  # and for the
                                # probes, both backends: the registers named
./scripts/fuzz-dict.py [--check] # the device dictionaries' tokens, from
                                # the assembly written above each
./scripts/ir-guest.py EMU [CORPUS] [--cpu m7,m33,m55]  # fuzz-ir's corpus
                                # through the Thumb-2 lowering and Helium's,
                                # as a guest of our own Cortex-Ms: no board;
                                # --mutant FILE OLD NEW, --mutate FILE
tests/guest/armv7m/fpmix.py --cpu m7|m33|m55 --seed N  # blocks of scalar
                                # floating point, for fpmix.c: both backends, a
                                # board; fp-lowered.py: and none was stepped;
                                # vecmix.py: of Helium
./scripts/ir-board.sh [CORPUS]  # the same on the F746, which is no
                                # reading of ours
./scripts/ir-board-mutant.sh FILE OLD NEW [CORPUS]  # break a line of
                                # that lowering and see whether the
                                # replay notices; run it from a worktree
./scripts/n6-free.sh [SERIAL]    # the N6 when no probe reaches its core
./scripts/check-icache-sync.sh [TREE]  # the F746: the JIT's cache maintenance,
                                # its buffer in SRAM1, where its absence shows
tests/armv7m-diff/run.py ...    # the ARMv7-M frontend against a real M7,
                                # ARMv8-M's against an M33 (--board rp2350,
                                # its SRAM alone; --suite tz: both of its
                                # states; --suite mp: both of its cores),
                                # ARMv8.1-M's against an M55
                                # (--board n6; --suite pmu: what each event
                                # of its performance counters counts);
                                # --suite dbg, tzdbg: breakpoints, steps and
                                # whose DebugMonitor is;
                                # --answers FILE replays what it answered
                                # (ctest armv7m-board-*), --pack makes one
tests/armv7m-diff/lock.py --board f746|rp2350|n6 ...  # a fault where none can
                                # be taken, one case a run through the probe:
                                # what stops the core run.py cannot ask;
                                # --one-state, for the core without TrustZone
tests/m68k-check/sst.py BUILD/m68k-sst --jit  # the 68000 against 317,500
                                # cases of a microcode model, both backends;
                                # scripts/fetch-m68000-tests.sh first
tests/m68k-check/later.py BUILD/m68k-later --cpu 68030 [--storm] [--jit]  # the
                                # 68020's, 68030's and 68040's against
                                # a model written apart; --storm: every page
                                # comes and goes under them
tests/m68k-check/fpsp.py BUILD/m68k-fpsp --as M68K-AS  # the 68040's FPU
                                # with Motorola's own package as its guest;
                                # scripts/fetch-fpsp.sh first
tests/m68k-check/fpu.py BUILD/m68k-fpu  # the 68881 against exact integers
                                # and mpmath, each case by the calls and
                                # through its interface registers
tests/m68k-check/dsp.py BUILD/m68k-dsp  # the Falcon's DSP56001 against a
                                # second model, from the manual's tables
tests/guest/amiga/boot-kickstart.py EMU roms/Amiga/Kickstart  # each
                                # Kickstart there is, from a floppy and a hard
                                # disk that it makes, with a command typed
tests/guest/amiga/workbench.py EMU roms/Amiga/Kickstart roms/Amiga/Workbench
                                # and what each Workbench's commands say
tests/m68k-check/mpp.py EMU --as M68K-AS --jit  # the Atari ST's picture by
                                # the pixel, against routines timed on the
                                # machines; scripts/fetch-mpp.sh first
```

**Run both RISC-V suites.** They cover different things: a regression
only the Berkeley suite catches (`rv32mi/csr`, when F was added) sits
unnoticed if only arch-test runs. Keep their `-march` in step with what
`misa` advertises, or `rv32mi/csr` fails by design and looks like a bug.

**The Thumb-2 backend is exercised on a host one block at a time and no
more** (`ir-guest.py`: its lowering, and what it emitted, run by our own
Cortex-Ms). What is between blocks, and time, is a board's: flash a guest
and read the UART; this has caught JIT bugs both x86 suites passed. Hardware is a Nucleo-F746ZG, console at 921600 on
its ST-LINK's virtual COM port, opened by `/dev/serial/by-id/`; build
`-DEMU_NET=OFF` to keep the UART a console. `--connect-under-reset` is
the default in the `flash` targets because this firmware never idles.

**`isatest` on the board is necessary and nowhere near sufficient.** It
never fills the code cache and finishes in a tenth of a second, and two
defects sat behind those facts while it passed (a compaction that moved
chained jumps; a cycle counter wrapping at 19.9 s). Follow it with
CoreMark x2000 (`-DRV32_GUEST=coremark -DCOREMARK_ITERATIONS=2000
-DEMU_MAX_INSN=0`) **at `-DEMU_JIT_CODE_BYTES=32768`**, about 55 s, timed
from the host end too -- **and check it ran past 19.9 s**: x650 was this
check at 78 s, and by 2026-11-19 the JIT ran it in 12, crossing no wrap.
The 64 KB default neither crosses the wrap nor evicts: right for a
performance figure, wrong for this.

## Rules learned the hard way

Each rule is a line or two and the number or symbol that proves it.
Every one has a story -- what happened, the false starts, the instrument
that finally told the truth -- in [docs/lessons.md](docs/lessons.md),
in the order found; search it for the symbol. Reference material (what
is implemented, the figures, how a block is specialised) lives in the
rest of [docs/](docs/Architecture.md). A new rule goes in the theme it
belongs to here and at the end of lessons.md in full.

### The seven

Each has cost more than one session, and every one recurred.

1. **A trap only reports if something catches it.** In a flat guest with
   no vector table an exception lands on ordinary code and carries on
   silently. Give every guest a handler that names its cause and its
   slot, on day one (G4MH, PowerPC and the CC-RH guests each paid for
   not having one).
2. **One weak test is worse than none**, because it reads as coverage.
   Test the awkward input (NaN, `cond=15`, -1, shift 0 and 32), never
   assert a value the implementation computed, and confirm a fix by
   reverting it and seeing the failure name the mechanism.
3. **Identical counters mean the code never ran**, not that nothing
   regressed. A perfect null result is the loudest signal here; the
   first suspect is the instrument.
4. **Every translate-time read of mutable state is a staleness bug until
   proven otherwise** -- and too coarse a flush is as wrong as too
   narrow, and quieter.
5. **Measure; do not reason.** Interpreter-in-SRAM, the register cache,
   the shifted-operand fusion, a decode cache: sound arguments, all
   measured worse.
6. **A flag or invariant quoted in prose is not a tested thing.** Grep
   for the *readers* of every option, field and mode
   (`scripts/check-doc-flags.sh`; 4 of 52 options were read by nothing).
7. **A figure that is too good is the instrument until a second clock
   agrees.** A board run showed the JIT 5x ahead while taking twice as
   long by the wall clock: CYCCNT had wrapped.

### Tests that pass without testing

- **A pass pattern without a fail pattern passes a failing run**: PowerPC's
  isatest printed FAIL lines and its end marker, and its ctest matched
  only the marker (fixed in 83115b8).
- **Two readings late by the same amount agree**: CoreMark's ticks were equal on both backends by
  two instructions' lateness at each end, and 2 apart at 57 of 80 sizes of the code buffer, on
  `main` too; only the row that compacts on the host (`host-evict`) ever stood at another
  (`SAME_NEAR`).
- **"Nothing failed" also passes when nothing ran.** Assert something only
  a completed run produces (`PPC-ISATEST-END`); a capped run is a verdict
  of its own (riscv-tests reported 77/77 while 64 of them looped in their
  own handler) -- and match the words of success, not the absence of a
  failure's: "No control block found" passed for a console -- and so is a capped reference: run-probe.py stopped Sail
  at 5,000 instructions of a 10,000 loop, and the sums read as a
  three-way disagreement; a probe ends by parking, so it is run 1,000
  instructions longer and must have the same registers. An empty corpus is the same: `ir-board.sh`
  called 0 inputs "clean" after a `cp *` too long to run -- and so are
  two empty files compared, "the same as Spike" -- and a corpus that holds
  none of what it is for: of 3,419 inputs replayed for `EMU_IR_SPAN`, 45
  had one. And ctest's "100% passed" counts the skipped: 22 of 193 in a
  worktree without Spike, EmuTOS and the 68000's cases (`build-matrix.sh`
  says so now). Print how much was compared, and the status of the run itself: `fuzz.sh; tail` exits as
  `tail` does, over an AddressSanitizer report -- and six mutants were
  "not found (exit 127)", the shell's word for a fuzzer it never started.
- **A comparison keyed by name keeps one line a name**: `run.py` read the
  system suite into a dictionary, and 127 of the M55's 362 lines, rows of a
  table under one name, had never been compared, nor the M33's; "tests 235"
  beside "362 lines" said so. And a control that reads zero too was reading
  the last run's output: delete it before the run.
- **An even draw is not a fair one**: a row in 198 at random found 26 of 44
  faults in the M55's translator, weighted to loads, stores and lr all but
  one. One build with each fault behind an environment variable asks them
  all in parallel -- and what survives may break a line nothing reaches.
  Nor is a small draw a verdict: 14 of the DSP's 89 survivors died of 60,000
  cases in place of 2,000, in which LSL had been drawn three times.
- **What a tool leaves out by name is asked by another that does not**:
  `spe2.py` skipped `evsubfaddwxss`, its page having two names, and the core had
  not got it; a sweep of 589,824 words against objdump did. And a tool of the build is built
  with the build's options: `ppc-dis` was the default core's, and "0 apart" was
  about SPE 1.1.
- **What a suite cannot ask is written down as if the part had been asked**: "BFHFNMIGN is
  kept and does nothing" was the emulator, and on the M7 it works; six things were wrong where
  no fault can be taken, since a suite that is one run stops at the first lockup. One case a
  run, through the probe, is half a second (`lock.py`).
- **What a question leaves to chance is answered by chance**: all of the N6's 31 differences of
  621 were a register filled by the bus, a frame that the stack happened to hold, an address of
  the compiler's and a PRIMASK of its boot's (`lock_act.h`).
- **A guard for one target's inputs is run on every target**: the check that a
  seed fits one input stopped `fuzz.sh ppc` and `all`, whose `*-edges` are made to
  be cut, and only a target added beside them showed it.
- **Run the tests themselves under the sanitizers**: four of the unit tests read
  what was not theirs, one from an odd pc that no 68030 has (`fuzz.sh unit`).
- **A harness must not be compiled into what it tests**: its copy loops had
  become DLS and LE, whose meaning LTPSIZE changes.
- **A harness narrower than the value passes against the bug.**
  `CHECK_EQ` casts to `uint32_t`; doubles compared their low halves.
  `CHECK_EQ64` exists. A checksum of rotate-and-XOR is linear: a uniform
  error over a 32-word fold cancels when it flips an even number of
  bits -- the vector probes' `MIX` multiplies now. It recurred: `m68k-sst`
  compared the periods in 32 bits, and 317,500 cases passed over a
  `(uint32_t)-2` that put the 64-bit clock 4 G ahead at each DIVS of two positives.
- **An A/B that reports zero failures may not have changed anything.**
  Assert the edit's match count; disable *every* site (the second
  halfword check caught what the first missed); a failing build looks
  like a passing run (`grep -c` hid one).
- **A conditional test must be shown to compile somewhere you run it**
  (`#if G4MH_MPU_ENTRIES <= 31` was false at the default); and when
  asserting nothing was corrupted, snapshot all of it.
- **A staleness test shows reuse in its counters, or it has not
  asked**: fuzz-rv32-vm fenced after every run and reported 76,295
  translations and 76,295 block entries -- nothing found twice.
- **A trap from `ecall` or an illegal CSR is the interpreter's**: SYSTEM
  is declined, so E-Trace's stage-2 guest faulted none in translated
  code until a load in a hot loop did (`etrace.c` `work2`); and an
  interrupt a block's store raises comes at the block's end -- follow
  the store with a declined CSR read in the same `asm` to make both
  backends take it at one place. And a pure function a guest calls
  twice with one constant is called once: GCC dropped the traced
  `spin()` (rows +1 where 1,800 were due); pass a volatile.
- **Put the event where the behaviours differ.** A fault at a block's
  first instruction cannot see a translator's mistake about the middle;
  a reserved PTE at the leaf cannot see a skipped check; a cache test
  must hit the cache (`-- dtlb -- fills`); a check must run after the
  mechanism arms (mmiobench's second `verify()`). A JIT that misreads
  an instruction into an invalid one only declines it, and the
  interpreter gets it right: test with code whose wrong reading is
  another valid instruction (`cases.py`'s little-endian routine).
- **What ends a test must not write what it compares, nor what numbers it
  set it**: 230,000 runs of the 68000's words ended at `STOP #$2700`,
  which writes SR, and passed with MULU's flags left out; and their CCR
  was the word's low bits, whose X is 0 in every ADDX
  (`test_m68k_jit.c`, SR stored first, `test_values`).
- **A test of "re-decide when X changes" needs X to be the only change**
  (PowerPC's TLB write followed straight by a branch), and a JIT's keys
  are tested only by running an address twice under different state --
  loop first, then call.
- **Random operands miss relations**: equal operands, `INT_MIN / -1`,
  zero divisors -- named in `cases.py`'s docstring and still missing
  from `spe.py`, built on it, until three of 46 mutants survived -- and
  ties: a clip's rounding shows only on small values
  at an exact half, which no fuzz-ir input reached until kind 17 moved
  one small value into the source (63 s, against none in 120 s) --
  small counts alone had not: put in the whole relation; `vecround.c`
  builds ties by construction. Mutation testing finds the class; put the
  relation in. And a
  mixed run spreads a corner thin: `evmwhssf`'s -1.0 squared met none of
  8,000 mixed `spe.py` cases, and six of 4,000 of its class alone.
  An MPU's limit taken as exclusive needed the MPU on, code still allowed
  to run and one address in 32: 250,000 runs missed it, a step that draws all
  three finds it in 4,000 (`fuzz_armv7m_mpu.c`, step 5).
  A relation of several draws is drawn by one byte: a `vfirst` that
  counts each word from 0 needs 128 elements, all active, the first word
  clear, and 504 replayed inputs had it nowhere (fuzz-ir's kind 25). And
  what a generator repeats hides an offset: masks of period 8, in sectors of
  multiples of 8, read right from the wrong sector (`fuzz-floppy`). And 1,018
  lines equal to Spike's had `INT_MIN / -1` in none, each operand's corners drawn
  by itself: half of the elements are something to the other operand now
  (`relate`, vecall.c). And 53 million instructions beside Spike's wrote a CSR
  often and seldom with a value that says anything: ones, zeros and two halves
  written to each, six inputs, found two defects in the first run
  (`every-write-of-*`).
- **A long stretch of ordinary code asks what nobody thought of**: every POP asked of
  the M55's counters had one register beside the pc; that two make it a load was three
  too many in a run of the harness itself (`popped`, armv81m_pmu.c).
- **New bits of a configuration go through the old mask**: an M0+'s fuzzer kept the five that
  the core has a use for, and 44,729 inputs agreed about a trace buffer that none of them had.
  Six mutants lived; "0 touched a device" had said it of a seed that touches one seven
  times (`CFG_MTB_BITS`).
- **What a unit has is asked of units that are not here**: 41 mutants of "has this FPU the
  instruction?" lived on an emulated M33 and M55. Made a function of its registers, a host asks it
  of an M4's too (`vfp_shape.h`).
- **Before drawing more, ask how many of the inputs get there**: a trap in place
  of the line. Mutants lived through 4,000 inputs that reached it in one of 150:
  its numbers were ones no instruction can hold (`draw-exits.py`). And a way out for
  odd data is drawn odd data: a broken line of Helium's was seen by 7 inputs of 1,262, and
  20 of a corpus of 31,266, and by 15 of 400 drawn for it (`draw-floats.py`).
- **A permit is as narrow as what it permits, or it hides the next defect**: three
  of `fuzz-rv32-spike`'s asked for the CSR and not for the difference, and each hid
  one that was known; every saved input replayed on the code from before showed it.
- **What an instruction may not have is asked apart from what it does**: with vl 0
  it does nothing or traps, so each vtype is asked 32 choices of registers in a
  row, and only where they trapped is compared (`rows`, vecall.c).
- **Two ways of one thing agree on the lines they share**: a vector store was made
  by the copy and by the element, 60,000 times, and one skipped by both while a
  reservation stood passed (`test_rv_vec.c`; a third time without one) -- as did one
  that said "done" of a misaligned access and made none, until the test worked out by
  itself what has to fault (`off`). The count of faults had said so: 18,052 for 23,012.
- **A count of runs is not a count of questions**: a fuzzer's first 12,000 from
  an empty corpus are a few bytes each, and passed an MPU whose regions were
  twice their size; 500 files of 700 random bytes find it in five seconds
  (`fuzz-armv6m-mpu`). And what faults first hides what is behind it: 59% of
  its instructions faulted, unaligned or in no memory, before the MPU was asked.
- **A test that builds a register with the code's macro has the code's mistake**:
  `PMCTRLn`'s event was read from bits 7:1, where the manual has 15:8, and the
  counters' tests passed (`test_events`: the words are the manual's). And one that
  looks for a word in all that is printed finds it on another line (`test_dump`).
- **What may differ is kept with its exact answer**: 148 lines of 8,438 are not the
  boards', each written down with its reason and the sum of what the emulator says, so
  that one permitted for a reason cannot hide another (`etm-permitted.txt`).
- **State a harness leaves at nought is a question it never asks**: 385
  instructions ran by both with FPCR 0, and with any in it translated code
  noted FPIAR for BSUN, which the interpreter does not (`any_unit`).
- **What a run writes beside its answer is an answer**: the M7's trace was held to
  the board's by 2,182 questions, all interpreted, and the first minutes of a fuzzer
  that compares both backends' by the byte found an interrupt dated an instruction
  early and the one before it told twice, both older than the work
  (`etm-interrupt-by-the-dispatcher`).
- **What a checker declines is counted by its cause**: `EMU_JIT_DIFF` declined 414 of
  ARMv7-M CoreMark's 520 blocks, "for a literal" by its document and the list, and 2 were: the flag
  word had been moved past the state it kept (`diff_words`, 298 checked). And what it found it
  printed, which failed no test: a host's run ends there now.
- **State a harness keeps and does not compare is a question it never
  asks**: fuzz-ir accumulated the FP flags and left them out of
  `same()`, with a comment; `VCMPE` made `VCMP` passed 14 inputs made to
  show it. Compare what the reference has exactly, where it has it
  (`fe_exact`) -- and give it what it has not: it said nothing of the flags of a
  vector's arithmetic, and FPSCR not put back passed that replay and a guest on the
  N6 (`vf_ref_arith`, in integers).
- **What the boards cannot be asked is held to the manual's table, not to a sentence of it**: a probe
  has the vector catches, so no suite does; "a stacking error is VC_INTERR's" was written as "as
  well", and a stack limit's fault was nobody's. 31 mutants of it lived; each of 19 causes by each of
  eight bits leaves none (`catches`). And a stop asked for by the last instruction of a slice was
  forgotten, which only a budget of two shows (`stands_aside`).
- **A surviving mutant may be a line that does nothing**: three of
  four SysTick-flag mutants passed a latency test written for them,
  because `scs_write` sets the flag for every SCS write first. Read the
  path for another line doing the same, and break that one (80
  instructions late; 380 without it). And a fast path's test is mutated
  term by term: E-Trace's quiet row kept its privilege term unasked
  until the guest put branches before an `mret`. A check two layers make
  survives a mutant of either: the SPE word loads' alignment, which the
  backends' inline guard tests too -- and a range written in three places
  survives each of its mutants: write it once (`odd_chip`, tt_machine.c).
  And a condition that cannot be false is a question put in the wrong place:
  E-Trace's flag of a trace lost was cleared "if enabled" where tracing starts,
  which it always is, and the TCI clears it at the enabling (`overflow_clear`).
- **A file whose mutants live is a file to read again**, not tests to add: 144 of
  the TPTM's 248 did, and beside its section seven things were wrong, two of its
  interrupts' channels among them, that tests written from the code would have
  held in place. A model clocked a period at a time cannot be one out where a
  formula is: the OSTM's first period was `CMP` (`test_g4mh_timers`).
- **A table of constants is asserted cell by cell**: 17 mutants moved the TT's
  picture by a line or a period in its frame, and its frames' lengths and
  every mode's pixels were right all the same (`k_mode`, test_ataritt.c).
- **Two layouts are one more variable**: 60 of 28,000 cases differed between
  the board and the emulator by where each image's linker had put a buffer
  the base register pointed at. Both images have their data and stack at one
  address now, and nothing is masked (`rp2350_emu.ld`).
- **What a case does not use holds noise, not the value that would do**: a
  blitter's line of one word uses its first mask, the test wrote the same
  one in the last, and 6,000 rectangles passed a mutant that used it
  (`bl-firstmask`). And a register nobody set holds what each simulator's reset
  left there: compared with Spike, that is a difference (`k_rs1`, vecall.c).
- **A check named for a bug starts from the value the bug destroys**, and
  resets what it depends on inside the case -- a model too: `efpu.py`
  cleared SPEFSCR's SOVH and OVH on every FP instruction, and agreed
  with the code that kept them for as long as no input set them.
- **A test of a fault checks the address and the cause**, not that it
  faulted or that some handler ran: `dcbz` reported DEAR 0, a fetch fault
  arrived at +8, and an unrelated exception reaching the same handler
  passed three versions of one test -- and where it stopped: FXE without
  its vector ran NOPs into another HALT.
- **A crossing is tested from both sides, and where only it can have
  put the value**: removing G4MH's flag pack around SET1 also disabled
  the unpack, so the Z it wrote was lost, not the CY it read; and no test
  ending at a HALT could see the run wrapper's pack, because the
  interpreter packs first (`test_jit_flags_*`).
- **A coverage instrument must get past the gate it measures behind**:
  out of reset CU0 is clear, every FP instruction was UCPOP, counted as
  executed, and two declined ones sat in a 251/251
  (`g4mh-instruction-coverage.sh` sets CU0 and CU1 first now).
- **A compiled guest finds what hand-assembled tests by the same author
  cannot**: one 90-line C guest found three G4MH defects in a row, and an
  expectation written from the shape of a number disagreed with a correct
  divide. So does a real program: *Xenon 2* wrote to the ROM and over the words
  a 68000 has fetched, and a test had counted our wrong answer as the right one.
- **A column left out of a comparison is an answer nobody has read**: the two
  words in each SingleStepTests' case's queue had said it for two days (`held`,
  `m68k_sst.c`). And a program that ignores its input: read what it compares
  before suspecting the device -- the pointer was two lines too high.
- **A timing-dependent multicore test tests the scheduler.** Pass at
  quanta 1, 4 and 64; `tests/guest/same-at-any-quantum.py` requires the
  same output and retired count across slicings.
- **A property no output can show is asserted where it is made** (the
  FreeRTOS round order, which two mutants left output byte-identical; how far
  a core goes without asking whose an address is, which shows only with memory
  on both sides: four of 18 faults, `part_windows`).
- **A harness's defaults are part of its question**: 25 of the M7's 115
  system answers "differed" because the runner gave 1 MiB of RAM where the
  board has 320 KiB (`run.py`, `--ram 0x54000`). And a test of a collision
  needs more keys than slots: 4,096 contexts on one pc, not two.
- **A pair of cores asks what one never did**: ICPR written while an
  interrupt's line is up leaves it pending, and every Cortex-M here cleared it
  until a FIFO held its line (`mp.c`; the F746 agrees). And an interrupt
  pending behind a disabled line was looked at every instruction, half the
  interpreter's speed with every test green (12db6a83).
- **A harness's structure is laid out as the core's, and an assertion says so, not a sentence**: two
  mutants that took a call out lived, one of two ways to a register being run by no replay. Which of
  them guests take I wrote down the wrong way round, until it did not compile
  (`EMU_IR_NATIVE_V_REACH`).
- **Ask the sibling cores what one core's extension made you ask**: questions
  written for TrustZone's frames and fault addresses, put to the M7, the M33
  and the M55 without it, found the three wrong on 109 of 258 lines, and then
  in four more ways -- MMFAR and BFAR are one register, a fetch faults before
  EPSR.T is looked at (`sysret.h`). And ask the younger what its elder
  answered: a stub that opens the gates lets a frontend with TrustZone be
  given every stored answer of the core without (`run.py --behind-gate`).
- **A board's answers hold what was asked of the board**: 253 of 882 mutants of the
  M7's trace units gave back all 384 lines of the F746's, and the questions that
  they named found five defects, a comparator with a bit set under its mask, which
  matches nothing, among them (`address-masked`, `swo.c`); and one of the ETM's 46 a
  trace cut short of the next branch, under a note that blamed the part (`windows`).
  Then look at the answers: 132 of those questions had the comparator off, "nothing"
  from both, and read as 2,375 lines with none that differ.
- **A reset written through two views is written twice**: the suite's cleared
  FPCCR by the Non-secure alias last, and took LSPEN, which both states share,
  off again; three tests of the lazy save never had one, and 3,404 lines agreed
  with the part. The coverage of a run said so.
- **A test compiled only with another frontend's option has not run**: the
  decoder's agreement over the encodings, extended to TrustZone, sat in a file
  only ARMv7-M's build compiles: 201 differences the first time.
- **Two clocks that push each other are asked which is ahead**: an access to an
  Amiga's chips moved the bus two slots and charged a 25 MHz processor less, so
  the chips stood still until it had caught up and a timer read 0 round 1,500
  turns; the 68030 hid it, being slower (`test_no_faster`).
- **A table folded into a rule is held to the whole table**: the 68881's
  times, a register's plus one number a format, passed three spot checks and
  were one period out in 152 of the manual's 190 entries (`test_periods`).
  And dialogues written by hand let 168 of 538 mutants live: every case of
  the arithmetic's check goes through the interface registers too now
  (`m68k_fpu.c`, `talk`), which left 70 -- and 8 of those were holes still,
  under a commit that said 28 were left, from a listing cut short.
- **A mutant is judged by the test as it was last built**: nine of 60 survivors
  were caught already, by tests written for them and linked from an object made
  before those (`mutate-file.py` builds first now).
- **A guest's figure is about the commit that ran it**: ARMv7-M's
  mmiobench read 0 failures at 7223b08 and 96 from the next commit, which
  made stores' bus errors imprecise, until a sibling guest was run
  beside it. Rerun every guest that asserts a behaviour you change.
- **A handler that repairs everything cannot see what should not have
  happened**: 640,000 cases in a storm of page faults agreed with a write
  reported as a read, and a refused write that nothing had asked to refuse;
  153 of 607 mutants of the 68030's faults lived until each word of a frame
  was asserted (`test_fault_words`).
- **A shortcut that only saves time is held by a time**, or by asking that it
  was taken: every mutant of the
  DSP56001's skipped waiting loops passed until the test asked the clock, and
  355 of 731 of the 68020's translator, most of which gave the instruction back
  to the interpreter, until 385 ordinary ones were to stay in translated code
  (`m68020_ordinary.h`); the quick arithmetic, 120 left, 32 once what it may
  refuse was written down (`test_quick`). And that table was empty the first
  time, the assembler having refused a line, and passed: count the words. It recurred
  with RV32's doublewords, 21 alive under 1,018 lines equal to Spike's (`test_lowered`). And
  a reference that ran out of its time is equal to every mutant that did, the guest's
  limit having been less than the guest; and a run that is killed is not a run that failed: `mutate-file.py` gives each
  mutant five times what the unbroken file takes beside as many, and counts
  the "late" apart.
- **What a channel keeps shows only when it is stopped and started again**:
  half a pair, "a frame has begun", a word on its way by another clock
  (`falcon_sound.c`, `test_falconsound`).
- **A test that opens a window is in the desktop's hands**: every ctest of an
  SDL build drew real windows, open to the user's keys and close button, and
  one failed once in five runs with nothing kept to say why. Dummy drivers for every
  test, and the matrix keeps what a failure prints.
- **A suite result is about the binary and the configuration that made
  it.** Suites that bring their own start-up never saw `start.S` break;
  a test written in one configuration failed 20 times in `host-all`; a
  test needing root is a test nobody runs (`unshare -rn`). Two that compared
  structures by `memcmp` passed in Release and failed in Debug, on the six
  bytes between a register of the 68881's and the next (`same_unit`).
- **A contract met only by the interpreter is untested under the JIT**:
  `step` ran a whole block, and `gdb-check` never passed `--jit`. When a
  test compares two backends, print which two it used -- and count what
  was translated: after a unit test whose small buffer had compacted, new
  code waited to be hot, and 59 of 46,083 words were. And the comparison
  is code: `same-on-both-backends.py` skipped every indented line, which
  is how the guests print their results. And a guest
  written for a lowering must be shown to reach it: `fpedge-v`'s vector
  cases ran in the helper twice -- cold after a compaction, then behind
  a declined CSR write whose batch took the `vsetivli` -- and printed
  RISC-V's flags on the board; count the replaced path's calls first --
  on the board: `vecops`, reached on the host, ran translated only in its
  first group on both boards, whose buffer compacts before the run and
  then waits for 8 entries a context (vxrm in it). A mutant must change
  the lines it should, each line its own checksum. And trace a path back
  through the admission in front of it: Helium's byte clips, "lowered"
  since faf9079, never ran -- `emu_ir_can_lower` answers per operation,
  not per rounding mode, and no path had the byte clip at all four.
- **An answer about the future is asked directly**: `st_video_due`, held by
  its effect over 160 set-ups, let five mutants live; asked at 8,000 random
  moments against stepping to what comes, it was wrong three ways, late in
  two. Late is a defect; early is allowed only where the answer may still
  change (`test_due`). Twice more in the Amiga (`amiga_audio_turns`, `test_told`);
  and a test that brings a device up to now before each write cannot see that
  the write does not (`pass`, `test_mos8520.c`). An estimate that has to be large
  enough is held to every case there is, not to a deadline here and there: FMOVEM's
  could be anything (`m68020_ir_most`, `in_its_time`).
- **An expectation from the manual's figures finds what two models share**:
  an NTSC line was 227 slots in Agnus and in the test's own table, and the
  frame's time in microseconds was 0.2% off (`test_pace`; every other line
  has 228). And noise written to every register, to dirty a machine for
  another test, found a Copper that stops the processor for ever.
- **What is brought up to now when asked is the same whatever the stride**: a
  slot at a time against 300 at once, the whole struct compared, found the
  Copper answering an interrupt no voice had asked for yet (`test_strides`).
- **What a generator leaves out for one target is counted, by operation**: an
  `#if` under four cases took the sixteen above them, and for 25 days the Thumb-2
  replay had no ADD, SUB or AND of two registers in it, "clean" each time; put
  right, it had a defect in 3,226 inputs (`plain`, fuzz_ir.c; `in no block:`).
- **A target that says no is tested by nobody**: Thumb-2's `VMINNM` was
  gated on a macro GCC defines for no M-profile core, so both boards
  declined it and 31,266 inputs, two guests and Spike's lines agreed --
  the helper's work. Ask the core (`MVFR2`, `have_vminnm`), read
  fuzz-ir's "left out" line, and take a mutant that changes nothing
  twice for code that does not run.
- **A promise one backend keeps by construction is untested where only
  it runs**: x86-64's SETF writes the flag word's four bits alone, so
  once Thumb-2 left Q and GE beside them, a pack trusting the word clean
  passed every host suite (`test_jit_flags_pack_ignores_the_rest`) --
  and junk shows only through a flag it should leave clear.
- **A filter that keeps a harness safe decides what it can never ask.**
  rawgen kept ARMv7-M operands in r0-r12, so 557 sp/pc encodings the M7
  refuses had never been asked, and the frontend executed them all;
  fuzz-armv7m-mpu's stack in a region open to all meant no frame ever
  faulted, and three stacking behaviours were wrong. A status bit no
  test reads (STKERR) is the same blind spot: grep for its readers.
- **What a backend declines, its host's tests never ask**: `pass_mac` never
  fired in 5.6 M fuzzed blocks, x86-64 having no accumulate; it lowers one
  for the tests now (`emu_ir_x86_mac`). And draw the form a pass must refuse:
  `a*b - c` was the mutant that lived. It recurred: x86-64 had no fused
  multiply-add, and RV32's of doubles ran as singles on each board, seven
  failures of seven in an isatest that had asked none (`test_rv_fp`). And a third
  time: a VPT run as it stands left its masks over the next instructions, on the N6
  alone; x86-64 lowers what it has not as a call now (`EMU_IR_NATIVE_V`).
- **A generator and its reader drift apart in silence**: `draw-native.py` was one byte
  short in an instruction, its thirty were 2.5 as they were read, and three replays were
  clean and 83 of 385 mutants alive. Count what is in an input, not how many there are.
- **What only a board compiles can often be compiled for the host**: the
  68000's board tracks rewritten code by lines and one window, a host by
  words and pages; `-DM68K_BOARD_CODE=1` gives the board's to every host
  test and to the fuzzer (`host-m68k-board`). Or be a guest of ours: the
  Thumb-2 lowering, "exercised by no host suite", lowers and runs 32,272
  blocks on each emulated Cortex-M (`ir-guest.py`).
- **The fuzzers find what the suites share a blind spot for**: twenty-four
  defects, nine in an interpreter, and nineteen in what arrives from
  outside the guest (docs/fuzzing.md). Exclude a behaviour from a
  fuzzer and nothing tests it: code in ROM kept self-modifying code out,
  and ARMv7-M's JIT, given its program in RAM, ran a block's own
  rewritten instructions stale at once. A UBSan report in
  the interpreter is a finding even when both backends agree.
- **Two backends that call one C function agree whatever it does**: the
  vector functions (`emu_ir_vfn.c`) are held by a model written apart, by
  the same loops compiled without vectors, and by Spike running the same
  image (`same-as-spike.py`, `vecgen`).
- **A reference that declines what it does not model checks only what
  is left -- and modelling more tests the checker.** `emu_ir_interp`
  had no ADDI or multiply, so `EMU_JIT_DIFF` checked almost no real
  block; given them, it showed a loop it ran once, FP state and mstatus
  it never put back, and a device register it read before the compiled
  code did -- and once a 68000 could be built with it, a LOAD of address 1, by
  which a block calls the interpreter: memory, on an Amiga (`diff_load`). And a
  contract the passes state is a contract a frontend
  may rely on later: `fuzz-ir` built the r15-is-the-pc block no
  frontend emits yet, and a pass forwarded the old pc.
- **Writing a reference is its first test.** Every G4MH MPU defect --
  cause codes, a doubleword checked a word at a time, a fetch checked at
  its first halfword, CAXI's flags -- was found writing fuzz-g4mh-mpu's
  reference from the manual, none by running it; 24 mutants show the
  run would have. A null result (fuzz-armv7m-mpu) is the mutants' to
  vouch for.
- **A model reads state the way the IR does**: fuzz-ir's `h_vmems` read
  `r[n]` where the IR's GET went through `reg_offset`, and the first
  target with a register elsewhere (ARMv7-M's flag word) split them.
- **A guest that leans on a choice the manual leaves open tests the
  choice**: `sys` and `cdiff.py` went on from the pc a 68000 stacks for an
  address error, "the next instruction's" here and nowhere else. Two
  backends, 230,000 runs and a fuzzer agreed on it, and on 92,076 of
  317,500 cases a model of the microcode did not.
- **What a generator sets by a constant, the optimiser knows**: every vl in
  fuzz-ir was an immediate, and no input had ever asked Thumb-2's "is it the
  whole group?" (kinds 240-242). And draw all that the contract allows, not what
  the frontends make: a group of two bytes was stored as four.
- **A test input is checked against the mutant it is for**: a
  dictionary's own sequence took its interrupt and passed under a
  dispatcher that never takes one -- only interpreted code followed the
  enable. And a dictionary gives the words, not the sentence: it
  multiplied device reach and found no mutant the seeds find. And as the driver
  hands it over: run alone, three G4MH seeds did what they were for, and
  `fuzz.sh` had cut each at 256 bytes, its handlers apart (`dev-*`).
- **A differential fuzzer cannot see what both sides share, and a seed
  is a test: run each alone and read what it did** (`FUZZ_SHOW=1`).
  Nor can it reach what random words do not spell: four mutants of
  PowerPC's new FP helpers ran 180 s each unfound until a seed put the
  operations in a block (`efpu-mid-block.S`).
  G4MH's LDSR to PLMR never made the core look for an interrupt; both
  backends run LDSR in the interpreter, so they agreed, and the seed
  written to reach it took no interrupt. A seed takes one trap, at its
  end: a reserved instruction mid-seed ended `reduce-and-stride.S` at
  30 of 52 instructions, past everything it was for. And replay it on
  each mutant it is for, alone: `smc-synci.asm` agreed with SYNCI
  discarding nothing, its `stsr` writing over the sum that showed it.

### Measuring

- **An A/B has two sides built alike, at two named commits**: "+2%" for
  the 68000's interpreter, read off two builds at hand, was -6% against
  its base with both `-DEMU_LTO_PARTITION=one`.
- **On the board, the counter is exact and layout is worth up to 21%.**
  Rerun the same binary before calling a difference noise; move the
  layout (`EMU_LAYOUT_PAD`, `-falign-functions`) and see whether the
  figure follows -- by as much as the change moved the code: the speed
  libc moved the emulator 1,588 bytes, and PowerPC's interpreter's
  +3.9% was the old tree at `EMU_LAYOUT_PAD=1588`; for translated code
  move the buffer (`EMU_LAYOUT_PAD_BSS`) -- and move the memory the change
  grew: 10 KB of new `.bss` tables cost PowerPC 0.8% with the flash and
  ITCM pads flat, and the `.bss` pad alone moved it 2.7%. A control build
  is another layout: 0.44% blamed on skipped kernels stayed when none were
  made. A pad moves everything together and cannot see an *order*: the
  SPE put `ppc_run` in front of `ppc_load` in ITCM, the same code 1.4-1.9%
  slower at every `EMU_LAYOUT_PAD_ITCM`, until the helpers were placed
  first by name (`.itcm.0helper`). On the RP2350 it is which functions share a
  cache's set: 3.5% from a commit that changed nothing CoreMark runs, and no pad
  moves it -- 6% for an interpreter that nearly fills it, which the cache's own
  counters say (`XIP_CTR_HIT`; they stop at 2^32: ask for 3 s, not for a run). On the host, callgrind is exact; under ~10%,
  best-of-five wall clock is not a measurement.
- **Callgrind cannot see what an M7 charges for a loop's shape.** An
  interpreter change is measured on the board (PowerPC's `stretch()`:
  +0.10% callgrind, +10% F746; ARMv7-M's sp/pc rules: +2.3% callgrind,
  +10.3% F746, where GCC moved a predicate out of ITCM into flash). Read
  the firmware's `nm` for what left the loop, and profile with
  `-DEMU_PC_PROFILE` and `scripts/board-pc-profile.py`. LTO
  partitioning alone moved a row by 1%: a host A/B builds both runners
  `-DEMU_LTO_PARTITION=one` (`callgrind-ab.sh` prints each side's). On
  the board one partition reorders `.bss`, a layout change worth 21% on
  RV32 Dhrystone's JIT, so the firmware keeps the default.
- **Translated code goes in the F746's DTCM first** (`.bss.jitcode`,
  after the core state): a "flush after start-up worth 17%" was the
  steady-state loop landing in the 9 KB of DTCM the buffer then reached.
  Placed first, CoreMark under the JIT is 3.5-6.8% faster on three
  frontends; and a `-DEMU_PC_PROFILE` build moved `.bss` by 32 KB,
  which took the buffer out of DTCM and erased the effect under study
  -- PowerPC CoreMark's JIT went from 37.66 to 65.32 then. Now both put
  the buffer first and agree (19.97, 19.96; less guest RAM alone moves
  nothing, `EMU_LAYOUT_PAD_RAM`). Where from the profile, how much from
  the plain build, and check the counters agree.
- **Pin what every block touches.** Core state goes where the platform
  says (`EMU_HOT_DATA`: the F746's DTCM); left to the linker, RV32's
  hart slid into SRAM1 behind the 4 KB D-cache in a one-partition build
  and Dhrystone moved 21% with where `.bss` started.
- **Time a board run from the host end too.** A 32-bit cycle counter less
  an epoch is a wrap short after 19.9 s; `emu_cycles.h` accumulates
  wrap-correct deltas. A sweep taken with a broken instrument points the
  wrong way, not just at wrong numbers. It recurred: the clock was read behind
  a test for a hook that ARMv7-M has not, and 40 s of CoreMark were 0.9;
  `board-measure.sh` compares the two clocks now (`CLOCKS DISAGREE`).
- **Ask a compiler what it emits before choosing what to lower.** 39 C
  loops through GCC (`vloops.c`) called the vector helper 46,284 times
  under the JIT, and 21,000 of those were for a form of something already
  lowered -- in a loop whose `vsetvli` GCC had put outside, or on half a
  register. And a "not kept" is about
  the guests it was measured on: the guard that lowers them had been
  removed after eight guests, seven written by hand.
- **Profile before choosing what to optimise, and ask which instruction,
  not which class** -- at the size the figure was taken at: vector
  CoreMark's helper read idle at 2 iterations and was its whole 4.3% gap
  at 60, and an Atari game's first 20 M instructions were its disk being
  waited for, 155 device reads in a thousand against 1 in play.
  `rdtime` was 99.2% of a Linux boot's CSR accesses;
  a SysTick loop was 16% of ARMv7-M's host instructions; reads of the
  image walking the region table were 38.9% of Dhrystone's under the
  JIT. Split by function before estimating how a total divides. A
  fourth decode cache for ARMv7-M was next on the list; the profile put
  decode at 11% and two per-instruction tests at 4.7%, and fixing those
  made the interpreter 3.1% faster.
- **A check at every exit past a threshold runs at every exit**: the loop
  cap's check in translated code, the count never reset, made 3.5M calls
  for 30M instructions (+25%); reset at each check, 131,114 (-5.8%).
- **A latency a knob is said to bound is a latency to measure**: the
  loop cap "bounds interrupt latency"; `irqtest` timed it at 52 µs under
  the JIT and 28 interpreted, set by the run loop's slices, not by 128
  instructions (6 µs).
- **A recorded trade-off is a hypothesis**: PowerPC's CR was one word
  because splitting "would make the common case cheap"; split, CoreMark
  was 6.2% faster on the F746 under the JIT -- and the interpreter 3%
  slower until mfcr's pack went out of the ITCM loop (0.6-1.0% left).
- **Check the instrument can represent the difference.** The
  disassembler had no FP (reported 0 of a 60% share); the pair histogram
  read one funct7 bit; `xlat`/`interp` cannot tell a helper call from a
  lowering (count at the helper: a breakpoint on `rv_hart_vec`); a histogram's x0 bucket was a quarter of its counts; and
  fuzz-ir's dump printed the new DSP operations as `?`, so a count of
  them in its corpus read 0 (`test_every_op_is_named`); and `--fb-dump` wrote
  the pixels at the end of the run, which a TT clears for its next picture: at
  each multiple of eight a desktop read as a dead machine (`high-resolution.py`).
- **Read a JIT run's `interp` line before its figure.** G4MH CoreMark
  had interpreted 1,057,113 of 21.9M instructions under the JIT in
  every run -- ZXB, MULH, ZXH, a far jump, and in CC-RH's loops LOOP --
  and lowering them halved its cycles on the F746; a benchmark whose
  RAM control is slow is measuring that, not the thing under test.
- **A slow path that is right is invisible**: the 68000's window was "the
  largest RAM there is", on a host its picture, and every access of a bare
  guest was a call, with every test green: crypto 194.7 M host instructions
  for 66.0. Count what a fast path did not take (`memory by a call`), take
  a table again instead of copying it, and look at the state where it goes
  wrong before fixing what would explain it: the last page's probe was
  rewritten, tested and 11% slower. The cause a TODO names is a hypothesis
  too: *Gods*'s MOVEP and RTE were 48,000 instructions of 40 M. Two of an
  M55's were right as well, each of 320 lines equal on both backends: doubles in
  an IT block, whose decoder had none, and all of an M33's program, LTPSIZE 0.
  Hold the translator's report to a list (`fp-lowered.py`).
- **Break `interp` down before acting on it.** Count single
  instructions to ask which one, and pairs only to ask what follows what
  (under a JIT the interpreted ones arrive alone); run the count under
  `--jit`, where it is exactly what the translator declines
  (`-DEMU_PAIR_STATS=ON`). A huge `declined ... (cached N)` is one loop
  head declining forever.
- **Two bottlenecks the same size hide each other**: each fix alone
  measured 202 s, both 109 s. Executing at 4.8 M/s and idle at 0.1 M/s
  are different stalls. Quote a median, not one line.
- **Rows identical to the instruction may be timing one crash**: two runners'
  ARMv7-M rows agreed, hash and all, on a lockup of images linked for an old
  map (`callgrind-ab.sh` refuses a stopped guest). And a clock that has not
  started measures nothing: FENCE.I is 47% of a Linux boot by the wall, 10%
  by the kernel's.
- **A short run is a run of the translator** (Helium's floats, given up as "at most 5.6%"
  of vfbench, were 7.7% of its 20 rounds and 27% of 3,000; and a third time: the 68000's CoreMark at 2 iterations,
  126 host cycles an instruction for 15.6): 39 vector loops at 4 rounds
  read 88 host cycles an instruction, at 100 rounds 152, nine tenths of it
  scalar floating point stepped by the interpreter (`VLOOPS_ROUNDS`).
- **A benchmark that declares its own result invalid is evidence of
  nothing** (CoreMark under 10 s prints "Errors detected").
- **The host's guest clock is the wall clock**; use `retired` for a
  reproducible quantity. A longer quantum is a coarser clock
  (`Zicntr-csrrc` failed past 11,000), and a guest that prints the time
  retires more for a longer number: `guest-coremark-v-both` differed by
  15 under `ctest -j16` until its clock read seconds (`--timer-hz`).
- **A timestamp is of what is before it, or of what is behind**: ask which. A
  trace's exceptions of 5 instructions read 65 in a tool that took the other
  (docs/trace.md, stage 4).
- **A diagnostic printed during a run is sampled with it**: the JIT
  dump's snapshots took PowerPC's whole PC profile (0.3% left in
  translated code); the firmware puts the sample count back now.
- **Two frontends on one program measure their compilers**: PowerPC
  Quake was 63% compiler-rt float until `-mefpu2`. Profile the guest by
  symbol first.
- **When the ratios of two binaries agree to two decimals, read the raw
  counts.** And a null result tests a hypothesis too: identical counts
  at 1024 table entries said the table was never the limit -- for that
  frontend: ARMv6-M's, identical at 112 and 128 KB of buffer, said that the
  table was (`EMU_JIT_BLOCKS`, 11.99 to 9.33 cycles an instruction).

### Stale artefacts, flags and the build

- **A table in a quoted string ends at the first quote in it**:
  build-matrix.sh's rows broke twice in a round on an apostrophe, and
  every row after ran as shell; ctest `build-matrix-table` lists it.
- **CMake cache variables outlive the tree you set them in** (every figure
  once used an inherited 48 KB cache; and a default that no board read, `EMU_VIRTIO=ON`, was
  both sides of an A/B the day that one did). Check `CMakeCache.txt` before
  quoting; `build-matrix.sh` removes each row's cache.
- **Two trees' ctests at once are not independent**: every tree's
  `arch-test-I` runs in the one `build/arch-test`, whose run directory
  each run empties. One failed so, and passed alone; the script takes its turn
  now (`flock`).
- **An unpinned checkout is a configuration nobody chose**: a fresh
  worktree cloned riscv-arch-test's head, which on 2026-10-30 wanted
  Sail 0.16 against this host's 0.13.1, and arch-test-I failed in every
  row of the matrix for a reason not the emulator's (`ARCH_TEST_REF`).
- **What CMake does not build loses what CMake defines**: `ir-board.sh`'s
  firmware stopped compiling when `EMU_JIT_BLOCKS` became an option, and nothing
  said so (ctest `ir-board-builds`). And a filter that matches no row is not a
  pass: `build-matrix.sh NAME` refuses one now.
- **Name the artefact, not the target.** A stale `emu-host` at a script's
  default path gave a session of false 77/77s; `--target emu-host` does
  not rebuild guests; `md5sum` across two trees localises a difference.
- **A "before" is a `git worktree` at a named commit**, never a second
  build directory of this tree: a board build rebuilds before flashing.
- **`add_custom_command(DEPENDS <target>)` is ordering, not staleness**;
  name the file. `if(TARGET ...)` sees only targets already defined.
  `set(STM32CUBE_FAMILY ...)` must precede the `include()`. lwIP's
  `include_guard(GLOBAL)` empties its source lists (use `SOURCE_SUBDIR`).
- **A capability macro must include what defines it** (`G4MH_HAVE_JIT`
  read before `emu_jit.h`), and a file selected by host goes with the
  other host files, not under a frontend's block.
- **A capability that depends on nobody exercising it is not off.** The
  RISC-V JIT was kept off x86 by `main()` never selecting it; build the
  other value of every flag and count, or accept it does not work
  (`PE_COUNT > 1`, VLE mode, `EMU_JIT=OFF` all broke unbuilt) -- the
  neighbours' flags too: without D, data trace sent `amocas.d`'s eight bytes in
  a field of four (`DATA_W`).
- **When a subsystem is replaced, grep for the readers of its options and
  re-check its measured wins -- and its losses.** `EMU_JIT_CODE_BYTES`
  reached only the deleted translator (wired up: 6.55x); the new IR lost
  Zbb (23,339 interpreted instructions back to 1 once lowered).
  PowerPC's loop measured 2-5% slower in ITCM while it called
  `ppc_exec` through a veneer, and 7.5% faster once LTO had inlined it:
  a "not kept" is about the code that was measured. And a merge is a
  replacement: one `main()` parsed `--timer-hz` into `emu_args_t`,
  which nothing read for three months (`guest-timer-hz-divided`).
- **A placement chosen for one firmware's room is paid by every
  firmware**: the loop cap's check, moved to flash for G4MH's 112 bytes
  of ITCM, was worth 2.3% on RV32 instead of 5.7%; per build now
  (`EMU_JIT_CAP_HOT`) -- and the default build is one of the builds: the
  twelve linked had the network off, and the default, with it, was 56
  bytes past ITCM. It recurred: Sdtrig's actions (01d9402), measured
  with the network off as `board-measure.sh` builds, left the default
  firmware 440 bytes past ITCM for four commits; `build-matrix.sh f746`
  has its row (`f746-rv32`).
- **A counter that has moved leaves readers that still compile**: `jit_gen`,
  one for two Cortex-Ms and out of the core, stood still in its old field, and
  two fuzzers read it there. Take the field away and the compiler finds the
  third (`ARMV7M_CODE_GEN`). And a fuzzer that does not link says so only to
  whoever runs it: `fuzz-floppy`, from afad46a4 on (row `host-fuzz`).
- **A row that builds is not a row that runs** (`board_argv` passed
  `--jit` to a JIT-less build, and so did a ctest, `guest-vusb-high-jit`); a board change is not done until a board
  row has linked (libatomic's `__atomic_load_8`) -- every board's, not
  the one it was for: the Thumb-2 vector lowering put the N6's image 384
  bytes past its ROM, with no vector unit there to use it
  (`EMU_IR_VECTOR`). And with the row's own guest: the N6 ran Dhrystone
  for the kernels' figure while its default build, carrying isatest, sat
  13.5 KB past its ROM -- and again, 1,472 bytes, under a vector figure
  taken with a smaller guest, and 17 KB in the row with the network, from
  the permutations' commit to the next whole matrix, and 4.7 KB in ARMv8.1-M's with
  TrustZone from the APSR's: a change to the lowering is followed by
  `build-matrix.sh n6`. And a row that links may not start: from
  1ed5be1 the N6 started no RV32 guest -- its region table two short,
  hidden by the two RV32 left spare until E-Trace took them -- through
  every matrix run, until a board run was made there for something else
  (`BOARD_REGIONS_FIT`, `test_devices_fit_their_share`) -- and a fifth time, the
  F746 with both of its virtio devices, which that check did not count.
- **Before adding an arithmetic, ask whether the next one up gives it**: RV32's halves had
  sixteen files of SoftFloat's, and the N6 with the network and Zve32f no room for 1,184 bytes of
  them. A single cut to odd rounds to the half that one rounding gives, flags too (`h_end`).
- **An index past a row is undefined even where the rows are adjacent**:
  `v[vd][i]` for a group's i past 15 computed the wrong bytes at -O3 and
  the right ones at -O2, in a test's reference; address the file as
  bytes, `(uint8_t *)h->v`. A test that passes in one build type is about
  that build type.
- **An `#if` around a `default:` removes the default**, and an LTO object
  holds no code to disassemble (compile `-fno-lto`, assert the count).
- **`-ffp-contract=fast` breaks error-free transforms** on hosts with an
  FMA: `rv_fpu.c` is built `-ffp-contract=off`. Guest images link
  `-nostdlib`, the core calls no libm, and the FPU uses `float` only.
- **A comment asserting an invariant is where to look first** -- the
  image split "concatenates to the `.bin`", ROM "cached for reads only",
  Zacas "unfinished" were all false, and G4MH's "cannot happen for a
  halfword-aligned pc" let a 32-bit instruction at `...E` run from a
  refused area, FPSR's FS "set out of reset" was 0 and its windows
  "routed" were plain storage; the LMC1992's tone controls "near their full
  12 dB" gave 7 on the way down (`test_sound_tones`), and the F746's room for uploads was
  sector 5 on, "or the link fails instead": 310 KB of firmware linked, and an upload erased the
  end of it (`__flash_image_end`). A constant chosen to avoid another
  (FETRAP at `90H`, dodging an MDP that was itself wrong) is a reason to
  check the other.
- **Prose telling a maintainer to change a constant is a constant that
  will not be changed**: compute it (`EMU_MAX_REGIONS` from the PE count,
  after "raise it to 24" sat in a design note).

### The JIT: what a block depends on

The sweep is [docs/jit/staleness.md](docs/jit/staleness.md).

- **A translate-time legality check is half a guard; the block outlives
  it.** A block built with FS on ran after FS went off.
- **Watch the configuration, not the flag** (PMP bounds, not
  `pmp_active`; mappings via `vm_gen`, not `satp`). Count changes on the
  writes that alter an entry, not on the refresh every privilege change
  calls.
- **Identity and invalidation are different keys.** What a block is *for*
  (privilege, address space, FS off-ness, frm) goes in the exact context,
  mixed into the hash; what makes every block wrong goes in the
  generation. Put identity in the generation and every trap flushes
  (129,293 flushes a Linux boot). When a key is full, widen it.
- **A block bakes in the core that built it, wherever cores share a
  table.** G4MH inlines the stack's region by host address, and the SELF
  window is a different memory on each PE: PE1 ran PE0's loop on PE0's
  stack. The PE is in the context now; the guests kept stacks in shared
  RAM, so only a two-PE fuzz run with a stack in local RAM saw it. And
  a generation per core, handed to a framework that keeps one, flushes
  at every switch once two differ (19 flushes against 3): one counter.
- **A permission's key has every input of the rule that grants it**: the
  Cortex-M MPU stands aside at a negative priority, the context had mode and
  privilege alone, and SVCall's handler ran what a HardFault's had been let
  fetch (`ARMV7M_CTX_NOMPU`, `execprio.c`). Test it with the allowed caller
  first: a refused pc is remembered, and then interpreted.
- **What says that memory may have moved does not say that code has**: a 68040's
  PFLUSH discarded every block, right in 640,000 cases, and Linux was 2.3x
  slower translated than interpreted. A block is for its root, and the pages
  blocks came from are asked: 9 of 5,993 times one had moved
  (`m68k_code_tables`, `test_two_users`). Nor does a write to an MPU: a G4MH
  hypervisor's areas of data discarded every block at each change of guest, and
  it ran as fast interpreted; 196 flushes to 8 (`g4mh_mpu_fetch_moved`).
- **Re-derive on the interpreter fallback, never per dispatch**, and
  remember a trap is not always an instruction the interpreter ran:
  `rv_hart_trap` refreshes the context.
- **The fetch is a translate-time read too** (G4MH's MPU), and a cache
  in front of the thing under test can answer for it: flush first.
- **A JIT fast path bypasses the helper's side effects** -- dropping the
  reservation, PMP -- and inlining an access is sound only while nothing
  can deny it.
- **Anything inlined below M answers two questions**, translation and
  permission: `pmp_active` is true below M whatever the entries say, so
  a TLB probe alone changes nothing. The data TLB answers both per page
  (sv32bench paged 21.4 ms against bare 21.5).
- **Derived state goes stale where code clears its inputs by hand**
  (`fetch_guard` after reset sent every later guest to the interpreter);
  compute summaries on read (`mstatus.SD`).
- **An interrupt's entry retires nothing in ARMv7-M and G4MH, and one
  in RV32 and PowerPC**; the dispatcher follows the frontend
  (`irq_not_retired`), and counted one for all four until a test asked
  (ARMv7-M CoreMark: 1,114 more under the JIT, a SysTick each). Compare
  a JIT run's retired count with the interpreter's, not only its output.
- **A block is charged what its interpreter would have charged**, not
  what it retired: three interpreters charge an exception one unit, and
  a block that trapped partway was one short -- G4MH's mmiobench, its
  refused stores stepped over, 16 fewer under the JIT, and RV32,
  PowerPC and ARMv7-M the same, while every core's `retired` agreed
  (`emu_jit_hot_t::charged`, `test_block_charged_its_helpers`).
- **A link is made the second time an exit is followed**: a test of
  what a chained exit would skip follows the edge three times first.
- **A device counting instructions reads a chain's start** under the JIT
  (PowerPC STM read 900 of 1,000; and a shortcut of our own, for a loop that
  waits, took one of 300 instructions that works for it: `test_waiting`); asynchronous interrupts arrive a block
  late, which the architecture permits -- all of isatest's retired
  difference between the backends is its two timer waits, 11 iterations
  each (minstret marked after every test found them).
- **A decision needs the information it depends on**: chainability fixed
  in the prologue missed an `FPUT` in the body, and FS stayed Clean.
- **A register with a banked twin has two writers, and what stops a block has
  to be in both**: TrustZone's FPCCR left the vector code after it under the
  context from before (`fpccr-written-mid-block`), the plain core's did not.
- **A second path to an array goes through the first path's function**:
  LDM.MP wrote MPU entries directly and skipped the window's masks, the
  generation (a block outlived the execute permission it lost) and
  SVLOCK; its test asserted the unmasked words.
- **A store into code is a translate-time read of the running block**:
  the hit discarded ARMv7-M's translations and the block that wrote
  went on with the old instructions; stopped there, the rerun must use
  the encoding from before the store, or a store that rewrote itself
  runs as what it wrote (`smc_stop`, `armv7m-jit/smc-*`).
- **A fetch permission has as many inputs as the rule that gives it**: every
  Cortex-M block's key had the mode and the privilege and not the priority, at
  which the MPU says nothing when HFNMIENA is clear, and SVCall's handler ran
  what a HardFault's had been let run (`ARMV7M_CTX_NOMPU`, `execprio.c`). Read
  the predicate against the key, term by term.
- **What translated code cannot refuse goes in the context, not the
  generation**: a write to sp below ARMv8-M's stack limit faults, and a
  register write has nothing to fault with. "Is a limit set" is a context
  bit, and a block made under one steps what writes sp; a guest with no
  limit pays nothing (`ARMV8M_CTX_LIMIT`, `stklim.c`).
- **Where nothing says that code changed, the store has to** (the
  68000): mark the words a block came from, take back the inline store to
  their page -- and to the page before, whose last long word reaches them
  -- and leave out of the block an operand written over each turn. A mark two
  addresses share says whose it is, or the store that clears it for one leaves
  the other's block unwatched (`test_same_mark_twice`).
- **An instruction made twice asks its devices once**: a block that must
  stop halfway hands the interpreter the answers it had; matched in order
  they are wrong, since memory may answer from a cache the second time and
  leave its note unread (`done_before`, `test_device_half`).
- **A value read once for a span is stale for every write inside it**:
  a translated IT block put back xPSR as the IT found it around each
  access, losing Q a member had set (`armv7m-jit/q-set-in-it-lost-at-access`).

### The JIT: lowering, declining, the framework

- **What you decline costs more than what you translate badly**, and a
  short block still beats interpreting (minimum length 1 to 6: 0.044 s to
  0.643 s). Route the rare instruction through a helper; a helper call is
  a translation.
- **"Declined", "overflowed" and "cache full" are three outcomes**;
  conflating any two retranslated one block 957 times. Remember
  refusals keyed on (pc, context), with an epoch, not a memset (1.42x on
  Linux). A count of blocks not lowered is four, split by the lowering's
  own account (`emu_ir_refused`): 2,945 of fuzz-ir's 3,154 on the board
  were Zbs operations no frontend emits, drawn anyway, and 634 of the host's 718
  memory bit operations on targets with no flags -- 12% of the board's
  replay compared nothing for it.
- **A kernel that leaves the last iteration to the scalar body must
  leave it one that completes**: an array ending one element short of
  the window trapped that iteration, and the register each iteration
  writes kept a value from before the kernel (fuzz-ir,
  `kernel-last-iteration-traps`). And measure a call with its work taken
  out: the dot-product kernel's call cost what it saved (~100 cycles on
  the M7).
- **Every `default:` that declines is a list a new operation falls off**,
  and both defaults of `emu_ir_can_lower` have lied (Thumb-2 promising
  what it refused, three times -- the last CLMUL, RV32 CoreMark 32%
  slower on the F746 with every host suite green; x86-64 declining what
  it lowers, seven times -- the last MUL, which no frontend had asked
  about until the SPE's multiplies, and which sent all forty to the
  helper on the host alone). Make each effect countable (`emu_ir_opt_totals`; a broken
  promise prints as `unkept`, and `board-ab.sh` marks it). Thumb-2's
  `bisect_allows` was a third list: `EMU_IR_VOP` promised and refused,
  95 blocks lost on vecbench's first board run -- and `EMU_IR_KERNEL`
  every kernel block, RV32 CoreMark 78% slower, "declined 2".
- **A list of exceptions fails open**: the dead-value pass removed a
  load nothing read -- an APLIC claim. It is a list of pure operations
  now. A list of writers too: PowerPC's SO-clear blocks ended before the
  OE forms and `mtxer`, and `e_lmvsprw`, which loads XER, let a compare
  take SO as 0 (`lmvsprw-sets-so-in-an-so-clear-block`) -- and DLSTP writes lr, which is how
  many lanes a loop's last turn had left (`tail_forget`).
- **A stepped instruction is decoded every time it runs**: the
  interpreter's decode cache does not reach a JIT's step helper, and
  spebench ran 2.1x slower under the JIT than interpreted (496 host
  cycles an instruction against 236), half the time in the decoder.
  Decode at translation and pass the fields (`ppc_ir_spe`: 197), then
  lower what dominates (19.13).
- **A pass gated on the backend changes the IR every later pass reads**:
  Thumb-2 fuses MUL and ADD into a MAC and x86-64 does not, so the loop
  recogniser behind it made ARMv7-M's kernel on the host and none on
  the F746 (`pass_mac` runs after it now). Read the board's `kernels`
  line; the host's cannot stand for it.
- **An IR pass must honour every guest invariant the lowerings do**
  (`pass_reg_traffic` forwarded x0). A checker comparing two consumers
  of one bad input validates the consumers.
- **A struct filled by a macro hides a missing member at both ends**:
  `EMU_IR_DEFINE_X86_BACKEND` dropped `.sync` and `.after_interp`.
- **A hook on committed code must not consult the emitter's state**
  (`compact()` with the overflow flag up). The host's JIT sizes hide every
  eviction path: build a host runner with the board's -- a `call rel32`
  to a stub outside the buffer passed every suite and fuzzer at 64 MB and
  segfaulted once blocks moved (`host-evict` compacts on the host).
- **A table that drops its Nth entry in silence is a wrong program
  waiting for an Nth entry** (64 exit patch sites).
- **A cache with two limits is full at either, and a compaction frees both**: by
  bytes alone a full block table was kept whole and then discarded, 3% less code
  being 5% slower. And all or none of the hottest bin is none: keeping what fits
  of it made CoreMark in 32 KB 21-45% faster on three frontends (`compact`).
- **A value loaded on one path is there on one path** (`lower_sunk`, x86-64: the
  scratch register's value remembered past a side exit), and **two variables for
  one fact are forgotten one at a time** (`setf` and `sum`, `pass_cond_forward`):
  460 ctests passed both, a guest and five fuzzers did not.
- **A margin justified by nothing being that big binds what comes
  later**: the constant pool left one IR instruction 1,023 bytes ("no
  guest here has a block that long"), and an m8 vector operation is
  more -- 99 of vecops' 163 declined blocks on the F746, 111 of the
  replay's 185 "past the exit table" (`pool_check_reach` between words).
  Split a refusal count before naming its cause.
- **A stepped instruction that may write the pc ends the block** --
  including a writeback to the pc (`helper_falls_through`).
- **The framework owns the host's conventions** (the Thumb bit, table
  sizes per target); per-dispatch callbacks cost 129 cycles where four
  loads of bound pointers cost nothing.
- **A return cannot be chained, but a block can look it up**
  (`emu_jit_ibtc`): computed exits were 90% of Dhrystone's dispatches on
  three frontends. Only exits marked `EMU_IR_EXIT_JUMP` go there --
  every computed exit had meant "to the dispatcher", and EI's interrupt
  came a block late when they all did -- and the table fills only after
  a miss: filled at every dispatch, PowerPC ran 6.8% slower with
  nothing even marked. And histogram the dispatches by cause first:
  half of PowerPC Whetstone's were constant exits out of their two chain
  slots or blocks falling off their length cap -- four slots in the same
  bytes and a tail exit made CoreMark 6.6-13.8% faster on all four.
- **The dispatcher knows the block it called, not the one that
  returned**: linking the called block's exits left a later block's
  unlinked for good (a G4MH loop, 92,000 dispatches a block, blamed on
  a gate). Searching the chain after every return doubled RV32 CoreMark
  on the F746; after a return that says its exit was unlinked
  (`EMU_JIT_RET_UNLINKED`), all four were 3.6-8.0% faster.
- **A hash must keep its chain and use every input bit.** A direct-mapped
  block table hid colliding hot blocks (1,977 translations against
  1,465); a declined-pc cache indexed by low bits evicted every pair
  0x800 apart -- multiply and take the high bits. PowerPC's decode cache,
  indexed by `pc >> 1`, never used its odd entries for 4-byte code.
- **A capability query is worth nothing if the backend cannot lower the
  fallback**: Thumb-2 declined `EMU_IR_HELPER_TRAP`, so every honest "no"
  cost the whole block. Two hosts disagreeing completely is the tell.
- **A buffer that does not hold its working set may be holding copies**:
  two thirds of what ARMv7-M CoreMark translated at 96 KB, a third of
  PowerPC's, was code already in a resident block. Stopping before a
  known entry (`emu_jit_entry_known`) made both fit, 42% and 35%
  faster. Where the buffer fits it only splits blocks (RV32 and G4MH
  CoreMark, about 4%), and a choice made there is a choice made on the
  case the stop is not for: at 32 KB it is worth 19% and 9%, Whetstone
  45%, so all four ask. Never stop before a pc given up on: it is
  interpreted and cannot be chained to. Nor in the middle of the block's own
  loop where two blocks are dear, of floats (`sumf`, 2.2 times) or vectors
  (`deint`, 1.36) -- and for the rest ask both sizes: in no loop at all was 7%
  faster at 64 KB and 28% slower at 32 (`rv_ir_loop_ahead`).
- **The code cache dominates JIT performance**: below the working set the
  JIT loses to the interpreter (68000 CoreMark on the F746, host cycles an
  instruction: 92 at 64 KB, 16.9 at 96, 225 interpreted: ask each new
  frontend its size -- and how near the edge: 0.7% more code made it 18.9,
  and MOVEM checked once for its whole list 16.95). A cyclic hot set larger than the buffer
  is no retention problem -- no order holds it -- and cost Whetstone 20x
  until the framework gave up on pcs that keep being evicted
  (`EMU_JIT_THRASH_EVICTIONS`), a few per compaction, interpreting each
  to its first jump -- in one call once the stretch is known: stepping
  paid the interpreter's entry each instruction, 103 host instructions
  against its 66 (`g_neg_run`). Cold code waits for the hot threshold
  only once the buffer has compacted; where it fits, waiting was a
  warm-up (Whetstone at 64 KB 14% slower). The MCU's sizes on a
  host retranslate constantly and mask translator bugs, so the x86-64
  backend sets its own -- and its stats line is what proves a pass
  exercised it (`interp 7807` of 8527 on the first run).
- **A knob is tuned on a workload that can observe it**:
  `EMU_JIT_LOOP_CAP` (`RV_JIT_LOOP_CAP` in lessons.md, which the IR
  replaced) bounds interrupt latency, which mmiobench sees and CoreMark
  cannot; 128 is the knee.
- **The bus is scanned once per flush, not per translation** (8% on
  CoreMark), and the peripheral window is inlined only once the guest
  has used it (`EMU_JIT_PT_ARM_AT`, once `RV_JIT_PT_ARM_AT`): 2.5-7x for
  RV32's drivers and 5.5-13x for ARMv7-M's, and always-on cost compute
  53% in cache pressure. Flushing from inside a helper is
  safe; a per-dispatch pending flag is not free.
- **An instruction-sync is a flush, a barrier is nothing**: FENCE.I,
  SYNCI and G4MH's CACHE discard translations; FENCE, SYNCM and the rest
  order nothing on one host thread. Self-modifying tests must patch a
  block's *start* and run the backend they name.
- **Ask once an instruction what was asked once a word**: vl is the whole group
  in every turn of a loop but the last, so the tail is saved and put back by a
  call behind a branch, at the block's end (`vwhole_begin`, `cold_flush`):
  `vloops` 38.03 to 32.59 cycles an instruction on the F746.
- **A design measured slower may be its lowering**: ARMv7-M's flag word
  was 1.6-2.0% slower until SETF stopped copying its operands into r0
  and r1, then 0.62% faster. Read the emitted code before blaming the
  design.
- **What one backend's measure threw out is asked of the other before it stays there**: registers
  written at the exits that need them were left out of Thumb-2, no faster on the F746, and left in
  x86-64 unmeasured, where PowerPC's translated code ran 1.0% more and was 9% larger
  (`emu_ir_sink_t::outs`). The word that the flags are in is a CR field where there are none.
- **What the JIT emits is the cost on a fixed cache** -- and on a fixed
  temp budget: PowerPC's efsmul in IR took 60 of Thumb-2's 256 temps a
  block, cut Whetstone's blocks (entries +38%) and was 19% slower, where
  the same arithmetic in the helper's C was 15.1% faster. Measure size on
  the host that pays (Thumb-2 operand-sized encodings: 27% smaller,
  1.71x); after code grows, run the workload that fills the buffer and
  read `compact` before the time. A fast path costing bytes goes out of
  line before it is gated; a flush that arms something may be worth more
  than the thing.
- **Sort a profile by what each instruction does, across all blocks,
  before choosing** (`board-jit-dump.py --classes`): the flag ISAs'
  arithmetic was 26-43% of their translated time, register traffic in
  self-loops 3-4% of the run -- and a register given to a cache is the
  allocator's lost: the loop cache, two registers or one in lr, did not
  pay (`wip/t2-loop-cache`); r11 holding the RAM's address did, 2-4%.
- **The register-file round trip is the target, not fusion**:
  `lui`+`addi` is 0.2% of CoreMark pairs, dependent pairs 29.6%. Run the
  pair statistics before writing an encoder; an allocator pays only
  where the value is used in place, and a guest-register cache lost 15.5%
  (88-93% of block/register pairs are touched once or twice).

### Decoders and encodings

- **Encodings sharing a slot are decoded in one place**, common case
  first, and **enumerate the slot against the vendor's assembler** before
  writing a constant (`scripts/g4mh-check-encodings.sh`, binutils for
  PowerPC). Holes sit between implemented neighbours.
- **A suite of instructions cannot see the encodings that are not
  instructions.** Raw encodings on the board found 465 of 6,000 wrong on
  ARMv7-M; both decoders are held equal over all 402,712,576. And 327 words of
  RV32's OP-FP and multiply-adds ran that are none, the rounding mode asked about
  by six and not by nine, with arch-test's F and D green (`fp-words.S`): ask it in
  one place, in front of them all (`f_rounds`).
- **The board's table is not the manual's.** The M7 raises UNDEFINSTR for
  wrong should-be bits and for every UNPREDICTABLE sp/pc choice asked,
  but executes an LDM of one register, REV/CLZ with Rm copies
  differing and ADD/SUB sp, sp, Rm with any shift -- and every
  UNPREDICTABLE IT form: a nested IT replaces the block, B\<cond\> and
  CBZ inside one ignore its condition, and any pc-writer ends it even
  when skipped. Ask, keep the answers (`test_sp_pc_board_answers`,
  `test_it_board_answers`), and ask dangerous encodings last -- or
  resume past them (`run.py --resume`): a case after which the board
  says nothing more is an answer too.
- **What one core refuses its successor may run**: the M33 ignores nearly
  every should-be bit the M7 faults on, runs loads that write back their own
  target, the base last, and clips a bitfield past bit 31 -- and refuses the hint with bit 13
  the M7 runs. A second core of a family is asked the whole table again,
  each field wrong alone and all together (`forms.py`, 2,107 forms).
- **An `else` after the cases you lower takes every case you did not
  list**: the vector translator tested funct3 for OPM and read every
  other value as OPI, so an OPFVV ran as `vadd.vx`
  (`rv32-jit/opfvv-lowered-as-vadd-vx`, four minutes of `rv32-vec`).
  Name the values a table is for.
- **A register field reused as an opcode extension will not tell you**
  (G4MH `reg2 == 0`, five instances, the last stopping every C guest);
  check every instruction sharing the opcode, and its width.
- **A staged decoder's first stage is where the exceptions hide**
  (`g4mh_insn_len` and the 48-bit `JR`); one rule in one place, held by
  a property test.
- **A field read too narrow aliases half the instructions** (`e_bc`'s
  BO32), and a translator that reads a field as an index translates the
  reserved values (RV32 LOAD's `f3 & 3`).
- **A mode flag whose only writer is a unit test is not a mode** (`vle`).
- **A second reader of the encodings has the first one's exceptions to learn**: the
  ETM asks a word whether it is a branch, by the M7's masks, and an M33 runs a BX
  whatever its should-be bits: run as one, traced as none, under 2,851 lines equal to
  the board's, until a fuzzer's first minute (`armv8m_canonical`, `narrow`).
- **A field's top bits may live in another field**: CACHE's cacheop takes
  reg2's low two, so four of G4MH's five cache operations were RIE --
  under a comment naming all five.
- **The disassembler repeats the decoder's old mistakes**: G4MH's
  printed PUSHSP and POPSP as `di` from bit 15 alone, long after the
  interpreter's comment said why that was wrong.
- **The disassembler is not a decoder.** `.short` cannot tell a gap from
  a correct decode; read a trace's pc deltas, and confirm a tool's
  "unsupported" was said, not omitted (CC-RH's listing parser).
- **A decode table typed from a manual goes to the vendor's assembler
  first**, and each bit that tells a row from another is asked wrong alone:
  six of MVE's the M55 does not look at (`mvegen.py`, `near`). And a table
  read through costs most for what is not in it: 15% of the N6's vector
  loops, scalar FP against 198 rows (`MVE_KEY`).
- **An oracle is code too, and has a reference table**: the EFPU model's
  square roots, `test_disasm`'s 71 words against binutils, `check.py`'s
  stale exception list.

### Emitters (Thumb-2 and x86-64)

- **An encoder whose wrong answers are other valid instructions needs its
  boundary values tested.** A register that does not fit the 16-bit form
  (`CMP r8` became `CMP r0`), a hand-built ModRM (`r12` became `esp`),
  `imm5 == 0` (LSR/ASR #0 mean #32, ROR #0 is RRX), a VFP register's low
  bit (`t2_vfp3` put D in `sub`; odd registers in every field now). And
  an encoder that refuses a register emits nothing: never `(void)` its
  answer (`t2_movs_imm8(T2_LR, 0)` left lr, and vxsat, as they were). Register parameters go
  through `encode.c`/`emit_cmp_hi`.
- **`MOVS` writes N and Z**: set the false value before the compare.
- **Branch range is a silent cliff**: pick the encoding by reach
  (`emit_bcond_back`). And a branch's kind is part of its encoding: a
  `B<c>.W` patched with `B.W`'s fields is a `B.W` -- the strided
  loop's vl-0 exit, 263 inputs on the board. Record the kind where the
  branch is emitted; `t2-check-encodings` is a ctest.
- **ARM orders FP flags opposite to RISC-V** (`RBIT`, `LSR #27`); set
  FPSCR.DN, clear FZ; float-to-int differs only on NaN (`VCVTR`, then
  fix with `VCMP` and `IT VS`).
- **What a stub is handed is part of its contract, and only a chained
  program tests it**: the x86-64 exit stub takes the pc in `eax`; a block
  that stored it from elsewhere passed the unit tests, 317,500 cases and
  fuzz-ir, and *Gods* went wrong.
- **A block that sets a mode states it**: MXCSR is a constant, not the
  caller's masked.
- **System V wants rsp 16-aligned at a call**, and `jalr ra, ra` computes
  the target before writing the link.
- **The M7 needs I-cache maintenance after emitting** (clean to PoU,
  invalidate); it is the platform's (`board_sync_icache`), and a shipped build runs without any
  of it, its buffer beginning in DTCM. Ask it from SRAM1 (`check-icache-sync.sh`), where each
  piece taken out fails CoreMark or `remap`.

### Architecture details that cost a session

- **RISC-V F/D**: NaN boxing is a change to F, per instruction -- `FLW`
  and `FMV.W.X` write boxed, `FSW` and `FMV.X.W` move raw. There is one FP
  implementation (SoftFloat via `rv_hart_fp`), with the IEEE-exact five
  open-coded only after NaN and flags were written down.
- **PMP**: the lock bit says who an entry binds, not whether; `1u << 32`
  made the widest region the narrowest; execute permission was checked
  nowhere (grep for the enumerator); it applies per halfword. U-mode
  turns latent M-mode bugs into failures. And an access half inside an
  entry fails even an unlocked one, in M: the matching rule comes before
  the lock rule (`pmpstraddle.S`, `rv_pmp_needed`).
- **A privilege rule nobody has run from the refused side is not
  implemented** (MRET ran in U-mode until `umode.S`).
- **A return restores only what the manual names**: G4MH's CTRET put all
  of CTPSW -- a register user code may write -- into PSW, and user code
  returned to supervisor mode. When privilege arrives, list every
  writer of the mode bit and every register each reads from.
- **A cause that is a range is a range at every reader**: UCPOP is
  `80H`-`82H`, and `81H` went to SYSERR's vector at EI level because two
  switches knew `80H`.
- **The M7's lazy FP save takes its exception from the reservation and
  its LSPACT from now**: MMRDY picks MemManage or a FORCED HardFault,
  LSPACT survives only if a MemManage could be taken at the save; the
  save stops at the first refused word, and a bus error is a store's
  (`lazy-*`, `armv7m_fp_lazy_save`). A return with something pending
  tail-chains, which only the FP reservation shows (`lazy-mm-pend`).
  Refused at -2 with HFRDY clear, it locks up with FORCED and IACCVIOL,
  which no other lockup sets (`lazy-lockup`, read through the probe
  from the locked-up core).
- **An M7 store's bus error is imprecise** (`sys.c` `bus-*`; a load's is
  precise, BFAR the first byte refused): the store retires and the
  BusFault pends. Made deterministic, it must be so on every path that
  can raise it -- the JIT's store helper stopped its block, the
  interpreter fallback did not, 68 instructions apart. **So is an
  exception frame's** (`stk-*`): the exception is entered, STKERR never
  set.
- **A frame belongs to the code it saves**: the MPU checks a push with
  the interrupted code's privilege and a pop with the returning code's;
  a failed pop tail-chains, the frame left in place and LR the
  EXC_RETURN that failed; a refused push's MemManage is ranked against
  the original like any pending pair (`test_stacking_board_answers`).
- **A rule stated per instruction is not enforced per value**: the
  ARMv7-M run loop took any 0xFxxxxxxx pc in Handler mode as
  EXC_RETURN; MOV pc, ADD pc and BLX branch, and the F746 faults them
  (`sys.c` `excret-*`, `pc_not_exc_return`).
- **A test for the rare case must not match a common one**: a 32-bit
  CMP encodes "no destination" as pc, so every compare took ARMv7-M's
  sp/pc slow path into flash; off it, the interpreter is 2.6-4.7%
  faster (`dp_named_d`).
- **A property of a register holds at every writer of it**: the M7's sp
  drops bits [1:0] whatever writes it -- MOV, ADD, ADDW, SUB, `ldr sp`,
  a writeback through sp -- and only MSR's path masked them
  (`sp_write`, `wreg`; `spwrite.S`). Grep for every writer before
  modelling a register's rule at one.
- **A word fetched before the map changed is run as it was**: RESET puts an
  Amiga's ROM at 0 under the jump behind it, which is how each is started again
  (`m68k_keep_next`; Linux's loader found it, the Kickstarts reset from ROM).
- **What is pushed is popped with the same table**: a 68020's format 9 frame
  was pushed as 8 bytes and RTE took 20, and no test ended one with the other.
- **What an instruction had already done is in the frame, or is done twice**:
  a 68030's instruction run again after a page fault read its operand after
  the write behind it (ADD's flags of the sum twice), took a handler's half
  of an access for the whole, and asked a device again (`m68020_redo_t`).
- **An access the processor makes for itself has its own function code**: a
  table search is the supervisor's, whoever's program it is for; made in the
  user's name, a TT refused it its own tables (`bus_fc`).
- **A refused instruction has not happened**: MDP is resumable, so a
  SET1 whose store is refused must not have moved Z (FEPSW held it), a
  doubleword refused on its second word must not have stored its first,
  and a POPSP stopped partway must not have loaded sp.
- **A permitted imprecision is permitted until a program computes with
  it.** FS "may be dirtier" held until a program cleared one FS bit and
  read Clean against Off: mark FS Dirty where an f register is written
  or fflags changes, on both backends (Sail's rule; `probes/fsdirty.S`).
- **A wider access built from narrower ones skips the checks of the
  whole** (`fld` at 4 mod 8; PMP matched by first byte; a misaligned
  store across a page wrote the next physical frame).
- **A failing operation must still ask whether it could have succeeded**
  (`sc.w` to no memory). And an order of tests is a rule: the FMA asked
  "a NaN?" before "0 * inf?", and 0 * inf + qNaN left NV clear where
  RISC-V, Sail and Spike set it (`probes/fmanv.S`).
- **Sv32**: blocks are keyed on virtual addresses; `satp.PPN` follows the
  physical width, and a PTE's PPN past it is an access fault, not an
  alias (it was masked: `sv32ppn.S`); a 32-bit instruction can straddle
  a page.
- **Semihosting answers M-mode only**: answering U-mode `write()`
  imitated success and hid the kernel.
- **The product manual's limitations section is the spec where the
  standard is silent**: the U2B's says an invalid result is `7FFF FFFFH`
  and which quiet NaN wins; the FPU returned RISC-V's `7FC0 0000H` under
  a comment calling payloads unverified, and broke eight more of its
  rules -- flushing, E, tininess before rounding, cause bits only on an
  exception (`g4mh_fp.c`, both units).
- **What there are two of changes places when the mode does**: G4MH's host and
  guest have twenty registers each; the ones in use stay where every instruction
  looks, and nothing on its path asks whose they are (`g4mh_hv_enter`).
- **Two registers that are views of one thing are held as one thing**
  (G4MH IMR and EIC, FPSR and FPST/FPCC/FPCFG), and a threshold that
  counts what is *allowed* is `p < value` (PLMR, EIMASK).
- **A signal's name is not where it goes** (WDTB's NMI): read the
  destination and its reset configuration. `INTECMNMI` is FEINT and not
  FENMI, and each of FEINT's sources is masked out of reset
  (`FEINTMSK`): left out as "modelling the manual rather than the part",
  the mask was a guest given interrupts that the part keeps from it.
- **Shared state kept per instance is written in one** (G4MH INTC2).
- **A stride right only because nothing uses it is wrong**
  (`rv_freg_offset` kept `n * 4` after D widened `f`).

### Arch tests and configuration

- **"Config" is five places** -- see Conventions. A failing arch test may
  be the Sail config (`amocas` under `AMOArithmetic`): diff
  `sail_riscv_sim --trace-instr` against `emu-host --trace-count`.
- **ACT selects suites by directory name**, and REQUIRED_EXTENSIONS
  admits; naming 15 unnamed suites found 13 failures, all the emulator.
  Declaring an extension releases tests in suites already named.
- **arch-test validates against a description**: an option that changes
  behaviour (`RV32_MISALIGNED`) changes the description too, so the script
  builds its own runner.
- **UDB names every parameter it wants**; take them from an existing
  config. Keep `medeleg`/`mideleg` delegatable masks equal to the core's.

### Boards and probes

- **A secret that may be written once is asked for first**: the RP2350's core 1
  waits for the salt of its coprocessor, which a debugger's image has to give
  and a second one makes a fault (`to_the_rom`, smp.c).
- **A failed flash leaves the previous firmware running**, and repeated
  attaches can silence another board. Set `EMU_PROBE` with several
  probes, open consoles by-id, replug (or `usbreset`) when a console goes
  quiet with no firmware change, and **ask the core where it is** before
  believing a tool that says it started it (the N6 programmer).
- **A test that turns on what it never set up makes later results depend
  on the layout**: `t_ids` wrote CCR = 0xFFFFFFFF, which enables the M7's
  caches uninvalidated -- one value logged twice in every run, then a
  HardFault loop once code moved. A difference every run shows is a
  defect until explained; ask the core (gdb through probe-rs), not a
  polled console stuck behind the fault.
- **The same bit on two parts is two questions**: the N6's counter runs
  through a WFI without DBG_SLEEP, where the F746's stops; it sets
  nothing (`check-wfi-attach.sh TREE stm32n6`). And one family is three
  peripheral lists: the F446 has no RNG, so Zkr is off there -- only
  its build said so.
- **A system reset is not a start**: the F746 keeps its trace units through
  SYSRESETREQ, locks, comparators and a running CYCCNT (`reset.c`, 103 lines).
- **A register only a power-on reset clears is set by whoever wrote it
  last -- the probe included.** Without DBGMCU_CR.DBG_SLEEP a WFI on the
  F746 stops CYCCNT (43,558 cycles in 250 ms) and shuts the probe out;
  probe-rs sets it (0x7) whenever it attaches, so a firmware that never
  touched it passed the check that should have failed. Every F746 build
  sets it now; measure such a bit from inside the firmware, with no
  probe in the loop (`-DEMU_WFI_CHECK=ON`, `check-wfi-attach.sh`). And to act on a board mid-run,
  time it from the console as it arrives (`board-run.py` `BOARD_AT`) --
  its capture is printed only once the run is over.
- **The part answers before the core does**: on the N6 an access to unset
  external memory never ends, one to a Secure alias is a SecureFault, and
  unwritten DTCM an ECC error, a word of which a halfword was written too
  (`n6_start.S` clears all of it, not `.bss` alone); the harness maps its own
  ranges and nothing else. And **an imprecise error's moment is no answer**: linked another way
  the same test had it before the SVC and not after (`stk-bus-*`; the test's
  code is aligned to 32 bytes now, and it stays put).
- **Set is not armed**: an FPB of version 1 compares words, and of two breakpoints
  in one word the second stops nothing, with every tool saying that it is there
  (GdbTrace's stop on a fault, on an STM32F100). Ask whether it stops.
- **A clock that the harness needs is the harness's to turn on**: the N6 answered with no trace at
  all until `swo8.c`'s set `RCC_MISCENR.DBGEN`, which nothing of ours had. And two instructions
  issued at once are told as two where a rule says the first: an ISB between them.
- **The part says which it is**: an "STM32F103" was an F100 and an "L011" an L031
  (`DBGMCU_IDCODE`). And an OpenOCD configuration that names no probe takes the first.
- **Who may be debugged outlives the reset pin**: DAUTHCTRL, written by a test of it, had the N6
  refuse its next image until the power was cut, and the RP2350 until its rescue (`run.py`,
  `tzdbg`). And a part that says nothing may have a probe that says nothing: four of the N6's runs were
  its ST-LINK's, which a USB reset gave back.
- **The reset pin does not reset the debug logic**: a run of the N6 cut short in a
  trace's flush left one in progress for the next, then a core that no tool
  found; its debug port has a request for it (`scripts/n6-free.sh`). And a part
  that says it can wait for its trace may wait for ever: the RP2350's M33 did
  (`STALL`, etm.c). Nor does a reset empty the RP2350's FIFO between its
  cores: a word in it was an interrupt pending in 2,656 of `tz`'s 4,637
  answers, which had all agreed when they were kept (`rp2350_start.S`).
- **A reader has the part's options too**: two cores' ETMs leave a field out of
  a cycle count (`TRCIDR0.COMMOPT`), and read as the M7's each count was a number
  of commits, in 26 lines that looked like the part's own ways.
- **A question written for the sibling finds the elder wrong**: why an M33's first
  call had its return said was asked of the M7 as well, and 2,182 answers given
  back exactly had not said that its own does (`opening`, armv7m_etm.c).
- **The probe is part of the state a core is asked in**: DebugMonitor's
  priority reads as zero to the M33's Non-secure state because the probe had
  given the exception to the Secure one (DEMCR.SDME), and an interrupt pending
  in every M7 answer was the FPU's own, 81. So is its history: the N6's record
  of a memory error, which came between two runs, made a register read-only
  (`ERRADDR0`; `own`, tz_v81.c, clears it first).
- **Read a control register back after a barrier**: straight after
  the write, the F746 returned LSPACT's old value beside every other
  bit's new one, which read as "LSPACT cannot be cleared"
  (`fpccr-writable`).
- **A word a tool searches the console for is reserved**: a report line
  ending "the backend emitted" became the run's banner to board-run.py
  (the last "backend "), and an A/B lost its only row that mattered; a
  capped run's "emu: instruction cap reached" was taken for a second
  banner, and every capped capture was refused. It matches a banner's
  whole shape now (`BANNER`, "emu: ... on ... @ N MHz").
- **What a tool does while the board runs, it does not hear**: `board-run.py`
  waited for the reset's tool to end before it read the console, and a guest that
  prints 50 KB at once had lost its banner by then. It reads meanwhile now.
- **What a tool finds in memory may be the last run's**: the RP2350's console
  block was looked for over 256 bytes, and the firmware before had left its own
  92 bytes on: a board that ran and said nothing (`board-run.py`, `rtt setup`).
- **A memory's timing is tested out of order**: the RP2350's faster flash
  format passed 32 words read in a row, one transaction on the wires, and
  locked up at the first jump (`FLASH_CHECK_WORDS`). What named it was the
  flash dumped through the cache and around it, against the image: four
  lines wrong.
- **Read the peripheral before suspecting the code**: a UART configured,
  enabled and muxed with nothing arriving is a wire.
- **Diff the code memory against the image** when code misbehaves on
  hardware (picolibc's `__tls` left `errno` at address 8, over ITCM).
- **An M7 port is caches and the DWT lock** (`LAR`); F7's renamed fields
  fail loudly, its HAL config names fail silently.
- **A reserved peripheral address HardFaults the emulator**, not the
  guest: test the window with registers that exist.
- **The end of the RAM is asked for**: `spe2dsp` took the 4 KB above its stack
  for it, right for each size the host was given and wrong on the F746, whose
  guest has 131,200 bytes (`ram_end`) -- and read it from DEAR: the loop was an
  `lwzu`, which refused leaves its register.
- **Board sizes are not host sizes**: 192 KB of `.bss` on a 320 KB part;
  a frontend that allocates its own memory map works on a host and
  cannot be ported (docs/memory.md); 10 KB of loop-kernel tables were a
  third of the F446's guest RAM -- read `__guest_ram_start` after adding
  `.bss`; under 8 KiB for the guest no firmware links now. And measure the
  smaller table before shipping it: the declined pcs' at 256 entries for
  1,024 was CoreMark 50% slower; 8 bytes an entry for 12 cost nothing.
- **A lesson learned in one frontend is not applied in the next**: profile
  a new interpreter on the board (ARMv7-M's MPU fetch was a third of it).

### The network path

The design is in [docs/network.md](docs/network.md).

- **A firmware that gave its console away cannot report its own
  failure**: `fatal_halt` keeps polling the stack, and failures name
  their mechanism (`addr=... halerr=...`).
- **A frame lost between two ends is counted by one of them: ask both first.** 79 of 320 were
  explained by a wait of 2 ms on the board, which was made 5, and as many were lost: the PC's driver
  had dropped them before the cable (`tx_dropped`).
- **A server of ours answers at once, and a real one does not**: a router confirms an
  address after 2.04 s, and a client that began again after 2 never had one. The time to
  wait is the RFC's (4 s; `vnet.c`).
- **Text and SLIP cannot share a wire**: the handover is one-way and
  announced, and an upload test needs a guest with a non-empty `.rw`
  (`coremark`), or it never exercises the half that was zeroed.
- **`__WFI` stops CYCCNT**, which lwIP tells the time by (29 s parked
  was 1.74 s to lwIP) -- unless DBG_SLEEP is set, as every F746 build
  now does: 53,999,852 cycles in 250 ms of WFI.
- **The host end has silent settings**: `slattach` leaves `CSIZE` at cs5;
  `scripts/slip-up.sh` sets the line and prints it.
- **At 921600 the UART must be interrupt-driven**, and an overrun left
  latched stops reception for good.
- **A recovery wired to one of two symmetric cases recovers from the one
  that does not happen** (the arena filling on the ram half); a callback
  meaning both "done" and "given up" cannot commit (a transfer is done
  when its last block is short).
- **A transport change surfaces latent bugs in code that does not mention
  the transport** (flash programming needed word alignment; SLIP's whole
  frames had hidden it).
- **Things that happen between slices must be seen where the firmware
  is**: the park loop takes uploads too; lwIP timeouts need slots it does
  not reserve.

### What arrives from outside the guest

An image, a disk, a debugger's packets, an upload, a guest's virtio rings
([fuzzing.md](docs/fuzzing.md#what-arrives-from-outside-the-guest)):
sixteen defects the first time anything fuzzed them, and a `.STX`'s track
image of no bytes, a division by zero (`stx-track-image-of-no-bytes`).

- **A count from the wire is compared halved, never doubled**: `2u * n`
  wrapped in gdb's `m` and `M` -- a stack overflow from one packet, and
  490 bytes written by a 19-byte one. Compute an end in 64 bits
  (`emu_bus_add` took a region past 4 GB for one ending below its base).
- **A buffer sized for the configuration a test had** is too small for
  the one that ships (the console's 192 bytes cut the banner once the
  ISA string grew by the crypto extensions, then the `-- ir --`
  report, one format string, once it grew three counters, and then the
  JIT statistics once a long run's counts reached ten digits -- the
  thrash line read as part of the one before; a cut says `[cut]` now,
  and `console-width` computes every format's widest): `qSupported`
  fitted test_gdb's (no description)
  and gdb-check's (no flash), and every board, which has both, wrote 12
  bytes past it.
- **Who opens a port and hangs up is not the client**: GdbTrace knocks before it has
  gdb connect, and the guest held for a debugger ran to its end between the two
  (`said_something`, host_gdb.c).
- **What the part does not do for a tool, the tool does, and is upset to find done**: a
  TPIU's frame padded at every stop was 1.37 MB for 101 KB, in which GdbTrace found no
  frame; the F746 holds it until more comes (`test_held`).
- **Two clients of one resource need an owner**: TFTP and gdb shared
  the upload's start, and one's uncommitted bytes ran as part of the
  other's image. And a deferred write is counted when it is accepted
  (gdb's carry cut an image short).
- **A device taken off the bus still writes RAM**: TinyEMU's reach
  memory through their own map, so the virtio devices a reload forgot
  kept the old guest's queues, and a key press landed in the new
  guest's RAM. A reload maps them again and resets each
  (`emu_virtio_remap`).
- **An answer is marked with what it answers**: a PC that gives up a request and
  makes another has the first one's answer for the second's, unless whoever answers
  says which (`tag`, virtio_usbd.c; 300 given up in a row, each next one right).
- **A failure that a caller drops is a success**: TinyEMU's copy from a queue said
  that it was done of a buffer that is in no memory, and a transfer went out with what
  the one before had left (`own-device.patch`, `test_to_the_pc`).
- **A pointer handed out without a length is bounded by what the
  callee promises**: TinyEMU copies to a page's end, the glue checked
  one byte. Vendored code whose walkers are `static` can only be
  patched -- keep the patch beside it (`bounded-chains.patch`).

### Guests and their start-up

- **A guest initialises itself** (`start.S` copies `.data`), checks it
  fits the RAM it is given (exit 224), and keeps `.tdata`/`.tbss` inside
  `.data`/`.bss`. The host cannot prove the copy; the board can.
- **Memory a test reaches through a translation is `volatile`**: the MMU
  makes the alias, which no compiler sees.
- **An alarm that fires on equality is checked after it is set**: under the
  JIT the RP2350's next alarm was past before it was written, the handler
  still being translated, and 2 interrupts of 100 came (`rp2350drv`, `arm`).
  And time the second pass: the first is the translator's (4.8 ms for 2.3).
- **The stricter sibling runs what the others forgave**: `.data` ended at an odd
  halfword of the image, and `start.S`'s copy by words went from it on three
  Cortex-Ms; the M0+ has no unaligned access, and stopped at its eighth
  instruction (`guest.ld`, `ALIGN(4)`).
- **What a debugger writes before the program starts is not in `.bss`**, which `start.S` clears:
  a trace buffer's first packets read as branches from 0 to 0 (`.noinit`, `mtb.c`). And entered
  is not run: an exception that locks up at its first fetch has no instruction to tell a trace
  of (`armv7m_tu_stops_in`).
- **`&&label` is not a resume address** -- emit it inside the asm -- and
  entering S-mode by `mret` and leaving by `ecall` loses the frame.
- **A program with no C runtime has no `gp`**; print a line before each
  step of a test that can die, and find the faulting pc first.
- **`char` is signed on x86 and not here** (`-fsigned-char` for DOOM);
  when half of a symmetric thing works, suspect arithmetic.
- **A second target is the only audit a data format gets** (DOOM's baked
  tables: four defects), and a list derived from observing a program is
  not what it requires.
- **A device that drops what it does not recognise is a hang in the
  guest**; complete with an error (virtio's UNSUPP). Waiting for a
  completion, not reading registers, proves a driver and device agree.
- **"Runs to the instruction cap" is not "works"**: ask the device with
  a ten-line guest (the LTSC behind a hook nothing called).
- **A name in a table of events is not what is counted**: on the M55 a `POP {pc}`
  is a return where its condition skips it and none where it returns, and VMLA no
  multiply-accumulate (`pmu.c`). Ask an instruction at a time, then write it.
- **A chip answers over its whole select, not over its registers**: a
  read of the STE's scroll register on an ST is no bus error, and Gods
  stopped at the one it was given (`st_video.c`). And a wire two devices
  share is whose the last command said: the joystick's trigger is the
  mouse's right button until the mouse is turned off (`trigger`).
- **The ROM written for a machine is a document of it**: TOS 2.06 waits for
  the Microwire's data to be 0 where an article has it come back, writes
  `FF860E` on any STE with no guard, and finds the RAM by where an STE
  repeats it (`aliased`). And a younger ROM keeps things where the elder's
  programs put theirs: *Gods* writes over TOS 4.04's translation tables and runs
  40 s on what the 68030 remembers of them; the halt names it (`lost_why`). And
  a wrong model can be what makes a ROM work:
  TOS 1.04 found an STE's 1 MB for as long as it had an ST's controller.

### The contract and its callers

- **A hook the contract calls optional is optional at every caller**
  (`set_time` called unconditionally broke ARMv7-M on the board).
- **Two hooks for one thing end in one function, and a test calls the one that
  the platform calls**: G4MH's LTSC and then its TPTM were wired to
  `advance_time` alone, which no platform here uses, and the TPTM's seven tests
  called it (`devices_to`).
- **A struct the callee fills in part is uninitialised in the rest**:
  `emu_core_status` clears it once for all frontends -- and a reset
  that leaves a field keeps the last user's: `emu_ir_reset` kept
  `start_pc`, and a unit test's 0x1000 made the next test's exit a back
  edge that retired nothing and looped for ever. And three machines on one
  state: an ST's folded RAM was left to the Falcon's blitter (`aliased`),
  which only the whole run of the unit tests shows. An Amiga kept three
  things of the one before, one refusing to start for it, until each model was
  started after each other and compared by the byte with one started first
  (`test_again`): clear the lot, and there is no field to forget.
- **A halt can arrive from outside the execute switch**: test the state
  at the top of the loop.
- **Moving a value from link time to run time moves its readers into an
  order nothing checks** (`g_img_*`), and code right when something
  happened once breaks when it happens twice (the bus rebuilt without
  its devices; `emu_session_start` owns bring-up).
- **A block backend may retire more than its budget**: compare
  `total >= max_insn`, never subtract.
- **`emu_fault_t` and `rv_exc_t` are both `uint32_t`**: grep the calls
  when a success value changes -- and `PPC_EXC_NONE`, like `RV_EXC_NONE`,
  is 0xFFFFFFFF: a harness checking for zero aborted on every success.
- **A platform's own copy of shared plumbing keeps the bugs** the shared
  one fixed (the F446's guest staging).
- **`set_image` runs on a reload, never on the first start**: per-image
  state comes through `emu_boot_info_t`.
- **A signal-driven scheduler's tick reaches whatever its thread
  calls**: the host's FreeRTOS POSIX port sends the task thread SIGALRM
  every millisecond, and SDL on Wayland died of it ("connection closed by
  server") where X11 did not -- a ten-line SDL program with the same tick
  failed alike. SDL runs with the port's signals blocked (`sdl_enter`).
  And it ends a `nanosleep`: the Atari ST ran twice too fast until its
  wait went to an absolute time, asked for again (`machine_sleep`).
- **A library may take what was the process's**: SDL makes SIGINT and
  SIGTERM the window's close button, and Ctrl-C stopped no guest that had
  a window, under a comment in `board.c` that it always does
  (`host_sdl_enter`, `window-ends`, `host-sdl`).
- **gdb's protocol fails by hanging, and its register layout is not
  ours to choose** ([docs/gdb.md](docs/gdb.md)): a bad checksum is retried
  silently, `c`/`s` are answered only when the guest stops, ^C is a bare
  0x03 outside any packet. Test the stub against what it did not produce
  -- the ELF's symbol at a breakpoint, gdb's own register numbering --
  since a read-back passes against a byte-swapped encoding.

### More than one core

The SMP design is in [docs/os.md](docs/os.md#smp-on-the-host).

- **The second core is the audit of what is shared**: an image, a block
  between two cores and virtio were each on the first one's bus alone. And
  what a core holds while it sleeps the others pay for: a reservation left in
  a hart in WFI put every store of three others under a lock (`test_guard`).
- **A test of two cores needs them to meet**: a lock without its fence failed
  once in 500,000 rounds, two stores and two loads at an agreed moment one
  meeting in four. And a speed-up above the number of cores is the quantum
  (4.43 for four harts; 3.18 at one slice for all).
- **An operation atomic on the host is atomic on that host**: `amocas.d` was
  x86-64's exchange of eight bytes and four plain accesses elsewhere, under an
  `#if` nobody had built; two real M33s lost one addition in 2,000.
- **A kernel's question may be a critical section** (`xTaskGetSchedulerState`
  with two cores, asked in the tick's handler, let interrupts in as it ended);
  what empties a mailbox runs before anybody may write to it (`meet`); and a
  lock that an interrupt's handler may want is held with interrupts masked
  (`emu_lock.h`).
- **A round's barrier is looked at before it is slept on** where nobody else
  wants the core: 4,300 cycles to 1,700 on the RP2350 (`gate_wait`).
- **Grep a frontend for file-scope mutable state before running two cores
  at once**, and run a parallel test forty times: PowerPC's shared decode
  cache, a lazily built index and a stale WFI each failed one run in
  five or twenty.
- **An invalidation has a scope, and a cache a core keeps for itself has
  to honour it**: PowerPC's `icbi` reaches every processor's instruction
  cache and the others owe an `isync` alone (Book II 1.8), and it
  emptied the calling core's block table -- core 1 ran 49 of 50
  functions core 0 had replaced, in parallel only (`rewritten-by-core0`).
  Ask it of each sync instruction; the fuzzers have one thread.
- **Thread-local means per-thread initialisation**, and TLS comes out of
  the thread's stack.
- **Two reads of one value are two values** (LDL.W read twice lost
  increments), and every PE once booted onto one stack.
- **Count the system calls**: `pthread_sigmask` around critical sections
  was most of what made the parallel run slower (0.88x to 2.06x).
- **Duplicate interrupt paths drift**: G4MH's JIT had its own, and three
  features reached one copy only. Both call `g4mh_cpu_take_eiint` and
  `g4mh_cpu_take_fe` now; merge a copy before the next change, not after.

### Performance costs and where they land

- **What is done once a slice is measured too**: G4MH's devices told the time
  every 4,096 instructions, ten 64-bit divisions among it, were 1,100 cycles
  and 2.3% of CoreMark, committed in three parts and found by the last one's
  A/B. Told only while a timer runs that would speak by itself, 0.9% better
  than before there were any (`something_counts`, `test_what_counts`). And an
  answer only a parked core's is read for was worked out for one that runs, by a
  look at each of 1,024 channels: 7.9% of CoreMark's (`wakeable`).
- **Anything on the fetch path is paid by every guest**: give the
  features one branch (`fetch_guard`, 9.3% to 2.7%), and measure a
  feature's cost by compiling it out (Sdtrig 14.8 host cycles an
  instruction, PMP 3.2; hoisting the load made it worse).
- **What a build option costs is paid by every frontend compiled beside
  it** (PowerPC's byte-order test cost RV32 6.1%), and an `ALWAYS_INLINE`
  in the bus is part of every interpreter loop.
- **Code reachable from an interpreter's rare cases goes out of line**
  (`EMU_NOINLINE`): LTO inlines it and costs the loop (TLB flushes 2%,
  PowerPC's reservation code, G4MH's LDSR permission checks 2.2% on the
  F746 -- 0.4% once out of line; ARMv7-M's exception-return faults,
  1.5%, by pushing `t32_dp_reg` out of the loop in their place).
- **A test in front of a rare loop can put the loop in the common path**: asking
  "is this watched?" before an unaligned access's bytes made the M7 interpret 7%
  slower, GCC having inlined the bytes; out of line, ARMv8-M gained 4%, and asks
  nothing (`rd_parts`, `wr_parts`).
- **A new call site of something the loop inlines is a decision handed to
  LTO**; check `nm` and measure on the board (21% on the F746; 14.8% when
  E-Trace's walk called `rv_decode_expand_c`, and `expand_q0` left ITCM)
  -- on the path the callee serves, not only the default build's: a
  third caller of E-Trace's `open_insn` made the M7 call it once a
  traced row, 9.3% under the JIT, while the commit measured untraced
  CoreMark (`WALK_ONE`). Code
  nothing runs can tip it too: G4MH's FXU moved the JIT's per-block
  hooks, 2.7% on CoreMark. A hook called once a block goes in ITCM
  (`EMU_HOT_TEXT`): `EMU_ALWAYS_INLINE` does not reach through a
  function pointer, and `nm` said so (1.4-6.3% on four frontends). A
  helper called once an instruction goes there too: PowerPC's FP path,
  3.7 KB in flash, was worth 17% of Whetstone in ITCM, where the call
  itself was 11%. And so does the stub in front of it: E-Trace's walk
  in ITCM behind its 16-byte cold entry point left in flash -- a veneer
  out and one back every traced instruction -- made the interpreter
  0.6% slower; with the entry beside it, 5.3% faster
  (`EMU_IN_HOT_TEXT_LATE`).
- **A function GCC inlined for one core it may call for the next**: ARMv7-M's
  and ARMv8-M's `step` sat in the ITCM loop unasked, ARMv8.1-M's was in
  flash, 229 host cycles an instruction against 163 forced in
  (`STEP_INLINE`), and then TrustZone's, 230 against 170 -- and forced for all three, ARMv8-M's at -O3 was 536
  bytes past ITCM. Look at `nm` for each core and each build type.
- **Take the cause out of the loop, and do not force the effect back in**: given
  the trace units, ARMv8-M was 205 host cycles an instruction for 146, `step` left in flash;
  forced in it was 154, and four more words to the compiler moved it between 150 and 156. What
  they ask once a run, asked around the loop and not in its function, gave 150 with
  `step` left to GCC, and the M7 and TrustZone what they had (`stretch`, `raised`).
- **A variable whose address a rare case takes is in memory for the common
  one**, and moving that case out can push a whole half of the interpreter
  into flash: ARMv8-M's retry off the hot path read 160 -> 179 cycles on the
  F746, `exec16` having left ITCM, and 150 with it forced back. Read `nm`
  after each variant, not after the last (`step`, armv7m_interp.c).
- **A result to test is paid for by who can never get another**: TrustZone's
  refusable return gave the function that writes a loaded pc an answer, and
  ARMv8-M, where it is always yes, was 6.2% slower interpreted. Ask in a forced
  inline that is constant elsewhere (`bx_write_pc`); and bisect the commits
  before explaining by `nm`, whose suspect was innocent.
- **An out-parameter on a hot function is not free** (+1.3%), and cold
  state goes at the end of a hot struct -- unless the struct's size
  places what follows it: E-Trace's flags at `rv_hart_t`'s end cost the
  JIT 0.48% (the buffer after it moved), in its padding 0.24%.
- **A CSR that can be read is a case in the interpreter's loop**: `stimecmp`'s, 112 bytes of
  `interp_run`, cost RV32 CoreMark 0.4% on the F746, which reads none; out of line 0.24%, and asked for in the
  `default:` instead, which looked cheaper still, 0.6% (`stimecmp_read`).
- **A counter costs everyone who never reads it**: keep it where its
  question is asked; remove one nothing reads (G4MH's `cycles`: 4.5%
  interpreted on the F446).
- **At this size the compiler's choices move a row as much as the code**:
  measure every variant, on the machine whose cost it is (of six forms
  of ARMv7-M's sp/pc rules, the cheapest on x86-64 was not the cheapest
  on the board; seven forms of the sp mask read -4.7% to +5.5% on the
  F746, callgrind -1.1% for each). Ship the binary you measured.
- **An `-Os` anywhere on the link line links picolibc's size variant**,
  whose `memset` and `memcpy` are byte loops, whatever the compile used;
  GCC calls them for a struct assignment too (PowerPC's decode clear was
  25% of its interpreter). The firmware links the speed variant now --
  every JIT 1.0-5.4% faster -- except the N6, which has no room for it.
  Grep a hot path's disassembly for `bl memset`.
- **A specification's flowchart, transcribed, runs in full for every
  row**: E-Trace's `encode` computed fifteen conditions a row, 72 host
  instructions, where nearly every row sends nothing; one test of the
  quiet case, its terms the slow path's negated, took a traced run from
  362 to 221 host cycles an instruction on the F746 (`win`).
- **Compressed guest code is slower to interpret** (Zcb in the guest's
  march, 9%); `-Os` is 33% smaller and 8.8% slower; a last-block cache in
  front of the hash was 1.2% slower.
- **Where an interpreter runs from matters before what it runs**: ITCM
  fixed ARMv7-M's layout sensitivity on the F746 and was 4.8% slower on
  the N6.

### Oracles

- **No GPL emulator, even as a reference.** The references are the real
  boards, Sail, Spike (BSD-3, built by `scripts/fetch-spike.sh`), and for
  the 68000 SingleStepTests' cases (MIT, `scripts/fetch-m68000-tests.sh`):
  a model of the microcode and not a processor, so say which. A program
  timed on the machine is one too, and outranks a rule: MPP's overscan
  routine refused by 18,304 pixels a line the articles, the model and the
  tests had all agreed to remove (`mpp.py`).
- **Software written for a part is an oracle that reads what it is told**:
  Motorola's package on the emulated 68040, 376,000 cases, refused a frame's
  size, its condition codes and four constants of the 68881's ROM that two
  readings of the manuals had agreed on (`fpsp.py`).
- **A manual's pseudo-code can be run**: 934 of SPE 2.1's pages, read out of the
  PDF and executed, are the vendor's reading and not a second one of ours; 143
  are wrong by their own prose, and each correction has its reason beside it
  (`spe2pim.py`, `ERRATA`).
- **Two readings by one author agree on the author's mistakes**: the
  DSP56001's C and its model, 1.2 million cases, on a modulo moved by nought
  that the manual works out with numbers. A model finds slips, a manual's
  worked examples misreadings: run both (`dsp.py`, `test_dsp56001`).
- **A ROM's tables beside the documentation of its calls are an oracle**: the
  registers of TOS 4.04's 98 modes, and what each mode's number says it looks
  like, gave the VIDEL's clocks and hold every pixel (`falcon_modes.h`).
- **The oracle is a reading too**: the interpreter was the wrong side
  eight times of eighteen; ask Sail and Spike or the board rather than reason
  which to fix. Where no suite exists, write a probe
  (`tests/arch-test/probes/`, run by `scripts/run-probe.py` and
  `ctest -L probe`), with any permitted difference listed in it
  (`probe-permitted:`).
- **A mutant of a guard that changes nothing may be the interpreter's
  defect**: the translator left a mask over its source group to the
  helper, which computed what the specification reserves and Spike
  refuses -- three encodings, under a doc that said both
  (`overlaps_mask`, `probes/vec-overlap.S`).
- **A second model is a second reading, and its configuration is part of
  its answer**: read its CSR masks before its semantics (Spike's
  `mcounteren` without Zicntr in `--isa`). And a model told what we do agrees
  with it: menvcfg's FIOM was made read-only zero "found by asking Sail", whose
  `writable_fiom` this tree had written, and the specification allows it to no
  hart with Sv32.
- **An oracle linked in may be answered by our own code**: Spike's SoftFloat has
  this tree's names, and compared our arithmetic with itself
  (`fuzz-rv32-spike-softfloat`).
- **A reference model is tested where its authors ran it**: E-Trace's
  reference encoder sends a session's last address twice when its last
  encode already had, and never sets its notify flag; the encoder that
  followed it matched packet for packet until a trigger ended a session
  on a reported row, and only the reference *decoder* disagreed
  (`etrace_ref.py`, 7.5.1).
- **The list of what is to do is a reading too**: G4MH's data access errors were "a SYSERR" in
  TODO.md, in our own page and in the tests, and in the manual no exception at all: an error of
  the ECM's, and a load that reads 0 (`g4mh_access_error`).
- **For G4MH and PowerPC the manual is the only authority**: a shared
  misreading is invisible to every check, so say so wherever a result is
  quoted.
- **Two documents from one vendor are still two readings**: the G4MH
  virtualization manual put FPE at EI level (the frontend had FE) and
  said when MDP's MS applies; and a chip manual can describe a different
  core (the MPC5675K's e200z7: 64 TLB entries, against 32). SPEPEM and
  the e200z759n3 manual give the guarded MACs' -1.0 squared opposite
  signs, and only the core's saturates `evmwssfaa`.

### Editing hazards

- **A grep hit is a line, not a behaviour**: one masked bit in
  fuzz-ppc-tlb's `make_safe` became "it never sets `MAS2[E]`" in a
  commit, its docs and a lesson -- the function masks it only over the
  code. Read the function before the line becomes a sentence. And a
  manual's overview is not its contents: "the e200z759n3 manual gives
  EFPU2 alone" sat over its chapter 6, SPE 1.1's 170 instruction pages.
- **A redirect does not say whether it creates or replaces**: `cat >
  tests/guest/vecmask.c`, for a new guest, wrote over the committed one
  of that name. `[ -e ]` first; `git status` after.
- **Replace the smallest unique string**, never a span between markers
  (one edit removed 99 lines of `docs/TODO.md`); assert the line count.
- **Never `git checkout -- <file>` with uncommitted work in it**; copy to
  the scratchpad first.
- **A mutation driver restores whatever its backup was**: take backups in
  the run, give a restored file a new mtime, rebuild before the
  baseline, and assert the binary was relinked. And restore before
  printing: piped into `head -1`, `ir-board-mutant.sh` died of SIGPIPE,
  an EXIT trap does not run on a signal, and nine mutants stacked --
  rising verdicts, two pairs identical.
- **Adding a table entry must not replace its neighbour** (IVPR over
  ESR).
- **A formatter can break a source whose binary is committed** (CC-RH's
  `;` comments), and a fence is checked by running the formatter through
  it: `clang-format off` must be the bare comment.

## Conventions

`src/emu/` is portable C11 with no platform *and no ISA* dependencies, and must
stay that way — it builds for ARMv6-M through ARMv8.1-M and for the host. It
knows about regions, permissions and access widths; it does not know what an
architecture calls the fault that results. Accesses report an `emu_fault_t` and
the frontend maps it (`rv_exc_from_fault`; G4MH's, a data access that traps
nothing, `g4mh_access_error`).

`src/frontend/<isa>/` owns one instruction set. Shared semantics within a
frontend (`rv_hart_amo`, `rv_hart_cbo`) live beside the state so that
frontend's interpreter and JIT cannot drift apart. New RV32 ISA work goes in
**both** RV32 backends plus `tests/arch-test/` config, or is declared
unsupported.

"Config" is five places, and each has been the one that was missed:
the UDB yaml, `sail.json` (a separate job, and Sail may not have the
extension at all), `RV32_ISA_STRING`, the configure summary in
`CMakeLists.txt` (held to the string by the `rv32-isa-string` test), and
the default suite list in `scripts/run-arch-test.sh` -- **by directory
name**, so check `ls build/arch-test/tests/rv32i` for a second directory
with a longer name before believing a suite is covered.
The `--misaligned` description is generated from the first two by
`tests/arch-test/derive-misaligned.py`, so edit the base and run both
modes; the script fails if a line it rewrites has moved.

Enabling `F` forces `Zcf` on RV32 (UDB rejects the config without it),
and CoreMark's `core_main.c` defines `main()`, so `-Dmain=...` is scoped
to that file.

### Adding a frontend

1. `include/<isa>/` — public headers, `<isa>_` prefixed
2. `src/frontend/<isa>/` — state, decoder, interpreter, its own devices
3. one `emu_cpu_ops_t`, declared and listed in `src/emu/emu_cpu.c`
4. `option(EMU_GUEST_ARCH_<ISA> ...)` and a `target_sources` block in
   `CMakeLists.txt`
5. tests in `tests/unit/`, guarded by `EMU_GUEST_ARCH_<ISA>`
6. a `tests/fuzz/fuzz_<isa>_jit.c` target on `fuzz_harness.h`, and a
   guest with a vector table that names its cause

Nothing in `src/emu/` or `src/platform/` should need editing beyond step 3.
A frontend whose guests are linked for a part's own addresses says so
in `emu_cpu_ops_t::guest_map` (ARMv7-M's is the M7's, docs/memory.md);
the platform builds from it, and the frontend still owns no memory.
That is the property to check when the contract changes: build the firmware
with `-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON` and see that it
links -- and that the frontend does not allocate its own memory map
([docs/memory.md](docs/memory.md)). G4MH's scope is in
[docs/frontend/g4mh.md](docs/frontend/g4mh.md).
