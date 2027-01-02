#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# fuzz.sh - build the fuzz tree and run an interpreter-against-JIT
# fuzzer.
#
#   scripts/fuzz.sh [SECONDS] [rv32|rv32-vec|rv32-v|rv32-spike|rv32-v-spike|rv32-vm-spike|armv6m|armv7m|armv8m|armv8m-tz|armv8m-tz-etm|armv81m|armv81m-tz|armv81m-tz-etm|g4mh|g4mh-smp|ppc|ppc-spe2|m68k|m68k-later|ir|rv32-mmu|g4mh-mpu|armv6m-mpu|armv7m-mpu|armv8m-mpu|armv8m-tz-mpu|armv8m-tz-idau-mpu|armv81m-mpu|armv81m-tz-mpu|ppc-tlb|rv32-vm|elf|upload|floppy|gdb|virtio|virtio-board|telnet|dhcpd|unit|all] [libFuzzer options...]
#
# Configures build/fuzz (FUZZ_BUILD overrides) with clang and
# -DEMU_FUZZ=ON, which builds the whole tree under ASan and UBSan with
# libFuzzer's coverage instrumentation, and runs fuzz-<TARGET>-jit for
# SECONDS (default 60; target default rv32; `all` runs each in
# turn, SECONDS each). `ir` is fuzz-ir, which has no
# frontend: random IR blocks through the passes and the x86-64 lowering,
# against the IR interpreter on the block as built -- no seeds, no
# dictionary, its regressions in tests/fuzz/regressions/ir/. `rv32-mmu`
# is fuzz-rv32-mmu: Sv32, PMP and the data TLB against a walk written
# from the spec, its regressions in tests/fuzz/regressions/rv32-mmu/.
# `g4mh-mpu` is fuzz-g4mh-mpu: G4MH's MPU against a reference from the
# U2B manual, its regressions in tests/fuzz/regressions/g4mh-mpu/;
# `armv7m-mpu` the same for ARMv7-M's MPU, from the ARM ARM, and
# `armv6m-mpu` and `armv8m-mpu` for ARMv6-M's and ARMv8-M's; `ppc-tlb`
# the e200z7's TLB, from its manual, with the JIT's blocks kept;
# `rv32-vm` RV32 code in S and U, fetch and the JIT's TLB probe.
# `elf` is fuzz-elf: the ELF loader, both ways in, against a reference,
# seeded with the build's own guest images. `upload` is fuzz-upload:
# TFTP's callbacks and gdb's vFlash* into the flash arena, and what then
# runs. `floppy` is fuzz-floppy: disk images, .MSA, .ST and .STX, read as
# the host runner and the Atari's controller do. `gdb` is fuzz-gdb: the
# gdb stub's packets, as a board serves them. `virtio` is fuzz-virtio:
# the virtio devices, following rings a guest wrote. `unit` is no fuzzer:
# it is the unit tests, each once, in the same tree under ASan and UBSan,
# whatever SECONDS says.
# `rv32-spike` is fuzz-rv32-spike: the RV32 interpreter beside a hart of
# Spike's, an instruction at a time, since a mistake that both backends
# make passes the other targets; it reads the corpora that `rv32` and
# `rv32-vec` have made. `rv32-v-spike` is the same with V, and
# `rv32-vm-spike` is `rv32-vm` with Spike as a third side. They want
# scripts/fetch-spike.sh to have run, and C++.
# g4mh-smp is fuzz-g4mh-jit built with three PEs,
# in build/fuzz-smp (FUZZ_SMP_BUILD overrides): G4MH's translated stores
# are built differently for one PE and for several, so a second PE is
# only meaningful in a build that has one, and the configuration word
# chooses one PE or two per input. PowerPC's default build has two
# cores already. The corpus is seeded with every saved regression
# and with 256-byte slices of real guest code, so the fuzzer starts from
# instruction streams a compiler wrote rather than from nothing -- for
# the targets whose input begins with a configuration word, behind four
# zero bytes and others, and PowerPC's both as VLE and as Book E -- and with the
# hand-written device seeds (FUZZ_NO_DEVICE_SEEDS=1 leaves them out).
# Each run gets the target's dictionary of device instructions,
# tests/fuzz/dict/ (FUZZ_NO_DICT=1 leaves it out). A divergence
# prints both sides and the program, and libFuzzer writes the input to
# build/fuzz/artifacts/<TARGET>/crash-*.
#
# A finding goes in tests/fuzz/regressions/<TARGET>-jit/ under a name
# that says what it found, once it is fixed. See docs/fuzzing.md.

set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
SECS=${1:-60}
[ $# -gt 0 ] && shift
T=${1:-rv32}
[ $# -gt 0 ] && shift

case $T in
rv32 | rv32-vec | rv32-v | rv32-spike | rv32-v-spike | rv32-vm-spike | armv6m | armv7m | armv8m | armv8m-tz | armv8m-tz-etm | armv81m | armv81m-tz | armv81m-tz-etm | g4mh | g4mh-smp | ppc | ppc-spe2 | m68k | m68k-later | ir | rv32-mmu | g4mh-mpu | armv6m-mpu | armv7m-mpu | armv8m-mpu | armv8m-tz-mpu | armv8m-tz-idau-mpu | armv81m-mpu | armv81m-tz-mpu | ppc-tlb | rv32-vm | elf | upload | floppy | gdb | virtio | virtio-board | telnet | dhcpd | unit | all) ;;
*)
    echo "fuzz: no target '$T' (rv32, rv32-vec, rv32-v, rv32-spike, rv32-v-spike, rv32-vm-spike, armv6m, armv7m, armv8m, armv8m-tz, armv8m-tz-etm, armv81m, armv81m-tz, armv81m-tz-etm, g4mh, g4mh-smp, ppc, ppc-spe2, m68k, m68k-later, ir, rv32-mmu, g4mh-mpu, armv6m-mpu, armv7m-mpu, armv8m-mpu, armv8m-tz-mpu, armv8m-tz-idau-mpu, armv81m-mpu, armv81m-tz-mpu, ppc-tlb, rv32-vm, elf, upload, floppy, gdb, virtio, virtio-board, telnet, dhcpd, unit or all)"
    exit 2
    ;;
esac
if [ "$T" = all ]; then
    for t in rv32 rv32-v rv32-spike rv32-v-spike rv32-vm-spike armv6m armv7m armv8m armv8m-tz armv8m-tz-etm armv81m armv81m-tz armv81m-tz-etm g4mh ppc ppc-spe2 m68k m68k-later g4mh-smp ir rv32-mmu g4mh-mpu armv6m-mpu armv7m-mpu armv8m-mpu armv8m-tz-mpu armv8m-tz-idau-mpu armv81m-mpu armv81m-tz-mpu ppc-tlb rv32-vm elf upload floppy gdb virtio virtio-board telnet dhcpd unit; do
        FUZZ_ALL=1 "$0" "$SECS" "$t" "$@" || exit 1
    done
    exit 0
fi

# Where Spike is: what SPIKE names is its program, and lib/ is beside bin/.
SPIKE_AT=$ROOT/build/spike
if [ -n "${SPIKE:-}" ]; then
    SPIKE_AT=$(dirname "$(dirname "$(readlink -f "$SPIKE")")")
fi

# ISA names the fuzz target, T the run: its corpus and its artifacts.
ISA=$T
EXTRA=
B=${FUZZ_BUILD:-$ROOT/build/fuzz}
# The binary, and the name its corpus and regressions go under.
BIN=fuzz-$T-jit
SET=$T-jit
# The hand-written seeds: seeds/<ISA>-jit, or a set of the target's own.
SEEDS=$T-jit
# The longest input libFuzzer makes. An image is longer than an
# instruction stream: the guests that seed fuzz-elf are tens of KB.
MAXLEN=1024
case $T in
ir | rv32-mmu | g4mh-mpu | armv6m-mpu | armv7m-mpu | armv8m-mpu | armv8m-tz-mpu | armv8m-tz-idau-mpu | armv81m-mpu | armv81m-tz-mpu | ppc-tlb | rv32-vm | elf | upload | floppy | gdb | virtio | virtio-board | telnet | dhcpd)
    BIN=fuzz-$T
    SET=$T
    ;;
esac
[ "$T" = elf ] && MAXLEN=65536
# A target that is another with a configuration word more: BASE is whose seeds
# and guests it has, and WORDS what that word is, one input for each.
BASE=$T
WORDS=
case $T in
*-etm)
    # A trace of the branches alone, with all that a block can still do, with
    # the exceptions' packets and times among it, and with what only the
    # interpreter can tell: a comparator's pc alone, then a single shot. Then
    # one side an event at a time (bit 27), and DebugMonitor's steps too.
    BASE=${T%-etm}
    ISA=$BASE
    SEEDS=$BASE-jit
    WORDS='\000\200\000\000 \000\200\017\000 \000\200\000\003 \000\200\020\000 \000\200\060\000'
    WORDS="$WORDS"' \000\200\017\010 \000\200\000\070'
    ;;
esac
if [ "$T" = g4mh-smp ]; then
    ISA=g4mh
    BIN=fuzz-g4mh-jit
    EXTRA=-DG4MH_PE_COUNT=3
    B=${FUZZ_SMP_BUILD:-$ROOT/build/fuzz-smp}
fi
# The RV32 fuzzer with the vector unit built in, floating point too
# (-DRV32_EXT_ZVE32X=ON -DRV32_EXT_ZVE32F=ON): the JIT's inline vsetvli
# and EMU_IR_VOP against rv_vec.c, from the vector seeds
# (seeds/rv32-vec-jit) and vecbench.
if [ "$T" = rv32-vec ]; then
    ISA=rv32
    BIN=fuzz-rv32-jit
    EXTRA="-DRV32_EXT_ZVE32X=ON -DRV32_EXT_ZVE32F=ON"
    B=${FUZZ_VEC_BUILD:-$ROOT/build/fuzz-vec}
fi
# And with the whole of V: elements of 64 bits beside the narrower ones,
# and the fractions of a register that ELEN 64 allows. Both sets of seeds.
if [ "$T" = rv32-v ]; then
    ISA=rv32
    BIN=fuzz-rv32-jit
    EXTRA="-DRV32_EXT_ZVE32X=ON -DRV32_EXT_ZVE32F=ON -DRV32_EXT_ZVE64X=ON \
        -DRV32_EXT_ZVE64D=ON -DRV32_EXT_V=ON"
    B=${FUZZ_V_BUILD:-$ROOT/build/fuzz-v}
fi
# The three with Spike as a side: a corpus of their own, and those of the
# targets whose inputs are theirs too, read and not added to. Without Spike
# there is nothing to run, which `all` passes over.
MORE=
case $T in
rv32-spike | rv32-v-spike | rv32-vm-spike)
    if [ ! -f "$SPIKE_AT/lib/libriscv.so" ]; then
        echo "fuzz: $T wants Spike, and $SPIKE_AT has none (scripts/fetch-spike.sh)"
        [ -z "${FUZZ_ALL:-}" ] && exit 1
        exit 0
    fi
    EXTRA="-DEMU_SPIKE=$SPIKE_AT"
    BIN=fuzz-rv32-spike
    SET=$T
    SEEDS=rv32-jit
    MORE="rv32-jit rv32-vec-jit"
    ISA=rv32
    ;;
esac
if [ "$T" = rv32-v-spike ]; then
    EXTRA="$EXTRA -DRV32_EXT_ZVE32X=ON -DRV32_EXT_ZVE32F=ON \
        -DRV32_EXT_ZVE64X=ON -DRV32_EXT_ZVE64D=ON -DRV32_EXT_V=ON"
    B=${FUZZ_V_BUILD:-$ROOT/build/fuzz-v}
    SEEDS=rv32-v-jit
    MORE="rv32-v-jit"
fi
if [ "$T" = rv32-vm-spike ]; then
    BIN=fuzz-rv32-vm-spike
    ISA=rv32-vm
    MORE="rv32-vm"
fi
# The PowerPC fuzzer with SPE 2.1 (-DPPC_SPE2=ON), the e200z760n3's: its
# own seeds, and programs that are mostly its instructions (CFG_ROWS).
if [ "$T" = ppc-spe2 ]; then
    ISA=ppc
    BIN=fuzz-ppc-jit
    EXTRA=-DPPC_SPE2=ON
    B=${FUZZ_SPE2_BUILD:-$ROOT/build/fuzz-spe2}
fi

mkdir -p "$B"
B=$(CDPATH='' cd -- "$B" && pwd) # the run is not started from here
# shellcheck disable=SC2086 # EXTRA is a list of words
if ! CC=${CC:-clang} cmake -S "$ROOT" -B "$B" -DEMU_FUZZ=ON $EXTRA \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo >"$B.cfg.log" 2>&1; then
    echo "fuzz: configure failed, see $B.cfg.log"
    exit 1
fi
if [ "$T" = unit ]; then
    if ! cmake --build "$B" -j"$(nproc 2>/dev/null || echo 4)" --target emu-unit \
            >"$B.build.log" 2>&1; then
        echo "fuzz: build failed, see $B.build.log"
        tail -n 5 "$B.build.log"
        exit 1
    fi
    # Each test a process: together they are three minutes, side by side
    # the longest of them.
    O=$(mktemp -d)
    trap 'rm -rf "$O"' EXIT
    export O B
    sed -n 's/^ *RUN(\(test_[a-z0-9_]*\));$/\1/p' "$ROOT/tests/unit/test_main.c" >"$O/names"
    # shellcheck disable=SC2016 # the child's variables
    xargs -P "$(($(nproc 2>/dev/null || echo 4) / 2 + 1))" -I{} sh -c '
        if "$B/tests/unit/emu-unit" {} >"$O/{}.txt" 2>&1; then
            : >"$O/{}.ok"
        else
            echo "FAIL {}"
            grep -a -m3 "runtime error\|SUMMARY\|FAIL" "$O/{}.txt" || tail -n 3 "$O/{}.txt"
        fi' <"$O/names"
    n=$(wc -l <"$O/names")
    ok=$(find "$O" -name '*.ok' | wc -l)
    echo "unit: $ok of $n tests clean under ASan and UBSan"
    [ "$n" -gt 0 ] && [ "$ok" -eq "$n" ]
    exit
fi
case $BASE in
rv32 | rv32-spike | elf) GUESTS="guest-isatest guest-coremark guest-dhrystone" ;;
rv32-vec | rv32-v | rv32-v-spike) GUESTS="guest-vecbench" ;;
armv6m) GUESTS="guest-armv6m-coremark guest-armv6m-dhrystone guest-armv6m-crypto guest-armv6m-v6m" ;;
armv7m) GUESTS="guest-armv7m-coremark guest-armv7m-dhrystone guest-armv7m-crypto" ;;
armv8m | armv8m-tz) GUESTS="guest-armv8m-coremark guest-armv8m-dhrystone guest-armv8m-crypto guest-armv8m-stklim" ;;
armv81m | armv81m-tz) GUESTS="guest-armv81m-coremark guest-armv81m-crypto guest-armv81m-stklim guest-armv81m-vloops guest-armv81m-vloops-clang" ;;
ppc) GUESTS="guest-ppc-coremark guest-ppc-dhrystone guest-ppc-alu" ;;
ppc-spe2) GUESTS="guest-ppc-spe2dsp guest-ppc-spedsp" ;;
m68k | m68k-later) GUESTS="guest-m68k-sys guest-m68k-coremark guest-m68k-crypto" ;;
*) GUESTS="" ;;
esac
JOBS=$(nproc 2>/dev/null || echo 4)
if ! cmake --build "$B" -j"$JOBS" --target "$BIN" \
        >"$B.build.log" 2>&1; then
    echo "fuzz: build failed, see $B.build.log"
    tail -n 5 "$B.build.log"
    exit 1
fi
# The guests only seed the corpus, so one that will not build -- a
# fresh worktree without a third-party source a guest fetches, say --
# costs its slices and nothing else. Said, not silent.
for g in $GUESTS; do
    if ! cmake --build "$B" -j"$JOBS" --target "$g" >>"$B.build.log" 2>&1; then
        echo "fuzz: could not build $g; its code is not in the corpus"
    fi
done

C=$B/corpus/$SET
mkdir -p "$C" "$B/artifacts/$T"
REG=$ISA-jit
[ "$SET" = "$T" ] && REG=$T
cp "$ROOT"/tests/fuzz/regressions/"$REG"/* "$C"/ 2>/dev/null || true
case $T in
rv32-spike | rv32-v-spike) cp "$ROOT"/tests/fuzz/regressions/rv32-spike/* "$C"/ ;;
rv32-vm-spike) cp "$ROOT"/tests/fuzz/regressions/rv32-vm/* "$C"/ ;;
esac

# seed IMAGE NAME [CONFIG...]: 256-byte slices of IMAGE, each behind
# each configuration word given as octal escapes for printf. A program
# written to be a seed (dev-NAME) is one slice, however long: cut in three,
# its handlers are three inputs and its interrupt none. But one of cases of
# 64 bytes, each on its own (dev-NAME-edges), is written to be cut: a case
# that traps ends its slice, and four cases with it, not all of them.
seed() {
    img=$1 name=$2 slice=256
    shift 2
    [ -s "$img" ] || return 0
    rm -f "$B"/corpus/slice-*
    case $name in
    dev-*-edges) ;;
    dev-*)
        slice=$((MAXLEN - 4))
        [ -z "$WORDS" ] || slice=$((slice - 8))
        if [ "$(wc -c <"$img")" -gt "$slice" ]; then
            echo "fuzz: the seed $name is over $slice bytes" >&2
            exit 1
        fi
        ;;
    esac
    split -b "$slice" -d -a 4 "$img" "$B/corpus/slice-"
    for s in "$B"/corpus/slice-*; do
        if [ $# -eq 0 ]; then
            cp "$s" "$C/seed-$name-${s##*-}"
        else
            k=0
            for cfg in "$@"; do
                for word in ${WORDS:-""}; do
                    # shellcheck disable=SC2059 # the configuration is the format
                    { printf "$cfg$word"; cat "$s"; } >"$C/seed-$name-$k-${s##*-}"
                    k=$((k + 1))
                done
            done
        fi
        rm -f "$s"
    done
}

# text ELF OUT: an ELF's .text, by any objcopy that reads it.
text() {
    OBJCOPY=$(command -v llvm-objcopy || true)
    [ -n "$OBJCOPY" ] || OBJCOPY=$(grep -m1 '^RISCV_OBJCOPY:' "$B/CMakeCache.txt" | cut -d= -f2)
    [ -f "$1" ] && [ -n "$OBJCOPY" ] && "$OBJCOPY" -O binary -j .text "$1" "$2"
}

# asm SRC OUT: one of tests/fuzz/seeds/<TARGET>-jit/*.S, linked at the
# program's address and cut to its bytes. These are what reach the
# devices: a compiled guest's code addresses a CLINT or an NVIC through
# constants the fuzzer would take a long time to happen on.
asm() {
    case $BASE in
    rv32 | rv32-spike)
        CC_SEED=$(grep -m1 '^RISCV_GCC:' "$B/CMakeCache.txt" | cut -d= -f2)
        FLAGS="-march=rv32imac_zicsr_zifencei -mabi=ilp32"
        ;;
    rv32-vec)
        CC_SEED=$(grep -m1 '^RISCV_GCC:' "$B/CMakeCache.txt" | cut -d= -f2)
        FLAGS="-march=rv32imafc_zicsr_zifencei_zve32f -mabi=ilp32"
        ;;
    rv32-v | rv32-v-spike)
        CC_SEED=$(grep -m1 '^RISCV_GCC:' "$B/CMakeCache.txt" | cut -d= -f2)
        FLAGS="-march=rv32imafdcv_zicsr_zifencei -mabi=ilp32"
        ;;
    armv6m)
        CC_SEED=$(command -v arm-none-eabi-gcc || true)
        FLAGS="-mcpu=cortex-m0plus -mthumb"
        ;;
    armv7m)
        CC_SEED=$(command -v arm-none-eabi-gcc || true)
        FLAGS="-mcpu=cortex-m7 -mthumb"
        ;;
    armv8m | armv8m-tz)
        CC_SEED=$(command -v arm-none-eabi-gcc || true)
        FLAGS="-mcpu=cortex-m33 -mthumb"
        ;;
    armv81m | armv81m-tz)
        CC_SEED=$(command -v arm-none-eabi-gcc || true)
        FLAGS="-mcpu=cortex-m55 -mthumb -mfloat-abi=hard"
        ;;
    ppc) # Book E: the seeds run behind configuration word 1
        CC_SEED=$(grep -m1 '^PPC_GCC:' "$B/CMakeCache.txt" | cut -d= -f2)
        FLAGS="-m32 -Wa,-a32,-mbig,-mregnames,-me500mc"
        ;;
    ppc-spe2)
        CC_SEED=$(grep -m1 '^PPC_GCC:' "$B/CMakeCache.txt" | cut -d= -f2)
        FLAGS="-m32 -mcpu=8540 -Wa,-a32,-mbig,-mregnames,-mspe,-mspe2"
        ;;
    m68k)
        CC_SEED=$(grep -m1 '^M68K_GCC:' "$B/CMakeCache.txt" | cut -d= -f2)
        FLAGS="-m68000"
        ;;
    m68k-later) # each part's own by .arch
        CC_SEED=$(grep -m1 '^M68K_GCC:' "$B/CMakeCache.txt" | cut -d= -f2)
        FLAGS="-m68020"
        ;;
    *) return 1 ;;
    esac
    [ -n "$CC_SEED" ] || return 1
    # Assembled by the driver, linked by ld itself: the drivers' default
    # link scripts carry a `flash` region that 0x2000_0000 is not in.
    LD_EMU=
    case $T in rv32 | rv32-*) LD_EMU="-m elf32lriscv" ;; esac
    case $T in ppc | ppc-spe2) LD_EMU="-m elf32ppc" ;; esac
    # Where the target runs its program: ARMv7-M's is the M7's flash.
    TEXT=0x20000000
    case $BASE in armv6m | armv7m | armv8m | armv8m-tz | armv81m | armv81m-tz) TEXT=0x08000000 ;; esac
    case $T in m68k | m68k-later) TEXT=0x10000 ;; esac
    # shellcheck disable=SC2086 # FLAGS and LD_EMU are word lists
    "$CC_SEED" $FLAGS -c -o "$2.o" "$1" &&
        "${CC_SEED%gcc}ld" $LD_EMU -Ttext=$TEXT -e $TEXT \
            -o "$2.elf" "$2.o" &&
        "${CC_SEED%gcc}objcopy" -O binary -j .text "$2.elf" "$2"
}
# FUZZ_NO_DEVICE_SEEDS=1 leaves them out, to see what fuzzing reaches
# without being shown the way (scripts/fuzz-mutant.sh).
seeds() {
    [ -z "${FUZZ_NO_DEVICE_SEEDS:-}" ] || return 0
    set_dir=$1
    shift
    for src in "$ROOT"/tests/fuzz/seeds/"$set_dir"/*.S; do
        [ -f "$src" ] || continue
        n=$(basename "$src" .S)
        if asm "$src" "$B/corpus/$n.bin"; then
            seed "$B/corpus/$n.bin" "dev-$n" "$@"
        else
            echo "fuzz: could not assemble $src; the devices start unseeded"
        fi
    done
}

# The configuration word: nothing set, and CFG_SMC (bit 14 in every
# target) -- the program in RAM, rewritten as it runs.
Z='\000\000\000\000'
SMC='\000\100\000\000'
case $BASE in
rv32-vec)
    text "$B/guest/vecbench.elf" "$B/corpus/vecbench.text" &&
        seed "$B/corpus/vecbench.text" vecbench "$Z" "$SMC"
    seeds "$SEEDS" "$Z" "$SMC"
    ;;
rv32-v | rv32-v-spike)
    text "$B/guest/vecbench.elf" "$B/corpus/vecbench.text" &&
        seed "$B/corpus/vecbench.text" vecbench "$Z" "$SMC"
    seeds "$SEEDS" "$Z" "$SMC"
    seeds rv32-vec-jit "$Z" "$SMC"
    ;;
rv32 | rv32-spike)
    for g in isatest coremark dhrystone; do
        text "$B/guest/$g.elf" "$B/corpus/$g.text" &&
            seed "$B/corpus/$g.text" "$g" "$Z" "$SMC"
    done
    seeds "$SEEDS" "$Z" "$SMC"
    ;;
armv6m)
    # With its trace buffer on from the start, 128 bytes of it at RAM's start; and
    # there, with its registers at r7, and off (bits 15 to 27).
    MTB='\000\200\007\000'
    MTBOFF='\000\200\000\000'
    for g in coremark dhrystone crypto v6m; do
        text "$B/guest/armv6m-$g.elf" "$B/corpus/a6-$g.text" &&
            seed "$B/corpus/a6-$g.text" "$g" "$Z" "$SMC" "$MTB"
    done
    seeds "$SEEDS" "$Z" "$SMC" "$MTB" "$MTBOFF"
    ;;
armv7m)
    # And with the trace on: its branches alone, with all that a block can still
    # do, and with the exceptions' packets and times among it (bits 15 to 25);
    # one side an event at a time (bit 27), and DebugMonitor's steps too.
    ETM='\000\200\000\000'
    ETMALL='\000\200\017\000'
    ETMEXC='\000\200\000\003'
    ETMONE='\000\200\017\010'
    ETMMON='\000\200\000\070'
    for g in coremark dhrystone crypto; do
        text "$B/guest/armv7m-$g.elf" "$B/corpus/a7-$g.text" &&
            seed "$B/corpus/a7-$g.text" "$g" "$Z" "$SMC" "$ETM" "$ETMALL"
    done
    seeds "$SEEDS" "$Z" "$SMC" "$ETM" "$ETMALL" "$ETMEXC" "$ETMONE" "$ETMMON"
    ;;
armv8m)
    # Without a stack limit, with one under each stack (bits 15 and 16),
    # and rewriting themselves. ARMv7-M's seeds are its programs too, and
    # so is what ever split that core's two backends.
    LIM='\000\200\001\000'
    for g in coremark dhrystone crypto stklim; do
        text "$B/guest/armv8m-$g.elf" "$B/corpus/a8-$g.text" &&
            seed "$B/corpus/a8-$g.text" "$g" "$Z" "$LIM" "$SMC"
    done
    seeds "$SEEDS" "$Z" "$LIM" "$SMC"
    seeds armv7m-jit "$Z" "$LIM" "$SMC"
    cp "$ROOT"/tests/fuzz/regressions/armv7m-jit/* "$C"/ 2>/dev/null || true
    ;;
armv8m-tz)
    # All of it the Secure state's, or the Non-secure one's; then in two
    # halves of 128 bytes, a gate between them, started in the Non-secure
    # state, in it as if called from the other (in Thread mode, and in a
    # handler with all the rest set), and in the Secure one.
    NSC='\000\000\002\001'
    NSA='\000\000\042\005'
    CALLED='\000\000\046\005'
    CALLEDH='\000\042\046\205'
    SEC='\000\000\040\005'
    for g in coremark dhrystone crypto stklim; do
        text "$B/guest/armv8m-$g.elf" "$B/corpus/a8-$g.text" &&
            seed "$B/corpus/a8-$g.text" "$g" "$Z" "$NSC" "$NSA"
    done
    seeds "$SEEDS" "$NSA" "$CALLED" "$CALLEDH" "$SEC" '\000\100\042\005'
    seeds armv8m-jit "$Z" "$NSC"
    seeds armv7m-jit "$Z" "$NSC"
    for r in armv7m-jit armv8m-jit; do
        cp "$ROOT"/tests/fuzz/regressions/$r/* "$C"/ 2>/dev/null || true
    done
    ;;
armv81m)
    # As ARMv8-M's, and the vectorised guests: outside any loop, inside a
    # tail-predicated one of bytes and one of words with 5 and 3 lanes to
    # go (LTPSIZE xor 4 in bits 18-20, lr in 21-25), and in a VPT block.
    # Then ROWS (bit 17), where any bytes are a program of vector
    # instructions; the text of a guest will do for them.
    LIM='\000\200\001\000'
    ROWS='\000\000\002\000'
    for g in coremark crypto stklim vloops vloops-clang; do
        text "$B/guest/armv81m-$g.elf" "$B/corpus/a81-$g.text" || continue
        case $g in
        vloops*)
            seed "$B/corpus/a81-$g.text" "$g" "$Z" "$SMC" "$ROWS" \
                '\000\000\160\001' '\000\000\370\000' '\000\000\000\154' \
                '\000\000\162\001' '\000\000\372\000' '\000\000\002\154'
            ;;
        *) seed "$B/corpus/a81-$g.text" "$g" "$Z" "$LIM" "$SMC" "$ROWS" ;;
        esac
    done
    seeds "$SEEDS" "$Z" "$LIM" "$SMC"
    seeds armv7m-jit "$Z" "$LIM" "$SMC"
    cp "$ROOT"/tests/fuzz/regressions/armv7m-jit/* "$C"/ 2>/dev/null || true
    ;;
armv81m-tz)
    # armv8m-tz's word, and then armv81m's (CFG_WORDS): all of it one
    # state's or in two halves, and outside any loop, inside a
    # tail-predicated one, in a VPT block, or a list of vector rows.
    V0='\000\000\000\000'
    NSC='\000\000\002\001'
    NSA='\000\000\042\005'
    CALLED='\000\000\046\005'
    CALLEDH='\000\042\046\205'
    SEC='\000\000\040\005'
    TS='\000\000\040\025' # FPCCR.TS: the callee's registers in the frame too
    ROWS='\000\000\002\000'
    LOOP='\000\000\162\001'
    VPT='\000\000\002\154'
    for g in coremark crypto stklim vloops vloops-clang; do
        text "$B/guest/armv81m-$g.elf" "$B/corpus/a81-$g.text" || continue
        seed "$B/corpus/a81-$g.text" "$g" "$Z$V0" "$NSA$V0" "$NSC$ROWS" \
            "$NSA$ROWS" "$SEC$ROWS" "$TS$LOOP" "$NSA$LOOP" "$NSC$VPT"
    done
    seeds "$SEEDS" "$NSA$V0" "$CALLED$V0" "$CALLEDH$V0" "$SEC$V0" "$TS$V0"
    seeds armv8m-tz-jit "$NSA$V0" "$CALLED$V0" "$CALLEDH$V0" "$SEC$V0" \
        '\000\100\042\005'"$V0"
    for d in armv81m-jit armv8m-jit armv7m-jit; do
        seeds "$d" "$Z$V0" "$NSC$V0" "$TS$V0"
    done
    ;;
ppc)
    # VLE, Book E, and VLE on two cores (CFG_CORE1, bit 11); then VLE
    # and Book E rewriting themselves.
    for g in coremark dhrystone alu; do
        text "$B/guest/ppc-$g.elf" "$B/corpus/ppc-$g.text" &&
            seed "$B/corpus/ppc-$g.text" "$g" "$Z" '\001\000\000\000' \
                '\000\010\000\000' "$SMC" '\001\100\000\000'
    done
    # And Book E with FINXE (bit 9): the EFPU seeds' round interrupt, and
    # efsmul's fast case giving way to the general path (ppc_fpu_mul) --
    # 120 s of mutating the word never set it, and a fast case that
    # ignored FINXE went unfound.
    # And rewriting themselves, on one core and on two.
    seeds "$SEEDS" '\001\000\000\000' '\001\010\000\000' '\001\002\000\000' \
        '\001\100\000\000' '\001\110\000\000'
    ;;
ppc-spe2)
    # Book E, and VLE, whose opcode 4 is the same; with the SPE off (bit
    # 2); rewriting itself; and any bytes as a program of SPE 2.1's
    # instructions (CFG_ROWS, bit 15), rounding to nearest and up (bits 3
    # and 4), for which the guest's text will do.
    ROWS='\001\200\000\000'
    for g in spe2dsp spedsp; do
        text "$B/guest/ppc-$g.elf" "$B/corpus/ppc-$g.text" &&
            seed "$B/corpus/ppc-$g.text" "$g" '\001\000\000\000' "$Z" \
                '\005\000\000\000' '\001\100\000\000' "$ROWS" '\021\200\000\000'
    done
    seeds "$SEEDS" '\001\000\000\000' "$Z" '\005\000\000\000' \
        '\001\100\000\000' '\021\000\000\000'
    seeds ppc-jit '\001\000\000\000'
    ;;
m68k)
    # As it is; with what a store to the device raises (CFG_IRQ, bit 7);
    # and as the Atari ST runs it, with deadlines and rounded bus cycles
    # (bits 5 and 6): each from ROM and rewriting itself.
    # llvm-objcopy, which text() prefers, reads no m68k ELF.
    O=$(grep -m1 '^M68K_GCC:' "$B/CMakeCache.txt" | cut -d= -f2)
    O=${O%gcc}objcopy
    for g in sys coremark crypto; do
        [ -f "$B/guest/m68k-$g.elf" ] || continue
        "$O" -O binary -j .text "$B/guest/m68k-$g.elf" "$B/corpus/m68k-$g.text" &&
            seed "$B/corpus/m68k-$g.text" "$g" "$Z" '\340\000\000\000' '\340\100\000\000'
    done
    seeds "$SEEDS" "$Z" "$SMC" '\200\000\000\000' '\200\100\000\000' \
        '\340\000\000\000' '\340\100\000\000'
    ;;
m68k-later)
    # As the 68000's, and four bytes more: a 68020 on its own; a 68030 and a
    # 68040 mapped, with the supervisor's tables apart, by the user (bit 0)
    # and by the supervisor in the user's; and a 68030 whose program's pages
    # are moved about, whose bus errors are mended.
    O=$(grep -m1 '^M68K_GCC:' "$B/CMakeCache.txt" | cut -d= -f2)
    O=${O%gcc}objcopy
    L20="$Z$Z"
    S30="$SMC"'\106\000\000\001'
    U30='\001\100\000\000\106\000\000\001'
    M30='\001\100\000\000\326\007\201\005'
    U40='\301\000\000\000\107\000\000\002'
    S40='\300\100\000\000\207\000\000\007'
    for g in sys coremark crypto; do
        [ -f "$B/guest/m68k-$g.elf" ] || continue
        "$O" -O binary -j .text "$B/guest/m68k-$g.elf" "$B/corpus/m68k-$g.text" &&
            seed "$B/corpus/m68k-$g.text" "$g" "$L20" "$U30" "$U40"
    done
    for d in "$SEEDS" m68k-jit; do
        seeds "$d" "$L20" "$S30" "$U30" "$M30" "$U40" "$S40"
    done
    cp "$ROOT"/tests/fuzz/regressions/m68k-later-jit/* "$C"/ 2>/dev/null || true
    ;;
virtio | virtio-board)
    # A driver's whole request, which random bytes seldom make.
    cp "$ROOT"/tests/fuzz/seeds/"$T"/* "$C"/ 2>/dev/null || true
    ;;
floppy)
    # One for each line of the two readers that was broken on purpose.
    cp "$ROOT"/tests/fuzz/seeds/floppy/* "$C"/
    ;;
elf)
    # Whole images, raw (the leading 1), from the build and the tree:
    # what a toolchain writes, for the fuzzer to take apart.
    for f in "$B"/guest/*.elf "$ROOT"/tests/guest/g4mh/*.elf; do
        [ -f "$f" ] || continue
        { printf '\001'; cat "$f"; } >"$C/seed-$(basename "$f" .elf)"
    done
    ;;
g4mh | g4mh-smp)
    # CC-RH's images are committed: the toolchain is not free to install.
    # So are the device seeds, from scripts/g4mh-build-seeds.sh. With
    # three PEs, each behind one PE and two (CFG_PE1, bit 11), and each of
    # those rewriting itself. And virtualized, with the counters on: in the
    # host's mode, and as guest 3 with the FPU and the FXU given to it.
    CFGS="$Z $SMC \000\200\000\002 \000\200\207\003"
    [ "$T" = g4mh-smp ] &&
        CFGS="$Z $SMC \000\010\000\000 \000\110\000\000 \000\210\207\003"
    for f in "$ROOT"/tests/guest/g4mh/*.bin; do
        # shellcheck disable=SC2086 # a word list on purpose
        seed "$f" "$(basename "$f" .bin)" $CFGS
    done
    for f in "$ROOT"/tests/fuzz/seeds/g4mh-jit/*.bin; do
        [ -z "${FUZZ_NO_DEVICE_SEEDS:-}" ] || break
        # shellcheck disable=SC2086
        seed "$f" "dev-$(basename "$f" .bin)" $CFGS
    done
    ;;
esac

# -timeout: an input running ten seconds has hung -- libFuzzer's own
# default is twenty minutes, which is most of a run spent on one input
# while the time limit says it fuzzed. A hang is reported like any other
# finding, as timeout-* beside the crashes; a later -timeout wins.
#
# -dict: the target's dictionary, tests/fuzz/dict/, unless FUZZ_NO_DICT=1
# -- the instructions that reach its devices, which mutating guest code
# does not happen on (docs/fuzzing.md, "Dictionaries").
DICT=
if [ -z "${FUZZ_NO_DICT:-}" ] && [ -f "$ROOT/tests/fuzz/dict/$ISA-jit.dict" ]; then
    DICT=-dict=$ROOT/tests/fuzz/dict/$ISA-jit.dict
fi
DIRS=$C
for m in $MORE; do
    [ -d "$B/corpus/$m" ] && DIRS="$DIRS $B/corpus/$m"
done
cd "$B/artifacts/$T"
# shellcheck disable=SC2086 # DICT is empty or one word, DIRS a list
FUZZ_STATS=1 exec "$B/tests/fuzz/$BIN" -max_len="$MAXLEN" \
    -max_total_time="$SECS" -timeout=10 $DICT "$@" $DIRS
