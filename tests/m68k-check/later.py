#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
What a 68020, a 68030 and a 68040 have over a 68000, against a model of its own.

    later.py M68K-LATER [--cpu 68020|68030|68040] [--cases N] [--seed S] [--only NAME]

No suite covers these. The model below was written from the Programmer's
Reference Manual, apart from the frontend and in other terms: a bit field is
taken a bit at a time from a string of bits, a product and a quotient are
Python's integers, a bound is compared signed or not by which of the two puts
the bounds in order. It is one author's reading of one manual all the same,
which is what binutils (check.py) and GCC (cdiff.py) are there for.

A case is an instruction with any of its addressing modes -- the full format
of an index with all it can leave out, memory-indirect before and after the
index -- on random registers and 64 KB of memory that every address falls in.
Everything is compared: registers, three stack pointers, SR, the pc, and
every byte of memory, a stacked frame's too. What the manual leaves undefined
is masked where it says so, and only there (`free`).

--storm runs the same cases on a 68030 or a 68040 whose pages come and go, a
fault at any access and each answered from its frame alone (m68k_later.c): the
answers must not change.
"""

import argparse
import concurrent.futures as cf
import random
import subprocess
import sys

M32 = 0xFFFFFFFF
VBR = 0xE000
X, N, Z, V, C = 16, 8, 4, 2, 1
CONDS = ["T", "F", "HI", "LS", "CC", "CS", "NE", "EQ",
         "VC", "VS", "PL", "MI", "GE", "LT", "GT", "LE"]


def base_byte(a):
    a &= 0xFFFF
    if VBR <= a < VBR + 1024:
        return ((0x1000 + 32 * ((a - VBR) // 4)) >> (8 * (3 - (a - VBR) % 4))) & 0xFF
    return (a * 167 + (a >> 8) * 13 + 91) & 0xFF


def signed(v, bits):
    v &= (1 << bits) - 1
    return v - (1 << bits) if v >> (bits - 1) else v


class Skip(Exception):
    """A case whose answer the manual does not give."""


class Machine:
    def __init__(self, r, words, storm):
        self.r = [rnd32(r) for _ in range(15)]
        if storm == "68040":    # its pages are large: more of them at an end
            self.r = [v & ~0xFFF | r.randrange(-6, 6) & 0xFFF if r.random() < .3 else v
                      for v in self.r]
        self.sp = {"usp": rnd32(r) & ~1, "isp": rnd32(r) & ~1, "msp": rnd32(r) & ~1}
        self.sr = r.choice([0x2000, 0x3000, 0x0000, 0x2700]) | r.randrange(32)
        if storm:               # a user's, off the vectors' window (TT_BYTE)
            self.sr &= 0x101F   # and off the model's own vectors
            self.sp = {k: v & ~0xFF004000 if v >> 24 == 0x5A or 0xE000 <= v & 0xFFFF < 0xE410
                       else v for k, v in self.sp.items()}
            if storm == "68040":    # and off its handler, in the same memory
                self.sp = {k: v + 0x1000 if 0x1000 <= v & 0xFFFF < 0x1200 else v
                           for k, v in self.sp.items()}
        self.pc = self.start = 0x8000 + 2 * r.randrange(0x800)
        self.words = words
        self.mem = {}
        for i, w in enumerate(words):
            self.mem[(self.start + 2 * i) & 0xFFFF] = w >> 8
            self.mem[(self.start + 2 * i + 1) & 0xFFFF] = w & 0xFF
        self.code = dict(self.mem)
        self.storm = storm
        self.free = 0           # flags with no answer
        self.fp = {}            # the coprocessor's registers that were written

    def line(self):
        return " ".join("%x" % v for v in [self.sr, self.sp["usp"], self.sp["isp"],
                                           self.sp["msp"], *self.r, self.start, *self.words])

    # registers
    def which(self):
        return "usp" if not self.sr & 0x2000 else "msp" if self.sr & 0x1000 else "isp"

    def get(self, n):
        return self.sp[self.which()] if n == 15 else self.r[n]

    def put(self, n, v, size=4):
        m = (1 << (8 * size)) - 1
        v = (self.get(n) & ~m & M32) | (v & m)
        if n == 15:
            self.sp[self.which()] = v
        else:
            self.r[n] = v

    # memory
    def byte(self, a):
        a &= 0xFFFF
        return self.mem.get(a, base_byte(a))

    def load(self, a, size):
        return int.from_bytes(bytes(self.byte(a + i) for i in range(size)), "big")

    def store(self, a, size, v):
        for i, b in enumerate((v & ((1 << (8 * size)) - 1)).to_bytes(size, "big")):
            if self.storm and (a + i) & 0xFFFF in self.code:
                raise Skip()    # over itself, and it is read again after a fault
            self.mem[(a + i) & 0xFFFF] = b

    def fpr(self, n):
        """FPn's 96 bits (m68k_later.c, fp_before, for what it starts with)."""
        return self.fp.get(n, (n & 1) << 95 | (0x3FFF + 3 * n) << 80 |
                           (1 << 63 | self.before[n] << 32 | self.before[8 + n % 7]))

    def push(self, size, v):
        a = (self.get(15) - size) & M32
        self.put(15, a)
        self.store(a, size, v)

    # flags
    def ccr(self, n=None, z=None, v=None, c=None, x=None):
        for bit, on in ((N, n), (Z, z), (V, v), (C, c), (X, x)):
            if on is not None:
                self.sr = self.sr | bit if on else self.sr & ~bit

    def nz(self, v, size):
        bits = 8 * size
        self.ccr(n=(v >> (bits - 1)) & 1, z=(v & ((1 << bits) - 1)) == 0, v=0, c=0)

    def compare(self, dst, src, size):
        """dst - src: the four, X alone."""
        bits = 8 * size
        a, b = signed(dst, bits), signed(src, bits)
        d = (dst - src) & ((1 << bits) - 1)
        self.ccr(n=d >> (bits - 1), z=d == 0, v=not -(1 << (bits - 1)) <= a - b < 1 << (bits - 1),
                 c=(dst & ((1 << bits) - 1)) < (src & ((1 << bits) - 1)))

    def cond(self, n):
        c, v, z, ng = self.sr & 1, (self.sr >> 1) & 1, (self.sr >> 2) & 1, (self.sr >> 3) & 1
        return bool([1, 0, not c and not z, c or z, not c, c, not z, z, not v, v, not ng, ng,
                     ng == v, ng != v, not z and ng == v, z or ng != v][n])

    def exception(self, vector, pc, fmt, at=None):
        old = self.sr
        self.sr = (self.sr | 0x2000) & ~0xC000
        if fmt in (2, 3):
            self.push(4, self.start if at is None else at)
        self.push(2, fmt << 12 | vector * 4)
        self.push(4, pc)
        self.push(2, old)
        self.pc = self.load(VBR + 4 * vector, 4)
        if self.pc & 1 or self.free and self.pc != 0x1000 + 32 * vector:
            raise Skip()        # its SR, a flag undefined, is over the vector


def rnd32(r):
    k = r.randrange(6)
    if k == 0:
        return r.choice([0, 1, 2, 7, 8, 31, 32, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF,
                         0x10000, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0xFFFF8000])
    if k == 1:
        return r.randrange(64) if r.random() < .5 else (-r.randrange(64)) & M32
    return r.getrandbits(32)


class Ea:
    """An addressing mode: its six bits, its words, and what it does."""
    CTRL = "ind disp index absw absl pcdisp pcindex".split()
    CTRL_ALT = "ind disp index absw absl".split()
    MEM_ALT = CTRL_ALT + ["post", "pre"]
    DATA_ALT = MEM_ALT + ["dn"]
    DATA = CTRL + ["post", "pre", "dn", "imm"]
    ALL = DATA + ["an"]

    def __init__(self, r, kinds, size):
        self.kind = r.choice(kinds + [k for k in kinds if "index" in k] * 3)
        self.size = size
        self.reg = n = r.randrange(8)
        self.ext = []
        kind = self.kind
        if kind == "imm":
            v = rnd32(r)
            self.imm = v & ((1 << (8 * size)) - 1)
            self.ext = [v >> 16, v & 0xFFFF] if size == 4 else [v & 0xFFFF]
        elif kind in ("disp", "absw", "pcdisp"):
            self.ext = [r.getrandbits(16)]
        elif kind == "absl":
            self.ext = [r.getrandbits(16), r.getrandbits(16)]
        elif "index" in kind:
            self.index(r)
        self.bits = {"dn": 0o00 | n, "an": 0o10 | n, "ind": 0o20 | n, "post": 0o30 | n,
                     "pre": 0o40 | n, "disp": 0o50 | n, "index": 0o60 | n, "absw": 0o70,
                     "absl": 0o71, "pcdisp": 0o72, "pcindex": 0o73, "imm": 0o74}[kind]

    def index(self, r):
        self.xn, self.long, self.scale = r.randrange(16), r.randrange(2), r.randrange(4)
        w = self.xn << 12 | self.long << 11 | self.scale << 9
        self.full = r.random() < .7
        if not self.full:
            self.bd = signed(r.getrandbits(8), 8)
            self.ext = [w | self.bd & 0xFF]
            return
        self.no_base, self.no_index = r.random() < .25, r.random() < .25
        self.how = r.choice(["", "", "pre", "post"])
        ext = []

        def disp():
            k = r.randrange(1, 4)
            v = 0 if k == 1 else signed(r.getrandbits(16), 16) if k == 2 else signed(
                r.getrandbits(32), 32)
            ext.extend([] if k == 1 else [v & 0xFFFF] if k == 2
                       else [(v >> 16) & 0xFFFF, v & 0xFFFF])
            return k, v
        k, self.bd = disp()
        w |= 0x100 | self.no_base << 7 | self.no_index << 6 | k << 4
        if self.how:
            k, self.od = disp()
            w |= k | (4 if self.how == "post" and not self.no_index else 0)
        self.ext = [w] + ext

    def step(self):
        return 2 if self.size == 1 and self.reg == 7 else self.size

    def address(self, m, at):
        """`at`: where its first word is."""
        a7 = 8 + self.reg
        kind = self.kind
        if kind == "ind":
            return m.get(a7)
        if kind == "post":
            a = m.get(a7)
            m.put(a7, a + self.step())
            return a
        if kind == "pre":
            m.put(a7, m.get(a7) - self.step())
            return m.get(a7)
        if kind == "disp":
            return (m.get(a7) + signed(self.ext[0], 16)) & M32
        if kind == "absw":
            return signed(self.ext[0], 16) & M32
        if kind == "absl":
            return self.ext[0] << 16 | self.ext[1]
        if kind == "pcdisp":
            return (at + signed(self.ext[0], 16)) & M32
        base = at if kind == "pcindex" else m.get(a7)
        x = m.get(self.xn)
        x = (x if self.long else signed(x, 16)) << self.scale
        if not self.full:
            return (base + self.bd + x) & M32
        base = 0 if self.no_base else base
        x = 0 if self.no_index else x
        if not self.how:
            return (base + self.bd + x) & M32
        if self.how == "pre":
            return (m.load(base + self.bd + x, 4) + self.od) & M32
        return (m.load(base + self.bd, 4) + x + self.od) & M32

    def value(self, m, at):
        if self.kind == "imm":
            return self.imm
        if self.kind in ("dn", "an"):
            v = m.get(self.reg + (8 if self.kind == "an" else 0))
            return v & ((1 << (8 * self.size)) - 1)
        return m.load(self.address(m, at), self.size)


# Each makes the words of one instruction and what it does to a Machine.

def simple(op_words, do):
    return op_words, do


def move(r):
    size, code = r.choice([(1, 1), (2, 3), (4, 2)])
    s = Ea(r, Ea.ALL if size > 1 else Ea.DATA, size)
    d = Ea(r, Ea.DATA_ALT, size)
    w = [code << 12 | (d.bits & 7) << 9 | (d.bits >> 3) << 6 | s.bits] + s.ext + d.ext

    def do(m):
        at = m.start + 2
        v = s.value(m, at)
        at += 2 * len(s.ext)
        if d.kind == "dn":
            m.put(d.reg, v, size)
        else:
            m.store(d.address(m, at), size, v)
        m.nz(v, size)
    return w, do


def lea(r):
    s, n = Ea(r, Ea.CTRL, 4), r.randrange(7)
    return [0x41C0 | n << 9 | s.bits] + s.ext, \
        lambda m: m.put(8 + n, s.address(m, m.start + 2))


def add(r):
    """To memory: read, computed on, written where it was read."""
    size = r.choice([1, 2, 4])
    d, n = Ea(r, Ea.MEM_ALT, size), r.randrange(8)
    bits = 8 * size

    def do(m):
        a = d.address(m, m.start + 2)
        s = m.get(n) & ((1 << bits) - 1)
        v = m.load(a, size)
        t = v + s
        m.store(a, size, t)
        m.ccr(n=(t >> (bits - 1)) & 1, z=t & ((1 << bits) - 1) == 0, c=t >> bits,
              x=t >> bits,
              v=not -(1 << (bits - 1)) <= signed(v, bits) + signed(s, bits) < 1 << (bits - 1))
    return [0xD100 | n << 9 | {1: 0, 2: 1, 4: 2}[size] << 6 | d.bits] + d.ext, do


def tst(r):
    size, code = r.choice([(1, 0), (2, 1), (4, 2)])
    s = Ea(r, Ea.ALL if size > 1 else Ea.DATA, size)
    return [0x4A00 | code << 6 | s.bits] + s.ext, \
        lambda m: m.nz(s.value(m, m.start + 2), size)


def cmpi(r):
    size, code = r.choice([(1, 0), (2, 1), (4, 2)])
    i = Ea(r, ["imm"], size)
    d = Ea(r, Ea.CTRL + ["dn", "post", "pre"], size)

    def do(m):
        m.compare(d.value(m, m.start + 2 + 2 * len(i.ext)), i.imm, size)
    return [0x0C00 | code << 6 | d.bits] + i.ext + d.ext, do


def mull(r):
    s = Ea(r, Ea.DATA, 4)
    dl, dh, sg, wide = r.randrange(8), r.randrange(8), r.randrange(2), r.randrange(2)

    def do(m):
        a, b = s.value(m, m.start + 4), m.get(dl)
        p = signed(a, 32) * signed(b, 32) if sg else a * b
        if wide:
            if dl == dh:
                raise Skip()
            m.put(dh, (p >> 32) & M32)
            m.put(dl, p & M32)
            m.ccr(n=(p >> 63) & 1, z=p == 0, v=0, c=0)
        else:
            m.put(dl, p & M32)
            fits = -(1 << 31) <= p < 1 << 31 if sg else p < 1 << 32
            m.ccr(n=(p >> 31) & 1, z=p & M32 == 0, v=not fits, c=0)
    return [0x4C00 | s.bits, dl << 12 | sg << 11 | wide << 10 | (dh if wide else 0)] + s.ext, do


def divl(r):
    s = Ea(r, Ea.DATA, 4)
    dq, dr, sg, wide = r.randrange(8), r.randrange(8), r.randrange(2), r.randrange(2)
    small = r.random() < .5

    def before(m):
        if small and wide and dr != dq:     # or nearly every one overflows
            m.r[dr] = r.choice([0, 0, M32, r.randrange(16)])

    def do(m):
        by = s.value(m, m.start + 4)
        n = (m.get(dr) << 32 | m.get(dq)) if wide else m.get(dq)
        m.pc = m.start + 2 * len(m.words)
        if by == 0:
            m.free = N | Z | V
            m.ccr(c=0)
            m.exception(5, m.pc, 2)
            return
        if sg:
            n, by = signed(n, 64 if wide else 32), signed(by, 32)
        q = abs(n) // abs(by) * (1 if (n < 0) == (by < 0) else -1)
        rem = n - q * by
        if not (-(1 << 31) <= q < 1 << 31 if sg else q < 1 << 32):
            m.free = N | Z
            m.ccr(v=1, c=0)
            return
        m.put(dr, rem & M32)
        m.put(dq, q & M32)
        m.ccr(n=(q >> 31) & 1, z=q == 0, v=0, c=0)
    do.before = before
    return [0x4C40 | s.bits, dq << 12 | sg << 11 | wide << 10 | dr] + s.ext, do


def bit_field(r):
    k = r.randrange(8)
    name = ["tst", "extu", "chg", "exts", "clr", "ffo", "set", "ins"][k]
    d = Ea(r, ["dn"] * 5 + (Ea.CTRL if name in ("tst", "extu", "exts", "ffo")
                            else Ea.CTRL_ALT), 4)
    off, width = r.randrange(32), r.randrange(32)
    offreg, widthreg = r.randrange(2), r.randrange(2)
    off, width = (off & 7 if offreg else off), (width & 7 if widthreg else width)
    dn = r.randrange(8) if name in ("extu", "exts", "ffo", "ins") else 0

    def do(m):
        o = signed(m.get(off), 32) if offreg else off
        w = (m.get(width) if widthreg else width) & 31 or 32
        if d.kind == "dn":
            bits = lambda i: (m.r[d.reg] >> (31 - (o + i) % 32)) & 1

            def flip(i, b):
                n = 31 - (o + i) % 32
                m.r[d.reg] = m.r[d.reg] & ~(1 << n) | b << n
        else:
            a = d.address(m, m.start + 4)
            bits = lambda i: (m.byte(a + (o + i) // 8) >> (7 - (o + i) % 8)) & 1

            def flip(i, b):
                at, n = a + (o + i) // 8, 7 - (o + i) % 8
                m.store(at, 1, m.byte(at) & ~(1 << n) | b << n)
        f = [bits(i) for i in range(w)]
        value = int("".join(map(str, f)), 2)
        if name == "ins":
            value = m.get(dn) & ((1 << w) - 1)
            f = [(value >> (w - 1 - i)) & 1 for i in range(w)]
        for i in range(w):
            if name in ("chg", "clr", "set", "ins"):
                flip(i, {"chg": 1 - f[i], "clr": 0, "set": 1, "ins": f[i]}[name])
        m.ccr(n=f[0], z=not any(f), v=0, c=0)
        if name == "extu":
            m.put(dn, value)
        elif name == "exts":
            m.put(dn, signed(value, w))
        elif name == "ffo":
            m.put(dn, o + (f.index(1) if any(f) else w))
    return [0xE8C0 | k << 8 | d.bits,
            dn << 12 | offreg << 11 | off << 6 | widthreg << 5 | width] + d.ext, do


def chk2(r):
    size, code = r.choice([(1, 0), (2, 1), (4, 2)])
    s, rn, traps = Ea(r, Ea.CTRL, size), r.randrange(16), r.randrange(2)
    bits = 8 * size
    near = r.random() < .6

    def do(m):
        a = s.address(m, m.start + 4)
        lo, hi = m.load(a, size), m.load(a + size, size)
        v = m.get(rn)
        if rn > 7:
            lo, hi, wide = signed(lo, bits) & M32, signed(hi, bits) & M32, 32
        else:
            v, wide = v & ((1 << bits) - 1), bits
        if lo <= hi:
            out = not lo <= v <= hi
        elif signed(lo, wide) <= signed(hi, wide):
            out = not signed(lo, wide) <= signed(v, wide) <= signed(hi, wide)
        else:
            raise Skip()                    # bounds the wrong way round
        m.free = N | V
        m.ccr(z=v in (lo, hi), c=out)
        m.pc = m.start + 2 * len(m.words)
        if out and traps:
            m.exception(6, m.pc, 2)

    def before(m):
        if near and s.kind in ("ind", "disp", "absw", "absl"):
            keep = dict(m.mem)
            a = s.address(m, m.start + 4)
            m.mem = keep
            if rn != 8 + s.reg:
                m.put(rn, r.choice([m.load(a, size), m.load(a + size, size)]) +
                      r.choice([-1, 0, 0, 1]), size)
    do.before = before
    return [0x00C0 | code << 9 | s.bits, rn << 12 | traps << 11] + s.ext, do


def cas(r):
    size, code = r.choice([(1, 1), (2, 2), (4, 3)])
    d, dc, du = Ea(r, Ea.MEM_ALT, size), r.randrange(8), r.randrange(8)
    same = r.random() < .5

    def before(m):
        if same and d.kind in ("ind", "disp", "absw", "absl", "post"):
            r_, sp, mem = list(m.r), dict(m.sp), dict(m.mem)
            v = m.load(d.address(m, m.start + 4), size)
            m.r, m.sp, m.mem = r_, sp, mem
            m.put(dc, v, size)

    def do(m):
        a = d.address(m, m.start + 4)
        v = m.load(a, size)
        m.compare(v, m.get(dc), size)
        if m.sr & Z:
            m.store(a, size, m.get(du))
        else:
            m.put(dc, v, size)
    do.before = before
    return [0x08C0 | code << 9 | d.bits, du << 6 | dc] + d.ext, do


def cas2(r):
    size, code = r.choice([(2, 2), (4, 3)])
    (r1, u1, c1), (r2, u2, c2) = [(r.randrange(16), r.randrange(8), r.randrange(8))
                                  for _ in range(2)]
    hits = r.randrange(4)

    def before(m):
        if hits & 1 and c1 != r1:
            m.put(c1, m.load(m.get(r1), size), size)
        if hits & 2 and c2 not in (r1, r2, c1):
            m.put(c2, m.load(m.get(r2), size), size)

    def do(m):
        a1, a2 = m.get(r1), m.get(r2)
        v1, v2 = m.load(a1, size), m.load(a2, size)
        m.compare(v1, m.get(c1), size)
        if m.sr & Z:
            m.compare(v2, m.get(c2), size)
        if m.sr & Z:
            n1, n2 = m.get(u1), m.get(u2)
            if abs(((a1 - a2 + 0x8000) & 0xFFFF) - 0x8000) < size:
                raise Skip()                # over each other
            m.store(a1, size, n1)
            m.store(a2, size, n2)
        else:
            if c1 == c2:
                raise Skip()
            m.put(c1, v1, size)
            m.put(c2, v2, size)
    do.before = before
    return [0x08FC | code << 9, r1 << 12 | u1 << 6 | c1, r2 << 12 | u2 << 6 | c2], do


def pack(r):
    mem, unpk = r.randrange(2), r.randrange(2)
    x, y, adj = r.randrange(7 if mem else 8), r.randrange(7 if mem else 8), r.getrandbits(16)
    ins, outs = (1, 2) if unpk else (2, 1)

    def do(m):
        if mem:
            m.put(8 + x, m.get(8 + x) - ins)
            v = m.load(m.get(8 + x), ins)
        else:
            v = m.get(x) & ((1 << (8 * ins)) - 1)
        if unpk:
            v = ((v >> 4) << 8 | v & 15) + adj
        else:
            v += adj
            v = (v >> 4) & 0xF0 | v & 15
        if mem:
            m.put(8 + y, m.get(8 + y) - outs)
            m.store(m.get(8 + y), outs, v)
        else:
            m.put(y, v, outs)
    return [0x8100 | (0x80 if unpk else 0x40) | y << 9 | mem << 3 | x, adj], do


def chkl(r):
    s, n = Ea(r, Ea.DATA, 4), r.randrange(8)

    def do(m):
        by, v = signed(s.value(m, m.start + 2), 32), signed(m.get(n), 32)
        m.pc = m.start + 2 * len(m.words)
        m.free = Z | V | C
        if v < 0 or v > by:
            m.ccr(n=v < 0)
            m.exception(6, m.pc, 2)
        else:
            m.free |= N
    return [0x4100 | n << 9 | s.bits] + s.ext, do


def trapcc(r):
    cond, k = r.randrange(16), r.randrange(3)

    def do(m):
        m.pc = m.start + 2 * len(m.words)
        if m.cond(cond):
            m.exception(7, m.pc, 2)
    return [0x50F8 | cond << 8 | [4, 2, 3][k]] + [r.getrandbits(16) for _ in range(k)], do


def small(r):
    n, k = r.randrange(8), r.randrange(6)
    d32 = r.getrandbits(32) & ~1
    long = [d32 >> 16, d32 & 0xFFFF]
    if k == 0:                              # EXTB.L
        def do(m):
            m.put(n, signed(m.get(n), 8))
            m.nz(m.get(n), 4)
        return [0x49C0 | n], do
    if k == 1:                              # LINK.L; A7 is a reading of its own
        n = r.randrange(7)

        def do(m):
            m.push(4, m.get(8 + n))
            m.put(8 + n, m.get(15))
            m.put(15, m.get(15) + d32)
        return [0x4808 | n] + long, do
    if k == 2:                              # RTD
        def do(m):
            m.pc = m.load(m.get(15), 4)
            m.put(15, m.get(15) + 4 + signed(d32, 16))
            if m.pc & 1:
                raise Skip()
        return [0x4E74, d32 & 0xFFFF], do
    if k == 3:                              # a branch of 32 bits
        cond = r.randrange(16)

        def do(m):
            m.pc = m.start + 6
            if cond == 1:
                m.push(4, m.pc)
            if cond < 2 or m.cond(cond):
                m.pc = (m.start + 2 + d32) & M32
        return [0x60FF | cond << 8] + long, do
    if k == 4:                              # MOVE from CCR
        d = Ea(r, Ea.DATA_ALT, 2)

        def do(m):
            if d.kind == "dn":
                m.put(d.reg, m.sr & 0x1F, 2)
            else:
                m.store(d.address(m, m.start + 2), 2, m.sr & 0x1F)
        return [0x42C0 | d.bits] + d.ext, do
    return [0x4848 | n], lambda m: m.exception(4, m.start, 0)   # BKPT


def movem(r):
    size, out = r.choice([2, 4]), r.randrange(2)
    ea = Ea(r, Ea.CTRL_ALT + ["pre"] if out else Ea.CTRL + ["post"], size)
    mask = r.getrandbits(16) if r.random() < .8 else 1 << r.randrange(16)

    def do(m):
        regs = [i for i in range(16) if mask >> (15 - i if ea.kind == "pre" else i) & 1]
        n = 8 + ea.reg
        if ea.kind == "pre":
            a = m.get(n)
            for i in reversed(regs):
                # its own: the first value less one operand, whichever it is
                v = m.get(n) - size if i == n else m.get(i)
                a -= size
                m.store(a, size, v)
            m.put(n, a & M32)
            return
        a = m.get(n) if ea.kind == "post" else ea.address(m, m.start + 4)
        for i in regs:
            if out:
                m.store(a, size, m.get(i))
            else:
                m.put(i, signed(m.load(a, size), 8 * size))
            a += size
        if ea.kind == "post":
            m.put(n, a & M32)
    return [0x4880 | (0 if out else 0x400) | (size == 4) << 6 | ea.bits, mask] + ea.ext, do


def control(r):
    """MOVEC and MOVES, and that a user has neither."""
    n = r.randrange(16)
    if r.random() < .5:
        size, code = r.choice([(1, 0), (2, 1), (4, 2)])
        d, out = Ea(r, Ea.MEM_ALT, size), r.randrange(2)

        def do(m):
            if not m.sr & 0x2000:
                m.exception(8, m.start, 0)
                return
            a = d.address(m, m.start + 4)
            if out:
                m.store(a, size, m.get(n))
            else:
                v = m.load(a, size)
                m.put(n, signed(v, 8 * size) if n > 7 else v, 4 if n > 7 else size)
        return [0x0E00 | code << 6 | d.bits, n << 12 | out << 11] + d.ext, do
    bad = [(0x802, "bad"), (0x008, "bad")] if CPU == "68040" else [(0x805, "bad"), (0x003, "bad")]
    which, name = r.choice([(0x800, "usp"), (0x803, "msp"), (0x804, "isp"), (0x801, None)] + bad)
    write = r.randrange(2) if name else 0

    def do(m):
        if not m.sr & 0x2000:
            m.exception(8, m.start, 0)
        elif name == "bad":
            m.exception(4, m.start, 0)
        elif write:
            m.sp[name] = m.get(n)
        else:
            m.put(n, m.sp[name] if name else VBR)
    return [0x4E7A | write, n << 12 | which], do


def fmovem(r):
    out, dynamic, dn = r.randrange(2), r.randrange(2), r.randrange(8)
    ea = Ea(r, Ea.CTRL_ALT + ["pre", "pre"] if out else Ea.CTRL + ["post", "post"], 12)
    mask = r.randrange(256)
    pre = ea.kind == "pre"

    def do(m):
        which = m.get(dn) & 255 if dynamic else mask
        regs = [i for i in range(8) if which >> (i if pre else 7 - i) & 1]
        ea.size = 12 * len(regs)
        a = ea.address(m, m.start + 4)
        for i in regs:
            if out:
                m.store(a, 12, m.fpr(i))
            else:
                m.fp[i] = m.load(a, 12) & ~(0xFFFF << 64)
            a += 12
    return [0xF200 | ea.bits, 0xC000 | out << 13 | (not pre) << 12 | dynamic << 11 |
            (dn << 4 if dynamic else mask)] + ea.ext, do


def fcontrol(r):
    out, which = r.randrange(2), r.randrange(1, 8)
    regs = [i for i in (4, 2, 1) if which & i]
    one = ["dn"] * 3 if len(regs) == 1 else []
    ea = Ea(r, (Ea.MEM_ALT if out else Ea.CTRL + ["post", "pre"]) + one, 4 * len(regs))

    def do(m):
        if ea.kind == "dn":
            v = m.get(ea.reg)
            if out:
                m.put(ea.reg, 0)
        else:
            a = ea.address(m, m.start + 4)
            if out:
                m.store(a, ea.size, 0)
            else:
                v = m.load(a, ea.size)
        if not out:
            for i in reversed(regs):
                m.fp[8 + i] = v & {4: 0xFFF0, 2: 0x0FFFFFF8, 1: M32}[i]
                v >>= 32
    return [0xF200 | ea.bits, 0x8000 | out << 13 | which << 10] + ea.ext, do


def fmove(r):
    """Integers, which are exact on the way in, and the whole of a register.
    A 68040 puts where it was in FPIAR each time, and leaves an integer there
    is not to its handler, the least one there is with them."""
    n, k = r.randrange(8), r.randrange(4)
    size, code = [(1, 6), (2, 4), (4, 0), (12, 2)][k]
    if k == 3 or r.random() < .5:
        ea = Ea(r, Ea.MEM_ALT if k == 3 else Ea.DATA_ALT, size)

        def do(m):
            x = m.fpr(n)
            v = x
            if k < 3:
                e = (x >> 80 & 0x7FFF) - 0x3FFF - 63
                v, part = divmod(x & (1 << 64) - 1, 1 << -e)
                v += part * 2 > 1 << -e or (part * 2 == 1 << -e and v & 1)
                v = -v if x >> 95 else v
                top = 1 << (8 * size - 1)
                fits = -top <= v < top
                m.fp[10] = 0x208 if fits and part else 0 if fits else 0x2080
                if CPU == "68040" and (v == -top or not fits):
                    m.fp[9] = m.start
                    at = 0 if ea.kind == "dn" else ea.address(m, m.start + 4)
                    m.exception(52, m.start + 2 * len(m.words), 3, at)
                    return
                v = v if fits else -top if v < 0 else top - 1
            if CPU == "68040":
                m.fp[9] = m.start
            if ea.kind == "dn":
                m.put(ea.reg, v, size)
            else:
                m.store(ea.address(m, m.start + 4), size, v)
        return [0xF200 | ea.bits, 0x6000 | code << 10 | n << 7] + ea.ext, do
    ea = Ea(r, Ea.DATA, size)

    def load(m):
        v = signed(ea.value(m, m.start + 4), 8 * size)
        e = abs(v).bit_length() - 1
        m.fp[n] = (v < 0) << 95 | (0x3FFF + e) << 80 | abs(v) << (63 - e) if v else 0
        m.fp[10] = 0x04000000 if v == 0 else 0x08000000 if v < 0 else 0
        if CPU == "68040":
            m.fp[9] = m.start
    return [0xF200 | ea.bits, 0x4000 | code << 10 | n << 7] + ea.ext, load


def fscc(r):
    """On a number above zero, which is none of the four conditions."""
    ea, p = Ea(r, Ea.DATA_ALT, 1), r.randrange(32)
    yes = p & 15 in (2, 3, 6, 7, 10, 11, 14, 15)

    def do(m):
        if ea.kind == "dn":
            m.put(ea.reg, 0xFF * yes, 1)
        else:
            m.store(ea.address(m, m.start + 4), 1, 0xFF * yes)
    return [0xF240 | ea.bits, p] + ea.ext, do


def fbranch(r):
    """FBcc, FDBcc and FTRAPcc, on that same number."""
    k, p, n = r.randrange(3), r.randrange(32), r.randrange(8)
    yes = p & 15 in (2, 3, 6, 7, 10, 11, 14, 15)
    long, by = r.randrange(2), r.choice([2, 4, 6, 0x40, -2, -0x200, 0x1234, -0x4322])
    if k == 0:
        def do(m):
            if yes:
                m.pc = (m.start + 2 + by) & M32
        return [0xF280 | long << 6 | p] + ([by >> 16 & 0xFFFF] if long else []) + \
            [by & 0xFFFF], do
    if k == 1:
        def do(m):
            if not yes:
                left = (m.get(n) - 1) & 0xFFFF
                m.put(n, left, 2)
                if left != 0xFFFF:
                    m.pc = (m.start + 4 + by) & M32
        return [0xF248 | n, p, by & 0xFFFF], do
    more = r.randrange(3)

    def do(m):
        if yes:
            m.exception(7, m.start + 2 * len(m.words), 2)
    return [0xF278 | (4, 2, 3)[more], p] + [r.getrandbits(16) for _ in range(more)], do


# A 68040 has these, and a rounding of its own of each but the last four.
FP_NATIVE = {0x00, 0x04, 0x18, 0x1A, 0x20, 0x22, 0x23, 0x28, 0x24, 0x27, 0x38, 0x3A}
FP_FORCED = {0x40, 0x41, 0x58, 0x5A, 0x60, 0x62, 0x63, 0x68}
FP_MISSING = {0x01, 0x02, 0x03, 0x06, 0x08, 0x09, 0x0A, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11,
              0x12, 0x14, 0x15, 0x16, 0x19, 0x1C, 0x1D, 0x1E, 0x1F, 0x21, 0x25, 0x26,
              *range(0x30, 0x38)}


def fmissing(r):
    """A sine and the like, whose operand a 68040 fetches and no more, and
    what is no instruction at all."""
    size, code = r.choice([(1, 6), (2, 4), (4, 0), (4, 1), (8, 5), (12, 2)])
    kinds = Ea.CTRL + ["post", "pre"] + (["dn"] if size < 8 else [])
    ea, n = Ea(r, kinds, size), r.randrange(8)
    op = r.randrange(0x80)
    while op in FP_NATIVE or op & ~4 in FP_FORCED:
        op = r.randrange(0x80)
    reg = r.random() < .3

    def do(m):
        if op not in FP_MISSING:
            m.exception(11, m.start, 0)
            return
        a = 0
        if not reg and ea.kind != "dn":
            a = ea.address(m, m.start + 4)
            m.load(a, size)
        m.fp[9] = m.start
        m.exception(11, m.start + 2 * len(m.words), 2, a)
    if reg:
        return [0xF200, r.randrange(8) << 10 | n << 7 | op], do
    return [0xF200 | ea.bits, 0x4000 | code << 10 | n << 7 | op] + ea.ext, do


def fstate(r):
    """FSAVE of a 68040 with nothing to say, and FRESTORE of what is there: no
    frame, but where its first byte is nought."""
    save = r.randrange(2)
    ea = Ea(r, Ea.CTRL_ALT + ["pre"] * 2 if save else Ea.CTRL + ["post"] * 2, 4)
    if not save and ea.kind == "absl" and r.random() < .8:
        ea.ext[1] = r.choice([a for a in range(0xE000) if base_byte(a) == 0])

    def do(m):
        if not m.sr & 0x2000:
            m.exception(8, m.start, 0)
        elif save:
            m.store(ea.address(m, m.start + 2), 4, 0x41000000)
        else:
            was = m.get(8 + ea.reg)
            if m.load(ea.address(m, m.start + 2), 1) == 0:
                m.fp = dict.fromkeys(range(8), 0x7FFF0000 << 64 | (1 << 64) - 1)
                return
            if ea.kind == "post":
                m.put(8 + ea.reg, was)
            m.exception(14, m.start, 0)
    return [0xF300 | (not save) << 6 | ea.bits] + ea.ext, do


def move16(r):
    """A line and a line; the registers by one, once if they are the same."""
    x, y, k = r.randrange(8), r.randrange(8), r.randrange(6)
    far = rnd32(r)

    def line(m, a, b):
        m.store(b & ~15, 16, m.load(a & ~15, 16))
    if k > 3:
        def do(m):
            a, b = m.get(8 + x), m.get(8 + y)
            line(m, a, b)
            m.put(8 + x, a + 16)
            m.put(8 + y, b + 16)
        return [0xF620 | x, 0x8000 | y << 12], do

    def do(m):
        a = m.get(8 + x)
        line(m, *((far, a) if k & 1 else (a, far)))
        if k < 2:
            m.put(8 + x, a + 16)
    return [0xF600 | k << 3 | x, far >> 16, far & 0xFFFF], do


CPU = "68020"
INTEGER = [move, move, lea, lea, add, tst, cmpi, mull, divl, bit_field, bit_field, bit_field,
           chk2, chk2, cas, cas2, pack, chkl, trapcc, small, small, movem, control]
FLOATING = [fmovem, fcontrol, fmove, fscc, fbranch]
OPS = {"68020": FLOATING + INTEGER, "68030": FLOATING + INTEGER,
       "68040": [move16, move16, fmissing, fstate] + FLOATING + INTEGER}


def make(r, only, storm):
    """One case: the machine, and it afterwards."""
    while True:
        op = r.choice([o for o in OPS[CPU] if only in (None, o.__name__)])
        words, do = op(r)
        m = Machine(r, words, storm)
        if getattr(do, "before", None):
            do.before(m)
        asked = m.line()
        m.before = list(m.r)
        m.pc = None
        try:
            do(m)
        except Skip:
            continue
        if m.pc is None:
            m.pc = m.start + 2 * len(words)
        return op.__name__, asked, m


def part(job):
    global CPU
    tool, CPU, cases, seed, only, storm, jit = job
    cpu = CPU
    r = random.Random(seed)
    made = [make(r, only, storm and cpu) for _ in range(cases)]
    out = subprocess.run([tool] + ["--jit"] * jit + [cpu] + ([str(seed)] if storm else []),
                         input="".join(a + "\n" for _, a, _ in made),
                         capture_output=True, text=True, check=True).stdout.splitlines()
    faults, who = [0] * 7, [0] * 4
    if jit:
        who = [int(x) for x in out.pop().split()[1:]]
    if storm:
        faults = [int(x) for x in out.pop().split()[1:]]
    if len(out) != cases:
        return {}, ["%d answers to %d cases" % (len(out), cases)], faults, who
    count, wrong = {}, []
    for (name, asked, m), got in zip(made, out):
        count[name] = count.get(name, 0) + 1
        f = got.split()
        if not all(c in "0123456789abcdef:" for c in f[0]) or f[1] == "endless":
            wrong.append("%s: %s\n    %s" % (name, got[:60], asked))
            continue
        regs = [int(x, 16) for x in f[:20]]
        mem = dict(tuple(int(x, 16) for x in p.split(":")) for p in f[20:] if ":" in p)
        fp = {int(p.split("=")[0]): int(p.split("=")[1], 16) for p in f[20:] if "=" in p}
        want_fp, m.fp = m.fp, {}
        want_fp = {n: v for n, v in want_fp.items() if v != (0 if n > 7 else m.fpr(n))}
        want_mem = {a: b for a, b in m.mem.items() if b != m.code.get(a, base_byte(a))}
        want = [m.sr, m.sp["usp"], m.sp["isp"], m.sp["msp"], *m.r, m.pc]
        why = []
        if (regs[0] ^ want[0]) & ~m.free:
            why.append("sr %04x for %04x" % (regs[0], want[0]))
        names = ["usp", "isp", "msp"] + ["d%d" % i for i in range(8)] + \
            ["a%d" % i for i in range(7)] + ["pc"]
        why += ["%s %08x for %08x" % x for x in zip(names, regs[1:], want[1:]) if x[1] != x[2]]
        why += ["[%04x] %s for %s" % (a, mem.get(a), want_mem.get(a))
                for a in sorted(set(mem) | set(want_mem))
                if mem.get(a) != want_mem.get(a)][:4]
        why += ["fp%d %x for %x" % (n, fp.get(n, -1), want_fp.get(n, -1))
                for n in sorted(set(fp) | set(want_fp)) if fp.get(n) != want_fp.get(n)]
        # an undefined flag may be in a frame's SR too
        if m.free and why and all(w.startswith("[") for w in why):
            sp = m.get(15)
            at = (sp + 1) & 0xFFFF
            why = [w for w in why if not w.startswith("[%04x]" % at)]
        if "halted" in f:
            why.append("halted")
        if why:
            wrong.append("%s: %s\n    %s" % (name, "; ".join(why[:6]), asked))
    return count, wrong, faults, who


def main():
    p = argparse.ArgumentParser()
    p.add_argument("tool")
    p.add_argument("--cpu", default="68020", choices=sorted(OPS))
    p.add_argument("--cases", type=int, default=120000)
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--storm", action="store_true", help="with page faults; not a 68020's")
    p.add_argument("--jit", action="store_true",
                   help="translated, and in the interpreter's time")
    p.add_argument("--jobs", type=int, default=6)
    p.add_argument("--only", choices=sorted({o.__name__ for ops in OPS.values() for o in ops}))
    a = p.parse_args()
    if a.storm and a.cpu == "68020":
        a.cpu = "68030"
    each = max(1, a.cases // (4 * a.jobs))
    jobs = [(a.tool, a.cpu, each, a.seed * 1000 + i, a.only, a.storm, a.jit)
            for i in range(4 * a.jobs)]
    total, wrong, storm, by = {}, [], [0] * 7, [0] * 4
    with cf.ProcessPoolExecutor(a.jobs) as ex:
        for count, bad, faults, who in ex.map(part, jobs):
            wrong += bad
            by = [x + y for x, y in zip(by, who)]
            storm = [x + y for x, y in zip(storm, faults)][:6] + [max(storm[6], faults[6])]
            for k, v in count.items():
                total[k] = total.get(k, 0) + v
    for w in wrong[:20]:
        print(w)
    print("later: %s, %d cases, %d wrong (%s)" % (
        a.cpu, sum(total.values()), len(wrong),
        ", ".join("%s %d" % kv for kv in sorted(total.items()))))
    if a.jit:
        print("later: %d runs of translated code, %d that called the interpreter, "
              "%d that left it all to it, %d of no block" % tuple(by))
        if by[0] == 0:
            return 1
    if a.storm:
        print(("later: %d and %d pages mapped for a read and a write, " +
               ("%d write-backs 2 and %d 3 made, %d of a second page, "
                if a.cpu == "68040" else "%d and %d cycles made, %d of three bytes, ") +
               "up to %d in an instruction, %d fetches") %
              (*storm[:4], storm[5], storm[6], storm[4]))
        if min(storm) == 0:
            return 1
    return 1 if wrong or sum(total.values()) != 4 * a.jobs * each else 0


if __name__ == "__main__":
    sys.exit(main())
