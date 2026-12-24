#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Zerkman's MPP viewer on the Atari ST and the STE here, by the pixel.

    tests/m68k-check/mpp.py EMU-HOST --as M68K-AS [--jit] [--keep DIR]

scripts/fetch-mpp.sh fetches it. Without it this exits 77, which is ctest's
"skipped".

Its four routines write the palette while a line is drawn: 54 colours a line
by MOVE.L, 48 at even distances, 56 by the blitter, and 54 with the four
borders open, 416 pixels by 276 lines. Each finds the beam by itself, from
the video address and the line interrupt. The program's converter
(mpp2bmp.c) says from which pixel each of those writes is, and the author
made the numbers on the machines; so a picture that is the converter's to
the last pixel has the interrupts, every instruction's time, the blitter's,
the fetches and the shifter where a machine has them.

The picture is noise, made here: a colour for each write and a colour number
for each pixel, so that a write a pixel out shows on fifteen in sixteen of
its lines. What is compared is every pixel there is.

One thing is the routine's and not the converter's: two lines of the fourth
also open the lower border, and mode3.s has them set 44 colours and not 48.
Its last four registers keep the line before's.
"""

import argparse
import os
import random
import re
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


class Mode:
    """A row of mpp2bmp.c's table."""

    def __init__(self, colours, fixed, border0, first, step, width, height):
        self.colours = colours
        self.fixed = fixed  # registers a line does not start with
        self.border0 = border0  # the first of sixteen are black, not stored
        self.first = first  # pixel of the first write in a line
        self.step = step  # and how far the next is, by the write's number
        self.width = width
        self.height = height


MODES = [
    Mode(54, 0, True, 33, lambda c: {15: 88, 31: 12, 37: 100}.get(c, 4), 320, 200),
    Mode(48, 0, True, 9, lambda c: 16 if c & 1 else 4, 320, 200),
    Mode(56, 0, True, 5, lambda c: 8, 320, 200),
    Mode(54, 6, False, 69, lambda c: {15: 112, 31: 12, 37: 100}.get(c, 4), 416, 276),
]
SHORT = {3: (229, 274)}  # lines of 44 colours

START = """
	move	#$2700,sr
	lea	$7000.w,sp
	move.b	#$48,$fffffa17.w
	move.b	#5,$ffff8001.w
	move.l	#jar,$5a0.w
	jsr	mpp_init
	lea	imgbuf,a1
	lea	image,a0
	jsr	mpp_decode
	move.l	#blank,$70.w
	move.l	#none,$68.w
	move	#$2300,sr
	moveq	#0,d7
wait:	tst	d7
	beq.s	wait
	move	#$2700,sr
	lea	imgbuf,a1
	jsr	mpp_setup_img
	move	#$2300,sr
idle:	bra.s	idle
blank:	moveq	#1,d7
none:	rte
	even
jar:	incbin	"jar.bin"
"""

END = """
	even
image:	incbin	"image.mpp"
	even
imgbuf:	ds.b	400000
"""


def find():
    """The directory fetch-mpp.sh left, or None."""
    top = os.path.join(ROOT, "build", "mpp")
    if not os.path.isdir(top):
        return None
    for name in sorted(os.listdir(top)):
        path = os.path.join(top, name)
        if name.startswith("mpp-") and os.path.exists(os.path.join(path, "mppdec.s")):
            return path
    return None


def player(source):
    """mppdec.s and what it includes, from vasm's words to GNU as's: one
    file, vasm's rs counters as numbers, and no space in an operand."""

    def lines(name):
        with open(os.path.join(source, name), encoding="latin-1") as f:
            for line in f:
                m = re.match(r'(\w+:)?\s+include\s+"([\w.]+)"', line)
                if m is None:
                    yield line.split(";")[0].rstrip()
                    continue
                if m.group(1):
                    yield m.group(1)
                yield from lines(m.group(2))

    out = []
    at = 0
    for line in lines("mppdec.s"):
        m = re.match(r"(\w*)\s+(rsreset|rs\.[bwl])\s*(\d*)\s*$", line)
        if m and m.group(2) == "rsreset":
            at = 0
        elif m:
            size = {"b": 1, "w": 2, "l": 4}[m.group(2)[-1]]
            at += at & 1 if size > 1 else 0
            out.append(f"{m.group(1)}\tequ\t{at}")
            at += size * int(m.group(3))
        else:
            line = re.sub(r"^(\w+)\s+macro(\s+\d+)?$", r"\1\tmacro", line)
            # `nops` is a directive to it, and a macro there
            out.append(re.sub(r"\bnops\b", "waitn", re.sub(r",\s+", ",", line)))
    return "\n".join(out) + "\n"


class Picture:
    """One of noise, and the file that holds it."""

    def __init__(self, number, ste):
        mode = self.mode = MODES[number]
        self.number = number
        rnd = random.Random(1234 + number)
        bits = 12 if ste else 9
        self.stored = mode.colours - mode.fixed
        self.palette = []
        packed = 0
        count = 0
        for i in range(self.stored * mode.height):
            if mode.border0 and i % mode.colours in (0, (mode.colours - 1) & -16):
                self.palette.append((0, 0, 0))
                continue
            v = rnd.getrandbits(bits)
            packed = packed << bits | v
            count += bits
            guns = (v >> (2 * bits // 3), v >> (bits // 3), v)
            if ste:  # the fourth bit is the lowest
                self.palette.append(tuple(17 * ((g & 7) << 1 | (g >> 3) & 1) for g in guns))
            else:
                self.palette.append(tuple((g & 7) * 255 // 7 for g in guns))
        pad = -count % 16
        self.words = bytes(rnd.getrandbits(8) for _ in range(mode.width // 2 * mode.height))
        self.file = (
            b"MPP"
            + bytes([number, 1 if ste else 0, 0, 0, 0])
            + struct.pack(">I", 0)
            + (packed << pad).to_bytes((count + pad) // 8, "big")
            + self.words
        )

    def pixels(self):
        """Every one, as mpp2bmp.c has them."""
        mode = self.mode
        registers = [(0, 0, 0)] * 16
        for y in range(mode.height):
            p = y * self.stored
            for i in range(mode.fixed, 16):
                if i < 12 or y not in SHORT.get(self.number, ()):
                    registers[i] = self.palette[p]
                p += 1
            write, at = 0, mode.first
            line = self.words[y * mode.width // 2 :][: mode.width // 2]
            for x in range(mode.width):
                if x == at:
                    registers[write & 15] = self.palette[p]
                    p += 1
                    at += mode.step(write)
                    write += 1
                if x % 16 == 0:
                    planes = struct.unpack_from(">4H", line, x // 2)
                bit = 15 - x % 16
                yield registers[sum((planes[q] >> bit & 1) << q for q in range(4))]


def run(args, source, where, number, machine, jit):
    """The number of pixels that differ and the first of them, or why there
    is no picture."""
    ste = "ste" in machine
    picture = Picture(number, ste)
    jar = b"_MCH" + struct.pack(">I", 0x10000) if ste else b""
    with open(os.path.join(where, "image.mpp"), "wb") as f:
        f.write(picture.file)
    with open(os.path.join(where, "jar.bin"), "wb") as f:
        f.write(jar + bytes(8))
    with open(os.path.join(where, "all.s"), "w", encoding="latin-1") as f:
        f.write(START + source + END)
    ld = re.sub(r"as$", "ld", args.assembler)
    for cmd in (
        [args.assembler, "--mri", "-m68000", "-o", "all.o", "all.s"],
        [ld, "-Ttext=0x10000", "-e", "0x10000", "-o", "all.elf", "all.o"],
    ):
        subprocess.run(cmd, cwd=where, check=True)
    ppm = os.path.join(where, "frame.ppm")
    if os.path.exists(ppm):
        os.remove(ppm)
    out = subprocess.run(
        [os.path.abspath(args.emu), "--frontend", "atari-st", "--ram", "1048576"]
        + ["--machine", machine + (",borders" if number == 3 else ""), "--warp"]
        # what it takes an ST to unpack the largest, and some twenty frames
        + ["--max-insn", "800000", "--fb-dump", ppm]
        + (["--jit"] if jit else [])
        + [os.path.join(where, "all.elf")],
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        errors="replace",
        timeout=120,
    )
    if not os.path.exists(ppm):
        return -1, (out.stdout + out.stderr)[-600:]
    with open(ppm, "rb") as f:
        head, size, _, data = f.read().split(b"\n", 3)
    wide = 2 * picture.mode.width
    high = 2 * picture.mode.height
    if head != b"P6" or size != b"%d %d" % (wide, high):
        return -1, f"it is {size.decode()}, for {wide} by {high}"
    wrong, first = 0, ""
    for i, want in enumerate(picture.pixels()):
        y, x = divmod(i, picture.mode.width)
        for at in (3 * (2 * y * wide + 2 * x), 3 * ((2 * y + 1) * wide + 2 * x + 1)):
            if tuple(data[at : at + 3]) != want:
                wrong += 1
                first = first or f"first at {x},{y}: {tuple(data[at:at + 3])} for {want}"
                break
    return wrong, first


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[1])
    ap.add_argument("emu")
    ap.add_argument("--as", dest="assembler", required=True)
    ap.add_argument("--jit", action="store_true", help="by the translator too")
    ap.add_argument("--keep", help="leave the files there")
    args = ap.parse_args()
    found = find()
    if found is None:
        print("mpp: no build/mpp: scripts/fetch-mpp.sh fetches it")
        return 77
    if "/" in args.assembler:  # it runs elsewhere
        args.assembler = os.path.abspath(args.assembler)
    source = player(found)
    bad = compared = 0
    with tempfile.TemporaryDirectory() as tmp:
        where = args.keep or tmp
        os.makedirs(where, exist_ok=True)
        for number in range(4):
            for machine in ("model=st,blitter", "model=ste"):
                for jit in (False, True) if args.jit else (False,):
                    wrong, why = run(args, source, where, number, machine, jit)
                    what = f"mode {number} {machine}{' --jit' if jit else ''}"
                    pixels = MODES[number].width * MODES[number].height
                    if wrong < 0:
                        bad += 1
                        print(f"mpp: {what}: no picture to compare: {why}")
                        continue
                    if wrong:
                        bad += 1
                        print(f"mpp: {what}: {wrong} of {pixels} pixels wrong, {why}")
                    compared += pixels
    print(f"mpp: {compared} pixels compared, {bad} pictures wrong")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
