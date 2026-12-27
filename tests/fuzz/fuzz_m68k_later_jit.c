/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_m68k_later_jit.c - fuzz_m68k_jit.c for a 68020, a 68030 and a 68040:
 * four more bytes before the program choose which, whether its memory
 * management unit is on and what its tables say (LATER_*).
 */
#define FUZZ_LATER 1
#include "fuzz_m68k_jit.c"
