/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_armv81m_tz_jit.c - ARMv8.1-M with the Security Extension, the
 * interpreter against the x86-64 JIT: fuzz_armv7m_jit.c with what
 * fuzz_armv81m_jit.c and fuzz_armv8m_tz_jit.c each add to it, and a second
 * configuration word for the first one's half.
 */
#define FUZZ_ARMV8M 1
#define FUZZ_ARMV81M 1
#define FUZZ_ARMV8M_TZ 1
#include "fuzz_armv7m_jit.c"
