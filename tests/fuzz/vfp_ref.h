/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vfp_ref.h - what EMU_IR_NATIVE's instructions do, for fuzz_ir.c: some of a
 * Cortex-M's, from their encodings and from the bits, with vf_ref.h's
 * arithmetic. Nothing of armv7m_fpu.c's, and nothing of the FPU that the
 * Thumb-2 lowering runs them on.
 *
 * FPSCR has DN set and FZ clear in every block drawn, and rounds to the
 * nearest: NaNs are then the one that vf_ref.h gives. ARM's is another reading
 * of two things. An underflow is of what was tiny *before* rounding, and a NaN
 * turned into an integer is 0.
 */
#ifndef VFP_REF_H
#define VFP_REF_H

#include "vf_ref.h"

#define VFP_DN 0x02000000u
#define VFP_TINY 0x00800000u /* the least normal: 2^-126 */

/* The flags of vf_ref.h's answer `r`, in FPSCR's places. `below` is asked of
 * an answer that was rounded and is the least normal: was it under it? */
static inline uint32_t vfp_flags(uint32_t r, uint32_t fl, bool below)
{
    if ((r & ~VF_NEG) == VFP_TINY && (fl & EMU_IR_FE_INEXACT) != 0u && below) {
        fl |= EMU_IR_FE_UNDERFLOW;
    }
    return ((fl & EMU_IR_FE_INVALID) ? 1u : 0u) | ((fl & EMU_IR_FE_DIVBYZERO) ? 2u : 0u) |
           ((fl & EMU_IR_FE_OVERFLOW) ? 4u : 0u) | ((fl & EMU_IR_FE_UNDERFLOW) ? 8u : 0u) |
           ((fl & EMU_IR_FE_INEXACT) ? 16u : 0u);
}

static inline uint32_t vfp_mul(uint32_t a, uint32_t b, uint32_t *fpscr)
{
    uint32_t fl = 0u, none = 0u;
    const uint32_t r = vf_ref_arith(EMU_IR_VF_MUL, a, b, 0u, &fl);
    /* |a| * |b| - 2^-126, whose sign no rounding changes */
    const uint32_t d = vf_fma(a & ~VF_NEG, b & ~VF_NEG, VF_NEG | VFP_TINY, &none);

    *fpscr |= vfp_flags(r, fl, (d >> 31) != 0u);
    return r;
}

static inline uint32_t vfp_add(uint32_t a, uint32_t b, uint32_t *fpscr)
{
    uint32_t fl = 0u;
    const uint32_t r = vf_ref_arith(EMU_IR_VF_ADD, a, b, 0u, &fl);

    *fpscr |= vfp_flags(r, fl, false); /* a tiny sum is exact */
    return r;
}

static inline uint32_t vfp_div(uint32_t a, uint32_t b, uint32_t *fpscr)
{
    uint32_t fl = 0u, none = 0u;
    const uint32_t r = vf_ref_arith(EMU_IR_VF_DIV, a, b, 0u, &fl);
    /* |b| * 2^-126 - |a| */
    const uint32_t d = vf_fma(b & ~VF_NEG, VFP_TINY, a | VF_NEG, &none);

    *fpscr |= vfp_flags(r, fl, (d >> 31) == 0u);
    return r;
}

/* a * b + c, rounded once. */
static inline uint32_t vfp_fma(uint32_t a, uint32_t b, uint32_t c, uint32_t *fpscr)
{
    uint32_t fl = 0u, none = 0u;
    const uint32_t r = vf_fma(a, b, c, &fl);
    const uint32_t s = r & VF_NEG;
    /* c less 2^-126 of the answer's sign is exact where the answer is that: what
     * cancelled the product to there has no more bits than a single */
    const uint32_t c2 = vf_fma(c, VF_ONE, (s ^ VF_NEG) | VFP_TINY, &none);

    *fpscr |= vfp_flags(r, fl, ((vf_fma(a, b, c2, &none) ^ s) >> 31) != 0u);
    return r;
}

/* To a whole number of the same kind; `x`: inexact is said (VRINTX). */
static inline uint32_t vfp_rint(uint32_t a, uint32_t rm, bool x, uint32_t *fpscr)
{
    uint32_t fl = 0u, r;

    if (vf_is_nan(a)) {
        *fpscr |= vf_is_snan(a) ? 1u : 0u;
        return VF_QNAN;
    }
    if ((a & ~VF_NEG) >= 0x4B000000u) { /* 2^23: it has no fraction */
        return a;
    }
    r = vf_to_int(a, true, rm, &fl);
    *fpscr |= (x && (fl & EMU_IR_FE_INEXACT) != 0u) ? 16u : 0u;
    return (vf_from_int(r, true, EMU_IR_FRM_RNE, &fl) & ~VF_NEG) | (a & VF_NEG);
}

/* To `bits` of which `f` are a fraction, toward zero, and as far as they go. */
static inline uint32_t vfp_to_fixed(uint32_t a, uint32_t bits, uint32_t f, bool sgn,
                                    uint32_t *fpscr)
{
    const bool neg = (a >> 31) != 0u;
    const uint64_t top = sgn ? ((uint64_t)1u << (bits - 1u)) - (neg ? 0u : 1u)
                             : neg ? 0u : ((uint64_t)1u << bits) - 1u;
    int32_t e;
    uint64_t m = vf_sig(a, &e), q;

    if (vf_is_nan(a)) {
        *fpscr |= 1u;
        return 0u;
    }
    e += (int32_t)f;
    if (e >= 0) {
        q = (m == 0u) ? 0u : (e > 39) ? (uint64_t)1u << 63 : m << e;
    } else {
        q = (e < -24) ? 0u : m >> -e;
        *fpscr |= ((e < -24) ? m != 0u : (q << -e) != m) && q <= top ? 16u : 0u;
    }
    if (q > top) {
        *fpscr |= 1u;
        q = top;
    }
    return (uint32_t)(neg ? 0u - q : q);
}

/* VMAXNM and VMINNM: a number before a quiet NaN, and none before a signalling one. */
static inline uint32_t vfp_minmax(uint32_t op, uint32_t a, uint32_t b, uint32_t *fpscr)
{
    uint32_t fl = 0u, r;

    (void)vf_ref_more(op, a, b, 0u, &fl, &r);
    *fpscr |= vfp_flags(0u, fl, false);
    return (vf_is_snan(a) || vf_is_snan(b)) ? VF_QNAN : r;
}

/* N, Z, C and V of a against b, in 64 bits: a single is widened by its place. */
static inline void vfp_cmp(uint64_t a, uint64_t b, uint64_t inf, bool e, uint32_t *fpscr)
{
    const uint64_t s = (uint64_t)1u << 63, quiet = (inf >> 1) & ~inf;
    const uint64_t ma = a & ~s, mb = b & ~s;
    const int64_t ka = (a & s) ? -(int64_t)ma : (int64_t)ma;
    const int64_t kb = (b & s) ? -(int64_t)mb : (int64_t)mb;
    uint32_t nzcv;

    if (ma > inf || mb > inf) {
        const bool sn = (ma > inf && (ma & quiet) == 0u) || (mb > inf && (mb & quiet) == 0u);

        nzcv = 3u;
        *fpscr |= (sn || e) ? 1u : 0u;
    } else {
        nzcv = (ka == kb) ? 6u : (ka < kb) ? 8u : 2u;
    }
    *fpscr = (*fpscr & 0x0FFFFFFFu) | (nzcv << 28);
}

/* One of them, on `s`, thirty-two singles or sixteen doubles. False: not one
 * of those here. */
static inline bool vfp_ref(uint32_t w, uint32_t *s, uint32_t *fpscr)
{
    const bool dbl = ((w >> 8) & 15u) == 11u, t = ((w >> 28) & 1u) != 0u;
    const bool op = ((w >> 6) & 1u) != 0u, top = ((w >> 7) & 1u) != 0u;
    const uint32_t o1 = ((w >> 21) & 4u) | ((w >> 20) & 3u), opc2 = (w >> 16) & 15u;
    /* a single's number; a double is the single its low half is */
    const uint32_t d = ((w >> 11) & 30u) | ((w >> 22) & 1u);
    const uint32_t n = ((w >> 15) & 30u) | ((w >> 7) & 1u);
    const uint32_t m = ((w << 1) & 30u) | ((w >> 5) & 1u);
    uint32_t fl = 0u, r;

    if (dbl) { /* VCMP, and VCVT.F32.F64, whose answer has every bit in it */
        const uint64_t vd = s[d & 30u] | (uint64_t)s[(d & 30u) + 1u] << 32;
        const uint64_t vm = s[m & 30u] | (uint64_t)s[(m & 30u) + 1u] << 32;

        if (t || o1 != 7u || (opc2 != 4u && opc2 != 7u) || !op) {
            return false;
        }
        if (opc2 == 7u) {
            const uint32_t sign = (uint32_t)(vm >> 32) & VF_NEG;
            uint32_t x = (uint32_t)(vm >> 52) & 0x7FFu;
            const uint64_t f = vm & ((UINT64_C(1) << 52) - 1u);

            if (x == 0x7FFu) {
                r = (f != 0u) ? VF_QNAN : sign | VF_INF;
                fl = (f != 0u && (f >> 51) == 0u) ? EMU_IR_FE_INVALID : 0u;
            } else if (x == 0u && f == 0u) {
                r = sign;
            } else {
                x = (x > 1200u) ? 1200u : x; /* too large, and as far as vf_pack counts */
                r = vf_pack(sign, f | ((x != 0u) ? UINT64_C(1) << 52 : 0u),
                            (x != 0u) ? (int32_t)x - 1075 : -1074, &fl);
            }
            s[d] = r;
            *fpscr |= vfp_flags(r, fl, x < 897u);
            return true;
        }
        vfp_cmp(vd, vm, UINT64_C(0x7FF0000000000000), top, fpscr);
        return true;
    }
    if (t && o1 == 7u) { /* VRINTA to M, VCVTA to M: which in two bits */
        static const uint32_t k_rm[4] = {EMU_IR_FRM_RMM, EMU_IR_FRM_RNE, EMU_IR_FRM_RUP,
                                         EMU_IR_FRM_RDN};

        if (opc2 < 8u || !op) {
            return false;
        }
        if (opc2 < 12u) {
            s[d] = vfp_rint(s[m], k_rm[opc2 & 3u], false, fpscr);
            return !top;
        }
        r = vf_to_int(s[m], top, k_rm[opc2 & 3u], &fl);
        s[d] = vf_is_nan(s[m]) ? 0u : r;
        *fpscr |= vfp_flags(0u, fl, false);
        return true;
    }
    if (t) {
        if (o1 != 4u) {
            return false;
        }
        s[d] = vfp_minmax(op ? EMU_IR_VF_MIN : EMU_IR_VF_MAX, s[n], s[m], fpscr);
        return true;
    }
    switch (o1) {
    case 0u: /* VMLA, VMLS: rounded twice */
        r = vfp_mul(s[n], s[m], fpscr);
        s[d] = vfp_add(s[d], op ? r ^ VF_NEG : r, fpscr);
        return true;
    case 1u: /* VNMLA, VNMLS */
        r = vfp_mul(s[n], s[m], fpscr);
        s[d] = vfp_add(s[d] ^ VF_NEG, op ? r ^ VF_NEG : r, fpscr);
        return true;
    case 2u: /* VMUL, VNMUL */
        r = vfp_mul(s[n], s[m], fpscr);
        s[d] = op ? r ^ VF_NEG : r; /* a NaN's sign as well */
        return true;
    case 5u: /* VFNMA, VFNMS */
        s[d] = vfp_fma(op ? s[n] ^ VF_NEG : s[n], s[m], s[d] ^ VF_NEG, fpscr);
        return true;
    case 6u: /* VFMA, VFMS */
        s[d] = vfp_fma(op ? s[n] ^ VF_NEG : s[n], s[m], s[d], fpscr);
        return true;
    case 3u: /* VADD, VSUB */
        s[d] = vfp_add(s[n], op ? s[m] ^ VF_NEG : s[m], fpscr);
        return true;
    case 4u:
        s[d] = vfp_div(s[n], s[m], fpscr);
        return !op;
    case 7u:
        break;
    default:
        return false;
    }
    switch (opc2) {
    case 1u: /* VSQRT */
        s[d] = vf_ref_arith(EMU_IR_VF_SQRT, s[m], 0u, 0u, &fl);
        break;
    case 4u:
    case 5u: /* VCMP, with zero */
        vfp_cmp((uint64_t)s[d] << 32, opc2 == 5u ? 0u : (uint64_t)s[m] << 32,
                (uint64_t)VF_INF << 32, top, fpscr);
        return true;
    case 6u: /* VRINTR, and VRINTZ with bit 7 */
        s[d] = vfp_rint(s[m], top ? EMU_IR_FRM_RTZ : EMU_IR_FRM_RNE, false, fpscr);
        return true;
    case 10u:
    case 11u:
    case 14u:
    case 15u: { /* fixed point, in place: bit 7 a word of it, and Vm its length */
        const uint32_t bits = top ? 32u : 16u, f = bits - (((w << 1) & 30u) | ((w >> 5) & 1u));
        const bool sgn = (opc2 & 1u) == 0u;

        if (opc2 >= 14u) {
            s[d] = vfp_to_fixed(s[d], bits, f, sgn, fpscr);
            return true;
        }
        r = top ? s[d] : sgn ? (uint32_t)(int32_t)(int16_t)s[d] : s[d] & 0xFFFFu;
        r = vf_from_int(r, sgn, EMU_IR_FRM_RNE, &fl);
        s[d] = (r != 0u) ? r - (f << 23) : 0u;
        break;
    }
    case 7u: /* VRINTX; VCVT.F64.F32: exact */
        if (top) {
            const uint32_t v = s[m], a = v & ~VF_NEG;
            uint64_t x;

            if (vf_is_nan(v)) {
                x = UINT64_C(0x7FF8000000000000);
                fl = vf_is_snan(v) ? EMU_IR_FE_INVALID : 0u;
            } else if (a >= VF_INF) {
                x = UINT64_C(0x7FF0000000000000);
            } else if (a == 0u) {
                x = 0u;
            } else {
                int32_t e;
                uint64_t f = vf_sig(v, &e);
                const uint32_t up = 52u - vf_first(f);

                f <<= up;
                x = ((uint64_t)(uint32_t)(e - (int32_t)up + 52 + 1022) << 52) + f;
            }
            if (!vf_is_nan(v)) {
                x |= (uint64_t)(v & VF_NEG) << 32;
            }
            s[d & 30u] = (uint32_t)x;
            s[(d & 30u) + 1u] = (uint32_t)(x >> 32);
            break;
        }
        s[d] = vfp_rint(s[m], EMU_IR_FRM_RNE, true, fpscr);
        return true;
    case 8u: /* from an integer: a word, signed with bit 7 */
        s[d] = vf_from_int(s[m], top, EMU_IR_FRM_RNE, &fl);
        break;
    case 12u:
    case 13u: /* to one, toward zero with bit 7 */
        r = vf_to_int(s[m], opc2 == 13u, top ? EMU_IR_FRM_RTZ : EMU_IR_FRM_RNE, &fl);
        s[d] = vf_is_nan(s[m]) ? 0u : r;
        break;
    default:
        return false;
    }
    *fpscr |= vfp_flags(0u, fl, false);
    return true;
}

#endif /* VFP_REF_H */
