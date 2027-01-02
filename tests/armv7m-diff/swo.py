#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""swo.py - the bytes of an ITM as packets (Armv7-M ARM, appendix D4), and
swo.c's as a line a test.

    tests/armv7m-diff/swo.py FILE      # each packet, one a line

The decoder is written from the appendix, and knows nothing of the emulator's
encoder. A byte that is no packet's is said, and never skipped in silence.
"""

import sys


def packets(data):
    """(name, value or values) of each packet; what cannot be one is "?"."""
    i, n = 0, len(data)
    while i < n:
        h = data[i]
        i += 1
        if h == 0:
            zeros = 1
            while i < n and data[i] == 0:
                zeros, i = zeros + 1, i + 1
            if zeros >= 5 and i < n and data[i] == 0x80:
                i += 1
                yield ("sync", zeros)
            else:
                yield ("?", (0, zeros))
            continue
        ss = h & 3
        if ss == 0:
            if h == 0x70:
                yield ("overflow", None)
                continue
            body, more = [], bool(h & 0x80)
            while more and i < n:
                body.append(data[i])
                more = bool(data[i] & 0x80) and len(body) < 6
                i += 1
            v = sum((b & 0x7F) << (7 * k) for k, b in enumerate(body))
            if h & 0xF == 0:
                yield ("time", (v if h & 0x80 else h >> 4 & 7, h >> 4 & 3 if h & 0x80 else 0))
            elif h & 0xDF == 0x94:
                yield ("gtime%d" % (2 if h & 0x20 else 1), v)
            elif h & 0x8F == 0x08:
                yield ("page", h >> 4 & 7)
            else:
                yield ("?", (h, v))
            continue
        size = 4 if ss == 3 else ss
        if i + size > n:
            yield ("cut", (h, n - i))
            return
        v = int.from_bytes(data[i:i + size], "little")
        i += size
        a = h >> 3
        if not h & 4:
            yield ("stim", (a, size, v))
        elif a == 0 and size == 1:
            yield ("events", v)
        elif a == 1 and size == 2:
            yield ("exc", (v & 0x1FF, v >> 12 & 3))
        elif a == 2 and size in (1, 4):
            yield ("sleep", v) if size == 1 else ("sample", v)
        elif 8 <= a <= 15:
            yield (("addr" if a & 1 else "pc"), ((a >> 1) & 3, size, v))
        elif 16 <= a <= 23:
            yield (("write" if a & 1 else "read"), ((a >> 1) & 3, size, v))
        else:
            yield ("?", (h, v))


def unframed(data):
    """swo8.c's bytes, which a formatter has put in frames with the ETM's (etm.py)."""
    import etm

    best = b""
    for k in range(16):     # as etm.tests(): where the first of a frame is
        got = bytes(b for source, b in etm.frames(bytes(k) + data) if source == 1)
        marks = [p[1][2] for p in packets(got) if p[0] == "stim" and p[1][0] == 31]
        if len(marks) > len(best):
            best = marks
            out = got
    return out if best else b""


def text(p, bases=()):
    """A packet in words; a pc and an address as an offset from what the
    program said is its code, its data or its vectors."""
    name, v = p
    if name == "stim":
        return "stim%d.%d=%x" % v
    if name == "exc":
        return "%s%d" % ({1: "enter", 2: "exit", 3: "return", 0: "exc?"}[v[1]], v[0])
    if name in ("pc", "addr"):
        n, size, x = v
        if name == "pc" and size < 4 and x & 1:
            return "match%d" % n    # ARMv8-M's: the comparator has it, and no more
        if size == 1:
            return "%s%d.1=%02x" % (name, n, x)     # swo8.c's are where it is known
        few = "" if name == "addr" or size == 4 else ".%d" % size
        for word, base in zip(("ops", "buf", "vec", "loop", "ops8", "page"), bases):
            off = (x - base) & ((1 << 8 * size) - 1)
            if name == "addr" and word == "ops" and len(bases) > 4:
                continue            # swo8.c's are in none of it
            if off < (0x200 if word[:3] == "ops" else 0x100) and word != "loop":
                return "%s%d%s=%s+%x" % (name, n, few, word, off)
        return "%s%d=%x" % (name, n, x)
    if name in ("read", "write"):
        n, size, x = v
        for word, base in zip(("ops", "buf", "vec"), bases):
            if size == 4 and 0 <= x - base < 0x100:
                return "%s%d.%d=%s+%x" % (name, n, size, word, x - base)
        return "%s%d.%d=%0*x" % (name, n, size, 2 * size, x)
    if name == "time":
        return "time" if v[0] < 0x10000 else "long-time:%d" % v[1]
    if name == "?":
        return "?%02x:%x" % v
    return name if v is None else "%s=%x" % (name, v) if isinstance(v, int) else name + str(v)


def lines(data):
    """`t swo-N packets...` of each test of swo.c."""
    bases, out, cur = [], [], None
    for p in packets(data):
        if p[0] == "stim" and p[1][0] == 30 and cur is None:
            bases.append(p[1][2])
            continue
        if p[0] == "stim" and p[1][0] == 31:
            if p[1][2] == 0xFFFF and not bases:
                continue        # swo8.c's first, which may not arrive
            if p[1][2] == 0xFFFF:
                cur = None
                out.append(["swo-end"])
                break
            cur = ["swo-%d" % p[1][2]]
            out.append(cur)
            continue
        if cur is None:
            continue
        if p[0] == "stim" and p[1][0] == 28:
            cur.append("|")     # an operation is over
            continue
        if p[0] == "stim" and p[1][0] == 29:
            # Samples: as many as the time there was for them, which is the
            # part's speed and so is not said, or how far from it.
            words, seen = sorted(set(cur[1:])), len(cur) - 1
            cur[1:] = words + ["as-many" if seen == p[1][2] else
                               "%d-for-%d" % (seen, p[1][2])]
            continue
        pc = p[1] if p[0] == "sample" else p[1][2] if p[0] == "pc" else 0
        if len(bases) > 3 and 0 <= pc - bases[3] < 8:
            # Which of the loop's is the moment's, and not the unit's.
            cur.append(p[0] + "=loop")
            continue
        cur.append(text(p, bases))
    return "".join("t %s %s\n" % (c[0], " ".join(c[1:]) or "nothing") for c in out)


if __name__ == "__main__":
    for q in packets(open(sys.argv[1], "rb").read()):
        print(text(q))
