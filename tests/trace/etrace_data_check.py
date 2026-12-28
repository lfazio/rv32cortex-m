#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""etrace_data_check.py --emu EMU --elf GUEST.elf --bin GUEST.bin - the data
trace of tests/guest/etrace-data.c, decoded and held to what others say
(docs/trace.md, stage 3).

1. The packets are read by a decoder written from chapter 15's tables, not
   from the encoder: every bit of every payload is accounted for.
2. The accesses are Spike's: it runs the same image, and its log of commits
   gives each instruction's addresses, what was stored, and through a copy of
   memory kept from that, what was loaded; the registers give an atomic's and
   a CSR's operand. Where a session begins and ends is read from the same
   log -- the writes to the control registers, which on Spike are words of
   memory -- or from the instructions the guest names for a trigger.
3. No packet could have been shorter: every form the tables allow is made for
   each access, and the one sent is of the fewest bytes.
4. Siemens' reference encoder for data trace (scripts/fetch-etrace-ref.sh),
   given the accesses, writes chapter 8's packets, whose fields are chapter
   15's behind another format: decoded by the same decoder, they are the same
   accesses. In its full modes: its compressed ones mark the first packet of
   each size as compressed, against 8.1.3.
5. Both backends leave the same bytes in the sink.

Exit 77, skipped, without Spike (scripts/fetch-spike.sh); without the
reference flow the fourth is left out, and said so.
"""

import argparse
import collections
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

LOAD, STORE, MMA_LOAD, MMA_STORE, CSR_RW, CSR_RS, CSR_RC, CAS_FAIL = range(8)
SWAP, ADD, AND, OR, XOR, MAX, MIN, SC_FAIL = range(8, 16)
NAMES = ("load store mma-load mma-store csrrw csrrs csrrc cas-fail "
         "swap add and or xor max min sc-fail").split()

# data_width_p: amocas.d moves eight bytes, with the D extension or without.
DATA_WIDTH = 64

Access = collections.namedtuple("Access", "dtype size addr data operand")
Options = collections.namedtuple("Options", "noaddr nodata full")

STD_FIELDS = (("format", 2), ("subformat", 2), ("ienable", 1), ("encoder_mode", 2),
              ("qual_status", 2), ("sijump", 1), ("implicit_return", 1),
              ("branch_predictor", 1), ("jump_target_cache", 1), ("implicit_except", 1),
              ("full_iaddress", 1), ("resync_disabled", 1), ("iret_ext", 1),
              ("time_width", 3), ("f0s_width", 2), ("return_stack_size", 3),
              ("call_counter_size", 4), ("bpred_size", 3), ("cache_size", 3),
              ("denable", 1), ("dloss", 1), ("mmacas_ext", 1), ("noaddr", 1), ("nodata", 1),
              ("full_daddress", 1), ("full_data", 1))


# ---------------------------------------------------------------------
# The decoder, from E-Trace 2.1's chapter 15
# ---------------------------------------------------------------------

class Bits:
    """A payload, read from its least significant bit, its sign beyond."""

    def __init__(self, payload):
        self.v = int.from_bytes(payload, "little", signed=True)
        self.n = 8 * len(payload)
        self.at = 0

    def take(self, n):
        r = (self.v >> self.at) & ((1 << n) - 1)
        self.at += n
        return r


def sext(v, bits):
    v &= (1 << bits) - 1
    return v - (1 << bits) if v >> (bits - 1) else v


class State:
    """The last address and the last value of each size (8.1.3)."""

    def __init__(self):
        self.addr = {}
        self.value = {}

    def clear(self):
        self.addr.clear()
        self.value.clear()


def undo(raw, code, size, st):
    """A value as `code` left it: 0 and 2 whole, 1 an XOR, 3 a difference."""
    m = (1 << (8 << size)) - 1
    if code in (1, 3):
        last = st.value[size]
        raw = raw ^ last if code == 1 else raw + last
    st.value[size] = raw & m
    return raw & m


def address(b, code, size, aligned, st):
    a = b.take(32)
    if code != 0:
        a = (a + st.addr[size]) & 0xFFFFFFFF
    st.addr[size] = a
    return ((a << size) & 0xFFFFFFFF) if aligned else a


def field(b, len_bits):
    n = 8 * (b.take(len_bits) + 1)
    return sext(b.take(n), n)


def decode(payload, o, st, data_width):
    """One packet of table 42 to 50 or 53 to 55, its type bit gone."""
    b = Bits(payload)
    fmt = b.take(2)
    data = operand = addr = None
    if fmt in (0, 1):                               # tables 42, 43, 44
        sub = b.take(2)
        dtype = 2 * fmt + (sub >> 1)
        aligned = (sub & 1) == 0
        size = b.take(2)
        code = b.take(1 if o.nodata else 2)
        if not o.nodata:
            v = sext(b.take(data_width), data_width) if o.noaddr else field(b, size)
            data = undo(v, code, size, st)
        if not o.noaddr:
            addr = address(b, code, size, aligned, st)
            if ((addr & ((1 << size) - 1)) == 0) != aligned:
                raise ValueError("said %saligned: %08x" % ("" if aligned else "not ", addr))
        return Access(dtype, size, addr, data, operand), b.at
    if fmt != 2:
        raise ValueError("format 3")
    dtype = b.take(4)
    if dtype in (CSR_RW, CSR_RS, CSR_RC):           # tables 53, 54, 55
        code = b.take(1 if o.nodata else 2)
        if not o.nodata:
            data = undo(field(b, 2), code, 2, st)
        msbs = b.take(6)
        if not o.nodata and msbs >> 4 != 3:
            operand = undo(field(b, 2), code, 2, st)
        return Access(dtype, 2, msbs << 6 | b.take(6), data, operand), b.at
    if dtype < CAS_FAIL:
        raise ValueError("subformat %d" % dtype)
    size = b.take(2)                                # tables 47 to 50
    if o.nodata or dtype == SC_FAIL:
        if not o.noaddr:
            code = b.take(1)
            addr = address(b, code, size, True, st)
        return Access(dtype, size, addr, data, operand), b.at
    code = b.take(2)
    operand = undo(field(b, size), code, size, st)
    if dtype != CAS_FAIL:
        v = sext(b.take(data_width), data_width) if o.noaddr else field(b, size)
        data = undo(v, code, size, st)
    if not o.noaddr:
        addr = address(b, code, size, True, st)
    return Access(dtype, size, addr, data, operand), b.at


# ---------------------------------------------------------------------
# Every form of an access, for the shortest
# ---------------------------------------------------------------------

def compressed(fields):
    """The bytes of (value, bits) packed from the lowest, sign-compressed."""
    v = n = 0
    for x, w in fields:
        v |= (x & ((1 << w) - 1)) << n
        n += w
    v = sext(v, n)
    size = 1
    while not -(1 << (8 * size - 1)) <= v < 1 << (8 * size - 1):
        size += 1
    return v.to_bytes(size, "little", signed=True)


def forms(a, o, st, data_width):
    """The payloads, type bit included, the tables allow for `a`."""
    size = a.size
    bits = 8 << size
    csr = CSR_RW <= a.dtype <= CSR_RC
    novalue = o.nodata or a.dtype == SC_FAIL
    aligned = (a.addr & ((1 << size) - 1)) == 0
    x = a.addr >> size if aligned else a.addr
    out = []
    for code in (0, 2, 1, 3):
        if code != 0:
            if o.full or (code == 2 and (csr or o.noaddr)):
                continue
            if novalue and (csr or o.noaddr or code != 2):
                continue
            if not csr and not o.noaddr and size not in st.addr:
                continue
            if code != 2 and size not in st.value:
                continue
        value = {"last": st.value.get(size, 0)}

        def enc(v):
            e = (v ^ value["last"] if code == 1 else v - value["last"] if code == 3 else v)
            value["last"] = v
            return sext(e, bits)

        def var(v, n):
            e = enc(v)
            k = 1
            while k < (1 << size) and sext(e, 8 * k) != e:
                k += 1
            return [(k - 1, n), (e, 8 * k)]

        ad = [((x - st.addr[size]) if code != 0 and not csr else x, 32)] if not o.noaddr else []
        diff = (1 if code else 0, 1) if novalue else (code, 2)
        f = [(1, 1)]
        if a.dtype <= MMA_STORE:
            f += [(a.dtype >> 1, 2), ((a.dtype & 1) << 1 | (0 if aligned else 1), 2), (size, 2),
                  diff]
            if not novalue:
                f += [(enc(a.data), data_width)] if o.noaddr else var(a.data, size)
            f += ad
        elif csr:
            f += [(2, 2), (a.dtype, 4), diff]
            if not novalue:
                f += var(a.data, 2)
            f += [(a.addr >> 6, 6)]
            if not novalue and (a.addr >> 10) & 3 != 3:
                f += var(a.operand, 2)
            f += [(a.addr, 6)]
        else:
            f += [(2, 2), (a.dtype, 4), (size, 2)]
            if not novalue:
                f += [diff] + var(a.operand, size)
                if a.dtype != CAS_FAIL:
                    f += [(enc(a.data), data_width)] if o.noaddr else var(a.data, size)
            elif not o.noaddr:
                f += [diff]
            f += ad
        out.append(compressed(f))
    return out


# ---------------------------------------------------------------------
# The stream
# ---------------------------------------------------------------------

def packets(data):
    i = 0
    while i < len(data):
        n = data[i] & 0x1F
        if data[i] & 0xE0:
            raise ValueError("header %02x at %d" % (data[i], i))
        if n == 0:
            i += 1
            continue
        yield data[i + 1:i + 1 + n]
        i += 1 + n


# What each session's support packets say, (ienable, denable) at a time, and
# where the first instruction trace begins: what the guest asks of each, by
# RHTI 2.4.1 and TCI 6.2.1 for those of the triggers. Two that start or stop
# together are one packet; two of the `middle` one's change the options alone;
# and one that is to be the only one traced and makes several accesses is in
# the instruction trace, and in the data trace no access of it.
BOTH, ALONE = "11 00", "01 00"
SAYS = {
    "full": (BOTH, None), "diff": (BOTH, None), "novalue": (BOTH, None),
    "novalue-full": (BOTH, None), "noaddr": (BOTH, None), "noaddr-full": (BOTH, None),
    "alone": (ALONE, None), "middle": ("10 11 11 11 10 11 10 11 10 11 00", None),
    "t-load-store": (ALONE, None), "t-exec": (BOTH, "dt_store"), "t-one": (BOTH, "dt_next"),
    "t-off": ("11 10 00", None), "t-inst": ("01 11 01 00", "dt_store"),
    "t-again": (BOTH, None), "t-fault": (ALONE, None), "v-mma-on": (BOTH, "dv_store"),
    "v-mma-one": ("10 00", "dv_next"), "v-data": (ALONE, None)}


def read_session(data, data_width, count, says):
    """[Options | None, Access, ...]: a support packet's data trace state,
    where it changes, and the accesses between. `says` is given what each
    support packet says of the two, and where each instruction trace began."""
    st = State()
    o = None
    said = None
    out = []
    for p in packets(data):
        whole = Bits(p)
        kind = whole.take(1)
        body = (whole.v >> 1).to_bytes(len(p), "little", signed=True)
        if kind == 0:
            count["instruction"] += 1
            if whole.v >> 1 & 3 != 3:
                continue
            st.clear()
            if whole.v >> 3 & 3 == 0 and says and says[-1][0] == "1" and len(says[-1]) == 2:
                says.append("%x" % ((whole.v >> 8 & 0x7FFFFFFF) << 1))
            if whole.v >> 3 & 3 != 3:
                continue
            b = Bits(body)
            f = dict((k, b.take(w)) for k, w in STD_FIELDS)
            count["support"] += 1
            if b.v >> b.at not in (0, -1) or f["mmacas_ext"] != 1 or f["dloss"] != 0:
                raise ValueError("support packet %s: %s" % (p.hex(), f))
            if f["full_daddress"] != f["full_data"]:
                raise ValueError("full addresses with compressed values")
            new = Options(f["noaddr"], f["nodata"], f["full_data"]) if f["denable"] else None
            if (f["ienable"], new) == said:
                raise ValueError("a support packet that says nothing new: %s" % f)
            said = (f["ienable"], new)
            says.append("%d%d" % (f["ienable"], f["denable"]))
            if new != o:
                out.append(new)
            o = new
            continue
        if o is None:
            raise ValueError("a data packet with data trace disabled: %s" % p.hex())
        before = State()
        before.addr.update(st.addr)
        before.value.update(st.value)
        a, used = decode(body, o, st, data_width)
        if used + 1 < whole.n - 7:
            raise ValueError("%s: %d bits, %d read" % (p.hex(), whole.n, used + 1))
        count["data"] += 1
        count[NAMES[a.dtype]] += 1
        out.append((a, p, before, o))
    return out


# ---------------------------------------------------------------------
# What Spike did
# ---------------------------------------------------------------------

class Spike:
    """The instructions of its log, and what each did to memory."""

    LINE = re.compile(r"core\s+0: 3 0x([0-9a-f]{8}) \(0x([0-9a-f]+)\)(.*)")
    TRAP = re.compile(r"core\s+0: exception (\S+).*epc 0x([0-9a-f]{8})")
    XREG = re.compile(r"\bx(\d+)\s+0x([0-9a-f]{8})")
    CSRV = re.compile(r"\bc(\d+)_\S+ 0x([0-9a-f]+)")
    SEW = re.compile(r" e(\d+) ")
    MEM = re.compile(r"mem 0x([0-9a-f]{8})(?: 0x([0-9a-f]+))?")

    def __init__(self, log, image, sym):
        self.sym = sym
        self.mem = dict(enumerate(image, 0x20000000))
        self.x = [0] * 32
        self.csr = {}
        self.unread = collections.Counter()
        self.fetch = image
        self.lines = log

    @staticmethod
    def physical(a):
        """The alias paged_ops makes of the RAM."""
        return a - 0x40000000 if a >= 0xC0000000 else a

    def load(self, a, n):
        a = self.physical(a)
        return sum(self.mem.get(a + i, 0) << 8 * i for i in range(n))

    def store(self, a, v, n):
        a = self.physical(a)
        for i in range(n):
            self.mem[a + i] = v >> 8 * i & 0xFF

    def here(self, a, v):
        """What it would be in the emulator, whose encoder is where the
        guest asks for it and not in its memory."""
        s = self.sym
        for base, real in ((s["g_no_te"], 0x0D000000), (s["g_no_ram"], 0x0D010000)):
            if base <= a < base + 64:
                a = a - base + real
            if v is not None and base <= v < base + 64:
                v = v - base + real
        if a == s.get("g_trig_mask"): # not there without triggers
            v = 0xFFFFFFFF
        return a, v

    def run(self):
        """(pc, accesses, writes): each instruction's, and the stores as
        (address, value) for the control registers. A trap's accesses are
        None; of a vector instruction's, those made before it are in a line
        of their own, before."""
        for line in self.lines:
            m = self.LINE.match(line)
            if m is None:
                t = self.TRAP.match(line)
                if t is not None and t.group(1) != "interrupt":
                    yield int(t.group(2), 16), None, []
                continue
            pc, insn = int(m.group(1), 16), int(m.group(2), 16)
            rest = m.group(3)
            mems = [(int(a, 16), int(v, 16) if v else None, len(v) // 2)
                    for a, v in self.MEM.findall(rest)]
            regs = [(int(r), int(v, 16)) for r, v in self.XREG.findall(rest)]
            csrs = dict((int(c), int(v, 16)) for c, v in self.CSRV.findall(rest))
            acc = self.accesses(insn, len(m.group(2)) == 8, mems, dict(regs), csrs, rest)
            writes = [(a, v) for a, v, n in mems if n]
            for a, v, n in mems:
                if n:
                    self.store(a, v, n)
            for r, v in regs:
                if r:
                    self.x[r] = v
            self.csr.update(csrs)
            yield pc, acc, writes

    def accesses(self, insn, wide, mems, regs, csrs, rest):
        if not wide:
            if not mems:
                return []
            f3, quad = insn >> 13, insn & 3
            size = 3 if f3 in (1, 5) else 2
            if quad not in (0, 2):
                raise ValueError("%04x reaches memory" % insn)
            return [self.one(STORE if f3 >= 5 else LOAD, size, mems)]
        op, f3, rd = insn & 0x7F, insn >> 12 & 7, insn >> 7 & 31
        rs1, rs2 = insn >> 15 & 31, insn >> 20 & 31
        if op == 0x73 and f3 != 0:
            return [self.csr_access(insn >> 20, f3, rd, rs1, regs, csrs)]
        if op == 0x0F and f3 == 2 and insn >> 20 == 4:      # cbo.zero
            base = self.x[rs1] & ~63
            for i in range(16):
                self.store(base + 4 * i, 0, 4)
            return [Access(MMA_STORE, 2, base + 4 * i, 0, None) for i in range(16)]
        if op in (0x07, 0x27) and (f3 == 0 or f3 >= 5):     # a vector's
            eew = {0: 0, 5: 1, 6: 2}[f3]
            if op == 0x07:
                if insn >> 26 & 1:                          # indexed: vtype's
                    eew = {"8": 0, "16": 1, "32": 2}[self.SEW.match(rest).group(1)]
                return [Access(MMA_LOAD, eew, a, self.load(a, 1 << eew), None)
                        for a, _, _ in mems]
            return [Access(MMA_STORE, {1: 0, 2: 1, 4: 2}[n], a, v, None) for a, v, n in mems]
        if op == 0x2F:
            return [self.atomic(insn >> 27, f3, self.x[rs1], rs2, mems)]
        if op in (0x03, 0x07):
            return [self.one(LOAD, f3 & 3, mems)]
        if op in (0x23, 0x27):
            return [self.one(STORE, f3 & 3, mems)]
        if mems:
            raise ValueError("%08x reaches memory" % insn)
        return []

    def one(self, dtype, size, mems):
        """A load's or a store's: one access, however Spike made it."""
        a = min(m[0] for m in mems)
        if dtype == LOAD:
            return Access(LOAD, size, a, self.load(a, 1 << size), None)
        got = {}
        for b, v, n in mems:
            for i in range(n):
                got[b + i] = v >> 8 * i & 0xFF
        if sorted(got) != list(range(a, a + (1 << size))):
            raise ValueError("a store of %d bytes: %s" % (1 << size, mems))
        return Access(STORE, size, a, sum(got[a + i] << 8 * i for i in range(1 << size)), None)

    def atomic(self, f5, size, a, rs2, mems):
        n = 1 << size
        stored = [m for m in mems if m[2]]
        if f5 == 3 and not stored:                          # sc that did not
            return Access(SC_FAIL, size, a, None, None)
        assert a == mems[0][0]
        if f5 == 2:
            return Access(LOAD, size, a, self.load(a, n), None)
        if f5 == 3:
            return Access(STORE, size, a, stored[0][1], None)
        kind = {1: SWAP, 0: ADD, 4: XOR, 12: AND, 8: OR, 16: MIN, 24: MIN, 20: MAX, 28: MAX,
                5: SWAP if stored else CAS_FAIL}[f5]
        operand = self.x[rs2]
        if size == 3:
            operand |= self.x[rs2 + 1] << 32
        return Access(kind, size, a, None if kind == CAS_FAIL else self.load(a, n), operand)

    def csr_access(self, csr, f3, rd, rs1, regs, csrs):
        """Its old value: rd's, or what the last write left, or for a set or
        a clear, what it became: ("made", the value it has now)."""
        operand = rs1 if f3 & 4 else self.x[rs1]
        kind = CSR_RW + (f3 & 3) - 1
        if rd != 0:
            old = regs[rd]
        elif kind == CSR_RW:
            old = 0
        elif csr in csrs:
            old = ("made", csrs[csr])
        else:
            old = self.csr[csr]
        if csr >> 10 & 3 == 3:
            operand = None
        if csr in (0x7A1, 0x7A2) and kind == CSR_RW:
            operand = "trigger"                 # 0 where there are none
        return Access(kind, 2, csr, old, operand)


# ---------------------------------------------------------------------
# The two together
# ---------------------------------------------------------------------

TD_OPTIONS = 0x000F0000


def options_of(td):
    return Options(td >> 17 & 1, td >> 16 & 1, 1 if td >> 18 & 3 == 0 else 0)


def expected(run, sym, sessions):
    """What each session's trace has: options where they change, and one
    (pc, accesses) an instruction."""
    te_at, td_at, ram_at = sym["g_no_te"], sym["g_no_te"] + 16, sym["g_no_ram"]
    te = td = 0
    out = []
    cur = None
    was = None
    names = iter(sessions)

    def state():
        return options_of(td) if td & 2 and te & 3 == 3 else None

    def note():
        nonlocal was
        if cur is not None and state() != was:
            cur.append(state())
        was = state()

    for pc, acc, writes in run:
        for a, v in writes:
            if a == ram_at and v == 3:
                name, first, last = next(names)
                cur = []
                was = None
                out.append(cur)
            elif a == ram_at and v == 1 and cur is not None and te & 2 == 0:
                cur = None
        if cur is None:
            for a, v in writes:
                te = v if a == te_at else te
                td = v if a == td_at else td
            continue
        if pc == first and acc is not None:
            td |= 2                             # the trigger's
            note()
        before = state() is not None
        for a, v in writes:
            if a == te_at:
                te = v
            if a == td_at:
                td = v
        after = state() is not None
        note()
        if before and after and acc != []:
            cur.append((pc, acc))
        if pc == last and acc is not None:
            td &= ~2
            note()
    return out


def same(got, want, o, spike):
    """Whether an access as decoded is the one expected of it."""
    addr, data = spike.here(want.addr, want.data if isinstance(want.data, int) else None)
    if got.dtype != want.dtype or got.size != want.size:
        return False
    if CSR_RW <= want.dtype <= CSR_RC:
        if got.addr != want.addr:
            return False
        if o.nodata:
            return got.data is None and got.operand is None
        if want.operand == "trigger":
            spike.unread["a trigger's CSR, whose operand is 0 on Spike"] += 1
        elif got.operand != want.operand:
            return False
        if isinstance(want.data, tuple):
            new = (got.data | want.operand if want.dtype == CSR_RS else
                   got.data & ~want.operand & 0xFFFFFFFF)
            return new == want.data[1]
        return got.data == want.data
    if got.addr != (None if o.noaddr else addr):
        return False
    if o.nodata:
        return got.data is None and got.operand is None
    return got.data == data and got.operand == want.operand


def mma_bytes(accs):
    """{address: byte} of the elements, for either's order."""
    out = {}
    for a in accs:
        for i in range(1 << a.size):
            out[a.addr + i] = None if a.data is None else a.data >> 8 * i & 0xFF
    return out


def not_options(x):
    return x is not None and not isinstance(x, Options)


def compare(got, want, spike, count):
    """The complaint, or None."""
    i = 0
    o = None
    for w in want:
        if w is None or isinstance(w, Options):
            if i >= len(got) or got[i] != w:
                return "options %s due, %s sent" % (w, got[i] if i < len(got) else "nothing")
            o = w
            i += 1
            continue
        pc, accs = w
        if not accs:
            continue
        # as many as make its bytes: Spike stores a whole register by bytes
        mine = []
        left = sum(1 << a.size for a in accs)
        while left > 0 and i + len(mine) < len(got) and not_options(got[i + len(mine)]):
            mine.append(got[i + len(mine)][0])
            left -= 1 << mine[-1].size
        n = len(mine)
        if left != 0:
            return "%08x: %s due, the trace ends or changes" % (pc, accs[0])
        if accs[0].dtype in (MMA_LOAD, MMA_STORE):
            ok = all(m.dtype == accs[0].dtype for m in mine)
            if o.noaddr:                        # in the order they were made
                ok = ok and (b"".join(m.data.to_bytes(1 << m.size, "little") for m in mine) ==
                             b"".join(a.data.to_bytes(1 << a.size, "little") for a in accs))
            else:
                b = mma_bytes(accs)
                if o.nodata:
                    b = dict.fromkeys(b)
                ok = ok and mma_bytes(mine) == b
        else:
            ok = same(mine[0], accs[0], o, spike)
        if not ok:
            return "%08x: %s due, %s sent" % (pc, accs[:4], mine[:4])
        i += n
        count["instructions"] += 1
        count["accesses"] += n
    if i != len(got):
        return "%d more than due, first %s" % (len(got) - i, got[i])
    return None


# ---------------------------------------------------------------------
# Siemens' encoder
# ---------------------------------------------------------------------

SCF = """[required]
daddress_width_p = 32
dblock_width_p = 1
data_width_p = {width}
dsize_width_p = 3
dtype_width_p = 4
iaddr_lsbs_width_p = 1
lrid_width_p = 1
lresp_width_p = 1
ldata_width_p = 32
sdata_width_p = 32
"""

UCF = """[required]
file-stem = {stem}
ip-version = 6
object-files = none
[codec]
full-daddress = true
full-data = true
no-address = {noaddr}
no-data = {nodata}
data-compress = 0
"""


def reference(ref, out, accs, o, data_width):
    """The accesses as the reference encoder writes them and the decoder
    above reads them back."""
    kept = []
    rows = ["DRETIRE,DTYPE,DADDR,DSIZE,DATA"]
    for a in accs:
        csr = CSR_RW <= a.dtype <= CSR_RC
        if a.dtype in (MMA_LOAD, MMA_STORE, CAS_FAIL, SC_FAIL):
            continue                            # chapter 8 has none of these
        if csr != (data_width == 32):
            continue                            # its lengths there are an RV64's
        data, size = a.data or 0, a.size
        if csr or a.dtype >= SWAP:
            data |= (a.operand or 0) << (8 << size)
            size += 1
        kept.append(a)
        rows.append("1,%d,%x,%d,%x" % (a.dtype, a.addr or 0, size, data))
    os.makedirs(os.path.join(out, "spike"), exist_ok=True)
    os.makedirs(os.path.join(out, "run"), exist_ok=True)
    with open(os.path.join(out, "spike", "d.spike_data_trace"), "w") as f:
        f.write("\n".join(rows) + "\n")
    run = os.path.join(out, "run")
    with open(os.path.join(run, "d.scf"), "w") as f:
        f.write(SCF.format(width=data_width))
    with open(os.path.join(run, "d.ucf"), "w") as f:
        f.write(UCF.format(stem=os.path.join(run, "d"), noaddr=str(bool(o.noaddr)).lower(),
                           nodata=str(bool(o.nodata)).lower()))
    raw = os.path.join(run, "d.te_data_raw")
    if os.path.exists(raw):
        os.remove(raw)
    r = subprocess.run([sys.executable, os.path.join(ref, "scripts", "data_encoder_model.py"),
                        "-c", "d.scf", "-u", "d.ucf"], cwd=run, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, universal_newlines=True)
    if r.returncode != 0 or not os.path.exists(raw):
        raise ValueError("the reference encoder failed: " + r.stdout[-600:])
    data = open(raw, "rb").read()
    back = []
    st = State()
    i = 0
    while i < len(data):
        n = data[i] & 0x1F
        body = Bits(data[i + 1:i + 1 + n])
        i += 1 + n
        if body.v & 15 == 15:
            continue                            # its support packet
        fmt = body.take(3)
        # chapter 8's format and subtype, in chapter 15's places
        if fmt < 4:
            head, w = fmt << 2, 4
        elif fmt == 5:
            head, w = 2 | (4 + body.take(2)) << 2, 6
        else:
            head, w = 2 | {0: SWAP, 1: ADD, 2: AND, 3: OR, 5: XOR, 6: MAX,
                           7: MIN}[body.take(3)] << 2, 6
        rest = body.v >> body.at
        back.append(decode((rest << w | head).to_bytes(40, "little", signed=True), o, st,
                           data_width)[0])
    return kept, back


# ---------------------------------------------------------------------

# What the guest reads of the registers: what a trace had not yet in memory
# once the encoder was off; trTeDataControl with every bit written, then no
# address and compression 1, then 0, and trTeDataFilters; trTeControl and
# trTeDataControl once both traces were lost, and after a reset of the
# encoder; the same two the other way about, the data trace alone lost, and
# trTeDataControl after a write of 0 to the flag and trTeEnable set where it
# is set, and after a write of 1; trTeControl with the instruction trace
# lost, started again, disabled, and enabled; and trTeDataControl in the
# session after a loss.
REGISTERS = ("00000000", "00090007", "000a0001", "00000001", "00000000",
             "0001106f", "0000000b", "00010068", "00000003",
             "0000000b", "0001006b", "00000009", "00000001",
             "0001106f", "00011069", "0001006b", "00000003")


def lost_and_told(data):
    """One session: a support packet that says data was lost, the data, and
    the end's, which does not."""
    p = [Bits(x) for x in packets(data)]
    f = []
    for b in p:
        b.take(1)
        f.append(dict((k, b.take(w)) for k, w in STD_FIELDS))
    return (len(p) >= 3 and [x.v & 1 for x in p] == [0] + [1] * (len(p) - 2) + [0] and
            (f[0]["denable"], f[0]["dloss"]) == (1, 1) and
            (f[-1]["denable"], f[-1]["dloss"]) == (0, 0))


def guest(emu, image, jit, ram):
    """The sessions a run printed. Its RAM ends where the link script's
    does, which is where Spike's stack is."""
    env = dict(os.environ, EMU_ETRACE_DATA="1")
    r = subprocess.run([emu] + (["--jit"] if jit else []) +
                       ["--ram", "0x%x" % ram, "--max-insn", "4000000", image],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env,
                       universal_newlines=True, errors="replace")
    head = re.search(r"DTRACE-BEGIN here=(\d) impl=([0-9a-f]{8}) data=([0-9a-f]{8})", r.stdout)
    end = re.search(r"DTRACE-REGS((?: [0-9a-f]{8})+)\n", r.stdout)
    if head is None or end is None or "exit=0 " not in r.stdout:
        print(r.stdout[-1500:])
        return None, None
    # what the registers read is of the emulator alone
    s = re.findall(r"DTRACE (\S+) wrap=(\d) first=(\w{8}) last=(\w{8})\n((?:[0-9a-f]+\n)*)"
                   r"DTRACE-END", r.stdout)
    return head.groups() + (end.group(1),), [(n, w, int(f, 16), int(l, 16), bytes.fromhex("".join(b.split())))
                           for n, w, f, l, b in s]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--emu", required=True)
    ap.add_argument("--elf", required=True)
    ap.add_argument("--bin", required=True)
    ap.add_argument("--isa", default="rv32imafdc_zicsr_zifencei_zicboz_zacas")
    ap.add_argument("--aligned", action="store_true", help="built -DRV32_MISALIGNED=OFF")
    ap.add_argument("--no-jit", action="store_true")
    ap.add_argument("--ref", default=os.path.join(ROOT, "build", "etrace-ref", "referenceFlow"))
    ap.add_argument("--out", default="etrace-data-check")
    a = ap.parse_args()

    spike = os.environ.get("SPIKE", os.path.join(ROOT, "build/spike/bin/spike"))
    if not os.access(spike, os.X_OK):
        print("SKIP: no Spike at", spike)
        return 77
    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)

    nm = subprocess.run(["riscv64-unknown-elf-nm", a.elf], stdout=subprocess.PIPE,
                        universal_newlines=True, check=True).stdout
    sym = dict((f[2], int(f[0], 16)) for f in (l.split() for l in nm.splitlines()) if len(f) == 3)
    ram = sym["_stack_top"] - 0x80000000
    head, sessions = guest(a.emu, a.bin, False, ram)
    if head is None:
        print("ETRACE-DATA FAIL: the guest did not finish")
        return 1
    bad = 0
    if head[0] != "1" or int(head[1], 16) >> 16 != 0x10 or head[2] != "00000001":
        print("trTeImpl %s, trTeDataControl %s: protocol 0.1 and data trace due" % head[1:3])
        bad += 1
    if tuple(head[3].split()) != REGISTERS:
        print("trTeDataControl's rules: %s, %s due" % (head[3], " ".join(REGISTERS)))
        bad += 1

    # 5. the other backend
    if not a.no_jit:
        jhead, jit = guest(a.emu, a.bin, True, ram)
        if jit != sessions or jhead != head:
            print("under the JIT: %d sessions of %d, registers%s" %
                  (len(jit or []), len(sessions), jhead and jhead[3]))
            for x, y in zip(sessions, jit or []):
                if x != y:
                    print("session %s: %d bytes interpreted, %d under the JIT" %
                          (x[0], len(x[4]), len(y[4])))
            bad += 1
        else:
            print("under the JIT: the same %d bytes" % sum(len(s[4]) for s in jit))

    if sessions[-1][0] != "loss" or not lost_and_told(sessions.pop()[4]):
        print("a sink that filled: the next trace does not say what was lost")
        bad += 1

    # 2. Spike
    image = open(a.bin, "rb").read()
    log = os.path.join(out, "spike.log")
    r = subprocess.run([spike, "--isa=" + a.isa + ("" if a.aligned else "_zicclsm"),
                        "-m0x80000000:0x800000,0x20000000:0x100000", "--instructions=600000",
                        "-l", "--log-commits", "--log=" + log, a.elf],
                       stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, universal_newlines=True, errors="replace")
    if "DTRACE-ALL" not in r.stdout or "here=0" not in r.stdout:
        print("ETRACE-DATA FAIL: Spike did not finish:", r.stdout[-300:])
        return 1
    model = Spike(open(log, errors="replace"), image, sym)
    due = expected(model.run(), sym, [(s[0], s[2], s[3]) for s in sessions])
    os.remove(log)
    if len(due) != len(sessions):
        print("%d sessions here, %d on Spike" % (len(sessions), len(due)))
        bad += 1

    ref = os.path.abspath(a.ref)
    has_ref = os.path.exists(os.path.join(ref, "scripts", "data_encoder_model.py"))
    kinds = collections.Counter()
    count = collections.Counter()
    refs = 0
    for (name, wrap, _, _, data), want in zip(sessions, due):
        if wrap != "0":
            print("session %s: the sink wrapped" % name)
            bad += 1
            continue
        # 1. the decoder
        try:
            says = []
            got = read_session(data, DATA_WIDTH, kinds, says)
        except (ValueError, KeyError) as e:
            print("session %s: not a packet of chapter 15's: %r" % (name, e))
            bad += 1
            continue
        begun, at = SAYS[name]
        if " ".join(x for x in says if len(x) == 2) != begun:
            print("session %s: said %s, %s due" % (name, " ".join(says), begun))
            bad += 1
        first = [i for i, x in enumerate(says) if len(x) == 2 and x[0] == "1"][:1]
        if at is not None and (not first or
                               says[first[0] + 1:][:1] != ["%x" % sym[at]]):
            print("session %s: %s, the instruction trace due from %x" % (name, says, sym[at]))
            bad += 1
        why = compare(got, want, model, count)
        if why is not None:
            print("session %s: %s" % (name, why))
            bad += 1
        # 3. the shortest
        accs = [g for g in got if not_options(g)]
        for (acc, p, st, o), w in zip(accs, flat(want, accs)):
            f = forms(whole(acc if w is None else w, p, o), o, st, DATA_WIDTH)
            count["forms"] += len(f)
            best = min(f, key=len)
            if p != best:
                print("session %s: %s sent as %s, %s would do" % (name, acc, p.hex(),
                                                                 best.hex()))
                bad += 1
                break
        # 4. the reference encoder
        if has_ref and accs and accs[0][3].full:
            for width in (32, 64):
                kept, back = reference(ref, out, [x[0] for x in accs], accs[0][3], width)
                refs += len(kept)
                if kept != back:
                    n = next((i for i, (x, y) in enumerate(zip(kept, back)) if x != y),
                             min(len(kept), len(back)))
                    print("session %s: the reference's %d, this %d, first apart %s and %s" %
                          (name, len(back), len(kept), back[n:n + 1], kept[n:n + 1]))
                    bad += 1

    print("sessions %d, packets %d of instructions and %d of data, support %d" %
          (len(sessions), kinds["instruction"], kinds["data"], kinds["support"]))
    print("accesses " + ", ".join("%s %d" % (n, kinds[n]) for n in NAMES))
    print("as Spike's: %d accesses of %d instructions; %d forms tried" %
          (count["accesses"], count["instructions"], count["forms"]))
    for k, v in model.unread.items():
        print("not compared: %d of %s" % (v, k))
    print("the reference encoder's: %s" % ("%d" % refs if has_ref else "left out, not there"))
    vec = "zve32x" in a.isa
    for i, n in enumerate(NAMES):
        if kinds[n] == 0 and not (i == MMA_LOAD and not vec):
            print("no %s in any session" % n)
            bad += 1
    print("ETRACE-DATA %s" % ("PASS" if bad == 0 else "FAIL"))
    return 1 if bad else 0


def whole(acc, p, o):
    """With something in place of what the options leave out, which the
    forms do not hold: but for whether the address is aligned, which the
    packet says with no address behind it."""
    if acc.addr is None:
        acc = acc._replace(addr=p[0] >> 3 & 1 if acc.dtype <= MMA_STORE else 0)
    return acc._replace(data=0) if o.nodata else acc


def flat(want, accs):
    """Spike's access beside each decoded, where it has all the values the
    packet leaves out; None where the packet's own will do."""
    todo = []
    for w in want:
        if not_options(w) and w[1]:
            todo += w[1]
    todo += [None] * (len(accs) - len(todo))
    for w, (g, _, _, _) in zip(todo, accs):
        if (w is None or w.dtype in (MMA_LOAD, MMA_STORE) or w.dtype != g.dtype or
                w.operand == "trigger"):
            yield None
        else:
            yield g._replace(addr=w.addr if g.addr is None else g.addr)


if __name__ == "__main__":
    sys.exit(main())
