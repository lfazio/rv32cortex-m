/* SPDX-License-Identifier: Apache-2.0 */
/*
 * nibble_rtc.h - the clocks an Amiga's battery keeps: OKI's MSM6242B, of the
 * 500's expansion and the 2000, and Ricoh's RP5C01, of the 3000 and 4000.
 *
 * Both are sixteen registers of four bits: a decimal digit of the date in each
 * of the first thirteen, and three to say how it goes on. The Ricoh has them
 * four times over -- the date, an alarm, and 26 nibbles of memory that the
 * battery keeps too.
 *
 * From OKI's data sheet of the MSM62X42B, and of the Ricoh's what the MSX2
 * Technical Handbook says (chapter 5.6). A second is added when one has gone
 * by and somebody looks. Not here: their one interrupt, which no Amiga has
 * wired, and so the flag for it and the alarm; and their registers for tests.
 */
#ifndef NIBBLE_RTC_H
#define NIBBLE_RTC_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The digits, as they are counted here; the last is the day of the week. */
#define NIBBLE_RTC_DIGITS 13u

typedef struct {
    /* The machine's, before nibble_rtc_init. */
    uint64_t (*clock)(void *ctx); /* its time, `hz` to a second */
    void *ctx;
    uint32_t hz;
    bool ricoh;

    uint8_t digit[NIBBLE_RTC_DIGITS];
    bool by_24;
    uint8_t control[3]; /* registers 13 to 15 */
    uint8_t leap; /* the Ricoh's: 0 in a leap year */
    uint8_t page[3][13]; /* its others: the alarm, and the memory */
    uint64_t seen; /* it is right up to here, */
    uint64_t part; /* but for this much of a second */
    bool owed; /* the OKI's: one that went by while it was held */
} nibble_rtc_t;

/* As a machine whose battery is good comes on: `wall` is seconds since 1970. */
void nibble_rtc_init(nibble_rtc_t *r, uint64_t wall);

/* The four bits of register `reg`, 0 to 15. */
uint8_t nibble_rtc_read(nibble_rtc_t *r, uint32_t reg);
void nibble_rtc_write(nibble_rtc_t *r, uint32_t reg, uint8_t v);

#ifdef __cplusplus
}
#endif

#endif /* NIBBLE_RTC_H */
