# virtio, on the host and on a board

A guest has one driver for a device, whether the hardware is a board's or the
other end of a link is a PC's. The devices are virtio's, over virtio-mmio, in the
same place on every platform:

| | |
|---|---|
| first device | `0x1000_1000`, and the next each `0x1000` further |
| interrupts | the APLIC's, from 1, in the same order, a level |
| transport | virtio-mmio version 2 (virtio 1.1, 4.2) |

The host's runner has block, network, console, input and 9p, each asked for by an
option ([linux.md](linux.md#virtio) says how they came, and what Linux makes of
them). A board's firmware built `-DEMU_VIRTIO=ON` has its network, and no option
to ask with: it is there or it is not. The F746 and the N6 can; the option is off
there by default, for what it costs (below). Which device is where is asked of
the devices: a driver reads each `DeviceID` from the first on, until a magic value
is missing or the address is refused.

## The network card

`--net link` on the host, and the firmware's own on a board: **a second station on
the emulator's link**, whatever that is -- the board's Ethernet, its USB, or the
host's TAP device of a runner built `-DEMU_NET=ON -DEMU_NET_LINK=eth`.

The emulator keeps its own address on that link, with its telnet, its gdb and its
TFTP ([network.md](network.md)), and the guest has another, with a hardware
address of its own (the emulator's with bit 1 of the last byte the other way).
`src/net/net_switch.c` says where a frame goes, between three ends:

| to | from the wire | from the emulator | from the guest |
|---|---|---|---|
| everybody, or a group | both | wire, guest | wire, emulator |
| the emulator | emulator | -- | emulator |
| the guest | guest | guest | -- |
| somebody else | nobody | wire | wire |

So the guest can talk to the emulator's own stack, a PC sees two stations, and
over USB the emulator's DHCP server gives the guest an address as it gives the PC
one: 192.168.7.3, next to .2 and .1.

The controllers are told of a second address to accept (`board_ether.also`),
beside the groups, which the guest may belong to without anybody knowing. Between
the guest's task and the stack's, a ring of four frames each way. One to send
that there is no room for stays in the guest's own queue, as with a slow card;
one that arrives for a guest that is behind is dropped and counted, and one for a
guest that has no driver up is nobody's.

What is not there: no checksum offload, no multiqueue, no control queue. The
device offers `VIRTIO_F_VERSION_1` and its address, and nothing more.

### What holds it

- `tests/unit/test_net_switch.c`, the table above and the rings;
  `tests/unit/test_virtio.c`, the card over a link that has room or has none.
- `tests/guest/vnet.c`, a guest that is a station: DHCP, ARP, pings, UDP. It is
  one image for the host and for both boards. `scripts/vnet-check.py` asks it
  everything from the PC's side -- pings of it and of the emulator beside it, 200
  datagrams of every length that have to come back as they went -- and has it ping
  the emulator, the PC and an address that nobody has. All twelve questions pass on
  the host over a TAP device, interpreted and translated
  (`EMU_NET_GUEST='--net link …/vnet.bin' scripts/check-host-net.sh BUILD --
  scripts/vnet-check.py`; the matrix's `host-eth`), and on the F746 and the N6 over
  Ethernet, on a network with a router, and over USB.

  | round trip of a ping, ms | F746 eth | N6 eth | F746 USB | N6 USB |
  |---|---|---|---|---|
  | the emulator, 56 bytes | 0.193 | 0.182 | 1.77 | 1.41 |
  | the guest, 56 bytes | 0.407 | 0.287 | 1.93 | 1.49 |
  | the emulator, 1,472 bytes | 0.515 | 0.511 | 4.80 | 1.54 |
  | the guest, 1,472 bytes | 1.064 | 0.814 | 5.27 | 1.91 |

Two things that the guest was told by a real router, and by nothing here: it
answers a DHCPREQUEST after 2.04 s, having looked whether the address is free, and
a client that asks again after two never has one. RFC 2131 (4.1) says four.

## What it costs on a board

| | F746 | N6 |
|---|---|---|
| ROM | 5.5 KB | 5.3 KB |
| RAM | 15 KB, all the guest's (151 KB to 136 KB over Ethernet) | 15 KB of the emulator's |

Nearly all of the RAM is the eight frames of the two rings. TinyEMU allocates a
buffer for each frame that a guest sends, of the length that the guest says; a
board has no heap, and there a frame is copied from the guest's memory straight to
where the link will take it from (`wire_recv`, `virtio_tinyemu.c`).
