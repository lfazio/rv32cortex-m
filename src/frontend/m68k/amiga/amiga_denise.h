/* SPDX-License-Identifier: Apache-2.0 */
/*
 * amiga_denise.h - the Amiga's picture: Denise, the ECS's Denise and Lisa.
 * What is fetched for a line goes in, with the clock at which it came, and
 * the line comes out.
 *
 * Time is Agnus's: the bus slot of a line in which a register is written, 0
 * to 226 or 227, each being two pixels of low resolution.
 */
#ifndef AMIGA_DENISE_H
#define AMIGA_DENISE_H

#include <stdbool.h>
#include <stdint.h>

/* Pixels of high resolution, four a slot, that are kept of a line. What is
 * past its 227 slots is the beginning of the next, where the beam still is on
 * the right of the picture. */
#define AMIGA_LINE_PX 944u
/* A word can begin that late and be that long: 64 pixels of 2. */
#define AMIGA_LINE_MORE 384u
#define AMIGA_SPRITES 8u
#define AMIGA_PLANES 8u

typedef enum { AMIGA_OCS, AMIGA_ECS, AMIGA_AGA } amiga_chips_t;

typedef struct {
    bool armed;
    uint16_t pos;
    uint16_t ctl;
    uint64_t data[2]; /* A and B, the first pixel in bit 63 */
} amiga_sprite_t;

typedef struct {
    amiga_chips_t chips;

    /* registers */
    uint16_t con[5]; /* BPLCON0 to 4 */
    uint16_t clxcon;
    uint16_t clxcon2;
    uint16_t clxdat;
    uint16_t fmode;
    uint16_t strt;
    uint16_t stop;
    uint16_t high;      /* DIWHIGH */
    bool high_counts;   /* it was written after the other two */
    uint16_t colour[256]; /* as written, the high halves */
    uint32_t rgb[256 + 32]; /* and as seen; the last 32 are the first, halved */
    uint64_t plane[AMIGA_PLANES];
    amiga_sprite_t sprite[AMIGA_SPRITES];

    /* made of them */
    bool stale;          /* they are not */
    uint16_t entry[256]; /* of rgb, by what the planes say */
    uint8_t front[256];  /* the playfield seen: 0 for none, 1, 2 */
    uint8_t meets[256];  /* bit 0: the odd planes match for a collision; 1: the even */

    /* the line */
    uint32_t x;    /* what is before it is done */
    bool open;     /* the display window */
    bool begun;    /* BPL1DAT has been written in it */
    uint32_t held; /* the last colour, for hold and modify */
    uint32_t sprites_end; /* no sprite is from here on */
    uint8_t dots[AMIGA_LINE_PX + AMIGA_LINE_MORE];
    uint8_t dots2[AMIGA_LINE_PX + AMIGA_LINE_MORE]; /* superhires' odd ones */
    uint16_t over[AMIGA_LINE_PX + AMIGA_LINE_MORE]; /* the sprites: 2 bits each */
    uint32_t out[AMIGA_LINE_PX];                    /* 0x00RRGGBB */

    uint64_t spread[256]; /* a byte's bits, each a byte, the first first */
} amiga_denise_t;

void amiga_denise_init(amiga_denise_t *d, amiga_chips_t chips);
void amiga_denise_reset(amiga_denise_t *d);

/* Its registers, by their offset from DFF000, 0E..1FC. */
void amiga_denise_write(amiga_denise_t *d, uint32_t slot, uint32_t reg, uint16_t v);
/* DENISEID, CLXDAT, and on an AGA machine the colours. False if it has not
 * that one to read. */
bool amiga_denise_read(amiga_denise_t *d, uint32_t slot, uint32_t reg, uint16_t *v);

/* What DMA fetched, up to 64 bits of it, the first in bit 63. */
void amiga_denise_plane(amiga_denise_t *d, uint32_t slot, uint32_t plane, uint64_t v);
void amiga_denise_sprite(amiga_denise_t *d, uint32_t slot, uint32_t n, uint32_t which,
                         uint64_t v);

/* The line is over: `out` is all of it, until the next call of anything. */
void amiga_denise_line(amiga_denise_t *d);
void amiga_denise_next(amiga_denise_t *d);

#endif /* AMIGA_DENISE_H */
