/* SPDX-License-Identifier: Apache-2.0 */
/*
 * st_video.c - the picture: GLUE's counters, the MMU's address counter and
 * the shifter.
 *
 * A line is four events: its start, which is the horizontal blank's
 * interrupt; the picture's start and its end, which timer B counts; and
 * the next line. A line is drawn when its picture ends, with the palette
 * as it is then, so a colour changed between two lines is right and one
 * changed inside a line is not. Which lines have picture in them is asked
 * at the start of each, from the rate the sync register has then: a
 * program that opens the lower border by changing the rate for the length
 * of a branch gets its lines, off the bottom of what is shown.
 */

#include "st.h"

#include <string.h>

enum { LINE_START, PICTURE_ON, PICTURE_OFF };

/*
 * A line and a frame, by rate. The lengths are the published ones; the
 * places in them are not in Atari's specification, and are those demo
 * writers measured and every timing note repeats: the picture's fetches
 * begin 56 cycles into a 50 Hz line, 52 into a 60 Hz one.
 */
typedef struct {
    uint16_t cycles;
    uint16_t lines;
    uint16_t first; /* line with picture in it, and how many */
    uint16_t rows;
    uint16_t on;
    uint16_t off;
    uint16_t close; /* the line that ends it whatever happened */
} timing_t;

static const timing_t k_pal = {512u, 313u, 63u, 200u, 56u, 376u, 310u};
static const timing_t k_ntsc = {508u, 263u, 34u, 200u, 52u, 372u, 260u};
static const timing_t k_mono = {224u, 501u, 34u, 400u, 4u, 164u, 500u};

static const timing_t *timing(const st_t *s)
{
    if ((s->video.mode & 2u) != 0u) {
        return &k_mono;
    }
    return ((s->video.sync & 2u) != 0u) ? &k_pal : &k_ntsc;
}

/* ------------------------------------------------------------------ */
/* The shifter                                                         */
/* ------------------------------------------------------------------ */

#define PICTURE_WIDTH 640u
#define PICTURE_HEIGHT 400u

/* A palette register's colour. Three bits a gun, and on the STE a fourth,
 * the lowest, put above them where an ST has nothing. */
static uint32_t gun(uint32_t v, bool ste)
{
    const uint32_t four = ((v & 7u) << 1) | (ste ? (v >> 3) & 1u : 0u);

    return ste ? four * 17u : (v & 7u) * 255u / 7u;
}

static void set_colour(st_t *s, uint32_t i, uint32_t v)
{
    st_video_t *const d = &s->video;

    d->palette[i] = (uint16_t)(v & (s->ste ? 0x0FFFu : 0x0777u));
    d->rgb[i] = (gun(v >> 8, s->ste) << 16) | (gun(v >> 4, s->ste) << 8) |
                gun(v, s->ste);
}

/* How many bytes a line of picture takes from memory. */
static uint32_t line_bytes(const st_t *s)
{
    return ((s->video.mode & 2u) != 0u) ? 80u : 160u;
}

/* Two rows of the picture in one, where the machine has 200 of them. */
static void draw(st_t *s, uint32_t row)
{
    st_video_t *const d = &s->video;
    emu_fb_t *const fb = s->io.display;
    uint32_t *to;
    uint32_t at = d->counter;

    if (!d->shown || row >= PICTURE_HEIGHT) {
        return;
    }
    to = (uint32_t *)fb->pixels + (size_t)row * PICTURE_WIDTH;

    if ((d->mode & 2u) != 0u) {
        const uint32_t ink = ((d->palette[0] & 1u) != 0u) ? 0u : 0xFFFFFFu;

        for (uint32_t i = 0u; i < 40u; i++, at += 2u) {
            const uint32_t w = ((st_ram16(s, at & 0x3FFFFEu) << 16 |
                                 st_ram16(s, (at + 2u) & 0x3FFFFEu))
                                << d->hscroll) >>
                               16;

            for (uint32_t bit = 16u; bit-- != 0u;) {
                *to++ = (((w >> bit) & 1u) != 0u) ? ink : ink ^ 0xFFFFFFu;
            }
        }
        return;
    }

    {
        const uint32_t planes = (d->mode == 0u) ? 4u : 2u;
        const uint32_t wide = (d->mode == 0u) ? 2u : 1u;
        const uint32_t pixels = PICTURE_WIDTH / wide;
        uint8_t line[PICTURE_WIDTH + 16u];
        const uint8_t *const from = line + d->hscroll;

        /* one group of words more than a line has, for the scroll */
        for (uint32_t x = 0u; x < pixels + 16u; x += 16u) {
            uint64_t hi = 0u;
            uint64_t lo = 0u;

            for (uint32_t p = 0u; p < planes; p++, at += 2u) {
                const uint32_t w = st_ram16(s, at & 0x3FFFFEu);

                hi |= d->spread[w >> 8] << p;
                lo |= d->spread[w & 0xFFu] << p;
            }
            memcpy(&line[x], &hi, 8u);
            memcpy(&line[x + 8u], &lo, 8u);
        }
        if (wide == 2u) {
            uint64_t two[16]; /* a colour twice, in one store */

            for (uint32_t i = 0u; i < 16u; i++) {
                two[i] = (uint64_t)d->rgb[i] << 32 | d->rgb[i];
            }
            for (uint32_t x = 0u; x < pixels; x++) {
                memcpy(to + 2u * x, &two[from[x]], 8u);
            }
        } else {
            for (uint32_t x = 0u; x < pixels; x++) {
                to[x] = d->rgb[from[x]];
            }
        }
        memcpy(to + PICTURE_WIDTH, to, PICTURE_WIDTH * 4u);
    }
}

/* Whether the frame that begins is one to draw. */
static bool to_show(const st_t *s)
{
    const emu_fb_t *const fb = s->io.display;

    return fb != NULL && fb->present != NULL &&
           fb->bytes >= PICTURE_WIDTH * PICTURE_HEIGHT * 4u &&
           (s->io.show_every < 2u || s->video.frames % s->io.show_every == 0u);
}

static void present(st_t *s)
{
    emu_fb_t *const fb = s->io.display;
    emu_fb_frame_t f;

    if (!s->video.shown) {
        return;
    }
    memset(&f, 0, sizeof(f));
    f.pixels = fb->pixels;
    f.width = PICTURE_WIDTH;
    f.height = PICTURE_HEIGHT;
    f.stride = PICTURE_WIDTH * 4u;
    f.format = EMU_FB_FMT_XRGB8888;
    fb->frames++;
    fb->present(fb->ctx, &f);
}

/* ------------------------------------------------------------------ */
/* The counters                                                        */
/* ------------------------------------------------------------------ */

static void line_start(st_t *s, uint64_t when)
{
    st_video_t *const d = &s->video;
    const timing_t *t = timing(s);

    d->line_at = when;
    if (++d->line >= t->lines) {
        d->line = 0u;
        d->rows = false;
        present(s);
        d->frames++;
        d->shown = to_show(s);
        /* The address for the frame to come is read before the interrupt
         * that a program changes it in. */
        d->counter = d->base;
        m68k_set_line(s->cpu, 4u, true);
        st_psg_run(s);
        st_psg_flush(s);
        st_fdc_poll(s);
        st_ikbd_poll(s);
        s->leave = true;
    }
    m68k_set_line(s->cpu, 2u, true);

    if (d->line == t->first) {
        d->rows = true;
    } else if (d->line == (uint32_t)t->first + t->rows || d->line == t->close) {
        d->rows = false;
    }
    d->cycles = t->cycles;
    d->de_on = t->on;
    d->de_off = t->off;
    if (d->rows) {
        d->phase = PICTURE_ON;
        st_at(s, ST_EV_VIDEO, when + t->on);
    } else {
        d->phase = LINE_START;
        st_at(s, ST_EV_VIDEO, when + t->cycles);
    }
}

static void picture_off(st_t *s)
{
    st_video_t *const d = &s->video;
    const timing_t *const t = timing(s);
    const uint32_t row = d->line - t->first;

    draw(s, ((d->mode & 2u) != 0u) ? row : 2u * row);
    d->counter += line_bytes(s);
    if (s->ste) {
        d->counter += 2u * d->line_offset;
        if (d->hscroll != 0u && d->prefetch) {
            d->counter += (d->mode == 0u) ? 8u : (d->mode == 1u) ? 4u : 2u;
        }
    }
    d->counter &= 0x3FFFFEu;
}

void st_video_event(st_t *s, uint64_t when)
{
    st_video_t *const d = &s->video;

    switch (d->phase) {
    case PICTURE_ON:
        d->phase = PICTURE_OFF;
        st_at(s, ST_EV_VIDEO, d->line_at + d->de_off);
        mc68901_set_tbi(&s->mfp, true);
        break;
    case PICTURE_OFF:
        picture_off(s);
        d->phase = LINE_START;
        st_at(s, ST_EV_VIDEO, d->line_at + d->cycles);
        mc68901_set_tbi(&s->mfp, false);
        break;
    default:
        line_start(s, when);
        break;
    }
}

/* When the lines to come start, from the one that is on. */
static uint64_t line_start_at(const st_video_t *d, const timing_t *t,
                              uint32_t line)
{
    return d->line_at + d->cycles +
           (uint64_t)(line - d->line - 1u) * t->cycles;
}

/*
 * The nth end of a line's picture from here, or start, if the frame has as
 * many; the frame's end, if not. The registers are as they will be: a
 * write to one makes up what is late first and asks again.
 */
static uint64_t nth_edge(const st_video_t *d, const timing_t *t, uint32_t n,
                         bool off, uint64_t frame)
{
    const uint32_t stop[3] = {(uint32_t)t->first + t->rows, t->close, t->lines};
    uint32_t line = d->line + 1u;
    uint32_t end = t->lines;

    if (d->rows) {
        if (d->phase == PICTURE_ON || (off && d->phase == PICTURE_OFF)) {
            if (--n == 0u) {
                return d->line_at + (off ? d->de_off : d->de_on);
            }
        }
    } else if (t->first >= line) {
        line = t->first;
    } else {
        return frame;
    }
    for (uint32_t i = 0u; i < 3u; i++) {
        /* what ends the picture is asked on each line after its first */
        if (stop[i] < end && stop[i] >= line + (d->rows ? 0u : 1u)) {
            end = stop[i];
        }
    }
    line += n - 1u;
    if (n > t->lines || line >= end) {
        return frame;
    }
    return line_start_at(d, t, line) + (off ? t->off : t->on);
}

uint64_t st_video_due(const st_t *s)
{
    const st_video_t *const d = &s->video;
    const timing_t *const t = timing(s);
    const uint64_t frame =
        line_start_at(d, t, (d->line + 1u < t->lines) ? t->lines : d->line + 1u);
    uint64_t due = frame;
    uint32_t nth;
    const mc68901_edge_t edge = mc68901_tbi_wants(&s->mfp, &nth);

    if ((s->cpu->sr_sys & M68K_SR_I) < (2u << M68K_SR_I_SHIFT)) {
        due = d->line_at + d->cycles; /* level 2, at the next line's start */
    }
    if (d->shown && d->rows && d->phase != LINE_START &&
        (edge == MC68901_EDGE_NONE || edge == MC68901_EDGE_FALL)) {
        return d->line_at + d->de_off; /* nothing is before this line's end */
    }
    if (d->shown || edge == MC68901_EDGE_FALL || edge == MC68901_EDGE_EITHER) {
        const uint64_t at =
            nth_edge(d, t, d->shown ? 1u : nth, true, frame);

        due = (at < due) ? at : due;
    }
    if (edge == MC68901_EDGE_RISE || edge == MC68901_EDGE_EITHER) {
        const uint64_t at = nth_edge(d, t, nth, false, frame);

        due = (at < due) ? at : due;
    }
    return due;
}

/* Where the next fetch is: the line's address, and as far into it as the
 * beam. Two bytes are fetched in four cycles, whatever the mode. */
static uint32_t counter_now(const st_t *s)
{
    const st_video_t *const d = &s->video;
    const uint64_t in = st_now(s) - d->line_at;

    if (d->phase != PICTURE_OFF || in <= d->de_on) {
        return d->counter;
    }
    return (d->counter + (((uint32_t)in - d->de_on) / 4u) * 2u) & 0x3FFFFEu;
}

void st_video_init(st_t *s)
{
    st_video_t *const d = &s->video;

    memset(d, 0, sizeof(*d));
    for (uint32_t b = 0u; b < 256u; b++) {
        uint8_t bit[8]; /* the left one first; a plane's shift stays inside */

        for (uint32_t i = 0u; i < 8u; i++) {
            bit[i] = (uint8_t)((b >> (7u - i)) & 1u);
        }
        memcpy(&d->spread[b], bit, 8u);
    }
    for (uint32_t i = 0u; i < 16u; i++) {
        set_colour(s, i, 0u);
    }
    d->line_at = st_now(s);
    d->cycles = k_ntsc.cycles;
    d->phase = LINE_START;
    d->shown = to_show(s);
    st_at(s, ST_EV_VIDEO, st_now(s) + d->cycles);
}

/* The RESET line: colours are not touched, and the beam goes on. */
void st_video_reset(st_t *s)
{
    st_video_t *const d = &s->video;

    d->base = 0u;
    d->sync = 0u;
    d->mode = 0u;
    d->line_offset = 0u;
    d->hscroll = 0u;
}

/* ------------------------------------------------------------------ */
/* Registers, from FF8200                                              */
/* ------------------------------------------------------------------ */

static uint8_t read_byte(const st_t *s, uint32_t reg)
{
    const st_video_t *const d = &s->video;

    switch (reg) {
    case 0x01u:
        return (uint8_t)(d->base >> 16);
    case 0x03u:
        return (uint8_t)(d->base >> 8);
    case 0x05u:
        return (uint8_t)(counter_now(s) >> 16);
    case 0x07u:
        return (uint8_t)(counter_now(s) >> 8);
    case 0x09u:
        return (uint8_t)counter_now(s);
    case 0x0Au:
        return d->sync;
    case 0x0Du:
        return s->ste ? (uint8_t)d->base : 0xFFu;
    case 0x0Fu:
        return s->ste ? d->line_offset : 0xFFu;
    case 0x60u:
        return d->mode;
    case 0x64u:
    case 0x65u:
        return s->ste ? d->hscroll : 0xFFu;
    default:
        break;
    }
    if (reg >= 0x40u && reg < 0x60u) {
        const uint32_t v = d->palette[(reg - 0x40u) >> 1];

        return (uint8_t)((reg & 1u) != 0u ? v : v >> 8);
    }
    return 0xFFu;
}

static void write_byte(st_t *s, uint32_t reg, uint8_t v)
{
    st_video_t *const d = &s->video;

    switch (reg) {
    /* On the STE a write of the high or middle byte clears the low one,
     * so a program that knows of two registers gets what it asked for. */
    case 0x01u:
        d->base = (d->base & 0x00FF00u) | ((uint32_t)(v & 0x3Fu) << 16);
        break;
    case 0x03u:
        d->base = (d->base & 0xFF0000u) | ((uint32_t)v << 8);
        break;
    case 0x05u:
        if (s->ste) {
            d->counter =
                (d->counter & 0x00FFFFu) | ((uint32_t)(v & 0x3Fu) << 16);
        }
        break;
    case 0x07u:
        if (s->ste) {
            d->counter = (d->counter & 0xFF00FFu) | ((uint32_t)v << 8);
        }
        break;
    case 0x09u:
        if (s->ste) {
            d->counter = (d->counter & 0xFFFF00u) | (v & 0xFEu);
        }
        break;
    case 0x0Au:
        d->sync = v & 3u;
        break;
    case 0x0Du:
        if (s->ste) {
            d->base = (d->base & 0xFFFF00u) | (v & 0xFEu);
        }
        break;
    case 0x0Fu:
        if (s->ste) {
            d->line_offset = v;
        }
        break;
    case 0x60u:
        d->mode = v & 3u;
        break;
    case 0x64u:
    case 0x65u:
        if (s->ste) {
            d->hscroll = v & 15u;
            d->prefetch = reg == 0x65u;
        }
        break;
    default:
        if (reg >= 0x40u && reg < 0x60u) {
            const uint32_t i = (reg - 0x40u) >> 1;
            const uint32_t was = d->palette[i];

            set_colour(s, i,
                       (reg & 1u) != 0u ? (was & 0xFF00u) | v
                                        : (was & 0x00FFu) | ((uint32_t)v << 8));
        }
        break;
    }
}

/* The Shifter has five address lines and is selected for all they reach,
 * registers behind them or not: a game asks which machine it is on by
 * writing the STE's fine scroll and reading it back, and on an ST that is
 * no bus error but a wrong answer (Gods, $1E3C4). */
static bool answers(uint32_t reg)
{
    return reg < 0x10u || (reg >= 0x40u && reg < 0x80u);
}

bool st_video_read(st_t *s, uint32_t reg, uint32_t size, uint32_t *out)
{
    if (!answers(reg)) {
        return false;
    }
    *out = read_byte(s, reg);
    if (size == 2u) {
        *out = (*out << 8) | read_byte(s, reg + 1u);
    }
    return true;
}

bool st_video_write(st_t *s, uint32_t reg, uint32_t size, uint32_t v)
{
    if (!answers(reg)) {
        return false;
    }
    if (size == 2u) {
        if (reg >= 0x40u && reg < 0x60u) {
            set_colour(s, (reg - 0x40u) >> 1, v); /* one colour, not two */
            return true;
        }
        write_byte(s, reg, (uint8_t)(v >> 8));
        reg++;
    }
    write_byte(s, reg, (uint8_t)v);
    return true;
}
