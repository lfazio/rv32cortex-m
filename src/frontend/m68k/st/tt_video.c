/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tt_video.c - the TT's picture: six modes from ST-RAM, 256 colours.
 *
 * The manual has the registers and no timing at all: neither how long a
 * line is nor how many there are. What is here is a VGA monitor's 525
 * lines, 31.3 kHz, for the colour modes, and for the monochrome one the
 * thousand or so its 1280 by 960 need at the 70 Hz its monitor was sold
 * with. Of an ST's modes each line is shown twice, and is one line to the
 * interrupts, as an ST's is.
 *
 * Nobody opens a border on this machine, so a line is one thing: its mode
 * is what the register had when it started, and it is drawn whole, in the
 * colours there are when it is over. Lines are drawn some at a time, before
 * anything they are drawn with changes.
 */

#include "tt.h"

#include <string.h>

/* What the next event does. */
enum { ROW_ON, ROW_OFF, LINE_END };

/* So many rows may be waiting to be drawn, while a program writes over the
 * picture: a hundredth of it. */
#define INK_ROWS 8u

#define HYPER 0x10u
#define HOLD 0x80u

typedef struct {
    uint16_t cycles; /* of 8 MHz, in a line                    */
    uint16_t lines; /* in a frame                             */
    uint16_t first; /* line with picture in it, and how many  */
    uint16_t rows;
    uint16_t on;
    uint16_t off;
    uint16_t wide; /* pixels                                 */
    uint8_t planes;
    uint8_t across; /* the platform's, to one of them         */
    uint8_t down;
} shape_t;

static const shape_t k_shape[8] = {
    {512u, 262u, 37u, 200u, 38u, 499u, 320u, 4u, 2u, 2u},
    {512u, 262u, 37u, 200u, 38u, 499u, 640u, 2u, 1u, 2u},
    {256u, 525u, 75u, 400u, 38u, 243u, 640u, 1u, 1u, 1u},
    {256u, 525u, 75u, 0u, 38u, 243u, 640u, 1u, 1u, 1u}, /* reserved */
    {256u, 525u, 35u, 480u, 38u, 243u, 640u, 4u, 1u, 1u},
    {256u, 525u, 35u, 0u, 38u, 243u, 640u, 4u, 1u, 1u}, /* reserved */
    {112u, 1000u, 30u, 960u, 10u, 92u, 1280u, 1u, 1u, 1u},
    {256u, 525u, 35u, 480u, 38u, 243u, 320u, 8u, 2u, 1u},
};

static uint32_t row_bytes(const shape_t *f)
{
    return (uint32_t)f->wide / 8u * f->planes;
}

/* Rows that have gone by whole, this one if its picture has. */
static uint32_t gone(const tt_video_t *d)
{
    const shape_t *const f = &k_shape[d->now];
    const uint32_t line = d->line + ((d->what == LINE_END) ? 1u : 0u);

    if (line <= f->first) {
        return 0u;
    }
    return (line - f->first < f->rows) ? line - f->first : f->rows;
}

static bool has_picture(const shape_t *f, uint32_t line)
{
    return line >= f->first && line - f->first < f->rows;
}

/* ------------------------------------------------------------------ */
/* Colours                                                             */
/* ------------------------------------------------------------------ */

static void set_colour(tt_video_t *d, uint32_t i, uint32_t v)
{
    d->palette[i] = (uint16_t)(v & 0x0FFFu);
    d->rgb[i] = (((v >> 8) & 15u) << 16 | ((v >> 4) & 15u) << 8 | (v & 15u)) * 17u;
    /* green's four bits and then blue's, on all three guns */
    d->grey[i] = (v & 0xFFu) * 0x010101u;
}

/* An STE's gun has its lowest bit above the others. */
static uint32_t from_ste(uint32_t v)
{
    return ((v & 0x777u) << 1) | ((v >> 3) & 0x111u);
}

static uint32_t to_ste(uint32_t v)
{
    return ((v >> 1) & 0x777u) | ((v & 0x111u) << 3);
}

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

static const uint8_t *row_at(const tt_t *t, uint32_t addr, uint32_t n)
{
    static uint8_t half[320]; /* a row that runs off the end of the RAM */
    const st_t *const s = t->s;

    if (addr + n <= s->ram_size) {
        return s->ram + addr;
    }
    for (uint32_t i = 0u; i < n; i++) {
        half[i] = (addr + i < s->ram_size) ? s->ram[addr + i] : 0xFFu;
    }
    return half;
}

static void ink_planes(const tt_video_t *d, const shape_t *f, const uint8_t *from,
                       uint32_t *to)
{
    const bool hyper = (d->how & HYPER) != 0u;
    const uint32_t *const lut =
        (hyper ? d->grey : d->rgb) + ((f->planes == 8u) ? 0u : 16u * d->bank);
    const bool hold = (d->how & HOLD) != 0u;
    uint32_t last = 0u;

    for (uint32_t x = 0u; x < f->wide; x += 16u, from += 2u * f->planes) {
        uint64_t half[2] = {0u, 0u};
        uint8_t n[16];

        for (uint32_t p = 0u; p < f->planes; p++) {
            half[0] |= d->spread[from[2u * p]] << p;
            half[1] |= d->spread[from[2u * p + 1u]] << p;
        }
        memcpy(n, half, 16u);
        for (uint32_t i = 0u; i < 16u; i++) {
            /* a pixel of colour 0 keeps the one before it */
            const uint32_t c = (hold && n[i] == 0u) ? last : lut[n[i]];

            last = c;
            *to++ = c;
            if (f->across == 2u) {
                *to++ = c;
            }
        }
    }
}

/*
 * One plane has colours of its own, 254 and 255, and a bit that turns them
 * about: the second of register 0, which is the first as the ST's register
 * has it, so an ST's programs do what they did. It is set for an ST's
 * white paper, and the ROM sets both.
 */
static void ink_one(const tt_video_t *d, const shape_t *f, const uint8_t *from,
                    uint32_t *to)
{
    const bool straight = (d->palette[16u * d->bank] & 2u) != 0u;
    const bool mono = f->wide == TT_MONO_WIDE;
    const uint32_t *const lut = (d->how & HYPER) != 0u ? d->grey : d->rgb;
    const uint32_t clear = mono ? 0xFFFFFFu : lut[254];
    const uint32_t set = mono ? 0u : lut[255];
    const uint32_t c[2] = {straight ? clear : set, straight ? set : clear};

    for (uint32_t x = 0u; x < f->wide; x++) {
        *to++ = c[(from[x >> 3] >> (~x & 7u)) & 1u];
    }
}

/* The rows that have gone by and are not drawn. */
static void ink(tt_t *t)
{
    tt_video_t *const d = &t->video;
    const shape_t *const f = &k_shape[d->now];
    const uint32_t to = gone(d);
    const uint32_t bytes = row_bytes(f);
    const uint32_t width = (uint32_t)f->wide * f->across;

    /* What another mode has in the middle of a frame is not shown but where
     * it is as large. */
    const bool fits = d->shown && width == (uint32_t)k_shape[d->as].wide *
                                               k_shape[d->as].across &&
                      f->rows * f->down ==
                          (uint32_t)k_shape[d->as].rows * k_shape[d->as].down;

    for (; d->inked < to; d->inked++, d->ink_at += bytes) {
        uint32_t *out;
        const uint8_t *from;

        if (!fits) {
            continue;
        }
        out = (uint32_t *)t->s->io.display->pixels +
              (size_t)d->inked * f->down * width;
        from = row_at(t, d->ink_at, bytes);
        if (f->planes == 1u) {
            ink_one(d, f, from, out);
        } else {
            ink_planes(d, f, from, out);
        }
        if (f->down == 2u) {
            memcpy(out + width, out, width * 4u);
        }
    }
}

/* What the frame that begins will be shown as. */
static void look_at(tt_t *t)
{
    tt_video_t *const d = &t->video;
    const emu_fb_t *const fb = t->s->io.display;
    const shape_t *const f = &k_shape[d->mode];
    const uint32_t each = (t->s->io.show_every != 0u) ? t->s->io.show_every : 1u;
    const uint32_t bytes = (uint32_t)f->wide * f->across * f->rows * f->down * 4u;

    d->as = d->mode;
    d->shown = fb != NULL && fb->present != NULL && bytes != 0u &&
               t->s->video.frames % each == 0u && fb->bytes >= bytes;
    if (d->shown) {
        memset(fb->pixels, 0, bytes);
    }
}

static void present(tt_t *t)
{
    tt_video_t *const d = &t->video;
    emu_fb_t *const fb = t->s->io.display;
    const shape_t *const f = &k_shape[d->as];
    emu_fb_frame_t out;

    if (!d->shown) {
        return;
    }
    memset(&out, 0, sizeof(out));
    out.pixels = fb->pixels;
    out.width = (uint32_t)f->wide * f->across;
    out.height = (uint32_t)f->rows * f->down;
    out.stride = out.width * 4u;
    out.format = EMU_FB_FMT_XRGB8888;
    fb->frames++;
    fb->present(fb->ctx, &out);
}

/* ------------------------------------------------------------------ */
/* The beam                                                            */
/* ------------------------------------------------------------------ */

static void wait_for(tt_t *t, uint32_t what)
{
    tt_video_t *const d = &t->video;
    const shape_t *const f = &k_shape[d->now];

    d->what = (uint8_t)what;
    t->s->at[ST_EV_VIDEO] = d->line_at + ((what == ROW_ON)    ? f->on
                                          : (what == ROW_OFF) ? f->off
                                                              : f->cycles);
}

static void line_starts(tt_t *t)
{
    tt_video_t *const d = &t->video;

    if (d->now != d->mode) {
        /* the rows that went by were the old mode's */
        ink(t);
        d->now = d->mode;
        d->inked = gone(d);
        d->ink_at = d->counter;
    }
    wait_for(t, has_picture(&k_shape[d->now], d->line) ? ROW_ON : LINE_END);
}

static void line_ends(tt_t *t)
{
    tt_video_t *const d = &t->video;
    const shape_t *const f = &k_shape[d->now];

    if (gone(d) - d->inked >= INK_ROWS || gone(d) == f->rows) {
        ink(t);
    }
    d->line_at += f->cycles;
    d->line++;
    if (d->line >= k_shape[d->mode].lines) {
        present(t);
        t->s->video.frames++;
        d->line = 0u;
        d->counter = d->base;
        d->now = d->mode;
        d->inked = 0u;
        d->ink_at = d->base;
        look_at(t);
        tt_ask(t, 4u, true);
        st_frame_over(t->s);
    }
    tt_ask(t, 2u, true);
    d->what = ROW_ON; /* nothing of it has gone by */
    line_starts(t);
}

static void happen(tt_t *t)
{
    tt_video_t *const d = &t->video;

    switch (d->what) {
    case ROW_ON:
        mc68901_set_tbi(&t->s->mfp, true);
        wait_for(t, ROW_OFF);
        break;
    case ROW_OFF:
        d->counter += row_bytes(&k_shape[d->now]);
        mc68901_set_tbi(&t->s->mfp, false);
        wait_for(t, LINE_END);
        break;
    default:
        line_ends(t);
        break;
    }
}

void tt_video_run(st_t *s, uint64_t until)
{
    tt_t *const t = tt_of(s);
    const bool known = s->others_known;

    s->others_known = true;
    do {
        happen(t);
    } while (s->at[ST_EV_VIDEO] <= until && s->others_known);
    s->others_known = s->others_known && known;
}

/* When the line `n` after this one starts, if no register is written. */
static uint64_t line_from(const tt_video_t *d, uint32_t n)
{
    return d->line_at + k_shape[d->now].cycles +
           (uint64_t)(n - 1u) * k_shape[d->mode].cycles;
}

/* The nth time from now that timer B's input goes up, or down; the frame's
 * end if that comes first. */
static uint64_t nth_edge(const tt_video_t *d, uint32_t n, bool down, uint64_t frame)
{
    const shape_t *const f = &k_shape[d->mode];
    const shape_t *const now = &k_shape[d->now];
    const uint32_t edge = down ? f->off : f->on;
    uint32_t line = d->line + 1u;

    if ((d->what == ROW_ON || (d->what == ROW_OFF && down)) && --n == 0u) {
        return d->line_at + (down ? now->off : now->on);
    }
    if (line < f->first) {
        line = f->first;
    }
    if (line + n - 1u >= (uint32_t)f->first + f->rows) {
        return frame;
    }
    return line_from(d, line + n - 1u - d->line) + edge;
}

uint64_t tt_video_due(const st_t *s)
{
    const tt_t *const t = tt_of((st_t *)(uintptr_t)s);
    const tt_video_t *const d = &t->video;
    const shape_t *const f = &k_shape[d->mode];
    const uint64_t frame =
        line_from(d, (d->line + 1u < f->lines) ? f->lines - d->line : 1u);
    uint64_t due = frame;
    uint32_t nth;
    const mc68901_edge_t edge = mc68901_tbi_wants(&s->mfp, &nth);

    if ((t->sys_mask & (1u << 2)) != 0u &&
        (s->cpu->sr_sys & M68K_SR_I) < (2u << M68K_SR_I_SHIFT)) {
        due = line_from(d, 1u);
    }
    if (d->shown && d->line < (uint32_t)f->first + f->rows) {
        /* some rows more: their time, and not theirs alone if few are left */
        const uint32_t to =
            ((d->line + 1u > f->first) ? d->line + 1u : f->first) + INK_ROWS;
        const uint64_t at = line_from(d, to - d->line);

        due = (at < due) ? at : due;
    }
    if (edge == MC68901_EDGE_FALL || edge == MC68901_EDGE_EITHER) {
        const uint64_t at = nth_edge(d, nth, true, frame);

        due = (at < due) ? at : due;
    }
    if (edge == MC68901_EDGE_RISE || edge == MC68901_EDGE_EITHER) {
        const uint64_t at = nth_edge(d, nth, false, frame);

        due = (at < due) ? at : due;
    }
    return due;
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

void tt_video_init(tt_t *t)
{
    tt_video_t *const d = &t->video;

    memset(d, 0, sizeof(*d));
    for (uint32_t b = 0u; b < 256u; b++) {
        uint8_t bit[8];

        for (uint32_t i = 0u; i < 8u; i++) {
            bit[i] = (uint8_t)((b >> (7u - i)) & 1u);
        }
        memcpy(&d->spread[b], bit, 8u);
    }
    for (uint32_t i = 0u; i < 256u; i++) {
        set_colour(d, i, 0u);
    }
    d->line_at = st_now(t->s);
    look_at(t);
    d->what = ROW_ON;
    line_starts(t);
}

/* The RESET line: the colours stay, and the beam goes on. */
void tt_video_reset(tt_t *t)
{
    tt_video_t *const d = &t->video;

    ink(t);
    d->base = 0u;
    d->sync = 0u;
    d->mode = 0u;
    d->how = 0u;
    d->bank = 0u;
}

void tt_video_dots(const st_t *s, int32_t out[2])
{
    const tt_t *const t = tt_of((st_t *)(uintptr_t)s);
    const shape_t *const f = &k_shape[t->video.mode];

    out[0] = f->across;
    out[1] = f->down;
}

/* Eight bytes at a time, a plane's words behind each other's. */
static uint32_t counter_now(const tt_t *t)
{
    const tt_video_t *const d = &t->video;
    const shape_t *const f = &k_shape[d->now];
    uint32_t in = 0u;

    if (d->what == ROW_OFF) {
        in = (uint32_t)(st_now(t->s) - d->line_at - f->on) * row_bytes(f) /
             ((uint32_t)f->off - f->on);
    }
    return (d->counter + in) & 0xFFFFF8u;
}

static uint32_t read_word(const tt_t *t, uint32_t off)
{
    const tt_video_t *const d = &t->video;

    switch (off) {
    case 0x200u:
        return (d->base >> 16) & 0xFFu;
    case 0x202u:
        return (d->base >> 8) & 0xFFu;
    case 0x204u:
        return counter_now(t) >> 16;
    case 0x206u:
        return (counter_now(t) >> 8) & 0xFFu;
    case 0x208u:
        return counter_now(t) & 0xFFu;
    case 0x20Au:
        return (uint32_t)d->sync << 8;
    case 0x20Cu:
        return d->base & 0xFFu;
    case 0x260u:
        return (uint32_t)(d->mode & 3u) << 8;
    case 0x262u:
        return ((uint32_t)d->how | d->mode) << 8 | d->bank;
    default:
        break;
    }
    if (off >= 0x400u) {
        return d->palette[(off - 0x400u) >> 1];
    }
    return (off >= 0x240u && off < 0x260u)
               ? to_ste(d->palette[16u * d->bank + ((off - 0x240u) >> 1)])
               : 0u;
}

/* `which` of its bytes are written: 0xFF00, 0x00FF or both. */
static void write_word(tt_t *t, uint32_t off, uint32_t v, uint32_t which)
{
    tt_video_t *const d = &t->video;
    const uint8_t high = (uint8_t)(v >> 8);
    const uint8_t low = (uint8_t)v;
    const bool has_high = (which & 0xFF00u) != 0u;
    const bool has_low = (which & 0x00FFu) != 0u;

    switch (off) {
    case 0x200u:
        if (has_low) {
            d->base = (d->base & 0x00FF00u) | ((uint32_t)low << 16);
        }
        return;
    case 0x202u:
        if (has_low) {
            d->base = (d->base & 0xFF0000u) | ((uint32_t)low << 8);
        }
        return;
    case 0x20Au:
        if (has_high) {
            d->sync = high & 3u;
        }
        return;
    case 0x20Cu:
        if (has_low) {
            d->base = (d->base & 0xFFFF00u) | (low & 0xF8u);
        }
        return;
    case 0x260u:
        if (has_high) {
            d->mode = high & 3u;
        }
        return;
    case 0x262u:
        if (has_high) {
            d->mode = high & 7u;
            d->how = high & (HYPER | HOLD);
        }
        if (has_low) {
            d->bank = low & 15u;
        }
        return;
    default:
        break;
    }
    if (off >= 0x400u) {
        const uint32_t i = (off - 0x400u) >> 1;

        set_colour(d, i, (d->palette[i] & ~which) | (v & which));
    } else if (off >= 0x240u && off < 0x260u) {
        const uint32_t i = 16u * d->bank + ((off - 0x240u) >> 1);

        set_colour(d, i, from_ste((to_ste(d->palette[i]) & ~which) | (v & which)));
    }
}

static bool answers(uint32_t off)
{
    return (off >= 0x200u && off < 0x210u) || (off >= 0x240u && off < 0x264u) ||
           (off >= 0x400u && off < 0x600u);
}

static void up_to_now(tt_t *t)
{
    while (t->s->at[ST_EV_VIDEO] <= st_now(t->s)) {
        tt_video_run(t->s, st_now(t->s));
    }
}

bool tt_video_read(tt_t *t, uint32_t off, uint32_t size, uint32_t *out)
{
    uint32_t v;

    if (!answers(off)) {
        return false;
    }
    up_to_now(t);
    v = read_word(t, off & ~1u);
    *out = (size == 2u) ? v : ((off & 1u) != 0u) ? v & 0xFFu : v >> 8;
    return true;
}

bool tt_video_write(tt_t *t, uint32_t off, uint32_t size, uint32_t v)
{
    if (!answers(off)) {
        return false;
    }
    up_to_now(t);
    if (off >= 0x240u) {
        ink(t); /* in the colours that were */
    }
    if (size == 2u) {
        write_word(t, off, v, 0xFFFFu);
    } else if ((off & 1u) != 0u) {
        write_word(t, off & ~1u, v & 0xFFu, 0x00FFu);
    } else {
        write_word(t, off, (v & 0xFFu) << 8, 0xFF00u);
    }
    return true;
}
