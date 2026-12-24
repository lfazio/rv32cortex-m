#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""vloops-check.py - vloops.c vectorised gives what it gives scalar.

    vloops-check.py EMU VECTOR.bin SCALAR.bin [EMU ARGUMENTS...]

Runs SCALAR interpreted, and VECTOR interpreted and with --jit, and
requires each run to reach VLOOPS-END and its `= name sum` lines to be
the scalar image's, loop by loop -- the same C without a vector
instruction, so that the interpreter's vector unit is checked and not
only the JIT's agreement with it. The two vector runs' totals must be
equal too. Prints PASS and the loops, or the loops that differ.
"""
import re
import subprocess
import sys


def run(emu, guest, args):
    out = subprocess.run([emu] + args + [guest], capture_output=True, text=True,
                         errors="replace", timeout=120)
    text = out.stdout + out.stderr
    total = re.search(r"^emu-result .*retired=(\d+)", text, re.M)
    if "VLOOPS-END" not in text or total is None:
        print("FAIL %s %s: no end\n%s" % (guest, " ".join(args), text[-600:]))
        sys.exit(1)
    return dict(re.findall(r"^= (\S+) ([0-9a-f]{8})\s*$", text, re.M)), total.group(1)


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        return 2
    emu, vector, scalar = sys.argv[1:4]
    more = sys.argv[4:]
    want, _ = run(emu, scalar, more)
    ok = len(want) > 0
    totals = []
    for args in ([], ["--jit"]):
        got, total = run(emu, vector, args + more)
        totals.append(total)
        for name in sorted(set(want) | set(got)):
            if got.get(name) != want.get(name):
                ok = False
                print("%s %s: %s, scalar %s" % (" ".join(args) or "interpreted",
                                                name, got.get(name), want.get(name)))
    if totals[0] != totals[1]:
        ok = False
        print("retired %s interpreted, %s translated" % tuple(totals))
    print("%s %d loops, retired %s" % ("PASS" if ok else "FAIL", len(want), totals[0]))
    return 0 if ok else 1


sys.exit(main())
