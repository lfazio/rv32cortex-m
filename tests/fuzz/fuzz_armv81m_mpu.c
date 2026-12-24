/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_armv81m_mpu.c - PMSAv8 on the Cortex-M55's frontend, against the
 * reference fuzz_armv8m_mpu.c has: see fuzz_armv7m_mpu.c.
 */
#define FUZZ_ARMV8M 1
#define FUZZ_ARMV81M 1
#include "fuzz_armv7m_mpu.c"
