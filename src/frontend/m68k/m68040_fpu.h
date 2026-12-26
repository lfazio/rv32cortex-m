/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68040_fpu.h - the floating-point unit inside a 68040.
 *
 * A 68882's registers and a tenth of its instructions: the rest, packed
 * decimal, denormalized operands, and any result that overflows or
 * underflows are left to Motorola's package (the M68040FPSP), which is told
 * what there is to do by the state frame FSAVE writes. So this file has the
 * frames, and what FRESTORE does with one that the package has corrected.
 */
#ifndef M68040_FPU_H
#define M68040_FPU_H

#include "m68k/m68k_fpu.h"

#if M68K_020

typedef enum {
    M68040_FP_ILLEGAL, /* nobody's: a plain F-line trap                    */
    M68040_FP_MISSING, /* a 68882's, which the package has                 */
    M68040_FP_NATIVE,
} m68040_fp_t;

/* A command of the classes REG and EA. */
m68040_fp_t m68040_fpu_has(uint32_t cmd);

/* The vector of an exception that waits, or zero. It goes on waiting until
 * an FSAVE takes it away. */
uint32_t m68040_fpu_report(m68k_fpu_t *f);

/* The same, of one that an FMOVE to memory left. */
uint32_t m68040_fpu_after(m68k_fpu_t *f);

/* A native command. What it has to report waits for the next one. */
void m68040_fpu_operate(m68k_fpu_t *f, uint32_t cmd, const uint32_t op[3]);

/* The state a command that is missing leaves, for the F-line's handler. */
void m68040_fpu_missing(m68k_fpu_t *f, uint32_t cmd, const uint32_t op[3]);

/* FPm to <ea>: `*stored` whether there is an operand to store, and the
 * vector to take after it, or zero. */
uint32_t m68040_fpu_store(m68k_fpu_t *f, uint32_t cmd, uint32_t op[3], bool *stored);

uint32_t m68040_fpu_save(m68k_fpu_t *f, uint32_t w[M68K_FPU_FRAME_WORDS]);
int32_t m68040_fpu_frame_words(uint32_t first);
void m68040_fpu_restore(m68k_fpu_t *f, const uint32_t *w);

/* Section 10.7's clocks, everything in the cache and nothing in the way. */
uint32_t m68040_fpu_cycles(uint32_t cmd);

#endif /* M68K_020 */
#endif /* M68040_FPU_H */
