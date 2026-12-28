# The Atari ST

A frontend of its own, `atari-st`, on the [68000](m68k.md): the machine of
1985 with its chips, drawn as the beam goes, a blitter if it is asked for,
and an STE's palette, scrolling, sampled sound and controller ports. It boots EmuTOS and Atari's own TOS to
their desktops, runs programs from disks, and plays the games below. What
is missing is in [TODO.md](../TODO.md#m68k).

`-DM68K_ATARI_ST=ON`, the default on the host and off on a board. The
window and the sound want `-DEMU_SDL=ON` (SDL3).

## Running it

Atari's TOS is not free to pass on, so the ROM is EmuTOS 1.4, which
`scripts/fetch-emutos.sh` fetches into `build/emutos`. A TOS of 192 or
256 KB from a machine you own is given the same way: where it goes is read
from its reset vector. TOS 1.02, 1.04 and 2.06 reach their desktops on an
ST, and 2.06 on an STE; with no disk in the drive they first wait some forty
seconds for one. **1.02 and 1.04 on an STE want `--ram 4194304`**: an STE's
memory answers their test of it as 4 MB whatever there is, and Atari sold
it with TOS 1.06 and later. With less their screen is where there is no
memory, and black; the report at the end then says what the RAM was "taken
for". An image that is not 196,608 or 262,144 bytes is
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
| `--floppy FILE` | drive A's disk, a `.ST`, a `.STX` or a `.MSA`. Given again, a disk to change it for |
| `--floppy DIR` | every one of those in a directory, in the order of their names as a person counts ("Disk 2" before "Disk 10"); the first is in the drive. The list is printed as it starts |
| `--floppy-b FILE` | drive B's |
| `--floppy-ro` | no disk is written |
| `--machine LIST` | `model=st` or `ste`, `monitor=colour` or `mono`, `blitter` for an ST with one (an STE always has it), `fpu`, or `fpu=68882`, [a coprocessor](m68881.md#on-an-atari-st) at `FFFA40`, `joystick`, `pad`, a controller in an STE's first port, and `borders`, a colour monitor's picture with what is round it, 416 pixels by 276 lines: for what draws there |
| `--jit` | [the 68000's translator](m68k.md#the-translator): the same machine to the clock period, for half the host's work |
| `--warp` | as fast as it goes, without the window's keys or its sound |
| `--keys LIST`, `--fb-dump`, `--audio-dump FILE.wav` | for a run with nobody at it: what is typed and when, the last picture, the sound. `FRAME:quit` ends the run at that frame, whose picture is then `--fb-dump`'s; a comma is typed by its name, `comma` |

**A `.ST` is written as the machine writes it**: keep a copy, or use
`--floppy-ro`. **A `.STX` and a `.MSA` never are**: one records how
somebody's disk was read, the other is packed. The first time a program
writes on one, the whole disk is copied to `NAME.changed` beside it, and
that file is written as a `.ST` is, and used in its place from the next run
on. Remove it to have the disk as it was. For a `.MSA` it is a `.ST` under
another name. If it cannot be made, the runner says so and what is written
lasts until it stops.

A `.MSA` that starts at a later track is the second half of a disk that was
cut in two to fit on others, and is refused; the first half is taken for a
disk of so many tracks.

In the window:

| | |
|---|---|
| Page Down, Page Up | the next disk of drive A's list, the one before |
| a click | gives the mouse to the machine; the middle button takes it back |
| Alt + Enter | full screen |
| the close button; Ctrl-C in the terminal | the end. A disk is written as the machine writes it, so nothing is lost but what the program had not saved |
| arrows, right Ctrl or right Alt | with `--machine joystick`, the stick in port 1 and its trigger; the arrows are keys without it |
| a gamepad | the same stick, with or without the option |
| the arrows, right Ctrl, right Alt; a gamepad | with `--machine model=ste,pad`, the controller's cross and its A and B; a gamepad has C, option and pause too. It has no keypad here |

Keys are taken by where they are, as an ST has them, so the ROM's country
decides what they type.

### High resolution

`--machine monitor=mono` is the monitor that shows it, on each of the three:

| machine | picture | seen with |
|---|---|---|
| `atari-st`, an STE too | 640 by 400, black and white | TOS 1.04, 2.06 |
| `atari-tt` | 1280 by 960, black and white | TOS 3.06, `--ram 8388608` |
| `atari-falcon` | 640 by 400, black and white | TOS 4.04, `--ram 4194304` |

A machine has one monitor or the other, as on the real one: most games are for
a colour one and say so, or show nothing, on this. In colour, a TT's desktop
goes to 640 by 480 in 16 colours ("Set Preferences", TT Medium) and
[a Falcon's](atarifalcon.md#its-video-mode) in 256. The window grows when a picture is larger than it
is; Alt and Enter fill the screen.

TOS 2.06 and 3.06 wait for a hard disk before their desktop, a minute or more:
the space bar ends that.

### The drive's light

A drive could be heard, and here cannot. In its place the lower right corner
of the window has a light for each floppy drive, A and then B, on an Atari and
on an Amiga alike:

| | |
|---|---|
| nothing | the motor is off |
| dark green | it turns, and nothing is asked of it |
| bright green | the head moves or the disk is read |
| red | the disk is written: its file changes. Wait for the end of it before leaving |

A light stays for five pictures at least, so that a step of a few milliseconds
is seen. It is the window's and not the machine's: `--fb-dump` does not have
it, and what a program can read back does not either. What a drive did in a
picture goes with the picture (`emu_fb_frame_t::drive`), so a platform with
LEDs could show it there. The hard disks have none.

## What it has

- **Time** is the processor's count of clock periods, rounded up to four
  an instruction for the memory shared with the display. The next event of
  any chip is a deadline the processor runs up to, interpreted or
  translated. STOP goes straight to it. An interrupt no chip has a vector
  for, as the picture's two, waits for the 6800's clock, a tenth of the
  processor's: 0 to 8 periods more, by the moment.
- **MMU and GLUE**: the two banks as they are configured, which is how a
  ROM finds how much there is; bus errors where nothing answers; the
  supervisor's first 2 KB; interrupts at levels 2, 4 and 6.
- **Video**: the three modes at 50, 60 and 71 Hz. GLUE looks at the rate at
  a few places in a line, and what it sees there starts the picture, ends
  it, ends the line or gives the next one a picture: a program that changes
  the rate over one of them opens that border, or makes a line of any of the
  published lengths, 0 to 230 bytes. A colour changes from the pixel the
  beam is at when the instruction's own bus cycle writes it, whether that is
  the second word of a `movem` or the blitter's. The borders are drawn if
  `borders` is asked for; without it they are there, and not shown. That
  the beam is followed costs the host 0.3% more while *Gods* is played and
  3.3% while it loads.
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
  registers too. The bus takes four periods to change hands when it starts;
  what it takes between two turns is not counted.
  TOS 1.02 and later draw with it once "Blitter" is ticked in the desktop's
  Options menu; the report counts the words.
- **RS-232** is the console: what a program prints on `AUX:` appears there.

On an STE also:

- 4,096 colours, the video address's low byte, lines longer than the
  screen, fine scrolling.
- **DMA sound**: 8 bits at 6,258 to 50,066 Hz, stereo or mono, fetched a
  word at a time into a FIFO of four. A frame ends when its last word is
  fetched, four words before it is heard; timer A counts that and the
  MFP's input 7 shows it, to the period. A program may write over what has
  been played. How loud it is against the YM2149 is a guess: no document
  read here gives it.
- **The LMC1992 behind it**, told over the Microwire: 80 dB of volume, 40 of
  balance, 12 up and down of bass and treble, all at 2 dB a step, and the
  YM2149 mixed in or not. RESET does not reach it. It starts as a ROM leaves
  it, not at the silence of its own power-up.
- **The controller ports** at `FF9200`: one pad, in the first, without its
  keypad; the paddles' and the light pen's registers read as nothing.

**Not there**:

- Wait states inside an instruction: it is rounded up as a whole, and its
  bus cycles are where that leaves them.
- A shifter thrown off its count. After a line that is no multiple of eight
  bytes long, or a change of resolution inside the picture, a real one shows
  the planes shifted until a program puts it right; here each line starts
  afresh. A program that takes the trouble gets the same picture on both.
- A store to a line's own words between the beam and the picture's end is
  seen until something writes a colour: the words are taken then, or at
  the end.
- An STE that scrolls starts its fetches sixteen pixels early.

## Games

| | |
|---|---|
| *Gods* (Renegade, 1991), two `.STX` | passes its disk protection, intro and music, the change of disk, level 1 |
| *Frontier: Elite II* (Gametek, 1993), one `.ST` | intro, a game started, the ship's screens, the station's services, taking off |

With the 192 KB ROM, and less far: *Ishar* (its credits, then disk B asked
for), *Ishar II* (credits), *Ishar III* (disk B asked for, once Escape has
skipped an intro whose picture is noise; the copy tried says itself, in its
first screen, that it is three quarters of the game), *The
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

On a [Falcon](atarifalcon.md#programs-tried) or a [TT](ataritt.md) it is
`--machine joystick,mmu=off`.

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
- The DMA sound by the sample: 400 random frames at every rate, in stereo and
  mono, with the counter, the control bit and input 7 looked at on the way
  and every sample heard compared with the byte it came from; the LMC1992 by
  its data sheet, each step of each volume, and the tone controls within a
  decibel at its 100 Hz and 10 kHz. Of 55 mutants of these, the ports and
  the memory, two are not noticed, and change nothing. And by Atari's code:
  TOS 2.06 finds an STE's memory, at five sizes, sets the LMC1992 up and
  waits for the Microwire as it does on one. No game that plays a sampled
  sound has been run here.
- **Colours and borders by the pixel, against what runs on the machines.**
  [Zerkman's MPP viewer](https://codeberg.org/zerkman/mpp) shows pictures of
  48 to 56 colours a line by four routines that count cycles, one by the
  blitter and one with all four borders open, and its converter says which
  pixel each of their writes is for. `tests/m68k-check/mpp.py` runs all four
  on a picture of noise, on an ST and an STE and on both backends: of
  1,227,264 pixels, none differs from the converter's (ctest
  `atari-st-colours-in-line`, skipped until `scripts/fetch-mpp.sh` has
  fetched it). That holds the interrupts, each instruction's time, the
  blitter's, the fetches and the shifter together, and is the nearest thing
  to a real ST that has been asked here.
- GLUE by the cycle: a model of a dozen lines, one cycle a step, written from
  Alien's pseudo-code, beside the machine through 120 runs of three frames
  with the rate written at random; the ten line lengths of the same articles;
  and what the machine says will happen next, asked 8,000 times after a few
  such writes, against what does. Of 71 mutants of the picture, the
  blitter's bus and the 6800's clock, five are not noticed: three change
  nothing, one only looks sooner, and one needs a frame's first line to go
  by with nobody asking what its second is.
- `scripts/mutate-file.py` on the two largest chips. Of 245 mutants of the
  sound, 47 survive, 32 of them one unit in the table of levels; of 962 of
  the disk controller, 108, read as lines that change nothing or a time by
  less than a byte's. Three more were holes: the other side of a one-sided
  disk, the track after its last, and a byte past the end of memory.
- `tests/guest/atarist/`: a program in the AUTO folder of a disk made
  here, started by EmuTOS on an ST with each size of ROM and on an STE. It
  reads and writes files, formats a track, times the video against the
  timers and asks the keyboard, and on an STE plays a sound of 50 ms twenty
  times against the system's clock; the file it leaves is then read from the
  disk image (ctest `atari-st-emutos-*`, skipped without the ROM).
- **No ST has been asked, nor another emulator.** The processor has been
  held to a model of its microcode ([m68k.md](m68k.md#what-holds-it)), and
  the picture to a program timed on the machines; the other chips have not
  been held to anything.

The sources: Motorola's and Yamaha's data sheets, the WD1772's, Atari's
keyboard protocol, for the borders Alien's "Overscan Techniques"
([where the places are](https://alive.atari.org/alive9/ovrscn1.php), and
[what the shifter makes of them](https://alive.atari.org/alive11/oscan2a.php)),
for `.STX`, whose author published no
description, J. Louis-Guerin's and P. Putnik's, and for `.MSA`, whose author
published none either, Damien Burke's of 1997.
