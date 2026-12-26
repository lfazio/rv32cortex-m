/* SPDX-License-Identifier: Apache-2.0 */
/*
 * amiga_denise.c - the Amiga's picture, from the Amiga Hardware Reference
 * Manual (chapters 3, 4 and 7, appendices A and C) and, for Lisa, from
 * Commodore's specification of the chip.
 *
 * A line is made in two steps. What is loaded into a shift register is put
 * down at once where it will be seen: the planes' bits in `dots`, a byte a
 * pixel, the sprites' in `over`. The colours are made of them later, up to
 * the pixel at which a register that says how is written, and at the line's
 * end. So a colour, a priority or a window changes where it is changed, and
 * a word that is being shifted out goes on as it was loaded.
 *
 * Where a word is seen comes from the numbers that go together in the
 * manual: a data fetch from slot 38h, whose last word, plane 1's, comes in
 * slot 3Fh, and a display window from 81h. The counter of pixels is at 2h+2
 * at the end of slot h, a load waits for its low bits to be the scroll's, and
 * what is loaded is seen one pixel later. A sprite at 80h is at that same
 * place (the manual's examples add 128 to a position in the window, which
 * begins at 129).
 *
 * Not in the manual, but in how the machine is known to behave: a line has no
 * sprites until BPL1DAT is written in it.
 */
#include "amiga_denise.h"

#include <stddef.h>
#include <string.h>

/* BPLCON0 */
#define HIRES 0x8000u
#define HAM 0x0800u
#define DUAL 0x0400u
#define SHRES 0x0040u
#define PLANES8 0x0010u
#define ECSENA 0x0001u
/* BPLCON2 */
#define KILLEHB 0x0200u
#define RDRAM 0x0100u
#define PF2PRI 0x0040u
/* BPLCON3 */
#define LOCT 0x0200u
#define BRDRBLNK 0x0020u
#define BRDSPRT 0x0002u

#define ODD 0x55u /* planes 1, 3, 5, 7 */
#define EVEN 0xAAu

/* The first pixel, of high resolution, that a write in a slot changes. */
static uint32_t pixel_of(uint32_t slot)
{
    return 4u * slot + 6u;
}

static uint32_t planes_of(const amiga_denise_t *d)
{
    const uint32_t n = (uint32_t)d->con[0] >> 12 & 7u;

    if (d->chips == AMIGA_AGA) {
        return ((d->con[0] & PLANES8) != 0u) ? 8u : n;
    }
    return (n == 7u) ? 4u : n; /* the manual has 0 to 6 */
}

static bool superhires(const amiga_denise_t *d)
{
    return d->chips != AMIGA_OCS && (d->con[0] & SHRES) != 0u;
}

/* The bits of BPLCON3 that only count once BPLCON0 says so. */
static bool border(const amiga_denise_t *d, uint32_t bit)
{
    return d->chips != AMIGA_OCS && (d->con[0] & ECSENA) != 0u &&
           (d->con[3] & bit) != 0u;
}

/* ------------------------------------------------------------------ */
/* Colours                                                             */
/* ------------------------------------------------------------------ */

static uint32_t of_12(uint32_t v)
{
    return ((v >> 8 & 15u) << 16 | (v >> 4 & 15u) << 8 | (v & 15u)) * 17u;
}

static void colour(amiga_denise_t *d, uint32_t n, uint16_t v)
{
    if (d->chips == AMIGA_AGA) {
        if ((d->con[2] & RDRAM) != 0u) {
            return;
        }
        n += (uint32_t)(d->con[3] >> 13) << 5;
        if ((d->con[3] & LOCT) != 0u) {
            d->rgb[n] = (d->rgb[n] & 0xF0F0F0u) | (of_12(v) & 0x0F0F0Fu);
        } else {
            d->rgb[n] = of_12(v);
            d->colour[n] = v;
        }
    } else {
        d->colour[n] = v & 0x0FFFu;
        d->rgb[n] = of_12(v);
    }
    if (n < 32u) {
        d->rgb[256u + n] = d->rgb[n] >> 1 & 0x7F7F7Fu;
        if (d->chips != AMIGA_AGA) {
            /* four bits a gun, and so their half */
            d->rgb[256u + n] = of_12((uint32_t)v >> 1 & 0x777u);
        }
    }
}

/* One playfield's number, of its three or four planes. */
static uint32_t gather(uint32_t v)
{
    return (v & 1u) | (v >> 1 & 2u) | (v >> 2 & 4u) | (v >> 3 & 8u);
}

/* What the planes say, to a colour's place. */
static void remap(amiga_denise_t *d)
{
    const bool aga = d->chips == AMIGA_AGA;
    const bool dual = (d->con[0] & DUAL) != 0u;
    const bool half = planes_of(d) == 6u && (d->con[0] & (HAM | DUAL)) == 0u &&
                      !(d->chips != AMIGA_OCS && (d->con[2] & KILLEHB) != 0u);
    const uint32_t mask = aga ? (uint32_t)d->con[4] >> 8 : 0u;
    const uint32_t bits = ((uint32_t)d->clxcon >> 6 & 63u) |
                          (aga ? ((uint32_t)d->clxcon2 >> 6 & 3u) << 6 : 0u);
    const uint32_t want =
        ((uint32_t)d->clxcon & 63u) | (aga ? ((uint32_t)d->clxcon2 & 3u) << 6 : 0u);
    uint32_t offset = 8u;

    if (aga) {
        const uint32_t of = (uint32_t)d->con[3] >> 10 & 7u;

        offset = (of == 0u) ? 0u : 1u << of;
    }
    for (uint32_t v = 0u; v < 256u; v++) {
        uint32_t n = v;

        d->front[v] = (v != 0u) ? 2u : 0u;
        if (dual) {
            const uint32_t one = gather(v & ODD);
            const uint32_t two = gather((v & EVEN) >> 1);
            const bool second =
                two != 0u && (one == 0u || (d->con[2] & PF2PRI) != 0u);

            d->front[v] = second ? 2u : (one != 0u) ? 1u : 0u;
            n = second ? two + offset : one;
        } else if (half && (v & 32u) != 0u) {
            n = 256u + (v & 31u);
        }
        d->entry[v] = (uint16_t)((n < 256u) ? n ^ mask : n);
        d->meets[v] = (uint8_t)((((v ^ want) & bits & ODD) == 0u ? 1u : 0u) |
                                (((v ^ want) & bits & EVEN) == 0u ? 2u : 0u));
    }
    d->stale = false;
}

/* Hold and modify: two bits say what becomes of the last colour, and the
 * others are it. With eight planes they are the lowest two. */
static uint32_t modify(amiga_denise_t *d, uint32_t v)
{
    const bool eight = planes_of(d) == 8u;
    const uint32_t what = eight ? v & 3u : v >> 4 & 3u;
    const uint32_t gun = eight ? v & 0xFCu : (v & 15u) * 17u;
    const uint32_t kept = eight ? 3u : 0u;

    switch (what) {
    case 0u:
        d->held = d->rgb[d->entry[eight ? v >> 2 : v & 15u]];
        break;
    case 1u: /* blue */
        d->held = (d->held & (0xFFFF00u | kept)) | gun;
        break;
    case 2u: /* red */
        d->held = (d->held & (0x00FFFFu | kept << 16)) | gun << 16;
        break;
    default:
        d->held = (d->held & (0xFF00FFu | kept << 8)) | gun << 8;
        break;
    }
    return d->held;
}

/* The ECS's superhires: a register has the colours of two pixels, two bits a
 * gun each, the first's on the left. */
static uint32_t pair_of(const amiga_denise_t *d, uint32_t first, uint32_t second,
                        uint32_t base)
{
    const uint32_t v = d->colour[base + ((second & 3u) | (first & 3u) << 2)];
    const uint32_t one = v >> 2 & 0x333u;
    const uint32_t two = v & 0x333u;

    /* 3 being FFh, their mean: 42.5 times the sum */
    return ((one & 3u) + (two & 3u)) * 85u / 2u |
           (((one >> 4 & 3u) + (two >> 4 & 3u)) * 85u / 2u) << 8 |
           (((one >> 8) + (two >> 8)) * 85u / 2u) << 16;
}

static uint32_t mean(uint32_t a, uint32_t b)
{
    return (a & b) + (((a ^ b) & 0xFEFEFEu) >> 1);
}

static void up_to(amiga_denise_t *d, uint32_t to);

/* ------------------------------------------------------------------ */
/* What is loaded                                                      */
/* ------------------------------------------------------------------ */

/* 16, 32 or 64 pixels are fetched at once. */
static uint32_t width_of(const amiga_denise_t *d, uint32_t field)
{
    static const uint8_t k_width[4] = {16u, 32u, 32u, 64u};

    return (d->chips == AMIGA_AGA) ? k_width[d->fmode >> field & 3u] : 16u;
}

/* The shift registers of the odd or the even planes. */
static void lay(amiga_denise_t *d, uint32_t x, uint32_t which, uint32_t width)
{
    const uint32_t planes = planes_of(d);
    const uint64_t keep = ((which == 0u) ? EVEN : ODD) * 0x0101010101010101u;
    const bool twice = (d->con[0] & HIRES) == 0u && !superhires(d);

    for (uint32_t i = 0u; i < width; i += 8u) {
        uint64_t v = 0u;
        uint64_t old;

        for (uint32_t p = which; p < planes; p += 2u) {
            v |= d->spread[d->plane[p] >> (56u - i) & 0xFFu] << p;
        }
        if (superhires(d)) {
            uint8_t dot[8];

            memcpy(dot, &v, 8u);
            for (uint32_t k = 0u; k < 4u; k++) {
                uint8_t *const one = &d->dots[x + i / 2u + k];
                uint8_t *const two = &d->dots2[x + i / 2u + k];

                *one = (uint8_t)((*one & keep) | dot[2u * k]);
                *two = (uint8_t)((*two & keep) | dot[2u * k + 1u]);
            }
        } else if (twice) {
            uint8_t dot[8];

            memcpy(dot, &v, 8u);
            for (uint32_t k = 0u; k < 16u; k++) {
                uint8_t *const p = &d->dots[x + 2u * i + k];

                *p = (uint8_t)((*p & keep) | dot[k / 2u]);
            }
        } else {
            memcpy(&old, &d->dots[x + i], 8u);
            v |= old & keep;
            memcpy(&d->dots[x + i], &v, 8u);
        }
    }
}

/* BPL1DAT: all planes are loaded, each kind when its scroll says. */
static void load(amiga_denise_t *d, uint32_t slot)
{
    const uint32_t width = width_of(d, 0u);
    const uint32_t scroll = d->con[1];
    const uint32_t from = 2u * slot + 2u;
    /* a word's pixels, of low resolution */
    const uint32_t turn = superhires(d)                  ? width / 4u
                          : (d->con[0] & HIRES) != 0u ? width / 2u
                                                      : width;

    if (!d->begun) {
        up_to(d, pixel_of(slot)); /* which has none of its sprites */
        d->begun = true;
    }
    for (uint32_t which = 0u; which < 2u; which++) {
        uint32_t by = scroll >> (4u * which) & 15u;
        uint32_t half = 0u;

        if (d->chips == AMIGA_AGA) {
            const uint32_t more = scroll >> (8u + 4u * which) & 15u;

            by |= (more >> 2) << 4;
            half = more >> 1 & 1u;
        }
        by = (by - from) & (turn - 1u);
        lay(d, 2u * (from + by) + 2u + half, which, width);
    }
}

/* ------------------------------------------------------------------ */
/* Sprites                                                             */
/* ------------------------------------------------------------------ */

/* Where it begins, in pixels of high resolution. */
static uint32_t sprite_at(const amiga_denise_t *d, const amiga_sprite_t *s)
{
    uint32_t x = 2u * ((s->pos & 0xFFu) << 1 | (s->ctl & 1u)) + 2u;

    if (d->chips == AMIGA_AGA || (d->chips == AMIGA_ECS && superhires(d))) {
        x += s->ctl >> 4 & 1u;
    }
    return x;
}

static void show_sprite(amiga_denise_t *d, uint32_t n, uint32_t x)
{
    const amiga_sprite_t *const s = &d->sprite[n];
    const uint32_t width = width_of(d, 2u);
    const uint16_t keep = (uint16_t)~(3u << (2u * n));
    const uint32_t say = (d->chips == AMIGA_AGA) ? d->con[3] >> 6 & 3u : 0u;
    /* a sprite's pixels to one of ours, as a shift: 2 for 1, 1, 1 for 2 */
    const uint32_t size = (say != 0u) ? say - 1u : superhires(d) ? 1u : 0u;
    const uint32_t end = x + (2u * width >> size);

    /* of the smallest, one of two is lost: 70 ns is what a line is kept in */
    for (uint32_t i = 0u; x + i < end; i++) {
        const uint32_t bit = 63u - (i << size) / 2u;
        const uint32_t v =
            (uint32_t)(s->data[0] >> bit & 1u) | (uint32_t)(s->data[1] >> bit & 1u) << 1;

        d->over[x + i] = (uint16_t)((d->over[x + i] & keep) | v << (2u * n));
    }
    d->sprites_end = (end > d->sprites_end) ? end : d->sprites_end;
}

static void begin_sprites(amiga_denise_t *d, uint32_t from, uint32_t to)
{
    for (uint32_t n = 0u; n < AMIGA_SPRITES; n++) {
        if (d->sprite[n].armed) {
            const uint32_t x = sprite_at(d, &d->sprite[n]);

            if (x >= from && x < to) {
                show_sprite(d, n, x);
            }
        }
    }
}

/* CLXDAT, of a pixel with sprites: which pairs are there. */
static void collide(amiga_denise_t *d, uint32_t over, uint32_t meets)
{
    /* bits 9 to 14: the pairs of pairs */
    static const uint8_t k_pairs[6] = {0x3u, 0x5u, 0x9u, 0x6u, 0xAu, 0xCu};
    uint32_t groups = 0u;

    for (uint32_t g = 0u; g < 4u; g++) {
        const uint32_t both = over >> (4u * g) & 15u;

        if ((both & 3u) != 0u ||
            ((both & 12u) != 0u && (d->clxcon >> (12u + g) & 1u) != 0u)) {
            groups |= 1u << g;
        }
    }
    if ((meets & 1u) != 0u) {
        d->clxdat |= (uint16_t)(groups << 1);
    }
    if ((meets & 2u) != 0u) {
        d->clxdat |= (uint16_t)(groups << 5);
    }
    for (uint32_t i = 0u; i < 6u; i++) {
        if ((groups & k_pairs[i]) == k_pairs[i]) {
            d->clxdat |= (uint16_t)(1u << (9u + i));
        }
    }
}

/* The colour of the sprite seen, or none: the lowest one that has a pixel
 * there is before the others, and only it is held against the playfield. */
static bool sprite_seen(const amiga_denise_t *d, uint32_t over, uint32_t front,
                        uint32_t *n)
{
    const uint32_t behind =
        (front == 1u) ? d->con[2] & 7u : (uint32_t)d->con[2] >> 3 & 7u;
    uint32_t even = 1u; /* the four high bits of a colour's number */
    uint32_t odd = 1u;

    if (d->chips == AMIGA_AGA) {
        even = (uint32_t)d->con[4] >> 4 & 15u;
        odd = (uint32_t)d->con[4] & 15u;
    }
    for (uint32_t g = 0u; g < 4u; g++) {
        const uint32_t both = over >> (4u * g) & 15u;

        if (both == 0u) {
            continue;
        }
        if (front != 0u && behind <= g) {
            return false;
        }
        if ((d->sprite[2u * g + 1u].ctl & 0x80u) != 0u) {
            *n = odd << 4 | both; /* attached */
        } else if ((both & 3u) != 0u) {
            *n = even << 4 | g << 2 | (both & 3u);
        } else {
            *n = odd << 4 | g << 2 | both >> 2;
        }
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* The pixels                                                          */
/* ------------------------------------------------------------------ */

/* Outside the window. */
static void outside(amiga_denise_t *d, uint32_t from, uint32_t to)
{
    const uint32_t v = border(d, BRDRBLNK) ? 0u : d->rgb[0];
    const bool sprites = d->chips == AMIGA_AGA && border(d, BRDSPRT);

    for (uint32_t x = from; x < to; x++) {
        uint32_t n;

        d->out[x] = (sprites && d->over[x] != 0u && sprite_seen(d, d->over[x], 0u, &n))
                        ? d->rgb[n]
                        : v;
    }
    d->held = d->rgb[0];
}

/* One pixel of the planes, and what is over it. */
static uint32_t pixel(amiga_denise_t *d, uint32_t v, uint32_t over)
{
    const uint32_t c =
        ((d->con[0] & HAM) != 0u) ? modify(d, v) : d->rgb[d->entry[v]];
    uint32_t n;

    if (d->meets[v] == 3u) {
        d->clxdat |= 1u;
    }
    if (over != 0u) {
        collide(d, over, d->meets[v]);
        if (sprite_seen(d, over, d->front[v], &n)) {
            return d->rgb[n]; /* what is behind it is held all the same */
        }
    }
    return c;
}

/* The ECS's superhires: two in one register, and a sprite's there too. */
static uint32_t two_pixels(amiga_denise_t *d, uint32_t x, uint32_t over)
{
    const uint32_t v = d->dots[x];
    const uint32_t two = d->dots2[x];
    uint32_t n;

    (void)pixel(d, v, over);
    (void)pixel(d, two, over);
    if (over != 0u && sprite_seen(d, over, d->front[v | two], &n)) {
        return pair_of(d, n, n, 16u);
    }
    return pair_of(d, v, two, 0u);
}

static void inside(amiga_denise_t *d, uint32_t from, uint32_t to)
{
    /* nothing but a table to look in */
    const bool simple = (d->con[0] & HAM) == 0u && !superhires(d) &&
                        (from >= d->sprites_end || !d->begun);

    for (uint32_t x = from; x < to; x++) {
        const uint32_t over = d->begun ? d->over[x] : 0u;
        const uint32_t v = d->dots[x];

        if (simple) {
            d->out[x] = d->rgb[d->entry[v]];
            if (d->meets[v] == 3u) {
                d->clxdat |= 1u;
            }
        } else if (!superhires(d)) {
            d->out[x] = pixel(d, v, over);
        } else if (d->chips == AMIGA_ECS) {
            d->out[x] = two_pixels(d, x, over);
        } else {
            const uint32_t first = pixel(d, v, over);

            d->out[x] = mean(first, pixel(d, d->dots2[x], over));
        }
    }
}

/* The window's two ends, in pixels of high resolution. */
static void window(const amiga_denise_t *d, uint32_t *first, uint32_t *last)
{
    uint32_t a = 2u * (d->strt & 0xFFu);
    uint32_t b = 2u * ((d->stop & 0xFFu) | 0x100u);

    if (d->high_counts) {
        a |= (uint32_t)(d->high >> 5 & 1u) << 9;
        b = 2u * (d->stop & 0xFFu) | (uint32_t)(d->high >> 13 & 1u) << 9;
        if (d->chips == AMIGA_AGA) {
            a |= d->high >> 4 & 1u;
            b |= d->high >> 12 & 1u;
        }
    }
    *first = a;
    *last = b;
}

/* Everything before `to`, with the registers as they are. */
static void up_to(amiga_denise_t *d, uint32_t to)
{
    uint32_t first;
    uint32_t last;

    if (to > AMIGA_LINE_PX) {
        to = AMIGA_LINE_PX;
    }
    if (to <= d->x) {
        return;
    }
    if (d->stale) {
        remap(d);
    }
    begin_sprites(d, d->x, to);
    window(d, &first, &last);
    while (d->x < to) {
        uint32_t end = to;

        /* the last wins where they are the same */
        if (d->x == first) {
            d->open = true;
        }
        if (d->x == last) {
            d->open = false;
        }
        if (first > d->x && first < end) {
            end = first;
        }
        if (last > d->x && last < end) {
            end = last;
        }
        if (d->open) {
            inside(d, d->x, end);
        } else {
            outside(d, d->x, end);
        }
        d->x = end;
    }
}

/* ------------------------------------------------------------------ */
/* What is written                                                     */
/* ------------------------------------------------------------------ */

void amiga_denise_plane(amiga_denise_t *d, uint32_t slot, uint32_t plane, uint64_t v)
{
    d->plane[plane & 7u] = v;
    if (plane == 0u) {
        load(d, slot);
    }
}

void amiga_denise_sprite(amiga_denise_t *d, uint32_t slot, uint32_t n, uint32_t which,
                         uint64_t v)
{
    amiga_sprite_t *const s = &d->sprite[n & 7u];

    up_to(d, pixel_of(slot));
    switch (which) {
    case 0u:
        s->pos = (uint16_t)(v >> 48);
        break;
    case 1u:
        s->ctl = (uint16_t)(v >> 48);
        s->armed = false;
        break;
    case 2u:
        s->data[0] = v;
        s->armed = true;
        break;
    default:
        s->data[1] = v;
        break;
    }
}

void amiga_denise_write(amiga_denise_t *d, uint32_t slot, uint32_t reg, uint16_t v)
{
    if (reg >= 0x110u && reg < 0x120u) {
        amiga_denise_plane(d, slot, (reg - 0x110u) / 2u, (uint64_t)v << 48);
        return;
    }
    if (reg >= 0x140u && reg < 0x180u) {
        amiga_denise_sprite(d, slot, (reg - 0x140u) / 8u, (reg & 7u) / 2u,
                            (uint64_t)v << 48);
        return;
    }
    up_to(d, pixel_of(slot));
    if (reg >= 0x180u && reg < 0x1C0u) {
        colour(d, (reg - 0x180u) / 2u, v);
        return;
    }
    switch (reg) {
    case 0x08Eu:
        d->strt = v;
        d->high_counts = false;
        return;
    case 0x090u:
        d->stop = v;
        d->high_counts = false;
        return;
    case 0x098u:
        d->clxcon = v;
        d->clxcon2 = 0u;
        break;
    case 0x100u:
    case 0x102u:
    case 0x104u:
        d->con[(reg - 0x100u) / 2u] = v;
        break;
    case 0x106u:
        if (d->chips != AMIGA_OCS) {
            d->con[3] = v;
        }
        break;
    case 0x10Cu:
        if (d->chips == AMIGA_AGA) {
            d->con[4] = v;
        }
        break;
    case 0x10Eu:
        if (d->chips == AMIGA_AGA) {
            d->clxcon2 = v;
        }
        break;
    case 0x1E4u:
        if (d->chips != AMIGA_OCS) {
            d->high = v;
            d->high_counts = true;
        }
        return;
    case 0x1FCu:
        if (d->chips == AMIGA_AGA) {
            d->fmode = v;
        }
        return;
    default:
        return;
    }
    d->stale = true;
}

bool amiga_denise_read(amiga_denise_t *d, uint32_t slot, uint32_t reg, uint16_t *v)
{
    if (reg == 0x00Eu) {
        up_to(d, pixel_of(slot));
        *v = d->clxdat | 0x8000u;
        d->clxdat = 0u;
        return true;
    }
    if (reg == 0x07Cu && d->chips != AMIGA_OCS) {
        *v = (d->chips == AMIGA_AGA) ? 0x00F8u : 0x00FCu;
        return true;
    }
    if (reg >= 0x180u && reg < 0x1C0u && d->chips == AMIGA_AGA &&
        (d->con[2] & RDRAM) != 0u) {
        const uint32_t n = (reg - 0x180u) / 2u + ((uint32_t)(d->con[3] >> 13) << 5);
        const uint32_t c =
            ((d->con[3] & LOCT) != 0u) ? d->rgb[n] : d->rgb[n] >> 4;

        *v = (uint16_t)((c >> 8 & 0xF00u) | (c >> 4 & 0xF0u) | (c & 15u));
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Lines                                                               */
/* ------------------------------------------------------------------ */

void amiga_denise_line(amiga_denise_t *d)
{
    up_to(d, AMIGA_LINE_PX);
}

void amiga_denise_next(amiga_denise_t *d)
{
    d->x = 0u;
    d->held = d->rgb[0];
    if (d->begun) {
        memset(d->dots, 0, sizeof(d->dots));
        memset(d->dots2, 0, sizeof(d->dots2));
    }
    d->begun = false;
    if (d->sprites_end != 0u) {
        memset(d->over, 0, sizeof(d->over));
        d->sprites_end = 0u;
    }
}

void amiga_denise_reset(amiga_denise_t *d)
{
    memset(d->con, 0, sizeof(d->con));
    d->con[3] = 0x0C00u;
    d->con[4] = 0x0011u;
    d->clxcon = d->clxcon2 = d->clxdat = 0u;
    d->fmode = 0u;
    d->strt = d->stop = d->high = 0u;
    d->high_counts = false;
    memset(d->plane, 0, sizeof(d->plane));
    memset(d->sprite, 0, sizeof(d->sprite));
    d->stale = true;
    d->open = false;
    d->begun = true; /* so that the next line is clear */
    d->sprites_end = 1u;
    amiga_denise_next(d);
}

void amiga_denise_init(amiga_denise_t *d, amiga_chips_t chips)
{
    memset(d, 0, sizeof(*d));
    d->chips = chips;
    for (uint32_t v = 0u; v < 256u; v++) {
        uint8_t dot[8];

        for (uint32_t i = 0u; i < 8u; i++) {
            dot[i] = (uint8_t)(v >> (7u - i) & 1u);
        }
        memcpy(&d->spread[v], dot, 8u);
    }
    amiga_denise_reset(d);
}
