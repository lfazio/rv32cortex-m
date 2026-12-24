/* SPDX-License-Identifier: Apache-2.0 */
/*
 * st_pads.c - the two controller ports an STE has on its side, which the
 * processor reads itself: the keyboard's has no part in them.
 *
 * From Atari's "STE Developer Information Addendum" for the lines, and the
 * Atari Compendium for the pad. A port is two old joysticks' worth of
 * lines: four directions each, which are outputs too if they are written,
 * and a fire button each. A pad uses one joystick's directions to choose a
 * row of its keys, low, and answers on the other's, low where one is held:
 *
 *            FF9202:8  :9     :10    :11    FF9200:1  :0
 *   bit 0    up        down   left   right  A         pause
 *   bit 1    *         7      4      1      B
 *   bit 2    0         8      5      2      C
 *   bit 3    #         9      6      3      option
 *
 * One pad can be plugged in, in the first port; its keypad has no keys
 * here. Atari has the lines driven until they are read; here they are until
 * they are written again, so a program that reads both registers after one
 * write finds the row it chose in either order.
 */

#include "st.h"

#define FIRE 0x10u /* beside the four lines of `held` */
#define PAUSE 0x20u

void st_pads_reset(st_t *s)
{
    s->pads.driven = 0xFFu;
}

/* What the rows that are chosen have held. */
static uint32_t chosen(const st_pads_t *p)
{
    uint32_t v = 0u;

    for (uint32_t row = 0u; row < 4u; row++) {
        v |= ((p->driven >> row & 1u) == 0u) ? p->held[row] : 0u;
    }
    return v;
}

bool st_pads_read(st_t *s, uint32_t reg, uint32_t size, uint32_t *out)
{
    const uint32_t held = chosen(&s->pads);
    uint32_t v;

    if (!s->ste || reg >= 0x24u) {
        return false;
    }
    if (reg < 2u) {
        /* The high byte is a Mega STE's switches, which TOS reads. */
        v = 0xFFFFu & ~(((held & FIRE) != 0u ? 2u : 0u) |
                        ((held & PAUSE) != 0u ? 1u : 0u));
    } else if (reg < 4u) {
        v = (0xFF00u & ~((held & 15u) << 8)) | s->pads.driven;
    } else if (reg < 0x10u) {
        v = 0xFFFFu;
    } else {
        v = 0u; /* no paddles, no light pen */
    }
    *out = (size == 2u) ? v : ((reg & 1u) == 0u) ? v >> 8 : v & 0xFFu;
    return true;
}

bool st_pads_write(st_t *s, uint32_t reg, uint32_t size, uint32_t v)
{
    if (!s->ste || reg >= 0x24u) {
        return false;
    }
    if (reg == 3u || (reg == 2u && size == 2u)) {
        s->pads.driven = (uint8_t)v;
    }
    return true;
}

/* A gamepad's cross and buttons, or the arrows, right Control and right
 * Alt, are the pad's, if there is one. */
bool st_pads_key(st_t *s, uint32_t ev, bool down)
{
    static const struct {
        uint16_t pad;
        uint8_t key;
        uint8_t row;
        uint8_t bit;
    } k[] = {{0x220u, 103u, 0u, 1u},  {0x221u, 108u, 0u, 2u},
             {0x222u, 105u, 0u, 4u},  {0x223u, 106u, 0u, 8u},
             {0x130u, 97u, 0u, FIRE}, {0x131u, 100u, 1u, FIRE},
             {0x134u, 0u, 2u, FIRE},  {0x13Bu, 0u, 3u, FIRE},
             {0x13Au, 0u, 0u, PAUSE}};

    if (!s->pads.plugged) {
        return false;
    }
    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        if (ev == k[i].pad || (ev == k[i].key && ev != 0u)) {
            uint8_t *const held = &s->pads.held[k[i].row];

            *held = (uint8_t)(down ? *held | k[i].bit : *held & ~k[i].bit);
            return true;
        }
    }
    return false;
}
