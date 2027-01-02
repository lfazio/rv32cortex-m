/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_jit.c - The half of a JIT that is neither the guest ISA nor the host.
 *
 * See emu_jit.h for what this owns and why. The short version: everything
 * that three independently written JITs did identically, including the
 * mistakes.
 */

#include "emu/emu_ir_bytes.h" /* EMU_JIT_BYTE_STATS: what blocks share */
#include "emu/emu_jit.h"
#include "emu/emu_lock.h"

#include <string.h>

/*
 * Whether the buffer can be allocated here. A hosted build maps it with
 * the execute bit set; a microcontroller has no such call and the
 * platform hands one in instead. Defined either way rather than only when
 * true, so that -Wundef catches a misspelling at the #if below rather
 * than silently taking the wrong branch.
 */
#if defined(__linux__) && !defined(EMU_JIT_STATIC_BUFFER)
#include <sys/mman.h>
#define EMU_JIT_MMAP 1
#else
#define EMU_JIT_MMAP 0
#endif

/* ------------------------------------------------------------------ */
/* Sizes                                                               */
/* ------------------------------------------------------------------ */

/*
 * How many blocks and how large a hash.
 *
 * These are host-sized, not target-sized. The Thumb-2 backend uses 256 of
 * each because on a microcontroller those bytes come out of the guest's
 * RAM; on a host the same numbers made CoreMark flush nineteen times in a
 * run, and constant retranslation is exactly what hides a translator bug
 * behind a fresh translation.
 */
#if defined(EMU_HOST_JIT_THUMB2)
/*
 * Microcontroller sizes. These tables are .bss, and on a target every byte
 * of them is a byte the guest does not get: at the host figures below they
 * are 192 KB, which is more RAM than the part this runs on has to spare.
 * The build says how many (CMakeLists.txt, EMU_JIT_BLOCKS).
 */
#ifndef EMU_JIT_MAX_BLOCKS
#define EMU_JIT_MAX_BLOCKS EMU_JIT_BLOCKS
#endif
#ifndef EMU_JIT_HASH_SIZE
#define EMU_JIT_HASH_SIZE EMU_JIT_BLOCKS
#endif
_Static_assert((EMU_JIT_BLOCKS & (EMU_JIT_BLOCKS - 1u)) == 0u,
               "EMU_JIT_BLOCKS is a mask's size too: a power of two");
#ifndef EMU_JIT_BLOCK_RESERVE
#define EMU_JIT_BLOCK_RESERVE 512u
#endif
#else
/*
 * Host sizes. There is no tension here -- the tables cost a machine with
 * gigabytes nothing -- and being generous matters: at 256 blocks CoreMark
 * flushed nineteen times in a run, and constant retranslation is exactly
 * what hides a translator bug behind a fresh translation.
 *
 * **The block table should never be the tighter of the two limits**, and
 * at 8192 it was. Blocks are keyed on the address space, so every process
 * an operating system starts translates its code afresh, and a Linux boot
 * running udev holds tens of thousands of blocks at once. At 8192 the
 * table filled while the 32 MiB code buffer was a fifth used: 2,578
 * compactions evicting 13.7M blocks, translation 81% of host time, the
 * guest at a median 4.8 M instructions/s. At 65536 it is 111
 * compactions, with the code buffer full first -- about 41,000 blocks of
 * ~800 bytes -- and the median is 9.7 M/s. Boot to a login prompt went
 * from 202 s to 109 s
 * -- with virtio-blk's GET_ID answered; without that, udev waits out a
 * 120 s settle timeout either way and the two sizes measure 202 and 188.
 *
 * 72 bytes a block, so 4.5 MiB of table and 256 KiB of hash: .bss, and
 * only touched as far as it is used -- except that a flush clears the
 * whole hash, which is in the figure above.
 */
#ifndef EMU_JIT_MAX_BLOCKS
#define EMU_JIT_MAX_BLOCKS 65536u
#endif
#ifndef EMU_JIT_HASH_SIZE
#define EMU_JIT_HASH_SIZE 65536u
#endif
#ifndef EMU_JIT_BLOCK_RESERVE
#define EMU_JIT_BLOCK_RESERVE 8192u
#endif
#endif

/*
 * Buckets in the index of blocks by the guest page they start on, which
 * is what lets a page invalidation visit the blocks on that page instead
 * of every block there is. A quarter of the pc hash: blocks are a few
 * to a page.
 */
#ifndef EMU_JIT_PAGE_HASH_SIZE
#define EMU_JIT_PAGE_HASH_SIZE (EMU_JIT_HASH_SIZE / 4u)
#endif

EMU_PER_CORE emu_jit_layout_t emu_jit_layout;
EMU_PER_CORE const void *emu_jit_block_arg;

/*
 * `used`: Thumb-2's stub, in top-level asm, is the reader LTO cannot
 * see, and without it the table was dropped and the link failed.
 */
#if defined(__GNUC__)
#define JIT_ASM_READ __attribute__((used))
#else
#define JIT_ASM_READ
#endif
/* Read by every computed jump, so pinned with the core state. */
JIT_ASM_READ EMU_PER_CORE emu_jit_ibtc_t
    emu_jit_ibtc[EMU_JIT_IBTC_SIZE] EMU_HOT_DATA;
JIT_ASM_READ EMU_PER_CORE emu_jit_ibtc_state_t emu_jit_ibtc_state EMU_HOT_DATA;

/* Read by the backends' stubs at every check past the cap: pinned. */
JIT_ASM_READ EMU_PER_CORE emu_jit_cap_state_t emu_jit_cap_state EMU_HOT_DATA;
uint32_t emu_jit_cap_min = 65536u;

/* The backend's stub return; NULL, no stub, and nothing filled. */
static EMU_PER_CORE const uint8_t *g_ibtc_miss;
/* What an empty entry's hit count points at. */
static EMU_PER_CORE uint16_t g_ibtc_sink;

/* Every entry empty: an odd pc no block has, aimed at the stub's return. */
static void ibtc_reset(void)
{
    if (g_ibtc_miss == NULL) {
        return;
    }
    for (uint32_t i = 0; i < EMU_JIT_IBTC_SIZE; i++) {
        emu_jit_ibtc[i].pc = 1u;
        emu_jit_ibtc[i].block = 0u;
        emu_jit_ibtc[i].context = 0u;
        emu_jit_ibtc[i].entry = g_ibtc_miss;
        emu_jit_ibtc[i].hits = &g_ibtc_sink;
    }
}

void emu_jit_ibtc_set_miss(const void *miss)
{
    g_ibtc_miss = (const uint8_t *)miss;
    ibtc_reset();
}

typedef struct {
    uint64_t context; /* see emu_jit_hot_t::context. 64 bytes a
                       * block to 72 on Cortex-M: 2 KiB at 256      */
    uint32_t guest_pc;
    emu_jit_layout_t layout; /* how its exits may be chained   */
    uint8_t *code;
    uint32_t len; /* bytes, so compaction can move it      */
    /*
     * Both sixteen bits, so the page index's chain fits where they were:
     * a 76-byte entry made every lookup's index a multiply where a 72-byte
     * one is two adds, and PowerPC CoreMark paid a million host
     * instructions for it. A block has at most EMU_IR_MAX_INSNS
     * operations, so at most that many instructions; the hit count only
     * ever chooses one of HIT_BINS.
     */
    uint16_t insns; /* guest instructions this block retires */
    uint16_t hits; /* entries since the last ageing pass, saturating */
    int32_t next; /* hash chain, -1 terminates             */
    int32_t pnext; /* page index chain, -1 terminates       */
#if EMU_JIT_BYTE_STATS
    uint32_t guest_end; /* exclusive; 0 unknown: emu_ir_bytes_note_end */
#endif
} jit_block_t;

/* Not in a stats build, which holds guest_end as well: it measures
 * bytes, and is no build to time. */
#if !EMU_JIT_BYTE_STATS
_Static_assert(sizeof(jit_block_t) <= 72u,
               "a block entry outgrew its 72 bytes");
#endif

/*
 * Hit counts are bucketed rather than compared directly, so choosing what
 * to retain is a histogram walk instead of a sort.
 */
#define HIT_BINS 16u

static uint32_t hit_bin(uint32_t hits)
{
    return (hits >= HIT_BINS) ? (HIT_BINS - 1u) : hits;
}

/*
 * Everything below that a translation or a dispatch writes is
 * EMU_PER_CORE: one cache per core under EMU_SMP, the one global
 * otherwise. See emu_types.h.
 */
static EMU_PER_CORE uint8_t *g_code;
static EMU_PER_CORE uint32_t g_code_size;
static EMU_PER_CORE uint32_t g_code_used;
static EMU_PER_CORE bool g_owned; /* mapped by us, or handed over? */

#if EMU_SMP
/*
 * The two big tables, allocated per core rather than thread-local: as
 * TLS they were 4.9 MB, which glibc carves out of *every* thread's stack
 * -- idle tasks and the tick thread included -- and pthread_create
 * refused the first 32 KB one. One pointer per core instead, mapped
 * with the code buffer. The board build keeps its arrays.
 */
typedef struct {
    jit_block_t blocks[EMU_JIT_MAX_BLOCKS];
    int32_t hash[EMU_JIT_HASH_SIZE];
    int32_t phash[EMU_JIT_PAGE_HASH_SIZE];
} jit_tables_t;
static EMU_PER_CORE jit_tables_t *g_tables;
#define g_blocks (g_tables->blocks)
#define g_hash (g_tables->hash)
#define g_phash (g_tables->phash)
#else
/*
 * The two hash tables are read by every dispatch that is not chained,
 * and are pinned with the core state (EMU_HOT_DATA, the F746's DTCM):
 * with the code buffer first in DTCM they would otherwise fall behind
 * the 4 KB D-cache, and RV32 CoreMark moved 2.7% with where .bss began
 * (13.23 and 13.59 host cycles an instruction; pinned, 13.10 and
 * 13.09). The blocks themselves stay in .bss: pinned too, their 18 KB
 * came out of the code's share of DTCM and cost PowerPC and ARMv7-M,
 * whose working sets are larger, 2.7% and 1.1%.
 */
static jit_block_t g_blocks[EMU_JIT_MAX_BLOCKS];
static int32_t g_hash[EMU_JIT_HASH_SIZE] EMU_HOT_DATA;
static int32_t g_phash[EMU_JIT_PAGE_HASH_SIZE] EMU_HOT_DATA;
#endif
/* The most pages past its first that any live block reaches. */
static EMU_PER_CORE uint32_t g_max_span;
static EMU_PER_CORE uint32_t g_block_count;

EMU_PER_CORE uint8_t *emu_jit_cursor;
EMU_PER_CORE uint8_t *emu_jit_limit;
EMU_PER_CORE bool emu_jit_overflow;

#define g_emit emu_jit_cursor
#define g_emit_end emu_jit_limit
#define g_overflow emu_jit_overflow

static EMU_PER_CORE uint32_t g_generation;
static EMU_PER_CORE bool g_have_generation;

static EMU_PER_CORE emu_jit_stats_t g_stats;

#if EMU_SMP
#include <stdatomic.h>

/*
 * The size the backend asked for. A core whose thread has no buffer yet
 * maps its own on the first slice it runs (emu_jit_run), rather than
 * falling back to the interpreter for the whole run -- which is what
 * per-core state does by default, silently, since only the thread that
 * ran the backend's init has a buffer. Written once by that init,
 * before any core's task exists.
 */
static uint32_t g_want_bytes;

/*
 * Every core's counters, so a report adds them up rather than showing
 * whichever core happened to print it. Registered when a core maps its
 * buffer; read between rounds, when no core is running.
 */
#define JIT_MAX_CORES 32u
typedef struct {
    emu_jit_stats_t *stats;
    uint32_t *blocks;
    uint32_t *used;
    uint32_t *size;
} jit_core_ref_t;
static jit_core_ref_t g_core_ref[JIT_MAX_CORES];
static unsigned g_core_refs;
static emu_lock_t g_core_ref_lock = EMU_LOCK_INIT;

/* Bumped by emu_jit_flush_all; each core compares on entry, and where
 * its frontend asks (emu_jit_flush_pending). */
static atomic_uint g_flush_epoch;
static EMU_PER_CORE unsigned g_seen_epoch;

static void register_core(void)
{
    emu_lock(&g_core_ref_lock);
    if (g_core_refs < JIT_MAX_CORES) {
        g_core_ref[g_core_refs++] = (jit_core_ref_t){
            &g_stats, &g_block_count, &g_code_used, &g_code_size};
    }
    emu_unlock(&g_core_ref_lock);
    g_seen_epoch = atomic_load_explicit(&g_flush_epoch, memory_order_acquire);
}
#endif

/* ------------------------------------------------------------------ */
/* Code buffer                                                         */
/* ------------------------------------------------------------------ */

uint32_t emu_jit_code_bytes(void)
{
    return g_code_size;
}

#if EMU_SMP && !EMU_JIT_MMAP
/*
 * Several cores and nothing to map memory with: a table each here, and a
 * piece each of the buffer that the platform gave, taken by whoever comes.
 */
#ifndef EMU_JIT_CORES
#define EMU_JIT_CORES 1u
#endif
static jit_tables_t g_table_of[EMU_JIT_CORES];
static uint8_t *g_pool;
static uint32_t g_pool_bytes;
static atomic_uint g_pool_taken;

void emu_jit_set_pool(void *mem, uint32_t bytes)
{
    g_pool = (uint8_t *)mem;
    g_pool_bytes = bytes;
    emu_jit_flush_all(); /* a backend chosen again: whoever has a piece */
}

static bool take_piece(void)
{
    if (g_pool == NULL ||
        atomic_load_explicit(&g_pool_taken, memory_order_relaxed) >=
            EMU_JIT_CORES) {
        return false;
    }
    const unsigned k =
        atomic_fetch_add_explicit(&g_pool_taken, 1u, memory_order_relaxed);

    if (k >= EMU_JIT_CORES) {
        return false;
    }
    g_tables = &g_table_of[k];
    emu_jit_set_buffer(g_pool + (size_t)k * g_pool_bytes, g_pool_bytes);
    register_core();
    return true;
}
#endif

void emu_jit_set_buffer(void *mem, uint32_t bytes)
{
    g_code = (uint8_t *)mem;
    g_code_size = bytes;
    g_owned = false;
    emu_jit_flush();
}

bool emu_jit_init(uint32_t bytes)
{
#if EMU_SMP
    if (g_want_bytes == 0u) {
        g_want_bytes = bytes;
    }
#endif
    if (g_code != NULL) {
        return true;
    }
#if EMU_JIT_MMAP
    /*
     * Writable and executable at once, which a hardened host may refuse.
     * The alternative is mprotect between translating and running; the
     * honest note is that nothing here runs guest-controlled data as code
     * that the interpreter would not also have executed.
     */
    void *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        return false;
    }
#if EMU_SMP
    void *t = mmap(NULL, sizeof(jit_tables_t), PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

    if (t == MAP_FAILED) {
        (void)munmap(p, bytes);
        return false;
    }
    g_tables = (jit_tables_t *)t;
#endif
    g_code = (uint8_t *)p;
    g_code_size = bytes;
    g_owned = true;
    emu_jit_flush();
#if EMU_SMP
    register_core();
#endif
    return true;
#elif EMU_SMP
    return take_piece();
#else
    /* No mapping available: the platform must supply the buffer. */
    (void)bytes;
    return false;
#endif
}

#ifdef EMU_JIT_PROFILE
static uint32_t prof_now(void)
{
#if defined(__ARM_ARCH_7EM__)
    return *(volatile uint32_t *)0xE0001004u; /* DWT CYCCNT */
#else
    return 0u;
#endif
}
#endif

/* ------------------------------------------------------------------ */
/* Blocks                                                              */
/* ------------------------------------------------------------------ */

/*
 * The context is mixed in, not just compared.
 *
 * **Leaving it out turns the chain into a linked list.** Blocks that
 * differ only by context -- the same user address under a dozen
 * processes, the same address in user and in kernel -- would hash to one
 * bucket and be told apart only by the compare, so a lookup walks every
 * one of them. Under Linux that was measured at roughly 383ns per block
 * entry, which is about fifteen hundred cycles to find a block.
 *
 * The shift keeps the pc's own bits where they were, so a guest with a
 * single context hashes exactly as before.
 */
static uint32_t ctx_fold(uint64_t context)
{
    /*
     * Both halves reach the hash, and a context whose high word is zero
     * folds to its low word unchanged. The high word is multiplied first
     * so that it cannot cancel against a low word that happens to equal
     * it.
     */
    return (uint32_t)context ^ ((uint32_t)(context >> 32) * 0x9E3779B9u);
}

static uint32_t pc_hash(uint32_t pc, uint64_t context)
{
    return ((pc >> 1) ^ (ctx_fold(context) * 2654435761u)) &
           (EMU_JIT_HASH_SIZE - 1u);
}

/* ------------------------------------------------------------------ */
/* Invalidating one page                                               */
/* ------------------------------------------------------------------ */

/*
 * The guest pages a block was translated from.
 *
 * Derived rather than recorded: the framework is told how many guest
 * instructions a block retires, not how many bytes it spans, so the end
 * is bounded by four bytes an instruction. That over-estimates for any
 * guest with compressed encodings, which invalidates a superset -- the
 * safe direction, and bounded, because a block of a dozen instructions
 * reaches at most two pages either way.
 */
#define JIT_PAGE_SHIFT 12u

static uint32_t block_page_lo(const jit_block_t *b)
{
    return b->guest_pc >> JIT_PAGE_SHIFT;
}

/* emu_jit_ops_t::insn_bytes, of the frontend whose blocks these are. */
static EMU_PER_CORE uint32_t g_insn_bytes = 4u;

static uint32_t block_page_hi(const jit_block_t *b)
{
    const uint64_t span =
        (b->insns != 0u) ? ((uint64_t)b->insns * g_insn_bytes - 1u) : 0u;
    const uint64_t end = (uint64_t)b->guest_pc + span;

    /* Clamped, so a block at the top of memory does not wrap to page 0. */
    return (end > 0xFFFFFFFFull) ? (0xFFFFFFFFu >> JIT_PAGE_SHIFT)
                                 : (uint32_t)(end >> JIT_PAGE_SHIFT);
}

/*
 * The page index: every live block, chained from the bucket of the page
 * it starts on. A page invalidation walks the buckets of the pages it
 * names -- and of the pages up to g_max_span before them, whose blocks
 * may run onto it -- instead of the whole table.
 *
 * **It was the whole table**, and for RV32's SFENCE.VMA that is cheap
 * enough. A PowerPC guest refilling its TLB from a miss handler retires
 * a page per refill: CoreMark with two refill entries makes 26,652, and
 * scanning every block for each was 35% of all host instructions --
 * slower than flushing everything, which is what it replaced.
 */
static uint32_t page_bucket(uint32_t page)
{
    return page & (EMU_JIT_PAGE_HASH_SIZE - 1u);
}

static void page_insert(uint32_t index)
{
    jit_block_t *const b = &g_blocks[index];
    const uint32_t lo = block_page_lo(b);
    const uint32_t span = block_page_hi(b) - lo;

    b->pnext = g_phash[page_bucket(lo)];
    g_phash[page_bucket(lo)] = (int32_t)index;
    if (span > g_max_span) {
        g_max_span = span;
    }
}

static void rebuild_pages(void)
{
    for (uint32_t i = 0; i < EMU_JIT_PAGE_HASH_SIZE; i++) {
        g_phash[i] = -1;
    }
    g_max_span = 0u;
    for (uint32_t i = 0; i < g_block_count; i++) {
        if (g_blocks[i].code != NULL) {
            page_insert(i);
        } else {
            g_blocks[i].pnext = -1;
        }
    }
}

/* Take the block out of its hash bucket so nothing can enter it again. */
static void unhash(uint32_t idx)
{
    jit_block_t *const b = &g_blocks[idx];
    const uint32_t bucket = pc_hash(b->guest_pc, b->context);
    int32_t *link = &g_hash[bucket];

    while (*link >= 0) {
        if ((uint32_t)*link == idx) {
            *link = b->next;
            b->next = -1;
            return;
        }
        link = &g_blocks[*link].next;
    }
}

/*
 * Retire every block whose guest bytes may lie on pages page_lo to
 * page_hi: a block counts as covering every page from its pc's to the
 * one its last possible byte is on.
 */
/*
 * Retire one block, so nothing can enter it again: unhashed, and its
 * entry turned into a jump to its own exit for the blocks chained into
 * it. False if that could not be done one block at a time and every
 * block went instead.
 */
static bool retire_one(uint32_t index, const emu_jit_ops_t *ops)
{
    jit_block_t *const b = &g_blocks[index];

    /*
     * A block nothing can jump into needs no patch: link_exit
     * refuses a target that is not chainable, so unhashing is the
     * whole of it.
     */
    if (b->layout.chainable) {
        const uint32_t body = (b->layout.tail > b->layout.chain_entry)
                                  ? b->layout.tail - b->layout.chain_entry
                                  : 0u;

        if (body < ops->jump_bytes) {
            /*
             * No room to turn the entry into a jump, so inbound
             * links cannot be made harmless one block at a time.
             * Discarding everything is the correct answer and this
             * is the only path that needs it.
             */
            emu_jit_flush();
            return false;
        }
        ops->emit_jump(b->code + b->layout.chain_entry,
                       b->code + b->layout.tail);
    }

    unhash(index);
    ibtc_reset();
    /*
     * Retired, not reclaimed. The bytes stay until compaction, which
     * drops anything unreachable; freeing here would need the code
     * after it to move, and something may be executing it right now.
     */
    b->code = NULL;
    b->hits = 0u;
    g_stats.page_invalidations++;
    return true;
}

/* Wider than this many pages, the walk is longer than the table. */
#define JIT_PAGE_WALK_MAX 64u

/*
 * Retire every block whose guest bytes may lie on pages page_lo to
 * page_hi: a block counts as covering every page from its pc's to the
 * one its last possible byte is on.
 */
static void retire_pages(uint32_t page_lo, uint32_t page_hi,
                         const emu_jit_ops_t *ops)
{
    if (ops->emit_jump == NULL || ops->jump_bytes == 0u) {
        emu_jit_flush(); /* the host cannot retire one block */
        return;
    }

    /*
     * **The emitters' patchers decline while the overflow flag is up.**
     * Nothing is being emitted here, so the flag is meaningless -- and
     * left alone it would make a patch silently not happen, which is
     * the one outcome that must not be possible: an inbound chained jump
     * would then run the stale body.
     *
     * translate_once clears it when an attempt ends, and the hooks no
     * longer go through the guarded patchers at all. This site was the
     * first to know and for a long time the only one: compact() calls
     * the same hooks and had no such line, which is how a compaction
     * caused by an overflow came to unlink nothing. It stays because
     * emu_jit_emit_begin is public, so a lowering driven from outside
     * the dispatch loop can still leave the flag set.
     */
    g_overflow = false;

    if (page_hi - page_lo < JIT_PAGE_WALK_MAX) {
        const uint32_t first =
            (page_lo > g_max_span) ? page_lo - g_max_span : 0u;

        for (uint32_t p = first;; p++) {
            int32_t *link = &g_phash[page_bucket(p)];

            while (*link >= 0) {
                const uint32_t i = (uint32_t)*link;
                jit_block_t *const b = &g_blocks[i];

                /*
                 * Retired already, which only a wide range leaves chained
                 * and rebuild_pages then unchains: dropped here as well,
                 * because retiring it again would patch through a null
                 * code pointer.
                 */
                if (b->code == NULL) {
                    *link = b->pnext;
                    b->pnext = -1;
                    continue;
                }
                /* The bucket also holds pages a multiple of its count away. */
                if (block_page_lo(b) == p && block_page_hi(b) >= page_lo) {
                    *link = b->pnext;
                    b->pnext = -1;
                    if (!retire_one(i, ops)) {
                        return; /* flushed, index and all */
                    }
                    continue;
                }
                link = &b->pnext;
            }
            if (p == page_hi) {
                break;
            }
        }
        return;
    }

    for (uint32_t i = 0; i < g_block_count; i++) {
        const jit_block_t *const b = &g_blocks[i];

        if (b->code == NULL || page_hi < block_page_lo(b) ||
            page_lo > block_page_hi(b)) {
            continue;
        }
        if (!retire_one(i, ops)) {
            return;
        }
    }
    rebuild_pages(); /* the retired are still chained */
}

void emu_jit_invalidate_page(uint32_t vaddr, const emu_jit_ops_t *ops)
{
    retire_pages(vaddr >> JIT_PAGE_SHIFT, vaddr >> JIT_PAGE_SHIFT, ops);
}

/* ------------------------------------------------------------------ */
/* The negative cache                                                  */
/* ------------------------------------------------------------------ */

/*
 * Which pcs the translator has already refused.
 *
 * **`declined` was the largest single term in a Linux run**: 636.8M
 * attempts against 638.7M interpreted instructions, 99.7%, each one a
 * full translation that produced nothing and was thrown away. The
 * reason a pc declines is a property of the code there -- an opcode no
 * backend lowers, a fetch that faults -- so asking a second time gets
 * the same answer for the same work.
 *
 * Keyed on the context as well as the pc, because the bytes at a
 * virtual address depend on the address space; the same pc under a
 * different satp is a different question.
 *
 * **Invalidated by an epoch rather than by clearing.** Every path that
 * could make a declined pc translatable again -- a generation change, a
 * FENCE.I, guest code being rewritten -- reaches emu_jit_flush, and a
 * Linux boot flushes 129,285 times. A memset of this table per flush
 * would be a new cost proportional to the old one; bumping a counter is
 * not.
 */
/*
 * A power of two, and not one to take RAM back from: on the F446, whose
 * 32 KB buffer evicts, 512 entries made RV32 CoreMark 13% slower and 256
 * 50% (2026-12-24) -- the counts below are what keeps cold and thrashing
 * code out of the buffer, and a collision forgets one.
 */
#define JIT_NEG_SIZE 1024u

/*
 * The context is sixteen bits of a hash of the block key, not the key,
 * and that is a choice rather than an oversight: a false hit here costs
 * one pc being interpreted until the next flush -- never a wrong answer,
 * because the interpreter is always right -- while storing the 32-bit
 * fold cost a microcontroller 4 KiB of the guest's RAM, and the whole key
 * would cost 8. The block table is the opposite case and compares all 64
 * bits.
 */
/*
 * **Two answers in one table**, because on a microcontroller every entry
 * is the guest's RAM: whether this pc declined, and how often it has
 * missed the block table while not yet hot (emu_jit_set_hot_threshold).
 * `tag` is the context's hash in its top half, the epoch in the next
 * byte and that count in the last, with JIT_SEEN_DECLINED meaning the
 * translator refused it.
 */
#define JIT_SEEN_DECLINED 0xFFu
#define JIT_SEEN_EPOCH_MAX 0xFFu
/*
 * And a third: how often compaction has evicted this pc's block, as
 * JIT_SEEN_EVICTED | count, until the count reaches the thrash limit and
 * the entry becomes JIT_SEEN_THRASH -- interpreted, as a declined pc is,
 * until the marks are forgotten (emu_jit_set_thrash_evictions). Miss
 * counts stay below 0x80, which is why the hot threshold is 127 at most.
 */
#define JIT_SEEN_THRASH 0xFEu
#define JIT_SEEN_EVICTED 0x80u
#define JIT_SEEN_EVICTED_MAX 0x7Du

static EMU_PER_CORE struct {
    uint32_t pc;
    uint32_t tag;
} g_neg[JIT_NEG_SIZE];

/*
 * Beside each entry, how many instructions its pc ran before the first
 * jump the last time it was interpreted to one (interp_to_jump), so the
 * next time runs them in one call rather than one call each. 0 when not
 * known. A hint, never trusted: a stretch whose branch goes the other way
 * this time runs past it, which costs a block entry, never a wrong
 * answer -- the interpreter runs whatever it is given -- and the run
 * still ends at a jump.
 */
static EMU_PER_CORE uint8_t g_neg_run[JIT_NEG_SIZE];

/*
 * Starts at 1 so that a zeroed table -- epoch 0 everywhere -- reads as
 * empty rather than as a valid entry for pc 0.
 */
static EMU_PER_CORE uint32_t g_neg_epoch = 1u;

/* Shared by every core: it is configuration, set before a run. */
static uint32_t g_hot_threshold = EMU_JIT_HOT_THRESHOLD;

/*
 * Whether this core's buffer has had to compact: the hot threshold
 * applies only from then on (emu_jit_set_hot_threshold).
 */
static EMU_PER_CORE bool g_hot_armed;

void emu_jit_set_hot_threshold(uint32_t misses)
{
    g_hot_threshold = (misses < 1u) ? 1u : (misses > 127u) ? 127u : misses;
    g_hot_armed = false; /* this core waits for a compaction again */
}

bool emu_jit_has_compacted(void)
{
    return g_hot_armed;
}

/* Shared by every core, as the hot threshold is. */
static uint32_t g_thrash_evictions = EMU_JIT_THRASH_EVICTIONS;

/* Dispatches interpreted for thrashing pcs since the marks were last
 * forgotten. */
static EMU_PER_CORE uint32_t g_thrash_interps;

/* Marks this compaction may still make: EMU_JIT_THRASH_MARKS each. */
static EMU_PER_CORE uint32_t g_thrash_marks_left;

void emu_jit_set_thrash_evictions(uint32_t evictions)
{
    g_thrash_evictions =
        (evictions > JIT_SEEN_EVICTED_MAX) ? JIT_SEEN_EVICTED_MAX : evictions;
}

uint32_t emu_jit_hot_threshold(void)
{
    return g_hot_threshold;
}

static uint32_t neg_slot(uint32_t pc, uint32_t context)
{
    /*
     * Multiply and take the *high* bits, rather than masking the low
     * ones.
     *
     * The first version was `(pc >> 1) & (SIZE - 1)`, which reads only
     * bits 1..10 of the address -- so any two pcs 0x800 apart share a
     * slot and evict each other. That is not a rare collision, it is
     * every pair of declined addresses at the same offset in different
     * pages, which is precisely the shape guest code has. A unit test
     * using 0x8000 and 0x9000 caught it: the second evicted the first
     * and the first was translated a second time.
     *
     * Multiplying by a 32-bit odd constant carries every input bit
     * upward, so the top bits depend on the whole address.
     *
     * A collision is only ever a wasted translation -- the pc and the
     * context are compared before the entry is believed -- so this is a
     * question of how often, not of whether the answer is right.
     */
    uint32_t h = (pc >> 1) ^ (context * 2654435761u);

    h *= 2654435761u;
    return (h >> 16) & (JIT_NEG_SIZE - 1u);
}

/* A tag of this epoch and context, its count 0. High bits of a product,
 * for neg_slot's reason: contexts differ in a few bits anywhere. */
static uint32_t seen_tag(uint32_t context)
{
    return ((context * 2654435761u) & 0xFFFF0000u) | (g_neg_epoch << 8);
}

/* This epoch's answer for (pc, context): 0 if none, else the count or
 * JIT_SEEN_DECLINED. */
static uint32_t seen_get(uint32_t s, uint32_t pc, uint32_t context)
{
    const uint32_t count = g_neg[s].tag ^ seen_tag(context);

    return (count <= 0xFFu && g_neg[s].pc == pc) ? count : 0u;
}

static void seen_set(uint32_t s, uint32_t pc, uint32_t context, uint32_t v)
{
    const uint32_t tag = seen_tag(context) | v;

    if (g_neg[s].pc != pc || ((g_neg[s].tag ^ tag) >> 16) != 0u) {
        g_neg_run[s] = 0u; /* another pc's stretch */
    }
    g_neg[s].pc = pc;
    g_neg[s].tag = tag;
}

/* This epoch's entry for the pc: JIT_SEEN_DECLINED and JIT_SEEN_THRASH
 * say interpret it, anything else is a count. */
static uint32_t seen_of(uint32_t pc, uint64_t key)
{
    const uint32_t context = ctx_fold(key);

    return seen_get(neg_slot(pc, context), pc, context);
}

/*
 * Compaction has evicted this block: count it, and give the pc up once
 * it has been evicted often enough. A collision costs another pc's entry,
 * as everywhere in this table; never a wrong answer. Out of line:
 * compaction is inlined into the dispatcher, which runs from ITCM.
 */
static EMU_NOINLINE void evict_note(uint32_t pc, uint64_t key)
{
    if (g_thrash_evictions == 0u) {
        return;
    }

    const uint32_t context = ctx_fold(key);
    const uint32_t s = neg_slot(pc, context);
    const uint32_t v = seen_get(s, pc, context);
    uint32_t n;

    if (v == JIT_SEEN_DECLINED || v == JIT_SEEN_THRASH) {
        return;
    }
    n = ((v & JIT_SEEN_EVICTED) != 0u) ? (v & ~JIT_SEEN_EVICTED) + 1u : 1u;
    if (n >= g_thrash_evictions && g_thrash_marks_left != 0u) {
        g_thrash_marks_left--;
        seen_set(s, pc, context, JIT_SEEN_THRASH);
        g_stats.thrashed++;
    } else if (n >= g_thrash_evictions) {
        /* At the limit: marked at a later compaction if still evicted. */
        seen_set(s, pc, context, JIT_SEEN_EVICTED | (n - 1u));
    } else {
        seen_set(s, pc, context, JIT_SEEN_EVICTED | n);
    }
}

static void neg_note(uint32_t pc, uint64_t key)
{
    const uint32_t context = ctx_fold(key);

    seen_set(neg_slot(pc, context), pc, context, JIT_SEEN_DECLINED);
}

/*
 * One more miss for a pc with no block. True once it has missed often
 * enough to be translated.
 *
 * The count is *not* stored on the miss that crosses the threshold, so
 * it stays one short: a block of a hot pc that compaction later evicts
 * is retranslated on its next miss rather than warming up again, which
 * is right -- it was hot. A flush starts every count again, because it
 * says nothing about which code is still hot.
 *
 * A collision loses another pc's count, or its declined mark; the cost
 * is a warm-up repeated or a translation retried, never a wrong answer.
 */
static bool heat_bump(uint32_t s, uint32_t pc, uint32_t context)
{
    if (g_hot_threshold <= 1u || !g_hot_armed) {
        return true;
    }

    const uint32_t n = seen_get(s, pc, context) + 1u;

    if (n >= g_hot_threshold) {
        return true;
    }
    seen_set(s, pc, context, n);
    return false;
}

static void neg_invalidate(void)
{
    g_neg_epoch++;
    if (g_neg_epoch > JIT_SEEN_EPOCH_MAX) {
        /*
         * Wrapped, so stale entries would read as current. Once in 255
         * flushes: a Linux boot's 129,000 clear 9 KB 507 times.
         */
        memset(g_neg, 0, sizeof(g_neg));
        memset(g_neg_run, 0, sizeof(g_neg_run));
        g_neg_epoch = 1u;
    }
}

void (*emu_jit_dump_hook)(void);

void emu_jit_flush(void)
{
#if EMU_SMP
    if (g_tables == NULL) {
        return; /* this core has translated nothing to discard */
    }
#endif
    if (emu_jit_dump_hook != NULL && g_block_count != 0u) {
        emu_jit_dump_hook();
    }
    for (uint32_t i = 0; i < EMU_JIT_HASH_SIZE; i++) {
        g_hash[i] = -1;
    }
    for (uint32_t i = 0; i < EMU_JIT_PAGE_HASH_SIZE; i++) {
        g_phash[i] = -1;
    }
    g_max_span = 0u;
    g_block_count = 0u;
    g_code_used = 0u;
    ibtc_reset();
    g_stats.flushes++;
    neg_invalidate();
}

void emu_jit_flush_all(void)
{
#if EMU_SMP
    g_seen_epoch =
        atomic_fetch_add_explicit(&g_flush_epoch, 1u, memory_order_acq_rel) +
        1u;
#endif
    emu_jit_flush();
}

#if EMU_SMP
void emu_jit_flush_pending(void)
{
    const unsigned epoch =
        atomic_load_explicit(&g_flush_epoch, memory_order_acquire);

    if (EMU_UNLIKELY(epoch != g_seen_epoch)) {
        g_seen_epoch = epoch;
        emu_jit_flush();
    }
}
#endif

void emu_jit_retry_refused(void)
{
    neg_invalidate();
}

void emu_jit_invalidate_range(uint32_t lo, uint32_t hi,
                              const emu_jit_ops_t *ops)
{
    if (hi < lo) {
        return;
    }
    retire_pages(lo >> JIT_PAGE_SHIFT, hi >> JIT_PAGE_SHIFT, ops);
    /*
     * And what was refused there. A pc whose fetch faulted is declined,
     * and a mapping is exactly what makes it translatable: a miss
     * handler maps the page and returns to the instruction that missed.
     * emu_jit_flush did this for every TLB write when that was all there
     * was; without it a refilled page would be interpreted until
     * something else flushed.
     *
     * **Only there**, for a narrow range. The epoch would forget every
     * refusal, the miss handler's own among them -- it is SPR moves the
     * translator declines -- and each refill would then try to translate
     * the handler again, instruction by instruction: 188,773 attempts in
     * CoreMark's 26,652 refills.
     */
    if (hi - lo >= (JIT_PAGE_WALK_MAX << JIT_PAGE_SHIFT)) {
        neg_invalidate();
        return;
    }
    const uint32_t span = hi - lo;

    for (uint32_t k = 0u; k < JIT_NEG_SIZE; k++) {
        if (g_neg[k].pc - lo <= span) { /* one compare: lo <= pc <= hi */
            g_neg[k].tag = 0u; /* epoch 0 is never the current one */
        }
    }
}

/*
 * Chained, not direct-mapped.
 *
 * A one-entry bucket looks adequate -- the table is far larger than the
 * number of live blocks -- but a collision there does not cost a probe, it
 * *hides* a block: the loser is unreachable while still occupying its code
 * and its table slot, so it is translated again, and again, until the next
 * flush. Two hot blocks landing in one bucket retranslate each other every
 * time round the loop.
 *
 * Measured on CoreMark, where the working set is 19 blocks in a 256-entry
 * table and this still happened: 1977 translations against 1465, 205
 * compactions against 131. Nothing computed a wrong answer, which is why
 * the chain has to be here rather than remembered.
 */
static void chain_insert(uint32_t index)
{
    const uint32_t h =
        pc_hash(g_blocks[index].guest_pc, g_blocks[index].context);

    g_blocks[index].next = g_hash[h];
    g_hash[h] = (int32_t)index;
}

static void rebuild_hash(void)
{
    for (uint32_t i = 0; i < EMU_JIT_HASH_SIZE; i++) {
        g_hash[i] = -1;
    }
    for (uint32_t i = 0; i < g_block_count; i++) {
        chain_insert(i);
    }
    rebuild_pages();
}

/*
 * Point every chained exit back at its own block's tail.
 *
 * **Called whenever a block can move or die**, which here is compaction
 * -- it relocates the survivors and drops the rest, so a jump from a
 * surviving block into a moved or evicted one becomes a jump into
 * whatever now occupies those bytes. There is no test that would catch
 * that: the guest executes something, and what it executes depends on
 * what the allocator happened to put there.
 *
 * A flush needs none of this. It empties the table, so no block is
 * reachable and no stale jump inside one can be executed.
 */
static void unlink_all(const emu_jit_ops_t *ops)
{
    ibtc_reset();
    if (ops->patch_link == NULL) {
        return;
    }
    for (uint32_t i = 0; i < g_block_count; i++) {
        jit_block_t *const b = &g_blocks[i];

        /* Retired by a page invalidation; its code is already a jump. */
        if (b->code == NULL) {
            continue;
        }
        for (uint32_t k = 0; k < b->layout.nlink; k++) {
            if ((b->layout.link_site[k] & EMU_JIT_LINKED) != 0u) {
                /* Back where an unlinked exit goes, to be linked again. */
                b->layout.link_site[k] &= (uint16_t)~EMU_JIT_LINKED;
                ops->patch_link(b->code + b->layout.link_site[k],
                                b->code + b->layout.tail +
                                    b->layout.unlinked);
            }
        }
    }
}

/*
 * Link the exit the previous block took, now that its target is known.
 *
 * Done here rather than at translation because the target usually does
 * not exist yet: a block is built, runs, and only then is its successor
 * translated. Waiting until both are present links exactly the edges a
 * guest actually takes, and costs two compares on the dispatch that
 * would have happened anyway.
 */
/*
 * lookup() without counting a hit: compaction is not an entry, nor is a
 * search for the exit to link.
 */
static jit_block_t *find_block(uint32_t pc, uint64_t context)
{
    for (int32_t i = g_hash[pc_hash(pc, context)]; i >= 0;
         i = g_blocks[i].next) {
        if (g_blocks[i].guest_pc == pc && g_blocks[i].context == context) {
            return &g_blocks[i];
        }
    }
    return NULL;
}

/* An unlinked exit of `from` to `to`, linked; false if it has none. */
static bool link_one(jit_block_t *from, const jit_block_t *to,
                     const emu_jit_ops_t *ops)
{
    for (uint32_t k = 0; k < from->layout.nlink; k++) {
        uint16_t *const site = &from->layout.link_site[k];

        if ((*site & EMU_JIT_LINKED) == 0u &&
            from->layout.link_pc[k] == to->guest_pc) {
            ops->patch_link(from->code + *site,
                            to->code + to->layout.chain_entry);
            *site |= EMU_JIT_LINKED;
            g_stats.links++;
            return true;
        }
    }
    return false;
}

/*
 * Point an exit to `to` at it, starting with the block the dispatcher
 * entered, which returned through an unlinked exit
 * (EMU_JIT_RET_UNLINKED). **Not only that block's**: the dispatcher
 * knows the block it called, not the one that returned, and when the
 * first chained into others the exit taken may be a later block's.
 * Looking at `from` alone linked nothing then -- or another of its exits
 * to the same pc -- and that later exit went through the dispatcher on
 * every pass: a G4MH loop cut into three blocks dispatched each of them
 * 92,000 times. So the blocks `from`'s linked exits lead to are asked
 * too, a few hops deep; linking any exit to `to` is right, a link only
 * skipping the dispatcher.
 *
 * **Only within one context.** A chain never changes it -- the context
 * moves on the interpreter fallback and on traps, neither of which
 * leaves a block by a chained exit -- so a `to` in another one was
 * reached some other way, an interrupt taken in between, and linking
 * an exit to it would run a block made for other state.
 */
#define JIT_LINK_SEARCH 8u /* blocks asked, `from` first */

static void link_exit(jit_block_t *from, const jit_block_t *to,
                      const emu_jit_ops_t *ops)
{
    jit_block_t *queue[JIT_LINK_SEARCH];
    uint32_t head = 0u;
    uint32_t tail = 0u;

    if (ops->patch_link == NULL || from == NULL || !to->layout.chainable ||
        to->context != from->context) {
        return;
    }
    queue[tail++] = from;
    while (head < tail) {
        jit_block_t *const cur = queue[head++];

        if (link_one(cur, to, ops)) {
            return;
        }
        /* Breadth first along its linked exits: either may be the path. */
        for (uint32_t k = 0; k < cur->layout.nlink; k++) {
            jit_block_t *nb;
            bool seen = false;

            if ((cur->layout.link_site[k] & EMU_JIT_LINKED) == 0u ||
                tail == JIT_LINK_SEARCH) {
                continue;
            }
            nb = find_block(cur->layout.link_pc[k], cur->context);
            for (uint32_t i = 0; i < tail && nb != NULL; i++) {
                seen = seen || queue[i] == nb;
            }
            if (nb != NULL && !seen) {
                queue[tail++] = nb;
            }
        }
    }
    g_stats.link_missed++;
}

static jit_block_t *lookup(uint32_t pc, uint64_t context)
{
    for (int32_t i = g_hash[pc_hash(pc, context)]; i >= 0;
         i = g_blocks[i].next) {
        if (g_blocks[i].guest_pc == pc && g_blocks[i].context == context) {
            if (g_blocks[i].hits != UINT16_MAX) {
                g_blocks[i].hits++;
            }
            return &g_blocks[i];
        }
    }
    return NULL;
}

static bool g_chain_heat = EMU_JIT_CHAIN_HEAT != 0;

/* Set by emu_jit_unchain, consumed by the next emu_jit_run. */
static EMU_PER_CORE bool g_unchain;

void emu_jit_unchain(void)
{
    g_unchain = true;
}

emu_run_reason_t emu_jit_step(emu_cpu_t *cpu, const emu_jit_ops_t *ops)
{
    uint32_t n = 0u;
    const emu_run_reason_t r = ops->interp->run(cpu, 1u, &n);

    if (ops->after_interp != NULL) {
        ops->after_interp(cpu);
    }
    return r;
}

void emu_jit_set_chain_heat(bool on)
{
    g_chain_heat = on;
}

/*
 * A block entered through a chain is never looked up, so its own count
 * says it is cold however often it runs: the body of a hot loop is
 * reached from the block before it by a patched jump, and only that
 * block is counted. Retention by count then evicts the loop body and
 * keeps the block that jumps into it.
 *
 * So before ranking, every block a linked exit leads to is given at
 * least the count of the block that exits to it -- along every linked
 * edge, until nothing changes or eight passes have run. Compaction-time
 * only: nothing is added to a dispatch or to emitted code.
 */
static void chain_heat(void)
{
    bool moved = true;

    for (unsigned pass = 0u; moved && pass < 8u; pass++) {
        moved = false;
        for (uint32_t i = 0; i < g_block_count; i++) {
            const jit_block_t *const a = &g_blocks[i];

            if (a->code == NULL) {
                continue;
            }
            for (uint32_t k = 0; k < a->layout.nlink; k++) {
                if ((a->layout.link_site[k] & EMU_JIT_LINKED) == 0u) {
                    continue;
                }
                jit_block_t *const t =
                    find_block(a->layout.link_pc[k], a->context);

                if (t != NULL && t->code != NULL && t->hits < a->hits) {
                    t->hits = a->hits;
                    moved = true;
                }
            }
        }
    }
}

/*
 * Reclaim space by discarding the least-used blocks and sliding the rest
 * down, rather than throwing the whole cache away.
 *
 * This matters most where the cache is smallest. On a microcontroller a
 * full flush at every exhaustion means the hot working set is retranslated
 * continuously; the policy below -- retain by hit count, with a budget so
 * there is room to translate afterwards, and an ageing pass so a block
 * that was hot long ago cannot hold its place forever -- was measured on
 * that target and is carried here unchanged.
 *
 * Only sound for relocatable code; see emu_jit_ops_t.
 */
static void compact(const emu_jit_ops_t *ops)
{
    uint32_t bytes[HIT_BINS];
    uint32_t count[HIT_BINS];
#ifdef EMU_JIT_PROFILE
    const uint32_t t0 = prof_now();
#endif

    if (emu_jit_dump_hook != NULL) {
        emu_jit_dump_hook();
    }

    if (g_chain_heat) {
        chain_heat();
    }
    memset(bytes, 0, sizeof(bytes));
    memset(count, 0, sizeof(count));
    for (uint32_t i = 0; i < g_block_count; i++) {
        if (g_blocks[i].code == NULL) {
            continue; /* retired; its bytes are about to be reclaimed */
        }
        bytes[hit_bin(g_blocks[i].hits)] += g_blocks[i].len;
        count[hit_bin(g_blocks[i].hits)]++;
    }

    /*
     * Walk from hottest to coldest, taking bins while they fit -- in the
     * buffer, and in the table, whichever of the two is what was full
     * (space_low). By bytes alone a full table of short blocks was all
     * retained, and the caller, finding no more room than before, threw
     * every one of them away: ARMv7-M's CoreMark on the F746 once its code
     * was 3% smaller, 989 translations for 481 and 5% slower.
     *
     * Of the bin that does not fit, what does is kept too, first come:
     * nearly all of a working set is in the last bin, and to take whole bins
     * alone was to discard all of it whenever it was over the budget --
     * 35,665 translations of the same CoreMark, at the table's budget.
     */
    const uint32_t budget =
        g_code_size - (g_code_size / 4u) - EMU_JIT_BLOCK_RESERVE;
    const uint32_t most = EMU_JIT_MAX_BLOCKS - EMU_JIT_MAX_BLOCKS / 4u;
    uint32_t acc = 0u;
    uint32_t taken = 0u;
    uint32_t threshold = HIT_BINS; /* nothing retained by default */

    for (int32_t b = (int32_t)HIT_BINS - 1; b >= 0; b--) {
        if (acc + bytes[b] > budget || taken + count[b] > most) {
            break;
        }
        acc += bytes[b];
        taken += count[b];
        threshold = (uint32_t)b;
    }

    const uint32_t part = threshold - 1u; /* the bin that is kept in part */

    /*
     * Never retain blocks that have run only once: they are as likely to
     * be first-execution noise as working set, and keeping them is what
     * filled the cache in the first place.
     */
    if (threshold < 2u) {
        threshold = 2u;
    }

    g_thrash_marks_left = EMU_JIT_THRASH_MARKS;

    /*
     * Before anything moves. A surviving block's chained jump points
     * into another block's code, and compaction relocates or discards
     * that other block.
     */
    unlink_all(ops);

    uint8_t *dst = g_code;
    uint32_t kept = 0u;

    /* Blocks are appended by a bump allocator, so this array is already in
     * increasing code-address order and dst never overtakes the source. */
    for (uint32_t i = 0; i < g_block_count; i++) {
        jit_block_t b = g_blocks[i];

        /*
         * Retired by a page invalidation. Dropped here rather than left
         * to the hit threshold, because rebuild_hash below re-adds every
         * survivor -- so a retired block kept by a low threshold would
         * become findable again, which is the one thing invalidation
         * must not allow.
         */
        if (b.code == NULL) {
            continue;
        }

        const uint32_t bin = hit_bin(b.hits);
        const bool some = bin == part && bin >= 2u && acc + b.len <= budget && taken < most;

        if (some) {
            acc += b.len;
            taken++;
        } else if (bin < threshold) {
            g_stats.evictions++;
            evict_note(b.guest_pc, b.context);
            continue;
        }
        dst = (uint8_t *)(((uintptr_t)dst + 3u) & ~(uintptr_t)3u);
        if (dst != b.code) {
            memmove(dst, b.code, b.len);
        }
        b.code = dst;
        b.hits >>= 1; /* age */
        dst += b.len;
        g_blocks[kept++] = b;
    }

    g_block_count = kept;
    g_code_used = (uint32_t)(dst - g_code);
    rebuild_hash();
    ibtc_reset(); /* every survivor moved, and its index with it */

    /* Every survivor moved, so the whole live range is freshly written. */
    if (ops->sync != NULL) {
        ops->sync(g_code, g_code_used);
    }
    g_stats.compactions++;
    g_hot_armed = true;
#ifdef EMU_JIT_PROFILE
    g_stats.cyc_compact += prof_now() - t0;
#endif
}

/* ------------------------------------------------------------------ */
/* Emitting                                                            */
/* ------------------------------------------------------------------ */

void emu_jit_emit_begin(void *buf, uint32_t bytes)
{
    g_emit = (uint8_t *)buf;
    g_emit_end = g_emit + bytes;
    g_overflow = false;
}

void emu_jit_rewind(uint8_t *to)
{
    if (to >= g_code && to <= g_emit) {
        g_emit = to;
    }
}

void emu_jit_note_no_chain_slot(void)
{
    g_stats.no_chain_slot++;
}

void emu_jit_get_stats(emu_jit_stats_t *out)
{
    g_stats.blocks = g_block_count;
    g_stats.code_used = g_code_used;
    g_stats.code_size = g_code_size;
#if EMU_SMP
    /* Every field is a uint32_t count or size, so the total is the sum. */
    _Static_assert(sizeof(emu_jit_stats_t) % sizeof(uint32_t) == 0u,
                   "emu_jit_stats_t must be uint32_t fields");
    uint32_t sum[sizeof(emu_jit_stats_t) / sizeof(uint32_t)] = {0};

    emu_lock(&g_core_ref_lock);
    for (unsigned i = 0u; i < g_core_refs; i++) {
        emu_jit_stats_t one = *g_core_ref[i].stats;
        uint32_t w[sizeof(sum) / sizeof(sum[0])];

        one.blocks = *g_core_ref[i].blocks;
        one.code_used = *g_core_ref[i].used;
        one.code_size = *g_core_ref[i].size;
        memcpy(w, &one, sizeof(w));
        for (size_t k = 0u; k < sizeof(sum) / sizeof(sum[0]); k++) {
            sum[k] += w[k];
        }
    }
    const unsigned n = g_core_refs;

    emu_unlock(&g_core_ref_lock);
    if (n != 0u) {
        memcpy(out, sum, sizeof(*out));
        return;
    }
#endif
    *out = g_stats;
}

/* ------------------------------------------------------------------ */
/* Translation                                                         */
/* ------------------------------------------------------------------ */

/* True when the block table or the code buffer has no room for a block. */
static bool space_low(void)
{
    return g_block_count >= EMU_JIT_MAX_BLOCKS ||
           g_code_used + EMU_JIT_BLOCK_RESERVE >= g_code_size;
}

/*
 * One translation attempt into the space that is there.
 *
 * Returns NULL two ways that must not be confused, which is what the
 * caller below is for: the translator declined (ordinary and frequent --
 * every interpreted instruction lands here), or it ran off the end of the
 * buffer, which is a reclaim signal.
 *
 * **Which of the two is returned in `overflowed`, and the emitter's own
 * flag is cleared before this returns.** That flag describes an emission
 * in progress: the patchers consult it so that a slot past the end of
 * the buffer is not written through. It used to be left set for the
 * caller to read, and the caller's next move on an overflow is
 * compact() -- which unlinks every chained exit through a host hook
 * that reaches those same patchers. They wrote nothing, unlink_all
 * marked every exit unlinked regardless, and the surviving blocks were
 * moved with their jumps still aimed at blocks that had been evicted.
 * The attempt is over when this returns, so its flag is too.
 */
#if EMU_JIT_BYTE_STATS
/*
 * What the block just entered shares with those already resident in the
 * same context: whether a block entered part-way through another holds a
 * second copy of its tail, which is the question when a buffer does not
 * hold its working set. The largest single overlap, so a run of three
 * counts once; a scan of every block, which a stats build can afford.
 */
static void note_overlap(const jit_block_t *nb, uint32_t self)
{
    const uint32_t p = nb->guest_pc;
    const uint32_t e = nb->guest_end;
    uint32_t dup = 0u;
    int partway = 0;

    if (e <= p) {
        return;
    }
    for (uint32_t i = 0; i < self; i++) {
        const jit_block_t *b = &g_blocks[i];

        if (b->code == NULL || b->context != nb->context ||
            b->guest_end <= b->guest_pc) {
            continue;
        }
        const uint32_t lo = (b->guest_pc > p) ? b->guest_pc : p;
        const uint32_t hi = (b->guest_end < e) ? b->guest_end : e;

        if (hi > lo) {
            if (hi - lo > dup) {
                dup = hi - lo;
            }
            if (b->guest_pc < p) {
                partway = 1;
            }
        }
    }
    emu_ir_bytes_overlap(
        e - p, dup, (uint32_t)((uint64_t)nb->len * dup / (e - p)), partway);
}
#endif

/* The translation in progress, for emu_jit_entry_known. */
static EMU_PER_CORE bool g_xlat_active;
static EMU_PER_CORE uint64_t g_xlat_context;

bool emu_jit_entry_known(uint32_t pc)
{
    if (!g_xlat_active) {
        return false;
    }
    /* Not lookup(): a translator asking must not count as a hit. */
    for (int32_t i = g_hash[pc_hash(pc, g_xlat_context)]; i >= 0;
         i = g_blocks[i].next) {
        if (g_blocks[i].guest_pc == pc &&
            g_blocks[i].context == g_xlat_context) {
            g_stats.entry_stops++;
            return true;
        }
    }
    /*
     * A miss counted or an eviction noted: both were entered. Not a pc
     * given up on, which is interpreted to its next jump and cannot be
     * chained to: a block stopped before one sent the code it would have
     * run translated through the dispatcher and the interpreter instead
     * -- G4MH CoreMark, 35% more block entries and 13.7% slower on the
     * F746. A declined one would stop the block by itself.
     */
    const uint32_t v = seen_of(pc, g_xlat_context);

    if (v != 0u && v != JIT_SEEN_DECLINED && v != JIT_SEEN_THRASH) {
        g_stats.entry_stops++;
        return true;
    }
    return false;
}

static jit_block_t *translate_once(emu_cpu_t *cpu, uint32_t pc,
                                   const emu_jit_ops_t *ops, uint64_t context,
                                   bool *overflowed)
{
    /* Blocks are entered by branching to them, so keep them aligned. */
    g_code_used = (g_code_used + 3u) & ~3u;

    g_emit = g_code + g_code_used;
    g_emit_end = g_code + g_code_size;
    g_overflow = false;

    uint8_t *const start = g_emit;
#ifdef EMU_JIT_PROFILE
    const uint32_t t0 = prof_now();
#endif
    memset(&emu_jit_layout, 0, sizeof(emu_jit_layout));

    g_xlat_active = true;
    g_xlat_context = context;
    if (ops->insn_bytes != 0u) {
        g_insn_bytes = ops->insn_bytes;
    }

    const uint32_t insns = ops->translate(cpu, pc);
    g_xlat_active = false;
#ifdef EMU_JIT_PROFILE
    g_stats.cyc_translate += prof_now() - t0;
#endif

    const bool ran_out = g_overflow;

    g_overflow = false;
    *overflowed = ran_out;

    if (insns == 0u || ran_out) {
        if (ran_out) {
            g_stats.overflowed++;
        } else {
            /*
             * Noted here and not in the caller, because this is the one
             * place that knows the attempt failed for a reason belonging
             * to the pc rather than to the buffer. An overflow must not
             * be remembered: nothing is wrong with that pc.
             */
            g_stats.declined++;
            neg_note(pc, context);
        }
        return NULL;
    }

    jit_block_t *const b = &g_blocks[g_block_count++];
    b->guest_pc = pc;
    b->context = context;
    b->layout = emu_jit_layout;
    b->code = start;
    b->len = (uint32_t)(g_emit - start);
    b->insns = (uint16_t)insns;
    b->hits = 0u;
#if EMU_JIT_BYTE_STATS
    b->guest_end = emu_ir_bytes_last_end();
    note_overlap(b, g_block_count - 1u);
#endif
    g_code_used = (uint32_t)(g_emit - g_code);
    chain_insert(g_block_count - 1u);
    page_insert(g_block_count - 1u);

    /* The code was written as data; make it fetchable. */
    if (ops->sync != NULL) {
        ops->sync(b->code, b->len);
    }

    g_stats.translations++;
    return b;
}

bool emu_jit_block_info(uint32_t i, uint32_t *guest_pc, const uint8_t **code,
                        uint32_t *len, uint32_t *insns)
{
    if (i >= g_block_count) {
        return false;
    }
    *guest_pc = g_blocks[i].guest_pc;
    *code = g_blocks[i].code;
    *len = g_blocks[i].len;
    *insns = g_blocks[i].insns;
    return true;
}

/*
 * Translate at `pc`, reclaiming space if that is what is standing in the
 * way.
 *
 * The three outcomes have to stay distinct. "The translator declined" is
 * the common case and must reclaim nothing -- compacting once per
 * interpreted divide is a pathology this project has already had, and it
 * retranslated the same blocks tens of thousands of times. "The buffer
 * overflowed" is the opposite: nothing is wrong with the pc, there is
 * simply no room, so the attempt has to be retried after compacting
 * rather than handed to the interpreter.
 *
 * Getting that second case wrong does not fail a test. It cost 65% of all
 * host cycles on CoreMark -- 957 full translations emitted and thrown
 * away, the guest creeping forward one interpreted instruction at a time
 * between them -- while every suite passed and the guest computed the
 * right answer.
 */
static jit_block_t *translate(emu_cpu_t *cpu, uint32_t pc, uint64_t context,
                              const emu_jit_ops_t *ops)
{
    bool overflowed = false;

    if (!space_low()) {
        jit_block_t *b = translate_once(cpu, pc, ops, context, &overflowed);
        if (b != NULL) {
            return b;
        }
        if (!overflowed) {
            return NULL; /* nothing here to translate */
        }
    }

    /*
     * Genuinely out of room. Keep the hot blocks if the emitted code can
     * be moved; otherwise there is nothing to do but start again.
     */
    if (ops->relocatable) {
        compact(ops);
        if (!space_low()) {
            jit_block_t *b =
                translate_once(cpu, pc, ops, context, &overflowed);
            if (b != NULL) {
                return b;
            }
            if (!overflowed) {
                return NULL;
            }
        }
    }

    /* Compaction could not free enough, or blocks cannot move. Start over. */
    emu_jit_flush();
    return translate_once(cpu, pc, ops, context, &overflowed);
}

/* ------------------------------------------------------------------ */
/* Dispatch                                                            */
/* ------------------------------------------------------------------ */

typedef uint32_t (*block_fn_t)(emu_cpu_t *, const void *);

/*
 * Turn the address of a translated block into something callable.
 *
 * On most hosts that is the identity. On Cortex-M it is not: the low bit
 * of a branch target selects the instruction set, and a Thumb-only core
 * takes a UsageFault rather than executing an ARM-state instruction. The
 * buffer is byte-addressed and its blocks are halfword-aligned, so that
 * bit is always clear and has to be put back.
 *
 * It lives here rather than in the frontend because it is a property of
 * the *host*, which is what this file knows about -- and because getting
 * it wrong does not produce a wrong answer to be caught by a test suite.
 * It faults on the first block entry, which is what the first framework
 * build of the Thumb-2 backend did: the banner printed and nothing else.
 */
static block_fn_t block_entry(const uint8_t *code)
{
#if defined(EMU_HOST_JIT_THUMB2)
    return (block_fn_t)(uintptr_t)((uintptr_t)code | 1u);
#else
    return (block_fn_t)(uintptr_t)code;
#endif
}

/*
 * The entry for the block about to run, for the computed exits that come
 * back for its pc (emu_jit_ibtc). Not a block that cannot be chained
 * into, whose exits must all pass through its tail.
 */
static EMU_NOINLINE void ibtc_fill(uint32_t pc, uint64_t context,
                                    jit_block_t *b)
{
    emu_jit_ibtc_t *const e = &emu_jit_ibtc[emu_jit_ibtc_index(pc)];

    if (g_ibtc_miss == NULL || !b->layout.chainable) {
        return;
    }
    e->pc = pc;
    e->block = (uint32_t)(b - g_blocks) + 1u;
    e->context = context;
    e->entry = (const uint8_t *)(uintptr_t)block_entry(
        b->code + b->layout.chain_entry);
    e->hits = &b->hits;
}

#ifdef EMU_JIT_DIFF
/*
 * Run a block, and where the frontend offers a reference, run that too
 * and compare.
 *
 * The reference goes first and its result is set aside, then the guest
 * state is put back and the compiled code runs on the same input. That
 * ordering matters: it is the compiled code's state the caller must be
 * left with, because the reference is the thing under suspicion of being
 * right, not the thing being executed.
 */
#ifndef EMU_JIT_DIFF_MAX
#define EMU_JIT_DIFF_MAX 1024u
#endif

static EMU_PER_CORE uint8_t g_diff_before[EMU_JIT_DIFF_MAX];
static EMU_PER_CORE uint8_t g_diff_want[EMU_JIT_DIFF_MAX];

/*
 * Reported by the platform; see the host runner. `off` is a byte offset
 * into the guest state, or EMU_JIT_DIFF_RETIRED for the retired count.
 */
#define EMU_JIT_DIFF_RETIRED 0xFFFFFFFFu
void emu_jit_diff_report(uint32_t pc, uint32_t off, uint32_t want,
                         uint32_t got);

/* The words past the state that is copied whole: put `from` in, what was there out. */
static void diff_swap(emu_cpu_t *cpu, const emu_jit_ops_t *ops,
                      const uint32_t *from, uint32_t *was)
{
    for (uint32_t i = 0; ops->diff_words != NULL && i < EMU_JIT_DIFF_WORDS; i++) {
        uint8_t *const at = (uint8_t *)cpu + ops->diff_words[i];

        if (ops->diff_words[i] != 0u) {
            if (was != NULL) {
                memcpy(&was[i], at, 4u);
            }
            if (from != NULL) {
                memcpy(at, &from[i], 4u);
            }
        }
    }
}

/* The word at `off`: is the compiled code's `a` what the reference had? */
static bool diff_same(const emu_jit_ops_t *ops, uint32_t pc, uint32_t off,
                      uint32_t e, uint32_t a)
{
    if (ops->diff_flags_mask != 0u && off == ops->diff_flags_offset) {
        a &= ops->diff_flags_mask; /* the rest is undefined: flags_alone */
        e &= ops->diff_flags_mask;
    }
    if (a != e) {
        emu_jit_diff_report(pc, off, e, a);
    }
    return a == e;
}

static uint32_t run_block_checked(emu_cpu_t *cpu, const jit_block_t *b,
                                  const emu_jit_ops_t *ops, bool fresh)
{
    /*
     * Only a block that was *just* translated can be checked.
     *
     * The reference runs the frontend's IR buffer, and that buffer holds
     * the last block translated -- not the last block entered. Blocks
     * are entered far more often than they are translated (104,686
     * against 356 on CoreMark), so checking on every entry compares a
     * block against a different block's IR and reports a stream of
     * mismatches that are all the harness's own fault.
     */
    if (!fresh || ops->diff_ref == NULL || ops->state_bytes == 0u ||
        ops->state_bytes > EMU_JIT_DIFF_MAX) {
        return block_entry(b->code)(cpu, emu_jit_block_arg);
    }

    const uint32_t pc = b->guest_pc;
    uint32_t words[EMU_JIT_DIFF_WORDS] = {0u};
    uint32_t want[EMU_JIT_DIFF_WORDS] = {0u};
    uint32_t want_n = 0u;

    memcpy(g_diff_before, cpu, ops->state_bytes);
    diff_swap(cpu, ops, NULL, words);
    if (!ops->diff_ref(cpu, &want_n)) {
        /* Declined -- restore and run normally, comparing nothing. */
        g_stats.diff_declined++;
        memcpy(cpu, g_diff_before, ops->state_bytes);
        diff_swap(cpu, ops, words, NULL);
        return block_entry(b->code)(cpu, emu_jit_block_arg);
    }
    g_stats.diff_checked++;
    memcpy(g_diff_want, cpu, ops->state_bytes);
    memcpy(cpu, g_diff_before, ops->state_bytes);
    diff_swap(cpu, ops, words, want);

    const uint32_t ret = block_entry(b->code)(cpu, emu_jit_block_arg);
    const uint32_t n = ret & ~EMU_JIT_RET_UNLINKED;

    const uint8_t *const got = (const uint8_t *)cpu;
    for (uint32_t off = 0; off + 4u <= ops->state_bytes; off += 4u) {
        uint32_t a, e;

        memcpy(&a, got + off, 4u);
        memcpy(&e, g_diff_want + off, 4u);
        if (!diff_same(ops, pc, off, e, a)) {
            return ret; /* the first divergence is the one */
        }
    }
    diff_swap(cpu, ops, NULL, words);
    for (uint32_t i = 0; ops->diff_words != NULL && i < EMU_JIT_DIFF_WORDS; i++) {
        if (ops->diff_words[i] != 0u &&
            !diff_same(ops, pc, ops->diff_words[i], want[i], words[i])) {
            return ret;
        }
    }
    if (n != want_n) {
        emu_jit_diff_report(pc, EMU_JIT_DIFF_RETIRED, want_n, n);
    }
    return ret; /* with EMU_JIT_RET_UNLINKED, for the dispatcher */
}
#endif /* EMU_JIT_DIFF */

/*
 * How many instructions one fallback may interpret.
 *
 * **Not an interrupt-latency knob**, unlike the loop cap: a frontend's
 * interpreter takes interrupts inside its own loop -- RV32 checks
 * `irq_dirty` every instruction -- so a longer batch delays nothing.
 * What it trades is *coverage*: the batch can run past the point where
 * translatable code resumes, and those instructions are interpreted
 * instead of becoming a block.
 *
 * Which is why the size adapts rather than being fixed. See the note on
 * `batch` in emu_jit_run.
 */
#ifndef EMU_JIT_FALLBACK_MAX
#define EMU_JIT_FALLBACK_MAX 64u
#endif

/* Did the interpreter stop for a reason that is the caller's to see? */
static inline bool stops(emu_run_reason_t r)
{
    return r == EMU_RUN_HALTED || r == EMU_RUN_WFI || r == EMU_RUN_BREAKPOINT;
}

/*
 * Interpret, when the translator declined or a guard is up.
 *
 * **One call per instruction was costing more than the instructions.**
 * This used to ask for exactly 1, so every declined instruction paid
 * the interpreter's whole run-loop entry -- the prologue, the hot-state
 * reload, the loop setup -- which the interpreter proper amortises over
 * a budget of thousands. Under Linux that is 228 million such calls in
 * a 600M-instruction run, and it is why 38% of instructions interpreted
 * cost far more than 38% of the interpreter's time.
 */
static emu_run_reason_t run_interp_batch(emu_cpu_t *cpu,
                                         const emu_jit_ops_t *ops,
                                         uint32_t *done, uint32_t budget,
                                         uint32_t batch)
{
    const uint32_t left = budget - *done;
    uint32_t want = (batch < left) ? batch : left;
    uint32_t n = 0u;

    if (want == 0u) {
        want = 1u;
    }

    const emu_run_reason_t r = ops->interp->run(cpu, want, &n);

    *done += n;
    g_stats.interp_fallbacks += n;
    /*
     * After the whole batch, not after each instruction. Everything the
     * key carries -- the rounding mode, FS, the PMP configuration, the
     * page-table generation, the privilege -- matters only to a
     * *translated block*, and none runs until this returns.
     */
    if (ops->after_interp != NULL) {
        ops->after_interp(cpu);
    }
    return r;
}

/*
 * A thrashing pc, interpreted up to its first jump.
 *
 * Not a batch of N: a batch stops wherever its count runs out, which is
 * the middle of a block, and the dispatcher then translates a new block
 * from there -- fresh code crowding the buffer the pc was given up to
 * relieve, and marked in its turn. Whetstone at 32 KB with batches gave
 * 1,412 marks for a cycle of 68 blocks, and ran no faster than the
 * interpreter. Stepping to the jump leaves the dispatcher at a block's
 * start, which is resident, marked, or worth translating.
 *
 * "A jump" is any step that does not move the pc forward by one
 * instruction -- at most 6 bytes in every frontend here -- so a trap or
 * an interrupt ends it too. A short forward branch reads as straight
 * on, which costs nothing.
 */
#define JIT_THRASH_RUN_MAX 256u

/*
 * Out of line, with the accounting: only a thrashing run reaches it, and
 * inlined into the dispatcher it cost Dhrystone -- which never thrashes
 * -- 0.8-1.1% on the F746 at three layouts.
 */
static EMU_NOINLINE emu_run_reason_t interp_to_jump(emu_cpu_t *cpu,
                                                    const emu_jit_ops_t *ops,
                                                    const uint32_t *pcp,
                                                    uint32_t *done,
                                                    uint32_t budget,
                                                    uint32_t slot)
{
    emu_run_reason_t r = EMU_RUN_BUDGET;
    uint32_t total = 0u;
    const uint32_t hint = g_neg_run[slot];

    /*
     * The stretch before the jump in one call, then one at a time to the
     * jump: each call pays the interpreter's entry, which stepping paid
     * per instruction -- RV32 Whetstone at 16 KB, 70% of it interpreted
     * this way, cost twice the interpreter's host instructions for each.
     */
    if (hint != 0u) {
        const uint32_t left = budget - *done;

        r = ops->interp->run(cpu, (hint < left) ? hint : left, &total);
    }
    for (;;) {
        if (stops(r) ||
            *done + total >= budget || total >= JIT_THRASH_RUN_MAX) {
            break;
        }
        const uint32_t before = *pcp;
        uint32_t n = 0u;

        r = ops->interp->run(cpu, 1u, &n);
        total += n;
        if (stops(r) || n == 0u) {
            break;
        }
        const uint32_t step = *pcp - before;

        if (step == 0u || step > ((g_insn_bytes > 6u) ? g_insn_bytes : 6u)) {
            /* Learnt once: what ran before the jump. */
            if (hint == 0u && total >= 2u && total <= 256u) {
                g_neg_run[slot] = (uint8_t)(total - 1u);
            }
            break;
        }
    }
    *done += total;
    g_stats.interp_fallbacks += total;
    if (ops->after_interp != NULL) {
        ops->after_interp(cpu);
    }
    return r;
}

static EMU_NOINLINE emu_run_reason_t run_interp_to_jump(emu_cpu_t *cpu,
                                           const emu_jit_ops_t *ops,
                                           const uint32_t *pcp, uint32_t *done,
                                           uint32_t budget, uint32_t slot)
{
    g_stats.thrash_cached++;
    /*
     * Forget, after a while, so that code which stopped thrashing -- the
     * program moved on, or what crowded it out did -- is translated
     * again. All the marks go together, by the epoch, as a flush takes
     * them.
     */
    if (++g_thrash_interps >= EMU_JIT_THRASH_RETRY) {
        g_thrash_interps = 0u;
        g_stats.thrash_retries++;
        neg_invalidate();
    }
    return interp_to_jump(cpu, ops, pcp, done, budget, slot);
}


/*
 * Inlined into the dispatcher, or out of line where EMU_JIT_CAP_HOT is
 * off: the dispatcher is in ITCM, which G4MH's F746 firmware had 160
 * bytes of to spare.
 *
 * Whether translated code may go on past the cap: everywhere but where
 * the count hook fires a timer and the frontend cannot say when, and in a
 * buffer of at least emu_jit_cap_min. Where it may not, the state is set
 * once -- a limit of 0, so the computed jumps' stub's check always stops
 * -- and nothing is paid a dispatch.
 */
#if defined(EMU_JIT_CAP_HOT) && !EMU_JIT_CAP_HOT
#define JIT_CAP_FN EMU_NOINLINE
#else
#define JIT_CAP_FN EMU_ALWAYS_INLINE /* into the dispatcher, wherever it lives */
#endif

static JIT_CAP_FN bool cap_begin(const emu_jit_ops_t *ops, const emu_jit_hot_t *hot)
{
    static const volatile bool k_irq_always = true;
    const bool on = (!ops->count_events || ops->count_horizon != NULL) &&
                    g_code_size >= emu_jit_cap_min;

    emu_jit_cap_state.irq = (hot->irq_pending != NULL) ? hot->irq_pending : &k_irq_always;
    if (!on) {
        emu_jit_cap_state.limit = 0u;
        emu_jit_cap_state.carried = 0u;
    }
    return on;
}

/* The limit for the block about to run: the outer cap, the call's budget
 * or the frontend's next timer, whichever is nearest. */
static JIT_CAP_FN void cap_arm(emu_cpu_t *cpu, const emu_jit_ops_t *ops, uint32_t left)
{
    uint32_t lim = (left < EMU_JIT_CAP_OUTER) ? left : EMU_JIT_CAP_OUTER;

    if (ops->count_horizon != NULL) {
        const uint32_t h = ops->count_horizon(cpu);

        if (h < lim) {
            lim = h;
        }
    }
    emu_jit_cap_state.limit = lim;
    emu_jit_cap_state.carried = 0u;
}

EMU_HOT_TEXT emu_run_reason_t emu_jit_run(emu_cpu_t *cpu, uint32_t budget,
                                          uint32_t *retired,
                                          const emu_jit_ops_t *ops)
{
    uint32_t done = 0u;
    emu_run_reason_t reason = EMU_RUN_BUDGET;

    if (g_code == NULL) {
#if EMU_SMP
        if (g_want_bytes == 0u || !emu_jit_init(g_want_bytes))
#endif
        {
            return ops->interp->run(cpu, budget, retired);
        }
    }
    emu_jit_flush_pending();

    /* Here because it needs the host's patcher, which arrives with ops. */
    if (EMU_UNLIKELY(g_unchain)) {
        g_unchain = false;
        unlink_all(ops);
    }

    /* Once per call, not per dispatch; see emu_jit_hot_t. */
    emu_jit_hot_t hot;
    memset(&hot, 0, sizeof(hot));
    ops->bind(cpu, &hot);
    const bool cap_on = cap_begin(ops, &hot);

    if (ops->is_idle != NULL && ops->is_idle(cpu)) {
        if (!ops->wake(cpu)) {
            if (retired != NULL) {
                *retired = 0u;
            }
            return EMU_RUN_WFI;
        }
    }

    /*
     * How much the next fallback may interpret in one go.
     *
     * **Adaptive, because a fixed size is wrong at both ends.** One
     * instruction per call is what made the fallback dominate; a large
     * fixed batch would interpret straight past the point where
     * translatable code resumes, and those instructions never become a
     * block.
     *
     * So it doubles while translation keeps failing -- a trap handler
     * full of CSR writes is hundreds of instructions the translator
     * will not take, and paying a call each is the case being fixed --
     * and resets to one the moment a block is found. That keeps the
     * common shape exact: a hot loop containing a single declined
     * instruction interprets exactly that instruction and translates
     * everything around it, which is what it did before.
     *
     * The overshoot is bounded by the batch at the point translation
     * resumes, which is at most the length of the stretch that
     * declined.
     */
    uint32_t batch = 1u;
    /*
     * The block this loop last called, if it returned through an exit
     * not yet linked (EMU_JIT_RET_UNLINKED), so that exit can be pointed
     * straight at its successor; NULL after any other return. Cleared
     * too whenever the guest did something other than fall out of a
     * block -- an interpreted instruction, an interrupt, a flush --
     * because then the edge about to be taken is not the one that exit
     * encodes.
     */
    jit_block_t *prev = NULL;
    /*
     * Whether a block has run in this call: only then is the next one
     * entered in emu_jit_ibtc. A caller that runs one block a call --
     * the gdb stub, unchained -- must not find a later call's block
     * jumping on into another through the table, which it emptied, and
     * which only a second block in one call can fill again.
     */
    bool ran = false;
    /* Where the context lies, for the stub; no context, no table. */
    const bool ibtc_ok = hot.context != NULL;

    if (ibtc_ok) {
        emu_jit_ibtc_state.ctx_off =
            (uint32_t)((const uint8_t *)hot.context - (const uint8_t *)cpu);
    }
    emu_jit_ibtc_state.missed = 0u; /* a miss of the last call's is stale */

    while (done < budget) {
        const uint8_t st = *hot.state;
        if (st != EMU_STATE_RUNNING) {
            reason = (st == EMU_STATE_HALTED) ? EMU_RUN_HALTED : EMU_RUN_WFI;
            break;
        }

        if (ops->take_irq != NULL &&
            (hot.irq_pending == NULL || *hot.irq_pending) &&
            ops->take_irq(cpu)) {
            if (!ops->irq_not_retired) {
                done++; /* as RV32's and PowerPC's interpreters count it */
            }
            prev = NULL;
            continue;
        }

        /*
         * Whatever the translator specialised on, checked here rather than
         * left to each backend. Every staleness bug this project has found
         * was a block outliving something it baked in, so the comparison
         * is unconditional and the flush is total: a JIT that is subtly
         * wrong is worth far less than one that is slightly slower.
         */
        if (hot.generation != NULL) {
            const uint32_t gen = *hot.generation;
            if (!g_have_generation || gen != g_generation) {
                if (g_have_generation && gen != g_generation) {
                    emu_jit_flush();
                    prev = NULL; /* every block it could name is gone */
                }
                g_generation = gen;
                g_have_generation = true;
            }
        }

        /*
         * State the emitted code cannot check for itself. Unlike the
         * generation above this is not a staleness question -- blocks stay
         * valid -- it simply must not run while the guard is up.
         */
        if (hot.blocked != NULL && *hot.blocked) {
            /*
             * A guard is long-lived -- Sdtrig stays armed -- so there is
             * nothing to be gained by creeping through it one
             * instruction at a time.
             */
            const emu_run_reason_t r =
                run_interp_batch(cpu, ops, &done, budget, batch);

            prev = NULL;
            if (batch < EMU_JIT_FALLBACK_MAX) {
                batch *= 2u;
            }
            if (stops(r)) {
                reason = r;
                break;
            }
            continue;
        }

        const uint32_t pc = *hot.pc;
        /*
         * Part of a block's identity, not a reason to throw blocks away.
         * See emu_jit_hot_t::context.
         */
        const uint64_t context = (hot.context != NULL) ? *hot.context : 0u;
        jit_block_t *b = lookup(pc, context);

        bool fresh = false;

        if (b == NULL) {
            /*
             * Do not ask again. The translator has already refused this
             * pc in this context and nothing has flushed since, so a
             * second attempt does the same work for the same answer --
             * and that work was 99.7% of the interpreted instructions in
             * a Linux boot.
             */
            const uint32_t ctx = ctx_fold(context);
            const uint32_t slot = neg_slot(pc, ctx);
            const uint32_t seen = seen_get(slot, pc, ctx);

            if (seen == JIT_SEEN_DECLINED || seen == JIT_SEEN_THRASH) {
                if (seen == JIT_SEEN_DECLINED) {
                    g_stats.declined_cached++;
                }

                const emu_run_reason_t r =
                    (seen == JIT_SEEN_THRASH)
                        ? run_interp_to_jump(cpu, ops, hot.pc, &done, budget,
                                             slot)
                        : run_interp_batch(cpu, ops, &done, budget, batch);

                prev = NULL;
                if (seen == JIT_SEEN_DECLINED && batch < EMU_JIT_FALLBACK_MAX) {
                    batch *= 2u;
                }
                if (stops(r)) {
                    reason = r;
                    break;
                }
                continue;
            }

            /*
             * Not hot yet: interpret up to the first jump and look again,
             * as a given-up pc is (interp_to_jump). Only a jump's target
             * comes back here to be counted -- a block's head -- where one
             * instruction at a time counted every pc on the way, and the
             * middle of a block could cross the threshold first and be
             * translated as a block of its own, overlapping the one from
             * the real head (docs/jit/tuning.md).
             */
            if (!heat_bump(slot, pc, ctx)) {
                const uint32_t before = done;
                const emu_run_reason_t r =
                    interp_to_jump(cpu, ops, hot.pc, &done, budget, slot);

                g_stats.cold += done - before;
                prev = NULL;
                if (stops(r)) {
                    reason = r;
                    break;
                }
                continue;
            }

            b = translate(cpu, pc, context, ops);
            fresh = (b != NULL);
            /* It may have compacted, which moved or dropped `prev`. */
            prev = NULL;
            if (b == NULL) {
                const emu_run_reason_t r =
                    run_interp_batch(cpu, ops, &done, budget, batch);

                prev = NULL;
                if (batch < EMU_JIT_FALLBACK_MAX) {
                    batch *= 2u;
                }
                if (stops(r)) {
                    reason = r;
                    break;
                }
                continue;
            }
        }

        /*
         * A block is about to run, so whatever declined is behind us:
         * the next decline is an isolated one until proven otherwise.
         *
         * **Here rather than beside the translation.** Resetting only
         * when a *fresh* block is built leaves the batch pegged at its
         * maximum in steady state, because a warm cache answers from
         * the lookup and translates nothing -- and the batch then runs
         * past translatable code every time. Measured: interpreted rose
         * from 228M to 443M and block entries fell from 99M to 22M,
         * which is a JIT quietly turning itself off.
         */
        batch = 1u;

        /*
         * Point the exit `prev` took at the block about to run. Both are
         * present and the context matched, which is the moment the edge
         * is known to be real.
         */
        if (prev != NULL) {
            link_exit(prev, b, ops);
        }

        const uint32_t charged0 = (hot.charged != NULL) ? *hot.charged : 0u;
#ifdef EMU_JIT_DIFF
        (void)ran;
        (void)ibtc_ok;
        (void)cap_on;
        const uint32_t ret = run_block_checked(cpu, b, ops, fresh);
#else
        (void)fresh; /* read by the differential checker alone */
        if (EMU_UNLIKELY(emu_jit_ibtc_state.missed != 0u)) {
            emu_jit_ibtc_state.missed = 0u;
            if (ran && ibtc_ok) {
                ibtc_fill(pc, context, b);
            }
        }
        emu_jit_ibtc_state.last = 0u;
        if (cap_on) {
            cap_arm(cpu, ops, budget - done);
        }
        const uint32_t ret = block_entry(b->code)(cpu, emu_jit_block_arg);
        ran = true;
#endif
#ifdef EMU_JIT_DIFF
        const uint32_t n = ret & ~EMU_JIT_RET_UNLINKED;
#else
        uint32_t n = ret & ~EMU_JIT_RET_UNLINKED;

        if (cap_on) {
            /* what the cap's checks took off the count as they went on */
            n += emu_jit_cap_state.carried;
        }
#endif

        /*
         * The exit to link is in this block or one its links lead to --
         * or, where the stub entered a block since, in that one or one
         * its links lead to: the search starts from the last such.
         */
        prev = ((ret & EMU_JIT_RET_UNLINKED) == 0u) ? NULL
               : (emu_jit_ibtc_state.last != 0u)
                   ? &g_blocks[emu_jit_ibtc_state.last - 1u]
                   : b;
        g_stats.block_entries++;

        /*
         * Charged as the interpreter would have charged it: what retired,
         * and what the block's helpers spent beside it
         * (emu_jit_hot_t::charged).
         *
         * And never nothing, unless the frontend says nothing is safe
         * (emu_jit_ops_t::fault_not_charged). A block that trapped on its
         * first instruction retires nothing, yet it made progress -- the
         * trap moved pc into a handler. Where a handler can fault at its
         * own vector for ever, charging the budget nothing for that spins
         * this loop while the guest runs on underneath, which no
         * instruction cap can break because the cap is the caller's.
         */
        const uint32_t charge =
            n + ((hot.charged != NULL) ? *hot.charged - charged0 : 0u);

        done += (charge != 0u || ops->fault_not_charged) ? charge : 1u;

        if (n != 0u && ops->count != NULL) {
            ops->count(cpu, n);
        }
    }

    /* Counted by the stub, where a stats struct is out of reach. */
    g_stats.ibtc_hits += emu_jit_ibtc_state.hits;
    emu_jit_ibtc_state.hits = 0u;
    g_stats.cap_continues += emu_jit_cap_state.passed;
    emu_jit_cap_state.passed = 0u;

    if (retired != NULL) {
        *retired = done;
    }
    return reason;
}
