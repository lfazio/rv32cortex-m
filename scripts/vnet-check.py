#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""vnet-check.py EMULATOR [GUEST] - both stations on one link, from the other end.

EMULATOR is the address of the emulator's own stack, and GUEST that of
tests/guest/vnet.c, which runs on it with a virtio network card on the same link;
the next after EMULATOR where it is not said. Each is pinged, the guest's UDP
echo is held to what it was sent, and the guest is told to ping the emulator,
this end, and an address that nobody has.

On the host, in a network namespace, over a TAP device:

  EMU_NET_GUEST='--net link build/heth/guest/vnet.bin' \\
      scripts/check-host-net.sh build/heth -- scripts/vnet-check.py

and on a board, built -DEMU_VIRTIO=ON and -DEMU_NET_LINK=eth or usb, once vnet
has been sent to it (tftp).
"""
import os
import random
import re
import socket
import subprocess
import sys
import time


def after(addr):
    head, last = addr.rsplit(".", 1)
    return f"{head}.{int(last) + 1}"


def ping(addr, size, count):
    r = subprocess.run(["ping", "-n", "-q", "-i", "0.01", "-W", "2", "-c", str(count),
                        "-s", str(size), addr], capture_output=True, text=True,
                       check=False)
    m = re.search(r"(\d+) received", r.stdout)
    t = re.search(r"= [\d.]+/([\d.]+)/", r.stdout)
    return int(m[1]) if m else 0, float(t[1]) if t else 0.0


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("-")]
    emu = args[0] if args else os.environ.get("EMU_NET_ADDR")
    if emu is None or "-h" in sys.argv or "--help" in sys.argv:
        sys.exit(__doc__)
    guest = args[1] if len(args) > 1 else after(emu)
    bad = 0

    def check(what, got, want):
        nonlocal bad
        bad += got != want
        print(f"  {'ok  ' if got == want else 'FAIL'} {what}"
              + ("" if got == want else f": {got!r}, not {want!r}"), flush=True)

    end = time.time() + 20
    while ping(guest, 56, 1)[0] == 0:
        if time.time() > end:
            sys.exit(f"vnet-check: nobody at {guest}")
    print(f"vnet-check: the emulator at {emu}, the guest at {guest}")

    for who, addr in (("the guest", guest), ("the emulator", emu)):
        for size in (0, 56, 1472):
            n, ms = ping(addr, size, 50)
            check(f"{who}, 50 pings of {size} bytes ({ms} ms)", n, 50)

    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(3)
    s.connect((guest, 7))
    draw = random.Random(1)
    same = 0
    sizes = [1, 2, 17, 18, 19, 1471, 1472] + [draw.randrange(1, 1473) for _ in range(193)]
    for n in sizes:
        what = draw.randbytes(n)
        s.send(what)
        try:
            same += s.recv(2048) == what
        except TimeoutError:
            pass
    check("datagrams that came back as they went", same, len(sizes))

    t = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    t.settimeout(5)
    t.connect((guest, 7001))

    def tell(what):
        t.send(what.encode())
        try:
            return t.recv(64).decode()
        except TimeoutError:
            return "no answer"

    check("the guest pings the emulator", tell("ping " + emu), "back")
    check("the guest pings this end", tell("ping " + t.getsockname()[0]), "back")
    check("the guest pings nobody", tell("ping " + guest.rsplit(".", 1)[0] + ".99"),
          "nobody")
    if "--stay" not in sys.argv:
        check("the guest ends", tell("bye"), "bye")
        check("the emulator without it", ping(emu, 56, 5)[0], 5)
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
