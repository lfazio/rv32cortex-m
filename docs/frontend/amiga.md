# The Amiga

A frontend of its own, `amiga`: eight of Commodore's machines, from the 1000
of 1985 to the 4000 of 1992, that one with either of its processors, each with
its chips to the slot of the bus. All
start their Kickstarts, from 1.3 to 3.2, read and write floppies, and those
that had a hard disk read and write that. EmuTOS boots to its desktop on them.

`-DM68K_AMIGA=ON`, the default on the host and off on a board. The 1200, 3000
and 4000 want `-DM68K_020=ON` as well, the host's default too. The window and
the sound want `-DEMU_SDL=ON` (SDL3).

## Running it

```sh
cmake -B build/play -DCMAKE_BUILD_TYPE=Release -DEMU_SDL=ON
cmake --build build/play --target emu-host

build/play/emu-host --frontend amiga --jit --machine model=500 \
  --floppy Workbench.adf roms/Amiga/Kickstart/kick.a500.46.143

build/play/emu-host --frontend amiga --machine model=1200 --ram 0xA00000 \
  --floppy Workbench.adf --disk a1200.hdf roms/Amiga/Kickstart/kick.a1200.46.143
```

| `model=` | processor | chips | chip RAM | also | hard disk |
|---|---|---|---|---|---|
| `500` (the default) | 68000, 7.09 MHz | OCS | 512 KB | 512 KB of slow RAM, a clock | |
| `500+` | the same | ECS | 1 MB | a clock | |
| `600` | the same | ECS | 1 MB | | IDE |
| `1000` | the same | OCS | 512 KB | | |
| `2000` | the same | OCS | 512 KB | 512 KB of slow RAM, a clock | |
| `1200` | 68EC020, 14.19 MHz | AGA | 2 MB | | IDE |
| `3000` | 68030 and 68882, 24.8 MHz | ECS | 2 MB | a clock | SCSI, unit 6 |
| `4000` | 68030, 24.8 MHz | AGA | 2 MB | a clock | IDE |
| `4000/040` | [68040](m68040.md), 24.8 MHz | AGA | 2 MB | a clock | IDE |

| option | |
|---|---|
| `--ram N` | bytes, all of it together: chip RAM first, then the slow, then on a 3000 and 4000 what Ramsey has (1, 2, 3, 4, 8, 12 or 16 MB), and of the rest the largest board that fits, 64 KB to 8 MB, which the system places. **The default is 1 MB, and the 1200, 3000 and 4000 want 2 at least**: `--ram 0x200000`. A 3000 or 4000 is comfortable with `0x600000` |
| `--floppy FILE` or `DIR`, `--floppy-b FILE`, `--floppy-ro` | drives 0 and 1: a `.ADF` of 880 KB. Several to change between, as [on an ST](atarist.md#running-it). **It is written as the machine writes it**: keep a copy, or use `--floppy-ro` |
| `--disk FILE`, `--disk-ro FILE` | the hard disk, on the machines that have a port: an image of whole blocks of 512 bytes with a rigid disk block, as HDToolBox or a tool of today makes it. The driver is the Kickstart's own `scsi.device` |
| `--machine LIST` | `model=`; `ntsc`, for a machine sold in America; `drives=2`, a second drive with nothing in it; `chip=256`, `512`, `1024` or `2048` KB; `slow=0` to `1536` KB by 256; `chips=ocs` or `ecs` of a 500, 500+, 1000 or 2000; `clock`, where there was none; `fpu`, a 68882 beside a 1200's or a 4000's processor; `joystick` |
| `--jit` | [the translator](m68k.md#the-translator), whichever the processor: the same machine to the clock period |
| `--warp`, `--keys`, `--fb-dump`, `--audio-dump` | as on an ST |

In the window, a click gives the mouse to the machine and the middle button
takes it back; Page Down and Page Up change the disk; Alt + Enter is full
screen; and the lower right corner has [a light for each floppy
drive](atarist.md#the-drives-light). Keys are taken by where they are, so the Kickstart's keymap says what
is on them:

| the Amiga's | here |
|---|---|
| left and right Amiga | the two Windows keys; or, where the desktop keeps those for itself, F12 and Menu |
| Ctrl + Amiga + Amiga | the same three: the machine starts again |
| Help | F11, or Home |
| the keypad's `(` and `)` | Num Lock, Scroll Lock |
| a joystick in port 2 | a gamepad; or with `joystick` the arrows and right Ctrl or right Alt |

## ROMs and disks

None is in the repository: Kickstart and Workbench are not free to pass on.
[Linux](../linux.md#linux-on-the-m68k) needs neither: a ROM of ours starts it on
a 4000 with a 68040.
The machines want a Kickstart of 256 or 512 KB as the processor reads it: it
begins with `11 11` or `11 14`, and then `4E F9`. A file for one of two chips
(`-hi`, `-lo`), or with the bytes of each word swapped, is another thing.

- Workbench, by version:
  <https://www.planetemu.net/roms/commodore-amiga-operating-systems-workbench>

**A Workbench wants the Kickstart of its version**, and says so in two ways:

| Workbench | Kickstart | machines |
|---|---|---|
| 1.3 | 1.3 | 500, 1000, 2000, and 3000 with its own |
| 2.0, 2.1 | 2.04, 2.05 | 500+, 600, 3000 |
| 3.0 | 3.0 (39.106), 3.1 (40.x) | 1200, 4000, `4000/040` |
| 3.1.4 | 3.1.4 (46.143) | all of them |

With a disk of 2.1 or 3.0 a ROM of 3.1.4 asks for "a volume containing
LIBS/icon.library", then `workbench.library`: it has 80 bytes of each, that
print this, and the rest is on 3.1.4's own disks. The commands of 3.0 run on it
all the same, and its libraries.

What is free is EmuTOS 1.4, by `scripts/fetch-emutos.sh`: a ROM
(`build/emutos/emutos-amiga-rom-1.4/emutos-amiga.rom`) and a disk that a
Kickstart starts it from. It knows a Gayle's hard disk alone, a 600's or a
1200's.

A Kickstart is started without Workbench by a disk of one's own:
`tests/guest/amiga/amigados.py` makes a floppy or a hard disk with the files it
is given, and 2.04 and later have a shell and ECHO in the ROM.

## Games

With `model=500` and the Kickstart 1.3 that was in one, from their disks, each
as far as it says (2026-12-26). The sound of three was recorded and measured,
and nobody has listened to it: it begins with the title, and no more than one
sample in 15,000 is cut at full scale.

| | |
|---|---|
| *Xenon 2: Megablast* (Image Works, 1989), two disks | past its protection, the change of disk, the first level played |
| *Rick Dangerous* (Firebird, 1989), one | played: the boulder |
| *Rick Dangerous 2* (MicroStyle, 1990), one | played |
| *Populous II* (Bullfrog, 1991), one | the Workbench it starts from, its menu, a conquest chosen, then the question out of the printed manual, which was not answered |
| *PowerMonger* (Electronic Arts, 1990), one | its introduction, a name given, a new conquest: the map |

```sh
K="roms/Amiga/Kickstart/Kickstart v1.3 rev 34.5 (1987)(Commodore)(A500-A1000-A2000-CDTV).rom"
build/play/emu-host --frontend amiga --jit --floppy-ro \
  --floppy "roms/Amiga/Xenon 2" --machine model=500,joystick "$K"
```

- **Xenon 2, Rick Dangerous, Rick Dangerous 2** want `joystick`: the arrows,
  and right Ctrl or right Alt to fire. Fire goes past every title.
- *Xenon 2*: Page Down when it says INSERT GAME DISK and not before, then fire.
- *Rick Dangerous 2*: the introduction that whoever copied it put in front ends
  with a click.
- **Populous II, PowerMonger** want the mouse and no `joystick`. A click ends
  the credits. *Populous II* then leaves a Workbench: open the disk, then
  `Populous.II`. *PowerMonger* wants a name and Return first.

What they found that no test here had asked:

- **A program writes to the ROM**, with an AND in *Xenon 2*, and nothing
  happens: no bus error, as it was here. The machines with a Fat Gary, the
  3000 and 4000, are taken to do the same; no document says.
- **The 68000 runs what it had fetched**, not what a program has just written
  there ([the 68000](m68k.md#a-store-over-what-comes-next)).

## Workbench

From its disks, by the mouse and the keyboard, with both backends
(2026-12-27):

| | on | what was done |
|---|---|---|
| **1.3.3** (German) | 500, 1000 with `slow=512`, 2000, 3000 | drawers, the Shell, Preferences and its pointer, Calculator, Say; from the Extras in `--floppy-b`, AmigaBASIC and a program of its own typed in |
| **2.1** | 500+, 600, 3000 | drawers, menus, Clock, IconEdit, MEmacs, KeyShow, the Fountain with its fonts on another disk; ShowConfig names a 3000's processor, coprocessor, MMU, chips and memory |
| **2.1 on a hard disk** | 600 (IDE), 3000 (SCSI) | an empty file of 80 MB partitioned by HDSetup, both partitions formatted, the five disks installed by `Install 2.1`, and the machine started from that alone |
| **3.0**, its commands without its desktop | 1200, 3000, 4000, `4000/040` | SetPatch, CPU, AVAIL, INFO, ARexx, the double precision libraries; on the 68040 Commodore's `68040.library` 37.10, which SetPatch loads |

Of the 335 files that the installer left, 324 are a floppy's to the byte, on
the 600 and on the 3000. The others are ten icons, which it moves, and its log.

- **An empty hard disk** is a file of noughts: `truncate -s 80M a600.hdf`. Then
  HDSetup, of the Install disk, or HDToolBox. HDSetup formats with the machine
  started again in between.
- **Install 2.1** asks for each disk by its name, and for the first one last:
  Page Down goes round the list. It is 10 minutes of a 3000's time, 16 of a
  600's, and one or two of ours with `--warp`.
- The 1.3.3 disks have a German keyboard (`SetMap d`): `Y` and `Z` change
  places, `*` is Shift + `+`.
- An `.ADF` in a `.zip` has to be taken out of it.
- With no `68040.library` a `4000/040` starts its shell, and a program that
  wants a sine stops. 3.0's is on the Install disk, not on the
  Workbench's: `Copy Install3.0:Libs/68040.library LIBS:`.

A 68040 with that library was asked 601 results, sines to packed decimals, and
the 68882 of a 3000 the same: 532 are alike to the bit, 53 are within two units
of the last of 64 bits, and 16 are further, all sines, cosines and tangents of
large arguments, or near pi. Those are the bits that Motorola's sources of the
package give too ([the 68040](m68040.md#what-holds-it)): it has pi to 66 bits.

## What it has

- **Agnus**, a slot at a time: refresh, disk, sound, sprites, planes, Copper,
  blitter and processor share the chip memory by the manual's figure 6-9. A
  processor kept from it waits, and pays for it in its own periods; the
  Copper's waits and skips, a line's 227 slots and the 228 of every other NTSC
  one, interlace, BEAMCON0's PAL and LOLDIS.
- **The blitter**: the sixteen sets of channels slot by slot (table 6-2), the
  256 functions, both fills, lines, and the "nasty" bit.
- **Denise**, to a quarter of a pixel: up to six planes, dual playfields, hold
  and modify, extra half-brite, eight sprites and attached ones, priorities,
  collisions, scrolling; the ECS's superhires and its windows; Lisa's eight
  planes, 256 colours of 24 bits, HAM8, wide fetches and sprites.
- **Paula**: four voices as the manual's figure 5-8 has them, with modulation
  and the filter behind the light; the disk's DMA, word sync and all; the
  serial port, which is the runner's console; the interrupts.
- **Both 8520s**, each period of their timers, and the keyboard at the end of
  one's shift register with its handshake, its power-up codes, and what it does
  when nobody answers.
- **The drives** as cells: a track is made of the image's sectors as trackdisk
  writes it, passes under the head at its speed, and what a program writes is
  read back into the image. Any loader that reads those tracks works.
- **Memory**: chip, slow, a board that the system configures; Gary's overlay of
  the ROM; the mirrors that a program finds its size by.
- **Gayle** (600, 1200), **the large Gary and Ramsey** (3000, 4000) with their
  time-outs and bus errors, the **IDE** port behind each, and the 3000's **DMA
  controller and WD33C93A**, which the Kickstart's own driver works.
- **Clocks**: the MSM6242B and the RP5C01, with the date.

**Not there**:

- The 4000/030's processor is a 68EC030, which had no MMU, and this one has.
- The 4000/040's leaves sines and logarithms to `68040.library`, which is on
  the Workbench's disks: without it a program that asks for one stops
  ([the 68040](m68040.md#what-it-leaves-to-software)).
- A blitter or a disk that writes over the two words the 68000 has fetched
  already: it runs the new ones here.
- The caches of the 68020 and 68030, and with them the time they save.
- Cards: a PCMCIA one, or a Zorro board other than the memory. The slots read
  as empty.
- Disks that are not 11 sectors a track of trackdisk's: `.IPF`, "extended"
  `.ADF`, 1.76 MB. A sector written otherwise is counted as lost, and the
  report at the end says how many.
- The parallel port has nothing on it; no light pen.
- A second drive or a CD on either cable, disconnection on the SCSI bus.
- The RAM of a battery's clock lasts as long as the runner does.

## What the manuals leave open, and what is done here

| | here |
|---|---|
| when a Copper's wait is over | it is compared in the even slots that are free, and the one in which it is over is the cycle it takes to wake. A register is written in the slot of the instruction's second word |
| where a fetch of planes begins and ends | in the slot DDFSTRT says; the unit of 8 slots that begins at DDFSTOP or after it is the last |
| which slots the processor has | the even ones, until it has missed one: then the first that nobody has. The A500's logic looks at one line, DBR, and at nothing else (its Technical Reference); without it a Copper that never waits stops the processor for ever |
| how long a 68000's instruction takes | rounded up to 4 periods, for its memory cycles begin on even slots. In a ROM or on a board a real one is not held so |
| what a later processor pays for the chips | for a register, the bus's time: it is where the bus is when that has served it. For their memory, what its cache would cost, and the slots that the planes and the blitter take |
| a processor's periods in a slot | a whole number of them: 2, 4, and 7 for the 25 MHz machines, which so have 24.8 |
| when sprites are read | from the end of the vertical blanking, line 25, or 20 of an NTSC picture; and a line has none until BPL1DAT is written in it. But in the border, where Lisa can be told to show them ("enables sprites outside the display window"), a line without planes has them too: most of what is outside has none |
| a sprite whose size is changed in its middle | keeps the one it began with |
| a blit that fills | as long as one that does not |
| a voice's first word | from wherever its pointer was, and the one after is the sound's first: "the first data word must be thrown away" |
| Gayle | there is no document of Commodore's to be had. Where its registers are is what NetBSD's drivers know, and how they answer what the ROMs expect of them |
| what reads where nothing is | ones, but for a Gary told to fail |

## What holds it

- **Second models, written apart from the first**, each asked at random and to
  the slot: who has the bus (`test_amigaagnus.c`), the picture by half pixels
  (`test_amigadenise.c`), the voices (`test_amigaaudio.c`), the blitter as a
  tape of bits (`test_amigablit.c`), the 8520 tick by tick (`test_mos8520.c`).
- `test_amiga.c`: what a program sees, by the manual's chapters: the map, the
  registers, the CIAs, keyboard, ports, drives, picture. `test_amigaboard.c`:
  Gayle, Gary, IDE, SCSI and the clocks; `test_wd33c93.c`, that chip alone;
  `test_amigarun.c`: the run loop, interrupts in their own slot on both
  backends, and each model started after each other one, which has to be byte
  for byte as if it were the first. And the chips are brought up to now a slot
  at a time or three lines at once, under a list for the Copper of random
  writes, and have to be the same byte for byte; no interrupt may come before
  the moment for which the processor was told to stop.
- **`tests/guest/amiga/romtest.c`**, a ROM of our own on each model and both
  backends (ctest `amiga-rom-*`): the same lines, the same periods, the same
  disk left behind.
- **EmuTOS's desktop** (`amiga-emutos-*`): its picture, a menu by the mouse, a
  key, and a program run from the hard disk.
- **Every Kickstart that is there** (`amiga-kickstarts`,
  `boot-kickstart.py`): started from a floppy and from a hard disk, each writes
  a file with its Startup-Sequence and another by a command typed at its
  prompt, and both are read back out of the image; 1.3 is asked for its hand
  and disk. The ROMs are looked for in `-DM68K_KICKSTARTS=DIR`, `roms/Amiga/Kickstart`
  when it is not given, and without any the test is skipped.
- **The commands of each Workbench that is there** (`amiga-workbenches`,
  `workbench.py`), on every machine its version runs on: what CPU, VERSION,
  AVAIL, EVAL, LIST and INFO say, a program copied from one drive to the other,
  `68040.library` loaded by SetPatch. The same from both backends to the byte.
  The disks are looked for in `-DM68K_WORKBENCHES=DIR`, `roms/Amiga/Workbench`.
- **Each line of its thirteen files broken in turn** (`mutate-file.py`): 5,650
  mutants, of which 403 are left, 70 of the machine's 764, 69 of the picture's
  916, 41 of the disk's 557, 39 of the sound's 255, 38 of the SCSI board's 236,
  31 of Agnus's 456, 29 of the WD33C93A's 408, 23 of the registers' 420, 17 of
  the boards' 276, 14 of the 8520's 367, 14 of the keyboard's and ports' 386,
  12 of the blitter's 303 and 6 of the clocks' 306. They were read one by one.
  What is left is mostly a value that is cleared twice, an array one longer than
  it is, a bit that no address has, `>=` where the two are equal by either
  way, and a moment asked about sooner than something could happen. One is a
  question that is not asked: how the three cycles are counted, after which the
  blitter lets the processor in, when it left one of them free itself.
- **No Amiga was asked.** Where two readings of one manual are wrong alike,
  nothing here says so.

The sources: Commodore's "Amiga Hardware Reference Manual", third edition,
and "A500/A2000 Technical Reference Manual"; its data sheet of the 8520; its
specifications of Lisa and of the A3000+ (Haynie, 1991), for Gary, Ramsey and
the DMA controller; Western Digital's data sheet of the WD33C93A, OKI's of the
MSM6242B; NetBSD's headers of `arch/amiga` for Gayle.
