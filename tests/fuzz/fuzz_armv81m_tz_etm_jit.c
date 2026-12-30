/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_armv81m_tz_etm_jit.c - fuzz_armv81m_tz_jit.c with the core's trace on: a
 * configuration word more, the last, for what its ETM is to do, and both
 * backends' trace compared by the byte.
 */
#define FUZZ_ETM_WORD 1u
#include "fuzz_armv81m_tz_jit.c"
