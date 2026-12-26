/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_amigadenise.c - the Amiga's picture, against a second Denise that has
 * shift registers and looks at them each half pixel of high resolution; and
 * against the manual's examples, with their colours and places.
 */
#include "tests.h"

#include "../../src/frontend/m68k/amiga/amiga_denise.h"

#include <string.h>

static amiga_denise_t g_d;
static uint32_t g_rand = 1u;

static uint32_t draw(uint32_t n)
{
    g_rand = g_rand * 1103515245u + 12345u;
    return (g_rand >> 12) % n;
}

static uint64_t draw64(void)
{
    return (uint64_t)(draw(65536u)) << 48 | (uint64_t)draw(65536u) << 32 |
           draw(65536u) << 16 | draw(65536u);
}

/* ------------------------------------------------------------------ */
/* The second one: every register is looked at, each quarter pixel      */
/* ------------------------------------------------------------------ */

typedef struct {
    amiga_chips_t chips;
    uint16_t con[5], clxcon, clxcon2, clxdat, fmode, strt, stop, high;
    bool high_counts;
    uint8_t gun[256][3]; /* red, green, blue */
    uint16_t raw[256];
    uint64_t dat[8], latch[8], shift[8];
    bool due[2];
    struct {
        bool armed;
        uint16_t pos, ctl;
        uint64_t dat[2], shift[2];
        uint32_t left; /* pixels of it, and of one the parts */
        uint32_t part;
        uint32_t dot; /* a part's length, as it was when it began: what a change
                       * in the middle of one does, no document says */
    } spr[8];
    bool open, begun;
    uint8_t held[3];
} model_t;

static model_t m;
static uint32_t g_outside; /* sprites seen in the border */

static uint32_t m_planes(void)
{
    const uint32_t n = (m.con[0] & 0x7000u) / 0x1000u;

    if (m.chips == AMIGA_AGA && (m.con[0] & 16u) != 0u) {
        return 8u;
    }
    return (n == 7u && m.chips != AMIGA_AGA) ? 4u : n;
}

/* quarters of a pixel of low resolution, that one lasts */
static uint32_t m_size(void)
{
    if (m.chips != AMIGA_OCS && (m.con[0] & 0x40u) != 0u) {
        return 1u;
    }
    return ((m.con[0] & 0x8000u) != 0u) ? 2u : 4u;
}

static uint32_t m_width(uint32_t bits)
{
    if (m.chips != AMIGA_AGA || bits == 0u) {
        return 16u;
    }
    return (bits == 3u) ? 64u : 32u;
}

static void m_of(uint8_t c[3], uint32_t n)
{
    memcpy(c, m.gun[n], 3u);
}

/* What is seen of planes `v` */
static void m_colour(uint8_t c[3], uint32_t v)
{
    const uint32_t planes = m_planes();
    const uint32_t mask = (m.chips == AMIGA_AGA) ? m.con[4] / 256u : 0u;

    if ((m.con[0] & 0x800u) != 0u) {
        const uint32_t what = (planes == 8u) ? v % 4u : v / 16u % 4u;
        const uint32_t part = (planes == 8u) ? v / 4u : v % 16u;
        static const uint8_t k_gun[4] = {0u, 2u, 0u, 1u};

        if (what == 0u) {
            m_of(m.held, part ^ mask);
        } else if (planes == 8u) {
            m.held[k_gun[what]] =
                (uint8_t)(4u * part + m.held[k_gun[what]] % 4u);
        } else {
            m.held[k_gun[what]] = (uint8_t)(16u * part + part);
        }
        memcpy(c, m.held, 3u);
        return;
    }
    if ((m.con[0] & 0x400u) != 0u) {
        uint32_t one = 0u;
        uint32_t two = 0u;

        for (uint32_t p = 0u; p < 4u; p++) {
            one += (v >> (2u * p) & 1u) << p;
            two += (v >> (2u * p + 1u) & 1u) << p;
        }
        if (two != 0u && (one == 0u || (m.con[2] & 0x40u) != 0u)) {
            static const uint8_t k_of[8] = {0u, 2u, 4u, 8u, 16u, 32u, 64u, 128u};

            two += (m.chips == AMIGA_AGA) ? k_of[m.con[3] / 1024u % 8u] : 8u;
            m_of(c, two ^ mask);
        } else {
            m_of(c, one ^ mask);
        }
        return;
    }
    if (planes == 6u && v >= 32u &&
        (m.chips == AMIGA_OCS || (m.con[2] & 0x200u) == 0u)) {
        for (uint32_t i = 0u; i < 3u; i++) {
            c[i] = (m.chips == AMIGA_AGA)
                       ? m.gun[v % 32u][i] / 2u
                       : (uint8_t)(m.gun[v % 32u][i] / 17u / 2u * 17u);
        }
        return;
    }
    m_of(c, v ^ mask);
}

/* The sprite before the others, of those `seen`: its colour's number, 256 where
 * there is none. `place` is the first pair that is behind the planes. */
static uint32_t m_front(const uint32_t seen[8], uint32_t place)
{
    for (uint32_t n = 0u; n < 8u; n++) {
        uint32_t bank = 1u;

        if (seen[n] == 0u) {
            continue;
        }
        if (place <= n / 2u) {
            return 256u;
        }
        if (m.chips == AMIGA_AGA) {
            bank = (n & 1u) != 0u || (m.spr[n | 1u].ctl & 0x80u) != 0u
                       ? m.con[4] % 16u
                       : m.con[4] / 16u % 16u;
        }
        if ((m.spr[n | 1u].ctl & 0x80u) != 0u) {
            return 16u * bank + 4u * seen[n | 1u] + seen[n & 6u];
        }
        return 16u * bank + 4u * (n / 2u) + seen[n];
    }
    return 256u;
}

static bool m_bit(uint32_t con, uint32_t bit)
{
    return (m.con[con] >> bit & 1u) != 0u;
}

static uint32_t m_sprite_place(uint32_t n)
{
    uint32_t q = 4u * (2u * (m.spr[n].pos % 256u) + m.spr[n].ctl % 2u);

    if (m.chips == AMIGA_AGA || (m.chips == AMIGA_ECS && m_size() == 1u)) {
        q += 2u * (m.spr[n].ctl >> 4 & 1u);
    }
    return q;
}

/* A quarter of a pixel of low resolution; two of them make one of ours. */
static void m_quarter(uint32_t q, uint8_t c[3], uint32_t *planes_say)
{
    const uint32_t size = m_size();
    const uint32_t turn = m_width(m.fmode % 4u) * size;
    uint32_t v = 0u;
    static uint32_t seen[8]; /* and before it is asked whether the line has planes */
    uint32_t there[8];
    uint32_t group[4];
    uint32_t from = 4u * (m.strt % 256u);
    uint32_t to = 4u * (256u + m.stop % 256u);
    bool odd;
    bool even;

    if (m.high_counts) {
        from += 1024u * (m.high >> 5 & 1u);
        to = 4u * (m.stop % 256u) + 1024u * (m.high >> 13 & 1u);
        if (m.chips == AMIGA_AGA) {
            from += 2u * (m.high >> 4 & 1u);
            to += 2u * (m.high >> 12 & 1u);
        }
    }
    if (q == from) {
        m.open = true;
    }
    if (q == to) {
        m.open = false;
    }

    /* the counter is one pixel behind what is seen */
    for (uint32_t p = 0u; p < 8u; p++) {
        uint32_t scroll = 4u * (m.con[1] >> (4u * (p & 1u)) & 15u);

        if (m.chips == AMIGA_AGA) {
            const uint32_t more = m.con[1] >> (8u + 4u * (p & 1u)) & 15u;

            /* one of our pixels at the least */
            scroll += (more >> 2) * 64u + (more & 2u);
        }
        if (q < 4u) {
            continue;
        }
        if (m.due[p & 1u] && (q - 4u) % turn == scroll % turn) {
            m.shift[p] = m.latch[p];
            if (p >= 6u) {
                m.due[p & 1u] = false;
            }
        } else if ((q - 4u + turn - scroll % turn) % size == 0u) {
            m.shift[p] <<= 1;
        }
        if (p < m_planes()) {
            v |= (uint32_t)(m.shift[p] >> 63) << p;
        }
    }
    *planes_say = v;

    for (uint32_t n = 0u; n < 8u; n++) {
        const uint32_t say = (m.chips == AMIGA_AGA) ? m.con[3] >> 6 & 3u : 0u;
        const uint32_t now = (say != 0u) ? 8u >> say : (size == 1u) ? 2u : 4u;

        if (q >= 4u && m.spr[n].armed && q - 4u == m_sprite_place(n)) {
            m.spr[n].shift[0] = m.spr[n].dat[0];
            m.spr[n].shift[1] = m.spr[n].dat[1];
            m.spr[n].left = m_width(m.fmode >> 2 & 3u);
            m.spr[n].part = m.spr[n].dot = now;
        } else if (m.spr[n].left != 0u && --m.spr[n].part == 0u) {
            m.spr[n].shift[0] <<= 1;
            m.spr[n].shift[1] <<= 1;
            m.spr[n].part = m.spr[n].dot;
            m.spr[n].left--;
        }
        /* a sprite of the smallest pixels loses each second one */
        seen[n] = (m.spr[n].dot == 1u && (q & 1u) != 0u) ? seen[n]
                  : (m.spr[n].left != 0u)
                      ? (uint32_t)(m.spr[n].shift[0] >> 63) +
                            2u * (uint32_t)(m.spr[n].shift[1] >> 63)
                      : 0u;
        there[n] = m.begun ? seen[n] : 0u;
    }

    if (!m.open) {
        const bool more = m.chips != AMIGA_OCS && m_bit(0u, 0u);

        m_of(c, 0u);
        m_of(m.held, 0u);
        if (more && m_bit(3u, 5u)) {
            c[0] = c[1] = c[2] = 0u;
        }
        /* Lisa's BRDRSPRT: they are seen there too, of a line without planes
         * as well since most of what is outside has none, and touch nothing */
        if (more && m.chips == AMIGA_AGA && m_bit(3u, 1u) && m_front(seen, 8u) < 256u) {
            m_of(c, m_front(seen, 8u));
            g_outside++;
        }
        return;
    }
    m_colour(c, v);

    /* collisions */
    odd = even = true;
    for (uint32_t p = 0u; p < 8u; p++) {
        const bool on = (p < 6u) ? (m.clxcon >> (6u + p) & 1u) != 0u
                                 : (m.clxcon2 >> p & 1u) != 0u;
        const uint32_t want = (p < 6u) ? m.clxcon >> p & 1u : m.clxcon2 >> (p - 6u) & 1u;

        if (on && (v >> p & 1u) != want) {
            *((p & 1u) == 0u ? &odd : &even) = false;
        }
    }
    for (uint32_t g = 0u; g < 4u; g++) {
        group[g] = there[2u * g] != 0u ||
                   (there[2u * g + 1u] != 0u && (m.clxcon >> (12u + g) & 1u) != 0u);
        m.clxdat |= (uint16_t)((odd && group[g]) << (1u + g));
        m.clxdat |= (uint16_t)((even && group[g]) << (5u + g));
    }
    m.clxdat |= (odd && even) ? 1u : 0u;
    m.clxdat |= (uint16_t)((group[0] && group[1]) << 9 | (group[0] && group[2]) << 10 |
                           (group[0] && group[3]) << 11 | (group[1] && group[2]) << 12 |
                           (group[1] && group[3]) << 13 | (group[2] && group[3]) << 14);

    /* who is in front */
    {
        uint32_t place = m.con[2] >> 3 & 7u;
        uint32_t n;

        if (m_bit(0u, 10u)) {
            const bool has_one = (v & 0x55u) != 0u;
            const bool has_two = (v & 0xAAu) != 0u;

            if (has_one && !(has_two && m_bit(2u, 6u))) {
                place = m.con[2] & 7u;
            }
        }
        n = m_front(there, (v != 0u) ? place : 8u);
        if (n < 256u) {
            m_of(c, n);
        }
    }
}

static void m_write(uint32_t reg, uint16_t v)
{
    if (reg >= 0x180u && reg < 0x1C0u) {
        uint32_t n = (reg - 0x180u) / 2u;
        const uint32_t part[3] = {v / 256u % 16u, v / 16u % 16u, v % 16u};

        if (m.chips == AMIGA_AGA) {
            if (m_bit(2u, 8u)) {
                return;
            }
            n += 32u * (m.con[3] / 8192u);
        }
        m.raw[n] = v;
        for (uint32_t i = 0u; i < 3u; i++) {
            if (m.chips == AMIGA_AGA && m_bit(3u, 9u)) {
                m.gun[n][i] = (uint8_t)(m.gun[n][i] / 16u * 16u + part[i]);
            } else {
                m.gun[n][i] = (uint8_t)(17u * part[i]);
            }
        }
        return;
    }
    switch (reg) {
    case 0x8Eu:
        m.strt = v;
        m.high_counts = false;
        break;
    case 0x90u:
        m.stop = v;
        m.high_counts = false;
        break;
    case 0x98u:
        m.clxcon = v;
        m.clxcon2 = 0u;
        break;
    case 0x100u:
    case 0x102u:
    case 0x104u:
        m.con[(reg - 0x100u) / 2u] = v;
        break;
    case 0x106u:
        m.con[3] = (m.chips == AMIGA_OCS) ? m.con[3] : v;
        break;
    case 0x10Cu:
        m.con[4] = (m.chips == AMIGA_AGA) ? v : m.con[4];
        break;
    case 0x10Eu:
        m.clxcon2 = (m.chips == AMIGA_AGA) ? v : m.clxcon2;
        break;
    case 0x1E4u:
        if (m.chips != AMIGA_OCS) {
            m.high = v;
            m.high_counts = true;
        }
        break;
    case 0x1FCu:
        m.fmode = (m.chips == AMIGA_AGA) ? v : m.fmode;
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t slot;
    uint32_t kind; /* 0 a register, 1 a plane, 2 a sprite */
    uint32_t reg;
    uint32_t which;
    uint64_t v;
} event_t;

static event_t g_e[700];
static uint32_t g_n;

static void event(uint32_t slot, uint32_t kind, uint32_t reg, uint32_t which, uint64_t v)
{
    if (g_n < sizeof(g_e) / sizeof(g_e[0])) {
        g_e[g_n].slot = slot;
        g_e[g_n].kind = kind;
        g_e[g_n].reg = reg;
        g_e[g_n].which = which;
        g_e[g_n++].v = v;
    }
}

static void m_event(const event_t *e)
{
    if (e->kind == 0u) {
        m_write(e->reg, (uint16_t)e->v);
    } else if (e->kind == 1u) {
        m.dat[e->reg] = e->v;
        if (e->reg == 0u) {
            memcpy(m.latch, m.dat, sizeof(m.dat));
            m.due[0] = m.due[1] = true;
            m.begun = true;
        }
    } else if (e->which < 2u) {
        *(e->which == 0u ? &m.spr[e->reg].pos : &m.spr[e->reg].ctl) =
            (uint16_t)(e->v >> 48);
        m.spr[e->reg].armed = m.spr[e->reg].armed && e->which == 0u;
    } else {
        m.spr[e->reg].dat[e->which - 2u] = e->v;
        m.spr[e->reg].armed = m.spr[e->reg].armed || e->which == 2u;
    }
}

static uint32_t g_wrong;
static uint32_t g_lines;
static uint32_t g_kinds[4]; /* pixels held, dual, of superhires; collisions */

/* The events of a line, by both. */
static void line(bool check)
{
    uint32_t i = 0u;
    uint32_t wrong = 0u;

    m.begun = false;
    memset(m.shift, 0, sizeof(m.shift));
    m.due[0] = m.due[1] = false;
    m_of(m.held, 0u);
    for (uint32_t n = 0u; n < 8u; n++) {
        m.spr[n].left = 0u;
    }
    for (uint32_t k = 0u; k < g_n; k++) {
        const event_t *const e = &g_e[k];

        if (e->kind == 0u) {
            amiga_denise_write(&g_d, e->slot, e->reg, (uint16_t)e->v);
        } else if (e->kind == 1u) {
            amiga_denise_plane(&g_d, e->slot, e->reg, e->v);
        } else {
            amiga_denise_sprite(&g_d, e->slot, e->reg, e->which, e->v);
        }
    }
    amiga_denise_line(&g_d);
    for (uint32_t x = 0u; x < AMIGA_LINE_PX; x++) {
        uint8_t c[2][3];
        uint32_t v;
        uint32_t want = 0u;

        while (i < g_n && 4u * g_e[i].slot + 6u <= x) {
            m_event(&g_e[i++]);
        }
        m_quarter(2u * x, c[0], &v);
        m_quarter(2u * x + 1u, c[1], &v);
        for (uint32_t k = 0u; k < 3u; k++) {
            want = want << 8 | (uint32_t)(c[0][k] + c[1][k]) / 2u;
        }
        wrong += want != g_d.out[x];
        g_kinds[0] += m_bit(0u, 11u) && m.open;
        g_kinds[1] += m_bit(0u, 10u) && m.open;
        g_kinds[2] += m_size() == 1u && m.open;
    }
    while (i < g_n) {
        m_event(&g_e[i++]);
    }
    g_wrong += check ? wrong : 0u;
    g_lines++;
    if (draw(4u) == 0u) { /* before the next one has begun */
        uint16_t v;

        CHECK(amiga_denise_read(&g_d, 226u, 0x0Eu, &v));
        CHECK_EQ(v, m.clxdat | 0x8000u);
        g_kinds[3] += m.clxdat != 0u;
        m.clxdat = 0u;
    }
    amiga_denise_next(&g_d);
    g_n = 0u;
}

static void both(uint32_t slot, uint32_t reg, uint32_t v)
{
    event(slot, 0u, reg, 0u, v);
}

static void start(amiga_chips_t chips)
{
    memset(&g_d, 0xA5, sizeof(g_d)); /* nothing is left of this */
    amiga_denise_init(&g_d, chips);
    memset(&m, 0, sizeof(m));
    m.chips = chips;
    m.con[3] = 0x0C00u;
    m.con[4] = 0x0011u;
    g_n = 0u;
}

static void test_lines(amiga_chips_t chips)
{
    g_wrong = 0u;
    g_lines = 0u;
    memset(g_kinds, 0, sizeof(g_kinds));
    start(chips);
    for (uint32_t i = 0u; i < 256u; i++) {
        both(0u, 0x106u, (chips == AMIGA_AGA) ? i / 32u * 8192u : 0u);
        both(0u, 0x180u + 2u * (i % 32u), draw(4096u));
    }
    both(0u, 0x106u, 0x0C00u);
    line(false);
    for (uint32_t round = 0u; round < 4000u; round++) {
        uint32_t con0;
        uint32_t unit;
        uint32_t slot = 2u;
        uint32_t fmode = 0u;
        const uint32_t fine = draw(6u);

        /* what a line begins with */
        con0 = draw(8u) << 12;
        con0 |= (fine == 0u) ? 0x800u : (fine == 1u) ? 0x400u : 0u;
        con0 |= (draw(3u) == 0u) ? 0x8000u : 0u;
        if (chips == AMIGA_AGA) {
            con0 |= (draw(3u) == 0u) ? 0x10u : 0u;
            fmode = draw(4u) | draw(4u) << 2;
            both(1u, 0x10Cu, (draw(3u) != 0u) ? 0x11u : draw(65536u));
        }
        if (chips == AMIGA_AGA && draw(5u) == 0u) {
            con0 = (con0 & 0x7FFFu) | 0x40u;
        }
        if ((con0 & 0x810u) == 0x810u) {
            con0 &= 0x8FFFu; /* hold and modify with 8 or with 6 */
        } else if ((con0 & 0x800u) != 0u) {
            con0 = (con0 & 0x8FFFu) | 0x6000u;
        }
        if (chips != AMIGA_OCS) {
            con0 |= draw(2u);
        }
        both(1u, 0x1FCu, fmode);
        both(1u, 0x100u, con0);
        both(1u, 0x102u, draw(3u) == 0u ? 0u : draw(65536u));
        both(1u, 0x104u, (draw(5u) | draw(5u) << 3 | draw(2u) << 6) |
                             (draw(4u) == 0u ? 0x200u : 0u));
        both(1u, 0x106u, (draw(65536u) & 0xFCC0u) | (draw(3u) == 0u ? 0x20u : 0u) |
                             (draw(3u) == 0u ? 2u : 0u));
        both(1u, 0x98u, draw(3u) == 0u ? 0u : draw(65536u));
        both(1u, 0x10Eu, draw(3u) == 0u ? 0u : draw(256u));
        both(1u, 0x8Eu, draw(3u) == 0u ? 0x2C81u : draw(256u));
        both(1u, 0x90u, draw(3u) == 0u ? 0x2CC1u : draw(256u));
        if (draw(4u) == 0u) {
            both(1u, 0x1E4u, draw(65536u) & 0x3737u);
        }
        for (uint32_t n = 0u; n < 8u; n++) {
            if (draw(3u) != 0u) {
                event(slot, 2u, n, 0u, draw64());
                event(slot, 2u, n, 1u, draw64());
                event(slot, 2u, n, 3u, draw64());
                event(slot, 2u, n, 2u, draw64());
            }
            slot += 2u;
        }
        /* words, as far apart as they are long */
        unit = m_width(fmode & 3u);
        unit = ((con0 & 0x40u) != 0u && chips != AMIGA_OCS) ? unit / 8u
               : ((con0 & 0x8000u) != 0u)                   ? unit / 4u
                                                            : unit / 2u;
        if (draw(8u) != 0u) {
            for (slot = 24u + draw(40u); slot + 1u < 216u; slot += unit) {
                for (uint32_t p = 8u; p-- > 0u;) {
                    if (p == 0u || draw(2u) == 0u) {
                        /* no more than was fetched */
                        event(slot, 1u, p, 0u,
                              draw(4u) != 0u
                                  ? draw64() & ~UINT64_C(0) << (64u - m_width(fmode & 3u))
                                  : 0u);
                    }
                }
                /* and things that happen meanwhile */
                switch (draw(12u)) {
                case 0u:
                    both(slot, 0x180u + 2u * draw(32u), draw(4096u));
                    break;
                case 1u:
                    both(slot, 0x104u, draw(5u) | draw(5u) << 3 | draw(2u) << 6);
                    break;
                case 2u:
                    event(slot, 2u, draw(8u), draw(4u), draw64());
                    break;
                case 3u:
                    both(slot, 0x90u, draw(256u));
                    break;
                case 4u:
                    both(slot, 0x98u, draw(65536u));
                    break;
                default:
                    break;
                }
            }
        }
        line(true);
    }
    CHECK_EQ(g_wrong, 0u);
    CHECK(g_kinds[0] > 100000u && g_kinds[1] > 100000u);
    CHECK(chips != AMIGA_AGA || g_kinds[2] > 50000u);
    CHECK(chips != AMIGA_AGA || g_outside > 10000u);
    CHECK(g_kinds[3] > 500u);
}

/* ------------------------------------------------------------------ */
/* The manual's numbers                                                */
/* ------------------------------------------------------------------ */

static void reg(uint32_t slot, uint32_t r, uint32_t v)
{
    amiga_denise_write(&g_d, slot, r, (uint16_t)v);
}

/* The usual window: a fetch from 38h whose first word is seen from 81h, one
 * of high resolution from 3Ch, and a sprite at 80h of the manual's 64 = 192 -
 * 128. */
static void test_places(void)
{
    uint32_t wrong = 0u;
    uint16_t v;

    amiga_denise_init(&g_d, AMIGA_OCS);
    reg(0u, 0x180u, 0x000u);
    reg(0u, 0x182u, 0xF00u);
    reg(0u, 0x1A2u, 0x0F0u); /* 17 */
    reg(0u, 0x8Eu, 0x2C81u);
    reg(0u, 0x90u, 0xF4C1u);
    reg(0u, 0x104u, 0x0024u); /* "sprites have priority over playfields" */
    reg(0u, 0x100u, 0x1200u);
    amiga_denise_next(&g_d);
    for (uint32_t i = 0u; i < 20u; i++) { /* 320 pixels */
        reg(0x3Fu + 8u * i, 0x110u, 0xFFFFu);
    }
    amiga_denise_line(&g_d);
    for (uint32_t x = 0u; x < AMIGA_LINE_PX; x++) {
        const bool in = x >= 2u * 0x81u && x < 2u * 0x1C1u;

        wrong += g_d.out[x] != (in ? 0xFF0000u : 0u);
    }
    CHECK_EQ(wrong, 0u);
    amiga_denise_next(&g_d);

    /* one word, scrolled by 5 */
    reg(0u, 0x102u, 0x0055u);
    reg(0x3Fu, 0x110u, 0x8001u);
    amiga_denise_line(&g_d);
    CHECK_EQ(g_d.out[2u * (0x81u + 5u) - 1u], 0u);
    CHECK_EQ(g_d.out[2u * (0x81u + 5u)], 0xFF0000u);
    CHECK_EQ(g_d.out[2u * (0x81u + 5u) + 1u], 0xFF0000u);
    CHECK_EQ(g_d.out[2u * (0x81u + 5u) + 2u], 0u);
    CHECK_EQ(g_d.out[2u * (0x81u + 20u)], 0xFF0000u);
    amiga_denise_next(&g_d);

    /* high resolution, from 3Ch: plane 1 comes in 3Fh and 43h */
    reg(0u, 0x102u, 0x0000u);
    reg(0u, 0x100u, 0x9200u);
    reg(0x3Fu, 0x110u, 0x8001u);
    reg(0x43u, 0x110u, 0x8000u);
    /* a sprite where the ship is: "$6D60,$7200", 64 pixels into it */
    amiga_denise_sprite(&g_d, 0x15u, 0u, 0u, (uint64_t)0x6D60u << 48);
    amiga_denise_sprite(&g_d, 0x17u, 0u, 1u, (uint64_t)0x7200u << 48);
    amiga_denise_sprite(&g_d, 0x19u, 0u, 3u, 0u);
    amiga_denise_sprite(&g_d, 0x1Bu, 0u, 2u, (uint64_t)0x8000u << 48);
    amiga_denise_line(&g_d);
    CHECK_EQ(g_d.out[258], 0xFF0000u);
    CHECK_EQ(g_d.out[259], 0u);
    CHECK_EQ(g_d.out[273], 0xFF0000u);
    CHECK_EQ(g_d.out[274], 0xFF0000u);
    CHECK_EQ(g_d.out[275], 0u);
    CHECK_EQ(g_d.out[258u + 127u], 0u);
    CHECK_EQ(g_d.out[258u + 128u], 0x00FF00u);
    CHECK_EQ(g_d.out[258u + 129u], 0x00FF00u);
    CHECK_EQ(g_d.out[258u + 130u], 0u);
    amiga_denise_next(&g_d);
    /* it is there on each line, until its control word is written; but not on
     * one without planes */
    amiga_denise_line(&g_d);
    CHECK_EQ(g_d.out[258u + 128u], 0u);
    amiga_denise_next(&g_d);
    reg(0x3Fu, 0x110u, 0u);
    amiga_denise_line(&g_d);
    CHECK_EQ(g_d.out[258u + 128u], 0x00FF00u);
    amiga_denise_next(&g_d);
    amiga_denise_sprite(&g_d, 0x17u, 0u, 1u, (uint64_t)0x7200u << 48);
    reg(0x3Fu, 0x110u, 0u);
    amiga_denise_line(&g_d);
    CHECK_EQ(g_d.out[258u + 128u], 0u);
    amiga_denise_next(&g_d);

    /* a colour changed in a line: from the slot after */
    reg(0x80u, 0x180u, 0x00Fu);
    amiga_denise_line(&g_d);
    CHECK_EQ(g_d.out[4u * 0x80u + 5u], 0u);
    CHECK_EQ(g_d.out[4u * 0x80u + 6u], 0x0000FFu);

    /* who has a number, and which */
    CHECK(!amiga_denise_read(&g_d, 0u, 0x7Cu, &v));
    CHECK(!amiga_denise_read(&g_d, 0u, 0x180u, &v));
    amiga_denise_init(&g_d, AMIGA_ECS);
    CHECK(amiga_denise_read(&g_d, 0u, 0x7Cu, &v));
    CHECK_EQ(v & 0xFFu, 0xFCu);
    amiga_denise_init(&g_d, AMIGA_AGA);
    CHECK(amiga_denise_read(&g_d, 0u, 0x7Cu, &v));
    CHECK_EQ(v & 0xFFu, 0xF8u);
    /* and Lisa's colours can be read */
    reg(0u, 0x106u, 0x4C00u);
    reg(0u, 0x182u, 0x0123u);
    reg(0u, 0x180u, 0x0ABCu);
    reg(0u, 0x106u, 0x4E00u);
    reg(0u, 0x182u, 0x0456u);
    CHECK_EQ(g_d.rgb[65], 0x142536u);
    CHECK(!amiga_denise_read(&g_d, 0u, 0x182u, &v));
    reg(0u, 0x104u, 0x0100u);
    reg(0u, 0x182u, 0x0FFFu); /* and not written meanwhile */
    CHECK(amiga_denise_read(&g_d, 0u, 0x182u, &v));
    CHECK_EQ(v, 0x0456u);
    reg(0u, 0x106u, 0x4C00u);
    CHECK(amiga_denise_read(&g_d, 0u, 0x182u, &v));
    CHECK_EQ(v, 0x0123u);
    CHECK(amiga_denise_read(&g_d, 0u, 0x180u, &v));
    CHECK_EQ(v, 0x0ABCu);
    CHECK(!amiga_denise_read(&g_d, 0u, 0x1C0u, &v));
}

/* The ECS's superhires, whose colours come two a register: of the table, the
 * letters "ab" and "gh" for the red of colours 0 and 1. */
static void test_superhires(void)
{
    /* colours 0 to 3: black, a third of red, two thirds of green, white */
    static const uint8_t k_gun[4][3] = {{0u, 0u, 0u}, {1u, 0u, 0u}, {0u, 2u, 0u}, {3u, 3u, 3u}};

    amiga_denise_init(&g_d, AMIGA_ECS);
    for (uint32_t one = 0u; one < 4u; one++) {
        for (uint32_t two = 0u; two < 4u; two++) {
            uint32_t v = 0u;

            for (uint32_t i = 0u; i < 3u; i++) {
                v = v << 4 | (uint32_t)k_gun[one][i] << 2 | k_gun[two][i];
            }
            reg(0u, 0x180u + 2u * (4u * one + two), v);
        }
    }
    reg(0u, 0x8Eu, 0x2C81u);
    reg(0u, 0x90u, 0xF4C1u);
    reg(0u, 0x100u, 0x2240u);
    amiga_denise_next(&g_d);
    /* the pairs: 0 1, 2 3, 3 3, 0 0 */
    reg(0x3Eu, 0x112u, 0x3C00u); /* 0 0 1 1 1 1 0 0 */
    reg(0x3Fu, 0x110u, 0x5C00u); /* 0 1 0 1 1 1 0 0 */
    amiga_denise_line(&g_d);
    CHECK_EQ(g_d.out[258], (85u / 2u) << 16);
    CHECK_EQ(g_d.out[259], (255u / 2u) << 16 | (170u + 255u) / 2u << 8 | 255u / 2u);
    CHECK_EQ(g_d.out[260], 0xFFFFFFu);
    CHECK_EQ(g_d.out[261], 0u);

    /* a sprite there: 16 pixels of 70 ns, from an even or an odd one, and its
     * colours from 16 on, twice the same; 1 is of the register 16 + 5 */
    for (uint32_t i = 0u; i < 8u; i++) {
        const uint32_t odd = i & 1u;
        const bool before = (i & 2u) != 0u;
        const bool planes = (i & 4u) != 0u;
        const uint32_t behind = planes ? (85u / 2u) << 16 : 0u;
        const uint32_t seen = (before || !planes) ? 0x00FF00u : behind;

        amiga_denise_next(&g_d);
        reg(0u, 0x104u, before ? 0x0024u : 0u);
        reg(0u, 0x1AAu, 0x0F0u);
        amiga_denise_sprite(&g_d, 2u, 0u, 0u, (uint64_t)0x0060u << 48);
        amiga_denise_sprite(&g_d, 4u, 0u, 1u, (uint64_t)(odd << 4) << 48);
        amiga_denise_sprite(&g_d, 6u, 0u, 3u, 0u);
        amiga_denise_sprite(&g_d, 8u, 0u, 2u, (uint64_t)0x8001u << 48);
        reg(0x3Fu, 0x110u, 0u);
        for (uint32_t k = 15u; k < 20u; k++) { /* the second of each pair */
            reg(0x3Eu + 2u * k, 0x112u, 0u);
            reg(0x3Fu + 2u * k, 0x110u, planes ? 0x5555u : 0u);
        }
        amiga_denise_line(&g_d);
        CHECK_EQ(g_d.out[385u + odd], behind);
        CHECK_EQ(g_d.out[386u + odd], seen);
        CHECK_EQ(g_d.out[387u + odd], behind);
        CHECK_EQ(g_d.out[400u + odd], behind);
        CHECK_EQ(g_d.out[401u + odd], seen);
        CHECK_EQ(g_d.out[402u + odd], behind);
    }
}

void test_amigadenise(void)
{
    test_lines(AMIGA_OCS);
    test_lines(AMIGA_ECS);
    test_lines(AMIGA_AGA);
    test_places();
    test_superhires();
}
