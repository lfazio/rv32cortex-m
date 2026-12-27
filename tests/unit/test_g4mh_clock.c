/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_g4mh_clock.c - the clock controller and the option bytes, RH850/U2B
 * sections 15 and 63.12: by their registers, against a second model that
 * goes a microsecond at a time, and in the machine they start.
 */

#include "tests.h"

#include <string.h>

#include "emu/emu_cpu.h"
#include "emu/emu_elf.h"
#include "emu/emu_memmap.h"
#include "g4mh/g4mh_boot.h"
#include "g4mh/g4mh_clock.h"
#include "g4mh/g4mh_cpu.h"
#include "g4mh/g4mh_ecm.h"
#include "g4mh/g4mh_intc.h"
#include "g4mh/g4mh_intercpu.h"
#include "g4mh/g4mh_ltsc.h"
#include "g4mh/g4mh_memmap.h"
#include "g4mh/g4mh_option.h"
#include "g4mh/g4mh_ostm.h"
#include "g4mh/g4mh_port.h"
#include "g4mh/g4mh_wdtb.h"

/* ------------------------------------------------------------------ */
/* The device alone                                                    */
/* ------------------------------------------------------------------ */

static g4mh_clock_t g_c;

/* Offsets are from the ISO area's base; the AWO area's go through its own. */
static uint32_t rd(uint32_t off)
{
    uint32_t v = 0xDEADBEEFu;
    const bool awo = off >= 0x8000u;

    CHECK_EQ((awo ? &g4mh_clock_awo_ops : &g4mh_clock_iso_ops)
                 ->read(&g_c, awo ? off - 0x8000u : off, 4u, &v),
             EMU_FAULT_NONE);
    return v;
}

static void wr(uint32_t off, uint32_t v)
{
    const bool awo = off >= 0x8000u;

    CHECK_EQ((awo ? &g4mh_clock_awo_ops : &g4mh_clock_iso_ops)
                 ->write(&g_c, awo ? off - 0x8000u : off, 4u, v),
             EMU_FAULT_NONE);
}

static void unlock(void)
{
    wr(0x700u, 0xA5A5A501u);
}

static void reset_as(bool start_pll, bool geared_up, uint32_t mhz)
{
    const g4mh_clock_options_t o = {
        .sscg_hz = mhz * 1000000u, .start_pll = start_pll, .geared_up = geared_up};

    g4mh_clock_reset(&g_c, &o);
}

/*
 * Tables 15.13 and 15.14: every register, its value after a reset that
 * starts nothing, and the bits of it that keep what is written -- none for
 * a status register, a trigger or a register of what the U2B6 lacks.
 */
static const struct {
    uint32_t off;
    uint32_t reset;
    uint32_t kept;
} k_regs[] = {
    {0x0000u, 0x000u, 0x000u}, /* PLLE       */
    {0x0004u, 0x000u, 0x000u}, /* PLLS       */
    {0x000Cu, 0x000u, 0x001u}, /* PLLSTPM    */
    {0x002Cu, 0x0F0u, 0x2FFu}, /* SSCGC      */
    {0x004Cu, 0x0F0u, 0x2FFu}, /* SSCG1C     */
    {0x0100u, 0x001u, 0x001u}, /* CKS_CLEANC */
    {0x0108u, 0x001u, 0x000u},
    {0x0110u, 0x001u, 0x001u}, /* CKS_SSCGC  */
    {0x0114u, 0x001u, 0x000u},
    {0x0118u, 0x001u, 0x000u}, /* CKS_SSCG1C */
    {0x011Cu, 0x001u, 0x000u},
    {0x0120u, 0x000u, 0x00Fu}, /* CKD_PLLC   */
    {0x0128u, 0x002u, 0x000u},
    {0x0130u, 0x000u, 0x00Fu}, /* CKD_SSCGC  */
    {0x0134u, 0x002u, 0x000u},
    {0x0138u, 0x000u, 0x000u}, /* CKD_SSCG1C */
    {0x013Cu, 0x002u, 0x000u},
    {0x0140u, 0x000u, 0x70007u}, /* CKS_RLINC */
    {0x0148u, 0x000u, 0x000u},
    {0x0150u, 0x000u, 0x30003u}, /* CKS_RCANC */
    {0x0158u, 0x000u, 0x000u},
    {0x0170u, 0x000u, 0x003u}, /* CKS_MSPIC  */
    {0x0178u, 0x000u, 0x000u},
    {0x0190u, 0x000u, 0x003u}, /* CKS_SWDTC  */
    {0x0198u, 0x000u, 0x000u},
    {0x8000u, 0x000u, 0x000u}, /* MOSCE      */
    {0x8004u, 0x000u, 0x000u}, /* MOSCS      */
    {0x800Cu, 0x000u, 0x001u}, /* MOSCSTPM   */
    {0x8100u, 0x002u, 0x000u}, /* HSOSCS     */
    {0x8104u, 0x000u, 0x001u}, /* HSOSCSTPM  */
    {0x8200u, 0x001u, 0x001u}, /* CKS_AWDTC  */
    {0x8208u, 0x001u, 0x000u},
    {0x8210u, 0x000u, 0x007u}, /* CKS_ATAUJC */
    {0x8218u, 0x000u, 0x000u},
    {0x8220u, 0x000u, 0x003u}, /* CKS_ARTCAC */
    {0x8228u, 0x000u, 0x000u},
    {0x8230u, 0x000u, 0x003u}, /* CKS_AADCC  */
    {0x8238u, 0x000u, 0x000u},
    {0x8250u, 0x004u, 0x00Fu}, /* CKS_EXTCLK0C */
    {0x8258u, 0x004u, 0x000u},
    {0x8260u, 0x000u, 0x3FFu}, /* CKD_EXTCLK0C */
    {0x8268u, 0x001u, 0x000u},
    {0x8270u, 0x004u, 0x00Fu}, /* CKS_EXTCLK1C */
    {0x8278u, 0x004u, 0x000u},
    {0x8280u, 0x000u, 0x3FFu}, /* CKD_EXTCLK1C */
    {0x8288u, 0x001u, 0x000u},
    {0x8300u, 0x001u, 0x003u}, /* CKS_WDTC   */
    {0x8308u, 0x001u, 0x000u},
};
#define REGS (sizeof(k_regs) / sizeof(k_regs[0]))

static void test_registers(void)
{
    uint32_t v = 0u;

    for (unsigned i = 0u; i < REGS; i++) {
        /* Locked, by a reset, by a key that is not one and by the other. */
        reset_as(false, false, 800u);
        CHECK_EQ(rd(k_regs[i].off), k_regs[i].reset);
        for (unsigned k = 0u; k < 4u; k++) {
            static const uint32_t k_key[4] = {0u, 1u, 0xA5A5A401u, 0xA5A5A503u};

            wr(0x700u, k_key[k]);
            CHECK_EQ(rd(0x700u), 0u);
            wr(k_regs[i].off, ~k_regs[i].reset);
            CHECK_EQ(rd(k_regs[i].off), k_regs[i].reset);
        }
        CHECK_EQ(rd(0x0004u) | rd(0x8004u), 0u); /* nothing was started */

        unlock();
        CHECK_EQ(rd(0x700u), 1u);
        wr(0x700u, 0xA5A5A5FFu); /* no key either: it stays open */
        CHECK_EQ(rd(0x700u), 1u);
        for (unsigned bit = 0u; bit < 33u; bit++) {
            const uint32_t val = (bit < 32u) ? 1u << bit : 0u;

            wr(k_regs[i].off, val);
            if (k_regs[i].kept != 0u) {
                CHECK_EQ(rd(k_regs[i].off), val & k_regs[i].kept);
            } else if (k_regs[i].off != 0x0000u && k_regs[i].off != 0x8000u) {
                CHECK_EQ(rd(k_regs[i].off), k_regs[i].reset);
            }
        }
        wr(k_regs[i].off, k_regs[i].reset);
        wr(0x700u, 0xA5A5A500u);
        CHECK_EQ(rd(0x700u), 0u);
        wr(k_regs[i].off, ~k_regs[i].reset);
        CHECK_EQ(rd(k_regs[i].off), k_regs[i].reset);
    }
    /* An external clock is on for as long as its divider is not 0. */
    reset_as(false, false, 800u);
    unlock();
    for (uint32_t d = 1u; d < 0x400u; d <<= 1) {
        wr(0x8260u, d);
        CHECK_EQ(rd(0x8268u), 3u);
        CHECK_EQ(rd(0x8288u), 1u);
        wr(0x8260u, 0u);
        wr(0x8280u, d);
        CHECK_EQ(rd(0x8268u), 1u);
        CHECK_EQ(rd(0x8288u), 3u);
        wr(0x8280u, 0u);
        CHECK_EQ(rd(0x8288u), 1u);
    }
    /* What is not in the tables reads nought and takes nothing. */
    reset_as(false, false, 800u);
    unlock();
    for (uint32_t off = 0u; off < 0x8400u; off += 4u) {
        bool known = off == 0x700u || (off >= 0x800u && off < 0x8000u);

        for (unsigned i = 0u; i < REGS && !known; i++) {
            known = off == k_regs[i].off;
        }
        if (!known) {
            wr(off, 0xFFFFFFFFu);
            CHECK_EQ(rd(off), 0u);
        }
    }
    for (unsigned i = 0u; i < REGS; i++) {
        CHECK_EQ(rd(k_regs[i].off), k_regs[i].reset);
    }
    /* Words alone. */
    for (uint32_t size = 1u; size < 3u; size++) {
        CHECK(g4mh_clock_iso_ops.read(&g_c, 0x100u, size, &v) == EMU_FAULT_LOAD);
        CHECK(g4mh_clock_awo_ops.read(&g_c, 0x300u, size, &v) == EMU_FAULT_LOAD);
        CHECK(g4mh_clock_iso_ops.write(&g_c, 0x120u, size, 2u) == EMU_FAULT_STORE);
        CHECK(g4mh_clock_awo_ops.write(&g_c, 0x300u, size, 0u) == EMU_FAULT_STORE);
    }
    CHECK_EQ(rd(0x120u), 0u);
    CHECK_EQ(rd(0x8300u), 1u);
}

/*
 * Each selector's IDs, from its register's page: always there, the main
 * oscillator's, the PLL's, or "setting prohibited".
 */
enum { NO, ON, MOSC, PLL };
static const struct {
    uint32_t control;
    uint32_t status;
    unsigned shift;
    unsigned bits;
    uint32_t reset;
    uint8_t id[16];
} k_sel[] = {
    {0x0100u, 0x0108u, 0u, 1u, 1u, {PLL, ON}},
    {0x0110u, 0x0114u, 0u, 1u, 1u, {PLL, ON}},
    {0x0140u, 0x0148u, 0u, 3u, 0u, {ON, ON, MOSC, MOSC, MOSC, NO, NO, NO}},
    {0x0140u, 0x0148u, 16u, 3u, 0u, {ON, ON, MOSC, MOSC, MOSC, NO, NO, NO}},
    {0x0150u, 0x0158u, 0u, 2u, 0u, {ON, MOSC, MOSC, MOSC}},
    {0x0150u, 0x0158u, 16u, 2u, 0u, {ON, ON, ON, ON}},
    {0x0170u, 0x0178u, 0u, 2u, 0u, {ON, MOSC, ON, NO}},
    {0x0190u, 0x0198u, 0u, 2u, 0u, {ON, ON, ON, ON}},
    {0x8200u, 0x8208u, 0u, 1u, 1u, {ON, ON}},
    {0x8210u, 0x8218u, 0u, 3u, 0u, {ON, ON, ON, MOSC, ON, NO, NO, NO}},
    {0x8220u, 0x8228u, 0u, 2u, 0u, {ON, ON, MOSC, NO}},
    {0x8230u, 0x8238u, 0u, 2u, 0u, {ON, ON, MOSC, ON}},
    {0x8250u, 0x8258u, 0u, 4u, 4u, {MOSC, ON, ON, NO, ON, ON, NO, NO, NO, NO, NO, NO, NO, NO, NO, NO}},
    {0x8270u, 0x8278u, 0u, 4u, 4u, {MOSC, ON, ON, NO, ON, ON, NO, NO, NO, NO, NO, NO, NO, NO, NO, NO}},
    {0x8300u, 0x8308u, 0u, 2u, 1u, {ON, ON, ON, NO}},
};
#define SELS (sizeof(k_sel) / sizeof(k_sel[0]))

static void test_selectors(void)
{
    for (unsigned s = 0u; s < SELS; s++) {
        const unsigned at = k_sel[s].shift;

        for (uint32_t id = 0u; id < 1u << k_sel[s].bits; id++) {
            const uint32_t was = k_sel[s].reset << at;
            const uint32_t set = id << at;
            const uint8_t is = k_sel[s].id[id];

            /* Everything runs, then nothing but what always does. */
            reset_as(true, false, 800u);
            g4mh_clock_set_time(&g_c, g_c.now + 6000u);
            unlock();
            wr(k_sel[s].control, set);
            CHECK_EQ(rd(k_sel[s].control), set);
            CHECK_EQ(rd(k_sel[s].status), is == NO ? was : set);

            /* Back from each of the others, once they have stopped, to what
             * needs none of them. */
            for (uint32_t o = 0u; is == ON && o < 1u << k_sel[s].bits; o++) {
                if (k_sel[s].id[o] != NO) {
                    reset_as(true, false, 800u);
                    g4mh_clock_set_time(&g_c, g_c.now + 6000u);
                    unlock();
                    wr(k_sel[s].control, o << at);
                    CHECK_EQ(rd(k_sel[s].status), o << at);
                    wr(0x0000u, 2u);
                    wr(0x8000u, 2u);
                    wr(k_sel[s].control, set);
                    CHECK_EQ(rd(k_sel[s].status), set);
                    CHECK_EQ(rd(0x8004u), 0u);
                }
            }

            reset_as(false, false, 800u);
            unlock();
            wr(k_sel[s].control, set);
            CHECK_EQ(rd(k_sel[s].status), is == ON ? set : was);

            /* It moves by itself, to the microsecond, once that does. */
            wr(0x8000u, 1u);
            g4mh_clock_set_time(&g_c, g_c.now + 4999u);
            CHECK_EQ(rd(k_sel[s].status), is == ON ? set : was);
            g4mh_clock_set_time(&g_c, g_c.now + 1u);
            CHECK_EQ(rd(k_sel[s].status), is == ON || is == MOSC ? set : was);
            wr(0x0000u, 1u);
            g4mh_clock_set_time(&g_c, g_c.now + 221u);
            CHECK_EQ(rd(k_sel[s].status), is == ON || is == MOSC ? set : was);
            g4mh_clock_set_time(&g_c, g_c.now + 1u);
            CHECK_EQ(rd(k_sel[s].status), is == NO ? was : set);
        }
    }
}

/* PLLE, MOSCE and what they do to PLLS and MOSCS. */
static void test_oscillators(void)
{
    /* Started by the reset: the PLL's 222 us are after the other's 5 ms. */
    reset_as(true, false, 800u);
    CHECK_EQ(rd(0x8004u), 1u);
    CHECK_EQ(rd(0x0004u), 1u);
    g4mh_clock_set_time(&g_c, g_c.now + 4999u);
    CHECK_EQ(rd(0x8004u), 1u);
    g4mh_clock_set_time(&g_c, g_c.now + 1u);
    CHECK_EQ(rd(0x8004u), 3u);
    g4mh_clock_set_time(&g_c, g_c.now + 221u);
    CHECK_EQ(rd(0x0004u), 1u);
    /* A trigger while it is on its way, or once it runs, is nothing. */
    unlock();
    wr(0x0000u, 1u);
    wr(0x0000u, 2u);
    g4mh_clock_set_time(&g_c, g_c.now + 1u);
    CHECK_EQ(rd(0x0004u), 3u);
    wr(0x0000u, 1u);
    CHECK_EQ(rd(0x0004u), 3u);
    /* Both at once is prohibited, and is nothing here. */
    wr(0x0000u, 3u);
    wr(0x8000u, 3u);
    CHECK_EQ(rd(0x0004u), 3u);
    CHECK_EQ(rd(0x8004u), 3u);

    /* The main oscillator goes on for as long as the PLL does. */
    wr(0x8000u, 2u);
    CHECK_EQ(rd(0x8004u), 2u);
    CHECK_EQ(rd(0x0004u), 3u);
    /* And the PLL for as long as a system clock has it. */
    wr(0x0100u, 0u);
    wr(0x0110u, 0u);
    wr(0x0000u, 2u);
    CHECK_EQ(rd(0x0004u), 2u);
    wr(0x0100u, 1u);
    CHECK_EQ(rd(0x0004u), 2u);
    CHECK_EQ(rd(0x8004u), 2u);
    wr(0x0110u, 1u); /* the last to let go: both stop */
    CHECK_EQ(rd(0x0004u), 0u);
    CHECK_EQ(rd(0x8004u), 0u);

    /* The other way about, and nothing asks the PLL to stop. */
    reset_as(false, true, 800u);
    unlock();
    CHECK_EQ(rd(0x0004u), 3u);
    CHECK_EQ(rd(0x8004u), 3u);
    wr(0x0110u, 1u);
    wr(0x0000u, 2u);
    CHECK_EQ(rd(0x0004u), 2u);
    wr(0x0100u, 1u);
    CHECK_EQ(rd(0x0004u), 0u);
    CHECK_EQ(rd(0x8004u), 3u); /* which nothing stopped */
    wr(0x8000u, 2u);
    CHECK_EQ(rd(0x8004u), 0u);

    /* The PLL alone: it waits for the oscillator that is not there. */
    wr(0x0000u, 1u);
    g4mh_clock_set_time(&g_c, g_c.now + 100000u);
    CHECK_EQ(rd(0x0004u), 1u);
    wr(0x8000u, 1u);
    g4mh_clock_set_time(&g_c, g_c.now + 5221u);
    CHECK_EQ(rd(0x0004u), 1u);
    g4mh_clock_set_time(&g_c, g_c.now + 1u);
    CHECK_EQ(rd(0x0004u), 3u);
    /* Asked to stop while in use, and to start before it has. */
    wr(0x0100u, 0u);
    wr(0x0000u, 2u);
    CHECK_EQ(rd(0x0004u), 2u);
    wr(0x0000u, 1u);
    CHECK_EQ(rd(0x0004u), 2u); /* "only effective if it is unstable" */
}

/* Tables 15.8 and 15.9 and each divider: what the frequencies are. */
static void test_frequencies(void)
{
    static const uint32_t k_mhz[3][2] = {{800u, 400u}, {640u, 320u}, {480u, 240u}};
    static const uint32_t k_wdt[4] = {10000000u, 312500u, 250000u, 250000u};

    for (unsigned m = 0u; m < 3u; m++) {
        reset_as(true, false, k_mhz[m][0]);
        CHECK_EQ(g4mh_clock_hz(&g_c, G4MH_CLK_CPU), 100000000u);
        CHECK_EQ(g4mh_clock_hz(&g_c, G4MH_CLK_HSB), 20000000u);
        CHECK_EQ(g4mh_clock_hz(&g_c, G4MH_CLK_WDTB), 312500u);
        CHECK_EQ(g4mh_clock_hz(&g_c, G4MH_CLK_ECMCNT), 10000000u);
        g4mh_clock_set_time(&g_c, g_c.now + 5222u);
        unlock();
        CHECK_EQ(g4mh_clock_hz(&g_c, G4MH_CLK_CPU), 100000000u);
        for (uint32_t d = 0u; d < 32u; d++) { /* bit 4 is not one of them */
            const uint32_t n = d % 16u;

            wr(0x0120u, 2u);
            wr(0x0130u, 4u);
            wr(0x0100u, 1u);
            wr(0x0110u, 1u);
            wr(0x0120u, d);
            CHECK_EQ(rd(0x0128u), n == 1u ? 0u : 2u);
            CHECK_EQ(rd(0x0134u), 2u);
            wr(0x0130u, d);
            CHECK_EQ(rd(0x0134u), n == 1u ? 0u : 2u);
            /* The internal oscillator's is not divided. */
            CHECK_EQ(g4mh_clock_hz(&g_c, G4MH_CLK_CPU), 100000000u);
            CHECK_EQ(g4mh_clock_hz(&g_c, G4MH_CLK_HSB), 20000000u);
            wr(0x0100u, 0u);
            CHECK_EQ(g4mh_clock_hz(&g_c, G4MH_CLK_HSB),
                     5000000u * (n == 0u ? 16u : n == 1u ? 2u : n));
            CHECK_EQ(g4mh_clock_hz(&g_c, G4MH_CLK_CPU), 100000000u);
            wr(0x0110u, 0u);
            CHECK_EQ(g4mh_clock_hz(&g_c, G4MH_CLK_CPU),
                     k_mhz[m][1] * 62500u * (n == 0u ? 16u : n == 1u ? 4u : n));
        }
        for (uint32_t id = 0u; id < 4u; id++) {
            wr(0x8300u, id);
            CHECK_EQ(g4mh_clock_hz(&g_c, G4MH_CLK_WDTB), k_wdt[id]);
        }
        reset_as(false, true, k_mhz[m][0]);
        CHECK_EQ(g4mh_clock_hz(&g_c, G4MH_CLK_CPU), k_mhz[m][1] * 1000000u);
        CHECK_EQ(g4mh_clock_hz(&g_c, G4MH_CLK_HSB), 80000000u);
        CHECK_EQ(g4mh_clock_hz(&g_c, G4MH_CLK_WDTB), 312500u);
        CHECK_EQ(rd(0x0108u) | rd(0x0114u) | rd(0x0100u) | rd(0x0110u), 0u);
    }
}

/*
 * A second model of the parts that take time: it goes a microsecond at a
 * time and looks at everything at each, where the device computes when the
 * next thing happens.
 */
typedef struct {
    bool mosc_asked, mosc_runs, pll_asked, pll_runs;
    unsigned mosc_age, pll_age;
    uint32_t sscg;
    uint32_t want[3], have[3]; /* CLEAN, SSCG, WDT */
    uint32_t div[2];
    uint64_t acc[4]; /* Hz times microseconds */
} model_t;

static void model_settle(model_t *m)
{
    for (unsigned i = 0u; i < 3u; i++) {
        const bool can = i < 2u ? m->want[i] == 1u || m->pll_runs : m->want[i] != 3u;

        m->have[i] = can ? m->want[i] : m->have[i];
    }
    if (!m->pll_asked && (m->have[0] & m->have[1]) == 1u) {
        m->pll_runs = false;
    }
    if (!m->mosc_asked && !m->pll_asked && !m->pll_runs) {
        m->mosc_runs = false;
    }
}

static void model_step(model_t *m)
{
    static const uint32_t k_wdt[3] = {10000000u, 312500u, 250000u};
    const bool fed = m->mosc_runs;

    m->acc[0] += m->have[1] ? 100000000u : m->sscg / 32u * m->div[1];
    m->acc[1] += m->have[0] ? 20000000u : 5000000u * m->div[0];
    m->acc[2] += k_wdt[m->have[2]];
    m->acc[3] += 10000000u;
    if (m->mosc_asked && !m->mosc_runs && ++m->mosc_age == 5000u) {
        m->mosc_runs = true;
    }
    if (m->pll_asked && !m->pll_runs && fed && ++m->pll_age == 222u) {
        m->pll_runs = true;
    }
    model_settle(m);
}

static uint32_t g_seed;

static uint32_t draw(uint32_t n)
{
    g_seed = g_seed * 1664525u + 1013904223u;
    return (g_seed >> 12) % n;
}

static void test_against_model(void)
{
    static const uint32_t k_mhz[3] = {800u, 640u, 480u};
    unsigned moved = 0u, stopped = 0u;

    memset(&g_c, 0, sizeof(g_c));
    for (unsigned run = 0u; run < 400u; run++) {
        model_t m = {.want = {1u, 1u, 1u}, .have = {1u, 1u, 1u}, .div = {16u, 16u}};
        const uint32_t mhz = k_mhz[run % 3u];
        const bool start = (run & 1u) != 0u;

        g_seed = run * 7919u + 1u;
        m.sscg = mhz * 1000000u;
        m.mosc_asked = start;
        m.pll_asked = start;
        reset_as(start, false, mhz);
        unlock();
        for (unsigned op = 0u; op < 60u; op++) {
            const uint32_t v = draw(16u);
            uint32_t us;

            switch (draw(9u)) {
            case 0u:
                wr(0x8000u, 1u);
                if (!m.mosc_runs && !m.mosc_asked) {
                    m.mosc_asked = true;
                    m.mosc_age = 0u;
                }
                break;
            case 1u:
                wr(0x0000u, 1u);
                if (!m.pll_runs && !m.pll_asked) {
                    m.pll_asked = true;
                    m.pll_age = 0u;
                }
                break;
            case 2u:
                if (v < 6u) {
                    wr(0x8000u, 2u);
                    m.mosc_asked = m.mosc_asked && !m.mosc_runs;
                }
                break;
            case 3u:
                if (v < 6u) {
                    wr(0x0000u, 2u);
                    m.pll_asked = m.pll_asked && !m.pll_runs;
                }
                break;
            case 4u:
                wr(0x0100u, v & 1u);
                m.want[0] = v & 1u;
                break;
            case 5u:
                wr(0x0110u, v & 1u);
                m.want[1] = v & 1u;
                break;
            case 6u:
                wr(0x8300u, v & 3u);
                m.want[2] = v & 3u;
                break;
            case 7u:
                wr(0x0120u, v);
                m.div[0] = v == 0u ? 16u : v == 1u ? m.div[0] : v;
                break;
            default:
                wr(0x0130u, v);
                m.div[1] = v == 0u ? 16u : v == 1u ? m.div[1] : v;
                break;
            }
            stopped += (m.pll_runs ? 1u : 0u);
            model_settle(&m);
            stopped -= (m.pll_runs ? 1u : 0u);

            us = draw(3u) == 0u ? draw(8000u) : draw(230u); /* SHORT's 4,000 */
            for (uint32_t i = 0u; i < us; i++) {
                model_step(&m);
            }
            g4mh_clock_set_time(&g_c, g_c.now + us);
            CHECK_EQ(rd(0x8004u), (m.mosc_asked ? 1u : 0u) | (m.mosc_runs ? 2u : 0u));
            CHECK_EQ(rd(0x0004u), (m.pll_asked ? 1u : 0u) | (m.pll_runs ? 2u : 0u));
            CHECK_EQ(rd(0x0108u), m.have[0]);
            CHECK_EQ(rd(0x0114u), m.have[1]);
            CHECK_EQ(rd(0x8308u), m.have[2]);
            moved += (m.have[0] ^ 1u) + (m.have[1] ^ 1u);
            for (unsigned k = 0u; k < 4u; k++) {
                CHECK_EQ64(g4mh_clock_counts(&g_c, (g4mh_clk_t)k), m.acc[k] / 1000000u);
            }
        }
    }
    CHECK(moved > 2000u && stopped > 40u); /* or it has not asked */
}

/* A day at once, in which nothing may wrap, and time that does not go back. */
static void test_long_time(void)
{
    const uint64_t day = 86400ull * 1000000u;

    memset(&g_c, 0, sizeof(g_c));
    reset_as(false, true, 800u);
    g4mh_clock_set_time(&g_c, day + 1u);
    CHECK_EQ64(g4mh_clock_counts(&g_c, G4MH_CLK_CPU), 400u * (day + 1u));
    CHECK_EQ64(g4mh_clock_counts(&g_c, G4MH_CLK_HSB), 80u * (day + 1u));
    CHECK_EQ64(g4mh_clock_counts(&g_c, G4MH_CLK_WDTB), 86400ull * 312500u);
    g4mh_clock_set_time(&g_c, 5u);
    CHECK_EQ64(g4mh_clock_counts(&g_c, G4MH_CLK_HSB), 80u * (day + 1u));
    g4mh_clock_set_time(&g_c, day + 4u); /* 312.5 kHz: a count each 3.2 us */
    CHECK_EQ64(g4mh_clock_counts(&g_c, G4MH_CLK_WDTB), 86400ull * 312500u + 1u);
    CHECK_EQ64(g4mh_clock_counts(&g_c, G4MH_CLK_HSB), 80u * (day + 4u));
    /* A reset counts from nought and the time goes on. */
    reset_as(true, false, 800u);
    CHECK_EQ64(g4mh_clock_counts(&g_c, G4MH_CLK_HSB), 0u);
    g4mh_clock_set_time(&g_c, day + 5u);
    CHECK_EQ64(g4mh_clock_counts(&g_c, G4MH_CLK_HSB), 20u);
    CHECK_EQ64(g4mh_clock_counts(&g_c, G4MH_CLK_WDTB), 0u);
}

/* ------------------------------------------------------------------ */
/* The option bytes                                                    */
/* ------------------------------------------------------------------ */

/*
 * Tables 63.48 to 63.51 for the U2B6 with a GTM, the software's words and
 * the reset vectors first: taken from the manual's text by a script and
 * not from g4mh_option.c, which was typed.
 */
/* clang-format off */
static const uint32_t k_shipping[96] = {
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, /* 0300H */
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, /* 0310H */
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, /* 0320H */
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, /* 0330H */
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, /* 0340H */
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, /* 0350H */
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, /* 0360H */
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, /* 0370H */
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, /* 0380H */
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, /* 0390H */
    0x3FE30010u, 0x007B0000u, 0x7FFFFFFFu, 0xF9FB7EFEu, /* 03A0H */
    0x0C0C0C0Bu, 0xFFFFFFFFu, 0xFFFF3FCFu, 0xFFFFFFFFu, /* 03B0H */
    0xE04FFFFFu, 0xFFFC077Fu, 0xF9FD288Eu, 0xEFFFFFFFu, /* 03C0H */
    0xFFFFFFFDu, 0xFFFFFFFFu, 0xFF7F8004u, 0xFF7F0004u, /* 03D0H */
    0x74FFFF10u, 0xF9AAFCFCu, 0xC26BC1CEu, 0xFFFFC203u, /* 03E0H */
    0xCB88FFEFu, 0x065503CFu, 0xFD94FE31u, 0xFFFFFDFCu, /* 03F0H */
    0xFFFFFFFCu, 0xFFC0F3FFu, 0xFFFF0010u, 0xFFFF0000u, /* 0400H */
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, /* 0410H */
    0x60000055u, 0x60000056u, 0xF0F5EC03u, 0x0A180003u, /* 0420H */
    0xF984C8FFu, 0x02EFFF55u, 0x00000000u, 0x00000000u, /* 0430H */
    0xFF00FCFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, /* 0440H */
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, /* 0450H */
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, /* 0460H */
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, /* 0470H */
};
/* clang-format on */

static void test_options(void)
{
    static const uint32_t k_mhz[4] = {480u, 480u, 640u, 800u};
    uint32_t area[G4MH_OPTION_WORDS];
    g4mh_options_t o;

    CHECK_EQ(G4MH_OPTION_BASE + 4u * G4MH_OPBT(0u), 0xFF320800u + 0x3A0u);
    CHECK_EQ(G4MH_OPTION_BASE + 4u * G4MH_OPBT(40u), 0xFF320800u + 0x440u);
    CHECK_EQ(G4MH_OPTION_BASE + G4MH_OPTION_SIZE, 0xFF320800u + 0x480u);

    memset(area, 0xA5, sizeof(area));
    /* As shipped: what table 33.20 and the registers' pages reset to. */
    g4mh_option_ship(area);
    for (unsigned i = 0u; i < 96u; i++) {
        CHECK_EQ(area[i], k_shipping[i]);
    }
    g4mh_option_read(area, &o);
    CHECK_EQ(o.disabled, 0u);
    CHECK(o.clock.start_pll && !o.clock.geared_up);
    CHECK_EQ(o.clock.sscg_hz, 800000000u);
    for (unsigned n = 0u; n < 3u; n++) {
        CHECK(!o.wdtb[n].default_start && !o.wdtb[n].vac);
        CHECK_EQ(o.wdtb[n].md, 0x7Fu);
        CHECK_EQ(o.wdtb[n].wost, 0x0010u);
        CHECK_EQ(o.wdtb[n].wis, 0u);
    }

    /* A bit at a time of each word that is looked at, from both sides. */
    for (unsigned w = 0u; w < 32u * 5u; w++) {
        static const uint8_t k_word[5] = {1u, 3u, 11u, 26u, 27u};
        const unsigned word = k_word[w / 32u], bit = w % 32u;

        for (unsigned all = 0u; all < 2u; all++) {
            uint32_t v = (all ? 0xFFFFFFFFu : 0u) ^ (1u << bit);
            const bool on = ((v >> bit) & 1u) != 0u;

            g4mh_option_ship(area);
            area[G4MH_OPBT(word)] = v;
            g4mh_option_read(area, &o);
            for (unsigned n = 0u; word == 1u && n < 3u; n++) {
                const uint32_t ovf = ((v >> 22) & 1u) << 6 | ((v >> 21) & 1u) << 5 |
                                     ((v >> 20) & 1u) << 4;
                const uint32_t own = ((v >> 23) & 1u) << 7 | ((v >> 19) & 1u) << 3 |
                                     4u | ((v >> 16) & 3u);

                CHECK_EQ(o.wdtb[n].default_start, (v >> (24u + n)) & 1u);
                CHECK_EQ(o.wdtb[n].vac, (v >> 18) & 1u);
                CHECK_EQ(o.wdtb[n].md, ovf | (n == 0u ? own : 0x0Fu));
            }
            if (word == 3u) {
                CHECK_EQ(o.disabled, (v >> 24) & 6u);
            } else if (word == 11u) {
                CHECK_EQ(o.clock.start_pll, bit == 28u ? !on : all == 0u);
                CHECK_EQ(o.clock.sscg_hz, k_mhz[v >> 30] * 1000000u);
            } else if (word == 26u || word == 27u) {
                CHECK_EQ(o.wdtb[0].wost, word == 26u ? v & 0xFFFFu : 0x0010u);
                CHECK_EQ(o.wdtb[0].wis, word == 27u ? v & 0xFFFFu : 0u);
                CHECK_EQ(o.wdtb[1].wost, 0x0010u);
                CHECK_EQ(o.wdtb[2].wis, 0u);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* The machine                                                         */
/* ------------------------------------------------------------------ */

#define FLASH_PC 0x00001000u /* code flash: the part's own reset */
#define RAM_PC EMU_GUEST_RAM_BASE
#define LTSC_CNTL (G4MH_LTSC_BASE + G4MH_LTSC_CNTL)

static uint8_t g_ram[4096];
static emu_bus_t g_bus[G4MH_PE_COUNT];
static emu_system_t g_sys;

static const emu_boot_info_t k_boot = {.ram_base = EMU_GUEST_RAM_BASE,
                                       .ram_size = sizeof(g_ram)};

static void again(uint32_t pc)
{
    emu_system_reset(&g_sys, pc);
    emu_system_boot(&g_sys, &k_boot);
}

/* A machine with nothing placed in it yet. */
static bool machine(void)
{
    const emu_cpu_ops_t *const ops = emu_frontend_find("g4mh");

    memset(g_ram, 0, sizeof(g_ram));
    for (unsigned i = 0u; i < G4MH_PE_COUNT; i++) {
        emu_bus_init(&g_bus[i]);
        if (!emu_bus_add_ram(&g_bus[i], "ram", EMU_GUEST_RAM_BASE, g_ram,
                             sizeof(g_ram))) {
            return false;
        }
    }
    return ops != NULL && emu_system_open(&g_sys, ops, g_bus, G4MH_PE_COUNT);
}

static uint32_t in(uint32_t addr)
{
    uint32_t v = 0xDEADBEEFu;

    CHECK_EQ(emu_bus_read(&g_bus[0], addr, 4u, &v), EMU_FAULT_NONE);
    return v;
}

static void out(uint32_t addr, uint32_t v)
{
    CHECK_EQ(emu_bus_write(&g_bus[0], addr, 4u, v), EMU_FAULT_NONE);
}

static void out8(uint32_t addr, uint32_t v)
{
    CHECK_EQ(emu_bus_write(&g_bus[0], addr, 1u, v), EMU_FAULT_NONE);
}

static uint32_t in8(uint32_t addr)
{
    uint32_t v = 0xDEADBEEFu;

    CHECK_EQ(emu_bus_read(&g_bus[0], addr, 1u, &v), EMU_FAULT_NONE);
    return v;
}

static void at(uint64_t us)
{
    g_sys.ops->set_time(g_sys.core[0].cpu, us);
}

static void option(unsigned n, uint32_t v)
{
    CHECK(emu_bus_load(&g_bus[0], G4MH_OPTION_BASE + 4u * G4MH_OPBT(n), &v, 4u));
}

static emu_cpu_status_t status(unsigned pe)
{
    emu_cpu_status_t st;

    memset(&st, 0, sizeof(st));
    g_sys.ops->status(g_sys.core[pe].cpu, &st);
    return st;
}

/*
 * Figure 15.11, as a program does it, from the part's own reset: by the
 * status registers alone, each waited for a microsecond at a time.
 */
static uint64_t wait_for(uint32_t addr, uint32_t want, uint64_t us)
{
    for (unsigned i = 0u; i < 10000u && in(addr) != want; i++) {
        at(++us);
    }
    CHECK_EQ(in(addr), want);
    return us;
}

static void test_gear_up(void)
{
    const uint32_t iso = 0xFF980000u;
    static const uint32_t k_gear[5] = {8u, 10u, 12u, 14u, 0u};
    static const uint32_t k_mhz[5] = {40u, 50u, 60u, 70u, 80u};
    uint64_t us;
    uint32_t c0;

    if (!machine()) {
        CHECK(false);
        return;
    }
    again(FLASH_PC);
    CHECK_EQ(in(iso + 0x108u), 1u);
    CHECK_EQ(in(iso + 0x114u), 1u);
    CHECK_EQ(in(0xFF988004u), 1u); /* started, by OPBT11 */
    out(G4MH_LTSC_BASE + G4MH_LTSC_TCS, 1u);
    at(100u);
    CHECK_EQ(in(LTSC_CNTL), 100u * 20u);

    us = wait_for(iso + 0x004u, 3u, 100u);
    CHECK_EQ64(us, 5222u);
    out(iso + 0x700u, 0xA5A5A501u);
    out(iso + 0x120u, 6u);
    out(iso + 0x130u, 6u);
    us = wait_for(iso + 0x128u, 2u, us);
    us = wait_for(iso + 0x134u, 2u, us);
    out(iso + 0x100u, 0u);
    out(iso + 0x110u, 0u);
    us = wait_for(iso + 0x108u, 0u, us);
    us = wait_for(iso + 0x114u, 0u, us);
    c0 = in(LTSC_CNTL);
    CHECK_EQ(c0, 5222u * 20u);
    at(us += 100u);
    CHECK_EQ(in(LTSC_CNTL) - c0, 100u * 30u);
    for (unsigned g = 0u; g < 5u; g++) {
        out(iso + 0x120u, k_gear[g]);
        out(iso + 0x130u, k_gear[g]);
        us = wait_for(iso + 0x128u, 2u, us);
        c0 = in(LTSC_CNTL);
        at(us += 100u);
        CHECK_EQ(in(LTSC_CNTL) - c0, 100u * k_mhz[g]);
    }
    out(iso + 0x700u, 0xA5A5A500u);

    /* The rest of the clock tree's readers, now: 80 MHz, 400 and 312.5 kHz. */
    out(G4MH_OSTM_BASE(1u) + G4MH_OSTM_CMP, 0x7FFFFFFFu);
    out8(G4MH_OSTM_BASE(1u) + G4MH_OSTM_TS, 1u);
    out(G4MH_TPTM_BASE + G4MH_TPTM_SELF + G4MH_TPTM_FRUN, 1u);
    out8(G4MH_WDTB_BASE(1u) + G4MH_WDTB_WDTE, G4MH_WDTB_CODE);
    at(us += 32u);
    CHECK_EQ(in(G4MH_OSTM_BASE(1u) + G4MH_OSTM_CNT), 0x7FFFFFFFu - 32u * 80u);
    CHECK_EQ(in(G4MH_TPTM_BASE + G4MH_TPTM_SELF + G4MH_TPTM_FCNT), 32u * 400u);

    /* The other hook is the same clock: what is told both ways is told once. */
    g_sys.ops->advance_time(g_sys.core[0].cpu, 8u);
    CHECK_EQ(in(G4MH_OSTM_BASE(1u) + G4MH_OSTM_CNT), 0x7FFFFFFFu - 40u * 80u);
    CHECK_EQ(in(G4MH_TPTM_BASE + G4MH_TPTM_SELF + G4MH_TPTM_FCNT), 40u * 400u);
    at(us += 8u);
    CHECK_EQ(in(G4MH_OSTM_BASE(1u) + G4MH_OSTM_CNT), 0x7FFFFFFFu - 40u * 80u);

    /* From RAM: geared up by whoever loaded it, the watchdogs' as reset. */
    again(RAM_PC);
    CHECK_EQ(in(iso + 0x108u) | in(iso + 0x114u), 0u);
    CHECK_EQ(in(iso + 0x004u), 3u);
    CHECK_EQ(in(0xFF988308u), 1u);
    out(G4MH_LTSC_BASE + G4MH_LTSC_TCS, 1u);
    at(us += 7u);
    CHECK_EQ(in(LTSC_CNTL), 7u * 80u);
    /* The last word of the flash is flash, and the next is not. */
    again(G4MH_FLASH_SIZE - 2u);
    CHECK_EQ(in(iso + 0x108u), 1u);
    again(G4MH_FLASH_SIZE);
    CHECK_EQ(in(iso + 0x108u), 0u);
}

/* What a reset takes from the option bytes, and that it takes it then. */
static void test_machine_options(void)
{
    uint32_t v = 0u;

    if (!machine()) {
        CHECK(false);
        return;
    }
    again(FLASH_PC);
    CHECK_EQ(in(0xFF320BA4u), 0x007B0000u); /* OPBT1, for the guest too */
    CHECK_EQ(in(0xFF320B80u), 0u);
    CHECK_EQ(in(0xFF320C7Cu), 0xFFFFFFFFu);
    for (uint32_t size = 1u; size <= 4u; size *= 2u) {
        CHECK(emu_bus_write(&g_bus[0], 0xFF320BA4u, size, 1u) == EMU_FAULT_STORE);
    }
    CHECK_EQ(in(0xFF320BA4u), 0x007B0000u);

    /* WDTB0 counting from the reset, 2^9 counts of 3.2 us, and WDTB2; an
     * interval of the shipping value's would be 128 times as long. */
    option(1u, 0x05080000u);
    option(26u, 0x1234u);
    option(27u, 0x0056u);
    CHECK_EQ(in8(G4MH_WDTB_BASE(0u) + G4MH_WDTB_MD), 0x7Fu); /* not yet */
    again(FLASH_PC);
    CHECK_EQ(in8(G4MH_WDTB_BASE(0u) + G4MH_WDTB_MD), 0x0Cu);
    CHECK_EQ(in8(G4MH_WDTB_BASE(1u) + G4MH_WDTB_MD), 0x0Fu);
    CHECK_EQ(in8(G4MH_WDTB_BASE(0u) + G4MH_WDTB_WDTE), 0xACu);
    CHECK_EQ(in8(G4MH_WDTB_BASE(1u) + G4MH_WDTB_WDTE), 0x2Cu);
    CHECK_EQ(in8(G4MH_WDTB_BASE(2u) + G4MH_WDTB_WDTE), 0xACu);
    CHECK(emu_bus_read(&g_bus[0], G4MH_WDTB_BASE(0u) + G4MH_WDTB_WOST, 2u, &v) ==
          EMU_FAULT_NONE);
    CHECK_EQ(v, 0x1234u);
    CHECK(emu_bus_read(&g_bus[0], G4MH_WDTB_BASE(0u) + G4MH_WDTB_WIS, 2u, &v) ==
          EMU_FAULT_NONE);
    CHECK_EQ(v, 0x0056u);
    at(1638u); /* 512 periods are 1638.4 us */
    CHECK(status(0u).reset_by == NULL);
    CHECK_EQ((uint32_t)status(0u).state, (uint32_t)EMU_STATE_RUNNING);
    at(1639u);
    CHECK(status(0u).reset_by != NULL && strcmp(status(0u).reset_by, "WDTB0") == 0);
    CHECK_EQ((uint32_t)status(0u).state, (uint32_t)EMU_STATE_HALTED);

    /* Another guest in its place: what this one left is gone, the reason of
     * its reset with it, and the option bytes are those that shipped. */
    for (unsigned i = 0u; i < G4MH_PE_COUNT; i++) {
        emu_bus_init(&g_bus[i]);
        CHECK(emu_bus_add_ram(&g_bus[i], "ram", EMU_GUEST_RAM_BASE, g_ram,
                              sizeof(g_ram)));
        CHECK(g_sys.ops->add_shared_devices(&g_bus[i]));
        CHECK(g_sys.ops->add_core_devices(g_sys.core[i].cpu, &g_bus[i], i));
    }
    again(RAM_PC);
    CHECK(status(0u).reset_by == NULL);
    CHECK_EQ((uint32_t)status(0u).state, (uint32_t)EMU_STATE_RUNNING);
    CHECK_EQ(in8(G4MH_WDTB_BASE(0u) + G4MH_WDTB_MD), 0x7Fu);
    at(10000000u);
    CHECK(status(0u).reset_by == NULL);

    /* The clocks: not started, and the SSCG at 480 MHz. */
    option(11u, 0x3FFFFFFFu);
    again(FLASH_PC);
    CHECK_EQ(in(0xFF980004u), 0u);
    CHECK_EQ(in(0xFF988004u), 0u);
    again(RAM_PC);
    out(G4MH_TPTM_BASE + G4MH_TPTM_SELF + G4MH_TPTM_FRUN, 1u);
    at(10000010u);
    CHECK_EQ(in(G4MH_TPTM_BASE + G4MH_TPTM_SELF + G4MH_TPTM_FCNT), 2400u);

#if G4MH_PE_COUNT > 2
    /* A core that is disabled is not started; the bit says it was asked. */
    for (unsigned pe = 1u; pe < 3u; pe++) {
        option(3u, 0xF9FB7EFEu | 0x01000000u << pe);
        again(RAM_PC);
        out(G4MH_BOOTCTRL_BASE, 7u);
        CHECK_EQ(in(G4MH_BOOTCTRL_BASE), 7u);
        CHECK_EQ((uint32_t)status(pe).state, (uint32_t)EMU_STATE_HELD);
        CHECK_EQ((uint32_t)status(3u - pe).state, (uint32_t)EMU_STATE_RUNNING);
    }
#endif
}

/* What a guest left in its devices does not reach the next. */
static bool g_unmasked;

static void on_unmask(void *ctx, uint32_t source)
{
    (void)source;
    g_unmasked = ctx == &g_unmasked;
}

static void test_reset_of_devices(void)
{
    const uint32_t eic = G4MH_INTC2_BASE + G4MH_INTC2_EEIC + 4u * G4MH_OSTM_CHANNEL(0u);

    if (!machine()) {
        CHECK(false);
        return;
    }
    again(RAM_PC);
    g_sys.ops->set_unmask_hook(g_sys.core[0].cpu, on_unmask, &g_unmasked);
    out(G4MH_OSTM_BASE(0u) + G4MH_OSTM_CMP, 799u);
    out8(G4MH_OSTM_BASE(0u) + G4MH_OSTM_CTL, G4MH_OSTM_CTL_IE);
    out8(G4MH_OSTM_BASE(0u) + G4MH_OSTM_TS, 1u);
    out(G4MH_LTSC_BASE + G4MH_LTSC_TCS, 1u);
    at(20u);
    CHECK((in(eic) & G4MH_EEIC_EIRF) != 0u);
    CHECK_EQ(in(LTSC_CNTL), 1600u);
    again(RAM_PC);
    CHECK_EQ(in(eic), G4MH_EEIC_RESET);
    CHECK_EQ(in8(G4MH_OSTM_BASE(0u) + G4MH_OSTM_TE), 0u);
    CHECK_EQ(in(LTSC_CNTL), 0u);
    at(1000u);
    CHECK((in(eic) & G4MH_EEIC_EIRF) == 0u);
    /* The platform's hook is not the guest's, and stays. */
    g_unmasked = false;
    out(eic, 0u);
    CHECK(g_unmasked);
}

/*
 * The devices are brought to the time while something counts that would say
 * so by itself, each such alone, and otherwise when they are looked at.
 */
static void test_what_counts(void)
{
    const uint32_t tptm = G4MH_TPTM_BASE;
    const uint32_t eic = G4MH_INTC2_BASE + G4MH_INTC2_EEIC + 4u * G4MH_OSTM_CHANNEL(0u);
    uint64_t us = 100u;

    if (!machine()) {
        CHECK(false);
        return;
    }
    CHECK(!g4mh_counting());
    again(FLASH_PC);
    CHECK(!g4mh_counting());

    /* Oscillators that start, the counter that is only read and the TPTM's
     * free-running timer: right when it is asked, and nobody waited for. */
    out(G4MH_LTSC_BASE + G4MH_LTSC_TCS, 1u);
    out(tptm + G4MH_TPTM_SELF + G4MH_TPTM_FRUN, 1u);
    CHECK(!g4mh_counting());
    for (; us <= 6000u; us += 100u) {
        at(us);
    }
    CHECK(!g4mh_counting());
    CHECK_EQ(in(LTSC_CNTL), 5900u * 20u + 100u * 20u);
    CHECK_EQ(in(tptm + G4MH_TPTM_SELF + G4MH_TPTM_FCNT), 6000u * 100u);
    CHECK_EQ(in(0xFF980004u), 3u);

    /* A reset is at the time that was last told, looked at or not. */
    at(us = 7000u);
    again(RAM_PC);
    out(G4MH_LTSC_BASE + G4MH_LTSC_TCS, 1u);
    at(us += 10u);
    CHECK_EQ(in(LTSC_CNTL), 800u);

    for (unsigned n = 0u; n < G4MH_OSTM_COUNT; n++) {
        out(G4MH_OSTM_BASE(n) + G4MH_OSTM_CMP, 799u);
        CHECK(!g4mh_counting());
        if (n == 0u) {
            out8(G4MH_OSTM_BASE(n) + G4MH_OSTM_CTL, G4MH_OSTM_CTL_IE);
        }
        out8(G4MH_OSTM_BASE(n) + G4MH_OSTM_TS, 1u);
        CHECK(g4mh_counting());
        at(us += 9u);
        CHECK((in(eic) & G4MH_EEIC_EIRF) == 0u || n != 0u);
        at(us += 1u);
        CHECK((in(eic) & G4MH_EEIC_EIRF) != 0u);
        CHECK(g4mh_counting());
        out8(G4MH_OSTM_BASE(n) + G4MH_OSTM_TT, 1u);
        CHECK(!g4mh_counting());
    }
    for (unsigned pe = 0u; pe < G4MH_PE_COUNT; pe++) {
        const uint32_t base = tptm + G4MH_TPTM_PE(pe);

        for (unsigned m = 0u; m < 2u; m++) {
            out(base + G4MH_TPTM_IRUN, 1u << m);
            CHECK(g4mh_counting());
            out(base + G4MH_TPTM_ISTP, 1u << m);
            CHECK(!g4mh_counting());
            out(base + G4MH_TPTM_URUN, 1u << m);
            CHECK(g4mh_counting());
            out(base + G4MH_TPTM_USTP, 1u << m);
            CHECK(!g4mh_counting());
        }
    }

    /* ERROROUT_C on P32_3 as OSTM0's wave: the pin turns when the wave does,
     * with nothing looked at. */
    const emu_pins_t *const pins = g_sys.ops->pins();
    const emu_pin_bank_t *const p32 = &pins->bank[emu_pins_find(pins, "P32")];

    out(G4MH_PORT_BASE + G4MH_PORT_PKCPROT, 0xA5A5A501u);
    out(G4MH_PORT_BASE + G4MH_PORT_PWE, 0xFFFFFFFFu);
    out(G4MH_PORT_BASE + G4MH_PORT_PCR + 32u * 0x40u + 4u * 3u, 0x45u);
    out(G4MH_ECM_BASE + G4MH_ECM_KCPROT, 0xA5A5A501u);
    out(G4MH_ECM_BASE + G4MH_ECM_PEM, 3u); /* the halves will differ */
    out(G4MH_ECM_BASE + G4MH_ECM_EPCFG, 1u);
    for (unsigned j = 0u; j < G4MH_ECM_WORDS; j++) {
        out(G4MH_ECM_BASE + G4MH_ECM_ESSTC(j), 0xFFFFFFFFu);
    }
    out(G4MH_ECM_BASE + G4MH_ECMC + G4MH_ECM_ECLR, 1u);
    out8(G4MH_OSTM_BASE(0u) + G4MH_OSTM_TOE, 1u);
    out8(G4MH_OSTM_BASE(0u) + G4MH_OSTM_TS, 1u);
    for (unsigned i = 0u; i < 4u; i++) {
        const uint32_t was = p32->now.level;

        at(us += 9u);
        CHECK_EQ(p32->now.level, was);
        at(us += 1u);
        CHECK_EQ(p32->now.level, was ^ 8u);
    }
    out8(G4MH_OSTM_BASE(0u) + G4MH_OSTM_TT, 1u);
    out(G4MH_ECM_BASE + G4MH_ECM_EPCFG, 0u);

    /* The delay timer, of 200 counts at 10 MHz, until it has said so. */
    out(G4MH_ECM_BASE + G4MH_ECM_DTMCMP, 200u);
    CHECK(!g4mh_counting());
    out(G4MH_ECM_BASE + G4MH_ECM_DTMCTL, 1u);
    CHECK(g4mh_counting());
    at(us += 19u);
    CHECK(g4mh_counting());
    at(us += 1u);
    CHECK(!g4mh_counting());
    CHECK_EQ(in(G4MH_ECM_BASE + G4MH_ECMM + G4MH_ECM_ESSTR(0u)) & 1u << 11, 1u << 11);

    /* A watchdog, until it has failed: here by a wrong code. */
    for (unsigned n = 0u; n < G4MH_WDTB_COUNT; n++) {
        CHECK(!g4mh_counting());
        out8(G4MH_WDTB_BASE(n) + G4MH_WDTB_WDTE, G4MH_WDTB_CODE);
        CHECK(g4mh_counting());
        out8(G4MH_WDTB_BASE(n) + G4MH_WDTB_WDTE, 0x55u);
    }
    CHECK(!g4mh_counting());

    /* One that counts from the reset. */
    option(1u, 0x01000000u);
    again(RAM_PC);
    CHECK(g4mh_counting());
}

/* An image with a segment for its option bytes, both ways it is placed. */
static void put(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0u; i < 4u; i++) {
        p[i] = (uint8_t)(v >> (8u * i));
    }
}

static void test_image_with_options(void)
{
    /* The segment, whether it is all in the option bytes, and its size. */
    static const struct {
        uint32_t addr;
        uint32_t size;
        bool fits;
    } k_seg[] = {
        {0xFF320BA4u, 4u, true},  {0xFF320B00u, 384u, true},
        {0xFF320C7Cu, 4u, true},  {0xFF320C7Cu, 8u, false},
        {0xFF320AFCu, 8u, false},
    };
    static uint8_t img[52 + 32 + 384];

    for (unsigned k = 0u; k < 2u * sizeof(k_seg) / sizeof(k_seg[0]); k++) {
        const uint32_t addr = k_seg[k / 2u].addr, size = k_seg[k / 2u].size;
        const bool board = (k & 1u) != 0u;
        uint32_t entry = 0u;
        const char *err;

        if (!machine()) {
            CHECK(false);
            return;
        }
        memset(img, 0x5A, sizeof(img));
        memset(img, 0, 52u + 32u);
        memcpy(img, "\177ELF\1\1\1", 7u);
        img[16] = 2u; /* ET_EXEC, EM_V850 */
        img[18] = (uint8_t)EMU_EM_V850;
        put(&img[24], 0x1000u);
        put(&img[28], 52u);
        img[42] = 32u;
        img[44] = 1u;
        put(&img[52], 1u); /* PT_LOAD */
        put(&img[56], 84u);
        put(&img[60], addr);
        put(&img[64], addr);
        put(&img[68], size);
        put(&img[72], size);
        err = board ? emu_elf_map(&g_bus[0], img, sizeof(img), EMU_EM_V850, 0u,
                                  EMU_GUEST_RAM_BASE, sizeof(g_ram), &entry, NULL)
                    : emu_elf_load(&g_bus[0], img, sizeof(img), EMU_EM_V850, 0u,
                                   &entry, NULL);
        CHECK_EQ(err == NULL, k_seg[k / 2u].fits);
        if (err == NULL) {
            CHECK_EQ(entry, 0x1000u);
            CHECK_EQ(in(addr), 0x5A5A5A5Au);
            CHECK_EQ(in(addr + size - 4u), 0x5A5A5A5Au);
        }
    }
}

void test_g4mh_clock(void)
{
    test_registers();
    test_selectors();
    test_oscillators();
    test_frequencies();
    test_against_model();
    test_long_time();
    test_options();
    test_gear_up();
    test_machine_options();
    test_reset_of_devices();
    test_what_counts();
    test_image_with_options();
}
