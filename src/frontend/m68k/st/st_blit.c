/* SPDX-License-Identifier: Apache-2.0 */
/*
 * st_blit.c - the bit-block transfer processor, the BLiTTER.
 *
 * Written from Atari's "User Manual for the Atari ST Bit-Block Transfer
 * Processor" (15 June 1987). For each word of a rectangle it reads the
 * source, unless nothing asks for it, shifts it across a word's boundary,
 * puts a halftone word with it, and that with the destination, and writes
 * the bits a mask has.
 *
 * Two things its text says less well than its example program does, which
 * only works one way:
 *
 *   - the extra read at a line's start (FXSR) moves the source address by
 *     the X increment, in a line of one word too;
 *   - with no final read (NFSR), the last read there is moves it by the Y
 *     increment.
 *
 * So: the last read of a line adds Y, and every other adds X.
 *
 * **It has the bus or the processor has.** It works for 64 bus cycles of
 * four periods, and then the processor does for as long; with HOG, it goes
 * on to the end. Both are an event here (ST_EV_BLIT) that moves the clock
 * by what the accesses took, so whatever else is due comes in between. The
 * cycles the bus takes to change hands are not in the manual. The one before
 * a first turn is counted: a published routine that writes colours by it is
 * timed by that (docs/frontend/atarist.md).
 */

#include "st.h"

#include <string.h>

#define SLICE 64u /* bus cycles, each one's turn */
#define ADDRESS 0xFFFFFEu

/* 8A3C, but for the line */
#define BUSY 0x80u
#define HOG 0x40u
#define SMUDGE 0x20u
/* 8A3D, but for the skew */
#define FXSR 0x80u
#define NFSR 0x40u

enum {
    R_HALFTONE = 0x00u,
    R_SRC_X = 0x20u,
    R_SRC_Y = 0x22u,
    R_SRC = 0x24u,
    R_MASK = 0x28u,
    R_DST_X = 0x2Eu,
    R_DST_Y = 0x30u,
    R_DST = 0x32u,
    R_X_COUNT = 0x36u,
    R_Y_COUNT = 0x38u,
    R_OPS = 0x3Au, /* HOP, OP            */
    R_CONTROL = 0x3Cu, /* and the skew's byte */
};

/* 1 to 65536, as the registers have it */
static uint32_t count_of(uint32_t v)
{
    return (v == 0u) ? 0x10000u : v;
}

void st_blit_reset(st_t *s)
{
    memset(&s->blit, 0, sizeof(s->blit));
    s->blit.x_count = s->blit.x_again = count_of(0u);
    st_at(s, ST_EV_BLIT, ST_NEVER);
    /* nothing drives the line of a machine without one, which is then up */
    st_line(s, ST_LINE_BLITTER, !s->blitter);
}

/* ------------------------------------------------------------------ */
/* A word                                                              */
/* ------------------------------------------------------------------ */

static uint32_t bus_read(st_t *s, uint32_t addr)
{
    const uint32_t v = st_dma_read(s, addr);

    s->blit_at += s->blit_cycle;
    return v;
}

/* The latch is two words. One comes in where the addresses go from, and
 * the one that was there moves over; without a read, that alone. */
static void source(st_t *s, bool read, bool last)
{
    st_blit_t *const b = &s->blit;
    const bool down = (b->src_x & 0x8000u) != 0u;

    b->latch = down ? (b->latch & 0xFFFF0000u) | (b->latch >> 16)
                    : (b->latch << 16) | (b->latch & 0xFFFFu);
    if (read) {
        const uint32_t v = bus_read(s, b->src);

        b->latch = down ? (v << 16) | (b->latch & 0xFFFFu)
                        : (b->latch & 0xFFFF0000u) | v;
        b->src = (b->src + (uint32_t)(int16_t)(last ? b->src_y : b->src_x)) &
                 ADDRESS;
    }
}

/* One word of the destination. */
static void word(st_t *s)
{
    st_blit_t *const b = &s->blit;
    const bool first = b->x_count == b->x_again;
    const bool last = b->x_count == 1u;
    const bool no_final = (b->skew & NFSR) != 0u;
    const uint32_t mask = b->mask[first ? 0u : last ? 2u : 1u];
    /* its four bits are what 1 and 1, 1 and 0, 0 and 1, 0 and 0 make: the
     * source counts if changing it does, and so for the destination */
    const bool src_counts = ((b->op ^ (b->op >> 2)) & 3u) != 0u;
    const bool dst_counts = ((b->op ^ (b->op >> 1)) & 5u) != 0u;
    const bool smudge = (b->control & SMUDGE) != 0u;
    uint32_t in = 0xFFFFu;
    uint32_t dst = 0u;
    uint32_t out;

    if (src_counts && ((b->hop & 2u) != 0u || (b->hop == 1u && smudge))) {
        const bool extra = first && (b->skew & FXSR) != 0u;
        const bool read = !(last && no_final);
        uint32_t skewed;

        if (extra) {
            source(s, true, !read);
        }
        source(s, read, last || (no_final && b->x_count == 2u));
        skewed = (b->latch >> (b->skew & 15u)) & 0xFFFFu;
        in = ((b->hop & 2u) != 0u) ? skewed : 0xFFFFu;
        if ((b->hop & 1u) != 0u) {
            in &= b->halftone[smudge ? skewed & 15u : b->control & 15u];
        }
    } else if (b->hop == 1u) {
        in = b->halftone[b->control & 15u];
    }

    if (dst_counts || mask != 0xFFFFu || (last && no_final)) {
        dst = bus_read(s, b->dst);
    }
    out = (((b->op & 1u) != 0u) ? in & dst : 0u) |
          (((b->op & 2u) != 0u) ? in & ~dst : 0u) |
          (((b->op & 4u) != 0u) ? ~in & dst : 0u) |
          (((b->op & 8u) != 0u) ? ~in & ~dst : 0u);
    st_dma_write(s, b->dst, ((out & mask) | (dst & ~mask)) & 0xFFFFu);
    s->blit_at += s->blit_cycle;

    b->dst =
        (b->dst + (uint32_t)(int16_t)(last ? b->dst_y : b->dst_x)) & ADDRESS;
    if (--b->x_count == 0u) {
        b->x_count = b->x_again;
        b->y_count--;
        b->control = (uint8_t)((b->control & ~15u) |
                               ((b->control +
                                 (((b->dst_y & 0x8000u) != 0u) ? 15u : 1u)) &
                                15u));
    }
    b->words++;
}

/* ------------------------------------------------------------------ */
/* Its turn                                                            */
/* ------------------------------------------------------------------ */

static void idle(st_t *s)
{
    s->blit.control &= (uint8_t)~BUSY;
    s->blit.over = 0u;
    st_at(s, ST_EV_BLIT, ST_NEVER);
    st_line(s, ST_LINE_BLITTER, false);
}

/* A word is not cut in two here: what it takes past its turn is left out
 * of the next. */
void st_blit_event(st_t *s)
{
    st_blit_t *const b = &s->blit;
    uint64_t from;
    uint64_t until;

    if (b->fresh) { /* the processor lets go of the bus */
        b->fresh = false;
        s->cpu->cycles += (uint64_t)s->blit_cycle << s->fast;
    }
    from = st_now(s);
    s->blit_at = from;
    until = from + s->blit_cycle * (uint64_t)(SLICE - b->over);
    while (s->blit_at < until && b->y_count != 0u) {
        word(s);
    }
    s->cpu->cycles += (s->blit_at - from) << s->fast;
    b->over = (s->blit_at > until)
                  ? (uint32_t)(s->blit_at - until) / s->blit_cycle
                  : 0u;
    s->blit_at = 0u;
    if (b->y_count == 0u) {
        idle(s);
    } else {
        st_at(s, ST_EV_BLIT,
              st_now(s) + (((b->control & HOG) != 0u) ? 0u : SLICE * s->blit_cycle));
    }
}

/*
 * The control byte. Setting BUSY starts it, and starts it again at once if
 * it was waiting for its turn, which is how programs give it nine tenths of
 * the bus and still take their interrupts; but not with no lines left, so
 * the bit then reads as clear. The instruction that writes it ends first.
 */
static void control(st_t *s, uint8_t v)
{
    st_blit_t *const b = &s->blit;

    b->control = v & 0xEFu;
    if ((v & BUSY) == 0u || b->y_count == 0u) {
        idle(s);
    } else {
        b->over = 0u;
        b->fresh = true;
        st_line(s, ST_LINE_BLITTER, true);
        st_at(s, ST_EV_BLIT, st_now(s) + 1u);
    }
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

static uint32_t read16(const st_blit_t *b, uint32_t reg)
{
    if (reg < R_SRC_X) {
        return b->halftone[reg >> 1];
    }
    switch (reg) {
    case R_SRC_X:
        return b->src_x;
    case R_SRC_Y:
        return b->src_y;
    case R_SRC:
        return b->src >> 16;
    case R_SRC + 2u:
        return b->src & 0xFFFFu;
    case R_MASK:
    case R_MASK + 2u:
    case R_MASK + 4u:
        return b->mask[(reg - R_MASK) >> 1];
    case R_DST_X:
        return b->dst_x;
    case R_DST_Y:
        return b->dst_y;
    case R_DST:
        return b->dst >> 16;
    case R_DST + 2u:
        return b->dst & 0xFFFFu;
    case R_X_COUNT:
        return b->x_count & 0xFFFFu;
    case R_Y_COUNT:
        return b->y_count & 0xFFFFu;
    case R_OPS:
        return ((uint32_t)b->hop << 8) | b->op;
    case R_CONTROL:
        return ((uint32_t)b->control << 8) | b->skew;
    default:
        return 0u;
    }
}

bool st_blit_read(st_t *s, uint32_t reg, uint32_t size, uint32_t *out)
{
    uint32_t v;

    if (!s->blitter || reg >= 0x40u) {
        return false;
    }
    v = read16(&s->blit, reg & ~1u);
    *out = (size == 2u) ? v : ((reg & 1u) == 0u) ? v >> 8 : v & 0xFFu;
    return true;
}

static void write16(st_blit_t *b, uint32_t reg, uint16_t v)
{
    if (reg < R_SRC_X) {
        b->halftone[reg >> 1] = v;
        return;
    }
    switch (reg) {
    case R_SRC_X:
        b->src_x = v & 0xFFFEu;
        break;
    case R_SRC_Y:
        b->src_y = v & 0xFFFEu;
        break;
    case R_SRC:
        b->src = ((v & 0xFFu) << 16) | (b->src & 0xFFFFu);
        break;
    case R_SRC + 2u:
        b->src = (b->src & 0xFF0000u) | (v & 0xFFFEu);
        break;
    case R_MASK:
    case R_MASK + 2u:
    case R_MASK + 4u:
        b->mask[(reg - R_MASK) >> 1] = v;
        break;
    case R_DST_X:
        b->dst_x = v & 0xFFFEu;
        break;
    case R_DST_Y:
        b->dst_y = v & 0xFFFEu;
        break;
    case R_DST:
        b->dst = ((v & 0xFFu) << 16) | (b->dst & 0xFFFFu);
        break;
    case R_DST + 2u:
        b->dst = (b->dst & 0xFF0000u) | (v & 0xFFFEu);
        break;
    case R_X_COUNT:
        b->x_count = b->x_again = count_of(v);
        break;
    case R_Y_COUNT:
        b->y_count = count_of(v);
        break;
    default:
        break;
    }
}

/* The four bytes at 8A3A are registers of their own. Nothing else takes a
 * byte ("byte instructions can not be used"): one is dropped. */
bool st_blit_write(st_t *s, uint32_t reg, uint32_t size, uint32_t v)
{
    st_blit_t *const b = &s->blit;

    if (!s->blitter || reg >= 0x40u) {
        return false;
    }
    if (reg < R_OPS) {
        if (size == 2u) {
            write16(b, reg, (uint16_t)v);
        }
        return true;
    }
    for (uint32_t i = 0u; i < size; i++) {
        const uint8_t byte = (uint8_t)(v >> (8u * (size - 1u - i)));

        switch (reg + i) {
        case R_OPS:
            b->hop = byte & 3u;
            break;
        case R_OPS + 1u:
            b->op = byte & 15u;
            break;
        case R_CONTROL:
            control(s, byte);
            break;
        case R_CONTROL + 1u:
            b->skew = byte & 0xCFu;
            break;
        default:
            break;
        }
    }
    return true;
}
