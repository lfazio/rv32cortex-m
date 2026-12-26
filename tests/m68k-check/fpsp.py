#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
A 68040 with Motorola's floating-point package, against the 68881's answers.

    scripts/fetch-fpsp.sh
    tests/m68k-check/fpsp.py M68K-FPSP --as M68K-AS [--count N] [--only NAME,...]

A 68040 leaves a part of the 68881's work to software, and hands it over in
the frames of FSAVE, whose fields the manual only half describes. The package
is the software they were made for: it reads them, writes them and gives them
back, and nothing it is told wrong comes out right. So the cases are fpu.py's,
an instruction each, and the answers those of its exact arithmetic; what a
program sees must be the same, but for what the package does otherwise, by its
own sources, each of which `package` names.

The package is assembled by fpsp_build.py each time, into --out. Without it or
an assembler this exits 77, which is ctest's word for skipped.
"""

import argparse
from fractions import Fraction
import multiprocessing
import pathlib
import random
import shutil
import subprocess
import sys

import fpsp_build
import fpu

ROOT = pathlib.Path(__file__).resolve().parents[2]

INEX2, UNFL, OVFL, OPERR, SNAN = 0x200, 0x800, 0x1000, 0x2000, 0x4000
AINEX = 8
CC = 0x0F000000


def as_value(w):
    """What an extended number is worth, however it is written."""
    if (w[0] >> 16) & 0x7FFF == 0x7FFF:
        return (w[0] >> 31, "i" if not (w[1] << 32 | w[2]) & (1 << 63) - 1 else (w[1], w[2]))
    e, m = (w[0] >> 16) & 0x7FFF, w[1] << 32 | w[2]
    if m == 0:
        return w[0] >> 31, 0
    e = max(e, 1) if m >> 63 == 0 else e
    while not m & 1:
        m, e = m >> 1, e + 1
    return w[0] >> 31, m, e


def is_small(w):
    """An extended number a 68040 leaves to the package."""
    return (w[0] >> 16) & 0x7FFF != 0x7FFF and w[1] >> 31 == 0 and w[1] | w[2] != 0


def one_digit(a, b):
    """Two numbers of 16 digits that are one apart in the last there is."""
    return (a + b).isdigit() and \
        abs(int(a) - int(b)) in [10 ** n for n in range(17) if int(b) % 10 ** n == 0]


def is_lost(w):
    """One whose mantissa round.sa's nrm_zero shifts away: by its exponent,
    32 or more, through registers of 32 bits."""
    e = (w[0] >> 16) & 0x7FFF
    return w[1] == 0 and w[2] != 0 and 32 <= e < 64 - w[2].bit_length()


def near(got, want, bits, units, off=0):
    """Whether two extended numbers are that many units of the last of 64 bits
    apart, or one of the last of `bits`, or by less than `off`, or the same."""
    if as_value(got) == as_value(want):
        return True
    a, b = fpu.from_x(got), fpu.from_x(want)
    if a[0] not in "nz" or b[0] not in "nz" or units == 0:
        return False
    a, b = (Fraction(-1 if v[1] else 1) * v[2] * Fraction(2) ** v[3] for v in (a, b))
    return abs(a - b) <= max(abs(b) * Fraction(2 * units, 1 << 64),
                             abs(b) * Fraction(2, 1 << bits) if bits < 64 else 0, off)


LOGARITHMS = ("logn", "lognp1", "log2", "log10", "atanh")


def halves(out, name):
    """What slogn.sa loses of a logarithm of a number a little below one,
    which it has as -log(2) and what is to be added: three bits."""
    y = fpu.from_x(out)
    big = y[0] == "n" and -6 <= y[3] + y[2].bit_length() - 1 <= -3
    return Fraction(1, 1 << 63) if big and name in LOGARITHMS else 0


def turns(src, out, name):
    """What the package's reduction by pi may cost: it takes away the multiple
    of pi/2 there is with a pi of 66 bits and more, twice."""
    if name not in ("sin", "cos", "tan", "sincos"):
        return 0
    x, y = fpu.from_x(src), fpu.from_x(out)
    if x[0] != "n" or y[0] not in "nz":
        return 0
    x = x[2] * Fraction(2) ** x[3]
    y = y[2] * Fraction(2) ** y[3]
    return x * Fraction(1, 1 << 62) * (1 + y * y if name == "tan" else 1)


def package(case):
    """The 68881's answer, and what of it is the package's own to say: the
    register or the memory (None: not compared), FPSR, those of its bits that
    are not compared, the vectors there may be, and how far off a register
    may be, in units of its last place."""
    name, cmd, fpcr, fpsr, dst, src = case[:6]
    klass, fmt = cmd >> 13, (cmd >> 10) & 7
    extended = klass == 0 or klass == 2 and fmt == 2
    if klass == 0 and (cmd >> 10) & 7 == (cmd >> 7) & 7:
        dst = src  # one register, which holds the second it was given
    if is_lost(dst) or extended and is_lost(src):
        return None, 0, 0xFFFFFFFF, range(256), 0
    small = is_small(dst) or extended and is_small(src)
    if name in ("int", "intrz", "getman"):
        # sint.sa: "implicitly has extend precision"; sgetem.sa clears it
        case = (name, cmd, fpcr & ~0xC0, *case[3:])
    out, now, _, _, _, _ = fpu.group(name)[1](case)
    vec = {fpu.vector(now & 0xFF00, fpcr)}
    loose = units = 0
    if not vec.isdisjoint((50, 52, 54)):
        loose |= CC  # those of the result there was not: kernel_ex.sa
    if klass == 2 and fmt == 3:
        if (src[0] >> 16) & 0x7FFF == 0x7FFF:
            if src[1] & ~(1 << 31) == 0 and src[2] == 0:
                return None, 0, 0xFFFFFFFF, range(256), 0  # an infinity of 8.0
            units = None  # a NaN's quiet bit is as it was: get_op.sa
        elif name in ("abs", "neg") and src[0] & 0xF == src[1] == src[2] == 0:
            return None, now, CC, vec, 0  # a zero's sign is what it was
        else:
            loose |= INEX2
            units = 9  # decbin.sa works in extended precision, ours in more
            vec |= {0, 49} if vec <= {0, 49} else vec
            if name in ("mod", "rem"):
                return None, now, loose | 0x0FFF0000 | UNFL | 0x20, vec | {0, 51}, 0
    if now & OVFL:
        # x_ovfl.sa, and res_func.sa's sp_over: "ovfinx". One that rounds to
        # what it was is inexact all the same, there or in the vector alone.
        loose |= INEX2
        if not now & INEX2 and fpcr & INEX2 and vec == {0}:
            vec = {49}
        if now & 0x100 and vec == {49}:
            vec |= {0}  # and INEX1 is not asked for
        if name in ("sgldiv", "sglmul") and fpu.from_x(out)[0] == "n":
            # util.sa's ovf_fsgl; and res_func.sa takes the precision
            out = None if small or klass == 2 else [out[0], 0xFFFFFFFF, 0xFFFFFFFF]
    if name == "scale" and now & UNFL:
        # scale.sa says "set unfl, aunfl, ainex", and does not each time
        loose |= INEX2 | 0x20 | AINEX
        units = max(units or 0, 1)
        vec |= {0} if vec == {49} else vec
        if 51 in vec:
            out = None  # t_unfl's operand is rounded, and then again
    if name in ("sgldiv", "sglmul") and now & UNFL and (small or klass == 2):
        out = None  # res_func.sa's frcunf_fpcr: the precision is FPCR's
    if name in ("mod", "rem", "scale") and is_small(dst):
        # t_resdnrm: "The function does not set inex2, aunfl, or ainex"
        loose |= INEX2 | 0x20 | AINEX | (CC if name == "scale" else 0)
        vec |= {0} if vec == {49} else vec
        if name == "scale" and (fpcr & 0xC0 or klass == 2 and fmt == 3):
            # by nothing: the number is as it was, whatever the precision
            return None, now, 0x0FFFFFFF, vec | {0, 49, 51}, 0
    if name in ("mod", "rem") and now & (SNAN | OPERR) or name in ("mod", "rem") and "q" == \
            fpu.from_x(out)[0]:
        loose |= 0x00FF0000  # do_func.sa clears the quotient first
    if name in fpu.FUNCTIONS or name == "sincos":
        # "The returned result is within 2 ulps in 64 significant bit", or
        # three; and inexact whatever it is, or is taken to be (t_frcinx)
        units = max(units or 0, 4)
        loose |= INEX2 | AINEX | (0x20 if now & UNFL else 0)
        vec |= {0, 49} if vec <= {0, 49} else vec
        if name == "sincos" and vec & {50, 52, 54} and cmd & 7 == cmd >> 7 & 7:
            out = None  # the sine's register is as it was, the cosine's is not
    if out and (units or 0) > 1 and (out[0] >> 16) & 0x7FFF in ((0, 1), (0x3F80, 0x3F81),
                                                        (0x3C00, 0x3C01))[min(fpcr >> 6 & 3, 2)]:
        # as near as that to the smallest normal number, either side is right
        loose |= UNFL | 0x20
        vec |= {0, 49, 51} if vec <= {0, 49, 51} else vec
    if name.startswith("store."):
        if fmt in (0, 4, 6) and now & OPERR and fpu.from_x(dst)[0] != "q":
            # x_operr.sa: "clears inex and ainex, incorrectly set by the 040"
            loose |= AINEX
        if fmt in (0, 4, 6) and is_small(dst) and \
                out[0] in (0x7FFFFFFF, 0x7FFF, 0x7F, 0x80000000, 0x8000, 0x80):
            # res_func.sa's li, wi and bi: too big from a half past the
            # greatest on, whatever the rounding
            loose, vec = 0xFFFF, vec | {0, 49, 52}
        if fmt in (1, 5) and is_small(dst) and (dst[0] >> 16) & 0x7FFF and now & UNFL:
            out = None  # round.sa's shift of what nrm_zero has shifted
            loose |= INEX2 | AINEX
        if fmt in (0, 4, 6) and is_small(dst) and dst[0] & 0x7FFF0000 and out[0] == 0:
            # get_op.sa: one that normalizing leaves denormalized "sets unfl"
            loose |= UNFL | 0x20
            if fpcr & UNFL:
                out, vec = None, vec | {51}
        if fmt in (3, 7):
            v = fpu.from_x(dst)
            if v[0] != "n":  # "Per the manual, status bits are not set"
                now, vec = fpsr & 0x0FFF00F8, {0}
                out = [dst[0] & 0xFFFF0000, dst[1], dst[2]] if v[0] != "z" else out
            elif is_small(dst) and (dst[0] >> 16) & 0x7FFF < 64:
                out, loose = None, 0xFFFF  # bindec.sa: "force ILOG = -4933"
                vec = {0, 49, 52}
            elif out[1] | out[2] != 0:
                units = 1  # the last digit: ptenrn, ptenrm and ptenrp
                loose |= INEX2 | AINEX
                vec |= {0, 49} if vec <= {0, 49} else vec
    return out, now, loose, vec, units


def work(job):
    tool, image, name, seed, count, show = job
    r = random.Random("fpsp %s %d" % (name, seed))
    make, _ = fpu.group(name)
    cases = [make(r, name) for _ in range(count)]
    p = subprocess.run([tool, image], input="\n".join(map(fpu.line, cases)) + "\n",
                       capture_output=True, text=True, check=False)
    lines = p.stdout.splitlines()
    if p.returncode != 0 or len(lines) != count:
        return name, count, count, ["%s: %d lines of %d, exit %d: %s" % (
            name, len(lines), count, p.returncode, p.stderr[-600:])]
    differ, shown = 0, []
    for case, text in zip(cases, lines):
        f = text.split()
        out, fpsr, loose, vec, units = package(case)
        why = "%s %08x but %08x, vector %s" % (
            " ".join("%08x" % w for w in out or []), fpsr, loose, vec)
        if f[0] != "!":
            got = [int(x, 16) for x in f[:4]]
            if out is None:
                same = True
            elif name in ("store.P", "store.Q"):
                same = got[:3] == out or units == 1 and got[0] == out[0] and \
                    one_digit(*("%08x%08x" % tuple(v[1:3]) for v in (got, out)))
            elif name.startswith("store."):
                a, b = ((v[0] << 32 | v[1]) if name == "store.D" else v[0] for v in (got, out))
                same = got[:3] == out or units == 1 and abs(a - b) == 1
            elif units is None:
                same = [got[0], got[1] | fpu.QUIET >> 32, got[2]] == \
                    [out[0], out[1] | fpu.QUIET >> 32, out[2]]
            else:
                prec = (0, 1, 2, 2)[case[2] >> 6 & 3]
                off = max(turns(case[5], out, name), halves(out, name),
                          Fraction(2, 1 << (16445, 149, 1074)[prec]) if fpsr & UNFL else 0)
                same = near(got[:3], out, (64, 24, 53)[prec], units, off)
                if same and as_value(got[:3])[0] != as_value(out)[0]:
                    loose |= CC  # so near to nought that its sign is lost
            if same and (got[3] ^ fpsr) & ~loose == 0 and int(f[8]) in vec:
                continue
        differ += 1
        if len(shown) < show:
            shown.append("%s: %s\n   is %s\n  not %s" % (name, fpu.line(case), text, why))
    return name, count, differ, shown


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("tool")
    ap.add_argument("--as", dest="assembler", default="m68k-linux-gnu-as")
    ap.add_argument("--out", type=pathlib.Path, default=ROOT / "build" / "fpsp" / "out")
    ap.add_argument("--image", type=pathlib.Path, help="one built before: many at once")
    ap.add_argument("--count", type=int, default=8000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--only")
    ap.add_argument("--show", type=int, default=3)
    a = ap.parse_args()
    sources = sorted((ROOT / "build" / "fpsp").glob("fpsp-*/fpsp.h"))
    if not a.image and (not sources or not shutil.which(a.assembler)):
        print("no sources of the package (scripts/fetch-fpsp.sh) or no assembler: skipped")
        return 77
    image = a.image or fpsp_build.build(sources[-1].parent, a.assembler[:-2], a.out)
    names = list(fpu.DYADIC) + list(fpu.MONADIC) + ["store." + c for c in "LSXPWDBQ"]
    if fpu.mpmath:
        names += list(fpu.FUNCTIONS) + ["sincos", "constant"]
    if a.only:
        names = [n for n in names if n in a.only.split(",")]
    jobs = [(a.tool, image, n, a.seed * 100000 + i, min(1000, a.count - i), a.show)
            for n in names for i in range(0, a.count, 1000)]
    total = {n: [0, 0] for n in names}
    shown = {n: 0 for n in names}
    with multiprocessing.Pool(a.jobs) as pool:
        for name, count, differ, lines in pool.imap_unordered(work, jobs):
            total[name][0] += count
            total[name][1] += differ
            for text in lines[: a.show - shown[name]]:
                print(text)
                shown[name] += 1
    bad = sum(d for _, d in total.values())
    for name, (count, differ) in total.items():
        print("%-9s %7d same %5d differ" % (name, count - differ, differ))
    print("m68k-fpsp: %d cases, %d differ" % (sum(c for c, _ in total.values()), bad))
    return int(bad != 0)


if __name__ == "__main__":
    sys.exit(main())
