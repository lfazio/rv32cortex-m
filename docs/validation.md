# Validation

Each frontend is held against something that is not this code, and what
that something is differs for each — which is most of what this page is
about.

| frontend | reference | where |
|---|---|---|
| RV32 | the official architecture suite (Sail computes the expected values), the Berkeley suite | below |
| G4MH | **none.** Renesas' assembler as a second encoder, and compiled guests | [frontend/g4mh.md](frontend/g4mh.md) |
| ARMv7-M | **a Cortex-M7**: the same programs on the Nucleo-F746ZG and on the emulator | [frontend/armv7m.md](frontend/armv7m.md) |
| PowerPC | binutils for every encoding; a Python model on unbounded integers; exact rational arithmetic for the FP unit. **No e200** | [frontend/ppc.md](frontend/ppc.md) |

```sh
./scripts/run-arch-test.sh       # official riscv-arch-test
./scripts/run-riscv-tests.sh     # Berkeley suite
./scripts/build-matrix.sh --test # every configuration, and its ctest
./scripts/report-figures.sh      # the host figures, regenerated
```

## RV32: two suites, and run both

They cover different things. A regression that only the Berkeley suite
catches will sit unnoticed if only arch-test is run — which is exactly
what happened to `rv32mi/csr` when F was added — and it runs the other
way too: four `ExceptionsSv` tests failed for six days while riscv-tests
stayed at 77/77, because its guests never make a misaligned access.

Keep the suites' `-march` in step with what `misa` advertises:
`rv32mi/csr` deliberately fails when built without F and run on a core
reporting F, and that failure looks like an emulator bug until you
disassemble the test.

Both are wired to CMake targets as well:

```sh
cmake --build build/host --target arch-test        # official RISC-V suite
cmake --build build/host --target arch-test-quick  # base integer only
cmake --build build/host --target riscv-tests      # Berkeley suite
cmake --build build/host --target validate         # everything
```

Current state:

| | result | runs on |
|---|---|---|
| `riscv-arch-test`, interpreter | **510 / 510** | host |
| `riscv-arch-test`, `EMU_EXTRA_ARGS=--jit` | **510 / 510** — the whole suite through translated code | host, x86-64 |
| `riscv-arch-test --misaligned`, both backends | **523 / 523** — the default build, `RV32_MISALIGNED=ON`, and the four `Misalign*` suites it qualifies for | host |
| `riscv-tests`, interpreter | **77 / 77** | host |
| `riscv-tests`, `--jit` through an `EMU_HOST` wrapper | **77 / 77** | host, x86-64 |
| `ctest`, the default host tree -- all four frontends (`host-all`) | **56 tests**: unit, the guests of every frontend, most of them again under `--jit`, and `gdb-check`. 20 of them failed in this configuration until their flat images named a frontend: a `.bin` carries no architecture and runs as RV32 | host |
| `ctest`, RV32 alone | 20 tests | host |
| `scripts/gdb-check.sh`, the `gdb-check` ctest | a real gdb attached to all four frontends, interpreted and under `--jit`: pc at a breakpoint against the ELF symbol, the stop reply's register number against gdb's, a register round trip, `stepi` landing on the next instruction, a breakpoint ahead hit, memory -- **8 of 8 sessions** | host, x86-64, gdb-multiarch 17.2 |
| the ARMv7-M guests, both backends | all eight pass, each with the host's retired count to the instruction | Nucleo-F746ZG |
| `isatest`, JIT | **937 checks**, 96,995 retired -- the count the x86-64 host gives, which interprets 2,710 of them (2026-10-25) | Nucleo-F746ZG and Nucleo-F446RE, Thumb-2 |
| `isatest`, interpreter | **937 checks**, 96,883 retired, as on the host | Nucleo-F446RE |
| `fuzz-rv32-jit`, ten minutes ([fuzzing.md](fuzzing.md)) | 157,768 inputs, 150,680 compared between the interpreter and the JIT, no divergence once four defects were fixed; 7.8M translations and 9.8M block entries, so the JIT ran | host, x86-64, clang 21 under ASan and UBSan |
| `fuzz-armv7m-jit`, twenty minutes | 666,479 inputs, 622,915 compared, no divergence once three defects were fixed; 827,853 translations, 12.1M block entries (2026-10-26) | host, x86-64, ASan and UBSan |
| `fuzz-g4mh-jit`, twenty minutes | 134,211 inputs, 119,843 compared, no divergence once one defect was fixed; 12.5M translations, 32.8M block entries | host, x86-64, ASan and UBSan |
| `fuzz-ppc-jit`, twenty minutes | 1,845,065 inputs, 1,771,551 compared, no divergence once one defect was fixed; 113 ended in a timer interrupt and are not compared; 2.1M translations, 112M block entries | host, x86-64, ASan and UBSan |
| `fuzz-ir`, ten minutes on four workers ([fuzzing.md](fuzzing.md#the-ir-with-no-frontend)) | 5,658,718 random IR blocks, 5,595,340 compared between the reference on the block as built, the reference after the passes, and the x86-64 lowering; no divergence once three defects were fixed (two in the reference, one in `pass_reg_traffic`); eight mutants found (2026-10-26) | host, x86-64, ASan and UBSan |
| `fuzz-rv32-mmu`, ten minutes on four workers ([fuzzing.md](fuzzing.md#translation-and-protection-rv32)) | 6,196,844 inputs, 65.9M loads and stores through Sv32, PMP and the data TLB against a walk written from the spec, 17.6M data TLB entries checked; no divergence once two defects were fixed (a PPN past the bus, an M-mode straddle of an unlocked PMP entry); thirteen mutants found (2026-10-27) | host, x86-64, ASan and UBSan |
| `fuzz-g4mh-mpu`, ten minutes on four workers ([fuzzing.md](fuzzing.md#protection-g4mh)) | 1,107,316 inputs, 8.39M instructions against the U2B manual's MPU on both backends -- 3.43M completed, 1.34M MIP, 1.55M MDP (670,524 by the MPU), 2.08M MAE; 38,501 fetches across a word into another area's decision, 560,779 setting checks; no divergence once seven defects were fixed, all found writing the reference; 24 mutants found (2026-10-30) | host, x86-64, ASan and UBSan |
| `fuzz-armv7m-mpu`, ten minutes on four workers ([fuzzing.md](fuzzing.md#protection-armv7-m)) | 1,256,489 inputs, 12.6M instructions against the ARM ARM's MPU pseudocode on both backends -- 4.67M completed, 1.61M MemManage (1.28M IACCVIOL, 687,199 DACCVIOL), 766,738 HardFaults escalated, 702,575 unaligned accesses across a region's end; no divergence and no defect; 15 mutants found (2026-10-30) | host, x86-64, ASan and UBSan |
| `fuzz-ppc-tlb`, ten minutes on four workers ([fuzzing.md](fuzzing.md#translation-powerpc)) | 987,541 inputs, 8.65M runs against chapter 10 of the e200z7 manual on both backends, the JIT's blocks kept across 11.5M `tlbwe`s, MSR and PID changes -- 2.26M completed, 4.19M DTLB and 271,761 ITLB errors, 763,048 DSI, 259,063 ISI; 1.35M accesses through a mapping not the identity; 2.83M translations entered 8.12M times; no divergence and no defect; 19 mutants found (2026-10-30) | host, x86-64, ASan and UBSan |
| `fuzz-rv32-vm`, ten minutes on four workers ([fuzzing.md](fuzzing.md#fetch-and-the-jits-data-tlb-rv32)) | 2,224,770 inputs, 44.3M runs of S- and U-mode code on both backends, 43.5M held to the spec -- 5.60M completed, 28.1M fetch faults (494,286 on an instruction's second half), 8.09M data faults; 805,446 compared between the backends only, 3 set aside unfinished; 5.72M translations entered 15.6M times across PTE, satp, SUM/MXR and PMP changes; no divergence and no defect; 8 mutants found, 2 equivalent (2026-10-30) | host, x86-64, ASan and UBSan |
| `fuzz-g4mh-mpu`, ten minutes, after MEI and privilege | 222,450 inputs, 2.40M instructions on both backends -- 414,391 MDP and 613,142 MAE, each with MEI compared against table 3.38's row for what the reference encoded, 72,350 user-mode HALTs taking PIE; no divergence; 3 mutants of MEI and MS found (2026-10-30) | host, x86-64, ASan and UBSan |
| G4MH privilege and MEI, unit tests | `test_mei` (60 encodings, both backends), `test_sr_permissions` (49 cases from the tables, as data) and seven more; 28 mutants -- each fix reverted or rule broken, by `scripts/unit-mutant.sh` -- each failed by them, and MS's (2026-10-30) | host |
| PowerPC, a little-endian page (`cases.py` modes `bl`, `vl`) | 3,000 cases a build through buf's `MAS2[E]` alias and its big-endian self -- every width, byte-reversed forms, any offset, reservations, `stmw`/`lmw` -- against a model that knows only byte order, on both backends; the straddle into a big-endian page takes its DSI with ESR[BO] (11.16.5); six mutants found. Beside fuzz-ppc-tlb, which holds the plain loads, stores and multiples on such pages already: these add the byte-reversed, indexed and reservation forms and VLE, and Book E code fetched from such a page, and VLE code refused there (ISI, ESR[BO]) (2026-11-06) | host |
| PowerPC's SPE APU 1.1 (`spe.py`, `ppc-spe-model`; [frontend/ppc.md](frontend/ppc.md#the-signal-processing-extension)) | 4,000 cases a build in Book E, VLE and two little-endian builds, every one of the 173 instructions, against a model in the pages' RTL, on both backends; `check.py`'s full Book E sweep, 2,520,850 encodings, agreeing with binutils; the gate, alignment, a refused doubleword and a reserved field in `test_ppc.c`; gdb's `$ev3` through the SPE feature (`gdb-check.sh`); `fuzz-ppc-jit` two minutes with the halves and ACC compared, 35,570 inputs, no divergence; 46 mutants found, three only after the relations they needed went in (2026-11-29). EFPU2's vector half (`evfs*`): 12,700 vectors against `efpu.py`'s exact model, every one of the 45, and the 45 in translated blocks through `spe.py` (200 mnemonics a build); 18 mutants found. No e200 runs SPE for this project, and no second model exists | host, x86-64 |
| E-Trace instruction trace through the Trace Control Interface: an encoder and a RAM sink at `0x0D00_0000`, the reference algorithm fed by the interpreter, the JIT standing aside while tracing ([trace.md](trace.md#stage-1-what-it-does-and-how-it-was-checked)) | `tests/trace/etrace_check.py` against the specification's reference flow (`scripts/fetch-etrace-ref.sh`, BSD-2): the same 243 packets from the same rows, the reference decoder recovering all 3,597 retired addresses, every packet kind, the rows a window of the interpreter's own trace -- interpreted and under the JIT; 14 mutants, 12 caught, 2 conventions; host ctest 146/146; the F746's trace byte for byte the host's on both backends; RV32 CoreMark on the F746 +0.24% JIT, +0.35% interpreted (2026-11-30) | host, Nucleo-F746ZG |
| E-Trace stage 2: translated code reporting its transfers, the encoder walking the image to each report ([trace.md](trace.md#stage-2-translated-code-reporting)) | `etrace_check.py --jit` over two sessions, one started by a store in a translated loop and one by an AMO: the reference encoder's packets (303 and 28), the reference decoder recovering every retired address, the rows a window of the interpreter's own trace, and stage 2's rows, sink and retired count equal to stage 1's and the interpreter's -- session 1's 9,785 rows 9,439 walked from 3,218 reports, walks ended by an exception, two interrupts and a stop, none lost; 22 mutants, 22 caught; host ctest 147/147; the F746's sink the host's byte for byte on both backends, 53,925 retired, 103 translations; traced `etrace-long` on the F746 362.37 host cycles an instruction under the JIT, 444.91 interpreted; untraced RV32 CoreMark on the F746 against 1ed5be1 8.41/8.41 and 8.42/8.41 JIT, 97.02/97.04 and 97.03/97.04 interpreted (2026-12-04) | host, Nucleo-F746ZG |
| E-Trace's encoder made cheap: one test for a quiet row (the classes of three rows in a word), a ring written in place, packets a word at a time, the work in hot functions behind cold entry points ([trace.md](trace.md#what-the-encoder-costs)) | the five checks on both backends, packets byte for byte the reference's; the new packing against the bit-by-bit code on 4,000,000 random packets of every length 1-127 bits; 19 mutants, 16 caught and 3 that cannot change a packet (one, a dead clear, removed); host ctest 148/148; traced `etrace-long` against 1fa545d by callgrind -35.0% JIT, -23.8% interpreted, on the F746 362.37 to 221.34 host cycles an instruction under the JIT and 444.91 to 304.66 interpreted, sinks the host's; untraced RV32 CoreMark on the F746 8.41/8.41 and 8.41/8.41 JIT, 97.04/97.03 twice interpreted, ITCM 16,328 bytes as before (2026-12-04) | host, Nucleo-F746ZG |
| E-Trace's Standard Support Packet (chapter 13), `-DRV32_ETRACE_STD_SUPPORT=ON`, and `trTeImpl` protocol 0.1 ([trace.md](trace.md#the-standard-support-packet)) | `etrace_check.py --std-support` (ctest `etrace-reference-std`): every field read from chapter 13's table and the bytes its compression, then translated to chapter 7's form for the reference encoder and decoder, the five checks on both backends; `trTeImpl` 0.1 with the option, 0.0 without; 8 mutants, 8 caught; a firmware built with the option writes the host's sink on the F746. No reference reads the packet itself, and which `trTeImpl` value means 2.1 the specification does not say (2026-12-04) | host, Nucleo-F746ZG |
| Sdtrig's trace actions -- `mcontrol` action 2, 3, 4 with `trTeInstTrigEnable` (TCI 6.2.1, RHTI 2.2.4) -- and a session's end as E-Trace 7.5.1 has it ([trace.md](trace.md#sdtrigs-trace-actions)) | `probes/sdtrig-action.S` against Spike (actions kept: 0 2 3 4, 1 and 5-15 read 0); `etrace_check.py` on both backends over six sessions triggers start and stop, the reference encoder (`etrace_ref.py`: its notify flag fed, its end corrected) writing the same packets and the reference decoder recovering every retired address, each session's first and last decoded address and its notifications the guest's, two refused triggers and a held stop starting nothing; 12 mutants, 12 caught; host ctest 154/154 (all four frontends), riscv-tests 77/77 and arch-test 544/544 on both backends, 557/557 misaligned; fuzz-rv32 180 s; the F746's sink the host's on both backends; untraced RV32 CoreMark on the F746 against 2f95a05 8.43/8.42 JIT (+0.24%, +0.12%), 96.90 twice interpreted (-0.13%) (2026-12-04) | host, Nucleo-F746ZG |
| Thumb-2's `.wv` narrowing to halfwords -- `vnsrl`, `vnsra`, `vnclip`, `vnclipu.wv` ([backend/thumb2.md](backend/thumb2.md#the-halfword-shifts-and-the-unsigned-clip)) | on the F746 `vecops` prints the host's 36 checksums, and with the second element's count from the low halfword 9 differ, with the first's unmasked 9; the corpus's narrowing inputs replay clean. No fuzz input: x86-64 declines the forms, so fuzz-ir never draws them (2026-12-04) | Nucleo-F746ZG |
| Thumb-2's vector shifts by a scalar at 16 bits and the unsigned clip to halfwords (`vnclipu`) ([backend/thumb2.md](backend/thumb2.md#the-halfword-shifts-and-the-unsigned-clip)) | `t2-check-encodings` 134 (USAT); on the F746 `vecops` prints the host's 36 checksums, and with the arithmetic shift's low halfword made logical 13 differ, with the unsigned clip's top-bit halving gone 9; the 159 corpus inputs that build one replay clean, and the whole corpus, 20,051 inputs in five slices, with none differing (2026-12-04) | Nucleo-F746ZG |
| E-Trace's walk inlined again on the M7 (`WALK_ONE`), and the notify bit out of `push` ([trace.md](trace.md#what-the-encoder-costs)) | traced `etrace-long` on the F746 bisected to 01d9402, 221.40 to 241.91 host cycles an instruction under the JIT; after, on 7be6f50's guest, 221.35 under the JIT, and interpreted 313.12/304.72 at the default layout, 301.50/305.02 and 300.74/305.45 with `.text` moved 512 and 1,588 bytes; by callgrind against 7be6f50 -1.48% under the JIT, +0.44% interpreted, untraced CoreMark +0.00% both ways; the five reference checks on both backends, two mutants of the notify path caught by them; the F746's sink the host's on both backends; host ctest 154/154 (2026-12-05) | host, Nucleo-F746ZG |
| The vector shifts at every width, by a scalar or a vector, on both backends ([backend/thumb2.md](backend/thumb2.md#the-shifts-at-every-width), [x86_64.md](backend/x86_64.md#the-guests-vector-registers-sse2-and-sse41)) | `t2-check-encodings` 139 (SBFX, PKHTB); x86-64's `pinsr` bytes GNU as's; `test_lower_vop` at SSE2 and SSE4.1, two unit mutants caught; vecops' checksum under five x86-64 mutants changed; on the F746 `vecops` prints the host's 36 checksums, and each of eight mutants changes its width's 12; fuzz-ir 593,829 runs and rv32-vec 8,389 clean; the 207 corpus inputs that build one replay on the F746 with none differing (157 compared), and two mutants run through that replay found in 38 and 5 of them; vector host ctest 175/175 (2026-12-05) | host, Nucleo-F746ZG |
| RV32's CSR write and `rv_trig_fetch` out of the interpreter's loop (`EMU_NOINLINE`), the default F746 firmware linking again, and its loop cap's check back in ITCM ([jit/README.md](jit/README.md)) | the default (network) F746 firmware 440 bytes past ITCM from 01d9402 to a74bfa5, linked at e824ad5; now 13,336 bytes with the check in, booting to PPP on the F746; `build-matrix.sh` f746, f446 and n6 rows all built; RV32 CoreMark on the F746 against a74bfa5 8.42 to 8.41 under the JIT and 96.90 to 96.69 interpreted, at both layouts, retired and CRC the same; by callgrind -0.20% to +0.34% across five rows; riscv-tests 77/77 and arch-test 544/544 on both backends, 557/557 misaligned; host ctest 154/154 (2026-12-05) | host, Nucleo-F746ZG |
| The bus's region table on the N6 two short since 1ed5be1, every RV32 guest stopped at "could not bring the cores up"; each board's share asserted at compile time (`BOARD_REGIONS_FIT`) and each frontend held to its own in a host test (`test_devices_fit_their_share`) ([lessons.md](lessons.md)) | etrace-long traced under the JIT on the N6 writes the host's sink byte for byte, and RV32 CoreMark x120 its CRCs (crcfinal 0xd340, the F746's); the old share of 16 stops the N6 build at the assertion; mutants cutting RV32's share to 5 and PowerPC's to 3 fail the test, naming the frontend and its count, in the default host build, where a check against the build's largest share had passed the first; the eighteen firmware rows of `build-matrix.sh` f746, f446 and n6 build, the assertion holding in each (2026-12-06) | host, STM32N6 Nucleo |
| E-Trace's walk and its entry points in ITCM, after the rest of it (`EMU_HOT_TEXT_LATE`, `EMU_IN_HOT_TEXT_LATE`) ([trace.md](trace.md#what-the-encoder-costs)) | traced etrace-long on the F746 218.98 to 205.31 host cycles an instruction under the JIT and 309.04 to 292.60 interpreted, faster at `.text` +512 and ITCM +32 too; the walk alone 211.06 and 311.02; untraced RV32 CoreMark within 0.02% at two layouts, retired and CRC the same; on the N6 traced +0.31% under the JIT and -3.8% interpreted, CoreMark -0.17% and -1.29%; all sixteen sinks the host's, twelve on the F746 and four on the N6; the host runner's `.text` the same byte for byte; the N6's explicit `.itcm.late` line moves no symbol; the default F746 firmware's ITCM 15,008 bytes (2026-12-06) | host, Nucleo-F746ZG, STM32N6 Nucleo |
| x86-64's `.wv` narrowing -- `vnsrl`, `vnsra`, `vnclip`, `vnclipu.wv` to bytes and halfwords -- a lane at a time (`vop_narrow_shift_elems`), and fuzz-ir's narrowing draw given small values and counts ([backend/x86_64.md](backend/x86_64.md), [fuzzing.md](fuzzing.md)) | `test_lower_vop` holds every form under every rounding mode; ten mutants each fail it; vector host ctest 175/175, host ctest 154/154, the unit tests clean at SSE2; fuzz-ir 626,708 inputs and then 615,878 with the new draw, rv32-vec 24,926, clean; fuzz-ir finds a lane's counts from the wrong element in 6 s and the rne term dropped in 85 s, and the `.wx` form's rne mutant in 63 s, not found in 120 s with the old draw; on the F746 the 161 corpus inputs building Thumb-2's halfword `.wv` replay clean (139 compared), two mutants of that lowering differ in 60 and 61 of them, and the whole corpus, 24,237 inputs, 21,037 compared, replays clean (2026-12-06) | host, x86-64; Nucleo-F746ZG |
| fuzz-ir's blocks not lowered split by the lowering's account (`emu_ir_refused`), and its generator kept to what each backend lowers: Zbs's IR operations not drawn on the board, the memory bit operations only on a target with flags ([fuzzing.md](fuzzing.md)) | the board's replay 21,037 of 24,237 compared before, 25,044 of 25,294 after, none different, 0 unkept, the rest 21 past the code buffer and 185 past the 64 exits; the host's 23,520 of 24,238 before, 24,154 after, 84 past the exits; fuzz-ir 629,322 inputs clean; host ctest 154/154; the F746 and N6 RV32 firmware build (2026-12-06) | host, x86-64; Nucleo-F746ZG |
| Thumb-2's widening multiply-adds from bytes and narrowing shifts and clips to bytes (`lower_vop_wide8`, `lower_vop_narrow8`), Helium's byte clips reached on the N6 for the first time, and the constant pool checked between a vector operation's words (`pool_check_reach`) ([backend/thumb2.md](backend/thumb2.md#from-bytes-and-to-bytes)) | `t2-check-encodings` 163 (LDRH/LDRSH, STRB, SSAT #8, TST with a modified immediate, `ITT NE`); `vecops` prints the host's 36 checksums on the F746 and the N6, `vecmask` its `d7dad312` on both; nine F746 mutants each change exactly the 8 e8 lines at m1 and m2, and on the N6 `SSAT #9` all 8 and Helium's byte clip one low the 4 under rnu and rdn; the corpus replay on the F746, 25,294 inputs, none different (25,153 compared, 74 past a table, 23 past the code buffer), two mutants found in 202 and 6; vecbench `blend` (`-DVECBENCH_ONLY=0x100`) 664.18 to 57.28 host cycles an instruction on the F746 and 308.17 to 31.14 on the N6, the host's checksum; the default vecbench byte-identical translated code, the F746 15.30 to 15.24, the N6 0.6-0.75% slower at three pads (layout, not chased); vecops' declined blocks 163 to 64 on the F746 and 54 to 36 on the N6 from the pool check alone; host ctest 154/154, the vector build's 167/167; every F746, F446 and N6 matrix row built, ITCM unchanged (2026-12-06) | host, Nucleo-F746ZG, NUCLEO-N657X0-Q |
| The vector compares into a mask (`EMU_IR_VCMP`) on both backends, and on the N6 Helium's masked single-width operations and `vmerge` (`VPSEL`) and its compares ([backend/thumb2.md](backend/thumb2.md#the-compares-into-a-mask), [helium](backend/thumb2.md#helium-mve-on-the-n6)) | `test_lower_vcmp`, all 96 forms on x86-64, six unit mutants caught, and the complement inverted fails `vec-int.S` under the JIT; `t2-check-encodings` 185 and 91 of MVE; fuzz-ir 608,424 runs and rv32-vec 27,864, none different; `tests/guest/veccmp.c` (new) the host's `fff8acae` interpreted, translated on the host, on the F746 and on the N6; eight F746 mutants each change exactly their lines, five of Helium's compares and three of its masked operations (each all 36 `vecops` lines) on the N6; `vecops` and `vecmask` the host's on the N6; the corpus replay on the F746, 26,195 inputs, none different (26,048 compared, 80 past a table, 23 past the code buffer), its 389 compares replayed under two mutants 50 and 46 different; vecbench `absdiff` (`-DVECBENCH_ONLY=0x200`, new) 163.71 to 44.70 host cycles an instruction on the F746, and 235.18 to 54.60 to 35.07 to 26.78 on the N6 (the DSP compares, masked Helium, Helium's compares), the host's checksum; the default vecbench the same translated code, the F746 15.24 to 15.25, the N6 14.85 to 14.75; the F746's vecbench at 16 KB and 8 KB of buffer 39.41 and 685.14 against 15.25; host ctest 154/154, the vector build's 168/168; every F746, F446 and N6 matrix row built, the default F746 firmware's ITCM 15,008 bytes, the N6's vector row's ROM 94% (2026-12-12) | host, Nucleo-F746ZG, NUCLEO-N657X0-Q |
| The IR's DSP operations -- `SMUL16`, `QADD`, `QSUB` -- on both backends, and the SPE's halfword lanes built from them ([frontend/ppc.md](frontend/ppc.md#the-halfword-lanes-as-dsp-operations)) | `test_lower_dsp_ops` (edges of each saturation, the four halfword pairings; 2 x86-64 mutants caught), `test_every_op_is_named`; `t2-check-encodings` 132 against the assembler; fuzz-ir 508,256 inputs against the reference with its nine regressions building the same blocks; 4,230 corpus inputs with one replayed through Thumb-2 on the F746, none differing, and 2 Thumb-2 mutants found (143 and 104 inputs); 3 frontend mutants caught by spedsp, spebench and the model; fuzz-ppc-jit 180 s; ctest 154/154; on the F746 under the JIT spebench 21.11 to 20.44, spedsp 19.09 to 18.71, every check passing; PowerPC CoreMark under the JIT 9.66 to 9.63, interpreted unchanged, RV32's 8.42 (2026-12-04) | host, Nucleo-F746ZG |
| The SPE under the JIT: decoded at translation (`ppc_ir_spe`), then IR where MSR[SPE] is on (`PPC_CTX_SPE`) -- the lane operations, the forty halfword multiplies, the integer word multiplies, the doubleword accesses with the MMU off, the rest through the slow path's `spe_whole` ([frontend/ppc.md](frontend/ppc.md#the-spe-under-the-jit)) | spebench's 1,717 checks (C from the pages, lazy SPE-unavailable, alignment at 4, 2 and 1) on both backends, on the host and the F746; `spe.py` 4,000 cases in four modes; `guest-ppc-spebench-inline`; 40 mutants, 37 caught, the three missed equivalent; `fuzz-ppc-jit` clean, and a find older than this (`lmvsprw-sets-so-in-an-so-clear-block`, fixed); host ctest 143/143; spebench on the F746 496.19 to 19.13 host cycles an instruction; PowerPC CoreMark JIT +0.21-0.31%, interpreted +0.04-0.08%, RV32 0, retired counts and CRCs the same (2026-11-29) | host, Nucleo-F746ZG |
| The rest of the SPE under the JIT: every load and store but under a TLB, the accumulates, the word multiplies' low, high and 64-bit fractional forms, the guarded MACs, the divides, `brinc` ([frontend/ppc.md](frontend/ppc.md#the-rest-of-the-spe)) | `spe.py` on nine seeds in both encodings and one through a little-endian page, 60,000 cases, 0 wrong against the model and between backends, and `ppc-spe-model-alu` (the arithmetic alone); spedsp, 969 checks against C from SPEPEM -- a second document, which disagrees with the core's manual in three places, written down -- on both backends; 33 mutants, all caught (31 by `spe.py`, one by spedsp and the arithmetic run, one by spebench); `fuzz-ppc-jit` five minutes, 72,116 inputs, no divergence; host ctest 152/152; on the F746 spedsp under the JIT 90.25 to 19.09 host cycles an instruction, spebench 21.15 to 21.11, PowerPC CoreMark JIT 9.69/9.66 and 9.68/9.66, interpreted unchanged (2026-12-04) | host, Nucleo-F746ZG |
| The SPE's cost on the F746, and ITCM's order (2026-11-29; [frontend/ppc.md](frontend/ppc.md#the-signal-processing-extension)) | PowerPC CoreMark interpreted 2.8-3.0% slower at 57768b2, running no SPE; back to +0.3% after three placements, the last the interpreters' helpers first in ITCM, A/B'd on all eight rows at two layouts: PowerPC -1.55% interpreted and -0.2-0.3% under the JIT, RV32 unmoved, ARMv7-M's JIT -0.2-0.3%, G4MH's +0.17%, every retired count and CRC equal; every F746 configuration links | F746 |
| G4MH FPU rules and the FXU, unit tests ([frontend/g4mh.md](frontend/g4mh.md#the-fxu)) | `test_fp_rules` (39 cases from the U2B's FP tables), `test_fxu_instructions` (all 59, CC-RH's encodings with results worked out by hand), `test_fxu_loads_stores` (19), the flags per way and FXE, UCPOP on a PE without the FXU, every one on both backends with the JIT asserted to have translated it; 66 mutants by `scripts/unit-mutants.py`, 65 failed by them and one equivalent, removed (2026-11-06) | host |
| G4MH instruction coverage, CU0 and CU1 set first | 310 of 310 CC-RH encodings executed, the FXU's 59 included; the same script against ac8d44f, 249 -- the declined CVTF.HS and CVTF.SH, which UCPOP hid from the old count, among the 61 (2026-11-06) | host |
| `fuzz-armv7m-mpu` and `fuzz-armv7m-jit`, ten minutes each, after imprecise stores | 280,671 inputs, 3.35M instructions against the reference, 620,638 stores' BusFaults taken after them on both backends, BFAR asserted for every precise one; 196,590 inputs compared between the interpreter and the JIT, 35.7M retired; no divergence once the interpreter fallback stopped its block too; 4 mutants found (2026-10-30) | host, x86-64, ASan and UBSan |
| BusFaults into nothing (`sys.c` `bus-*`) | a load's precise, BFAR the first byte outside whichever byte it started at, as the emulator had it; a store's **imprecise** -- IMPRECISERR, no BFAR, taken after the instruction after it -- which the emulator now models; 82 of 82 system tests, interpreted and `--rerun --emu-args=--jit` (2026-10-30) | Nucleo-F746ZG |
| stacking and unstacking faults (`sys.c` `stk-*`, `unstk-*`), and a store's bus error that cannot be taken yet (`bus-str-basepri`, `-in-handler`, `-faultmask`, `-disabled`) | a frame into nothing is imprecise and the exception entered; a refused frame is MSTKERR, checked with the interrupted code's privilege, its MemManage ranked against the original; a failed pop tail-chains with the frame left in place, read with the returning code's privilege. Three of these the emulator had wrong and now models; 100 of 100 system tests, interpreted and `--rerun --emu-args=--jit` (2026-10-31) | Nucleo-F746ZG |
| the lazy FP save where it fails (`sys.c` `lazy-*`), tail-chaining, FPCCR's writable bits (`fpccr-writable`), and a fault pending while disabled (`fault-pend-disabled`) | the save checked with the reservation's privilege and stopped at the first refused word, MLSPERR; the exception MMRDY's, taken at the FP instruction or pended, and LSPACT kept only if a MemManage could be taken now; a bus error a store's, imprecise; a pending exception at a return tail-chained; FPCCR's status bits writable; a disabled fault waits. Five of these the emulator had wrong and now models; 114 of 114 system tests, interpreted and `--rerun --emu-args=--jit`; `test_lazy_board_answers` holds them, 19 mutants (`tests/mutants/armv7m-lazy.py`) all found; then `fuzz-armv7m-jit` (95,703 inputs) and `fuzz-armv7m-mpu` (152,427), five minutes each, no divergence (2026-11-06) | Nucleo-F746ZG |
| the user button as the NMI pin (`-DEMU_NMI_BUTTON=ON`), pressed through the probe by `scripts/check-nmi-button.sh`: into ARMv7-M CoreMark running, and into G4MH's `guest.bin` parked in HALT | the NMI taken from a running guest (ipsr 2, no result), and a parked one waited for and woken (FENMI, cause E0H) -- which G4MH did not do: a pending FENMI left the core "not wakeable" (`test_fenmi_wakes_halt`, a mutant found). With the idle rule removed, the run ends before the press (2026-11-07) | Nucleo-F746ZG |
| the lazy save's lockup (`sys.c`'s last test, after `DIFF-END`), read through the probe from the locked-up core, and five other lockups and its HFRDY-set sibling (`run.py --define SYS_LOCKUP_*`) | the refused save at -2 with HFRDY clear locks up with FORCED and IACCVIOL beside MLSPERR, LSPACT cleared; IACCVIOL in no other lockup asked; with HFRDY set, a HardFault pends instead. The emulator had FORCED and IACCVIOL wrong; 115 of 115 in each of six runs, interpreted and under the JIT, 23 mutants found (2026-11-07) | Nucleo-F746ZG |
| G4MH under the JIT: CC-RH's LOOP, ZXB/SXB/ZXH/SXH, MULH, MULHI, SUBR and the 48-bit jumps lowered, and the peripheral window ([frontend/g4mh.md](frontend/g4mh.md#the-peripheral-window)) | `test_jit_cc_rh_loops_and_extensions` on both backends, CC-RH's encodings, the retired count compared; 19 mutants (`tests/mutants/g4mh-jit-ccrh.py`) all found; fuzz-g4mh-jit 5 minutes twice, no divergence, two mutants found by it; on the F746 CoreMark valid at the same CRC and retired count, the three-PE SMP guest's line, and `mmiobench`'s 64 hardware checks before and after the window arms (2026-11-07) | host, Nucleo-F746ZG |
| G4MH under the JIT: BN/BP/BV/BNV (the IR's MI, PL, VS, VC), JARL [reg1], DI/EI; and an interrupt's entry no longer counted as retired for ARMv7-M and G4MH | `test_jit_sign_overflow_jarl_ei` on both backends, 14 mutants (`tests/mutants/g4mh-jit-branches.py`) all found; CoreMark on the F746 at the same CRC, 215 instructions interpreted under the JIT; ARMv7-M CoreMark retires 11,144,363 under both backends, host and board; the three-PE SMP guest's line (2026-11-07) | host, Nucleo-F746ZG |
| The JIT's charge to the budget: an exception taken partway through a block, and ARMv7-M's imprecise store ([jit/README.md](jit/README.md#chaining-compaction-and-committed-code)); G4MH's mmiobench asking its refused stores ([frontend/g4mh.md](frontend/g4mh.md#the-peripheral-window)) | `test_block_charged_its_helpers` (the dispatcher, with a real x86-64 block), `test_refused_store_stepped_over` and `test_refused_store_fault_loop` (G4MH, both backends), `same-on-both-backends.py` on four guests that resume from a fault (`guest-stepover-both`, `guest-ppc-stepover-both`, `guest-armv7m-stepover-both`, `guest-g4mh-mmiobench-both`); seven mutants -- each frontend's counter, both of ARMv7-M's paths, the dispatcher's sum, G4MH's bind -- each fails its test; every fuzz target 60 s, clean; on the F746 the step-over guests retire 1,277 (ARMv7-M) and 878 (RV32) on both backends, and G4MH's mmiobench passes 336 checks on both (2026-11-08) | host, Nucleo-F746ZG |
| ARMv7-M's mmiobench, its refused stores asked as the M7 answers them: one imprecise BusFault, IMPRECISERR without BFARVALID ([frontend/armv7m.md](frontend/armv7m.md#the-peripheral-window)) | 160 checks, 0 failures, both backends on the F746; at 187bce6 the same guest failed 96, on both, since 2215c8e made stores imprecise (2026-11-08) | Nucleo-F746ZG |
| ARMv7-M guests in the M7's own map: the image at `0x0800_0000`, a 16 KiB ITCM at zero, RAM from the DTCM's `0x2000_0000` (`emu_cpu_ops_t::guest_map`, [memory.md](memory.md#armv7-m)) | `guest-armv7m-tcm-both` (code run from the ITCM, rewritten and run again, the DTCM's edges), its mutant with no ITCM failing it; every host test (121), gdb-check's ARMv7-M sessions breaking at `0x0800_0130`; fuzz-armv7m-jit moved with it, its nine regressions doing what they did (one rebased); on the F746 `alu`, `itblock`, `nvic`, `t2exec`, `hello`, `tcm` and `mmiobench` under the JIT each print their pass line, CoreMark interpreted validates at 11,144,363 retired (2026-11-08) | host, Nucleo-F746ZG |
| ARMv7-M's self-modifying code, held exactly: a store into translated code stops the block that made it and reruns the store from its encoding before the store (`smc_stop`) | fuzz-armv7m-jit with the program in writable RAM (`CFG_SMC`, half of all inputs): two defects, each kept as a regression; ten minutes twice after the fixes, clean (111,671 inputs, 99,914 compared) | host |
| The telnet console's byte stream against RFC 854 (`fuzz-telnet`) | IAC IAC as data, found writing the reference and by the first run; four mutants each found in seconds; two minutes clean, 364,877 runs | host |
| ARMv7-M's floor: a block that faults on its first instruction charged nothing (`emu_jit_ops_t::fault_not_charged`) | `guest-armv7m-faulthead-both`, 785 on both backends where it was 785 against 806, and a fault that cannot be taken ending the run in lockup; its mutant failing it; fuzz-armv7m-jit six minutes, 115,707 inputs, nothing spinning | host |
| the NMI pin from outside (`--nmi-at`, `emu_cpu_ops_t::set_nmi`) | G4MH takes FENMI (cause E0H at slot E0H), ARMv7-M its NMI (IPSR 2), both backends; RV32 says it has no pin; three mutants -- G4MH's hook removed, ARMv7-M's emptied, the slice clamp gone -- fail 2, 2 and 4 of the 5 tests (2026-11-07) | host |
| the JIT's code buffer first in the F746's DTCM, the hash tables pinned ([performance.md](performance.md#the-jit-buffer-in-dtcm)) | `isatest` passes; CoreMark x650 at `EMU_JIT_CODE_BYTES=32768` validates (`crcfinal 0x25e3`, 1,335 compactions, 43.3 s by the host); CoreMark under the JIT on all four frontends and Dhrystone at two `.bss` layouts, the retired counts and CRCs unchanged; every F746 configuration links under the DTCM assertion (2026-11-06) | Nucleo-F746ZG, Thumb-2 |
| unaligned accesses across an MPU region's end (`sys.c` `mpu-ua-*`) | MemManage at the first refused byte, a store's bytes before it written -- the emulator agrees, interpreted and under the JIT; 70 of 70 system tests (2026-10-30) | Nucleo-F746ZG |
| ARMv7-M, sp and pc as operands ([frontend/armv7m.md](frontend/armv7m.md#what-the-board-corrected)) | 1,935 register variants and 69 named encodings asked: every one the board refuses, both decoders now refuse; what still differs is a value derived from sp or a code address, which the two images place differently. 36 answers held by `test_sp_pc_board_answers` | Nucleo-F746ZG |
| ARMv7-M's two decoders, `ARMV7M_UNDEF_FULL=1` | all 402,712,576 encodings agree, 215,972,741 of them UNDEFINED | host |
| after the sp/pc rules and the fuzzers' fixes (2026-10-26) | ARMv7-M `alu`, `t2exec`, `crypto` and CoreMark (`crcfinal 0x65c5`, 11,145,477 retired, the host's count) under the JIT and `alu` interpreted; PowerPC `sys` 184 checks and `intc` 49, no failures, and CoreMark valid at 12,170,464 retired, the host's count | Nucleo-F746ZG, Thumb-2 |
| `probes/instret.S` | a trapping instruction does not retire: Sail and Spike agree on minstret; mcycle follows Spike's answer, Sail's is permitted | host, against Sail and Spike |
| CoreMark x650 at a 32 KB cache, after the chaining fix | "Correct operation validated", `crcfinal 0x25e3`, 8,485 compactions; 78.56 s by the host, 79 by the firmware | Nucleo-F746ZG |
| `isatest` with the Thumb-2 chaining fix reverted | fails `fs-dirty-flw-chained` (got 2, want 3) and nothing else -- the board had the defect | Nucleo-F746ZG |
| The dispatcher links only after a return through an unlinked exit (`EMU_JIT_RET_UNLINKED`), searching the chain for it; every translator stops before a known entry ([jit/README.md](jit/README.md#chaining-compaction-and-committed-code), [backend/thumb2.md](backend/thumb2.md#what-a-block-shares-with-the-blocks-already-there)) | `test_chain_links_a_later_exit`, `test_chain_no_link_across_an_interrupt` (its two guards each pass alone, fail together), mutants of the flag and of the unlink target found; 121 host tests; arch-test 510/510 and riscv-tests 77/77 under `--jit`; fuzz-ir, fuzz-rv32/armv7m/g4mh/ppc-jit and fuzz-rv32-vm two minutes each, clean; on the F746 CoreMark under the JIT 3.6-8.0% faster on all four at two offsets, the retired count and CRC the same; at 32 KB RV32 CoreMark x650 valid (`crcfinal 0x25e3`, 33.70 s by the host's clock, past the counter's wrap) and G4MH's 8.9% faster, RV32 Whetstone 2.08 s against 3.80 (2026-11-08) | host, Nucleo-F746ZG |
| DBGMCU_CR.DBG_SLEEP in every F746 build (`scripts/check-wfi-attach.sh`, `-DEMU_WFI_CHECK=ON`) | from inside the parked firmware, the register cleared at boot: 53,999,852 cycles in 250 ms of WFI and 250 wake-ups; the probe then reads S_SLEEP, CYCCNT at 216 MHz by the host's clock; with the firmware's line removed 43,558 cycles and no probe access, twice of two (2026-11-08) | Nucleo-F746ZG |
| fuzz-armv7m-jit's corpus on the M7 ([fuzzing.md](fuzzing.md#the-corpus-on-the-board)) | 4,000 of its 12,322 encodings, the board resumed once past the case it did not survive: 3,998 the same, two differing -- both the shifted `ADD.W sp, sp, Rm` the M7 executes; asked on purpose after, every sp writer drops bits [1:0] on the board and kept them here (2026-11-08) | Nucleo-F746ZG |
| sp as the M7 writes it: ADD/SUB sp, sp, Rm with any shift, bits [1:0] dropped at every writer ([frontend/armv7m.md](frontend/armv7m.md#what-the-board-corrected)) | `test_sp_write_board_answers` (14 sequences) and 9 new `test_sp_pc_board_answers` rows; `guest-armv7m-spwrite-both`; five mutants, each found; both decoders equal over all 402,712,576 encodings (215,965,802 UNDEFINED); 122 host tests; fuzz-armv7m-jit 2 and 3 minutes and fuzz-armv7m-mpu 2, clean; the corpus and all 31 probes replayed (`run.py --rerun`) agree; on the F746 `spwrite` passes on both backends and `alu`, `itblock`, `nvic`, `t2exec`, `tcm` and `mmiobench` under the JIT; CoreMark under the JIT unchanged, interpreted +0.94% and +1.01% (2026-11-08) | host, Nucleo-F746ZG |
| RV32 scalar cryptography, Zkn and Zks ([frontend/rv32.md](frontend/rv32.md#scalar-cryptography-zkn-and-zks)) | the architecture suite 544/544, its 34 new tests among them, interpreted and under the JIT, and 37/37 Zbc and K tests with the native lowering turned off (`EMU_HOST_CRYPTO=0`); `probe-kcrypto` and `-jit`, every S-box entry against Sail and Spike, three mutants found; `isatest` +8 checks on both backends; riscv-tests 77/77 under the JIT; fuzz-ir and fuzz-rv32-jit two minutes each, clean, and a `clmulr` mutant found by fuzz-ir at input #243 (2026-11-11). `clmul`, `clmulh` and `clmulr` reach `EMU_IR_CLMUL` under the JIT: Zbc and Zbkc 5/5 with and without the native lowering, and a mutant of its `clmulr` shift fails `Zbc-clmulr-00` alone; fuzz-rv32-jit three minutes, clean; 123 host tests. On the F746 `isatest` passes, CoreMark x650 at 32 KB is valid (`crcfinal 0x25e3`, 34.46 s, the ratio and the host's clock agreeing) and CoreMark under the JIT is 0.98% faster than before the round at two offsets, the retired count and CRC the same -- once Thumb-2 stopped promising CLMUL (below); on the N6, whose ROM and RAM split moved to 216K/295K for it, `isatest` passes with the same 108,593 retired; all 36 configurations of the matrix (2026-11-14) | host, x86-64 with AES-NI, Nucleo-F746ZG, Nucleo-N657X0-Q |
| A lowering's refusal of what `emu_ir_can_lower` promised is counted and printed as `unkept` (`emu_ir_note_refused`; [jit/README.md](jit/README.md)) | `test_unkept_counted`; on the F746 a mutant with Thumb-2's CLMUL case removed printed `unkept 55 refused after emu_ir_can_lower promised them (first op 38 aux 0)` -- 38 is CLMUL -- beside 910,195 instructions interpreted where the fix leaves 1, and `board-ab.sh` marks such a side `UNKEPT` (2026-11-14) | host, Nucleo-F746ZG |
| `EMU_IR_AESSB` and `EMU_IR_CLMUL` on x86-64 (AES-NI, PCLMULQDQ) | `test_lower_crypto_ops`: every byte both ways and 72 operand pairs, against references computed in the test; two mutants found (255 and 68 checks) (2026-11-11) | host |
| the N6's WFI without DBG_SLEEP ([stm32n6/README.md](stm32n6/README.md#wfi-keeps-its-clocks-here)) | `check-wfi-attach.sh TREE stm32n6`: 150,000,030 cycles in 250 ms of WFI with the bit set, 150,000,001 never written; probe-rs reads DHCSR S_SLEEP from the parked core (2026-11-11) | Nucleo-N657X0-Q |
| ARMv7-M's interpreter: six helpers in ITCM, compares off the sp/pc path ([frontend/armv7m.md](frontend/armv7m.md#what-the-board-corrected)) | interpreted CoreMark 2.6-4.7% faster at four .text offsets, under the JIT 0.24% faster, outputs and retired counts the same; all host tests and both ARMv7-M decoders equal over every encoding (2026-11-11). The round's final tree against its base: interpreted ARMv7-M CoreMark 1.90% and 3.68% faster at offsets 0 and 64, PowerPC CoreMark under the JIT unchanged (19.88, 19.89), G4MH's +0.18% and +0.27%, every row's retired count, CRC and validation the same (2026-11-14) | Nucleo-F746ZG, host |
| PowerPC efsmul's common case first in its helper ([frontend/ppc.md](frontend/ppc.md#what-uses-it-and-what-it-costs)) | fuzz-ppc-jit holds it against the interpreter's general path: `efsmul-edges.S` (22 products at the fast case's edges) and a third configuration word with FINXE; six mutants -- the tie rule, the low word's sticky bits, the exponent bound, FINXE, FRMC, FG as FX -- each found, five by the seed within 13 s; fuzz-ppc-jit three minutes clean; 123 host tests, the PowerPC ones 44/44. On the F746 against c866eca Whetstone under the JIT 15.1% faster at two offsets, the wall clock agreeing (2.25 s to 1.92), interpreted Whetstone and CoreMark under the JIT unchanged, retired counts the same (2026-11-14) | host, Nucleo-F746ZG |
| PowerPC efsadd and efssub's common case first in their helper ([frontend/ppc.md](frontend/ppc.md#what-uses-it-and-what-it-costs)) | `efsadd-edges.S` (31 cases) against the interpreter's general path; eight mutants, six found by the seed within 6 s, the exponent bound once a tie at 254 into overflow was added, one equivalent by arithmetic; fuzz-ppc-jit three minutes clean; 125 host tests. On the F746 against a7e50fd Whetstone under the JIT 21.5% faster at two offsets, the wall clock agreeing (1.92 s to 1.50), interpreted Whetstone and CoreMark under the JIT unchanged, retired counts the same (2026-11-14) | host, Nucleo-F746ZG |
| The same arithmetic in the block, under a predicated helper (`wip/ppc-efsmul-in-block`), **discarded** | correct by the same seed and mutants, fuzz-ir finding a helper lowering that ignored its predicate in 23 s; on the F746 Whetstone under the JIT 19% slower, block entries +38% (2026-11-14) | host, Nucleo-F746ZG |
| Zkr: `seed` and mseccfg, the bits the platform's ([frontend/rv32.md](frontend/rv32.md#zkr-the-entropy-source)) | `probe-zkr`, 18 cases, equal on the emulator, Sail and Spike, four mutants each failing it on its case; `test_seed` (the four answers and no source, a refused access not polling, mseccfg's mask); `isatest` `test_zkr` on the host's RDSEED, on getrandom (`EMU_HOST_RDSEED=0`), under the JIT, and on the F746 (both backends) and the N6, each RNG through the HAL; fuzz-rv32-jit two minutes clean, its `seed-csr.S` finding a source restarted once instead of per side in 14 s; arch-test 544/544 and riscv-tests 77/77 on both backends; 125 host tests (`probe-zkr` and `-jit` among them), and 118 in a `-DRV32_EXT_ZKR=OFF` build; Linux boots with `zkr` declared, OpenSBI opening it to S (2026-11-14) | host, Nucleo-F746ZG, Nucleo-N657X0-Q |
| isatest's retired count under the JIT, explained | `minstret` marked after each of its 38 tests on both backends: only `test_zihpm` and `test_timer_interrupt` differ, and in each the wait for the timer interrupt runs 11 more iterations under the JIT (491 against 502, 158 against 169) -- the interrupt taken at a block boundary, which the architecture permits; called twice or moved later, `test_zkr` changes the gap only as layout does (2026-11-14) | host |
| A profiled PowerPC run and the plain one ([performance.md](performance.md)) | the same run: profiled CoreMark under the JIT 19.97 against 19.96, 410 translations and 2 compactions each; 32 KB less guest RAM alone (`EMU_LAYOUT_PAD_RAM`) 19.98, and at a 32 KB buffer 218.90 against 218.89 with 10,116 translations each (2026-11-14) | Nucleo-F746ZG |
| SM4 under the x86-64 JIT, `EMU_IR_SM4SB` ([backend/x86_64.md](backend/x86_64.md#aes-ni-and-pclmulqdq)) | `scripts/sm4-affine.py` derives the affine maps around AES's S-box from the definitions and checks all 256 bytes; ctest `sm4-affine` holds the tables to it (a byte changed fails it); `test_lower_crypto_ops` all 256 bytes against SM4's algebraic form, two lowering mutants failing 255 checks each; `probe-kcrypto` and `-jit` equal to Sail and Spike, a mutant of `sm4ed`'s linear map failing the JIT's alone; arch-test Zksed and Zksh 4/4 interpreted, under the JIT and with `EMU_HOST_CRYPTO=0`; fuzz-ir two minutes clean and a wrong second map found at input #5,945; fuzz-rv32-jit three minutes clean; 126 host tests; `isatest` on the F746, where SM4 stays the helper's (2026-11-14) | host, x86-64 with AES-NI and SSSE3, Nucleo-F746ZG |
| ARMv7-M's `rd_u` and `wr_u` in ITCM where there is no JIT ([frontend/armv7m.md](frontend/armv7m.md#what-the-board-corrected)) | interpreted CoreMark 3.02% and 1.31% faster at two offsets, under the JIT 0.00% at both, retired counts and CRCs the same; the two other forms measured beside it, both costing the JIT 1.7-1.9% (2026-11-14) | Nucleo-F746ZG |
| x86-64 memory slow paths through shared stubs ([backend/x86_64.md](backend/x86_64.md#the-data-tlb-probe)) | CoreMark's code -6.0%, host instructions within 0.03% on five rows, outputs equal; arch-test 544/544 and riscv-tests 77/77 under the JIT; Linux at 64 MB and at 4 MB (22 compactions against 28); 121 host tests at a 256 KB buffer (`host-evict`), where the first, relative-call version fails six; a wrong spec byte fails 61 test_ir checks; fuzz-rv32, -armv7m, -g4mh and -ppc-jit a minute each, clean (2026-11-14) | host |
| PowerPC's FP fast cases inlined into the IR wrappers ([frontend/ppc.md](frontend/ppc.md#what-uses-it-and-what-it-costs)) | on the F746 against ba8bc8a Whetstone under the JIT 5.8% and 6.0% faster at two offsets, the wall clock agreeing (1.50 s to 1.41), CoreMark under the JIT -0.05% at both, retired counts the same; 49 PowerPC host tests; fuzz-ppc-jit two minutes clean and a mutant in the moved code found by the seed in 18 s (2026-11-14) | host, Nucleo-F746ZG |
| PowerPC efsdiv's common case first, by long division in base 2^8 ([frontend/ppc.md](frontend/ppc.md#what-uses-it-and-what-it-costs)) | `efsdiv-edges.S` (25 cases, each claim checked against exact rationals); six mutants, five found within 11 s and one equivalent (no quotient carries into the next binade); fuzz-ppc-jit two minutes clean; 49 PowerPC host tests. On the F746 against e04aa83 Whetstone under the JIT 10.9% and 11.0% faster at two offsets, the wall clock agreeing (1.50 s to 1.35), CoreMark under the JIT -0.15% (2026-11-14) | host, Nucleo-F746ZG |
| Cold code interpreted to its jump under the hot threshold ([jit/tuning.md](jit/tuning.md#emu_jit_hot_threshold--translating-only-hot-code)) | host CoreMark's translations fall with the threshold (279, 206, 185, 167) where one instruction at a time they rose (1,060 at 2), same CRC; riscv-tests 77/77, isatest and Dhrystone at 4; on the F746 RV32 Whetstone at 8 KB 16% faster at 8, CoreMark at 32 KB a third faster at 4, CRCs the same; at the default buffers CoreMark 1.9-4.2% faster at 4 on three frontends and Whetstone 14% slower, so the default stays 1 (2026-11-14) | host, Nucleo-F746ZG |
| The hot threshold armed at the first compaction, 8 by default, and a cold stretch run in one call ([jit/tuning.md](jit/tuning.md#emu_jit_hot_threshold--translating-only-hot-code)) | `test_hot_threshold_waits_for_compaction`, `..._after_compaction` and `test_cold_run_learns_its_stretch` (14 interpreter calls for three passes of a ten-instruction stretch, where stepping made 30), with four mutants -- no hint, never armed, armed regardless, not re-armed on a set -- each named by them; the JIT's tests pinned to 1, which the default of 8 broke in two chaining tests; host ctest 127/127 at 1 and at 8; on the F746 CoreMark x120 at 32 KB 6.58 s to 2.62 at two layouts, CRC 0xd340, Whetstone at 16 KB 7.56 to 5.99 and at 8 KB 12.69 to 8.67, the same retired counts; at the default buffers four frontends within the layout's own movement (2026-11-14) | host, Nucleo-F746ZG |
| Computed jumps through a stub when they are plain jumps ([jit/README.md](jit/README.md#computed-jumps-the-stub-emu_jit_ibtc)) | host ctest 123/123, riscv-tests 77/77 and arch-test 557/557 under the JIT, gdb-check 8 of 8 sessions, nine guests' output and retired counts unchanged; the fuzzers 30-60 s each with a call-and-return seed per frontend reaching the stub (17,827 to 26,511 jumps sent on, the PowerPC seed 69 of 72); mutants: the x86-64 stub's context compare (found in 21 s) and pc compare (7 s, by `returns-sharing-a-slot.S` only), G4MH's EI and ARMv7-M's ISB marked as jumps (test_g4mh's "EI four times", `guest-armv7m-isbpend-both` -- which passed until the store and the ISB were one block); on the F746 isatest, CoreMark x650 at 32 KB valid, and four frontends' CoreMark 0.45-7.5% faster at two layouts (2026-11-14) | host, Nucleo-F746ZG |
| Four chain slots, packed, and a block's last pc write an exit ([jit/README.md](jit/README.md#chaining-compaction-and-committed-code)) | `test_tail_setpc_becomes_an_exit` (a constant write becomes the exit; not a computed one, not after an exit that always leaves) and the five SETPC tests that end on one now assert the exit; host ctest 123/123, nine guests' output unchanged, the fuzzers 45 s each; on the F746 isatest, CoreMark x650 at 32 KB valid in 20.9 s, four frontends' CoreMark 6.6-13.8% faster at two layouts, PowerPC Whetstone 15.7% (2026-11-14) | host, Nucleo-F746ZG |
| fuzz-ir's corpus through the Thumb-2 lowering on the F746 ([fuzzing.md](fuzzing.md#the-ir-corpus-on-the-board)) | 3,574 inputs, 3,263 compared, none different, 305 not lowered; the register XOR lowered as ORR reported 87 differences, restored none (2026-11-14) | Nucleo-F746ZG |
| ARMv7-M's interpreter: `armv7m_in_it` on the bits, EXC_RETURN's test on the pc first ([frontend/armv7m.md](frontend/armv7m.md#what-the-board-corrected)) | unit tests, the 26 ARMv7-M ctest entries, fuzz-armv7m-jit 60 s, `run.py --self --suite sys` 0 of 117 different; on the F746 CoreMark interpreted 3.1% faster at two layouts, the JIT unchanged, retired counts the same (2026-11-14) | host, Nucleo-F746ZG |
| ARMv7-M's interpreter: SysTick's enable mirrored in the counter, the retired count added once ([frontend/armv7m.md](frontend/armv7m.md#what-the-board-corrected)) | unit tests, host ctest 128/128 (the SysTick guests among them), `run.py --self --suite sys` 0 of 117 different; on the F746 CoreMark interpreted 4.4-4.7% faster at two layouts, the JIT 0.2-0.3% slower, retired counts the same (2026-11-14) | host, Nucleo-F746ZG |
| The interpreters' hot paths placed from a PC profile, and PowerPC's decode cache ([performance.md](performance.md#the-interpreters-loops-in-itcm)) | interpreted CoreMark on the F746 against c7b0202: PowerPC -26.05% and -25.92%, G4MH -10.61% and -10.33%, RV32 -4.25% and -4.11%; under the JIT PowerPC -1.23% and -1.12%, RV32 -0.09% at both, G4MH -0.37% and -0.21%; every row's retired count, CRC and validation the same; each step also at `EMU_LAYOUT_PAD_ITCM=8`; the PowerPC index on the host +2.29% CoreMark, -13.67% Whetstone interpreted (callgrind) (2026-11-14) | Nucleo-F746ZG, host |
| RV32's vector unit, Zve32x's first stage ([frontend/rv32-vector.md](frontend/rv32-vector.md)) | `probes/vec-int.S` against Spike (`zve32x_zvl128b`), twelve registers, interpreted and under the JIT; four mutants each found in its group's register; the matrix's `host-zve32x` row built and tested; the default build's ctest 128/128 with the unit off (2026-11-14) | host |
| RV32's vector unit, the whole of Zve32x ([frontend/rv32-vector.md](frontend/rv32-vector.md)) | `probes/vec-int.S`, `vec-int2.S` and `vec-fault.S` against Spike (`zve32x_zvl128b`), 12, 14 and 12 registers, interpreted and under the JIT; 13 more mutants each found in its group's register (`scripts/probe-mutant.sh`), 17 in all; `rv32-isa-string` with `_zve32x_zvl128b`; the `host-zve32x` build's ctest 134/134 (2026-11-14) | host |
| RV32's vector instructions under the JIT as helper calls, and accesses to plain RAM copied ([frontend/rv32-vector.md](frontend/rv32-vector.md#the-two-backends)) | the four vector probes against Spike on both backends, `vec-ramend.S` new; five mutants of the direct path found, one equivalent; `guest-vecbench-both`; vecbench 248.5M host instructions to 69.7M under the JIT, 278.5M to 122.9M interpreted, the same checksum (callgrind); `-DRV32_EXT_ZK=OFF` links again, a matrix row now (2026-11-14) | host |
| RV32's vector arithmetic lowered with SSE2/SSE4.1 (`EMU_IR_VOP`, an inline vsetvli; [frontend/rv32-vector.md](frontend/rv32-vector.md#the-two-backends)) | `test_lower_vop` against two references, three mutants of the lowering failing it; the four vector probes against Spike under the JIT at `EMU_HOST_SIMD` 0, 2 and full; fuzz-rv32-jit with the unit built (`rv32-vec`, new) 14 minutes, one defect found and fixed (`rv32-jit/opfvv-lowered-as-vadd-vx`), then 242,141 programs compared clean, three mutants found by its seeds in 4-5 s; vecbench 67.6M to 59.0M host instructions, the same checksum; ctest 137/137 and 51/51 (2026-11-14) | host |
| RV32's vector arithmetic on Thumb-2 with the DSP extension (`EMU_IR_VOP`; [backend/thumb2.md](backend/thumb2.md#the-guests-vector-registers-the-dsp-extension)) | the fifteen DSP encodings against arm-none-eabi-as, r12 in each position; fuzz-ir building the op, 5 minutes clean on the host and the SSE mutant found at #187; its corpus on the F746 4,199 compared, none different, Thumb-2's mask a byte off 274 different; vecbench on the F746 under the JIT 141.01 to 134.22 host cycles an instruction, the host's checksum; the N6 rows link; with the unit off, RV32 CoreMark on the F746 against e3b4eda -0.28% under the JIT at two layouts, interpreted unchanged, counts the same (2026-11-14) | Nucleo-F746ZG, host |
| RV32's unit-stride vector loads and stores inline (`EMU_IR_VMEM`; [frontend/rv32-vector.md](frontend/rv32-vector.md#the-two-backends)) | `test_lower_vmem`, twelve cases by bytes and by path, three mutants failing it; fuzz-ir with the op 5 minutes, 686,611 compared clean, a loose window found at #1895; fuzz-rv32-jit `rv32-vec` 5 minutes, 35,362 compared clean, a wrong-register copy found in 5 s; the corpus on the F746 4,938 compared clean, 21 different under a loose window; vecbench 59.0M to 39.6M host instructions, on the F746 134.22 to 74.29 cycles an instruction, the checksum the host's; RV32 CoreMark firmware with the unit off unchanged; the four probes on both backends; ctest 138/138 and 52/52 at -O3, which found the out-of-row indexing; every N6 and F746 row links (2026-11-15) | host, Nucleo-F746ZG |
| RV32's averaging adds under rnu and multiply-adds lowered (`EMU_IR_VOP`, vxrm in the block's context) | `test_lower_vop` with both new families, three SSE mutants failing it; the four probes on both backends at `EMU_HOST_SIMD` 0 and full; fuzz-rv32-jit `rv32-vec` 5 minutes, 31,569 compared clean, a new seed finding vxrm dropped from the context in 10 s; fuzz-ir 5 minutes, 680,025 clean; the corpus on the F746 5,604 clean, 64 different with the Thumb-2 average's lost bit dropped; vecbench 39.6M to 22.2M host instructions, on the F746 74.29 to 48.21, the checksum the host's; ctest 138/138 and 52/52 (2026-11-15) | host, Nucleo-F746ZG |
| RV32's widening multiply-adds lowered (`EMU_IR_VOP`, `vwmacc` and its sign forms) | `test_lower_vop` with the widening forms against two references, two SSE mutants failing it; SMLABB/SMLATT encodings against the assembler; fuzz-rv32-jit `rv32-vec` with a widening seed 4 minutes, 21,605 compared clean; fuzz-ir 5 minutes, 675,747 clean, the signed high half taken unsigned found at #51597; the corpus on the F746 in two slices (`ir-board.sh` now splits it), 7,086 clean, 77 different with SMLATT made SMLABB; vecbench 22.2M to 17.7M host instructions, on the F746 48.21 to 37.68, the checksum the host's; the probes on both backends; ctest 138/138 and 52/52 (2026-11-15) | host, Nucleo-F746ZG |
| RV32's narrowing shifts and clips lowered (`EMU_IR_VOP`, vxsat through `vsat_offset`) | `test_lower_vop` with the narrowing forms and the saturation word against two references, four SSE mutants failing it; SSAT and MSR encodings against the assembler; fuzz-ir comparing the saturation word, 5 minutes, 668,705 clean, saturation never recorded found at #3506; fuzz-rv32-jit `rv32-vec` with a narrowing seed 4 minutes, 22,390 compared clean; the corpus on the F746, 7,900 clean, 16 different with the tail's inputs not zeroed before SSAT; vecbench 17.7M to 12.9M host instructions, on the F746 37.68 to 27.54, the checksum the host's; the probes on both backends; ctest 138/138 and 52/52 (2026-11-15) | host, Nucleo-F746ZG |
| RV32's whole-register vector accesses inline, and CoreMark compiled for the vector unit | `vec-ramend.S` `s8` (a resumed whole-register load) against Spike on both backends, the vstart check dropped found under the JIT; `coremark-v` CRCs the scalar build's on both backends, host (0x72be) and F746 (0xd340, validated interpreted), `guest-coremark-v-both`; F746 cycles +0.25% interpreted and +4.3% under the JIT against scalar CoreMark (2026-11-15) | host, Nucleo-F746ZG |
| RV32's masked vector operations and `vmerge` lowered (`EMU_IR_VOPM`; [frontend/rv32-vector.md](frontend/rv32-vector.md#the-two-backends)) | `test_lower_vopm`, every single-width form the host lowers and the merge under four masks against `emu_ir_vopm_ref`, two SSE mutants failing it; fuzz-ir 2 minutes, 265,853 compared clean, the x86 mask dropped found at #3968; the corpus on the F746, 8,658 clean, 72 and 306/317 different under two Thumb-2 mutants; fuzz-rv32-jit `rv32-vec` 2 minutes, 6,997 compared clean, a masked write of v0 found by `masked.S` in 5 s; vecbench on the F746 27.85, the same code translated, 27.67 and 28.02 with the code moved; every F746, F446 and N6 row links; ctest 141/141 three times under -j16, and 54/54 (2026-11-15) | host, Nucleo-F746ZG |
| RV32's vector reductions and strided accesses lowered (`EMU_IR_VRED`, `EMU_IR_VMEMS`; [frontend/rv32-vector.md](frontend/rv32-vector.md#the-two-backends)) | `test_lower_vred` (every form, four masks, vd over each source) and `test_lower_vmems` (18 cases by edge and path), four SSE mutants failing them, one by a crash; fuzz-ir 2 minutes, 246,856 compared clean, two mutants found at #1705 and #186; the corpus on the F746, 10,370 clean after a branch patched as the wrong kind (263 different), two Thumb-2 mutants 5 and 44 different; fuzz-rv32-jit `rv32-vec` seeds run alone, two translator mutants found in 5 s; `t2-check-encodings` a ctest, 72 encodings; vecbench 12.9M to 11.9M host instructions, on the F746 27.85 to 25.44 at two layouts, the checksum the host's; the probes on both backends; ctest 142/142 and 55/55 (2026-11-15) | host, Nucleo-F746ZG |
| RV32's unit-stride vector accesses with a short vl inline, and whole-register ones at a block's start | `test_lower_vmem` 18 cases, the tighter bound failing its path count; fuzz-ir 2 minutes, 247,238 compared clean, the looser bound found at #30191; the corpus on the F746, 11,214 clean; `vec-ramend.S` `s8` failing under the JIT without the run-time vstart check; fuzz-rv32-jit `rv32-vec` 2 minutes, 8,088 clean; vector CoreMark at 60 iterations 175.2M to 172.5M host instructions (scalar 172.3M), on the F746 at 120, 0.3% fewer cycles than scalar at two layouts (was 4.3% more), CRC 0xd340; vecbench on the F746 25.44 to 25.57, the checksum the host's; ctest 142/142 (2026-11-15) | host, Nucleo-F746ZG |
| RV32's averaging adds and narrowing clips under every vxrm mode (`EMU_IR_VOP_RM`) | `test_lower_vop` under all four modes against an independent quotient-and-remainder reading, two SSE mutants failing it; `t2-check-encodings` 83; fuzz-ir 2 minutes, 245,393 compared clean; fuzz-rv32-jit `rv32-vec` with `rounding-modes.S`, the mode dropped from imm found in 6 s; the corpus on the F746, 12,003 clean, the Thumb-2 average's rne made rnu 13 and 8 different -- and the clip's modes reached by no input; `guest-vecround-both` (new), interpreted and translated agreeing, two SSE mutants failing it, and on the F746 the host's checksum, two Thumb-2 clip mutants changing it; ctest 143/143 and 55/55; every board row links (2026-11-15) | host, Nucleo-F746ZG |
| RV32's masked widening and narrowing vector forms lowered (`EMU_IR_VOPM`) | `test_lower_vopm` with them (at least 50 forms), two SSE mutants failing it; `masked.S`'s mask made mixed, the same two diverging from it in 6 s; fuzz-ir 2 minutes, 247,849 compared clean; fuzz-rv32-jit `rv32-vec` 2 minutes, 8,401 clean; the corpus on the F746, 12,667 clean, the narrowing mask dropped 9 different, the widening one reached by no input; `guest-vecmask-both` (new), and on the F746 the host's checksum `d7dad312`, `0e09b928` with the widening mask's `MOV` made a `NOP`; `t2-check-encodings` 85; ctest 144/144 and 55/55; every board row links (2026-11-15) | host, Nucleo-F746ZG |
| Thumb-2's 16-bit vector multiply-adds and unsigned/mixed widening ones from halfwords | encodings against arm-none-eabi-as (`t2-check-encodings` 96); the corpus on the F746, 12,667 clean, the high product from the wrong half 11 different in a slice, the unsigned operand sign-extended 2; vecmask, vecround and vecbench on the F746, the host's checksums, vecbench 25.46 (2026-11-15) | Nucleo-F746ZG |
| A fused multiply-add of 0 * inf + qNaN raising NV, single and double | `probes/fmanv.S` against Sail and Spike, which both set NV and the emulator did not; with the fix reverted, both backends fail s1, s3, s5 (2026-11-15) | host |
| The underflow edge on each host (`tests/guest/fpedge.c`) | the host, interpreted and under the JIT, prints RISC-V's flags (`guest-fpedge`, `guest-fpedge-jit`); the F746 interpreted too; the F746 under the JIT raises UF on the fifth and sixth cases where RISC-V does not -- a deviation, in docs/TODO.md (2026-11-17) | host, Nucleo-F746ZG |
| A unit-stride vector access's short trip a `memcpy` call on both hosts | `test_lower_vmem`, the end-of-window bound dropped found (case 13); fuzz-ir 1 minute, 120,615 compared clean; the corpus on the F746, 12,920 clean; vecbench on the F746 25.46 to 24.98 at two layouts, its checksum; vector CoreMark 0.1% under scalar, CRC 0xd340; ctest 146/146 (2026-11-17) | host, Nucleo-F746ZG |
| RV32's Zve32f, the vector unit's single precision (`-DRV32_EXT_ZVE32F=ON`) | `probes/vec-fp.S` (every operation, 32 pairs of special values, each rounding mode, masks, moves, reductions, FS, what is refused) and `vec-fp2.S` (every estimate entry, subnormals, overflow by mode) against Spike on both backends, after Spike corrected one rule (frm refuses `vfmv.f.s`); `test_vfp_estimate_tables`; a uniform exponent error in `vfrec7` found in five registers; `guest-vecfp-both`, and on the F746 the host's checksum `5f8dba18` interpreted and under the JIT; fuzz-rv32-jit `rv32-vec` with it built and an FP seed, 2 minutes, 7,409 compared clean; the `host-zve32f` matrix row; ctest 150/150 there, 146/146 and 57/57; arch-test 544/544 and riscv-tests 77/77 after the scalar FP refactor (2026-11-17) | host, Nucleo-F746ZG |
| RV32's Zve32f arithmetic under the JIT (`EMU_IR_VFOP`: SSE and a call on x86-64, VFP on Thumb-2) | `test_lower_vfop` (fifteen operations, four modes, masks, vl edges, special values in inactive lanes; five mutants found, a sixth once the reference ran for every operation); fuzz-ir 2 minutes, 249,932 compared clean, two SSE mutants found; the corpus on the F746, 14,457 inputs clean, three Thumb-2 mutants found; `rv32-vec` (the interpreter's SoftFloat against SSE, fflags compared) 3 minutes, 11,914 programs clean, SSE's subtract made an add found at input #39,144; `EMU_JIT_DIFF` on vfbench, vecfp and fpedge-v, 168 fresh blocks checked, none different; `guest-vfbench-both`, `guest-fpedge-v`; on the F746 vfbench `63a4f3b8` and 125.63 to 33.26 host cycles an instruction (33.22 at a second layout), vecfp `5f8dba18` under the JIT, `fpedge-v` UF on the fifth case under the JIT -- the scalar deviation, shared; `t2-check-encodings` with odd VFP registers, which found `t2_vfp3`'s D bit in `sub`; ctest 156/156 (`host-zve32f`), 59/59 (2026-11-17) | host, Nucleo-F746ZG |
| Helium (MVE) on the N6: the unmasked single-width integer operations and the whole-group copies | `t2-check-encodings` against the M55 assembler, 35 MVE instructions; `tests/guest/vecops.c` on the host's two backends and both boards -- **which on the boards had run translated only in its first group** (corrected below); vecbench `2ff0ee4d` at 400 rounds, 25.02 to 20.45 host cycles an instruction (24.99 to 20.41 at a second layout), the baseline built with the same ROM/RAM line; the `n6-zve32x` matrix row, every firmware row built (2026-11-17) | host, NUCLEO-N657X0-Q, Nucleo-F746ZG |
| Helium's reductions on the N6, and vecops made to reach the board's JIT | vecops with the reductions, masked operations and `vmerge`, each case ten times, a line a group with its own checksum: `dfa078a9` on the host's two backends, the N6 (3,529 blocks translated, 5.1M of 95.5M instructions interpreted) and the F746; ten mutants on the N6 each change exactly the groups they touch (12 lines at e16, 24 at e8 and e16, 36); 50 MVE encodings against the M55 assembler; vecbench 20.45 to 20.41 and 20.41 to 20.39; `board-pc-profile.py --capture` on the N6 (2026-11-18) | host, NUCLEO-N657X0-Q, Nucleo-F746ZG |
| Helium: the tail blend skipped when vl fills the group; the widening multiply-adds and the narrowing shifts and clips | vecops with them and vxsat per case, `8257058f` on the host's two backends, the N6 and the F746; on the N6 a first run differing in the e16 lines under rnu and rdn (lr never zeroed: `t2_movs_imm8` refuses lr), then clean; five mutants found (the skip four bytes early, saturation never recorded, the clip's maximum one low, `vwmaccsu`'s vs1 unsigned, the count mask narrow); 61 MVE encodings against the M55 assembler; vecbench 20.41 to 19.83 to 18.72 at two layouts; ctest 157/157, every firmware row (2026-11-18) | host, NUCLEO-N657X0-Q, Nucleo-F746ZG |
| The Thumb-2 lowering's lazy guest pc (`g_pc_pending`) | the corpus on the F746, 14,457 inputs clean; four mutants, two found by the corpus (405 and 67 of 3,615) and two by inputs written for them (`lazy-pc-loop-back`, `lazy-pc-put-r15`); CoreMark under the JIT on all four frontends at two layouts, retired counts and CRCs unchanged, RV32 -5.0%, ARMv7-M -2.0%, G4MH -1.5%, PowerPC -0.1%; isatest; CoreMark x650 at 32 KB `0x25e3`, 239 compactions; vecbench on the N6 18.72 to 17.35 (2026-11-18) | Nucleo-F746ZG, NUCLEO-N657X0-Q |
| UF on Thumb-2 as RISC-V raises it (`t2_uf_fix`: UFC masked from the harvest, multiplies, divides and fused multiply-adds at or below 2^-126 redone in SoftFloat) | `fpedge` on the F746 and the N6 and `fpedge-v` on the F746 under the JIT print the host's flags, where the fifth and sixth cases had printed 3; fptest's five kernels and vecfp the host's; the corpus replay, 14,459 inputs, clean; RV32 Whetstone 26.05/26.15 to 26.67/26.72 (2.4%, 2.2%), vfbench 34.45 to 36.16; ctest 157/157 and 59/59, every firmware row (2026-11-18) | Nucleo-F746ZG, NUCLEO-N657X0-Q |
| What the dumps found, on Thumb-2: the zero register a constant, a compare with an immediate, r0 handed to a right operand, masks by their complement, G4MH's flags by UBFX/BFI; and the RAM window's address in r11 ([backend/thumb2.md](backend/thumb2.md#what-the-dumps-found-and-what-came-of-it)) | UBFX, BFI, BIC, ORN and CMN against the assembler (125 instructions match); the host suite 59/59 and arch-test 544/544 on both backends; fuzz-ir, rv32 and g4mh a minute each; the corpus on the F746, 14,873 inputs clean, and ten mutants each run alone (`ir-board-mutant.sh`): nine found (11 to 1,106 inputs different, one a fault), an ADDI by a negative constant beyond ADDW's reach as SUB not found -- no input has one; `isatest` on the F746 passes; CoreMark x650 at 32 KB validates (`crcfinal 0x25e3`, 132 compactions, 15.4 s by the host); CoreMark on four frontends at two layouts, retired counts and CRCs unchanged, 2.2-22.7% faster; RV32 and G4MH on the N6 likewise; every F746, F446 and N6 configuration links (2026-11-18) | host, Nucleo-F746ZG, STM32N6570-DK |
| A condition from the subtract that set it, a branch on a compare's 0/1 folded, PowerPC's CR field from two compares and its branch on the compare; r0 handed to stores, loads, shifts, divides ([backend/thumb2.md](backend/thumb2.md#then-the-flags)) | unit tests by value for the ten conditions on operands where S and V differ, and the refusals (no V mapped, a helper between), four unit mutants failing them; host ctest 136/136; fuzz-ir 3 minutes (4,331 conditions forwarded, 10 branches folded), fuzz-g4mh-jit and fuzz-ppc-jit 3 minutes each, clean; a PowerPC mutant branching across a CR write unfound in 180 s, found in 15 s with the seed `cr-written-before-branch.S`, an unsigned compare taken as signed found in 24 s; the corpus on the F746 clean with each change; CoreMark on four frontends at two layouts, retired counts and CRCs unchanged; every board configuration builds (2026-11-18) | host, Nucleo-F746ZG |
| The loop census and the loop recogniser (`-DEMU_JIT_LOOP_CENSUS`, `emu_ir_loop_shape`; [jit/autovectorisation.md](jit/autovectorisation.md)) | the census over twelve guests on three frontends, its loops checked against the guests' disassembly; the recogniser's unit tests for five kernels and eight refusals, two mutants failing them; the six CoreMark matrix loops of RV32, ARMv7-M and PowerPC labelled dot16/dot16-f, Dhrystone's and crypto's byte loops copy-nul, copy and fill; fuzz-ir 2 minutes under ASan/UBSan, which found a negation of INT_MIN in the recogniser; host ctest 136/136; `build-matrix.sh --test` (2026-11-18) | host |
| `EMU_IR_CMP3`, PowerPC's CR field as one three-way compare ([backend/thumb2.md](backend/thumb2.md#powerpcs-cr-field-in-one-operation)) | `test_lower_cmp3` against values written out, signed and unsigned disagreeing where a sign bit is set; the pure-op list's second copy; host ctest 59/59 and 136/136; fuzz-ir 2 minutes, which builds it from VC's draws, and an x86-64 mutant (greater as greater-or-equal) found at #37829; fuzz-ppc-jit 2 minutes; the corpus on the F746, 15,709 inputs clean, and two Thumb-2 mutants found (unsigned as signed: 19 inputs different; greater as 8: 24); CoreMark on four frontends at two layouts, retired counts and CRCs unchanged (2026-11-18) | host, Nucleo-F746ZG |
| The loop kernels, `EMU_IR_KERNEL`: strcpy's copy to the NUL on; the 16-bit dot product, the counted copy and the fill built and off ([jit/autovectorisation.md](jit/autovectorisation.md#phases)) | the recogniser's unit tests and `test_kernel_table_full` (two mutants fail them: the table one entry longer, the def index overwritten); fuzz-ir with every kind on, building dot products and byte loops at the kernels' boundaries: it found an iteration left to the body that trapped (`regressions/ir/kernel-last-iteration-traps`), and six mutants of eight, a seventh equivalent, the eighth (the store guard ignored) found in 5 s by fuzz-rv32-jit with `seeds/rv32-jit/reservation-across-a-kernel.S`; host ctest 136/136 with all four frontends; fuzz-rv32, -armv7m and -ppc-jit 60-90 s each, clean; RV32 and ARMv7-M Dhrystone and RV32 crypto with the same retired counts under the JIT; on the F746 the fuzz-ir corpus through the Thumb-2 lowering (16,171 inputs, none different), isatest, CoreMark x2000 at 32 KB valid (55.16 s by the host, 55 by the firmware, the old tree's translations and compactions exactly), CoreMark on four frontends at two layouts with retired counts and CRCs unchanged; Dhrystone with its kernels on the F746 (RV32, ARMv7-M) and the N6 (RV32); the F446 links, the kernels off (2026-11-19) | host, Nucleo-F746ZG, Nucleo-N657X0-Q |
| The 16-bit dot product emitted in the block on Thumb-2 (`emit_dot_inline`), its kernel on by default; the pass asking the backend first (`EMU_IR_KERNEL_PLAIN`) ([jit/autovectorisation.md](jit/autovectorisation.md#phases)) | on the F746 the fuzz-ir corpus through the Thumb-2 lowering, where the IR interpreter calls the C kernel the emitted loop must match (16,171 inputs, then 16,542 with the query, none different); RV32 CoreMark's inline loops ran 325,673 iterations, the C kernel's count to the iteration, with the retired count and CRC unchanged; CoreMark on four frontends at two layouts, retired counts unchanged, PowerPC making no kernel once the pass asks; host ctest 59/59, fuzz-ir 60 s (2026-11-20) | host, Nucleo-F746ZG |
| Thumb-2's SETF taking its operands where they are rather than copied into r0 and r1 ([backend/thumb2.md](backend/thumb2.md#by-mnemonic-powerpc-and-g4mh)) | on the F746 the fuzz-ir corpus through the Thumb-2 lowering, 16,542 inputs, none different (G4MH's flag layout and ARM's among the targets); G4MH and ARMv7-M CoreMark at two layouts, retired counts and CRCs unchanged (2026-11-20) | Nucleo-F746ZG |
| ARMv7-M's flags as one APSR-layout word, `flags_arm_carry`, the passes' flag register ([frontend/armv7m.md](frontend/armv7m.md#the-jit)) | host ctest 77/77 ARMv7-M and 136/136 all frontends; CoreMark's CRC and retired count the same under both backends, 573 conditions forwarded where 0 were; fuzz-ir 3 min with four ARMv7-M targets, seven mutants found; fuzz-armv7m-jit 4 min, 38,193 compared, four mutants found; on the F746 the fuzz-ir corpus through the Thumb-2 lowering, 17,307 inputs, none different, the alu, itblock and t2exec guests OK under the JIT, CoreMark on four frontends with retired counts and CRCs unchanged (2026-11-20) | host, Nucleo-F746ZG |
| The mapped dot product, DOT16_F: the map in the descriptor, the C kernel and Thumb-2's emitted loop ([jit/autovectorisation.md](jit/autovectorisation.md#phases)) | unit tests (CoreMark's map, 14 checks, a chain-order mutant failing them); fuzz-ir 3 min with mapped loops, four mutants found; host ctest 136/136; RV32 CoreMark's CRC and retired count the same under both backends, 3 kernels made; on the F746 the fuzz-ir corpus through the Thumb-2 lowering, 17,715 inputs, none different, 605,515 iterations inline, retired counts and CRCs unchanged on four frontends, G4MH's difference following the layout (2026-11-20) | host, Nucleo-F746ZG |
| PowerPC's CR as eight field words, `ppc_cr_get`/`ppc_cr_set` for the architectural word ([frontend/ppc.md](frontend/ppc.md#the-jit)) | host ctest 81/81 PowerPC and 136/136 all frontends; CoreMark's CRC and retired count the same under both backends; fuzz-ppc-jit 3 min and 90 s under UBSan (the fields compared), three mutants found, the other three by isatest once its ctest read FAIL (83115b8); gdb-check 8 of 8; on the F746 the alu guest under the JIT (68 checks, 0 failures), CoreMark at five layouts for the interpreter and two for the JIT (2026-11-20) | host, Nucleo-F746ZG |
| The day's changes together (3e0df70: the inline and mapped dot products, SETF in place, ARMv7-M's flag word, PowerPC's CR fields, the N6's ROM line) against df58293 | on the F746: the fuzz-ir corpus through the Thumb-2 lowering, 17,304 inputs, none different; isatest PASS, 109,317 retired as before; CoreMark x2000 at 32 KB valid (`crcfinal 0x4983`, 60.33 s); CoreMark under the JIT at two layouts -- RV32 9.02 to 8.90 (-1.33%), ARMv7-M 11.27 to 11.19/11.20 (-0.7%), PowerPC 11.44/11.45 to 10.85 (-5.2%), G4MH 14.40 to 14.08 (-2.2%), retired counts and CRCs unchanged; on the N6 the default build's isatest PASS and RV32 Dhrystone 14.53 (2026-11-21) | Nucleo-F746ZG, Nucleo-N657X0-Q |
| The dot product for PowerPC (REVSH) and ARMv7-M (either factor order), and MAC fusion after the loop shape ([jit/autovectorisation.md](jit/autovectorisation.md#phases)) | unit tests 9,452 checks, the swap removed failing them; fuzz-ir 90 s drawing the factor order, clean; on the host PowerPC CoreMark 3 kernels and ARMv7-M's 1, CRCs and retired counts the same on both backends; on the F746 the fuzz-ir corpus through the Thumb-2 lowering, 3,615 inputs from #7230, none different, after each change; CoreMark under the JIT at two layouts -- PowerPC -1.57/-1.47%, then ARMv7-M -1.69/-1.16% with its kernel made (none before the pass order: the board's `kernels` line, which the host's cannot stand for), retired counts and CRCs unchanged; host ctest 132/132 (2026-11-21) | host, Nucleo-F746ZG |
| SETF without the read-modify-write where the flag word holds the flags alone (`flags_alone`), and G4MH's flags apart from the PSW while translated code runs ([frontend/g4mh.md](frontend/g4mh.md#the-flags-apart-from-the-psw-2026-11-21)) | host ctest 132/132; fuzz-g4mh-jit, -mpu, -smp and fuzz-ir clean, fuzz-ir with eight targets whose word holds the flags alone (ARMv7-M's and G4MH's shapes); gdb-check 8 of 8; every crossing removed in turn, each caught by `test_jit_flags_*` or a fuzzer but FE-level entry and the step wrapper, which nothing can reach; on the F746 the fuzz-ir corpus through the Thumb-2 lowering (19,188 inputs, none different), the G4MH guest and ARMv7-M's `alu` and `itblock` identical with the same retired counts, `mmiobench` in its timings only; CoreMark under the JIT at two layouts, retired counts and CRCs unchanged -- G4MH -11.54/-11.27%, ARMv7-M -7.10/-6.61%, RV32 and PowerPC layout (2026-11-21) | host, Nucleo-F746ZG |
| The dot product with SMLABB's sticky Q: the recogniser's match of `set_q`, the C kernel's step-by-step overflow, Thumb-2's SMLABB loop ([jit/autovectorisation.md](jit/autovectorisation.md#phases)) | unit tests 9,488 checks, `test_kernel_sticky_q`'s three steps -- overflow, back, one more -- failing five mutants (no overflow, the last step's only, the total's, any mask, the flag dropped); fuzz-ir 3 min with the sticky bit drawn, two kernel mutants found in 18 and 80 s; host ctest 132/132, ARMv7-M CoreMark 3 kernels with the CRC and retired count unchanged; on the F746 the fuzz-ir corpus through the Thumb-2 lowering (19,521 inputs, none different) and CoreMark at two layouts, retired counts and CRCs unchanged -- ARMv7-M -1.55% (2026-11-21) | host, Nucleo-F746ZG |
| The 16-bit dot product under Helium on the N6, and `dotcheck` ([jit/autovectorisation.md](jit/autovectorisation.md#phases)) | five MVE encodings against the assembler, several registers each (t2-check-encodings: 127 Thumb-2 and 78 MVE match); `dotcheck` -- 798 cases on the host, both backends (ctests), 894 on the N6 with 256 KiB of guest RAM -- none different, and 470 different with y's vector step halved; the firmware built with and without the vector unit for the M55 and the M7; on the N6 CoreMark at two layouts, CRC and retired count unchanged, 1.4% and 0.9% faster (2026-11-21) | host, Nucleo-N657X0-Q |
| The inline dot product only in a 64 KB buffer (`emu_ir_kernel_inline_min`, `emu_jit_code_bytes`) ([jit/tuning.md](jit/tuning.md#a-long-run-at-32-kb-two-equilibria)) | on the F746 the fuzz-ir corpus through the Thumb-2 lowering with the threshold at 0, 18,071 inputs, none different (one slice rerun after a hang that did not recur); RV32 CoreMark at 64 KB unchanged at both layouts, its 3 kernels inline; at 32 KB x120 20.59 to 15.75 and x2000 26.30 to 24.46, CRCs unchanged, both measured twice to the hundredth; host ctest 139/139 (2026-11-21) | host, Nucleo-F746ZG |
| XER[SO] in PowerPC's context: a compare's SO a constant 0 in a block built with SO clear, and an OE=1 instruction or mtxer ending such a block ([frontend/ppc.md](frontend/ppc.md#what-it-is-worth)) | the seed `ppc-jit/so-under-a-clear-block.S`, run alone, the same on both backends (89 retired, XER and every CR field equal); three mutants -- SO left out of `ppc_cpu_ctx`, mtxer or an o-form kept in a block built clear -- each failing it on its first run, the restored build passing; host ctest 134/134; fuzz-ppc-jit 300 s, 164,563 inputs, clean; PowerPC CoreMark on the F746 at two layouts, retired count, CRC and validation unchanged, 3.56% and 3.37% faster (2026-11-22) | host, Nucleo-F746ZG |
| A SETF of all four flags storing the APSR unmasked, the bits beside the flags undefined (`flags_alone`) ([frontend/g4mh.md](frontend/g4mh.md#the-flags-apart-from-the-psw-2026-11-21)) | every reader of the word read for the bits it takes; `test_jit_flags_pack_ignores_the_rest` in both frontends, each flag clear in one of two cases with junk beside it -- ARMv7-M's merge without its mask fails only it, and two G4MH packs letting junk into OV or CY fail it; fuzz-ir 240 s with alone targets starting with junk, clean; the corpus through the Thumb-2 lowering on the F746, 18,071 inputs, none different; host ctest 134/134; G4MH and ARMv7-M CoreMark at two layouts, retired counts, CRCs and validations unchanged (2026-11-22) | host, Nucleo-F746ZG |
| The compare by immediate for CMP3, and for a constant every one of whose uses is such a compare ([backend/thumb2.md](backend/thumb2.md#by-mnemonic-powerpc-and-g4mh)) | the fuzz-ir corpus through the Thumb-2 lowering on the F746, 18,071 inputs in five slices, none different; a JIT dump of PowerPC CoreMark showing `cmp.w r7, #0` for CMP3 and the branch, the `movw` gone; CoreMark under the JIT on four frontends at two layouts, retired counts, CRCs and validations unchanged (2026-11-22) | Nucleo-F746ZG |
| The loop cap checked in translated code: an interrupt pending or the outer limit (512, the budget, PowerPC's next timer) sends a chain back, else it goes on (`emu_jit_cap_state`, `count_events`, `count_horizon`, `emu_jit_cap_min`, `EMU_JIT_CAP_HOT`) ([jit/README.md](jit/README.md#the-loop-cap-checked-in-translated-code-emu_jit_cap_state)) | host ctest 134/134; arch-test 544/544 and riscv-tests 77/77 under the JIT; gdb-check 8/8; fuzz-rv32-jit, -g4mh-jit, -ppc-jit and -armv7m-jit 120 s each, clean; the dispatcher forgetting the carried count fails `guest-g4mh-mmiobench-both`, the stub ignoring the interrupt flag and the limit ignoring the budget fail nothing on the host (stated in the notes); the six firmware builds link (F746 with each frontend, F446, N6); on the F746 isatest, CoreMark x2000 at 32 KB (the check off: 56,330 translations as before) and CoreMark on four frontends at two layouts, retired counts and CRCs unchanged (2026-11-28) | host, Nucleo-F746ZG |
| ARMv7-M's cap check with SysTick's next tick as its horizon (`a7_count_horizon`), the SCS's writes ending a chain whose deadline moved ([frontend/armv7m.md](frontend/armv7m.md#the-jit)) | the nvic guest's `systick-cvr-late` and `systick-csr-late`, a deadline moved to 64 instructions at 24 phases of the 512 window: worst 2 instructions late interpreted, 80 under the JIT on the host and on the F746; `scs_write`'s flag removed, 380 and 356 on both, failing the bound of 256; `test_systick_horizon` against the interpreter's count to the tick, both off-by-one mutants and the disabled case failing it; the three per-register flags this replaced were mutants that changed nothing (`scs_write` sets the flag first); host ctest 140/140 (2026-11-29) | host, Nucleo-F746ZG |
| The swap census: each live byte swap classified on the optimised block and counted where it runs (`-DEMU_JIT_LOOP_CENSUS=ON`, `emu_ir_swap_slot`, `scripts/loop-census.py`; [frontend/ppc.md](frontend/ppc.md#the-jit)) | `tests/ppc-check/swap-census.s`, its eight classes' counts known from its construction, all eight exact after the constant expressions were followed; CoreMark's CRC and retired count as in the plain build; the census build's 50 PowerPC ctests pass, its counter keeping rax and the flags (2026-11-29) | host |
| Where the cap's check and the C loop kernels go, decided at configure (`EMU_JIT_CAP_HOT`, `EMU_IR_KERNEL_HOT`): the RV32 network firmware's check in flash, G4MH's kernels in flash ([jit/README.md](jit/README.md#the-loop-cap-checked-in-translated-code-emu_jit_cap_state)) | twelve board builds linked -- the F746 with each frontend, the network on and off, the F446 and N6 both ways (the N6 with the network does not fit its ROM, as before) -- and the old `build/f746` cache, which had stopped linking; host ctest 137/139, the two failures `guest-ppc-efpu2` and its JIT twin, which fail at 87778fa too (clang 23's compares, TODO.md); G4MH CoreMark on the F746 at two layouts, 11.96 to 11.76, retired count and CRC unchanged (2026-11-28) | host, Nucleo-F746ZG |
| The N6's JIT buffer at the top of the guest's AXISRAM (`.jitram`, `__emu_jit_k`), the ROM shares 40 KiB more and 64 more with the network ([stm32n6/README.md](stm32n6/README.md)) | six N6 builds link (default, network, vector unit, both, G4MH, no JIT), the buffer at 0x34160000; on the N6 RV32 CoreMark x120 under the JIT 11.75 against 11.75 and 11.83 against 11.76 at two layouts, translations and CRC unchanged; the network build boots to its banner and `net PPP on this port` (2026-11-28) | STM32N6570-DK |
| DBG_SLEEP and the WFI check shared by the F446 and F746 (`board_dbg_sleep_on`, `board_wfi_check`), `check-wfi-attach.sh TREE stm32f446` ([stm32f446/README.md](stm32f446/README.md)) | F746, F446 and N6 builds with and without EMU_WFI_CHECK link; on the F446 44,999,958 cycles and 250 wake-ups in 250 ms of WFI, the probe reading S_SLEEP and CYCCNT at 181.5 MHz -- the boot-time clear not taking there (0x27 read back), stated (2026-11-28) | Nucleo-F446RE |
| The 64 KB rules (inline dot kernels, the loop cap's check) on the F446's 32 KB default ([jit/tuning.md](jit/tuning.md#a-long-run-at-32-kb-two-equilibria)) | RV32 CoreMark x120 40.52 with the rules against 44.65 without, x2000 45.21 against 59.40, CRCs and retired counts the same (2026-11-28) | Nucleo-F446RE |
| The vector probes' checksum made non-linear | `MIX` was rotate-and-XOR, linear over XOR: a constant error in every element of a 32-word fold cancelled when it flipped an even number of bits, in a 128-word one always -- `vec-fp2.S`'s s1 and s2 folded equal from different results. A multiply by an odd constant now; all six vector probes pass on both backends with it (2026-11-17) | host |
| `--timer-hz` reaching the host's guest clock again (read by nothing since 4d69448) | `guest-timer-hz-wall` (CoreMark's ticks nonzero) and `guest-timer-hz-divided` (0 with the clock in seconds), the second failing with the assignment removed; `guest-coremark-v-both` at `--timer-hz 1000000`, which failed two runs of three under -j16 on the wall clock, clean three of three (2026-11-15) | host |
| Linux 6.12 under OpenSBI, `scripts/run-linux.sh` | boots to userspace; the test init passes **17 checks** from U-mode on the extensions the device tree declares | host, x86-64 JIT |
| CoreMark, 120 iterations | `crcfinal 0xd340` on the interpreter and on the JIT at four cache sizes | Nucleo-F746ZG |

`run-arch-test.sh` **builds its own runner**, with `-DRV32_MISALIGNED=OFF`,
because the suite validates the core against a description of it and
that description says misaligned accesses trap. A stale runner at the
path a script defaults to once hid a real regression for six days.
`--misaligned` builds the *default* configuration instead, and runs it
against a description derived for it; see below.

### What the host suites do not cover

**The Thumb-2 lowering**, which compiles only for ARM. The x86-64 backend
exists so that everything *above* it — each translator, the IR, the
passes, the framework — runs under the suites on a host; what turns IR
into Thumb-2 is validated by flashing a guest and reading the UART.

That gap is not theoretical. Every defect below was found on hardware,
and none could have been caught by a signature-checking suite on a host:

| defect | how it presented |
|---|---|
| inlined store ignored PMP | a protected region was writable under the JIT only |
| inlined store skipped the LR/SC reservation break | a later `SC` wrongly succeeded |
| loop cap compared the wrong register | *no* wrong answer — chained loops simply ran unbounded |
| loop chaining dropped past a branch's reach | *no* wrong answer — one loop shape ran 2.4× slower |
| `rm=dyn` resolved `RMM` as round-to-nearest | ties rounded to even where the guest asked for away |
| `mstatus.FS` decided at translation | FP ran after the guest turned the FPU off |
| PMP flush watched a flag, not the configuration | a store landed in memory PMP had been told to deny |
| a shift by zero encoded as a shift by 32 | two architecture tests, on the board only |
| a compaction caused by an overflow unlinked nothing | a hard fault, or a hang: RV32 CoreMark at 120 iterations never finished |
| the cycle counter wrapped | *no* wrong answer — guest time restarted every 19.9 s, and every long run's performance figure was a wrap short |

Three of those produced no wrong answer at all, only numbers that made
no sense. Three were staleness: a decision taken when a block was
translated, still in force after the state behind it changed. The
self-test grew from 148 checks to 298 chasing them (it is 748 now, the
rest being the extensions, the suites below and the B extension), and the checks that
matter are the ones that re-execute *one* instruction at *one* address
after changing the state it was compiled against — a fresh call site is
translated against the current configuration and proves nothing.

The last two rows are from the framework and the platform rather than
from the emitter, and they are why "run it on the board" means a guest
large enough to fill the code cache and a run long enough to wrap the
counter: `isatest` does neither, and passed throughout both.

**The B extension's 230 checks are the board's only view of its
Thumb-2 lowering.** The architecture suite covers Zba/Zbb/Zbc/Zbs
properly -- and, since they are translated, now covers the translator
too, under `--jit` -- but only on x86-64. So `isatest` holds every one
of them to `tests/guest/bitmanip-expect.py`, a model written from the
specification with unbounded integers, at the inputs where the two
hosts disagree with the guest (a count of zero, an amount of 32, the
sign boundary), with every register aliasing. Thirty-four mutants of
the lowering, its helper, the shared arithmetic and the interpreter
were run against it: every one that changes an answer fails on the
backend it changes. Five pass everywhere, and none of them can change
an answer -- `bexti` and `bext` through an arithmetic shift are still
one bit after the `& 1`, a rotation by `32 - 0` is masked to 0 by both
emitters, `ror` by zero written as `v | v` is `v`, and one was a
mutant of the helper that, as written, could not alter its result.

## Floating point (F and D)

Both are implemented — the 64-bit register file with NaN-boxing,
`fcsr`/`frm`/`fflags`, `mstatus.FS`, all of OP-FP in both widths, the
fused multiply-adds, the loads and stores, and `Zcf` and `Zcd`, which
`C` on RV32 is defined to include alongside F and D.

There is one implementation. **Berkeley SoftFloat is the FP unit** — not
an option, and a missing checkout is a configure error rather than a
fallback. It is the library the RISC-V FP spec was written against, and
the fit is exact rather than convenient: its rounding modes are
numerically identical to `frm` and its exception flags to `fflags`, so
neither needs translating, and its `mulAdd` is a genuine single-rounding
fused multiply-add.

It was once a build option beside a host-FPU path through `<fenv.h>`,
and that path was the default. It passed 172 of 224 F tests: the flags
it could report were the ones the hardware happened to raise, which
differ from RISC-V's rules on the fused multiply-adds and around
subnormals. Worse, the documented way to select SoftFloat named a
variable that did not exist, so the check that would have shown the
difference changed nothing and reported nothing. That history is why
`scripts/check-doc-flags.sh` exists.

The JIT lowers the five IEEE-exact single-precision operations to the
host FPU and sends the rest to the same SoftFloat routines the
interpreter uses; see [jit/floating-point.md](jit/floating-point.md).

**Zcb is implemented and passes 7/7.** It reuses the `funct6=100111` slot that
RV64 spends on `c.subw`/`c.addw`: bits [6:5] select `c.mul` or a group of unary
operations, and the byte/halfword accesses sit in quadrant 0 under `funct3=100`.
Three of the unary ops (`c.sext.b`, `c.zext.h`, `c.sext.h`) expand to Zbb
instructions, which is why the spec makes Zcb depend on Zbb — without it there
would be nothing to expand them into.

## Official RISC-V Architecture Test Suite — 510/510

[`riscv/riscv-arch-test`](https://github.com/riscv/riscv-arch-test), the RVCP
suite governed by RISC-V International. Modern versions are self-checking: the
build runs the **Sail golden model** to compute expected results and bakes them
into each test, which then reports `RVCP-SUMMARY: TEST PASSED/FAILED` and sets
its exit status.

Our device description lives in
[`tests/arch-test/`](../tests/arch-test/rv32cortex-m-rv32) — a UDB
configuration, a Sail model configuration, the `RVMODEL_*` macros and a linker
script — and is version controlled with the emulator rather than inside a
third-party clone. `scripts/run-arch-test.sh` fetches the suite, the Sail model
and the UDB gems, then builds and runs.

Prerequisites beyond the normal toolchain: `uv`, Ruby, and Bundler
(`gem install --user-install bundler`).

**What 510 covers is what the script names.** ACT selects suites by
*directory name*, so a suite nobody names is a suite nobody runs,
whatever the core implements. The total stood at 378 for months, and
that was a statement about thirty directory names:

| | tests | how it came to be named |
|---|---|---|
| the thirty | 378 | |
| Zicond, Zihintpause, Zihintntl, `ZihintntlZca`, Zihpm | 13 | the extensions were added |
| `Zcf`, `Zcd`, `ZcbM`, `ZcbZbb`, seven more PMP directories, `SvZicbo`, `SvPMPZicbo`, two `ExceptionsSv*` | 99 | listing the checkout to find `ZihintntlZca` |
| Zicbop | 6 | claimed -- three in its own directory, and three that had been sitting in `SvZicbo` and `PMPZicbo`, already named, waiting for the description to say the extension was there |
| Zfhmin, ZfhminD, Svinval | 14 | the extensions were added. Sscofpmf, after them, has no directory: [frontend/rv32.md](frontend/rv32.md#the-small-extensions) has the probe that stands in for one |

That last row is both halves of the mechanism in one line. Naming a
directory *offers* its tests; each test's own requirements, checked
against the UDB description, decide whether it is built. A suite can be
named and still be silently short.

The 99 were for things this core had implemented for a long time.
**Thirteen of them failed the first time they ran**, and every one was
a defect in the emulator; they are in the table at the end of this
page. Both groups were confirmed the usual way, by breaking the
emulator and watching exactly the right tests fail.

**A build without PMP is a configuration the matrix checks**
(`host-nopmp`, `-DRV32_EXT_PMP=OFF`). `isatest` and `sv32bench` hung
there the first time it was built: a test relied on a PMP fetch fault to
leave S-mode, and both wrote PMP CSRs that do not exist. The guests take
the option now, as they take `RV32_MISALIGNED`, and without PMP
`isatest` checks instead that reading and writing a PMP CSR is an
illegal instruction.

When the checkout moves, list `tests/rv32i`, `tests/priv` and
`tests/priv/pmp/pmp32` and account for every directory: the comment
above the list in `scripts/run-arch-test.sh` names each one that is
left out and why.

### The default build, and the four suites only it can take

The description above is of an `RV32_MISALIGNED=OFF` core, and the
emulator's default is ON -- picolibc's word-at-a-time `strcmp` reads
`lw` off an odd pointer. So for as long as that default has stood, the
build everybody runs was described by nothing, and `Misalign`,
`MisalignD`, `MisalignF` and `MisalignZca` -- thirteen tests, each
requiring `MISALIGNED_LDST: true` -- could not be offered at all. That
mattered more than the count suggests: the misaligned path had just been
found wrong under paging, by a hand-written test, with nothing in the
suite able to see it.

`scripts/run-arch-test.sh --misaligned` builds the default configuration
into `build/arch-test-host-misaligned` and runs it against a second
description, `rv32cortex-m-rv32-misaligned`, which
`tests/arch-test/derive-misaligned.py` *generates* from the first. The
two differ in one property and agree in every other, and two hand-kept
copies of an 18 KB Sail config would stop agreeing the first time one of
them was edited; the script asserts the match count of every line it
changes, so a base edit that moves one fails there instead of yielding a
description that still says "raises". What it changes:

| | value | because |
|---|---|---|
| `MISALIGNED_LDST` | true; Sail `load_store: None` globally and in every region | loads and stores complete, and the bus hands a device a misaligned access as it is |
| `MISALIGNED_MAX_ATOMICITY_GRANULE_SIZE` | 0 | `mem_wide` splits an access into aligned bus transactions, and per page under Sv32 |
| `MISALIGNED_SPLIT_STRATEGY` | `sequential_bytes` | every part is checked before any is performed, and a fault names the lowest part refused |
| `MISALIGNED_LDST_EXCEPTION_PRIORITY` | high, unchanged | AMOs and LR/SC still raise, and check alignment first; UDB allows high only with a zero granule |

**523/523 on both backends**: the 510 and the thirteen. The thirteen were
then run against the OFF build and all thirteen failed, which is what
says they test the property and not merely run.

Four extensions the core implements have **no suite at all**: Zalasr,
Zawrs, Sscofpmf and Zkt. The first three are held by probes against
the reference models -- [below](#probes-and-the-reference-models) --
and Zkt, a promise about timing, by an examination of every path its
instructions take ([frontend/rv32.md](frontend/rv32.md#profiles)). And
three of the defects the 99 led to are held by no architecture test
either, only by `isatest`: the suite is a floor.

The run is of the suites named and nothing else. It used not to be:
`run_tests.py` executes every ELF under the directory it is given, and
the work directory keeps whatever any earlier run built, so
`--extensions I` -- the `arch-test-I` ctest -- ran 39 tests from a fresh
checkout and 496 after one full run, and its name was a statement about
the history of a directory. The script now hands it a directory of
links to the named suites' ELFs, prints how many the work directory
holds besides, warns about a named suite that built nothing, and fails
if none of them built anything.

## Probes and the reference models

A probe is a short bare-metal program in `tests/arch-test/probes/` that
asks a question no suite asks, and leaves the answers in registers.
`scripts/run-probe.py` builds it, runs it on the emulator and on every
reference model it names that is installed, and compares the registers
it lists:

```sh
./scripts/fetch-spike.sh                              # once: build/spike
./scripts/run-probe.py tests/arch-test/probes/zalasr.S
ctest -L probe                                        # all of them, both backends
```

| probe | asks | Sail | Spike |
|---|---|---|---|
| `zawrs.S` | WRS.NTO and WRS.STO in M and below M under TW, with and without a reservation | agrees | differs on one case, permitted |
| `zalasr.S` | every load-acquire and store-release, sign extension, misaligned, unmapped, the eight reserved encodings, an SC after a store-release | has no Zalasr | differs on one register, permitted |
| `sscofpmf.S` | which bits of `mhpmevent3h` exist, `mideleg`, `sie`, `scountovf` and `sip` from S, STI against LCOFI | agrees | agrees |
| `sstvala.S` | `stval` for 23 traps from S to S under Sv32: 16- and 32-bit illegal instructions, ones illegal by FS, TVM, TW, TSR or `mcounteren`, page and access faults on fetch, load and store, an instruction straddling pages, misaligned LR and AMO, an S-mode trigger | agrees but for two, permitted: no Sdtrig, and WFI completes | agrees |
| `umode.S` | every privileged instruction from U-mode with TW, TSR and TVM clear | agrees | agrees |
| `pmpstraddle.S` | an M-mode doubleword half inside an unlocked PMP entry, and the same entry locked | agrees | agrees |
| `sv32ppn.S` | a leaf whose PPN reaches past 4 GiB -- PTE bit 31 and bit 30, a megapage, a pointer to a table there -- and a table inside the CLINT | agrees, but for the CLINT, permitted: a PMA, and Sail's walk refuses MMIO | agrees |
| `sdtrig.S` | when a breakpoint trigger may match: M with MIE clear and set, S with breakpoints to M or to S and SIE clear or set, U | has no Sdtrig | agrees |
| `sdtrig-action.S` | which of `mcontrol`'s actions are kept: 0 and the trace actions 2, 3 and 4; 1 (debug mode, without `dmode`) and 5-15 read 0 | has no Sdtrig | agrees |

**Two models, because one reading is not a check.** Sail is the suite's
golden model and does not have everything this core implements: Zalasr
is in neither 0.13.1, 0.15 nor the 2026-10-12 nightly. Spike
(riscv-isa-sim, BSD-3-Clause) has it, and where both have an extension
they can disagree with each other -- on Zawrs they do. Neither is in the
tree: Sail comes from `run-arch-test.sh`, Spike from
`scripts/fetch-spike.sh` at a pinned commit, both into `build/`. This
project takes nothing from GPL code, even as an oracle; Spike is not
GPL.

**A difference the specification allows is declared, not hidden.** Each
probe lists them (`probe-permitted:`) with the reason, and the runner
prints them and passes. Three so far are cases the specification
leaves to the implementation: whether an SC fails after the hart's own
store to the reserved word, and how long a `wrs.nto` or a WFI below M
may take before TW makes it illegal. The fourth is a model lacking the
extension: Sail has no Sdtrig. Anything else that differs fails.

**The two newest found four defects on their first run** -- MRET
executing in S-mode and U-mode, WFI parking the hart from U-mode, a
16-bit instruction's illegal trap naming its 32-bit expansion, and
triggers matching only on their `m` bit
([frontend/rv32.md](frontend/rv32.md#profiles)). Both suites passed
with all four in place.

**A model's configuration is part of its answer**, as this page already
says of `sail.json`. Spike makes `mcounteren`'s counter bits writable
only when Zicntr and Zihpm are in its `--isa`; without them S-mode's
`scountovf` read 0 there and 0x80 here, which looked like a defect in
either until Spike's CSR mask was read. Each probe names Spike's ISA.

The ctest entries skip -- not pass -- when no model the probe names is
installed: a probe with nothing to compare against has said nothing.

## riscv-tests — 77/77

The older Berkeley suite: `rv32ui`, `rv32um`, `rv32ua`, `rv32uc` and `rv32mi`.
All of it passes, none skipped — `rv32mi/pmpaddr` once PMP was implemented,
and `rv32mi/breakpoint` once Sdtrig was.

**From 2026-09-16 to 2026-10-16, 64 of the 77 could not fail.** The
tests end with an `ecall` carrying the verdict, and the `rv32u*` ones make
it from U-mode. 1babe4e made the runner's exit call M-mode only, so a
Linux process's `write(2)` reaches its kernel -- and from then on those
`ecall`s trapped to the tests' own handler, which writes the verdict to
`tohost` and loops: the suite's own protocol, which this emulator does not
watch. The run went to the cap, a capped run exits 0, and a failing test
loops in the same place with a different value. With `ADD` broken, the
script reported `rv32ui` 42 of 42.

`run-riscv-tests.sh` reads the verdict where the test leaves it now: a run
at the cap must be parked in `write_tohost`, and `gp` is what it wrote --
1 for a pass, `(sub-test << 1) | 1` for a failure, the code the `ecall`
would have carried. Anywhere else at the cap is a hang. Against the same
broken `ADD`: 15 failures, `add` at sub-test 8 among them. 77 of 77
interpreted and under the JIT, and through `scripts/emu-board` over the
host's link.

It has no `rv32uf`, so it contributes nothing to FP coverage; that comes
entirely from arch-test's `F` family. Two of its tests are load-bearing in a
way the count hides: `rv32mi/csr` fails on purpose when the runner's `-march`
disagrees with what `misa` advertises, and `rv32mi/breakpoint` is the single
test standing between the default build and the 29% interpreter gain that
compiling Sdtrig out would give.

## Bugs these suites caught

Worth recording, because each was a genuine defect:

| Found by | Defect |
|---|---|
| unit test vs. assembler ground truth | `C.ADDI4SPN` took its destination register from bits `[9:7]` instead of `[4:2]`, corrupting every guest stack-frame address computation |
| `riscv-tests` `instret_overflow` | a CSR write to `minstret` must *replace* that instruction's increment, not be followed by it |
| `riscv-arch-test` `Zicntr` | the Sail config declared a clock tick every 100 instructions while the emulator ticks every instruction |
| `riscv-arch-test` `Zacas` | the Sail config declared `atomic_support: AMOArithmetic` on guest RAM, so the golden model **trapped** on `amocas` and baked trap-derived values into the signatures — three sessions were spent looking for an emulator bug that was never there |
| `riscv-tests` `rv32mi/csr` | the suite was built without F while `misa` advertised it. The test detects exactly that mismatch and fails on purpose; the emulator was correct and the runner's `-march` was not |
| hardware `isatest` | the JIT's inlined store wrote guest RAM without consulting PMP, so a protected region was writable under the JIT and not under the interpreter |
| `riscv-arch-test` `PMPSm`, under `--jit` | **the optimiser deleted a load nothing read.** A load whose destination was overwritten later in the block was never executed: no fault, and on a device no read -- `(void)UART->DR;` did nothing. Passed interpreted, failed translated; reproduced on the F746, where an APLIC claim discarded that way left the interrupt pending |
| `riscv-arch-test` `PMPSm` | `pmpaddr` stored 32 bits where a 32-bit bus allows 30, so it reported a boundary nothing could reach |
| `riscv-arch-test` `PMPF`, `PMPZca` | `fld`/`fsd` are two word accesses, each aligned, so a double at an address 4 mod 8 never raised address-misaligned on a core built to report it |
| `riscv-arch-test` `ExceptionsSvZalrsc` | a failing `sc.w` returned "reservation lost" for an address with no memory behind it, where any store reports an access fault |
| `riscv-arch-test` `SvZicbo`, `PMPZicbo` | cbo.clean, cbo.flush and cbo.inval took the guest's *virtual* address straight to the bus, and were not checked against PMP |
| guest `isatest`, written to hold the above | `menvcfg` and `senvcfg` were stored, read back, and consulted by nothing: every cache-block operation ran at every privilege |

### What the second backend found in the first runner

`rv32mi/scall` and `rv32ui/ma_data` hung under `--jit`, and the bug was
not in the translator: it was in the host runner's instruction cap, which
had been correct for as long as there was only one backend.

The runner sized each slice as `max_insn - total`. A backend may retire
*more* than the budget it was given — the JIT executes whole translated
blocks and can only stop between them, so the last one overshoots. `total`
then passes `max_insn`, the unsigned subtraction goes below zero into a
very large number, the budget never reaches zero, and the loop never ends.
The guest kept running perfectly; the cap simply stopped existing.

The interpreter retires one instruction at a time and lands exactly on the
cap, which is why this was invisible for the entire life of the project.
It is only reachable by the two tests that *rely* on the cap to terminate
— they spin in `write_tohost` by design — and only with a backend that
retires in blocks. The ARM firmware's loop is unaffected: it runs a fixed
slice with no cap, so there is no subtraction to underflow.

### What the Sv32 tests found

Declaring Sv32 built 37 more tests than S-mode alone, and getting them to
pass took two config fixes and three code fixes. The config half is worth
recording because both entries were *correct* before paging existed:

| `sail.json` field | was | why it had to move |
|---|---|---|
| `supports_pte_read` on guest RAM | `false` | a page table lives in ordinary RAM. With it false the golden model fails the PTE *read*, reports an access fault where the architecture calls for a page fault, and bakes that into the signature |
| `xtval_nonzero.*_page_fault` | `false` | the three page-fault causes report the faulting virtual address, and the UDB config already said so — the two models have to agree |

Both are the same shape as the `Zacas` row above: a value that described
"this cannot happen" outlived the thing that made it true.

The code half was three genuine gaps, none of them reachable before there
was a page table: non-leaf PTEs did not reject the reserved `D`/`A`/`U`
bits, a PMP-denied PTE read reported a *load* access fault rather than one
matching the access that caused the walk, and `menvcfg`/`menvcfgh` were
not implemented at all — so the framework's prolog took an
illegal-instruction trap the reference did not, and every later signature
disagreed about the privilege it was in.

The RVC expansion table in [`tests/unit/test_decode.c`](../tests/unit/test_decode.c)
is assembler-derived, not hand-computed: each entry was produced by assembling
the compressed form and its 32-bit equivalent and reading both back with
`objdump`.

---
