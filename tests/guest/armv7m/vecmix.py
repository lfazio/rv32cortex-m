#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""vecmix.py - write blocks of ARMv8.1-M's vector instructions, at random.

fpmix.py's for Helium, whose registers are the scalar unit's as well: every
encoding of scripts/mve-table.py that computes, in rows, in VPT blocks and in
tail-predicated loops, between loads and stores, arithmetic of singles in the
same registers, modes that change and accesses that are refused. fpmix.c runs
them, and prints a sum of all that each left.

    vecmix.py [--seed N] [--blocks N] > vecmix-rows.S

Nothing here says what an answer is: tests/armv7m-diff has a Cortex-M55's to
each instruction alone, and the two backends have to agree on the rows.
"""

import argparse
import importlib.util
import os
import random
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
sys.path.insert(0, HERE)
import fpmix  # noqa: E402


def load(name, *path):
    spec = importlib.util.spec_from_file_location(name, os.path.join(ROOT, *path))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


mve = load("mve_table", "scripts", "mve-table.py")

# A format's letters that are general registers: where, and how the number is
# made of the field. And the vectors'.
CORE = {"r": (0, 15, 1, 0), "t": (12, 15, 1, 0), "N": (16, 15, 1, 0),
        "D": (13, 7, 2, 0), "g": (20, 7, 2, 1), "f": (17, 7, 2, 0),
        "k": (1, 7, 2, 1)}
VECS = {"d": 13, "n": 17, "m": 1}
MEMORY = set("oOlGH")
# What the architecture leaves unpredictable in a VPT block; and there are no
# two of these in one.
NOT_IN_BLOCK = {"VMOVGQ", "VMOVQG", "VMOVRR", "VMOVQQ", "VPST", "VCTP"}
VPST = 0xFE310F4D


def letters(row):
    f = row.fmt
    return [f[i + 1] for i in range(len(f) - 1) if f[i] == "%"]


ROWS = [r for r in mve.TABLE if not set(letters(r)) & MEMORY and r.op != "VPST"]
PLAIN = [r for r in ROWS if r.op not in NOT_IN_BLOCK]

FRAME = fpmix.FRAME.replace("""\
    add     r0, r10, #128
    ldm     r0, {r0-r7}
""", """\
    ldr     r0, [r10, #148]
    vmsr    p0, r0
    add     r0, r10, #128
    ldm     r0, {r0-r7}
    mov     r6, r8                      @ the narrower accesses': a low one
""").replace("""\
    mrs     r1, apsr
""", """\
    mrs     r1, apsr
    vmrs    r0, p0
    str     r0, [r10, #172]
""")


class Block(fpmix.Block):
    def __init__(self, rng):
        super().__init__(rng, "m55")
        self.low = [0, 1, 2, 3, 4, 5, 7]
        self.qs = rng.sample(range(8), rng.choice([2, 3, 4, 8]))
        self.pool = [2 * q + h for q in self.qs for h in (0, 1)]
        # Mostly of what compiled code has
        self.rows = rng.choice([ROWS, [r for r in ROWS if ".f" in r.fmt],
                                [r for r in ROWS if r.op.startswith("VQ")] +
                                rng.sample(ROWS, 20)])

    def word(self, rows):
        """One of them, its general registers of these."""
        while True:
            row = self.r.choice(rows)
            w = row.random(self.r)
            for c in letters(row):
                if c in VECS:
                    w = w & ~(7 << VECS[c]) | self.r.choice(self.qs) << VECS[c]
                elif c in CORE:
                    sh, mask, mul, add = CORE[c]
                    n = [x for x in self.low if x % mul == add]
                    w = w & ~(mask << sh) | self.r.choice(n) // mul << sh
            if row.op in ("VCMP", "VCMPF"):
                w &= ~0x0040E000  # a compare, and not a VPT
            if mve.decode(w) is row:
                return w

    def inst(self, rows=None):
        return ".inst.w 0x%08x" % self.word(rows or self.rows)

    def structures(self):
        """VLD2, VLD4 or theirs: one of them, or all that a structure needs."""
        r = self.r
        n = r.choice([2, 4])
        size = r.randrange(3)
        first = r.randrange(9 - n)
        at = r.randrange(0, fpmix.BUF - 16 * n + 1, 1 << size)
        regs = "{%s}" % ", ".join("q%d" % (first + k) for k in range(n))
        which = range(n) if r.randrange(2) else [r.randrange(n)]
        out = ["add.w r6, r8, #%d" % at]
        for k in which:
            back = "!" if k == which[-1] and r.randrange(3) == 0 and at <= 64 else ""
            out.append("v%s%d%d.%d %s, [r6]%s" % (r.choice(["ld", "st"]) if k == which[0] else
                                                  out[-1][1:3], n, k, 8 << size, regs, back))
        g = self.g()
        return out + ["add.w %s, %s, r6" % (g, g), "mov r6, r8"]

    def moving(self, size=None):
        """An access that is not [r6, #n]: it writes r6 back, or there is no such
        memory, or it is not aligned. None of these in a VPT block, which has room
        for nothing else."""
        r = self.r
        k = r.randrange(8)
        if k < 3 and size is None:
            return self.structures()
        if k < 6:
            op = self.access(size)
            head, at = op[:-1].rsplit("#", 1)
            if r.randrange(2):
                op = head + "#" + at + "]!"
            else:
                op = head.rsplit(",", 1)[0] + "], #" + r.choice(["", "-"]) + at
            g = self.g()
            return [op, "add.w %s, %s, r6" % (g, g), "mov r6, r8"]
        ops = self.vpt(size) if r.randrange(2) else [self.access(size)]
        if k == 6:
            # A store's bus error comes behind it, and fpmix.c's handler steps over
            # an instruction: loads.
            ops = [re.sub(r"vstr(.)\.", r"vldr\1.u", op) for op in ops]
        return ["mov r6, r9" if k == 6 else "add.w r6, r8, #%d" % r.choice([1, 2, 4, 6])] + \
            ops + ["mov r6, r8"]

    def access(self, size=None):
        """Of r8's buffer: as it is in memory, or narrower there."""
        r = self.r
        if size is None:
            size = r.randrange(3)
        inner = r.randrange(size + 1) if r.randrange(3) == 0 else size
        load = r.randrange(2)
        at = r.randrange(0, fpmix.BUF - 16 - 16, 1 << inner)
        at = min(at, 127 << inner)
        if r.randrange(3) == 0:
            at &= ~15
        kind = r.choice("su") if load and inner != size else "u" if load else ""
        if not load:
            return "vstr%s.%d q%d, [r6, #%d]" % ("bhw"[inner], 8 << size,
                                                r.choice(self.qs), at)
        return "vldr%s.%s%d q%d, [r6, #%d]" % ("bhw"[inner], kind, 8 << size,
                                              r.choice(self.qs), at)

    def members(self, n, size=None):
        rows = [x for x in self.rows if x in PLAIN]
        return [self.access(size) if self.r.randrange(5) == 0
                else self.inst(rows) for _ in range(n)]

    def vpt(self, size=None):
        r = self.r
        m = r.randrange(1, 16)
        n = 4 - next(k for k in range(4) if m >> k & 1)
        bits = (m >> 3) << 22 | (m & 7) << 13
        if r.randrange(2):
            head = VPST | bits
        else:
            while True:
                w = self.word([x for x in ROWS if x.op in ("VCMP", "VCMPF")])
                head = w | bits
                if mve.decode(head) is not None:
                    break
        return [".inst.w 0x%08x" % head] + self.members(n, size)

    def loop(self):
        r = self.r
        size = r.randrange(3)
        count = r.choice([1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 33, 40])
        body = []
        for _ in range(r.randint(1, 4)):
            k = r.randrange(8)
            if k == 0:
                body += self.vpt(size)
            elif k == 1 and r.randrange(3) == 0:
                body += self.moving(size)
            elif k < 3:
                body.append(self.access(size))
            elif k == 3:
                body.append(self.arith())
            else:
                body += self.members(1, size)
        label = len(self.out)
        return (["movs r7, #%d" % count, "dlstp.%d lr, r7" % (8 << size),
                 "7%d:" % label] + body + ["letp lr, 7%db" % label])

    def body(self, n):
        r = self.r
        modes = r.randrange(4) == 0
        while len(self.out) < n:
            p = r.randrange(100)
            if p < 45:
                self.put(self.inst())
            elif p < 57:
                self.out += self.vpt()
            elif p < 65:
                self.out += self.loop()
            elif p < 73:
                self.put(self.access())
            elif p < 77:
                self.out += self.moving()
            elif p < 78:
                self.put("vldrw.u32 q%d, [r9]" % r.choice(self.qs))
            elif p < 84:
                self.put(self.arith())
            elif p < 88:
                self.put(self.move())
            elif p < 90:
                self.put(self.memory())
            elif p < 95:
                self.put(self.integer())
            elif p < 97 and modes:
                g = self.g()
                self.put("vmrs %s, fpscr\n    eor.w %s, %s, #0x%x\n    vmsr fpscr, %s"
                         % (g, g, g, r.choice([0x00400000, 0x00080000, 0x01000000,
                                               0x08000000, 0x1F, 0xF0000000]), g))
            else:
                self.put("%s.w 8f" % ("b" + r.choice(fpmix.CONDS)))
        return self.out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--blocks", type=int, default=160)
    a = ap.parse_args()
    print("@ vecmix.py --seed %d --blocks %d" % (a.seed, a.blocks))
    fpmix.write(FRAME, a.blocks,
                lambda k: random.Random("vec %d %d" % (a.seed, k)),
                lambda rng: Block(rng).body(rng.randint(6, 30)))


if __name__ == "__main__":
    main()
