/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv_fpu.c - The F and D extensions: one FP unit, and both backends
 * reach it.
 *
 * Berkeley SoftFloat is the implementation -- not an option, and a
 * missing checkout is a configure error rather than a fallback. This
 * file is the RISC-V side of it: the register file and its NaN-boxing,
 * frm and fflags, the canonical NaN, and rv_hart_fp, which is what the
 * interpreter calls for every FP instruction and what a translated
 * block calls for every one the host does not lower itself.
 *
 * D widens the register file to 64 bits, and from that moment a single
 * carries all-ones in its upper half or is read as the canonical NaN.
 * Every F operation goes through one pair of accessors for that reason;
 * see "The register file, and NaN-boxing" below, and CLAUDE.md for what
 * it cost to find the two that did not.
 *
 * The fused multiply-adds are SoftFloat's mulAdd, which rounds once.
 *
 * This comment used to say that D was deliberately not implemented and
 * that the arithmetic was host `float` with flags from <fenv.h>. Both
 * were true of an earlier file: the host-FPU path failed 52 of the F
 * architecture tests on NaN propagation, subnormals and flags, and was
 * removed when SoftFloat became mandatory.
 */

#include "rv32/rv_vec.h"
#include "rv32/rv_hart.h"
#include "rv32/rv_csr.h"
#include "rv32/rv_decode.h"

#if RV_EXT_F

/*
 * Berkeley SoftFloat. Its rounding modes and exception flags are
 * numerically identical to RISC-V's frm and fflags -- near_even/minMag/
 * min/max/near_maxMag are 0..4 and inexact/underflow/overflow/infinite/
 * invalid are 1/2/4/8/16 -- so neither needs translating. That is not a
 * coincidence: the RISC-V FP spec was written against this library.
 */
#include "softfloat.h"
#include <string.h>

/* ------------------------------------------------------------------ */
/* Bit-level helpers                                                   */
/* ------------------------------------------------------------------ */

/* The canonical quiet NaN the spec requires every NaN-producing op to give. */
#define F_CANON_NAN 0x7FC00000u

#define F_SIGN(x) ((x) & 0x80000000u)
#define F_EXP(x) (((x) >> 23) & 0xFFu)
#define F_MANT(x) ((x) & 0x007FFFFFu)

static bool f_is_nan(uint32_t x)
{
    return F_EXP(x) == 0xFFu && F_MANT(x) != 0u;
}
static bool f_is_snan(uint32_t x)
{
    return f_is_nan(x) && (F_MANT(x) & 0x400000u) == 0u;
}
static bool f_is_inf(uint32_t x)
{
    return F_EXP(x) == 0xFFu && F_MANT(x) == 0u;
}
static bool f_is_zero(uint32_t x)
{
    return (x & 0x7FFFFFFFu) == 0u;
}

static float f_bits_to_float(uint32_t b)
{
    float f;
    memcpy(&f, &b, sizeof(f));
    return f;
}

/* ------------------------------------------------------------------ */
/* Rounding                                                            */
/* ------------------------------------------------------------------ */

/* Effective rounding mode: the instruction's rm field, or fcsr.frm if DYN. */
static uint32_t f_rm(const rv_hart_t *h, uint32_t rm)
{
    return (rm == FRM_DYN) ? ((h->fcsr >> 5) & 0x7u) : rm;
}

static bool f_rm_valid(uint32_t rm)
{
    return rm <= FRM_RMM;
}

/* Whether OP-FP's funct5 is of those whose rm is a rounding mode: the four
 * of arithmetic, FSQRT and the conversions. */
static bool f_rounds(uint32_t funct5)
{
    return ((UINT32_C(0x0500090F) >> funct5) & 1u) != 0u;
}

/*
 * Arm the host FPU for one operation. RMM has no C equivalent and is set up
 * as round-to-nearest; it differs only on an exact tie, which the tests
 * that care about it exercise through the conversions.
 */
static void f_begin(uint32_t rm)
{
    softfloat_roundingMode = (uint_fast8_t)rm; /* identical encodings */
    softfloat_exceptionFlags = 0u;
}

static uint32_t f_end(float32_t r, uint32_t *flags)
{
    *flags |= (uint32_t)softfloat_exceptionFlags; /* identical bit values */
    return r.v;
}

static float32_t f_v(uint32_t bits)
{
    float32_t f;
    f.v = bits;
    return f;
}

/* ------------------------------------------------------------------ */
/* The register file, and NaN-boxing                                   */
/* ------------------------------------------------------------------ */

/*
 * FLEN is 64 whenever D is built in, and then a single-precision value
 * held in an f register must be **NaN-boxed**: upper 32 bits all ones.
 * A register holding anything else reads as the canonical NaN when used
 * as a float -- which is how a program that stored a double and then
 * read it as a float gets a defined answer instead of half a mantissa.
 *
 * Every F operation goes through these two. That is the point: boxing
 * is not a D feature sitting beside F, it is a change to what F reads
 * and writes, and routing all of it through one pair is what stops half
 * the file from being updated.
 */
static uint32_t fr32(const rv_hart_t *h, unsigned r)
{
#if RV_EXT_D
    const uint64_t v = h->f[r];
    return ((v >> 32) == 0xFFFFFFFFu) ? (uint32_t)v : F_CANON_NAN;
#else
    return (uint32_t)h->f[r];
#endif
}

static void fw32(rv_hart_t *h, unsigned r, uint32_t v)
{
#if RV_EXT_D
    h->f[r] = UINT64_C(0xFFFFFFFF00000000) | v;
#else
    h->f[r] = v;
#endif
}

#if RV_EXT_ZFH
/*
 * Half precision: the same box one size down. A half in an f register carries all-ones
 * in *every* bit above its sixteen -- 48 of them with D, 16 without --
 * or reads as the canonical half NaN, 0x7E00. And the same asymmetry as
 * the single forms: FLH and FMV.H.X write boxed, FSH and FMV.X.H move
 * the low sixteen bits raw, because moving bits is the whole instruction.
 */
#define H_CANON_NAN 0x7E00u

static bool h_is_nan(uint32_t x)
{
    return ((x >> 10) & 0x1Fu) == 0x1Fu && (x & 0x3FFu) != 0u;
}
static bool h_is_snan(uint32_t x)
{
    return h_is_nan(x) && (x & 0x200u) == 0u;
}

static uint32_t fr16(const rv_hart_t *h, unsigned r)
{
#if RV_EXT_D
    const uint64_t v = h->f[r];
    return ((v >> 16) == UINT64_C(0xFFFFFFFFFFFF)) ? (uint32_t)(v & 0xFFFFu)
                                                   : H_CANON_NAN;
#else
    const uint32_t v = (uint32_t)h->f[r];
    return ((v >> 16) == 0xFFFFu) ? (v & 0xFFFFu) : H_CANON_NAN;
#endif
}

static void fw16(rv_hart_t *h, unsigned r, uint32_t v)
{
#if RV_EXT_D
    h->f[r] = UINT64_C(0xFFFFFFFFFFFF0000) | (v & 0xFFFFu);
#else
    h->f[r] = 0xFFFF0000u | (v & 0xFFFFu);
#endif
}

/*
 * A half is computed as a single and rounded twice, and comes out as if once:
 * the first result is made *odd* -- cut short, its last bit set if anything was
 * cut off -- and 24 bits of that say everything that rounding to 11 or fewer
 * asks, in each mode, for the four operations, the root, the fused one and the
 * conversions. So there is no second arithmetic: between h_begin and h_end
 * is one operation of singles, whose operands h_wide gives exactly.
 *
 * Cut towards zero, or downwards where that is the mode, since the sign of
 * x - x is the mode's to say.
 */
static void h_begin(uint32_t rm)
{
    f_begin((rm == FRM_RDN) ? FRM_RDN : FRM_RTZ);
}

static float32_t h_wide(uint32_t bits)
{
    float16_t f;
    f.v = (uint16_t)bits;
    return f16_to_f32(f);
}

static uint32_t h_end(float32_t r, uint32_t rm, uint32_t *flags)
{
    if ((softfloat_exceptionFlags & softfloat_flag_inexact) != 0) {
        /* downwards took a negative one away from zero: one back, and odd */
        r.v = (r.v - ((rm == FRM_RDN) ? r.v >> 31 : 0u)) | 1u;
    }
    softfloat_roundingMode = (uint_fast8_t)rm;
    r.v = f32_to_f16(r).v;
    return f_end(r, flags);
}

/* A number that is no NaN as an integer in the same order, the two zeros one. */
static int32_t h_order(uint32_t x)
{
    const int32_t m = (int32_t)(x & 0x7FFFu);

    return ((x & 0x8000u) != 0u) ? -m : m;
}

/* f_minmax32 and f_cmp32 for halves, by the same rules. */
static uint32_t h_minmax(uint32_t a, uint32_t b, bool max, uint32_t *flags)
{
    if (h_is_snan(a) || h_is_snan(b)) {
        *flags |= FFLAG_NV;
    }
    if (h_is_nan(a)) {
        return h_is_nan(b) ? H_CANON_NAN : b;
    }
    if (h_is_nan(b)) {
        return a;
    }
    if (h_order(a) == h_order(b)) { /* one number, or the zeros: -0 is below */
        return max ? (a & b) : (a | b);
    }
    return ((h_order(a) < h_order(b)) != max) ? a : b;
}

static uint32_t h_cmp(uint32_t a, uint32_t b, uint32_t kind, uint32_t *flags)
{
    if (h_is_nan(a) || h_is_nan(b)) {
        if (kind != 2u || h_is_snan(a) || h_is_snan(b)) {
            *flags |= FFLAG_NV;
        }
        return 0u;
    }
    return (kind == 0u)   ? (h_order(a) <= h_order(b))
           : (kind == 1u) ? (h_order(a) < h_order(b))
                          : (h_order(a) == h_order(b));
}

static uint32_t h_classify(uint32_t a)
{
    const bool neg = (a & 0x8000u) != 0u;
    const uint32_t m = a & 0x7FFFu;

    if (m == 0x7C00u) {
        return neg ? (1u << 0) : (1u << 7);
    }
    if (m > 0x7C00u) {
        return h_is_snan(a) ? (1u << 8) : (1u << 9);
    }
    if (m == 0u) {
        return neg ? (1u << 3) : (1u << 4);
    }
    if (m < 0x0400u) {
        return neg ? (1u << 2) : (1u << 5);
    }
    return neg ? (1u << 1) : (1u << 6);
}
#endif /* RV_EXT_ZFH */

#if RV_EXT_D

#define D_CANON_NAN UINT64_C(0x7FF8000000000000)
#define D_SIGN(x) ((x) & UINT64_C(0x8000000000000000))
#define D_EXP(x) (((x) >> 52) & 0x7FFu)
#define D_MANT(x) ((x) & UINT64_C(0x000FFFFFFFFFFFFF))

static bool d_is_nan(uint64_t x)
{
    return D_EXP(x) == 0x7FFu && D_MANT(x) != 0u;
}
static bool d_is_snan(uint64_t x)
{
    return d_is_nan(x) && (D_MANT(x) & UINT64_C(0x0008000000000000)) == 0u;
}
static bool d_is_inf(uint64_t x)
{
    return D_EXP(x) == 0x7FFu && D_MANT(x) == 0u;
}
static bool d_is_zero(uint64_t x)
{
    return (x & UINT64_C(0x7FFFFFFFFFFFFFFF)) == 0u;
}

static float64_t d_v(uint64_t bits)
{
    float64_t f;
    f.v = bits;
    return f;
}

static uint64_t fr64(const rv_hart_t *h, unsigned r)
{
    return h->f[r];
}
static void fw64(rv_hart_t *h, unsigned r, uint64_t v)
{
    h->f[r] = v;
}

static uint64_t d_end(float64_t r, uint32_t *flags)
{
    /* SoftFloat's flag bits and RISC-V's fflags are numerically
     * identical, which f_end states for floats and this restates
     * rather than assumes. */
    *flags |= (uint32_t)softfloat_exceptionFlags;
    return r.v;
}

/*
 * The NaN rule, which is RISC-V's and not IEEE's default: any NaN
 * operand gives the *canonical* NaN rather than a propagated payload,
 * and a signalling one also raises invalid. Written out for doubles
 * rather than shared with the float version, because sharing would mean
 * passing widths around and the one thing that must not drift between
 * them is which NaN is canonical.
 */
static bool d_nan_result(uint64_t a, uint64_t b, uint64_t *out, uint32_t *flags)
{
    if (d_is_snan(a) || d_is_snan(b)) {
        *flags |= FFLAG_NV;
        *out = D_CANON_NAN;
        return true;
    }
    if (d_is_nan(a) || d_is_nan(b)) {
        *out = D_CANON_NAN;
        return true;
    }
    return false;
}

static uint32_t d_classify(uint64_t a)
{
    const bool neg = D_SIGN(a) != 0u;

    if (d_is_inf(a)) {
        return neg ? (1u << 0) : (1u << 7);
    }
    if (d_is_zero(a)) {
        return neg ? (1u << 3) : (1u << 4);
    }
    if (d_is_nan(a)) {
        return d_is_snan(a) ? (1u << 8) : (1u << 9);
    }
    if (D_EXP(a) == 0u) {
        return neg ? (1u << 2) : (1u << 5);
    }
    return neg ? (1u << 1) : (1u << 6);
}

#endif /* RV_EXT_D */

/* Propagate NaN operands per the spec: any NaN in, canonical quiet NaN out. */
static bool f_nan_result(uint32_t a, uint32_t b, uint32_t *out, uint32_t *flags)
{
    if (f_is_snan(a) || f_is_snan(b)) {
        *flags |= FFLAG_NV;
    }
    if (f_is_nan(a) || f_is_nan(b)) {
        *out = F_CANON_NAN;
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Conversions                                                         */
/* ------------------------------------------------------------------ */

/*
 * Towards zero, of a value no wider than the result: what a C cast is,
 * and so nearly every conversion there is. SoftFloat's shifts, jams and
 * rounds for the general case, thirty cycles an element of a vector's.
 * False, nothing done, for the rest: 2^31 and up, a negative number to an
 * unsigned one that does not round to 0, infinities and NaNs.
 */
static bool f_trunc(uint32_t a, bool is_signed, uint32_t *v, uint32_t *flags)
{
    const uint32_t e = (a >> 23) & 0xFFu;
    const uint32_t m = (a & 0x7FFFFFu) | 0x800000u;

    if (e < 127u) { /* below 1 */
        *flags |= ((a << 1) != 0u) ? FFLAG_NX : 0u;
        *v = 0u;
        return true;
    }
    if (e >= 127u + 31u || (F_SIGN(a) != 0u && !is_signed)) {
        return false;
    }

    uint32_t r;

    if (e < 150u) {
        const uint32_t sh = 150u - e; /* 1 to 23 */

        r = m >> sh;
        *flags |= ((m << (32u - sh)) != 0u) ? FFLAG_NX : 0u;
    } else {
        r = m << (e - 150u);
    }
    *v = (F_SIGN(a) != 0u) ? 0u - r : r;
    return true;
}

/*
 * Float to integer. Out-of-range and NaN inputs saturate and raise NV
 * rather than trapping, which is what the spec requires.
 */
static uint32_t f_to_int(uint32_t a, bool is_signed, uint32_t rm,
                         uint32_t *flags)
{
    const uint32_t lim_max = is_signed ? 0x7FFFFFFFu : 0xFFFFFFFFu;
    uint32_t quick;

    if (rm == FRM_RTZ && f_trunc(a, is_signed, &quick, flags)) {
        return quick;
    }
    if (f_is_nan(a)) {
        *flags |= FFLAG_NV;
        return lim_max; /* NaN converts to the maximum, not the min */
    }

    /*
     * SoftFloat's converters take the rounding mode directly and apply
     * RISC-V's saturation rules, including NaN converting to the maximum
     * rather than the minimum. `exact` asks it to raise inexact.
     */
    softfloat_exceptionFlags = 0u;
    const uint32_t sres =
        is_signed ? (uint32_t)f32_to_i32(f_v(a), (uint_fast8_t)rm, true)
                  : (uint32_t)f32_to_ui32(f_v(a), (uint_fast8_t)rm, true);
    *flags |= (uint32_t)softfloat_exceptionFlags;
    return sres;
}

/* ------------------------------------------------------------------ */
/* fclass                                                              */
/* ------------------------------------------------------------------ */

static uint32_t f_classify(uint32_t a)
{
    const bool neg = F_SIGN(a) != 0u;

    if (f_is_inf(a)) {
        return neg ? (1u << 0) : (1u << 7);
    }
    if (f_is_nan(a)) {
        return f_is_snan(a) ? (1u << 8) : (1u << 9);
    }
    if (f_is_zero(a)) {
        return neg ? (1u << 3) : (1u << 4);
    }
    if (F_EXP(a) == 0u) {
        return neg ? (1u << 2) : (1u << 5);
    } /* subnormal */
    return neg ? (1u << 1) : (1u << 6); /* normal   */
}

/* ------------------------------------------------------------------ */
/* Single precision, shared by the scalar and vector instructions       */
/* ------------------------------------------------------------------ */

/*
 * a * b + c, rounded once. A signalling NaN anywhere, then zero times
 * infinity -- invalid even plus a quiet NaN (probes/fmanv.S) -- then any
 * NaN, each give the canonical NaN; the N and subtracting forms negate
 * their operands before this, not the result.
 */
static uint32_t f_fma32(uint32_t a, uint32_t b, uint32_t c, uint32_t rm,
                        uint32_t *flags)
{
    if (f_is_snan(a) || f_is_snan(b) || f_is_snan(c)) {
        *flags |= FFLAG_NV;
        return F_CANON_NAN;
    }
    if ((f_is_zero(a) && f_is_inf(b)) || (f_is_inf(a) && f_is_zero(b))) {
        *flags |= FFLAG_NV;
        return F_CANON_NAN;
    }
    if (f_is_nan(a) || f_is_nan(b) || f_is_nan(c)) {
        return F_CANON_NAN;
    }
    f_begin(rm);
    return f_end(f32_mulAdd(f_v(a), f_v(b), f_v(c)), flags);
}

/*
 * min (max false) or max: the non-NaN operand when exactly one is NaN,
 * the canonical NaN when both are, NV for a signalling one; -0 below +0.
 */
static uint32_t f_minmax32(uint32_t a, uint32_t b, bool max, uint32_t *flags)
{
    if (f_is_snan(a) || f_is_snan(b)) {
        *flags |= FFLAG_NV;
    }
    if (f_is_nan(a) && f_is_nan(b)) {
        return F_CANON_NAN;
    }
    if (f_is_nan(a)) {
        return b;
    }
    if (f_is_nan(b)) {
        return a;
    }
    if (f_is_zero(a) && f_is_zero(b)) {
        return ((F_SIGN(a) != 0u) == !max) ? a : b;
    }
    const float x = f_bits_to_float(a);
    const float y = f_bits_to_float(b);

    return ((!max) ? (x < y) : (x > y)) ? a : b;
}

/*
 * A comparison, 1 or 0: kind 0 a <= b, 1 a < b, 2 a == b. The equality
 * is quiet, signalling NV only for a signalling NaN; the orderings
 * signal for any NaN. A NaN compares false.
 */
static uint32_t f_cmp32(uint32_t a, uint32_t b, uint32_t kind, uint32_t *flags)
{
    if (f_is_nan(a) || f_is_nan(b)) {
        if (kind != 2u || f_is_snan(a) || f_is_snan(b)) {
            *flags |= FFLAG_NV;
        }
        return 0u;
    }
    const float x = f_bits_to_float(a);
    const float y = f_bits_to_float(b);

    return (kind == 0u) ? (x <= y) : (kind == 1u) ? (x < y) : (x == y);
}

#if RV_EXT_D
/* f_fma32, f_minmax32 and f_cmp32 for doubles, by the same rules. */
static uint64_t f_fma64(uint64_t a, uint64_t b, uint64_t c, uint32_t rm,
                        uint32_t *flags)
{
    if (d_is_snan(a) || d_is_snan(b) || d_is_snan(c)) {
        *flags |= FFLAG_NV;
        return D_CANON_NAN;
    }
    if ((d_is_zero(a) && d_is_inf(b)) || (d_is_inf(a) && d_is_zero(b))) {
        *flags |= FFLAG_NV;
        return D_CANON_NAN;
    }
    if (d_is_nan(a) || d_is_nan(b) || d_is_nan(c)) {
        return D_CANON_NAN;
    }
    f_begin(rm);
    return d_end(f64_mulAdd(d_v(a), d_v(b), d_v(c)), flags);
}

static uint64_t f_minmax64(uint64_t a, uint64_t b, bool max, uint32_t *flags)
{
    if (d_is_snan(a) || d_is_snan(b)) {
        *flags |= FFLAG_NV;
    }
    if (d_is_nan(a) && d_is_nan(b)) {
        return D_CANON_NAN;
    }
    if (d_is_nan(a)) {
        return b;
    }
    if (d_is_nan(b)) {
        return a;
    }
    /* -0 is less than +0, which f64_lt treats as equal */
    if (d_is_zero(a) && d_is_zero(b)) {
        return ((D_SIGN(a) != 0u) == !max) ? a : b;
    }
    return (f64_lt(d_v(a), d_v(b)) == !max) ? a : b;
}

static uint32_t f_cmp64(uint64_t a, uint64_t b, uint32_t kind, uint32_t *flags)
{
    if (d_is_nan(a) || d_is_nan(b)) {
        if (kind != 2u || d_is_snan(a) || d_is_snan(b)) {
            *flags |= FFLAG_NV;
        }
        return 0u;
    }
    return (kind == 0u)   ? f64_le(d_v(a), d_v(b))
           : (kind == 1u) ? f64_lt(d_v(a), d_v(b))
                          : f64_eq(d_v(a), d_v(b));
}
#endif

/* ------------------------------------------------------------------ */
/* Instruction execution                                               */
/* ------------------------------------------------------------------ */

/* Opcodes come from rv_decode.h so the interpreter, the RVC expander and
 * the JIT translator all agree on them. */

/* Mark the FP state dirty so software can see the registers were used. */
static void f_dirty(rv_hart_t *h)
{
    h->mstatus |= MSTATUS_FS_MASK;
}

/*
 * An instruction's exception flags, accrued. fcsr is FP state, so a
 * change to fflags makes FS Dirty -- for the compares and conversions
 * that write no f register too, which until 2026-10-26 left FS Clean
 * with NV set. Sail and Spike both say Dirty (tests/arch-test/probes/
 * fsdirty.S); when the flags were already set, Sail keeps Clean and
 * Spike goes Dirty, and this is Sail's rule -- as is the JIT's,
 * rv_ir_fp_flags.
 */
static void f_accrue(rv_hart_t *h, uint32_t flags)
{
    if ((h->fcsr | flags) != h->fcsr) {
        h->fcsr |= flags;
        f_dirty(h);
    }
}

#if RV_EXT_D
/*
 * The D half of OP-FP.
 *
 * A separate function rather than more arms in one switch, because the
 * two share only their shape: every operand, result and NaN constant is
 * a different width, and interleaving them is how a `.D` case comes to
 * read a float. The funct5 values are the same in both, which is the
 * one thing worth relying on -- so the cases below are in the same
 * order as the single-precision ones and can be read beside them.
 */
static rv_exc_t fp_op_d(rv_hart_t *h, uint32_t insn, uint32_t funct5,
                        uint32_t rd, uint32_t rm, uint32_t rs1, uint32_t rs2,
                        uint32_t *tval)
{
    const uint64_t a = fr64(h, rs1);
    const uint64_t b = fr64(h, rs2);
    uint32_t flags = 0u;
    uint64_t res;

    switch (funct5) {
    case 0x00u: /* FADD.D */
    case 0x01u: /* FSUB.D */
    case 0x02u: /* FMUL.D */
    case 0x03u: { /* FDIV.D */
        if (d_nan_result(a, b, &res, &flags)) {
            break;
        }
        f_begin(f_rm(h, rm));
        float64_t sr;
        switch (funct5) {
        case 0x03u:
            sr = f64_div(d_v(a), d_v(b));
            break;
        case 0x02u:
            sr = f64_mul(d_v(a), d_v(b));
            break;
        case 0x01u:
            sr = f64_sub(d_v(a), d_v(b));
            break;
        default:
            sr = f64_add(d_v(a), d_v(b));
            break;
        }
        res = d_end(sr, &flags);
        break;
    }

    case 0x0Bu: /* FSQRT.D */
        if (rs2 != 0u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        f_begin(f_rm(h, rm));
        res = d_end(f64_sqrt(d_v(a)), &flags);
        break;

    case 0x04u: /* FSGNJ.D / FSGNJN.D / FSGNJX.D */
        switch (rm) {
        case 0:
            res = (a & UINT64_C(0x7FFFFFFFFFFFFFFF)) | D_SIGN(b);
            break;
        case 1:
            res = (a & UINT64_C(0x7FFFFFFFFFFFFFFF)) |
                  (D_SIGN(b) ^ UINT64_C(0x8000000000000000));
            break;
        case 2:
            res = a ^ D_SIGN(b);
            break;
        default:
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        break;

    case 0x05u: /* FMIN.D / FMAX.D */
        if (rm > 1u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        res = f_minmax64(a, b, rm == 1u, &flags);
        break;

    case 0x14u: { /* FLE.D / FLT.D / FEQ.D -- result to an X register */
        if (rm > 2u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        const uint32_t r = f_cmp64(a, b, rm, &flags); /* FLE, FLT, FEQ */

        f_accrue(h, flags);
        h->x[rd] = r;
        h->x[0] = 0u;
        return RV_EXC_NONE;
    }

    case 0x18u: { /* FCVT.W.D / FCVT.WU.D -- result to an X register */
        uint32_t r;

        if (rs2 > 1u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        softfloat_exceptionFlags = 0u;
        softfloat_roundingMode = (uint_fast8_t)f_rm(h, rm);
        r = (rs2 == 0u)
                ? (uint32_t)f64_to_i32(d_v(a), softfloat_roundingMode, true)
                : (uint32_t)f64_to_ui32(d_v(a), softfloat_roundingMode, true);
        flags |= (uint32_t)softfloat_exceptionFlags;
        f_accrue(h, flags);
        h->x[rd] = r;
        h->x[0] = 0u;
        return RV_EXC_NONE;
    }

    case 0x1Cu: { /* FCLASS.D -- and there is no FMV.X.D on RV32 */
        if (rs2 != 0u || rm != 1u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        h->x[rd] = d_classify(a);
        h->x[0] = 0u;
        return RV_EXC_NONE;
    }

    case 0x1Au: /* FCVT.D.W / FCVT.D.WU */
        if (rs2 > 1u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        /* Exact for every 32-bit integer, so no rounding and no flags --
         * but f_begin still runs, because SoftFloat reads the mode. */
        f_begin(f_rm(h, rm));
        res = d_end((rs2 == 0u) ? i32_to_f64((int32_t)h->x[rs1])
                                : ui32_to_f64(h->x[rs1]),
                    &flags);
        break;

    case 0x08u: /* FCVT.D.S -- widening, in the D group */
#if RV_EXT_ZFH
        if (rs2 == 2u) { /* FCVT.D.H */
            f_begin(f_rm(h, rm));
            res = d_end(f32_to_f64(h_wide(fr16(h, rs1))), &flags);
            break;
        }
#endif
        if (rs2 != 0u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        {
            const uint32_t sa = fr32(h, rs1);

            if (f_is_snan(sa)) {
                flags |= FFLAG_NV;
                res = D_CANON_NAN;
            } else if (f_is_nan(sa)) {
                res = D_CANON_NAN;
            } else {
                f_begin(f_rm(h, rm));
                res = d_end(f32_to_f64(f_v(sa)), &flags);
            }
        }
        break;

    default:
        *tval = insn;
        return RV_EXC_ILLEGAL_INSN;
    }

    fw64(h, rd, res);
    h->fcsr |= flags;
    f_dirty(h);
    return RV_EXC_NONE;
}
#endif /* RV_EXT_D */

#if RV_EXT_ZFH
/*
 * The half-precision group: everything with a half as its *destination*,
 * and what goes from one to an X register. FCVT.S.H and FCVT.D.H have a
 * half as their source and live in the S and D groups, by the rule
 * FCVT.S.D states there.
 *
 * A NaN is SoftFloat's to answer for here, whose RISC-V specialisation
 * gives the canonical one and NV for a signalling one; the other two widths
 * look first, which is as old as their host arithmetic.
 *
 * Every conversion's rm is checked, the exact widening ones' included
 * (rv_hart_fp): the golden model does.
 */
static rv_exc_t fp_op_h(rv_hart_t *h, uint32_t insn, uint32_t funct5,
                        uint32_t rd, uint32_t rm, uint32_t rs1, uint32_t rs2,
                        uint32_t *tval)
{
    const uint32_t a = fr16(h, rs1);
    const uint32_t b = fr16(h, rs2);
    const uint32_t mode = f_rm(h, rm);
    uint32_t flags = 0u;
    uint32_t res;

    switch (funct5) {
    case 0x00u: /* FADD.H */
        h_begin(mode);
        res = h_end(f32_add(h_wide(a), h_wide(b)), mode, &flags);
        break;

    case 0x01u: /* FSUB.H */
        h_begin(mode);
        res = h_end(f32_sub(h_wide(a), h_wide(b)), mode, &flags);
        break;

    case 0x02u: /* FMUL.H */
        h_begin(mode);
        res = h_end(f32_mul(h_wide(a), h_wide(b)), mode, &flags);
        break;

    case 0x03u: /* FDIV.H */
        h_begin(mode);
        res = h_end(f32_div(h_wide(a), h_wide(b)), mode, &flags);
        break;

    case 0x0Bu: /* FSQRT.H */
        if (rs2 != 0u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        h_begin(mode);
        res = h_end(f32_sqrt(h_wide(a)), mode, &flags);
        break;

    case 0x04u: /* FSGNJ.H / FSGNJN.H / FSGNJX.H */
        if (rm > 2u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        res = (rm == 2u) ? a ^ (b & 0x8000u)
                         : (a & 0x7FFFu) |
                               ((b ^ ((rm == 1u) ? 0x8000u : 0u)) & 0x8000u);
        break;

    case 0x05u: /* FMIN.H / FMAX.H */
        if (rm > 1u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        res = h_minmax(a, b, rm == 1u, &flags);
        break;

    case 0x14u: /* FLE.H / FLT.H / FEQ.H */
        if (rm > 2u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        res = h_cmp(a, b, rm, &flags);
        f_accrue(h, flags);
        h->x[rd] = res;
        h->x[0] = 0u;
        return RV_EXC_NONE;

    case 0x18u: /* FCVT.W.H / FCVT.WU.H */
        if (rs2 > 1u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        res = f_to_int(h_wide(a).v, rs2 == 0u, mode, &flags);
        f_accrue(h, flags);
        h->x[rd] = res;
        h->x[0] = 0u;
        return RV_EXC_NONE;

    case 0x1Au: /* FCVT.H.W / FCVT.H.WU */
        if (rs2 > 1u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        h_begin(mode);
        res = h_end((rs2 == 0u) ? i32_to_f32((int32_t)h->x[rs1])
                                : ui32_to_f32(h->x[rs1]),
                    mode, &flags);
        break;

    case 0x08u: /* FCVT.H.S, FCVT.H.D -- narrowing, so they round */
        if (rs2 == 0u) {
            h_begin(mode);
            res = h_end(f_v(fr32(h, rs1)), mode, &flags);
            break;
        }
#if RV_EXT_D
        if (rs2 == 1u) {
            h_begin(mode);
            res = h_end(f64_to_f32(d_v(fr64(h, rs1))), mode, &flags);
            break;
        }
#endif
        *tval = insn;
        return RV_EXC_ILLEGAL_INSN;

    case 0x1Cu: /* FMV.X.H: the low sixteen bits, raw, sign-extended; FCLASS.H */
        if (rs2 != 0u || rm > 1u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        h->x[rd] = (rm == 1u)
                       ? h_classify(a)
                       : (uint32_t)(int32_t)(int16_t)(uint16_t)h->f[rs1];
        h->x[0] = 0u;
        return RV_EXC_NONE;

    case 0x1Eu: /* FMV.H.X */
        if (rs2 != 0u || rm != 0u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        res = h->x[rs1];
        break;

    default:
        *tval = insn;
        return RV_EXC_ILLEGAL_INSN;
    }

    fw16(h, rd, res);
    h->fcsr |= flags;
    f_dirty(h);
    return RV_EXC_NONE;
}
#endif /* RV_EXT_ZFH */

rv_exc_t rv_hart_fp(rv_hart_t *h, uint32_t insn, uint32_t *tval)
{
    const uint32_t opcode = insn & 0x7Fu;
    const uint32_t rd = (insn >> 7) & 0x1Fu;
    const uint32_t rm = (insn >> 12) & 0x7u;
    const uint32_t rs1 = (insn >> 15) & 0x1Fu;
    const uint32_t rs2 = (insn >> 20) & 0x1Fu;
    const uint32_t rs3 = (insn >> 27) & 0x1Fu;
    const uint32_t funct7 = (insn >> 25) & 0x7Fu;
    uint32_t flags = 0u;

#if RV_EXT_ZVE32X
    /*
     * A vector load or store shares these opcodes, told apart by its
     * width, and is gated by VS, not FS: before anything about FS. The
     * JIT's FP helper comes here too, so both backends reach rv_vec.c.
     */
    if ((opcode == OP_LOAD_FP || opcode == OP_STORE_FP) &&
        rv_vec_is_mem(insn)) {
        return rv_hart_vec(h, insn, tval);
    }
#endif

    /*
     * An FPU that is Off cannot execute anything -- including the loads and
     * stores. mstatus.FS gates the whole extension, not just the arithmetic,
     * so a guest that clears FS must see FSW leave memory untouched.
     */
    if ((h->mstatus & MSTATUS_FS_MASK) == 0u) {
        *tval = insn;
        return RV_EXC_ILLEGAL_INSN;
    }

    /* --- loads and stores ------------------------------------------- */
    if (opcode == OP_LOAD_FP || opcode == OP_STORE_FP) {
        /* funct3 is the width: 1 is .h, 2 is .w and 3 is .d. */
        const bool wide = (rm == 3u);
        const bool half = (rm == 1u);

        if (rm != 2u && !(RV_EXT_D && wide) && !(RV_EXT_ZFH && half)) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        if (opcode == OP_LOAD_FP) {
            const uint32_t addr = h->x[rs1] + (uint32_t)((int32_t)insn >> 20);
            rv_exc_t exc;
#if RV_EXT_ZFH
            if (half) {
                uint32_t hv;

                exc = rv_hart_load(h, addr, 2u, false, &hv);
                if (exc != RV_EXC_NONE) {
                    *tval = addr;
                    return exc;
                }
                fw16(h, rd, hv);
                f_dirty(h);
                return RV_EXC_NONE;
            }
#endif

#if RV_EXT_D
            if (wide) {
                /*
                 * **One access of eight bytes**, which is what the
                 * architecture says FLD is. It was two word loads, and
                 * that is how it is still carried out -- the bus is 32
                 * bits wide -- but alignment, PMP and the address a fault
                 * reports all belong to the eight, and rv_hart_load64 is
                 * where they are asked. Same shape as G4MH's LD.DW.
                 */
                uint64_t dv = 0u;

                exc = rv_hart_load64(h, addr, &dv, tval);
                if (exc != RV_EXC_NONE) {
                    return exc;
                }
                fw64(h, rd, dv);
                f_dirty(h);
                return RV_EXC_NONE;
            }
#endif
            uint32_t v;

            exc = rv_hart_load(h, addr, 4u, false, &v);
            if (exc != RV_EXC_NONE) {
                *tval = addr;
                return exc;
            }
            fw32(h, rd, v);
            f_dirty(h);
            return RV_EXC_NONE;
        }
        {
            const int32_t imm = (int32_t)((insn & 0xFE000000u)) >> 20 |
                                (int32_t)((insn >> 7) & 0x1Fu);
            const uint32_t addr = h->x[rs1] + (uint32_t)imm;

#if RV_EXT_D
            if (wide) {
                /*
                 * As FLD, and this is the one with something to leave
                 * half done: nothing is stored unless all eight bytes
                 * can be.
                 */
                return rv_hart_store64(h, addr, fr64(h, rs2), tval);
            }
#endif
#if RV_EXT_ZFH
            if (half) {
                /* The low sixteen bits, raw, as FSW stores its low 32. */
                const rv_exc_t hexc =
                    rv_hart_store(h, addr, 2u, (uint32_t)h->f[rs2] & 0xFFFFu);

                if (hexc != RV_EXC_NONE) {
                    *tval = addr;
                }
                return hexc;
            }
#endif
            /* FSW stores the low half raw -- *not* through fr32, which
             * would turn an unboxed register into a canonical NaN. The
             * spec says the bits are stored as they are. */
            const rv_exc_t exc =
                rv_hart_store(h, addr, 4u, (uint32_t)h->f[rs2]);

            if (exc != RV_EXC_NONE) {
                *tval = addr;
            }
            return exc;
        }
    }

    /*
     * A rounding mode there is none of, in rm or in frm where rm is 7, makes
     * an illegal instruction of whatever rounds -- an exact conversion too,
     * and a NaN's result. Asked here, of all of them: asked by each, half
     * had not (tests/arch-test/probes/fp-words.S).
     */
    if (rm > FRM_RMM && !f_rm_valid(f_rm(h, rm)) &&
        (opcode != OP_FP || f_rounds(funct7 >> 2))) {
        *tval = insn;
        return RV_EXC_ILLEGAL_INSN;
    }

    /* --- fused multiply-add ------------------------------------------ */
    if (opcode == OP_MADD || opcode == OP_MSUB || opcode == OP_NMSUB ||
        opcode == OP_NMADD) {
        const uint32_t fmt = funct7 & 3u;

        if (fmt == 3u || (fmt == 1u && !RV_EXT_D) || (fmt == 2u && !RV_EXT_ZFH)) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN; /* Q, and what is not built in */
        }
#if RV_EXT_ZFH
        if (fmt == 2u) {
            /* the signs on the operands, as the other two have them below */
            const uint32_t ha =
                fr16(h, rs1) ^
                ((opcode == OP_NMSUB || opcode == OP_NMADD) ? 0x8000u : 0u);
            const uint32_t hc =
                fr16(h, rs3) ^
                ((opcode == OP_MSUB || opcode == OP_NMADD) ? 0x8000u : 0u);

            const uint32_t mode = f_rm(h, rm);

            h_begin(mode);
            fw16(h, rd,
                 h_end(f32_mulAdd(h_wide(ha), h_wide(fr16(h, rs2)), h_wide(hc)),
                       mode, &flags));
            h->fcsr |= flags;
            f_dirty(h);
            return RV_EXC_NONE;
        }
#endif
#if RV_EXT_D
        if (fmt == 1u) {
            const uint64_t a = fr64(h, rs1), b = fr64(h, rs2);
            const uint64_t c = fr64(h, rs3);

            /*
             * One rounding (f_fma64), and the sign flips on the
             * *operands*, not on the result: negating afterwards would
             * give the wrong answer for a zero, whose sign the rounding
             * decides.
             */
            const uint64_t sa = (opcode == OP_NMSUB || opcode == OP_NMADD)
                                    ? (a ^ UINT64_C(0x8000000000000000))
                                    : a;
            const uint64_t sc = (opcode == OP_MSUB || opcode == OP_NMADD)
                                    ? (c ^ UINT64_C(0x8000000000000000))
                                    : c;
            const uint64_t dres = f_fma64(sa, b, sc, f_rm(h, rm), &flags);

            fw64(h, rd, dres);
            h->fcsr |= flags;
            f_dirty(h);
            return RV_EXC_NONE;
        }
#endif
        const uint32_t a = fr32(h, rs1), b = fr32(h, rs2), c = fr32(h, rs3);
        /*
         * One rounding (f_fma32): the product negated for the N forms, the
         * addend for the subtracting ones -- the operands, not the result,
         * whose zero's sign the rounding decides.
         */
        const uint32_t sa = (opcode == OP_NMSUB || opcode == OP_NMADD)
                                ? (a ^ 0x80000000u) : a;
        const uint32_t sc = (opcode == OP_MSUB || opcode == OP_NMADD)
                                ? (c ^ 0x80000000u) : c;
        const uint32_t res = f_fma32(sa, b, sc, f_rm(h, rm), &flags);

        fw32(h, rd, res);
        h->fcsr |= flags;
        f_dirty(h);
        return RV_EXC_NONE;
    }

    if (opcode != OP_FP) {
        *tval = insn;
        return RV_EXC_ILLEGAL_INSN;
    }

    /* --- OP-FP ------------------------------------------------------- */
    const uint32_t funct5 = funct7 >> 2;

#if RV_EXT_ZFH
    if ((funct7 & 3u) == 2u) {
        return fp_op_h(h, insn, funct5, rd, rm, rs1, rs2, tval);
    }
#endif
    if ((funct7 & 3u) > (RV_EXT_D ? 1u : 0u)) {
        *tval = insn;
        return RV_EXC_ILLEGAL_INSN; /* only S, and D when built in */
    }

#if RV_EXT_D
    if ((funct7 & 3u) == 1u) {
        const rv_exc_t e = fp_op_d(h, insn, funct5, rd, rm, rs1, rs2, tval);
        return e;
    }
#endif

    const uint32_t a = fr32(h, rs1);
    const uint32_t b = fr32(h, rs2);
    uint32_t res;

    switch (funct5) {
    case 0x00u: /* FADD.S */
    case 0x01u: /* FSUB.S */
    case 0x02u: /* FMUL.S */
    case 0x03u: { /* FDIV.S */
        if (f_nan_result(a, b, &res, &flags)) {
            break;
        }
        f_begin(f_rm(h, rm));
        float32_t sr;
        switch (funct5) {
        case 0x03u:
            sr = f32_div(f_v(a), f_v(b));
            break;
        case 0x02u:
            sr = f32_mul(f_v(a), f_v(b));
            break;
        case 0x01u:
            sr = f32_sub(f_v(a), f_v(b));
            break;
        default:
            sr = f32_add(f_v(a), f_v(b));
            break;
        }
        res = f_end(sr, &flags);
        break;
    }

    case 0x0Bu: { /* FSQRT.S */
        if (rs2 != 0u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        f_begin(f_rm(h, rm));
        res = f_end(f32_sqrt(f_v(a)), &flags);
        break;
    }

#if RV_EXT_D || RV_EXT_ZFH
    case 0x08u: /* FCVT.S.D -- narrowing, and it lives in the S group */
        /*
         * The pair FCVT.S.D / FCVT.D.S is split across the two formats:
         * the *destination* picks the group and rs2 names the source.
         * So this one is here and its opposite is in fp_op_d, which
         * reads backwards until you notice that fmt is the result type
         * everywhere else too.
         */
#if RV_EXT_ZFH
        if (rs2 == 2u) { /* FCVT.S.H: widening, so exact */
            f_begin(f_rm(h, rm));
            res = f_end(h_wide(fr16(h, rs1)), &flags);
            break;
        }
#endif
        if (!RV_EXT_D || rs2 != 1u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
#if RV_EXT_D
        {
            const uint64_t da = fr64(h, rs1);

            if (d_is_snan(da)) {
                flags |= FFLAG_NV;
                res = F_CANON_NAN;
            } else if (d_is_nan(da)) {
                res = F_CANON_NAN;
            } else {
                f_begin(f_rm(h, rm));
                res = f_end(f64_to_f32(d_v(da)), &flags);
            }
        }
#endif
        break;
#endif

    case 0x04u: /* FSGNJ.S / FSGNJN.S / FSGNJX.S */
        switch (rm) {
        case 0:
            res = (a & 0x7FFFFFFFu) | F_SIGN(b);
            break;
        case 1:
            res = (a & 0x7FFFFFFFu) | (F_SIGN(b) ^ 0x80000000u);
            break;
        case 2:
            res = a ^ F_SIGN(b);
            break;
        default:
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        break;

    case 0x05u: { /* FMIN.S / FMAX.S */
        if (rm > 1u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        res = f_minmax32(a, b, rm == 1u, &flags);
        break;
    }

    case 0x14u: { /* FLE.S / FLT.S / FEQ.S -- results go to an X register */
        if (rm > 2u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        const uint32_t r = f_cmp32(a, b, rm, &flags); /* FLE, FLT, FEQ */

        f_accrue(h, flags);
        h->x[rd] = r;
        h->x[0] = 0u;
        return RV_EXC_NONE;
    }

    case 0x18u: { /* FCVT.W.S / FCVT.WU.S -- result to an X register */
        if (rs2 > 1u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        const uint32_t r = f_to_int(a, rs2 == 0u, f_rm(h, rm), &flags);
        f_accrue(h, flags);
        h->x[rd] = r;
        h->x[0] = 0u;
        return RV_EXC_NONE;
    }

    case 0x1Cu: { /* FMV.X.W / FCLASS.S -- result to an X register */
        uint32_t r;
        if (rs2 != 0u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        if (rm == 0u) {
            /*
             * FMV.X.W moves *bits*, so it takes the low half raw rather
             * than through fr32 -- which would turn an unboxed register
             * into the canonical NaN. "No interpretation" is the whole
             * instruction, and with FLEN 64 that has to be said in code
             * rather than assumed from the register being 32 bits wide.
             */
            r = (uint32_t)h->f[rs1];
        } else if (rm == 1u) {
            r = f_classify(a);
        } else {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        h->x[rd] = r;
        h->x[0] = 0u;
        return RV_EXC_NONE;
    }

    case 0x1Au: { /* FCVT.S.W / FCVT.S.WU */
        if (rs2 > 1u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        f_begin(f_rm(h, rm));
        res = f_end((rs2 == 0u) ? i32_to_f32((int32_t)h->x[rs1])
                                : ui32_to_f32(h->x[rs1]),
                    &flags);
        break;
    }

    case 0x1Eu: /* FMV.W.X */
        if (rs2 != 0u || rm != 0u) {
            *tval = insn;
            return RV_EXC_ILLEGAL_INSN;
        }
        res = h->x[rs1];
        break;

    default:
        *tval = insn;
        return RV_EXC_ILLEGAL_INSN;
    }

    fw32(h, rd, res);
    h->fcsr |= flags;
    f_dirty(h);
    return RV_EXC_NONE;
}


#if RV_EXT_ZVE32F
/* ------------------------------------------------------------------ */
/* The vector unit's single precision (Zve32f)                          */
/* ------------------------------------------------------------------ */

/*
 * The 7-bit estimates of vfrec7 and vfrsqrt7, from the V specification:
 * entry j is 128 * (2 / m - 1) for vfrec7 and 128 * (2 / sqrt(m') - 1)
 * for vfrsqrt7, rounded to nearest, m the midpoint of the significands
 * that index it and m' twice that for an even biased exponent (entries
 * 0-63). test_vfp_estimate_tables regenerates both from that rule, and
 * probes/vec-fp2.S asks Spike for every entry.
 */
const uint8_t rv_vf_rec7_table[128] = {
    127, 125, 123, 121, 119, 117, 116, 114, 112, 110, 109, 107, 105, 104, 102,
    100, 99,  97,  96,  94,  93,  91,  90,  88,  87,  85,  84,  83,  81,  80,
    79,  77,  76,  75,  74,  72,  71,  70,  69,  68,  66,  65,  64,  63,  62,
    61,  60,  59,  58,  57,  56,  55,  54,  53,  52,  51,  50,  49,  48,  47,
    46,  45,  44,  43,  42,  41,  40,  40,  39,  38,  37,  36,  35,  35,  34,
    33,  32,  31,  31,  30,  29,  28,  28,  27,  26,  25,  25,  24,  23,  23,
    22,  21,  21,  20,  19,  19,  18,  17,  17,  16,  15,  15,  14,  14,  13,
    12,  12,  11,  11,  10,  9,   9,   8,   8,   7,   7,   6,   5,   5,   4,
    4,   3,   3,   2,   2,   1,   1,   0,
};
const uint8_t rv_vf_rsqrt7_table[128] = {
    52,  51,  50,  48,  47,  46,  44,  43,  42,  41,  40,  39,  38,  36,  35,
    34,  33,  32,  31,  30,  30,  29,  28,  27,  26,  25,  24,  23,  23,  22,
    21,  20,  19,  19,  18,  17,  16,  16,  15,  14,  14,  13,  12,  12,  11,
    10,  10,  9,   9,   8,   7,   7,   6,   6,   5,   4,   4,   3,   3,   2,
    2,   1,   1,   0,   127, 125, 123, 121, 119, 118, 116, 114, 113, 111, 109,
    108, 106, 105, 103, 102, 100, 99,  97,  96,  95,  93,  92,  91,  90,  88,
    87,  86,  85,  84,  83,  82,  80,  79,  78,  77,  76,  75,  74,  73,  72,
    71,  70,  70,  69,  68,  67,  66,  65,  64,  63,  63,  62,  61,  60,  59,
    59,  58,  57,  56,  56,  55,  54,  53,
};

/* A positive normal or subnormal's biased exponent and 23-bit fraction,
 * normalised: a subnormal's exponent goes to 0 and below. */
static void f_normalise(uint32_t a, int32_t *exp, uint32_t *frac)
{
    int32_t e = (int32_t)F_EXP(a);
    uint32_t f = F_MANT(a);

    if (e == 0) {
        while ((f & 0x400000u) == 0u) {
            f <<= 1;
            e--;
        }
        f = (f << 1) & 0x7FFFFFu;
    }
    *exp = e;
    *frac = f;
}

static uint32_t f_rec7(uint32_t a, uint32_t rm, uint32_t *flags)
{
    const uint32_t sign = F_SIGN(a);

    if (f_is_nan(a)) {
        if (f_is_snan(a)) {
            *flags |= FFLAG_NV;
        }
        return F_CANON_NAN;
    }
    if (f_is_inf(a)) {
        return sign; /* +-0 */
    }
    if (f_is_zero(a)) {
        *flags |= FFLAG_DZ;
        return sign | 0x7F800000u;
    }
    int32_t e;
    uint32_t f;

    f_normalise(a, &e, &f);
    if (e < -1) {
        /* So small its reciprocal overflows: infinity or the largest
         * finite value, by the rounding mode's direction. */
        const bool to_inf = rm == FRM_RNE || rm == FRM_RMM ||
                            (rm == FRM_RUP && sign == 0u) ||
                            (rm == FRM_RDN && sign != 0u);

        *flags |= FFLAG_OF | FFLAG_NX;
        return sign | (to_inf ? 0x7F800000u : 0x7F7FFFFFu);
    }
    int32_t oe = 2 * 127 - 1 - e;
    uint32_t of = (uint32_t)rv_vf_rec7_table[f >> 16] << 16;

    if (oe <= 0) { /* a subnormal result: the leading 1 shifted in */
        of = (of | 0x800000u) >> (uint32_t)(1 - oe);
        oe = 0;
    }
    return sign | ((uint32_t)oe << 23) | of;
}

static uint32_t f_rsqrt7(uint32_t a, uint32_t *flags)
{
    const uint32_t sign = F_SIGN(a);

    if (f_is_nan(a)) {
        if (f_is_snan(a)) {
            *flags |= FFLAG_NV;
        }
        return F_CANON_NAN;
    }
    if (f_is_zero(a)) {
        *flags |= FFLAG_DZ;
        return sign | 0x7F800000u;
    }
    if (sign != 0u) { /* below zero, infinity included */
        *flags |= FFLAG_NV;
        return F_CANON_NAN;
    }
    if (f_is_inf(a)) {
        return 0u;
    }
    int32_t e;
    uint32_t f;

    f_normalise(a, &e, &f);
    const uint32_t idx = (((uint32_t)e & 1u) << 6) | (f >> 17);
    const int32_t oe = (3 * 127 - 1 - e) / 2;

    return ((uint32_t)oe << 23) | ((uint32_t)rv_vf_rsqrt7_table[idx] << 16);
}

/*
 * Float to a 16-bit integer, as Spike's f32_to_i16 and f32_to_ui16: the
 * 32-bit conversion, then out of range saturates and raises NV alone --
 * whatever that conversion raised is dropped.
 */
static uint32_t f_to_int16(uint32_t a, bool is_signed, uint32_t rm,
                           uint32_t *flags)
{
    uint32_t local = 0u;
    const uint32_t v = f_to_int(a, is_signed, rm, &local);

    if (is_signed) {
        if ((int32_t)v > 32767) {
            *flags |= FFLAG_NV;
            return 0x7FFFu;
        }
        if ((int32_t)v < -32768) {
            *flags |= FFLAG_NV;
            return 0x8000u;
        }
    } else if (v > 0xFFFFu) {
        *flags |= FFLAG_NV;
        return 0xFFFFu;
    }
    *flags |= local;
    return v & 0xFFFFu;
}

/* n of them towards zero, from words at s to halfwords at d, going up. */
void rv_vf_trunc16(uint8_t *dp, const uint8_t *sp, uint32_t n, bool is_signed,
                   uint32_t *flags)
{
    typedef uint32_t __attribute__((may_alias)) word_t;
    typedef uint16_t __attribute__((may_alias)) half_t;
    const word_t *const s = (const word_t *)(const void *)sp;
    half_t *const d = (half_t *)(void *)dp;

    for (uint32_t i = 0u; i < n; i++) {
        d[i] = (uint16_t)f_to_int16(s[i], is_signed, FRM_RTZ, flags);
    }
}

#endif /* RV_EXT_ZVE32F */

uint32_t rv_vf32(rv_vf_op_t op, uint32_t a, uint32_t b, uint32_t c, uint32_t rm,
                 uint32_t *flags)
{
    uint32_t res;

    switch (op) {
    case RV_VF_ADD:
    case RV_VF_SUB:
    case RV_VF_MUL:
    case RV_VF_DIV: {
        if (f_nan_result(a, b, &res, flags)) {
            return res;
        }
        float32_t r;

        f_begin(rm);
        switch (op) {
        case RV_VF_ADD: r = f32_add(f_v(a), f_v(b)); break;
        case RV_VF_SUB: r = f32_sub(f_v(a), f_v(b)); break;
        case RV_VF_MUL: r = f32_mul(f_v(a), f_v(b)); break;
        default: r = f32_div(f_v(a), f_v(b)); break;
        }
        return f_end(r, flags);
    }
    case RV_VF_SQRT:
        f_begin(rm);
        return f_end(f32_sqrt(f_v(a)), flags);
    case RV_VF_MIN: return f_minmax32(a, b, false, flags);
    case RV_VF_MAX: return f_minmax32(a, b, true, flags);
    case RV_VF_FMA: return f_fma32(a, b, c, rm, flags);
    case RV_VF_LE: return f_cmp32(a, b, 0u, flags);
    case RV_VF_LT: return f_cmp32(a, b, 1u, flags);
    case RV_VF_EQ: return f_cmp32(a, b, 2u, flags);
    case RV_VF_CLASS: return f_classify(a);
    case RV_VF_TO_I32: return f_to_int(a, true, rm, flags);
    case RV_VF_TO_U32: return f_to_int(a, false, rm, flags);
    case RV_VF_FROM_I32:
        f_begin(rm);
        return f_end(i32_to_f32((int32_t)a), flags);
    case RV_VF_FROM_U32:
        f_begin(rm);
        return f_end(ui32_to_f32(a), flags);
#if RV_EXT_ZVE32F
    case RV_VF_TO_I16: return f_to_int16(a, true, rm, flags);
    case RV_VF_TO_U16: return f_to_int16(a, false, rm, flags);
    case RV_VF_REC7: return f_rec7(a, rm, flags);
    case RV_VF_RSQRT7: return f_rsqrt7(a, flags);
#endif
    default: return 0u; /* the vector unit's own, without it */
    }
}

#if RV_EXT_ZVE32F
uint32_t rv_vf32_reg(const rv_hart_t *h, uint32_t r)
{
    return fr32(h, r);
}

void rv_vf32_set_reg(rv_hart_t *h, uint32_t r, uint32_t v)
{
    fw32(h, r, v);
    f_dirty(h);
}

void rv_vf32_accrue(rv_hart_t *h, uint32_t flags)
{
    f_accrue(h, flags);
}
#endif /* RV_EXT_ZVE32F */

#if RV_EXT_ZVE64F
/* ------------------------------------------------------------------ */
/* And its 64 bits: Zve64f's conversions, Zve64d's doubles              */
/* ------------------------------------------------------------------ */

/*
 * SoftFloat's converters have RISC-V's answers for a NaN and for what is
 * out of range, as f_to_int says; `exact` has them raise inexact.
 */
uint64_t rv_vf_cvt(rv_vf_cvt_t op, uint64_t a, uint32_t rm, uint32_t *flags)
{
    const uint_fast8_t m = (uint_fast8_t)rm;
    const float32_t s = f_v((uint32_t)a);
    uint64_t r;

    f_begin(rm);
    switch (op) {
    case RV_VF_F32_I64: r = (uint64_t)f32_to_i64(s, m, true); break;
    case RV_VF_F32_U64: r = f32_to_ui64(s, m, true); break;
    case RV_VF_I64_F32: r = i64_to_f32((int64_t)a).v; break;
    case RV_VF_U64_F32: r = ui64_to_f32(a).v; break;
#if RV_EXT_ZVE64D
    case RV_VF_F64_I64: r = (uint64_t)f64_to_i64(d_v(a), m, true); break;
    case RV_VF_F64_U64: r = f64_to_ui64(d_v(a), m, true); break;
    case RV_VF_I64_F64: r = i64_to_f64((int64_t)a).v; break;
    case RV_VF_U64_F64: r = ui64_to_f64(a).v; break;
    case RV_VF_F64_I32: r = (uint32_t)f64_to_i32(d_v(a), m, true); break;
    case RV_VF_F64_U32: r = (uint32_t)f64_to_ui32(d_v(a), m, true); break;
    case RV_VF_I32_F64: r = i32_to_f64((int32_t)(uint32_t)a).v; break;
    case RV_VF_U32_F64: r = ui32_to_f64((uint32_t)a).v; break;
    case RV_VF_F32_F64: r = f32_to_f64(s).v; break;
    case RV_VF_F64_F32: r = f64_to_f32(d_v(a)).v; break;
    case RV_VF_F64_F32_ROD:
        /*
         * To odd: towards zero, and the last bit set if anything was
         * lost. Past the largest single that is what towards zero gives,
         * whose last bit is set already.
         */
        f_begin(FRM_RTZ);
        r = f64_to_f32(d_v(a)).v;
        if ((softfloat_exceptionFlags & softfloat_flag_inexact) != 0u) {
            r |= 1u;
        }
        break;
#endif
    default: return 0u;
    }
    *flags |= (uint32_t)softfloat_exceptionFlags;
    return r;
}
#endif /* RV_EXT_ZVE64F */

#if RV_EXT_ZVE64D
/* f_normalise, f_rec7 and f_rsqrt7 for doubles, on the same tables. */
static void d_normalise(uint64_t a, int32_t *exp, uint64_t *frac)
{
    int32_t e = (int32_t)D_EXP(a);
    uint64_t f = D_MANT(a);

    if (e == 0) {
        while ((f & UINT64_C(0x0008000000000000)) == 0u) {
            f <<= 1;
            e--;
        }
        f = (f << 1) & UINT64_C(0x000FFFFFFFFFFFFF);
    }
    *exp = e;
    *frac = f;
}

static uint64_t d_rec7(uint64_t a, uint32_t rm, uint32_t *flags)
{
    const uint64_t inf = UINT64_C(0x7FF0000000000000);
    const uint64_t sign = D_SIGN(a);

    if (d_is_nan(a)) {
        if (d_is_snan(a)) {
            *flags |= FFLAG_NV;
        }
        return D_CANON_NAN;
    }
    if (d_is_inf(a)) {
        return sign; /* +-0 */
    }
    if (d_is_zero(a)) {
        *flags |= FFLAG_DZ;
        return sign | inf;
    }
    int32_t e;
    uint64_t f;

    d_normalise(a, &e, &f);
    if (e < -1) { /* its reciprocal overflows, as f_rec7's */
        const bool to_inf = rm == FRM_RNE || rm == FRM_RMM ||
                            (rm == FRM_RUP && sign == 0u) ||
                            (rm == FRM_RDN && sign != 0u);

        *flags |= FFLAG_OF | FFLAG_NX;
        return sign | (to_inf ? inf : inf - 1u);
    }
    int32_t oe = 2 * 1023 - 1 - e;
    uint64_t of = (uint64_t)rv_vf_rec7_table[f >> 45] << 45;

    if (oe <= 0) { /* a subnormal result: the leading 1 shifted in */
        of = (of | UINT64_C(0x0010000000000000)) >> (uint32_t)(1 - oe);
        oe = 0;
    }
    return sign | ((uint64_t)oe << 52) | of;
}

static uint64_t d_rsqrt7(uint64_t a, uint32_t *flags)
{
    const uint64_t sign = D_SIGN(a);

    if (d_is_nan(a)) {
        if (d_is_snan(a)) {
            *flags |= FFLAG_NV;
        }
        return D_CANON_NAN;
    }
    if (d_is_zero(a)) {
        *flags |= FFLAG_DZ;
        return sign | UINT64_C(0x7FF0000000000000);
    }
    if (sign != 0u) { /* below zero, infinity included */
        *flags |= FFLAG_NV;
        return D_CANON_NAN;
    }
    if (d_is_inf(a)) {
        return 0u;
    }
    int32_t e;
    uint64_t f;

    d_normalise(a, &e, &f);
    const uint32_t idx = (((uint32_t)e & 1u) << 6) | (uint32_t)(f >> 46);
    const int32_t oe = (3 * 1023 - 1 - e) / 2;

    return ((uint64_t)oe << 52) | ((uint64_t)rv_vf_rsqrt7_table[idx] << 45);
}

uint64_t rv_vf64(rv_vf_op_t op, uint64_t a, uint64_t b, uint64_t c, uint32_t rm,
                 uint32_t *flags)
{
    uint64_t res;

    switch (op) {
    case RV_VF_ADD:
    case RV_VF_SUB:
    case RV_VF_MUL:
    case RV_VF_DIV: {
        if (d_nan_result(a, b, &res, flags)) {
            return res;
        }
        float64_t r;

        f_begin(rm);
        switch (op) {
        case RV_VF_ADD: r = f64_add(d_v(a), d_v(b)); break;
        case RV_VF_SUB: r = f64_sub(d_v(a), d_v(b)); break;
        case RV_VF_MUL: r = f64_mul(d_v(a), d_v(b)); break;
        default: r = f64_div(d_v(a), d_v(b)); break;
        }
        return d_end(r, flags);
    }
    case RV_VF_SQRT:
        f_begin(rm);
        return d_end(f64_sqrt(d_v(a)), flags);
    case RV_VF_MIN: return f_minmax64(a, b, false, flags);
    case RV_VF_MAX: return f_minmax64(a, b, true, flags);
    case RV_VF_FMA: return f_fma64(a, b, c, rm, flags);
    case RV_VF_LE: return f_cmp64(a, b, 0u, flags);
    case RV_VF_LT: return f_cmp64(a, b, 1u, flags);
    case RV_VF_EQ: return f_cmp64(a, b, 2u, flags);
    case RV_VF_CLASS: return d_classify(a);
    case RV_VF_REC7: return d_rec7(a, rm, flags);
    case RV_VF_RSQRT7: return d_rsqrt7(a, flags);
    default: return 0u; /* the conversions, which are rv_vf_cvt's */
    }
}

uint64_t rv_vf64_reg(const rv_hart_t *h, uint32_t r)
{
    return fr64(h, r);
}

void rv_vf64_set_reg(rv_hart_t *h, uint32_t r, uint64_t v)
{
    fw64(h, r, v);
    f_dirty(h);
}
#endif /* RV_EXT_ZVE64D */

#endif /* RV_EXT_F */
