/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_clock.h - the clock controller, RH850/U2B section 15.
 *
 * Out of reset the part runs from its 200 MHz internal oscillator: the
 * cores at 100 MHz and the timers' clock at 20, a quarter of what every
 * driver is written for. A program brings the main oscillator and the PLL
 * up, or finds them started by an option byte, waits for them, lowers the
 * divider, moves the two system clocks over and raises the divider again
 * (figure 15.11). This is that, and it is what turns the platform's
 * microseconds into the counts of each device: a device is told how many
 * periods of its own clock have gone by and knows no frequency.
 *
 * **A status register is not its control register.** CKS_<name>S says which
 * source is in use, so a selector told to take a clock that does not run
 * stays where it was and moves when that clock is stable. The manual only
 * says that this "is not guaranteed"; it is what a driver that forgot to
 * wait sees here, and one that waits for the status register is right on
 * both.
 *
 * Left out: the standby modes and their stop masks, which are only stored,
 * the clock monitors (section 16), the modulation of the SSCG, which moves
 * its frequency by up to 5% and its registers here by nothing, and SSCG1,
 * which is the DFP's: the U2B6 has none, and its registers are read-only.
 */
#ifndef G4MH_CLOCK_H
#define G4MH_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

#include "emu/emu_dev.h"

/* Tables 15.13 and 15.14: the ISO area's registers and the AWO area's. */
#define G4MH_CLK_ISO_BASE 0xFF980000u
#define G4MH_CLK_ISO_SIZE 0x0800u /* the reset controller's come next */
#define G4MH_CLK_AWO_BASE 0xFF988000u
#define G4MH_CLK_AWO_SIZE 0x0400u

/* Offsets from the ISO area's base, for both: the AWO area is at 8000H. */
#define G4MH_CLK_PLLE 0x0000u
#define G4MH_CLK_PLLS 0x0004u
#define G4MH_CLK_PLLSTPM 0x000Cu
#define G4MH_CLK_SSCGC 0x002Cu
#define G4MH_CLK_SSCG1C 0x004Cu
#define G4MH_CLK_CKS_CLEANC 0x0100u
#define G4MH_CLK_CKS_CLEANS 0x0108u
#define G4MH_CLK_CKS_SSCGC 0x0110u
#define G4MH_CLK_CKS_SSCGS 0x0114u
#define G4MH_CLK_CKS_SSCG1C 0x0118u
#define G4MH_CLK_CKS_SSCG1S 0x011Cu
#define G4MH_CLK_CKD_PLLC 0x0120u
#define G4MH_CLK_CKD_PLLS 0x0128u
#define G4MH_CLK_CKD_SSCGC 0x0130u
#define G4MH_CLK_CKD_SSCGS 0x0134u
#define G4MH_CLK_CKD_SSCG1C 0x0138u
#define G4MH_CLK_CKD_SSCG1S 0x013Cu
#define G4MH_CLK_CKS_RLINC 0x0140u
#define G4MH_CLK_CKS_RLINS 0x0148u
#define G4MH_CLK_CKS_RCANC 0x0150u
#define G4MH_CLK_CKS_RCANS 0x0158u
#define G4MH_CLK_CKS_MSPIC 0x0170u
#define G4MH_CLK_CKS_MSPIS 0x0178u
#define G4MH_CLK_CKS_SWDTC 0x0190u
#define G4MH_CLK_CKS_SWDTS 0x0198u
#define G4MH_CLK_KCPROT1 0x0700u
#define G4MH_CLK_MOSCE 0x8000u
#define G4MH_CLK_MOSCS 0x8004u
#define G4MH_CLK_MOSCSTPM 0x800Cu
#define G4MH_CLK_HSOSCS 0x8100u
#define G4MH_CLK_HSOSCSTPM 0x8104u
#define G4MH_CLK_CKS_AWDTC 0x8200u
#define G4MH_CLK_CKS_AWDTS 0x8208u
#define G4MH_CLK_CKS_ATAUJC 0x8210u
#define G4MH_CLK_CKS_ATAUJS 0x8218u
#define G4MH_CLK_CKS_ARTCAC 0x8220u
#define G4MH_CLK_CKS_ARTCAS 0x8228u
#define G4MH_CLK_CKS_AADCC 0x8230u
#define G4MH_CLK_CKS_AADCS 0x8238u
#define G4MH_CLK_CKS_EXTCLK0C 0x8250u
#define G4MH_CLK_CKS_EXTCLK0S 0x8258u
#define G4MH_CLK_CKD_EXTCLK0C 0x8260u
#define G4MH_CLK_CKD_EXTCLK0S 0x8268u
#define G4MH_CLK_CKS_EXTCLK1C 0x8270u
#define G4MH_CLK_CKS_EXTCLK1S 0x8278u
#define G4MH_CLK_CKD_EXTCLK1C 0x8280u
#define G4MH_CLK_CKD_EXTCLK1S 0x8288u
#define G4MH_CLK_CKS_WDTC 0x8300u
#define G4MH_CLK_CKS_WDTS 0x8308u

#define G4MH_CLK_KEY 0xA5A5A500u /* CLKKCPROT1's, and KCE in bit 0 */

/* PLLE and MOSCE, then PLLS and MOSCS. */
#define G4MH_CLK_ENTRG 0x1u
#define G4MH_CLK_DISTRG 0x2u
#define G4MH_CLK_EN 0x1u
#define G4MH_CLK_STAB 0x2u

/*
 * How long until each is stable: the main oscillator's typical time and the
 * PLL's longest (tables 66.45 and 66.47).
 */
#define G4MH_CLK_MOSC_US 5000u
#define G4MH_CLK_PLL_US 222u

/* What the platform's time is measured in. */
#define G4MH_CLK_PLATFORM_HZ 1000000u

/* The clocks that a device here counts. */
typedef enum g4mh_clk {
    G4MH_CLK_CPU,    /* CLK_CPU, from the SSCG: the TPTM            */
    G4MH_CLK_HSB,    /* CLKC_HSB, from the PLL: the OSTM, the LTSC  */
    G4MH_CLK_WDTB,   /* CLK_WDTB, from the HS IntOSC                */
    G4MH_CLK_ECMCNT, /* CLK_ECMCNT, the emergency clock             */
    G4MH_CLK_COUNT
} g4mh_clk_t;

#define G4MH_CLK_SELECTORS 16u

/* The main oscillator, and the PLL with its SSCG. */
typedef struct g4mh_clk_osc {
    bool en;     /* the last trigger that took effect was "enable" */
    bool stable; /* and it runs                                     */
    uint64_t at; /* when it will be, while it is only enabled       */
} g4mh_clk_osc_t;

typedef struct g4mh_clock {
    uint64_t now; /* the platform's time */

    /* Counts of each clock since the reset, and the part of one more. */
    struct {
        uint64_t counts;
        uint32_t part; /* in millionths */
        uint32_t hz;
        uint32_t whole; /* hz, counts a microsecond and millionths of one */
        uint32_t odd;
    } out[G4MH_CLK_COUNT];

    g4mh_clk_osc_t mosc;
    g4mh_clk_osc_t pll;
    uint32_t sscg_hz; /* CKDIVMD's: 800, 640 or 480 MHz */

    bool kce;
    uint8_t ctl[G4MH_CLK_SELECTORS]; /* what was asked for */
    uint8_t act[G4MH_CLK_SELECTORS]; /* what is in use     */
    uint8_t div[2];                  /* CKD_PLLC, CKD_SSCGC: asked for   */
    uint8_t div_act[2];              /* and in sixteenths, 16 for whole  */
    uint16_t ext_div[2];
    uint32_t stored[5]; /* PLLSTPM, SSCGC, SSCG1C, MOSCSTPM, HSOSCSTPM */
} g4mh_clock_t;

typedef struct g4mh_clock_options {
    uint32_t sscg_hz; /* OPBT11.CKDIVMD                              */
    bool start_pll;   /* OPBT11.STARTUPPLL is 0: both are started    */
    /*
     * As a boot loader leaves the part: both stable and both system
     * clocks moved over to them, at full speed. Nothing else is touched.
     */
    bool geared_up;
} g4mh_clock_options_t;

/*
 * A reset: the registers' values, and every count from nought. The platform's
 * time goes on. A structure that has never been reset must be all zeros.
 */
void g4mh_clock_reset(g4mh_clock_t *c, const g4mh_clock_options_t *opts);

/* The platform's time: absolute, in its microseconds, or a delta. */
void g4mh_clock_set_time(g4mh_clock_t *c, uint64_t now);

/* Periods of a clock since the reset, and its frequency. */
static inline uint64_t g4mh_clock_counts(const g4mh_clock_t *c, g4mh_clk_t clk)
{
    return c->out[clk].counts;
}

static inline uint32_t g4mh_clock_hz(const g4mh_clock_t *c, g4mh_clk_t clk)
{
    return c->out[clk].hz;
}

/* A context is the g4mh_clock_t: at the ISO area's base and the AWO's. */
extern const emu_dev_ops_t g4mh_clock_iso_ops;
extern const emu_dev_ops_t g4mh_clock_awo_ops;

#endif /* G4MH_CLOCK_H */
