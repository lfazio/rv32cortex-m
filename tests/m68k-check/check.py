#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The 68000 decoder against binutils, over every operation word.

    check.py M68K-DIS [--objdump m68k-linux-gnu-objdump] [--rounds N]

Each of the 65,536 operation words is put in a five-word slot with four
random extension words, objdump disassembles the lot for a plain 68000,
and m68k-dis must print the same text -- which holds the instruction, its
size, both addressing modes and every extension word's use -- and give
the length objdump took.

The extension words are one-word instructions of their own, so that what
an instruction leaves unread is disassembled alone and the next slot is
met on its boundary.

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


def normal(t):
    """An index displacement is printed as 64 bits of hex; print it as the
    number it is."""
    def disp(m):
        v = int(m.group(2), 16)
        if v >= 1 << 63:
            v -= 1 << 64
        return "%s@(%d," % (m.group(1), v)
    return re.sub(r"(%(?:a[0-7]|fp|sp))@\((?!0x)([0-9a-f]+),", disp, t.strip())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dis")
    ap.add_argument("--objdump", default="m68k-linux-gnu-objdump")
    ap.add_argument("--rounds", type=int, default=2)
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args()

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
