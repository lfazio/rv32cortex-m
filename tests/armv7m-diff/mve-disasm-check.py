#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""mve-disasm-check.py - the MVE decoder and its text, against binutils.

    tests/armv7m-diff/mve-disasm-check.py build/host/armv7m-dis [--words 60]

For every encoding of scripts/mve-table.py, words with random fields are
disassembled by `armv7m-dis --v81`, the text is assembled, and the bytes
must be the ones it started from -- disasm-check.py's question, asked of
words nobody compiled. A word the assembler refuses (sp or pc where it is
UNPREDICTABLE, registers past q7) is counted, and its text compared with
objdump's mnemonic instead.

Then random words of the whole coprocessor space, most of them nothing:
the C decoder and the table's own `decode` must name the same operation,
or both none. That is what holds armv81m_decode.c to the table where a
mask and a value are not enough.
"""

import argparse
import collections
import importlib.util
import os
import random
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
HEAD = (".syntax unified\n.thumb\n.arch armv8.1-m.main\n"
        ".arch_extension mve.fp\n.arch_extension fp.dp\n")

spec = importlib.util.spec_from_file_location(
    "mve_table", os.path.join(ROOT, "scripts", "mve-table.py"))
mve = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mve)

VADD = 0xEF200842  # vadd.i32 q0, q0, q1: what fills a VPT block


def halves(w):
    return bytes([(w >> 16) & 255, w >> 24, w & 255, (w >> 8) & 255])


def ours(dis, words, tmp):
    """{index: text}; every word is at its own index, in one stream."""
    img = os.path.join(tmp, "w.bin")
    with open(img, "wb") as f:
        for w in words:
            f.write(halves(w))
    out = subprocess.run([dis, "--v81", img, "0x08000000"],
                         input="08000000 %x\n" % (0x08000000 + 4 * len(words)),
                         capture_output=True, text=True, check=True).stdout
    r = {}
    for line in out.splitlines():
        a, n, _, text = line.split("\t")
        if n == "4":
            r[(int(a, 16) - 0x08000000) // 4] = text
    return r


def assemble(lines, tmp):
    """(words, {index of a line refused: why})."""
    refused = {}
    src, obj, binf = (os.path.join(tmp, n) for n in ("a.s", "a.o", "a.bin"))
    while True:
        with open(src, "w") as f:
            f.write(HEAD)
            for i, t in enumerate(lines):
                f.write((".inst.w 0xf3af8000" if i in refused else t) + "\n")
        p = subprocess.run(["arm-none-eabi-as", src, "-o", obj],
                           capture_output=True, text=True)
        new = False
        for m in re.finditer(r":(\d+): (Error|Warning): (.*)", p.stderr):
            i = int(m.group(1)) - 1 - HEAD.count("\n")
            if m.group(2) == "Error" and i not in refused:
                refused[i] = m.group(3)
                new = True
        if p.returncode == 0:
            break
        if not new:
            sys.exit("the assembler says no more than this:\n" + p.stderr)
    subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", obj, binf],
                   check=True)
    b = open(binf, "rb").read()
    return ([(b[i + 1] << 24) | (b[i] << 16) | (b[i + 3] << 8) | b[i + 2]
             for i in range(0, len(b) - 3, 4)], refused)


def objdump(words, tmp):
    src, obj = os.path.join(tmp, "d.s"), os.path.join(tmp, "d.o")
    with open(src, "w") as f:
        f.write(HEAD + "".join(".inst.w 0x%08x\n" % w for w in words))
    subprocess.run(["arm-none-eabi-as", src, "-o", obj], check=True)
    out = subprocess.run(["arm-none-eabi-objdump", "-d", "-z", obj],
                         capture_output=True, text=True, check=True).stdout
    r = {}
    for line in out.splitlines():
        p = line.split("\t")
        if len(p) >= 3 and ":" in p[0]:
            r[int(p[0].strip(" :"), 16) // 4] = " ".join(p[2:]).split("@")[0].strip()
    return r


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("dis")
    ap.add_argument("--words", type=int, default=60)
    ap.add_argument("--random", type=int, default=60000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--limit", type=int, default=25)
    a = ap.parse_args()
    rnd = random.Random(a.seed)
    bad = []
    asked = agreed = refused_n = 0
    per_row = collections.Counter()

    with tempfile.TemporaryDirectory() as tmp:
        words, rows = [], []
        for i, r in enumerate(mve.TABLE):
            for _ in range(a.words):
                w = r.random(rnd)
                if mve.decode(w) is not r:
                    continue  # an earlier row's
                words.append(w)
                rows.append(i)
                if r.op in ("VCMP", "VCMPF", "VPST"):
                    m = ((w >> 22) & 1) << 3 | (w >> 13) & 7
                    n = 4 - next(k for k in range(4) if m >> k & 1) if m else 0
                    words += [VADD] * n
                    rows += [None] * n
        text = ours(a.dis, words, tmp)
        lines = [text.get(i, "?") for i in range(len(words))]
        back, refused = assemble(lines, tmp)
        theirs = objdump(words, tmp)
        again = objdump(back, tmp)
        for i, w in enumerate(words):
            if rows[i] is None:
                continue
            asked += 1
            if i in refused:
                refused_n += 1
                m0 = re.split(r"[ .]", lines[i])[0]
                m1 = re.split(r"[ .]", theirs.get(i, "?"))[0]
                # objdump prints a register past q7 for what it has
                # no better reading of, or nothing at all.
                if m0 != m1 and m1 and "illegal" not in theirs[i]:
                    bad.append((w, lines[i], theirs.get(i), refused[i]))
            elif back[i] == w or theirs.get(i) == again.get(i) or \
                    ("#-0" in lines[i] and back[i] == w | 1 << 23):
                agreed += 1
                per_row[rows[i]] += 1
            else:
                bad.append((w, lines[i], theirs.get(i), "%08x" % back[i]))
        # An encoding of which nothing was assembled has not been asked.
        for i, r in enumerate(mve.TABLE):
            if per_row[i] == 0:
                bad.append((r.value, "(row %d, %s: no word assembled)" % (i, r.op),
                            "", ""))

        # The decoder on words that are mostly nothing.
        words = []
        while len(words) < a.random:
            w = rnd.getrandbits(32)
            r = rnd.random()
            if r < 0.6:  # near a row: a few bits off
                w = rnd.choice(mve.TABLE).random(rnd)
                for _ in range(rnd.randrange(3)):
                    w ^= 1 << rnd.randrange(32)
            else:
                w = (w & 0x13FFFFFF) | 0xEC000000
            if (w >> 26) & 0x3B == 0x3B:
                words.append(w)
        text = ours(a.dis, words, tmp)
        hits = 0
        for i, w in enumerate(words):
            r = mve.decode(w)
            t = re.split(r"[ .]", text.get(i, "?"))[0]
            if r is None:
                if t.startswith("v") and re.search(r"\bq[0-7]\b", text[i]):
                    bad.append((w, text[i], "(the table: nothing)", ""))
                continue
            hits += 1
            name = re.split(r"[ .%]", r.fmt)[0] or "v"
            if not t.startswith(name):
                bad.append((w, text.get(i), "(the table: %s)" % r.fmt, ""))
    for b in bad[:a.limit]:
        print("%08x  ours %-40s %s  %s" % b)
    print("mve-disasm: %d words of %d encodings: %d assembled back, %d refused "
          "by the assembler; %d random words, %d of them MVE; %d wrong"
          % (asked, len(mve.TABLE), agreed, refused_n, len(words), hits, len(bad)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
