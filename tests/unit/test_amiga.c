/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_amiga.c - an Amiga as its programs see it: what is where, the custom
 * chips' registers, the interrupts, the CIAs' wiring, the serial port, the
 * keyboard, the ports, the drives and the picture. From the Amiga Hardware
 * Reference Manual (3rd edition), whose chapters and appendices are named at
 * each test; who has the bus is test_amigaagnus.c's.
 */
#include "amiga_fixture.h"

#include <stdlib.h>

/* ------------------------------------------------------------------ */
/* What is where                                                       */
/* ------------------------------------------------------------------ */

static void low_memory(void) /* CIA A's port A: the ROM away from 0 */
{
    wb(CIA_A + 0x200u, 3u);
    wb(CIA_A, 2u);
}

static bool refused(uint32_t ram, const char *with, const char *why)
{
    const char *const said = switch_on(ram, with);
    const bool good = said != NULL && strstr(said, why) != NULL;

    if (!good) {
        printf("\"%s\": %s\n", with, (said != NULL) ? said : "taken");
    }
    return good;
}

static void test_options(void)
{
    static const struct {
        const char *with;
        const char *model;
        amiga_chips_t chips;
        uint32_t cck, core;
        bool fpu, ide;
        amiga_gary_t gary;
        amiga_clock_t clock;
        uint32_t chip, slow, near, fast; /* KB, of 12 MB in all */
    } k[] = {
#define OLD AMIGA_OCS, 2u, M68K_MODEL_68000, false, false, AMIGA_GARY
        {"", "500", OLD, AMIGA_OKI, 512u, 512u, 0u, 8192u},
        {"model=500", "500", OLD, AMIGA_OKI, 512u, 512u, 0u, 8192u},
        {"model=1000", "1000", OLD, AMIGA_NO_CLOCK, 512u, 0u, 0u, 8192u},
        {"model=1000,clock", "1000", OLD, AMIGA_OKI, 512u, 0u, 0u, 8192u},
        {"model=2000", "2000", OLD, AMIGA_OKI, 512u, 512u, 0u, 8192u},
        {"model=2000,chips=ocs", "2000", OLD, AMIGA_OKI, 512u, 512u, 0u, 8192u},
        {"model=500,chip=256", "500", OLD, AMIGA_OKI, 256u, 512u, 0u, 8192u},
        {"model=500,chip=1024,slow=0", "500", OLD, AMIGA_OKI, 1024u, 0u, 0u, 8192u},
        {"chip=2048,slow=1536", "500", OLD, AMIGA_OKI, 2048u, 1536u, 0u, 8192u},
        {"slow=256", "500", OLD, AMIGA_OKI, 512u, 256u, 0u, 8192u},
#undef OLD
        {"model=500+", "500+", AMIGA_ECS, 2u, M68K_MODEL_68000, false, false, AMIGA_GARY,
         AMIGA_OKI, 1024u, 0u, 0u, 8192u},
        {"model=500+,chips=ocs", "500+", AMIGA_OCS, 2u, M68K_MODEL_68000, false, false,
         AMIGA_GARY, AMIGA_OKI, 1024u, 0u, 0u, 8192u},
        {"model=2000,chips=ecs,chip=1024", "2000", AMIGA_ECS, 2u, M68K_MODEL_68000, false,
         false, AMIGA_GARY, AMIGA_OKI, 1024u, 512u, 0u, 8192u},
        {"model=600", "600", AMIGA_ECS, 2u, M68K_MODEL_68000, false, true, AMIGA_GAYLE,
         AMIGA_NO_CLOCK, 1024u, 0u, 0u, 8192u},
#if M68K_020
        {"model=1200", "1200", AMIGA_AGA, 4u, M68K_MODEL_68EC020, false, true, AMIGA_GAYLE,
         AMIGA_NO_CLOCK, 2048u, 0u, 0u, 8192u},
        {"model=1200,clock,fpu", "1200", AMIGA_AGA, 4u, M68K_MODEL_68EC020, true, true,
         AMIGA_GAYLE, AMIGA_OKI, 2048u, 0u, 0u, 8192u},
        {"model=3000", "3000", AMIGA_ECS, 7u, M68K_MODEL_68030, true, false, AMIGA_FAT_GARY,
         AMIGA_RICOH, 2048u, 0u, 8192u, 2048u},
        {"model=3000,chip=1024,clock", "3000", AMIGA_ECS, 7u, M68K_MODEL_68030, true, false,
         AMIGA_FAT_GARY, AMIGA_RICOH, 1024u, 0u, 8192u, 2048u},
        {"model=4000", "4000", AMIGA_AGA, 7u, M68K_MODEL_68030, false, true, AMIGA_FAT_GARY,
         AMIGA_RICOH, 2048u, 0u, 8192u, 2048u},
        {"model=4000,fpu", "4000", AMIGA_AGA, 7u, M68K_MODEL_68030, true, true,
         AMIGA_FAT_GARY, AMIGA_RICOH, 2048u, 0u, 8192u, 2048u},
        {"model=4000/040", "4000/040", AMIGA_AGA, 7u, M68K_MODEL_68040, true, true,
         AMIGA_FAT_GARY, AMIGA_RICOH, 2048u, 0u, 8192u, 2048u},
#endif
    };
    static uint8_t image[1024];

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        CHECK(switch_on(12u * MB, k[i].with) == NULL);
        CHECK(strcmp(a->model, k[i].model) == 0);
        CHECK_EQ(a->chip_size, k[i].chip * KB);
        CHECK_EQ(a->slow_size, k[i].slow * KB);
        CHECK_EQ(a->near_size, k[i].near * KB);
        CHECK_EQ(a->fast_size, k[i].fast * KB);
        CHECK(a->pal);
        CHECK_EQ(a->cck, k[i].cck);
        CHECK_EQ(a->chips, k[i].chips);
        CHECK_EQ(a->core, k[i].core);
        CHECK_EQ(a->fpu, k[i].fpu);
#if M68K_020
        CHECK_EQ(c->ext.fpu.model, (k[i].core == M68K_MODEL_68040) ? M68K_FPU_68040
                                   : k[i].fpu                      ? M68K_FPU_68882
                                                                   : M68K_FPU_NONE);
        CHECK_EQ(c->ext.model, k[i].core);
#endif
        CHECK_EQ(a->board.kind, k[i].gary);
        CHECK_EQ(a->board.clock, k[i].clock);
        CHECK_EQ(a->board.ide_here, k[i].ide);
        CHECK_EQ(a->drives, 1u);
        CHECK_EQ(a->audio.clock_hz, 3546895u);
        /* a 68000 alone has slots of its own; none keeps memory for the
         * supervisor */
        CHECK_EQ(c->bus_round, (k[i].core == M68K_MODEL_68000) ? 3u : 0u);
        CHECK_EQ(c->super_size, 0u);
    }
    CHECK(switch_on(MB, "ntsc,drives=1") == NULL);
    CHECK_EQ(a->audio.clock_hz, 3579545u);
    CHECK_EQ(a->drives, 1u);
    CHECK(switch_on(MB, "drives=2") == NULL);
    CHECK_EQ(a->drives, 2u);
    CHECK(switch_on(MB, "model=600,slow=0") == NULL);
    CHECK(refused(MB, "model=2500", "model is"));
    CHECK(refused(MB, "model=50", "model is"));
    CHECK(refused(MB, "model=500 ", "model is"));
    CHECK(refused(2u * MB, "model=600,slow=512", "no slow"));
    CHECK(refused(2u * MB, "model=600,chips=ocs", "chips is"));
    CHECK(refused(2u * MB, "chips=aga", "chips is"));
    CHECK(refused(2u * MB, "model=600,fpu", "no place for a coprocessor"));
#if M68K_020
    CHECK(refused(4u * MB, "model=3000,slow=512", "no slow"));
    CHECK(refused(4u * MB, "model=4000,chips=ecs", "chips is"));
    CHECK(refused(MB, "model=1200", "chip memory"));
#endif
    CHECK(refused(MB, "model=500x", "model is"));
    CHECK(refused(MB, "chip=128", "chip is"));
    CHECK(refused(MB, "chip=4096", "chip is"));
    CHECK(refused(MB, "slow=128", "slow is"));
    CHECK(refused(MB, "slow=1792", "slow is"));
    CHECK(refused(MB, "drives=0", "drives is"));
    CHECK(refused(MB, "drives=3", "drives is"));
    CHECK(refused(MB, "drives=", "drives is"));
    CHECK(refused(256u * KB, "", "chip memory"));
    g_io.disk.data = image;
    g_io.disk.size = sizeof(image);
    CHECK(refused(MB, "", "no hard disk"));
    memset(&g_io.disk, 0, sizeof(g_io.disk));

    /* what there is, shared out */
    {
        static const struct {
            uint32_t given, slow, fast;
        } n[] = {{512u, 0u, 0u},       {700u, 0u, 128u},     {768u, 256u, 0u},
                 {1000u, 256u, 128u},  {1024u, 512u, 0u},    {1087u, 512u, 0u},
                 {1088u, 512u, 64u},   {2048u, 512u, 1024u}, {9215u, 512u, 4096u},
                 {9216u, 512u, 8192u}, {12288u, 512u, 8192u}};

        for (uint32_t i = 0u; i < sizeof(n) / sizeof(n[0]); i++) {
            CHECK(switch_on(n[i].given * KB, "") == NULL);
            CHECK_EQ(a->slow_size, n[i].slow * KB);
            CHECK_EQ(a->fast_size, n[i].fast * KB);
            CHECK(a->slow == a->chip + a->chip_size);
            CHECK(a->fast == a->slow + a->slow_size);
        }
    }
}

static void test_map(void)
{
    static const uint32_t k_chip[] = {256u, 512u, 1024u, 2048u};

    for (uint32_t i = 0u; i < 4u; i++) {
        char with[32];
        const uint32_t size = k_chip[i] * KB;

        (void)snprintf(with, sizeof(with), "chip=%u,slow=%u", k_chip[i], i * 512u);
        CHECK(switch_on(4u * MB, with) == NULL);
        for (uint32_t n = 0x1000u; n < ROM_SIZE; n += 2u) {
            put16(&g_rom[n], rnd());
        }
        for (uint32_t n = 0u; n < size + a->slow_size; n += 4u) {
            put32(&a->chip[n], rnd());
        }
        /* out of reset the ROM is at 0 too: the processor's first two long
         * words were from there */
        CHECK_EQ(c->pc, ROM_AT + LOOP);
        CHECK_EQ(c->r[15], 0x4000u);
        for (uint32_t n = 0u; n < 2000u; n++) {
            const uint32_t at = below(ROM_SIZE / 2u) * 2u;
            const uint32_t want = (uint32_t)g_rom[at] << 8 | g_rom[at + 1u];

            CHECK_EQ(rw(at), want);
            CHECK_EQ(rw(ROM_AT + at), want);
            CHECK_EQ(rw(0xF80000u + at), want);
            CHECK_EQ(rb(at + 1u), want & 0xFFu);
        }
        CHECK_EQ(rw(ROM_SIZE), 0xFFFFu); /* and no chip memory */
        /* what is written to it is lost, and nobody minds */
        for (uint32_t n = 0u; n < 3u; n++) {
            static const uint32_t k_at[] = {0u, ROM_AT, 0xF80000u};
            const uint32_t at = k_at[n] + 0x1230u;
            const uint32_t is = rw(at);

            ww(at, ~is);
            wb(at + 1u, ~is);
            CHECK_EQ(rw(at), is);
            CHECK_EQ(emu_bus_write_slow(&g_bus, at, 4u, 0u), EMU_FAULT_NONE);
            CHECK_EQ(rw(at), is);
        }
        low_memory();
        for (uint32_t n = 0u; n < 4000u; n++) {
            const uint32_t at = below(0x100000u) * 2u; /* and what there is again */
            const uint32_t in = at % size;

            CHECK_EQ(rw(at), (uint32_t)a->chip[in] << 8 | a->chip[in + 1u]);
            CHECK_EQ(rb(at), a->chip[in]);
            CHECK_EQ(rb(at + 1u), a->chip[in + 1u]);
            if (n % 4u == 0u) {
                const uint32_t v = rnd();

                ww(at, v);
                CHECK_EQ(a->chip[in], v >> 8 & 0xFFu);
                CHECK_EQ(a->chip[in + 1u], v & 0xFFu);
            } else if (n % 4u == 1u) {
                const uint32_t v = rnd();
                const uint8_t other = a->chip[in + 1u];

                wb(at, v);
                CHECK_EQ(a->chip[in], v & 0xFFu);
                CHECK_EQ(a->chip[in + 1u], other);
                wb(at + 1u, v >> 8);
                CHECK_EQ(a->chip[in + 1u], v >> 8 & 0xFFu);
                CHECK_EQ(a->chip[in], v & 0xFFu);
            }
        }
        for (uint32_t n = 0u; n < 500u && a->slow_size != 0u; n++) {
            const uint32_t at = below(a->slow_size / 2u) * 2u;

            CHECK_EQ(rw(0xC00000u + at), (uint32_t)a->slow[at] << 8 | a->slow[at + 1u]);
        }
        /* where nothing is, there are ones, and nobody minds */
        {
            const uint64_t was = a->strange;

            CHECK_EQ(rw(0x200000u), 0xFFFFu);
            CHECK_EQ(rw(0x9FFFFEu), 0xFFFFu);
            if (a->board.clock == AMIGA_NO_CLOCK) {
                CHECK_EQ(rb(0xDC0001u), 0xFFu);
            } else { /* nibbles of a clock; the seconds' tens are up to 5 */
                CHECK_EQ(rw(0xDC0004u) >> 3, 0xFFF0u >> 3);
                a->strange++;
            }
            CHECK_EQ(rw(0xE00000u), 0xFFFFu);
            CHECK_EQ(rw(0xF00000u), 0xFFFFu); /* a cartridge would be here */
            ww(0x200000u, 0u);
            wb(0xF00001u, 0u);
            CHECK_EQ64(a->strange, was + 7u);
            if (a->slow_size == 0u) {
                (void)rw(0xC00000u); /* the chips' first and last */
            }
            (void)rw(0xDFFFFEu);
            (void)rw(0xA00000u); /* and the CIAs' */
            (void)rw(0xBFFFFEu);
            CHECK_EQ64(a->strange, was + 7u);
        }
        /* the chips' registers are wherever no memory answers from C0_0000 */
        reg(0x180u, 0u);
        ww(0xC00000u + a->slow_size + 0x180u, 0x0ABCu);
        CHECK_EQ(a->denise.colour[0], 0x0ABCu);
        ww(0xDFFFFEu - 0x7Eu + 2u, 0x0DEFu); /* DFFF82: colour 1 */
        CHECK_EQ(a->denise.colour[1], 0x0DEFu);
        ww(0xDD0184u, 0x0123u);
        CHECK_EQ(a->denise.colour[2], 0x0123u);
        wb(CHIPS + 0x181u, 0x56u); /* a byte is on both halves of the bus */
        CHECK_EQ(a->denise.colour[0], 0x0656u);
        CHECK_EQ(rb(CHIPS + 0x002u) << 8 | rb(CHIPS + 0x003u), rw(CHIPS + 0x002u));
        /* and the ROM comes back */
        wb(CIA_A, 3u);
        CHECK_EQ(rw(0x1000u), (uint32_t)g_rom[0x1000] << 8 | g_rom[0x1001]);
        CHECK_EQ(rw(0x1FFFFEu), 0xFFFFu);
    }
}

/* The Zorro expansion's identity, chapter "Expansion board identification". */
static uint32_t nibbles(uint32_t at)
{
    const uint32_t hi = rb(0xE80000u + at);
    const uint32_t lo = rb(0xE80002u + at);

    return (hi & 0xF0u) | lo >> 4;
}

static void test_board(void)
{
    /* size, and its number in the low three bits of the first byte */
    static const struct {
        uint8_t code;
        uint32_t size; /* KB */
        uint32_t at;
    } k_code[] = {{0u, 8192u, 0x200000u}, {5u, 1024u, 0x400000u}, {6u, 2048u, 0x400000u},
                  {7u, 4096u, 0x400000u}, {1u, 64u, 0x2F0000u},   {2u, 128u, 0x9E0000u},
                  {3u, 256u, 0x240000u},  {4u, 512u, 0x380000u},  {1u, 64u, 0x510000u}};

    for (uint32_t i = 0u; i < sizeof(k_code) / sizeof(k_code[0]); i++) {
        const uint32_t size = k_code[i].size * KB;
        const uint32_t at = k_code[i].at;

        CHECK(switch_on(MB + size, "") == NULL);
        CHECK_EQ(a->fast_size, size);
        CHECK_EQ(nibbles(0u), 0xE0u | k_code[i].code); /* Zorro II, memory */
        CHECK_EQ(rb(0xE80000u) & 15u, 0u); /* four lines of the bus are all it has */
        CHECK_EQ(rb(0xE80002u) & 15u, 0u);
        CHECK_EQ(rb(0xE80004u) & 15u, 0u);
        CHECK_EQ(nibbles(4u) ^ 0xFFu, 1u);
        CHECK_EQ(nibbles(8u) ^ 0xFFu, 0u);
        CHECK_EQ((nibbles(0x10u) ^ 0xFFu) << 8 | (nibbles(0x14u) ^ 0xFFu), 2011u);
        for (uint32_t n = 0x18u; n < 0x40u; n += 4u) {
            CHECK_EQ(nibbles(n) ^ 0xFFu, 0u);
        }
        CHECK_EQ(nibbles(0x40u), 0u);
        CHECK_EQ(rw(at), 0xFFFFu);
        /* its place: the low nibble first, and the high one puts it there */
        wb(0xE8004Au, at >> 12 & 0xF0u);
        CHECK_EQ(rw(at), 0xFFFFu);
        wb(0xE80048u, at >> 16 & 0xF0u);
        CHECK_EQ(a->fast_at, at);
        put16(&a->fast[size - 2u], 0x1234u);
        CHECK_EQ(rw(at + size - 2u), 0x1234u);
        ww(at + 2u, 0x5678u);
        CHECK_EQ(a->fast[2] << 8 | a->fast[3], 0x5678u);
        if (at + size < 0xA00000u) {
            CHECK_EQ(rw(at + size), 0xFFFFu);
        }
        CHECK_EQ(rw(at - 2u), 0xFFFFu);
        /* and there is no other */
        CHECK_EQ(nibbles(0u), 0xFFu);
        wb(0xE80048u, 0x60u);
        CHECK_EQ(a->fast_at, at);
        /* until the machine is reset */
        c->reset_out(c->reset_ctx);
        CHECK_EQ(nibbles(0u), 0xE0u | k_code[i].code);
        CHECK_EQ(rw(at), 0xFFFFu);
        /* told to be quiet, it is */
        if (i == 1u) {
            wb(0xE8004Cu, 0u);
            CHECK_EQ(nibbles(0u), 0xFFu);
        }
    }
    CHECK(switch_on(3u * MB, "") == NULL);
    CHECK_EQ(nibbles(0u), 0xE6u);
    wb(0xE80048u, 0xF0u); /* not where a board can be */
    CHECK_EQ(a->fast_at, 0u);
    wb(0xE80048u, 0x10u);
    CHECK_EQ(a->fast_at, 0u);
    wb(0xE80048u, 0x90u); /* its end would be over the CIAs */
    CHECK_EQ(a->fast_at, 0u);
    wb(0xE80048u, 0x80u);
    CHECK_EQ(a->fast_at, 0x800000u);
    CHECK(switch_on(MB, "") == NULL);
    CHECK_EQ(rb(0xE80000u), 0xFFu);
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

/* Appendix A: each register written goes to one place and to no other. */
static void test_registers(void)
{
    agnus_t *g;
    uint32_t v;

    fresh("");
    g = &a->agnus;
    for (uint32_t i = 0u; i < 8u; i++) {
        v = rnd();
        regl(0x0E0u + 4u * i, v);
        CHECK_EQ(g->bplpt[i], v & 0x1FFFFEu);
        v = rnd();
        regl(0x120u + 4u * i, v);
        CHECK_EQ(g->sprpt[i], v & 0x1FFFFEu);
        v = rnd();
        regl(0x140u + 8u * i, v);
        CHECK_EQ((uint32_t)g->spr[i].pos << 16 | g->spr[i].ctl, v);
        CHECK_EQ((uint32_t)a->denise.sprite[i].pos << 16 | a->denise.sprite[i].ctl, v);
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        static const uint8_t k_which[] = {AMIGA_BLIT_C, AMIGA_BLIT_B, AMIGA_BLIT_A,
                                          AMIGA_BLIT_D};

        v = rnd();
        regl(0x048u + 4u * i, v);
        CHECK_EQ(a->blit.ptr[k_which[i]], v & 0x1FFFFEu);
        v = rnd();
        reg(0x060u + 2u * i, v);
        CHECK_EQ((uint16_t)a->blit.mod[k_which[i]], v & 0xFFFEu);
    }
    reg(0x040u, 0x1234u);
    reg(0x042u, 0x5678u);
    reg(0x044u, 0x9ABCu);
    reg(0x046u, 0xDEF0u);
    CHECK_EQ(a->blit.con0, 0x1234u);
    CHECK_EQ(a->blit.con1, 0x5678u);
    CHECK_EQ(a->blit.first, 0x9ABCu);
    CHECK_EQ(a->blit.last, 0xDEF0u);
    reg(0x070u, 0x1111u);
    reg(0x072u, 0x2222u);
    reg(0x074u, 0x3333u);
    CHECK_EQ(a->blit.dat[AMIGA_BLIT_C], 0x1111u);
    CHECK_EQ(a->blit.dat[AMIGA_BLIT_B], 0x2222u);
    CHECK_EQ(a->blit.dat[AMIGA_BLIT_A], 0x3333u);
    /* its size: 0 is 64 words, and 1,024 rows */
    a->blit.con1 = 0u;
    reg(0x058u, 5u << 6 | 7u);
    CHECK(a->blit.busy);
    CHECK_EQ(a->blit.width, 7u);
    CHECK_EQ(a->blit.y, 5u);
    CHECK_EQ(rw(CHIPS + 0x002u) & 0xC000u, 0x4000u);
    reg(0x058u, 0u);
    CHECK_EQ(a->blit.width, 64u);
    CHECK_EQ(a->blit.y, 1024u);
    amiga_blit_reset(&a->blit);
    CHECK_EQ(rw(CHIPS + 0x002u) & 0x6000u, 0x2000u); /* idle, and all noughts */
    a->blit.zero = false;
    CHECK_EQ(rw(CHIPS + 0x002u) & 0x6000u, 0u);
    for (uint32_t i = 0u; i < 300u; i++) {
        const uint32_t wide = below(64u) >> below(7u);
        const uint32_t high = below(1024u) >> below(11u);

        reg(0x058u, high << 6 | wide);
        CHECK_EQ(a->blit.width, (wide != 0u) ? wide : 64u);
        CHECK_EQ(a->blit.y, (high != 0u) ? high : 1024u);
        amiga_blit_reset(&a->blit);
    }
    /* half of an address leaves the other as it was */
    regl(0x048u, 0x00123456u);
    reg(0x048u, 0x0007u);
    CHECK_EQ(a->blit.ptr[AMIGA_BLIT_C], 0x073456u);
    reg(0x04Au, 0x89ABu);
    CHECK_EQ(a->blit.ptr[AMIGA_BLIT_C], 0x0789AAu);
    /* the enhanced chips' three more, which the first do not have */
    for (uint32_t chips = 0u; chips < 3u; chips++) {
        a->chips = (amiga_chips_t)chips;
        a->blit.con0 = 0x12FFu;
        reg(0x05Au, 0xABCCu);
        CHECK_EQ(a->blit.con0, (chips == 0u) ? 0x12FFu : 0x12CCu);
        reg(0x05Cu, 0x8005u);
        reg(0x05Eu, 0xF809u);
        CHECK_EQ(a->blit.busy, chips != 0u);
        if (chips != 0u) {
            CHECK_EQ(a->blit.width, 9u);
            CHECK_EQ(a->blit.y, 5u);
            reg(0x05Cu, 0u);
            reg(0x05Eu, 0u);
            CHECK_EQ(a->blit.width, 2048u);
            CHECK_EQ(a->blit.y, 32768u);
            reg(0x05Eu, 0x0800u);
            CHECK_EQ(a->blit.width, 2048u);
            reg(0x05Eu, 0x0009u);
            CHECK_EQ(a->blit.width, 9u);
        }
        amiga_blit_reset(&a->blit);
        reg(0x1DCu, 0xF7DFu);
        CHECK_EQ(a->pal, chips == 0u);
        /* its number is the chip's that it is, whatever it is told to do */
        for (uint32_t n = 0u; n < 2u; n++) {
            CHECK_EQ(rw(CHIPS + 0x004u) >> 8 & 0x7Fu,
                     (chips == 0u) ? 0x00u : (chips == 1u) ? 0x20u : 0x23u);
            reg(0x1DCu, 0x20u);
            CHECK(a->pal);
        }
        a->pal_made = false;
        CHECK_EQ(rw(CHIPS + 0x004u) >> 8 & 0x7Fu,
                 (chips == 0u) ? 0x10u : (chips == 1u) ? 0x30u : 0x33u);
        a->pal_made = true;
        /* bit 7 is for the long line, which the first chips do not say */
        g->lol = true;
        CHECK_EQ(rw(CHIPS + 0x004u) & 0xF9u, ((chips == 0u) ? 0u : 0x80u) | (g->v >> 8 & 1u));
        g->lol = false;
        CHECK_EQ(rw(CHIPS + 0x004u) & 0xF8u, 0u);
        g->fmode = 0u;
        reg(0x1FCu, 0x000Fu);
        CHECK_EQ(g->fmode, (chips == 2u) ? 0x000Fu : 0u);
        g->fmode = 0u;
        g->diwhigh = 0u;
        reg(0x08Eu, 0x2C81u);
        CHECK(!g->high_counts);
        reg(0x1E4u, 0x2100u);
        CHECK_EQ(g->diwhigh, (chips == 0u) ? 0u : 0x2100u);
        CHECK_EQ(g->high_counts, chips != 0u);
        reg(0x090u, 0xF4C1u); /* and either of the two forgets it */
        CHECK(!g->high_counts);
        reg(0x1E4u, 0x2100u);
        reg(0x08Eu, 0x2C81u);
        CHECK(!g->high_counts);
        CHECK_EQ(g->diwstrt, 0x2C81u);
        CHECK_EQ(g->diwstop, 0xF4C1u);
        CHECK_EQ(a->denise.strt, 0x2C81u);
        CHECK_EQ(a->denise.stop, 0xF4C1u);
    }
    a->chips = AMIGA_OCS;
    regl(0x020u, 0x12345679u);
    CHECK_EQ(a->disk.pt, 0x145678u);
    reg(0x07Eu, 0x4489u);
    CHECK_EQ(a->disk.sync, 0x4489u);
    regl(0x080u, 0x0003FFFFu);
    regl(0x084u, 0x00045678u);
    CHECK_EQ(g->coplc[0], 0x3FFFEu);
    CHECK_EQ(g->coplc[1], 0x45678u);
    reg(0x08Au, 0u);
    CHECK_EQ(g->cop_pc, 0x45678u);
    CHECK_EQ(g->cop, AMIGA_COP_FIRST);
    reg(0x088u, 0u);
    CHECK_EQ(g->cop_pc, 0x3FFFEu);
    (void)rw(CHIPS + 0x08Au); /* a read is a strobe as well */
    CHECK_EQ(g->cop_pc, 0x45678u);
    (void)rw(CHIPS + 0x088u);
    CHECK_EQ(g->cop_pc, 0x3FFFEu);
    reg(0x092u, 0x0038u);
    reg(0x094u, 0x00D0u);
    CHECK_EQ(g->ddfstrt, 0x38u);
    CHECK_EQ(g->ddfstop, 0xD0u);
    reg(0x108u, 0xFFFFu);
    reg(0x10Au, 0x0029u);
    CHECK_EQ((uint32_t)(int32_t)g->bplmod[0], 0xFFFFFFFEu);
    CHECK_EQ(g->bplmod[1], 0x28u);
    a->denise.chips = AMIGA_AGA; /* the last two are the later ones' */
    for (uint32_t i = 0u; i < 5u; i++) {
        static const uint16_t k_at[] = {0x100u, 0x102u, 0x104u, 0x106u, 0x10Cu};

        reg(k_at[i], 0x1200u + i);
        CHECK_EQ(a->denise.con[i], 0x1200u + i);
    }
    a->denise.chips = AMIGA_OCS;
    CHECK_EQ(g->bplcon0, 0x1200u);
    for (uint32_t i = 0u; i < 32u; i++) {
        reg(0x180u + 2u * i, 0x0F00u + i);
        CHECK_EQ(a->denise.colour[i], 0x0F00u + i);
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        const uint32_t at = 0x0A0u + 16u * i;

        regl(at, 0x00023457u + 0x10000u * i);
        reg(at + 4u, 0x100u + i);
        reg(at + 6u, 0x200u + i);
        reg(at + 8u, 0x20u + i);
        CHECK_EQ(a->audio.voice[i].location & ~1u, 0x23456u + 0x10000u * i);
        CHECK_EQ(a->audio.voice[i].length, 0x100u + i);
        CHECK_EQ(a->audio.voice[i].period, 0x200u + i);
        CHECK_EQ(a->audio.voice[i].volume, 0x20u + i);
    }
    /* the three that set and clear by bit 15 */
    {
        static const struct {
            uint32_t write, read, mask;
        } k[] = {{0x096u, 0x002u, 0x07FFu}, {0x09Au, 0x01Cu, 0x7FFFu},
                 {0x09Cu, 0x01Eu, 0x7FFFu}, {0x09Eu, 0x010u, 0x7FFFu}};

        a->blit.zero = false;
        for (uint32_t i = 0u; i < 4u; i++) {
            uint32_t want = 0u;

            reg(k[i].write, 0x7FFFu);
            for (uint32_t n = 0u; n < 200u; n++) {
                v = rnd() & 0xFFFFu;
                if (i == 0u) {
                    v &= ~0x000Fu; /* the voices' ask for memory */
                }
                reg(k[i].write, v);
                want = ((v & 0x8000u) != 0u) ? want | (v & k[i].mask) : want & ~v;
                CHECK_EQ(rw(CHIPS + k[i].read), want);
            }
            reg(k[i].write, 0x7FFFu);
        }
    }
    reg(0x09Eu, 0x80A5u);
    CHECK_EQ(a->audio.attached, 0xA5u);
    /* the voices' DMA is with the master switch */
    reg(0x096u, 0x8005u);
    CHECK(!a->audio.voice[0].on && !a->audio.voice[2].on);
    reg(0x096u, 0x8200u);
    CHECK(a->audio.voice[0].on && !a->audio.voice[1].on && a->audio.voice[2].on);
    reg(0x096u, 0x0001u);
    CHECK(!a->audio.voice[0].on && a->audio.voice[2].on);
    reg(0x096u, 0x0200u);
    CHECK(!a->audio.voice[2].on);
    /* where the beam is, and what else is in those; the blitter's two bits */
    for (uint32_t i = 0u; i < 2000u; i++) {
        const agnus_t was = *g;
        const uint32_t chips = i % 3u;
        const uint32_t id = (chips == 0u) ? 0u : (chips == 1u) ? 0x20u : 0x23u;

        g->v = below(2048u);
        g->h = below(227u);
        g->lof = below(2u) != 0u;
        g->dmacon = (uint16_t)below(0x800u);
        a->chips = (amiga_chips_t)chips;
        a->blit.busy = below(2u) != 0u;
        a->blit.zero = below(2u) != 0u;
        CHECK_EQ(amiga_reg_read(a, 0x006u), (g->v & 0xFFu) << 8 | g->h);
        CHECK_EQ(amiga_reg_read(a, 0x004u),
                 (g->lof ? 0x8000u : 0u) | id << 8 |
                     (g->v >> 8 & (chips == 0u ? 1u : 7u)));
        CHECK_EQ(amiga_reg_read(a, 0x002u), (a->blit.busy ? 0x4000u : 0u) |
                                                (a->blit.zero ? 0x2000u : 0u) | g->dmacon);
        *g = was;
    }
    a->chips = AMIGA_OCS;
    a->blit.busy = a->blit.zero = false;
    CHECK_EQ(amiga_reg_read(a, 0x088u), 0xFFFFu);
    /* the kind of the frame, and whether the Copper may write everywhere */
    for (uint32_t i = 0u; i < 64u; i++) {
        v = rnd() & 0xFFFFu;
        amiga_reg_write(a, 0x02Au, (uint16_t)v);
        CHECK_EQ(g->lof, v >> 15);
        amiga_reg_write(a, 0x02Eu, (uint16_t)v);
        CHECK_EQ(g->danger, v >> 1 & 1u);
    }
    /* RESET takes Paula's back */
    a->intreq = a->intena = a->adkcon = a->potgo = a->serdatr = 0xFFFFu;
    a->audio.attached = 0xFFu;
    a->rx_at = ~0ull;
    a->tx_waits = a->tx_busy = true;
    c->reset_out(c->reset_ctx);
    CHECK_EQ(a->intreq | a->intena | a->adkcon | a->potgo | a->serdatr, 0u);
    CHECK_EQ(a->audio.attached, 0u);
    CHECK_EQ64(a->rx_at, 0u);
    CHECK(!a->tx_waits && !a->tx_busy);
    /* what can only be written reads as nothing driven */
    CHECK_EQ(rw(CHIPS + 0x180u), 0xFFFFu);
    CHECK_EQ(rw(CHIPS + 0x012u), 0u);
    CHECK_EQ(rw(CHIPS + 0x014u), 0u);
}

/* Chapter 7's table: a request, by its bit, is one of six levels. */
static void test_interrupts(void)
{
    static const uint8_t k_level[14] = {1, 1, 1, 2, 3, 3, 3, 4, 4, 4, 4, 5, 5, 6};

    fresh("");
    for (uint32_t i = 0u; i < 14u; i++) {
        reg(0x09Cu, 0x8000u | 1u << i);
        CHECK_EQ(levels(), 0u);
        reg(0x09Au, 0x8000u | 1u << i);
        CHECK_EQ(levels(), 0u); /* and not without the master's leave */
        reg(0x09Au, 0xC000u);
        CHECK_EQ(levels(), 1u << k_level[i]);
        reg(0x09Cu, 1u << i);
        CHECK_EQ(levels(), 0u);
        amiga_raise(a, i);
        CHECK_EQ(levels(), 1u << k_level[i]);
        reg(0x09Au, 0x4000u);
        CHECK_EQ(levels(), 0u);
        reg(0x09Cu, 0x7FFFu);
        reg(0x09Au, 0x7FFFu);
    }
    /* and the master's own bit, asked for by a program: the sixth */
    reg(0x09Au, 0xC000u);
    CHECK_EQ(levels(), 0u);
    reg(0x09Cu, 0xC000u);
    CHECK_EQ(levels(), 0x40u);
    reg(0x09Cu, 0x7FFFu);
    reg(0x09Au, 0xFFFFu);
    reg(0x09Cu, 0xBFFFu);
    CHECK_EQ(levels(), 0x7Eu);
    reg(0x09Cu, 0x0007u);
    CHECK_EQ(levels(), 0x7Cu);
    reg(0x09Cu, 0x7FFFu);
    CHECK_EQ(levels(), 0u);

    /* a CIA that still asks is there again as it is cleared */
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t base = (i == 0u) ? CIA_A : CIA_B;
        const uint32_t bit = (i == 0u) ? 1u << 3 : 1u << 13;

        wb(base + 0xD00u, 0x84u); /* its clock's alarm */
        wb(base + 0xF00u, 0x80u);
        wb(base + 0xA00u, 0u);
        wb(base + 0x900u, 0u);
        wb(base + 0x800u, 3u);
        wb(base + 0xF00u, 0u);
        wb(base + 0xA00u, 0u);
        wb(base + 0x900u, 0u);
        wb(base + 0x800u, 0u);
        CHECK_EQ(rw(CHIPS + 0x01Eu) & bit, 0u);
        for (uint32_t n = 0u; n < 3u; n++) {
            CHECK_EQ(a->cia[i].irq_on, false);
            pass((i == 0u) ? 313u * 227u : 227u);
        }
        CHECK_EQ(rw(CHIPS + 0x01Eu) & bit, bit);
        CHECK_EQ(levels() & ((i == 0u) ? 4u : 0x40u), (i == 0u) ? 4u : 0x40u);
        reg(0x09Cu, bit);
        CHECK_EQ(rw(CHIPS + 0x01Eu) & bit, bit);
        CHECK_EQ(rb(base + 0xD00u) & 0x84u, 0x84u); /* that is its answer */
        reg(0x09Cu, bit);
        CHECK_EQ(rw(CHIPS + 0x01Eu) & bit, 0u);
        wb(base + 0xD00u, 0x7Fu);
    }
}

/* ------------------------------------------------------------------ */
/* The CIAs                                                            */
/* ------------------------------------------------------------------ */

/* Appendix F: A is on the odd bytes with address line 12 low, B on the even
 * ones with 13 low, and an access of it keeps to the E clock. */
static void test_cias(void)
{
    uint32_t added[16] = {0u};

    fresh("");
    /* the high byte of timer A's latch, of each */
    ww(0xBFC400u, 0x1122u); /* both of them, at once */
    CHECK_EQ(a->cia[0].t[0].latch & 0xFFu, 0x22u);
    CHECK_EQ(a->cia[1].t[0].latch & 0xFFu, 0x11u);
    wb(CIA_A + 0x400u, 0x33u);
    CHECK_EQ(a->cia[0].t[0].latch & 0xFFu, 0x33u);
    CHECK_EQ(a->cia[1].t[0].latch & 0xFFu, 0x11u);
    wb(CIA_B + 0x400u, 0x44u);
    CHECK_EQ(a->cia[0].t[0].latch & 0xFFu, 0x33u);
    CHECK_EQ(a->cia[1].t[0].latch & 0xFFu, 0x44u);
    wb(CIA_A - 1u + 0x400u, 0x55u); /* the other byte of A's */
    wb(CIA_B + 1u + 0x400u, 0x66u);
    CHECK_EQ(a->cia[0].t[0].latch & 0xFFu, 0x33u);
    CHECK_EQ(a->cia[1].t[0].latch & 0xFFu, 0x44u);
    wb(0xA0E401u, 0x77u); /* the lines above 13 are not looked at */
    CHECK_EQ(a->cia[0].t[0].latch & 0xFFu, 0x77u);
    wb(0xBFF400u, 0x88u); /* nobody's */
    wb(0xBFF401u, 0x88u);
    CHECK_EQ(a->cia[0].t[0].latch & 0xFFu, 0x77u);
    CHECK_EQ(a->cia[1].t[0].latch & 0xFFu, 0x44u);
    wb(CIA_A + 0x300u, 0xFFu);
    wb(CIA_A + 0x100u, 0xA5u);
    wb(CIA_B + 0x200u, 0xFFu);
    wb(CIA_B, 0x5Au);
    CHECK_EQ(rb(CIA_A + 0x100u), 0xA5u);
    CHECK_EQ(rb(CIA_A + 0x100u - 1u), 0xFFu);
    CHECK_EQ(rb(CIA_B), 0x5Au);
    CHECK_EQ(rb(CIA_B + 1u), 0xFFu);
    CHECK_EQ(rw(CIA_B), 0x5AFFu);
    CHECK_EQ(rw(CIA_A - 1u + 0x100u), 0xFFA5u);
    CHECK_EQ(rw(0xBFF100u), 0xFFFFu);

    /* 10 to 19 periods for what takes another device four */
    for (uint32_t n = 0u; n < 4000u; n++) {
        uint64_t from;

        c->cycles += below(40u);
        from = c->cycles;
        (n % 2u == 0u) ? (void)rb(CIA_A) : wb(CIA_A + 0x300u, 0u);
        CHECK(c->cycles >= from + 6u && c->cycles <= from + 15u);
        CHECK_EQ((c->cycles + 8u) % 10u, 0u);
        added[c->cycles - from]++;
    }
    for (uint32_t i = 6u; i <= 15u; i++) {
        CHECK(added[i] > 200u);
    }
    /* their timers count that clock: a tenth of the processor's */
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t base = (i == 0u) ? CIA_A : CIA_B;
        uint32_t t0, t1;

        wb(base + 0x400u, 0xFFu);
        wb(base + 0x500u, 0xFFu);
        wb(base + 0xE00u, 0x11u);
        pass(1000u);
        t0 = rb(base + 0x400u) | rb(base + 0x500u) << 8;
        pass(50000u);
        t1 = rb(base + 0x400u) | rb(base + 0x500u) << 8;
        CHECK((uint16_t)(t0 - t1) >= 10000u && (uint16_t)(t0 - t1) <= 10010u);
        wb(base + 0xE00u, 0u);
    }
    /* A's clock counts frames, B's lines */
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t base = (i == 0u) ? CIA_A : CIA_B;

        wb(base + 0xA00u, 0u);
        wb(base + 0x900u, 0u);
        wb(base + 0x800u, 0u);
    }
    {
        const uint64_t lines = a->agnus.at;

        pass(10u * 313u * 227u);
        CHECK_EQ(rb(CIA_A + 0xA00u) << 16 | rb(CIA_A + 0x900u) << 8 | rb(CIA_A + 0x800u),
                 10u);
        CHECK_EQ(rb(CIA_B + 0xA00u) << 16 | rb(CIA_B + 0x900u) << 8 | rb(CIA_B + 0x800u),
                 3130u);
        CHECK(a->agnus.at > lines);
    }
    /* the light, and with it the filter */
    CHECK(!a->audio.filter); /* the port is not driven: high */
    wb(CIA_A + 0x200u, 3u);
    wb(CIA_A, 0u);
    CHECK(a->audio.filter);
    wb(CIA_A, 2u);
    CHECK(!a->audio.filter);
}

/* ------------------------------------------------------------------ */
/* The serial port                                                     */
/* ------------------------------------------------------------------ */

static void test_serial(void)
{
    static const char k_text[] = "Amb\1d"; /* the fourth is a 0 */
    uint64_t from;
    uint32_t came = 0u;

    for (uint32_t period = 100u; period < 1000u; period += 271u) {
        fresh("");
        CHECK_EQ(rw(CHIPS + 0x018u) & 0x7C00u, 0x3800u); /* empty, both */
        reg(0x032u, period);
        amiga_reg_write(a, 0x030u, 0x100u | 'x');
        from = a->agnus.at;
        CHECK_EQ(a->intreq & 1u, 1u); /* it has gone into the other */
        CHECK_EQ(rw(CHIPS + 0x018u) & 0x7CFFu, 0x2800u);
        reg(0x09Cu, 1u);
        amiga_reg_write(a, 0x030u, 0x100u | 'y');
        CHECK_EQ(a->intreq & 1u, 0u);
        CHECK_EQ(rw(CHIPS + 0x018u) & 0x70FFu, 0u);
        /* start, eight, stop: ten bits of period + 1, and seen as a line ends */
        amiga_serial_run(a, from + 10u * (period + 1u) - 1u);
        CHECK_EQ(g_nsent, 0u);
        amiga_serial_run(a, from + 10u * (period + 1u));
        CHECK_EQ(g_nsent, 1u);
        CHECK_EQ(g_sent[0], 'x');
        CHECK_EQ(a->intreq & 1u, 1u);
        CHECK_EQ(rw(CHIPS + 0x018u) & 0x7CFFu, 0x2800u);
        amiga_serial_run(a, from + 20u * (period + 1u) - 1u);
        CHECK_EQ(g_nsent, 1u);
        amiga_serial_run(a, from + 20u * (period + 1u));
        CHECK_EQ(g_nsent, 2u);
        CHECK_EQ(g_sent[1], 'y');
        CHECK_EQ(rw(CHIPS + 0x018u) & 0x7C00u, 0x3800u);
        /* nine bits and two of stop are twelve */
        amiga_reg_write(a, 0x030u, 0x600u | 'z');
        from = a->agnus.at;
        amiga_serial_run(a, from + 12u * (period + 1u) - 1u);
        CHECK_EQ(g_nsent, 2u);
        amiga_serial_run(a, from + 12u * (period + 1u));
        CHECK_EQ(g_nsent, 3u);
        reg(0x032u, 0x8000u | period); /* bit 15 is not of the period */
        amiga_reg_write(a, 0x030u, 0x100u | 'w');
        pass(10u * (period + 1u) + 227u);
        CHECK_EQ(g_nsent, 4u);
    }
    /* what comes: one at a time, no faster than the line, and none lost while
     * the last has not been taken */
    fresh("");
    reg(0x032u, 371u); /* 9600 */
    g_typed = k_text;
    for (uint32_t i = 0u; i < 400u && came < 5u; i++) {
        pass(227u);
        if ((rw(CHIPS + 0x01Eu) & 0x0800u) != 0u) {
            const uint32_t want = (came == 3u) ? 0u : (uint8_t)k_text[came];

            CHECK_EQ(rw(CHIPS + 0x018u), 0x7900u | want);
            CHECK(came == 0u || a->agnus.at - from >= 3720u);
            pass(5000u);
            CHECK_EQ(rw(CHIPS + 0x018u) & 0xFFu, want);
            from = a->agnus.at;
            reg(0x09Cu, 0x0800u);
            came++;
            from = a->agnus.at - 5000u;
        }
    }
    CHECK_EQ(came, 5u);
    pass(20000u);
    CHECK_EQ(rw(CHIPS + 0x01Eu) & 0x0800u, 0u);
    /* and taken at once, one is ten bits after another */
    g_typed = "ab";
    while ((a->intreq & 0x0800u) == 0u) {
        pass(50u);
    }
    from = a->agnus.at;
    reg(0x09Cu, 0x0800u);
    while ((a->intreq & 0x0800u) == 0u) {
        pass(50u);
    }
    CHECK(a->agnus.at - from >= 3720u - 300u && a->agnus.at - from <= 3720u + 300u);
    /* nothing need be at the other end */
    a->io.serial_rx = NULL;
    a->io.serial_tx = NULL;
    reg(0x09Cu, 0x0800u);
    amiga_reg_write(a, 0x030u, 0x155u);
    pass(20000u);
    CHECK_EQ(a->intreq & 0x0800u, 0u);
    CHECK_EQ(rw(CHIPS + 0x018u) & 0x7C00u, 0x3800u);
}

/* ------------------------------------------------------------------ */
/* The keyboard                                                        */
/* ------------------------------------------------------------------ */

static void press(uint32_t code, bool down)
{
    emu_input_post(&g_keyboard, code, down ? 1u : 0u);
}

/* What the program of CIA A does with a byte: take it, and pull the line. */
static bool typed(uint8_t *code)
{
    uint8_t v;

    if ((rb(CIA_A + 0xD00u) & 8u) == 0u) {
        return false;
    }
    v = (uint8_t)~rb(CIA_A + 0xC00u);
    *code = (uint8_t)(v >> 1 | v << 7);
    wb(CIA_A + 0xE00u, 0x40u);
    pass(400u);
    wb(CIA_A + 0xE00u, 0u);
    return true;
}

static bool wait_key(uint8_t *code, uint32_t lines)
{
    for (uint32_t i = 0u; i < lines; i++) {
        pass(227u);
        if (typed(code)) {
            return true;
        }
    }
    return false;
}

static void test_keyboard(void)
{
    /* appendix G's figure, by what is printed on the keys, against evdev's */
    static const uint8_t k[][2] = {
        {41, 0x00},  {2, 0x01},   {3, 0x02},   {4, 0x03},   {5, 0x04},   {6, 0x05},
        {7, 0x06},   {8, 0x07},   {9, 0x08},   {10, 0x09},  {11, 0x0A},  {12, 0x0B},
        {13, 0x0C},  {43, 0x0D},  {82, 0x0F},  {16, 0x10},  {17, 0x11},  {18, 0x12},
        {19, 0x13},  {20, 0x14},  {21, 0x15},  {22, 0x16},  {23, 0x17},  {24, 0x18},
        {25, 0x19},  {26, 0x1A},  {27, 0x1B},  {79, 0x1D},  {80, 0x1E},  {81, 0x1F},
        {30, 0x20},  {31, 0x21},  {32, 0x22},  {33, 0x23},  {34, 0x24},  {35, 0x25},
        {36, 0x26},  {37, 0x27},  {38, 0x28},  {39, 0x29},  {40, 0x2A},  {75, 0x2D},
        {76, 0x2E},  {77, 0x2F},  {86, 0x30},  {44, 0x31},  {45, 0x32},  {46, 0x33},
        {47, 0x34},  {48, 0x35},  {49, 0x36},  {50, 0x37},  {51, 0x38},  {52, 0x39},
        {53, 0x3A},  {83, 0x3C},  {71, 0x3D},  {72, 0x3E},  {73, 0x3F},  {57, 0x40},
        {14, 0x41},  {15, 0x42},  {96, 0x43},  {28, 0x44},  {1, 0x45},   {111, 0x46},
        {74, 0x4A},  {103, 0x4C}, {108, 0x4D}, {106, 0x4E}, {105, 0x4F}, {59, 0x50},
        {60, 0x51},  {61, 0x52},  {62, 0x53},  {63, 0x54},  {64, 0x55},  {65, 0x56},
        {66, 0x57},  {67, 0x58},  {68, 0x59},  {69, 0x5A},  {70, 0x5B},  {98, 0x5C},
        {55, 0x5D},  {78, 0x5E},  {87, 0x5F},  {102, 0x5F}, {42, 0x60},  {54, 0x61},
        {29, 0x63},  {97, 0x63},  {56, 0x64},  {100, 0x65}, {125, 0x66}, {88, 0x66}, {126, 0x67},
        {127, 0x67}};
    uint8_t v = 0u;
    uint64_t from;

    fresh("");
    /* it says that it has woken: nothing was held down meanwhile */
    CHECK(!wait_key(&v, 4200u));
    CHECK(wait_key(&v, 220u));
    CHECK_EQ(v, 0xFDu);
    CHECK(wait_key(&v, 20u));
    CHECK_EQ(v, 0xFEu);
    CHECK(!wait_key(&v, 700u));
    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        press(k[i][0], true);
        CHECK(wait_key(&v, 700u));
        CHECK_EQ(v, k[i][1]);
        press(k[i][0], true); /* the host's own repeats are none */
        CHECK(!wait_key(&v, 700u));
        press(k[i][0], false);
        CHECK(wait_key(&v, 700u));
        CHECK_EQ(v, k[i][1] | 0x80u);
    }
    for (uint32_t i = 84u; i < 256u; i++) { /* and no other is one */
        bool is = false;

        for (uint32_t n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
            is = is || k[n][0] == i;
        }
        if (!is) {
            press(i, true);
            press(i, false);
        }
    }
    CHECK(!wait_key(&v, 700u));
    /* caps lock has a light: down as it goes on, up as it goes off */
    press(58u, true);
    CHECK(wait_key(&v, 700u));
    CHECK_EQ(v, 0x62u);
    press(58u, false);
    CHECK(!wait_key(&v, 700u));
    press(58u, true);
    CHECK(wait_key(&v, 700u));
    CHECK_EQ(v, 0xE2u);

    /* a byte nobody answers: after 143 ms it sends ones until somebody does,
     * then that the last was lost, and that one again */
    press(30u, true);
    for (uint32_t i = 0u; i < 700u && (a->cia[0].icr & 8u) == 0u; i++) {
        pass(227u);
    }
    from = a->agnus.at;
    CHECK(rb(CIA_A + 0xD00u) & 8u);
    pass(500000u);
    CHECK_EQ(a->input.lost, false);
    pass(8000u);
    CHECK(a->input.lost);
    CHECK_EQ(rb(CIA_A + 0xD00u) & 8u, 0u); /* a bit, not eight */
    pass(507000u * 7u + 2000u);
    CHECK(a->agnus.at - from > 4000000u);
    CHECK_EQ(rb(CIA_A + 0xD00u) & 8u, 8u); /* and now it is */
    CHECK_EQ(rb(CIA_A + 0xC00u), 0x00u);
    wb(CIA_A + 0xE00u, 0x40u);
    pass(400u);
    wb(CIA_A + 0xE00u, 0u);
    CHECK(wait_key(&v, 700u));
    CHECK_EQ(v, 0xF9u);
    CHECK(wait_key(&v, 700u));
    CHECK_EQ(v, 0x20u);
    press(30u, false);
    CHECK(wait_key(&v, 700u));
    CHECK_EQ(v, 0xA0u);
    CHECK(!wait_key(&v, 700u));

    /* eight bits of 60 us, from the line after, and the wire is high again */
    press(30u, true);
    amiga_input_poll(a);
    from = a->agnus.at;
    for (uint32_t i = 0u; i < 100u && (a->cia[0].icr & 8u) == 0u; i++) {
        pass(50u);
    }
    CHECK(a->agnus.at - from >= 1700u && a->agnus.at - from <= 1700u + 228u + 50u);
    CHECK(a->cia[0].sp_in);
    CHECK(wait_key(&v, 1u));
    press(30u, false);
    CHECK(wait_key(&v, 700u));

    /* a pulse too short for it to see is no answer */
    press(31u, true);
    for (uint32_t i = 0u; i < 700u && (a->cia[0].icr & 8u) == 0u; i++) {
        pass(227u);
    }
    amiga_input_handshake(a, false);
    a->agnus.at += 2u;
    amiga_input_handshake(a, true);
    CHECK_EQ(a->input.have, 1u);
    a->agnus.at += 2u;
    amiga_input_handshake(a, false);
    a->agnus.at += 3u;
    amiga_input_handshake(a, true);
    CHECK_EQ(a->input.have, 0u);
    (void)rb(CIA_A + 0xD00u);

    /* more keys than it has room for: the last says so */
    fresh("");
    pass(1010000u);
    for (uint32_t i = 0u; i < 20u; i++) {
        press(2u + i % 10u, true);
        press(2u + i % 10u, false);
        pass(313u * 227u);
    }
    {
        uint32_t n = 0u;
        uint8_t last = 0u;

        CHECK(rb(CIA_A + 0xD00u) & 8u);
        wb(CIA_A + 0xE00u, 0x40u);
        pass(400u);
        wb(CIA_A + 0xE00u, 0u);
        while (wait_key(&v, 700u)) {
            n++;
            last = v;
        }
        CHECK(n >= 30u && n <= 33u);
        CHECK_EQ(last, 0xFAu);
    }
}

/* Control and both of the Amiga keys. */
static void test_three_keys(void)
{
    uint32_t did;

    fresh("");
    c->r[0] = 0x1234u;
    reg(0x09Au, 0xC020u);
    low_memory();
    press(29u, true);
    press(126u, true); /* the right one alone, and then the left */
    pass(313u * 227u);
    CHECK(!a->reset_asked);
    press(126u, false);
    press(125u, true);
    pass(313u * 227u);
    CHECK(!a->reset_asked);
    press(126u, true);
    pass(313u * 227u);
    CHECK(a->reset_asked);
    c->pc = 0x100u;
    (void)amiga_frontend.run((emu_cpu_t *)(void *)c, 1u, &did);
    CHECK(!a->reset_asked);
    CHECK_EQ(c->pc, ROM_AT + LOOP);
    CHECK_EQ(c->r[15], 0x4000u);
    CHECK_EQ(a->intena, 0u);
    CHECK(a->overlay);
    CHECK(!a->input.held[0x63]);
}

/* ------------------------------------------------------------------ */
/* The two ports                                                       */
/* ------------------------------------------------------------------ */

static void test_ports(void)
{
    uint32_t x = 500u, y = 500u;
    uint32_t was;

    fresh("joystick");
    emu_input_motion(&g_mouse, x, y);
    pass(313u * 227u);
    was = rw(CHIPS + 0x00Au);
    pass(313u * 227u);
    CHECK_EQ(rw(CHIPS + 0x00Au), was); /* its first place is no movement */
    for (uint32_t i = 0u; i < 400u; i++) {
        const int32_t dx = (int32_t)below(101u) - 50;
        const int32_t dy = (int32_t)below(101u) - 50;
        const uint32_t before = rw(CHIPS + 0x00Au);
        uint32_t now;

        x += (uint32_t)(2 * dx);
        y += (uint32_t)(2 * dy);
        emu_input_motion(&g_mouse, x, y);
        pass(313u * 227u);
        now = rw(CHIPS + 0x00Au);
        CHECK_EQ((uint8_t)(now - before), (uint8_t)dx);
        CHECK_EQ((uint8_t)((now >> 8) - (before >> 8)), (uint8_t)dy);
    }
    /* two of the picture's pixels to a count, and none is lost */
    was = rw(CHIPS + 0x00Au);
    for (uint32_t i = 0u; i < 10u; i++) {
        emu_input_motion(&g_mouse, ++x, --y);
        pass(313u * 227u);
    }
    CHECK_EQ((uint8_t)(rw(CHIPS + 0x00Au) - was), 5u);
    CHECK_EQ((uint8_t)((rw(CHIPS + 0x00Au) >> 8) - (was >> 8)), (uint8_t)-5);
    /* a leap is not more than a program can see in a frame */
    was = rw(CHIPS + 0x00Au);
    emu_input_motion(&g_mouse, x + 500u, y - 500u);
    pass(313u * 227u);
    CHECK_EQ((uint8_t)(rw(CHIPS + 0x00Au) - was), 120u);
    CHECK_EQ((uint8_t)((rw(CHIPS + 0x00Au) >> 8) - (was >> 8)), (uint8_t)-120);
    pass(313u * 227u);
    pass(313u * 227u);
    CHECK_EQ((uint8_t)(rw(CHIPS + 0x00Au) - was), 250u);
    CHECK_EQ((uint8_t)((rw(CHIPS + 0x00Au) >> 8) - (was >> 8)), (uint8_t)-250);
    /* the counters are written both together, but for their low two bits */
    was = rw(CHIPS + 0x00Au);
    reg(0x036u, 0xA7C5u);
    CHECK_EQ(rw(CHIPS + 0x00Au), (0xA7C5u & 0xFCFCu) | (was & 0x0303u));
    CHECK_EQ(rw(CHIPS + 0x00Cu) & 0xFCFCu, 0xA7C5u & 0xFCFCu);
    for (uint32_t i = 0u; i < 200u; i++) {
        const uint32_t v = rnd() & 0xFFFFu;

        reg(0x036u, v);
        CHECK_EQ(rw(CHIPS + 0x00Au), (v & 0xFCFCu) | (was & 0x0303u));
        if (i % 10u == 0u) {
            emu_input_motion(&g_mouse, x += 2u * i, y += 2u);
            pass(313u * 227u);
            was = rw(CHIPS + 0x00Au);
        }
    }

    /* its buttons: the left on the CIA, the others on the paddles' lines */
    CHECK_EQ(rb(CIA_A) & 0xC0u, 0xC0u);
    CHECK_EQ(rw(CHIPS + 0x016u), 0x5500u);
    {
        static const struct {
            uint32_t code;
            uint32_t cia, pots;
        } k[] = {{EMU_INPUT_BTN_LEFT, 0x40u, 0u},
                 {EMU_INPUT_BTN_LEFT + 1u, 0u, 0x0400u},
                 {EMU_INPUT_BTN_LEFT + 2u, 0u, 0x0100u}};

        for (uint32_t i = 0u; i < 3u; i++) {
            emu_input_post(&g_mouse, k[i].code, 1u);
            pass(313u * 227u);
            CHECK_EQ(rb(CIA_A) & 0xC0u, 0xC0u ^ k[i].cia);
            CHECK_EQ(amiga_input_fire(a), 0xC0u ^ k[i].cia); /* and no more */
            CHECK_EQ(rw(CHIPS + 0x016u), 0x5500u ^ k[i].pots);
            emu_input_post(&g_mouse, k[i].code, 0u);
            pass(313u * 227u);
            CHECK_EQ(rb(CIA_A) & 0xC0u, 0xC0u);
            CHECK_EQ(rw(CHIPS + 0x016u), 0x5500u);
        }
        emu_input_post(&g_mouse, EMU_INPUT_BTN_LEFT + 3u, 1u);
        pass(313u * 227u);
        CHECK_EQ(a->input.buttons, 0u);
    }
    /* a line that is driven is what is driven */
    reg(0x034u, 0xAA00u);
    CHECK_EQ(rw(CHIPS + 0x016u), 0u);
    reg(0x034u, 0xFF00u);
    CHECK_EQ(rw(CHIPS + 0x016u), 0x5500u);
    reg(0x034u, 0x0800u);
    CHECK_EQ(rw(CHIPS + 0x016u), 0x5100u);

    /* the joystick, as chapter 8 has a program find out: right is bit 1, left
     * bit 9, down is bit 1 against bit 0, up bit 9 against bit 8 */
    reg(0x036u, 0u);
    for (uint32_t keys = 0u; keys < 2u; keys++) {
        static const uint16_t k_code[2][6] = {{0x220u, 0x221u, 0x222u, 0x223u, 0x130u, 0x133u},
                                              {103u, 108u, 105u, 106u, 97u, 0x133u}};

        for (uint32_t m = 0u; m < 64u; m++) {
            uint32_t joy;

            for (uint32_t i = 0u; i < 6u; i++) {
                emu_input_post(&g_keyboard, k_code[keys][i], m >> i & 1u);
            }
            pass(313u * 227u);
            joy = rw(CHIPS + 0x00Cu);
            CHECK_EQ(joy & 0xFCFCu, 0u);
            CHECK_EQ(joy >> 1 & 1u, m >> 3 & 1u);
            CHECK_EQ(joy >> 9 & 1u, m >> 2 & 1u);
            CHECK_EQ((joy >> 1 ^ joy) & 1u, m >> 1 & 1u);
            CHECK_EQ((joy >> 9 ^ joy >> 8) & 1u, m & 1u);
            CHECK_EQ(rb(CIA_A) & 0x80u, ((m >> 4 & 1u) != 0u) ? 0u : 0x80u);
            CHECK_EQ(rw(CHIPS + 0x016u) & 0x4000u, ((m >> 5 & 1u) != 0u) ? 0u : 0x4000u);
            CHECK_EQ(amiga_input_fire(a) & 0x7Fu, 0x40u);
            /* a key that is the joystick's is none of the keyboard's */
            CHECK(!a->input.held[0x4C] && !a->input.held[0x4D] && !a->input.held[0x4E] &&
                  !a->input.held[0x4F] && !a->input.held[0x63]);
        }
        for (uint32_t i = 0u; i < 6u; i++) {
            emu_input_post(&g_keyboard, k_code[keys][i], 0u);
        }
        pass(313u * 227u);
    }
    emu_input_post(&g_keyboard, 100u, 1u); /* the right Alt fires as well */
    pass(313u * 227u);
    CHECK_EQ(a->input.stick, 16u);
    CHECK(!a->input.held[0x65]);
    emu_input_post(&g_keyboard, 100u, 0u);
    emu_input_post(&g_keyboard, 1u, 1u); /* the keyboard has its Escape */
    pass(313u * 227u);
    CHECK_EQ(a->input.stick, 0u);
    /* without the option the arrows are the keyboard's */
    fresh("");
    emu_input_post(&g_keyboard, 103u, 1u);
    emu_input_post(&g_keyboard, 0x220u, 1u);
    pass(313u * 227u);
    CHECK_EQ(a->input.stick, 1u);
    CHECK(a->input.held[0x4C]);
    emu_input_post(&g_keyboard, 0x131u, 1u);
    pass(313u * 227u);
    CHECK_EQ(a->input.stick, 17u);
}

/* ------------------------------------------------------------------ */
/* The drives                                                          */
/* ------------------------------------------------------------------ */

#define ADF (80u * 2u * 11u * 512u)
#define GUARD (11u * 512u) /* past the image: where its next track would be */
#define CELL 7u /* colour clocks */
#define TURN_WORDS 6334u
#define BUFFER 0x20000u

static uint8_t g_adf[2][ADF + GUARD];

/* CIA B's port B, each low when it is so. */
#define SEL(n) (8u << (n))
#define MOTOR 0x80u
#define UP_SIDE 4u
#define OUTWARDS 2u
#define STEP 1u

static uint32_t g_lines;

static void lines(uint32_t v)
{
    g_lines = v;
    wb(CIA_B + 0x100u, v);
}

static void with_disks(const char *with, uint32_t n)
{
    memset(&g_io, 0, sizeof(g_io));
    for (uint32_t d = 0u; d < n; d++) {
        for (uint32_t i = 0u; i < ADF; i++) {
            g_adf[d][i] = (uint8_t)rnd();
        }
        memset(&g_adf[d][ADF], 0xA5, GUARD);
        g_io.floppy[d].data = g_adf[d];
        g_io.floppy[d].size = ADF;
    }
    fresh(with);
    low_memory();
    wb(CIA_B + 0x300u, 0xFFu);
    lines(0xFFu);
}

/* Drive n's motor, on or off, as it is chosen; and then the drive is. */
static void choose(uint32_t n, bool motor)
{
    lines(0xFFu & ~(motor ? MOTOR : 0u));
    lines(g_lines & ~SEL(n));
}

static void step(bool outwards)
{
    lines(outwards ? g_lines | OUTWARDS : g_lines & ~OUTWARDS);
    lines(g_lines & ~STEP);
    lines(g_lines | STEP);
}

static uint32_t says(void)
{
    return ~rb(CIA_A) & 0x3Cu; /* a line that is low says so */
}

#define SAYS_CHANGE 0x04u
#define SAYS_PROTECT 0x08u
#define SAYS_TRACK0 0x10u
#define SAYS_READY 0x20u

static void test_drive_lines(void)
{
    with_disks("", 1u);
    CHECK_EQ(says(), 0u); /* none is chosen */
    choose(0u, false);
    CHECK_EQ(says(), SAYS_CHANGE | SAYS_TRACK0); /* it was put in while off */
    choose(1u, false);
    CHECK_EQ(says(), 0u); /* there is none */
    choose(0u, true);
    CHECK_EQ(says(), SAYS_CHANGE | SAYS_TRACK0);
    pass(1390000u);
    CHECK_EQ(says() & SAYS_READY, 0u);
    pass(20000u); /* 0.4 s: it is up to speed */
    CHECK_EQ(says() & SAYS_READY, SAYS_READY);
    step(true); /* there is nothing further out, and the change is seen */
    CHECK_EQ(says(), SAYS_READY | SAYS_TRACK0);
    CHECK_EQ(a->disk.drive[0].cylinder, 0u);
    step(false);
    CHECK_EQ(says(), SAYS_READY);
    CHECK_EQ(a->disk.drive[0].cylinder, 1u);
    for (uint32_t i = 2u; i < 100u; i++) {
        step(false);
        CHECK_EQ(a->disk.drive[0].cylinder, (i < 83u) ? i : 83u);
    }
    for (uint32_t i = 83u; i-- != 0u;) {
        step(true);
        CHECK_EQ(a->disk.drive[0].cylinder, i);
        CHECK_EQ(says(), SAYS_READY | ((i == 0u) ? SAYS_TRACK0 : 0u));
    }
    /* the motor's line is looked at as a drive is chosen, and no other time */
    lines(g_lines | MOTOR);
    CHECK(a->disk.drive[0].motor);
    choose(0u, false);
    CHECK(!a->disk.drive[0].motor);
    CHECK_EQ(says(), SAYS_TRACK0);
    lines(g_lines & ~MOTOR);
    CHECK(!a->disk.drive[0].motor);
    /* one that is not chosen does not step */
    lines(0xFFu & ~OUTWARDS);
    lines(g_lines & ~STEP);
    lines(g_lines | STEP);
    CHECK_EQ(a->disk.drive[0].cylinder, 0u);
    /* a turn is 101,344 cells, and its beginning is CIA B's pin FLAG */
    choose(0u, true);
    (void)rb(CIA_B + 0xD00u);
    {
        uint32_t turns = 0u;

        for (uint32_t i = 0u; i < 40u; i++) {
            pass(TURN_WORDS * 16u * CELL / 4u);
            turns += (rb(CIA_B + 0xD00u) >> 4) & 1u;
        }
        CHECK(turns == 10u || turns == 11u);
    }

    /* one outside, without a disk and with one that is not to be written */
    with_disks("drives=2", 1u);
    choose(1u, false);
    CHECK_EQ(says(), SAYS_CHANGE | SAYS_PROTECT | SAYS_TRACK0 | SAYS_READY);
    step(false);
    CHECK_EQ(says(), SAYS_CHANGE | SAYS_PROTECT | SAYS_READY);
    choose(1u, true);
    pass(1500000u);
    CHECK_EQ(says(), SAYS_CHANGE | SAYS_PROTECT); /* nothing turns */
    g_io.floppy[1].data = g_adf[1];
    g_io.floppy[1].size = ADF;
    g_io.floppy[1].read_only = true;
    CHECK(switch_on(MB, "") == NULL);
    low_memory();
    wb(CIA_B + 0x300u, 0xFFu);
    choose(1u, false);
    step(false);
    CHECK_EQ(says(), SAYS_PROTECT | SAYS_READY);
}

/* ---- a track's cells, read by a reading of chapter 8 of its own ---- */

static uint32_t chip_word(uint32_t at)
{
    return (uint32_t)a->chip[at] << 8 | a->chip[at + 1u];
}

/* What goes out with the next picture, for a light: drive 1's above. */
static uint32_t lit(void)
{
    const uint32_t n = g_shown;

    while (g_shown == n) {
        pass(1000u);
    }
    return (uint32_t)g_lit[1] << 4 | g_lit[0];
}

/* So many words by the disk's DMA, from here on. */
static void disk_dma(uint32_t words, bool write)
{
    reg(0x09Eu, 0x0400u);
    reg(0x096u, 0x8210u);
    regl(0x020u, BUFFER);
    reg(0x024u, 0x4000u);
    for (uint32_t i = 0u; i < 2u; i++) {
        reg(0x024u, 0x8000u | (write ? 0x4000u : 0u) | words);
    }
}

static void test_drive_lights(void)
{
    with_disks("drives=2", 2u);
    choose(0u, false);
    choose(1u, false);
    (void)lit();
    CHECK_EQ(lit(), 0u);
    for (uint32_t d = 0u; d < 2u; d++) {
        const uint32_t at = 4u * d;

        choose(d, true);
        CHECK_EQ(lit(), (uint32_t)EMU_FB_DRIVE_TURNS << at);
        CHECK_EQ(lit(), (uint32_t)EMU_FB_DRIVE_TURNS << at);
        pass(1500000u);
        (void)lit();
        step(false);
        CHECK_EQ(lit(), (uint32_t)EMU_FB_DRIVE_READS << at);
        CHECK_EQ(lit(), (uint32_t)EMU_FB_DRIVE_TURNS << at);
        disk_dma(20u, false); /* a few lines, and over before the picture is */
        CHECK_EQ(lit(), (uint32_t)EMU_FB_DRIVE_READS << at);
        CHECK_EQ(lit(), (uint32_t)EMU_FB_DRIVE_TURNS << at);
        disk_dma(6400u, false); /* a turn, which is ten of them */
        for (uint32_t i = 0u; i < 9u; i++) {
            CHECK_EQ(lit(), (uint32_t)EMU_FB_DRIVE_READS << at);
        }
        pass(200000u);
        (void)lit();
        CHECK_EQ(lit(), (uint32_t)EMU_FB_DRIVE_TURNS << at);
        g_told_of = g_adf[d];
        disk_dma(20u, true);
        CHECK_EQ(lit(), (uint32_t)EMU_FB_DRIVE_WRITES << at);
        CHECK_EQ(lit(), (uint32_t)EMU_FB_DRIVE_TURNS << at);
        /* a disk that is not to be written is not */
        a->disk.drive[d].disk.read_only = true;
        disk_dma(20u, true);
        CHECK_EQ(lit(), (uint32_t)EMU_FB_DRIVE_READS << at);
        (void)lit();
        choose(d, false);
        (void)lit();
        CHECK_EQ(lit(), 0u);
        /* its head can be heard with the motor off; and not another's */
        step(false);
        CHECK_EQ(lit(), (uint32_t)EMU_FB_DRIVE_READS << at);
        CHECK_EQ(lit(), 0u);
        choose(2u, false);
        step(false);
        CHECK_EQ(lit(), 0u);
    }
    /* nor one's that is not there */
    a->disk.drive[1].here = false;
    choose(1u, true);
    CHECK_EQ(lit(), 0u);
}

static uint32_t half(uint32_t at) /* 32 cells that a program has read */
{
    return chip_word(at) << 16 | chip_word(at + 2u);
}

/* The data of `at` and `apart` further on: the odd bits first. */
static uint32_t joined(uint32_t at, uint32_t apart)
{
    uint32_t v = 0u;
    const uint32_t odd = half(at);
    const uint32_t even = half(at + apart);

    for (uint32_t i = 0u; i < 16u; i++) {
        v |= (even >> (2u * i) & 1u) << (2u * i);
        v |= (odd >> (2u * i) & 1u) << (2u * i + 1u);
    }
    return v;
}

/* No two ones side by side, and no more than three noughts. */
static bool good_cells(uint32_t at, uint32_t words)
{
    uint32_t noughts = 0u;
    uint32_t last = 0u;

    for (uint32_t i = 0u; i < 16u * words; i++) {
        const uint32_t bit = chip_word(at + 2u * (i / 16u)) >> (15u - i % 16u) & 1u;

        if ((bit != 0u && last != 0u) || (noughts == 3u && bit == 0u)) {
            return false;
        }
        noughts = (bit != 0u) ? 0u : noughts + 1u;
        last = bit;
    }
    return true;
}

static bool read_track(uint32_t words, uint32_t sync)
{
    memset(&a->chip[BUFFER], 0, 2u * words + 4u);
    reg(0x07Eu, sync);
    reg(0x09Eu, (sync != 0u) ? 0x8500u : 0x0400u);
    reg(0x096u, 0x8210u);
    regl(0x020u, BUFFER);
    reg(0x09Cu, 0x1002u);
    reg(0x024u, 0x4000u);
    reg(0x024u, 0x8000u | words);
    CHECK_EQ(rw(CHIPS + 0x01Au) & 0x4000u, 0u);
    reg(0x024u, 0x8000u | words);
    CHECK_EQ(rw(CHIPS + 0x01Au) & 0x4000u, 0x4000u);
    for (uint32_t i = 0u; i < 3000u; i++) {
        pass(1000u);
        if ((rw(CHIPS + 0x01Eu) & 2u) != 0u) {
            CHECK_EQ(rw(CHIPS + 0x01Au) & 0x4000u, 0u);
            reg(0x024u, 0x4000u);
            return true;
        }
    }
    reg(0x024u, 0x4000u);
    return false;
}

static void test_reading(void)
{
    uint32_t sectors = 0u;

    with_disks("", 1u);
    choose(0u, true);
    pass(1500000u);
    for (uint32_t t = 0u; t < 160u; t += (t < 4u) ? 1u : 13u) {
        const uint32_t cylinder = t / 2u;
        uint32_t seen = 0u;
        uint32_t left = 11u;

        while (a->disk.drive[0].cylinder < cylinder) {
            step(false);
        }
        lines((t % 2u != 0u) ? g_lines & ~UP_SIDE : g_lines | UP_SIDE);
        /* the cells of two tracks can make a sync word where they meet */
        pass(60000u); /* and a program gives the head its 18 ms */
        CHECK(read_track(6800u, 0x4489u));
        CHECK_EQ(rw(CHIPS + 0x01Eu) & 0x1000u, 0x1000u);
        CHECK_EQ(a->disk.pt, BUFFER + 2u * 6800u);
        /* the first word that is stored is the one after the first sync word
         * -- which is the second of them */
        CHECK_EQ(chip_word(BUFFER), 0x4489u);
        for (uint32_t at = BUFFER; at < BUFFER + 2u * 6800u - 1100u && seen != 0x7FFu;
             at += 2u) {
            uint32_t info, s, sum = 0u;

            if (chip_word(at) != 0x4489u || chip_word(at + 2u) == 0x4489u) {
                continue;
            }
            info = joined(at + 2u, 4u);
            s = info >> 8 & 0xFFu;
            CHECK_EQ(info >> 16, 0xFF00u | t);
            CHECK(s < 11u);
            CHECK_EQ(info & 0xFFu, 11u - s); /* so many to the gap */
            CHECK(left == 11u || s == (left + 1u) % 11u);
            left = s;
            /* the label, and the two sums */
            for (uint32_t i = 0u; i < 10u; i++) {
                sum ^= half(at + 2u + 4u * i);
            }
            CHECK_EQ(joined(at + 42u, 4u), sum & 0x55555555u);
            CHECK_EQ(joined(at + 10u, 16u), 0u);
            sum = 0u;
            for (uint32_t i = 0u; i < 256u; i++) {
                sum ^= half(at + 58u + 4u * i);
            }
            CHECK_EQ(joined(at + 50u, 4u), sum & 0x55555555u);
            for (uint32_t i = 0u; i < 128u; i++) {
                const uint8_t *const p = &g_adf[0][(11u * t + s) * 512u + 4u * i];

                CHECK_EQ(joined(at + 58u + 4u * i, 512u),
                         (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]);
            }
            seen |= 1u << s;
            sectors++;
        }
        CHECK_EQ(seen, 0x7FFu);
        CHECK(good_cells(BUFFER, 6800u)); /* the gap too, and from it on */
    }
    CHECK(sectors >= 16u * 11u);
    CHECK_EQ(g_told, 0u);

    /* past the last track there is nothing that was ever written */
    while (a->disk.drive[0].cylinder < 80u) {
        step(false);
    }
    CHECK(read_track(6400u, 0u));
    for (uint32_t i = 1u; i < 6400u; i++) { /* the first may have begun before */
        CHECK(chip_word(BUFFER + 2u * i) == 0xAAAAu || chip_word(BUFFER + 2u * i) == 0x5555u);
    }
    CHECK(!read_track(100u, 0x4489u)); /* and no sync word comes */

    /* without the wait for one, it is what comes by */
    while (a->disk.drive[0].cylinder != 0u) {
        step(true);
    }
    CHECK(read_track(6400u, 0u));
    CHECK_EQ(rw(CHIPS + 0x01Eu) & 0x1000u, 0u); /* 0 is no word that comes */
    /* one long word of a length is nothing: it is done at once */
    reg(0x09Cu, 2u);
    reg(0x024u, 0x8000u);
    reg(0x024u, 0x8000u);
    CHECK_EQ(rw(CHIPS + 0x01Eu) & 2u, 2u);
    reg(0x024u, 0x4000u);

    /* byte by byte, without DMA */
    {
        uint32_t bytes = 0u, syncs = 0u, equal = 0u, is = 0u, was = 0u;
        uint32_t last = 0u;
        const uint64_t from = a->agnus.at;

        reg(0x07Eu, 0x4489u);
        reg(0x09Eu, 0x8500u);
        while (a->agnus.at < from + 101344u * CELL) {
            const uint32_t v = rw(CHIPS + 0x01Au);

            CHECK_EQ(v & 0x6F00u, 0x2000u); /* DSKLEN's, which says write */
            equal += ((v & ~was & 0x1000u) != 0u) ? 1u : 0u;
            is += v >> 12 & 1u;
            was = v;
            pass(5u);
            if ((v & 0x8000u) != 0u) {
                bytes++;
                last = last << 8 | (v & 0xFFu);
                syncs += ((last & 0xFFFFu) == 0x4489u) ? 1u : 0u;
                CHECK_EQ(rw(CHIPS + 0x01Au) & 0x8000u, 0u); /* once */
            }
        }
        CHECK(bytes > 12600u && bytes < 12700u);
        CHECK(syncs >= 21u && syncs <= 23u);
        CHECK(equal >= 21u && equal <= 23u); /* the word is there for a cell */
        CHECK(is <= 2u * equal);
    }
}

/* ---- and written, by a writer of its own ---- */

static uint32_t g_cells; /* the bit that is next, in the buffer */
static uint32_t g_prev;

static void cell(uint32_t one)
{
    const uint32_t at = BUFFER + g_cells / 8u;

    a->chip[at] = (uint8_t)((a->chip[at] & ~(0x80u >> g_cells % 8u)) |
                            ((one != 0u) ? 0x80u >> g_cells % 8u : 0u));
    g_cells++;
}

static void bit(uint32_t one) /* a clock before it if both beside are 0 */
{
    cell((one | g_prev) == 0u);
    cell(one);
    g_prev = one;
}

static void word_as_is(uint32_t w)
{
    for (uint32_t i = 16u; i-- != 0u;) {
        cell(w >> i & 1u);
    }
    g_prev = w & 1u;
}

static void halves(const uint32_t *v, uint32_t n, uint32_t *sum)
{
    for (uint32_t odd = 2u; odd-- != 0u;) {
        for (uint32_t i = 0u; i < n; i++) {
            for (uint32_t b = 16u; b-- != 0u;) {
                bit(v[i] >> (2u * b + odd) & 1u);
            }
            *sum ^= v[i] >> odd & 0x55555555u;
        }
    }
}

/* A sector, after `gap` cells of nothing. `wrong`: which part of it is. */
static void put_sector(uint32_t track, uint32_t s, const uint8_t *data, uint32_t gap,
                       uint32_t wrong)
{
    uint32_t info = 0xFF000000u | track << 16 | s << 8 | (11u - s);
    const uint32_t label[4] = {rnd(), 0u, rnd(), 0u}; /* somebody's own */
    uint32_t v[128];
    uint32_t sum = 0u, unused = 0u;

    for (uint32_t i = 0u; i < gap; i++) {
        bit(0u);
    }
    word_as_is(0x4489u);
    word_as_is(0x4489u);
    info ^= (wrong == 1u) ? 0x01000000u : (wrong == 2u) ? 0x00010000u : 0u;
    if (wrong == 3u) {
        info |= 0x0F00u;
    } else if (wrong == 6u) { /* one more than there are */
        info = (info & 0xFFFF0000u) | 0x0B01u;
    }
    halves(&info, 1u, &sum);
    halves(label, 4u, &sum);
    sum ^= (wrong == 4u) ? 0x40u : 0u;
    halves(&sum, 1u, &unused);
    sum = 0u;
    for (uint32_t i = 0u; i < 128u; i++) {
        v[i] = (uint32_t)data[4u * i] << 24 | (uint32_t)data[4u * i + 1u] << 16 |
               (uint32_t)data[4u * i + 2u] << 8 | data[4u * i + 3u];
        sum ^= (v[i] >> 1 ^ v[i]) & 0x55555555u;
    }
    sum ^= (wrong == 5u) ? 0x10000000u : 0u;
    halves(&sum, 1u, &unused);
    halves(v, 128u, &unused);
}

static void write_track(void)
{
    const uint32_t words = (g_cells + 15u) / 16u;

    reg(0x09Eu, 0x0400u);
    reg(0x096u, 0x8210u);
    regl(0x020u, BUFFER);
    reg(0x09Cu, 2u);
    reg(0x024u, 0x4000u);
    reg(0x024u, 0xC000u | words);
    reg(0x024u, 0xC000u | words);
    CHECK_EQ(rw(CHIPS + 0x01Au) & 0x6000u, 0x6000u);
    for (uint32_t i = 0u; i < 3000u && (rw(CHIPS + 0x01Eu) & 2u) == 0u; i++) {
        pass(500u);
    }
    CHECK_EQ(rw(CHIPS + 0x01Eu) & 2u, 2u);
    CHECK_EQ(a->disk.pt, BUFFER + 2u * words);
    reg(0x024u, 0x4000u);
}

static uint8_t g_want[ADF + GUARD];

static void test_writing(void)
{
    uint8_t data[512];

    with_disks("", 1u);
    memcpy(g_want, g_adf[0], sizeof(g_want));
    choose(0u, true);
    pass(1500000u);
    for (uint32_t round = 0u; round < 48u; round++) {
        const uint32_t to = (round == 23u) ? 79u : below(80u);
        const uint32_t side = (round == 23u) ? 1u : below(2u);
        const uint32_t track = 2u * to + side;
        const uint32_t wrong = (round % 4u == 3u) ? 1u + round / 4u % 6u : 0u;
        const uint32_t bad = below(11u);
        const uint64_t lost = a->disk.lost;
        const uint32_t first = below(11u);

        while (a->disk.drive[0].cylinder != to) {
            step(a->disk.drive[0].cylinder > to);
        }
        lines((side != 0u) ? g_lines & ~UP_SIDE : g_lines | UP_SIDE);
        pass(below(700000u)); /* anywhere of the turn */
        g_cells = 0u;
        g_prev = 0u;
        for (uint32_t i = 0u; i < 11u; i++) {
            const uint32_t s = (first + i) % 11u; /* in any order */

            for (uint32_t n = 0u; n < 512u; n++) {
                data[n] = (uint8_t)rnd();
            }
            put_sector(track, s, data, 5u + below(60u), (s == bad) ? wrong : 0u);
            if (s != bad || wrong == 0u) {
                memcpy(&g_want[(11u * track + s) * 512u], data, 512u);
            }
        }
        for (uint32_t i = 0u; i < 100u; i++) {
            bit(0u);
        }
        write_track();
        if (round % 2u == 0u) { /* it is kept as the head leaves */
            step(to != 0u);
        } /* or as the frame ends */
        pass(313u * 227u + 10000u);
        CHECK(memcmp(g_want, g_adf[0], sizeof(g_want)) == 0);
        CHECK_EQ64(a->disk.lost - lost, (wrong != 0u) ? 1u : 0u);
        CHECK_EQ(g_told, 1u);
        if (memcmp(g_want, g_adf[0], sizeof(g_want)) != 0) {
            printf("round %u, track %u, wrong %u\n", round, track, wrong);
            return;
        }
    }
    /* and what is written past the last track is nowhere in the image */
    {
        const uint64_t lost = a->disk.lost;

        while (a->disk.drive[0].cylinder != 80u) {
            step(false);
        }
        lines(g_lines | UP_SIDE);
        g_cells = 0u;
        for (uint32_t s = 0u; s < 11u; s++) {
            put_sector(160u, s, data, 40u, 0u);
        }
        write_track();
        step(true);
        pass(313u * 227u);
        CHECK(memcmp(g_want, g_adf[0], sizeof(g_want)) == 0);
        CHECK_EQ64(a->disk.lost - lost, 11u);
    }

    /* one that is not to be written is not */
    with_disks("", 0u);
    memcpy(g_want, g_adf[0], sizeof(g_want));
    g_io.floppy[0].data = g_adf[0];
    g_io.floppy[0].size = ADF;
    g_io.floppy[0].read_only = true;
    CHECK(switch_on(MB, "") == NULL);
    low_memory();
    wb(CIA_B + 0x300u, 0xFFu);
    choose(0u, true);
    CHECK_EQ(says() & SAYS_PROTECT, SAYS_PROTECT);
    pass(1500000u);
    g_cells = 0u;
    for (uint32_t s = 0u; s < 11u; s++) {
        put_sector(0u, s, data, 40u, 0u);
    }
    write_track(); /* it takes its time all the same */
    step(false);
    pass(313u * 227u);
    CHECK(memcmp(g_want, g_adf[0], sizeof(g_want)) == 0);
    CHECK_EQ(g_told, 0u);
    CHECK_EQ64(a->disk.lost, 0u);
}

/* ---- and cell by cell, against what is on the drive's track ---- */

static uint32_t on_track(uint32_t at) /* 16 cells from there */
{
    uint32_t v = 0u;

    for (uint32_t i = 0u; i < 16u; i++) {
        const uint32_t n = (at + i) % (16u * TURN_WORDS);

        v = v << 1 | (a->disk.drive[0].track[n / 8u] >> (7u - n % 8u) & 1u);
    }
    return v;
}

/* Two writes to DSKLEN, one of which may lack its bit. */
static void ask(uint32_t adk, uint32_t first, uint32_t second)
{
    memset(&a->chip[BUFFER], 0xEE, 0x3000u);
    reg(0x09Eu, 0x7F00u);
    reg(0x09Eu, 0x8000u | adk);
    regl(0x020u, BUFFER);
    reg(0x09Cu, 0x1002u);
    reg(0x024u, 0x4000u);
    reg(0x024u, first);
    reg(0x024u, second);
}

static bool over(uint32_t colour_clocks)
{
    for (uint32_t i = 0u; i < colour_clocks / 100u; i++) {
        pass(100u);
        if ((rw(CHIPS + 0x01Eu) & 2u) != 0u) {
            return true;
        }
    }
    return false;
}

static void test_cells(void)
{
    static uint16_t words[70];
    uint32_t from;
    uint64_t then;

    with_disks("", 1u);
    reg(0x096u, 0x8210u);
    choose(0u, true);
    pass(1500000u);

    /* the motor goes on as it was where the drive is chosen again */
    lines(0xFFu);
    CHECK_EQ(says(), 0u);
    choose(0u, true);
    CHECK_EQ(says() & SAYS_READY, SAYS_READY);
    /* a step is the end of its pulse, not what is written during it */
    step(false);
    lines(g_lines & ~STEP);
    lines(g_lines & ~UP_SIDE);
    lines(g_lines | UP_SIDE);
    CHECK_EQ(a->disk.drive[0].cylinder, 1u);
    lines(g_lines | STEP);
    CHECK_EQ(a->disk.drive[0].cylinder, 2u);

    /* a sync word that is not waited for changes nothing: cell after cell */
    pass(30000u); /* into what is written */
    reg(0x07Eu, 0x4489u);
    ask(0x0100u, 0x8000u | 3000u, 0x8000u | 3000u);
    from = a->disk.cell + 16u * TURN_WORDS - 16u; /* part of a word was there */
    CHECK(over(3000u * 112u + 1000u));
    {
        uint32_t at = 0u;

        /* the last word tells where the first was: it is of no gap */
        while (at < 40u && !(on_track(from + at) == chip_word(BUFFER) &&
                             on_track(from + at + 16u * 2998u) == chip_word(BUFFER + 5996u) &&
                             on_track(from + at + 16u * 2999u) == chip_word(BUFFER + 5998u))) {
            at++;
        }
        CHECK(at < 40u);
        for (uint32_t i = 0u; i < 3000u; i++) {
            CHECK_EQ(chip_word(BUFFER + 2u * i), on_track(from + at + 16u * i));
        }
        CHECK_EQ(chip_word(BUFFER + 6000u), 0xEEEEu);
    }

    /* what is in the register of bytes, while words are read too */
    ask(0x0100u, 0x8000u | 200u, 0x8000u | 200u);
    {
        uint32_t n = 0u, last = 0u, at = 0u;
        static uint8_t got[500];

        while ((rw(CHIPS + 0x01Eu) & 2u) == 0u && n < sizeof(got)) {
            const uint32_t v = rw(CHIPS + 0x01Au);

            CHECK_EQ(v & 0x6F00u, 0x4000u);
            if ((v & 0x8000u) != 0u) {
                last = v & 0xFFu;
                got[n++] = (uint8_t)last;
            } else {
                CHECK_EQ(v & 0xFFu, last | (n == 0u ? v & 0xFFu : 0u));
            }
            pass(4u);
        }
        CHECK(n > 398u && n < 408u);
        while (at < 8u && !(got[at] == a->chip[BUFFER] && got[at + 1u] == a->chip[BUFFER + 1u] &&
                            got[at + 2u] == a->chip[BUFFER + 2u])) {
            at++;
        }
        for (uint32_t i = 0u; i + at < n && i < 390u; i++) {
            CHECK_EQ(got[at + i], a->chip[BUFFER + i]);
        }
    }

    /* it goes when both writes ask for it, and stops for one that does not */
    ask(0x0100u, 0x8000u | 50u, 50u);
    CHECK_EQ(rw(CHIPS + 0x01Au) & 0x4000u, 0u);
    CHECK(!over(8000u));
    ask(0x0100u, 50u, 0x8000u | 50u);
    CHECK_EQ(rw(CHIPS + 0x01Au) & 0x4000u, 0u);
    CHECK(!over(8000u));
    CHECK_EQ(chip_word(BUFFER), 0xEEEEu);
    ask(0x0100u, 0x8000u | 50u, 0x8000u | 50u);
    CHECK_EQ(rw(CHIPS + 0x01Au) & 0x4000u, 0x4000u);
    pass(2000u);
    reg(0x024u, 50u);
    CHECK_EQ(rw(CHIPS + 0x01Au) & 0x4000u, 0u);
    CHECK(!over(8000u));
    CHECK(a->disk.pt > BUFFER + 24u && a->disk.pt < BUFFER + 40u);
    /* and for as long as DMACON lets it, by both of its bits */
    for (uint32_t i = 0u; i < 2u; i++) {
        ask(0x0100u, 0x8000u | 50u, 0x8000u | 50u);
        reg(0x096u, (i == 0u) ? 0x0010u : 0x0200u);
        CHECK_EQ(rw(CHIPS + 0x01Au) & 0x4000u, 0u);
        CHECK(!over(8000u));
        reg(0x096u, 0x8100u); /* some other's */
        CHECK_EQ(rw(CHIPS + 0x01Au) & 0x4000u, 0u);
        reg(0x096u, 0x8310u);
        CHECK_EQ(rw(CHIPS + 0x01Au) & 0x4000u, 0x4000u);
        CHECK(over(8000u));
        reg(0x096u, 0x0100u);
    }

    /* written where nothing was: all of it, and nothing beside it */
    while (a->disk.drive[0].cylinder < 81u) {
        step(false);
    }
    for (uint32_t round = 0u; round < 8u; round++) {
        const uint32_t n = 1u + round * 9u;
        uint32_t at = 0u;

        memset(a->disk.drive[0].track, 0xAA, AMIGA_TRACK_BYTES);
        for (uint32_t i = 0u; i < n; i++) {
            words[i] = (uint16_t)rnd();
        }
        words[0] |= 0x4000u; /* which no 0xAA has */
        words[n - 1u] = (uint16_t)((words[n - 1u] & ~3u) | (round & 1u));
        ask(0u, 0xC000u | n, 0xC000u | n);
        for (uint32_t i = 0u; i < n; i++) {
            ww(BUFFER + 2u * i, words[i]);
        }
        then = a->agnus.at;
        CHECK(over(n * 112u + 1000u));
        CHECK(a->agnus.at - then >= n * 112u);
        CHECK(a->agnus.at - then <= n * 112u + 700u);
        pass(500u);
        while (at < 16u * TURN_WORDS && on_track(at) == 0xAAAAu) {
            at += 2u;
        }
        /* where it begins */
        {
            uint32_t where = 16u * TURN_WORDS;
            uint32_t other = 0u;

            for (uint32_t t = (at > 32u) ? at - 32u : 0u; t < at + 32u; t++) {
                bool all = true;

                for (uint32_t i = 0u; i < n && all; i++) {
                    all = on_track(t + 16u * i) == words[i];
                }
                where = all ? t : where;
            }
            CHECK(where != 16u * TURN_WORDS);
            for (uint32_t t = 0u; t < 16u * TURN_WORDS; t++) {
                const uint32_t one = on_track(t) >> 15;

                other += (t < where || t >= where + 16u * n) && one != (~t & 1u) ? 1u : 0u;
            }
            CHECK_EQ(other, 0u);
        }
    }

    /* two sync words that are not a whole number of words apart */
    {
        uint8_t *const p = a->disk.drive[0].track;
        static const uint16_t k_after[] = {0x5144u, 0x2A91u, 0x4A45u};

        memset(p, 0xAA, AMIGA_TRACK_BYTES);
        for (uint32_t i = 0u; i < 16u; i++) {
            const uint32_t at = 16000u + i; /* 0x4489, a word, and five cells */
            const uint32_t again = 16000u + 37u + i;

            for (uint32_t w = 0u; w < 5u; w++) {
                const uint32_t n = (w == 0u) ? at : (w == 1u) ? at + 16u : again + 16u * (w - 2u);
                const uint32_t v = (w == 0u || w == 2u) ? 0x4489u : k_after[(w == 1u) ? 0u : w - 2u];
                const uint32_t one = v >> (15u - i) & 1u;

                p[n / 8u] = (uint8_t)((p[n / 8u] & ~(0x80u >> n % 8u)) |
                                      ((one != 0u) ? 0x80u >> n % 8u : 0u));
            }
        }
        ask(0x0500u, 0x8000u | 6u, 0x8000u | 6u);
        CHECK(over(16u * TURN_WORDS * CELL + 1000u));
        CHECK_EQ(chip_word(BUFFER), 0x5144u);
        CHECK_EQ(chip_word(BUFFER + 2u), 0xAA24u); /* the five, and eleven of its */
        CHECK_EQ(chip_word(BUFFER + 4u), 0x2A91u);
        CHECK_EQ(chip_word(BUFFER + 6u), 0x4A45u);
    }

    /* with no drive that turns there are noughts, and the turn goes on */
    for (uint32_t i = 0u; i < 3u; i++) {
        uint32_t cell_was;

        if (i == 0u) {
            lines(0xFFu); /* none is chosen */
        } else if (i == 1u) {
            choose(0u, false);
        } else {
            choose(1u, true);
        }
        cell_was = a->disk.cell;
        then = a->disk.at;
        reg(0x07Eu, 0u);
        reg(0x09Cu, 0x1000u);
        ask(0x0100u, 0x8000u | 40u, 0x8000u | 40u);
        pass(2000u);
        CHECK_EQ(rw(CHIPS + 0x01Eu) & 0x1000u, (i == 0u) ? 0x1000u : 0u);
        reg(0x09Cu, 0x1000u);
        pass(1000u);
        CHECK_EQ(rw(CHIPS + 0x01Eu) & 0x1002u, 0u); /* it is still there */
        CHECK(over(40u * 112u + 1000u));
        for (uint32_t w = 1u; w < 40u; w++) {
            CHECK_EQ(chip_word(BUFFER + 2u * w), 0u);
        }
        CHECK_EQ(a->disk.cell, (cell_was + (a->disk.at - then) / CELL) % (16u * TURN_WORDS));
        /* and that is the sync word, once */
        reg(0x09Cu, 0x1000u);
        pass(1000u);
        CHECK_EQ(rw(CHIPS + 0x01Eu) & 0x1000u, 0u);
        ask(0x0100u, 0xC000u | 40u, 0xC000u | 40u);
        then = a->agnus.at;
        CHECK(over(40u * 112u + 1000u));
        CHECK(a->agnus.at - then >= 40u * 112u);
    }

    /* whose slots of the line are taken: when there is a word for one */
    ask(0x0100u, 0x8000u | 40u, 0x8000u | 40u);
    a->disk.held = 1u;
    a->disk.bits = 0u;
    CHECK(amiga_disk_slot(a));
    CHECK(!amiga_disk_slot(a));
    ask(0x0100u, 0xC000u | 40u, 0xC000u | 40u);
    a->disk.held = AMIGA_DISK_FIFO - 1u;
    CHECK(amiga_disk_slot(a));
    CHECK(!amiga_disk_slot(a));
    a->disk.held = 0u;
    a->disk.left = 0u;
    CHECK(!amiga_disk_slot(a));

    /* what goes by is of the side that was, until the other is asked for */
    choose(0u, true);
    while (a->disk.drive[0].cylinder != 80u) {
        step(true);
    }
    reg(0x024u, 0x4000u);
    pass(500u);
    (void)rw(CHIPS + 0x01Au);
    memset(a->disk.drive[0].track, 0xFF, AMIGA_TRACK_BYTES);
    (void)rw(CHIPS + 0x01Au);
    a->disk.shift = 0u;
    pass(8u * CELL);
    lines(g_lines & ~UP_SIDE);
    CHECK_EQ(a->disk.shift & 0x7Fu, 0x7Fu);

    /* RESET: the drives are let go, and what was asked for is not */
    choose(0u, true);
    ask(0x0100u, 0x8000u | 400u, 0x8000u | 400u);
    CHECK_EQ(says() & SAYS_READY, 0u);
    c->reset_out(c->reset_ctx);
    CHECK(!a->disk.on && !a->disk.byte_ready);
    CHECK_EQ(a->disk.len, 0u);
    CHECK_EQ(a->disk.sync, 0u);
    CHECK_EQ(a->disk.pins, 0xFFu);
    CHECK_EQ(a->disk.side, 0u);
    CHECK_EQ(a->disk.held, 0u);
    CHECK_EQ(a->disk.left, 0u);
    for (uint32_t i = 0u; i < 2u; i++) {
        CHECK(!a->disk.drive[i].motor && !a->disk.drive[i].selected);
    }

    /* a file has one track at the least, or it is no disk */
    for (uint32_t i = 0u; i < 2u; i++) {
        g_io.floppy[0].size = 11u * 512u - i;
        CHECK(switch_on(MB, "") == NULL);
        low_memory();
        wb(CIA_B + 0x300u, 0xFFu);
        choose(0u, false);
        CHECK_EQ(says() & SAYS_PROTECT, (i == 0u) ? 0u : SAYS_PROTECT);
    }
    memset(&g_io, 0, sizeof(g_io));
}

/* Another disk is put in: it is out for a second. */
static void test_swapping(void)
{
    with_disks("", 2u);
    CHECK_EQ(a->disk.drive[1].here, true);
    choose(0u, true);
    pass(1500000u);
    step(false);
    CHECK_EQ(says(), SAYS_READY);
    CHECK(read_track(6400u, 0x4489u));
    CHECK_EQ(joined(BUFFER + 2u, 4u) >> 16, 0xFF02u);
    g_new.data = g_adf[1];
    g_new.size = ADF;
    g_new_in = 0u;
    pass(313u * 227u);
    CHECK_EQ(says(), SAYS_CHANGE | SAYS_PROTECT);
    step(false);
    CHECK_EQ(says(), SAYS_CHANGE | SAYS_PROTECT);
    pass(3400000u);
    CHECK_EQ(says(), SAYS_CHANGE | SAYS_PROTECT);
    pass(200000u);
    CHECK_EQ(says(), SAYS_CHANGE | SAYS_READY);
    step(true);
    CHECK_EQ(says(), SAYS_READY);
    CHECK(read_track(6400u, 0x4489u));
    for (uint32_t at = BUFFER;; at += 2u) {
        if (chip_word(at) == 0x4489u && chip_word(at + 2u) != 0x4489u) {
            const uint32_t s = joined(at + 2u, 4u) >> 8 & 0xFFu;
            const uint8_t *const p = &g_adf[1][(22u + s) * 512u];

            CHECK_EQ(joined(at + 58u, 512u), (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
                                                 (uint32_t)p[2] << 8 | p[3]);
            break;
        }
    }

    /* what was written is on the disk it was written to, though it is taken
     * out while the next track is read */
    {
        uint8_t data[512];

        for (uint32_t n = 0u; n < sizeof(data); n++) {
            data[n] = (uint8_t)rnd();
        }
        g_told_of = g_adf[1];
        g_cells = 0u;
        g_prev = 0u;
        for (uint32_t s = 0u; s < 11u; s++) {
            put_sector(2u, s, data, 40u, 0u);
        }
        a->agnus.v = 2u; /* the frame does not end meanwhile */
        while (a->disk.cell > 1000u || a->agnus.v > 20u) {
            pass(100u);
        }
        write_track();
        a->agnus.v = 100u;
        CHECK(a->disk.drive[0].dirty || memcmp(&g_adf[1][22u * 512u], data, 512u) == 0);
        a->disk.drive[0].dirty = true;
        memset(&g_adf[1][22u * 512u], 0, 11u * 512u);
        ask(0x0100u, 0x8000u | 0x3FFFu, 0x8000u | 0x3FFFu);
        g_new.data = g_adf[0];
        g_new_in = 0u;
        pass(313u * 227u);
        CHECK_EQ(says(), SAYS_CHANGE | SAYS_PROTECT);
        for (uint32_t s = 0u; s < 11u; s++) {
            CHECK(memcmp(&g_adf[1][(22u + s) * 512u], data, 512u) == 0);
        }
        CHECK(!a->disk.drive[0].dirty);
    }
    memset(&g_io, 0, sizeof(g_io));
}

/* ------------------------------------------------------------------ */
/* The picture                                                         */
/* ------------------------------------------------------------------ */

static uint32_t rgb(uint32_t c12)
{
    return (c12 >> 8 & 15u) * 0x110000u | (c12 >> 4 & 15u) * 0x1100u | (c12 & 15u) * 0x11u;
}

/* What the platform is told: a processor, and room for no more than it has. */
static void test_told(void)
{
    CHECK_EQ(amiga_frontend.ncores, 1u);
    CHECK_EQ(amiga_frontend.guest_map->ram_max, 32u * MB);
}

static void test_picture(void)
{
    static const struct {
        const char *with;
        uint32_t top;   /* the picture's first line */
        uint32_t rows;
        uint32_t every; /* one frame of so many is shown */
        bool lace;
    } k[] = {{"", 28u, 284u, 1u, false},     {"ntsc", 22u, 240u, 1u, false},
             {"", 28u, 284u, 1u, true},      {"ntsc", 22u, 240u, 1u, true},
             {"", 28u, 284u, 8u, true},      {"", 28u, 284u, 8u, false},
             {"", 28u, 284u, 3u, true},      {"ntsc", 22u, 240u, 2u, true},
             {"", 28u, 284u, 0u, false}};    /* nobody said: each */

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const uint32_t lines_ = (k[i].top == 28u) ? 256u : 200u;
        const uint32_t each = k[i].lace ? 2u : 1u;
        const uint32_t every = (k[i].every != 0u) ? k[i].every : 1u;
        uint32_t bad = 0u;
        uint64_t frames;
        uint32_t shows;

        g_io.show_every = k[i].every;
        fresh(k[i].with);
        low_memory();
        for (uint32_t n = 0u; n < 80u * 512u; n += 2u) {
            put16(&a->chip[0x10000u + n], rnd());
        }
        reg(0x180u, 0x0123u);
        reg(0x182u, 0x0FE7u);
        reg(0x08Eu, 0x2C81u);
        reg(0x090u, (((0x2Cu + lines_) & 0xFFu) << 8) | 0xC1u);
        reg(0x092u, 0x3Cu);
        reg(0x094u, 0xD4u);
        reg(0x108u, (each - 1u) * 80u);
        reg(0x100u, 0x9201u | (k[i].lace ? 4u : 0u)); /* ECSENA is no lace */
        /* its Copper puts the plane back, by the kind of the frame */
        reg(0x096u, 0x8300u);
        for (uint32_t f = 0u; f < 2u * every + 3u; f++) {
            while (a->agnus.v == 0u) {
                pass(100u);
            }
            regl(0x0E0u, 0x10000u + ((k[i].lace && rw(CHIPS + 0x004u) >> 15 == 0u) ? 80u : 0u));
            while (a->agnus.v != 0u) {
                pass(200u); /* no more than a line, which would be passed over */
            }
        }
        frames = a->agnus.frames;
        shows = g_shown;
        CHECK(shows >= (uint32_t)frames / every - 1u);
        CHECK(shows <= (uint32_t)frames / every + 1u);
        CHECK_EQ(g_wide, 720u);
        CHECK_EQ(g_high, 2u * k[i].rows);
        for (uint32_t y = 0u; y < 2u * k[i].rows; y++) {
            const uint32_t line = y / 2u + k[i].top;

            for (uint32_t x = 0u; x < 720u; x++) {
                uint32_t want = rgb(0x0123u);

                if (line >= 0x2Cu && line < 0x2Cu + lines_ && x >= 40u && x < 680u) {
                    const uint32_t row = (line - 0x2Cu) * each + (k[i].lace ? y % 2u : 0u);
                    const uint32_t bits = chip_word(0x10000u + 80u * row + (x - 40u) / 16u * 2u);

                    if ((bits >> (15u - (x - 40u) % 16u) & 1u) != 0u) {
                        want = rgb(0x0FE7u);
                    }
                }
                bad += (g_seen[720u * y + x] & 0xFFFFFFu) != want ? 1u : 0u;
            }
        }
        CHECK_EQ(bad, 0u);
        if (bad != 0u) {
            printf("picture %u: %u wrong\n", i, bad);
        }
    }
    g_io.show_every = 0u;
    /* a picture that is too small to draw in is not drawn in */
    fresh("");
    g_fb.bytes = 4u * WIDE * MOST_HIGH - 1u;
    pass(5u * 313u * 227u);
    CHECK_EQ(g_shown, 0u);
}

void test_amiga(void)
{
    test_options();
    test_map();
    test_board();
    test_registers();
    test_interrupts();
    test_cias();
    test_serial();
    test_keyboard();
    test_three_keys();
    test_ports();
    test_drive_lines();
    test_drive_lights();
    test_reading();
    test_writing();
    test_cells();
    test_swapping();
    test_picture();
    test_told();
    memset(&g_io, 0, sizeof(g_io));
}
