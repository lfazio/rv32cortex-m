#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# build-matrix.sh - configure and build every configuration that is
# supposed to work, because the ones nobody builds do not.
#
#   scripts/build-matrix.sh              # every configuration
#   scripts/build-matrix.sh host         # only the host ones
#   scripts/build-matrix.sh f746         # only the firmware ones
#   scripts/build-matrix.sh --list       # print the table and stop
#   scripts/build-matrix.sh --test       # also run ctest where there is one
#   scripts/build-matrix.sh --board      # ...and drive the board's link
#
# `--board` needs an F746 attached with scripts/ppp-up.sh already running,
# because bringing PPP up needs root and a check that asks for a password
# does not get run. Without it the f746-net row builds like any other --
# which is what it did for months while the whole EMU_NET path was
# broken.
#
# Why this exists
# ---------------
# `-DEMU_JIT=OFF` on the F746 had not compiled since the IR backend
# landed: `EMU_IR_JIT_ON_THUMB2` was defined unconditionally while
# `RV_ENABLE_JIT` followed `EMU_JIT`, so the JIT source was compiled into
# a build that had asked for no JIT and referred to a type that build
# removes. Nothing noticed, because nothing built it.
#
# That is the fourth capability in this project found broken by being
# behind a flag or a count nobody set -- VLE mode, the IMR register, the
# RISC-V JIT off ARM, `PE_COUNT > 1`. CLAUDE.md's rule is to build the
# other value or accept that it does not work; this is the "build the
# other value" half, and it is cheap: the whole matrix is a few minutes.
#
# **The 3-PE firmware row carries explicit RAM sizes and must.** The
# defaults are 128 KiB of cluster RAM plus 64 KiB of local RAM *per PE*,
# which at three PEs is 320 KiB -- the F746's entire memory, with nothing
# left for the emulator itself. The link fails with "cannot move location
# counter backwards", which names the symptom and not the arithmetic. The
# guest memory map is a build setting for exactly this reason; see
# docs/memory.md.
#
# **A row that repeats a default tests nothing.** `f746-net` passed
# `-DEMU_NET=ON`, which is already the F746's default -- so it built the
# same configuration as `f746-rv32` while `EMU_NET=OFF` went untested,
# which is the exact failure this script exists to catch, in this script.
# Where an option has a default, the row states the *other* value.
#
# Each row is a *reason*, not a permutation. The axes multiply out to
# far more than this, and building all of them would take long enough
# that it would stop being run -- which is the failure mode this is
# trying to fix. Add a row when a configuration has something only it
# can break.

set -eu

cd "$(dirname "$0")/.."

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
filter=all
run_tests=0
run_board=0

#
# A real loop, and it **rejects what it does not know**.
#
# This was `filter=${1:-all}` plus a test for "--test", so any second
# argument was silently ignored: `--test --board` ran the tests, skipped
# the board entirely, and printed `f746-net  ok` -- a row reporting
# success for work it had not done, which is the exact failure that row
# was added to prevent. An option a script quietly drops is worse than one
# it does not have.
#
while [ $# -gt 0 ]; do
    case "$1" in
    --test)  run_tests=1; shift ;;
    --board) run_board=1; shift ;;
    --list)  filter=--list; shift ;;
    -h|--help) sed -n '3,14p' "$0"; exit 0 ;;
    -*) echo "build-matrix: unknown option: $1" >&2; exit 2 ;;
    *)  filter=$1; shift ;;
    esac
done

#
# name | platform | cmake options | what only this one covers
#
# Keep the RV32 and G4MH single-frontend rows: the contract check in
# CLAUDE.md is that a G4MH-only firmware links, and that has been broken
# twice by RV32-only assumptions.
#
matrix='
host-both|host|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=ON -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF|RV32 and G4MH, JIT, ctest -- the default until every frontend was
host-nojit|host|-DEMU_JIT=OFF|interpreter only; where a fetch-path cost lands
host-g4-x3|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF -DG4MH_PE_COUNT=3 -DEMU_OS_SMP=ON|multicore, in parallel (EMU_OS_SMP); PE_COUNT>1 was untested for years
host-g4-x3-coop|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF -DG4MH_PE_COUNT=3 -DEMU_OS_SMP=OFF|multicore on the single-core FreeRTOS port: the cooperative round and its order assertion
host-g4-mpu8|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF -DG4MH_MPU_ENTRIES=8|the MPU out-of-range guard is unreachable at 32
host-g4-nofxu|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF -DG4MH_EXT_FXU=OFF|the other value of the FXU: CU1 fixed on every PE, its encodings RIE, no vector registers in the core
host-g4-nofpu|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF -DG4MH_EXT_FPU=OFF|the other value of the FPU, which takes the FXU with it: g4mh_fp.c compiled to nothing
host-ppc|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=ON -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF|big-endian frontend, alone: its two cores as tasks on the single-core port, one block table for both, the order assertion of each round
host-ppc-smp|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=ON -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF -DEMU_OS_SMP=ON|the two PowerPC cores **in parallel**, which only this row does: the compare-and-swap in stwcx., a block table each
host-ppc-1core|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=ON -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF -DPPC_CORE_COUNT=1|**the other value**: one e200z7, no SIU, the inlined stores unguarded
host-ppc-spe2|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=ON -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF -DPPC_SPE2=ON|**the other core**: the e200z760n3 with SPE 2.1 in place of the e200z759n3 and its 1.1, its 792 instructions against the manual and against binutils
host-armv7m|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=ON -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF|the Cortex-M guest alone: its SoftFloat build, the SCS, the guests in tests/guest/armv7m
host-armv6m|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=ON -DEMU_GUEST_ARCH_M68K=OFF|the Cortex-M0+ alone: no FPU, no Thumb-2 to decode, and which core it is a constant
host-armv6m-1core|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=ON -DEMU_GUEST_ARCH_M68K=OFF -DARMV7M_CORE_COUNT=1|**the other value** of the Cortex-M core count, which is every board
host-armv8m|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=ON -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF|the Cortex-M33 alone, where which core it is is a constant and not a field
host-armv8m-tz|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=ON -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF|the Cortex-M33 with TrustZone alone: two states, and which core it is a constant
host-armv8m-tz-smp|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=ON -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF -DEMU_OS_SMP=ON|**two Cortex-M33 as threads of the host**: their monitor, their lines and their code under a race
host-armv81m|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=ON -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF|the Cortex-M55 alone, its vectors through the IR on both sides of its answers
host-armv81m-tz|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=ON -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF|the Cortex-M55 with TrustZone alone: both of what the M33 and the M55 rows are for
host-m68k|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=ON -DEMU_JIT=OFF -DEMU_ENABLE_TRACE=ON -DCMAKE_BUILD_TYPE=Debug|the 68000 alone, and **the Debug build**, which no row was: without LTO to drop it, emu_ir.c kept a call of the backend no EMU_JIT=OFF build has, and no frontend linked. Tracing on, for the hook its unit test asks
host-m68k-board|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=ON -DCMAKE_C_FLAGS=-DM68K_BOARD_CODE=1|**the 68000 translator as a board has it**: rewritten code tracked by lines of 16 bytes and one window of RAM, not by words and a table of pages, held here by the same tests
host-sdl|host|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=ON -DEMU_SDL=ON|**the window and the sound** (SDL3), which no row built: SDL kept Ctrl-C for itself and nothing but a kill ended a guest under a window
host-all|host||**the default**, every frontend in one runner, with no -D naming any: a flat image runs as the default unless its test names the frontend, which 20 tests did not; and gdb-check reaches all four here
host-trace|host|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=ON -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF -DEMU_ENABLE_TRACE=ON -DEMU_JIT=OFF|the trace build, which is how pc deltas get read. RV32 and G4MH, as it always was: a trace line lands between every two bytes of guest output, which splits the OKAAA armv7m-hello looks for
host-nopmp|host|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF -DRV32_EXT_PMP=OFF|PMP compiled out: an absent CSR once read as success here unseen, and isatest hung -- it now tests that the PMP CSRs trap instead
host-rv32-small|host|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF -DRV32_EXT_F=OFF -DRV32_EXT_D=OFF -DRV32_EXT_SDTRIG=OFF -DRV32_ETRACE_DATA=ON -DRV32_HART_COUNT=1 -DEMU_VIRTIO=OFF|**a hart without F, D or triggers**, its data trace on: amocas.d moves eight bytes without D, and three things of the data trace were wrong in builds like this one, which nothing made -- and with one hart, which is every board: the default elsewhere is four, and their tests are skipped here; and **no virtio device**, which no build had ever been without: the link failed
host-rv32-smp|host|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_GUEST_ARCH_PPC=OFF -DEMU_GUEST_ARCH_ARMV7M=OFF -DEMU_GUEST_ARCH_ARMV8M=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=OFF -DEMU_GUEST_ARCH_ARMV81M=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=OFF -DEMU_GUEST_ARCH_ARMV6M=OFF -DEMU_GUEST_ARCH_M68K=OFF -DEMU_OS_SMP=ON|**four harts at once**, a thread and a code cache each: the reservations under a lock, SC and the AMOs as the host has them
host-pairs|host|-DEMU_PAIR_STATS=ON|the instruction histograms of every frontend -- the instrument that names what a JIT still interprets, and a build option no other row turned on
host-fuzz|host|-DEMU_FUZZ=ON -DCMAKE_C_COMPILER=clang|**every fuzzer, linked**: fuzz-floppy had not been able to since a function that it stands in for was given a neighbour, and nobody had asked for that one; under --test, what ctest has of them, their short runs and the inputs kept
host-bytes|host|-DEMU_JIT_BYTE_STATS=ON|the emitted bytes per IR operation and what a new block shares with the resident ones -- an instrument nothing else builds
host-evict|host|-DCMAKE_C_FLAGS=-DEMU_HOST_JIT_CODE_BYTES=262144u|**compaction on the host**: a 256 KB code buffer, so blocks are evicted and moved under every JIT test -- at the 64 MB default nothing compacts, and the first version of the x86-64 memory stubs, a call rel32 a moved block took with it, passed every suite and fuzzer and segfaulted six tests here
host-nozk|host|-DRV32_EXT_ZK=OFF|**scalar crypto off**: the JIT helper table names a stub for each absent extension, and the guard on that stub left Zk out -- this configuration did not link until 2026-11-14
host-zve32x|host|-DRV32_EXT_ZVE32X=ON|**the vector unit**, whole Zve32x and off by default (docs/frontend/rv32-vector.md): this row builds it, and ctest runs its probes against Spike, interpreted and under the JIT
host-zve32f|host|-DRV32_EXT_ZVE32X=ON -DRV32_EXT_ZVE32F=ON|**the vector unit with single-precision floating point** (Zve32f), off by default: its probes vec-fp and vec-fp2 against Spike, every estimate entry included
host-zve64x|host|-DRV32_EXT_ZVE32X=ON -DRV32_EXT_ZVE64X=ON|**64-bit elements with no floating point** (Zve64x): the arithmetic instantiated a second time, and what it refuses for not being V
host-zve64f|host|-DRV32_EXT_ZVE32X=ON -DRV32_EXT_ZVE32F=ON -DRV32_EXT_ZVE64X=ON|Zve64f: singles beside 64-bit integers, and the conversions between them, without the doubles
host-v|host|-DRV32_EXT_ZVE32X=ON -DRV32_EXT_ZVE32F=ON -DRV32_EXT_ZVE64X=ON -DRV32_EXT_ZVE64D=ON -DRV32_EXT_V=ON|**the whole vector extension**, with its misa bit: every encoding there is against Spike, on both backends (vecall)
host-jitdiff|host|-DEMU_JIT_DIFF=ON|every fresh block run against the IR interpreter as well -- an option no row built, whose counters went unprinted from 8f55ed0 until fuzz-ir needed them
host-net|host|-DEMU_GUEST_ARCH_RV32=ON -DEMU_NET=ON|the IP stack on the host, over a pty -- this row exists because it did not, and the whole EMU_NET path stopped compiling here while every other row passed
host-slip|host|-DEMU_GUEST_ARCH_RV32=ON -DEMU_NET=ON -DEMU_NET_LINK=slip|**the link, exercised without root**: under --test, scripts/check-host-net.sh -- ping, an upload, the console, gdb -- in a network namespace of its own
host-eth|host|-DEMU_GUEST_ARCH_RV32=ON -DEMU_NET=ON -DEMU_NET_LINK=eth|**the link that is Ethernet, without root**: under --test, scripts/check-host-net.sh on a TAP device, where nobody gives an address and where a DHCP server does
f746-rv32|stm32f746|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF|the shipping firmware: Thumb-2 emitter, lwIP/SLIP/TFTP (EMU_NET defaults ON)
f746-rv32-nojit|stm32f746|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_JIT=OFF|**the one that was broken**
f746-etrace-data|stm32f746|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF -DRV32_ETRACE_DATA=ON|the data trace in a firmware, beside the network: its room in ROM and in ITCM
f746-g4|stm32f746|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON|the contract check: G4MH-only must link
f746-ppc|stm32f746|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_PPC=ON -DEMU_NET=OFF|the contract check for the big-endian frontend, and its translator through the Thumb-2 emitter: every other PowerPC row is x86-64
f746-ppc-spe2|stm32f746|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_PPC=ON -DEMU_NET=OFF -DPPC_SPE2=ON -DPPC_GUEST=spe2dsp|SPE 2.1 in the firmware: 31 KB of its functions and table, and the guest that uses them
f746-armv7m|stm32f746|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV7M=ON -DEMU_NET=OFF|the Cortex-M guest on a Cortex-M: its staging, and a frontend with no set_time -- the boards called it unconditionally
f746-armv6m|stm32f746|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV6M=ON -DEMU_NET=OFF|a Cortex-M0+ on a Cortex-M7: ARMv6-M through the Thumb-2 emitter
f746-armv8m|stm32f746|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV8M=ON -DEMU_NET=OFF|a Cortex-M33 on a Cortex-M7: ARMv8-M through the Thumb-2 emitter
f746-armv8m-tz|stm32f746|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=ON -DEMU_NET=OFF|the same with TrustZone, a program in two halves on a core that has one: its gates, and the default link with both banks in it
f746-armv81m|stm32f746|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV81M=ON -DEMU_NET=OFF|a Cortex-M55 on a Cortex-M7: MVE through the vector lowerings of a part with no vectors
f746-armv81m-nojit|stm32f746|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV81M=ON -DEMU_JIT=OFF -DEMU_NET=OFF|the same interpreted: its step is forced into the run loop, in ITCM, which has room for it here
f746-armv81m-tz|stm32f746|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=ON -DEMU_NET=OFF|a Cortex-M55 with TrustZone on a Cortex-M7: the largest of the Cortex-M interpreters and its translator, linked
f746-armv81m-tz-nojit|stm32f746|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=ON -DEMU_JIT=OFF -DEMU_NET=OFF|the same interpreted, whose step is forced into ITCM too
f746-m68020|stm32f746|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_M68K=ON -DM68K_020=ON -DEMU_NET=OFF|the 68020 and the 68030 compiled for a Cortex-M, off by default there: their loop is 38 KB, and not for an ITCM of 16
f746-m68k|stm32f746|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_M68K=ON -DEMU_NET=OFF|the 68000 on a Cortex-M, and its translator through the Thumb-2 emitter
f746-nmi-button|stm32f746|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON -DEMU_NMI_BUTTON=ON -DEMU_NET=OFF|**the other value** of the user button as the NMI pin: built here, pressed by scripts/check-nmi-button.sh
f746-g4-x3|stm32f746|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON -DG4MH_PE_COUNT=3 -DG4MH_CRAM_KIB=64 -DG4MH_LRAM_KIB=16|3 PEs of .bss on a 320 KB part -- see the sizing note
f746-nonet|stm32f746|-DEMU_GUEST_ARCH_RV32=ON -DEMU_NET=OFF|**the other value**: serial console, no lwIP
f746-net|stm32f746|-DEMU_GUEST_ARCH_RV32=ON -DEMU_NET=ON|**the link, exercised** with --board: ping, telnet, upload, and the new guest running. Building EMU_NET proves nothing -- see scripts/check-board-net.sh
f746-slip|stm32f746|-DEMU_GUEST_ARCH_RV32=ON -DEMU_NET=ON -DEMU_NET_LINK=slip|**the other link**: SLIP, now that PPP is the default
f446-rv32|stm32f446|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF|the M4: no caches, no DWT lock
f446-g4|stm32f446|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON|**the default links**: G4MH on a 128 KiB part, interpreted, at the cluster and local RAM a board backs -- it did not, and a G4MH firmware here ran the RV32 isatest until the shared guest staging
f446-m68k|stm32f446|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_M68K=ON|the 68000 and its translator on the smallest part, whose guest has 31 KiB
f746-eth|stm32f746|-DEMU_GUEST_ARCH_RV32=ON -DEMU_NET=ON -DEMU_NET_LINK=eth|the part with its own Ethernet controller as the link, and the UART a console
f746-usb|stm32f746|-DEMU_GUEST_ARCH_RV32=ON -DEMU_NET=ON -DEMU_NET_LINK=usb|the part as a network card on its own USB connector (tinyusb), and the DHCP server that gives the PC its address
f746-virtio|stm32f746|-DEMU_GUEST_ARCH_RV32=ON -DEMU_NET=ON -DEMU_NET_LINK=eth -DEMU_VIRTIO=ON|the devices that a guest finds on a board and on a host alike: a network card on the link of the board itself, and the controller of a USB device on its USB connector
f746-vusb|stm32f746|-DEMU_GUEST_ARCH_RV32=ON -DEMU_NET=OFF -DEMU_VIRTIO=ON|the USB device alone, where the emulator has no network
f446-net|stm32f446|-DEMU_GUEST_ARCH_RV32=ON -DEMU_NET=ON|**the other value here**: the M4 with PPP, which it had no option for until the wiring moved to cmake/emu_net.cmake
n6-rv32|stm32n6|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF|the Armv8.1-M port: cortex-m55, -mcmse, no internal flash, 1471 KiB of guest RAM
n6-g4|stm32n6|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON|the contract check on the newest platform: a frontend swap must need nothing from src/platform/
n6-m68k|stm32n6|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_M68K=ON|the 68000 on the M55, in a 128 KB code buffer that holds what it translates
n6-zve32x|stm32n6|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF -DRV32_EXT_ZVE32X=ON|**the vector unit on the M55**: the Helium (MVE) lowerings, and the ROM/RAM line moved to hold them (EMU_N6_ROM_KIB)
n6-zve32f-net|stm32n6|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF -DRV32_EXT_ZVE32X=ON -DRV32_EXT_ZVE32F=ON -DEMU_NET=ON|**the tightest link there is**: every vector lowering and the network in AXISRAM2, 13 KiB of its 511 to spare
n6-eth|stm32n6|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_NET=ON -DEMU_NET_LINK=eth|its own Ethernet controller as the link, and uploads to RAM
n6-usb|stm32n6|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_NET=ON -DEMU_NET_LINK=usb|the same at high speed, from the crystal that only the USB PHY uses here
n6-virtio|stm32n6|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_NET=ON -DEMU_NET_LINK=usb -DEMU_VIRTIO=ON|the same, over its USB
n6-vusb|stm32n6|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_NET=ON -DEMU_NET_LINK=eth -DEMU_VIRTIO=ON|and over its Ethernet, with the USB connector the device of the guest: the largest image there is here
n6-armv81m|stm32n6|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV81M=ON|a Cortex-M55 on a Cortex-M55: MVE lowered back to MVE
n6-armv81m-tz|stm32n6|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=ON|a Cortex-M55 with TrustZone on a Cortex-M55
n6-armv81m-tz-net|stm32n6|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV81M_TZ=ON -DEMU_NET=ON|the same with the network, which has the least RAM left of all
n6-armv8m-tz|stm32n6|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=ON|a Cortex-M33 with TrustZone and its trace units, which move the ROM/RAM line there
rp2350-rv32|rp2350|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF|**the first part that is not an STM32**: a Cortex-M33, no vendor HAL, its own start-up code and link script, and a console in SRAM a probe reads
rp2350-rv32-nojit|rp2350|-DEMU_GUEST_ARCH_RV32=ON -DEMU_GUEST_ARCH_G4MH=OFF -DEMU_JIT=OFF|**the other value** on the RP2350
rp2350-g4|rp2350|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON|the contract check there: a frontend swap must need nothing from src/platform/
rp2350-m68k|rp2350|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_M68K=ON|the 68000 on a Cortex-M33, whose 128 KB code buffer holds what the F746 has no room for
rp2350-armv8m|rp2350|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV8M=ON|a Cortex-M33 on a Cortex-M33
rp2350-armv8m-tz|rp2350|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=ON|a Cortex-M33 with TrustZone on a Cortex-M33
rp2350-rv32-x2|rp2350|-DEMU_GUEST_ARCH_RV32=ON -DRV32_HART_COUNT=2 -DRV32_GUEST=smp -DEMU_OS_SMP=ON -DEMU_GUEST_CORES=2|**an emulated core on each of the two**: the kernel port, the thread pointer and the JIT for each
rp2350-g4-x2|rp2350|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_G4MH=ON -DG4MH_PE_COUNT=2 -DG4MH_GUEST=smp2 -DEMU_OS_SMP=ON -DEMU_GUEST_CORES=2|two PEs there, with their RAM
rp2350-ppc-x2|rp2350|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_PPC=ON -DPPC_CORE_COUNT=2 -DPPC_GUEST=smp -DEMU_OS_SMP=ON -DEMU_GUEST_CORES=2|two e200z7 there: a clock of 64 bits without libatomic
rp2350-armv6m-x2|rp2350|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV6M=ON -DARMV7M_CORE_COUNT=2 -DARMV6M_GUEST=smp -DEMU_OS_SMP=ON -DEMU_GUEST_CORES=2|two Cortex-M0+ there: the pair without any ARMv8-M beside it
rp2350-armv8m-tz-x2|rp2350|-DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_ARMV8M_TZ=ON -DARMV7M_CORE_COUNT=2 -DARMV8M_GUEST=smp -DEMU_OS_SMP=ON -DEMU_GUEST_CORES=2|two Cortex-M33 on two Cortex-M33, and the most regions this board has
host-coremark|host|-DEMU_NATIVE_COREMARK=ON|**the native baseline**, which called a console symbol renamed away years ago and so had not linked since; nothing built it, so nothing said so
f746-coremark|stm32f746|-DEMU_NATIVE_COREMARK=ON -DEMU_NET=OFF|the same option on the board it was written for
f746-zve32f|stm32f746|-DRV32_EXT_ZVE32X=ON -DRV32_EXT_ZVE32F=ON -DEMU_NET=OFF|**the vector unit on the board**, with single precision: the Thumb-2 vector lowerings (EMU_IR_VECTOR), which no other firmware row compiles
f746-v|stm32f746|-DRV32_EXT_ZVE32X=ON -DRV32_EXT_ZVE32F=ON -DRV32_EXT_ZVE64X=ON -DRV32_EXT_ZVE64D=ON -DRV32_EXT_V=ON -DEMU_NET=OFF|V on the board: the 64-bit arithmetic on a 32-bit host
'

if [ "$filter" = "--list" ]; then
    printf '%-18s %-12s %s\n' NAME PLATFORM COVERS
    echo "$matrix" | while IFS='|' read -r name plat opts why; do
        [ -n "$name" ] || continue
        printf '%-18s %-12s %s\n' "$name" "$plat" "$why"
    done
    exit 0
fi

#
# The loop below runs in a subshell -- `echo ... | while` always does --
# so a counter incremented inside it does not survive. The first version
# of this script tried anyway and then re-derived the verdict by grepping
# the logs for "FAILED", which is a word it prints to *stdout* and never
# writes to a log: it announced "all configurations built" directly under
# two failures it had just printed. A status line that cannot say no is
# worse than none, which this script's own header says about builds.
#
# A file is the simplest thing that crosses the subshell boundary.
#
failures=$(mktemp)
ran=$(mktemp)
trap 'rm -f "$failures" "$ran"' EXIT

echo "$matrix" | while IFS='|' read -r name plat opts why; do
    [ -n "$name" ] || continue
    case "$filter" in
        all) ;;
        host) [ "$plat" = host ] || continue ;;
        f746) case "$plat" in stm32f7*) ;; *) continue ;; esac ;;
        f446) case "$plat" in stm32f4*) ;; *) continue ;; esac ;;
        n6)   case "$plat" in stm32n6*) ;; *) continue ;; esac ;;
        rp2350) [ "$plat" = rp2350 ] || continue ;;
        *)    [ "$name" = "$filter" ] || continue ;;
    esac

    dir=build/mx-$name
    echo "$name" >>"$ran"
    printf '%-18s ' "$name"

    # The firmware platforms cross-compile; the toolchain file is not
    # optional and CMake's error for its absence names the option rather
    # than the cause.
    tc=
    case "$plat" in
        stm32*|rp2350) tc=-DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake ;;
    esac

    # **A fresh cache for every row, every time.** The directories are
    # reused so that a rerun is incremental, and a reused CMakeCache.txt
    # keeps every *computed default* from the configure that first wrote
    # it. host-both carried EMU_MAX_REGIONS=16 from before the region
    # table was sized per frontend -- 27 is the default now -- so the
    # row named "the default" could not start a G4MH guest ("could not
    # bring the cores up"), and passed, because none of its tests ran
    # one. Removing the cache keeps the objects; a row's options are
    # exactly what this table says and nothing an older tree said.
    rm -f "$dir/CMakeCache.txt"
    # The log sits beside the directory, so its parent must exist before
    # cmake makes the directory: a fresh worktree has no build/, and every
    # row "failed to configure" without cmake having run at all.
    mkdir -p "$dir"
    # shellcheck disable=SC2086
    if ! cmake -S . -B "$dir" -DEMU_PLATFORM="$plat" $tc $opts >"$dir.log" 2>&1; then
        echo "CONFIGURE FAILED  (see $dir.log)"
        echo "$name configure" >>"$failures"
        continue
    fi
    if ! cmake --build "$dir" -j"$(nproc)" >>"$dir.log" 2>&1; then
        echo "BUILD FAILED      (see $dir.log)"
        grep -m3 -E ' error|undefined reference|overflowed' "$dir.log" | sed 's/^/    /'
        echo "$name build" >>"$failures"
        continue
    fi

    if [ "$run_board" -eq 1 ] && [ "$name" = f746-net ]; then
        if EMU_BOARD_BUILD="$dir" "$ROOT/scripts/check-board-net.sh" \
                >>"$dir.log" 2>&1; then
            echo "ok (link exercised)"
        else
            echo "LINK FAILED       (see $dir.log)"
            grep -m4 -E 'FAIL ' "$dir.log" | sed 's/^/    /'
            echo "$name link" >>"$failures"
        fi
        continue
    fi

    #
    # host-net builds and is not tested here: its console *is* the IP
    # link, so its guests wait on a pty nothing answers and ctest idles
    # until its own timeout. The link is exercised on the board, by the
    # f746-net row under --board; building the host row is what it is
    # for.
    #
    # And ctest reads stdin, which here is the rest of this table: left
    # attached, the first tested row ate every row after it and the loop
    # ended after one configuration while reporting success.
    #
    # host-coremark is the same case from the other side: with
    # EMU_NATIVE_COREMARK the runner *is* CoreMark, compiled for the host,
    # so every guest test hands its image to a program that ignores it.
    # Both surfaced the day this loop started reaching past its first row.
    #
    if [ "$run_tests" -eq 1 ] && [ "$plat" = host ] && [ "$name" = host-net ]; then
        echo "ok (built; tests skipped -- the console is the link)"
    elif [ "$run_tests" -eq 1 ] &&
        { [ "$name" = host-slip ] || [ "$name" = host-eth ]; }; then
        rc=0
        "$ROOT/scripts/check-host-net.sh" "$dir" </dev/null >>"$dir.log" 2>&1 || rc=$?
        if [ "$name" = host-eth ] && [ "$rc" -eq 0 ]; then
            # and a guest that is a station on the same link
            EMU_NET_GUEST="--jit --net link $dir/guest/vnet.bin" \
                "$ROOT/scripts/check-host-net.sh" "$dir" -- \
                "$ROOT/scripts/vnet-check.py" </dev/null >>"$dir.log" 2>&1 || rc=$?
        fi
        if [ "$rc" -eq 0 ]; then
            echo "ok (link exercised)"
        elif [ "$rc" -eq 77 ]; then
            echo "ok (built; no network namespace to exercise it in)"
        else
            echo "LINK FAILED       (see $dir.log)"
            grep -m4 -E 'FAIL ' "$dir.log" | sed 's/^/    /'
            echo "$name link" >>"$failures"
            continue
        fi
    elif [ "$run_tests" -eq 1 ] && [ "$plat" = host ] && [ "$name" = host-coremark ]; then
        echo "ok (built; tests skipped -- the runner is native CoreMark)"
    elif [ "$run_tests" -eq 1 ] && [ "$plat" = host ]; then
        # host-fuzz's own: the others are the same under other rows, and ten
        # times as long under ASan.
        only=
        [ "$name" != host-fuzz ] || only="-L fuzz"
        # A test that fails once in ten runs has only its output to say why.
        # shellcheck disable=SC2086 # `only` is no word or two
        if ctest --test-dir "$dir" $only --output-on-failure </dev/null >>"$dir.log" 2>&1; then
            # "100% passed" counts a test that found no reference to ask
            skipped=$(grep -c '(Skipped)$' "$dir.log" || true)
            if [ "$skipped" -gt 0 ]; then
                echo "ok (tests pass, $skipped SKIPPED: a reference is missing, see $dir.log)"
            else
                echo "ok (tests pass)"
            fi
        else
            echo "TESTS FAILED      (see $dir.log)"
            echo "$name tests" >>"$failures"
            continue
        fi
    else
        echo "ok"
    fi
done

echo
# A name that is no row's built nothing, and "all" of nothing were built.
if [ ! -s "$ran" ]; then
    echo "build-matrix: no row is called $filter (--list prints them)" >&2
    exit 2
fi
if [ -s "$failures" ]; then
    echo "build-matrix: $(wc -l <"$failures") configuration(s) failed:" >&2
    sed 's/^/  /' "$failures" >&2
    exit 1
fi
echo "build-matrix: all configurations built"
