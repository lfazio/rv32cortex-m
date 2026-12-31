/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_cpu.c - the MC68000's state outside an instruction: the status
 * register and its two stacks, exceptions (UM section 6), interrupts and
 * the bus.
 */

#include "m68k/m68k_cpu.h"

#include "m68k/m68k_decode.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

void m68k_cpu_init(m68k_cpu_t *c, struct emu_bus *bus)
{
    memset(c, 0, sizeof(*c));
    c->bus = bus;
    emu_bus_set_big_endian(bus, true);
}

void m68k_cpu_reset(m68k_cpu_t *c, uint32_t pc)
{
    /* The registers are not the reset's to clear, and a guest that reads
     * one first is a guest with a bug; zeroed so that it is the same bug
     * every run. */
    memset(c->r, 0, sizeof(c->r));
    c->other_sp = 0u;
    c->ccr = 0u;
    c->x = 0u;
    c->sr_sys = M68K_SR_S | M68K_SR_I;
    c->pc = pc & ~1u;
    c->retired = 0u;
    c->cycles = 0u;
    c->state = EMU_STATE_RUNNING;
    c->in_group0 = false;
    c->exc_group = 0u;
    c->halt_why = NULL;
    c->nmi = 0u;
    for (uint32_t i = 0u; i < 8u; i++) {
        c->line[i] = 0u;
    }
    c->attn.any = 0u;
#if EMU_HAVE_JIT
    c->done.at = UINT64_MAX;
    c->done.n = 0u;
    c->done.given = 0u;
#endif
#if M68K_020
    if (c->ext.model != (uint8_t)M68K_MODEL_68000) {
        m68020_reset(c);
    }
#endif
}

static void halt(m68k_cpu_t *c, const char *why)
{
    c->state = EMU_STATE_HALTED;
    c->attn.why.state = 1u;
    c->halt_why = why;
    c->halt_pc = c->pc;
}

bool m68k_cpu_reset_vectors(m68k_cpu_t *c)
{
    uint32_t sp;
    uint32_t pc;

    if (!m68k_bus_read(c, 4u * M68K_VEC_RESET_SSP, 4u, &sp) ||
        !m68k_bus_read(c, 4u * M68K_VEC_RESET_PC, 4u, &pc)) {
        halt(c, "a bus error reading the reset vector");
        return false;
    }
    c->r[M68K_SP] = sp;
    if ((pc & 1u) != 0u) {
        halt(c, "an odd reset vector");
        return false;
    }
    c->pc = pc;
    m68k_spend(c, 40u); /* table 8-14 */
    return true;
}

/* ------------------------------------------------------------------ */
/* The status register                                                 */
/* ------------------------------------------------------------------ */

static bool any_line(const m68k_cpu_t *c)
{
    bool on = c->nmi != 0u;

    for (uint32_t i = 1u; i < 8u; i++) {
        on = on || c->line[i] != 0u;
    }
    return on;
}

void m68k_set_sys(m68k_cpu_t *c, uint32_t v)
{
    const uint32_t was = c->sr_sys;

#if M68K_020
    if (c->ext.model != (uint8_t)M68K_MODEL_68000) {
        v &= M68020_SR_SYS;
        m68020_sp_follow(c, was, v);
    } else
#endif
    {
        v &= M68K_SR_SYS;
        if (((was ^ v) & M68K_SR_S) != 0u) {
            const uint32_t sp = c->r[M68K_SP];

            c->r[M68K_SP] = c->other_sp;
            c->other_sp = sp;
        }
    }
    c->sr_sys = v;
#if M68K_020
    c->attn.why.trace = (uint8_t)((v & (M68020_SR_T1 | M68020_SR_T0)) != 0u);
#else
    c->attn.why.trace = (uint8_t)((v & M68K_SR_T) != 0u);
#endif
    if (((was ^ v) & M68K_SR_I) != 0u) {
        if (any_line(c)) {
            c->attn.why.irq = 1u;
        }
        if ((v & M68K_SR_I) >> M68K_SR_I_SHIFT < c->held_level &&
            c->held_until < c->deadline) {
            c->deadline = c->held_until;
        }
    }
}

void m68k_set_sr(m68k_cpu_t *c, uint32_t v)
{
    m68k_set_ccr(c, v);
    m68k_set_sys(c, v);
}

uint32_t m68k_get_usp(const m68k_cpu_t *c)
{
    return ((c->sr_sys & M68K_SR_S) != 0u) ? c->other_sp : c->r[M68K_SP];
}

void m68k_set_usp(m68k_cpu_t *c, uint32_t v)
{
    if ((c->sr_sys & M68K_SR_S) != 0u) {
        c->other_sp = v;
    } else {
        c->r[M68K_SP] = v;
    }
}

/* ------------------------------------------------------------------ */
/* The bus                                                             */
/* ------------------------------------------------------------------ */

#if EMU_HAVE_JIT
/* An access a block made before it gave the instruction up. One before it
 * may not have come here again: the half of a long word that is in RAM,
 * which the bus's cache has by now. */
static bool done_before(m68k_cpu_t *c, uint32_t a, uint32_t size, bool write,
                        uint32_t *val, bool *ok)
{
    m68k_done_t *const g = &c->done;

    for (uint32_t i = g->given; i < g->n; i++) {
        if (g->was[i].addr == a && g->was[i].size == size && g->was[i].write == write) {
            *val = g->was[i].val;
            *ok = g->was[i].ok;
            g->given = (uint8_t)(i + 1u);
            return true;
        }
    }
    return false;
}

static void note(m68k_cpu_t *c, uint32_t a, uint32_t size, bool write, uint32_t val,
                 bool ok)
{
    m68k_done_t *const g = &c->done;

    if (g->noting) {
        g->was[g->n].addr = a;
        g->was[g->n].val = val;
        g->was[g->n].size = (uint8_t)size;
        g->was[g->n].write = write;
        g->was[g->n].ok = ok;
        g->given = ++g->n;
    }
}
#endif

/* What the bus's cache did not have: another memory, or a device. */
static EMU_NOINLINE bool read_part(m68k_cpu_t *c, uint32_t a, uint32_t size,
                                   uint32_t *out)
{
    bool ok;

#if EMU_HAVE_JIT
    if (EMU_UNLIKELY(c->done.given != c->done.n) &&
        done_before(c, a, size, false, out, &ok)) {
        return ok;
    }
#endif
    ok = emu_bus_read_slow(c->bus, a, size, out) == EMU_FAULT_NONE;
#if EMU_HAVE_JIT
    note(c, a, size, false, ok ? *out : 0u, ok);
#endif
    return ok;
}

static EMU_NOINLINE bool write_part(m68k_cpu_t *c, uint32_t a, uint32_t size,
                                    uint32_t val)
{
    bool ok;

#if EMU_HAVE_JIT
    if (EMU_UNLIKELY(c->done.given != c->done.n) &&
        done_before(c, a, size, true, &val, &ok)) {
        return ok;
    }
#endif
    ok = emu_bus_write_slow(c->bus, a, size, val) == EMU_FAULT_NONE;
#if EMU_HAVE_JIT
    note(c, a, size, true, val, ok);
#endif
    return ok;
}

static EMU_ALWAYS_INLINE bool read_to(m68k_cpu_t *c, uint32_t addr, uint32_t size,
                                      uint32_t *out)
{
    addr &= M68K_ADDR_MASK;
    return emu_bus_read_be_hit(c->bus, addr, size, out) ||
           read_part(c, addr, size, out);
}

static EMU_ALWAYS_INLINE bool write_to(m68k_cpu_t *c, uint32_t addr, uint32_t size,
                                       uint32_t val)
{
    addr &= M68K_ADDR_MASK;
    return emu_bus_write_be_hit(c->bus, addr, size, val) ||
           write_part(c, addr, size, val);
}

/* A long word's two halves; `first` is which, 0 or 2 bytes in. */
static EMU_NOINLINE bool read_words(m68k_cpu_t *c, uint32_t addr, uint32_t *out,
                                    uint32_t first)
{
    uint32_t v = 0u;

    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t at = first ^ (2u * i);
        uint32_t w;

        if (!read_to(c, addr + at, 2u, &w)) {
            c->refused_at = (uint8_t)at;
            return false;
        }
        v |= w << (16u - 8u * at);
    }
    *out = v;
    return true;
}

static EMU_NOINLINE bool write_words(m68k_cpu_t *c, uint32_t addr, uint32_t val,
                                     uint32_t first)
{
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t at = first ^ (2u * i);

        if (!write_to(c, addr + at, 2u, (val >> (16u - 8u * at)) & 0xFFFFu)) {
            c->refused_at = (uint8_t)at;
            return false;
        }
    }
    return true;
}

bool m68k_bus_read(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint32_t *out)
{
    if (size == 4u) {
        return emu_bus_read_be_hit(c->bus, addr & M68K_ADDR_MASK, 4u, out) ||
               read_words(c, addr, out, 0u);
    }
    return read_to(c, addr, size, out);
}

bool m68k_bus_write(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint32_t val)
{
    if (size == 4u) {
        return emu_bus_write_be_hit(c->bus, addr & M68K_ADDR_MASK, 4u, val) ||
               write_words(c, addr, val, 0u);
    }
    return write_to(c, addr, size, val);
}

bool m68k_bus_read_down(m68k_cpu_t *c, uint32_t addr, uint32_t *out)
{
    return emu_bus_read_be_hit(c->bus, addr & M68K_ADDR_MASK, 4u, out) ||
           read_words(c, addr, out, 2u);
}

bool m68k_bus_write_down(m68k_cpu_t *c, uint32_t addr, uint32_t val)
{
    return emu_bus_write_be_hit(c->bus, addr & M68K_ADDR_MASK, 4u, val) ||
           write_words(c, addr, val, 2u);
}

/* ------------------------------------------------------------------ */
/* Exceptions                                                          */
/* ------------------------------------------------------------------ */

/*
 * An access of exception processing itself: supervisor data, and what
 * goes wrong is a group 0 exception of its own, which is not in the
 * middle of an instruction unless the exception it interrupts is group
 * 2's (UM 6.3.9.1). False when that happened.
 */
static bool exc_access(m68k_cpu_t *c, bool write, uint32_t addr, uint32_t size,
                       uint32_t *v, uint32_t ret_pc)
{
    const bool odd = size != 1u && (addr & 1u) != 0u;

    if (!odd && (write ? m68k_bus_write(c, addr, size, *v)
                       : m68k_bus_read(c, addr, size, v))) {
#if EMU_HAVE_JIT
        if (write && c->code.on) {
            m68k_code_wrote(c, addr, size);
        }
#endif
        return true;
    }
    m68k_group0(c, odd ? M68K_VEC_ADDRESS_ERROR : M68K_VEC_BUS_ERROR, addr,
                (write ? 0u : M68K_G0_READ) |
                    ((c->exc_group == 2u) ? 0u : M68K_G0_NOT_INSN) | M68K_FC_SUPER |
                    M68K_FC_DATA,
                0u, ret_pc);
    return false;
}

/*
 * A frame, a word at a time and in the 68000's order, which only a stack in
 * a device could tell: the pc's low half, SR, the pc's high half. The pointer
 * moves when all of it is there.
 */
static bool stack_word(m68k_cpu_t *c, uint32_t at, uint32_t v, uint32_t ret_pc)
{
    v &= 0xFFFFu;
    return exc_access(c, true, c->r[M68K_SP] - at, 2u, &v, ret_pc);
}

static bool stack_frame(m68k_cpu_t *c, uint32_t ret_pc, uint32_t sr)
{
    return stack_word(c, 2u, ret_pc, ret_pc) && stack_word(c, 6u, sr, ret_pc) &&
           stack_word(c, 4u, ret_pc >> 16, ret_pc);
}

/* The vector, and the jump through it. */
static void vector_to(m68k_cpu_t *c, uint32_t vector)
{
    const uint32_t at = 4u * vector;
    uint32_t pc;

    c->attn.why.held = 0u;
    if (!exc_access(c, false, at, 4u, &pc, at)) {
        return;
    }
    if ((pc & 1u) != 0u) {
        /* the handler's first fetch, at an odd address */
        m68k_group0(c, M68K_VEC_ADDRESS_ERROR, pc,
                    M68K_G0_READ | ((c->exc_group == 2u) ? 0u : M68K_G0_NOT_INSN) |
                        M68K_FC_SUPER | M68K_FC_PROGRAM,
                    0u, at);
        return;
    }
    c->pc = pc;
}

/* Table 8-14. A divide's and CHK's have their operand's time to add, which
 * the instruction does; the interrupt's and group 0's are where they are
 * taken. CHK's is 40 there, which is what the lower bound takes; it adds
 * the two. */
static uint32_t exception_cycles(uint32_t vector)
{
    return (vector == M68K_VEC_ZERO_DIVIDE || vector == M68K_VEC_CHK) ? 38u : 34u;
}

void m68k_exception(m68k_cpu_t *c, uint32_t vector, uint32_t ret_pc)
{
    const uint32_t sr = m68k_get_sr(c);

    m68k_spend(c, exception_cycles(vector));

    c->exc_group = (vector >= M68K_VEC_ZERO_DIVIDE && vector <= M68K_VEC_TRAPV) ||
                           (vector >= M68K_VEC_TRAP && vector < M68K_VEC_TRAP + 16u)
                       ? 2u
                       : 1u;
    m68k_set_sys(c, (c->sr_sys | M68K_SR_S) & ~M68K_SR_T);
    if (stack_frame(c, ret_pc, sr)) {
        c->r[M68K_SP] -= 6u;
        vector_to(c, vector);
    }
}

void m68k_group0(m68k_cpu_t *c, uint32_t vector, uint32_t addr, uint32_t access,
                 uint32_t raw, uint32_t ret_pc)
{
    const uint32_t sr = m68k_get_sr(c);

    if (c->in_group0) {
        halt(c, "a bus or address error while taking one");
        return;
    }
    m68k_spend(c, 50u);
    c->in_group0 = true;
    m68k_set_sys(c, (c->sr_sys | M68K_SR_S) & ~M68K_SR_T);
    c->exc_group = 0u;
    /* the word that says what was refused is made in the register that has
     * the instruction, over its low five bits */
    if (stack_frame(c, ret_pc, sr) && stack_word(c, 8u, raw, ret_pc) &&
        stack_word(c, 10u, addr, ret_pc) &&
        stack_word(c, 14u, (raw & ~0x1Fu) | access, ret_pc) &&
        stack_word(c, 12u, addr >> 16, ret_pc)) {
        c->r[M68K_SP] -= 14u;
        vector_to(c, vector);
    }
    c->in_group0 = false;
}

/* ------------------------------------------------------------------ */
/* Interrupts                                                          */
/* ------------------------------------------------------------------ */

void m68k_set_line(m68k_cpu_t *c, uint32_t level, bool on)
{
    level &= 7u;
    if (c->line[level] == (uint8_t)on) {
        return;
    }
    if (level == 7u && on) {
        c->nmi = 1u; /* the edge */
    }
    c->line[level] = (uint8_t)on;
    c->attn.why.irq = 1u;
}

void m68k_set_nmi(m68k_cpu_t *c)
{
    c->nmi = 1u;
    c->attn.why.irq = 1u;
}

/* The level to take now, or 0. */
static uint32_t pending(const m68k_cpu_t *c)
{
    const uint32_t mask = (c->sr_sys & M68K_SR_I) >> M68K_SR_I_SHIFT;

    if (c->nmi != 0u) {
        return 7u;
    }
    for (uint32_t i = 7u; i > mask; i--) {
        if (c->line[i] != 0u) {
            return i;
        }
    }
    return 0u;
}

static void take(m68k_cpu_t *c, uint32_t level)
{
    const uint32_t pc = c->pc;
    const uint32_t sr = m68k_get_sr(c);
    const uint32_t vector = (c->iack != NULL)
                                ? (c->iack(c->iack_ctx, level) & 0xFFu)
                                : (uint32_t)M68K_VEC_AUTO + level;

    if (level == 7u) {
        c->nmi = 0u;
    }
#if M68K_020
    if (c->ext.model != (uint8_t)M68K_MODEL_68000) {
        m68020_interrupt(c, level, vector);
        return;
    }
#endif
    m68k_spend(c, 44u);
    c->exc_group = 1u;
    /* The mask goes up before anything is stacked and the frame holds the
     * old one, so this is m68k_exception with one more thing in it. */
    m68k_set_sys(c, M68K_SR_S | (level << M68K_SR_I_SHIFT));
    if (stack_frame(c, pc, sr)) {
        c->r[M68K_SP] -= 6u;
        vector_to(c, vector);
    }
}

/* Words are held from here on: none of them yet. */
static void begin_hold(m68k_cpu_t *c)
{
    if (c->attn.why.held == 0u) {
        c->held[0].at = 1u;
        c->held[1].at = 1u;
        c->run_at = 1u;
        c->attn.why.held = 1u;
    }
}

/* The word at `at`, which is about to be written over, is what the processor
 * runs there: unless it holds one of there already, this being the second
 * write to it. */
void m68k_hold(m68k_cpu_t *c, uint32_t at)
{
    uint16_t w;

    begin_hold(c);
    if (c->held[(at >> 1) & 1u].at != at &&
        emu_bus_fetch16_be(c->bus, at, &w) == EMU_FAULT_NONE) {
        c->held[(at >> 1) & 1u].at = at;
        c->held[(at >> 1) & 1u].w = w;
    }
}

/*
 * What a blitter or a disk writes over. The last thing that an instruction
 * does is, as a rule, to fetch a word, the second of the two that the
 * processor then has; the first is the fetch before, or older. So of the two
 * after an instruction that has ended, one was read in the 4 periods before
 * that and one in the 4 before those, at the latest, and who writes later has
 * written behind it. Inside an instruction it is the word after it alone, read
 * as its own last word was taken; the one behind that is not asked about.
 */
void m68k_dma_near(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint64_t when)
{
    const uint32_t pc = c->pc & M68K_ADDR_MASK;
    uint32_t i = 0u;
    uint32_t end = 2u;
    uint64_t fetched = c->rested; /* a word `i`, plus 8 */

    if (m68k_is_later(c)) {
        return;
    }
    if (c->rested == 0u) {
        m68k_insn_t d;
        uint16_t w;

        /* Its own first word may have been the last one written: a blitter
         * that was started over the instruction that starts it. */
        if (c->attn.why.held != 0u && c->run_at == pc) {
            w = c->run_w;
        } else if (emu_bus_fetch16_be(c->bus, pc, &w) != EMU_FAULT_NONE) {
            return;
        }
        if (addr < pc + 2u && addr + size > pc) {
            begin_hold(c);
            c->run_at = pc;
            c->run_w = w;
        }
        m68k_decode(w, &d);
        i = d.words;
        end = i + 1u;
        fetched = c->cycles;
    }
    for (; i < end; i++) {
        const uint32_t at = (pc + 2u * i) & M68K_ADDR_MASK;

        if (addr < at + 2u && addr + size > at && when + 8u >= fetched + 4u * i) {
            m68k_hold(c, at);
        }
    }
}

void m68k_keep_next(m68k_cpu_t *c, uint32_t at, uint16_t w)
{
    const uint32_t i = (at >> 1) & 1u;

    c->run_at = 1u;
    c->held[i].at = at;
    c->held[i].w = w;
    c->held[i ^ 1u].at = 1u;
    c->attn.why.held = 1u;
}

m68k_look_t m68k_look(m68k_cpu_t *c)
{
    if (c->state == EMU_STATE_HALTED || c->state == EMU_STATE_HELD) {
        return M68K_LOOK_STOP;
    }
    if (c->attn.why.irq != 0u) {
        uint32_t level;

        /* Cleared before it is acted on: a line raised by a host's handler
         * in between is then looked at again, not lost. */
        c->attn.why.irq = 0u;
        level = pending(c);
        if (level != 0u) {
            c->state = EMU_STATE_RUNNING;
            c->attn.why.state = 0u;
            take(c, level);
            return M68K_LOOK_TOOK;
        }
    }
    if (c->state != EMU_STATE_RUNNING) {
        return M68K_LOOK_STOP;
    }
    return (c->attn.why.trace != 0u) ? M68K_LOOK_TRACE : M68K_LOOK_RUN;
}
