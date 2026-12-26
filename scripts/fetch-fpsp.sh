#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# fetch-fpsp.sh - Motorola's 68040 floating-point software package, into
# build/fpsp.
#
# What a 68040 leaves to software -- a sine, a denormalized operand, a packed
# one -- as Motorola wrote it for the part, from NetBSD's tree. Its licence,
# in each file, lets it be used, changed and passed on with its notice; it is
# a guest here and a reference, and nothing of it is in this tree.
# tests/m68k-check/fpsp_build.py makes an image of it and fpsp.py runs it on
# the emulated 68040 (docs/frontend/m68881.md).
#
# Pinned to a commit, so that a result names the sources that produced it.
# What is there already is not fetched again.

set -eu

COMMIT=56dfe6b2e4b4b0e50d4d07d795be9ec88d4f4b78
FROM=https://raw.githubusercontent.com/NetBSD/src/$COMMIT/sys/arch/m68k/fpsp
ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
OUT=$ROOT/build/fpsp
FILES="bindec binstr bugfix decbin do_func gen_except get_op kernel_ex
res_func round sacos sasin satan satanh scale scosh setox sgetem sint slog2
slogn smovecr srem_mod ssin ssinh stan stanh sto_res stwotox tbldo util
x_bsun x_fline x_operr x_ovfl x_snan x_store x_unfl x_unimp x_unsupp"

mkdir -p "$OUT"
cd "$OUT"
if [ ! -d "fpsp-$COMMIT" ]; then
    rm -rf part && mkdir part
    {
        echo "url = \"$FROM/fpsp.h\""
        echo 'output = "part/fpsp.h"'
        for f in $FILES; do
            echo "url = \"$FROM/$f.sa\""
            echo "output = \"part/$f.sa\""
        done
    } | curl -fsSL -A curl --parallel --max-time 300 -K -
    # Moved to its place once whole: a directory of that name is.
    mv part "fpsp-$COMMIT"
fi
echo "build/fpsp/fpsp-$COMMIT: $(find "fpsp-$COMMIT" -type f | wc -l) files"
