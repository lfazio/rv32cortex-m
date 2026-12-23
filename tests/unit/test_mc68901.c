/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_mc68901.c - the 68000's multi-function peripheral.
 *
 * Expected values are the MC68901 data sheet's (Motorola, January 1984),
 * by section: 3 for the interrupts, 4 for the lines, 5 for the timers, 6
 * for the serial port. The clock is the test's own, moved by hand, so a
 * time-out is asked for one period before it is due and at it.
 */

#include "tests.h"

#include "m68k/mc68901.h"

#include <string.h>

static mc68901_t g_m;
static uint64_t g_now;
static struct {
    bool on;
    uint32_t changes;
    uint32_t moved;
    uint32_t sent;
    uint8_t byte[8];
} g_out;

static uint64_t t_clock(void *ctx)
{
    CHECK(ctx == &g_out);
    return g_now;
}

static void t_irq(void *ctx, bool on)
{
    CHECK(ctx == &g_out);
    CHECK(on != g_out.on); /* called when it changes, and then only */
    g_out.on = on;
    g_out.changes++;
}

static void t_moved(void *ctx)
{
    CHECK(ctx == &g_out);
    g_out.moved++;
}

static void t_tx(void *ctx, uint8_t byte)
{
    CHECK(ctx == &g_out);
    if (g_out.sent < 8u) {
        g_out.byte[g_out.sent] = byte;
    }
    g_out.sent++;
}

static mc68901_t *fresh(void)
{
    memset(&g_out, 0, sizeof(g_out));
    g_now = 1000u; /* not zero: a time compared with a bare 0 shows */
    mc68901_init(&g_m);
    g_m.clock = t_clock;
    g_m.irq = t_irq;
    g_m.moved = t_moved;
    g_m.tx = t_tx;
    g_m.ctx = &g_out;
    mc68901_reset(&g_m);
    return &g_m;
}

static void at(uint64_t t)
{
    g_now = 1000u + t;
    mc68901_run(&g_m);
}

static uint32_t rd(uint32_t reg)
{
    return mc68901_read(&g_m, reg);
}

static void wr(uint32_t reg, uint32_t v)
{
    mc68901_write(&g_m, reg, (uint8_t)v);
}

/* Every channel enabled and let through, software end-of-interrupt or
 * not, vectors at 0x40. */
static void open_all(bool s)
{
    wr(MC68901_IERA, 0xFFu);
    wr(MC68901_IERB, 0xFFu);
    wr(MC68901_IMRA, 0xFFu);
    wr(MC68901_IMRB, 0xFFu);
    wr(MC68901_VR, 0x40u | (s ? MC68901_VR_S : 0u));
}

/* ------------------------------------------------------------------ */
/* Registers and RESET                                                 */
/* ------------------------------------------------------------------ */

static void test_registers(void)
{
    mc68901_t *const m = fresh();
    static const uint8_t k_plain[] = {MC68901_AER,  MC68901_DDR,  MC68901_IERA,
                                      MC68901_IERB, MC68901_IMRA, MC68901_IMRB,
                                      MC68901_SCR};
    uint32_t v = 0u;

    /* 2.2: RESET initializes the vector register to $0F; the lines are
     * inputs, and whatever drives them */
    CHECK_EQ(rd(MC68901_VR), 0x0Fu);
    CHECK_EQ(rd(MC68901_GPIP), 0xFFu);
    CHECK_EQ(rd(MC68901_TSR), MC68901_TSR_BE);

    for (uint32_t i = 0u; i < sizeof(k_plain); i++) {
        wr(k_plain[i], 0xA5u);
        CHECK_EQ(rd(k_plain[i]), 0xA5u);
        wr(k_plain[i], 0x5Au);
        CHECK_EQ(rd(k_plain[i]), 0x5Au);
    }
    wr(MC68901_VR, 0xFFu);
    CHECK_EQ(rd(MC68901_VR), 0xF8u); /* the channel is not the program's */
    wr(MC68901_UCR, 0xFFu);
    CHECK_EQ(rd(MC68901_UCR), 0xFEu);
    /* a pending or in-service bit is not set by writing it */
    wr(MC68901_IPRA, 0xFFu);
    wr(MC68901_IPRB, 0xFFu);
    wr(MC68901_ISRA, 0xFFu);
    wr(MC68901_ISRB, 0xFFu);
    CHECK_EQ(rd(MC68901_IPRA) | rd(MC68901_IPRB) | rd(MC68901_ISRA) | rd(MC68901_ISRB),
             0u);
    /* bit 4 of a control register resets the output and reads as zero */
    CHECK_EQ(rd(MC68901_TADR), 0u); /* 256, until it is written */
    wr(MC68901_TADR, 5u);
    m->t[0].out = true;
    m->t[1].out = true;
    wr(MC68901_TACR, 0x01u);
    CHECK(m->t[0].out);
    wr(MC68901_TACR, 0x11u);
    CHECK(!m->t[0].out && m->t[1].out);
    CHECK_EQ(rd(MC68901_TACR), 1u);
    CHECK_EQ(rd(MC68901_TBCR), 0u);
    wr(MC68901_TCDCR, 0xFFu);
    CHECK_EQ(rd(MC68901_TCDCR), 0x77u);
    CHECK_EQ(rd(99u), 0u);

    /* a machine hears of every write: any may move the next event */
    v = g_out.moved;
    wr(MC68901_IMRA, 1u);
    CHECK_EQ(g_out.moved, v + 1u);

    /* RESET: all of it gone but the timers' counts */
    at(8u); /* two counts of timer A's divide-by-4 */
    m->t[0].out = true;
    mc68901_reset(m);
    for (uint32_t i = MC68901_AER; i <= MC68901_IMRB; i++) {
        CHECK_EQ(rd(i), 0u);
    }
    CHECK_EQ(rd(MC68901_VR), 0x0Fu);
    CHECK_EQ(rd(MC68901_TACR) | rd(MC68901_TBCR) | rd(MC68901_TCDCR), 0u);
    CHECK_EQ(rd(MC68901_TADR), 3u);
    CHECK_EQ(rd(MC68901_UCR) | rd(MC68901_RSR) | rd(MC68901_SCR), 0u);
    CHECK(!m->t[0].out);
    CHECK_EQ64(mc68901_next(m), MC68901_NEVER);
    wr(MC68901_DDR, 0xFFu); /* the port's own latch too */
    CHECK_EQ(rd(MC68901_GPIP), 0u);

    /* and what mc68901_init leaves is what RESET does */
    mc68901_init(m);
    m->clock = t_clock;
    m->irq = t_irq;
    m->ctx = &g_out;
    CHECK_EQ(rd(MC68901_VR), 0x0Fu);
    CHECK_EQ(rd(MC68901_TSR), MC68901_TSR_BE);
    wr(MC68901_VR, 0x40u); /* with nobody to tell */
    CHECK_EQ(rd(MC68901_VR), 0x40u);
}

/* ------------------------------------------------------------------ */
/* Timers: section 5                                                   */
/* ------------------------------------------------------------------ */

static const uint8_t k_prescale[8] = {0u, 4u, 10u, 16u, 50u, 64u, 100u, 200u};

/* Every timer at every prescaler, for a count of 1, of 100 and of 256
 * (written 0): one time-out where the arithmetic puts it, none a clock
 * before, and the next a whole count after. */
static void test_timer_periods(void)
{
    static const uint8_t k_ch[4] = {MC68901_CH_TA, MC68901_CH_TB, MC68901_CH_TC,
                                    MC68901_CH_TD};
    static const uint16_t k_count[3] = {1u, 100u, 256u};

    for (uint32_t i = 0u; i < 4u; i++) {
        for (uint32_t p = 1u; p < 8u; p++) {
            for (uint32_t k = 0u; k < 3u; k++) {
                mc68901_t *const m = fresh();
                const uint64_t period = (uint64_t)k_count[k] * k_prescale[p];

                open_all(false);
                wr(MC68901_TADR + i, k_count[k]);
                if (i < 2u) {
                    wr(MC68901_TACR + i, p);
                } else {
                    wr(MC68901_TCDCR, (i == 2u) ? p << 4 : p);
                }
                CHECK_EQ64(mc68901_next(m), 1000u + period);
                at(period - 1u);
                CHECK(!g_out.on);
                CHECK_EQ(rd(MC68901_TADR + i), 1u);
                at(period);
                CHECK(g_out.on && m->t[i].out);
                CHECK_EQ(rd(MC68901_TADR + i), k_count[k] & 0xFFu);
                CHECK_EQ(mc68901_iack(m), 0x40u | k_ch[i]);
                CHECK(!g_out.on);
                CHECK_EQ64(mc68901_next(m), 1000u + 2u * period);
                at(2u * period - 1u);
                CHECK(!g_out.on && m->t[i].out);
                at(2u * period);
                CHECK(g_out.on && !m->t[i].out);
            }
        }
    }
}

static void test_timer_counts(void)
{
    mc68901_t *m = fresh();

    /* 5.1.1's own example: 10 and 100, a time-out every 1000 clocks and
     * an output that goes round in 2000 */
    wr(MC68901_IERA, 0x20u);
    wr(MC68901_TADR, 100u);
    CHECK_EQ(rd(MC68901_TADR), 100u);
    wr(MC68901_TACR, 2u);
    at(9u);
    CHECK_EQ(rd(MC68901_TADR), 100u);
    at(10u);
    CHECK_EQ(rd(MC68901_TADR), 99u);
    at(999u);
    CHECK_EQ(rd(MC68901_TADR), 1u);
    CHECK_EQ(rd(MC68901_IPRA), 0u);

    /* data written while it runs is for the reload and not before */
    wr(MC68901_TADR, 7u);
    CHECK_EQ(rd(MC68901_TADR), 1u);
    at(1000u);
    CHECK_EQ(rd(MC68901_IPRA), 0x20u);
    CHECK_EQ(rd(MC68901_TADR), 7u);
    /* asked late, the same: 1000, then every 70; three, so it is high */
    at(1000u + 140u + 25u);
    CHECK_EQ(rd(MC68901_TADR), 5u);
    CHECK(m->t[0].out);
    at(1000u + 210u);
    CHECK(!m->t[0].out);

    /* stopped: the count stays, the prescaler's part of the next is lost */
    at(1000u + 210u + 29u);
    wr(MC68901_TACR, 0u);
    CHECK_EQ(rd(MC68901_TADR), 5u);
    at(5000u);
    CHECK_EQ(rd(MC68901_TADR), 5u);
    CHECK_EQ64(mc68901_next(m), MC68901_NEVER);
    wr(MC68901_TACR, 3u);
    at(5000u + 15u);
    CHECK_EQ(rd(MC68901_TADR), 5u);
    at(5000u + 16u);
    CHECK_EQ(rd(MC68901_TADR), 4u);
    /* the same mode again is not a new start */
    at(5000u + 20u);
    wr(MC68901_TACR, 3u);
    at(5000u + 32u);
    CHECK_EQ(rd(MC68901_TADR), 3u);
    /* another prescaler is: the count goes on at the new rate */
    wr(MC68901_TACR, 1u);
    at(5000u + 32u + 11u);
    CHECK_EQ(rd(MC68901_TADR), 1u);
    /* what is written about the lines is nothing to a delay */
    at(5000u + 32u + 13u);
    wr(MC68901_AER, 0x18u);
    CHECK_EQ64(m->t[0].zero_at, 1000u + 5000u + 32u + 12u + 28u);
    /* stopped, data goes to the counter at once */
    wr(MC68901_TACR, 0u);
    wr(MC68901_TADR, 0u);
    CHECK_EQ(rd(MC68901_TADR), 0u);
    wr(MC68901_TACR, 1u);
    at(5000u + 32u + 13u + 1023u);
    CHECK_EQ(rd(MC68901_TADR), 1u);

    /* C and D share a control register and not a count */
    m = fresh();
    wr(MC68901_TCDR, 10u);
    wr(MC68901_TDDR, 20u);
    wr(MC68901_TCDCR, 0x12u);
    at(20u);
    CHECK_EQ(rd(MC68901_TCDR), 5u);
    CHECK_EQ(rd(MC68901_TDDR), 18u);
    wr(MC68901_TCDCR, 0x02u); /* C stopped, D not disturbed */
    at(30u);
    CHECK_EQ(rd(MC68901_TCDR), 5u);
    CHECK_EQ(rd(MC68901_TDDR), 17u);
}

/* next(): what is masked, disabled or pending already is not waited for,
 * and the soonest of the rest is. */
static void test_timer_next(void)
{
    mc68901_t *m = fresh();

    wr(MC68901_TADR, 10u);
    wr(MC68901_TCDR, 20u);
    wr(MC68901_TACR, 1u);
    wr(MC68901_TCDCR, 0x10u);
    CHECK_EQ64(mc68901_next(m), MC68901_NEVER);
    wr(MC68901_IERA, 0x20u);
    CHECK_EQ64(mc68901_next(m), MC68901_NEVER);
    wr(MC68901_IMRA, 0x20u);
    CHECK_EQ64(mc68901_next(m), 1040u);
    wr(MC68901_IERB, 0x20u);
    wr(MC68901_IMRB, 0x20u);
    CHECK_EQ64(mc68901_next(m), 1040u);
    at(40u);
    CHECK_EQ64(mc68901_next(m), 1080u); /* C's: A's is pending */
    {
        const uint32_t was = g_out.moved;

        CHECK_EQ(mc68901_iack(m), 0x0Du);
        CHECK_EQ(g_out.moved, was + 1u);
    }
    CHECK_EQ64(mc68901_next(m), 1080u);
    at(80u);
    CHECK_EQ64(mc68901_next(m), MC68901_NEVER);

    /* RESET's $0F has S set, so A is in service: out of it */
    CHECK_EQ(mc68901_iack(m), MC68901_SPURIOUS);
    CHECK_EQ(rd(MC68901_ISRA), 0x20u);
    wr(MC68901_VR, 0u);
    /* the acknowledge itself brings the time up: A's third, over C's,
     * which was all that was pending */
    CHECK_EQ(mc68901_iack(m), 0x0Du);
    g_now = 1000u + 120u;
    CHECK_EQ(mc68901_iack(m), 0x0Du);
    CHECK_EQ(mc68901_iack(m), 0x05u);

    /* an even channel, with the vector register as RESET left it */
    m = fresh();
    wr(MC68901_IERB, 0x10u);
    wr(MC68901_IMRB, 0x10u);
    wr(MC68901_TDDR, 1u);
    wr(MC68901_TCDCR, 0x01u);
    g_now += 4u;
    CHECK_EQ(mc68901_iack(m), 0x04u);
    /* and a register read, though nothing ran the device since */
    wr(MC68901_VR, 0u);
    g_now += 4u;
    CHECK(!g_out.on);
    CHECK_EQ(rd(MC68901_IPRB), 0x10u);
    CHECK(g_out.on);
    /* or a write: stopping it now is stopping it after its time-out */
    wr(MC68901_IPRB, 0u);
    g_now += 5u;
    wr(MC68901_TCDCR, 0u);
    CHECK_EQ(rd(MC68901_IPRB), 0x10u);
}

/* 5.1.3: an event is the edge the active edge register names, the
 * prescaler has no part in it, and the line's own channel answers for the
 * input and no longer for the line. */
static void test_event_count(void)
{
    for (uint32_t i = 0u; i < 2u; i++) {
        for (uint32_t rising = 0u; rising < 2u; rising++) {
            mc68901_t *const m = fresh();
            void (*const pin)(mc68901_t *, bool) =
                (i == 0u) ? mc68901_set_tai : mc68901_set_tbi;
            const uint32_t line = (i == 0u) ? 4u : 3u;
            const uint32_t ch = (i == 0u) ? MC68901_CH_I4 : MC68901_CH_I3;
            const uint32_t mask = (i == 0u) ? 0x20u : 0x01u;

            pin(m, rising == 0u);
            wr(MC68901_AER, rising << line);
            wr(MC68901_IERA, mask);
            wr(MC68901_IMRA, mask);
            wr(MC68901_IERB, 0xFFu);
            wr(MC68901_TADR + i, 3u);
            wr(MC68901_TACR + i, 8u);
            wr(MC68901_IPRB, 0u);
            for (uint32_t n = 0u; n < 7u; n++) {
                pin(m, rising != 0u); /* the edge */
                CHECK_EQ(rd(MC68901_TADR + i), 3u - (n + 1u) % 3u);
                CHECK_EQ(rd(MC68901_IPRA), ((n % 3u) == 2u) ? mask : 0u);
                CHECK_EQ(rd(MC68901_IPRB), 1u << ch);
                CHECK(g_out.on == ((n % 3u) == 2u));
                CHECK(m->t[i].out == (((n + 1u) / 3u) % 2u != 0u));
                wr(MC68901_IPRA, 0u);
                wr(MC68901_IPRB, 0u);
                pin(m, rising == 0u); /* and the way back is not one */
                CHECK_EQ(rd(MC68901_IPRB), 0u);
            }
            /* data written meanwhile waits for the reload */
            wr(MC68901_TADR + i, 9u);
            CHECK_EQ(rd(MC68901_TADR + i), 2u);
            pin(m, rising != 0u);
            pin(m, rising == 0u);
            pin(m, rising != 0u);
            CHECK_EQ(rd(MC68901_TADR + i), 9u);
            /* the other lines are still themselves, and no event */
            wr(MC68901_IPRB, 0u);
            mc68901_set_input(m, 0u, false);
            CHECK_EQ(rd(MC68901_IPRB), 1u << MC68901_CH_I0);
            CHECK_EQ(rd(MC68901_TADR + i), 9u);
            /* the line itself raises nothing now, and does once it is
             * the line's again */
            wr(MC68901_IPRB, 0u);
            mc68901_set_input(m, line, rising == 0u);
            mc68901_set_input(m, line, rising != 0u);
            CHECK_EQ(rd(MC68901_IPRB), 0u);
            wr(MC68901_TACR + i, 0u);
            wr(MC68901_IPRB, 0u);
            mc68901_set_input(m, line, rising == 0u);
            CHECK_EQ(rd(MC68901_IPRB), 0u);
            mc68901_set_input(m, line, rising != 0u);
            CHECK_EQ(rd(MC68901_IPRB), 1u << ch);
            CHECK_EQ64(mc68901_next(m), MC68901_NEVER);
        }
    }
    {
        /* The mode moves the detector from the line, high, to the input,
         * low: an edge, which asks for its interrupt (5.1.2 says as much
         * of the pulse mode) and is no event to count. */
        mc68901_t *const m = fresh();
        uint32_t was;

        mc68901_set_tai(m, false);
        wr(MC68901_IERB, 0xFFu);
        wr(MC68901_TADR, 5u);
        wr(MC68901_TACR, 8u);
        CHECK_EQ(rd(MC68901_IPRB), 1u << MC68901_CH_I4);
        CHECK_EQ(rd(MC68901_TADR), 5u);
        was = g_out.moved;
        mc68901_set_tai(m, true);
        CHECK_EQ(g_out.moved, was + 1u);
    }
    {
        /* changing the edge bit is an edge, and counts */
        mc68901_t *const m = fresh();

        mc68901_set_tbi(m, true);
        wr(MC68901_TBDR, 5u);
        wr(MC68901_TBCR, 8u);
        CHECK_EQ(rd(MC68901_TBDR), 5u);
        wr(MC68901_AER, 0x08u);
        CHECK_EQ(rd(MC68901_TBDR), 4u);
        wr(MC68901_AER, 0x00u);
        CHECK_EQ(rd(MC68901_TBDR), 4u);
        /* another line's is not, for either timer; and an event's
         * interrupt is out as it happens */
        mc68901_set_tai(m, true);
        wr(MC68901_TADR, 1u);
        wr(MC68901_TACR, 8u);
        wr(MC68901_AER, 0x01u);
        CHECK_EQ(rd(MC68901_TBDR), 4u);
        CHECK(!m->t[0].out);
        wr(MC68901_IERA, 0x20u);
        wr(MC68901_IMRA, 0x20u);
        mc68901_set_tai(m, false);
        CHECK(g_out.on);
    }
}

/* 5.1.2: the prescaler runs while the input is active, and the interrupt
 * is on the edge that ends it. */
static void test_pulse_width(void)
{
    for (uint32_t i = 0u; i < 2u; i++) {
        for (uint32_t high = 0u; high < 2u; high++) {
            mc68901_t *const m = fresh();
            void (*const pin)(mc68901_t *, bool) =
                (i == 0u) ? mc68901_set_tai : mc68901_set_tbi;
            const uint32_t line = (i == 0u) ? 4u : 3u;
            const uint32_t ch = (i == 0u) ? MC68901_CH_I4 : MC68901_CH_I3;

            pin(m, high == 0u);
            wr(MC68901_AER, high << line);
            wr(MC68901_IERB, 1u << ch);
            wr(MC68901_IERA, 0x21u);
            wr(MC68901_TADR + i, 0u);
            wr(MC68901_TACR + i, 10u); /* pulse, divide by 10 */
            wr(MC68901_IPRB, 0u);
            at(500u);
            CHECK_EQ(rd(MC68901_TADR + i), 0u);
            pin(m, high != 0u);
            CHECK_EQ(rd(MC68901_IPRB), 0u); /* its start asks nothing */
            at(500u + 1234u);
            CHECK_EQ(rd(MC68901_TADR + i), 256u - 123u);
            pin(m, high == 0u);
            CHECK_EQ(rd(MC68901_IPRB), 1u << ch);
            CHECK_EQ(rd(MC68901_IPRA), 0u);
            at(9000u);
            CHECK_EQ(rd(MC68901_TADR + i), 256u - 123u);
            /* reloaded by writing the data, the mode as it is */
            wr(MC68901_TADR + i, 2u);
            CHECK_EQ(rd(MC68901_TADR + i), 2u);
            pin(m, high != 0u);
            at(9000u + 19u);
            CHECK_EQ(rd(MC68901_IPRA), 0u);
            at(9000u + 20u);
            CHECK_EQ(rd(MC68901_IPRA), (i == 0u) ? 0x20u : 0x01u);
            /* a pulse that ends with nobody having looked: over the
             * end of the count and 5 into the next */
            pin(m, high == 0u);
            wr(MC68901_IPRA, 0u);
            pin(m, high != 0u);
            g_now += 25u;
            pin(m, high == 0u);
            CHECK_EQ(rd(MC68901_TADR + i), 2u);
            CHECK_EQ(rd(MC68901_IPRA), (i == 0u) ? 0x20u : 0x01u);
            pin(m, high != 0u);
            /* the edge register alone stops it too */
            wr(MC68901_AER, (high ^ 1u) << line);
            CHECK_EQ64(m->t[i].running, 0u);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Interrupts: section 3                                               */
/* ------------------------------------------------------------------ */

/* Every channel in turn made to happen, through the pending register's
 * own rule: what raises it here is the channel's own source. */
static void raise(mc68901_t *m, uint32_t ch)
{
    static const int8_t k_line[MC68901_CHANNELS] = {0,  1,  2,  3,  -1, -1, 4, 5,
                                                    -1, -1, -1, -1, -1, -1, 6, 7};

    if (k_line[ch] >= 0) {
        mc68901_set_input(m, (uint32_t)k_line[ch], true);
        mc68901_set_input(m, (uint32_t)k_line[ch], false);
        return;
    }
    switch (ch) {
    case MC68901_CH_TA:
    case MC68901_CH_TB: {
        const uint32_t i = (ch == MC68901_CH_TA) ? 0u : 1u;

        wr(MC68901_TADR + i, 1u);
        wr(MC68901_TACR + i, 1u);
        at(g_now - 1000u + 4u);
        wr(MC68901_TACR + i, 0u);
        break;
    }
    case MC68901_CH_TC:
    case MC68901_CH_TD:
        wr((ch == MC68901_CH_TC) ? MC68901_TCDR : MC68901_TDDR, 1u);
        wr(MC68901_TCDCR, (ch == MC68901_CH_TC) ? 0x10u : 0x01u);
        at(g_now - 1000u + 4u);
        wr(MC68901_TCDCR, 0u);
        break;
    default:
        /* the serial port's are its own test's */
        break;
    }
}

static bool serial(uint32_t ch)
{
    return ch >= MC68901_CH_TX_ERROR && ch <= MC68901_CH_RX_FULL;
}

static void test_interrupt_pairs(void)
{
    /* two at once: the higher first, and while it is in service only what
     * is higher still gets through */
    for (uint32_t a = 0u; a < MC68901_CHANNELS; a++) {
        for (uint32_t b = 0u; b < MC68901_CHANNELS; b++) {
            const uint32_t hi = (a > b) ? a : b;
            const uint32_t lo = (a > b) ? b : a;

            if (a == b || serial(a) || serial(b)) {
                continue;
            }
            for (uint32_t s = 0u; s < 2u; s++) {
                mc68901_t *const m = fresh();

                open_all(s != 0u);
                raise(m, a);
                raise(m, b);
                CHECK(g_out.on);
                CHECK_EQ(mc68901_iack(m), 0x40u | hi);
                CHECK_EQ(rd(MC68901_ISRA) << 8 | rd(MC68901_ISRB), s ? 1u << hi : 0u);
                CHECK_EQ(rd(MC68901_IPRA) << 8 | rd(MC68901_IPRB), 1u << lo);
                /* in service, it holds the lower back; automatic, not */
                CHECK(g_out.on == (s == 0u));
                if (s != 0u) {
                    CHECK_EQ(mc68901_iack(m), MC68901_SPURIOUS);
                    raise(m, hi); /* itself again: not either */
                    CHECK(!g_out.on);
                    wr(MC68901_IPRA, 0xFFu & ~((1u << hi) >> 8));
                    wr(MC68901_IPRB, 0xFFu & ~(1u << hi));
                    /* ended by a 0 written there, the others by 1s kept */
                    wr(MC68901_ISRA, 0xFFu & ~((1u << hi) >> 8));
                    wr(MC68901_ISRB, 0xFFu & ~(1u << hi));
                    CHECK(g_out.on);
                }
                CHECK_EQ(mc68901_iack(m), 0x40u | lo);
                CHECK(!g_out.on);
                CHECK_EQ(mc68901_iack(m), MC68901_SPURIOUS);
                if (s != 0u) { /* nested the other way */
                    raise(m, hi);
                    CHECK(g_out.on);
                    CHECK_EQ(mc68901_iack(m), 0x40u | hi);
                    CHECK_EQ(rd(MC68901_ISRA) << 8 | rd(MC68901_ISRB),
                             (1u << hi) | (1u << lo));
                    /* each half of the register is its own */
                    wr(MC68901_ISRA, 0xFFu);
                    wr(MC68901_ISRB, 0xFFu);
                    CHECK_EQ(rd(MC68901_ISRA) << 8 | rd(MC68901_ISRB),
                             (1u << hi) | (1u << lo));
                    wr(MC68901_ISRA, 0u);
                    CHECK_EQ(rd(MC68901_ISRA) << 8 | rd(MC68901_ISRB),
                             ((1u << hi) | (1u << lo)) & 0xFFu);
                    wr(MC68901_ISRB, 0u);
                    raise(m, hi);
                    CHECK_EQ(mc68901_iack(m), 0x40u | hi);
                    /* leaving software end-of-interrupt ends them all */
                    wr(MC68901_VR, 0x40u);
                    CHECK_EQ(rd(MC68901_ISRA) << 8 | rd(MC68901_ISRB), 0u);
                }
            }
        }
    }
}

static void test_interrupt_masks(void)
{
    for (uint32_t ch = 0u; ch < MC68901_CHANNELS; ch++) {
        const uint32_t bit = 1u << ch;
        mc68901_t *m = fresh();

        if (serial(ch)) {
            continue;
        }
        /* 3.3.1: disabled, it is not even remembered */
        open_all(true);
        wr(MC68901_IERA, 0xFFu & ~(bit >> 8));
        wr(MC68901_IERB, 0xFFu & ~bit);
        raise(m, ch);
        CHECK_EQ(rd(MC68901_IPRA) << 8 | rd(MC68901_IPRB), 0u);
        CHECK(!g_out.on);

        /* 3.3.3: masked, it is pending and says nothing until it is not */
        m = fresh();
        open_all(true);
        wr(MC68901_IMRA, 0xFFu & ~(bit >> 8));
        wr(MC68901_IMRB, 0xFFu & ~bit);
        raise(m, ch);
        CHECK_EQ(rd(MC68901_IPRA) << 8 | rd(MC68901_IPRB), bit);
        CHECK(!g_out.on);
        CHECK_EQ(mc68901_iack(m), MC68901_SPURIOUS);
        wr(MC68901_IMRA, 0xFFu);
        wr(MC68901_IMRB, 0xFFu);
        CHECK(g_out.on);

        /* disabling a channel drops its request, and not its service */
        wr(MC68901_IERA, 0xFFu & ~(bit >> 8));
        wr(MC68901_IERB, 0xFFu & ~bit);
        CHECK(!g_out.on);
        CHECK_EQ(rd(MC68901_IPRA) << 8 | rd(MC68901_IPRB), 0u);
        wr(MC68901_IERA, 0xFFu);
        wr(MC68901_IERB, 0xFFu);
        CHECK(!g_out.on);
        raise(m, ch);
        CHECK_EQ(mc68901_iack(m), 0x40u | ch);
        wr(MC68901_IERA, 0u);
        wr(MC68901_IERB, 0u);
        CHECK_EQ(rd(MC68901_ISRA) << 8 | rd(MC68901_ISRB), bit);
        mc68901_reset(m);
        CHECK_EQ(rd(MC68901_ISRA) << 8 | rd(MC68901_ISRB), 0u);
    }
    {
        /* RESET takes the request away */
        mc68901_t *const m = fresh();

        open_all(false);
        raise(m, MC68901_CH_I7);
        CHECK(g_out.on);
        mc68901_reset(m);
        CHECK(!g_out.on);
        CHECK_EQ(g_out.changes, 2u);
    }
}

/* ------------------------------------------------------------------ */
/* The lines: section 4                                                */
/* ------------------------------------------------------------------ */

static void test_lines(void)
{
    static const uint8_t k_ch[8] = {MC68901_CH_I0, MC68901_CH_I1, MC68901_CH_I2,
                                    MC68901_CH_I3, MC68901_CH_I4, MC68901_CH_I5,
                                    MC68901_CH_I6, MC68901_CH_I7};

    for (uint32_t i = 0u; i < 8u; i++) {
        mc68901_t *const m = fresh();
        const uint32_t ch = 1u << k_ch[i];

        open_all(false);
        mc68901_set_input(m, i, true);
        CHECK_EQ(rd(MC68901_IPRA) << 8 | rd(MC68901_IPRB), 0u);
        mc68901_set_input(m, i, false); /* active edge 0: one to zero */
        CHECK_EQ(rd(MC68901_GPIP), 0xFFu & ~(1u << i));
        CHECK_EQ(rd(MC68901_IPRA) << 8 | rd(MC68901_IPRB), ch);
        wr(MC68901_IPRA, 0u);
        wr(MC68901_IPRB, 0u);
        mc68901_set_input(m, i, false); /* a level is not an edge */
        mc68901_set_input(m, i, true);
        CHECK_EQ(rd(MC68901_IPRA) << 8 | rd(MC68901_IPRB), 0u);
        /* high, and the edge asked for becomes zero to one: the detector's
         * input falls, and so it is one */
        wr(MC68901_AER, 1u << i);
        CHECK_EQ(rd(MC68901_IPRA) << 8 | rd(MC68901_IPRB), ch);
        wr(MC68901_IPRA, 0u);
        wr(MC68901_IPRB, 0u);
        mc68901_set_input(m, i, false);
        CHECK_EQ(rd(MC68901_IPRA) << 8 | rd(MC68901_IPRB), 0u);
        mc68901_set_input(m, i, true);
        CHECK_EQ(rd(MC68901_IPRA) << 8 | rd(MC68901_IPRB), ch);
        wr(MC68901_IPRA, 0u);
        wr(MC68901_IPRB, 0u);

        /* an output is what was written, whatever is outside, and the
         * others are not touched by the write */
        wr(MC68901_AER, 0u);
        wr(MC68901_GPIP, 0u);
        CHECK_EQ(rd(MC68901_GPIP), 0xFFu);
        wr(MC68901_IPRA, 0u);
        wr(MC68901_IPRB, 0u);
        wr(MC68901_DDR, 1u << i);
        CHECK_EQ(rd(MC68901_GPIP), 0xFFu & ~(1u << i));
        CHECK_EQ(rd(MC68901_IPRA) << 8 | rd(MC68901_IPRB), ch); /* it fell */
        wr(MC68901_GPIP, 0xFFu);
        CHECK_EQ(rd(MC68901_GPIP), 0xFFu);
        mc68901_set_input(m, i, false);
        CHECK_EQ(rd(MC68901_GPIP), 0xFFu);
        /* and falls when it is written to */
        wr(MC68901_IPRA, 0u);
        wr(MC68901_IPRB, 0u);
        wr(MC68901_GPIP, 0u);
        CHECK_EQ(rd(MC68901_IPRA) << 8 | rd(MC68901_IPRB), ch);
    }
}

/* ------------------------------------------------------------------ */
/* The serial port: section 6                                          */
/* ------------------------------------------------------------------ */

/* 9600 baud on the ST: timer D, 4 x 2, the output two time-outs a period,
 * and the port's own 16: 256 clocks a bit. */
static void serial_on(uint32_t ucr)
{
    wr(MC68901_TDDR, 2u);
    wr(MC68901_TCDCR, 1u);
    wr(MC68901_UCR, ucr);
    wr(MC68901_IERA, 0x1Eu);
    wr(MC68901_IMRA, 0x1Eu);
}

#define RXF 0x10u
#define RXE 0x08u
#define TXE 0x04u
#define TXR 0x02u

static void test_transmit(void)
{
    mc68901_t *m = fresh();

    serial_on(0x88u); /* 16, 8 bits, one stop: ten bits a character */
    wr(MC68901_TSR, MC68901_TSR_TE);
    CHECK_EQ(rd(MC68901_TSR), MC68901_TSR_BE | MC68901_TSR_TE);
    CHECK_EQ(rd(MC68901_IPRA), 0u);

    /* the first goes straight to the shift register, and the buffer is
     * empty again; the second waits there */
    wr(MC68901_UDR, 0x55u);
    CHECK_EQ(rd(MC68901_IPRA), TXE);
    CHECK_EQ(rd(MC68901_TSR), MC68901_TSR_BE | MC68901_TSR_TE);
    wr(MC68901_IPRA, 0u);
    wr(MC68901_UDR, 0xAAu);
    CHECK_EQ(rd(MC68901_IPRA), 0u);
    CHECK_EQ(rd(MC68901_TSR), MC68901_TSR_TE);
    CHECK_EQ64(mc68901_next(m), 1000u + 2560u);
    at(2559u);
    CHECK_EQ(g_out.sent, 0u);
    at(2560u);
    CHECK_EQ(g_out.sent, 1u);
    CHECK_EQ(g_out.byte[0], 0x55u);
    CHECK_EQ(rd(MC68901_IPRA), TXE);
    wr(MC68901_IPRA, 0u);
    at(5119u);
    CHECK_EQ(g_out.sent, 1u);
    /* nothing after it: an underrun, on the error channel, cleared by
     * reading the status */
    at(5120u);
    CHECK_EQ(g_out.sent, 2u);
    CHECK_EQ(g_out.byte[1], 0xAAu);
    CHECK_EQ(rd(MC68901_IPRA), TXR);
    CHECK_EQ(rd(MC68901_TSR), MC68901_TSR_BE | MC68901_TSR_UE | MC68901_TSR_TE);
    CHECK_EQ(rd(MC68901_TSR), MC68901_TSR_BE | MC68901_TSR_TE);

    /* disabled in the middle of a character: it is finished, the one in
     * the buffer is not sent, and END says when */
    wr(MC68901_IPRA, 0u);
    wr(MC68901_UDR, 1u);
    wr(MC68901_UDR, 2u);
    wr(MC68901_IPRA, 0u);
    wr(MC68901_TSR, 0u);
    CHECK_EQ(rd(MC68901_TSR), 0u);
    at(5120u + 2560u);
    CHECK_EQ(g_out.sent, 3u);
    CHECK_EQ(rd(MC68901_TSR), MC68901_TSR_END);
    CHECK_EQ(rd(MC68901_IPRA), TXR);
    at(50000u);
    CHECK_EQ(g_out.sent, 3u);
    /* enabled again: END goes, and the buffer's is sent */
    wr(MC68901_TSR, MC68901_TSR_TE);
    CHECK_EQ(rd(MC68901_TSR), MC68901_TSR_BE | MC68901_TSR_TE);
    at(50000u + 2560u);
    CHECK_EQ(g_out.sent, 4u);
    CHECK_EQ(g_out.byte[3], 2u);
    /* disabled with nothing going: END at once, UE gone */
    wr(MC68901_IPRA, 0u);
    wr(MC68901_TSR, 0u);
    CHECK_EQ(rd(MC68901_TSR), MC68901_TSR_BE | MC68901_TSR_END);
    CHECK_EQ(rd(MC68901_IPRA), TXR);
    /* and it stays END until it is enabled, and is asked for once */
    wr(MC68901_IPRA, 0u);
    wr(MC68901_TSR, 0x02u);
    CHECK_EQ(rd(MC68901_TSR), MC68901_TSR_BE | MC68901_TSR_END | 0x02u);
    CHECK_EQ(rd(MC68901_IPRA), 0u);

    /* late, a run of them comes out in one call and in order */
    m = fresh();
    serial_on(0x88u);
    wr(MC68901_UDR, 7u); /* loaded before it is enabled */
    CHECK_EQ(rd(MC68901_TSR), 0u);
    wr(MC68901_TSR, MC68901_TSR_TE);
    wr(MC68901_UDR, 8u);
    at(100000u);
    CHECK_EQ(g_out.sent, 2u);
    CHECK_EQ(g_out.byte[0], 7u);
    CHECK_EQ(g_out.byte[1], 8u);

    /* no clock, no character, until there is one */
    m = fresh();
    wr(MC68901_UCR, 0x88u);
    wr(MC68901_TSR, MC68901_TSR_TE);
    wr(MC68901_UDR, 0x31u);
    at(100000u);
    CHECK_EQ(g_out.sent, 0u);
    CHECK_EQ(rd(MC68901_TSR), MC68901_TSR_TE);
    wr(MC68901_TDDR, 2u);
    wr(MC68901_TCDCR, 1u);
    at(100000u + 2559u);
    CHECK_EQ(g_out.sent, 0u);
    at(100000u + 2560u);
    CHECK_EQ(g_out.sent, 1u);
    (void)m;
}

/* The formats: 5 to 8 bits, parity, and 1, 1 1/2 and 2 stop bits, and the
 * clock not divided. */
static void test_frames(void)
{
    static const struct {
        uint8_t ucr;
        uint8_t got; /* of 0xFF */
        uint16_t clocks;
    } k[] = {
        {0x88u, 0xFFu, 10u * 256u},      {0x98u, 0xFFu, 11u * 256u},
        {0x90u, 0xFFu, 21u * 128u},      {0x8Cu, 0xFFu, 11u * 256u},
        {0xA8u, 0x7Fu, 9u * 256u},       {0xC8u, 0x3Fu, 8u * 256u},
        {0xE8u, 0x1Fu, 7u * 256u},       {0x08u, 0xFFu, 10u * 16u},
        {0xBCu, 0x7Fu, 11u * 256u},      {0x80u, 0xFFu, 8u * 256u},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        (void)fresh();
        serial_on(k[i].ucr);
        wr(MC68901_TSR, MC68901_TSR_TE);
        wr(MC68901_UDR, 0xFFu);
        at(k[i].clocks - 1u);
        CHECK_EQ(g_out.sent, 0u);
        at(k[i].clocks);
        CHECK_EQ(g_out.sent, 1u);
        CHECK_EQ(g_out.byte[0], k[i].got);
    }
}

static void test_receive(void)
{
    mc68901_t *m = fresh();

    serial_on(0x88u);
    CHECK(!mc68901_rx_ready(m));
    mc68901_rx(m, 0x11u); /* off: lost */
    CHECK_EQ(rd(MC68901_RSR), 0u);
    wr(MC68901_RSR, MC68901_RSR_RE);
    CHECK(mc68901_rx_ready(m));
    mc68901_rx(m, 0x22u);
    CHECK(g_out.on);
    CHECK_EQ(rd(MC68901_RSR), MC68901_RSR_BF | MC68901_RSR_RE);
    CHECK_EQ(rd(MC68901_IPRA), RXF);
    CHECK(!mc68901_rx_ready(m));
    wr(MC68901_RSR, MC68901_RSR_SS | MC68901_RSR_RE); /* still full */
    CHECK_EQ(rd(MC68901_RSR), MC68901_RSR_BF | MC68901_RSR_SS | MC68901_RSR_RE);
    wr(MC68901_RSR, MC68901_RSR_RE);
    CHECK_EQ(rd(MC68901_UDR), 0x22u);
    CHECK_EQ(rd(MC68901_RSR), MC68901_RSR_RE);
    /* the next takes the time of a character to come */
    CHECK(!mc68901_rx_ready(m));
    at(2559u);
    CHECK(!mc68901_rx_ready(m));
    at(2560u);
    CHECK(mc68901_rx_ready(m));

    /* 6.2.1: an overrun keeps the first, and shows only once it is read;
     * then nothing is taken in until the status has been */
    wr(MC68901_IPRA, 0u);
    mc68901_rx(m, 0x33u);
    mc68901_rx(m, 0x44u);
    CHECK_EQ(rd(MC68901_RSR), MC68901_RSR_BF | MC68901_RSR_RE);
    CHECK_EQ(rd(MC68901_IPRA), RXF);
    wr(MC68901_IPRA, 0u);
    CHECK_EQ(rd(MC68901_UDR), 0x33u);
    CHECK_EQ(rd(MC68901_IPRA), RXE);
    at(9000u);
    CHECK(!mc68901_rx_ready(m));
    mc68901_rx(m, 0x55u);
    CHECK_EQ(rd(MC68901_RSR), MC68901_RSR_OE | MC68901_RSR_RE);
    CHECK_EQ(rd(MC68901_RSR), MC68901_RSR_RE);
    CHECK(mc68901_rx_ready(m));
    mc68901_rx(m, 0x66u);
    CHECK_EQ(rd(MC68901_UDR), 0x66u);
    CHECK_EQ(rd(MC68901_RSR), MC68901_RSR_RE); /* once */

    /* one lost is still owed after a write that keeps the receiver on */
    mc68901_rx(m, 0x77u);
    mc68901_rx(m, 0x78u);
    wr(MC68901_RSR, MC68901_RSR_RE);
    CHECK_EQ(rd(MC68901_UDR), 0x77u);
    CHECK_EQ(rd(MC68901_RSR), MC68901_RSR_OE | MC68901_RSR_RE);

    /* the error's channel off, it comes on the other's */
    wr(MC68901_IERA, 0x10u);
    mc68901_rx(m, 1u);
    mc68901_rx(m, 2u);
    wr(MC68901_IPRA, 0u);
    (void)rd(MC68901_UDR);
    CHECK_EQ(rd(MC68901_IPRA), RXF);

    /* disabling clears every flag, and what was lost with them */
    mc68901_rx(m, 1u);
    (void)rd(MC68901_RSR);
    mc68901_rx(m, 1u);
    mc68901_rx(m, 2u);
    wr(MC68901_RSR, MC68901_RSR_SS);
    CHECK_EQ(rd(MC68901_RSR), MC68901_RSR_SS);
    wr(MC68901_RSR, 0u);
    CHECK_EQ(rd(MC68901_RSR), 0u);
    wr(MC68901_RSR, MC68901_RSR_RE);
    (void)rd(MC68901_UDR);
    CHECK_EQ(rd(MC68901_RSR), MC68901_RSR_RE);
    /* the flags are not a program's to write */
    wr(MC68901_RSR, 0xFDu);
    CHECK_EQ(rd(MC68901_RSR), MC68901_RSR_RE);
    wr(MC68901_TSR, 0xFFu & ~6u);
    CHECK_EQ(rd(MC68901_TSR), MC68901_TSR_BE | 0x29u);

    /* a stopped clock brings nothing */
    wr(MC68901_TCDCR, 0u);
    at(90000u);
    CHECK(!mc68901_rx_ready(m));

    /* seven bits; and H and L together: what is sent comes back */
    m = fresh();
    serial_on(0xA8u);
    wr(MC68901_RSR, MC68901_RSR_RE);
    mc68901_rx(m, 0xC1u);
    CHECK_EQ(rd(MC68901_UDR), 0x41u);
    wr(MC68901_TSR, 7u);
    wr(MC68901_UDR, 0xD2u);
    at(9u * 256u);
    CHECK_EQ(g_out.sent, 0u);
    CHECK_EQ(rd(MC68901_RSR), MC68901_RSR_BF | MC68901_RSR_RE);
    CHECK_EQ(rd(MC68901_UDR), 0x52u);
}

/* ------------------------------------------------------------------ */
/* In a memory map                                                     */
/* ------------------------------------------------------------------ */

static void test_bus_side(void)
{
    mc68901_t *const m = fresh();
    uint32_t v = 0u;

    CHECK(mc68901_dev_ops.write(m, 5u, 1u, 0xA5u) == EMU_FAULT_NONE);
    CHECK_EQ(rd(MC68901_DDR), 0xA5u);
    CHECK(mc68901_dev_ops.write(m, 4u, 1u, 0x11u) == EMU_FAULT_NONE);
    CHECK_EQ(rd(MC68901_DDR), 0xA5u);
    CHECK(mc68901_dev_ops.write(m, 4u, 2u, 0x1122u) == EMU_FAULT_NONE);
    CHECK_EQ(rd(MC68901_DDR), 0x22u);
    CHECK(mc68901_dev_ops.read(m, 5u, 1u, &v) == EMU_FAULT_NONE);
    CHECK_EQ(v, 0x22u);
    CHECK(mc68901_dev_ops.read(m, 4u, 1u, &v) == EMU_FAULT_NONE);
    CHECK_EQ(v, 0xFFu);
    CHECK(mc68901_dev_ops.read(m, 4u, 2u, &v) == EMU_FAULT_NONE);
    CHECK_EQ(v, 0xFF22u);
    /* the last register is the serial data, at 2F */
    CHECK_EQ(2u * MC68901_UDR + 1u, 0x2Fu);
    for (uint32_t i = 0u; i < MC68901_CHANNELS; i++) {
        for (uint32_t j = 0u; j < i; j++) {
            CHECK(strcmp(mc68901_channel_name(i), mc68901_channel_name(j)) != 0);
        }
    }
    CHECK(strcmp(mc68901_channel_name(MC68901_CHANNELS), "?") == 0);
}

void test_mc68901(void)
{
    test_registers();
    test_timer_periods();
    test_timer_counts();
    test_timer_next();
    test_event_count();
    test_pulse_width();
    test_interrupt_pairs();
    test_interrupt_masks();
    test_lines();
    test_transmit();
    test_frames();
    test_receive();
    test_bus_side();
}
