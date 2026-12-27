/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_ecm.c - the Error Control Module: see g4mh_ecm.h.
 *
 * What an error does is decided once, when it occurs (occur). The error
 * output and the triggers are not decided then but held: each is at its
 * error level while a flag that is not masked is set, and stays there
 * when the flag goes until software clears it (settle).
 */

#include "g4mh/g4mh_ecm.h"
#include "g4mh/g4mh_cpu.h"
#include "g4mh/g4mh_intc.h"
#include "g4mh/g4mh_ostm.h"

#include <stddef.h>

/*
 * Table 56.11 for the U2B6: the errors there are, 144 of them, that can
 * interrupt. The table's other columns are this one but for a few, which
 * the functions below have; numbers 0 and 2 to 5 are flags and no more.
 */
static const uint32_t k_errors[G4MH_ECM_WORDS] = {
    0x7F100000u, 0x7403FFD1u, 0x0003FFFFu, 0x03FFFFFFu, 0x8000C3FFu,
    0xFFC00F07u, 0x0000F907u, 0x8003173Bu, 0x8003173Fu, 0x8003171Cu,
};

/* 11, 33 and 34 drive the output and can be made by software; no core is
 * told of them, nor the ports: their trigger is the PIC's Hi-Z control
 * alone (the table's note 1), which goes with the output. */
static uint32_t silent(unsigned j)
{
    return j == 0u ? 1u << G4MH_ECM_ERR_DELAY : j == 1u ? 6u : 0u;
}

/* An access error of a core's own, the last of its word, is not brought
 * out to the pin or to a trigger. */
static uint32_t brought_out(unsigned j)
{
    return k_errors[j] & (j >= 7u ? 0x7FFFFFFFu : 0xFFFFFFFFu);
}

static uint32_t drives_output(unsigned j)
{
    return brought_out(j) | silent(j) |
           (j == 0u ? 1u << G4MH_ECM_ERR_ESET : 0u);
}

static uint32_t can_reset(unsigned j)
{
    return k_errors[j] | (j == 0u ? silent(0u) : 0u);
}

/* The clock monitors' start no delay timer: 71 to 79, and each core's. */
static uint32_t can_delay(unsigned j)
{
    const uint32_t clocks = j == 2u ? 0xFF80u : j == 7u || j == 8u ? 0x20u : 0u;

    return k_errors[j] & ~clocks;
}

static void occur(g4mh_ecm_t *e, unsigned number, unsigned halves);

/*
 * What follows from the flags and the masks as they stand, after anything
 * that changes one: an output or a trigger that a flag now holds, and the
 * comparison of the two halves.
 */
static void settle(g4mh_ecm_t *e)
{
    bool differ;
    unsigned missing = 0u;

    for (unsigned m = 0u; m < 2u; m++) {
        g4mh_ecm_half_t *const h = &e->half[m];

        for (unsigned j = 0u; j < G4MH_ECM_WORDS; j++) {
            if (!h->out && (h->sse[j] & drives_output(j) & ~e->emk[j]) != 0u) {
                h->out = true;
                e->out_at = e->now;
            }
            for (unsigned n = 0u; n < G4MH_ECM_TRIGGERS; n++) {
                if (!h->trig[n] &&
                    (h->sse[j] & brought_out(j) & ~e->etmk[n][j]) != 0u) {
                    h->trig[n] = true;
                    e->trig_at[n] = e->now;
                }
            }
        }
    }

    differ = e->half[0].out != e->half[1].out;
    for (unsigned n = 0u; n < G4MH_ECM_TRIGGERS; n++) {
        differ = differ || e->half[0].trig[n] != e->half[1].trig[n];
    }
    if (!differ) {
        return;
    }
    for (unsigned m = 0u; m < 2u; m++) {
        if ((e->half[m].sse[0] & (1u << G4MH_ECM_ERR_COMPARE)) == 0u) {
            missing |= 1u << m;
        }
    }
    occur(e, G4MH_ECM_ERR_COMPARE, missing);
}

static void delay_start(g4mh_ecm_t *e)
{
    if (!e->delay) { /* "counting by the timer continues" */
        e->delay = true;
        e->delay_done = false;
        e->delay_at = e->now;
    }
}

static void update(g4mh_ecm_t *e)
{
    if (e->delay && !e->delay_done && e->now - e->delay_at >= e->dtmcmp) {
        e->delay_done = true;
        occur(e, G4MH_ECM_ERR_DELAY, 3u);
    }
}

/* Tell the cores that INCFG names. True if any was. */
static bool interrupt(g4mh_ecm_t *e, unsigned number)
{
    const unsigned j = number / 32u;
    const uint32_t bit = 1u << (number % 32u);
    bool told = false;

    for (unsigned i = 0u; i < G4MH_ECM_PES; i++) {
        if ((k_errors[j] & e->incfg[i][j] & bit) == 0u) {
            continue;
        }
        told = true;
        if (e->pe[i] == NULL) {
            continue; /* a core that this build has not */
        }
        if ((e->iscfg[j] & bit) != 0u) {
            g4mh_intc_raise_fe(e->pe[i], G4MH_FEINT_ECM);
        } else {
            /* A core's own lock step has a channel, the others' has not. */
            g4mh_intc_raise(e->pe[i], number == G4MH_ECM_ERR_DCLS(i)
                                          ? G4MH_ECM_DCLS_CHANNEL
                                          : G4MH_ECM_CHANNEL);
        }
    }
    return told;
}

/*
 * An error, to the halves given: bit 0 the master, bit 1 the checker. It
 * does what it is configured to each time it occurs, its flag clear or
 * not; the manual has the interrupt as a pulse when the flag "is set".
 */
static void occur(g4mh_ecm_t *e, unsigned number, unsigned halves)
{
    const unsigned j = number / 32u;
    const uint32_t bit = 1u << (number % 32u);
    bool told;

    if (number == G4MH_ECM_ERR_COMPARE) {
        halves &= (e->pem & G4MH_ECM_PEM_MSKM) != 0u ? 2u : 3u;
        halves &= (e->pem & G4MH_ECM_PEM_MSKC) != 0u ? 1u : 3u;
    }
    if (halves == 0u) {
        return;
    }
    for (unsigned m = 0u; m < 2u; m++) {
        if (((halves >> m) & 1u) != 0u) {
            e->half[m].sse[j] |= bit;
        }
    }
    /* The time a clear has to wait begins again with each error. */
    if ((drives_output(j) & ~e->emk[j] & bit) != 0u) {
        e->out_at = e->now;
    }
    for (unsigned n = 0u; n < G4MH_ECM_TRIGGERS; n++) {
        if ((brought_out(j) & ~e->etmk[n][j] & bit) != 0u) {
            e->trig_at[n] = e->now;
        }
    }
    settle(e);

    told = interrupt(e, number);
    if (told && (can_delay(j) & e->dtmcfg[j] & bit) != 0u) {
        delay_start(e);
        update(e);
    }
    if ((can_reset(j) & e->ircfg[j] & bit) != 0u && e->reset != NULL) {
        e->reset(e->reset_ctx, number);
    }
}

void g4mh_ecm_init(g4mh_ecm_t *e, const struct g4mh_ostm *ostm0,
                   g4mh_ecm_reset_fn reset, void *reset_ctx)
{
    *e = (g4mh_ecm_t){
        .ostm0 = ostm0,
        .reset = reset,
        .reset_ctx = reset_ctx,
    };
    /* WDTB0's error alone is an internal reset (56.3.10, note 1). */
    e->ircfg[7] = 1u << (G4MH_ECM_ERR_WDTB(0u) % 32u);
    for (unsigned n = 0u; n < G4MH_ECM_TRIGGERS; n++) {
        for (unsigned j = 0u; j < G4MH_ECM_WORDS; j++) {
            e->etmk[n][j] = 0xFFFFFFFFu;
        }
    }
    /* "After reset release, the ERROROUT_M pin outputs the low (error)
     * level", for software to clear. */
    e->half[0].out = true;
    e->half[1].out = true;
}

void g4mh_ecm_attach(g4mh_ecm_t *e, unsigned pe, struct g4mh_intc *intc)
{
    if (pe < G4MH_ECM_PES) {
        e->pe[pe] = intc;
    }
}

void g4mh_ecm_tell(g4mh_ecm_t *e, g4mh_ecm_told_fn told, void *ctx)
{
    e->told = told;
    e->told_ctx = ctx;
}

static void tell(const g4mh_ecm_t *e)
{
    if (e->told != NULL) {
        e->told(e->told_ctx);
    }
}

bool g4mh_ecm_trigger(const g4mh_ecm_t *e, unsigned n)
{
    return n < G4MH_ECM_TRIGGERS && (e->half[0].trig[n] || e->half[1].trig[n]);
}

void g4mh_ecm_error(g4mh_ecm_t *e, unsigned number)
{
    const unsigned j = number / 32u;

    if (j < G4MH_ECM_WORDS &&
        ((k_errors[j] | silent(j)) & (1u << (number % 32u))) != 0u) {
        emu_lock(&g4mh_sys_lock);
        occur(e, number, 3u);
        tell(e);
        emu_unlock(&g4mh_sys_lock);
    }
}

void g4mh_ecm_set_time(g4mh_ecm_t *e, uint64_t now)
{
    emu_lock(&g4mh_sys_lock);
    e->now = now;
    update(e);
    emu_unlock(&g4mh_sys_lock);
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

/* The error word of an array of them at `base`, or G4MH_ECM_WORDS. */
static unsigned word_of(uint32_t off, uint32_t base)
{
    const uint32_t j = (off - base) / 4u;

    return off >= base && j < G4MH_ECM_WORDS ? j : G4MH_ECM_WORDS;
}

/*
 * The registers that are a word read back as it was written: which one, and
 * the bits of it that can be written. NULL for the others.
 */
static uint32_t *stored(g4mh_ecm_t *e, uint32_t off, uint32_t *writable)
{
    unsigned j;

    *writable = 0xFFFFFFFFu;
    j = word_of(off, G4MH_ECM_ISCFG(0u));
    if (j < G4MH_ECM_WORDS) {
        return &e->iscfg[j];
    }
    for (unsigned i = 0u; i < G4MH_ECM_PES; i++) {
        j = word_of(off, G4MH_ECM_INCFG(i, 0u));
        if (j < G4MH_ECM_WORDS) {
            return &e->incfg[i][j];
        }
    }
    j = word_of(off, G4MH_ECM_IRCFG(0u));
    if (j < G4MH_ECM_WORDS) {
        return &e->ircfg[j];
    }
    j = word_of(off, G4MH_ECM_EMK(0u));
    if (j < G4MH_ECM_WORDS) {
        *writable = j == 0u ? 0xFFF00800u : 0xFFFFFFFFu;
        return &e->emk[j];
    }
    for (unsigned n = 0u; n < G4MH_ECM_TRIGGERS; n++) {
        j = word_of(off, G4MH_ECM_ETMK(n, 0u));
        if (j < G4MH_ECM_WORDS) {
            *writable = j == 0u ? 0xFFF00000u : 0xFFFFFFFFu;
            return &e->etmk[n][j];
        }
    }
    j = word_of(off, G4MH_ECM_DTMCFG(0u));
    if (j < G4MH_ECM_WORDS) {
        return &e->dtmcfg[j];
    }
    if (off == G4MH_ECM_DTMCMP) {
        *writable = 0x00FFFFFFu; /* CMPW: a write is done at once here */
        return &e->dtmcmp;
    }
    *writable = 0x80FFFFFFu;
    if (off == G4MH_ECM_EOCCFG) {
        return &e->eoccfg;
    }
    for (unsigned n = 0u; n < G4MH_ECM_TRIGGERS; n++) {
        if (off == G4MH_ECM_ETCCFG(n)) {
            return &e->etccfg[n];
        }
    }
    if (off == G4MH_ECM_PEM) {
        *writable = G4MH_ECM_PEM_MSKM | G4MH_ECM_PEM_MSKC;
        return &e->pem;
    }
    return NULL;
}

/* A half's error output: low while there is an error, else high, or in the
 * dynamic mode OSTM0's wave. */
static bool pin(const g4mh_ecm_t *e, unsigned half)
{
    if (e->half[half].out) {
        return false;
    }
    return !e->dynamic || e->ostm0 == NULL || e->ostm0->to != 0u;
}

bool g4mh_ecm_errorout_c(const g4mh_ecm_t *e)
{
    return pin(e, 1u);
}

static uint32_t half_read(const g4mh_ecm_t *e, const g4mh_ecm_half_t *h,
                          uint32_t off)
{
    const unsigned j = word_of(off, G4MH_ECM_ESSTR(0u));

    if (j == G4MH_ECM_WORDS) {
        return 0u; /* the triggers "always read as 0000 0000H" */
    }
    /* ERROROUT_M's level, which bit 0 of either half's first word reads. */
    return h->sse[j] | (j == 0u && pin(e, 0u) ? 1u : 0u);
}

/* Is a clear still held off: `cfg` its register, `at` the last error? */
static bool held_off(const g4mh_ecm_t *e, uint32_t cfg, uint64_t at)
{
    return (cfg >> 31) != 0u && e->now - at < (cfg & 0x00FFFFFFu);
}

static void half_write(g4mh_ecm_t *e, g4mh_ecm_half_t *h, uint32_t off,
                       uint32_t val)
{
    if ((val & 1u) == 0u) {
        return;
    }
    if (off == G4MH_ECM_ESET) {
        h->sse[0] |= 1u << G4MH_ECM_ERR_ESET;
        e->out_at = e->now;
    } else if (off == G4MH_ECM_ECLR) {
        if (!held_off(e, e->eoccfg, e->out_at)) {
            h->out = false; /* and set again below by a flag still up */
        }
    }
    for (unsigned n = 0u; n < G4MH_ECM_TRIGGERS; n++) {
        if (off == G4MH_ECM_ESETN(n)) {
            h->sse[0] |= 1u << (G4MH_ECM_ERR_ESET + 1u + n);
            h->trig[n] = true;
            e->trig_at[n] = e->now;
        } else if (off == G4MH_ECM_ECLRN(n) &&
                   !held_off(e, e->etccfg[n], e->trig_at[n])) {
            h->trig[n] = false;
        }
    }
    settle(e);
}

static emu_fault_t ecm_read(void *ctx, uint32_t off, uint32_t size,
                            uint32_t *out)
{
    g4mh_ecm_t *const e = (g4mh_ecm_t *)ctx;
    uint32_t writable;
    const uint32_t *reg;

    if (size != 4u) {
        return EMU_FAULT_LOAD;
    }
    if (off >= G4MH_ECMM) {
        *out = half_read(e, &e->half[off >= G4MH_ECMC], off & 0xFFFu);
        return EMU_FAULT_NONE;
    }
    reg = stored(e, off, &writable);
    if (reg != NULL) {
        *out = *reg;
        return EMU_FAULT_NONE;
    }
    switch (off) {
    case G4MH_ECM_EPCFG:
        *out = e->dynamic ? 1u : 0u;
        break;
    case G4MH_ECM_KCPROT:
        *out = e->kce ? 1u : 0u;
        break;
    case G4MH_ECM_DTMCTL:
        *out = e->delay ? G4MH_ECM_DTMSTA | G4MH_ECM_DTMSTACNTCLK : 0u;
        break;
    case G4MH_ECM_DTMR:
        *out = e->delay ? (uint32_t)(e->now - e->delay_at) & 0x00FFFFFFu : 0u;
        break;
    default:
        *out = 0u;
        break;
    }
    return EMU_FAULT_NONE;
}

static void common_write(g4mh_ecm_t *e, uint32_t off, uint32_t val)
{
    uint32_t writable;
    uint32_t *const reg = stored(e, off, &writable);
    unsigned j;

    if (reg != NULL) {
        *reg = (*reg & ~writable) | (val & writable);
        settle(e); /* a mask may have let a flag through */
        return;
    }
    j = word_of(off, G4MH_ECM_ESSTC(0u));
    if (j < G4MH_ECM_WORDS) {
        e->half[0].sse[j] &= ~val;
        e->half[1].sse[j] &= ~val;
        settle(e); /* two halves that still differ say so again */
        return;
    }
    j = word_of(off, G4MH_ECM_PE(0u));
    if (j < G4MH_ECM_WORDS) {
        for (unsigned b = 0u; b < 32u; b++) {
            if ((val >> b & 1u) != 0u) {
                g4mh_ecm_error(e, 32u * j + b);
            }
        }
        return;
    }
    if (off == G4MH_ECM_EPCFG) {
        e->dynamic = (val & 1u) != 0u;
    } else if (off == G4MH_ECM_DTMCTL) {
        if ((val & (G4MH_ECM_DTMSTP | G4MH_ECM_DTMSTA)) == G4MH_ECM_DTMSTA) {
            delay_start(e);
            update(e);
        } else {
            e->delay = false;
        }
    }
}

static emu_fault_t ecm_write(void *ctx, uint32_t off, uint32_t size,
                             uint32_t val)
{
    g4mh_ecm_t *const e = (g4mh_ecm_t *)ctx;

    if (size != 4u) {
        return EMU_FAULT_STORE;
    }
    if (off == G4MH_ECM_KCPROT) {
        if ((val & ~1u) == G4MH_ECM_KEY) {
            e->kce = (val & 1u) != 0u;
        }
    } else if (!e->kce && off != G4MH_ECM_PEM) {
        /* Protected (56.3.14): not written. */
    } else if (off >= G4MH_ECMM) {
        half_write(e, &e->half[off >= G4MH_ECMC], off & 0xFFFu, val);
    } else {
        common_write(e, off, val);
    }
    tell(e);
    return EMU_FAULT_NONE;
}

const emu_dev_ops_t g4mh_ecm_ops = {
    .read = ecm_read,
    .write = ecm_write,
    .tick = NULL,
};
