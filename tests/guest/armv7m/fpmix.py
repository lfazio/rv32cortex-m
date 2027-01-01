#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""fpmix.py - write blocks of a Cortex-M's floating point, at random.

tests/armv7m-diff asks the boards each instruction alone, and has their
answers. What translated code keeps between two -- registers of the guest's
in the host's, its FPSCR, a flag that is not yet where the guest would look --
is only there in a row of them: so this writes rows, arithmetic in every form
between moves, loads and stores that are quick, slow or refused, integer code,
IT blocks and branches out of the middle. fpmix.c runs each over registers it
makes up and prints a sum of all that it left.

    fpmix.py --cpu m7|m33|m55 [--seed N] [--blocks N] > fpmix-rows.S

Nothing here says what an answer is: both backends have to agree, on a host and
on a board (docs/frontend/armv7m.md).
"""

import argparse
import random

CONDS = ["eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
         "hi", "ls", "ge", "lt", "gt", "le"]
INV = {"eq": "ne", "ne": "eq", "cs": "cc", "cc": "cs", "mi": "pl",
       "pl": "mi", "vs": "vc", "vc": "vs", "hi": "ls", "ls": "hi",
       "ge": "lt", "lt": "ge", "gt": "le", "le": "gt"}
IMMS = ["1.0", "-1.0", "0.5", "2.0", "31.0", "-0.125", "0.15625", "-10.0"]
BUF = 192  # bytes of it behind r8, as fpmix.c has them

# What surrounds each: all of fpmix.c's state_t in, and all of it out.
FRAME = """\
    .syntax unified
    .text
    .macro fpmix_in
    push    {r4-r11, lr}
    vpush   {d8-d15}
    mov     r10, r0
    add     r8, r0, #176
    mov     r9, #0x60000000             @ no region
    ldr     r11, =0xE000ED00
    vldm    r10, {s0-s31}
    ldr     r0, [r10, #160]
    vmsr    fpscr, r0
    add     r0, r10, #128
    ldm     r0, {r0-r7}
    cmp     r0, r1
    .endm
    .macro fpmix_out
    add     r12, r10, #128
    stm     r12, {r0-r7}
    mrs     r1, apsr
    vmrs    r0, fpscr
    strd    r0, r1, [r10, #160]
    vstm    r10, {s0-s31}
    vpop    {d8-d15}
    pop     {r4-r11, pc}
    .ltorg
    .endm
"""


class Block:
    """One routine: r0-r7 are the code's, r8 its buffer, r9 no memory at all,
    r10 the state and r11 the System Control Space."""

    def __init__(self, rng, cpu):
        self.r = rng
        self.cpu = cpu
        # Few registers, which stay in the host's, or more than it has room for
        self.pool = rng.sample(range(16), rng.choice([3, 5, 9, 16]))
        self.low = range(8)
        self.out = []

    def s(self):
        return "s%d" % (2 * self.r.choice(self.pool) + self.r.randrange(2))

    def d(self):
        return "d%d" % self.r.choice(self.pool)

    def g(self):
        return "r%d" % self.r.choice(self.low)

    def put(self, text):
        self.out.append(text)

    def width(self):
        """Of the arithmetic: a suffix, and what gives a register of it."""
        if self.cpu != "m55":
            return ".f32", self.s
        return self.r.choice([(".f32", self.s), (".f32", self.s),
                              (".f64", self.d), (".f64", self.d),
                              (".f16", self.s)])

    def arith(self, cond=""):
        """One that computes; in an IT block, one that may be there."""
        f, x = self.width()
        if cond and f == ".f16":
            f, x = ".f32", self.s
        k = self.r.randrange(13 if not cond else 9)
        if k < 3:
            op = self.r.choice(["vadd", "vsub", "vmul", "vnmul", "vdiv"])
            return "%s%s%s %s, %s, %s" % (op, cond, f, x(), x(), x())
        if k < 5:
            op = self.r.choice(["vmla", "vmls", "vnmla", "vnmls", "vfma",
                                "vfms", "vfnma", "vfnms"])
            return "%s%s%s %s, %s, %s" % (op, cond, f, x(), x(), x())
        if k == 5:
            return "vsqrt%s%s %s, %s" % (cond, f, x(), x())
        if k == 6:
            return self.convert(cond, f, x)
        if k == 7:
            e = self.r.choice(["", "e"])
            if self.r.randrange(4) == 0:
                return "vcmp%s%s%s %s, #0" % (e, cond, f, x())
            return "vcmp%s%s%s %s, %s" % (e, cond, f, x(), x())
        if k == 8:
            m = self.r.choice("rzx")
            return "vrint%s%s%s %s, %s" % (m, cond, f, x(), x())
        if k == 9:
            return "vrint%s%s %s, %s" % (self.r.choice("anpm"), f, x(), x())
        if k == 10:
            return "%s%s %s, %s, %s" % (self.r.choice(["vmaxnm", "vminnm"]), f,
                                        x(), x(), x())
        if k == 11:
            return "vcvt%s.%s%s %s, %s" % (self.r.choice("anpm"),
                                           self.r.choice(["s32", "u32"]), f,
                                           self.s(), x())
        return "vsel%s%s %s, %s, %s" % (self.r.choice(["eq", "vs", "ge", "gt"]),
                                        f, x(), x(), x())

    def convert(self, cond, f, x):
        t = self.r.choice(["s32", "u32"])
        k = self.r.randrange(6)
        if k == 0:
            return "vcvt%s.%s%s %s, %s" % (cond, t, f, self.s(), x())
        if k == 1:
            return "vcvtr%s.%s%s %s, %s" % (cond, t, f, self.s(), x())
        if k == 2:
            return "vcvt%s%s.%s %s, %s" % (cond, f, t, x(), self.s())
        if k == 3 and f != ".f16":
            n = self.r.choice(["s16", "u16", "s32", "u32"])
            bits = self.r.randint(1, int(n[1:]))
            v = x()
            a, b = self.r.choice([(f[1:], n), (n, f[1:])])
            return "vcvt%s.%s.%s %s, %s, #%d" % (cond, a, b, v, v, bits)
        if k == 4 and self.cpu == "m55":
            a, b = self.r.choice([("f32", "f64"), ("f64", "f32")])
            return "vcvt%s.%s.%s %s, %s" % (
                cond, a, b, self.s() if a == "f32" else self.d(),
                self.s() if b == "f32" else self.d())
        h = self.r.choice("tb")
        if f == ".f64":
            return self.r.choice([
                "vcvt%s%s.f16.f64 %s, %s" % (h, cond, self.s(), self.d()),
                "vcvt%s%s.f64.f16 %s, %s" % (h, cond, self.d(), self.s())])
        return "vcvt%s%s.%s %s, %s" % (
            h, cond, self.r.choice(["f16.f32", "f32.f16"]), self.s(), self.s())

    def move(self, cond=""):
        """Between registers; nothing is computed."""
        k = self.r.randrange(9)
        dbl = self.cpu == "m55" and self.r.randrange(3) == 0
        f, x = (".f64", self.d) if dbl else (".f32", self.s)
        if k < 2:
            return "%s%s%s %s, %s" % (self.r.choice(["vmov", "vabs", "vneg"]),
                                      cond, f, x(), x())
        if k == 2:
            return "vmov%s%s %s, #%s" % (cond, f, x(), self.r.choice(IMMS))
        if k == 3:
            return "vmov%s %s, %s" % (cond, self.s(), self.g())
        if k == 4:
            return "vmov%s %s, %s" % (cond, self.g(), self.s())
        if k == 5:
            a, b = self.r.sample(self.low, 2)
            return self.r.choice(["vmov%s %s, r%d, r%d" % (cond, self.d(), a, b),
                                  "vmov%s r%d, r%d, %s" % (cond, a, b, self.d())])
        if k == 6:
            a, b = self.r.sample(self.low, 2)
            n = self.r.randrange(31)
            return self.r.choice([
                "vmov%s s%d, s%d, r%d, r%d" % (cond, n, n + 1, a, b),
                "vmov%s r%d, r%d, s%d, s%d" % (cond, a, b, n, n + 1)])
        if k == 7 and self.cpu == "m55" and not cond:
            return "%s %s, %s" % (self.r.choice(["vmovx.f16", "vins.f16"]),
                                  self.s(), self.s())
        return "vmrs%s %s, fpscr" % (cond, self.r.choice(["APSR_nzcv", self.g()]))

    def memory(self, cond=""):
        """Quick, slow (a register of the processor's, or not aligned) and, out
        of an IT block, refused: HardFault's handler goes on behind it."""
        k = self.r.randrange(10 if not cond else 5)
        x = self.r.choice([self.s, self.d])
        if k < 3:
            return "%s%s %s, [r8, #%d]" % (self.r.choice(["vldr", "vstr"]), cond,
                                           x(), 4 * self.r.randrange(BUF // 4 - 1))
        if k == 3:
            return "%s%s.w %s, [r8, #%d]" % (self.r.choice(["ldr", "str"]), cond,
                                             self.g(), self.r.randrange(BUF - 4))
        if k == 4:
            return "vldr%s %s, [r11, #%d]" % (cond, self.s(),
                                              self.r.choice([0, 0x240, 0x244]))
        if k == 5:
            return self.r.choice(["vldr.w %s, [r9]" % x(),
                                  "ldr.w %s, [r9, #4]" % self.g()]
                                 ).replace("vldr.w", "vldr")
        if k < 8:
            n = self.r.randint(1, 8)
            at = self.r.randrange(17 - n)
            lst = "{%s}" % ", ".join("d%d" % i for i in range(at, at + n))
            if self.r.randrange(2):
                n = self.r.randint(1, 16)
                at = self.r.randrange(33 - n)
                lst = "{%s}" % ", ".join("s%d" % i for i in range(at, at + n))
            if self.r.randrange(2):
                return "%s r8, %s" % (self.r.choice(["vldmia", "vstmia"]), lst)
            return "vpush %s\n    %s\n    vpop %s" % (lst, self.arith(), lst)
        if k == 8:
            return "%s.w %s, [r8, #%d]" % (self.r.choice(["ldrh", "strb", "ldrsb"]),
                                           self.g(), self.r.randrange(BUF - 4))
        if self.cpu == "m55":
            return "%s.16 %s, [r8, #%d]" % (self.r.choice(["vldr", "vstr"]),
                                            self.s(), 2 * self.r.randrange(BUF // 2 - 1))
        return "vldr %s, 9f" % self.s()

    def vector(self):
        """ARMv8.1-M's, whose registers are these."""
        q = lambda: "q%d" % self.r.randrange(8)
        k = self.r.randrange(7)
        if k == 0:
            return "%s.i32 %s, %s, %s" % (self.r.choice(["vadd", "vsub", "vmul"]),
                                          q(), q(), q())
        if k == 1:
            return "%s.32 %s, [r8, #%d]" % (self.r.choice(["vldrw", "vstrw"]), q(),
                                            16 * self.r.randrange(BUF // 16))
        if k == 2:
            return "vdup.32 %s, %s" % (q(), self.g())
        if k == 3:
            return "veor %s, %s, %s" % (q(), q(), q())
        if k == 4:
            return "%s.f32 %s, %s, %s" % (self.r.choice(["vadd", "vmul", "vsub"]),
                                          q(), q(), q())
        if k == 5:
            return "vmov %s, %s" % (q(), q())
        return "vqadd.s16 %s, %s, %s" % (q(), q(), q())

    def integer(self):
        k = self.r.randrange(7)
        a, b, c = self.g(), self.g(), self.g()
        if k == 0:
            return "adds.w %s, %s, %s" % (a, b, c)
        if k == 1:
            return "sub.w %s, %s, %s" % (a, b, c)
        if k == 2:
            return "cmp.w %s, %s" % (a, b)
        if k == 3:
            return "eor.w %s, %s, %s, lsl #%d" % (a, b, c, self.r.randrange(1, 32))
        if k == 4:
            return "mul %s, %s, %s" % (a, b, c)
        if k == 5:
            return "adcs.w %s, %s, %s" % (a, b, c)
        return "ands.w %s, %s, #%d" % (a, b, self.r.randrange(256))

    def it(self):
        cc = self.r.choice(CONDS)
        n = self.r.randint(1, 4)
        els = [False] + [self.r.randrange(2) == 1 for _ in range(n - 1)]
        rows = ["it%s %s" % ("".join("e" if e else "t" for e in els[1:]), cc)]
        for e in els:
            c = INV[cc] if e else cc
            rows.append(self.r.choice([self.arith, self.arith, self.move,
                                       self.memory])(c))
        return "\n    ".join(rows)

    def body(self, n):
        r = self.r
        modes = r.randrange(4) == 0
        for _ in range(n):
            p = r.randrange(100)
            if p < 52:
                self.put(self.arith())
            elif p < 66:
                self.put(self.move())
            elif p < 78:
                self.put(self.memory())
            elif p < 86:
                self.put(self.integer())
            elif p < 94:
                self.put(self.it())
            elif p < 97 and self.cpu == "m55":
                self.put(self.vector())
            elif p < 98 and modes:
                # its modes and flags, of whatever is there, and LTPSIZE none
                g = self.g()
                self.put("vmrs %s, fpscr\n    eor.w %s, %s, #0x%x\n    vmsr fpscr, %s"
                         % (g, g, g, r.choice([0x00400000, 0x00800000, 0x01000000,
                                               0x02000000, 0x1F, 0xF0000000]), g))
            else:
                self.put("%s.w 8f" % ("b" + r.choice(CONDS)))
        return self.out


def write(frame, blocks, rng_of, rows_of):
    """The routines, and the table of them."""
    print(frame)
    for k in range(blocks):
        rng = rng_of(k)
        rows = rows_of(rng)
        print("\n".join(["    .p2align 2", "    .thumb_func", "fpmix_%d:" % k,
                         "    fpmix_in"] + ["    " + r for r in rows] +
                        ["8:  fpmix_out", "    .p2align 2", "9:  .word 0x%08x" %
                         rng.choice([0x3FC00000, 0x00000001, 0xFF812345, 0x7F7FFFFF])]))
    print("    .p2align 2\n    .global fpmix_table, fpmix_count\nfpmix_table:")
    for k in range(blocks):
        print("    .word fpmix_%d" % k)
    print("fpmix_count:\n    .word %d" % blocks)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cpu", choices=["m7", "m33", "m55"], default="m7")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--blocks", type=int, default=160)
    a = ap.parse_args()
    print("@ fpmix.py --cpu %s --seed %d --blocks %d" % (a.cpu, a.seed, a.blocks))
    write(FRAME, a.blocks,
          lambda k: random.Random("%s %d %d" % (a.cpu, a.seed, k)),
          lambda rng: Block(rng, a.cpu).body(rng.randint(6, 40)))


if __name__ == "__main__":
    main()
