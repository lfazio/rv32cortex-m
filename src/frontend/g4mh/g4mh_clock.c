/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_clock.c - the clock controller: see g4mh_clock.h.
 *
 * Three things make a frequency: which oscillators run, what each selector
 * has taken, and the two dividers. All of them change either at a register
 * write or at a moment known beforehand -- an oscillator becoming stable --
 * so time is taken in the stretches between, and settle() puts everything
 * where it goes after each.
 */

#include "g4mh/g4mh_clock.h"

#include <string.h>

#define MHZ 1000000u
#define HSIOSC_HZ (200u * MHZ)
#define EMG_HZ (HSIOSC_HZ / 20u)
#define PLL_HZ (800u * MHZ)

/*
 * The selectors: a field of a control register and the same field of a
 * status register. `valid` has a bit for each ID that is not "setting
 * prohibited", `mosc` and `pll` for those that need the main oscillator or
 * the PLL. A field that nothing may write is one without a valid ID.
 */
typedef struct {
    uint16_t control;
    uint16_t status;
    uint8_t shift;
    uint8_t mask;
    uint8_t reset;
    uint8_t valid;
    uint8_t mosc;
    uint8_t pll;
} selector_t;

enum { SEL_CLEAN, SEL_SSCG, SEL_WDT = G4MH_CLK_SELECTORS - 1u };

static const selector_t k_sel[G4MH_CLK_SELECTORS] = {
    [SEL_CLEAN] = {G4MH_CLK_CKS_CLEANC, G4MH_CLK_CKS_CLEANS, 0u, 1u, 1u,
                   0x03u, 0u, 0x01u},
    [SEL_SSCG] = {G4MH_CLK_CKS_SSCGC, G4MH_CLK_CKS_SSCGS, 0u, 1u, 1u,
                  0x03u, 0u, 0x01u},
    {G4MH_CLK_CKS_SSCG1C, G4MH_CLK_CKS_SSCG1S, 0u, 1u, 1u, 0u, 0u, 0u},
    {G4MH_CLK_CKS_RLINC, G4MH_CLK_CKS_RLINS, 0u, 7u, 0u, 0x1Fu, 0x1Cu, 0u},
    {G4MH_CLK_CKS_RLINC, G4MH_CLK_CKS_RLINS, 16u, 7u, 0u, 0x1Fu, 0x1Cu, 0u},
    {G4MH_CLK_CKS_RCANC, G4MH_CLK_CKS_RCANS, 0u, 3u, 0u, 0x0Fu, 0x0Eu, 0u},
    {G4MH_CLK_CKS_RCANC, G4MH_CLK_CKS_RCANS, 16u, 3u, 0u, 0x0Fu, 0u, 0u},
    {G4MH_CLK_CKS_MSPIC, G4MH_CLK_CKS_MSPIS, 0u, 3u, 0u, 0x07u, 0x02u, 0u},
    {G4MH_CLK_CKS_SWDTC, G4MH_CLK_CKS_SWDTS, 0u, 3u, 0u, 0x0Fu, 0u, 0u},
    {G4MH_CLK_CKS_AWDTC, G4MH_CLK_CKS_AWDTS, 0u, 1u, 1u, 0x03u, 0u, 0u},
    {G4MH_CLK_CKS_ATAUJC, G4MH_CLK_CKS_ATAUJS, 0u, 7u, 0u, 0x1Fu, 0x08u, 0u},
    {G4MH_CLK_CKS_ARTCAC, G4MH_CLK_CKS_ARTCAS, 0u, 3u, 0u, 0x07u, 0x04u, 0u},
    {G4MH_CLK_CKS_AADCC, G4MH_CLK_CKS_AADCS, 0u, 3u, 0u, 0x0Fu, 0x04u, 0u},
    {G4MH_CLK_CKS_EXTCLK0C, G4MH_CLK_CKS_EXTCLK0S, 0u, 15u, 4u, 0x37u, 0x01u,
     0u},
    {G4MH_CLK_CKS_EXTCLK1C, G4MH_CLK_CKS_EXTCLK1S, 0u, 15u, 4u, 0x37u, 0x01u,
     0u},
    [SEL_WDT] = {G4MH_CLK_CKS_WDTC, G4MH_CLK_CKS_WDTS, 0u, 3u, 1u, 0x07u, 0u,
                 0u},
};

/* Registers that only keep what is written: standby and modulation. */
static const struct {
    uint16_t off;
    uint16_t mask;
    uint16_t reset;
} k_stored[] = {
    {G4MH_CLK_PLLSTPM, 0x001u, 0u},     {G4MH_CLK_SSCGC, 0x2FFu, 0x0F0u},
    {G4MH_CLK_SSCG1C, 0x2FFu, 0x0F0u},  {G4MH_CLK_MOSCSTPM, 0x001u, 0u},
    {G4MH_CLK_HSOSCSTPM, 0x001u, 0u},
};
#define STORED (sizeof(k_stored) / sizeof(k_stored[0]))

/* ------------------------------------------------------------------ */
/* What runs, and how fast                                             */
/* ------------------------------------------------------------------ */

static bool source_runs(const g4mh_clock_t *c, const selector_t *s, uint8_t id)
{
    return (((s->mosc >> id) & 1u) == 0u || c->mosc.stable) &&
           (((s->pll >> id) & 1u) == 0u || c->pll.stable);
}

static void rates(g4mh_clock_t *c)
{
    static const uint8_t k_wdt_div[4] = {1u, 32u, 40u, 40u};
    const uint32_t clean = (c->act[SEL_CLEAN] != 0u)
                               ? HSIOSC_HZ
                               : PLL_HZ / 16u * c->div_act[0];
    const uint32_t sscg = (c->act[SEL_SSCG] != 0u)
                              ? HSIOSC_HZ
                              : c->sscg_hz / 16u * c->div_act[1];

    c->out[G4MH_CLK_CPU].hz = sscg / 2u;   /* table 15.8 */
    c->out[G4MH_CLK_HSB].hz = clean / 10u; /* table 15.9 */
    c->out[G4MH_CLK_WDTB].hz = EMG_HZ / k_wdt_div[c->act[SEL_WDT]];
    c->out[G4MH_CLK_ECMCNT].hz = EMG_HZ;
    for (unsigned i = 0u; i < G4MH_CLK_COUNT; i++) {
        c->out[i].whole = c->out[i].hz / G4MH_CLK_PLATFORM_HZ;
        c->out[i].odd = c->out[i].hz % G4MH_CLK_PLATFORM_HZ;
    }
}

/*
 * After a write, or once an oscillator is stable. A selector moves to what
 * it was told to take as soon as that runs. An oscillator that was stopped
 * goes on for as long as something runs from it: the PLL for a system
 * clock, the main oscillator for the PLL -- "kept high even if setting
 * MOSCDISTRG to 1 when PLL is operating". In that order, for one write can
 * be what lets go of both.
 */
static void settle(g4mh_clock_t *c)
{
    for (unsigned i = 0u; i < G4MH_CLK_SELECTORS; i++) {
        const selector_t *const s = &k_sel[i];

        if (((s->valid >> c->ctl[i]) & 1u) != 0u &&
            source_runs(c, s, c->ctl[i])) {
            c->act[i] = c->ctl[i];
        }
    }
    if (!c->pll.en && c->act[SEL_CLEAN] != 0u && c->act[SEL_SSCG] != 0u) {
        c->pll.stable = false;
    }
    if (!c->mosc.en && !c->pll.en && !c->pll.stable) {
        c->mosc.stable = false;
    }
    rates(c);
}

/* ------------------------------------------------------------------ */
/* Time                                                                */
/* ------------------------------------------------------------------ */

/*
 * Every clock goes on by `us` at the rate it has. Once a slice of the run,
 * so a rate of so many counts a microsecond -- all but the watchdog's slow
 * ones -- is a product, and the rest a division of 32 bits: ten of 64 here
 * were 200 cycles a slice on an M7, 0.4% of CoreMark under the JIT.
 */
#define SHORT 4000u /* times a million, and one more, is under 2^32 */

static void count(g4mh_clock_t *c, uint64_t us)
{
    for (unsigned i = 0u; i < G4MH_CLK_COUNT; i++) {
        const uint32_t odd = c->out[i].odd;

        c->out[i].counts += us * c->out[i].whole;
        if (odd == 0u) {
            continue; /* and what part there is stays */
        }
        if (us <= SHORT) {
            const uint32_t more = (uint32_t)us * odd + c->out[i].part;

            c->out[i].counts += more / G4MH_CLK_PLATFORM_HZ;
            c->out[i].part = more % G4MH_CLK_PLATFORM_HZ;
        } else {
            const uint64_t more =
                us % G4MH_CLK_PLATFORM_HZ * odd + c->out[i].part;

            c->out[i].counts +=
                us / G4MH_CLK_PLATFORM_HZ * odd + more / G4MH_CLK_PLATFORM_HZ;
            c->out[i].part = (uint32_t)(more % G4MH_CLK_PLATFORM_HZ);
        }
    }
    c->now += us;
}

static bool starting(const g4mh_clk_osc_t *o)
{
    return o->en && !o->stable;
}

/* The PLL locks onto a clock: its time starts when there is one. */
static void pll_start(g4mh_clock_t *c)
{
    c->pll.at = c->mosc.stable ? c->now + G4MH_CLK_PLL_US : UINT64_MAX;
}

void g4mh_clock_set_time(g4mh_clock_t *c, uint64_t now)
{
    for (;;) {
        g4mh_clk_osc_t *next = NULL;

        if (starting(&c->mosc)) {
            next = &c->mosc;
        } else if (starting(&c->pll)) {
            next = &c->pll;
        }
        if (next == NULL || next->at > now) {
            break;
        }
        count(c, next->at - c->now);
        next->stable = true;
        if (next == &c->mosc) {
            pll_start(c);
        }
        settle(c);
    }
    if (now > c->now) {
        count(c, now - c->now);
    }
}

void g4mh_clock_reset(g4mh_clock_t *c, const g4mh_clock_options_t *opts)
{
    const uint64_t now = c->now;
    const bool run = opts->geared_up || opts->start_pll;

    memset(c, 0, sizeof(*c));
    c->now = now;
    c->sscg_hz = opts->sscg_hz;
    c->div_act[0] = 16u;
    c->div_act[1] = 16u;
    for (unsigned i = 0u; i < STORED; i++) {
        c->stored[i] = k_stored[i].reset;
    }
    for (unsigned i = 0u; i < G4MH_CLK_SELECTORS; i++) {
        c->ctl[i] = k_sel[i].reset;
        c->act[i] = k_sel[i].reset;
    }
    c->mosc.en = run;
    c->pll.en = run;
    if (opts->geared_up) {
        c->mosc.stable = true;
        c->pll.stable = true;
        c->ctl[SEL_CLEAN] = 0u;
        c->ctl[SEL_SSCG] = 0u;
    } else {
        c->mosc.at = now + G4MH_CLK_MOSC_US; /* and the PLL's after it */
    }
    settle(c);
}

/* ------------------------------------------------------------------ */
/* The registers                                                       */
/* ------------------------------------------------------------------ */

static uint32_t osc_status(const g4mh_clk_osc_t *o)
{
    return (o->en ? G4MH_CLK_EN : 0u) | (o->stable ? G4MH_CLK_STAB : 0u);
}

/*
 * PLLE and MOSCE. "Setting the enable trigger is only effective if the PLL
 * is unstable", the disable one if it is stable, and both at once is
 * prohibited. True where it has just been started.
 */
static bool trigger(g4mh_clk_osc_t *o, uint32_t val)
{
    val &= G4MH_CLK_ENTRG | G4MH_CLK_DISTRG;
    if (val == G4MH_CLK_ENTRG && !o->stable && !o->en) {
        o->en = true;
        return true;
    }
    if (val == G4MH_CLK_DISTRG && o->stable) {
        o->en = false;
    }
    return false;
}

/* A divider's ID is its sixteenths, 0 for whole and 1 for nothing. */
static void set_divider(g4mh_clock_t *c, unsigned which, uint32_t val)
{
    c->div[which] = (uint8_t)(val & 15u);
    if (c->div[which] != 1u) {
        c->div_act[which] = (c->div[which] == 0u) ? 16u : c->div[which];
    }
}

/* Synchronised: what comes out is what was asked for, which 1 never is. */
static uint32_t divider_status(const g4mh_clock_t *c, unsigned which)
{
    return (c->div[which] != 1u) ? 2u : 0u;
}

static uint32_t clock_read(const g4mh_clock_t *c, uint32_t off)
{
    uint32_t v = 0u;

    for (unsigned i = 0u; i < G4MH_CLK_SELECTORS; i++) {
        if (off == k_sel[i].control) {
            v |= (uint32_t)c->ctl[i] << k_sel[i].shift;
        } else if (off == k_sel[i].status) {
            v |= (uint32_t)c->act[i] << k_sel[i].shift;
        }
    }
    for (unsigned i = 0u; i < STORED; i++) {
        if (off == k_stored[i].off) {
            v = c->stored[i];
        }
    }
    switch (off) {
    case G4MH_CLK_PLLS:
        return osc_status(&c->pll);
    case G4MH_CLK_MOSCS:
        return osc_status(&c->mosc);
    case G4MH_CLK_HSOSCS:
        return G4MH_CLK_STAB;
    case G4MH_CLK_CKD_PLLC:
        return c->div[0];
    case G4MH_CLK_CKD_SSCGC:
        return c->div[1];
    case G4MH_CLK_CKD_PLLS:
        return divider_status(c, 0u);
    case G4MH_CLK_CKD_SSCGS:
        return divider_status(c, 1u);
    case G4MH_CLK_CKD_SSCG1S:
        return 2u;
    case G4MH_CLK_CKD_EXTCLK0C:
        return c->ext_div[0];
    case G4MH_CLK_CKD_EXTCLK1C:
        return c->ext_div[1];
    case G4MH_CLK_CKD_EXTCLK0S: /* synchronised, and whether it runs */
        return 1u | ((c->ext_div[0] != 0u) ? 2u : 0u);
    case G4MH_CLK_CKD_EXTCLK1S:
        return 1u | ((c->ext_div[1] != 0u) ? 2u : 0u);
    case G4MH_CLK_KCPROT1:
        return c->kce ? 1u : 0u;
    default:
        return v;
    }
}

static void clock_write(g4mh_clock_t *c, uint32_t off, uint32_t val)
{
    if (off == G4MH_CLK_KCPROT1) {
        if ((val & ~1u) == G4MH_CLK_KEY) {
            c->kce = (val & 1u) != 0u;
        }
        return;
    }
    if (!c->kce) {
        return; /* every other register that can be written is protected */
    }
    for (unsigned i = 0u; i < G4MH_CLK_SELECTORS; i++) {
        if (off == k_sel[i].control && k_sel[i].valid != 0u) {
            c->ctl[i] = (uint8_t)((val >> k_sel[i].shift) & k_sel[i].mask);
        }
    }
    for (unsigned i = 0u; i < STORED; i++) {
        if (off == k_stored[i].off) {
            c->stored[i] = val & k_stored[i].mask;
        }
    }
    switch (off) {
    case G4MH_CLK_PLLE:
        if (trigger(&c->pll, val)) {
            pll_start(c);
        }
        break;
    case G4MH_CLK_MOSCE:
        if (trigger(&c->mosc, val)) {
            c->mosc.at = c->now + G4MH_CLK_MOSC_US;
        }
        break;
    case G4MH_CLK_CKD_PLLC:
        set_divider(c, 0u, val);
        break;
    case G4MH_CLK_CKD_SSCGC:
        set_divider(c, 1u, val);
        break;
    case G4MH_CLK_CKD_EXTCLK0C:
        c->ext_div[0] = (uint16_t)(val & 0x3FFu);
        break;
    case G4MH_CLK_CKD_EXTCLK1C:
        c->ext_div[1] = (uint16_t)(val & 0x3FFu);
        break;
    default:
        break; /* the status registers, and what is not there */
    }
    settle(c);
}

/* "This register can be read or written in 32-bit units." */
static emu_fault_t read_at(void *ctx, uint32_t off, uint32_t size,
                           uint32_t *out)
{
    if (size != 4u) {
        return EMU_FAULT_LOAD;
    }
    *out = clock_read((const g4mh_clock_t *)ctx, off);
    return EMU_FAULT_NONE;
}

static emu_fault_t write_at(void *ctx, uint32_t off, uint32_t size,
                            uint32_t val)
{
    if (size != 4u) {
        return EMU_FAULT_STORE;
    }
    clock_write((g4mh_clock_t *)ctx, off, val);
    return EMU_FAULT_NONE;
}

static emu_fault_t awo_read(void *ctx, uint32_t off, uint32_t size,
                            uint32_t *out)
{
    return read_at(ctx, off + G4MH_CLK_MOSCE, size, out);
}

static emu_fault_t awo_write(void *ctx, uint32_t off, uint32_t size,
                             uint32_t val)
{
    return write_at(ctx, off + G4MH_CLK_MOSCE, size, val);
}

const emu_dev_ops_t g4mh_clock_iso_ops = {
    .read = read_at,
    .write = write_at,
    .tick = NULL,
};

const emu_dev_ops_t g4mh_clock_awo_ops = {
    .read = awo_read,
    .write = awo_write,
    .tick = NULL,
};
