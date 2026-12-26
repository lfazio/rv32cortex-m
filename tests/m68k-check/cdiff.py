#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
cdiff.py - random C programs, on this machine and on the emulated 68000.

    cdiff.py EMU-HOST --cc m68k-linux-gnu-gcc [--rounds N] [--seed S]
             [--cpu 68000|68020|68030|68040]

The 68000 frontend has no reference model here, and tests its author wrote
from its author's reading of the manual share that reading. A compiler does
not: GCC's idea of what a 68000 does was written by other people and is
right, or nothing it built would run. So each round is a C program of
random functions -- integer arithmetic in every width up to 64 bits,
conversions, comparisons, shifts, loops over arrays, switches, structures,
calls -- compiled for this machine and for the 68000 at one optimisation
level a round, and both must print the same line for every function.

What it cannot see: an instruction GCC does not emit (BCD, CHK, TAS, MOVEP,
the privileged ones) and a condition code nothing it emits looks at (X
after a shift, V after a multiply). A difference names the function; --keep
leaves its source and both binaries.

GCC 16 gets one thing wrong for a 68000, -mstrict-align or not: a part of
an object in memory is read by a wider access at an odd address, so that
`(uint32_t)byte & 31` is a long word three bytes before the byte. BYTE()
puts every byte read into a register first, which leaves about one program
in twenty; that one ends in an address error whose instruction has the odd
address written in it, which is how it is told from a wrong address of the
emulator's (compilers_own), and what came before is still compared.

For a 68020 and a 68030 GCC has their own instructions -- the long multiplies
and divides, the bit fields, EXTB, the scaled and the memory-indirect indexes,
an access at any address -- and one function in three computes in doubles, on
the 68881 with its precision set to theirs. A double is made from integers
and looked at as one, or by a comparison, and kept where neither machine
meets a subnormal: the coprocessor's range is wider, and would round twice.

Both sides are built -fwrapv, and the generator avoids the rest of what C
leaves open: a shift is masked to its width, a divisor is tested, one
statement has one side effect, and nothing looks at the order of the bytes
in memory.
"""

import argparse
import concurrent.futures as cf
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
GUEST = os.path.join(HERE, "..", "guest", "m68k")

INTS = {"uint8_t": 8, "int8_t": 8, "uint16_t": 16, "int16_t": 16,
        "uint32_t": 32, "int32_t": 32, "uint64_t": 64, "int64_t": 64}
LEVELS = ["-O2", "-O1", "-Os", "-O0", "-O3", "-O2 -fomit-frame-pointer",
          "-O2 -funroll-loops", "-O1 -fno-tree-ter"]

PRELUDE = r"""
#include <stdint.h>
static const uint32_t k_in[] = {
    0u, 1u, 2u, 0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, 0x8000u, 0x7FFFu,
    0xFFFFu, 0x10000u, 0x80u, 0x7Fu, 0xFFu, 0x100u, 0xFFFF8000u, 0xFFFFFF80u,
    0x12345678u, 0xDEADBEEFu, 10u, 31u, 32u, 33u, 0x00FF00FFu, 0xAAAAAAAAu,
};
#define N_IN (sizeof(k_in) / sizeof(k_in[0]))
#ifdef __m68k__
#define IN_REG "+d"
#else
#define IN_REG "+q"
#endif
#define BYTE(x) ({ __typeof__(x) t_ = (x); __asm__("" : IN_REG(t_)); t_; })
#ifdef REALS
/* Within what a double and the 68881's extended range both round alike. */
static double tame(double x)
{
    const double m = x < 0.0 ? -x : x;
    return x == 0.0 || (m > 1e-9 && m < 1e18) ? x : 1.0;
}
static int32_t whole(double x) { return x > -2e9 && x < 2e9 ? (int32_t)x : 7; }
static __attribute__((noinline)) double blend(double a, float b, int n)
{
    for (; n != 0; n--) {
        a = a * 0.5 + b;
    }
    return a;
}
double g64f[8];
float g32f[8];
#endif
struct small { int16_t a; uint8_t b; int32_t c; };
struct big { uint32_t w[14]; uint16_t h[3]; int8_t b[5]; };
uint8_t g8[16];
int16_t g16[16];
uint32_t g32[16];
int64_t g64[8];
struct small gs[4];
struct big gb[2];
static uint32_t mix(uint32_t h, uint32_t v)
{
    h = (h ^ v) * 0x01000193u;
    return h ^ (h >> 15);
}
static void fill(uint32_t s)
{
    for (int i = 0; i < 16; i++) {
        s = s * 1103515245u + 12345u;
        g8[i] = (uint8_t)(s >> 13);
        g16[i] = (int16_t)(s >> 7);
        g32[i] = s ^ (s << 9);
        g64[i & 7] = (int64_t)(((uint64_t)s << 32) ^ (s * 7u));
        gs[i & 3].a = (int16_t)(s >> 3);
        gs[i & 3].b = (uint8_t)(s >> 19);
        gs[i & 3].c = (int32_t)(s ^ 0x5A5A5A5Au);
        gb[i & 1].w[i % 14] = s;
        gb[i & 1].h[i % 3] = (uint16_t)(s >> 5);
        gb[i & 1].b[i % 5] = (int8_t)(s >> 11);
#ifdef REALS
        g64f[i & 7] = (int32_t)s / 1024.0;
        g32f[i & 7] = (int16_t)(s >> 9) * 0.0625f;
#endif
    }
}
static uint32_t sum(uint32_t h)
{
    for (int i = 0; i < 16; i++) {
        h = mix(h, g8[i]);
        h = mix(h, (uint16_t)g16[i]);
        h = mix(h, g32[i]);
        h = mix(h, (uint32_t)(g64[i & 7] >> 32) ^ (uint32_t)g64[i & 7]);
        h = mix(h, (uint32_t)gs[i & 3].a + gs[i & 3].b + (uint32_t)gs[i & 3].c);
        h = mix(h, gb[i & 1].w[i % 14] + gb[i & 1].h[i % 3] +
                       (uint32_t)gb[i & 1].b[i % 5]);
#ifdef REALS
        union { double d; uint64_t u; } d = {g64f[i & 7]};
        union { float f; uint32_t u; } f = {g32f[i & 7]};
        h = mix(h, (uint32_t)(d.u >> 32) ^ (uint32_t)d.u);
        h = mix(h, f.u);
#endif
    }
    return h;
}
"""

NATIVE = r"""
#include <stdint.h>
#include <stdio.h>
static void line(int n, uint32_t v) { printf("f%d %08x\n", n, (unsigned)v); }
"""
GUEST_IO = r"""
#include "m68k_guest.h"
static void line(int n, uint32_t v)
{
    char d[12];
    int i = 0;
    putch('f');
    do { d[i++] = (char)('0' + n % 10); n /= 10; } while (n != 0);
    while (i != 0) putch(d[--i]);
    putch(' ');
    puthex(v);
    putch('\n');
}
"""


class Gen:
    """One function's body."""

    def __init__(self, rnd, index, reals=False):
        self.r = rnd
        self.reals = reals
        self.index = index
        self.vars = []   # (name, type)
        self.fixed = set()  # loop counters: read, never written
        self.depth = 0

    def pick(self, *xs):
        return self.r.choice(xs)

    def int_type(self):
        return self.r.choice(list(INTS))

    def const(self, t):
        w = INTS[t]
        r = self.r
        k = r.randrange(6)
        if k == 0:
            v = r.choice([0, 1, 2, 3, 7, 8, 10, 15, 16, 31, 100])
        elif k == 1:
            v = (1 << r.randrange(w))
        elif k == 2:
            v = (1 << r.randrange(1, w + 1)) - 1
        elif k == 3:
            v = (1 << w) - r.randrange(1, 130)
        else:
            v = r.getrandbits(w)
        v &= (1 << w) - 1
        return "((%s)0x%x%s)" % (t, v, "ull" if w == 64 else "u")

    def real(self, d):
        """A double, exact or rounded once at each step."""
        r = self.r
        k = r.randrange(9) if d > 0 else r.randrange(2)
        if k == 0:
            return "((double)(%s)%s)" % (
                # not by way of a float, which GCC keeps in a register unrounded
                self.pick("int32_t", "uint32_t", "int16_t", "int8_t", "uint8_t"),
                self.expr(1))
        if k == 1:
            return self.pick("g64f[%s & 7]", "(double)g32f[%s & 7]") % self.index_expr()
        a, b = self.real(d - 1), self.real(d - 1)
        if k < 6:
            return "(%s %s %s)" % (a, self.pick("+", "-", "*"), b)
        if k == 6:
            return "(%s / (%s * %s + 1.0))" % (a, b, b)
        if k == 7:
            return self.pick("__builtin_fabs(%s)", "__builtin_sqrt(__builtin_fabs(%s))",
                             "(-%s)", "blend(%s, (float)3.25, 5)") % a
        return "(%s ? %s : %s)" % (self.real_cond(d - 1), a, b)

    def real_cond(self, d):
        return "(%s %s %s)" % (self.real(d), self.pick("<", "<=", ">", ">=", "==", "!="),
                               self.real(d))

    def leaf(self):
        r = self.r
        k = r.randrange(12)
        if self.reals and r.random() < 0.15:
            return self.pick("(uint32_t)whole(%s)" % self.real(1), self.real_cond(1))
        if k < 6 and self.vars:
            return self.read_var()
        if k < 8:
            return self.const(self.int_type())
        i = self.index_expr()
        return r.choice(["BYTE(g8[%s & 15])", "g16[%s & 15]", "g32[%s & 15]",
                         "g64[%s & 7]", "gs[%s & 3].a", "BYTE(gs[%s & 3].b)",
                         "gs[%s & 3].c", "gb[%s & 1].w[3]", "gb[%s & 1].h[1]",
                         "BYTE(gb[%s & 1].b[2])"]) % i

    def read_var(self):
        name, t = self.r.choice(self.vars)
        return "BYTE(%s)" % name if INTS[t] == 8 else name

    def index_expr(self):
        if self.vars and self.r.random() < 0.7:
            return "(uint32_t)%s" % self.read_var()
        return str(self.r.randrange(16)) + "u"

    def expr(self, d):
        r = self.r
        if d <= 0 or r.random() < 0.15:
            return self.leaf()
        k = r.randrange(20)
        a = self.expr(d - 1)
        if k < 9:
            return "(%s %s %s)" % (a, self.pick("+", "-", "+", "-", "*", "&", "|", "^"),
                                   self.expr(d - 1))
        t = self.int_type()
        w = max(32, INTS[t])
        if k < 12:
            n = (str(r.randrange(w)) if r.random() < 0.6
                 else "((uint32_t)%s & %du)" % (self.leaf(), w - 1))
            return "((%s)%s %s %s)" % (t, a, self.pick("<<", ">>"), n)
        if k == 12:
            b = self.leaf()
            zero = "(%s)%s == 0" % (t, b)
            if t.startswith("int"):
                zero += " || (%s)%s == -1" % (t, b)
            return "((%s) ? (%s)%s : (%s)((%s)%s %s (%s)%s))" % (
                zero, t, a, t, t, a, self.pick("/", "%"), t, b)
        if k == 13:
            return "(%s%s)" % (self.pick("-", "~", "!"), a)
        if k == 14:
            return "((%s)%s)" % (t, a)
        if k == 15:
            return "(%s ? %s : %s)" % (self.cond(d - 1), a, self.expr(d - 1))
        if k == 16:
            return self.cond(d - 1)
        if k == 17:
            u = self.pick("uint8_t", "uint16_t", "uint32_t")
            n = INTS[u]
            s = r.randrange(1, n)
            return "(%s)(((%s)%s << %d) | ((%s)%s >> %d))" % (u, u, a, s, u, a, n - s)
        # what a 68000 multiplies and divides in one instruction
        if k == 18:
            s = self.pick("uint16_t", "int16_t")
            w = "uint32_t" if s[0] == "u" else "int32_t"
            return "((%s)(%s)%s * (%s)%s)" % (w, s, a, s, self.leaf())
        return "((uint32_t)%s / ((uint16_t)%s | 1u))" % (a, self.leaf())

    def cond(self, d):
        t = self.int_type()
        k = self.r.randrange(8)
        if k == 0:
            return "(%s && %s)" % (self.expr(d - 1), self.expr(d - 1))
        if k == 1:
            return "(%s || %s)" % (self.expr(d - 1), self.expr(d - 1))
        return "((%s)%s %s (%s)%s)" % (t, self.expr(d - 1),
                                       self.pick("<", "<=", ">", ">=", "==", "!="),
                                       t, self.expr(d - 1))

    def lvalue(self):
        free = [n for n, _ in self.vars if n not in self.fixed]
        if free and self.r.random() < 0.75:
            return self.r.choice(free)
        i = self.index_expr()
        return self.r.choice(["g8[%s & 15]", "g16[%s & 15]", "g32[%s & 15]",
                              "g64[%s & 7]", "gs[%s & 3].a", "gs[%s & 3].c",
                              "gb[%s & 1].w[5]", "gb[%s & 1].b[1]"]) % i

    def stmt(self, ind):
        r = self.r
        p = "    " * ind
        k = r.randrange(16)
        if self.reals and r.random() < 0.3:
            return p + self.pick("g64f[%s & 7] = tame(%s);\n",
                                 "g32f[%s & 7] = (float)tame(%s);\n") % (
                                     self.index_expr(), self.real(3))
        if k < 6 or self.depth > 2:
            return p + "%s %s %s;\n" % (
                self.lvalue(), self.pick("=", "=", "+=", "-=", "^=", "|=", "&="),
                self.expr(3))
        if k == 6:
            return p + "%s%s;\n" % (self.lvalue(), self.pick("++", "--"))
        if k == 7:
            i, j = r.randrange(4), r.randrange(4)
            return p + self.pick("gs[%d] = gs[%d];\n" % (i, j),
                                 "gb[%d] = gb[%d];\n" % (i & 1, j & 1))
        self.depth += 1
        try:
            if k < 11:
                s = p + "if (%s) {\n" % self.cond(2) + self.block(ind + 1) + p + "}"
                if r.random() < 0.5:
                    s += " else {\n" + self.block(ind + 1) + p + "}"
                return s + "\n"
            if k == 11:
                s = p + "switch ((uint32_t)%s & 7u) {\n" % self.leaf()
                for c in range(r.randrange(3, 8)):
                    s += p + "case %d:\n" % c + self.block(ind + 1, 1)
                    if r.random() < 0.8:
                        s += p + "    break;\n"
                    else:
                        s += p + "    /* fall through */\n"
                return s + p + "default:\n" + self.block(ind + 1, 1) + p + "    break;\n" + p + "}\n"
            if k == 12:
                # a string or memory loop: (An)+ and DBcc
                t, a = self.pick(("uint8_t", "g8"), ("int16_t", "g16"), ("uint32_t", "g32"))
                acc = self.lvalue()
                op = self.pick("+=", "^=", "-=")
                return (p + "{\n" + p + "    const %s *q = %s;\n" % (t, a) +
                        p + "    for (int n = %d; n != 0; n--) {\n" % r.randrange(1, 17) +
                        p + "        %s %s *q++;\n" % (acc, op) + p + "    }\n" + p + "}\n")
            v = "i%d" % self.fresh
            self.fresh += 1
            t = self.pick("int32_t", "uint8_t", "uint16_t", "int16_t")
            self.vars.append((v, t))
            self.fixed.add(v)
            s = p + "for (%s %s = 0; %s < %d; %s++) {\n" % (
                t, v, v, r.randrange(1, 9), v)
            s += self.block(ind + 1) + p + "}\n"
            self.vars = [x for x in self.vars if x[0] != v]
            return s
        finally:
            self.depth -= 1

    def block(self, ind, n=None):
        return "".join(self.stmt(ind) for _ in range(n or self.r.randrange(1, 4)))

    def function(self):
        self.fresh = 0
        self.vars = [("a", "uint32_t"), ("b", "int32_t"), ("c", "int16_t"),
                     ("d", "uint8_t"), ("e", "int64_t")]
        s = ("static __attribute__((noinline)) uint32_t f%d(uint32_t a, int32_t b, "
             "int16_t c, uint8_t d, int64_t e)\n{\n" % self.index)
        for i in range(self.r.randrange(1, 5)):
            t = self.int_type()
            s += "    %s v%d = (%s)%s;\n" % (t, i, t, self.expr(2))
            self.vars.append(("v%d" % i, t))
        s += self.block(1, self.r.randrange(2, 7))
        s += "    return mix(mix((uint32_t)a ^ (uint32_t)b, (uint32_t)c + d), "
        s += "(uint32_t)e ^ (uint32_t)((uint64_t)e >> 32)" + "".join(
            " ^ (uint32_t)v%d" % i for i in range(sum(1 for n, _ in self.vars
                                                      if n.startswith("v"))))
        return s + ");\n}\n"


def program(seed, functions, reals=False):
    rnd = random.Random(seed)
    s = ("#define REALS\n" if reals else "") + PRELUDE
    for i in range(functions):
        s += Gen(rnd, i, reals and i % 3 == 0).function()
    s += ("typedef uint32_t fn_t(uint32_t, int32_t, int16_t, uint8_t, int64_t);\n"
          "static fn_t *const k_fn[] = {%s};\n" %
          ", ".join("f%d" % i for i in range(functions)))
    s += ("int main(void)\n{\n"
          "#ifdef __HAVE_68881__\n" # rounded to a double's precision
          "    __asm__ volatile(\"fmove.l %%0,%%%%fpcr\" : : \"d\"(0x80));\n"
          "#endif\n"
          "    for (int n = 0; n < %d; n++) {\n"
          "        uint32_t h = 0x811C9DC5u;\n"
          "        for (unsigned i = 0; i < N_IN; i++) {\n"
          "            const uint32_t p = k_in[i], q = k_in[(i * 7u + (unsigned)n) %% N_IN];\n"
          "            fill(p ^ (uint32_t)n);\n"
          "            h = mix(h, k_fn[n](p, (int32_t)q, (int16_t)(p ^ q), (uint8_t)(q + i),\n"
          "                               (int64_t)(((uint64_t)q << 32) | p)));\n"
          "            h = sum(h);\n        }\n        line(n, h);\n    }\n"
          "    return 0;\n}\n" % functions)
    return s


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, errors="replace", **kw)


def compilers_own(a, elf, out):
    """Whether the guest ended at an address error GCC wrote into it: an
    instruction of words or long words with that odd absolute address, or an
    odd displacement from a register. The frame's pc is as far as the 68000
    had fetched: inside the instruction, at its end, or a word past it."""
    m = re.search(r"UNEXPECTED TRAP vector 03 at (\w+) sr \w+ pc (\w+)", out)
    if not m:
        return False
    refused, pc = int(m[1], 16), int(m[2], 16)
    dis = run([a.cc.replace("gcc", "objdump"), "-d", "-w",
               "--stop-address=0x%x" % (pc + 2), elf])
    for line in dis.stdout.splitlines()[-8:]:
        part = line.split("\t", 2)
        if len(part) < 3 or not re.match(r" *[0-9a-f]+:$", part[0]):
            continue
        start, text = int(part[0].strip(" :"), 16), part[2]
        if not start + 2 <= pc <= start + 2 * len(part[1].split()) + 2:
            continue
        if re.match(r"\w*b\w? ", text) and not text.startswith("sub"):
            continue
        at = [int(x, 16) for x in re.findall(r"\b([0-9a-f]{5,}) <", text)]
        off = [int(x) for x in re.findall(r"@\((-?\d+)\)", text)]
        off += [int(x, 16) for x in re.findall(r"@\((-?[0-9a-f]+),", text)]
        # a long word's low half may be what was refused
        if any(x % 2 for x in off) or any(refused in (x, x + 2) for x in at):
            return True
    return False


def one(a, seed):
    """One round. (functions compared, the retired count, whether GCC's own
    odd access ended it, what differed)."""
    level = LEVELS[seed % len(LEVELS)]
    later = a.cpu != "68000"
    text = program(seed, a.functions, later)
    d = tempfile.mkdtemp(prefix="cdiff-")
    keep = False
    try:
        for name, io in (("native.c", NATIVE), ("guest.c", GUEST_IO)):
            with open(os.path.join(d, name), "w") as f:
                f.write(io + text)
        quiet = ["-w", "-fwrapv", "-fno-strict-aliasing", "-fno-math-errno"]
        n = run([a.native_cc, "-O1", *quiet, "-o", d + "/native", d + "/native.c"])
        g = run([a.cc, "-m" + a.cpu, *([] if later else ["-mstrict-align"]),
                 *level.split(), *quiet, "-ffreestanding",
                 "-fno-pie", "-no-pie", "-nostdlib", "-fno-common",
                 "-fno-tree-loop-distribute-patterns",
                 "-Wa,--register-prefix-optional", "-Wl,--build-id=none",
                 "-I", GUEST, "-T", GUEST + "/guest.ld",
                 *(GUEST + "/" + f for f in ("start.S", "rt.S", "rt.c")),
                 d + "/guest.c", "-o", d + "/guest.elf"])
        for r in (n, g):
            if r.returncode != 0:
                keep = True
                return 0, 0, False, "seed %d: does not build (%s)\n%s" % (seed, d, r.stderr[:2000])
        n = run([d + "/native"], timeout=60)
        g = run([a.emu, "--frontend", "m" + a.cpu if later else "m68k", *a.emu_args.split(), "--max-insn",
                 "400000000", d + "/guest.elf"], timeout=300)
        want = [l for l in n.stdout.splitlines() if l.startswith("f")]
        got = [l for l in g.stdout.splitlines() if l.startswith("f")]
        result = [l for l in g.stdout.splitlines() if l.startswith("emu-result")]
        if len(want) != a.functions:
            keep = True
            return 0, 0, False, "seed %d: the native run printed %d lines (%s)" % (
                seed, len(want), d)
        retired = int(result[0].split("retired=")[1]) if result else 0
        if got == want and result and "exited=1 capped=0" in result[0]:
            return len(want), retired, False, None
        if got == want[:len(got)] and compilers_own(a, d + "/guest.elf", g.stdout):
            return len(got), retired, True, None
        keep = True
        bad = [w + " here, " + x for w, x in zip(want, got) if w != x][:5]
        return len(want), retired, False, "seed %d, %s: %d of %d lines; %s\n    %s\n    in %s" % (
            seed, level, len(got), len(want), "; ".join(bad) or "a line missing",
            " ".join(l for l in g.stdout.splitlines()
                     if "TRAP" in l or "stopped" in l or "emu-result" in l), d)
    finally:
        if not (keep and a.keep):
            shutil.rmtree(d, ignore_errors=True)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("emu")
    p.add_argument("--cc", default="m68k-linux-gnu-gcc")
    p.add_argument("--native-cc", default="cc")
    p.add_argument("--cpu", default="68000", choices=["68000", "68020", "68030", "68040"])
    p.add_argument("--rounds", type=int, default=8)
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--functions", type=int, default=64)
    p.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2))
    p.add_argument("--emu-args", default="", help="passed to the runner, e.g. --jit")
    p.add_argument("--keep", action="store_true", help="leave a difference's files")
    a = p.parse_args()

    fns = insns = own = bad = 0
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        for n, r, odd, why in ex.map(lambda s: one(a, s), range(a.seed, a.seed + a.rounds)):
            fns += n
            insns += r
            own += odd
            if why is not None:
                bad += 1
                print("DIFFER", why)
    print("cdiff: %s, %d programs, %d functions of %d inputs each, %d instructions "
          "retired: %d differ, %d cut short by an odd access GCC wrote" %
          (a.cpu, a.rounds, fns, 24, insns, bad, own))
    if fns == 0 or insns == 0:
        print("cdiff: nothing was compared")
        return 1
    return bad != 0


if __name__ == "__main__":
    sys.exit(main())
