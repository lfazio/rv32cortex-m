/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_armv81m_tz_mpu.c - whose an address is and which MPU answers, on the
 * Cortex-M55's frontend with TrustZone, against the reference
 * fuzz_armv8m_tz_mpu.c has and what ARMv8.1-M changes of it.
 */
#define FUZZ_ARMV81M 1
#include "fuzz_armv8m_tz_mpu.c"
