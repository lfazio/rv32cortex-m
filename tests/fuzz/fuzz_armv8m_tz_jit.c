/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_armv8m_tz_jit.c - ARMv8-M with the Security Extension, the interpreter
 * against the x86-64 JIT: fuzz_armv7m_jit.c with a program in two halves,
 * one a state's (tz_build() there).
 */
#define FUZZ_ARMV8M 1
#define FUZZ_ARMV8M_TZ 1
#include "fuzz_armv7m_jit.c"
