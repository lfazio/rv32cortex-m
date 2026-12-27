/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_fpmath.c - m68k_fpmath.h's arithmetic, in integers.
 *
 * The functions are the textbook's: an argument made small, a series summed
 * from its last term, and the smallness undone. What bounds the error is
 * said at each; tests/m68k-check/fpu.py holds all of them to MPFR's.
 */
#include "m68k_fpmath.h"

const fpw_format_t fpw_single = {24u, -126, 127};
const fpw_format_t fpw_double = {53u, -1022, 1023};
/* An exponent field of zero is an exponent like another, unlike the
 * 8087's: 2^-16383, and a denormal's unit is 2^-63 of that (UM 3-11). */
const fpw_format_t fpw_extended = {64u, -16383, 16383};
/* FSGLMUL and FSGLDIV: a short mantissa and a long exponent. */
const fpw_format_t fpw_sgl = {24u, -16383, 16383};

#define TOP (1ull << 63)

/* ------------------------------------------------------------------ */
/* 128 bits                                                            */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t hi, lo;
} u128_t;

static uint32_t add128(u128_t *a, u128_t b)
{
    const uint64_t lo = a->lo + b.lo;
    const uint64_t c = lo < b.lo;
    const uint64_t hi = a->hi + b.hi;
    const uint64_t t = hi + c;

    a->lo = lo;
    a->hi = t;
    return (hi < b.hi || t < hi) ? 1u : 0u;
}

static void sub128(u128_t *a, u128_t b)
{
    a->hi -= b.hi + (a->lo < b.lo ? 1u : 0u);
    a->lo -= b.lo;
}

static bool ge128(u128_t a, u128_t b)
{
    return a.hi > b.hi || (a.hi == b.hi && a.lo >= b.lo);
}

static uint32_t shl1(u128_t *a)
{
    const uint32_t out = (uint32_t)(a->hi >> 63);

    a->hi = (a->hi << 1) | (a->lo >> 63);
    a->lo <<= 1;
    return out;
}

/* Right by n, and what falls off is remembered in the last bit. */
static u128_t shr(u128_t a, uint32_t n)
{
    uint64_t lost;

    if (n == 0u) {
        return a;
    }
    if (n >= 128u) {
        a.lo = (a.hi | a.lo) != 0u;
        a.hi = 0u;
        return a;
    }
    if (n >= 64u) {
        lost = a.lo;
        a.lo = a.hi;
        a.hi = 0u;
        n -= 64u;
        if (n != 0u) {
            lost |= a.lo << (64u - n);
            a.lo >>= n;
        }
    } else {
        lost = a.lo << (64u - n);
        a.lo = (a.lo >> n) | (a.hi << (64u - n));
        a.hi >>= n;
    }
    a.lo |= lost != 0u;
    return a;
}

static uint32_t clz64(uint64_t v)
{
    const uint32_t hi = (uint32_t)(v >> 32);

    return hi != 0u ? (uint32_t)__builtin_clz(hi)
                    : 32u + (uint32_t)__builtin_clz((uint32_t)v | 1u);
}

static u128_t mul64(uint64_t a, uint64_t b)
{
    const uint32_t ah = (uint32_t)(a >> 32), al = (uint32_t)a;
    const uint32_t bh = (uint32_t)(b >> 32), bl = (uint32_t)b;
    const uint64_t ll = (uint64_t)al * bl;
    const uint64_t lh = (uint64_t)al * bh;
    const uint64_t hl = (uint64_t)ah * bl;
    const uint64_t mid = (ll >> 32) + (uint32_t)lh + (uint32_t)hl;
    const u128_t r = {(uint64_t)ah * bh + (lh >> 32) + (hl >> 32) + (mid >> 32),
                      (mid << 32) | (uint32_t)ll};

    return r;
}

/* ------------------------------------------------------------------ */
/* Making numbers                                                      */
/* ------------------------------------------------------------------ */

static const fpw_t zero = {0u, 0u, 0, FPW_ZERO, 0u};
static const fpw_t one = {TOP, 0u, 0, FPW_NUM, 0u};

/* m * 2^(exp - 127), with its first bit brought to the top. */
static fpw_t normal(bool neg, int32_t exp, u128_t m)
{
    fpw_t r = {m.hi, m.lo, exp, FPW_NUM, neg};
    uint32_t n;

    if (r.hi == 0u) {
        if (r.lo == 0u) {
            return zero;
        }
        r.hi = r.lo;
        r.lo = 0u;
        r.exp -= 64;
    }
    n = clz64(r.hi);
    if (n != 0u) {
        r.hi = (r.hi << n) | (r.lo >> (64u - n));
        r.lo <<= n;
        r.exp -= (int32_t)n;
    }
    return r;
}

fpw_t fpw_from_u64(uint64_t v, bool neg, int32_t scale)
{
    const u128_t m = {v, 0u};
    fpw_t r = normal(neg, 63 + scale, m);

    r.neg = neg;
    return r;
}

fpw_t fpw_from_int(int32_t v)
{
    return fpw_from_u64(v < 0 ? 0u - (uint64_t)(int64_t)v : (uint64_t)v, v < 0, 0);
}

static u128_t mant(fpw_t a)
{
    const u128_t m = {a.hi, a.lo};

    return m;
}

static fpw_t negated(fpw_t a)
{
    a.neg ^= 1u;
    return a;
}

/* By a power of two. */
static fpw_t scaled(fpw_t a, int32_t n)
{
    if (a.cls == FPW_NUM) {
        a.exp += n;
    }
    return a;
}

/* The value a hair further from zero, or nearer to it: what a result that
 * is not `a` but has no bit to say so is made. */
static fpw_t beyond(fpw_t a)
{
    a.lo |= 1u;
    return a;
}

static fpw_t short_of(fpw_t a)
{
    const u128_t unit = {0u, 1u};
    u128_t m = mant(a);

    sub128(&m, unit);
    return normal(a.neg, a.exp, m);
}

/* ------------------------------------------------------------------ */
/* The operations                                                      */
/* ------------------------------------------------------------------ */

fpw_t fpw_add(fpw_t a, fpw_t b)
{
    u128_t x, y;
    fpw_t r;

    if (a.cls == FPW_ZERO) {
        if (b.cls == FPW_ZERO) {
            b.neg &= a.neg;
        }
        return b;
    }
    if (b.cls == FPW_ZERO) {
        return a;
    }
    if (a.exp < b.exp || (a.exp == b.exp && !ge128(mant(a), mant(b)))) {
        r = a;
        a = b;
        b = r;
    }
    x = mant(a);
    y = shr(mant(b), (uint32_t)(a.exp - b.exp));
    if (a.neg == b.neg) {
        if (add128(&x, y) != 0u) {
            x = shr(x, 1u);
            x.hi |= TOP;
            a.exp++;
        }
        r = a;
        r.hi = x.hi;
        r.lo = x.lo;
        return r;
    }
    sub128(&x, y);
    return normal(a.neg, a.exp, x);
}

fpw_t fpw_sub(fpw_t a, fpw_t b)
{
    return fpw_add(a, negated(b));
}

fpw_t fpw_mul(fpw_t a, fpw_t b)
{
    fpw_t r = {0u, 0u, a.exp + b.exp + 1, FPW_NUM, (uint8_t)(a.neg ^ b.neg)};
    u128_t top;
    uint64_t low = 0u;

    if (a.cls == FPW_ZERO || b.cls == FPW_ZERO) {
        r = zero;
        r.neg = a.neg ^ b.neg;
        return r;
    }
    top = mul64(a.hi, b.hi);
    if ((a.lo | b.lo) != 0u) {
        const u128_t p = mul64(a.hi, b.lo);
        const u128_t q = mul64(a.lo, b.hi);
        const u128_t s = mul64(a.lo, b.lo);
        u128_t mid = {0u, s.hi};
        const u128_t pl = {0u, p.lo}, ql = {0u, q.lo};
        u128_t carry = {0u, p.hi};
        const u128_t qh = {0u, q.hi};

        (void)add128(&mid, pl);
        (void)add128(&mid, ql);
        (void)add128(&carry, qh);
        {
            const u128_t m = {0u, mid.hi};

            (void)add128(&carry, m);
        }
        (void)add128(&top, carry);
        low = mid.lo;
        low |= s.lo != 0u;
    }
    if ((top.hi & TOP) == 0u) {
        (void)shl1(&top);
        top.lo |= low >> 63;
        low <<= 1;
        r.exp--;
    }
    r.hi = top.hi;
    r.lo = top.lo | (low != 0u);
    return r;
}

/* To 128 bits, or to 67 where the next thing is a rounding to 64. */
#define ALL 128u
#define ROOT 120u /* whose remainder still has room */
#define SHORT 67u

static fpw_t divide(fpw_t a, fpw_t b, uint32_t bits)
{
    const u128_t d = mant(b);
    fpw_t r = {0u, 0u, a.exp - b.exp, FPW_NUM, (uint8_t)(a.neg ^ b.neg)};
    u128_t rem = mant(a);
    u128_t q = {0u, 0u};
    uint32_t over = 0u;

    if (a.cls == FPW_ZERO) {
        a.neg = r.neg;
        return a;
    }
    if (!ge128(rem, d)) {
        over = shl1(&rem);
        r.exp--;
    }
    for (uint32_t i = 0u; i < bits; i++) {
        (void)shl1(&q);
        if (over != 0u || ge128(rem, d)) {
            sub128(&rem, d);
            q.lo |= 1u;
        }
        over = shl1(&rem);
    }
    if (bits != ALL) {
        q.hi = (q.hi << (128u - SHORT)) | (q.lo >> (SHORT - 64u));
        q.lo <<= 128u - SHORT;
    }
    r.hi = q.hi;
    r.lo = q.lo | (over != 0u || (rem.hi | rem.lo) != 0u);
    return r;
}

fpw_t fpw_div(fpw_t a, fpw_t b)
{
    return divide(a, b, SHORT);
}

static fpw_t quotient(fpw_t a, fpw_t b)
{
    return divide(a, b, ALL);
}

/* By a small number; for a series' terms, so good to a unit in the last. */
static fpw_t div_small(fpw_t a, uint32_t d)
{
    const uint32_t w[4] = {(uint32_t)(a.hi >> 32), (uint32_t)a.hi,
                           (uint32_t)(a.lo >> 32), (uint32_t)a.lo};
    uint32_t q[5];
    uint32_t r = 0u;
    u128_t m;
    uint32_t n;

    if (a.cls == FPW_ZERO) {
        return a;
    }
    for (uint32_t i = 0u; i < 5u; i++) {
        const uint64_t t = ((uint64_t)r << 32) | (i < 4u ? w[i] : 0u);

        q[i] = (uint32_t)(t / d);
        r = (uint32_t)(t % d);
    }
    /* q[0] has the first bits, d being below 2^32 of them. */
    m.hi = ((uint64_t)q[0] << 32) | q[1];
    m.lo = ((uint64_t)q[2] << 32) | q[3];
    n = clz64(m.hi);
    if (n != 0u) {
        m.hi = (m.hi << n) | (m.lo >> (64u - n));
        m.lo = (m.lo << n) | (n < 32u ? q[4] >> (32u - n) : q[4]);
    }
    a.hi = m.hi;
    a.lo = m.lo;
    a.exp -= (int32_t)n;
    return a;
}

static fpw_t root_of(fpw_t a, uint32_t bits)
{
    u128_t in = mant(a);
    u128_t rem = {0u, 0u};
    u128_t root = {0u, 0u};
    fpw_t r = a;

    if (a.cls != FPW_NUM) {
        return a;
    }
    for (uint32_t i = 0u; i < bits; i++) {
        u128_t trial;

        if (i != 0u || (a.exp & 1) != 0) {
            (void)shl1(&rem);
            rem.lo |= shl1(&in);
        }
        (void)shl1(&rem);
        rem.lo |= shl1(&in);
        trial = root;
        (void)shl1(&trial);
        (void)shl1(&trial);
        trial.lo |= 1u;
        (void)shl1(&root);
        if (ge128(rem, trial)) {
            sub128(&rem, trial);
            root.lo |= 1u;
        }
    }
    r.hi = (root.hi << (128u - bits)) | (root.lo >> (bits - 64u));
    r.lo = root.lo << (128u - bits);
    r.lo |= (rem.hi | rem.lo | in.hi | in.lo) != 0u;
    r.exp = (a.exp - (a.exp & 1)) / 2;
    return r;
}

fpw_t fpw_sqrt(fpw_t a)
{
    return root_of(a, SHORT);
}

static fpw_t root(fpw_t a)
{
    return root_of(a, ROOT);
}

int fpw_cmp(fpw_t a, fpw_t b)
{
    int m;

    if (a.cls == FPW_ZERO || b.cls == FPW_ZERO) {
        if (a.cls == b.cls) {
            return 0;
        }
        return a.cls == FPW_ZERO ? (b.neg ? 1 : -1) : (a.neg ? -1 : 1);
    }
    if (a.neg != b.neg) {
        return a.neg ? -1 : 1;
    }
    if (a.exp != b.exp) {
        m = a.exp < b.exp ? -1 : 1;
    } else if (a.hi == b.hi && a.lo == b.lo) {
        return 0;
    } else {
        m = ge128(mant(a), mant(b)) ? 1 : -1;
    }
    return a.neg ? -m : m;
}

/* ------------------------------------------------------------------ */
/* Rounding                                                            */
/* ------------------------------------------------------------------ */

static bool away(fpw_round_t mode, bool neg, bool odd, bool half, bool more)
{
    switch (mode) {
    case FPW_RN:
        return half && (more || odd);
    case FPW_RM:
        return neg && (half || more);
    case FPW_RP:
        return !neg && (half || more);
    default:
        return false;
    }
}

/* The first `bits` of m, 0 to 64, rounded; false if there were no others.
 * One too many carries into `*carry`. */
static bool cut(u128_t *m, uint32_t bits, fpw_round_t mode, bool neg, bool *carry)
{
    const uint64_t unit = bits == 0u ? 0u : 1ull << (64u - bits);
    const uint64_t below = bits == 0u ? ~0ull : unit - 1u;
    const uint64_t rest = m->hi & below;
    const bool half = bits == 64u ? (m->lo >> 63) != 0u : (rest & ((below >> 1) + 1u)) != 0u;
    const bool more = bits == 64u ? (m->lo << 1) != 0u
                                  : ((rest & (below >> 1)) | m->lo) != 0u;
    const bool odd = bits != 0u && (m->hi & unit) != 0u;

    *carry = false;
    m->hi &= ~below;
    m->lo = 0u;
    if (away(mode, neg, odd, half, more)) {
        if (bits == 0u) {
            *carry = true;
        } else {
            m->hi += unit;
            *carry = m->hi == 0u;
        }
    }
    return half || more;
}

fpw_t fpw_finish(fpw_t v, const fpw_format_t *f, fpw_round_t mode, uint32_t *exc)
{
    u128_t m = mant(v);
    bool carry;

    if (v.cls != FPW_NUM) {
        return v;
    }
    if (v.exp < f->emin) {
        fpw_t r;

        *exc |= FPW_UNFL;
        m = shr(m, (uint32_t)(f->emin - v.exp));
        /* No carry: the top bit is clear by now. */
        if (cut(&m, f->bits, mode, v.neg, &carry)) {
            *exc |= FPW_INEX;
        }
        r = normal(v.neg, f->emin, m);
        r.neg = v.neg;
        return r;
    }
    if (cut(&m, f->bits, mode, v.neg, &carry)) {
        *exc |= FPW_INEX;
    }
    if (carry) {
        m.hi = TOP;
        v.exp++;
    }
    v.hi = m.hi;
    v.lo = 0u;
    if (v.exp > f->emax) {
        *exc |= FPW_OVFL;
        if (mode == FPW_RZ || (mode == FPW_RM && !v.neg) ||
            (mode == FPW_RP && v.neg)) {
            v.exp = f->emax;
            v.hi = ~0ull << (64u - f->bits);
        } else {
            v.cls = FPW_INF;
            v.hi = 0u;
        }
    }
    return v;
}

fpw_t fpw_rint(fpw_t v, fpw_round_t mode, uint32_t *exc)
{
    u128_t m = mant(v);
    bool carry;
    const bool neg = v.neg;

    if (v.cls != FPW_NUM || v.exp >= 63) {
        return v; /* every number that long is an integer: lo is zero */
    }
    if (v.exp < -1) {
        m = shr(m, 2u); /* less than a half, and more than nothing */
        v.exp = -1;
    }
    if (cut(&m, (uint32_t)(v.exp + 1), mode, neg, &carry)) {
        *exc |= FPW_INEX;
    }
    if (carry) {
        m.hi = TOP;
        v.exp++;
    }
    if (m.hi == 0u) {
        v = zero;
    } else {
        v.hi = m.hi;
        v.lo = 0u;
    }
    v.neg = neg;
    return v;
}

fpw_t fpw_rem(fpw_t a, fpw_t b, bool nearest, uint32_t *quot)
{
    int32_t n = a.exp - b.exp;
    const bool neg = a.neg;
    uint64_t r = a.hi;
    uint32_t q = 0u;
    bool over = false;
    u128_t m = {0u, 0u};
    fpw_t v;

    *quot = 0u;
    if (n < -1) {
        return a; /* less than half of it */
    }
    /* r is less than twice b's mantissa, `over` its 65th bit. */
    for (; n >= 0; n--) {
        q <<= 1;
        if (over || r >= b.hi) {
            r -= b.hi;
            q |= 1u;
        }
        if (n != 0) {
            over = (r >> 63) != 0u;
            r <<= 1;
        }
    }
    /* What is left is r, by 2^(b.exp - 63); or a itself, for which b has
     * one bit more. */
    m.hi = r;
    v = normal(neg, (a.exp < b.exp) ? a.exp : b.exp, m);
    if (nearest && v.cls == FPW_NUM) {
        fpw_t twice = scaled(v, 1);
        int c;

        twice.neg = b.neg;
        c = fpw_cmp(twice, b);
        if (b.neg) {
            c = -c;
        }
        if (c > 0 || (c == 0 && (q & 1u) != 0u)) {
            fpw_t d = b;

            d.neg = neg;
            v = fpw_sub(v, d);
            q++;
        }
    }
    if (v.cls == FPW_ZERO) {
        v.neg = neg; /* the dividend's */
    }
    *quot = q & 0x7Fu;
    return v;
}

/* ------------------------------------------------------------------ */
/* Constants                                                           */
/* ------------------------------------------------------------------ */

#define K(name, e, h, l) static const fpw_t name = {h, l, e, FPW_NUM, 0u}
K(k_ln2, -1, 0xB17217F7D1CF79ABull, 0xC9E3B39803F2F6AFull);
K(k_ln10, 1, 0x935D8DDDAAA8AC16ull, 0xEA56D62B82D30A29ull);
K(k_1_ln2, 0, 0xB8AA3B295C17F0BBull, 0xBE87FED0691D3E89ull);
K(k_1_ln10, -2, 0xDE5BD8A937287195ull, 0x355BAAAFAD33DC32ull);
K(k_log2_10, 1, 0xD49A784BCD1B8AFEull, 0x492BF6FF4DAFDB4Dull);
K(k_pi, 1, 0xC90FDAA22168C234ull, 0xC4C6628B80DC1CD1ull);
K(k_pi_2, 0, 0xC90FDAA22168C234ull, 0xC4C6628B80DC1CD1ull);
#undef K

/* atan(i / 8), for i from 1 to 8. */
static const fpw_t k_atan[8] = {
    {0xFEADD4D5617B6E32ull, 0xC897989F3E888EF8ull, -4, FPW_NUM, 0u},
    {0xFADBAFC96406EB15ull, 0x6DC79EF5F7A217E6ull, -3, FPW_NUM, 0u},
    {0xB7B0CA0F26F78473ull, 0x8AA32122DCFE4483ull, -2, FPW_NUM, 0u},
    {0xED63382B0DDA7B45ull, 0x6FE445ECBC3A8D03ull, -2, FPW_NUM, 0u},
    {0x8F005D5EF7F59F9Bull, 0x5C835E1665C43748ull, -1, FPW_NUM, 0u},
    {0xA4BC7D1934F70924ull, 0x19A87F2A457DAC9Full, -1, FPW_NUM, 0u},
    {0xB8053E2BC2319E73ull, 0xCB2DA55210A4443Dull, -1, FPW_NUM, 0u},
    {0xC90FDAA22168C234ull, 0xC4C6628B80DC1CD1ull, -1, FPW_NUM, 0u},
};

/* By squaring: exact up to 10^55, and after that a unit or two in the
 * last place for each bit of k. */
fpw_t fpw_pow10(int32_t k)
{
    const fpw_t ten = {0xA000000000000000ull, 0u, 3, FPW_NUM, 0u};
    uint32_t n = (uint32_t)(k < 0 ? -k : k);
    fpw_t r = one;
    fpw_t p = ten;

    while (n != 0u) {
        if ((n & 1u) != 0u) {
            r = fpw_mul(r, p);
        }
        n >>= 1;
        if (n != 0u) {
            p = fpw_mul(p, p);
        }
    }
    return k < 0 ? quotient(one, r) : r;
}

/* As the chip's ROM has them, which Motorola's tables for the 68040 give in
 * each rounding (get_op.sa, SMALRN and after): log10(2) and e are cut after
 * 64 bits and what is left is no half, log10(e) has no more than 64, and
 * 10^2048 is one more in the last place than it should be. */
fpw_t fpw_constant(uint32_t offset)
{
    fpw_t r;

    switch (offset) {
    case 0x00u:
        return k_pi;
    case 0x0Bu:
        return (fpw_t){0x9A209A84FBCFF798ull, 1u, -2, FPW_NUM, 0u};
    case 0x0Cu:
        return (fpw_t){0xADF85458A2BB4A9Aull, 1u, 1, FPW_NUM, 0u};
    case 0x0Du:
        return k_1_ln2;
    case 0x0Eu:
        r = k_1_ln10;
        r.lo = 0u;
        return r;
    case 0x30u:
        return k_ln2;
    case 0x31u:
        return k_ln10;
    case 0x32u:
        return one;
    case 0x3Eu:
        r = fpw_pow10(2048);
        r.hi++;
        r.lo = 1u;
        return r;
    default:
        return offset > 0x32u && offset <= 0x3Fu
                   ? fpw_pow10((int32_t)(1u << (offset - 0x33u)))
                   : zero;
    }
}

/* ------------------------------------------------------------------ */
/* e^x and what is made of it                                          */
/* ------------------------------------------------------------------ */

/* The nearest integer, of a number that is well inside 32 bits. */
static int32_t nearest(fpw_t v)
{
    uint32_t exc = 0u;
    const fpw_t r = fpw_rint(v, FPW_RN, &exc);
    int32_t n;

    if (r.cls == FPW_ZERO) {
        return 0;
    }
    n = (int32_t)(r.hi >> (63 - r.exp));
    return r.neg ? -n : n;
}

/*
 * e^r - 1 for |r| below 0.35: of r / 256 by its series, whose eleventh term
 * is 2^-130 of the first, and then (1 + y)^2 - 1 = y (y + 2) eight times,
 * which doubles the relative error of y and no more.
 */
static fpw_t expm1_small(fpw_t r)
{
    const fpw_t two = {TOP, 0u, 1, FPW_NUM, 0u};
    const fpw_t x = scaled(r, -8);
    fpw_t s = one;

    if (r.cls == FPW_ZERO) {
        return r;
    }
    for (uint32_t k = 12u; k >= 2u; k--) {
        s = fpw_add(one, div_small(fpw_mul(x, s), k));
    }
    s = fpw_mul(x, s);
    for (uint32_t i = 0u; i < 8u; i++) {
        s = fpw_mul(s, fpw_add(s, two));
    }
    return s;
}

/* Below this the second term of x (1 + x^2 / 6 ...) or 1 - x^2 / 2 ... is
 * past the 100th bit: only which side it is on is seen, and saying so is
 * better than a sum that has lost it. Not past the 66th, for all that a
 * result has 64: some of these x are quotients, with bits of their own there. */
#define TINY (-50)

/* Past any exponent there is, on either side. */
#define BEYOND 0x20000

/* x + x^2 / 2 + x^3 / 6, or x - x^2 / 2 + x^3 / 3, where the rest is nothing:
 * the first two can be a tie that the third settles, 128 bits down. So x comes
 * last, to a sum that has them all. */
static fpw_t three_terms(fpw_t x, bool minus, uint32_t third)
{
    const fpw_t square = fpw_mul(x, x);
    const fpw_t half = scaled(square, -1);
    const fpw_t last = div_small(fpw_mul(square, x), third);

    return minus ? fpw_sub(x, fpw_sub(half, last)) : fpw_add(x, fpw_add(half, last));
}

/* 2^n e^r - 1, or without the -1. */
static fpw_t exp_from(int32_t n, fpw_t r, bool less_one)
{
    const fpw_t y = expm1_small(r);

    if (less_one && n == 0) {
        return y;
    }
    r = scaled(fpw_add(y, one), n);
    return less_one ? fpw_sub(r, one) : r;
}

/* e^x: n = x / ln 2 to the nearest, r what is left. */
static fpw_t exp_of(fpw_t x, bool less_one)
{
    const fpw_t minus = {TOP, 0u, 0, FPW_NUM, 1u};
    int32_t n;

    if (x.exp >= 15) {
        if (x.neg) {
            return less_one ? short_of(minus) : scaled(one, -BEYOND);
        }
        return scaled(one, BEYOND);
    }
    if (x.exp < -110) { /* 1 + x, past the last bit */
        if (less_one) {
            return x.neg ? short_of(x) : beyond(x);
        }
        return x.neg ? short_of(one) : beyond(one);
    }
    if (less_one && x.exp < TINY) {
        return three_terms(x, false, 6u);
    }
    n = x.exp < -2 ? 0 : nearest(fpw_mul(x, k_1_ln2));
    return exp_from(n, fpw_sub(x, fpw_mul(fpw_from_int(n), k_ln2)), less_one);
}

static fpw_t two_to(fpw_t x, bool *exact)
{
    int32_t n;
    fpw_t r;

    if (x.exp >= 16) { /* an exceptional operand's exponent has 17 bits */
        return scaled(one, x.neg ? -BEYOND : BEYOND);
    }
    if (x.exp < -110) {
        return x.neg ? short_of(one) : beyond(one);
    }
    n = nearest(x);
    r = fpw_sub(x, fpw_from_int(n));
    *exact = r.cls == FPW_ZERO;
    return exp_from(n, fpw_mul(r, k_ln2), false);
}

static fpw_t ten_to(fpw_t x, bool *exact)
{
    uint32_t exc = 0u;
    int32_t n;

    if (x.exp >= 15) {
        return scaled(one, x.neg ? -BEYOND : BEYOND);
    }
    if (x.exp < -110) {
        return x.neg ? short_of(one) : beyond(one);
    }
    (void)fpw_rint(x, FPW_RZ, &exc);
    if (exc == 0u) {
        n = nearest(x);
        *exact = n >= 0 && n <= 27; /* 5^27 is the last of 64 bits */
        return fpw_pow10(n);
    }
    n = nearest(fpw_mul(x, k_log2_10));
    return exp_from(n, fpw_sub(fpw_mul(x, k_ln10),
                               fpw_mul(fpw_from_int(n), k_ln2)), false);
}

/* With y = e^|x| - 1: sinh is (y + y / (y + 1)) / 2, cosh is
 * 1 + y^2 / (2 (y + 1)), and neither takes a number from its like. */
static fpw_t sinh_of(fpw_t x)
{
    const uint8_t neg = x.neg;
    fpw_t y;

    if (x.exp < TINY) {
        return beyond(x);
    }
    x.neg = 0u;
    if (x.exp >= 15) {
        y = scaled(one, BEYOND);
    } else {
        y = exp_of(x, true);
        y = scaled(fpw_add(y, quotient(y, fpw_add(y, one))), -1);
    }
    y.neg = neg;
    return y;
}

static fpw_t cosh_of(fpw_t x)
{
    fpw_t y;

    if (x.exp < TINY) {
        return beyond(one);
    }
    x.neg = 0u;
    if (x.exp >= 15) {
        return scaled(one, BEYOND);
    }
    y = exp_of(x, true);
    return fpw_add(one, scaled(quotient(fpw_mul(y, y), fpw_add(y, one)), -1));
}

static fpw_t tanh_of(fpw_t x)
{
    const fpw_t two = {TOP, 0u, 1, FPW_NUM, 0u};
    const uint8_t neg = x.neg;
    fpw_t y;

    if (x.exp < TINY) {
        return short_of(x);
    }
    x.neg = 0u;
    if (x.exp >= 6) { /* 1 - 2 e^-128 at the least */
        y = short_of(one);
    } else {
        y = exp_of(scaled(x, 1), true);
        y = quotient(y, fpw_add(y, two));
    }
    y.neg = neg;
    return y;
}

/* ------------------------------------------------------------------ */
/* Logarithms                                                          */
/* ------------------------------------------------------------------ */

/* 2 atanh(s) = ln((1 + s) / (1 - s)) for |s| below 0.172: s^2 is below
 * 2^-5, and the 26th term below 2^-130. */
static fpw_t atanh2(fpw_t s)
{
    const fpw_t q = fpw_mul(s, s);
    fpw_t r = div_small(one, 53u);

    if (s.cls == FPW_ZERO) {
        return s;
    }
    if (s.exp < TINY) {
        return scaled(beyond(s), 1);
    }
    for (uint32_t k = 51u; k >= 3u; k -= 2u) {
        r = fpw_add(div_small(one, k), fpw_mul(q, r));
    }
    return scaled(fpw_mul(s, fpw_add(one, fpw_mul(q, r))), 1);
}

/* ln of x's mantissa, taken between 0.7 and 1.4, and the power of two
 * left out to `*e`. */
static fpw_t ln_mantissa(fpw_t x, int32_t *e)
{
    *e = x.exp;
    x.exp = 0;
    if (x.hi > 0xB504F333F9DE6484ull) {
        x.exp = -1;
        ++*e;
    }
    return atanh2(quotient(fpw_sub(x, one), fpw_add(x, one)));
}

static fpw_t ln_of(fpw_t x)
{
    int32_t e;
    const fpw_t m = ln_mantissa(x, &e);

    return e == 0 ? m : fpw_add(fpw_mul(fpw_from_int(e), k_ln2), m);
}

static fpw_t ln1p_of(fpw_t x)
{
    const fpw_t two = {TOP, 0u, 1, FPW_NUM, 0u};

    if (x.exp < -110) {
        return x.neg ? beyond(x) : short_of(x);
    }
    if (x.exp < TINY) {
        return three_terms(x, true, 3u);
    }
    if (x.exp < -2) {
        return atanh2(quotient(x, fpw_add(two, x)));
    }
    return ln_of(fpw_add(one, x));
}

/* ------------------------------------------------------------------ */
/* The circle                                                          */
/* ------------------------------------------------------------------ */

/*
 * |x| less a multiple of pi / 2, to between -pi/4 and pi/4; the multiple's
 * low two bits to `*quad`. With 189 bits of pi's fraction, so to 64 bits
 * for an x up to 2^64, and to as many fewer as x is past that. The manual
 * says that the chip has none left by 10^20.
 */
static fpw_t reduced(fpw_t x, uint32_t *quad)
{
    /* pi / 2 and a number below twice it, by 2^189, the high word first. */
    static const uint64_t half_pi[3] = {0x3243F6A8885A308Dull,
                                        0x313198A2E0370734ull,
                                        0x4A4093822299F31Dull};
    uint64_t r[3] = {0u, 0u, 0u};
    uint32_t q = 0u;
    u128_t m;
    fpw_t v;
    bool neg = false;

    x.neg = 0u;
    *quad = 0u;
    if (x.exp < -1) {
        return x;
    }
    /* The integer part's bits, and as many zeros as it has; then the
     * fraction, whole. */
    for (int32_t i = 0; i <= x.exp + 1; i++) {
        uint64_t add[3] = {0u, 0u, 0u};

        if (i <= x.exp) {
            r[0] = (r[0] << 1) | (r[1] >> 63);
            r[1] = (r[1] << 1) | (r[2] >> 63);
            r[2] <<= 1;
            q <<= 1;
            add[0] = i < 64 ? ((x.hi >> (63 - i)) & 1u) << 61 : 0u;
        } else if (x.exp < 63) {
            const uint64_t f = x.hi << (x.exp + 1); /* 0.f, by 2^64 */

            add[0] = f >> 3;
            add[1] = f << 61;
        }
        {
            const uint64_t lo = r[1] + add[1];

            r[0] += add[0] + (lo < r[1] ? 1u : 0u);
            r[1] = lo;
        }
        while (r[0] > half_pi[0] ||
               (r[0] == half_pi[0] &&
                (r[1] > half_pi[1] ||
                 (r[1] == half_pi[1] && r[2] >= half_pi[2])))) {
            const uint64_t b2 = r[2] < half_pi[2];
            const uint64_t t1 = half_pi[1] + b2; /* no carry: not all ones */
            const uint64_t b1 = r[1] < t1;

            r[2] -= half_pi[2];
            r[1] -= t1;
            r[0] -= half_pi[0] + b1;
            q++;
        }
    }
    if (r[0] > half_pi[0] >> 1) { /* past pi / 4, near enough */
        const uint64_t b2 = half_pi[2] < r[2];
        const uint64_t t1 = r[1] + b2;
        const uint64_t b1 = half_pi[1] < t1 || t1 < b2;

        r[2] = half_pi[2] - r[2];
        r[1] = half_pi[1] - t1;
        r[0] = half_pi[0] - r[0] - b1;
        q++;
        neg = true;
    }
    *quad = q & 3u;
    /* 2^189 is one: bit 61 of the high word is 2^0. */
    if (r[0] == 0u) {
        m.hi = r[1];
        m.lo = r[2];
        v = normal(neg, -62, m);
    } else {
        const uint32_t n = clz64(r[0]);

        m.hi = n != 0u ? (r[0] << n) | (r[1] >> (64u - n)) : r[0];
        m.lo = n != 0u ? (r[1] << n) | (r[2] >> (64u - n)) : r[1];
        v = normal(neg, 2 - (int32_t)n, m);
    }
    return v;
}

/* 1 - q / (a (a + 1)) (1 - q / ((a + 2) (a + 3)) (1 - ...)), q = r^2: the
 * sine's with a = 2, over r, and the cosine's with a = 1. */
static fpw_t circle(fpw_t q, uint32_t a)
{
    fpw_t s = one;

    for (uint32_t k = a + 30u;; k -= 2u) {
        s = fpw_sub(one, div_small(fpw_mul(q, s), k * (k + 1u)));
        if (k == a) {
            return s;
        }
    }
}

static fpw_t sin_small(fpw_t r)
{
    if (r.cls == FPW_ZERO) {
        return r;
    }
    return r.exp < TINY ? short_of(r) : fpw_mul(r, circle(fpw_mul(r, r), 2u));
}

static fpw_t cos_small(fpw_t r)
{
    if (r.cls == FPW_ZERO) {
        return one;
    }
    return r.exp < TINY ? short_of(one) : circle(fpw_mul(r, r), 1u);
}

void fpw_sincos(fpw_t x, fpw_t *s, fpw_t *c)
{
    uint32_t quad;
    const fpw_t r = reduced(x, &quad);
    fpw_t sn = sin_small(r);
    fpw_t cs = cos_small(r);

    if ((quad & 1u) != 0u) {
        const fpw_t t = sn;

        sn = cs;
        cs = negated(t);
    }
    if ((quad & 2u) != 0u) {
        sn.neg ^= 1u;
        cs.neg ^= 1u;
    }
    sn.neg ^= x.neg;
    *s = sn;
    *c = cs;
}

/* atan(t) for t up to 1/16: t^2 is 2^-8 and the sixteenth term 2^-133. */
static fpw_t atan_small(fpw_t t)
{
    const fpw_t q = fpw_mul(t, t);
    fpw_t r = div_small(one, 33u);

    if (t.cls == FPW_ZERO) {
        return t;
    }
    if (t.exp < TINY) {
        return short_of(t);
    }
    for (uint32_t k = 31u; k >= 3u; k -= 2u) {
        r = fpw_sub(div_small(one, k), fpw_mul(q, r));
    }
    return fpw_mul(t, fpw_sub(one, fpw_mul(q, r)));
}

/* atan(x), from the nearest eighth below 1; above it, from pi/2 down. */
static fpw_t atan_of(fpw_t x)
{
    const uint8_t neg = x.neg;
    const bool turned = x.exp >= 0;
    uint32_t i;

    x.neg = 0u;
    if (turned) {
        x = quotient(one, x);
    }
    i = x.exp < -4 ? 0u : (uint32_t)nearest(scaled(x, 3));
    if (i == 0u) {
        x = atan_small(x);
    } else {
        const fpw_t c = scaled(fpw_from_int((int32_t)i), -3);

        x = quotient(fpw_sub(x, c), fpw_add(one, fpw_mul(x, c)));
        x = fpw_add(k_atan[i - 1u], atan_small(x));
    }
    if (turned) {
        x = fpw_sub(k_pi_2, x);
    }
    x.neg = neg;
    return x;
}

static fpw_t asin_of(fpw_t x)
{
    fpw_t c;

    if (x.exp < TINY) {
        return beyond(x);
    }
    c = fpw_mul(fpw_sub(one, x), fpw_add(one, x));
    if (c.cls == FPW_ZERO) {
        c = k_pi_2;
        c.neg = x.neg;
        return c;
    }
    return atan_of(quotient(x, root(c)));
}

/* 2 atan(sqrt((1 - x) / (1 + x))), good near 1 where pi/2 - asin is not. */
static fpw_t acos_of(fpw_t x)
{
    const fpw_t up = fpw_sub(one, x);
    const fpw_t down = fpw_add(one, x);

    if (x.exp < -110) {
        return k_pi_2;
    }
    if (up.cls == FPW_ZERO) {
        return zero;
    }
    if (down.cls == FPW_ZERO) {
        return k_pi;
    }
    return scaled(atan_of(root(quotient(up, down))), 1);
}

fpw_t fpw_function(fpw_fn_t f, fpw_t x, bool *exact)
{
    fpw_t s, c;
    int32_t e;

    *exact = false;
    switch (f) {
    case FPW_SINH:
        return sinh_of(x);
    case FPW_COSH:
        return cosh_of(x);
    case FPW_TANH:
        return tanh_of(x);
    case FPW_ETOX:
        return exp_of(x, false);
    case FPW_ETOXM1:
        return exp_of(x, true);
    case FPW_TWOTOX:
        return two_to(x, exact);
    case FPW_TENTOX:
        return ten_to(x, exact);
    case FPW_LOGN:
        s = ln_of(x);
        *exact = s.cls == FPW_ZERO;
        return s;
    case FPW_LOGNP1:
        return ln1p_of(x);
    case FPW_LOG10:
        s = fpw_mul(ln_of(x), k_1_ln10);
        e = s.cls == FPW_ZERO || s.exp > 4 ? 0 : nearest(s);
        if (s.cls == FPW_ZERO ||
            (e > 0 && e <= 27 && fpw_cmp(x, fpw_pow10(e)) == 0)) {
            *exact = true;
            return fpw_from_int(e);
        }
        return s;
    case FPW_LOG2:
        s = ln_mantissa(x, &e);
        *exact = s.cls == FPW_ZERO;
        return fpw_add(fpw_from_int(e), fpw_mul(s, k_1_ln2));
    case FPW_ATANH:
        if (x.exp < -2) {
            return scaled(atanh2(x), -1);
        }
        return scaled(ln_of(quotient(fpw_add(one, x), fpw_sub(one, x))), -1);
    case FPW_ATAN:
        return atan_of(x);
    case FPW_ASIN:
        return asin_of(x);
    case FPW_ACOS:
        s = acos_of(x);
        *exact = s.cls == FPW_ZERO;
        return s;
    case FPW_SIN:
        fpw_sincos(x, &s, &c);
        return s;
    case FPW_COS:
        fpw_sincos(x, &s, &c);
        return c;
    default:
        if (x.exp < TINY) {
            return beyond(x);
        }
        fpw_sincos(x, &s, &c);
        return quotient(s, c);
    }
}

/* ------------------------------------------------------------------ */
/* Decimal                                                             */
/* ------------------------------------------------------------------ */

/* v 10^k, and its last bit set if there is more of it; never by a 10^-k,
 * which is no binary number. 5^55 is the last power that is itself, and
 * past it nothing of 64 bits comes out whole. */
static fpw_t by_pow10(fpw_t v, int32_t k)
{
    if (k != 0 && v.cls == FPW_NUM) {
        v = k < 0 ? quotient(v, fpw_pow10(-k)) : fpw_mul(v, fpw_pow10(k));
        v.lo |= k > 55 || k < -55;
    }
    return v;
}

fpw_t fpw_from_decimal(uint64_t digits, bool neg, int32_t e)
{
    fpw_t r = by_pow10(fpw_from_u64(digits, neg, 0), e - 16);

    r.neg = neg;
    return r;
}

uint64_t fpw_to_decimal(fpw_t v, int32_t k, fpw_round_t mode, int32_t *e,
                        uint32_t *n, bool *exact)
{
    const bool neg = v.neg;
    int32_t ten;
    uint64_t digits;

    /* The exponent, or one less: log10(2) by 2^18, from below or above. */
    ten = (int32_t)(((int64_t)v.exp * (v.exp < 0 ? 78914 : 78913)) >> 18);
    v.neg = 0u;
    if (fpw_cmp(v, fpw_pow10(ten + 1)) >= 0) {
        ten++;
    }
    if (k <= 0 && ten < k) {
        ten = k; /* less than the last place there is: one of them, or none */
    }
    for (;;) {
        int32_t count = k > 0 ? k : ten + 1 - k;
        uint32_t exc = 0u;
        fpw_t y;

        count = count > 17 ? 17 : count;
        y = by_pow10(v, count - 1 - ten);
        y.neg = neg;
        y = fpw_rint(y, mode, &exc);
        *exact = exc == 0u;
        *n = (uint32_t)count;
        *e = ten;
        if (y.cls == FPW_ZERO) {
            *e = k < 0 ? -1 : 1;
            return 0u;
        }
        digits = y.hi >> (63 - y.exp);
        {
            uint64_t limit = 1u;

            for (int32_t i = 0; i < count; i++) {
                limit *= 10u;
            }
            if (digits < limit) {
                return digits;
            }
        }
        ten++; /* 9.99 was rounded up to 10.0: again, a digit further on */
    }
}
