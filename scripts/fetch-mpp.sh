#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# fetch-mpp.sh - Zerkman's MPP viewer for the Atari ST, into build/mpp.
#
# Four routines that show more colours than the machine has, by writing its
# palette while a line is drawn, one of them with every border open; and the
# converter that says which pixel each write is for. They ran on STs and
# STEs, so where they put a colour is where the machine does. WTFPL, by its
# own COPYING; a reference, and nothing of it is in this tree.
# tests/m68k-check/mpp.py runs them (docs/frontend/atarist.md).
#
# Pinned to a commit, so that a result names the routines that gave it. One
# that is there already is not fetched again.

set -eu

COMMIT=2ba52a43a992cd5a63e84a03a3ce9b90d5dda0fd
FROM=https://codeberg.org/zerkman/mpp/archive/$COMMIT.tar.gz
ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
OUT=$ROOT/build/mpp

mkdir -p "$OUT"
cd "$OUT"
if [ ! -d "mpp-$COMMIT" ]; then
    curl -fsSL -A curl --max-time 120 -o part.tar.gz "$FROM"
    # Unpacked beside its place and then moved there: a directory of that
    # name is a whole one. Its owners and modes are not asked for.
    rm -rf part && mkdir part
    tar -xzf part.tar.gz -C part --no-same-owner --no-same-permissions
    mv part/mpp "mpp-$COMMIT"
    rm -rf part part.tar.gz
fi
echo "build/mpp/mpp-$COMMIT: $(find "mpp-$COMMIT" -name 'mode*.s' | wc -l) routines"
