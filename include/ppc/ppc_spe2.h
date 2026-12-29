/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ppc_spe2.h - SPE 2.1, the e200z760n3's, beside the e200z759n3's 1.1.
 *
 * One mnemonic to the decoder (PPC_M_SPE2) and one semantic to the
 * backends: which instruction it is, is a row of ppc_spe2.c's table, and
 * what the backends hand over is the row and the three register fields
 * in one word, `op`: 0:9 the row, 10:14 rD, 15:19 rA, 20:24 rB.
 */
#ifndef PPC_SPE2_H
#define PPC_SPE2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ppc/ppc_cpu.h"

/* The core with SPE 2.1: its instructions, SPEFSCR[RM], and its rule for
 * alignment (6.2.10.2), under which only the doubleword accesses fault,
 * and off a word (CMake's PPC_SPE2). */
#ifndef PPC_SPE2
#define PPC_SPE2 0
#endif

#if PPC_SPE2

#define PPC_SPE2_OP_MASK 0x01FFFFFFu

/* The operands of the word `w` at `row`. */
static inline uint32_t ppc_spe2_op(uint32_t row, uint32_t w)
{
    return row | (((w >> 21) & 31u) << 10) | (((w >> 16) & 31u) << 15) |
           (((w >> 11) & 31u) << 20);
}

/*
 * The row of a word whose primary opcode is 4. Or -1, not one of its
 * slots; or RESERVED, a slot with a field no row has, or a form that the
 * manual makes illegal: an update form of no offset, or of rA = 0.
 */
#define PPC_SPE2_RESERVED (-2)
int32_t ppc_spe2_find(uint32_t w);

/* One instruction, MSR[SPE] already asked. False when it raised. */
bool ppc_spe2_exec(ppc_cpu_t *c, uint32_t op, uint32_t pc);

/*
 * What the translator makes of `op`: a load or a store of eight bytes as
 * they are, of any element, from rA|0 + rB or an offset (the rB field,
 * in doublewords), rA taking the address or not. 0 for everything else,
 * the forms that modify rA by its control word among it.
 */
#define PPC_SPE2_DW 1u
#define PPC_SPE2_DW_STORE 2u
#define PPC_SPE2_DW_X 4u
#define PPC_SPE2_DW_U 8u
#define PPC_SPE2_DW_B 16u /* of bytes: aligned to nothing */
uint32_t ppc_spe2_dword(uint32_t op);

uint32_t ppc_spe2_rows(void);
const char *ppc_spe2_name(uint32_t row);

/*
 * Its operands as the assembler has them, a letter each: d a b the
 * registers of those fields, A the rA field as a number and S signed,
 * k the rB field's operand bits, i and j a lane of rD's and of rA's,
 * x an offset in the opcode's low bits, c a CR field, m an offset(rA).
 */
const char *ppc_spe2_form(uint32_t row);

/* The number that `letter` is in the word `w`. */
int32_t ppc_spe2_operand(uint32_t row, uint32_t w, char letter);

/* ppc_spe.c's, for the loads and stores here. */
void ppc_spe_overflow(ppc_cpu_t *c, bool ovh, bool ovl);
bool ppc_spe_fault(ppc_cpu_t *c, uint32_t pc, bool store, ppc_ivor_t x);
bool ppc_spe_aligned(ppc_cpu_t *c, uint32_t pc, uint32_t ea, uint32_t size,
                     uint32_t el, bool store);
bool ppc_spe_page(ppc_cpu_t *c, uint32_t pc, uint32_t ea, bool *le);
bool ppc_spe_store_ok(ppc_cpu_t *c, uint32_t pc, uint32_t ea, uint32_t size,
                      uint32_t width, bool *le);

#endif /* PPC_SPE2 */

#endif /* PPC_SPE2_H */
