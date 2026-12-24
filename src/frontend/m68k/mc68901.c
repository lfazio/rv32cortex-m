/* SPDX-License-Identifier: Apache-2.0 */
/*
 * mc68901.c - the MC68901 multi-function peripheral (mc68901.h).
 *
 * What it does not do, and keeps only as register bits: the serial port's
 * synchronous format, its break, parity as a check and auto-turnaround;
 * and the timer outputs go to one place, timer D's to the serial clock,
 * which is how the ST wires them.
 */

#include "m68k/mc68901.h"

#include <string.h>

enum { TA, TB, TC, TD };

static const uint8_t k_timer_channel[4] = {MC68901_CH_TA, MC68901_CH_TB, MC68901_CH_TC,
                                           MC68901_CH_TD};

/* ------------------------------------------------------------------ */
/* Interrupts                                                          */
/* ------------------------------------------------------------------ */

/* The channel that is asking, or -1: the highest that is pending and not
 * masked, unless one as high is in service. In-service bits are only ever
 * set with S. */
static int asking(const mc68901_t *m)
{
    const uint32_t want = (uint32_t)m->ipr & m->imr;
    int ch;

    if (want == 0u) {
        return -1;
    }
    ch = 31 - __builtin_clz(want);
    return ((uint32_t)m->isr >> ch) != 0u ? -1 : ch;
}

static void settle(mc68901_t *m)
{
    const bool on = asking(m) >= 0;

    if (on != m->irq_on) {
        m->irq_on = on;
        m->irq(m->ctx, on);
    }
}

/* Something happened on a channel: remembered only if it is enabled. */
static void raise_channel(mc68901_t *m, uint32_t ch)
{
    m->ipr |= (uint16_t)(m->ier & (1u << ch));
}

uint32_t mc68901_iack(mc68901_t *m)
{
    int ch;

    mc68901_run(m);
    ch = asking(m);
    if (ch < 0) {
        return MC68901_SPURIOUS;
    }
    m->ipr &= (uint16_t)~(1u << ch);
    if ((m->vr & MC68901_VR_S) != 0u) {
        m->isr |= (uint16_t)(1u << ch);
    }
    settle(m);
    if (m->moved != NULL) {
        m->moved(m->ctx);
    }
    return (m->vr & 0xF0u) | (uint32_t)ch;
}

/* ------------------------------------------------------------------ */
/* The timers                                                          */
/* ------------------------------------------------------------------ */

static uint32_t prescale(const mc68901_timer_t *t)
{
    static const uint8_t k[8] = {0u, 4u, 10u, 16u, 50u, 64u, 100u, 200u};

    return k[t->mode & 7u];
}

static uint32_t reload(const mc68901_timer_t *t)
{
    return (t->data != 0u) ? t->data : 256u;
}

static uint32_t count_at(const mc68901_timer_t *t, uint64_t now)
{
    const uint32_t p = prescale(t);

    /* a count is not over until its last clock is */
    return t->running ? (uint32_t)((t->zero_at - now + p - 1u) / p) : t->count;
}

/* The input a pulse is measured on is at its active level. */
static bool gate(const mc68901_t *m, uint32_t i)
{
    const uint32_t edge = (i == TA) ? 4u : 3u;
    const bool pin = (i == TA) ? m->tai : m->tbi;

    return pin == (((m->aer >> edge) & 1u) != 0u);
}

/* The prescaler started or stopped, as the mode and the input have it. A
 * stop keeps the count and loses what the prescaler had of the next. */
static void regate(mc68901_t *m, uint32_t i, uint64_t now)
{
    mc68901_timer_t *const t = &m->t[i];
    const bool on = (t->mode & 7u) != 0u && (t->mode < 8u || gate(m, i));

    if (on && !t->running) {
        t->zero_at = now + (uint64_t)t->count * prescale(t);
    } else if (!on && t->running) {
        t->count = (uint16_t)count_at(t, now);
    }
    t->running = on;
}

static void timed_out(mc68901_t *m, uint32_t i, uint64_t times)
{
    if ((times & 1u) != 0u) {
        m->t[i].out = !m->t[i].out;
    }
    raise_channel(m, k_timer_channel[i]);
}

/* One count, of the event modes. */
static void count_event(mc68901_t *m, uint32_t i)
{
    mc68901_timer_t *const t = &m->t[i];

    if (--t->count == 0u) {
        t->count = (uint16_t)reload(t);
        timed_out(m, i, 1u);
    }
}

static void timer_run(mc68901_t *m, uint32_t i, uint64_t now)
{
    mc68901_timer_t *const t = &m->t[i];
    uint64_t period;
    uint64_t more;

    if (!t->running || t->zero_at > now) {
        return;
    }
    /* the first ends the count that was going, and the rest are whole */
    period = (uint64_t)reload(t) * prescale(t);
    more = (now - t->zero_at) / period;
    t->zero_at += (more + 1u) * period;
    timed_out(m, i, more + 1u);
}

static void set_mode(mc68901_t *m, uint32_t i, uint32_t mode, uint64_t now)
{
    mc68901_timer_t *const t = &m->t[i];

    if (mode == t->mode) {
        return;
    }
    if (t->running) {
        t->count = (uint16_t)count_at(t, now);
        t->running = false;
    }
    t->mode = (uint8_t)mode;
    regate(m, i, now);
}

static void set_data(mc68901_t *m, uint32_t i, uint8_t v)
{
    mc68901_timer_t *const t = &m->t[i];

    t->data = v;
    /* The counter with it, unless it is counting: by a clock, or by
     * events, which are still counting between two of them. */
    if (!t->running && t->mode != 8u) {
        t->count = (uint16_t)reload(t);
    }
}

/* ------------------------------------------------------------------ */
/* The input lines                                                     */
/* ------------------------------------------------------------------ */

static uint8_t pad(const mc68901_t *m)
{
    return (uint8_t)((m->gpdr & m->ddr) | (m->pins & ~m->ddr));
}

/*
 * The edge detectors' inputs (figure 4-1): each line against its bit of
 * the active edge register, an interrupt where the result falls. So a
 * change of that bit is an edge too. Timer A's input takes line 4's place
 * and timer B's line 3's while they count it, the other way round when it
 * is a pulse's end that is wanted (5.1.2).
 */
static uint8_t detectors(const mc68901_t *m)
{
    uint8_t v = (uint8_t)(pad(m) ^ m->aer);

    for (uint32_t i = TA; i <= TB; i++) {
        const uint32_t bit = (i == TA) ? 0x10u : 0x08u;

        if (m->t[i].mode >= 8u) {
            const bool active = gate(m, i);
            const bool high = (m->t[i].mode == 8u) ? !active : active;

            v = (uint8_t)((v & ~bit) | (high ? bit : 0u));
        }
    }
    return v;
}

static void edges(mc68901_t *m, uint8_t was, bool counting)
{
    static const uint8_t k_line[8] = {MC68901_CH_I0, MC68901_CH_I1, MC68901_CH_I2,
                                      MC68901_CH_I3, MC68901_CH_I4, MC68901_CH_I5,
                                      MC68901_CH_I6, MC68901_CH_I7};
    const uint32_t fell = (uint32_t)was & ~(uint32_t)detectors(m);

    for (uint32_t i = 0u; (fell >> i) != 0u; i++) {
        if (((fell >> i) & 1u) != 0u) {
            raise_channel(m, k_line[i]);
        }
    }
    if (counting) {
        if ((fell & 0x10u) != 0u && m->t[TA].mode == 8u) {
            count_event(m, TA);
        }
        if ((fell & 0x08u) != 0u && m->t[TB].mode == 8u) {
            count_event(m, TB);
        }
    }
}

/* ------------------------------------------------------------------ */
/* The serial port                                                     */
/* ------------------------------------------------------------------ */

/* One bit, in timer clocks: timer D's output, and the receiver's and the
 * transmitter's own division by 16. 0 while it is stopped. */
static uint64_t bit_time(const mc68901_t *m)
{
    const mc68901_timer_t *const t = &m->t[TD];

    return t->running
               ? 2u * (uint64_t)reload(t) * prescale(t) * ((m->ucr & 0x80u) ? 16u : 1u)
               : 0u;
}

static uint32_t data_bits(const mc68901_t *m)
{
    return 8u - ((m->ucr >> 5) & 3u);
}

/* A character: start, data, parity and stop bits, these by the half. */
static uint64_t frame_time(const mc68901_t *m)
{
    static const uint8_t k_ends[4] = {0u, 4u, 5u, 6u};
    const uint32_t parity = (m->ucr >> 2) & 1u;

    return bit_time(m) * (2u * (data_bits(m) + parity) + k_ends[(m->ucr >> 3) & 3u]) / 2u;
}

/* The transmitter takes the next character, if there is one, if it is on
 * and if its clock runs. */
static void tx_load(mc68901_t *m, uint64_t now)
{
    if (m->tx_busy || (m->tsr & MC68901_TSR_TE) == 0u ||
        (m->tsr & MC68901_TSR_BE) != 0u || !m->t[TD].running) {
        return;
    }
    m->tx_busy = true;
    m->tx_shift = (uint8_t)(m->tx_data & (0xFFu >> (8u - data_bits(m))));
    m->tx_end = now + frame_time(m);
    m->tsr |= MC68901_TSR_BE;
    raise_channel(m, MC68901_CH_TX_EMPTY);
}

static void tx_run(mc68901_t *m, uint64_t now)
{
    while (m->tx_busy && m->tx_end <= now) {
        const uint64_t at = m->tx_end;

        m->tx_busy = false;
        if ((m->tsr & 6u) == 6u) { /* H and L: looped back */
            mc68901_rx(m, m->tx_shift);
        } else if (m->tx != NULL) {
            m->tx(m->ctx, m->tx_shift);
        }
        if ((m->tsr & MC68901_TSR_TE) == 0u) {
            m->tsr |= MC68901_TSR_END;
            raise_channel(m, MC68901_CH_TX_ERROR);
        } else if ((m->tsr & MC68901_TSR_BE) != 0u) {
            m->tsr |= MC68901_TSR_UE;
            raise_channel(m, MC68901_CH_TX_ERROR);
        } else {
            tx_load(m, at);
        }
    }
}

static void set_tsr(mc68901_t *m, uint8_t v, uint64_t now)
{
    const bool was = (m->tsr & MC68901_TSR_TE) != 0u;
    const bool on = (v & MC68901_TSR_TE) != 0u;

    m->tsr = (uint8_t)((m->tsr & 0xD0u) | (v & 0x2Fu));
    if (on && !was) {
        m->tsr &= (uint8_t)~MC68901_TSR_END;
    }
    if (!on) {
        m->tsr &= (uint8_t)~MC68901_TSR_UE;
    }
    if (was && !on && !m->tx_busy) {
        m->tsr |= MC68901_TSR_END;
        raise_channel(m, MC68901_CH_TX_ERROR);
    }
    tx_load(m, now);
}

bool mc68901_rx_ready(const mc68901_t *m)
{
    return (m->rsr & (MC68901_RSR_RE | MC68901_RSR_BF | MC68901_RSR_OE)) ==
               MC68901_RSR_RE &&
           m->t[TD].running && m->clock(m->ctx) >= m->rx_next;
}

/* On the error channel, or the buffer-full one while that is not enabled
 * (6.2.1). */
static void rx_error(mc68901_t *m)
{
    raise_channel(m, ((m->ier >> MC68901_CH_RX_ERROR) & 1u) != 0u ? MC68901_CH_RX_ERROR
                                                                  : MC68901_CH_RX_FULL);
}

void mc68901_rx(mc68901_t *m, uint8_t byte)
{
    if ((m->rsr & MC68901_RSR_RE) == 0u || (m->rsr & MC68901_RSR_OE) != 0u) {
        return;
    }
    if ((m->rsr & MC68901_RSR_BF) != 0u) {
        m->rx_lost = true; /* and the one that was there is kept */
        return;
    }
    m->rx_data = (uint8_t)(byte & (0xFFu >> (8u - data_bits(m))));
    m->rx_next = m->clock(m->ctx) + frame_time(m);
    m->rsr |= MC68901_RSR_BF;
    raise_channel(m, MC68901_CH_RX_FULL);
    settle(m);
}

static uint8_t read_udr(mc68901_t *m)
{
    m->rsr &= (uint8_t)~MC68901_RSR_BF;
    if (m->rx_lost) {
        m->rx_lost = false;
        m->rsr |= MC68901_RSR_OE;
        rx_error(m);
    }
    return m->rx_data;
}

/* ------------------------------------------------------------------ */
/* Time                                                                */
/* ------------------------------------------------------------------ */

static void run_to(mc68901_t *m, uint64_t now)
{
    for (uint32_t i = 0u; i < 4u; i++) {
        timer_run(m, i, now);
    }
    tx_run(m, now);
}

void mc68901_run(mc68901_t *m)
{
    run_to(m, m->clock(m->ctx));
    settle(m);
}

uint64_t mc68901_next(const mc68901_t *m)
{
    /* What is enabled, not masked, and not pending already: the rest
     * changes nothing outside until a register is touched. */
    const uint32_t can = (uint32_t)m->ier & m->imr & ~(uint32_t)m->ipr;
    uint64_t at = MC68901_NEVER;

    for (uint32_t i = 0u; i < 4u; i++) {
        if (m->t[i].running && ((can >> k_timer_channel[i]) & 1u) != 0u &&
            m->t[i].zero_at < at) {
            at = m->t[i].zero_at;
        }
    }
    /* A character's end lets the next one go whatever is enabled: the
     * bytes come out as they are sent. */
    if (m->tx_busy && m->tx_end < at) {
        at = m->tx_end;
    }
    return at;
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

static uint8_t high_half(uint16_t v)
{
    return (uint8_t)(v >> 8);
}

static uint16_t with_high(uint16_t v, uint8_t b)
{
    return (uint16_t)((v & 0x00FFu) | ((uint32_t)b << 8));
}

static uint16_t with_low(uint16_t v, uint8_t b)
{
    return (uint16_t)((v & 0xFF00u) | b);
}

uint8_t mc68901_read(mc68901_t *m, uint32_t reg)
{
    uint64_t now;
    uint8_t v = 0u;

    if (reg == MC68901_GPIP) { /* the pins, which no time moves: polled */
        return pad(m);
    }
    now = m->clock(m->ctx);
    run_to(m, now);
    switch (reg) {
    case MC68901_AER:
        v = m->aer;
        break;
    case MC68901_DDR:
        v = m->ddr;
        break;
    case MC68901_IERA:
        v = high_half(m->ier);
        break;
    case MC68901_IERB:
        v = (uint8_t)m->ier;
        break;
    case MC68901_IPRA:
        v = high_half(m->ipr);
        break;
    case MC68901_IPRB:
        v = (uint8_t)m->ipr;
        break;
    case MC68901_ISRA:
        v = high_half(m->isr);
        break;
    case MC68901_ISRB:
        v = (uint8_t)m->isr;
        break;
    case MC68901_IMRA:
        v = high_half(m->imr);
        break;
    case MC68901_IMRB:
        v = (uint8_t)m->imr;
        break;
    case MC68901_VR:
        v = m->vr;
        break;
    case MC68901_TACR:
        v = m->t[TA].mode;
        break;
    case MC68901_TBCR:
        v = m->t[TB].mode;
        break;
    case MC68901_TCDCR:
        v = (uint8_t)((m->t[TC].mode << 4) | m->t[TD].mode);
        break;
    case MC68901_TADR:
    case MC68901_TBDR:
    case MC68901_TCDR:
    case MC68901_TDDR:
        v = (uint8_t)count_at(&m->t[reg - MC68901_TADR], now); /* 256 is 0 */
        break;
    case MC68901_SCR:
        v = m->scr;
        break;
    case MC68901_UCR:
        v = m->ucr;
        break;
    case MC68901_RSR:
        v = m->rsr;
        m->rsr &= (uint8_t)~MC68901_RSR_OE;
        break;
    case MC68901_TSR:
        v = m->tsr;
        m->tsr &= (uint8_t)~MC68901_TSR_UE;
        break;
    case MC68901_UDR:
        v = read_udr(m);
        break;
    default:
        break;
    }
    settle(m);
    return v;
}

static void set_enable(mc68901_t *m, uint16_t ier)
{
    m->ier = ier;
    m->ipr &= ier; /* a channel off forgets, but is not out of service */
}

void mc68901_write(mc68901_t *m, uint32_t reg, uint8_t v)
{
    const uint64_t now = m->clock(m->ctx);
    uint8_t was;

    run_to(m, now);
    was = detectors(m);
    switch (reg) {
    case MC68901_GPIP:
        m->gpdr = v;
        edges(m, was, false);
        break;
    case MC68901_AER:
        m->aer = v;
        edges(m, was, true);
        regate(m, TA, now);
        regate(m, TB, now);
        break;
    case MC68901_DDR:
        m->ddr = v;
        edges(m, was, false);
        break;
    case MC68901_IERA:
        set_enable(m, with_high(m->ier, v));
        break;
    case MC68901_IERB:
        set_enable(m, with_low(m->ier, v));
        break;
    /* a pending or in-service bit is cleared by a 0 and kept by a 1 */
    case MC68901_IPRA:
        m->ipr &= with_high(0x00FFu, v);
        break;
    case MC68901_IPRB:
        m->ipr &= with_low(0xFF00u, v);
        break;
    case MC68901_ISRA:
        m->isr &= with_high(0x00FFu, v);
        break;
    case MC68901_ISRB:
        m->isr &= with_low(0xFF00u, v);
        break;
    case MC68901_IMRA:
        m->imr = with_high(m->imr, v);
        break;
    case MC68901_IMRB:
        m->imr = with_low(m->imr, v);
        break;
    case MC68901_VR:
        m->vr = v & 0xF8u;
        if ((v & MC68901_VR_S) == 0u) {
            m->isr = 0u;
        }
        break;
    case MC68901_TACR:
    case MC68901_TBCR: {
        const uint32_t i = reg - MC68901_TACR;

        set_mode(m, i, v & 15u, now);
        if ((v & 0x10u) != 0u) {
            m->t[i].out = false;
        }
        edges(m, was, false);
        break;
    }
    case MC68901_TCDCR:
        set_mode(m, TC, (v >> 4) & 7u, now);
        set_mode(m, TD, v & 7u, now);
        tx_load(m, now); /* the clock it may have been waiting for */
        break;
    case MC68901_TADR:
    case MC68901_TBDR:
    case MC68901_TCDR:
    case MC68901_TDDR:
        set_data(m, reg - MC68901_TADR, v);
        break;
    case MC68901_SCR:
        m->scr = v;
        break;
    case MC68901_UCR:
        m->ucr = v & 0xFEu;
        break;
    case MC68901_RSR:
        m->rsr = (v & MC68901_RSR_RE)
                     ? (uint8_t)((m->rsr & ~0x03u) | (v & 0x03u))
                     : (uint8_t)(v & MC68901_RSR_SS);
        m->rx_lost = m->rx_lost && (v & MC68901_RSR_RE) != 0u;
        break;
    case MC68901_TSR:
        set_tsr(m, v, now);
        break;
    case MC68901_UDR:
        m->tx_data = v;
        m->tsr &= (uint8_t)~MC68901_TSR_BE;
        tx_load(m, now);
        break;
    default:
        break;
    }
    settle(m);
    if (m->moved != NULL) {
        m->moved(m->ctx);
    }
}

/* ------------------------------------------------------------------ */
/* Inputs, and the start                                               */
/* ------------------------------------------------------------------ */

void mc68901_set_input(mc68901_t *m, uint32_t line, bool high)
{
    const uint8_t was = detectors(m);
    const uint8_t bit = (uint8_t)(1u << (line & 7u));

    m->pins = high ? (uint8_t)(m->pins | bit) : (uint8_t)(m->pins & ~bit);
    edges(m, was, false);
    settle(m);
}

static void set_timer_input(mc68901_t *m, uint32_t i, bool *pin, bool high)
{
    const uint64_t now = m->clock(m->ctx);
    uint8_t was;

    run_to(m, now);
    was = detectors(m);
    *pin = high;
    regate(m, i, now);
    edges(m, was, true);
    settle(m);
    if (m->moved != NULL) {
        m->moved(m->ctx);
    }
}

void mc68901_set_tai(mc68901_t *m, bool high)
{
    set_timer_input(m, TA, &m->tai, high);
}

void mc68901_set_tbi(mc68901_t *m, bool high)
{
    if (m->t[TB].mode < 8u) { /* nothing looks at it */
        m->tbi = high;
        return;
    }
    if (m->t[TB].mode == 8u) {
        /*
         * A line of the picture, counted: twice a line, all day. No time is
         * asked for: the timers that have one are made up where a register
         * is touched or an interrupt is due, and give the same then. What
         * may move is a level, at a count's end or by input 3's edge.
         */
        const uint8_t was = detectors(m);
        const uint16_t pending = m->ipr;

        m->tbi = high;
        edges(m, was, true);
        if (m->ipr != pending) {
            settle(m);
            if (m->moved != NULL) {
                m->moved(m->ctx);
            }
        }
        return;
    }
    set_timer_input(m, TB, &m->tbi, high);
}

mc68901_edge_t mc68901_tbi_wants(const mc68901_t *m, uint32_t *nth)
{
    const uint32_t can = (uint32_t)m->ier & m->imr & ~(uint32_t)m->ipr;
    const bool rise = (m->aer & 0x08u) != 0u;

    *nth = 1u;
    if (m->t[TB].mode < 8u) {
        return MC68901_EDGE_NONE;
    }
    if (m->t[TB].mode > 8u || ((can >> MC68901_CH_I3) & 1u) != 0u) {
        return MC68901_EDGE_EITHER; /* the prescaler's gate, or input 3's */
    }
    if (((can >> k_timer_channel[TB]) & 1u) == 0u) {
        return MC68901_EDGE_NONE;
    }
    *nth = m->t[TB].count;
    return rise ? MC68901_EDGE_RISE : MC68901_EDGE_FALL;
}

void mc68901_reset(mc68901_t *m)
{
    for (uint32_t i = 0u; i < 4u; i++) {
        mc68901_timer_t *const t = &m->t[i];

        if (t->running) {
            t->count = (uint16_t)count_at(t, m->clock(m->ctx));
        }
        t->running = false;
        t->mode = 0u;
        t->out = false;
    }
    m->gpdr = 0u;
    m->aer = 0u;
    m->ddr = 0u;
    m->ier = 0u;
    m->ipr = 0u;
    m->isr = 0u;
    m->imr = 0u;
    m->vr = 0x0Fu; /* the vector of an MFP nobody has set up */
    m->scr = 0u;
    m->ucr = 0u;
    m->rsr = 0u;
    m->tsr = MC68901_TSR_BE; /* the data sheet leaves it; empty is what it is */
    m->rx_lost = false;
    m->rx_next = 0u;
    m->tx_busy = false;
    if (m->irq_on) {
        settle(m);
    }
}

void mc68901_init(mc68901_t *m)
{
    memset(m, 0, sizeof(*m));
    m->pins = 0xFFu;
    m->tai = true;
    m->tbi = true;
    for (uint32_t i = 0u; i < 4u; i++) {
        m->t[i].count = 256u;
    }
    m->vr = 0x0Fu;
    m->tsr = MC68901_TSR_BE;
}

/* ------------------------------------------------------------------ */
/* In a memory map                                                     */
/* ------------------------------------------------------------------ */

/* An 8-bit part on the low half of a 16-bit bus: the even bytes are nobody
 * and read as the lines float. */
static emu_fault_t dev_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    mc68901_t *const m = ctx;

    if (size == 1u && (off & 1u) == 0u) {
        *out = 0xFFu;
        return EMU_FAULT_NONE;
    }
    *out = ((size == 1u) ? 0u : 0xFF00u) | mc68901_read(m, off >> 1);
    return EMU_FAULT_NONE;
}

static emu_fault_t dev_write(void *ctx, uint32_t off, uint32_t size, uint32_t val)
{
    if (size != 1u || (off & 1u) != 0u) {
        mc68901_write(ctx, off >> 1, (uint8_t)val);
    }
    return EMU_FAULT_NONE;
}

const emu_dev_ops_t mc68901_dev_ops = {dev_read, dev_write, NULL};

const char *mc68901_channel_name(uint32_t ch)
{
    static const char *const k[MC68901_CHANNELS] = {
        "I0", "I1",       "I2",       "I3",       "timer D", "timer C", "I4", "I5",
        "timer B", "tx error", "tx empty", "rx error", "rx full", "timer A", "I6", "I7"};

    return (ch < MC68901_CHANNELS) ? k[ch] : "?";
}
