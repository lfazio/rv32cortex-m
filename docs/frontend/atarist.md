# The Atari ST

A frontend of its own, `atari-st`, on the [68000](m68k.md): the machine of
1985 with its chips, a blitter if it is asked for, and an STE's palette,
scrolling and wider video address. It boots EmuTOS and Atari's own TOS to
their desktops, runs programs from disks, and plays the games below. What
is missing is in [TODO.md](../TODO.md#m68k).

`-DM68K_ATARI_ST=ON`, the default on the host and off on a board. The
window and the sound want `-DEMU_SDL=ON` (SDL3).

## Running it

Atari's TOS is not free to pass on, so the ROM is EmuTOS 1.4, which
`scripts/fetch-emutos.sh` fetches into `build/emutos`. A TOS of 192 or
256 KB from a machine you own is given the same way: where it goes is read
from its reset vector. TOS 1.02 and 1.04 reach their desktops on an ST and
an STE, and 2.06 on an ST; with no disk in the drive they first wait
some forty seconds for one. An image that is not 196,608 or 262,144 bytes is
not a ROM's: some are a loader with a TOS to put in RAM.

**Games want the 192 KB ROM**, `emutos-192k-1.4/etos192us.img` (or `fr`,
`de`...), which says it is TOS 1.04. The 256 KB one says 2.06, and games
of the time take that for an STE whatever the machine is: *Ishar II* and
*III* compare the ROM's version with 1.06 and write to the STE's sound
registers, a bus error on an ST, and *International Karate +* says "BUM
COPY" and crashes.

```sh
scripts/fetch-emutos.sh
cmake -B build/play -DCMAKE_BUILD_TYPE=Release -DEMU_SDL=ON
cmake --build build/play --target emu-host

build/play/emu-host --frontend atari-st --ram 1048576 \
  --floppy games/ishar \
  build/emutos/emutos-192k-1.4/etos192us.img
```

| option | |
|---|---|
| `--ram N` | bytes; the largest size a machine was sold with that fits: 128, 256 or 512 KB, 1, 2, 2.5 or 4 MB |
| `--floppy FILE` | drive A's disk, a `.ST` or a `.STX`. Given again, a disk to change it for |
| `--floppy DIR` | every `.ST` and `.STX` in a directory, in the order of their names as a person counts ("Disk 2" before "Disk 10"); the first is in the drive. The list is printed as it starts |
| `--floppy-b FILE` | drive B's |
| `--floppy-ro` | no disk is written |
| `--machine LIST` | `model=st` or `ste`, `monitor=colour` or `mono`, `blitter` for an ST with one (an STE always has it), `joystick` |
| `--jit` | [the 68000's translator](m68k.md#the-translator): the same machine to the clock period, for half the host's work |
| `--warp` | as fast as it goes, without the window's keys or its sound |
| `--keys LIST`, `--fb-dump`, `--audio-dump FILE.wav` | for a run with nobody at it: what is typed and when, the last picture, the sound |

**A `.ST` is written as the machine writes it**: keep a copy, or use
`--floppy-ro`. **A `.STX` never is**, since it records how somebody's disk
was read: what a program saves on one lasts until the emulator stops.

In the window:

| | |
|---|---|
| Page Down, Page Up | the next disk of drive A's list, the one before |
| a click | gives the mouse to the machine; the middle button takes it back |
| Alt + Enter | full screen |
| the close button; Ctrl-C in the terminal | the end. A disk is written as the machine writes it, so nothing is lost but what the program had not saved |
| arrows, right Ctrl or right Alt | with `--machine joystick`, the stick in port 1 and its trigger; the arrows are keys without it |
| a gamepad | the same stick, with or without the option |

Keys are taken by where they are, as an ST has them, so the ROM's country
decides what they type.

## What it has

- **Time** is the processor's count of clock periods, rounded up to four
  an instruction for the memory shared with the display. The next event of
  any chip is a deadline the processor runs up to, interpreted or
  translated. STOP goes straight to it.
- **MMU and GLUE**: the two banks as they are configured, which is how a
  ROM finds how much there is; bus errors where nothing answers; the
  supervisor's first 2 KB; interrupts at levels 2, 4 and 6.
- **Video**: the three modes at 50, 60 and 71 Hz, drawn a line at a time
  with the palette as it is at the line's end. A program that opens the
  lower border has its extra lines counted and not shown.
- **MC68901**: [the frontend's](m68k.md#the-mc68901), its timer B counting
  lines.
- **Keyboard**: the protocol of its 6301, not the 6301: keys, the mouse in
  three modes, joysticks, clock. Code sent to run in it is swallowed.
- **YM2149**: three tones, noise and envelope, worked out up to the moment
  of each register write, so that a sampled sound comes out. On the host,
  48 kHz.
- **Floppies**: the DMA chip and the WD1772, on a disk that turns. A
  sector is read when it comes round, at its own speed. From a `.STX` that
  is where and how fast the original had it, with its bad CRCs and the bits
  that read differently each time, which is what a copy protection asks.
- **Blitter**: every operation and halftone, the skew with its extra and its
  missing read, smudge, and its turns at the bus: 64 accesses, then the
  processor for as long, or all of them at once with HOG. The clock moves
  by what the accesses take, so what falls due meanwhile comes in between.
  It reaches what the processor's supervisor does, the ROM and the chips'
  registers too. The cycles the bus takes to change hands are not counted.
  TOS 1.02 and later draw with it once "Blitter" is ticked in the desktop's
  Options menu; the report counts the words.
- **RS-232** is the console: what a program prints on `AUX:` appears there.

On an STE also: 4,096 colours, the video address's low byte, lines longer
than the screen, fine scrolling.

**Not there**: the STE's DMA sound and its extra joystick ports, `.MSA`
images, a colour changed inside a line, the left, right and upper borders,
and wait states inside an instruction.

## Games

| | |
|---|---|
| *Gods* (Renegade, 1991), two `.STX` | passes its disk protection, intro and music, the change of disk, level 1 |
| *Frontier: Elite II* (Gametek, 1993), one `.ST` | intro, a game started, the ship's screens, the station's services, taking off |

With the 192 KB ROM, and less far: *Ishar* (its credits, then disk B asked
for), *Ishar II* (credits), *Ishar III* (disk B asked for, once Escape has
skipped an intro whose picture is noise: [TODO](../TODO.md#m68k)), *The
Secret of Monkey Island* (its language's "press Enter"), *International
Karate +* (its menu and its demonstration), *Ikari Warriors* (its
demonstration) and *Indiana Jones and the Fate of Atlantis: The Action
Game* (its introduction). *Monkey Island*, *Karate* and *Indiana Jones* do not
start by themselves: open the disk from the desktop, then the `.PRG` or
`.TOS` on it.

**Gods** wants `--machine joystick`. The trigger goes past the intro and
starts a game; at "Please insert disk 2" press Page Down, then the
trigger. Left and right walk, up with a direction jumps, up and down climb
a ladder, down crouches, and the trigger while crouching opens the
inventory to take or leave a thing. The hero starts with no weapon: the
first is a knife on the ground past the ladder.

**Frontier** wants no option. Any key leaves the intro, 1 to 5 choose where
to start, F1 to F10 are the icons at the bottom of the screen, and the
mouse presses the buttons. To take off: F4, "Launch Request", then F7. A
key has to be held a fifth of a second or so while it draws. It saves on
its own disk, so give it a copy.

Two things games showed that no test had asked:

- Gods reads the STE's scroll register to learn which machine it is on.
  Every address of the shifter's block answers on an ST, whether or not
  there is a register at it; a bus error there stopped the game.
- It leaves the mouse on and reads the joystick's trigger as the mouse's
  right button, which is what the keyboard's processor makes of it: they
  are one wire, and it is the mouse's until a program turns the mouse off
  ([the protocol](https://docs.kernel.org/6.12/input/devices/atarikbd.html)).

## What holds it

- `tests/unit/test_atarist.c`: each chip through its registers, with
  times. Values come from the data sheets and the published timings.
- The blitter by the pixel: 6,000 random rectangles, each pixel after worked
  out from where it came from, with no register in the model; the flags of
  the extra and the missing read against the manual's table, and the time
  to the period. 24 mutants of it are all noticed. And by Atari's code: one
  session at the desktop of TOS 1.02 and of 1.04 (a window opened to the
  whole screen, icons, menus) ends in the same picture with it and without,
  90,664 and 133,644 words blitted, on both backends.
- `scripts/mutate-file.py` on the two largest chips. Of 245 mutants of the
  sound, 47 survive, 32 of them one unit in the table of levels; of 962 of
  the disk controller, 108, read as lines that change nothing or a time by
  less than a byte's. Three more were holes: the other side of a one-sided
  disk, the track after its last, and a byte past the end of memory.
- `tests/guest/atarist/`: a program in the AUTO folder of a disk made
  here, started by EmuTOS on an ST with each size of ROM and on an STE. It
  reads and writes files, formats a track, times the video against the
  timers and asks the keyboard; the file it leaves is then read from the
  disk image (ctest `atari-st-emutos-*`, skipped without the ROM).
- **No ST has been asked, nor another emulator.** The processor has been
  held to a model of its microcode ([m68k.md](m68k.md#what-holds-it)); the
  machine around it has not been held to anything.

The sources, none of them code: Motorola's and Yamaha's data sheets, the
WD1772's, Atari's keyboard protocol, and for `.STX`, whose author
published no description, J. Louis-Guerin's and P. Putnik's.
