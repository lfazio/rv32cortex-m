/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_ata.c - a disk on an IDE cable, by its registers and its interrupt.
 *
 * Expected values are ATA-2's (X3.279), and for what the standard leaves to
 * a drive -- how long it takes, how its sectors are laid out -- the ones
 * ata.c's comments give, written out again here.
 */

#include "tests.h"

#include "m68k/ata.h"

#include <string.h>

#define SECTORS 600u
#define BYTES 512u

#define ERR 0x01u
#define DRQ 0x08u
#define READY 0x50u
#define BSY 0x80u
#define ABRT 0x04u
#define IDNF 0x10u

#define FIND 4000u
#define EACH 250u
#define SOON 50u

#define LBA 0x40u
#define SECOND 0x10u

static uint8_t g_image[SECTORS * BYTES];
static uint8_t g_copy[SECTORS * BYTES];
static ata_disk_t g_d;
static uint32_t g_moved;
static bool g_line; /* as the machine heard of it last */
static uint32_t g_wait; /* and how long it is to wait */
static uint32_t g_told;

static void t_moved(void *ctx)
{
    CHECK(ctx == &g_moved);
    g_moved++;
    g_line = g_d.irq;
    g_wait = g_d.wait_us;
}

static void t_written(void *ctx, const emu_media_t *disk)
{
    CHECK(ctx == &g_moved);
    CHECK(disk == &g_d.media);
    g_told++;
}

static void insert(uint32_t sectors)
{
    memset(&g_d, 0x5A, sizeof(g_d));
    g_d.media.data = g_image;
    g_d.media.size = sectors * BYTES;
    g_d.media.read_only = false;
    g_d.moved = t_moved;
    g_d.written = t_written;
    g_d.ctx = &g_moved;
    g_told = 0u;
    ata_reset(&g_d);
}

static void fresh(void)
{
    for (uint32_t i = 0u; i < sizeof(g_image); i++) {
        g_image[i] = (uint8_t)(i * 7u + (i >> 9) * 13u + (i >> 16));
    }
    memcpy(g_copy, g_image, sizeof(g_copy));
    g_d.read = g_d.wrote = 0u;
    insert(SECTORS);
    g_d.read = g_d.wrote = 0u;
}

static uint32_t rd(uint32_t reg)
{
    const uint32_t v = ata_read(&g_d, reg);

    CHECK_EQ(g_line, g_d.irq);
    return v;
}

static void wr(uint32_t reg, uint32_t v)
{
    ata_write(&g_d, reg, (uint8_t)v);
    CHECK_EQ(g_line, g_d.irq);
}

/* The six registers in front of the command. */
static void args(uint32_t count, uint32_t sector, uint32_t cylinder, uint32_t head)
{
    wr(ATA_COUNT, count);
    wr(ATA_SECTOR, sector);
    wr(ATA_CYLINDER_LOW, cylinder & 0xFFu);
    wr(ATA_CYLINDER_HIGH, cylinder >> 8);
    wr(ATA_HEAD, 0xA0u | head);
}

static void lba(uint32_t count, uint32_t from)
{
    args(count, from & 0xFFu, (from >> 8) & 0xFFFFu, LBA | from >> 24);
}

static uint32_t lba_now(void)
{
    return rd(ATA_SECTOR) | rd(ATA_CYLINDER_LOW) << 8 | rd(ATA_CYLINDER_HIGH) << 16 |
           (rd(ATA_HEAD) & 15u) << 24;
}

/* Busy for that long, and nobody is interrupted before the end of it. */
static void after(uint32_t us)
{
    CHECK_EQ(g_d.wait_us, us);
    CHECK_EQ(g_wait, us);
    CHECK_EQ(rd(ATA_ALTERNATE), BSY);
    CHECK(!g_d.irq);
    CHECK(!ata_sector_goes_by(&g_d));
    ata_go(&g_d);
    CHECK_EQ(g_line, g_d.irq);
    CHECK_EQ(g_d.wait_us, 0u);
}

/* It has interrupted, with this status, which is read, and says no more. */
static void interrupts(uint32_t status)
{
    CHECK(g_d.irq);
    CHECK_EQ(rd(ATA_ALTERNATE), status); /* which does not end it */
    CHECK(g_d.irq);
    CHECK_EQ(rd(ATA_STATUS), status);
    CHECK(!g_d.irq);
    CHECK_EQ(rd(ATA_STATUS), status);
}

static void ends(uint32_t error)
{
    interrupts(READY | ((error != 0u) ? ERR : 0u));
    CHECK_EQ(rd(ATA_ERROR), error);
    CHECK_EQ(g_d.wait_us, 0u);
    CHECK_EQ(ata_read_data(&g_d), 0xFFFFu); /* and there is nothing to read */
}

/* What the port gives is this. */
static void takes(const uint8_t *from, uint32_t bytes)
{
    for (uint32_t i = 0u; i < bytes; i += 2u) {
        CHECK_EQ(ata_sector_goes_by(&g_d), true);
        ata_write_data(&g_d, 0xDEADu); /* it is not for that */
        CHECK_EQ(ata_read_data(&g_d), from[i] | (uint32_t)from[i + 1u] << 8);
    }
}

static uint32_t least(uint32_t a, uint32_t b)
{
    return (a < b) ? a : b;
}

/* ------------------------------------------------------------------ */

/* A signature: what says that this is a disk, and that it is well. */
static void signature(uint32_t head)
{
    CHECK_EQ(rd(ATA_ERROR), 1u);
    CHECK_EQ(rd(ATA_COUNT), 1u);
    CHECK_EQ(rd(ATA_SECTOR), 1u);
    CHECK_EQ(rd(ATA_CYLINDER_LOW), 0u);
    CHECK_EQ(rd(ATA_CYLINDER_HIGH), 0u);
    CHECK_EQ(rd(ATA_HEAD), 0xA0u | head);
}

static void test_reset(void)
{
    fresh();
    CHECK(!g_d.irq);
    CHECK_EQ(g_d.wait_us, 0u);
    CHECK_EQ(rd(ATA_ALTERNATE), READY);
    signature(0u);
    CHECK_EQ(rd(ATA_STATUS), READY);
    CHECK_EQ(ata_read_data(&g_d), 0xFFFFu);
    CHECK_EQ(g_d.features, 0u);

    /* by the control register: for as long as it is held, and a little */
    args(16u, 9u, 0x1234u, 5u);
    wr(ATA_STATUS, 0xC6u);
    after(SOON);
    ends(0u);
    wr(ATA_ALTERNATE, 4u);
    CHECK_EQ(rd(ATA_ALTERNATE), BSY);
    CHECK_EQ(g_d.wait_us, 0u);
    wr(ATA_COUNT, 77u); /* it hears nothing */
    wr(ATA_STATUS, 0x20u);
    CHECK_EQ(g_d.wait_us, 0u);
    wr(ATA_ALTERNATE, 0u);
    after(FIND);
    interrupts(READY);
    signature(0u);
    lba(4u, 0u);
    wr(ATA_STATUS, 0xC4u); /* and has forgotten how many at once */
    ends(ABRT);

    /* in the middle of a command, whose words are nobody's any more */
    lba(4u, 0u);
    wr(ATA_STATUS, 0x20u);
    after(FIND);
    CHECK(g_d.irq);
    CHECK(ata_sector_goes_by(&g_d));
    wr(ATA_ALTERNATE, 4u);
    CHECK(!g_d.irq);
    CHECK_EQ(ata_read_data(&g_d), 0xFFFFu);
    wr(ATA_ALTERNATE, 2u); /* let go, with no interrupts wanted */
    CHECK_EQ(g_d.wait_us, FIND);
    ata_go(&g_d);
    CHECK(!g_d.irq);
    CHECK_EQ(rd(ATA_ALTERNATE), READY);
    wr(ATA_ALTERNATE, 0u); /* it was only held back */
    CHECK(g_d.irq);
    interrupts(READY);

    /* and by the line, from anywhere */
    lba(4u, 0u);
    wr(ATA_ERROR, 0x55u);
    CHECK_EQ(g_d.features, 0x55u);
    wr(ATA_STATUS, 0x20u);
    after(FIND);
    ata_reset(&g_d);
    CHECK_EQ(g_line, false);
    CHECK(!g_d.irq);
    CHECK_EQ(g_d.wait_us, 0u);
    signature(0u);
    CHECK_EQ(rd(ATA_ALTERNATE), READY);
    CHECK_EQ(ata_read_data(&g_d), 0xFFFFu);

    /* its diagnostic is the same, whichever drive was chosen */
    args(9u, 9u, 9u, SECOND | 3u);
    wr(ATA_STATUS, 0x90u);
    after(FIND);
    interrupts(READY);
    signature(0u);
}

/* While it is busy its registers all read as the status. */
static void test_busy(void)
{
    fresh();
    lba(1u, 0x123u);
    wr(ATA_STATUS, 0x20u);
    for (uint32_t reg = ATA_ERROR; reg <= ATA_ALTERNATE; reg++) {
        CHECK_EQ(rd(reg), BSY);
    }
    for (uint32_t reg = ATA_ERROR; reg <= ATA_STATUS; reg++) {
        wr(reg, 0x91u);
    }
    after(FIND);
    interrupts(READY | DRQ);
    takes(g_copy + 0x123u * BYTES, BYTES);
    CHECK_EQ(lba_now(), 0x123u);
    CHECK_EQ(g_d.features, 0u);
}

/* Nothing on the cable; and the second drive, which the first answers for. */
static void test_nobody(void)
{
    fresh();
    for (uint32_t kind = 0u; kind < 2u; kind++) {
        g_moved = 0u;
        insert((kind == 0u) ? SECTORS : 0u);
        if (kind == 0u) {
            g_d.media.data = NULL;
            ata_reset(&g_d);
        }
        CHECK(g_moved != 0u);
        CHECK(!g_d.irq);
        for (uint32_t reg = ATA_ERROR; reg <= ATA_ALTERNATE; reg++) {
            wr(reg, 0x20u);
            CHECK_EQ(rd(reg), 0xFFu);
        }
        CHECK(!g_d.irq);
        CHECK_EQ(g_d.wait_us, 0u);
        CHECK_EQ(ata_read_data(&g_d), 0xFFFFu);
        ata_write_data(&g_d, 0u);
    }

    fresh();
    lba(1u, 0u);
    wr(ATA_STATUS, 0x20u);
    after(FIND);
    CHECK(g_d.irq);
    wr(ATA_HEAD, LBA | SECOND); /* its interrupt is the first's own */
    CHECK(!g_d.irq);
    CHECK_EQ(rd(ATA_STATUS), 0u);
    CHECK_EQ(rd(ATA_ALTERNATE), 0u);
    CHECK_EQ(rd(ATA_HEAD), 0xF0u);
    CHECK_EQ(ata_read_data(&g_d), 0xFFFFu);
    wr(ATA_HEAD, LBA);
    CHECK(g_d.irq); /* the status it had read was not this one's */
    interrupts(READY | DRQ);
    takes(g_copy, BYTES);
    wr(ATA_HEAD, LBA | SECOND);
    wr(ATA_STATUS, 0xECu); /* nobody does it */
    CHECK_EQ(g_d.wait_us, 0u);
    CHECK_EQ(rd(ATA_STATUS), 0u);
    wr(ATA_HEAD, LBA);
    CHECK_EQ(rd(ATA_STATUS), READY);

    lba(1u, 5u);
    wr(ATA_STATUS, 0x30u);
    wr(ATA_HEAD, LBA | SECOND);
    ata_write_data(&g_d, 0x1234u); /* not for the first */
    wr(ATA_HEAD, LBA);
    CHECK(memcmp(g_image, g_copy, sizeof(g_copy)) == 0);
}

/* ------------------------------------------------------------------ */
/* IDENTIFY, and how a disk is laid out                                */
/* ------------------------------------------------------------------ */

static uint16_t g_id[256];

static void identify(void)
{
    wr(ATA_HEAD, 0u);
    wr(ATA_STATUS, 0xECu);
    after(EACH);
    interrupts(READY | DRQ);
    for (uint32_t i = 0u; i < 256u; i++) {
        CHECK(!ata_sector_goes_by(&g_d)); /* the machine swaps those alone */
        CHECK_EQ(rd(ATA_ALTERNATE), READY | DRQ);
        g_id[i] = ata_read_data(&g_d);
    }
    CHECK_EQ(rd(ATA_ALTERNATE), READY);
    CHECK(!g_d.irq); /* and nothing says so */
    CHECK_EQ(ata_read_data(&g_d), 0xFFFFu);
}

static void text(uint32_t word, uint32_t words, const char *s)
{
    for (uint32_t i = 0u; i < 2u * words; i++) {
        const char due = (*s != '\0') ? *s++ : ' ';

        CHECK_EQ((g_id[word + i / 2u] >> ((i & 1u) != 0u ? 0u : 8u)) & 0xFFu, (uint8_t)due);
    }
}

static void test_identify(void)
{
    static const struct {
        uint32_t sectors;
        uint16_t cylinders;
        uint8_t heads;
        uint8_t track;
    } k[] = {
        {1008u, 1u, 16u, 63u},      {1008u * 1040u, 1040u, 16u, 63u},
        {945u * 3u, 3u, 15u, 63u},  {512u * 125u, 125u, 16u, 32u},
        {256u * 5u, 5u, 8u, 32u},   {128u * 11u, 11u, 4u, 32u},
        {64u * 11u, 11u, 4u, 16u},  {32u * 11u, 11u, 2u, 16u},
        {16u * 11u, 11u, 2u, 8u},   {8u * 11u, 11u, 1u, 8u},
        {11u, 11u, 1u, 1u},         {65535u, 65535u, 1u, 1u},
        {65537u, 65u, 16u, 63u},    {8u * 65535u, 65535u, 1u, 8u},
        {8u * 65537u, 520u, 16u, 63u}, {8388607u, 8322u, 16u, 63u},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const uint32_t by = (uint32_t)k[i].heads * k[i].track;
        const uint32_t whole = by * k[i].cylinders;
        uint8_t other = 0u;

        insert(k[i].sectors);
        identify();
        CHECK_EQ(g_id[0], 0x0040u);
        CHECK_EQ(g_id[1], k[i].cylinders);
        CHECK_EQ(g_id[3], k[i].heads);
        CHECK_EQ(g_id[4], k[i].track * BYTES);
        CHECK_EQ(g_id[5], BYTES);
        CHECK_EQ(g_id[6], k[i].track);
        text(10u, 10u, "1");
        text(23u, 4u, "1.0");
        text(27u, 20u, "EMULATED DISK");
        CHECK_EQ(g_id[47], 16u);
        CHECK_EQ(g_id[49], 0x0200u);
        CHECK_EQ(g_id[51], 0x0200u);
        CHECK_EQ(g_id[53], 1u);
        CHECK_EQ(g_id[54], k[i].cylinders);
        CHECK_EQ(g_id[55], k[i].heads);
        CHECK_EQ(g_id[56], k[i].track);
        CHECK_EQ(g_id[57] | (uint32_t)g_id[58] << 16, whole);
        CHECK_EQ(g_id[59], 0u);
        CHECK_EQ(g_id[60] | (uint32_t)g_id[61] << 16, k[i].sectors);
        for (uint32_t w = 0u; w < 256u; w++) {
            const bool said = w <= 1u || (w >= 3u && w <= 6u) || (w >= 10u && w < 20u) ||
                              (w >= 23u && w <= 47u) || w == 49u || w == 51u ||
                              (w >= 53u && w <= 61u);

            other |= (!said && g_id[w] != 0u) ? 1u : 0u;
        }
        CHECK_EQ(other, 0u);
    }

    /* a program says how it wants to count; and how many at once */
    insert(1008u * 1040u);
    args(17u, 0u, 0u, 5u - 1u);
    wr(ATA_STATUS, 0x91u);
    after(SOON);
    ends(0u);
    wr(ATA_COUNT, 8u);
    wr(ATA_STATUS, 0xC6u);
    after(SOON);
    ends(0u);
    identify();
    CHECK_EQ(g_id[1], 1040u);
    CHECK_EQ(g_id[3], 16u);
    CHECK_EQ(g_id[4], 63u * BYTES);
    CHECK_EQ(g_id[6], 63u);
    CHECK_EQ(g_id[54], 1008u * 1040u / 85u);
    CHECK_EQ(g_id[55], 5u);
    CHECK_EQ(g_id[56], 17u);
    CHECK_EQ(g_id[57] | (uint32_t)g_id[58] << 16, 1008u * 1040u / 85u * 85u);
    CHECK_EQ(g_id[59], 0x108u);
    args(1u, 0u, 0u, 0u); /* no more cylinders than there are numbers for */
    wr(ATA_STATUS, 0x91u);
    after(SOON);
    ends(0u);
    identify();
    CHECK_EQ(g_id[54], 65535u);
    CHECK_EQ(g_id[57] | (uint32_t)g_id[58] << 16, 65535u);
    wr(ATA_COUNT, 0u);
    wr(ATA_STATUS, 0x91u);
    ends(ABRT);
    identify();
    CHECK_EQ(g_id[56], 1u);
    ata_reset(&g_d); /* the line forgets both */
    identify();
    CHECK_EQ(g_id[56], 63u);
    CHECK_EQ(g_id[59], 0u);
}

/* ------------------------------------------------------------------ */
/* The commands without a word on the port                             */
/* ------------------------------------------------------------------ */

static void test_commands(void)
{
    static const uint8_t k_nothing[] = {0x10u, 0x94u, 0x95u, 0x96u, 0x97u, 0x99u,
                                        0xE0u, 0xE1u, 0xE2u, 0xE3u, 0xE6u, 0xE7u,
                                        0xEFu, 0x98u, 0xE5u, 0x40u, 0x41u, 0x70u};
    static const uint8_t k_others[] = {0x20u, 0x21u, 0x30u, 0x31u, 0xC4u, 0xC5u,
                                       0xC6u, 0x90u, 0x91u, 0xECu};

    for (uint32_t c = 0u; c < 256u; c++) {
        bool nothing = false;
        bool other = false;

        for (uint32_t i = 0u; i < sizeof(k_nothing); i++) {
            nothing = nothing || k_nothing[i] == c;
        }
        for (uint32_t i = 0u; i < sizeof(k_others); i++) {
            other = other || k_others[i] == c;
        }
        if (other) {
            continue;
        }
        fresh();
        lba(3u, 0x12u);
        wr(ATA_STATUS, 0x24u); /* one that is wrong, and not looked at */
        CHECK(g_d.irq);
        CHECK_EQ(rd(ATA_ERROR), ABRT);
        wr(ATA_STATUS, c);
        if (nothing) {
            CHECK_EQ(g_d.error, 0u);
            after(SOON);
            ends(0u);
        } else {
            ends(ABRT);
        }
        CHECK_EQ(rd(ATA_COUNT), (c == 0xE5u || c == 0x98u) ? 0xFFu : 3u);
        CHECK_EQ(lba_now(), 0x12u);
        CHECK_EQ(g_d.read + g_d.wrote + g_told, 0u);
        CHECK(memcmp(g_image, g_copy, sizeof(g_copy)) == 0);
    }

    /* one of these replaces another that has not ended */
    fresh();
    lba(1u, 0u);
    wr(ATA_STATUS, 0x30u);
    CHECK_EQ(rd(ATA_ALTERNATE), READY | DRQ);
    wr(ATA_STATUS, 0xE3u);
    after(SOON);
    ends(0u);
    CHECK_EQ(g_d.wrote, 0u);

    /* how many at once: a power of two, 16 at the most, 0 for not at all */
    for (uint32_t n = 0u; n < 256u; n++) {
        const bool good = n == 0u || n == 1u || n == 2u || n == 4u || n == 8u || n == 16u;

        wr(ATA_COUNT, 4u);
        wr(ATA_STATUS, 0xC6u);
        after(SOON);
        ends(0u);
        wr(ATA_COUNT, n);
        wr(ATA_STATUS, 0xC6u);
        if (good) {
            after(SOON);
        }
        ends(good ? 0u : ABRT);
        identify();
        CHECK_EQ(g_id[59], (good && n != 0u) ? 0x100u | n : 0u);
        lba(1u, 0u);
        wr(ATA_STATUS, 0xC4u);
        if (good && n != 0u) {
            after(FIND);
            interrupts(READY | DRQ);
        } else {
            ends(ABRT);
        }
        wr(ATA_STATUS, 0xE3u);
        after(SOON);
        ends(0u);
    }
}

/* ------------------------------------------------------------------ */
/* Sectors                                                             */
/* ------------------------------------------------------------------ */

/* `n` sectors from `from` on, by either command, as the registers have it
 * already: so many at once, and as many as there are. */
static void go(uint32_t from, uint32_t n, uint32_t at_once, bool out, bool multiple)
{
    static uint8_t data[256u * BYTES];
    static uint32_t salt;
    const uint32_t there = least(n, SECTORS - from);
    uint32_t done = 0u;

    for (uint32_t i = 0u; i < sizeof(data); i++) {
        data[i] = (uint8_t)(i * 11u + (i >> 9) + salt);
    }
    salt += 41u;
    g_d.read = g_d.wrote = 0u;
    g_told = 0u;
    wr(ATA_STATUS, multiple ? (out ? 0xC5u : 0xC4u) : (out ? 0x31u : 0x21u));
    CHECK_EQ(g_told, out ? 1u : 0u);
    while (done < there) {
        const uint32_t some = least(at_once, there - done);

        if (!out) {
            after((done == 0u) ? FIND : EACH * some);
            interrupts(READY | DRQ);
            takes(&g_copy[(from + done) * BYTES], some * BYTES);
        } else {
            if (done == 0u) { /* the status alone asks for the first */
                CHECK(!g_d.irq);
                CHECK_EQ(g_d.wait_us, 0u);
                CHECK_EQ(rd(ATA_STATUS), READY | DRQ);
            } else {
                interrupts(READY | DRQ);
            }
            for (uint32_t i = 0u; i < some * BYTES; i += 2u) {
                const uint8_t *const p = &data[done * BYTES + i];

                CHECK_EQ(ata_read_data(&g_d), 0xFFFFu);
                ata_write_data(&g_d, (uint16_t)(p[0] | (uint32_t)p[1] << 8));
            }
            CHECK_EQ(g_d.wait_us, EACH * some);
        }
        done += some;
        CHECK_EQ(g_d.count, (n - done) & 0xFFu);
        if (out) {
            after(EACH * some);
        }
    }
    CHECK_EQ(g_d.read, out ? 0u : there);
    CHECK_EQ(g_d.wrote, out ? there : 0u);
    if (there != n) {
        ends(IDNF);
    } else if (out) {
        ends(0u);
    } else {
        CHECK(!g_d.irq); /* the last word says it all */
        CHECK_EQ(g_d.wait_us, 0u);
        CHECK_EQ(rd(ATA_STATUS), READY);
        CHECK_EQ(rd(ATA_ERROR), 0u);
        CHECK_EQ(ata_read_data(&g_d), 0xFFFFu);
    }
    if (out) {
        memcpy(&g_copy[from * BYTES], data, there * BYTES);
    }
    CHECK(memcmp(g_image, g_copy, sizeof(g_copy)) == 0);
}

static uint32_t rnd(void)
{
    static uint32_t x = 2463534242u;

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

static void test_sectors(void)
{
    uint32_t heads;
    uint32_t track;

    fresh();
    identify();
    heads = g_id[55]; /* 600 is 75 times 8 */
    track = g_id[56];
    CHECK_EQ(heads * track, 8u);
    for (uint32_t i = 0u; i < 3000u; i++) {
        const uint32_t from = ((rnd() & 3u) != 0u) ? rnd() % SECTORS : SECTORS - 1u - rnd() % 4u;
        const uint32_t n = ((rnd() & 31u) == 0u)  ? 256u
                           : ((rnd() & 3u) == 0u) ? rnd() % 40u + 1u
                                                  : rnd() % 6u + 1u;
        const bool multiple = (rnd() & 1u) != 0u;
        const bool by_lba = (rnd() & 1u) != 0u;
        const uint32_t there = least(n, SECTORS - from);
        /* the last there was, or the first there is not */
        const uint32_t last = (there == n) ? from + n - 1u : SECTORS;
        uint32_t at_once = 1u;

        if ((rnd() & 7u) == 0u) {
            heads = rnd() % 16u + 1u;
            track = rnd() % 60u + 1u;
            args(track, 0u, 0u, heads - 1u);
            wr(ATA_STATUS, 0x91u);
            after(SOON);
            ends(0u);
        }
        if (multiple) {
            at_once = 1u << rnd() % 5u;
            wr(ATA_COUNT, at_once);
            wr(ATA_STATUS, 0xC6u);
            after(SOON);
            ends(0u);
        }
        if (by_lba) {
            lba(n & 0xFFu, from);
        } else {
            args(n & 0xFFu, from % track + 1u, from / track / heads, from / track % heads);
        }
        go(from, n, at_once, (rnd() & 1u) != 0u, multiple);
        if (by_lba) {
            CHECK_EQ(lba_now(), last);
            CHECK_EQ(rd(ATA_HEAD), 0xE0u);
        } else {
            CHECK_EQ(rd(ATA_SECTOR), last % track + 1u);
            CHECK_EQ(rd(ATA_CYLINDER_LOW) | rd(ATA_CYLINDER_HIGH) << 8, last / track / heads);
            CHECK_EQ(rd(ATA_HEAD), 0xA0u | last / track % heads);
        }
        CHECK_EQ(rd(ATA_COUNT), (n - there) & 0xFFu);
    }
}

/* A disk that needs all sixteen bits of a cylinder's number, by either way
 * of counting. */
static void test_far(void)
{
    static uint8_t big[0x10300u * BYTES]; /* two pages of it are touched */
    static const uint32_t k[] = {0x10203u, 0x0FFFFu, 0x102FFu};

    insert(8u);
    g_d.media.data = big;
    g_d.media.size = sizeof(big);
    ata_reset(&g_d);
    args(4u, 0u, 0u, 0u); /* one head of four */
    wr(ATA_STATUS, 0x91u);
    after(SOON);
    ends(0u);
    for (uint32_t i = 0u; i < 6u; i++) {
        const uint32_t from = k[i % 3u];
        uint8_t *const p = big + (size_t)from * BYTES;
        uint8_t due[2];

        p[0] = due[0] = (uint8_t)(0x40u + i);
        p[511] = due[1] = (uint8_t)(0x90u + i);
        if (i < 3u) {
            lba(1u, from);
        } else {
            args(1u, from % 4u + 1u, from / 4u, 0u);
        }
        wr(ATA_STATUS, 0x20u);
        after(FIND);
        interrupts(READY | DRQ);
        for (uint32_t w = 0u; w < 256u; w++) {
            const uint32_t v = ata_read_data(&g_d);

            CHECK_EQ(v & 0xFFu, (w == 0u) ? due[0] : 0u);
            CHECK_EQ(v >> 8, (w == 255u) ? due[1] : 0u);
        }
        if (i < 3u) {
            CHECK_EQ(lba_now(), from);
        } else {
            CHECK_EQ(rd(ATA_SECTOR), from % 4u + 1u);
            CHECK_EQ(rd(ATA_CYLINDER_LOW) | rd(ATA_CYLINDER_HIGH) << 8, from / 4u);
        }
        p[0] = p[511] = 0u;
    }
}

/* What there is no sector for. */
static void test_not_found(void)
{
    static const uint8_t k_moves[] = {0x20u, 0x21u, 0x30u, 0x31u, 0xC4u,
                                      0xC5u, 0x40u, 0x41u, 0x70u};

    fresh();
    wr(ATA_COUNT, 2u);
    wr(ATA_STATUS, 0xC6u);
    after(SOON);
    ends(0u);
    args(10u, 0u, 0u, 3u - 1u); /* 3 heads of 10 */
    wr(ATA_STATUS, 0x91u);
    after(SOON);
    ends(0u);
    for (uint32_t i = 0u; i < sizeof(k_moves); i++) {
        for (uint32_t k = 0u; k < 10u; k++) {
            const bool found = k >= 5u;

            switch (k) {
            case 0u: lba(1u, SECTORS); break;
            case 1u: lba(1u, 0x8000000u); break;
            case 2u: args(1u, 0u, 0u, 0u); break; /* they count from 1 */
            case 3u: args(1u, 11u, 0u, 0u); break;
            case 4u: args(1u, 1u, 0u, 3u); break;
            case 5u: lba(1u, SECTORS - 1u); break;
            case 6u: args(1u, 10u, 19u, 2u); break; /* the last */
            case 7u: args(1u, 1u, 0u, 0u); break;
            case 8u: args(1u, 10u, 0u, 0u); break;
            default: args(1u, 1u, 0u, 2u); break;
            }
            g_told = 0u;
            wr(ATA_STATUS, k_moves[i]);
            if (!found) {
                ends(IDNF);
                CHECK_EQ(g_told, 0u);
                continue;
            }
            CHECK((rd(ATA_ALTERNATE) & ERR) == 0u);
            CHECK_EQ(rd(ATA_ALTERNATE) == BSY, i != 2u && i != 3u && i != 5u);
            wr(ATA_ALTERNATE, 4u);
            wr(ATA_ALTERNATE, 0u);
            after(FIND);
            interrupts(READY);
            wr(ATA_COUNT, 2u); /* and how many at once again */
            wr(ATA_STATUS, 0xC6u);
            after(SOON);
            ends(0u);
        }
    }
    args(1u, 1u, 20u, 0u); /* a cylinder too many */
    wr(ATA_STATUS, 0x20u);
    ends(IDNF);

    /* a disk that is not to be written on, and one nobody asks about */
    fresh();
    g_d.media.read_only = true;
    lba(1u, 0u);
    wr(ATA_STATUS, 0x30u);
    ends(ABRT);
    CHECK_EQ(g_told, 0u);
    CHECK(memcmp(g_image, g_copy, sizeof(g_copy)) == 0);
    go(0u, 1u, 1u, false, false);
    g_d.media.read_only = false;
    g_d.written = NULL;
    lba(1u, 0u);
    wr(ATA_STATUS, 0x30u);
    CHECK_EQ(rd(ATA_STATUS), READY | DRQ);
}

/* An interrupt a program does not want is still there when it does. */
static void test_line(void)
{
    fresh();
    wr(ATA_ALTERNATE, 2u);
    lba(1u, 0u);
    wr(ATA_STATUS, 0x20u);
    ata_go(&g_d);
    CHECK(!g_d.irq);
    wr(ATA_ALTERNATE, 0u);
    CHECK(g_d.irq);
    wr(ATA_ALTERNATE, 2u);
    CHECK(!g_d.irq);
    CHECK_EQ(rd(ATA_STATUS), READY | DRQ);
    wr(ATA_ALTERNATE, 0u);
    CHECK(!g_d.irq); /* the status was read in between */
    takes(g_copy, BYTES);

    /* and one that was not looked at goes with the next command */
    wr(ATA_STATUS, 0xE3u);
    after(SOON);
    CHECK(g_d.irq);
    wr(ATA_STATUS, 0xE3u);
    CHECK(!g_d.irq);
    after(SOON);
    ends(0u);
}

void test_ata(void)
{
    test_reset();
    test_busy();
    test_nobody();
    test_identify();
    test_commands();
    test_sectors();
    test_far();
    test_not_found();
    test_line();
}
