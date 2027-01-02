#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""fp-lowered.py - a Cortex-M's floating point stays in translated code.

    fp-lowered.py EMU GUEST FRONTEND

Runs an fpmix guest (fpmix.py) under --jit and reads the translator's report.
Both backends give its sums whatever the translator leaves to the interpreter,
so they cannot say that it leaves nothing; and a unit whose every instruction
was stepped cost 358 host cycles an instruction on the F746 where 19 do.

A few are left by design: the first of a context, which makes it; a list of
more than 16 registers; a write of FPSCR where that has LTPSIZE in it. So is an
IT block now and then, one whose access is refused, say. Anything else that is
stepped more than MANY times was not lowered. And of the vectors (ARMv8.1-M, and
vecmix.py's guest) what the table in armv81m_mve.inc has no shape for: what writes
two general registers, what gathers. Of those a VPT block is the interpreter's if it
has an encoding in it that an M55 refuses or begins again behind an access that was,
and vecmix has some: hence VMANY.
"""
import os
import re
import subprocess
import sys

LEFT = {"VLDM", "VSTM", "VMSR"}
MANY = 12
VMANY = 48
ACCESSES = {"VLDRX", "VSTRX", "VLDRC", "VSTRC", "VLD2", "VST2", "VLD4", "VST4"}
TABLE = os.path.join(os.path.dirname(__file__), "../../../src/frontend/armv7m/armv81m_mve.inc")


def shapeless():
    """The vector operations that a host with the unit has to be helped with."""
    with open(TABLE) as f:
        text = f.read()
    ops = re.findall(r"^MVE_OP\((\w+)\)", text, re.M)
    shapes = re.findall(r"\d+", text.split("k_native[MVE_NOPS] = {")[1].split("}")[0])
    assert len(ops) == len(shapes)
    return {o for o, s in zip(ops, shapes) if s == "0"}


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    emu, guest, fe = sys.argv[1:]
    out = subprocess.run([emu, "--frontend", fe, "--jit", "--max-insn", "100000000", guest],
                         capture_output=True, text=True, errors="replace", timeout=120)
    text = out.stdout + out.stderr
    rows = {k: dict((n, int(c)) for n, c in re.findall(r"([\w.]+):(\d+)", v))
            for k, v in re.findall(r"^  (helper|declined) +((?:[\w.]+:\d+ ?)+)$", text, re.M)}
    done = re.search(r"^  lowered +(\d+) ", text, re.M)
    if "FPMIX-END" not in text or not done or set(rows) != {"helper", "declined"}:
        sys.exit("FAIL: no end, or no report")
    vectors = shapeless() - {"VPST"} - ACCESSES
    many = VMANY if "vecmix" in guest else MANY
    bad = ["%s:%d" % (n, c) for n, c in sorted(rows["helper"].items())
           if n.startswith("V") and n not in LEFT | vectors and c > many]
    bad += ["%s:%d" % (n, c) for n, c in rows["declined"].items()
            if (n.startswith("V") or n == "IT") and c > MANY]
    if bad or int(done[1]) < 5000:
        sys.exit("FAIL lowered %s, stepped %s" % (done[1], " ".join(bad)))
    print("PASS lowered %s, %s" % (done[1], " ".join(
        "%s:%d" % kv for r in rows.values() for kv in r.items())))


if __name__ == "__main__":
    main()
