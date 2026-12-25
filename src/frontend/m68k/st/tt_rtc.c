/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tt_rtc.c - the MC146818A: a calendar, an alarm, a periodic interrupt, and
 * fifty bytes that a battery keeps, of which the ROM makes 48 its settings
 * and two their checksum.
 *
 * From Motorola's data sheet. The date is in the registers, as the program
 * chose to have it -- in binary or in decimal, of 24 hours or twice 12 --
 * and a second is added to it when one has gone by and somebody looks, or
 * when it is to interrupt. Not here: the change to and from summer time, on
 * the American dates of 1987.
 */

#include "tt.h"

#include <string.h>

enum { SECOND = 0, SECOND_AL, MINUTE, MINUTE_AL, HOUR, HOUR_AL, WEEKDAY, DAY,
       MONTH, YEAR, REG_A, REG_B, REG_C, REG_D };

#define A_UIP 0x80u
#define B_SET 0x80u
#define B_BINARY 0x04u
#define B_24 0x02u
#define C_IRQ 0x80u
#define C_PERIOD 0x40u
#define C_ALARM 0x20u
#define C_UPDATE 0x10u
#define D_VALID 0x80u
#define ENABLES 0x70u /* in B where C has their flags */

#define FIRST_YEAR 1968 /* the TT's: register 9 is 0 */

/* From when it says it is about to update to when it has. */
#define UPDATE_TAKES ST_US(244u + 1984u)

/* ------------------------------------------------------------------ */
/* The calendar                                                        */
/* ------------------------------------------------------------------ */

static uint32_t number(const tt_rtc_t *r, uint8_t v)
{
    return ((r->reg[REG_B] & B_BINARY) != 0u) ? v
                                             : (uint32_t)(v >> 4) * 10u + (v & 15u);
}

static uint8_t digits(const tt_rtc_t *r, uint32_t v)
{
    return (uint8_t)(((r->reg[REG_B] & B_BINARY) != 0u) ? v
                                                       : (v / 10u) << 4 | v % 10u);
}

static uint32_t hour_of(const tt_rtc_t *r, uint8_t v)
{
    if ((r->reg[REG_B] & B_24) != 0u) {
        return number(r, v);
    }
    return number(r, v & 0x7Fu) % 12u + (((v & 0x80u) != 0u) ? 12u : 0u);
}

static uint8_t hour_as(const tt_rtc_t *r, uint32_t h)
{
    if ((r->reg[REG_B] & B_24) != 0u) {
        return digits(r, h);
    }
    return digits(r, (h % 12u == 0u) ? 12u : h % 12u) | ((h >= 12u) ? 0x80u : 0u);
}

static uint32_t days_in(uint32_t month, uint32_t year)
{
    static const uint8_t k_days[12] = {31u, 28u, 31u, 30u, 31u, 30u,
                                       31u, 31u, 30u, 31u, 30u, 31u};

    if (month == 0u || month > 12u) {
        return 31u;
    }
    return k_days[month - 1u] + ((month == 2u && year % 4u == 0u) ? 1u : 0u);
}

/* One second more. True when a register's end was not reached: nothing
 * above it moves. */
static bool step(tt_rtc_t *r, uint32_t reg, uint32_t first, uint32_t last)
{
    const uint32_t v = number(r, r->reg[reg]);

    r->reg[reg] = digits(r, (v >= last) ? first : v + 1u);
    return v < last;
}

static void tick(tt_rtc_t *r)
{
    uint32_t hour;

    if (step(r, SECOND, 0u, 59u) || step(r, MINUTE, 0u, 59u)) {
        return;
    }
    hour = hour_of(r, r->reg[HOUR]);
    r->reg[HOUR] = hour_as(r, (hour >= 23u) ? 0u : hour + 1u);
    if (hour < 23u) {
        return;
    }
    (void)step(r, WEEKDAY, 1u, 7u);
    if (!step(r, DAY, 1u,
              days_in(number(r, r->reg[MONTH]), number(r, r->reg[YEAR]))) &&
        !step(r, MONTH, 1u, 12u)) {
        (void)step(r, YEAR, 0u, 99u);
    }
}

static bool alarm(const tt_rtc_t *r)
{
    static const uint8_t k_pairs[3] = {SECOND, MINUTE, HOUR};

    for (uint32_t i = 0u; i < 3u; i++) {
        const uint8_t want = r->reg[k_pairs[i] + 1u];

        if (want < 0xC0u && want != r->reg[k_pairs[i]]) { /* or any will do */
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Time                                                                */
/* ------------------------------------------------------------------ */

static bool counting(const tt_rtc_t *r)
{
    return (r->reg[REG_A] & 0x70u) < 0x60u; /* the divider is not held */
}

/* The periodic interrupt's rate, or 0. The data sheet's table, for a clock
 * of 32768 Hz: its first two are as the sixth and seventh are. */
static uint32_t rate(const tt_rtc_t *r)
{
    const uint32_t rs = r->reg[REG_A] & 15u;

    return (rs == 0u) ? 0u : 32768u >> (((rs < 3u) ? rs + 7u : rs) - 1u);
}

static uint64_t periods(const tt_t *t)
{
    const tt_rtc_t *const r = &t->rtc;

    return (rate(r) == 0u || !counting(r))
               ? 0u
               : st_scale(st_now(t->s) - r->divider_at, rate(r), ST_HZ);
}

static void wait_for_next(tt_t *t)
{
    tt_rtc_t *const r = &t->rtc;
    const uint8_t on = r->reg[REG_B];
    uint64_t when = ST_NEVER;

    if ((on & (C_ALARM | C_UPDATE)) != 0u && (on & B_SET) == 0u && counting(r)) {
        when = r->second_at;
    }
    if ((on & C_PERIOD) != 0u && rate(r) != 0u && counting(r)) {
        const uint64_t n = periods(t) + 1u;
        uint64_t at = r->divider_at + st_scale(n, ST_HZ, rate(r));

        at += (st_scale(at - r->divider_at, rate(r), ST_HZ) < n) ? 1u : 0u;
        when = (at < when) ? at : when;
    }
    tt_at(t, TT_EV_RTC, when);
}

static void flags(tt_t *t)
{
    tt_rtc_t *const r = &t->rtc;
    const bool on = (r->reg[REG_B] & r->reg[REG_C] & ENABLES) != 0u;

    r->reg[REG_C] = (uint8_t)((r->reg[REG_C] & ENABLES) | (on ? C_IRQ : 0u));
    mc68901_set_input(&t->mfp, TT_LINE_RTC, !on);
}

/* Every second and every period that has gone by. */
static void up_to_now(tt_t *t)
{
    tt_rtc_t *const r = &t->rtc;
    const uint64_t now = st_now(t->s);
    const uint64_t n = periods(t);

    if (n != r->periods) {
        r->periods = n;
        r->reg[REG_C] |= C_PERIOD;
    }
    while (counting(r) && r->second_at <= now) {
        r->second_at += ST_HZ;
        if ((r->reg[REG_B] & B_SET) == 0u) {
            tick(r);
            r->reg[REG_C] |= C_UPDATE | (alarm(r) ? C_ALARM : 0u);
        }
    }
    flags(t);
}

void tt_rtc_event(tt_t *t)
{
    up_to_now(t);
    wait_for_next(t);
}

/* ------------------------------------------------------------------ */
/* Starting it                                                         */
/* ------------------------------------------------------------------ */

/* The date of `days` since 1970, a Thursday (Howard Hinnant's algorithm,
 * from the first of a March). */
static void set_date(tt_rtc_t *r, uint32_t days)
{
    const uint32_t z = days + 719468u;
    const uint32_t era = z / 146097u;
    const uint32_t doe = z % 146097u;
    const uint32_t yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    const uint32_t doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    const uint32_t mp = (5u * doy + 2u) / 153u;
    const uint32_t month = (mp < 10u) ? mp + 3u : mp - 9u;
    const uint32_t year = yoe + era * 400u + ((month <= 2u) ? 1u : 0u);

    r->reg[DAY] = digits(r, doy - (153u * mp + 2u) / 5u + 1u);
    r->reg[MONTH] = digits(r, month);
    r->reg[YEAR] = digits(r, (year - FIRST_YEAR) % 100u);
    r->reg[WEEKDAY] = digits(r, (days + 4u) % 7u + 1u);
}

/* As a machine whose battery is good comes on: the time is right, and the
 * settings are what the ROM makes of none, its checksum with them. */
void tt_rtc_init(tt_t *t)
{
    tt_rtc_t *const r = &t->rtc;
    const uint64_t wall = (t->s->io.wall_time != 0u) ? t->s->io.wall_time
                                                     : 725846400u; /* 1993 */
    const uint32_t day = (uint32_t)(wall % 86400u);

    memset(r, 0, sizeof(*r));
    r->reg[REG_A] = 0x2Au;
    r->reg[REG_B] = B_BINARY | B_24;
    r->reg[REG_D] = D_VALID;
    r->reg[62] = 0xFFu;
    set_date(r, (uint32_t)(wall / 86400u));
    r->reg[HOUR] = hour_as(r, day / 3600u);
    r->reg[MINUTE] = digits(r, day / 60u % 60u);
    r->reg[SECOND] = digits(r, day % 60u);
    r->divider_at = st_now(t->s);
    r->second_at = r->divider_at + ST_HZ;
}

/* The RESET line: no interrupt is asked for any more. */
void tt_rtc_reset(tt_t *t)
{
    tt_rtc_t *const r = &t->rtc;

    r->reg[REG_B] &= (uint8_t)~(ENABLES | 0x08u);
    r->reg[REG_C] = 0u;
    flags(t);
    wait_for_next(t);
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

uint8_t tt_rtc_read(tt_t *t, bool data)
{
    tt_rtc_t *const r = &t->rtc;
    uint8_t v;

    if (!data) {
        return 0xFFu; /* the address is written alone */
    }
    up_to_now(t);
    v = r->reg[r->index];
    if (r->index == REG_A && counting(r) && (r->reg[REG_B] & B_SET) == 0u &&
        r->second_at - st_now(t->s) <= UPDATE_TAKES) {
        v |= A_UIP;
    }
    if (r->index == REG_C) {
        r->reg[REG_C] = 0u;
        flags(t);
        wait_for_next(t);
    }
    return v;
}

void tt_rtc_write(tt_t *t, bool data, uint8_t v)
{
    tt_rtc_t *const r = &t->rtc;

    if (!data) {
        r->index = v & 63u;
        return;
    }
    up_to_now(t);
    switch (r->index) {
    case REG_A: {
        const bool was = counting(r);

        r->reg[REG_A] = v & (uint8_t)~A_UIP;
        if (!was && counting(r)) {
            /* let go, it is half a second from its next */
            r->divider_at = st_now(t->s);
            r->second_at = r->divider_at + ST_HZ / 2u;
        }
        r->periods = periods(t);
        break;
    }
    case REG_B:
        r->reg[REG_B] = ((v & B_SET) != 0u) ? v & (uint8_t)~C_UPDATE : v;
        flags(t);
        break;
    case REG_C:
    case REG_D:
        return;
    default:
        r->reg[r->index] = v;
        return;
    }
    wait_for_next(t);
}
