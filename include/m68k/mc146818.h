/* SPDX-License-Identifier: Apache-2.0 */
/*
 * mc146818.h - the MC146818A: a calendar, an alarm, a periodic interrupt, and
 * fifty bytes that a battery keeps, of which an Atari's ROM makes 48 its
 * settings and two their checksum.
 *
 * From Motorola's data sheet. The date is in the registers, as the program
 * chose to have it -- in binary or in decimal, of 24 hours or twice 12 --
 * and a second is added to it when one has gone by and somebody looks, or
 * when it is to interrupt. Not here: the change to and from summer time, on
 * the American dates of 1987.
 */
#ifndef MC146818_H
#define MC146818_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* The machine's, before mc146818_init. */
    uint64_t (*clock)(void *ctx); /* its time, `hz` to a second */
    void (*irq)(void *ctx, bool on); /* the line, each time it is worked out */
    void (*moved)(void *ctx); /* mc146818_next has another answer */
    void *ctx;
    uint32_t hz;
    uint32_t first_year; /* the ROM's, for which register 9 is 0 */

    uint8_t reg[64];
    uint8_t index;
    uint64_t second_at; /* when the next one is */
    uint64_t divider_at; /* the periodic interrupt's: from here on */
    uint64_t periods; /* seen since then */
} mc146818_t;

/* As a machine whose battery is good comes on: the time is right, `wall`
 * being seconds since 1970, and the settings are what an Atari's ROM makes
 * of none, its checksum with them. */
void mc146818_init(mc146818_t *r, uint64_t wall);
/* One of the 48 settings, and the checksum of them all. */
void mc146818_keep(mc146818_t *r, uint32_t at, uint8_t v);
/* The RESET line: no interrupt is asked for any more. */
void mc146818_reset(mc146818_t *r);
/* Every second and every period that has gone by; and when somebody has to
 * call that next, or UINT64_MAX. */
void mc146818_run(mc146818_t *r);
uint64_t mc146818_next(const mc146818_t *r);

/* The address, or the register at it. */
uint8_t mc146818_read(mc146818_t *r, bool data);
void mc146818_write(mc146818_t *r, bool data, uint8_t v);

#ifdef __cplusplus
}
#endif

#endif
