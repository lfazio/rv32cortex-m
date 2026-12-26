/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_mos8520.c - the 8520, against one that ticks: a second model, below,
 * goes through every period of the clock and every edge of a pin, as the
 * manual tells it, where the chip works out what has happened since. Whatever
 * a program writes, whenever, both read the same, ask for an interrupt in the
 * same period and move the same pins.
 *
 * And what the manual says with numbers, or that random accesses seldom do.
 */
#include "tests.h"

#include "m68k/mos8520.h"

#include <string.h>

#define START 0x01u
#define PBON 0x02u
#define TOGGLE 0x04u
#define ONCE 0x08u
#define LOAD 0x10u
#define SET 0x80u

/* ------------------------------------------------------------------ */
/* The chip, and what it says                                          */
/* ------------------------------------------------------------------ */

static mos8520_t g_m;
static uint64_t g_now;
static bool g_irq;
static uint8_t g_port[2];
static uint32_t g_strobes;
static bool g_sp;
static uint64_t g_next;

static uint64_t now(void *ctx)
{
    CHECK(ctx == &g_m);
    return g_now;
}

static void irq(void *ctx, bool on)
{
    CHECK(ctx == &g_m);
    CHECK(on != g_irq); /* told of a change, and not again */
    g_irq = on;
}

static void moved(void *ctx)
{
    CHECK(ctx == &g_m);
    g_next = mos8520_next(&g_m);
}

static void port(void *ctx, uint32_t which, uint8_t pins)
{
    CHECK(ctx == &g_m);
    CHECK(which < 2u && pins != g_port[which & 1u]);
    g_port[which & 1u] = pins;
}

static void strobe(void *ctx)
{
    CHECK(ctx == &g_m);
    g_strobes++;
}

static void sp(void *ctx, bool high)
{
    CHECK(ctx == &g_m);
    CHECK(high != g_sp);
    g_sp = high;
}

static void fresh(void)
{
    memset(&g_m, 0, sizeof(g_m));
    g_m.clock = now;
    g_m.irq = irq;
    g_m.moved = moved;
    g_m.port = port;
    g_m.strobe = strobe;
    g_m.sp = sp;
    g_m.ctx = &g_m;
    g_now = 1000u;
    g_irq = false;
    g_port[0] = g_port[1] = 0xFFu;
    g_strobes = 0u;
    g_sp = true;
    mos8520_init(&g_m);
}

static uint8_t rd(uint32_t reg)
{
    return mos8520_read(&g_m, reg);
}

static void wr(uint32_t reg, uint8_t v)
{
    mos8520_write(&g_m, reg, v);
}

/* ------------------------------------------------------------------ */
/* The one that ticks                                                  */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t latch[2], count[2];
    uint8_t cr[2];
    bool high[2]; /* the toggled outputs */
    uint8_t pr[2], ddr[2], pins[2];
    uint32_t tod, alarm, tod_read;
    bool held, stopped;
    uint8_t icr, mask;
    bool cnt, sp_in;
    uint8_t sdr, out, in;
    uint32_t halves, came;
    bool more, sp_out;
} model_t;

static model_t g_t;

static void t_fresh(void)
{
    memset(&g_t, 0, sizeof(g_t));
    g_t.latch[0] = g_t.latch[1] = g_t.count[0] = g_t.count[1] = 0xFFFFu;
    g_t.pins[0] = g_t.pins[1] = 0xFFu;
    g_t.cnt = g_t.sp_in = true;
}

static bool t_irq(void)
{
    return (g_t.icr & g_t.mask) != 0u;
}

static uint8_t t_port(uint32_t which, uint8_t others)
{
    uint8_t v = 0u;

    for (uint32_t bit = 0u; bit < 8u; bit++) {
        bool one;

        if (which == 1u && bit >= 6u && (g_t.cr[bit - 6u] & PBON) != 0u) {
            one = (g_t.cr[bit - 6u] & TOGGLE) != 0u && g_t.high[bit - 6u];
        } else if ((g_t.ddr[which] >> bit & 1u) != 0u) {
            one = (g_t.pr[which] >> bit & 1u) != 0u;
        } else {
            one = (others >> bit & 1u) != 0u;
        }
        v |= (uint8_t)((one ? 1u : 0u) << bit);
    }
    return v;
}

static bool t_sp(void)
{
    return (g_t.cr[0] & 0x40u) == 0u || g_t.sp_out;
}

/* What timer `i` counts has come once; whether it went round. */
static bool t_count(uint32_t i)
{
    if (g_t.count[i] != 0u) {
        g_t.count[i]--;
        return false;
    }
    g_t.count[i] = g_t.latch[i];
    g_t.high[i] = !g_t.high[i];
    g_t.icr |= (uint8_t)(1u << i);
    if ((g_t.cr[i] & ONCE) != 0u) {
        g_t.cr[i] &= 0xFEu;
    }
    return true;
}

static void t_a_went_round(void)
{
    if ((g_t.cr[0] & 0x40u) == 0u || g_t.halves == 0u) {
        return;
    }
    if (g_t.halves % 2u == 0u) {
        g_t.sp_out = (g_t.out & 0x80u) != 0u;
        g_t.out = (uint8_t)(2u * g_t.out);
    }
    g_t.halves--;
    if (g_t.halves == 0u) {
        g_t.icr |= 0x08u;
        if (g_t.more) {
            g_t.more = false;
            g_t.out = g_t.sdr;
            g_t.halves = 16u;
        }
    }
}

/* A period of the clock, or an edge of CNT going up. */
static void t_tick(bool edge)
{
    const uint32_t a_counts = (g_t.cr[0] & 0x20u) != 0u ? 1u : 0u;
    const uint32_t b_counts = g_t.cr[1] >> 5 & 3u;
    const bool what = edge;
    bool a = false;

    if ((g_t.cr[0] & START) != 0u && (a_counts == 1u) == what) {
        a = t_count(0u);
        if (a) {
            t_a_went_round();
        }
    }
    if ((g_t.cr[1] & START) != 0u) {
        if ((b_counts == 0u && !edge) || (b_counts == 1u && edge) ||
            (b_counts == 2u && a) || (b_counts == 3u && a && g_t.cnt)) {
            (void)t_count(1u);
        }
    }
    if (edge && (g_t.cr[0] & 0x40u) == 0u) {
        g_t.in = (uint8_t)(2u * g_t.in + (g_t.sp_in ? 1u : 0u));
        g_t.came++;
        if (g_t.came == 8u) {
            g_t.came = 0u;
            g_t.sdr = g_t.in;
            g_t.icr |= 0x08u;
        }
    }
}

static uint8_t t_read(uint32_t reg)
{
    uint8_t v;

    switch (reg) {
    case MOS8520_PRA:
    case MOS8520_PRB:
        return t_port(reg, g_t.pins[reg]);
    case MOS8520_DDRA:
    case MOS8520_DDRB:
        return g_t.ddr[reg - 2u];
    case MOS8520_TALO:
    case MOS8520_TBLO:
        return (uint8_t)g_t.count[(reg - 4u) / 2u];
    case MOS8520_TAHI:
    case MOS8520_TBHI:
        return (uint8_t)(g_t.count[(reg - 4u) / 2u] >> 8);
    case MOS8520_TODLO:
        v = (uint8_t)(g_t.held ? g_t.tod_read : g_t.tod);
        g_t.held = false;
        return v;
    case MOS8520_TODMID:
        return (uint8_t)((g_t.held ? g_t.tod_read : g_t.tod) >> 8);
    case MOS8520_TODHI:
        g_t.tod_read = g_t.held ? g_t.tod_read : g_t.tod;
        g_t.held = true;
        return (uint8_t)(g_t.tod_read >> 16);
    case MOS8520_SDR:
        return g_t.sdr;
    case MOS8520_ICR:
        v = (uint8_t)(g_t.icr | (t_irq() ? 0x80u : 0u));
        g_t.icr = 0u;
        return v;
    case MOS8520_CRA:
    case MOS8520_CRB:
        return g_t.cr[reg - MOS8520_CRA];
    default:
        return 0u;
    }
}

static void t_write(uint32_t reg, uint8_t v)
{
    const uint32_t i = (reg < 8u) ? (reg - 4u) / 2u : reg - MOS8520_CRA;
    const uint32_t shift = 8u * (reg - MOS8520_TODLO);

    switch (reg) {
    case MOS8520_PRA:
    case MOS8520_PRB:
        g_t.pr[reg] = v;
        break;
    case MOS8520_DDRA:
    case MOS8520_DDRB:
        g_t.ddr[reg - 2u] = v;
        break;
    case MOS8520_TALO:
    case MOS8520_TBLO:
        g_t.latch[i] = (g_t.latch[i] & 0xFF00u) | v;
        break;
    case MOS8520_TAHI:
    case MOS8520_TBHI:
        g_t.latch[i] = (g_t.latch[i] & 0xFFu) | (uint32_t)v << 8;
        if ((g_t.cr[i] & (START | ONCE)) != START) {
            g_t.count[i] = g_t.latch[i];
        }
        if ((g_t.cr[i] & ONCE) != 0u) {
            g_t.cr[i] |= START;
            g_t.high[i] = true;
        }
        break;
    case MOS8520_TODLO:
    case MOS8520_TODMID:
    case MOS8520_TODHI: {
        const bool was = g_t.tod == g_t.alarm;
        uint32_t *const to = (g_t.cr[1] & 0x80u) != 0u ? &g_t.alarm : &g_t.tod;

        *to = (*to & ~(0xFFu << shift)) | (uint32_t)v << shift;
        if (to == &g_t.tod) {
            g_t.stopped = reg != MOS8520_TODLO;
        }
        if (g_t.tod == g_t.alarm && !was) {
            g_t.icr |= 0x04u;
        }
        break;
    }
    case MOS8520_SDR:
        g_t.sdr = v;
        if ((g_t.cr[0] & 0x40u) != 0u) {
            if (g_t.halves != 0u) {
                g_t.more = true;
            } else {
                g_t.out = v;
                g_t.halves = 16u;
            }
        }
        break;
    case MOS8520_ICR:
        g_t.mask = (v & 0x80u) != 0u ? g_t.mask | (v & 0x1Fu) : g_t.mask & (uint8_t)~v;
        break;
    case MOS8520_CRA:
    case MOS8520_CRB:
        if ((v & START) != 0u && (g_t.cr[i] & START) == 0u) {
            g_t.high[i] = true;
        }
        if ((v & LOAD) != 0u) {
            g_t.count[i] = g_t.latch[i];
        }
        if (i == 0u && ((v ^ g_t.cr[0]) & 0x40u) != 0u) {
            g_t.halves = g_t.came = 0u;
            g_t.more = g_t.sp_out = false;
        }
        g_t.cr[i] = v & (i == 0u ? 0x6Fu : 0xEFu);
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */

static uint32_t g_rand = 1u;

static uint32_t draw(uint32_t n)
{
    g_rand = g_rand * 1103515245u + 12345u;
    return (g_rand >> 12) % n;
}

static uint32_t g_wrong;

static void compare(void)
{
    g_wrong += g_irq != t_irq();
    g_wrong += g_port[0] != t_port(0u, 0xFFu);
    g_wrong += g_port[1] != t_port(1u, 0xFFu);
    g_wrong += g_sp != t_sp();
    g_wrong += mos8520_next(&g_m) != g_next && g_next > g_now;
}

/* So many periods: the one ticks them, and the other is looked at only when
 * it said it would have something to say, or in the end -- or not then either,
 * and what is done to it next finds it as late as a program does. */
static bool pass(uint32_t n)
{
    while (n-- > 0u) {
        const bool was = t_irq();

        t_tick(false);
        g_now++;
        if (g_next <= g_now) {
            g_wrong += g_next < g_now; /* and that is when it is */
            mos8520_run(&g_m);
            g_next = mos8520_next(&g_m);
            g_wrong += !g_irq;
            g_wrong += was;
        }
        g_wrong += g_irq != t_irq();
    }
    if (draw(3u) == 0u) {
        return false;
    }
    mos8520_run(&g_m);
    compare();
    return true;
}

static void test_against_ticks(void)
{
    uint32_t irqs = 0u;

    for (uint32_t round = 0u; round < 400u; round++) {
        fresh();
        t_fresh();
        for (uint32_t i = 0u; i < 400u; i++) {
            const uint32_t reg = draw(16u);
            uint8_t v = (uint8_t)draw(256u);

            switch (draw(8u)) {
            case 0u:
                if (!pass(draw((round % 4u == 0u) ? 3000u : 60u))) {
                    continue;
                }
                break;
            case 1u: {
                const bool high = draw(4u) != 0u ? !g_t.cnt : g_t.cnt;
                const bool rises = high && !g_t.cnt;

                g_m.sp_in = g_t.sp_in = draw(2u) != 0u;
                g_t.cnt = high;
                if (rises) {
                    t_tick(true);
                }
                mos8520_cnt(&g_m, high);
                break;
            }
            case 2u:
                mos8520_run(&g_m); /* these two look at nothing else */
                if (draw(2u) != 0u) {
                    mos8520_tod(&g_m);
                    g_t.tod = g_t.stopped ? g_t.tod : (g_t.tod + 1u) & 0xFFFFFFu;
                    if (!g_t.stopped && g_t.tod == g_t.alarm) {
                        g_t.icr |= 0x04u;
                    }
                } else {
                    mos8520_flag(&g_m);
                    g_t.icr |= 0x10u;
                }
                break;
            case 3u:
            case 4u:
                g_wrong += rd(reg) != t_read(reg);
                break;
            case 5u:
                mos8520_run(&g_m);
                g_m.pins[v & 1u] = g_t.pins[v & 1u] = (uint8_t)draw(256u);
                break;
            default:
                if (reg >= MOS8520_TALO && reg <= MOS8520_TBHI) {
                    /* counts that come round while one looks */
                    v = (reg % 2u != 0u) ? (uint8_t)(draw(8u) == 0u) : (uint8_t)draw(40u);
                } else if (reg >= MOS8520_TODLO && reg <= MOS8520_TODHI) {
                    v = (uint8_t)draw(3u);
                }
                wr(reg, v);
                t_write(reg, v);
                break;
            }
            g_next = mos8520_next(&g_m);
            compare();
            irqs += g_irq;
        }
    }
    CHECK_EQ(g_wrong, 0u);
    CHECK(irqs > 10000u);
}

/* ------------------------------------------------------------------ */
/* With the manual's numbers                                           */
/* ------------------------------------------------------------------ */

static void test_examples(void)
{
    /* "count down 3 ms": 2148 of them, once, polled for */
    fresh();
    CHECK_EQ(rd(MOS8520_CRA), 0u);
    wr(MOS8520_ICR, 0x7Fu);
    wr(MOS8520_CRA, ONCE);
    wr(MOS8520_TALO, 2148u & 0xFFu);
    wr(MOS8520_TAHI, 2148u >> 8); /* which starts it */
    CHECK_EQ(rd(MOS8520_CRA), ONCE | START);
    g_now += 2148u;
    CHECK_EQ(rd(MOS8520_ICR), 0u);
    CHECK_EQ(rd(MOS8520_TALO) | rd(MOS8520_TAHI), 0u);
    g_now++;
    CHECK_EQ(rd(MOS8520_ICR), MOS8520_TA); /* and asks nobody */
    CHECK_EQ(rd(MOS8520_ICR), 0u);
    CHECK_EQ(rd(MOS8520_CRA), ONCE);
    CHECK_EQ(rd(MOS8520_TALO), 2148u & 0xFFu);
    CHECK_EQ(rd(MOS8520_TAHI), 2148u >> 8);
    g_now += 100000u;
    CHECK_EQ(rd(MOS8520_ICR), 0u);

    /* the interrupt register: set, and clear, and what is on its way */
    fresh();
    wr(MOS8520_ICR, 0x7Eu);
    wr(MOS8520_ICR, 0x81u);
    CHECK_EQ(g_next, MOS8520_NEVER);
    wr(MOS8520_TALO, 9u);
    wr(MOS8520_TAHI, 0u);
    wr(MOS8520_CRA, START);
    CHECK_EQ64(g_next, 1010u);
    g_now = 1010u;
    mos8520_run(&g_m);
    CHECK(g_irq);
    CHECK_EQ(rd(MOS8520_ICR), 0x81u);
    CHECK(!g_irq);
    CHECK_EQ64(g_next, 1020u);

    /* two timers as one of 32 bits: B counts A's */
    fresh();
    wr(MOS8520_ICR, 0x82u);
    wr(MOS8520_TALO, 99u);
    wr(MOS8520_TAHI, 0u);
    wr(MOS8520_TBLO, 49u);
    wr(MOS8520_TBHI, 0u);
    wr(MOS8520_CRB, 0x40u | START);
    wr(MOS8520_CRA, START);
    CHECK_EQ64(g_next, 1000u + 5000u);
    g_now = 5999u;
    CHECK_EQ(rd(MOS8520_TBLO), 0u);
    CHECK(!g_irq);
    g_now = 6000u;
    CHECK_EQ(rd(MOS8520_TBLO), 49u);
    CHECK(g_irq);

    /* the day's counter: held from its highest byte to its lowest */
    fresh();
    wr(MOS8520_TODHI, 0x12u);
    mos8520_tod(&g_m); /* it stands still */
    wr(MOS8520_TODMID, 0x34u);
    wr(MOS8520_TODLO, 0xFFu);
    CHECK_EQ(rd(MOS8520_TODHI), 0x12u);
    mos8520_tod(&g_m);
    CHECK_EQ(rd(MOS8520_TODMID), 0x34u);
    CHECK_EQ(rd(MOS8520_TODLO), 0xFFu);
    CHECK_EQ(rd(MOS8520_TODMID), 0x35u);
    CHECK_EQ(rd(MOS8520_TODLO), 0x00u);
    wr(MOS8520_CRB, 0x80u); /* the alarm, which cannot be read */
    wr(MOS8520_TODHI, 0x12u);
    wr(MOS8520_TODMID, 0x35u);
    wr(MOS8520_TODLO, 0x02u);
    CHECK_EQ(rd(MOS8520_ICR), MOS8520_ALARM); /* 123500 on the way there */
    wr(MOS8520_ICR, 0x84u);
    CHECK_EQ(rd(MOS8520_TODLO), 0x00u);
    mos8520_tod(&g_m);
    CHECK(!g_irq);
    mos8520_tod(&g_m);
    CHECK(g_irq);
    CHECK_EQ(rd(MOS8520_ICR), 0x84u);
    for (uint32_t i = 0u; i < 0x1000000u; i++) { /* round, and once */
        mos8520_tod(&g_m);
    }
    CHECK_EQ(rd(MOS8520_ICR), 0x84u);
    CHECK_EQ(rd(MOS8520_TODLO), 0x02u);

    /* a byte that comes in, its highest bit first */
    fresh();
    wr(MOS8520_ICR, 0x88u);
    for (uint32_t i = 0u; i < 8u; i++) {
        CHECK(!g_irq);
        mos8520_cnt(&g_m, false);
        g_m.sp_in = (0xB1u >> (7u - i) & 1u) != 0u;
        mos8520_cnt(&g_m, true);
    }
    CHECK(g_irq);
    CHECK_EQ(rd(MOS8520_SDR), 0xB1u);
    /* and the handshake of a keyboard's: SP low, for as long as it is out */
    CHECK(g_sp);
    wr(MOS8520_CRA, 0x40u);
    CHECK(!g_sp);
    wr(MOS8520_CRA, 0x00u);
    CHECK(g_sp);

    /* one that goes out: half a bit each time A comes round */
    fresh();
    wr(MOS8520_ICR, 0x88u);
    wr(MOS8520_TALO, 4u);
    wr(MOS8520_TAHI, 0u);
    wr(MOS8520_CRA, 0x40u | START);
    wr(MOS8520_SDR, 0xA5u);
    wr(MOS8520_SDR, 0x3Cu);
    for (uint32_t i = 0u; i < 16u; i++) {
        CHECK_EQ64(g_next, 1080u + ((i < 8u) ? 0u : 80u));
        g_now += 5u;
        mos8520_run(&g_m);
        CHECK_EQ(g_sp, (0xA53Cu >> (15u - i) & 1u) != 0u);
        g_now += 5u;
        mos8520_run(&g_m);
        CHECK_EQ(g_irq, i % 8u == 7u);
        if (g_irq) {
            CHECK_EQ(rd(MOS8520_ICR), 0x89u);
        }
        g_next = mos8520_next(&g_m);
    }
    CHECK_EQ(g_next, MOS8520_NEVER);

    /* the strobe is port B's, read or written, and nobody else's */
    fresh();
    for (uint32_t reg = 0u; reg < 16u; reg++) {
        const uint32_t was = g_strobes;

        (void)rd(reg);
        wr(reg, 0u);
        CHECK_EQ(g_strobes - was, (reg == MOS8520_PRB) ? 2u : 0u);
    }
    CHECK_EQ(rd(MOS8520_NONE), 0u);

    /* a reset lets go of everything */
    fresh();
    wr(MOS8520_DDRA, 0xFFu);
    wr(MOS8520_DDRB, 0x0Fu);
    CHECK_EQ(g_port[0], 0u);
    CHECK_EQ(g_port[1], 0xF0u);
    wr(MOS8520_ICR, 0x90u);
    mos8520_flag(&g_m);
    wr(MOS8520_CRA, 0x40u | START);
    CHECK(g_irq && !g_sp);
    mos8520_reset(&g_m);
    CHECK(!g_irq && g_sp);
    CHECK_EQ(g_port[0] & g_port[1], 0xFFu);
    CHECK_EQ(g_next, MOS8520_NEVER);
    for (uint32_t reg = 2u; reg < 16u; reg++) {
        const bool timer = reg >= MOS8520_TALO && reg <= MOS8520_TBHI;

        CHECK_EQ(rd(reg), timer ? 0xFFu : 0u);
    }

    /* and those that nobody listens to are not told */
    fresh();
    g_m.moved = NULL;
    g_m.strobe = NULL;
    g_m.sp = NULL;
    wr(MOS8520_PRB, 1u);
    (void)rd(MOS8520_PRB);
    (void)rd(MOS8520_ICR);
    wr(MOS8520_CRA, 0x40u);
    mos8520_cnt(&g_m, false);
    mos8520_cnt(&g_m, true);
    mos8520_reset(&g_m);
}

/* B counts how often A comes round, and A may do so once: when B's interrupt
 * is told to come, and when it does. */
static void test_told(void)
{
    uint32_t never = 0u;

    for (uint32_t i = 0u; i < 2u * 4u * 3u; i++) {
        const bool once = i % 2u != 0u;
        const uint32_t b = i / 2u % 4u;
        const uint32_t a = 7u + 13u * (i / 8u);
        uint64_t told;

        fresh();
        wr(MOS8520_ICR, SET | 2u);
        wr(MOS8520_TBLO, (uint8_t)b);
        wr(MOS8520_TBHI, 0u);
        wr(MOS8520_CRB, START | 0x40u);
        wr(MOS8520_TALO, (uint8_t)a);
        wr(MOS8520_TAHI, 0u);
        wr(MOS8520_CRA, once ? START | ONCE : START);
        told = mos8520_next(&g_m);
        for (uint32_t t = 0u; t < 400u && !g_irq; t++) {
            g_now++;
            mos8520_run(&g_m);
        }
        CHECK_EQ(g_irq, !once || b == 0u);
        CHECK_EQ64(told, g_irq ? g_now : MOS8520_NEVER);
        never += !g_irq;
    }
    CHECK_EQ(never, 9u);
}

void test_mos8520(void)
{
    test_told();
    test_against_ticks();
    test_examples();
}
