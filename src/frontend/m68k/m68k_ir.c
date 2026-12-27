/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_ir.c - MC68000 to IR.
 *
 * The frontend half of frontend -> IR -> optimisation -> backend; it knows
 * the guest and nothing about any host.
 *
 * What a block does not do
 * ------------------------
 * **An access that goes wrong gives the whole instruction to the
 * interpreter**, from inside the block, which then stops (whole()). A
 * refused address, an odd one, a store into code that has been translated:
 * all of it is what m68k_exec does, at the time the instruction starts,
 * and the translator has none of it to get wrong. It can be done because
 * nothing of an instruction is done before its last access but accesses to
 * memory, which can be made again: every register and flag is written
 * after it. That order is the rule every lowering here keeps.
 *
 * A device's register is asked from the block, by the interpreter's own
 * m68k_bus_read, and the block goes on -- unless that raised an interrupt,
 * moved the deadline or anything else there is to stop for. Then the
 * instruction is the interpreter's after all, and since a device must not
 * be asked twice, it is given the answers it had (m68k_done_t). So a
 * lowering makes the accesses the interpreter does, in its order, or says
 * it does not (T::others).
 *
 * Time
 * ----
 * A machine built round this core is timed by its clock periods
 * (m68k_cpu_t::cycles), and its devices act at one of them. Translated
 * code counts `left` down, by what the interpreter would have charged
 * each instruction, and a block looks once, where it starts, whether all
 * of its instructions start before the deadline; if they do not, the
 * interpreter runs what does (due()). So the two backends stop at the
 * same instruction, take every interrupt before the same one, and a
 * device read in either sees the same time.
 *
 * Flags
 * -----
 * N, Z, V and C are the IR's flag word, m68k_cpu_t::ccr, in the places an
 * ARM host's own have; X is a register of its own, 0 or 1. A byte's and a
 * word's arithmetic is done at the top of 32 bits, where the carry, the
 * overflow and the sign are the host's.
 *
 * Code that is written over
 * -------------------------
 * Nothing tells a 68000 that code changed: there is no cache to flush. So
 * the words translated code came from are marked, and a store to one
 * discards what was made of it (m68k_code.h).
 */

#include "m68k/m68k_ir.h"

#include "m68k/m68k_code.h"
#include "m68k/m68k_cpu.h"
#include "m68k/m68k_decode.h"

#include "emu/emu_bus.h"
#include "emu/emu_ir.h"
#include "emu/emu_jit.h"

#include <stddef.h>
#include <string.h>

#if EMU_HAVE_JIT

#define MAX_BLOCK_INSNS 64u
/*
 * And clock periods, on a machine that has deadlines: a block that does
 * not fit before the next is interpreted, and on the ST one is never more
 * than a line of the picture away, 512.
 */
#ifndef M68K_JIT_BLOCK_PERIODS
#define M68K_JIT_BLOCK_PERIODS 96u
#endif

/* Room for the widest lowering: MOVEM, sixteen registers. */
#define IR_HEADROOM 112u
#define TEMP_HEADROOM 92u

/* Guest "registers" beyond D0-D7 and A0-A7. */
#define R_X 16u
#define R_FLAGS 17u
#define R_LEFT 18u
#define R_SYS 19u /* SR's T, S and mask: read, never put */
#define R_OTHER_SP 20u

/* The frontend's bits in an access: not one, but a way to call. */
#define MEM_DUE (1u << 4) /* the block does not fit before the deadline */
#define MEM_WHOLE (1u << 5) /* this instruction is the interpreter's      */
#define MEM_OTHERS (1u << 6) /* ... if a device is what it asks            */
#define MEM_IDLE (1u << 7) /* no access: the block has only waited       */

#define NOT EMU_IR_NO_TEMP

typedef emu_ir_block_t B;
typedef m68k_insn_t I;

static m68k_ir_stats_t g_stats;

const m68k_ir_stats_t *m68k_ir_get_stats(void)
{
    return &g_stats;
}

/* ------------------------------------------------------------------ */
/* Time, and what the dispatcher looks at                              */
/* ------------------------------------------------------------------ */

/* `left` starts here where nothing has a deadline, and never past it. */
#define HORIZON 0x40000000u

/* c->cycles as of the last instruction that finished. */
static EMU_ALWAYS_INLINE void clock_out(m68k_cpu_t *c)
{
    c->cycles = c->until - (uint64_t)(int64_t)(int32_t)c->left;
}

static EMU_ALWAYS_INLINE void clock_in(m68k_cpu_t *c)
{
    uint64_t until = c->cycles + HORIZON;

    if (c->timed && c->deadline < until) {
        /* past already is 0: nothing may start */
        until = (c->deadline > c->cycles) ? c->deadline : c->cycles;
    }
    c->until = until;
    c->left = (uint32_t)(until - c->cycles);
}

/*
 * After anything but a block has run. `jit_state` is the dispatcher's
 * reason to go on, and a deadline that has come is a reason not to. A core
 * that is not running, or is traced, is the interpreter's.
 */
static void settle(m68k_cpu_t *c)
{
    if (EMU_UNLIKELY(c->bus->epoch != c->code.epoch)) { /* mapped anew */
        m68k_code_forget(c);
    }
    clock_in(c);
    c->jit_state = (c->timed && c->cycles >= c->deadline)
                       ? (uint8_t)EMU_STATE_WFI
                       : (uint8_t)EMU_STATE_RUNNING;
    c->jit_blocked = c->attn.why.trace != 0u || c->attn.why.held != 0u ||
                     c->state != EMU_STATE_RUNNING;
#if EMU_ENABLE_TRACE
    c->jit_blocked = c->jit_blocked || c->trace != NULL;
#endif
}

static emu_run_reason_t interp_run(emu_cpu_t *cpu, uint32_t n, uint32_t *did)
{
#if M68K_ATARI_ST
    if (((m68k_cpu_t *)(void *)cpu)->timed) {
        return m68k_run_until((m68k_cpu_t *)(void *)cpu, n, did);
    }
#endif
    return m68k_backend_interp.run(cpu, n, did);
}

static uint32_t interpret(m68k_cpu_t *c, uint32_t n)
{
    uint32_t did = 0u;

    clock_out(c);
    (void)interp_run((emu_cpu_t *)(void *)c, n, &did);
    return did;
}

/*
 * The rest of an instruction some of whose accesses were made: the
 * interpreter does all of it, and is given those. What they brought about
 * -- an interrupt, a deadline that is now -- is for after it, and the run
 * loop would look at both first.
 */
static uint32_t finish(m68k_cpu_t *c)
{
    const uint8_t irq = c->attn.why.irq;
    const uint64_t deadline = c->deadline;
    uint32_t did;

    c->attn.why.irq = 0u;
    c->deadline = UINT64_MAX;
    c->done.given = 0u;
    did = interpret(c, 1u);
    c->done.n = 0u;
    c->done.given = 0u;
    if (irq != 0u) {
        c->attn.why.irq = 1u;
    }
    if (deadline < c->deadline) {
        c->deadline = deadline;
    }
    return did;
}

/* The interpreter runs the instruction at c->pc, and the block stops. */
static EMU_NOINLINE uint32_t whole(m68k_cpu_t *c, uint32_t n)
{
    g_stats.whole++;
    clock_out(c);
    c->ir_charged += (c->done.n != 0u && c->done.at == c->cycles)
                         ? finish(c)
                         : interpret(c, n);
    settle(c);
    return 1u;
}

/*
 * What is not memory, from a block: a device's register, or nothing at
 * all. The block goes on if it was the first and that changed nothing it
 * would have to stop for.
 */
static EMU_NOINLINE uint32_t ask(m68k_cpu_t *c, uint32_t addr, uint32_t spec,
                                 uint32_t *val, bool write)
{
    m68k_done_t *const g = &c->done;
    const uint32_t size = EMU_IR_MEM_SIZE(spec);
    const uint64_t deadline = c->deadline;
    const uint32_t gen = c->jit_gen;
    /* a store's has anything above what it stores */
    uint32_t v =
        write ? emu_bswap(*val & (0xFFFFFFFFu >> (32u - 8u * size)), size) : 0u;
    bool ok;

    clock_out(c);
    if (g->at != c->cycles) { /* no two instructions start at one time */
        g->at = c->cycles;
        g->n = 0u;
        g->given = 0u;
    }
    if ((spec & MEM_OTHERS) != 0u || g->n + 2u > M68K_DONE_MAX) {
        return whole(c, 1u);
    }
    c->code.hit = false;
    g->noting = true;
    ok = write ? m68k_bus_write(c, addr, size, v)
               : m68k_bus_read(c, addr, size, &v);
    g->noting = false;
    if (EMU_UNLIKELY(c->cycles != g->at)) {
        /* It kept the processor waiting: that is time the block has not
         * reckoned with. */
        c->until += c->cycles - g->at;
        g->at = c->cycles;
        return whole(c, 1u);
    }
    if (!ok || c->attn.any != 0u || c->deadline != deadline || c->code.hit ||
        c->jit_gen != gen || c->bus->epoch != c->code.epoch) {
        return whole(c, 1u);
    }
    g_stats.asked++;
    if (!write) {
        *val = emu_bswap(v, size);
    }
    return 0u;
}

/*
 * Round and round a loop that waits: for an interrupt to change a word of
 * memory, most of what a game does with the time it has left. `what` says
 * which loop (wait_out). The block has been round it once and is about to
 * go again, which can only do the same (waits) until something else runs,
 * and nothing will before the deadline: so the turns there is time for are
 * made here, all of them. But one that asked a device, whose answer may be
 * another with the time alone, is made as it is written.
 */
#define WAIT_MOST 1024u /* turns at once: a budget is only so far exceeded */

static uint32_t wait_turns(m68k_cpu_t *c, uint32_t what)
{
    const uint32_t insns = ((what >> 24) & 3u) + 1u;
    const uint32_t period = (what >> 26) * 2u;
    uint32_t n;

    clock_out(c);
    if ((int32_t)c->left < (int32_t)period || c->cycles - c->done.at <= period) {
        return 0u;
    }
    n = c->left / period;
    n = (n < WAIT_MOST) ? n : WAIT_MOST;
    c->left -= n * period;
    clock_out(c);
    c->retired += n * insns;
    c->ir_charged += n * insns;
    c->pc = what & M68K_ADDR_MASK & ~1u;
    g_stats.waited += n * insns;
    return 1u; /* from the start of the loop */
}

/* ------------------------------------------------------------------ */
/* What the lowered code calls                                         */
/* ------------------------------------------------------------------ */

/* A LOAD that is not one, but a block's other way to call. Out of line: it
 * was twice the size of the load, and in front of it. */
static EMU_NOINLINE uint32_t not_a_load(m68k_cpu_t *c, uint32_t addr,
                                        uint32_t spec)
{
    if ((spec & MEM_DUE) != 0u) { /* the interpreter stops at the deadline */
        const uint32_t before = c->ir_charged;

        (void)whole(c, MAX_BLOCK_INSNS);
        g_stats.whole--;
        g_stats.short_blocks++;
        g_stats.short_insns += c->ir_charged - before;
        return 1u;
    }
    return ((spec & MEM_IDLE) != 0u) ? wait_turns(c, addr) : whole(c, 1u);
}

/* The value as the host has it: the block turns it round. */
static uint32_t m68k_ir_load(emu_cpu_t *cpu, uint32_t addr, uint32_t spec,
                             uint32_t *out)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;
    const uint32_t size = EMU_IR_MEM_SIZE(spec);
    const emu_region_t *r = NULL;
    const uint8_t *p;

    if ((spec & (MEM_DUE | MEM_IDLE | MEM_WHOLE)) != 0u ||
        (size != 1u && (addr & 1u) != 0u)) {
        return not_a_load(c, addr, spec);
    }
    p = m68k_code_plain(c, addr & M68K_ADDR_MASK, size, false, &r);
    if (p == NULL) {
        return ask(c, addr, spec, out, false);
    }
    m68k_code_reach(c, addr, addr & M68K_ADDR_MASK, false, r);
    g_stats.called++;
    *out = (size == 1u)   ? *p
           : (size == 2u) ? emu_host_ld16(p)
                          : emu_host_ld32(p);
    return 0u;
}

static uint32_t m68k_ir_store(emu_cpu_t *cpu, uint32_t addr, uint32_t spec,
                              uint32_t val)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;
    const uint32_t size = EMU_IR_MEM_SIZE(spec);
    const uint32_t a = addr & M68K_ADDR_MASK;
    const emu_region_t *r = NULL;
    uint8_t *p;

    if (size != 1u && (addr & 1u) != 0u) {
        return whole(c, 1u);
    }
    p = m68k_code_plain(c, a, size, true, &r);
    if (p == NULL) {
        return ask(c, addr, spec, &val, true);
    }
    if (m68k_code_at(c, a, size)) {
        return whole(c, 1u); /* whose store says so to m68k_code_wrote */
    }
    m68k_code_reach(c, addr, a, true, r);
    g_stats.called++;
    if (size == 1u) {
        *p = (uint8_t)val;
    } else if (size == 2u) {
        emu_host_st16(p, val);
    } else {
        emu_host_st32(p, val);
    }
    return 0u;
}

/* All of a MOVEM's memory, or the instruction is the interpreter's. */
static void *m68k_ir_span(emu_cpu_t *cpu, uint32_t addr, uint32_t imm)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;
    const uint32_t bytes = EMU_IR_SPAN_BYTES(imm);
    const bool store = EMU_IR_SPAN_STORE(imm);
    const uint32_t a = addr & M68K_ADDR_MASK;
    const emu_region_t *r = NULL;
    uint8_t *const p =
        ((addr & 1u) == 0u) ? m68k_code_plain(c, a, bytes, store, &r) : NULL;

    if (p == NULL || (store && m68k_code_at(c, a, bytes))) {
        (void)whole(c, 1u);
        return NULL;
    }
    m68k_code_reach(c, addr, a, store, r);
    return p;
}

/*
 * One instruction by the interpreter, in the middle of a block that means
 * to go on at `next`. It does if the instruction finished there, and
 * nothing it did is a reason to look round first: an interrupt let in, a
 * trace, a deadline moved, translated code written over, or more time
 * taken than the block allowed for -- `fours`, of four periods. That last
 * is an instruction that was written over since, for another: these are
 * read as they are and nothing marks them.
 */
static uint32_t m68k_ir_step(emu_cpu_t *cpu, uint32_t next, uint32_t unused,
                             uint32_t fours)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;
    const uint64_t retired = c->retired;
    const uint64_t deadline = c->deadline;
    const uint32_t gen = c->jit_gen;
    uint64_t from;
    uint32_t did;

    (void)unused;
    g_stats.steps++;
    c->code.hit = false;
    clock_out(c);
    from = c->cycles;
    did = interpret(c, 1u);
    if (EMU_LIKELY(
            c->retired != retired && c->pc == next && c->attn.any == 0u &&
            c->deadline == deadline && !c->code.hit && c->jit_gen == gen &&
            c->cycles - from <= 4u * fours && c->bus->epoch == c->code.epoch)) {
        c->retired = retired; /* the block's to count */
        clock_in(c);
        return 0u;
    }
    c->ir_charged += did;
    settle(c);
    return 1u;
}

static const void *const k_helpers[] = {(const void *)m68k_ir_step};
#define HELPER_STEP 0u

static uint32_t reg_offset(uint32_t n)
{
    switch (n) {
    case R_X:
        return (uint32_t)offsetof(m68k_cpu_t, x);
    case R_FLAGS:
        return (uint32_t)offsetof(m68k_cpu_t, ccr);
    case R_LEFT:
        return (uint32_t)offsetof(m68k_cpu_t, left);
    case R_SYS:
        return (uint32_t)offsetof(m68k_cpu_t, sr_sys);
    case R_OTHER_SP:
        return (uint32_t)offsetof(m68k_cpu_t, other_sp);
    default: /* the passes ask about every number they follow */
        return (n < M68K_NREGS) ? (uint32_t)offsetof(m68k_cpu_t, r) + 4u * n
                                : UINT32_MAX - 3u;
    }
}

static bool reg_zero(uint32_t n)
{
    (void)n;
    return false;
}

const emu_ir_target_t m68k_ir_target = {
    .reg_offset = reg_offset,
    .flags_offset = (uint32_t)offsetof(m68k_cpu_t, ccr),
    /* Z, S, V, C; C a borrow after a subtract, as the IR's is */
    .flag_bit = {M68K_F_Z, M68K_F_N, M68K_F_V, M68K_F_C},
    .flags_alone = true,
    .reg_is_zero = reg_zero,
    .pc_offset = (uint32_t)offsetof(m68k_cpu_t, pc),
    .align_max = 2u, /* a long is even, and no more */
    .helpers = k_helpers,
    .helper_count = (uint32_t)(sizeof(k_helpers) / sizeof(k_helpers[0])),
    .load = m68k_ir_load,
    .store = m68k_ir_store,
    .span = m68k_ir_span,
};

/* ------------------------------------------------------------------ */
/* Building blocks                                                     */
/* ------------------------------------------------------------------ */

/* How an instruction leaves. */
typedef enum {
    GO_ON, /* to the one after it                       */
    GO_CONST, /* to `to`                                   */
    GO_VALUE, /* to `where`                                */
    GO_IF, /* to `to` if `where` is not 0, else on      */
    GO_STOPPED, /* the interpreter ran it, and the block ends */
} go_t;

typedef struct {
    B *b;
    const I *d;
    const uint16_t *w; /* its words                          */
    uint32_t at; /* the next extension word            */
    /* The words that are written over again and again, a bit each: what an
     * operand's says is read when the instruction runs. `fixed` is a
     * lowering that wanted one as a constant, which there is not. */
    uint32_t restless;
    bool fixed;
    uint32_t pc; /* of the instruction                 */

    /* Registers given a value and not put yet: nothing is, before the
     * last access. */
    uint32_t nset;
    uint8_t set[M68K_NREGS + 1u];
    uint16_t val[M68K_NREGS + 1u];

    /* Clock periods beside the table's: a constant, for the way on and for
     * the way out of GO_IF; and what the data adds, at most `most`. */
    uint32_t more;
    uint32_t more_taken;
    uint16_t dyn;
    uint32_t most;

    /* 0, or MEM_OTHERS: the interpreter makes more accesses than these, or
     * in another order, which only a device can tell. */
    uint8_t others;
    bool stores; /* to memory, whatever it is */

    go_t go;
    uint32_t to;
    uint16_t where;
} T;

static uint16_t K(B *b, uint32_t v)
{
    return emu_ir_const(b, v);
}

static uint16_t OP(B *b, emu_ir_op_t op, uint16_t x, uint16_t y)
{
    return emu_ir_alu(b, op, x, y);
}

static uint16_t OPI(B *b, emu_ir_op_t op, uint16_t x, uint32_t imm)
{
    return emu_ir_emit(b, op, 0u, x, NOT, imm, 0u);
}

static uint16_t U(B *b, emu_ir_op_t op, uint16_t x)
{
    return emu_ir_emit(b, op, 0u, x, NOT, 0u, 0u);
}

static uint16_t CC(B *b, emu_ir_cond_t cond, uint16_t x, uint16_t y)
{
    return emu_ir_emit(b, EMU_IR_SETCC, (uint8_t)cond, x, y, 0u, 0u);
}

/* Constants as operands: the fusion pass makes immediates of them where
 * the host has the form. */
static uint16_t ANDK(B *b, uint16_t x, uint32_t k)
{
    return OP(b, EMU_IR_AND, x, K(b, k));
}

static uint16_t ADDK(B *b, uint16_t x, uint32_t k)
{
    return (k == 0u) ? x : OP(b, EMU_IR_ADD, x, K(b, k));
}

static uint16_t SHL(B *b, uint16_t x, uint32_t n)
{
    return (n == 0u) ? x : OPI(b, EMU_IR_SHLI, x, n);
}

static uint16_t SHR(B *b, uint16_t x, uint32_t n)
{
    return (n == 0u) ? x : OPI(b, EMU_IR_SHRI, x, n);
}

static uint16_t SAR(B *b, uint16_t x, uint32_t n)
{
    return (n == 0u) ? x : OPI(b, EMU_IR_SARI, x, n);
}

static uint32_t mask_of(uint32_t size)
{
    return 0xFFFFFFFFu >> (32u - 8u * size);
}

static uint32_t next_pc(const T *t)
{
    return t->pc + 2u * t->d->words;
}

static uint32_t word_at(T *t, uint32_t i)
{
    t->fixed = t->fixed || ((t->restless >> i) & 1u) != 0u;
    return t->w[i];
}

static uint32_t ext16(T *t)
{
    return word_at(t, t->at++);
}

static uint32_t ext32(T *t)
{
    const uint32_t hi = ext16(t);

    return (hi << 16) | ext16(t);
}

/* A register as this instruction has it so far. */
static uint16_t R(const T *t, uint32_t n)
{
    for (uint32_t i = t->nset; i-- > 0u;) {
        if (t->set[i] == n) {
            return t->val[i];
        }
    }
    return emu_ir_get(t->b, n);
}

static void W(T *t, uint32_t n, uint16_t v)
{
    for (uint32_t i = 0u; i < t->nset; i++) {
        if (t->set[i] == n) {
            t->val[i] = v;
            return;
        }
    }
    t->set[t->nset] = (uint8_t)n;
    t->val[t->nset++] = v;
}

/* ------------------------------------------------------------------ */
/* Operands                                                            */
/* ------------------------------------------------------------------ */

/*
 * A value of a byte, a word or a long, in the forms it is wanted in, each
 * made when it first is:
 *
 *   any   in the low bits, whatever is above it
 *   low   in the low bits, zeros above
 *   top   in the high bits, zeros below
 *   raw   as memory has it, the other way round, and zero above
 */
typedef struct {
    uint32_t size;
    bool known; /* a constant, `k` */
    uint32_t k;
    uint16_t any;
    uint16_t low;
    uint16_t top;
    uint16_t raw;
} V;

static V v_of(uint32_t size)
{
    const V v = {.size = size, .any = NOT, .low = NOT, .top = NOT, .raw = NOT};

    return v;
}

static V v_any(uint32_t size, uint16_t x)
{
    V v = v_of(size);

    v.any = x;
    return v;
}

static V v_top(uint32_t size, uint16_t x)
{
    V v = v_of(size);

    v.top = x;
    return v;
}

static V v_raw(uint32_t size, uint16_t x)
{
    V v = v_of(size);

    v.raw = x;
    return v;
}

static V v_k(uint32_t size, uint32_t k)
{
    V v = v_of(size);

    v.known = true;
    v.k = k & mask_of(size);
    return v;
}

static uint16_t low_of(B *b, V *v)
{
    if (v->low != NOT) {
        return v->low;
    }
    if (v->known) {
        v->low = K(b, v->k);
    } else if (v->raw != NOT) {
        /* a load's is zero above, and so is the swap of one */
        v->low = (v->size == 4u)   ? U(b, EMU_IR_BSWAP32, v->raw)
                 : (v->size == 2u) ? U(b, EMU_IR_BSWAP16, v->raw)
                                   : v->raw;
    } else if (v->top != NOT) {
        v->low = SHR(b, v->top, 32u - 8u * v->size);
    } else {
        v->low = (v->size == 4u)   ? v->any
                 : (v->size == 2u) ? U(b, EMU_IR_ZEXT16, v->any)
                                   : U(b, EMU_IR_ZEXT8, v->any);
    }
    return v->low;
}

static uint16_t any_of(B *b, V *v)
{
    return (v->any != NOT) ? v->any : low_of(b, v);
}

static uint16_t top_of(B *b, V *v)
{
    if (v->top != NOT) {
        return v->top;
    }
    if (v->known) {
        v->top = K(b, v->k << (32u - 8u * v->size));
    } else if (v->size == 4u) {
        v->top = any_of(b, v);
    } else if (v->raw != NOT && v->size == 2u) {
        v->top = U(b, EMU_IR_BSWAP32, v->raw);
    } else {
        v->top = SHL(b, any_of(b, v), 32u - 8u * v->size);
    }
    return v->top;
}

/* What to store: only its low bytes are looked at. Not kept as `raw`,
 * which has nothing above them. */
static uint16_t raw_of(B *b, V *v)
{
    if (v->raw != NOT) {
        return v->raw;
    }
    if (v->known) {
        return K(b, emu_bswap(v->k, v->size));
    }
    if (v->size == 1u) {
        return any_of(b, v);
    }
    if (v->size == 2u && v->any == NOT && v->low == NOT) {
        return U(b, EMU_IR_BSWAP32, v->top);
    }
    return U(b, (v->size == 4u) ? EMU_IR_BSWAP32 : EMU_IR_BSWAP16,
             any_of(b, v));
}

/* Sign-extended to 32 bits. */
static uint16_t sext_of(B *b, V *v)
{
    if (v->known) {
        return K(b, (uint32_t)emu_sext(v->k, 8u * v->size));
    }
    return (v->size == 4u)   ? any_of(b, v)
           : (v->size == 2u) ? U(b, EMU_IR_SEXT16, any_of(b, v))
                             : U(b, EMU_IR_SEXT8, any_of(b, v));
}

/* The next extension word, or two, if they have to be read as they are:
 * the value in them, a byte's in the low half of its word. */
static bool ext_now(T *t, uint32_t size, V *v)
{
    const uint32_t words = (size == 4u) ? 2u : 1u;
    const uint32_t at = t->pc + 2u * t->at + ((size == 1u) ? 1u : 0u);

    if (((t->restless >> t->at) & ((1u << words) - 1u)) == 0u) {
        return false;
    }
    *v = v_raw(size, emu_ir_emit(t->b, EMU_IR_LOAD, EMU_IR_MEM_AUX(size, 0u),
                                 K(t->b, at), NOT, 0u, 0u));
    t->at += words;
    return true;
}

/* A place in memory, and its address register afterwards. */
typedef struct {
    bool known;
    uint32_t k; /* the address; or what to add to `base` */
    uint16_t base;
    uint32_t an; /* or M68K_NREGS */
    uint16_t an_new;
} M;

static uint32_t step_of(uint32_t reg, uint32_t size)
{
    return (size == 1u && reg == 7u) ? 2u : size;
}

/* d8(..,Xn), beside the base. */
static uint16_t index_of(T *t, uint32_t e)
{
    const uint16_t xn = R(t, e >> 12);

    return ((e & 0x0800u) != 0u) ? xn : U(t->b, EMU_IR_SEXT16, xn);
}

static M ea_mem(T *t, uint32_t ea, uint32_t size)
{
    B *const b = t->b;
    const uint32_t reg = M68K_EA_REG(ea);
    const uint32_t an = M68K_A0 + reg;
    M m = {
        .known = false, .k = 0u, .base = NOT, .an = M68K_NREGS, .an_new = NOT};
    V now;

    switch (M68K_EA_MODE(ea)) {
    case 2:
        m.base = R(t, an);
        break;
    case 3:
        m.base = R(t, an);
        m.an = an;
        m.an_new = ADDK(b, m.base, step_of(reg, size));
        break;
    case 4:
        m.an = an;
        m.an_new = ADDK(b, R(t, an), 0u - step_of(reg, size));
        m.base = m.an_new;
        break;
    case 5:
        m.base = R(t, an);
        if (ext_now(t, 2u, &now)) {
            m.base = OP(b, EMU_IR_ADD, m.base, sext_of(b, &now));
        } else {
            m.k = (uint32_t)emu_sext(ext16(t), 16u);
        }
        break;
    case 6: {
        const uint32_t e = ext16(t);

        m.base = OP(b, EMU_IR_ADD, R(t, an), index_of(t, e));
        m.k = (uint32_t)emu_sext(e & 0xFFu, 8u);
        break;
    }
    default:
        if (ea == M68K_EA_ABS_W || ea == M68K_EA_ABS_L) {
            const uint32_t wide = (ea == M68K_EA_ABS_W) ? 2u : 4u;

            if (ext_now(t, wide, &now)) {
                m.base = sext_of(b, &now);
                break;
            }
        }
        if (ea == M68K_EA_ABS_W) {
            m.known = true;
            m.k = (uint32_t)emu_sext(ext16(t), 16u);
        } else if (ea == M68K_EA_ABS_L) {
            m.known = true;
            m.k = ext32(t);
        } else {
            /* the pc a displacement is from is its own word's */
            const uint32_t from = t->pc + 2u * t->at;
            const uint32_t e = ext16(t);

            if (ea == M68K_EA_PC_DISP) {
                m.known = true;
                m.k = from + (uint32_t)emu_sext(e, 16u);
            } else {
                m.base = index_of(t, e);
                m.k = from + (uint32_t)emu_sext(e & 0xFFu, 8u);
            }
        }
        break;
    }
    return m;
}

static uint16_t m_addr(B *b, const M *m)
{
    return m->known ? K(b, m->k) : ADDK(b, m->base, m->k);
}

static void m_done(T *t, const M *m)
{
    if (m->an != M68K_NREGS) {
        W(t, m->an, m->an_new);
    }
}

static uint16_t load_at(T *t, const M *m, uint32_t size, uint32_t more)
{
    const uint8_t aux = (uint8_t)(EMU_IR_MEM_AUX(size, 0u) | t->others);

    if (m->known) {
        return emu_ir_emit(t->b, EMU_IR_LOAD, aux, K(t->b, m->k + more), NOT,
                           0u, 0u);
    }
    return emu_ir_emit(t->b, EMU_IR_LOAD, aux, m->base, NOT, m->k + more, 0u);
}

static void store_at(T *t, const M *m, uint32_t size, uint32_t more,
                     uint16_t raw)
{
    const uint8_t aux = (uint8_t)(EMU_IR_MEM_AUX(size, 0u) | t->others);

    t->stores = true;
    if (m->known) {
        (void)emu_ir_emit(t->b, EMU_IR_STORE, aux, K(t->b, m->k + more), raw,
                          0u, 0u);
        return;
    }
    (void)emu_ir_emit(t->b, EMU_IR_STORE, aux, m->base, raw, m->k + more, 0u);
}

/* If a 0/1 value is set, the interpreter runs this instruction. */
static void whole_if(B *b, uint8_t why, uint16_t c01)
{
    (void)emu_ir_mem_if(b, EMU_IR_LOAD, (uint8_t)(EMU_IR_MEM_AUX(2u, 0u) | why),
                        K(b, 1u), NOT, 0u, c01);
}

static V src(T *t, uint32_t ea, uint32_t size)
{
    if (M68K_EA_MODE(ea) < 2u) {
        return v_any(size, R(t, ea));
    }
    if (ea == M68K_EA_IMM) {
        V now;

        if (ext_now(t, size, &now)) {
            return now;
        }
        return v_k(size, (size == 4u) ? ext32(t) : ext16(t));
    }
    if (ea == M68K_EA_QUICK) {
        return v_k(size, (uint32_t)(int32_t)t->d->quick);
    }
    {
        const M m = ea_mem(t, ea, size);
        const V v = v_raw(size, load_at(t, &m, size, 0u));

        m_done(t, &m);
        return v;
    }
}

/* The low bits of a data register, the others as they were. */
static void set_dn(T *t, uint32_t n, V *v)
{
    B *const b = t->b;

    if (v->size == 4u) {
        W(t, n, any_of(b, v));
        return;
    }
    W(t, n,
      OP(b, EMU_IR_OR, ANDK(b, R(t, n), ~mask_of(v->size)), low_of(b, v)));
}

/* A destination that is read first: where, for put_back. */
static V rmw(T *t, uint32_t ea, uint32_t size, M *m)
{
    if (M68K_EA_MODE(ea) == 0u) {
        return v_any(size, R(t, ea));
    }
    *m = ea_mem(t, ea, size);
    return v_raw(size, load_at(t, m, size, 0u));
}

/* What was read goes back; a long's low word first, which is the
 * interpreter's if a device is to see it. */
static void store_back(T *t, const M *m, uint32_t size, uint16_t raw)
{
    const uint8_t was = t->others;

    if (size == 4u) {
        t->others = MEM_OTHERS;
    }
    store_at(t, m, size, 0u, raw);
    t->others = was;
    m_done(t, m);
}

static void put_back(T *t, uint32_t ea, const M *m, V *v)
{
    if (M68K_EA_MODE(ea) == 0u) {
        set_dn(t, ea, v);
        return;
    }
    store_back(t, m, v->size, raw_of(t->b, v));
}

/* One that is only written -- or, with `others`, that the 68000 reads and
 * does not use. A long's high word is first, but for -(An). */
static void put(T *t, uint32_t ea, V *v)
{
    M m = {.an = M68K_NREGS};

    if (M68K_EA_MODE(ea) != 0u) {
        m = ea_mem(t, ea, v->size);
    }
    if (M68K_EA_MODE(ea) == 0u || M68K_EA_MODE(ea) == 4u) {
        put_back(t, ea, &m, v);
        return;
    }
    store_at(t, &m, v->size, 0u, raw_of(t->b, v));
    m_done(t, &m);
}

/* ------------------------------------------------------------------ */
/* Condition codes                                                     */
/* ------------------------------------------------------------------ */

static void setf(B *b, emu_ir_flagsrc_t how, uint16_t x, uint16_t y,
                 uint8_t defs)
{
    (void)emu_ir_emit(b, EMU_IR_SETF, (uint8_t)how, x, y, 0u, defs);
}

/* N and Z of a value, V and C clear. */
static void flags_nz(B *b, V *v)
{
    if (v->known) {
        const uint32_t top = v->k << (32u - 8u * v->size);

        emu_ir_put(b, R_FLAGS,
                   K(b, (top & M68K_F_N) | ((top == 0u) ? M68K_F_Z : 0u)));
        return;
    }
    setf(b, EMU_IR_FS_LOGIC, top_of(b, v), NOT, EMU_IR_F_ALL);
}

/* The word from its parts: N of `top`, the others 0 or 1. */
static void flags_word(B *b, uint16_t top, uint16_t z, uint16_t v, uint16_t c)
{
    uint16_t f = OP(b, EMU_IR_OR, ANDK(b, top, M68K_F_N), SHL(b, z, 30u));

    f = OP(b, EMU_IR_OR, f, SHL(b, c, 29u));
    emu_ir_put(b, R_FLAGS, OP(b, EMU_IR_OR, f, SHL(b, v, 28u)));
}

/* A condition of the flags as they are, 0 or 1. */
static uint16_t cond01(B *b, uint32_t cc)
{
    static const uint8_t k[16] = {
        EMU_IR_C_ALWAYS, EMU_IR_C_ALWAYS, EMU_IR_C_GTU, EMU_IR_C_LEU,
        EMU_IR_C_GEU,    EMU_IR_C_LTU,    EMU_IR_C_NE,  EMU_IR_C_EQ,
        EMU_IR_C_VC,     EMU_IR_C_VS,     EMU_IR_C_PL,  EMU_IR_C_MI,
        EMU_IR_C_GE,     EMU_IR_C_LT,     EMU_IR_C_GT,  EMU_IR_C_LE,
    };

    if (cc < 2u) {
        return K(b, 1u - cc);
    }
    return emu_ir_emit(b, EMU_IR_GETCOND, k[cc], NOT, NOT, 0u, 0u);
}

/* ------------------------------------------------------------------ */
/* Arithmetic                                                          */
/* ------------------------------------------------------------------ */

/* dst + src, or dst - src. */
static void lower_add(T *t, bool sub)
{
    B *const b = t->b;
    const uint32_t size = t->d->size;
    M m = {.an = M68K_NREGS};
    V s = src(t, t->d->src, size);
    V v = rmw(t, t->d->dst, size, &m);
    const uint16_t x = top_of(b, &v);
    const uint16_t y = top_of(b, &s);
    const uint16_t r = OP(b, sub ? EMU_IR_SUB : EMU_IR_ADD, x, y);
    V res = v_top(size, r);

    put_back(t, t->d->dst, &m, &res);
    setf(b, sub ? EMU_IR_FS_SUB : EMU_IR_FS_ADD, x, y, EMU_IR_F_ALL);
    emu_ir_put(b, R_X,
               sub ? CC(b, EMU_IR_C_LTU, x, y) : CC(b, EMU_IR_C_LTU, r, y));
}

/* The forms with X, which only ever clear Z. */
static void lower_addx(T *t, bool sub, bool neg)
{
    B *const b = t->b;
    const uint32_t size = t->d->size;
    const uint32_t sh = 32u - 8u * size;
    M m = {.an = M68K_NREGS};
    V s;
    V v;

    if (!neg && size == 4u) {
        t->others = MEM_OTHERS; /* these read the low word first too */
    }
    s = neg ? v_of(size) : src(t, t->d->src, size);
    v = rmw(t, t->d->dst, size, &m);

    const uint16_t x = neg ? K(b, 0u) : top_of(b, &v);
    const uint16_t y = neg ? top_of(b, &v) : top_of(b, &s);
    const uint16_t in = SHL(b, emu_ir_get(b, R_X), sh);
    const emu_ir_op_t op = sub ? EMU_IR_SUB : EMU_IR_ADD;
    const uint16_t r = OP(b, op, OP(b, op, x, y), in);
    V res = v_top(size, r);
    uint16_t carry;
    uint16_t over;

    put_back(t, t->d->dst, &m, &res);
    if (sub) {
        /* borrow: (y & ~x) | (r & (y | ~x)) */
        const uint16_t nx = U(b, EMU_IR_NOT, x);

        carry = OP(b, EMU_IR_OR, OP(b, EMU_IR_AND, y, nx),
                   OP(b, EMU_IR_AND, r, OP(b, EMU_IR_OR, y, nx)));
        over =
            OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, y, x), OP(b, EMU_IR_XOR, x, r));
    } else {
        carry =
            OP(b, EMU_IR_OR, OP(b, EMU_IR_AND, y, x),
               OP(b, EMU_IR_AND, U(b, EMU_IR_NOT, r), OP(b, EMU_IR_OR, y, x)));
        over =
            OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, y, r), OP(b, EMU_IR_XOR, x, r));
    }
    carry = SHR(b, carry, 31u);
    {
        const uint16_t was = ANDK(b, SHR(b, emu_ir_get(b, R_FLAGS), 30u), 1u);

        flags_word(b, r,
                   OP(b, EMU_IR_AND, was, CC(b, EMU_IR_C_EQ, r, K(b, 0u))),
                   SHR(b, over, 31u), carry);
    }
    emu_ir_put(b, R_X, carry);
}

static void lower_logic(T *t)
{
    B *const b = t->b;
    const uint32_t size = t->d->size;
    const uint32_t op = t->d->op;
    const bool dn = M68K_EA_MODE(t->d->dst) == 0u;
    M m = {.an = M68K_NREGS};
    V s;
    V v;
    uint16_t r;

    if (op == (uint32_t)M68K_OP_NOT) {
        s = v_k(size, 0xFFFFFFFFu);
    } else {
        s = src(t, t->d->src, size);
    }
    v = rmw(t, t->d->dst, size, &m);
    if (dn && size != 4u) {
        /* The whole register: what is above the operand is kept by what
         * the source has there, zeros or ones. */
        if (op == (uint32_t)M68K_OP_AND) {
            r = OP(b, EMU_IR_AND, any_of(b, &v),
                   s.known
                       ? K(b, s.k | ~mask_of(size))
                       : OP(b, EMU_IR_OR, any_of(b, &s), K(b, ~mask_of(size))));
        } else {
            r = OP(b, (op == (uint32_t)M68K_OP_OR) ? EMU_IR_OR : EMU_IR_XOR,
                   any_of(b, &v), low_of(b, &s));
        }
        W(t, t->d->dst, r);
        v = v_any(size, r);
        flags_nz(b, &v);
        return;
    }
    if (!dn && v.raw != NOT) {
        /* the same either way round */
        r = OP(b,
               (op == (uint32_t)M68K_OP_AND)  ? EMU_IR_AND
               : (op == (uint32_t)M68K_OP_OR) ? EMU_IR_OR
                                              : EMU_IR_XOR,
               v.raw, raw_of(b, &s));
        store_back(t, &m, size, r);
        /* a word's could have had something above it */
        v = v_raw(size, (size == 2u)   ? U(b, EMU_IR_ZEXT16, r)
                        : (size == 1u) ? U(b, EMU_IR_ZEXT8, r)
                                       : r);
        flags_nz(b, &v);
        return;
    }
    r = OP(b,
           (op == (uint32_t)M68K_OP_AND)  ? EMU_IR_AND
           : (op == (uint32_t)M68K_OP_OR) ? EMU_IR_OR
                                          : EMU_IR_XOR,
           any_of(b, &v), any_of(b, &s));
    v = v_any(size, r);
    put_back(t, t->d->dst, &m, &v);
    flags_nz(b, &v);
}

/* How many of a halfword's bits are set, which is what a multiply's time
 * is made of: counted two, four and eight at a time where the host cannot. */
static uint16_t ones16(B *b, uint16_t x)
{
    if (emu_ir_can_lower(EMU_IR_POPCNT, 0u)) {
        return U(b, EMU_IR_POPCNT, x);
    }
    x = OP(b, EMU_IR_SUB, x, ANDK(b, SHR(b, x, 1u), 0x5555u));
    x = OP(b, EMU_IR_ADD, ANDK(b, x, 0x3333u), ANDK(b, SHR(b, x, 2u), 0x3333u));
    x = ANDK(b, OP(b, EMU_IR_ADD, x, SHR(b, x, 4u)), 0x0F0Fu);
    return ANDK(b, OP(b, EMU_IR_ADD, x, SHR(b, x, 8u)), 0x1Fu);
}

static void lower_mul(T *t, bool sgn)
{
    B *const b = t->b;
    V s;
    V v;
    V res;
    uint16_t bits;

    s = src(t, t->d->src, 2u);
    v = v_any(2u, R(t, t->d->dst));
    if (sgn) {
        const uint16_t x = sext_of(b, &s);

        res = v_any(4u, OP(b, EMU_IR_MUL, sext_of(b, &v), x));
        bits = ANDK(b, OP(b, EMU_IR_XOR, x, SHL(b, x, 1u)), 0xFFFFu);
    } else {
        bits = low_of(b, &s);
        res = v_any(4u, OP(b, EMU_IR_MUL, low_of(b, &v), bits));
    }
    if (s.known) {
        const uint32_t k = sgn ? ((s.k ^ (s.k << 1)) & 0xFFFFu) : s.k;

        t->more = 2u * (uint32_t)__builtin_popcount(k);
    } else {
        t->dyn = SHL(b, ones16(b, bits), 1u);
        t->most = 32u;
    }
    W(t, t->d->dst, res.any);
    flags_nz(b, &res);
}

/* ------------------------------------------------------------------ */
/* Shifts                                                              */
/* ------------------------------------------------------------------ */

/* Everything a shift leaves, once its result is stored. `x` is the new X,
 * or NOT; `over` V, or NOT for 0. */
static void shift_flags(T *t, V *res, uint16_t carry, uint16_t over, uint16_t x)
{
    B *const b = t->b;
    const uint16_t top = top_of(b, res);

    if (over == NOT) {
        setf(b, EMU_IR_FS_SHIFT, top, carry, EMU_IR_F_ALL);
    } else {
        flags_word(b, top, CC(b, EMU_IR_C_EQ, top, K(b, 0u)), over, carry);
    }
    if (x != NOT) {
        emu_ir_put(b, R_X, x);
    }
}

/* By 1 to 8. */
static bool lower_shift_k(T *t, uint32_t n)
{
    B *const b = t->b;
    const uint32_t op = t->d->op;
    const uint32_t size = t->d->size;
    const uint32_t bits = 8u * size;
    const uint32_t k = n & (bits - 1u);
    uint16_t carry;
    uint16_t over = NOT;
    uint16_t r;
    bool x_too = true;
    M m = {.an = M68K_NREGS};
    V v;
    V res;

    if ((op == (uint32_t)M68K_OP_ROXL || op == (uint32_t)M68K_OP_ROXR) &&
        n != 1u) {
        return false;
    }
    v = rmw(t, t->d->dst, size, &m);
    switch ((m68k_op_t)op) {
    case M68K_OP_LSL:
    case M68K_OP_ASL: {
        const uint16_t x = top_of(b, &v);

        r = SHL(b, x, n);
        carry = ANDK(b, SHR(b, x, 32u - n), 1u);
        if (op == (uint32_t)M68K_OP_ASL) {
            /* The sign was the same all the way if the way back gives
             * what there was. */
            over = CC(b, EMU_IR_C_NE, SAR(b, r, n), x);
        }
        res = v_top(size, r);
        break;
    }
    case M68K_OP_LSR: {
        const uint16_t x = low_of(b, &v);

        r = SHR(b, x, n);
        carry = ANDK(b, SHR(b, x, n - 1u), 1u);
        res = v_any(size, r);
        res.low = r;
        break;
    }
    case M68K_OP_ASR: {
        const uint16_t x = sext_of(b, &v);

        r = SAR(b, x, n);
        carry = ANDK(b, SHR(b, x, n - 1u), 1u);
        res = v_any(size, r);
        break;
    }
    case M68K_OP_ROL:
        x_too = false;
        r = low_of(b, &v);
        if (size == 4u) {
            r = OPI(b, EMU_IR_ROTLI, r, n);
        } else if (k != 0u) {
            r = OP(b, EMU_IR_OR, SHL(b, r, k), SHR(b, r, bits - k));
        }
        carry = ANDK(b, r, 1u);
        res = v_any(size, r);
        break;
    case M68K_OP_ROR:
        x_too = false;
        r = low_of(b, &v);
        if (size == 4u) {
            r = OPI(b, EMU_IR_ROTLI, r, 32u - n);
        } else if (k != 0u) {
            r = OP(b, EMU_IR_OR, SHR(b, r, k), SHL(b, r, bits - k));
        }
        carry = ANDK(b, SHR(b, r, bits - 1u), 1u);
        res = v_any(size, r);
        break;
    case M68K_OP_ROXL: {
        const uint16_t x = low_of(b, &v);

        r = OP(b, EMU_IR_OR, SHL(b, x, 1u), emu_ir_get(b, R_X));
        carry = SHR(b, x, bits - 1u);
        res = v_any(size, r);
        break;
    }
    default: { /* ROXR */
        const uint16_t x = low_of(b, &v);

        r = OP(b, EMU_IR_OR, SHR(b, x, 1u),
               SHL(b, emu_ir_get(b, R_X), bits - 1u));
        carry = ANDK(b, x, 1u);
        res = v_any(size, r);
        res.low = r;
        break;
    }
    }
    put_back(t, t->d->dst, &m, &res);
    shift_flags(t, &res, carry, over, x_too ? carry : NOT);
    return true;
}

/* By 0 to 31. */
static uint16_t rotl32(B *b, uint16_t x, uint16_t n)
{
    if (emu_ir_can_lower(EMU_IR_ROTL, 0u)) {
        return OP(b, EMU_IR_ROTL, x, n);
    }
    /* the other way by the rest, modulo 32: by 0 both are x */
    return OP(b, EMU_IR_OR, OP(b, EMU_IR_SHL, x, n),
              OP(b, EMU_IR_SHR, x, ANDK(b, U(b, EMU_IR_NEG, n), 31u)));
}

/*
 * By a register's low six bits, on a data register. The IR's shifts take
 * their count modulo 32, so what is past it is masked: `past` is 1 there,
 * and past - 1 all ones where it is not. By 0, C is clear and X left.
 */
static bool lower_shift_r(T *t)
{
    B *const b = t->b;
    const uint32_t op = t->d->op;
    const uint32_t size = t->d->size;
    const uint32_t bits = 8u * size;
    const uint16_t one = K(b, 1u);
    uint16_t n;
    uint16_t some;
    uint16_t carry;
    uint16_t over = NOT;
    uint16_t r;
    bool x_too = true;
    V v;
    V res;

    if (op == (uint32_t)M68K_OP_ROXL || op == (uint32_t)M68K_OP_ROXR) {
        return false;
    }
    n = ANDK(b, R(t, t->d->src), 63u);
    some = CC(b, EMU_IR_C_NE, n, K(b, 0u));
    v = v_any(size, R(t, t->d->dst));
    switch ((m68k_op_t)op) {
    case M68K_OP_LSL:
    case M68K_OP_ASL:
    case M68K_OP_LSR: {
        const bool left = op != (uint32_t)M68K_OP_LSR;
        const uint16_t x = left ? top_of(b, &v) : low_of(b, &v);
        const uint16_t past = CC(b, EMU_IR_C_GEU, n, K(b, 32u));
        const uint16_t before = OP(b, EMU_IR_SUB, n, one);

        r = OP(b, EMU_IR_AND, OP(b, left ? EMU_IR_SHL : EMU_IR_SHR, x, n),
               OP(b, EMU_IR_SUB, past, one));
        /* the last bit out: from 1 to 32 there is one */
        carry = OP(b, EMU_IR_SHR, x,
                   left ? OP(b, EMU_IR_SUB, K(b, 32u), n) : before);
        carry =
            OP(b, EMU_IR_AND, carry, CC(b, EMU_IR_C_LTU, before, K(b, 32u)));
        if (op == (uint32_t)M68K_OP_ASL) {
            over = CC(b, EMU_IR_C_NE, OP(b, EMU_IR_SAR, r, n), x);
        }
        if (left) {
            res = v_top(size, r);
        } else {
            res = v_any(size, r);
            res.low = r;
        }
        break;
    }
    case M68K_OP_ASR: {
        /* past 31, as by 31 */
        const uint16_t x = sext_of(b, &v);
        const uint16_t all =
            U(b, EMU_IR_NEG, CC(b, EMU_IR_C_GEU, n, K(b, 32u)));
        const uint16_t before = OP(b, EMU_IR_SUB, n, one);
        const uint16_t alls =
            U(b, EMU_IR_NEG, CC(b, EMU_IR_C_GEU, before, K(b, 32u)));

        r = OP(b, EMU_IR_SAR, x, ANDK(b, OP(b, EMU_IR_OR, n, all), 31u));
        carry =
            OP(b, EMU_IR_SHR, x, ANDK(b, OP(b, EMU_IR_OR, before, alls), 31u));
        carry = OP(b, EMU_IR_AND, carry, some);
        res = v_any(size, r);
        break;
    }
    default: { /* ROL, ROR */
        const bool left = op == (uint32_t)M68K_OP_ROL;

        x_too = false;
        r = low_of(b, &v);
        if (size == 4u) {
            r = rotl32(b, r, ANDK(b, left ? n : U(b, EMU_IR_NEG, n), 31u));
        } else {
            const uint16_t k = ANDK(b, n, bits - 1u);
            const uint16_t rest = OP(b, EMU_IR_SUB, K(b, bits), k);

            r = OP(b, EMU_IR_OR, OP(b, left ? EMU_IR_SHL : EMU_IR_SHR, r, k),
                   OP(b, left ? EMU_IR_SHR : EMU_IR_SHL, r, rest));
        }
        carry = OP(b, EMU_IR_AND, left ? r : SHR(b, r, bits - 1u), some);
        res = v_any(size, r);
        break;
    }
    }
    set_dn(t, t->d->dst, &res);
    t->dyn = SHL(b, n, 1u);
    t->most = 126u;
    if (x_too) {
        /* X unless n is 0: X ^ ((X ^ C) & some) */
        const uint16_t was = emu_ir_get(b, R_X);

        shift_flags(t, &res, carry, over,
                    OP(b, EMU_IR_XOR, was,
                       OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, was, carry), some)));
    } else {
        shift_flags(t, &res, carry, over, NOT);
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Bits, and the rest of the data                                      */
/* ------------------------------------------------------------------ */

static void lower_bit(T *t)
{
    B *const b = t->b;
    const uint32_t op = t->d->op;
    const uint32_t size = t->d->size;
    const uint32_t m = 8u * size - 1u;
    M at = {.an = M68K_NREGS};
    uint16_t bit;
    uint16_t x;
    V v;

    if (t->d->src == M68K_EA_IMM) {
        const uint32_t n = ext16(t) & m;

        bit = K(b, 1u << n);
        if (op != (uint32_t)M68K_OP_BTST) {
            t->more = (n >> 3) & 2u; /* the high half of a register */
        }
    } else {
        const uint16_t n = ANDK(b, R(t, t->d->src), m);

        bit = OP(b, EMU_IR_SHL, K(b, 1u), n);
        if (op != (uint32_t)M68K_OP_BTST && size == 4u) {
            t->dyn = ANDK(b, SHR(b, n, 3u), 2u);
            t->most = 2u;
        }
    }
    if (op == (uint32_t)M68K_OP_BTST) {
        v = src(t, t->d->dst, size);
        x = any_of(b, &v);
    } else {
        V res;

        v = rmw(t, t->d->dst, size, &at);
        x = any_of(b, &v);
        res = v_any(size, (op == (uint32_t)M68K_OP_BCHG)
                              ? OP(b, EMU_IR_XOR, x, bit)
                          : (op == (uint32_t)M68K_OP_BSET)
                              ? OP(b, EMU_IR_OR, x, bit)
                              : OP(b, EMU_IR_AND, x, U(b, EMU_IR_NOT, bit)));
        put_back(t, t->d->dst, &at, &res);
    }
    setf(b, EMU_IR_FS_ZS, OP(b, EMU_IR_AND, x, bit), NOT, EMU_IR_F_Z);
}

/*
 * MOVEM of more than one access, all of its memory asked for at once: a
 * register is then loaded where it lives, for nothing after can fail. The
 * order of the words on the bus is the interpreter's to keep, where there
 * is something that could tell (m68k_ir_span).
 */
static void movem_span(T *t, bool to_mem, uint32_t list)
{
    B *const b = t->b;
    const uint32_t size = t->d->size;
    const uint32_t ea = to_mem ? t->d->dst : t->d->src;
    const uint32_t an = M68K_A0 + M68K_EA_REG(ea);
    const uint32_t bytes = size * (uint32_t)__builtin_popcount(list);
    const bool down = to_mem && M68K_EA_MODE(ea) == 4u;
    const uint8_t aux = EMU_IR_MEM_AUX(size, 0u);
    uint16_t at;
    uint16_t s;
    uint32_t off = 0u;

    if (down) { /* whose list is the other way round: A7 is bit 0 */
        at = ADDK(b, R(t, an), 0u - bytes);
    } else {
        const M m = ea_mem(t, ea, size);

        at = m_addr(b, &m);
    }
    /* to registers, one word more than they take: it has to be there */
    t->stores = t->stores || to_mem;
    s = emu_ir_emit(b, EMU_IR_SPAN, 0u, at, NOT,
                    EMU_IR_SPAN_IMM(bytes + (to_mem ? 0u : 2u), 2u, to_mem), 0u);
    for (uint32_t i = 0u; i < M68K_NREGS; i++) {
        if (((list >> (down ? 15u - i : i)) & 1u) == 0u) {
            continue;
        }
        if (to_mem) {
            V v = v_any(size, R(t, i));

            (void)emu_ir_emit(b, EMU_IR_SPAN_ST, aux, s, raw_of(b, &v), off, 0u);
        } else {
            V v = v_raw(size, emu_ir_emit(b, EMU_IR_SPAN_LD, aux, s, NOT, off, 0u));

            emu_ir_put(b, i, sext_of(b, &v));
        }
        off += size;
    }
    if (down) {
        W(t, an, at);
    } else if (M68K_EA_MODE(ea) == 3u) {
        W(t, an, ADDK(b, at, bytes)); /* over what was loaded */
    }
}

static void lower_movem(T *t, bool to_mem)
{
    B *const b = t->b;
    const uint32_t size = t->d->size;
    const uint32_t ea = to_mem ? t->d->dst : t->d->src;
    const uint32_t list = ext16(t);
    const uint32_t an = M68K_A0 + M68K_EA_REG(ea);
    uint32_t n = 0u;

    t->others = MEM_OTHERS;
    t->more = 2u * size * (uint32_t)__builtin_popcount(list);
    if (__builtin_popcount(list) + (to_mem ? 0 : 1) > 1) {
        movem_span(t, to_mem, list);
        return;
    }
    if (to_mem && M68K_EA_MODE(ea) == 4u) {
        const M m = {.base = R(t, an), .an = M68K_NREGS};

        for (uint32_t i = 0u; i < M68K_NREGS; i++) {
            if (((list >> i) & 1u) != 0u) {
                V v = v_any(size, R(t, 15u - i));

                n++;
                store_at(t, &m, size, 0u - n * size, raw_of(b, &v));
            }
        }
        W(t, an, ADDK(b, m.base, 0u - n * size));
        return;
    }
    {
        M m = ea_mem(t, ea, size);
        uint16_t got[M68K_NREGS];

        for (uint32_t i = 0u; i < M68K_NREGS; i++) {
            if (((list >> i) & 1u) == 0u) {
                continue;
            }
            if (to_mem) {
                V v = v_any(size, R(t, i));

                store_at(t, &m, size, n * size, raw_of(b, &v));
            } else {
                V v = v_raw(size, load_at(t, &m, size, n * size));

                got[i] = sext_of(b, &v);
            }
            n++;
        }
        if (to_mem) {
            return;
        }
        /* and one word more, which it has no use for: it has to be there */
        (void)load_at(t, &m, 2u, n * size);
        for (uint32_t i = 0u; i < M68K_NREGS; i++) {
            if (((list >> i) & 1u) != 0u) {
                W(t, i, got[i]);
            }
        }
        if (M68K_EA_MODE(ea) == 3u) {
            W(t, an, ADDK(b, m.base, n * size)); /* over what was loaded */
        }
    }
}

/* ------------------------------------------------------------------ */
/* Control flow                                                        */
/* ------------------------------------------------------------------ */

/* A long on the stack. */
static void push32(T *t, uint16_t v)
{
    B *const b = t->b;
    const uint16_t sp = ADDK(b, R(t, M68K_SP), 0u - 4u);
    const M m = {.base = sp, .an = M68K_NREGS};
    V x = v_any(4u, v);

    store_at(t, &m, 4u, 0u, raw_of(b, &x));
    W(t, M68K_SP, sp);
}

static uint32_t branch_to(T *t)
{
    return t->pc + 2u +
           ((t->d->size == 1u) ? (uint32_t)(int32_t)t->d->quick
                               : (uint32_t)emu_sext(word_at(t, 1u), 16u));
}

static bool lower_dbcc(T *t)
{
    B *const b = t->b;
    const uint32_t dn = t->d->src;
    const uint32_t to = t->pc + 2u + (uint32_t)emu_sext(word_at(t, 1u), 16u);
    const uint16_t was = R(t, dn);
    uint16_t v;
    uint16_t on;

    if ((to & 1u) != 0u || t->d->cond == 0u) {
        return false; /* DBT is a NOP nobody writes */
    }
    t->to = to;
    t->go = GO_IF;
    if (t->d->cond == 1u) {
        v = U(b, EMU_IR_ZEXT16, ADDK(b, was, 0xFFFFFFFFu));
        t->where = CC(b, EMU_IR_C_NE, v, K(b, 0xFFFFu));
        t->more = 4u;
    } else {
        /* 1 to go on counting: the condition is not met */
        on = cond01(b, t->d->cond ^ 1u);
        v = U(b, EMU_IR_ZEXT16, OP(b, EMU_IR_SUB, was, on));
        t->where = OP(b, EMU_IR_AND, on, CC(b, EMU_IR_C_NE, v, K(b, 0xFFFFu)));
        t->more = 2u;
        t->dyn = SHL(b, on, 1u); /* on the way on, 2 more if it ran out */
        t->most = 2u;
    }
    W(t, dn, OP(b, EMU_IR_OR, ANDK(b, was, 0xFFFF0000u), v));
    return true;
}

/* ------------------------------------------------------------------ */
/* One instruction                                                     */
/* ------------------------------------------------------------------ */

/* False for one the interpreter is to run; nothing it emitted is kept. */
static bool lower_native(T *t)
{
    B *const b = t->b;
    const I *const d = t->d;
    const uint32_t size = d->size;
    M m = {.an = M68K_NREGS};
    uint16_t x;
    V s;
    V v;

    switch ((m68k_op_t)d->op) {
    case M68K_OP_MOVE:
        s = src(t, d->src, size);
        put(t, d->dst, &s);
        flags_nz(b, &s);
        return true;
    case M68K_OP_MOVEA:
        s = src(t, d->src, size);
        W(t, d->dst, sext_of(b, &s));
        return true;
    case M68K_OP_MOVEQ:
        s = v_k(4u, (uint32_t)(int32_t)d->quick);
        W(t, d->dst, any_of(b, &s));
        flags_nz(b, &s);
        return true;
    case M68K_OP_MOVEM_TO_MEM:
    case M68K_OP_MOVEM_TO_REG:
        lower_movem(t, d->op == (uint8_t)M68K_OP_MOVEM_TO_MEM);
        return true;
    case M68K_OP_LEA:
        m = ea_mem(t, d->src, 4u);
        W(t, d->dst, m_addr(b, &m));
        return true;
    case M68K_OP_PEA:
        m = ea_mem(t, d->src, 4u);
        push32(t, m_addr(b, &m));
        return true;
    case M68K_OP_LINK: {
        const uint16_t sp = ADDK(b, R(t, M68K_SP), 0u - 4u);

        push32(t, R(t, d->src));
        W(t, d->src, sp);
        W(t, M68K_SP, ADDK(b, sp, (uint32_t)emu_sext(ext16(t), 16u)));
        return true;
    }
    case M68K_OP_UNLK:
        x = R(t, d->src);
        m.base = x;
        v = v_raw(4u, load_at(t, &m, 4u, 0u));
        W(t, M68K_SP, ADDK(b, x, 4u));
        W(t, d->src, any_of(b, &v));
        return true;
    case M68K_OP_EXG:
        x = R(t, d->src);
        W(t, d->src, R(t, d->dst));
        W(t, d->dst, x);
        return true;
    case M68K_OP_SWAP:
        v = v_any(4u, OPI(b, EMU_IR_ROTLI, R(t, d->dst), 16u));
        W(t, d->dst, v.any);
        flags_nz(b, &v);
        return true;

    case M68K_OP_ADD:
    case M68K_OP_SUB:
        lower_add(t, d->op == (uint8_t)M68K_OP_SUB);
        return true;
    case M68K_OP_NEG: {
        v = rmw(t, d->dst, size, &m);
        const uint16_t zero = K(b, 0u);
        const uint16_t y = top_of(b, &v);
        V res = v_top(size, OP(b, EMU_IR_SUB, zero, y));

        put_back(t, d->dst, &m, &res);
        setf(b, EMU_IR_FS_SUB, zero, y, EMU_IR_F_ALL);
        emu_ir_put(b, R_X, CC(b, EMU_IR_C_NE, y, zero));
        return true;
    }
    case M68K_OP_ADDX:
        lower_addx(t, false, false);
        return true;
    case M68K_OP_SUBX:
        lower_addx(t, true, false);
        return true;
    case M68K_OP_NEGX:
        lower_addx(t, true, true);
        return true;
    case M68K_OP_CMP:
        s = src(t, d->src, size);
        v = src(t, d->dst, size);
        x = top_of(b, &v);
        setf(b, EMU_IR_FS_SUB, x, top_of(b, &s), EMU_IR_F_ALL);
        return true;
    case M68K_OP_CMPA:
        s = src(t, d->src, size);
        x = R(t, d->dst);
        setf(b, EMU_IR_FS_SUB, x, sext_of(b, &s), EMU_IR_F_ALL);
        return true;
    case M68K_OP_ADDA:
    case M68K_OP_SUBA:
        s = src(t, d->src, size);
        x = R(t, d->dst);
        W(t, d->dst,
          OP(b, (d->op == (uint8_t)M68K_OP_ADDA) ? EMU_IR_ADD : EMU_IR_SUB, x,
             sext_of(b, &s)));
        return true;
    case M68K_OP_MULU:
    case M68K_OP_MULS:
        lower_mul(t, d->op == (uint8_t)M68K_OP_MULS);
        return true;
    case M68K_OP_EXT:
        s = v_any(size / 2u, R(t, d->dst));
        v = v_any(size, sext_of(b, &s));
        set_dn(t, d->dst, &v);
        flags_nz(b, &v);
        return true;

    case M68K_OP_AND:
    case M68K_OP_OR:
    case M68K_OP_EOR:
    case M68K_OP_NOT:
        lower_logic(t);
        return true;
    case M68K_OP_CLR:
        t->others = MEM_OTHERS;
        v = v_k(size, 0u);
        put(t, d->dst, &v);
        flags_nz(b, &v);
        return true;
    case M68K_OP_TST:
        v = src(t, d->dst, size);
        flags_nz(b, &v);
        return true;
    case M68K_OP_TAS: {
        v = rmw(t, d->dst, 1u, &m);
        V res = v_any(1u, OP(b, EMU_IR_OR, any_of(b, &v), K(b, 0x80u)));

        put_back(t, d->dst, &m, &res);
        flags_nz(b, &v); /* of what was there */
        return true;
    }
    case M68K_OP_SCC:
        t->others = MEM_OTHERS;
        x = cond01(b, d->cond);
        v = v_any(1u, U(b, EMU_IR_NEG, x));
        put(t, d->dst, &v);
        if (M68K_EA_MODE(d->dst) == 0u) {
            t->dyn = SHL(b, x, 1u);
            t->most = 2u;
        }
        return true;

    case M68K_OP_ASL:
    case M68K_OP_ASR:
    case M68K_OP_LSL:
    case M68K_OP_LSR:
    case M68K_OP_ROXL:
    case M68K_OP_ROXR:
    case M68K_OP_ROL:
    case M68K_OP_ROR:
        return (d->src == M68K_EA_QUICK) ? lower_shift_k(t, (uint32_t)d->quick)
                                         : lower_shift_r(t);

    case M68K_OP_BTST:
    case M68K_OP_BCHG:
    case M68K_OP_BCLR:
    case M68K_OP_BSET:
        lower_bit(t);
        return true;

    case M68K_OP_BCC:
        t->to = branch_to(t);
        if ((t->to & 1u) != 0u) {
            return false;
        }
        t->where = cond01(b, d->cond);
        t->go = GO_IF;
        t->more = 4u * (d->words - 1u);
        t->more_taken = 2u;
        return true;
    case M68K_OP_BRA:
    case M68K_OP_BSR:
        t->to = branch_to(t);
        if ((t->to & 1u) != 0u) {
            return false;
        }
        if (d->op == (uint8_t)M68K_OP_BSR) {
            push32(t, K(b, next_pc(t)));
        }
        t->go = GO_CONST;
        return true;
    case M68K_OP_DBCC:
        return lower_dbcc(t);
    case M68K_OP_JMP:
    case M68K_OP_JSR:
        m = ea_mem(t, d->src, 4u);
        if (m.known) {
            if ((m.k & 1u) != 0u) {
                return false;
            }
            t->to = m.k;
            t->go = GO_CONST;
        } else {
            t->where = m_addr(b, &m);
            whole_if(b, MEM_WHOLE, ANDK(b, t->where, 1u));
            t->go = GO_VALUE;
        }
        if (d->op == (uint8_t)M68K_OP_JSR) {
            push32(t, K(b, next_pc(t)));
        }
        return true;
    case M68K_OP_RTS:
        x = R(t, M68K_SP);
        m.base = x;
        v = v_raw(4u, load_at(t, &m, 4u, 0u));
        t->where = any_of(b, &v);
        whole_if(b, MEM_WHOLE, ANDK(b, t->where, 1u));
        W(t, M68K_SP, ADDK(b, x, 4u));
        t->go = GO_VALUE;
        return true;
    case M68K_OP_NOP:
        return true;

    case M68K_OP_MOVE_TO_USP:
    case M68K_OP_MOVE_FROM_USP:
        /* the user's is the other one while the supervisor runs, and who
         * else tries has a privilege violation */
        whole_if(b, MEM_WHOLE,
                 CC(b, EMU_IR_C_EQ, ANDK(b, emu_ir_get(b, R_SYS), M68K_SR_S),
                    K(b, 0u)));
        if (d->op == (uint8_t)M68K_OP_MOVE_TO_USP) {
            W(t, R_OTHER_SP, R(t, d->src));
        } else {
            W(t, d->dst, emu_ir_get(b, R_OTHER_SP));
        }
        return true;
    default:
        return false;
    }
}

/* Whether what follows it in memory is what is run next, by an instruction
 * the interpreter is given: these the block ends with. */
static bool goes_elsewhere(const I *d)
{
    switch ((m68k_op_t)d->op) {
    case M68K_OP_BCC:
    case M68K_OP_BRA:
    case M68K_OP_BSR:
    case M68K_OP_DBCC:
    case M68K_OP_JMP:
    case M68K_OP_JSR:
    case M68K_OP_RTS:
    case M68K_OP_RTR:
    case M68K_OP_RTE:
    case M68K_OP_TRAP:
    case M68K_OP_STOP:
    case M68K_OP_RESET:
    case M68K_OP_ILLEGAL:
    case M68K_OP_LINE_A:
    case M68K_OP_LINE_F:
        return true;
    default:
        return false;
    }
}

/* ------------------------------------------------------------------ */
/* The clock, in a block                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    uint16_t base; /* R_LEFT as of the last thing that was not known   */
    uint32_t since; /* clock periods after it                           */
    uint32_t most; /* at most, since the block started                 */
    uint32_t round; /* m68k_cpu_t::bus_round                            */
} clk_t;

/* R_LEFT once `t` has run, with `more` periods on top of the table's. */
static void tick(B *b, clk_t *k, const T *t, uint32_t more, uint16_t dyn,
                 bool keep)
{
    const uint32_t cost = t->d->cycles + more;

    if (dyn != NOT) {
        uint16_t n = ADDK(b, dyn, cost + k->round);
        uint16_t left;

        if (k->round != 0u) {
            n = ANDK(b, n, ~k->round);
        }
        left = OP(b, EMU_IR_SUB, ADDK(b, k->base, 0u - k->since), n);
        emu_ir_put(b, R_LEFT, left);
        if (keep) {
            k->base = left;
            k->since = 0u;
            k->most += (t->most + cost + k->round) & ~k->round;
        }
        return;
    }
    {
        const uint32_t n = (cost + k->round) & ~k->round;

        emu_ir_put(b, R_LEFT, ADDK(b, k->base, 0u - (k->since + n)));
        if (keep) {
            k->since += n;
            k->most += n;
        }
    }
}

/* ------------------------------------------------------------------ */
/* A loop that waits                                                   */
/* ------------------------------------------------------------------ */

/* The flags a condition is made of. */
static uint8_t flags_of(uint8_t cond)
{
    switch ((emu_ir_cond_t)cond) {
    case EMU_IR_C_EQ:
    case EMU_IR_C_NE:
        return EMU_IR_F_Z;
    case EMU_IR_C_MI:
    case EMU_IR_C_PL:
        return EMU_IR_F_S;
    default:
        return EMU_IR_F_ALL;
    }
}

/*
 * Whether another turn of the IR from `from` on can only do what the last
 * did: it stores nothing, calls nothing, and reads no register or flag as
 * the turn before may have left it. **An operation not named here is
 * something else**, and the loop is made turn by turn.
 */
static bool waits(const B *b, uint32_t from)
{
    uint32_t reads = 0u;
    uint32_t puts = 0u;
    uint8_t set = 0u; /* the flags this turn has set */

    for (uint32_t i = from; i < b->count; i++) {
        const emu_ir_insn_t *const in = &b->insn[i];

        switch ((emu_ir_op_t)in->op) {
        case EMU_IR_GET:
            if (in->imm == R_LEFT || (in->imm == R_FLAGS && set == EMU_IR_F_ALL)) {
                break; /* time passes, and that is all */
            }
            reads |= (in->imm == R_FLAGS || ((puts >> in->imm) & 1u) == 0u)
                         ? 1u << in->imm
                         : 0u;
            break;
        case EMU_IR_PUT:
            if (in->imm != R_LEFT) {
                puts |= 1u << in->imm;
            }
            set = (in->imm == R_FLAGS) ? EMU_IR_F_ALL : set;
            break;
        case EMU_IR_SETF:
            puts |= 1u << R_FLAGS;
            set |= in->live;
            break;
        case EMU_IR_GETCOND:
            reads |= ((flags_of(in->aux) & ~set) != 0u) ? 1u << R_FLAGS : 0u;
            break;
        case EMU_IR_LOAD: /* a device's is asked about when it runs */
        case EMU_IR_CONST:
        case EMU_IR_SETPC:
        case EMU_IR_RETIRE:
        case EMU_IR_EXIT_IF:
        case EMU_IR_SETCC:
        case EMU_IR_MOV:
        case EMU_IR_ADD:
        case EMU_IR_SUB:
        case EMU_IR_AND:
        case EMU_IR_OR:
        case EMU_IR_XOR:
        case EMU_IR_SHL:
        case EMU_IR_SHR:
        case EMU_IR_SAR:
        case EMU_IR_ADDI:
        case EMU_IR_ANDI:
        case EMU_IR_ORI:
        case EMU_IR_XORI:
        case EMU_IR_SHLI:
        case EMU_IR_SHRI:
        case EMU_IR_SARI:
        case EMU_IR_ROTLI:
        case EMU_IR_NEG:
        case EMU_IR_NOT:
        case EMU_IR_BSWAP32:
        case EMU_IR_BSWAP16:
        case EMU_IR_HSWAP:
        case EMU_IR_SEXT8:
        case EMU_IR_SEXT16:
        case EMU_IR_ZEXT8:
        case EMU_IR_ZEXT16:
            break;
        default:
            return false;
        }
    }
    return (reads & puts) == 0u;
}

/*
 * Before a branch back to the start of the block, taken where `back` is not
 * 0, if a turn only waits and always takes the same time: the turns after
 * it, at once. The loop is in the address of an access that is none
 * (whole_if): where it starts, how many instructions it has, less one, and
 * half its periods.
 */
static void wait_out(B *b, bool same_time, uint32_t pc, uint32_t from,
                     uint32_t insns, uint32_t period, uint16_t back)
{
    if (same_time && insns <= 4u && period < 128u && (period & 1u) == 0u &&
        waits(b, from)) {
        (void)emu_ir_mem_if(b, EMU_IR_LOAD,
                            (uint8_t)(EMU_IR_MEM_AUX(2u, 0u) | MEM_IDLE),
                            K(b, (period / 2u) << 26 | (insns - 1u) << 24 | pc | 1u),
                            NOT, 0u, back);
    }
}

/* ------------------------------------------------------------------ */
/* A block                                                             */
/* ------------------------------------------------------------------ */

/* An instruction's words, from memory that is only memory. */
static bool fetch(m68k_cpu_t *c, uint32_t pc, uint16_t w[5], I *d, bool *in_ram)
{
    const emu_region_t *r = NULL;
    const uint8_t *const p = m68k_code_plain(c, pc, 2u, false, &r);

    /* not the supervisor's: a block is for either mode */
    if (p == NULL || r == NULL || (r->perm & EMU_PERM_X) == 0u) {
        return false;
    }
    *in_ram = r->kind == (uint8_t)EMU_MEM_RAM;
    w[0] = (uint16_t)emu_bswap(emu_host_ld16(p), 2u);
    m68k_decode(w[0], d);
    if (r->size - (pc - r->base) < 2u * d->words) {
        return false; /* it runs out of the region */
    }
    for (uint32_t i = 1u; i < d->words; i++) {
        w[i] = (uint16_t)emu_bswap(emu_host_ld16(p + 2u * i), 2u);
    }
    return true;
}

/*
 * What follows an instruction that stores, which the 68000 may have fetched
 * by then (m68k_words_held): the store has to find its words marked, in this
 * block or not, to be the interpreter's. False where they cannot be: they are
 * written over all the time, which is what is not marked, or in another page,
 * that is cleared of its marks with this block left as it is.
 */
static bool mark_next(m68k_cpu_t *c, uint32_t next)
{
    uint16_t w[5];
    uint32_t n;
    bool ram = false;
    I d;

    if (next > M68K_ADDR_MASK || !fetch(c, next, w, &d, &ram) || !ram) {
        return true; /* a store changes nothing there */
    }
    /* a word behind a routine's end is as good as any a variable */
    n = (d.words == 1u && m68k_fetches_anew(&d)) ? 1u : 2u;
    if (((next + 2u * n - 1u) & ~M68K_DTLB_PAGE_MASK) !=
            ((next - 1u) & ~M68K_DTLB_PAGE_MASK) ||
        m68k_code_restless(next, n) != 0u) {
        return false;
    }
    m68k_code_mark(c, next, next + 2u * n, next);
    return true;
}

uint32_t m68k_ir_translate(emu_cpu_t *cpu, uint32_t pc, emu_ir_block_t *b)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;
    uint32_t cur = pc;
    uint32_t count = 0u;
    uint32_t last = 0u; /* where the last instruction starts, in time */
    uint32_t due_at = 0u; /* the constant that says so, in the IR       */
    uint32_t body;
    bool in_ram = false;
    uint16_t w[5];
    clk_t k;
    I d;

    emu_ir_reset(b);
    b->start_pc = pc;
    /* A pc with something in its top eight bits would be the same code by
     * another name, that a store to it would not find. */
    if ((pc & (~M68K_ADDR_MASK | 1u)) != 0u || !fetch(c, pc, w, &d, &in_ram)) {
        return 0u;
    }
    if (in_ram) {
        m68k_code_in_ram(c); /* which this block's window has to know */
    }
    m68k_code_window(c, b);

    k.base = emu_ir_get(b, R_LEFT);
    k.since = 0u;
    k.most = 0u;
    k.round = c->bus_round;
    if (c->timed) {
        const uint16_t need = K(b, 0u);

        due_at = b->count - 1u;
        whole_if(b, MEM_DUE, CC(b, EMU_IR_C_LE, k.base, need));
    }

    body = b->count;
    while (count < MAX_BLOCK_INSNS && !b->overflow &&
           b->count + IR_HEADROOM <= EMU_IR_MAX_INSNS &&
           b->next_temp + TEMP_HEADROOM <= EMU_IR_MAX_TEMPS) {
        uint32_t mark;
        uint32_t mark_temp;
        bool native;
        T t;

        if (count != 0u && (emu_jit_entry_known(cur) ||
                            (c->timed && k.most >= M68K_JIT_BLOCK_PERIODS))) {
            (void)emu_ir_emit(b, EMU_IR_EXIT, 0u, NOT, NOT, cur, 0u);
            break;
        }
        if (cur > M68K_ADDR_MASK || !fetch(c, cur, w, &d, &in_ram) ||
            (in_ram && !c->code.in_ram)) {
            break; /* nothing there, or ROM that runs on into RAM */
        }

        memset(&t, 0, sizeof(t));
        t.b = b;
        t.d = &d;
        t.w = w;
        t.at = 1u;
        t.pc = cur;
        t.dyn = NOT;
        t.where = NOT;
        t.go = GO_ON;
        last = k.most;
        mark = b->count;
        mark_temp = b->next_temp;

        t.restless = in_ram ? m68k_code_restless(cur, d.words) : 0u;
        native = (t.restless & 1u) == 0u && lower_native(&t) && !t.fixed &&
                 (!in_ram || !t.stores || m68k_words_held(&d, false) == 0u ||
                  mark_next(c, cur + 2u * d.words));
        if (native) {
            g_stats.native++;
            if (in_ram) {
                for (uint32_t i = 0u; i < d.words; i++) {
                    if (((t.restless >> i) & 1u) == 0u) {
                        m68k_code_mark(c, cur + 2u * i, cur + 2u * i + 2u, cur + 2u * i);
                    }
                }
            }
            for (uint32_t i = 0u; i < t.nset; i++) {
                emu_ir_put(b, t.set[i], t.val[i]);
            }
        } else {
            /* The most any takes past its table is a DIVS's 156. */
            const uint32_t fours = (d.cycles + 156u + 3u) / 4u;

            /* Whatever the attempt emitted, discard: a half-lowered
             * instruction does not fail, it computes something else. */
            b->count = mark;
            b->next_temp = mark_temp;
            t.dyn = NOT;
            t.go = goes_elsewhere(&d) ? GO_STOPPED : GO_ON;
            /* an odd address is where nothing goes on */
            (void)emu_ir_emit(b, EMU_IR_HELPER_TRAP, (uint8_t)fours,
                              K(b, (t.go == GO_STOPPED) ? 1u : next_pc(&t)),
                              NOT, HELPER_STEP, 0u);
            g_stats.helper++;
            g_stats.restless += (t.restless != 0u) ? 1u : 0u;
            g_stats.helper_by_op[d.op]++;
            /* charged by the interpreter */
            k.base = emu_ir_get(b, R_LEFT);
            k.since = 0u;
            k.most += 4u * fours;
        }

        cur += 2u * d.words;
        count++;
        if (t.go == GO_STOPPED) {
            /* never reached: the helper said stop */
            (void)emu_ir_emit(b, EMU_IR_EXIT, 0u, NOT, NOT, cur, 0u);
            break;
        }
        if (t.go == GO_IF) {
            tick(b, &k, &t, t.more_taken, NOT, false);
            (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, NOT, NOT, 0u, 0u);
            if (c->timed && t.to == pc) {
                wait_out(b, k.most == k.since, pc, body, count,
                         k.since + ((d.cycles + t.more_taken + k.round) & ~k.round),
                         t.where);
            }
            (void)emu_ir_emit(b, EMU_IR_EXIT_IF, EMU_IR_C_NE, t.where, K(b, 0u),
                              t.to, 0u);
            tick(b, &k, &t, t.more, t.dyn, true);
        } else {
            if (native) {
                tick(b, &k, &t, t.more, t.dyn, true);
            }
            (void)emu_ir_emit(b, EMU_IR_RETIRE, 0u, NOT, NOT, 0u, 0u);
        }
        if (t.go == GO_CONST) {
            if (c->timed && t.to == pc) {
                wait_out(b, k.most == k.since, pc, body, count, k.since,
                         K(b, 1u));
            }
            (void)emu_ir_emit(b, EMU_IR_EXIT, 0u, NOT, NOT, t.to, 0u);
            break;
        }
        if (t.go == GO_VALUE) {
            (void)emu_ir_emit(b, EMU_IR_EXIT, EMU_IR_EXIT_JUMP, t.where, NOT,
                              0u, 0u);
            break;
        }
        /* after every instruction, for the next one's access */
        (void)emu_ir_emit(b, EMU_IR_SETPC, 0u, NOT, NOT, cur, 0u);
    }

    if (b->overflow || count == 0u) {
        return 0u;
    }
    if (c->timed) {
        b->insn[due_at].imm = last;
    }
    b->guest_insns = count;
    return count;
}

/* ------------------------------------------------------------------ */
/* What the host's jit.c needs from this frontend                      */
/* ------------------------------------------------------------------ */

/* The interpreter as the dispatcher has it: up to a deadline too. */
static const emu_backend_t k_interp = {.name = "interp", .run = interp_run};

/*
 * An interrupt, between blocks: the function the interpreter calls between
 * instructions, and one unit of the budget as there. The deadline has been
 * asked about before: count() and settle() end the run at one.
 */
static bool m68k_jit_take_irq(emu_cpu_t *cpu)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;
    const bool took = m68k_look(c) == M68K_LOOK_TOOK;

    settle(c);
    return took;
}

/* Once a block, or a chain of them, from emu_jit_run. */
EMU_HOT_TEXT static void m68k_jit_count(emu_cpu_t *cpu, uint32_t n)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;

    c->retired += n;
    clock_out(c);
    if (EMU_UNLIKELY((int32_t)c->left <= 0)) {
        settle(c); /* the deadline, or only the horizon */
    }
}

static void m68k_jit_after_interp(emu_cpu_t *cpu)
{
    settle((m68k_cpu_t *)(void *)cpu);
}

static void m68k_jit_bind(emu_cpu_t *cpu, emu_jit_hot_t *out)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;

    settle(c); /* the machine has moved its deadline since */
    out->pc = &c->pc;
    out->state = &c->jit_state;
    out->generation = &c->jit_gen;
    out->blocked = &c->jit_blocked;
    out->context = &c->jit_ctx;
    out->irq_pending =
        (const volatile bool *)(const volatile void *)&c->attn.why.irq;
    out->charged = &c->ir_charged;
}

const emu_ir_frontend_t m68k_ir_frontend = {
    .name = "m68k",
    .translate = m68k_ir_translate,
    .target = &m68k_ir_target,
    .bind = m68k_jit_bind,
    .interp = &k_interp,
    .take_irq = m68k_jit_take_irq,
    /* An exception costs a unit here, and the interpreter's charge says
     * so; a block that found the deadline there did nothing. */
    .fault_not_charged = true,
    .count = m68k_jit_count,
    .after_interp = m68k_jit_after_interp,
    .insn_bytes = 10u,
    .code_bytes = EMU_HOST_JIT_CODE_BYTES,
    /* D0-D7, A0-A7, pc, the flags, X and the clock */
    .diff_state_bytes = (uint32_t)offsetof(m68k_cpu_t, bus),
};

#endif /* EMU_HAVE_JIT */
