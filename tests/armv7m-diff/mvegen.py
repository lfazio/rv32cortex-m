#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""mvegen.py - ARMv8.1-M's vector instructions, for the board diff.

One case is one encoding of scripts/mve-table.py with random fields, or a
few of them behind a VPST or a VPT, or a loop. All are raw cases
(rawgen.py): `.inst.w`, and a fault is an answer like any other.

The harness (harness.c, DIFF_FLAG_MVE) gives every case a random VPR,
FPSCR with LTPSIZE in it, and lr -- so half of the cases run tail
predicated and a quarter in the middle of a VPT block -- and prints all
three afterwards, with the ECI of the frame if it faulted. FPSCR and VPR
are loaded last, from the stack, as nothing between them and the
instruction may be predicated.

What is left out is what the run would not survive or could not compare: sp
and pc as a general register, which --odd asks, and sp as a base.

    mvegen.py --seed N --count N --out DIR [--ops VADD,VLDRG] [--odd]
"""

import argparse
import importlib.util
import os
import random
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


gen = load("gen", os.path.join(HERE, "gen.py"))
mve = load("mve_table", os.path.join(ROOT, "scripts", "mve-table.py"))

AT = gen.MEM_BASE
FAULTS = 0.12  # how many of the loads and stores are refused partway
SHOULD = False  # should-be bits at random
RAMPS = False  # VIWDUP and VDWDUP given any two numbers
VPST = 0xFE310F4D

# Where a row's format says a general register is: (shift, bits, how the
# number is made of them).
FIELDS = {"r": (0, 4, 1, 0), "t": (12, 4, 1, 0), "N": (16, 4, 1, 0),
          "D": (13, 3, 2, 0), "g": (20, 3, 2, 1), "f": (17, 3, 2, 0),
          "k": (1, 3, 2, 1), "l": (16, 4, 1, 0), "O": (16, 4, 1, 0),
          "G": (16, 4, 1, 0), "o": (16, 3, 1, 0)}


def letters(row):
    f = row.fmt
    return [f[i + 1] for i in range(len(f) - 1) if f[i] == "%"]


def core_regs(row, w):
    out = []
    for ch in letters(row):
        if ch in FIELDS:
            sh, n, mul, add = FIELDS[ch]
            out.append((ch, (w >> sh & (1 << n) - 1) * mul + add))
    return out


def word(rng, row, odd=False):
    """A word of the row, with no sp or pc -- or, `odd`, with one."""
    for _ in range(200):
        w = row.random(rng, SHOULD)
        if mve.decode(w) is not row:
            continue
        rs = [n for _, n in core_regs(row, w)]
        if any(n in (13, 15) for n in rs) == odd:
            if row.op in ("VCMP", "VCMPF") and rng.random() < 0.5:
                w &= ~0x0040E000  # a compare, and not a VPT
            return w
    return None


class Mem:
    """What a load or store needs set up, and the memory it answers for."""

    def __init__(self, rng, row, w, tag):
        self.setup = []
        self.data = []
        self.lo = self.hi = 0
        self.addr = 0
        lt = letters(row)
        bits = lambda n: w >> n & 1
        lane = row.lane(w)
        skew = rng.choice([0] * 9 + [1, 2, 4])
        if "o" in lt or "O" in lt or "l" in lt:
            base = dict(core_regs(row, w))[next(c for c in lt if c in "oOl")]
            at = AT + 8 * skew if skew > 1 else AT + skew
            if rng.random() < FAULTS:  # or off the end of it, by some lanes
                at = 16384 - 4 * rng.randrange(1, 17)
                if "l" not in lt and bits(24):
                    off = (w & 127) << (1 if "WH" in row.flags else
                                        0 if "WB" in row.flags else row.lane(w))
                    at += -off if bits(23) else off
            self.setup = ["ldr r%d, =diff_mem+%d" % (base, at)]
            self.lo, self.hi = (AT - 560, AT + 560) if at < 12000 else \
                (16384 - 1024, 16384)
            self.addr = 0
        elif "G" in lt:
            base = dict(core_regs(row, w))["G"]
            ms = 0 if "WB" in row.flags else 1 if "WH" in row.flags else \
                2 if "WW" in row.flags else 3
            shift = ms if bits(0) else 0
            n, per = 16 >> lane, 8 << lane
            offs = []
            for _ in range(n):
                o = rng.randrange(0, 1 << min(8, per)) if per == 8 else \
                    rng.randrange(0, 1200)
                if not shift:
                    o &= ~((1 << ms) - 1)
                offs.append(min(o, 1200 >> shift & ~((1 << ms) - 1)
                                if not shift else 1200 >> shift))
            if rng.random() < FAULTS and per > 8:  # one that is refused
                offs[rng.randrange(n)] = rng.choice(
                    [1, 2, 3, 0xF000, 0xFFFF] +
                    ([0x7FFFFFF0, 0x10000000] if per == 32 else []))
            q = 0
            for i, o in enumerate(offs):
                q |= o << per * i
            self.data = [q >> 32 * i & 0xFFFFFFFF for i in range(4)]
            self.q = w >> 1 & 7
            at = AT
            if per == 8 and rng.random() < FAULTS:
                at = 16384 - rng.randrange(120, 250)  # some past the end
            self.setup = ["ldr r%d, =%s" % (base, tag),
                          "vldm r%d, {s%d-s%d}" % (base, 4 * self.q,
                                                   4 * self.q + 3),
                          "ldr r%d, =diff_mem+%d" % (base, at)]
            self.lo, self.hi = at - 32, min(at + 1280 + 32, 16384)
        else:  # H: a vector of addresses
            dbl = bits(8)
            self.q = w >> 17 & 7
            offs = [AT + 8 * rng.randrange(-60, 60) for _ in range(4)]
            if not dbl:
                offs = [o + rng.choice([0, 4]) for o in offs]
            if rng.random() < FAULTS:
                offs[rng.randrange(4)] += rng.choice([1, 2, 0x4000000])
            self.data = ["diff_mem+%d" % o for o in offs]
            self.setup = ["ldr r0, =%s" % tag,
                          "vldm r0, {s%d-s%d}" % (4 * self.q, 4 * self.q + 3),
                          "ldr r0, =0x5a5a1234"]
            self.lo, self.hi = AT - 480 - 1016 - 8, AT + 480 + 1016 + 16


class MveCase(gen.Case):
    def __init__(self, lines, text, mem=None, tag=None):
        super().__init__(lines, text=text, fp=True)
        self.raw = True
        self.data = []
        self.late = []
        self.wild = False
        if mem:
            self.setup, self.mem = mem.setup, (mem.lo, mem.hi)
            self.data, self.tag = mem.data, tag


def inst(w):
    return ".inst.w 0x%08x" % w


def describe(row, w):
    return "%08x %s %s" % (w, row.op, row.fmt)


def one(rng, rows, i, odd=False):
    row = rng.choice(rows)
    w = word(rng, row, odd)
    if w is None:
        return None
    m = None
    if set(letters(row)) & set("oOlGH"):
        m = Mem(rng, row, w, "qd_%d" % i)
    c = MveCase([inst(w)], describe(row, w), m, "qd_%d" % i)
    if odd:
        # sp is set last, since FPSCR and VPR are loaded through it, and a
        # pc that is a base is left alone.
        c.late = [l for l in c.setup if l.startswith("ldr r13")]
        c.setup = [l for l in c.setup if not l.startswith(("ldr r13", "ldr r15"))
                   and "r15," not in l and "r13," not in l]
        c.wild = any(n == 13 for _, n in core_regs(row, w))
        if c.mem[1]:  # an exception's frame goes below sp, and stays there
            c.mem = (AT + 64, c.mem[1])
        return c
    if "%k" in row.fmt:
        # Offsets that wrap: a buffer of so many steps and a place in it.
        # A place outside it, or between two steps, is UNPREDICTABLE, and
        # --ramps asks for those: half a vector at a time, a Cortex-M55 wraps
        # by the low bits of the distance to the end (armv81m_mve.c, ramp).
        step = 1 << ((w >> 7 & 1) << 1 | w & 1)
        rs = dict(core_regs(row, w))
        size = step * rng.choice([1, 2, 3, 5, 8, 15, 16, 17, 33, 100, 5000])
        at = step * rng.randrange(size // step)
        if RAMPS:
            near = [0, 1, 2, step, step - 1, size - step, size - 1, size + 1,
                    size + step, 2 * size, rng.randrange(2 * size + 1)]
            far = [rng.getrandbits(32), 1 << 31, (1 << 32) - 1,
                   (1 << 32) - step, rng.getrandbits(8), rng.getrandbits(16)]
            size = rng.choice([size, size, size - 1, size + 1,
                               rng.randrange(1, 40), rng.choice(far)])
            at = rng.choice(near + [size - step, size, size + step] + far)
            if rs["f"] == 14:  # lr is what a loop has left
                w ^= 1 << 17
                rs = dict(core_regs(row, w))
                c.lines = [inst(w)]
                c.text = describe(row, w)
            size &= 0xFFFFFFFF
            at &= 0xFFFFFFFF
            # Nothing predicated, so that each element is seen.
            free = next(r for r in (1, 2, 3, 4) if r not in
                        (rs["f"], rs["k"]))
            c.late = ["movs r%d, #0" % free, "vmsr vpr, r%d" % free,
                      "mov lr, #256"]
        c.setup += ["ldr r%d, =%d" % (rs["f"], at),
                    "ldr r%d, =%d" % (rs["k"], size)]
        c.text += " from %d of %d by %d" % (at, size, step)
    return c


# What may stand in a VPT block: not what the architecture leaves
# unpredictable there, which `one` asks with VPR's masks set.
NOT_IN_BLOCK = {"VLD2", "VLD4", "VST2", "VST4", "VMOVGQ", "VMOVQG", "VMOVRR",
                "VMOVQQ", "VPST", "VCTP"}


def plain(rng, rows):
    while True:
        row = rng.choice(rows)
        if row.op in NOT_IN_BLOCK or set(letters(row)) & set("oOlGHk"):
            continue
        w = word(rng, row)
        if w is None:
            continue
        if row.op in ("VCMP", "VCMPF"):
            w &= ~0x0040E000  # a compare, and not another block
            if mve.decode(w) is None:
                continue
        return row, w


def block(rng, rows, i):
    """VPST, or a VPT, over one to four instructions -- or one too many."""
    mask = rng.randrange(1, 16)
    n = 4 - next(k for k in range(4) if mask >> k & 1)
    if rng.random() < 0.5:
        w = VPST | (mask >> 3) << 22 | (mask & 7) << 13
        head = "vpst"
    else:
        row = rng.choice([r for r in rows if r.op in ("VCMP", "VCMPF")])
        w = word(rng, row)
        if w is None:
            return None
        w = w & ~0x0040E000 | (mask >> 3) << 22 | (mask & 7) << 13
        head = describe(row, w)
    body = [plain(rng, rows) for _ in range(n + (rng.random() < 0.3))]
    return MveCase([inst(w)] + [inst(x) for _, x in body],
                   head + " mask %x: " % mask +
                   " ; ".join(describe(r, x) for r, x in body))


def loop(rng, rows, i):
    """A counted loop, predicated or not, of one to three instructions."""
    ltp = rng.random() < 0.7
    size = rng.randrange(4)
    rn = rng.choice([1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12])
    count = rng.choice([0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 33])
    body = []
    while len(body) < rng.randrange(1, 4):
        r, w = plain(rng, rows)
        if (r.op in ("VPNOT",) or
                any(n in (rn, 14) for _, n in core_regs(r, w))):
            continue
        body.append((r, w))
    kind = rng.choice(["wls", "dls"])
    lines = ["%s%s lr, r%d%s" % (kind, "tp.%d" % (8 << size) if ltp else "", rn,
                                 ", 2f" if kind == "wls" else "")]
    if kind == "dls" and count == 0:
        count = 1
    lines += ["1:"] + [inst(w) for _, w in body]
    if rng.random() < 0.15 and ltp:
        lines += ["lctp"]
    lines += ["%s lr, 1b" % ("letp" if ltp else "le"), "2:"]
    c = MveCase(lines, "%s over %s" % (lines[0], " ; ".join(
        describe(r, w) for r, w in body)))
    c.setup = ["mov r%d, #%d" % (rn, count)]
    return c


DOUBLES = [
    0, 1 << 63, 0x3FF << 52, 0xBFF << 52, 0x7FF << 52, 0xFFF << 52,
    0x7FF8 << 48, 0xFFF8000000012345, 0x7FF0000000000001, 0xFFF4000000000000,
    1, 0x800FFFFFFFFFFFFF, 1 << 52, 0x7FEFFFFFFFFFFFFF, 0x41DFFFFFFFC00000,
    0x41E0000000000000, 0xC1E0000000000000, 0xC1E0000000200000,
    0x41EFFFFFFFE00000, 0x41F0000000000000, 0xBFE0000000000000,
    0x3FE0000000000000, 0x3FDFFFFFFFFFFFFF, 0x4004000000000000,
    0x36A0000000000000, 0x3690000000000000, 0x380FFFFFF0000000,
    0x47EFFFFFF0000000, 0x3E70000000000000, 0x3F0FFC0000000000,
    0x40EFFC0000000000, 0x3FF0000000000001, 0x3CA0000000000000]
CONDS = ["eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge",
         "lt", "gt", "le"]


def scalar(rng, rows, i):
    """What ARMv8.1-M adds that is no vector: assembled from text."""
    r = lambda pool=range(13): "r%d" % rng.choice(list(pool))
    s, d = (lambda: "s%d" % rng.randrange(32)), (lambda: "d%d" % rng.randrange(16))
    fp = rng.choice(["f16", "f32", "f64"])
    v = d if fp == "f64" else s
    mem = None
    k = rng.choice([0, 1, 1, 2, 3, 4, 4, 4, 4, 4, 5, 5, 6, 7, 8, 9, 10, 11])
    if k == 0:
        a, b, c = r(), r(), r()
        n, m = rng.choice([(b, c), (b, "zr"), ("zr", c), (b, b)])
        t = "%s %s, %s, %s, %s" % (rng.choice(["csel", "csinc", "csinv", "csneg"]),
                                   a, n, m, rng.choice(CONDS))
    elif k == 1:
        lo = rng.randrange(0, 12, 2)
        hi = rng.choice([x for x in (1, 3, 5, 7, 9, 11) if x != lo])
        c = rng.choice([x for x in range(13) if x not in (lo, hi)])
        n = rng.randrange(1, 33)
        t = rng.choice(["asrl r%d, r%d, #%d" % (lo, hi, n),
                        "lsll r%d, r%d, #%d" % (lo, hi, n),
                        "lsrl r%d, r%d, #%d" % (lo, hi, n),
                        "sqshll r%d, r%d, #%d" % (lo, hi, n),
                        "uqshll r%d, r%d, #%d" % (lo, hi, n),
                        "srshrl r%d, r%d, #%d" % (lo, hi, n),
                        "urshrl r%d, r%d, #%d" % (lo, hi, n),
                        "asrl r%d, r%d, r%d" % (lo, hi, c),
                        "lsll r%d, r%d, r%d" % (lo, hi, c),
                        "sqrshrl r%d, r%d, #%d, r%d" % (lo, hi,
                                                        rng.choice([48, 64]), c),
                        "uqrshll r%d, r%d, #%d, r%d" % (lo, hi,
                                                        rng.choice([48, 64]), c)])
    elif k == 2:
        a, b = rng.sample(range(13), 2)
        t = rng.choice(["%s r%d, #%d" % (o, a, rng.randrange(1, 33))
                        for o in ("sqshl", "uqshl", "srshr", "urshr")] +
                       ["sqrshr r%d, r%d" % (a, b), "uqrshl r%d, r%d" % (a, b)])
    elif k == 3:
        regs = [x for x in range(13) if rng.random() < 0.3] or [3]
        t = "clrm {%s%s}" % (", ".join("r%d" % x for x in regs),
                             ", apsr" if rng.random() < 0.4 else "")
    elif k == 4:
        t = "%s.%s %s, %s, %s" % (rng.choice(
            ["vadd", "vsub", "vmul", "vdiv", "vnmul", "vmla", "vmls", "vnmla",
             "vnmls", "vfma", "vfms", "vfnma", "vfnms", "vmaxnm", "vminnm",
             "vseleq", "vselvs", "vselge", "vselgt"]), fp, v(), v(), v())
    elif k == 5:
        t = "%s.%s %s, %s" % (rng.choice(
            ["vsqrt", "vabs", "vneg", "vcmp", "vcmpe", "vrinta", "vrintn",
             "vrintp", "vrintm", "vrintr", "vrintz", "vrintx"]), fp, v(), v())
    elif k == 6:
        t = rng.choice(["vcmp.%s %s, #0" % (fp, v()), "vcmpe.%s %s, #0" % (fp, v()),
                        "vmov.%s %s, #%s" % (fp, v(), rng.choice(
                            ["1.0", "-0.125", "31.0", "0.5", "-2.5"])),
                        "vins.f16 %s, %s" % (s(), s()),
                        "vmovx.f16 %s, %s" % (s(), s()),
                        "vmov.%s %s, %s" % (fp, v(), v())
                        if fp != "f16" else "vmov.f16 %s, %s" % (r(), s()),
                        "vmov.f16 %s, %s" % (s(), r())])
    elif k == 7:
        it = rng.choice(["s32", "u32"])
        o = rng.choice(["vcvt", "vcvtr", "vcvta", "vcvtn", "vcvtp", "vcvtm"])
        t = rng.choice(["vcvt.%s.%s %s, %s" % (fp, it, v(), s()),
                        "%s.%s.%s %s, %s" % (o, it, fp, s(), v())])
    elif k == 8:
        it = rng.choice(["s16", "u16", "s32", "u32"])
        x, n = v(), rng.randrange(1, 17 if "16" in it else 33)
        t = "vcvt.%s %s, %s, #%d" % (".".join(rng.sample([it, fp], 2)), x, x, n)
        if fp == "f16" and "16" in it:  # which binutils does not assemble
            n, x = 16 - n, int(x[1:])
            to = t.startswith("vcvt." + it)
            c = MveCase([inst(0xEEBA0940 | (x & 1) << 22 | to << 18 |
                              (it == "u16") << 16 | x >> 1 << 12 |
                              (n & 1) << 5 | n >> 1)], t)
            return c
    elif k == 9:
        t = rng.choice(["vcvt.f64.f32 %s, %s" % (d(), s()),
                        "vcvt.f32.f64 %s, %s" % (s(), d())] +
                       ["vcvt%s.%s" % (h, x) for h in "bt" for x in (
                           "f32.f16 %s, %s" % (s(), s()),
                           "f16.f32 %s, %s" % (s(), s()),
                           "f64.f16 %s, %s" % (d(), s()),
                           "f16.f64 %s, %s" % (s(), d()))])
    elif k == 10:
        x = rng.choice(["fpscr", "fpscr_nzcvqc", "vpr", "p0"])
        t = rng.choice(["vmrs %s, %s" % (r(), x), "vmsr %s, %s" % (x, r()),
                        "vmrs APSR_nzcv, fpscr", "vmrs %s, mvfr1" % r()])
    else:
        x = rng.choice(["fpscr", "fpscr_nzcvqc", "vpr", "p0"])
        b = rng.randrange(13)
        o = 4 * rng.randrange(-30, 31)
        w = rng.choice(["[r%d, #%d]", "[r%d, #%d]!", "[r%d], #%d"]) % (b, o)
        t = rng.choice(["vldr %s, %s" % (x, w), "vstr %s, %s" % (x, w),
                        "vldr.16 %s, [r%d, #%d]" % (s(), b, o // 2),
                        "vstr.16 %s, [r%d, #%d]" % (s(), b, o // 2)])
        mem = b
    c = MveCase([t], t)
    if mem is not None:
        c.setup = ["ldr r%d, =diff_mem+%d" % (mem, AT)]
        c.mem = (AT - 144, AT + 144)
    elif fp == "f64" and 4 <= k <= 9:
        # The corners of a double, which no pair of a single's is.
        c.tag = "qd_%d" % i
        c.setup = ["ldr r0, =%s" % c.tag]
        for n in set(re.findall(r"\bd(\d+)", t)):
            if rng.random() < 0.6 or not c.data:
                x = rng.choice(DOUBLES)
                c.setup.append("vldr d%s, [r0, #%d]" % (n, 4 * len(c.data)))
                c.data += [x & 0xFFFFFFFF, x >> 32]
        # The pool is not at one address in the two images.
        c.setup.append("mov.w r0, #0")
    if rng.random() < 0.15 and not t.startswith(("cs", "vsel", "vmaxnm", "vminnm",
                                                 "vrint", "vcvta", "vcvtn",
                                                 "vcvtp", "vcvtm", "vins", "vmovx")) \
            and k not in (0, 1, 2, 10, 11) and "f16" not in t:
        cc = rng.choice(CONDS)
        m, _, rest = t.partition(" ")
        o, dot, ty = m.partition(".")
        c.lines = ["it %s" % cc, "%s%s%s%s %s" % (o, cc, dot, ty, rest)]
        c.text = "; ".join(c.lines)
    return c


def emit(cases, seed, out):
    s = ["/* Generated by tests/armv7m-diff/mvegen.py -- do not edit. */",
         "    .syntax unified", "    .thumb", "    .arch_extension mve.fp",
         "    .arch_extension fp.dp",
         "    .text"]
    for i, c in enumerate(cases):
        s += ["", "@ case %d: %s" % (i, c.text), "    .align 2",
              "    .thumb_func", "    .type case_%d, %%function" % i,
              "case_%d:" % i,
              "    push {r4-r11, lr}",
              "    ldrd r1, r2, [r0, #184]",
              "    push {r0-r2}",  # sp: the state, FPSCR, VPR
              "    ldr r1, =diff_sp",
              "    str sp, [r1]",
              "    add r1, r0, #56",
              "    vldm r1, {s0-s31}",
              "    ldr lr, [r0, #192]",
              "    ldr r1, [r0, #52]",
              "    msr APSR_nzcvqg, r1",
              "    ldm r0, {r0-r12}"]
        s += ["    " + l for l in c.setup]
        s += ["    vldr fpscr, [sp, #4]",
              "    vldr vpr, [sp, #8]"]
        s += ["    " + l.replace("r13", "sp") for l in c.late]
        s += ["probe_%d:" % i]
        s += [l if l.endswith(":") else "    " + l for l in c.lines]
        s += ["probe_end_%d:" % i]
        if c.wild:  # sp may be anything, and is reported in lr's place
            s += ["    mov lr, r12",
                  "    mov r12, sp",
                  "    ldr sp, =diff_sp",
                  "    ldr sp, [sp]",
                  "    push {r0}",
                  "    ldr r0, [sp, #4]",
                  "    str r12, [r0, #192]",
                  "    str lr, [r0, #48]",
                  "    add r12, r0, #4",
                  "    stm r12, {r1-r11}",
                  "    mov r12, r0",
                  "    pop {r0}",
                  "    str r0, [r12]"]
        else:
            s += ["    push {r12}",
                  "    ldr r12, [sp, #4]",
                  "    stm r12, {r0-r11}",
                  "    pop {r0}",
                  "    str r0, [r12, #48]",
                  "    str lr, [r12, #192]"]
        s += ["    mrs r0, APSR",
              "    str r0, [r12, #52]",
              "    vstr fpscr, [r12, #184]",
              "    vmrs r0, vpr",
              "    str r0, [r12, #188]",
              "    add r1, r12, #56",
              "    vstm r1, {s0-s31}",
              "    add sp, #12",
              "    pop {r4-r11, pc}",
              "    .ltorg"]
    s += ["", "    .lcomm diff_sp, 4", "    .section .rodata", "    .align 2"]
    for i, c in enumerate(cases):
        if getattr(c, "tag", None):
            s.append("%s: .word %s" % (c.tag, ", ".join(str(x) for x in c.data)))
    s += ["    .global diff_cases", "diff_cases:"]
    s += ["    .word case_%d" % i for i in range(len(cases))]
    s += ["    .global diff_meta", "diff_meta:"]
    s += ["    .word 0x%x, %d, %d, %d, probe_%d, probe_end_%d"
          % (c.addr, c.mem[0], c.mem[1], 1 | 2 | 4, i, i)
          for i, c in enumerate(cases)]
    s += ["    .global diff_ncases", "diff_ncases: .word %d" % len(cases),
          "    .global diff_seed", "diff_seed: .word 0x%08x" % (seed & 0xFFFFFFFF)]
    with open(os.path.join(out, "cases.S"), "w") as f:
        f.write("\n".join(s) + "\n")
    with open(os.path.join(out, "cases.txt"), "w") as f:
        for i, c in enumerate(cases):
            f.write("%d\t%s\n" % (i, c.text))


def secure(w):
    """VSCCLRM, VLSTM and VLLDM, and FPCXT: what a Secure core alone has.
    An STM32N6 out of reset is one."""
    return (w & 0xFFBF0E00 == 0xEC9F0A00 or w & 0xFFC00F00 == 0xEC000A00 or
            w & 0xFFEE0F10 == 0xEEEE0A10 or
            (w & 0xFE401F80 == 0xEC400F80 and w >> 13 & 7 >= 6))


def wild(w, text):
    c = MveCase([inst(w)], text)
    c.setup = ["ldr r1, =diff_mem+%d" % AT]
    c.late = ["ldr r13, =diff_mem+%d" % (AT + 64)]  # not on the stack
    c.mem = (AT + 64, AT + 1024)
    c.wild = True
    return c


def near(rng):
    """Every row, with each of the bits that make it that row turned over."""
    out = []
    for row in mve.TABLE:
        w = word(rng, row)
        for b in range(32):
            x = w ^ 1 << b
            if (row.mask | row.should) >> b & 1 and x >> 26 & 0x3B == 0x3B and \
                    not secure(x) and mve.decode(x) is None:
                out.append(wild(x, "%08x near %s" % (x, row.op)))
    return out


def anything(rng):
    """A word of the coprocessors' space, or as good as one: what is not an
    instruction there is asked too. Not what a Secure core alone has."""
    while True:
        w = (rng.choice([0xEC, 0xED, 0xEE, 0xEE, 0xEF, 0xEF, 0xFC, 0xFD, 0xFE,
                         0xFE, 0xFF, 0xFF]) << 24 | rng.getrandbits(24))
        if rng.random() < 0.9:
            w = w & ~0xF00 | rng.choice([8, 9, 10, 11, 14, 14, 15, 15]) << 8
        if rng.random() < 0.7 and w >> 24 & 3 >= 2:
            w &= ~0x1001  # the top bits of Qd and of a size
        if secure(w) or w & 0xFE1F0000 == 0xEC1F0000:  # or a literal
            continue
        return wild(w, "%08x" % w)


def given(line):
    """A word from a file, and the register that points at the memory."""
    word, _, reg = line.strip().partition(":r")
    c = MveCase([inst(int(word, 16))], word)
    if reg:
        c.setup = ["ldr r%s, =diff_mem+%d" % (reg, AT)]
        c.mem = (AT, AT + 256)
    # A loop's start is asked after lr, and anything else may move sp.
    c.wild = word[0] != "f"
    return c


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seed", type=lambda x: int(x, 0), default=1)
    ap.add_argument("--count", type=int, default=2000)
    ap.add_argument("--ops", default="", help="these operations alone")
    ap.add_argument("--kinds", default="one,one,one,block,loop",
                    help="drawn from evenly: one, block, loop, scalar, any")
    ap.add_argument("--odd", action="store_true",
                    help="sp or pc in a general register's field")
    ap.add_argument("--faults", type=float, default=FAULTS)
    ap.add_argument("--should", action="store_true",
                    help="only what has should-be bits, those at random")
    ap.add_argument("--ramps", action="store_true",
                    help="VIWDUP and VDWDUP alone, from any offset in a "
                         "buffer of any size")
    ap.add_argument("--enc-file", help="these words, one a line, alone")
    ap.add_argument("--skip", type=int, default=0)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    globals()["FAULTS"] = 0 if a.odd else a.faults
    globals()["SHOULD"] = a.should
    rng = random.Random(a.seed)
    ops = set(a.ops.split(",")) - {""}
    rows = [r for r in mve.TABLE if not ops or r.op in ops]
    if a.ramps:
        globals()["RAMPS"] = True
        rows = [r for r in mve.TABLE if "%k" in r.fmt]
    if not rows:
        sys.exit("no such operation: %s" % a.ops)
    kinds = a.kinds.split(",")
    cases = []
    if a.kinds == "near":
        cases = near(rng)
        a.count = 0
    if a.enc_file:
        with open(a.enc_file) as f:
            cases = [given(l) for l in f]
        a.count = 0
    while len(cases) < a.count:
        k = "one" if a.odd or a.ramps or ops else kinds[len(cases) % len(kinds)]
        i = len(cases)
        c = (one(rng, rows, i, a.odd) if k == "one" else
             block(rng, rows, i) if k == "block" else
             scalar(rng, rows, i) if k == "scalar" else
             anything(rng) if k == "any" else loop(rng, rows, i))
        if c is not None:
            cases.append(c)
    emit(cases[a.skip:], a.seed, a.out)


if __name__ == "__main__":
    main()
