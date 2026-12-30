/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_etm.h - the Embedded Trace Macrocell of a Cortex-M7, an M33 and an M55, an
 * ETMv4 (armv7m_etm.c, docs/trace.md).
 *
 * armv7m_tu.c has the registers' region, runs the core an instruction at a time while
 * this traces, and takes the packets to the pin. Translated code tells it of each
 * branch by itself, where that is all there is to tell (armv7m_etm_quiet).
 */
#ifndef ARMV7M_ETM_H
#define ARMV7M_ETM_H

#include "armv7m/armv7m_tu.h"

struct armv7m_cpu;

void armv7m_etm_reset(const struct armv7m_cpu *c);
/* TRCPRGCTLR.EN: it traces, whether anything of what runs is to be traced or not. */
bool armv7m_etm_enabled(void);
/* DEMCR.TRCENA has been taken away: an M7's stops, and ARMv8-M's have nothing to do
 * with it. */
void armv7m_etm_cut(void);

/* Registers, `off` from 0xE004_1000. A program has the lock to open first. */
uint32_t armv7m_etm_read(uint32_t off, bool debugger);
void armv7m_etm_write(uint32_t off, uint32_t v, bool debugger);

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
/* The FPU's registers have been put in the frame that was waiting for them, by the
 * instruction at `pc`. */
void armv7m_etm_lazy(const struct armv7m_cpu *c, uint32_t pc);
/* What is held for the sake of fewer bytes, let go. */
void armv7m_etm_flush(void);

/*
 * Translated code's side. Between two branches there is nothing to tell but how far
 * it went, as long as nothing that this has been set to do looks at each instruction.
 */
bool armv7m_etm_quiet(void);
/* Would the instruction w, w1 have to be told of? */
bool armv7m_etm_atom(const struct armv7m_cpu *c, uint16_t w, uint16_t w1);
/* Blocks are about to run, from the core's pc on. */
void armv7m_etm_resume(const struct armv7m_cpu *c);
/* And no more, for now. */
void armv7m_etm_rest(void);
/* All before `pc` has been made, in a line from where the last branch went. */
void armv7m_etm_reached(const struct armv7m_cpu *c, uint32_t pc);
/* And the branch at `pc`, which went to `to`. */
enum {
    ARMV7M_ETM_DIRECT = 0, /* bit 0 of `to`: whether it was taken; the rest all are */
    ARMV7M_ETM_CALL,
    ARMV7M_ETM_INDIRECT,
    ARMV7M_ETM_INDIRECT_CALL,
    ARMV7M_ETM_ISB,
    ARMV7M_ETM_KINDS
};
void armv7m_etm_branch(const struct armv7m_cpu *c, uint32_t pc, uint32_t to,
                       uint32_t kind);

/* armv7m_tu.c's: a packet on its way out, and the DWT's comparators of the pc that
 * have this one, a bit each. */
void armv7m_tu_etm_says(uint32_t id, const uint8_t *b, uint32_t n);
uint32_t armv7m_tu_matches(uint32_t pc);

#endif /* ARMV7M_ETM_H */
