#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""etrace_check.py - the E-Trace encoder against the specification's own
reference flow (docs/trace.md).

    tests/trace/etrace_check.py --emu RUNNER --elf GUEST.elf [--bin GUEST.bin]
                                [--ref build/etrace-ref/referenceFlow]
                                [--out DIR] [--jit] [--resync N]
                                [--std-support]

Runs the guest (tests/guest/etrace.c, or any that prints its sink between
ETRACE-BEGIN and ETRACE-END) with EMU_ETRACE_RHTI set, so the encoder also
writes the hart-to-encoder rows it was fed -- a file a session of tracing,
the sink's packets split at each session's first support packet -- and
asks, of every session:

  1. **Same packets.** The reference encoder (encoder_model.py), fed those
     rows, writes its raw packet stream; this encoder's, read back from the
     guest's sink, must be the same, packet for packet. The one difference
     allowed is the header's bits 6:5: the encapsulation calls them flow
     and this encoder writes 0, where the reference flow, older than it,
     writes its own message type, 2.
  2. **The right instructions.** The reference decoder (decoder_model.py)
     decodes this encoder's packets with the ELF, and the addresses it
     reports must be the rows' retired instructions, in order.
  3. **Something to decode.** At least one of each packet kind the guest is
     written to provoke -- a support, a sync, a trap, a branch map, an
     address -- so a stream that degenerated to syncs would not pass.
  4. **The rows are the hart's** (with --trace-emu, a runner built
     -DEMU_ENABLE_TRACE=ON): the rows' instructions, interrupts aside, are
     a window of the interpreter's own per-instruction trace, exactly --
     the one reading of the hart that is not the encoder's. The rows are
     the run's under test, so under --jit they are stage 2's, made by
     walking the image between the blocks' reports.
  5. **Where the triggers put it.** The guest's line names, for each
     session Sdtrig's trace actions start and stop, the instruction the
     decoder must begin with and the one it must end with, and how many
     format 1 or 2 packets must carry a notification (their notify bit
     not the address's top); and how many sessions there must be, which
     a trigger that must start nothing (trTeInstTrigEnable clear, a load
     that faults) would make one more. And what mcontrol kept of each
     action written (acts=), and that trTeControl still holds
     trTeInstTrigEnable and not trTeInstTracing at the end (tc=).
  6. **The backends agree** (with --jit): the same guest with
     EMU_ETRACE_STAND_ASIDE set -- translated code off while tracing, the
     interpreter feeding the encoder, as in stage 1 -- and without --jit
     writes the same rows and the same sink, byte for byte, and retires
     the same count: a store that turns tracing on or off ends its block,
     so all three start and stop where the interpreter does. And the run
     under test walked (stage 2 ran) and never lost its place.

The reference flow is fetched by scripts/fetch-etrace-ref.sh (BSD-2).
With --std-support the encoder writes chapter 13's Standard Support
Packet (EMU_ETRACE_STD_SUPPORT=1), which neither reference reads: each one
is read here from chapter 13's table, every field must be what this
encoder can say -- enabled at a session's start, qualification ended at
its stop (ended_rep or ended_ntr), no optional mode, no size -- and the bytes must be the fields
compressed as chapter 7 says; then it is rewritten in chapter 7's form,
and the five checks run on the rest as before. trTeImpl must say
protocol 0.1 then, 0.0 without (the guest prints it, te=).

Exit 0 and "ETRACE-CHECK PASS" when all of them hold.
"""

import argparse
import collections
import os
import re
import shutil
import subprocess
import sys

SCF = """[Required Attributes]
arch_p=0
bpred_size_p=0
cache_size_p=0
call_counter_size_p=0
context_width_p=0
time_width_p=0
ecause_width_p=5
f0s_width_p=0
iaddress_lsb_p=1
iaddress_width_p=32
nocontext_p=1
notime_p=1
privilege_width_p=2
return_stack_size_p=0
sijump_p=0
[Optional Filtering Attributes]
comparators_p=0
filters_p=0
ecause_choice_p=5
filter_context_p=0
filter_time_p=0
filter_excint_p=0
filter_privilege_p=0
filter_tval_p=0
[Other Recommended Attributes]
ctype_width_p=2
ilastsize_width_p=1
itype_width_p=3
iretire_width_p=3
retires_p=1
taken_branches_p=1
impdef_width_p=1
"""

UCF = """[required]
file-stem = {stem}
debug-flags = 0
ip-version = 6
object-files = {elf}
[codec]
cycle-accurate = false
resync-max = {resync}
full-address = false
implicit-except = false
si-jump = false
implicit-return = false
branch-prediction = false
jump-target-cache = false
[flags]
print-set-pc = false
use-rv32-isa = true
"""


# Chapter 13's Standard Support Packet, from its table (E-Trace 2.1, 13.1),
# and chapter 7's support packet as the reference flow writes and reads it.
STD_FIELDS = (("format", 2), ("subformat", 2), ("ienable", 1), ("encoder_mode", 2),
              ("qual_status", 2), ("sijump", 1), ("implicit_return", 1),
              ("branch_predictor", 1), ("jump_target_cache", 1), ("implicit_except", 1),
              ("full_iaddress", 1), ("resync_disabled", 1), ("iret_ext", 1),
              ("time_width", 3), ("f0s_width", 2), ("return_stack_size", 3),
              ("call_counter_size", 4), ("bpred_size", 3), ("cache_size", 3),
              ("denable", 1), ("dloss", 1), ("mmacas_ext", 1), ("noaddr", 1), ("nodata", 1),
              ("full_daddress", 1), ("full_data", 1))
CH7_FIELDS = (("format", 2), ("subformat", 2), ("ienable", 1), ("encoder_mode", 1),
              ("qual_status", 2), ("ioptions", 5), ("denable", 1), ("dloss", 1),
              ("doptions", 4))


def unpack(payload, fields):
    """The fields of a sign-compressed payload, least significant first."""
    v = int.from_bytes(payload, "little")
    n = 8 * len(payload)
    if v >> (n - 1):
        v |= -1 << n
    out = {}
    for name, w in fields:
        out[name] = v & ((1 << w) - 1)
        v >>= w
    return out


def pack(values, fields):
    """The fields packed, sign-compressed to whole bytes (chapter 7)."""
    v, n = 0, 0
    for name, w in fields:
        v |= (values.get(name, 0) & ((1 << w) - 1)) << n
        n += w
    msb = (v >> (n - 1)) & 1
    keep = n
    while keep > 1 and ((v >> (keep - 2)) & 1) == msb:
        keep -= 1
    nbytes = (keep + 7) // 8
    if msb:
        v |= ((1 << (8 * nbytes)) - 1) & ~((1 << n) - 1)
    return (v & ((1 << (8 * nbytes)) - 1)).to_bytes(nbytes, "little")


def untyped(p):
    """A payload without the type bit an encoder with data trace puts first
    (the encapsulation's 3.3), which must say instruction trace."""
    v = int.from_bytes(p, "little", signed=True)
    if v & 1:
        raise ValueError("a data trace packet: %s" % p.hex())
    v >>= 1
    n = 1
    while not -(1 << (8 * n - 1)) <= v < 1 << (8 * n - 1):
        n += 1
    return v.to_bytes(n, "little", signed=True)


def std_to_ch7(session, data=False):
    """A session's packets with each Standard Support Packet checked and
    rewritten in chapter 7's form: (packets, complaints). `data`: of an
    encoder that has data trace, which is off here, its options 0."""
    out, bad = [], []
    for i, (h, p) in enumerate(session):
        if kind(p) != "f33":
            out.append((h, p))
            continue
        f = unpack(p, STD_FIELDS)
        start = i == 0
        want = dict((name, 0) for name, _ in STD_FIELDS)
        # a session's end: ended_rep, or ended_ntr after a report the
        # discontinuity sent anyway (7.5.1)
        end_qual = f["qual_status"] if f["qual_status"] in (1, 3) else 1
        want.update(format=3, subformat=3, ienable=1 if start else 0,
                    qual_status=0 if start else end_qual)
        if data:
            want.update(mmacas_ext=1, full_daddress=1, full_data=1)
        if f != want:
            bad.append("packet %d: %s" % (i, ", ".join(
                "%s %d (want %d)" % (k, f[k], want[k]) for k in want if f[k] != want[k])))
        if pack(f, STD_FIELDS) != p:
            bad.append("packet %d: %s is not its fields compressed (%s)" %
                       (i, p.hex(), pack(f, STD_FIELDS).hex()))
        q = pack(dict((k, f[k]) for k in ("format", "subformat", "ienable", "encoder_mode",
                                          "qual_status", "denable", "dloss")), CH7_FIELDS)
        out.append(((h & ~0x1F) | len(q), q))
    return out, bad


def packets(data):
    """(header without bits 6:5, payload) for each packet; null packets skipped."""
    out = []
    i = 0
    while i < len(data):
        h = data[i]
        n = h & 0x1F
        if n == 0:
            i += 1
            continue
        out.append((h & 0x9F, bytes(data[i + 1:i + 1 + n])))
        i += 1 + n
    return out


def kind(payload):
    """The packet's format (and subformat for format 3), from its first bits."""
    b0 = payload[0]
    fmt = b0 & 3
    if fmt == 3:
        return "f3%d" % ((b0 >> 2) & 3)
    return "f%d" % fmt


def map_bits(branches):
    """The branch map's width for a count (chapter 7, format 1)."""
    return (31 if branches == 0 else 1 if branches == 1 else 3 if branches <= 3 else
            7 if branches <= 7 else 15 if branches <= 15 else 31)


def notifications(session):
    """Format 1 and 2 packets with an address whose notify bit is not the
    address's top bit: those reporting a notification (chapter 7.6.1)."""
    n = 0
    for _, p in session:
        k = kind(p)
        if k not in ("f1", "f2"):
            continue
        v = int.from_bytes(p, "little")
        nb = 8 * len(p)
        if v >> (nb - 1):
            v |= -1 << nb  # sign-extended, as compressed
        at = 2
        if k == "f1":
            branches = (v >> 2) & 31
            if branches == 0:
                continue  # 31 branches and no address
            at = 7 + map_bits(branches)
        msb = (v >> (at + 30)) & 1
        notify = (v >> (at + 31)) & 1
        n += notify != msb
    return n


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--emu", required=True)
    ap.add_argument("--elf", required=True)
    ap.add_argument("--bin", help="the image the runner loads (default: --elf)")
    ap.add_argument("--ref", default=os.path.join(os.path.dirname(__file__), "..", "..",
                                                  "build", "etrace-ref", "referenceFlow"))
    ap.add_argument("--out", default="/tmp/etrace-check")
    ap.add_argument("--jit", action="store_true")
    ap.add_argument("--resync", type=int, default=0, help="trTeInstSyncMax the guest sets")
    ap.add_argument("--trace-emu", help="a runner built -DEMU_ENABLE_TRACE=ON, for check 4")
    ap.add_argument("--std-support", action="store_true",
                    help="chapter 13's Standard Support Packet (EMU_ETRACE_STD_SUPPORT=1)")
    ap.add_argument("--data", action="store_true",
                    help="an encoder that has data trace (EMU_ETRACE_DATA=1), and marks "
                    "each packet's type; with it the Standard Support Packet")
    a = ap.parse_args()
    a.std_support = a.std_support or a.data

    here = os.path.dirname(os.path.abspath(__file__))
    ref = os.path.abspath(a.ref)
    if not os.path.exists(os.path.join(ref, "scripts", "encoder_model.py")):
        print("etrace-check: no reference flow at %s (scripts/fetch-etrace-ref.sh)" % ref)
        return 2
    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    elf = os.path.abspath(a.elf)
    toolchain = os.path.dirname(os.path.dirname(
        subprocess.run(["which", "riscv64-unknown-elf-objdump"], stdout=subprocess.PIPE,
                       universal_newlines=True).stdout.strip()))
    open(os.path.join(out, "i.scf"), "w").write(SCF)

    def sessions(base):
        """The row files a run wrote: base, then base.2, base.3, ..."""
        files = [base] if os.path.exists(base) else []
        n = 2
        while os.path.exists("%s.%d" % (base, n)):
            files.append("%s.%d" % (base, n))
            n += 1
        return files

    def guest_run(base, aside, jit=a.jit):
        for f in sessions(base):
            os.remove(f)
        cmd = [a.emu] + (["--jit"] if jit else []) + [a.bin or a.elf]
        env = dict(os.environ, EMU_ETRACE_RHTI=base)
        env.pop("EMU_ETRACE_STAND_ASIDE", None)
        env["EMU_ETRACE_STD_SUPPORT"] = "1" if a.std_support and not a.data else "0"
        env["EMU_ETRACE_DATA"] = "1" if a.data else "0"
        if aside:
            env["EMU_ETRACE_STAND_ASIDE"] = "1"
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           universal_newlines=True, env=env)
        mm = re.search(r"ETRACE-BEGIN (.*)\n((?:[0-9a-f]+\n)*)ETRACE-END", r.stdout)
        st = re.findall(r"etrace: rows (\d+), walked (\d+), reports (\d+), lost (\d+)[^\n]*",
                        r.stdout)
        return r, mm, st, sessions(base)

    def rows_of(path):
        with open(path) as f:
            next(f)
            return [line.strip().split(",") for line in f]

    run, m, summary, files = guest_run(os.path.join(out, "run"), False)
    if m is None:
        print("etrace-check: no ETRACE-BEGIN/END in the guest's output")
        print(run.stdout[-2000:])
        return 1
    print("guest: %s" % m.group(1))
    for line in re.findall(r"etrace: rows [^\n]*", run.stdout):
        print(line)
    if any(int(x[3]) != 0 for x in summary):
        # rows made past a lost place are not worth the reference's time
        print("etrace-check: the walk lost its place")
        print("ETRACE-CHECK FAIL")
        return 1
    mine = bytes.fromhex("".join(m.group(2).split()))

    # this encoder's packets, a list a session: each begins with a support
    # packet that enables (its first byte 0x1f)
    split = []
    for hp in packets(mine):
        if a.data:
            q = untyped(hp[1])
            hp = ((hp[0] & ~0x1F) | len(q), q)
        if hp[1][0] == 0x1F or not split:
            split.append([])
        split[-1].append(hp)
    if len(split) != len(files):
        print("etrace-check: %d sessions of packets, %d of rows" % (len(split), len(files)))
        print("ETRACE-CHECK FAIL")
        return 1

    # the support packets' form, and the protocol trTeImpl says
    te = re.search(r"\bte=([0-9a-f]{8})", m.group(1))
    protocol = None if te is None else ((int(te.group(1), 16) >> 16) & 15,
                                        (int(te.group(1), 16) >> 20) & 15)
    std_ok = protocol == ((0, 1) if a.std_support else (0, 0))
    print("trTeImpl: protocol %s, %s" % ("%d.%d" % protocol if protocol else "not printed",
                                         "as expected" if std_ok else "WRONG"))
    if a.std_support:
        complaints = []
        for k in range(len(split)):
            split[k], bad = std_to_ch7(split[k], a.data)
            complaints += ["session %d %s" % (k + 1, b) for b in bad]
        nstd = sum(1 for s in split for _, p in s if kind(p) == "f33")
        for c in complaints:
            print("standard support packet, %s" % c)
        print("standard support packets: %d, %s" %
              (nstd, "every field chapter 13's" if not complaints else "WRONG"))
        std_ok = std_ok and not complaints and nstd > 0

    same = good = True
    kinds = collections.Counter()
    decoded_of = {}
    for k, (pm, rows_file) in enumerate(zip(split, files), 1):
        stem = os.path.join(out, "s%d" % k)
        shutil.copyfile(rows_file, stem + "_input")
        open(os.path.join(out, "s%d.ucf" % k), "w").write(
            UCF.format(stem=stem, elf=elf, resync=a.resync))

        # 1. the reference encoder, on the same rows
        enc = subprocess.run([sys.executable, os.path.join(here, "etrace_ref.py"),
                              os.path.join(ref, "scripts"),
                              "-c", "i.scf", "-u", "s%d.ucf" % k], cwd=out,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             universal_newlines=True)
        ref_raw_path = stem + "_input.te_inst_raw"
        if enc.returncode != 0 or not os.path.exists(ref_raw_path):
            print("etrace-check: the reference encoder failed on session %d" % k)
            print(enc.stdout[-3000:])
            return 1
        pt = packets(open(ref_raw_path, "rb").read())
        ok1 = len(pm) == len(pt)
        for i, (x, y) in enumerate(zip(pm, pt)):
            if x != y:
                print("session %d packet %d differs: this %02x %s, reference %02x %s" %
                      (k, i, x[0], x[1].hex(), y[0], y[1].hex()))
                ok1 = False
                break
        kinds.update(kind(p) for _, p in pm)
        print("session %d: %d packets, the reference's %d -- %s" %
              (k, len(pm), len(pt), "same" if ok1 else "DIFFERENT"))
        same = same and ok1

        # 2. the reference decoder, on this encoder's packets
        raw = bytearray()
        for h, p in pm:
            raw.append((h & 0x9F) | (2 << 5))  # the reference flow's message type
            raw += p
        dec_in = os.path.join(out, "mine%d.te_inst_raw" % k)
        open(dec_in, "wb").write(raw)
        retired = [int(r[4], 16) for r in rows_of(rows_file) if int(r[7]) > 0]
        dec = subprocess.run([sys.executable, os.path.join(ref, "scripts", "decoder_model.py"),
                              "-c", "i.scf", "-u", "s%d.ucf" % k, "-i", dec_in], cwd=out,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             universal_newlines=True,
                             env=dict(os.environ, RISCV_TOOLCHAIN=toolchain))
        trace_path = os.path.join(out, "mine%d.decoder.trace" % k)
        decoded = []
        if os.path.exists(trace_path):
            for line in open(trace_path):
                f = line.split()
                if f:
                    try:
                        decoded.append(int(f[0], 16))
                    except ValueError:
                        pass
        decoded_of[k] = decoded
        ok2 = dec.returncode == 0 and decoded == retired
        if not ok2:
            n = next((i for i, (x, y) in enumerate(zip(decoded, retired)) if x != y),
                     min(len(decoded), len(retired)))
            print("session %d decoder: rc %d, %d addresses against %d retired, "
                  "first difference at %d" % (k, dec.returncode, len(decoded), len(retired), n))
            if n < len(retired):
                print("  retired %s" % " ".join("%08x" % v for v in retired[max(0, n - 3):n + 3]))
            if n < len(decoded):
                print("  decoded %s" % " ".join("%08x" % v for v in decoded[max(0, n - 3):n + 3]))
            print(dec.stdout[-1500:])
        else:
            print("session %d decoder: %d addresses, every one the hart retired" %
                  (k, len(decoded)))
        good = good and ok2
    print("packets: %d (%s), %d bytes, %d sessions" %
          (sum(kinds.values()), " ".join("%s:%d" % kv for kv in sorted(kinds.items())),
           len(mine), len(files)))

    # 3. something to decode
    want = ("f33", "f30", "f31", "f1", "f2")
    missing = [k for k in want if kinds[k] == 0]
    if missing:
        print("missing packet kinds: %s" % " ".join(missing))

    # 5. where the triggers put it
    line = m.group(1)
    placed = True
    mm = re.search(r"\bsessions=(\d+)", line)
    if mm:
        okn = int(mm.group(1)) == len(files)
        print("sessions: %d, the guest's %s -- %s" % (len(files), mm.group(1),
              "as expected" if okn else "WRONG"))
        placed = placed and okn
    mm = re.search(r"\bacts=([0-9a-f]{6})", line)
    if mm:
        oka = mm.group(1) == "023400"
        print("mcontrol actions 1 2 3 4 5 15 read back %s -- %s" %
              (" ".join(mm.group(1)), "as expected" if oka else "WRONG (want 0 2 3 4 0 0)"))
        placed = placed and oka
    mm = re.search(r"\btc=([0-9a-f]{8})", line)
    if mm:
        tc = int(mm.group(1), 16)
        okt = (tc >> 11) & 1 == 1 and (tc >> 2) & 1 == 0
        print("trTeControl at the end %08x: trTeInstTrigEnable %d, trTeInstTracing %d -- %s" %
              (tc, (tc >> 11) & 1, (tc >> 2) & 1, "as expected" if okt else "WRONG"))
        placed = placed and okt
    for sk, first, last, nn in re.findall(r"\bs(\d+)=([0-9a-f]{8}),([0-9a-f]{8}),(\d+)", line):
        sk, first, last, nn = int(sk), int(first, 16), int(last, 16), int(nn)
        dd = decoded_of.get(sk, [])
        got = notifications(split[sk - 1]) if sk <= len(split) else -1
        end = split[sk - 1][-1][1] if sk <= len(split) else b""
        qual = unpack(end, CH7_FIELDS)["qual_status"] if kind(end or b"\0") == "f33" else -1
        oks = bool(dd) and dd[0] == first and dd[-1] == last and got == nn
        print("session %d by triggers: decoded %s..%s, the guest's %08x..%08x; "
              "%d notifications, the guest's %d; ended %s -- %s" %
              (sk, "%08x" % dd[0] if dd else "-", "%08x" % dd[-1] if dd else "-", first, last,
               got, nn, {1: "ended_rep", 3: "ended_ntr"}.get(qual, str(qual)),
               "as expected" if oks else "WRONG"))
        placed = placed and oks

    # 4. the rows against the interpreter's own trace, each session after
    # the one before
    whole = True
    if a.trace_emu:
        tenv = dict(os.environ)
        tenv.pop("EMU_ETRACE_RHTI", None)
        tenv.pop("EMU_ETRACE_STAND_ASIDE", None)
        trun = subprocess.run([a.trace_emu, "--trace-count", "10000000", a.bin or a.elf],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              universal_newlines=True, errors="replace", env=tenv)
        tr = [int(mm.group(1), 16) for mm in
              (re.match(r"^\s*\d+ ([0-9a-f]{8}) ", l) for l in trun.stdout.splitlines()) if mm]
        frm = 0
        for k, rows_file in enumerate(files, 1):
            seq = [int(r[4], 16) for r in rows_of(rows_file)
                   if not (r[0] == "2" and r[7] == "0")]
            at = next((i for i in range(frm, len(tr)) if tr[i:i + len(seq)] == seq), None)
            ok4 = at is not None and len(seq) > 0
            print("session %d rows: %d, %s" % (k, len(seq),
                  ("the interpreter's instructions %d..%d exactly" % (at, at + len(seq) - 1))
                  if ok4 else "NOT a window of the interpreter's trace"))
            whole = whole and ok4
            if ok4:
                frm = at + len(seq)

    # 6. stage 2 against stage 1 and the interpreter, the same guest
    agree = True
    if a.jit:
        def retired_of(r):
            mm = re.search(r"emu-result .*retired=(\d+)", r.stdout)
            return mm.group(1) if mm else None

        walked = sum(int(x[1]) for x in summary) > 0
        agree = walked and retired_of(run) is not None
        mine_rows = [open(f).read() for f in files]
        for name, aside, jit in (("stage 1 under the JIT", True, True),
                                 ("the interpreter", False, False)):
            ro, mo, _, of = guest_run(os.path.join(out, "aside" if aside else "interp"),
                                      aside, jit)
            same_rows = [open(f).read() for f in of] == mine_rows
            same_sink = mo is not None and mo.group(0) == m.group(0)
            same_count = retired_of(ro) == retired_of(run)
            agree = agree and same_rows and same_sink and same_count
            print("against %s: rows %s, sink %s, retired %s" %
                  (name, "same" if same_rows else "DIFFERENT",
                   "same" if same_sink else "DIFFERENT",
                   "same" if same_count else "DIFFERENT (%s, %s)" %
                   (retired_of(run), retired_of(ro))))
        print("stage 2: %s, never lost" % ("walked" if walked else "NOTHING WALKED"))

    ok = same and good and not missing and whole and agree and std_ok and placed
    print("ETRACE-CHECK %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
