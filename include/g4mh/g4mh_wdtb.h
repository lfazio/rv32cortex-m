/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_wdtb.h - the window watchdog timer, RH850/U2B section 33.
 *
 * One per PE on the U2B6, WDTB0 to WDTB2 (table 33.9 pairs WDTBn with
 * CPUn). A 16-bit counter on CLK_WDTB (g4mh_clock.h), restarted by an
 * activation code in the trigger register; it overflows after 2^9 to
 * 2^16 counts, interrupts at 75% of that or at WIS, and may only be
 * triggered while its window is open.
 *
 * **An error goes to the ECM, not to a core.** Overflow, a wrong
 * activation code, a trigger outside the window and a changed setting
 * all assert WDTBnTRES, and the Error Control Module decides what
 * happens: an EI or FE level interrupt to the cores it is configured
 * for, an internal reset, both or neither. WDTBnTNMI, which NMI mode
 * adds, goes to the PIC's Hi-Z control for the motor timers' outputs,
 * not to an interrupt controller. So the device reports the error
 * through `error`, and the frontend hands it to the ECM (g4mh_ecm.h),
 * which out of reset makes an internal reset of WDTB0's, error 228, and
 * nothing of the others'.
 *
 * The option bytes choose the start mode, the activation code and what
 * the settings are out of reset (g4mh_option.h).
 *
 * After an error the counter "does not change until internal reset is
 * generated": the unit is latched and ignores everything until it is
 * reset.
 */
#ifndef G4MH_WDTB_H
#define G4MH_WDTB_H

#include <stdbool.h>
#include <stdint.h>

#include "emu/emu_dev.h"

struct g4mh_intc;

/* Three units on the U2B6 (table 33.1). */
#define G4MH_WDTB_COUNT 3u

/* Table 33.3: even units in P-Bus group 5, odd ones in group 11. */
#define G4MH_WDTB_BASE(n)                                                      \
    ((((n) & 1u) != 0u ? 0xFF899000u : 0xFFBF1000u) + 0x200u * ((n) >> 1))
#define G4MH_WDTB_SIZE 0x100u

/* INTWDTBnTIT is interrupt 22 for every unit, on its own PE's INTC1. */
#define G4MH_WDTB_CHANNEL 22u

/* Its error, as the ECM numbers it (table 33.6). */
#define G4MH_WDTB_ECM_ERROR(n) (228u + 32u * (n))

#define G4MH_WDTB_WDTE 0x00u /* 8: the trigger, fixed code    */
#define G4MH_WDTB_EVAC 0x04u /* 8: the trigger, varying code  */
#define G4MH_WDTB_REF 0x08u  /* 8: VAC reference, read-only   */
#define G4MH_WDTB_MD 0x0Cu   /* 8 */
#define G4MH_WDTB_WOST 0x10u /* 16 */
#define G4MH_WDTB_WIS 0x14u  /* 16 */

#define G4MH_WDTB_MD_WMS 0x80u /* window and interrupt by WOST/WIS */
#define G4MH_WDTB_MD_OVF_SHIFT 4u
#define G4MH_WDTB_MD_OVF_MASK 0x70u /* overflow at 2^(9 + OVF) counts */
#define G4MH_WDTB_MD_WIE 0x08u      /* WDTBnTIT enabled                */
#define G4MH_WDTB_MD_ERM 0x04u      /* reset mode, not NMI mode        */
#define G4MH_WDTB_MD_WS_MASK 0x03u  /* window open 25, 50, 75, 100%    */

/* Table 33.20: as shipped, and WOST of the units that have no say. */
#define G4MH_WDTB_MD_RESET 0x7Fu
#define G4MH_WDTB_WOST_RESET 0x0010u

#define G4MH_WDTB_CODE 0xACu /* the fixed activation code           */
#define G4MH_WDTB_IDLE 0x2Cu /* what a trigger register reads, run 0 */

/* What the option bytes say of this unit, which a reset reads. */
typedef struct g4mh_wdtb_options {
    bool default_start; /* counting from reset, settings fixed */
    bool vac;           /* the varying activation code         */
    uint8_t md;         /* and its three registers' values     */
    uint16_t wost;
    uint16_t wis;
} g4mh_wdtb_options_t;

/* An error, as the ECM would see it: WDTBnTRES from unit `unit`. */
typedef void (*g4mh_wdtb_error_fn)(void *ctx, unsigned unit);

typedef struct g4mh_wdtb {
    unsigned unit;
    struct g4mh_intc *intc; /* this unit's PE's controller, or NULL */
    g4mh_wdtb_error_fn error;
    void *error_ctx;
    bool vac;
    bool default_start;

    bool running;
    bool triggered; /* once: from then on there is a window */
    bool failed; /* an error was reported: latched until reset */

    uint8_t md;
    uint16_t wost;
    uint16_t wis;
    /*
     * Writes to each setting since reset. Before the first trigger the
     * first is free and a second may only repeat it; once counting,
     * any change is an error (table 33.22).
     */
    uint8_t md_writes;
    uint8_t wost_writes;
    uint8_t wis_writes;

    uint8_t ref;  /* VAC: the reference the next code is computed from */
    uint8_t evac; /* VAC: the last code written, which EVAC reads      */
    bool evac_written;

    uint64_t base; /* in counts: the last trigger                      */
    bool tit_done; /* this period's interrupt has been raised         */
    uint64_t now;
} g4mh_wdtb_t;

void g4mh_wdtb_init(g4mh_wdtb_t *w, unsigned unit, struct g4mh_intc *intc,
                    const g4mh_wdtb_options_t *opts, g4mh_wdtb_error_fn error,
                    void *error_ctx);

/* Up to `now`, in periods of CLK_WDTB since the reset. */
void g4mh_wdtb_set_time(g4mh_wdtb_t *w, uint64_t now);

/* A context is one g4mh_wdtb_t, mapped at G4MH_WDTB_BASE(n). */
extern const emu_dev_ops_t g4mh_wdtb_ops;

#endif /* G4MH_WDTB_H */
