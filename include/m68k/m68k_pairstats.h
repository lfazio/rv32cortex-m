/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_pairstats.h - the MC68000's half of the pair histogram.
 *
 * The histogram is frontend-agnostic and lives in emu/emu_pairstats.h;
 * this is only the table that reads an operation word. See the .c for
 * what it is exact about and where it approximates.
 */
#ifndef M68K_PAIRSTATS_H
#define M68K_PAIRSTATS_H

#include "emu/emu_pairstats.h"

#ifdef __cplusplus
extern "C" {
#endif

#if EMU_PAIR_STATS
/* What it is given is what the trace hook is: the instruction's words,
 * the first in the low bits, and not the fifth of one that has five. */
extern const emu_pair_ops_t m68k_pair_ops;
#endif

#ifdef __cplusplus
}
#endif

#endif /* M68K_PAIRSTATS_H */
