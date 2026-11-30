#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# fetch-etrace-ref.sh - the E-Trace reference flow, into build/etrace-ref.
#
# The Efficient Trace for RISC-V specification names its reference
# implementations (chapter 10): the Siemens Python models of the
# encoder and the decoder, in the specification's own repository under
# referenceFlow/. They are the oracle for this emulator's trace encoder
# (docs/trace.md) as Sail and Spike are for its instructions: fed the
# same retirement sequence, the reference encoder must produce the same
# packets, and the reference decoder must turn this encoder's packets
# back into the emulator's own pc trace. Nothing of it is in this tree.
#
# Licence: referenceFlow's scripts are BSD-2-Clause (Siemens), its
# LICENSES directory BSD-2-Clause and MIT; the specification text is
# CC-BY-4.0. This project takes nothing from GPL code, not even as an
# oracle; these are not GPL.
#
# The commit is pinned, so that a result names the model that produced
# it. Override with ETRACE_REF_COMMIT to try another.
#
# Usage:
#   scripts/fetch-etrace-ref.sh        # build/etrace-ref/referenceFlow/
#   ETRACE_REF_DIR=/elsewhere scripts/fetch-etrace-ref.sh

set -euo pipefail

here=$(cd -- "$(dirname -- "$0")/.." && pwd)
commit=${ETRACE_REF_COMMIT:-6e56740cebb9254b43963017cd5b2542819274e6}
dir=${ETRACE_REF_DIR:-$here/build/etrace-ref}
stamp=$dir/.commit

if [ -f "$stamp" ] && [ "$(cat "$stamp")" = "$commit" ]; then
    echo "etrace-ref: $dir at $commit"
    exit 0
fi

rm -rf "$dir"
git init -q "$dir"
git -C "$dir" remote add origin https://github.com/riscv-non-isa/riscv-trace-spec.git
git -C "$dir" fetch -q --depth 1 origin "$commit"
git -C "$dir" checkout -q FETCH_HEAD
echo "$commit" > "$stamp"
echo "etrace-ref: $dir at $commit"
