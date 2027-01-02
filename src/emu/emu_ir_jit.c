/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_ir_jit.c - The IR-driven JIT, for any frontend on any host.
 *
 * One JIT per host, which is what the IR was built to make possible.
 * Before it there was one translator per frontend/host *pair* -- three
 * of them here and in the Thumb-2 directory, each carrying its own copy
 * of the same pipeline and the same block-cache adapters. Three
 * frontends and three hosts is nine such files, and every fix to the
 * shared parts has to be made nine times or not at all.
 *
 * What is left is the pipeline:
 *
 *     frontend->translate() -> emu_ir_optimise() -> emu_ir_lower()
 *
 * and the adapters onto emu_backend_t. Nothing here names a guest.
 * Everything a host cannot know arrives through emu_ir_frontend_t.
 *
 * The backends are instantiated by a macro rather than being one runtime
 * object because both frontends can be compiled in at once and each
 * needs its own emu_backend_t symbol for the frontend registry to point
 * at. The macro is the C way of saying "the same code, twice"; the
 * alternative is a global holding the current frontend, which would be
 * a mutable dependency between two things that are otherwise unrelated.
 */

#include "emu/emu_ir.h"

/*
 * The framework keeps a block's instruction count in sixteen bits and
 * derives the pages a block covers from it, so a block it could not hold
 * would be invalidated by too few pages. A block is at most this many IR
 * operations and every guest instruction is at least one.
 */
_Static_assert(EMU_IR_MAX_INSNS <= 0xFFFFu,
               "emu_jit.c's 16-bit instruction count cannot hold a block");
#include "emu/emu_ir_bytes.h"

#include <string.h>

#if EMU_HAVE_JIT

/*
 * One block of IR, reused across translations.
 *
 * Static rather than automatic because it is large -- a block's worth of
 * instructions and temporaries -- and translation is not reentrant: the
 * dispatch loop calls translate for one block at a time, and a helper
 * cannot re-enter it because helpers run inside an *already translated*
 * block.
 */
/* The host this was built for, so the banner does not have to lie. */
#if defined(EMU_HOST_JIT_THUMB2)
#include "emu/emu_thumb2.h" /* for t2_sync_code, below */
#define EMU_IR_JIT_SYNC t2_sync_code
#define EMU_IR_JIT_NAME "jit-ir-thumb2"

/*
 * Aim a chained exit at another block, or back at its own tail.
 *
 * The framework decides when; only the host knows how, because the
 * patch is an instruction encoding. B.W throughout here, so there is no
 * range to run out of.
 */
static void ir_patch_link(uint8_t *site, const uint8_t *target)
{
    /*
     * t2_write_branch, not t2_patch_branch: the site is in a committed
     * block. The patcher declines while the emitter has overflowed, and
     * an overflow is exactly when the framework compacts and calls this
     * to unlink -- so the guarded form unlinked nothing, and the blocks
     * were then moved with their jumps intact.
     */
    t2_write_branch(site, target, false);
    /*
     * The bytes just changed under an instruction side that may have
     * fetched them. Harmless on a part with no caches and not on a
     * Cortex-M7, where this is the difference between a jump and
     * arbitrary code.
     */
    t2_sync_code(site, 4u);
}
#define EMU_IR_JIT_PATCH_LINK ir_patch_link

/*
 * Write an unconditional jump over code that was not a branch.
 *
 * Different from patch_link, which rewrites the displacement of a
 * branch already emitted. This one *creates* one, which is what
 * retiring a block needs: its chain_entry is ordinary code and has to
 * become a jump to its own tail.
 *
 * T4 encodes +/-16 MB, and the code buffer is far smaller, so there is
 * no range to check.
 */
static void ir_emit_jump(uint8_t *at, const uint8_t *target)
{
    t2_write_branch(at, target, false); /* committed code, as above */
    t2_sync_code(at, 4u);
}
#define EMU_IR_JIT_EMIT_JUMP ir_emit_jump
#define EMU_IR_JIT_JUMP_BYTES 4u
#else
#include "emu/emu_x86_64.h" /* for x86_patch_rel32, below */
#define EMU_IR_JIT_NAME "jit-ir-x86-64"
/* x86 needs none: its caches are coherent with instruction fetch. */
#define EMU_IR_JIT_SYNC NULL

static void ir_patch_link(uint8_t *site, const uint8_t *target)
{
    /*
     * x86_write_rel32, not x86_patch_rel32: the site is in a committed
     * block, and the patcher declines while the emitter has overflowed
     * -- which is exactly when the framework compacts and calls this to
     * unlink. See the Thumb-2 hook above; it was the same defect.
     */
    x86_write_rel32(site, target);
}
#define EMU_IR_JIT_PATCH_LINK ir_patch_link

/*
 * As above: patch_link rewrites the displacement of a jump already
 * emitted, so on x86-64 it takes the address *after* the opcode. This
 * writes the opcode too, which is what turning ordinary code into a
 * jump requires.
 *
 * E9 rel32, and the displacement is relative to the next instruction --
 * which is (at + 1) + 4, exactly what x86_write_rel32 computes from the
 * slot it is given.
 */
static void ir_emit_jump(uint8_t *at, const uint8_t *target)
{
    at[0] = 0xE9u;
    x86_write_rel32(at + 1, target);
}
#define EMU_IR_JIT_EMIT_JUMP ir_emit_jump
#define EMU_IR_JIT_JUMP_BYTES 5u
#endif

static EMU_PER_CORE emu_ir_block_t g_ir;

/*
 * A code buffer for hosts that cannot map one.
 *
 * emu_jit_init allocates only where there is an mmap to allocate with;
 * on a microcontroller the platform supplies the memory, and if nobody
 * does, the framework runs everything on the interpreter and says so
 * only through the backend name. That is exactly what happened the first
 * time this file replaced the hand-written Thumb-2 translator: the board
 * printed "backend interp" and every test still passed.
 *
 * The size is the guest's RAM, so it is the microcontroller figure and
 * not the host one. EMU_JIT_CODE_BYTES dominates JIT performance on
 * this target -- see CLAUDE.md -- and the default is deliberately small.
 */
#if !defined(EMU_JIT_MMAP) || !EMU_JIT_MMAP
#ifndef EMU_IR_JIT_STATIC_BYTES
#define EMU_IR_JIT_STATIC_BYTES 12288u
#endif

/* One for each core that runs at once, on a board (emu_jit_set_pool). */
#if EMU_SMP && defined(EMU_JIT_CORES)
#define EMU_IR_JIT_PIECES EMU_JIT_CORES
_Static_assert(EMU_IR_JIT_STATIC_BYTES % 8u == 0u, "each piece is aligned");
#else
#define EMU_IR_JIT_PIECES 1u
#endif

/*
 * Where the buffer lands is the platform's business, not this file's.
 *
 * A microcontroller with a tightly-coupled instruction memory wants the
 * translated code *there*: it is the only memory the core fetches from
 * without crossing a bus, so it costs no wait states and does not
 * contend with the guest's own data traffic. The buffer holds nothing
 * across a reset -- every byte in it is written by the translator before
 * it is executed -- so the platform's section can be NOLOAD and the
 * image does not grow.
 *
 * Left undefined, this is an ordinary .bss array, which is what a host
 * and a part with no TCM both want. `EMU_JIT_CODE_SECTION` is a string
 * so the linker script chooses the name: the N6's ITCM (`.jitcode`), and
 * the F746's DTCM, first after the core state (`.bss.jitcode`, NOBITS by
 * its name and zeroed with the rest of .bss). The F746 can fetch from
 * its DTCM, and code there is not behind the 4 KB I-cache; left to .bss
 * ordering, which code had the 9 KB of DTCM the buffer then reached was
 * worth 19% of Dhrystone.
 */
#ifdef EMU_JIT_CODE_SECTION
__attribute__((section(EMU_JIT_CODE_SECTION)))
#endif
static uint8_t g_static_code[EMU_IR_JIT_PIECES][EMU_IR_JIT_STATIC_BYTES]
    __attribute__((aligned(8)));
#endif

/*
 * Offer the static buffer, where there is one. False means this host can
 * neither map memory nor was given any, and the framework will run the
 * interpreter -- which is correct, and slow, and worth noticing.
 */
static bool emu_ir_jit_static_buffer(void)
{
#if !defined(EMU_JIT_MMAP) || !EMU_JIT_MMAP
#if EMU_SMP && defined(EMU_JIT_CORES)
    emu_jit_set_pool(g_static_code, (uint32_t)sizeof(g_static_code[0]));
#else
    emu_jit_set_buffer(g_static_code, (uint32_t)sizeof(g_static_code[0]));
#endif
    return emu_jit_init((uint32_t)sizeof(g_static_code[0]));
#else
    return false;
#endif
}

/*
 * Translate at `pc` for `fe`.
 *
 * live_out is EMU_IR_F_ALL. The block ends where the frontend stopped
 * lowering, and whatever runs next -- the interpreter, a trap handler,
 * the next block -- may read any flag, so none are dead at the boundary.
 * Narrowing it would need the frontend to prove what follows reads, and
 * being wrong deletes a flag definition something depends on. A guest
 * with no flags pays nothing for this either way: it emits no
 * EMU_IR_SETF, so the pass finds nothing.
 */
#if defined(EMU_JIT_LOOP_CENSUS) && EMU_JIT_LOOP_CENSUS
#include <stdio.h>
#include <stdlib.h>

#define CENSUS_MAX 16384u
static emu_ir_census_t g_census[CENSUS_MAX];
static uint32_t g_ncensus;
emu_ir_census_t *emu_ir_census_cur;

static const char *census_shape_name(uint8_t k)
{
    static const char *const n[EMU_IR_LOOP_KINDS] = {
        "dot16", "dot16-f", "copy-nul", "copy", "fill", "affine", "no-call",
        "no-fp", "no-side", "no-carried", "no-addr", "no-exit", "no-flags",
    };

    return (k < EMU_IR_LOOP_KINDS) ? n[k] : "-";
}

/*
 * **The byte swaps, and which a pass could remove** (PowerPC's: a load
 * is LOAD then BSWAP, a store BSWAP then STORE, docs/frontend/ppc.md).
 * Each live swap is classified on the block as the passes leave it, and
 * counted each time it runs:
 *
 *   const   its operand is computed from constants alone -- a store of
 *           `li`, or of `lis` and `ori`: swap the constant at
 *           translation;
 *   pair    its operand is a swap of the same width -- a word loaded and
 *           stored back (a halfword's through the extension a 16-bit
 *           store ignores): the two cancel, and this one goes;
 *   cancel  nothing reads its value but equality compares against a
 *           constant and bitwise operations with one, ending in those:
 *           swap the constants instead;
 *   put     as `cancel`, but a guest register takes the value too --
 *           removable only if a later block never reads it, which no
 *           pass here can see;
 *   need    anything else: arithmetic, an ordered compare, an address.
 *
 * And by side: after a load, before a store, or neither.
 */
enum { SW_CONST, SW_PAIR, SW_CANCEL, SW_PUT, SW_NEED, SW_KINDS };
enum { SW_LOAD, SW_STORE, SW_OTHER, SW_SIDES };

uint64_t *emu_ir_swap_slot[EMU_IR_MAX_INSNS];
static uint64_t g_swaps[SW_SIDES][SW_KINDS][2]; /* [..][..][16, 32] */
static uint16_t g_sw_def[EMU_IR_MAX_TEMPS];
static bool g_sw_registered;

static const emu_ir_insn_t *sw_def(const emu_ir_block_t *b, uint16_t t)
{
    for (unsigned n = 0u; n < 64u; n++) {
        if (t >= EMU_IR_MAX_TEMPS || g_sw_def[t] == EMU_IR_NO_TEMP) {
            return NULL;
        }
        const emu_ir_insn_t *const in = &b->insn[g_sw_def[t]];

        if (in->op != (uint8_t)EMU_IR_MOV) {
            return in;
        }
        t = in->a;
    }
    return NULL;
}

/*
 * Whether t is computed from constants alone. `li` is CONST 0 and an
 * ADDI, `lis` and `ori` two more: nothing folds them into one CONST, so
 * the census follows them as a folding pass would.
 */
static bool sw_const_expr(const emu_ir_block_t *b, uint16_t t, unsigned depth)
{
    const emu_ir_insn_t *const d = sw_def(b, t);

    if (d == NULL || depth > 8u) {
        return false;
    }
    switch ((emu_ir_op_t)d->op) {
    case EMU_IR_CONST:
        return true;
    case EMU_IR_ADDI:
    case EMU_IR_ANDI:
    case EMU_IR_ORI:
    case EMU_IR_XORI:
    case EMU_IR_SHLI:
    case EMU_IR_SHRI:
    case EMU_IR_SARI:
    case EMU_IR_NOT:
    case EMU_IR_NEG:
        return sw_const_expr(b, d->a, depth + 1u);
    case EMU_IR_ADD:
    case EMU_IR_SUB:
    case EMU_IR_AND:
    case EMU_IR_OR:
    case EMU_IR_XOR:
        return sw_const_expr(b, d->a, depth + 1u) && sw_const_expr(b, d->b, depth + 1u);
    default:
        return false;
    }
}

static bool sw_is_const(const emu_ir_block_t *b, uint16_t t)
{
    return sw_const_expr(b, t, 0u);
}

/*
 * Whether every reader of t is one a swapped constant would serve: an
 * equality against a constant, a bitwise operation with one whose
 * readers are the same, a swap of the same width (its pair). `put`
 * says whether a guest register write is allowed too, and is set if
 * one was seen.
 */
static bool sw_readers_ok(const emu_ir_block_t *b, uint16_t t, uint8_t swop, bool allow_put,
                          bool *put, unsigned depth)
{
    if (depth > 8u) {
        return false;
    }
    for (uint32_t j = 0; j < b->count; j++) {
        const emu_ir_insn_t *const in = &b->insn[j];

        if (in->dead || (in->a != t && in->b != t && in->c != t)) {
            continue;
        }
        const uint16_t other = (in->a == t) ? in->b : in->a;

        switch ((emu_ir_op_t)in->op) {
        case EMU_IR_MOV:
            if (!sw_readers_ok(b, in->dst, swop, allow_put, put, depth + 1u)) {
                return false;
            }
            break;
        case EMU_IR_PUT:
            if (!allow_put) {
                return false;
            }
            *put = true;
            break;
        case EMU_IR_BSWAP32:
        case EMU_IR_BSWAP16:
            if (in->op != swop) {
                return false;
            }
            break;
        case EMU_IR_SETCC:
        case EMU_IR_EXIT_IF:
            if ((in->aux != (uint8_t)EMU_IR_C_EQ && in->aux != (uint8_t)EMU_IR_C_NE) ||
                in->c == t || !sw_is_const(b, other)) {
                return false;
            }
            break;
        case EMU_IR_AND:
        case EMU_IR_OR:
        case EMU_IR_XOR:
            if (in->c == t || !sw_is_const(b, other) ||
                !sw_readers_ok(b, in->dst, swop, allow_put, put, depth + 1u)) {
                return false;
            }
            break;
        case EMU_IR_ANDI:
        case EMU_IR_ORI:
        case EMU_IR_XORI:
            if (in->a != t || !sw_readers_ok(b, in->dst, swop, allow_put, put, depth + 1u)) {
                return false;
            }
            break;
        default:
            return false;
        }
    }
    return true;
}

/* Whether every reader of t is a store of 2 bytes taking it as the value. */
static bool sw_only_store16(const emu_ir_block_t *b, uint16_t t)
{
    bool any = false;

    for (uint32_t j = 0; j < b->count; j++) {
        const emu_ir_insn_t *const in = &b->insn[j];

        if (in->dead || (in->a != t && in->b != t && in->c != t)) {
            continue;
        }
        if (in->op != (uint8_t)EMU_IR_STORE || in->b != t || in->a == t || in->c == t ||
            EMU_IR_MEM_SIZE(in->aux) != 2u) {
            return false;
        }
        any = true;
    }
    return any;
}

static bool sw_only_stores(const emu_ir_block_t *b, uint16_t t)
{
    bool any = false;

    for (uint32_t j = 0; j < b->count; j++) {
        const emu_ir_insn_t *const in = &b->insn[j];

        if (in->dead || (in->a != t && in->b != t && in->c != t)) {
            continue;
        }
        if (in->op != (uint8_t)EMU_IR_STORE || in->b != t || in->a == t || in->c == t) {
            return false;
        }
        any = true;
    }
    return any;
}

static void swap_report(void)
{
    static const char *const side[SW_SIDES] = {"load", "store", "other"};
    static const char *const kind[SW_KINDS] = {"const", "pair", "cancel", "put", "need"};
    uint64_t total = 0u;

    for (unsigned s = 0u; s < SW_SIDES; s++) {
        for (unsigned k = 0u; k < SW_KINDS; k++) {
            total += g_swaps[s][k][0] + g_swaps[s][k][1];
        }
    }
    fprintf(stderr, "swaps run %llu\n", (unsigned long long)total);
    for (unsigned s = 0u; s < SW_SIDES; s++) {
        for (unsigned k = 0u; k < SW_KINDS; k++) {
            for (unsigned w = 0u; w < 2u; w++) {
                if (g_swaps[s][k][w] != 0u) {
                    fprintf(stderr, "swaps %-5s %-6s %u %llu\n", side[s], kind[k],
                            w != 0u ? 32u : 16u, (unsigned long long)g_swaps[s][k][w]);
                }
            }
        }
    }
}

static void swap_classify(const emu_ir_block_t *b)
{
    for (uint32_t t = 0; t < EMU_IR_MAX_TEMPS; t++) {
        g_sw_def[t] = EMU_IR_NO_TEMP;
    }
    for (uint32_t i = 0; i < b->count; i++) {
        emu_ir_swap_slot[i] = NULL;
        if (!b->insn[i].dead && b->insn[i].dst < EMU_IR_MAX_TEMPS) {
            g_sw_def[b->insn[i].dst] = (uint16_t)i;
        }
    }
    for (uint32_t i = 0; i < b->count; i++) {
        const emu_ir_insn_t *const in = &b->insn[i];

        if (in->dead || (in->op != (uint8_t)EMU_IR_BSWAP32 && in->op != (uint8_t)EMU_IR_BSWAP16)) {
            continue;
        }
        const unsigned w = (in->op == (uint8_t)EMU_IR_BSWAP32) ? 1u : 0u;
        const emu_ir_insn_t *const src = sw_def(b, in->a);
        unsigned side = SW_OTHER;
        unsigned kind = SW_NEED;
        bool put = false;

        if (src != NULL && src->op == (uint8_t)EMU_IR_LOAD) {
            side = SW_LOAD;
        } else if (sw_only_stores(b, in->dst)) {
            side = SW_STORE;
        }
        if (sw_is_const(b, in->a)) {
            kind = SW_CONST;
        } else if (src != NULL && src->op == in->op) {
            kind = SW_PAIR;
        } else if (src != NULL && w == 0u &&
                   (src->op == (uint8_t)EMU_IR_SEXT16 || src->op == (uint8_t)EMU_IR_ZEXT16) &&
                   sw_def(b, src->a) != NULL && sw_def(b, src->a)->op == in->op &&
                   sw_only_store16(b, in->dst)) {
            kind = SW_PAIR;
        } else if (sw_readers_ok(b, in->dst, in->op, false, &put, 0u)) {
            kind = SW_CANCEL;
        } else if (put = false, sw_readers_ok(b, in->dst, in->op, true, &put, 0u)) {
            kind = SW_PUT;
        }
        emu_ir_swap_slot[i] = &g_swaps[side][kind][w];
    }
    if (!g_sw_registered) {
        g_sw_registered = true;
        atexit(swap_report);
    }
}

static void census_report(void)
{
    for (uint32_t i = 0; i < g_ncensus; i++) {
        const emu_ir_census_t *const r = &g_census[i];

        if (r->entries == 0u) {
            continue;
        }
        fprintf(stderr,
                "census pc=%08x insns=%u entries=%llu iters=%llu caps=%llu "
                "loads=%u stores=%u muls=%u calls=%u ops=%u shape=%s\n",
                (unsigned)r->pc, (unsigned)r->insns, (unsigned long long)r->entries,
                (unsigned long long)r->iters, (unsigned long long)r->caps,
                (unsigned)r->loads, (unsigned)r->stores, (unsigned)r->muls,
                (unsigned)r->calls, (unsigned)r->ops, census_shape_name(r->shape));
    }
}

void emu_ir_census_begin(const emu_ir_block_t *b)
{
    bool loops = false;
    uint32_t to_back = 0u; /* instructions up to the last back edge */
    emu_ir_census_t r;

    emu_ir_census_cur = NULL;
    swap_classify(b);
    memset(&r, 0, sizeof(r));
    for (uint32_t i = 0; i < b->count; i++) {
        const emu_ir_insn_t *const in = &b->insn[i];

        if (in->dead) {
            continue;
        }
        r.ops++;
        switch ((emu_ir_op_t)in->op) {
        case EMU_IR_EXIT:
            if (in->a == EMU_IR_NO_TEMP && in->imm == b->start_pc) {
                loops = true;
                to_back = r.insns;
            }
            break;
        case EMU_IR_EXIT_IF:
            if (in->imm == b->start_pc) {
                loops = true;
                to_back = r.insns;
            }
            break;
        case EMU_IR_RETIRE:
            r.insns += (in->imm == 0u) ? 1u : in->imm;
            break;
        case EMU_IR_LOAD:
        case EMU_IR_SPAN_LD:
            r.loads++;
            break;
        case EMU_IR_STORE:
        case EMU_IR_SPAN_ST:
            r.stores++;
            break;
        case EMU_IR_MUL:
        case EMU_IR_MAC:
        case EMU_IR_MULHS:
        case EMU_IR_MULHU:
        case EMU_IR_SMUL16:
            r.muls++;
            break;
        case EMU_IR_HELPER:
        case EMU_IR_HELPER_TRAP:
        case EMU_IR_VMEM:
        case EMU_IR_NATIVE_VMEM:
        case EMU_IR_VMEMS:
            r.calls++;
            break;
        default:
            break;
        }
    }
    if (!loops || g_ncensus >= CENSUS_MAX) {
        return;
    }
    if (g_ncensus == 0u) {
        atexit(census_report);
    }
    r.pc = b->start_pc;
    /*
     * An iteration is the instructions up to the back edge: RV32's and
     * PowerPC's blocks carry on past a conditional branch, and the code
     * after the loop is in the block too. The RETIRE before an exit
     * carries every count above it (pass_merge_retire).
     */
    r.insns = to_back;
    r.shape = EMU_IR_LOOP_KINDS;
#if EMU_IR_LOOP_SHAPE
    {
        emu_ir_loop_t lp;

        if (emu_ir_loop_shape(b, &lp)) {
            r.shape = (uint8_t)lp.kind;
        }
    }
#endif
    if (getenv("EMU_CENSUS_IR") != NULL) {
        /* The block as the backend sees it, for the shape of a kernel */
        fprintf(stderr, "census-ir pc=%08x\n", (unsigned)b->start_pc);
        for (uint32_t i = 0; i < b->count; i++) {
            const emu_ir_insn_t *const in = &b->insn[i];

            if (in->dead) {
                continue;
            }
            fprintf(stderr, "  %3u %-11s aux %02x ", (unsigned)i, emu_ir_op_name(in->op),
                    in->aux);
            if (in->dst != EMU_IR_NO_TEMP) {
                fprintf(stderr, "t%-3u = ", (unsigned)in->dst);
            } else {
                fprintf(stderr, "       ");
            }
            for (unsigned k = 0; k < 3u; k++) {
                const uint16_t o = (k == 0u) ? in->a : (k == 1u) ? in->b : in->c;

                if (o != EMU_IR_NO_TEMP) {
                    fprintf(stderr, "t%u ", (unsigned)o);
                }
            }
            fprintf(stderr, "imm %x\n", (unsigned)in->imm);
        }
    }
    g_census[g_ncensus] = r;
    emu_ir_census_cur = &g_census[g_ncensus++];
}
#endif

static uint32_t ir_translate(emu_cpu_t *cpu, uint32_t pc,
                             const emu_ir_frontend_t *fe)
{
    const uint32_t n = fe->translate(cpu, pc, &g_ir);

    if (n == 0u) {
        return 0u;
    }

#if EMU_JIT_BYTE_STATS
    {
        /* Before the passes: they elide the SETPCs that say it. */
        uint32_t end = 0u;

        for (uint32_t i = 0; i < g_ir.count; i++) {
            const emu_ir_insn_t *in = &g_ir.insn[i];

            if (in->op == (uint8_t)EMU_IR_SETPC && in->a == EMU_IR_NO_TEMP &&
                in->imm > end) {
                end = in->imm;
            }
        }
        emu_ir_bytes_note_end(end);
    }
#endif

    emu_ir_optimise(&g_ir, fe->target, EMU_IR_F_ALL, NULL);
#if defined(EMU_JIT_LOOP_CENSUS) && EMU_JIT_LOOP_CENSUS
    emu_ir_census_begin(&g_ir);
#endif

#if EMU_JIT_BYTE_STATS
    uint8_t *const start = emu_jit_here();

    emu_ir_bytes_begin();
#endif
    if (!emu_ir_lower(&g_ir, fe->target)) {
        return 0u;
    }
#if EMU_JIT_BYTE_STATS
    emu_ir_bytes_commit(n, (uint32_t)(emu_jit_here() - start));
#endif
    return n;
}

#ifdef EMU_JIT_DIFF
/*
 * Run the block just translated on the IR interpreter.
 *
 * The IR is still in g_ir, because the framework only calls this for a
 * block it has just translated -- see run_block_checked. That is what
 * makes the reference and the compiled code the same program by
 * construction, and a disagreement therefore a lowering bug rather than
 * two decoders differing. Checking on every block *entry* instead would
 * compare against whatever was translated most recently.
 *
 * Declines any block that writes memory or calls a helper. Both the
 * reference and the compiled code would perform those effects, and
 * restoring registers does not undo a store -- least of all to a
 * peripheral.
 *
 * And any block that writes guest state past `diff_state_bytes` and
 * `diff_words`, which are all the framework snapshots and puts back: an FP register, or a
 * register or flag word the frontend keeps further on (RV32 marks FS in
 * mstatus). The reference's write would still be there when the
 * compiled code ran, which then started from a state the guest was never
 * in: Whetstone's __kernel_cosf read back the fa0 the reference had
 * just multiplied and took the other branch. These were declined only
 * by accident until the reference modelled ORI.
 *
 * And a load is the reference's only where it is plain memory: the
 * block's RAM window or its image, armed or not (diff_load). Anywhere else may be a
 * device, where a read is an action -- isatest's read of the APLIC's
 * claim register acknowledged the interrupt, and the compiled code,
 * reading second, got 0 -- or may fault, and a fault writes trap state
 * nothing puts back. So such a load stops the reference and the block
 * is declined, after it has run as far as that.
 *
 * Nor is one the compiled code would have called for, by its address: not
 * a multiple of what an inlined access tests. That faults, or is no access
 * at all: the 68000's blocks have the interpreter do an instruction by a
 * LOAD of address 1, which on an Amiga, whose memory starts at 0, is in the
 * window, and the reference had it done once more.
 */
static EMU_PER_CORE const emu_ir_target_t *g_diff_target;
static EMU_PER_CORE bool g_diff_left;

static bool in_window(const emu_ir_fastmem_t *w, bool has, uint32_t addr,
                      uint32_t size)
{
    return has && size <= w->size && addr - w->base <= w->size - size;
}

static uint32_t diff_load(emu_cpu_t *cpu, uint32_t addr, uint32_t spec,
                          uint32_t *out)
{
    const uint32_t size = EMU_IR_MEM_SIZE(spec);
    const uint32_t most = g_diff_target->align_max;
    const uint32_t align = (most != 0u && most < size) ? most : size;

    if ((addr & (align - 1u)) == 0u &&
        (in_window(&g_ir.fast, g_ir.has_fast, addr, size) ||
         in_window(&g_ir.rom, g_ir.rom_plain, addr, size))) {
        return g_diff_target->load(cpu, addr, spec, out);
    }
    g_diff_left = true;
    return 1u; /* "trapped": the reference stops here */
}

/* Is the word at `off` among what the framework puts back? */
static bool diff_kept(const emu_ir_frontend_t *fe, uint32_t off)
{
    if (off + 4u <= fe->diff_state_bytes) {
        return true;
    }
    for (uint32_t i = 0; i < EMU_JIT_DIFF_WORDS; i++) {
        if (fe->diff_words[i] == off && off != 0u) {
            return true;
        }
    }
    return false;
}

static bool ir_diff_ref(emu_cpu_t *cpu, uint32_t *retired,
                        const emu_ir_frontend_t *fe)
{
    const emu_ir_target_t *const t = fe->target;
    static EMU_PER_CORE emu_ir_target_t plain;

    for (uint32_t i = 0; i < g_ir.count; i++) {
        const emu_ir_insn_t *const in = &g_ir.insn[i];

        if (in->dead) {
            continue;
        }
        switch ((emu_ir_op_t)in->op) {
        case EMU_IR_STORE:
        case EMU_IR_SPAN: /* and so neither of the other two */
        case EMU_IR_HELPER:
        case EMU_IR_HELPER_TRAP:
        case EMU_IR_VOP: /* writes the vector registers, past the state */
        case EMU_IR_VOPM:
        case EMU_IR_VMEM:
        case EMU_IR_NATIVE_VMEM:
        case EMU_IR_VRED:
        case EMU_IR_VMEMS:
        case EMU_IR_VFOP:
        case EMU_IR_VCMP:
        case EMU_IR_VFCMP:
        case EMU_IR_VMLOG:
        case EMU_IR_VIOTA:
        case EMU_IR_VFN:
        case EMU_IR_XTOV:
        case EMU_IR_VFRED:
        case EMU_IR_BITOP_SET:
        case EMU_IR_BITOP_CLR:
        case EMU_IR_BITOP_INV:
        case EMU_IR_BITOP_TST:
        case EMU_IR_FPUT:
        case EMU_IR_NATIVE:
        case EMU_IR_NATIVE_V:
            return false;
        case EMU_IR_PUT:
            if (!diff_kept(fe, t->reg_offset(in->imm))) {
                return false;
            }
            break;
        case EMU_IR_SETF:
            if (!diff_kept(fe, t->flags_offset)) {
                return false;
            }
            break;
        default:
            break;
        }
    }
    plain = *t;
    plain.load = diff_load;
    g_diff_target = t;
    g_diff_left = false;
    if (!emu_ir_interp(&g_ir, cpu, &plain, retired)) {
        return false;
    }
    return !g_diff_left;
}
#endif

/*
 * Instantiate a backend for one frontend.
 *
 * `sym` is the emu_backend_t the frontend registry names; `fe` is the
 * emu_ir_frontend_t it is built from.
 */
/*
 * A guest's own floating point runs under its FPSCR (EMU_IR_NATIVE), and a block
 * leaves it in the processor's: whoever runs blocks has its own back behind them.
 */
#if defined(EMU_HOST_JIT_THUMB2) && defined(__ARM_FP)
static inline uint32_t ir_fp_mode(void)
{
    uint32_t v;

    __asm__ volatile("vmrs %0, fpscr" : "=r"(v));
    return v;
}

static inline void ir_fp_mode_put(uint32_t v)
{
    __asm__ volatile("vmsr fpscr, %0" ::"r"(v) : "memory");
}
#else
#define ir_fp_mode() 0u
#define ir_fp_mode_put(v) ((void)(v))
#endif

#ifdef EMU_JIT_DIFF
#define EMU_IR_DIFF_HOOK(fe, prefix)                                           \
    static bool prefix##_diff_ref(emu_cpu_t *cpu, uint32_t *retired)          \
    {                                                                          \
        return ir_diff_ref(cpu, retired, &(fe));                               \
    }
#define EMU_IR_DIFF_FIELDS(prefix)                                             \
    .diff_ref = prefix##_diff_ref,                                             \
    .state_bytes = 0u, /* filled in init, from the frontend */
#else
#define EMU_IR_DIFF_HOOK(fe, prefix)
#define EMU_IR_DIFF_FIELDS(prefix)
#endif

#define EMU_IR_DEFINE_X86_BACKEND(sym, fe, prefix)                                                      \
                                                                                                        \
    static uint32_t prefix##_translate(emu_cpu_t *cpu, uint32_t pc)                                     \
    {                                                                                                   \
        return ir_translate(cpu, pc, &(fe));                                                            \
    }                                                                                                   \
                                                                                                        \
    static void prefix##_bind(emu_cpu_t *cpu, emu_jit_hot_t *out)                                       \
    {                                                                                                   \
        (fe).bind(cpu, out);                                                                            \
    }                                                                                                   \
                                                                                                        \
    static bool prefix##_is_idle(emu_cpu_t *cpu)                                                        \
    {                                                                                                   \
        return (fe).is_idle != NULL && (fe).is_idle(cpu);                                               \
    }                                                                                                   \
                                                                                                        \
    static bool prefix##_wake(emu_cpu_t *cpu)                                                           \
    {                                                                                                   \
        return (fe).wake != NULL && (fe).wake(cpu);                                                     \
    }                                                                                                   \
                                                                                                        \
    static bool prefix##_take_irq(emu_cpu_t *cpu)                                                       \
    {                                                                                                   \
        return (fe).take_irq != NULL && (fe).take_irq(cpu);                                             \
    }                                                                                                   \
                                                                                                        \
    /* Once a block: in the platform's fastest memory, as emu_jit_run.                                \
     * In flash it was a tail branch to the frontend's hook, two hops                                  \
     * a block whose cost moved with the layout (docs/jit/tuning.md). */                              \
    EMU_HOT_TEXT static void prefix##_count(emu_cpu_t *cpu, uint32_t n)                                 \
    {                                                                                                   \
        if ((fe).count != NULL) {                                                                       \
            (fe).count(cpu, n);                                                                         \
        }                                                                                               \
    }                                                                                                   \
                                                                                                        \
    /*                                                                                                \
     * **The generation key was inert without this.** The framework      \
     * calls after_interp once per interpreted instruction, which is the \
     * only place frm, mstatus.FS, the PMP configuration and vm_gen can  \
     * change -- the translator declines SYSTEM, so every write to them  \
     * lands there. The frontend supplied the hook and emu_ir_frontend_t \
     * declared it, and this macro never forwarded it, so `jit_gen` was  \
     * only ever sampled in bind: once per run slice. A block outlived   \
     * what it baked in for up to a whole budget, which is exactly the   \
     * staleness the key exists to prevent. Same shape as `.sync`, which \
     * this macro also dropped.                                          \
     */ \
    static void prefix##_after_interp(emu_cpu_t *cpu)                                                   \
    {                                                                                                   \
        if ((fe).after_interp != NULL) {                                                                \
            (fe).after_interp(cpu);                                                                     \
        }                                                                                               \
    }                                                                                                   \
                                                                                                        \
    EMU_IR_DIFF_HOOK(fe, prefix)                                                                        \
                                                                                                        \
    static const emu_jit_ops_t prefix##_jit_ops = {                                                     \
        .name = EMU_IR_JIT_NAME,                                                                        \
        EMU_IR_DIFF_FIELDS(prefix).bind = prefix##_bind,                                                \
        .translate =                                                                                    \
            prefix##_translate, /*                                                                  \
     * Relocatable: every branch inside a block is a rel32 whose ends    \
     * move together, and every address that is not -- helpers, guest    \
     * pc -- is an absolute immediate.                                   \
     */   \
        .relocatable =                                                                                  \
            true, /*                                                                  \
     * **Per host, and it was not.** This said `NULL` for both, with a   \
     * comment justifying it for x86 -- whose caches are coherent with   \
     * instruction fetch, so nothing is needed there and that half is    \
     * still right. Thumb-2 inherited it when the macro was shared, and  \
     * on a Cortex-M7 that means branching into bytes the instruction    \
     * side has never seen. Not a wrong answer: arbitrary code, and only \
     * once the buffer is *reused*, so a short run looks healthy.        \
     */                 \
        .sync = EMU_IR_JIT_SYNC,                                                                        \
        .interp = NULL, /* filled below; see the note there */                                          \
        .is_idle = prefix##_is_idle,                                                                    \
        .wake = prefix##_wake,                                                                          \
        .take_irq = prefix##_take_irq,                                                                  \
        .count = prefix##_count,                                                                        \
        .after_interp = prefix##_after_interp,                                                          \
        .patch_link = EMU_IR_JIT_PATCH_LINK,                                                            \
        .emit_jump = EMU_IR_JIT_EMIT_JUMP,                                                              \
        .jump_bytes = EMU_IR_JIT_JUMP_BYTES,                                                            \
    };                                                                                                  \
                                                                                                        \
    static emu_jit_ops_t prefix##_ops_live;                                                             \
                                                                                                        \
    static bool prefix##_init(emu_cpu_t *cpu)                                                           \
    {                                                                                                   \
        (void)cpu;                                                                                      \
        /*                                                                  \
     * `interp` is a pointer to another translation unit's const object \
     * and so is not a constant expression for a static initialiser.    \
     * Bound here, once, rather than left NULL -- the dispatch loop      \
     * calls it for every declined instruction, which is the common      \
     * case rather than an edge one.                                    \
     */                           \
        prefix##_ops_live = prefix##_jit_ops;                                                           \
        prefix##_ops_live.interp = (fe).interp;                                                         \
        prefix##_ops_live.irq_not_retired = (fe).irq_not_retired;                                       \
        prefix##_ops_live.insn_bytes = (fe).insn_bytes;                                                 \
        prefix##_ops_live.count_events = (fe).target->count_events;                                     \
        prefix##_ops_live.count_horizon = (fe).target->count_horizon;                                   \
        prefix##_ops_live.fault_not_charged = (fe).fault_not_charged;                                   \
        prefix##_ops_live.state_bytes = (fe).diff_state_bytes;                                          \
        prefix##_ops_live.diff_words = (fe).diff_words;                                                 \
        if ((fe).target->flags_alone) {                                                                 \
            const uint32_t *const fb = (fe).target->flag_bit;                                           \
            prefix##_ops_live.diff_flags_offset = (fe).target->flags_offset;                            \
            prefix##_ops_live.diff_flags_mask = fb[0] | fb[1] | fb[2] | fb[3];                          \
        }                                                                                               \
        if (emu_jit_init((fe).code_bytes)) {                                                            \
            return true;                                                                                \
        }                                                                                               \
        return emu_ir_jit_static_buffer();                                                              \
    }                                                                                                   \
                                                                                                        \
    static void prefix##_reset(emu_cpu_t *cpu)                                                          \
    {                                                                                                   \
        (void)cpu;                                                                                      \
        emu_jit_flush_all(); /* every core's: see emu_jit.h */                                          \
    }                                                                                                   \
                                                                                                        \
    static void prefix##_invalidate(emu_cpu_t *cpu, uint32_t a, uint32_t l)                             \
    {                                                                                                   \
        (void)cpu;                                                                                      \
        (void)a;                                                                                        \
        (void)l;                                                                                        \
        /* Whole-cache flush: translations are cheap to rebuild, and         \
     * tracking which blocks covered a range costs more than it saves.   \
     * Every core's, because memory is shared -- a SYNCI comes here too, \
     * and flushes more than its own PE needs, which is rare and right.  */                          \
        emu_jit_flush_all();                                                                            \
    }                                                                                                   \
                                                                                                        \
    static emu_run_reason_t prefix##_run(emu_cpu_t *cpu, uint32_t budget,                               \
                                         uint32_t *retired)                                             \
    {                                                                                                   \
        const uint32_t mode = ir_fp_mode();                                                             \
        const emu_run_reason_t why =                                                                    \
            emu_jit_run(cpu, budget, retired, &prefix##_ops_live);                                      \
                                                                                                        \
        ir_fp_mode_put(mode);                                                                           \
        return why;                                                                                     \
    }                                                                                                   \
                                                                                                        \
    static emu_run_reason_t prefix##_step(emu_cpu_t *cpu)                                               \
    {                                                                                                   \
        const uint32_t mode = ir_fp_mode();                                                             \
        const emu_run_reason_t why = emu_jit_step(cpu, &prefix##_ops_live);                             \
                                                                                                        \
        ir_fp_mode_put(mode);                                                                           \
        return why;                                                                                     \
    }                                                                                                   \
                                                                                                        \
    const emu_backend_t sym = {                                                                         \
        .name = EMU_IR_JIT_NAME,                                                                        \
        .init = prefix##_init,                                                                          \
        .reset = prefix##_reset,                                                                        \
        .run = prefix##_run,                                                                            \
        .invalidate = prefix##_invalidate,                                                              \
        .step = prefix##_step,                                                                          \
    }

#if EMU_GUEST_ARCH_RV32
#include "rv32/rv_ir.h"
EMU_IR_DEFINE_X86_BACKEND(rv_backend_jit, rv_ir_frontend, rv);

void rv_jit_flush(void)
{
    emu_jit_flush();
}

/*
 * SFENCE.VMA naming an address, which is 131,890 of the 131,898 a Linux
 * boot issues. Discarding only the blocks built from that page is what
 * stops the other 1,750 being retranslated for the millionth time.
 */
void rv_jit_invalidate_page(uint32_t vaddr)
{
    emu_jit_invalidate_page(vaddr, &rv_ops_live);
}
#endif /* EMU_GUEST_ARCH_RV32 */

#if EMU_GUEST_ARCH_G4MH
#include "g4mh/g4mh_ir.h"
EMU_IR_DEFINE_X86_BACKEND(g4mh_backend_jit, g4mh_ir_frontend, g4mh);
#endif

#if EMU_GUEST_ARCH_ARMV7M || EMU_GUEST_ARCH_ARMV8M ||                         \
    EMU_GUEST_ARCH_ARMV8M_TZ || EMU_GUEST_ARCH_ARMV81M ||                    \
    EMU_GUEST_ARCH_ARMV81M_TZ || EMU_GUEST_ARCH_ARMV6M
#include "armv7m/armv7m_ir.h"
/* `a7m`, not `armv7m`: the macro names a static run function after its
 * prefix, and armv7m_run is the interpreter's. */
EMU_IR_DEFINE_X86_BACKEND(armv7m_backend_jit, armv7m_ir_frontend, a7m);
#endif

#if EMU_GUEST_ARCH_PPC
#include "ppc/ppc_ir.h"
/* `ppcj`, for the same reason: ppc_run is the interpreter's. */
EMU_IR_DEFINE_X86_BACKEND(ppc_backend_jit, ppc_ir_frontend, ppcj);

/*
 * A TLB entry changed (ppc_mmu.c): the blocks fetched through it go and
 * no others, which is what a guest refilling the TLB from a miss
 * handler needs -- every refill was a flush of every block.
 */
void ppc_jit_invalidate_range(uint32_t lo, uint32_t hi)
{
    emu_jit_invalidate_range(lo, hi, &ppcj_ops_live);
}
#endif

#if EMU_GUEST_ARCH_M68K
#include "m68k/m68k_ir.h"
extern const emu_backend_t m68k_backend_jit;
/* `m68kj`, for the same reason. The Atari ST runs on it too. */
EMU_IR_DEFINE_X86_BACKEND(m68k_backend_jit, m68k_ir_frontend, m68kj);

/* A store into code (m68k_code.c). */
void m68k_jit_invalidate_range(uint32_t lo, uint32_t hi)
{
    emu_jit_invalidate_range(lo, hi, &m68kj_ops_live);
}
#endif

#endif /* EMU_HAVE_JIT */
