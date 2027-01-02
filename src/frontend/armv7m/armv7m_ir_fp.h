/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_ir_fp.h - the scalar floating-point instructions' lowering, and what
 * it has of armv7m_ir.c's. For the translators alone.
 */
#ifndef ARMV7M_IR_FP_H
#define ARMV7M_IR_FP_H

#include "armv7m_irb.h"

/* FPSCR, as an FGET's and an FPUT's register: behind s0 to s31. */
#define ARMV7M_IR_FPSCR 32u

/* One instruction of the unit's. False where the interpreter is to run it, with
 * whatever was emitted for the caller to discard. */
bool armv7m_ir_fp(T *t);

/* A register of the file, or FPSCR: in an IT block written where its condition
 * holds. */
static inline uint16_t armv7m_ir_fget(T *t, uint32_t n)
{
    return emu_ir_emit(t->b, EMU_IR_FGET, 0u, NOT, NOT, n, 0u);
}

static inline void armv7m_ir_fput(T *t, uint32_t n, uint16_t v)
{
    if (t->in_it) {
        v = sel(t, v, armv7m_ir_fget(t, n));
    }
    (void)emu_ir_emit(t->b, EMU_IR_FPUT, 0u, v, NOT, n, 0u);
}

/* EMU_IR_NATIVE's meaning: `w` as the manual writes it, its first halfword on top. */
void armv7m_ir_native(emu_cpu_t *cpu, uint32_t w);

/* armv7m_ir.c's: see there. */
bool armv7m_ir_literal(armv7m_cpu_t *c, uint32_t addr, uint32_t size, uint32_t *out);

#endif /* ARMV7M_IR_FP_H */
