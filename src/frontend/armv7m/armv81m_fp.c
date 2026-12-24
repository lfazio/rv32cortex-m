/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv81m_fp.c - ARM's floating-point rules around SoftFloat, in half,
 * single and double precision. See armv81m_fp.h.
 *
 * The shape is armv7m_fpu.c's, and the pseudocode's: FPUnpack, which
 * flushes a denormal operand, then FPProcessNaNs, then the arithmetic,
 * then FPRound's own flush of a result too small to be normal. What half
 * precision changes is in the flushes: FZ16 decides them, not FZ, and a
 * half operand flushed raises nothing where the others raise IDC.
 *
 * FPSCR.AHP is asked by the conversions alone. FPUnpack and FPRound
 * clear it, and the CV forms, which the conversions use, clear FZ16 --
 * so half-precision arithmetic has infinities whatever AHP says, and a
 * conversion from a denormal half converts it whatever FZ16 does.
 */

#include "armv81m_fp.h"

#include "softfloat.h"

typedef struct {
    uint64_t sign;
    uint64_t inf; /* the exponent field, all ones */
    uint64_t frac;
    uint64_t quiet;
    uint32_t fbits;
    uint32_t bias;
} fmt_t;

static const fmt_t k_fmt[4] = {
    {0u, 0u, 0u, 0u, 0u, 0u},
    {0x8000u, 0x7C00u, 0x03FFu, 0x0200u, 10u, 15u},
    {0x80000000u, 0x7F800000u, 0x007FFFFFu, 0x00400000u, 23u, 127u},
    {0x8000000000000000u, 0x7FF0000000000000u, 0x000FFFFFFFFFFFFFu,
     0x0008000000000000u, 52u, 1023u},
};

uint64_t fpx_sign(uint32_t fmt)
{
    return k_fmt[fmt].sign;
}

/* ------------------------------------------------------------------ */
/* Classification                                                      */
/* ------------------------------------------------------------------ */

static inline bool is_nan(const fmt_t *k, uint64_t v)
{
    return (v & k->inf) == k->inf && (v & k->frac) != 0u;
}

static inline bool is_snan(const fmt_t *k, uint64_t v)
{
    return is_nan(k, v) && (v & k->quiet) == 0u;
}

static inline bool is_qnan(const fmt_t *k, uint64_t v)
{
    return is_nan(k, v) && (v & k->quiet) != 0u;
}

static inline bool is_inf(const fmt_t *k, uint64_t v)
{
    return (v & ~k->sign) == k->inf;
}

static inline bool is_zero(const fmt_t *k, uint64_t v)
{
    return (v & ~k->sign) == 0u;
}

static inline bool is_denorm(const fmt_t *k, uint64_t v)
{
    return (v & k->inf) == 0u && (v & k->frac) != 0u;
}

static inline uint64_t default_nan(const fmt_t *k)
{
    return k->inf | k->quiet;
}

/* ------------------------------------------------------------------ */
/* The pseudocode's helpers                                            */
/* ------------------------------------------------------------------ */

static uint64_t unpack(uint32_t *fs, uint32_t fmt, uint64_t v)
{
    const fmt_t *const k = &k_fmt[fmt];

    if (is_denorm(k, v)) {
        if (fmt == FMT_H) {
            return ((*fs & FPS_FZ16) != 0u) ? (v & k->sign) : v;
        }
        if ((*fs & FPS_FZ) != 0u) {
            *fs |= FPS_IDC;
            return v & k->sign;
        }
    }
    return v;
}

static uint64_t process_nan(uint32_t *fs, const fmt_t *k, uint64_t v)
{
    if (is_snan(k, v)) {
        v |= k->quiet;
        *fs |= FPS_IOC;
    }
    return ((*fs & FPS_DN) != 0u) ? default_nan(k) : v;
}

/* FPProcessNaNs3, a signalling one before a quiet one, then in order. */
static bool process_nans3(uint32_t *fs, const fmt_t *k, uint64_t a, uint64_t b,
                          uint64_t d, uint64_t *r)
{
    if (is_snan(k, a)) {
        *r = process_nan(fs, k, a);
    } else if (is_snan(k, b)) {
        *r = process_nan(fs, k, b);
    } else if (is_snan(k, d)) {
        *r = process_nan(fs, k, d);
    } else if (is_qnan(k, a)) {
        *r = process_nan(fs, k, a);
    } else if (is_qnan(k, b)) {
        *r = process_nan(fs, k, b);
    } else if (is_qnan(k, d)) {
        *r = process_nan(fs, k, d);
    } else {
        return false;
    }
    return true;
}

static bool process_nans(uint32_t *fs, const fmt_t *k, uint64_t a, uint64_t b,
                         uint64_t *r)
{
    return process_nans3(fs, k, a, b, 0u, r);
}

/* ------------------------------------------------------------------ */
/* Around SoftFloat                                                    */
/* ------------------------------------------------------------------ */

static uint_fast8_t sf_mode(uint32_t rm)
{
    switch (rm) {
    case FPR_RP:
        return softfloat_round_max;
    case FPR_RM:
        return softfloat_round_min;
    case FPR_RZ:
        return softfloat_round_minMag;
    case FPR_RA:
        return softfloat_round_near_maxMag;
    default:
        return softfloat_round_near_even;
    }
}

/* Tininess is detected before rounding here and after it by the other
 * frontends, which share SoftFloat's global: put back by sf_flags. */
static uint_fast8_t sf_begin(uint32_t rm)
{
    const uint_fast8_t was = softfloat_detectTininess;

    softfloat_detectTininess = softfloat_tininess_beforeRounding;
    softfloat_roundingMode = sf_mode(rm);
    softfloat_exceptionFlags = 0u;
    return was;
}

static void sf_flags(uint32_t *fs, uint_fast8_t f)
{
    *fs |= ((f & softfloat_flag_invalid) != 0u ? FPS_IOC : 0u) |
           ((f & softfloat_flag_infinite) != 0u ? FPS_DZC : 0u) |
           ((f & softfloat_flag_overflow) != 0u ? FPS_OFC : 0u) |
           ((f & softfloat_flag_underflow) != 0u ? FPS_UFC : 0u) |
           ((f & softfloat_flag_inexact) != 0u ? FPS_IXC : 0u);
}

/*
 * FPRound's flush: a result whose exponent, before rounding, is below the
 * normal range is a zero with UFC and without IXC. Inexact, SoftFloat's
 * underflow says so; exact, the result is a denormal.
 */
static uint64_t sf_end(uint32_t *fs, uint32_t fmt, uint64_t r, uint_fast8_t was)
{
    const fmt_t *const k = &k_fmt[fmt];
    uint_fast8_t f = softfloat_exceptionFlags;

    softfloat_detectTininess = was;
    if ((*fs & ((fmt == FMT_H) ? FPS_FZ16 : FPS_FZ)) != 0u &&
        (is_denorm(k, r) || (f & softfloat_flag_underflow) != 0u)) {
        r &= k->sign;
        *fs |= FPS_UFC;
        f &= (uint_fast8_t) ~(softfloat_flag_underflow |
                              softfloat_flag_inexact);
    }
    sf_flags(fs, f);
    return r;
}

static inline float16_t h16(uint64_t v)
{
    const float16_t f = {(uint16_t)v};

    return f;
}

static inline float32_t f32(uint64_t v)
{
    const float32_t f = {(uint32_t)v};

    return f;
}

static inline float64_t f64(uint64_t v)
{
    const float64_t f = {v};

    return f;
}

/* ------------------------------------------------------------------ */
/* Arithmetic                                                          */
/* ------------------------------------------------------------------ */

uint64_t fpx_binop(uint32_t *fs, uint32_t fmt, uint32_t op, uint64_t a,
                   uint64_t b)
{
    uint64_t r;
    uint_fast8_t was;

    a = unpack(fs, fmt, a);
    b = unpack(fs, fmt, b);
    if (process_nans(fs, &k_fmt[fmt], a, b, &r)) {
        return r;
    }
    was = sf_begin(fpx_rmode(*fs));
    switch (4u * fmt + op) {
    case 4u * FMT_H + FPX_ADD:
        r = f16_add(h16(a), h16(b)).v;
        break;
    case 4u * FMT_H + FPX_SUB:
        r = f16_sub(h16(a), h16(b)).v;
        break;
    case 4u * FMT_H + FPX_MUL:
        r = f16_mul(h16(a), h16(b)).v;
        break;
    case 4u * FMT_H + FPX_DIV:
        r = f16_div(h16(a), h16(b)).v;
        break;
    case 4u * FMT_S + FPX_ADD:
        r = f32_add(f32(a), f32(b)).v;
        break;
    case 4u * FMT_S + FPX_SUB:
        r = f32_sub(f32(a), f32(b)).v;
        break;
    case 4u * FMT_S + FPX_MUL:
        r = f32_mul(f32(a), f32(b)).v;
        break;
    case 4u * FMT_S + FPX_DIV:
        r = f32_div(f32(a), f32(b)).v;
        break;
    case 4u * FMT_D + FPX_ADD:
        r = f64_add(f64(a), f64(b)).v;
        break;
    case 4u * FMT_D + FPX_SUB:
        r = f64_sub(f64(a), f64(b)).v;
        break;
    case 4u * FMT_D + FPX_MUL:
        r = f64_mul(f64(a), f64(b)).v;
        break;
    default:
        r = f64_div(f64(a), f64(b)).v;
        break;
    }
    /* An invalid operation on no NaN: the default one, which is SoftFloat's
     * for RISC-V too. */
    return sf_end(fs, fmt, r, was);
}

uint64_t fpx_muladd(uint32_t *fs, uint32_t fmt, uint64_t addend, uint64_t x,
                    uint64_t y)
{
    const fmt_t *const k = &k_fmt[fmt];
    uint64_t r;
    uint_fast8_t was;
    bool done;

    addend = unpack(fs, fmt, addend);
    x = unpack(fs, fmt, x);
    y = unpack(fs, fmt, y);
    done = process_nans3(fs, k, addend, x, y, &r);
    /* A quiet NaN to add does not excuse an infinity times zero. */
    if (is_qnan(k, addend) && ((is_inf(k, x) && is_zero(k, y)) ||
                               (is_zero(k, x) && is_inf(k, y)))) {
        *fs |= FPS_IOC;
        return default_nan(k);
    }
    if (done) {
        return r;
    }
    was = sf_begin(fpx_rmode(*fs));
    if (fmt == FMT_H) {
        r = f16_mulAdd(h16(x), h16(y), h16(addend)).v;
    } else if (fmt == FMT_S) {
        r = f32_mulAdd(f32(x), f32(y), f32(addend)).v;
    } else {
        r = f64_mulAdd(f64(x), f64(y), f64(addend)).v;
    }
    return sf_end(fs, fmt, r, was);
}

uint64_t fpx_sqrt(uint32_t *fs, uint32_t fmt, uint64_t a)
{
    uint64_t r;
    uint_fast8_t was;

    a = unpack(fs, fmt, a);
    if (is_nan(&k_fmt[fmt], a)) {
        return process_nan(fs, &k_fmt[fmt], a);
    }
    was = sf_begin(fpx_rmode(*fs));
    if (fmt == FMT_H) {
        r = f16_sqrt(h16(a)).v;
    } else if (fmt == FMT_S) {
        r = f32_sqrt(f32(a)).v;
    } else {
        r = f64_sqrt(f64(a)).v;
    }
    return sf_end(fs, fmt, r, was);
}

/* -1, 0 or 1: neither is a NaN. */
static int32_t order(const fmt_t *k, uint64_t a, uint64_t b)
{
    const int64_t ma = (int64_t)(a & (k->sign - 1u));
    const int64_t mb = (int64_t)(b & (k->sign - 1u));
    const int64_t va = ((a & k->sign) != 0u) ? -ma : ma;
    const int64_t vb = ((b & k->sign) != 0u) ? -mb : mb;

    return (va < vb) ? -1 : ((va > vb) ? 1 : 0);
}

uint32_t fpx_compare(uint32_t *fs, uint32_t fmt, uint64_t a, uint64_t b, bool e)
{
    const fmt_t *const k = &k_fmt[fmt];
    int32_t o;

    a = unpack(fs, fmt, a);
    b = unpack(fs, fmt, b);
    if (is_nan(k, a) || is_nan(k, b)) {
        if (e || is_snan(k, a) || is_snan(k, b)) {
            *fs |= FPS_IOC;
        }
        return 0x3u;
    }
    o = order(k, a, b);
    return (o == 0) ? 0x6u : ((o < 0) ? 0x8u : 0x2u);
}

uint64_t fpx_maxmin(uint32_t *fs, uint32_t fmt, uint64_t a, uint64_t b,
                    bool max)
{
    const fmt_t *const k = &k_fmt[fmt];
    const uint64_t loses = max ? (k->sign | k->inf) : k->inf;
    uint64_t r;

    a = unpack(fs, fmt, a);
    b = unpack(fs, fmt, b);
    if (is_qnan(k, a) && !is_qnan(k, b)) {
        a = loses;
    } else if (is_qnan(k, b) && !is_qnan(k, a)) {
        b = loses;
    }
    if (process_nans(fs, k, a, b, &r)) {
        return r;
    }
    if (is_zero(k, a) && is_zero(k, b)) {
        return max ? (a & b) : (a | b);
    }
    return ((order(k, a, b) > 0) == max) ? a : b;
}

uint64_t fpx_round_int(uint32_t *fs, uint32_t fmt, uint64_t a, uint32_t rm,
                       bool exact)
{
    const fmt_t *const k = &k_fmt[fmt];
    uint64_t r;
    uint_fast8_t was;

    a = unpack(fs, fmt, a);
    if (is_nan(k, a)) {
        return process_nan(fs, k, a);
    }
    if (is_inf(k, a) || is_zero(k, a)) {
        return a;
    }
    was = sf_begin(rm);
    if (fmt == FMT_H) {
        r = f16_roundToInt(h16(a), sf_mode(rm), exact).v;
    } else if (fmt == FMT_S) {
        r = f32_roundToInt(f32(a), sf_mode(rm), exact).v;
    } else {
        r = f64_roundToInt(f64(a), sf_mode(rm), exact).v;
    }
    softfloat_detectTininess = was;
    sf_flags(fs, softfloat_exceptionFlags & softfloat_flag_inexact);
    return r;
}

/* ------------------------------------------------------------------ */
/* Conversions                                                         */
/* ------------------------------------------------------------------ */

/*
 * Exactly, in integers: a NaN is zero with IOC, and a number out of range
 * the nearest in it, with IOC and without IXC.
 */
uint32_t fpx_to_fixed(uint32_t *fs, uint32_t fmt, uint64_t a, uint32_t size,
                      int32_t fbits, bool is_unsigned, uint32_t rm)
{
    const fmt_t *const k = &k_fmt[fmt];
    const uint32_t mask = (size == 32u) ? 0xFFFFFFFFu : ((1u << size) - 1u);
    const int64_t hi = is_unsigned ? (int64_t)mask : (int64_t)(mask >> 1);
    const int64_t lo = is_unsigned ? 0 : -hi - 1;
    uint64_t mant;
    uint64_t ip;
    int64_t v;
    int32_t e;
    bool neg;
    int half = -2; /* the fraction against one half; -2 for no fraction */

    a = unpack(fs, fmt, a);
    neg = (a & k->sign) != 0u;
    if (is_nan(k, a)) {
        /* With less than no fraction, a Cortex-M55 has also found a half's
         * NaN inexact: as if its exponent were a number's. */
        const uint32_t lost = fmt == FMT_H && fbits < -6 ? (uint32_t)(-6 - fbits) : 0u;

        *fs |= FPS_IOC;
        if ((a & ((1ull << lost) - 1u)) != 0u && !(neg && is_unsigned)) {
            *fs |= FPS_IXC;
        }
        return 0u;
    }
    if (is_zero(k, a)) {
        return 0u;
    }
    mant = a & k->frac;
    e = (int32_t)((a & k->inf) >> k->fbits);
    if (e != 0) {
        mant |= k->frac + 1u;
    } else {
        e = 1;
    }
    e += fbits - (int32_t)k->bias - (int32_t)k->fbits;
    if (is_inf(k, a) || e > ((fmt == FMT_D) ? 0 : 32)) {
        /* Past 2^32 whatever the mantissa, and `mant << e` would be past
         * 64 bits. */
        *fs |= FPS_IOC;
        return (uint32_t)(neg ? lo : hi) & mask;
    }
    if (e >= 0) {
        ip = mant << e;
    } else if (e <= -63) {
        ip = 0u;
        half = -1;
    } else {
        const uint32_t s = (uint32_t)-e;
        const uint64_t f = mant & ((1ull << s) - 1u);
        const uint64_t h = 1ull << (s - 1u);

        ip = mant >> s;
        if (f != 0u) {
            half = (f < h) ? -1 : ((f == h) ? 0 : 1);
        }
    }
    if (half != -2) {
        switch (rm) {
        case FPR_RN:
            ip += (half > 0 || (half == 0 && (ip & 1u) != 0u)) ? 1u : 0u;
            break;
        case FPR_RA:
            ip += (half >= 0) ? 1u : 0u;
            break;
        case FPR_RP:
            ip += neg ? 0u : 1u;
            break;
        case FPR_RM:
            ip += neg ? 1u : 0u;
            break;
        default:
            break;
        }
    }
    v = neg ? -(int64_t)ip : (int64_t)ip;
    if (v > hi || v < lo) {
        *fs |= FPS_IOC;
        return (uint32_t)((v > hi) ? hi : lo) & mask;
    }
    if (half != -2) {
        *fs |= FPS_IXC;
    }
    return (uint32_t)v & mask;
}

/* An exact double, less than 2^33 in magnitude, to one of the formats. */
static uint64_t round_from_double(uint32_t *fs, uint32_t fmt, uint64_t d,
                                  uint32_t rm)
{
    const uint_fast8_t was = sf_begin(rm);
    uint64_t r = d;

    if (fmt == FMT_H) {
        r = f64_to_f16(f64(d)).v;
    } else if (fmt == FMT_S) {
        r = f64_to_f32(f64(d)).v;
    }
    return sf_end(fs, fmt, r, was);
}

uint64_t fpx_from_fixed(uint32_t *fs, uint32_t fmt, uint32_t v, uint32_t size,
                        int32_t fbits, bool is_unsigned, uint32_t rm)
{
    uint64_t d;

    if (size == 16u) {
        v = is_unsigned ? (v & 0xFFFFu) : (uint32_t)(int32_t)(int16_t)v;
    }
    if (v == 0u) {
        return 0u;
    }
    /* Both steps exact in a double: every 32-bit integer is one, and so is
     * the least of them over 2^32. */
    d = is_unsigned ? ui32_to_f64(v).v : i32_to_f64((int32_t)v).v;
    d -= (uint64_t)(int64_t)fbits << 52;
    return round_from_double(fs, fmt, d, rm);
}

uint64_t fpx_convert(uint32_t *fs, uint32_t to, uint32_t from, uint64_t a)
{
    const fmt_t *const kf = &k_fmt[from];
    const fmt_t *const kt = &k_fmt[to];
    const bool neg = (a & kf->sign) != 0u;
    const uint64_t sign = neg ? kt->sign : 0u;
    const bool ahp = (*fs & FPS_AHP) != 0u;
    const uint32_t fz16 = *fs & FPS_FZ16;
    uint_fast8_t was;
    uint64_t d;
    uint64_t r;

    if (from == FMT_H && ahp && (a & kf->inf) == kf->inf) {
        /* The alternative format's top exponent holds numbers, 2^16 and
         * up: exact in either of the wider formats. */
        return sign |
               ((uint64_t)(kt->bias + 16u) << kt->fbits) |
               ((a & kf->frac) << (kt->fbits - kf->fbits));
    }
    *fs &= ~FPS_FZ16;
    a = unpack(fs, from, a);
    *fs |= fz16;

    if (is_nan(kf, a)) {
        if (is_snan(kf, a) || (to == FMT_H && ahp)) {
            *fs |= FPS_IOC;
        }
        if (to == FMT_H && ahp) {
            return sign;
        }
        if ((*fs & FPS_DN) != 0u) {
            return default_nan(kt);
        }
        /* The payload's top bits, whichever of the two is the shorter. */
        r = (kt->fbits > kf->fbits)
                ? (a & kf->frac) << (kt->fbits - kf->fbits)
                : (a & kf->frac) >> (kf->fbits - kt->fbits);
        return sign | kt->inf | kt->quiet | r;
    }
    if (is_inf(kf, a)) {
        if (to == FMT_H && ahp) {
            *fs |= FPS_IOC;
            return sign | 0x7FFFu;
        }
        return sign | kt->inf;
    }
    if (is_zero(kf, a)) {
        return sign;
    }

    was = sf_begin(fpx_rmode(*fs));
    d = (from == FMT_D) ? a
        : (from == FMT_S) ? f32_to_f64(f32(a)).v
                          : f16_to_f64(h16(a)).v;
    softfloat_exceptionFlags = 0u;
    if (to == FMT_H && ahp &&
        (d & ~k_fmt[FMT_D].sign) >= ((uint64_t)(1023u + 15u) << 52)) {
        /*
         * 2^15 and up in the alternative format, which has one exponent
         * more: half the value, its sign with it so that it rounds the
         * same way, and the halving put back in the exponent. What still
         * does not fit is the largest there is, with IOC and not OFC.
         */
        if ((d & ~k_fmt[FMT_D].sign) >= ((uint64_t)(1023u + 18u) << 52)) {
            softfloat_exceptionFlags = softfloat_flag_overflow;
            r = 0u;
        } else {
            r = f64_to_f16(f64(d - (1ull << 52))).v & 0x7FFFu;
        }
        softfloat_detectTininess = was;
        if (r >= 0x7C00u ||
            (softfloat_exceptionFlags & softfloat_flag_overflow) != 0u) {
            *fs |= FPS_IOC;
            return sign | 0x7FFFu;
        }
        sf_flags(fs, softfloat_exceptionFlags & softfloat_flag_inexact);
        return sign | (r + 0x0400u);
    }
    r = (to == FMT_H)   ? f64_to_f16(f64(d)).v
        : (to == FMT_S) ? f64_to_f32(f64(d)).v
                        : d;
    if (to == FMT_H) {
        /* FPRoundCV: no FZ16, and so no flush. */
        softfloat_detectTininess = was;
        sf_flags(fs, softfloat_exceptionFlags);
        return r;
    }
    return sf_end(fs, to, r, was);
}

uint64_t fpx_convert_nan(uint32_t *fs, uint32_t fmt, uint64_t a)
{
    if (is_snan(&k_fmt[fmt], a)) {
        *fs |= FPS_IOC;
        a |= k_fmt[fmt].quiet;
    }
    return a;
}

uint64_t fpx_expand_imm(uint32_t fmt, uint32_t imm8)
{
    const fmt_t *const k = &k_fmt[fmt];
    const uint32_t ebits = (fmt == FMT_H) ? 5u : ((fmt == FMT_S) ? 8u : 11u);
    const uint64_t b = (imm8 >> 6) & 1u;
    /* NOT(b) : Replicate(b, E-3) : imm8<5:4> */
    const uint64_t exp = ((b ^ 1u) << (ebits - 1u)) |
                         ((b != 0u ? ((1ull << (ebits - 3u)) - 1u) : 0u) << 2) |
                         ((imm8 >> 4) & 3u);

    return (((imm8 >> 7) & 1u) != 0u ? k->sign : 0u) | (exp << k->fbits) |
           ((uint64_t)(imm8 & 15u) << (k->fbits - 4u));
}
