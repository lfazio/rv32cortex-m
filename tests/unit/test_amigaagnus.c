/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_amigaagnus.c - who has the chip memory in each slot of a line, from the
 * Amiga Hardware Reference Manual's figure 6-9 and its chapters on the Copper,
 * the planes and the sprites.
 *
 * Agnus is made to do one slot at a time, and whoever's pointer has moved has
 * had it. What was to be expected is drawn up before the line begins: whole
 * tables of slots, each user's over the ones before, where Agnus asks of each
 * slot as it comes to it.
 */
#include "amiga_fixture.h"

#define SLOTS 227u

enum { NOBODY, REFRESH, DISK, AUDIO, SPRITE, PLANE, COPPER, BLITTER };

typedef struct {
    uint8_t who;
    uint8_t which;
    uint32_t addr;
    uint32_t words;
} turn_t;

/* ------------------------------------------------------------------ */
/* What is expected                                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    bool open;
    uint32_t planes;
    uint32_t strt, stop;
    uint32_t words;     /* 16 bits at a time */
    uint32_t mode;      /* 0 low resolution, 1 high, 2 super */
    uint32_t sprites;   /* a bit each: it has a row in this line */
    uint32_t spr_words;
    uint32_t disk;      /* words that wait */
    uint32_t audio;
    bool copper;        /* a list of nothing but moves */
    bool blitter;
} line_t;

/* `ends`: the fetches of each plane; `whole`: it had its last, and what a line
 * leaves out it does not have. */
static void expect(const line_t *l, turn_t *t, uint32_t *ends, bool *whole)
{
    memset(whole, 0, 8u * sizeof(*whole));
    memset(t, 0, SLOTS * sizeof(*t));
    if (l->blitter) {
        for (uint32_t i = 0u; i < SLOTS; i++) {
            t[i].who = BLITTER;
        }
    }
    if (l->copper) {
        for (uint32_t i = 0u; i < SLOTS; i += 2u) {
            t[i].who = COPPER;
        }
    }
    t[1].who = t[3].who = t[5].who = t[226].who = REFRESH;
    for (uint32_t i = 0u; i < l->disk; i++) {
        t[7u + 2u * i].who = DISK;
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        if ((l->audio >> i & 1u) != 0u) {
            t[13u + 2u * i].who = AUDIO;
            t[13u + 2u * i].which = (uint8_t)i;
        }
    }
    for (uint32_t i = 0u; i < 8u; i++) {
        if ((l->sprites >> i & 1u) != 0u) {
            t[21u + 4u * i].who = t[23u + 4u * i].who = SPRITE;
            t[21u + 4u * i].which = t[23u + 4u * i].which = (uint8_t)i;
        }
    }
    memset(ends, 0, 8u * sizeof(*ends));
    if (l->open && l->planes != 0u && l->strt < 0xD8u) {
        /* a word of each plane is on the screen for so many slots */
        const uint32_t each = (8u >> l->mode) * l->words;
        const uint32_t unit = (each < 8u) ? 8u : each;
        const uint32_t from = (l->strt < 0x18u) ? 0x18u : l->strt;
        const uint32_t to = (l->stop < from || l->stop > 0xD8u) ? 0xD8u : l->stop;
        const uint32_t units = (to - from + unit - 1u) / unit + 1u;

        for (uint32_t u = 0u; u < units; u++) {
            for (uint32_t k = 0u; k < unit / each; k++) {
                for (uint32_t p = 0u; p < l->planes; p++) {
                    /* from the end of the first 8, or of its own 4 or 2 */
                    static const uint8_t k_place[3][8] = {{7, 3, 5, 1, 6, 2, 4, 0},
                                                          {3, 1, 2, 0, 0, 0, 0, 0},
                                                          {1, 0, 0, 0, 0, 0, 0, 0}};
                    uint32_t kind = 0u;
                    uint32_t at = from + u * unit + k * each;

                    if (each == 4u) {
                        kind = 1u;
                    } else if (each == 2u) {
                        kind = 2u;
                    }
                    if ((kind == 1u && p >= 4u) || (kind == 2u && p >= 2u)) {
                        continue;
                    }
                    at += k_place[kind][p];
                    if (at < SLOTS) {
                        t[at].who = PLANE;
                        t[at].which = (uint8_t)p;
                        ends[p]++;
                        whole[p] = u == units - 1u && k == unit / each - 1u;
                    }
                }
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* What is seen                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t bpl[8], spr[8];
    uint32_t dsk;
    uint32_t cop;
    uint32_t cop_state;
    uint32_t aud[4];
    amiga_blit_t blit;
} seen_t;

static void look(seen_t *s)
{
    memset(s, 0, sizeof(*s));
    memcpy(s->bpl, a->agnus.bplpt, sizeof(s->bpl));
    memcpy(s->spr, a->agnus.sprpt, sizeof(s->spr));
    s->dsk = a->disk.pt;
    s->cop = a->agnus.cop_pc;
    s->cop_state = a->agnus.cop;
    for (uint32_t i = 0u; i < 4u; i++) {
        s->aud[i] = a->audio.voice[i].pointer;
    }
    memcpy(&s->blit, &a->blit, sizeof(s->blit));
}

/* Whoever moved. */
static uint32_t who(const seen_t *was, const seen_t *now, uint32_t *which)
{
    uint32_t n = 0u;
    uint32_t it = NOBODY;

    for (uint32_t i = 0u; i < 8u; i++) {
        if (was->bpl[i] != now->bpl[i]) {
            n++;
            it = PLANE;
            *which = i;
        }
        if (was->spr[i] != now->spr[i]) {
            n++;
            it = SPRITE;
            *which = i;
        }
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        if (was->aud[i] != now->aud[i]) {
            n++;
            it = AUDIO;
            *which = i;
        }
    }
    if (was->dsk != now->dsk) {
        n++;
        it = DISK;
    }
    if (was->cop != now->cop || was->cop_state != now->cop_state) {
        n++;
        it = COPPER;
    }
    if (memcmp(&was->blit, &now->blit, sizeof(was->blit)) != 0) {
        n++;
        it = BLITTER;
    }
    CHECK(n <= 1u);
    return it;
}

static uint32_t mem(uint32_t addr)
{
    return (uint32_t)a->chip[addr & a->mask] << 8 | a->chip[(addr & a->mask) + 1u];
}

static uint64_t several(uint32_t addr, uint32_t words)
{
    uint64_t v = 0u;

    addr -= addr % (2u * words);
    for (uint32_t i = 0u; i < words; i++) {
        v |= (uint64_t)mem(addr + 2u * i) << (48u - 16u * i);
    }
    return v;
}

/* ------------------------------------------------------------------ */

#define LIST 0x7E000u

/* Everything still, at the start of a line that is not the first. */
static void still(amiga_chips_t chips)
{
    agnus_t *const g = &a->agnus;

    a->chips = chips;
    amiga_denise_init(&a->denise, chips);
    amiga_reg_write(a, 0x096u, 0x7FFFu);
    amiga_reg_write(a, 0x09Au, 0x7FFFu);
    g->fmode = 0u; /* the last one's, which these may not have */
    g->high_counts = false;
    amiga_reg_write(a, 0x100u, 0u);
    amiga_blit_reset(&a->blit);
    g->h = 0u;
    g->v = 100u;
    g->window = false;
    g->took = false;
    g->starved = 0u;
    g->stolen = 0u;
    g->cop = AMIGA_COP_STOPPED;
    a->disk.on = false;
    a->disk.held = 0u;
    a->disk.at = g->at;
    for (uint32_t i = 0u; i < 4u; i++) {
        a->audio.voice[i].request = false;
    }
    for (uint32_t i = 0u; i < 8u; i++) {
        g->spr[i].pos = 0xF000u; /* a line it does not come to */
        g->spr[i].ctl = 0xF100u;
        g->spr[i].on = false;
    }
}

static void test_slots(void)
{
    static const uint8_t k_words[4] = {1u, 2u, 2u, 4u};
    turn_t t[SLOTS];
    uint32_t ends[8];
    bool whole[8];
    uint32_t cut = 0u;
    uint32_t n[8] = {0u}; /* turns seen, of each kind */
    uint32_t odd = 0u;

    fresh("");
    for (uint32_t i = 0u; i < a->chip_size; i++) {
        a->chip[i] = (uint8_t)rnd();
    }
    for (uint32_t i = 0u; i < 0x1000u; i += 4u) { /* moves to a colour */
        put16(&a->chip[LIST + i], 0x0180u + 2u * below(32u));
    }
    for (uint32_t round = 0u; round < 6000u; round++) {
        const amiga_chips_t chips = (amiga_chips_t)(round % 3u);
        agnus_t *const g = &a->agnus;
        uint32_t pt[8], sp[8], mod[2];
        uint32_t fmode = 0u;
        uint32_t con0 = 0u;
        uint32_t bpu = below(9u);
        line_t l;
        uint32_t bad = 0u;
        uint32_t stolen = 0u;
        bool took = false;

        still(chips);
        c->pc = 0x1000u; /* it would have each even slot */
        memset(&l, 0, sizeof(l));
        l.mode = below((chips == AMIGA_OCS) ? 2u : 3u);
        l.open = below(8u) != 0u;
        l.strt = (below(3u) == 0u) ? below(64u) * 4u : 0x30u + 4u * below(5u);
        l.stop = (below(3u) == 0u) ? below(64u) * 4u : 0xC0u + 4u * below(6u);
        if (chips == AMIGA_AGA) {
            fmode = below(16u);
        }
        l.words = k_words[fmode & 3u];
        l.spr_words = k_words[fmode >> 2 & 3u];
        if (chips != AMIGA_AGA && bpu == 8u) {
            bpu = 0u;
        }
        l.planes = (chips != AMIGA_AGA && bpu == 7u) ? 4u : bpu;
        con0 = (bpu & 7u) << 12 | (bpu & 8u) << 1 | ((l.mode == 1u) ? 0x8000u : 0u) |
               ((l.mode == 2u) ? 0x0040u : 0u);
        amiga_reg_write(a, 0x1FCu, (uint16_t)fmode);
        con0 |= rnd() & ((chips == AMIGA_OCS) ? 0x0E4Fu : 0x0E0Fu);
        con0 |= (chips == AMIGA_AGA) ? 0u : rnd() & 0x0010u;
        amiga_reg_write(a, 0x100u, (uint16_t)con0);
        amiga_reg_write(a, 0x092u, (uint16_t)(l.strt | below(4u)));
        amiga_reg_write(a, 0x094u, (uint16_t)(l.stop | below(4u)));
        for (uint32_t i = 0u; i < 2u; i++) {
            mod[i] = rnd() & 0xFFFEu;
            amiga_reg_write(a, 0x108u + 2u * i, (uint16_t)mod[i]);
        }
        for (uint32_t i = 0u; i < 8u; i++) {
            pt[i] = below(0x3C000u) * 2u;
            sp[i] = below(0x3C000u) * 2u;
            amiga_reg_write(a, 0x0E0u + 4u * i, (uint16_t)(pt[i] >> 16));
            amiga_reg_write(a, 0x0E2u + 4u * i, (uint16_t)pt[i]);
            amiga_reg_write(a, 0x120u + 4u * i, (uint16_t)(sp[i] >> 16));
            amiga_reg_write(a, 0x122u + 4u * i, (uint16_t)sp[i]);
        }
        l.sprites = (below(2u) != 0u) ? rnd() & 0xFFu : 0u;
        for (uint32_t i = 0u; i < 8u; i++) {
            g->spr[i].on = (l.sprites >> i & 1u) != 0u;
        }
        l.disk = below(4u);
        if (l.disk != 0u) {
            a->disk.on = true;
            a->disk.len = 0x8000u;
            a->disk.left = 100u;
            a->disk.pt = 0x7F000u;
            a->disk.held = l.disk;
        }
        l.audio = below(16u);
        for (uint32_t i = 0u; i < 4u; i++) {
            a->audio.voice[i].request = (l.audio >> i & 1u) != 0u;
            a->audio.voice[i].on = true;
            a->audio.voice[i].state = AMIGA_VOICE_FIRST;
            a->audio.voice[i].length = 100u;
            a->audio.voice[i].left = 100u;
            a->audio.voice[i].until = AMIGA_AUDIO_NEVER;
        }
        l.copper = below(3u) != 0u;
        if (l.copper) {
            a->agnus.cop = AMIGA_COP_FIRST;
            a->agnus.cop_pc = LIST;
        }
        l.blitter = below(3u) != 0u;
        if (l.blitter) { /* A alone, and every slot moves it on */
            a->blit.con0 = 0x0800u;
            a->blit.con1 = 0u;
            a->blit.first = 0xFFFFu;
            amiga_blit_start(&a->blit, 64u, 1000u);
        }
        a->agnus.dmacon = 0x03FFu | AMIGA_DMA_NASTY;
        /* and each with its own switch off, one time in many */
        if (below(6u) == 0u) {
            const uint32_t off = below(6u);

            a->agnus.dmacon &= (uint16_t)~(
                (const uint16_t[]){AMIGA_DMA_BPL, AMIGA_DMA_COP, AMIGA_DMA_BLT,
                                   AMIGA_DMA_SPR, AMIGA_DMA_DSK, AMIGA_DMA_ON}[off]);
            l.open = l.open && off != 0u && off != 5u;
            l.copper = l.copper && off != 1u && off != 5u;
            l.blitter = l.blitter && off != 2u && off != 5u;
            l.sprites = (off == 3u || off == 5u) ? 0u : l.sprites;
            l.disk = (off == 4u || off == 5u) ? 0u : l.disk;
        }
        expect(&l, t, ends, whole);
        /* the vertical window is asked as the line begins */
        amiga_reg_write(a, 0x08Eu, (uint16_t)(l.open ? 100u << 8 : 101u << 8));
        amiga_reg_write(a, 0x090u, (uint16_t)(200u << 8));
        for (uint32_t h = 0u; h < SLOTS; h++) {
            seen_t was, now;
            uint32_t which = 0u;
            uint32_t it;

            look(&was);
            CHECK_EQ(g->h, h);
            agnus_run(a, g->at + 1u);
            look(&now);
            it = who(&was, &now, &which);
            n[(t[h].who == REFRESH) ? NOBODY : t[h].who]++;
            if (it != ((t[h].who == REFRESH) ? (uint32_t)NOBODY : t[h].who) ||
                (it != NOBODY && it != DISK && it != COPPER && it != BLITTER &&
                 which != t[h].which)) {
                if (bad++ == 0u) {
                    printf("round %u, slot %02x: %u/%u, not %u/%u (chips %u mode %u "
                           "planes %u words %u %02x-%02x)\n",
                           round, h, it, which, t[h].who, t[h].which, chips, l.mode,
                           l.planes, l.words, l.strt, l.stop);
                }
            }
            if (h % 2u == 0u) {
                stolen += (it == NOBODY && h != SLOTS - 1u) ? 0u : took ? 4u : 3u;
                took = it != NOBODY;
            }
            if (h < SLOTS - 1u && !l.blitter) {
                CHECK_EQ(g->stolen, stolen);
            }
            if (it == AUDIO) {
                CHECK_EQ(a->audio.voice[which].data, mem(was.aud[which]));
            } else if (it == PLANE) {
                CHECK_EQ64(a->denise.plane[which], several(was.bpl[which], l.words));
            } else if (it == SPRITE) {
                CHECK_EQ64(a->denise.sprite[which].data[(h >> 1 & 1u) ^ 0u],
                           several(was.spr[which], l.spr_words));
                CHECK_EQ(now.spr[which] - was.spr[which], 2u * l.spr_words);
            }
        }
        CHECK_EQ(bad, 0u);
        for (uint32_t i = 0u; i < 8u; i++) {
            const uint32_t m = (uint32_t)(int32_t)(int16_t)mod[i & 1u];

            CHECK_EQ(g->bplpt[i],
                     pt[i] + 2u * l.words * ends[i] + (whole[i] ? m : 0u));
            cut += (ends[i] != 0u && !whole[i]) ? 1u : 0u;
        }
        odd += (ends[0] != 0u) ? 1u : 0u;
        if (bad != 0u) {
            break;
        }
    }
    for (uint32_t i = 0u; i < 8u; i++) {
        CHECK(i == REFRESH || n[i] > 2000u);
    }
    CHECK(odd > 3000u);
    CHECK(cut > 20u && cut < 2000u);
}

/* ------------------------------------------------------------------ */
/* Sprites, down a frame                                               */
/* ------------------------------------------------------------------ */

/* Each sprite's list -- where it is, its rows, where it is next -- is gone
 * through at the lines it says and at no others. */
static void test_sprites(void)
{
    for (uint32_t round = 0u; round < 60u; round++) {
        const uint32_t first = (round % 4u == 3u) ? 20u : 25u;
        const uint32_t lines = (round % 4u == 3u) ? 262u : 312u;
        uint32_t base[8];
        /* the words each has had after each line */
        static uint32_t want[8][320];
        agnus_t *g;
        uint32_t rows = 0u;

        fresh((round % 4u == 3u) ? "ntsc" : "");
        g = &a->agnus;
        still((amiga_chips_t)(round % 3u));
        a->pal = first == 25u;
        g->lof = false;
        g->v = 0u;
        for (uint32_t n = 0u; n < 8u; n++) {
            uint32_t at = 0x10000u + 0x4000u * n;
            uint32_t v = first + 1u + below(40u);
            uint32_t had = 0u;

            base[n] = at;
            for (uint32_t l = 0u; l < 320u; l++) {
                want[n][l] = 0u;
            }
            want[n][first] = 2u;
            for (;;) {
                const uint32_t high = (below(3u) == 0u) ? 1u + below(60u) : 1u + below(8u);

                if (v + high >= lines - 2u || below(12u) == 0u) {
                    put16(&a->chip[at], 0u);
                    put16(&a->chip[at + 2u], 0u);
                    break;
                }
                put16(&a->chip[at], (v & 0xFFu) << 8 | below(256u));
                put16(&a->chip[at + 2u], ((v + high) & 0xFFu) << 8 | (v >> 8) << 2 |
                                             ((v + high) >> 8) << 1 | below(2u));
                at += 4u;
                for (uint32_t r = 0u; r < 2u * high; r++) {
                    put16(&a->chip[at], rnd());
                    at += 2u;
                }
                for (uint32_t l = v; l < v + high; l++) {
                    want[n][l] += 2u;
                    rows++;
                }
                want[n][v + high] += 2u;
                v += high + 1u + below(20u);
            }
            for (uint32_t l = 0u; l < 320u; l++) {
                had += want[n][l];
                want[n][l] = had;
            }
            amiga_reg_write(a, 0x120u + 4u * n, (uint16_t)(base[n] >> 16));
            amiga_reg_write(a, 0x122u + 4u * n, (uint16_t)base[n]);
        }
        g->dmacon = AMIGA_DMA_ON | AMIGA_DMA_SPR;
        CHECK_EQ(agnus_lines(a), lines);
        CHECK_EQ(agnus_first_line(a), first);
        for (uint32_t l = 0u; l < lines; l++) {
            CHECK_EQ(g->v, l);
            agnus_run(a, g->at + SLOTS + ((first == 20u) ? l & 1u : 0u));
            CHECK_EQ(g->h, 0u);
            for (uint32_t n = 0u; n < 8u; n++) {
                CHECK_EQ((g->sprpt[n] - base[n]) / 2u, want[n][l]);
                if (l == first) { /* and the other chip has been told */
                    CHECK_EQ(a->denise.sprite[n].pos, mem(base[n]));
                    CHECK_EQ(a->denise.sprite[n].ctl, mem(base[n] + 2u));
                }
            }
        }
        CHECK_EQ(g->v, 0u);
        CHECK(rows > 100u);
    }
}

/* ------------------------------------------------------------------ */
/* The Copper                                                          */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t at; /* slots from the list's beginning */
    uint32_t n;
    uint32_t v;
} set_t;

typedef struct {
    const turn_t *t; /* who is in the way, in every line */
    uint32_t v, h;
    uint64_t at;
} beam_t;

/* The next even slot that is nobody's; it is had, and the beam past it. */
static void free_slot(beam_t *b, uint32_t *v, uint32_t *h)
{
    for (;;) {
        const bool good = b->h % 2u == 0u && (b->t[b->h].who == COPPER);

        *v = b->v;
        *h = b->h;
        b->at++;
        if (++b->h == SLOTS) {
            b->h = 0u;
            b->v++;
        }
        if (good) {
            return;
        }
    }
}

/* Field by field, where the chip's is one number. */
static bool there(uint32_t v, uint32_t h, uint32_t ir1, uint32_t ir2)
{
    const uint32_t ve = (ir2 >> 8 & 0x7Fu) | 0x80u;
    const uint32_t he = ir2 & 0xFEu;
    const uint32_t vp = ir1 >> 8;
    const uint32_t hp = ir1 & 0xFEu;

    v &= 0xFFu;
    if ((v & ve) != (vp & ve)) {
        return (v & ve) > (vp & ve);
    }
    return (h & he) >= (hp & he);
}

static void test_copper(void)
{
    turn_t t[SLOTS];
    uint32_t ends[8];
    bool whole[8];
    uint32_t skipped = 0u, waited = 0u, moved = 0u;

    fresh("");
    for (uint32_t round = 0u; round < 1500u; round++) {
        agnus_t *const g = &a->agnus;
        const uint32_t v0 = 60u + below(230u);
        const uint32_t insns = 4u + below(30u);
        static set_t want[64];
        uint32_t wants = 0u;
        uint32_t seen = 0u;
        beam_t b;
        line_t l;
        uint32_t v = v0;
        uint32_t end;
        bool skip = false;

        still(AMIGA_OCS);
        memset(&l, 0, sizeof(l));
        l.copper = true;
        l.open = below(2u) != 0u;
        l.planes = 1u + below(6u);
        l.words = 1u;
        l.strt = 0x38u;
        l.stop = 0xD0u;
        expect(&l, t, ends, whole);
        g->v = v0;
        g->window = l.open;
        amiga_reg_write(a, 0x08Eu, 0u);
        amiga_reg_write(a, 0x090u, 0x7F00u); /* the window stays as it is */
        amiga_reg_write(a, 0x092u, 0x38u);
        amiga_reg_write(a, 0x094u, 0xD0u);
        amiga_reg_write(a, 0x100u, (uint16_t)(l.planes << 12));
        b.t = t;
        b.v = v0;
        b.h = 0u;
        b.at = 0u;
        for (uint32_t i = 0u; i < insns; i++) {
            const uint32_t at = LIST + 4u * i;
            const uint32_t kind = below(8u);
            uint32_t ir1, ir2;
            uint32_t bv, bh;

            if (kind < 4u) {
                ir1 = 0x180u + 2u * (wants % 32u);
                ir2 = 0x800u | i;
            } else {
                /* somewhere near, by all the bits or by some */
                v += below(3u);
                ir1 = (v & 0xFFu) << 8 | below(0x72u) << 1 | 1u;
                ir2 = 0x8000u | ((below(2u) == 0u) ? 0x7F00u : below(128u) << 8) |
                      ((below(2u) == 0u) ? 0xFEu : below(128u) << 1);
                ir2 |= (kind == 7u) ? 1u : 0u;
            }
            put16(&a->chip[at], ir1);
            put16(&a->chip[at + 2u], ir2);
            free_slot(&b, &bv, &bh);
            free_slot(&b, &bv, &bh);
            if (kind < 4u) {
                if (!skip) {
                    want[wants].at = b.at;
                    want[wants].n = wants % 32u;
                    want[wants].v = ir2;
                    wants++;
                    moved++;
                } else {
                    skipped++;
                }
                skip = false;
            } else if (kind == 7u) {
                skip = there(bv, bh, ir1, ir2);
            } else {
                const uint64_t from = b.at;

                skip = false;
                do {
                    free_slot(&b, &bv, &bh);
                } while (!there(bv, bh, ir1, ir2) && b.at < 200u * SLOTS);
                waited += (b.at > from + 8u) ? 1u : 0u;
            }
        }
        end = LIST + 4u * insns;
        put16(&a->chip[end], 0xFFFFu);
        put16(&a->chip[end + 2u], 0xFFFEu);
        for (uint32_t i = 0u; i < 32u; i++) {
            a->denise.colour[i] = 0u;
        }
        g->cop_pc = LIST;
        g->cop = AMIGA_COP_FIRST;
        g->skip = false;
        g->dmacon = AMIGA_DMA_ON | AMIGA_DMA_COP | AMIGA_DMA_BPL;
        for (uint64_t s = 1u; s < 40u * SLOTS && seen < wants && want[seen].at < 40u * SLOTS;
             s++) {
            const uint32_t n = want[seen].n;
            const uint32_t was = a->denise.colour[n];

            if (g->v + 1u >= agnus_lines(a)) {
                break;
            }
            agnus_run(a, g->at + 1u);
            if (s < want[seen].at) {
                CHECK_EQ(a->denise.colour[n], was);
            } else {
                CHECK_EQ64(s, want[seen].at);
                CHECK_EQ(a->denise.colour[n], want[seen].v);
                if (a->denise.colour[n] != want[seen].v) {
                    printf("round %u: move %u of %u, slot %u\n", round, seen, wants,
                           (uint32_t)s);
                    return;
                }
                seen++;
            }
        }
    }
    CHECK(moved > 10000u && skipped > 100u && waited > 2000u);
}

/* One slot after another, until something is as it says. */
#define UNTIL(what, most)                                                      \
    do {                                                                       \
        uint32_t left_ = (most);                                               \
        while (!(what) && left_-- != 0u) {                                     \
            agnus_run(a, a->agnus.at + 1u);                                    \
        }                                                                      \
        CHECK(left_ != 0xFFFFFFFFu);                                           \
    } while (0)

static void list(uint32_t at, uint32_t n, const uint16_t *w)
{
    for (uint32_t i = 0u; i < n; i++) {
        put16(&a->chip[at + 2u * i], w[i]);
    }
}

static void test_copper_rules(void)
{
    agnus_t *g;

    fresh("");
    g = &a->agnus;
    regl(0x080u, 0x10000u);
    regl(0x084u, 0x12000u);
    reg(0x096u, 0x8280u);

    /* line 0 starts the first list again, wherever it was */
    list(0x10000u, 4u, (const uint16_t[]){0x0180u, 0x0111u, 0xFFFFu, 0xFFFEu});
    UNTIL(g->v == 100u, 80000u);
    a->denise.colour[0] = 0u;
    UNTIL(g->v == 0u && g->h == 1u, 80000u);
    CHECK_EQ(a->denise.colour[0], 0u);
    UNTIL(a->denise.colour[0] != 0u, 8u);
    CHECK_EQ(a->denise.colour[0], 0x111u);
    CHECK_EQ(g->h, 3u); /* its second word was in slot 2 */

    /* and a strobe the other, from the Copper too */
    list(0x12000u, 4u, (const uint16_t[]){0x0182u, 0x0222u, 0xFFFFu, 0xFFFEu});
    reg(0x08Au, 0u);
    UNTIL(a->denise.colour[1] == 0x222u, 20u);
    list(0x10000u, 4u, (const uint16_t[]){0x0182u, 0x0333u, 0x008Au, 0u});
    reg(0x088u, 0u);
    UNTIL(a->denise.colour[1] == 0x333u, 20u);
    UNTIL(a->denise.colour[1] == 0x222u, 20u);
    CHECK_EQ(g->cop_pc, 0x12004u);

    /* a register below 80 stops it; from 40 on with COPCON's leave, and the
     * enhanced chips' has none that it may not then */
    for (uint32_t chips = 0u; chips < 2u; chips++) {
        for (uint32_t danger = 0u; danger < 2u; danger++) {
            static const uint16_t k_reg[] = {0x03Eu, 0x040u, 0x07Eu, 0x080u, 0x000u};

            for (uint32_t i = 0u; i < 5u; i++) {
                const uint32_t from = (danger == 0u) ? 0x80u : (chips == 0u) ? 0x40u : 0u;

                a->chips = (amiga_chips_t)chips;
                reg(0x02Eu, 2u * danger);
                CHECK(g->danger == (danger != 0u));
                a->blit.con0 = 0u;
                a->disk.sync = 0u;
                a->denise.colour[2] = 0u;
                g->coplc[0] = 0x10000u;
                list(0x10000u, 6u, (const uint16_t[]){k_reg[i], 0x0001u, 0x0184u, 0x0444u,
                                                      0xFFFFu, 0xFFFEu});
                reg(0x088u, 0u);
                agnus_run(a, g->at + 40u);
                CHECK_EQ(a->denise.colour[2], (k_reg[i] >= from) ? 0x444u : 0u);
                CHECK_EQ(a->blit.con0, (k_reg[i] == 0x040u && from <= 0x40u) ? 1u : 0u);
                CHECK_EQ(a->disk.sync, (k_reg[i] == 0x07Eu && from <= 0x40u) ? 1u : 0u);
                CHECK_EQ(g->coplc[0], (k_reg[i] == 0x080u) ? 0x10000u : 0x10000u);
            }
        }
    }
    a->chips = AMIGA_OCS;
    reg(0x02Eu, 0u);
    regl(0x080u, 0x10000u);

    /* a wait that is for the blitter as well */
    for (uint32_t bfd = 0u; bfd < 2u; bfd++) {
        a->denise.colour[3] = 0u;
        list(0x10000u, 6u, (const uint16_t[]){0x0001u, (uint16_t)(bfd << 15), 0x0186u, 0x555u,
                                              0xFFFFu, 0xFFFEu});
        reg(0x096u, 0x8240u);
        a->blit.con0 = 0x0800u;
        amiga_blit_start(&a->blit, 64u, 10u);
        reg(0x088u, 0u);
        agnus_run(a, g->at + 20u);
        CHECK(a->blit.busy);
        CHECK_EQ(a->denise.colour[3], (bfd != 0u) ? 0x555u : 0u);
        /* and a skip */
        list(0x10000u, 8u, (const uint16_t[]){0x0001u, (uint16_t)(bfd << 15 | 1u), 0x0188u,
                                              0x600u | (uint16_t)bfd, 0x018Au, 0x700u,
                                              0xFFFFu, 0xFFFEu});
        a->denise.colour[4] = a->denise.colour[5] = 0u;
        reg(0x088u, 0u);
        agnus_run(a, g->at + 24u);
        CHECK(a->blit.busy);
        CHECK_EQ(a->denise.colour[4], (bfd != 0u) ? 0u : 0x600u);
        CHECK_EQ(a->denise.colour[5], 0x700u);
        UNTIL(!a->blit.busy, 2000u);
        UNTIL(g->cop == AMIGA_COP_WAIT, 100u);
    }
    /* without its DMA it is where it was, and goes on from there */
    list(0x10000u, 4u, (const uint16_t[]){0x018Cu, 0x0888u, 0xFFFFu, 0xFFFEu});
    reg(0x096u, 0x0080u);
    reg(0x088u, 0u);
    agnus_run(a, g->at + 100u);
    CHECK_EQ(a->denise.colour[6], 0u);
    reg(0x096u, 0x8080u);
    agnus_run(a, g->at + 10u);
    CHECK_EQ(a->denise.colour[6], 0x888u);

    /* the slot in which a wait is over is its own, and none before */
    still(AMIGA_OCS);
    list(0x10000u, 6u, (const uint16_t[]){(uint16_t)(g->v << 8 | 0x81u), 0xFFFEu, 0x018Eu, 1u,
                                          0xFFFFu, 0xFFFEu});
    g->dmacon = AMIGA_DMA_ON | AMIGA_DMA_COP | AMIGA_DMA_BLT | AMIGA_DMA_NASTY;
    agnus_jump(a, 0u);
    a->blit.con0 = 0x0E00u; /* it takes what there is */
    amiga_blit_start(&a->blit, 64u, 100u);
    for (uint32_t h = 0u; h < 0x90u; h++) {
        amiga_blit_t was;

        memcpy(&was, &a->blit, sizeof(was));
        agnus_run(a, g->at + 1u);
        CHECK_EQ(memcmp(&was, &a->blit, sizeof(was)) == 0,
                 h == 0u || h == 1u || h == 2u || h == 3u || h == 5u || h == 0x80u ||
                     h == 0x82u || h == 0x84u || h == 0x86u || h == 0x88u);
    }
    CHECK_EQ(a->denise.colour[7], 1u);

    /* and it stops with the machine */
    agnus_reset(a);
    CHECK(!a->blit.busy);
    CHECK(g->lof);
    CHECK_EQ(g->dmacon, 0u);
    CHECK(g->cop == AMIGA_COP_STOPPED);
}

/* ------------------------------------------------------------------ */
/* The blitter and the processor                                       */
/* ------------------------------------------------------------------ */

static void test_sharing(void)
{
    agnus_t *g;

    fresh("");
    g = &a->agnus;
    for (uint32_t nasty = 0u; nasty < 2u; nasty++) {
        for (uint32_t where = 0u; where < 4u; where++) {
            static const uint32_t k_pc[] = {0x1000u, 0xC01000u, 0xFC0020u, 0x200000u};
            const bool shares = nasty == 0u && where < 2u;
            uint32_t given = 0u;
            uint32_t run = 0u;
            uint32_t longest = 0u;

            still(AMIGA_OCS);
            c->pc = k_pc[where];
            g->dmacon = (uint16_t)(AMIGA_DMA_ON | AMIGA_DMA_BLT |
                                   ((nasty != 0u) ? AMIGA_DMA_NASTY : 0u));
            a->blit.con0 = 0x0E00u; /* A, B and C: no slot is left over */
            amiga_blit_start(&a->blit, 64u, 1000u);
            g->stolen = 0u;
            agnus_run(a, g->at + 20u);
            for (uint32_t i = 20u; i < 220u; i++) {
                amiga_blit_t was;

                memcpy(&was, &a->blit, sizeof(was)); /* and what pads it */
                agnus_run(a, g->at + 1u);
                if (memcmp(&was, &a->blit, sizeof(was)) == 0) {
                    CHECK_EQ(i & 1u, 0u); /* only the processor's own */
                    given++;
                    run = 0u;
                } else {
                    run++;
                    longest = (run > longest) ? run : longest;
                }
            }
            CHECK_EQ(given, shares ? 50u : 0u); /* one in four */
            CHECK_EQ(longest, shares ? 3u : 200u);
            /* it pays for what it did not get, if it wanted it; and the
             * blitter's first slot, an even one, is to get going */
            CHECK_EQ(g->stolen, (where >= 2u) ? 0u : shares ? 55u * 3u : 109u * 4u - 1u);
        }
    }
    /* whose bus is it that it runs from? */
    {
        static const struct {
            uint32_t pc;
            bool theirs;
        } k[] = {{0u, true},         {0x1FFFFEu, true},  {0x200000u, false}, {0xBFFFFEu, false},
                 {0xC00000u, true},  {0xD7FFFEu, true},  {0xD80000u, false}, {0xFC0000u, false}};

        for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
            still(AMIGA_OCS);
            c->pc = k[i].pc;
            g->dmacon = AMIGA_DMA_ON | AMIGA_DMA_BLT | AMIGA_DMA_NASTY;
            a->blit.con0 = 0x0E00u;
            amiga_blit_start(&a->blit, 64u, 100u);
            agnus_run(a, g->at + 50u);
            CHECK_EQ(g->stolen, k[i].theirs ? 24u * 4u - 1u : 0u);
            /* and a blitter that may not, or none, takes nothing */
            g->dmacon = (uint16_t)(AMIGA_DMA_ON | AMIGA_DMA_NASTY);
            g->stolen = 0u;
            agnus_run(a, g->at + 50u);
            CHECK_EQ(g->stolen, 0u);
        }
    }
    /* it says when it is done */
    still(AMIGA_OCS);
    g->dmacon = AMIGA_DMA_ON | AMIGA_DMA_BLT;
    a->blit.con0 = 0x0E00u;
    a->intreq = 0u;
    amiga_blit_start(&a->blit, 4u, 4u);
    for (uint32_t i = 0u; i < 100u; i++) {
        agnus_run(a, g->at + 1u);
        CHECK_EQ(a->intreq, a->blit.busy ? 0u : 0x0040u);
    }
    CHECK(!a->blit.busy);
    /* the slot it leaves is an even one, wherever it began */
    for (uint32_t from = 0x40u; from < 0x48u; from++) {
        uint32_t last = 0u;

        still(AMIGA_OCS);
        g->h = from;
        c->pc = 0x1000u;
        g->dmacon = AMIGA_DMA_ON | AMIGA_DMA_BLT;
        a->blit.con0 = 0x0E00u;
        amiga_blit_start(&a->blit, 64u, 100u);
        agnus_run(a, g->at + 1u);
        while (g->h < 0xE0u) {
            const uint32_t h = g->h;
            amiga_blit_t was;

            memcpy(&was, &a->blit, sizeof(was));
            agnus_run(a, g->at + 1u);
            if (memcmp(&was, &a->blit, sizeof(was)) == 0) {
                CHECK_EQ(h & 1u, 0u);
                CHECK(last == 0u || h == last + 4u);
                CHECK(last != 0u || h - from <= 5u);
                last = h;
            }
        }
        CHECK(last > 0xD8u);
    }
    /* an access of a register is for the first slot it can have */
    still(AMIGA_OCS);
    c->pc = 0x1000u;
    CHECK(agnus_wait(a) <= 2u);
    CHECK_EQ(g->h, 1u);
    CHECK_EQ(agnus_wait(a), 2u);
    CHECK_EQ(g->h, 3u);
    g->dmacon = AMIGA_DMA_ON | AMIGA_DMA_BLT | AMIGA_DMA_NASTY;
    a->blit.con0 = 0x0E00u;
    amiga_blit_start(&a->blit, 20u, 5u);
    agnus_run(a, g->at + 4u); /* its first slot is to get going */
    {
        const uint32_t slots = agnus_wait(a);

        CHECK(!a->blit.busy);
        CHECK(slots >= 300u && slots < 310u);
        CHECK_EQ(g->stolen, 0u); /* it is told, and does not pay twice */
    }
    /* from a ROM it wants the bus as well, when it is after a register: the
     * blitter lets it, after three */
    for (uint32_t from = 0x40u; from < 0x48u; from++) {
        still(AMIGA_OCS);
        c->pc = 0xFC0020u;
        g->h = from;
        g->dmacon = AMIGA_DMA_ON | AMIGA_DMA_BLT;
        a->blit.con0 = 0x0E00u;
        amiga_blit_start(&a->blit, 64u, 100u);
        agnus_run(a, g->at + 4u);
        CHECK(agnus_wait(a) <= 5u);
        CHECK(a->blit.busy);
        CHECK_EQ(g->h & 1u, 1u); /* it was an even one */
    }
    /* a Copper that does nothing but move takes them all, for ever; but not
     * the odd ones, of which some are free */
    for (uint32_t from = 0u; from < SLOTS; from++) {
        still(AMIGA_OCS);
        for (uint32_t i = 0u; i < 0x2000u; i += 4u) {
            put32(&a->chip[0x10000u + i], 0x01800123u);
        }
        c->pc = 0xFC0020u;
        g->dmacon = AMIGA_DMA_ON | AMIGA_DMA_COP;
        g->cop = AMIGA_COP_FIRST;
        g->cop_pc = 0x10000u;
        g->h = from;
        {
            const uint32_t slots = agnus_wait(a);
            const uint32_t was = (from + slots - 1u) % SLOTS;

            /* the last of a line is for refresh, and so are three of the next's */
            CHECK((slots == 2u + (from & 1u) && was == from + slots - 1u && was % 2u == 1u &&
                   was >= 7u) ||
                  (from <= 5u && was == 7u) || (from >= 224u && was == 7u));
        }
    }
    /* six planes of low resolution take two of its four in eight slots, four
     * none; and four of high resolution all */
    for (uint32_t i = 0u; i < 3u; i++) {
        static const uint16_t k_con[] = {0x4000u, 0x6000u, 0xC000u};
        static const uint32_t k_stolen[] = {3u, 3u + 40u * 3u, 3u + 80u * 4u - 1u};

        still(AMIGA_OCS);
        c->pc = 0x1000u;
        g->dmacon = AMIGA_DMA_ON | AMIGA_DMA_BPL;
        g->window = true;
        reg(0x08Eu, 0u);
        reg(0x090u, 0u);
        reg(0x092u, 0x38u);
        reg(0x094u, 0xD0u);
        reg(0x100u, k_con[i]);
        g->h = 0u;
        g->took = false;
        g->stolen = 0u;
        {
            const uint64_t cycles = c->cycles;

            agnus_run(a, g->at + SLOTS - 1u);
            CHECK_EQ(g->stolen, k_stolen[i] - 3u);
            agnus_run(a, g->at + 1u);
            CHECK_EQ(g->stolen, 0u);
            CHECK_EQ64(c->cycles - cycles, k_stolen[i]);
        }
    }
}

/* ------------------------------------------------------------------ */
/* What comes next                                                     */
/* ------------------------------------------------------------------ */

/* The Copper's interrupt is never earlier than what was said to come next,
 * from any moment, of any list. */
#define HEARD ((a->intreq & a->intena & 0x3FFFu) != 0u)

static void test_next(void)
{
    uint32_t raised = 0u;
    uint32_t steps = 0u;
    uint32_t blits = 0u;

    g_seed = 7u; /* for the count below */
    fresh("");
    for (uint32_t round = 0u; round < 700u; round++) {
        agnus_t *const g = &a->agnus;
        const uint32_t v0 = 1u + below(300u);
        uint32_t v = v0;

        still(AMIGA_OCS);
        g->v = v0;
        for (uint32_t i = 0u; i < 80u; i++) {
            const uint32_t kind = below(10u);
            uint32_t ir1 = 0x180u;
            uint32_t ir2 = i;

            if (kind == 0u) {
                ir1 = 0x09Cu; /* the interrupt */
                ir2 = 0x8010u;
            } else if (kind == 1u && below(3u) == 0u) {
                ir1 = 0x088u + (rnd() & 2u); /* to the other list */
            } else if (kind == 6u && below(3u) == 0u) {
                ir1 = 0x058u; /* a blit of three words, and it says so */
                ir2 = 3u << 6 | 1u;
            } else if (kind == 7u && below(3u) == 0u) {
                ir1 = 0x09Au; /* one that has waited is let through */
                ir2 = 0x8004u;
            } else if (kind < 5u) {
                v += (below(3u) == 0u) ? below(6u) : 0u;
                ir1 = (v & 0xFFu) << 8 | below(0x72u) << 1 | 1u;
                ir2 = (below(4u) != 0u) ? 0xFFFEu
                                        : ((rnd() & 0x7FFEu) | (rnd() & 0x8000u));
                if (below(6u) == 0u) {
                    ir1 = 0xFFDFu; /* past line 255 */
                    ir2 = 0xFFFEu;
                }
            } else if (kind == 5u) {
                ir1 = (v & 0xFFu) << 8 | below(0x72u) << 1 | 1u;
                ir2 = 0xFFFFu;
            }
            put16(&a->chip[LIST + 4u * i], ir1);
            put16(&a->chip[LIST + 4u * i + 2u], ir2);
        }
        list(0x10000u, 4u, (const uint16_t[]){0x09Cu, 0x8010u, 0xFFFFu, 0xFFFEu});
        g->coplc[0] = 0x10000u;
        g->coplc[1] = 0x10000u;
        g->cop_pc = LIST;
        g->cop = AMIGA_COP_FIRST;
        g->skip = false;
        a->intreq = 1u << AMIGA_INT_SOFT;
        a->intena = 1u << AMIGA_INT_COPER | 1u << AMIGA_INT_BLIT | 1u << AMIGA_INT_INTEN;
        a->blit.con0 = 0x0800u;
        g->dmacon = AMIGA_DMA_ON | AMIGA_DMA_COP | AMIGA_DMA_BLT;
        if (below(3u) == 0u) {
            a->blit.con0 = 0x0800u;
            amiga_blit_start(&a->blit, 10u, 1u + below(30u));
        }
        agnus_run(a, g->at + below(100u));
        CHECK_EQ64((a->intena = (uint16_t)(a->intena & 0x3FFFu), agnus_next(a)),
                   (a->blit.busy && g->h + 4u < SLOTS) ? g->at + 4u : g->at + SLOTS - g->h);
        a->intena |= 1u << AMIGA_INT_INTEN;
        for (uint32_t n = 0u; n < 60u && !HEARD; n++) {
            const uint64_t next = agnus_next(a);
            const uint64_t end = g->at + SLOTS - g->h;

            CHECK(!a->blit.busy || next <= g->at + 4u);
            CHECK(next > g->at && next <= end);
            steps++;
            while (g->at + 1u < next) {
                agnus_run(a, g->at + 1u);
                /* a blitter that is done may be heard of four slots later */
                CHECK(!HEARD || (a->intreq == (1u << AMIGA_INT_BLIT | 1u << AMIGA_INT_SOFT) &&
                                 next <= g->at + 4u));
                blits += HEARD ? 1u : 0u;
                if (HEARD && (a->intreq & 1u << AMIGA_INT_BLIT) == 0u) {
                    printf("round %u: at %02x:%02x, %u slots before it was said\n", round,
                           g->v, g->h, (uint32_t)(next - g->at));
                    return;
                }
            }
            agnus_run(a, next);
        }
        raised += HEARD ? 1u : 0u;
    }
    CHECK(raised > 400u);
    CHECK(blits > 20u);
    CHECK(steps < 15900u); /* and it is not asked more often than that */
    /* and a frame's first slot is one, for its interrupt */
    still(AMIGA_OCS);
    a->agnus.v = 0u;
    CHECK_EQ64(agnus_next(a), a->agnus.at + 1u);
    a->agnus.v = 1u;
    CHECK_EQ64(agnus_next(a), a->agnus.at + SLOTS);
}

/* ------------------------------------------------------------------ */
/* Lines and frames                                                    */
/* ------------------------------------------------------------------ */

/* So many lines from the nth on, in slots: "All lines are not the same length
 * in NTSC. Every other line is a long line (228 color clocks)". */
static uint32_t slots(bool ntsc, uint32_t from, uint32_t lines)
{
    return lines * SLOTS + (ntsc ? (from + lines) / 2u - from / 2u : 0u);
}

static void test_frames(void)
{
    static const struct {
        const char *with;
        uint32_t lines;
        uint32_t rows;
    } k[] = {{"", 313u, 568u}, {"ntsc", 263u, 480u}};

    for (uint32_t i = 0u; i < 2u; i++) {
        agnus_t *g;
        uint64_t at;

        fresh(k[i].with);
        g = &a->agnus;
        UNTIL(g->frames == 1u, 80000u);
        CHECK_EQ64(g->at, slots(i == 1u, 0u, k[i].lines));
        CHECK_EQ(g->v, 0u);
        /* it interrupts as a frame begins, and once */
        amiga_reg_write(a, 0x09Cu, 0x7FFFu);
        CHECK_EQ(amiga_reg_read(a, 0x01Eu), 0u);
        agnus_run(a, g->at + 1u);
        CHECK_EQ(amiga_reg_read(a, 0x01Eu), 0x0020u);
        amiga_reg_write(a, 0x09Cu, 0x0020u);
        UNTIL(g->frames == 2u, 80000u);
        CHECK_EQ(amiga_reg_read(a, 0x01Eu), 0u);
        /* the same each time, or a long and a short one in turn */
        CHECK(g->lof);
        reg(0x100u, 0xFFFBu); /* every bit but the one */
        UNTIL(g->frames == 3u, 80000u);
        CHECK(g->lof);
        reg(0x100u, 4u);
        at = g->at - g->h; /* the write's own */
        CHECK_EQ(g->v, 0u);
        UNTIL(g->frames == 4u, 80000u);
        CHECK_EQ64(g->at - at, slots(i == 1u, 3u * k[i].lines, k[i].lines));
        CHECK(!g->lof);
        at = g->at;
        UNTIL(g->frames == 5u, 80000u);
        CHECK_EQ64(g->at - at, slots(i == 1u, 4u * k[i].lines, k[i].lines - 1u));
        CHECK(g->lof);
        CHECK_EQ(g_high, k[i].rows);
        /* a program can say which */
        reg(0x100u, 0u);
        reg(0x02Au, 0u);
        CHECK_EQ(rw(CHIPS + 0x004u) >> 15, 0u);
        reg(0x02Au, 0x8000u);
        CHECK_EQ(rw(CHIPS + 0x004u) >> 15, 1u);
    }
    /* the enhanced chips can be told to have every line alike, and the other
     * picture; and with a reset it is what it was made for again */
    for (uint32_t i = 0u; i < 3u; i++) {
        static const uint16_t k_told[3] = {0x0800u, 0x0000u, 0x0820u};
        static const uint32_t k_slots[3] = {263u * SLOTS, 0u, 313u * SLOTS};
        uint64_t at;

        fresh("ntsc,chips=ecs");
        UNTIL(a->agnus.frames == 1u, 80000u);
        CHECK(a->agnus.lol);
        reg(0x1DCu, k_told[i]);
        UNTIL(a->agnus.frames == 2u, 80000u);
        at = a->agnus.at;
        UNTIL(a->agnus.frames == 3u, 80000u);
        CHECK_EQ64(a->agnus.at - at,
                   (i == 1u) ? slots(true, 2u * 263u, 263u) : k_slots[i]);
        agnus_reset(a);
        CHECK(!a->pal);
        CHECK(!a->agnus.lol);
        a->agnus.frames = 0u;
        at = a->agnus.at;
        UNTIL(a->agnus.frames == 1u, 80000u);
        CHECK_EQ64(a->agnus.at - at, slots(true, 0u, 263u));
    }
    /* where the beam is */
    fresh("");
    UNTIL(a->agnus.v == 0x105u && a->agnus.h == 0x31u, 80000u);
    CHECK_EQ(amiga_reg_read(a, 0x006u), 0x0531u);
    CHECK_EQ(amiga_reg_read(a, 0x004u), 0x8001u);
}

/* The window opens and closes at its two lines, and no plane is fetched
 * outside it. */
static void test_window(void)
{
    static const struct {
        uint16_t strt, stop, high;
        bool later;
        uint16_t from, to; /* lines */
    } k[] = {
        {0x2C81u, 0x2CC1u, 0u, false, 44u, 300u}, /* the usual one */
        {0x2C81u, 0xF4C1u, 0u, false, 44u, 244u}, /* of 200 lines */
        {0x2C81u, 0x7FC1u, 0u, false, 44u, 312u}, /* 383: never */
        {0x2C81u, 0xF441u, 0u, false, 44u, 244u}, /* the low byte is another's */
        {0x2C81u, 0x80C1u, 0u, false, 44u, 128u},
        {0x2C81u, 0x40C1u, 0x0000u, true, 44u, 64u}, /* its high bits said */
        {0x0A81u, 0x2CC1u, 0x0101u, true, 266u, 300u},
        {0x0A81u, 0x2CC1u, 0x0101u, false, 10u, 300u}, /* and not heard */
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        uint32_t open = 0u;

        fresh("");
        a->chips = k[i].later ? AMIGA_ECS : AMIGA_OCS;
        reg(0x08Eu, k[i].strt);
        reg(0x090u, k[i].stop);
        reg(0x1E4u, k[i].high);
        reg(0x092u, 0x38u);
        reg(0x094u, 0xD0u);
        reg(0x100u, 0x1000u);
        reg(0x096u, 0x8300u);
        UNTIL(a->agnus.frames == 1u, 80000u);
        for (uint32_t v = 0u; v < 312u; v++) {
            const uint32_t was = a->agnus.bplpt[0];

            CHECK_EQ(a->agnus.v, v);
            agnus_run(a, a->agnus.at + SLOTS);
            CHECK_EQ(a->agnus.bplpt[0] - was, (v >= k[i].from && v < k[i].to) ? 40u : 0u);
            open += (a->agnus.bplpt[0] != was) ? 1u : 0u;
        }
        CHECK_EQ(open, (uint32_t)k[i].to - k[i].from);
    }
}

void test_amigaagnus(void)
{
    test_slots();
    test_sprites();
    test_copper();
    test_copper_rules();
    test_sharing();
    test_next();
    test_frames();
    test_window();
    memset(&g_io, 0, sizeof(g_io));
}
