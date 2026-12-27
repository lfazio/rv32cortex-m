/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_falconvideo.c - the Falcon's picture: what the VIDEL shows for each
 * mode that TOS 4.04 has, when, and what it does between them.
 *
 * What a mode is to look like is worked out here from its number, as
 * VsetMode documents it: its colours, 40 columns or 80, a VGA monitor's or
 * a television's, half as large again or not, an ST's, and lines twice or in
 * two fields. The registers are TOS's (falcon_modes.h). A line's length is
 * what a monitor of that kind has.
 */

#include "falcon_fixture.h"
#include "falcon_modes.h"

#define COLOURS 0xFF9800u
#define ST_COLOURS 0xFF8240u

#define VGA_CLOCK 25175000ull
#define TV_CLOCK (4ull * ST_HZ) /* a choice: 32 MHz, the ST's times four */

/* A picture, as somebody sees it who knows nothing of registers. */
typedef struct {
    uint32_t wide; /* pixels, and rows */
    uint32_t high;
    uint32_t planes; /* 16: a word is a colour */
    bool st; /* in the ST's colours */
    bool fields; /* a row in one field, the next in the other */
    uint32_t to_wide; /* the platform's */
    uint32_t to_high;

    uint32_t base;
    uint32_t step; /* bytes from a row to the next */
    uint32_t skip; /* pixels left out before the first */
    uint32_t bank;

    /* the time */
    bool vga;
    uint32_t clocks; /* a line */
    uint32_t lines2; /* two fields */
} picture_t;

static uint32_t reg_of(const tos_mode_t *m, uint32_t off)
{
    for (uint32_t i = 0u; i < TOS_REGS; i++) {
        if (k_tos_reg[i] == off) {
            return m->reg[i];
        }
    }
    CHECK(!"a register TOS writes");
    return 0u;
}

static picture_t mode_says(const tos_mode_t *m)
{
    const uint32_t depth = m->mode & 7u;
    const bool twice = (m->mode & 0x100u) != 0u;
    const bool st = (m->mode & 0x80u) != 0u;
    const bool large = (m->mode & 0x40u) != 0u;
    const bool pal = (m->mode & 0x20u) != 0u;
    picture_t p;

    memset(&p, 0, sizeof(p));
    p.planes = 1u << depth;
    p.wide = ((m->mode & 8u) != 0u) ? 640u : 320u;
    p.to_wide = 640u;
    if (large) {
        p.wide += p.wide / 5u;
        p.to_wide = 768u;
    }
    p.step = p.wide * p.planes / 8u;
    if (m->monitor == MONITOR_VGA) {
        p.to_high = st ? 400u : 480u;
        p.high = twice ? p.to_high / 2u : p.to_high;
        p.vga = true;
        p.clocks = 800u; /* VGA's own */
        p.lines2 = 2u * 525u;
    } else if (m->monitor == MONITOR_MONO) {
        p.to_high = p.high = 400u;
        p.clocks = 896u;
        p.lines2 = 2u * 501u;
    } else {
        p.to_high = large ? 480u : 400u;
        p.high = twice ? p.to_high : p.to_high / 2u;
        p.fields = twice;
        /* 15.7 kHz; TOS has one mode with a line that is a pixel longer */
        p.clocks = (reg_of(m, 0x82u) == 0x1FFu) ? 2052u : 2048u;
        p.lines2 = pal ? 625u : 525u;
        p.lines2 += twice ? 0u : 1u;
    }
    /* the ST's own modes, and any of four colours, are the ST's shifter's */
    p.st = depth == 1u || (st && depth == 2u) || m->monitor == MONITOR_MONO;
    CHECK_EQ(p.step * p.high, m->bytes);
    return p;
}

/* As TOS does, and the one that says which of the two shifters it is, last. */
static void set_mode(const tos_mode_t *m, bool st)
{
    if (st) {
        ww(VIDEO + 0x66u, reg_of(m, 0x66u));
        wb(VIDEO + 0x60u, reg_of(m, 0x60u) >> 8);
    } else {
        wb(VIDEO + 0x60u, reg_of(m, 0x60u) >> 8);
        ww(VIDEO + 0x66u, reg_of(m, 0x66u));
    }
    for (uint32_t i = 0u; i < TOS_REGS; i++) {
        if (k_tos_reg[i] != 0x60u && k_tos_reg[i] != 0x66u) {
            ww(VIDEO + k_tos_reg[i], m->reg[i]);
        }
    }
}

static void set_base(uint32_t a)
{
    wb(VIDEO + 1u, a >> 16);
    wb(VIDEO + 3u, a >> 8);
    wb(VIDEO + 0xDu, a);
}

static uint32_t counter(void)
{
    return rb(VIDEO + 5u) << 16 | rb(VIDEO + 7u) << 8 | rb(VIDEO + 9u);
}

/* Where the next field starts. */
static uint64_t field(void)
{
    const uint64_t was = s->video.frames;

    while (s->video.frames == was) {
        c->cycles = s->at[ST_EV_VIDEO] << 1;
        events();
    }
    return st_now(s);
}

static void fields(uint32_t n)
{
    while (n-- != 0u) {
        (void)field();
    }
}

static uint32_t g_colour[256]; /* as the program wrote them */
static uint32_t g_st_colour[16];

static void random_colours(void)
{
    for (uint32_t i = 0u; i < 256u; i++) {
        g_colour[i] = draw(0x10000u) << 16 | draw(0x10000u);
        ww(COLOURS + 4u * i, g_colour[i] >> 16);
        ww(COLOURS + 4u * i + 2u, g_colour[i]);
    }
    for (uint32_t i = 0u; i < 16u; i++) {
        g_st_colour[i] = draw(0x10000u);
        ww(ST_COLOURS + 2u * i, g_st_colour[i]);
    }
}

static void random_memory(void)
{
    for (uint32_t i = 0x10000u; i < sizeof(g_ram) - 64u; i += 4u) {
        g_rand = g_rand * 1103515245u + 12345u;
        put32(&g_ram[i], g_rand ^ g_rand >> 15);
    }
}

/* ------------------------------------------------------------------ */
/* What is to be seen                                                  */
/* ------------------------------------------------------------------ */

static uint32_t byte_at(uint32_t a)
{
    return (a < s->ram_size) ? g_ram[a] : 0xFFu;
}

static uint32_t word_at(uint32_t a)
{
    return byte_at(a) << 8 | byte_at(a + 1u);
}

/* A gun of so many bits, of 255. */
static uint32_t gun(uint32_t v, uint32_t bits)
{
    return v * (1u << (8u - bits)) + v / (1u << (2u * bits - 8u));
}

static uint32_t rgb(uint32_t r, uint32_t g, uint32_t b)
{
    return r * 65536u + g * 256u + b;
}

/* A digit of an ST's colour: bits 2 to 0, and then 3. */
static uint32_t digit(uint32_t v, uint32_t at)
{
    const uint32_t d = (v >> at) & 15u;

    return gun((d % 8u) * 2u + d / 8u, 4u);
}

static uint32_t pixel_is(const picture_t *p, uint32_t x, uint32_t y)
{
    const uint32_t row = p->base + y * p->step;
    uint32_t v = 0u;

    if (p->planes == 16u) {
        v = word_at(row + 2u * x);
        return rgb(gun(v / 2048u, 5u), gun(v / 32u % 64u, 6u), gun(v % 32u, 5u));
    }
    x += p->skip;
    for (uint32_t i = p->planes; i-- != 0u;) {
        const uint32_t w = word_at(row + (x / 16u * p->planes + i) * 2u);

        v = 2u * v + ((w >> (15u - x % 16u)) & 1u);
    }
    if (p->st && p->planes == 1u) {
        return ((v ^ g_st_colour[0]) & 1u) != 0u ? 0xFFFFFFu : 0u;
    }
    if (p->st) {
        const uint32_t n = g_st_colour[v];

        return rgb(digit(n, 8u), digit(n, 4u), digit(n, 0u));
    }
    v = g_colour[(p->planes == 8u) ? v : 16u * p->bank + v];
    return rgb(gun(v >> 26, 6u), gun(v >> 18 & 63u, 6u), gun(v >> 2 & 63u, 6u));
}

/* Rows of the platform's from `from` to `to` that are not as they should. */
static uint32_t wrong_rows(const picture_t *p, uint32_t from, uint32_t to)
{
    uint32_t wrong = 0u;

    for (uint32_t y = from; y < to; y++) {
        const uint32_t *const got = &g_seen[y * p->to_wide];
        const uint32_t each = p->to_wide / p->wide;
        uint32_t differ = 0u;

        for (uint32_t x = 0u; x < p->wide; x++) {
            const uint32_t want = pixel_is(p, x, y * p->high / p->to_high);

            for (uint32_t i = 0u; i < each; i++) {
                differ |= got[x * each + i] ^ want;
            }
        }
        wrong += differ != 0u;
    }
    return wrong;
}

static void shown_as(const picture_t *p)
{
    CHECK_EQ(g_wide, p->to_wide);
    CHECK_EQ(g_high, p->to_high);
    if (g_wide == p->to_wide && g_high == p->to_high) {
        CHECK_EQ(wrong_rows(p, 0u, p->to_high), 0u);
    }
}

/* ------------------------------------------------------------------ */
/* Every mode                                                          */
/* ------------------------------------------------------------------ */

/* So many clocks of the picture's crystal, in periods of 8 MHz. */
static uint64_t periods(const picture_t *p, uint64_t clocks)
{
    return clocks * ST_HZ / (p->vga ? VGA_CLOCK : TV_CLOCK);
}

static uint64_t clocks_in(const picture_t *p, uint64_t v)
{
    return v * (p->vga ? VGA_CLOCK : TV_CLOCK) / ST_HZ;
}

static bool near(uint64_t a, uint64_t b, uint64_t by)
{
    return a <= b + by && b <= a + by;
}

/* The three counters, at a moment of the field that began at `start`. The
 * registers are the mode's. */
static void beam_is(const tos_mode_t *m, const picture_t *p, uint64_t start, bool second)
{
    const uint32_t hdb = reg_of(m, 0x88u);
    const uint32_t hde = reg_of(m, 0x8Au);
    const uint32_t half = reg_of(m, 0x82u) + 2u;
    const uint32_t count = p->clocks / 2u / half;
    const uint32_t first = reg_of(m, 0xA8u) / 2u;
    const uint32_t beam_lines =
        p->vga ? p->to_high : p->fields ? p->high / 2u : p->high;
    const uint64_t clocks = clocks_in(p, st_now(s) - start);
    const uint32_t line = (uint32_t)(clocks / p->clocks);
    const uint32_t in = (uint32_t)(clocks % p->clocks);
    /* clocks at which a line's picture begins and ends */
    const int32_t on = ((int32_t)(hdb & 0x1FFu) - (((hdb & 0x200u) != 0u) ? (int32_t)half : 0)) *
                       (int32_t)count;
    const uint32_t off = (half + hde) * count;
    const uint32_t from = (on > 0) ? (uint32_t)on : 0u;
    const uint32_t to = (off < p->clocks) ? off : p->clocks - count;
    const uint32_t each = p->fields ? 1u : beam_lines / p->high;
    uint32_t want = p->base;
    uint32_t done; /* rows gone by, of this field */

    CHECK_EQ(half * count * 2u, p->clocks);
    CHECK_EQ(counter() & 3u, 0u);
    if (in % (p->clocks / 2u) < 8u || in % (p->clocks / 2u) + 8u > p->clocks / 2u) {
        return; /* it may be the next, or the last */
    }
    CHECK_EQ(rw(VIDEO + 0xA0u),
             2u * line + (in >= p->clocks / 2u) + (second ? 1u : 0u));
    CHECK(near(rw(VIDEO + 0x80u), in % (p->clocks / 2u) / count, 3u));

    if ((in < from + 8u && in + 8u > from) || (in < to + 8u && in + 8u > to)) {
        return;
    }
    done = (line < first) ? 0u : line - first;
    done = (done > beam_lines) ? beam_lines : done;
    if (line >= first && line < first + beam_lines && in > to) {
        done++;
    }
    want += (p->fields ? 2u : 1u) * (done / each) * p->step;
    want += second ? p->step : 0u;
    if (line >= first && line < first + beam_lines && in > from && in < to) {
        want += p->step * (in - from) / (to - from);
        CHECK(near(counter(), want, p->step / 32u + 8u));
    } else {
        CHECK_EQ(counter(), want);
    }
}

static void test_modes(void)
{
    uint32_t in_picture = 0u;

    fresh("monitor=colour");
    random_memory();
    for (uint32_t i = 0u; i < TOS_MODES; i++) {
        const tos_mode_t *const m = &k_tos_mode[i];
        picture_t p = mode_says(m);
        int32_t dots[2];
        uint64_t start;
        bool second;

        later(draw(100000u)); /* from anywhere */
        random_colours();
        p.base = 0x20000u + 4u * draw(0x80000u);
        set_base(p.base);
        set_mode(m, p.st);
        for (uint32_t r = 0u; r < TOS_REGS; r++) {
            CHECK_EQ(rw(VIDEO + k_tos_reg[r]), m->reg[r]);
        }
        fields(3u); /* the rest of this one, and both of an interlaced one */
        g_shown = 0u;
        s->fdc.drive[0].did = EMU_FB_DRIVE_WRITES; /* for its light */
        (void)field();
        CHECK_EQ(g_shown, 1u);
        CHECK_EQ(g_lit[0], EMU_FB_DRIVE_WRITES);
        shown_as(&p);

        /* what a mouse's step is on the platform's */
        falcon_video_dots(s, dots);
        CHECK_EQ(dots[0], p.to_wide / p.wide);
        CHECK_EQ(dots[1], p.to_high / p.high);

        /* its time, by ten fields */
        s->io.show_every = 1u << 20;
        fields(1u);
        start = field();
        fields(10u);
        CHECK(near(st_now(s) - start, periods(&p, 5ull * p.lines2 * p.clocks), 1u));

        /* timer B counts its lines */
        wb(0xFFFA1Bu, 0u);
        wb(0xFFFA21u, 0u);
        wb(0xFFFA1Bu, 8u);
        start = field();
        CHECK_EQ(rb(0xFFFA21u),
                 (0u - (p.vga ? p.to_high : p.fields ? p.high / 2u : p.high)) & 0xFFu);
        wb(0xFFFA1Bu, 0u);

        /* and where the beam is: a second field starts half a line in */
        second = (rw(VIDEO + 0xA0u) & 1u) != 0u;
        CHECK(p.fields || !second);
        for (uint32_t n = 0u; n < 24u; n++) {
            const uint64_t length = periods(&p, (uint64_t)p.lines2 / 2u * p.clocks);

            at(start + 40u + n * length / 26u + draw((uint32_t)length / 26u));
            beam_is(m, &p, start, second);
            in_picture += counter() != p.base;
            if (n == 11u && p.fields) {
                start = field(); /* the other one */
                CHECK_EQ(rw(VIDEO + 0xA0u) & 1u, second ? 0u : 1u);
                second = !second;
                n++;
            }
        }
        s->io.show_every = 0u;
    }
    CHECK(in_picture > 1000u);
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

static const tos_mode_t *mode(falcon_monitor_t monitor, uint32_t number)
{
    for (uint32_t i = 0u; i < TOS_MODES; i++) {
        if (k_tos_mode[i].monitor == monitor && k_tos_mode[i].mode == number) {
            return &k_tos_mode[i];
        }
    }
    CHECK(!"a mode TOS has");
    return &k_tos_mode[0];
}

/* The picture of a mode, set and shown from `base` on. */
static picture_t show(falcon_monitor_t monitor, uint32_t number, uint32_t base)
{
    const tos_mode_t *const m = mode(monitor, number);
    picture_t p = mode_says(m);

    p.base = base;
    set_base(base);
    set_mode(m, p.st);
    fields(3u);
    return p;
}

static void test_registers(void)
{
    fresh(NULL);
    /* what is kept as it is written, by words and by bytes */
    for (uint32_t off = 0u; off < 0x100u; off += 2u) {
        const uint32_t at_ = VIDEO + off;
        uint32_t keeps = 0xFFFFu;

        switch (off) {
        case 0x00u: /* the base */
        case 0x02u:
        case 0x04u: /* and the counters, which are only read */
        case 0x06u:
        case 0x08u:
        case 0x0Au:
        case 0x0Cu:
        case 0x60u:
        case 0x64u:
        case 0x80u:
        case 0xA0u:
            continue;
        default:
            keeps = (off >= 0x40u && off < 0x60u) ? 0x0FFFu : 0xFFFFu;
            break;
        }
        ww(at_, 0xFFFFu);
        CHECK_EQ(rw(at_), keeps);
        ww(at_, 0xA55Au);
        CHECK_EQ(rw(at_), 0xA55Au & keeps);
        CHECK_EQ(rb(at_), 0xA5u & keeps >> 8);
        CHECK_EQ(rb(at_ + 1u), 0x5Au);
        wb(at_, 0x3Cu);
        CHECK_EQ(rw(at_), 0x3C5Au & keeps);
        wb(at_ + 1u, 0xC3u);
        CHECK_EQ(rw(at_), 0x3CC3u & keeps);
        ww(at_, 0u);
        CHECK_EQ(rw(at_), 0u);
    }

    /* the base: each byte puts the lower ones back to 0, and it is a
     * multiple of four */
    set_base(0x123456u);
    CHECK_EQ(rw(VIDEO), 0x12u);
    CHECK_EQ(rw(VIDEO + 2u), 0x34u);
    CHECK_EQ(rw(VIDEO + 0xCu), 0x54u);
    wb(VIDEO + 0xDu, 0xFFu);
    CHECK_EQ(rb(VIDEO + 0xDu), 0xFCu);
    wb(VIDEO, 0x99u); /* the bytes beside them are nothing */
    wb(VIDEO + 2u, 0x99u);
    wb(VIDEO + 0xCu, 0x99u);
    CHECK_EQ(rb(VIDEO + 1u), 0x12u);
    CHECK_EQ(rb(VIDEO + 3u), 0x34u);
    CHECK_EQ(rb(VIDEO + 0xDu), 0xFCu);
    CHECK_EQ(rb(VIDEO), 0u);
    ww(VIDEO + 2u, 0x9977u);
    CHECK_EQ(rb(VIDEO + 1u), 0x12u);
    CHECK_EQ(rb(VIDEO + 3u), 0x77u);
    CHECK_EQ(rb(VIDEO + 0xDu), 0u);
    ww(VIDEO + 0xCu, 0x9944u);
    ww(VIDEO, 0x9908u);
    CHECK_EQ(rb(VIDEO + 1u), 0x08u);
    CHECK_EQ(rb(VIDEO + 3u), 0x77u); /* TOS writes the first one alone, or all */
    CHECK_EQ(rb(VIDEO + 0xDu), 0u);

    /* the sync mode's two bits, the scroll's four, and 8260's two */
    wb(VIDEO + 0xAu, 0xFFu);
    CHECK_EQ(rw(VIDEO + 0xAu), 0x0300u);
    wb(VIDEO + 0xBu, 0x00u);
    CHECK_EQ(rb(VIDEO + 0xAu), 3u);
    ww(VIDEO + 0xAu, 0x02FFu);
    CHECK_EQ(rw(VIDEO + 0xAu), 0x0200u);
    wb(VIDEO + 0x65u, 0xF9u);
    CHECK_EQ(rw(VIDEO + 0x64u), 9u);
    wb(VIDEO + 0x64u, 0x05u);
    CHECK_EQ(rw(VIDEO + 0x64u), 9u);
    ww(VIDEO + 0x64u, 0xFF13u);
    CHECK_EQ(rw(VIDEO + 0x64u), 3u);
    wb(VIDEO + 0x65u, 0u);
    wb(VIDEO + 0x60u, 0xFDu);
    CHECK_EQ(rw(VIDEO + 0x60u), 0x0100u);
    ww(VIDEO + 0x66u, 0x0010u);
    CHECK(!f->video.st);
    wb(VIDEO + 0x61u, 0x02u); /* the other half says nothing */
    CHECK(!f->video.st);
    CHECK_EQ(rw(VIDEO + 0x60u), 0x0100u);
    ww(VIDEO + 0x60u, 0x0200u);
    CHECK(f->video.st);
    CHECK_EQ(rb(VIDEO + 0x60u), 2u);

    /* its own colours are long words, of 18 bits */
    for (uint32_t i = 0u; i < 256u; i++) {
        const uint32_t to = COLOURS + 4u * i;

        ww(to, 0xFFFFu);
        ww(to + 2u, 0xFFFFu);
        CHECK_EQ(rw(to), 0xFCFCu);
        CHECK_EQ(rw(to + 2u), 0x00FCu);
        wb(to, i);
        CHECK_EQ(rw(to), (i & 0xFCu) << 8 | 0xFCu);
        wb(to + 1u, i ^ 0x54u);
        CHECK_EQ(rw(to), (i & 0xFCu) << 8 | ((i ^ 0x54u) & 0xFCu));
        wb(to + 2u, 0x11u);
        wb(to + 3u, ~i);
        CHECK_EQ(rw(to + 2u), ~i & 0xFCu);
        CHECK_EQ(rb(to + 3u), ~i & 0xFCu);
        CHECK_EQ(rb(to + 1u), (i ^ 0x54u) & 0xFCu);
    }

    /* the RESET line: a television's field, with nothing in it, as when it
     * is switched on; the colours are memory */
    for (uint32_t on = 0u; on < 2u; on++) {
        uint64_t start;

        int32_t dots[2];

        if (on != 0u) {
            fresh(NULL);
            for (uint32_t i = 0u; i < 0x400u; i += 2u) {
                CHECK_EQ(rw(COLOURS + i), 0u);
            }
        } else {
            (void)show(MONITOR_VGA, 0x01Au, 0x40000u);
            wb(VIDEO + 0x65u, 5u);
            wb(VIDEO + 0xAu, 2u);
            c->reset_out(c->reset_ctx);
            CHECK_EQ(rw(COLOURS + 0x3FCu), 0xFCA8u);
            CHECK_EQ(rw(ST_COLOURS), 0u);
        }
        for (uint32_t off = 0x60u; off < 0x100u; off += 2u) {
            CHECK_EQ(off == 0x80u || off == 0xA0u ? 0u : rw(VIDEO + off), 0u);
        }
        CHECK_EQ(rw(VIDEO) | rw(VIDEO + 2u) | rw(VIDEO + 0xCu) | rw(VIDEO + 0xAu), 0u);
        CHECK(f->video.st);
        falcon_video_dots(s, dots);
        CHECK_EQ(dots[0], 1);
        CHECK_EQ(dots[1], 1);
        (void)field();
        g_shown = 0u;
        (void)field();
        start = field();
        CHECK(near(field() - start, 313u * 512u, 1u));
        CHECK_EQ(g_shown, 0u);
    }
}

/* A program of an ST's writes one register: 8260. */
static void test_st_modes(void)
{
    static const struct {
        falcon_monitor_t monitor;
        uint16_t from; /* the mode it is in */
        uint8_t v;
        uint16_t same; /* as TOS's */
    } k[] = {
        {MONITOR_VGA, 0x192u, 1u, 0x199u},  {MONITOR_VGA, 0x199u, 0u, 0x192u},
        {MONITOR_RGB, 0x0A2u, 1u, 0x0A9u},  {MONITOR_RGB, 0x0A9u, 0u, 0x0A2u},
        {MONITOR_RGB, 0x082u, 1u, 0x089u},  {MONITOR_MONO, 0x188u, 2u, 0x188u},
        {MONITOR_MONO, 0x188u, 3u, 0x188u},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const tos_mode_t *const same = mode(k[i].monitor, k[i].same);
        picture_t p;

        fresh((k[i].monitor == MONITOR_VGA)   ? "monitor=vga"
              : (k[i].monitor == MONITOR_RGB) ? "monitor=colour"
                                              : "monitor=mono");
        random_memory();
        random_colours();
        (void)show(k[i].monitor, k[i].from, 0x40000u);
        ww(VIDEO + 0x10u, 7u);
        wb(VIDEO + 0x60u, k[i].v);
        CHECK_EQ(rw(VIDEO + 0x10u), reg_of(same, 0x10u));
        CHECK_EQ(rw(VIDEO + 0xC2u), reg_of(same, 0xC2u));
        fields(2u);
        p = mode_says(same);
        p.base = 0x40000u;
        shown_as(&p);
    }
    /* 640 by 400 in two, on what is no monochrome monitor */
    for (uint32_t i = 0u; i < 2u; i++) {
        const falcon_monitor_t monitor = (i == 0u) ? MONITOR_VGA : MONITOR_RGB;
        picture_t p;

        fresh((i == 0u) ? NULL : "monitor=colour");
        random_colours();
        p = show(monitor, (i == 0u) ? 0x192u : 0x082u, 0x40000u);
        wb(VIDEO + 0x60u, 2u);
        if (i != 0u) { /* half a line, which makes them two fields */
            ww(VIDEO + 0xA2u, reg_of(mode(monitor, 0x188u), 0xA2u));
        }
        CHECK_EQ(rw(VIDEO + 0x10u), 40u);
        CHECK_EQ(rw(VIDEO + 0xC2u), (i == 0u) ? 8u : 6u);
        fields(3u);
        p.wide = 640u;
        p.high = 400u;
        p.planes = 1u;
        p.step = 80u;
        shown_as(&p);
        /* black on white, or the other way about */
        ww(ST_COLOURS, g_st_colour[0] ^= 1u);
        fields(2u);
        shown_as(&p);
    }
}

/* ------------------------------------------------------------------ */
/* Between modes, and within them                                      */
/* ------------------------------------------------------------------ */

/* Where so many lines of the picture have gone by, and part of the next. */
static uint64_t after_lines(const picture_t *p, uint64_t start, uint32_t first,
                            uint32_t n)
{
    return start + periods(p, (uint64_t)(first + n) * p->clocks + p->clocks / 2u);
}

static void test_changes(void)
{
    const uint32_t first = reg_of(mode(MONITOR_VGA, 0x01Au), 0xA8u) / 2u;
    uint64_t start;
    picture_t p;
    picture_t q;

    fresh(NULL);
    random_memory();
    random_colours();

    /* colours: the lines that are over have the old one, all of the rest
     * the new, the one under way too */
    p = show(MONITOR_VGA, 0x01Au, 0x40000u);
    CHECK_EQ(p.high, 480u);
    for (uint32_t i = 0u; i < 24u; i++) {
        const uint32_t n = draw(480u);
        const uint32_t which = draw(16u);
        const uint32_t was = g_colour[which];
        const uint32_t is = draw(0x10000u) << 16 | draw(0x10000u);

        start = field();
        at(after_lines(&p, start, first, n));
        if (draw(2u) != 0u) {
            wb(COLOURS + 4u * which + 3u, is); /* blue alone */
            g_colour[which] = (was & 0xFFFFFF00u) | (is & 0xFFu);
        } else {
            ww(COLOURS + 4u * which, is >> 16); /* or the others */
            g_colour[which] = (was & 0xFFFFu) | (is & 0xFFFF0000u);
        }
        (void)field();
        CHECK_EQ(wrong_rows(&p, n, 480u), 0u);
        {
            const uint32_t now = g_colour[which];

            g_colour[which] = was;
            CHECK_EQ(wrong_rows(&p, 0u, n), 0u);
            CHECK(n < 4u || i % 8u != 0u || now == was || wrong_rows(&p, n, 480u) != 0u);
            g_colour[which] = now;
        }
    }
    /* the same asked, and then written, by an instruction that is under way
     * while the beam goes on: nobody has told it yet */
    start = field();
    c->cycles = after_lines(&p, start, first, 200u) << 1;
    CHECK(near(counter(), 0x40000u + 200u * 320u + 160u, 100u));
    c->cycles = after_lines(&p, start, first, 300u) << 1;
    {
        const uint32_t was = g_colour[5];

        ww(COLOURS + 20u, was >> 16 ^ 0xFFFFu);
        (void)field();
        CHECK_EQ(wrong_rows(&p, 0u, 300u), 0u);
        g_colour[5] = was ^ 0xFFFF0000u;
        CHECK_EQ(wrong_rows(&p, 300u, 480u), 0u);
    }
    /* and an ST's */
    p = show(MONITOR_VGA, 0x192u, 0x40000u);
    start = field();
    at(after_lines(&p, start, 0x8Fu / 2u, 101u));
    ww(ST_COLOURS + 6u, 0x0123u);
    (void)field();
    q = p;
    CHECK_EQ(wrong_rows(&q, 0u, 101u), 0u);
    g_st_colour[3] = 0x0123u;
    CHECK_EQ(wrong_rows(&q, 101u, 400u), 0u);
    start = field();
    at(after_lines(&p, start, 0x8Fu / 2u, 203u));
    ww(ST_COLOURS, g_st_colour[0] ^ 0x0777u); /* the first of them too */
    (void)field();
    CHECK_EQ(wrong_rows(&q, 0u, 203u), 0u);
    g_st_colour[0] ^= 0x0777u;
    CHECK_EQ(wrong_rows(&q, 203u, 400u), 0u);

    /* the bank, 8 bits' worth of which is nothing to 256 colours */
    p = show(MONITOR_VGA, 0x01Au, 0x40000u);
    ww(VIDEO + 0x66u, 0x000Bu);
    fields(2u);
    p.bank = 11u;
    shown_as(&p);
    ww(VIDEO + 0x66u, 0x0u);
    p = show(MONITOR_VGA, 0x01Bu, 0x40000u);
    ww(VIDEO + 0x66u, 0x001Bu);
    fields(2u);
    shown_as(&p);

    /* the base is looked at where a field starts */
    p = show(MONITOR_VGA, 0x01Au, 0x40000u);
    start = field();
    at(after_lines(&p, start, first, 200u));
    set_base(0x51230u);
    CHECK(near(counter(), 0x40000u + 200u * 320u, 320u));
    (void)field();
    shown_as(&p);
    (void)field();
    p.base = 0x51230u;
    shown_as(&p);

    /* a row's pixels left out: of the Falcon's, the row is no longer; of an
     * ST's, a word of each plane is */
    for (uint32_t n = 1u; n < 16u; n++) {
        p = show(MONITOR_VGA, (n % 2u != 0u) ? 0x01Au : 0x01Bu, 0x40000u);
        wb(VIDEO + 0x65u, n);
        fields(2u);
        p.skip = n;
        shown_as(&p);
        p = show(MONITOR_VGA, (n % 2u != 0u) ? 0x192u : 0x199u, 0x40000u);
        fields(1u);
        p.skip = n;
        p.step += 2u * p.planes;
        shown_as(&p);
    }
    p = show(MONITOR_VGA, 0x014u, 0x40000u); /* and nothing of true colour */
    shown_as(&p);
    p = show(MONITOR_MONO, 0x188u, 0x40000u);
    p.skip = 15u;
    p.step += 2u;
    shown_as(&p);
    wb(VIDEO + 0x65u, 0u);

    /* words left out after each row, or gone back over */
    p = show(MONITOR_VGA, 0x01Au, 0x80000u);
    ww(VIDEO + 0x0Eu, 24u);
    fields(2u);
    p.step = 320u + 48u;
    shown_as(&p);
    ww(VIDEO + 0x0Eu, 0u - 160u);
    fields(2u);
    p.step = 0u;
    shown_as(&p);
    ww(VIDEO + 0x0Eu, 0u - 320u);
    fields(2u);
    p.step = 0u - 320u;
    shown_as(&p);
    ww(VIDEO + 0x0Eu, 0u);

    /* the shape changes at a line's end, and the rows go on from there */
    p = show(MONITOR_VGA, 0x01Au, 0x40000u);
    start = field();
    at(after_lines(&p, start, first, 100u));
    ww(VIDEO + 0x0Eu, 16u);
    at(after_lines(&p, start, first, 102u) - periods(&p, 400u) - 20u);
    CHECK_EQ(counter(), 0x40000u + 101u * 320u + 352u);
    (void)field();
    CHECK_EQ(wrong_rows(&p, 0u, 101u), 0u);
    p.base = 0x40000u + 101u * 320u - 101u * 352u;
    p.step = 352u;
    CHECK_EQ(wrong_rows(&p, 101u, 480u), 0u);
    ww(VIDEO + 0x0Eu, 0u);
    /* as large, of other colours */
    p = show(MONITOR_VGA, 0x01Au, 0x40000u);
    q = mode_says(mode(MONITOR_VGA, 0x01Bu));
    start = field();
    at(after_lines(&p, start, first, 100u));
    set_mode(mode(MONITOR_VGA, 0x01Bu), false);
    (void)field();
    CHECK_EQ(wrong_rows(&p, 0u, 101u), 0u);
    q.base = 0x40000u + 101u * 320u - 101u * 640u;
    CHECK_EQ(wrong_rows(&q, 101u, 480u), 0u);
    /* of another size: the lines that are over, and then the ones before */
    p = show(MONITOR_VGA, 0x01Au, 0x40000u);
    set_base(0x90000u);
    (void)field();
    start = st_now(s);
    at(after_lines(&p, start, first, 100u));
    set_mode(mode(MONITOR_VGA, 0x192u), true);
    (void)field();
    CHECK_EQ(g_high, 480u);
    CHECK_EQ(wrong_rows(&p, 101u, 480u), 0u);
    p.base = 0x90000u;
    CHECK_EQ(wrong_rows(&p, 0u, 101u), 0u);
    (void)field();
    p = mode_says(mode(MONITOR_VGA, 0x192u));
    p.base = 0x90000u;
    shown_as(&p);

    /* from a television's to a monitor's, whose clock is another: a field
     * that goes on is as long as its lines */
    p = show(MONITOR_RGB, 0x02Au, 0x40000u);
    q = mode_says(mode(MONITOR_VGA, 0x01Au));
    start = field();
    at(start + 100u * 512u + 100u);
    set_mode(mode(MONITOR_VGA, 0x01Au), false);
    (void)field();
    CHECK(near(st_now(s) - start, 101u * 512u + periods(&q, (525u - 101u) * 800u), 2u));
    /* one in two fields has nothing in the rows of the other yet, and not
     * what was there: of another width, or height, or both */
    for (uint32_t i = 0u; i < 3u; i++) {
        const tos_mode_t *const to = mode(MONITOR_RGB, 0x12Au);
        uint32_t high = 400u;
        uint32_t empty = 0u;

        (void)show(MONITOR_RGB, (i == 2u) ? 0x12Au : 0x16Au, 0x40000u);
        if (i == 1u) { /* first as high, and then as wide */
            ww(VIDEO + 0xAAu, reg_of(mode(MONITOR_RGB, 0x16Au), 0xAAu) - 80u);
            fields(3u);
            CHECK_EQ(g_high, 400u);
            CHECK_EQ(g_wide, 768u);
        }
        set_mode(to, false);
        if (i == 2u) {
            high = 360u;
            ww(VIDEO + 0xAAu, reg_of(to, 0xAAu) - 40u);
        }
        fields(2u);
        CHECK_EQ(g_wide, 640u);
        CHECK_EQ(g_high, high);
        p = mode_says(to);
        p.base = 0x40000u;
        p.high = p.to_high = high;
        for (uint32_t y = 0u; y < high; y++) {
            uint32_t any = 0u;

            for (uint32_t x = 0u; x < 640u; x++) {
                any |= g_seen[y * 640u + x];
            }
            empty += any == 0u;
        }
        CHECK_EQ(empty, high / 2u);
        CHECK_EQ(wrong_rows(&p, 0u, high), high / 2u);
        (void)field();
        CHECK_EQ(wrong_rows(&p, 0u, high), 0u);
    }

    /* and to a mode that has fewer than have gone by */
    p = show(MONITOR_VGA, 0x01Au, 0x40000u);
    start = field();
    at(start + periods(&p, 400u * 800u + 300u));
    set_mode(mode(MONITOR_RGB, 0x00Au), false);
    (void)field();
    CHECK(near(st_now(s) - start, periods(&p, 401u * 800u), 2u));
}

/* ------------------------------------------------------------------ */
/* Registers nobody's mode has                                         */
/* ------------------------------------------------------------------ */

static void test_by_hand(void)
{
    const tos_mode_t *const m = mode(MONITOR_VGA, 0x01Bu);
    picture_t p;

    fresh(NULL);
    random_memory();
    random_colours();

    /* rows of any length, near enough to the picture's, are the picture: in
     * 256 colours a word is two pixels, and the RAM's end is ones */
    for (uint32_t words = 296u; words < 345u; words++) {
        const uint32_t wide = 2u * words;

        p = show(MONITOR_VGA, 0x01Bu, 0x40000u);
        ww(VIDEO + 0x10u, words);
        p.base = 4u * MB - 2u * words * 479u - 32u;
        p.base &= ~3u;
        set_base(p.base);
        fields(2u);
        CHECK_EQ(g_wide, (wide >= 592u && wide <= 688u) ? wide : 640u);
        p.wide = p.to_wide = g_wide;
        p.step = 2u * words;
        shown_as(&p);
    }
    /* and with some left out of the last word */
    p = show(MONITOR_VGA, 0x01Bu, 0x40000u);
    ww(VIDEO + 0x10u, 317u);
    wb(VIDEO + 0x65u, 11u);
    p.base = 4u * MB - 634u * 479u - 638u;
    p.base = (p.base + 3u) & ~3u;
    set_base(p.base);
    fields(2u);
    p.wide = p.to_wide = 634u;
    p.step = 634u;
    p.skip = 11u;
    shown_as(&p);
    wb(VIDEO + 0x65u, 0u);

    /* true colour's last row, over the end */
    p = show(MONITOR_VGA, 0x014u, 0x40000u);
    p.base = 4u * MB - 640u * 480u + 24u;
    set_base(p.base);
    fields(2u);
    shown_as(&p);

    /* the picture's edges, moved: by a count of two clocks each, of which
     * sixteen pixels are eight; and by lines */
    for (int32_t by = -48; by <= 48; by += 8) {
        (void)show(MONITOR_VGA, 0x01Bu, 0x40000u);
        ww(VIDEO + 0x10u, 512u); /* no row to go by */
        ww(VIDEO + 0x8Au, reg_of(m, 0x8Au) + (uint32_t)by);
        fields(2u);
        CHECK_EQ(g_wide, 640 + 2 * by);
        ww(VIDEO + 0x8Au, reg_of(m, 0x8Au));
        ww(VIDEO + 0x88u, reg_of(m, 0x88u) + (uint32_t)by);
        fields(2u);
        CHECK_EQ(g_wide, 640 - 2 * by);
        ww(VIDEO + 0x88u, reg_of(m, 0x88u));
        /* a choice: one that goes on past the field's end is none */
        ww(VIDEO + 0xAAu, reg_of(m, 0xAAu) + (uint32_t)((by > 24) ? 24 : by));
        fields(2u);
        CHECK_EQ(g_wide, 640u);
        CHECK_EQ(g_high, 480 + ((by > 24) ? 24 : by) / 2);
    }

    /* nothing is shown if there are no lines, or too many for the field, or
     * no pixels, or more than there could be */
    for (uint32_t i = 0u; i < 12u; i++) {
        static const struct {
            uint8_t reg;
            uint16_t v;
            bool shows;
        } k[] = {
            {0xAAu, 0x03Fu, false}, {0xAAu, 0x041u, true},  {0xAAu, 0x000u, false},
            {0xAAu, 0x41Au, true},  {0xAAu, 0x41Fu, false}, {0x8Au, 0x000u, true},
            {0x88u, 0x1F0u, false}, {0x82u, 0x07Cu, false}, {0xA2u, 0x061u, false},
            {0xA2u, 0x400u, true},  {0xA2u, 0x3F0u, false}, {0x10u, 0x000u, true},
        };

        (void)show(MONITOR_VGA, 0x01Bu, 0x40000u);
        ww(VIDEO + k[i].reg, k[i].v);
        fields(1u);
        g_shown = 0u;
        fields(2u);
        CHECK_EQ(g_shown, k[i].shows ? 2u : 0u);
        if (i == 0u || i == 4u) { /* nor are its lines there to be counted */
            wb(0xFFFA1Bu, 0u);
            wb(0xFFFA21u, 0u);
            wb(0xFFFA1Bu, 8u);
            fields(2u);
            CHECK_EQ(rb(0xFFFA21u), 0u);
            wb(0xFFFA1Bu, 0u);
        }
    }

    /* a television's line of 1280 pixels, the most that is shown */
    p = show(MONITOR_RGB, 0x02Au, 0x40000u);
    ww(VIDEO + 0xC2u, 8u);
    ww(VIDEO + 0x10u, 320u);
    fields(2u);
    p.wide = p.to_wide = 1280u;
    p.step = 640u;
    shown_as(&p);
    ww(VIDEO + 0x10u, 321u);
    fields(1u);
    g_shown = 0u;
    fields(2u);
    CHECK_EQ(g_shown, 0u);

    /* 960 rows, to the field's very end, and no more of either */
    p = show(MONITOR_VGA, 0x01Au, 0x40000u);
    ww(VIDEO + 0xA2u, 2045u);
    ww(VIDEO + 0xA8u, 127u);
    ww(VIDEO + 0xAAu, 2047u);
    fields(2u);
    p.high = p.to_high = 960u;
    shown_as(&p);
    ww(VIDEO + 0xA8u, 125u);
    fields(1u);
    g_shown = 0u;
    fields(2u);
    ww(VIDEO + 0xA8u, 127u);
    ww(VIDEO + 0xA2u, 2044u);
    fields(1u);
    CHECK_EQ(g_shown, 0u);
    fields(2u);
    CHECK_EQ(g_shown, 0u);
    ww(VIDEO + 0xA2u, 1200u); /* and in two fields */
    ww(VIDEO + 0xA8u, 100u);
    ww(VIDEO + 0xAAu, 1060u);
    ww(VIDEO + 0xC2u, 0x000Au);
    g_shown = 0u;
    fields(4u);
    CHECK(g_shown >= 3u);
    shown_as(&p);
    ww(VIDEO + 0xAAu, 1062u);
    fields(1u);
    g_shown = 0u;
    fields(2u);
    CHECK_EQ(g_shown, 0u);

    /* a line's picture that goes on to its end, or past it, ends in it */
    for (uint32_t i = 0u; i < 2u; i++) {
        uint64_t start;

        p = show(MONITOR_VGA, 0x01Au, 0x40000u);
        ww(VIDEO + 0x8Au, reg_of(mode(MONITOR_VGA, 0x01Au), 0x82u) + 2u + 50u * i);
        fields(1u);
        CHECK_EQ(f->video.now.clocks, 800u);
        CHECK_EQ(f->video.now.off, 800u - 2u);
        wb(0xFFFA1Bu, 0u);
        wb(0xFFFA21u, 0u);
        wb(0xFFFA1Bu, 8u);
        start = field();
        CHECK_EQ(rb(0xFFFA21u), (0u - 480u) & 0xFFu);
        wb(0xFFFA1Bu, 0u);
        CHECK(near(field() - start, periods(&p, 525u * 800u), 1u));
    }
    /* a line or a field that is none is a television's */
    (void)show(MONITOR_VGA, 0x01Bu, 0x40000u);
    ww(VIDEO + 0xA2u, 98u);
    {
        uint64_t start;

        p.vga = true;
        (void)field();
        start = field();
        CHECK(near(field() - start, 313u * 512u, 1u));
        ww(VIDEO + 0xA2u, 99u); /* and a short one is short */
        start = field();
        CHECK(near(field() - start, periods(&p, 50u * 800u), 1u));
        ww(VIDEO + 0xA2u, 1049u);
        ww(VIDEO + 0x82u, 125u); /* 508 clocks */
        start = field();
        CHECK(near(field() - start, 313u * 512u, 1u));
        ww(VIDEO + 0x82u, 126u); /* 512 */
        start = field();
        CHECK(near(field() - start, periods(&p, 525u * 512u), 1u));
    }
    /* a pixel's length that is none of three is a clock */
    p = show(MONITOR_VGA, 0x01Au, 0x40000u);
    ww(VIDEO + 0xC2u, 0x000Cu);
    fields(2u);
    shown_as(&p);
}

/* What the platform has room for, or a wish to see. */
static void test_platform(void)
{
    picture_t p;
    uint32_t was;

    fresh(NULL);
    random_memory();
    random_colours();
    p = show(MONITOR_VGA, 0x01Au, 0x40000u);
    g_fb.bytes = 640u * 480u * 4u;
    was = g_fb.frames;
    g_shown = 0u;
    fields(2u);
    CHECK_EQ(g_shown, 2u);
    CHECK_EQ(g_fb.frames, was + 2u);
    g_fb.bytes--;
    fields(1u);
    g_shown = 0u;
    fields(2u);
    CHECK_EQ(g_shown, 0u);
    g_fb.bytes++;
    g_fb.present = NULL;
    fields(3u);
    s->io.display = NULL;
    fields(3u);
    g_fb.present = shown;
    s->io.display = &g_fb;
    s->io.show_every = 3u;
    fields(1u);
    g_shown = 0u;
    fields(9u);
    CHECK_EQ(g_shown, 3u);
    shown_as(&p);
    s->leave = false; /* and each field's end is when it is asked for keys */
    fields(1u);
    CHECK(s->leave);
}

/* ------------------------------------------------------------------ */
/* What comes next                                                     */
/* ------------------------------------------------------------------ */

/*
 * When the picture next matters, asked anywhere, against the machine taken
 * there one event at a time: a line's end with level 2 let in, timer B's
 * count down to nothing, and the field's end. When the field is drawn it may
 * be sooner, for some rows.
 */
static void test_due(void)
{
    uint32_t seen[3] = {0u, 0u, 0u};
    uint32_t sooner = 0u;
    uint32_t wrong = 0u;
    uint32_t late = 0u; /* rows left undrawn for longer than eight take */

    for (uint32_t n = 0u; n < 8000u && wrong < 4u; n++) {
        const bool drawn = n >= 4000u;
        const tos_mode_t *m = &k_tos_mode[draw(TOS_MODES)];
        picture_t p = mode_says(m);
        const bool low = draw(3u) == 0u; /* level 2 is let in */
        const uint32_t count = 1u + draw((draw(4u) == 0u) ? 220u : 4u);
        uint64_t frames;
        uint64_t due;
        uint64_t when;
        uint32_t what = 0u;

        if (n % 4000u == 0u) {
            g_io.show_every = drawn ? 0u : 1u << 20;
            fresh(NULL);
            g_io.show_every = 0u;
        }
        wb(0xFFFA1Bu, 0u);
        wb(0xFFFA03u, 8u * draw(2u)); /* counted going up, or down */
        wb(0xFFFA07u, 1u);
        wb(0xFFFA13u, 1u);
        c->sr_sys = M68K_SR_S | (low ? draw(2u) : 2u + draw(6u)) << M68K_SR_I_SHIFT;
        set_mode(m, p.st);
        (void)field();
        later(draw((uint32_t)periods(&p, (uint64_t)p.lines2 / 2u * p.clocks) - 2000u));
        if (draw(4u) == 0u) {
            m = &k_tos_mode[draw(TOS_MODES)];
            p = mode_says(m);
            set_mode(m, p.st);
            later(draw(3u) * 100u);
        }
        wb(0xFFFA21u, count);
        wb(0xFFFA1Bu, 8u);
        wb(0xFFFA0Bu, 0xFEu);
        m68k_set_line(c, 2u, false);
        frames = s->video.frames;
        due = falcon_video_due(s);
        if (drawn && f->video.shown &&
            memcmp(&f->video.now, &f->video.next, sizeof(falcon_shape_t)) == 0 &&
            f->video.line < f->video.now.first + f->video.now.lines) {
            const uint32_t line = (f->video.line > f->video.now.first)
                                      ? f->video.line
                                      : f->video.now.first;

            late += due > f->video.line_at +
                              periods(&p, (line + 9ull - f->video.line) * p.clocks) + 1u;
        }
        late += due <= st_now(s);
        while (what == 0u) {
            when = s->at[ST_EV_VIDEO];
            c->cycles = when << 1;
            st_events(s);
            if ((rb(0xFFFA0Bu) & 1u) != 0u) {
                what = 1u;
            } else if (s->video.frames != frames) {
                what = 3u;
            } else if (low && c->line[2] != 0u) {
                what = 2u;
            }
        }
        seen[what - 1u]++;
        if (due > when || (due < when && !drawn)) {
            printf("  due %u: %d of %u (%u), line %u\n", (unsigned)n,
                   (int)(int64_t)(due - when), (unsigned)what, (unsigned)count,
                   (unsigned)f->video.line);
            wrong++;
        }
        sooner += due < when;
    }
    CHECK_EQ(wrong, 0u);
    CHECK_EQ(late, 0u);
    CHECK(sooner > 200u);
    for (uint32_t i = 0u; i < 3u; i++) {
        CHECK(seen[i] > 200u);
    }
}

void test_falconvideo(void)
{
    test_modes();
    test_registers();
    test_st_modes();
    test_changes();
    test_by_hand();
    test_platform();
    test_due();
}
