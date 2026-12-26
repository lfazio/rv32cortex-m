/* SPDX-License-Identifier: Apache-2.0 */
/*
 * mos8520.c - the 8520: see mos8520.h.
 *
 * What the manual leaves open, and is done here: a timer of the latch N comes
 * round every N + 1 periods, as it counts N and 0 too; it starts, stops and
 * loads in the period of the write, and not two later; the alarm is when the
 * counter comes to be equal to it, by counting or by being written; and the
 * shift register puts out a low level until it has something to send, which
 * the handshake of an Amiga's keyboard is made of.
 */
#include "m68k/mos8520.h"

#include <string.h>

#define CR_START 0x01u
#define CR_PBON 0x02u
#define CR_TOGGLE 0x04u
#define CR_ONCE 0x08u
#define CR_LOAD 0x10u
#define CRA_CNT 0x20u /* it counts CNT, and not the clock */
#define CRA_SP_OUT 0x40u
#define CRB_CNT 0x20u
#define CRB_BY_A 0x40u /* it counts A's; with CRB_CNT, while CNT is high */
#define CRB_ALARM 0x80u

#define TOD_BITS 0xFFFFFFu

/* ------------------------------------------------------------------ */
/* What is seen from outside                                           */
/* ------------------------------------------------------------------ */

static void asks(mos8520_t *m)
{
    const bool on = (m->icr & m->mask) != 0u;

    if (on != m->irq_on) {
        m->irq_on = on;
        m->irq(m->ctx, on);
    }
}

static void happened(mos8520_t *m, uint8_t what)
{
    m->icr |= what;
    asks(m);
}

/* A timer's output is on port B's bit 6 or 7, driven whatever the direction
 * is. A pulse is over within its period, and is not seen. */
static void timer_pins(const mos8520_t *m, uint8_t *v, uint8_t *driven)
{
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint8_t bit = (uint8_t)(0x40u << i);

        if ((m->t[i].cr & CR_PBON) != 0u) {
            *driven |= bit;
            *v = (uint8_t)(*v & ~bit);
            if ((m->t[i].cr & CR_TOGGLE) != 0u && m->t[i].toggle) {
                *v |= bit;
            }
        }
    }
}

static uint8_t port_with(const mos8520_t *m, uint32_t which, uint8_t others)
{
    uint8_t v = m->pr[which];
    uint8_t driven = m->ddr[which];

    if (which == 1u) {
        timer_pins(m, &v, &driven);
    }
    return (uint8_t)((v & driven) | (others & ~driven));
}

static void ports(mos8520_t *m)
{
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint8_t v = port_with(m, i, 0xFFu);

        if (v != m->seen[i]) {
            m->seen[i] = v;
            m->port(m->ctx, i, v);
        }
    }
}

static void serial_pin(mos8520_t *m)
{
    const bool high = (m->t[0].cr & CRA_SP_OUT) == 0u || m->sp_out;

    if (high != m->sp_seen) {
        m->sp_seen = high;
        if (m->sp != NULL) {
            m->sp(m->ctx, high);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Timers                                                              */
/* ------------------------------------------------------------------ */

static bool by_clock(const mos8520_t *m, uint32_t i)
{
    const uint8_t others = (i == 0u) ? CRA_CNT : CRB_CNT | CRB_BY_A;

    return (m->t[i].cr & (CR_START | others)) == CR_START;
}

/* Its count as it is, and from now on by the clock or not. */
static void freeze(mos8520_t *m, uint32_t i, uint64_t now)
{
    if (by_clock(m, i)) {
        m->t[i].count = (uint16_t)(m->t[i].zero_at - now - 1u);
    }
}

static void thaw(mos8520_t *m, uint32_t i, uint64_t now)
{
    m->t[i].zero_at = by_clock(m, i) ? now + m->t[i].count + 1u : MOS8520_NEVER;
}

/* Half a bit of what goes out: a falling edge of CNT, with the bit, or the
 * rising one it is read at. */
static void send_half(mos8520_t *m)
{
    if ((m->t[0].cr & CRA_SP_OUT) == 0u || m->bits == 0u) {
        return;
    }
    if ((m->bits & 1u) == 0u) {
        m->sp_out = (m->shift & 0x80u) != 0u;
        m->shift = (uint8_t)(m->shift << 1);
        serial_pin(m);
    }
    m->bits--;
    if (m->bits == 0u) {
        if (m->sdr_full) {
            m->sdr_full = false;
            m->shift = m->sdr;
            m->bits = 16u;
        }
        happened(m, MOS8520_SERIAL);
    }
}

static void count_one(mos8520_t *m, uint32_t i);

static void under(mos8520_t *m, uint32_t i, uint64_t at)
{
    mos8520_timer_t *const t = &m->t[i];

    t->count = t->latch;
    t->toggle = !t->toggle;
    if ((t->cr & CR_ONCE) != 0u) {
        t->cr = (uint8_t)(t->cr & ~CR_START);
    }
    thaw(m, i, at);
    happened(m, (i == 0u) ? MOS8520_TA : MOS8520_TB);
    if (i == 0u) {
        const uint8_t how = m->t[1].cr & (CRB_BY_A | CRB_CNT);

        send_half(m);
        if (how == CRB_BY_A || (how == (CRB_BY_A | CRB_CNT) && m->cnt)) {
            count_one(m, 1u);
        }
    }
}

/* One of the other things it may count. */
static void count_one(mos8520_t *m, uint32_t i)
{
    mos8520_timer_t *const t = &m->t[i];

    if ((t->cr & CR_START) == 0u) {
        return;
    }
    if (t->count == 0u) {
        under(m, i, 0u);
    } else {
        t->count--;
    }
}

static void run_to(mos8520_t *m, uint64_t now)
{
    for (;;) {
        const uint32_t i = (m->t[1].zero_at < m->t[0].zero_at) ? 1u : 0u;

        if (m->t[i].zero_at > now) {
            break;
        }
        under(m, i, m->t[i].zero_at);
    }
}

void mos8520_run(mos8520_t *m)
{
    run_to(m, m->clock(m->ctx));
    ports(m);
}

/* When timer A comes round for the nth time from now. */
static uint64_t rounds_of_a(const mos8520_t *m, uint64_t n)
{
    const mos8520_timer_t *const a = &m->t[0];

    if (a->zero_at == MOS8520_NEVER || ((a->cr & CR_ONCE) != 0u && n > 1u)) {
        return MOS8520_NEVER;
    }
    return a->zero_at + (n - 1u) * (a->latch + 1u);
}

uint64_t mos8520_next(const mos8520_t *m)
{
    const uint8_t wanted = m->mask;
    uint64_t when = MOS8520_NEVER;

    if (m->irq_on) { /* it has said it, and nobody has read it */
        return when;
    }
    if ((wanted & MOS8520_TA) != 0u) {
        when = m->t[0].zero_at;
    }
    if ((wanted & MOS8520_TB) != 0u) {
        const mos8520_timer_t *const b = &m->t[1];
        uint64_t at = b->zero_at;

        if ((b->cr & (CR_START | CRB_BY_A)) == (CR_START | CRB_BY_A)) {
            at = rounds_of_a(m, (uint64_t)b->count + 1u);
        }
        when = (at < when) ? at : when;
    }
    if ((wanted & MOS8520_SERIAL) != 0u && (m->t[0].cr & CRA_SP_OUT) != 0u &&
        m->bits != 0u) {
        const uint64_t at = rounds_of_a(m, m->bits);

        when = (at < when) ? at : when;
    }
    return when;
}

/* ------------------------------------------------------------------ */
/* The other pins                                                      */
/* ------------------------------------------------------------------ */

/* The counter or its alarm is another. */
static void alarm(mos8520_t *m, bool was)
{
    if (!was && m->tod == m->alarm) {
        happened(m, MOS8520_ALARM);
    }
}

void mos8520_tod(mos8520_t *m)
{
    if (!m->tod_stopped) {
        m->tod = (m->tod + 1u) & TOD_BITS;
        alarm(m, false);
    }
}

void mos8520_flag(mos8520_t *m)
{
    happened(m, MOS8520_FLAG);
}

void mos8520_cnt(mos8520_t *m, bool high)
{
    const bool rises = high && !m->cnt;

    mos8520_run(m);
    m->cnt = high;
    if (!rises) {
        return;
    }
    if ((m->t[0].cr & CRA_CNT) != 0u) {
        count_one(m, 0u);
    }
    if ((m->t[1].cr & (CRB_BY_A | CRB_CNT)) == CRB_CNT) {
        count_one(m, 1u);
    }
    if ((m->t[0].cr & CRA_SP_OUT) == 0u) {
        m->shift = (uint8_t)(m->shift << 1 | (m->sp_in ? 1u : 0u));
        m->bits++;
        if (m->bits == 8u) {
            m->bits = 0u;
            m->sdr = m->shift;
            happened(m, MOS8520_SERIAL);
        }
    }
    ports(m);
    if (m->moved != NULL) {
        m->moved(m->ctx);
    }
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

static uint32_t count_of(const mos8520_t *m, uint32_t i)
{
    return by_clock(m, i) ? (uint32_t)(m->t[i].zero_at - m->clock(m->ctx) - 1u)
                          : m->t[i].count;
}

uint8_t mos8520_read(mos8520_t *m, uint32_t reg)
{
    uint8_t v;

    mos8520_run(m);
    switch (reg) {
    case MOS8520_PRA:
        return port_with(m, 0u, m->pins[0]);
    case MOS8520_PRB:
        v = port_with(m, 1u, m->pins[1]);
        if (m->strobe != NULL) {
            m->strobe(m->ctx);
        }
        return v;
    case MOS8520_DDRA:
    case MOS8520_DDRB:
        return m->ddr[reg - MOS8520_DDRA];
    case MOS8520_TALO:
    case MOS8520_TBLO:
        return (uint8_t)count_of(m, (reg - MOS8520_TALO) / 2u);
    case MOS8520_TAHI:
    case MOS8520_TBHI:
        return (uint8_t)(count_of(m, (reg - MOS8520_TAHI) / 2u) >> 8);
    case MOS8520_TODLO:
        v = (uint8_t)(m->tod_held ? m->tod_read : m->tod);
        m->tod_held = false;
        return v;
    case MOS8520_TODMID:
        return (uint8_t)((m->tod_held ? m->tod_read : m->tod) >> 8);
    case MOS8520_TODHI:
        if (!m->tod_held) {
            m->tod_held = true;
            m->tod_read = m->tod;
        }
        return (uint8_t)(m->tod_read >> 16);
    case MOS8520_SDR:
        return m->sdr;
    case MOS8520_ICR:
        v = (uint8_t)(m->icr | (m->irq_on ? MOS8520_IR : 0u));
        m->icr = 0u;
        asks(m);
        if (m->moved != NULL) {
            m->moved(m->ctx); /* what it had said it can say again */
        }
        return v;
    case MOS8520_CRA:
    case MOS8520_CRB:
        return m->t[reg - MOS8520_CRA].cr;
    default:
        return 0u;
    }
}

static void write_control(mos8520_t *m, uint32_t i, uint8_t v, uint64_t now)
{
    mos8520_timer_t *const t = &m->t[i];
    const uint8_t was = t->cr;

    freeze(m, i, now);
    t->cr = v & ((i == 0u) ? 0x6Fu : 0xEFu);
    if ((v & CR_LOAD) != 0u) {
        t->count = t->latch;
    }
    if ((v & ~was & CR_START) != 0u) {
        t->toggle = true;
    }
    thaw(m, i, now);
    if (i == 0u && ((v ^ was) & CRA_SP_OUT) != 0u) { /* turned round */
        m->bits = 0u;
        m->sdr_full = false;
        m->sp_out = false;
    }
}

static void write_high(mos8520_t *m, uint32_t i, uint8_t v, uint64_t now)
{
    mos8520_timer_t *const t = &m->t[i];

    t->latch = (uint16_t)((t->latch & 0xFFu) | (uint32_t)v << 8);
    if ((t->cr & CR_ONCE) != 0u) { /* and it goes, whatever it did */
        t->cr |= CR_START;
        t->toggle = true;
    } else if ((t->cr & CR_START) != 0u) {
        return;
    }
    t->count = t->latch;
    thaw(m, i, now);
}

static void write_tod(mos8520_t *m, uint32_t byte, uint8_t v)
{
    const bool to_alarm = (m->t[1].cr & CRB_ALARM) != 0u;
    const bool was = m->tod == m->alarm;
    uint32_t *const to = to_alarm ? &m->alarm : &m->tod;

    *to = (*to & ~(0xFFu << (8u * byte))) | (uint32_t)v << (8u * byte);
    if (!to_alarm) { /* it stands still until its lowest byte is there */
        m->tod_stopped = byte != 0u;
    }
    alarm(m, was);
}

void mos8520_write(mos8520_t *m, uint32_t reg, uint8_t v)
{
    const uint64_t now = m->clock(m->ctx);

    mos8520_run(m);
    switch (reg) {
    case MOS8520_PRA:
    case MOS8520_PRB:
        m->pr[reg] = v;
        break;
    case MOS8520_DDRA:
    case MOS8520_DDRB:
        m->ddr[reg - MOS8520_DDRA] = v;
        break;
    case MOS8520_TALO:
    case MOS8520_TBLO: {
        mos8520_timer_t *const t = &m->t[(reg - MOS8520_TALO) / 2u];

        t->latch = (uint16_t)((t->latch & 0xFF00u) | v);
        break;
    }
    case MOS8520_TAHI:
    case MOS8520_TBHI:
        write_high(m, (reg - MOS8520_TAHI) / 2u, v, now);
        break;
    case MOS8520_TODLO:
    case MOS8520_TODMID:
    case MOS8520_TODHI:
        write_tod(m, reg - MOS8520_TODLO, v);
        break;
    case MOS8520_SDR:
        m->sdr = v;
        if ((m->t[0].cr & CRA_SP_OUT) != 0u) {
            if (m->bits == 0u) {
                m->shift = v;
                m->bits = 16u;
            } else {
                m->sdr_full = true;
            }
        }
        break;
    case MOS8520_ICR:
        if ((v & MOS8520_IR) != 0u) {
            m->mask |= v & 0x1Fu;
        } else {
            m->mask &= (uint8_t)~v;
        }
        asks(m);
        break;
    case MOS8520_CRA:
    case MOS8520_CRB:
        write_control(m, reg - MOS8520_CRA, v, now);
        break;
    default:
        break;
    }
    ports(m);
    serial_pin(m);
    if (reg == MOS8520_PRB && m->strobe != NULL) {
        m->strobe(m->ctx);
    }
    if (m->moved != NULL) {
        m->moved(m->ctx);
    }
}

/* ------------------------------------------------------------------ */
/* Starting it                                                         */
/* ------------------------------------------------------------------ */

void mos8520_reset(mos8520_t *m)
{
    memset(m->pr, 0, sizeof(m->pr));
    memset(m->ddr, 0, sizeof(m->ddr));
    for (uint32_t i = 0u; i < 2u; i++) {
        m->t[i] = (mos8520_timer_t){0xFFFFu, 0xFFFFu, 0u, false, MOS8520_NEVER};
    }
    m->tod = 0u;
    m->alarm = 0u;
    m->tod_held = false;
    m->tod_stopped = false;
    m->sdr = 0u;
    m->icr = 0u;
    m->mask = 0u;
    m->shift = 0u;
    m->bits = 0u;
    m->sdr_full = false;
    m->sp_out = false;
    asks(m);
    ports(m);
    serial_pin(m);
    if (m->moved != NULL) {
        m->moved(m->ctx);
    }
}

void mos8520_init(mos8520_t *m)
{
    m->pins[0] = m->pins[1] = 0xFFu;
    m->cnt = true;
    m->sp_in = true;
    m->irq_on = false;
    m->seen[0] = m->seen[1] = 0xFFu;
    m->sp_seen = true;
    mos8520_reset(m);
}
