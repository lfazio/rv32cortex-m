/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_debug.h - what stops a Cortex-M7, an M33 and an M55, or interrupts them: the
 * breakpoint unit (FPB), the debug events of the DWT, a step, and DebugMonitor, which
 * they are to a program; or the debugger, where the gdb stub has one (docs/gdb.md).
 *
 * **Nothing here is asked while the core runs.** A breakpoint and a step have the core
 * run an instruction, or an exception's entry, at a time (`each`), by the same switch as
 * the trace units (armv7m_tu.h); BKPT is an instruction that the interpreter has anyway;
 * and a watchpoint is found where the DWT compares.
 */
#ifndef ARMV7M_DEBUG_H
#define ARMV7M_DEBUG_H

#include "armv7m/armv7m_decode.h"

#include "emu/emu_cpu.h"

#include <stdbool.h>
#include <stdint.h>

#define ARMV7M_FPB_CODE 8u /* comparators, on all three */

typedef struct {
    uint32_t demcr; /* what is kept of it: all but MON_PEND, TRCENA and SDME */
    uint32_t dfsr;
    uint32_t dhcsr; /* the C_ bits that a program can set                    */
    uint32_t dcrdr;
    uint32_t fp_comp[ARMV7M_FPB_CODE];
    uint32_t dauth; /* DAUTHCTRL, TrustZone's                                */
    bool fp_on;
    bool fp_locked; /* an M7's, which begins unlocked                        */
    bool sdme;      /* as it was when DebugMonitor became pending            */

    bool debugger;  /* one is there, and has the events                      */
    bool wanted;    /* ...by a test, which has no event for it              */
    bool each;      /* an instruction or an entry at a time                  */
    bool fpb;       /* ...for a breakpoint's sake                            */
    bool running;   /* armv7m_dbg_run is at it                               */
    bool paused;    /* an entry or a return was the whole of it              */
    bool entered;
    bool armed;     /* a step has begun                                      */
    bool stop;      /* for the debugger                                      */
} armv7m_dbg_t;

struct armv7m_cpu;

/* A power-on's, or a warm one, which leaves the breakpoints and vector catch. */
void armv7m_dbg_reset(struct armv7m_cpu *c, bool cold);

/* What `each` is to be, `events` saying that the DWT may have some and `pcs` that they
 * are of a pc; armv7m_tu.c asks, when a register of either has changed. */
void armv7m_dbg_look(struct armv7m_cpu *c, bool events, bool pcs);
/* armv7m_run while it is. */
emu_run_reason_t armv7m_dbg_run(struct armv7m_cpu *c, uint32_t budget,
                                uint32_t *retired);
/* An exception was entered, or returned from, while it is. */
void armv7m_dbg_landed(struct armv7m_cpu *c, bool entered);

/* BKPT: is it an exception, and not the program's end? */
bool armv7m_dbg_bkpt(struct armv7m_cpu *c);
/* Of ARMV7M_X_DEBUG, the exception: DebugMonitor, or else HardFault. */
uint32_t armv7m_dbg_raised(struct armv7m_cpu *c);

/* Could a comparator's event be, whatever the priority; and here is one: false if
 * nobody takes it, and then it never was. */
bool armv7m_dbg_wanted(const struct armv7m_cpu *c);
bool armv7m_dbg_watchpoint(struct armv7m_cpu *c);
/* A counter of the M55's has overflowed and its interrupt is on. */
void armv7m_dbg_overflow(struct armv7m_cpu *c);
/* FPCCR.MONRDY, as a frame is left for later. */
bool armv7m_dbg_ready(const struct armv7m_cpu *c);

/* The registers of the System Control Space: false for an offset that is none. */
bool armv7m_dbg_read(struct armv7m_cpu *c, uint32_t r, uint32_t *out);
bool armv7m_dbg_write(struct armv7m_cpu *c, uint32_t r, uint32_t v);
/* ...which of them need the count written down (armv7m_tu_waits). */
bool armv7m_dbg_waits(const struct armv7m_cpu *c, uint32_t r);

/* DEMCR.SDME: is DebugMonitor the Secure state's? And are the DWT's comparators blind
 * in that state? */
bool armv7m_dbg_sdme(const struct armv7m_cpu *c);
bool armv7m_dbg_blind(const struct armv7m_cpu *c);

/* The breakpoint unit's page, 0xE0002000. */
uint32_t armv7m_fpb_read(const struct armv7m_cpu *c, uint32_t r);
void armv7m_fpb_write(struct armv7m_cpu *c, uint32_t r, uint32_t v);

/* The gdb stub's word that it is there, before each run, or has gone. */
void armv7m_dbg_debugger(struct armv7m_cpu *c, bool there);
/* Why armv7m_run has ended, if that was for the debugger. */
emu_run_reason_t armv7m_dbg_why(struct armv7m_cpu *c, emu_run_reason_t why);

#endif /* ARMV7M_DEBUG_H */
