/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_g4mh_port.c - the ports, RH850/U2B section 2.
 *
 * Which bits there are is asked of every register of every group against the
 * manual's attachment, and what they do is asked of a second model that goes
 * a pin at a time by the manual's tables (2.6, 2.8, 2.9), where g4mh_port.c
 * goes sixteen at a time by its figures.
 */

#include "tests.h"

#include <stdio.h>
#include <string.h>

#include "g4mh/g4mh_ecm.h"
#include "g4mh/g4mh_ostm.h"
#include "g4mh/g4mh_port.h"

/* ------------------------------------------------------------------ */
/* The manual's tables                                                 */
/* ------------------------------------------------------------------ */

enum { P, PSR, PNOT, PPR, PM, PMC, PFC, PFCE, PMSR, PMCSR, PFCAE, PFCEAE,
       PINV, PIBC, PBDC, PIPC, PU, PD, PODC, PDSC, PIS, PISA, PUCC, PODCE,
       PSFC, PEIODC, PSFTS, PSFTSE, PSFTSAE, FAMILIES };

/*
 * Table 2.11: where each is, its bit of PCRn_m (2.41) or -1, whether every
 * group has it protected, and whether it is one of the three that are as
 * wide as two, a mask over the values.
 */
static const struct {
    uint16_t off;
    int8_t pcr;
    bool guarded;
    bool wide;
} k_family[FAMILIES] = {
    [P] = {0x0000u, 12, false, false},
    [PSR] = {0x0004u, -1, false, true},
    [PNOT] = {0x0008u, -1, false, false},
    [PPR] = {0x000Cu, 8, false, false},
    [PM] = {0x0010u, 4, false, false},
    [PMC] = {0x0014u, 6, false, false},
    [PFC] = {0x0018u, 0, false, false},
    [PFCE] = {0x001Cu, 1, false, false},
    [PMSR] = {0x0020u, -1, false, true},
    [PMCSR] = {0x0024u, -1, false, true},
    [PFCAE] = {0x0028u, 2, false, false},
    [PFCEAE] = {0x002Cu, 3, false, false},
    [PINV] = {0x0030u, 30, true, false},
    [PIBC] = {0x4000u, 16, false, false},
    [PBDC] = {0x4004u, 17, false, false},
    [PIPC] = {0x4008u, 5, false, false},
    [PU] = {0x400Cu, 19, false, false},
    [PD] = {0x4010u, 18, false, false},
    [PODC] = {0x4014u, 28, true, false},
    [PDSC] = {0x4018u, 24, true, false},
    [PIS] = {0x401Cu, 20, false, false},
    [PISA] = {0x4024u, 22, false, false},
    [PUCC] = {0x4028u, 25, true, false},
    [PODCE] = {0x4038u, 27, true, false},
    [PSFC] = {0x6000u, -1, true, false},
    [PEIODC] = {0x6008u, -1, true, false},
    [PSFTS] = {0x6010u, -1, true, false},
    [PSFTSE] = {0x6014u, -1, true, false},
    [PSFTSAE] = {0x6018u, -1, true, false},
};

/*
 * "E02-02 List of Port Functions", the U2B6's sheets for 292 pins, by a
 * script: which bits each register of each group has, in the order above. '#'
 * is all the group's pins, '+' the second mask, '-' the low three and '.'
 * none. Then the bit of PWE (table 2.44) and the pins all of whose registers
 * are protected.
 */
#define GROUPS 32u
static const struct {
    const char *name;
    uint8_t n;
    uint16_t pins;
    uint16_t some;
    const char *has;
    int8_t pwe;
    uint16_t guarded;
} k_groups[GROUPS] = {
    {"P00", 0, 0xFFu, 0x0u, "#############################", 0, 0u},
    {"P02", 2, 0x7FFu, 0x0u, "#############################", 2, 0u},
    {"P10", 10, 0x1FFu, 0x0u, "#############################", 3, 0u},
    {"P11", 11, 0x7FFu, 0x0u, "#############################", 4, 0u},
    {"P12", 12, 0x3FFu, 0x0u, "#############################", 5, 0u},
    {"P13", 13, 0xFu, 0x0u, "#############################", 6, 0u},
    {"P14", 14, 0x3Fu, 0x0u, "#############################", 7, 0u},
    {"P20", 20, 0xFFu, 0x0u, "#############################", 9, 0u},
    {"P21", 21, 0x3Cu, 0x0u, "#############################", 10, 0x3Cu},
    {"P22", 22, 0x3FFFu, 0x1FFFu, "###############+#############", 11, 0u},
    {"P23", 23, 0xFFu, 0xE2u, "###############+#############", 12, 0u},
    {"P25", 25, 0x7Cu, 0x78u, "###############+#############", 14, 0x78u},
    {"P27", 27, 0x1u, 0x0u, "#####...#...###.#############", 16, 0x1u},
    {"P32", 32, 0x7Fu, 0x7Cu, "###############+#############", 19, 0u},
    {"P33", 33, 0x1FFu, 0x0u, "#############################", 20, 0u},
    {"P34", 34, 0x1Fu, 0x0u, "#############################", 21, 0u},
    {"JP0", 0, 0x2Fu, 0x27u, "#####+..#+..###-########.....", -1, 0u},
    {"P37", 37, 0xFFFFu, 0x0u, "###############..............", -1, 0u},
    {"P38", 38, 0xFFFFu, 0xFFu, "###########+###..............", -1, 0u},
    {"P40", 40, 0xFFFFu, 0xFFu, "...#.+...++..#...............", -1, 0u},
    {"P41", 41, 0xFFFFu, 0x0u, "#####...#...###..............", -1, 0u},
    {"P42", 42, 0xFFFFu, 0x0u, "#####...#...###..............", -1, 0u},
    {"P43", 43, 0xFFFFu, 0x0u, "#####...#...###..............", -1, 0u},
    {"P44", 44, 0xFFFFu, 0x0u, "#####...#...###..............", -1, 0u},
    {"P45", 45, 0xFFFFu, 0x0u, "###############..............", -1, 0u},
    {"P46", 46, 0xFFFFu, 0x0u, "###############..............", -1, 0u},
    {"P47", 47, 0xFFFFu, 0x0u, "###############..............", -1, 0u},
    {"P48", 48, 0xFFFFu, 0x0u, "###############..............", -1, 0u},
    {"P49", 49, 0xFFFFu, 0x0u, "###############..............", -1, 0u},
    {"P50", 50, 0xFFFFu, 0x0u, "###############..............", -1, 0u},
    {"P51", 51, 0xFFFFu, 0x0u, "###############..............", -1, 0u},
    {"P52", 52, 0xFFFFu, 0x0u, "###############..............", -1, 0u},
};
#define JP0 16u
#define P40 19u
/* The groups up to here have pins on the package. */
#define PACKAGE 17u

/* The four places of ERROROUT_C, and the pins ERRORIN0-7 can be on. */
static const struct {
    const char *name;
    uint8_t pin;
    uint8_t alt;
} k_error_out[] = {
    {"P11", 2, 3}, {"P12", 8, 9}, {"P22", 5, 6}, {"P32", 3, 6},
};
static const struct {
    const char *name;
    uint8_t pin;
} k_error_in[] = {
    {"P00", 2}, {"P02", 10}, {"P11", 7}, {"P21", 2},
    {"P22", 0}, {"P23", 3},  {"P32", 5}, {"P33", 1},
};

/* What a register has after a reset, those without a bit too. */
static uint32_t out_of_reset(unsigned g, unsigned f)
{
    if (g == JP0) {
        return f == PM || f == PMSR ? 0xFFu
               : f == PIBC || f == PU || f == PPR ? 5u
                                                  : 0u;
    }
    if (f == PM || f == PMSR) {
        return k_groups[g].n == 27u ? 0xFFFEu : g == P40 ? 0u : 0xFFFFu;
    }
    return k_groups[g].n == 27u && (f == PDSC || f == PUCC) ? 1u : 0u;
}

static uint16_t mask(unsigned g, unsigned f)
{
    switch (k_groups[g].has[f]) {
    case '#':
        return k_groups[g].pins;
    case '+':
        return k_groups[g].some;
    case '-':
        return 7u;
    default:
        return 0u;
    }
}

/* ------------------------------------------------------------------ */
/* The device                                                          */
/* ------------------------------------------------------------------ */

static g4mh_port_t g_p;
static g4mh_ecm_t g_e;
static g4mh_ostm_t g_os;

/* The board: what is wired to the pins, and what it was told of them. */
static uint16_t g_wired[G4MH_PORT_BANKS];
static uint16_t g_outside[G4MH_PORT_BANKS];
static emu_pin_state_t g_told[G4MH_PORT_BANKS];
static unsigned g_tells;

static void board_drive(void *ctx, const emu_pin_bank_t *b, unsigned index)
{
    CHECK(ctx == &g_tells);
    CHECK(b == &g_p.pins.bank[index]);
    g_told[index] = b->now;
    g_tells++;
}

static uint16_t board_sense(void *ctx, unsigned index, uint16_t *wired)
{
    CHECK(ctx == &g_tells);
    *wired = g_wired[index];
    return g_outside[index];
}

static const emu_pins_board_t k_board = {board_drive, board_sense};

static emu_fault_t access(bool jtag, bool store, uint32_t off, uint32_t size,
                          uint32_t *v)
{
    const emu_dev_ops_t *const ops = jtag ? &g4mh_jport_ops : &g4mh_port_ops;

    return store ? ops->write(&g_p, off, size, *v)
                 : ops->read(&g_p, off, size, v);
}

static uint32_t rd(bool jtag, uint32_t off, uint32_t size)
{
    uint32_t v = 0xDEADBEEFu;

    CHECK_EQ(access(jtag, false, off, size, &v), EMU_FAULT_NONE);
    return v;
}

static void wr(bool jtag, uint32_t off, uint32_t size, uint32_t v)
{
    CHECK_EQ(access(jtag, true, off, size, &v), EMU_FAULT_NONE);
}

static uint32_t size_of(unsigned g, unsigned f)
{
    return k_family[f].wide ? 4u : g == JP0 ? 1u : 2u;
}

static uint32_t at(unsigned g, unsigned f)
{
    return k_family[f].off + 0x40u * k_groups[g].n;
}

static uint32_t reg(unsigned g, unsigned f)
{
    return rd(g == JP0, at(g, f), size_of(g, f));
}

static void set(unsigned g, unsigned f, uint32_t v)
{
    wr(g == JP0, at(g, f), size_of(g, f), v);
}

static uint32_t pcr_at(unsigned g, unsigned pin)
{
    return 0x2000u + 0x40u * k_groups[g].n + 4u * pin;
}

static void unlock(uint32_t pwe)
{
    wr(false, G4MH_PORT_PKCPROT, 4u, 0xA5A5A501u);
    wr(false, G4MH_PORT_PWE, 4u, pwe);
    wr(false, G4MH_PORT_PKCPROT, 4u, 0xA5A5A500u);
}

static unsigned group(const char *name)
{
    unsigned g = 0u;

    while (strcmp(k_groups[g].name, name) != 0) {
        g++;
    }
    return g;
}

static void to_port(void *ctx)
{
    g4mh_port_ecm((g4mh_port_t *)ctx);
}

static void begin(void)
{
    memset(g_wired, 0, sizeof(g_wired));
    memset(g_outside, 0, sizeof(g_outside));
    g4mh_ostm_init(&g_os, NULL, 0u);
    g4mh_ecm_init(&g_e, &g_os, NULL, NULL);
    /* The errors that a reset leaves are the ECM's tests': none here. */
    memset(g_e.half, 0, sizeof(g_e.half));
    memset(&g_p, 0xA5, sizeof(g_p));
    g4mh_port_init(&g_p, &g_e);
    g4mh_ecm_tell(&g_e, to_port, &g_p);
    g4mh_port_reset(&g_p);
    emu_pins_connect(&g_p.pins, &k_board, &g_tells);
}

/* ------------------------------------------------------------------ */
/* Every bit of every register                                         */
/* ------------------------------------------------------------------ */

static void test_out_of_reset(void)
{
    begin();
    for (unsigned g = 0u; g < GROUPS; g++) {
        for (unsigned f = 0u; f < FAMILIES; f++) {
            CHECK_EQ(reg(g, f), out_of_reset(g, f));
        }
        for (unsigned pin = 0u; pin < 16u; pin++) {
            uint32_t v = 0u;

            /* The attachment's: 00000010H but for the ones below. */
            if ((k_groups[g].pins >> pin) & 1u) {
                v = k_groups[g].n == 27u        ? 0x03000000u
                    : g == P40                  ? 0u
                    : g == JP0 && (pin & ~2u) == 0u ? 0x00090110u
                                                    : 0x00000010u;
                CHECK_EQ(rd(g == JP0, pcr_at(g, pin), 4u), v);
            }
        }
    }
    CHECK_EQ(rd(false, G4MH_PORT_PKCPROT, 4u), 0u);
    CHECK_EQ(rd(false, G4MH_PORT_PWE, 4u), 0u);

    /* The groups of larger packages, whose registers the list has too. */
    static const uint8_t k_absent[] = {1u,  15u, 24u, 30u, 31u, 39u, 53u,
                                       54u, 55u, 56u, 57u, 58u, 59u, 60u};

    for (unsigned i = 0u; i < sizeof(k_absent); i++) {
        const uint32_t base = 0x40u * k_absent[i];

        wr(false, base + G4MH_PORT_PM, 2u, 0u);
        wr(false, base + G4MH_PORT_P, 2u, 0xFFFFu);
        wr(false, base + G4MH_PORT_PCR, 4u, 0xFFFFFFFFu);
        CHECK_EQ(rd(false, base + G4MH_PORT_PM, 2u), 0xFFFFu);
        CHECK_EQ(rd(false, base + G4MH_PORT_P, 2u), 0u);
        CHECK_EQ(rd(false, base + G4MH_PORT_PPR, 2u), 0u);
        CHECK_EQ(rd(false, base + G4MH_PORT_PCR, 4u), 0x10u);
    }
    wr(true, 0x40u + G4MH_PORT_P, 1u, 0xFFu);
    CHECK_EQ(rd(true, 0x40u + G4MH_PORT_P, 1u), 0u);
    CHECK_EQ(rd(true, 0x40u + G4MH_PORT_PCR + 8u, 4u), 0x00090110u);
    /* And what is no register is no error either, whatever its size. */
    for (uint32_t size = 1u; size <= 4u; size *= 2u) {
        wr(false, 0x40u * 3u, size, 0xFFFFFFFFu);
        CHECK_EQ(rd(false, 0x40u * 3u, size), 0u);
        CHECK_EQ(rd(true, 0x40u * 2u, size), 0u);
        CHECK_EQ(rd(false, 0x0034u, size), 0u);
        CHECK_EQ(rd(false, 0x4020u, size), 0u);
        CHECK_EQ(rd(false, 0x2F78u, size), 0u);
        CHECK_EQ(rd(false, 0x2F48u, size), 0u);
        CHECK_EQ(rd(true, G4MH_PORT_PWE, size), 0u);
    }
}

/* The register that `f` is a way into, or itself. */
static unsigned kept_in(unsigned f)
{
    return f == PSR || f == PNOT ? P : f == PMSR ? PM : f == PMCSR ? PMC : f;
}

static void test_every_bit(void)
{
    static uint32_t before[GROUPS][FAMILIES];

    begin();
    unlock(0xFFFFFFFFu);
    for (unsigned g = 0u; g < GROUPS; g++) {
        for (unsigned f = 0u; f < FAMILIES; f++) {
            const uint32_t was = reg(g, f);
            const uint16_t m = mask(g, f);
            const uint32_t all = k_family[f].wide ? 0xFFFFFFFFu : 0xFFFFu;

            for (unsigned h = 0u; h < GROUPS; h++) {
                for (unsigned k = 0u; k < FAMILIES; k++) {
                    before[h][k] = reg(h, k);
                }
            }
            set(g, f, all);
            CHECK_EQ(reg(g, f), f == PNOT || f == PPR ? was : was | m);
            /* No other but those that show the same bits, and the pins. */
            for (unsigned h = 0u; h < GROUPS; h++) {
                for (unsigned k = 0u; k < FAMILIES; k++) {
                    if (h != g || (kept_in(k) != kept_in(f) && k != PPR)) {
                        CHECK_EQ(reg(h, k), before[h][k]);
                    }
                }
            }
            if (f == PNOT) {
                CHECK_EQ(reg(g, P), m); /* turned over, from 0 */
                set(g, f, all);
                CHECK_EQ(reg(g, P), 0u); /* and back */
                continue;
            }
            /* Zeros: by the mask of the three, everywhere in the others. */
            if (k_family[f].wide) {
                set(g, f, 0x0000FFFFu); /* a mask of none */
                CHECK_EQ(reg(g, f), was | m);
            }
            set(g, f, k_family[f].wide ? 0xFFFF0000u : 0u);
            CHECK_EQ(reg(g, f), f == PPR ? was : was & ~(uint32_t)m);
            /* A bit at a time. */
            for (unsigned pin = 0u; pin < 16u && f != PPR; pin++) {
                const uint32_t bit = 1u << pin;

                set(g, f, k_family[f].wide ? bit * 0x10001u : bit);
                CHECK_EQ(reg(g, f), (was & ~(uint32_t)m) | (bit & m));
                set(g, f, k_family[f].wide ? bit << 16 : 0u);
            }
            set(g, f, k_family[f].wide ? 0xFFFF0000u | was : was);
            CHECK_EQ(reg(g, f), was);
        }
    }
}

/* PCRn_m, a pin's bits, against the registers that have a bit a pin. */
static void test_a_pin_at_once(void)
{
    begin();
    unlock(0xFFFFFFFFu);
    for (unsigned g = 0u; g < GROUPS; g++) {
        for (unsigned pin = 0u; pin < 16u; pin++) {
            const uint32_t off = pcr_at(g, pin);
            const uint32_t was = rd(g == JP0, off, 4u);
            uint32_t have = 0u;

            if (((k_groups[g].pins >> pin) & 1u) == 0u) {
                continue; /* no such register */
            }
            for (unsigned f = 0u; f < FAMILIES; f++) {
                const uint32_t in = mask(g, f) & (1u << pin);

                if (k_family[f].pcr < 0 || f == PPR) {
                    continue;
                }
                have |= in != 0u ? 1u << k_family[f].pcr : 0u;
                /* Written here, seen there, and the other way. */
                wr(g == JP0, off, 4u, 1u << k_family[f].pcr);
                CHECK_EQ(reg(g, f) & (1u << pin), in);
                wr(g == JP0, off, 4u, 0u);
                CHECK_EQ(reg(g, f) & (1u << pin), 0u);
                set(g, f, reg(g, f) | (1u << pin));
                CHECK_EQ((rd(g == JP0, off, 4u) >> k_family[f].pcr) & 1u,
                         (reg(g, f) >> pin) & 1u);
                wr(g == JP0, off, 4u, 0u);
            }
            wr(g == JP0, off, 4u, 0xFFFFFFFFu);
            CHECK_EQ(rd(g == JP0, off, 4u) & ~G4MH_PCR_PPR, have);
            wr(g == JP0, off, 4u, was);
            CHECK_EQ(rd(g == JP0, off, 4u), was);
        }
    }
}

static void test_protection(void)
{
    begin();
    /* PWE is written while PWEE is set, which takes the key. */
    wr(false, G4MH_PORT_PWE, 4u, 0xFFFFFFFFu);
    CHECK_EQ(rd(false, G4MH_PORT_PWE, 4u), 0u);
    wr(false, G4MH_PORT_PKCPROT, 4u, 0x00000001u);
    wr(false, G4MH_PORT_PKCPROT, 4u, 0xA5A5A401u);
    wr(false, G4MH_PORT_PKCPROT, 4u, 0xA5A5A503u);
    CHECK_EQ(rd(false, G4MH_PORT_PKCPROT, 4u), 0u);
    wr(false, G4MH_PORT_PWE, 4u, 0xFFFFFFFFu);
    CHECK_EQ(rd(false, G4MH_PORT_PWE, 4u), 0u);
    wr(false, G4MH_PORT_PKCPROT, 4u, 0xA5A5A501u);
    CHECK_EQ(rd(false, G4MH_PORT_PKCPROT, 4u), 1u);
    wr(false, G4MH_PORT_PWE, 4u, 0xFFFFFFFFu);
    /* Table 2.44 without the notes' groups, which are not in this part. */
    CHECK_EQ(rd(false, G4MH_PORT_PWE, 4u), 0x00795EFDu);
    wr(false, G4MH_PORT_PKCPROT, 4u, 0x00000000u); /* no key: still open */
    CHECK_EQ(rd(false, G4MH_PORT_PKCPROT, 4u), 1u);
    wr(false, G4MH_PORT_PKCPROT, 4u, 0xA5A5A500u);
    wr(false, G4MH_PORT_PWE, 4u, 0u);
    CHECK_EQ(rd(false, G4MH_PORT_PWE, 4u), 0x00795EFDu);

    for (unsigned g = 0u; g < GROUPS; g++) {
        const uint32_t own =
            k_groups[g].pwe < 0 ? 0u : 1u << (unsigned)k_groups[g].pwe;

        for (unsigned f = 0u; f < FAMILIES; f++) {
            const uint32_t bits = k_family[f].wide ? 0xFFFFFFFFu : 0xFFFFu;
            const uint32_t was = reg(g, f);
            uint16_t open = mask(g, f);

            if (f == PPR) {
                continue;
            }
            if (own != 0u) {
                open &= k_family[f].guarded ? 0u : (uint16_t)~k_groups[g].guarded;
            }
            unlock(~own); /* every other */
            set(g, f, bits);
            CHECK_EQ(reg(g, kept_in(f)), (f == PNOT ? 0u : was) | open);
            set(g, f, f == PNOT ? open : k_family[f].wide ? 0xFFFF0000u : 0u);
            CHECK_EQ(reg(g, kept_in(f)),
                     (f == PNOT ? 0u : was) & ~(uint32_t)open);
            unlock(own); /* and it alone */
            set(g, f, k_family[f].wide ? 0xFFFF0000u : 0u);
            set(g, f, bits);
            CHECK_EQ(reg(g, kept_in(f)),
                     (f == PNOT ? 0u : was) | mask(g, f));
            set(g, f, f == PNOT              ? 0xFFFFu
                      : k_family[f].wide     ? 0xFFFF0000u | was
                                             : was);
            CHECK_EQ(reg(g, kept_in(f)), f == PNOT ? 0u : was);
        }
        for (unsigned pin = 0u; pin < 16u; pin++) {
            const uint32_t off = pcr_at(g, pin);
            const uint32_t was = rd(g == JP0, off, 4u);

            if (((k_groups[g].pins >> pin) & 1u) == 0u || g == P40) {
                continue;
            }
            unlock(~own);
            wr(g == JP0, off, 4u, was ^ G4MH_PCR_PBDC);
            CHECK_EQ(rd(g == JP0, off, 4u) & ~G4MH_PCR_PPR,
                     (was ^ (own != 0u ? 0u : G4MH_PCR_PBDC)) & ~G4MH_PCR_PPR);
            wr(g == JP0, off, 4u, was);
            unlock(own);
            wr(g == JP0, off, 4u, was ^ G4MH_PCR_PBDC);
            CHECK_EQ(rd(g == JP0, off, 4u) & ~G4MH_PCR_PPR,
                     (was ^ G4MH_PCR_PBDC) & ~G4MH_PCR_PPR);
            wr(g == JP0, off, 4u, was);
        }
    }

    /* The LVDS controls by a bit of their own, PULVSEL5 by none. */
    unlock(~G4MH_PORT_PWE_LVDS);
    wr(false, G4MH_PORT_LVDSCTRLC, 4u, 0xFFFFFFFFu);
    wr(false, G4MH_PORT_LVDSCTRLD, 4u, 0xFFFFFFFFu);
    CHECK_EQ(rd(false, G4MH_PORT_LVDSCTRLC, 4u), 0u);
    CHECK_EQ(rd(false, G4MH_PORT_LVDSCTRLD, 4u), 0u);
    CHECK_EQ(rd(false, G4MH_PORT_PULVSEL5, 2u), 0u);
    wr(false, G4MH_PORT_PULVSEL5, 2u, 0xFFF5u);
    CHECK_EQ(rd(false, G4MH_PORT_PULVSEL5, 2u), 0x0005u);
    wr(false, G4MH_PORT_PULVSEL5, 2u, 0xFFFAu);
    CHECK_EQ(rd(false, G4MH_PORT_PULVSEL5, 2u), 0x000Au);
    unlock(G4MH_PORT_PWE_LVDS);
    wr(false, G4MH_PORT_LVDSCTRLC, 4u, 0xFFFFFFFFu);
    wr(false, G4MH_PORT_LVDSCTRLD, 4u, 0xFFFFFFFFu);
    CHECK_EQ(rd(false, G4MH_PORT_LVDSCTRLC, 4u), 0x0003001Bu);
    CHECK_EQ(rd(false, G4MH_PORT_LVDSCTRLD, 4u), 0x0001000Bu);
    /* A, B, E and F: of buffers that this part does not have. */
    static const uint16_t k_others[] = {0x2F50u, 0x2F54u, 0x2F64u, 0x2F68u};

    for (unsigned i = 0u; i < 4u; i++) {
        wr(false, k_others[i], 4u, 0xFFFFFFFFu);
        CHECK_EQ(rd(false, k_others[i], 4u), 0u);
    }
    g4mh_port_reset(&g_p);
    CHECK_EQ(rd(false, G4MH_PORT_LVDSCTRLC, 4u), 0u);
    CHECK_EQ(rd(false, G4MH_PORT_LVDSCTRLD, 4u), 0u);
    CHECK_EQ(rd(false, G4MH_PORT_PULVSEL5, 2u), 0u);
    CHECK_EQ(rd(false, G4MH_PORT_PWE, 4u), 0u);
}

/* Each at the one size it has: the list's. */
static void test_sizes(void)
{
    begin();
    for (unsigned g = 0u; g < GROUPS; g++) {
        for (uint32_t size = 1u; size <= 4u; size *= 2u) {
            uint32_t v = 0u;

            for (unsigned f = 0u; f < FAMILIES; f++) {
                const bool right = size == size_of(g, f);

                CHECK_EQ(access(g == JP0, false, at(g, f), size, &v),
                         right ? EMU_FAULT_NONE : EMU_FAULT_LOAD);
                CHECK_EQ(access(g == JP0, true, at(g, f), size, &v),
                         right ? EMU_FAULT_NONE : EMU_FAULT_STORE);
            }
            /* In the middle of one is no size it has; past it is nothing. */
            for (unsigned f = 0u; f < FAMILIES; f++) {
                for (uint32_t in = size; in < 4u; in += size) {
                    const bool inside = in < size_of(g, f);

                    CHECK_EQ(access(g == JP0, false, at(g, f) + in, size, &v),
                             inside ? EMU_FAULT_LOAD : EMU_FAULT_NONE);
                    CHECK_EQ(access(g == JP0, true, at(g, f) + in, size, &v),
                             inside ? EMU_FAULT_STORE : EMU_FAULT_NONE);
                }
            }
            CHECK_EQ(access(g == JP0, false, pcr_at(g, 0u) + 2u, size, &v),
                     EMU_FAULT_LOAD);
            CHECK_EQ(access(g == JP0, true, pcr_at(g, 0u) + 2u, size, &v),
                     EMU_FAULT_STORE);
            CHECK_EQ(access(g == JP0, false, pcr_at(g, 0u), size, &v),
                     size == 4u ? EMU_FAULT_NONE : EMU_FAULT_LOAD);
            CHECK_EQ(access(g == JP0, true, pcr_at(g, 15u), size, &v),
                     size == 4u ? EMU_FAULT_NONE : EMU_FAULT_STORE);
        }
    }
    static const uint16_t k_own[] = {
        G4MH_PORT_PKCPROT, G4MH_PORT_PWE,       0x2F50u,
        0x2F54u,           G4MH_PORT_LVDSCTRLC, G4MH_PORT_LVDSCTRLD,
        0x2F64u,           0x2F68u,             G4MH_PORT_PULVSEL5,
    };

    for (unsigned i = 0u; i < sizeof(k_own) / sizeof(k_own[0]); i++) {
        const uint32_t want = k_own[i] == G4MH_PORT_PULVSEL5 ? 2u : 4u;

        for (uint32_t size = 1u; size <= 4u; size *= 2u) {
            uint32_t v = 0u;

            CHECK_EQ(access(false, false, k_own[i], size, &v),
                     size == want ? EMU_FAULT_NONE : EMU_FAULT_LOAD);
            CHECK_EQ(access(false, true, k_own[i], size, &v),
                     size == want ? EMU_FAULT_NONE : EMU_FAULT_STORE);
            CHECK_EQ(access(false, false, k_own[i] + 2u, size, &v),
                     want == 4u ? EMU_FAULT_LOAD : EMU_FAULT_NONE);
            CHECK_EQ(access(false, false, k_own[i] + 1u, size, &v),
                     EMU_FAULT_LOAD);
        }
    }
}

/* ------------------------------------------------------------------ */
/* What a pin does: the second model                                   */
/* ------------------------------------------------------------------ */

typedef struct {
    uint16_t r[GROUPS][FAMILIES]; /* those that keep something */
    uint32_t pwe;
    bool pwee;
    bool trigger[3];
    bool error; /* ERROROUT_C is low */
    uint32_t changes[PACKAGE];
    char shown[PACKAGE][16];
} model_t;

static model_t g_m;

static bool bit(unsigned g, unsigned f, unsigned pin)
{
    return ((g_m.r[g][f] >> pin) & 1u) != 0u;
}

/* Tables 2.6 and 2.8 as one, X as -1: which way, and what PPR reads. */
enum { OUTPUT, BOTH, INPUT, NEITHER, FUNCTION };
enum { READS_P, READS_PIN, READS_FUNCTION };
static const struct {
    int8_t pmc, pm, pibc, pipc, pbdc;
    uint8_t way;
    uint8_t reads;
} k_modes[] = {
    {0, 0, -1, -1, 0, OUTPUT, READS_P},
    {0, 0, -1, -1, 1, BOTH, READS_PIN},
    {0, 1, 0, -1, -1, NEITHER, READS_P},
    {0, 1, 1, -1, -1, INPUT, READS_PIN},
    {1, 0, -1, 0, 0, OUTPUT, READS_FUNCTION},
    {1, 0, -1, 0, 1, BOTH, READS_PIN},
    {1, 1, -1, 0, -1, INPUT, READS_PIN},
    /* The functions that say which way are not there: none drives. */
    {1, -1, -1, 1, -1, FUNCTION, READS_PIN},
};

static unsigned mode_of(unsigned g, unsigned pin)
{
    unsigned found = 99u;

    for (unsigned i = 0u; i < sizeof(k_modes) / sizeof(k_modes[0]); i++) {
        const int8_t is[5] = {k_modes[i].pmc, k_modes[i].pm, k_modes[i].pibc,
                              k_modes[i].pipc, k_modes[i].pbdc};
        static const uint8_t of[5] = {PMC, PM, PIBC, PIPC, PBDC};
        bool fits = true;

        for (unsigned k = 0u; k < 5u; k++) {
            fits &= is[k] < 0 || (is[k] != 0) == bit(g, of[k], pin);
        }
        if (fits) {
            CHECK_EQ(found, 99u); /* one row and no other */
            found = i;
        }
    }
    CHECK(found != 99u);
    return found;
}

/* Is ERROROUT_C on this pin? */
static bool has_error_out(unsigned g, unsigned pin)
{
    unsigned alt = 1u;

    if (bit(g, PFC, pin)) {
        alt += 1u;
    }
    if (bit(g, PFCE, pin)) {
        alt += 2u;
    }
    if (bit(g, PFCAE, pin)) {
        alt += 4u;
    }
    if (bit(g, PFCEAE, pin)) {
        alt += 8u;
    }
    for (unsigned i = 0u; i < 4u; i++) {
        if (strcmp(k_error_out[i].name, k_groups[g].name) == 0 &&
            k_error_out[i].pin == pin && k_error_out[i].alt == alt) {
            return true;
        }
    }
    return false;
}

static bool can_be_error_in(unsigned g, unsigned pin)
{
    for (unsigned i = 0u; i < 8u; i++) {
        if (strcmp(k_error_in[i].name, k_groups[g].name) == 0 &&
            k_error_in[i].pin == pin) {
            return true;
        }
    }
    return false;
}

/*
 * One pin: '0' or '1' driven, 'z' an output that has let go, '.' none; what
 * pulls it; and what PPR reads, given what is wired to it.
 */
static char pin_does(unsigned g, unsigned pin, bool *up, bool *down,
                     bool *reads)
{
    const unsigned mode = mode_of(g, pin);
    const uint8_t way = k_modes[mode].way;
    const bool out = way == OUTPUT || way == BOTH;
    const bool alt = bit(g, PMC, pin);
    const bool function = alt && has_error_out(g, pin) && way != FUNCTION;
    const bool inside = alt ? function && !g_m.error : bit(g, P, pin);
    const bool inverted = inside != bit(g, PINV, pin);
    char is = '.';
    bool level;

    if (out && (!alt || function)) {
        if (!bit(g, PODC, pin)) {
            is = inverted ? '1' : '0';
        } else if (bit(g, PODCE, pin)) { /* P-channel: high or nothing */
            is = inverted ? '1' : 'z';
        } else { /* N-channel: low or nothing */
            is = inverted ? 'z' : '0';
        }
    }
    if (bit(g, PSFC, pin)) {
        const unsigned n = (bit(g, PSFTSAE, pin) ? 4u : 0u) +
                           (bit(g, PSFTSE, pin) ? 2u : 0u) +
                           (bit(g, PSFTS, pin) ? 1u : 0u);

        if (n < 3u && g_m.trigger[n]) {
            is = bit(g, PEIODC, pin) && can_be_error_in(g, pin) ? '0'
                 : is == '.'                                    ? '.'
                                                                : 'z';
        }
    }
    *down = !out && bit(g, PD, pin);
    *up = !out && bit(g, PU, pin) && !bit(g, PD, pin);
    if (is == '0' || is == '1') {
        level = is == '1';
    } else if (g < PACKAGE && ((g_wired[g] >> pin) & 1u) != 0u) {
        level = ((g_outside[g] >> pin) & 1u) != 0u;
    } else {
        level = *up;
    }
    *reads = k_modes[mode].reads == READS_P     ? bit(g, P, pin)
             : k_modes[mode].reads == READS_PIN ? level
                                                : inside;
    return is;
}

static void model_reset(void)
{
    memset(&g_m, 0, sizeof(g_m));
    for (unsigned g = 0u; g < GROUPS; g++) {
        for (unsigned f = 0u; f < FAMILIES; f++) {
            g_m.r[g][f] = (uint16_t)out_of_reset(g, f);
        }
    }
    for (unsigned g = 0u; g < PACKAGE; g++) {
        memset(g_m.shown[g], '.', 16u);
    }
}

static void model_bit(unsigned g, unsigned f, unsigned pin, bool v)
{
    const uint16_t b = (uint16_t)(1u << pin);

    if ((mask(g, f) & b) == 0u ||
        (k_groups[g].pwe >= 0 &&
         ((g_m.pwe >> (unsigned)k_groups[g].pwe) & 1u) == 0u &&
         (k_family[f].guarded || (k_groups[g].guarded & b) != 0u))) {
        return;
    }
    g_m.r[g][f] = (uint16_t)(v ? g_m.r[g][f] | b : g_m.r[g][f] & ~b);
}

static void model_write(unsigned g, unsigned f, uint32_t v)
{
    for (unsigned pin = 0u; pin < 16u; pin++) {
        const bool on = ((v >> pin) & 1u) != 0u;

        if (k_family[f].wide) {
            if (((v >> (16u + pin)) & 1u) != 0u) {
                model_bit(g, kept_in(f), pin, on);
            }
        } else if (f == PNOT) {
            if (on) {
                model_bit(g, P, pin, !bit(g, P, pin));
            }
        } else if (f != PPR) {
            model_bit(g, f, pin, on);
        }
    }
}

static void model_write_pin(unsigned g, unsigned pin, uint32_t v)
{
    if (k_groups[g].pwe >= 0 &&
        ((g_m.pwe >> (unsigned)k_groups[g].pwe) & 1u) == 0u) {
        return;
    }
    for (unsigned f = 0u; f < FAMILIES; f++) {
        if (k_family[f].pcr >= 0 && f != PPR) {
            model_bit(g, f, pin, ((v >> k_family[f].pcr) & 1u) != 0u);
        }
    }
}

/* The whole of a group against the device; how many of its pins drive. */
static unsigned agree(unsigned g)
{
    uint32_t reads = 0u;
    unsigned driving = 0u;

    for (unsigned pin = 0u; pin < 16u; pin++) {
        bool up, down, level;
        char is;

        if (((k_groups[g].pins >> pin) & 1u) == 0u) {
            continue;
        }
        is = pin_does(g, pin, &up, &down, &level);
        reads |= level ? 1u << pin : 0u;
        driving += is == '0' || is == '1';
        if (g < PACKAGE) {
            const emu_pin_state_t *const s = &g_p.pins.bank[g].now;
            const char got = ((s->out >> pin) & 1u) == 0u      ? '.'
                             : ((s->driven >> pin) & 1u) == 0u ? 'z'
                             : ((s->level >> pin) & 1u) != 0u  ? '1'
                                                               : '0';

            CHECK_EQ(got, is);
            CHECK_EQ((s->up >> pin) & 1u, up);
            CHECK_EQ((s->down >> pin) & 1u, down);
            g_m.changes[g] += g_m.shown[g][pin] != is;
            g_m.shown[g][pin] = is;
        }
        if (is != '.' && g >= PACKAGE) {
            driving++;
        }
    }
    CHECK_EQ(reg(g, PPR), reads);
    if (g < PACKAGE) {
        CHECK_EQ(g_p.pins.bank[g].changes, g_m.changes[g]);
        CHECK(memcmp(&g_told[g], &g_p.pins.bank[g].now, sizeof(g_told[g])) ==
              0);
    }
    return driving;
}

static uint32_t g_seed;

static uint32_t rnd(void)
{
    g_seed = g_seed * 1664525u + 1013904223u;
    return g_seed >> 8 ^ g_seed << 13;
}

static void test_against_the_model(void)
{
    unsigned driving = 0u, modes = 0u, errors = 0u, safe = 0u;

    g_seed = 1u;
    begin();
    for (unsigned run = 0u; run < 40u; run++) {
        /* A reset, on what the run before has left. */
        memset(g_e.half, 0, sizeof(g_e.half));
        g4mh_port_reset(&g_p);
        model_reset();
        for (unsigned g = 0u; g < GROUPS; g++) {
            agree(g);
        }
        for (unsigned step = 0u; step < 1500u; step++) {
            const unsigned g = rnd() % 4u == 0u ? rnd() % GROUPS
                                                : rnd() % PACKAGE;
            const unsigned what = rnd() % 64u;
            uint32_t v = rnd() ^ rnd() << 16;

            if (what == 0u) {
                v = (rnd() & 1u) != 0u ? 0xFFFFFFFFu : v;
                unlock(v);
                g_m.pwe = v;
            } else if (what < 4u) {
                const unsigned n = rnd() % 3u;

                /* One half's or the other's: each does it. */
                g_e.half[rnd() & 1u].trig[n] = (v & 1u) != 0u;
                g_m.trigger[n] = g_e.half[0].trig[n] || g_e.half[1].trig[n];
                g_e.half[1].out = (v & 2u) != 0u;
                g_m.error = (v & 2u) != 0u;
                g_e.half[0].out = (v & 4u) != 0u; /* the master's is not it */
                g4mh_port_ecm(&g_p);
            } else if (what < 8u) {
                const unsigned b = rnd() % PACKAGE;

                g_wired[b] = (uint16_t)rnd();
                g_outside[b] = (uint16_t)rnd();
            } else if (what < 20u) {
                const unsigned pin = rnd() % 16u;

                wr(g == JP0, pcr_at(g, pin), 4u, v);
                model_write_pin(g, pin, v);
            } else if (what < 24u) {
                /* A pin of ERROROUT_C's, given to it. */
                const unsigned i = rnd() % 4u;
                const unsigned h = group(k_error_out[i].name);
                const uint32_t alt = k_error_out[i].alt - 1u;

                v = (v & ~0x6Fu) | alt | 0x40u;
                wr(false, pcr_at(h, k_error_out[i].pin), 4u, v);
                model_write_pin(h, k_error_out[i].pin, v);
            } else {
                const unsigned f = rnd() % FAMILIES;

                set(g, f, v);
                model_write(g, f, v);
            }
            for (unsigned h = 0u; h < GROUPS; h++) {
                /* All after what moves all, else the one written. */
                if (what < 24u || h == g) {
                    driving += agree(h);
                }
            }
            for (unsigned f = 0u; f < FAMILIES; f++) {
                if (f != PPR && f != PNOT) {
                    CHECK_EQ(reg(g, f), g_m.r[g][kept_in(f)]);
                }
            }
            for (unsigned pin = 0u; pin < 16u; pin++) {
                if ((k_groups[g].pins >> pin) & 1u) {
                    modes |= 1u << mode_of(g, pin);
                    errors += bit(g, PMC, pin) && has_error_out(g, pin);
                    safe += bit(g, PSFC, pin) && (g_m.trigger[0]);
                }
            }
        }
    }
    /* It has asked: every row of the table, and the two rarer things. */
    CHECK_EQ(modes, 0xFFu);
    CHECK(driving > 100000u);
    CHECK(errors > 1000u);
    CHECK(safe > 10000u);
}

/* ------------------------------------------------------------------ */
/* With the ECM                                                        */
/* ------------------------------------------------------------------ */

static void ecm_wr(uint32_t off, uint32_t v)
{
    CHECK_EQ(g4mh_ecm_ops.write(&g_e, off, 4u, v), EMU_FAULT_NONE);
}

/* Of P32: '.' no output, 'z' let go, and the level of the rest. */
static char p32(unsigned pin)
{
    const emu_pin_state_t *const s = &g_p.pins.bank[group("P32")].now;

    return ((s->out >> pin) & 1u) == 0u      ? '.'
           : ((s->driven >> pin) & 1u) == 0u ? 'z'
           : ((s->level >> pin) & 1u) != 0u  ? '1'
                                             : '0';
}

/*
 * By the ECM's own registers: P32_1 and P32_2 let go by an error of triggers
 * 0 and 1, P32_5 taken low by one of trigger 2, and the checker's output on
 * P32_3 and nowhere else, which section 56's flow reads by PPR.
 */
static void test_with_the_ecm(void)
{
    const unsigned g = group("P32");
    static const char k_when[3][4] = {"z1.", "1z.", "110"};

    begin();
    g4mh_ecm_init(&g_e, &g_os, NULL, NULL);
    g4mh_ecm_tell(&g_e, to_port, &g_p);
    g4mh_port_reset(&g_p);
    unlock(0xFFFFFFFFu);
    set(g, PFC, 1u << 3); /* with PFCAE, ALT_OUT6 */
    set(g, PFCAE, 1u << 3);
    set(g, PMC, 1u << 3);
    set(g, P, 6u);
    set(g, PM, 0xFFF1u);
    set(g, PSFTS, 1u << 2);
    set(g, PSFTSE, 1u << 5);
    set(g, PEIODC, 0x26u); /* which P32_1 and P32_2 have nothing to do with */
    set(g, PSFC, 0x26u);

    /* The output is at its error level until a program clears it; there is
     * no error for a trigger yet. */
    CHECK_EQ(p32(1), '1');
    CHECK_EQ(p32(2), '1');
    CHECK_EQ(p32(5), '.');
    CHECK_EQ(p32(3), '0');
    CHECK_EQ(reg(g, PPR), 6u);
    ecm_wr(G4MH_ECM_KCPROT, 0xA5A5A501u);
    ecm_wr(G4MH_ECM_PEM, 3u);
    for (unsigned n = 0u; n < 3u; n++) {
        const unsigned pin = n == 2u ? 5u : 1u + n;

        /* A trigger is both halves', and one is enough. */
        ecm_wr(G4MH_ECMM + G4MH_ECM_ESETN(n), 1u);
        ecm_wr(G4MH_ECMC + G4MH_ECM_ESETN(n), 1u);
        ecm_wr(G4MH_ECM_ESSTC(0u), 1u << (3u + n));
        CHECK_EQ(p32(pin), n == 2u ? '0' : 'z');
        ecm_wr(G4MH_ECMM + G4MH_ECM_ECLRN(n), 1u);
        CHECK_EQ(p32(pin), n == 2u ? '0' : 'z');
        ecm_wr(G4MH_ECMC + G4MH_ECM_ECLRN(n), 1u);
        CHECK_EQ(p32(pin), n == 2u ? '.' : '1');
    }
    ecm_wr(G4MH_ECMM + G4MH_ECM_ECLR, 1u);
    CHECK_EQ(p32(3), '0'); /* that is the master's */
    ecm_wr(G4MH_ECMC + G4MH_ECM_ECLR, 1u);
    CHECK_EQ(p32(3), '1');
    CHECK_EQ(reg(g, PPR), 0xEu);

    for (unsigned n = 0u; n < 3u; n++) {
        const uint32_t half = (n & 1u) != 0u ? G4MH_ECMC : G4MH_ECMM;

        ecm_wr(half + G4MH_ECM_ESETN(n), 1u);
        CHECK_EQ(p32(1), k_when[n][0]);
        CHECK_EQ(p32(2), k_when[n][1]);
        CHECK_EQ(p32(5), k_when[n][2]);
        CHECK_EQ(p32(3), '1');
        ecm_wr(G4MH_ECM_ESSTC(0u), 1u << (3u + n));
        CHECK_EQ(p32(5), k_when[n][2]);
        ecm_wr(half + G4MH_ECM_ECLRN(n), 1u);
        CHECK_EQ(p32(1), '1');
        CHECK_EQ(p32(2), '1');
        CHECK_EQ(p32(5), '.');
    }
    ecm_wr(G4MH_ECMM + G4MH_ECM_ESET, 1u);
    CHECK_EQ(p32(3), '1');
    ecm_wr(G4MH_ECMC + G4MH_ECM_ESET, 1u);
    CHECK_EQ(p32(3), '0');
    ecm_wr(G4MH_ECM_ESSTC(0u), 4u);
    ecm_wr(G4MH_ECMC + G4MH_ECM_ECLR, 1u);
    CHECK_EQ(p32(3), '1');

    /* An error that nothing writes: the pins hear of it as it occurs. */
    ecm_wr(G4MH_ECM_ETMK(0u, 1u), 0u);
    g4mh_ecm_error(&g_e, 45u);
    CHECK_EQ(p32(1), 'z');
    CHECK_EQ(p32(2), '1');
    CHECK_EQ(p32(3), '0');
    ecm_wr(G4MH_ECM_ESSTC(1u), 1u << 13);
    for (uint32_t half = G4MH_ECMM; half <= G4MH_ECMC; half += 0x1000u) {
        ecm_wr(half + G4MH_ECM_ECLR, 1u);
        ecm_wr(half + G4MH_ECM_ECLRN(0u), 1u);
    }
    CHECK_EQ(p32(1), '1');
    CHECK_EQ(p32(3), '1');

    /* In the dynamic mode it is OSTM0's wave, which somebody has to ask. */
    ecm_wr(G4MH_ECM_EPCFG, 1u);
    CHECK_EQ(p32(3), '0');
    g_os.to = 1u;
    g4mh_port_ecm(&g_p);
    CHECK_EQ(p32(3), '1');
    g_os.to = 0u;
    CHECK_EQ(p32(3), '1');
    g4mh_port_ecm(&g_p);
    CHECK_EQ(p32(3), '0');
}

/* A part with no ECM: the safe state is one nothing asks for. */
static void test_without_an_ecm(void)
{
    const unsigned g = group("P32");

    begin();
    g4mh_port_init(&g_p, NULL);
    g4mh_port_reset(&g_p);
    unlock(0xFFFFFFFFu);
    set(g, P, 1u << 2);
    set(g, PM, 0xFFF3u);
    set(g, PSFC, 1u << 2);
    CHECK_EQ(p32(2), '1');
    /* ERROROUT_C's pin, with nothing to say so. */
    set(g, PFC, 1u << 3);
    set(g, PFCAE, 1u << 3);
    set(g, PMC, 1u << 3);
    CHECK_EQ(p32(3), '0');
    g4mh_port_ecm(&g_p);
    CHECK_EQ(p32(2), '1');
    CHECK_EQ(p32(3), '0');
}

void test_g4mh_port(void)
{
    test_without_an_ecm();
    test_out_of_reset();
    test_every_bit();
    test_a_pin_at_once();
    test_protection();
    test_sizes();
    test_against_the_model();
    test_with_the_ecm();
}
