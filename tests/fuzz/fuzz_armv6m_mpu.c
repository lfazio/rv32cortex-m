/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_armv6m_mpu.c - PMSAv6, a Cortex-M0+'s MPU, against a reference
 * written from the architecture's pseudocode: see fuzz_armv7m_mpu.c.
 */
#define FUZZ_ARMV6M 1
#include "fuzz_armv7m_mpu.c"
