/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv81m_ir.c - what ARMv8.1-M adds, lowered to IR.
 *
 * armv7m_ir.c hands over each instruction armv81m_claims, and gives the
 * interpreter what comes back false: a helper call, after which the block
 * stops if the instruction branched or moved the context (a7_ir_step81).
 *
 * **The state a loop predicates with is the block's context.** LTPSIZE
 * says whether a LE is one at all and how much a LETP takes off lr, so it
 * is known here and not asked at run time (ARMV81M_CTX_LTP), and an
 * instruction that changes it writes the context word beside FPSCR and
 * leaves by a jump, which finds the next block by both.
 */

#include "armv7m_irb.h"

#include "armv81m.h"

#include "emu/emu_jit.h"

#if EMU_HAVE_JIT

#define R_LR 14u

static inline uint32_t bit(uint32_t w, uint32_t n)
{
    return (w >> n) & 1u;
}

static uint32_t ltpsize(const T *t)
{
    return (t->ctx & ARMV81M_CTX_LTP) >> ARMV81M_CTX_LTP_SHIFT;
}

/* ExecuteFPCheck has nothing to do: see the context's FP bit. */
static bool fp_live(const T *t)
{
    return (t->ctx & ARMV81M_CTX_FP) != 0u;
}

/* ------------------------------------------------------------------ */
/* Loops                                                               */
/* ------------------------------------------------------------------ */

/* FPSCR.LTPSIZE = n, and out to `target` in the context that makes. */
static void exit_ltpsize(T *t, uint32_t n, uint32_t target)
{
    B *const b = t->b;

    emu_ir_put(b, R_FPSCR,
               OP(b, EMU_IR_OR, ANDK(b, G(b, R_FPSCR), ~FPS_LTPSIZE_MASK),
                  K(b, n << FPS_LTPSIZE_SHIFT)));
    emu_ir_put(b, R_CTX,
               K(b, (t->ctx & ~ARMV81M_CTX_LTP) | (n << ARMV81M_CTX_LTP_SHIFT)));
    if (!t->counted) {
        retire(t);
    }
    (void)emu_ir_emit(b, EMU_IR_EXIT, EMU_IR_EXIT_JUMP, K(b, target), NOT, 0u, 0u);
    t->ends = true;
}

/*
 * The end of a loop: around again while lr is above `each`, which comes
 * off it. lr is written before the branch as the taken side leaves it and
 * put back after it, so that the side a loop takes has one write.
 */
static void loop_back(T *t, uint32_t each, uint32_t target)
{
    B *const b = t->b;
    const uint16_t n = G(b, R_LR);

    emu_ir_put(b, R_LR, OP(b, EMU_IR_SUB, n, K(b, each)));
    retire(t);
    (void)emu_ir_emit(b, EMU_IR_EXIT_IF, EMU_IR_C_GTU, n, K(b, each), target, 0u);
    emu_ir_put(b, R_LR, n);
}

/* `w0` and `w1` as loops() in armv81m.c reads them, which this follows. */
static bool lower_loop(T *t, uint32_t w0, uint32_t w1)
{
    B *const b = t->b;
    const uint32_t rn = w0 & 15u;
    const uint32_t size = (w0 >> 4) & 3u;
    const bool predicated = bit(w0, 6) == 0u;
    const bool imm = bit(w1, 13) == 0u;
    const uint32_t off = ((w1 & 0x7FEu) << 1) | (bit(w1, 11) << 1);
    const uint32_t next = t->pc + 4u;

    if ((w0 & 0x0780u) != 0u) {
        return true; /* the branch futures */
    }
    if (predicated && rn == 15u) {
        const uint32_t lt = ltpsize(t);

        if (lt > 4u) {
            return false; /* VMSR's: nothing a loop start makes */
        }
        if (!imm) { /* LCTP */
            if (!fp_live(t)) {
                return false;
            }
            exit_ltpsize(t, 4u, next);
        } else if (size == 1u) { /* LETP */
            if (!fp_live(t)) {
                return false;
            }
            loop_back(t, 16u >> lt, next - off);
            if (lt != 4u) {
                exit_ltpsize(t, 4u, next);
            }
        } else if (lt != 4u) {
            return false; /* INVSTATE */
        } else if (size == 0u) { /* LE */
            loop_back(t, 1u, next - off);
        } else { /* the one that loops for ever */
            exit_const(t, next - off);
        }
        return true;
    }
    if (armv7m_sp_or_pc(rn) || (predicated && !fp_live(t))) {
        return false;
    }
    {
        const uint16_t n = G(b, rn);

        if (imm) { /* WLS, WLSTP: no iteration at all */
            retire(t);
            (void)emu_ir_emit(b, EMU_IR_EXIT_IF, EMU_IR_C_EQ, n, K(b, 0u),
                              next + off, 0u);
        }
        if (rn != R_LR) {
            emu_ir_put(b, R_LR, n);
        }
        if (predicated && size != ltpsize(t)) {
            exit_ltpsize(t, size, next);
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* CSEL, CLRM and the long shifts                                      */
/* ------------------------------------------------------------------ */

static bool lower_csel(T *t, uint32_t w0, uint32_t w1)
{
    B *const b = t->b;
    const uint32_t rn = w0 & 15u;
    const uint32_t rm = w1 & 15u;
    const uint32_t op = (w1 >> 12) & 3u;
    const uint32_t rd = (w1 >> 8) & 15u;
    const uint32_t cond = (w1 >> 4) & 15u;
    uint16_t no; /* the value where the condition fails */

    if (armv7m_sp_or_pc(rd) || rn == R_SP || rm == R_SP) {
        return false;
    }
    if (cond >= 14u) { /* always */
        emu_ir_put(b, rd, rn == 15u ? K(b, 0u) : G(b, rn));
        return true;
    }
    if (op == 1u && rn == rm) { /* CSET, CINC: add the opposite condition */
        const uint16_t c = cond01(b, cond ^ 1u);

        emu_ir_put(b, rd, rn == 15u ? c : OP(b, EMU_IR_ADD, G(b, rn), c));
        return true;
    }
    if (op == 2u && rn == 15u && rm == 15u) { /* CSETM */
        emu_ir_put(b, rd,
                   OP(b, EMU_IR_SUB, K(b, 0u), cond01(b, cond ^ 1u)));
        return true;
    }
    t->cond = cond01(b, cond);
    no = rm == 15u ? K(b, 0u) : G(b, rm);
    no = op == 0u   ? no
         : op == 1u ? ADDK(b, no, 1u)
         : op == 2u ? XORK(b, no, 0xFFFFFFFFu)
                    : OP(b, EMU_IR_SUB, K(b, 0u), no);
    emu_ir_put(b, rd, sel(t, rn == 15u ? K(b, 0u) : G(b, rn), no));
    return true;
}

static bool lower_clrm(T *t, uint32_t w1)
{
    if (bit(w1, R_SP) || bit(w1, 15)) {
        return false; /* refused, or the APSR's Q and GE with the rest */
    }
    for (uint32_t i = 0u; i < 15u; i++) {
        if (bit(w1, i)) {
            emu_ir_put(t->b, i, K(t->b, 0u));
        }
    }
    return true;
}

/* A pair of registers shifted by a constant, LSLL, LSRL and ASRL, and the
 * rounding shifts of one. By a register, or saturating: the helper. */
static bool lower_long_shift(T *t, uint32_t w0, uint32_t w1)
{
    B *const b = t->b;
    const uint32_t type = (w1 >> 4) & 3u;
    const uint32_t hi = ((w1 >> 9) & 7u) * 2u + 1u;
    const uint32_t lo = hi == 15u ? w0 & 15u : w0 & 14u;
    uint32_t n = (((w1 >> 12) & 7u) << 2) | ((w1 >> 6) & 3u);
    uint16_t l;
    uint16_t h;

    if ((w1 & 15u) == 13u || armv7m_sp_or_pc(lo) || hi == R_SP || type == 3u) {
        return false;
    }
    n = n == 0u ? 32u : n;
    l = G(b, lo);
    if (hi == 15u) {
        uint16_t v;

        if (type == 0u) {
            return false; /* UQSHL */
        }
        /* URSHR, SRSHR: and one more where the last bit out was set. A
         * signed word rounds to 0 at 32, all of it being sign. */
        v = OP(b, EMU_IR_AND, SHR(b, l, n - 1u), K(b, 1u));
        if (n < 32u) {
            v = OP(b, EMU_IR_ADD, type == 1u ? SHR(b, l, n) : SAR(b, l, n), v);
        } else if (type == 2u) {
            v = K(b, 0u);
        }
        emu_ir_put(b, lo, v);
        return true;
    }
    if (bit(w0, 0) != 0u) {
        return false; /* UQSHLL, URSHRL, SRSHRL */
    }
    h = G(b, hi);
    if (n == 32u) {
        emu_ir_put(b, lo, type == 0u ? K(b, 0u) : h);
        emu_ir_put(b, hi, type == 0u   ? l
                          : type == 1u ? K(b, 0u)
                                       : SAR(b, h, 31u));
        return true;
    }
    if (type == 0u) {
        emu_ir_put(b, lo, SHL(b, l, n));
        emu_ir_put(b, hi, OP(b, EMU_IR_OR, SHL(b, h, n), SHR(b, l, 32u - n)));
    } else {
        emu_ir_put(b, lo, OP(b, EMU_IR_OR, SHR(b, l, n), SHL(b, h, 32u - n)));
        emu_ir_put(b, hi, type == 1u ? SHR(b, h, n) : SAR(b, h, n));
    }
    return true;
}

/* ------------------------------------------------------------------ */

bool armv81m_ir_lower(T *t)
{
    const uint32_t w0 = t->insn & 0xFFFFu;
    const uint32_t w1 = t->insn >> 16;

    if ((w0 & 0xEC00u) == 0xEC00u) {
        return false;
    }
    if ((w0 & 0xF800u) == 0xF000u) {
        if (bit(w1, 11) && (w1 & 0xF000u) == 0xE000u && (w0 & 0x07C0u) == 0u &&
            (w0 & 15u) != 15u) {
            return false; /* VCTP */
        }
        return lower_loop(t, w0, w1);
    }
    if ((w0 & 0xFFDFu) == 0xE89Fu) {
        return lower_clrm(t, w1);
    }
    if (bit(w1, 15) && (w1 & 15u) != 13u) {
        return lower_csel(t, w0, w1);
    }
    /* Which of ORRS's words with a Rm of 13 or 15 are shifts. */
    if ((w1 & 15u) == 13u ? !bit(w1, 4) : !bit(w1, 15)) {
        return lower_long_shift(t, w0, w1);
    }
    return false;
}

#endif /* EMU_HAVE_JIT */
