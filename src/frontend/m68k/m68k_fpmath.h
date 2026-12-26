/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_fpmath.h - the arithmetic of the 68881, apart from its registers.
 *
 * A number between two registers has 128 bits of mantissa and an exponent
 * of 32. The four operations and the square root are exact as far as a
 * rounding can see: what falls off the end is or-ed into the last bit. The
 * other functions are good to about 2^-112 of their value, and rounding
 * that to 64 bits is the nearest number but for one case in 2^48. The chip
 * promises 2^-53 and no particular value (UM 4.3.2), so this answers where
 * it may not.
 *
 * Nothing here has seen a rounding mode but fpw_finish and fpw_rint, nor an
 * infinity or a NaN but them and the two conversions: m68k_fpu.c has the
 * tables of those.
 */
#ifndef M68K_FPMATH_H
#define M68K_FPMATH_H

#include <stdbool.h>
#include <stdint.h>

typedef enum { FPW_ZERO, FPW_NUM, FPW_INF, FPW_NAN } fpw_class_t;

typedef struct {
    uint64_t hi; /* bit 63 is the 1 of 1.x; a NaN's is as it came */
    uint64_t lo;
    int32_t exp; /* of that 1, without a bias                     */
    uint8_t cls;
    uint8_t neg;
} fpw_t;

/* FPCR's rounding modes, in its order. */
typedef enum { FPW_RN, FPW_RZ, FPW_RM, FPW_RP } fpw_round_t;

/* Where a mantissa ends and an exponent does. */
typedef struct {
    uint32_t bits;
    int32_t emin, emax;
} fpw_format_t;
extern const fpw_format_t fpw_single, fpw_double, fpw_extended, fpw_sgl;

#define FPW_OVFL 1u
#define FPW_UNFL 2u
#define FPW_INEX 4u

/*
 * `v` as `f` can hold it: a NUM comes back a NUM, a ZERO or an INF, its
 * mantissa no longer than f's. One below emin is not made shorter than it
 * is in f -- a denormal's exponent goes on falling -- which is what the
 * registers keep.
 */
fpw_t fpw_finish(fpw_t v, const fpw_format_t *f, fpw_round_t mode, uint32_t *exc);

/* To an integral value; FPW_INEX if there was more. */
fpw_t fpw_rint(fpw_t v, fpw_round_t mode, uint32_t *exc);

fpw_t fpw_from_int(int32_t v);
fpw_t fpw_from_u64(uint64_t v, bool neg, int32_t scale);
fpw_t fpw_add(fpw_t a, fpw_t b); /* a zero sum is +0 */
fpw_t fpw_sub(fpw_t a, fpw_t b);
fpw_t fpw_mul(fpw_t a, fpw_t b);
fpw_t fpw_div(fpw_t a, fpw_t b); /* b is not zero */
fpw_t fpw_sqrt(fpw_t a);         /* a is not negative */
int fpw_cmp(fpw_t a, fpw_t b);   /* -1, 0 or 1; the two zeros are one */

/* a - b * n, n the quotient to the nearest or to zero; its low seven bits
 * to `*quot`. */
fpw_t fpw_rem(fpw_t a, fpw_t b, bool nearest, uint32_t *quot);

/* 10^k. */
fpw_t fpw_pow10(int32_t k);

/* The constant ROM's entry; zero where the manual names none. */
fpw_t fpw_constant(uint32_t offset);

typedef enum {
    FPW_SINH, FPW_LOGNP1, FPW_ETOXM1, FPW_TANH, FPW_ATAN, FPW_ASIN,
    FPW_ATANH, FPW_SIN, FPW_TAN, FPW_ETOX, FPW_TWOTOX, FPW_TENTOX,
    FPW_LOGN, FPW_LOG10, FPW_LOG2, FPW_COSH, FPW_ACOS, FPW_COS,
} fpw_fn_t;

/* f(x) for an x that is a number, not zero, and one f has a value for.
 * `*exact` where it is the value and not the nearest there was room for. */
fpw_t fpw_function(fpw_fn_t f, fpw_t x, bool *exact);
void fpw_sincos(fpw_t x, fpw_t *s, fpw_t *c);

/* Packed decimal: 17 digits at `m`, d.dddd, by ten to the `e`. */
fpw_t fpw_from_decimal(uint64_t digits, bool neg, int32_t e);
/* The digits of |v|, k of them (1 to 17), or as many as go to -k places
 * after the point if k <= 0: `*n`, the exponent of the first to `*e`. A
 * number that comes to nothing at that place is 0 times ten to the 1, of k's
 * sign: so Motorola's package for the 68040 has it, which was made to give
 * what a 68882 did (bindec.sa, A15), and no manual says it. */
uint64_t fpw_to_decimal(fpw_t v, int32_t k, fpw_round_t mode, int32_t *e,
                        uint32_t *n, bool *exact);

#endif /* M68K_FPMATH_H */
