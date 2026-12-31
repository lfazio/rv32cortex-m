#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# check-icache-sync.sh - the JIT's cache maintenance on an F746, asked where
# its absence shows.
#
#   scripts/check-icache-sync.sh [TREE]     # TREE: this one by default
#
# A Cortex-M7 fetches what it wrote as data only once the data is cleaned out of
# the D-cache and the old instructions are out of the I-cache (board_sync_icache,
# src/platform/mcu/cache.c). A firmware as it ships cannot show whether that is
# done: the JIT's buffer begins in DTCM, which no cache is in front of, and with
# all of the maintenance taken out it runs CoreMark as before. So the buffer is
# moved up past it here, to SRAM1 (EMU_LAYOUT_PAD_BSS), and is small enough to be
# compacted (EMU_JIT_CODE_BYTES), and two guests run:
#
#   coremark   the blocks as they are made, the links between them and the
#              compactions: without any one of the three it does not finish
#   remap      a page of code replaced under a block that is linked to it
#              (tests/guest/remap.c): the jump written over a retired block
#
# Each piece of the maintenance taken out alone fails one of the two:
# docs/backend/thumb2.md has the table.
#
# Exit 0 if both ran right, 1 if one did not, 2 if a build failed or the buffer was
# not in SRAM1, which would have asked nothing. EMU_PROBE names the probe when more
# than one is attached. Under two minutes.

set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
TREE=$(CDPATH='' cd -- "${1:-$ROOT}" && pwd)
OUT=${BOARD_OUT:-$ROOT/build/board}
NM=${NM:-arm-none-eabi-nm}
bad=0

# one GUEST SECONDS WANTED-LINE...: every line in the capture, and a clean end.
one() {
    guest=$1
    secs=$2
    shift 2
    BOARD_SRC=$TREE "$ROOT/scripts/board-measure.sh" "icache-$guest" "$secs" \
        -DRV32_GUEST="$guest" -DCOREMARK_ITERATIONS=40 \
        -DEMU_JIT_CODE_BYTES=16384 -DEMU_LAYOUT_PAD_BSS=65536 >/dev/null || exit 2
    elf=$OUT/icache-$guest/src/platform/stm32f746/emu-stm32f746.elf
    at=$("$NM" "$elf" | sed -n 's/ [bB] g_static_code$//p')
    # DTCM is the first 64 KB of the RAM, from 20000000H
    if [ -z "$at" ] || [ $((0x$at)) -lt $((0x20010000)) ]; then
        echo "check-icache-sync: the JIT's buffer is at ${at:-?}, not in SRAM1"
        exit 2
    fi
    for want in "$@" "emu-result exit=0 exited=1 capped=0"; do
        if ! tr -d '\r' <"$OUT/icache-$guest.txt" | grep -a -q -e "$want"; then
            echo "check-icache-sync: $guest: no \"$want\" ($OUT/icache-$guest.txt)"
            bad=1
            return
        fi
    done
    echo "check-icache-sync: $guest ran right from a buffer at $at"
}

one coremark 20 'crclist *: 0xe714' 'crcmatrix *: 0x1fd7' 'crcstate *: 0x8e3a' \
    'compact *[1-9]'
one remap 8 '^REMAP-OK'
exit $bad
