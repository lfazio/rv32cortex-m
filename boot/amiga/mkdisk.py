#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""A hard disk that boot/amiga's ROM starts Linux from.

    mkdisk.py OUT VMLINUX "COMMAND LINE" [ROOT.ext4]

A rigid disk block, as an Amiga's hard disk has (devices/hardblocks.h), and a
partition or two: the kernel's, a block with its size and the command line and
then its ELF; and the root file system's, whose image is copied as it is.
Linux knows the table: they are its /dev/sda1 and /dev/sda2.
"""
import os
import struct
import sys

SIZE = 512
HEADS, SECTORS, FIRST = 4, 32, 2
CYLINDER = HEADS * SECTORS * SIZE
NONE = 0xFFFFFFFF


def balanced(block, at):
    """The block with its longs adding up to nothing, by the one at `at`."""
    longs = list(struct.unpack(f">{len(block) // 4}I", block))
    longs[at] = 0
    longs[at] = -sum(longs) & 0xFFFFFFFF
    return struct.pack(f">{len(longs)}I", *longs).ljust(SIZE, b"\0")


def rigid_disk_block(cylinders):
    block = struct.pack(">4s15I", b"RDSK", 64, 0, 7, SIZE, 0, NONE, 1, NONE, NONE,
                        *[NONE] * 6)
    block += struct.pack(">8I", cylinders, SECTORS, HEADS, 1, cylinders, 0, 0, 0)
    block += struct.pack(">8I", cylinders, cylinders, 3, 0, 0, 0, 0, 0)
    block += struct.pack(">8I", 0, FIRST * HEADS * SECTORS - 1, FIRST, cylinders - 1,
                         HEADS * SECTORS, 0, 1, 0)
    return balanced(block.ljust(256, b"\0"), 2)


def partition(name, low, high, kind, after):
    block = struct.pack(">4s8I", b"PART", 64, 0, 7, after, 0, 0, 0, 0)
    block += (bytes([len(name)]) + name.encode()).ljust(32, b"\0") + bytes(60)
    block += struct.pack(">16I4s", 16, SIZE // 4, 0, HEADS, 1, SECTORS, 0, 0, 0,
                         low, high, 0, 0, 0x7FFFFFFF, 0xFFFFFFFE, 0, kind)
    return balanced(block.ljust(256, b"\0"), 2)


def main():
    if len(sys.argv) not in (4, 5):
        sys.exit(__doc__)
    out, kernel, line, *root = sys.argv[1:]
    with open(kernel, "rb") as f:
        elf = f.read()
    line = line.encode()
    if elf[:4] != b"\x7fELF" or len(line) > SIZE - 9:
        sys.exit("mkdisk: the kernel is no ELF, or its command line is too long")
    first = struct.pack(">4sI", b"LNX6", len(elf)) + line.ljust(SIZE - 8, b"\0") + elf

    parts = [("LINUX", b"LNX\0", first)]
    if root:
        parts.append(("ROOT", b"LNX\0", None))
    at, tables, places = FIRST, [], []
    for i, (name, kind, data) in enumerate(parts):
        size = len(data) if data else os.path.getsize(root[0])
        high = at + -(-size // CYLINDER) - 1
        tables.append(partition(name, at, high, kind,
                                i + 2 if i + 1 < len(parts) else NONE))
        places.append(at)
        at = high + 1
    with open(out, "wb") as f:
        f.write(rigid_disk_block(at) + b"".join(tables))
        for (_, _, data), low in zip(parts, places):
            f.seek(low * CYLINDER)
            if data:
                f.write(data)
            else:
                with open(root[0], "rb") as r:
                    while piece := r.read(1 << 20):
                        f.write(piece)
        f.truncate(at * CYLINDER)


if __name__ == "__main__":
    main()
