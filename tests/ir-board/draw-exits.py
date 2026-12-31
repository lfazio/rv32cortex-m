#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
draw-exits.py - inputs for fuzz-ir that are compares and side exits.

    draw-exits.py DIR COUNT [SEED]

Writes COUNT files into DIR, a new directory, for scripts/ir-board.sh and
scripts/ir-guest.py. What a compiled guest is full of -- an operation that
sets the flags, a branch on them, and the next one, which writes them over --
is in few of the corpus's inputs, a branch being one byte in ten and its
operands two values of a pool; and all that a lowering does about it asks for
the whole of it at once: a write that only the exit has to make
(emu_ir_sink), and the host's own flags read again by what follows.

So this knows where an instruction begins and what is in the pool (one() and
val(), fuzz_ir.c), and draws the relations: the flags of the operation just
made, or of its result, or of a compare; a branch on the same two values, on
the result against nought, on a condition read from the flags, or on two
others; operands equal, or one of a few numbers; the last two operands again,
either way about, or one of them and another, or against a number that has
something to do with the last, its negation above all, an add of one being a
subtract of the other; and an access, which is a barrier, now and then. One instruction in thirty is random bytes, after which
the rest is read as it falls.
"""
import os
import random
import sys

NOT_TAKEN = 0       # below 232: no branch
SMALL = (0, 1, 2, 3, 4, 13, 14, 15, 9, 31, 30, 0x86, 0xC0)  # interesting()
ENDS = (0, 1, 13, 14, 15, 13, 14)    # of the numbers: a sum of two overflows
M = 0xFFFFFFFF
TOP = 0x80000000


def numbers():
    """interesting()'s numbers that are no address: the byte of each."""
    k = {i: v for i, v in enumerate((0, 1, 2, 3, 7, 8, 31, 32, 33, 0xFF, 0x7FFF,
                                     0x8000, 0xFFFF, 0x7FFFFFFF, TOP, M))}
    k.update({29: 0x100, 30: 0xFFFFFF80, 31: 0x40000000})
    ways = (lambda v: v, lambda v: v + 4, lambda v: v + 1, lambda v: v - 4,
            lambda v: v ^ TOP, lambda v: v * 3, lambda v: ~v)
    out = {}
    for w, f in enumerate(ways):
        for i, v in k.items():
            out.setdefault(f(v) & M, w << 5 | i)
    return out


BYTE = numbers()
# those that an instruction can hold, or their negation: eight bits, or one
SHORT = tuple(v for v in BYTE for n in (min(v, -v & M),) if n < 256 or n & n - 1 == 0)


class Number(int):
    """An operand that is one, where an int is a value's place."""


class Input:
    def __init__(self, rnd):
        self.r = rnd
        self.dense = rnd.random() < 0.5     # compares, and little else
        cfg = rnd.randrange(256)
        # half on ARM's layout of the word, which has its own ways
        cfg2 = rnd.randrange(80) * 3 + (1 if rnd.random() < 0.5
                                        else rnd.choice((0, 2)))
        few = [rnd.choice(ENDS if self.dense else SMALL)
               if rnd.random() < 0.7 else rnd.randrange(256)
               for _ in range(4)]
        self.out = [cfg, cfg2]
        self.out += [rnd.choice(few) if rnd.random() < 0.8
                     else rnd.randrange(256) for _ in range(16)]
        self.out += [rnd.randrange(256) for _ in range(4 + 8 + 4)]
        self.n = 0          # values kept so far
        self.last = None    # the last two operands whose flags were set

    def b(self, *v):
        self.out += v

    # operands: each writes val()'s bytes and says which value it is
    def reg(self):
        self.b(2 * self.r.randrange(24), self.r.randrange(16))
        self.n += 1
        return self.n - 1

    def number(self, k=None):
        self.b(2 * self.r.randrange(24) + 1,
               self.r.choice(SMALL) if k is None else BYTE[k])
        return None if k is None else Number(k)

    def again(self, h):
        if isinstance(h, Number):
            return self.number(h)
        have = min(self.n, 32)
        if h is None or self.n - 1 - h >= have:
            return self.reg()
        back = self.n - 1 - h
        first = back + have * ((48 - back + have - 1) // have)
        self.b(self.r.choice(range(first, 256, have)))
        return h

    def any(self):
        p = self.r.random()
        if p < 0.45 and self.n:
            return self.again(self.n - 1 - min(int(self.r.expovariate(0.4)),
                                               min(self.n, 32) - 1))
        return self.number() if p < 0.7 else self.reg()

    def two(self):
        """Two operands, with something of the last two in them mostly."""
        r = self.r
        if self.last is None or r.random() < 0.35:
            a = self.any()
            b = self.any() if r.random() < 0.5 else self.number(
                r.choice((0, TOP)) if r.random() < 0.3 else r.choice(SHORT))
        else:
            a, b = self.last
            p = r.random()
            if p < 0.25 or b in (0, TOP) and isinstance(b, Number) and p < 0.5:
                pass
            elif p < 0.35:
                a, b = b, a
            elif p < 0.52:
                a, b = r.choice(((a, None), (b, None), (None, a), (None, b)))
            elif p < 0.62:
                b = Number(0)
            elif isinstance(b, Number):
                k = r.choice((-b, -b, -b, b + 1, b - 1, 1 - b, -1 - b)) & M
                b = Number(k if k in BYTE else 0)
            a = self.any() if a is None else self.again(a)
            b = self.any() if b is None else self.again(b)
        self.last = a, b
        return a, b

    def exit(self, a, b, d):
        """After an instruction that made `d` of `a` and `b`."""
        r = self.r
        if r.random() < (0.5 if self.dense else 0.35):
            self.b(NOT_TAKEN)
            return
        self.b(r.randrange(232, 256), r.choice((0, 1, 1, 2, 2)))
        p = r.random() * (0.85 if self.dense else 1)
        cond = r.randrange(256)
        if d is not None and self.dense and r.random() < 0.3:
            p = 0.7
        if p < 0.45 and a is not None and b is not None:
            self.again(a)
            self.again(b)
        elif p < 0.65 and self.last is not None:
            self.two()
        elif p < 0.85 and d is not None:
            self.again(d)
            self.number(0)
            if r.random() < 0.6:        # <, >=, <=, >: the sign, and V beside it
                cond = r.choice((2, 3, 6, 7))
        else:
            self.any()
            self.any()
        self.b(cond)

    def flags(self):
        how = self.r.choice((0, 1, 1, 1, 2, 2, 2, 3, 4))
        live = 0 if self.r.random() < 0.6 else self.r.randrange(16)
        self.b(how << 4 | live)

    def insn(self):
        r = self.r
        p = r.random()
        if self.dense and p > 0.06 and r.random() < 0.9:
            p = r.choice((0.1, 0.8))
        a = b = d = None
        setpc = 0 if r.random() < 0.85 else 255

        if p < 0.03:
            self.b(*(r.randrange(256) for _ in range(r.randrange(4, 12))))
            return
        if p < 0.45:                    # an operation, and its flags
            self.b(0, setpc, r.choice((0, 0, 0, 1, 1, 1, 2, 3, 4) +
                                      (() if self.dense else
                                       (5, 6, 7, 8, 9, 10, 11))))
            if r.random() < (0.7 if self.dense else 0.3):
                a, b = self.two()
            else:
                a = self.any()
                b = self.any() if r.random() < 0.9 else self.again(a)
            if r.random() < 0.8:
                self.b(0)
                self.flags()
            else:
                self.b(255)
        elif p < 0.52:                  # by an immediate
            self.b(3, setpc, r.randrange(8), r.choice(SMALL))
            a = self.any()
        elif p < 0.60:                  # of one operand
            self.b(4, setpc, r.choice((0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12)))
            a = self.any()
        elif p < 0.90:                  # flags, and a condition read of them
            self.b(11, setpc)
            a, b = self.two()
            self.flags()
            self.b(r.randrange(15), 0)
        elif p < 0.95:                  # a load
            self.b(7, setpc, r.randrange(256), r.randrange(8))
            a = self.any()
            self.b(255)
        else:                           # a store
            self.b(9, setpc, r.randrange(256), r.randrange(8))
            a = self.any()
            b = self.any()
            self.b(255)
            self.exit(a, b, None)
            return
        d = self.n
        self.n += 1
        if r.random() < 0.6:
            self.b(0, r.randrange(16))
        else:
            self.b(255)
        self.exit(a, b, d)


def draw(rnd):
    x = Input(rnd)
    # as many short ones: the next block's values have this one's numbers
    n = rnd.randrange(*rnd.choice(((2, 5), (2, 5), (3, 16), (3, 16), (24, 40))))
    x.b(n - 1)
    for _ in range(n):
        x.insn()
    x.b(rnd.randrange(256), rnd.randrange(256), rnd.randrange(256))
    return bytes(x.out)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__.split("\n\n")[1])
    out, count = sys.argv[1], int(sys.argv[2])
    rnd = random.Random(int(sys.argv[3]) if len(sys.argv) > 3 else 1)
    os.makedirs(out)  # refuses one that is there
    for i in range(count):
        with open(os.path.join(out, "e%05d" % i), "wb") as f:
            f.write(draw(rnd))


if __name__ == "__main__":
    main()
