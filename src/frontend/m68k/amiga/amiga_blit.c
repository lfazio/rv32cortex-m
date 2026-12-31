/* SPDX-License-Identifier: Apache-2.0 */
/*
 * amiga_blit.c - the blitter: up to three rectangles of words in, any of the
 * 256 functions of three bits, and one rectangle out; or a line.
 *
 * From the Amiga Hardware Reference Manual, chapter 6 and appendix A. What it
 * does in each slot of the bus is its table 6-2, "Typical Blitter Cycle
 * Sequence", for the sixteen sets of channels. The table is of a blit that
 * does not fill, and says nothing of one that does: here the two take as long.
 *
 * A result is written a word late, after the next word's sources were read,
 * which a program may count on: an image can be moved up to a word to the
 * right over itself, and up.
 */
#include "amiga_blit.h"

#include <stddef.h>
#include <string.h>

#define CON0_ASH 12u
#define CON1_BSH 12u
#define CON1_LINE 0x0001u
/* a rectangle's */
#define CON1_DESC 0x0002u
#define CON1_FCI 0x0004u
#define CON1_IFE 0x0008u
#define CON1_EFE 0x0010u
#define CON1_DOFF 0x0080u
/* a line's */
#define CON1_SING 0x0002u
#define CON1_AUL 0x0004u
#define CON1_SUL 0x0008u
#define CON1_SUD 0x0010u
#define CON1_SIGN 0x0040u

#define NOTHING 4u /* a slot of its own that it leaves to others */

/* Table 6-2: what a word does with its slots, by the four USE bits. D is the
 * word before's. */
static const struct {
    uint8_t slots;
    uint8_t what[4];
    uint8_t tail; /* slots after the last word, D's the last of them */
} k_plan[16] = {
    /* 0 */ {2u, {NOTHING, NOTHING}, 0u},
    /* D */ {2u, {AMIGA_BLIT_D, NOTHING}, 0u}, /* its own: there is no source */
    /* C */ {2u, {AMIGA_BLIT_C, NOTHING}, 0u},
    /* CD */ {3u, {AMIGA_BLIT_C, AMIGA_BLIT_D, NOTHING}, 1u},
    /* B */ {3u, {AMIGA_BLIT_B, NOTHING, NOTHING}, 0u},
    /* BD */ {3u, {AMIGA_BLIT_B, AMIGA_BLIT_D, NOTHING}, 1u},
    /* BC */ {3u, {AMIGA_BLIT_B, AMIGA_BLIT_C, NOTHING}, 0u},
    /* BCD */ {4u, {AMIGA_BLIT_B, AMIGA_BLIT_C, AMIGA_BLIT_D, NOTHING}, 1u},
    /* A */ {2u, {AMIGA_BLIT_A, NOTHING}, 0u},
    /* AD */ {2u, {AMIGA_BLIT_A, AMIGA_BLIT_D}, 2u},
    /* AC */ {2u, {AMIGA_BLIT_A, AMIGA_BLIT_C}, 0u},
    /* ACD */ {3u, {AMIGA_BLIT_A, AMIGA_BLIT_C, AMIGA_BLIT_D}, 2u},
    /* AB */ {3u, {AMIGA_BLIT_A, AMIGA_BLIT_B, NOTHING}, 0u},
    /* ABD */ {3u, {AMIGA_BLIT_A, AMIGA_BLIT_B, AMIGA_BLIT_D}, 2u},
    /* ABC */ {3u, {AMIGA_BLIT_A, AMIGA_BLIT_B, AMIGA_BLIT_C}, 0u},
    /* ABCD */ {4u, {AMIGA_BLIT_A, AMIGA_BLIT_B, AMIGA_BLIT_C, AMIGA_BLIT_D}, 1u},
};

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

static uint16_t fetch(const amiga_blit_t *b, uint32_t channel)
{
    const uint8_t *const p = b->chip + (b->ptr[channel] & b->mask);

    return (uint16_t)((uint32_t)p[0] << 8 | p[1]);
}

static void put(amiga_blit_t *b, uint16_t v)
{
    const uint32_t addr = b->ptr[AMIGA_BLIT_D] & b->mask;

    if (b->writes != NULL) {
        b->writes(b->ctx, addr);
    }
    b->chip[addr] = (uint8_t)(v >> 8);
    b->chip[addr + 1u] = (uint8_t)v;
}

/* On to the next word, and at a row's end by the modulo as well. */
static void move_on(amiga_blit_t *b, uint32_t channel, bool row)
{
    uint32_t by = 2u;

    if (row) {
        by += (uint32_t)(int32_t)(int16_t)(b->mod[channel] & 0xFFFEu);
    }
    b->ptr[channel] += ((b->con1 & CON1_DESC) != 0u) ? 0u - by : by;
}

/* ------------------------------------------------------------------ */
/* What it makes of a word                                             */
/* ------------------------------------------------------------------ */

static uint16_t shifted(const amiga_blit_t *b, uint16_t old, uint16_t now, uint32_t by)
{
    if ((b->con1 & (CON1_DESC | CON1_LINE)) == CON1_DESC) {
        return (uint16_t)(((uint32_t)now << 16 | old) >> (16u - by));
    }
    return (uint16_t)(((uint32_t)old << 16 | now) >> by);
}

/* Bit n of the function is what comes of A, B and C being n's three bits. */
static uint16_t function(uint32_t lf, uint32_t a, uint32_t b, uint32_t c)
{
#define COMES_OF(n) (0u - (lf >> (n) & 1u))
    const uint32_t with_a = (b & ((c & COMES_OF(7u)) | (~c & COMES_OF(6u)))) |
                            (~b & ((c & COMES_OF(5u)) | (~c & COMES_OF(4u))));
    const uint32_t without = (b & ((c & COMES_OF(3u)) | (~c & COMES_OF(2u)))) |
                             (~b & ((c & COMES_OF(1u)) | (~c & COMES_OF(0u))));
#undef COMES_OF

    return (uint16_t)((a & with_a) | (~a & without));
}

/* From the right, each 1 is an edge: between two of them it is filled, and on
 * the second one too if it is inclusive. */
static uint16_t filled(amiga_blit_t *b, uint16_t v)
{
    uint32_t in = v;

    if ((b->con1 & (CON1_IFE | CON1_EFE)) == 0u) {
        return v;
    }
    in ^= in << 1;
    in ^= in << 2;
    in ^= in << 4;
    in ^= in << 8; /* how many edges up to here, odd or even */
    if (b->carry) {
        in = ~in;
    }
    b->carry = (in & 0x8000u) != 0u;
    return (uint16_t)(((b->con1 & CON1_IFE) != 0u) ? in | v : in);
}

void amiga_blit_b(amiga_blit_t *b, uint16_t v)
{
    b->dat[AMIGA_BLIT_B] = v;
    b->b_now = shifted(b, b->b_old, v, b->con1 >> CON1_BSH);
    b->b_old = v;
}

/* ------------------------------------------------------------------ */
/* A rectangle                                                         */
/* ------------------------------------------------------------------ */

static uint32_t channels(const amiga_blit_t *b)
{
    return b->con0 >> 8 & 15u;
}

/* The word whose sources are there goes into the pipe. */
static void make(amiga_blit_t *b)
{
    uint16_t a = b->dat[AMIGA_BLIT_A];

    if (b->x == b->width) {
        a &= b->first;
        b->carry = (b->con1 & CON1_FCI) != 0u;
    }
    if (b->x == 1u) {
        a &= b->last;
    }
    b->held = filled(
        b, function(b->con0, shifted(b, b->a_old, a, b->con0 >> CON0_ASH), b->b_now,
                    b->dat[AMIGA_BLIT_C]));
    b->a_old = a;
    b->zero = b->zero && b->held == 0u;
    b->out = true;
    b->out_ends = b->x == 1u;
    b->words++;
}

static void write_d(amiga_blit_t *b)
{
    if ((b->con1 & CON1_DOFF) == 0u) {
        put(b, b->held);
    }
    move_on(b, AMIGA_BLIT_D, b->out_ends);
    b->out = false;
}

static void next_word(amiga_blit_t *b)
{
    b->step = 0u;
    b->x--;
    if (b->x == 0u) {
        b->x = b->width;
        b->y--;
        if (b->y == 0u) {
            b->step = k_plan[channels(b)].tail;
            b->busy = b->step != 0u;
        }
    }
}

static bool rectangle(amiga_blit_t *b)
{
    const uint32_t use = channels(b);
    const uint32_t what = k_plan[use].what[b->step & 3u];
    bool used = what != NOTHING;

    if (b->y == 0u) { /* the last word is in the pipe */
        b->step--;
        if (b->step != 0u) {
            return false;
        }
        write_d(b);
        b->busy = false;
        return true;
    }
    if (what == AMIGA_BLIT_D) {
        if (use == 1u) { /* it waits for no source */
            make(b);
        }
        used = b->out;
        if (used) {
            write_d(b);
        }
    } else if (used) {
        const uint16_t v = fetch(b, what);

        if (what == AMIGA_BLIT_B) {
            amiga_blit_b(b, v);
        } else {
            b->dat[what] = v;
        }
        move_on(b, what, b->x == 1u);
    }
    b->step++;
    if (b->step == k_plan[use].slots) {
        if (use != 1u) {
            make(b);
        }
        next_word(b);
    }
    return used;
}

/* ------------------------------------------------------------------ */
/* A line                                                              */
/* ------------------------------------------------------------------ */

/* Its dot, a row up or down, or a bit to one side. */
static void step_y(amiga_blit_t *b, bool up)
{
    const uint32_t by = (uint32_t)(int32_t)(int16_t)(b->mod[AMIGA_BLIT_C] & 0xFFFEu);

    b->ptr[AMIGA_BLIT_C] += up ? 0u - by : by;
    b->dotted = false;
}

static void step_x(amiga_blit_t *b, bool left)
{
    if (left) {
        b->bit--;
        if (b->bit == 0xFFu) {
            b->bit = 15u;
            b->ptr[AMIGA_BLIT_C] -= 2u;
        }
    } else {
        b->bit++;
        if (b->bit == 16u) {
            b->bit = 0u;
            b->ptr[AMIGA_BLIT_C] += 2u;
        }
    }
}

static void dot(amiga_blit_t *b)
{
    const bool once = (b->con1 & CON1_SING) != 0u;
    uint32_t a = (uint32_t)(b->dat[AMIGA_BLIT_A] & b->first) >> b->bit;

    if (once && b->dotted) {
        a = 0u;
    }
    b->dotted = true;
    b->held = function(b->con0, a,
                       ((b->dat[AMIGA_BLIT_B] >> b->texture & 1u) != 0u) ? 0xFFFFu : 0u,
                       b->dat[AMIGA_BLIT_C]);
    b->texture = (b->texture - 1u) & 15u;
    b->zero = b->zero && b->held == 0u;
    b->words++;
}

/* A's pointer says how far the line is off: with the sign clear it goes to
 * the side as well. */
static void next_dot(amiga_blit_t *b)
{
    const bool often_x = (b->con1 & CON1_SUD) != 0u;
    const bool sometimes_back = (b->con1 & CON1_SUL) != 0u;
    const bool always_back = (b->con1 & CON1_AUL) != 0u;
    uint32_t error = b->ptr[AMIGA_BLIT_A];

    if (often_x) {
        step_x(b, always_back);
    } else {
        step_y(b, always_back);
    }
    if (b->sign) {
        error += b->mod[AMIGA_BLIT_B];
    } else {
        if (often_x) {
            step_y(b, sometimes_back);
        } else {
            step_x(b, sometimes_back);
        }
        error += b->mod[AMIGA_BLIT_A];
    }
    b->ptr[AMIGA_BLIT_A] = (b->ptr[AMIGA_BLIT_A] & ~0xFFFFu) | (error & 0xFFFEu);
    b->sign = (error & 0x8000u) != 0u;
}

/* Eight ticks a dot, which are four slots: the manual says no more. */
static bool line(amiga_blit_t *b)
{
    bool used = false;

    switch (b->step) {
    case 1u:
        used = (channels(b) & 2u) != 0u;
        if (used) {
            b->dat[AMIGA_BLIT_C] = fetch(b, AMIGA_BLIT_C);
        }
        break;
    case 3u:
        dot(b);
        used = (channels(b) & 1u) != 0u;
        if (used && (b->con1 & CON1_DOFF) == 0u) {
            put(b, b->held);
        }
        next_dot(b);
        b->ptr[AMIGA_BLIT_D] = b->ptr[AMIGA_BLIT_C];
        b->y--;
        b->busy = b->y != 0u;
        break;
    default:
        break;
    }
    b->step = (b->step + 1u) & 3u;
    return used;
}

/* ------------------------------------------------------------------ */

bool amiga_blit_slot(amiga_blit_t *b)
{
    if (b->wait != 0u) {
        b->wait--;
        return false;
    }
    return ((b->con1 & CON1_LINE) != 0u) ? line(b) : rectangle(b);
}

void amiga_blit_start(amiga_blit_t *b, uint32_t width, uint32_t height)
{
    b->width = b->x = width;
    b->y = height;
    b->step = 0u;
    b->wait = 1u;
    b->busy = true;
    b->zero = true;
    b->out = false;
    b->a_old = 0u;
    b->b_old = 0u;
    b->bit = (uint8_t)(b->con0 >> CON0_ASH);
    b->texture = (uint8_t)(b->con1 >> CON1_BSH);
    b->sign = (b->con1 & CON1_SIGN) != 0u;
    b->dotted = false;
}

void amiga_blit_reset(amiga_blit_t *b)
{
    b->con0 = b->con1 = 0u;
    b->first = b->last = 0u;
    memset(b->ptr, 0, sizeof(b->ptr));
    memset(b->mod, 0, sizeof(b->mod));
    memset(b->dat, 0, sizeof(b->dat));
    b->b_old = b->b_now = 0u;
    b->busy = false;
    b->zero = true;
}
