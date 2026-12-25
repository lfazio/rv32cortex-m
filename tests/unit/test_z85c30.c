/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_z85c30.c - Zilog's serial controller, its asynchronous half.
 *
 * Expected values are the SCC/ESCC User's Manual's, by section. The clock
 * is the test's own, moved by hand: a character is looked for one period
 * before it is due and at it. The clocks are round numbers, so that a bit
 * lasts a whole number of PCLK's periods and nothing here is rounded.
 */

#include "tests.h"

#include "m68k/z85c30.h"

#include <string.h>

#define A Z85C30_A
#define B Z85C30_B
#define PCLK 8000000u

/* Read register 0 and 1, and read register 3. */
#define RX 0x01u
#define ZERO 0x02u
#define EMPTY 0x04u
#define EOM 0x40u
#define BREAK 0x80u
#define SENT 0x01u
#define PARITY 0x10u
#define OVERRUN 0x20u
#define FRAMING 0x40u

/* Commands. */
#define RESET_EXT 0x10u
#define NEXT_RX 0x20u
#define RESET_TX 0x28u
#define RESET_ERROR 0x30u
#define RESET_IUS 0x38u

static z85c30_t g_z;
static uint64_t g_now;
static struct {
    uint32_t moved;
    uint32_t sent;
    uint8_t byte[16];
    uint32_t ch[16];
} g_out;

static uint64_t t_clock(void *ctx)
{
    CHECK(ctx == &g_out);
    return g_now;
}

static void t_moved(void *ctx)
{
    CHECK(ctx == &g_out);
    g_out.moved++;
}

static void t_tx(void *ctx, uint32_t ch, uint8_t byte)
{
    CHECK(ctx == &g_out);
    if (g_out.sent < 16u) {
        g_out.byte[g_out.sent] = byte;
        g_out.ch[g_out.sent] = ch;
    }
    g_out.sent++;
}

static uint32_t rd(uint32_t ch, uint32_t reg)
{
    if (reg != 0u) {
        z85c30_write(&g_z, ch, false, (uint8_t)((reg & 7u) | (reg >= 8u ? 8u : 0u)));
    }
    return z85c30_read(&g_z, ch, false);
}

static void wr(uint32_t ch, uint32_t reg, uint32_t v)
{
    if (reg != 0u) {
        z85c30_write(&g_z, ch, false, (uint8_t)((reg & 7u) | (reg >= 8u ? 8u : 0u)));
    }
    z85c30_write(&g_z, ch, false, (uint8_t)v);
}

static void send(uint32_t ch, uint32_t v)
{
    z85c30_write(&g_z, ch, true, (uint8_t)v);
}

static uint32_t take(uint32_t ch)
{
    return z85c30_read(&g_z, ch, true);
}

static void pass(uint64_t t)
{
    g_now += t;
    z85c30_run(&g_z);
}

static void fresh(void)
{
    memset(&g_z, 0xA5, sizeof(g_z));
    memset(&g_out, 0, sizeof(g_out));
    g_now = 1000u;
    g_z.clock = t_clock;
    g_z.moved = t_moved;
    g_z.tx = t_tx;
    g_z.ctx = &g_out;
    g_z.pclk_hz = PCLK;
    g_z.rtxc_hz[A] = 4000000u;
    g_z.rtxc_hz[B] = 1000000u;
    g_z.trxc_hz[A] = 2000000u;
    g_z.trxc_hz[B] = 0u;
    z85c30_init(&g_z);
}

/* 8 bits, one stop bit, a 16th of the baud rate generator, which PCLK
 * drives and a time constant of 23 divides by 50: 800 periods a bit. */
#define BIT 800u
#define CHARACTER (10u * BIT)
static void set_up(uint32_t ch, uint32_t loop)
{
    wr(ch, 4u, 0x44u);
    wr(ch, 3u, 0xC1u);
    wr(ch, 5u, 0x68u);
    wr(ch, 11u, 0x50u);
    wr(ch, 12u, 23u);
    wr(ch, 13u, 0u);
    wr(ch, 14u, 0x03u | loop);
}
#define LOOP 0x10u
#define ECHO 0x08u

/* A character goes round. */
static void round_trip(uint32_t ch, uint32_t v)
{
    send(ch, v);
    pass(CHARACTER);
}

/* ------------------------------------------------------------------ */
/* Registers: 2.3.4, tables 2-5 and 2-7                                */
/* ------------------------------------------------------------------ */

static void test_access(void)
{
    fresh();
    /* one set of pointer bits, that either channel's address writes, and
     * that the access behind it clears */
    z85c30_write(&g_z, A, false, 0x0Cu);
    z85c30_write(&g_z, B, false, 0x5Au); /* WR12 of B */
    z85c30_write(&g_z, B, false, 0x0Cu);
    CHECK_EQ(z85c30_read(&g_z, B, false), 0x5Au);
    CHECK_EQ(z85c30_read(&g_z, B, false), EOM | EMPTY);
    z85c30_write(&g_z, B, false, 0x0Cu);
    CHECK_EQ(z85c30_read(&g_z, A, false), 0x00u);

    /* the data's address leaves them alone */
    z85c30_write(&g_z, B, false, 0x0Cu);
    (void)take(A);
    send(A, 1u);
    CHECK_EQ(z85c30_read(&g_z, B, false), 0x5Au);

    /* a command comes with them, but for the one that is their fourth */
    wr(B, 2u, 0x31u);
    z85c30_write(&g_z, B, false, RESET_ERROR | 2u);
    CHECK_EQ(z85c30_read(&g_z, A, false), 0x31u);

    for (uint32_t ch = A; ch <= B; ch++) {
        fresh();
        wr(ch, 12u, 0x12u);
        wr(ch, 13u, 0x34u);
        wr(ch, 15u, 0xFFu);
        CHECK_EQ(rd(ch, 12u), 0x12u);
        CHECK_EQ(rd(ch, 13u), 0x34u);
        CHECK_EQ(rd(ch, 9u), 0x34u);
        CHECK_EQ(rd(ch, 15u), 0xFAu);
        CHECK_EQ(rd(ch, 11u), 0xFAu);
        CHECK_EQ(rd(ch, 10u), 0u);
        CHECK_EQ(rd(ch, 14u), 0u);
        CHECK_EQ(rd(ch ^ 1u, 12u), 0u);
        CHECK_EQ(rd(ch ^ 1u, 13u), 0u);
        CHECK_EQ(rd(ch ^ 1u, 15u), 0xF8u);
        CHECK_EQ(rd(ch, 0u), EOM | EMPTY);
        CHECK_EQ(rd(ch, 4u), EOM | EMPTY);
        CHECK_EQ(rd(ch, 1u), 0x06u | SENT);
        CHECK_EQ(rd(ch, 5u), 0x06u | SENT);
        CHECK_EQ(rd(ch, 3u), 0u);
        CHECK_EQ(rd(ch, 7u), 0u);
    }

    /* the vector is written by either channel; B's reading has a status in
     * it, 011 for nothing pending */
    wr(B, 2u, 0xF0u);
    CHECK_EQ(rd(A, 2u), 0xF0u);
    CHECK_EQ(rd(A, 6u), 0xF0u);
    CHECK_EQ(rd(B, 2u), 0xF6u);
    CHECK_EQ(rd(B, 6u), 0xF6u);
    wr(A, 9u, 0x10u); /* and 110 the other way round */
    wr(A, 2u, 0x0Fu);
    CHECK_EQ(rd(B, 2u), 0x6Fu);
}

/* ------------------------------------------------------------------ */
/* Times: 3.2, 4.2.1, 5.2.13                                           */
/* ------------------------------------------------------------------ */

/* The buffer's character starts now and is out in `t`. */
static void takes(uint32_t ch, uint64_t t, const char *what)
{
    const uint32_t sent = g_out.sent;

    send(ch, 0x01u);
    if (z85c30_next(&g_z) != g_now + t) {
        printf("  %s: %llu, not %llu\n", what,
               (unsigned long long)(z85c30_next(&g_z) - g_now), (unsigned long long)t);
    }
    CHECK(z85c30_next(&g_z) == g_now + t);
    CHECK_EQ(rd(ch, 1u) & SENT, 0u);
    pass(t - 1u);
    CHECK_EQ(g_out.sent, sent);
    CHECK_EQ(rd(ch, 1u) & SENT, 0u);
    pass(1u);
    CHECK_EQ(g_out.sent, sent + 1u);
    CHECK_EQ(rd(ch, 1u) & SENT, SENT);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
}

static void test_times(void)
{
    static const uint32_t k_bits[4] = {5u, 7u, 6u, 8u};
    static const uint32_t k_factor[4] = {1u, 16u, 32u, 64u};

    /* the characters: a start bit, the data, a parity bit and 1, 1.5 or 2
     * stop bits, of two periods each half: RTxC at 4 MHz, not divided */
    for (uint32_t i = 0u; i < 4u; i++) {
        for (uint32_t stop = 1u; stop < 4u; stop++) {
            for (uint32_t parity = 0u; parity < 4u; parity++) {
                fresh();
                wr(A, 4u, stop << 2 | parity);
                wr(A, 11u, 0x00u);
                wr(A, 5u, i << 5 | 0x08u);
                takes(A, 2u * (1u + k_bits[i] + (parity & 1u)) + stop + 1u, "character");
            }
        }
    }
    /* the clock's factor, and TRxC, out of reset the transmitter's */
    for (uint32_t i = 0u; i < 4u; i++) {
        fresh();
        wr(A, 4u, i << 6 | 0x04u);
        wr(A, 5u, 0x68u);
        takes(A, 10u * 4u * k_factor[i], "TRxC");
        wr(A, 11u, 0x00u);
        takes(A, 10u * 2u * k_factor[i], "RTxC");
        wr(A, 11u, 0x10u);
        wr(A, 12u, 0x02u); /* 258, a byte in each register */
        wr(A, 13u, 0x01u);
        wr(A, 14u, 0x01u);
        takes(A, 10u * 2u * 2u * 260u * k_factor[i], "RTxC's rate");
        wr(A, 14u, 0x03u);
        takes(A, 10u * 2u * 260u * k_factor[i], "PCLK's rate");
    }
    /* table 3-1: 2.4576 MHz, a 16th and a constant of 6 are 9600 baud */
    fresh();
    g_z.pclk_hz = 2457600u;
    g_z.rtxc_hz[B] = 2457600u;
    wr(B, 4u, 0x44u);
    wr(B, 5u, 0x68u);
    wr(B, 11u, 0x10u);
    wr(B, 12u, 6u);
    wr(B, 13u, 0u);
    wr(B, 14u, 0x01u);
    takes(B, 2457600u / 960u, "9600 baud");
}

/* What waits for a clock starts with it. */
static void test_no_clock(void)
{
    fresh();
    wr(B, 4u, 0x04u);
    wr(B, 5u, 0x68u);
    send(B, 0x55u);
    CHECK_EQ(rd(B, 0u) & EMPTY, EMPTY); /* in the shift register */
    CHECK_EQ(rd(B, 1u) & SENT, 0u);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
    pass(1000000u);
    z85c30_set_trxc(&g_z, B, 1000000u);
    CHECK(z85c30_next(&g_z) == g_now + 80u);
    pass(80u);
    CHECK_EQ(g_out.sent, 1u);
    CHECK_EQ(g_out.ch[0], B);
    CHECK_EQ(g_out.byte[0], 0x55u);

    /* the generator that is not on, the DPLL, and a synchronous mode */
    fresh();
    set_up(A, 0u);
    wr(A, 14u, 0x02u);
    send(A, 1u);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
    wr(A, 14u, 0x03u);
    CHECK(z85c30_next(&g_z) == g_now + CHARACTER);
    fresh();
    set_up(A, 0u);
    wr(A, 11u, 0x58u);
    send(A, 1u);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
    wr(A, 11u, 0x50u);
    CHECK(z85c30_next(&g_z) == g_now + CHARACTER);
    fresh();
    set_up(A, LOOP);
    wr(A, 4u, 0x40u);
    send(A, 1u);
    send(A, 2u);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
    CHECK_EQ(rd(A, 0u), EOM);
    CHECK_EQ(rd(A, 1u) & SENT, SENT); /* "always set in synchronous modes" */
    wr(A, 4u, 0x41u); /* one with a parity bit, too */
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);

    /* and the generator on a pin that nothing drives, as a timer also */
    fresh();
    g_z.rtxc_hz[B] = 0u;
    set_up(B, 0u);
    wr(B, 14u, 0x01u);
    wr(B, 15u, 0x02u);
    wr(B, 1u, 0x01u);
    send(B, 1u);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
}

/* ------------------------------------------------------------------ */
/* The transmitter: 4.2.1, 5.2.6                                       */
/* ------------------------------------------------------------------ */

static void test_buffer(void)
{
    fresh();
    set_up(A, 0u);
    send(A, 0x41u); /* straight to the shift register */
    CHECK_EQ(rd(A, 0u) & EMPTY, EMPTY);
    pass(BIT);
    send(A, 0x42u);
    CHECK_EQ(rd(A, 0u) & EMPTY, 0u);
    send(A, 0x43u); /* over the one that was there */
    pass(CHARACTER - BIT - 1u);
    CHECK_EQ(g_out.sent, 0u);
    CHECK_EQ(rd(A, 0u) & EMPTY, 0u);
    pass(1u);
    CHECK_EQ(g_out.sent, 1u);
    CHECK_EQ(rd(A, 0u) & EMPTY, EMPTY);
    CHECK_EQ(rd(A, 1u) & SENT, 0u);
    pass(CHARACTER - 1u); /* the next has begun where that one ended */
    CHECK_EQ(g_out.sent, 1u);
    pass(1u);
    CHECK_EQ(g_out.sent, 2u);
    CHECK_EQ(g_out.byte[0], 0x41u);
    CHECK_EQ(g_out.byte[1], 0x43u);
    CHECK_EQ(g_out.ch[1], A);
    CHECK_EQ(rd(A, 1u) & SENT, SENT);

    /* late, and both ends where they would have been */
    send(A, 0x44u);
    send(A, 0x45u);
    pass(CHARACTER + 3u * BIT);
    CHECK_EQ(g_out.sent, 3u);
    CHECK(z85c30_next(&g_z) == g_now + CHARACTER - 3u * BIT);
    pass(CHARACTER);
    CHECK_EQ(g_out.sent, 4u);

    /* off, it finishes what it began, and no more */
    send(A, 0x46u);
    send(A, 0x47u);
    wr(A, 5u, 0x67u); /* RTS and the CRC's two are not its enable */
    pass(10u * CHARACTER);
    CHECK_EQ(g_out.sent, 5u);
    CHECK_EQ(rd(A, 0u) & EMPTY, 0u);
    CHECK_EQ(rd(A, 1u) & SENT, 0u);
    wr(A, 5u, 0x68u);
    CHECK(z85c30_next(&g_z) == g_now + CHARACTER);
    CHECK_EQ(rd(A, 0u) & EMPTY, EMPTY);

    /* auto enables: CTS is the transmitter's, but where it hears itself */
    fresh();
    set_up(B, 0u);
    wr(B, 3u, 0xE1u);
    send(B, 0x48u);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
    z85c30_set_pin(&g_z, B, Z85C30_DCD, true);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
    z85c30_set_pin(&g_z, B, Z85C30_CTS, true);
    CHECK(z85c30_next(&g_z) == g_now + CHARACTER);
    z85c30_set_pin(&g_z, B, Z85C30_CTS, false);
    pass(CHARACTER);
    send(B, 0x49u);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
    wr(B, 14u, 0x03u | LOOP);
    CHECK(z85c30_next(&g_z) == g_now + CHARACTER);
}

/* Table 5-5: five bits or fewer, by what is above them. */
static void test_short_characters(void)
{
    static const uint8_t k_sent[5] = {0x15u, 0x8Au, 0xC5u, 0xE2u, 0xF1u};

    for (uint32_t i = 0u; i < 5u; i++) {
        const uint32_t bits = 5u - i;

        fresh();
        set_up(A, LOOP);
        wr(A, 5u, 0x08u);
        wr(A, 3u, 0x01u); /* the receiver has five, and the rest are ones */
        send(A, k_sent[i]);
        CHECK(z85c30_next(&g_z) == g_now + (2u + bits) * BIT);
        pass((2u + bits) * BIT);
        CHECK_EQ(take(A), (k_sent[i] & ((1u << bits) - 1u)) | (0xFFu << bits & 0xFFu));
    }
    /* and with nothing at all in it, five zeros; one is the fewest */
    send(A, 0u);
    CHECK(z85c30_next(&g_z) == g_now + 7u * BIT);
    pass(7u * BIT);
    send(A, 0xFFu);
    CHECK(z85c30_next(&g_z) == g_now + 3u * BIT);
}

/* ------------------------------------------------------------------ */
/* The receiver: 4.2.2, 5.2.4, 5.3.2                                   */
/* ------------------------------------------------------------------ */

static uint32_t odd(uint32_t v)
{
    v ^= v >> 4;
    v ^= v >> 2;
    return (v ^ v >> 1) & 1u;
}

/* Every character, every size, every parity, by the loop inside. */
static void test_loop(void)
{
    static const uint32_t k_code[4] = {0u, 2u, 1u, 3u}; /* 5, 6, 7, 8 bits */

    for (uint32_t bits = 5u; bits <= 8u; bits++) {
        for (uint32_t parity = 0u; parity < 4u; parity++) {
            const uint32_t code = k_code[bits - 5u];

            fresh();
            set_up(B, LOOP);
            wr(B, 4u, 0x44u | parity);
            wr(B, 3u, code << 6 | 1u);
            wr(B, 5u, code << 5 | 8u);
            for (uint32_t v = 0u; v < 256u; v++) {
                const uint32_t data = v & ((1u << bits) - 1u);
                uint32_t want = data | (0xFFu << bits & 0xFFu);

                if (bits == 5u && v >= 0x20u) {
                    break;
                }
                if ((parity & 1u) != 0u && bits < 8u) { /* it comes along */
                    const uint32_t p = odd(data) ^ (((parity & 2u) != 0u) ? 0u : 1u);

                    want = (want & ~(1u << bits)) | p << bits;
                }
                send(B, v);
                CHECK_EQ(rd(B, 0u) & RX, 0u);
                pass(z85c30_next(&g_z) - g_now);
                CHECK_EQ(rd(B, 0u) & RX, RX);
                CHECK_EQ(rd(B, 1u), 0x06u | SENT);
                CHECK_EQ(take(B), want);
                CHECK_EQ(rd(B, 0u) & RX, 0u);
            }
        }
    }
    CHECK_EQ(g_out.byte[0], 0u); /* and it leaves by the pin as well */
    CHECK_EQ(g_out.byte[15], 15u);
    CHECK_EQ(g_out.sent, 256u);
}

/* What the line has where the receiver looks for a parity and a stop bit. */
static void test_errors(void)
{
    /* seven bits sent, eight taken: the stop bit is the eighth */
    fresh();
    set_up(A, LOOP);
    wr(A, 5u, 0x28u);
    round_trip(A, 0x35u);
    CHECK_EQ(rd(A, 1u), 0x06u | SENT);
    CHECK_EQ(take(A), 0xB5u);

    /* eight sent, seven taken: the eighth is where the stop bit should be */
    fresh();
    set_up(A, LOOP);
    wr(A, 3u, 0x41u);
    round_trip(A, 0x35u);
    CHECK_EQ(rd(A, 1u), 0x06u | SENT | FRAMING);
    CHECK_EQ(take(A), 0xB5u);
    CHECK_EQ(rd(A, 1u), 0x06u | SENT | FRAMING); /* until the next one is in */
    round_trip(A, 0xB6u);
    CHECK_EQ(rd(A, 1u), 0x06u | SENT);
    CHECK_EQ(take(A), 0xB6u);
    round_trip(A, 0x37u);
    CHECK_EQ(rd(A, 1u) & FRAMING, FRAMING);
    wr(A, 0u, RESET_ERROR);
    CHECK_EQ(rd(A, 1u) & FRAMING, 0u);
    CHECK_EQ(rd(A, 0u) & RX, RX); /* the character stays */
    CHECK_EQ(take(A), 0xB7u);
    CHECK_EQ(rd(A, 0u) & RX, 0u);

    /* what is still leaving is not sent, whatever errors stand beside it */
    for (uint32_t i = 0u; i < 4u; i++) {
        round_trip(A, 0x38u);
    }
    (void)take(A);
    (void)take(A);
    send(A, 1u);
    CHECK_EQ(rd(A, 1u), 0x06u | FRAMING | OVERRUN);
    wr(A, 0u, RESET_ERROR);
    CHECK_EQ(rd(A, 1u), 0x06u);
    (void)take(A);
    CHECK_EQ(rd(A, 1u), 0x06u);
    pass(CHARACTER);
    (void)take(A);
    wr(A, 0u, RESET_ERROR);
    wr(A, 3u, 0xC1u);
    wr(A, 5u, 0x78u);
    wr(A, 5u, 0x68u);
    send(A, 1u);
    CHECK_EQ(rd(A, 1u), 0x06u);

    /* eight and no parity sent, seven and odd parity taken: right for an
     * odd number of ones, and latched once it is read (5.3.2) */
    fresh();
    set_up(A, LOOP);
    wr(A, 3u, 0x41u);
    send(A, 0x01u);
    wr(A, 4u, 0x45u);
    pass(CHARACTER);
    CHECK_EQ(rd(A, 1u), 0x06u | SENT);
    CHECK_EQ(take(A), 0x01u);
    wr(A, 4u, 0x44u);
    send(A, 0x81u);
    wr(A, 4u, 0x45u);
    pass(CHARACTER);
    CHECK_EQ(rd(A, 1u), 0x06u | SENT | PARITY);
    CHECK_EQ(take(A), 0x81u);
    wr(A, 4u, 0x44u);
    send(A, 0x02u);
    wr(A, 4u, 0x45u);
    pass(CHARACTER);
    CHECK_EQ(rd(A, 0u) & RX, RX); /* a right one behind it */
    CHECK_EQ(rd(A, 1u), 0x06u | SENT | PARITY);
    send(A, 0u);
    CHECK_EQ(rd(A, 1u), 0x06u | PARITY);
    wr(A, 0u, RESET_ERROR);
    CHECK_EQ(rd(A, 1u) & PARITY, 0u);
    (void)take(A);
    wr(A, 3u, 0xC0u);
    pass(11u * BIT);
    wr(A, 3u, 0x41u);
    /* and even */
    wr(A, 4u, 0x44u);
    (void)take(A);
    send(A, 0x81u);
    wr(A, 4u, 0x47u);
    pass(CHARACTER);
    CHECK_EQ(rd(A, 1u) & PARITY, 0u);
    (void)take(A);
    wr(A, 4u, 0x44u);
    send(A, 0x01u);
    wr(A, 4u, 0x47u);
    pass(CHARACTER);
    CHECK_EQ(rd(A, 1u) & PARITY, PARITY);
}

static void test_fifo(void)
{
    fresh();
    set_up(A, LOOP);
    for (uint32_t i = 1u; i <= 3u; i++) {
        round_trip(A, 0x10u + i);
    }
    CHECK_EQ(rd(A, 1u), 0x06u | SENT);
    round_trip(A, 0x14u); /* over the last, and that one is marked */
    round_trip(A, 0x15u);
    CHECK_EQ(rd(A, 1u), 0x06u | SENT);
    CHECK_EQ(take(A), 0x11u);
    CHECK_EQ(rd(A, 1u), 0x06u | SENT);
    CHECK_EQ(take(A), 0x12u);
    CHECK_EQ(rd(A, 0u) & RX, RX);
    CHECK_EQ(rd(A, 1u), 0x06u | SENT | OVERRUN);
    CHECK_EQ(take(A), 0x15u);
    CHECK_EQ(rd(A, 0u) & RX, 0u);
    CHECK_EQ(rd(A, 1u), 0x06u | SENT | OVERRUN);
    CHECK_EQ(take(A), 0x15u); /* there is nothing, and the last is left */
    CHECK_EQ(rd(A, 0u) & RX, 0u);
    round_trip(A, 0x16u);
    CHECK_EQ(rd(A, 1u), 0x06u | SENT | OVERRUN); /* latched */
    wr(A, 0u, RESET_ERROR);
    CHECK_EQ(rd(A, 1u), 0x06u | SENT);
    CHECK_EQ(take(A), 0x16u); /* it did not go with the error */

    /* off, it hears nothing; and keeps what it has */
    round_trip(A, 0x17u);
    wr(A, 3u, 0xC0u);
    round_trip(A, 0x18u);
    CHECK_EQ(take(A), 0x17u);
    CHECK_EQ(rd(A, 0u) & RX, 0u);

    /* the sync character inhibited: WR6's is left out here too (4.2) */
    wr(A, 6u, 0x7Eu);
    wr(A, 3u, 0xC1u);
    round_trip(A, 0x7Eu);
    CHECK_EQ(take(A), 0x7Eu);
    wr(A, 3u, 0xC3u);
    round_trip(A, 0x7Eu);
    CHECK_EQ(rd(A, 0u) & RX, 0u);
    round_trip(A, 0x7Fu);
    CHECK_EQ(take(A), 0x7Fu);
    /* compared as it would be stored, the bits it has not at one */
    wr(A, 3u, 0x43u);
    wr(A, 5u, 0x28u);
    round_trip(A, 0x7Eu);
    CHECK_EQ(rd(A, 0u) & RX, RX);
    CHECK_EQ(take(A), 0xFEu);
    wr(A, 6u, 0xFEu);
    round_trip(A, 0x7Eu);
    CHECK_EQ(rd(A, 0u) & RX, 0u);
}

/* A character from outside. */
static void test_from_outside(void)
{
    fresh();
    CHECK(!z85c30_rx_ready(&g_z, B));
    set_up(B, 0u);
    CHECK(z85c30_rx_ready(&g_z, B));
    CHECK(!z85c30_rx_ready(&g_z, A));
    z85c30_rx(&g_z, B, 0xC3u);
    CHECK_EQ(rd(B, 0u) & RX, RX);
    pass(CHARACTER - 1u);
    CHECK(!z85c30_rx_ready(&g_z, B)); /* it is still coming in */
    pass(1u);
    CHECK(z85c30_rx_ready(&g_z, B));
    CHECK_EQ(rd(B, 1u), 0x06u | SENT);
    CHECK_EQ(take(B), 0xC3u);
    CHECK_EQ(g_out.sent, 0u);
    for (uint32_t i = 0u; i < 3u; i++) {
        CHECK(z85c30_rx_ready(&g_z, B));
        z85c30_rx(&g_z, B, 0u);
        pass(CHARACTER);
    }
    CHECK(!z85c30_rx_ready(&g_z, B)); /* and there is no room */
    (void)take(B);
    CHECK(z85c30_rx_ready(&g_z, B));

    /* with the parity it wants */
    fresh();
    set_up(B, 0u);
    for (uint32_t parity = 1u; parity <= 3u; parity += 2u) {
        wr(B, 4u, 0x44u | parity);
        z85c30_rx(&g_z, B, 0x07u);
        CHECK_EQ(rd(B, 1u), 0x06u | SENT);
        CHECK_EQ(take(B), 0x07u);
        pass(11u * BIT - 1u);
        CHECK(!z85c30_rx_ready(&g_z, B));
        pass(1u);
        CHECK(z85c30_rx_ready(&g_z, B));
    }

    /* its own clock, and none */
    wr(B, 4u, 0x44u);
    wr(B, 11u, 0x10u); /* RTxC, at 1 MHz: 128 periods a bit */
    z85c30_rx(&g_z, B, 1u);
    pass(1279u);
    CHECK(!z85c30_rx_ready(&g_z, B));
    pass(1u);
    CHECK(z85c30_rx_ready(&g_z, B));
    wr(B, 11u, 0x30u); /* TRxC, which nothing drives */
    CHECK(!z85c30_rx_ready(&g_z, B));
    wr(B, 11u, 0x70u); /* the DPLL */
    CHECK(!z85c30_rx_ready(&g_z, B));
    wr(B, 11u, 0x50u);
    CHECK(z85c30_rx_ready(&g_z, B));

    /* auto enables: DCD is the receiver's */
    wr(B, 3u, 0xE1u);
    CHECK(!z85c30_rx_ready(&g_z, B));
    z85c30_set_pin(&g_z, B, Z85C30_CTS, true);
    CHECK(!z85c30_rx_ready(&g_z, B));
    z85c30_set_pin(&g_z, B, Z85C30_DCD, true);
    CHECK(z85c30_rx_ready(&g_z, B));

    /* 2.6: with the loop closed inside nothing comes from there; echoing,
     * it goes out again, and what is written does not */
    wr(B, 14u, 0x03u | LOOP);
    CHECK(!z85c30_rx_ready(&g_z, B));
    wr(B, 14u, 0x03u | ECHO);
    (void)take(B);
    CHECK_EQ(rd(B, 0u) & RX, 0u);
    z85c30_rx(&g_z, B, 0x99u);
    CHECK_EQ(g_out.sent, 1u);
    CHECK_EQ(g_out.byte[0], 0x99u);
    CHECK_EQ(g_out.ch[0], B);
    CHECK_EQ(take(B), 0x99u);
    round_trip(B, 0x98u);
    CHECK_EQ(g_out.sent, 1u);
    CHECK_EQ(rd(B, 0u) & RX, 0u);
    wr(B, 14u, 0x03u | ECHO | LOOP); /* both are the second */
    CHECK(z85c30_rx_ready(&g_z, B));
    round_trip(B, 0x97u);
    CHECK_EQ(g_out.sent, 1u);
    CHECK_EQ(rd(B, 0u) & RX, 0u);
}

/* ------------------------------------------------------------------ */
/* The receiver's interrupt: 2.4.7                                     */
/* ------------------------------------------------------------------ */

#define IP_A_RX 0x20u
#define IP_A_TX 0x10u
#define IP_A_EXT 0x08u
#define IP_B_RX 0x04u
#define IP_B_TX 0x02u
#define IP_B_EXT 0x01u

static uint32_t ips(void)
{
    return rd(A, 3u);
}

/* The status in the vector, 0 to 7, from channel B's register. */
static uint32_t status(void)
{
    return (rd(B, 2u) >> 1) & 7u;
}

/* A framing error, with a character of `v`'s low seven bits. */
static void bad_character(uint32_t ch, uint32_t v)
{
    wr(ch, 3u, 0x41u);
    round_trip(ch, v & 0x7Fu);
    wr(ch, 3u, 0xC1u);
}

static void test_rx_all(void)
{
    fresh();
    set_up(A, LOOP);
    round_trip(A, 1u);
    CHECK_EQ(ips(), 0u); /* mode 0 */
    wr(A, 1u, 0x10u); /* one that is there already counts */
    CHECK_EQ(ips(), IP_A_RX);
    CHECK_EQ(status(), 6u);
    round_trip(A, 2u);
    CHECK_EQ(take(A), 1u);
    CHECK_EQ(ips(), IP_A_RX);
    CHECK_EQ(take(A), 2u);
    CHECK_EQ(ips(), 0u);
    CHECK_EQ(status(), 3u);

    /* a special condition: the vector's, and it holds nothing */
    bad_character(A, 3u);
    round_trip(A, 4u);
    CHECK_EQ(ips(), IP_A_RX);
    CHECK_EQ(status(), 7u);
    CHECK_EQ(take(A), 0x83u);
    CHECK_EQ(status(), 6u); /* the framing error went with its character */
    CHECK_EQ(take(A), 4u);
    CHECK_EQ(ips(), 0u);

    /* an overrun stays, for all that follow, until it is reset */
    for (uint32_t i = 0u; i < 4u; i++) {
        round_trip(A, i);
    }
    CHECK_EQ(status(), 6u);
    (void)take(A);
    (void)take(A);
    CHECK_EQ(status(), 7u);
    (void)take(A);
    CHECK_EQ(ips(), 0u);
    round_trip(A, 5u);
    CHECK_EQ(status(), 7u);
    wr(A, 0u, RESET_ERROR);
    CHECK_EQ(status(), 6u);
    CHECK_EQ(take(A), 5u);

    /* parity, if WR1 says so */
    wr(A, 4u, 0x44u);
    send(A, 0x01u);
    wr(A, 4u, 0x47u); /* eight and even: the stop bit is a wrong parity */
    pass(CHARACTER);
    CHECK_EQ(rd(A, 1u) & (PARITY | FRAMING), 0u);
    (void)take(A);
    wr(A, 4u, 0x44u);
    send(A, 0x03u);
    wr(A, 4u, 0x47u);
    pass(CHARACTER);
    CHECK_EQ(rd(A, 1u) & (PARITY | FRAMING), PARITY);
    CHECK_EQ(status(), 6u);
    wr(A, 1u, 0x11u);
    CHECK_EQ(status(), 6u);
    wr(A, 1u, 0x14u);
    CHECK_EQ(status(), 7u);
}

static void test_rx_first(void)
{
    fresh();
    set_up(B, LOOP);
    wr(B, 1u, 0x08u);
    CHECK_EQ(ips(), 0u);
    round_trip(B, 1u);
    round_trip(B, 2u);
    CHECK_EQ(ips(), IP_B_RX);
    CHECK_EQ(status(), 2u);
    CHECK_EQ(take(B), 1u);
    CHECK_EQ(ips(), 0u); /* the first alone */
    round_trip(B, 3u);
    CHECK_EQ(ips(), 0u);
    wr(B, 0u, NEXT_RX); /* one that is there is the next */
    CHECK_EQ(ips(), IP_B_RX);
    CHECK_EQ(take(B), 2u);
    CHECK_EQ(ips(), 0u);
    CHECK_EQ(take(B), 3u);
    wr(B, 1u, 0x09u); /* the same mode again is not that mode anew */
    round_trip(B, 4u);
    CHECK_EQ(ips(), 0u);
    (void)take(B);

    /* a special one interrupts once it is read, and holds the FIFO */
    bad_character(B, 5u);
    round_trip(B, 6u);
    CHECK_EQ(ips(), 0u);
    CHECK_EQ(take(B), 0x85u);
    CHECK_EQ(ips(), IP_B_RX);
    CHECK_EQ(status(), 3u);
    CHECK_EQ(rd(B, 1u) & FRAMING, FRAMING);
    CHECK_EQ(take(B), 0x85u);
    CHECK_EQ(take(B), 0x85u);
    wr(B, 0u, RESET_ERROR);
    CHECK_EQ(ips(), 0u);
    CHECK_EQ(rd(B, 1u) & FRAMING, 0u);
    CHECK_EQ(take(B), 6u);
    CHECK_EQ(rd(B, 0u) & RX, 0u);

    /* reset before it was read, it is lost */
    bad_character(B, 7u);
    round_trip(B, 8u);
    wr(B, 0u, RESET_ERROR);
    CHECK_EQ(rd(B, 1u) & FRAMING, 0u);
    CHECK_EQ(take(B), 8u);
    CHECK_EQ(rd(B, 0u) & RX, 0u);
    bad_character(B, 9u); /* and with nothing behind it */
    CHECK_EQ(rd(B, 1u) & FRAMING, FRAMING);
    wr(B, 0u, RESET_ERROR);
    CHECK_EQ(rd(B, 1u) & FRAMING, 0u);
    CHECK_EQ(rd(B, 0u) & RX, 0u);

    /* mode 3: special ones alone */
    wr(B, 1u, 0x18u);
    round_trip(B, 1u);
    CHECK_EQ(ips(), 0u);
    CHECK_EQ(take(B), 1u);
    CHECK_EQ(ips(), 0u);
    bad_character(B, 2u);
    CHECK_EQ(ips(), 0u);
    (void)take(B);
    CHECK_EQ(ips(), IP_B_RX);
    CHECK_EQ(status(), 3u);
    wr(B, 1u, 0x00u); /* none at all: held, and not asking */
    CHECK_EQ(ips(), 0u);
    round_trip(B, 3u);
    CHECK_EQ(take(B), 0x82u);
    wr(B, 0u, RESET_ERROR); /* and let go, whatever the mode is by then */
    CHECK_EQ(take(B), 3u);
    CHECK_EQ(rd(B, 0u) & RX, 0u);
}

/* ------------------------------------------------------------------ */
/* The transmitter's interrupt: 2.4.8.1                                */
/* ------------------------------------------------------------------ */

static void test_tx_interrupt(void)
{
    fresh();
    set_up(A, 0u);
    wr(A, 1u, 0x02u);
    CHECK_EQ(ips(), 0u); /* empty from the start is not becoming so */
    send(A, 1u);
    CHECK_EQ(ips(), IP_A_TX);
    CHECK_EQ(status(), 4u);
    send(A, 2u);
    CHECK_EQ(ips(), 0u);
    pass(CHARACTER - 1u);
    CHECK_EQ(ips(), 0u);
    pass(1u);
    CHECK_EQ(ips(), IP_A_TX);
    wr(A, 0u, RESET_TX);
    CHECK_EQ(ips(), 0u);
    pass(2u * CHARACTER);
    CHECK_EQ(ips(), 0u);
    send(A, 3u);
    CHECK_EQ(ips(), IP_A_TX);
    wr(A, 1u, 0x00u); /* its enable takes it along */
    CHECK_EQ(ips(), 0u);
    wr(A, 1u, 0x02u);
    CHECK_EQ(ips(), 0u);
    wr(A, 1u, 0x00u);
    pass(CHARACTER);
    send(A, 4u);
    wr(A, 1u, 0x02u);
    CHECK_EQ(ips(), 0u);
}

/* ------------------------------------------------------------------ */
/* External and status interrupts: 2.4.9, 5.2.17, 5.3.1                */
/* ------------------------------------------------------------------ */

static void test_pins(void)
{
    static const uint8_t k_pin[3] = {Z85C30_DCD, Z85C30_SYNC, Z85C30_CTS};

    for (uint32_t i = 0u; i < 3u; i++) {
        const uint8_t pin = k_pin[i];

        for (uint32_t ch = A; ch <= B; ch++) {
            const uint32_t ip = (ch == A) ? IP_A_EXT : IP_B_EXT;

            fresh();
            /* no master enable: what is there now, and no interrupt */
            z85c30_set_pin(&g_z, ch, pin, true);
            CHECK_EQ(rd(ch, 0u), EOM | EMPTY | pin);
            CHECK_EQ(rd(ch ^ 1u, 0u), EOM | EMPTY);
            CHECK_EQ(ips(), 0u);
            /* nor for what was before it */
            wr(ch, 1u, 0x01u);
            CHECK_EQ(ips(), 0u);

            /* the latches close on the change and keep it */
            z85c30_set_pin(&g_z, ch, pin, false);
            CHECK_EQ(ips(), ip);
            CHECK_EQ(status(), (ch == A) ? 5u : 1u);
            CHECK_EQ(rd(ch, 0u), EOM | EMPTY);
            z85c30_set_pin(&g_z, ch, pin, true);
            CHECK_EQ(rd(ch, 0u), EOM | EMPTY);
            /* another, which lasted, closes them again on what is */
            wr(ch, 0u, RESET_EXT);
            CHECK_EQ(ips(), ip);
            CHECK_EQ(rd(ch, 0u), EOM | EMPTY | pin);
            /* and two, which did not, leave them open */
            z85c30_set_pin(&g_z, ch, pin, false);
            z85c30_set_pin(&g_z, ch, pin, true);
            wr(ch, 0u, RESET_EXT);
            CHECK_EQ(ips(), 0u);

            /* the ones that are not enabled follow their pin all along */
            wr(ch, 15u, 0xF8u & ~pin);
            z85c30_set_pin(&g_z, ch, pin, false);
            CHECK_EQ(ips(), 0u);
            CHECK_EQ(rd(ch, 0u), EOM | EMPTY);
            wr(ch, 15u, pin);
            z85c30_set_pin(&g_z, ch, pin, true);
            CHECK_EQ(ips(), ip);
            for (uint32_t j = 0u; j < 3u; j++) {
                if (j != i) {
                    z85c30_set_pin(&g_z, ch, k_pin[j], true);
                    CHECK_EQ(rd(ch, 0u), EOM | EMPTY | pin | k_pin[j]);
                    z85c30_set_pin(&g_z, ch, k_pin[j], false);
                    CHECK_EQ(rd(ch, 0u), EOM | EMPTY | pin);
                }
            }
            wr(ch, 0u, RESET_EXT);
            CHECK_EQ(ips(), 0u);
            z85c30_set_pin(&g_z, ch, pin, false);
            CHECK_EQ(ips(), ip);
            wr(ch, 1u, 0x00u); /* the master enable takes it along */
            CHECK_EQ(ips(), 0u);
            wr(ch, 1u, 0x01u);
            CHECK_EQ(ips(), 0u);
            z85c30_set_pin(&g_z, ch, pin, true); /* and begins afresh */
            wr(ch, 0u, RESET_EXT);
            CHECK_EQ(ips(), 0u);
        }
    }
}

static void test_break(void)
{
    fresh();
    set_up(A, LOOP);
    wr(A, 1u, 0x01u);
    wr(A, 5u, 0xEFu);
    CHECK_EQ(ips(), 0u);
    wr(A, 5u, 0x78u);
    CHECK_EQ(ips(), IP_A_EXT);
    CHECK_EQ(rd(A, 0u) & (BREAK | RX), BREAK);
    round_trip(A, 0x55u); /* it is not heard, nor sent */
    CHECK_EQ(rd(A, 0u) & RX, 0u);
    CHECK_EQ(g_out.sent, 0u);
    wr(A, 0u, RESET_EXT);
    CHECK_EQ(ips(), 0u);
    CHECK_EQ(rd(A, 0u) & BREAK, BREAK);
    wr(A, 5u, 0x68u);
    CHECK_EQ(ips(), IP_A_EXT);
    CHECK_EQ(rd(A, 0u) & (BREAK | RX), RX); /* a null character is left */
    CHECK_EQ(rd(A, 1u), 0x06u | SENT);
    CHECK_EQ(take(A), 0u);
    CHECK_EQ(rd(A, 0u) & RX, 0u);
    wr(A, 0u, RESET_EXT);
    CHECK_EQ(ips(), 0u);

    /* both of its changes are seen, however soon the second is */
    wr(A, 5u, 0x78u);
    wr(A, 5u, 0x68u);
    CHECK_EQ(rd(A, 0u) & BREAK, BREAK);
    wr(A, 0u, RESET_EXT);
    CHECK_EQ(ips(), IP_A_EXT);
    CHECK_EQ(rd(A, 0u) & BREAK, 0u);
    wr(A, 0u, RESET_EXT);
    CHECK_EQ(ips(), 0u);
    /* two while the latches were closed by something else */
    (void)take(A);
    z85c30_set_pin(&g_z, A, Z85C30_CTS, true);
    wr(A, 5u, 0x78u);
    wr(A, 5u, 0x68u);
    wr(A, 0u, RESET_EXT);
    CHECK_EQ(ips(), IP_A_EXT);
    wr(A, 0u, RESET_EXT);
    CHECK_EQ(ips(), 0u);
    /* and not when nobody watches the break */
    (void)take(A);
    wr(A, 15u, 0x78u);
    z85c30_set_pin(&g_z, A, Z85C30_CTS, false);
    wr(A, 5u, 0x78u);
    wr(A, 5u, 0x68u);
    wr(A, 0u, RESET_EXT);
    CHECK_EQ(ips(), 0u);

    /* odd parity is wrong in it (4.2.2), even is not */
    (void)take(A);
    wr(A, 4u, 0x45u);
    wr(A, 5u, 0x78u);
    wr(A, 5u, 0x68u);
    CHECK_EQ(rd(A, 1u) & (PARITY | FRAMING), PARITY);
    (void)take(A);
    wr(A, 0u, RESET_ERROR);
    wr(A, 4u, 0x47u);
    wr(A, 5u, 0x78u);
    wr(A, 5u, 0x68u);
    CHECK_EQ(rd(A, 1u) & (PARITY | FRAMING), 0u);
    (void)take(A);

    /* a receiver that is off sees none, and without the loop it is another
     * chip's; closing the loop on one lets it in */
    wr(A, 3u, 0xC0u);
    wr(A, 5u, 0x78u);
    CHECK_EQ(rd(A, 0u) & BREAK, 0u);
    wr(A, 5u, 0x68u);
    CHECK_EQ(rd(A, 0u) & RX, 0u);
    wr(A, 3u, 0xC1u);
    wr(A, 14u, 0x03u);
    wr(A, 5u, 0x78u);
    CHECK_EQ(rd(A, 0u) & BREAK, 0u);
    wr(A, 14u, 0x03u | LOOP);
    CHECK_EQ(rd(A, 0u) & BREAK, BREAK);
    wr(A, 14u, 0x03u);
    CHECK_EQ(rd(A, 0u) & (BREAK | RX), RX);
}

/* The bit asynchronous modes have set, but for a command in error. */
static void test_underrun(void)
{
    fresh();
    wr(B, 1u, 0x01u);
    wr(B, 0u, 0xC0u);
    CHECK_EQ(rd(B, 0u), EMPTY);
    CHECK_EQ(ips(), 0u); /* "only the 0-to-1 transition" */
    wr(B, 0u, 0x18u); /* send abort */
    CHECK_EQ(rd(B, 0u), EOM | EMPTY);
    CHECK_EQ(ips(), IP_B_EXT);
    wr(B, 0u, RESET_EXT);
    wr(B, 0u, 0x18u);
    CHECK_EQ(ips(), 0u);
    wr(B, 0u, 0x40u); /* the CRC's own do nothing here */
    wr(B, 0u, 0x80u);
    CHECK_EQ(rd(B, 0u), EOM | EMPTY);
    z85c30_write(&g_z, B, false, 0xC1u); /* with a register's number */
    CHECK_EQ(z85c30_read(&g_z, B, false), 0x06u | SENT);
    CHECK_EQ(rd(B, 0u), EMPTY);
}

/* The baud rate generator as a timer. */
static void test_zero_count(void)
{
    fresh();
    wr(A, 12u, 98u);
    wr(A, 13u, 0u);
    wr(A, 14u, 0x03u); /* a zero every 100 periods */
    wr(A, 1u, 0x01u);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
    pass(30u);
    wr(A, 15u, 0x02u);
    CHECK(z85c30_next(&g_z) == g_now + 70u);
    pass(69u);
    CHECK_EQ(ips(), 0u);
    pass(1u);
    CHECK_EQ(ips(), IP_A_EXT);
    CHECK_EQ(rd(A, 0u), EOM | EMPTY); /* the bit is one clock's alone */
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
    pass(130u);
    wr(A, 0u, RESET_EXT);
    CHECK_EQ(ips(), 0u);
    CHECK(z85c30_next(&g_z) == g_now + 70u);
    pass(70u);
    CHECK_EQ(ips(), IP_A_EXT);
    wr(A, 0u, RESET_EXT);
    CHECK(z85c30_next(&g_z) == g_now + 100u); /* not this one again */

    /* none while the latches are closed on something else */
    wr(A, 15u, 0x22u);
    z85c30_set_pin(&g_z, A, Z85C30_CTS, true);
    pass(100u);
    CHECK_EQ(rd(A, 0u) & Z85C30_CTS, Z85C30_CTS);
    z85c30_set_pin(&g_z, A, Z85C30_CTS, false);
    CHECK_EQ(rd(A, 0u) & Z85C30_CTS, Z85C30_CTS);
    z85c30_set_pin(&g_z, A, Z85C30_CTS, true);
    wr(A, 0u, RESET_EXT);
    CHECK_EQ(ips(), 0u);

    /* the generator off, and each of the two enables */
    wr(A, 14u, 0x02u);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
    pass(7u);
    wr(A, 14u, 0x03u); /* on, it starts from the constant */
    CHECK(z85c30_next(&g_z) == g_now + 100u);
    wr(A, 1u, 0x00u);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
    wr(A, 1u, 0x01u);
    CHECK(z85c30_next(&g_z) == g_now + 100u);
    wr(A, 15u, 0xF8u);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
    wr(A, 15u, 0x02u);
    wr(A, 13u, 1u);
    CHECK(z85c30_next(&g_z) == g_now + 356u);
    pass(40u);
    wr(A, 14u, 0x03u | ECHO); /* on already: it goes on counting */
    CHECK(z85c30_next(&g_z) == g_now + 316u);

    /* a clock whose zeros fall between two of PCLK's: 10 2/3 */
    fresh();
    g_z.rtxc_hz[A] = 3000000u;
    wr(A, 12u, 2u);
    wr(A, 1u, 0x01u);
    wr(A, 15u, 0x02u);
    wr(A, 14u, 0x01u);
    CHECK(z85c30_next(&g_z) == g_now + 11u);
    pass(11u);
    wr(A, 0u, RESET_EXT);
    CHECK(z85c30_next(&g_z) == g_now + 11u);
    pass(11u);
    wr(A, 0u, RESET_EXT);
    CHECK(z85c30_next(&g_z) == g_now + 10u);
    pass(10u);
    wr(A, 0u, RESET_EXT);
    CHECK(z85c30_next(&g_z) == g_now + 11u);

    fresh();
    wr(A, 12u, 98u);
    wr(A, 1u, 0x01u);
    wr(A, 15u, 0x02u);

    /* half PCLK's rate, after a time that no product of it fits */
    wr(A, 13u, 0u);
    wr(A, 14u, 0x02u);
    wr(A, 14u, 0x01u);
    CHECK(z85c30_next(&g_z) == g_now + 200u);
    g_now += (uint64_t)PCLK * 86400u * 30u + 50u;
    wr(A, 15u, 0x02u);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER); /* it came, long since */
    CHECK_EQ(ips(), IP_A_EXT);
    wr(A, 0u, RESET_EXT);
    CHECK(z85c30_next(&g_z) == g_now + 150u);
}

/* ------------------------------------------------------------------ */
/* All six: 2.4.4 to 2.4.6, 5.2.11                                     */
/* ------------------------------------------------------------------ */

/* The sources in `which`, by RR3's bits, all pending. */
static void raise_all(uint32_t which)
{
    fresh();
    for (uint32_t ch = A; ch <= B; ch++) {
        const uint32_t mine = (which >> (ch == A ? 3u : 0u)) & 7u;

        set_up(ch, LOOP);
        round_trip(ch, 0x33u);
        wr(ch, 15u, Z85C30_DCD);
        wr(ch, 1u, 0x13u);
        if ((mine & 4u) == 0u) {
            (void)take(ch);
        }
        if ((mine & 1u) != 0u) {
            z85c30_set_pin(&g_z, ch, Z85C30_DCD, true);
        }
        if ((mine & 2u) != 0u) {
            wr(ch, 3u, 0xC0u);
            send(ch, 1u);
        }
    }
    CHECK_EQ(ips(), which);
}

static void test_priority(void)
{
    /* the status of each, from the highest (tables 2-8 and 5-6) */
    static const uint8_t k_status[6] = {6u, 4u, 5u, 2u, 0u, 1u};

    for (uint32_t which = 0u; which < 64u; which++) {
        uint32_t left = which;

        raise_all(which);
        wr(A, 2u, 0x60u);
        CHECK(!z85c30_irq(&g_z)); /* no master enable */
        wr(A, 9u, 0x37u);
        CHECK(!z85c30_irq(&g_z));
        wr(A, 9u, 0x00u);
        CHECK_EQ(z85c30_iack(&g_z), Z85C30_NO_VECTOR);
        wr(A, 9u, 0x09u);
        for (uint32_t i = 0u; i < 6u; i++) {
            const uint32_t bit = 0x20u >> i;

            if ((which & bit) == 0u) {
                continue;
            }
            CHECK(z85c30_irq(&g_z));
            CHECK_EQ(rd(B, 2u), 0x60u | (uint32_t)k_status[i] << 1);
            CHECK_EQ(z85c30_iack(&g_z), 0x60u | (uint32_t)k_status[i] << 1);
            CHECK(!z85c30_irq(&g_z)); /* the lower ones wait */
            CHECK_EQ(z85c30_iack(&g_z), Z85C30_NO_VECTOR);
            CHECK_EQ(ips(), left);
            wr((i < 3u) ? A : B, 0u,
               (i % 3u == 0u)   ? RESET_ERROR /* which does not do it */
               : (i % 3u == 1u) ? RESET_TX
                                : RESET_EXT);
            if (i % 3u == 0u) {
                CHECK_EQ(ips(), left);
                (void)take((i < 3u) ? A : B);
            }
            left &= ~bit;
            CHECK_EQ(ips(), left);
            CHECK(!z85c30_irq(&g_z));
            wr(B, 0u, RESET_IUS); /* in either channel */
            CHECK(z85c30_irq(&g_z) == (left != 0u));
        }
        CHECK(!z85c30_irq(&g_z));
    }

    /* one that is not dealt with asks again */
    raise_all(IP_A_TX);
    wr(A, 9u, 0x09u);
    (void)z85c30_iack(&g_z);
    CHECK(!z85c30_irq(&g_z));
    wr(A, 0u, RESET_IUS);
    CHECK(z85c30_irq(&g_z));

    /* a higher one interrupts a lower one's service, and ends first */
    raise_all(IP_B_TX);
    wr(A, 2u, 0u);
    wr(A, 9u, 0x09u);
    CHECK_EQ(z85c30_iack(&g_z), 0u);
    z85c30_set_pin(&g_z, B, Z85C30_DCD, true); /* lower */
    CHECK(!z85c30_irq(&g_z));
    z85c30_set_pin(&g_z, A, Z85C30_DCD, true);
    CHECK(z85c30_irq(&g_z));
    CHECK_EQ(z85c30_iack(&g_z), 10u);
    CHECK(!z85c30_irq(&g_z));
    wr(A, 0u, RESET_EXT);
    wr(B, 0u, RESET_TX);
    wr(A, 0u, RESET_IUS);
    CHECK(!z85c30_irq(&g_z)); /* B's transmitter is still being served */
    wr(A, 0u, RESET_IUS);
    CHECK_EQ(z85c30_iack(&g_z), 2u);
}

static void test_vector(void)
{
    /* all of the vector's bits, with the status in them or not */
    static const uint8_t k_vector[4] = {0x00u, 0xFFu, 0xA5u, 0x5Au};

    for (uint32_t i = 0u; i < 4u; i++) {
        const uint32_t v = k_vector[i];

        raise_all(IP_A_EXT); /* 101: V3 and V1, or V4 and V6 */
        wr(A, 2u, v);
        CHECK_EQ(rd(B, 2u), (v & 0xF1u) | 0x0Au); /* VIS or not */
        wr(A, 9u, 0x08u);
        CHECK_EQ(z85c30_iack(&g_z), v);
        wr(A, 0u, RESET_IUS);
        wr(A, 9u, 0x18u);
        CHECK_EQ(z85c30_iack(&g_z), v);
        wr(A, 0u, RESET_IUS);
        wr(A, 9u, 0x19u);
        CHECK_EQ(rd(B, 2u), (v & 0x8Fu) | 0x50u);
        CHECK_EQ(rd(A, 2u), v);
        CHECK_EQ(z85c30_iack(&g_z), (v & 0x8Fu) | 0x50u);
        raise_all(IP_A_RX); /* 110: V3 and V2, or V4 and V5 */
        wr(A, 2u, v);
        wr(A, 9u, 0x19u);
        CHECK_EQ(z85c30_iack(&g_z), (v & 0x8Fu) | 0x30u);
    }

    /* no vector: served all the same */
    raise_all(IP_A_RX);
    wr(A, 9u, 0x0Bu);
    CHECK(z85c30_irq(&g_z));
    CHECK_EQ(z85c30_iack(&g_z), Z85C30_NO_VECTOR);
    CHECK(!z85c30_irq(&g_z));
    CHECK_EQ(g_z.service, IP_A_RX);

    /* acknowledged by software (2.4.6.3): RR2, from either channel */
    for (uint32_t ch = A; ch <= B; ch++) {
        raise_all(IP_A_TX);
        wr(A, 2u, 0x40u);
        wr(A, 9u, 0x08u);
        (void)rd(ch, 2u);
        CHECK(z85c30_irq(&g_z));
        wr(A, 9u, 0x28u);
        CHECK_EQ(rd(ch, 2u), (ch == A) ? 0x40u : 0x48u);
        CHECK(!z85c30_irq(&g_z));
        CHECK_EQ(g_z.service, IP_A_TX);
        wr(A, 0u, RESET_IUS);
        CHECK(z85c30_irq(&g_z));
    }

    /* an acknowledge sees what is due by then */
    fresh();
    set_up(A, LOOP);
    wr(A, 1u, 0x10u);
    wr(A, 9u, 0x09u);
    wr(A, 2u, 0u);
    send(A, 1u);
    g_now += CHARACTER;
    CHECK_EQ(z85c30_iack(&g_z), 12u);
}

/* ------------------------------------------------------------------ */
/* A DMA channel's requests: 2.5.2                                     */
/* ------------------------------------------------------------------ */

static void test_requests(void)
{
    fresh();
    set_up(A, LOOP);
    CHECK(z85c30_request(&g_z, A) == Z85C30_IDLE);
    wr(A, 1u, 0x80u); /* a wait and no request */
    CHECK(z85c30_request(&g_z, A) == Z85C30_IDLE);
    wr(A, 1u, 0x40u); /* and not enabled */
    CHECK(z85c30_request(&g_z, A) == Z85C30_IDLE);
    wr(A, 1u, 0xC0u);
    CHECK(z85c30_request(&g_z, A) == Z85C30_SEND);
    CHECK(z85c30_request(&g_z, B) == Z85C30_IDLE);
    send(A, 1u);
    CHECK(z85c30_request(&g_z, A) == Z85C30_SEND);
    send(A, 2u);
    wr(A, 1u, 0xC3u); /* whatever interrupts beside it */
    CHECK(z85c30_request(&g_z, A) == Z85C30_IDLE);
    pass(CHARACTER);
    CHECK(z85c30_request(&g_z, A) == Z85C30_SEND);

    wr(A, 1u, 0xF8u); /* the receiver's, and special conditions held */
    CHECK(z85c30_request(&g_z, A) == Z85C30_RECEIVE);
    CHECK_EQ(take(A), 1u);
    CHECK(z85c30_request(&g_z, A) == Z85C30_IDLE);
    pass(CHARACTER);
    CHECK_EQ(take(A), 2u);
    bad_character(A, 3u);
    round_trip(A, 4u);
    CHECK(z85c30_request(&g_z, A) == Z85C30_RECEIVE);
    (void)take(A);
    CHECK(z85c30_request(&g_z, A) == Z85C30_IDLE); /* locked */
    wr(A, 0u, RESET_ERROR);
    CHECK(z85c30_request(&g_z, A) == Z85C30_RECEIVE);
    CHECK_EQ(take(A), 4u);
}

/* ------------------------------------------------------------------ */
/* Resets: 5.2.11, table 2-7                                           */
/* ------------------------------------------------------------------ */

static void everything_on(void)
{
    raise_all(0x3Fu);
    wr(A, 2u, 0x80u);
    wr(A, 9u, 0x19u);
    (void)z85c30_iack(&g_z);
    for (uint32_t ch = A; ch <= B; ch++) {
        wr(ch, 0u, 0xC0u);
        wr(ch, 15u, 0x02u | Z85C30_DCD);
        wr(ch, 5u, 0x68u);
        for (uint32_t i = 0u; i < 4u; i++) {
            bad_character(ch, 1u);
        }
        (void)take(ch);
        (void)take(ch);
        (void)take(ch); /* an overrun, and a framing error at the exit */
        bad_character(ch, 1u);
    }
    for (uint32_t ch = A; ch <= B; ch++) {
        send(ch, 9u);
        send(ch, 9u);
        wr(ch, 5u, 0xFAu);
    }
}

static void is_reset(uint32_t ch)
{
    z85c30_channel_t *const c = &g_z.ch[ch];

    CHECK_EQ(rd(ch, 0u), EOM | EMPTY | Z85C30_DCD);
    CHECK_EQ(rd(ch, 1u), 0x06u | SENT);
    CHECK_EQ(rd(ch, 15u), 0xF8u);
    CHECK_EQ(c->wr[1] & 0xDBu, 0u);
    CHECK_EQ(c->wr[3] & 0x01u, 0u);
    CHECK_EQ(c->wr[4] & 0x04u, 0x04u);
    CHECK_EQ(c->wr[5] & 0x9Eu, 0u);
    CHECK_EQ(c->wr[14] & 0x1Cu, 0u);
    CHECK_EQ(ips() & (7u << (ch == A ? 3u : 0u)), 0u);
    CHECK_EQ(g_z.service & (7u << (ch == A ? 3u : 0u)), 0u);
}

static void test_resets(void)
{
    /* one channel, and the other is as it was */
    everything_on();
    wr(B, 9u, 0x59u);
    is_reset(B);
    CHECK_EQ(ips(), IP_A_EXT | IP_A_RX);
    CHECK_EQ(g_z.service, IP_A_RX);
    CHECK_EQ(g_z.ch[B].wr[14], 0x03u); /* the generator goes on */
    CHECK_EQ(g_z.ch[B].wr[11], 0x50u);
    CHECK_EQ(rd(B, 12u), 23u);
    CHECK(z85c30_next(&g_z) != Z85C30_NEVER); /* A's */
    CHECK_EQ(rd(A, 2u), 0x80u);

    everything_on();
    wr(A, 9u, 0x99u);
    is_reset(A);
    CHECK_EQ(ips(), IP_B_EXT | IP_B_RX);
    CHECK_EQ(g_z.service, 0u);
    CHECK(z85c30_irq(&g_z)); /* and the master enable stands */

    everything_on();
    wr(A, 9u, 0xD9u); /* both, with what comes along */
    is_reset(A);
    is_reset(B);
    CHECK_EQ(g_z.wr9, 0x19u);
    CHECK_EQ(g_z.ch[A].wr[11], 0x08u);
    CHECK_EQ(g_z.ch[B].wr[11], 0x08u);
    CHECK_EQ(g_z.ch[A].wr[14], 0u);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
    CHECK_EQ(rd(A, 12u), 23u);
    pass(100u * CHARACTER);
    CHECK_EQ(ips(), 0u);

    /* the pin: the pointer too, and all of WR9 that is known */
    everything_on();
    z85c30_write(&g_z, A, false, 0x0Cu);
    z85c30_reset(&g_z);
    CHECK_EQ(z85c30_read(&g_z, A, false), EOM | EMPTY | Z85C30_DCD);
    is_reset(A);
    is_reset(B);
    CHECK_EQ(g_z.wr9 & 0xFCu, 0u);
    CHECK_EQ(g_z.ch[B].wr[14], 0u);
    CHECK(z85c30_next(&g_z) == Z85C30_NEVER);
    CHECK_EQ(rd(A, 2u), 0x80u);

    /* a character that was coming in does not hold up the next */
    for (uint32_t ch = A; ch <= B; ch++) {
        fresh();
        set_up(ch, 0u);
        z85c30_rx(&g_z, ch, 1u);
        z85c30_reset(&g_z);
        set_up(ch, 0u);
        CHECK(z85c30_rx_ready(&g_z, ch));
    }
}

/* The machine is told of whatever may move an output. */
static void test_told(void)
{
    uint32_t n;

    fresh();
    n = g_out.moved;
    z85c30_write(&g_z, A, false, 0u);
    CHECK_EQ(g_out.moved, n + 1u);
    (void)z85c30_read(&g_z, A, false);
    CHECK_EQ(g_out.moved, n + 2u);
    z85c30_set_pin(&g_z, A, Z85C30_CTS, true);
    CHECK_EQ(g_out.moved, n + 3u);
    (void)z85c30_iack(&g_z);
    CHECK_EQ(g_out.moved, n + 4u);
    set_up(B, 0u);
    n = g_out.moved;
    z85c30_rx(&g_z, B, 1u);
    CHECK_EQ(g_out.moved, n + 1u);
    z85c30_set_trxc(&g_z, B, 1u);
    CHECK_EQ(g_out.moved, n + 2u);
    z85c30_set_trxc(&g_z, B, 1u);
    CHECK_EQ(g_out.moved, n + 2u);

    /* what is due happens before anything that comes after it */
    for (uint32_t i = 0u; i < 3u; i++) {
        fresh();
        set_up(B, LOOP);
        wr(B, 3u, 0xE1u);
        wr(B, 11u, 0x48u); /* sent by TRxC: 16 periods a bit */
        z85c30_set_trxc(&g_z, B, 8000000u);
        send(B, 1u);
        send(B, 2u);
        g_now += 170u;
        if (i == 0u) {
            CHECK_EQ(take(B), 1u);
        } else if (i == 1u) {
            z85c30_set_pin(&g_z, B, Z85C30_CTS, false);
        } else {
            z85c30_set_trxc(&g_z, B, 1000000u);
        }
        CHECK_EQ(g_out.sent, 1u);
        CHECK(z85c30_next(&g_z) == g_now + 150u);
    }

    /* and without a wire to tell of a character */
    fresh();
    g_z.tx = NULL;
    set_up(A, LOOP);
    round_trip(A, 0x21u);
    CHECK_EQ(take(A), 0x21u);
    wr(A, 14u, 0x03u | ECHO);
    z85c30_rx(&g_z, A, 0x22u);
    CHECK_EQ(take(A), 0x22u);
    CHECK_EQ(g_out.sent, 0u);
}

void test_z85c30(void)
{
    test_access();
    test_times();
    test_no_clock();
    test_buffer();
    test_short_characters();
    test_loop();
    test_errors();
    test_fifo();
    test_from_outside();
    test_rx_all();
    test_rx_first();
    test_tx_interrupt();
    test_pins();
    test_break();
    test_underrun();
    test_zero_count();
    test_priority();
    test_vector();
    test_requests();
    test_resets();
    test_told();
}
