#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# fetch-m68000-tests.sh - SingleStepTests' 68000 cases, into
# build/m68000-tests.
#
# A second reading of the 68000, from outside: single instructions with the
# state before and after them, and the bus between. MIT, by its own LICENSE;
# a reference like Sail and Spike, and nothing of it is in this tree.
# tests/m68k-check/sst.py runs them (docs/frontend/m68k.md).
#
# Pinned to a commit, so that a result names the cases that produced it.
# One that is there already is not fetched again.

set -eu

COMMIT=64b253116a3de04aaac4346c43680960dc9b67e5
FROM=https://codeload.github.com/SingleStepTests/m68000/tar.gz/$COMMIT
ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
OUT=$ROOT/build/m68000-tests

mkdir -p "$OUT"
cd "$OUT"
if [ ! -d "m68000-$COMMIT" ]; then
    curl -fsSL -A curl --max-time 900 -o part.tar.gz "$FROM"
    # Unpacked beside its place and then moved there: a directory of that
    # name is a whole one. Its owners and modes are not asked for.
    rm -rf part && mkdir part
    tar -xzf part.tar.gz -C part --no-same-owner --no-same-permissions
    mv "part/m68000-$COMMIT" .
    rm -rf part part.tar.gz
fi
echo "build/m68000-tests/m68000-$COMMIT: $(find "m68000-$COMMIT/v1" -type f | wc -l) files"
