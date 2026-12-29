/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_etm.h - the Cortex-M7's Embedded Trace Macrocell, an ETMv4
 * (armv7m_etm.c, docs/trace.md).
 *
 * armv7m_tu.c is all that calls it: it has the registers' region, runs the core an
 * instruction at a time while this traces, and takes the packets to the pin.
 */
#ifndef ARMV7M_ETM_H
#define ARMV7M_ETM_H

#include "armv7m/armv7m_tu.h"

struct armv7m_cpu;

void armv7m_etm_reset(void);
/* TRCPRGCTLR.EN: it traces, whether anything of what runs is to be traced or not. */
bool armv7m_etm_enabled(void);
/* DEMCR.TRCENA has been taken away. */
void armv7m_etm_cut(void);

/* Registers, `off` from 0xE004_1000. A program has the lock to open first. */
uint32_t armv7m_etm_read(uint32_t off, bool debugger);
void armv7m_etm_write(struct armv7m_cpu *c, uint32_t off, uint32_t v,
                      bool debugger);

/*
 * The instruction at `pc` comes next -- or none, `any` false: it is an EXC_RETURN --
 * and it has been made. Between the two there may be exceptions: `from` is where the
 * one that is entered returns to.
 */
void armv7m_etm_next(const struct armv7m_cpu *c, uint32_t pc, bool any);
void armv7m_etm_made(const struct armv7m_cpu *c);
void armv7m_etm_enter(const struct armv7m_cpu *c, uint32_t exc, uint32_t from);
void armv7m_etm_exit(void);
void armv7m_etm_return(const struct armv7m_cpu *c);
/* The FPU's registers have been put in the frame that was waiting for them. */
void armv7m_etm_lazy(void);
/* What is held for the sake of fewer bytes, let go. */
void armv7m_etm_flush(void);

/* armv7m_tu.c's: a packet on its way out, and the DWT's comparators of the pc that
 * have this one, a bit each. */
void armv7m_tu_etm_says(uint32_t id, const uint8_t *b, uint32_t n);
uint32_t armv7m_tu_matches(uint32_t pc);

#endif /* ARMV7M_ETM_H */
