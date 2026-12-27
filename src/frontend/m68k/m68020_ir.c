/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68020_ir.c - what m68k_ir.c does not know of a 68020, a 68030 and a 68040:
 * where their memory is, and the instructions that a 68000 has not or does
 * otherwise. The blocks are that file's, and so are the rules a lowering
 * keeps: every access before any register or flag, and here one store at the
 * most, after every load.
 *
 * An address is a logical one while the memory management unit is on. A block
 * is keyed by it and by the mode, stays in one page, and has gone when what
 * says where the page is has changed (m68020_remapped); an access asks the
 * unit when it is the first to its page (m68k_code_reach). **What is not
 * plain memory is the interpreter's before anything was asked**: it does the
 * whole instruction, with the function code, the widths and the frame of a
 * refused access, and no block has to know of any of them.
 */

#include "m68k_ir_build.h"

#if EMU_HAVE_JIT && M68K_020

#include "m68k/m68k_fpcir.h"

#include "m68040_fpu.h"

static bool is_040(const m68k_cpu_t *c)
{
    return c->ext.model == (uint8_t)M68K_MODEL_68040;
}

/* ------------------------------------------------------------------ */
/* Where things are                                                    */
/* ------------------------------------------------------------------ */

static bool translate(m68k_cpu_t *c, uint32_t addr, uint32_t space, bool write, uint32_t *phys)
{
    const uint32_t fc = m68k_fc(c, space);
    const bool ok = is_040(c) ? m68040_translate(c, addr, fc, write, phys)
                              : m68030_translate(c, addr, fc, write, false, phys);

    *phys &= c->ext.addr_mask;
    return ok;
}

/* The bytes from an address to the end of its page. */
static uint32_t left_in_page(const m68k_cpu_t *c, uint32_t addr)
{
    return c->ext.mapped ? c->ext.mmu.offset + 1u - (addr & c->ext.mmu.offset) : UINT32_MAX;
}

/* A register that lets the reads through and not the writes, or the other way
 * about: an address is then two places. */
static bool one_way(uint32_t tt)
{
    return (tt & 0x8000u) != 0u && (tt & 0x0100u) == 0u;
}

uint8_t *m68020_ir_plain(m68k_cpu_t *c, uint32_t addr, uint32_t size, bool store,
                         uint32_t *phys, const emu_region_t **r)
{
    uint8_t *p;

    if (left_in_page(c, addr) < size || !translate(c, addr, M68K_FC_DATA, store, phys)) {
        return NULL;
    }
    p = m68k_code_plain(c, *phys, size, store, r);
    if (c->ext.mapped && !is_040(c) &&
        (one_way(c->ext.mmu.tt0) || one_way(c->ext.mmu.tt1))) {
        *r = NULL; /* and not to be kept as one */
    }
    return p;
}

bool m68020_ir_fetch(m68k_cpu_t *c, uint32_t pc, uint16_t w[WORDS_MOST], I *d, uint32_t *words,
                     uint32_t *phys, bool *in_ram)
{
    const emu_region_t *r = NULL;
    const uint8_t *p;
    uint32_t bytes = left_in_page(c, pc);
    uint32_t n;

    if (!translate(c, pc, M68K_FC_PROGRAM, false, phys)) {
        return false;
    }
    p = m68k_code_plain(c, *phys, 2u, false, &r);
    if (p == NULL || r == NULL || (r->perm & EMU_PERM_X) == 0u) {
        return false;
    }
    *in_ram = r->kind == (uint8_t)EMU_MEM_RAM;
    if (r->size - (*phys - r->base) < bytes) {
        bytes = r->size - (*phys - r->base);
    }
    n = (bytes / 2u < WORDS_MOST) ? bytes / 2u : WORDS_MOST;
    for (uint32_t i = 0u; i < WORDS_MOST; i++) {
        w[i] = (i < n) ? (uint16_t)emu_bswap(emu_host_ld16(p + 2u * i), 2u) : 0u;
    }
    m68020_decode(w[0], (m68k_model_t)c->ext.model, d);
    *words = m68020_length(d, w);
    return *words <= n; /* or it is in two pages, or ends in nothing */
}

/* A 68030 tells the program's space from data's if its tables do, or a
 * register that lets one of them through; a 68040's operand relative to the
 * pc is data (3.1). */
bool m68020_ir_apart(const m68k_cpu_t *c)
{
    const m68030_mmu_t *const m = &c->ext.mmu;
    const uint32_t tt[2] = {m->tt0, m->tt1};

    if (!c->ext.mapped || is_040(c)) {
        return false;
    }
    for (uint32_t i = 0u; i < 2u; i++) {
        if ((tt[i] & 0x8000u) != 0u && (tt[i] & 3u) != 3u) {
            return true;
        }
    }
    return (m->tc & M68030_TC_FCL) != 0u;
}

/* ------------------------------------------------------------------ */
/* Moves                                                               */
/* ------------------------------------------------------------------ */

/* All of its memory asked for at once, and not a word more than it takes. */
static bool movem(T *t, bool to_mem)
{
    B *const b = t->b;
    const uint32_t size = t->d->size;
    const uint32_t ea = to_mem ? t->d->dst : t->d->src;
    const uint32_t list = ext16(t);
    const uint32_t an = M68K_A0 + M68K_EA_REG(ea);
    const uint32_t n = (uint32_t)__builtin_popcount(list);
    const uint32_t bytes = size * n;
    const bool down = to_mem && M68K_EA_MODE(ea) == 4u;
    const uint8_t aux = EMU_IR_MEM_AUX(size, 0u);
    uint16_t was;
    uint16_t at;
    uint16_t s;
    uint32_t off = 0u;

    if (n == 0u) {
        return false;
    }
    t->spent = (t->model == (uint8_t)M68K_MODEL_68040) ? n : 2u * n;
    was = R(t, an);
    if (down) { /* whose list is the other way round: A7 is bit 0 */
        at = ADDK(b, was, 0u - bytes);
    } else {
        const M m = ea_mem(t, ea, size);

        t->fixed = t->fixed || (m.program && t->apart);
        at = m_addr(b, &m);
    }
    s = emu_ir_emit(b, EMU_IR_SPAN, 0u, at, NOT, EMU_IR_SPAN_IMM(bytes, 2u, to_mem), 0u);
    for (uint32_t i = 0u; i < M68K_NREGS; i++) {
        if (((list >> (down ? 15u - i : i)) & 1u) == 0u) {
            continue;
        }
        if (to_mem) {
            /* its own register less one operand, on the way down (PRM) */
            V v = v_any(size, (down && i == an) ? ADDK(b, was, 0u - size) : R(t, i));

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
    return true;
}

static void link(T *t)
{
    B *const b = t->b;
    const uint32_t by =
        (t->d->size == 4u) ? ext32(t) : (uint32_t)emu_sext(ext16(t), 16u);
    const uint16_t sp = ADDK(b, R(t, M68K_SP), 0u - 4u);

    /* A7 is stored less four, when it is the register */
    push32(t, (t->d->src == M68K_SP) ? sp : R(t, t->d->src));
    W(t, t->d->src, sp);
    W(t, M68K_SP, ADDK(b, sp, by));
}

/* ------------------------------------------------------------------ */
/* Multiplies and divides                                              */
/* ------------------------------------------------------------------ */

static uint16_t is_zero(B *b, uint16_t x)
{
    return CC(b, EMU_IR_C_EQ, x, K(b, 0u));
}

static bool multiply(T *t)
{
    B *const b = t->b;
    const uint32_t e = ext16(t);
    const uint32_t dl = (e >> 12) & 7u;
    const bool sgn = (e & 0x0800u) != 0u;
    const bool wide = (e & 0x0400u) != 0u;
    const emu_ir_op_t high = sgn ? EMU_IR_MULHS : EMU_IR_MULHU;
    uint16_t x;
    uint16_t y;
    uint16_t lo;
    uint16_t hi;
    V s;

    if (!emu_ir_can_lower(EMU_IR_MUL, 0u) || !emu_ir_can_lower(high, 0u)) {
        return false;
    }
    s = src(t, t->d->src, 4u);
    x = any_of(b, &s);
    y = R(t, dl);
    lo = OP(b, EMU_IR_MUL, y, x);
    hi = OP(b, high, y, x);
    if (wide) {
        W(t, e & 7u, hi);
        flags_word(b, hi, is_zero(b, OP(b, EMU_IR_OR, hi, lo)), K(b, 0u), K(b, 0u));
    } else {
        flags_word(b, lo, is_zero(b, lo),
                   CC(b, EMU_IR_C_NE, hi, sgn ? SAR(b, lo, 31u) : K(b, 0u)), K(b, 0u));
    }
    W(t, dl, lo); /* over the high half, where they are one */
    return true;
}

/* n / by, where the interpreter has said nothing against it. */
static uint16_t quotient(T *t, uint16_t n, uint16_t by, bool sgn, uint16_t *rem)
{
    B *const b = t->b;
    uint16_t q;

    whole_if(b, MEM_WHOLE, is_zero(b, by));
    if (sgn) {
        /* the one quotient that a long word has no room for */
        whole_if(b, MEM_WHOLE,
                 OP(b, EMU_IR_AND, CC(b, EMU_IR_C_EQ, by, K(b, 0xFFFFFFFFu)),
                    CC(b, EMU_IR_C_EQ, n, K(b, 0x80000000u))));
    }
    q = OP(b, sgn ? EMU_IR_DIVS : EMU_IR_DIVU, n, by);
    *rem = OP(b, EMU_IR_SUB, n, OP(b, EMU_IR_MUL, q, by));
    return q;
}

static bool can_divide(bool sgn)
{
    return emu_ir_can_lower(sgn ? EMU_IR_DIVS : EMU_IR_DIVU, 0u) &&
           emu_ir_can_lower(EMU_IR_MUL, 0u);
}

/* One long word by another. Two of them by one are the interpreter's. */
static bool divide_long(T *t)
{
    B *const b = t->b;
    const uint32_t e = ext16(t);
    const uint32_t dq = (e >> 12) & 7u;
    const bool sgn = (e & 0x0800u) != 0u;
    uint16_t rem;
    V s;
    V q;

    if ((e & 0x0400u) != 0u || !can_divide(sgn)) {
        return false;
    }
    s = src(t, t->d->src, 4u);
    q = v_any(4u, quotient(t, R(t, dq), any_of(b, &s), sgn, &rem));
    W(t, e & 7u, rem);
    W(t, dq, q.any); /* the quotient alone, where they are one */
    flags_nz(b, &q);
    return true;
}

static bool divide_word(T *t, bool sgn)
{
    B *const b = t->b;
    uint16_t rem;
    uint16_t r;
    V s;
    V q;

    if (!can_divide(sgn)) {
        return false;
    }
    s = src(t, t->d->src, 2u);
    q = v_any(2u, quotient(t, R(t, t->d->dst), sgn ? sext_of(b, &s) : low_of(b, &s), sgn, &rem));
    whole_if(b, MEM_WHOLE, CC(b, EMU_IR_C_NE, q.any, sgn ? sext_of(b, &q) : low_of(b, &q)));
    r = OP(b, EMU_IR_OR, SHL(b, rem, 16u), low_of(b, &q));
    W(t, t->d->dst, r);
    flags_nz(b, &q);
    return true;
}

/* ------------------------------------------------------------------ */
/* Bit fields                                                          */
/* ------------------------------------------------------------------ */

/* A field's place: 32 less its width, and its width if it is known. */
typedef struct {
    bool known;
    uint32_t width;
    uint16_t down; /* 32 - width: 0 to 31 */
} width_t;

static width_t width_of(T *t, uint32_t e)
{
    B *const b = t->b;
    width_t w = {.known = (e & 0x20u) == 0u, .width = ((e - 1u) & 31u) + 1u};

    w.down = w.known ? K(b, 32u - w.width)
                     : ANDK(b, U(b, EMU_IR_NEG, R(t, e & 7u)), 31u); /* 0 is 32 bits */
    return w;
}

static uint16_t shift_by(B *b, emu_ir_op_t op, uint16_t x, const width_t *w)
{
    if (w->known && w->width == 32u) {
        return x;
    }
    return OP(b, op, x, w->down);
}

/* x rotated left by `n`, 0 to 31. */
static uint16_t rotate(B *b, uint16_t x, uint16_t n)
{
    if (emu_ir_can_lower(EMU_IR_ROTL, 0u)) {
        return OP(b, EMU_IR_ROTL, x, n);
    }
    return OP(b, EMU_IR_OR, OP(b, EMU_IR_SHL, x, n),
              OP(b, EMU_IR_SHR, x, ANDK(b, U(b, EMU_IR_NEG, n), 31u)));
}

/*
 * What the field is replaced by, at the top of 32 bits with zeros below, or
 * NOT if it stays; `flags` is what N and Z are of, and `field` the field at
 * the top, with whatever is after it below.
 */
static uint16_t field_now(T *t, uint32_t dn, const width_t *w, uint16_t field, uint16_t mask,
                          uint16_t *flags)
{
    B *const b = t->b;

    *flags = OP(b, EMU_IR_AND, field, mask);
    switch ((m68k_op_t)t->d->op) {
    case M68K_OP_BFCHG:
        return OP(b, EMU_IR_XOR, *flags, mask);
    case M68K_OP_BFCLR:
        return K(b, 0u);
    case M68K_OP_BFSET:
        return mask;
    case M68K_OP_BFINS:
        *flags = shift_by(b, EMU_IR_SHL, R(t, dn), w);
        return *flags;
    default:
        return NOT;
    }
}

/* What an instruction that looks puts in its register. */
static void field_result(T *t, uint32_t dn, const width_t *w, uint16_t field, uint16_t offset)
{
    B *const b = t->b;

    switch ((m68k_op_t)t->d->op) {
    case M68K_OP_BFEXTU:
        W(t, dn, shift_by(b, EMU_IR_SHR, field, w));
        break;
    case M68K_OP_BFEXTS:
        W(t, dn, shift_by(b, EMU_IR_SAR, field, w));
        break;
    case M68K_OP_BFFFO:
        /* of a field of zeros 32 less what is above it, its width */
        W(t, dn,
          OP(b, EMU_IR_ADD, offset,
             OP(b, EMU_IR_SUB, U(b, EMU_IR_CLZ, shift_by(b, EMU_IR_SHR, field, w)), w->down)));
        break;
    default:
        break;
    }
}

static bool bit_field(T *t)
{
    B *const b = t->b;
    const uint32_t ea = t->d->dst;
    const uint32_t e = ext16(t);
    const uint32_t dn = (e >> 12) & 7u;
    const bool fixed = (e & 0x0800u) == 0u;
    const uint32_t at = (e >> 6) & 31u;
    const width_t w = width_of(t, e);
    const uint16_t offset = fixed ? K(b, at) : R(t, at & 7u);
    const uint16_t mask = shift_by(b, EMU_IR_SHL, K(b, 0xFFFFFFFFu), &w);
    uint16_t field;
    uint16_t now;
    uint16_t flags;
    V v;

    if (t->d->op == (uint8_t)M68K_OP_BFFFO && !emu_ir_can_lower(EMU_IR_CLZ, 0u)) {
        return false;
    }
    if (M68K_EA_MODE(ea) == 0u) { /* a register is a ring */
        const uint16_t o = fixed ? offset : ANDK(b, offset, 31u);
        const uint16_t back = ANDK(b, U(b, EMU_IR_NEG, o), 31u);
        const uint16_t was = R(t, ea);

        field = rotate(b, was, o);
        now = field_now(t, dn, &w, field, mask, &flags);
        if (now != NOT) {
            const uint16_t kept = OP(b, EMU_IR_AND, field, U(b, EMU_IR_NOT, mask));

            W(t, ea, rotate(b, OP(b, EMU_IR_OR, kept, now), back));
        }
    } else {
        M m = ea_mem(t, ea, 4u);
        const uint32_t bits = at & 7u; /* where `fixed` */
        uint16_t bit = NOT;
        uint32_t size;

        if (fixed) {
            m.k += at >> 3;
        } else {
            bit = ANDK(b, offset, 7u);
            m.base = plus(b, m.base, SAR(b, offset, 3u));
            m.known = false;
        }
        /* as few bytes as it can be known to be in; what is not in four is in
         * five, and the interpreter's */
        if (w.known && fixed) {
            size = bits + w.width;
            if (size > 32u) {
                return false;
            }
        } else if (w.known) {
            size = (w.width == 1u) ? 1u : 7u + w.width;
            if (size > 32u) {
                whole_if(b, MEM_WHOLE, CC(b, EMU_IR_C_GTU, bit, K(b, 32u - w.width)));
            }
        } else {
            size = 32u;
            /* bit + width > 32, that is bit > 32 - width */
            whole_if(b, MEM_WHOLE,
                     CC(b, EMU_IR_C_GTU, fixed ? K(b, bits) : bit, w.down));
        }
        size = (size <= 8u) ? 1u : (size <= 16u) ? 2u : 4u;
        v = v_raw(size, load_at(t, &m, size, 0u));
        field = fixed ? SHL(b, top_of(b, &v), bits) : OP(b, EMU_IR_SHL, top_of(b, &v), bit);
        now = field_now(t, dn, &w, field, mask, &flags);
        if (now != NOT) {
            const uint16_t over = fixed ? SHR(b, mask, bits) : OP(b, EMU_IR_SHR, mask, bit);
            const uint16_t in = fixed ? SHR(b, now, bits) : OP(b, EMU_IR_SHR, now, bit);
            V to = v_top(size, OP(b, EMU_IR_OR, in,
                                  OP(b, EMU_IR_AND, top_of(b, &v), U(b, EMU_IR_NOT, over))));

            store_at(t, &m, size, 0u, raw_of(b, &to));
        }
    }
    field_result(t, dn, &w, field, offset);
    v = v_any(4u, flags);
    flags_nz(b, &v);
    return true;
}

/* ------------------------------------------------------------------ */
/* The status register, and what looks at it                           */
/* ------------------------------------------------------------------ */

static uint16_t ccr_of(B *b)
{
    const uint16_t f = emu_ir_get(b, R_FLAGS);
    uint16_t v = ANDK(b, SHR(b, f, 28u), M68K_CCR_N | M68K_CCR_Z);

    v = OP(b, EMU_IR_OR, v, ANDK(b, SHR(b, f, 27u), M68K_CCR_V));
    v = OP(b, EMU_IR_OR, v, ANDK(b, SHR(b, f, 29u), M68K_CCR_C));
    return OP(b, EMU_IR_OR, v, SHL(b, emu_ir_get(b, R_X), 4u));
}

static void set_ccr(B *b, uint16_t v)
{
    uint16_t f = ANDK(b, SHL(b, v, 28u), M68K_F_N | M68K_F_Z);

    f = OP(b, EMU_IR_OR, f, ANDK(b, SHL(b, v, 27u), M68K_F_V));
    f = OP(b, EMU_IR_OR, f, ANDK(b, SHL(b, v, 29u), M68K_F_C));
    emu_ir_put(b, R_FLAGS, f);
    emu_ir_put(b, R_X, ANDK(b, SHR(b, v, 4u), 1u));
}

/* AND, OR and exclusive OR of a constant: of the flags where they are. */
static void ccr_with(T *t, emu_ir_op_t op)
{
    B *const b = t->b;
    const uint32_t k = ext16(t);
    const uint32_t f = ((k & (M68K_CCR_N | M68K_CCR_Z)) << 28) | ((k & M68K_CCR_V) << 27) |
                       ((k & M68K_CCR_C) << 29);

    emu_ir_put(b, R_FLAGS, OP(b, op, emu_ir_get(b, R_FLAGS), K(b, f)));
    emu_ir_put(b, R_X, OP(b, op, emu_ir_get(b, R_X), K(b, (k >> 4) & 1u)));
}

/* Within its bounds, or the interpreter's. */
static void check(T *t)
{
    B *const b = t->b;
    const uint32_t size = t->d->size;
    V s = src(t, t->d->src, size);
    V v = v_any(size, R(t, t->d->dst));
    const uint16_t x = sext_of(b, &v);

    whole_if(b, MEM_WHOLE,
             OP(b, EMU_IR_OR, CC(b, EMU_IR_C_LT, x, K(b, 0u)),
                CC(b, EMU_IR_C_GT, x, sext_of(b, &s))));
    flags_word(b, K(b, 0u), is_zero(b, x), K(b, 0u), K(b, 0u));
}

/* ------------------------------------------------------------------ */
/* One instruction                                                     */
/* ------------------------------------------------------------------ */

static mine_t if_done(bool done)
{
    return done ? MINE_DONE : MINE_STEP;
}

mine_t m68020_ir_lower(T *t)
{
    B *const b = t->b;
    const I *const d = t->d;
    V v;

    switch ((m68k_op_t)d->op) {
    case M68K_OP_MOVEM_TO_MEM:
    case M68K_OP_MOVEM_TO_REG:
        return if_done(movem(t, d->op == (uint8_t)M68K_OP_MOVEM_TO_MEM));
    case M68K_OP_LINK:
        link(t);
        return MINE_DONE;
    case M68K_OP_EXTB:
        v = v_any(1u, R(t, d->dst));
        v = v_any(4u, sext_of(b, &v));
        W(t, d->dst, v.any);
        flags_nz(b, &v);
        return MINE_DONE;
    case M68K_OP_MUL_L:
        return if_done(multiply(t));
    case M68K_OP_DIV_L:
        return if_done(divide_long(t));
    case M68K_OP_DIVU:
    case M68K_OP_DIVS:
        return if_done(divide_word(t, d->op == (uint8_t)M68K_OP_DIVS));
    case M68K_OP_BFTST:
    case M68K_OP_BFEXTU:
    case M68K_OP_BFCHG:
    case M68K_OP_BFEXTS:
    case M68K_OP_BFCLR:
    case M68K_OP_BFFFO:
    case M68K_OP_BFSET:
    case M68K_OP_BFINS:
        return if_done(bit_field(t));
    case M68K_OP_CHK:
        check(t);
        return MINE_DONE;
    case M68K_OP_TRAPV:
        whole_if(b, MEM_WHOLE, cond01(b, 9u));
        return MINE_DONE;
    case M68K_OP_TRAPCC:
        whole_if(b, MEM_WHOLE, cond01(b, d->cond));
        return if_done(d->cond != 0u);
    case M68K_OP_RTD: {
        const uint32_t by = (uint32_t)emu_sext(ext16(t), 16u);
        const uint16_t sp = R(t, M68K_SP);
        const M m = {.base = sp, .an = M68K_NREGS};

        v = v_raw(4u, load_at(t, &m, 4u, 0u));
        t->where = any_of(b, &v);
        whole_if(b, MEM_WHOLE, ANDK(b, t->where, 1u));
        W(t, M68K_SP, ADDK(b, sp, 4u + by));
        t->go = GO_VALUE;
        return MINE_DONE;
    }
    case M68K_OP_MOVE_TO_CCR:
        v = src(t, d->src, 2u);
        set_ccr(b, any_of(b, &v));
        return MINE_DONE;
    case M68K_OP_MOVE_FROM_CCR:
        v = v_any(2u, ccr_of(b));
        v.low = v.any;
        put(t, d->dst, &v);
        return MINE_DONE;
    case M68K_OP_MOVE_FROM_SR:
        if (!t->super) {
            return MINE_STEP; /* a violation, since the 68010 */
        }
        v = v_any(2u, OP(b, EMU_IR_OR, emu_ir_get(b, R_SYS), ccr_of(b)));
        v.low = v.any;
        put(t, d->dst, &v);
        return MINE_DONE;
    case M68K_OP_ANDI_CCR:
        ccr_with(t, EMU_IR_AND);
        return MINE_DONE;
    case M68K_OP_ORI_CCR:
        ccr_with(t, EMU_IR_OR);
        return MINE_DONE;
    case M68K_OP_EORI_CCR:
        ccr_with(t, EMU_IR_XOR);
        return MINE_DONE;
    case M68K_OP_CP_GEN:
    case M68K_OP_CP_BCC:
    case M68K_OP_CP_SCC:
        return if_done(m68020_ir_fp(t));
    case M68K_OP_TAS:
        /* its read is asked about as a write */
        return (M68K_EA_MODE(d->dst) != 0u && t->mapped) ? MINE_STEP : MINE_NOT;
    default:
        return MINE_NOT;
    }
}

bool m68020_ir_goes_elsewhere(const I *d)
{
    switch ((m68k_op_t)d->op) {
    case M68K_OP_RTD:
    case M68K_OP_BKPT:
    case M68K_OP_CP_BCC:
    case M68K_OP_CP_DBCC:
        return true;
    default:
        return false;
    }
}

uint32_t m68020_ir_most(const T *t)
{
    const bool four = t->model == (uint8_t)M68K_MODEL_68040;

    switch ((m68k_op_t)t->d->op) {
    case M68K_OP_MOVEM_TO_MEM:
    case M68K_OP_MOVEM_TO_REG:
        return 32u;
    case M68K_OP_CACHE:
        return 257u;
    case M68K_OP_CP_GEN:
        if ((t->d->raw & 0x0E00u) == 0u) {
            return 0u;
        }
        if ((t->w[1] & 0xC000u) == 0xC000u) { /* FMOVEM */
            return four ? 13u + 3u * 8u : 12u * 8u;
        }
        return four ? 6u + m68040_fpu_cycles(t->w[1]) : m68k_fpu_periods(t->w[1]);
    default:
        return 0u;
    }
}

#endif /* EMU_HAVE_JIT && M68K_020 */
