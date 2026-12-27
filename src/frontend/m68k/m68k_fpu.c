/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_fpu.c - the 68881 and 68882, from the command word inwards.
 *
 * MC68881/MC68882 User's Manual, first edition (UM below), and the
 * operation tables of the Programmer's Reference Manual. The arithmetic is
 * m68k_fpmath.c's; here is what an operand is, what the infinities and the
 * NaNs do, and what is written where when something went wrong.
 */
#include "m68k/m68k_fpu.h"

#include "m68040_fpu.h"
#include "m68k_fpmath.h"
#include "m68k_fpquick.h"
#include "m68k_fpu_ops.h"

#include "emu/emu_types.h"

#include <string.h>

const uint8_t m68k_fpu_bytes[8] = {4u, 4u, 12u, 12u, 2u, 8u, 1u, 12u};

#define FPCR_WRITABLE M68K_FPCR_WRITABLE
#define FPSR_WRITABLE M68K_FPSR_WRITABLE
#define EXC_BYTE M68K_FPU_EXC_BYTE
#define QUIET M68K_FPU_QUIET
#define INTEGER M68K_FPU_INTEGER

#define BSUN M68K_FPEXC_BSUN
#define SNAN M68K_FPEXC_SNAN
#define OPERR M68K_FPEXC_OPERR
#define OVFL M68K_FPEXC_OVFL
#define UNFL M68K_FPEXC_UNFL
#define DZ M68K_FPEXC_DZ
#define INEX2 M68K_FPEXC_INEX2
#define INEX1 M68K_FPEXC_INEX1

/* ------------------------------------------------------------------ */
/* Registers and formats                                               */
/* ------------------------------------------------------------------ */

static const fpw_t w_zero = {0u, 0u, 0, FPW_ZERO, 0u};
static const fpw_t w_one = {INTEGER, 0u, 0, FPW_NUM, 0u};
static const fpw_t w_inf = {0u, 0u, 0, FPW_INF, 0u};
/* What an operand error leaves: every bit of the mantissa. */
static const fpw_t w_nan = {~0ull, 0u, 0, FPW_NAN, 0u};

static fpw_t signed_as(fpw_t v, uint32_t neg)
{
    v.neg = neg != 0u;
    return v;
}

/* The integer bit of an infinity or a NaN is nobody's (UM table 3-3). */
static fpw_t special(uint64_t man, uint32_t neg)
{
    fpw_t v = signed_as(w_inf, neg);

    if ((man << 1) != 0u) {
        v.cls = FPW_NAN;
        v.hi = man;
    }
    return v;
}

fpw_t m68k_fpu_from_reg(m68k_fpreg_t r)
{
    const uint32_t neg = r.se >> 15;
    const int32_t e = r.se & 0x7FFF;

    return e == 0x7FFF ? special(r.man, neg)
                       : fpw_from_u64(r.man, neg != 0u, e - 16383 - 63);
}

m68k_fpreg_t m68k_fpu_to_reg(fpw_t v)
{
    m68k_fpreg_t r = {0u, (uint16_t)(v.neg << 15)};

    switch (v.cls) {
    case FPW_NUM:
        if (v.exp < -16383) {
            r.man = v.hi >> (-16383 - v.exp);
        } else {
            r.man = v.hi;
            r.se |= (uint16_t)(v.exp + 16383);
        }
        break;
    case FPW_INF:
    case FPW_NAN:
        r.man = v.hi;
        r.se |= 0x7FFFu;
        break;
    default:
        break;
    }
    return r;
}

static fpw_t from_extended(const uint32_t op[3])
{
    const m68k_fpreg_t r = {((uint64_t)op[1] << 32) | op[2],
                            (uint16_t)(op[0] >> 16)};

    return m68k_fpu_from_reg(r);
}

/* A single or a double: `man` its fraction at the top of 64 bits. */
static fpw_t from_short(uint32_t neg, int32_t e, uint64_t frac, int32_t bias)
{
    if (e == 2 * bias + 1) {
        return special(frac >> 1, neg);
    }
    if (e == 0) {
        return fpw_from_u64(frac >> 1, neg != 0u, 1 - bias - 63);
    }
    return fpw_from_u64((frac >> 1) | INTEGER, neg != 0u, e - bias - 63);
}

/* Table 3-4 and figure 3-11: a digit past 9 is taken for its value, and
 * the exponent's fourth is not looked at. */
static fpw_t from_packed(const uint32_t op[3], fpw_round_t mode, uint32_t *exc)
{
    const uint32_t neg = op[0] >> 31;
    const uint64_t frac = ((uint64_t)op[1] << 32) | op[2];
    uint64_t digits = op[0] & 0xFu;
    int32_t e = 0;
    uint32_t inex = 0u;
    fpw_t v;

    if ((op[0] & 0x7FFF0000u) == 0x7FFF0000u) {
        return special(frac, neg);
    }
    for (int32_t i = 60; i >= 0; i -= 4) {
        digits = digits * 10u + ((frac >> i) & 0xFu);
    }
    for (int32_t i = 24; i >= 16; i -= 4) {
        e = e * 10 + (int32_t)((op[0] >> i) & 0xFu);
    }
    if ((op[0] & 0x40000000u) != 0u) {
        e = -e;
    }
    v = fpw_from_decimal(digits, neg != 0u, e);
    v = fpw_finish(v, &fpw_extended, mode, &inex);
    if ((inex & FPW_INEX) != 0u) {
        *exc |= INEX1;
    }
    return v;
}

fpw_t m68k_fpu_from_memory(uint32_t fmt, const uint32_t op[3], fpw_round_t mode,
                         uint32_t *exc)
{
    switch (fmt) {
    case M68K_FPF_L:
        return fpw_from_int((int32_t)op[0]);
    case M68K_FPF_W:
        return fpw_from_int((int16_t)op[0]);
    case M68K_FPF_B:
        return fpw_from_int((int8_t)op[0]);
    case M68K_FPF_S:
        return from_short(op[0] >> 31, (int32_t)((op[0] >> 23) & 0xFFu),
                          (uint64_t)op[0] << 41, 127);
    case M68K_FPF_D:
        return from_short(op[0] >> 31, (int32_t)((op[0] >> 20) & 0x7FFu),
                          ((uint64_t)op[0] << 44) | ((uint64_t)op[1] << 12),
                          1023);
    case M68K_FPF_X:
        return from_extended(op);
    default:
        return from_packed(op, mode, exc);
    }
}

/* ------------------------------------------------------------------ */
/* Exceptions                                                          */
/* ------------------------------------------------------------------ */

/* 6.1.10: what the standard's five are made of. */
void m68k_fpu_raise(m68k_fpu_t *f, uint32_t exc)
{
    f->fpsr |= exc;
    if ((exc & (BSUN | SNAN | OPERR)) != 0u) {
        f->fpsr |= 0x80u;
    }
    if ((exc & OVFL) != 0u) {
        f->fpsr |= 0x40u;
    }
    if ((exc & (UNFL | INEX2)) == (UNFL | INEX2)) {
        f->fpsr |= 0x20u;
    }
    if ((exc & DZ) != 0u) {
        f->fpsr |= 0x10u;
    }
    if ((exc & (OVFL | INEX2 | INEX1)) != 0u) {
        f->fpsr |= 0x08u;
    }
}

/* The first of the enabled ones, in 6.1.9's order, which is the bits' but
 * for the two inexacts'. */
uint32_t m68k_fpu_vector_of(const m68k_fpu_t *f)
{
    static const uint8_t vector[8] = {
        M68K_VEC_FP_BSUN, M68K_VEC_FP_SNAN, M68K_VEC_FP_OPERR,
        M68K_VEC_FP_OVFL, M68K_VEC_FP_UNFL, M68K_VEC_FP_DZ,
        M68K_VEC_FP_INEX, M68K_VEC_FP_INEX,
    };
    uint32_t exc = f->fpsr & EXC_BYTE;

    if ((exc & OVFL) != 0u) {
        exc |= INEX2; /* the standard's inexact, of an overflow */
    }
    exc &= f->fpcr;
    return exc == 0u ? 0u : vector[__builtin_clz(exc) - 16];
}

#if M68K_020
#define IS_040(f) ((f)->model == (uint8_t)M68K_FPU_68040)
#else
#define IS_040(f) false
#endif

uint32_t m68k_fpu_report(m68k_fpu_t *f)
{
    uint32_t v;

#if M68K_020
    if (IS_040(f)) {
        return m68040_fpu_report(f);
    }
#endif
    f->null = false;
    if (EMU_LIKELY(!f->pending)) {
        return 0u;
    }
    v = m68k_fpu_vector_of(f);
    if (v == 0u || f->model == M68K_FPU_68881) {
        f->pending = false;
    }
    return v;
}

uint32_t m68k_fpu_from_finish(uint32_t e)
{
    return ((e & FPW_OVFL) != 0u ? OVFL : 0u) | ((e & FPW_UNFL) != 0u ? UNFL : 0u) |
           ((e & FPW_INEX) != 0u ? INEX2 : 0u);
}

/* The exceptional operand of an overflow or an underflow in a register:
 * the result to 64 bits with its exponent brought 6000H nearer, or zero
 * for one that is off the scale of 17 bits (6.1.4, 6.1.5). */
static m68k_fpreg_t wrapped(fpw_t v, fpw_round_t mode)
{
    static const fpw_format_t any = {64u, -0x40000, 0x40000};
    uint32_t exc = 0u;
    m68k_fpreg_t r;
    int32_t e;

    v = fpw_finish(v, &any, mode, &exc);
    e = v.exp;
    r.man = v.hi;
    r.se = (uint16_t)(v.neg << 15);
    if (e <= 0xA000 && e > -0xA000 + 1) {
        r.se |= (uint16_t)((e + 0x3FFF + (e > 0 ? -0x6000 : 0x6000)) & 0x7FFF);
    }
    return r;
}

/* ------------------------------------------------------------------ */
/* Operations                                                          */
/* ------------------------------------------------------------------ */

void m68k_fpu_set_cc(m68k_fpu_t *f, fpw_t v)
{
    uint32_t cc = v.neg != 0u ? M68K_FPSR_N : 0u;

    switch (v.cls) {
    case FPW_ZERO:
        cc |= M68K_FPSR_Z;
        break;
    case FPW_INF:
        cc |= M68K_FPSR_I;
        break;
    case FPW_NAN:
        cc |= M68K_FPSR_NAN;
        break;
    default:
        break;
    }
    f->fpsr = (f->fpsr & ~(M68K_FPSR_N | M68K_FPSR_Z | M68K_FPSR_I |
                           M68K_FPSR_NAN)) | cc;
}

/* The operation of an extension field. UM table 4-13's third note has
 * encodings that are "redundant with valid instructions", without saying
 * which; taken here for the one before them, as a decoder that leaves out
 * the last bit would. */
static uint32_t op_of(uint32_t cmd)
{
    const uint32_t op = cmd & 0x7Fu;

    switch (op) {
    case 0x05u:
    case 0x07u:
    case 0x0Bu:
    case 0x13u:
    case 0x17u:
    case 0x1Bu:
    case 0x39u:
    case 0x3Bu:
        return op - 1u;
    default:
        if (op >= 0x29u && op <= 0x2Fu) {
            return 0x28u;
        }
        return op >= 0x3Cu && op <= 0x3Fu ? 0x3Au : op;
    }
}

static bool is_dyadic(uint32_t op)
{
    return op >= 0x20u && (op < 0x30u || op == 0x38u);
}

fpw_t m68k_fpu_add(fpw_t a, fpw_t b, fpw_round_t mode, uint32_t *exc)
{
    fpw_t r;

    if (a.cls == FPW_INF || b.cls == FPW_INF) {
        if (a.cls == b.cls && a.neg != b.neg) {
            *exc |= OPERR;
            return w_nan;
        }
        return a.cls == FPW_INF ? a : b;
    }
    r = fpw_add(a, b);
    if (r.cls == FPW_ZERO && !(a.cls == FPW_ZERO && b.cls == FPW_ZERO &&
                               a.neg == b.neg)) {
        r.neg = mode == FPW_RM;
    }
    return r;
}

fpw_t m68k_fpu_multiply(fpw_t a, fpw_t b, uint32_t *exc)
{
    if (a.cls == FPW_INF || b.cls == FPW_INF) {
        if (a.cls == FPW_ZERO || b.cls == FPW_ZERO) {
            *exc |= OPERR;
            return w_nan;
        }
        return signed_as(w_inf, a.neg ^ b.neg);
    }
    return fpw_mul(a, b);
}

fpw_t m68k_fpu_divide(fpw_t a, fpw_t b, uint32_t *exc)
{
    const uint32_t neg = a.neg ^ b.neg;

    if (a.cls == b.cls && a.cls != FPW_NUM) {
        *exc |= OPERR;
        return w_nan;
    }
    if (a.cls == FPW_INF) {
        return signed_as(w_inf, neg);
    }
    if (b.cls == FPW_ZERO) {
        *exc |= DZ;
        return signed_as(w_inf, neg);
    }
    if (a.cls == FPW_ZERO || b.cls == FPW_INF) {
        return signed_as(w_zero, neg);
    }
    return fpw_div(a, b);
}

/* FMOD and FREM. The quotient byte is written for every pair of numbers. */
static fpw_t remainder_of(m68k_fpu_t *f, fpw_t y, fpw_t x, bool nearest,
                          uint32_t *exc)
{
    uint32_t quot = 0u;

    if (y.cls == FPW_INF || x.cls == FPW_ZERO) {
        *exc |= OPERR;
        return w_nan;
    }
    if (y.cls == FPW_NUM && x.cls == FPW_NUM) {
        const uint32_t neg = y.neg ^ x.neg;

        y = fpw_rem(y, x, nearest, &quot);
        quot |= neg << 7;
    } else {
        quot = (uint32_t)(y.neg ^ x.neg) << 7;
    }
    f->fpsr = (f->fpsr & 0xFF00FFFFu) | (quot << 16);
    return y;
}

/* FSCALE's factor, cut to an integer; past 2^14 any does. */
static fpw_t scale(fpw_t y, fpw_t x, uint32_t *exc)
{
    uint32_t cut = 0u;
    int32_t n;

    if (x.cls == FPW_INF) {
        *exc |= OPERR;
        return w_nan;
    }
    if (y.cls != FPW_NUM || x.cls == FPW_ZERO) {
        return y;
    }
    if (x.exp >= 14) {
        n = 0x20000;
    } else {
        x = fpw_rint(x, FPW_RZ, &cut);
        n = x.cls == FPW_ZERO ? 0 : (int32_t)(x.hi >> (63 - x.exp));
    }
    y.exp += x.neg != 0u ? -n : n;
    return y;
}

/* 24 bits of a mantissa, for FSGLMUL and FSGLDIV. */
fpw_t m68k_fpu_cut24(fpw_t v)
{
    if (v.cls == FPW_NUM) {
        v.hi &= ~0ull << 40;
    }
    return v;
}

/* FCMP's own codes: the sign of the difference, but for two zeros or two
 * infinities the destination's; and never the infinity's bit. */
void m68k_fpu_compare(m68k_fpu_t *f, fpw_t y, fpw_t x)
{
    fpw_t r = w_one;
    int c;

    if (y.cls == FPW_INF || x.cls == FPW_INF) {
        c = (y.cls == FPW_INF ? (y.neg != 0u ? -1 : 1) : 0) -
            (x.cls == FPW_INF ? (x.neg != 0u ? -1 : 1) : 0);
    } else {
        c = fpw_cmp(y, x);
    }
    r.neg = c == 0 ? y.neg : c < 0;
    if (c == 0) {
        r.cls = FPW_ZERO;
    }
    m68k_fpu_set_cc(f, r);
}

/* What a function of one operand is where it is not a calculation. True if
 * `*r` is the answer. */
static bool monadic_special(uint32_t op, fpw_t x, fpw_t *r, uint32_t *exc)
{
    const bool inf = x.cls == FPW_INF;
    const bool nought = x.cls == FPW_ZERO;
    const int unit = x.cls == FPW_NUM ? fpw_cmp(signed_as(x, 0u), w_one) : 0;

    *r = x;
    switch (op) {
    case 0x02u: /* FSINH */
        return inf || nought;
    case 0x04u: /* FSQRT */
        if (nought) {
            return true;
        }
        break;
    case 0x06u: /* FLOGNP1 */
        if (nought) {
            return true;
        }
        if (x.neg != 0u && (inf || unit >= 0)) {
            if (inf || unit > 0) {
                break;
            }
            *exc |= DZ;
            *r = signed_as(w_inf, 1u);
            return true;
        }
        return inf;
    case 0x08u: /* FETOXM1 */
        if (inf && x.neg != 0u) {
            *r = signed_as(w_one, 1u);
        }
        return inf || nought;
    case 0x09u: /* FTANH */
        if (inf) {
            *r = signed_as(w_one, x.neg);
        }
        return inf || nought;
    case 0x0Au: /* FATAN */
        if (inf) {
            *r = fpw_constant(0u);
            r->exp--;
            r->neg = x.neg;
        }
        return inf || nought;
    case 0x0Cu: /* FASIN */
        if (nought) {
            return true;
        }
        if (!inf && unit <= 0) {
            return false;
        }
        *exc |= OPERR;
        *r = w_nan;
        return true;
    case 0x0Du: /* FATANH */
        if (nought) {
            return true;
        }
        if (!inf && unit < 0) {
            return false;
        }
        if (!inf && unit == 0) {
            /* The infinity of x's sign, which is the function's. The
             * manuals' tables have the other. */
            *exc |= DZ;
            *r = signed_as(w_inf, x.neg);
            return true;
        }
        *exc |= OPERR;
        *r = w_nan;
        return true;
    case 0x0Eu: /* FSIN */
    case 0x0Fu: /* FTAN */
    case 0x1Eu: /* FGETEXP */
    case 0x1Fu: /* FGETMAN */
        if (inf) {
            *exc |= OPERR;
            *r = w_nan;
        }
        return inf || nought;
    case 0x10u: /* FETOX */
    case 0x11u: /* FTWOTOX */
    case 0x12u: /* FTENTOX */
        if (nought) {
            *r = w_one;
        } else if (inf && x.neg != 0u) {
            *r = w_zero;
        }
        return inf || nought;
    case 0x14u: /* FLOGN */
    case 0x15u: /* FLOG10 */
    case 0x16u: /* FLOG2 */
        if (nought) {
            *exc |= DZ;
            *r = signed_as(w_inf, 1u);
            return true;
        }
        break;
    case 0x19u: /* FCOSH */
        *r = nought ? w_one : signed_as(x, 0u);
        return inf || nought;
    case 0x1Cu: /* FACOS */
        if (nought) {
            *r = fpw_constant(0u);
            r->exp--;
            return true;
        }
        if (!inf && unit <= 0) {
            return false;
        }
        *exc |= OPERR;
        *r = w_nan;
        return true;
    default: /* FCOS */
        if (inf) {
            *exc |= OPERR;
            *r = w_nan;
        } else {
            *r = w_one;
        }
        return inf || nought;
    }
    /* A root or a logarithm: of a number below its range, or of one. */
    if (x.neg != 0u) {
        *exc |= OPERR;
        *r = w_nan;
        return true;
    }
    return inf;
}

/* m68k_fpmath.h's functions, by the extension field. */
static const int8_t function_of[0x20] = {
    -1, -1, FPW_SINH, -1, -1, -1, FPW_LOGNP1, -1,
    FPW_ETOXM1, FPW_TANH, FPW_ATAN, -1, FPW_ASIN, FPW_ATANH, FPW_SIN, FPW_TAN,
    FPW_ETOX, FPW_TWOTOX, FPW_TENTOX, -1, FPW_LOGN, FPW_LOG10, FPW_LOG2, -1,
    -1, FPW_COSH, -1, -1, FPW_ACOS, FPW_COS, -1, -1,
};

fpw_t m68k_fpu_square_root(fpw_t a, uint32_t *exc)
{
    fpw_t r;

    return monadic_special(0x04u, a, &r, exc) ? r : fpw_sqrt(a);
}

static fpw_t monadic(uint32_t op, fpw_t x, fpw_round_t mode, uint32_t *exc)
{
    uint32_t inex = 0u;
    bool exact;
    fpw_t r;

    switch (op) {
    case 0x01u: /* FINT */
    case 0x03u: /* FINTRZ */
        r = fpw_rint(x, op == 0x01u ? mode : FPW_RZ, &inex);
        *exc |= m68k_fpu_from_finish(inex);
        return r;
    case 0x18u: /* FABS */
        return signed_as(x, 0u);
    case 0x1Au: /* FNEG */
        return signed_as(x, x.neg ^ 1u);
    case 0x00u: /* FMOVE */
        return x;
    default:
        break;
    }
    if (monadic_special(op, x, &r, exc)) {
        return r;
    }
    switch (op) {
    case 0x04u:
        return fpw_sqrt(x);
    case 0x1Eu:
        return fpw_from_int(x.exp);
    case 0x1Fu:
        x.exp = 0;
        return x;
    default:
        r = fpw_function((fpw_fn_t)function_of[op], x, &exact);
        if (!exact) {
            r.lo |= 1u;
        }
        return r;
    }
}

const fpw_format_t *m68k_fpu_precision(const m68k_fpu_t *f)
{
    switch ((f->fpcr >> 6) & 3u) {
    case 1u:
        return &fpw_single;
    case 2u:
        return &fpw_double;
    default:
        return &fpw_extended; /* the fourth is not defined */
    }
}

/* A result into FPn, and what became of it into FPSR. */
static void finish(m68k_fpu_t *f, uint32_t n, fpw_t r, uint32_t exc,
                   const fpw_format_t *fmt, fpw_t source)
{
    const fpw_round_t mode = (fpw_round_t)((f->fpcr >> 4) & 3u);
    uint32_t e = 0u;
    const fpw_t v = fpw_finish(r, fmt, mode, &e);

    exc |= m68k_fpu_from_finish(e);
    m68k_fpu_raise(f, exc);
    if (EMU_UNLIKELY((exc & (OVFL | UNFL)) != 0u) &&
        (exc & (SNAN | OPERR | DZ)) == 0u) {
        f->exceptional = wrapped(r, mode);
    } else if ((exc & (SNAN | OPERR | DZ)) != 0u) {
        f->exceptional = m68k_fpu_to_reg(source);
    }
    if (EMU_UNLIKELY((exc & f->fpcr & (SNAN | OPERR | DZ)) != 0u)) {
        f->pending = true; /* and the register is as it was */
        return;
    }
    f->fp[n] = m68k_fpu_to_reg(v);
    m68k_fpu_set_cc(f, v);
    if (EMU_UNLIKELY(m68k_fpu_vector_of(f) != 0u)) {
        f->pending = true;
    }
}

EMU_NOINLINE uint32_t m68k_fpu_operate_long(m68k_fpu_t *f, uint32_t cmd, const uint32_t op[3])
{
    const fpw_round_t mode = (fpw_round_t)((f->fpcr >> 4) & 3u);
    const uint32_t n = (cmd >> 7) & 7u;
    const uint32_t from = (cmd >> 10) & 7u;
    const fpw_format_t *fmt = m68k_fpu_precision(f);
    uint32_t what = op_of(cmd);
    uint32_t exc = 0u;
    fpw_t x, y, r;

    f->command = (uint16_t)cmd;
    if (m68k_fpu_is_constant(cmd)) {
        f->fpsr &= ~EXC_BYTE;
        /* The mantissa alone is rounded: "OVFL Cleared", though 10^4096 is
         * asked for in single precision. */
        r = fpw_constant(cmd & 0x7Fu);
        finish(f, n, r, 0u,
               &(fpw_format_t){fmt->bits, fpw_extended.emin, fpw_extended.emax}, r);
        return 0u;
    }
    if ((cmd & 0x7Fu) >= 0x40u) {
        return M68K_VEC_FLINE;
    }
    f->fpsr &= ~EXC_BYTE;
    x = (cmd & 0x4000u) == 0u ? m68k_fpu_from_reg(f->fp[from])
                              : m68k_fpu_from_memory(from, op, mode, &exc);
    y = is_dyadic(what) ? m68k_fpu_from_reg(f->fp[n]) : w_zero;

    if (EMU_UNLIKELY(x.cls == FPW_NAN || y.cls == FPW_NAN)) {
        /* 4.5.4: the destination's if both are, and a quiet one. */
        if ((x.cls == FPW_NAN && (x.hi & QUIET) == 0u) ||
            (y.cls == FPW_NAN && (y.hi & QUIET) == 0u)) {
            exc |= SNAN;
        }
        r = y.cls == FPW_NAN ? y : x;
        r.hi |= QUIET;
        if (what >= 0x38u) {
            m68k_fpu_raise(f, exc);
            if ((exc & SNAN) != 0u) {
                f->exceptional = m68k_fpu_to_reg(x);
            }
            m68k_fpu_set_cc(f, r);
            f->pending = m68k_fpu_vector_of(f) != 0u;
            return 0u;
        }
        if ((what & 0x38u) == 0x30u && (exc & f->fpcr & SNAN) == 0u) {
            f->fp[cmd & 7u] = m68k_fpu_to_reg(r);
        }
        finish(f, n, r, exc, fmt, x);
        return 0u;
    }
    switch (what) {
    case 0x20u:
        r = m68k_fpu_divide(y, x, &exc);
        break;
    case 0x21u:
    case 0x25u:
        r = remainder_of(f, y, x, what == 0x25u, &exc);
        break;
    case 0x22u:
        r = m68k_fpu_add(y, x, mode, &exc);
        break;
    case 0x23u:
        r = m68k_fpu_multiply(y, x, &exc);
        break;
    case 0x24u:
        r = m68k_fpu_divide(m68k_fpu_cut24(y), m68k_fpu_cut24(x), &exc);
        fmt = &fpw_sgl;
        break;
    case 0x26u:
        r = scale(y, x, &exc);
        break;
    case 0x27u:
        r = m68k_fpu_multiply(m68k_fpu_cut24(y), m68k_fpu_cut24(x), &exc);
        fmt = &fpw_sgl;
        break;
    case 0x28u:
        r = m68k_fpu_add(y, signed_as(x, x.neg ^ 1u), mode, &exc);
        break;
    case 0x38u:
    case 0x3Au:
        m68k_fpu_raise(f, exc);
        if (what == 0x38u) {
            m68k_fpu_compare(f, y, x);
        } else {
            m68k_fpu_set_cc(f, x);
        }
        f->pending = m68k_fpu_vector_of(f) != 0u;
        return 0u;
    default:
        if ((what & 0x38u) == 0x30u) { /* FSINCOS: the cosine first */
            fpw_t c;
            uint32_t e = 0u;

            if (x.cls == FPW_INF) {
                exc |= OPERR;
                r = w_nan;
                c = w_nan;
            } else if (x.cls == FPW_ZERO) {
                r = x;
                c = w_one;
            } else {
                fpw_sincos(x, &r, &c);
                r.lo |= 1u;
                c.lo |= 1u;
            }
            if ((exc & f->fpcr & OPERR) == 0u) {
                f->fp[cmd & 7u] = m68k_fpu_to_reg(fpw_finish(c, fmt, mode, &e));
                exc |= m68k_fpu_from_finish(e);
            }
            break;
        }
        r = monadic(what, x, mode, &exc);
        break;
    }
    finish(f, n, r, exc, fmt, x);
    return 0u;
}

uint32_t m68k_fpu_operate(m68k_fpu_t *f, uint32_t cmd, const uint32_t op[3])
{
    f->null = false;
    if (EMU_LIKELY((cmd & 0x40u) == 0u && m68k_fpu_quick(f, cmd, op))) {
        return 0u;
    }
    return m68k_fpu_operate_long(f, cmd, op);
}

/* ------------------------------------------------------------------ */
/* To memory                                                           */
/* ------------------------------------------------------------------ */

uint32_t m68k_fpu_to_integer(fpw_t v, uint32_t bits, fpw_round_t mode,
                           uint32_t *exc)
{
    const uint64_t top = 1ull << (bits - 1u);
    uint32_t inex = 0u;
    uint64_t n;

    if (v.cls == FPW_NAN) {
        if ((v.hi & QUIET) != 0u) {
            *exc |= OPERR;
        } else {
            *exc |= SNAN;
        }
        return (uint32_t)((v.hi | QUIET) >> (64u - bits));
    }
    v = fpw_rint(v, mode, &inex);
    if (v.cls == FPW_ZERO) {
        *exc |= m68k_fpu_from_finish(inex);
        return 0u;
    }
    n = v.cls == FPW_INF || v.exp > 40 ? ~0ull : v.hi >> (63 - v.exp);
    if (n >= top + v.neg) {
        *exc |= OPERR;
        n = top - 1u + v.neg;
    } else {
        *exc |= m68k_fpu_from_finish(inex);
    }
    return (uint32_t)(v.neg != 0u ? 0u - n : n);
}

/* As a single or a double, whose exponent has `field` bits, at the top of
 * 64. */
static uint64_t to_short(fpw_t v, int32_t bias, uint32_t field)
{
    const uint64_t sign = (uint64_t)v.neg << 63;
    uint64_t e = (uint64_t)(2 * bias + 1);
    uint64_t man = v.hi;

    if (v.cls == FPW_ZERO) {
        return sign;
    }
    if (v.cls == FPW_NUM) {
        if (v.exp < 1 - bias) {
            man >>= 1 - bias - v.exp;
            e = 0u;
        } else {
            e = (uint64_t)(v.exp + bias);
        }
    }
    return sign | (e << (63u - field)) | ((man << 1) >> (field + 1u));
}

void m68k_fpu_to_memory(uint32_t fmt, fpw_t v, uint32_t op[3])
{
    if (fmt == M68K_FPF_S) {
        op[0] = (uint32_t)(to_short(v, 127, 8u) >> 32);
    } else if (fmt == M68K_FPF_D) {
        const uint64_t d = to_short(v, 1023, 11u);

        op[0] = (uint32_t)(d >> 32);
        op[1] = (uint32_t)d;
    } else {
        const m68k_fpreg_t r = m68k_fpu_to_reg(v);

        op[0] = (uint32_t)r.se << 16;
        op[1] = (uint32_t)(r.man >> 32);
        op[2] = (uint32_t)r.man;
    }
}

static void to_packed(fpw_t v, int32_t k, fpw_round_t mode, uint32_t op[3],
                      uint32_t *exc)
{
    uint64_t digits, frac = 0u;
    int32_t e;
    uint32_t n;
    bool exact;

    op[0] = (uint32_t)v.neg << 31;
    op[1] = 0u;
    op[2] = 0u;
    if (k > 17) {
        *exc |= OPERR;
        k = 17;
    }
    if (v.cls == FPW_ZERO) {
        return;
    }
    if (v.cls != FPW_NUM) {
        op[0] |= 0x7FFF0000u;
        op[1] = (uint32_t)(v.hi >> 32);
        op[2] = (uint32_t)v.hi;
        return;
    }
    digits = fpw_to_decimal(v, k, mode, &e, &n, &exact);
    if (!exact) {
        *exc |= INEX2;
    }
    for (uint32_t i = 17u - n; i < 16u; i++) {
        frac |= (digits % 10u) << (4u * i);
        digits /= 10u;
    }
    if (e < 0) {
        op[0] |= 0x40000000u;
        e = -e;
    }
    if (e > 999) {
        *exc |= OPERR;
    }
    op[0] |= (uint32_t)digits | (uint32_t)(e / 1000) << 12 |
             (uint32_t)(e / 100 % 10) << 24 | (uint32_t)(e / 10 % 10) << 20 |
             (uint32_t)(e % 10) << 16;
    op[1] = (uint32_t)(frac >> 32);
    op[2] = (uint32_t)frac;
}

uint32_t m68k_fpu_store_long(m68k_fpu_t *f, uint32_t cmd, uint32_t k, uint32_t op[3])
{
    const fpw_round_t mode = (fpw_round_t)((f->fpcr >> 4) & 3u);
    const uint32_t fmt = (cmd >> 10) & 7u;
    fpw_t v = m68k_fpu_from_reg(f->fp[(cmd >> 7) & 7u]);
    const fpw_t source = v;
    uint32_t exc = 0u;
    uint32_t e = 0u;

    f->command = (uint16_t)cmd;
    f->fpsr &= ~EXC_BYTE;
    if (v.cls == FPW_NAN && fmt != M68K_FPF_L && fmt != M68K_FPF_W &&
        fmt != M68K_FPF_B && (v.hi & QUIET) == 0u) {
        exc |= SNAN;
        v.hi |= QUIET;
    }
    switch (fmt) {
    case M68K_FPF_L:
        op[0] = m68k_fpu_to_integer(v, 32u, mode, &exc);
        break;
    case M68K_FPF_W:
        op[0] = m68k_fpu_to_integer(v, 16u, mode, &exc) & 0xFFFFu;
        break;
    case M68K_FPF_B:
        op[0] = m68k_fpu_to_integer(v, 8u, mode, &exc) & 0xFFu;
        break;
    case M68K_FPF_S:
        m68k_fpu_to_memory(fmt, fpw_finish(v, &fpw_single, mode, &e), op);
        break;
    case M68K_FPF_D:
        m68k_fpu_to_memory(fmt, fpw_finish(v, &fpw_double, mode, &e), op);
        break;
    case M68K_FPF_X:
        m68k_fpu_to_memory(fmt, fpw_finish(v, &fpw_extended, mode, &e), op);
        break;
    default:
        k = fmt == M68K_FPF_P ? cmd : k;
        to_packed(v, (int32_t)((k & 0x7Fu) ^ 0x40u) - 0x40, mode, op, &exc);
        break;
    }
    exc |= m68k_fpu_from_finish(e);
    m68k_fpu_raise(f, exc);
    if ((exc & (OVFL | UNFL)) != 0u) {
        /* rounded as the destination is, with an exponent of 15 bits */
        fpw_format_t wide = fmt == M68K_FPF_S ? fpw_single
                          : fmt == M68K_FPF_D ? fpw_double : fpw_extended;

        wide.emin = fpw_extended.emin - 64;
        wide.emax = fpw_extended.emax;
        f->exceptional = m68k_fpu_to_reg(fpw_finish(source, &wide, mode, &e));
    } else if (exc != 0u) {
        f->exceptional = m68k_fpu_to_reg(source);
    }
    return m68k_fpu_vector_of(f);
}

uint32_t m68k_fpu_store(m68k_fpu_t *f, uint32_t cmd, uint32_t k, uint32_t op[3])
{
    f->null = false;
    if (EMU_LIKELY(m68k_fpu_quick_store(f, cmd, op))) {
        return 0u;
    }
    return m68k_fpu_store_long(f, cmd, k, op);
}

/* ------------------------------------------------------------------ */
/* Conditions, registers, frames                                       */
/* ------------------------------------------------------------------ */

uint32_t m68k_fpu_condition(m68k_fpu_t *f, uint32_t predicate, bool *yes)
{
    const bool n = (f->fpsr & M68K_FPSR_N) != 0u;
    const bool z = (f->fpsr & M68K_FPSR_Z) != 0u;
    const bool nan = (f->fpsr & M68K_FPSR_NAN) != 0u;
    bool r;

    if (!IS_040(f)) { /* whose manual says so, in 9.8 */
        f->null = false;
    }
    /* The upper eight are the lower eight's opposites, last to first. */
    switch ((predicate & 8u) != 0u ? ~predicate & 7u : predicate & 7u) {
    case 0u:
        r = false;
        break;
    case 1u: /* EQ */
        r = z;
        break;
    case 2u: /* OGT */
        r = !(nan || z || n);
        break;
    case 3u: /* OGE */
        r = z || !(nan || n);
        break;
    case 4u: /* OLT */
        r = n && !(nan || z);
        break;
    case 5u: /* OLE */
        r = z || (n && !nan);
        break;
    case 6u: /* OGL */
        r = !(nan || z);
        break;
    default: /* OR */
        r = !nan;
        break;
    }
    *yes = r != ((predicate & 8u) != 0u);
    if ((predicate & 0x10u) != 0u && nan) {
        m68k_fpu_raise(f, BSUN);
        if ((f->fpcr & BSUN) != 0u) {
            return M68K_VEC_FP_BSUN;
        }
    }
    return 0u;
}

uint32_t m68k_fpu_get_control(const m68k_fpu_t *f, uint32_t which)
{
    return which == 4u ? f->fpcr : which == 2u ? f->fpsr : f->fpiar;
}

void m68k_fpu_set_control(m68k_fpu_t *f, uint32_t which, uint32_t v)
{
    f->null = false;
    if (which == 4u) {
        f->fpcr = v & FPCR_WRITABLE;
    } else if (which == 2u) {
        f->fpsr = v & FPSR_WRITABLE;
    } else {
        f->fpiar = v;
    }
}

void m68k_fpu_get_reg(const m68k_fpu_t *f, uint32_t n, uint32_t op[3])
{
    op[0] = (uint32_t)f->fp[n].se << 16;
    op[1] = (uint32_t)(f->fp[n].man >> 32);
    op[2] = (uint32_t)f->fp[n].man;
}

void m68k_fpu_set_reg(m68k_fpu_t *f, uint32_t n, const uint32_t op[3])
{
    f->null = false;
    f->fp[n].se = (uint16_t)(op[0] >> 16);
    f->fp[n].man = ((uint64_t)op[1] << 32) | op[2];
}

void m68k_fpu_reset(m68k_fpu_t *f)
{
    const uint8_t model = f->model;

    (void)memset(f, 0, sizeof *f);
    f->model = model;
    f->null = true;
    for (uint32_t n = 0u; n < 8u; n++) {
        f->fp[n] = m68k_fpu_to_reg(w_nan);
    }
}

/* The flag word of an idle frame (figure 6-6): nothing asked for, nothing
 * expected, and bit 27 clear where an exception waits. */
#define BIU_IDLE 0x7CFFFFFFu
#define BIU_NONE_PENDING 0x08000000u

static uint32_t idle_format(const m68k_fpu_t *f)
{
    return f->model == M68K_FPU_68882 ? 0x1F38u : 0x1F18u;
}

uint32_t m68k_fpu_save(m68k_fpu_t *f, uint32_t w[M68K_FPU_FRAME_WORDS])
{
    const uint32_t format = idle_format(f);
    const uint32_t words = (format & 0xFFu) / 4u + 1u;
    uint32_t *top;

#if M68K_020
    if (IS_040(f)) {
        return m68040_fpu_save(f, w);
    }
#endif
    (void)memset(w, 0, M68K_FPU_FRAME_WORDS * sizeof w[0]);
    if (f->null) {
        return 1u;
    }
    w[0] = format << 16;
    w[1] = (uint32_t)f->command << 16;
    top = &w[words - 5u];
    top[0] = (uint32_t)f->exceptional.se << 16;
    top[1] = (uint32_t)(f->exceptional.man >> 32);
    top[2] = (uint32_t)f->exceptional.man;
    top[4] = BIU_IDLE & (f->pending ? ~BIU_NONE_PENDING : ~0u);
    f->pending = false;
    return words;
}

int32_t m68k_fpu_frame_words(const m68k_fpu_t *f, uint32_t first)
{
    const uint32_t format = first >> 16;

#if M68K_020
    if (IS_040(f)) {
        return m68040_fpu_frame_words(first);
    }
#endif
    if ((format >> 8) == 0u) {
        return 0;
    }
    if (format == idle_format(f) ||
        (f->model == M68K_FPU_68881 && format == 0x3F18u)) {
        return (int32_t)(format & 0xFFu) / 4;
    }
    return -1;
}

void m68k_fpu_restore(m68k_fpu_t *f, const uint32_t *w)
{
    const uint32_t words = (w[0] >> 16 & 0xFFu) / 4u + 1u;
    const uint32_t *top;

#if M68K_020
    if (IS_040(f)) {
        m68040_fpu_restore(f, w);
        return;
    }
#endif
    if ((w[0] >> 24) == 0u) {
        m68k_fpu_reset(f);
        return;
    }
    top = &w[words - 5u];
    f->null = false;
    f->command = (uint16_t)(w[1] >> 16);
    f->exceptional.se = (uint16_t)(top[0] >> 16);
    f->exceptional.man = ((uint64_t)top[1] << 32) | top[2];
    f->pending = (top[4] & BIU_NONE_PENDING) == 0u;
}
