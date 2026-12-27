/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_armv6m_jit.c - the ARMv6-M interpreter against the x86-64 JIT:
 * fuzz_armv7m_jit.c for a Cortex-M0+, whose frontend is the same sources.
 */
#define FUZZ_ARMV6M 1
#include "fuzz_armv7m_jit.c"
