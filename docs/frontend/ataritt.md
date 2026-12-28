# The Atari TT030

A frontend of its own, `atari-tt`: the [68030](m68020.md) at 32 MHz with its
MMU and a [68882](m68881.md), round the chips an [STE](atarist.md) has, and
what Atari added to them in 1990: memory only the processor reaches, a
second MFP, a picture of up to 1280 by 960, a hard disk, a clock that keeps
the date, and two more serial ports. It boots EmuTOS and TOS 3.06 to their
desktops.

It is there where both `-DM68K_020=ON` and `-DM68K_ATARI_ST=ON` are, the
host's defaults. Interpreted, and [translated](m68020.md#translated) with
`--jit`: 300 million instructions of TOS 3.06, its start and its desktop, are
7.9 s of the host's for 23.3, and the same picture.

## Running it

```sh
scripts/fetch-emutos.sh
build/play/emu-host --frontend atari-tt --ram 8388608 \
  --floppy games/ishar --disk tt.img \
  build/emutos/emutos-512k-1.4/etos512us.img
```

A TOS 3.06 of 524,288 bytes from a machine you own is given the same way. It
tests the memory first, which a key skips, and then waits for a hard disk
to be ready, which another does: 69 seconds of the machine's to its desktop
without.

The options are [the ST's](atarist.md#running-it), and these:

| option | |
|---|---|
| `--ram N` | ST-RAM and TT-RAM together; the largest arrangement that fits, below. 2 MB at least |
| `--disk FILE`, `--disk-ro FILE` | the hard disk, SCSI unit 0: an image of whole blocks of 512 bytes, partitioned as the machine has it. EmuTOS has the driver in the ROM; TOS wants one on the disk, as it did |
| `--machine LIST` | `monitor=colour` or `mono`, the 1280 by 960 one; `port=modem1` or `modem2`, which serial port the console is on: the ST's, or the Z85C30's second; `mmu=off`, for a program of the ST's that [writes over TOS's tables](atarifalcon.md#a-program-over-the-translation-tables), *Gods* among them; `joystick` |

| MB given | ST-RAM | TT-RAM |
|---|---|---|
| 2, 4, 10 | all of it | |
| 6, 8, 14 | 2, 4, 10 | 4 |
| 18, 20, 26 | 2, 4, 10 | 16 |

## What it has

- **Memory**: ST-RAM from 0, TT-RAM from `01000000`, the ROM at `E00000`
  and its first eight bytes at 0, and the first 16 MB seen again from
  `FF000000`, where a short address finds the chips. The first 2 KB and the
  chips are for the supervisor, by the function code of the bus cycle: a
  MOVES in a user's name is refused, and a table search made for a user's
  program is not.
- **Interrupts** through the SCU's two masks, with its requests to itself at
  levels 1 and 3 and the two registers only power clears. The picture's two
  are at 2 and 4, the Z85C30 at 5, both MFPs at 6.
- **Video**: the six modes, the ST's sixteen colours as a window on the 256,
  hyper-mono, sample-and-hold and the inverted plane. It is drawn as the
  beam goes, by whole lines: a colour, a byte of the picture or a mode
  changed on the way shows from the next row on.
- **MC146818A**: the date, the alarm, the three interrupts, the update's
  busy bit and 50 bytes that are kept while the runner runs and no longer.
  Its year is counted from 1968, as TOS has it.
- **SCSI**: an NCR 5380, by the program or by DMA, and one disk behind it
  that knows what a driver asks: test, sense, read, write, seek, inquiry,
  mode sense, capacity, format, start and stop, verify.
- **Z85C30**: both channels, asynchronous, with their clocks, FIFOs, errors,
  vectors and the DMA channel of the first.
- **DMA channels** that write a long word at a time and leave the last bytes
  of one that is not full in the residue registers, for the program to put
  in place.
- An STE's sound, floppies, keyboard and first MFP.

**Not there**:

- The VME bus: nothing is on it, and its addresses are bus errors.
- The LAN port and synchronous serial modes.
- The processor's caches, and with them the time a program loses to the
  memory it shares with the picture: ST-RAM is as fast as TT-RAM here.
- The blitter, which a TT never had.
- A drawing of what is round the picture.

## What the manual leaves open, and what is done here

| | here |
|---|---|
| how long a line and a frame are | a VGA monitor's for the TT's own modes, 256 of the 8 MHz bus's periods and 525 lines (59.7 Hz); the ST's low and medium in 512 periods, 262 lines, each shown twice; mono in 112 periods, 1,000 lines (71.6 Hz) |
| where the picture is in it | the TT's modes: rows from line 35 (320 and 640 by 480) or 30 (mono), the picture on from period 38 to 243 of 256, or 10 to 92 of 112; the ST's: from line 37, periods 38 to 499 of 512. What a program sees of this is when the counters and the display enable move |
| which MFP is first at level 6 | the TT's |
| what reads where nothing is, below 10 MB | ones. Beyond it, a bus error |
| what a chip on half the bus leaves on the other | ones |
| the sense of the plane's inversion | the manual says setting bit 1 of colour 0 inverts it. Atari's ROM and EmuTOS both set it for black on white, and are right only if a set bit is the straight picture: it is that here |
| sample-and-hold | a pixel of colour 0 keeps the colour of the one before it, from black at each line's start; none in the modes of one plane |
| how long the disk takes | a millisecond to find a block, and four megabytes a second |
| the divider let go | the first second ends half a second later, as the MC146818A's sheet says |
| where a program of a user's reads the reset vector | allowed: the ROM answers there |

## What holds it

- `test_ataritt.c`: 55 million checks, from the manual: the memory's
  seventeen arrangements, every address of the I/O page against the
  manual's map, the masks, the calendar over every month in both notations
  and every day there is in 32 bits of seconds, fifteen periodic rates, the
  frames' lengths and what the counters count, every mode's pixels against
  a model that reads the registers and the memory, and what comes next
  asked at thousands of moments, the disk's DMA at every alignment, onto a
  program that has run too, the two serial ports.
- **Its mutants**: every line of the six `tt_*.c` files broken in turn,
  1,561 of them, 18 of which do not compile. The first run left 242 and
  showed what the test lacked: whole rows of pixels at the edge of a
  change, what an event says of the one after it, a transfer over code. 123
  are left, each read: an array a place longer, a bound two ways of saying
  the same, the rows of two modes that are reserved, a value nothing reads
  before it is written, an event that comes early and finds nothing to do.
- `test_scsi.c`, `test_z85c30.c`, `test_mc68901.c`: the chips alone.
- **The ROMs**: EmuTOS's own test of the machine and a program in its AUTO
  folder (`tests/guest/atarist/autotest.c`), on a colour monitor and on the
  mono one with the console on the Z85C30: files written on the floppy and
  on the hard disk and read back out of the image, the two clocks against
  each other, the TT-RAM, the FPU (ctest `atari-tt-emutos-colour`,
  `atari-tt-emutos-mono-modem2`). TOS 3.06 the same by hand, without the
  hard disk's part.
- **No TT was asked.** What only a program of the time would show, as the
  line's length, is a guess until one runs here.

The sources: Atari's "TT030 Hardware Reference Manual" of June 1990, the
data sheets of the chips, and the Atari Compendium's list of registers.
