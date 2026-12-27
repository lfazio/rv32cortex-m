/* SPDX-License-Identifier: Apache-2.0 */
/*
 * mc146818.c - the MC146818A. See mc146818.h.
 */

#include "m68k/mc146818.h"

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

#define NEVER UINT64_MAX
/* From when it says it is about to update to when it has, in microseconds. */
#define UPDATE_TAKES (244u + 1984u)

/* ------------------------------------------------------------------ */
/* The calendar                                                        */
/* ------------------------------------------------------------------ */

static uint32_t number(const mc146818_t *r, uint8_t v)
{
    return ((r->reg[REG_B] & B_BINARY) != 0u) ? v
                                             : (uint32_t)(v >> 4) * 10u + (v & 15u);
}

static uint8_t digits(const mc146818_t *r, uint32_t v)
{
    return (uint8_t)(((r->reg[REG_B] & B_BINARY) != 0u) ? v
                                                       : (v / 10u) << 4 | v % 10u);
}

static uint32_t hour_of(const mc146818_t *r, uint8_t v)
{
    if ((r->reg[REG_B] & B_24) != 0u) {
        return number(r, v);
    }
    return number(r, v & 0x7Fu) % 12u + (((v & 0x80u) != 0u) ? 12u : 0u);
}

static uint8_t hour_as(const mc146818_t *r, uint32_t h)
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
static bool step(mc146818_t *r, uint32_t reg, uint32_t first, uint32_t last)
{
    const uint32_t v = number(r, r->reg[reg]);

    r->reg[reg] = digits(r, (v >= last) ? first : v + 1u);
    return v < last;
}

static void tick(mc146818_t *r)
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

static bool alarm(const mc146818_t *r)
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

static bool counting(const mc146818_t *r)
{
    return (r->reg[REG_A] & 0x70u) < 0x60u; /* the divider is not held */
}

/* The periodic interrupt's rate, or 0. The data sheet's table, for a clock
 * of 32768 Hz: its first two are as the sixth and seventh are. */
static uint32_t rate(const mc146818_t *r)
{
    const uint32_t rs = r->reg[REG_A] & 15u;

    return (rs == 0u) ? 0u : 32768u >> (((rs < 3u) ? rs + 7u : rs) - 1u);
}

/* v * num / den, rounded down, where v may be a year of the clock. */
static uint64_t scale(uint64_t v, uint32_t num, uint32_t den)
{
    return v / den * num + v % den * num / den;
}

static uint64_t periods(const mc146818_t *r)
{
    return (rate(r) == 0u || !counting(r))
               ? 0u
               : scale(r->clock(r->ctx) - r->divider_at, rate(r), r->hz);
}

uint64_t mc146818_next(const mc146818_t *r)
{
    const uint8_t on = r->reg[REG_B];
    uint64_t when = NEVER;

    if ((on & (C_ALARM | C_UPDATE)) != 0u && (on & B_SET) == 0u && counting(r)) {
        when = r->second_at;
    }
    if ((on & C_PERIOD) != 0u && rate(r) != 0u && counting(r)) {
        const uint64_t n = periods(r) + 1u;
        uint64_t at = r->divider_at + scale(n, r->hz, rate(r));

        at += (scale(at - r->divider_at, rate(r), r->hz) < n) ? 1u : 0u;
        when = (at < when) ? at : when;
    }
    return when;
}

static void flags(mc146818_t *r)
{
    const bool on = (r->reg[REG_B] & r->reg[REG_C] & ENABLES) != 0u;

    r->reg[REG_C] = (uint8_t)((r->reg[REG_C] & ENABLES) | (on ? C_IRQ : 0u));
    r->irq(r->ctx, on);
}

/* Every second and every period that has gone by. */
void mc146818_run(mc146818_t *r)
{
    const uint64_t now = r->clock(r->ctx);
    const uint64_t n = periods(r);

    if (n != r->periods) {
        r->periods = n;
        r->reg[REG_C] |= C_PERIOD;
    }
    while (counting(r) && r->second_at <= now) {
        r->second_at += r->hz;
        if ((r->reg[REG_B] & B_SET) == 0u) {
            tick(r);
            r->reg[REG_C] |= C_UPDATE | (alarm(r) ? C_ALARM : 0u);
        }
    }
    flags(r);
}

/* ------------------------------------------------------------------ */
/* Starting it                                                         */
/* ------------------------------------------------------------------ */

/* The date of `days` since 1970, a Thursday (Howard Hinnant's algorithm,
 * from the first of a March). */
static void set_date(mc146818_t *r, uint32_t days)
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
    r->reg[YEAR] = digits(r, (year - r->first_year) % 100u);
    r->reg[WEEKDAY] = digits(r, (days + 4u) % 7u + 1u);
}

void mc146818_keep(mc146818_t *r, uint32_t at, uint8_t v)
{
    uint32_t sum = 0u;

    r->reg[14u + at] = v;
    for (uint32_t i = 14u; i < 62u; i++) {
        sum += r->reg[i];
    }
    r->reg[62] = (uint8_t)~sum;
    r->reg[63] = (uint8_t)sum;
}

void mc146818_init(mc146818_t *r, uint64_t wall)
{
    const uint32_t day = (uint32_t)(wall % 86400u);

    r->index = 0u;
    r->periods = 0u;
    memset(r->reg, 0, sizeof(r->reg));
    r->reg[REG_A] = 0x2Au;
    r->reg[REG_B] = B_BINARY | B_24;
    r->reg[REG_D] = D_VALID;
    mc146818_keep(r, 0u, 0u);
    set_date(r, (uint32_t)(wall / 86400u));
    r->reg[HOUR] = hour_as(r, day / 3600u);
    r->reg[MINUTE] = digits(r, day / 60u % 60u);
    r->reg[SECOND] = digits(r, day % 60u);
    r->divider_at = r->clock(r->ctx);
    r->second_at = r->divider_at + r->hz;
}

void mc146818_reset(mc146818_t *r)
{
    r->reg[REG_B] &= (uint8_t)~(ENABLES | 0x08u);
    r->reg[REG_C] = 0u;
    flags(r);
    r->moved(r->ctx);
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

uint8_t mc146818_read(mc146818_t *r, bool data)
{
    uint8_t v;

    if (!data) {
        return 0xFFu; /* the address is written alone */
    }
    mc146818_run(r);
    v = r->reg[r->index];
    if (r->index == REG_A && counting(r) && (r->reg[REG_B] & B_SET) == 0u &&
        r->second_at - r->clock(r->ctx) <= scale(UPDATE_TAKES, r->hz, 1000000u)) {
        v |= A_UIP;
    }
    if (r->index == REG_C) {
        r->reg[REG_C] = 0u;
        flags(r);
    }
    return v;
}

void mc146818_write(mc146818_t *r, bool data, uint8_t v)
{
    if (!data) {
        r->index = v & 63u;
        return;
    }
    mc146818_run(r);
    switch (r->index) {
    case REG_A: {
        const bool was = counting(r);

        r->reg[REG_A] = v & (uint8_t)~A_UIP;
        if (!was && counting(r)) {
            /* let go, it is half a second from its next */
            r->divider_at = r->clock(r->ctx);
            r->second_at = r->divider_at + r->hz / 2u;
        }
        r->periods = periods(r);
        break;
    }
    case REG_B:
        r->reg[REG_B] = ((v & B_SET) != 0u) ? v & (uint8_t)~C_UPDATE : v;
        flags(r);
        break;
    case REG_C:
    case REG_D:
        return;
    default:
        r->reg[r->index] = v;
        return;
    }
    r->moved(r->ctx);
}
