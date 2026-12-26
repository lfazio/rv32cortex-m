#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Disks that AmigaDOS takes for its own, made here and read here: a floppy (.ADF)
or a hard disk with a rigid disk block and one partition, each with a volume of
the Old or the Fast File System and the files it is given.

Enough of both to start a Kickstart from, which of 2.04 and later is a shell
with ECHO built in, and to see what it wrote. The structures are those of the
AmigaDOS Technical Reference Manual and of devices/hardblocks.h; nothing here
is Commodore's but the shape.
"""

import struct
import sys

SIZE = 512
WORDS = SIZE // 4
TABLE = WORDS - 56
T_HEADER, T_DATA = 2, 8
ST_ROOT, ST_DIR, ST_FILE = 1, 2, -3
DATE = (5840, 600, 0)  # of days, minutes and ticks since 1978


def balanced(block, at):
    """The block with its longs adding up to nothing, by the one at `at`."""
    longs = list(struct.unpack(f">{len(block) // 4}I", block))
    longs[at] = 0
    longs[at] = -sum(longs) & 0xFFFFFFFF
    return struct.pack(f">{len(longs)}I", *longs)


def hash_of(name):
    h = len(name)
    for c in name.upper():
        h = (h * 13 + ord(c)) & 0x7FF
    return h % TABLE


def bstr(text, size):
    return (bytes([len(text)]) + text.encode("latin-1")).ljust(size, b"\0")


class Volume:
    """A volume in `count` blocks; the first two are the boot blocks."""

    def __init__(self, count, name, fast):
        self.count, self.fast = count, fast
        self.data = bytearray(count * SIZE)
        self.used = {0, 1}
        self.root = (2 + count - 1) // 2
        self.used.add(self.root)
        self.nmaps = -(-(count - 2) // ((WORDS - 1) * 32))
        if self.nmaps > 25:
            raise ValueError("no volume of that many blocks is made here")
        self.maps = [self.free() for _ in range(self.nmaps)]
        self.dirs = {"": (self.root, name, ST_ROOT, 0, {})}

    def free(self):
        """The next block that is not in use, from the root on."""
        at = self.root
        while at in self.used:
            at = at + 1 if at + 1 < self.count else 2
        self.used.add(at)
        return at

    def put(self, at, block):
        self.data[at * SIZE:(at + 1) * SIZE] = block

    def mkdir(self, path):
        parent, _, name = path.rpartition("/")
        at = self.free()
        self.dirs[path] = (at, name, ST_DIR, self.dirs[parent][0], {})
        self.enter(parent, name, at)

    def enter(self, parent, name, at):
        self.dirs[parent][4].setdefault(hash_of(name), []).append(at)

    def write(self, path, data):
        parent, _, name = path.rpartition("/")
        head = self.free()
        room = SIZE if self.fast else SIZE - 24
        blocks = []
        for n in range(-(-len(data) // room)):
            blocks.append(self.free())
        for n, at in enumerate(blocks):
            part = data[n * room:(n + 1) * room]
            if self.fast:
                self.put(at, part.ljust(SIZE, b"\0"))
            else:
                after = blocks[n + 1] if n + 1 < len(blocks) else 0
                block = struct.pack(">6I", T_DATA, head, n + 1, len(part), after, 0)
                self.put(at, balanced(block + part.ljust(room, b"\0"), 5))
        # the header has so many of them, and each extension as many again
        at, first = head, 0
        while True:
            some = blocks[first:first + TABLE]
            first += TABLE
            more = self.free() if first < len(blocks) else 0
            table = [0] * (TABLE - len(some)) + some[::-1]
            if at == head:
                block = struct.pack(">6I", T_HEADER, head, len(some), 0,
                                    blocks[0] if blocks else 0, 0)
                block += struct.pack(f">{TABLE}I", *table)
                block += struct.pack(">3I", 0, 0, 0) + struct.pack(">I", len(data))
                block += bytes(92) + struct.pack(">3I", *DATE) + bstr(name, 32)
                block += struct.pack(">6I", 0, 0, 0, 0, 0, 0)[:16]
                self.pending = (head, block, more, parent)
            else:
                block = struct.pack(">6I", 16, at, len(some), 0, 0, 0)
                block += struct.pack(f">{TABLE}I", *table)
                block += bytes(SIZE - len(block) - 12)
                block += struct.pack(">IIi", head, more, ST_FILE)
                self.put(at, balanced(block, 5))
            if more == 0:
                break
            at = more
        head, block, more, parent = self.pending
        block = block.ljust(SIZE - 16, b"\0")
        block += struct.pack(">IIIi", 0, self.dirs[parent][0],
                             self.pending[2], ST_FILE)
        self.put(head, block)
        self.enter(parent, name, head)

    def chain(self, table):
        """A directory's hash table; those of one hash go on by a pointer."""
        out = [0] * TABLE
        for h, those in table.items():
            out[h] = those[0]
            for n, at in enumerate(those[1:]):
                was = those[n] * SIZE + SIZE - 16
                self.data[was:was + 4] = struct.pack(">I", at)
        return out

    def finish(self):
        for path, (at, name, kind, parent, table) in self.dirs.items():
            longs = self.chain(table)
            if kind == ST_ROOT:
                block = struct.pack(">6I", T_HEADER, 0, 0, TABLE, 0, 0)
                block += struct.pack(f">{TABLE}I", *longs)
                block += struct.pack(">I", 0xFFFFFFFF)
                block += struct.pack(">25I", *(self.maps + [0] * (25 - self.nmaps)))
                block += struct.pack(">I", 0) + struct.pack(">3I", *DATE) + bstr(name, 32)
                block += bytes(8) + struct.pack(">3I", *DATE) + struct.pack(">3I", *DATE)
                block += struct.pack(">IIIi", 0, 0, 0, ST_ROOT)
                self.put(at, block)
            else:
                old = self.data[at * SIZE + SIZE - 16:at * SIZE + SIZE - 12]
                block = struct.pack(">6I", T_HEADER, at, 0, 0, 0, 0)
                block += struct.pack(f">{TABLE}I", *longs)
                block += bytes(108) + struct.pack(">3I", *DATE) + bstr(name, 32)
                block = block.ljust(SIZE - 16, b"\0") + old
                block += struct.pack(">IIi", parent, 0, ST_DIR)
                self.put(at, block)
        for at in range(self.count):  # what was chained since it was written
            if at in self.used and at not in self.maps and at > 1 and \
                    struct.unpack_from(">I", self.data, at * SIZE)[0] == T_HEADER and \
                    struct.unpack_from(">i", self.data, at * SIZE + SIZE - 4)[0] in \
                    (ST_ROOT, ST_DIR, ST_FILE):
                self.put(at, balanced(self.data[at * SIZE:(at + 1) * SIZE], 5))
        for n, at in enumerate(self.maps):
            longs = [0]
            for w in range(WORDS - 1):
                bits = 0
                for b in range(32):
                    block = 2 + (n * (WORDS - 1) + w) * 32 + b
                    if block < self.count and block not in self.used:
                        bits |= 1 << b
                longs.append(bits)
            self.put(at, balanced(struct.pack(f">{WORDS}I", *longs), 0))
        return self.data


# FindResident("dos.library"), and its initialisation is where to go on
BOOT = bytes.fromhex("43fa0018" "4eaeffa0" "4a80" "670a" "2040" "20680016" "7000"
                     "4e75" "70ff" "4e75") + b"dos.library\0"


def boot_block(kind, root):
    block = bytearray(struct.pack(">4sII", kind, 0, root) + BOOT).ljust(1024, b"\0")
    total = 0
    for (v,) in struct.iter_unpack(">I", block):  # the carry comes round
        total += v
        total = (total & 0xFFFFFFFF) + (total >> 32)
    struct.pack_into(">I", block, 4, total ^ 0xFFFFFFFF)
    return bytes(block)


def filled(volume, files):
    done = {""}
    for path, data in files.items():
        parts = path.split("/")[:-1]
        for n in range(len(parts)):
            up = "/".join(parts[:n + 1])
            if up not in done:
                volume.mkdir(up)
                done.add(up)
        volume.write(path, data)
    return volume


def floppy(name, files, fast=False):
    volume = filled(Volume(1760, name, fast), files)
    data = volume.finish()
    data[:1024] = boot_block(b"DOS\1" if fast else b"DOS\0", volume.root)
    return bytes(data)


HEADS, SECTORS, FIRST = 4, 32, 2


def hard_disk(name, files, cylinders=160, fast=True):
    """A disk with one partition, DH0, that it starts from."""
    per = HEADS * SECTORS
    none = 0xFFFFFFFF
    kind = b"DOS\1" if fast else b"DOS\0"
    disk = bytearray(cylinders * per * SIZE)
    block = struct.pack(">4s15I", b"RDSK", 64, 0, 7, SIZE, 0x17, none, 1, none, none,
                        *[none] * 6)
    block += struct.pack(">8I", cylinders, SECTORS, HEADS, 1, cylinders, 0, 0, 0)
    block += struct.pack(">8I", cylinders, cylinders, 3, 0, 0, 0, 0, 0)
    block += struct.pack(">8I", 0, FIRST * per - 1, FIRST, cylinders - 1, per, 0, 1, 0)
    block += b"EMULATEDDISK IMAGE      1.0 "
    disk[:SIZE] = balanced(block.ljust(256, b"\0"), 2).ljust(SIZE, b"\0")
    block = struct.pack(">4s8I", b"PART", 64, 0, 7, none, 1, 0, 0, 0) + bstr("DH0", 32)
    block += bytes(60)
    block += struct.pack(">16I4s", 16, 128, 0, HEADS, 1, SECTORS, 2, 0, 0, FIRST,
                         cylinders - 1, 30, 0, 0x7FFFFFFF, 0xFFFFFFFE, 0, kind)
    disk[SIZE:2 * SIZE] = balanced(block.ljust(256, b"\0"), 2).ljust(SIZE, b"\0")
    volume = filled(Volume((cylinders - FIRST) * per, name, fast), files)
    data = volume.finish()
    data[:4] = kind
    disk[FIRST * per * SIZE:] = data
    return bytes(disk)


def read_file(image, path, hard):
    """What a file on it has now, or None; the structures are checked."""
    base = FIRST * HEADS * SECTORS * SIZE if hard else 0
    count = (len(image) - base) // SIZE
    fast = image[base + 3] & 1

    def block(at):
        data = image[base + at * SIZE:base + (at + 1) * SIZE]
        if len(data) != SIZE:
            raise ValueError(f"block {at} is not on the disk")
        return data

    def longs(at):
        data = struct.unpack(f">{WORDS}I", block(at))
        if sum(data) & 0xFFFFFFFF:
            raise ValueError(f"block {at}: its sum is {sum(data) & 0xFFFFFFFF:08x}")
        return data

    at = (2 + count - 1) // 2
    for name in path.split("/"):
        at = longs(at)[6 + hash_of(name)]
        while at:
            here = block(at)[SIZE - 80:]
            if here[1:1 + here[0]].decode("latin-1").upper() == name.upper():
                break
            at = longs(at)[WORDS - 4]
        if not at:
            return None
    head = longs(at)
    size, out = head[WORDS - 47], b""
    while True:
        for n in range(head[2]):
            data = head[6 + TABLE - 1 - n]
            if fast:
                out += block(data)
            else:
                part = longs(data)
                out += block(data)[24:24 + part[3]]
        if not head[WORDS - 2]:
            break
        head = longs(head[WORDS - 2])
    return out[:size]


def main():
    if len(sys.argv) < 3 or sys.argv[1] not in ("floppy", "disk"):
        print("usage: amigados.py floppy|disk OUT [NAME=FILE ...]", file=sys.stderr)
        return 2
    files = {}
    for pair in sys.argv[3:]:
        name, _, path = pair.partition("=")
        with open(path, "rb") as f:
            files[name] = f.read()
    make = floppy if sys.argv[1] == "floppy" else hard_disk
    image = make("Made here", files)
    for name, data in files.items():
        if read_file(image, name, sys.argv[1] == "disk") != data:
            raise SystemExit(f"{name} does not read back")
    with open(sys.argv[2], "wb") as f:
        f.write(image)
    return 0


if __name__ == "__main__":
    sys.exit(main())
