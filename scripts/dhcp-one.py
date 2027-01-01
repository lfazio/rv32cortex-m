#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""dhcp-one.py IFACE SERVER OFFER - gives an address to whoever asks: OFFER to the
first, the one after it to the second, and so on.

The DHCP server of scripts/check-host-net.sh, in the network namespace that it
makes: RFC 2131's four messages and nothing kept. Not for a network that has
others on it. A line for each message, with the name the client gives itself.
"""
import socket
import struct
import sys

DISCOVER, OFFER, REQUEST, ACK = 1, 2, 3, 5
MAGIC = b"\x63\x82\x53\x63"


def options(raw):
    out = {}
    k = 0
    while k < len(raw) and raw[k] != 255:
        if raw[k] == 0:
            k += 1
            continue
        if k + 1 >= len(raw):
            break
        n = raw[k + 1]
        out[raw[k]] = raw[k + 2 : k + 2 + n]
        k += 2 + n
    return out


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    iface, server, offer = sys.argv[1:]
    me = socket.inet_aton(server)
    given = {}
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BINDTODEVICE, iface.encode())
    s.bind(("", 67))
    print("ready", flush=True)
    while True:
        m, _ = s.recvfrom(2048)
        if len(m) < 240 or m[0] != 1 or m[236:240] != MAGIC:
            continue
        o = options(m[240:])
        kind = o.get(53, b"\0")[0]
        print({DISCOVER: "discover", REQUEST: "request"}.get(kind, kind),
              o.get(12, b"").decode("latin-1"), flush=True)
        if kind not in (DISCOVER, REQUEST):
            continue
        last = given.setdefault(m[28:34], int(offer.split(".")[3]) + len(given))
        to = socket.inet_aton(offer)[:3] + bytes([last])
        # op, htype, hlen, hops, xid, secs, flags, ciaddr, yiaddr, siaddr,
        # giaddr, chaddr, then sname and file, which are empty
        r = struct.pack("!4B4s2s2s4s4s4s4s16s192x", 2, 1, 6, 0, m[4:8],
                        b"\0\0", m[10:12], b"\0" * 4, to,
                        me, b"\0" * 4, m[28:44])
        r += MAGIC
        r += bytes([53, 1, OFFER if kind == DISCOVER else ACK])
        r += b"\x36\x04" + me + b"\x33\x04" + struct.pack("!I", 3600)
        r += b"\x01\x04" + socket.inet_aton("255.255.255.0")
        r += b"\x03\x04" + me + b"\xff"
        s.sendto(r.ljust(300, b"\0"), ("255.255.255.255", 68))


if __name__ == "__main__":
    main()
