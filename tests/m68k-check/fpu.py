#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
The 68881's arithmetic against exact integers, and its functions against
mpmath's.

    tests/m68k-check/fpu.py M68K-FPU [--count N] [--seed N] [--jobs N]
                            [--only NAME] [--show N]

m68k-fpu (tests/tools/m68k_fpu.c) runs one command word a line. What it
should have answered is worked out here from the manual's operation tables,
in Python's integers: an operand is a sign, a mantissa and an exponent, a
result one of any length with whether there was more, and there is one
rounding. Nothing is shared with src/frontend/m68k, which keeps 128 bits.

Compared: the register or the operand stored, FPSR whole -- condition codes,
quotient, exceptions, accrued ones -- the exceptional operand where the
manual says what it is, and whether an exception waits.

The functions are held to the nearest 64-bit number (or as the rounding mode
has it), which is more than the part does: its manual promises an error, not
a value. Without mpmath those are left out and the run says so; with
--need-mpmath it exits 77, ctest's "skipped".

A summary line a group: `add 40000 same 0 differ`.
"""

import argparse
import math
import multiprocessing
import random
import subprocess
import sys

try:
    import mpmath
except ImportError:
    mpmath = None

BSUN, SNAN, OPERR, OVFL, UNFL, DZ, INEX2, INEX1 = (0x8000 >> i for i in range(8))
RN, RZ, RM, RP = range(4)
X = (64, -16383, 16383)
S = (24, -126, 127)
D = (53, -1022, 1023)
SGL = (24, -16383, 16383)
FULL = (1 << 64) - 1
QUIET = 1 << 62


# A value: (kind, sign, mantissa, exponent), of kind n(umber), z(ero),
# i(nfinity) or q (a NaN, its 64 bits in the mantissa); a number is
# mantissa * 2 ** exponent.
def num(s, m, e):
    return ("n", s, m, e) if m else ("z", s, 0, 0)


NAN = ("q", 0, FULL, 0)


def from_x(w):
    s, e, m = w[0] >> 31, (w[0] >> 16) & 0x7FFF, (w[1] << 32) | w[2]
    if e == 0x7FFF:
        return ("q", s, m, 0) if (m << 1) & FULL else ("i", s, 0, 0)
    return num(s, m, e - 16383 - 63)


def to_x(v):
    kind, s, m, e = v
    if kind == "z":
        return [s << 31, 0, 0]
    if kind == "i":
        return [(s << 31) | 0x7FFF0000, 0, 0]
    if kind == "q":
        return [(s << 31) | 0x7FFF0000, m >> 32, m & 0xFFFFFFFF]
    exp = max(e + m.bit_length() - 1, -16383)
    shift = e - (exp - 63)
    m = m << shift if shift >= 0 else m >> -shift
    return [(s << 31) | ((exp + 16383) << 16), m >> 32, m & 0xFFFFFFFF]


def from_ieee(bits, ebits, fbits):
    s = bits >> (ebits + fbits)
    e = (bits >> fbits) & ((1 << ebits) - 1)
    f = bits & ((1 << fbits) - 1)
    bias = (1 << (ebits - 1)) - 1
    if e == (1 << ebits) - 1:
        return ("q", s, f << (63 - fbits), 0) if f else ("i", s, 0, 0)
    if e:
        return num(s, f | (1 << fbits), e - bias - fbits)
    return num(s, f, 1 - bias - fbits)


def to_ieee(v, ebits, fbits):
    kind, s, m, e = v
    bias = (1 << (ebits - 1)) - 1
    top = s << (ebits + fbits)
    ones = ((1 << ebits) - 1) << fbits
    if kind == "z":
        return top
    if kind == "i":
        return top | ones
    if kind == "q":
        return top | ones | ((m & ((1 << 63) - 1)) >> (63 - fbits))
    exp = max(e + m.bit_length() - 1, 1 - bias)
    shift = e - (exp - fbits)
    m = m << shift if shift >= 0 else m >> -shift
    if m >> fbits:
        return top | ((exp + bias) << fbits) | (m & ((1 << fbits) - 1))
    return top | m


def goes_up(mode, s, odd, rest, half, more):
    """Of `rest` against `half`, with `more` after it."""
    if mode == RN:
        return rest > half or (rest == half and (more or odd))
    if mode == RZ or not (rest or more):
        return False
    return (mode == RP) != bool(s)


def rounded(v, more, fmt, mode):
    """A number to a format: the value and the exceptions."""
    if v[0] != "n":
        return v, 0
    bits, emin, emax = fmt
    _, s, m, e = v
    exp = e + m.bit_length() - 1
    exc = UNFL if exp < emin else 0
    lsb = max(exp, emin) - bits + 1
    if lsb <= e:
        m <<= e - lsb + 2  # two bits more, for a half to be one
        e = lsb - 2
    shift = lsb - e
    rest = m & ((1 << shift) - 1)
    m >>= shift
    if rest or more:
        exc |= INEX2
    if goes_up(mode, s, m & 1, rest, 1 << (shift - 1), more):
        m += 1
    if m and lsb + m.bit_length() - 1 > emax:
        exc |= OVFL
        if mode == RN or (mode == RP and not s) or (mode == RM and s):
            return ("i", s, 0, 0), exc
        return ("n", s, (1 << bits) - 1, emax - bits + 1), exc
    return num(s, m, lsb), exc


def integral(v, mode):
    if v[0] != "n" or v[3] >= 0:
        return v, 0
    _, s, m, e = v
    rest = m & ((1 << -e) - 1)
    m >>= -e
    if goes_up(mode, s, m & 1, rest, 1 << (-e - 1), False):
        m += 1
    return num(s, m, 0), INEX2 if rest else 0


def quotient(s, a, b, e):
    """a / b by 2^e, with 200 bits and whether there are others."""
    k = max(0, 200 + b.bit_length() - a.bit_length())
    q, r = divmod(a << k, b)
    return num(s, q, e - k), r != 0


# ---------------------------------------------------------------------
# The operations: (destination, source, mode) to (value, more, exceptions)
# ---------------------------------------------------------------------

def do_add(y, x, mode):
    if "i" in (y[0], x[0]):
        if y[0] == x[0] and y[1] != x[1]:
            return NAN, False, OPERR
        return (y if y[0] == "i" else x), False, 0
    e = min([v[3] for v in (y, x) if v[0] == "n"] or [0])
    total = sum((-1 if v[1] else 1) * (v[2] << (v[3] - e)) for v in (y, x)
                if v[0] == "n")
    if total == 0:
        same = y[0] == x[0] == "z" and y[1] == x[1]
        return ("z", y[1] if same else int(mode == RM), 0, 0), False, 0
    return num(int(total < 0), abs(total), e), False, 0


def neg(v):
    return (v[0], v[1] ^ 1) + v[2:]


def do_sub(y, x, mode):
    return do_add(y, neg(x), mode)


def do_mul(y, x, mode):
    s = y[1] ^ x[1]
    kinds = {y[0], x[0]}
    if kinds == {"i", "z"}:
        return NAN, False, OPERR
    if "i" in kinds:
        return ("i", s, 0, 0), False, 0
    return num(s, y[2] * x[2], y[3] + x[3]), False, 0


def do_div(y, x, mode):
    s = y[1] ^ x[1]
    if y[0] == x[0] != "n":
        return NAN, False, OPERR
    if y[0] == "i":
        return ("i", s, 0, 0), False, 0
    if x[0] == "z":
        return ("i", s, 0, 0), False, DZ
    if y[0] == "z" or x[0] == "i":
        return ("z", s, 0, 0), False, 0
    v, more = quotient(s, y[2], x[2], y[3] - x[3])
    return v, more, 0


def cut24(v):
    if v[0] != "n":
        return v
    k = v[2].bit_length() - 24
    return v if k <= 0 else ("n", v[1], v[2] >> k, v[3] + k)


def do_sglmul(y, x, mode):
    return do_mul(cut24(y), cut24(x), mode)


def do_sgldiv(y, x, mode):
    return do_div(cut24(y), cut24(x), mode)


def do_rem(y, x, nearest):
    """The remainder and the quotient byte."""
    s = y[1] ^ x[1]
    if y[0] == "i" or x[0] == "z":
        return NAN, OPERR, None
    if y[0] == "z" or x[0] == "i":
        return y, 0, s << 7
    e = min(y[3], x[3])
    a, b = y[2] << (y[3] - e), x[2] << (x[3] - e)
    q, r = divmod(a, b)
    if nearest and (2 * r > b or (2 * r == b and q & 1)):
        q, r = q + 1, r - b
    out = num(y[1] ^ int(r < 0), abs(r), e)
    if r == 0:
        out = ("z", y[1], 0, 0)
    return out, 0, (s << 7) | (q & 0x7F)


def do_scale(y, x, mode):
    if x[0] == "i":
        return NAN, False, OPERR
    if y[0] != "n" or x[0] == "z":
        return y, False, 0
    if x[2].bit_length() + x[3] > 14:
        n = 1 << 17
    else:
        n = integral(x, RZ)[0]
        n = n[2] << n[3] if n[0] == "n" else 0
    return ("n", y[1], y[2], y[3] + (-n if x[1] else n)), False, 0


def do_sqrt(x):
    if x[0] == "z" or (x[0] == "i" and not x[1]):
        return x, False, 0
    if x[1]:
        return NAN, False, OPERR
    k = 400 + (x[3] & 1)
    r = math.isqrt(x[2] << k)
    return num(0, r, (x[3] - k) // 2), r * r != x[2] << k, 0


def do_getexp(x):
    if x[0] == "z":
        return x, False, 0
    if x[0] == "i":
        return NAN, False, OPERR
    e = x[3] + x[2].bit_length() - 1
    return num(int(e < 0), abs(e), 0), False, 0


def do_getman(x):
    if x[0] == "z":
        return x, False, 0
    if x[0] == "i":
        return NAN, False, OPERR
    return ("n", x[1], x[2], 1 - x[2].bit_length()), False, 0


ONE = ("n", 0, 1, 0)
MONE = ("n", 1, 1, 0)
INF = ("i", 0, 0, 0)
MINF = ("i", 1, 0, 0)
ZERO = ("z", 0, 0, 0)


def size(x):
    """|x| against 1."""
    e = x[3] + x[2].bit_length() - 1
    if e < 0:
        return -1
    return 0 if x[2] == 1 << (x[2].bit_length() - 1) and e == 0 else 1


# What each function is at zero and at both infinities: a value, "same" for
# the operand, or an exception's NaN; and its range.
SPECIAL = {
    "sinh": ("same", "same", "same"),
    "cosh": (ONE, INF, INF),
    "tanh": ("same", ONE, MONE),
    "etox": (ONE, INF, ZERO),
    "twotox": (ONE, INF, ZERO),
    "tentox": (ONE, INF, ZERO),
    "etoxm1": ("same", INF, MONE),
    "logn": ("dz", INF, "operr"),
    "log10": ("dz", INF, "operr"),
    "log2": ("dz", INF, "operr"),
    "lognp1": ("same", INF, "operr"),
    "sin": ("same", "operr", "operr"),
    "cos": (ONE, "operr", "operr"),
    "tan": ("same", "operr", "operr"),
    "asin": ("same", "operr", "operr"),
    "acos": ("half pi", "operr", "operr"),
    "atan": ("same", "half pi", "-half pi"),
    "atanh": ("same", "operr", "operr"),
}


def exactly(v, s=None):
    """An mpf as a value, and whether it stopped where it was cut."""
    sign, man, exp, bc = v._mpf_
    return num(sign if s is None else s, int(man), exp), bc > 130


def do_function(name, x):
    mp = mpmath.mp
    if x[0] != "n":
        at = SPECIAL[name][0 if x[0] == "z" else 1 + x[1]]
        if at == "same":
            return x, False, 0
        if at == "operr":
            return NAN, False, OPERR
        if at == "dz":
            return MINF, False, DZ
        if isinstance(at, tuple):
            return at, False, 0
        mp.prec = 300
        return exactly(mp.pi / (-2 if at[0] == "-" else 2)) + (0,)
    if name in ("asin", "acos", "atanh") and size(x) > 0:
        return NAN, False, OPERR
    if name == "atanh" and size(x) == 0:
        return ("i", x[1], 0, 0), False, DZ
    if name == "lognp1" and x[1] and size(x) >= 0:
        return (NAN, False, OPERR) if size(x) > 0 else (MINF, False, DZ)
    if name in ("logn", "log10", "log2") and x[1]:
        return NAN, False, OPERR
    e = x[3] + x[2].bit_length() - 1
    if (e >= 16 and name in ("sinh", "cosh", "etox", "twotox", "tentox",
                             "etoxm1")) or \
            (e >= 8 and (name == "tanh" or (name == "etoxm1" and x[1]))):
        # off every scale; a tail only where there is a value under it
        if name == "tanh" or (name == "etoxm1" and x[1]):
            return ("n", x[1], (1 << 200) - 1, -200), True, 0
        big = name == "cosh" or name == "sinh" or not x[1]
        s = x[1] if name == "sinh" else 0
        return ("n", s, 1, 1 << 17 if big else -1 << 17), True, 0
    # What a first term hides of the second: x of x^3, or e^-x of 1.
    mp.prec = 300 + (3 * abs(e) if e < 0 or name == "lognp1" else
                     6 << e if e < 8 else 0)
    v = mpmath.ldexp(mpmath.mpf(x[2]), x[3]) * (-1 if x[1] else 1)
    fn = {
        "sinh": mpmath.sinh, "cosh": mpmath.cosh, "tanh": mpmath.tanh,
        "etox": mpmath.exp, "twotox": lambda a: mpmath.power(2, a),
        "tentox": lambda a: mpmath.power(10, a),
        "etoxm1": lambda a: mpmath.exp(a) - 1,
        "logn": mpmath.log, "log10": lambda a: mpmath.log(a) / mpmath.log(10),
        "log2": lambda a: mpmath.log(a) / mpmath.log(2),
        "lognp1": lambda a: mpmath.log(1 + a),
        "sin": mpmath.sin, "cos": mpmath.cos, "tan": mpmath.tan,
        "asin": mpmath.asin, "acos": mpmath.acos, "atan": mpmath.atan,
        "atanh": mpmath.atanh,
    }[name]
    r = fn(v)
    if name == "log2" and x[2] == 1 << (x[2].bit_length() - 1):
        r = mpmath.mpf(e)
    if name == "log10":
        k = int(mpmath.nint(r))
        if 0 <= k <= 40 and 10 ** k << max(-x[3], 0) == x[2] << max(x[3], 0):
            r = mpmath.mpf(k)
    if name == "tentox" and x[3] >= 0 and not x[1]:
        r = mpmath.mpf(10 ** (x[2] << x[3]))
        return exactly(r)[0], False, 0
    if name == "twotox" and x[3] >= 0:
        r = mpmath.ldexp(1, (-1 if x[1] else 1) * (x[2] << x[3]))
    out, more = exactly(r)
    return out, more, 0


CONSTANTS = {0x00: lambda: mpmath.pi + 0, 0x0B: lambda: mpmath.log(2) / mpmath.log(10),
             0x0C: lambda: mpmath.e + 0, 0x0D: lambda: 1 / mpmath.log(2),
             0x0E: lambda: 1 / mpmath.log(10), 0x0F: lambda: mpmath.mpf(0),
             0x30: lambda: mpmath.log(2), 0x31: lambda: mpmath.log(10)}

# Where the chip's ROM is not the number to its last bit: 64 bits of it, the
# exponent of the last and whether there is more. From the tables of
# Motorola's package for the 68040 (get_op.sa), which fpsp.py asks directly.
ROM = {0x0B: (0x9A209A84FBCFF798, -65, True), 0x0C: (0xADF85458A2BB4A9A, -62, True),
       0x0E: (0xDE5BD8A937287195, -65, False), 0x3E: (0x9E8B3B5DC53D5DE5, 6740, True)}

# ---------------------------------------------------------------------
# A command: what FPSR and the register are after it
# ---------------------------------------------------------------------

DYADIC = {"div": 0x20, "mod": 0x21, "add": 0x22, "mul": 0x23, "sgldiv": 0x24,
          "rem": 0x25, "scale": 0x26, "sglmul": 0x27, "sub": 0x28, "cmp": 0x38}
MONADIC = {"move": 0x00, "int": 0x01, "intrz": 0x03, "sqrt": 0x04, "abs": 0x18,
           "neg": 0x1A, "getexp": 0x1E, "getman": 0x1F, "tst": 0x3A}
FUNCTIONS = {"sinh": 0x02, "lognp1": 0x06, "etoxm1": 0x08, "tanh": 0x09,
             "atan": 0x0A, "asin": 0x0C, "atanh": 0x0D, "sin": 0x0E,
             "tan": 0x0F, "etox": 0x10, "twotox": 0x11, "tentox": 0x12,
             "logn": 0x14, "log10": 0x15, "log2": 0x16, "cosh": 0x19,
             "acos": 0x1C, "cos": 0x1D}


def accrued(exc):
    out = 0
    if exc & (BSUN | SNAN | OPERR):
        out |= 0x80
    if exc & OVFL:
        out |= 0x40
    if exc & UNFL and exc & INEX2:
        out |= 0x20
    if exc & DZ:
        out |= 0x10
    if exc & (OVFL | INEX2 | INEX1):
        out |= 0x08
    return out


def codes(v):
    return (v[1] << 27) | {"n": 0, "z": 1 << 26, "i": 1 << 25, "q": 1 << 24}[v[0]]


def vector(exc, fpcr):
    if exc & OVFL:
        exc |= INEX2
    for bit, n in ((BSUN, 48), (SNAN, 54), (OPERR, 52), (OVFL, 53), (UNFL, 51),
                   (DZ, 50), (INEX2, 49), (INEX1, 49)):
        if exc & fpcr & bit:
            return n
    return 0


def precision(fpcr):
    return {1: S, 2: D}.get((fpcr >> 6) & 3, X)


def wrapped(v, more, mode):
    r, _ = rounded(v, more, (64, -1 << 20, 1 << 20), mode)
    e = r[3] + r[2].bit_length() - 1
    m = r[2] << 64 >> r[2].bit_length()  # 65 bits of a carry, too
    field = 0
    if -0xA000 + 1 < e <= 0xA000:
        field = (e + 0x3FFF + (-0x6000 if e > 0 else 0x6000)) & 0x7FFF
    if field == 0:  # off the scale: only that is said
        return [r[1] << 31, None, None]
    return [(r[1] << 31) | (field << 16), m >> 32, m & 0xFFFFFFFF]


def operand(fmt, w, mode):
    """An operand in memory, and INEX1 if it was a decimal one that is no
    binary number."""
    if fmt == 0:
        v = w[0] - ((w[0] >> 31) << 32)
        return num(int(v < 0), abs(v), 0), 0
    if fmt == 4:
        v = (w[0] & 0xFFFF) - ((w[0] >> 15 & 1) << 16)
        return num(int(v < 0), abs(v), 0), 0
    if fmt == 6:
        v = (w[0] & 0xFF) - ((w[0] >> 7 & 1) << 8)
        return num(int(v < 0), abs(v), 0), 0
    if fmt == 1:
        return from_ieee(w[0], 8, 23), 0
    if fmt == 5:
        return from_ieee((w[0] << 32) | w[1], 11, 52), 0
    if fmt == 2:
        return from_x(w), 0
    s = w[0] >> 31
    if (w[0] >> 16) & 0x7FFF == 0x7FFF:
        return from_x([(s << 31) | 0x7FFF0000, w[1], w[2]]), 0
    text = "%08x%08x" % (w[1], w[2])
    digits = int(w[0] & 15)
    for c in text:
        digits = digits * 10 + int(c, 16)
    e = 0
    for c in "%03x" % ((w[0] >> 16) & 0xFFF):
        e = e * 10 + int(c, 16)
    e = (-e if w[0] >> 30 & 1 else e) - 16
    if digits == 0:
        return ("z", s, 0, 0), 0
    if e >= 0:
        v, more = num(s, digits * 10 ** e, 0), False
    else:
        v, more = quotient(s, digits, 10 ** -e, 0)
    v, exc = rounded(v, more, X, mode)
    return v, INEX1 if exc & INEX2 else 0


def run_general(case):
    """What a command to a register should leave: the lines' fields."""
    name, cmd, fpcr, fpsr, dst, op = case[:6]
    mode = (fpcr >> 4) & 3
    fmt = precision(fpcr)
    quot = None
    keep = [dst[0] & 0xFFFF0000, dst[1], dst[2]]
    y = from_x(dst)
    if cmd >> 13 == 2:
        x, exc = operand((cmd >> 10) & 7, op, mode)
    else:
        x, exc = from_x(op), 0
        if (cmd >> 10) & 7 == (cmd >> 7) & 7:
            y = x
            keep = [op[0] & 0xFFFF0000, op[1], op[2]]
    cos = None
    more = False
    nans = [v for v in ((y, x) if name in DYADIC else (x,)) if v[0] == "q"]
    if nans:
        if any(not v[2] & QUIET for v in nans):
            exc |= SNAN
        v = ("q", nans[0][1], nans[0][2] | QUIET, 0)
        cos = v
    elif name == "sincos":
        a = do_function("sin", x)
        b = do_function("cos", x)
        v, more, e = a
        exc |= e
        cos, e = rounded(b[0], b[1], fmt, mode)
        exc |= e
    elif name in FUNCTIONS:
        v, more, e = do_function(name, x)
        exc |= e
    elif name in ("mod", "rem"):
        v, e, quot = do_rem(y, x, name == "rem")
        exc |= e
    elif name == "cmp":
        diff = do_add(y, neg(x), RN)[0] if not y[0] == x[0] == "i" else \
            (ZERO if y[1] == x[1] else y)
        if diff[0] == "z":
            v = ("z", y[1], 0, 0)
        else:
            v = ("n", diff[1], 1, 0)
    elif name in ("int", "intrz"):
        v, e = integral(x, mode if name == "int" else RZ)
        exc |= e
    elif name in ("move", "tst"):
        v = x
    elif name == "abs":
        v = (x[0], 0) + x[2:]
    elif name == "neg":
        v = neg(x)
    elif name in MONADIC:
        v, more, e = {"sqrt": do_sqrt, "getexp": do_getexp,
                      "getman": do_getman}[name](x)
        exc |= e
    else:
        v, more, e = globals()["do_" + name](y, x, mode)
        exc |= e
    if name in ("sglmul", "sgldiv"):
        fmt = SGL
    raw = v
    if name not in ("cmp", "tst"):
        v, e = rounded(v, more, fmt, mode)
        exc |= e
    stopped = exc & fpcr & (SNAN | OPERR | DZ)
    out = keep if stopped or name in ("cmp", "tst") else to_x(v)
    fpsr &= 0x0FFFFFF8 & ~0xFF00
    fpsr |= exc | accrued(exc)
    if not stopped or name in ("cmp", "tst"):
        fpsr = (fpsr & 0x00FFFFFF) | codes(v)
    if quot is not None:
        fpsr = (fpsr & 0xFF00FFFF) | (quot << 16)
    if exc & (SNAN | OPERR | DZ):
        special = to_x(x)
    elif exc & (OVFL | UNFL):
        special = wrapped(raw, more, mode) if name != "sincos" else None
    else:
        special = None
    if name == "sincos" and cos is not None:
        n, c = (cmd >> 7) & 7, cmd & 7
        if stopped:
            cos = None
        elif c == n:
            cos = out
        else:
            cos = to_x(cos)
    return out, fpsr, special, int(vector(exc, fpcr) != 0), 0, cos


def packed(v, k, mode):
    s, m, e = v[1], v[2], v[3]
    top, bottom = (m << e, 1) if e >= 0 else (m, 1 << -e)
    ten = int((e + m.bit_length() - 1) * 0.30102999566398119521)
    while 10 ** max(ten, 0) * bottom > top * 10 ** max(-ten, 0):
        ten -= 1
    while 10 ** max(ten + 1, 0) * bottom <= top * 10 ** max(-ten - 1, 0):
        ten += 1
    if k <= 0:  # FORTRAN's F format: none beyond the k-th place
        ten = max(ten, k)
    while True:
        count = min(k if k > 0 else ten + 1 - k, 17)
        up = count - 1 - ten
        q, r = divmod(top * 10 ** max(up, 0), bottom * 10 ** max(-up, 0))
        half = bottom * 10 ** max(-up, 0)
        if goes_up(mode, s, q & 1, 2 * r, half, False):
            q += 1
        if q < 10 ** count:
            break
        ten += 1
    if q == 0:
        ten = -1 if k < 0 else 1
    text = str(q).ljust(17, "0")
    word = (s << 31) | (int(ten < 0) << 30) | int(text[0])
    exp = "%04d" % abs(ten)
    word |= int(exp[1:], 16) << 16 | int(exp[0]) << 12
    exc = (INEX2 if r else 0) | (OPERR if abs(ten) > 999 else 0)
    return [word, int(text[1:9], 16), int(text[9:], 16)], exc


def run_store(case):
    name, cmd, fpcr, fpsr, src, op, k = case
    mode = (fpcr >> 4) & 3
    fmt = (cmd >> 10) & 7
    v = from_x(src)
    x = v
    exc = 0
    out = [0, 0, 0]
    if v[0] == "q" and not v[2] & QUIET:
        exc = SNAN
        v = ("q", v[1], v[2] | QUIET, 0)
    if fmt in (0, 4, 6):
        bits = {0: 32, 4: 16, 6: 8}[fmt]
        mask = (1 << bits) - 1
        if v[0] == "q":
            exc = exc or OPERR
            out[0] = v[2] >> (64 - bits)
        else:
            low, high = -1 << (bits - 1), (1 << (bits - 1)) - 1
            r, e = integral(v, mode)
            n = r[2] << r[3] if r[0] == "n" else 0
            n = -n if r[1] else n
            if r[0] == "i" or not low <= n <= high:
                exc |= OPERR
                n = low if r[1] else high
            else:
                exc |= e
            out[0] = n & mask
    elif fmt in (1, 5):
        v, e = rounded(v, False, S if fmt == 1 else D, mode)
        exc |= e
        if fmt == 1:
            out[0] = to_ieee(v, 8, 23)
        else:
            d = to_ieee(v, 11, 52)
            out[:2] = [d >> 32, d & 0xFFFFFFFF]
    elif fmt == 2:
        v, e = rounded(v, False, X, mode)
        exc |= e
        out = to_x(v)
    else:
        k = (cmd if fmt == 3 else k) & 0x7F
        k = k - 128 if k & 64 else k
        if k > 17:
            exc |= OPERR
            k = 17
        if v[0] == "n":
            out, e = packed(v, k, mode)
            exc |= e
        elif v[0] == "z":
            out[0] = v[1] << 31
        else:
            out = to_x(v)
    fpsr = (fpsr & 0x0FFFFFF8 & ~0xFF00) | exc | accrued(exc)
    special = None
    if exc & (OVFL | UNFL):  # rounded as it was stored, its exponent whole
        form = {1: S, 5: D}.get(fmt, X)[0], X[1] - 64, X[2]
        special = to_x(rounded(x, False, form, mode)[0])
    elif exc:
        special = to_x(x)
    return out, fpsr, special, 0, vector(exc, fpcr), None


# ---------------------------------------------------------------------
# Cases
# ---------------------------------------------------------------------

def mantissa(r):
    k = r.randrange(10)
    if k < 3:
        return r.getrandbits(64) | 1 << 63
    if k < 5:
        return (r.getrandbits(r.choice((1, 4, 24, 53))) << 40 | 1 << 63) & FULL
    if k == 5:
        return 1 << 63
    if k == 6:
        return FULL
    if k == 7:  # a rounding of 24 or 53 bits, at a tie or beside one
        cut = r.choice((40, 11))
        return (r.getrandbits(64) >> cut << cut | 1 << 63 | 1 << (cut - 1)) \
            + r.choice((0, 0, 1, -1))
    if k == 8:
        return 1 << 63 | r.getrandbits(8)
    return FULL - r.getrandbits(8)


def reg(r, near=None):
    """A register: numbers of every size, and what is not one."""
    k = r.randrange(40)
    s = r.getrandbits(1)
    if k == 0:
        return [s << 31, 0, 0]
    if k == 1:
        return [s << 31 | 0x7FFF0000, r.getrandbits(1) << 31, 0]
    if k == 2:
        m = r.choice((r.getrandbits(64) | r.getrandbits(1) << 62 | 1, 1,
                      QUIET, 1 << 63 | QUIET, 1 << 63 | 1))
        return [s << 31 | 0x7FFF0000, m >> 32, m & 0xFFFFFFFF]
    m = mantissa(r)
    if k == 3:  # a denormal, or a number that was not normalised
        m >>= r.randrange(1, 64)
        e = r.choice((0, 0, r.randrange(0x7FFF)))
        return [s << 31 | e << 16, m >> 32, m & 0xFFFFFFFF]
    if k < 6:
        e = r.randrange(0x7FFF)
    elif k < 10:  # at the ends of the formats
        e = 16383 + r.choice((-16383, 16383, -126, 127, -1022, 1023, -149, -1074,
                              3318, -3318)) \
            + r.randrange(-3, 4)
        e = min(max(e, 0), 0x7FFE)
    elif near is not None and k < 34:
        e = min(max(near + r.randrange(-70, 71) // r.choice((1, 8, 70)), 0), 0x7FFE)
    else:
        e = 16383 + r.randrange(-70, 71)
    return [s << 31 | e << 16, m >> 32, m & 0xFFFFFFFF]


def modes(r):
    fpcr = r.choice((0, 0x40, 0x80)) | r.randrange(4) << 4
    if r.randrange(3) == 0:
        fpcr |= r.getrandbits(8) << 8
    return fpcr, r.getrandbits(32)


def memory(r):
    """An operand in memory, and its format."""
    fmt = r.randrange(7)
    w = [r.getrandbits(32) for _ in range(3)]
    if fmt == 2:
        w = reg(r)
    elif fmt == 3:
        w = decimal(r)
    elif fmt == 1 or fmt == 5:
        k = r.randrange(6)
        top = 0x7F800000 if fmt == 1 else 0x7FF00000
        if k == 0:
            w[0] &= 0x80000000 | (~top & 0x7FFFFFFF)
        elif k == 1:
            w[0] |= top
        elif k == 2:
            w[0] = (w[0] & 0x80000000) | r.choice((0, top))
            w[1] = r.choice((0, 0, 1))
        elif k < 5:
            w[0] = (w[0] & 0x800FFFFF) | \
                ((0x3FF if fmt == 5 else 0x7F) + r.randrange(-9, 10)) << \
                (20 if fmt == 5 else 23)
    elif r.randrange(4) == 0:
        w[0] = r.choice((0, 1, 0xFFFFFFFF, 0x80000000, 0x8000, 0x80, 0x7FFFFFFF))
    return fmt, w


def decimal(r):
    digits = "".join(r.choice("0123456789") for _ in range(17))
    if r.randrange(3) == 0:
        digits = digits[: r.randrange(1, 17)].ljust(17, "0")
    if r.randrange(4) == 0:
        digits = digits[::-1]
    e = r.choice((r.randrange(1000), r.randrange(30), r.randrange(20)))
    w0 = r.getrandbits(2) << 30 | int("%03d" % e, 16) << 16 | int(digits[0])
    k = r.randrange(30)
    if k == 0:
        w0 |= 0x7FFF0000
    elif k == 1:
        return [w0 | 0x7FFF0000, r.choice((0, 0x80000000)), 0]
    elif k == 2:
        return [w0 & ~15, 0, 0]
    return [w0, int(digits[1:9], 16), int(digits[9:], 16)]


def arithmetic(r, name):
    op = DYADIC.get(name, MONADIC.get(name))
    fpcr, fpsr = modes(r)
    dst = reg(r)
    if r.randrange(5) == 0:
        fmt, w = memory(r)
        return (name, 0x4000 | fmt << 10 | r.randrange(8) << 7 | op, fpcr, fpsr, dst, w)
    src = reg(r, (dst[0] >> 16) & 0x7FFF)
    k = r.randrange(16)
    if k == 0:
        src = [dst[0] ^ r.getrandbits(1) << 31, dst[1], dst[2]]
    elif k == 1:
        src = [dst[0] ^ r.getrandbits(1) << 31, dst[1], (dst[2] + r.choice((1, -1))) & 0xFFFFFFFF]
    if name in ("mod", "rem") and r.randrange(8):
        e = (src[0] >> 16) & 0x7FFF
        e = min(max(((dst[0] >> 16) & 0x7FFF) - r.randrange(-3, 90), 0), 0x7FFE)
        src[0] = (src[0] & 0x80000000) | e << 16
        if r.randrange(6) == 0:  # a remainder of a half
            src[1:] = [0x80000000, 0]
    if name == "scale" and r.randrange(8):
        src = to_x(num(r.getrandbits(1), r.getrandbits(r.choice((4, 9, 15, 17))) * 4
                       + r.randrange(4), -2))
    a = r.randrange(8)
    b = a if r.randrange(6) == 0 else r.randrange(8)
    return (name, a << 10 | b << 7 | op, fpcr, fpsr, dst, src)


def stores(r, name):
    fmt = "LSXPWDBQ".index(name[-1])
    fpcr, fpsr = modes(r)
    src = reg(r)
    k = r.randrange(6)
    if fmt in (0, 4, 6) and k:
        bits = {0: 32, 4: 16, 6: 8}[fmt]
        src[0] = (src[0] & 0x80000000) | (16383 + r.randrange(-3, bits + 1)) << 16
        if k == 1:  # the ends of the integers, by quarters
            v = (1 << (bits + 1)) + r.randrange(-6, 7)
            src = to_x(num(src[0] >> 31, v, -2))
    n = r.randrange(8)
    low = 0
    if fmt == 3:
        low = r.randrange(128)
    elif fmt == 7:
        low = r.randrange(8) << 4
    k = r.choice((r.getrandbits(32), r.randrange(1, 18)))
    if fmt == 3 and r.randrange(3):
        low = r.randrange(1, 18)
    if fmt in (3, 7) and r.randrange(3) == 0:  # few digits, so exact and tied
        src = to_x(num(r.getrandbits(1), r.getrandbits(r.choice((3, 10, 30))) | 1,
                       r.randrange(-8, 60)))
    return (name, 0x6000 | fmt << 10 | n << 7 | low, fpcr, fpsr, src, [0, 0, 0], k)


def functions(r, name):
    fpcr, fpsr = modes(r)
    src = reg(r)
    e = (src[0] >> 16) & 0x7FFF
    if e != 0x7FFF and (src[1] | src[2]):
        big = {"etox": 15, "twotox": 15, "tentox": 13, "sinh": 15, "cosh": 15,
               "etoxm1": 15, "sin": 60, "cos": 60, "tan": 60, "sincos": 60,
               "asin": 1, "acos": 1, "atanh": 1, "tanh": 8, "atan": 70}.get(name)
        k = r.randrange(20)
        low = -70 if k < 5 else -10
        if big is None:
            big = 16000 if k == 0 else 20
        if k == 1 and name not in ("sin", "cos", "tan", "sincos"):
            big = 100
        exp = r.randrange(low, big)
        if k == 2:
            exp = -r.randrange(60, 130)
        elif k == 3 and r.randrange(10) == 0:
            exp = -r.randrange(1000, 16383)
        src[0] = (src[0] & 0x80000000) | (16383 + exp) << 16
    if name in ("logn", "log10", "log2") and r.randrange(12):
        src[0] &= 0x7FFFFFFF
    if name in ("lognp1", "atanh", "asin", "acos") and r.randrange(6) == 0:
        src = to_x(num(r.getrandbits(1), (1 << 63) + r.choice((0, 0, -1, 1, -9)), -63))
    if r.randrange(8) == 0:  # an integer, which some functions are exact at
        src = to_x(num(r.getrandbits(1) if name[0] != "l" else 0,
                       r.randrange(1, 70), 0))
    elif r.randrange(8) == 0:
        # few bits, and small: the next term of the series is then right behind
        # the last bit there is, or has gone against another
        src = to_x(num(r.getrandbits(1), (1 << 24) + r.randrange(1 << r.randrange(1, 24)),
                       -24 - r.randrange(20, 62)))
    elif name == "twotox" and r.randrange(8) == 0:
        # past an exponent of 15 bits, and not of 17
        src = to_x(num(r.getrandbits(1), r.randrange(30000 << 16, 42000 << 16), -16))
    if name in ("log2", "log10") and r.randrange(6) == 0:
        n = r.randrange(27)
        src = to_x(num(0, 10 ** n if name == "log10" else 1, 0 if name == "log10" else n - 13))
    op = FUNCTIONS.get(name, 0x30)
    a = r.randrange(8)
    if name == "sincos":
        op |= r.randrange(8)
    return (name, a << 10 | r.randrange(8) << 7 | op, fpcr, fpsr, reg(r), src)


def constants(r, name):
    fpcr, fpsr = modes(r)
    off = r.choice((0, 0xB, 0xC, 0xD, 0xE, 0xF, *range(0x30, 0x40)))
    return (name, 0x5C00 | r.randrange(8) << 7 | off, fpcr, fpsr, reg(r), [0, 0, 0])


def run_constant(case):
    _, cmd, fpcr, fpsr = case[:4]
    off = cmd & 0x7F
    mode = (fpcr >> 4) & 3
    mpmath.mp.prec = 400
    if off in ROM:
        v = num(0, *ROM[off][:2]), ROM[off][2]
    elif off >= 0x32:
        v = num(0, 10 ** (0 if off == 0x32 else 1 << (off - 0x33)), 0), False
    else:
        v = exactly(CONSTANTS[off]())
    # "rounds the mantissa to the precision", and "OVFL Cleared"
    v, exc = rounded(v[0], v[1], (precision(fpcr)[0], *X[1:]), mode)
    fpsr = (fpsr & 0x00FF00F8) | exc | accrued(exc) | codes(v)
    return to_x(v), fpsr, None, int(vector(exc, fpcr) != 0), 0, None


def group(name):
    """The two functions of a group's name: make a case, and answer it."""
    if name.startswith("store."):
        return stores, run_store
    if name == "constant":
        return constants, run_constant
    if name in FUNCTIONS or name == "sincos":
        return functions, run_general
    return arithmetic, run_general


def line(case):
    words = [case[1], case[2], case[3], *case[4], *case[5], *case[6:]]
    return " ".join("%x" % w for w in words)


def work(job):
    tool, name, seed, count, show = job
    r = random.Random("%s %d" % (name, seed))
    make, answer = group(name)
    cases = [make(r, name) for _ in range(count)]
    p = subprocess.run([tool], input="\n".join(map(line, cases)) + "\n",
                       capture_output=True, text=True, check=False)
    lines = p.stdout.splitlines()
    if p.returncode != 0 or len(lines) != count:
        return name, count, count, ["%s: %d lines of %d, exit %d: %s" % (
            name, len(lines), count, p.returncode, p.stderr[-600:])]
    differ, shown = 0, []
    for case, text in zip(cases, lines):
        f = text.split()
        out, fpsr, special, pending, vec, cos = answer(case)
        want = ["%08x" % w for w in out] + ["%08x" % fpsr] + \
            (["%08x" % w if w is not None else g
              for w, g in zip(special, f[4:7])] if special else f[4:7]) + \
            [str(pending), str(vec)]
        if len(f) > 9:
            want += ["%08x" % w for w in cos] if cos else f[9:]
        if want != f:
            differ += 1
            if len(shown) < show:
                shown.append("%s: %s\n   is %s\n  not %s" % (
                    name, line(case), text, " ".join(want)))
    return name, count, differ, shown


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("tool")
    ap.add_argument("--count", type=int, default=20000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--only")
    ap.add_argument("--show", type=int, default=3)
    ap.add_argument("--need-mpmath", action="store_true")
    a = ap.parse_args()
    if mpmath is None and a.need_mpmath:
        print("no mpmath: skipped")
        return 77
    names = list(DYADIC) + list(MONADIC) + ["store." + c for c in "LSXPWDBQ"]
    slow = list(FUNCTIONS) + ["sincos", "constant"] if mpmath else []
    if not mpmath:
        print("no mpmath: the functions were not asked")
    if a.only:
        names = [n for n in names if n in a.only.split(",")]
        slow = [n for n in slow if n in a.only.split(",")]
    jobs = []
    for n in names + slow:
        count = a.count // 8 if n in slow else a.count
        part = 500 if n in slow else 5000
        for i in range(0, count, part):
            jobs.append((a.tool, n, a.seed * 100000 + i, min(part, count - i), a.show))
    jobs.sort(key=lambda j: j[1] not in slow)
    total = {n: [0, 0] for n in names + slow}
    shown = {n: 0 for n in total}
    with multiprocessing.Pool(a.jobs) as pool:
        for name, count, differ, lines in pool.imap_unordered(work, jobs):
            total[name][0] += count
            total[name][1] += differ
            for text in lines[: a.show - shown[name]]:
                print(text)
                shown[name] += 1
    bad = 0
    for name, (count, differ) in total.items():
        print("%-9s %7d same %5d differ" % (name, count - differ, differ))
        bad += differ
    asked = sum(c for c, _ in total.values())
    print("m68k-fpu: %d cases, %d differ" % (asked, bad))
    return 1 if bad or not asked else 0


if __name__ == "__main__":
    sys.exit(main())
