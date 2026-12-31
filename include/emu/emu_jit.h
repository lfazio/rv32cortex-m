/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_jit.h - What every JIT backend does the same way.
 *
 * Three JITs in this tree were written independently and converged on the
 * same skeleton: a code buffer, a table of translated blocks keyed on
 * guest pc, a hash to find them, a flush when something they baked in
 * changes, and a dispatch loop that looks up, translates on a miss, and
 * falls back to the interpreter for whatever the translator declines.
 * None of that is architecture-specific in either direction -- not in the
 * guest ISA, not in the host.
 *
 * What *is* specific stays with the frontend: deciding where a block ends,
 * emitting the instructions, and knowing what it baked in. That is the
 * emu_jit_ops_t below.
 *
 * The split is drawn where it is because of what the Thumb-2 backend cost
 * to get right. Its bugs were almost all in the common half -- a block
 * outliving the state it was specialised on, a budget the dispatch loop
 * could overshoot, a flush that watched a flag instead of the
 * configuration -- and every one of them would otherwise be rewritten from
 * scratch for each new frontend. Fixing them once is the point.
 */
#ifndef EMU_JIT_H
#define EMU_JIT_H

#include "emu_backend.h"
#include "emu_cpu.h"

/* Words of a core's state a differential check keeps beside its first bytes. */
#define EMU_JIT_DIFF_WORDS 2u

/*
 * Which host this build can emit for, and whether it was asked to.
 *
 * In the emu layer rather than in a frontend's config, because a JIT is a
 * property of the pair: the same x86-64 emitter serves RV32 and G4MH.
 * Deriving it from rv32/rv_config.h -- where it used to live -- meant a
 * frontend that did not include that header compiled its whole JIT away
 * and silently ran interpreted, which is what happened to the first G4MH
 * build.
 *
 * **Two questions, and this is the one place that answers both.** What
 * the host can emit for is a property of the compiler; whether a JIT was
 * wanted is a build option. Deriving these from the host alone -- which
 * is what they used to do -- meant `-DEMU_JIT=OFF` still compiled the
 * JIT sources, and on *both* hosts they then referred to types that the
 * same option removes. Two configurations did not build and nothing
 * said so, because nobody built them; `scripts/build-matrix.sh` exists
 * because of it and found the second one within a minute of the first.
 *
 * EMU_JIT_REQUESTED comes from CMake. Defaulting it to 1 keeps a
 * hand-driven compile of a single file working, which several of this
 * project's own A/B checks do.
 */
#ifndef EMU_JIT_REQUESTED
#define EMU_JIT_REQUESTED 1
#endif

#if EMU_JIT_REQUESTED
#if defined(__x86_64__) && defined(__linux__)
#define EMU_HOST_JIT_X86_64 1
#endif
#if defined(__ARM_ARCH) && (__ARM_ARCH >= 7) && defined(__thumb2__)
#define EMU_HOST_JIT_THUMB2 1
#endif
#endif

/*
 * **Is there a JIT?** The one derived answer, so nothing has to spell out
 * the disjunction again and get it subtly different.
 *
 * There used to be four more names for these two questions --
 * `RV_JIT_X86_64`, `RV_JIT_THUMB2`, `EMU_IR_JIT_ON_THUMB2` and
 * `G4MH_HAVE_JIT` -- each defined in a different header from a slightly
 * different premise, and they disagreed: two of them were keyed on the
 * host alone, so `-DEMU_JIT=OFF` left them true and the build referred to
 * a backend nothing compiled. Two configurations did not build. See
 * BUILD.md for the whole gate table and scripts/build-matrix.sh for the
 * thing that now notices.
 */
/*
 * The code cache a *host* gets, in bytes.
 *
 * Generous where the microcontroller default is not: on a target those
 * bytes are the guest's, and CLAUDE.md records the 12 KB default making
 * the JIT lose to the interpreter. On a host they cost nothing that
 * matters and constant retranslation is what masks a translator bug
 * behind a fresh translation -- at 12 KB CoreMark flushed nineteen times
 * a run.
 *
 * **One definition, because it was two.** rv_ir.c and g4mh_ir.c each
 * carried their own `4u * 1024u * 1024u`, so raising it meant knowing
 * both existed -- and a frontend added later would have quietly got
 * whatever its author copied.
 *
 * A guest large enough to matter is the reason for the size: a Linux
 * kernel's translated working set is far past 4 MB, and every eviction
 * there is a retranslation of code that was about to run again.
 *
 * **64 MB, because the data TLB made blocks half as large again and 32
 * crossed the cliff.** Inlining the probe below M took Yocto's average
 * block from 645 bytes to 977, and udev's working set -- some 50,000
 * blocks, which had fitted with eight compactions to spare -- stopped
 * fitting: 282 compactions evicting 4.1M blocks, the guest retiring 55%
 * more instructions on its wall clock while the host retranslated, and
 * the login prompt at 91 s against the parent's 64. At 64 MB it is 2
 * compactions and 48.9 s against the parent's 62.9 at the same size.
 * The buffer is an anonymous mapping, so a guest that needs less
 * commits less.
 */
#ifndef EMU_HOST_JIT_CODE_BYTES
#define EMU_HOST_JIT_CODE_BYTES (64u * 1024u * 1024u)
#endif

#if defined(EMU_HOST_JIT_X86_64) || defined(EMU_HOST_JIT_THUMB2)
#define EMU_HAVE_JIT 1
#else
#define EMU_HAVE_JIT 0
#endif

/*
 * **Does this host's backend lower the image window** (emu_ir_rom_window)?
 * A frontend arms the window with a flush, so arming for a backend that
 * ignores it is a flush for nothing, and the count that decides it is a
 * cost for nothing. Both backends lower it: x86-64 inline, at 40 bytes a
 * load, and Thumb-2 in its shared memory stub, at none -- see
 * emu_ir_rom_window. A backend added without it says 0 here, and the
 * frontend then neither counts nor arms.
 */
#if defined(EMU_HOST_JIT_X86_64) || defined(EMU_HOST_JIT_THUMB2)
#define EMU_JIT_HAS_ROM_WINDOW 1
#else
#define EMU_JIT_HAS_ROM_WINDOW 0
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Statistics                                                          */
/* ------------------------------------------------------------------ */

/*
 * Read this before believing a passing test.
 *
 * A backend that declines everything and falls back for every instruction
 * passes every suite while proving nothing about the translator, and this
 * has already happened once here: the first x86-64 run interpreted 92% of
 * the self-test and looked perfectly healthy. `interp` against the retired
 * count is the number that says whether translation is being exercised.
 */
typedef struct emu_jit_stats {
    uint32_t blocks; /* blocks currently held               */
    uint32_t translations; /* blocks translated since reset       */
    uint32_t block_entries; /* times a translated block was run    */
    uint32_t cap_continues; /* caps met in translated code that went on */
    uint32_t interp_fallbacks; /* instructions the interpreter ran    */
    uint32_t flushes; /* whole-cache discards                */
    uint32_t compactions; /* reclaims that kept the hot blocks   */
    uint32_t evictions; /* blocks compaction discarded         */
    /*
     * Exits patched to jump straight into their successor. Reported
     * because a chaining that never fires and a chaining that is not
     * paying look identical from the outside -- and this project has
     * been caught by exactly that with an optimisation whose counters
     * nobody read.
     */
    uint32_t links;
    /*
     * Constant exits emitted unchained because the block had used its
     * EMU_JIT_MAX_CHAIN slots: each returns to the dispatcher every time
     * it is taken. Counted per translation, by the backends
     * (emu_jit_note_no_chain_slot).
     */
    uint32_t no_chain_slot;
    /*
     * Returns through an unlinked exit (EMU_JIT_RET_UNLINKED) after
     * which nothing was linked, the target being in reach: what the
     * search costs for nothing. A count near the links is the search
     * failing to find the exit.
     */
    uint32_t link_missed;
    /* Computed exits the stub sent straight on (emu_jit_ibtc). */
    uint32_t ibtc_hits;
    uint32_t code_used;
    uint32_t code_size;
    /*
     * Why a translation did not produce a block. These have to stay
     * apart: "the translator declined" is ordinary and must reclaim
     * nothing, while "the buffer overflowed" means retry after
     * compacting. Conflating them cost 65% of all host cycles on CoreMark
     * with every test still passing, which is why they are counted rather
     * than reasoned about.
     */
    uint32_t declined;
    uint32_t overflowed;
    /*
     * Translation attempts skipped because this pc had already declined
     * and nothing has invalidated that answer since.
     *
     * Reported because the whole claim behind the negative cache is that
     * `declined` was the largest term in a run -- 636.8M against 638.7M
     * interpreted instructions on a Linux boot, 99.7% -- and an
     * optimisation aimed at a counter has to be judged by that counter
     * moving. A cache that never hits and a cache that does not pay look
     * identical without this.
     */
    uint32_t declined_cached;
    /*
     * Blocks a translator ended before a pc that a block begins at, or
     * did until compaction evicted it (emu_jit_entry_known), instead of
     * translating a second copy of the code there.
     */
    uint32_t entry_stops;
    /*
     * Instructions interpreted because their pc had not yet missed the
     * block table often enough to be worth a translation -- see
     * emu_jit_set_hot_threshold. Part of interp_fallbacks, and printed
     * beside it: a threshold that leaves this near zero is not doing
     * anything, and one that makes it most of the run has turned the JIT
     * into an interpreter.
     */
    uint32_t cold;
    /*
     * The thrash fallback (emu_jit_set_thrash_evictions): pcs given up
     * on, dispatches interpreted because of it, and how often the marks
     * were forgotten to try again. `thrashed` at zero is what a run whose
     * hot set fits looks like; most of the run in `thrash_cached` is a
     * JIT that has stopped translating.
     */
    uint32_t thrashed;
    uint32_t thrash_cached;
    uint32_t thrash_retries;
    /*
     * Blocks retired by emu_jit_invalidate_page rather than by a flush.
     * Beside `flushes` for the same reason `cached` sits beside
     * `declined`: the claim is that almost every SFENCE.VMA names one
     * page, so these two moving in opposite directions is what the
     * change working looks like.
     */
    uint32_t page_invalidations;
#ifdef EMU_JIT_DIFF
    /*
     * How much of the differential check actually ran. Without these,
     * "the compiled code agreed with the IR" and "the reference declined
     * every block" are the same silence -- and the reference declines any
     * block holding a store, which is most of an architecture test. A
     * checker that never fires reads as a clean bill of health, which is
     * the failure mode this whole file is annotated against.
     */
    uint32_t diff_checked; /* blocks run against the reference    */
    uint32_t diff_declined; /* blocks the reference would not run  */
#endif
#ifdef EMU_JIT_PROFILE
    /* Define EMU_JIT_PROFILE to split host cycles by phase. Needs a cycle
     * counter, so it is off by default and ARM-only for now. */
    uint32_t cyc_translate;
    uint32_t cyc_compact;
#endif
} emu_jit_stats_t;

/* ------------------------------------------------------------------ */
/* What a frontend supplies                                            */
/* ------------------------------------------------------------------ */

/*
 * The state the dispatch loop consults on every iteration, as pointers
 * rather than accessors.
 *
 * Callbacks read better and were how this started, but the loop runs once
 * per block entry -- 38,696 times in a two-iteration CoreMark, 2.9 million
 * in a full one -- and on a Cortex-M7 an indirect call it cannot predict
 * costs a pipeline refill. Six of them measured **+129 cycles per
 * dispatch**, which was 4.99M of the 7.03M host cycles the framework added
 * to the Thumb-2 backend. As loads they cost four instructions.
 *
 * This is not the layout guess emu_jit_ops_t's `pc` callback was written
 * to avoid: the frontend states where each value lives, once, in `bind`.
 * Nothing here infers an offset.
 */
typedef struct emu_jit_hot {
    const uint32_t *pc;
    const uint8_t *state;

    /*
     * Everything the translator bakes into a block, as one value; see the
     * long note on staleness below. NULL means nothing is baked in.
     */
    const uint32_t *generation;

    /*
     * True while no translated block may run -- state the emitted code
     * cannot check for itself. NULL means never.
     */
    const bool *blocked;

    /*
     * What a block is *for*, beyond its address -- part of its identity
     * rather than something that invalidates it. NULL means a guest
     * address alone names a block.
     *
     * **The difference from `generation` is the whole point.** A change
     * of generation means every existing block may be wrong, so the
     * cache is flushed. A change of context means blocks belong to
     * different worlds and both are still valid, so they coexist and
     * are told apart at lookup.
     *
     * RV32 puts the privilege level here. Fetch permission depends on
     * it -- a supervisor page is not executable from U-mode -- and a
     * block records the permission that held when it was translated. If
     * the two shared an identity, a guest could branch to a kernel
     * address, find the block the kernel left there, and execute it
     * instead of taking the fault the architecture requires. Putting
     * privilege in `generation` instead would be correct and useless:
     * every trap and every return would flush the cache, which under an
     * operating system is thousands of times a second.
     *
     * **64 bits because RV32 filled 32.** satp alone uses every bit but
     * two, and the privilege took those -- so when the FP unit's state
     * turned out to be identity too (an OS turns it off on every trap
     * from a process that uses it, and back on at the return), there
     * was nowhere to put it but the generation, which flushed the whole
     * cache twice per system call. Compared whole and exactly; a key
     * that is hashed or truncated anywhere lets a block be entered
     * under a context it was not built for.
     */
    const uint64_t *context;

    /*
     * Cleared by the frontend when it knows no interrupt can be pending,
     * so take_irq is called only when there is something to find. NULL
     * means ask every time.
     */
    const volatile bool *irq_pending;

    /*
     * Units of the budget a block's helpers spent that the count the
     * block returns does not include, kept by the frontend; NULL for none.
     *
     * A block returns what it retired, and its interpreter charges more
     * in two cases. RV32's, PowerPC's and G4MH's charge an exception one
     * unit -- it is how a fault that faults again still ends a slice --
     * so a block that trapped partway was charged one less: G4MH's
     * mmiobench retired 16 fewer under the JIT, one for each store its
     * handler stepped over, and RV32 and PowerPC guests stepping over 100
     * faulting loads 98 and 100 fewer. And ARMv7-M's store with an
     * imprecise bus error retires, counted by the helper that finishes it
     * after its block has stopped before it: the same 16 in ARMv7-M's
     * mmiobench. So a block is charged its retired count plus this
     * count's change, and one when that is nothing.
     */
    const uint32_t *charged;
} emu_jit_hot_t;

/*
 * Guest instructions a chained loop may run before returning to the
 * dispatcher.
 *
 * **An interrupt-latency knob, not a throughput one.** A block whose
 * back edge jumps to itself never reaches the dispatch loop, so nothing
 * checks for a pending interrupt, tests the budget or looks at the
 * generation. The accumulated retired count is already in a register
 * for the return value, so the bound costs a compare and a
 * not-taken branch per iteration.
 *
 * 128 is the value this project measured for the hand-written backend
 * it first had chaining in: each doubling returns half the previous one
 * and doubles worst-case latency.
 */
#ifndef EMU_JIT_LOOP_CAP
#define EMU_JIT_LOOP_CAP 128u
#endif

/*
 * What a backend tells the framework about a block it just emitted, so
 * that one block's exit can jump straight into the next.
 *
 * **A dispatch round trip costs about 80 cycles** -- epilogue, state and
 * generation checks, a hash lookup, a mispredicted indirect call, and a
 * prologue -- for a block averaging a handful of guest instructions.
 * Linking the exits removes it for every edge whose target is known.
 *
 * Offsets, not addresses, because the code cache *compacts*: a block
 * moves as a unit, so an offset within it survives the move and an
 * absolute pointer does not.
 *
 * `chain_entry` is where a predecessor jumps in -- past the prologue,
 * which has already run, and at the point where this block establishes
 * its own frame. `tail` is the epilogue *after* the frame teardown,
 * because a chained exit has already torn its own down and must not do
 * it twice.
 *
 * `unlinked`, counted from `tail`, is where an exit not yet linked
 * jumps, and where the framework points one back when it unlinks it: an
 * epilogue like `tail`'s that also sets EMU_JIT_RET_UNLINKED in the
 * count it returns.
 *
 * A backend that fills nothing gets the dispatcher, which is always
 * correct.
 */
#ifndef EMU_JIT_MAX_CHAIN
#define EMU_JIT_MAX_CHAIN 4u
#endif

/*
 * Set in a block's return value when it left by a chained exit still
 * unlinked; the count is the rest.
 *
 * **The only return after which the dispatcher links anything**, and
 * so the only one that pays for looking. The dispatcher knows the block
 * it called, not the one that returned: once the first has chained into
 * others, the exit taken may be a later block's, and finding it means a
 * search through the chain (link_exit). Run on every return, that
 * search doubled RV32's and ARMv7-M's CoreMark times on the F746 --
 * about 550 host cycles a dispatch, where nearly every return is a
 * computed exit or a chain that met EMU_JIT_LOOP_CAP and has nothing to
 * link. A return through an unlinked exit happens once or twice an
 * edge.
 */
#define EMU_JIT_RET_UNLINKED 0x80000000u

/*
 * Each chainable exit as two arrays rather than an array of structs: the
 * guest address it goes to, and the offset of its patchable jump with
 * EMU_JIT_LINKED in the top bit -- six bytes an exit, so four fit where
 * two twelve-byte ones did and a block's entry stays 72 bytes. A block
 * is far shorter than 32 KB; a backend whose site would not fit gives
 * the exit no slot.
 */
#define EMU_JIT_LINKED 0x8000u
#define EMU_JIT_SITE_MAX 0x7FFFu

typedef struct emu_jit_layout {
    uint32_t chain_entry;
    uint32_t tail;
    uint32_t link_pc[EMU_JIT_MAX_CHAIN];
    uint16_t link_site[EMU_JIT_MAX_CHAIN];
    uint8_t nlink;
    bool chainable;
    /*
     * Bytes past `tail`, where the padding was: sixteen bits keep a
     * block's entry at 72 bytes, and the epilogue between is a few.
     */
    uint16_t unlinked;
} emu_jit_layout_t;

/*
 * Filled by the backend during translate(), read by the framework
 * immediately afterwards. A global rather than a return value because
 * translate() already returns the instruction count, and the emit
 * cursor is shared the same way.
 */
extern EMU_PER_CORE emu_jit_layout_t emu_jit_layout;

/*
 * The second argument every block is called with, after the cpu: a
 * pointer the host backend chooses, NULL unless it sets one.
 *
 * For state a block needs that is the same for all of them and costs
 * bytes to materialise in each. Thumb-2's is the shared slow path of a
 * memory access: one `MOV r11, r1` in the prologue -- before the chain
 * entry, so a chained block inherits it -- against a `MOVW`/`MOVT` per
 * access. A host that wants nothing ignores it.
 */
extern EMU_PER_CORE const void *emu_jit_block_arg;

/*
 * Where a computed exit looks before it goes back to the dispatcher.
 *
 * **A return cannot be chained, and returns were most of the
 * dispatching.** An exit to a constant is patched to jump into its
 * successor once both exist; a `jalr`, `blr` or `bx lr` goes wherever a
 * register says, so it came back to emu_jit_run every time: 200,168 of
 * RV32 Dhrystone's 220,672 block entries on the host, 201,063 of
 * ARMv7-M's 241,530, 483,056 of G4MH CoreMark's 801,786.
 *
 * So a backend that can sends a chainable block's computed exit, its
 * frame given back as a chained exit's is, to a stub of its own: the
 * target pc hashed (emu_jit_ibtc_index) into this table, compared with
 * the entry's pc and its context with the core's own (ctx_off bytes
 * into its state, as the dispatcher would compare them), the
 * retired count against EMU_JIT_LOOP_CAP, as a chained exit's is -- and
 * on a match the entry's hit count bumped, saturating, its block
 * recorded and the hit counted in emu_jit_ibtc_state, and a jump to
 * `entry`. Anything else,
 * the stub's own return, `miss`, as the block's tail would have.
 *
 * The stub's return marks `missed`, and the dispatcher fills an entry
 * for the next block it runs after the first of a call -- the block the
 * computed exit was looking for, so the table holds what computed exits
 * came back for. **Only then**: filled at every dispatch, PowerPC
 * CoreMark paid 362,586 fills for 85,851 computed exits, and with its
 * jumps not even marked ran 6.8% slower on the F746. The
 * framework empties it wherever a block moves or goes -- a flush, a
 * compaction, a retirement, an unchaining -- with every empty entry
 * aimed at `miss`, so even a false match only returns.
 *
 * `hits`, because a block entered only from here would otherwise read as
 * cold to compaction, which ranks by entries counted at lookup; `block`,
 * because an exit not yet linked in a block entered from here is found
 * only by a search that starts there (link_exit). 32 bytes on both
 * hosts, so the stub indexes with a shift.
 */
#ifndef EMU_JIT_IBTC_BITS
#define EMU_JIT_IBTC_BITS 6u
#endif
#define EMU_JIT_IBTC_SIZE (1u << EMU_JIT_IBTC_BITS)
#define EMU_JIT_IBTC_SHIFT 5u /* log2(sizeof(emu_jit_ibtc_t)) */

typedef struct emu_jit_ibtc {
    uint32_t pc;
    uint32_t block; /* its index + 1, for emu_jit_ibtc_last */
    uint64_t context;
    const uint8_t *entry; /* chain entry, with the Thumb bit on Thumb */
    uint16_t *hits;
#if UINTPTR_MAX == 0xFFFFFFFFu
    uint32_t pad[2];
#endif
} emu_jit_ibtc_t;

extern EMU_PER_CORE emu_jit_ibtc_t emu_jit_ibtc[EMU_JIT_IBTC_SIZE];

/* What the stub reads and writes beside the table, through one base. */
typedef struct emu_jit_ibtc_state {
    uint32_t last; /* the block a hit entered, index + 1; 0 before each */
    uint32_t hits; /* lookups that jumped: the stats line's `ibtc`     */
    uint32_t ctx_off; /* where the context sits in the core's state    */
    uint32_t missed; /* set by a lookup that did not jump: fill next   */
} emu_jit_ibtc_state_t;

extern EMU_PER_CORE emu_jit_ibtc_state_t emu_jit_ibtc_state;

/*
 * The loop cap in two parts. Past EMU_JIT_LOOP_CAP a chain or a
 * self-loop reads the core's pending-interrupt flag at each exit, in
 * translated code, and comes back to the dispatcher if it is set -- or
 * once its count reaches `limit`: EMU_JIT_CAP_OUTER, or the end of the
 * call's budget if that is nearer. So an interrupt waits as long as it
 * did, and the dispatcher's other checks -- the state, `blocked`, the
 * generation, the count hook -- come every EMU_JIT_CAP_OUTER.
 *
 * Most returns to the dispatcher were the cap's: 85% of PowerPC
 * CoreMark's block entries, 79% of G4MH's, a fifth of the run in the
 * dispatcher and the count hook on the F746; a cap of 512 made RV32
 * CoreMark 9.3% faster there, G4MH's 7.4% (jit/README.md).
 *
 * `irq` is never NULL: a frontend without the flag gets one always set.
 * Going on, the check moves the count into `carried` and starts it again
 * at 0, so it comes once every EMU_JIT_LOOP_CAP and not at every exit
 * after the first -- which cost RV32 CoreMark 25% on the F746, 3.5M
 * checks for its 30M instructions; the dispatcher adds `carried` to
 * what the block returns, and the limit is against the sum. `passed`
 * counts the checks that went on, the stats line's `caps`.
 */
#ifndef EMU_JIT_CAP_OUTER
#define EMU_JIT_CAP_OUTER 512u
#endif

typedef struct emu_jit_cap_state {
    const volatile bool *irq;
    uint32_t limit;
    uint32_t carried;
    uint32_t passed;
} emu_jit_cap_state_t;

extern EMU_PER_CORE emu_jit_cap_state_t emu_jit_cap_state;

/*
 * The smallest code buffer the check past the cap is made for, the
 * backends' and the dispatcher's: below it a chain comes back at the cap
 * as it always did. At 32 KB, RV32 CoreMark x2000 -- where the buffer
 * holds a fraction of the hot set and the run tips between two
 * equilibria (jit/tuning.md) -- was 4.5% and 10.5% slower with it, where
 * the 64 and 96 KB defaults gained 4.5-5%. emu_ir_kernel_inline_min's
 * rule, for the same reason.
 */
extern uint32_t emu_jit_cap_min;

/* The entry for a pc: the top bits of a multiply, which reads them all. */
static inline uint32_t emu_jit_ibtc_index(uint32_t pc)
{
    return (uint32_t)(pc * 0x9E3779B1u) >> (32u - EMU_JIT_IBTC_BITS);
}

/*
 * From a backend whose stub exists: where an empty entry sends a lookup,
 * the stub's own return. Until then, or after NULL, nothing is filled.
 */
void emu_jit_ibtc_set_miss(const void *miss);

typedef struct emu_jit_ops {
    const char *name;

    /*
     * Point the framework at the hot state above. Called once per
     * emu_jit_run, not per dispatch, so it may be as slow as it likes.
     */
    void (*bind)(emu_cpu_t *cpu, emu_jit_hot_t *out);

    /*
     * Translate a basic block starting at `pc`, emitting through
     * emu_jit_emit*(). Returns the number of guest instructions the block
     * retires, or 0 if nothing at `pc` could be translated -- which is
     * ordinary and frequent, not an error: every interpreted instruction
     * lands here.
     *
     * The framework has already reserved space and will commit or discard
     * what is emitted; the translator only emits.
     */
    uint32_t (*translate)(emu_cpu_t *cpu, uint32_t pc);

    /*
     * A note on emu_jit_hot_t.generation, which is where this project has
     * found the most bugs: a rounding mode resolved at translation, an FPU
     * turned off after the block was built, a PMP entry locked afterwards,
     * a page table edited under a block keyed on virtual addresses. Point
     * it at something that changes whenever any of that does. A constant
     * is correct only for a translator that reads nothing.
     */

    /* Run one instruction when translation declined, and on the guard. */
    const emu_backend_t *interp;

    /*
     * Called after the interpreter has run one instruction on the
     * framework's behalf, or NULL.
     *
     * This is where a frontend can afford to re-derive what `generation`
     * reports. The distinction is a measured one: everything the RV32
     * translator specialises on -- frm, mstatus.FS, the PMP configuration
     * -- moves only through a CSR write, and the translator declines
     * SYSTEM, so every such write lands exactly here. Re-deriving it in
     * `generation` instead would put a sixteen-entry PMP walk on every
     * block entry, and CoreMark enters blocks 2.9 million times a run.
     *
     * `generation` should then be a cached value: one load and a compare.
     */
    void (*after_interp)(emu_cpu_t *cpu);

    /*
     * Point a block's chained exit at `target`, or back at its own tail
     * to unlink it. The framework knows when, the backend knows how --
     * the patch is a host instruction encoding.
     */
    void (*patch_link)(uint8_t *site, const uint8_t *target);

    /*
     * Write an unconditional jump at `at`, over whatever was there.
     *
     * Distinct from patch_link, which rewrites the displacement of a
     * branch *already emitted* -- the wrong primitive for retiring a
     * block, whose chain_entry is ordinary code that has to become a
     * jump to its own tail.
     *
     * That is what lets a single block be invalidated without a reverse
     * index from a block back to everything that jumps into it: an
     * inbound chained jump lands on the new jump and falls into the
     * dispatcher, which retranslates the pc. Building the reverse index
     * instead would be O(blocks x links) per invalidation, and a Linux
     * boot invalidates 131,890 times.
     *
     * NULL means the host cannot do this, and emu_jit_invalidate_page
     * then falls back to discarding everything -- always a legal answer
     * to a narrower request. `jump_bytes` is how much room it needs.
     */
    void (*emit_jump)(uint8_t *at, const uint8_t *target);
    uint32_t jump_bytes;

    /* True when the hart is parked and only an interrupt can restart it. */
    bool (*is_idle)(emu_cpu_t *cpu);
    bool (*wake)(emu_cpu_t *cpu);

    /* Deliver a pending interrupt between blocks, if any. Returns true if
     * one was taken, which costs a retired instruction unless
     * `irq_not_retired` says the frontend's interpreter does not count one
     * -- the two backends must agree on what a run retired. */
    bool (*take_irq)(emu_cpu_t *cpu);
    bool irq_not_retired;
    /*
     * The most a guest instruction is long, in bytes; 0 for four. Which
     * pages a block came from is worked out from how many it holds, and
     * emu_jit_invalidate_range finds a block by that: too few is a stale
     * one left.
     */
    uint32_t insn_bytes;
    /*
     * Whether this frontend's interpreter charges a fault nothing, and a
     * fault that faults again ends of its own accord, so that a block
     * which retired and spent nothing may be charged nothing. Otherwise
     * the dispatcher charges such a block one: RV32's, PowerPC's and
     * G4MH's interpreters charge an exception one, and a handler that
     * faults at its own vector would spin the loop uncharged. ARMv7-M's
     * charges none, and a fault that cannot be taken locks up -- a loop
     * whose head was a faulting load retired 804 interpreted and 806
     * under the JIT, one for each time the dispatcher entered it.
     */
    bool fault_not_charged;

    /*
     * `count` may raise an interrupt: it advances a timer that fires on
     * the instructions retired (PowerPC's time base and the devices on
     * it, ARMv7-M's SysTick). The check past EMU_JIT_LOOP_CAP then goes
     * back to the dispatcher every time, as the cap did before it, since
     * going on would leave the count -- and the timer -- behind:
     * PowerPC's watchdog fired late enough for its own test to say so.
     */
    bool count_events;

    /*
     * Where `count_events` holds: how many more instructions may retire
     * before `count` would fire anything -- the outer limit of the cap's
     * check for the block about to run (emu_jit_cap_state). NULL: none
     * may, and a chain comes back at the cap as it always did. Read once
     * a dispatch, so cheap; and only as good as what can move the
     * deadline mid-block, which the frontend must flag (PowerPC sets its
     * interrupt flag when a store moves its SoC's deadline).
     */
    uint32_t (*count_horizon)(emu_cpu_t *cpu);

    /* Add `n` to whatever counts retired instructions and cycles. */
    void (*count)(emu_cpu_t *cpu, uint32_t n);

    /*
     * Make freshly written code fetchable, or NULL on a host whose caches
     * are coherent with instruction fetch.
     *
     * x86 needs nothing here. A Cortex-M7 needs a clean to the point of
     * unification and an invalidate of the stale instruction lines, in
     * that order, and getting it wrong does not corrupt a result -- it
     * executes whatever those addresses held before.
     *
     * Called after every translation and after compaction moves blocks.
     */
    void (*sync)(const void *addr, uint32_t len);

    /*
     * Differential checking, for a host whose emitted code cannot be
     * tested any other way.
     *
     * Run the block that is about to execute on an independent
     * reference -- the IR interpreter -- and compare the guest state it
     * produces against the compiled code's. Both come from the *same*
     * IR, so a disagreement is a lowering bug and nothing else.
     *
     * Returns false to decline this block, which the framework takes as
     * "run it normally, do not compare". A block that writes guest
     * memory or calls a helper must decline: the reference and the
     * compiled code would each perform those effects, and a store
     * cannot be undone by restoring registers.
     *
     * state_bytes is how much of emu_cpu_t to snapshot and compare,
     * and `retired` receives the instructions the reference retired,
     * which the compiled block's return value must equal.
     */
    bool (*diff_ref)(emu_cpu_t *cpu, uint32_t *retired);
    uint32_t state_bytes;
    const uint32_t *diff_words; /* EMU_JIT_DIFF_WORDS more, by offset; 0 none */

    /*
     * The flag word, compared through `diff_flags_mask` only -- 0 for
     * none: a word that holds the flags alone has undefined bits beside
     * them, which the two sides need not agree on (flags_alone).
     */
    uint32_t diff_flags_offset;
    uint32_t diff_flags_mask;

    /*
     * True if a translated block may be *moved*.
     *
     * Compaction slides survivors down to reclaim space, which is only
     * sound for code that does not depend on where it sits: every absolute
     * address materialised as an immediate, every branch within the block
     * relative. Both current backends satisfy that, but it is a property
     * of the emitted code rather than of the host, so the translator has
     * to assert it. False means the framework flushes instead, which is
     * correct but throws away the hot blocks with the cold.
     */
    bool relocatable;
} emu_jit_ops_t;

/* ------------------------------------------------------------------ */
/* The framework                                                       */
/* ------------------------------------------------------------------ */

/*
 * Bring up the code buffer. `bytes` is a request; a host that maps memory
 * may round it up. Safe to call repeatedly.
 *
 * A platform with its own buffer -- a microcontroller, where those bytes
 * are the guest's -- passes it in with emu_jit_set_buffer instead, before
 * the first init.
 */
bool emu_jit_init(uint32_t bytes);
/* The code buffer's size, as emu_jit_init or emu_jit_set_buffer gave it; 0 before. */
uint32_t emu_jit_code_bytes(void);
void emu_jit_set_buffer(void *mem, uint32_t bytes);

/*
 * The same where several cores run at once and none can map memory: EMU_JIT_CORES
 * pieces of `bytes` each, one after another. A core takes the next at its
 * first slice, and its block table with it.
 */
void emu_jit_set_pool(void *mem, uint32_t bytes);

/*
 * Discard every translated block -- this core's. Under EMU_SMP each core
 * has its own cache (EMU_PER_CORE), and this is the one belonging to the
 * calling thread: right for what a core does to itself, like the
 * staleness keys.
 */
void emu_jit_flush(void);

/*
 * Discard every core's translated blocks: memory changed under all of
 * them -- an image loaded, a reset, a debugger's write. The others find
 * out the next time they enter emu_jit_run, once per slice and never per
 * dispatch, or when their frontend asks (emu_jit_flush_pending). Without
 * EMU_SMP the same as emu_jit_flush.
 */
void emu_jit_flush_all(void);

/*
 * Discard this core's blocks if another core has asked for every core's
 * since this one last looked. For a frontend whose architecture gives an
 * instruction that meaning -- PowerPC's isync, after the icbi another
 * processor ran -- because the rest of the slice, which is when
 * emu_jit_run would look, is tens of thousands of instructions. Nothing
 * to do without EMU_SMP.
 */
#if EMU_SMP
void emu_jit_flush_pending(void);
#else
static inline void emu_jit_flush_pending(void)
{
}
#endif

/*
 * Discard only the blocks translated from the guest page holding
 * `vaddr`.
 *
 * SFENCE.VMA almost always names an address: a Linux boot issues 8
 * global ones against 131,890 page-targeted, and treating every one as
 * global is what makes that boot translate a million times for 1,750
 * resident blocks.
 *
 * Conservative in two directions on purpose. The page range a block
 * covers is derived from its guest pc and its instruction count, which
 * over-estimates; and a host with no `emit_jump`, or a block whose body
 * is too short to hold a jump, falls back to discarding everything.
 * Both invalidate a superset, which is always correct.
 */
void emu_jit_invalidate_page(uint32_t vaddr, const emu_jit_ops_t *ops);

/*
 * The same for a range of guest addresses, [lo, hi] inclusive: a
 * PowerPC TLB entry, which may be anything from 1 KB to the whole 4 GB.
 * A range covering every block is a flush done the slow way, and is
 * still right. The negative cache goes too, because a mapping is what
 * makes a pc whose fetch faulted translatable.
 */
void emu_jit_invalidate_range(uint32_t lo, uint32_t hi,
                              const emu_jit_ops_t *ops);

/* Forget what was refused, and nothing else: for a mapping that changed with
 * no block to lose by it. */
void emu_jit_retry_refused(void);

void emu_jit_get_stats(emu_jit_stats_t *out);

/*
 * Resident block i of the table, for EMU_JIT_DUMP's print: its guest pc,
 * its code and length, and the guest instructions it retires. False past
 * the table's end; true with *code NULL for a slot a flush emptied.
 */
bool emu_jit_block_info(uint32_t i, uint32_t *guest_pc, const uint8_t **code,
                        uint32_t *len, uint32_t *insns);

/*
 * Called, when set, just before a compaction or a flush discards blocks:
 * EMU_JIT_DUMP's snapshot of what was resident, since a dump at the end
 * of a run sees only what the last compaction left (PowerPC CoreMark:
 * 17 blocks of 345 translated).
 */
extern void (*emu_jit_dump_hook)(void);

/* For a backend, while translating: a constant exit found no chain slot. */
void emu_jit_note_no_chain_slot(void);

/*
 * Translate only what is hot: a pc missing the block table is
 * interpreted to its first jump until it has missed this many times in
 * the current epoch, and only then translated. 1 translates on the first
 * miss.
 *
 * Cold code then never takes a translation or a place in the buffer,
 * which on a microcontroller is the scarce thing: a translation there
 * costs tens of thousands of cycles and a block evicted to make room is
 * one that has to be translated again. Counts live with the declined-pc
 * cache and reset with it on every flush. Clamped to 1..127: the counts
 * share a byte with the eviction counts below.
 *
 * **Only once the buffer has had to compact.** Where the working set
 * fits, waiting is a warm-up and nothing else -- RV32 Whetstone at 64 KB
 * was 14% slower at 4 -- and such a buffer never compacts; where it does
 * not fit, the first compaction says so, and from then on this core
 * counts. Setting the threshold starts the wait again. 8 by default: on
 * the F746, CoreMark at 32 KB 6.58 s to 2.62, Whetstone at 16 KB 7.56 to
 * 5.99 and at 8 KB 12.69 to 8.67, with the stretch each cold pc runs
 * remembered (interp_to_jump); docs/jit/tuning.md.
 */
#ifndef EMU_JIT_HOT_THRESHOLD
#define EMU_JIT_HOT_THRESHOLD 8u
#endif
void emu_jit_set_hot_threshold(uint32_t misses);
uint32_t emu_jit_hot_threshold(void);

/*
 * Give up on a pc whose block keeps being evicted: after this many
 * evictions of one (pc, context) it is interpreted instead of translated
 * again. 0 never gives up.
 *
 * A hot set larger than the buffer is a cycle no retention order can
 * hold -- every block is evicted before its turn comes round again --
 * and retranslating it made the JIT far slower than no JIT: Whetstone
 * with the F746's tables at 32 KB ran 1.9 MIPS against the
 * interpreter's 39. Interpreting the part that does not fit lets the
 * rest stay, and degrades towards the interpreter rather than below it.
 *
 * The marks live in the declined-pc table, and are forgotten with all
 * of it after EMU_JIT_THRASH_RETRY dispatches have been interpreted for
 * them, so code that stopped thrashing is translated again. A run that
 * never thrashes never reaches that count. Clamped to 0..125.
 */
#ifndef EMU_JIT_THRASH_EVICTIONS
#define EMU_JIT_THRASH_EVICTIONS 4u
#endif
#ifndef EMU_JIT_THRASH_RETRY
#define EMU_JIT_THRASH_RETRY 65536u
#endif
/*
 * And at most this many given up at each compaction. A cycle too large
 * for the buffer evicts all its blocks at the same rate, so they reach
 * the limit together; given up all at once, more of the cycle goes to
 * the interpreter than had to. A few at a time, compaction by
 * compaction, stops once what is left fits, because then it stops being
 * evicted: Whetstone at 32 KB ran 33.4 MIPS marking all at once and
 * 42.3 four at a time, the interpreter 39.
 */
#ifndef EMU_JIT_THRASH_MARKS
#define EMU_JIT_THRASH_MARKS 4u
#endif
void emu_jit_set_thrash_evictions(uint32_t evictions);

/*
 * At compaction, let a block a retained block chains into inherit that
 * block's hit count. Retention ranks by dispatcher lookups, and a block
 * entered through a chain is never looked up -- so without this the body
 * of a hot loop reads as cold and is evicted while the block that jumps
 * into it survives. On by default: RV32 CoreMark on the F746 at 96 KB is
 * 6-7% faster and translates 11% less; at 32 KB, where the hot set does
 * not fit, it costs ~3% (docs/jit/tuning.md). Compaction-time only.
 */
#ifndef EMU_JIT_CHAIN_HEAT
#define EMU_JIT_CHAIN_HEAT 1
#endif
void emu_jit_set_chain_heat(bool on);

/*
 * Undo every chained exit before the next block runs.
 *
 * For a caller that runs one block at a time and has to see every block
 * boundary: the gdb stub, while a breakpoint is set. A chained exit
 * jumps straight into its successor without coming back here, so a run
 * of "one block" carries on through any number of them -- and past a
 * breakpoint in any. Unchained, emu_jit_run with a budget of 1 runs
 * exactly one block, because it links an exit only between two blocks
 * of the same call and a budget of 1 ends the call after the first.
 * Nothing needs undoing afterwards: links form again, on demand, once
 * the caller returns to whole budgets.
 */
void emu_jit_unchain(void);

/*
 * One instruction through the frontend's interpreter, followed by
 * ops->after_interp -- exactly what the dispatch loop does for an
 * instruction it declines, so whatever the instruction changed is seen
 * by the next block. The `step` of every JIT backend.
 */
emu_run_reason_t emu_jit_step(emu_cpu_t *cpu, const emu_jit_ops_t *ops);

/* --- emitting, for use inside ops->translate ---------------------- */

/*
 * The emit cursor, exposed so these can be inlined.
 *
 * Encapsulating it behind calls is tidier and measurably worse: emitting
 * is the inner loop of translation, the Thumb-2 translator emits a
 * halfword per instruction and nothing else, and translation is 54% of
 * all host cycles on CoreMark at the 12 KB code cache a microcontroller
 * gets. A call per halfword showed up as a 7.5% translation cost.
 *
 * Written only by this header's inlines and by emu_jit.c.
 */
extern EMU_PER_CORE uint8_t *emu_jit_cursor;
extern EMU_PER_CORE uint8_t *emu_jit_limit;
extern EMU_PER_CORE bool emu_jit_overflow;

static inline bool emu_jit_room(uint32_t n)
{
    if ((uint32_t)(emu_jit_limit - emu_jit_cursor) < n) {
        emu_jit_overflow = true;
        return false;
    }
    return true;
}

static inline void emu_jit_emit8(uint8_t b)
{
    if (emu_jit_room(1u)) {
        *emu_jit_cursor++ = b;
    }
}

static inline void emu_jit_emit16(uint16_t h)
{
    if (emu_jit_room(2u)) {
        __builtin_memcpy(emu_jit_cursor, &h, 2u);
        emu_jit_cursor += 2u;
    }
}

static inline void emu_jit_emit32(uint32_t w)
{
    if (emu_jit_room(4u)) {
        __builtin_memcpy(emu_jit_cursor, &w, 4u);
        emu_jit_cursor += 4u;
    }
}

static inline void emu_jit_emit64(uint64_t d)
{
    if (emu_jit_room(8u)) {
        __builtin_memcpy(emu_jit_cursor, &d, 8u);
        emu_jit_cursor += 8u;
    }
}

/* Where the next byte will land, for computing a branch displacement. */
static inline uint8_t *emu_jit_here(void)
{
    return emu_jit_cursor;
}

/*
 * Abandon everything emitted since `to`, which must have come from
 * emu_jit_here().
 *
 * Every translator needs this, because deciding an instruction cannot be
 * translated is not always possible before emitting part of it: a
 * three-operand form may load its operands and only then reach a funct7 it
 * does not know. Without a rewind that half-instruction stays in the
 * block and runs, which does not fault -- it quietly does something else.
 */
void emu_jit_rewind(uint8_t *to);

/*
 * Point the emitters at a region and start a fresh block.
 *
 * The dispatch loop does this itself before calling ops->translate; it is
 * public so that a backend's lowering can be driven -- and *executed* --
 * by a test without a frontend, a guest or a cache behind it. Emitted
 * code that no test has ever run is the failure mode this exists to
 * avoid.
 */
void emu_jit_emit_begin(void *buf, uint32_t bytes);

/* True once the buffer overflowed; the block will be discarded. */
static inline bool emu_jit_overflowed(void)
{
    return emu_jit_overflow;
}

/*
 * For a translator, during a translation: whether a block already begins
 * at `pc` in the context being translated, or did until compaction
 * evicted it. A translator stops before such a pc, after its first
 * instruction, and exits to it -- a constant exit, which chains -- rather
 * than translating a second copy of the code there. Measured on the
 * F746 at 96 KB, 66% of what ARMv7-M CoreMark translated and 34% of
 * PowerPC's was guest code already in a resident block, mostly blocks
 * entered part-way through another and running on through its tail
 * (docs/backend/thumb2.md). A block translated before an entry inside
 * it was seen still holds that code; the next translation of it, after
 * an eviction, stops there. All four translators ask: where the buffer
 * holds the working set the stop only splits blocks (RV32 and G4MH
 * CoreMark at 64 KB, about 4%), and where it does not it is worth 9-45%.
 * False outside a translation.
 */
bool emu_jit_entry_known(uint32_t pc);

/*
 * Whether this core's buffer has ever been full and compacted: past that a
 * translator that makes a second copy of code pays for it in evictions.
 */
bool emu_jit_has_compacted(void);

/* --- the dispatch loop -------------------------------------------- */

emu_run_reason_t emu_jit_run(emu_cpu_t *cpu, uint32_t budget, uint32_t *retired,
                             const emu_jit_ops_t *ops);

#ifdef __cplusplus
}
#endif

#endif /* EMU_JIT_H */
