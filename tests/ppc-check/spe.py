#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""spe.py - the SPE APU 1.1, generated, three ways.

    tests/ppc-check/spe.py --emu build/x/emu-host [--mode b,v] [--seed N]
                           [--count N] [--out DIR] [--only CLASS,...]

The SPE counterpart of cases.py, and built on its harness: each case
sets five 64-bit registers (both halves), the accumulator, SPEFSCR and
CR, runs one SPE instruction -- or a store and loads, for memory -- and
prints all of them. The interpreter and the JIT must print the same,
and both must match the model below.

The model is written from the RTL on each instruction page of the
e200z759n3 manual's chapter 6, in the RTL's own terms: bit ranges
numbered from the most significant, 33-bit temporaries whose bits 0 and
1 decide an overflow, SATURATE and SATURATE_ACC as the pages define
them. ppc_spe.c computes the same things on host integers and by
families of mnemonics; that the two shapes agree is the check. Two
places where a page contradicts itself are read the same way in both,
and the reason is in ppc_spe.c: evmwsmi and evmwumi leave ACC, and
evmwssf saturates on the movl it computes.

What neither can see is a misreading both share: no e200 runs SPE for
this project, and no other model is consulted (docs/frontend/ppc.md).

Under the JIT the SPE is translated inline in blocks built with MSR[SPE]
on (ppc_ir.c, lower_ev) -- everything but the evfs* and the accesses
under a TLB (modes bl and vl), which go through ppc_ir_spe, the
interpreter's code -- so the JIT column checks the lowering against the
interpreter, case by case.
"""

import argparse
import os
import random
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import cases  # noqa: E402  the harness: vectors, trap report, puthex
import efpu   # noqa: E402  the FP unit's model, for the evfs* cases

M32 = 0xFFFFFFFF
M33 = (1 << 33) - 1
M64 = (1 << 64) - 1
M65 = (1 << 65) - 1
REGS = cases.REGS          # r3..r7
SPEFSCR_SPR = 512
# SPEFSCR's integer overflow bits, in the manual's numbering
SOVH, OVH, SOV, OV = 1 << 31, 1 << 30, 1 << 15, 1 << 14
SPEFSCR_IMPL = 0xFF3EFF7F

HSPECIAL = [0x0000, 0x0001, 0x7FFF, 0x8000, 0x8001, 0xFFFF, 0x4000, 0xC000]


# --------------------------------------------------------------------
# The RTL's vocabulary
# --------------------------------------------------------------------

def bits(v, a, b, width=64):
    """v[a:b], bit 0 the most significant of `width`."""
    return (v >> (width - 1 - b)) & ((1 << (b - a + 1)) - 1)


def sx(v, n):
    v &= (1 << n) - 1
    return v - (1 << n) if v >> (n - 1) else v


def hi(v):
    return bits(v, 0, 31)


def lo(v):
    return bits(v, 32, 63)


def cat(h, l):
    return ((h & M32) << 32) | (l & M32)


def b0b1_differ(t, width):
    """ov = temp_0 xor temp_1 of a `width`-bit temporary."""
    return ((t >> (width - 1)) ^ (t >> (width - 2))) & 1


def SATURATE(ov, sat, val):
    return sat if ov else val


def SATURATE_ACC(ov, t, width, neg, pos, val):
    """The pages' SATURATE_ACC(ov, temp, neg, pos, value): bit 0 of the
    temporary is the sign of the true result."""
    if not ov:
        return val
    return neg if (t >> (width - 1)) & 1 else pos


class St:
    """Five 64-bit registers, ACC, SPEFSCR and CR."""

    def __init__(self, rng):
        self.r = {}
        for n in REGS:
            self.r[n] = cat(word(rng), word(rng))
        self.acc = cat(word(rng), word(rng))
        self.f = rng.choice([0, SOVH, SOV, SOVH | SOV, OVH | OV, SOVH | OVH | SOV | OV]) | \
            (rng.getrandbits(32) & 0x003F0000 if rng.random() < 0.3 else 0)
        # what mtspr keeps: bits 8:9 and 24 are reserved, MODE reads 0
        self.f &= SPEFSCR_IMPL
        self.cr = rng.getrandbits(32)

    def ovf(self, ovh, ovl):
        # SPEFSCR[OVH] = ovh; [OV] = ovl; the summaries accumulate
        self.f &= ~(OVH | OV) & M32
        if ovh:
            self.f |= OVH | SOVH
        if ovl:
            self.f |= OV | SOV

    def line(self):
        out = []
        for n in REGS:
            out += [hi(self.r[n]), lo(self.r[n])]
        return out + [hi(self.acc), lo(self.acc), self.f & M32, self.cr & M32]


def word(rng):
    x = rng.random()
    if x < 0.2:
        return rng.choice(cases.SPECIAL)
    if x < 0.4:
        return (rng.choice(HSPECIAL) << 16) | rng.choice(HSPECIAL)
    return rng.getrandbits(32)


# --------------------------------------------------------------------
# The model: one function per page, from its RTL
# --------------------------------------------------------------------

def both(f):
    """RD0:31 = f(RA0:31, RB0:31); RD32:63 = f(RA32:63, RB32:63)."""
    def g(s, d, a, b):
        s.r[d] = cat(f(hi(s.r[a]), hi(s.r[b])), f(lo(s.r[a]), lo(s.r[b])))
    return g


def unary(f):
    def g(s, d, a, b):
        s.r[d] = cat(f(hi(s.r[a])), f(lo(s.r[a])))
    return g


def clz(x):
    x &= M32
    return 32 - x.bit_length()


def cls(x):
    # leading bits equal to bit 0, bit 0 counted
    return clz(~x & M32) if x & 0x80000000 else clz(x)


def rotl(x, n):
    n &= 31
    return ((x << n) | (x >> (32 - n))) & M32 if n else x & M32


def SL(x, n):
    return (x << n) & M32 if n < 32 else 0


def EXTZ_SR(x, n):
    return (x & M32) >> n if n < 32 else 0


def EXTS_SR(x, n):
    return (sx(x, 32) >> min(n, 31)) & M32


SIMPLE = {
    "evaddw": both(lambda a, b: a + b),
    "evsubfw": both(lambda a, b: b - a),
    "evand": both(lambda a, b: a & b),
    "evandc": both(lambda a, b: a & ~b),
    "eveqv": both(lambda a, b: ~(a ^ b)),
    "evnand": both(lambda a, b: ~(a & b)),
    "evnor": both(lambda a, b: ~(a | b)),
    "evor": both(lambda a, b: a | b),
    "evorc": both(lambda a, b: a | ~b),
    "evxor": both(lambda a, b: a ^ b),
    "evrlw": both(lambda a, b: rotl(a, bits(b, 27, 31, 32))),
    "evslw": both(lambda a, b: SL(a, bits(b, 26, 31, 32))),
    "evsrwu": both(lambda a, b: EXTZ_SR(a, bits(b, 26, 31, 32))),
    "evsrws": both(lambda a, b: EXTS_SR(a, bits(b, 26, 31, 32))),
    "evabs": unary(lambda a: abs(sx(a, 32))),
    "evneg": unary(lambda a: -sx(a, 32)),
    "evextsb": unary(lambda a: sx(bits(a, 24, 31, 32), 8)),
    "evextsh": unary(lambda a: sx(bits(a, 16, 31, 32), 16)),
    "evcntlzw": unary(clz),
    "evcntlsw": unary(cls),
    "evrndw": unary(lambda a: (a + 0x00008000) & 0xFFFF0000),
}


def m_merge(which):
    def g(s, d, a, b):
        A, B = s.r[a], s.r[b]
        s.r[d] = {"hi": cat(hi(A), hi(B)), "lo": cat(lo(A), lo(B)),
                  "hilo": cat(hi(A), lo(B)), "lohi": cat(lo(A), hi(B))}[which]
    return g


def m_cmp(rel):
    def g(s, d, a, b, crf):
        ah, al, bh, bl = hi(s.r[a]), lo(s.r[a]), hi(s.r[b]), lo(s.r[b])
        if rel.endswith("s"):
            ah, al, bh, bl = sx(ah, 32), sx(al, 32), sx(bh, 32), sx(bl, 32)
        op = {"eq": lambda x, y: x == y, "gts": lambda x, y: x > y,
              "gtu": lambda x, y: x > y, "lts": lambda x, y: x < y,
              "ltu": lambda x, y: x < y}[rel]
        ch, cl = int(op(ah, bh)), int(op(al, bl))
        field = (ch << 3) | (cl << 2) | ((ch | cl) << 1) | (ch & cl)
        sh = 4 * (7 - crf)
        s.cr = (s.cr & ~(15 << sh) & M32) | (field << sh)
    return g


def m_divws(s, d, a, b):
    out, ov = [], []
    for x, y in ((hi(s.r[a]), hi(s.r[b])), (lo(s.r[a]), lo(s.r[b]))):
        x, y = sx(x, 32), sx(y, 32)
        o = 1
        if x < 0 and y == 0:
            q = 0x80000000
        elif x >= 0 and y == 0:
            q = 0x7FFFFFFF
        elif x == -0x80000000 and y == -1:
            q = 0x7FFFFFFF
        else:
            o = 0
            q = abs(x) // abs(y)
            q = q if (x < 0) == (y < 0) else -q
        out.append(q & M32)
        ov.append(o)
    s.r[d] = cat(*out)
    s.ovf(*ov)


def m_divwu(s, d, a, b):
    out, ov = [], []
    for x, y in ((hi(s.r[a]), hi(s.r[b])), (lo(s.r[a]), lo(s.r[b]))):
        out.append(0xFFFFFFFF if y == 0 else x // y)
        ov.append(int(y == 0))
    s.r[d] = cat(*out)
    s.ovf(*ov)


def m_brinc(s, d, a, b):
    n = 16
    mask = bits(s.r[b], 64 - n, 63)
    av = bits(s.r[a], 64 - n, 63)
    rev = lambda v: int("{:016b}".format(v & 0xFFFF)[::-1], 2)  # noqa: E731
    dd = rev(1 + rev(av | (~mask & 0xFFFF)))
    # rD32:63 = rA32:63-n || (d & mask); the upper half is not written
    s.r[d] = cat(hi(s.r[d]), (bits(s.r[a], 32, 63 - n) << n) | (dd & mask))


# The halfword multiplies (evmh*): the pages' temporaries, literally.
def halves(v, odd):
    """The even halfwords (0:15, 32:47) or the odd (16:31, 48:63)."""
    return (bits(v, 16, 31), bits(v, 48, 63)) if odd else (bits(v, 0, 15), bits(v, 32, 47))


def m_mh(name):
    # evmh <e|o> <s|u> <s|m> <i|f> <|a|aaw|anw>
    m = re.match(r"evmh([eo])([su])([sm])([if])(a|aaw|anw)?$", name)
    eo, su, sm, ifr, acc = m.groups()
    acc = acc or ""

    def g(s, d, a, b):
        A, B, ACC = s.r[a], s.r[b], s.acc
        res, ovs, movs = [], [], []
        for i, (x, y, accw) in enumerate(zip(halves(A, eo == "o"), halves(B, eo == "o"),
                                             (hi(ACC), lo(ACC)))):
            if su == "s":
                p = sx(x, 16) * sx(y, 16)   # *si; the f forms' "*" the same
            else:
                p = x * y                   # *ui
            mov = 0
            if ifr == "f":
                t1 = (p << 1) & M33         # (rA * rB) || 0, bits 0:32
                if sm == "s":
                    mov = b0b1_differ(t1, 33)
                    t = SATURATE(mov, 0x7FFFFFFF, bits(t1, 1, 32, 33))
                else:
                    t = bits(t1, 1, 32, 33)
            else:
                t = p & M32                 # temp1 0:31
            ov = 0
            if acc in ("aaw", "anw"):
                sgn = 1 if acc == "aaw" else -1
                if sm == "m":
                    r = (accw + sgn * t) & M32       # temp3 1:32
                elif su == "s":
                    t3 = (sx(accw, 32) + sgn * sx(t, 32)) & M33
                    ov = b0b1_differ(t3, 33)
                    r = SATURATE_ACC(ov, t3, 33, 0x80000000, 0x7FFFFFFF, bits(t3, 1, 32, 33))
                else:
                    t3 = (accw + sgn * t) & M33
                    ov = (t3 >> 32) & 1
                    r = SATURATE(ov, 0xFFFFFFFF if sgn > 0 else 0x00000000, bits(t3, 1, 32, 33))
            else:
                r = t
            res.append(r)
            ovs.append(mov | ov)
            movs.append(mov)
        s.r[d] = cat(*res)
        if acc:
            s.acc = s.r[d]
        if sm == "s":
            s.ovf(*ovs)
    return g


def m_mhg(name):
    # evmh <e|o> g <smf|smi|umi> <aa|an>
    m = re.match(r"evmh([eo])g(s|u)m([if])(aa|an)$", name)
    eo, su, ifr, acc = m.groups()

    def g(s, d, a, b):
        x = bits(s.r[a], 48, 63) if eo == "o" else bits(s.r[a], 32, 47)
        y = bits(s.r[b], 48, 63) if eo == "o" else bits(s.r[b], 32, 47)
        if su == "s":
            prod = (sx(x, 16) * sx(y, 16)) & M32
            t1 = sx((prod << 1) & M33, 33) if ifr == "f" else sx(prod, 32)  # EXTS(prod || 0)
        else:
            t1 = (x * y) & M32                                               # EXTZ(prod)
        t2 = (s.acc + t1) if acc == "aa" else (s.acc - t1)
        s.acc = s.r[d] = t2 & M64                                            # temp2 1:64
    return g


def m_mwh(name):
    # evmwh <s|u> <m|s> <i|f> [a]
    m = re.match(r"evmwh([su])([ms])([if])(a?)$", name)
    su, ms, ifr, a_ = m.groups()

    def g(s, d, a, b):
        res, movs = [], []
        for x, y in ((hi(s.r[a]), hi(s.r[b])), (lo(s.r[a]), lo(s.r[b]))):
            t1 = ((sx(x, 32) * sx(y, 32)) if su == "s" else x * y) & M64   # temp1 0:63
            mov = 0
            if ifr == "f":
                r = bits(t1, 1, 32)
                if ms == "s":
                    mov = b0b1_differ(t1, 64)
                    r = SATURATE(mov, 0x7FFFFFFF, r)
            else:
                r = bits(t1, 0, 31)
            res.append(r)
            movs.append(mov)
        s.r[d] = cat(*res)
        if a_:
            s.acc = s.r[d]
        if ms == "s":
            s.ovf(*movs)
    return g


def m_mwl(name):
    # evmwl <s|u> <m|s> i <|a|aaw|anw>; there is no evmwlsmi
    m = re.match(r"evmwl([su])([ms])i(a|aaw|anw)?$", name)
    su, ms, acc = m.groups()
    acc = acc or ""

    def g(s, d, a, b):
        res, ovs = [], []
        for x, y, accw in ((hi(s.r[a]), hi(s.r[b]), hi(s.acc)),
                           (lo(s.r[a]), lo(s.r[b]), lo(s.acc))):
            t1 = ((sx(x, 32) * sx(y, 32)) if su == "s" else x * y) & M64
            p = bits(t1, 32, 63)
            ov = 0
            if acc in ("aaw", "anw"):
                sgn = 1 if acc == "aaw" else -1
                if ms == "m":
                    r = (accw + sgn * p) & M32
                elif su == "s":
                    t3 = (sx(accw, 32) + sgn * sx(p, 32)) & M33   # {temp1_32, temp1_32:63}
                    ov = b0b1_differ(t3, 33)
                    r = SATURATE_ACC(ov, t3, 33, 0x80000000, 0x7FFFFFFF, bits(t3, 1, 32, 33))
                else:
                    t3 = (accw + sgn * p) & M33
                    ov = (t3 >> 32) & 1
                    r = SATURATE(ov, 0xFFFFFFFF if sgn > 0 else 0, bits(t3, 1, 32, 33))
            else:
                r = p
            res.append(r)
            ovs.append(ov)
        s.r[d] = cat(*res)
        if acc:
            s.acc = s.r[d]
        if ms == "s":
            s.ovf(*ovs)
    return g


def m_mw(name):
    # evmw <s|u> <m|s> <i|f> <|a|aa|an>
    m = re.match(r"evmw([su])([ms])([if])(a|aa|an)?$", name)
    su, ms, ifr, acc = m.groups()
    acc = acc or ""

    def g(s, d, a, b):
        x, y = lo(s.r[a]), lo(s.r[b])
        if ifr == "f":
            t1 = ((sx(x, 32) * sx(y, 32)) << 1) & M65        # (rA * rB) || 0, 0:64
            mov = b0b1_differ(t1, 65) if ms == "s" else 0
            t = SATURATE(mov, 0x7FFFFFFFFFFFFFFF, bits(t1, 1, 64, 65))
        else:
            mov = 0
            t = ((sx(x, 32) * sx(y, 32)) if su == "s" else x * y) & M64
        ov = 0
        if acc in ("aa", "an"):
            sgn = 1 if acc == "aa" else -1
            if ms == "s":
                t3 = (sx(s.acc, 64) + sgn * sx(t, 64)) & M65
                ov = b0b1_differ(t3, 65)
                t = SATURATE_ACC(ov, t3, 65, 0x8000000000000000, 0x7FFFFFFFFFFFFFFF,
                                 bits(t3, 1, 64, 65))
            else:
                t = (s.acc + sgn * t) & M64
        s.r[d] = t
        if acc:              # evmwsmi and evmwumi: A=0, ACC untouched
            s.acc = t
        if ms == "s":
            # SPEFSCR[OVH] = 0; [OV] = mov | ov; [SOV] |= mov | ov
            s.f &= ~(OVH | OV) & M32
            if mov | ov:
                s.f |= OV | SOV
    return g


def m_accw(name):
    # ev <add|subf> <s|u> <m|s> iaaw
    m = re.match(r"ev(add|subf)([su])([ms])iaaw$", name)
    op, su, ms = m.groups()

    def g(s, d, a, b):
        res, ovs = [], []
        for accw, x in ((hi(s.acc), hi(s.r[a])), (lo(s.acc), lo(s.r[a]))):
            sgn = 1 if op == "add" else -1
            ov = 0
            if ms == "m":
                r = (accw + sgn * x) & M32
            elif su == "s":
                t = (sx(accw, 32) + sgn * sx(x, 32)) & M33
                ov = b0b1_differ(t, 33)
                r = SATURATE_ACC(ov, t, 33, 0x80000000, 0x7FFFFFFF, bits(t, 1, 32, 33))
            else:
                t = (accw + sgn * x) & M33
                ov = (t >> 32) & 1
                r = SATURATE(ov, 0xFFFFFFFF if sgn > 0 else 0, bits(t, 1, 32, 33))
            res.append(r)
            ovs.append(ov)
        s.r[d] = s.acc = cat(*res)
        if ms == "s":
            s.ovf(*ovs)
    return g


MH = ["evmh%s%s" % (eo, k) for eo in "eo" for k in (
    "smf", "smfa", "smfaaw", "smfanw", "smi", "smia", "smiaaw", "smianw",
    "ssf", "ssfa", "ssfaaw", "ssfanw", "ssiaaw", "ssianw",
    "umi", "umia", "umiaaw", "umianw", "usiaaw", "usianw")]
MHG = ["evmh%sg%s" % (eo, k) for eo in "eo" for k in (
    "smfaa", "smfan", "smiaa", "smian", "umiaa", "umian")]
MWH = ["evmwh" + k for k in ("smf", "smfa", "smi", "smia", "ssf", "ssfa", "umi", "umia")]
MWL = ["evmwl" + k for k in ("umi", "umia", "smiaaw", "smianw", "ssiaaw", "ssianw",
                             "umiaaw", "umianw", "usiaaw", "usianw")]
MW = ["evmw" + k for k in ("smf", "smfa", "smfaa", "smfan", "smi", "smia", "smiaa",
                           "smian", "ssf", "ssfa", "ssfaa", "ssfan", "umi", "umia",
                           "umiaa", "umian")]
ACCW = ["ev%s%siaaw" % (op, k) for op in ("add", "subf") for k in ("sm", "ss", "um", "us")]

THREE = dict(SIMPLE)
THREE.update({"evmergehi": m_merge("hi"), "evmergelo": m_merge("lo"),
              "evmergehilo": m_merge("hilo"), "evmergelohi": m_merge("lohi"),
              "evdivws": m_divws, "evdivwu": m_divwu, "brinc": m_brinc})
for n in MH:
    THREE[n] = m_mh(n)
for n in MHG:
    THREE[n] = m_mhg(n)
for n in MWH:
    THREE[n] = m_mwh(n)
for n in MWL:
    THREE[n] = m_mwl(n)
for n in MW:
    THREE[n] = m_mw(n)
UNARY = {"evabs", "evneg", "evextsb", "evextsh", "evcntlzw", "evcntlsw", "evrndw"}


def m_evmra(s, d, a, b):
    s.acc = s.r[d] = s.r[a]


for n in ACCW:
    THREE[n] = m_accw(n)
TWO_ACC = set(ACCW) | {"evmra"}
THREE["evmra"] = m_evmra


# --------------------------------------------------------------------
# The generators
# --------------------------------------------------------------------

def R(rng):
    return rng.choice(REGS)


def lane_addend(mn, A, B, lane):
    """What a saturating accumulate adds to ACC's word in `lane` (0 the
    high), as the generator needs it to put the sum at the boundary --
    an approximation is harmless here: a wrong one only makes the case
    less pointed, since the model decides the answer."""
    m = re.match(r"evmh([eo])([su])s([if])(aaw|anw)$", mn)
    if m:
        x, y = halves(A, m.group(1) == "o")[lane], halves(B, m.group(1) == "o")[lane]
        p = sx(x, 16) * sx(y, 16) if m.group(2) == "s" else x * y
        return min(p << 1, 0x7FFFFFFF) if m.group(3) == "f" else p
    m = re.match(r"evmwl([su])si(aaw|anw)$", mn)
    if m:
        x, y = (hi(A), hi(B)) if lane == 0 else (lo(A), lo(B))
        p = (x * y) & M32
        return sx(p, 32) if m.group(1) == "s" else p
    m = re.match(r"ev(add|subf)([su])siaaw$", mn)
    if m:
        x = hi(A) if lane == 0 else lo(A)
        return sx(x, 32) if m.group(2) == "s" else x
    return None


def at_boundary(rng, st, mn, a, b):
    """ACC's words set so that a saturating sum or difference lands on
    its boundary or one past it: unsigned 0xFFFFFFFF and 0 -- where `>`
    and `>=`, `< 0` and `< -1` differ -- and the signed pair."""
    sub = mn.endswith("anw") or mn.startswith("evsubf")
    uns = "us" in mn
    words = []
    for lane in (0, 1):
        p = lane_addend(mn, st.r[a], st.r[b], lane)
        if p is None:
            return
        if uns:
            target = (0 if sub else 0xFFFFFFFF) + rng.choice([-1, 0, 1])
        else:
            target = rng.choice([0x7FFFFFFF, -0x80000000]) + rng.choice([-1, 0, 1])
        words.append((target + p if sub else target - p) & M32)
    st.acc = cat(*words)


def g_alu(rng, st, v):
    """Everything that reads registers and writes one, ACC or SPEFSCR."""
    mn = rng.choice(sorted(THREE))
    d, a, b = R(rng), R(rng), R(rng)
    if rng.random() < 0.15:
        b = a  # equal operands: a relation, not a value
    if rng.random() < 0.25:
        # -1.0 in both operands' elements, a lane at a time: the one
        # fractional product that saturates (0x8000 * 0x8000, and
        # 0x80000000 squared), which random halves meet once in 1,600
        for lane in (0, 1):
            if rng.random() < 0.6:
                # a word multiply's -1.0 is the whole word: one choice in
                # four left evmwhssf's saturation unasked in 6,000 cases
                w = (0x80000000 if mn.startswith("evmw") and rng.random() < 0.7 else
                     rng.choice([0x80008000, 0x80000000, 0x8000FFFF, 0xFFFF8000]))
                sh = 32 * (1 - lane)
                st.r[a] = (st.r[a] & ~(M32 << sh) & M64) | (w << sh)
                st.r[b] = (st.r[b] & ~(M32 << sh) & M64) | (w << sh)
    if rng.random() < 0.25:
        # the accumulator at an edge a sum or a difference crosses
        edge = [0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x00000000, 0x7FFFFFFE, 0x80000001]
        st.acc = cat(rng.choice(edge), rng.choice(edge))
        if rng.random() < 0.3:
            st.acc = rng.choice([0x7FFFFFFFFFFFFFFF, 0x8000000000000000, M64, 0])
    if rng.random() < 0.4:
        at_boundary(rng, st, mn, a, b)
    if mn.startswith("evdivw") and a != b:
        # a lane at a time: over zero, a zero over zero (which `>= 0`
        # sends to 0x7FFFFFFF), and the signed divide's one overflow
        words_a, words_b = [hi(st.r[a]), lo(st.r[a])], [hi(st.r[b]), lo(st.r[b])]
        for lane in (0, 1):
            k = rng.randrange(5)
            if k == 0:
                words_b[lane] = 0
            elif k == 1:
                words_a[lane], words_b[lane] = 0, 0
            elif k == 2:
                words_a[lane], words_b[lane] = 0x80000000, 0xFFFFFFFF
        st.r[a], st.r[b] = cat(*words_a), cat(*words_b)
    f = THREE[mn]
    if mn in UNARY or mn in TWO_ACC:
        line = "%s %d,%d" % (mn, d, a)
    else:
        line = "%s %d,%d,%d" % (mn, d, a, b)
    return [line], lambda s: f(s, d, a, b)


def g_imm(rng, st, v):
    """The immediates: in the rA field (evaddiw, evsubifw, evsplat*) or
    the rB field (the shifts and rotate)."""
    mn = rng.choice(["evaddiw", "evsubifw", "evsplati", "evsplatfi", "evslwi",
                     "evsrwiu", "evsrwis", "evrlwi"])
    d, a = R(rng), R(rng)
    u = rng.choice([0, 1, 15, 16, 31, rng.randrange(32)])
    if mn == "evaddiw":
        def f(s):
            s.r[d] = cat(hi(s.r[a]) + u, lo(s.r[a]) + u)
        return ["evaddiw %d,%d,%d" % (d, a, u)], f
    if mn == "evsubifw":
        def f(s):
            s.r[d] = cat(hi(s.r[a]) - u, lo(s.r[a]) - u)
        return ["evsubifw %d,%d,%d" % (d, u, a)], f
    if mn in ("evsplati", "evsplatfi"):
        si = rng.choice([-16, -1, 0, 1, 15, rng.randrange(-16, 16)])

        def f(s):
            w = sx(si, 5) & M32 if mn == "evsplati" else ((si & 31) << 27)
            s.r[d] = cat(w, w)
        return ["%s %d,%d" % (mn, d, si)], f
    op = {"evslwi": lambda x: SL(x, u), "evsrwiu": lambda x: EXTZ_SR(x, u),
          "evsrwis": lambda x: EXTS_SR(x, u), "evrlwi": lambda x: rotl(x, u)}[mn]

    def f(s):
        s.r[d] = cat(op(hi(s.r[a])), op(lo(s.r[a])))
    return ["%s %d,%d,%d" % (mn, d, a, u)], f


def g_cmp(rng, st, v):
    rel = rng.choice(["eq", "gts", "gtu", "lts", "ltu"])
    crf, a, b = rng.randrange(8), R(rng), R(rng)
    if rng.random() < 0.3:
        # one element equal, the other not: the case where AND and OR differ
        st.r[b] = cat(hi(st.r[a]), lo(st.r[b]))
    f = m_cmp(rel)
    return ["evcmp%s %d,%d,%d" % (rel, crf, a, b)], lambda s: f(s, 0, a, b, crf)


def g_sel(rng, st, v):
    d, a, b, crf = R(rng), R(rng), R(rng), rng.randrange(8)

    def f(s):
        field = (s.cr >> (4 * (7 - crf))) & 15
        s.r[d] = cat(hi(s.r[a]) if field & 8 else hi(s.r[b]),
                     lo(s.r[a]) if field & 4 else lo(s.r[b]))
    return ["evsel %d,%d,%d,%d" % (d, a, b, crf)], f


LOADS = {
    # name: (size, fn(mem bytes at EA) -> 64-bit value)
    "evldd": (8, lambda m: int.from_bytes(m[0:8], "big")),
    "evldw": (8, lambda m: int.from_bytes(m[0:8], "big")),
    "evldh": (8, lambda m: int.from_bytes(m[0:8], "big")),
    "evlwhe": (4, lambda m: cat(int.from_bytes(m[0:2], "big") << 16,
                                int.from_bytes(m[2:4], "big") << 16)),
    "evlwhou": (4, lambda m: cat(int.from_bytes(m[0:2], "big"),
                                 int.from_bytes(m[2:4], "big"))),
    "evlwhos": (4, lambda m: cat(sx(int.from_bytes(m[0:2], "big"), 16),
                                 sx(int.from_bytes(m[2:4], "big"), 16))),
    "evlwwsplat": (4, lambda m: cat(int.from_bytes(m[0:4], "big"),
                                    int.from_bytes(m[0:4], "big"))),
    "evlwhsplat": (4, lambda m: cat(int.from_bytes(m[0:2], "big") * 0x10001,
                                    int.from_bytes(m[2:4], "big") * 0x10001)),
    "evlhhesplat": (2, lambda m: cat(int.from_bytes(m[0:2], "big") << 16,
                                     int.from_bytes(m[0:2], "big") << 16)),
    "evlhhousplat": (2, lambda m: cat(int.from_bytes(m[0:2], "big"),
                                      int.from_bytes(m[0:2], "big"))),
    "evlhhossplat": (2, lambda m: cat(sx(int.from_bytes(m[0:2], "big"), 16),
                                      sx(int.from_bytes(m[0:2], "big"), 16))),
}
STORES = {
    # name: (size, fn(64-bit value) -> bytes)
    "evstdd": (8, lambda v: v.to_bytes(8, "big")),
    "evstdw": (8, lambda v: v.to_bytes(8, "big")),
    "evstdh": (8, lambda v: v.to_bytes(8, "big")),
    "evstwwe": (4, lambda v: hi(v).to_bytes(4, "big")),
    "evstwwo": (4, lambda v: lo(v).to_bytes(4, "big")),
    "evstwhe": (4, lambda v: bits(v, 0, 15).to_bytes(2, "big") + bits(v, 32, 47).to_bytes(2, "big")),
    "evstwho": (4, lambda v: bits(v, 16, 31).to_bytes(2, "big") + bits(v, 48, 63).to_bytes(2, "big")),
}


def li32(v, r, val):
    val &= M32
    if v:
        return ["e_lis %d,%d" % (r, val >> 16), "e_or2i %d,%d" % (r, val & 0xFFFF)]
    return ["lis %d,%d" % (r, sx(val >> 16, 16)), "ori %d,%d,%d" % (r, r, val & 0xFFFF)]


# Each access's element width: in a little-endian page every element is
# reversed in its own width (figures 6-103 to 6-137), so evldd turns all
# eight bytes round and evldw each word.
WIDTH = {"evldd": 8, "evldw": 4, "evldh": 2, "evlwhe": 2, "evlwhou": 2, "evlwhos": 2,
         "evlwwsplat": 4, "evlwhsplat": 2, "evlhhesplat": 2, "evlhhousplat": 2,
         "evlhhossplat": 2, "evstdd": 8, "evstdw": 4, "evstdh": 2, "evstwwe": 4,
         "evstwwo": 4, "evstwhe": 2, "evstwho": 2}


def swab(b, w):
    """Each w-byte element of b reversed in place."""
    return b"".join(b[i:i + w][::-1] for i in range(0, len(b), w))


def g_mem(rng, st, v, le=False):
    """Known bytes, an SPE store over them, an SPE load and two words of
    lwz to see what the store did. r11 is the buffer (8-aligned); r12 an
    index, so the x-forms are reached too. With `le` the SPE accesses go
    through r14, the buffer's page again with MAS2[E] (cases.le_alias),
    and lwz still reads it big-endian through r11."""
    base = 14 if le else 11
    window = [rng.getrandbits(32) for _ in range(4)]
    lines = []
    for i, w in enumerate(window):
        lines += li32(v, 12, w) + [("e_stw 12,%d(11)" if v else "stw 12,%d(11)") % (4 * i)]
    sn = rng.choice(sorted(STORES))
    ln = rng.choice(sorted(LOADS))
    ssz, sfn = STORES[sn]
    lsz, lfn = LOADS[ln]
    so = rng.randrange(16 // ssz) * ssz
    lo_ = rng.randrange(16 // lsz) * lsz
    s_reg, d, o1, o2 = R(rng), R(rng), R(rng), R(rng)
    while o1 in (d,):
        o1 = R(rng)
    while o2 in (d, o1):
        o2 = R(rng)
    li = "e_li 12,%d" if v else "li 12,%d"
    if rng.random() < 0.5:
        lines += [li % so, "%sx %d,%d,12" % (sn, s_reg, base)]
    else:
        lines += ["%s %d,%d(%d)" % (sn, s_reg, so, base)]
    if rng.random() < 0.5:
        lines += [li % lo_, "%sx %d,%d,12" % (ln, d, base)]
    else:
        lines += ["%s %d,%d(%d)" % (ln, d, lo_, base)]
    wo = rng.randrange(3) * 4
    lines += [("e_lwz %d,%d(11)" if v else "lwz %d,%d(11)") % (o1, wo),
              ("e_lwz %d,%d(11)" if v else "lwz %d,%d(11)") % (o2, wo + 4)]

    def f(s):
        mem = bytearray(b"".join(w.to_bytes(4, "big") for w in window))
        out = sfn(s.r[s_reg])
        mem[so:so + ssz] = swab(out, WIDTH[sn]) if le else out
        got = bytes(mem[lo_:lo_ + lsz])
        s.r[d] = lfn(swab(got, WIDTH[ln]) if le else got)
        # lwz writes the lower half and leaves the upper (6.2.3)
        s.r[o1] = cat(hi(s.r[o1]), int.from_bytes(mem[wo:wo + 4], "big"))
        s.r[o2] = cat(hi(s.r[o2]), int.from_bytes(mem[wo + 4:wo + 8], "big"))
    return lines, f


def g_lower(rng, st, v):
    """A 32-bit instruction leaves the upper half (6.2.3): add, a
    record-form and, lwz is in g_mem; a load immediate here."""
    d, a, b = R(rng), R(rng), R(rng)
    k = rng.randrange(-32768, 32768)
    pick = rng.randrange(3)
    if pick == 0:
        def f(s):
            s.r[d] = cat(hi(s.r[d]), lo(s.r[a]) + lo(s.r[b]))
        return ["add %d,%d,%d" % (d, a, b)], f
    if pick == 1:
        def f(s):
            s.r[d] = cat(hi(s.r[d]), k)
        return [("e_li %d,%d" if v else "li %d,%d") % (d, k)], f

    def f(s):
        r = lo(s.r[a]) | lo(s.r[b])
        s.r[d] = cat(hi(s.r[d]), r)
        # CR0 from the result, SO from XER, which the harness clears
        s.cr = (s.cr & 0x0FFFFFFF) | ((8 if sx(r, 32) < 0 else 4 if r else 2) << 28)
    return ["or. %d,%d,%d" % (d, a, b)], f


def g_evfs(rng, st, v):
    """The EFPU's vector half inside a block, against efpu.py's model of
    it -- exact arithmetic, its own rounding -- with every interrupt
    disabled, so the case runs on to its dump. A rounding mode and the
    sticky and H bits come from the generated SPEFSCR."""
    mn = rng.choice(efpu.VALL)
    d, a, b = R(rng), R(rng), R(rng)
    for r in (a, b, d):
        st.r[r] = cat(efpu.rnd_fp(rng), efpu.rnd_fp(rng))
    st.f &= ~0x7C & M32  # FINXE .. FOVFE clear: no interrupt
    crf = rng.randrange(8)
    if mn in efpu.VCOMPARES:
        line = "%s %d,%d,%d" % (mn, crf, a, b)
    elif mn in efpu.VUNARY_B:
        line = "%s %d,%d" % (mn, d, b)
    elif mn in ("evfsabs", "evfsnabs", "evfsneg", "evfssqrt"):
        line = "%s %d,%d" % (mn, d, a)
    else:
        line = "%s %d,%d,%d" % (mn, d, a, b)

    def f(s):
        A, B, D = s.r[a], s.r[b], s.r[d]
        dh, dl, fs, irq, cr = efpu.vmodel(mn, s.f, hi(A), lo(A), hi(B), lo(B), hi(D), lo(D))
        assert irq == 0
        s.f = fs
        if mn in efpu.VCOMPARES:
            sh = 4 * (7 - crf)
            s.cr = (s.cr & ~(15 << sh) & M32) | (cr << sh)
        else:
            s.r[d] = cat(dh, dl)
    return [line], f


CLASSES = {"evfs": g_evfs, "alu": g_alu, "imm": g_imm, "cmp": g_cmp, "sel": g_sel, "mem": g_mem,
           "lower": g_lower, "mem_le": lambda rng, st, v: g_mem(rng, st, v, True)}
WEIGHT = {"evfs": 4, "alu": 12, "imm": 3, "cmp": 2, "sel": 1, "mem": 4, "lower": 1, "mem_le": 4}


# --------------------------------------------------------------------
# The image
# --------------------------------------------------------------------

def spe_on(a):
    # MSR[SPE], bit 6: 0x02000000
    a.emit("mfmsr 12", "e_or2is 12,0x0200" if a.v else "oris 12,12,0x0200", "mtmsr 12")
    a.emit("se_isync" if a.v else "isync")


def set64(a, r, val):
    """Both halves: the upper through a scratch register and evmergelo."""
    a.li32(r, hi(val))
    a.li32(12, lo(val))
    a.emit("evmergelo %d,%d,12" % (r, r))


def dump(a):
    """r3..r7 as hi lo, ACC hi lo, SPEFSCR, CR: fourteen words a line."""
    o = a.out
    o.append("spedump:")
    a.emit("mfspr 25,8")
    for n in REGS:
        a.emit("evmergehi 21,%d,%d" % (n, n))
        a.bl("puthex")
        a.emit("or 21,%d,%d" % (n, n))
        a.bl("puthex")
    # ACC by adding zero products to it: rD = ACC = ACC + 0 (6.2.2)
    a.emit("evxor 22,22,22", "evmwumiaa 23,22,22", "evmergehi 21,23,23")
    a.bl("puthex")
    a.emit("or 21,23,23")
    a.bl("puthex")
    a.emit("mfspr 21,%d" % SPEFSCR_SPR)
    a.bl("puthex")
    a.emit("mfcr 21")
    a.bl("puthex")
    a.li(20, 10)
    a.emit("e_stb 20,0(30)" if a.v else "stb 20,0(30)")
    a.emit("mtspr 8,25")
    a.emit("se_blr" if a.v else "blr")


def build(mode, seed, count, only):
    rng = random.Random(seed)
    a = cases.Asm(mode)
    cases.harness_head(a)
    spe_on(a)
    a.b("cases_start")
    dump(a)
    a.out.append("cases_start:")
    names = [n for n in sorted(CLASSES) if not only or n in only]
    # the little-endian builds: their memory cases, and the big-endian
    # ones beside them, translated through the TLB
    names = [n for n in names if (n in ("mem_le", "mem") if a.le else n != "mem_le")]
    bag = [n for n in names for _ in range(WEIGHT[n])]
    want, info = [], []
    for i in range(count):
        cls = rng.choice(bag)
        st = St(rng)
        lines, model = CLASSES[cls](rng, st, a.v)
        for n in REGS:
            set64(a, n, st.r[n])
        set64(a, 13, st.acc)
        a.emit("evmra 13,13")
        a.li32(12, st.f)
        a.emit("mtspr %d,12" % SPEFSCR_SPR)
        a.li32(12, st.cr)
        a.emit("mtcrf 255,12")
        a.li(12, 0)
        a.emit("mtspr 1,12")  # XER clear: or.'s CR0[SO] is 0
        for l in lines:
            a.emit(l)
        a.bl("spedump")
        model(st)
        want.append(st.line())
        info.append("%s: %s" % (cls, "; ".join(lines)))
    cases.harness_tail(a)
    return "\n".join(a.out) + "\n", want, info


LINE = re.compile(r"^([0-9a-f]{8} ){14}$")


def run_emu(emu, elf, jit, cap):
    cmd = [emu] + (["--jit"] if jit else []) + ["--max-insn", str(cap), elf]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       universal_newlines=True)
    return [l for l in r.stdout.splitlines() if LINE.match(l)], r.stdout


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--emu", required=True)
    ap.add_argument("--mode", default="b,v,bl,vl")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--count", type=int, default=2000)
    ap.add_argument("--out", default="/tmp/ppc-spe")
    ap.add_argument("--only", default="")
    ap.add_argument("-v", "--verbose", type=int, default=8)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    only = [x for x in a.only.split(",") if x]
    failed = False
    for mode in a.mode.split(","):
        src, want, info = build(mode, a.seed, a.count, only)
        base = os.path.join(a.out, "spe-%s-%d" % (mode, a.seed))
        open(base + ".s", "w").write(src)
        open(base + ".ld", "w").write(cases.LDS)
        # gas drops tlbwe for some orders of these (-mspe before -mvle,
        # -mefs2 anywhere); a trailing -many brings it back, the same word
        asf = ["-a32", "-mbig"] + (["-mvle", "-mspe", "-mefs2", "-many"] if mode[0] == "v"
                                   else ["-me500", "-mspe", "-mefs2", "-many"])
        r = subprocess.run([cases.AS] + asf + ["-o", base + ".o", base + ".s"],
                           stderr=subprocess.PIPE, universal_newlines=True)
        if r.returncode != 0:
            print("mode %s: the assembler rejected the cases:" % mode)
            for l in r.stderr.splitlines()[:a.verbose]:
                print("    " + l)
            failed = True
            continue
        subprocess.run([cases.LD, "-m", "elf32ppc", "--build-id=none", "-T", base + ".ld",
                        "-o", base + ".elf", base + ".o"], check=True)
        cap = 3000 * a.count + 100000
        interp, raw_i = run_emu(a.emu, base + ".elf", False, cap)
        jit, raw_j = run_emu(a.emu, base + ".elf", True, cap)
        entries = re.search(r"blk entr\s+(\d+)", raw_j)
        bad_model = bad_jit = shown = 0
        seen = set()
        for i in range(a.count):
            li = interp[i] if i < len(interp) else None
            lj = jit[i] if i < len(jit) else None
            if li is None or lj is None:
                break
            seen.update(t.split()[0].rstrip("x") if t.split()[0].endswith("x") and
                        t.split()[0].rstrip("x") in set(LOADS) | set(STORES) else t.split()[0]
                        for t in info[i].split(": ", 1)[1].split("; ")
                        if t.startswith(("ev", "brinc")))
            if li != lj:
                bad_jit += 1
                if shown < a.verbose:
                    shown += 1
                    print("  case %d  %s\n    interp %s\n    jit    %s" % (i, info[i], li, lj))
            got = [int(x, 16) for x in li.split()]
            if got != want[i]:
                bad_model += 1
                if shown < a.verbose:
                    shown += 1
                    print("  case %d  %s\n    interp %s\n    model  %s" % (
                        i, info[i], li, " ".join("%08x" % w for w in want[i])))
        short = len(interp) != a.count or len(jit) != a.count
        ok = not (bad_model or bad_jit or short or not entries or int(entries.group(1)) == 0)
        print("mode %s seed %d: %d cases, %d mnemonics; interp vs model %d wrong, "
              "jit vs interp %d wrong; %s block entries%s" % (
                  mode, a.seed, a.count, len(seen), bad_model, bad_jit,
                  entries.group(1) if entries else "no",
                  "" if not short else
                  "; RAN SHORT: interp %d lines, jit %d" % (len(interp), len(jit))))
        if short:
            for raw in (raw_i, raw_j):
                for l in [l for l in raw.splitlines() if "TRAP" in l or "emu:" in l][:4]:
                    print("    " + l)
        failed |= not ok
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
