#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
draw-native.py - inputs for fuzz-ir that are a Cortex-M's floating point.

    draw-native.py DIR COUNT [SEED]

Writes COUNT files into DIR, a new directory, for scripts/ir-guest.py and
scripts/ir-board.sh. EMU_IR_NATIVE is for the three targets in 256 that have
it, and the corpus is grown by what x86-64 covers, where one of them is a call:
so each input here has such a target, and more than half of its instructions are
rows of up to four (one()'s kind 13, vfp(), mve() and mve_mem(), fuzz_ir.c). Between them is
what the other kinds make, since what the lowering keeps in the host's registers
from one to the next is what anything may come in between of.

What is written has to be read as it was meant: each of these knows how many
bytes its reader takes. For a week they were one short, and the thirty rows of
an input were two and a half instructions.
"""
import os
import random
import sys

CFG2 = (208, 220, 232, 232, 232)    # build()'s has_vfp; the last, ARMv8.1-M's
# in mve()'s table: VPSEL, those with an Rm, those added to a register, and those
# that have an answer
MVE_OPS, MVE_P0, MVE_X, MVE_A, MVE_ANS = \
    15, (4,), (7, 8, 9, 14), (11, 12), (9, 10, 11, 12, 13)


def value(r):
    """val()'s byte: one of the values that there are, and no second byte."""
    return r.randrange(48, 256)


def native(r, v81, low, mem):
    """vfp()'s bytes for one, and whether a value comes of it."""
    def reg():
        return 192 + r.randrange(20) if low is None else r.randrange(low, 256)
    what = r.randrange(100)
    if what >= 95:                  # FPSCR, out and in
        k = r.randrange(224, 256)
        return ([k, value(r)], False) if k >= 240 else ([k], True)
    if what >= 88:                  # a register of the file, out
        return [r.randrange(200, 224), reg()], True
    if what >= 75:                  # and in
        return [r.randrange(176, 200), value(r), reg()], False
    k = r.randrange(144, 176) if r.random() < mem else r.randrange(176)
    if k >= 144 and v81:            # an access of Helium's: mve_mem()
        # q0-q4's stay in the RAM, nearly all: one that is refused ends the block
        where = r.randrange(160) if low is None and r.random() < 0.95 else r.randrange(256)
        out = [k, r.randrange(256), where, reg(), r.randrange(256)]
        if out[-1] >= 128:
            out.append(value(r))
        out.append(value(r) if out[2] >= 240 else r.randrange(256))
        return out + [r.randrange(256)], False
    out = [k, reg(), reg(), reg()]
    if k < 88 or not v81:
        out.append(r.randrange(30, 256))
        if out[-1] < 64:            # under a condition
            out.append(r.randrange(256))
        return out, False
    masked = r.randrange(256)
    out.append(masked)
    if masked >= 90 or k % MVE_OPS in MVE_P0:
        out.append(value(r))
    if k % MVE_OPS in MVE_X:
        out += [value(r), r.randrange(256)]
    elif k % MVE_OPS in MVE_A:
        out.append(value(r))
    return out, k % MVE_OPS in MVE_ANS


def between(r):
    """Another kind, of which the lowering forgets nothing for most."""
    what = r.randrange(10)
    if what < 3:                    # two values, no flags
        return [23 * r.randrange(10), r.randrange(256), r.randrange(256), value(r), value(r),
                r.randrange(96, 256)]
    if what < 5:                    # one and a constant
        return [3 + 23 * r.randrange(10), r.randrange(256), r.randrange(256), r.randrange(256),
                value(r)]
    if what < 8:                    # a register, written and read
        return [12 + 23 * r.randrange(10), r.randrange(256), r.randrange(256), 1, value(r)]
    return [r.randrange(23) + 23 * r.randrange(10)] + \
        [r.randrange(256) for _ in range(r.randint(2, 8))]


def one(r):
    out = [r.randrange(256), r.choice(CFG2)]
    v81 = out[1] == 232
    out += [r.randrange(256) for _ in range(16 + 4 + 8)]    # r, flags, f
    out += [r.randrange(256) for _ in range(4)]             # FPSCR's
    hard = r.random() < 0.5
    out += [r.randrange(256) if hard or r.random() < 0.2 else r.choice((2, 3, 11, 12, 13, 134))
            for _ in range(32)]
    out += [r.randrange(256) for _ in range(4)]             # memory's
    n = r.randint(4, 30)
    out.append(n - 1)
    # nothing between, that makes it forget what it keeps, for a third of them;
    # and a third over all of the file, which the host's d0-d7 cannot hold
    vfp = r.choice((0.5, 0.7, 0.85, 1.0, 1.0))
    low = r.choice((0, 0, 180))
    # Half of them accesses, for some, and the whole file: an access of two or four
    # registers moves those that the host has somewhere else.
    # And some in q0-q4 alone, one more than the host has: what it holds half of, or
    # has the other half of in another place, is then what comes next.
    mem = r.choice((0.2, 0.2, 0.5, 0.35))
    if mem == 0.5:
        vfp, low = 1.0, 0
    elif mem == 0.35:
        vfp, low = 1.0, None
    for _ in range(n):
        if r.random() < vfp:
            k = r.randrange(4)
            out += [13 + 23 * r.randrange(10), r.randrange(256), k]
            some = False
            for _ in range(k + 1):
                b, answer = native(r, v81, low, mem)
                out += b
                some = some or answer
        else:
            out += between(r)
            some = True
        if some:                    # one()'s end: to a register, perhaps
            out.append(r.randrange(256))
            if out[-1] < 160:
                out.append(r.randrange(256))
        out.append(r.randrange(232))    # and no branch, which ends most of them
    return bytes(out[:1023])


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
