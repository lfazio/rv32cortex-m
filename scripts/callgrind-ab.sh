#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# callgrind-ab.sh - host instructions of two runners, guest by guest.
#
#   scripts/callgrind-ab.sh OLD_RUNNER NEW_RUNNER [ROW ...]
#
# Runs each ROW under valgrind --tool=callgrind with both runners and
# prints, per row:
#
#   rv-dhry-jit   old 184871585 new 136968104  -25.91%  out 44e4cae9/44e4cae9  retired 9431234/9431256
#
# **Callgrind counts instructions, so a row is exact and layout cannot
# move it** -- which is what makes one run per side enough, and lets it
# run beside a build. It cannot see what a Cortex-M7 charges for a
# loop's shape, so an interpreter change is measured on the board too
# (CLAUDE.md).
#
# `out` hashes what the guest printed, less the lines that report its
# own timing, and `retired` is the instruction count: the two sides
# must agree on both, or the row is measuring two different runs. A
# guest that reads its clock may retire a few instructions more or less.
#
# The runners are binaries, not build directories. Build the old one
# from a worktree at the commit before (git worktree add --detach), not
# from a second build directory of this tree: that one becomes the new
# code the moment it is rebuilt (CLAUDE.md).
#
# Rows are LABEL names from the table below; with none, all of them.
# etrace-long.bin (the E-Trace guest traced for 1.9M instructions,
# docs/trace.md), ppc-spebench.elf and ppc-spedsp.elf are not among the
# figures' guests: point GUESTS at a host build's guest/ directory for
# their rows.
# g4mh-coremark.bin is not built by the tree -- it needs CC-RH: build it
# with scripts/g4mh-build-coremark.sh and copy it into GUESTS, or its
# rows say the image is missing.
# Guest images come from GUESTS (default build/figures/guest, which
# scripts/report-figures.sh builds at the defaults); profiles and logs go
# to OUT (default build/callgrind-ab).

set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
OLD=${1:?usage: callgrind-ab.sh OLD_RUNNER NEW_RUNNER [ROW ...]}
NEW=${2:?usage: callgrind-ab.sh OLD_RUNNER NEW_RUNNER [ROW ...]}
shift 2
G=${GUESTS:-$ROOT/build/figures/guest}
OUT=${OUT:-$ROOT/build/callgrind-ab}
mkdir -p "$OUT"
command -v valgrind >/dev/null || { echo "callgrind-ab: needs valgrind" >&2; exit 2; }

# LABEL|runner arguments, relative to $G
ROWS='rv-dhry-interp|dhrystone.bin
rv-dhry-jit|--jit dhrystone.bin
rv-whet-interp|whetstone.bin
rv-whet-jit|--jit whetstone.bin
rv-cm-interp|coremark.bin
rv-cm-jit|--jit coremark.bin
rv-bench-jit|--jit bench.bin
rv-isatest-jit|--jit isatest.bin
rv-etrace-interp|etrace-long.bin
rv-etrace-jit|--jit etrace-long.bin
a7-dhry-interp|armv7m-dhrystone.elf
a7-dhry-jit|--jit armv7m-dhrystone.elf
a7-cm-interp|armv7m-coremark.elf
a7-cm-jit|--jit armv7m-coremark.elf
a6-cm-interp|--frontend armv6m armv6m-coremark.elf
a6-cm-jit|--frontend armv6m --jit armv6m-coremark.elf
a8-cm-interp|--frontend armv8m armv8m-coremark.elf
a8-cm-jit|--frontend armv8m --jit armv8m-coremark.elf
a8tz-cm-interp|--frontend armv8m-tz armv8m-coremark.elf
a8tz-cm-jit|--frontend armv8m-tz --jit armv8m-coremark.elf
a81-cm-interp|--frontend armv81m armv81m-coremark.elf
a81-cm-jit|--frontend armv81m --jit armv81m-coremark.elf
a81-vl-jit|--frontend armv81m --jit armv81m-vloops.elf
a81tz-cm-interp|--frontend armv81m-tz armv81m-coremark.elf
a81tz-cm-jit|--frontend armv81m-tz --jit armv81m-coremark.elf
ppc-dhry-jit|--jit ppc-dhrystone.elf
ppc-cm-interp|ppc-coremark.elf
ppc-cm-jit|--jit ppc-coremark.elf
ppc-whet-interp|ppc-whetstone.elf
ppc-whet-jit|--jit ppc-whetstone.elf
ppc-spebench-jit|--jit ppc-spebench.elf
ppc-spedsp-jit|--jit ppc-spedsp.elf
g4-cm-interp|--frontend g4mh --load 0x80000000 g4mh-coremark.bin
g4-cm-jit|--frontend g4mh --load 0x80000000 --jit g4mh-coremark.bin
m68k-cm-interp|m68k-coremark.elf
m68k-cm-jit|--jit m68k-coremark.elf
m68k-crypto-interp|m68k-crypto.elf
m68k-crypto-jit|--jit m68k-crypto.elf'

total() { # PREFIX RUNNER ARGS...: host instructions of one run
    p=$1 b=$2
    shift 2
    # stdin from /dev/null: the runner reads it as the guest's console,
    # and here it is the row list -- the first run swallowed the rest.
    valgrind --tool=callgrind --callgrind-out-file="$p.cg" "$b" "$@" \
        </dev/null >"$p.log" 2>&1 || true
    callgrind_annotate "$p.cg" 2>/dev/null | grep 'PROGRAM TOTALS' |
        awk '{gsub(",", "", $1); print $1}'
}

guestout() { # LOG: a hash of the guest's own lines, less its timing
    sed -n '/^backend /,/^-- done --/p' "$1" |
        grep -v -E 'backend|Microseconds|Dhrystones per|MIPS|Whetstones|Iterations/Sec|Total time|Total ticks|Duration' |
        md5sum | cut -c1-8
}

# How each runner was linked, from the cache beside it: GCC's default LTO
# partitioning moved one frontend's row by 1.07% for a change to another's
# files (docs/performance.md, "One LTO partition, for A/Bs"), so an A/B
# builds both sides -DEMU_LTO_PARTITION=one, and two that differ are
# measuring the partitioning as well.
partition() { # RUNNER
    c=$(dirname -- "$1")/CMakeCache.txt
    if [ ! -f "$c" ]; then
        echo "unknown"
    elif grep -q '^RV32_LTO:BOOL=OFF' "$c"; then
        echo "no-lto"
    else
        p=$(sed -n 's/^EMU_LTO_PARTITION:STRING=//p' "$c")
        [ -n "$p" ] || p=$(sed -n 's/^CMAKE_EXE_LINKER_FLAGS:STRING=.*-flto-partition=\([a-z0-9]*\).*/\1/p' "$c")
        echo "${p:-default}"
    fi
}
po=$(partition "$OLD")
pn=$(partition "$NEW")
if [ "$po" = "$pn" ]; then
    echo "lto partition: $po on both sides"
else
    echo "lto partition: old $po, new $pn -- these differ, so the rows measure that too"
fi

# A row asked for and not in the table is a typo, and silence would read
# as "nothing to report".
for r in "$@"; do
    echo "$ROWS" | grep -q "^$r|" || { echo "callgrind-ab: no row '$r'" >&2; exit 2; }
done

echo "$ROWS" | while IFS='|' read -r label args; do
    if [ $# -gt 0 ]; then
        want=0
        for r in "$@"; do [ "$r" = "$label" ] && want=1; done
        [ $want = 1 ] || continue
    fi
    # The last word of a row is its image; the rest are runner options.
    img=${args##* }
    opts=${args% *}
    [ "$opts" = "$args" ] && opts=""
    if [ ! -f "$G/$img" ]; then
        printf '%-18s (no %s in %s)\n' "$label" "$img" "$G"
        continue
    fi
    # shellcheck disable=SC2086 # opts is a word list on purpose
    o=$(total "$OUT/$label.old" "$OLD" $opts "$G/$img")
    # shellcheck disable=SC2086
    n=$(total "$OUT/$label.new" "$NEW" $opts "$G/$img")
    ro=$(grep -a -m1 '^  retired' "$OUT/$label.old.log" | awk '{print $2}')
    rn=$(grep -a -m1 '^  retired' "$OUT/$label.new.log" | awk '{print $2}')
    # Both sides stopping at one fault agree on everything below: two rows
    # timed the same lockup, their images linked for an older memory map.
    st=$(grep -a -h -m1 '^emu: core [0-9]* stopped' "$OUT/$label.old.log" "$OUT/$label.new.log" | head -1)
    if [ -n "$st" ]; then
        printf '%-18s (not measured: %s)\n' "$label" "$st"
        continue
    fi
    awk -v l="$label" -v o="$o" -v n="$n" \
        -v go="$(guestout "$OUT/$label.old.log")" -v gn="$(guestout "$OUT/$label.new.log")" \
        -v ro="$ro" -v rn="$rn" 'BEGIN {
            if (o == "" || n == "" || o == 0) { printf "%-18s (a run failed: see the logs)\n", l; exit }
            printf "%-18s old %13d new %13d  %+7.2f%%  out %s/%s  retired %s/%s\n",
                   l, o, n, 100 * (n - o) / o, go, gn, ro, rn }'
done
