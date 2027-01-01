# Build gates

Every compile-time switch, what it selects, and which of them can be
combined. The recipes themselves are in [README.md](README.md); this file
is about the *gates* — what exists, what is derived from what, and which
combinations are checked.

**`scripts/build-matrix.sh` builds every combination that is supposed to
work.** Run it before believing a change is portable. It exists because
two configurations had stopped compiling and nothing said so, which is the
fourth time this project has found a capability broken by being behind a
flag nobody set.

```sh
scripts/build-matrix.sh --list     # the table, and what each row covers
scripts/build-matrix.sh            # build all of it
scripts/build-matrix.sh --test     # and run ctest where there is one
scripts/build-matrix.sh host       # just the host rows
scripts/build-matrix.sh f746-g4    # one row
```

Each row is configured **from a fresh cache** every time: its directory
is reused so a rerun is incremental, but `CMakeCache.txt` is removed
first. A reused cache keeps every computed default from whichever tree
first wrote it, and `host-both` -- the row called "the default" -- had
carried a region table sized before G4MH was counted, so it could not
start a G4MH guest while all its tests passed.

More than one guest frontend in a host runner means a flat image runs as
the *default* frontend unless it is named: a `.bin` carries no
architecture. Tests that run one name theirs (`--frontend armv7m`), and
`host-all` builds all four together to keep them honest.

## The three axes

They are independent, and that is the point of the layout: `src/emu/` has
no platform *and no ISA* in it, so a frontend and a platform meet only at
`emu_cpu_ops_t`.

| axis | question | option |
|---|---|---|
| platform | where the emulator runs | `EMU_PLATFORM=host\|stm32f446\|stm32f746\|stm32n6\|rp2350` |
| guest | which ISA it emulates | `EMU_GUEST_ARCH_{RV32,G4MH,PPC,ARMV7M,ARMV8M,ARMV8M_TZ,ARMV81M,ARMV81M_TZ,M68K}` |
| backend | how it executes | `EMU_JIT=ON\|OFF`, and `--jit` on the host runner |

More than one guest may be on at once; the host runner picks with
`--frontend` or from the ELF header, and a flat image runs as the first
compiled in -- RV32 -- unless `--frontend` names another. **On the host
all five are on by default**; firmware builds RV32 alone, because a
frontend costs flash only when it is on. The defaults apply to a fresh
build directory: an existing one keeps what its cache says.

Compiling a frontend in costs the others nothing measurable now: the
RV32 interpreter is 65.30M host instructions on CoreMark with all four,
against 65.15M alone. It was 69.15M -- 6.1% -- until the bus stopped
testing the guest's byte order on every access, which it did whenever
PowerPC was compiled in; see `emu_bus_t::fetch_be_base`.

**Every platform runs under FreeRTOS**, which is not an option: the
runner is a task and so is each further emulated core
([docs/os.md](docs/os.md)). The kernel is fetched at configure time, as
SoftFloat is -- `FREERTOS_KERNEL_TAG` (`V11.1.0`) into
`FREERTOS_KERNEL_DIR`, a configure error if it cannot be -- and the port
follows `EMU_PLATFORM`. How many cores get a task, and so a stack, is
derived: the largest of `G4MH_PE_COUNT`, `PPC_CORE_COUNT`,
`RV32_HART_COUNT` and `ARMV7M_CORE_COUNT` for the frontends compiled in.

On a host, `EMU_OS_SMP` runs a multicore guest's cores **in parallel**:
it selects the SMP port in `src/platform/host/freertos_smp`, with one
FreeRTOS core per emulated core, and defines `EMU_SMP` for the
emulator. It defaults ON only for a G4MH build with `G4MH_PE_COUNT > 1`
-- a build someone configured for several cores -- and OFF otherwise,
PowerPC's default two cores included, because the SMP port makes the
JIT's state per thread for every frontend in the runner and that costs
RV32 under the JIT about 2% ([docs/frontend/ppc.md](docs/frontend/ppc.md#two-cores)).

On the RP2350 the same option puts an emulated core on each of its two
([docs/os.md](docs/os.md#on-the-rp2350s-two-cores)), for a frontend built for
exactly two: `-DEMU_OS_SMP=ON -DEMU_GUEST_CORES=2` with `RV32_HART_COUNT`,
`G4MH_PE_COUNT`, `PPC_CORE_COUNT` or `ARMV7M_CORE_COUNT` at 2.
OFF builds the kernel's single-core POSIX port, where the cores run as
tasks one after the other; `--serial` gets the same reproducible
round-robin from an SMP binary at run time.

## The JIT gates, and why there is only one answer

This is the part that went wrong, so it is written out in full. There are
**two questions and one derived answer**:

| macro | set by | means |
|---|---|---|
| `EMU_JIT` | CMake option | was a JIT *asked for* |
| `EMU_JIT_REQUESTED` | CMake, from `EMU_JIT` | the same, visible to the preprocessor |
| `EMU_HOST_JIT_X86_64` | `emu_jit.h`, from the compiler **and** the request | this build can emit x86-64 |
| `EMU_HOST_JIT_THUMB2` | `emu_jit.h`, likewise | this build can emit Thumb-2 |
| `EMU_HAVE_JIT` | `emu_jit.h` | **is there a JIT** — the one thing to test |

**Test `EMU_HAVE_JIT`.** The host macros exist to select *which* emitter
compiles; nothing else should be spelling out the disjunction.

There used to be five more names — `RV_ENABLE_JIT`, `RV_JIT_X86_64`,
`RV_JIT_THUMB2`, `EMU_IR_JIT_ON_THUMB2` and `G4MH_HAVE_JIT` — each defined
in a different header from a slightly different premise. Two of them were keyed on the
*host alone*, ignoring the request, so `-DEMU_JIT=OFF` still declared a
backend that nothing compiled. `f746-rv32-nojit` and `host-nojit` both
failed to build, for months, because nobody built them.

What a JIT-off build must not contain follows from that, and CMake now
enforces it: each frontend's `<isa>_ir.c` is its IR *translator* and
calls `emu_ir_can_lower`, which only a backend lowering file defines — so
all four are listed under `if(EMU_JIT)`.

**Building a configuration is not running it.** The firmware passed
`--jit` to its own argument parser unconditionally, and that parser
refuses `--jit` in a build without one: every `-DEMU_JIT=OFF` image
built, linked, and hard-faulted before its console existed. The matrix
row for that configuration had been green since it was added.

## Per guest

### RV32 — `EMU_GUEST_ARCH_RV32`

The reference frontend: three external models disagree with it
(riscv-arch-test, the Berkeley suite, Sail).

| gate | default | notes |
|---|---|---|
| `RV32_EXT_M/A/C/F/D` | ON | `D` requires `F`; `F` forces `Zcf` |
| `RV32_EXT_ZBA/ZBB/ZBC/ZBS` | ON | bit manipulation |
| `RV32_EXT_ZCB` | ON | in the *emulator* it is a small win; in guest **codegen** it costs ~9% |
| `RV_EXT_ZICOND`, `RV_EXT_ZIHPM`, `RV_EXT_ZALASR`, `RV_EXT_ZAWRS`, `RV_EXT_ZACAS` | 1 | **header gates, not CMake options** -- `include/rv32/rv_config.h`; override with a compile definition. Zalasr and Zawrs follow `A`, Zihpm follows Zicntr, and each `#error`s without it. Zihintpause and Zihintntl have no gate: there is nothing to switch off |
| `RV32_HART_COUNT` | 4 on a host, 1 on a board | the harts a run *may* have; `--cores N`, or a firmware's `EMU_GUEST_CORES`, is how many it has, one without it ([docs/frontend/rv32.md](docs/frontend/rv32.md#more-than-one-hart)) |
| `EMU_GUEST_PART` | none | a board's `--part`: the microcontroller its guest's core is in. `rp2350` with `armv8m-tz` alone ([docs/frontend/armv8m-tz.md](docs/frontend/armv8m-tz.md#the-rp2350s-own-unit)) |
| `RV32_EXT_PMP`, `RV32_EXT_SDTRIG` | ON | both are free until a guest arms them, and both are on the fetch path — measure the interpreter after touching either |
| `RV32_ENABLE_DISASM` | | the disassembler is **not** a decoder; it lags |
| `RV32_INTERP_IN_RAM` | OFF | measured *slower* on the F446 |
| `RV32_LAZY_IRQ` | ON | |
| `EMU_JIT_BYTE_STATS` | OFF | measurement scaffolding: emitted bytes per IR operation, summed over every translation and printed after the run -- on a board too, because the code cache is the guest's RAM |
| `EMU_PAIR_STATS` | OFF | measurement scaffolding: executed instructions **by kind** and adjacent executed pairs, any frontend; on RV32 also by extension. It counts what the interpreter executes, so under `--jit` it is exactly what the translator declines -- which is the question that picks what to lower next |

### G4MH — `EMU_GUEST_ARCH_G4MH`

**No reference model.** Hand-written unit tests, CC-RH as a second
*encoder*, and a compiled guest. Nothing will tell you an *answer* is
wrong.

| gate | default | notes |
|---|---|---|
| `G4MH_EXT_FPU` | | single and double, on SoftFloat |
| `G4MH_EXT_MPU` | ON | not an option a real part omits |
| `G4MH_MPU_ENTRIES` | 32 | the out-of-range guard is **unreachable at 32**: MPIDX is five bits. Build 8 to exercise it |
| `G4MH_PE_COUNT` | 1 | `> 1` was untested for years and the first run found three defects |
| `EMU_OS_SMP` | ON when `G4MH_PE_COUNT > 1` on a host | the PEs run in parallel, on a host ([docs/os.md](docs/os.md#smp-on-the-host)) or an RP2350. OFF, or `--serial` at run time, for the reproducible round-robin |
| `G4MH_CRAM_KIB`, `G4MH_LRAM_KIB` | 128, 64 on a host; 32, 16 on a board | **per PE for LRAM.** See below |

**The RAM arithmetic is what breaks the firmware.** 128 KiB of cluster
RAM plus 64 KiB of local RAM *per PE* is 320 KiB at three PEs — the
F746's entire memory, with nothing left for the emulator. The link fails
with `cannot move location counter backwards`, which names the symptom
and not the cause. The 3-PE matrix row therefore carries
`-DG4MH_CRAM_KIB=64 -DG4MH_LRAM_KIB=16`.

**On a board they default to 32 and 16 KiB**, which is what makes room
for a G4MH build's code cache: on the F746 the guest gets 144 KiB and
G4MH CoreMark runs 1.72x faster than at 128/64 with a 32 KB cache. The
cost is architectural room for a U2B6 program that keeps its data in
cluster or local RAM; the guests in this tree keep theirs in guest RAM.

`EMU_MAX_REGIONS` is computed from `G4MH_PE_COUNT` — it must be, and a
design note asking a maintainer to raise it by hand is a constant that
does not get raised.

### PowerPC e200z7 — `EMU_GUEST_ARCH_PPC`

**Big-endian**, the only one here. See the note by `EMU_BUS_ORDER` in
`emu_bus.h` for which region kinds that does *not* apply to.
**No hardware reference**: binutils, a Python model and exact rational
arithmetic stand in for one ([docs/frontend/ppc.md](docs/frontend/ppc.md)).

| gate | default | notes |
|---|---|---|
| `PPC_GUEST` | `alu` | the guest a firmware embeds: `alu`, `sys`, `coremark`, `crypto`. Embedded as an ELF, because the encoding (VLE or Book E) is a flag on its segment |
| `PPC_ENABLE_DISASM` | ON | checked against binutils, both directions |
| `PPC_CORE_COUNT` | 2 | the MPC5675K's two cores; core 1 is held until the guest writes the SSCM's key sequence, so a guest that never does runs on core 0 alone. 1 removes the SSCM and the JIT's store guard. Parallel on a host only with `-DEMU_OS_SMP=ON` ([docs/frontend/ppc.md](docs/frontend/ppc.md#two-cores)) |

Needs SoftFloat, as every frontend with an FP unit does. Blocks are
capped at 16 guest instructions when the host is Thumb-2 and 64
otherwise; that is in `ppc_ir.c`, with the measurements.

### ARMv7-M — `EMU_GUEST_ARCH_ARMV7M`

A Cortex-M guest on a Cortex-M host, **checked against a Cortex-M7**:
`tests/armv7m-diff/` runs the same programs on the Nucleo-F746ZG and on
the emulator.

| gate | default | notes |
|---|---|---|
| `ARMV7M_ENABLE_DISASM` | ON | tested by assembling what it prints |
| `ARMV7M_COREMARK_ITERATIONS` | 40 | its own count, not `COREMARK_ITERATIONS` |
| `ARMV7M_CORE_COUNT` | 2 on a host, 1 on a board | every Cortex-M's: the second is there with `--cores 2`, and waits in the RP2350's boot ROM ([docs/frontend/armv7m.md](docs/frontend/armv7m.md#two-cores)) |

`EMU_GUEST_ARCH_ARMV8M` (a Cortex-M33), `EMU_GUEST_ARCH_ARMV8M_TZ` (the same
with TrustZone), `EMU_GUEST_ARCH_ARMV81M` (a Cortex-M55) and
`EMU_GUEST_ARCH_ARMV81M_TZ` (that with TrustZone) build the same
sources as a frontend each, alone or together, and take the same two gates.
A firmware's guest is `ARMV7M_GUEST`, `ARMV8M_GUEST` or `ARMV81M_GUEST`.

## Per platform

| platform | needs | notes |
|---|---|---|
| `host` | — | x86-64 Linux; the JIT emits x86-64 |
| `stm32f446` | `-DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake` | Cortex-M4: **no caches**, no DWT software lock |
| `stm32f746` | the same | Cortex-M7: caches and a DWT lock, both of which the JIT depends on |
| `stm32n6` | the same | Cortex-M55, Armv8.1-M: no internal flash, and megabytes of guest RAM |
| `rp2350` | the same | Cortex-M33: no vendor HAL -- the Pico SDK's headers are fetched, or `-DPICO_SDK_DIR=` a checkout -- and no network |

The toolchain file is not optional for any firmware platform, and
CMake's error for its absence names the option rather than the cause — so
a first configure without it leaves a *poisoned* build directory that
keeps failing after the option is added. Delete the directory.

Whether the part has caches cannot be derived — both `-mcpu=cortex-m4`
and `-mcpu=cortex-m7` define `__ARM_ARCH_7EM__` — so it is not a flag at
all: `board_sync_icache` is weak and a no-op, and the F746 overrides it
with the real clean-to-PoU and I-cache invalidate. There *was* a flag,
`RV_ARM_HAS_CACHES`, and it outlived the code it gated: the hand-written
Thumb-2 backend that read it was removed, its replacement shipped with no
cache maintenance at all, and the flag stayed defined and unread. Grep
for the readers of a flag, not for the flag.

## Shared

| gate | default | notes |
|---|---|---|
| `EMU_JIT` | ON, except the F446 with G4MH or with the network | G4MH there has room for a 12 KB cache at most, which loses to the interpreter: CoreMark 204.4 against 143.6 host cycles an instruction. With the network the JIT leaves its guest 760 bytes of RAM, and without it 84 KiB |
| `EMU_ENABLE_TRACE` | OFF | per-instruction hook. **Read pc deltas, not the disassembly** |
| `EMU_ENABLE_STATS` | ON | `xlat`/`interp` — read the ratio before believing a pass |
| `EMU_JIT_CODE_BYTES` | on the F746 65536, or 98304 with PowerPC or ARMv7-M compiled in (65536 again with G4MH); 131072 on the N6; 32768 elsewhere | the code cache on a microcontroller. A threshold, not a dial: below a guest's translated working set the JIT is **slower** than the interpreter -- RV32 CoreMark on the F746 is 107.0 host cycles an instruction at 32 KB and 14.55 at 64 KB against 102.3 interpreted, and PowerPC CoreMark, which does not fit 64 KB, is 148.4 there and 53.6 at 96 KB — [docs/jit/tuning.md](docs/jit/tuning.md) |
| `EMU_HOT_TEXT_SECTION` | `.itcm` on the F746 and the N6 | where the dispatch path lives; ITCM is uncached and zero-wait. Worth 8% on the F746 at 96 KB |
| `EMU_INTERP_TEXT_SECTION` | `.itcm` on the F746 | where an interpreter's run loop lives -- ARMv7-M's so far. 11-17% on the F746, and 4.8% *slower* on the N6, which is why it is a separate option |
| `EMU_MAX_INSN` | 100000000 | boards: stop a guest after this many instructions; 0 never does, for a run past the 19.9 s counter wrap |
| `EMU_JIT_HOT_THRESHOLD` | 1 | misses before a pc is translated; until then it is interpreted. `--jit-hot N` per run on the host. **Nothing measured gains from more than 1** — [docs/jit/tuning.md](docs/jit/tuning.md) |
| `EMU_JIT_LOOP_CAP` | 128 | interrupt-latency knob. CoreMark **cannot observe it** |
| `EMU_LAYOUT_PAD`, `EMU_LAYOUT_PAD_BSS`, `EMU_LAYOUT_PAD_RAM` | 0 | F746 only, instruments: move all of `.text`, everything in `.bss` after `.dtcm` (the JIT's buffer and tables, the frontend's state, guest RAM), or guest RAM alone, by N bytes and change nothing else — so a figure that moves with them is layout |
| `EMU_PC_PROFILE` | 0 | F746 only: keep N interrupted pcs from the 1 kHz tick and print them after the run, to say which host code is hot |
| `EMU_JIT_DIFF` | OFF | checks each block against the IR interpreter — and see its `diff_declined` counter before trusting silence |
| `EMU_NET` | ON on the F746 | lwIP over PPP or SLIP: telnet, gdb, TFTP. **The UART stops being a console** |
| `EMU_NATIVE_COREMARK` | OFF | CoreMark natively on the ARM, for the baseline |

**Four JIT options are gone**: `EMU_JIT_LOOP_CHAIN`,
`EMU_JIT_INLINE_PERIPH`, `EMU_JIT_ELIDE_LD` and `EMU_JIT_ELIDE_ST`. They
configured the hand-written Thumb-2 translator, and for as long as the IR
backends have existed they were declared, forwarded and defaulted — and
read by nothing. Setting one changed no byte of the build. The audit that
found them is one loop: for every option, grep for a reader of the macro
it becomes.

## Cache variables outlive the tree

`EMU_JIT_CODE_BYTES`, `RV_GUEST_MARCH` and `COREMARK_ITERATIONS` are all
cache variables, and every performance figure in this repository was once
measured with a 48 KB code cache inherited from an old build directory
while the declared default was 12 KB. `rm -rf build/` changed the numbers
by 68% with no code change. **Before quoting a measurement, check
`CMakeCache.txt` for what actually built it.**
