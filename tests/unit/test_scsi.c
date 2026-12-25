/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_scsi.c - the NCR 5380 and the disks behind it, by what a program
 * sees: its registers, and a DMA channel's two wires. The disk is asked
 * through the chip and nowhere else, so that each command here is also a
 * test of the handshake it came by.
 *
 * Expected values are NCR's data sheet's and X3.131's, not the code's.
 */

#include "tests.h"

#include "m68k/ncr5380.h"

#include <string.h>

#define BLOCKS 1100u
#define ID 3u

/* Register 1, register 2, and what registers 4 and 5 say. */
#define I_DATA 0x01u
#define I_ATN 0x02u
#define I_SEL 0x04u
#define I_BSY 0x08u
#define I_ACK 0x10u
#define I_RST 0x80u
#define M_ARBITRATE 0x01u
#define M_DMA 0x02u
#define M_MONITOR 0x04u
#define M_END 0x08u
#define M_TARGET 0x40u
#define S_RST 0x80u
#define S_BSY 0x40u
#define S_REQ 0x20u
#define S_SEL 0x02u
#define S_PARITY 0x01u
#define T_END 0x80u
#define T_DRQ 0x40u
#define T_IRQ 0x10u
#define T_MATCH 0x08u
#define T_BUSY 0x04u
#define T_ATN 0x02u
#define T_ACK 0x01u

static uint8_t g_image[BLOCKS * SCSI_BLOCK];
static scsi_bus_t g_b;
static ncr5380_t g_n;
static uint32_t g_moved;
static uint32_t g_told; /* that a disk will be written */
static uint8_t g_data[300u * SCSI_BLOCK];
static uint32_t g_got;

static void t_moved(void *ctx)
{
    CHECK(ctx == &g_moved);
    g_moved++;
}

static void t_written(void *ctx, const emu_media_t *disk)
{
    CHECK(ctx == &g_told);
    CHECK(disk == &g_b.disk[ID].media);
    g_told++;
}

static uint32_t rd(uint32_t reg)
{
    return ncr5380_read(&g_n, reg);
}

static void wr(uint32_t reg, uint32_t v)
{
    ncr5380_write(&g_n, reg, (uint8_t)v);
}

static uint8_t image_byte(uint32_t i)
{
    return (uint8_t)(i * 7u + (i >> 9) * 13u + (i >> 17));
}

static void fresh(void)
{
    memset(&g_b, 0x5A, sizeof(g_b));
    memset(&g_n, 0x5A, sizeof(g_n));
    memset(g_b.disk, 0, sizeof(g_b.disk));
    for (uint32_t i = 0u; i < sizeof(g_image); i++) {
        g_image[i] = image_byte(i);
    }
    g_b.disk[ID].media.data = g_image;
    g_b.disk[ID].media.size = sizeof(g_image);
    g_b.written = t_written;
    g_b.ctx = &g_told;
    g_n.bus = &g_b;
    g_n.moved = t_moved;
    g_n.ctx = &g_moved;
    g_told = 0u;
    scsi_bus_init(&g_b);
    ncr5380_reset(&g_n);
}

static void waited(void)
{
    while (g_b.wait_us != 0u) {
        CHECK_EQ(rd(NCR5380_BUS) & (S_BSY | S_REQ), S_BSY);
        scsi_bus_go(&g_b);
        ncr5380_bus_moved(&g_n);
    }
}

/* The phase the target asks for, or 8: it does not. */
static uint32_t asks(void)
{
    const uint32_t v = rd(NCR5380_BUS);

    return ((v & S_REQ) != 0u) ? (v >> 2) & 7u : 8u;
}

static void put(uint32_t phase, uint32_t v, uint32_t more)
{
    CHECK_EQ(asks(), phase);
    wr(NCR5380_TARGET, phase);
    CHECK_EQ(rd(NCR5380_STATUS) & (T_MATCH | T_ACK), T_MATCH);
    wr(NCR5380_DATA, v);
    wr(NCR5380_INITIATOR, I_DATA | I_ACK | more);
    CHECK_EQ(rd(NCR5380_STATUS) & T_ACK, T_ACK);
    CHECK_EQ(rd(NCR5380_BUS) & S_REQ, 0u);
    wr(NCR5380_INITIATOR, more);
}

static uint32_t get(uint32_t phase)
{
    uint32_t v;

    CHECK_EQ(asks(), phase);
    wr(NCR5380_TARGET, phase);
    v = rd(NCR5380_DATA);
    wr(NCR5380_INITIATOR, I_ACK);
    CHECK_EQ(rd(NCR5380_BUS) & S_REQ, 0u);
    CHECK_EQ(rd(NCR5380_DATA), v); /* it stays for as long as ACK */
    wr(NCR5380_INITIATOR, 0u);
    return v;
}

static bool pick(uint32_t ids, uint32_t atn)
{
    wr(NCR5380_TARGET, 0u);
    wr(NCR5380_DATA, ids);
    wr(NCR5380_INITIATOR, I_DATA | I_SEL | atn);
    if ((rd(NCR5380_BUS) & S_BSY) == 0u) {
        wr(NCR5380_INITIATOR, 0u);
        return false;
    }
    CHECK_EQ(rd(NCR5380_BUS) & (S_SEL | S_REQ), S_SEL); /* it waits for SEL */
    wr(NCR5380_INITIATOR, atn);
    return true;
}

/* The end of every command: its status, and one message. */
static uint32_t finish(void)
{
    uint32_t status;

    waited();
    status = get(SCSI_STATUS);
    CHECK_EQ(get(SCSI_MESSAGE_IN), 0u);
    CHECK_EQ(rd(NCR5380_BUS) & (S_BSY | S_REQ), 0u);
    return status;
}

static uint32_t length(uint32_t op)
{
    return (op >= 0x20u && op < 0x60u) ? 10u : 6u;
}

/* A command, what the target gives put in g_data, or taken from there. */
static uint32_t command(const uint8_t *c)
{
    CHECK(pick(0x80u | 1u << ID, 0u));
    for (uint32_t i = 0u; i < length(c[0]); i++) {
        put(SCSI_COMMAND, c[i], 0u);
    }
    waited();
    for (g_got = 0u; asks() == SCSI_DATA_IN; g_got++) {
        g_data[g_got] = (uint8_t)get(SCSI_DATA_IN);
    }
    for (; asks() == SCSI_DATA_OUT; g_got++) {
        put(SCSI_DATA_OUT, g_data[g_got], 0u);
    }
    return finish();
}

static uint32_t six(uint32_t op, uint32_t lba, uint32_t n)
{
    const uint8_t c[6] = {(uint8_t)op,  (uint8_t)(lba >> 16), (uint8_t)(lba >> 8),
                          (uint8_t)lba, (uint8_t)n,           0u};

    return command(c);
}

static uint32_t ten(uint32_t op, uint32_t bits, uint32_t lba, uint32_t n)
{
    const uint8_t c[10] = {(uint8_t)op,         (uint8_t)bits,
                           (uint8_t)(lba >> 24), (uint8_t)(lba >> 16),
                           (uint8_t)(lba >> 8),  (uint8_t)lba,
                           0u,                   (uint8_t)(n >> 8),
                           (uint8_t)n,           0u};

    return command(c);
}

/* A command of six bytes, as far as what follows it. */
static void begin(uint32_t op, uint32_t lba, uint32_t n)
{
    CHECK(pick(0x80u | 1u << ID, 0u));
    put(SCSI_COMMAND, op, 0u);
    put(SCSI_COMMAND, lba >> 16, 0u);
    put(SCSI_COMMAND, lba >> 8, 0u);
    put(SCSI_COMMAND, lba, 0u);
    put(SCSI_COMMAND, n, 0u);
    put(SCSI_COMMAND, 0u, 0u);
}

/* The sense: key and code, and the block if it names one. */
static void sense(uint32_t key, uint32_t code, bool valid, uint32_t where)
{
    CHECK_EQ(six(0x03u, 0u, 255u), 0u);
    CHECK_EQ(g_got, 18u);
    CHECK_EQ(g_data[0], valid ? 0xF0u : 0x70u);
    CHECK_EQ(g_data[2], key);
    CHECK_EQ((uint32_t)g_data[3] << 24 | (uint32_t)g_data[4] << 16 |
                 (uint32_t)g_data[5] << 8 | g_data[6],
             where);
    CHECK_EQ(g_data[7], 10u);
    CHECK_EQ(g_data[12], code);
    CHECK_EQ(g_data[1] | g_data[8] | g_data[9] | g_data[10] | g_data[11] |
                 g_data[13] | g_data[14] | g_data[15] | g_data[16] | g_data[17],
             0u);
}

/* Past the attention every reset leaves. */
static void ready(void)
{
    fresh();
    CHECK_EQ(six(0x00u, 0u, 0u), 2u);
    CHECK_EQ(six(0x00u, 0u, 0u), 0u);
}

/* ------------------------------------------------------------------ */
/* Selection                                                           */
/* ------------------------------------------------------------------ */

static void test_select(void)
{
    static uint8_t other[SCSI_BLOCK * 2u];

    fresh();
    for (uint32_t id = 0u; id < 8u; id++) {
        if (id != ID) {
            CHECK(!pick(1u << id, 0u));
            CHECK(!pick(0x80u | 1u << id, 0u));
        }
    }
    CHECK(!pick(0u, 0u));
    CHECK(!pick(0x80u | 0x01u | 1u << ID, 0u)); /* three are nobody's */
    CHECK(pick(1u << ID, 0u)); /* one is allowed, without an arbitration */
    CHECK_EQ(asks(), SCSI_COMMAND);

    /* not with BSY on, nor with no data on the lines */
    fresh();
    wr(NCR5380_DATA, 1u << ID);
    wr(NCR5380_INITIATOR, I_DATA | I_SEL | I_BSY);
    CHECK(!g_b.bsy);
    CHECK_EQ(rd(NCR5380_BUS) & (S_BSY | S_SEL), S_BSY | S_SEL);
    wr(NCR5380_INITIATOR, I_SEL);
    CHECK(!g_b.bsy);
    wr(NCR5380_INITIATOR, I_SEL | I_DATA);
    CHECK(g_b.bsy);

    /* ACK before SEL has gone is not a byte's */
    wr(NCR5380_INITIATOR, I_SEL | I_DATA | I_ACK);
    wr(NCR5380_INITIATOR, I_SEL | I_DATA);
    CHECK_EQ(asks(), 8u);
    CHECK_EQ(g_b.wait_us, 0u);
    wr(NCR5380_INITIATOR, 0u);
    CHECK_EQ(asks(), SCSI_COMMAND);

    /* two disks, and the smallest there can be */
    fresh();
    g_b.disk[0].media.data = other;
    g_b.disk[0].media.size = SCSI_BLOCK - 1u;
    CHECK(!pick(0x81u, 0u));
    g_b.disk[0].media.size = SCSI_BLOCK;
    g_b.disk[0].attention = false;
    wr(NCR5380_INITIATOR, I_RST);
    wr(NCR5380_INITIATOR, 0u);
    CHECK(pick(0x81u, 0u));
    CHECK_EQ(g_b.id, 0u);
    for (uint32_t i = 0u; i < 6u; i++) {
        put(SCSI_COMMAND, 0u, 0u);
    }
    CHECK_EQ(finish(), 2u); /* it was reset with the rest */
    fresh();
    g_b.disk[7].media.data = other;
    g_b.disk[7].media.size = SCSI_BLOCK;
    CHECK(pick(0x80u, 0u));
    CHECK_EQ(g_b.id, 7u);
}

/* ------------------------------------------------------------------ */
/* The commands                                                        */
/* ------------------------------------------------------------------ */

static void test_inquiry(void)
{
    static const uint8_t k_lun[6] = {0x12u, 0x20u, 0u, 0u, 5u, 0u};

    fresh();
    /* it is answered with the attention still there, which it leaves */
    CHECK_EQ(six(0x12u, 0u, 255u), 0u);
    CHECK_EQ(g_got, 36u);
    CHECK_EQ(g_data[0], 0u); /* direct access, on this unit */
    CHECK_EQ(g_data[1], 0u); /* that stays */
    CHECK_EQ(g_data[2], 2u);
    CHECK_EQ(g_data[3], 2u);
    CHECK_EQ(g_data[4], 31u);
    CHECK_EQ(g_data[5] | g_data[6] | g_data[7], 0u);
    for (uint32_t i = 8u; i < 36u; i++) {
        CHECK(g_data[i] >= 0x20u && g_data[i] < 0x7Fu);
    }
    CHECK(memcmp(g_data + 8, "EMULATED", 8u) == 0);
    CHECK_EQ(six(0x12u, 0u, 5u), 0u);
    CHECK_EQ(g_got, 5u);
    CHECK_EQ(six(0x12u, 0u, 0u), 0u);
    CHECK_EQ(g_got, 0u);
    CHECK_EQ(command(k_lun), 0u);
    CHECK_EQ(g_got, 5u);
    CHECK_EQ(g_data[0], 0x7Fu);
    CHECK_EQ(six(0x12u, 0x010000u, 36u), 2u); /* a page of product data */
    sense(5u, 0x24u, false, 0u);
    CHECK_EQ(six(0x12u, 0x008000u, 36u), 2u);
    sense(5u, 0x24u, false, 0u);
    CHECK_EQ(six(0x00u, 0u, 0u), 2u);
    sense(6u, 0x29u, false, 0u);
}

static void test_sense(void)
{
    static const uint8_t k_lun[6] = {0x03u, 0x20u, 0u, 0u, 18u, 0u};
    static const uint8_t k_ready[6] = {0x00u, 0x20u, 0u, 0u, 0u, 0u};

    /* asked for before anything else, it says the reset, and that is said */
    fresh();
    sense(6u, 0x29u, false, 0u);
    sense(0u, 0u, false, 0u);
    CHECK_EQ(six(0x00u, 0u, 0u), 0u);

    /* a refusal's is kept until the next command */
    CHECK_EQ(six(0x02u, 0u, 0u), 2u);
    CHECK_EQ(six(0x12u, 0u, 5u), 0u);
    sense(0u, 0u, false, 0u);
    CHECK_EQ(ten(0x28u, 0u, BLOCKS + 5u, 1u), 2u);
    CHECK_EQ(six(0x12u, 0u, 5u), 0u);
    sense(0u, 0u, false, 0u);

    /* some of it: none is four */
    CHECK_EQ(six(0x02u, 0u, 0u), 2u);
    CHECK_EQ(six(0x03u, 0u, 0u), 0u);
    CHECK_EQ(g_got, 4u);
    CHECK_EQ(g_data[2], 5u);
    CHECK_EQ(six(0x03u, 0u, 1u), 0u);
    CHECK_EQ(g_got, 1u);

    /* ACK is no answer before there is a question */
    CHECK(pick(0x88u, 0u));
    for (uint32_t i = 0u; i < 6u; i++) {
        put(SCSI_COMMAND, (i == 0u) ? 0x08u : (i == 4u) ? 1u : 0u, 0u);
    }
    wr(NCR5380_INITIATOR, I_ACK);
    scsi_bus_go(&g_b);
    ncr5380_bus_moved(&g_n);
    CHECK_EQ(asks(), SCSI_DATA_IN);
    wr(NCR5380_INITIATOR, 0u);
    CHECK_EQ(get(SCSI_DATA_IN), image_byte(0u));
    CHECK_EQ(get(SCSI_DATA_IN), image_byte(1u));

    /* another unit has nothing, and this one's attention is not told there */
    fresh();
    CHECK_EQ(command(k_ready), 2u);
    CHECK_EQ(command(k_lun), 0u);
    CHECK_EQ(g_data[2], 5u);
    CHECK_EQ(g_data[12], 0x25u);
    CHECK_EQ(command(k_lun), 0u);
    CHECK_EQ(g_data[2], 5u);
    CHECK_EQ(g_data[12], 0x25u);
    sense(6u, 0x29u, false, 0u);
}

static bool same_blocks(uint32_t lba, uint32_t n)
{
    return g_got == n * SCSI_BLOCK &&
           memcmp(g_data, g_image + lba * SCSI_BLOCK, g_got) == 0;
}

static void test_read(void)
{
    ready();
    CHECK_EQ(g_b.read, 0u);
    CHECK_EQ(six(0x08u, 5u, 2u), 0u);
    CHECK(same_blocks(5u, 2u));
    CHECK_EQ(g_b.read, 2u);
    CHECK_EQ(six(0x08u, 0u, 1u), 0u);
    CHECK(same_blocks(0u, 1u));
    CHECK_EQ(six(0x08u, BLOCKS - 256u, 0u), 0u); /* none is 256 */
    CHECK(same_blocks(BLOCKS - 256u, 256u));
    CHECK_EQ(g_b.read, 259u);
    CHECK_EQ(six(0x08u, BLOCKS - 255u, 0u), 2u);
    CHECK_EQ(g_got, 0u);
    sense(5u, 0x21u, true, BLOCKS);
    CHECK_EQ(six(0x08u, BLOCKS + 1u, 1u), 2u);
    sense(5u, 0x21u, true, BLOCKS + 1u);
    CHECK_EQ(six(0x08u, 0x1FFFFFu, 1u), 2u);
    sense(5u, 0x21u, true, 0x1FFFFFu);

    CHECK_EQ(ten(0x28u, 0u, 1027u, 3u), 0u);
    CHECK(same_blocks(1027u, 3u));
    CHECK_EQ(ten(0x28u, 0u, 3u, 260u), 0u);
    CHECK(same_blocks(3u, 260u));
    CHECK_EQ(ten(0x28u, 0u, 3u, 0u), 0u); /* and here none is none */
    CHECK_EQ(g_got, 0u);
    CHECK_EQ(ten(0x28u, 0u, BLOCKS - 1u, 1u), 0u);
    CHECK(same_blocks(BLOCKS - 1u, 1u));
    CHECK_EQ(ten(0x28u, 0u, BLOCKS, 0u), 2u);
    sense(5u, 0x21u, true, BLOCKS);
    CHECK_EQ(ten(0x28u, 0u, 0xFFFFFFFFu, 2u), 2u);
    sense(5u, 0x21u, true, 0xFFFFFFFFu);
    CHECK_EQ(g_b.read, 259u + 264u);
    CHECK_EQ(g_told, 0u);

    CHECK_EQ(ten(0x25u, 0u, 0u, 0u), 0u);
    CHECK_EQ(g_got, 8u);
    CHECK_EQ((uint32_t)g_data[2] << 8 | g_data[3], BLOCKS - 1u);
    CHECK_EQ((uint32_t)g_data[6] << 8 | g_data[7], 512u);
    CHECK_EQ(g_data[0] | g_data[1] | g_data[4] | g_data[5], 0u);
}

static void test_write(void)
{
    ready();
    for (uint32_t i = 0u; i < sizeof(g_data); i++) {
        g_data[i] = (uint8_t)(i * 3u + (i >> 9) + 1u);
    }
    CHECK_EQ(six(0x0Au, 7u, 2u), 0u);
    CHECK(same_blocks(7u, 2u));
    CHECK_EQ(g_b.wrote, 2u);
    CHECK_EQ(g_told, 1u);
    CHECK_EQ(g_image[7u * SCSI_BLOCK - 1u], image_byte(7u * SCSI_BLOCK - 1u));
    CHECK_EQ(g_image[9u * SCSI_BLOCK], image_byte(9u * SCSI_BLOCK));
    CHECK_EQ(six(0x0Au, 20u, 0u), 0u);
    CHECK(same_blocks(20u, 256u));
    CHECK_EQ(ten(0x2Au, 0u, 1030u, 1u), 0u);
    CHECK(same_blocks(1030u, 1u));
    CHECK_EQ(ten(0x2Eu, 0u, 1050u, 2u), 0u);
    CHECK(same_blocks(1050u, 2u));
    CHECK_EQ(g_b.wrote, 261u);
    CHECK_EQ(g_told, 4u);
    CHECK_EQ(ten(0x2Au, 0u, 1050u, 0u), 0u);
    CHECK_EQ(g_got, 0u);
    CHECK_EQ(ten(0x2Au, 0u, BLOCKS - 1u, 2u), 2u);
    CHECK_EQ(g_got, 0u);
    sense(5u, 0x21u, true, BLOCKS);
    CHECK_EQ(g_told, 4u);
    CHECK_EQ(g_b.read, 0u);

    g_b.disk[ID].media.read_only = true;
    CHECK_EQ(six(0x0Au, 7u, 2u), 2u);
    CHECK_EQ(g_got, 0u);
    sense(7u, 0x27u, false, 0u);
    CHECK_EQ(six(0x04u, 0u, 0u), 2u);
    sense(7u, 0x27u, false, 0u);
    CHECK_EQ(g_told, 4u);

    /* nobody to tell */
    ready();
    g_b.written = NULL;
    CHECK_EQ(six(0x0Au, 7u, 1u), 0u);
    CHECK(same_blocks(7u, 1u));
}

static void test_others(void)
{
    static const uint8_t k_good[] = {0x00u, 0x01u, 0x04u, 0x16u, 0x17u, 0x1Bu,
                                     0x1Du, 0x1Eu, 0x15u, 0x0Bu, 0x2Bu, 0x35u};

    ready();
    for (uint32_t op = 0u; op < 256u; op++) {
        bool good = false;

        for (uint32_t i = 0u; i < sizeof(k_good); i++) {
            good = good || k_good[i] == op;
        }
        if (good) {
            CHECK_EQ(ten(op, 0u, 0u, 0u), 0u);
            CHECK_EQ(g_got, 0u);
        } else if (op != 0x03u && op != 0x08u && op != 0x0Au && op != 0x12u &&
                   op != 0x1Au && op != 0x25u && op != 0x28u && op != 0x2Au &&
                   op != 0x2Eu && op != 0x2Fu) {
            CHECK_EQ(ten(op, 0u, 0u, 0u), 2u);
            CHECK_EQ(g_got, 0u);
            sense(5u, 0x20u, false, 0u);
        }
    }
    CHECK_EQ(six(0x04u, 0x100000u, 0u), 2u); /* with a list of defects */
    sense(5u, 0x24u, false, 0u);
    CHECK_EQ(six(0x1Du, 0x040000u, 0u), 0u);
    CHECK_EQ(six(0x1Du, 0x000001u, 0u), 2u); /* a list, by either byte */
    sense(5u, 0x24u, false, 0u);
    CHECK_EQ(six(0x1Du, 0x000000u, 1u), 2u);
    sense(5u, 0x24u, false, 0u);
    CHECK_EQ(six(0x0Bu, BLOCKS - 1u, 0u), 0u);
    CHECK_EQ(six(0x0Bu, BLOCKS, 0u), 2u);
    sense(5u, 0x21u, true, BLOCKS);
    CHECK_EQ(ten(0x2Bu, 0u, BLOCKS - 1u, 0u), 0u);
    CHECK_EQ(ten(0x2Bu, 0u, BLOCKS, 0u), 2u);
    sense(5u, 0x21u, true, BLOCKS);
    CHECK_EQ(ten(0x2Fu, 0u, BLOCKS - 3u, 3u), 0u);
    CHECK_EQ(g_got, 0u);
    CHECK_EQ(ten(0x2Fu, 0u, BLOCKS - 3u, 4u), 2u);
    sense(5u, 0x21u, true, BLOCKS);
    CHECK_EQ(ten(0x2Fu, 2u, 0u, 1u), 2u); /* against the initiator's bytes */
    sense(5u, 0x24u, false, 0u);
}

static void test_mode(void)
{
    static const uint32_t k_cylinders = BLOCKS / (16u * 63u);

    ready();
    CHECK_EQ(six(0x1Au, 0x003F00u, 255u), 0u);
    CHECK_EQ(g_got, 4u + 8u + 24u + 24u);
    CHECK_EQ(g_data[0], g_got - 1u);
    CHECK_EQ(g_data[1] | g_data[2], 0u);
    CHECK_EQ(g_data[3], 8u);
    CHECK_EQ(g_data[4], 0u);
    CHECK_EQ((uint32_t)g_data[5] << 16 | (uint32_t)g_data[6] << 8 | g_data[7],
             BLOCKS);
    CHECK_EQ((uint32_t)g_data[8] << 24 | (uint32_t)g_data[9] << 16 |
                 (uint32_t)g_data[10] << 8 | g_data[11],
             512u);
    /* the format: tracks a zone, sectors a track, bytes a sector */
    CHECK_EQ(g_data[12], 3u);
    CHECK_EQ(g_data[13], 22u);
    CHECK_EQ((uint32_t)g_data[14] << 8 | g_data[15], 16u);
    CHECK_EQ((uint32_t)g_data[22] << 8 | g_data[23], 63u);
    CHECK_EQ((uint32_t)g_data[24] << 8 | g_data[25], 512u);
    CHECK_EQ((uint32_t)g_data[26] << 8 | g_data[27], 1u);
    CHECK_EQ(g_data[32], 0x40u);
    /* and the geometry: cylinders, heads, turns a minute */
    CHECK_EQ(g_data[36], 4u);
    CHECK_EQ(g_data[37], 22u);
    CHECK_EQ((uint32_t)g_data[38] << 16 | (uint32_t)g_data[39] << 8 | g_data[40],
             k_cylinders);
    CHECK_EQ(g_data[41], 16u);
    CHECK_EQ((uint32_t)g_data[56] << 8 | g_data[57], 3600u);

    /* no descriptor; each page alone, and none; what may be changed */
    CHECK_EQ(six(0x1Au, 0x080400u, 255u), 0u);
    CHECK_EQ(g_got, 28u);
    CHECK_EQ(g_data[0], 27u);
    CHECK_EQ(g_data[3], 0u);
    CHECK_EQ(g_data[4], 4u);
    CHECK_EQ(g_data[9], 16u);
    CHECK_EQ(six(0x1Au, 0x080300u, 255u), 0u);
    CHECK_EQ(g_got, 28u);
    CHECK_EQ(g_data[4], 3u);
    CHECK_EQ(six(0x1Au, 0x000000u, 255u), 0u);
    CHECK_EQ(g_got, 12u);
    CHECK_EQ(six(0x1Au, 0x000000u, 4u), 0u);
    CHECK_EQ(g_got, 4u);
    CHECK_EQ(g_data[0], 11u); /* as long as it would have been */
    CHECK_EQ(six(0x1Au, 0x084300u, 255u), 0u);
    CHECK_EQ(g_got, 28u);
    CHECK_EQ(g_data[4], 3u);
    CHECK_EQ(g_data[5], 22u);
    for (uint32_t i = 6u; i < 28u; i++) {
        CHECK_EQ(g_data[i], 0u);
    }
    CHECK_EQ(six(0x1Au, 0x088300u, 255u), 0u); /* the default is the same */
    CHECK_EQ(g_data[7], 16u);
    CHECK_EQ(six(0x1Au, 0x08C300u, 255u), 2u); /* and saved there is none */
    sense(5u, 0x24u, false, 0u);
    for (uint32_t page = 0u; page < 0x3Fu; page++) {
        const bool has = page == 0u || page == 3u || page == 4u;

        CHECK_EQ(six(0x1Au, 0x080000u | page << 8, 255u), has ? 0u : 2u);
    }
    g_b.disk[ID].media.read_only = true;
    CHECK_EQ(six(0x1Au, 0u, 255u), 0u);
    CHECK_EQ(g_data[2], 0x80u);

    /* more blocks than three bytes count */
    g_b.disk[ID].media.size = 0xFFFFFE00u;
    CHECK_EQ(six(0x1Au, 0u, 255u), 0u);
    CHECK_EQ((uint32_t)g_data[4] << 24 | (uint32_t)g_data[5] << 16 |
                 (uint32_t)g_data[6] << 8 | g_data[7],
             0x7FFFFFu);
    CHECK_EQ(six(0x1Au, 0x080400u, 255u), 0u);
    CHECK_EQ((uint32_t)g_data[6] << 16 | (uint32_t)g_data[7] << 8 | g_data[8],
             0x7FFFFFu / (16u * 63u));

    /* MODE SELECT: blocks of 512, and no others */
    ready();
    memset(g_data, 0, 64u);
    CHECK_EQ(six(0x15u, 0u, 4u), 0u);
    CHECK_EQ(g_got, 4u);
    g_data[3] = 8u;
    g_data[10] = 2u;
    CHECK_EQ(six(0x15u, 0u, 12u), 0u);
    CHECK_EQ(g_got, 12u);
    g_data[8] = 1u; /* reserved */
    CHECK_EQ(six(0x15u, 0u, 36u), 0u);
    g_data[9] = 1u;
    CHECK_EQ(six(0x15u, 0u, 12u), 2u);
    sense(5u, 0x26u, false, 0u);
    memset(g_data, 0, 64u);
    g_data[3] = 8u;
    g_data[10] = 4u;
    CHECK_EQ(six(0x15u, 0u, 12u), 2u);
    sense(5u, 0x26u, false, 0u);
    memset(g_data, 0, 64u);
    g_data[3] = 8u; /* longer than what came */
    g_data[10] = 2u;
    CHECK_EQ(six(0x15u, 0u, 11u), 2u);
    CHECK_EQ(g_got, 11u);
    CHECK_EQ(six(0x15u, 0u, 3u), 2u);
    sense(5u, 0x26u, false, 0u);
    CHECK_EQ(g_b.wrote, 0u);
}

/* ------------------------------------------------------------------ */
/* Messages                                                            */
/* ------------------------------------------------------------------ */

static void ready_command(void)
{
    for (uint32_t i = 0u; i < 6u; i++) {
        put(SCSI_COMMAND, 0u, 0u);
    }
}

static void test_messages(void)
{
    /* IDENTIFY says the unit, whatever the command does */
    ready();
    CHECK(pick(0x88u, I_ATN));
    CHECK_EQ(rd(NCR5380_STATUS) & T_ATN, T_ATN);
    put(SCSI_MESSAGE_OUT, 0x80u, 0u);
    put(SCSI_COMMAND, 0u, 0u);
    put(SCSI_COMMAND, 0x20u, 0u);
    for (uint32_t i = 0u; i < 4u; i++) {
        put(SCSI_COMMAND, 0u, 0u);
    }
    CHECK_EQ(finish(), 0u);
    CHECK(pick(0x88u, I_ATN));
    put(SCSI_MESSAGE_OUT, 0xC1u, 0u);
    ready_command();
    CHECK_EQ(finish(), 2u);
    CHECK_EQ(six(0x00u, 0u, 0u), 0u); /* and that was that connection's */

    /* for as long as ATN is on there are more; NO OPERATION is one */
    CHECK(pick(0x88u, I_ATN));
    put(SCSI_MESSAGE_OUT, 0x80u, I_ATN);
    put(SCSI_MESSAGE_OUT, 0x08u, 0u);
    ready_command();
    CHECK_EQ(finish(), 0u);

    /* ABORT */
    CHECK(pick(0x88u, I_ATN));
    put(SCSI_MESSAGE_OUT, 0x06u, 0u);
    CHECK_EQ(rd(NCR5380_BUS) & (S_BSY | S_REQ), 0u);
    CHECK_EQ(six(0x00u, 0u, 0u), 0u);

    /* BUS DEVICE RESET, after an error that nobody asked about */
    CHECK_EQ(six(0x02u, 0u, 0u), 2u);
    CHECK(pick(0x88u, I_ATN));
    put(SCSI_MESSAGE_OUT, 0x0Cu, 0u);
    CHECK_EQ(rd(NCR5380_BUS) & (S_BSY | S_REQ), 0u);
    sense(6u, 0x29u, false, 0u);
    CHECK_EQ(six(0x00u, 0u, 0u), 0u);

    /* an extended one, a synchronous transfer's: heard out, and refused */
    CHECK(pick(0x88u, I_ATN));
    put(SCSI_MESSAGE_OUT, 0x80u, I_ATN);
    put(SCSI_MESSAGE_OUT, 1u, I_ATN);
    put(SCSI_MESSAGE_OUT, 3u, I_ATN);
    put(SCSI_MESSAGE_OUT, 1u, I_ATN);
    put(SCSI_MESSAGE_OUT, 50u, I_ATN);
    put(SCSI_MESSAGE_OUT, 8u, 0u);
    CHECK_EQ(get(SCSI_MESSAGE_IN), 7u);
    ready_command();
    CHECK_EQ(finish(), 0u);

    /* its length of 0 is 256; and with ATN on again there is another */
    CHECK(pick(0x88u, I_ATN));
    put(SCSI_MESSAGE_OUT, 1u, I_ATN);
    put(SCSI_MESSAGE_OUT, 0u, I_ATN);
    for (uint32_t i = 0u; i < 256u; i++) {
        put(SCSI_MESSAGE_OUT, i, I_ATN);
    }
    CHECK_EQ(asks(), SCSI_MESSAGE_IN);
    CHECK(g_b.written == t_written); /* which is behind the buffer */
    wr(NCR5380_INITIATOR, I_ACK | I_ATN);
    wr(NCR5380_INITIATOR, I_ATN);
    put(SCSI_MESSAGE_OUT, 0x80u, 0u);
    ready_command();
    CHECK_EQ(finish(), 0u);
}

/* ------------------------------------------------------------------ */
/* The chip's registers                                                */
/* ------------------------------------------------------------------ */

static uint32_t ones(uint32_t v)
{
    uint32_t n = 0u;

    for (; v != 0u; v &= v - 1u) {
        n++;
    }
    return n;
}

static void test_registers(void)
{
    fresh();
    for (uint32_t i = 0u; i < 8u; i++) {
        CHECK_EQ(rd(i), (i == NCR5380_BUS) ? S_PARITY
                        : (i == NCR5380_STATUS) ? T_MATCH
                                                : 0u);
    }
    /* its own data on the lines, and the parity that makes them odd */
    wr(NCR5380_INITIATOR, I_DATA);
    for (uint32_t v = 0u; v < 256u; v++) {
        wr(NCR5380_DATA, v);
        CHECK_EQ(rd(NCR5380_DATA), v);
        CHECK_EQ(rd(NCR5380_BUS), (ones(v) & 1u) ^ 1u);
    }
    wr(NCR5380_INITIATOR, 0u);
    CHECK_EQ(rd(NCR5380_DATA), 0u);
    /* but not when the phase is another, nor an input one (3.1) */
    wr(NCR5380_INITIATOR, I_DATA);
    for (uint32_t phase = 0u; phase < 8u; phase++) {
        wr(NCR5380_TARGET, phase | 0xF0u);
        CHECK_EQ(rd(NCR5380_TARGET), phase);
        CHECK_EQ(rd(NCR5380_DATA), (phase == 0u) ? 0xFFu : 0u);
        CHECK_EQ(rd(NCR5380_STATUS), (phase == 0u) ? T_MATCH : 0u);
    }
    /* as a target it drives them whatever, and the phase with them */
    wr(NCR5380_MODE, M_TARGET);
    for (uint32_t phase = 0u; phase < 16u; phase++) {
        wr(NCR5380_TARGET, phase);
        CHECK_EQ(rd(NCR5380_DATA), 0xFFu);
        CHECK_EQ(rd(NCR5380_BUS), phase << 2 | S_PARITY);
        CHECK_EQ(rd(NCR5380_STATUS), T_MATCH);
    }
    wr(NCR5380_INITIATOR, I_ATN | I_ACK); /* an initiator's */
    CHECK_EQ(rd(NCR5380_STATUS), T_MATCH);
    wr(NCR5380_MODE, 0u);
    wr(NCR5380_TARGET, 0u);
    CHECK_EQ(rd(NCR5380_STATUS), T_MATCH | T_ATN | T_ACK);
    CHECK_EQ(rd(NCR5380_BUS), S_PARITY);
    wr(NCR5380_INITIATOR, 0u);
    CHECK_EQ(g_b.wait_us, 0u); /* and it was nobody's */

    /* each bit of the two that have them, one by one */
    for (uint32_t i = 0u; i < 7u; i++) {
        wr(NCR5380_INITIATOR, 1u << i);
        CHECK_EQ(rd(NCR5380_INITIATOR), (1u << i) & 0x1Fu); /* 5, 6: a test's */
    }
    wr(NCR5380_INITIATOR, 0u);
    for (uint32_t i = 2u; i < 8u; i++) {
        wr(NCR5380_MODE, 1u << i);
        CHECK_EQ(rd(NCR5380_MODE), 1u << i);
    }
    wr(NCR5380_MODE, M_DMA); /* it cannot be set while BSY is off */
    CHECK_EQ(rd(NCR5380_MODE), 0u);
}

/* The machine is told of whatever may move a wire. */
static void test_told(void)
{
    uint32_t n;

    ready();
    begin(0x12u, 0u, 1u);
    n = g_moved;
    (void)rd(NCR5380_STATUS);
    CHECK_EQ(g_moved, n);
    (void)rd(NCR5380_RESET);
    CHECK_EQ(g_moved, n + 1u);
    ncr5380_bus_moved(&g_n);
    CHECK_EQ(g_moved, n + 2u);
    wr(NCR5380_TARGET, SCSI_DATA_IN);
    CHECK_EQ(g_moved, n + 3u);
    wr(NCR5380_MODE, M_DMA);
    wr(NCR5380_RESET, 0u);
    CHECK_EQ(g_moved, n + 5u);
    (void)ncr5380_take(&g_n, true);
    CHECK_EQ(g_moved, n + 6u);
    ncr5380_reset(&g_n);
    CHECK_EQ(g_moved, n + 7u);
}

/* 4.2 of the sheet, with nobody else on the bus: won at once. */
static void test_arbitration(void)
{
    fresh();
    wr(NCR5380_DATA, 0x80u);
    wr(NCR5380_MODE, M_ARBITRATE);
    CHECK_EQ(rd(NCR5380_INITIATOR), 0x40u);
    CHECK_EQ(rd(NCR5380_DATA), 0x80u);
    CHECK_EQ(rd(NCR5380_BUS), S_BSY);
    wr(NCR5380_INITIATOR, I_SEL);
    CHECK_EQ(rd(NCR5380_INITIATOR), 0x40u | I_SEL);
    CHECK_EQ(rd(NCR5380_BUS), S_BSY | S_SEL);
    CHECK(!g_b.bsy);
    wr(NCR5380_INITIATOR, I_SEL | I_BSY | I_DATA);
    wr(NCR5380_DATA, 0x88u);
    wr(NCR5380_MODE, 0u);
    CHECK_EQ(rd(NCR5380_INITIATOR), I_SEL | I_BSY | I_DATA);
    CHECK(!g_b.bsy);
    wr(NCR5380_INITIATOR, I_SEL | I_DATA);
    CHECK(g_b.bsy);
    wr(NCR5380_INITIATOR, 0u);
    CHECK_EQ(asks(), SCSI_COMMAND);
    wr(NCR5380_MODE, M_ARBITRATE); /* on a bus that is not free it waits */
    CHECK_EQ(rd(NCR5380_INITIATOR), 0u);
    fresh();
    wr(NCR5380_INITIATOR, I_SEL);
    wr(NCR5380_MODE, M_ARBITRATE);
    CHECK_EQ(rd(NCR5380_INITIATOR), I_SEL);
}

static void test_bus_reset(void)
{
    ready();
    CHECK(pick(0x88u, 0u));
    put(SCSI_COMMAND, 0x08u, 0u);
    wr(NCR5380_MODE, M_MONITOR);
    wr(NCR5380_BUS, 0x80u);
    CHECK_EQ(rd(NCR5380_STATUS) & T_IRQ, 0u);
    wr(NCR5380_INITIATOR, I_RST | I_DATA | I_SEL);
    CHECK_EQ(rd(NCR5380_INITIATOR), I_RST);
    CHECK_EQ(rd(NCR5380_BUS), S_RST | S_PARITY);
    CHECK_EQ(rd(NCR5380_STATUS), T_IRQ | T_MATCH);
    CHECK_EQ(rd(NCR5380_MODE), 0u);
    CHECK_EQ(rd(NCR5380_TARGET), 0u);
    CHECK_EQ(g_n.enable, 0u);
    /* every register but that bit is held */
    wr(NCR5380_MODE, M_MONITOR);
    wr(NCR5380_TARGET, 5u);
    wr(NCR5380_DATA, 0xFFu);
    CHECK_EQ(rd(NCR5380_MODE), 0u);
    CHECK_EQ(rd(NCR5380_TARGET), 0u);
    CHECK_EQ(rd(NCR5380_RESET), 0u);
    CHECK_EQ(rd(NCR5380_STATUS), T_MATCH); /* the interrupt is gone... */
    wr(NCR5380_INITIATOR, I_RST);
    CHECK_EQ(rd(NCR5380_STATUS), T_MATCH); /* ...and was the edge's */
    wr(NCR5380_INITIATOR, 0u);
    CHECK_EQ(rd(NCR5380_BUS), S_PARITY);
    wr(NCR5380_INITIATOR, I_DATA);
    CHECK_EQ(rd(NCR5380_DATA), 0u);
    wr(NCR5380_INITIATOR, 0u);
    CHECK_EQ(six(0x00u, 0u, 0u), 2u); /* and every disk will say so */

    /* it takes the bus from a disk that is looking for its place, and the
     * sense from one that has some */
    CHECK_EQ(ten(0x28u, 0u, BLOCKS + 1u, 1u), 2u);
    wr(NCR5380_INITIATOR, I_RST);
    wr(NCR5380_INITIATOR, 0u);
    sense(6u, 0x29u, false, 0u);
    CHECK(pick(0x88u, 0u));
    for (uint32_t i = 0u; i < 6u; i++) {
        put(SCSI_COMMAND, (i == 0u) ? 0x08u : (i == 4u) ? 1u : 0u, 0u);
    }
    CHECK(g_b.wait_us != 0u);
    wr(NCR5380_INITIATOR, I_RST);
    CHECK_EQ(g_b.wait_us, 0u);
    CHECK(!g_b.bsy);
    scsi_bus_go(&g_b);
    CHECK(!g_b.req);
}

/* ------------------------------------------------------------------ */
/* DMA: section 8 of the sheet                                         */
/* ------------------------------------------------------------------ */

static void test_receive(void)
{
    ready();
    (void)rd(NCR5380_RESET);
    begin(0x08u, 4u, 1u);
    /* started before the disk is there: nothing to give yet */
    wr(NCR5380_TARGET, SCSI_DATA_IN);
    wr(NCR5380_MODE, M_DMA | M_END);
    wr(NCR5380_RESET, 0u);
    CHECK_EQ(rd(NCR5380_STATUS), 0u);
    CHECK_EQ(ncr5380_take(&g_n, false), 0u); /* and taking it does nothing */
    waited();
    for (uint32_t i = 0u; i < SCSI_BLOCK; i++) {
        const uint32_t want = image_byte(4u * SCSI_BLOCK + i);
        const bool last = i == SCSI_BLOCK - 1u;

        CHECK_EQ(rd(NCR5380_STATUS), T_DRQ | T_MATCH | T_ACK);
        wr(NCR5380_BUS, 0u); /* which has nothing to do with it */
        CHECK_EQ(rd(NCR5380_BUS) & S_REQ, 0u);
        CHECK_EQ(rd(NCR5380_INPUT), want);
        CHECK_EQ(ncr5380_take(&g_n, last), want);
    }
    /* the channel said the last, and the phase is another besides */
    CHECK_EQ(rd(NCR5380_STATUS), T_END | T_IRQ);
    CHECK_EQ(asks(), SCSI_STATUS);
    CHECK_EQ(rd(NCR5380_RESET), 0u);
    CHECK_EQ(rd(NCR5380_STATUS), T_END); /* until the mode is left */
    (void)ncr5380_take(&g_n, false);
    CHECK_EQ(rd(NCR5380_STATUS), T_END);
    wr(NCR5380_MODE, 0u);
    CHECK_EQ(rd(NCR5380_STATUS), 0u);
    CHECK_EQ(finish(), 0u);

    /* no end said: the phase alone interrupts */
    begin(0x08u, 4u, 1u);
    waited();
    wr(NCR5380_TARGET, SCSI_DATA_IN);
    wr(NCR5380_MODE, M_DMA | M_END);
    wr(NCR5380_RESET, 0u);
    for (uint32_t i = 0u; i < SCSI_BLOCK; i++) {
        CHECK_EQ(rd(NCR5380_STATUS), T_DRQ | T_MATCH | T_ACK);
        (void)ncr5380_take(&g_n, false);
    }
    CHECK_EQ(rd(NCR5380_STATUS), T_IRQ);
    (void)rd(NCR5380_RESET);
    CHECK_EQ(rd(NCR5380_STATUS), 0u); /* once */
    wr(NCR5380_TARGET, SCSI_STATUS);
    CHECK_EQ(rd(NCR5380_STATUS), T_DRQ | T_MATCH | T_ACK); /* its byte, then */
    wr(NCR5380_MODE, 0u);
    CHECK_EQ(asks(), SCSI_MESSAGE_IN);
    CHECK_EQ(get(SCSI_MESSAGE_IN), 0u);

    /* the end in the middle: no more is taken, and the rest is there for a
     * second transfer; the interrupt is the mode's to have */
    begin(0x08u, 4u, 1u);
    waited();
    wr(NCR5380_TARGET, SCSI_DATA_IN);
    for (uint32_t i = 0u; i < 2u; i++) {
        wr(NCR5380_MODE, M_DMA | (i == 0u ? M_END : M_ARBITRATE));
        wr(NCR5380_RESET, 0u);
        for (uint32_t j = 0u; j < 100u; j++) {
            CHECK_EQ(ncr5380_take(&g_n, j == 99u),
                     image_byte(4u * SCSI_BLOCK + 100u * i + j));
        }
        CHECK_EQ(rd(NCR5380_STATUS), T_END | T_MATCH | (i == 0u ? T_IRQ : 0u));
        CHECK_EQ(asks(), SCSI_DATA_IN);
        (void)rd(NCR5380_RESET);
        wr(NCR5380_MODE, 0u);
    }
    /* left with a byte in hand, its handshake ends and it is in the latch */
    wr(NCR5380_MODE, M_DMA);
    wr(NCR5380_RESET, 0u);
    CHECK_EQ(rd(NCR5380_STATUS), T_DRQ | T_MATCH | T_ACK);
    wr(NCR5380_MODE, 0u);
    CHECK_EQ(rd(NCR5380_STATUS), T_MATCH);
    CHECK_EQ(rd(NCR5380_INPUT), image_byte(4u * SCSI_BLOCK + 200u));
    CHECK_EQ(get(SCSI_DATA_IN), image_byte(4u * SCSI_BLOCK + 201u));

    /* neither start does anything without the mode, nor a target's */
    wr(NCR5380_RESET, 0u);
    CHECK_EQ(rd(NCR5380_STATUS), T_MATCH);
    wr(NCR5380_STATUS, 0u);
    CHECK_EQ(rd(NCR5380_STATUS), T_MATCH);
    wr(NCR5380_MODE, M_DMA);
    wr(NCR5380_INPUT, 0u);
    CHECK_EQ(rd(NCR5380_STATUS), T_MATCH);
    wr(NCR5380_MODE, M_DMA | M_TARGET);
    wr(NCR5380_RESET, 0u);
    CHECK_EQ(rd(NCR5380_STATUS) & T_DRQ, 0u);
}

static void test_send(void)
{
    ready();
    (void)rd(NCR5380_RESET);
    begin(0x0Au, 9u, 1u);
    wr(NCR5380_TARGET, SCSI_DATA_OUT);
    wr(NCR5380_INITIATOR, I_DATA);
    wr(NCR5380_MODE, M_DMA | M_END);
    ncr5380_give(&g_n, 0x11u, false); /* nobody asked */
    CHECK_EQ(asks(), SCSI_DATA_OUT);
    wr(NCR5380_STATUS, 0u);
    for (uint32_t i = 0u; i < SCSI_BLOCK; i++) {
        CHECK_EQ(rd(NCR5380_STATUS), T_DRQ | T_MATCH);
        wr(NCR5380_BUS, 0u); /* which has nothing to do with it */
        ncr5380_give(&g_n, (uint8_t)(i * 5u + 1u), i == SCSI_BLOCK - 1u);
    }
    CHECK_EQ(rd(NCR5380_STATUS), T_END | T_IRQ | T_MATCH);
    (void)rd(NCR5380_RESET);
    ncr5380_give(&g_n, 0x11u, false);
    CHECK(g_b.wait_us != 0u);
    scsi_bus_go(&g_b);
    ncr5380_bus_moved(&g_n);
    CHECK_EQ(rd(NCR5380_STATUS), T_END | T_IRQ); /* its status, for data */
    (void)rd(NCR5380_RESET);
    wr(NCR5380_MODE, 0u);
    wr(NCR5380_INITIATOR, 0u);
    CHECK_EQ(finish(), 0u);
    for (uint32_t i = 0u; i < SCSI_BLOCK; i++) {
        CHECK_EQ(g_image[9u * SCSI_BLOCK + i], (uint8_t)(i * 5u + 1u));
    }

    /* the end in the middle, and nothing after it goes */
    begin(0x0Au, 9u, 1u);
    wr(NCR5380_TARGET, SCSI_DATA_OUT);
    wr(NCR5380_INITIATOR, I_DATA);
    for (uint32_t i = 0u; i < 2u; i++) {
        wr(NCR5380_MODE, M_DMA);
        wr(NCR5380_STATUS, 0u);
        for (uint32_t j = 0u; j < SCSI_BLOCK / 2u; j++) {
            ncr5380_give(&g_n, (uint8_t)(j + i), j == SCSI_BLOCK / 2u - 1u);
        }
        CHECK_EQ(rd(NCR5380_STATUS), T_END | T_MATCH);
        ncr5380_give(&g_n, 0xEEu, false);
        wr(NCR5380_MODE, 0u);
        CHECK_EQ(asks(), (i == 0u) ? SCSI_DATA_OUT : 8u);
    }
    wr(NCR5380_INITIATOR, 0u);
    CHECK_EQ(finish(), 0u);
    for (uint32_t i = 0u; i < SCSI_BLOCK; i++) {
        CHECK_EQ(g_image[9u * SCSI_BLOCK + i],
                 (uint8_t)(i % (SCSI_BLOCK / 2u) + i / (SCSI_BLOCK / 2u)));
    }

    /* one byte is asked for ahead of the target: no end was said, so there
     * is one more than it takes */
    begin(0x15u, 0u, 4u);
    wr(NCR5380_TARGET, SCSI_DATA_OUT);
    wr(NCR5380_INITIATOR, I_DATA);
    wr(NCR5380_MODE, M_DMA);
    wr(NCR5380_STATUS, 0u);
    for (uint32_t i = 0u; i < 4u; i++) {
        CHECK_EQ(rd(NCR5380_STATUS) & (T_DRQ | T_IRQ), T_DRQ);
        ncr5380_give(&g_n, 0u, false);
    }
    CHECK_EQ(rd(NCR5380_STATUS), T_DRQ | T_IRQ);
    ncr5380_give(&g_n, 0x77u, false); /* which waits for the phase */
    CHECK_EQ(rd(NCR5380_STATUS), T_IRQ);
    CHECK_EQ(asks(), SCSI_STATUS);
    (void)rd(NCR5380_RESET);
    wr(NCR5380_MODE, 0u);
    wr(NCR5380_INITIATOR, 0u);
    CHECK_EQ(finish(), 0u);

    /* started where the phase is not the one, it interrupts at the next */
    begin(0x12u, 0u, 2u);
    wr(NCR5380_TARGET, SCSI_DATA_OUT);
    wr(NCR5380_MODE, M_DMA);
    wr(NCR5380_STATUS, 0u);
    ncr5380_give(&g_n, 0x77u, false);
    CHECK_EQ(asks(), SCSI_DATA_IN);
    CHECK_EQ(rd(NCR5380_STATUS) & T_DRQ, 0u);
    wr(NCR5380_MODE, 0u);
    CHECK_EQ(get(SCSI_DATA_IN), 0u);
    CHECK_EQ(get(SCSI_DATA_IN), 0u);
    CHECK_EQ(finish(), 0u);
}

/* ------------------------------------------------------------------ */
/* The other interrupts                                                */
/* ------------------------------------------------------------------ */

static void test_watch(void)
{
    /* BSY going, with DMA running or not (10.6) */
    ready();
    (void)rd(NCR5380_RESET);
    CHECK(pick(0x88u, 0u));
    wr(NCR5380_MODE, M_MONITOR);
    CHECK_EQ(rd(NCR5380_STATUS), 0u);
    ready_command();
    waited();
    CHECK_EQ(get(SCSI_STATUS), 0u);
    wr(NCR5380_TARGET, SCSI_MESSAGE_IN);
    wr(NCR5380_MODE, M_MONITOR | M_DMA);
    wr(NCR5380_RESET, 0u);
    CHECK_EQ(rd(NCR5380_STATUS), T_DRQ | T_MATCH | T_ACK);
    wr(NCR5380_INITIATOR, I_DATA);
    CHECK_EQ(ncr5380_take(&g_n, false), 0u);
    CHECK_EQ(rd(NCR5380_BUS) & S_BSY, 0u);
    CHECK_EQ(rd(NCR5380_STATUS), T_IRQ | T_BUSY);
    CHECK_EQ(rd(NCR5380_MODE), M_MONITOR);
    CHECK_EQ(rd(NCR5380_INITIATOR), 0u); /* it lets go of the bus */
    (void)rd(NCR5380_RESET);
    CHECK_EQ(rd(NCR5380_STATUS), T_BUSY); /* once; and still off */
    wr(NCR5380_MODE, 0u);
    CHECK_EQ(rd(NCR5380_STATUS), T_BUSY);
    (void)rd(NCR5380_RESET);
    CHECK_EQ(rd(NCR5380_STATUS), 0u);

    /* off since before it looked: no edge */
    fresh();
    wr(NCR5380_MODE, M_MONITOR);
    CHECK_EQ(rd(NCR5380_STATUS), T_MATCH | T_BUSY);
    wr(NCR5380_MODE, 0u);
    (void)rd(NCR5380_RESET);
    wr(NCR5380_TARGET, 1u);

    /* unwatched, nothing */
    wr(NCR5380_INITIATOR, I_BSY);
    wr(NCR5380_INITIATOR, 0u);
    CHECK_EQ(rd(NCR5380_STATUS), 0u);
    wr(NCR5380_INITIATOR, I_BSY);
    wr(NCR5380_MODE, M_MONITOR);
    CHECK_EQ(rd(NCR5380_STATUS), 0u);
    wr(NCR5380_INITIATOR, 0u);
    CHECK_EQ(rd(NCR5380_STATUS), T_IRQ | T_BUSY);

    /* its own address with SEL, and BSY off (10.1) */
    fresh();
    wr(NCR5380_BUS, 0x40u);
    wr(NCR5380_DATA, 0x20u);
    wr(NCR5380_INITIATOR, I_DATA);
    wr(NCR5380_INITIATOR, I_DATA | I_SEL);
    CHECK_EQ(rd(NCR5380_STATUS), T_MATCH);
    wr(NCR5380_DATA, 0x60u);
    CHECK_EQ(rd(NCR5380_STATUS), T_MATCH | T_IRQ);
    (void)rd(NCR5380_RESET);
    CHECK_EQ(rd(NCR5380_STATUS), T_MATCH); /* once */
    wr(NCR5380_INITIATOR, I_DATA);
    wr(NCR5380_INITIATOR, I_DATA | I_BSY | I_SEL);
    CHECK_EQ(rd(NCR5380_STATUS), T_MATCH);
    wr(NCR5380_INITIATOR, I_DATA | I_SEL);
    CHECK_EQ(rd(NCR5380_STATUS), T_MATCH | T_IRQ);

    /* the RESET pin takes all of it, and leaves the bus */
    wr(NCR5380_DATA, 0x88u);
    CHECK(g_b.bsy);
    wr(NCR5380_MODE, M_MONITOR | M_DMA);
    wr(NCR5380_STATUS, 0u);
    ncr5380_reset(&g_n);
    CHECK_EQ(rd(NCR5380_STATUS), T_MATCH);
    CHECK_EQ(rd(NCR5380_MODE), 0u);
    CHECK_EQ(rd(NCR5380_INITIATOR), 0u);
    CHECK_EQ(rd(NCR5380_BUS) & S_BSY, S_BSY);
}

void test_scsi(void)
{
    test_select();
    test_inquiry();
    test_sense();
    test_read();
    test_write();
    test_others();
    test_mode();
    test_messages();
    test_registers();
    test_arbitration();
    test_bus_reset();
    test_told();
    test_receive();
    test_send();
    test_watch();
}
