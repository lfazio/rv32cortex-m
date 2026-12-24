/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_armv81m_jit.c - the ARMv8.1-M interpreter against the x86-64 JIT:
 * fuzz_armv7m_jit.c for a Cortex-M55, whose frontend is the same sources
 * and the vector unit's.
 */
#define FUZZ_ARMV8M 1
#define FUZZ_ARMV81M 1
#include "fuzz_armv7m_jit.c"
