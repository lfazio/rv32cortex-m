/* SPDX-License-Identifier: Apache-2.0 */
/*
 * amiga_blit.h - the blitter: a part of Agnus that asks the rest of it for
 * nothing but the chip memory and a slot of the bus at a time.
 */
#ifndef AMIGA_BLIT_H
#define AMIGA_BLIT_H

#include <stdbool.h>
#include <stdint.h>

enum { AMIGA_BLIT_A = 0, AMIGA_BLIT_B, AMIGA_BLIT_C, AMIGA_BLIT_D, AMIGA_BLIT_CHANNELS };

typedef struct {
    /* --- the machine's --- */
    uint8_t *chip;
    uint32_t mask; /* of an address in it: its size, less two */
    void (*writes)(void *ctx, uint32_t addr); /* a word, before it does; or NULL */
    void *ctx;

    /* --- registers --- */
    uint16_t con0;
    uint16_t con1;
    uint16_t first; /* BLTAFWM */
    uint16_t last;  /* BLTALWM */
    uint32_t ptr[AMIGA_BLIT_CHANNELS];
    uint16_t mod[AMIGA_BLIT_CHANNELS];
    uint16_t dat[3];

    /* --- what it is doing --- */
    bool busy;
    bool zero;
    uint8_t step; /* in the slots of a word */
    uint8_t wait; /* slots before it begins */
    uint16_t held;
    bool out;      /* that is a word of D, in the pipe */
    bool out_ends; /* a row's last */
    uint16_t a_old;
    uint16_t b_old;
    uint16_t b_now; /* B as it goes in: shifted when it was loaded */
    uint32_t width; /* words of a row */
    uint32_t x;     /* and those left */
    uint32_t y;     /* rows left, this one too; a line's dots */
    bool carry;     /* the fill's */
    /* a line's */
    uint8_t bit;     /* where the dot is in its word, from the left */
    uint8_t texture; /* the bit of B that is next */
    bool sign;
    bool dotted; /* it has its dot in this row of the picture */
    uint64_t words; /* moved, for the report */
} amiga_blit_t;

void amiga_blit_reset(amiga_blit_t *b);

/* A write of BLTBDAT, which is shifted as it comes in. */
void amiga_blit_b(amiga_blit_t *b, uint16_t v);
/* And of BLTSIZE: so many words by so many rows. */
void amiga_blit_start(amiga_blit_t *b, uint32_t width, uint32_t height);

/*
 * A slot of the bus that nobody before it wants, while it is busy. True if it
 * used it; false if it had something to do inside, and the processor may have
 * the slot. The one after which it is no longer busy is the last.
 */
bool amiga_blit_slot(amiga_blit_t *b);

#endif /* AMIGA_BLIT_H */
