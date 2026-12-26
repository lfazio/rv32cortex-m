/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_wd33c93.c - the WD33C93A and a disk behind it, by what a program sees:
 * two addresses, an interrupt, and a DMA channel's request. Expected values
 * are those of Western Digital's data sheet (WD33C93A Data Sheet and
 * Application Notes, November 1990), by its sections, and X3.131's.
 */

#include "tests.h"

#include "m68k/wd33c93.h"

#include <string.h>

#define BLOCKS 700u
#define ID 6u
#define OWN 7u
#define KHZ 14300u

enum { OWN_ID, CONTROL, TIMEOUT, CDB, LUN = 15, PHASE, SYNC, COUNT, TO = 21, FROM, STATUS,
       COMMAND, DATA, AUXILIARY = 31 };
#define INT 0x80u
#define LCI 0x40u
#define BUSY 0x20u
#define DBR 0x01u
#define ONE 0x80u /* Single Byte Transfer */

/* the commands */
#define RESET 0x00u
#define ABORT 0x01u
#define ATTENTION 0x02u
#define NEGATE_ACK 0x03u
#define DISCONNECT 0x04u
#define SELECT_ATN 0x06u
#define SELECT 0x07u
#define SAT_ATN 0x08u
#define SAT 0x09u
#define SET_IDI 0x0Fu
#define TRANSFER 0x20u

static uint8_t g_image[BLOCKS * SCSI_BLOCK];
static uint8_t g_data[0x20000];
static scsi_bus_t g_b;
static wd33c93_t g_w;
static uint32_t g_moved;
static uint32_t g_us; /* that have passed */

static void t_moved(void *ctx)
{
    CHECK(ctx == &g_moved);
    g_moved++;
}

/* ------------------------------------------------------------------ */
/* A driver                                                            */
/* ------------------------------------------------------------------ */

static uint32_t rd(uint32_t reg)
{
    wd33c93_select(&g_w, (uint8_t)reg);
    return wd33c93_read(&g_w);
}

static void wr(uint32_t reg, uint32_t v)
{
    wd33c93_select(&g_w, (uint8_t)reg);
    wd33c93_write(&g_w, (uint8_t)v);
}

static void count(uint32_t n)
{
    wd33c93_select(&g_w, COUNT); /* and the two after it */
    wd33c93_write(&g_w, (uint8_t)(n >> 16));
    wd33c93_write(&g_w, (uint8_t)(n >> 8));
    wd33c93_write(&g_w, (uint8_t)n);
}

static uint32_t left(void)
{
    uint32_t n;

    wd33c93_select(&g_w, COUNT);
    n = (uint32_t)wd33c93_read(&g_w) << 16;
    n |= (uint32_t)wd33c93_read(&g_w) << 8;
    return n | wd33c93_read(&g_w);
}

/* Time passes, until something is to be done or nothing will happen. */
static uint32_t settle(void)
{
    uint32_t us = 0u;

    for (uint32_t i = 0u; i < 1000u && g_w.wait_us != 0u && !g_w.irq && !g_w.drq &&
                          (wd33c93_status(&g_w) & DBR) == 0u; i++) {
        us += g_w.wait_us;
        wd33c93_go(&g_w);
    }
    g_us += us;
    return us;
}

/* The next interrupt's status, which reading it ends; 0x100 for none. */
static uint32_t says(void)
{
    uint32_t v;

    (void)settle();
    if (!g_w.irq) {
        CHECK_EQ(wd33c93_status(&g_w) & INT, 0u);
        return 0x100u;
    }
    CHECK_EQ(wd33c93_status(&g_w) & INT, INT);
    v = rd(STATUS);
    CHECK(!g_w.irq);
    CHECK_EQ(wd33c93_status(&g_w) & INT, 0u);
    return v;
}

static void begin(uint32_t own)
{
    memset(&g_w, 0, sizeof(g_w));
    memset(&g_b, 0, sizeof(g_b));
    for (uint32_t i = 0u; i < sizeof(g_image); i++) {
        g_image[i] = (uint8_t)(i * 7u + (i >> 9) * 31u);
    }
    g_b.disk[ID].media = (emu_media_t){g_image, sizeof(g_image), false};
    scsi_bus_init(&g_b);
    g_b.disk[ID].attention = false; /* test_scsi.c's */
    g_w.bus = &g_b;
    g_w.khz = KHZ;
    g_w.moved = t_moved;
    g_w.ctx = &g_moved;
    wd33c93_reset(&g_w);
    CHECK_EQ(says(), 0u);
    wr(OWN_ID, own | OWN);
    wr(COMMAND, RESET);
    CHECK_EQ(says(), (own & 8u) != 0u ? 1u : 0u);
    wr(TO, ID);
}

/* Bytes by the data register, when the auxiliary status says so. */
static uint32_t pio(uint8_t *p, uint32_t n, bool in)
{
    uint32_t i = 0u;

    for (; i < n; i++) {
        (void)settle();
        if ((wd33c93_status(&g_w) & DBR) == 0u) {
            break;
        }
        if (in) {
            p[i] = (uint8_t)rd(DATA);
        } else {
            wr(DATA, p[i]);
        }
    }
    return i;
}

/* And by a DMA controller. */
static uint32_t dma(uint8_t *p, uint32_t n, bool in)
{
    uint32_t i = 0u;

    for (; i < n; i++) {
        (void)settle();
        if (!g_w.drq) {
            break;
        }
        CHECK_EQ(wd33c93_sends(&g_w), !in);
        CHECK_EQ(wd33c93_status(&g_w) & DBR, 0u);
        if (in) {
            p[i] = wd33c93_take(&g_w);
        } else {
            wd33c93_give(&g_w, p[i]);
        }
    }
    return i;
}

static void cdb(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f)
{
    const uint32_t v[6] = {a, b, c, d, e, f};

    wd33c93_select(&g_w, CDB);
    for (uint32_t i = 0u; i < 6u; i++) {
        wd33c93_write(&g_w, (uint8_t)v[i]);
    }
}

/* ------------------------------------------------------------------ */
/* Its registers                                                       */
/* ------------------------------------------------------------------ */

static void t_registers(void)
{
    begin(0x40u);
    /* a software reset clears all but the first (6.3.2) */
    for (uint32_t r = 1u; r < 0x18u; r++) {
        CHECK_EQ(rd(r), (r == TO) ? ID : 0u);
    }
    CHECK_EQ(rd(OWN_ID), 0x47u);
    /* the address moves on, except from three (6.2.2) */
    wd33c93_select(&g_w, 0u);
    for (uint32_t r = 0u; r < 0x17u; r++) {
        wd33c93_write(&g_w, (uint8_t)(0x81u + 5u * r));
    }
    wd33c93_select(&g_w, 0u);
    for (uint32_t r = 0u; r < 0x17u; r++) {
        CHECK_EQ(wd33c93_read(&g_w), 0x81u + 5u * r);
    }
    CHECK_EQ(wd33c93_read(&g_w), 0u); /* the SCSI status, */
    CHECK_EQ(wd33c93_read(&g_w), 0u); /* the command, */
    CHECK_EQ(wd33c93_read(&g_w), 0u); /* and it again */
    wr(STATUS, 0x55u); /* which is only read */
    CHECK_EQ(rd(STATUS), 0u);
    wd33c93_select(&g_w, AUXILIARY);
    CHECK_EQ(wd33c93_read(&g_w), 0u);
    CHECK_EQ(wd33c93_read(&g_w), 0u);
    CHECK_EQ(g_w.address, AUXILIARY);
    (void)rd(DATA);
    CHECK_EQ(g_w.address, DATA);
    /* one that is not there is all ones (6.1, note 2) */
    CHECK_EQ(rd(0x1Au), 0xFFu);
    CHECK_EQ(rd(0x40u), 0xFFu);
    wr(0x1Au, 0u);

    /* the pin leaves 01 to 15 and the lower half of 16 (6.3.1) */
    wd33c93_reset(&g_w);
    CHECK_EQ(rd(OWN_ID), 0u);
    for (uint32_t r = 1u; r < 0x16u; r++) {
        CHECK_EQ(rd(r), (0x81u + 5u * r) & 0xFFu);
    }
    CHECK_EQ(rd(FROM), (0x81u + 5u * FROM) & 0x0Fu);
    CHECK_EQ(says(), 0u);
}

/* A command at a time when there is something to be read is not taken. */
static void t_interrupt(void)
{
    begin(8u);
    wr(CONTROL, 0x11u);
    wr(COMMAND, RESET);
    CHECK_EQ(rd(CONTROL), 0u);
    CHECK_EQ(wd33c93_status(&g_w), 0u); /* the interrupt is still to come, */
    CHECK_EQ(settle(), 5u);
    CHECK_EQ(wd33c93_status(&g_w), INT);
    wr(COMMAND, SELECT);
    CHECK_EQ(wd33c93_status(&g_w), INT | LCI);
    CHECK_EQ(rd(AUXILIARY), INT | LCI);
    g_moved = 0u;
    CHECK_EQ(rd(STATUS), 1u);
    CHECK(g_moved != 0u);
    CHECK_EQ(rd(STATUS), 1u); /* it stays to be read */
    CHECK(!g_b.bsy);
    CHECK_EQ(says(), 0x100u);
    CHECK_EQ(wd33c93_status(&g_w), LCI);
    wr(COMMAND, 0x18u); /* Translate Address, which is not here */
    CHECK_EQ(wd33c93_status(&g_w), 0u);
    /* and one that comes as the interrupt does is not either */
    wr(COMMAND, SELECT);
    CHECK_EQ(wd33c93_status(&g_w), LCI);
    CHECK_EQ(says(), 0x40u);
    /* a reset is, whenever */
    wr(COMMAND, 0x18u);
    (void)settle();
    wr(COMMAND, RESET);
    CHECK_EQ(wd33c93_status(&g_w), 0u);
    CHECK_EQ(says(), 1u);
}

/* What is not for the state it is in (7.2): of level II an interrupt says so,
 * of level I nothing. */
static void t_invalid(void)
{
    static const uint8_t k_none[] = {0x0Du, 0x10u, 0x13u, 0x14u, 0x18u, TRANSFER, 0x21u, 0x7Fu};

    begin(0u);
    for (uint32_t i = 0u; i < sizeof(k_none); i++) {
        wr(COMMAND, k_none[i]);
        CHECK_EQ(says(), 0x40u);
    }
    wr(COMMAND, ATTENTION);
    CHECK_EQ(says(), 0x100u);
    CHECK(!g_w.atn);
    wr(COMMAND, NEGATE_ACK);
    CHECK_EQ(says(), 0x100u);
    wr(COMMAND, DISCONNECT);
    CHECK_EQ(says(), 0x100u);
    CHECK_EQ(rd(CONTROL), 0u);
    wr(COMMAND, SET_IDI);
    CHECK_EQ(says(), 0x100u);
    CHECK_EQ(rd(CONTROL), 4u);
    /* once connected, a selection */
    wr(COMMAND, SELECT);
    CHECK_EQ(says(), 0x11u);
    CHECK_EQ(says(), 0x8Au);
    wr(COMMAND, SELECT);
    CHECK_EQ(says(), 0x40u);
    wr(COMMAND, 0x0Cu); /* Wait For Select And Receive */
    CHECK_EQ(says(), 0x40u);
}

/* ------------------------------------------------------------------ */
/* Selection                                                           */
/* ------------------------------------------------------------------ */

static void t_select(void)
{
    static const uint8_t k_how[] = {SELECT, SELECT_ATN, SAT, SAT_ATN};

    /* nobody there: the register is T * F / 80 (6.2.5) */
    for (uint32_t i = 0u; i < 4u; i++) {
        begin(0u);
        wr(TO, 3u);
        wr(TIMEOUT, 45u); /* 45 * 80 / 14.3 is 251.7 ms */
        wr(PHASE, 0x33u);
        wr(COMMAND, k_how[i]);
        CHECK_EQ(wd33c93_status(&g_w), BUSY);
        CHECK(g_w.wait_us > 251000u && g_w.wait_us < 252500u);
        CHECK_EQ(says(), 0x42u);
        CHECK_EQ(rd(PHASE), 0u);
        CHECK_EQ(wd33c93_status(&g_w), 0u);
        CHECK_EQ(says(), 0x100u);
    }
    /* its own address answers no more than an empty one */
    wr(TO, OWN);
    wr(TIMEOUT, 1u);
    wr(COMMAND, SELECT);
    CHECK_EQ(says(), 0x42u);
    /* for ever, until it is aborted (7.4.2) */
    wr(TO, 3u);
    wr(TIMEOUT, 0u);
    wr(COMMAND, SELECT);
    CHECK_EQ(says(), 0x100u);
    CHECK_EQ(wd33c93_status(&g_w), BUSY);
    wr(COMMAND, ABORT);
    CHECK_EQ(says(), 0x22u);
    CHECK_EQ(wd33c93_status(&g_w), 0u);
    /* to be selected, or to select one's initiator, is not here */
    wr(COMMAND, 0x0Cu);
    CHECK_EQ(says(), 0x100u);
    CHECK_EQ(wd33c93_status(&g_w), BUSY);
    wr(COMMAND, ABORT);
    CHECK_EQ(says(), 0x22u);
    wr(TO, ID);
    wr(TIMEOUT, 1u);
    for (uint32_t c = 5u; c < 0x0Cu; c = (c == 5u) ? 0x0Au : c + 1u) {
        wr(COMMAND, c);
        CHECK_EQ(says(), 0x42u);
    }

    /* the disk: what it wants first depends on ATN, and a program is told */
    begin(0u);
    wr(COMMAND, SELECT);
    CHECK_EQ(wd33c93_status(&g_w), BUSY);
    CHECK_EQ(says(), 0x11u);
    CHECK_EQ(wd33c93_status(&g_w), 0u);
    CHECK_EQ(rd(PHASE), 0x10u);
    CHECK_EQ(says(), 0x8Au);
    CHECK_EQ(says(), 0x100u); /* once */
    wr(COMMAND, DISCONNECT);
    CHECK_EQ(says(), 0x100u);
    begin(0u);
    wr(COMMAND, SELECT_ATN);
    CHECK_EQ(says(), 0x11u);
    CHECK_EQ(says(), 0x8Eu);
    /* an answer that comes with the abort is a selection all the same */
    begin(0u);
    wr(COMMAND, SELECT_ATN);
    wr(COMMAND, ABORT);
    CHECK_EQ(says(), 0x11u);
    CHECK_EQ(says(), 0x8Eu);
}

/* ------------------------------------------------------------------ */
/* Transfer Info, a phase at a time                                    */
/* ------------------------------------------------------------------ */

static void t_transfer(void)
{
    static uint8_t inquiry[6] = {0x12u, 0u, 0u, 0u, 36u, 0u};
    static uint8_t write[6] = {0x0Au, 0u, 0u, 5u, 1u, 0u};
    uint8_t v = 0xC0u;

    begin(0u);
    wr(COMMAND, SELECT_ATN);
    CHECK_EQ(says(), 0x11u);
    CHECK_EQ(says(), 0x8Eu);
    /* Identify, with ATN gone before the only byte of it */
    CHECK(g_w.atn);
    wr(COMMAND, TRANSFER | ONE);
    CHECK_EQ(wd33c93_status(&g_w), BUSY | DBR);
    CHECK_EQ(pio(&v, 2u, false), 1u);
    CHECK(!g_w.atn);
    CHECK_EQ(says(), 0x1Au);
    CHECK_EQ(says(), 0x100u); /* it has been said that it is a command */
    count(6u);
    wr(COMMAND, TRANSFER);
    CHECK_EQ(pio(inquiry, 9u, false), 6u);
    CHECK_EQ(says(), 0x19u);
    CHECK_EQ(left(), 0u);
    CHECK_EQ(wd33c93_status(&g_w), 0u);
    /* part of the data, and more than there is of the rest */
    count(8u);
    wr(COMMAND, TRANSFER);
    CHECK_EQ(pio(g_data, 99u, true), 8u);
    CHECK_EQ(says(), 0x19u);
    count(100u);
    wr(COMMAND, TRANSFER);
    CHECK_EQ(pio(g_data + 8, 99u, true), 28u);
    CHECK_EQ(says(), 0x4Bu); /* the status is wanted */
    CHECK_EQ(left(), 72u);
    CHECK_EQ(g_data[0], 0u);
    CHECK_EQ(g_data[4], 31u); /* so many more after it */
    /* a byte of status, and one of message, which is held */
    count(0u); /* which is one too */
    wr(COMMAND, TRANSFER);
    CHECK_EQ(pio(&v, 2u, true), 1u);
    CHECK_EQ(v, 0u);
    CHECK_EQ(says(), 0x1Fu);
    v = 0x55u;
    wr(COMMAND, TRANSFER | ONE);
    CHECK_EQ(pio(&v, 2u, true), 1u);
    CHECK_EQ(v, 0u);
    CHECK_EQ(says(), 0x20u);
    CHECK_EQ(says(), 0x100u);
    CHECK(g_b.bsy);
    wr(COMMAND, NEGATE_ACK);
    CHECK_EQ(says(), 0x85u);
    CHECK(!g_b.bsy);
    CHECK_EQ(says(), 0x100u);

    /* the phase changes at a byte that was to go out */
    wr(COMMAND, SELECT);
    CHECK_EQ(says(), 0x11u);
    CHECK_EQ(says(), 0x8Au);
    count(9u);
    wr(COMMAND, TRANSFER);
    CHECK_EQ(pio(write, 9u, false), 6u);
    CHECK_EQ(says(), 0x48u);
    CHECK_EQ(left(), 3u);
    /* data by DMA; a byte in the data register's place is nothing's */
    memset(g_data, 0x3Cu, 600u);
    wr(CONTROL, 0x20u);
    count(600u);
    wr(COMMAND, TRANSFER);
    (void)settle();
    CHECK(g_w.drq);
    wr(DATA, 0x99u);
    CHECK_EQ(dma(g_data, 600u, false), 512u);
    CHECK_EQ(says(), 0x4Bu);
    CHECK_EQ(left(), 88u);
    CHECK(!g_w.drq);
    CHECK_EQ(memcmp(&g_image[5u * SCSI_BLOCK], g_data, SCSI_BLOCK), 0);
    /* and not for a status, whatever the control register has */
    wr(COMMAND, TRANSFER | ONE);
    (void)settle();
    CHECK(!g_w.drq);
    CHECK_EQ(pio(&v, 1u, true), 1u);
    CHECK_EQ(says(), 0x1Fu);
    wr(COMMAND, DISCONNECT);
    CHECK_EQ(says(), 0x100u);
}

/* Aborted in the middle, with what was left, and gone on with (7.4.2). */
static void t_abort(void)
{
    static uint8_t read[6] = {0x08u, 0u, 0u, 9u, 1u, 0u};
    const uint8_t *const want = &g_image[9u * SCSI_BLOCK];

    begin(0u);
    wr(COMMAND, SELECT);
    CHECK_EQ(says(), 0x11u);
    CHECK_EQ(says(), 0x8Au);
    count(6u);
    wr(COMMAND, TRANSFER);
    CHECK_EQ(pio(read, 6u, false), 6u);
    CHECK_EQ(says(), 0x19u);
    memset(g_data, 0, 600u);
    count(512u);
    wr(COMMAND, TRANSFER);
    CHECK_EQ(pio(g_data, 100u, true), 100u);
    (void)settle();
    wr(COMMAND, TRANSFER); /* one runs: this is not taken for another */
    CHECK_EQ(wd33c93_status(&g_w) & BUSY, BUSY);
    wr(COMMAND, ABORT);
    CHECK_EQ(says(), 0x29u);
    CHECK_EQ(left(), 412u);
    CHECK_EQ(wd33c93_status(&g_w), 0u);
    wr(COMMAND, TRANSFER);
    CHECK_EQ(pio(g_data + 100, 500u, true), 412u);
    CHECK_EQ(says(), 0x1Bu);
    CHECK_EQ(memcmp(g_data, want, SCSI_BLOCK), 0);
    /* with nothing running it still says where the bus is */
    wr(COMMAND, ABORT);
    CHECK_EQ(says(), 0x2Bu);
    /* and the reset lets the bus go */
    wr(COMMAND, RESET);
    CHECK_EQ(says(), 0u);
    wr(COMMAND, TRANSFER);
    CHECK_EQ(says(), 0x40u);
}

/* ------------------------------------------------------------------ */
/* Select And Transfer (7.6.1)                                         */
/* ------------------------------------------------------------------ */

static void t_whole(void)
{
    for (uint32_t how = 0u; how < 8u; how++) {
        const bool atn = (how & 1u) != 0u;
        const bool by_dma = (how & 2u) != 0u;
        const bool edi = (how & 4u) != 0u;
        uint32_t n;

        begin(8u);
        wr(CONTROL, (by_dma ? 0x80u : 0u) | (edi ? 0x08u : 0u));
        cdb(0x08u, 0u, 2u, 0x10u, 3u, 0u); /* 3 blocks from 528 */
        wr(LUN, 0u);
        wr(TO, 0x40u | ID); /* in: 7.3.3 */
        count(3u * SCSI_BLOCK);
        wr(COMMAND, atn ? SAT_ATN : SAT);
        memset(g_data, 0, sizeof(g_data));
        n = by_dma ? dma(g_data, 9999u, true) : pio(g_data, 9999u, true);
        CHECK_EQ(n, 3u * SCSI_BLOCK);
        CHECK_EQ(memcmp(g_data, &g_image[528u * SCSI_BLOCK], n), 0);
        CHECK_EQ(g_b.identified, atn);
        CHECK_EQ(says(), 0x16u);
        CHECK_EQ(rd(PHASE), 0x60u);
        CHECK_EQ(rd(LUN), 0u); /* the status */
        CHECK_EQ(left(), 0u);
        CHECK_EQ(says(), edi ? 0x100u : 0x85u);
        CHECK_EQ(says(), 0x100u);
        CHECK(!g_b.bsy);
        CHECK_EQ(g_b.read, 3u);
    }

    /* to the disk, by a command of ten bytes */
    begin(0u);
    wr(CONTROL, 0x20u);
    cdb(0x2Au, 0u, 0u, 0u, 1u, 0x2Cu); /* 300 */
    wr(CDB + 6u, 0u);
    wr(CDB + 7u, 0u);
    wr(CDB + 8u, 2u);
    wr(CDB + 9u, 0u);
    wr(CDB + 10u, 0xEEu); /* not a byte of it */
    for (uint32_t i = 0u; i < 1024u; i++) {
        g_data[i] = (uint8_t)(i * 3u + (i >> 8));
    }
    count(1024u);
    wr(COMMAND, SAT_ATN);
    CHECK_EQ(dma(g_data, 5000u, false), 1024u);
    CHECK_EQ(says(), 0x16u);
    CHECK_EQ(rd(LUN), 0u);
    CHECK_EQ(memcmp(g_data, &g_image[300u * SCSI_BLOCK], 1024u), 0);
    CHECK_EQ(g_b.wrote, 2u);
    CHECK_EQ(says(), 0x85u);

    /* no data at all: TEST UNIT READY */
    cdb(0u, 0u, 0u, 0u, 0u, 0u);
    count(0u);
    wr(COMMAND, SAT_ATN);
    CHECK_EQ(says(), 0x16u);
    CHECK_EQ(says(), 0x85u);
    /* the status comes from the target, and here it is CHECK CONDITION */
    cdb(0x1Fu, 0u, 0u, 0u, 0u, 0u);
    wr(COMMAND, SAT_ATN);
    CHECK_EQ(says(), 0x16u);
    CHECK_EQ(rd(LUN), 2u);
    CHECK_EQ(says(), 0x85u);
    /* which unit, by the Identify: there is only the first */
    cdb(0u, 0u, 0u, 0u, 0u, 0u);
    wr(LUN, 5u);
    wr(COMMAND, SAT_ATN);
    CHECK_EQ(says(), 0x16u);
    CHECK_EQ(rd(LUN), 2u);
    CHECK_EQ(says(), 0x85u);
    CHECK_EQ(g_b.lun, 5u);
}

/* What stops one, where that leaves the phase register, and going on. */
static void t_unexpected(void)
{
    uint8_t v = 0u;

    /* less data than was counted on */
    begin(8u);
    cdb(0x08u, 0u, 0u, 7u, 1u, 0u);
    wr(TO, 0x40u | ID);
    count(700u);
    wr(COMMAND, SAT_ATN);
    CHECK_EQ(pio(g_data, 9999u, true), 512u);
    CHECK_EQ(says(), 0x4Bu);
    CHECK_EQ(left(), 188u);
    CHECK_EQ(rd(PHASE), 0x36u); /* all of the command, and not all the data */
    CHECK_EQ(wd33c93_status(&g_w), 0u);
    count(0u);
    wr(PHASE, 0x46u);
    wr(COMMAND, SAT_ATN);
    CHECK_EQ(says(), 0x16u);
    CHECK_EQ(rd(PHASE), 0x60u);
    CHECK_EQ(says(), 0x85u);

    /* and more */
    count(100u);
    wr(COMMAND, SAT_ATN);
    CHECK_EQ(pio(g_data, 9999u, true), 100u);
    CHECK_EQ(says(), 0x49u);
    CHECK_EQ(rd(PHASE), 0x46u);
    CHECK_EQ(left(), 0u);
    count(412u);
    wr(PHASE, 0x45u);
    wr(COMMAND, SAT_ATN);
    CHECK_EQ(pio(g_data + 100, 9999u, true), 412u);
    CHECK_EQ(says(), 0x16u);
    CHECK_EQ(memcmp(g_data, &g_image[7u * SCSI_BLOCK], SCSI_BLOCK), 0);
    CHECK_EQ(says(), 0x85u);

    /* data where none was to come, and the wrong way, which only the advanced
     * features look at */
    count(0u);
    wr(COMMAND, SAT_ATN);
    CHECK_EQ(says(), 0x49u);
    CHECK_EQ(rd(PHASE), 0x36u);
    wr(COMMAND, RESET);
    CHECK_EQ(says(), 1u);
    for (uint32_t advanced = 0u; advanced < 2u; advanced++) {
        begin(advanced * 8u);
        cdb(0x08u, 0u, 0u, 7u, 1u, 0u);
        wr(TO, ID); /* out */
        count(512u);
        wr(COMMAND, SAT);
        CHECK_EQ(pio(g_data, 9999u, true), (advanced != 0u) ? 0u : 512u);
        CHECK_EQ(says(), (advanced != 0u) ? 0x49u : 0x16u);
        CHECK_EQ(left(), (advanced != 0u) ? 512u : 0u);
        begin(advanced * 8u);
        cdb(0x0Au, 0u, 0u, 7u, 1u, 0u);
        wr(TO, 0x40u | ID); /* in */
        count(512u);
        wr(COMMAND, SAT);
        CHECK_EQ(pio(g_data, 9999u, false), (advanced != 0u) ? 0u : 512u);
        CHECK_EQ(says(), (advanced != 0u) ? 0x48u : 0x16u);
    }

    /* a selection by itself, and the rest in one */
    begin(0u);
    wr(COMMAND, SELECT_ATN);
    CHECK_EQ(says(), 0x11u);
    CHECK_EQ(says(), 0x8Eu);
    cdb(0x08u, 0u, 0u, 1u, 1u, 0u);
    count(512u);
    wr(COMMAND, SAT_ATN);
    CHECK_EQ(pio(g_data, 9999u, true), 512u);
    CHECK_EQ(says(), 0x16u);
    CHECK_EQ(says(), 0x85u);
    /* with a target that wants its message, and a program that has none */
    wr(COMMAND, SELECT_ATN);
    CHECK_EQ(says(), 0x11u);
    CHECK_EQ(says(), 0x8Eu);
    wr(COMMAND, SAT);
    CHECK_EQ(says(), 0x4Eu);
    CHECK_EQ(rd(PHASE), 0x10u);
    wr(COMMAND, TRANSFER | ONE);
    v = 0x80u;
    CHECK_EQ(pio(&v, 1u, false), 1u);
    CHECK_EQ(says(), 0x1Au);
    /* and the other way about: no message is asked for */
    wr(COMMAND, DISCONNECT);
    scsi_bus_reset(&g_b);
    g_b.disk[ID].attention = false;
    wr(COMMAND, SELECT);
    CHECK_EQ(says(), 0x11u);
    CHECK_EQ(says(), 0x8Au);
    wr(COMMAND, SAT_ATN);
    CHECK_EQ(says(), 0x4Au);
    CHECK_EQ(rd(PHASE), 0x10u);
    wr(PHASE, 0x20u); /* as if it had been */
    count(512u);
    wr(COMMAND, SAT_ATN);
    CHECK_EQ(pio(g_data, 9999u, true), 512u);
    CHECK_EQ(says(), 0x16u);

    /* a target that goes away: here, the bus reset under it */
    begin(0u);
    cdb(0x08u, 0u, 0u, 1u, 1u, 0u);
    count(512u);
    wr(COMMAND, SAT);
    CHECK_EQ(pio(g_data, 10u, true), 10u);
    scsi_bus_reset(&g_b);
    (void)rd(DATA);
    CHECK_EQ(says(), 0x41u);
    wr(COMMAND, TRANSFER);
    CHECK_EQ(says(), 0x40u);
}

/* A bus whose target is this file: it asks for `phase`. */
static void by_hand(uint32_t own, uint32_t phase, uint32_t data)
{
    begin(own);
    wr(COMMAND, SELECT_ATN);
    CHECK_EQ(says(), 0x11u);
    CHECK_EQ(says(), 0x8Eu);
    g_b.phase = (uint8_t)phase;
    g_b.data = (uint8_t)data;
}

/*
 * Resumed from every phase the register can say, with the target asking for
 * every one of its own: what the table of 7.6.1 has as expected goes on, and
 * the others are an interrupt that leaves the register and the count alone.
 */
static void t_resume(void)
{
    static const struct {
        uint8_t at, wants, none; /* a bit a bus phase, with a count and without */
    } k[] = {
        {0x10u, 0x40u, 0x40u}, {0x20u, 0x04u, 0x04u}, {0x30u, 0x04u, 0x04u},
        {0x35u, 0x04u, 0x04u}, {0x36u, 0x03u, 0x08u}, {0x41u, 0x03u, 0x08u},
        {0x45u, 0x03u, 0x08u}, {0x46u, 0x08u, 0x08u}, {0x47u, 0x08u, 0x08u},
        {0x50u, 0x80u, 0x80u},
    };
    static const uint8_t k_bus[] = {0u, 1u, 2u, 3u, 6u, 7u};

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        for (uint32_t j = 0u; j < 12u; j++) {
            const uint32_t phase = k_bus[j % 6u];
            const uint32_t n = (j < 6u) ? 0u : 0x012345u;
            const uint32_t good = (n != 0u) ? k[i].wants : k[i].none;

            by_hand(0u, phase, 0u);
            cdb(0u, 0u, 0u, 0u, 0u, 0u);
            count(n);
            wr(PHASE, k[i].at);
            wr(COMMAND, SAT_ATN);
            if ((good >> phase & 1u) == 0u) {
                CHECK_EQ(wd33c93_status(&g_w), BUSY);
                CHECK_EQ(says(), 0x48u | phase);
                CHECK_EQ(rd(PHASE), k[i].at);
                CHECK_EQ(left(), n);
                CHECK_EQ(says(), 0x100u); /* it knows what is asked for */
            } else {
                /* another place, or a byte to be moved */
                CHECK((wd33c93_status(&g_w) & DBR) != 0u || rd(PHASE) != k[i].at);
                CHECK_EQ(wd33c93_status(&g_w) & DBR, (phase < 2u) ? DBR : 0u);
                if (phase == 2u) {
                    CHECK(rd(PHASE) > 0x30u);
                } else if (phase == 6u) {
                    CHECK(rd(PHASE) >= 0x20u);
                } else if (phase == 3u) { /* and the target's message after it */
                    CHECK(rd(PHASE) >= 0x50u);
                } else if (phase == 7u) {
                    CHECK_EQ(rd(PHASE), 0x60u);
                    CHECK_EQ(says(), 0x16u);
                }
            }
        }
    }

    /* a message that is not Command Complete stays, to be looked at */
    by_hand(0u, SCSI_MESSAGE_IN, 0x23u);
    wr(PHASE, 0x50u);
    wr(COMMAND, SAT_ATN);
    CHECK_EQ(says(), 0x4Fu);
    CHECK_EQ(rd(PHASE), 0x50u);
    CHECK_EQ(rd(DATA), 0x23u);
    CHECK(g_w.held);
    CHECK_EQ(says(), 0x100u);
    wr(COMMAND, NEGATE_ACK);
    CHECK(!g_w.held);
    /* and a target that asks for more after its last is said to be done once,
     * and then what it asks for */
    by_hand(0u, SCSI_COMMAND, 0u);
    wr(CONTROL, 0x08u);
    wr(PHASE, 0x60u);
    wr(COMMAND, SAT_ATN);
    CHECK_EQ(says(), 0x16u);
    CHECK_EQ(rd(PHASE), 0x60u);
    CHECK_EQ(says(), 0x8Au);

    by_hand(0u, SCSI_MESSAGE_IN, 0u); /* which stays where it is */
    wr(PHASE, 0x60u);
    wr(COMMAND, SAT_ATN);
    CHECK_EQ(says(), 0x16u);
    CHECK_EQ(says(), 0x8Fu);
    CHECK(g_b.bsy && g_b.req);
    /* the last byte of a message that comes is held until one of four */
    for (uint32_t i = 0u; i < 4u; i++) {
        static const uint8_t k_go[4] = {NEGATE_ACK, DISCONNECT, RESET, SAT};

        by_hand(0u, SCSI_MESSAGE_IN, 0x12u);
        wr(COMMAND, TRANSFER | ONE);
        CHECK_EQ(rd(DATA), 0x12u);
        CHECK_EQ(says(), 0x20u);
        CHECK(g_w.held);
        wr(COMMAND, k_go[i]);
        CHECK(!g_w.held);
        CHECK(!g_w.atn);
    }
    /* and ATN until the last of one that goes */
    by_hand(0u, SCSI_MESSAGE_OUT, 0u);
    count(3u);
    wr(COMMAND, TRANSFER);
    for (uint32_t i = 3u; i != 0u; i--) {
        CHECK(g_w.atn);
        CHECK_EQ(wd33c93_status(&g_w), BUSY | DBR);
        wr(DATA, (i == 3u) ? 1u : (i == 2u) ? 1u : 0x55u); /* an extended one */
    }
    CHECK(!g_w.atn);

    /* the Identify it makes: may it be let go, and which unit */
    for (uint32_t i = 0u; i < 16u; i++) {
        begin(0u);
        cdb(0u, 0u, 0u, 0u, 0u, 0u);
        count(0u);
        wr(LUN, i & 7u);
        wr(FROM, (i & 8u) << 4 | 0x40u);
        wr(COMMAND, SAT_ATN);
        CHECK_EQ(says(), 0x16u);
        CHECK_EQ(g_b.buffer[0], 0x80u | (i & 8u) << 3 | (i & 7u));
    }
}

/* What is left over from before a reset, and from a command before. */
static void t_left_over(void)
{
    begin(0u);
    /* the command register is cleared with the others */
    wr(COMMAND, RESET | ONE);
    CHECK_EQ(says(), 0u);
    CHECK_EQ(rd(COMMAND), 0u);
    /* its own address, which is any */
    wr(OWN_ID, 3u);
    wr(COMMAND, RESET);
    CHECK_EQ(says(), 0u);
    wr(TIMEOUT, 1u);
    wr(TO, 3u);
    g_b.disk[3].media = g_b.disk[ID].media;
    wr(COMMAND, SELECT);
    CHECK_EQ(says(), 0x42u);
    wr(TO, ID);
    wr(COMMAND, SELECT);
    CHECK_EQ(says(), 0x11u);
    CHECK_EQ(says(), 0x8Au);
    /* a reset in the middle of what it was doing, and all of it again */
    wr(COMMAND, ATTENTION);
    CHECK(g_w.atn);
    wr(COMMAND, RESET);
    CHECK(!g_w.atn);
    scsi_bus_reset(&g_b);
    g_b.disk[ID].attention = false;
    wr(COMMAND, SELECT);
    CHECK_EQ(says(), 0u);
    wr(TO, ID);
    wr(COMMAND, SELECT);
    CHECK_EQ(says(), 0x11u);
    CHECK_EQ(says(), 0x8Au); /* the same as before the reset, and told again */
    /* the bus is somebody's: it waits */
    begin(0u);
    g_b.bsy = true;
    wr(TIMEOUT, 1u);
    wr(COMMAND, SELECT);
    CHECK_EQ(says(), 0x100u);
    CHECK_EQ(wd33c93_status(&g_w), BUSY);
    wr(COMMAND, ABORT);
    CHECK_EQ(says(), 0x22u);
    /* a message by the count of it */
    by_hand(0u, SCSI_MESSAGE_IN, 0x77u);
    count(1u);
    wr(COMMAND, TRANSFER);
    CHECK_EQ(rd(DATA), 0x77u);
    CHECK_EQ(says(), 0x20u);
    CHECK_EQ(left(), 0u);
    /* a data register that nobody asked for, and the wrong way */
    by_hand(0u, SCSI_STATUS, 0x5Au);
    wr(DATA, 0x11u);
    CHECK_EQ(says(), 0x100u);
    CHECK_EQ(g_b.phase, SCSI_STATUS);
    count(2u);
    wr(COMMAND, TRANSFER);
    wr(DATA, 0x11u);
    CHECK_EQ(wd33c93_status(&g_w), BUSY | DBR);
    CHECK_EQ(rd(DATA), 0x5Au);
    /* more than 64 KB */
    begin(0u);
    cdb(0x08u, 0u, 0u, 0u, 200u, 0u);
    count(200u * SCSI_BLOCK);
    wr(COMMAND, SAT);
    CHECK_EQ(pio(g_data, 1000u, true), 1000u);
    CHECK_EQ(g_w.left, 200u * SCSI_BLOCK - 1000u);
    wr(COMMAND, ABORT);
    CHECK_EQ(says(), 0x29u);
    CHECK_EQ(left(), 200u * SCSI_BLOCK - 1000u);
    wr(PHASE, 0x45u);
    wr(COMMAND, SAT);
    CHECK_EQ(pio(g_data + 1000, sizeof(g_data), true), 200u * SCSI_BLOCK - 1000u);
    CHECK_EQ(says(), 0x16u);
    CHECK_EQ(memcmp(g_data, g_image, 200u * SCSI_BLOCK), 0);
}

/* Groups the standard leaves open are six bytes, or what is said (7.3.2). */
static void t_groups(void)
{
    static const struct {
        uint8_t code, own, length;
    } k[] = {
        {0x1Fu, 0u, 6u}, {0x3Fu, 0u, 10u}, {0xBFu, 0u, 12u}, {0x5Fu, 0u, 6u}, {0xDFu, 0u, 6u},
        {0x1Fu, 9u, 6u}, {0x3Fu, 9u, 10u}, {0xBFu, 9u, 12u}, {0xDFu, 10u, 10u}, {0x5Fu, 12u, 12u},
        {0xFFu, 6u, 6u}, {0x7Fu, 13u, 6u}, {0x5Fu, 7u, 7u}, {0x9Fu, 3u, 3u},
    };
    /* what this disk takes for one, by the group: it refuses each of them, but
     * only once it has it whole */
    static const uint8_t k_disk[8] = {6u, 10u, 10u, 6u, 6u, 6u, 6u, 6u};

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        begin((k[i].own != 0u) ? 8u : 0u);
        wr(OWN_ID, k[i].own); /* its second use: how long; and its address is
                               * still the one from before the reset (6.2.3) */
        cdb(k[i].code, 0u, 0u, 0u, 0u, 0u);
        count(0u);
        wr(COMMAND, SAT);
        {
            const uint32_t disk = k_disk[k[i].code >> 5];
            const uint32_t both = (disk < k[i].length) ? disk : k[i].length;

            CHECK_EQ(says(), (disk == k[i].length)  ? 0x16u
                             : (disk < k[i].length) ? 0x4Bu
                                                    : 0x4Au);
            CHECK_EQ(rd(PHASE), (disk == k[i].length) ? 0x60u : 0x30u + both);
        }
    }
}

/* The period of the transfer, by the divisor and the register (6.2.15). */
static void t_speed(void)
{
    static const uint8_t k_cycles[8] = {8u, 8u, 2u, 3u, 4u, 5u, 6u, 7u};

    for (uint32_t fs = 0u; fs < 3u; fs++) {
        begin(fs << 6);
        for (uint32_t tp = 0u; tp < 8u; tp++) {
            /* the clock's period is 69.93 ns, and a cycle half of what the
             * divisor makes of it */
            const uint32_t want = k_cycles[tp] * (fs + 2u) * 6993u / 200u;

            wr(SYNC, tp << 4 | 12u);
            CHECK(wd33c93_byte_ns(&g_w) + 1u >= want && wd33c93_byte_ns(&g_w) <= want + 1u);
        }
    }
}

void test_wd33c93(void)
{
    t_registers();
    t_interrupt();
    t_invalid();
    t_select();
    t_transfer();
    t_abort();
    t_whole();
    t_unexpected();
    t_resume();
    t_left_over();
    t_groups();
    t_speed();
}
