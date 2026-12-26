#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Motorola's 68040 floating-point package, made into an image for m68k-fpsp.

    tests/m68k-check/fpsp_build.py SOURCES TOOLS OUT

SOURCES is what scripts/fetch-fpsp.sh has fetched, TOOLS the prefix of a 68000
binutils (.../m68k-linux-gnu-), OUT a directory for fpsp.bin and fpsp.elf.

The sources are in Motorola's own syntax, most of which `as --mri` takes. What
it does not is rewritten here: the IDNT lines, whose labels are the names of
routines, the sections, one of which is enough, a branch's `.w`, and a
hexadecimal constant for a floating-point instruction, which becomes the
instruction's words. Nothing of the sources is kept in this tree; their
surroundings -- the vectors, the exits, the accesses to a user's memory -- are
fpsp_shell.S.
"""

import pathlib
import re
import subprocess
import sys

# Not the package's: a kernel's side of it, or a stand-in for one.
NOT_IT = {"netbsd", "skeleton", "FPSP", "l_support"}
OPS = {"fmove": 0x00, "fadd": 0x22, "fmul": 0x23, "fsub": 0x28, "fcmp": 0x38}

HEX = re.compile(r"^(\w+)?\s+(f[a-z]+)\.([sd])\s+#:([0-9a-f]+),fp([0-7])", re.I)
BRANCH = re.compile(r"\b(fb[a-z]+)\.w\b", re.I)


def converted(text):
    out = []
    for line in text.splitlines():
        if line.startswith("*"):
            line = ""
        if re.search(r"\s(IDNT|section)\s", line, re.I):
            line = ""
        m = HEX.match(line)
        if m:
            label, op, size, value, n = m.groups()
            single = size.lower() == "s"
            words = "%0*x" % (8 if single else 16, int(value, 16))
            line = "%s\tdc.w\t$f23c,$%04x,%s" % (
                label or "", (0x4400 if single else 0x5400) | int(n) << 7 | OPS[op.lower()],
                ",".join("$" + words[i:i + 4] for i in range(0, len(words), 4)))
        line = BRANCH.sub(r"\1", line)
        out.append(line)
    return "\n".join(out) + "\n"


def run(args):
    p = subprocess.run(args, capture_output=True, text=True, check=False)
    if p.returncode:
        sys.exit("%s\n%s%s" % (" ".join(map(str, args)), p.stdout, p.stderr))


def build(src, tools, out):
    """The image, and where it is."""
    out.mkdir(parents=True, exist_ok=True)
    (out / "fpsp.h").write_text((src / "fpsp.h").read_text(encoding="latin-1"),
                                encoding="latin-1")
    objects = []
    shell = pathlib.Path(__file__).with_name("fpsp_shell.S")
    run([tools + "as", "-m68040", "-o", out / "shell.o", shell])
    objects.append(out / "shell.o")
    parts = sorted(p for p in src.glob("*.sa") if p.stem not in NOT_IT)
    if len(parts) < 40:
        sys.exit("%s: %d parts of the package, where it has 40" % (src, len(parts)))
    for p in parts:
        s = out / (p.stem + ".s")
        s.write_text(converted(p.read_text(encoding="latin-1")), encoding="latin-1")
        o = out / (p.stem + ".o")
        run([tools + "as", "--mri", "--register-prefix-optional", "-m68040", "-I", out,
             "-o", o, s])
        objects.append(o)
    run([tools + "ld", "-Ttext=0", "-e", "vectors", "-o", out / "fpsp.elf", *objects])
    run([tools + "objcopy", "-O", "binary", out / "fpsp.elf", out / "fpsp.bin"])
    print("%s: %d bytes, %d parts" % (out / "fpsp.bin", (out / "fpsp.bin").stat().st_size,
                                      len(parts)))
    return out / "fpsp.bin"


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    build(pathlib.Path(sys.argv[1]), sys.argv[2], pathlib.Path(sys.argv[3]))
