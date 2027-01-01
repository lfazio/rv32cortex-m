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
them); and the controller of a USB device, for a guest that is one. A board's
firmware built `-DEMU_VIRTIO=ON` has its network, and the USB device where its USB
connector is not the emulator's own link, and no option to ask with: they are there
or they are not. The F746 and the N6 can; the option is off there by default, for
what it costs (below). Which device is where is asked of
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

## The USB device

**The guest is what is plugged in**: a serial port, a disk, a keyboard, whatever its
descriptors say. Here there is a controller for it, as a part has one, and a guest's
driver of it runs on the host and on both boards as one image:

| | other end | speed |
|---|---|---|
| the host, `--usb PORT[:full]` | USB/IP, on that port of localhost | 480 Mb/s, or 12 |
| the F746, `-DEMU_VIRTIO=ON` and a link that is not USB | its user connector, CN13 | 12 Mb/s |
| the N6, the same | its user connector, CN8 | 480 Mb/s |

On the host a PC's kernel can have it, with root: `modprobe vhci-hcd` and
`usbip attach -r localhost -b 1-1`. The tests need neither
(`scripts/vusb-check.py`). Not tried with the kernel's client here.

Virtio has no such device, so this one is ours: DeviceID 65535, which virtio 1.1
leaves to experiments (appendix B.3), and the protocol below. The choice against
passing a part's own controller through, which a guest already can where the
emulator leaves it alone: the F746's and the N6's are not one driver, and the host
has none. Underneath are `emu_usbd_ops_t` (`include/emu/emu_usbd.h`), ten functions
of a platform's, and two that have them: `src/platform/stm32/usb_dev.c`, on
tinyusb's driver of the controller without its device stack, and
`src/platform/host/host_usbip.c`.

### For a driver

The configuration is four bytes: how many endpoints there are (4, the control
endpoint among them, each both ways), the highest speed (1: 12 Mb/s, 2: 480), the
control endpoint's packet (64), 0. All numbers are little-endian.

**Queue 0 is the bus.** Each buffer given is filled with one event of 12 bytes: what
happened, a speed (a reset's), a tag in two bytes, and a SETUP's eight.

| | |
|---|---|
| 1, reset | every endpoint but the control one is shut, and every transfer over |
| 2, gone | the cable: the same |
| 3, suspend; 4, resume | |
| 5, setup | a request of the PC's; what was going on for the one before is over |

An event that finds no buffer waits, the last of its kind alone: what the PC asked
before its last request it has given up.

**Queue 1 is what the guest asks for.** A header of eight bytes -- what, an
endpoint's address, a tag in two bytes, an argument in four -- with the data for the
PC behind it; then, where the device may write, an answer of eight -- a status and a
length, four bytes each -- with the data from the PC behind that. The buffers may be
cut anywhere.

| | | |
|---|---|---|
| 1, connect | argument 1 or 0 | the pull-up; 0 also shuts the endpoints |
| 2, set address | the address | with the empty packet that ends that request |
| 3, open | | the seven bytes of an endpoint's descriptor behind the header, as it is in the configuration: bulk or interrupt |
| 4, close all | | all but the control endpoint |
| 5, stall | 1 or 0 | on the control endpoint both ways, and the next SETUP ends it |
| 6, transfer | | the address says which way, the buffers how long |

A transfer may be of any length, and several may wait on one endpoint. One from the
PC is over when its buffer is full or a packet comes that is not; one to the PC ends
with its last byte, and the empty packet that a reader waits for behind a whole number
of them is another transfer, of nothing. All the rest is answered before the write
that notifies is over.

| status | |
|---|---|
| 0, done | |
| 1, cancelled | a reset, a stall, a new SETUP, or the guest's own close |
| 2, refused | no such thing, or an endpoint that is not open |
| 3, failed | the controller, or a buffer that is in no memory |

**The tag is why there is one**: what a guest asks of the control endpoint carries the
tag of the SETUP it answers. A PC that gives a request up and makes another would
have the answer to the first for the second, since the guest has not read yet that
there is another; with the old tag it is cancelled instead. `vusb-check.py` gives up
300 requests in a row, and each next one is answered right.

### What is not there

- **No isochronous endpoint**, so no sound and no camera: each millisecond has its
  packet, and the guest is looked at between two slices of the run loop.
- One endpoint is not shut by itself (4 is for all of them), so an alternate setting
  that changes one opens the others again.
- No wake-up of a PC that sleeps; on the boards a cable pulled out reads as a bus
  suspended, neither connector's VBUS being asked.

### What holds it

- `tests/unit/test_virtio_usbd.c`, with a controller that does what it is told: what
  ends while it is being cancelled, what comes in between, what has no business to be
  asked. 257 ways of breaking a line of `virtio_usbd.c` were tried
  (`scripts/mutate-file.py`), and the 17 that it does not see change nothing. What it
  found as it was written: an answer given to a request that had come and that nobody
  had looked at yet; a copy from where there is no memory taken for one that was made,
  TinyEMU's own (`own-device.patch`); and an event with the bytes of the one before.
- `tests/guest/vusb.c`, a serial port that sends back what it is sent, and
  `scripts/vusb-check.py`, which is the PC: 58 questions over USB/IP, at both speeds
  and on both backends (ctests `guest-vusb-*`), and 28 on a board, through the driver
  that Linux has for a modem, `/dev/ttyACM0`. All of them pass on the F746 and on the
  N6.
- `fuzz-virtio-board`, the two devices of a board with what is under them played by
  the fuzzer ([fuzzing.md](fuzzing.md#what-arrives-from-outside-the-guest)).

There and back at once, a megabyte in the guest's buffers of one packet: 342 KB/s each
way on the F746, 4.3 to 4.8 MB/s on the N6, and about 10 MB/s on the host.

## What it costs on a board

| | F746 | N6 |
|---|---|---|
| ROM, the network card alone (the link is USB) | 5.5 KB | 5.3 KB |
| ROM, the USB device alone (`-DEMU_NET=OFF`) | 12.2 KB | |
| ROM, both (the link is Ethernet) | 13.9 KB | 13.9 KB |
| RAM, the network card alone | 15 KB, all the guest's | 15 KB of the emulator's |
| RAM, the USB device alone | 5.9 KB, all the guest's | |
| RAM, both | 20 KB (151 KB to 131 KB) | 12 KB of the guest's more |

CoreMark under the JIT on the F746, with no network built in and the USB device there
and not used, is 0.8 to 1.0% slower at three layouts (7.67 to 7.75 host cycles an
instruction, 7.72 to 7.78, 7.68 to 7.75): two thirds of it is the look at the
controller once a slice, 7.70 without.

Nearly all of the network's RAM is the eight frames of the two rings, and of the USB
device's a transfer's buffer each way on each endpoint: 512 bytes, or 2 KB at 480
Mb/s, which is what one turn of the run loop moves. TinyEMU allocates a
buffer for each frame that a guest sends, of the length that the guest says; a
board has no heap, and there a frame is copied from the guest's memory straight to
where the link will take it from (`wire_recv`, `virtio_tinyemu.c`).
