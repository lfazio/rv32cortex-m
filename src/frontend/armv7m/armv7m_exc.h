/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_exc.h - what the two exception models share: armv7m_exc.c, the
 * Cortex-M7's, and armv8m_exc.c, the Cortex-M33's.
 *
 * Bitmaps of exceptions, the priorities, the banked stack pointers, the
 * vector and lockup are one code. A build without ARMv8-M has one user of
 * them and keeps them static, so that the F746's ARMv7-M interpreter --
 * whose speed moves with what LTO inlines -- is the code it was.
 */
#ifndef ARMV7M_EXC_H
#define ARMV7M_EXC_H

/*
 * The third is the Cortex-M55's, and is the M33's but for its memory's
 * errors, which are the M7's: imprecise, a frame's included.
 */

#include "armv7m/armv7m_cpu.h"

#include "emu/emu_bus.h"

/* CFSR: MMFSR in byte 0, BFSR in byte 1, UFSR in the top half. */
#define MMFSR_IACCVIOL (1u << 0)
#define MMFSR_DACCVIOL (1u << 1)
#define MMFSR_MUNSTKERR (1u << 3)
#define MMFSR_MSTKERR (1u << 4)
#define MMFSR_MLSPERR (1u << 5)
#define MMFSR_MMARVALID (1u << 7)
#define BFSR_IBUSERR (1u << 8)
#define BFSR_PRECISERR (1u << 9)
#define BFSR_IMPRECISERR (1u << 10)
#define BFSR_UNSTKERR (1u << 11)
#define BFSR_STKERR (1u << 12)
#define BFSR_LSPERR (1u << 13)
#define BFSR_BFARVALID (1u << 15)
#define FAR_VALID (MMFSR_MMARVALID | BFSR_BFARVALID)
#define UFSR_UNDEFINSTR (1u << 16)
#define UFSR_INVSTATE (1u << 17)
#define UFSR_INVPC (1u << 18)
#define UFSR_NOCP (1u << 19)
#define UFSR_STKOF (1u << 20) /* ARMv8-M */
#define UFSR_UNALIGNED (1u << 24)
#define UFSR_DIVBYZERO (1u << 25)

#define HFSR_VECTTBL (1u << 1)
#define HFSR_FORCED (1u << 30)
#define HFSR_DEBUGEVT (1u << 31)

#define SHCSR_MEMFAULTENA (1u << 16)
#define SHCSR_BUSFAULTENA (1u << 17)
#define SHCSR_USGFAULTENA (1u << 18)

#define CCR_NONBASETHRDENA (1u << 0) /* one, and reserved, on ARMv8-M */
#define CCR_UNALIGN_TRP (1u << 3)
#define CCR_BFHFNMIGN (1u << 8)
#define CCR_STKALIGN (1u << 9)
#define CCR_STKOFHFNMIGN (1u << 10) /* ARMv8-M */
#define CCR_BP (1u << 18)

#define FPCCR_ASPEN (1u << 31)
#define FPCCR_LSPEN (1u << 30)
#define FPCCR_LSPACT (1u << 0)
#define FPCCR_USER (1u << 1)
#define FPCCR_THREAD (1u << 3)
#define FPCCR_HFRDY (1u << 4)
#define FPCCR_MMRDY (1u << 5)
#define FPCCR_BFRDY (1u << 6)
#define FPCCR_MONRDY (1u << 8)
#define FPCCR_SPLIMVIOL (1u << 9) /* ARMv8-M, as the two after it */
#define FPCCR_UFRDY (1u << 10)
#define FPCCR_CLRONRET (1u << 28)

#define MPU_CTRL_ENABLE ARMV7M_MPU_CTRL_ENABLE
#define MPU_CTRL_HFNMIENA ARMV7M_MPU_CTRL_HFNMIENA
#define MPU_CTRL_PRIVDEFENA 4u

/* DebugMonitor could be taken, for a frame that is left for later. */
#if ARMV7M_TU
#define ARMV7M_MONRDY(c) (armv7m_has_tu(c) && armv7m_dbg_ready(c) ? FPCCR_MONRDY : 0u)
#else
#define ARMV7M_MONRDY(c) 0u
#endif

static inline bool bit_get(const uint32_t *m, uint32_t n)
{
    return ((m[n >> 5] >> (n & 31u)) & 1u) != 0u;
}

static inline void bit_put(uint32_t *m, uint32_t n, bool on)
{
    if (on) {
        m[n >> 5] |= 1u << (n & 31u);
    } else {
        m[n >> 5] &= ~(1u << (n & 31u));
    }
}

/* Which bank r[13] currently is: 1 for the process stack. */
static inline uint32_t active_bank(const armv7m_cpu_t *c)
{
    return (!armv7m_handler_mode(c) && (c->control & ARMV7M_CONTROL_SPSEL))
               ? 1u
               : 0u;
}

#if ARMV8M_ANY || ARMV7M_CORE_COUNT > 1
#define A7_SHARED

void pending_put(armv7m_cpu_t *c, uint32_t exc, bool on);
void sp_save(armv7m_cpu_t *c);
void sp_load(armv7m_cpu_t *c);
int32_t exc_prio(const armv7m_cpu_t *c, uint32_t exc);
int32_t group(const armv7m_cpu_t *c, int32_t p);
void lockup(armv7m_cpu_t *c, uint32_t pc);
bool vector_to(armv7m_cpu_t *c, uint32_t exc, uint32_t pc);
void stop_in(armv7m_cpu_t *c, uint32_t exc, uint32_t pc);
void return_chain(armv7m_cpu_t *c, uint32_t f, uint32_t ena, uint32_t excret);
bool pop_word(armv7m_cpu_t *c, uint32_t addr, uint32_t *v, bool priv);
bool cp10_on(const armv7m_cpu_t *c, bool priv);
bool tail_chain(armv7m_cpu_t *c, uint32_t excret);
void pend_imprecise(armv7m_cpu_t *c);
#else
#define A7_SHARED static
#endif

#endif /* ARMV7M_EXC_H */
