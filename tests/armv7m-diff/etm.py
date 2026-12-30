#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""etm.py - the frames of a TPIU (CoreSight architecture, D4.2), the packets of an
ETMv4 (IHI 0064, 6.4), and etm.c's as a line a test.

    tests/armv7m-diff/etm.py FILE [--raw]     # each test, or each packet

Both decoders are written from the specifications, and know nothing of the
emulator's encoder. What cannot be a packet is said, and never skipped in silence.
"""

import sys


def frames(data):
    """(source, byte) of a formatted stream whose first byte is a frame's first, or
    part of a synchronization."""
    i, source, n = 0, 0, len(data)
    while i < n:
        if data[i:i + 4] == b"\xff\xff\xff\x7f":
            i += 4
            continue
        if data[i:i + 2] == b"\xff\x7f":
            i += 2
            continue
        f = data[i:i + 16]
        if len(f) < 16:
            return
        i += 16
        for k in range(8):
            late = f[15] >> k & 1
            if f[2 * k] & 1:
                old, source = source, f[2 * k] >> 1
                if k < 7:
                    yield (old if late else source, f[2 * k + 1])
            else:
                yield (source, f[2 * k] | late)
                if k < 7:
                    yield (source, f[2 * k + 1])


def fmt_atoms(h):
    """The atoms of a header byte, the oldest first, or None."""
    pick = lambda v, n: "".join("NE"[v >> k & 1] for k in range(n))
    if h & 0xFE == 0xF6:
        return pick(h, 1)
    if h & 0xFC == 0xD8:
        return pick(h, 2)
    if h & 0xF8 == 0xF8:
        return pick(h, 3)
    if h & 0xFC == 0xDC:
        return ("NEEE", "NNNN", "NENE", "ENEN")[h & 3]
    if h in (0xF5, 0xD5, 0xD6, 0xD7):
        return {0xF5: "NEEEE", 0xD5: "NNNNN", 0xD6: "NENEN", 0xD7: "ENENE"}[h]
    if h & 0xC0 == 0xC0 and h & 0x1F <= 0x14:
        return "E" * ((h & 0x1F) + 3) + "EN"[h >> 5 & 1]
    return None


def fmt_results(token, bits):
    """The results of conditional instructions in a field of tokens of two bits, the
    oldest first (table 6-17: this ETM traces pass or fail)."""
    return "".join("FP?."[token >> k & 3] for k in range(0, bits, 2)).rstrip(".")


class Cut(Exception):
    pass


class Packets:
    """The packets of one stretch of ETMv4 trace. `commits`: a cycle count says how many
    elements it commits, as TRCIDR0.COMMOPT clear has it (the M7's, whose elements are
    speculative; an M33's or an M55's never are)."""

    commits = True

    def __init__(self, data):
        self.d, self.i = data, 0
        self.regs = [(0, 1)] * 3        # the last three addresses, and their set
        self.threshold = 0

    def byte(self):
        if self.i >= len(self.d):
            raise Cut
        self.i += 1
        return self.d[self.i - 1]

    def field(self, most=10):
        v = shift = 0
        for _ in range(most):
            b = self.byte()
            v |= (b & 0x7F) << shift
            shift += 7
            if not b & 0x80:
                break
        return v

    def address(self, h):
        """An address packet whose header is h: its name and its address."""
        ctx = ""
        if 0x90 <= h <= 0x92:
            name, at = "match%d" % (h & 3), self.regs[h & 3]
        elif h in (0x95, 0x96):
            s = 2 if h == 0x95 else 1
            b = self.byte()
            v, bits = (b & 0x7F) << s, 7 + s
            if b & 0x80:
                v |= self.byte() << bits
                bits += 8
            name = "short%d" % (bits - s)
            at = (self.regs[0][0] >> bits << bits | v, h - 0x95)
        elif h in (0x9A, 0x9B, 0x82, 0x83):
            b = [self.byte() for _ in range(4)]
            if h & 1:
                v = (b[0] & 0x7F) << 1 | b[1] << 8
            else:
                v = (b[0] & 0x7F) << 2 | (b[1] & 0x7F) << 9
            name, at = "long", (v | b[2] << 16 | b[3] << 24, h & 1)
            if h < 0x90:
                ctx = "/ctx" + self.context()
        else:
            return None
        self.regs = [at] + self.regs[:2]
        return (name + ctx, at)

    def context(self):
        c = self.byte()
        text = "%02x" % c
        if c & 0x40:
            text += ":v%x" % self.byte()
        if c & 0x80:
            text += ":c%02x%02x%02x%02x" % tuple(self.byte() for _ in range(4))
        return text

    def __iter__(self):
        while self.i < len(self.d):
            at = self.i
            try:
                yield self.one()
            except Cut:
                yield ("cut", self.d[at:].hex())
                return

    def one(self):
        h = self.byte()
        if h == 0:
            b = self.byte()
            if b == 3:
                return ("discard", None)
            if b == 5:
                return ("overflow", None)
            if b == 0:
                zeros = 2
                while (b := self.byte()) == 0:
                    zeros += 1
                if zeros == 11 and b == 0x80:
                    return ("async", None)
                return ("?", "%d noughts, %02x" % (zeros, b))
            return ("?", "00%02x" % b)
        if h == 1:
            ctl = self.field()
            v = []
            for bit, name in enumerate(("info", "key", "spec", "cyct")):
                if ctl >> bit & 1:
                    v.append("%s=%x" % (name, self.field()))
            if ctl >> 3 & 1:
                self.threshold = int(v[-1].split("=")[1], 16)
            self.regs = [(0, 0)] * 3
            return ("info", ",".join(v) + (",ctl=%x" % ctl if ctl > 15 else ""))
        if h in (2, 3):
            v = shift = 0
            for k in range(9):
                b = self.byte()
                v |= (b if k == 8 else b & 0x7F) << shift
                shift += 7
                if k == 8 or not b & 0x80:
                    break
            return ("ts", (v, self.field(3) if h & 1 else None))
        if h == 4:
            return ("on", None)
        if h == 6:
            b = self.byte()
            kind, how, p = b >> 1 & 31, b >> 5 & 2 | b & 1, 0
            if b & 0x80:
                c = self.byte()
                kind |= (c & 31) << 5
                p = c >> 5 & 1
            a = self.address(self.byte())
            return ("exc", (kind, how, p, a)) if a else ("?", "exc address")
        if h == 7:
            return ("ret", None)
        if h in (0x0C, 0x0D):
            b = self.byte()
            return ("cc2", (h & 1, b >> 4, b & 15))
        if h in (0x0E, 0x0F):
            commit = self.field() if self.commits else 0
            return ("cc1", (commit, None if h & 1 else self.field(3)))
        if h & 0xF0 == 0x10:
            return ("cc3", (h >> 2 & 3, h & 3))
        if h == 0x2D:
            return ("commit", self.field())
        if h in (0x2E, 0x2F):
            return ("cancel%s" % ("+mis" if h & 1 else ""), self.field())
        if h & 0xFC == 0x30:
            return ("mis", ("", "E", "EE", "N")[h & 3])
        if h & 0xFC == 0x34:
            return ("cancel1+mis", ("", "E", "EE", "N")[h & 3])
        if h & 0xF8 == 0x38:
            return ("cancel%d+mis" % ((h >> 1 & 3) + 2), "E" if h & 1 else "")
        if h == 0x43:
            return ("cond-flush", None)
        if h & 0xF8 == 0x48:
            return ("cond", fmt_results(h, 2) + ("/skip" if h & 4 else ""))
        if h & 0xF0 == 0x50:
            return ("cond", fmt_results((h & 15) << 8 | self.byte(), 12))
        if h == 0x70:
            return ("ignore", None)
        if 0x71 <= h <= 0x7F:
            return ("event", h & 15)
        if h in (0x80, 0x81):
            return ("ctx", self.context() if h & 1 else "same")
        a = self.address(h)
        if a:
            return ("addr", a)
        atoms = fmt_atoms(h)
        if atoms:
            return ("atom", atoms)
        return ("?", "%02x" % h)


def place(at, base):
    v, thumb = at
    off = (v - base) & 0xFFFFFFFF
    return ("+%x" % off if off < 0x1000 else "%x" % v) + ("" if thumb else "/is0")


def text(p, base=0):
    name, v = p
    if name == "addr":
        return "%s=%s" % (v[0], place(v[1], base))
    if name == "exc":
        kind, how, p, a = v
        return "exc%x%s%s:%s=%s" % (kind, "" if how == 1 else "/%d" % how,
                                    "/p" if p else "", a[0], place(a[1], base))
    if name == "atom":
        return v
    if v is None or v == "":
        return name
    if isinstance(v, tuple):
        return name + "=" + ",".join("-" if x is None else "%x" % x for x in v)
    return "%s=%s" % (name, v if isinstance(v, str) else "%x" % v)


def tests(data):
    """tests_at(), from where the frames begin: at the first byte, but on a part that
    had half of one left from the program before, or where its first bytes had gone when
    the probe began to listen. What is missing of a frame is put back as nothing, for the
    rest of it to be read."""
    best = []
    for k in range(16):
        got = tests_at(bytes(k) + data)
        if [n & LOOSE - 1 for n, _ in got[:20]] == list(range(1, 1 + len(got[:20]))) \
                and got:
            return got
        best = max(best, got, key=len)
    return best


LOOSE = 0x8000      # etm.c's: where things fall in this one is the time's


def tests_at(data):
    """(number, the ETM's bytes) of each test: what came after its number on the
    ITM's port 31 and before the next one's."""
    itm, etm = bytearray(), []
    for source, b in frames(data):
        if source == 1:
            itm.append(b)
        elif source in (2, 0x55):
            etm.append((len(itm), b))
    marks, at = [], 0
    while at < len(itm):                # words of port 31, and no more than words
        if itm[at] == 0xFB and at + 5 <= len(itm):
            marks.append((at + 5, int.from_bytes(itm[at + 1:at + 5], "little")))
            at += 5
        elif itm[at] & 7 in (1, 2, 3):
            at += 1 + (4 if itm[at] & 3 == 3 else itm[at] & 3)
        else:
            at += 1
    out, k = [], 0
    for m, (start, number) in enumerate(marks):
        end = marks[m + 1][0] if m + 1 < len(marks) else 1 << 62
        while k < len(etm) and etm[k][0] < start:
            k += 1
        got = bytearray()
        while k < len(etm) and etm[k][0] < end:
            got.append(etm[k][1])
            k += 1
        if number != 0xFFFF:
            out.append((number, bytes(got)))
    return out


def tight(packets, base):
    """Each packet as it is, but that a run of atoms is one word: how many a packet
    has is when the part let it go."""
    out, atoms = [], ""
    for i, p in enumerate(packets):
        if p[0] == "atom":
            atoms += p[1]
            continue
        if p[0] == "commit" and packets[i + 1:i + 2] == [("on", None)]:
            continue            # the part says it here or lets it be understood
        if atoms:
            out.append(atoms)
            atoms = ""
        out.append(text(p, base))
    return " ".join(out + ([atoms] if atoms else []))


def loosely(packets, base):
    """What the time has no part in: the atoms, the places and the exceptions in
    their order, the first timestamp's place, and then whether there were cycle
    counts, others of the timestamps, events, and synchronizations on the way -- with
    how each of those is, up to the address that it needs."""
    out, atoms, seen, sync, results = [], "", {}, None, ""
    for i, p in enumerate(packets):
        name = p[0]
        if name == "atom":
            atoms += p[1]
            if sync is not None:
                sync.append("atom")
            continue
        if name == "async" and i:
            sync = []
        if sync is not None:
            sync.append(text(p).split("=+")[0] if name != "addr" else p[1][0])
            if name == "addr" or len(sync) > 4:
                seen["again " + " ".join(sync)] = 1
                sync = None
            continue
        if name == "cond":
            results += p[1]
            continue
        if name in ("cc1", "cc2", "cc3"):
            known = name != "cc1" or p[1][1] is not None
            seen["counts" if known else "counts from nowhere" if "counts" not in seen
                 else "counts lost"] = 1
            continue
        if name == "ts" and "ts" in seen or name == "event":
            seen[name if name == "ts" else text(p)] = 1
            continue
        if name == "commit":
            continue                # which a count may have said
        if atoms:
            out.append(atoms)
            atoms = ""
        if name == "ts":
            seen["ts"] = 1
            out.append("ts")
        elif name in ("addr", "exc"):
            t = text(p, base)       # an address, however few bytes it took
            out.append(t.split(":")[0] + ":" + place(p[1][3][1], base)
                       if name == "exc" else place(p[1][1], base))
        else:
            out.append(text(p, base))
    if results:
        seen["results " + results] = 1
    return " ".join(out + ([atoms] if atoms else []) + ["; " + ", ".join(sorted(seen))])


def line(n, b, base):
    p = list(Packets(b))
    how = loosely if n & LOOSE else tight
    return "t etm-%d %s\n" % (n & LOOSE - 1, how(p, base) if p else "nothing")


def lines(data, base=0x20040000, commits=True):
    Packets.commits = commits
    return "".join(line(n, b, base) for n, b in tests(data))


if __name__ == "__main__":
    with open(sys.argv[1], "rb") as f:
        whole = f.read()
    if "--raw" in sys.argv:
        for n, b in tests(whole):
            print(n, b.hex())
    else:
        sys.stdout.write(lines(whole))
