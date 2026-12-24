/* SPDX-License-Identifier: Apache-2.0 */
/*
 * st_video.c - the picture: GLUE's counters, the MMU's address counter and
 * the shifter.
 *
 * GLUE looks at the rate at a few places in a line and does what that rate
 * has there: the picture's start, its end, the line's end; and, near a
 * line's end, whether the next has picture in it. A program that has
 * another rate for as long as one of those takes is not seen by it, and the
 * picture goes on into the border: so nothing here is decided before its
 * place is reached, and a write of the two registers that say the rate
 * makes up what is late first.
 *
 * The picture is drawn behind the beam. Its words are taken from memory
 * when they have been fetched, at the picture's end or when a colour
 * changes, and coloured up to where the beam was at each write to the
 * palette. What is left of a line is coloured at its end, which costs the
 * processor no stop: any write makes that up too.
 *
 * Where the places are is not in Atari's specification. They are those of
 * Alien's "Overscan Techniques" (Alive 9 and 11, from ST Magazine), in half
 * microseconds there and in cycles here, and those a published routine that
 * runs on both machines is timed by: Zerkman's MPP viewer, whose converter
 * has the pixel each of its writes changes.
 */

#include "st.h"

#include <string.h>

/* The picture's part of a line. */
enum { DE_AHEAD, DE_ON, DE_OVER };

/* What a place does. */
enum { TURN_ON, TURN_OFF, LINE_END };

#define NOWHERE 0xFFFFu

/* A line and a frame, by rate. */
typedef struct {
    uint16_t cycles;
    uint16_t lines;
    uint16_t first; /* line with picture in it, and how many */
    uint16_t rows;
    uint16_t on;
    uint16_t off;
    uint16_t shut; /* the picture's end if that was not seen   */
    uint16_t look; /* where the next line's rows are asked     */
    uint16_t close; /* the line that ends them whatever happened */
} timing_t;

static const timing_t k_pal = {512u, 313u, 63u,  200u, 56u,
                               376u, 464u, 500u, 310u};
static const timing_t k_ntsc = {508u, 263u, 34u,  200u, 52u,
                                372u, 460u, 500u, 260u};
static const timing_t k_mono = {224u, 501u, 34u,  400u, 4u,
                                164u, 464u, 212u, 500u};

/* A bus cycle that writes a colour changes the pixel that is this many
 * before it, counted from the picture's start; so four routines have it. */
#define SHOWN_AFTER 23u
/* And one that writes the resolution, a bus cycle later: that is the least
 * for which the one of them that opens the right border, and writes it
 * there, has the picture its author gives it up to the last pixel. */
#define MODE_AFTER 19u

/* What a monitor shows: from where a picture with no left border starts,
 * in every line the lower border can be opened for. */
#define BORDERS_LEFT 4u
#define BORDERS_WIDE 416u
#define BORDERS_ABOVE 29u
#define BORDERS_HIGH 276u

static bool high(const st_video_t *d)
{
    return (d->mode & 2u) != 0u;
}

static const timing_t *timing(const st_video_t *d)
{
    return high(d) ? &k_mono : ((d->sync & 2u) != 0u) ? &k_pal : &k_ntsc;
}

/* ------------------------------------------------------------------ */
/* The shifter                                                         */
/* ------------------------------------------------------------------ */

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

/* The host's pixels in a cycle, and in the picture's line. */
static uint32_t zoom(const st_video_t *d)
{
    return d->mono ? 4u : 2u;
}

static uint32_t *row_of(const st_t *s, uint32_t line)
{
    const st_video_t *const d = &s->video;
    const uint32_t width = (d->right - d->left) * zoom(d);

    return (uint32_t *)s->io.display->pixels +
           (size_t)(line - d->top) * (d->mono ? 1u : 2u) * width;
}

/* The line's words, as far as they have been fetched at `place`; and the
 * group after, which the scrolling looks into. */
static void fetch(st_t *s, uint32_t place)
{
    st_video_t *const d = &s->video;
    uint32_t from = d->fetched;
    uint32_t to;

    if (!d->seen || d->de == DE_AHEAD || place <= d->de_on) {
        return;
    }
    d->fetched = ((place < d->de_off ? place : d->de_off) - d->de_on) / 4u * 2u;
    to = d->fetched + 8u;
    if (d->counter + to <= s->ram_size) {
        memcpy(d->words + from, s->ram + d->counter + from, to - from);
        return;
    }
    for (; from < to; from += 2u) {
        const uint32_t w = st_ram16(s, (d->counter + from) & 0x3FFFFEu);

        d->words[from] = (uint8_t)(w >> 8);
        d->words[from + 1u] = (uint8_t)w;
    }
}

/* Its pixels, from the cycle `a` of the picture up to `b`. */
static void ink_high(const st_video_t *d, uint32_t *to, uint32_t a, uint32_t b)
{
    const uint32_t ink = ((d->palette[0] & 1u) != 0u) ? 0u : 0xFFFFFFu;

    for (uint32_t x = 4u * a + d->scroll; x < 4u * b + d->scroll; x++) {
        const bool set = ((d->words[x >> 3] >> (~x & 7u)) & 1u) != 0u;

        *to++ = set ? ink : ink ^ 0xFFFFFFu;
    }
}

/* Sixteen pixels' colours by number, the left one first. */
static void numbers(const st_video_t *d, uint32_t x, uint32_t planes,
                    uint8_t *to)
{
    const uint8_t *const w = d->words + (x >> 4) * 2u * planes;
    uint64_t hi = 0u;
    uint64_t lo = 0u;

    for (uint32_t p = 0u; p < planes; p++) {
        hi |= d->spread[w[2u * p]] << p;
        lo |= d->spread[w[2u * p + 1u]] << p;
    }
    memcpy(to, &hi, 8u);
    memcpy(to + 8u, &lo, 8u);
}

static void ink_low(const st_video_t *d, uint32_t *to, uint32_t a, uint32_t b)
{
    const uint32_t end = b + d->scroll;
    uint32_t x = a + d->scroll;
    uint8_t n[16];
    uint64_t two[16]; /* a colour twice, in one store */

    for (uint32_t i = 0u; i < 16u; i++) {
        two[i] = (uint64_t)d->rgb[i] << 32 | d->rgb[i];
    }
    while (x < end) {
        numbers(d, x, 4u, n);
        if ((x & 15u) == 0u && end - x >= 16u) { /* nearly all of them */
            for (uint32_t i = 0u; i < 16u; i++) {
                memcpy(to + 2u * i, &two[n[i]], 8u);
            }
            to += 32u;
            x += 16u;
            continue;
        }
        do {
            memcpy(to, &two[n[x & 15u]], 8u);
            to += 2u;
        } while ((++x & 15u) != 0u && x < end);
    }
}

static void ink_medium(const st_video_t *d, uint32_t *to, uint32_t a,
                       uint32_t b)
{
    const uint32_t end = 2u * b + d->scroll;
    uint8_t n[16];

    for (uint32_t x = 2u * a + d->scroll; x < end;) {
        numbers(d, x, 2u, n);
        do {
            *to++ = d->rgb[n[x & 15u]];
        } while ((++x & 15u) != 0u && x < end);
    }
}

static uint32_t *plain(uint32_t *to, uint32_t n, uint32_t colour)
{
    while (n-- != 0u) {
        *to++ = colour;
    }
    return to;
}

/* The line's colours, up to the cycle `to` of it. */
static void colour(st_t *s, uint32_t to)
{
    st_video_t *const d = &s->video;
    const uint32_t wide = zoom(d);
    const uint32_t on = (d->de == DE_AHEAD) ? NOWHERE : d->de_on;
    uint32_t at = d->coloured;
    uint32_t *out;

    to = (to < d->right) ? to : d->right;
    if (!d->seen || to <= at) {
        return;
    }
    d->coloured = to;
    out = row_of(s, d->line) + (at - d->left) * wide;
    if (high(d) != d->mono) {
        /* the wrong monitor's: it has no signal */
        (void)plain(out, (to - at) * wide, 0u);
        return;
    }
    if (at < on) {
        const uint32_t n = ((to < on) ? to : on) - at;

        out = plain(out, n * wide, d->mono ? 0u : d->rgb[0]);
        at += n;
    }
    if (at < to && at < d->de_off) {
        const uint32_t end = (to < d->de_off) ? to : d->de_off;

        if (d->mono) {
            ink_high(d, out, at - on, end - on);
        } else if (d->mode == 0u) {
            ink_low(d, out, at - on, end - on);
        } else {
            ink_medium(d, out, at - on, end - on);
        }
        out += (end - at) * wide;
        at = end;
    }
    (void)plain(out, (to - at) * wide, d->mono ? 0u : d->rgb[0]);
}

/* What the frame that begins will be shown as, if it is one to show. */
static void look_at(st_t *s)
{
    st_video_t *const d = &s->video;
    const emu_fb_t *const fb = s->io.display;
    const timing_t *const t = timing(d);
    const uint32_t each = (s->io.show_every != 0u) ? s->io.show_every : 1u;

    d->mono = high(d);
    d->top = t->first;
    d->bottom = (uint32_t)t->first + t->rows;
    d->left = t->on;
    d->right = t->off;
    if (s->borders && !d->mono) {
        d->top = k_ntsc.first - ((t == &k_pal) ? 0u : BORDERS_ABOVE);
        d->bottom = d->top + BORDERS_HIGH;
        d->left = BORDERS_LEFT;
        d->right = BORDERS_LEFT + BORDERS_WIDE;
    }
    d->shown = fb != NULL && fb->present != NULL && d->frames % each == 0u &&
               fb->bytes >= (d->bottom - d->top) * (d->right - d->left) * 16u;
}

static void present(st_t *s)
{
    st_video_t *const d = &s->video;
    emu_fb_t *const fb = s->io.display;
    emu_fb_frame_t f;

    if (!d->shown) {
        return;
    }
    memset(&f, 0, sizeof(f));
    f.pixels = fb->pixels;
    f.width = (d->right - d->left) * zoom(d);
    f.height = (d->bottom - d->top) * (d->mono ? 1u : 2u);
    f.stride = f.width * 4u;
    f.format = EMU_FB_FMT_XRGB8888;
    /* a frame that ended before the picture did */
    if (d->line <= d->bottom) {
        const uint32_t from = (d->line > d->top) ? d->line : d->top;

        (void)plain(row_of(s, from),
                    (uint32_t)(row_of(s, d->bottom) - row_of(s, from)), 0u);
    }
    fb->frames++;
    fb->present(fb->ctx, &f);
}

/* ------------------------------------------------------------------ */
/* GLUE                                                                */
/* ------------------------------------------------------------------ */

/*
 * What it looks at without doing anything there: this is made up on the way
 * to any later place. The rate halfway through a line's border says how long
 * the frame is, if it is still that at the line's end: the 60 Hz that opens
 * the lower border comes just before line 263, which is a frame of 60 Hz,
 * and does not end this one.
 */
static void pass(st_video_t *d, uint32_t place)
{
    const timing_t *const t = timing(d);

    if (d->place < k_pal.on && place >= k_pal.on) {
        d->sixty = t == &k_ntsc;
    }
    if (d->place < t->look && place >= t->look) {
        const uint32_t next = d->line + 1u;

        d->next = next == t->first ||
                  (d->rows && next != (uint32_t)t->first + t->rows &&
                   next != t->close);
    }
    d->place = place;
}

/* The next place it does something at, as the registers are. */
static uint32_t next_place(const st_video_t *d, uint32_t *what)
{
    const timing_t *const t = timing(d);

    if (d->de == DE_AHEAD && d->place < t->on) {
        *what = TURN_ON;
        return t->on;
    }
    if (d->de == DE_ON &&
        !(high(d) && d->place >= t->off && d->place < t->cycles)) {
        /* The last of these ends it at 60 Hz too: the 60 Hz that opens the
         * lower border is there from before 460 to after 464, and Zerkman's
         * routine has 230 bytes in that line as in the others. */
        const uint32_t off = (d->place < t->off)    ? t->off
                             : (d->place < t->shut) ? t->shut
                                                    : k_pal.shut;

        if (d->place < off) {
            *what = TURN_OFF;
            return off;
        }
    }
    *what = LINE_END;
    return (d->place < t->cycles) ? t->cycles : k_pal.cycles;
}

static void wait_for_next(st_t *s)
{
    st_video_t *const d = &s->video;

    st_at(s, ST_EV_VIDEO, d->line_at + next_place(d, &d->what));
}

static void picture_off(st_t *s, uint32_t place)
{
    st_video_t *const d = &s->video;

    d->de_off = (uint16_t)place;
    fetch(s, place);
    d->de = DE_OVER;
    d->counter += (place - d->de_on) / 4u * 2u;
    if (s->ste) {
        d->counter += 2u * d->line_offset;
        if (d->scroll != 0u && d->prefetch) {
            d->counter += (d->mode == 0u) ? 8u : (d->mode == 1u) ? 4u : 2u;
        }
    }
    d->counter &= 0x3FFFFEu;
    mc68901_set_tbi(&s->mfp, false);
}

static void frame_end(st_t *s)
{
    st_video_t *const d = &s->video;

    present(s);
    d->line = 0u;
    d->rows = d->next = false;
    d->frames++;
    look_at(s);
    /* The address for the frame to come is read before the interrupt that
     * a program changes it in. */
    d->counter = d->base;
    m68k_set_line(s->cpu, 4u, true);
    st_psg_run(s);
    st_psg_flush(s);
    st_fdc_poll(s);
    st_ikbd_poll(s);
    s->leave = true;
}

static void line_end(st_t *s, uint64_t when)
{
    st_video_t *const d = &s->video;
    const timing_t *const t = timing(d);

    if (d->de == DE_ON) {
        picture_off(s, d->place);
    }
    if (d->seen) {
        colour(s, d->right);
        if (!d->mono) {
            const uint32_t width = (d->right - d->left) * 2u;
            uint32_t *const row = row_of(s, d->line);

            memcpy(row + width, row, width * 4u);
        }
    }
    d->line_at = when;
    d->line++;
    d->rows = d->next; /* or as they were, if nobody asked */
    if (d->line >= ((t == &k_ntsc && !d->sixty) ? k_pal.lines : t->lines)) {
        frame_end(s);
    }
    m68k_set_line(s->cpu, 2u, true);

    d->place = 0u;
    d->de = d->rows ? DE_AHEAD : DE_OVER;
    d->de_on = NOWHERE;
    d->de_off = NOWHERE;
    d->fetched = 0u;
    d->coloured = d->left;
    d->seen = d->shown && d->line >= d->top && d->line < d->bottom;
}

static void picture_on(st_t *s, uint32_t place)
{
    st_video_t *const d = &s->video;

    d->de = DE_ON;
    d->de_on = (uint16_t)place;
    d->scroll = d->hscroll;
    mc68901_set_tbi(&s->mfp, true);
}

static void event(st_t *s, uint64_t when)
{
    st_video_t *const d = &s->video;

    pass(d, (uint32_t)(when - d->line_at));
    switch (d->what) {
    case TURN_ON:
        picture_on(s, d->place);
        break;
    case TURN_OFF:
        picture_off(s, d->place);
        break;
    default:
        line_end(s, when);
        break;
    }
}

/*
 * What the beam does up to `until`, or to where it moves something else: a
 * line that timer B counted to its end. Of a line that is all behind it,
 * as most are when nobody looks, no place is searched for.
 */
void st_video_run(st_t *s, uint64_t until)
{
    st_video_t *const d = &s->video;
    const bool known = s->others_known;

    s->others_known = true;
    do {
        const timing_t *const t = timing(d);

        if (d->place == 0u && d->line_at + t->cycles <= until) {
            if (d->de == DE_AHEAD) {
                picture_on(s, t->on);
                picture_off(s, t->off);
            }
            pass(d, t->cycles);
            line_end(s, d->line_at + t->cycles);
        } else {
            event(s, s->at[ST_EV_VIDEO]);
        }
        s->at[ST_EV_VIDEO] = d->line_at + next_place(d, &d->what);
    } while (s->at[ST_EV_VIDEO] <= until && s->others_known);
    s->others_known = s->others_known && known;
    if (s->at[ST_EV_VIDEO] < s->cpu->deadline) {
        s->cpu->deadline = s->at[ST_EV_VIDEO];
    }
}

/* ------------------------------------------------------------------ */
/* When it will                                                        */
/* ------------------------------------------------------------------ */

/* The rest of this line, if nobody writes a register. */
typedef struct {
    uint32_t on;
    uint32_t off;
    uint32_t end;
} rest_t;

/* One in which the rate has changed. */
static EMU_NOINLINE rest_t rest_searched(const st_video_t *d)
{
    st_video_t next;
    rest_t r = {NOWHERE, NOWHERE, NOWHERE};

    next.sync = d->sync;
    next.mode = d->mode;
    next.de = d->de;
    next.place = d->place;
    while (r.end == NOWHERE) {
        uint32_t what;

        next.place = next_place(&next, &what);
        if (what == TURN_ON) {
            r.on = next.place;
            next.de = DE_ON;
        } else if (what == TURN_OFF) {
            r.off = next.place;
            next.de = DE_OVER;
        } else {
            r.end = next.place;
            if (next.de == DE_ON) {
                r.off = r.end; /* the picture's too, with no other seen */
            }
        }
    }
    return r;
}

static EMU_ALWAYS_INLINE rest_t rest_of_line(const st_video_t *d,
                                             const timing_t *t)
{
    rest_t r = {NOWHERE, NOWHERE, t->cycles};

    if (d->de == DE_OVER && d->place < t->cycles) {
        return r;
    }
    r.off = t->off;
    if (d->de == DE_ON && d->place < t->off) {
        return r;
    }
    r.on = t->on;
    if (d->de == DE_AHEAD && d->place < t->on) {
        return r;
    }
    return rest_searched(d);
}

/* The first line whose rows are not known yet, and when it starts. */
typedef struct {
    uint32_t line;
    uint64_t at;
    bool rows; /* the line's before it */
} known_t;

static known_t known(const st_video_t *d, const timing_t *t, uint32_t end)
{
    known_t k = {d->line + 1u, d->line_at + end, d->rows};

    if (d->place >= t->look) { /* nobody will ask again in this one */
        k.line++;
        k.at += t->cycles;
        k.rows = d->next;
    }
    return k;
}

/*
 * The nth end of a line's picture from here, or start, if the frame has as
 * many; the frame's end, if not. The registers are as they will be: a
 * write to one makes up what is late first and asks again.
 */
static uint64_t nth_edge(const st_video_t *d, const timing_t *t,
                         const rest_t *r, uint32_t n, bool off, uint64_t frame)
{
    const uint32_t stop[3] = {(uint32_t)t->first + t->rows, t->close, t->lines};
    const known_t k = known(d, t, r->end);
    const uint32_t mine = off ? r->off : r->on;
    uint32_t line = k.line;
    uint32_t end = t->lines;

    if (mine != NOWHERE && --n == 0u) {
        return d->line_at + mine;
    }
    if (k.line == d->line + 2u && d->next && --n == 0u) {
        return k.at - t->cycles + (off ? t->off : t->on);
    }
    if (!k.rows) {
        if (t->first < line) {
            return frame;
        }
        line = t->first;
    }
    for (uint32_t i = 0u; i < 3u; i++) {
        if (stop[i] < end && stop[i] >= line) {
            end = stop[i];
        }
    }
    if (n > t->lines || line + n - 1u >= end) {
        return frame;
    }
    return k.at + (uint64_t)(line + n - 1u - k.line) * t->cycles +
           (off ? t->off : t->on);
}

uint64_t st_video_due(const st_t *s)
{
    const st_video_t *const d = &s->video;
    const timing_t *const t = timing(d);
    const rest_t r = rest_of_line(d, t);
    /* or a line before it: `sixty` is not asked */
    const uint64_t frame =
        d->line_at + r.end +
        (uint64_t)((d->line + 1u < t->lines) ? t->lines - d->line - 1u : 0u) *
            t->cycles;
    uint64_t due = frame;
    uint32_t nth;
    const mc68901_edge_t edge = mc68901_tbi_wants(&s->mfp, &nth);

    if ((s->cpu->sr_sys & M68K_SR_I) < (2u << M68K_SR_I_SHIFT)) {
        due = d->line_at + r.end; /* level 2, at the next line's start */
    }
    if (d->shown && r.off != NOWHERE &&
        (edge == MC68901_EDGE_NONE || edge == MC68901_EDGE_FALL)) {
        return d->line_at + r.off; /* nothing is before this line's end */
    }
    if (d->shown || edge == MC68901_EDGE_FALL || edge == MC68901_EDGE_EITHER) {
        const uint64_t at =
            nth_edge(d, t, &r, d->shown ? 1u : nth, true, frame);

        due = (at < due) ? at : due;
    }
    if (edge == MC68901_EDGE_RISE || edge == MC68901_EDGE_EITHER) {
        const uint64_t at = nth_edge(d, t, &r, nth, false, frame);

        due = (at < due) ? at : due;
    }
    return due;
}

/* ------------------------------------------------------------------ */
/* Somebody looks                                                      */
/* ------------------------------------------------------------------ */

/* Where the beam is at a bus cycle that starts at `when`, with everything
 * up to there done. What a write says is so from the next place on. */
static uint32_t beam(st_t *s, uint64_t when)
{
    st_video_t *const d = &s->video;

    while (s->at[ST_EV_VIDEO] <= when) {
        st_video_run(s, when);
    }
    pass(d, (uint32_t)(when - d->line_at));
    return d->place;
}

/* Where the next fetch is: the line's address, and as far into it as the
 * beam. Two bytes are fetched in four cycles, whatever the mode. */
static uint32_t in_line(const st_video_t *d)
{
    return (d->de == DE_ON) ? (d->place - d->de_on) / 4u * 2u : 0u;
}

static uint32_t counter_now(const st_video_t *d)
{
    return (d->counter + in_line(d)) & 0x3FFFFEu;
}

/* A byte of the counter, which an STE's can be told. */
static void set_counter(st_t *s, uint32_t shift, uint32_t v)
{
    st_video_t *const d = &s->video;
    const uint32_t now = (counter_now(d) & ~(0xFFu << shift)) | (v << shift);

    fetch(s, d->place);
    d->counter = now - in_line(d);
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
    d->de = DE_OVER;
    d->de_on = NOWHERE;
    d->de_off = NOWHERE;
    look_at(s);
    wait_for_next(s);
}

/* The RESET line: colours are not touched, and the beam goes on. */
void st_video_reset(st_t *s)
{
    st_video_t *const d = &s->video;
    const uint32_t place = beam(s, st_now(s));

    fetch(s, place);
    colour(s, (place > MODE_AFTER) ? place - MODE_AFTER : 0u);
    d->base = 0u;
    d->sync = 0u;
    d->mode = 0u;
    d->line_offset = 0u;
    d->hscroll = 0u;
    wait_for_next(s);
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
        return (uint8_t)(counter_now(d) >> 16);
    case 0x07u:
        return (uint8_t)(counter_now(d) >> 8);
    case 0x09u:
        return (uint8_t)counter_now(d);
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
            set_counter(s, 16u, v & 0x3Fu);
        }
        break;
    case 0x07u:
        if (s->ste) {
            set_counter(s, 8u, v);
        }
        break;
    case 0x09u:
        if (s->ste) {
            set_counter(s, 0u, v & 0xFEu);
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
    if (reg < 0x0Au) { /* nothing else moves by itself */
        (void)beam(s, st_bus_time(s, false));
    }
    *out = read_byte(s, reg);
    if (size == 2u) {
        *out = (*out << 8) | read_byte(s, reg + 1u);
    }
    return true;
}

bool st_video_write(st_t *s, uint32_t reg, uint32_t size, uint32_t v)
{
    st_video_t *const d = &s->video;
    const uint32_t rate = ((uint32_t)d->sync << 8) | d->mode;
    uint32_t place;

    if (!answers(reg)) {
        return false;
    }
    if (size == 2u && reg >= 0x40u && reg < 0x60u && !d->shown) {
        set_colour(s, (reg - 0x40u) >> 1, v); /* that nobody will see change */
        return true;
    }
    place = beam(s, st_bus_time(s, true));
    if (reg >= 0x40u && reg <= 0x60u) {
        const uint32_t after = (reg == 0x60u) ? MODE_AFTER : SHOWN_AFTER;

        fetch(s, place);
        colour(s, (place > after) ? place - after : 0u);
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
    if ((((uint32_t)d->sync << 8) | d->mode) != rate) {
        wait_for_next(s);
    }
    return true;
}
