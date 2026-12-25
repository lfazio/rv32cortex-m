/* SPDX-License-Identifier: Apache-2.0 */
/*
 * falcon_video.c - the VIDEL: a picture of any size, in 2 to 65536 colours.
 *
 * Its registers count half lines downwards and, across, a clock made from
 * one of two crystals: 25.175 MHz for a VGA monitor, 32 for the others. A
 * line is whatever they say, and so is a field. **What they mean was read
 * out of TOS 4.04's tables**: Atari's specification describes a chip that
 * was not the one sold, and the community's lists have names for the bits
 * and no numbers. In TOS's ten modes, the picture is as wide as the mode's
 * name says if
 *
 *   - a half line is HHT + 2 counts, and a count is 16 clocks in an ST's
 *     mode, else 4 clocks if a pixel is four and 2 if it is less;
 *   - the picture is on from HDB, whose bit 9 puts it in the second half of
 *     the line before, to HDE, in the second half of this one;
 *   - and 64 clocks and 16 pixels of that go by before the first is out.
 *
 * As on the TT, a line is one thing, its shape what the registers said when
 * it started, and is drawn whole, in the colours there are when it is over;
 * some at a time, before anything they are drawn with changes.
 */

#include "falcon.h"

#include <string.h>

/* What the next event does. */
enum { ROW_ON, ROW_OFF, LINE_END };

#define VGA_HZ 25175000u
#define INK_LINES 8u /* that may wait to be drawn */
#define MOST_WIDE 1280u
#define MOST_HIGH 960u

/* The registers that are kept as they are written, from FF8200. */
enum {
    R_OFFSET = 0x0E,
    R_WIDTH = 0x10,
    R_SHIFT = 0x66, /* SPSHIFT */
    R_HHC = 0x80,
    R_HHT = 0x82,
    R_HDB = 0x88,
    R_HDE = 0x8A,
    R_VFC = 0xA0,
    R_VFT = 0xA2,
    R_VDB = 0xA8,
    R_VDE = 0xAA,
    R_CLOCK = 0xC0, /* which crystal, and the syncs' ways */
    R_PIXEL = 0xC2, /* how long one is, and how often a line */
};

/* SPSHIFT */
#define SHIFT_BANK 0x00Fu
#define SHIFT_EIGHT 0x010u
#define SHIFT_TRUE 0x100u
#define SHIFT_TWO 0x400u
/* 82C0 */
#define CLOCK_VGA 0x04u
/* 82C2 */
#define PIXEL_TWICE 0x01u
#define PIXEL_INTERLACE 0x02u
#define PIXEL_LENGTH 0x0Cu

static uint32_t reg(const falcon_video_t *d, uint32_t off)
{
    return d->reg[off >> 1];
}

/* ------------------------------------------------------------------ */
/* What the registers say                                              */
/* ------------------------------------------------------------------ */

/* The ones a chip that is not set up yet has: a line and a field of a
 * television, and nothing in them. */
static void no_shape(falcon_shape_t *f)
{
    f->vga = false;
    f->clocks = 2048u;
    f->half_lines = 626u;
    f->across = 1u;
    f->down = 1u;
}

/* A register that counts across: nine bits, and which half of a line. */
static int32_t across(uint32_t v)
{
    return (int32_t)(v & 0x1FFu);
}

/* Pixels that fit in a row of `words`. */
static uint32_t pixels(uint32_t words, uint32_t planes)
{
    return words * 16u / planes;
}

static void shape_of(const falcon_t *t, falcon_shape_t *f)
{
    const falcon_video_t *const d = &t->video;
    const uint32_t pixel = reg(d, R_PIXEL);
    const uint32_t shift = reg(d, R_SHIFT);
    const uint32_t each = 4u >> ((pixel & PIXEL_LENGTH) >> 2); /* clocks */
    const uint32_t length = (each != 0u) ? each : 1u;
    const uint32_t count = d->st ? 16u : (length == 4u) ? 4u : 2u;
    const uint32_t half = (reg(d, R_HHT) & 0x1FFu) + 2u;
    const uint32_t words = reg(d, R_WIDTH) & 0x3FFu;
    const uint32_t from = reg(d, R_VDB) & 0x7FFu;
    const uint32_t to = reg(d, R_VDE) & 0x7FFu;
    int32_t on = across(reg(d, R_HDB));
    const int32_t off = (int32_t)half + across(reg(d, R_HDE));
    int32_t seen;
    bool slow;

    memset(f, 0, sizeof(*f));
    f->vga = (reg(d, R_CLOCK) & CLOCK_VGA) != 0u;
    f->clocks = 2u * half * count;
    f->half_lines = (reg(d, R_VFT) & 0x7FFu) + 1u;
    f->interlace = (pixel & PIXEL_INTERLACE) != 0u;
    f->again = ((pixel & PIXEL_TWICE) != 0u && !f->interlace) ? 2u : 1u;
    f->st = d->st;
    if (d->st) {
        f->planes = (d->st_mode == 0u) ? 4u : (d->st_mode == 1u) ? 2u : 1u;
    } else {
        f->planes = ((shift & SHIFT_TWO) != 0u)     ? 1u
                    : ((shift & SHIFT_TRUE) != 0u)  ? 16u
                    : ((shift & SHIFT_EIGHT) != 0u) ? 8u
                                                    : 4u;
        f->bank = shift & SHIFT_BANK;
    }
    if (f->clocks < 512u || f->half_lines < 100u) {
        no_shape(f);
        return;
    }

    /* A monitor of 31 kHz has a line for each of the platform's; one of 15
     * has half as many, unless they are interlaced. */
    slow = (uint64_t)f->clocks * 1000000u / (f->vga ? VGA_HZ : FALCON_HZ) > 48u;
    f->across = (uint8_t)((slow && length > 1u) ? length / 2u : length);
    f->down = (slow && !f->interlace) ? 2u : 1u;

    f->step = 2u * (words + (uint32_t)(int32_t)(int16_t)reg(d, R_OFFSET));
    if ((d->scroll & 15u) != 0u && f->planes != 16u) {
        f->skip = d->scroll & 15u;
        if (d->st) {
            /* an STE's programs count the words it reads for that */
            f->step += 2u * f->planes;
        }
    }
    if (to <= from) {
        return;
    }

    if ((reg(d, R_HDB) & 0x200u) != 0u) {
        on -= (int32_t)half;
    }
    seen = (off - on + 1) * (int32_t)count - 64;
    seen = seen / (int32_t)length - 16;
    if (d->st) {
        seen = (int32_t)pixels(words, f->planes);
    } else if (seen > 0) {
        const int32_t row = (int32_t)pixels(words, f->planes);

        seen = (seen + 8) & ~15;
        /* a row as long as the picture is wide, give or take a word of each
         * plane, is the picture: what registers set by hand mean */
        seen = (row - seen <= 48 && seen - row <= 48) ? row : seen;
    }
    if (seen <= 0 || (uint32_t)seen * f->across > MOST_WIDE) {
        return;
    }
    f->first = from / 2u;
    f->lines = (to - from) / 2u;
    if (f->lines * f->down * (f->interlace ? 2u : 1u) > MOST_HIGH ||
        2u * (f->first + f->lines) > f->half_lines) {
        f->lines = 0u;
        return;
    }
    f->wide = (uint32_t)seen;
    f->on = (on > 0) ? (uint32_t)on * count : 0u;
    f->off = ((uint32_t)off < 2u * half) ? (uint32_t)off * count : f->clocks - count;
}

/* The lines of this field: an interlaced picture's two are half a line
 * longer than they have lines. */
static uint32_t lines_in(const falcon_shape_t *f, bool odd)
{
    return (f->half_lines + (odd ? 0u : 1u)) / 2u;
}

/* What a row takes from the memory: whole words of each plane, whatever is
 * seen of the last. */
static uint32_t row_bytes(const falcon_shape_t *f)
{
    if (f->planes == 16u) {
        return 2u * f->wide;
    }
    return (f->wide + f->skip + 15u) / 16u * 2u * f->planes;
}

/* What a line moves the address by. */
static uint32_t advance(const falcon_shape_t *f, uint32_t line)
{
    if (f->interlace) {
        return 2u * f->step;
    }
    return (((line - f->first) + 1u) % f->again == 0u) ? f->step : 0u;
}

static bool has_picture(const falcon_shape_t *f, uint32_t line)
{
    return line >= f->first && line - f->first < f->lines;
}

/* Lines that have gone by whole, this one if its picture has. */
static uint32_t gone(const falcon_video_t *d)
{
    const uint32_t line = d->line + ((d->what == LINE_END) ? 1u : 0u);

    if (line <= d->now.first) {
        return 0u;
    }
    return (line - d->now.first < d->now.lines) ? line - d->now.first : d->now.lines;
}

/* ------------------------------------------------------------------ */
/* Colours                                                             */
/* ------------------------------------------------------------------ */

/* An STE's gun has its lowest bit above the others. */
static void set_st_colour(falcon_video_t *d, uint32_t i, uint32_t v)
{
    const uint32_t c = ((v & 0x777u) << 1) | ((v >> 3) & 0x111u);

    d->st_palette[i] = (uint16_t)(v & 0x0FFFu);
    d->st_rgb[i] = (((c >> 8) & 15u) << 16 | ((c >> 4) & 15u) << 8 | (c & 15u)) * 17u;
}

/* Six bits to a gun: red, green, nothing, blue. */
static void set_colour(falcon_video_t *d, uint32_t i, uint32_t v)
{
    const uint32_t c = ((v >> 8) & 0xFCFC00u) | (v & 0xFCu);

    d->palette[i] = v & 0xFCFC00FCu;
    d->rgb[i] = c | ((c >> 6) & 0x030303u);
}

/* A word: five bits of red, six of green, five of blue. */
static uint32_t true_colour(uint32_t v)
{
    const uint32_t r = v >> 11;
    const uint32_t g = (v >> 5) & 63u;
    const uint32_t b = v & 31u;

    return ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
}

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

static const uint8_t *row_at(const falcon_t *t, uint32_t addr, uint32_t n)
{
    static uint8_t half[2u * MOST_WIDE + 32u]; /* it runs off the end of the RAM */
    const st_t *const s = t->s;

    if (addr + n <= s->ram_size) {
        return s->ram + addr;
    }
    for (uint32_t i = 0u; i < n; i++) {
        half[i] = (addr + i < s->ram_size) ? s->ram[addr + i] : 0xFFu;
    }
    return half;
}

/* A row's pixels, and those a scroll leaves out before them. */
static void ink_planes(const falcon_video_t *d, const falcon_shape_t *f,
                       const uint8_t *from, uint32_t *to)
{
    /* one plane of an ST's is black on white, or the other way about */
    const uint32_t paper = ((d->st_palette[0] & 1u) != 0u) ? 0xFFFFFFu : 0u;
    const uint32_t two[2] = {paper, paper ^ 0xFFFFFFu};
    const uint32_t *const lut = !f->st              ? d->rgb + 16u * f->bank
                                : (f->planes == 1u) ? two
                                                    : d->st_rgb;
    const uint32_t *const all = (f->planes == 8u) ? d->rgb : lut;

    for (uint32_t x = 0u; x < f->wide + f->skip; x += 16u, from += 2u * f->planes) {
        uint64_t half[2] = {0u, 0u};
        uint8_t n[16];

        for (uint32_t p = 0u; p < f->planes; p++) {
            half[0] |= d->spread[from[2u * p]] << p;
            half[1] |= d->spread[from[2u * p + 1u]] << p;
        }
        memcpy(n, half, 16u);
        for (uint32_t i = 0u; i < 16u; i++) {
            to[x + i] = all[n[i]];
        }
    }
}

static void ink_line(const falcon_t *t, const falcon_shape_t *f, uint32_t *out)
{
    static uint32_t row[MOST_WIDE + 32u];
    const falcon_video_t *const d = &t->video;
    const uint8_t *const from = row_at(t, d->ink_at, row_bytes(f));

    if (f->planes == 16u) {
        for (uint32_t x = 0u; x < f->wide; x++) {
            row[x] = true_colour(((uint32_t)from[2u * x] << 8) | from[2u * x + 1u]);
        }
    } else {
        ink_planes(d, f, from, row);
    }
    for (uint32_t x = 0u; x < f->wide; x++) {
        for (uint32_t i = 0u; i < f->across; i++) {
            *out++ = row[f->skip + x];
        }
    }
}

/* The picture's size on the platform. */
static uint32_t width_of(const falcon_shape_t *f)
{
    return f->wide * f->across;
}

static uint32_t height_of(const falcon_shape_t *f)
{
    return f->lines * f->down * (f->interlace ? 2u : 1u);
}

/* The lines that have gone by and are not drawn. */
static void ink(falcon_t *t)
{
    falcon_video_t *const d = &t->video;
    const falcon_shape_t *const f = &d->now;
    const uint32_t to = gone(d);
    const uint32_t width = width_of(f);
    /* What another shape has in the middle of a field is not shown but where
     * it is as large. */
    const bool fits = d->shown && width == width_of(&d->as) &&
                      height_of(f) == height_of(&d->as);

    for (; d->inked < to; d->inked++) {
        const uint32_t down = f->interlace ? 2u : f->down;
        uint32_t *out;

        if (fits) {
            out = (uint32_t *)t->s->io.display->pixels +
                  (size_t)(d->inked * down + ((f->interlace && d->odd) ? 1u : 0u)) *
                      width;
            ink_line(t, f, out);
            if (f->down == 2u) {
                memcpy(out + width, out, width * 4u);
            }
        }
        d->ink_at = (d->ink_at + advance(f, f->first + d->inked)) & 0xFFFFFEu;
    }
}

/* What the field that begins will be shown as. */
static void look_at(falcon_t *t)
{
    falcon_video_t *const d = &t->video;
    const emu_fb_t *const fb = t->s->io.display;
    const uint32_t each = (t->s->io.show_every != 0u) ? t->s->io.show_every : 1u;
    const uint32_t bytes = width_of(&d->now) * height_of(&d->now) * 4u;
    /* what is there is this picture, a field ago, or the other lines of an
     * interlaced one */
    const bool kept = width_of(&d->as) == width_of(&d->now) &&
                      height_of(&d->as) == height_of(&d->now);

    d->as = d->now;
    d->shown = fb != NULL && fb->present != NULL && bytes != 0u &&
               t->s->video.frames % each == 0u && fb->bytes >= bytes;
    if (d->shown && !kept) {
        memset(fb->pixels, 0, bytes);
    }
}

static void present(falcon_t *t)
{
    falcon_video_t *const d = &t->video;
    emu_fb_t *const fb = t->s->io.display;
    emu_fb_frame_t out;

    if (!d->shown) {
        return;
    }
    memset(&out, 0, sizeof(out));
    out.pixels = fb->pixels;
    out.width = width_of(&d->as);
    out.height = height_of(&d->as);
    out.stride = out.width * 4u;
    out.format = EMU_FB_FMT_XRGB8888;
    fb->frames++;
    fb->present(fb->ctx, &out);
}

/* ------------------------------------------------------------------ */
/* The beam                                                            */
/* ------------------------------------------------------------------ */

/* So many clocks after `at` and the `rest` of a period it had. */
static uint64_t after(const falcon_shape_t *f, uint64_t at, uint32_t *rest,
                      uint64_t clocks)
{
    const uint32_t num = f->vga ? ST_HZ : 1u;
    const uint32_t den = f->vga ? VGA_HZ : 4u;
    const uint64_t all = *rest + clocks * num;

    *rest = (uint32_t)(all % den);
    return at + all / den;
}

static uint64_t in_line(const falcon_video_t *d, uint32_t clocks)
{
    uint32_t rest = d->rest;

    return after(&d->now, d->line_at, &rest, clocks);
}

static void wait_for(falcon_t *t, uint32_t what)
{
    falcon_video_t *const d = &t->video;

    d->what = (uint8_t)what;
    t->s->at[ST_EV_VIDEO] = in_line(d, (what == ROW_ON)    ? d->now.on
                                       : (what == ROW_OFF) ? d->now.off
                                                           : d->now.clocks);
}

/* This line has the shape the registers say; the lines that went by were the
 * old one's. */
static void take_shape(falcon_t *t)
{
    falcon_video_t *const d = &t->video;

    if (memcmp(&d->now, &d->next, sizeof(d->now)) == 0) {
        return;
    }
    ink(t);
    if (d->now.vga != d->next.vga) {
        d->rest = 0u; /* parts of another period */
    }
    d->now = d->next;
    d->inked = gone(d);
    d->ink_at = d->counter;
}

static void line_starts(falcon_t *t)
{
    falcon_video_t *const d = &t->video;

    take_shape(t);
    wait_for(t, has_picture(&d->now, d->line) ? ROW_ON : LINE_END);
}

static void field_starts(falcon_t *t)
{
    falcon_video_t *const d = &t->video;

    present(t);
    t->s->video.frames++;
    /* half a line over is where an interlaced picture's other field starts */
    d->odd = (d->next.half_lines & 1u) != 0u && !d->odd;
    d->line = 0u;
    if (d->now.vga != d->next.vga) {
        d->rest = 0u;
    }
    d->now = d->next;
    d->counter = d->base;
    if (d->now.interlace && d->odd) {
        d->counter = (d->counter + d->now.step) & 0xFFFFFEu;
    }
    d->inked = 0u;
    d->ink_at = d->counter;
    look_at(t);
    m68k_set_line(t->s->cpu, 4u, true);
    st_frame_over(t->s);
}

static void line_ends(falcon_t *t)
{
    falcon_video_t *const d = &t->video;

    if (gone(d) - d->inked >= INK_LINES || gone(d) == d->now.lines) {
        ink(t);
    }
    d->line_at = after(&d->now, d->line_at, &d->rest, d->now.clocks);
    d->line++;
    d->what = ROW_ON; /* nothing of it has gone by */
    if (d->line >= lines_in(&d->next, d->odd)) {
        field_starts(t);
    }
    m68k_set_line(t->s->cpu, 2u, true);
    line_starts(t);
}

static void happen(falcon_t *t)
{
    falcon_video_t *const d = &t->video;

    switch (d->what) {
    case ROW_ON:
        mc68901_set_tbi(&t->s->mfp, true);
        wait_for(t, ROW_OFF);
        break;
    case ROW_OFF:
        d->counter = (d->counter + advance(&d->now, d->line)) & 0xFFFFFEu;
        mc68901_set_tbi(&t->s->mfp, false);
        wait_for(t, LINE_END);
        break;
    default:
        line_ends(t);
        break;
    }
}

void falcon_video_run(st_t *s, uint64_t until)
{
    falcon_t *const t = falcon_of(s);
    const bool known = s->others_known;

    s->others_known = true;
    do {
        happen(t);
    } while (s->at[ST_EV_VIDEO] <= until && s->others_known);
    s->others_known = s->others_known && known;
}

/* When the line `n` after this one is at its `clocks`th, if no register is
 * written. */
static uint64_t line_from(const falcon_video_t *d, uint32_t n, uint32_t clocks)
{
    uint32_t rest = d->rest;
    const uint64_t at = after(&d->now, d->line_at, &rest, d->now.clocks);

    if (d->now.vga != d->next.vga) {
        rest = 0u;
    }
    return after(&d->next, at, &rest, (uint64_t)(n - 1u) * d->next.clocks + clocks);
}

/* The nth time from now that timer B's input goes up, or down; the field's
 * end if that comes first. */
static uint64_t nth_edge(const falcon_video_t *d, uint32_t n, bool down, uint64_t field)
{
    const falcon_shape_t *const f = &d->next;
    uint32_t line = d->line + 1u;

    if ((d->what == ROW_ON || (d->what == ROW_OFF && down)) && --n == 0u) {
        return in_line(d, down ? d->now.off : d->now.on);
    }
    if (line < f->first) {
        line = f->first;
    }
    if (line + n - 1u >= f->first + f->lines) {
        return field;
    }
    return line_from(d, line + n - 1u - d->line, down ? f->off : f->on);
}

uint64_t falcon_video_due(const st_t *s)
{
    const falcon_video_t *const d = &falcon_of(s)->video;
    const falcon_shape_t *const f = &d->next;
    const uint32_t lines = lines_in(f, d->odd);
    const uint64_t field = line_from(d, (d->line + 1u < lines) ? lines - d->line : 1u, 0u);
    uint64_t due = field;
    uint32_t nth;
    const mc68901_edge_t edge = mc68901_tbi_wants(&s->mfp, &nth);

    if ((s->cpu->sr_sys & M68K_SR_I) < (2u << M68K_SR_I_SHIFT)) {
        due = line_from(d, 1u, 0u);
    }
    if (d->shown && d->line < f->first + f->lines) {
        /* some lines more: their time, and not theirs alone if few are left */
        const uint32_t to =
            ((d->line + 1u > f->first) ? d->line + 1u : f->first) + INK_LINES;
        const uint64_t at = line_from(d, to - d->line, 0u);

        due = (at < due) ? at : due;
    }
    if (edge == MC68901_EDGE_FALL || edge == MC68901_EDGE_EITHER) {
        const uint64_t at = nth_edge(d, nth, true, field);

        due = (at < due) ? at : due;
    }
    if (edge == MC68901_EDGE_RISE || edge == MC68901_EDGE_EITHER) {
        const uint64_t at = nth_edge(d, nth, false, field);

        due = (at < due) ? at : due;
    }
    return due;
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

void falcon_video_init(falcon_t *t)
{
    falcon_video_t *const d = &t->video;

    memset(d, 0, sizeof(*d));
    for (uint32_t b = 0u; b < 256u; b++) {
        uint8_t bit[8];

        for (uint32_t i = 0u; i < 8u; i++) {
            bit[i] = (uint8_t)((b >> (7u - i)) & 1u);
        }
        memcpy(&d->spread[b], bit, 8u);
    }
    d->st = true;
    d->line_at = st_now(t->s);
    shape_of(t, &d->next);
    d->now = d->next;
    look_at(t);
    line_starts(t);
}

/* The RESET line: the colours stay, and the beam goes on, as a television's
 * until the ROM says otherwise. */
void falcon_video_reset(falcon_t *t)
{
    falcon_video_t *const d = &t->video;

    d->base = 0u;
    d->sync = 0u;
    d->scroll = 0u;
    d->st_mode = 0u;
    d->st = true;
    memset(d->reg, 0, sizeof(d->reg));
    shape_of(t, &d->next);
}

void falcon_video_dots(const st_t *s, int32_t out[2])
{
    const falcon_shape_t *const f = &falcon_of(s)->video.next;

    out[0] = f->across;
    out[1] = f->down * f->again;
}

static uint32_t counter_now(const falcon_t *t)
{
    const falcon_video_t *const d = &t->video;
    const uint64_t now = st_now(t->s);
    const uint64_t on = in_line(d, d->now.on);
    uint32_t in = 0u;

    if (d->what == ROW_OFF && now > on) {
        const uint64_t off = in_line(d, d->now.off);

        in = (uint32_t)((now - on) * row_bytes(&d->now) / (off - on));
    }
    return (d->counter + in) & 0xFFFFFCu;
}

/* Counts of this line that have gone by, of the half it is in. */
static uint32_t across_now(const falcon_t *t)
{
    const falcon_video_t *const d = &t->video;
    const uint64_t now = st_now(t->s);
    const uint32_t half = d->now.clocks / 2u;
    const uint32_t hht = (reg(d, R_HHT) & 0x1FFu) + 2u;
    const uint64_t gone_by = (now > d->line_at) ? now - d->line_at : 0u;
    const uint64_t clocks =
        d->now.vga ? gone_by * VGA_HZ / ST_HZ : gone_by * 4u;

    return (uint32_t)(clocks % half) * hht / half;
}

static uint32_t down_now(const falcon_t *t)
{
    const falcon_video_t *const d = &t->video;

    return 2u * d->line + (d->odd ? 1u : 0u) +
           ((st_now(t->s) >= in_line(d, d->now.clocks / 2u)) ? 1u : 0u);
}

static uint32_t read_word(const falcon_t *t, uint32_t off)
{
    const falcon_video_t *const d = &t->video;

    switch (off) {
    case 0x00u:
        return (d->base >> 16) & 0xFFu;
    case 0x02u:
        return (d->base >> 8) & 0xFFu;
    case 0x04u:
        return counter_now(t) >> 16;
    case 0x06u:
        return (counter_now(t) >> 8) & 0xFFu;
    case 0x08u:
        return counter_now(t) & 0xFFu;
    case 0x0Au:
        return (uint32_t)d->sync << 8;
    case 0x0Cu:
        return d->base & 0xFFu;
    case 0x60u:
        return (uint32_t)d->st_mode << 8;
    case 0x64u:
        return d->scroll;
    case R_HHC:
        return across_now(t);
    case R_VFC:
        return down_now(t);
    default:
        break;
    }
    return (off >= 0x40u && off < 0x60u) ? d->st_palette[(off - 0x40u) >> 1]
                                         : reg(d, off);
}

/*
 * An ST's program sets one register and has a picture, so this one brings
 * the row's length and the pixel's with it. TOS writes all three, and what
 * it writes is this, but for the two lines a row has on a VGA monitor, which
 * it may be adding to what the chip had done.
 */
static void st_mode(falcon_t *t, uint8_t v)
{
    falcon_video_t *const d = &t->video;
    const bool vga = (reg(d, R_CLOCK) & CLOCK_VGA) != 0u;
    uint32_t pixel;

    d->st_mode = v & 3u;
    d->st = true;
    d->reg[R_WIDTH >> 1] = (d->st_mode >= 2u) ? 40u : 80u;
    if (t->monitor == MONITOR_MONO) {
        pixel = 8u;
    } else if (vga) {
        pixel = (d->st_mode == 0u) ? 5u : (d->st_mode == 1u) ? 9u : 8u;
    } else {
        pixel = (d->st_mode == 0u) ? 0u : (d->st_mode == 1u) ? 4u : 6u;
    }
    d->reg[R_PIXEL >> 1] = (uint16_t)pixel;
}

/* `which` of its bytes are written: 0xFF00, 0x00FF or both. */
static void write_word(falcon_t *t, uint32_t off, uint32_t v, uint32_t which)
{
    falcon_video_t *const d = &t->video;
    const uint8_t high = (uint8_t)(v >> 8);
    const uint32_t low = v & 0xFFu;
    const bool has_high = (which & 0xFF00u) != 0u;
    const bool has_low = (which & 0x00FFu) != 0u;

    if (off >= 0x40u && off < 0x60u) {
        const uint32_t i = (off - 0x40u) >> 1;

        set_st_colour(d, i, (d->st_palette[i] & ~which) | (v & which));
        return;
    }
    switch (off) {
    case 0x00u: /* the two old bytes put the new one back, as on an STE */
        d->base = has_low ? (d->base & 0x00FF00u) | (low << 16) : d->base;
        return;
    case 0x02u:
        d->base = has_low ? (d->base & 0xFF0000u) | (low << 8) : d->base;
        return;
    case 0x0Cu:
        d->base = has_low ? (d->base & 0xFFFF00u) | (low & 0xFCu) : d->base;
        return;
    case 0x04u:
    case 0x06u:
    case 0x08u:
    case R_HHC:
    case R_VFC:
        return;
    case 0x0Au:
        d->sync = has_high ? high & 3u : d->sync;
        return;
    case 0x64u:
        d->scroll = has_low ? (uint8_t)(low & 15u) : d->scroll;
        break;
    case 0x60u:
        if (!has_high) {
            return;
        }
        st_mode(t, high);
        break;
    case R_SHIFT:
        d->st = false;
        d->reg[off >> 1] = (uint16_t)((d->reg[off >> 1] & ~which) | (v & which));
        break;
    default:
        d->reg[off >> 1] = (uint16_t)((d->reg[off >> 1] & ~which) | (v & which));
        break;
    }
    shape_of(t, &d->next);
}

static void up_to_now(falcon_t *t)
{
    while (t->s->at[ST_EV_VIDEO] <= st_now(t->s)) {
        falcon_video_run(t->s, st_now(t->s));
    }
}

/* FF9800: a long word a colour. */
static bool is_palette(uint32_t off)
{
    return off >= 0x1800u && off < 0x1C00u;
}

void falcon_video_read(falcon_t *t, uint32_t off, uint32_t size, uint32_t *out)
{
    const falcon_video_t *const d = &t->video;
    uint32_t v;

    if (is_palette(off)) {
        const uint32_t c = d->palette[(off - 0x1800u) >> 2];

        v = ((off & 2u) != 0u) ? c & 0xFFFFu : c >> 16;
    } else {
        up_to_now(t);
        v = read_word(t, off & 0xFEu);
    }
    *out = (size == 2u) ? v : ((off & 1u) != 0u) ? v & 0xFFu : v >> 8;
}

void falcon_video_write(falcon_t *t, uint32_t off, uint32_t size, uint32_t v)
{
    falcon_video_t *const d = &t->video;
    const uint32_t which = (size == 2u) ? 0xFFFFu : ((off & 1u) != 0u) ? 0xFFu : 0xFF00u;
    const uint32_t word = (which == 0xFF00u) ? (v & 0xFFu) << 8 : v & which;

    up_to_now(t);
    if (is_palette(off)) {
        const uint32_t i = (off - 0x1800u) >> 2;
        const uint32_t shift = ((off & 2u) != 0u) ? 0u : 16u;

        ink(t); /* in the colours that were */
        set_colour(d, i, (d->palette[i] & ~(which << shift)) | (word << shift));
        return;
    }
    if ((off & 0xFEu) >= 0x40u && (off & 0xFEu) < 0x60u) {
        ink(t);
    }
    write_word(t, off & 0xFEu, word, which);
}
