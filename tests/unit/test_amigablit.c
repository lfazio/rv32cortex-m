/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_amigablit.c - the Amiga's blitter, asked another way round: here the
 * words of a rectangle are one tape of bits, moved along by the shift, and a
 * line is where its formula puts each dot. What it does in each slot of the
 * bus is the manual's table 6-2, copied as it is printed.
 */
#include "tests.h"

#include "../../src/frontend/m68k/amiga/amiga_blit.h"

#include <string.h>

#define CHIP 0x40000u
#define DESC 0x0002u
#define LINE 0x0001u

static uint8_t g_chip[CHIP];
static uint8_t g_want[CHIP];
static amiga_blit_t g_b;
static uint32_t g_wrote;
static bool g_wrong_word;

static uint32_t g_rand = 1u;

static uint32_t draw(uint32_t n)
{
    g_rand = g_rand * 1103515245u + 12345u;
    return (g_rand >> 12) % n;
}

/* Of both halves of a word, all the values that matter as often as others. */
static uint16_t any16(void)
{
    static const uint16_t k_some[8] = {0u,      0xFFFFu, 1u,      0x8000u,
                                       0x7FFFu, 0xFFFEu, 0xAAAAu, 0x00FFu};

    return (draw(4u) == 0u) ? k_some[draw(8u)]
                            : (uint16_t)(draw(256u) << 8 | draw(256u));
}

static uint32_t at(const uint8_t *chip, uint32_t addr)
{
    addr &= CHIP - 2u;
    return (uint32_t)chip[addr] << 8 | chip[addr + 1u];
}

static void set(uint8_t *chip, uint32_t addr, uint32_t v)
{
    addr &= CHIP - 2u;
    chip[addr] = (uint8_t)(v >> 8);
    chip[addr + 1u] = (uint8_t)v;
}

static void wrote(void *ctx, uint32_t addr)
{
    g_wrong_word = g_wrong_word || ctx != &g_wrote || addr >= CHIP || (addr & 1u) != 0u;
    g_wrote++;
}

static void fresh(void)
{
    memset(&g_b, 0xA5, sizeof(g_b));
    g_b.chip = g_chip;
    g_b.mask = CHIP - 2u;
    g_b.writes = wrote;
    g_b.ctx = &g_wrote;
    amiga_blit_reset(&g_b);
    CHECK(!g_b.busy && g_b.zero);
    g_wrote = 0u;
}

/* To the end; how many slots, and which it used, the first 32 of them. */
static uint32_t go(uint32_t *used)
{
    uint32_t n = 0u;

    *used = 0u;
    CHECK(!amiga_blit_slot(&g_b)); /* one, before it begins */
    while (g_b.busy && n < 10000000u) {
        const bool it = amiga_blit_slot(&g_b);

        if (n < 32u) {
            *used |= (it ? 1u : 0u) << n;
        }
        n++;
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* Rectangles                                                          */
/* ------------------------------------------------------------------ */

#define WORDS 512u

typedef struct {
    uint8_t bit[WORDS * 16u];
} tape_t;

static tape_t g_tape[4];

/* Every bit of what a channel feeds, in the order it goes in: from the left
 * going up in memory, from the right going down. */
static void lay(tape_t *t, uint32_t word, uint32_t v, bool down)
{
    for (uint32_t i = 0u; i < 16u; i++) {
        t->bit[16u * word + i] = (uint8_t)(v >> (down ? i : 15u - i) & 1u);
    }
}

static void rectangles(uint32_t rounds)
{
    uint32_t wrong = 0u;
    uint32_t zeros = 0u;

    for (uint32_t round = 0u; round < rounds; round++) {
        const uint32_t w = 1u + draw(8u);
        const uint32_t h = 1u + draw(9u);
        const uint32_t use = draw(16u);
        const uint32_t lf = draw(256u);
        const uint32_t ash = draw(16u);
        const uint32_t bsh = draw(16u);
        const bool down = draw(2u) != 0u;
        const bool doff = draw(16u) == 0u;
        /* neither, either; what both do is nobody's */
        const uint32_t fill = down ? draw(4u) % 3u : 0u;
        const bool fci = draw(2u) != 0u;
        const uint16_t masks[2] = {any16(), any16()};
        uint16_t dat[3];
        uint32_t ptr[4];
        uint16_t mod[4];
        uint32_t end[4];
        uint32_t b_first = 0u;
        bool nothing = true;
        uint32_t used;

        fresh();
        g_b.con0 = (uint16_t)(ash << 12 | use << 8 | lf);
        g_b.con1 = (uint16_t)(bsh << 12 | (down ? DESC : 0u) | (fci ? 4u : 0u) |
                              (fill << 3) | (doff ? 0x80u : 0u));
        g_b.first = masks[0];
        g_b.last = masks[1];
        for (uint32_t i = 0u; i < 0x400u; i++) { /* where the sources are */
            set(g_chip, 0x8000u * draw(4u) + 2u * draw(0x400u), any16());
        }
        for (uint32_t c = 0u; c < 4u; c++) {
            ptr[c] = 0x8000u * c + 0x1000u + 2u * draw(0x200u);
            mod[c] = (uint16_t)(2u * draw(40u) - 40u);
            /* what has no part in an address */
            g_b.ptr[c] = ptr[c] | (draw(2u) << 31) | draw(2u);
            g_b.mod[c] = (uint16_t)(mod[c] | draw(2u));
            end[c] = ptr[c];
        }
        for (uint32_t c = 0u; c < 3u; c++) {
            dat[c] = any16();
        }
        g_b.dat[0] = dat[0];
        g_b.dat[2] = dat[2];
        amiga_blit_b(&g_b, 0u);
        amiga_blit_b(&g_b, dat[1]); /* moved along as it goes in */
        b_first = down ? (uint32_t)dat[1] << bsh : (uint32_t)dat[1] >> bsh;
        memcpy(g_want, g_chip, CHIP);

        for (uint32_t i = 0u; i < w * h; i++) {
            uint32_t v[3];

            for (uint32_t c = 0u; c < 3u; c++) {
                v[c] = dat[c];
                if ((use & (8u >> c)) != 0u) {
                    v[c] = at(g_chip, end[c]);
                }
            }
            v[0] &= (i % w == 0u) ? masks[0] : 0xFFFFu;
            v[0] &= (i % w == w - 1u) ? masks[1] : 0xFFFFu;
            for (uint32_t c = 0u; c < 3u; c++) {
                lay(&g_tape[c], i, v[c], down);
            }
            for (uint32_t c = 0u; c < 3u; c++) {
                const uint32_t by = 2u + ((i % w == w - 1u)
                                              ? (uint32_t)(int32_t)(int16_t)mod[c]
                                              : 0u);

                end[c] += ((use & (8u >> c)) == 0u) ? 0u : down ? 0u - by : by;
            }
        }
        for (uint32_t i = 0u; i < w * h; i++) {
            const uint32_t d_by =
                2u + ((i % w == w - 1u) ? (uint32_t)(int32_t)(int16_t)mod[3] : 0u);
            uint32_t v = 0u;
            static bool inside;

            if (i % w == 0u) {
                inside = fci;
            }
            for (uint32_t k = 0u; k < 16u; k++) {
                const uint32_t n = 16u * i + k;
                const uint32_t a = (n >= ash) ? g_tape[0].bit[n - ash] : 0u;
                const uint32_t b = ((use & 4u) == 0u)
                                       ? b_first >> (down ? k : 15u - k) & 1u
                                       : (n >= bsh) ? g_tape[1].bit[n - bsh] : 0u;
                const uint32_t c = g_tape[2].bit[n];
                bool out = (lf >> (4u * a + 2u * b + c) & 1u) != 0u;

                if (fill != 0u) {
                    const bool edge = out;

                    inside = inside != edge;
                    out = inside || (fill == 1u && edge);
                }
                v |= (out ? 1u : 0u) << (down ? k : 15u - k);
            }
            nothing = nothing && v == 0u;
            if ((use & 1u) != 0u) {
                if (!doff) {
                    set(g_want, end[3], v);
                }
                end[3] += down ? 0u - d_by : d_by;
            }
        }
        amiga_blit_start(&g_b, w, h);
        (void)go(&used);
        wrong += memcmp(g_want, g_chip, CHIP) != 0;
        wrong += g_b.zero != nothing;
        wrong += g_wrote != (((use & 1u) != 0u && !doff) ? w * h : 0u);
        for (uint32_t c = 0u; c < 4u; c++) {
            wrong += ((g_b.ptr[c] ^ end[c]) & (CHIP - 2u)) != 0u;
        }
        zeros += nothing;
    }
    CHECK_EQ(wrong, 0u);
    CHECK(zeros > rounds / 50u && zeros < rounds / 2u);
}

/* Table 6-2, "a three-word blit": a letter is a slot of its own, - one it
 * leaves. Where it is printed without the last, which is nobody's, it is
 * here. */
static void test_slots(void)
{
    static const char *const k_table[16] = {
        "------",        "D-D-D-",        "C-C-C-",        "C--CD-CD-D",
        "B--B--B--",     "B--BD-BD-D",    "BC-BC-BC-",     "BC--BCD-BCD-D",
        "A-A-A-",        "A-ADAD-D",      "ACACAC",        "AC-ACDACD-D",
        "AB-AB-AB-",     "AB-ABDABD-D",   "ABCABCABC",     "ABC-ABCDABCDD",
    };

    for (uint32_t use = 0u; use < 16u; use++) {
        const uint32_t slots = (uint32_t)strlen(k_table[use]);
        uint32_t want = 0u;
        uint32_t used;

        fresh();
        g_b.con0 = (uint16_t)(use << 8 | 0xF0u);
        for (uint32_t c = 0u; c < 4u; c++) {
            g_b.ptr[c] = 0x8000u * c;
        }
        amiga_blit_start(&g_b, 3u, 1u);
        for (uint32_t i = 0u; i < slots; i++) {
            want |= (k_table[use][i] != '-' ? 1u : 0u) << i;
        }
        CHECK_EQ(go(&used), slots);
        CHECK_EQ(used, want);
        CHECK_EQ64(g_b.words >= 3u, 1u);
        /* and in the order of the letters: each one's address as it moves */
        fresh();
        g_b.con0 = (uint16_t)(use << 8 | 0xF0u);
        amiga_blit_start(&g_b, 3u, 1u);
        (void)amiga_blit_slot(&g_b);
        for (uint32_t i = 0u; i < slots; i++) {
            uint32_t before[4];

            memcpy(before, g_b.ptr, sizeof(before));
            CHECK(g_b.busy);
            (void)amiga_blit_slot(&g_b);
            for (uint32_t c = 0u; c < 4u; c++) {
                CHECK_EQ(g_b.ptr[c] - before[c],
                         (k_table[use][i] == (char)('A' + (char)c)) ? 2u : 0u);
            }
        }
        CHECK(!g_b.busy);
    }
}

/* What the manual works out by hand. */
static void test_examples(void)
{
    uint32_t used;

    /* the fills of 00100100-00011000, by all four */
    static const struct {
        uint16_t con1;
        uint16_t want;
    } k_fill[4] = {{0x000Au, 0x3C18u}, {0x0012u, 0x1C08u},
                   {0x000Eu, 0xE7FFu}, {0x0016u, 0xE3F7u}};

    for (uint32_t i = 0u; i < 4u; i++) {
        /* a byte at a time, as they are printed: each is a row's right end */
        for (uint32_t half = 0u; half < 2u; half++) {
            fresh();
            set(g_chip, 0x100u, half == 0u ? 0x0024u : 0x0018u);
            g_b.con0 = 0x09F0u;
            g_b.con1 = k_fill[i].con1;
            g_b.first = g_b.last = 0xFFFFu;
            g_b.ptr[0] = 0x100u;
            g_b.ptr[3] = 0x200u;
            amiga_blit_start(&g_b, 1u, 1u);
            (void)go(&used);
            CHECK_EQ(at(g_chip, 0x200u) & 0xFFu,
                     (half == 0u) ? k_fill[i].want >> 8 : k_fill[i].want & 0xFFu);
        }
    }

    /* the common functions of table 6-1 */
    {
        static const struct {
            uint8_t lf;
            uint8_t want; /* of A = F0, B = CC, C = AA */
        } k_common[] = {
            {0xF0u, 0xF0u},           {0x0Fu, 0x0Fu},          {0xCCu, 0xCCu},
            {0x33u, 0x33u},           {0xAAu, 0xAAu},          {0x55u, 0x55u},
            {0xC0u, 0xF0u & 0xCCu},   {0x30u, 0xF0u & 0x33u},  {0x0Cu, 0x0Fu & 0xCCu},
            {0x03u, 0x0Fu & 0x33u},   {0x88u, 0xCCu & 0xAAu},  {0x44u, 0xCCu & 0x55u},
            {0x22u, 0x33u & 0xAAu},   {0x11u, 0x33u & 0x55u},  {0xA0u, 0xF0u & 0xAAu},
            {0xFCu, 0xF0u | 0xCCu},   {0xFAu, 0xF0u | 0xAAu},  {0xEEu, 0xCCu | 0xAAu},
            {0xCAu, (0xF0u & 0xCCu) | (0x0Fu & 0xAAu)},
        };

        for (uint32_t i = 0u; i < sizeof(k_common) / sizeof(k_common[0]); i++) {
            fresh();
            g_b.con0 = (uint16_t)(0x0100u | k_common[i].lf);
            g_b.first = g_b.last = 0xFFFFu;
            g_b.dat[0] = 0xF0F0u;
            amiga_blit_b(&g_b, 0xCCCCu);
            g_b.dat[2] = 0xAAAAu;
            g_b.ptr[3] = 0x300u;
            amiga_blit_start(&g_b, 1u, 1u);
            (void)go(&used);
            CHECK_EQ(at(g_chip, 0x300u), k_common[i].want * 0x101u);
        }
    }

    /* "if the last person left BSHIFT to be 4 and I load BDATA with 1 and
     * then change BSHIFT to 2, the resulting BDATA is 1 << 4" */
    fresh();
    g_b.con0 = 0x01CCu;
    g_b.con1 = 0x4000u | DESC;
    amiga_blit_b(&g_b, 1u);
    g_b.con1 = 0x2000u | DESC;
    g_b.ptr[3] = 0x300u;
    amiga_blit_start(&g_b, 1u, 1u);
    (void)go(&used);
    CHECK_EQ(at(g_chip, 0x300u), 1u << 4);

    /* over itself: "up to one word to the right using ascending mode" */
    for (uint32_t by = 0u; by <= 16u; by++) {
        fresh();
        for (uint32_t i = 0u; i < 20u; i++) {
            set(g_chip, 0x400u + 2u * i, 0x1357u * (i + 1u));
        }
        memcpy(g_want, g_chip, CHIP);
        g_b.con0 = (uint16_t)((by & 15u) << 12 | 0x09F0u);
        g_b.first = g_b.last = 0xFFFFu;
        g_b.ptr[0] = 0x400u;
        g_b.ptr[3] = 0x400u + ((by == 16u) ? 2u : 0u);
        amiga_blit_start(&g_b, 10u, 1u);
        (void)go(&used);
        for (uint32_t i = 1u; i < 10u; i++) {
            const uint32_t two = at(g_want, 0x400u + 2u * i - 2u) << 16 |
                                 at(g_want, 0x400u + 2u * i);

            CHECK_EQ(at(g_chip, 0x400u + 2u * i), two >> by & 0xFFFFu);
        }
    }

    /* the largest there is: 1024 rows of 64 words, cleared */
    fresh();
    memset(g_chip, 0xFF, CHIP);
    g_b.con0 = 0x0100u;
    g_b.ptr[3] = 0x10000u;
    amiga_blit_start(&g_b, 64u, 1024u);
    CHECK_EQ(go(&used), 2u * 64u * 1024u);
    CHECK_EQ(at(g_chip, 0xFFFEu), 0xFFFFu);
    CHECK_EQ(at(g_chip, 0x10000u) | at(g_chip, 0x2FFFEu), 0u);
    CHECK_EQ(at(g_chip, 0x30000u), 0xFFFFu);
    CHECK_EQ(g_wrote, 64u * 1024u);
    CHECK(g_b.zero);
    /* and nobody listening */
    g_b.writes = NULL;
    amiga_blit_start(&g_b, 1u, 1u);
    (void)go(&used);
    CHECK_EQ(at(g_chip, 0x30000u), 0u);
}

/* ------------------------------------------------------------------ */
/* Lines                                                               */
/* ------------------------------------------------------------------ */

#define ACROSS 40u /* bytes of a row of the picture */

/* As a program sets one up: chapter 6, "Register summary for line mode". */
static void line(int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t lf,
                 uint16_t texture, uint32_t start, bool single)
{
    /* right or left, down or up, and which is the longer way: table 6-3 and
     * the figure before it, SUD SUL AUL */
    static const uint8_t k_code[2][2][2] = {
        {{4u, 0u}, {6u, 1u}}, /* right: down, up */
        {{5u, 2u}, {7u, 3u}}, /* left */
    };
    const int32_t ax = (x2 > x1) ? x2 - x1 : x1 - x2;
    const int32_t ay = (y2 > y1) ? y2 - y1 : y1 - y2;
    const int32_t dx = (ax > ay) ? ax : ay;
    const int32_t dy = (ax > ay) ? ay : ax;
    const int32_t error = 4 * dy - 2 * dx;
    const uint32_t first =
        (uint32_t)(0x10000 + y1 * (int32_t)ACROSS + (x1 >> 4) * 2);

    g_b.con0 = (uint16_t)((uint32_t)(x1 & 15) << 12 | 0x0B00u | lf);
    g_b.con1 = (uint16_t)(start << 12 | (error < 0 ? 0x40u : 0u) |
                          (uint32_t)k_code[x2 < x1][y2 < y1][ay > ax] << 2 |
                          (single ? 2u : 0u) | LINE);
    g_b.dat[0] = 0x8000u;
    amiga_blit_b(&g_b, texture);
    g_b.first = g_b.last = 0xFFFFu;
    g_b.mod[0] = (uint16_t)(4 * (dy - dx));
    g_b.mod[1] = (uint16_t)(4 * dy);
    g_b.mod[2] = g_b.mod[3] = ACROSS;
    g_b.ptr[0] = (uint32_t)error & 0xFFFFu;
    g_b.ptr[2] = g_b.ptr[3] = first;
    amiga_blit_start(&g_b, 2u, (uint32_t)dx + 1u);

    /* and where the dots are: the nearest on the short way, a half up */
    for (int32_t i = 0; i <= dx; i++) {
        const int32_t off = (dx == 0) ? 0 : (2 * dy * i + dx) / (2 * dx);
        const int32_t along = (ax > ay) ? i : off;
        const int32_t up = (ax > ay) ? off : i;
        const int32_t x = (x2 < x1) ? x1 - along : x1 + along;
        const int32_t y = (y2 < y1) ? y1 - up : y1 + up;
        const int32_t before = (i == 0) ? -1
                               : (ax > ay)
                                   ? (dx == 0 ? 0 : (2 * dy * (i - 1) + dx) / (2 * dx))
                                   : i - 1;
        const bool hidden = single && before == up;
        const uint32_t addr = (uint32_t)(0x10000 + y * (int32_t)ACROSS + (x >> 4) * 2);
        const uint32_t was = at(g_want, addr);
        uint32_t v = 0u;

        for (uint32_t bit = 0u; bit < 16u; bit++) {
            const uint32_t a = !hidden && bit == 15u - (uint32_t)(x & 15);
            const uint32_t b = texture >> ((start - (uint32_t)i) & 15u) & 1u;
            const uint32_t c = was >> bit & 1u;

            v |= (lf >> (4u * a + 2u * b + c) & 1u) << bit;
        }
        set(g_want, addr, v);
    }
}

static void lines(uint32_t rounds)
{
    static const uint8_t k_lf[4] = {0xCAu, 0x4Au, 0x00u, 0u};
    uint32_t wrong = 0u;

    for (uint32_t round = 0u; round < rounds; round++) {
        const int32_t x1 = 20 + (int32_t)draw(280u);
        const int32_t y1 = 10 + (int32_t)draw(180u);
        const uint32_t kind = draw(8u);
        int32_t x2 = 20 + (int32_t)draw(280u);
        int32_t y2 = 10 + (int32_t)draw(180u);
        uint32_t lf = k_lf[draw(4u)];
        int32_t n;
        uint32_t used;

        if (kind == 0u) { /* level, upright, slanted, a dot */
            y2 = y1;
        } else if (kind == 1u) {
            x2 = x1;
        } else if (kind == 2u) {
            n = (int32_t)draw(10u);
            x2 = x1 + (draw(2u) != 0u ? n : -n);
            y2 = y1 + (draw(2u) != 0u ? n : -n);
        }
        lf = (lf == 0u) ? draw(256u) : lf;
        fresh();
        for (uint32_t i = 0u; i < 64u; i++) {
            set(g_chip, 0x10000u + 2u * draw(4000u), any16());
        }
        memcpy(g_want, g_chip, CHIP);
        line(x1, y1, x2, y2, lf, (draw(2u) != 0u) ? 0xFFFFu : any16(), draw(16u),
             draw(3u) == 0u);
        n = (int32_t)g_b.y;
        wrong += go(&used) != 4u * (uint32_t)n;
        wrong += used != (0xAAAAAAAAu & ((n >= 8) ? ~0u : (1u << (4 * n)) - 1u));
        wrong += memcmp(g_want, g_chip, CHIP) != 0;
        wrong += g_wrote != (uint32_t)n;
    }
    CHECK_EQ(wrong, 0u);

    /* the zero flag is a line's too: does it cross anything? */
    for (uint32_t there = 0u; there < 2u; there++) {
        uint32_t used;

        fresh();
        memset(g_chip, 0, CHIP);
        set(g_chip, 0x10000u + 50u * ACROSS + 6u, there);
        line(20, 50, 120, 50, 0xA0u, 0xFFFFu, 0u, false);
        g_b.con0 &= 0xFEFFu; /* looked at, and not drawn */
        (void)go(&used);
        CHECK_EQ(g_b.zero, there == 0u);
        CHECK_EQ(g_wrote, 0u);
        CHECK_EQ(at(g_chip, 0x10000u + 50u * ACROSS + 6u), there);
        /* drawn, but that an ECS is told not to */
        line(20, 50, 120, 50, 0xCAu, 0xFFFFu, 0u, false);
        g_b.con1 |= 0x80u;
        (void)go(&used);
        CHECK_EQ(g_wrote, 0u);
        /* and without C what is there is not asked */
        line(20, 50, 120, 50, 0xCAu, 0xFFFFu, 0u, false);
        g_b.con0 &= 0xFDFFu;
        g_b.dat[2] = 0u;
        (void)go(&used);
        CHECK_EQ(at(g_chip, 0x10000u + 50u * ACROSS + 14u), 0x0080u);
        CHECK_EQ(used & 15u, 8u);
    }
}

void test_amigablit(void)
{
    g_wrong_word = false;
    rectangles(3000u);
    test_slots();
    test_examples();
    lines(3000u);
    CHECK(!g_wrong_word);
}
