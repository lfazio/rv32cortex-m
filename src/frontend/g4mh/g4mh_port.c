/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_port.c - the ports: see g4mh_port.h.
 *
 * Every register is held as the manual lays it out, sixteen pins to a
 * halfword, so that what the pins do is worked out sixteen at a time with
 * the figures' own gates (2.2, 2.3 and 2.5).
 */

#include "g4mh/g4mh_port.h"

#include "g4mh/g4mh_ecm.h"

#include <string.h>

/* Which registers a group has. */
enum {
    KIND_PINS, /* all of them                                          */
    KIND_RESETOUT, /* P27: no alternative function to choose               */
    KIND_JTAG, /* JP0: nor there, but a mode; no safe state            */
    KIND_BUS, /* P37, P38, P45 on: inside the part, so nothing electric */
    KIND_XBAR, /* P41 to P44: the same, with no alternative function   */
    KIND_ANALOG, /* P40: inputs shared with a converter                  */
};

#define NO_PWE 0xFFu

/*
 * A group: its number, its bit of PWE, the pins it has, those that PIPC
 * has, those where every register is protected ("category 2") and the one
 * that ERRORIN can be on.
 */
static const struct {
    char name[4];
    uint8_t n;
    uint8_t kind;
    uint8_t pwe;
    uint16_t pins;
    uint16_t pipc;
    uint16_t guarded;
    uint16_t errorin;
} k_group[G4MH_PORT_GROUPS] = {
    {"P00", 0u, KIND_PINS, 0u, 0x00FFu, 0x00FFu, 0u, 1u << 2},
    {"P02", 2u, KIND_PINS, 2u, 0x07FFu, 0x07FFu, 0u, 1u << 10},
    {"P10", 10u, KIND_PINS, 3u, 0x01FFu, 0x01FFu, 0u, 0u},
    {"P11", 11u, KIND_PINS, 4u, 0x07FFu, 0x07FFu, 0u, 1u << 7},
    {"P12", 12u, KIND_PINS, 5u, 0x03FFu, 0x03FFu, 0u, 0u},
    {"P13", 13u, KIND_PINS, 6u, 0x000Fu, 0x000Fu, 0u, 0u},
    {"P14", 14u, KIND_PINS, 7u, 0x003Fu, 0x003Fu, 0u, 0u},
    {"P20", 20u, KIND_PINS, 9u, 0x00FFu, 0x00FFu, 0u, 0u},
    {"P21", 21u, KIND_PINS, 10u, 0x003Cu, 0x003Cu, 0xFFFFu, 1u << 2},
    {"P22", 22u, KIND_PINS, 11u, 0x3FFFu, 0x1FFFu, 0u, 1u << 0},
    {"P23", 23u, KIND_PINS, 12u, 0x00FFu, 0x00E2u, 0u, 1u << 3},
    {"P25", 25u, KIND_PINS, 14u, 0x007Cu, 0x0078u, 0x0078u, 0u},
    {"P27", 27u, KIND_RESETOUT, 16u, 0x0001u, 0u, 0xFFFFu, 0u},
    {"P32", 32u, KIND_PINS, 19u, 0x007Fu, 0x007Cu, 0u, 1u << 5},
    {"P33", 33u, KIND_PINS, 20u, 0x01FFu, 0x01FFu, 0u, 1u << 1},
    {"P34", 34u, KIND_PINS, 21u, 0x001Fu, 0x001Fu, 0u, 0u},
    {"JP0", 0u, KIND_JTAG, NO_PWE, 0x002Fu, 0x0007u, 0u, 0u},
    {"P37", 37u, KIND_BUS, NO_PWE, 0xFFFFu, 0u, 0u, 0u},
    {"P38", 38u, KIND_BUS, NO_PWE, 0xFFFFu, 0u, 0u, 0u},
    {"P40", 40u, KIND_ANALOG, NO_PWE, 0xFFFFu, 0u, 0u, 0u},
    {"P41", 41u, KIND_XBAR, NO_PWE, 0xFFFFu, 0u, 0u, 0u},
    {"P42", 42u, KIND_XBAR, NO_PWE, 0xFFFFu, 0u, 0u, 0u},
    {"P43", 43u, KIND_XBAR, NO_PWE, 0xFFFFu, 0u, 0u, 0u},
    {"P44", 44u, KIND_XBAR, NO_PWE, 0xFFFFu, 0u, 0u, 0u},
    {"P45", 45u, KIND_BUS, NO_PWE, 0xFFFFu, 0u, 0u, 0u},
    {"P46", 46u, KIND_BUS, NO_PWE, 0xFFFFu, 0u, 0u, 0u},
    {"P47", 47u, KIND_BUS, NO_PWE, 0xFFFFu, 0u, 0u, 0u},
    {"P48", 48u, KIND_BUS, NO_PWE, 0xFFFFu, 0u, 0u, 0u},
    {"P49", 49u, KIND_BUS, NO_PWE, 0xFFFFu, 0u, 0u, 0u},
    {"P50", 50u, KIND_BUS, NO_PWE, 0xFFFFu, 0u, 0u, 0u},
    {"P51", 51u, KIND_BUS, NO_PWE, 0xFFFFu, 0u, 0u, 0u},
    {"P52", 52u, KIND_BUS, NO_PWE, 0xFFFFu, 0u, 0u, 0u},
};

/* Those larger U2Bs have: here they are read as a reset leaves them. */
#define ABSENT G4MH_PORT_GROUPS
#define NO_GROUP (G4MH_PORT_GROUPS + 1u)

static bool in_larger_ones(uint32_t n)
{
    return n == 1u || n == 15u || n == 24u || n == 30u || n == 31u ||
           n == 39u || (n >= 53u && n <= 60u);
}

static unsigned group_of(uint32_t n, bool jtag)
{
    if (jtag) {
        return (n == 0u) ? G4MH_PORT_BANKS - 1u : (n == 1u) ? ABSENT : NO_GROUP;
    }
    for (unsigned g = 0u; g < G4MH_PORT_GROUPS; g++) {
        if (k_group[g].n == n && k_group[g].kind != KIND_JTAG) {
            return g;
        }
    }
    return in_larger_ones(n) ? ABSENT : NO_GROUP;
}

/* The registers that are another's, seen otherwise. */
enum { SEEN_PSR = G4MH_PR_COUNT, SEEN_PMSR, SEEN_PMCSR, SEEN_PNOT, SEEN_PPR };

static const struct {
    uint16_t off;
    uint8_t reg;
} k_reg[] = {
    {G4MH_PORT_P, G4MH_PR_P},
    {G4MH_PORT_PSR, SEEN_PSR},
    {G4MH_PORT_PNOT, SEEN_PNOT},
    {G4MH_PORT_PPR, SEEN_PPR},
    {G4MH_PORT_PM, G4MH_PR_PM},
    {G4MH_PORT_PMC, G4MH_PR_PMC},
    {G4MH_PORT_PFC, G4MH_PR_PFC},
    {G4MH_PORT_PFCE, G4MH_PR_PFCE},
    {G4MH_PORT_PMSR, SEEN_PMSR},
    {G4MH_PORT_PMCSR, SEEN_PMCSR},
    {G4MH_PORT_PFCAE, G4MH_PR_PFCAE},
    {G4MH_PORT_PFCEAE, G4MH_PR_PFCEAE},
    {G4MH_PORT_PINV, G4MH_PR_PINV},
    {G4MH_PORT_PIBC, G4MH_PR_PIBC},
    {G4MH_PORT_PBDC, G4MH_PR_PBDC},
    {G4MH_PORT_PIPC, G4MH_PR_PIPC},
    {G4MH_PORT_PU, G4MH_PR_PU},
    {G4MH_PORT_PD, G4MH_PR_PD},
    {G4MH_PORT_PODC, G4MH_PR_PODC},
    {G4MH_PORT_PDSC, G4MH_PR_PDSC},
    {G4MH_PORT_PIS, G4MH_PR_PIS},
    {G4MH_PORT_PISA, G4MH_PR_PISA},
    {G4MH_PORT_PUCC, G4MH_PR_PUCC},
    {G4MH_PORT_PODCE, G4MH_PR_PODCE},
    {G4MH_PORT_PSFC, G4MH_PR_PSFC},
    {G4MH_PORT_PEIODC, G4MH_PR_PEIODC},
    {G4MH_PORT_PSFTS, G4MH_PR_PSFTS},
    {G4MH_PORT_PSFTSE, G4MH_PR_PSFTSE},
    {G4MH_PORT_PSFTSAE, G4MH_PR_PSFTSAE},
};
#define REGS (sizeof(k_reg) / sizeof(k_reg[0]))

/* PCRn_m's bits, and the register that each is of. */
static const struct {
    uint32_t bit;
    uint8_t reg;
} k_pcr[] = {
    {G4MH_PCR_PFC, G4MH_PR_PFC},       {G4MH_PCR_PFCE, G4MH_PR_PFCE},
    {G4MH_PCR_PFCAE, G4MH_PR_PFCAE},   {G4MH_PCR_PFCEAE, G4MH_PR_PFCEAE},
    {G4MH_PCR_PM, G4MH_PR_PM},         {G4MH_PCR_PIPC, G4MH_PR_PIPC},
    {G4MH_PCR_PMC, G4MH_PR_PMC},       {G4MH_PCR_P, G4MH_PR_P},
    {G4MH_PCR_PIBC, G4MH_PR_PIBC},     {G4MH_PCR_PBDC, G4MH_PR_PBDC},
    {G4MH_PCR_PD, G4MH_PR_PD},         {G4MH_PCR_PU, G4MH_PR_PU},
    {G4MH_PCR_PIS, G4MH_PR_PIS},       {G4MH_PCR_PISA, G4MH_PR_PISA},
    {G4MH_PCR_PDSC, G4MH_PR_PDSC},     {G4MH_PCR_PUCC, G4MH_PR_PUCC},
    {G4MH_PCR_PODCE, G4MH_PR_PODCE},   {G4MH_PCR_PODC, G4MH_PR_PODC},
    {G4MH_PCR_PINV, G4MH_PR_PINV},
};
#define PCR_BITS (sizeof(k_pcr) / sizeof(k_pcr[0]))

/* ERROROUT_C's four pins, and which alternative output it is of each. */
static const struct {
    uint8_t g;
    uint8_t pin;
    uint8_t alt;
} k_errorout[] = {
    {3u, 2u, 3u}, /* P11_2 */
    {4u, 8u, 9u}, /* P12_8 */
    {9u, 5u, 6u}, /* P22_5 */
    {13u, 3u, 6u}, /* P32_3 */
};

/* The bits of a register that a write can change. */
static uint16_t writable(unsigned g, unsigned reg)
{
    const unsigned kind = k_group[g].kind;
    const uint16_t pins = k_group[g].pins;

    switch (reg) {
    case G4MH_PR_PIBC:
        return pins;
    case G4MH_PR_P:
    case G4MH_PR_PM:
    case G4MH_PR_PINV:
    case G4MH_PR_PBDC:
        return (kind != KIND_ANALOG) ? pins : 0u;
    case G4MH_PR_PMC:
        if (kind == KIND_JTAG) {
            return 0x0027u;
        }
        /* fall through */
    case G4MH_PR_PFCAE:
        if (kind == KIND_ANALOG) {
            return 0x00FFu;
        }
        return (kind == KIND_PINS || kind == KIND_BUS) ? pins : 0u;
    case G4MH_PR_PFCEAE:
        if (k_group[g].n == 38u) {
            return 0x00FFu;
        }
        /* fall through */
    case G4MH_PR_PFC:
    case G4MH_PR_PFCE:
        return (kind == KIND_PINS || kind == KIND_BUS) ? pins : 0u;
    case G4MH_PR_PIPC:
        return k_group[g].pipc;
    case G4MH_PR_PSFC:
    case G4MH_PR_PEIODC:
    case G4MH_PR_PSFTS:
    case G4MH_PR_PSFTSE:
    case G4MH_PR_PSFTSAE:
        return (kind == KIND_PINS || kind == KIND_RESETOUT) ? pins : 0u;
    default: /* what a pin is electrically, which one inside is not */
        return (kind == KIND_PINS || kind == KIND_RESETOUT || kind == KIND_JTAG)
                   ? pins
                   : 0u;
    }
}

/* Protected in every group, "category 1"; the rest in some. */
static bool always_guarded(unsigned reg)
{
    switch (reg) {
    case G4MH_PR_PINV:
    case G4MH_PR_PODC:
    case G4MH_PR_PDSC:
    case G4MH_PR_PUCC:
    case G4MH_PR_PODCE:
    case G4MH_PR_PSFC:
    case G4MH_PR_PEIODC:
    case G4MH_PR_PSFTS:
    case G4MH_PR_PSFTSE:
    case G4MH_PR_PSFTSAE:
        return true;
    default:
        return false;
    }
}

static bool locked(const g4mh_port_t *p, unsigned g)
{
    return k_group[g].pwe != NO_PWE && ((p->pwe >> k_group[g].pwe) & 1u) == 0u;
}

/* The bits PWE has here: a group's each, and the LVDS controls'. */
static uint32_t pwe_bits(void)
{
    uint32_t v = G4MH_PORT_PWE_LVDS;

    for (unsigned g = 0u; g < G4MH_PORT_GROUPS; g++) {
        if (k_group[g].pwe != NO_PWE) {
            v |= 1u << k_group[g].pwe;
        }
    }
    return v;
}

/* The pins of group `g` that are ERROROUT_C's, by what is chosen. */
static uint16_t errorout_pins(const uint16_t *r, unsigned g)
{
    uint16_t v = 0u;

    for (unsigned i = 0u; i < sizeof(k_errorout) / sizeof(k_errorout[0]); i++) {
        const unsigned pin = k_errorout[i].pin;

        if (k_errorout[i].g == g && ((r[G4MH_PR_PMC] >> pin) & 1u) != 0u &&
            k_errorout[i].alt == 1u + ((r[G4MH_PR_PFC] >> pin) & 1u) +
                                     2u * ((r[G4MH_PR_PFCE] >> pin) & 1u) +
                                     4u * ((r[G4MH_PR_PFCAE] >> pin) & 1u) +
                                     8u * ((r[G4MH_PR_PFCEAE] >> pin) & 1u)) {
            v = (uint16_t)(v | (1u << pin));
        }
    }
    return v;
}

/* The pins that an error turns off: PSFC's, by the trigger of each. */
static uint16_t in_safe_state(const g4mh_port_t *p, const uint16_t *r)
{
    uint16_t v = 0u;

    if (r[G4MH_PR_PSFC] == 0u || p->ecm == NULL) {
        return 0u;
    }
    for (unsigned n = 0u; n < G4MH_ECM_TRIGGERS; n++) {
        if (g4mh_ecm_trigger(p->ecm, n)) {
            const unsigned a = (n & 4u) != 0u ? 0u : 0xFFFFu;
            const unsigned e = (n & 2u) != 0u ? 0u : 0xFFFFu;
            const unsigned s = (n & 1u) != 0u ? 0u : 0xFFFFu;

            v = (uint16_t)(v | ((r[G4MH_PR_PSFTSAE] ^ a) &
                                (r[G4MH_PR_PSFTSE] ^ e) &
                                (r[G4MH_PR_PSFTS] ^ s)));
        }
    }
    return v & r[G4MH_PR_PSFC];
}

/* What a group's pins put into their registers' gates. */
typedef struct {
    uint16_t output; /* the output enable control block's                 */
    uint16_t input; /* the input enable control block's                  */
    uint16_t port; /* in port mode                                      */
    uint16_t alt; /* the level of the alternative output, before PINV  */
    emu_pin_state_t pin;
} gates_t;

static void work_out(const g4mh_port_t *p, unsigned g, gates_t *w)
{
    const uint16_t *const r = p->r[g];
    const uint16_t pins = k_group[g].pins;
    const uint16_t pmc = r[G4MH_PR_PMC];
    const uint16_t direct = pmc & r[G4MH_PR_PIPC];
    const uint16_t error = errorout_pins(r, g);
    const uint16_t safe = in_safe_state(p, r);
    const uint16_t pulled = safe & r[G4MH_PR_PEIODC] & k_group[g].errorin;
    const uint16_t drain = r[G4MH_PR_PODC];
    const uint16_t up = r[G4MH_PR_PODCE];
    unsigned data, enable, ours;

    /* A function that says which way its pin goes is one there is not. */
    w->output = (uint16_t)(~(r[G4MH_PR_PM] | direct) & pins);
    w->port = (uint16_t)~pmc;
    w->input = (uint16_t)((r[G4MH_PR_PBDC] & w->output) |
                          (~pmc & r[G4MH_PR_PM] & r[G4MH_PR_PIBC]) |
                          (pmc & ~direct & r[G4MH_PR_PM]) | direct);
    w->alt = (error != 0u && p->ecm != NULL && g4mh_ecm_errorout_c(p->ecm))
                 ? error
                 : 0u;

    data = (unsigned)((w->port & r[G4MH_PR_P]) | w->alt) ^ r[G4MH_PR_PINV];
    ours = w->output & (unsigned)(w->port | error);
    /* An open drain drives the one level and lets go for the other. */
    enable = ours & (~(unsigned)drain | ((up & data) | (~up & ~data)));
    data = (drain & up) | (~drain & data);

    w->pin.out = (uint16_t)(ours | pulled);
    w->pin.driven = (uint16_t)((enable & ~(unsigned)safe) | pulled);
    w->pin.level = (uint16_t)(data & ~(unsigned)safe & w->pin.driven);
    w->pin.up = (uint16_t)(r[G4MH_PR_PU] & ~r[G4MH_PR_PD] & ~w->output);
    w->pin.down = (uint16_t)(r[G4MH_PR_PD] & ~w->output);
}

/* PPRn (table 2.8): the pin where its input buffer is on, else what the
 * port or the function puts out. */
static uint16_t pins_read(const g4mh_port_t *p, unsigned g)
{
    const uint16_t *const r = p->r[g];
    gates_t w;
    uint16_t level;

    work_out(p, g, &w);
    level = (g < G4MH_PORT_BANKS) ? emu_pins_level(&p->pins, g) : w.pin.level;
    return (uint16_t)(((w.input & level) |
                       (~w.input & ((w.port & r[G4MH_PR_P]) | w.alt))) &
                      k_group[g].pins);
}

static void settle(g4mh_port_t *p, unsigned g)
{
    if (g < G4MH_PORT_BANKS) {
        gates_t w;

        work_out(p, g, &w);
        emu_pins_set(&p->pins, g, &w.pin);
    }
}

static void settle_all(g4mh_port_t *p)
{
    for (unsigned g = 0u; g < G4MH_PORT_BANKS; g++) {
        settle(p, g);
    }
}

/* What the pins take from the ECM, a bit each. */
static uint8_t ecm_is(const g4mh_port_t *p)
{
    unsigned v = 0u;

    if (p->ecm != NULL) {
        for (unsigned n = 0u; n < G4MH_ECM_TRIGGERS; n++) {
            v |= g4mh_ecm_trigger(p->ecm, n) ? 1u << n : 0u;
        }
        v |= g4mh_ecm_errorout_c(p->ecm) ? 1u << G4MH_ECM_TRIGGERS : 0u;
    }
    return (uint8_t)v;
}

/* The pins `which` of a register of group `g`. */
static void put(g4mh_port_t *p, unsigned g, unsigned reg, uint32_t val,
                uint32_t which)
{
    uint16_t *const r = &p->r[g][reg];

    which &= writable(g, reg);
    if (locked(p, g)) {
        which &= always_guarded(reg) ? 0u : ~(uint32_t)k_group[g].guarded;
    }
    *r = (uint16_t)((*r & ~which) | (val & which));
}

/* What a register reads out of reset, where the group has no say. */
static uint32_t reset_value(unsigned reg, bool jtag)
{
    switch (reg) {
    case G4MH_PR_PM:
    case SEEN_PMSR:
        return jtag ? 0x00FFu : 0xFFFFu;
    case G4MH_PR_PIBC:
    case G4MH_PR_PU:
    case SEEN_PPR:
        return jtag ? 0x0005u : 0u;
    default:
        return 0u;
    }
}

static uint32_t reg_read(const g4mh_port_t *p, unsigned g, unsigned reg,
                         bool jtag)
{
    if (g == ABSENT) {
        return reset_value(reg, jtag);
    }
    switch (reg) {
    case SEEN_PSR:
        return p->r[g][G4MH_PR_P];
    case SEEN_PMSR:
        return p->r[g][G4MH_PR_PM];
    case SEEN_PMCSR:
        return p->r[g][G4MH_PR_PMC];
    case SEEN_PPR:
        return pins_read(p, g);
    case SEEN_PNOT:
        return 0u;
    default:
        return p->r[g][reg];
    }
}

static void reg_write(g4mh_port_t *p, unsigned g, unsigned reg, uint32_t val)
{
    switch (reg) {
    case SEEN_PSR:
        put(p, g, G4MH_PR_P, val, val >> 16);
        break;
    case SEEN_PMSR:
        put(p, g, G4MH_PR_PM, val, val >> 16);
        break;
    case SEEN_PMCSR:
        put(p, g, G4MH_PR_PMC, val, val >> 16);
        break;
    case SEEN_PNOT:
        put(p, g, G4MH_PR_P, ~(uint32_t)p->r[g][G4MH_PR_P], val);
        break;
    case SEEN_PPR:
        return;
    default:
        put(p, g, reg, val, 0xFFFFu);
        break;
    }
    settle(p, g);
}

static uint32_t pcr_read(const g4mh_port_t *p, unsigned g, unsigned pin,
                         bool jtag)
{
    uint32_t v = 0u;

    for (unsigned i = 0u; i < PCR_BITS; i++) {
        if (((reg_read(p, g, k_pcr[i].reg, jtag) >> pin) & 1u) != 0u) {
            v |= k_pcr[i].bit;
        }
    }
    if (((reg_read(p, g, SEEN_PPR, jtag) >> pin) & 1u) != 0u) {
        v |= G4MH_PCR_PPR;
    }
    return v;
}

/* All of a pin at once, and all of it protected. */
static void pcr_write(g4mh_port_t *p, unsigned g, unsigned pin, uint32_t val)
{
    if (locked(p, g)) {
        return;
    }
    for (unsigned i = 0u; i < PCR_BITS; i++) {
        put(p, g, k_pcr[i].reg, (val & k_pcr[i].bit) != 0u ? 0xFFFFu : 0u,
            1u << pin);
    }
    settle(p, g);
}

/*
 * How the unit's own registers are accessed, 0 where there is none. The
 * LVDS controls are of six groups of buffers, of which a U2B6 has two.
 */
static uint32_t own_size(uint32_t off)
{
    switch (off) {
    case G4MH_PORT_PKCPROT:
    case G4MH_PORT_PWE:
    case G4MH_PORT_LVDSCTRLC - 8u: /* A */
    case G4MH_PORT_LVDSCTRLC - 4u: /* B */
    case G4MH_PORT_LVDSCTRLC:
    case G4MH_PORT_LVDSCTRLD:
    case G4MH_PORT_LVDSCTRLD + 4u: /* E */
    case G4MH_PORT_LVDSCTRLD + 8u: /* F */
        return 4u;
    case G4MH_PORT_PULVSEL5:
        return 2u;
    default:
        return 0u;
    }
}

static uint32_t own_read(const g4mh_port_t *p, uint32_t off)
{
    switch (off) {
    case G4MH_PORT_PKCPROT:
        return p->pwee ? 1u : 0u;
    case G4MH_PORT_PWE:
        return p->pwe;
    case G4MH_PORT_LVDSCTRLC:
        return p->lvds[0];
    case G4MH_PORT_LVDSCTRLD:
        return p->lvds[1];
    case G4MH_PORT_PULVSEL5:
        return p->pulvsel5;
    default:
        return 0u;
    }
}

static void own_write(g4mh_port_t *p, uint32_t off, uint32_t val)
{
    const bool lvds = (p->pwe & G4MH_PORT_PWE_LVDS) != 0u;

    if (off == G4MH_PORT_PKCPROT) {
        if ((val & ~1u) == G4MH_PORT_KEY) {
            p->pwee = (val & 1u) != 0u;
        }
    } else if (off == G4MH_PORT_PWE && p->pwee) {
        p->pwe = val & pwe_bits();
    } else if (off == G4MH_PORT_LVDSCTRLC && lvds) {
        p->lvds[0] = val & 0x0003001Bu;
    } else if (off == G4MH_PORT_LVDSCTRLD && lvds) {
        p->lvds[1] = val & 0x0001000Bu;
    } else if (off == G4MH_PORT_PULVSEL5) {
        p->pulvsel5 = (uint16_t)(val & 0x000Fu);
    }
}

/* Where an access lands. */
typedef struct {
    enum { AT_NOTHING, AT_REG, AT_PCR, AT_OWN } what;
    unsigned g;
    unsigned reg; /* or the pin */
    uint32_t size; /* that it has to be, 0 in the middle of one */
} place_t;

static place_t place(uint32_t off, bool jtag)
{
    const uint32_t word = off & ~3u;
    const uint32_t in = off & 3u;
    const uint32_t block = off & 0x6000u;
    const unsigned g = group_of((off & 0x1FFFu) / G4MH_PORT_GROUP, jtag);
    place_t at = {AT_NOTHING, g, 0u, 0u};

    if (!jtag && in < own_size(word)) {
        at.what = AT_OWN;
        at.size = in == 0u ? own_size(word) : 0u;
        return at;
    }
    if (g == NO_GROUP) {
        return at;
    }
    if (block == G4MH_PORT_PCR) {
        at.what = AT_PCR;
        at.reg = (off % G4MH_PORT_GROUP) / 4u;
        at.size = in == 0u ? 4u : 0u;
        return at;
    }
    for (unsigned i = 0u; i < REGS; i++) {
        if (k_reg[i].off == (block | (word % G4MH_PORT_GROUP))) {
            const unsigned reg = k_reg[i].reg;
            const uint32_t size =
                (reg == SEEN_PSR || reg == SEEN_PMSR || reg == SEEN_PMCSR) ? 4u
                : jtag                                                     ? 1u
                                                                           : 2u;

            if (in < size) {
                at.what = AT_REG;
                at.reg = reg;
                at.size = in == 0u ? size : 0u;
            }
            break;
        }
    }
    return at;
}

static emu_fault_t read_at(const g4mh_port_t *p, uint32_t off, uint32_t size,
                           uint32_t *out, bool jtag)
{
    const place_t at = place(off, jtag);

    *out = 0u;
    if (at.what == AT_NOTHING) {
        return EMU_FAULT_NONE;
    }
    if (size != at.size) {
        return EMU_FAULT_LOAD;
    }
    if (at.what == AT_OWN) {
        *out = own_read(p, off);
    } else if (at.what == AT_PCR) {
        *out = pcr_read(p, at.g, at.reg, jtag);
    } else {
        *out = reg_read(p, at.g, at.reg, jtag);
    }
    return EMU_FAULT_NONE;
}

static emu_fault_t write_at(g4mh_port_t *p, uint32_t off, uint32_t size,
                            uint32_t val, bool jtag)
{
    const place_t at = place(off, jtag);

    if (at.what == AT_NOTHING) {
        return EMU_FAULT_NONE;
    }
    if (size != at.size) {
        return EMU_FAULT_STORE;
    }
    if (at.what == AT_OWN) {
        own_write(p, off, val);
    } else if (at.g == ABSENT) {
        /* Not in this package: what a reset left stays. */
    } else if (at.what == AT_PCR) {
        pcr_write(p, at.g, at.reg, val);
    } else {
        reg_write(p, at.g, at.reg, val);
    }
    return EMU_FAULT_NONE;
}

void g4mh_port_init(g4mh_port_t *p, const struct g4mh_ecm *ecm)
{
    memset(p, 0, sizeof(*p));
    p->ecm = ecm;
    for (unsigned g = 0u; g < G4MH_PORT_BANKS; g++) {
        p->bank[g].name = k_group[g].name;
        p->bank[g].pins = k_group[g].pins;
    }
    p->pins.bank = p->bank;
    p->pins.count = G4MH_PORT_BANKS;
}

void g4mh_port_reset(g4mh_port_t *p)
{
    memset(p->r, 0, sizeof(p->r));
    p->pwe = 0u;
    p->pwee = false;
    p->lvds[0] = p->lvds[1] = 0u;
    p->pulvsel5 = 0u;
    for (unsigned g = 0u; g < G4MH_PORT_GROUPS; g++) {
        const bool jtag = k_group[g].kind == KIND_JTAG;

        if (k_group[g].kind == KIND_ANALOG) {
            continue;
        }
        p->r[g][G4MH_PR_PM] = (uint16_t)reset_value(G4MH_PR_PM, jtag);
        p->r[g][G4MH_PR_PIBC] = (uint16_t)reset_value(G4MH_PR_PIBC, jtag);
        p->r[g][G4MH_PR_PU] = (uint16_t)reset_value(G4MH_PR_PU, jtag);
        if (k_group[g].kind == KIND_RESETOUT) {
            /* "It will hold the low output until" software changes it. */
            p->r[g][G4MH_PR_PM] = 0xFFFEu;
            p->r[g][G4MH_PR_PDSC] = 1u;
            p->r[g][G4MH_PR_PUCC] = 1u;
        }
    }
    emu_pins_reset(&p->pins);
    p->ecm_was = ecm_is(p);
    settle_all(p);
}

void g4mh_port_ecm(g4mh_port_t *p)
{
    const uint8_t is = ecm_is(p);

    if (is != p->ecm_was) {
        p->ecm_was = is;
        settle_all(p);
    }
}

static emu_fault_t port_read(void *ctx, uint32_t off, uint32_t size,
                             uint32_t *out)
{
    return read_at((const g4mh_port_t *)ctx, off, size, out, false);
}

static emu_fault_t port_write(void *ctx, uint32_t off, uint32_t size,
                              uint32_t val)
{
    return write_at((g4mh_port_t *)ctx, off, size, val, false);
}

static emu_fault_t jport_read(void *ctx, uint32_t off, uint32_t size,
                              uint32_t *out)
{
    return read_at((const g4mh_port_t *)ctx, off, size, out, true);
}

static emu_fault_t jport_write(void *ctx, uint32_t off, uint32_t size,
                               uint32_t val)
{
    return write_at((g4mh_port_t *)ctx, off, size, val, true);
}

const emu_dev_ops_t g4mh_port_ops = {
    .read = port_read,
    .write = port_write,
    .tick = NULL,
};

const emu_dev_ops_t g4mh_jport_ops = {
    .read = jport_read,
    .write = jport_write,
    .tick = NULL,
};
