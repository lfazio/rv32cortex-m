#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""pins.bin on both backends, and what the runner reported of its pins.

    pins-check.py EMU PINS.BIN interp|both
    pins-check.py --listen PORT [SECONDS]

What a run does to its pins is the same in every one, so the last report is
known to the character. Those before it are how the lamp gets there, and how
many there are is the host's load: each has to follow from the one before.

--listen is for a runner or a board with its link up, started by somebody
else (scripts/check-host-net.sh): the last report is waited for, which such a
one goes on sending.
"""

import importlib.util
import os
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location(
    "pins_watch", os.path.join(HERE, "../../../scripts/pins-watch.py"))
watch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(watch)

# The lamp's last colour is blue, and it took its three pins 62 changes: one
# each to be outputs, one to light the first and two a step after it. P32 has
# its lines' in pins.c, and P27_0 is RESETOUT, low from the start.
LAST = {
    "P02": ("-----1.0....0...", 62),
    "P27": ("---------------0", 1),
    "P32": ("---------...1.1.", 12),
}
COLOURS = {"0": "-----0.0....1...", "1": "-----0.1....0...",
           "2": "-----1.0....0..."}


def run(emu, image, backend):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", 0))
    s.settimeout(0.2)
    p = subprocess.Popen(
        [emu, "--frontend", "g4mh", "--load", "0x80000000", "--max-insn", "0",
         "--pins-udp", "127.0.0.1:%d" % s.getsockname()[1], *backend, image],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    reports = []
    while True:
        over = p.poll() is not None  # before the socket is found empty
        try:
            reports.append(s.recv(2048))
        except socket.timeout:
            if over:
                break
    return p.stdout.read().decode(), p.returncode, reports


def judge(out, code, reports):
    wrong = []
    if code != 0 or "PINS-END checks 00000016 failures 00000000" not in out:
        wrong.append("the guest: exit %d\n%s" % (code, out))
    got = [watch.parse(r) for r in reports]
    if None in got:
        return wrong + ["not a report: %r" % reports[got.index(None)]]
    if not got:
        return wrong + ["no report"]
    if [g[0] for g in got] != list(range(len(got))):
        wrong.append("numbered %s" % [g[0] for g in got])
    was = (0, 0, {})
    for g in got:
        if g[1] < was[1] or (g is not got[0] and g is not got[-1]
                             and g[1] - was[1] < 20):
            wrong.append("%d ms after %d" % (g[1], was[1]))
        if any(g[2][b][1] < n for b, (_, n) in was[2].items() if b in g[2]):
            wrong.append("a count that went back: %s, then %s" % (was, g))
        if not set(was[2]) <= set(g[2]):
            wrong.append("a bank that went: %s, then %s" % (was, g))
        was = g
    if got[-1][2] != LAST:
        wrong.append("ended as %s" % got[-1][2])
    seen = {g[2]["P02"][0] for g in got if "P02" in g[2]}
    if not set(COLOURS.values()) <= seen:
        wrong.append("the lamp was %s" % sorted(seen))
    return wrong


def listen(port, seconds):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("", port))
    until = time.monotonic() + seconds
    heard, got = 0, None
    while time.monotonic() < until:
        s.settimeout(max(until - time.monotonic(), 0.01))
        try:
            data, sender = s.recvfrom(2048)
        except socket.timeout:
            break
        got = watch.parse(data)
        if got is None:
            print("not a report: %r" % data)
            break
        heard += 1
        if got[2] == LAST:
            print("PINS-CHECK PASS: report %d is the last state, %d heard, "
                  "from %s" % (got[0], heard, sender[0]))
            return 0
    print("PINS-CHECK FAIL: %d heard, the last %s" % (heard, got))
    return 1


def main():
    if sys.argv[1] == "--listen":
        return listen(int(sys.argv[2]),
                      float(sys.argv[3]) if len(sys.argv) > 3 else 20.0)
    emu, image, backends = sys.argv[1:]
    bad = 0
    for backend in ([], ["--jit"])[:2 if backends == "both" else 1]:
        out, code, reports = run(emu, image, backend)
        wrong = judge(out, code, reports)
        bad += bool(wrong)
        name = next((l for l in out.splitlines() if l.startswith("backend ")),
                    "backend ?")
        print("%s: %d reports, %s" % (name, len(reports),
                                      "\n".join(wrong) if wrong else "as they should"))
    print("PINS-CHECK %s" % ("FAIL" if bad else "PASS"))
    return bad


if __name__ == "__main__":
    sys.exit(main())
