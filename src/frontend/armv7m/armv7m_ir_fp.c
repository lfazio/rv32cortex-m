/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_ir_fp.c - the scalar floating-point unit, for the translators.
 *
 * Every Cortex-M here that has one: FPv4 and FPv5 (armv7m_fpu.c), and
 * ARMv8.1-M's with its doubles and halves (armv81m.c). What is arithmetic
 * is handed on as it stands, EMU_IR_NATIVE: a backend whose host has the
 * instruction runs it, and another calls the interpreter's arithmetic. What
 * only moves bits -- between the two files, to and from memory, a VABS, a
 * VSEL, the flags to the APSR -- is the IR's.
 *
 * **Only in a block whose context has the unit ready** (ARMV7M_CTX_FP): on,
 * the context made and no save deferred, so that nothing here can trap but
 * an access. Anywhere else one of these is the interpreter's, and the block
 * ends behind the one that makes it ready.
 *
 * **Which encodings are instructions is not decided here.** That is asked of
 * the interpreter, by running it once with the registers put back (`runs`):
 * what the M7 refuses for a should-be bit, the M33 does not and the M55 in
 * part, and a second list would be a second answer.
 */
#include "armv7m_ir_fp.h"
#if ARMV81M_ANY
#include "armv81m.h"
#endif

#include <string.h>

#if EMU_HAVE_JIT


static inline uint32_t bit(uint32_t w, uint32_t n)
{
    return (w >> n) & 1u;
}

static uint16_t fget(T *t, uint32_t n)
{
    return emu_ir_emit(t->b, EMU_IR_FGET, 0u, NOT, NOT, n, 0u);
}

/* A register of the file, or FPSCR: in an IT block where its condition holds. */
static void fput(T *t, uint32_t n, uint16_t v)
{
    if (t->in_it) {
        v = sel(t, v, fget(t, n));
    }
    (void)emu_ir_emit(t->b, EMU_IR_FPUT, 0u, v, NOT, n, 0u);
}

void armv7m_ir_native(emu_cpu_t *cpu, uint32_t w)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)cpu;

#if ARMV81M_ANY
    if (armv7m_is_v81(c)) {
        (void)armv81m_fp_dp(c, w >> 16, w & 0xFFFFu);
        return;
    }
#endif
    (void)armv7m_fp_dp(c, (uint16_t)(w >> 16), (uint16_t)w);
}

/*
 * Would the interpreter run this, which touches no memory? It does, and is
 * then undone: in the block's context that is all it does.
 */
static bool runs(T *t, uint32_t w0, uint32_t w1)
{
    armv7m_cpu_t *const c = t->c;
    uint32_t s[32];
    uint32_t r[16];
    const uint32_t fpscr = c->fpscr;
    const uint32_t xpsr = c->xpsr;
#if ARMV81M_ANY
    const uint32_t vpr = c->vpr;
#endif
    armv7m_exc_t x;

    memcpy(s, c->s, sizeof(s));
    memcpy(r, c->r, sizeof(r));
#if ARMV81M_ANY
    if (armv7m_is_v81(c)) {
        x = armv81m_exec(c, (uint16_t)w0, (uint16_t)w1, t->pc);
        c->vpr = vpr;
    } else
#endif
    {
        x = armv7m_fpu_exec(c, (uint16_t)w0, (uint16_t)w1, t->pc);
    }
    memcpy(c->s, s, sizeof(s));
    memcpy(c->r, r, sizeof(r));
    c->fpscr = fpscr;
    c->xpsr = xpsr;
    return x == ARMV7M_X_NONE;
}

/* ------------------------------------------------------------------ */
/* Data processing                                                     */
/* ------------------------------------------------------------------ */

enum { H = 1, S = 2, D = 3 }; /* bits 9 and 8, and the words of each */

/* What a move does to the word that has the sign: EMU_IR_AND, XOR, or not. */
static void move(T *t, uint32_t fmt, uint32_t d, uint32_t m, emu_ir_op_t op)
{
    B *const b = t->b;
    const uint32_t sign = (fmt == H) ? 0x8000u : 0x80000000u;
    const uint32_t hi = (fmt == D) ? 1u : 0u;
    uint16_t v = fget(t, m + hi);

    if (fmt == H) {
        v = ANDK(b, v, 0xFFFFu);
    }
    if (op == EMU_IR_AND) {
        v = ANDK(b, v, ~sign);
    } else if (op == EMU_IR_XOR) {
        v = XORK(b, v, sign);
    }
    if (hi != 0u) {
        fput(t, d, fget(t, m));
    }
    fput(t, d + hi, v);
}

static bool lower_dp(T *t, uint32_t w0, uint32_t w1)
{
    B *const b = t->b;
    const uint32_t fmt = (w1 >> 8) & 3u;
    const uint32_t o1 = (bit(w0, 7) << 2) | ((w0 >> 4) & 3u);
    const uint32_t opc2 = w0 & 15u;
    const uint32_t opc3 = (w1 >> 6) & 3u;
    const uint32_t vd = (w1 >> 12) & 15u;
    const uint32_t vm = w1 & 15u;
    /* No double has a fifth bit here, or it would not have run. */
    const uint32_t d = 2u * vd + ((fmt == D) ? 0u : bit(w0, 6));
    const uint32_t n = 2u * opc2 + ((fmt == D) ? 0u : bit(w1, 7));
    const uint32_t m = 2u * vm + ((fmt == D) ? 0u : bit(w1, 5));
    uint8_t aux = 0u;

    if (!runs(t, w0, w1)) {
        return false;
    }
    if (bit(w0, 12) != 0u) {
        if (o1 < 4u) { /* VSEL: eq, vs, ge, gt */
            static const uint8_t k_cc[4] = {0u, 6u, 10u, 12u};
            uint16_t c01;
            uint16_t mask;

            if (t->in_it) {
                return false; /* it has a condition of its own */
            }
            c01 = cond01(b, k_cc[o1]);
            mask = OP(b, EMU_IR_SUB, K(b, 0u), c01);
            for (uint32_t i = 0u; i < ((fmt == D) ? 2u : 1u); i++) {
                const uint16_t y = fget(t, m + i);
                uint16_t v = OP(b, EMU_IR_XOR, fget(t, n + i), y);

                v = OP(b, EMU_IR_XOR, y, OP(b, EMU_IR_AND, v, mask));
                fput(t, d + i, (fmt == H) ? ANDK(b, v, 0xFFFFu) : v);
            }
            return true;
        }
        if (o1 == 7u && opc2 == 0u) { /* VMOVX, VINS */
            const uint16_t from = fget(t, m);

            fput(t, d,
                 (opc3 & 2u) != 0u
                     ? OP(b, EMU_IR_OR, ANDK(b, fget(t, d), 0xFFFFu), SHL(b, from, 16u))
                     : SHR(b, from, 16u));
            return true;
        }
    } else if (o1 == 7u && (opc3 & 1u) == 0u) { /* VMOV of a constant */
        uint32_t was[2];
        uint32_t v[2];

        /* ...which is whatever the interpreter puts there. */
        memcpy(was, &t->c->s[d & ~1u], sizeof(was));
        armv7m_ir_native((emu_cpu_t *)t->c, (w0 << 16) | w1);
        memcpy(v, &t->c->s[d & ~1u], sizeof(v));
        memcpy(&t->c->s[d & ~1u], was, sizeof(was));
        fput(t, d, K(b, v[d & 1u]));
        if (fmt == D) {
            fput(t, d + 1u, K(b, v[1]));
        }
        return true;
    } else if (o1 == 7u && opc2 == 0u) { /* VMOV, VABS */
        move(t, fmt, d, m, (opc3 == 3u) ? EMU_IR_AND : EMU_IR_MOV);
        return true;
    } else if (o1 == 7u && opc2 == 1u && opc3 == 1u) { /* VNEG */
        move(t, fmt, d, m, EMU_IR_XOR);
        return true;
    }

    if (armv7m_is_v81(t->c)) {
        aux = (t->ctx & ARMV81M_CTX_LTP) >> ARMV81M_CTX_LTP_SHIFT == 4u
                  ? EMU_IR_NATIVE_V81
                  : EMU_IR_NATIVE_V81 | EMU_IR_NATIVE_LTP;
    }
    (void)emu_ir_mem_if(b, EMU_IR_NATIVE, aux, NOT, NOT, (w0 << 16) | w1,
                        t->in_it ? t->cond : NOT);
    return true;
}

/* ------------------------------------------------------------------ */
/* Between the two files                                               */
/* ------------------------------------------------------------------ */

static bool lower_xfer32(T *t, uint32_t w0, uint32_t w1)
{
    B *const b = t->b;
    const uint32_t a = (w0 >> 5) & 7u;
    const bool l = bit(w0, 4) != 0u;
    const uint32_t cp = (w1 >> 8) & 15u;
    const uint32_t rt = (w1 >> 12) & 15u;
    const uint32_t vn = w0 & 15u;

    /* Of the system registers FPSCR: another is ARMv8.1-M's, and some of those
     * change what CONTROL has when they are read. */
    if ((cp == 10u && a == 7u && vn != 1u) || !runs(t, w0, w1)) {
        return false;
    }
    if (cp == 10u && a == 7u) {
        if (l && rt == R_PC) { /* to the APSR: jit_nzcv's low bits are nobody's */
            const uint16_t v = fget(t, ARMV7M_IR_FPSCR);

            emu_ir_put(b, R_FLAGS, t->in_it ? sel(t, v, G(b, R_FLAGS)) : v);
        } else if (l) {
            wreg(t, rt, fget(t, ARMV7M_IR_FPSCR));
        } else if (armv7m_is_v81(t->c)) {
            return false; /* LTPSIZE is in it, which is the context's */
        } else {
            fput(t, ARMV7M_IR_FPSCR, ANDK(b, G(b, rt), ARMV7M_FPSCR_WRITABLE));
        }
        return true;
    }
    {
        /* A single, or a half of a double; ARMv8.1-M's lanes are the table's. */
        const uint32_t n = 2u * vn + ((cp == 11u) ? (a & 1u) : bit(w1, 7));

        if (l) {
            const uint16_t v = fget(t, n);

            wreg(t, rt, (cp == 9u) ? ANDK(b, v, 0xFFFFu) : v);
        } else {
            fput(t, n, (cp == 9u) ? ANDK(b, G(b, rt), 0xFFFFu) : G(b, rt));
        }
    }
    return true;
}

static bool lower_xfer64(T *t, uint32_t w0, uint32_t w1)
{
    B *const b = t->b;
    const uint32_t rt2 = w0 & 15u;
    const uint32_t rt = (w1 >> 12) & 15u;
    const uint32_t vm = w1 & 15u;
    const uint32_t first = 2u * vm + ((((w1 >> 8) & 15u) == 11u) ? 0u : bit(w1, 5));

    if (!runs(t, w0, w1)) {
        return false;
    }
    if (bit(w0, 4) != 0u) {
        const uint16_t lo = fget(t, first);
        const uint16_t hi = fget(t, first + 1u);

        wreg(t, rt, lo);
        wreg(t, rt2, hi);
    } else {
        fput(t, first, G(b, rt));
        fput(t, first + 1u, G(b, rt2));
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Loads and stores                                                    */
/* ------------------------------------------------------------------ */

/*
 * One or a list, in the interpreter's order: a double loaded in two words has
 * had its first written when the second is refused, and a list nothing.
 */
static bool lower_ldst(T *t, uint32_t w0, uint32_t w1)
{
    B *const b = t->b;
    const bool p = bit(w0, 8) != 0u;
    const bool u = bit(w0, 7) != 0u;
    const bool wb = bit(w0, 5) != 0u;
    const bool load = bit(w0, 4) != 0u;
    const uint32_t cp = (w1 >> 8) & 15u;
    const uint32_t rn = w0 & 15u;
    const uint32_t imm8 = w1 & 0xFFu;
    const bool dbl = cp == 11u;
    const uint32_t first = 2u * ((w1 >> 12) & 15u) + (dbl ? 0u : bit(w0, 6));
    const uint32_t size = (cp == 9u) ? 2u : 4u;
    const uint8_t spec = (uint8_t)(EMU_IR_MEM_AUX(size, 0u) | A7_MEM_ALIGNED);
    const bool one = p && !wb;
    const uint32_t n = one ? (dbl ? 2u : 1u) : imm8;
    uint32_t disp;
    uint16_t base;
    uint16_t at;
    uint16_t vals[32];

    if ((dbl && bit(w0, 6) != 0u) || first + n > 32u || n == 0u) {
        return false;
    }
    if (one) {
        disp = u ? imm8 * size : 0u - imm8 * size;
        if (rn == R_PC) {
            const uint32_t from = ((t->pc + 4u) & ~3u) + disp;

            if (!load) {
                return false;
            }
            for (uint32_t i = 0u; i < n; i++) { /* as lower_ldst's in armv7m_ir.c */
                uint32_t v = 0u;

                if (!armv7m_ir_literal(t->c, from + 4u * i, size, &v)) {
                    return false;
                }
                fput(t, first + i, K(b, v));
            }
            return true;
        }
    } else {
        /* FLDMX and FSTMX, which move a word more than there is. */
        if (cp == 9u || (p == u && wb) || (dbl && (imm8 & 1u) != 0u) || rn == R_PC ||
            (wb && rn == R_SP && (t->ctx & ARMV8M_CTX_LIMIT) != 0u)) {
            return false;
        }
        disp = (p && !u) ? 0u - 4u * n : 0u;
        if (n > 16u) { /* more of the IR than one instruction may be */
            return false;
        }
    }

    base = G(b, rn);
    at = aligned_to(t, base, size);
    if (!load) {
        for (uint32_t i = 0u; i < n; i++) {
            vals[i] = fget(t, first + i);
        }
    }
    const uint16_t pred = it_access(t);

    for (uint32_t i = 0u; i < n; i++) {
        if (!load) {
            (void)emu_ir_mem_if(b, EMU_IR_STORE, spec, at, vals[i], disp + 4u * i, pred);
            continue;
        }
        vals[i] = emu_ir_mem_if(b, EMU_IR_LOAD, spec, at, NOT, disp + 4u * i, pred);
        if (one) {
            fput(t, first + i, vals[i]);
        }
    }
    it_access_done(t);
    if (!one) {
        if (wb) {
            wreg_aligned(t, rn, ADDK(b, base, u ? 4u * n : 0u - 4u * n));
        }
        for (uint32_t i = 0u; load && i < n; i++) {
            fput(t, first + i, vals[i]);
        }
    }
    return true;
}

bool armv7m_ir_fp(T *t)
{
    const uint32_t w0 = t->insn & 0xFFFFu;
    const uint32_t w1 = t->insn >> 16;
    const uint32_t cp = (w1 >> 8) & 15u;

    if ((t->ctx & ARMV7M_CTX_FP) == 0u || cp > 11u ||
        cp < (armv7m_is_v81(t->c) ? 9u : 10u)) {
        return false;
    }
#if ARMV81M_ANY
    if (armv7m_is_v81(t->c) && armv81m_mve_decode((w0 << 16) | w1).row != NULL) {
        return false; /* a lane's move, in an IT block: armv81m_ir.c's elsewhere */
    }
#endif
    if ((w0 & 0xEF00u) == 0xEE00u) {
        return bit(w1, 4) == 0u      ? lower_dp(t, w0, w1)
               : bit(w0, 12) == 0u ? lower_xfer32(t, w0, w1)
                                     : false;
    }
    if ((w0 & 0xFFE0u) == 0xEC40u) {
        return lower_xfer64(t, w0, w1);
    }
    return (w0 & 0xFE00u) == 0xEC00u && ((w0 >> 4) & 0x1Au) != 0u &&
           lower_ldst(t, w0, w1);
}

#endif /* EMU_HAVE_JIT */
