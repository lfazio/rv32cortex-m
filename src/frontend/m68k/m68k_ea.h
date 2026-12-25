/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_ea.h - the addressing modes' categories and the filling in of a
 * decoded instruction, for the 68000's decoder and the 68020's.
 */
#ifndef M68K_EA_H
#define M68K_EA_H

#include "m68k/m68k_decode.h"

/* The PRM's categories (table 2-4), one bit a mode: 0 to 6 by mode, then
 * mode 7's registers 0 to 4 as 7 to 11. */
#define EM_DN 0x001u
#define EM_AN 0x002u
#define EM_IND 0x004u
#define EM_POST 0x008u
#define EM_PRE 0x010u
#define EM_DISP 0x020u
#define EM_INDEX 0x040u
#define EM_ABS 0x180u
#define EM_PC 0x600u
#define EM_IMM 0x800u

#define EM_CTRL_ALT (EM_IND | EM_DISP | EM_INDEX | EM_ABS)
#define EM_CTRL (EM_CTRL_ALT | EM_PC)
#define EM_MEM_ALT (EM_CTRL_ALT | EM_POST | EM_PRE)
#define EM_DATA_ALT (EM_MEM_ALT | EM_DN)
#define EM_DATA (EM_DATA_ALT | EM_PC | EM_IMM)
#define EM_ALL (EM_DATA | EM_AN)

static bool ea_in(uint32_t ea, uint32_t set)
{
    const uint32_t mode = M68K_EA_MODE(ea);
    const uint32_t bit = (mode < 7u) ? mode : 7u + M68K_EA_REG(ea);

    return bit < 12u && ((set >> bit) & 1u) != 0u;
}

/* Two operands, and the length that follows from them. */
static void set(m68k_insn_t *d, m68k_op_t op, uint32_t size, uint32_t src, uint32_t dst)
{
    d->op = (uint8_t)op;
    d->size = (uint8_t)size;
    d->src = (uint8_t)src;
    d->dst = (uint8_t)dst;
    d->words = (uint8_t)(1u + m68k_ea_words(src, size) + m68k_ea_words(dst, size));
}

/* The usual size field, bits 7:6; 3 is not a size. */
static const uint8_t k_size[4] = {1u, 2u, 4u, 0u};

#endif /* M68K_EA_H */
