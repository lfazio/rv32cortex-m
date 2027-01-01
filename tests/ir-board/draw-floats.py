#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
draw-floats.py - inputs for fuzz-ir that are vectors of single-precision
numbers no unit agrees about.

    draw-floats.py DIR COUNT [SEED]

Writes COUNT files into DIR, a new directory, for scripts/ir-guest.py and
scripts/ir-board.sh. Helium takes a subnormal for nought, signals for a quiet
NaN that is asked to be equal, and has an answer of its own for the least of a
signalling one; so its lowering looks at the flags after each register of a
group, and gives what is doubtful to a loop of VFP's (lower_vfop_mve). Of
1,286 inputs with such operations, drawn as draw-vectors.py draws, not one had
an element that the loop was there for: with its call taken out they agreed.

So the elements of a group are put in here before an operation is made on
them: most of them ordinary, one or several of a kind that is not, at places
that make the first register one without any and a later one not. An input is
a few such operations, on the same three groups, whose results are the next
ones' operands (one() and its kinds 22 and 25, fuzz_ir.c).
"""
import os
import random
import sys

# k_special's: 0, -0, 1, -1; least and greatest subnormal, least and greatest
# normal; infinities; quiet, signalling and negative NaN; just under 1, just
# over the least normal, 3
PLAIN = (0, 1, 2, 3, 2, 3, 13, 15)
ODD = (4, 4, 5, 5, 6, 6, 14, 10, 11, 12, 7, 8, 9)
MIN, SGNJ, COUNT = 15, 17, 24


class Input:
    def __init__(self, rnd):
        self.r = r = rnd
        self.lg = r.choice((0, 1, 1, 2, 2, 3))
        self.lanes = 4 << self.lg
        groups = r.sample(range(32 >> self.lg), 3)
        if r.random() < 0.15:
            groups[1] = groups[0]       # vfabs's, x * x
        if r.random() < 0.15:
            groups[2] = groups[1]       # in place
        self.vs2, self.vs1, self.vd = groups
        self.out = [r.randrange(256), r.randrange(240)]
        self.out += [r.randrange(256) for _ in range(32)]
        self.out.append(0)
        self.n = 0

    def b(self, *v):
        self.out += v

    def vfop(self, op, vl, fill=None, rtz=False, vf=False, masked=False):
        r = self.r
        self.n += 1
        self.b(r.randrange(10) * 23 + 22, r.randrange(256))
        if op < MIN:
            self.b(op + MIN * r.randrange(10))
        else:           # the high ones, and from 200 a conversion toward zero
            at = [o for o in (range(200, 256) if rtz else range(150, 200))
                  if o % (COUNT - MIN) == op - MIN]
            self.b(r.choice(at))
        self.b(self.lg, self.vd, 255, self.vs2, self.vs1, r.randrange(32),
               int(masked), int(vf))
        if vl == self.lanes:
            self.b(0)
        else:
            self.b(255, vl)
        if fill is None:
            self.b(255)
        else:
            to, what, count = fill
            self.b({0: 1, 1: 2, 2: 0}[to], what, count)
        if vf:
            self.b(1, r.choice(ODD if r.random() < 0.3 else PLAIN))
        self.b(0)       # no branch

    def fill(self, to, what, count):
        """The first `count` elements of a source, and nothing else done."""
        self.vfop(SGNJ, 0, (to, what, count))

    def compare(self, vl, vf, masked):
        r = self.r
        self.n += 1
        self.b(r.randrange(249, 252), r.randrange(256), 5 * r.randrange(51) + 4,
               4 * r.randrange(64), 2, self.lg, int(masked), r.randrange(32))
        if vl == self.lanes:
            self.b(0)
        else:
            self.b(255, vl)
        self.b(r.randrange(6), int(vf), self.vs2, self.vs1, 255, r.randrange(32))
        if vf:          # a number, a small one mostly: a subnormal
            self.b(2 * r.randrange(24) + 1, r.randrange(256))
        self.b(0)       # no branch

    def draw(self):
        r = self.r
        for _ in range(r.randrange(1, 4)):
            for to in range(3):
                if r.random() < 0.6:
                    self.fill(to, r.choice(PLAIN), self.lanes)
                    if r.random() < 0.6:        # at `n`, or from there down to `m`
                        n = r.randrange(1, self.lanes + 1)
                        self.fill(to, r.choice(ODD), n)
                        if n > 1:
                            m = n - 1 if r.random() < 0.6 else r.randrange(n)
                            self.fill(to, r.choice(PLAIN), m)
            for _ in range(r.randrange(1, 3)):
                vl = self.lanes if r.random() < 0.6 else r.randrange(self.lanes + 1)
                vf, masked = r.random() < 0.35, r.random() < 0.35
                if r.random() < 0.25:
                    self.compare(vl, vf, masked)
                else:
                    self.vfop(r.randrange(COUNT), vl, vf=vf, masked=masked,
                              rtz=r.random() < 0.5)
        self.out[34] = min(self.n, 40) - 1
        self.b(0)       # on, at the end
        return bytes(self.out)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__.split("\n\n")[1])
    out, count = sys.argv[1], int(sys.argv[2])
    rnd = random.Random(int(sys.argv[3]) if len(sys.argv) > 3 else 1)
    os.makedirs(out)  # refuses one that is there
    for i in range(count):
        with open(os.path.join(out, "f%05d" % i), "wb") as f:
            f.write(Input(rnd).draw())


if __name__ == "__main__":
    main()
