/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv81m_pmu.h - a Cortex-M55's performance counters, and the registers that it
 * has beside an M33's: its record of errors, and those of its caches, tightly
 * coupled memories and power (armv81m_pmu.c; docs/frontend/armv81m.md).
 *
 * armv7m_tu.c has the time, and the pages that these are in: the counters cost a
 * guest that leaves them alone nothing.
 */
#ifndef ARMV81M_PMU_H
#define ARMV81M_PMU_H

#include "armv81m.h"

#include "armv7m/armv7m_tu.h"

#include "emu/emu_bus.h"

#include <stdbool.h>
#include <stdint.h>

#if ARMV81M_ANY && ARMV7M_TU
#define ARMV81M_PMU 1
#else
#define ARMV81M_PMU 0
#endif

/* Behind the ITM and the DWT, at 0xE000_0000. */
#define ARMV81M_PMU_PAGE 0x3000u
#define ARMV81M_RAS_PAGE 0x5000u
#define ARMV81M_PAGES 0x6000u

/* 0xE001_E000 */
#define ARMV81M_OWN_BASE 0xE001E000u
#define ARMV81M_OWN_SIZE 0x1000u

void armv81m_pmu_reset(void);
/* One that the program asked for, which leaves the counters and what is known of an
 * error, as it does the DWT (armv7m_exc.c). */
void armv81m_pmu_reset_again(void);

/* Is there a counter whose events are instructions or exceptions to be looked at,
 * and one of instructions or cycles by the number? `on`: DEMCR.TRCENA. */
bool armv81m_pmu_watches(bool on);
bool armv81m_pmu_times(void);
/* Has one that counts the time an interrupt at its overflow, in how many instructions is
 * the first; and has one with an interrupt overflowed, since this was last asked? */
bool armv81m_pmu_alarms(void);
uint32_t armv81m_pmu_until(uint32_t cyccnt);
bool armv81m_pmu_overflowed(void);
/* Does the PMU have CYCCNT count, whatever DWT_CTRL says? */
bool armv81m_pmu_cycles(void);

/* `n` instructions have gone by, and CYCCNT has wrapped or not. */
void armv81m_pmu_went(uint32_t n, bool wrapped);

/* The instruction at `pc` is about to be run; and it was. */
void armv81m_pmu_next(const armv7m_cpu_t *c, uint32_t pc);
/* And of an access that it made, which of the DWT's comparators have it. */
void armv81m_pmu_matched(uint32_t which);
void armv81m_pmu_made(const armv7m_cpu_t *c);
/* An exception's entry or exit, or the return that follows one (ARMV7M_TU_*), and the
 * address that an entry saved. */
void armv81m_pmu_exception(const armv7m_cpu_t *c, uint32_t what, uint32_t from);

/* The PMU's page and the error records', words alone: `cyccnt` is the DWT's. */
uint32_t armv81m_pmu_read(const armv7m_cpu_t *c, uint32_t r, uint32_t cyccnt);
void armv81m_pmu_write(const armv7m_cpu_t *c, uint32_t r, uint32_t v,
                       uint32_t *cyccnt);

/* Two of the System Control Space's: false for another. */
bool armv81m_scs_read(const armv7m_cpu_t *c, uint32_t r, uint32_t *out);
bool armv81m_scs_write(const armv7m_cpu_t *c, uint32_t r, uint32_t v);

extern const struct emu_dev_ops armv81m_own_ops;

#endif /* ARMV81M_PMU_H */
