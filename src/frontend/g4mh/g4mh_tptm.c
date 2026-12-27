/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_tptm.c - TPTM, the time-protection timers. U2B manual section 3.7.
 *
 * One timer set per PE, and the set is the interesting part: two
 * interval timers (down-counting, reloaded from ILD, underflow raises
 * one shared interrupt), a free-run timer (up-counting, no interrupt),
 * and two up timers of four compare values each, whose interrupts are
 * one for each value and shared by the two. Each of the three groups has
 * its own divider off cpu_clk.
 *
 * Time comes from the same place the OSTM's does -- the platform says
 * what it is once per run slice -- which is why every divider carries
 * a remainder. A slice is thousands of ticks, so dropping the remainder
 * at each boundary would not be a rounding error, it would be a clock
 * running slow by a factor of the slice length.
 *
 * What is *not* here: the guard registers, and the signals that stop the
 * counters in debug mode, which need a debug mode.
 *
 * The interval interrupt goes to FEINT or EIINT31 depending on TPTMSEL,
 * which lives in the INTC because that is where the manual puts it
 * (section 6.3.15) and because the FE path is the INTC's to deliver.
 */

#include "g4mh/g4mh_intercpu.h"
#include "g4mh/g4mh_intc.h"

#include <string.h>

/*
 * UIEN and UCSTR put up timer 0's four bits at 3:0 and up timer 1's at
 * 11:8, so the bit for (timer m, compare i) is 8*m + i.
 */
#define U_BIT(m, i) (1u << (8u * (unsigned)(m) + (unsigned)(i)))
#define U_BITS 0x0F0Fu

void g4mh_tptm_init(g4mh_tptm_t *t)
{
    memset(t, 0, sizeof(*t));
}

void g4mh_tptm_bind(g4mh_tptm_t *t, unsigned pe, struct g4mh_intc *ic)
{
    if (pe < G4MH_PE_COUNT) {
        t->intc[pe] = ic;
    }
}

/* ------------------------------------------------------------------ */
/* The interrupts                                                      */
/* ------------------------------------------------------------------ */

/*
 * TPTM_IRQ[n], one for both interval timers: high for as long as a flag is
 * up that IIEN enables, whichever of the two came last -- "TPTM_IRQ[n] will
 * be asserted immediately after IIENm bit is set if IUSTRm holds 1".
 */
static void interval_line(g4mh_tptm_t *t, unsigned pe)
{
    const g4mh_tptm_pe_t *const p = &t->pe[pe];

    if (t->intc[pe] != NULL) {
        g4mh_intc_tptm(t->intc[pe], pe, (p->iustr & p->iien) != 0u);
    }
}

/* INTTPTMUn[i] for each bit of `values`. */
static void up_raise(g4mh_tptm_t *t, unsigned pe, uint32_t values)
{
    for (unsigned i = 0; i < G4MH_TPTM_COMPARES && t->intc[pe] != NULL; i++) {
        if (((values >> i) & 1u) != 0u) {
            g4mh_intc_raise(t->intc[pe], g4mh_tptm_channel(pe, i));
        }
    }
}

/* The compare values that a set of bits laid out as UIEN's is about. */
static uint32_t values_of(uint32_t bits)
{
    return (bits | bits >> 8) & 0xFu;
}

/*
 * With UICFG set INTTPTMUn[i] is a level (table 3.205), high while either
 * timer's flag for value i is up and enabled, and the controller takes its
 * edge: another match while it is high is no other interrupt.
 */
static void up_lines(g4mh_tptm_t *t, unsigned pe)
{
    g4mh_tptm_pe_t *const p = &t->pe[pe];
    const uint32_t high =
        (p->uicfg != 0u) ? values_of((uint32_t)p->uien & p->ucstr) : 0u;

    up_raise(t, pe, high & ~(uint32_t)p->uline);
    p->uline = (uint8_t)high;
}

/* `hit` is what has just matched. Without UICFG each match is a pulse. */
static void matched(g4mh_tptm_t *t, unsigned pe, uint32_t hit)
{
    g4mh_tptm_pe_t *const p = &t->pe[pe];

    p->ucstr |= (uint16_t)hit;
    if (p->uicfg == 0u) {
        up_raise(t, pe, values_of(hit & p->uien));
    }
    up_lines(t, pe);
}

/* ------------------------------------------------------------------ */
/* Time                                                                */
/* ------------------------------------------------------------------ */

/*
 * How many counter steps `ticks` of cpu_clk buys at divider `div`,
 * carrying the remainder in *acc.
 *
 * count_clock = cpu_clk / (div + 1), so div 0 is every tick.
 */
static uint32_t steps(uint32_t ticks, uint8_t div, uint32_t *acc)
{
    const uint32_t period = (uint32_t)div + 1u;
    const uint64_t total = (uint64_t)*acc + ticks;

    *acc = (uint32_t)(total % period);
    return (uint32_t)(total / period);
}

static void tptm_advance_pe(g4mh_tptm_t *t, unsigned pe, uint32_t ticks)
{
    g4mh_tptm_pe_t *p = &t->pe[pe];

    /* ---- interval timers: down, reload, underflow ------------------ */
    if (p->irun != 0u) {
        const uint32_t n = steps(ticks, p->idiv, &p->iacc);

        for (unsigned m = 0; m < G4MH_TPTM_INTERVALS; m++) {
            if (((p->irun >> m) & 1u) == 0u) {
                continue;
            }
            /*
             * A period is ILD + 1 counts, because the underflow is the
             * step *from* zero rather than the arrival at it (figure
             * 3.59). Modelled by counting down through zero and
             * reloading, which also gets a long slice right: several
             * periods can elapse inside one call, and the flag is a flag
             * rather than a count, so it is set once either way.
             */
            if (n > p->icnt[m]) {
                const uint64_t period = (uint64_t)p->ild[m] + 1u;
                const uint32_t left = n - p->icnt[m] - 1u;

                p->iustr |= (uint8_t)(1u << m);
                p->icnt[m] = p->ild[m] - (uint32_t)(left % period);
            } else {
                p->icnt[m] -= n;
            }
        }
        interval_line(t, pe);
    }

    /* ---- free-run timer: up, wrapping, no interrupt ---------------- */
    if (p->frun != 0u) {
        p->fcnt += steps(ticks, p->fdiv, &p->facc);
    }

    /* ---- up timers: up, four compare values each ------------------- */
    if (p->urun != 0u) {
        const uint32_t n = steps(ticks, p->udiv, &p->uacc);
        uint32_t hit = 0u;

        for (unsigned m = 0; m < G4MH_TPTM_UPTIMERS; m++) {
            if (((p->urun >> m) & 1u) == 0u) {
                continue;
            }
            /*
             * The counter passes the value somewhere inside this slice,
             * so the test is on the distance and not on equality -- and
             * a distance survives the counter's wrap.
             */
            for (unsigned i = 0; i < G4MH_TPTM_COMPARES; i++) {
                if (p->ucmp[m][i] - p->ucnt[m] - 1u < n) {
                    hit |= U_BIT(m, i);
                }
            }
            p->ucnt[m] += n;
        }
        matched(t, pe, hit);
    }
}

bool g4mh_tptm_counts(const g4mh_tptm_t *t)
{
    unsigned run = 0u;

    for (unsigned pe = 0; pe < G4MH_PE_COUNT; pe++) {
        run |= (unsigned)t->pe[pe].irun | t->pe[pe].urun;
    }
    return run != 0u;
}

/*
 * In steps of 32 bits, which is ten seconds of a 400 MHz clock: the up
 * timers' comparison is of an interval that wraps at most once.
 */
void g4mh_tptm_set_time(g4mh_tptm_t *t, uint64_t now)
{
    while (t->now < now) {
        const uint64_t left = now - t->now;
        const uint32_t ticks =
            (left > UINT32_MAX) ? UINT32_MAX : (uint32_t)left;

        for (unsigned pe = 0; pe < G4MH_PE_COUNT; pe++) {
            tptm_advance_pe(t, pe, ticks);
        }
        t->now += ticks;
    }
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

/*
 * What starts, restarts and stops: of up timer m by PEn's own registers or
 * by the two channels that reach every PE's, as UTRG says. A restart goes
 * on from where the counter was stopped, the divider's phase with it
 * (figure 3.58); a start of a group that has all stopped is a full period
 * from its first count (figure 3.56).
 */
#define G4MH_TPTM_OWN 2u /* PEn's own registers, beside channels 0 and 1 */

static void up_command(g4mh_tptm_t *t, unsigned pe, unsigned by, uint32_t r,
                       uint32_t which)
{
    g4mh_tptm_pe_t *const p = &t->pe[pe];
    uint32_t hit = 0u;

    for (unsigned m = 0; m < G4MH_TPTM_UPTIMERS; m++) {
        const uint32_t trg = (uint32_t)p->utrg >> (8u * m); /* EN, CH */
        const unsigned takes =
            ((trg & 0x80u) != 0u) ? (trg & 1u) : G4MH_TPTM_OWN;
        const uint8_t bit = (uint8_t)(1u << m);

        if ((which & bit) == 0u || by != takes) {
            continue;
        }
        if (r == G4MH_TPTM_USTP) {
            p->urun &= (uint8_t)~bit;
            continue;
        }
        if (r == G4MH_TPTM_URUN) {
            if (p->urun == 0u) {
                p->uacc = 0u;
            }
            p->ucnt[m] = 0u;
            for (unsigned i = 0; i < G4MH_TPTM_COMPARES; i++) {
                hit |= (p->ucmp[m][i] == 0u) ? U_BIT(m, i) : 0u;
            }
        }
        p->urun |= bit;
    }
    matched(t, pe, hit);
}

static void interval_command(g4mh_tptm_pe_t *p, uint32_t r, uint32_t which)
{
    if (r == G4MH_TPTM_ISTP) {
        p->irun &= (uint8_t)~which;
        return;
    }
    if (r == G4MH_TPTM_IRUN) {
        if (p->irun == 0u && (which & 3u) != 0u) {
            p->iacc = 0u;
        }
        for (unsigned m = 0; m < G4MH_TPTM_INTERVALS; m++) {
            if (((which >> m) & 1u) != 0u) {
                p->icnt[m] = p->ild[m];
            }
        }
    }
    p->irun |= (uint8_t)(which & 3u);
}

static void free_command(g4mh_tptm_pe_t *p, uint32_t r)
{
    if (r == G4MH_TPTM_FRUN) {
        if (p->frun == 0u) {
            p->facc = 0u;
        }
        p->fcnt = 0u;
    }
    p->frun = (r != G4MH_TPTM_FSTP) ? 1u : 0u;
}

/* The counters and what they are loaded with and compared to, or NULL. */
static uint32_t *word_at(g4mh_tptm_pe_t *p, uint32_t r)
{
    switch (r) {
    case G4MH_TPTM_ICNT0:
        return &p->icnt[0];
    case G4MH_TPTM_ILD0:
        return &p->ild[0];
    case G4MH_TPTM_ICNT1:
        return &p->icnt[1];
    case G4MH_TPTM_ILD1:
        return &p->ild[1];
    case G4MH_TPTM_FCNT:
        return &p->fcnt;
    case G4MH_TPTM_UCNT0:
        return &p->ucnt[0];
    case G4MH_TPTM_UCNT1:
        return &p->ucnt[1];
    default:
        break;
    }
    for (unsigned i = 0; i < G4MH_TPTM_COMPARES; i++) {
        if (r == G4MH_TPTM_UCMP0(i)) {
            return &p->ucmp[0][i];
        }
        if (r == G4MH_TPTM_UCMP1(i)) {
            return &p->ucmp[1][i];
        }
    }
    return NULL;
}

static uint32_t control_read(const g4mh_tptm_pe_t *p, uint32_t r)
{
    switch (r) {
    case G4MH_TPTM_ISTR:
        return p->irun;
    case G4MH_TPTM_IIEN:
        return p->iien;
    case G4MH_TPTM_IUSTR:
        return p->iustr;
    case G4MH_TPTM_IDIV:
        return p->idiv;
    case G4MH_TPTM_FSTR:
        return p->frun;
    case G4MH_TPTM_FDIV:
        return p->fdiv;
    case G4MH_TPTM_USTR:
        return p->urun;
    case G4MH_TPTM_UIEN:
        return p->uien;
    case G4MH_TPTM_UCSTR:
        return p->ucstr;
    case G4MH_TPTM_UDIV:
        return p->udiv;
    case G4MH_TPTM_UTRG:
        return p->utrg;
    case G4MH_TPTM_UICFG:
        return p->uicfg;
    default:
        return 0u; /* the commands, "always read as 0", and the holes */
    }
}

/*
 * `val` where `mask` says it was written: each of these can be written by
 * the byte, and U1's flags are cleared by CLR1 in the second one.
 */
static void control_write(g4mh_tptm_t *t, unsigned pe, uint32_t r,
                          uint32_t mask, uint32_t val)
{
    g4mh_tptm_pe_t *const p = &t->pe[pe];
    const uint32_t kept = control_read(p, r) & ~mask;
    const uint32_t now = kept | (val & mask);

    switch (r) {
    case G4MH_TPTM_IRUN:
    case G4MH_TPTM_IRRUN:
    case G4MH_TPTM_ISTP:
        interval_command(p, r, now);
        break;
    case G4MH_TPTM_IIEN:
        p->iien = (uint8_t)(now & 3u);
        interval_line(t, pe);
        break;
    case G4MH_TPTM_IUSTR: /* 0 clears; "writing 1 to the bit is ignored" */
        p->iustr &= (uint8_t)now;
        interval_line(t, pe);
        break;
    case G4MH_TPTM_IDIV:
        p->idiv = (uint8_t)now;
        p->iacc = 0u;
        break;

    case G4MH_TPTM_FRUN:
    case G4MH_TPTM_FRRUN:
    case G4MH_TPTM_FSTP:
        if ((now & 1u) != 0u) {
            free_command(p, r);
        }
        break;
    case G4MH_TPTM_FDIV:
        p->fdiv = (uint8_t)now;
        p->facc = 0u;
        break;

    case G4MH_TPTM_URUN:
    case G4MH_TPTM_URRUN:
    case G4MH_TPTM_USTP:
        up_command(t, pe, G4MH_TPTM_OWN, r, now);
        break;
    case G4MH_TPTM_UIEN:
        p->uien = (uint16_t)(now & U_BITS);
        up_lines(t, pe);
        break;
    case G4MH_TPTM_UCSTR:
        p->ucstr &= (uint16_t)now;
        up_lines(t, pe);
        break;
    case G4MH_TPTM_UDIV:
        p->udiv = (uint8_t)now;
        p->uacc = 0u;
        break;
    case G4MH_TPTM_UTRG:
        p->utrg = (uint16_t)(now & 0x8181u);
        break;
    case G4MH_TPTM_UICFG:
        p->uicfg = (uint8_t)(now & 1u);
        up_lines(t, pe);
        break;
    default:
        break;
    }
}

/*
 * The self block is the first and PEn's the n + 1st, each of 100H; those of
 * the two global channels are the ninth and the tenth, with an up timer's
 * three commands in them and bit 0 for every timer that UTRG gives them.
 */
#define FIRST_GLOBAL 9u
#define COUNTERS 0x80u /* from here on "in 32-bit units" */

static emu_fault_t tptm_read(void *ctx, uint32_t off, uint32_t size,
                             uint32_t *out)
{
    const g4mh_intercpu_port_t *port = (const g4mh_intercpu_port_t *)ctx;
    g4mh_tptm_t *t = (g4mh_tptm_t *)port->state;
    const uint32_t block = off / G4MH_TPTM_BLOCK;
    const uint32_t pe = (block == 0u) ? port->pe : block - 1u;
    const uint32_t r = off % G4MH_TPTM_BLOCK;
    const uint32_t *word;

    *out = 0u;
    if (r >= COUNTERS && size != 4u) {
        return EMU_FAULT_LOAD;
    }
    if (pe >= G4MH_PE_COUNT) {
        return EMU_FAULT_NONE;
    }
    word = word_at(&t->pe[pe], r);
    *out = (word != NULL)
               ? *word
               : control_read(&t->pe[pe], r & ~3u) >> (8u * (r & 3u));
    if (size < 4u) {
        *out &= (1u << (8u * size)) - 1u;
    }
    return EMU_FAULT_NONE;
}

static emu_fault_t tptm_write(void *ctx, uint32_t off, uint32_t size,
                              uint32_t val)
{
    const g4mh_intercpu_port_t *port = (const g4mh_intercpu_port_t *)ctx;
    g4mh_tptm_t *t = (g4mh_tptm_t *)port->state;
    const uint32_t block = off / G4MH_TPTM_BLOCK;
    const uint32_t pe = (block == 0u) ? port->pe : block - 1u;
    const uint32_t r = off % G4MH_TPTM_BLOCK;
    const uint32_t lane = 8u * (r & 3u);
    const uint32_t mask =
        ((size < 4u) ? (1u << (8u * size)) - 1u : 0xFFFFFFFFu) << lane;

    if (r >= COUNTERS && size != 4u) {
        return EMU_FAULT_STORE;
    }
    if (pe < G4MH_PE_COUNT) {
        uint32_t *const word = word_at(&t->pe[pe], r);

        if (word != NULL) {
            *word = val;
        } else {
            control_write(t, pe, r & ~3u, mask, val << lane);
        }
        return EMU_FAULT_NONE;
    }
    if ((block == FIRST_GLOBAL || block == FIRST_GLOBAL + 1u) &&
        (r == G4MH_TPTM_URUN || r == G4MH_TPTM_URRUN || r == G4MH_TPTM_USTP) &&
        (val & 1u) != 0u) {
        for (unsigned n = 0; n < G4MH_PE_COUNT; n++) {
            up_command(t, n, block - FIRST_GLOBAL, r, 3u);
        }
    }
    return EMU_FAULT_NONE;
}

const emu_dev_ops_t g4mh_tptm_ops = {
    .read = tptm_read,
    .write = tptm_write,
};
