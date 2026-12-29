#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""spe2.py - SPE 2.1 against its manual's own pseudo-code, three ways.

    tests/ppc-check/spe2.py --emu build/x/emu-host [--mode b,v,bl] [--seed N]
                            [--each N] [--only REGEX] [--cache FILE]

Every instruction that the "Signal Processing Engine Auxiliary Processing
Unit 2 Programming Interface Manual" has a page for -- the SPE1's too,
whose pages are there again -- N times each, on spe.py's harness: five
64-bit registers, the accumulator, SPEFSCR and CR set, the instruction,
all of them printed. The interpreter and the JIT must print the same, and
both what spe2pim.py makes of the page.

The emulator is one built with -DPPC_SPE2=ON. The assembler is binutils',
so an encoding is a third party's; the decoding of what is no instruction
is check.py's to ask. What faults is not asked here, where an exception
ends the image: test_ppc_spe2.c has the alignment and the reserved modes.

`v` is the same words among VLE's, and `bl` has half the loads and stores go through a little-endian page, where
each element is reversed in its own width.

Exit 77 without pdftohtml, which reads the manual.
"""

import argparse
import os
import random
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import cases    # noqa: E402  the harness: vectors, trap report, puthex
import spe      # noqa: E402  its SPE half: set64, the dump, the runner
import spe2pim  # noqa: E402  the manual

M32, M64 = spe.M32, spe.M64
REGS = spe.REGS
IMPL = 0xFF7EFF7F       # SPEFSCR's bits, RM among them
RAM, LE = 0x80000000, cases.LE_ALIAS
WINDOW = 64             # bytes at buf that the loads and stores share
# No word of its own: a second name of evrndwh.
NO_WORD = {"evrnd"}


def lanes(rng, w):
    """64 bits of w-bit elements, the ones that arithmetic turns on."""
    top = 1 << (w - 1)
    kind = rng.randrange(4)
    v = 0
    for _ in range(64 // w):
        if kind == 0:
            x = rng.choice([0, 1, 2, top - 1, top, top + 1, 2 * top - 1, 2 * top - 2,
                            top >> 1, 3 * (top >> 1)])
        elif kind == 1:
            x = rng.randrange(-3, 4)
        elif kind == 2:                 # a tie: half a unit of the upper half,
            x = rng.getrandbits(w // 2) << (w // 2) | 1 << (w // 2 - 1)
            x += rng.choice([0, 0, 0, 1, -1])           # or one from it
        else:
            x = rng.getrandbits(w)
        v = v << w | (x & (2 * top - 1))
    return v


def value(rng):
    return rng.getrandbits(64) if rng.random() < 0.3 else \
        lanes(rng, rng.choice([8, 16, 32, 32, 64]))


def related(rng, a):
    """A second operand that a random one never is: some of its bytes or
    halves the first's, its negative, counts that a shift takes."""
    k = rng.randrange(5)
    w = rng.choice([8, 16, 32, 64])
    if k == 0:
        keep = 0
        for _ in range(64 // w):
            keep = keep << w | ((1 << w) - 1 if rng.random() < 0.7 else 0)
        return (a & keep) | (value(rng) & ~keep & M64)
    if k == 1:
        return sum((-(a >> i) & ((1 << w) - 1)) << i for i in range(0, 64, w))
    if k == 2:
        return sum(rng.randrange(0, 72) % (1 << w) << i for i in range(0, 64, w))
    if k == 3:
        return rng.choice([0, M64, 0x8000800080008000, 0x8000000080000000,
                           0x8080808080808080, 0x8000000000000000])
    return value(rng)


class St(spe.St):
    def __init__(self, rng):
        spe.St.__init__(self, rng)
        a = value(rng)
        for n in REGS:
            self.r[n] = value(rng) if rng.random() < 0.4 else related(rng, a)
        if rng.random() < 0.06:         # each element of each the lowest: two
            w = rng.choice([8, 16, 32, 64])             # products pass 2^63
            for n in REGS:
                self.r[n] = sum(1 << (i + w - 1) for i in range(0, 64, w))
        self.acc = lanes(rng, rng.choice([16, 32, 64]))
        if rng.random() < 0.5:
            self.f ^= spe2pim.RM
        self.f &= IMPL


# How an immediate is written, and how far it goes: (first, past the last)
RANGES = [
    (r"evsplatf?i", None),            # signed, five bits
    (r"evxtrd$", (1, 8)), (r"ev(ins|xtr)b$", (0, 8)), (r"ev(ins|xtr)h$", (0, 4)),
    (r"evsplatb$", (0, 8)), (r"evsplath$", (0, 4)), (r"evclr", (0, 16)),
    (r"ev(sloi|sroi[us])$", (0, 8)), (r"ev(sl|rl)bi$|evsrbi[us]$", (0, 8)),
    (r"ev(sl|rl)hi$|evsrhi[us]$", (0, 16)),
]


def immediate(rng, name):
    """(the field, what the assembler is given)"""
    for r, k in RANGES:
        if re.match(r, name):
            if k is None:
                x = rng.randrange(-16, 16)
                return x & 31, x
            x = rng.randrange(*k)
            return x, x
    x = rng.choice([0, 1, 31, 16, rng.randrange(32)])
    return x, x


def arithmetic(rng, st, insn, rc):
    args, text = [], []
    if insn.name == "circinc":          # an index "must be positive"
        for n in REGS:
            st.r[n] &= ~(1 << 31)
            if rng.random() < 0.7:      # inside its buffer, or at the end
                last = (st.r[n] >> 32) & 0xFFFF
                st.r[n] = st.r[n] >> 32 << 32 | \
                    max(0, last - rng.choice([0, 0, 1, 7, last]))
    if insn.name == "evmaxmagws" and rng.random() < 0.7:
        # of two magnitudes that are one, the positive: x against -x
        x = lanes(rng, 32)
        for n in REGS:
            st.r[n] = x if rng.random() < 0.5 else \
                (-(x >> 32) & M32) << 32 | (-x & M32)
    if insn.name.startswith("evdiv") and rng.random() < 0.7:
        # the lowest by -1, by 0 and by itself, and what is just inside:
        # of the width that it divides, and each pair in either order
        w = 32 if "w" in insn.name[5:] else 64
        x = rng.getrandbits(w)
        some = [0, 1, M64, 1 << (w - 1), (1 << (w - 1)) - 1, (1 << (w - 1)) + 1,
                x, -x, x + 1, 1 - x]
        for n in REGS:
            st.r[n] = sum((rng.choice(some) & ((1 << w) - 1)) << i
                          for i in range(0, 64, w))
        if rng.random() < 0.3:          # and that one quotient, for certain
            for n in REGS:
                st.r[n] = sum(1 << (i + w - 1) for i in range(0, 64, w)) if n & 1 else M64
    if re.match(r"ev(sl|sr|rl)", insn.name) and rng.random() < 0.6:
        # by the element's own width, by one less and one more, and past it
        w = {"b": 8, "h": 16}.get(insn.name.rstrip("us")[-1], 64)
        for n in rng.sample(REGS, 3):
            st.r[n] = sum((rng.choice([0, 1, w - 1, w, w, w + 1, 2 * w - 1]) |
                           (rng.getrandbits(w) & -2 * w)) % (1 << w) << i
                          for i in range(0, 64, w))
    if insn.name.startswith("evdotpw") and rng.random() < 0.4:
        # a product whose low half is half a unit, or near: b is that by
        # a's inverse; and the other pair is -1.0 by -1.0, or the same
        x, y = rng.getrandbits(32) | 1, rng.getrandbits(32) | 1
        t = rng.choice([1 << 30, 1 << 30, (1 << 30) + 1, (1 << 30) - 1]
                       if "c" in insn.name[7:] else
                       [1 << 14, 1 << 14, (1 << 14) + 1, (1 << 14) - 1])
        p, q = t * pow(x, -1, 1 << 32) & M32, t * pow(y, -1, 1 << 32) & M32
        if rng.random() < 0.6:
            y = q = 1 << 31
        two = [x << 32 | y, p << 32 | q]
        if rng.random() < 0.3:
            two = [y << 32 | x, q << 32 | p]
        for n in REGS:
            st.r[n] = two[n & 1] if rng.random() < 0.9 else two[1 - (n & 1)]
    regs = REGS if rng.random() < 0.7 else rng.sample(REGS, 2)
    for o in insn.ops:
        if o == "x":
            args.append(rng.randrange(8))
        elif o in insn.imm:
            f, t = immediate(rng, insn.name)
            args.append(f)
            text.append(str(t))
            continue
        elif insn.name.startswith("evlvs") and o == "a" and rng.random() < 0.3:
            args.append(0)              # the number, not the register
        else:
            args.append(rng.choice(regs))
        text.append(str(args[-1]))
    return args, ["%s%s %s" % (insn.name, "." if rc else "", ",".join(text))]


def size_of(insn):
    if re.match(r"ev(ld|std)", insn.name):
        return 8
    return {"b": 1, "h": 2, "w": 4}[re.match(r"ev(?:l|st)(.)", insn.name).group(1)]


def memory(rng, st, insn, base):
    """A load or a store within the window at `base`."""
    size = size_of(insn)
    # evldd and its like off a word are an alignment interrupt; nothing
    # else is (the e200z760n3's 6.2.10.2)
    word = size == 8 and insn.name[:5 + insn.name.startswith("evst")][-1] != "b"
    off = rng.randrange(0, WINDOW - size + 1)
    if word:
        off &= ~3
    if rng.random() < 0.3:
        off &= ~7
    ea = base + off
    d = rng.choice(REGS)
    a = rng.choice(REGS)
    up = bool(insn.second)
    if insn.mem:
        n = rng.randrange(1 if up else 0, 32)
        st.r[a] = st.r[a] & ~M32 | ((ea - n * size) & M32)
        return [d, n, a], ["%s %d,%d(%d)" % (insn.name, d, n * size, a)], (d, a)
    if not up and rng.random() < 0.15:  # rA = 0 is the number
        b = rng.choice(REGS)
        st.r[b] = st.r[b] & ~M32 | ea
        return [d, 0, b], ["%s %d,0,%d" % (insn.name, d, b)], (d, 0)
    b = rng.choice(REGS)
    if a == b:
        ea &= ~3 if word else ~1        # twice what the register holds
        st.r[a] = st.r[a] & ~M32 | (ea >> 1) | rng.randrange(2) << 31
        if up:
            st.r[a] &= 0x0FFFFFFFFFFFFFFF
        return [d, a, b], ["%s %d,%d,%d" % (insn.name, d, a, b)], (d, a)
    mode = rng.choice([0, 8, 8, 10]) if up else None
    if mode == 8:
        # a buffer of `last` + 1 bytes from a doubleword; an index inside
        # it, or at its edges, and an offset either way
        start = rng.randrange(0, off // 8 + 1) * 8
        index = off - start
        last = (index | 7) + 8 * rng.choice([0, 0, 1, rng.randrange(8000)])
        step = rng.choice([1, -1, 2, -2, 8, -8, index + 1, -index, -index - 1,
                           last - index, last - index + 1, rng.randrange(-128, 128)])
        step = max(-128, min(127, step))
        st.r[b] = st.r[b] & ~M32 | (base + start)
        st.r[a] = (mode << 28 | rng.getrandbits(4) << 24 | (step & 255) << 16 |
                   last) << 32 | index
        return [d, a, b], ["%s %d,%d,%d" % (insn.name, d, a, b)], (d, a)
    index = rng.choice([off, rng.getrandbits(32), rng.getrandbits(16)])
    st.r[a] = st.r[a] & ~M32 | index
    st.r[b] = st.r[b] & ~M32 | ((ea - index) & M32)
    if up:
        ctl = st.r[a] >> 32 & 0x0FFFFFFF
        if rng.random() < 0.7:          # a mask of ones, as a table's is
            ctl = ctl & ~0xFFFF | ((1 << rng.randrange(17)) - 1)
        st.r[a] = (mode << 28 | ctl) << 32 | index
    return [d, a, b], ["%s %d,%d,%d" % (insn.name, d, a, b)], (d, a)


class Memory:
    """The window, by the address it is asked at: big-endian, or through
    the little-endian page."""

    def __init__(self, rng):
        self.b = bytearray(rng.getrandbits(8) for _ in range(WINDOW))
        self.buf = None

    def at(self, ea, n):
        le = ea >> 28 == LE >> 28
        off = ea - (LE if le else self.buf)
        assert 0 <= off <= WINDOW - n, "%08x" % ea
        return le, off

    def get(self, ea, n):
        le, off = self.at(ea, n)
        return int.from_bytes(self.b[off:off + n], "little" if le else "big")

    def put(self, ea, n, v):
        le, off = self.at(ea, n)
        self.b[off:off + n] = v.to_bytes(n, "little" if le else "big")


def build(mode, seed, each, names, book, buf):
    rng = random.Random("%s %d" % (mode, seed))
    a = cases.Asm(mode)
    cases.harness_head(a)
    spe.spe_on(a)
    mem = Memory(rng)
    mem.buf = buf
    e = "e_" if a.v else ""
    for i in range(0, WINDOW, 4):
        a.li32(12, int.from_bytes(mem.b[i:i + 4], "big"))
        a.emit("%sstw 12,%d(11)" % (e, i))
    a.b("cases_start")
    spe.dump(a)
    a.out.append("cases_start:")
    want, info, skipped = [], [], 0
    order = [n for n in names for _ in range(each)]
    rng.shuffle(order)
    for name in order:
        insn, rc = book.insn[name.rstrip(".")], int(name.endswith("."))
        for _ in range(50):
            st = St(rng)
            after = []
            if insn.mem or insn.indexed():
                base = LE if a.le and rng.random() < 0.5 else buf
                args, lines, (d, ra) = memory(rng, st, insn, base)
            else:
                args, lines = arithmetic(rng, st, insn, rc)
            try:
                out, acc, f, field, access = insn.run(args, {0: 0, **st.r}, st.acc, st.f,
                                                      mem.get, rc)
                break
            except spe2pim.Undefined:
                skipped += 1
            except (spe2pim.PimError, spe2pim.Illegal) as x:
                sys.exit("%s, page %d: %r" % (lines[0], insn.page, x))
        else:
            sys.exit("%s: no operands that the page defines" % name)
        before = " ".join("%016x" % st.r[n] for n in REGS) + \
            " acc %016x spefscr %08x" % (st.acc, st.f)
        # Where rA of 0 is the number, the register holds something else,
        # and little: taken for the base it is still inside the window,
        # where far from it a block hands the whole to the interpreter.
        a.li32(0, rng.choice([1, 2, 4, 8, 8, 16]))
        for n in REGS:
            spe.set64(a, n, st.r[n])
        spe.set64(a, 13, st.acc)
        a.emit("evmra 13,13")
        a.li32(12, st.f)
        a.emit("mtspr %d,12" % spe.SPEFSCR_SPR)
        a.li32(12, st.cr)
        a.emit("mtcrf 255,12")
        a.li(12, 0)
        a.emit("mtspr 1,12")
        for n, v in out.items():
            st.r[n] = v
        for ea, n, v in access:
            if v is not None:
                mem.put(ea, n, v)
        if name.startswith("evst"):
            # what is in memory now: the words that it can have written
            first = mem.at(access[0][0], 1)[1] & ~3
            free = [n for n in REGS if n != ra]
            for i, n in enumerate(rng.sample(free, 3)):
                at = min(first + 4 * i, WINDOW - 4)
                after.append("%slwz %d,%d(11)" % (e, n, at))
                st.r[n] = st.r[n] & ~M32 | int.from_bytes(mem.b[at:at + 4], "big")
        for l in lines + after:
            a.emit(l)
        a.bl("spedump")
        st.acc, st.f = acc, f
        if field is not None:
            sh = 4 * (7 - args[0]) if "x" in insn.ops else 28
            st.cr = st.cr & ~(15 << sh) & M32 | field << sh
        want.append(st.line())
        info.append((name, "; ".join(lines + after), before))
    cases.harness_tail(a)
    return "\n".join(a.out) + "\n", want, info, skipped


def link(base, src, v):
    open(base + ".s", "w").write(src)
    open(base + ".ld", "w").write(cases.LDS)
    r = subprocess.run([cases.AS, "-a32", "-mbig", "-mvle" if v else "-me500", "-mspe",
                        "-mspe2", "-mefs2", "-many", "-o", base + ".o", base + ".s"],
                       stderr=subprocess.PIPE, universal_newlines=True)
    if r.returncode != 0:
        sys.exit("the assembler rejected the cases:\n" +
                 "\n".join(r.stderr.splitlines()[:12]))
    subprocess.run([cases.LD, "-m", "elf32ppc", "--build-id=none", "-T", base + ".ld",
                    "-o", base + ".elf", base + ".o"], check=True)
    nm = subprocess.run([cases.LD.replace("-ld", "-nm"), base + ".elf"], check=True,
                        stdout=subprocess.PIPE, universal_newlines=True).stdout
    return int(re.search(r"^(\w+) \w buf$", nm, re.M).group(1), 16)


def names_of(book, only):
    """Every page's, with a record form where the page has one."""
    out = []
    for n in sorted(book.insn):
        if n in NO_WORD or not re.search(only, n):
            continue
        out.append(n)
        if n.startswith("evset"):
            out.append(n + ".")
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--emu", required=True)
    ap.add_argument("--mode", default="b,v,bl")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--each", type=int, default=4)
    ap.add_argument("--only", default="")
    ap.add_argument("--cache", default=None)
    ap.add_argument("--out", default="/tmp/ppc-spe2")
    ap.add_argument("-v", "--verbose", type=int, default=6)
    a = ap.parse_args()
    if not shutil.which("pdftohtml") and not (a.cache and os.path.exists(a.cache)):
        print("SKIP: no pdftohtml to read the manual with")
        sys.exit(77)
    os.makedirs(a.out, exist_ok=True)
    book = spe2pim.load(a.cache)
    names = names_of(book, a.only)
    failed = False
    for mode in a.mode.split(","):
        base = os.path.join(a.out, "spe2-%s-%d" % (mode, a.seed))
        # The window's address is the link's, which the cases do not move:
        # every one of them sets its registers in as many instructions.
        buf = 0x80000000
        for _ in range(3):
            src, want, info, skipped = build(mode, a.seed, a.each, names, book, buf)
            at = link(base, src, mode[0] == "v")
            if at == buf:
                break
            buf = at
        else:
            sys.exit("mode %s: the window will not stay where it is" % mode)
        cap = 3000 * len(want) + 100000
        interp, raw_i = spe.run_emu(a.emu, base + ".elf", False, cap)
        jit, raw_j = spe.run_emu(a.emu, base + ".elf", True, cap)
        entries = re.search(r"blk entr\s+(\d+)", raw_j)
        wrong, apart, shown = {}, {}, set()
        for (name, text, before), w, li, lj in zip(info, want, interp, jit):
            got = [int(x, 16) for x in li.split()]
            bad = got != w
            if bad:
                wrong[name] = wrong.get(name, 0) + 1
            if li != lj:
                apart[name] = apart.get(name, 0) + 1
            if (bad or li != lj) and name not in shown and len(shown) < a.verbose:
                shown.add(name)
                print("  %s   (page %d)\n    before %s\n    interp %s\n    %s %s" % (
                    text, book.insn[name.rstrip(".")].page, before, li,
                    "manual" if bad else "jit   ",
                    " ".join("%08x" % x for x in w) if bad else lj))
        short = len(interp) != len(want) or len(jit) != len(want)
        ok = not (wrong or apart or short or not entries or int(entries.group(1)) == 0)
        print("mode %s seed %d: %d cases, %d instructions, %d drawn again; interpreter "
              "against the manual: %d wrong of %d instructions; the JIT against it: %d; "
              "%s block entries%s" % (
                  mode, a.seed, len(want), len(names), skipped, sum(wrong.values()),
                  len(wrong), sum(apart.values()), entries.group(1) if entries else "no",
                  "" if not short else "; RAN SHORT: interp %d lines, jit %d, at %s" % (
                      len(interp), len(jit), info[min(len(interp), len(jit),
                                                      len(info) - 1)][1])))
        if wrong:
            print("  wrong: " + " ".join("%s:%d" % x for x in sorted(wrong.items())))
        if apart:
            print("  apart: " + " ".join("%s:%d" % x for x in sorted(apart.items())))
        if short:
            for raw in (raw_i, raw_j):
                for l in [l for l in raw.splitlines() if "TRAP" in l or "emu:" in l][:4]:
                    print("    " + l)
        failed |= not ok
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
