#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
draw-native.py - inputs for fuzz-ir that are a Cortex-M's floating point.

    draw-native.py DIR COUNT [SEED]

Writes COUNT files into DIR, a new directory, for scripts/ir-guest.py and
scripts/ir-board.sh. EMU_IR_NATIVE is for the three targets in 256 that have
it, and the corpus is grown by what x86-64 covers, where one of them is a call:
so each input here has such a target, and more than half of its instructions are
rows of up to four (one()'s kind 13 and vfp(), fuzz_ir.c). Between them is
everything else that the other kinds make, since what the lowering keeps in the
host's registers from one to the next is what anything may come in between of.
"""
import os
import random
import sys

CFG2 = (208, 220, 232, 232)     # build()'s has_vfp, and the last ARMv8.1-M's
# What may trap -- a load, a store, a helper -- ends most of the blocks it is
# in: two inputs in three are without.
QUIET = [k for k in range(23) if k not in (8, 9, 10, 14, 20, 21)]


def one(r):
    out = [r.randrange(256), r.choice(CFG2)]
    out += [r.randrange(256) for _ in range(16 + 4 + 8)]    # r, flags, f
    out += [r.randrange(256) for _ in range(4)]             # FPSCR's
    hard = r.random() < 0.5
    out += [r.randrange(256) if hard or r.random() < 0.2 else r.choice((2, 3, 11, 12, 13, 134))
            for _ in range(32)]
    out += [r.randrange(256) for _ in range(4)]             # memory's
    n = r.randint(4, 30)
    out.append(n - 1)
    vfp = r.choice((0.4, 0.6, 0.8))
    # a third of them over all of the file, which the host's d0-d7 cannot hold
    low = r.choice((0, 0, 180))
    kinds = r.choice((QUIET, QUIET, range(23)))
    if r.random() < 0.3:        # nothing between that makes it forget them
        vfp = 1.0
    for _ in range(n):
        if r.random() < vfp:
            out.append(13 + 23 * r.randrange(10))
            k = r.randrange(4)
            out.append(k)
            for _ in range(k + 1):
                what = r.randrange(100)
                if what < 75:   # an instruction: three registers, and an IT's
                    out += [r.randrange(176)] + [r.randrange(low, 256) for _ in range(3)]
                    out += [r.randrange(30, 256)]
                    if out[-1] < 64:
                        out.append(r.randrange(256))
                elif what < 88: # FPUT, of a value computed already or a register
                    out += [r.randrange(176, 200), r.randrange(48, 256), r.randrange(low, 256)]
                elif what < 95:
                    out += [r.randrange(200, 224), r.randrange(low, 256)]
                else:           # FPSCR's, out and in
                    out += [r.randrange(224, 256), r.randrange(48, 256)]
        else:
            out.append(r.choice(kinds) + 23 * r.randrange(10))
            out += [r.randrange(256) for _ in range(r.randint(2, 8))]
    return bytes(out[:511])


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    r = random.Random(int(sys.argv[3]) if len(sys.argv) > 3 else 1)
    os.makedirs(sys.argv[1])
    for k in range(int(sys.argv[2])):
        with open(os.path.join(sys.argv[1], "native-%05d" % k), "wb") as f:
            f.write(one(r))


if __name__ == "__main__":
    main()
