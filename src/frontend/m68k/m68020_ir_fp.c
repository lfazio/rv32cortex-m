/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68020_ir_fp.c - floating point in translated code, of a 68020 or a 68030
 * with a coprocessor beside it and of a 68040's own unit.
 *
 * The arithmetic is a call: what is saved is the interpreter in front of it,
 * which read the two words again, and the operand's address, every time. A
 * call is told what the words say, where the operand is and nothing else, and
 * does the whole of it: **or none of it, and the interpreter does**. It does
 * where the unit has something to say first (m68k_fpu_t::busy), where the
 * operand is not plain memory, and where a store would end in a trap.
 *
 * The conditions are of FPSR's four bits, and need no call; nor do the
 * control registers, one at a time.
 */

#include "m68k_ir_build.h"

#if EMU_HAVE_JIT && M68K_020

#include "m68k/m68k_fpcir.h"

#include "m68040_fpu.h"
#include "m68k_fpquick.h"
#include "m68k_fpu_ops.h"

/* Beside the command word: where its operand is. Not one of these is in no
 * place, or in a register of the unit's. */
#define IN_VALUE 0x10000u  /* the argument is the operand, or its register */
#define IN_MEMORY 0x20000u /* or its address                              */

/* ------------------------------------------------------------------ */
/* What the lowered code calls                                         */
/* ------------------------------------------------------------------ */

static bool is_040(const m68k_cpu_t *c)
{
    return c->ext.model == (uint8_t)M68K_MODEL_68040;
}

static uint8_t *place(m68k_cpu_t *c, uint32_t addr, uint32_t bytes, bool store)
{
    const emu_region_t *r = NULL;
    uint8_t *p = m68k_code_reached(c, addr, bytes, store);
    uint32_t a;

    if (EMU_LIKELY(p != NULL)) {
        return p;
    }
    p = m68020_ir_plain(c, addr, bytes, store, &a, &r);
    if (p == NULL || (store && m68k_code_at(c, a, bytes))) {
        return NULL;
    }
    m68k_code_reach(c, addr, a, store, r);
    return p;
}

static void get_words(const uint8_t *p, uint32_t bytes, uint32_t op[3])
{
    if (bytes < 4u) {
        op[0] = (bytes == 1u) ? *p : emu_bswap(emu_host_ld16(p), 2u);
        return;
    }
    for (uint32_t i = 0u; 4u * i < bytes; i++) {
        op[i] = emu_bswap(emu_host_ld32(p + 4u * i), 4u);
    }
}

static void put_words(uint8_t *p, uint32_t bytes, const uint32_t op[3])
{
    if (bytes == 1u) {
        *p = (uint8_t)op[0];
    } else if (bytes == 2u) {
        emu_host_st16(p, emu_bswap(op[0] & 0xFFFFu, 2u));
    } else {
        for (uint32_t i = 0u; 4u * i < bytes; i++) {
            emu_host_st32(p + 4u * i, emu_bswap(op[i], 4u));
        }
    }
}

/* FPIAR: a 68881's while an operation may be reported. */
static void note_address(const m68k_cpu_t *c, m68k_fpu_t *f)
{
    if (is_040(c) || (f->fpcr & M68K_FPEXC_ARITHMETIC) != 0u) {
        f->fpiar = c->pc;
    }
}

/* FPn and an operand. */
uint32_t m68020_ir_fp_operate(emu_cpu_t *cpu, uint32_t a, uint32_t what, uint32_t unused)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;
    m68k_fpu_t *const f = &c->ext.fpu;
    const uint32_t cmd = what & 0xFFFFu;
    const uint32_t bytes = m68k_fpu_bytes[(cmd >> 10) & 7u];
    uint32_t op[3] = {0u, 0u, 0u};

    (void)unused;
    if (EMU_UNLIKELY(f->busy != 0u)) {
        return m68k_ir_whole(c);
    }
    if ((what & IN_MEMORY) != 0u) {
        const uint8_t *const p = place(c, a, bytes, false);

        if (EMU_UNLIKELY(p == NULL)) {
            return m68k_ir_whole(c);
        }
        get_words(p, bytes, op);
    } else if ((what & IN_VALUE) != 0u) {
        op[0] = a & mask_of(bytes);
    }
    note_address(c, f);
    if (EMU_LIKELY(m68k_fpu_quick(f, cmd, op))) {
        return 0u;
    }
    if (is_040(c)) {
        m68040_fpu_operate(f, cmd, op);
    } else {
        (void)m68k_fpu_operate(f, cmd, op);
    }
    return 0u;
}

/* FPn to memory or to a data register, which is then `a`. A page is asked for
 * once there is something to put in it: asked, it is one that was written to,
 * and the interpreter does not where the unit reports in place of a store. */
uint32_t m68020_ir_fp_store(emu_cpu_t *cpu, uint32_t a, uint32_t what, uint32_t unused)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;
    m68k_fpu_t *const f = &c->ext.fpu;
    const uint32_t cmd = what & 0xFFFFu;
    const uint32_t bytes = m68k_fpu_bytes[(cmd >> 10) & 7u];
    uint32_t op[3];
    bool cut;

    (void)unused;
    if (EMU_UNLIKELY(f->busy != 0u) || !m68k_fpu_quick_operand(f, cmd, op, &cut)) {
        return m68k_ir_whole(c);
    }
    if ((what & IN_MEMORY) != 0u) {
        uint8_t *const p = place(c, a, bytes, true);

        if (EMU_UNLIKELY(p == NULL)) {
            return m68k_ir_whole(c);
        }
        put_words(p, bytes, op);
    } else {
        c->r[a] = (c->r[a] & ~mask_of(bytes)) | (op[0] & mask_of(bytes));
    }
    note_address(c, f);
    m68k_fpu_quick_stored(f, cmd, cut);
    return 0u;
}

/* FMOVEM of the registers in the command's own list. */
uint32_t m68020_ir_fp_movem(emu_cpu_t *cpu, uint32_t a, uint32_t cmd, uint32_t unused)
{
    m68k_cpu_t *const c = (m68k_cpu_t *)(void *)cpu;
    m68k_fpu_t *const f = &c->ext.fpu;
    const bool out = (cmd & 0x2000u) != 0u;
    const bool up = (cmd & 0x1000u) != 0u;
    uint8_t *p;

    (void)unused;
    if (EMU_UNLIKELY(f->busy != 0u)) {
        return m68k_ir_whole(c);
    }
    p = place(c, a, 12u * (uint32_t)__builtin_popcount(cmd & 0xFFu), out);
    if (EMU_UNLIKELY(p == NULL)) {
        return m68k_ir_whole(c);
    }
    for (uint32_t n = 0u; n < 8u; n++) {
        uint32_t w[3];

        if (((cmd >> (up ? 7u - n : n)) & 1u) == 0u) {
            continue;
        }
        if (out) {
            m68k_fpu_get_reg(f, n, w);
            put_words(p, 12u, w);
        } else {
            get_words(p, 12u, w);
            m68k_fpu_set_reg(f, n, w);
        }
        p += 12u;
    }
    return 0u;
}

/* ------------------------------------------------------------------ */
/* What calls them                                                     */
/* ------------------------------------------------------------------ */

static void call(T *t, uint32_t helper, uint16_t a, uint32_t what)
{
    (void)emu_ir_emit(t->b, EMU_IR_HELPER_TRAP, 0u, a, K(t->b, what), helper, 0u);
}

/* The interpreter's, if the unit has something to say. */
static uint16_t is_set(B *b, uint16_t x)
{
    return CC(b, EMU_IR_C_NE, x, K(b, 0u));
}

static bool mode_ok(uint32_t ea, bool out, uint32_t bytes)
{
    const uint32_t mode = M68K_EA_MODE(ea);

    return (mode == 0u) ? bytes <= 4u
                        : (mode != 1u && ea <= (out ? M68K_EA_ABS_L : M68K_EA_IMM));
}

/* An operand's place: its address, and its register moved past it. */
static uint16_t address(T *t, uint32_t ea, uint32_t bytes)
{
    const M m = ea_mem(t, ea, bytes);
    const uint16_t at = m_addr(t->b, &m);

    t->fixed = t->fixed || (m.program && t->apart);
    m_done(t, &m);
    return at;
}

/* A constant in the program: the operand, where it is no longer than a long
 * word, or its address there. */
static uint16_t constant(T *t, uint32_t bytes, uint32_t *where)
{
    const uint32_t at = t->pc + 2u * t->at;

    if (bytes <= 4u) {
        *where = IN_VALUE;
        return K(t->b, (bytes == 4u) ? ext32(t) : ext16(t));
    }
    *where = IN_MEMORY;
    t->fixed = t->fixed || t->apart;
    t->at += bytes / 2u;
    return K(t->b, at);
}

static bool operate(T *t, uint32_t cmd)
{
    B *const b = t->b;
    const uint32_t ea = t->d->dst;
    const bool four = t->model == (uint8_t)M68K_MODEL_68040;
    const bool rom = m68k_fpu_is_constant(cmd);
    const uint32_t bytes = m68k_fpu_bytes[(cmd >> 10) & 7u];
    uint32_t where = 0u;
    uint16_t a = NOT;

    if (four ? m68040_fpu_has(cmd) != M68040_FP_NATIVE : (!rom && (cmd & 0x40u) != 0u)) {
        return false;
    }
    if ((cmd >> 13) == M68K_FPC_EA && !rom) {
        if (!mode_ok(ea, false, bytes)) {
            return false;
        }
        if (ea == M68K_EA_IMM) {
            a = constant(t, bytes, &where);
        } else if (M68K_EA_MODE(ea) == 0u) {
            where = IN_VALUE;
            a = R(t, ea);
        } else {
            where = IN_MEMORY;
            a = address(t, ea, bytes);
        }
    }
    call(t, HELPER_FP_OPERATE, (a == NOT) ? K(b, 0u) : a, cmd | where);
    t->spent = four ? m68040_fpu_cycles(cmd) : m68k_fpu_periods(cmd);
    return true;
}

static bool store(T *t, uint32_t cmd)
{
    const uint32_t ea = t->d->dst;
    const uint32_t fmt = (cmd >> 10) & 7u;
    const uint32_t bytes = m68k_fpu_bytes[fmt];

    if (fmt == M68K_FPF_P || fmt == M68K_FPF_PD || !mode_ok(ea, true, bytes)) {
        return false;
    }
    if (M68K_EA_MODE(ea) == 0u) {
        call(t, HELPER_FP_STORE, K(t->b, ea), cmd | IN_VALUE);
    } else {
        const uint16_t at = address(t, ea, bytes);

        call(t, HELPER_FP_STORE, at, cmd | IN_MEMORY);
        t->stores = true;
    }
    t->spent = (t->model == (uint8_t)M68K_MODEL_68040) ? m68040_fpu_cycles(cmd)
                                                       : m68k_fpu_periods(cmd);
    return true;
}

static bool move_many(T *t, uint32_t cmd)
{
    const uint32_t ea = t->d->dst;
    const uint32_t mode = M68K_EA_MODE(ea);
    const bool out = (cmd & 0x2000u) != 0u;
    const uint32_t n = (uint32_t)__builtin_popcount(cmd & 0xFFu);

    if ((cmd & 0x0800u) != 0u || n == 0u || mode < 2u || mode == (out ? 3u : 4u) ||
        ea > (out ? M68K_EA_ABS_L : M68K_EA_PC_INDEX)) {
        return false;
    }
    call(t, HELPER_FP_MOVEM, address(t, ea, 12u * n), cmd);
    t->stores = t->stores || out;
    t->spent = (t->model == (uint8_t)M68K_MODEL_68040) ? 13u + 3u * n : 12u * n;
    return true;
}

/* FMOVE of one control register. */
static bool control(T *t, uint32_t cmd)
{
    static const struct {
        uint8_t reg;
        uint32_t kept;
    } k[5] = {
        [1] = {R_FPIAR, 0xFFFFFFFFu},
        [2] = {R_FPSR, M68K_FPSR_WRITABLE},
        [4] = {R_FPCR, M68K_FPCR_WRITABLE},
    };
    B *const b = t->b;
    const uint32_t ea = t->d->dst;
    const bool out = (cmd & 0x2000u) != 0u;
    const uint32_t which = (cmd >> 10) & 7u;
    V v;

    if (which > 4u || k[which].reg == 0u || (M68K_EA_MODE(ea) == 1u && which != 1u) ||
        ea > (out ? M68K_EA_ABS_L : M68K_EA_IMM)) {
        return false;
    }
    whole_if(b, MEM_WHOLE, is_set(b, emu_ir_get(b, R_FP_BUSY)));
    if (!out) {
        v = src(t, ea, 4u);
        W(t, k[which].reg, ANDK(b, any_of(b, &v), k[which].kept));
    } else if (M68K_EA_MODE(ea) == 1u) {
        W(t, ea, emu_ir_get(b, R_FPIAR));
    } else {
        v = v_any(4u, emu_ir_get(b, k[which].reg));
        put(t, ea, &v);
    }
    t->spent = (t->model == (uint8_t)M68K_MODEL_68040) ? 2u : 0u;
    return true;
}

/* Whether the condition holds, 0 or 1: a table of it by FPSR's N, Z, I and
 * NaN. One that is not for a NaN says so if it meets one. */
static uint16_t condition(T *t, uint32_t predicate)
{
    B *const b = t->b;
    const uint16_t fpsr = emu_ir_get(b, R_FPSR);
    uint16_t why = emu_ir_get(b, R_FP_BUSY);
    uint32_t table = 0u;

    for (uint32_t i = 0u; i < 16u; i++) {
        m68k_fpu_t f = {.fpsr = i << 24};
        bool yes = false;

        (void)m68k_fpu_condition(&f, predicate & 0xFu, &yes);
        table |= yes ? 1u << i : 0u;
    }
    if ((predicate & 0x10u) != 0u) {
        why = OP(b, EMU_IR_OR, why, ANDK(b, fpsr, M68K_FPSR_NAN));
    }
    whole_if(b, MEM_WHOLE, is_set(b, why));
    return ANDK(b, OP(b, EMU_IR_SHR, K(b, table), SHR(b, fpsr, 24u)), 1u);
}

static bool branch(T *t)
{
    const uint32_t predicate = t->d->raw & 0x3Fu;
    const uint32_t from = t->pc + 2u * t->at;

    t->to = from + ((t->d->size == 4u) ? ext32(t) : (uint32_t)emu_sext(ext16(t), 16u));
    if ((predicate & 0x20u) != 0u || (t->to & 1u) != 0u) {
        return false;
    }
    t->where = condition(t, predicate);
    t->go = GO_IF;
    return true;
}

static bool set_byte(T *t)
{
    const uint32_t predicate = ext16(t);
    V v;

    if ((predicate & 0x20u) != 0u) {
        return false;
    }
    v = v_any(1u, U(t->b, EMU_IR_NEG, condition(t, predicate)));
    put(t, t->d->dst, &v);
    return true;
}

bool m68020_ir_fp(T *t)
{
    uint32_t cmd;

    if (t->fpu == (uint8_t)M68K_FPU_NONE || (t->d->raw & 0x0E00u) == 0u) {
        return false;
    }
    switch ((m68k_op_t)t->d->op) {
    case M68K_OP_CP_BCC:
        return branch(t);
    case M68K_OP_CP_SCC:
        return set_byte(t);
    default:
        break;
    }
    cmd = ext16(t);
    switch ((m68k_fpc_t)(cmd >> 13)) {
    case M68K_FPC_REG:
    case M68K_FPC_EA:
        return operate(t, cmd);
    case M68K_FPC_STORE:
        return store(t, cmd);
    case M68K_FPC_CR_IN:
    case M68K_FPC_CR_OUT:
        return control(t, cmd);
    case M68K_FPC_MOVEM_IN:
    case M68K_FPC_MOVEM_OUT:
        return move_many(t, cmd);
    default:
        return false;
    }
}

#endif /* EMU_HAVE_JIT && M68K_020 */
