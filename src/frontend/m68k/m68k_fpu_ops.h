/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_fpu_ops.h - what the coprocessors and the 68040's own unit compute
 * alike: m68k_fpu.c has it, and m68040_fpu.c takes it from here.
 */
#ifndef M68K_FPU_OPS_H
#define M68K_FPU_OPS_H

#include "m68k/m68k_fpu.h"

#include "m68k_fpmath.h"

#define M68K_FPU_QUIET (1ull << 62)
#define M68K_FPU_INTEGER (1ull << 63)
#define M68K_FPU_EXC_BYTE 0xFF00u
#define M68K_FPCR_WRITABLE 0x0000FFF0u
#define M68K_FPSR_WRITABLE 0x0FFFFFF8u

fpw_t m68k_fpu_from_reg(m68k_fpreg_t r);
/* A number that fpw_finish has passed for one of the extended formats. */
m68k_fpreg_t m68k_fpu_to_reg(fpw_t v);
fpw_t m68k_fpu_from_memory(uint32_t fmt, const uint32_t op[3], fpw_round_t mode,
                           uint32_t *exc);

/* The exception byte's bits, and what they accrue. */
void m68k_fpu_raise(m68k_fpu_t *f, uint32_t exc);
/* The vector of the first of those that are both set and enabled, or 0. */
uint32_t m68k_fpu_vector_of(const m68k_fpu_t *f);
uint32_t m68k_fpu_from_finish(uint32_t e);
void m68k_fpu_set_cc(m68k_fpu_t *f, fpw_t v);

/* None of these is given a NaN. */
fpw_t m68k_fpu_add(fpw_t a, fpw_t b, fpw_round_t mode, uint32_t *exc);
fpw_t m68k_fpu_multiply(fpw_t a, fpw_t b, uint32_t *exc);
fpw_t m68k_fpu_divide(fpw_t a, fpw_t b, uint32_t *exc);
fpw_t m68k_fpu_square_root(fpw_t a, uint32_t *exc);
fpw_t m68k_fpu_cut24(fpw_t v);
void m68k_fpu_compare(m68k_fpu_t *f, fpw_t y, fpw_t x);

/* The rounding precision FPCR names. */
const fpw_format_t *m68k_fpu_precision(const m68k_fpu_t *f);

uint32_t m68k_fpu_to_integer(fpw_t v, uint32_t bits, fpw_round_t mode, uint32_t *exc);
/* `v` in memory as a single, a double or an extended, which fpw_finish has
 * passed for that format. */
void m68k_fpu_to_memory(uint32_t fmt, fpw_t v, uint32_t op[3]);

#endif /* M68K_FPU_OPS_H */
