/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_armv8m_jit.c - the ARMv8-M interpreter against the x86-64 JIT:
 * fuzz_armv7m_jit.c for a Cortex-M33, whose frontend is the same sources.
 */
#define FUZZ_ARMV8M 1
#include "fuzz_armv7m_jit.c"
