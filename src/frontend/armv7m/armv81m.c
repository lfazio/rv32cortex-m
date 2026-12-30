/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv81m.c - the scalar instructions ARMv8.1-M adds, and its FPU.
 *
 * Three places of the encoding map: the low-overhead loops and branch
 * futures where ARMv8-M has nothing, the conditional selects and long
 * shifts in ORRS with a stack pointer or a pc for a register, and the
 * whole coprocessor space, which is decoded here -- the vectors by their
 * table (armv81m_mve.c), and what is left as FPv5 with the half and
 * double precision an ARMv7-M or ARMv8-M core here does without.
 *
 * An encoding is decoded before anything of it happens: an UNDEFINED one
 * creates no floating-point context, which a Cortex-M55 can be asked. What
 * the manual leaves open is that core's answer too, an STM32N6's to
 * tests/armv7m-diff/forms81.py: it looks at no should-be bit here, and
 * refuses sp and pc for a register wherever they are not a base, or a
 * zero.
 */

#include "armv81m.h"

#include "armv7m_exc.h"
#if ARMV8M_TZ_ANY
#include "armv8m_tz.h"
#endif

#include <string.h>

typedef armv7m_exc_t X;
#define OK ARMV7M_X_NONE

static inline uint32_t bit(uint32_t w, uint32_t n)
{
    return (w >> n) & 1u;
}

/* ------------------------------------------------------------------ */
/* The floating-point context                                          */
/* ------------------------------------------------------------------ */

/*
 * ExecuteFPCheck: finish a save the last exception deferred, and give a
 * new context the default FPSCR -- all of it, LTPSIZE's 4 included -- and
 * no predication. The unit is known to be on.
 */
static X fp_context(armv7m_cpu_t *c)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_fp_context(c);
    }
#endif
    if ((c->fpccr & FPCCR_LSPACT) != 0u) {
        const X x = armv7m_fp_lazy_save(c);

        if (x != OK) {
            return x;
        }
    }
    if ((c->fpccr & FPCCR_ASPEN) != 0u &&
        (c->control & ARMV7M_CONTROL_FPCA) == 0u) {
        c->fpscr = c->fpdscr;
        c->vpr = 0u;
        c->control |= ARMV7M_CONTROL_FPCA;
    }
    return OK;
}

/* The refusal of a unit that is off: with the Security Extension it may be
 * the other state's to hear. */
static EMU_NOINLINE X unit_off(armv7m_cpu_t *c)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_cp_check(c);
    }
#endif
    (void)c;
    return ARMV7M_X_NOCP;
}

/* Would fp_context find nothing to do? */
static bool fp_live(const armv7m_cpu_t *c)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_fp_live(c);
    }
#endif
    return (c->fpccr & FPCCR_LSPACT) == 0u &&
           ((c->control & ARMV7M_CONTROL_FPCA) != 0u ||
            (c->fpccr & FPCCR_ASPEN) == 0u);
}

/* What a translated block is for beyond ARMv8-M's, ARMV81M_CTX_*. */
uint32_t armv81m_jit_ctx(const armv7m_cpu_t *c)
{
    const bool live = armv7m_fpu_enabled(c) && fp_live(c);

    return (armv81m_ltpsize(c) << ARMV81M_CTX_LTP_SHIFT) |
           ((c->vpr & VPR_MASK) != 0u ? ARMV81M_CTX_VPT : 0u) |
           (live ? ARMV81M_CTX_FP : 0u) |
           ((c->xpsr & ECI_MASK) != 0u ? ARMV7M_CTX_IT : 0u);
}

/* ------------------------------------------------------------------ */
/* Loops                                                               */
/* ------------------------------------------------------------------ */

static uint32_t loop_offset(uint32_t w1)
{
    return ((w1 & 0x7FEu) << 1) | (bit(w1, 11) << 1);
}

/* WLS, DLS and their predicated forms, LE, LETP, LCTP, and the branch
 * futures, which say where a branch will be and may be ignored. */
static X loops(armv7m_cpu_t *c, uint32_t w0, uint32_t w1, uint32_t pc)
{
    const uint32_t rn = w0 & 15u;
    const uint32_t size = (w0 >> 4) & 3u;
    const bool predicated = bit(w0, 6) == 0u;
    const bool imm = bit(w1, 13) == 0u;
    const uint32_t off = loop_offset(w1);

    if ((w0 & 0x0780u) != 0u) {
        return OK; /* BF, BFX, BFL, BFLX, BFCSEL */
    }
    if (predicated && rn == 15u) {
        const uint32_t one = 16u >> armv81m_ltpsize(c);
        X x;

        if (!imm) { /* LCTP */
            if (!armv7m_fpu_enabled(c)) {
                return unit_off(c);
            }
            x = fp_context(c);
            if (x == OK) {
                c->fpscr = (c->fpscr & ~FPS_LTPSIZE_MASK) | (4u << FPS_LTPSIZE_SHIFT);
            }
            return x;
        }
        if (size == 1u) { /* LETP */
            uint32_t each;

            if (!armv7m_fpu_enabled(c)) {
                return unit_off(c);
            }
            x = fp_context(c);
            if (x != OK) {
                return x;
            }
            each = 16u >> armv81m_ltpsize(c);
            if (c->r[ARMV7M_LR] <= each) {
                c->fpscr = (c->fpscr & ~FPS_LTPSIZE_MASK) | (4u << FPS_LTPSIZE_SHIFT);
                return OK;
            }
            c->r[ARMV7M_LR] -= each;
        } else {
            if (one != 1u) {
                return ARMV7M_X_INVSTATE; /* LE at the end of a *LSTP loop */
            }
            if (size == 0u) { /* LE; the other form loops for ever */
                if (c->r[ARMV7M_LR] <= 1u) {
                    return OK;
                }
                c->r[ARMV7M_LR]--;
            }
        }
        c->r[ARMV7M_PC] = pc + 4u - off;
        return OK;
    }

    if (predicated && !armv7m_fpu_enabled(c)) {
        return unit_off(c);
    }
    if (armv7m_sp_or_pc(rn)) {
        return ARMV7M_X_UNDEF;
    }
    {
        const uint32_t count = c->r[rn];

        if (imm && count == 0u) { /* WLS, WLSTP: no iteration at all */
            c->r[ARMV7M_PC] = pc + 4u + off;
            return OK;
        }
        if (predicated) {
            const X x = fp_context(c);

            if (x != OK) {
                return x;
            }
            c->fpscr = (c->fpscr & ~FPS_LTPSIZE_MASK) | (size << FPS_LTPSIZE_SHIFT);
        }
        c->r[ARMV7M_LR] = count;
    }
    return OK;
}

/* ------------------------------------------------------------------ */
/* CSEL, CLRM and the long shifts                                      */
/* ------------------------------------------------------------------ */

static X csel(armv7m_cpu_t *c, uint32_t w0, uint32_t w1)
{
    const uint32_t rn = w0 & 15u;
    const uint32_t rm = w1 & 15u;
    const uint32_t op = (w1 >> 12) & 3u;
    const uint32_t rd = (w1 >> 8) & 15u;
    uint32_t v;

    if (armv7m_sp_or_pc(rd) || rn == ARMV7M_SP) {
        return ARMV7M_X_UNDEF;
    }
    if (armv81m_cond_holds(c, (w1 >> 4) & 15u)) {
        v = rn == 15u ? 0u : c->r[rn];
    } else {
        v = rm == 15u ? 0u : c->r[rm];
        v = op == 0u ? v : op == 1u ? v + 1u : op == 2u ? ~v : 0u - v;
    }
    c->r[rd] = v;
    return OK;
}

static X clrm(armv7m_cpu_t *c, uint32_t w1)
{
    if (bit(w1, ARMV7M_SP)) {
        return ARMV7M_X_UNDEF;
    }
    for (uint32_t i = 0u; i < 15u; i++) {
        if (bit(w1, i)) {
            c->r[i] = 0u;
        }
    }
    if (bit(w1, 15)) {
        c->xpsr &= ~ARMV7M_APSR_MASK;
    }
    return OK;
}

/* A 64-bit value shifted by -128 to 127, left where positive, as the
 * architecture's unbounded integers are and then cut to 64 bits. */
static uint64_t shl64(uint64_t v, int32_t n, bool sgn)
{
    if (n >= 64 || n <= -64) {
        return (n < 0 && sgn && (v >> 63) != 0u) ? ~0ull : 0u;
    }
    if (n >= 0) {
        return v << n;
    }
    return sgn ? (uint64_t)((int64_t)v >> -n) : v >> -n;
}

/* The same, saturated to `bits` unsigned or signed bits, right shifts
 * rounded: v is extended to 64 bits from the width it was read in. */
static uint64_t qshl64(uint64_t v, int32_t n, uint32_t bits, bool sgn, bool *q)
{
    const uint64_t top = sgn ? (1ull << (bits - 1u)) - 1u
                             : ~0ull >> (64u - bits);
    const bool neg = sgn && (v >> 63) != 0u;

    if (n < 0) {
        const uint32_t s = (uint32_t)-n;

        /* Shifted by one less, then the last bit out rounds it up. */
        if (s > 64u) {
            v = 0u;
        } else {
            const uint64_t t = s == 1u ? v : shl64(v, -(int32_t)(s - 1u), sgn);
            const uint64_t h = s == 64u ? (neg ? ~0ull : 0u)
                                        : shl64(v, -(int32_t)s, sgn);

            v = h + (t & 1u);
        }
    } else if (n > 0 && v != 0u) {
        const uint64_t back = shl64(shl64(v, n, sgn), -n, sgn);

        if (n >= 64 || back != v) {
            *q = true;
            return neg ? ~top : top;
        }
        v <<= n;
    }
    if (sgn) {
        const int64_t s = (int64_t)v;

        if (s > (int64_t)top) {
            *q = true;
            return top;
        }
        if (s < -(int64_t)top - 1) {
            *q = true;
            return ~top;
        }
        return v;
    }
    if (v > top) {
        *q = true;
        return top;
    }
    return v;
}

/* The shifts of a pair of registers, and with RdaHi 111 of one. */
static X long_shift(armv7m_cpu_t *c, uint32_t w0, uint32_t w1)
{
    const bool by_reg = (w1 & 15u) == 13u;
    const uint32_t type = (w1 >> 4) & 3u;
    const uint32_t hi = ((w1 >> 9) & 7u) * 2u + 1u;
    const bool one = hi == 15u;
    const bool sat = bit(w0, 0) != 0u;
    const uint32_t lo = one ? w0 & 15u : w0 & 14u;
    const uint32_t rm = (w1 >> 12) & 15u;
    bool q = false;
    uint64_t v;
    int32_t n;

    if (armv7m_sp_or_pc(lo) || hi == ARMV7M_SP ||
        (by_reg && (armv7m_sp_or_pc(rm) || rm == lo || rm == hi))) {
        return ARMV7M_X_UNDEF;
    }

    if (by_reg) {
        n = (int8_t)c->r[rm];
    } else {
        n = (int32_t)((((w1 >> 12) & 7u) << 2) | ((w1 >> 6) & 3u));
        n = n == 0 ? 32 : n;
    }

    if (one) {
        const uint32_t w = c->r[lo];
        const bool sgn = by_reg ? type == 2u : type >= 2u;

        v = sgn ? (uint64_t)(int64_t)(int32_t)w : w;
        if (by_reg) { /* UQRSHL 0, SQRSHR 2 */
            v = qshl64(v, sgn ? -n : n, 32u, sgn, &q);
        } else if (type == 0u || type == 3u) { /* UQSHL, SQSHL */
            v = qshl64(v, n, 32u, sgn, &q);
        } else { /* URSHR, SRSHR */
            bool none = false;

            v = qshl64(v, -n, 64u, sgn, &none);
        }
        c->r[lo] = (uint32_t)v;
    } else {
        v = ((uint64_t)c->r[hi] << 32) | c->r[lo];
        if (!sat && type != 3u) {
            if (by_reg) { /* LSLL 0, ASRL 2 */
                v = shl64(v, type == 2u ? -n : n, type == 2u);
            } else { /* LSLL 0, LSRL 1, ASRL 2 */
                v = shl64(v, type == 0u ? n : -n, type == 2u);
            }
        } else if (by_reg) { /* UQRSHLL 0, SQRSHRL 2; to 48 bits or 64 */
            const bool sgn = type == 2u;

            v = qshl64(v, sgn ? -n : n, bit(w1, 7) ? 48u : 64u, sgn, &q);
        } else if (type == 0u || type == 3u) { /* UQSHLL, SQSHLL */
            v = qshl64(v, n, 64u, type == 3u, &q);
        } else { /* URSHRL, SRSHRL */
            v = qshl64(v, -n, 64u, type == 2u, &q);
        }
        c->r[lo] = (uint32_t)v;
        c->r[hi] = (uint32_t)(v >> 32);
    }
    if (q) {
        c->xpsr |= ARMV7M_Q;
    }
    return OK;
}

/* Which of ORRS's words with a Rm of 13 or 15 are shifts. */
static bool is_long_shift(uint32_t w1)
{
    return (w1 & 15u) == 13u ? !bit(w1, 4) : !bit(w1, 15);
}

/* ------------------------------------------------------------------ */
/* FPv5 in three widths: data processing                               */
/* ------------------------------------------------------------------ */

static uint64_t fr(const armv7m_cpu_t *c, uint32_t fmt, uint32_t r)
{
    if (fmt == FMT_D) {
        return ((uint64_t)c->s[r + 1u] << 32) | c->s[r];
    }
    return fmt == FMT_H ? c->s[r] & 0xFFFFu : c->s[r];
}

/* A half's result clears the register's other half. */
static void fw(armv7m_cpu_t *c, uint32_t fmt, uint32_t r, uint64_t v)
{
    c->s[r] = (uint32_t)v;
    if (fmt == FMT_D) {
        c->s[r + 1u] = (uint32_t)(v >> 32);
    }
}

/* Vx:X as a register of `fmt`: its first word in s[], or 32 for a double
 * this unit's sixteen do not have. */
static uint32_t fnum(uint32_t fmt, uint32_t v, uint32_t b)
{
    if (fmt == FMT_D) {
        return b != 0u ? 32u : 2u * v;
    }
    return (v << 1) | b;
}

static X fp_dp(armv7m_cpu_t *c, uint32_t w0, uint32_t w1)
{
    const bool t = bit(w0, 12) != 0u;
    const uint32_t fmt = (w1 >> 8) & 3u;
    const uint32_t opc2 = w0 & 15u;
    const uint32_t opc3 = (w1 >> 6) & 3u;
    const bool op = (opc3 & 1u) != 0u;
    const uint32_t o1 = (bit(w0, 7) << 2) | ((w0 >> 4) & 3u);
    const uint32_t vd = (w1 >> 12) & 15u;
    const uint32_t vm = w1 & 15u;
    const uint32_t d = fnum(fmt, vd, bit(w0, 6));
    const uint32_t n = fnum(fmt, opc2, bit(w1, 7));
    const uint32_t m = fnum(fmt, vm, bit(w1, 5));
    const uint32_t sd = (vd << 1) | bit(w0, 6); /* where one is a single */
    const uint32_t sm = (vm << 1) | bit(w1, 5);
    const uint64_t sign = fpx_sign(fmt);
    static const uint8_t k_rm[4] = {FPR_RA, FPR_RN, FPR_RP, FPR_RM};
    uint32_t *const fs = &c->fpscr;
    uint64_t v;
    X x;

    if (fmt == 0u) {
        return ARMV7M_X_UNDEF;
    }
#define CONTEXT()                                                              \
    do {                                                                       \
        x = fp_context(c);                                                     \
        if (x != OK) {                                                         \
            return x;                                                          \
        }                                                                      \
    } while (0)

    if (o1 != 7u) { /* three registers, but for what `t` leaves out */
        if (d == 32u || n == 32u || m == 32u) {
            return ARMV7M_X_UNDEF;
        }
        if (t) {
            if ((o1 & 4u) == 0u) { /* VSEL: eq, vs, ge, gt */
                static const uint8_t k_cc[4] = {0u, 6u, 10u, 12u};

                if (op) {
                    return ARMV7M_X_UNDEF;
                }
                CONTEXT();
                fw(c, fmt, d, fr(c, fmt, armv81m_cond_holds(c, k_cc[o1]) ? n : m));
                return OK;
            }
            if (o1 != 4u) {
                return ARMV7M_X_UNDEF;
            }
            CONTEXT(); /* VMAXNM, VMINNM */
            fw(c, fmt, d, fpx_maxmin(fs, fmt, fr(c, fmt, n), fr(c, fmt, m), !op));
            return OK;
        }
        if (o1 == 4u && op) {
            return ARMV7M_X_UNDEF;
        }
        CONTEXT();
        {
            const uint64_t a = fr(c, fmt, n);
            const uint64_t b = fr(c, fmt, m);
            const uint64_t z = fr(c, fmt, d);

            switch (o1) {
            case 0u: /* VMLA, VMLS: rounded twice */
                v = fpx_binop(fs, fmt, FPX_MUL, a, b);
                v = fpx_binop(fs, fmt, FPX_ADD, z, op ? v ^ sign : v);
                break;
            case 1u: /* VNMLA, VNMLS */
                v = fpx_binop(fs, fmt, FPX_MUL, a, b);
                v = fpx_binop(fs, fmt, FPX_ADD, z ^ sign, op ? v ^ sign : v);
                break;
            case 2u: /* VMUL, VNMUL */
                v = fpx_binop(fs, fmt, FPX_MUL, a, b);
                v = op ? v ^ sign : v;
                break;
            case 3u:
                v = fpx_binop(fs, fmt, op ? FPX_SUB : FPX_ADD, a, b);
                break;
            case 4u:
                v = fpx_binop(fs, fmt, FPX_DIV, a, b);
                break;
            case 5u: /* VFNMA, VFNMS */
                v = fpx_muladd(fs, fmt, z ^ sign, op ? a ^ sign : a, b);
                break;
            default: /* VFMA, VFMS */
                v = fpx_muladd(fs, fmt, z, op ? a ^ sign : a, b);
                break;
            }
            fw(c, fmt, d, v);
        }
        return OK;
    }

    /* One operand, or none: chosen by opc2 and opc3. */
    if (t) {
        if (!op) {
            return ARMV7M_X_UNDEF;
        }
        if ((opc2 & 0xCu) == 0x8u && (opc3 & 2u) == 0u) { /* VRINTA..M */
            if (d == 32u || m == 32u) {
                return ARMV7M_X_UNDEF;
            }
            CONTEXT();
            fw(c, fmt, d,
               fpx_round_int(fs, fmt, fr(c, fmt, m), k_rm[opc2 & 3u], false));
            return OK;
        }
        if ((opc2 & 0xCu) == 0xCu) { /* VCVTA..M */
            if (m == 32u) {
                return ARMV7M_X_UNDEF;
            }
            CONTEXT();
            c->s[sd] = fpx_to_fixed(fs, fmt, fr(c, fmt, m), 32u, 0u,
                                    (opc3 & 2u) == 0u, k_rm[opc2 & 3u]);
            return OK;
        }
        if (opc2 == 0u && fmt == FMT_S) { /* VMOVX, VINS */
            const uint32_t from = c->s[sm];

            CONTEXT();
            c->s[sd] = (opc3 & 2u) != 0u ? (c->s[sd] & 0xFFFFu) | (from << 16)
                                         : from >> 16;
            return OK;
        }
        return ARMV7M_X_UNDEF;
    }
    if (!op) { /* VMOV (immediate) */
        if (d == 32u) {
            return ARMV7M_X_UNDEF;
        }
        CONTEXT();
        fw(c, fmt, d, fpx_expand_imm(fmt, (opc2 << 4) | vm));
        return OK;
    }
    switch (opc2) {
    case 0x0u: /* VMOV (register), VABS */
        if (d == 32u || m == 32u || (opc3 == 1u && fmt == FMT_H)) {
            return ARMV7M_X_UNDEF;
        }
        CONTEXT();
        v = fr(c, fmt, m);
        fw(c, fmt, d, opc3 == 3u ? v & ~sign : v);
        return OK;
    case 0x1u: /* VNEG, VSQRT */
        if (d == 32u || m == 32u) {
            return ARMV7M_X_UNDEF;
        }
        CONTEXT();
        v = fr(c, fmt, m);
        fw(c, fmt, d, opc3 == 3u ? fpx_sqrt(fs, fmt, v) : v ^ sign);
        return OK;
    case 0x2u: { /* VCVTB, VCVTT: from half */
        const uint32_t sh = 16u * bit(w1, 7);

        if (fmt == FMT_H || d == 32u) {
            return ARMV7M_X_UNDEF;
        }
        CONTEXT();
        fw(c, fmt, d, fpx_convert(fs, fmt, FMT_H, (c->s[sm] >> sh) & 0xFFFFu));
        return OK;
    }
    case 0x3u: { /* ...and to half */
        const uint32_t sh = 16u * bit(w1, 7);

        if (fmt == FMT_H || m == 32u) {
            return ARMV7M_X_UNDEF;
        }
        CONTEXT();
        v = fpx_convert(fs, FMT_H, fmt, fr(c, fmt, m));
        c->s[sd] = (c->s[sd] & ~(0xFFFFu << sh)) | ((uint32_t)v << sh);
        return OK;
    }
    case 0x4u: /* VCMP, VCMPE */
    case 0x5u: /* ...with zero */
        if (d == 32u || (opc2 == 4u && m == 32u)) {
            return ARMV7M_X_UNDEF;
        }
        CONTEXT();
        {
            const uint32_t f = fpx_compare(fs, fmt, fr(c, fmt, d),
                                           opc2 == 5u ? 0u : fr(c, fmt, m),
                                           bit(w1, 7) != 0u);

            *fs = (*fs & ~FPS_NZCV) | (f << 28);
        }
        return OK;
    case 0x6u: /* VRINTR, VRINTZ */
        if (d == 32u || m == 32u) {
            return ARMV7M_X_UNDEF;
        }
        CONTEXT();
        fw(c, fmt, d,
           fpx_round_int(fs, fmt, fr(c, fmt, m),
                         bit(w1, 7) ? (uint32_t)FPR_RZ : fpx_rmode(*fs), false));
        return OK;
    case 0x7u:
        if (opc3 == 3u) { /* VCVT, single and double */
            if (fmt == FMT_H || (fmt == FMT_D && m == 32u) ||
                (fmt == FMT_S && bit(w0, 6))) {
                return ARMV7M_X_UNDEF;
            }
            CONTEXT();
            if (fmt == FMT_D) {
                c->s[sd] = (uint32_t)fpx_convert(fs, FMT_S, FMT_D, fr(c, FMT_D, m));
            } else {
                fw(c, FMT_D, 2u * vd, fpx_convert(fs, FMT_D, FMT_S, c->s[sm]));
            }
            return OK;
        }
        if (d == 32u || m == 32u) {
            return ARMV7M_X_UNDEF;
        }
        CONTEXT(); /* VRINTX */
        fw(c, fmt, d, fpx_round_int(fs, fmt, fr(c, fmt, m), fpx_rmode(*fs), true));
        return OK;
    case 0x8u: /* VCVT from an integer */
        if (d == 32u) {
            return ARMV7M_X_UNDEF;
        }
        CONTEXT();
        fw(c, fmt, d,
           fpx_from_fixed(fs, fmt, c->s[sm], 32u, 0u, !bit(w1, 7), fpx_rmode(*fs)));
        return OK;
    case 0xAu:
    case 0xBu:
    case 0xEu:
    case 0xFu: { /* VCVT, fixed point, in place */
        const bool uns = (opc2 & 1u) != 0u;
        const uint32_t size = bit(w1, 7) ? 32u : 16u;
        /* Less than none of a halfword's bits, where the manual has no
         * answer: a Cortex-M55 carries on down. */
        const int32_t fbits = (int32_t)size - (int32_t)((vm << 1) | bit(w1, 5));

        if (d == 32u) {
            return ARMV7M_X_UNDEF;
        }
        CONTEXT();
        if ((opc2 & 4u) != 0u) {
            uint32_t r = fpx_to_fixed(fs, fmt, fr(c, fmt, d), size, fbits, uns,
                                      FPR_RZ);

            if (size == 16u && !uns) {
                r = (uint32_t)(int32_t)(int16_t)r;
            }
            c->s[d] = r;
            if (fmt == FMT_D) {
                c->s[d + 1u] = !uns && (r >> 31) != 0u ? ~0u : 0u;
            }
        } else {
            fw(c, fmt, d,
               fpx_from_fixed(fs, fmt, c->s[d], size, fbits, uns, FPR_RN));
        }
        return OK;
    }
    case 0xCu:
    case 0xDu: /* VCVT, VCVTR to an integer */
        if (m == 32u) {
            return ARMV7M_X_UNDEF;
        }
        CONTEXT();
        c->s[sd] = fpx_to_fixed(fs, fmt, fr(c, fmt, m), 32u, 0u,
                                (opc2 & 1u) == 0u,
                                bit(w1, 7) ? (uint32_t)FPR_RZ : fpx_rmode(*fs));
        return OK;
    default:
        return ARMV7M_X_UNDEF;
    }
}

/* ------------------------------------------------------------------ */
/* Transfers, loads and stores                                         */
/* ------------------------------------------------------------------ */

/* FPSCR, and the views of it and of VPR that VMRS, VMSR and the loads and
 * stores of system registers name. */
enum {
    SR_FPSCR = 1,
    SR_NZCVQC = 2,
    SR_VPR = 12,
    SR_P0 = 13,
    SR_FPCXT_NS = 14,
    SR_FPCXT_S = 15
};

static bool sysreg_known(uint32_t r)
{
    return r == SR_FPSCR || r == SR_NZCVQC || r == SR_VPR || r == SR_P0;
}

static uint32_t sysreg_read(const armv7m_cpu_t *c, uint32_t r)
{
    switch (r) {
    case SR_FPSCR:
        return c->fpscr;
    case SR_NZCVQC:
        return c->fpscr & (FPS_NZCV | FPS_QC);
    case SR_VPR:
        return armv7m_privileged(c) ? c->vpr : 0u;
    default:
        return c->vpr & VPR_P0;
    }
}

static void sysreg_write(armv7m_cpu_t *c, uint32_t r, uint32_t v)
{
    switch (r) {
    case SR_FPSCR:
        c->fpscr = v & ARMV81M_FPSCR_WRITABLE;
        break;
    case SR_NZCVQC:
        c->fpscr = (c->fpscr & ~(FPS_NZCV | FPS_QC)) | (v & (FPS_NZCV | FPS_QC));
        break;
    case SR_VPR:
        if (armv7m_privileged(c)) {
            c->vpr = v & 0x00FFFFFFu;
        }
        break;
    default:
        c->vpr = (c->vpr & ~VPR_P0) | (v & VPR_P0);
        break;
    }
}

/* VMOV between the two register files, VMRS, VMSR: 1110 1110 ... 1. */
static X fp_xfer32(armv7m_cpu_t *c, uint32_t w0, uint32_t w1)
{
    const uint32_t a = (w0 >> 5) & 7u;
    const bool l = bit(w0, 4) != 0u;
    const uint32_t cp = (w1 >> 8) & 15u;
    const uint32_t rt = (w1 >> 12) & 15u;
    const uint32_t vn = w0 & 15u;
    X x;

    if ((cp == 9u || cp == 10u) && a == 0u) { /* VMOV Rt, Sn; .F16 */
        const uint32_t sn = (vn << 1) | bit(w1, 7);
        const uint32_t keep = cp == 9u ? 0xFFFFu : 0xFFFFFFFFu;

        if (armv7m_sp_or_pc(rt)) {
            return ARMV7M_X_UNDEF;
        }
        CONTEXT();
        if (l) {
            c->r[rt] = c->s[sn] & keep;
        } else {
            c->s[sn] = c->r[rt] & keep;
        }
        return OK;
    }
    if (cp == 10u && a == 7u) { /* VMRS, VMSR */
        if (!sysreg_known(vn) || rt == ARMV7M_SP ||
            (rt == ARMV7M_PC && (!l || vn != SR_FPSCR))) {
            return ARMV7M_X_UNDEF;
        }
        CONTEXT();
        if (!l) {
            sysreg_write(c, vn, c->r[rt]);
        } else if (rt == ARMV7M_PC) {
            c->xpsr = (c->xpsr & ~FPS_NZCV) | (c->fpscr & FPS_NZCV);
        } else {
            c->r[rt] = sysreg_read(c, vn);
        }
        return OK;
    }
    return ARMV7M_X_UNDEF; /* cp 11's lanes are the table's */
}

/* Two general registers and two singles or a double. */
static X fp_xfer64(armv7m_cpu_t *c, uint32_t w0, uint32_t w1)
{
    const bool l = bit(w0, 4) != 0u;
    const uint32_t rt2 = w0 & 15u;
    const uint32_t rt = (w1 >> 12) & 15u;
    const uint32_t cp = (w1 >> 8) & 15u;
    const uint32_t first = cp == 11u ? 2u * ((bit(w1, 5) << 4) | (w1 & 15u))
                                     : ((w1 & 15u) << 1) | bit(w1, 5);
    X x;

    if ((cp != 10u && cp != 11u) || (w1 & 0xD0u) != 0x10u || first > 30u ||
        (l && rt == rt2) || armv7m_sp_or_pc(rt) || armv7m_sp_or_pc(rt2)) {
        return ARMV7M_X_UNDEF;
    }
    CONTEXT();
    if (l) {
        c->r[rt] = c->s[first];
        c->r[rt2] = c->s[first + 1u];
    } else {
        c->s[first] = c->r[rt];
        c->s[first + 1u] = c->r[rt2];
    }
    return OK;
}

/* One access that must be aligned, as every one of this space is. */
static X aligned(armv7m_cpu_t *c, uint32_t addr, uint32_t size, bool load,
                 uint32_t *v)
{
    if ((addr & (size - 1u)) != 0u) {
        return ARMV7M_X_UNALIGNED;
    }
    return load ? armv7m_mem_read(c, addr, size, false, v)
                : armv7m_mem_write(c, addr, size, false, *v);
}

/* VLDR and VSTR of a system register. */
static X sysreg_ldst(armv7m_cpu_t *c, uint32_t w0, uint32_t w1)
{
    const uint32_t r = (bit(w0, 6) << 3) | (w1 >> 13);
    const bool load = bit(w0, 4) != 0u;
    const uint32_t rn = w0 & 15u;
    const uint32_t imm = (w1 & 0x7Fu) << 2;
    const uint32_t moved = bit(w0, 7) ? c->r[rn] + imm : c->r[rn] - imm;
    uint32_t v;
    X x;

    if (!sysreg_known(r) || rn == ARMV7M_PC) {
        return ARMV7M_X_UNDEF; /* FPCXT_* are the Secure state's */
    }
    CONTEXT();
    if (rn == ARMV7M_SP && bit(w0, 5) && armv8m_sp_refused(c, moved)) {
        return ARMV7M_X_STKOF;
    }
    v = load ? 0u : sysreg_read(c, r);
    x = aligned(c, bit(w0, 8) ? moved : c->r[rn], 4u, load, &v);
    if (x != OK) {
        return x;
    }
    if (load) {
        sysreg_write(c, r, v);
    }
    if (bit(w0, 5)) {
        c->r[rn] = moved;
    }
    return OK;
}

static X fp_ldst(armv7m_cpu_t *c, uint32_t w0, uint32_t w1, uint32_t pc)
{
    const bool p = bit(w0, 8) != 0u;
    const bool u = bit(w0, 7) != 0u;
    const bool wb = bit(w0, 5) != 0u;
    const bool load = bit(w0, 4) != 0u;
    const uint32_t fmt = (w1 >> 8) & 3u;
    const uint32_t rn = w0 & 15u;
    const uint32_t imm8 = w1 & 0xFFu;
    const uint32_t dbit = bit(w0, 6);
    const uint32_t vd = (w1 >> 12) & 15u;
    const uint32_t first =
        fmt == FMT_D ? 2u * ((dbit << 4) | vd) : (vd << 1) | dbit;
    X x;

    if (fmt == 0u) {
        return ARMV7M_X_UNDEF;
    }
    if (p && !wb) { /* VLDR, VSTR */
        const uint32_t base = rn == ARMV7M_PC ? (pc + 4u) & ~3u : c->r[rn];
        const uint32_t off = fmt == FMT_H ? imm8 * 2u : imm8 * 4u;
        const uint32_t addr = u ? base + off : base - off;
        const uint32_t n = fmt == FMT_D ? 2u : 1u;

        if (first + n > 32u || (!load && rn == ARMV7M_PC)) {
            return ARMV7M_X_UNDEF;
        }
        CONTEXT();
        for (uint32_t i = 0u; i < n; i++) {
            uint32_t v = c->s[first + i];

            x = aligned(c, addr + 4u * i, fmt == FMT_H ? 2u : 4u, load, &v);
            if (x != OK) {
                return x;
            }
            if (load) {
                c->s[first + i] = v;
            }
        }
        return OK;
    }
    {
        /* VLDM, VSTM, VPUSH, VPOP: imm8 words, and as many registers as
         * there are of them. An odd count of doubles is FLDMX's. A list
         * longer than the registers is UNPREDICTABLE: a Cortex-M55 moves
         * those there are, and the base by the low six bits of its length. */
        const bool dbl = fmt == FMT_D;
        const uint32_t base = c->r[rn];
        const uint32_t len = (imm8 & 63u) * 4u;
        const uint32_t end = u ? base + len : base - len;
        uint32_t n = imm8 & (dbl ? 0xFEu : 0xFFu);
        uint32_t addr = (p && !u) ? base - len : base;
        uint32_t vals[32];

        if (fmt == FMT_H || (p == u && wb) || rn == ARMV7M_PC) {
            return ARMV7M_X_UNDEF;
        }
        if (first + n > 32u) {
            n = first >= 32u ? 0u : 32u - first;
        }
        CONTEXT();
        if (rn == ARMV7M_SP && wb &&
            (armv8m_sp_refused(c, end) || (load && armv8m_sp_refused(c, addr)))) {
            return ARMV7M_X_STKOF;
        }
        for (uint32_t i = 0u; i < n; i++) {
            vals[i] = c->s[first + i];
            x = aligned(c, addr + 4u * i, 4u, load, &vals[i]);
            if (x != OK) {
                return x;
            }
        }
        if (wb) {
            c->r[rn] = end;
        }
        for (uint32_t i = 0u; load && i < n; i++) { /* first is past them where n is 0 */
            c->s[first + i] = vals[i];
        }
        return OK;
    }
}

/* ------------------------------------------------------------------ */
/* Dispatch                                                            */
/* ------------------------------------------------------------------ */

/*
 * The encodings only the Secure state has: VLLDM and VLSTM, VSCCLRM, and
 * FPCXT_S and FPCXT_NS in VMRS, VMSR, VLDR and VSTR. UNDEFINED anywhere
 * else with the unit off too, where their neighbours are NOCP -- the bits
 * that do not matter are the M55's, each asked alone (sys81.h
 * `v81-near-fp-off`).
 */
enum { NOT_SECURE_ONLY, IS_VLSTM, IS_VSCCLRM, IS_FPCXT_MOVE, IS_FPCXT_MEM };

static EMU_NOINLINE int secure_only(uint32_t w0, uint32_t w1)
{
    if ((w0 & 0xFFA0u) == 0xEC20u && (w1 & 0x0F00u) == 0x0A00u) {
        return IS_VLSTM; /* and VLLDM */
    }
    if ((w0 & 0xFFBFu) == 0xEC9Fu && (w1 & 0x0E00u) == 0x0A00u &&
        (w1 & 0x0101u) != 0x0101u) {
        return IS_VSCCLRM;
    }
    if ((w0 & 0xFFEEu) == 0xEEEEu && (w1 & 0x0F10u) == 0x0A10u) {
        return IS_FPCXT_MOVE;
    }
    if ((w0 & 0xFE40u) == 0xEC40u && (w0 & 0x0120u) != 0u &&
        (w1 & 0xDF80u) == 0xCF80u) {
        return IS_FPCXT_MEM;
    }
    return NOT_SECURE_ONLY;
}

#if ARMV8M_TZ_ANY
/*
 * VSCCLRM: VPR, and the registers of the list there are, zero -- if the
 * Secure state has a context, or software looks after them all. The rest of
 * the time what they hold is not Secure, and there is nothing to do.
 */
static X vscclrm(armv7m_cpu_t *c, uint32_t w0, uint32_t w1)
{
    const bool dbl = bit(w1, 8) != 0u;
    const uint32_t vd = (w1 >> 12) & 15u;
    const uint32_t first =
        dbl ? 2u * ((bit(w0, 6) << 4) | vd) : (vd << 1) | bit(w0, 6);
    const uint32_t n = w1 & 0xFFu;
    X x;

    if ((c->fpccr & FPCCR_ASPEN) != 0u &&
        (c->control & ARMV8M_CONTROL_SFPA) == 0u) {
        return OK;
    }
    x = tz_fp_check(c);
    if (x != OK) {
        return x;
    }
    for (uint32_t i = first; i < first + n && i < 32u; i++) {
        c->s[i] = 0u;
    }
    c->vpr = 0u;
    return OK;
}

/*
 * FPCXT_S and FPCXT_NS: FPSCR and SFPA in one word, for a gate to put aside
 * and take back. **Reading the first ends the Secure context**, and leaves
 * FPSCR as the Non-secure state's default; reading the second does that much
 * only where the context is not Secure. Where the Non-secure state has no
 * context at all, FPCXT_NS is its FPDSCR to a read and nothing to a write,
 * and the unit is not asked for: `live` says which.
 */
static X fpcxt_begin(armv7m_cpu_t *c, uint32_t r, bool *live)
{
    X x;

    *live = r == SR_FPCXT_S || (c->control & ARMV7M_CONTROL_FPCA) != 0u ||
            (c->o.fpccr & FPCCR_ASPEN) == 0u;
    if (!*live) {
        return OK;
    }
    x = tz_cp_check(c);
    if (x != OK) {
        return x;
    }
    return r == SR_FPCXT_S ? tz_fp_context(c) : tz_fp_preserve(c);
}

static uint32_t fpcxt_read(const armv7m_cpu_t *c, bool live)
{
    return live ? (c->fpscr & 0x0FFFFFFFu) |
                      ((c->control & ARMV8M_CONTROL_SFPA) ? 1u << 31 : 0u)
                : c->o.fpdscr & 0x0FFFFFFFu;
}

/* Once it has been put somewhere. */
static void fpcxt_was_read(armv7m_cpu_t *c, uint32_t r, bool live)
{
    if (r == SR_FPCXT_S) {
        c->fpscr = c->o.fpdscr;
        c->control &= ~ARMV8M_CONTROL_SFPA;
    } else if (live && (c->control & ARMV8M_CONTROL_SFPA) == 0u) {
        c->fpscr = c->o.fpdscr;
    }
}

static void fpcxt_write(armv7m_cpu_t *c, uint32_t v)
{
    c->control = (c->control & ~ARMV8M_CONTROL_SFPA) |
                 ((v >> 31) != 0u ? ARMV8M_CONTROL_SFPA : 0u);
    c->fpscr = v & 0x0FFFFFFFu & ARMV81M_FPSCR_WRITABLE;
}

/* VMRS and VMSR of them. */
static X fpcxt_move(armv7m_cpu_t *c, uint32_t w0, uint32_t w1)
{
    const uint32_t r = w0 & 15u;
    const uint32_t rt = (w1 >> 12) & 15u;
    bool live;
    X x;

    if (armv7m_sp_or_pc(rt)) {
        return ARMV7M_X_UNDEF;
    }
    x = fpcxt_begin(c, r, &live);
    if (x != OK) {
        return x;
    }
    if (bit(w0, 4) != 0u) {
        c->r[rt] = fpcxt_read(c, live);
        fpcxt_was_read(c, r, live);
    } else if (live) {
        fpcxt_write(c, c->r[rt]);
    }
    return OK;
}

/* VLDR and VSTR of them, as sysreg_ldst. */
static X fpcxt_mem(armv7m_cpu_t *c, uint32_t w0, uint32_t w1)
{
    const uint32_t r = 8u | (w1 >> 13);
    const bool load = bit(w0, 4) != 0u;
    const uint32_t rn = w0 & 15u;
    const uint32_t imm = (w1 & 0x7Fu) << 2;
    const uint32_t moved = bit(w0, 7) ? c->r[rn] + imm : c->r[rn] - imm;
    bool live;
    X x;

    if (rn == ARMV7M_PC) {
        return ARMV7M_X_UNDEF;
    }
    x = fpcxt_begin(c, r, &live);
    if (x != OK) {
        return x;
    }
    if (rn == ARMV7M_SP && bit(w0, 5) && armv8m_sp_refused(c, moved)) {
        return ARMV7M_X_STKOF;
    }
    if (!load || live) {
        uint32_t v = load ? 0u : fpcxt_read(c, live);

        x = aligned(c, bit(w0, 8) ? moved : c->r[rn], 4u, load, &v);
        if (x != OK) {
            return x;
        }
        if (load) {
            fpcxt_write(c, v);
        } else {
            fpcxt_was_read(c, r, live);
        }
    }
    if (bit(w0, 5)) {
        c->r[rn] = moved;
    }
    return OK;
}

static EMU_NOINLINE X secure_exec(armv7m_cpu_t *c, int which, uint32_t w0,
                                  uint32_t w1)
{
    X x = ARMV7M_X_UNDEF;

    switch (which) {
    case IS_VLSTM:
        (void)tz_vlldm_vlstm(c, (uint16_t)w0, (uint16_t)w1, &x);
        return x;
    case IS_VSCCLRM:
        return vscclrm(c, w0, w1);
    case IS_FPCXT_MOVE:
        return fpcxt_move(c, w0, w1);
    default:
        return fpcxt_mem(c, w0, w1);
    }
}
#endif

static X coprocessor(armv7m_cpu_t *c, uint32_t w0, uint32_t w1, uint32_t pc)
{
    const uint32_t w = (w0 << 16) | w1;
    uint32_t cp = (w1 >> 8) & 15u;
    mve_insn_t d;

    /* What belongs to the FP unit's coprocessor: its own two numbers, the
     * four ARMv8.1-M took, and the whole Advanced SIMD space. */
    if ((w0 & 0x0F00u) == 0x0F00u || cp == 8u || cp == 9u || cp == 11u ||
        cp >= 14u) {
        cp = 10u;
    }
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c) && c->secure) {
        const int which = secure_only(w0, w1);

        if (which != NOT_SECURE_ONLY) {
            return secure_exec(c, which, w0, w1);
        }
    }
#endif
    if (cp != 10u || !armv7m_fpu_enabled(c)) {
        return secure_only(w0, w1) != NOT_SECURE_ONLY ? ARMV7M_X_UNDEF
               : cp != 10u                            ? ARMV7M_X_NOCP
                                                      : unit_off(c);
    }

    d = armv81m_mve_decode(w);
    if (d.row != NULL) {
        const X x = d.refused ? ARMV7M_X_UNDEF : fp_context(c);

        return x != OK ? x : armv81m_mve_exec(c, w, d);
    }
    if ((w1 & 0x1F80u) == 0x0F80u && (w0 & 0x0E00u) == 0x0C00u &&
        (w0 & 0x0120u) != 0u) {
        return sysreg_ldst(c, w0, w1);
    }
    cp = (w1 >> 8) & 15u;
    if (cp < 9u || cp > 11u) {
        return ARMV7M_X_UNDEF;
    }
    if ((w0 & 0xEF00u) == 0xEE00u) {
        if (bit(w1, 4) == 0u) {
            return fp_dp(c, w0, w1);
        }
        return bit(w0, 12) ? ARMV7M_X_UNDEF : fp_xfer32(c, w0, w1);
    }
    if ((w0 & 0xFFE0u) == 0xEC40u) {
        return fp_xfer64(c, w0, w1);
    }
    if ((w0 & 0xFE00u) == 0xEC00u && ((w0 >> 4) & 0x1Au) != 0u) {
        return fp_ldst(c, w0, w1, pc);
    }
    return ARMV7M_X_UNDEF;
}

/*
 * Asked of the N6's, 740 words of it (in-it.py): the vectors but for the moves between
 * one and the general registers, half-precision's arithmetic, what a unit of FPv5 has
 * that is never conditional, CSEL and its like, the loops' two ends and VCTP, and CSDB. What
 * may be there is what looks at the coprocessor's space no further than a move or a load
 * does, the shifts of 64 bits, CLRM and VSCCLRM. A Cortex-M33 refuses none.
 */
EMU_NOINLINE bool armv81m_not_in_it(uint32_t w0, uint32_t w1)
{
    if (!armv81m_claims(w0, w1)) {
        return w0 == 0xF3AFu && w1 == 0x8014u; /* CSDB */
    }
    if ((w0 & 0xF800u) == 0xF000u) {
        /* A branch future, which has a boff, and LCTP are not refused. */
        return (w0 & 0x0780u) == 0u && (w0 != 0xF00Fu || w1 != 0xE001u);
    }
    if ((w0 & 0xFFF0u) == 0xEA50u) {
        return (w1 & 0xC000u) == 0x8000u;
    }
    if ((w0 & 0xEF00u) == 0xEE00u && (w1 & 0x0F00u) == 0x0900u) {
        return true;
    }
    if ((w0 & 0xFF00u) == 0xFE00u && (w1 & 0x0E00u) == 0x0A00u) {
        return true;
    }
    const mve_insn_t d = armv81m_mve_decode(w0 << 16 | w1);

    return d.row != NULL && d.row->op != MVE_VMOVGQ && d.row->op != MVE_VMOVQG &&
           d.row->op != MVE_VMOVRR && d.row->op != MVE_VMOVQQ;
}

/* The MVE instructions that are done a beat at a time: all of them but
 * the moves between a lane and a general register. */
static bool beatwise(uint32_t w)
{
    const mve_insn_t d = armv81m_mve_decode(w);

    return d.row != NULL && d.row->op != MVE_VMOVGQ &&
           d.row->op != MVE_VMOVQG;
}

EMU_NOINLINE bool armv81m_continues(const armv7m_cpu_t *c, uint16_t w0,
                                    uint16_t w1, uint32_t len)
{
    const uint32_t eci = (c->xpsr >> ECI_SHIFT) & 15u;

    if (len == 2u) { /* LDM, STM, PUSH, POP; BKPT is always allowed */
        return (w0 & 0xF000u) == 0xC000u || (w0 & 0xF600u) == 0xB400u ||
               (w0 & 0xFF00u) == 0xBE00u;
    }
    if ((w0 & 0xFE40u) == 0xE800u) { /* the wide ones, and CLRM */
        return true;
    }
    if ((w0 & 0xFE00u) == 0xEC00u && ((w1 >> 8) & 15u) >= 10u &&
        ((w1 >> 8) & 15u) <= 11u && (w0 & 0x0120u) != 0x0100u) {
        return true; /* VLDM, VSTM */
    }
    if (eci != ECI_A0 && eci != ECI_A0A1 && eci != ECI_A0A1A2 &&
        eci != ECI_A0A1A2B0) {
        return false;
    }
    if ((w0 & 0xFFCFu) == 0xF00Fu && (w1 & 0xF001u) == 0xC001u) {
        return true; /* LE, LETP */
    }
    return beatwise(((uint32_t)w0 << 16) | w1);
}

armv7m_exc_t armv81m_exec(armv7m_cpu_t *c, uint16_t w0, uint16_t w1,
                          uint32_t pc)
{
    if ((w0 & 0xEC00u) == 0xEC00u) {
        return coprocessor(c, w0, w1, pc);
    }
    if ((w0 & 0xF800u) == 0xF000u) {
        if (bit(w1, 11) && (w1 & 0xF000u) == 0xE000u && (w0 & 0x07C0u) == 0u &&
            (w0 & 15u) != 15u) { /* VCTP */
            const uint32_t w = ((uint32_t)w0 << 16) | w1;
            mve_insn_t d;
            X x;

            if (!armv7m_fpu_enabled(c)) {
                return unit_off(c);
            }
            d = armv81m_mve_decode(w);
            x = d.refused ? ARMV7M_X_UNDEF : fp_context(c);
            return x != OK ? x : armv81m_mve_exec(c, w, d);
        }
        return loops(c, w0, w1, pc);
    }
    if ((w0 & 0xFFDFu) == 0xE89Fu) {
        return clrm(c, w1);
    }
    if (bit(w1, 15) && (w1 & 15u) != 13u) {
        return csel(c, w0, w1);
    }
    return is_long_shift(w1) ? long_shift(c, w0, w1) : ARMV7M_X_UNDEF;
}
