#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""drive-lights.py EMU - the window says when a floppy drive is at work.

A ROM of a few instructions selects drive A, waits, and has the controller go
to track 0, read a sector and write one; and then nothing. The window is SDL's
dummy driver's, which keeps each frame it is shown as a file, and what is asked
is the lower right corner of each: nothing, the motor, the drive at work, and
at work on the file. The rest of the picture is the machine's own and has to
stay it. What each machine says its drives do is tests/unit's.
"""

import os
import struct
import subprocess
import sys
import tempfile

PSG = 0xFF8800
DMA = 0xFF8606
FDC = 0xFF8604

LIGHTS = {(0x18, 0x60, 0x18): "turns", (0x30, 0xFF, 0x30): "reads", (0xFF, 0x30, 0x20): "writes"}


def program():
    """At FC0000: the vectors of a reset, and what it does."""
    code = []

    def word(*w):
        code.extend(w)

    def move(size, v, at):
        op = {1: 0x13FC, 2: 0x33FC}[size]
        word(op, v, at >> 16, at & 0xFFFF)

    def fdc(mode, v):
        move(2, mode, DMA)
        move(2, v, FDC)

    def wait_done():
        word(0x0839, 5, 0xFFFF, 0xFA01, 0x66F6)  # btst #5,(MFP).l; bne to it

    def pause(outer):  # some 65536 * 10 periods each: 82 ms
        word(0x303C, outer - 1, 0x323C, 0xFFFF, 0x51C9, 0xFFFE, 0x51C8, 0xFFF6)

    move(1, 5, 0xFF8001)  # 512 KB
    move(1, 7, PSG)
    move(1, 0xC0, PSG + 2)
    move(1, 14, PSG)
    move(1, 7, PSG + 2)
    pause(4)
    move(1, 5, PSG + 2)  # drive A, side 0
    fdc(0x80, 0x03)  # Restore
    wait_done()
    for write in (0, 1):
        for reg, v in ((0xFF8609, 1), (0xFF860B, 0), (0xFF860D, 0)):
            move(1, v, reg)
        move(2, 0x190 ^ 0x100 * write, DMA)  # its direction changed is its reset
        move(2, 0x90 | 0x100 * write, DMA)
        move(2, 1, FDC)
        fdc(0x84 | 0x100 * write, 1)
        fdc(0x80 | 0x100 * write, 0xA0 if write else 0x80)
        wait_done()
        pause(4)
    word(0x60FE)
    return struct.pack(">II", 0x8000, 0xFC0008) + b"".join(struct.pack(">H", w) for w in code)


def bmp(path):
    """Width, height and the pixel at (x, y) of one of SDL's files."""
    with open(path, "rb") as f:
        b = f.read()
    at, = struct.unpack_from("<I", b, 10)
    wide, high, _, bits = struct.unpack_from("<iiHH", b, 18)
    size = bits // 8
    row = (wide * size + 3) & ~3

    def pixel(x, y):
        o = at + (high - 1 - y if high > 0 else y) * row + x * size
        return b[o + 2], b[o + 1], b[o]

    return wide, abs(high), pixel


def main():
    emu = os.path.abspath(sys.argv[1])
    bad = []
    with tempfile.TemporaryDirectory() as d:
        with open(d + "/rom.img", "wb") as f:
            f.write(program().ljust(192 << 10, b"\0"))
        with open(d + "/disk.st", "wb") as f:
            boot = bytearray(720 << 10)
            boot[0x18], boot[0x1A] = 9, 2
            f.write(boot)
        env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy",
                   SDL_RENDER_DRIVER="software", SDL_VIDEO_DUMMY_SAVE_FRAMES="1", EMU_SDL_SCALE="1")
        r = subprocess.run([emu, "--frontend", "atari-st", "--floppy", "disk.st", "--keys", "320:quit",
                            "rom.img"], cwd=d, env=env, capture_output=True, text=True, timeout=100)
        seen = []
        for name in sorted(x for x in os.listdir(d) if x.endswith(".bmp")):
            wide, high, pixel = bmp(os.path.join(d, name))
            h = max(high // 100, 2)
            w = 3 * h
            at = [(wide - (2 - i) * (w + h) + w // 2, high - 2 * h + h // 2) for i in range(2)]
            a, b = (LIGHTS.get(pixel(*p), "nothing") for p in at)
            if b != "nothing":
                bad.append(f"{name}: drive B {b}")
            if a != "nothing" and any(LIGHTS.get(pixel(at[0][0] + dx, at[0][1] + dy)) for dx, dy in
                                      ((-w, 0), (w, 0), (0, -h), (0, h))):
                bad.append(f"{name}: the light is larger than it is")
            if not seen or seen[-1][0] != a:
                seen.append([a, 0])
            seen[-1][1] += 1
    print(", ".join(f"{what} {n}" for what, n in seen))
    said = [what for what, _ in seen]
    if said != ["nothing", "turns", "reads", "turns", "writes", "turns", "nothing"]:
        bad.append(f"it said {said}")
    if r.returncode != 0 or not seen:
        bad.append(f"status {r.returncode}: {(r.stdout + r.stderr)[-600:]}")
    for x in bad:
        print(x)
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
