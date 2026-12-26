/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_nibblertc.c - the two clocks an Amiga's battery keeps, against the
 * calendar of the C library: from any second of 1978 to 2077, any time later,
 * by either chip and either way to count the hours. And what each one's own
 * registers do to the seconds that go by, from their manuals.
 */
#include "tests.h"

#include "m68k/nibble_rtc.h"

#include <string.h>
#include <time.h>

#define HZ 1000u

static nibble_rtc_t g_r;
static uint64_t g_now;

static uint64_t now(void *ctx)
{
    CHECK(ctx == &g_r);
    return g_now;
}

static void start(bool ricoh, uint64_t wall)
{
    memset(&g_r, 0xA5, sizeof(g_r));
    g_r.clock = now;
    g_r.ctx = &g_r;
    g_r.hz = HZ;
    g_r.ricoh = ricoh;
    nibble_rtc_init(&g_r, wall);
}

/* The registers of a date, by the chips' own tables. */
static void digits_of(bool ricoh, bool by_24, uint64_t wall, uint8_t out[13])
{
    const time_t t = (time_t)wall;
    struct tm tm;
    uint32_t h;
    uint32_t half = 0u;

    (void)gmtime_r(&t, &tm);
    h = (uint32_t)tm.tm_hour;
    if (!by_24) {
        half = (h >= 12u) ? (ricoh ? 2u : 4u) : 0u;
        h %= 12u;
    }
    {
        const uint32_t v[6] = {(uint32_t)tm.tm_sec, (uint32_t)tm.tm_min, h,
                               (uint32_t)tm.tm_mday, (uint32_t)tm.tm_mon + 1u,
                               (uint32_t)tm.tm_year % 100u};
        uint32_t at = 0u;

        for (uint32_t i = 0u; i < 6u; i++) {
            if (ricoh && i == 3u) {
                out[at++] = (uint8_t)tm.tm_wday;
            }
            out[at++] = (uint8_t)(v[i] % 10u);
            out[at++] = (uint8_t)(v[i] / 10u + ((i == 2u) ? half : 0u));
        }
        if (!ricoh) {
            out[at] = (uint8_t)tm.tm_wday;
        }
    }
}

static bool says(bool ricoh, bool by_24, uint64_t wall)
{
    uint8_t want[13];
    bool ok = true;

    digits_of(ricoh, by_24, wall, want);
    for (uint32_t i = 0u; i < 13u; i++) {
        ok = ok && nibble_rtc_read(&g_r, i) == want[i];
    }
    return ok;
}

static uint32_t g_seed;

static uint32_t rnd(uint32_t n)
{
    g_seed = g_seed * 1664525u + 1013904223u;
    return (uint32_t)(((uint64_t)g_seed * n) >> 32);
}

static uint64_t some_time(void)
{
    /* 1978 to 2077, half of them in the last seconds of a month */
    const uint64_t t = 252460800u + (uint64_t)rnd(0xFFFFFFFFu) % 3155760000u;
    const time_t s = (time_t)t;
    struct tm tm;

    if (rnd(2u) == 0u) {
        return t;
    }
    (void)gmtime_r(&s, &tm);
    tm.tm_mday = 1;
    tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
    return (uint64_t)timegm(&tm) - rnd(4u);
}

static void test_calendar(void)
{
    uint32_t wrong = 0u;

    g_seed = 1u;
    for (uint32_t n = 0u; n < 20000u; n++) {
        const bool ricoh = (n & 1u) != 0u;
        const bool by_24 = (n & 2u) == 0u;
        uint64_t t = some_time();
        uint8_t set[13];

        g_now = rnd(100000u);
        start(ricoh, 0u);
        if (by_24 && (n & 4u) != 0u) {
            start(ricoh, t);
        } else {
            /* put there by a program, register by register */
            if (ricoh) {
                nibble_rtc_write(&g_r, 13u, 1u);
                nibble_rtc_write(&g_r, 10u, by_24 ? 1u : 0u);
                {
                    const time_t s = (time_t)t;
                    struct tm tm;

                    (void)gmtime_r(&s, &tm);
                    nibble_rtc_write(&g_r, 11u, (uint8_t)(tm.tm_year % 4));
                }
                nibble_rtc_write(&g_r, 13u, 0u);
            } else {
                nibble_rtc_write(&g_r, 15u, by_24 ? 5u : 1u);
                nibble_rtc_write(&g_r, 15u, by_24 ? 4u : 0u);
                nibble_rtc_write(&g_r, 13u, 1u);
            }
            digits_of(ricoh, by_24, t, set);
            for (uint32_t i = 0u; i < 13u; i++) {
                nibble_rtc_write(&g_r, i, set[i]);
            }
            nibble_rtc_write(&g_r, 13u, ricoh ? 8u : 0u);
        }
        for (uint32_t i = 0u; i < 4u; i++) {
            const uint32_t s = rnd((i == 3u) ? 100000u : 4u);

            wrong += says(ricoh, by_24, t) ? 0u : 1u;
            g_now += (uint64_t)s * HZ;
            t += s;
        }
        wrong += says(ricoh, by_24, t) ? 0u : 1u;
    }
    CHECK_EQ(wrong, 0u);
}

/* One second later, to the thousandth. */
static bool ticks_at(bool ricoh, uint64_t t, uint32_t ms)
{
    bool ok;

    g_now += ms - 1u;
    ok = says(ricoh, true, t);
    g_now += 1u;
    return ok && says(ricoh, true, t + 1u);
}

#define NOON 725889600u /* of the first of 1993, a Friday */

static void test_oki(void)
{
    g_now = 77u;
    start(false, NOON);
    CHECK_EQ(nibble_rtc_read(&g_r, 13u), 2u); /* busy, when it is not held */
    CHECK(ticks_at(false, NOON, HZ));

    /* held for less than two of its seconds, it makes good the one */
    g_now += 500u;
    nibble_rtc_write(&g_r, 13u, 1u);
    CHECK_EQ(nibble_rtc_read(&g_r, 13u), 1u);
    g_now += 499u;
    CHECK(says(false, true, NOON + 1u));
    g_now += 900u;
    CHECK(says(false, true, NOON + 1u));
    nibble_rtc_write(&g_r, 13u, 0u);
    CHECK(says(false, true, NOON + 2u));
    CHECK(ticks_at(false, NOON + 2u, 101u));
    /* and only one of more */
    nibble_rtc_write(&g_r, 13u, 1u);
    g_now += 5u * HZ;
    nibble_rtc_write(&g_r, 13u, 0u);
    CHECK(says(false, true, NOON + 4u));
    nibble_rtc_write(&g_r, 13u, 1u);
    nibble_rtc_write(&g_r, 13u, 0u);
    CHECK(says(false, true, NOON + 4u));

    /* stopped, it keeps its part of a second; reset, it has none */
    g_now += 300u;
    nibble_rtc_write(&g_r, 15u, 2u);
    CHECK_EQ(nibble_rtc_read(&g_r, 15u), 2u);
    g_now += 10u * HZ;
    CHECK(says(false, true, NOON + 4u));
    nibble_rtc_write(&g_r, 15u, 0u);
    CHECK(ticks_at(false, NOON + 4u, 700u));
    g_now += 300u;
    nibble_rtc_write(&g_r, 15u, 5u);
    g_now += 10u * HZ;
    CHECK(says(false, true, NOON + 5u));
    nibble_rtc_write(&g_r, 15u, 4u);
    CHECK(ticks_at(false, NOON + 5u, HZ));

    /* to the nearest minute */
    start(false, NOON + 29u);
    g_now += 600u;
    nibble_rtc_write(&g_r, 13u, 8u);
    CHECK_EQ(nibble_rtc_read(&g_r, 13u), 2u);
    CHECK(ticks_at(false, NOON, HZ));
    start(false, NOON - 30u);
    nibble_rtc_write(&g_r, 13u, 8u);
    CHECK(says(false, true, NOON));
    start(false, NOON - 31u);
    nibble_rtc_write(&g_r, 13u, 8u);
    CHECK(says(false, true, NOON - 60u));

    /* how it counts hours is written only while it is reset */
    start(false, NOON);
    nibble_rtc_write(&g_r, 15u, 5u);
    nibble_rtc_write(&g_r, 15u, 0u);
    CHECK_EQ(nibble_rtc_read(&g_r, 15u), 4u);
    nibble_rtc_write(&g_r, 15u, 1u);
    nibble_rtc_write(&g_r, 15u, 4u);
    CHECK_EQ(nibble_rtc_read(&g_r, 15u), 0u);
    nibble_rtc_write(&g_r, 14u, 0x16u);
    CHECK_EQ(nibble_rtc_read(&g_r, 14u), 6u);
    CHECK_EQ(nibble_rtc_read(&g_r, 13u), 2u);
    CHECK_EQ(nibble_rtc_read(&g_r, 15u), 0u);
}

/* What there is of each digit: the OKI's table, and the Ricoh's. */
static void test_bits(void)
{
    static const uint8_t k_oki[13] = {15u, 7u, 15u, 7u,  15u, 3u, 15u,
                                      3u,  15u, 1u, 15u, 15u, 7u};
    static const uint8_t k_ricoh[2][13] = {
        {15u, 7u, 15u, 7u, 15u, 3u, 7u, 15u, 3u, 15u, 1u, 15u, 15u},
        {0u, 0u, 15u, 7u, 15u, 3u, 7u, 15u, 3u, 0u, 1u, 3u, 0u}};

    for (uint32_t i = 0u; i < 13u; i++) {
        start(false, NOON);
        nibble_rtc_write(&g_r, i, 0xFFu);
        CHECK_EQ(nibble_rtc_read(&g_r, i), k_oki[i]);
        for (uint32_t p = 0u; p < 4u; p++) {
            start(true, NOON);
            nibble_rtc_write(&g_r, 13u, (uint8_t)p);
            nibble_rtc_write(&g_r, i, 0xFFu);
            CHECK_EQ(nibble_rtc_read(&g_r, i), (p < 2u) ? k_ricoh[p][i] : 15u);
            nibble_rtc_write(&g_r, i, 0u);
            CHECK_EQ(nibble_rtc_read(&g_r, i), 0u);
        }
    }
    start(false, NOON);
    nibble_rtc_write(&g_r, 15u, 1u); /* half days */
    nibble_rtc_write(&g_r, 5u, 0xFFu);
    CHECK_EQ(nibble_rtc_read(&g_r, 5u), 7u);
}

static void test_ricoh(void)
{
    g_now = 5u;
    start(true, NOON);
    CHECK_EQ(nibble_rtc_read(&g_r, 13u), 8u);
    CHECK(ticks_at(true, NOON, HZ));

    /* stopped, it loses the seconds and not their parts */
    g_now += 300u;
    nibble_rtc_write(&g_r, 13u, 0u);
    g_now += 3u * HZ;
    CHECK(says(true, true, NOON + 1u));
    nibble_rtc_write(&g_r, 13u, 8u);
    CHECK(ticks_at(true, NOON + 1u, 700u));
    g_now += 300u;
    nibble_rtc_write(&g_r, 15u, 1u);
    CHECK(ticks_at(true, NOON + 2u, 700u));
    g_now += 300u;
    nibble_rtc_write(&g_r, 15u, 2u); /* unless it is told to */
    CHECK(ticks_at(true, NOON + 3u, HZ));

    /* each page is its own, and the alarm alone is reset */
    for (uint32_t p = 1u; p < 4u; p++) {
        nibble_rtc_write(&g_r, 13u, (uint8_t)(8u | p));
        for (uint32_t i = 0u; i < 13u; i++) {
            nibble_rtc_write(&g_r, i, (uint8_t)(3u * p + i));
        }
    }
    nibble_rtc_write(&g_r, 13u, 9u);
    nibble_rtc_write(&g_r, 15u, 2u); /* the part of a second, and no alarm */
    CHECK_EQ(nibble_rtc_read(&g_r, 2u), 5u);
    nibble_rtc_write(&g_r, 15u, 1u);
    for (uint32_t p = 2u; p < 4u; p++) {
        nibble_rtc_write(&g_r, 13u, (uint8_t)(8u | p));
        CHECK_EQ(nibble_rtc_read(&g_r, 13u), 8u | p);
        for (uint32_t i = 0u; i < 13u; i++) {
            CHECK_EQ(nibble_rtc_read(&g_r, i), (3u * p + i) & 15u);
        }
    }
    nibble_rtc_write(&g_r, 13u, 9u);
    for (uint32_t i = 0u; i < 13u; i++) {
        CHECK_EQ(nibble_rtc_read(&g_r, i), (i == 10u) ? 1u : (i == 11u) ? 2u : 0u);
    }
    /* those that are only written */
    CHECK_EQ(nibble_rtc_read(&g_r, 14u), 0u);
    CHECK_EQ(nibble_rtc_read(&g_r, 15u), 0u);
    nibble_rtc_write(&g_r, 13u, 8u);
    CHECK(says(true, true, NOON + 4u));
}

/* A month that is none, which a program can write and no calendar has: 31
 * days, and January comes after. And the Ricoh's count of years. */
static void test_odd(void)
{
    static const uint8_t k_month[4] = {0u, 13u, 16u, 19u};

    g_now = 0u;
    for (uint32_t i = 0u; i < 4u; i++) {
        start(false, NOON + 43199u); /* the last second of a day */
        nibble_rtc_write(&g_r, 6u, 0u);
        nibble_rtc_write(&g_r, 7u, 3u);
        nibble_rtc_write(&g_r, 8u, k_month[i] % 10u);
        nibble_rtc_write(&g_r, 9u, k_month[i] / 10u);
        g_now += HZ;
        CHECK_EQ(nibble_rtc_read(&g_r, 6u), 1u);
        CHECK_EQ(nibble_rtc_read(&g_r, 7u), 3u);
        CHECK_EQ(nibble_rtc_read(&g_r, 8u), k_month[i] % 10u);
        g_now += 86400u * (uint64_t)HZ;
        CHECK_EQ(nibble_rtc_read(&g_r, 6u), 1u);
        CHECK_EQ(nibble_rtc_read(&g_r, 7u), 0u);
        CHECK_EQ(nibble_rtc_read(&g_r, 8u), 1u);
        CHECK_EQ(nibble_rtc_read(&g_r, 9u), 0u);
    }
    for (uint32_t year = 1992u; year < 1997u; year++) {
        struct tm tm = {.tm_year = (int)year - 1900, .tm_mon = 11, .tm_mday = 31,
                        .tm_hour = 23, .tm_min = 59, .tm_sec = 59};

        start(true, (uint64_t)timegm(&tm));
        nibble_rtc_write(&g_r, 13u, 9u);
        CHECK_EQ(nibble_rtc_read(&g_r, 11u), year % 4u);
        g_now += HZ;
        CHECK_EQ(nibble_rtc_read(&g_r, 11u), (year + 1u) % 4u);
    }
    /* what is in the RAM of the pages when it is switched on */
    for (uint32_t p = 1u; p < 4u; p++) {
        start(true, NOON);
        nibble_rtc_write(&g_r, 13u, (uint8_t)(8u | p));
        for (uint32_t i = 0u; i < 10u; i++) {
            CHECK_EQ(nibble_rtc_read(&g_r, i), 0u);
        }
    }
    start(false, NOON);
    CHECK_EQ(nibble_rtc_read(&g_r, 14u), 0u);
}

void test_nibblertc(void)
{
    test_calendar();
    test_odd();
    test_oki();
    test_ricoh();
    test_bits();
}
