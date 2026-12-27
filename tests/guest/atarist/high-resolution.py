#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""high-resolution.py EMU [--window] - an Atari TT's 1280 by 960, seen whole.

A ROM of a few instructions chooses the mode and white paper, and that is all
there is to see: so every picture --fb-dump leaves is white, whatever frame it
is taken at. The device clears the pixels for its next frame as soon as one is
shown, and the file was black for every eighth. And with a window, SDL's dummy
driver's, which keeps each frame it is shown as a file: it opens on the ST's
picture that the machine comes on with, and has to grow for this one.
"""

import os
import struct
import subprocess
import sys
import tempfile

WIDE, HIGH = 1280, 960


def program():
    """At E00000: the vectors of a reset, a mode, a colour, a branch to itself."""
    code = struct.pack(">HHI", 0x33FC, 0x0600, 0xFFFF8262)
    code += struct.pack(">HHI", 0x33FC, 0x0FFF, 0xFFFF8400)
    code += struct.pack(">H", 0x60FE)
    return struct.pack(">II", 0x8000, 0xE00008) + code


def main():
    emu = os.path.abspath(sys.argv[1])
    window = sys.argv[2:] == ["--window"]
    bad = []

    def run(d, frame, *more, **env):
        r = subprocess.run([emu, "--frontend", "atari-tt", "--machine", "monitor=mono", "--ram",
                            "0x400000", "--keys", f"{frame}:quit", *more, "rom.img"], cwd=d,
                           env=dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy",
                                    **env), capture_output=True, text=True, timeout=100)
        if r.returncode != 0:
            bad.append(f"status {r.returncode}: {(r.stdout + r.stderr)[-600:]}")

    with tempfile.TemporaryDirectory() as d:
        with open(d + "/rom.img", "wb") as f:
            f.write(program().ljust(512 << 10, b"\0"))
        frames = range(40, 56)
        for n in frames:
            run(d, n, "--warp", "--fb-dump", "a.ppm")
            with open(d + "/a.ppm", "rb") as f:
                b = f.read()
            head = b"P6\n%d %d\n255\n" % (WIDE, HIGH)
            if b != head + b"\xff" * (3 * WIDE * HIGH):
                bad.append(f"frame {n}: {b[:16]!r}, {b.count(0)} bytes of black")
        sizes = []
        if window:
            run(d, 30, SDL_RENDER_DRIVER="software", SDL_VIDEO_DUMMY_SAVE_FRAMES="1")
            for name in sorted(x for x in os.listdir(d) if x.endswith(".bmp")):
                with open(os.path.join(d, name), "rb") as f:
                    size = struct.unpack_from("<ii", f.read(26), 18)
                size = (size[0], abs(size[1]))
                if not sizes or sizes[-1] != size:
                    sizes.append(size)
            if len(sizes) != 2 or sizes[0][1] >= HIGH or sizes[1] != (WIDE, HIGH):
                bad.append(f"the window was {sizes}")
    for x in bad:
        print(x)
    print(f"high-resolution: {len(frames)} pictures" + (f", a window of {sizes}" if window else ""))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
