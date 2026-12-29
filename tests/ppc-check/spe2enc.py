#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""spe2enc.py - which words are SPE 2.1's, against binutils.

    tests/ppc-check/spe2enc.py --dis BUILD/ppc-dis [-v N]

Every extended opcode of primary opcode 4 (2,048), with every value of rB
(32: SPE 2.1 keeps opcodes there, and in rA) and several pairs of rA and
rD, disassembled by the decoder's own tool and by objdump with -Mspe2.
Whether a word is an instruction and which one it is must be the same,
but for the exceptions written down here, each with its reason, and so
must its operands be, as numbers.

spe2.py asks what the instructions do; it takes their words from the
assembler and cannot ask about the words that are none.
"""

import argparse
import collections
import os
import re
import subprocess
import sys
import tempfile

import check

# The names objdump prefers, and the same word's here.
ALIAS = {"evnot": "evnor", "evmr": "evor", "evsubw": "evsubfw", "evsubiw": "evsubifw",
         "evrndwh": "evrndw"}
# rA of 0 is an illegal form of every load and store that writes rA back
# (the interface manual's take_illegal_exception, on each of their pages).
UPDATE = re.compile(r"ev(ld|lw|lh|lb|st)\w*(u|mx)$")

PAIRS = [(5, 4), (4, 4), (0, 3), (3, 0), (31, 31), (12, 8), (1, 17), (18, 22), (24, 9)]
DUMP = "-Mspe2,spe,efs2,e500"


def objdump(words, tmp):
    src, obj = os.path.join(tmp, "a.s"), os.path.join(tmp, "a.o")
    with open(src, "w") as f:
        f.write("\t.text\n")
        for w in words:
            f.write("\t.long 0x%08x\n" % w)
    check.run([check.AS, "-a32", "-mbig", "-o", obj, src])
    out = {}
    for l in check.run([check.OBJDUMP, "-d", DUMP, obj]).stdout.splitlines():
        p = l.split("\t")
        m = re.match(r"\s*([0-9a-f]+):", p[0]) if len(p) >= 3 else None
        if m and not p[2].startswith("."):
            out[int(m.group(1), 16) // 4] = " ".join(p[2:]).strip()
    return [out.get(i) for i in range(len(words))]


def numbers(text):
    """An instruction's operands, a register's number 100 more: r5 is not 5."""
    p = text.split(None, 1)
    ops = p[1].split("<")[0] if len(p) > 1 else ""
    ops = re.sub(r"\b(?:r|cr)(\d+)\b", lambda m: str(100 + int(m.group(1))), ops)
    n = [int(x, 0) for x in re.findall(r"-?\b(?:0x[0-9a-f]+|\d+)\b", ops)]
    if p[0] in ("evnot", "evmr"):
        n.append(n[1])                  # rA is rB
    if p[0] in ("evsubw", "evsubiw"):
        n[1], n[2] = n[2], n[1]         # the two the other way round
    return n


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dis", required=True)
    ap.add_argument("-v", type=int, default=20)
    a = ap.parse_args()
    words = [(4 << 26) | (d << 21) | (r << 16) | (b << 11) | x
             for d, r in PAIRS for b in range(32) for x in range(2048)]
    ours = check.dis(a.dis, [(w, 4, "b", 0) for w in words])
    with tempfile.TemporaryDirectory() as tmp:
        theirs = []
        for c in range(0, len(words), 131072):
            theirs += objdump(words[c:c + 131072], tmp)
    n = collections.Counter()
    bad = collections.OrderedDict()
    for w, (t, f), o in zip(words, ours, theirs):
        m = None if t.startswith(".") else t.split()[0]
        whole = o
        o = o and o.split()[0]
        if o and o.startswith(("efs", "efd", "evfs")) or m and m.startswith(("efs", "evfs")):
            continue                    # the EFPU's, and check.py's to ask
        o = ALIAS.get(o, o)
        if m is None and o:
            if (check.spe_reserved(o, w) or o in check.SPE_NOT_HERE or
                    o == "evmar" and (w >> 11) & 0x3FF != 1):
                n["reserved"] += 1      # the core's manual has no such word
                continue
            if UPDATE.match(o) and (w >> 16) & 31 == 0:
                n["illegal"] += 1
                continue
        n["ours"] += m is not None
        n["objdump"] += o is not None
        if m != o:
            bad.setdefault((m, o), []).append(w)
        elif m and numbers(t) != numbers(whole):
            bad.setdefault((t, whole), []).append(w)
    print("%d words: %d of ours, %d of objdump's, of which %d are reserved here and %d "
          "illegal forms; %d apart in %d ways" % (
              len(words), n["ours"], n["objdump"], n["reserved"], n["illegal"],
              sum(map(len, bad.values())), len(bad)))
    for (m, o), ws in sorted(bad.items(), key=lambda x: str(x[0]))[:a.v]:
        print("  ours %-18s objdump %-18s %6d  %s" % (
            m, o, len(ws), " ".join("%08x" % w for w in ws[:3])))
    # Nothing apart is nothing asked, of a decoder built without the option.
    return 1 if bad or n["ours"] < 200000 else 0


if __name__ == "__main__":
    sys.exit(main())
