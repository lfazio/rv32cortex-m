#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""etrace_check.py - the E-Trace encoder against the specification's own
reference flow (docs/trace.md).

    tests/trace/etrace_check.py --emu RUNNER --elf GUEST.elf [--bin GUEST.bin]
                                [--ref build/etrace-ref/referenceFlow]
                                [--out DIR] [--jit] [--resync N]

Runs the guest (tests/guest/etrace.c, or any that prints its sink between
ETRACE-BEGIN and ETRACE-END) with EMU_ETRACE_RHTI set, so the encoder also
writes the hart-to-encoder rows it was fed, and asks three things:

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
     the one reading of the hart that is not the encoder's.

The reference flow is fetched by scripts/fetch-etrace-ref.sh (BSD-2).
Exit 0 and "ETRACE-CHECK PASS" when all three hold.
"""

import argparse
import collections
import os
import re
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
    a = ap.parse_args()

    ref = os.path.abspath(a.ref)
    if not os.path.exists(os.path.join(ref, "scripts", "encoder_model.py")):
        print("etrace-check: no reference flow at %s (scripts/fetch-etrace-ref.sh)" % ref)
        return 2
    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    stem = os.path.join(out, "rows")
    rows_path = stem + "_input"
    elf = os.path.abspath(a.elf)

    env = dict(os.environ, EMU_ETRACE_RHTI=rows_path)
    cmd = [a.emu] + (["--jit"] if a.jit else []) + [a.bin or a.elf]
    run = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         universal_newlines=True, env=env)
    m = re.search(r"ETRACE-BEGIN (.*)\n((?:[0-9a-f]+\n)*)ETRACE-END", run.stdout)
    if m is None:
        print("etrace-check: no ETRACE-BEGIN/END in the guest's output")
        print(run.stdout[-2000:])
        return 1
    print("guest: %s" % m.group(1))
    mine = bytes.fromhex("".join(m.group(2).split()))

    # 1. the reference encoder, on the same rows
    open(os.path.join(out, "i.scf"), "w").write(SCF)
    open(os.path.join(out, "i.ucf"), "w").write(UCF.format(stem=stem, elf=elf,
                                                           resync=a.resync))
    enc = subprocess.run([sys.executable, os.path.join(ref, "scripts", "encoder_model.py"),
                          "-c", "i.scf", "-u", "i.ucf"], cwd=out,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         universal_newlines=True)
    ref_raw_path = os.path.join(out, "rows_input.te_inst_raw")
    if enc.returncode != 0 or not os.path.exists(ref_raw_path):
        print("etrace-check: the reference encoder failed")
        print(enc.stdout[-3000:])
        return 1
    theirs = open(ref_raw_path, "rb").read()
    pm, pt = packets(mine), packets(theirs)
    same = True
    for i, (x, y) in enumerate(zip(pm, pt)):
        if x != y:
            print("packet %d differs: this %02x %s, reference %02x %s" %
                  (i, x[0], x[1].hex(), y[0], y[1].hex()))
            same = False
            break
    if len(pm) != len(pt):
        print("packets: this encoder %d, the reference %d" % (len(pm), len(pt)))
        same = False
    kinds = collections.Counter(kind(p) for _, p in pm)
    print("packets: %d (%s), %d bytes; the reference's: %d -- %s" %
          (len(pm), " ".join("%s:%d" % kv for kv in sorted(kinds.items())), len(mine),
           len(pt), "same" if same else "DIFFERENT"))

    # 2. the reference decoder, on this encoder's packets
    raw = bytearray()
    for h, p in pm:
        raw.append((h & 0x9F) | (2 << 5))  # the reference flow's message type
        raw += p
    dec_in = os.path.join(out, "mine.te_inst_raw")
    open(dec_in, "wb").write(raw)
    retired = []
    with open(rows_path) as f:
        next(f)
        for line in f:
            r = line.strip().split(",")
            if int(r[7]) > 0:
                retired.append(int(r[4], 16))
    toolchain = os.path.dirname(os.path.dirname(
        subprocess.run(["which", "riscv64-unknown-elf-objdump"], stdout=subprocess.PIPE,
                       universal_newlines=True).stdout.strip()))
    dec = subprocess.run([sys.executable, os.path.join(ref, "scripts", "decoder_model.py"),
                          "-c", "i.scf", "-u", "i.ucf", "-i", dec_in], cwd=out,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         universal_newlines=True,
                         env=dict(os.environ, RISCV_TOOLCHAIN=toolchain))
    trace_path = os.path.join(out, "mine.decoder.trace")
    decoded = []
    if os.path.exists(trace_path):
        for line in open(trace_path):
            f = line.split()
            if f:
                try:
                    decoded.append(int(f[0], 16))
                except ValueError:
                    pass
    good = dec.returncode == 0 and decoded == retired
    if not good:
        n = next((i for i, (x, y) in enumerate(zip(decoded, retired)) if x != y),
                 min(len(decoded), len(retired)))
        print("decoder: rc %d, %d addresses against %d retired, first difference at %d" %
              (dec.returncode, len(decoded), len(retired), n))
        if n < len(retired):
            print("  retired %s" % " ".join("%08x" % v for v in retired[max(0, n - 3):n + 3]))
        if n < len(decoded):
            print("  decoded %s" % " ".join("%08x" % v for v in decoded[max(0, n - 3):n + 3]))
        print(dec.stdout[-1500:])
    else:
        print("decoder: %d addresses, every one the hart retired" % len(decoded))

    # 3. something to decode
    want = ("f33", "f30", "f31", "f1", "f2")
    missing = [k for k in want if kinds[k] == 0]
    if missing:
        print("missing packet kinds: %s" % " ".join(missing))

    # 4. the rows against the interpreter's own trace
    whole = True
    if a.trace_emu:
        trun = subprocess.run([a.trace_emu, "--trace-count", "10000000", a.bin or a.elf],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              universal_newlines=True, errors="replace",
                              env=dict(os.environ, EMU_ETRACE_RHTI=stem + "_traced"))
        tr = [int(mm.group(1), 16) for mm in
              (re.match(r"^\s*\d+ ([0-9a-f]{8}) ", l) for l in trun.stdout.splitlines()) if mm]
        seq = []
        with open(stem + "_traced") as f:
            next(f)
            for line in f:
                r = line.strip().split(",")
                if not (r[0] == "2" and r[7] == "0"):
                    seq.append(int(r[4], 16))
        at = next((i for i in range(len(tr)) if tr[i:i + len(seq)] == seq), None)
        whole = at is not None and len(seq) > 0
        print("rows: %d, %s" % (len(seq), ("the interpreter's instructions %d..%d exactly" %
                                           (at, at + len(seq) - 1)) if whole
                                else "NOT a window of the interpreter's trace"))

    ok = same and good and not missing and whole
    print("ETRACE-CHECK %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
