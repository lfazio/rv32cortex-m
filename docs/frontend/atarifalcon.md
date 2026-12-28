# The Atari Falcon030

A frontend of its own, `atari-falcon`: the [68030](m68020.md) at 16 MHz on
an ST's bus, a socket for a [68882](m68881.md), a [DSP56001](dsp56001.md)
beside it at 32 MHz, and round them what an [STE](atarist.md) has with a
picture of any size in up to 65536 colours, sixteen-bit sound through a
matrix that has the DSP in it, an IDE disk, SCSI, a clock that keeps the
date and a second serial chip. It boots EmuTOS and TOS 4.04 to their
desktops.

It is there where both `-DM68K_020=ON` and `-DM68K_ATARI_ST=ON` are, the
host's defaults. Interpreted, and [translated](m68020.md#translated) with
`--jit`: 300 million instructions of TOS 4.04 are 11.6 s of the host's for
27.1, and the same picture. The DSP56001 is interpreted either way.

## Running it

```sh
scripts/fetch-emutos.sh
build/play/emu-host --frontend atari-falcon --ram 4194304 \
  --floppy games/ishar --disk falcon.img \
  build/emutos/emutos-512k-1.4/etos512us.img
```

A TOS 4.04 of 524,288 bytes from a machine you own is given the same way. TOS
4.92 came on a floppy, which a ROM of 4.04 loads: `--floppy` for that one, and
the ROM as here. In the ROM's place it would show nothing, ever, so an image
that says it is a disk is refused there, on an ST and a TT too.

The options are [the ST's](atarist.md#running-it), and these:

| option | |
|---|---|
| `--ram N` | 1, 4 or 14 MB: the largest that fits, and no less than 1 |
| `--disk FILE`, `--disk-ro FILE` | the hard disk: an image of whole blocks of 512 bytes, partitioned as the machine has it. EmuTOS has the driver in the ROM; TOS 4.04 wants one on the disk, as it did |
| `--machine LIST` | `monitor=vga` (the default), `colour`, `tv` or `mono`; `disk=ide` (the default) or `scsi`, which cable that disk is on; `mode=640x480x256`, [what it comes on with](#its-video-mode); `fpu`, a 68882 in the socket; `mmu=off`, [for a program of the ST's that writes over TOS's tables](#a-program-over-the-translation-tables); `pad` and `joystick` |

An image of an IDE disk is in the order the machine's memory has: a disk
taken out of a Falcon and read by a PC has its bytes in pairs the other way
about, and is turned first (`dd conv=swab`).

### Its video mode

`--machine mode=WIDTHxHEIGHTxCOLOURS` is the mode the battery's memory keeps
for the machine to start in:

| monitor | sizes | colours |
|---|---|---|
| `vga` | 640 by 480 or 240 | 2, 4, 16, 256 |
| | 320 by 480 or 240 | 4, 16, 256, 65536 |
| | an ST's: 640 by 400, 640 by 200, 320 by 200 | 2; 4; 16 |
| `colour`, `tv` | 640 by 200 or 400, 768 by 240 or 480 | 2 to 65536 |
| | 320 by 200 or 400, 384 by 240 or 480 | 4 to 65536 |

EmuTOS's desktop is in that mode. **TOS 4.04's is not**: the ROM starts in it,
and its desktop then takes the one its own settings name, 320 by 200 in 16
colours unless a disk says otherwise. There, "Set Video..." in the Options
menu: 256 colours, 80 columns and "Double Line" off are 640 by 480, "ST High"
is among the compatibility modes, and "Save Desktop" (the V key) writes the
choice to the disk in drive A, from which the machine then starts in it. That
disk is one to be written: not with `--floppy-ro`, nor a game's.

## Programs tried

The ten disks of the "Falcon 1 PD Collection", with TOS 4.04 (2026-12-26). Most
of what is on them is of the ST's time and asks for 640 by 400 in black and
white: `--machine monitor=mono`, or on a VGA monitor ST High among the
desktop's video modes.

| disk | |
|---|---|
| 1 | *Abbrevia*, *STZip*: work |
| 3 | *ArcGSh*: works |
| 4 | *Buggi-Paint*, *CalAppt*: work |
| 6 | *Terminer*, *WF-Edit*: work |
| 7 | *Same*, a game: its title and its choice of a board. **There is no board on the disk**: it looks for `BOARDS\*.BRD` |
| 8 | ***Shift 3*, a game: played.** `SHIFT_NS.PRG` beside it ends in a bus error: the file lacks 8 of the 28 bytes of a program's header, so it would on a Falcon |
| 9 | *Paula* 2.2a, a player of modules: its window; there is no module on the disk. *Petra* puts itself in memory |
| 10 | *Ger2En*: works |

Disks 2 and 5 have archives and icons and nothing to start; what is in an
archive was not unpacked. *Shift 3*: `SHIFT.III\SHIFT.PRG`, "Ok" to "TOS 404 =>
No Sound!", a language, "Start now!", then a file of levels out of `LEVEL`,
twice Return for no name and no password, and once more for its options.

A program starts with the machine if the disk has a `NEWDESK.INF` with a line
`#Z 01 A:\DIR\PROGRAM.PRG@`. TOS 4.04 looks for it no further than an `#E` line
that says no video mode, as an ST's does not; `#E 18 01 00 06 00 98` is ST High
on a VGA monitor.

And the ST's games there are here, with TOS 4.04 and `--floppy-ro`
(2026-12-28):

| game | |
|---|---|
| *Gods* (Renegade, 1991) | `--machine joystick,mmu=off`: its protection, intro and music, the change of disk, level 1. Without `mmu=off` it stops 40 seconds after the switch, as below |
| *Frontier: Elite II* | its intro; no option wanted |
| *Ikari Warriors* | its title and its demonstration |
| *Ishar*, *Ishar II* | past the first picture with a key, to the credits and to the story |
| *Indiana Jones*, *The Secret of Monkey Island* | to the desktop, from which they are started by hand; not gone further into |
| *International Karate +* | **does not work, for want of an ST's ROM.** It takes its random numbers from `FC0000`, where an ST of TOS 1.0x has the ROM and a Falcon answers nothing: a bus error, which the game's own handler calls "BUM COPY". F1 as soon as it has loaded starts a match instead of the demonstration, and the first number drawn in that ends it. `atari-st` with TOS 1.04 plays it |

### A program over the translation tables

TOS 3 and TOS 4 turn the 68030's MMU on, with every address where it was, and
keep its tables at `000700`. An ST has a few unused bytes there and then the
system's variables, and a game that took the whole machine for itself put its
code there: *Gods* does. The processor goes on with the 22 translations that it
remembers (128 here) until it needs one it has not got, reads instructions for a
table and has a bus error; taking that needs a stack, which has no
translation either. That is the end of it, on a Falcon as here, as far as the
documents say: nobody here has asked one.

The runner says so, "a program wrote over the 68030's translation table", in
place of a double fault's words, and `--machine mmu=off` is the remedy: TC
keeps what is written to it and turns nothing on. What TOS maps is itself, so
it misses nothing. A program that maps memory of its own, an operating system
of more than one task, is not to be run so. The option is
[the TT's](ataritt.md) too, where the same game stops for the same reason under
TOS 3.06.

## What it has

- **Memory**: RAM from 0 with its first 2 KB for the supervisor, the ROM at
  `E00000`, the IDE port at `F00000`, the chips from `FF8000`; 24 address
  lines, so what an ST's program writes as a short address is where it was.
- **The switches** at `FF8006` and `FF8007`: the monitor and the RAM as the
  ROM reads them, and the blitter's clock, 8 or 16 MHz. The processor's own
  is 16 MHz whatever that says.
- **The VIDEL**: every one of the 98 modes TOS 4.04 sets, on a VGA monitor
  or a television, from 320 by 200 to 768 by 480, in 2 to 65536 colours, with
  lines twice or in two fields; an ST's three and its palette; the fine
  scroll, the words left out after a row, the banks of 16 colours; the
  counters of the beam. It is drawn as the beam goes, by whole lines.
- **The sound**: the DMA's two channels, playing and recording, of 8 or 16
  bits, one to four pairs a sample; the matrix, each source by its crystal
  and the divider; the way between the DMA and the DSP that goes when either
  is ready; the attenuators and the YM2149 by the ADC's gain; the two
  interrupts of a frame's end.
- **The DSP** and its 32K words outside: a program's all of them, X's the
  second half and Y's the first. Its host port is at `FFA200`, its interrupt
  at level 6 behind the MFP's, its reset on the YM2149's port A.
- **IDE**: one drive that knows what a driver asks: identify, read, write,
  verify, multiple, seek, geometry, diagnostics
  ([ata.c](../../src/frontend/m68k/ata.c)). **SCSI**: the TT's NCR 5380,
  behind the ST's DMA chip.
- **MC146818A** with the date from 1968, as TOS has it, and 50 bytes that
  are kept while the runner runs and no longer: bytes 14 and 15 are the mode
  to start in, as TOS 4.04 was asked, there being no document that says. **Z85C30**: both channels as
  on the TT; the console is on port B, the one the back has.
- An STE's floppies, keyboard, pads, blitter and first MFP.

**Not there**:

- The external connector of the DSP and its clock: a source on it is silent
  and gives no word at all, since its clock comes from there.
- A microphone: what the ADC hears is the YM2149, or nothing.
- The processor at 8 MHz, and its caches.
- What is round the picture: a VIDEL's border is not drawn, nor a picture
  that goes on past its field's end.
- The microwire's registers: plain storage, as nothing is on it here.
- The MFP's serial port, which is on no connector of a Falcon's.
- The LAN port and synchronous serial modes.

## How what is known is known

Atari never published a manual of the machine that was sold. Its drafts of
December 1991 and August 1992 describe a chip that was not: other registers'
names, no numbers for the line's clocks. What was read, by its weight:

1. **TOS 4.04**, as a document of the machine it was written for. Its tables
   have the registers of 98 modes, whose sizes VsetMode's and VgetSize's
   documentation gives: from the two together come the clocks of a count, the
   64 clocks and 16 pixels between a line's start and its first pixel, and
   which bit is which crystal.
2. The Atari Compendium's register list, and its XBIOS chapter for the sound:
   what Devconnect, Setmode, Soundcmd and Dsptristate say each does.
3. The specification of August 1992, for what TOS does not touch.
4. The chips' own data sheets.

| left open by all of them | here |
|---|---|
| the crystal of a television's modes | the ST's bus's times four, 32.085 MHz: a line of 2,048 clocks is 63.8 µs |
| when a register of the VIDEL is looked at | at the next line's start, but for the address, at a field's |
| a row whose words are not what its width is | within 48 pixels of it, the row is the picture |
| 8260 written alone, as an ST's program does | it brings the row's length and the pixel's, as TOS has them |
| what follows 8006's low bits, 860F, 8000 | what TOS wants of them: the RAM's size, 0, and what was written |
| `TRxCB` of the Z85C30 | 2.4576 MHz, as `RTxCB` |
| a word of the matrix's | loaded where its eighth of a sample begins, and there whole where the next does: a DSP that sends what it has just received is a pair behind |
| the DMA and the DSP by asking | a word in 2 µs at the soonest |
| the disks | IDE: 4 ms to find a sector and a quarter of one for the next; SCSI: a millisecond, and two megabytes a second |

## What holds it

- `test_atarifalcon.c`: the memory's sizes, every address of the I/O page,
  the switches, the order of the interrupts and their vectors, the DSP's
  memory, reset, time and how late its interrupt is, the clock, the serial
  ports, IDE by bytes and words, SCSI and its DMA.
- `test_falconvideo.c`: 76 million checks. **Every mode TOS sets** with the
  registers it wrote, read back from it
  ([falcon_modes.h](../../tests/unit/falcon_modes.h)), against what the
  mode's number says it is: each pixel, the time of ten fields to the
  period, how many lines timer B counts, where the three counters are at
  2,300 moments. And colours, addresses and shapes changed on the way; rows
  of every length at the RAM's end; and what comes next, asked at 8,000
  moments.
- `test_falconsound.c`: 38 rates by what was recorded in 20 ms, and the
  position at 400 moments with a new rate at each; 240 arrangements of
  format, pairs and length, word by word from the DMA to the DMA; when a
  program hears of a frame's end; the DSP's way by the clock, by asking, and
  by each of the two with the other; the DSP that opens its port by itself;
  one sample alone; every step of the two attenuators to the last figure.
- `test_dsp56001.c` and `dsp.py`: [the DSP](dsp56001.md). `test_ata.c`,
  `test_scsi.c`, `test_z85c30.c`: the chips alone.
- **The ROMs**: `tests/guest/atarist/falcon.c`, a program that goes through
  XBIOS alone -- each mode by VsetMode, a program in the DSP, the sound's
  rates, a buffer played into another straight, by the DSP and by asking --
  and [the ST's](atarist.md) with files on the hard disk, on EmuTOS for each
  monitor and both cables (ctest `atari-falcon-*`), and on TOS 4.04 by hand,
  without the hard disk's part.
- **No Falcon was asked.**

**Each line of its four files broken in turn** (`mutate-file.py`): 1,910
mutants. 7 do not compile and 151 are left: 98 of the picture's 788, 32 of
the sound's 640 (one of them in translated code, which that build has not), 18
of the machine's 375 and 3 of the disks' 107; what a file's own test let
through was given to the others'. They were read one by one. What is left is
an array one longer than it is, a loop's turn over nothing, `>=` where the
two are equal by either way, an address's bit that is never set, a buffer
larger than anything put in it, a pointer that nobody needs wired twice, and
moments that are asked about sooner than something could happen.

What the tests found once they were there, in what already ran both ROMs'
desktops and both programs: a row whose last word is not whole read past the
RAM's end; a VIDEL that is not set up kept the clock of the monitor's; a
sound shorter than the FIFO ended and said nothing; a mono sound started
again began with the last one's half pair; a recording started again could
begin in the middle of a sample; and one word of a clock that had just been
changed came first.

And what the mutants showed was not asked, once it was: a frame of nothing
that was given an end never began, as nobody filled the FIFO any more; the
last pair of a sound was heard for an eighth of a sample too long; a DSP that
opens its serial port while nothing else goes waited up to 10 ms for
somebody to look; and five of the sixteen gains were wrong in the last
figure.
