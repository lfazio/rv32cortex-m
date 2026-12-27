/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_pins.c - the guest part's pins: see emu_pins.h.
 */

#include "emu/emu_pins.h"

#include <stdio.h>
#include <string.h>

static void tell(const emu_pins_t *p, unsigned index)
{
    if (p->board != NULL && p->board->drive != NULL) {
        p->board->drive(p->board_ctx, &p->bank[index], index);
    }
}

void emu_pins_reset(emu_pins_t *p)
{
    for (unsigned i = 0u; i < p->count; i++) {
        emu_pin_bank_t *const b = &p->bank[i];

        b->now = (emu_pin_state_t){0u, 0u, 0u, 0u, 0u};
        b->shown = 0u;
        b->changes = 0u;
        tell(p, i);
    }
    p->changes++;
}

void emu_pins_connect(emu_pins_t *p, const emu_pins_board_t *board, void *ctx)
{
    p->board = board;
    p->board_ctx = ctx;
    for (unsigned i = 0u; i < p->count; i++) {
        tell(p, i);
    }
}

void emu_pins_set(emu_pins_t *p, unsigned index, const emu_pin_state_t *to)
{
    emu_pin_bank_t *const b = &p->bank[index];
    const emu_pin_state_t was = b->now;
    const unsigned seen = (unsigned)(was.out ^ to->out) |
                          (unsigned)(was.driven ^ to->driven) |
                          (unsigned)(was.level ^ to->level);

    if (seen == 0u && was.up == to->up && was.down == to->down) {
        return;
    }
    b->now = *to;
    b->shown = (uint16_t)(b->shown | to->out);
    if (seen != 0u) {
        const uint32_t n = (uint32_t)__builtin_popcount(seen);

        b->changes += n;
        p->changes += n;
    }
    tell(p, index);
}

uint16_t emu_pins_level(const emu_pins_t *p, unsigned index)
{
    const emu_pin_bank_t *const b = &p->bank[index];
    const emu_pin_state_t *const s = &b->now;
    uint16_t wired = 0u;
    uint16_t outside = 0u;

    if (p->board != NULL && p->board->sense != NULL) {
        outside = p->board->sense(p->board_ctx, index, &wired);
    }
    return (uint16_t)(((s->driven & s->level) |
                       (~s->driven & wired & outside) |
                       (~s->driven & ~wired & s->up)) &
                      b->pins);
}

unsigned emu_pins_find(const emu_pins_t *p, const char *name)
{
    unsigned i = 0u;

    while (i < p->count && strcmp(p->bank[i].name, name) != 0) {
        i++;
    }
    return i;
}

static char show(const emu_pin_bank_t *b, unsigned pin)
{
    const unsigned bit = 1u << pin;

    if ((b->pins & bit) == 0u) {
        return '-';
    }
    if ((b->now.out & bit) == 0u) {
        return '.';
    }
    if ((b->now.driven & bit) == 0u) {
        return 'z';
    }
    return (b->now.level & bit) != 0u ? '1' : '0';
}

size_t emu_pins_text(const emu_pins_t *p, char *buf, size_t size, uint32_t seq,
                     uint32_t ms)
{
    size_t at;

    if (size < EMU_PINS_LINE) {
        return 0u;
    }
    at = (size_t)snprintf(buf, size, "pins %lu %lu\n", (unsigned long)seq,
                          (unsigned long)ms);
    for (unsigned i = 0u; i < p->count; i++) {
        const emu_pin_bank_t *const b = &p->bank[i];
        char pins[17];

        if (b->shown == 0u || size - at < EMU_PINS_LINE) {
            continue;
        }
        for (unsigned k = 0u; k < 16u; k++) {
            pins[k] = show(b, 15u - k);
        }
        pins[16] = '\0';
        at += (size_t)snprintf(buf + at, size - at, "%.8s %s %lu\n", b->name,
                               pins, (unsigned long)b->changes);
    }
    return at;
}
