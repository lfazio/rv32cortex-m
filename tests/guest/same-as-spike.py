#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""same-as-spike.py EMU GUEST.bin GUEST.elf END ISA - a guest's output here
and on Spike, line by line up to and including the one that starts END and
what follows it.

For a guest that reports what it computed and nothing of when: vecgen's one
checksum an operation, where the same interpreted and translated is only
agreement, and both backends call the same C. Spike's console is at the
same address as ours; its exit is not, so it is stopped once the end has
been printed. Exit 77, skipped, where Spike is not built
(scripts/fetch-spike.sh; SPIKE names another).
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def lines_of(text, end):
    """The guest's lines, from its first to the one after END's."""
    out = []
    for line in text.splitlines():
        line = line.strip()
        if out and out[-1].startswith(end):
            return out + [line]
        if line.startswith("g ") or line.startswith(end):
            out.append(line)
    return None


def main():
    emu, image, elf, end, isa = sys.argv[1:6]
    spike = os.environ.get("SPIKE", os.path.join(ROOT, "build/spike/bin/spike"))
    if not os.access(spike, os.X_OK):
        print("SKIP: no Spike at", spike)
        return 77

    # Ours at once with Spike's, which is the slow one of the three.
    runs = [(args, subprocess.Popen([emu] + args + [image], text=True,
                                    stdin=subprocess.DEVNULL,
                                    stdout=subprocess.PIPE,
                                    stderr=subprocess.DEVNULL, errors="replace"))
            for args in ([], ["--jit"])]
    p = subprocess.Popen([spike, "--isa=" + isa,
                          "-m0x80000000:0x800000,0x20000000:0x100000", elf],
                         stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True, errors="replace")
    text = ""
    try:
        for line in p.stdout:
            text += line
            if "TRAP" in line or lines_of(text, end):
                break
    finally:
        p.kill()
        p.wait()
    outs = [(args, r.communicate(timeout=300)[0]) for args, r in runs]
    want = lines_of(text, end)
    if want is None or len(want) < 10:
        print("FAIL: Spike did not reach", end)
        print(text[-400:])
        return 1

    bad = 0
    for args, out in outs:
        got = lines_of(out, end) or []
        if len(got) != len(want):
            print("FAIL:", args, len(got), "lines, Spike", len(want))
            bad += 1
        for a, b in zip(got, want):
            if a != b:
                print("FAIL:", args, "here", a, "Spike", b)
                bad += 1
    if bad:
        return 1
    print("PASS", len(want), "lines, both backends and Spike")
    return 0


if __name__ == "__main__":
    sys.exit(main())
