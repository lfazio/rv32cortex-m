/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_emupins.c - what a frontend's port controller says of its pins, and what
 * a platform hears (emu_pins.h).
 */

#include "tests.h"

#include <string.h>

#include "emu/emu_pins.h"

static emu_pin_bank_t g_bank[3];
static emu_pins_t g_pins;

static unsigned g_calls[3];
static emu_pin_state_t g_last[3];
static uint16_t g_wired, g_outside;

static void on_drive(void *ctx, const emu_pin_bank_t *b, unsigned index)
{
    CHECK(ctx == &g_pins);
    CHECK(b == &g_bank[index]);
    g_calls[index]++;
    g_last[index] = b->now;
}

static uint16_t on_sense(void *ctx, unsigned index, uint16_t *wired)
{
    CHECK(ctx == &g_pins);
    CHECK_EQ(index, 1u);
    *wired = g_wired;
    return g_outside;
}

static void begin(void)
{
    memset(g_bank, 0x5A, sizeof(g_bank));
    g_bank[0].name = "A";
    g_bank[0].pins = 0xFFFFu;
    g_bank[1].name = "B12";
    g_bank[1].pins = 0x3FF9u;
    g_bank[2].name = "JP0";
    g_bank[2].pins = 0x0001u;
    g_pins = (emu_pins_t){g_bank, 3u, 0u, NULL, NULL};
    memset(g_calls, 0, sizeof(g_calls));
    emu_pins_reset(&g_pins);
}

static void test_told_of_changes(void)
{
    static const emu_pins_board_t k_board = {on_drive, on_sense};
    static const emu_pins_board_t k_deaf = {NULL, NULL};
    emu_pin_state_t s = {0x0009u, 0x0009u, 0x0008u, 0x0010u, 0x0020u};

    begin();
    CHECK_EQ(g_pins.changes, 1u);
    CHECK_EQ(g_bank[1].changes, 0u);
    CHECK_EQ(g_bank[1].shown, 0u);
    CHECK_EQ(g_bank[1].now.out | g_bank[1].now.up, 0u);
    emu_pins_set(&g_pins, 1u, &s); /* nobody to tell */
    CHECK_EQ(g_bank[1].changes, 2u); /* two pins, once each */
    CHECK_EQ(g_pins.changes, 3u);
    CHECK_EQ(g_bank[1].shown, 9u);

    emu_pins_connect(&g_pins, &k_board, &g_pins);
    CHECK_EQ(g_calls[0], 1u); /* each bank as it stands */
    CHECK_EQ(g_calls[1], 1u);
    CHECK_EQ(g_calls[2], 1u);
    CHECK_EQ(g_last[1].level, 8u);
    emu_pins_set(&g_pins, 1u, &s); /* the same again is nothing */
    CHECK_EQ(g_calls[1], 1u);
    s.up = 0u; /* a resistor is told of, and is no change to be seen */
    emu_pins_set(&g_pins, 1u, &s);
    CHECK_EQ(g_calls[1], 2u);
    CHECK_EQ(g_bank[1].changes, 2u);
    s.down = 0u;
    emu_pins_set(&g_pins, 1u, &s);
    CHECK_EQ(g_calls[1], 3u);
    CHECK_EQ(g_bank[1].changes, 2u);
    s.level = 1u; /* both turned over */
    emu_pins_set(&g_pins, 1u, &s);
    CHECK_EQ(g_bank[1].changes, 4u);
    s.driven = 1u; /* one let go: it was low, and is not */
    emu_pins_set(&g_pins, 1u, &s);
    CHECK_EQ(g_bank[1].changes, 5u);
    s = (emu_pin_state_t){0u, 0u, 0u, 0u, 0u};
    emu_pins_set(&g_pins, 1u, &s);
    CHECK_EQ(g_bank[1].changes, 7u);
    CHECK_EQ(g_bank[1].shown, 9u); /* they have been outputs */
    CHECK_EQ(g_pins.changes, 8u);
    CHECK_EQ(g_calls[1], 6u);
    CHECK_EQ(g_calls[0], 1u);

    emu_pins_reset(&g_pins);
    CHECK_EQ(g_calls[0], 2u);
    CHECK_EQ(g_bank[1].shown, 0u);
    CHECK_EQ(g_bank[1].changes, 0u);
    CHECK_EQ(g_pins.changes, 9u); /* which goes on: somebody is comparing */

    emu_pins_connect(&g_pins, &k_deaf, NULL);
    s.out = 1u;
    emu_pins_set(&g_pins, 0u, &s);
    CHECK_EQ(emu_pins_level(&g_pins, 0u), 0u);
    emu_pins_connect(&g_pins, NULL, NULL);
    CHECK_EQ(g_calls[0], 2u);
}

/* What drives it, else what is wired to it, else its resistor. */
static void test_level(void)
{
    static const emu_pins_board_t k_board = {NULL, on_sense};

    begin();
    emu_pins_connect(&g_pins, &k_board, &g_pins);
    for (unsigned v = 0u; v < 64u; v++) {
        const bool driven = (v & 1u) != 0u, level = driven && (v & 2u) != 0u;
        const bool wired = (v & 4u) != 0u, outside = (v & 8u) != 0u;
        const bool up = (v & 16u) != 0u, down = (v & 32u) != 0u;
        const uint16_t b = 1u << 3;
        const emu_pin_state_t s = {driven ? b : 0u, driven ? b : 0u,
                                   level ? b : 0u, up ? b : 0u, down ? b : 0u};

        /* And the neighbours the other way: none of it is theirs. */
        g_wired = wired ? b : (uint16_t)~b;
        g_outside = outside ? b : (uint16_t)~b;
        emu_pins_set(&g_pins, 1u, &s);
        CHECK_EQ(emu_pins_level(&g_pins, 1u) & b,
                 (driven ? level : wired ? outside : up) ? b : 0u);
        CHECK_EQ(emu_pins_level(&g_pins, 1u) & ~0x3FF9u, 0u);
    }
}

static void test_found(void)
{
    begin();
    CHECK_EQ(emu_pins_find(&g_pins, "A"), 0u);
    CHECK_EQ(emu_pins_find(&g_pins, "B12"), 1u);
    CHECK_EQ(emu_pins_find(&g_pins, "JP0"), 2u);
    CHECK_EQ(emu_pins_find(&g_pins, "B1"), 3u);
    CHECK_EQ(emu_pins_find(&g_pins, ""), 3u);
}

static void test_text(void)
{
    char buf[EMU_PINS_TEXT];
    const emu_pin_state_t s = {0x3009u, 0x2009u, 0x2001u, 0u, 0u};
    const emu_pin_state_t none = {0u, 0u, 0u, 0xFFFFu, 0u};
    const emu_pin_state_t one = {1u, 1u, 0u, 0u, 0u};
    size_t n;

    begin();
    n = emu_pins_text(&g_pins, buf, sizeof(buf), 7u, 123u);
    CHECK(strcmp(buf, "pins 7 123\n") == 0); /* none was an output yet */
    CHECK_EQ(n, strlen(buf));

    emu_pins_set(&g_pins, 0u, &none);
    emu_pins_set(&g_pins, 1u, &s);
    n = emu_pins_text(&g_pins, buf, sizeof(buf), 4294967295u, 4294967295u);
    CHECK(strcmp(buf, "pins 4294967295 4294967295\n"
                      "B12 --1z........0--1 4\n") == 0);
    CHECK_EQ(n, strlen(buf));

    /* One that was an output and is no more is still said. */
    emu_pins_set(&g_pins, 1u, &none);
    emu_pins_set(&g_pins, 2u, &one);
    n = emu_pins_text(&g_pins, buf, sizeof(buf), 0u, 0u);
    CHECK(strcmp(buf, "pins 0 0\n"
                      "B12 --...........--. 8\n"
                      "JP0 ---------------0 1\n") == 0);
    CHECK_EQ(n, strlen(buf));

    /* No room: a whole line less, and never a part of one. */
    for (size_t size = 0u; size < sizeof(buf); size++) {
        memset(buf, '#', sizeof(buf));
        n = emu_pins_text(&g_pins, buf, size, 0u, 0u);
        CHECK(n < size || (n == 0u && size == 0u));
        for (size_t i = size; i < sizeof(buf); i++) {
            CHECK_EQ(buf[i], '#');
        }
        CHECK(n == 0u || (buf[n - 1u] == '\n' && buf[n] == '\0'));
    }
    CHECK_EQ(n, 9u + 23u + 23u);

    /* The longest there can be: every bank, and every count at its largest. */
    static emu_pin_bank_t many[24];
    const emu_pins_t all = {many, 24u, 0u, NULL, NULL};

    for (unsigned i = 0u; i < 24u; i++) {
        many[i] = (emu_pin_bank_t){.name = "WWWWWWWW", .pins = 0xFFFFu,
                                   .shown = 1u, .changes = 0xFFFFFFFFu};
    }
    n = emu_pins_text(&all, buf, sizeof(buf), 0xFFFFFFFFu, 0xFFFFFFFFu);
    CHECK_EQ(n, 27u + 24u * 37u);
}

void test_emupins(void)
{
    test_told_of_changes();
    test_level();
    test_found();
    test_text();
}
