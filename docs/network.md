# The board over IP

**On by default** on the F746 (`EMU_NET=ON`). The board takes a guest
image over TFTP, reports over telnet and serves gdb — so running the
274-test architecture suite on hardware costs seconds per test instead of
a reflash.

By default there is no second wire: IP runs over the **ST-LINK's virtual
COM port**, the same one the serial console used. Or over the board's own
RJ45 or its own USB connector, and then that port is a console still. Chosen at
build time with `EMU_NET_LINK`:

| | host end | why |
|---|---|---|
| `eth` | nothing: a cable, to the network or to a PC | [the part's own Ethernet controller](#over-ethernet): faster, with nothing to start on the PC, and the UART is left to the console |
| `usb` | nothing: a USB cable to the PC, which finds a network card | [the part's own USB device](#over-usb): a board with no network near it, and nobody else on the link |
| `ppp` (default) | `scripts/ppp-up.sh`, which runs `pppd` and so needs root | the two ends *negotiate*: addresses come from IPCP rather than being compiled into the firmware and configured again on the host, and a link that goes down is detected |
| `slip` | `scripts/slip-up.sh`, or `scripts/slip-tun.py` without root | a framing rule in thirty lines, kept buildable because it is what there is when `pppd` is not |

> **On a serial link the UART stops being a console.** `emu_net_init()` is
> a one-way handover: after it the serial line carries nothing but IP. Text
> and a framed link cannot share a wire, so this cannot be a fallback. Build
> with `-DEMU_NET=OFF`, or `-DEMU_NET_LINK=eth` or `usb`, to get the serial
> console back.

### Over Ethernet

```sh
cmake -B build/f7eth -DEMU_PLATFORM=stm32f746 -DEMU_NET_LINK=eth \
      -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake
cmake --build build/f7eth --target flash      # and a cable in the RJ45
cmake -B build/n6eth -DEMU_PLATFORM=stm32n6 -DEMU_NET=ON \
      -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake     # the N6's: eth is its own
```

The serial console says what there is to connect to, and says it again each
time that the cable goes in or out:

```
net    Ethernet; this port stays a console
net    100 Mb/s, full duplex; asking for an address
net    192.168.1.74; telnet 23, gdb 1234, tftp
```

**The address is given by DHCP**, under the name `emu-` and the last six
digits of the board's MAC address. On a cable to a PC that gives none the
board waits six seconds and is `EMU_NET_ADDR`, 192.168.7.2, and the PC's end is
set by hand (`ip addr add 192.168.7.1/24 dev <its port>`); DHCP goes on asking
meanwhile, and is believed once somebody answers. The MAC address is made of the
part's serial number, with the bit that says that nobody gave it.

**Whoever is on that network can use the board**: telnet, gdb and TFTP ask for no
password, and an upload runs. A serial link had one other end; this has as many
as the network does.

Both consoles have everything: what the firmware and the guest print goes to
the UART and to telnet, and a key is taken from either.

What is under it is `src/net/emu_ether.h`, nine functions, and net_ether.c
between them and lwIP, which copies each frame in and out. Four things fill it, and
a fifth [below](#over-usb):

- `src/platform/stm32f746/eth.c`, **the F746's controller**, on the Nucleo-144's
  pins (UM1974 table 11: JP6 and JP7 on, as they come). Four buffers to receive
  and two to send, 1,536 bytes each, in ordinary RAM behind the D-cache: each
  descriptor is a cache line of its own, which its longer form is the size of,
  and is cleaned out or discarded as it changes hands. A frame's arrival is an
  interrupt that sets a word; the run loop reads that word between two slices,
  as it reads the UART's ring, and a parked board sleeps until it.
- `src/platform/stm32n6/eth.c`, **the N6's**, another generation of controller
  on other pins (UM3417 table 10): eight buffers to receive and four to send, beside
  the guest's memory. It is a master on a bus that asks who one is, and is made one
  of the processor's own domain (the RIF); and its clock, out of reset, stops with
  the core, whose sleep it is to end.
- `src/platform/stm32/phy.c`, the PHY beside either, by the registers that 802.3
  gives every one.
- `src/platform/host/host_ether.c`, a TAP device, `emu-host --tap NAME`.

**The controller is the emulator's then, and no more the guest's**: its
registers, 0x40028000 to 0x40029FFF on the F746 and 0x58036000 to 0x58037FFF on the
N6, are left out of the peripheral window, and a guest that reads them is given a
fault.

Measured on the F746 on 2027-01-01, on a 100 Mb/s switch: 0.17 ms for a ping of 56
bytes and 0.49 for 1,472; an address 3.8 s after the start, 1.8 of them the two
ends agreeing on a speed; 205 to 233 kB/s for an upload, which is the flash being
written and one block at a time. RV32 CoreMark x400 under the JIT at 7.30 cycles an
instruction with the cable in, 30 hand-offs to the stack in 3.3 s, and 7.44 with a
ping each 2 ms, 1,325 hand-offs; nothing dropped in either. It leaves the guest 148
KiB, for 156 over PPP.

On the N6 the same day: 0.17 and 0.47 ms a ping, 613 to 817 kB/s an upload, which goes
to RAM there; CoreMark x1000 at 10.17 cycles an instruction, and 10.37 with a ping each
2 ms. 1,340 KiB for the guest.

`scripts/check-host-net.sh` runs the whole check over it with no root and no board:
a TAP device in a network namespace, first where nobody gives an address and then
with a DHCP server that knows one address (`scripts/dhcp-one.py`); the matrix's
`host-eth`. On a board: `EMU_NET_ADDR=<its address> scripts/check-board-net.sh
--no-flash`, which both boards pass. The cable taken out and put back was tried on the
F746, by turning its PHY off and on through the probe.

### Over USB

```sh
cmake -B build/f7usb -DEMU_PLATFORM=stm32f746 -DEMU_NET_LINK=usb \
      -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake   # CN13, micro-USB
cmake -B build/n6usb -DEMU_PLATFORM=stm32n6 -DEMU_NET=ON -DEMU_NET_LINK=usb \
      -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake   # CN8, USB-C
```

A second cable, from the board's **user** USB connector to the PC, beside the
ST-LINK's. The board has to be powered by the ST-LINK before that cable goes in: on
the F746's Nucleo CN13 powers nothing, and the manual warns of current through the
pins (UM1974, 7.10). The PC finds a network card (`lsusb`: `1209:0001`, numbers that
pid.codes keeps for what does not leave a bench) and has a driver for it, CDC-NCM;
only Linux's, `cdc_ncm`, was tried. The console says:

```
net    USB; this port stays a console
net    192.168.7.2, and 192.168.7.1 for the PC; telnet 23, gdb 1234, tftp
```

**The board gives the PC its address**, by a DHCP server of ours with one to give
(`src/net/net_dhcpd.c`): `EMU_NET_PEER`, for the board's `EMU_NET_ADDR`. With
NetworkManager there is nothing to do by hand. It names no router and no name server,
so that the PC keeps its own. The N6's are 192.168.8.2 and 192.168.8.1, and both
boards can be on one PC at once.

[tinyusb](https://github.com/hathach/tinyusb) 0.22.0 (MIT) is the USB stack, fetched as
lwIP is (`cmake/tinyusb.cmake`), its device half alone and built for no operating
system: it is called on lwIP's task and nowhere else, as `src/platform/stm32/usb_net.c`
fills the same nine functions as a controller of Ethernet, and the interrupt moves the
bytes between the part's FIFOs and the buffers, and queues what happened. No DMA, so
nothing to clean out of a cache. Under it, a file a board:

- `src/platform/stm32f746/usb.c`: OTG_FS and its own PHY, 12 Mb/s. USB wants 48 MHz
  within a quarter of a percent, which the part's internal oscillator is not: with this
  link, or a guest's USB device on the connector, the clocks start from the ST-LINK's 8 MHz, and where that does not come
  the firmware runs from the other and says `no 8 MHz from the ST-LINK`.
- `src/platform/stm32n6/usb.c`: OTG1 and a high speed PHY, 480 Mb/s, from the board's
  48 MHz crystal, which nothing else here uses. The USB-C connector's power chip is left
  as reset has it: what a PC sees is a device.

Their registers are the emulator's, as the Ethernet controller's are above:
0x50000000 to 0x5003FFFF on the F746 and 0x5803FC00 to 0x5807FFFF on the N6. With
another link and `-DEMU_VIRTIO=ON` they are what is under the guest's own USB device
([virtio.md](virtio.md#the-usb-device)), and just as hidden.

Measured on 2027-01-01, `scripts/check-board-net.sh --no-flash` passing on both:

| | F746, 12 Mb/s | N6, 480 Mb/s |
|---|---:|---:|
| a ping of 56 bytes, and of 1,472 | 1.7 ms, 4.6 ms | 1.5 ms, 1.5 ms |
| answers to bursts of eight of 1,400 bytes, each way | 514 kB/s | 3,383 kB/s |
| an upload (`isatest`, 61 kB) | 124 kB/s, to flash | 340 to 356 kB/s, to RAM |
| CoreMark x400 under the JIT, cycles an instruction | 7.28 | 10.43 |
| the same with a ping each 2 ms | 7.59 | 10.46 |
| left for the guest | 142 KiB | 1,345 KiB |

**Most of a ping's time is the PC's.** Linux's driver keeps a frame for 400 µs or more
in case another comes to go with it (`/sys/class/net/<it>/cdc_ncm/tx_timer_usecs`), and
TFTP, which sends one block and waits, goes at that pace. The same driver drops what it
cannot queue when more comes at once than the cable takes: of 320 frames of 1,400 bytes
in bursts of sixteen the F746 answered 261, the PC counting the 59 others itself
(`statistics/tx_dropped`). With room for one such frame a transfer it did so from bursts
of five on, which is why the board takes transfers of 3,200 bytes. What reached a board
was answered, each byte of it.

The cable taken out is a bus that goes silent, and the console says `no cable, or nobody
at its other end`; tried on the F746, by its controller's own disconnection, and back.

The DHCP server is held by `test_dhcpd` and by `fuzz-dhcpd`
([fuzzing.md](fuzzing.md#what-arrives-from-outside-the-guest)).

### And a guest's

With `-DEMU_VIRTIO=ON` the guest has a network card on the same link, Ethernet or
USB, with an address of its own ([virtio.md](virtio.md#the-network-card)); and where
the link is not USB, the board's USB connector is the guest's.

### On a task of its own

lwIP runs on a FreeRTOS task of its own, and every call into it is made
there: starting the stack, starting gdb's listener, and each poll are
jobs `emu_os_net_call()` hands to the task. The run loop **waits** for
each job to finish. The stack still never runs beside a guest
instruction: it reads and writes guest memory and registers for gdb, and
programs the flash an image executes from, which is safe only between
slices -- where the run loop hands over. What the task buys is lwIP's
own stack (2,444 bytes of 4,096 at peak on the F746, under telnet, gdb
and TFTP) and a task a future device can wake; it is still `NO_SYS`,
with no locking in lwIP.

**The hand-off is the cost, so the run loop asks first.** Two switches,
**1,742 to 1,886 cycles** on the F746 by the board's own count, against
a slice of 60,000 to 210,000 -- 1 to 3% if it happened every slice,
which is what the inline poll did. `emu_net_wants_poll()` reads plain
state on the run loop's task and says yes only for a received byte
(`board_console_rx_ready()`, which every board now has), console or gdb
output queued for a client, or a timer due, from lwIP's own
`sys_timeouts_sleeptime()` and at least once a second. The stack's turn
comes once there is something to do. In RV32 CoreMark x120, 2.07 s on
the F746 with telnet connected, that was **12 to 14 hand-offs and
31,000-36,000 cycles**, 0.008% of the run, at 14.71-14.85 host cycles an
instruction. The run summary prints both: `os net on its own task: N
hand-offs, M cycles in switches`.

The gdb stub's replies went to `tcp_write` from wherever the stub was:
from lwIP's receive path when answering a packet, and from the run loop
when reporting a stop. They go into a 4 KiB ring now, which the poll
drains after its input, so a reply to a packet still leaves in the poll
that brought the packet.

Checked with `scripts/check-host-net.sh` -- the host on the POSIX port
and on the SMP port, and the F746 over SLIP -- and RV32 CoreMark's CRC on
the board. PPP differs only in how bytes reach the stack, which this did
not touch, and was not run: `pppd` wants the real root.

---

## Bringing it up

```sh
cmake -B build/f746 -DEMU_PLATFORM=stm32f746 \
      -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake
cmake --build build/f746 --target flash

./scripts/ppp-up.sh              # *after* the board prints "net ... on this port"
ping 192.168.7.2
```

(`-DEMU_NET_LINK=slip` and `sudo ./scripts/slip-up.sh` for the other
link.) Order matters: the board prints its banner on the serial line and
*then* hands the port over, so attaching first loses the banner and
attaching late is harmless — everything printed before a client
connects is held in a 4 KiB ring and delivered on connect.

| | default | option |
|---|---|---|
| board | `192.168.7.2` | `EMU_NET_ADDR` |
| host | `192.168.7.1` | `EMU_NET_PEER` |
| mask | `255.255.255.0` | `EMU_NET_MASK` |
| the pins' port | `5850` | `EMU_PINS_PORT` |

### The same stack on the host runner

`emu-host --ppp` (in a `-DEMU_NET=ON` build) opens a pty, and `pppd`
attaches to it exactly as it attaches to `/dev/ttyACM0` -- so the lwIP,
telnet, TFTP and gdb stub a board runs become debuggable with the tools
a development machine already has:

```sh
./build/hnet/emu-host --ppp <guest>     # prints a /dev/pts/N
scripts/ppp-host.sh /dev/pts/N          # pppd, which needs root
```

`--ppp=DEV` uses an existing device instead of a new pty. It took the
device as the next argument until 2026-10, so the line above took the
guest for a device and printed the usage -- for as long as nothing ran
it, which the next paragraph is about.

The runner's default subnet is 192.168.8.x, so it can be up beside a
board on 192.168.7.x.

**And it is tested without root.** `scripts/check-host-net.sh` runs
`scripts/check-board-net.sh --no-flash` -- ping, a guest uploaded over
TFTP and graded from the telnet console, gdb reading the pc, and
`virtiotest` uploaded twice to a runner started with a virtio console
(a reload must keep the devices: [host/README.md](host/README.md)) --
against a `-DEMU_NET=ON -DEMU_NET_LINK=slip` runner, from inside
`unshare -rn`: a network namespace of its own, where a TUN device needs
no privilege and `scripts/slip-tun.py` bridges it to the runner's pty
as it does to a board's UART. PPP would need `pppd`, which wants the
real root; the stack, the console, TFTP and the stub are the same code
over either link. The matrix's `host-slip` row runs it under `--test`
(7 s), and `host-net` still only builds the PPP form.

```sh
cmake -S . -B build/hnet -DEMU_NET=ON -DEMU_NET_LINK=slip
cmake --build build/hnet
scripts/check-host-net.sh build/hnet
```

**The same, against a board.** `--board DEV` flashes a SLIP firmware
and bridges the namespace's TUN to the board's UART instead -- the port
opens inside the namespace like any other file -- and `-- CMD` runs a
command there in place of the checks, with `EMU_NET_ADDR` set. Which
is how a suite runs on hardware with no root:

```sh
cmake -S . -B build/f746slip2m -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake \
      -DEMU_PLATFORM=stm32f746 -DEMU_NET=ON -DEMU_NET_LINK=slip \
      -DEMU_MAX_INSN=2000000 -DEMU_PROBE=<vid:pid:serial>
cmake --build build/f746slip2m --target flash
scripts/check-host-net.sh --board /dev/serial/by-id/<the board's> build/f746slip2m -- \
    env EMU_HOST=$PWD/scripts/emu-board scripts/run-riscv-tests.sh
```

`EMU_MAX_INSN=2000000` because the shim cannot pass `--max-insn`, and
the Berkeley tests end by looping (docs/validation.md): at the default
100 M each one would spend twenty seconds parked. `scripts/emu-board`
uploads one file -- an ELF stripped, or a flat image given `--load`
wrapped in a one-segment ELF at that address, so the board copies it to
RAM. It sent two halves, `rom` and `ram`, from before the board took one
file, so each half had been arriving as an image of its own.

## What is served

| port | service | use |
|---|---|---|
| 23 | telnet | the console: banner, guest output, traces, results |
| 1234 | gdb RSP | `target remote 192.168.7.2:1234` — debugs the **guest** |
| 69/udp | TFTP | upload a guest image and run it without reflashing |

and one thing is sent without being asked for, to the peer's port 5850/udp:
[what the guest's part has on its pins](#the-pins--udp-5850).

### Traces and console — telnet

```sh
telnet 192.168.7.2
```

Raw TCP carrying exactly what the serial console carried. Everything
printed before you connect is buffered, so the boot banner survives —
which is what makes it usable at all, since the banner is where the IP
address and the guest RAM figure are printed.

With `-DEMU_ENABLE_TRACE=ON` the per-instruction trace comes out here
too. It is slow and it is the fastest way to find where execution
diverges: read the **pc deltas**, because an instruction that changes the
pc without retiring is a trap.

### gdb — port 1234

```sh
gdb-multiarch build/f746/guest/isatest.elf \
  -ex 'target remote 192.168.7.2:1234'
```

This debugs the **guest**, not the firmware — breakpoints are guest pcs.
To debug the emulator itself, use OpenOCD on the SWD port instead; see
[gdb.md](gdb.md), which also covers why breakpoints are a pc list rather
than a patched instruction.

The stub is started after the guest exists and before it runs, so a
debugger that connects immediately finds the guest at its reset vector.
Failure to start is not fatal: a board that cannot serve gdb still runs
guests, and saying so beats halting.

The register layout follows the frontend built in, not the platform —
gdb's `g` packet is a fixed per-architecture concatenation and gdb does
not ask.

### Guest images — TFTP

```sh
tftp 192.168.7.2 -c put guest.bin       # or an ELF; the name is not read
```

One file, into the flash arena -- on the N6, which has no flash, AXISRAM3 to 6, 1,792
KiB that a reset empties -- then the guest restarts on it. An ELF
is placed by its program headers -- text mapped from flash where it
lies, writable segments copied to RAM -- and a flat image runs in place.
It used to be two pseudo-files, `rom` and `ram`, while the board had to
be told where the read-only part ended; the guest copies its own `.data`
now, so there is nothing to tell it.

What makes it fragile, and what each costs:

- **There is no length in a TFTP request**, so running out of arena is
  how its end is discovered: the write fails, the board erases, and the
  client's retry succeeds. One transfer per erase cycle is meant to
  fail.
- **lwIP's TFTP server keeps one session and never reclaims it**, so a
  client killed mid-transfer would wedge every later upload behind "Only
  one connection at a time is supported". `emu_net_tftp_poll()` is a
  watchdog that rebuilds the server after 8 s of silence. It triggers on
  idleness rather than on the server's own state because lwIP refuses a
  request before `ctx->open()` is ever reached -- a watchdog gated on
  the wrong observable is a watchdog that never fires.
- **lwIP closes a finished transfer and an abandoned one the same way**:
  `close()` on the last block, on its own timeout, and from the
  watchdog's `tftp_cleanup()`, with nothing to say which. `write()` sees
  every block first, the empty one ending a multiple of 512 bytes
  included, so a transfer is complete exactly when its last block was
  short. Anything else is skipped -- the bytes are passed over in the
  arena, not erased -- and the console says `upload abandoned after N
  bytes; nothing run`.

  The board used to commit an abandoned transfer and run it, and every
  first upload after a flash was one: that upload erased the arena
  first, its 256 KiB sectors, during which the board hears nothing;
  the client retransmitted its request, was refused as a second
  session, and stopped after one block; and the watchdog committed the
  512 bytes and ran them. The F746 no longer erases there if the
  arena's blank tail is at least 64 KiB, which after a reflash it
  usually is. `check-board-net.sh` sends one block and goes silent, and
  requires the board to say it dropped it; with the commit put back that
  check fails, on the host and on the board.
- **On the F746 the arena is the 256 KiB sectors that the firmware is not in**,
  asked of the linker (`__flash_image_end`): two of them, 512 KiB, behind a firmware of
  310. Until 2027-01-01 it was all three from 0x08040000 on, whatever the firmware
  was, and the upload that found it full erased the emulator's own end: the next call
  into lwIP was a fault. Ten uploads in a row are the check, one of which is refused
  and erases.
- **TFTP and gdb's `load` share the arena, and one upload at a time
  owns it.** Whichever client begins takes the upload over: the other's
  later writes are refused, and whatever the abandoned one programmed is
  skipped like any abandoned transfer. They had shared the upload's
  start with no owner, and gdb's bytes inside a TFTP transfer's space
  ran as part of the next image (`fuzz-upload`). A gdb write must fit
  the arena -- one of nothing at a large offset had set the image's
  length past it, and on the F746 the arena ends where flash does -- and
  a gdb load into a full arena is erased and retried, as TFTP's is.

### The pins — UDP 5850

A frontend whose part has ports (G4MH's U2B6:
[frontend/g4mh.md](frontend/g4mh.md#the-ports)) reports every output's state
to the host end of the link, `EMU_NET_PEER`, port `EMU_PINS_PORT` (5850) -- or,
where a DHCP server gave the address and there is no one other end, to the whole of
that network. The
host runner does without a link: `--pins-udp HOST:PORT`, a socket of the
process's own, an IPv6 address in brackets.

```sh
scripts/pins-watch.py                   # what changed, pin by pin
nc -kul 5850                            # or the datagrams as they are
./build/host-all/emu-host --frontend g4mh --load 0x80000000 \
    --pins-udp 127.0.0.1:5850 tests/guest/g4mh/pins.bin
```

One datagram is the whole state, in ASCII, so that a lost one costs nothing
that the next does not have:

```
pins 30 1449
P02 -----1.0....0... 62
P27 ---------------0 1
P32 ---------...1.1. 12
```

Its number and the milliseconds since the firmware or the runner started; then a line for each
bank that has ever had an output: sixteen characters from pin 15 to pin 0 --
`0` and `1` driven, `z` an output that has let go (open drain, or turned off
by an error), `.` not an output, `-` no such pin -- and how many times one of
them has changed since the guest was started.

A change is sent between two of the run's slices, and no sooner than 20 ms
after the one before: a program that toggles a pin at a megahertz is not a
megahertz of datagrams, and its count says what was not shown. With nothing
changing, one a second, so that who starts listening late sees the state. The
last is sent when the guest stops.

`tests/guest/g4mh/pins-check.py --listen 5850` is the check of it over the
link, on the runner and on a board (`scripts/check-host-net.sh`'s header has
the command), and ctest `guest-g4mh-pins` that of `--pins-udp`.

## Costs, measured

| | guest RAM |
|---|---|
| `EMU_NET=OFF` | 282 KiB |
| `EMU_NET=ON` | **265 KiB** |

Against the worst architecture test's 222 KiB, so the suite fitted then.
The default RV32 firmware of 2026-12-23, with the JIT's 64 KB in it,
leaves 184 KiB without the network and 156 KiB with it.
`rx drops 0` across a full `isatest` run.

## Two traps

**`__WFI` stops the clock lwIP tells the time by.** `sys_now()` comes
from `board_cycles()`, which is DWT CYCCNT — a counter of *processor*
cycles, gated by `__WFI`. Parking in it slowed the stack's notion of time
to **6% of real time**: 29 seconds of wall clock advanced lwIP's clock by
1.74. Every timeout in the stack is slowed by that factor, which became
fatal in TFTP, whose 10-second session timeout then needs ~3 minutes. The
park loop no longer sleeps while the stack is up. On the F746 the
counter stops only while DBGMCU_CR.DBG_SLEEP is clear, which every build
there now sets: a quarter of a second of WFI counts 53,999,852 cycles
with it, and 43,558 without -- only the time awake, across 250 SysTick
wake-ups ([stm32f446/README.md](stm32f446/README.md#interrupts)). So the
park loop can sleep there with the stack up, and does over Ethernet, whose
frames wake it (`emu_board_link_wakes`); over a serial line it does not, since
a parked firmware saves nothing anyone here has asked for.

**The host end of the wire has two settings that fail silently.**
`slattach -s 921600` does not work — net-tools maps `-s` through a fixed
table of `Bxxx` constants that stops short of it, and fails the open
outright. That one at least says so. The other does not: **slattach
clears `CSIZE` without setting it**, so the line comes up at **cs5**, and
five data bits against the board's eight means every frame misassembles
and SLIP discards all of it. `stty raw` does not touch `CSIZE` either.
`scripts/slip-up.sh` sets the line with `stty` before and after slattach
and prints what it ended up with, because a mis-framed line is otherwise
silent — the board looks broken and every check on the board passes.
