/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_rv_zfh.c - half precision against exact integers.
 *
 * Every finite half is a whole number of 2^-24, so every sum, product and
 * multiply-add of them is a whole number that 128 bits hold, and a quotient or
 * a root is one with a remainder. The model below works there and rounds once,
 * by the specification's words: it shares nothing with SoftFloat, which is
 * what the core computes with -- and Sail and Spike too, so that the
 * architecture's tests are no second reading of the arithmetic.
 */

#include <stdio.h>
#include <string.h>

#include "emu/emu_bus.h"
#include "rv32/rv_csr.h"
#include "rv32/rv_decode.h"
#include "rv32/rv_hart.h"

#include "tests.h"

#if RV_EXT_ZFH && defined(__SIZEOF_INT128__)

__extension__ typedef unsigned __int128 u128;
__extension__ typedef __int128 s128;

#define H_NAN 0x7E00u
#define H_INF 0x7C00u
#define NX 1u
#define UF 2u
#define OF 4u
#define DZ 8u
#define NV 16u

static rv_hart_t g_h;
static emu_bus_t g_b;
static uint64_t g_ram[2];
static uint32_t g_seed = 0x2545F491u;

static uint32_t rnd(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed;
}

/* ---- the model ------------------------------------------------------- */

static bool is_nan(uint32_t h) { return (h & 0x7FFFu) > H_INF; }
static bool is_snan(uint32_t h) { return is_nan(h) && (h & 0x200u) == 0u; }
static bool is_inf(uint32_t h) { return (h & 0x7FFFu) == H_INF; }

/* A finite half's magnitude in units of 2^-24. */
static uint64_t mag(uint32_t h)
{
    const uint32_t e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;

    return (e == 0u) ? m : (uint64_t)(m | 0x400u) << (e - 1u);
}

static int top(u128 v)
{
    int n = -1;

    while (v != 0u) {
        v >>= 1;
        n++;
    }
    return n;
}

/* v * 2^-shift, and whether there was more under it, as a whole number. */
static u128 whole(bool neg, u128 v, int shift, bool more, uint32_t rm, bool *inexact)
{
    u128 m, rest, half;
    bool up = false;

    if (shift <= 0) {
        *inexact = more;
        return v << -shift;
    }
    if (shift > 127) {
        m = 0u;
        rest = (v != 0u || more) ? 1u : 0u;
        half = 2u;
    } else {
        m = v >> shift;
        rest = v - (m << shift);
        half = (u128)1u << (shift - 1);
    }
    *inexact = rest != 0u || more;
    switch (rm) {
    case FRM_RNE:
        up = rest > half || (rest == half && (more || (m & 1u) != 0u));
        break;
    case FRM_RTZ:
        break;
    case FRM_RDN:
        up = neg && *inexact;
        break;
    case FRM_RUP:
        up = !neg && *inexact;
        break;
    default:
        up = rest >= half; /* RMM */
        break;
    }
    return m + (up ? 1u : 0u);
}

/* (-1)^neg * v * 2^-unit, with something more under it, as a half. */
static uint32_t round_half(bool neg, u128 v, int unit, bool more, uint32_t rm, uint32_t *fl)
{
    const uint32_t sign = neg ? 0x8000u : 0u;
    bool inexact;
    int e;
    u128 m;

    if (v == 0u && !more) {
        return sign;
    }
    e = top(v) - unit; /* v is in [2^e, 2^(e+1)) */

    /* as if the exponent had no end */
    m = whole(neg, v, e - 10 + unit, more, rm, &inexact);
    if (m == 2048u) {
        m = 1024u;
        e++;
    }
    if (e > 15) {
        const bool inf = rm == FRM_RNE || rm == FRM_RMM || (rm == FRM_RUP && !neg) ||
                         (rm == FRM_RDN && neg);

        *fl |= OF | NX;
        return sign | (inf ? H_INF : H_INF - 1u);
    }
    if (e >= -14) {
        *fl |= inexact ? NX : 0u;
        return sign | (uint32_t)(((e + 15) << 10) + (int)(uint32_t)(m - 1024u));
    }
    /* tiny: again, in the subnormals' unit */
    m = whole(neg, v, unit - 24, more, rm, &inexact);
    *fl |= inexact ? (NX | UF) : 0u;
    return sign | (uint32_t)m;
}

static uint32_t nan_of(bool signalling, uint32_t *fl)
{
    *fl |= signalling ? NV : 0u;
    return H_NAN;
}

/* a * b + c; a sum is 1 * a + b and a product has its own zero. */
static uint32_t m_fma(uint32_t a, uint32_t b, uint32_t c, uint32_t rm, uint32_t *fl)
{
    const bool np = ((a ^ b) & 0x8000u) != 0u, nc = (c & 0x8000u) != 0u;

    if ((is_inf(a) && (b & 0x7FFFu) == 0u) || (is_inf(b) && (a & 0x7FFFu) == 0u)) {
        return nan_of(true, fl);
    }
    if (is_nan(a) || is_nan(b) || is_nan(c)) {
        return nan_of(is_snan(a) || is_snan(b) || is_snan(c), fl);
    }
    if (is_inf(a) || is_inf(b)) {
        if (is_inf(c) && np != nc) {
            return nan_of(true, fl);
        }
        return H_INF | (np ? 0x8000u : 0u);
    }
    if (is_inf(c)) {
        return c;
    }

    const s128 p = (s128)((u128)mag(a) * mag(b)), q = (s128)((u128)mag(c) << 24);
    const s128 s = (np ? -p : p) + (nc ? -q : q);

    if (s == 0) { /* of one sign, that; else +0, and -0 when rounding down */
        return (p == 0 && q == 0 && np == nc) ? (np ? 0x8000u : 0u)
               : (rm == FRM_RDN)              ? 0x8000u
                                              : 0u;
    }
    return round_half(s < 0, (u128)(s < 0 ? -s : s), 48, false, rm, fl);
}

static uint32_t m_mul(uint32_t a, uint32_t b, uint32_t rm, uint32_t *fl)
{
    const bool neg = ((a ^ b) & 0x8000u) != 0u;

    if (is_nan(a) || is_nan(b) || is_inf(a) || is_inf(b)) {
        return m_fma(a, b, 0u, rm, fl);
    }
    return round_half(neg, (u128)mag(a) * mag(b), 48, false, rm, fl);
}

static uint32_t m_div(uint32_t a, uint32_t b, uint32_t rm, uint32_t *fl)
{
    const uint32_t sign = (a ^ b) & 0x8000u;

    if (is_nan(a) || is_nan(b)) {
        return nan_of(is_snan(a) || is_snan(b), fl);
    }
    if (is_inf(a)) {
        return is_inf(b) ? nan_of(true, fl) : (sign | H_INF);
    }
    if (is_inf(b)) {
        return sign;
    }
    if (mag(b) == 0u) {
        if (mag(a) == 0u) {
            return nan_of(true, fl);
        }
        *fl |= DZ;
        return sign | H_INF;
    }

    const u128 n = (u128)mag(a) << 60;

    return round_half(sign != 0u, n / mag(b), 60, n % mag(b) != 0u, rm, fl);
}

static uint32_t m_sqrt(uint32_t a, uint32_t rm, uint32_t *fl)
{
    if (is_nan(a)) {
        return nan_of(is_snan(a), fl);
    }
    if ((a & 0x7FFFu) == 0u) {
        return a;
    }
    if ((a & 0x8000u) != 0u) {
        return nan_of(true, fl);
    }
    if (is_inf(a)) {
        return a;
    }

    /* sqrt(m * 2^-24) = sqrt(m * 2^56) * 2^-40, a bit at a time */
    const u128 n = (u128)mag(a) << 56;
    u128 r = 0u;

    for (int i = 50; i >= 0; i--) {
        const u128 t = r | ((u128)1u << i);

        if (t * t <= n) {
            r = t;
        }
    }
    return round_half(false, r, 40, r * r != n, rm, fl);
}

/* A half as an integer, which saturates. */
static uint32_t m_to_int(uint32_t a, bool is_signed, uint32_t rm, uint32_t *fl)
{
    const bool neg = (a & 0x8000u) != 0u && !is_nan(a);
    const uint32_t most = is_signed ? 0x7FFFFFFFu : 0xFFFFFFFFu;
    bool inexact;

    if (is_nan(a) || is_inf(a)) {
        *fl |= NV;
        return neg ? ~most : most;
    }

    const u128 v = whole(neg, mag(a), 24, false, rm, &inexact);

    if (neg && !is_signed && v != 0u) { /* nothing else is out of range */
        *fl |= NV;
        return 0u;
    }
    *fl |= inexact ? NX : 0u;
    return neg ? 0u - (uint32_t)v : (uint32_t)v;
}

/* ---- the core ---------------------------------------------------------- */

static uint32_t word(uint32_t f5, uint32_t rm, uint32_t rs2)
{
    return 0x53u | (4u << 7) | (rm << 12) | (1u << 15) | (rs2 << 20) | (2u << 25) | (f5 << 27);
}

static uint64_t box(uint32_t h) { return UINT64_C(0xFFFFFFFFFFFF0000) | h; }

/* f4 or x4 after one word, f1 to f3 and x1 set; every flag it raised in *fl */
static uint32_t run(uint32_t w, uint32_t a, uint32_t b, uint32_t c, uint32_t x, uint32_t *fl)
{
    uint32_t tval = 0u;

    g_h.f[1] = box(a);
    g_h.f[2] = box(b);
    g_h.f[3] = box(c);
    g_h.f[4] = 0u;
    g_h.x[1] = x;
    g_h.x[4] = 0u;
    g_h.fcsr = 0u;
    g_h.mstatus = (g_h.mstatus & ~MSTATUS_FS_MASK) | (2u << MSTATUS_FS_SHIFT);
    if (rv_hart_fp(&g_h, w, &tval) != RV_EXC_NONE) {
        *fl = 0xBADu;
        return 0xBADu;
    }
    *fl = g_h.fcsr & 0x1Fu;
    if (g_h.f[4] == 0u) { /* to an X register */
        CHECK_EQ(g_h.mstatus & MSTATUS_FS_MASK,
                 (*fl != 0u ? 3u : 2u) << MSTATUS_FS_SHIFT);
        return g_h.x[4];
    }
    CHECK_EQ(g_h.mstatus & MSTATUS_FS_MASK, 3u << MSTATUS_FS_SHIFT);
    CHECK_EQ64(g_h.f[4] >> 16, RV_EXT_D ? UINT64_C(0xFFFFFFFFFFFF) : 0xFFFFu);
    return (uint32_t)g_h.f[4] & 0xFFFFu;
}

static unsigned g_wrong;

static void same(const char *what, uint32_t a, uint32_t b, uint32_t c, uint32_t rm,
                 uint32_t got, uint32_t gfl, uint32_t want, uint32_t wfl)
{
    if (got == want && gfl == wfl) {
        return;
    }
    if (g_wrong++ < 10u) {
        printf("    %s %04x %04x %04x rm %u: %04x flags %02x, the model has %04x %02x\n", what,
               a, b, c, rm, got, gfl, want, wfl);
    }
}

static const uint16_t k_h[] = {
    0x0000u, 0x8000u, 0x0001u, 0x8001u, 0x0002u, 0x0003u, 0x01FFu, 0x0200u, 0x03FEu, 0x03FFu,
    0x83FFu, 0x0400u, 0x8400u, 0x0401u, 0x07FFu, 0x0800u, 0x1400u, 0x3800u, 0x37FFu, 0x3BFFu,
    0x3C00u, 0xBC00u, 0x3C01u, 0x3E00u, 0x4000u, 0x4200u, 0x4248u, 0x5140u, 0x63FFu, 0x6400u,
    0x7800u, 0x7BFEu, 0x7BFFu, 0xFBFFu, 0x7C00u, 0xFC00u, 0x7E00u, 0xFE00u, 0x7C01u, 0xFDFFu};
#define NH (sizeof k_h / sizeof k_h[0])

static void two(uint32_t a, uint32_t b, uint32_t rm)
{
    uint32_t g, w, got, want;

    got = run(word(0x00u, rm, 2u), a, b, 0u, 0u, &g);
    w = 0u;
    want = m_fma(0x3C00u, a, b, rm, &w);
    same("fadd.h", a, b, 0u, rm, got, g, want, w);

    got = run(word(0x01u, rm, 2u), a, b, 0u, 0u, &g);
    w = 0u;
    want = m_fma(0x3C00u, a, b ^ 0x8000u, rm, &w);
    same("fsub.h", a, b, 0u, rm, got, g, want, w);

    got = run(word(0x02u, rm, 2u), a, b, 0u, 0u, &g);
    w = 0u;
    want = m_mul(a, b, rm, &w);
    same("fmul.h", a, b, 0u, rm, got, g, want, w);

    got = run(word(0x03u, rm, 2u), a, b, 0u, 0u, &g);
    w = 0u;
    want = m_div(a, b, rm, &w);
    same("fdiv.h", a, b, 0u, rm, got, g, want, w);
}

static void three(uint32_t a, uint32_t b, uint32_t c, uint32_t rm)
{
    /* fmadd, fmsub, fnmsub, fnmadd: what each negates */
    static const uint16_t k_neg[4][2] = {{0u, 0u}, {0u, 0x8000u}, {0x8000u, 0u}, {0x8000u, 0x8000u}};
    static const char *const k_name[4] = {"fmadd.h", "fmsub.h", "fnmsub.h", "fnmadd.h"};

    for (uint32_t k = 0u; k < 4u; k++) {
        const uint32_t insn = 0x43u | (k << 2) | (4u << 7) | (rm << 12) | (1u << 15) |
                              (2u << 20) | (2u << 25) | (3u << 27);
        uint32_t g, w = 0u;
        const uint32_t got = run(insn, a, b, c, 0u, &g);
        const uint32_t want = m_fma(a ^ k_neg[k][0], b, c ^ k_neg[k][1], rm, &w);

        same(k_name[k], a, b, c, rm, got, g, want, w);
    }
}

/* Each comparison and each choice, by the numbers' order. */
static void order(uint32_t a, uint32_t b)
{
    const bool nan = is_nan(a) || is_nan(b), snan = is_snan(a) || is_snan(b);
    const int64_t x = (a & 0x8000u) != 0u ? -(int64_t)(a & 0x7FFFu) : (int64_t)(a & 0x7FFFu);
    const int64_t y = (b & 0x8000u) != 0u ? -(int64_t)(b & 0x7FFFu) : (int64_t)(b & 0x7FFFu);
    const uint32_t is[3] = {x <= y, x < y, x == y};
    uint32_t g, got;

    for (uint32_t k = 0u; k < 3u; k++) {
        got = run(word(0x14u, k, 2u), a, b, 0u, 0u, &g);
        same("fle/flt/feq.h", a, b, 0u, k, got, g, nan ? 0u : is[k],
             (snan || (nan && k != 2u)) ? NV : 0u);
    }
    for (uint32_t k = 0u; k < 2u; k++) {
        const bool first = (x != y) ? ((x < y) == (k == 0u))
                                    : ((a & 0x8000u) != 0u) == (k == 0u);
        const uint32_t want = (is_nan(a) && is_nan(b)) ? H_NAN
                              : is_nan(a)              ? b
                              : is_nan(b)              ? a
                              : first                  ? a
                                                       : b;

        got = run(word(0x05u, k, 2u), a, b, 0u, 0u, &g);
        same("fmin/fmax.h", a, b, 0u, k, got, g, want, snan ? NV : 0u);
    }
    for (uint32_t k = 0u; k < 3u; k++) {
        const uint32_t sign = (k == 0u) ? b : (k == 1u) ? ~b : (a ^ b);

        got = run(word(0x04u, k, 2u), a, b, 0u, 0u, &g);
        same("fsgnj.h", a, b, 0u, k, got, g, (a & 0x7FFFu) | (sign & 0x8000u), 0u);
    }
}

/* FCVT.S.H and FCVT.D.H, which are exact: no flag but a signalling NaN's, and
 * none of the instruction before, a root of -1. */
static void wider(uint32_t a)
{
    const uint64_t m = mag(a);

    for (unsigned d = 0u; d < 1u + RV_EXT_D; d++) {
        const unsigned frac = d != 0u ? 52u : 23u;
        const uint64_t ones = d != 0u ? 0x7FFu : 0xFFu;
        uint64_t want = (uint64_t)((a >> 15) & 1u) << (d != 0u ? 63 : 31);
        uint32_t tval, fl;

        if (is_nan(a)) {
            want = (ones << frac) | (UINT64_C(1) << (frac - 1u));
        } else if (is_inf(a)) {
            want |= ones << frac;
        } else if (m != 0u) { /* 1.f * 2^(top - 24), its leading 1 into the exponent */
            want |= ((ones >> 1) + (uint64_t)top(m) - 25u) << frac;
            want += (uint64_t)(((u128)m << frac) >> top(m));
        }
        (void)run(word(0x0Bu, 0u, 0u), 0xBC00u, 0u, 0u, 0u, &fl);
        g_h.f[1] = box(a);
        g_h.fcsr = 0u;
        CHECK_EQ(rv_hart_fp(&g_h, word(0x08u, 0u, 2u) ^ ((2u ^ d) << 25), &tval), RV_EXC_NONE);
        CHECK_EQ64(g_h.f[4], (d != 0u || !RV_EXT_D) ? want : want | UINT64_C(0xFFFFFFFF00000000));
        CHECK_EQ(g_h.fcsr, is_snan(a) ? 0x10u : 0u);
    }
}

/* Every half there is. */
static void test_one(void)
{
    for (uint32_t a = 0u; a < 0x10000u; a++) {
        const uint32_t m = a & 0x7FFFu;
        const bool neg = (a & 0x8000u) != 0u;
        const uint32_t cls = is_nan(a)       ? (is_snan(a) ? 8u : 9u)
                             : m == H_INF    ? (neg ? 0u : 7u)
                             : m == 0u       ? (neg ? 3u : 4u)
                             : m < 0x0400u   ? (neg ? 2u : 5u)
                                             : (neg ? 1u : 6u);
        uint32_t g, w, got, want;

        got = run(word(0x1Cu, 1u, 0u), a, 0u, 0u, 0u, &g);
        same("fclass.h", a, 0u, 0u, 0u, got, g, 1u << cls, 0u);
        wider(a);
        for (uint32_t rm = 0u; rm < 5u; rm++) {
            got = run(word(0x0Bu, rm, 0u), a, 0u, 0u, 0u, &g);
            w = 0u;
            want = m_sqrt(a, rm, &w);
            same("fsqrt.h", a, 0u, 0u, rm, got, g, want, w);
            for (uint32_t u = 0u; u < 2u; u++) {
                got = run(word(0x18u, rm, u), a, 0u, 0u, 0u, &g);
                w = 0u;
                want = m_to_int(a, u == 0u, rm, &w);
                same(u != 0u ? "fcvt.wu.h" : "fcvt.w.h", a, 0u, 0u, rm, got, g, want, w);
            }
        }
    }
}

static void test_two(void)
{
    for (unsigned i = 0u; i < NH; i++) {
        for (unsigned j = 0u; j < NH; j++) {
            order(k_h[i], k_h[j]);
            for (uint32_t rm = 0u; rm < 5u; rm++) {
                two(k_h[i], k_h[j], rm);
            }
        }
    }
    for (unsigned n = 0u; n < 400000u; n++) {
        const uint32_t r = rnd();

        two(r & 0xFFFFu, r >> 16, n % 5u);
        if (n % 8u == 0u) {
            order(r & 0xFFFFu, r >> 16);
        }
    }
}

static void test_three(void)
{
    for (unsigned i = 0u; i < NH; i++) {
        for (unsigned j = 0u; j < NH; j++) {
            for (unsigned k = 0u; k < NH; k++) {
                three(k_h[i], k_h[j], k_h[k], (i + j + k) % 5u);
            }
        }
    }
    for (unsigned n = 0u; n < 300000u; n++) {
        const uint32_t r = rnd(), a = r & 0xFFFFu, b = r >> 16;
        uint32_t c = rnd() & 0xFFFFu, fl = 0u;

        if ((n & 1u) != 0u) { /* the product less itself, or near it */
            c = (m_mul(a, b, FRM_RNE, &fl) + (c & 3u) - 1u) ^ ((c & 4u) << 13);
            c &= 0xFFFFu;
        }
        three(a, b, c, n % 5u);
    }
}

/* From an integer, and from the two wider formats: each rounds. */
static void test_to_half(void)
{
    static const uint32_t k_x[] = {0u,      1u,      0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, 2047u,
                                   2048u,   2049u,   2050u,       2051u,       65504u,      65519u,
                                   65520u,  65535u,  65536u,      0xFFFF0010u, 0xFFFF000Fu, 4098u,
                                   32775u,  32776u,  32777u};

    for (unsigned n = 0u; n < 200000u; n++) {
        const uint32_t rm = n % 5u;
        const unsigned at = n / 5u;
        const uint32_t x = (at < sizeof k_x / sizeof k_x[0]) ? k_x[at] : rnd() >> (rnd() & 31u);
        uint32_t g, w = 0u, got, want;
        const bool neg = (x >> 31) != 0u;

        got = run(word(0x1Au, rm, 0u), 0u, 0u, 0u, x, &g);
        want = round_half(neg, neg ? 0u - x : x, 0, false, rm, &w);
        same("fcvt.h.w", x >> 16, x & 0xFFFFu, 0u, rm, got, g, want, w);
        got = run(word(0x1Au, rm, 1u), 0u, 0u, 0u, x, &g);
        w = 0u;
        want = round_half(false, x, 0, false, rm, &w);
        same("fcvt.h.wu", x >> 16, x & 0xFFFFu, 0u, rm, got, g, want, w);

        /* a single from 2^-30 to 2^18, its low bits few or a half's tie */
        const uint32_t r = rnd();
        uint32_t s = ((r & 1u) << 31) | ((97u + (r >> 1) % 48u) << 23) | (rnd() & 0x7FFFFFu);

        if ((r & 0x10000u) != 0u) {
            s &= 0xFFFFF000u;
        }

        const int e = (int)((s >> 23) & 0xFFu) - 127;
        uint32_t tval = 0u;

        g_h.f[1] = UINT64_C(0xFFFFFFFF00000000) | s;
        g_h.fcsr = 0u;
        CHECK_EQ(rv_hart_fp(&g_h, word(0x08u, rm, 0u), &tval), RV_EXC_NONE);
        w = 0u;
        want = round_half((s >> 31) != 0u, (s & 0x7FFFFFu) | 0x800000u, 23 - e, false, rm, &w);
        same("fcvt.h.s", s >> 16, s & 0xFFFFu, 0u, rm, (uint32_t)g_h.f[4] & 0xFFFFu,
             g_h.fcsr & 0x1Fu, want, w);
#if RV_EXT_D
        uint64_t d = ((uint64_t)(r & 1u) << 63) | ((uint64_t)(993u + (r >> 1) % 48u) << 52) |
                     (((uint64_t)rnd() << 20) ^ rnd());

        if ((r & 0x10000u) != 0u) {
            d &= UINT64_C(0xFFFFFE0000000000);
            d |= (r >> 17) & 1u; /* a tie, and just past one */
        }

        const int ed = (int)((d >> 52) & 0x7FFu) - 1023;

        g_h.f[1] = d;
        g_h.fcsr = 0u;
        CHECK_EQ(rv_hart_fp(&g_h, word(0x08u, rm, 1u), &tval), RV_EXC_NONE);
        w = 0u;
        want = round_half((d >> 63) != 0u,
                          (d & UINT64_C(0xFFFFFFFFFFFFF)) | UINT64_C(0x10000000000000), 52 - ed,
                          false, rm, &w);
        same("fcvt.h.d", (uint32_t)(d >> 48), (uint32_t)(d >> 32) & 0xFFFFu, (uint32_t)d, rm,
             (uint32_t)g_h.f[4] & 0xFFFFu, g_h.fcsr & 0x1Fu, want, w);
#endif
    }
}

/* A single or a double in the register is no half: a quiet NaN, whoever reads
 * it, and the words that are no instruction. */
static void test_rest(void)
{
    static const uint8_t k_f5[] = {0x00u, 0x02u, 0x04u, 0x05u, 0x14u, 0x18u, 0x1Cu};
    uint32_t tval = 0u;

    for (unsigned i = 0u; i < sizeof k_f5; i++) {
        const uint32_t f5 = k_f5[i];
        const uint32_t want = (f5 == 0x14u)   ? 0u
                              : (f5 == 0x18u) ? 0x7FFFFFFFu
                              : (f5 == 0x1Cu) ? 1u << 9
                              : (f5 == 0x05u) ? 0x3C00u
                                              : H_NAN;

        g_h.f[1] = UINT64_C(0xFFFFFFFF3F803C00);
        g_h.f[2] = box(0x3C00u);
        g_h.fcsr = 0u;
        g_h.f[4] = 0u;
        CHECK_EQ(rv_hart_fp(&g_h,
                            word(f5, (f5 == 0x1Cu) ? 1u : 0u,
                                 (f5 == 0x1Cu || f5 == 0x18u) ? 0u : 2u),
                            &tval),
                 RV_EXC_NONE);
        CHECK_EQ((f5 == 0x14u || f5 == 0x18u || f5 == 0x1Cu) ? g_h.x[4]
                                                             : (uint32_t)g_h.f[4] & 0xFFFFu,
                 want);
    }
    for (uint32_t w = 0u; w < 1024u; w++) { /* every funct5 and rs2's low bits by rm 0 */
        const uint32_t f5 = w >> 5, rs2 = w & 31u;
        const bool is = f5 <= 5u || f5 == 0x14u || (f5 == 0x0Bu && rs2 == 0u) ||
                        ((f5 == 0x18u || f5 == 0x1Au) && rs2 < 2u) ||
                        (f5 == 0x08u && rs2 < 1u + RV_EXT_D) ||
                        ((f5 == 0x1Cu || f5 == 0x1Eu) && rs2 == 0u);

        CHECK_EQ(rv_hart_fp(&g_h, word(f5, 0u, rs2), &tval),
                 is ? RV_EXC_NONE : RV_EXC_ILLEGAL_INSN);
    }
    for (uint32_t rm = 0u; rm < 8u; rm++) { /* where it is no rounding mode */
        g_h.fcsr = 5u << 5;
        CHECK_EQ(rv_hart_fp(&g_h, word(0x04u, rm, 2u), &tval),
                 rm < 3u ? RV_EXC_NONE : RV_EXC_ILLEGAL_INSN);
        CHECK_EQ(rv_hart_fp(&g_h, word(0x05u, rm, 2u), &tval),
                 rm < 2u ? RV_EXC_NONE : RV_EXC_ILLEGAL_INSN);
        CHECK_EQ(rv_hart_fp(&g_h, word(0x14u, rm, 2u), &tval),
                 rm < 3u ? RV_EXC_NONE : RV_EXC_ILLEGAL_INSN);
        CHECK_EQ(rv_hart_fp(&g_h, word(0x1Cu, rm, 0u), &tval),
                 rm < 2u ? RV_EXC_NONE : RV_EXC_ILLEGAL_INSN);
        CHECK_EQ(rv_hart_fp(&g_h, word(0x1Eu, rm, 0u), &tval),
                 rm < 1u ? RV_EXC_NONE : RV_EXC_ILLEGAL_INSN);
        CHECK_EQ(rv_hart_fp(&g_h, word(0x00u, rm, 2u), &tval), /* 7 is frm, which is 5 */
                 rm < 5u ? RV_EXC_NONE : RV_EXC_ILLEGAL_INSN);
        CHECK_EQ(rv_hart_fp(&g_h, 0x43u | (rm << 12) | (2u << 25), &tval),
                 rm < 5u ? RV_EXC_NONE : RV_EXC_ILLEGAL_INSN);
    }
}

/* What writes x0 writes nothing, and each width a load or a store has. */
static void test_x0_and_memory(void)
{
    const emu_region_t ram = {.base = 0x80000000u,
                              .size = sizeof(g_ram),
                              .host = (uint8_t *)g_ram,
                              .name = "ram",
                              .kind = EMU_MEM_RAM,
                              .perm = EMU_PERM_RWX,
                              .widths = EMU_WANY};
    static const uint8_t k_to_x[] = {0x14u, 0x18u, 0x1Cu};
    uint32_t tval = 0u;

    g_h.fcsr = 0u;
    for (unsigned i = 0u; i < sizeof k_to_x; i++) {
        const uint32_t w = word(k_to_x[i], 0u, (k_to_x[i] == 0x14u) ? 2u : 0u);

        g_h.f[1] = g_h.f[2] = box(0x4900u); /* 10, and 10 <= 10 */
        CHECK_EQ(rv_hart_fp(&g_h, w & ~(0x1Fu << 7), &tval), RV_EXC_NONE);
        CHECK_EQ(g_h.x[0], 0u);
    }
    for (uint32_t fmt = 0u; fmt < 4u; fmt++) {
        CHECK_EQ(rv_hart_fp(&g_h, 0x43u | (fmt << 25), &tval),
                 (fmt == 0u || fmt == 2u || (fmt == 1u && RV_EXT_D)) ? RV_EXC_NONE
                                                                     : RV_EXC_ILLEGAL_INSN);
    }

    CHECK(emu_bus_add(&g_b, &ram));
    g_h.x[1] = 0x80000000u;
    for (uint32_t w = 1u; w < 5u; w++) { /* .h, .w, .d and the .q there is none of */
        const bool is = w < 3u || (w == 3u && RV_EXT_D);
        const uint32_t bytes = 1u << w;
        uint8_t was[16];

        for (unsigned i = 0u; i < 16u; i++) {
            ((uint8_t *)g_ram)[i] = (uint8_t)(0x81u + i);
        }
        g_h.f[4] = 0u;
        CHECK_EQ(rv_hart_fp(&g_h, 0x07u | (4u << 7) | (w << 12) | (1u << 15), &tval),
                 is ? RV_EXC_NONE : RV_EXC_ILLEGAL_INSN);
        if (is) { /* ones above the number, as wide as a register is */
            uint64_t want = UINT64_C(0x8887868584838281);

            if (bytes < 8u) {
                want |= ~UINT64_C(0) << (8u * bytes);
            }
            CHECK_EQ64(g_h.f[4], RV_EXT_D ? want : (uint32_t)want);
        }
        /* and back, eight bytes on: the bits as they are, a box or none */
        g_h.f[5] = (uint32_t)0x5A5B5C5Du | (RV_EXT_D ? UINT64_C(0x56575859) << 32 : 0u);
        memcpy(was, g_ram, 16u);
        CHECK_EQ(rv_hart_fp(&g_h, 0x27u | (8u << 7) | (w << 12) | (1u << 15) | (5u << 20), &tval),
                 is ? RV_EXC_NONE : RV_EXC_ILLEGAL_INSN);
        if (is) {
            memcpy(was + 8, &g_h.f[5], bytes);
        }
        CHECK(memcmp(was, g_ram, 16u) == 0);
    }
}

void test_rv_zfh(void)
{
    memset(&g_h, 0, sizeof(g_h));
    emu_bus_init(&g_b);
    rv_hart_init(&g_h, &g_b, 0u);
    rv_hart_reset(&g_h, 0x80000000u);
    g_wrong = 0u;
    test_one();
    test_two();
    test_three();
    test_to_half();
    CHECK_EQ(g_wrong, 0u);
    test_rest();
    test_x0_and_memory();
}

#else
void test_rv_zfh(void) {}
#endif
