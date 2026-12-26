/* SPDX-License-Identifier: Apache-2.0 */
/*
 * nibble_rtc.c - the MSM6242B and the RP5C01. See nibble_rtc.h.
 */

#include "m68k/nibble_rtc.h"

#include <string.h>

enum { S1 = 0, S10, MI1, MI10, H1, H10, D1, D10, MO1, MO10, Y1, Y10, WEEK };

/* Which digit a register is, the OKI's and the Ricoh's; and its bits. */
static const uint8_t k_digit[2][NIBBLE_RTC_DIGITS] = {
    {S1, S10, MI1, MI10, H1, H10, D1, D10, MO1, MO10, Y1, Y10, WEEK},
    {S1, S10, MI1, MI10, H1, H10, WEEK, D1, D10, MO1, MO10, Y1, Y10},
};
static const uint8_t k_bits[NIBBLE_RTC_DIGITS] = {15u, 7u, 15u, 7u,  15u, 7u, 15u,
                                                  3u,  15u, 1u, 15u, 15u, 7u};

/* What is there of the alarm's registers, two of which are not the alarm's. */
static const uint8_t k_alarm[13] = {0u,  0u, 15u, 7u, 15u, 3u, 7u,
                                    15u, 3u, 0u,  1u, 3u,  0u};
#define BY_24 10u
#define LEAP 11u

/* the OKI's control registers */
#define D_HOLD 1u
#define D_BUSY 2u
#define D_ADJUST 8u
#define F_REST 1u
#define F_STOP 2u
#define F_24 4u
/* the Ricoh's */
#define MODE_PAGE 3u
#define MODE_GOES 8u
#define RESET_ALARM 1u
#define RESET_PART 2u

/* ------------------------------------------------------------------ */
/* The calendar                                                        */
/* ------------------------------------------------------------------ */

static uint32_t pair(const nibble_rtc_t *r, uint32_t low)
{
    return 10u * r->digit[low + 1u] + r->digit[low];
}

static void set_pair(nibble_rtc_t *r, uint32_t low, uint32_t v)
{
    r->digit[low] = (uint8_t)(v % 10u);
    r->digit[low + 1u] = (uint8_t)(v / 10u % 10u);
}

/* Twelve hours are 0 to 11, with a bit for the afternoon in the ten's. */
static uint8_t afternoon(const nibble_rtc_t *r)
{
    return r->ricoh ? 2u : 4u;
}

static uint32_t hour(const nibble_rtc_t *r)
{
    const uint32_t tens = r->digit[H10];

    if (r->by_24) {
        return 10u * (tens & 3u) + r->digit[H1];
    }
    return 10u * (tens & 1u) + r->digit[H1] + (((tens & afternoon(r)) != 0u) ? 12u : 0u);
}

static void set_hour(nibble_rtc_t *r, uint32_t h)
{
    if (r->by_24) {
        set_pair(r, H1, h);
        return;
    }
    set_pair(r, H1, h % 12u);
    if (h >= 12u) {
        r->digit[H10] |= afternoon(r);
    }
}

static uint32_t days_in(uint32_t month, bool leap)
{
    static const uint8_t k_days[12] = {31u, 28u, 31u, 30u, 31u, 30u,
                                       31u, 31u, 30u, 31u, 30u, 31u};

    if (month == 0u || month > 12u) {
        return 31u;
    }
    return k_days[month - 1u] + ((month == 2u && leap) ? 1u : 0u);
}

/* One of a pair more. True when nothing above it moves. */
static bool step(nibble_rtc_t *r, uint32_t low, uint32_t first, uint32_t last)
{
    const uint32_t v = pair(r, low);

    set_pair(r, low, (v >= last) ? first : v + 1u);
    return v < last;
}

static void next_minute(nibble_rtc_t *r)
{
    const bool leap = r->ricoh ? r->leap == 0u : pair(r, Y1) % 4u == 0u;
    uint32_t h;

    if (step(r, MI1, 0u, 59u)) {
        return;
    }
    h = hour(r);
    set_hour(r, (h >= 23u) ? 0u : h + 1u);
    if (h < 23u) {
        return;
    }
    r->digit[WEEK] = (r->digit[WEEK] >= 6u) ? 0u : (uint8_t)(r->digit[WEEK] + 1u);
    if (step(r, D1, 1u, days_in(pair(r, MO1), leap)) || step(r, MO1, 1u, 12u)) {
        return;
    }
    (void)step(r, Y1, 0u, 99u);
    r->leap = (uint8_t)((r->leap + 1u) & 3u);
}

static void next_second(nibble_rtc_t *r)
{
    if (!step(r, S1, 0u, 59u)) {
        next_minute(r);
    }
}

static void run(nibble_rtc_t *r)
{
    const uint64_t now = r->clock(r->ctx);
    const uint64_t gone = now - r->seen;
    uint64_t n;

    r->seen = now;
    if (!r->ricoh && (r->control[2] & (F_REST | F_STOP)) != 0u) {
        r->part = ((r->control[2] & F_REST) != 0u) ? 0u : r->part;
        return;
    }
    n = (r->part + gone) / r->hz;
    r->part = (r->part + gone) % r->hz;
    if (r->ricoh && (r->control[0] & MODE_GOES) == 0u) {
        return; /* and they are lost */
    }
    if (!r->ricoh && (r->control[0] & D_HOLD) != 0u) {
        r->owed = r->owed || n != 0u; /* one of them it will make good */
        return;
    }
    while (n-- != 0u) {
        next_second(r);
    }
}

/* ------------------------------------------------------------------ */
/* Starting it                                                         */
/* ------------------------------------------------------------------ */

void nibble_rtc_init(nibble_rtc_t *r, uint64_t wall)
{
    const uint32_t of_day = (uint32_t)(wall % 86400u);
    uint32_t days = (uint32_t)(wall / 86400u);
    uint32_t year = 1970u;
    uint32_t month = 1u;

    r->by_24 = true;
    memset(r->digit, 0, sizeof(r->digit));
    memset(r->page, 0, sizeof(r->page));
    r->control[0] = r->ricoh ? MODE_GOES : 0u;
    r->control[1] = 0u;
    r->control[2] = 0u;
    r->digit[WEEK] = (uint8_t)((days + 4u) % 7u); /* 1970 began on a Thursday */
    while (days >= ((year % 4u == 0u) ? 366u : 365u)) { /* good until 2100 */
        days -= (year % 4u == 0u) ? 366u : 365u;
        year++;
    }
    while (days >= days_in(month, year % 4u == 0u)) {
        days -= days_in(month, year % 4u == 0u);
        month++;
    }
    set_pair(r, Y1, year % 100u);
    set_pair(r, MO1, month);
    set_pair(r, D1, days + 1u);
    set_hour(r, of_day / 3600u);
    set_pair(r, MI1, of_day / 60u % 60u);
    set_pair(r, S1, of_day % 60u);
    r->leap = (uint8_t)(year % 4u);
    r->seen = r->clock(r->ctx);
    r->part = 0u;
    r->owed = false;
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

static uint32_t page(const nibble_rtc_t *r)
{
    return r->ricoh ? r->control[0] & MODE_PAGE : 0u;
}

uint8_t nibble_rtc_read(nibble_rtc_t *r, uint32_t reg)
{
    const uint32_t p = page(r);

    run(r);
    if (reg < NIBBLE_RTC_DIGITS) {
        if (p == 0u) {
            return r->digit[k_digit[r->ricoh ? 1u : 0u][reg]];
        }
        if (p == 1u && reg == BY_24) {
            return r->by_24 ? 1u : 0u;
        }
        return (p == 1u && reg == LEAP) ? r->leap : r->page[p - 1u][reg];
    }
    if (r->ricoh) {
        return (reg == 13u) ? r->control[0] : 0u; /* the rest can only be written */
    }
    if (reg == 13u) {
        /* it is busy whenever nobody holds it */
        return ((r->control[0] & D_HOLD) != 0u) ? D_HOLD : D_BUSY;
    }
    return r->control[reg - 13u];
}

static void oki_control(nibble_rtc_t *r, uint32_t reg, uint8_t v)
{
    if (reg == 15u) {
        /* how many hours can be said only while it is reset */
        r->control[2] = ((v & F_REST) != 0u)
                            ? v
                            : (uint8_t)((v & ~F_24) | (r->control[2] & F_24));
        r->by_24 = (r->control[2] & F_24) != 0u;
        return;
    }
    r->control[reg - 13u] = v;
    if (reg != 13u) {
        return;
    }
    if ((v & D_ADJUST) != 0u) {
        const bool up = pair(r, S1) >= 30u;

        set_pair(r, S1, 0u);
        r->part = 0u;
        if (up) {
            next_minute(r);
        }
    }
    if ((v & D_HOLD) == 0u && r->owed) {
        r->owed = false;
        next_second(r);
    }
}

static void ricoh_control(nibble_rtc_t *r, uint32_t reg, uint8_t v)
{
    if (reg == 13u) {
        r->control[0] = v;
    } else if (reg == 15u) {
        if ((v & RESET_ALARM) != 0u) {
            for (uint32_t i = 0u; i < BY_24; i++) {
                r->page[0][i] = 0u;
            }
        }
        if ((v & RESET_PART) != 0u) {
            r->part = 0u;
        }
    }
}

void nibble_rtc_write(nibble_rtc_t *r, uint32_t reg, uint8_t v)
{
    const uint32_t p = page(r);

    v &= 15u;
    run(r);
    if (reg >= NIBBLE_RTC_DIGITS) {
        if (r->ricoh) {
            ricoh_control(r, reg, v);
        } else {
            oki_control(r, reg, v);
        }
    } else if (p == 0u) {
        const uint32_t d = k_digit[r->ricoh ? 1u : 0u][reg];

        /* half a day is a bit of its own on the OKI, and only when it counts */
        r->digit[d] = v & k_bits[d] & ((d == H10 && (r->ricoh || r->by_24)) ? 3u : 15u);
    } else if (p != 1u) {
        r->page[p - 1u][reg] = v;
    } else if (reg == BY_24) {
        r->by_24 = (v & 1u) != 0u;
    } else if (reg == LEAP) {
        r->leap = v & 3u;
    } else {
        r->page[0][reg] = v & k_alarm[reg];
    }
}
