/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_amigaboard.c - what an Amiga's board has beside the chips, by what a
 * program sees: a 600's and a 1200's Gayle and its IDE port, a 3000's and a
 * 4000's Gary and Ramsey, the 4000's IDE port and the 3000's SCSI, and the
 * clocks. Gary, Ramsey and the DMA controller are from Commodore's A3000+
 * System Specification, chapter 2; of Gayle and of the IDE ports, where they
 * are is from NetBSD's drivers, and how they answer is what the Kickstarts
 * make of them (tests/guest/amiga/boot-kickstart.py runs those).
 *
 * The parts behind them have tests of their own: test_ata.c, test_wd33c93.c,
 * test_scsi.c, test_nibblertc.c.
 */

#include "amiga_fixture.h"

#define PORTS 0x0008u

#define BLOCKS 4096u /* 2 MB: 64 cylinders of 4 heads and 16 sectors */
static uint8_t g_disk[BLOCKS * 512u];

static void with_disk(const char *options, uint32_t ram)
{
    for (uint32_t i = 0u; i < sizeof(g_disk); i++) {
        g_disk[i] = (uint8_t)(i * 5u + (i >> 9) * 13u + (i >> 8 & 1u));
    }
    g_io.disk = (emu_media_t){g_disk, sizeof(g_disk), false};
    {
        const char *const wrong = switch_on(ram, options);

        CHECK(wrong == NULL);
        if (wrong != NULL) {
            printf("%s: %s\n", options, wrong);
        }
    }
    g_told_of = g_disk;
    g_io.disk = (emu_media_t){NULL, 0u, false};
    wb(CIA_A + 0x200u, 3u); /* the ROM away from 0 */
    wb(CIA_A, 2u);
}

/* Is Paula asked, once what was asked before is taken back? */
static bool asked(void)
{
    reg(0x09Cu, PORTS);
    return (rw(CHIPS + 0x01Eu) & PORTS) != 0u;
}

static uint32_t image16(uint32_t at)
{
    return (uint32_t)g_disk[at] << 8 | g_disk[at + 1u];
}

/* Does anything answer, a byte and a word, read and written? */
static bool answers(uint32_t addr)
{
    const uint64_t was = a->strange;
    uint64_t there;

    (void)rw(addr);
    (void)rb(addr + 1u);
    there = a->strange - was;
    CHECK(there == 0u || there == 2u);
    if (there != 0u) {
        CHECK_EQ(rw(addr), 0xFFFFu);
        CHECK_EQ(rb(addr), 0xFFu);
        ww(addr, 0u);
        CHECK_EQ64(a->strange, was + 5u);
    }
    return there == 0u;
}

/* ------------------------------------------------------------------ */
/* Who is where                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t from, to;
} range_t;

static void ranges(const char *options, const range_t *r)
{
    CHECK(switch_on(4u * MB, options) == NULL);
    for (uint32_t at = 0xD80000u; at < 0xDFF000u; at += 0x800u) {
        bool want = false;

        for (uint32_t i = 0u; r[i].to != 0u; i++) {
            want = want || (at >= r[i].from && at < r[i].to);
        }
        CHECK_EQ(answers(at), want);
        CHECK_EQ(answers(at + 0x7FCu), want);
    }
}

static void test_ranges(void)
{
    static const range_t k_600[] = {
        {0xDA0000u, 0xDA4000u}, {0xDA8000u, 0xDAC000u}, {0xDE1000u, 0xDE2000u}, {0xDF0000u, 0xDFF000u}, {0u, 0u}};
    static const range_t k_clock[] = {
        {0xDA0000u, 0xDA4000u}, {0xDA8000u, 0xDAC000u}, {0xDC0000u, 0xDD0000u},
        {0xDE1000u, 0xDE2000u}, {0xDF0000u, 0xDFF000u}, {0u, 0u}};

    ranges("model=600", k_600);
    ranges("model=600,clock=on", k_clock);
#if defined(M68K_020) && M68K_020
    {
        static const range_t k_3000[] = {
            {0xDC0000u, 0xDE8000u}, {0xDF8000u, 0xDFF000u}, {0u, 0u}};
        static const range_t k_4000[] = {
            {0xDC0000u, 0xDD0000u}, {0xDD2000u, 0xDD4000u}, {0xDE0000u, 0xDE8000u},
            {0xDF8000u, 0xDFF000u}, {0u, 0u}};

        ranges("model=1200", k_600);
        ranges("model=1200,clock=on", k_clock);
        ranges("model=3000", k_3000);
        ranges("model=4000", k_4000);
        ranges("model=4000/040", k_4000);
        CHECK(answers(0xF00000u));
        CHECK(answers(0xF7FFFCu));
        CHECK(!answers(0xEFFFF0u));
        CHECK_EQ(rw(0xF00000u), 0xFFFFu);
        ww(0xF00000u, 0u);
    }
#endif
}

/* ------------------------------------------------------------------ */
/* Gayle                                                               */
/* ------------------------------------------------------------------ */

static void test_gayle(const char *model, uint32_t id)
{
    CHECK(switch_on(2u * MB, model) == NULL);
    /* its number, a bit a read from the top, from a write on */
    for (uint32_t n = 0u; n < 3u; n++) {
        uint32_t v = 0u;

        wb(0xDE1000u, 0u);
        for (uint32_t i = 0u; i < 8u; i++) {
            const uint32_t one = rb(0xDE1000u);

            CHECK_EQ(one & 0x7Fu, 0x7Fu);
            v = v << 1 | one >> 7;
        }
        CHECK_EQ(v, id);
        (void)rb(0xDE1000u);
        (void)rb(0xDE1000u);
    }
    /* four registers, of which the first is what the pins say */
    CHECK_EQ(rb(0xDA8000u), 0u);
    wb(0xDA8000u, 0xFFu);
    CHECK_EQ(rb(0xDA8000u), 0u);
    wb(0xDA9000u, 0xFFu); /* and noughts are what counts here */
    CHECK_EQ(rb(0xDA9000u), 0u);
    wb(0xDAA000u, 0x6Cu);
    CHECK_EQ(rb(0xDAA000u), 0x6Cu);
    CHECK_EQ(rw(0xDAA000u), 0x6C6Cu);
    wb(0xDAB000u, 0x03u);
    CHECK_EQ(rb(0xDAB000u), 0x03u);
    CHECK_EQ(rb(0xDAA000u), 0x6Cu);
    (void)rb(0xDE1000u);
    amiga_board_reset(a);
    CHECK_EQ(rb(0xDAA000u), 0u);
    CHECK_EQ(rb(0xDAB000u), 0u);
    CHECK_EQ((rb(0xDE1000u) & 0x80u) >> 2 | (rb(0xDE1000u) & 0x80u) >> 3 |
                 (rb(0xDE1000u) & 0x80u) >> 4,
             id >> 2 & 0x38u); /* from the top again */
}

/* ------------------------------------------------------------------ */
/* IDE                                                                 */
/* ------------------------------------------------------------------ */

static uint32_t g_ide; /* where its registers are, one every four bytes */

static uint32_t ide(uint32_t r)
{
    return rb(g_ide + 4u * r);
}

static void ide_set(uint32_t r, uint32_t v)
{
    wb(g_ide + 4u * r, v);
}

/* Until it asks for the data's transfer, or is done. */
static uint32_t ide_wait(void)
{
    uint32_t n = 0u;

    while ((rb(g_ide + 0x1018u) & 0x80u) != 0u && n < 1000u) {
        pass(355u); /* a tenth of a millisecond */
        n++;
    }
    CHECK(n < 1000u);
    return n;
}

static void ide_command(uint32_t block, uint32_t n, uint32_t v)
{
    ide_set(2u, n);
    ide_set(3u, block & 0xFFu); /* by the block's number */
    ide_set(4u, block >> 8 & 0xFFu);
    ide_set(5u, block >> 16 & 0xFFu);
    ide_set(6u, 0xE0u | (block >> 24 & 0xFu));
    ide_set(7u, v);
}

static void test_ide(const char *options, uint32_t at)
{
    const bool gayle = at < 0xDD0000u;
    uint32_t took;

    with_disk(options, 6u * MB);
    g_ide = at;
    reg(0x09Au, 0xC000u | PORTS);
    (void)ide_wait();
    CHECK_EQ(ide(7u) & 0xC9u, 0x40u);
    if (gayle) {
        CHECK(!asked());
        /* what happened while nobody was told is there when somebody is */
        wb(0xDAA000u, 0u);
        wb(0xDA9000u, 0u);
    }
    ide_set(3u, 0x5Au);
    ide_set(4u, 0xA5u);
    CHECK_EQ(ide(3u), 0x5Au);
    CHECK_EQ(ide(4u), 0xA5u);
    /* the other half of the long word: Gayle does not look, Gary does */
    CHECK_EQ(rb((at ^ 2u) + 12u), gayle ? 0x5Au : 0xFFu);
    wb((at ^ 2u) + 12u, 0x33u);
    CHECK_EQ(ide(3u), gayle ? 0x33u : 0x5Au);
    /* a register is in the upper byte of its word */
    CHECK_EQ(rw(at + 16u), 0xA5FFu);
    /* and nothing where the other select has no register, up to its last */
    for (uint32_t r = gayle ? 0u : 1u; r < 8u; r++) {
        if (r != 6u) {
            CHECK_EQ(rb(at + 0x1000u + 4u * r), 0xFFu);
        }
    }
    for (uint32_t r = 0u; r < 8u; r++) {
        if (r != 6u) {
            wb(at + 0x1000u + 4u * r, 0x04u);
        }
    }
    CHECK_EQ(ide(3u), gayle ? 0x33u : 0x5Au);
    CHECK_EQ(ide(4u), 0xA5u);
    CHECK_EQ(ide(7u) & 0xC9u, 0x40u);
    /* that one is the drive's reset, for as long as it is said */
    wb(at + 0x1018u, 0x04u);
    pass(355000u);
    CHECK_EQ(ide(7u) & 0x80u, 0x80u);
    wb(at + 0x1018u, 0x00u);
    {
        const uint32_t took_ = ide_wait(); /* and 4 ms */

        CHECK(took_ == 40u || took_ == 41u);
    }
    CHECK_EQ(ide(3u), 1u);
    CHECK_EQ(ide(4u), 0u);
    /* and may it interrupt */
    wb(at + 0x1018u, 0x02u);
    ide_command(5u, 1u, 0x20u);
    (void)ide_wait();
    CHECK(!asked());
    CHECK_EQ(gayle ? rb(0xDA8000u) : rw(0xDD3020u) >> 15, 0u);
    for (uint32_t i = 0u; i < 512u; i += 2u) {
        CHECK_EQ(rw(at & ~2u), image16(5u * 512u + i));
    }
    wb(at + 0x1018u, 0x00u);
    (void)ide(7u);
    if (gayle) {
        wb(0xDA9000u, 0u);
    }
    /* to the very slot, and Paula hears of it without being asked */
    ide_command(6u, 1u, 0x20u);
    if (gayle) {
        wb(0xDAA000u, 0x80u);
    }
    {
        const uint64_t due = amiga_board_next(a);

        CHECK(due > a->agnus.at + 14100u && due < a->agnus.at + 14200u); /* 4 ms */
        reg(0x09Cu, 0x7FFFu);
        CHECK_EQ(levels(), 0u);
        pass(due - 1u - c->cycles / a->cck);
        CHECK((ide(7u) & 0x80u) != 0u);
        CHECK_EQ(levels(), 0u);
        CHECK_EQ64(amiga_board_next(a), due);
        c->cycles = due * a->cck;
        amiga_catch_up(a, due);
        CHECK_EQ(levels(), 4u);
        CHECK_EQ(ide(7u) & 0x88u, 0x08u);
        CHECK_EQ64(amiga_board_next(a), AMIGA_NEVER);
    }
    if (gayle) { /* and of what is done to its registers */
        wb(0xDAA000u, 0u);
        reg(0x09Cu, 0x7FFFu);
        CHECK_EQ(levels(), 0u);
        wb(0xDAA000u, 0x80u);
        CHECK_EQ(levels(), 4u);
        wb(0xDA9000u, 0x80u); /* a one leaves it, and a request comes back */
        reg(0x09Cu, 0x7FFFu);
        CHECK_EQ(levels(), 4u);
        wb(0xDA9000u, 0u);
        reg(0x09Cu, 0x7FFFu);
        CHECK_EQ(levels(), 0u);
        wb(0xDAA000u, 0u);
    }
    for (uint32_t i = 0u; i < 512u; i += 2u) {
        (void)rw(at & ~2u);
    }

    /* two sectors, each with its interrupt */
    ide_command(77u, 2u, 0x20u);
    CHECK((ide(7u) & 0x80u) != 0u);
    for (uint32_t s = 0u; s < 2u; s++) {
        CHECK(!asked());
        took = ide_wait();
        CHECK(took >= ((s == 0u) ? 35u : 1u) && took <= ((s == 0u) ? 45u : 6u));
        if (gayle) {
            CHECK_EQ(rb(0xDA8000u), 0x80u);
            CHECK_EQ(rb(0xDA9000u), 0x80u);
            CHECK(!asked()); /* it is not enabled */
            wb(0xDAA000u, 0x7Fu);
            CHECK(!asked());
            wb(0xDAA000u, 0x80u);
            CHECK(asked());
            CHECK_EQ(levels(), 4u);
            /* reading the drive's status is no answer to Gayle, */
            CHECK_EQ(ide(7u) & 0x89u, 0x08u);
            CHECK_EQ(rb(0xDA8000u), 0u);
            CHECK(asked());
            wb(0xDA9000u, 0xFFu);
            CHECK(asked());
            wb(0xDA9000u, 0x7Fu); /* and this is */
            CHECK(!asked());
            CHECK_EQ(rb(0xDA9000u), 0u);
            wb(0xDAA000u, 0u);
        } else {
            CHECK_EQ(rw(0xDD3020u) & 0x8000u, 0x8000u);
            CHECK(asked());
            /* the other status leaves it, and that one ends it */
            CHECK_EQ(rb(at + 0x1018u) & 0x89u, 0x08u);
            CHECK(asked());
            CHECK_EQ(ide(7u) & 0x89u, 0x08u);
            CHECK(!asked());
            CHECK_EQ(rw(0xDD3020u) & 0x8000u, 0u);
        }
        for (uint32_t i = 0u; i < 512u; i += 2u) {
            /* the port is a word, in either half */
            CHECK_EQ(rw((at & ~2u) + (i & 2u)), image16((77u + s) * 512u + i));
        }
    }
    CHECK_EQ(ide(7u) & 0x88u, 0u);
    /* and two written, which are on the disk as they were in memory */
    CHECK_EQ(g_told, 0u);
    ide_command(4001u, 2u, 0x30u);
    for (uint32_t s = 0u; s < 2u; s++) {
        (void)ide_wait();
        CHECK_EQ(ide(7u) & 0x89u, 0x08u);
        for (uint32_t i = 0u; i < 512u; i += 2u) {
            ww(at & ~2u, 0x1234u + i * 0x0305u + s);
        }
    }
    (void)ide_wait();
    CHECK_EQ(ide(7u) & 0x89u, 0u);
    CHECK_EQ(g_told, 1u);
    for (uint32_t i = 0u; i < 1024u; i += 2u) {
        CHECK_EQ(image16(4001u * 512u + i),
                 (0x1234u + (i & 511u) * 0x0305u + (i >> 9)) & 0xFFFFu);
    }
    if (gayle) {
        CHECK_EQ(rb(0xDA9000u), 0x80u); /* it was told of all that */
        amiga_board_reset(a);
        CHECK_EQ(rb(0xDA9000u), 0u);
    }

    /* without a disk nobody is there: the cable's resistors are read */
    CHECK(switch_on(6u * MB, options) == NULL);
    for (uint32_t i = 0u; i < 10u; i++) {
        pass(35500u);
        CHECK_EQ(ide(7u), 0xFFu);
        CHECK_EQ(rb(g_ide + 0x1018u), 0xFFu);
        CHECK(!asked());
    }
}

#if defined(M68K_020) && M68K_020

/* ------------------------------------------------------------------ */
/* Gary and Ramsey                                                     */
/* ------------------------------------------------------------------ */

static void test_gary(const char *model)
{
    uint64_t was;
    uint32_t v;

    CHECK(switch_on(3u * MB, model) == NULL);
    /* out of reset a cycle that nobody answers ends by itself, 9 us later */
    CHECK_EQ(rb(0xDE0000u), 0u);
    CHECK_EQ(rb(0xDE0001u), 0u);
    CHECK_EQ(rb(0xDE0002u), 0x80u); /* it was switched on */
    was = c->cycles;
    CHECK_EQ(rw(0xD80000u), 0xFFFFu);
    CHECK((c->cycles - was) * 1000000u / a->cck >= 8u * a->audio.clock_hz &&
          (c->cycles - was) * 1000000u / a->cck <= 11u * a->audio.clock_hz);
    CHECK_EQ(rb(0xDE0000u), 0x80u); /* and that it did is said, once */
    CHECK_EQ(rb(0xDE0000u), 0u);
    /* with the bit set there is a bus error, after a quarter of a second */
    wb(0xDE0000u, 0x80u);
    was = c->cycles;
    CHECK_EQ(emu_bus_read_slow(&g_bus, 0xD80000u, 2u, &v), EMU_FAULT_LOAD);
    CHECK((c->cycles - was) * 100u / a->cck >= 24u * a->audio.clock_hz &&
          (c->cycles - was) * 100u / a->cck <= 26u * a->audio.clock_hz);
    CHECK_EQ(emu_bus_write_slow(&g_bus, 0xD80000u, 2u, 0u), EMU_FAULT_STORE);
    CHECK_EQ(emu_bus_read_slow(&g_bus, 0x20000000u, 4u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(emu_bus_write_slow(&g_bus, 0xFFFFFFFCu, 4u, 0u), EMU_FAULT_STORE);
    CHECK_EQ(rb(0xDE0000u), 0x80u);
    /* where a ROM would be Gary answers for it */
    CHECK_EQ(rw(0xF00000u), 0xFFFFu);
    wb(0xDE0000u, 0x7Fu);
    CHECK_EQ(rw(0xD80000u), 0xFFFFu);
    /* the other two are kept; one of them for longer than a reset */
    wb(0xDE0001u, 0xFFu);
    CHECK_EQ(rb(0xDE0001u), 0x80u);
    wb(0xDE0002u, 0u);
    CHECK_EQ(rb(0xDE0002u), 0u);
    CHECK_EQ(rb(0xDE0001u), 0x80u);
    wb(0xDE0000u, 0x80u);
    amiga_board_reset(a);
    CHECK_EQ(rb(0xDE0001u), 0u);
    CHECK_EQ(rb(0xDE0002u), 0u);
    CHECK_EQ(rb(0xDE0000u), 0u);
    CHECK_EQ(rw(0xD80000u), 0xFFFFu); /* no error any more */
    wb(0xDE0002u, 0x80u);
    CHECK_EQ(rb(0xDE0002u), 0x80u);
    /* two at a time, as a word has them */
    (void)rb(0xDE0000u);
    wb(0xDE0001u, 0x80u);
    CHECK_EQ(rw(0xDE0000u), 0x0080u);
    ww(0xDE0002u, 0x0000u | 0x1Fu);
    CHECK_EQ(rw(0xDE0002u), 0x001Fu);
    wb(0xDE0002u, 0x80u);
    CHECK_EQ(rw(0xDE0002u), 0x801Fu);
    /* a 3000's says nought for its number, by the same way as a Gayle */
    wb(0xDE1002u, 0u);
    for (uint32_t i = 0u; i < 8u; i++) {
        CHECK_EQ(rb(0xDE1002u) & 0x80u, 0u);
    }

    /* Ramsey: RAMWIDTH is one out of reset, RAMSIZE is by the chips */
    for (uint32_t i = 0u; i < 2u; i++) {
        CHECK(switch_on((i == 0u) ? 5u * MB : 6u * MB, model) == NULL);
        CHECK_EQ(a->near_size, (i == 0u) ? 3u * MB : 4u * MB);
        CHECK_EQ(rb(0xDE0003u), (i == 0u) ? 0x10u : 0x18u);
        wb(0xDE0003u, 0x57u);
        CHECK_EQ(rb(0xDE0003u), 0x57u);
        CHECK_EQ(rb(0xDE0043u), 0x0Fu);
        wb(0xDE0043u, 0u); /* which is only read */
        CHECK_EQ(rb(0xDE0043u), 0x0Fu);
        CHECK_EQ(rb(0xDE0003u), 0x57u);
        amiga_board_reset(a);
        CHECK_EQ(rb(0xDE0003u), (i == 0u) ? 0x10u : 0x18u);
        /* and its memory ends at 0800_0000 */
        for (uint32_t n = 0u; n < 2000u; n++) {
            const uint32_t at = below(a->near_size / 4u) * 4u;
            const uint32_t w = rnd();

            CHECK_EQ(emu_bus_write_slow(&g_bus, 0x08000000u - a->near_size + at, 4u, w),
                     EMU_FAULT_NONE);
            CHECK_EQ(a->near[at], w >> 24);
            CHECK_EQ(a->near[at + 3u], w & 0xFFu);
        }
        CHECK_EQ(rw(0x08000000u - a->near_size - 2u), 0xFFFFu);
        CHECK_EQ(rw(0x08000000u), 0xFFFFu);
    }

    /* may anything interrupt: bit 15 of DF_8000 */
    reg(0x09Au, 0xC004u);
    reg(0x09Cu, 0x8004u);
    CHECK_EQ(levels(), 2u);
    CHECK_EQ(rw(0xDF8000u) & 0x8000u, 0x8000u);
    ww(0xDF8000u, 0u);
    CHECK_EQ(levels(), 0u);
    CHECK_EQ(rw(0xDF8000u) & 0x8000u, 0u);
    CHECK_EQ(rw(CHIPS + 0x01Eu) & 4u, 4u); /* the request is there */
    ww(0xDF8000u, 0x8000u);
    CHECK_EQ(levels(), 2u);
    ww(0xDF8000u, 0x7FFFu);
    CHECK_EQ(levels(), 0u);
    amiga_board_reset(a);
    amiga_interrupts(a);
    CHECK_EQ(levels(), 2u);
}

/* ------------------------------------------------------------------ */
/* The 3000's SCSI                                                     */
/* ------------------------------------------------------------------ */

#define DMAC 0xDD0000u

static void sasr(uint32_t r)
{
    wb(DMAC + 0x49u, r);
}

static void sbic(uint32_t r, uint32_t v)
{
    sasr(r);
    wb(DMAC + 0x43u, v);
}

static uint32_t sbic_is(uint32_t r)
{
    sasr(r);
    return rb(DMAC + 0x43u);
}

static void dmac(uint32_t r, uint32_t v)
{
    ww(DMAC + r, v >> 16);
    ww(DMAC + r + 2u, v & 0xFFFFu);
}

static uint32_t dmac_is(uint32_t r)
{
    return rw(DMAC + r) << 16 | rw(DMAC + r + 2u);
}

/* The next interrupt of the WD33C93A, and how many microseconds until it; or
 * none in longer than any of them takes. */
static uint32_t scsi_wait(uint32_t *us)
{
    uint64_t n = 0u;

    while ((rb(DMAC + 0x49u) & 0x80u) == 0u && n < 40000u) {
        pass(36u); /* ten */
        n++;
    }
    if (us != NULL) {
        *us = (uint32_t)n * 10u;
    }
    return ((rb(DMAC + 0x49u) & 0x80u) != 0u) ? sbic_is(0x17u) : 0x100u;
}

static void scsi_begin(const char *options, uint32_t ram)
{
    with_disk(options, ram);
    CHECK_EQ(scsi_wait(NULL), 0u); /* it was reset */
    sbic(0u, 0x4Fu);
    sbic(0x18u, 0u);
    CHECK_EQ(scsi_wait(NULL), 1u);
    sbic(1u, 0x80u); /* its DMA */
    sbic(2u, 0x2Cu);
    sbic(0x11u, 0x40u);
    /* the disk has been switched on, which it says once */
    for (uint32_t i = 0u; i < 2u; i++) {
        for (uint32_t n = 0u; n < 6u; n++) {
            sbic(3u + n, 0u);
        }
        sasr(0x12u);
        wb(DMAC + 0x43u, 0u);
        wb(DMAC + 0x43u, 0u);
        wb(DMAC + 0x43u, 0u);
        sbic(0x0Fu, 0u);
        sbic(0x15u, 6u);
        sbic(0x18u, 8u);
        CHECK_EQ(scsi_wait(NULL), 0x16u);
        CHECK_EQ(sbic_is(0x0Fu), (i == 0u) ? 2u : 0u);
        CHECK_EQ(scsi_wait(NULL), 0x85u);
    }
}

/* n bytes from or to a block, the DMA controller being ready for them. */
static void scsi_start(uint32_t block, uint32_t n, bool in)
{
    const uint32_t blocks = (n + 511u) / 512u;
    const uint32_t cdb[6] = {in ? 0x08u : 0x0Au, 0u, block >> 8, block & 0xFFu, blocks, 0u};

    sasr(3u);
    for (uint32_t i = 0u; i < 6u; i++) {
        wb(DMAC + 0x43u, cdb[i]);
    }
    sasr(0x12u);
    wb(DMAC + 0x43u, n >> 16);
    wb(DMAC + 0x43u, n >> 8);
    wb(DMAC + 0x43u, n);
    sbic(0x0Fu, 0u);
    sbic(0x15u, in ? 0x46u : 6u);
    sbic(0x18u, 8u);
}

static void test_dmac(void)
{
    uint32_t us;

    CHECK(switch_on(4u * MB, "model=3000") == NULL);
    /* the 3000's own controller keeps the count's bits, unlike the later */
    dmac(0x04u, 0x00ABCDE4u);
    CHECK_EQ(dmac_is(0x04u), 0x00ABCDE4u);
    ww(DMAC + 0x06u, 0x1111u);
    CHECK_EQ(dmac_is(0x04u), 0x00AB1111u);
    ww(DMAC + 0x04u, 0x2222u);
    CHECK_EQ(dmac_is(0x04u), 0x22221111u);
    /* the address is even */
    dmac(0x0Cu, 0x12345679u);
    CHECK_EQ(dmac_is(0x0Cu), 0x12345678u);
    ww(DMAC + 0x0Cu, 0xFEDCu);
    CHECK_EQ(dmac_is(0x0Cu), 0xFEDC5678u);
    CHECK_EQ(rb(DMAC + 0x0Du), 0xDCu);
    /* started and stopped by a read or a write, and by nothing else */
    CHECK_EQ(dmac_is(0x08u), 0u);
    dmac(0x08u, 0x106u);
    CHECK_EQ(dmac_is(0x08u), 0x006u);
    ww(DMAC + 0x10u, 0u);
    CHECK_EQ(dmac_is(0x08u), 0x106u);
    dmac(0x08u, 0x004u);
    CHECK_EQ(dmac_is(0x08u), 0x104u);
    (void)rb(DMAC + 0x3Fu);
    CHECK_EQ(dmac_is(0x08u), 0x004u);
    CHECK_EQ(rw(DMAC + 0x12u), 0u);
    CHECK_EQ(dmac_is(0x08u), 0x104u);
    wb(DMAC + 0x3Cu, 0u);
    CHECK_EQ(dmac_is(0x08u), 0x004u);
    wb(DMAC + 0x14u, 0u);
    wb(DMAC + 0x18u, 0u);
    wb(DMAC + 0x20u, 0u);
    CHECK_EQ(dmac_is(0x08u), 0x004u);
    CHECK_EQ(dmac_is(0x08u + 0x100u), 0x004u); /* and again every 256 */

    /* the chip behind it, by each of its places */
    (void)scsi_wait(NULL);
    wb(DMAC + 0x41u, 0x16u);
    wb(DMAC + 0x43u, 0x05u);
    wb(DMAC + 0x49u, 0x16u);
    CHECK_EQ(rb(DMAC + 0x47u), 0x05u);
    ww(DMAC + 0x44u, 0x15u); /* a word has it in its lower half */
    ww(DMAC + 0x46u, 0x66u);
    ww(DMAC + 0x40u, 0x15u);
    CHECK_EQ(rw(DMAC + 0x42u), 0xFF66u);
    wb(DMAC + 0x49u, 0x15u);
    wb(DMAC + 0x42u, 0x77u); /* and a byte on the other half is lost, */
    CHECK_EQ(rb(DMAC + 0x42u), 0xFFu); /* and moves nothing on */
    CHECK_EQ(rb(DMAC + 0x43u), 0x66u);
    CHECK_EQ(rb(DMAC + 0x4Bu), 0xFFu);
    sasr(0x15u);
    wb(DMAC + 0x4Bu, 0x44u); /* nor is anything after them */
    wb(DMAC + 0x3Fu, 0x44u);
    CHECK_EQ(rb(DMAC + 0x43u), 0x66u);
    CHECK_EQ(rb(DMAC + 0x41u), 0u); /* its status, at both */
    CHECK_EQ(rb(DMAC + 0x49u), 0u);
    CHECK_EQ(rw(DMAC + 0x40u), 0xFF00u);
    /* and there is always somebody there */
    CHECK_EQ(rb(0xDE0000u), 0u);

    /* its interrupt: the line, with INTENA, whatever CLR_INT says */
    CHECK_EQ(rw(DMAC + 0x1Eu), 0x01u);
    dmac(0x08u, 0u);
    sbic(0x18u, 0u);
    pass(50u);
    CHECK_EQ(rw(DMAC + 0x1Eu), 0xE1u);
    CHECK_EQ(rb(DMAC + 0x41u), 0x80u);
    CHECK_EQ(rb(DMAC + 0x49u), 0x80u);
    CHECK(!asked());
    dmac(0x08u, 4u);
    CHECK_EQ(rb(DMAC + 0x1Fu), 0xF1u);
    CHECK(asked());
    wb(DMAC + 0x1Bu, 0u);
    CHECK(asked());
    (void)sbic_is(0x17u);
    CHECK_EQ(rw(DMAC + 0x1Eu), 0x01u);
    CHECK(!asked());
    /* Paula hears of the next without being asked */
    reg(0x09Au, 0xC000u | PORTS);
    CHECK_EQ(levels(), 0u);
    sbic(0x18u, 0u);
    pass(50u);
    CHECK_EQ(levels(), 4u);
    (void)sbic_is(0x17u);
    reg(0x09Cu, PORTS);
    CHECK_EQ(levels(), 0u);
    /* PREST resets it, once a time that it goes up */
    sbic(1u, 0x20u);
    sbic(0u, 0x55u);
    dmac(0x08u, 0x14u);
    CHECK_EQ(sbic_is(0u), 0u);
    CHECK_EQ(sbic_is(1u), 0x20u);
    CHECK_EQ(scsi_wait(NULL), 0u);
    dmac(0x08u, 0x14u);
    CHECK_EQ(scsi_wait(NULL), 0x100u);
    dmac(0x08u, 0x04u);
    CHECK_EQ(scsi_wait(NULL), 0x100u);
    /* and the machine's reset does, and takes the rest back */
    ww(DMAC + 0x10u, 0u);
    amiga_board_reset(a);
    CHECK_EQ(dmac_is(0x08u), 0u);
    CHECK_EQ(scsi_wait(NULL), 0u);
    /* nobody at an address: after 44 * 80 / 14.3 ms */
    sbic(2u, 44u);
    sbic(0x15u, 3u);
    sbic(0x18u, 6u);
    CHECK_EQ(scsi_wait(&us), 0x42u);
    CHECK(us > 240000u && us < 252000u);
}

static void test_scsi_reads(void)
{
    /* where it goes: chip memory, the processor's, and an expansion's; the
     * second at a word that is not a long word's first */
    static const uint32_t k_at[] = {0x20000u, 0x40002u, 0x07F00000u, 0x07F01002u, 0x08000000u};

    scsi_begin("model=3000", 12u * MB);
    CHECK_EQ(a->near_size, 8u * MB);
    CHECK_EQ(a->fast_size, 2u * MB);
    a->fast_at = 0x08000000u;
    for (uint32_t i = 0u; i < sizeof(k_at) / sizeof(k_at[0]); i++) {
        for (uint32_t n = 509u; n < 1025u; n += (n < 515u) ? 1u : 170u) {
            uint8_t *const p = (i < 2u)   ? &a->chip[k_at[i]]
                               : (i < 4u) ? &a->near[k_at[i] - (0x08000000u - 8u * MB)]
                                          : a->fast;
            const uint32_t block = 100u + n;
            const uint32_t held = (k_at[i] + n) & 3u;
            uint32_t us;

            memset(p - ((i < 4u) ? 8u : 0u), 0xEE, 1100u);
            dmac(0x08u, 4u);
            dmac(0x0Cu, k_at[i]);
            ww(DMAC + 0x10u, 0u);
            scsi_start(block, n, true);
            if (n % 512u != 0u) { /* the disk has more */
                CHECK_EQ(scsi_wait(&us), 0x49u);
            } else {
                CHECK_EQ(scsi_wait(&us), 0x16u);
            }
            /* about 1 ms for the disk, and its bytes at 0.3 us or so */
            CHECK(us >= 1000u && us <= 1000u + n);
            CHECK_EQ(dmac_is(0x0Cu), k_at[i] + n);
            CHECK_EQ(memcmp(p, &g_disk[block * 512u], n - ((held < n) ? held : 0u)), 0);
            for (uint32_t k = 0u; k < held; k++) {
                CHECK_EQ(p[n - held + k], 0xEEu); /* until it is told */
            }
            wb(DMAC + 0x14u, 0u);
            CHECK_EQ(memcmp(p, &g_disk[block * 512u], n), 0);
            CHECK_EQ(p[n], 0xEEu);
            if (i < 4u) {
                CHECK_EQ(p[-1], 0xEEu);
            }
            wb(DMAC + 0x14u, 0u); /* there is no more */
            wb(DMAC + 0x3Cu, 0u);
            if (n % 512u != 0u) {
                sbic(0u, 0x4Fu);
                sbic(0x18u, 0u);
                CHECK_EQ(scsi_wait(NULL), 1u);
                sbic(1u, 0x80u);
                sbic(0x11u, 0x40u);
                scsi_bus_reset(&a->scsi.bus);
                a->scsi.bus.disk[6].attention = false;
            } else {
                CHECK_EQ(scsi_wait(NULL), 0x85u);
            }
        }
    }
    /* stopped, what it held is gone */
    memset(&a->chip[0x20000], 0xEE, 1100u);
    dmac(0x0Cu, 0x20002u);
    ww(DMAC + 0x10u, 0u);
    scsi_start(9u, 512u, true);
    CHECK_EQ(scsi_wait(NULL), 0x16u);
    wb(DMAC + 0x3Cu, 0u);
    wb(DMAC + 0x14u, 0u);
    CHECK_EQ(memcmp(&a->chip[0x20002], &g_disk[9u * 512u], 510u), 0);
    CHECK_EQ(a->chip[0x20200], 0xEEu);
    CHECK_EQ(a->chip[0x20201], 0xEEu);
    CHECK_EQ(scsi_wait(NULL), 0x85u);
    /* to where nothing is, it goes nowhere */
    dmac(0x0Cu, 0x00400000u);
    ww(DMAC + 0x10u, 0u);
    scsi_start(9u, 512u, true);
    CHECK_EQ(scsi_wait(NULL), 0x16u);
    CHECK_EQ(scsi_wait(NULL), 0x85u);
    wb(DMAC + 0x3Cu, 0u);
}

/* Over the ends of each memory there is no more than what is in it, and what
 * is beside it in the platform's is not touched. */
static void test_scsi_edges(void)
{
    static uint8_t was[FIXTURE_MB * MB];
    const uint32_t n = 512u;

    scsi_begin("model=3000,chip=1024", 12u * MB);
    CHECK_EQ(a->near_size, 8u * MB);
    CHECK_EQ(a->fast_size, 2u * MB);
    for (uint32_t round = 0u; round < 2u; round++) {
        const struct {
            uint32_t base, size;
            uint8_t *host;
        } k[] = {{0u, MB, a->chip},
                 {0x07800000u, 8u * MB, a->near},
                 {0x00200000u, 2u * MB, a->fast}};

        a->fast_at = (round == 0u) ? 0u : k[2].base; /* before it is placed, and after */
        for (uint32_t i = 0u; i < 6u; i++) {
            const uint32_t m = i / 2u;
            const bool end = i % 2u == 0u;
            const uint32_t to = k[m].base + (end ? k[m].size : 0u) - n / 2u;
            const uint32_t block = 40u + i;
            const bool there = m != 2u || round == 1u;

            if (i == 1u) {
                continue; /* nothing is before 0 */
            }
            memcpy(was, g_ram, sizeof(was));
            if (there && end) {
                memcpy(&was[k[m].host - g_ram] + k[m].size - n / 2u, &g_disk[block * n], n / 2u);
            } else if (there) {
                memcpy(&was[k[m].host - g_ram], &g_disk[block * n + n / 2u], n / 2u);
            }
            dmac(0x08u, 0u);
            dmac(0x0Cu, to);
            ww(DMAC + 0x10u, 0u);
            scsi_start(block, n, true);
            CHECK_EQ(scsi_wait(NULL), 0x16u);
            CHECK_EQ(scsi_wait(NULL), 0x85u);
            CHECK_EQ(dmac_is(0x0Cu), to + n);
            CHECK_EQ(memcmp(was, g_ram, sizeof(was)), 0);
            /* and the other way there are ones */
            dmac(0x08u, 2u);
            dmac(0x0Cu, to);
            scsi_start(200u + i, n, false);
            CHECK_EQ(scsi_wait(NULL), 0x16u);
            CHECK_EQ(scsi_wait(NULL), 0x85u);
            wb(DMAC + 0x3Cu, 0u);
            for (uint32_t b = 0u; b < n; b++) {
                const bool here = there && (b < n / 2u) == end;

                CHECK_EQ(g_disk[(200u + i) * n + b], here ? g_disk[block * n + b] : 0xFFu);
            }
        }
    }
    /* a reset in the middle: it holds nothing, and the bus is nobody's */
    dmac(0x08u, 0u);
    dmac(0x0Cu, 0x20002u);
    ww(DMAC + 0x10u, 0u);
    scsi_start(9u, 512u, true);
    CHECK_EQ(scsi_wait(NULL), 0x16u);
    CHECK_EQ(scsi_wait(NULL), 0x85u);
    memset(&a->chip[0x20000], 0xEE, 1100u);
    dmac(0x08u, 2u); /* the wrong way: it waits */
    scsi_start(9u, 512u, true);
    CHECK_EQ(scsi_wait(NULL), 0x100u);
    CHECK(a->scsi.bus.bsy);
    amiga_board_reset(a);
    CHECK(!a->scsi.bus.bsy);
    wb(DMAC + 0x14u, 0u);
    for (uint32_t b = 0u; b < 1100u; b++) {
        CHECK_EQ(a->chip[0x20000u + b], 0xEEu);
    }
    CHECK_EQ(scsi_wait(NULL), 0u);
    CHECK_EQ(scsi_wait(NULL), 0x100u);
}

static void test_scsi_writes(void)
{
    scsi_begin("model=3000", 4u * MB);
    for (uint32_t i = 0u; i < 1536u; i++) {
        a->chip[0x31002u + i] = (uint8_t)rnd();
    }
    /* nothing moves until it is started, and the right way */
    CHECK_EQ(g_told, 0u);
    dmac(0x08u, 0x04u);
    dmac(0x0Cu, 0x31002u);
    ww(DMAC + 0x10u, 0u);
    scsi_start(300u, 1536u, false);
    CHECK_EQ(scsi_wait(NULL), 0x100u);
    CHECK_EQ(dmac_is(0x0Cu), 0x31002u);
    dmac(0x08u, 0x06u);
    CHECK_EQ(scsi_wait(NULL), 0x16u);
    CHECK_EQ(sbic_is(0x0Fu), 0u);
    CHECK_EQ(memcmp(&g_disk[300u * 512u], &a->chip[0x31002], 1536u), 0);
    CHECK_EQ(dmac_is(0x0Cu), 0x31602u);
    CHECK_EQ(g_told, 1u);
    CHECK_EQ(scsi_wait(NULL), 0x85u);
    CHECK_EQ64(a->scsi.bus.wrote, 3u);
    /* stopped in the middle, and gone on with */
    dmac(0x0Cu, 0x31002u);
    scsi_start(700u, 1536u, false);
    while (dmac_is(0x0Cu) == 0x31002u) {
        pass(36u);
    }
    CHECK_EQ(dmac_is(0x0Cu), 0x31202u); /* a sector's worth at a time */
    wb(DMAC + 0x3Cu, 0u);
    CHECK_EQ(scsi_wait(NULL), 0x100u);
    CHECK_EQ(dmac_is(0x0Cu), 0x31202u);
    ww(DMAC + 0x10u, 0u);
    CHECK_EQ(scsi_wait(NULL), 0x16u);
    CHECK_EQ(memcmp(&g_disk[700u * 512u], &a->chip[0x31002], 1536u), 0);
    CHECK_EQ(scsi_wait(NULL), 0x85u);
    /* a disk at 6 alone, and none when the machine is given none */
    for (uint32_t i = 0u; i < 8u; i++) {
        CHECK_EQ(a->scsi.bus.disk[i].media.data != NULL, i == 6u);
    }
    CHECK(switch_on(4u * MB, "model=3000") == NULL);
    CHECK(a->scsi.bus.disk[6].media.data == NULL);
}

#endif /* M68K_020 */

/* ------------------------------------------------------------------ */
/* The clock                                                           */
/* ------------------------------------------------------------------ */

/* 13:46:39 on the 9th of September 2001 is a billion seconds, but for one. */
static void test_clock(const char *options, bool ricoh)
{
    static const uint8_t k_oki[13] = {9, 3, 6, 4, 3, 1, 9, 0, 9, 0, 1, 0, 0};
    static const uint8_t k_ricoh[13] = {9, 3, 6, 4, 3, 1, 0, 9, 0, 9, 0, 1, 0};
    const uint8_t *const want = ricoh ? k_ricoh : k_oki;
    const uint32_t at = ricoh ? 0xDC0034u : 0xDC0038u;

    g_io.wall_time = 1000000000u - 1u + 12u * 3600u;
    CHECK(switch_on(4u * MB, options) == NULL);
    g_io.wall_time = 0u;
    for (uint32_t r = 0u; r < 12u; r++) {
        CHECK_EQ(rw(0xDC0000u + 4u * r) & 0xFFF0u, 0xFFF0u);
        CHECK_EQ(rb(0xDC0001u + 4u * r), 0xF0u | want[r]);
        CHECK_EQ(rb(0xDC0003u + 4u * r), 0xF0u | want[r]);
        CHECK_EQ(rb(0xDC0000u + 4u * r), 0xFFu); /* it is on the lower half */
    }
    /* its seconds are the chips' clock's */
    pass(a->audio.clock_hz / 2u);
    CHECK_EQ(rb(0xDC0001u), 0xF9u);
    pass(a->audio.clock_hz / 2u + 100u);
    CHECK_EQ(rb(0xDC0001u), 0xF0u);
    CHECK_EQ(rb(0xDC0005u), 0xF4u);
    /* a byte written on the other half is lost: to register D, or E */
    wb(at + 1u, 8u);
    CHECK_EQ(rb(at + 1u), 0xF8u);
    wb(at, 0xFu);
    CHECK_EQ(rb(at + 1u), 0xF8u);
    ww(at, 0x0009u);
    CHECK_EQ(rw(at), 0xFFF9u);
}

/* Nobody said what time it is: it is 1993, as it begins. */
static void test_no_time(void)
{
    static const uint8_t k_1993[12] = {0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 3, 9};

    CHECK(switch_on(MB, "") == NULL);
    for (uint32_t r = 0u; r < 12u; r++) {
        CHECK_EQ(rb(0xDC0001u + 4u * r), 0xF0u | k_1993[r]);
    }
}

void test_amigaboard(void)
{
    memset(&g_io, 0, sizeof(g_io));
    test_ranges();
    test_gayle("model=600", 0xD0u);
    test_ide("model=600,chip=1024", 0xDA2000u);
    test_ide("model=600,chip=1024", 0xDA0002u);
    test_no_time();
    test_clock("model=500+", false);
    test_clock("model=600,clock=on", false);
#if defined(M68K_020) && M68K_020
    test_gayle("model=1200", 0xD1u);
    test_ide("model=1200", 0xDA2000u);
    test_ide("model=4000", 0xDD2022u);
    test_gary("model=3000");
    test_gary("model=4000");
    test_gary("model=4000/040");
    test_dmac();
    test_scsi_reads();
    test_scsi_edges();
    test_scsi_writes();
    test_clock("model=3000", true);
    test_clock("model=4000", true);
#endif
    memset(&g_io, 0, sizeof(g_io));
}
