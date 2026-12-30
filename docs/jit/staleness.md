# What a translated block bakes in

A translated block records decisions taken from guest state at the
moment it was built, and then outlives that state. Every such read is a
staleness bug until proven otherwise, and this page is the sweep.

The rule every translator here follows: **specialise, record what was
baked in, and make the block unreachable when it moves** — watching the
flag that *enabled* a decision is not the same as watching the decision.
Re-derive on the interpreter fallback rather than per dispatch; CoreMark
enters blocks 2.9M times a run.

There are two ways to make a block unreachable, and choosing the wrong
one is its own defect:

- **the context** — part of the block's identity. A block is only found
  under the context it was built for; blocks for every context coexist,
  and a change costs nothing.
- **the generation** — a change flushes the cache. For state whose
  change makes existing blocks *wrong for everyone*, not merely not
  applicable now.

## The sweep, for RV32

| read at translation | where it lives now | what went wrong first |
|---|---|---|
| privilege | context | a block built for M-mode found, by address, from U-mode |
| `satp` | context | — |
| `mstatus.FS` off-ness | context | unchecked for OP-FP, stale for loads and stores; then in the generation, flushing twice per Linux system call |
| `fcsr` frm, for `rm=dyn` | context | `RMM` silently rounded to nearest |
| the page mappings | generation (`vm_gen`), and per page through the framework's page index | watching `satp` alone would miss an edited PTE; a page fence retired one piece of a megapage and left the others' blocks runnable |
| the PMP configuration | generation (`pmp_gen`) | **permission bypass**: the flush watched a flag, not the configuration |
| whether accesses may be inlined | follows from the four above and both generations | an inlined store that ignored PMP |
| the privilege loads and stores are made at | context, bits 37:36 -- it names the data TLB table a block probes, and MPRV moves it apart from the privilege | latent: an M-mode block that inlined the window, entered again under MPRV |
| what a page allows, below M | not in the block at all: the data TLB, which the frontend clears itself | see [The data TLB](#the-data-tlb) |
| Sdtrig | `blocked`: nothing translated runs while a trigger is armed | — |
| whether the peripheral and image windows are inlined (`pt_armed`, `rom_armed`) | safe: each moves once, false to true, and flushes as it does; a reset clears them for the next guest | — |
| bus regions | safe: fixed before execution | — |
| the guest instruction bytes | safe: `FENCE.I` discards every translation, and until it the architecture lets a hart run what it had; `fuzz-rv32-jit` holds it to that ([fuzzing.md](../fuzzing.md#programs-that-rewrite-themselves)) | this row said a store into a translated page retires its blocks, which only ARMv7-M's does |

`rv_jit_ctx_key` builds the context — 64 bits, because satp and the
privilege fill 32 — and `rv_ir_gen_key` the generation, which is the sum
of two monotonic counters since only their changing matters. Both are
re-derived in `rv_jit_after_interp`; the context is also refreshed by
`rv_hart_trap`, because a trap is not always an instruction the
interpreter ran: a load faulting *inside* a block enters the handler
from translated code.

The PMP one was the worst. What a block bakes in is the *bounds* it was
checked against, but the flush compared `pmp_active` — a boolean.
Locking a second entry leaves that flag true while the assumption it
encodes stops holding, so a store to the newly protected region kept
taking the inlined path. The self-test's `pmp2-write-blocked` reported
`0xdeadbeef` where the guest had denied writes: not a slow path taken by
mistake, an access that should have faulted and did not. The counter is
on the CSR writes that alter an entry, and deliberately not on
`rv_pmp_refresh`, which also runs on every privilege change.

Every one of these was invisible to `riscv-tests` and `riscv-arch-test`
at the time, because neither then ran the JIT, and each needed a
hardware run with the fix reverted to demonstrate.

## The data TLB

Below M every load and store was a helper call -- about 190 host
instructions on sv32bench, `rv_pmp_check` alone a third of the run --
because the window is legal only while nothing can deny an access.
`src/frontend/rv32/rv_dtlb.c` caches, per page and per privilege, the
answer to "is an aligned access here a plain host access", and both
backends probe it inline; the interpreter's guarded path asks it too.

A block bakes in only *which* table, so this is the one place in the
JIT where staleness is the frontend's to prevent rather than the
block's. An entry answers three questions at once and is filled only
when all three are the same for the whole page:

| depends on | how it is kept right | the check that fails without it |
|---|---|---|
| the mapping | `rv_mmu_flush_page` and `rv_mmu_flush_tlb` clear it with the TLB it was built from | `dtlb-sfence-page`, `dtlb-asid1` |
| a megapage's other pieces | a fence naming an address in a region marked as translated through a megapage is a global flush, blocks included | `mega-sfence-load-traps`, `mega-sfence-fetch-traps` |
| the PTE's own bits, A and D included | the same: a changed PTE needs an SFENCE.VMA to be seen | `sv32-nod-store-traps` (write without D) |
| SUM | nothing to clear: a U page is never cached for S | `dtlb-nosum-traps` |
| MXR | nothing to clear: a page without R is never cached | `dtlb-nomxr-traps` |
| the privilege | a table each, U and S; the block's context names one | `dtlb-u-after-s`, `dtlb-s-after-u`, `dtlb-mprv-u` |
| the PMP configuration | every `pmpcfg` and `pmpaddr` write clears both tables | `dtlb-pmpcfg-traps`, `dtlb-pmpaddr-traps` |
| PMP over part of the page | not filled: the lowest entry touching the page must hold all of it | `dtlb-pmp-part-traps` |
| the region | RAM for stores, RAM or ROM for loads, the whole page, every width | `dtlb-rom-store-traps` |
| an LR/SC reservation | stores probe only while none is outstanding | `dtlb-sc-broken` |
| alignment | an entry vouches for aligned accesses only | `dtlb-split-value` |

**A megapage is cached a 4 KiB page at a time**, by the TLB, the data
TLB and the translated blocks alike, and an SFENCE.VMA naming an
address has to reach every entry holding that leaf -- all of its
pieces. Nothing records which pieces came from one megapage, so the
walk marks the 4 MiB region (`mega_regions`, a bit per VPN[1]) and a
page fence in a marked region is a global flush. The coarse answer
was measured before it was kept: on the initramfs boot the JIT flushes
were 3,026 with it and 3,026 without, the data TLB's 82 and 82, and
Yocto reached its prompt in 47.4 s against 48.0 -- Linux changes its
megapage leaves by range and by global flush, so no page fence in
either boot named a marked region. `mega-sfence-*` in isatest takes a
megapage away and fences a different piece of it; without the region
test both the load and the fetch succeed, and with the TLBs cleared
but not the blocks only the fetch does, under `--jit` alone.

**Fetch has a table of its own** (`h->itlb`), per the privilege the
hart *runs* at, caching less: the physical page a fetch goes to, once
the walk and PMP have allowed the whole page -- not a host pointer, so
the bus still reads the bytes. It is cleared by everything that clears
the data tables, and depends on nothing they exclude: execute is
decided by X, A and U alone, which SUM and MXR do not touch. The
interpreter's two calls for the walk and PMP became one that asks it
first, and the translator's per-halfword fetch asks it too; a page the
fill refuses is remembered in the entry's otherwise unused `write`
tag, or a guest whose code it cannot hold would ask on every
instruction.

| depends on | the check that fails without it |
|---|---|
| the mapping, by page fence | `ft-sfence-page` |
| the mapping, by global fence or satp | `sv32-exec-remapped`, `sv32-exec-nox-*`, `mega-sfence-fetch-*` |
| PMP's X over the page | `ft-pmp-denied-*` |
| PMP over part of the page | `ft-pmp-part-*` |
| the privilege | `ft-user-page-*` (U fills its table; S must not find it) |
| a second halfword in another page | `ft-straddle`, `ft-straddle-pmp-tval` |

**Where the table is consulted was decided on the board, and the first
two answers were wrong there.** Reading instructions through a host
pointer inside the interpreter's loop measured *free* by callgrind on
x86-64, and on the F746 cost M-mode CoreMark 21%: the hit path's
16-bit expansion was a third call site of `rv_decode_expand_c`, LTO
stopped inlining it into the loop, and every compressed instruction's
decode moved from ITCM to flash. Routing those through the loop's own
expansion, by labels into its decode, brought it to 7.7% with the loop
the same size and `.text` placement making no difference; moving the
whole guarded fetch out of line left 7%; reverting `rv_interp.c` alone
gave 102.34 against the parent's 102.28, which is what said it was the
loop's *shape*. The version kept changes what the loop calls and
nothing else: 102.15 on the board, CoreMark's host instructions
identical to two digits (64,973,853 against 64,973,851), an interpreted
Linux boot 10.28 s to 4.34, and the JIT's Yocto login 47.3 s to 43.6.
The in-loop reader was faster on that boot (3.5 s) and is the version
to try again if the host's interpreter ever matters more than the
boards'. A guest whose code the table cannot hold -- sv32bench, an
image smaller than a page -- pays 12% interpreted for the asking.

**SUM and MXR are the design decision.** Linux sets and clears SUM
around every copy to or from user memory, so an entry that depended on
it would have to be flushed thousands of times a second. Refusing to
cache what they decide keeps those copies on the slow path instead --
the kernel's copies, not its own data -- and leaves mstatus writes with
nothing to invalidate.

Every row was confirmed by breaking it: sixteen mutants, each failing a
check that names its rule, on the backend that can see it (the inline
alignment test, the store guard, the store-tag offset and the context
bits fail only under `--jit`). **Three survived the first version of
the test, and the fill was right each time**: the reservation case used
a global in a page holding a locked PMP entry, and the ROM case a
constant in the image's last page, which the ROM window covers only in
part. The fill refused both pages, correctly and silently, so the
checks ran the slow path whatever the probe did. A test of a cache has
to use an entry the cache will hold, and `-- dtlb -- fills` in the
stats line is what says it did.

frm, FS, the PMP configuration and satp share a property that makes the
whole scheme cheap: each changes only through a CSR write, and the
translator declines `SYSTEM`, so the interpreter fallback is the one
place any of them can move. That is a designed invariant, not an
omission — the single exception is *reads* of `time`, lowered because a
Linux boot executed `rdtime` 335 million times.

### The other frontends

| frontend | context | generation |
|---|---|---|
| G4MH | PSW.UM, and the PE; while the MPU is on, MPM, SPID and whether a guest asks, all three of which a hypervisor changes at every trap (2026-12-29, `test_spid_is_a_context`) | a write to the MPU that changes who may execute what -- an entry that gives execute permission before it or after, `MPIDn`, `MPCFG.HBE` (`g4mh_mpu_fetch_moved`, `test_what_discards`) -- a reset, virtualization turned on or off, on any PE (`g4mh_jit_gen`, one for all of them since each PE's own flushed at every switch once they differed) — both added when the answer to "can a cached block outlive the MPU's execute permission" turned out to be yes: the translator checked nothing, so code the MPU refuses to user mode ran from a block built in supervisor mode, or before the area lost its execute bit. The fetch is now checked per instruction at translation, in the mode the block is keyed on |
| ARMv7-M, ARMv8-M | Thumb, inside IT, Handler mode, privileged; whether the MPU is on and does not apply, HFNMIENA being clear at a negative priority (`ARMV7M_CTX_NOMPU`, 2026-12-25): a function a HardFault's handler had run was run by SVCall's, which has the same mode and privilege and which the MPU refuses it (`execprio.c`); on ARMv7-M whether the ETM is to be told of each branch (`ARMV7M_CTX_TRACED`, 2026-12-30); on ARMv8-M that a stack limit is set, on ARMv8.1-M LTPSIZE, an open VPT block and a live FP context, and with the Security Extension the state | any MPU register write, and any of the SAU; CCR's UNALIGN_TRP and DIV_0_TRP |
| PowerPC | the encoding (VLE or Book E); XER[SO] set or clear, a block built clear taking a compare's SO as 0 and ending before an OE=1 instruction or mtxer, the only writers of it (2026-11-22); under a programmed TLB, MSR[IS], MSR[PR], MSR[DS], PID0 and the core (`ppc_cpu_ctx`) | `ppc_jit_gen`, when a TLB write touches a page a block uses as its RAM window; a write retires the blocks whose code the entry mapped ([../frontend/ppc.md](../frontend/ppc.md#per-entry-invalidation)). Whatever else changes MSR or an SPR is declined |
| 68000 | nothing: a block is for the user and the supervisor alike, and asks S where it matters (`super_host`, MOVE USP) | the bus's map (`emu_bus_t::epoch`), which an ST's program changes by a register; the first code in RAM, since the blocks from before store there without asking |
| 68020, 68030 | the mode, S | the same, and whatever says where a page is: PMOVE, PFLUSH, PLOAD (`m68020_remapped`) |
| 68040 | the mode, and a user block's root, URP: another process is another program at the same addresses, and has its blocks still when it is back | the same for TC, SRP and the four registers that let through; and at PFLUSH, PTEST and a new URP, only if a page that some block was made of is not where it was. Every such page is asked for by a search that writes nothing (`m68040_still`), which is false where a real one would mark the page used (2026-12-27) |

**The 68000 has no instruction that says code changed**, so its bytes are
the one thing here a block does not get to keep: `m68k_code.c` marks the
words that translated code came from, and a store to one discards the
blocks of its page and stops the one that is running, if that is what made
it. An operand that is written over again and again is not baked in at all
([../frontend/m68k.md](../frontend/m68k.md#the-translator)). What makes it
sound is that no block may store by itself to a page that has a mark: the
page's entry in the table is taken back when a mark is made there, and in
the page before it when the mark is in the first bytes, since a long word
can start two bytes before a page's end.

## `mstatus.FS` and cached blocks

FS gates the whole extension: with it Off every FP instruction must raise
illegal-instruction, `fmv` included. The JIT decided that when it *translated*
a block, which is half a guard — a block built while FS was on stayed in the
cache and kept running after the guest turned the FPU off. A targeted test
confirmed it: three instructions that had to trap produced no traps at all.
OP-FP and the fused multiply-adds were not consulting FS in the first place.

Fixed the way `frm` is: FS off-ness is recorded when a block is built, and a
block is never entered under a different one. Both are re-derived on the
interpreter fallback, because a CSR write to `mstatus` is the only thing that
reaches Off — an FP operation only ever moves it away from Off. It is
*off-ness* that is tracked rather than the two-bit field, since most FP
operations move Initial or Clean to Dirty as a side effect.

**"Recorded" means part of the block's identity, not of its generation, and
the first version got that wrong.** FS off-ness and frm were in
`rv_ir_gen_key`, so a change *flushed the whole cache*. The argument that this
was cheap was that "trap entry and `mret` do not touch FS" — true of the
hardware and false of the guest: Linux clears `sstatus.FS` in its trap handler
on every entry to the kernel and restores it before `sret`, so every system
call and interrupt taken from a process that had used a float flipped FS off
and back on, and each flip flushed. Booting a root filesystem, 21,949 of
22,126 flushes were FS; the cache held a median of 438 blocks against ~7,000
while the kernel booted; boot did not reach a login prompt in fifteen minutes. Both now live in the high
word of `rv_jit_ctx_key` — the context had to widen to 64 bits for it, because
satp and the privilege fill 32 — and an FS flip costs nothing.
`test_jit_generation_key` asserts both halves: off-ness changes the context,
and changes the generation not at all.

**A rounding mode the host cannot do goes to the helper**, and the block
stays whole. Neither host has ties-away (`RMM`), and the natively lowered
arithmetic is round-to-nearest only. Blocks are specialised on `frm`
through the context, so an `rm=dyn` instruction is resolved at
translation and routed exactly as a static mode would be — see
[floating-point.md](floating-point.md).

## Cache-block operations

`Zicbom`/`Zicboz` map directly onto ARMv7-M cache maintenance, because both
architectures define the same operations over a block identified by an address:

| RISC-V | ARMv7-M (CMSIS) |
|---|---|
| `cbo.clean` | `SCB_CleanDCache_by_Addr` |
| `cbo.inval` | `SCB_InvalidateDCache_by_Addr` |
| `cbo.flush` | `SCB_CleanInvalidateDCache_by_Addr` |
| `cbo.zero` | stores zeros (no ARM equivalent) |

The guest address is translated to the host address that actually backs it
before the maintenance call, so a guest cleaning a DMA buffer cleans the very
ARM cache lines holding it. On the Cortex-M4 in the STM32F446 there is no data
cache and the maintenance operations are no-ops, which the spec permits; the
code is written against `__DCACHE_PRESENT` so it becomes real cache maintenance
when built for a Cortex-M7.

---
