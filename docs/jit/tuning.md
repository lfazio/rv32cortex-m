# JIT tuning

Each knob below, what it is worth, and — as important — **which workload
can see it**. Several of these were tuned on CoreMark, which is blind to
two of them.

Regenerate the host figures with `scripts/report-figures.sh`, which
prints the CMake cache variables that produced them. Board figures need a
flash cycle, and the ones in this file were taken on a Nucleo-F746ZG
(216 MHz, `RelWithDebInfo`) with **two clocks that agree**: the
firmware's cycle count and a wall clock on the host end of the UART.

That second clock is not decoration. Until `emu_cycles.h` the firmware's
figure was a 32-bit counter less an epoch, which is a whole wrap short —
19.9 seconds — for any run longer than that, and still a plausible
number. A board figure in this repository that predates it and came from
a long run is wrong by an amount nobody recorded.

**And a figure belongs to one binary.** Where the emulator's own hot
loop lands in flash is worth up to 10% on this part, so two builds of
the same configuration differ: the PowerPC CoreMark cell quoted below as
335.1 measured 310.0 on the tree as finally committed, with identical
translation counts. Compare rows taken from one build, or differences
well clear of that.

---

## `EMU_JIT_CODE_BYTES` — the dominant term

**Below the working set the JIT is slower than the interpreter**, for
every guest large enough to matter. Host cycles per guest instruction on
the F746 at ce02bd0, and how many translations the run needed:

| | RV32 CoreMark | RV32 `bench` | PowerPC CoreMark | PowerPC crypto | guest RAM |
|---|---|---|---|---|---|
| interpreter | **102.27** | **91.87** | **212.29** | **282.49** | 304 KiB |
| 32 KB (the F746 default until 96 KB) | 107.00 (41,989) | 15.01 (62) | 263.95 (35,487) | 336.76 (10,559) | 225 KiB |
| 48 KB | 49.49 (17,103) | | | | 209 KiB |
| 64 KB (RV32's default) | **14.55** (333) | | 148.35 (18,688) | 29.57 (362) | 193 KiB |
| 96 KB (PowerPC's, ARMv7-M's and the 68000's default) | 14.59 (297) | **14.50** (61) | **53.63** (5,077) | **29.14** (347) | 161 KiB |

RV32 CoreMark is 120 iterations, 30,027,635 instructions; PowerPC's is
40 iterations, 12,170,464. Guest RAM is RV32's; PowerPC's is eleven KiB
less. The same table with how each run was checked is in
[../performance.md](../performance.md#on-the-board-at-ce02bd0). It is
the second version of this table: the first, before the short
encodings and the folded window guard, had RV32 CoreMark at 140.0
(63,733 translations) at 32 KB and 31.1 (7,152) at 96 KB, and PowerPC
crypto at 716.5 at 32 KB.

**What the B extension was worth here**, the same configuration before
and after, `crcfinal 0xd340` both times: 32 KB 172.3 → 140.0, 96 KB
47.6 → 31.1, and instructions handed back to the interpreter 1,366,260
→ 1. The 96 KB row needs *more* translations than it did (588 → 7,152)
and is still a third faster: a block that used to end at an `sh1add`
now runs on through it, so there is more code to hold and far fewer
dispatches to pay for it -- block entries 2,212,003 → 1,025,577.

Read the translation counts before the cycles. A guest with a few
hundred blocks that needs 41,989 translations is not being translated,
it is being *re*-translated: the cache is a queue. RV32 CoreMark fits
from 64 KB and is then 7.0× the interpreter; PowerPC crypto fits from
64 KB and is 9.7× ahead at 96 KB; PowerPC CoreMark does not fit here,
and is 4.0× ahead at 96 KB with 97,524 of 98,304 bytes in use.

So the knob is not a dial, it is a threshold per guest, and below the
threshold the JIT costs more than it saves. This is the statement this
file once made about a 12 KB cache, when the default was moved to 32 KB.
The threshold moved up when the IR backends replaced the hand-written
translator, because they emitted more per guest instruction, and the
F746's default followed it to 96 KB. Since then it has come back down
from the other side. The Thumb-2 emitters' short encodings, the folded
window guard and the merged `RETIRE` took a guest instruction from 60.8
bytes to 33.9 ([../backend/thumb2.md](../backend/thumb2.md#where-the-bytes-go)),
and that is what brought RV32 CoreMark inside 64 KB.

Guest RAM pays one for one. An RV32 JIT build at 32 KB is 79 KiB down
on an interpreter one: the buffer, plus about 47 KiB of block table and
IR storage that it pays at any size. At the 96 KB default it is 143 KiB
down, 161 KiB against 304. On a microcontroller those bytes are the
guest's, which is the whole tension -- there is no right answer, only a
stated one. **The stated one, on the F746, depends on the frontend,
with the dispatch path in ITCM.** RV32 takes 64 KB. It took 96 KB from
when that took RV32 CoreMark x120 from 152.85 host cycles an instruction
to 29.85, and came down once the emitted code had shrunk enough for
64 KB to serve RV32 CoreMark as well (14.55 against 14.59), giving the
guest 32 KiB back. PowerPC and ARMv7-M take 96 KB, because neither
CoreMark fits 64: they run at 148.35 and 106.41 there, against 53.63
and 34.7 at 96; and so does the 68000, 92.02 at 64 and 16.92 at 96
([../frontend/m68k.md](../frontend/m68k.md#the-translator)). G4MH takes 64, which is all its RAM leaves, and decides
when it is compiled in beside the others. The N6 takes 128 KB and the
F446 32 KB; `CMakeLists.txt` has the measurements behind each.

**Check `CMakeCache.txt` before quoting any of these.** Every performance
figure in this repo was once measured with a 48 KB cache inherited from
an old build directory while the declared default was 12 KB; `rm -rf
build/` moved them by 68% with no code change.

## Layout on the F746 — what the 140-to-153 swing was

RV32 CoreMark at 32 KB measured 140.0 host cycles an instruction before
FreeRTOS and 152.8 after, with identical translations, and the
difference was put down to the linker moving the hot path. Three
instruments say what it was, all CoreMark x120 under the JIT, one
flash each -- the counter repeats to 0.05% on one binary:

| what moves | how | result |
|---|---|---|
| all of `.text`, by 0-1,536 bytes | `-DEMU_LAYOUT_PAD=N` | 152.67-152.85: **nothing** |
| guest RAM, by 104 or 512 bytes | `-DEMU_LAYOUT_PAD_RAM=N` | 152.84 both: nothing |
| everything in `.bss` after `.dtcm` -- the code buffer, its tables, guest RAM | `-DEMU_LAYOUT_PAD_BSS=N` | added later, for PowerPC crypto at 96 KB: 25.67 to **28.74** over 0-8,192 bytes, byte-identical translations ([frontend/ppc.md](../frontend/ppc.md#on-the-f746)) |
| the order of functions | `-falign-functions` 32 / 64 | pre-FreeRTOS 140.01 → **147.90 / 149.30**; HEAD 152.85 → 148.53 / 150.54 |

So the old 140.0 was a lucky *relative* order of functions, which LTO
redraws whenever code is added -- not a baseline FreeRTOS cost 9%
against. The kernel's own cost is the 0.5% measured by bypassing it.

**And why order matters at all: at 32 KB the hot path is the
translator.** A tick-driven PC profile (`-DEMU_PC_PROFILE=8192`, F746
only) over the first 8 s of that run:

| | share of samples |
|---|---|
| `emu_ir_optimise` | 23.5% |
| `memset` | 15.9% |
| `lower_one` (Thumb-2) | 11.8% |
| `rv_translate` | 10.5% |
| translated blocks | **7.6%** |
| `rv_run`, the interpreter | 3.6% |

63,733 translations for a few hundred blocks: CoreMark's working set
does not fit, the cache is a queue, and the code being run is tens of
kilobytes of translator spread across flash behind a 4 KiB I-cache --
exactly the code whose speed depends on what sits next to it. At
96 KB, where translation is rare, the same three `-falign-functions`
layouts give 32.56 / 32.12 / 31.89: a 2% spread instead of 9%.

Placement in the TCMs is worth something and is stable, but it is small
beside the buffer size:

| at 32 KB | flash, SRAM buffer | hot path in ITCM | buffer in DTCM | both |
|---|---|---|---|---|
| cycles / instruction | 152.85 | 150.39 (150.33-150.42 over five pads) | 150.11 | 148.15 |

## `EMU_JIT_HOT_THRESHOLD` — translating only hot code

`-DEMU_JIT_HOT_THRESHOLD=N`, or `--jit-hot N` on the host runner: once
the code buffer has had to compact, a pc that misses the block cache is
interpreted **to its first jump** until it has missed N times in the
current epoch, and only then translated. The counts share the
declined-pc table, reset on every flush, and are reported as `cold`
beside `interp`. **The default is 8**, armed at the first compaction;
1 translates on the first miss.

Three things made it worth having, each measured on the F746
(2026-11-14):

**Interpreted to the jump, not one instruction at a time.** One at a
time, every pc on the way came back to the dispatcher and was counted,
so the middle of a block could cross the threshold first and be
translated as a block of its own; and since the stop before a known
entry, the real head's block then stopped at that middle. Host
CoreMark's translations rose with the threshold instead of falling --
279 at 1, 1,060 at 2, 1,024 at 4 -- and RV32 Whetstone at 16 KB took
15.18 s at 4 against 7.43 at 1. To the jump, only a jump's target
comes back, a block's head: 279, 206, 185 and 167 translations at 1, 2,
4 and 8.

**The stretch in one call** (`interp_to_jump`, `g_neg_run`). Finding
the jump meant calling the interpreter one instruction at a time, and
each call pays its entry: on the host, with the board's tables, 103
host instructions an interpreted instruction against the interpreter's
66, on the 70% of Whetstone at 16 KB that cold and given-up code is. Each
entry of the declined-pc table now remembers how many instructions its
pc ran before the jump, and the next visit runs them in one call and
steps only the jump: 74 host instructions an instruction, 14-19% fewer
in all (callgrind, both thresholds, 16 and 32 KB). A hint, never
trusted: a branch that goes the other way runs past it, and the run
still ends at a jump. The thrash path takes it too.

**Only once the buffer has compacted.** Where the working set fits the
threshold is a warm-up and nothing else -- RV32 Whetstone at 64 KB was
14% slower at 4, 239,149 more instructions interpreted warming up, 90
links against 123 -- and such a buffer never compacts. So the first
compaction arms it, on that core, and setting the threshold starts the
wait again.

On the F746, wall clock in seconds; the interpreter runs Whetstone in
6.23:

| | before (1) | armed, 4 / 8 | hint, 1 | hint + armed, 4 | hint + armed, 8 |
|---|---|---|---|---|---|
| RV32 Whetstone, 16 KB | 7.56 | 6.98 (8) | 6.41 | 6.18 | **5.99** |
| RV32 Whetstone, 8 KB | 12.69 | 10.59 (8) | 10.95 | 8.90 | **8.67** |
| RV32 CoreMark x120, 32 KB | 6.58 | 3.12 (4) | 5.26 | 3.78 | **2.62** |

CoreMark at 32 KB moved the same at a second layout (3.13 and 3.78 at
`EMU_LAYOUT_PAD=64`): the counters decide it, 1,529 translations at 8
against 10,560 before. Where the buffer fits, nothing moves: RV32
Whetstone and CoreMark at 64 KB 1.31 and 1.81 s, as before; RV32
Dhrystone never compacts. ARMv7-M, PowerPC and G4MH CoreMark at their
defaults compact once or twice, so the threshold arms and costs a
warm-up: 16.50 to 16.61, 19.91 to 19.96, 21.94 to 22.01 host cycles an
instruction -- within what the layout alone moved, since arming only at
the fourth compaction left ARMv7-M's counters identical to the old
tree's and read 16.76. Arming at the fourth was slower where it counts
(CoreMark at 32 KB 2.93 s, Whetstone 6.10 and 8.83).

Before any of this, one instruction at a time, nothing gained:

| | 1 | 2 | 4 | 8 | 16 | 32 |
|---|---|---|---|---|---|---|
| F746 CoreMark, 32 KB, cycles / instruction | **152.70** | 156.19 | 154.83 | 156.37 | 159.64 | 160.08 |
| ...translations | 63,733 | 64,818 | 64,448 | 64,696 | 65,724 | 64,860 |
| F746 CoreMark, 96 KB | **32.52** | | 39.44 | | 32.38 | |
| ...translations | 7,152 | | 10,241 | | 7,051 | |
| host, Linux kernel init (s, two runs) | 4.38 / 4.66 | **4.35 / 4.36** | 5.21 / 5.05 | | 7.80 / 8.26 | |

## `EMU_JIT_THRASH_EVICTIONS` — giving up on what does not fit

**A hot set larger than the buffer is not a retention problem.** Each
block of a cycle is evicted before its turn comes round, whatever
compaction keeps, so every turn is a translation. Whetstone has such a
cycle -- 68 blocks, 1,199 guest instructions, 57.6 KB of x86-64 -- and
before this it did not finish in 120 s on the F746 at 32 KB, nor on the
F446, where 64 KB runs it in 1.65 s. On the host with the board's tables
(the recipe below) it ran at 1.9 MIPS against the interpreter's 39:
516,732 translations, each block about 6,400 times. Neither keeping the
youngest blocks in compaction's unused budget nor the hot threshold
(which deliberately does not apply to an evicted block) changed that.

So the framework counts how often compaction evicts each (pc, context)
-- in the declined-pc table, which survives eviction -- and after
`EMU_JIT_THRASH_EVICTIONS` (4) gives the pc up: the dispatcher
interprets it, as it does a pc the translator refused. Two details are
what made it pay rather than merely stop the bleeding:

- **A given-up pc is interpreted to its first jump**, not by the
  fallback's batch of 1 to 64 instructions. A batch stops mid-block, the
  dispatcher translates a new block from there, and that fresh code
  crowds the buffer in its turn: 1,412 marks for a cycle of 68 blocks,
  and no faster than the interpreter.
- **At most `EMU_JIT_THRASH_MARKS` (4) pcs are given up per
  compaction.** A cycle's blocks are evicted at the same rate and reach
  the limit together; given up all at once, the whole cycle went to the
  interpreter (33.4 MIPS). Four at a time stops once what is left fits,
  because then it stops being evicted (42.3 MIPS).

The marks are forgotten -- the table's epoch moved, as a flush moves it
-- after `EMU_JIT_THRASH_RETRY` (65,536) interpreted dispatches of them,
so code that stopped thrashing is translated again; a run that never
thrashes never gets there. `--jit-thrash N` sets the limit on the host,
0 turning it off. The stats line reports it as `thrash N (cached N,
retries N)`.

**The retry was measured and kept** (2026-11-14, hint and threshold 8,
see above). Forgetting every mark -- the heat counts and the declines
with them -- looked like the cost at small buffers; never forgetting
(`EMU_JIT_THRASH_RETRY` at 1M, no retry in these runs) translated a
quarter as much and was slower where it mattered: Whetstone at 16 KB
5.99 s to 7.17, CoreMark x120 at 32 KB 2.62 to 2.86, and only Whetstone
at 8 KB faster, 8.67 to 8.07. On the host the same: with retries,
Whetstone at the board's 32 KB translated 4,747 blocks and interpreted
4.39M instructions; without, 1,664 and 5.81M. The cost had been the
interpreting itself, one call an instruction, which the hint above
removed.

On the F746, against e41b775:

| | before | after |
|---|---|---|
| Whetstone, 32 KB | did not finish in 120 s | **4.06 s** (83.68 cycles / instruction) |
| Whetstone, 16 KB / 8 KB | did not finish | 8.30 s / 17.87 s |
| Whetstone, the F446's default | did not finish | 6.83 s |
| Whetstone, interpreted | 6.29 s (129.27) | |
| CoreMark x650, 32 KB | 78.4 s, 105.82 | **44.4 s, 59.84**, valid, `crcfinal 0x25e3` |
| ARMv7-M CoreMark, its default 96 KB | 33.57, 1,901 translations | **29.99**, 1,372 |
| Whetstone 64 KB / RV32 CoreMark / Dhrystone, defaults | 34.08 / 56.04 / 16.27 | 33.63 / 56.21 / 16.45 |

The last row has no compaction and no mark in it, and Dhrystone's
+0.8% followed the layout: with the code buffer moved by 12, 1,024 and
4,096 bytes the differences were +0.5%, +0.1% and +0.2%, where the move
alone shifted the old build 2.3%. Inlined into the dispatcher, which
runs from ITCM, the fallback and the eviction count had grown it by 304
bytes; both are out of line now. Below 32 KB the JIT is still slower
than the interpreter -- 1.3 times at 16 KB, 2.8 at 8 -- where it was more
than 19 times slower. **Below 32 KB is where it stays**: at 8 KB, 8.67 s
against 6.23 with the hint and the threshold above, 8.6M of its 10.7M
instructions interpreted. No board's default is under 32 KB, and the one
that would need less, the F446 with G4MH, is built without the JIT.

With the stop before a known entry in RV32's translator too
([backend/thumb2.md](../backend/thumb2.md#what-a-block-shares-with-the-blocks-already-there))
and the dispatcher's linking fixed beside it: Whetstone at 32 KB
2.08 s, 2.9 times ahead of the interpreter's 6.02 s, at 16 KB 7.93 s
and at 8 KB 13.24 s; CoreMark x650 at 32 KB 33.70 s, valid,
`crcfinal 0x25e3` (b5277c7, before both: 3.80, 8.11, 16.92 and
41.48 s).

### A long run at 32 KB: two equilibria

CoreMark x650 at 32 KB, the board's long check, ran in 12.2 s by
2026-11-19 -- short of the cycle counter's wrap -- so the check became
x2000, and x2000 ran at 24.16 host cycles an instruction against x650's
16.40. The same on 330775a (23.87), with the same translations to the
block. The x2000 run cut off at six lengths (`-DEMU_MAX_INSN`), F746:

| instructions | cycles / instruction | compactions | interpreted |
|---|---|---|---|
| 0-50M | 15.5 | 25 | 1.3M |
| 50-100M | 17.6 | 28 | 1.8M |
| 100-163M | 16.1 | 32 | 1.9M |
| 163-250M | **27.6** | 102 | 5.1M |
| 250-350M | **28.4** | 120 | 5.6M |
| 350-450M | **31.4** | 163 | 7.2M |
| 450-500M | 20.6 | 46 | 1.9M |

Every iteration retires the same 250,1xx instructions. Nothing grows:
the run switches between two equilibria of the marks, each a set some
retry left behind, and the worse one compacts three to five times as
often. The host shows the same at 64 KB with the host's tables -- quiet
stretches of 25M instructions without a compaction, then 26 to 45 --
and not with the board's tables at 32 KB, where x120 and x2000 cost the
same per instruction.

Three alternatives, on the host (`wip/jit-thrash-retry-variants`), best
of three:

| | default | retry backs off | a quarter forgotten | never forgotten |
|---|---|---|---|---|
| board tables, 32 KB: Whetstone | 0.176 s | 0.172 | 0.182 | 0.185 |
| CoreMark x120 | 0.308 | 0.374 | 0.494 | 0.456 |
| CoreMark x2000 | 4.99 | 8.06 | 10.41 | 8.94 |
| host tables, 64 KB: CoreMark x2000 | 1.51 | 2.68 | 5.46 | 1.21 |

Where the buffer is barely too small the marks converge and a retry
only storms; where it is far too small the marks pile up past what is
needed -- never forgetting interpreted 80% of x2000 -- and the retry is
what undoes it. Each alternative won one and lost the other, so the
policy stays as measured on 2026-11-14.

**A retry that keeps the better set** (2026-11-21,
`wip/jit-thrash-retry-keep`, its `JIT_RETRY_KEEP` switch): a hill climb.
Each retry saves the marks it forgets; if the period after it is worse
by an eighth, the saved marks go back and the next trial waits twice
as long. Judged first by translations per instruction, then by host
cycles per instruction (the TSC; CYCCNT on the board), best of three:

| | default | by translations | by time |
|---|---|---|---|
| board tables, 32 KB: Whetstone | 0.179 s | 0.177 | 0.175 |
| CoreMark x120 | 0.314 | 0.365 | 0.339 |
| CoreMark x2000 | 5.20 | 7.09 | 5.44 |
| host tables, 64 KB: CoreMark x2000 | 1.48 | 1.36 | 1.78 |

Judged by translations it is never-forgotten again, by another road:
interpreting is the one way to translate less, so the yardstick favours
every mark, and x2000 at 32 KB interpreted 270M of its 500M instructions
against the default's 129M. Judged by time it lost both: a trial is the
period straight after a forget, which pays to retranslate what the
marks had held, so it reads worse in either equilibrium; 41 of 245
trials were undone at 32 KB. A period long enough to get past that
would be one long enough to sit in the bad equilibrium. The policy
stays.

**On the board, the hill climb by time wins where the host said it lost
-- and loses elsewhere** (2026-11-22, `wip/jit-thrash-retry-settled`,
whose cache variable `JIT_RETRY_EXP` picks the variant: 1 by time, 2 by
each period's second half, past the forget's retranslation). F746, 32 KB:

| | default | keep, by time | keep, second halves |
|---|---|---|---|
| RV32 CoreMark x2000, pad 0 | 24.39 (55.76 s) | **18.82** (43.00 s) | 19.06 (43.57 s) |
| RV32 CoreMark x2000, pad 64 | 24.40 (55.77 s) | **18.82** (43.01 s) | |
| PowerPC CoreMark x400 | **88.24** (48.98 s) | 97.30 (54.00 s) | |
| ARMv7-M CoreMark x400 | **(58.41 s)** | (59.59 s) | |
| RV32 CoreMark x120, Whetstone | 15.73, 41.31 | 15.79, 41.64 | 15.77, 41.46 |

RV32 x2000 is 23% faster, by both clocks, with 20,624 translations
against 56,330; PowerPC 10% slower and ARMv7-M 2% by the wall clock (its
cycle ratio read 1.49, which is the instrument, not a figure). x120 and
Whetstone retry once or never, G4MH's CoreMark fits 32 KB, and at the
64 KB default nothing retries. Judging by second halves changes nothing
measurable. And the host cannot stand for the board here: with the
board's tables at 40, 48 and 56 KB, x2000 costs 10%, 4% and 3% more an
instruction than x120, evenly through the run in 50M-instruction cuts
-- never the board's switch between two rates.

**What moved x2000 from 24.16 to 26.45 is the inline dot kernels**
(2026-11-21). The same firmware, 4a8af26, with every kernel a call to
the C routine as before d00c3e0, F746, CoreMark x2000 at 32 KB:

| | host cycles / instruction | wall | translations | compactions |
|---|---|---|---|---|
| kernels inline, pad 0 / 64 | 26.45 / 26.45 | 60.4 s | 67,923 | 632 |
| kernels as calls, pad 0 / 64 | 21.97 / 21.95 | 50.2 s | 47,074 | 422 |

17% here, where inlining them gained 0.8-0.9% at the 64 KB default.

It is their bytes, not an equilibrium the run tips into: the phase
tables (the same cuts as above) show the inline build compacting twice
as often from the first 50M instructions -- 52 against 28, 59 against
29 -- and a JIT dump puts about 300 bytes on each block that holds a
kernel, 1,810 bytes in all. At 32 KB, RV32 CoreMark, host cycles an
instruction:

| | kernels inline | as calls | none, the scalar body | with the rule below |
|---|---|---|---|---|
| x120 | 20.59 | 17.41 | 15.68 | **15.75** |
| x2000 | 26.30 | 22.05 | 24.19 | **24.46** |
| x120 at 64 KB | **8.92** | | 9.07 | 8.91 (inline) |

**So a dot product is emitted inline only where the buffer has 64 KB**
(`emu_ir_kernel_inline_min`, read against `emu_jit_code_bytes`); below,
Thumb-2 declines the kernel and the loop keeps its scalar body. The
corpus replay sets the threshold to 0, so it still tests the emitted
loop in its own 32 KB.

**It holds on the F446**, whose default buffer is 32 KB (2026-11-28),
with the loop cap's check under the same 64 KB rule
(`emu_jit_cap_min`): RV32 CoreMark, host cycles an instruction,

| F446, 32 KB | the rules | both off | |
|---|---|---|---|
| x120 | **40.52** (3,540 translations) | 44.65 (3,697) | +10.2% |
| x2000 | **45.21** (61,168) | 59.40 (97,320) | +31.4% |

### The hooks a block calls

Every block ends in the frontend's `count` hook (retired instructions,
cycle counters, a timer), called by `emu_jit_run` through the backend's
wrapper. On the F746 each wrapper was a 4-byte tail branch in flash into
the hook, also in flash: two hops a block, from ITCM, whose cost moved
with whatever else the firmware held -- G4MH's FXU, which CoreMark never
runs, made G4MH's row 2.7% slower by it. Both are in ITCM now
(`EMU_HOT_TEXT`, so they also stay out of line: inlining a placed
function silently undoes the placement). CoreMark under the JIT, host
cycles an instruction at three layouts each (`EMU_LAYOUT_PAD` 0 and
256, `EMU_LAYOUT_PAD_BSS` 2048), against d97bc59:

| | before | after | |
|---|---|---|---|
| RV32 (50 iterations) | 15.45-15.48 | 15.15-15.17 | -2.0% |
| PowerPC | 36.81-36.90 | 35.57-35.62 | -3.4% |
| ARMv7-M | 29.83-30.03 | 29.40-29.65 | -1.4% |
| G4MH | 50.48-50.83 | 47.36-47.67 | -6.3% |

G4MH's includes `take_irq`, which it alone called every block to test
its own flag; it binds the flag as the framework's `irq_pending` now,
as the other three did. Identical translations everywhere; G4MH's run
retires 25 more instructions, because its CoreMark times itself by the
LTSC, which follows the host's clock, and prints "Iterations/Sec : 10"
where the old firmware printed 8 -- the same CRC, a different number.

On the host at its own sizes nothing thrashes: callgrind reads every
JIT row 0.02-0.71% lower against e41b775, with identical output, and a
Linux boot makes no compaction and no mark. The board's case is
reproduced on the host by building with the board's tables:

```sh
cmake -S . -B build/whet-32 -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  "-DCMAKE_C_FLAGS=-DEMU_JIT_MAX_BLOCKS=256u -DEMU_JIT_HASH_SIZE=256u \
   -DEMU_JIT_BLOCK_RESERVE=512u -DEMU_HOST_JIT_CODE_BYTES=32768u"
build/whet-32/emu-host --jit --jit-thrash 0 build/figures/guest/whetstone.bin
```

`test_thrash_gives_up_on_evicted_pcs` holds the three parts: removing
the marking fails 4 checks, the per-compaction cap 1, the retry 1.

## Block length — per frontend, and shorter where the cache is small

Interrupts are delivered between blocks, so a cap on guest instructions
per block is a latency bound as well as a size one. Every frontend caps
at 64. PowerPC caps at **16 on a microcontroller**, because while the
cache is thrashing a long block is the expensive one to lose: it is more
work to translate, and it is the one that overruns the buffer's reserve
and is translated twice.

| PowerPC, F746 | cap 64 | cap 32 | cap 16 | cap 8 |
|---|---|---|---|---|
| 32 KB, crypto | 1,567.1 | 721.7 | 716.5 | |
| 32 KB, CoreMark | 393.4 | 388.3 | 335.1 | 341.2 |
| 96 KB, crypto | 33.2 | | 35.4 | |
| 96 KB, CoreMark | 167.9 | | 125.8 | |

Sixteen wins everywhere the cache is thrashing and costs 6.6% in the one
cell where the working set fits, because a shorter block is one more
trip through the dispatcher. RV32's blocks average four instructions, so
a cap of 16 would seldom apply.

The three others were measured on 2026-12-31, on the F746 with the JIT, in
host cycles an instruction:

| | buffer | cap 64 | cap 32 | cap 16 |
|---|---|---|---|---|
| ARMv7-M, CoreMark | 32 KB | 114.67 | 117.58 | 104.54 |
| | 96 KB | 13.14 | 13.15 | 13.41 |
| G4MH, CoreMark | 32 KB | 11.91 | 11.91 | 12.20 |
| | 64 KB | 10.77 | 10.77 | 11.06 |
| 68000, CoreMark | 64 KB | 72.68 | 82.25 | 73.70 |
| | 96 KB | 15.63 | 15.59 | 15.19 |
| 68000, crypto | 64 KB | 55.64 | | 58.53 |
| | 96 KB | 29.92 | | 29.51 |
| PowerPC, CoreMark | 32 KB | 80.51 | 87.20 | 81.04 |
| | 96 KB | 10.14 | 10.02 | 9.83 |

**No cap was changed.** Where the code fits, 16 costs ARMv7-M and G4MH 2.0 to
2.7% and gains the 68000 and PowerPC 1.4 to 3.1%. Where it does not, it gains
ARMv7-M 8.8%, and costs the 68000 1.4 and 5.2% -- in a run 4.7 times slower than
the one with 32 KB more, which is what to change. PowerPC's own 16 was worth 15%
at 32 KB when it was chosen, in the table above, and is worth nothing there now.

## `EMU_JIT_LOOP_CAP` — an interrupt-latency knob

Guest instructions a chain of blocks, or a block looping on itself, may
retire before it must return to the dispatcher, which is where
interrupts are delivered. CoreMark cannot see it. Measured at 64/128/256
on the F446 with the hand-written translator, cycles per guest
instruction:

| workload | 64 | 128 | 256 |
|---|---|---|---|
| CoreMark | 31.39 | 31.16 | 31.25 |
| `bench` | 18.88 | 18.39 | 18.13 |
| `mmiobench` | 24.40 | 23.46 | 22.99 |

CoreMark is noise: its loops end on unchainable branches, so the cap is
not what exits them. `mmiobench`'s block entries halve exactly per
doubling and its tightest kernels gain 18% at 256.

Each doubling returns half the previous one and doubles worst-case
latency, so **128 is the knee** and the default. Do not tune this on
CoreMark alone — and do not read the absolute figures as current: they
are from a different translator on a different part.

**The latency was reasoned, not measured -- and on the F746 the cap does
not set it** (2026-11-22). `irqtest` now times its interrupt: TIM6
unscaled, its counter read first thing in the handler, the worst of 50.
5,596 ticks at 108 MHz under the JIT (52 µs), 3,034 interpreted (28 µs)
-- where 128 guest instructions are about 6 µs. The interrupt reaches the
hart between the run loop's slices, so the slice is the latency; a JIT
whose chains ran on four times as far measured 6,072.

**What the cap's returns cost** is another matter. 85% of PowerPC
CoreMark's block entries and 79% of G4MH's were chains coming back at
the cap (counted by cause on the host), and on the F746 the dispatcher
and the count hook were a fifth of PowerPC's run (`emu_jit_run` 10.6%,
`lookup` 4.9%, the hook 3.7%). A cap of 512 (`wip/jit-loop-cap-512`):
RV32 CoreMark **-9.3%**, G4MH **-7.4%**, ARMv7-M -3.5%, PowerPC +2.1%.
So the cap is checked in translated code now: past 128, an interrupt
pending or the outer limit (`EMU_JIT_CAP_OUTER`, 512; the budget; a
frontend's next timer) sends a chain back, and otherwise it goes on --
RV32 CoreMark **-5.7%**, PowerPC's **-6.0%**, G4MH's **-3.2%** on the
F746, ARMv7-M's +1.2% until SysTick gave it a horizon (then -3.74%),
and nothing below a 64 KB buffer
(`emu_jit_cap_min`). The design, what it does not cover and what tests
it are in [README.md](README.md#the-loop-cap-checked-in-translated-code-emu_jit_cap_state).

## The pc store

Not a knob: a `SETPC` that nothing observes is deleted by the optimiser.
It is here because it was found the way a knob should be — a histogram
of emitted bytes per IR operation said one operation was 19.3% of
CoreMark's code — and because of what it was worth on this target: 15%
on RV32 CoreMark and 2.07× on `bench`, which sits on the threshold above.
See [README.md](README.md).

## Framework table sizes

`EMU_JIT_MAX_BLOCKS`, `EMU_JIT_HASH_SIZE` and `EMU_JIT_BLOCK_RESERVE`
follow the target, keyed on `EMU_HOST_JIT_THUMB2`: `-DEMU_JIT_BLOCKS` of
the first two, 256 by default, and 512 bytes there; 65,536, 65,536 and 8 KB
on a host, where 8192 blocks once filled while the code buffer was a fifth
used.

**The block table is the limit on the board for ARMv6-M alone**, whose
blocks are short: at 112 KB of buffer its CoreMark compacted 18 times with
84 KB in use and 246 blocks, and at 128 KB the same to the digit -- which
is how a full table reads. So its default is 512 where the buffer is over
64 KB (`emu-host` has no use for the option):

| F746, CoreMark, host cycles an instruction | 256 blocks | 512 |
|---|---|---|
| ARMv6-M, 96 KB | 11.99 | 9.33 |
| ARMv6-M, 112 KB | 9.72 | 9.37 |
| RV32, 64 KB | 8.44 | 8.48 |
| ARMv7-M, 96 KB | 9.85 | 9.77 |
| PowerPC, 96 KB | 9.83 | 10.38 |
| G4MH, 64 KB | 11.83 | 11.80 |

One layout each: the 19 KB of tables move what is behind them, and
PowerPC's 5.6% was not looked into further than not to change it.

For the others that was checked before, too, rather than assumed. PowerPC CoreMark at 96 KB ends with 68,668 of
98,304 bytes in use and 15,309 translations behind it, which reads as a
full table; with 1024 blocks and buckets the translation and compaction
counts were *identical to the digit*, for that run and two others. It
is the working set that does not fit, and the retention rule that keeps
the buffer three quarters full.

**The declined-pc table is one that a board pays for by the entry, and
1,024 entries are right all the same** (2026-12-24). It took 12 KB of the
F446's 128, which was the difference between `isatest` starting there and
not. Cut down on the F446 at 32 KB, host cycles an instruction:

| entries | RV32 CoreMark x300 | RV32 Whetstone |
|---|---|---|
| 1,024 | **33.79** | **72.53** |
| 512 | 38.17 | 72.98 |
| 256 | 50.54 | 99.96 |

It is where the counts of misses and of evictions live as well as the
refusals, one entry a slot and no chain, so a smaller one forgets what is
cold and what is thrashing, and translates both again. An entry was made
smaller instead, 12 bytes to 8: the pc whole, then 16 bits of the
context's hash, 8 of the epoch and 8 of the count. The epoch wraps once in
255 flushes, and the table is cleared then
(`test_epoch_wrap_reopens_a_declined_pc`); a slot answers for another
context one time in 65,536, which costs an interpreted stretch and no
wrong answer (`test_declines_are_per_context`, 4,096 contexts on one pc).

The reserve is the one with a consequence: a block larger than it can
overrun the buffer, which is translated twice and — until it was fixed —
compacted without unlinking
([../backend/thumb2.md](../backend/thumb2.md)).

### What a compaction keeps

Blocks are binned by how often they were looked up, in powers of two, and
the hottest bins kept. Two things were wrong with that until 2026-12-31:

- **It counted bytes alone, and it is the table that may be full.** A full
  table of short blocks was kept whole; the caller, with no more room than
  before, then discarded all of it. Nobody had met it, and code 3% to 9%
  smaller did: ARMv7-M's CoreMark on the F746 filled 256 places before 96 KB,
  989 translations for 481, and 5% slower for being shorter. It keeps three
  quarters of either now.
- **It kept whole bins.** Nearly all of a working set that does not fit is in
  one bin, the hottest, so the choice was all of it or none, and each
  compaction threw away what the next blocks would be. It keeps of that bin
  what there is room for, first come.

The second is what counts where the buffer is too small. F746, CoreMark,
`-DEMU_JIT_CODE_BYTES=32768`, host cycles an instruction and translations; the
middle column has the shorter code of
[the flags in the APSR](../backend/thumb2.md#the-flags-kept-in-the-apsr-2026-12-31)
and the old compaction:

| | before | shorter code | and what is kept |
|---|---|---|---|
| RV32 | 26.46, 7,293 | 29.25, 8,711 | **20.84**, 3,217 |
| G4MH | 11.85, 486 | 11.48, 506 | **11.12**, 414 |
| PowerPC | 86.53, 41,710 | 87.00, 43,401 | **47.72**, 10,641 |
| ARMv7-M | 111.7, 71,209 | 117.49, 73,998 | **79.00**, 21,469 |

(ARMv7-M's first is by the host's clock: the firmware's was two wraps short,
[below](#a-clock-that-nobody-read).) With both, a table of 512 is worth
nothing at the defaults: ARMv7-M 9.26 to 9.21, G4MH 10.20 to 10.27, PowerPC
7.79 to 8.52, for 19 KB of the guest's RAM.
`test_compaction_frees_the_table`.

### A clock that nobody read

`emu_cycles.h` makes 64 bits of the 32 that a Cortex-M counts, if it is read
more often than they wrap, every 19.9 s at 216 MHz. The run loop's hook read it
once a slice -- behind `if (ops->set_time != NULL)`, and ARMv7-M has none: its
SysTick counts instructions. So its firmware read the clock at both ends of a
run, and 40.1 s of the CoreMark above were 0.9 s of cycles, 1.79 an
instruction. It is read whatever the frontend has a use for now, and
`board-measure.sh` compares it with the host's clock and says
`CLOCKS DISAGREE`.

## The N6

The same knob on the Nucleo-N657X0-Q, where it costs the guest nothing:
guest RAM is AXISRAM1, and the buffer goes in AXISRAM2. RV32 CoreMark
x120 at 600 MHz, the dispatch path in ITCM throughout:

| | 32 KB in ITCM | 64 KB | 96 KB | **128 KB** (the default) |
|---|---|---|---|---|
| cycles / instruction | 175.46 | 110.05 | 36.60 | **20.21** |
| translations | 63,462 | 35,336 | 6,885 | 301 |
| compactions | 3,616 | 1,175 | 183 | 2 |

At 128 KB the working set fits. A 650-iteration run takes 5.33 s by the
host's clock and 5.30 s by the firmware's.

**G4MH builds** kept 32 KB in ITCM, because G4MH's cluster and local
RAM, 128 and 64 KiB of `.bss`, left no room in AXISRAM2 -- and on the
F746 left the guest 32 KiB beside a 32 KB cache. A board's defaults
are 32 and 16 KiB now. G4MH CoreMark x40, built by
`scripts/g4mh-build-coremark.sh` (CRC 0x65c5, as on every frontend):

| | cluster / local RAM | cache | guest RAM | cycles / instruction | translations |
|---|---|---|---|---|---|
| F746, before | 128 / 64 KiB | 32 KB | 32 KiB | 92.38 | 22,369 |
| F746 | 32 / 16 KiB | 32 KB | 176 KiB | 93.11 | 23,089 |
| F746, **default** | 32 / 16 KiB | **64 KB** | **144 KiB** | **53.66** | 525 |
| F746 | 32 / 16 KiB | 96 KB | 112 KiB | 54.75 | 455 |
| F746, interpreter | 128 / 64 KiB | | 110 KiB | 97.01 | |
| N6, before | 128 / 64 KiB | 32 KB, ITCM | 1535 KiB | 93.96 | 23,023 |
| N6, **default** | 32 / 16 KiB | **128 KB** | 1535 KiB | **51.33** | 458 |
| F446, **default** | 32 / 16 KiB | interpreter | 62 KiB | 143.57 | |
| F446 | 16 / 8 KiB | 12 KB | 28 KiB | 204.36 | 65,179 |

Shrinking the two RAMs alone changes nothing (the second row); 64 KB is
where G4MH CoreMark's working set fits, and more buys nothing on the
F746 while costing its guest 32 KiB a step. The F446 cannot hold a
cache that fits, so its G4MH default is the interpreter.

**Then the smaller Thumb-2 code** -- short encodings, the one-compare
window guard and one RETIRE per stretch, 60.8 to 33.9 bytes a guest
instruction on the F746 ([../backend/thumb2.md](../backend/thumb2.md#where-the-bytes-go)).
CoreMark already fitted here, so this is the executed code getting
shorter rather than the cache stopping churning: x1500, a run CoreMark
accepts as valid at 600 MHz, **19.76 → 17.09** cycles an instruction,
12.41 s → 10.73 s by the host's clock, 125 → 150 iterations a second,
against a worktree at 7450c6b. (x650 is 4.6 s on this part, under the
10 s CoreMark requires; it measured 19.60 → 17.16 the same way.)

## Retention and chained blocks

`compact()` ranks blocks by dispatcher lookups, and a block entered
through a chain is never looked up. So the body of a hot loop -- reached
from the block before it by a patched jump -- read as cold and was
evicted, while the block jumping into it survived and the body had to be
translated again. `EMU_JIT_CHAIN_HEAT` (on by default, and
`emu_jit_set_chain_heat`) gives every block a linked exit leads to at
least the count of the block exiting to it, at compaction only, along
every linked edge until nothing changes. RV32 CoreMark x120 on the F746:

| | chain heat off | on |
|---|---|---|
| 96 KB, cycles / instruction | 29.85 | **27.80** |
| ...a second function order | 29.10 | **27.25** |
| ...translations | 6,413 | **5,731** |
| 32 KB, cycles / instruction | 150.20 | 154.32 |
| ...translations / compactions | 63,246 / 2,671 | 64,147 / 3,596 |

At 96 KB it is the effect the TODO suspected: 11% fewer translations and
6-7% faster under two layouts. At 32 KB, where CoreMark's hot set does
not fit at all, keeping more of it leaves less room, and compaction runs
35% more often for 3% -- in a regime where the JIT already loses to the
interpreter. Inheriting half the count instead was worse at both sizes
(29.63, 156.71). `test_chain_heat_keeps_chained_blocks` asserts both
settings, so a switch that does nothing fails it.

## What is no longer a knob

Four options configured the hand-written Thumb-2 translator and outlived
it: declared in CMake, forwarded as compile definitions, defaulted in
`rv_config.h`, and read by nothing. They have been removed. What each
was, and what became of the behaviour:

| option | then | now |
|---|---|---|
| loop chaining | on by default; chained a back edge to the block's own start | unconditional, and exits chain to *other* blocks too |
| inlining the peripheral window | 2.2–3.1× to drivers, −53% to compute if always on, so armed after 64 passthrough accesses | the IR backends inline it by the same rule, `EMU_JIT_PT_ARM_AT` ([../performance.md](../performance.md#driver-performance-the-passthrough-window)); PowerPC and the 68000 do not |
| eliding the reload, and the dead store | off by default; neutral at 48 KB and a regression at 12 KB | unconditional in both backends, as a one-instruction window |

## Things that did not work

- **A guest-register cache in r8–r10**: 15.5% slower. See
  [../backend/thumb2.md](../backend/thumb2.md).
- **The ARM shifted-operand fusion**: built, correct on hardware,
  byte-identical translations *because it never fired*, and a 10%
  CoreMark regression that remains unexplained. Reverted. The mistake
  was extrapolating from "ARM has a shifted operand" to "there will be
  shifts to fold". `-DEMU_PAIR_STATS=ON` answers that in one run —
  **run the pair stats before writing the encoder, not after.**
- **A larger block table on the board**: no effect at all; see above.
- **A minimum block length**: refusing short blocks so the batched
  fallback takes them. Monotonically worse, by 15× at six instructions —
  a one-instruction block still beats the interpreter by enough to pay
  for its own dispatch.
- **Interpreter-in-SRAM**: slower.
- **Translating only hot code one instruction at a time**
  (`EMU_JIT_HOT_THRESHOLD` before 2026-11-14): no measured workload
  gained, because block middles crossed the threshold first. Cold code
  is interpreted to its jump now, which pays where the buffer is short;
  see above.
- **Lazy IRQ**: neutral.
- **Instruction fusion generally.** The textbook RISC-V fusions are not
  present in this guest: `lui`+`addi` is 0.2% of CoreMark pairs and
  `auipc`+`addi` is 0.00%, because the guest is built `-O2` for a small
  target where constants fit the 12-bit immediate and globals go through
  `gp`. Address-generation feeding a memory access is 0.0–2.9%.

  What *is* large is that **29.6% of adjacent pairs are data dependent**,
  of which 5.7% have a dead intermediate. That is the number worth
  attacking, and it is what the reload elision and the x86 memory operand
  take — both without any pattern matching.

## Guest-side, not JIT-side

**Compressed guest code is slower to interpret, not faster.** Enabling
Zcb in guest codegen cost ~9% on CoreMark at an identical instruction
count: the compiler swapped 32-bit encodings for Zcb ones, each of which
now pays an RVC expansion. Supporting Zcb in the *emulator* is a small
win (38.0 vs 39.2 cyc/insn); it is the *guest* `-march` that costs.
Toggle `RV32_EXT_ZCB` against a fixed guest binary to separate the two.

**`-Os` is 33% smaller and 8.8% slower** on the F446. The ART accelerator
is not the binding constraint, so the code-density argument does not pay.
Use `MinSizeRel` only when flash is actually scarce.
