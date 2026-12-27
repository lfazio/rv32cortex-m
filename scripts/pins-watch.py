#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""What the guest's part puts on its pins, as it changes.

    scripts/pins-watch.py [--port 5850] [--bind ADDRESS] [--raw]

Listens for the datagrams that emu-host --pins-udp HOST:PORT sends, or a
board with its link up (EMU_PINS_PORT), and prints a line a pin that is not
as it was:

       1.449 s  P02_3 0   P02_8 1

A level, `z` for an output that has let go of its pin, `.` for a pin that is
no output any more. A pin that changed and came back between two reports has
its bank's count to show for it: "P32 +12". --raw prints the datagrams, whose
format docs/network.md has.
"""

import argparse
import re
import socket
import sys

HEAD = re.compile(r"pins (\d+) (\d+)\n")
LINE = re.compile(r"(\S{1,8}) ([01z.\-]{16}) (\d+)\n")


def parse(data):
    """(seq, ms, {bank: (its 16 characters, changes)}), or None."""
    text = data.decode("ascii", "replace")
    head = HEAD.match(text)
    if not head:
        return None
    banks = {}
    at = head.end()
    while at < len(text):
        m = LINE.match(text, at)
        if not m:
            return None
        banks[m.group(1)] = (m.group(2), int(m.group(3)))
        at = m.end()
    return int(head.group(1)), int(head.group(2)), banks


def differences(was, now):
    """What to say of `now` after `was`, a string a pin or a bank."""
    said = []
    for bank, (pins, changes) in now.items():
        old, before = was.get(bank, ("." * 16, 0))
        moved = 0
        for i, c in enumerate(pins):
            if c != old[i] and c != "-":
                said.append("%s_%d %s" % (bank, 15 - i, c))
                moved += 1
        hidden = changes - before - moved
        if hidden > 0:
            said.append("%s +%d" % (bank, hidden))
    return said


def main():
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=5850)
    ap.add_argument("--bind", default="", help="an address of this host")
    ap.add_argument("--raw", action="store_true")
    args = ap.parse_args()

    family = socket.AF_INET6 if ":" in args.bind else socket.AF_INET
    s = socket.socket(family, socket.SOCK_DGRAM)
    s.bind((args.bind, args.port))
    was = {}
    last = -1
    while True:
        data = s.recv(2048)
        if args.raw:
            sys.stdout.write(data.decode("ascii", "replace") + "\n")
            sys.stdout.flush()
            continue
        got = parse(data)
        if got is None:
            print("pins-watch: not a report: %r" % data[:40], file=sys.stderr)
            continue
        seq, ms, now = got
        if seq <= last:  # started again
            print("-- a new run --")
            was = {}
        elif seq > last + 1 and last >= 0:
            print("-- %d reports lost --" % (seq - last - 1))
        last = seq
        said = differences(was, now)
        was = now
        if said:
            print("%8.3f s  %s" % (ms / 1000.0, "   ".join(said)), flush=True)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
