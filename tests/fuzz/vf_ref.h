/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vf_ref.h - EMU_IR_VFOP's operations that are not arithmetic, from the
 * bits: no floating-point type here, so nothing of the FPU a lowering
 * uses, nor of the frontend's own arithmetic. For fuzz_ir.c, whose board
 * replay it runs in on the M7, and for test_ir.c.
 */
#ifndef VF_REF_H
#define VF_REF_H

#include <stdbool.h>
#include <stdint.h>

#include "emu/emu_ir.h"

static inline bool vf_is_nan(uint32_t a)
{
    return (a & 0x7FFFFFFFu) > 0x7F800000u;
}

static inline bool vf_is_snan(uint32_t a)
{
    return vf_is_nan(a) && (a & 0x00400000u) == 0u;
}

/* One more than q, or q: the rounding of q + rem / 2^s, sign apart. */
static inline uint64_t vf_round(uint64_t q, uint64_t rem, uint32_t s, bool neg,
                                uint32_t rm)
{
    const uint64_t half = (s != 0u) ? (uint64_t)1u << (s - 1u) : 0u;
    bool up = false;

    if (rem == 0u) {
        return q;
    }
    switch (rm) {
    case EMU_IR_FRM_RNE: up = rem > half || (rem == half && (q & 1u) != 0u); break;
    case EMU_IR_FRM_RDN: up = neg; break;
    case EMU_IR_FRM_RUP: up = !neg; break;
    case EMU_IR_FRM_RMM: up = rem >= half; break;
    default: break; /* toward zero */
    }
    return q + (up ? 1u : 0u);
}

/* The value as an integer: RISC-V's fcvt.w[u].s. */
static inline uint32_t vf_to_int(uint32_t a, bool sgn, uint32_t rm, uint32_t *flags)
{
    const bool neg = (a >> 31) != 0u;
    const uint32_t e = (a >> 23) & 0xFFu;
    const uint64_t m = (a & 0x7FFFFFu) | ((e != 0u) ? 0x800000u : 0u);
    const uint64_t top = sgn ? (neg ? 0x80000000u : 0x7FFFFFFFu) : (neg ? 0u : 0xFFFFFFFFu);
    uint64_t q, rem = 0u;

    if (vf_is_nan(a)) {
        *flags |= EMU_IR_FE_INVALID;
        return sgn ? 0x7FFFFFFFu : 0xFFFFFFFFu;
    }
    if (e >= 150u) {
        q = (e - 150u > 32u) ? (uint64_t)1u << 40 : m << (e - 150u);
    } else {
        const uint32_t s = 150u - ((e != 0u) ? e : 1u);
        const uint32_t c = (s > 40u) ? 40u : s; /* past 24 bits: below a half */

        q = (s > 40u) ? 0u : m >> s;
        rem = m & (((uint64_t)1u << c) - 1u);
        q = vf_round(q, rem, c, neg, rm);
    }
    if (q > top) {
        *flags |= EMU_IR_FE_INVALID;
        return (uint32_t)(sgn && neg ? 0x80000000u : top);
    }
    if (rem != 0u) {
        *flags |= EMU_IR_FE_INEXACT;
    }
    return neg ? 0u - (uint32_t)q : (uint32_t)q;
}

/* The single nearest an integer: fcvt.s.w[u]. */
static inline uint32_t vf_from_int(uint32_t a, bool sgn, uint32_t rm, uint32_t *flags)
{
    const bool neg = sgn && (a >> 31) != 0u;
    uint64_t q = neg ? 0u - a : a;
    uint32_t n = 0u;

    if (q == 0u) {
        return 0u;
    }
    while ((q >> n) > 1u) {
        n++; /* the leading bit's place */
    }
    if (n > 23u) {
        const uint32_t s = n - 23u;
        const uint64_t rem = q & (((uint64_t)1u << s) - 1u);

        q = vf_round(q >> s, rem, s, neg, rm);
        *flags |= (rem != 0u) ? EMU_IR_FE_INEXACT : 0u;
    } else {
        q <<= 23u - n;
    }
    /* a carry out of the significand goes into the exponent by the sum */
    return (neg ? 0x80000000u : 0u) | (uint32_t)(((uint64_t)(n + 126u) << 23) + q);
}

/* Whether op is one of these, and its answer. */
static inline bool vf_ref_more(uint32_t op, uint32_t a, uint32_t b, uint32_t rm,
                               uint32_t *flags, uint32_t *out)
{
    const uint32_t s = 0x80000000u;

    switch (op) {
    case EMU_IR_VF_MIN:
    case EMU_IR_VF_MAX: {
        /* in order, -0 just below +0 */
        const int64_t ka = (a & s) ? -(int64_t)(a & ~s) - 1 : (int64_t)a;
        const int64_t kb = (b & s) ? -(int64_t)(b & ~s) - 1 : (int64_t)b;

        if (vf_is_snan(a) || vf_is_snan(b)) {
            *flags |= EMU_IR_FE_INVALID;
        }
        *out = (vf_is_nan(a) && vf_is_nan(b)) ? 0x7FC00000u
               : vf_is_nan(a)                 ? b
               : vf_is_nan(b)                 ? a
               : ((ka < kb) == (op == EMU_IR_VF_MIN)) ? a
                                                      : b;
        return true;
    }
    case EMU_IR_VF_SGNJ: *out = (a & ~s) | (b & s); return true;
    case EMU_IR_VF_SGNJN: *out = (a & ~s) | (~b & s); return true;
    case EMU_IR_VF_SGNJX: *out = a ^ (b & s); return true;
    case EMU_IR_VF_TO_I: *out = vf_to_int(a, true, rm, flags); return true;
    case EMU_IR_VF_TO_U: *out = vf_to_int(a, false, rm, flags); return true;
    case EMU_IR_VF_TO_I16:
    case EMU_IR_VF_TO_U16: {
        /* the 32-bit answer where it fits, or invalid and nothing else */
        const bool sgn = op == EMU_IR_VF_TO_I16;
        uint32_t f = 0u;
        const uint32_t v = vf_to_int(a, sgn, rm, &f);
        const int64_t w = sgn ? (int64_t)(int32_t)v : (int64_t)v;
        const int64_t lo = sgn ? -32768 : 0, hi = sgn ? 32767 : 65535;

        if (w < lo || w > hi) {
            f = EMU_IR_FE_INVALID;
        }
        *flags |= f;
        *out = (uint32_t)((w < lo) ? lo : (w > hi) ? hi : w) & 0xFFFFu;
        return true;
    }
    case EMU_IR_VF_FROM_I: *out = vf_from_int(a, true, rm, flags); return true;
    case EMU_IR_VF_FROM_U: *out = vf_from_int(a, false, rm, flags); return true;
    default: return false;
    }
}

#endif /* VF_REF_H */
