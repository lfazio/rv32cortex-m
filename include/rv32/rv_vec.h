/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv_vec.h - the vector unit (Zve32x to V; rv_vec.c).
 */
#ifndef RV32_RV_VEC_H
#define RV32_RV_VEC_H

#include "rv32/rv_hart.h"

#include <stdbool.h>
#include <stdint.h>

/*
 * Whether a LOAD-FP or STORE-FP encoding is a vector access: widths 0,
 * 5, 6 and 7 (EEW 8, 16, 32, 64), where 1, 2 and 3 are the scalar FP
 * ones. Asked before anything about FS, which does not gate them.
 */
static inline bool rv_vec_is_mem(uint32_t insn)
{
    const uint32_t w = (insn >> 12) & 7u;

    return w == 0u || w >= 5u;
}

/*
 * One vector instruction: OP-V, or a vector load or store. Returns the
 * exception it raised, RV_EXC_NONE if none, with *tval its value. Every
 * vector instruction is refused while mstatus.VS is Off, and marks it
 * Dirty when it writes vector state.
 */
rv_exc_t rv_hart_vec(rv_hart_t *h, uint32_t insn, uint32_t *tval);

/*
 * An unmasked segment or indexed access that a translator has checked,
 * with what its decoding found: bytes an element, bytes an index (0 for
 * the others), a segment's fields, and the registers from one field's
 * group to the next. True if every byte was plain RAM's and it is done;
 * false, from vstart on, and it is rv_hart_vec's.
 */
#define RV_VEC_SHAPE(eb, ib, fields, step)                                     \
    ((uint32_t)(eb) | ((uint32_t)(ib) << 4) | ((uint32_t)(fields) << 8) |      \
     ((uint32_t)(step) << 12))
bool rv_hart_vec_plain(rv_hart_t *h, uint32_t insn, uint32_t shape);

/*
 * VLMAX for a vtype, or 0 for one this unit cannot hold -- which vset
 * answers with vill. One definition for the vector unit and for the
 * translator, which resolves a vsetvli's at translation.
 */
uint32_t rv_vec_vlmax(uint32_t vtype);

#if RV_EXT_F
/*
 * rv_fpu.c's single precision, an element at a time, for Zve32f: the
 * scalar instructions' NaN, flag and rounding rules, through the same
 * functions. rm is a rounding mode 0-4; flags accrue. With F alone too,
 * where the JIT's backends redo an operation in it (the target's vfop):
 * the 16-bit conversions and the estimates are Zve32f's only.
 */
typedef enum {
    RV_VF_ADD,
    RV_VF_SUB,
    RV_VF_MUL,
    RV_VF_DIV,
    RV_VF_SQRT,
    RV_VF_MIN,
    RV_VF_MAX,
    RV_VF_FMA, /* a * b + c, one rounding */
    RV_VF_EQ,  /* 1 or 0, quiet */
    RV_VF_LT,  /* signalling */
    RV_VF_LE,
    RV_VF_CLASS,
    RV_VF_TO_I32,
    RV_VF_TO_U32,
    RV_VF_FROM_I32,
    RV_VF_FROM_U32,
    RV_VF_TO_I16, /* saturating, as Spike's f32_to_i16 */
    RV_VF_TO_U16,
    RV_VF_REC7,   /* the 7-bit estimates */
    RV_VF_RSQRT7,
} rv_vf_op_t;

uint32_t rv_vf32(rv_vf_op_t op, uint32_t a, uint32_t b, uint32_t c, uint32_t rm,
                 uint32_t *flags);
#endif

#if RV_EXT_ZVE32F
/* f[r] as a single (the canonical NaN if not NaN-boxed), and its write. */
uint32_t rv_vf32_reg(const rv_hart_t *h, uint32_t r);
void rv_vf32_set_reg(rv_hart_t *h, uint32_t r, uint32_t v);
/* An instruction's flags, into fflags, FS Dirty if they change it. */
void rv_vf32_accrue(rv_hart_t *h, uint32_t flags);

#if RV_EXT_ZVE64D
/* The same of doubles: the arithmetic, the comparisons, the class and the
 * estimates. Its conversions are rv_vf_cvt's. */
uint64_t rv_vf64(rv_vf_op_t op, uint64_t a, uint64_t b, uint64_t c, uint32_t rm,
                 uint32_t *flags);
uint64_t rv_vf64_reg(const rv_hart_t *h, uint32_t r);
void rv_vf64_set_reg(rv_hart_t *h, uint32_t r, uint64_t v);
#endif

#if RV_EXT_ZVE64F
/*
 * The conversions with 64 bits on a side, from and to a format: a single
 * or a double, an integer signed or not. Those from RV_VF_CVT_DOUBLE on
 * have a double on one, and are Zve64d's alone.
 */
typedef enum {
    RV_VF_CVT_NONE,
    RV_VF_F32_I64,
    RV_VF_F32_U64,
    RV_VF_I64_F32,
    RV_VF_U64_F32,
    RV_VF_CVT_DOUBLE,
    RV_VF_F64_I64 = RV_VF_CVT_DOUBLE,
    RV_VF_F64_U64,
    RV_VF_I64_F64,
    RV_VF_U64_F64,
    RV_VF_F64_I32,
    RV_VF_F64_U32,
    RV_VF_I32_F64,
    RV_VF_U32_F64,
    RV_VF_F32_F64,
    RV_VF_F64_F32,
    RV_VF_F64_F32_ROD, /* rounded to odd, whatever rm */
} rv_vf_cvt_t;

uint64_t rv_vf_cvt(rv_vf_cvt_t op, uint64_t a, uint32_t rm, uint32_t *flags);
#endif

/* RV_VF_TO_I16 or TO_U16 towards zero, n elements from s to d. */
void rv_vf_trunc16(uint8_t *d, const uint8_t *s, uint32_t n, bool is_signed,
                   uint32_t *flags);
extern const uint8_t rv_vf_rec7_table[128];
extern const uint8_t rv_vf_rsqrt7_table[128];
#endif

#endif /* RV32_RV_VEC_H */
