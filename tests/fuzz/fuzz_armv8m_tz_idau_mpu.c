/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_armv8m_tz_idau_mpu.c - whose an address is where the part has an
 * attribution unit of its own beside the SAU, the RP2350's (--part rp2350):
 * fuzz_armv8m_tz_mpu.c with that unit in its reference, its code over the
 * boot ROM's gates and its memory half in the peripherals.
 */
#define FUZZ_IDAU 1
#include "fuzz_armv8m_tz_mpu.c"
