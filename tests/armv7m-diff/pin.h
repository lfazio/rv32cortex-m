/* SPDX-License-Identifier: Apache-2.0 */
/*
 * pin.h - what a part without a pin for its trace says of it (rp2350_pin.c, n6_pin.c):
 * each keeps the frames of a formatter in its memory while etm.c asks, and prints them
 * behind the last question, a word a time, for run.py to write as a probe would have.
 */
#ifndef PIN_H
#define PIN_H

#include "diff.h"

#define REG(a) (*(volatile uint32_t *)(a))
#define UNLOCK 0xC5ACCE55u
#define PIN_WORDS 32768u

static void pin_x(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        diff_putc("0123456789abcdef"[(v >> i) & 15u]);
    }
}

static void pin_puts(const char *s)
{
    while (*s != '\0') {
        diff_putc(*s++);
    }
}

static void pin_say(const char *s, uint32_t v)
{
    pin_puts(s);
    pin_x(v);
    diff_putc('\n');
}

static void pin_print(const uint32_t *took, uint32_t words)
{
    pin_say("PIN-WORDS ", words);
    for (uint32_t i = 0u; i < words; i += 8u) {
        pin_puts("PIN ");
        for (uint32_t k = i; k < i + 8u && k < words; k++) {
            pin_x(took[k]);
        }
        diff_putc('\n');
    }
}

#endif
