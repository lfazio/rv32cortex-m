/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv6m_mtb.h - the Micro Trace Buffer of a Cortex-M0+ (armv6m_mtb.c, docs/trace.md).
 *
 * A guest that leaves it alone pays for a test where the run loop begins, and one at an
 * exception's entry and return: what the other cores' trace units cost, by the same
 * means (armv7m_tu.h). While it traces the core is run an instruction at a time, and
 * translated code stands aside.
 */
#ifndef ARMV6M_MTB_H
#define ARMV6M_MTB_H

#include "emu/emu_cpu.h"

#include <stdbool.h>
#include <stdint.h>

struct armv7m_cpu;

typedef struct {
    uint32_t position; /* POSITION, MASTER and FLOW as they read */
    uint32_t master;
    uint32_t flow;
    uint32_t at;   /* the instruction that is next, or the EXC_RETURN     */
    uint32_t from; /* where the exception that is being entered returns   */
    uint16_t hw;   /* what is at `at`, and the halfword behind it          */
    uint16_t w1;
    bool entering; /* ...is being entered                                 */
    bool made;     /* the instruction at `at` is behind: an SVC's entry   */
    bool start;    /* no packet since tracing began                       */
    bool on;       /* `at` is from the last run                           */
    bool debugger; /* there is one, whom HALTREQ stops the core for       */
} armv6m_mtb_t;

void armv6m_mtb_reset(struct armv7m_cpu *c);
/* armv7m_run, with the buffer being written. */
emu_run_reason_t armv6m_mtb_run(struct armv7m_cpu *c, uint32_t budget, uint32_t *retired);
/* An exception entered, or returned from: ARMV7M_TU_ENTER or ARMV7M_TU_RETURN; and where
 * the one that is about to be entered returns to. */
void armv6m_mtb_exception(struct armv7m_cpu *c, uint32_t what);
void armv6m_mtb_from(struct armv7m_cpu *c, uint32_t pc);
/* A debugger comes or goes. */
void armv6m_mtb_debugger(struct armv7m_cpu *c, bool there);

/* NXP's Kinetis L have it here, and the table that names it two pages on. */
#define ARMV6M_MTB_BASE 0xF0000000u
#define ARMV6M_MTB_SIZE 0x3000u
extern const struct emu_dev_ops armv6m_mtb_ops;

#endif /* ARMV6M_MTB_H */
