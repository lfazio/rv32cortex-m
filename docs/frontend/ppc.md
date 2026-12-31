# The e200z7 frontend

`include/ppc/` and `src/frontend/ppc/` — the NXP e200z759n3: Power ISA
embedded (Book E) with VLE and the embedded floating-point unit, the
core in the MPC57xx family, and this project's big-endian guest.

```sh
cmake -B build/ppc -DEMU_PLATFORM=host \
      -DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_PPC=ON
cmake --build build/ppc
./build/ppc/emu-host        build/ppc/guest/ppc-coremark.elf
./build/ppc/emu-host --jit  build/ppc/guest/ppc-coremark.elf
ctest --test-dir build/ppc
```

**Nothing here has been run against an e200.** There is no board for
this frontend and no other emulator is consulted, so every statement
below about what the core does is the manual's — *e200z759n3 Core
Reference Manual*, Rev. 2 — and every check is against something that is
not this code: binutils for encodings, Python's integers and rationals
for arithmetic, the manual's own tables for the system level. What none
of them can catch is a shared misreading of the manual.

| Area | State |
|---|---|
| Book E, 32-bit: integer, logical, rotate and shift, CR logic, `isel`, the update and indexed forms, `lmw`/`stmw`, byte-reversed access, the reservations (`lwarx`/`stwcx.` and the byte and halfword forms) | implemented |
| VLE: every 16-bit `se_` form, the `e_` forms, SCI8 and the I16 immediates, `e_lmvgprw`-family multiple moves | implemented |
| EFPU2, scalar single precision (`efs*`): arithmetic, the multiply-adds, square root, min/max, compares, every conversion including half precision | implemented, on SoftFloat |
| Interrupts: IVPR and IVOR0–15, 32–35; the four save/restore pairs (SRR, CSRR, DSRR, MCSRR); ESR; `sc`, `tw`, `rfi`/`rfci`/`rfdi`/`rfmci` | implemented |
| Privilege: MSR[PR], SPR access by number, the user-readable SPRGs | implemented |
| Time base, decrementer with auto-reload, TSR/TCR, HID0[TBEN] and [SEL_TBCLK], `wait` | implemented |
| The MPC5675K's INTC, STM and SWT, one of each per core: priorities, the LIFO, software and hardware vector modes; a counter on the core clock with four compare channels; a watchdog with fixed and keyed service, window mode, locks, and interrupt-then-reset | implemented ([below](#the-interrupt-controller-and-the-system-timer)) |
| MMU: the 32-entry TLB, MAS0–4 and 6, PID0, MMUCSR0, the `tlb*` instructions, address spaces, per-page VLE and per-page byte order | implemented ([below](#the-mmu)) |
| The SPE APU 1.1 (`ev*`, `brinc`): the 64-bit GPRs' upper halves, the accumulator, every one of chapter 6's 173 instructions | implemented, in the interpreter (`ppc_spe.c`); under the JIT translated where MSR[SPE] is on, the rest through `ppc_ir_spe` ([below](#the-spe-under-the-jit)) |
| EFPU2's vector half (`evfs*`, 45 instructions: the scalar operations on each element, EFPU2's permuted sums, differences and products, the compares into all four bits of a CR field) | implemented: `ppc_fpu_vexec`, the scalar unit an element at a time, the high element's status in SPEFSCR's H bits ([below](#the-signal-processing-extension)) |
| SPE 2.1, the vector unit of the MPC5675K's own core: byte and doubleword elements, dot products, permutations, SPEFSCR[RM], that core's rule for alignment | implemented behind `PPC_SPE2`, **off by default** ([below](#spe-21-the-e200z760n3s)). Off, its words are what they are on the e200z759n3: SPE-unavailable while MSR[SPE] is clear, an illegal instruction once it is set |
| Classic floating point (`fadd` …) | not on this core |
| Caches, the debug facility (IAC/DAC/DBCR do hold what is written) | not modelled |
| gdb stub | `src/frontend/ppc/ppc_gdb.c`: r0..r31, pc, msr, cr, lr, ctr, xer as `org.gnu.gdb.power.core`, then ev0h..ev31h, acc and spefscr as `org.gnu.gdb.power.spe` (gdb makes ev0..ev31 of them), then the 97 SPRs (`info registers spr`; read and written as mfspr and mtspr do in supervisor state, one at a time and past the end of the `g` packet, so that no stop carries them), big-endian, as `powerpc:e500` -- the nearest core gdb has, which names the Book E SPRs and the SPE where `powerpc:common` named 603 BATs and AltiVec; not the SPRs ([../gdb.md](../gdb.md#the-guest-stub)) |
| pair statistics | `src/frontend/ppc/ppc_pairstats.c` ([below](#what-it-still-interprets)) |
| More than one core | **two**, as on the MPC5675K (`PPC_CORE_COUNT`, 2 by default): core 1 held until the SSCM's key sequence releases it, a TLB each, reservations broken by the other core's stores ([below](#two-cores)) |

Both backends run everything in the table: the interpreter, and a JIT
through the shared IR on x86-64 and on Thumb-2.

---

## Two encodings, chosen per image

VLE and classic Book E are different encodings of the *same bytes* —
`0x48000009` is `bl` in Book E and a 16-bit `se_` form followed by
something else in VLE — so which one a page holds has to be known
before its first fetch. A real e200 takes it from the VLE attribute of
the TLB entry. Out of reset that is the one entry the model starts
with ([the MMU](#the-mmu)), whose VLE bit **comes from the image**:

- an **ELF** says: binutils marks a VLE segment with `PF_PPC_VLE`
  (`0x10000000` in `p_flags`), and the boot hook reads it;
- a **raw binary** cannot say, and is taken as VLE.

So the compiled guests are loaded as ELF and are Book E, and
`isatest.bin` is a flat VLE image. The firmware embeds the ELF rather
than a binary for the same reason (see below). Once a guest programs
the TLB, the encoding is each page's own.

The loader had to learn two things for this: ELF headers are in the
file's byte order, and it read them little-endian only ("machine 5120"
is 20 with its bytes swapped); and the frontend's `set_image` hook is
called on a *reload* and never on first start, so the image reaches the
boot hook through `emu_boot_info_t` instead.

## One decoder

`ppc_decode(insn, len, vle, &out)` reduces either encoding to one
`ppc_insn_t`: a mnemonic (313 of them), a **semantic class** (125), and
fields already in architectural terms — real register numbers after the
`se_` forms' four-bit mappings, the branch condition in Book E's BO/BI
whatever encoding it came from, immediates sign-extended and scaled.
Everything else consumes that:

| consumer | file |
|---|---|
| the interpreter | `ppc_interp.c` — `ppc_exec()` switches on the semantic class |
| the translator | `ppc_ir.c` — the same switch, to IR |
| the disassembler | `ppc_disasm.c` — a format per mnemonic |

There is no VLE in the interpreter or the translator and no Book E
either. It was not always so: the interpreter used to decode inline,
which was a second description of the encoding space with nothing
holding it to the first — `e_cmpi` compared into CR0 whatever field it
named, the SCI8 record forms never recorded, `se_btsti` wrote the wrong
CR bits.

Reserved fields follow manual 3.16: a non-zero reserved field is an
illegal instruction, *except* bit 31 of the X-form loads and stores and
the `z` bits of BO, which the core ignores; the invalid forms of the
update instructions, `lmw` and `bcctr` are executed, as it executes
them.

### How it is checked: binutils, both ways

`tests/ppc-check/check.py` asks two questions of the same encodings.
**Round trip**: everything the decoder names is disassembled, the text
is assembled again, and the result must decode to the same *fields* —
fields rather than bytes, because an SCI8 immediate can often be placed
by more than one scale and the assembler may pick its own. **Validity**:
whether the decoder calls an encoding an instruction must agree with
`objdump`, except where the manual says otherwise, and each exception is
listed in the script with its reason.

| set | encodings | named | round trip wrong | objdump-only | ours-only |
|---|---|---|---|---|---|
| VLE 16-bit, exhaustive | 49,152 | 41,131 | 0 | 0 | 0 |
| VLE 32-bit, swept | 1,498,005 | 676,155 | 0 | 0 | 0 |
| Book E, swept | 2,520,850 | 899,826 | 0 | 0 | 0 |
| random, VLE / Book E | 14,910 / 60,000 | 10,287 / 32,404 | 0 | 0 | 0 |

The full run is about two minutes; `ctest` runs the exhaustive 16-bit
set and the random one (`ppc-decode-vs-binutils`). With `--elf` the
encodings are a compiled program's — every word of its executable
sections must be an instruction this core has, which is the question a
sweep cannot ask (`ppc-decode-compiled`, over `alu`, `coremark` and
`crypto`).

`ppc-dis` (`tests/tools/ppc_dis.c`) is the disassembler as a command, and
`emu-host` uses the same one for `-DEMU_ENABLE_TRACE=ON`.

## The interpreter

`ppc_exec()` is the instruction semantics, and it is also what a
translated block calls for an instruction the translator does not lower
— so a block and the interpreter cannot disagree about anything the
block hands back.

A decode cache keyed on pc, instruction word and encoding is worth 35%
of the interpreter on a host. It is 1024 entries there and 64 on ARM,
where 48 KiB of `.bss` would be the guest's memory -- one per core; see
[two cores](#two-cores) for what one between two cost.

**A miss cleared its 32 bytes one at a time.** `ppc_decode` began with
`memset`, and the firmware linked picolibc's size variant, whose
`memset` is a byte loop (it links the speed variant now:
[performance.md](../performance.md#the-c-librarys-speed-variant)) -- 10%
of a profiled CoreMark run on the F746,
every miss of the 64 entries. A struct assignment compiled to the same
call. Eight word stores now: interpreted CoreMark 203.39 to 152.00 host
cycles an instruction, 203.40 to 151.99 at a second layout (25%, the
wall clock 11.30 s to 8.45 s), and under the JIT, whose helper decodes
too, 34.43 to 33.48 and 34.53 to 33.53 with the translations
unchanged. `test_decode_clears_everything` decodes into a record of
0xFF and one of zeros; a store left out fails it, for every word the
decoder does not always write.

Things the manual settles and a reading of the mnemonics would not:

- **Unaligned accesses are performed** (3.4), a byte at a time; only the
  instructions the manual lists take an alignment interrupt — the
  multiple moves, the reservations, `dcbz` with the cache off.
- **The reservation is a flag with no address** (3.5). A store
  conditional to a different address than the load succeeds, and one
  with no reservation is a no-op that raises nothing, whatever its
  alignment. That is the core alone; with a second core running, the
  manual's "external reservation logic" gives it an address -- see
  [two cores](#two-cores).
- **SPR privilege goes by number, before existence** (2.5.1, 3.15):
  bit 4 of the SPR number set means privileged, so problem state gets a
  privilege exception for an SPR that does not exist, and supervisor
  state an illegal instruction.
- **The time base and decrementer count nothing out of reset**:
  HID0[TBEN] gates both. With it set they count instructions (the
  processor clock, one tick each), or platform time with
  HID0[SEL_TBCLK].
- **`wait` ends only on an enabled interrupt** (3.12). The run ends when
  the only core is waiting with MSR[EE] and [CE] both clear, because
  nothing can then wake it. A request that is withdrawn, or that the INTC's
  priority comes to mask, before the core looks leaves it waiting; one that
  goes once the wait has ended leaves it running, since it "will not return to
  the waiting state until another wait instruction is executed" (9.1.2;
  `test_wait_masked_again`, both backends).
- The semihosted `write`/`exit` are answered **in supervisor state
  only**; an `sc` from problem state is the guest's, and goes to IVOR8.

## The MMU

`ppc_mmu.c`: chapter 10 as the e200z759n3 has it — one TLB of 32
entries, fully associative, pages of 2^TSIZE KB from 1 KB to 4 GB, the
MAS registers and the five TLB instructions. Every rule is the manual's,
with its section beside it in the code; nothing here has met an e200.

**The MPC5675K's own core is not this one.** Its reference manual
(Rev. 10, `docs/nxp/`) gives its e200z7 "64-entry, fully associative
TLB" -- the revision history says "Corrected number of MMU TLB entries
to 64" -- and SPE2.1 beside the EFPU, where the e200z759n3 manual
this frontend follows gives 32 entries (TLB1CFG NENTRY `0x20`), EFPU2
and SPE 1.1 (below). `-DPPC_SPE2=ON` gives it the other core's vector
unit and not its TLB. The peripherals (INTC, STM, SWT, two cores) are the MPC5675K's.
So a guest written for that part that uses TLB entries 32 to 63 fails
here; that the two agree on everything else about the MMU -- the 8-bit
PID, pages from 1 KB to 4 GB, IPROT, the five instructions -- is the
whole of what the chip manual can be held against, since it defers the
rest to the core's.

| | |
|---|---|
| TLB1, 32 entries; TLB0 null; MMUCFG, TLB0CFG, TLB1CFG as tables 10-3 and 10-5 | implemented |
| MAS0–4, MAS6, PID0 (eight bits), MMUCSR0[TLB1_FI] | implemented; unimplemented bits read 0 |
| `tlbre`, `tlbwe`, `tlbsx`, `tlbivax` (TLBSEL, INV_ALL, IPROT, EPN only), `tlbsync` (no-op) — all privileged | implemented |
| the MAS registers after a TLB error, a `tlbsx` hit or miss, and `tlbre` (table 10-15) | implemented |
| matching: V, TS against MSR[IS]/[DS], TID against PID0 with 0 shared, EPN on the page's bits | implemented |
| UX/SX/UW/SW/UR/SR, as data storage and instruction storage interrupts | implemented |
| DTLB and ITLB errors; ISI[MIF] for an odd halfword of a Book E page; ITLB[MIF] and ISI[BO] for a 32-bit VLE instruction straddling into a missing page or one of the other encoding | implemented |
| the encoding per page, MAS2[VLE] | implemented |
| WIMG | held, and does nothing: no cache is modelled |
| E, little-endian pages: data in true little-endian order at every width, Book E instructions as little-endian words, DSI[BO] for a misaligned access across pages that disagree, ISI[BO] for a VLE page marked E, MAS4[DE] on a miss | implemented ([below](#little-endian-pages)) |
| cache instructions taking TLB errors (`dcbf`, `dcbst`, `icbi`, `dcbt`, …) | no: they stay no-ops; `dcbz` is translated, because it stores |

**Where the model is not the manual**, each written down where it is
made:

- **The reset entry.** The manual's entry 0 is one 4 KB page at the reset
  base, which a part's boot ROM extends before user code runs. There is
  no ROM here, so entry 0 is the whole 4 GB, identity, every permission
  — with the manual's other attributes: valid, IPROT, TS 0, TID 0,
  cache-inhibited, and the image's encoding. A guest that programs the
  TLB overwrites it as it would the ROM's entries.
- **A multi-hit** is "a programming error" with an undefined result; the
  lowest-numbered entry wins. A TSIZE above 22 is undefined and matches
  nothing. MAS0[TLBSEL] is "ignored", and reads back as written.
- **A misaligned access across a page** is translated byte by byte, and
  a store translates every byte before writing any. 3.4 lets the core
  write the first page and redo it; this does not. DEAR is the first byte
  of the page that faulted, which 7.7.14's "a byte of the access" allows.
- **Branch targets on the identity map.** 3.3: `bclr`, `bcctr` and the
  `rfi` family keep bit 62 on this core, and an odd halfword on a Book E
  page is ISI[MIF]. Under a programmed TLB that is what happens. With the
  reset TLB the whole map is one encoding, and a Book E image still has
  its targets masked to a word, as before — only a broken Book E program
  can tell, and doing better would put a check on both backends' branch
  paths.

**What the identity map pays.** `mmu_on` is true unless the TLB is in its
reset state with MSR[IS] and [DS] clear, and only `ppc_mmu_refresh`
writes it — after a TLB write, an MSR change and every interrupt. The
interpreter reads it into a local once per stretch and branches on that
to an out-of-line translating fetch; a change sets `irq_dirty`, which
ends the stretch. Loads and stores test the flag. CoreMark, identical
retired counts and CRCs against the commit before:

| | before | after | |
|---|---|---|---|
| x86-64 interpreter, callgrind | 1,473,600,779 | 1,462,832,203 | −0.73% |
| x86-64 `--jit`, callgrind | 263,305,060 | 263,984,261 | +0.26%, all in the dispatcher |
| F746 interpreter, three layouts | 224.05 / 231.50 / 225.15 | 225.50 / 230.95 / 223.77 | host cycles an instruction |

The JIT's share is reading `blocked`, which for this frontend was NULL:
two or three host instructions a block entry. "Three layouts" is the
same source built with `-falign-functions` default, 32 and 64, because
this part moves by up to 10% with placement alone.

**The first version cost the F746 10%, and x86-64 could not see it.** It
moved the inner loop into a `stretch()` function taking `&reason` and
`&stop`, inlined once per mode: callgrind said +0.10%, the board said
224–231 became 242–256 across the same three layouts. Every guess was
wrong, each by measurement: the MMU's tests compiled out changed the
board run by under 0.01%; the TLB code LTO had inlined into the
interpreter's switch (1.2 KB, kept out of line now anyway) was not it;
padding the old `ppc_cpu_t` to the new size, which moves guest RAM by
the same 416 bytes, reproduced the old figure to the digit. Bisecting by
file did it in two steps — everything new except `ppc_interp.c` ran at
216.96 — and putting the loop back in its old shape, inline with a
`goto out`, gave the figures in the table. On the Cortex-M7 the
difference is register allocation in the hottest loop; an instruction
count on another architecture has no way to show that.

**The JIT runs under a programmed TLB.** It used to stand aside --
`blocked` pointed at `mmu_on`, so from the first `tlbwe` everything was
interpreted -- and three things lifted that:

- **the translator fetches through the TLB**, with `ppc_mmu_probe_exec`:
  `ppc_mmu_xlate`'s answer for a fetch with none of its side effects,
  because the translator reads ahead of what will run and a miss there
  must not touch the MAS registers. A miss, a page the mode may not
  execute, a page of the other encoding, an odd halfword on a Book E
  page or a straddle into any of those *stops the block*, and the
  interpreter, arriving, raises what the manual says;
- **what a block was fetched under is its identity**: under the MMU the
  context carries `mmu_on`, MSR[IS], MSR[PR] (execute permission is per
  mode), MSR[DS], PID0 and the core (`ppc_cpu_ctx`) -- beside the
  encoding and XER[SO], which it carries everywhere
  ([the JIT](#what-it-is-worth)); and **a TLB write retires the blocks
  whose code the entry mapped**, before the change and after it,
  because the mapping itself is not identity but validity -- see
  [per-entry invalidation](#per-entry-invalidation);
- **the RAM window is a page**: on the identity map a block's loads
  and stores go straight to the RAM region the stack is in, and under
  the MMU to the page the stack is on -- when `ppc_mmu_data_page` says
  every address on it translates alike: read and write for the mode,
  big-endian, and no lower-numbered entry overlapping it, since the
  lowest entry wins a multiple hit. Clipped to the RAM region its real
  address is in. Anything outside, misaligned, or on another page goes
  to the helper, which translates. What a window was chosen under is in
  the key: a TLB change touching a window discards every block, and
  MSR[DS] -- the data address space it was looked up in -- joined
  MSR[IS], MSR[PR] and PID0 in the context for it.

`coremark-tlb` is CoreMark with a start-up that maps RAM and the console
the MPC57xx way and overwrites the reset entry (`crt0.S` assembled with
`PPC_CRT0_TLB` defined -- a guest define, not a build option), so the whole benchmark runs under the MMU. x86-64, same
retired count and CRCs:

| | interpreter | JIT, blocked | JIT, every access a call | JIT, page window |
|---|---|---|---|---|
| `coremark`, identity | 0.26 s | 0.051 s | 0.052 s | 0.048 s |
| `coremark-tlb` | 0.56 s | 0.596 s, 12,170,424 interpreted | 0.112 s, 2,480 interpreted | **0.047 s**, 2,480 interpreted |

The last two columns were measured together, from a worktree at the
commit before and this one, median of five interleaved runs: 0.139 s
against 0.047 s that day. Callgrind, which counts and does not time:
853,507,674 host instructions against 258,631,521 -- within 0.5% of
identity CoreMark's 257,293,430, which moved by 7,914.

On the F746 at 96 KB, host cycles an instruction and the wall clock:
`coremark-tlb` interpreted **582.99** (32.3 s); translated with every
access a call **104.69** (5.79 s), and with the page window **52.68**
(2.89 s), beside identity `coremark` at 51.66 (2.84 s). Same CRC and
retired count throughout, and `ppc-mmu` passes all its checks on the
Thumb-2 backend both ways.

**The window's checks had to be built so the block under test runs at
all.** `stub_win` moves r1 onto a test page and loops a store and a load
there, so that the loop's block is the one whose window is that page.
The first version fell into the loop, and its first iteration ran in
the block that moved r1 -- whose window was the stack's page -- so a
store refused on the test page faulted through the helper before the
loop's block was ever built, and a mutant dropping the permission test
passed. A `b` into the loop gives it a block of its own from the first
iteration; with it each of four mutants -- no permission test, no E
test, no lower-entry test, MSR[DS] out of the context -- fails the
`jit-win-` check named for it, under `--jit` only. Same lesson as the
caller below, from the data side.

**Its checks could not see the machinery at first: six of eight
single-point defects passed all 150.** Every one of them was written for
the interpreter, which re-checks the mode on every fetch, so none ran
one address twice under different conditions -- and a block exists only
if something runs twice. The `jit-` cases do: each runs code, changes
one thing the block was built under, and runs it again. Two of those
first passed too, for a reason worth keeping: after an `rfi` the
fallback interprets a *batch*, which ran straight into the target and
checked the mode itself. `mmu_caller` loops first and calls the target
from a translated block, which is the only path through the dispatcher's
lookup -- and with that, all ten mutants of the new code fail on the
check named for them.

### Per-entry invalidation

A TLB change used to move the generation, so every block went with
every `tlbwe`, `tlbivax` and flash invalidate: a start-up pays that
once, and a guest refilling its TLB from a miss handler paid it for
each refill. Now a change retires only the blocks whose code the entry
mapped -- `emu_jit_invalidate_range` over the span the entry covered
before the change and the span it covers after, because either can be
the only one: removing an entry changes the first, and writing a
lower-numbered entry over an address another maps changes only the
second, the lowest entry winning. TS and TID are not consulted; a few
more blocks retired is always right.

Two things a block holds are not in its code range. **Its RAM window**
is a page its loads and stores reach whatever page its code is on, so
each core remembers the windows it handed out under the MMU, and a
change touching one moves the generation after all. **Its pc's
refusal**: a pc whose fetch faulted was declined and remembered, and a
mapping is what makes it translatable -- so the negative cache forgets
the refusals in the range, and only those. Forgetting them all at each
refill made the translator try the miss handler again every time, an
instruction at a time.

`ppc-coremark-tlbmiss` is the guest that measures it: `crt0.S` with
`PPC_CRT0_TLBMISS` keeps three protected entries -- the vectors and the
handler, the stack, the console -- and a miss handler refills two more
round robin, a 4 KB page at a time, for a working set of five pages.
26,652 refills in a run. x86-64 JIT, same retired count and CRC:

| | flushes | translations | translation attempts refused | host instructions | wall, median of 5 |
|---|---|---|---|---|---|
| every write discards everything | 26,652 | 111,979 | 188,825 | 7,889M | 1.815 s |
| retire by entry | 8 | 48,255 | 11,802 | 6,828M | **1.409 s** |

**The first version was slower than what it replaced**: 2.41 s
against 1.97 s, with translations halved. Retiring a range scanned the
whole block table, and at a refill every few hundred instructions that
scan was 35% of all host instructions -- more than the flushes had
cost. The framework indexes blocks by the page they start on now, so a
page retire walks the blocks on that page and on the few before it
that could run onto it. With 8 refill entries or more CoreMark's
working set fits after the first touch and there is nothing to measure,
which is why the guest has two. ctest's
`guest-ppc-coremark-tlbmiss-retires` holds the claim by its flush
count: with every write discarding everything it reads 26652.

The mutants: a `tlbwe` retiring only the old span fails `jit-map-remapped`,
only the new one `jit-map-back`; a `tlbivax` retiring nothing fails
`jit-ivax-code`; windows unrecorded or ignored fail `jit-win-le` -- all
under `--jit` only. In the framework's tests a walk that does not look
back for blocks running onto the page, a block never indexed, refusals
kept and refusals all forgotten each fail. One survives by design: the
index is rebuilt after a wide range, and the walk also drops retired
blocks it meets, so leaving the rebuild out costs only time.

### Little-endian pages

MAS2[E] makes a page "accessed in true little-endian byte order"
(table 10-11): the same bytes, read the other way round. All of it
lives in the two places a translated access already goes through --
`load_xlate` and `store_xlate` in `ppc_cpu.c`, and the two fetches --
so the flat path, which cannot have an E page, pays nothing:

- **Data** swaps at the access's width; an unaligned access assembles
  its bytes from the low end. `lwbrx` and its relatives come out
  big-endian on such a page, because their reversal undoes the page's.
- **Across a page boundary** both pages must agree. When they do not
  there is no order to put the bytes in, and the core takes a DSI with
  ESR[BO] (11.16.5) -- DEAR the first byte on the page that differs, and
  a store writes nothing. The access path has one bit to hand the
  interrupt that its callers do not know about, so it leaves it in
  `dsi_bo` and `ppc_cpu_raise` moves it into ESR and clears it.
- **Code**: a Book E page marked E holds little-endian words, reversed
  as they are fetched -- by the interpreter, and by the translator,
  which reads the page's E through the same probe as its VLE bit, so a
  TLB write's generation covers both. A VLE page marked E cannot be
  executed: ISI with ESR[BO] (table 7-14), whether the fetch is the
  first halfword or the second of a straddling instruction.
- **A TLB miss** loads MAS2[E] from MAS4[DE] with the rest of WIMGE.

E was refused until this -- read as 0, so a guest could see that no
page was little-endian -- rather than accepted and ignored. `ppc-mmu`
holds all of it, 45 checks, on both backends and on the F746, and
twelve of thirteen single-point mutants fail on the check named for
them. The thirteenth is the translator's own refusal of a VLE page
marked E: without it, the translator reverses the word as for Book E,
the VLE halfwords become something it declines at once, and the
interpreter raises the same ISI. It is kept because a 32-bit VLE
instruction can reverse into one that decodes; the test that reaches it
from a translated VLE block says it cannot tell.

**How it was checked.** `ppc-mmu` is 150 checks whose expectations are
the manual's tables or bytes the guest wrote to physical memory; two
were marked as the model's choices (the reset entry, and MAS2[E] until
little-endian pages were modelled). Then 37
single-point defects — the TS and TID compares, the page mask, the RPN
mask, each permission, each MAS update, INV_ALL, IPROT, the MIF and BO
cases, VLEMI on an ITLB error, the per-byte split of a crossing access,
the loop choice, the JIT gate, the decoder's `tlbsx` address — each
fails on the check named for it; two end the run instead, which ctest
sees by the missing `PPC-MMU-END`.

One survived at first: the line that sets `irq_dirty` when translation
turns on. Every test reached its first translated fetch through an
`mtmsr`, an `rfi` or an interrupt, and each of those ends the stretch
for reasons of its own. The case that needs the line is a start-up that
writes the TLB and branches straight into the new mapping — and the
first version of that check failed against the *correct* emulator,
because the 4 GB reset entry still covered the target and the
lowest-numbered entry wins. It lives in the start-up now, after entry 0
is overwritten, and fails under the interpreter alone: under `--jit`
every interpreter entry after the declined `tlbwe` reads the flag
afresh. Reading it once per *run* instead of once per stretch is caught
the same way.

Two defects came out of the decoder work beside it. **`dcbz` ignored
rB** for the life of the frontend: its decode never set the indexed
flag, so the address was `(rA|0) + 0`. The only test used `dcbz 0, r3`
and checked the vector and ESR — never DEAR, which said 0 where it
should have said the buffer. And `check.py` had the TLB instructions
listed as "the MMU, which this model does not have"; taking them out
showed objdump naming XO 978 `tlbld` — the 603e's — under the Book E
option set, which the script's first-name-wins rule then filed as not
on this core. It maps that name to `tlbwe` now, and the reserved fields
of all five are held to 3.16.4.

## Two cores

The MPC5675K has two e200z7 cores, and so does this model by default
(`PPC_CORE_COUNT`, 1 or 2). In its decoupled parallel mode -- the
part's default, each core independent -- **core 0 runs out of reset and
core 1 is held** until core 0 writes the address core 1 starts at to
`SSCM_DPMBOOT`, with DVLE saying whether in VLE, and then 0x5AF0 and
0xA50F to `SSCM_DPMKEY` (*MPC5675K Reference Manual*, Rev. 10, in
`docs/nxp/`: 5.6.2.2 and 49.3.1.6-7). `ppc_sscm.c` is the SSCM, and
models those two, STATUS reading decoupled mode, MEMCONFIG at its reset
value, ERROR and DEBUGPORT holding what is written, and the user
options reading as all zero; not what those registers act on, and not
lockstep mode.

Two choices where the manual says nothing, each the conservative one:
**any other key ends the sequence**, and **the sequence releases a core
in reset and does nothing to one that runs** -- the manual describes
releasing core 1 from reset, not restarting it, so a start is once per
reset.

**The cores here are e200z759n3s, and the MPC5675K's are e200z760n3s**
(1.4.1): a 64-entry TLB where this has 32, and SPE2.1 where the
e200z759n3 has SPE 1.1 -- this implements 1.1
([below](#the-signal-processing-extension)), which 2.1 contains, and
2.1 when it is asked for ([below](#spe-21-the-e200z760n3s)). The
e200z759n3 manual defines its version, **SPE 1.1, an instruction a page** -- chapter 6,
about 170 of them, RTL and encoding each, the accumulator, SPEFSCR's
overflow and saturation bits -- beside EFPU2's vector half in chapter 5;
an earlier version of these notes said that manual gave EFPU2 alone.
The e200z760n3's manual, `docs/ppc/e200z760RM.pdf` (*e200z7 Power
Architecture Core Reference Manual*, Rev. 2; a vendor download, not
tracked), has SPE2.1, "fully backward compatible with the original SPE",
adding byte and doubleword elements: about 530 mnemonics, but only as
tables of a line each (6.2.8, 6.2.9) -- which exist, which write ACC,
the circular and bit-reversed addressing modes -- with the definitions
left to NXP's SPE2 Programming Interface Manual (`docs/nxp/SPE2PIM.pdf`). The
encodings of both are in binutils (`as -mspe2`; `objdump -M spe,spe2`
-- `-M spe2` alone reads `evaddw` as AltiVec's `vaddubs`). The core
modelled is still the one `docs/ppc/e200z759CRM.pdf` describes; the SoC
is the one `docs/nxp/` describes, which is where the start sequence and
the peripherals to come from -- the STM and the SWT, chapters 51 and 52
-- are read from.

- **Each core is a whole core**: its own registers, SPRs, time base and
  decrementer, and TLB. `tlbivax` "invalidates local TLB entries only.
  No broadcast" (10.5.4). PIR is the `p_cpuid` input, "defined by a
  hardwired input vector to the individual cores" (47.6): 0 and 1.
  `p_tbclk`, which either core's time base may count, is one input for
  the part: the platform gives it to core 0, and each core takes the
  latest value at the top of its own run -- core 1's time base did not
  move at all until it did, which `core1-tb-on-tbclk` now holds.
- **Core 1 starts itself.** The core that writes the register cannot
  reset the other's state while the other's thread may be running, so
  the second key leaves a request -- start at this address in this
  encoding -- and core 1 applies it at the top of its next run. The
  request is also what the scheduler sees, whatever the core's own last
  slice wrote: a `wait` executing as a release arrived used to write WFI
  over it, and a waiting core with interrupts off is one the scheduler
  never runs again. (That was found when the model was the MPC5777C's
  `SIU_RSTVEC1`, which could hold core 1 again and restart it; the
  MPC5675K's keys release it once.)
- **The reservation gets an address.** On its own the e200 compares
  none (3.5), and "external reservation logic" on the bus is left to
  the system. While a second core runs, this model is that logic: a
  reservation is on the word, physical, that `lwarx` read, any other
  core's store to the word breaks it, and on RAM `stwcx.` is a
  compare-and-swap against the bytes `lwarx` read -- G4MH's arrangement
  for `LDL.W`/`STC.W`, because another core's plain store can land
  between the check and the write when the cores run in parallel. A
  reservation held when core 1 is started is dropped, which a
  store-conditional is allowed to see as a failure.
- **The JIT**: the RAM window's inlined stores test `smp_live` and take
  the helper once a second core runs, since an inlined store breaks no
  one's reservation; under a programmed TLB a block's context carries
  the core, because where the cores share one block table core 1 would
  otherwise find core 0's block at the same address under a different
  mapping; and the generation is one counter for all cores, because two
  that differed would discard everything at every switch between them.

**In parallel only when asked.** The host runs the two as FreeRTOS
tasks, one after the other on one thread -- deterministic, and the
round's order is asserted every round -- and in parallel with
`-DEMU_OS_SMP=ON`. That is the default only for a multicore G4MH,
because the SMP port makes the JIT's state per thread for every
frontend in the runner, and callgrind measured RV32 under the JIT
paying 1.7% on Dhrystone and 2.1% on crypto for it. A core that cannot
run this round -- held, halted, parked -- is not woken for it, which
was half a percent of a single-core PowerPC guest's whole run in task
switches. An RP2350 runs one on each of its cores
([os.md](../os.md#on-the-rp2350s-two-cores)).

What a single-core guest pays for the company, callgrind against the
commit before (`-DEMU_OS_SMP` at its new default):

| guest | interpreted | JIT |
|---|---|---|
| PowerPC CoreMark | -0.02% | +0.84% |
| RV32 CoreMark | -0.61% | +0.18% |
| RV32 Dhrystone | -0.58% | +0.05% |
| RV32 crypto | -0.45% | +0.08% |

The PowerPC JIT's 0.84% is the store guard -- a byte test before every
inlined store -- in a build that can start a second core; with
`PPC_CORE_COUNT=1` there is none. The interpreter took four rounds to
get to nothing: the reservation paths had to be kept out of line (LTO
folded them into the switch, and `ppc_exec` and `ppc_run` each grew by
two host instructions per guest instruction), and the decode cache's
base had to come from the core rather than a local, which held a
register across the loop.

### How it is checked

`ppc-smp` (smp.c, smp_stubs.S, `crt0.S` with `PPC_CRT0_SMP`), 42
checks, run by ctest seven ways: interpreted and translated; in
parallel (`host-ppc-smp`) and one core after the other on one thread
(`--serial`), where the two share a block table; and at quanta of 1, 4
and 64. Core 1 takes commands through shared words and only core 0
prints. Every wait is bounded, so a core that never answers fails a
check rather than hanging the run. `ppc-smp-vle` is the same source
built to start core 1 in VLE instead, which only a reset can choose
again.

Each mechanism was broken on its own and the run read:

| mutant | fails |
|---|---|
| the key sequence releases nothing | `core1-up` and everything after it |
| the second key alone releases it | `held-without-sequence` |
| a key between the two keeps the sequence | `held-without-sequence` |
| a sequence restarts a running core | `restart-ignored-vle`, `restart-ignored-answers` |
| a store breaks no reservation | `resv-broken-same-value` -- a value written back is invisible to the compare-and-swap, so only the break can see it |
| the core is not in the context | `tlb-code-core1`, under `--serial --jit` only: in parallel each core has its own block table |
| inlined stores unguarded | `resv-broken-same-value`, under `--jit` only |
| the start request never applied | `core1-up` |
| `stwcx.` a plain store, not a compare-and-swap | `race-no-lost-store`, in parallel only, 10 runs of 10 |
| `lwarx` takes no address | eight checks, `inc-total` among them |
| core 1 runs from reset | `pir`: it ran `main` too |
| `icbi` discards the calling core's blocks alone | `rewritten-by-core0`, in parallel under `--jit` only, 49 stale answers of 50, 40 runs of 40 |
| `isync` does not look for another core's `icbi` | the same, 38 to 45 of 50, 40 runs of 40 |
| DPMBOOT[DVLE] ignored | `vle-start` in `ppc-smp-vle` |

`race-no-lost-store` exists because the compare-and-swap's mutant
passed every other check: core 1 stores rising even values and reads
each back while core 0 adds one to whatever it reserves, and an odd
read-back below the value just stored is core 0 writing over it from an
older one. It can only fire when the cores really run at once.

**`icbi` reaches both cores' blocks.** Power ISA's instruction storage
rules (Book II, 1.8, case 2) have the writer run `dcbst`, `sync`,
`icbi`, `sync` and set a flag, and the program waiting for the flag run
an `isync` and nothing else: `icbi` invalidates the block in every
processor's instruction cache. In parallel each core has a block table
of its own, and `icbi` emptied the calling core's, so core 1 ran
functions core 0 had replaced -- until its slice ended, which is when a
core notices another's request (`emu_jit_flush_all`). `icbi` asks every
core now, and `isync` is the interpreter's in an `EMU_SMP` build so that
a core looks for the request right after it (`emu_jit_flush_pending`).
Where the cores share a thread they share the table, and nothing
changed. It was found reading what each frontend's sync instruction
does, to fuzz it; the fuzzer runs both cores on one thread and could not
have.

**Two races were in shared state that a single core never reaches.**
The first parallel runs failed one in five and then one in twenty, and
neither failure was in the new code: the interpreter's decode cache
was one array for both cores, so a core found its own pc and bytes in
an entry whose decoded half the other had just rewritten -- a `beq`
raised an illegal-instruction interrupt on core 1 -- and the decoder's
X-form index was built on first use, under a test of one of its
entries that a second core saw true half way through the build. Each
core has its own cache now and the index is built before any core
runs. Neither has a deterministic mutant: they are races, and what
shows them is repetition -- 40 parallel runs each way, interpreted and
translated, without a failure.

### On the F746

**The interpreter's loop is in ITCM**, with `ppc_load` and `ppc_store`
beside it, and its decode cache is 256 entries a core indexed by
`pc >> 1 ^ pc >> 2`: interpreted CoreMark 151.57 host cycles an
instruction to 112.09, 26% faster
([performance.md](../performance.md#the-interpreters-loops-in-itcm)).
It had been measured 2-5% slower there, when `ppc_run` called
`ppc_exec` for every instruction through a veneer; once LTO had inlined
the execute switch, a PC profile put all of the interpreter in flash,
and the decode a sixth of it -- 64 entries indexed by `pc >> 1` hold
only 32 Book E instructions.

`ppc-smp` passes all 41 checks on the Nucleo-F746ZG on both backends,
the cores two tasks of the board's cooperative scheduler as under the
host's `--serial`, and `ppc-smp-vle` passes too. Measured at 8409e5b,
96 KB of code cache, and timed from the host end of the UART as well:

| `ppc-smp` | host cycles an instruction | wall clock |
|---|---|---|
| interpreter | 258.25 | 10.40 s |
| JIT | 77.24 | 3.09 s |

8,831,273 and 8,792,828 instructions: the bounded waits spin a
different number of times on each backend, as on the host.

**What a build that can start core 1 costs a single-core guest is less
than placement moves it, and the store guard is not what moves.** Host
cycles an instruction, each at `-falign-functions` default, 32 and 64;
the same retired counts and checksums throughout:

| build | CoreMark | crypto |
|---|---|---|
| one core | 51.82 / 51.35 / 51.35 | 25.67 / 25.25 / 25.27 |
| two cores | 52.31 / 51.70 / 51.96 | 27.58 / 27.13 / 27.24 |
| two cores, the store guard removed | 52.04 / 51.38 / 51.61 | 28.65 / 28.43 / 28.47 |

Two cores read as 7.4-7.8% on crypto, consistently across the three --
and taking the guard out, the one thing a second core adds to
translated code (2,392 of crypto's 77,872 bytes), made it *slower*. The
second core's state is 5,472 bytes of `.bss`, which moves the JIT's
code buffer, its tables and guest RAM; `-falign-functions` moves the
emulator's functions and none of that. Moving `.bss` alone, in a
one-core build (`-DEMU_LAYOUT_PAD_BSS`), with byte-identical
translations:

| `.bss` moved by | 0 | 2,736 | 5,472 | 8,192 |
|---|---|---|---|---|
| CoreMark | 51.82 | 51.79 | 52.07 | 52.36 |
| crypto | 25.67 | 26.35 | 28.74 | 28.00 |

Crypto spans 12% on placement alone, and the two-core builds sit inside
it. So the guard costs CoreMark at most the half percent between the
second and third rows of the first table, which callgrind's 0.84% on
x86-64 agrees with, and on crypto nothing this board can resolve.

## The interrupt controller and the system timer

The MPC5675K's INTC (chapter 32 of the Reference Manual), its System
Timer Module (chapter 51) and its Software Watchdog Timer (chapter 52),
one of each per core as in decoupled parallel mode, each set mapped on
its own core's bus only:

| | core 0 | core 1 | |
|---|---|---|---|
| INTC | `0xFFF4_8000` | `0x8FF4_8000` | `ppc_intc.c` |
| STM | `0xFFF3_C000` | `0x8FF3_C000` | `ppc_stm.c`, INTC sources 30-33 |
| SWT | `0xFFF3_8000` | `0x8FF3_8000` | `ppc_swt.c`, INTC source 28 or 29 ([below](#the-watchdog)) |

**The INTC** is all of chapter 32 that a single core sees: 337 sources,
8 of them software-settable through SSCIR, a 4-bit priority each in
PSR, the current priority in CPR with the 14-entry LIFO behind it --
which overwrites its oldest entry when pushed full and pops zeros when
empty, 32.4.2.2 -- and both handshakes. In **software vector mode** the
core takes the external input through IVOR4 and the handler's read of
IACKR is the acknowledgement: it pushes CPR, installs the request's
priority and negates the request. In **hardware vector mode** the
core's taking the interrupt is the acknowledgement, and it branches to
IVPR[0:15] || vector << 4 (the core manual's table 7-16) instead of
IVOR4. EOIR pops. Its request sits beside the platform's own external
line (`set_irq`), which keeps its old edge-like behaviour.

**The STM counts the core's clock**, one tick per instruction -- the
same clock HID0 can give the time base -- divided by CPS + 1, and a
channel matches when the counter *reaches* its compare value. Its next
match, and the watchdog's next expiry, are published to the core as
one word (`soc_until`), so the stretch the interpreter runs ends on that
instruction, exactly as it ends on the
decrementer's expiry, and a core in `wait` is carried to it. Reading
STM_CNT syncs the clock first, as reading the time base does.

Where the manual says nothing, the files state the reading taken: a
request stays asserted until acknowledged, with the vector it asserted
with ("no spurious vector support", 32.4.1), and only a CPR write
re-decides it, which is what the priority ceiling protocol needs; an
IACKR read with no request has no side effect; writing CNT onto CMP
matches nothing; CIF is the request whatever CEN says. And one place
where the manual contradicts itself: two sentences have *SSCIR* writes
popping the LIFO, against EOIR in 32.3.2.4, 32.4.2.2 and both example
handlers, read here as a slip for EOIR.

**Translated, a device read is a chain behind.** A chain of blocks
carries its retired count in a host register until it returns to the
dispatcher, where it becomes cycles, so a load from STM_CNT inside a
chained loop sees the clock as of the chain's start -- up to
`EMU_JIT_LOOP_CAP` iterations, 128. Interpreted it is exact. A match
still fires, a chain late rather than on its instruction: from a
2,000-tick compare to the ISR reading the counter, 41 instructions
interpreted against 97 translated in `ppc-intc`. The time base has no
such lag only because `mfspr` is one of the instructions the translator
gives back. Making a translated device read exact would mean every
helper call storing that register, on both hosts.

**On the F746** `ppc-intc` passes on both backends with the host's
retired counts to the instruction, 107,835 interpreted and 107,923
translated, and so does `ppc-swt`, reset included, at 43,119 and
43,315 -- so the Thumb-2 path agrees with x86-64's.

**What they cost a guest that does not use them**, by callgrind on
PowerPC CoreMark, the same 12,170,464 instructions either way: +0.035%
host instructions interpreted and +0.52% translated, the STM and INTC
+0.017% and +0.44% of that and the SWT the rest. The translated cost is
`ppc_jit_count` comparing one more word after every chain -- one word
however many devices there are, which is why the STM and the SWT
publish a single `soc_until` -- and it is what makes a translated loop
stop at a match or an expiry at all.

**Not in the DTCM, by measurement.** The F746's DTCM is full, and in a
JIT build the INTC and STM land just past it, behind the D-cache; in an
interpreter build they are inside it already, by link order. On a
scratch workload that is nearly all STM and INTC -- an interrupt every
200 ticks re-arming its channel, then 400,000 polls of STM_CNT -- moving
them into `.dtcm` measured 98.66 host cycles an instruction against
99.24 for a control that shifts `.bss` by the same 1 KiB
(`EMU_LAYOUT_PAD_BSS=1024`) and moves nothing, and 98.91 as built: 0.6%,
of the order of the shift alone and far inside the 10% placement moves
on this part. A kilobyte touched that often stays in the D-cache; what
costs is the bus's slow path per device access, not where the state
sits. Interpreted, all three were 273.6. The DTCM's bytes stay with the
decode cache and the JIT's tables.

### The watchdog

The SWT is chapter 52 whole: the down-counter loaded with SWT_TO (at
least 0x100) on enabling and on service, expiry a system reset or with
ITR an interrupt first and a reset on the second consecutive one, the
fixed and the keyed service sequences -- the key generator held to
52.4's own example, SK 0x0100 giving 0x1103 then 0x2136 --, window
mode, the soft and hard locks, SWT_CO, and the invalid accesses: a
narrow access, a reserved address, a write to a locked or read-only
register, an incorrect service value while enabled, a service outside
the window. Each is a bus error, or with RIA and WEN a reset.

**A system reset stops the core, and the run says so**: `emu: core 0
stopped: system reset by SWT_0 timeout`. That is
`emu_cpu_status_t::reset_by`, new for this and generic -- ARMv7-M's
SYSRESETREQ, which used to halt in silence, names itself through it
too. There is no reset generation module to restart the part, and a
guest that started again silently would hide the one event a watchdog
test is about.

Readings, each stated in `ppc_swt.c`:

- **The service sequence is 0xA602, 0xB480.** Table 52-7 says so and
  gives 0xC520, 0xD928 as the unlock; SWT_CR[KEY]'s description and a
  paragraph of 52.4 give 0xC520, 0xD928 for the service too. The same
  paragraph says the service logic "ignores unlock sequence writes",
  meaningless if they were the same values.
- **Off out of reset.** Table 52-2 has WEN set and 52.4 calls it
  device-specific; on this part a flash option decides it for SWT_0,
  and SWT_1 "is always off until enabled by software". Off here, or
  every existing guest would be reset 261,600 instructions in.
- **Both of CSL's clocks are the processor clock**; there is no
  oscillator.
- **Each SWT requests through its own core's INTC.** Table 32-10 gives
  both timeouts, 28 and 29, to both INTCs (the page has to be read as
  an image: the text layout loses which column the cell spans).
  Reaching the other core's INTC would need a lock between cores.

`tests/unit/test_ppc_soc.c` holds the three devices to the manual
register by register, 486 checks; `ppc-intc` (49 checks) and `ppc-swt`
(14, then the reset) run them under a core, interpreted and translated.
`ppc-swt` passes only if `emu: core 0 stopped: system reset by SWT_0
timeout` follows its last line *directly*: the first pattern allowed
anything between, and a watchdog left out of the stretch bound reset the
guest only after it had printed `FAIL still running` -- and passed.

**And both must give the same run at any quantum**, which ctest checks
as a property (`tests/guest/same-at-any-quantum.py`, at 509, 4096 and
65536). The first `ppc-swt` failed it: the watchdog's register writes
recomputed `soc_until` without ending the interpreter's stretch, so a
deadline moved *earlier* -- enabling it -- was noticed only when the
stretch ran out by itself, and the reset landed at retired 42,924 at
`--quantum 512` and 43,000 at 4096. The STM's writes did end it; now
`ppc_cpu_soc_changed` does, for every device. A latency window did not
find this: it passes whenever the slice boundary happens to fall
inside the window -- `ppc-intc` caught the mutant at 4096 and missed it
at 512 -- and the watchdog's reset, where it showed, is past the end of
anything the guest can print.

Each mechanism was broken on its own to see that something fails:

| broken | unit | `ppc-intc`, interpreted | translated |
|---|---|---|---|
| the core's stretch bound ignores the STM | -- | `match-latency`, `wait-latency` | the same |
| the clock never reaches the STM | -- | hangs in the `wait` | hangs |
| no hardware vector: IVOR4 always | -- | never finishes | never finishes |
| the INTC's request not consulted | -- | hangs | hangs |
| a match only when the counter lands on CMP | 1 | -- | 10 |
| `until` ignores the prescaler's count | 2 | -- | -- |
| a device write does not end the stretch (`ppc_cpu_soc_changed`) | -- | `match-latency` at 4096 only; `-quanta` fails | -- |
| equal priorities to the higher vector | 1 | `ties-*` | `ties-*` |
| the LIFO does not saturate | 1 | -- | -- |
| an IACKR read does not acknowledge | 49 | never finishes | never finishes |
| a CPR write does not re-decide | 2 | -- | -- |
| EOIR does not pop | 20 | hangs | hangs |

| broken | unit | `ppc-swt`, both backends |
|---|---|---|
| the service sequence is the unlock's codes | 18 | fails |
| ITR ignored: every timeout resets | 9 | fails |
| the clock never reaches the SWT | -- | hangs |
| the stretch bound ignores the SWT | -- | fails: the reset comes late |
| the window inverted | 5 | -- |
| the key generator off by 2 | 7 | -- |
| RIA resets with WEN clear | 7 | fails |
| the locks ignored | 5 | `locked-write-faults`, `locked-to-unchanged` |
| SWT_CO shows the counter while enabled | 1 | -- |
| enabling does not load the counter | 19 | `serviced-no-irq` |
| WTO below 0x100 used as it is | 3 | -- |
| TIF requests the wrong source | 4 | fails |

Each was a single-point change, asserted to match once and to relink
both binaries; the tree restored passes all three columns.

## The embedded floating-point unit

`ppc_fpu.c` is EFPU2 in mode 0, the only mode the core has: single
precision in the low word of a GPR, and a *default result* for every
input that is not a normal number — an infinity or NaN operand gives
the largest magnitude, a denormal counts as a zero of its sign, overflow
gives the largest normal and underflow a signed zero, each decided after
rounding with an unbounded exponent (tables 5-2 to 5-5).

It computes in SoftFloat's double precision toward zero, takes its
sticky bit from the inexact flag, and rounds to single itself. SPEFSCR
is whole: the per-instruction status, the sticky bits, FG and FX, the
enables and the rounding mode. An enabled invalid, divide-by-zero,
overflow or underflow **suppresses** the instruction and takes the data
interrupt (IVOR33, SRR0 the instruction); an enabled inexact writes the
result **truncated** and takes the round interrupt (IVOR34, SRR0 the
next instruction). MSR[SPE] does not gate the scalar instructions.

`tests/ppc-check/efpu.py` computes the same operations in **rationals**
— Python's `Fraction`, which does not round — and rounds once, itself.
The two share the manual and nothing else. Every vector compares the
result, the whole of SPEFSCR, which interrupt was asked for and, for a
compare, the CR field: 1.36 M vectors over three seeds, 0 wrong
(`ctest` runs 74,048, `ppc-efpu-vs-exact`, and 12,700 of the vector
half since 2026-11-29). `ppc-fpu` (`tests/tools/ppc_fpu.c`) is the unit
as a command.

**Its mask was wider than the rule.** The model's `STATUS`, the bits an
instruction replaces, was `0xFF000000 | ...`: SOVH and OVH with the H
bits, so every scalar FP instruction cleared the SPE's integer-overflow
summary, which "remains set until it is cleared by a mtspr". The C was
right and no vector disagreed, because no vector set either bit. Once
the SPE wrote them the inputs did (`efpu.py` sets SOVH, OVH, SOV and OV
in a fifth of its vectors now), and the old mask disagrees with the C
on 1,737 of 74,048 scalar vectors and 203 of the vector half's.

The first run reported 40 wrong square roots, and the emulator was
right: the *model's* scaling was too coarse to round correctly. An
oracle is code too.

### What uses it, and what it costs

**Nothing compiled used the unit until clang.** GCC dropped its SPE
back end in version 9, so the cross compiler here builds soft-float:
every `float` operation a call into compiler-rt. LLVM still has the
back end, and `-mefpu2` is exactly this core's half of it -- single
precision in the GPRs, `double` through the same compiler-rt calls,
because EFPU2 has none. Plain `-mspe` would emit `efd*`, which this
core does not have. Its calling convention is the soft-float one, so a
clang-built guest links the GCC-built picolibc and compiler-rt
unchanged ([games.md](../games.md#quake-on-powerpc)):

```
clang --target=powerpc-unknown-eabi -mcpu=e500 -mspe -mefpu2
```

Quake built that way has 5,421 EFPU2 instructions and no `efd*` or
`ev*`. Sampled mid-demo, soft-float routines went from **63.2%** of what
the guest executed (`__addsf3` alone 35.1%) to **0.1%**.

**The C library has a build for the unit too.** Quake calls little of
libm; Whetstone is libm -- its modules 7 and 11, the transcendental
ones, are nearly all of its run -- and against the GCC-built picolibc
it would measure compiler-rt. `scripts/ppc-build-runtime.sh` builds
picolibc a second time into `efpu2/`, its C by clang with `-mefpu2`
and its assembly by GCC as before: `setjmp.S` uses a `bclr+` clang's
assembler refuses, and under the `__SPE__` clang defines it would save
the registers with `evstdd`, which this model raises as illegal. EFPU2
uses only the low half of a GPR, so the 32-bit save is the right one.
The clang half has 1,917 EFPU2 instructions and no `ev*` or `efd*`.

`ppc-whetstone` links it, and its per-module digest at LOOP 10 -- four
digits of each module's four results -- is identical to RV32's under
both backends of each (`whetstone-digest-rv32-ppc`): two FP
implementations in this emulator, through two compilers' builds of one
libm. Four digits cannot see an ulp. Of three defects in the integer
fast path the digest fails two -- a sum taking the smaller operand's
sign, a quotient's exponent off by one -- and passes an inexact quotient
rounded as exact; `ppc-efpu2` fails all three.

That moved the cost to the host, and three changes took it back,
measured on Quake under the x86-64 JIT -- callgrind over the same 300 M
guest instructions, and frames a second over 4e9:

| | host instructions | frames/s |
|---|---|---|
| GCC soft-float | -- | 6.6 |
| EFPU2, through the generic step helper | 9.14 G | 11.3 |
| ...its own helper | 8.08 G | 13.2 |
| ...exact results in integers | 7.48 G | 14.0 |
| ...zero addends too | -- | 14.3-14.6 |

RV32 runs the same demo at 17.3 on the same host.

- **Its own helper.** A block reached the unit through `ppc_ir_step`,
  which decodes the word again and passes through the interpreter's
  switch: `ppc_decode` alone was 11.3% of host instructions.
  `ppc_ir_efs` takes the fields the translator already decoded, packed
  into one constant, and calls `ppc_fpu_exec` -- the `PPC_S_EFS*` case
  of `ppc_exec` with the decode taken out, raising the same two
  interrupts. Swapping either interrupt's address fails `ppc-sys` under
  the JIT; dropping `crf` or reading `rb` as `ra` fails the
  interpreter-against-JIT model.
- **Exact results in integers.** SoftFloat was asked for the exact
  result truncated to double, and whether anything was lost below it --
  two conversions and a general double operation, about four hundred
  host instructions an operation. For two normal singles that value is
  small enough to have in integers: a product of 24-bit significands is
  48 bits; a sum whose exponents are at most 39 apart is exact in 64,
  the larger significand at bit 62 and the smaller losing nothing until
  it passes the 39 zeros beneath it; a 40-bit quotient and its remainder
  hold every bit rounding reads. Each goes to the same `round_f64`, so
  rounding, FG, FX, overflow and underflow stay one implementation. A
  zero added to anything is the other operand; a sum further apart than
  39 bits, the multiply-adds and the square root keep SoftFloat.

  The oracle's random operands almost never meet what that depends on,
  so `efpu.py` builds **relations** as well: exact and near
  cancellation at equal and adjacent exponents, a carry out of the top,
  exponent differences around 24, 39 and 40, 53 and 64, zero sums under
  every rounding mode, exact quotients, quotients near 1, and inexact
  quotients whose 40 bits are all zero below the guard -- where only
  the remainder says so. Ten deliberate defects in the fast path: eight
  fail it, by 308 to 13,870 vectors, and seven of those also fail
  `ppc-efpu2`, the compiled guest, on both backends. The other two cannot change a
  single-precision answer -- a bound of 40 instead of 39, and ignoring
  what the truncation to 53 bits dropped -- because in both the bits in
  question sit far enough below the guard that no carry reaches it,
  and the smaller addend's leading bit keeps the sticky bit set either
  way.

What is left is the unit's own bookkeeping: `round_f64`, `finish` and
the dispatch are 14.7% of the host's instructions, which is what
modelling SPEFSCR exactly -- status, sticky bits, FG and FX, two
interrupts -- costs, and the reason for having the unit.

**What the call costs**, measured before writing a lowering, on
PowerPC Whetstone under the JIT (8.4M instructions, 1,293,253 of them
EFPU calls). By callgrind on x86-64, an FP instruction is 279 host
instructions: 7 in the block (the arguments, the call, the test of the
result), 33 in `ppc_ir_efs` unpacking the fields, about 30 in
`ppc_fpu_exec`'s entry, operand loads and switch, and the rest the
arithmetic, `round_f64` (81 a call) and SPEFSCR's bookkeeping. On the
F746 the bare call was asked by adding one more: a no-op helper called
the same way before every EFPU helper, the block's shape kept (the same
fallbacks and entries; a second *trapping* call had broken a per-block
limit and sent 164,719 instructions to the interpreter). 78.60 and
78.47 host cycles an instruction became 87.36 and 87.63: **about 55
cycles a call**, after the 6.5 KB the extra calls added to the code and
the one compaction that cost. On x86-64 the same call is 11 host
instructions.

**Where the callee lived cost more than the call.** `ppc_ir_efs`,
`ppc_fpu_exec`, `round_f64` and `op_add`, 3.7 KB, were in flash behind
the 4 KB I-cache; `EMU_HOT_TEXT` puts them in ITCM. Whetstone under the
JIT 78.60 to 65.15 and 78.47 to 65.68 at a second layout, 17%, the wall
clock agreeing (3.00 s, 2.48 s); interpreted, CoreMark 213.43 to 208.22
and Whetstone 416.00 to 400.87. CoreMark under the JIT, which runs
none of it, 33.56 to 33.83 -- the same 0.7% at three layouts, so not
noise: the flash it vacated moves what follows, and nothing in ITCM
that CoreMark uses moved. A lowering would now save the 55-cycle call
and the unpacking and dispatch, and still owe FG, FX and the sticky
bits exactly.

**A helper per operation took the unpacking and the dispatch.**
Whetstone's 1.27 million EFPU instructions are 98% efsmul, efsadd,
efssub and efsdiv, so those four have a helper each (`ppc_ir_efsadd`
and the rest, on `ppc_fpu_add` and its siblings): the operands arrive as
IR values, rd and the length as the helper's third argument -- `aux`,
which the IR now passes when it is non-zero (`emu_ir.h`) -- and the pc
is the block's, put there before every instruction. The same `op_*`
and `finish` as `ppc_fpu_exec`, so FG, FX, the sticky bits and both
interrupts are still one implementation; the rest of the unit keeps
`ppc_ir_efs`. `op_mul` and `op_div` are forced inline, because a second
caller each had taken them out of `ppc_fpu_exec` -- out of ITCM on the
board, and +0.54% of interpreted Whetstone on the host (+0.18% after).
By callgrind, Whetstone under the JIT 493.9M host instructions to
450.3M (-8.8%), CoreMark unchanged; on the F746, Whetstone under the
JIT 65.23 to 62.86 and 65.23 to 63.61 host cycles an instruction at two
layouts (the wall clock 2.49 s to 2.40 and 2.43), interpreted 247.39 to
246.77, and CoreMark under the JIT, which runs none of it, 33.49 to
33.62. The call is what is left.

**efsmul's common case comes first in its helper.** Two normal
operands, round to nearest, FINXE clear and an exponent before rounding
in 1..253 is IEEE's single-precision product, with nothing that can
overflow or underflow and no enable that can matter; `ppc_fpu_mul`
computes it in 32-bit integers before anything else -- the significands
shifted up 8 with their implicit bits at 31, so the 64-bit product's
high word holds bits 47..16 and its low word the rest; the leading bit
shifted to 31, the significand, the guard and the sticky bit fall out,
rounding to nearest-even adds one, and the exponent added below the
significand takes the carry. FG, FX, FINXS and the status are written
as `finish` writes them. Everything else -- specials, denormals, the
edges of the exponent, another mode, an enable -- takes `op_mul` and
`finish` as before. Only the translated path calls `ppc_fpu_mul`; the
interpreter's efsmul is `ppc_fpu_exec`'s general path, so fuzz-ppc-jit
holds the two against each other, and a seed of the fast case's edges
found six mutants of it (`efsmul-edges.S`,
[../fuzzing.md](../fuzzing.md)). On the F746 against c866eca,
Whetstone under the JIT 59.29 to 50.33 and 59.32 to 50.35 host cycles
an instruction at two layouts, **15.1% faster**, the wall clock 2.25 s
to 1.92; interpreted, which does not call it, 245.76 to 245.73 and
246.67 to 246.66; CoreMark under the JIT 19.91 to 19.91 and 19.92 to
19.91; every retired count the same.

**efsadd and efssub take the same road** (`add_fast` in `ppc_fpu.c`,
for `ppc_fpu_add` and `ppc_fpu_sub`): two normal operands, round to
nearest, FINXE clear, and a result neither an exact zero -- whose sign
is `finish_sum`'s -- nor outside exponents 1..253 before rounding. The
larger magnitude's significand goes at bits 30..7, the smaller's is
shifted right by the exponents' difference with every lost bit in a
sticky bit; a sum's floor is exact, a difference takes the sticky bit
as a borrow so the integer is the exact difference's floor; the leading
zeros normalise it -- a difference loses more than one leading bit only
where the shift was exact -- and the significand, guard and sticky bits
and the exponent come out as the product's do. On the F746 against
a7e50fd, Whetstone under the JIT 50.49 to 39.66 and 50.41 to 39.69,
**21.5% faster**, the wall clock 1.92 s to 1.50; interpreted Whetstone
and CoreMark under the JIT unchanged, the retired counts the same.
Since efsmul's change, 59.3 to 39.7 host cycles an instruction. Held
by `efsadd-edges.S` (31 sums and differences at the edges) and eight
mutants: six found by the seed within 6 s, the exponent bound once the
seed had a tie at 254 rounding into overflow, and the eighth -- the
sticky bit ORed in rather than borrowed -- equivalent: the two differ
only when the shifted operand is odd, and a carry into the guard needs
the difference's six low bits all ones, which makes it even. The
code's first comment said ORing could carry into the guard; it cannot.

**And then the call into the unit went.** A PC profile of Whetstone
under the JIT (1,704 samples at 39.81) put about 30% of the time in the
FP path, and showed each FP instruction making two calls: the block's,
to the IR wrapper (`ppc_ir_efsmul`, 2.8% of samples on its own), and
the wrapper's, to `ppc_fpu_mul` in the other file, which LTO did not
merge. The fast cases are in `ppc_fpu.h` now, forced inline into the
wrappers, which call the unit only when one says no; the interpreter
still takes the general path. On the F746 against ba8bc8a, Whetstone
under the JIT 39.71 to 37.40 and 39.74 to 37.35, **5.8% and 6.0%
faster**, the wall clock 1.50 s to 1.41; CoreMark under the JIT
unchanged. The same profile put 12.9% in the dispatcher (`emu_jit_run`,
`lookup`) and 1.7% in `__udivmoddi4`, efsdiv's 64-bit divide.

**efsdiv last** (`ppc_fpu_div_fast`): the quotient of the significands
to 25 bits, floor(ma 2^25 / mb), and its remainder, by long division in
base 2^8 -- four 32-by-32 divides, each partial remainder below
mb < 2^24 and so still within 32 bits shifted by 8 -- where the general
path divides a 49-bit dividend, the library's `__udivmoddi4` on an M7
(1.7% of the profile above). Two properties of division, each found
while writing the mutants, keep it short and make two of them
equivalent: a zero remainder means the quotient is ma 2^25 / mb
exactly, which 4 divides, so the remainder alone is the sticky bit; and
no quotient of normals rounds up into the next binade -- it would have
to lie within 2^-25 of a power of two, and 24-bit significands keep it
2^-24 away -- so there is no carry, and an exponent bound of 254 would
do as well as 253 (that mutant went unfound in 120 s, as it must). No
quotient is a tie either. `efsdiv-edges.S` holds it to the general
path; of six mutants the other five were found within 11 s.
On the F746 against e04aa83, Whetstone under the JIT 39.71 to 35.39 and
39.73 to 35.35, **10.9% and 11.0% faster**, the wall clock 1.50 s to
1.35; CoreMark under the JIT -0.15% at both layouts. With the other
three, Whetstone under the JIT is 59.3 to 35.4 host cycles an
instruction since efsmul's.

**In the block, the same arithmetic lost.** It was first written as IR
-- MUL and MULHU, the rounding, selects by mask since Thumb-2 has no
SELECT -- with the helper behind a predicate (a new IR form,
`emu_ir_helper_if`) for everything else. Correct by fuzz-ppc-jit and
the same six mutants, and on the F746 Whetstone went from 59.22 to
70.34 (+19%): an efsmul took about 60 IR temps, Thumb-2 gives a block
256 and stops translating with 96 to spare, so a block held three FP
instructions and was cut -- block entries 425,496 to 588,341, a second
compaction -- and every temp is a stack slot besides. The branch
`wip/ppc-efsmul-in-block` keeps it. A lowering of the call itself
would have to be cheaper in temps than the helper is in cycles.

**And in bytes, which it cannot be** (2026-11-17, at 29dedd0, Whetstone
under the JIT on the F746 at 29.29 and 29.28 host cycles an instruction
at two layouts). Asked as before, by a no-op helper called before every
efsadd, efssub, efsmul and efsdiv -- `MOVW`/`MOVT`/`BLX` to ITCM and
back: 32.65 at both layouts, **about 22 cycles a call** now that the
helpers are in ITCM, against 55 before, and the most that removing the
call could give, 11%. What an inline fast path would add was asked
without writing one: 80 bytes jumped over at each of those call sites
-- less than the integer product's sequence, `ppc_ir_efsmul` being 218
bytes compiled -- made it **35.35 and 35.33, 20.7% slower**: the
translated code no longer fitted the DTCM part of the buffer, and the
run ended with a compaction that evicted 178 blocks. So the arithmetic
cannot come into the block on this part, whether as IR or as a
backend's own sequence; it would cost about twice what the call does.
What fewer calls could give instead: of 1.25 million fast-path FP
instructions at least 346,000 are followed straight by another
(`-DEMU_PAIR_STATS=ON`, interpreted, the listed pairs only), so a
helper taking a run of them in one call would save at most about 3-4%.

**And that lost too** (2026-11-18, branch `wip/ppc-efs2-pair`): one
call for an adjacent pair -- the first's fast case or general path,
trapping as its single helper would, the second's fast case only, and
the block leaving at the second where that declines (a flag in the
cpu; leaving at the first would come back to the same block). Correct
by the PowerPC ctest, the retired counts, two minutes of fuzz-ppc-jit
and three mutants the FP seeds find; and on the F746 Whetstone under
the JIT went 29.39 to 32.74 and 29.36 to 32.69, **11% slower**, 153
pairs translated. Nothing left ITCM -- the pair helper took 2.1 KB of
it -- so it is the shape: two multi-way branches on the operation per
call, and the flag's load and exit, cost the M7 more than the second
direct call. The call stays one per instruction.
The PC profile of the same run: the FP helpers about a quarter of the
run's samples, their own entry and exit lines about 4%, the arithmetic
the rest.

## The signal processing extension

`ppc_spe.c`: the SPE APU, version 1.1, as chapter 6 of the e200z759n3
manual has it -- 173 instructions, each on a page with its RTL and its
encoding. Each GPR is 64 bits, and "all 32-bit PowerPC Book E
instructions operate upon the lower half ... [and] do not affect the
upper half" (6.2.3), so `r` stays what every other path reads and the
upper halves are an array of their own, `gprh`, beside the 64-bit
accumulator `acc`: only `ppc_spe.c` and gdb touch either. SPEFSCR is
the EFPU's register already; the SPE adds its integer overflow bits
(OVH and OV written by every instruction that can overflow, SOVH and
SOV accumulated).

- **The decoder** has the 173 from a table generated off the pages: each
  page's encoding read, every mnemonic assembled again by binutils
  (`-mspe`) to the same word and fields. `check.py` names all of them
  now, where it compared only "is it SPE"; its full Book E sweep -- 2.5M
  encodings -- agrees with objdump everywhere, given three things it now
  knows: binutils' aliases with swapped operands (`evsubw` for
  `evsubfw`, `evsubiw` for `evsubifw`, `evmr`, `evnot`), the fields the
  diagrams make zero that objdump ignores (rB of the one-operand forms,
  bits 9:10 of the compares: illegal here, 3.16.4), and 28 multiplies
  binutils has and chapter 6 does not (`evmwhsmiaa`, `evmwlssfaaw`
  ...), found by sweeping all 2,048 of opcode 4's extended opcodes.
  Those and the reserved forms decode as the placeholder they always
  did: SPE-unavailable with MSR[SPE] clear, illegal with it set.
- **MSR[SPE] gates everything but `brinc`**, which "does not affect the
  upper 32 bits of a GPR" (6.2.4) and runs with it clear; it raised
  SPE-unavailable before.
- **Loads and stores.** The core runs an unaligned Book E access (3.4),
  but "a SPE APU load or store instruction that is not properly aligned"
  is an alignment interrupt (7.7.6) -- *properly* is read as the
  access's whole width, 8 for the doubleword forms, 4 for the word
  ones, 2 for the halfword splats, the only width every element is
  aligned to. Every fault sets ESR[SPE] beside [ST] (tables 7-4, 7-17
  and the data TLB's). In a little-endian page each element reverses in
  its own width (figures 6-103 to 6-137), so `evldd` turns all eight
  bytes round and `evldw` each word. A doubleword whose second word the
  bus would refuse is refused before the first lands -- the instruction
  is suppressed (7.7.3) -- with DEAR at that word; one translation
  answers for the whole access, since an aligned one never crosses a
  page.
- **Where the manual contradicts itself** the page's own legend and
  prose decide, and the code says so: `evmwsmi` and `evmwumi` are A=0,
  "placed in rD", no other register altered -- and their RTL writes
  ACC like the `a` forms beside them; they leave ACC. `evmwssf`
  saturates on a `movh` its page never defines, beside the `movl` it
  computes. `brinc`'s page prints `a | (mask)`, the negation lost; the
  operation needs it, or the increment never carries past the mask.
  `evmhosmf`'s page drops the `|| 0` its `a` twin has, where the prose
  says the same fractional product.

`tests/ppc-check/spe.py` holds the interpreter to the pages: `cases.py`'s harness, five
64-bit registers, ACC, SPEFSCR and CR set and printed around each
instruction, against a model written from each page's RTL in the RTL's
own terms -- bit ranges from the top, 33-bit temporaries whose bits 0
and 1 decide an overflow, SATURATE and SATURATE_ACC as the pages define
them -- where `ppc_spe.c` computes on host integers by families. Both
encodings, and a little-endian page (`bl`, `vl`) for the 18 loads and
stores; operands from special values, and three relations put in on
purpose: equal operands; -1.0 in both operands' elements, the one
fractional product that saturates and that random halves meet once in
1,600; and the accumulator at a saturating sum's boundary or one past
it, where `>` and `>=` differ. `ppc-spe-model` runs 4,000 cases a build,
every mnemonic; `test_ppc.c` holds what ends in an interrupt (the gate,
alignment, the refused doubleword, a reserved field), and
`fuzz-ppc-jit` compares the upper halves and ACC now.

**EFPU2's vector half** (5.3.5, 45 instructions) is the scalar unit an
element at a time: the same `op_*`, rounding and SoftFloat, each
element's operands as its page routes them -- element-wise, or for
EFPU2's additions exchanged (`evfsaddx`: high = rA's low + rB's high),
within one register (`evfssum`: high = rA's high + low), or one rA
element times both of rB's (`evfsmule`, `evfsmulo`) -- and one finish
from table 5-1 for both: the high element's status in the H bits, the
sticky bits from either, an enabled data exception in either
suppressing both, an inexact in either taking the round interrupt with
both written truncated and the next instruction named. The compares set
all four bits of the field (`ch || cl || ch|cl || ch&cl`), where the
scalar ones define only one. The encodings are the scalar ones 0x40 down
plus EFPU2's 0x2A2..0x2AF, all 45 assembled again by binutils
(`-mefs2`) to the same word; `check.py`'s full sweep names them now
(929,539 encodings named, 4,276 more, no disagreement). One page is
read against its own text: `evfscfh` takes its high element's half from
"rB24:31", eight bits, where its prose, its own low element (rB48:63)
and `evfscth`'s "16 zeros || result" put it at rB16:31.

`efpu.py` holds it: each element its scalar model on that element's
operands, the finish written again from table 5-1, 12,700 vectors over
every mnemonic with the elements differing on purpose -- one special and
one ordinary, so a status bit in the wrong half shows. `spe.py` runs
the 45 inside translated blocks against that model with the enables
clear, 200 mnemonics a build in all; `test_evfs_interrupts` the gate and
both interrupts, from values worked by hand. 18 deliberate defects --
the H bits for the low ones, a data exception or an inexact in one
element only, the round interrupt's untruncated element or this
instruction named, a permutation's operands, rD's element for the
multiply-adds, the compare's bits, the half-precision element, the
decoder's slots and reserved field, the gate -- are each found.

### The SPE under the JIT

**spebench** (`tests/guest/ppc/spebench.c`, `spe_kernels.S`) is the
program that says what is worth translating: no compiler here emits
SPE's vector instructions (GCC dropped SPE in 9; clang's is the scalar
FP), so six kernels are assembly -- a Q15 dot product through
`evmhessfaaw`/`evmhossfaaw`, a word add and a compare-and-select max
through the indexed loads and stores, shifts, a rotate, logic and a
splat, a 64-bit dot product in ACC (`evmwsmiaa`), a normalisation by
`evcntlsw` -- each checked against C written from the pages, SPEFSCR's
overflow and sticky bits too, after the first iteration and after the
last. Two more checks are about the JIT: **lazy SPE**, MSR[SPE] cleared
under a kernel translated with it on, its first SPE instruction taking
SPE-unavailable once and the handler setting it in SRR1, as an OS's
lazy context switch does; and **alignment**, each access aligned first
(so translated) and then off by 4, 2 and 1, one alignment interrupt
with SRR0, DEAR and ESR[SPE] (and [ST]), the load's register and the
store's bytes untouched. 1,717 checks; `guest-ppc-spebench{,-jit}`, and
`-inline`, which fails once 20 SPE translations or more take the
helper.

On the F746, 5,000 iterations, 16.4M instructions:

| spebench | host cycles an instruction | wall |
|---|---|---|
| interpreted | 237.59 (233.05 with the table below) | 17.8 s |
| JIT, every `ev*` through the step helper | 496.19 | 37.1 s |
| decoded at translation (`ppc_ir_spe`) | 197.37 | 14.8 s |
| the lane operations and the doubleword accesses inline | 36.58 | 2.7 s |
| and the halfword multiplies | 26.01 | 1.9 s |
| **and the integer word multiplies** | **19.13** | **1.4 s** |

**The step helper decoded every SPE instruction each time it ran**, and
the JIT was 2.1 times slower than the interpreter, whose decode cache
keeps that work: half the PC profile was `d_ev`'s search and `d_4`'s
scalar table in front of it. `ppc_ir_spe` takes the fields packed in
two constants -- checked at translation, field by field, against their
unpacked copy, so a packing mistake declines to the step helper -- and
runs exec_rare's SPE cases with the decode taken out.

**Then the SPE is IR**, in blocks built with MSR[SPE] on: the bit is in
the context now (`PPC_CTX_SPE`), the translator reads it from there, and
the upper halves, ACC (a word at a time) and SPEFSCR are guest
registers 44 to 78 -- `EMU_IR_MAX_GUEST_REGS`, 64 until now, is 80, and
a static assert holds `gprh` and `acc` within Thumb-2's 12-bit `LDR`
offset (1,196 and 1,328 bytes on the F746), which `t2_ldr_imm` would
otherwise mask in silence. Each instruction is two 32-bit operations
written after both are read, line for line `ppc_spe_exec`'s:

- the lane operations -- arithmetic, logic, counts, extensions, the
  rounds, merges, rotates, shifts (six-bit amounts), splats, the five
  compares into a CR field, `evsel`, `evmra`;
- the halfword multiplies, all forty, from the bits `mh_of` reads
  (`ppc_spe_mh_flags`, one byte a mnemonic now: the linear search was a
  tenth of the time once the rest was translated) -- the product, the
  fractional shift and 0x8000 x 0x8000's saturation, the accumulate
  modulo or saturated signed or unsigned, OVH, OV and the sticky bits;
- the integer word multiplies (`evmw<s|u>mi<|a|aa|an>`), MUL and MULHS
  or MULHU and a 64-bit add with its carry;
- the doubleword loads and stores (`evldd`, `evldw`, `evstdd`, `evstdw`
  and their indexed forms) with the MMU off, where no page is
  little-endian (an E page reverses `evldd`'s words, which only the
  access knows). Inline only aligned to eight and inside the block's
  window; anything else is given an address below the window, so its
  first element takes the slow path, where `spe_whole` runs the whole
  instruction in the interpreter -- alignment over the whole width,
  every word of a store asked before the first lands, DEAR, ESR[SPE] --
  and the block stops after it, the instruction counted there when it
  completed.

What saturated a word product, the guarded halfword forms, the
divides, `brinc`, the halfword loads and the splats stayed in
`ppc_ir_spe` until [the rest of the SPE](#the-rest-of-the-spe) was
lowered too; `evfs*` and every access under a TLB still do.

**What it cost the code that runs none of it**: PowerPC CoreMark against
280e5ad, JIT 9.65 to 9.68 and 9.65 to 9.67 (+0.31% / +0.21%), interpreted
113.41 to 113.50 and 113.44 to 113.49 (+0.08% / +0.04%), RV32's JIT 8.40
both; retired counts and CRCs the same. Not chased.

**How it is checked.** `spe.py` runs the inline forms in modes `b` and
`v`: of its translated SPE instructions 1,573 `ev*` and the 592 `evfs*`
take the helper there, against 2,894 before the multiplies -- the
saturating word products, the guarded forms, the divides, the halfword
loads and the splats -- and every one of modes `bl` and `vl`, which run
the 18 loads and stores under a TLB. `fuzz-ppc-jit` compares the upper
halves and ACC: three runs of three to five minutes clean on the way,
and five on the final tree. Mutants, each against spebench on both
backends, `spe.py` and the unit tests: 20 of the first lowering, 15 of
the halfword multiplies and 5 of the word ones, 37 caught. Of the
missed: the window bound at `size - 3`, equivalent while the window is
a multiple of eight; the carry as `sum < l`, equivalent; the helper's
sign extension of a splat's immediate, unreachable once splats are
inline; MSR[SPE] out of the context, which turns inlining off rather
than making it stale, because the translator reads the bit from the
context -- now `-inline`'s; alignment checked to four, and the slow
path's count and charge, which nothing reached until spebench's
alignment test (both alignment mutants) and `fuzz-ppc-jit` (the count,
in 31 s). **x86-64 told the translator it could not lower MUL** -- the
seventh entry missing from its `emu_ir_can_lower` list, which every
other frontend never asked about -- and every halfword multiply went to
the helper on the host alone, its output the same; named now. And
fuzzing it found **an older defect**: `e_lmvsprw` loads XER, so it can
set SO, and a block built with SO clear went on past it and took a
compare's SO as 0 -- on 280e5ad too; `sets_so` names it now
(`ppc-jit/lmvsprw-sets-so-in-an-so-clear-block`).

**On the F746**, spebench passes all 1,717 checks under the JIT
(Thumb-2) and interpreted.

### The rest of the SPE

**Lowered since (2026-12-04)**, in blocks built with MSR[SPE] on, each
`ppc_spe.c`'s function line for line:

- **every load and store** but under a TLB: in big-endian RAM an aligned
  access is the same bytes whatever its elements' width, so `evldh` and
  `evstdh` are `evldw` and `evstdw`, the word forms one word split or
  composed by halves (`evlwhe`, `evlwhou`, `evlwhos`, `evlwwsplat`,
  `evlwhsplat`; `evstwwe`, `evstwwo`, `evstwhe`, `evstwho`), the halfword
  splats one halfword -- aligned to the access's whole width and in the
  window, or `spe_whole` as before;
- **the accumulates** (`ev<add|subf><s|u><m|s>iaaw`) and **the low-word
  multiplies** (`evmwl*`), through one saturating word (`acc_word`,
  factored out of the halfword multiplies, whose IR is unchanged);
- **the high-word multiplies** (`evmwh*`): MULHS or MULHU, the
  fractional forms' bits 1:32 from both halves of the product, the ssf
  pair's 0x80000000 squared made 0x7FFFFFFF by subtracting the
  comparison;
- **the 64-bit fractional multiplies** (`evmwsmf*`, `evmwssf*`): the
  product shifted across the halves, and for `ssfaa` and `ssfan` the
  64-bit sum saturated (`sat_s64`) with OV and SOV;
- **the guarded multiply-accumulates** (`evmh<e|o>g*`, all twelve):
  one halfword product, its high word its sign, into the whole
  accumulator with the carry;
- **the divides**, the divisor made 1 where the IR's divide would trap
  and the SPE's answer put in its place, as `divw` does; and **`brinc`**,
  the two bit reversals as four mask-and-shift stages each.

Under the JIT nothing of spe.py's arithmetic takes the helper now: its
mode `b` run went from 1,182 SPE translations through `ppc_ir_spe` to
0, the 434 `evfs*` aside; modes `bl` and `vl` keep all their 6,000, by
design.

**spedsp** (`tests/guest/ppc/spedsp.c`, `spedsp_kernels.S`) is the
program for this half, as spebench was for the first: a Q15 FIR into
the 64-bit accumulator through the guarded fractional forms, the
guarded integer forms as an energy, a Q31 gain with a saturating running
sum (`evmwhssf`, `evaddssiaaw`), a word MAC (`evmwlssiaaw`), a 64-bit
Q31 dot product (`evmwssfaa`), a Q15 scaling unpacked and packed by
halfwords (`evlwhos`, `evlwwsplat`, `evlhhossplat`, `evstwho`), an FFT's
bit-reversed reorder by `brinc`, and a division at its corners; then
the alignment interrupt of the word and halfword forms, as spebench
checks the doubleword ones. 969 checks, on both backends;
`guest-ppc-spedsp-inline` fails if the helper takes 20 translations.

| spedsp, 1,000 iterations, 4.60M instructions | F746, host cycles an instruction | wall |
|---|---|---|
| interpreted | 203.50 | 4.25 s |
| JIT, against 7be6f50 (50 translations through `ppc_ir_spe`) | 90.25 | 1.89 s |
| **JIT, the rest lowered (none)** | **19.09** | **0.38 s** |

By callgrind on the host, 311.1M to 153.2M host instructions (-50.8%).
spebench on the F746 21.15 to 21.11, its translated code the same 45,516
bytes -- the halfword multiplies' IR unchanged by the refactoring -- and
PowerPC CoreMark under the JIT 9.69 to 9.66 and 9.68 to 9.66 at the two
layouts, interpreted 113.50 and 113.49 both sides, CRCs the same.

**A second reading.** spedsp's references are written from the SPE
Programming Environments Manual (SPEPEM, Rev. 0, 2008;
`docs/nxp/SPEPEM.pdf`) -- not from the e200z759n3 manual that
`ppc_spe.c` and `spe.py`'s model were. It agrees with them on every
instruction these kernels use but three places, where the two documents
disagree with each other and the emulator follows the core's manual:

| | SPEPEM | e200z759n3 manual (followed) |
|---|---|---|
| `evmh<e\|o>gsmf<aa\|an>`, -1.0 x -1.0 | x-sf leaves 32 bits, EXTS: -1.0 | EXTS(prod \|\| 0): +1.0, the guard bit kept |
| `evmwssfaa`, `evmwssfan` | the 64-bit sum not saturated; OV only the multiply's | SATURATE_ACC, OV = mov \| ov, in its RTL and its prose |
| `evsubfusiaaw` | the low word EXTS, the high EXTZ | EXTZ both |

The third is SPEPEM's own typo; the first two are the core's documents
against the family's, and only an e200 could say which the silicon does.
SPEPEM settles one reading the core's manual left open: `brinc`'s page
prints `a | (mask)`, and `ppc_spe.c` took the negation as the
operation's -- SPEPEM prints `a | (¬mask)`.

**How it was checked.** spe.py on nine seeds in both encodings and one
through a little-endian page, 60,000 cases, interpreter against model and JIT against interpreter, 0 wrong;
33 mutants of the new lowering, each a corner -- the sign of a halfword,
a half swapped, a carry or borrow reversed, a saturation dropped, an
overflow bit moved, the brinc mask read as printed -- all caught: 31 by
spe.py, one by spedsp and by a new run of spe.py's arithmetic alone
(`ppc-spe-model-alu`; `evmwhssf`'s -1.0 squared in the high lane was met
by none of 8,000 mixed cases, and the -1.0 injection now picks the whole
word for the word multiplies), and one by spebench: the alignment test
of the access's width, which for the word and halfword forms the
backends' inline guard already makes -- each tests its access's own
alignment -- and only the doubleword's two word accesses need.
`fuzz-ppc-jit`, five minutes: 72,116 inputs, 65,194 compared, no
divergence. On the F746 spedsp passes all 969 checks under the JIT
(Thumb-2) with no helper translation, and interpreted.

### The halfword lanes as DSP operations

A halfword multiply-accumulate lane was the IR's general arithmetic:
each halfword taken out (`SARI` or `SEXT16`), a `MUL`, for the fractional
forms a doubling and a compare against its one overflow, and a signed
saturating add of eleven operations -- about twenty for a lane of
`evmhossfaaw`. The IR has three operations for it now (2026-12-04,
`emu_ir.h`): `SMUL16`, a signed halfword of each operand -- top or bottom
by the aux -- and the 32-bit product, and `QADD` and `QSUB`, a signed sum
or difference saturated to a word. Thumb-2 has each as one instruction
(`SMUL<x><y>`, `QADD`, `QSUB`), x86-64 as a sign extension and `imul`,
or an `add` or `sub` and a `cmovo` towards the first operand's sign
([backend/thumb2.md](../backend/thumb2.md#the-dsp-operations-in-the-ir),
[backend/x86_64.md](../backend/x86_64.md#the-dsp-operations-imul-and-cmovo)).
The lanes ask for them (`emu_ir_can_lower`) and keep the old sequences
where a backend says no:

- the signed product, one `SMUL16` (`mh_prod`): both operands' top
  halves for the even forms, bottoms for the odd -- the guarded forms'
  product too (`lower_ev_mhg`);
- the fractional doubling, `QADD p, p`, whose one saturation is -32768
  squared, `0x4000_0000` before it: the overflow is a compare against
  that;
- a signed saturating accumulate, `QADD` or `QSUB`, and its overflow
  where the saturated result is not the modulo one -- a wrapped sum
  always has the other sign from the bound it saturates to (`acc_word`,
  which the word accumulates share).

`evmhossfaaw`'s lane is eight operations: the product, the constant and
its compare, the doubling, the modulo and the saturated sums, the
compare between them and the overflow's OR. The unsigned saturating
forms keep theirs: the M7 has no 32-bit unsigned saturating add.

**How it is checked.** `test_lower_dsp_ops` holds both edges of each
saturation, a sum short of one, and the four halfword pairings on
halves of both signs, -32768 squared among them; `cmovno` for `cmovo`
fails four of its checks, `shr` for a top half's `sar` two. fuzz-ir
draws the three on the bytes 253-255 of its kind byte, so no older input
builds another block -- its nine regressions are the same, block for
block -- and ran 508,256 inputs against the reference in five minutes;
4,230 of its corpus's 20,051 inputs build one (6,617 `SMUL16`, 2,256
`QADD`, 1,130 `QSUB`), and those replayed through the Thumb-2 lowering on
the F746 (`ir-board.sh`) differ in nothing. `t2-check-encodings` holds
`QADD`, `QSUB` and the mixed `SMUL<x><y>`s to the assembler. In the
frontend, a lane's overflow compare reversed fails spedsp and spebench
on both backends and the model, the fractional overflow's constant left
at its old value the model, the even forms given a bottom half all five.
`fuzz-ppc-jit` three minutes, 42,113 inputs, no divergence; ctest
154/154.

**On the F746** under the JIT, against 01d9402: spebench, whose kernel
is `evmhessfaaw` and `evmhossfaaw`, 21.11 to 20.44 host cycles an
instruction (-3.2%), spedsp, whose halfword forms are the guarded ones,
19.09 to 18.71 (-2.0%); retired counts the same, the code smaller
(45,516 to 45,348 and 64,336 to 64,052 bytes), every check passing, no
`unkept`. The lanes are a small part of each kernel's loop beside its
loads and stores. Code that runs no SPE, at two layouts: PowerPC
CoreMark under the JIT 9.66 to 9.63 (-0.31%), interpreted 113.50
unchanged, RV32's under the JIT 8.43 and 8.42 to 8.42; retired counts and
CRCs the same.

### What the SPE cost the code that runs none of it

On the F746 against
4ef7412, and how each part came back -- three placements, none of them
in what the SPE executes:

| PowerPC CoreMark, pad 0 / 64 | interpreted | under the JIT |
|---|---|---|
| 4ef7412 | 113.07 / 112.92 | 9.63 / 9.63 |
| 57768b2, the SPE | 116.27 / 116.27 (**+2.8% / +3.0%**) | 9.65 / 9.66 |
| eefc355, its cases out of the switch, the FP helpers inline | 115.20 / 115.21 | 9.68 / 9.67 |
| the interpreters' helpers first in ITCM | **113.41 / 113.44** | 9.65 / 9.65 |

1. **A case in the hot switch** -- an MSR test, an out-of-line call and
   its result -- reorganised all of `ppc_run`, 860 bytes more of it in
   ITCM. `ev*`, `evfs*` and the placeholder go through the default into
   one cold `exec_rare` now, and `ppc_run` is smaller than before.
2. **A second caller of the FP unit's helpers**: `ppc_fpu_vexec` made LTO
   keep `mul_exact`, `div_exact`, `op_sqrt` and the half conversions out
   of line, in flash, and `ppc_fpu_exec` in ITCM shrank from 2,492 bytes
   to 1,224. They are `EMU_ALWAYS_INLINE`; SoftFloat's `f64_sqrt` alone is
   a call now (Whetstone under the JIT 24.80 to 24.98, +0.7%).
3. **The order of ITCM**: the 1.9% left followed the change through
   every `EMU_LAYOUT_PAD_ITCM` from 0 to 64 and not `.bss` at all (the
   base flat at pads 0, 136 and 272). A PC profile put the extra samples
   at `ppc_load`'s entry, its code byte for byte the same: LTO had put
   `ppc_run` in front of `ppc_load` and `ppc_store`, and a uniform pad
   cannot move one past the other. `EMU_INTERP_HELPER` is a sub-section
   the F746 places first (`.itcm.0helper`): interpreted -1.55%, the JIT
   -0.2-0.3%, RV32 unmoved, ARMv7-M's JIT -0.2-0.3%, G4MH's +0.17%, every
   retired count and CRC the same.

What is left, 0.3% interpreted and 0.2% under the JIT, is not chased.

**46 deliberate defects** -- in `ppc_spe.c` (saturation bounds and
directions, OVH and the summaries, the accumulator written or not, the
fractional shift, the little-endian swaps, the refused doubleword, the
alignment width, ESR[SPE], brinc's mask), the decoder's table (a
reserved field, the immediate's field, a load's scale, evsel's crfS) and
the interpreter's gate (brinc's exemption) -- are each found, by
`spe.py`, `test_ppc.c` or `check.py`. Three were not at first, and each
was a relation the generator lacked, not a value: an unsigned saturating
difference of exactly -1, where `v < 0` and `v < -1` differ; a zero over
zero, which `>= 0` sends to 0x7FFFFFFF; and `0x80000000 / -1` -- the
very relation `cases.py`'s docstring names, and not carried into the
file built on it. Each is put in on purpose now, and the three rerun are
found; the last by the runner itself dying, since a mutant that lets it
reach C's division traps the host.

### SPE 2.1, the e200z760n3's

`-DPPC_SPE2=ON`, off by default: `ppc_spe2.c` adds 792 encodings, 784
mnemonics, to SPE 1.1's, and changes two rules of the ones there were.
Off, none of it is built.

**Two documents, and neither is enough.** Chapter 6 of the e200z760n3's
manual has tables of a line each: which instructions there are, which
write ACC, the addressing modes, what is misaligned. What each computes is
in the *SPE2 Programming Interface Manual* alone (`docs/nxp/SPE2PIM.pdf`,
PIM), a page of pseudo-code an instruction. Neither prints an encoding;
those are binutils' (`as -mspe2`, `objdump -M spe,spe2`), asked and not
copied. **No e200 has been asked anything**: the manuals are the only
authority, here as everywhere in this frontend.

**A row, not a function.** An instruction is a line of `ppc_spe2.def`:
its word, one of 27 families, and the family's parameters -- the 326
products are two families, which lanes meet which, signed or not,
fractional, saturating, rounded, guarded, and what is accumulated. The
decoder finds the row, and the backends hand the row and three register
numbers to `ppc_spe2_exec`.

What changes for SPE 1.1's:

- **Alignment** (6.2.10.2). Only `evldd`, `evldw`, `evldh` and their
  stores, with `x`, `u` and `ux`, fault, and **off a word**, where SPE
  1.1's core wants each access's whole width; everything else is made
  wherever it is. A doubleword off its own boundary is two words, and
  what the second refuses is refused before the first is stored.
- **SPEFSCR[RM]** (6.2.4) rounds the fractional results that round, but
  for `evmhssfr`, `evmwhssfr` and `evrnd*`, which keep their own.

**The modify forms** (`evldhmx`, `evstdhmx` ...) take rA's upper word for
a control word: plain, circular (mode 8: rB a doubleword's, the length a
multiple of 8 -- or an alignment interrupt) and bit-reversed (mode 10). The
other modes are reserved, and a program interrupt with ESR[PUO], nothing
done.

**Where the two disagree, or a page with itself**: `evaddhx` is the PIM's
page and not table 6-3 of the core's manual; the shifts of bytes keep
four bits of their count, as their pseudo-code has it, where the prose
says five; the forms that write rA back with rA = 0 are illegal, as each
page's pseudo-code raises; and the instructions that only the PIM has
(`evpopcntb` ...) are there. 143 pages' pseudo-code does not say what
their prose and figures do -- a word's bits for a halfword's result, one
product added twice and another left out, a doubleword written as `0:31`
-- and each correction is in `spe2pim.py`'s `ERRATA` with its reason.

#### How it is held

- **`spe2.py` runs the manual.** `spe2pim.py` reads the pseudo-code out
  of the PDF, subscripts and indents by their place on the page, and
  executes it: 934 instructions, SPE 1.1's among them. So the reference
  is the vendor's text and not a second reading by who wrote the first,
  which is all `spe.py` can be. Ctest `ppc-spe2-manual`; both encodings,
  and a little-endian page.
- **`spe2enc.py`** asks 589,824 words of `ppc-dis` and of objdump:
  228,130 are SPE 2.1's by both, with the same operands; 10,064 that
  objdump names are reserved or not this core's, and 1,953 are the illegal
  forms. It found `evsubfaddwxss` missing,
  which `spe2.py` had left out by name.
- **`spe2dsp`** (`tests/guest/ppc/spe2dsp.c`): nine kernels against C -- a
  FIR over a circular buffer, a sum of absolute differences, a complex
  multiply, a byte swap by `evperm`, a search, a bit-reversed copy -- then
  the refused modes, and each doubleword form at every offset and at each
  byte short of the RAM's end. 15,919 checks, both backends.
- **`fuzz.sh ppc-spe2`**: programs that are seven eighths SPE 2.1.
  132,957 inputs before the lowering and 235,791 after it, no divergence.
- **Mutants.** 1,901 of `ppc_spe2.c`: 1,546 caught by the tools, 223 by
  the unit tests, 9 that never ended, 8 that did not compile, 115 alive.
  Those named what the draws lacked, `INT64_MIN / -1` once more, and 94
  are left: loops a lane past the last, the width of an operand no form
  uses, bits shifted out. 104 of the lowering: 22 left.

#### Under the JIT, and what it costs

The doubleword loads and stores are two words of IR, the plain, indexed and
updating forms; `evldb` at an odd address is read from the memory itself.
**All the arithmetic is a call**, decoded at translation, so a loop of it is
worth 3.4 times the interpreter, where SPE 1.1's spedsp is 10.7.

| F746, host cycles an instruction | interpreted | JIT |
|---|---|---|
| spe2dsp, 1,000 iterations, every form a call | 413.78 | 263.84 |
| the same, the doubleword accesses in IR | | 118.67 |
| **spe2dsp with the checks at the RAM's end, 3.86M instructions** | **374.41** (6.59 s) | **109.57** (1.93 s) |
| spedsp, SPE 1.1's, `PPC_SPE2` off | | 18.28 |
| the same, on: no doubleword boundary to ask | | 16.04 |
| CoreMark, off, against the commit before all this | 117.70 to 117.66 | 9.83 to 9.83 |
| CoreMark, on | 115.81 | 9.81 |

On the host 66% of what is left of spe2dsp is `ppc_spe2_exec`: `evsetgtbu.`,
`evsad4ubaaw`, two dot products and `evldhmx` are 454,040 of its calls. They could be
IR as SPE 1.1's are; no guest here asks for it. The option is 31 KB of
firmware (spedsp's, 210,576 bytes to 241,300).

## The JIT

`--jit` selects `ppc_backend_jit`, built from `ppc_ir.c` through the
shared IR pipeline ([../jit/README.md](../jit/README.md)). **A block
stops before a pc another block begins at, or did until it was evicted**
(`emu_jit_entry_known`): a third of what CoreMark translated at 96 KB
was a copy of code already in the buffer, and with the stop CoreMark x200
translates 412 blocks where it translated 4,780, compacts twice where it
compacted 40, and runs 35% faster on the F746
([../backend/thumb2.md](../backend/thumb2.md#what-a-block-shares-with-the-blocks-already-there)).
Three outcomes per instruction, counted in the run's report:

```
-- ppc translator (per instruction translated) --
  lowered  4993  helper 5  declined 56
  helper   TW:5
  declined MTSPR:50 SC:2 RFI:2 MFSPR:2
```

- **lowered** to IR;
- **helper**: `ppc_exec`, called from inside the block, which keeps the
  block whole — the multiple moves, the reservations, `tw`, `dcbz` and a
  handful of carrying forms; the FP unit's instructions go to
  `ppc_ir_efs`, which calls the unit with the fields already decoded
  ([above](#what-uses-it-and-what-it-costs));
- **declined**: the block ends and the interpreter runs it from the
  dispatcher. A short list and a deliberate one — whatever changes MSR
  (`mtmsr`, `wrtee`, the `rfi` family), takes an interrupt on purpose
  (`sc`, an illegal encoding), reads or writes an SPR other than LR, CTR
  and XER, waits, changes the TLB, or says code moved (`icbi`). That
  makes the interpreter the single place those happen. On the identity
  map the context is the encoding and nothing else; under a programmed
  TLB it carries what the code was fetched under too, and a TLB write
  retires what it mapped -- see the MMU section.

CR and XER are guest registers, and an instruction that writes a CR
field or XER[CA] says so in IR — compares, shifts and an insert; nothing
is lazy. The ARMv7-M frontend built the lazy alternative first and
measured it at under 4%.

**Byte order.** The window a backend may access directly is bytes on a
little-endian host, so an IR `LOAD` here means *the bytes as the host
reads them* and the translator follows each with a byte swap — except
`lwbrx` and its relatives, whose whole meaning is that there is none.
The two functions a backend calls outside the window keep the same
contract by swapping what the bus gave them. One rule on both paths.

**What the swaps cost, and what removing them would win** (measured
2026-11-29). The profile gives byte swaps 8.6% of PowerPC CoreMark's
translated time on the F746, the one large item in it. Emitting every
`rev` and `rev16` three times (`wip/ppc-swap-cost`, an experiment, not
for merging) made CoreMark under the JIT **7.89% slower** at two
layouts, the retired count and CRC unchanged: two more swaps on each of
its 2.43M swapped accesses, so one swap on an access is about 3.9% of
the run. The only way to drop them is RAM kept in the host's order for
aligned words -- a word at its own address, a halfword at `a ^ 2`, a
byte at `a ^ 3`, a misaligned access split -- and the access mix decides
what that is worth. Interpreted with `-DEMU_PAIR_STATS=ON`, CoreMark's
12.17M instructions make about 1.65M word accesses (`lwz`, `stw` and
their update forms), 0.78M halfword (`lha`, `lhau`, `lhz`, `sth`,
`lhzx`) and 0.37M byte. Host-order words would take the words' `rev`
away (about -2.7%), trade the halfwords' `rev16` for an address `eor`
(about nothing) and give every byte access an `eor` it does not pay now
(about +0.6%): **some 2% on CoreMark under the JIT at best**, if an `eor`
costs what a `rev` does. Against that it changes the bus's RAM path and
the image loader, gdb's memory access, both JITs' inlined accesses and
their slow helpers, the interpreter's loads and stores and VLE's
halfword fetch, the little-endian pages (where a swap would be needed
again), the reservations and `lmw`/`stmw`, the SPE's doubleword
accesses, and every misaligned path, which is where an emulator's
subtle bugs have lived. **Not built.**

**The swaps that cancel in the IR, counted** (2026-11-29). A runner
built `-DEMU_JIT_LOOP_CENSUS=ON` classifies every live swap on the
block the passes leave and counts it each time it runs, on x86-64
(`scripts/loop-census.py` prints them): `const`, its operand computed
from constants alone -- a store of `li`, swapped at translation;
`pair`, a swap of a swap of the same width -- a word loaded and stored
back, which cancel; `cancel`, read only by equality compares and
bitwise operations against constants; `put`, the same but written to a
guest register too, which only a liveness across blocks could remove;
`need`, the rest. The instrument's check is
`tests/ppc-check/swap-census.s`, whose counts are known from its
construction; its first run read a `li` store as `need`, because `li`
is CONST 0 and an ADDI and nothing folds the two.

| guest, under the JIT | swaps run | an instruction | const | pair | cancel | put | need |
|---|---|---|---|---|---|---|---|
| CoreMark (12.17M) | 2,016,576 | 0.166 | 734 | 3,028 | 0 | 78,584 | 1,934,230 |
| Dhrystone (11.53M) | 1,572,306 | 0.136 | 100,013 | 320,003 | 0 | 542,629 | 609,661 |
| crypto (2.42M) | 150,809 | 0.062 | 1,623 | 404 | 0 | 14,722 | 134,060 |

CoreMark's 2.02M against the 2.43M accesses above: the 16-bit
elements its matrix kernel reads are swapped inside the kernel, not
in IR. **A fold within the block is worth nothing on CoreMark** --
0.19% of its swaps, about 0.01% of the run at 3.9% for all of them --
and nothing at all reads a loaded value only for equality: PowerPC's
compare writes the whole CR field, LT and GT from an ordered compare.
**Dhrystone is the exception**: its record copies are 26.7% of its
swaps as `const` and `pair`, which a fold would take -- about 0.7% of
its run if a swap costs there what it does in CoreMark, an estimate
and not a measurement -- and `put` another 34.5%.

**The fold is built since 2026-12-24** (`pass_fuse`): a swap of the same
swap is the value, a swap of a constant is the constant, and who read the
swap reads what it stands for. `test_swap_undone_folded` holds which pairs
cancel -- a halfword's swap clears the top half, so two of them are not a
move of a value that had one -- and fuzz-ir found the mutant that folds any
two swaps. On the host Dhrystone takes 0.8% fewer instructions and `spedsp`
1.2%; on the F746 Dhrystone is 10.77 for 10.82 cycles an instruction, 10.77
for 10.80 with the layout moved by 64 bytes, and CoreMark 9.84 for 9.80,
RV32's 8.01 for 8.01. So the estimate of 0.7% was 0.3 to 0.5, and it is kept
for being less code.

**What is left is not worth its price**: the two other ideas costed above --
RAM in the host's order, some 2% at best -- and in
[thumb2.md](../backend/thumb2.md#by-mnemonic-powerpc-and-g4mh), a guard
shared by the accesses on one base, 1.3% at most. The interpreter's 0.6 to
1.0% for the CR as fields stays too: it is the M7's alone, callgrind counting
fewer instructions, and decoding the field's offset and shift once made it
slower (`wip/ppc-bc-decoded-field`).

### What it is worth

x86-64 host at ce02bd0, `Release`, medians of three, same retired
counts and checksums on both backends:

| guest | instructions | interpreter | JIT | |
|---|---|---|---|---|
| CoreMark, 600 iterations | 182,243,221 | 3.76 s | 0.58 s | 6.5x |
| crypto (AES-128, SHA-256) | 2,422,217 | 62 ms | 18 ms | 3.4x |

The runner's start-up is 6-7 ms, which is most of crypto's JIT row --
less it, about 5x. CoreMark used to be quoted at 40 iterations, 12M
instructions and 43 ms, where start-up was a sixth of the figure; it
shares `ARMV7M_COREMARK_ITERATIONS` with the ARMv7-M guest.

On the Nucleo-F746ZG it depends on whether the translated working set
fits the code cache. Host cycles per guest instruction at ce02bd0, with
the number of translations the run needed (CoreMark at 40 iterations,
`crcfinal 0x65c5` and validated in every row):

| | CoreMark | crypto |
|---|---|---|
| interpreter | **212.29** | **282.49** |
| JIT, 32 KB | 263.95 (35,487) | 336.76 (10,559) |
| JIT, 64 KB | 148.35 (18,688) | 29.57 (362) |
| JIT, 96 KB (the default) | **53.63** (5,077) | **29.14** (347) |

**At the 96 KB default the JIT is 4.0x the interpreter on CoreMark and
9.7x on crypto; at 64 KB, 1.4x and 9.6x.** A PowerPC firmware takes
96 KB for that, where an RV32 one, whose CoreMark is as fast at 64 KB
as at 96, takes 64 and gives its guest the 32 KiB. At 32 KB the JIT is 1.24x and 1.19x *slower* than
interpreting, where it was 1.5x and 2.9x when 32 KB was the default.
Crypto fits from 64 KB. CoreMark is still being evicted at 96 KB, with
97,524 of 98,304 bytes in use. The
interpreter's crypto figure is 282.49 where it was 243.4, and this page
has not apportioned that; [On the F746](#on-the-f746) records crypto
moving 12% with nothing but where `.bss` lands.

This is not a PowerPC result — RV32 CoreMark loses to its interpreter at
32 KB on the same board too ([../jit/tuning.md](../jit/tuning.md)) — but
PowerPC's guests translate to more code: about 70 bytes per guest
instruction on x86-64, a quarter to a half of it memory accesses and
much of the rest condition-register arithmetic.

**A compare and its branch** (2026-11-18): a CR field is
one three-way compare, `EMU_IR_CMP3`, where the host lowers it (both
do; `2 << (lt + ne)` otherwise, two compares where it was three, 8.9%
more on the F746) -- and a `bc` on LT,
GT or EQ of a field a compare set, with no CR write or helper since,
compares the compare's operands rather than extracting the bit
(`put_cmp`, `crbit_cmp`; a seed, `cr-written-before-branch.S`, puts a
second write of the field between them, which a mutant skipping the
check needed to be found). CoreMark on the F746 2.9% faster
([../backend/thumb2.md](../backend/thumb2.md#then-the-flags)).

**CR as its eight fields** (2026-11-20): `crf[8]`, one word a field
holding its four bits, where CR was one word -- "splitting it would make
the common case cheap and the architectural case a reassembly", the old
comment said, and the common case was the cost. A translated `cmpw`
read CR, cleared the field, merged the new one and stored it back --
four of its thirteen host instructions on the F746
([../backend/thumb2.md](../backend/thumb2.md#by-mnemonic-powerpc-and-g4mh));
now it stores the field. The architectural word is `ppc_cr_get` and
`ppc_cr_set`, for mfcr, mtcrf, gdb, the register dump and the
multiple-volatile load and store; a `bc` reads its field and shifts.
And the branch's check for a write since its compare names that field,
not all of CR. CoreMark on the F746 under the JIT **6.2% / 6.4% faster**
(11.44 to 10.73, 11.45 to 10.72).

The interpreter pays a little: a `bc` indexes its field and shifts where
it shifted one word. First 2.8-3.3% slower, at five layouts (flash 0,
64 and 1,588, ITCM 1 KB and 2.5 KB) -- code, not layout -- because the
pack and unpack for mfcr, mtcrf and the multiple-volatile forms had been
inlined into the loop in ITCM, 256 bytes of it; out of line
(`cr_word`, `cr_word_set`) it is **0.6% / 1.0% slower** (112.09 to
113.18, 112.29 to 112.96), the loop 128 bytes larger. Not more work:
callgrind counts 0.52% fewer host instructions for it on x86-64 (and
8.56% fewer under the JIT). Decoding the field's offset and shift once,
into the `sh` and `mb` a branch does not use, made the loop 48 bytes
smaller and the interpreter **0.4-0.5% slower still**
(`wip/ppc-bc-decoded-field`): what the M7 charges is not the
arithmetic.

**XER[SO] as part of the context** (2026-11-22): a compare's field
carries SO, which a translated `cmpw` loaded from XER, shifted down
and ORed in -- with the XER value spilled to the frame on the way, four
of its thirteen host instructions on the F746. SO is sticky and set by
nothing a compiler emits for C: an OE=1 instruction (`addo`, `divwo`,
...) or `mtxer`, neither of which occurs in CoreMark. So whether it is
set is in the context (`PPC_CTX_SO`, `ppc_cpu_ctx`), and a block built
with it clear takes SO as the constant 0 (`so01`) and ends before
either writer (`sets_so`): the dispatcher's interpreter runs it and
derives the context again after it, as after every fallback. The flag
is read from the context the block is keyed on, never from XER -- a
context still saying "set" after mtxer cleared SO is slow, not wrong,
because its blocks read XER, but a block built clear under it would be.
The seed `so-under-a-clear-block.S` runs one block with SO clear and
then set, and each writer with a compare after it in its block; three
mutants -- SO out of the context, mtxer kept in the block, an o-form
kept in it -- each fail it on its first run. CoreMark on the F746
under the JIT **3.56% / 3.37% faster** (10.68 to 10.30, 10.67 to
10.31; retired count, CRC and validation unchanged).

**Its chains bounded by its next timer** (2026-11-28). A chain past the
loop cap goes on to an outer limit in translated code
([../jit/README.md](../jit/README.md#the-loop-cap-checked-in-translated-code-emu_jit_cap_state)),
and PowerPC's count hook is where the decrementer and the SoC's timers
fire, so the limit is also `ppc_jit_count_horizon`: the cycles left
before `ppc_cpu_clock_until` says the hook must sync. A device that
moves the deadline mid-block already sets the interrupt flag
(`ppc_cpu_soc_changed`), which ends the chain at its next check.
Without the horizon, the watchdog fired late enough for
`guest-ppc-swt-jit` to fail. CoreMark on the F746 **6.0% / 5.9%
faster** (10.24 to 9.63), 49,163 block entries on the host where there
were 105,165.

### What it still interprets

`-DEMU_PAIR_STATS=ON` counts executed instructions by kind and adjacent
pairs, on the interpreter -- and under `--jit` that is exactly the set
the translator handed back. `ppc_pairstats.c` is the table that reads an
e200 encoding for it, over `ppc_decode` and per semantic class, so the
16-bit VLE forms land on the same register roles as the Book E ones.
x86-64 JIT:

| guest | retired | interpreted | what |
|---|---|---|---|
| CoreMark | 12,170,464 | 2,462 | `mtspr` 1,240, `rfi` 1,215: the decrementer's interrupt |
| crypto | 2,422,217 | 514 | the same two |
| sys | 15,209 | 2,194 | `mfspr` 1,687 -- the SPRs under test |
| mmu | 25,427 | 4,496 | **everything after the TLB is programmed** |

The last row was the JIT standing aside from the first `tlbwe`, which it
no longer does -- see [the MMU](#the-mmu). Interpreted, CoreMark's adjacent pairs are
26.1% data dependent (6.7% with a dead intermediate) and 2.6% address
generation feeding an access, which is RV32's shape.

**Blocks are capped at 16 instructions on a microcontroller and 64 on a
host**, and that was measured rather than argued: while the cache is
thrashing a long block is the expensive one to lose. At 32 KB the
shorter cap took crypto from 1,567 cycles per instruction to 716 and
CoreMark from 393 to 335; where the working set fits (crypto at 96 KB)
it costs 6.6%. The table is in `ppc_ir.c`.

## Guests

`tests/guest/ppc/`. One is assembly and VLE; the rest are C and Book E,
because **GCC has no VLE code generator** (`-mvle` is rejected by
Debian's `powerpc-linux-gnu-gcc`) while the assembler and `objdump`
handle VLE fine. They are built `-m32 -mbig-endian -mcpu=8540
-msoft-float` and linked without a C library.

A guest that wants one links picolibc and LLVM compiler-rt's builtins,
which `scripts/ppc-build-runtime.sh` fetches and builds -- the cross
compiler ships no 32-bit `libgcc`, and neither library is GPL. DOOM is
the first such guest, and the first big-endian target its port has had
([games.md](../games.md#doom-on-powerpc)); Quake is the second, and the
first compiled with clang so that its `float` uses this core's FPU.
Dhrystone and Whetstone are the ones in this tree: a configure builds
them when `PPC_RUNTIME` (default `build/ppc-runtime`) holds a runtime,
and says it skipped them when it does not.

| Image | Purpose |
|---|---|
| `isatest.bin` | hand-written **VLE**: the 16-bit forms, the `e_` immediates, the multiple moves, a VLE-only illegal encoding. Exit status is its failure count, and it must print `PPC-ISATEST-END` |
| `ppc-alu` | compiled C against values from Python's integers (`alu_want.py`): the forms a compiler reaches for unasked — `addc`/`adde` chains, `srawi`+`addze`, `rlwinm`/`rlwimi`, `isel`, update forms, `lmw`/`stmw`, `bctr` through a jump table |
| `ppc-sys` | the system level, 184 checks with the manual's section beside each: interrupts, privilege, SPRs, reservations, the timers, `wait`, both FP interrupts |
| `ppc-mmu` | the MMU, 239 checks: the TLB programmed as an MPC57xx start-up does, then translation, address spaces, PIDs, permissions, every TLB interrupt and the MAS registers it leaves, per-page VLE and byte order, invalidation, and the JIT's `jit-` cases |
| `ppc-smp`, `ppc-smp-vle` | the second core, 42 checks: held at reset and released only by the SSCM's key sequence, PIR, atomics and reservations between the cores, a TLB each for data and code, code one core rewrites and the other runs, a second sequence ignored; and, built again, a start in VLE. Run nine ways by ctest |
| `ppc-intc` | the INTC and the STM under a core, 49 checks: the access rules, the counter against the processor clock, a match taken through a software-vector handler and a C ISR, preemption and the LIFO both ways round, CPR masking and equal priorities, the hardware vector from a page of its own, and a `wait` only the STM can end |
| `ppc-swt` | the watchdog under a core, 14 checks and then the reset it ends in: the locks and access rules, servicing in time, the initial timeout's interrupt, a `wait` only the watchdog can end, SWT_CO -- and the second timeout, which must stop the run at once |
| `ppc-coremark-tlbmiss` | CoreMark with the TLB filled on demand by a miss handler in `crt0.S`, two refill entries for a working set of five pages: 26,652 `tlbwe` in a run |
| `ppc-park` | a `wait` nothing may end: the run must stop there, and the line after it must not print |
| `ppc-efpu2` | **compiled by clang for the FP unit**, the only guest that is: the four operations and three compares over every pair of 22 values chosen for EFPU2's defaults and the fast path's edges, conversions both ways, a polynomial, and the sticky bits -- 2,475 checks against `efpu.py`'s model, through `efpu2_want.py`. Built where a clang can emit EFPU2, skipped with a message where none can |
| `ppc-spe2dsp` | nine kernels in SPE 2.1 and its refusals, 15,919 checks; built with `-DPPC_SPE2=ON` ([above](#how-it-is-held)) |
| `ppc-coremark`, `ppc-crypto` | the shared benchmarks |
| `ppc-dhrystone` | Dhrystone 2.1 by GCC, its report's doubles compiler-rt's: 577 instructions a run, where RV32 takes 472 and ARMv7-M 453 (retired over runs). The time base counts instructions, so "microseconds" are instructions and the figure is the same on both backends |
| `ppc-whetstone` | Whetstone 1.2 by clang for the FPU, against the EFPU2 picolibc: 8,371,269 instructions at LOOP 100, where RV32 with F takes 10,665,816. `ppc-whetstone-digest` is LOOP 10 with the per-module reports |

Every compiled guest links `crt0.S`, which **installs a vector table
that reports**: an interrupt the guest does not expect prints its IVOR,
address and syndrome and exits 99. It also sets the decrementer ticking
every 10,007 instructions, so an interrupt lands in the middle of
compiled code thousands of times a run and the benchmark's own checksum
has to survive it, on both backends.

```sh
./build/ppc/emu-host --load 0x80000000 --max-insn 2000000 \
    build/ppc/tests/guest/ppc/isatest.bin
```

**`--load 0x80000000` is not optional for the flat image, and leaving
it off fails quietly**: loaded at the default it runs, reads every
string from memory that holds none, and exits 0. And mind the path:
`build/*/guest/isatest.bin` is the *RV32* self-test, which this frontend
will execute without complaint.

## How it is checked

| instrument | what it is held against |
|---|---|
| `check.py` | binutils: every encoding, both directions |
| `cases.py` | a Python model on unbounded integers, the interpreter and the JIT, three ways |
| `spe.py` | the SPE APU 1.1 against a model in its pages' RTL, the interpreter and the JIT |
| `spe2.py` | SPE 2.1 against its manual's pseudo-code, read from the PDF and executed, the interpreter and the JIT |
| `spe2enc.py` | binutils: which words are SPE 2.1's, and their operands |
| `efpu.py` | exact rational arithmetic, scalar and vector |
| `ppc-alu` | Python's integers, through a compiler |
| `ppc-sys` | the manual, section by section |
| `ppc-mmu` | chapter 10 and tables 7-13 to 7-24, and memory the guest wrote itself |
| `ppc-coremark`, `ppc-crypto` | their own checksums — CoreMark's CRCs, FIPS vectors — identical across backends and to RV32's |
| `whetstone-digest-rv32-ppc` | RV32's F extension and its libm, to the four digits Whetstone prints |
| `tests/unit/test_ppc.c` | hand-assembled words |

`cases.py` generates instructions with their operands — a quarter from
a table of special values, because a random 32-bit number is almost
never where carry, overflow or a shift by 32 live — runs each image on
both backends, and requires the two outputs identical and equal to the
model. It also requires **block entries**: a JIT that declined
everything would agree with the interpreter perfectly. `ctest` runs
3,000 per encoding (`ppc-model-interp-jit`); 48,000 more across eight
seeds agree, as do 100,000 from an earlier tree.

**And a little-endian page, which nothing else asked.** Modes `bl` and
`vl` map the scratch buffer a second time at `9000 0000H` with
`MAS2[E]` set, and store and load through either mapping: every width,
the byte-reversed forms (which reverse whichever order their page has),
any byte offset, the reservation pairs (`lbarx`/`stbcx.`, `lharx`/
`sthcx.`, `lwarx`/`stwcx.`, aligned) and `stmw`/`lmw`, each word in its
page's order -- the e200z7 refuses load/store multiple only unaligned
(7.7.6). The model knows only which order each access reads its bytes
in. Each build ends with an access straddling the alias page's end into
a big-endian page: a DSI with ESR[BO] at it, and ST and VLEMI for VLE's
store (11.16.5). fuzz-ppc-tlb already holds nine load and store kinds
-- `lwz`, `lbz`, `lhz`, `lha`, `stw`, `stb`, `sth`, `lmw`, `stmw` -- on
little-endian data pages to its reference, the straddle included; what
these builds add is the byte-reversed and indexed forms, the
reservations and VLE's encodings there, deterministically and in ctest
-- and **code run from such a page**, which nothing ran: the Book E
build writes a routine onto it byte-reversed through the big-endian
mapping and calls it, since the core fetches a whole word in the page's
order. The routine's first word is chosen for its reversal: 0x38A3C338
is `addi 5,3,-15560` and reversed `addi 6,3,-23752`, a valid instruction
with another effect -- with `add` there, a JIT that forgot to swap
decoded an invalid word, declined it, and the interpreter it fell back
to got it right, so the mutant passed. A fifth build, `vf`, branches
VLE code to a page marked VLE *and* E: the core refuses it, an ISI at
the target with ESR[BO] and [VLEMI] (table 7-14; 2.4.6.1, "attempted
execution of a PowerPC VLE instruction"). Its first version branched to
the plain alias, which is Book E, and took a program interrupt for the
zero word there -- right, and not the question.
They agree with the manual, 3,000 cases a build, and six mutants -- the
swap on the aligned and the misaligned path, each way, and each
straddle's DSI -- are each found (the straddles only by the build that
probes them).

**Each instrument was itself tested, by breaking the thing it checks.**

| deliberate defects | caught |
|---|---|
| 44 in the translator and the interpreter, against `cases.py` | 44 |
| 46 in the SPE -- `ppc_spe.c`, its decode table, the MSR[SPE] gate -- against `spe.py`, `test_ppc.c` and `check.py` | 46, three only once `spe.py` put in the relations they need ([above](#the-signal-processing-extension)) |
| 1,901 in SPE 2.1 -- every line of `ppc_spe2.c`, by `mutate-file.py` -- against `spe2.py` and `test_ppc.c` | all but 94, which change nothing ([above](#how-it-is-held)) |
| 18 in EFPU2's vector half -- `ppc_fpu_vexec`, its decoding, the interpreter's case -- against `efpu.py`, `spe.py`, `test_ppc.c` and `check.py` | 18 |
| 9 in the little-endian page's path, against `cases.py`'s `bl`, `vl` and `vf` | 9, the JIT's fetch only once its wrong reading was a valid instruction |
| 30 in the FP unit, against `efpu.py` | 28; the other two change nothing observable |
| 22 in the system level, against `ppc-sys` | 21; the other wakes a `wait` with nothing pending |
| 37 in the MMU, the fetch path and the JIT's gate, against `ppc-mmu` | 37, after one was found surviving (below) |
| 8 in the SETPC rule of the shared optimiser, against the unit tests | 8 |

Several first passed everything, and the directed cases exist because
of them: a register equal to the immediate it is subtracted from (the
one input that tells a carry computed as `>=` from one computed as `>`),
`INT_MIN / -1`, a zero divisor, equal compares.

The mid-block faults in `ppc-sys` exist for the same reason. Every
fault it took was the first instruction of a stub, where a block starts
and the pc is right by construction — so a translator that recorded the
*block's* address for a fault passed all of it. It now takes a load, a
store and a trap two instructions in, and checks SRR0 and a register
the block wrote first.

## Firmware

```sh
cmake -B build/f746-ppc -DEMU_PLATFORM=stm32f746 \
      -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake \
      -DEMU_GUEST_ARCH_RV32=OFF -DEMU_GUEST_ARCH_PPC=ON -DEMU_NET=OFF \
      -DPPC_GUEST=alu
cmake --build build/f746-ppc --target flash
```

`PPC_GUEST` is `alu`, `sys`, `mmu`, `coremark` or `crypto`. The image is
embedded as a **stripped ELF**, not a binary, because the encoding is a
flag on its segment that a binary has nowhere to carry; stripped,
because the debug sections were four fifths of the file. The guests take
their stack from the loader rather than from the link script, since the
top of RAM is a megabyte on a host and a fifth of that here.

Run on the Nucleo-F746ZG, on both backends: `alu` 68 checks, `sys` 184,
`mmu` 150, CoreMark `crcfinal 0x65c5` and crypto `0x60ae7a25`, each with
the retired count the host gives — `mmu` with the same 4,496
instructions falling back under the JIT — and 600 generated cases, line for line
identical to the host under the Thumb-2 JIT.

That last run is what found a defect in the *shared* JIT framework: a
compaction caused by a buffer overflow unlinked no chained exits, and
the survivors were moved with jumps into evicted blocks. See
[../backend/thumb2.md](../backend/thumb2.md).

## Lessons, and how each was found

The first program this frontend ever ran found four defects that 353
passing unit checks had not, and the rest of the list has the same
shape: an instrument that could not see the thing it was pointed at.

**A mode flag whose only writer is a unit test is not a mode flag.**
`vle` defaulted to false and the sole assignment in the tree was a unit
test reaching into the struct, so the whole 16-bit half of the
interpreter was unreachable by any guest. Grep for the *writers*.

**Enumerate the slot, against the assembler.** Two groups had holes, and
in both the missing entries sat *between* implemented neighbours —
`se_cmpli` between `se_addi` and `se_subi`, `se_srawi` between `se_srwi`
and `se_slwi`. And `e_add2i.` is XO 0x11, not the 0x10 the group's start
suggests, so a guessed base shifts every entry by one.

**A two-bit field read as one bit aliases half the instructions onto the
other half.** `e_bc`'s BO32 selects true, false, `bdnz` and `bdz`; only
its low bit was read, so a counted loop never terminated.

**Adding a table entry must not replace its neighbour.** IVPR was
missing from the SPR table, and the edit that added it overwrote ESR's
slot. `mfspr rN, ESR` then raised an illegal instruction — inside the
interrupt handlers, which recursed. Found by `ppc-sys`, not by the test
that had wanted IVPR.

**A capability answer that defaults to "no" is a silent decline.**
x86-64's `emu_ir_can_lower` did not name the byte swaps, the leading-zero
count or the high multiplies, so the translator routed 165 of 1,332
instructions to the helper while every test passed. The stats line is
what showed it.

**An expectation written from the shape of a number will disagree with a
correct implementation.** `0xFFFFFF9C / 7` is `0x24924916`; the test said
`0x24924924`, a plausible repeating pattern.

**Give the guest a vector table on day one.** With IVPR and the IVORs
zero an interrupt vectors to address 0, the guest's own entry point, and
every defect presents as "runs to the instruction cap with no output".

**A test declared is not a test that can run.** `ctest` in a
PowerPC-only tree queued three RISC-V tests, gated on the guest *image*
existing rather than on the frontend being compiled in.

## Not done

- **Of the SPE under the JIT**, the `evfs*` are called and not lowered,
  and so is every load and store under a TLB, whose page may be of either
  byte order ([above](#the-spe-under-the-jit)); the halfword lanes'
  unsigned saturating forms keep their sequences. Of SPE 2.1's, all but
  the doubleword loads and stores ([above](#spe-21-the-e200z760n3s)).
- **The peripheral window is not inlined.** The other three's are
  little-endian, as the window is; here every access would be swapped, and
  no guest drives a board's peripherals.
- **Nothing has been compared with an e200.** Where the manual leaves a
  choice — a negative value converted to unsigned, for one — the code
  documents the choice it made, and the checker agreeing there is two
  readers of one sentence.
- **No VLE compiler**, so compiled code is Book E and VLE is covered by
  the decoder sweeps, the generated cases and hand-written assembly. An
  NXP S32DS or CodeWarrior build would do for VLE what CC-RH did for
  G4MH.
- **Only the STM and the SWT request through the INTC.** Its other
  300-odd sources are peripherals this model does not have; lockstep
  mode, where one set of the three serves both cores, is not modelled;
  the SWT reaches only its own core's INTC (above); STM_CR[FRZ] and
  SWT_CR's FRZ, STP and MAPn are held and do nothing.
- **A translated STM read is a chain behind**
  ([above](#the-interrupt-controller-and-the-system-timer)).
- **Dhrystone and Whetstone need a runtime from outside the build**,
  so a tree where `scripts/ppc-build-runtime.sh` has not been run skips
  them, and their ctest entries with them.
