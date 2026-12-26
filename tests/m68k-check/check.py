#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The 68000 decoder against binutils, over every operation word.

    check.py M68K-DIS [--objdump m68k-linux-gnu-objdump] [--rounds N]
             [--cpu 68000|68020|68030|68040]

Each of the 65,536 operation words is put in a five-word slot with four
random extension words, objdump disassembles the lot for a plain 68000,
and m68k-dis must print the same text -- which holds the instruction, its
size, both addressing modes and every extension word's use -- and give
the length objdump took.

The extension words are one-word instructions of their own, so that what
an instruction leaves unread is disassembled alone and the next slot is
met on its boundary.

For a 68020, a 68030 and a 68040 the slot is longer. Its first extension word is one
the instruction can have (`second`: a bit field's, a multiply's, a command
of the coprocessor's); each one after it can be an index's, of either
format; and twelve words that are instructions alone end it, so that
whatever the words before them were read as is over by the next slot.

What is not the same, each with its reason, is in `permitted`; anything
else is an error, and so is a run that compared nothing.
"""

import argparse
import random
import re
import struct
import subprocess
import sys

SLOT = 5


def one_word():
    """Values that are one-word instructions, in two kinds: any, and those
    an index extension word may be on a 68000 (bits 10:8 clear -- a scale
    or a full extension word is the 68020's, and objdump decodes it so)."""
    ones = [0x4E71, 0x4E71]
    ones += [0x7000 | (r << 9) | v for r in range(8) for v in range(0, 256, 5)]
    ones += [(line << 12) | (r << 9) | (s << 6) | n
             for line in (8, 9, 0xB, 0xC, 0xD) for r in range(8)
             for s in range(3) for n in range(8)]
    return ones, [w for w in ones if w & 0x0700 == 0]


def permitted(op, theirs):
    """Where objdump is not the 68000, and what the 68000 is."""
    if op >> 12 == 0xF:
        return ".short 0x%04x" % op      # coprocessors, from the 68020 on
    if op == 0x4AFD:
        return ".short 0x4afd"           # SWBEG, a data word of a compiler's
    if op & 0xF1F8 == 0x5108:
        return ".short 0x%04x" % op      # SUBQ.B on an address register: the
                                         # PRM refuses it as it does ADDQ.B
    return None


INDEX_HOW = [0, 1, 2, 3, 5, 6, 7]       # with an index; without, the first four
SLOT_LATER, TAIL = 24, 12
FP_OPS = [n for n in range(0x3B)
          if n not in (5, 7, 0xB, 0x13, 0x17, 0x1B, *range(0x29, 0x30), 0x39)]
CONTROLS = [0, 1, 2, 0x800, 0x801, 0x802, 0x803, 0x804]
# the 68040's: results rounded to one format, and the unit's own registers
FP_OPS_040 = FP_OPS + [0x40 + n for n in (0, 1, 4, 5, 0x18, 0x1A, 0x1C, 0x1E, 0x20, 0x22, 0x23,
                                          0x24, 0x26, 0x27, 0x28, 0x2C)]
CONTROLS_040 = [*range(8), 0x800, 0x801, *range(0x803, 0x808)]


def index_word(r):
    """An index's extension word that no manual reserves."""
    reg = r.getrandbits(5) << 11 | r.randrange(4) << 9
    if r.random() < 0.4:
        return reg | r.getrandbits(8)
    base = r.randrange(2) << 7
    if r.random() < 0.3:
        return reg | 0x140 | base | r.randrange(1, 4) << 4 | r.randrange(4)
    return reg | 0x100 | base | r.randrange(1, 4) << 4 | r.choice(INDEX_HOW)


def second(op, r, cpu):
    """The word after the operation word, where that says what it can be."""
    fp_ops, controls = (FP_OPS_040, CONTROLS_040) if cpu == "68040" else (FP_OPS, CONTROLS)
    line, reg = op >> 12, r.getrandbits(4) << 12
    d3 = lambda: r.randrange(8)
    if line == 0:
        if op & 0xF9C0 == 0x00C0 or op & 0xFF00 == 0x0E00 and op & 0xC0 != 0xC0:
            return reg | r.randrange(2) << 11
        if op & 0xF9C0 == 0x08C0 and op & 0x0600:
            return (reg if op & 0x3F == 0x3C else 0) | d3() << 6 | d3()
    if op & 0xFF80 == 0x4C00:
        wide = r.randrange(2) << 10
        low = d3() if wide or op & 0x40 else 0
        return d3() << 12 | r.randrange(2) << 11 | wide | low
    if op & 0xFFFE == 0x4E7A:
        return reg | r.choice(controls)
    if op & 0xF8C0 == 0xE8C0:
        off = r.choice([r.randrange(32), 32 | d3()])
        width = r.choice([r.randrange(32), 32 | d3()])
        to = d3() << 12 if (op >> 8) & 7 in (1, 3, 5, 7) else 0
        return to | off << 6 | width
    if op & 0xFFF8 == 0xF620 and cpu == "68040":
        return 0x8000 | d3() << 12
    if op & 0xFFC0 == 0xF000:
        fc = r.choice([0, 1, 8 | d3(), 16 | d3()])
        rw = r.randrange(2) << 9
        return r.choice([
            0x0800 | r.randrange(2) << 10 | r.choice([0, 0x100, 0x200]),
            0x2000 | rw | fc, 0x2400, 0x3000 | r.randrange(8) << 5 | fc,
            0x3800 | r.randrange(8) << 5 | fc,
            0x4000 | r.choice([0, 0x800, 0xC00]) | r.choice([0, 0x100, 0x200]),
            0x6000 | rw, 0x8000 | r.randrange(8) << 10 | rw | fc,
            0x8100 | r.randrange(1, 8) << 10 | rw | r.randrange(8) << 5 | fc])
    if op & 0xFFC0 == 0xF200:
        k = r.randrange(8)
        if k == 0:
            return d3() << 10 | d3() << 7 | r.choice(fp_ops)
        if k == 1:
            return 0x5C00 | d3() << 7 | r.randrange(128)
        if k < 4:
            return 0x4000 | r.randrange(7) << 10 | d3() << 7 | r.choice(fp_ops)
        if k == 4:
            f = r.randrange(8)
            low = r.randrange(128) if f == 3 else d3() << 4 if f == 7 else 0
            return 0x6000 | f << 10 | d3() << 7 | low
        if k == 5:
            return 0x8000 | r.randrange(2) << 13 | r.randrange(1, 8) << 10
        out = r.randrange(2) << 13
        if r.random() < 0.3:
            return 0xC800 | out | 0x1000 * (op & 0x38 != 0x20) | d3() << 4
        return 0xC000 | out | 0x1000 * (op & 0x38 != 0x20) | r.randrange(1, 256)
    if op & 0xFFC0 == 0xF240:
        return r.randrange(32)
    return index_word(r)


def later_permitted(cpu, words, theirs):
    """Where objdump is not the processor: its text and length for
    ours, or None. An exception is a class, never a word."""
    op, cmd = words[0], words[1]
    short = (".short 0x%04x" % op, 1)
    if op >> 12 == 0xF:
        cp, kind, ea = (op >> 9) & 7, (op >> 6) & 7, op & 0x3F
        if cpu == "68040" and cp in (2, 3):
            return None                  # its own; the rest of them is nobody's
        if cp != 1 and not (cp == 0 and kind == 0 and cpu == "68030"):
            return short                 # a 68851's, and the 68040's
        if cp == 0:
            if ea == 0 and cmd in (0x2400,) or cmd & 0xFC00 == 0x3000 and ea == 0:
                return None
            mode = ea >> 3
            if cmd == 0x2400 or cmd & 0xFC00 == 0x3000 or \
                    mode in (0, 1, 3, 4) or ea > 0x39:
                return "any"             # an operand the MMU refuses: F-line
            return None
        if kind == 0 and cmd >> 13 > 3:
            return "ea"                  # which modes a register list may have
        if kind == 0 and cmd >> 13 == 2 and ea < 8 and (cmd >> 10) & 7 in (2, 3, 5):
            return short                 # more than a data register holds
        if op in (0xF27A, 0xF27B):
            return theirs, op - 0xF277   # it prints the operand, not counted
    if op == 0x4AFD:
        return short                     # SWBEG, a data word of a compiler's
    if op & 0xF1F8 == 0x5108:
        return short                     # SUBQ.B of an address register
    if op & 0xFFC0 == 0x06C0:
        return short                     # CALLM and RTM, the 68020's alone,
                                         # are illegal instructions here
    return None


def constants(t, words):
    """objdump prints a constant of the coprocessor's as the number it is, and
    a long one of three registers' as its first long word: print the words."""
    if re.match(r"f\w+[sdxp] #0e", t):
        n = {"s": 2, "d": 4, "x": 6, "p": 6}[t.split(" ")[0][-1]]
        return re.sub(r"#0e[^,]*", "#0x" + "".join("%04x" % w for w in words[2:2 + n]), t)
    return t


def later_normal(t, op):
    """A displacement of the full format, and one before an index, is hex
    with no sign of it: print it as the number it is. One pass, each looked at
    where it stands: %a0@(12) alone is decimal where the mode is (d16,An) and
    hex where it is an index's with nothing but that."""
    source = (op >> 3) & 7
    dest = (op >> 6) & 7 if op >> 12 in (1, 2, 3) else source

    def number(m):
        before, after = t[:m.start()], t[m.end():]
        second_operand = "," in re.sub(r"\([^()]*\)", "", before)
        if re.search(r"(%(?!zpc)\w+)$", before) and after.startswith(")") and \
                not after.startswith(")@(") and \
                (dest if second_operand else source) != 6:
            return m.group(0)
        v = int(m.group(1), 16)
        return "@(%d" % (v - (1 << 64) if v >> 63 else v - (1 << 32) if v >> 31 else v)
    return re.sub(r"@\((?!0x)([0-9a-f]+)(?=[,)])", number, t)


def normal(t):
    """An index displacement is printed as 64 bits of hex; print it as the
    number it is."""
    def disp(m):
        v = int(m.group(2), 16)
        if v >= 1 << 63:
            v -= 1 << 64
        return "%s@(%d," % (m.group(1), v)
    return re.sub(r"(%(?:a[0-7]|fp|sp))@\((?!0x)([0-9a-f]+),", disp, t.strip())


def listing(a, image, path, machine):
    """objdump's text at each address, and the length it took."""
    with open(path, "wb") as f:
        f.write(image)
    r = subprocess.run([a.objdump, "-D", "-w", "-b", "binary", "-m", machine,
                        "--no-show-raw-insn", path],
                       capture_output=True, text=True, check=True)
    theirs, order = {}, []
    for line in r.stdout.splitlines():
        m = re.match(r"\s*([0-9a-f]+):\t(.*)", line)
        if m:
            theirs[int(m.group(1), 16)] = m.group(2)
            order.append(int(m.group(1), 16))
    return theirs, {at: (nxt - at) // 2
                    for at, nxt in zip(order, order[1:] + [len(image)])}


def later(a):
    r = random.Random(a.seed)
    ones, _ = one_word()
    compared = wrong = legal = allowed = 0
    seen = set()
    for turn in range(a.rounds):
        slots = [[op, second(op, r, a.cpu)] + [index_word(r) for _ in range(SLOT_LATER - TAIL - 2)] +
                 [r.choice(ones) for _ in range(TAIL)] for op in range(65536)]
        image = b"".join(struct.pack(">%dH" % SLOT_LATER, *s) for s in slots)
        theirs, length = listing(a, image, "%s.%s.%d" % (a.dis, a.cpu, a.seed),
                                 "m68k:" + a.cpu)
        ask = "".join("%x %s\n" % (i * SLOT_LATER * 2, " ".join("%04x" % w for w in s[:12]))
                      for i, s in enumerate(slots))
        ours = subprocess.run([a.dis, a.cpu], input=ask, capture_output=True, text=True,
                              check=True).stdout.splitlines()
        if len(ours) != 65536:
            sys.exit("m68k-check: %d answers for 65536 questions" % len(ours))
        for op in range(65536):
            at, words = op * SLOT_LATER * 2, slots[op]
            n, text = ours[op].split("\t", 1)
            if at not in theirs:
                sys.exit("m68k-check: objdump ran past slot %04x" % op)
            want = later_normal(constants(theirs[at].strip(), words), op)
            want_n = length[at]
            other = later_permitted(a.cpu, words, want)
            if other is not None:
                allowed += 1
                if isinstance(other, str):
                    continue
                want, want_n = other
            compared += 1
            legal += not text.startswith(".short")
            if not text.startswith(".short"):
                seen.add(text.split(" ")[0])
            if text != want or int(n) != want_n:
                wrong += 1
                if wrong <= 40:
                    print("%s: %s words `%s`, binutils %d words `%s`"
                          % (" ".join("%04x" % w for w in words[:max(int(n), want_n, 2)]),
                             n, text, want_n, want))
    print("m68k-check: %s, %d compared, %d of them instructions of %d names, %d different; "
          "%d where binutils is not the part" % (a.cpu, compared, legal, len(seen), wrong, allowed))
    return 1 if wrong or compared == 0 or legal == 0 else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dis")
    ap.add_argument("--objdump", default="m68k-linux-gnu-objdump")
    ap.add_argument("--rounds", type=int, default=2)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--cpu", default="68000", choices=["68000", "68020", "68030", "68040"])
    a = ap.parse_args()
    if a.cpu != "68000":
        return later(a)

    rng = random.Random(a.seed)
    any_, index = one_word()
    compared = wrong = 0
    allowed = set()
    legal = 0
    for _ in range(a.rounds):
        slots = []
        for op in range(65536):
            # an index word can be any of the four: draw them all so for
            # the operation words that may have one, as often as not
            pool = index if rng.random() < 0.7 else any_
            mode, reg = (op >> 3) & 7, op & 7
            dmode, dreg = (op >> 6) & 7, (op >> 9) & 7
            indexed = mode == 6 or (mode == 7 and reg == 3) or \
                (op >> 12 in (1, 2, 3) and dmode == 6)
            pool = index if indexed else pool
            slots.append([op] + [rng.choice(pool) for _ in range(SLOT - 1)])
        image = b"".join(struct.pack(">5H", *s) for s in slots)
        path = a.dis + ".slots.%d" % a.seed
        with open(path, "wb") as f:
            f.write(image)
        r = subprocess.run([a.objdump, "-D", "-b", "binary", "-m", "m68k:68000",
                            "--no-show-raw-insn", path],
                           capture_output=True, text=True, check=True)
        theirs, order = {}, []
        for line in r.stdout.splitlines():
            m = re.match(r"\s*([0-9a-f]+):\t(.*)", line)
            if m:
                theirs[int(m.group(1), 16)] = m.group(2)
                order.append(int(m.group(1), 16))
        length = {at: (nxt - at) // 2
                  for at, nxt in zip(order, order[1:] + [len(image)])}
        ask = "".join("%x %s\n" % (i * SLOT * 2, " ".join("%04x" % w for w in s))
                      for i, s in enumerate(slots))
        ours = subprocess.run([a.dis], input=ask, capture_output=True, text=True,
                              check=True).stdout.splitlines()
        if len(ours) != 65536:
            sys.exit("m68k-check: %d answers for 65536 questions" % len(ours))
        for op in range(65536):
            at = op * SLOT * 2
            n, text = ours[op].split("\t", 1)
            if at not in theirs:
                sys.exit("m68k-check: objdump ran past slot %04x" % op)
            want, want_n = normal(theirs[at]), length[at]
            other = permitted(op, want)
            if other is not None:
                want, want_n = other, 1
                allowed.add(op)
            compared += 1
            legal += not text.startswith(".short")
            if text != want or int(n) != want_n:
                wrong += 1
                if wrong <= 40:
                    print("%04x %s: %s words `%s`, binutils %d words `%s`"
                          % (op, " ".join("%04x" % w for w in slots[op][1:]), n,
                             text, want_n, want))
    print("m68k-check: %d compared, %d of them instructions, %d different; "
          "%d operation words by the 68000's rule and not binutils'"
          % (compared, legal, wrong, len(allowed)))
    return 1 if wrong or compared == 0 or legal == 0 else 0


if __name__ == "__main__":
    sys.exit(main())
