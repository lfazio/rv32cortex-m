/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vf_ref.h - EMU_IR_VFOP's operations from the bits, answer and flags: no
 * floating-point type here, so nothing of the FPU a lowering uses, nor of
 * the frontend's own arithmetic. For fuzz_ir.c, whose replay it runs in on
 * the boards and on our own Cortex-Ms, and for test_ir.c.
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

#define VF_QNAN 0x7FC00000u
#define VF_INF 0x7F800000u
#define VF_NEG 0x80000000u
#define VF_ONE 0x3F800000u

/* m * 2^e to the nearest single, m not 0 and under 2^63, its last bit set if
 * anything was lost below it. Tiny is what RISC-V says it is: after rounding,
 * as if the exponent had no end. */
static inline uint32_t vf_pack(uint32_t sign, uint64_t m, int32_t e, uint32_t *flags)
{
    uint32_t drop = 39u;
    bool tiny = false;

    while ((m >> 62) == 0u) {
        m <<= 1;
        e--;
    }
    e += 62; /* the first bit's */
    if (e < -126) {
        tiny = e != -127 || vf_round(m >> 39, m & (((uint64_t)1u << 39) - 1u), 39u, false,
                                     EMU_IR_FRM_RNE) != 1u << 24;
        drop += (uint32_t)(-126 - e);
    }
    if (drop > 63u) { /* under half the least there is */
        *flags |= EMU_IR_FE_INEXACT | EMU_IR_FE_UNDERFLOW;
        return sign;
    }

    const uint64_t rem = m & (((uint64_t)1u << drop) - 1u);
    const uint32_t q = (uint32_t)vf_round(m >> drop, rem, drop, false, EMU_IR_FRM_RNE);

    if (rem != 0u) {
        *flags |= EMU_IR_FE_INEXACT | (tiny ? EMU_IR_FE_UNDERFLOW : 0u);
    }
    if (e < -126) {
        return sign | q;
    }

    const uint32_t r = ((uint32_t)(e + 126) << 23) + q;

    if (r >= VF_INF) {
        *flags |= EMU_IR_FE_INEXACT | EMU_IR_FE_OVERFLOW;
        return sign | VF_INF;
    }
    return sign | r;
}

/* A finite number's significand, and the exponent of its last bit. */
static inline uint64_t vf_sig(uint32_t a, int32_t *e)
{
    const uint32_t x = (a >> 23) & 0xFFu;

    *e = (x != 0u) ? (int32_t)x - 150 : -149;
    return (a & 0x7FFFFFu) | ((x != 0u) ? 0x800000u : 0u);
}

static inline uint32_t vf_first(uint64_t m)
{
    uint32_t n = 0u;

    while ((m >> n) > 1u) {
        n++;
    }
    return n;
}

/* a * b + c. */
static inline uint32_t vf_fma(uint32_t a, uint32_t b, uint32_t c, uint32_t *flags)
{
    const uint32_t ma = a & ~VF_NEG, mb = b & ~VF_NEG, mc = c & ~VF_NEG;
    const uint32_t sp = (a ^ b) & VF_NEG, sc = c & VF_NEG;
    int32_t ea, eb, ex, ey;

    if (vf_is_snan(a) || vf_is_snan(b) || vf_is_snan(c)) {
        *flags |= EMU_IR_FE_INVALID;
    }
    if ((ma == VF_INF && mb == 0u) || (ma == 0u && mb == VF_INF)) {
        *flags |= EMU_IR_FE_INVALID; /* whatever c is */
        return VF_QNAN;
    }
    if (vf_is_nan(a) || vf_is_nan(b) || vf_is_nan(c)) {
        return VF_QNAN;
    }
    if (ma == VF_INF || mb == VF_INF) {
        if (mc == VF_INF && sc != sp) {
            *flags |= EMU_IR_FE_INVALID;
            return VF_QNAN;
        }
        return sp | VF_INF;
    }
    if (mc == VF_INF) {
        return c;
    }

    uint64_t x = vf_sig(a, &ea) * vf_sig(b, &eb), y = vf_sig(c, &ey);
    uint32_t sx = sp, sy = sc;

    ex = ea + eb;
    if (x == 0u) {
        return (y != 0u || sp == sc) ? c : 0u; /* +0 of two that differ */
    }
    if (y == 0u) {
        return vf_pack(sp, x, ex, flags);
    }
    if ((int32_t)vf_first(y) + ey > (int32_t)vf_first(x) + ex) {
        const uint64_t m = x;
        const int32_t e = ex;

        x = y, ex = ey, sx = sc;
        y = m, ey = e, sy = sp;
    }

    const uint32_t up = 61u - vf_first(x); /* room for a carry */

    x <<= up;
    ex -= (int32_t)up;
    if (ey >= ex) {
        y <<= ey - ex;
    } else {
        const uint32_t d = (uint32_t)(ex - ey);

        y = (d > 63u) ? 1u : (y >> d) | (((y & (((uint64_t)1u << d) - 1u)) != 0u) ? 1u : 0u);
    }
    if (sx == sy) {
        return vf_pack(sx, x + y, ex, flags);
    }
    if (x == y) {
        return 0u;
    }
    return (x > y) ? vf_pack(sx, x - y, ex, flags) : vf_pack(sy, y - x, ex, flags);
}

static inline uint32_t vf_div(uint32_t a, uint32_t b, uint32_t *flags)
{
    const uint32_t ma = a & ~VF_NEG, mb = b & ~VF_NEG, s = (a ^ b) & VF_NEG;
    int32_t ea, eb;

    if (vf_is_snan(a) || vf_is_snan(b)) {
        *flags |= EMU_IR_FE_INVALID;
    }
    if (vf_is_nan(a) || vf_is_nan(b)) {
        return VF_QNAN;
    }
    if (ma == mb && (ma == 0u || ma == VF_INF)) {
        *flags |= EMU_IR_FE_INVALID;
        return VF_QNAN;
    }
    if (ma == VF_INF || mb == 0u) {
        *flags |= (ma != VF_INF) ? EMU_IR_FE_DIVBYZERO : 0u;
        return s | VF_INF;
    }
    if (ma == 0u || mb == VF_INF) {
        return s;
    }

    uint64_t x = vf_sig(a, &ea);
    const uint64_t y = vf_sig(b, &eb);
    const uint32_t up = 61u - vf_first(x);

    x <<= up;
    return vf_pack(s, (x / y) | ((x % y != 0u) ? 1u : 0u), ea - (int32_t)up - eb, flags);
}

static inline uint32_t vf_sqrt(uint32_t a, uint32_t *flags)
{
    int32_t e;
    uint64_t q = 0u;

    if (vf_is_nan(a)) {
        *flags |= vf_is_snan(a) ? EMU_IR_FE_INVALID : 0u;
        return VF_QNAN;
    }
    if ((a & ~VF_NEG) == 0u || a == VF_INF) {
        return a;
    }
    if ((a & VF_NEG) != 0u) {
        *flags |= EMU_IR_FE_INVALID;
        return VF_QNAN;
    }

    uint64_t m = vf_sig(a, &e);
    uint32_t up = 60u - vf_first(m);

    up += (uint32_t)(e - (int32_t)up) & 1u; /* an even exponent */
    m <<= up;
    e -= (int32_t)up;
    for (uint32_t i = 31u; i-- > 0u;) {
        const uint64_t t = q | ((uint64_t)1u << i);

        q = (t * t <= m) ? t : q;
    }
    return vf_pack(0u, (q << 1) | ((q * q != m) ? 1u : 0u), e / 2 - 1, flags);
}

/* The arithmetic, EMU_IR_VF_ADD to NMSUB, rounded to the nearest. */
static inline uint32_t vf_ref_arith(uint32_t op, uint32_t a, uint32_t b, uint32_t c,
                                    uint32_t *flags)
{
    switch (op) {
    case EMU_IR_VF_ADD: return vf_fma(a, VF_ONE, b, flags);
    case EMU_IR_VF_SUB: return vf_fma(a, VF_ONE, b ^ VF_NEG, flags);
    case EMU_IR_VF_RSUB: return vf_fma(b, VF_ONE, a ^ VF_NEG, flags);
    case EMU_IR_VF_MUL: return vf_fma(a, b, (a ^ b) & VF_NEG, flags);
    case EMU_IR_VF_DIV: return vf_div(a, b, flags);
    case EMU_IR_VF_RDIV: return vf_div(b, a, flags);
    case EMU_IR_VF_SQRT: return vf_sqrt(a, flags);
    case EMU_IR_VF_MACC: return vf_fma(b, a, c, flags);
    case EMU_IR_VF_NMACC: return vf_fma(b ^ VF_NEG, a, c ^ VF_NEG, flags);
    case EMU_IR_VF_MSAC: return vf_fma(b, a, c ^ VF_NEG, flags);
    case EMU_IR_VF_NMSAC: return vf_fma(b ^ VF_NEG, a, c, flags);
    case EMU_IR_VF_MADD: return vf_fma(b, c, a, flags);
    case EMU_IR_VF_NMADD: return vf_fma(b ^ VF_NEG, c, a ^ VF_NEG, flags);
    case EMU_IR_VF_MSUB: return vf_fma(b, c, a ^ VF_NEG, flags);
    default: return vf_fma(b ^ VF_NEG, c, a, flags); /* NMSUB */
    }
}

/* Whether op is none of those nor a compare, and its answer. */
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
