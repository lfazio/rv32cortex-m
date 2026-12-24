/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_armv8m_mpu.c - PMSAv8, a Cortex-M33's MPU, against a reference
 * written from the architecture's pseudocode: see fuzz_armv7m_mpu.c.
 */
#define FUZZ_ARMV8M 1
#include "fuzz_armv7m_mpu.c"
