/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_ir_build.h - what a lowering of an instruction is made with: the
 * operands, the flags, and an instruction's accesses to memory in the order
 * that m68k_ir.c describes. Private to it and to m68020_ir.c, which has what
 * the 68000 does not.
 */
#ifndef M68K_IR_BUILD_H
#define M68K_IR_BUILD_H

#include "m68k/m68k_ir.h"

#include "m68k/m68k_code.h"
#include "m68k/m68k_cpu.h"
#include "m68k/m68k_decode.h"

#include "emu/emu_bus.h"
#include "emu/emu_ir.h"
#include "emu/emu_jit.h"

#if EMU_HAVE_JIT

/* Guest "registers" beyond D0-D7 and A0-A7. */
#define R_X 16u
#define R_FLAGS 17u
#define R_LEFT 18u
#define R_SYS 19u /* SR's T, S and mask: read, never put */
#define R_OTHER_SP 20u
#if M68K_020
#define R_FPCR 21u /* as a program may write it: masked before it is put */
#define R_FPSR 22u
#define R_FPIAR 23u
#define R_FP_BUSY 24u /* m68k_fpu_t::busy: read, never put */
#endif

/* The frontend's bits in an access: not one, but a way to call. */
#define MEM_DUE (1u << 4) /* the block does not fit before the deadline */
#define MEM_WHOLE (1u << 5) /* this instruction is the interpreter's      */
#define MEM_OTHERS (1u << 6) /* ... if a device is what it asks            */
#define MEM_IDLE (1u << 7) /* no access: the block has only waited       */

#define NOT EMU_IR_NO_TEMP

typedef emu_ir_block_t B;
typedef m68k_insn_t I;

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
    uint32_t words; /* it is this many                    */

    /*
     * A 68020 or after it, whose times are the table's and `spent`: not
     * `more`, `dyn` and the rest, which say what a 68000 takes. `mapped` is
     * under a memory management unit, and `apart` one that may have what the
     * program reads of itself elsewhere than data at the same address.
     */
    bool later;
    bool super;
    bool mapped;
    bool apart;
    uint8_t model;
    uint8_t fpu; /* m68k_fpu_model_t */
    uint32_t spent;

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

static inline uint16_t K(B *b, uint32_t v)
{
    return emu_ir_const(b, v);
}

static inline uint16_t OP(B *b, emu_ir_op_t op, uint16_t x, uint16_t y)
{
    return emu_ir_alu(b, op, x, y);
}

static inline uint16_t OPI(B *b, emu_ir_op_t op, uint16_t x, uint32_t imm)
{
    return emu_ir_emit(b, op, 0u, x, NOT, imm, 0u);
}

static inline uint16_t U(B *b, emu_ir_op_t op, uint16_t x)
{
    return emu_ir_emit(b, op, 0u, x, NOT, 0u, 0u);
}

static inline uint16_t CC(B *b, emu_ir_cond_t cond, uint16_t x, uint16_t y)
{
    return emu_ir_emit(b, EMU_IR_SETCC, (uint8_t)cond, x, y, 0u, 0u);
}

/* Constants as operands: the fusion pass makes immediates of them where
 * the host has the form. */
static inline uint16_t ANDK(B *b, uint16_t x, uint32_t k)
{
    return OP(b, EMU_IR_AND, x, K(b, k));
}

static inline uint16_t ADDK(B *b, uint16_t x, uint32_t k)
{
    return (k == 0u) ? x : OP(b, EMU_IR_ADD, x, K(b, k));
}

static inline uint16_t SHL(B *b, uint16_t x, uint32_t n)
{
    return (n == 0u) ? x : OPI(b, EMU_IR_SHLI, x, n);
}

static inline uint16_t SHR(B *b, uint16_t x, uint32_t n)
{
    return (n == 0u) ? x : OPI(b, EMU_IR_SHRI, x, n);
}

static inline uint16_t SAR(B *b, uint16_t x, uint32_t n)
{
    return (n == 0u) ? x : OPI(b, EMU_IR_SARI, x, n);
}

static inline uint32_t mask_of(uint32_t size)
{
    return 0xFFFFFFFFu >> (32u - 8u * size);
}

static inline uint32_t next_pc(const T *t)
{
    return t->pc + 2u * t->words;
}

static inline uint32_t word_at(T *t, uint32_t i)
{
    t->fixed = t->fixed || ((t->restless >> i) & 1u) != 0u;
    return t->w[i];
}

static inline uint32_t ext16(T *t)
{
    return word_at(t, t->at++);
}

static inline uint32_t ext32(T *t)
{
    const uint32_t hi = ext16(t);

    return (hi << 16) | ext16(t);
}

/* A register as this instruction has it so far. */
static inline uint16_t R(const T *t, uint32_t n)
{
    for (uint32_t i = t->nset; i-- > 0u;) {
        if (t->set[i] == n) {
            return t->val[i];
        }
    }
    return emu_ir_get(t->b, n);
}

static inline void W(T *t, uint32_t n, uint16_t v)
{
    uint32_t i = 0u;

    while (i < t->nset && t->set[i] != n) {
        i++;
    }
    if (i > M68K_NREGS) { /* there are no more registers */
        t->fixed = true;
        return;
    }
    t->set[i] = (uint8_t)n;
    t->val[i] = v;
    if (i == t->nset) {
        t->nset++;
    }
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

static inline V v_of(uint32_t size)
{
    const V v = {.size = size, .any = NOT, .low = NOT, .top = NOT, .raw = NOT};

    return v;
}

static inline V v_any(uint32_t size, uint16_t x)
{
    V v = v_of(size);

    v.any = x;
    return v;
}

static inline V v_top(uint32_t size, uint16_t x)
{
    V v = v_of(size);

    v.top = x;
    return v;
}

static inline V v_raw(uint32_t size, uint16_t x)
{
    V v = v_of(size);

    v.raw = x;
    return v;
}

static inline V v_k(uint32_t size, uint32_t k)
{
    V v = v_of(size);

    v.known = true;
    v.k = k & mask_of(size);
    return v;
}

static inline uint16_t low_of(B *b, V *v)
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

static inline uint16_t any_of(B *b, V *v)
{
    return (v->any != NOT) ? v->any : low_of(b, v);
}

static inline uint16_t top_of(B *b, V *v)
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
static inline uint16_t raw_of(B *b, V *v)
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
static inline uint16_t sext_of(B *b, V *v)
{
    if (v->known) {
        return K(b, (uint32_t)emu_sext(v->k, 8u * v->size));
    }
    return (v->size == 4u)   ? any_of(b, v)
           : (v->size == 2u) ? U(b, EMU_IR_SEXT16, any_of(b, v))
                             : U(b, EMU_IR_SEXT8, any_of(b, v));
}

/* The next extension word, or two, if they have to be read as they are:
 * the value in them, a byte's in the low half of its word. Read as data, which
 * is not where the program is if an MMU has them apart. */
static inline bool ext_now(T *t, uint32_t size, V *v)
{
    const uint32_t words = (size == 4u) ? 2u : 1u;
    const uint32_t at = t->pc + 2u * t->at + ((size == 1u) ? 1u : 0u);

    if (((t->restless >> t->at) & ((1u << words) - 1u)) == 0u) {
        return false;
    }
    t->fixed = t->fixed || t->mapped;
    *v = v_raw(size, emu_ir_emit(t->b, EMU_IR_LOAD, EMU_IR_MEM_AUX(size, 0u),
                                 K(t->b, at), NOT, 0u, 0u));
    t->at += words;
    return true;
}

/* A place in memory, and its address register afterwards. */
typedef struct {
    bool known;
    bool program; /* it is read as the program is, relative to the pc */
    uint32_t k; /* the address; or what to add to `base` */
    uint16_t base;
    uint32_t an; /* or M68K_NREGS */
    uint16_t an_new;
} M;

static inline uint32_t step_of(uint32_t reg, uint32_t size)
{
    return (size == 1u && reg == 7u) ? 2u : size;
}

/* d8(..,Xn), beside the base. */
static inline uint16_t index_of(T *t, uint32_t e)
{
    uint16_t xn = R(t, e >> 12);

    xn = ((e & 0x0800u) != 0u) ? xn : U(t->b, EMU_IR_SEXT16, xn);
    return SHL(t->b, xn, t->later ? (e >> 9) & 3u : 0u); /* a 68000's is 1 */
}

static inline uint16_t m_addr(B *b, const M *m)
{
    return m->known ? K(b, m->k) : ADDK(b, m->base, m->k);
}

static inline void m_done(T *t, const M *m)
{
    if (m->an != M68K_NREGS) {
        W(t, m->an, m->an_new);
    }
}

static inline uint16_t load_at(T *t, const M *m, uint32_t size, uint32_t more)
{
    const uint8_t aux = (uint8_t)(EMU_IR_MEM_AUX(size, 0u) | t->others);

    t->fixed = t->fixed || (m->program && t->apart);
    if (m->known) {
        return emu_ir_emit(t->b, EMU_IR_LOAD, aux, K(t->b, m->k + more), NOT,
                           0u, 0u);
    }
    return emu_ir_emit(t->b, EMU_IR_LOAD, aux, m->base, NOT, m->k + more, 0u);
}

#if M68K_020
/*
 * The full format of an index's extension word, `e`, over a register's base
 * or, where that is NOT, `k`: any of base, index and displacements left out,
 * and perhaps a pointer read on the way, before the index or after it.
 */
static inline uint32_t displacement(T *t, uint32_t size)
{
    return (size == 2u) ? (uint32_t)emu_sext(ext16(t), 16u) : (size == 3u) ? ext32(t) : 0u;
}

static inline uint16_t plus(B *b, uint16_t x, uint16_t y)
{
    return (x == NOT) ? y : (y == NOT) ? x : OP(b, EMU_IR_ADD, x, y);
}

static inline M ea_full(T *t, uint32_t e, uint16_t base, uint32_t k, bool program)
{
    B *const b = t->b;
    const uint32_t how = e & 7u;
    const bool after = (how & 4u) != 0u && (how & 3u) != 0u;
    const uint16_t xn = ((e & 0x40u) != 0u) ? NOT : index_of(t, e);
    M m = {.program = program, .an = M68K_NREGS, .an_new = NOT, .base = base, .k = k};

    if ((e & 0x80u) != 0u) {
        m.base = NOT;
        m.k = 0u;
    }
    m.k += displacement(t, (e >> 4) & 3u);
    if (!after) {
        m.base = plus(b, m.base, xn);
    }
    m.known = m.base == NOT;
    if ((how & 3u) != 0u) {
        const uint32_t outer = displacement(t, how & 3u);
        V pointer = v_raw(4u, load_at(t, &m, 4u, 0u));

        m.base = low_of(b, &pointer);
        m.base = after ? plus(b, m.base, xn) : m.base;
        m.k = outer;
        m.known = false;
    }
    return m;
}
#endif

static inline M ea_mem(T *t, uint32_t ea, uint32_t size)
{
    B *const b = t->b;
    const uint32_t reg = M68K_EA_REG(ea);
    const uint32_t an = M68K_A0 + reg;
    M m = {.base = NOT, .an = M68K_NREGS, .an_new = NOT};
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

#if M68K_020
        if (t->later && (e & 0x0100u) != 0u) {
            return ea_full(t, e, R(t, an), 0u, false);
        }
#endif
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

            m.program = true;
#if M68K_020
            if (t->later && ea != M68K_EA_PC_DISP && (e & 0x0100u) != 0u) {
                return ea_full(t, e, NOT, from, true);
            }
#endif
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


static inline void store_at(T *t, const M *m, uint32_t size, uint32_t more,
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
static inline void whole_if(B *b, uint8_t why, uint16_t c01)
{
    (void)emu_ir_mem_if(b, EMU_IR_LOAD, (uint8_t)(EMU_IR_MEM_AUX(2u, 0u) | why),
                        K(b, 1u), NOT, 0u, c01);
}

static inline V src(T *t, uint32_t ea, uint32_t size)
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
static inline void set_dn(T *t, uint32_t n, V *v)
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
static inline V rmw(T *t, uint32_t ea, uint32_t size, M *m)
{
    if (M68K_EA_MODE(ea) == 0u) {
        return v_any(size, R(t, ea));
    }
    *m = ea_mem(t, ea, size);
    return v_raw(size, load_at(t, m, size, 0u));
}

/* What was read goes back; a long's low word first, which is the
 * interpreter's if a device is to see it. */
static inline void store_back(T *t, const M *m, uint32_t size, uint16_t raw)
{
    const uint8_t was = t->others;

    if (size == 4u) {
        t->others = MEM_OTHERS;
    }
    store_at(t, m, size, 0u, raw);
    t->others = was;
    m_done(t, m);
}

static inline void put_back(T *t, uint32_t ea, const M *m, V *v)
{
    if (M68K_EA_MODE(ea) == 0u) {
        set_dn(t, ea, v);
        return;
    }
    store_back(t, m, v->size, raw_of(t->b, v));
}

/* One that is only written -- or, with `others`, that the 68000 reads and
 * does not use. A long's high word is first, but for -(An). */
static inline void put(T *t, uint32_t ea, V *v)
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

static inline void setf(B *b, emu_ir_flagsrc_t how, uint16_t x, uint16_t y,
                 uint8_t defs)
{
    (void)emu_ir_emit(b, EMU_IR_SETF, (uint8_t)how, x, y, 0u, defs);
}

/* N and Z of a value, V and C clear. */
static inline void flags_nz(B *b, V *v)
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
static inline void flags_word(B *b, uint16_t top, uint16_t z, uint16_t v, uint16_t c)
{
    uint16_t f = OP(b, EMU_IR_OR, ANDK(b, top, M68K_F_N), SHL(b, z, 30u));

    f = OP(b, EMU_IR_OR, f, SHL(b, c, 29u));
    emu_ir_put(b, R_FLAGS, OP(b, EMU_IR_OR, f, SHL(b, v, 28u)));
}

/* A condition of the flags as they are, 0 or 1. */
static inline uint16_t cond01(B *b, uint32_t cc)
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

/* A long on the stack. */
static inline void push32(T *t, uint16_t v)
{
    B *const b = t->b;
    const uint16_t sp = ADDK(b, R(t, M68K_SP), 0u - 4u);
    const M m = {.base = sp, .an = M68K_NREGS};
    V x = v_any(4u, v);

    store_at(t, &m, 4u, 0u, raw_of(b, &x));
    W(t, M68K_SP, sp);
}

/* ------------------------------------------------------------------ */
/* The later parts (m68020_ir.c)                                       */
/* ------------------------------------------------------------------ */

/* What a block calls, by its place in m68k_ir_target::helpers. */
enum { HELPER_STEP, HELPER_FP_OPERATE, HELPER_FP_STORE, HELPER_FP_MOVEM };

/* An instruction's words, at the most. */
#if M68K_020
#define WORDS_MOST 11u
#else
#define WORDS_MOST 5u
#endif

#if M68K_020
/* The words of the instruction at `pc`, from memory that is only memory, in
 * one page; how many, and where on the bus they are. */
bool m68020_ir_fetch(m68k_cpu_t *c, uint32_t pc, uint16_t w[WORDS_MOST], I *d, uint32_t *words,
                     uint32_t *phys, bool *in_ram);

/* T::apart, now. */
bool m68020_ir_apart(const m68k_cpu_t *c);

/* Plain memory for an access to a logical address, or NULL: and where that
 * is on the bus, and its region. */
uint8_t *m68020_ir_plain(m68k_cpu_t *c, uint32_t addr, uint32_t size, bool store,
                         uint32_t *phys, const emu_region_t **r);

/* A 68020's own instructions, and those of a 68000 that are other than they
 * were. MINE_NOT is for the 68000's lowering. */
typedef enum { MINE_NOT, MINE_DONE, MINE_STEP } mine_t;
mine_t m68020_ir_lower(T *t);

/* Floating point (m68020_ir_fp.c), or false; and what its blocks call. */
bool m68020_ir_fp(T *t);
uint32_t m68020_ir_fp_operate(emu_cpu_t *cpu, uint32_t a, uint32_t what, uint32_t unused);
uint32_t m68020_ir_fp_store(emu_cpu_t *cpu, uint32_t a, uint32_t what, uint32_t unused);
uint32_t m68020_ir_fp_movem(emu_cpu_t *cpu, uint32_t a, uint32_t cmd, uint32_t unused);

/* The interpreter runs the instruction a helper was called for, which has
 * changed nothing; what the helper returns is this. */
uint32_t m68k_ir_whole(m68k_cpu_t *c);

/* Whether an instruction the interpreter is given ends the block; and the
 * most periods it takes over the table's. */
bool m68020_ir_goes_elsewhere(const I *d);
uint32_t m68020_ir_most(const T *t);
#endif

#endif /* EMU_HAVE_JIT */

#endif /* M68K_IR_BUILD_H */
