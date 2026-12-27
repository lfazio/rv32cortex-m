#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""A picture --fb-dump wrote, asked for its size and for some of its pixels.

    ppm-has.py FILE WxH X,Y=RRGGBB...
"""
import re
import sys


def load(path):
    with open(path, "rb") as f:
        data = f.read()
    head = re.match(rb"P6\n(\d+) (\d+)\n255\n", data)
    if head is None:
        sys.exit(f"{path}: not a picture of --fb-dump's")
    w, h = int(head[1]), int(head[2])
    pixels = data[head.end():]
    if len(pixels) != 3 * w * h:
        sys.exit(f"{path}: {len(pixels)} bytes of {3 * w * h}")
    return w, h, pixels


def main():
    w, h, pixels = load(sys.argv[1])
    wrong = 0

    if f"{w}x{h}" != sys.argv[2]:
        sys.exit(f"{sys.argv[1]} is {w}x{h} and not {sys.argv[2]}")
    for asked in sys.argv[3:]:
        at, want = asked.split("=")
        x, y = map(int, at.split(","))
        got = pixels[3 * (y * w + x):][:3].hex()
        if got != want:
            wrong += 1
            print(f"WRONG: {x},{y} is {got} and not {want}")
    if wrong:
        sys.exit(1)
    print(f"{len(sys.argv) - 3} pixels are as they should be")


if __name__ == "__main__":
    main()
