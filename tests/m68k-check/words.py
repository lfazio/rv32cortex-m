#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The unit test's instructions, held to the assembler.

    words.py TEST_M68K.C [--as m68k-linux-gnu-as] [--write]

test_m68k.c names each instruction and gives its words: {"asl.l #8,d0",
1u, {0xE180u}}. This assembles every name for a plain 68000 and compares.
A name that is not an instruction of the 68000's ("0xA000", "a 68020's
extb.l d0") is left alone.
With --write the count and the words are put right in the file, so that a
new case is written {"...", 0u, {0u}} and filled in.
"""

import argparse
import os
import re
import subprocess
import sys
import tempfile

INSN = re.compile(r'\{"((?!a 680|0x)[^"]+)", (\d+)u, \{((?:0x[0-9A-Fa-f]+u|0u)(?:, 0x[0-9A-Fa-f]+u)*)\}')


def assemble(insns, gas, cpu):
    """Each instruction's words, in order."""
    with tempfile.TemporaryDirectory() as d:
        with open(d + "/a.s", "w", encoding="ascii") as f:
            f.write("\t.text\n")
            f.writelines("L%d:\t%s\n" % (i, x) for i, x in enumerate(insns))
            f.write("L%d:\n" % len(insns))
        subprocess.run([gas, "-m" + cpu, "--register-prefix-optional",
                        "-o", d + "/a.o", d + "/a.s"],
                       check=True)
        tool = re.sub(r"as$", "", gas)
        nm = subprocess.run([tool + "nm", d + "/a.o"], check=True,
                            capture_output=True, text=True).stdout
        at = {l.split()[2]: int(l.split()[0], 16) for l in nm.splitlines()}
        subprocess.run([tool + "objcopy", "-O", "binary", "-j", ".text",
                        d + "/a.o", d + "/a.bin"], check=True)
        with open(d + "/a.bin", "rb") as f:
            b = f.read()
    return [[int.from_bytes(b[k:k + 2], "big")
             for k in range(at["L%d" % i], at["L%d" % (i + 1)], 2)]
            for i in range(len(insns))]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("file")
    ap.add_argument("--as", dest="gas", default="m68k-linux-gnu-as")
    ap.add_argument("--cpu", default="68000")
    ap.add_argument("--least", type=int, default=100, help="how many there are")
    ap.add_argument("--write", action="store_true")
    a = ap.parse_args()

    with open(a.file, encoding="utf-8") as f:
        s = f.read()
    insns = list(dict.fromkeys(m[1] for m in INSN.finditer(s)))
    if len(insns) < a.least:
        sys.exit("words: %d instructions found in %s: the pattern no longer "
                 "matches the file" % (len(insns), a.file))
    want = dict(zip(insns, assemble(insns, a.gas, a.cpu)))
    bad = 0

    def put(m):
        nonlocal bad
        w = want[m[1]]
        text = '{"%s", %du, {%s}' % (m[1], len(w),
                                     ", ".join("0x%04Xu" % x for x in w))
        if text != m[0]:
            bad += 1
            print("%s:%d: %s\n    is %s" % (os.path.basename(a.file),
                  s.count("\n", 0, m.start()) + 1, m[0], text))
        return text

    out = INSN.sub(put, s)
    if a.write and bad:
        with open(a.file, "w", encoding="utf-8") as f:
            f.write(out)
    print("words: %d instructions, %d different%s" %
          (len(insns), bad, " (written)" if a.write and bad else ""))
    return 1 if bad and not a.write else 0


if __name__ == "__main__":
    sys.exit(main())
