#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
The DSP56001's instructions against a model written from its manual's
encoding tables.

    tests/m68k-check/dsp.py M68K-DSP [--count N] [--seed N] [--jobs N]
                            [--only NAME] [--show N]

m68k-dsp (tests/tools/m68k_dsp.c) takes a state and a few instructions a
line and prints the state behind them. Here is a second reading of Motorola's
DSP56000/DSP56001 User's Manual of 1990: FORMS is its section A.9, a line of
24 letters a form with the manual's own letters, and what each does is worked
out with Python's integers. Nothing is shared with src/frontend/m68k.

Cases are one to six instructions, each a form of the table at random with
its fields at random, or any 24 bits; before them the registers are drawn,
with the values where something changes drawn often. Compared: every
register, the stack, each word of memory, and the periods it took.

Not asked here, and test_dsp56001.c's: the peripherals but for the registers
that only keep what is written, interrupts, and the bootstrap.

A summary line a form: `mpy 4000 same 0 differ`. --only takes the forms whose
names begin so.
"""

import argparse
import math
import multiprocessing
import random
import re
import subprocess
import sys

M24 = (1 << 24) - 1
M56 = (1 << 56) - 1
C, V, Z, N, U, E, L = (1 << i for i in range(7))
X, Y, P = range(3)
OUTSIDE = 0x4000

# Section A.9. Upper case O stands for an operation of the ALU.
PARALLEL = """
xy      1wmmeeffWrrMMRRROOOOOOOO
move_m  01dddsddW1MMMRRROOOOOOOO
move_a  01dddsddW0aaaaaaOOOOOOOO
long_m  0100L0LLW1MMMRRROOOOOOOO
long_a  0100L0LLW0aaaaaaOOOOOOOO
short   001dddddiiiiiiiiOOOOOOOO
reg     001000eeeeedddddOOOOOOOO
update  00100000010MMRRROOOOOOOO
none    0010000000000000OOOOOOOO
r_y     0001deffW1MMMRRROOOOOOOO
x_r     0001ffdeW0MMMRRROOOOOOOO
x_r2    0000100d00MMMRRROOOOOOOO
r_y2    0000100d10MMMRRROOOOOOOO
"""
# MOVE X: has the space between the register's bits: 01dd0ddd, 01dd1ddd.
PARALLEL = PARALLEL.replace("01dddsdd", "01ddsddd")
ALONE = """
jscc    00001111CCCCaaaaaaaaaaaa
jcc     00001110CCCCaaaaaaaaaaaa
jsr     000011010000aaaaaaaaaaaa
jmp     000011000000aaaaaaaaaaaa
jscc_m  0000101111MMMRRR1010CCCC
jsr_m   0000101111MMMRRR10000000
jcc_m   0000101011MMMRRR1010CCCC
jmp_m   0000101011MMMRRR10000000
jsset_p 0000101110pppppp1s1bbbbb
jsclr_p 0000101110pppppp1s0bbbbb
jset_p  0000101010pppppp1s1bbbbb
jclr_p  0000101010pppppp1s0bbbbb
jsset_m 0000101101MMMRRR1s1bbbbb
jsclr_m 0000101101MMMRRR1s0bbbbb
jset_m  0000101001MMMRRR1s1bbbbb
jclr_m  0000101001MMMRRR1s0bbbbb
jsset_a 0000101100aaaaaa1s1bbbbb
jsclr_a 0000101100aaaaaa1s0bbbbb
jset_a  0000101000aaaaaa1s1bbbbb
jclr_a  0000101000aaaaaa1s0bbbbb
jsset_r 0000101111dddddd001bbbbb
jsclr_r 0000101111dddddd000bbbbb
jset_r  0000101011dddddd001bbbbb
jclr_r  0000101011dddddd000bbbbb
btst_p  0000101110pppppp0s1bbbbb
bchg_p  0000101110pppppp0s0bbbbb
bset_p  0000101010pppppp0s1bbbbb
bclr_p  0000101010pppppp0s0bbbbb
btst_m  0000101101MMMRRR0s1bbbbb
bchg_m  0000101101MMMRRR0s0bbbbb
bset_m  0000101001MMMRRR0s1bbbbb
bclr_m  0000101001MMMRRR0s0bbbbb
btst_a  0000101100aaaaaa0s1bbbbb
bchg_a  0000101100aaaaaa0s0bbbbb
bset_a  0000101000aaaaaa0s1bbbbb
bclr_a  0000101000aaaaaa0s0bbbbb
btst_r  0000101111dddddd011bbbbb
bchg_r  0000101111dddddd010bbbbb
bset_r  0000101011dddddd011bbbbb
bclr_r  0000101011dddddd010bbbbb
movep_m 0000100sW1MMMRRR1tpppppp
movep_p 0000100sW1MMMRRR01pppppp
movep_r 0000100sW1dddddd00pppppp
movem_m 00000111W1MMMRRR10dddddd
movem_a 00000111W0aaaaaa00dddddd
do_m    0000011001MMMRRR0s000000
do_a    0000011000aaaaaa0s000000
do_i    00000110iiiiiiii1000hhhh
do_r    0000011011dddddd00000000
rep_m   0000011001MMMRRR0s100000
rep_a   0000011000aaaaaa0s100000
rep_i   00000110iiiiiiii1010hhhh
rep_r   0000011011dddddd00100000
movec_m 00000101W1MMMRRR0s1ddddd
movec_a 00000101W0aaaaaa0s1ddddd
movec_i 00000101iiiiiiii101ddddd
movec_r 00000100W1eeeeee101ddddd
lua     00000100010MMRRR0001dddd
tcc     00000010CCCC00000JJJD000
tcc_r   00000011CCCC0ttt0JJJDTTT
norm    0000000111011RRR0001d101
div     000000011000000001JJd000
ori     00000000iiiiiiii111110EE
andi    00000000iiiiiiii101110EE
enddo   000000000000000010001100
stop    000000000000000010000111
wait    000000000000000010000110
reset   000000000000000010000100
rts     000000000000000000001100
swi     000000000000000000000110
rti     000000000000000000000100
nop     000000000000000000000000
"""

X0, X1, Y0, Y1, A0, B0, A2, B2, A1, B1, A, B = range(4, 16)
R0, N0, M0 = 0x10, 0x18, 0x20
SR, OMR, SP, SSH, SSL, LA, LC = range(0x39, 0x40)


class Form:
    def __init__(self, line):
        self.name, bits = line.split()
        assert len(bits) == 24, line
        self.mask = int("".join("1" if c in "01" else "0" for c in bits), 2)
        self.value = int(bits.translate({ord(c): "0" for c in set(bits) - {"1"}}), 2)
        self.fields = {}
        for c in set(bits) - set("01"):
            self.fields[c] = [23 - i for i, b in enumerate(bits) if b == c]

    def take(self, op):
        out = {}
        for c, places in self.fields.items():
            v = 0
            for p in places:
                v = v << 1 | (op >> p & 1)
            out[c] = v
        return out

    def build(self, given, rng):
        op = self.value
        for c, places in self.fields.items():
            v = given.get(c)
            if v is None:
                v = rng.getrandbits(len(places))
            for p in reversed(places):
                op |= (v & 1) << p
                v >>= 1
        return op


FORMS = [Form(x) for x in (PARALLEL + ALONE).split("\n") if x]
NAMES = {f.name: f for f in FORMS}
SPECIFIC = sorted(FORMS, key=lambda f: -bin(f.mask).count("1"))


def form_of(op):
    """The one with the most bits of its own: L: is inside X:, and moving
    nothing inside moving a register."""
    for f in SPECIFIC:
        if op & f.mask == f.value:
            return f
    return None


class Leave(Exception):
    """Not a case for this check."""


class Trap(Exception):
    pass


def first_word(space, a):
    h = ((space + 1) * 0x9E3779B1 + a * 0x85EBCA6B) & 0xFFFFFFFF
    h ^= h >> 15
    h = h * 0xC2B2AE35 & 0xFFFFFFFF
    h ^= h >> 13
    if h >> 30 == 0:
        return (0, 0x800000, 0x7FFFFF, M24, 1, 0x400000, 0xC00000, 0x80)[h >> 26 & 7]
    return h & 7 if h >> 30 == 1 else h & M24


def signed(v, bits):
    v &= (1 << bits) - 1
    return v - (1 << bits) if v >> (bits - 1) else v


def table_word(space, i):
    """The two tables on the chip, 256 words from 100: the data sheet's
    appendices."""
    if space == Y:
        v = math.floor(math.sin(2 * math.pi * i / 256) * (1 << 23) + 0.5)
        return min(v, 0x7FFFFF) & M24
    if i < 128:  # mu-law, from the largest down
        e, q = divmod(127 - i, 16)
        return ((2 * q + 33) * 2 ** e - 33) << 10
    e, q = divmod((i - 128) ^ 0x55, 16)
    return (2 * q + 1 if e == 0 else (2 * q + 33) * 2 ** (e - 1)) << 11


SCALARS = ["pc", "sr", "omr", "sp", "la", "lc", "late", "late_was", "repeat",
           "repeat_lc", "ipr", "bcr"]


class Dsp:
    def __init__(self, s):
        for k in SCALARS:
            setattr(self, k, s[k])
        self.acc = [signed(v, 56) for v in s["acc"]]
        self.din = list(s["in"])
        self.r, self.n, self.m = list(s["r"]), list(s["n"]), list(s["m"])
        self.ssh, self.ssl = list(s["ssh"]), list(s["ssl"])
        self.mem = {}
        self.cycles = 0
        self.traps = 0
        self.state = 0

    def out(self):
        v = [getattr(self, k) for k in SCALARS]
        if not self.late:
            v[7] = 0
        return (v + [a & M56 for a in self.acc] + self.din + self.r + self.n +
                self.m + self.ssh + self.ssl)

    # memory ----------------------------------------------------------
    def where(self, space, a):
        """(space, address) as the tool has them, or None for what is not
        memory, counting what goes over the bus."""
        if space == P:
            if a < 512 and self.omr & 3 != 3:
                return (P, a)
        elif a < 256:
            return (space, a)
        elif a < 512 and self.omr & 4:
            return None
        elif space == X and a >= 0xFFC0:
            return None
        field = {X: 12, Y: 8, P: 4}[space]
        if space == Y and a >= 0xFFC0:
            field = 0
        self.outside += 1
        self.waits += self.bcr >> field & 15
        return (space + 3, a % OUTSIDE)

    def read(self, space, a):
        at = self.where(space, a)
        if at is not None:
            return self.mem[at] if at in self.mem else first_word(*at)
        if a < 512:
            return table_word(space, a - 256)
        if a == 0xFFFF:
            return self.ipr
        if a == 0xFFFE:
            return self.bcr
        raise Leave

    def write(self, space, a, v):
        at = self.where(space, a)
        if at is not None:
            self.mem[at] = v & M24
        elif a == 0xFFFF:
            self.ipr = v & 0xFC3F
        elif a == 0xFFFE:
            self.bcr = v & 0xFFFF
        elif a >= 512:
            raise Leave

    def fetch(self):
        v = self.read(P, self.pc)
        self.pc = self.pc + 1 & 0xFFFF
        return v

    # the stack -------------------------------------------------------
    def count(self, by):
        """6.4.4: P3-P0 count; past an end the error flag is set and stays,
        and the underflow flag says which end."""
        if self.sp & 0x10:
            self.sp = self.sp & 0x30 | (self.sp + by) & 15
        else:
            self.sp = (self.sp + by) & 0x3F
            if self.sp & 0x10:
                self.traps |= 2

    def push(self, high, low):
        self.count(1)
        self.ssh[self.sp & 15] = high
        self.ssl[self.sp & 15] = low

    # registers -------------------------------------------------------
    def scaling(self):
        s = self.sr >> 10 & 3
        return {0: 0, 1: 1, 2: -1, 3: 0}[s]

    def limit(self, i):
        """An accumulator on its way to a bus: 48 bits."""
        v = self.acc[i]
        s = self.scaling()
        if not -(1 << 47 + s) <= v < 1 << 47 + s:
            self.sr |= L
            return (1 << 47) if v < 0 else (1 << 47) - 1
        return (v >> 1 if s > 0 else v << -s) & (1 << 48) - 1

    def get(self, c):
        if X0 <= c <= Y1:
            return self.din[c - X0]
        if c in (A, B):
            return self.limit(c - A) >> 24
        if A0 <= c < A:
            i = c & 1
            whole = self.acc[i] & M56
            if c in (A2, B2):
                return signed(whole >> 48, 8) & M24
            return whole >> (24 if c >= A1 else 0) & M24
        if R0 <= c < M0 + 8:
            return (self.r, self.n, self.m)[(c >> 3) - 2][c & 7]
        if c == SSH:
            v = self.ssh[self.sp & 15]
            self.count(-1)
            return v
        if c == SSL:
            return self.ssl[self.sp & 15]
        return {SR: self.sr, OMR: self.omr, SP: self.sp, LA: self.la,
                LC: self.lc}.get(c, 0)

    def put(self, c, v):
        v &= M24
        if X0 <= c <= Y1:
            self.din[c - X0] = v
        elif c in (A, B):
            self.acc[c - A] = signed(v, 24) << 24
        elif A0 <= c < A:
            at, width = {A0: (0, 24), A1: (24, 24), A2: (48, 8)}[c & ~1]
            hole = ((1 << width) - 1) << at
            self.acc[c & 1] = signed(
                self.acc[c & 1] & ~hole | (v << at & hole), 56)
        elif R0 <= c < M0 + 8:
            bank = (self.r, self.n, self.m)[(c >> 3) - 2]
            self.fresh = (c, bank[c & 7])
            bank[c & 7] = v & 0xFFFF
        elif c == SR:
            self.sr = v & 0xAF7F
        elif c == OMR:
            if v & 3 == 1:
                raise Leave  # the bootstrap
            self.omr = v & 0xC7
        elif c == SP:
            self.sp = v & 0x3F
        elif c == SSH:
            self.count(1)
            self.ssh[self.sp & 15] = v & 0xFFFF
        elif c == SSL:
            self.ssl[self.sp & 15] = v & 0xFFFF
        elif c == LA:
            self.la = v & 0xFFFF
        elif c == LC:
            self.lc = v & 0xFFFF

    # addresses -------------------------------------------------------
    def step_by(self, i, by, sign=1):
        """5.3: Rn moved by `by`, 16 bits, one way or the other as Mn says,
        the old values of what the last instruction wrote."""
        r, _, m = self.pointers(i)
        if m == 0:  # carries go to the right
            out = carry = 0
            for bit in range(15, -1, -1):
                t = (r >> bit & 1) + sign * (by >> bit & 1) + carry
                out |= (t & 1) << bit
                carry = t >> 1
            return out
        by = sign * signed(by, 16)
        if m >= 0x8000:
            return r + by & 0xFFFF
        size = 1
        while size < m + 1:
            size *= 2
        if by and by % size == 0:  # but 5.3.2.2: "RO + NO - MO - 1" for NO = 0
            return r + by & 0xFFFF
        base = r - r % size
        at = r % size + by
        if at > m:
            at -= m + 1
        elif at < 0:
            at += m + 1
        return base + at & 0xFFFF

    def pointers(self, i):
        v = [self.r[i], self.n[i], self.m[i]]
        for k, first in enumerate((R0, N0, M0)):
            if self.late == first + i:
                v[k] = self.late_was
        return v

    def address(self, mode, i):
        """Table A-26."""
        r, n, m = self.pointers(i)
        if mode == 4:
            return r
        if mode == 5:
            self.cost += 2
            return self.step_by(i, n)
        if mode == 7:
            self.cost += 2
            self.r[i] = self.step_by(i, 1, -1)
            return self.r[i]
        self.r[i] = self.step_by(i, n if mode < 2 else 1, 1 if mode & 1 else -1)
        return r

    def effective(self, f):
        """An address or, for the immediate, None."""
        if f["M"] == 6:
            self.cost += 2
            return None if f["R"] & 4 else self.fetch() & 0xFFFF
        return self.address(f["M"], f["R"])

    # the ALU ---------------------------------------------------------
    def judge(self, r, v):
        """A.4, of a result's 56 bits."""
        top = 47 + self.scaling()
        above = [r >> i & 1 for i in range(top, 56)]
        f = self.sr & ~(E | U | N | Z | V)
        f |= E if any(b != above[0] for b in above) else 0
        f |= U if r >> top & 1 == r >> top - 1 & 1 else 0
        f |= N if r >> 55 & 1 else 0
        f |= Z if r == 0 else 0
        f |= V | L if v else 0
        self.sr = f

    def add(self, a, b, c=0, minus=False, lost=False):
        """Two numbers of 56 bits: the sum's, with every flag."""
        b56 = (~b if minus else b) & M56
        a56 = a & M56
        r = a56 + b56 + (1 - c if minus else c)
        carry = r >> 56
        r &= M56
        over = (~(a56 ^ b56) & (a56 ^ r)) >> 55 & 1
        self.sr = self.sr & ~C | (carry ^ minus)
        self.judge(r, over or lost)
        return signed(r, 56)

    def round(self, v):
        half = 1 << 23 + self.scaling()
        q, rest = divmod(v, 2 * half)
        if rest > half or (rest == half and q & 1):
            q += 1
        return q * 2 * half

    def middle(self, i, v):
        """The logical ones: bits 47-24, and N and Z of those."""
        v &= M24
        self.acc[i] = signed(self.acc[i] & ~(M24 << 24) | v << 24, 56)
        self.sr = self.sr & ~(N | Z | V) | (N if v >> 23 else 0) | (0 if v else Z)

    def operate(self, op):
        """Tables A-27 to A-31: the low eight bits."""
        i = op >> 3 & 1
        d = self.acc[i]
        other = self.acc[1 - i]
        if op >> 7:
            one, two = [(X0, X0), (Y0, Y0), (X1, X0), (Y1, Y0), (X0, Y1), (Y0, X0),
                        (X1, Y0), (Y1, X1)][op >> 4 & 7]
            r = 2 * signed(self.din[one - X0], 24) * signed(self.din[two - X0], 24)
            if op & 4:
                r = -r
            if op & 2:
                r += d
            if op & 1:
                r = self.round(r)
            self.judge(r & M56, signed(r, 56) != r)
            self.acc[i] = signed(r, 56)
            return
        if op == 0:
            return
        jjj, k = op >> 4 & 7, op & 7
        if jjj >= 4:
            raw = self.din[(X0, Y0, X1, Y1)[jjj - 4] - X0]
            s = signed(raw, 24) << 24
            name = ("add", "tfr", "or", "eor", "sub", "cmp", "and", "cmpm")[k]
        else:
            s = other
            name = {(0, 1): "tfr", (0, 2): "addr", (0, 3): "tst", (0, 5): "cmp",
                    (0, 6): "subr", (0, 7): "cmpm", (1, 0): "add", (1, 1): "rnd",
                    (1, 2): "addl", (1, 3): "clr", (1, 4): "sub", (1, 6): "subl",
                    (1, 7): "not", (2, 2): "asr", (2, 3): "lsr", (2, 6): "abs",
                    (2, 7): "ror", (3, 2): "asl", (3, 3): "lsl", (3, 6): "neg",
                    (3, 7): "rol", (2, 0): "add", (3, 0): "add", (2, 1): "adc",
                    (3, 1): "adc", (2, 4): "sub", (3, 4): "sub", (2, 5): "sbc",
                    (3, 5): "sbc"}.get((jjj, k))
            if name is None or (name == "tst" and False):
                raise Trap
            if jjj >= 2:  # X or Y, 48 bits
                pair = self.din[:2] if jjj == 2 else self.din[2:]
                if k in (0, 1, 4, 5):
                    s = signed(pair[1] << 24 | pair[0], 48)
            raw = 0
        c = self.sr & C
        a1 = d >> 24 & M24
        doubled = signed(d * 2, 56)
        lost = (d >> 55 & 1) != (d >> 54 & 1)
        if name == "tfr":
            self.acc[i] = s
        elif name in ("add", "adc"):
            self.acc[i] = self.add(d, s, c if name == "adc" else 0)
        elif name in ("sub", "sbc"):
            self.acc[i] = self.add(d, s, c if name == "sbc" else 0, True)
        elif name == "cmp":
            self.add(d, s, 0, True)
        elif name == "cmpm":
            self.add(abs(d), abs(s), 0, True)
        elif name == "addr":
            self.acc[i] = self.add(d >> 1, s)
        elif name == "subr":
            self.acc[i] = self.add(d >> 1, s, 0, True)
        elif name == "addl":
            self.acc[i] = self.add(doubled, s, 0, False, lost)
        elif name == "subl":
            self.acc[i] = self.add(doubled, s, 0, True, lost)
        elif name == "tst":
            self.judge(d & M56, False)
        elif name in ("rnd", "clr", "abs", "neg"):
            r = {"rnd": self.round(d), "clr": 0, "abs": abs(d), "neg": -d}[name]
            self.judge(r & M56, signed(r, 56) != r)
            self.acc[i] = signed(r, 56)
        elif name == "asl":
            self.sr = self.sr & ~C | (d >> 55 & 1)
            self.judge(doubled & M56, lost)
            self.acc[i] = doubled
        elif name == "asr":
            self.sr = self.sr & ~C | d & 1
            self.judge(d >> 1 & M56, False)
            self.acc[i] = d >> 1
        elif name in ("lsl", "rol"):
            self.sr = self.sr & ~C | a1 >> 23
            self.middle(i, a1 << 1 | (c if name == "rol" else 0))
        elif name in ("lsr", "ror"):
            self.sr = self.sr & ~C | a1 & 1
            self.middle(i, a1 >> 1 | (c << 23 if name == "ror" else 0))
        else:
            self.middle(i, {"or": a1 | raw, "eor": a1 ^ raw, "and": a1 & raw,
                            "not": ~a1}[name])

    # the instructions ------------------------------------------------
    def move(self, f, space, reg, late):
        """One word: `reg` from or to memory, what is read put in `late`."""
        a = self.effective(f) if "M" in f else f["a"]
        if a is None:
            v = self.fetch()
            if f.get("W", 0):
                late.append((reg, v))
        elif f.get("W", 0):
            late.append((reg, self.read(space, a)))
        else:
            self.write(space, a, self.get(reg))

    def parallel(self, name, f):
        late = []
        long = None
        if name == "xy":
            i = f["R"]
            j = f["r"] | (0 if i & 4 else 4)
            modes = (4, 1, 2, 3)
            x = self.address(modes[f["M"]], i)
            y = self.address(modes[f["m"]], j)
            for space, a, reg, w in ((X, x, (X0, X1, A, B)[f["e"]], f["W"]),
                                     (Y, y, (Y0, Y1, A, B)[f["f"]], f["w"])):
                if w:
                    late.append((reg, self.read(space, a)))
                else:
                    self.write(space, a, self.get(reg))
        elif name in ("move_m", "move_a"):
            self.move(f, f["s"], f["d"], late)
        elif name in ("long_m", "long_a"):
            a = self.effective(f) if "M" in f else f["a"]
            which = f["L"]
            if a is None:
                raise Leave  # two words out of one
            if f["W"]:
                long = (which, self.read(X, a), self.read(Y, a))
            else:
                if which < 4:
                    high, low = ((A1, A0), (B1, B0), (X1, X0), (Y1, Y0))[which]
                    high, low = self.get(high), self.get(low)
                elif which < 6:
                    high, low = divmod(self.limit(which - 4), 1 << 24)
                else:
                    high, low = (self.get(A), self.get(B))
                    if which == 7:
                        high, low = low, high
                self.write(X, a, high)
                self.write(Y, a, low)
        elif name == "short":
            v = f["i"]
            if f["d"] in (X0, X1, Y0, Y1, A, B):
                v <<= 16
            late.append((f["d"], v))
        elif name == "reg":
            if f["e"] < 4 or f["d"] < 4:
                raise Trap
            late.append((f["d"], self.get(f["e"])))
        elif name == "update":
            self.address(f["M"], f["R"])
        elif name == "r_y":
            late.append((X0 + f["e"], self.get(A + f["d"])))
            self.move(f, Y, (Y0, Y1, A, B)[f["f"]], late)
        elif name == "x_r":
            late.append((Y0 + f["e"], self.get(A + f["d"])))
            self.move(f, X, (X0, X1, A, B)[f["f"]], late)
        elif name in ("x_r2", "r_y2"):
            space = X if name == "x_r2" else Y
            late.append((A + f["d"], self.get(X0 if space == X else Y0)))
            self.move(f, space, A + f["d"], late)
        self.operate(f["O"])
        for reg, v in late:
            self.put(reg, v)
        if long:
            which, high, low = long
            if which < 4:
                regs = ((A1, A0), (B1, B0), (X1, X0), (Y1, Y0))[which]
                self.put(regs[0], high)
                self.put(regs[1], low)
            elif which < 6:
                self.acc[which - 4] = signed(high << 24 | low, 48)
            else:
                self.put(A if which == 6 else B, high)
                self.put(B if which == 6 else A, low)

    def true(self, cccc):
        """Table A-19(b), and the conditions' own definitions."""
        f = {k: bool(self.sr & v) for k, v in
             dict(C=C, V=V, Z=Z, N=N, U=U, E=E, L=L).items()}
        less = f["N"] != f["V"]
        normal = f["Z"] or (not f["U"] and not f["E"])
        return [not f["C"], not less, not f["Z"], not f["N"], not normal, not f["E"],
                not f["L"], not f["Z"] and not less, f["C"], less, f["Z"], f["N"],
                normal, f["E"], f["L"], f["Z"] or less][cccc]

    def go(self, to):
        self.pc = to
        self.jumped = True

    def jump(self, to, sub, taken):
        """What every jump does, with the word behind it that was fetched."""
        self.where(P, self.pc)
        if taken:
            if sub:
                self.push(self.pc, self.sr)
            self.go(to)

    def alone(self, name, f):
        kind = name.split("_")[0]
        self.cost = 4
        if kind in ("jmp", "jsr", "jcc", "jscc"):
            to = self.effective(f) if "M" in f else f["a"]
            if to is None:
                raise Leave
            self.jump(to, "s" in kind, "C" not in f or self.true(f["C"]))
        elif "b" in f:
            if f["b"] > 23:
                raise Trap
            a = None
            if "M" in f:
                a = self.effective(f)
                if a is None:
                    raise Leave
            elif "d" not in f:
                a = f["a"] if "a" in f else 0xFFC0 + f["p"]
            v = self.get(f["d"]) if a is None else self.read(f["s"], a)
            bit = v >> f["b"] & 1
            if kind[0] == "j":
                self.cost += 2
                to = self.fetch() & 0xFFFF
                self.jump(to, kind[1] == "s" and kind != "jset",
                          bit == kind.endswith("set"))
                return
            self.sr = self.sr & ~C | bit
            if kind != "btst":
                one = 1 << f["b"]
                v = {"bset": v | one, "bclr": v & ~one, "bchg": v ^ one}[kind]
                if a is None:
                    self.put(f["d"], v)
                else:
                    self.write(f["s"], a, v)
        elif kind == "movep":
            pp = 0xFFC0 + f["p"]
            if "M" in f:
                other = f["t"] if "t" in f else P
                self.cost += 2 if other == P else 0
                a = self.effective(f)
                if a is None:
                    v = self.fetch()
                    if f["W"]:
                        self.write(f["s"], pp, v)
                elif f["W"]:
                    self.write(f["s"], pp, self.read(other, a))
                else:
                    self.write(other, a, self.read(f["s"], pp))
            elif f["W"]:
                self.write(f["s"], pp, self.get(f["d"]))
            else:
                self.put(f["d"], self.read(f["s"], pp))
        elif kind == "movem":
            self.cost = 6
            a = self.effective(f) if "M" in f else f["a"]
            if a is None:
                raise Leave
            if f["W"]:
                self.put(f["d"], self.read(P, a))
            else:
                self.write(P, a, self.get(f["d"]))
        elif kind in ("do", "rep"):
            if kind == "do":  # its first half is first: A-69's note 1
                self.push(self.la, self.lc)
            if "i" in f:
                n = f["h"] << 8 | f["i"]
            elif "d" in f:
                n = self.get(f["d"])
            else:
                a = self.effective(f) if "M" in f else f["a"]
                if a is None:
                    raise Leave
                n = self.read(f["s"], a)
            if kind == "rep":
                self.repeat, self.repeat_lc, self.lc = 1, self.lc, n & 0xFFFF
                return
            self.cost += 2
            self.lc = n & 0xFFFF
            self.la = self.fetch() & 0xFFFF
            self.push(self.pc, self.sr)
            self.sr |= 0x8000
        elif kind == "movec":
            self.cost = 2
            reg = 0x20 | f["d"]
            if "i" in f:
                self.put(reg, f["i"])
            elif "e" in f:
                if f["W"]:
                    self.put(reg, self.get(f["e"]))
                else:
                    self.put(f["e"], self.get(reg))
            else:
                late = []
                self.move(f, f["s"], reg, late)
                for one in late:
                    self.put(*one)
        elif kind == "lua":
            keep = self.r[f["R"]]
            self.address(f["M"], f["R"])
            v, self.r[f["R"]] = self.r[f["R"]], keep
            self.put((N0 if f["d"] & 8 else R0) + (f["d"] & 7), v)
        elif kind == "tcc":
            self.cost = 2
            jjj, i = f["J"], f["D"]
            if jjj not in (0, 4, 5, 6, 7):
                raise Trap
            if self.true(f["C"]):
                self.acc[i] = self.acc[1 - i] if jjj == 0 else \
                    signed(self.din[(0, 2, 1, 3)[jjj - 4]], 24) << 24
                if "T" in f:
                    self.put(R0 + f["T"], self.r[f["t"]])
        elif kind == "norm":
            self.cost = 2
            d = self.acc[f["d"]]
            if self.sr & E:
                self.address(3, f["R"])
                d, lost = d >> 1, False
            elif self.sr & U and not self.sr & Z:
                self.address(2, f["R"])
                lost = (d >> 55 & 1) != (d >> 54 & 1)
                d = signed(2 * d, 56)
            else:
                lost = False
            self.judge(d & M56, lost)
            self.acc[f["d"]] = d
        elif kind == "div":
            self.cost = 2
            d = self.acc[f["d"]]
            s = signed(self.din[(0, 2, 1, 3)[f["J"]]], 24) << 24
            lost = (d >> 55 & 1) != (d >> 54 & 1)
            twice = 2 * d + (self.sr & C)
            r = signed(twice + s if (d < 0) != (s < 0) else twice - s, 56)
            self.acc[f["d"]] = r
            self.sr = (self.sr & ~(C | V) | (0 if r < 0 else C) |
                       (V | L if lost else 0))
        elif kind in ("ori", "andi"):
            self.cost = 2
            if f["E"] == 3:
                raise Trap
            reg = (SR, SR, OMR)[f["E"]]
            v = f["i"]
            at = 8 if f["E"] == 0 else 0
            old = self.get(reg)
            if kind == "ori":
                new = old | v << at
            else:
                new = old & (v << at | ~(0xFF << at))
            self.put(reg, new)
        elif kind == "enddo":
            self.cost = 2
            self.loop_over()
        elif kind == "stop":
            self.cost = 2
            self.state = 3
        elif kind == "wait":
            self.cost = 16
            self.state = 2
        elif kind == "reset":
            self.ipr = 0
        elif kind in ("rts", "rti"):
            self.where(P, self.pc)
            low = self.get(SSL)
            self.go(self.get(SSH))
            if kind == "rti":
                self.put(SR, low)
        elif kind == "swi":
            self.cost = 8
            self.traps |= 0 if self.sr & 0x2000 else 8  # 8.2.3, 5
        elif kind == "nop":
            self.cost = 2
        else:
            raise AssertionError(name)

    def loop_over(self):
        """The end of a DO, 6.3.4: LF from the stack, then LA and LC."""
        self.sr = self.sr & 0x7FFF | self.get(SSL) & 0x8000
        self.get(SSH)
        self.lc = self.get(SSL)
        self.la = self.get(SSH)

    def step(self):
        at = self.pc
        self.outside = self.waits = 0
        self.jumped = False
        self.fresh = (0, 0)
        self.cost = 2
        again = self.repeat
        traced = self.sr >> 13 & 1
        op = self.fetch()
        if again:
            self.outside = self.waits = 0
        form = form_of(op)
        try:
            if form is None:
                raise Trap
            f = form.take(op)
            if "O" in f:
                self.parallel(form.name, f)
            else:
                self.alone(form.name, f)
        except Trap:
            # reserved, "will cause an illegal instruction interrupt"; the
            # manual forbids one behind a REP and does not say what it does
            if again:
                raise Leave from None
            self.traps |= 5 if traced else 1
            raise
        self.cycles += self.cost + self.waits
        self.cycles += 2 * max(0, self.outside - self.cost // 2)
        self.late, self.late_was = self.fresh
        if again:
            if self.lc != 1:
                self.lc = self.lc - 1 & 0xFFFF
                self.pc = at
                return
            self.lc, self.repeat = self.repeat_lc, 0
        if traced and not self.repeat:  # "three instruction cycles are appended"; a REP's all at once
            self.traps |= 4
            self.cycles += 6
        if (self.sr & 0x8000 and not self.jumped and not self.repeat and
                self.pc == self.la + 1 & 0xFFFF):
            if self.lc == 1:
                self.loop_over()
            else:
                self.lc = self.lc - 1 & 0xFFFF
                self.pc = self.ssh[self.sp & 15]


# ---------------------------------------------------------------------
# Cases
# ---------------------------------------------------------------------

def pointer(rng):
    k = rng.randrange(10)
    if k < 4:
        return rng.randrange(0x200)
    if k < 6:
        return rng.randrange(0x10000)
    if k < 8:
        return rng.choice((0, 0xFF, 0x100, 0x1FF, 0x200, 0x3FFF, 0x4000, 0x7FFF,
                           0x8000, 0xBFFF, 0xFFBF)) + rng.randrange(-2, 3) & 0xFFFF
    if k < 9:
        return 0xFFC0 + rng.randrange(64)
    return rng.choice((0xFFFE, 0xFFFF))


def modifier(rng):
    k = rng.randrange(8)
    if k < 3:
        return 0xFFFF
    if k == 3:
        return 0
    if k == 4:
        return (1 << rng.randrange(1, 15)) - 1
    if k == 5:
        return rng.randrange(1, 0x8000)
    return rng.randrange(1, 64)


def offset(rng):
    k = rng.randrange(6)
    if k < 3:
        return rng.randrange(-20, 21) & 0xFFFF
    if k == 3:
        return 1 << rng.randrange(16)
    if k == 4:
        return -(1 << rng.randrange(16)) & 0xFFFF
    return rng.randrange(0x10000)


def word24(rng):
    k = rng.randrange(6)
    if k == 0:
        return rng.choice((0, 0x800000, 0x7FFFFF, M24, 1, 0x400000, 0xC00000))
    if k == 1:
        return signed(1 << rng.randrange(24), 24) * rng.choice((1, -1)) & M24
    return rng.getrandbits(24)


def accumulator(rng, near):
    k = rng.randrange(8)
    if k == 0:
        return rng.choice((0, 1 << 55, (1 << 55) - 1, 1 << 47, (1 << 47) - 1,
                           -(1 << 47), -(1 << 47) - 1, 1 << 46, 1 << 48, -1)) & M56
    if k == 1:
        return rng.getrandbits(56)
    if k == 2:  # what rounding ties on
        return (rng.getrandbits(32) << 24 | rng.choice(
            (0x800000, 0x400000, 0x1000000, 0xC00000, 0x7FFFFF, 0x800001))) & M56
    if k == 3 and near is not None:  # and a compare
        return near + rng.randrange(-1, 2) & M56
    if k == 4:
        return -near & M56 if near is not None else 1 << rng.randrange(56)
    if k == 5:
        return signed(rng.getrandbits(8), 8) << 48 & M56 | rng.getrandbits(48)
    return signed(rng.getrandbits(rng.randrange(2, 57)) | 0, 48) & M56


def draw(rng, only):
    s = {}
    s["pc"] = rng.choice((0x40, 0x100, 0x1F0, 0x1FE, 0x200, 0x340, 0x1234, 0x4123))
    s["pc"] += rng.randrange(8)
    s["sr"] = rng.getrandbits(16) & 0x0F7F
    if rng.randrange(2):
        s["sr"] &= 0xF3FF  # no scaling
    s["omr"] = rng.choice((0, 0, 2, 2, 3, 4, 6, 7, 0x42, 0x82))
    s["sp"] = rng.choice((1, 2, 3, 7, 13, 14, 15, 0)) if rng.randrange(20) else \
        rng.randrange(64)
    s["la"] = pointer(rng)
    s["lc"] = rng.choice((1, 2, 3, 0, 0xFFFF, rng.randrange(0x10000)))
    if rng.randrange(8) == 0:
        s["sr"] |= 0x8000
        s["la"] = s["pc"] + rng.randrange(4)
    s["repeat"] = s["repeat_lc"] = 0
    s["ipr"] = rng.getrandbits(16) & 0xFC3F
    s["bcr"] = rng.choice((0, 0, 0xFFFF, rng.getrandbits(16)))
    s["in"] = [word24(rng) for _ in range(4)]
    one = accumulator(rng, rng.choice(s["in"]) << 24)
    s["acc"] = [one, accumulator(rng, signed(one, 56))]
    if rng.randrange(2):
        s["acc"].reverse()
    s["r"] = [pointer(rng) for _ in range(8)]
    s["n"] = [offset(rng) for _ in range(8)]
    s["m"] = [modifier(rng) for _ in range(8)]
    # as loops and subroutines leave them: an address, and a status
    s["ssh"] = [rng.choice((s["pc"] + rng.randrange(6), pointer(rng)))
                for _ in range(16)]
    s["ssl"] = [rng.getrandbits(16) for _ in range(16)]
    s["late"], s["late_was"] = 0, 0
    if rng.randrange(6) == 0:
        s["late"] = rng.randrange(0x10, 0x28)
        s["late_was"] = pointer(rng)

    program = []
    names = []
    for _ in range(rng.choice((1, 1, 1, 2, 3, 6))):
        if only or rng.randrange(40):
            form = rng.choice(only or FORMS)
            given = {}
            if "b" in form.fields and rng.randrange(16):
                given["b"] = rng.randrange(24)
            if "O" in form.fields and rng.randrange(4) == 0:
                given["O"] = rng.choice((0, 0x13, 0x1B, 0x26, 0x11, 0x19, 0x40))
            if "p" in form.fields and rng.randrange(3):
                given["p"] = rng.choice((0x3E, 0x3F))
            if "h" in form.fields and rng.randrange(4):
                given["h"], given["i"] = 0, rng.randrange(1, 5)
            if form.name == "ori" and rng.randrange(4) == 0:
                given["E"] = 1
            op = form.build(given, rng)
            names.append(form_of(op).name if form_of(op) else "reserved")
        else:
            op = rng.getrandbits(24)
            f = form_of(op)
            names.append(f.name if f else "reserved")
        program.append(op)
        if rng.randrange(2) == 0 or names[-1].endswith("_m") and op >> 11 & 7 == 6 \
                or names[-1][0] == "j" or names[-1].startswith("do"):
            program.append(rng.choice((pointer(rng), word24(rng),
                                       s["pc"] + len(program) + rng.randrange(5))))
    steps = rng.choice((1, len(names), len(names) + 3))
    return s, program, steps, names


def line_of(s, program, steps):
    v = [steps] + [s[k] for k in SCALARS] + s["acc"] + s["in"] + s["r"] + \
        s["n"] + s["m"] + s["ssh"] + s["ssl"] + program
    return " ".join("%x" % x for x in v)


LABELS = SCALARS + ["a", "b", "x0", "x1", "y0", "y1"] + \
    [k + str(i) for k in "rnm" for i in range(8)] + \
    ["ssh%d" % i for i in range(16)] + ["ssl%d" % i for i in range(16)] + \
    ["cycles", "traps", "state"]


def expected(s, program, steps):
    d = Dsp(s)
    at = s["pc"]
    for i, w in enumerate(program):
        a = at + i & 0xFFFF
        if a < 512 and s["omr"] & 3 != 3:
            d.mem[P, a] = w
        else:
            d.mem[P + 3, a % OUTSIDE] = w
    for _ in range(steps):
        if d.traps or d.state:
            break
        try:
            d.step()
        except Trap:
            break
    changed = sorted((k[0], k[1], v) for k, v in d.mem.items()
                     if v != first_word(*k))
    return d, d.out() + [d.cycles, d.traps, d.state], changed


def job(args):
    tool, count, seed, only, show = args
    rng = random.Random(seed)
    forms = [f for f in FORMS if f.name.startswith(only)] if only else None
    cases = []
    left = 0
    while len(cases) < count:
        s, program, steps, names = draw(rng, forms)
        try:
            d, regs, changed = expected(s, program, steps)
        except Leave:
            left += 1
            continue
        cases.append((s, program, steps, names, d.traps & 1, regs, changed))
    text = "\n".join(line_of(*c[:3]) for c in cases) + "\n"
    run = subprocess.run([tool], input=text, capture_output=True, text=True)
    lines = run.stdout.splitlines()
    tally = {}
    said = []
    if run.returncode or len(lines) != len(cases):
        return tally, ["%s: exit %d, %d lines for %d cases: %s" % (
            tool, run.returncode, len(lines), len(cases), run.stderr[-300:])], left
    for case, line in zip(cases, lines):
        s, program, steps, names, reserved, regs, changed = case
        got = [int(x, 16) for x in line.split()]
        head, tail = got[:len(regs)], got[len(regs):]
        memory = [tuple(tail[i:i + 3]) for i in range(0, len(tail), 3)]
        if not head[6]:
            head[7] = 0
        if reserved:  # where it stays and what it costs is its own affair
            head[0] = regs[0] = 0
            head[-3] = regs[-3] = 0
            head[5:11] = regs[5:11] = [0] * 6
        same = head == regs and sorted(memory) == changed
        for name in names[:steps]:
            t = tally.setdefault(name, [0, 0])
            t[0 if same else 1] += 1
        if not same and len(said) < show:
            what = ["%s %x for %x" % (k, g, w)
                    for k, g, w in zip(LABELS, head, regs) if g != w]
            if sorted(memory) != changed:
                what.append("memory %s for %s" % (
                    ["%x:%x=%x" % m for m in sorted(set(memory) - set(changed))],
                    ["%x:%x=%x" % m for m in sorted(set(changed) - set(memory))]))
            said.append("%s [%s] steps %d: %s\n    %s" % (
                " ".join(names), " ".join("%06x" % w for w in program), steps,
                "; ".join(what), line_of(s, program, steps)))
    return tally, said, left


def check_forms():
    """The table says one thing of each word: two forms meet only where the
    manual has one inside the other."""
    inside = {("move_m", "long_m"), ("move_a", "long_a"), ("short", "reg"),
              ("reg", "update"), ("reg", "none"), ("short", "update"),
              ("short", "none")}
    for i, a in enumerate(FORMS):
        for b in FORMS[i + 1:]:
            if (a.value ^ b.value) & a.mask & b.mask == 0:
                assert (a.name, b.name) in inside, (a.name, b.name)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("tool")
    ap.add_argument("--count", type=int, default=200000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--only")
    ap.add_argument("--show", type=int, default=5)
    args = ap.parse_args()
    check_forms()
    each = 2000
    work = [(args.tool, each, args.seed * 1000003 + i, args.only, args.show)
            for i in range(max(1, args.count // each))]
    tally = {}
    said = []
    left = 0
    with multiprocessing.Pool(args.jobs) as pool:
        for part, lines, skipped in pool.imap_unordered(job, work):
            left += skipped
            said += lines
            for k, (a, b) in part.items():
                t = tally.setdefault(k, [0, 0])
                t[0] += a
                t[1] += b
    for k in sorted(tally):
        print("%-9s %7d same %5d differ" % (k, *tally[k]))
    for line in said[:args.show]:
        print(line)
    differ = sum(t[1] for t in tally.values())
    missing = {f.name for f in FORMS} - set(tally) if not args.only else set()
    print("dsp.py: %d cases, %d left out, %d forms of %d, %d instructions in cases "
          "that differ" % (len(work) * each, left, len(tally),
                           len(FORMS) + 1, differ))
    sys.exit(1 if differ or said or missing else 0)


if __name__ == "__main__":
    main()
