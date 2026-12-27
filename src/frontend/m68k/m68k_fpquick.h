/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_fpquick.h - the commonest arithmetic of both floating-point units, for
 * the operands nearly all of it has.
 *
 * Numbers with their first bit where it belongs, a result inside the format
 * it is rounded to, and nothing to report but, perhaps, that it is not exact,
 * which nobody has asked to be told. Anything else is refused with nothing
 * changed, and is m68k_fpu.c's or m68040_fpu.c's: they are the meaning of
 * these too, and say what the rest does.
 */
#ifndef M68K_FPQUICK_H
#define M68K_FPQUICK_H

#include "m68k/m68k_fpu.h"

/* FPn and an operand as m68k_fpu_operate has it, for either unit: false, and
 * nothing is changed. */
bool m68k_fpu_quick(m68k_fpu_t *f, uint32_t cmd, const uint32_t op[3]);

/* The same for FMOVE to memory, whose operand is then to be stored: it has no
 * more to report. Not for packed decimal. */
bool m68k_fpu_quick_store(m68k_fpu_t *f, uint32_t cmd, uint32_t op[3]);

/* And in its two halves, for who has to know that there is an operand before
 * asking where it goes: what it is, with nothing changed, and that it went. */
bool m68k_fpu_quick_operand(const m68k_fpu_t *f, uint32_t cmd, uint32_t op[3], bool *was_cut);
void m68k_fpu_quick_stored(m68k_fpu_t *f, uint32_t cmd, bool was_cut);

/* m68k_fpu_operate and m68k_fpu_store without it, for the test that holds one
 * to the other. */
uint32_t m68k_fpu_operate_long(m68k_fpu_t *f, uint32_t cmd, const uint32_t op[3]);
uint32_t m68k_fpu_store_long(m68k_fpu_t *f, uint32_t cmd, uint32_t k, uint32_t op[3]);

#endif /* M68K_FPQUICK_H */
