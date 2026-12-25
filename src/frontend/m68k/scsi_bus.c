/* SPDX-License-Identifier: Apache-2.0 */
/* scsi_bus.c - a SCSI bus and its disks (scsi_bus.h). */

#include "m68k/scsi_bus.h"

#include <string.h>

/* Status bytes, and the sense keys and codes this disk has. */
enum { GOOD = 0x00, CHECK = 0x02 };
enum {
    KEY_NONE = 0,
    KEY_ILLEGAL = 5,
    KEY_ATTENTION = 6,
    KEY_PROTECT = 7,
};
enum {
    CODE_OPERATION = 0x20, /* no such command */
    CODE_BLOCK = 0x21, /* no such block */
    CODE_FIELD = 0x24, /* in the command */
    CODE_UNIT = 0x25, /* no such unit */
    CODE_PARAMETER = 0x26, /* in what came with it */
    CODE_PROTECTED = 0x27,
    CODE_RESET = 0x29,
};

enum {
    MSG_COMPLETE = 0x00,
    MSG_EXTENDED = 0x01,
    MSG_ABORT = 0x06,
    MSG_REJECT = 0x07,
    MSG_RESET = 0x0C,
    MSG_IDENTIFY = 0x80,
};

/* A seek and half a turn of a disk of 1990 are 20 ms: this one is as quick
 * as a disk can be and still be waited for. */
#define SEEK_US 1000u

/* What MODE SENSE says a cylinder is, a file having none. */
#define HEADS 16u
#define TRACK 63u

static uint32_t be16(const uint8_t *p)
{
    return ((uint32_t)p[0] << 8) | p[1];
}

static uint32_t be32(const uint8_t *p)
{
    return (be16(p) << 16) | be16(p + 2);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void let_go(scsi_bus_t *b)
{
    b->bsy = false;
    b->req = false;
    b->phase = 0u;
    b->data = 0u;
    b->wait_us = 0u;
    b->have = 0u;
    b->left = 0u;
    b->selecting = false;
}

/* The target asks for the first byte of a phase, or offers it. */
static void enter(scsi_bus_t *b, uint8_t phase)
{
    b->phase = phase;
    b->req = true;
    switch (phase) {
    case SCSI_DATA_IN:
        b->data = *b->at;
        break;
    case SCSI_STATUS:
        b->data = b->status;
        break;
    case SCSI_MESSAGE_IN:
        b->data = b->message;
        break;
    default:
        b->data = 0u;
        break;
    }
}

static void later(scsi_bus_t *b, uint8_t phase, uint32_t us)
{
    b->next = phase;
    b->wait_us = us;
}

/* ------------------------------------------------------------------ */
/* The commands                                                        */
/* ------------------------------------------------------------------ */

static scsi_disk_t *disk(scsi_bus_t *b)
{
    return &b->disk[b->id];
}

static void done(scsi_bus_t *b, uint8_t status)
{
    b->status = status;
    b->message = MSG_COMPLETE;
    enter(b, SCSI_STATUS);
}

static void refuse(scsi_bus_t *b, uint8_t key, uint8_t code)
{
    scsi_disk_t *const d = disk(b);

    d->key = key;
    d->code = code;
    d->located = false;
    done(b, CHECK);
}

/* `n` bytes of the buffer, or as many as were asked for. */
static void answer(scsi_bus_t *b, uint32_t n, uint32_t asked)
{
    b->status = GOOD;
    b->message = MSG_COMPLETE;
    b->at = b->buffer;
    b->left = (n < asked) ? n : asked;
    b->sectors = 0u;
    if (b->left != 0u) {
        enter(b, SCSI_DATA_IN);
    } else {
        done(b, GOOD);
    }
}

static uint32_t blocks(scsi_bus_t *b)
{
    return disk(b)->media.size / SCSI_BLOCK;
}

static bool there(scsi_bus_t *b, uint32_t lba, uint32_t count)
{
    scsi_disk_t *const d = disk(b);
    const uint32_t all = blocks(b);

    if (lba < all && count <= all - lba) {
        return true;
    }
    refuse(b, KEY_ILLEGAL, CODE_BLOCK);
    d->located = true;
    d->where = (lba < all) ? all : lba;
    return false;
}

static void read_blocks(scsi_bus_t *b, uint32_t lba, uint32_t count)
{
    if (!there(b, lba, count)) {
        return;
    }
    b->status = GOOD;
    b->message = MSG_COMPLETE;
    b->at = disk(b)->media.data + (size_t)lba * SCSI_BLOCK;
    b->left = count * SCSI_BLOCK;
    b->sectors = count;
    later(b, (count != 0u) ? SCSI_DATA_IN : SCSI_STATUS, SEEK_US);
}

static void write_blocks(scsi_bus_t *b, uint32_t lba, uint32_t count)
{
    scsi_disk_t *const d = disk(b);

    if (!there(b, lba, count)) {
        return;
    }
    if (d->media.read_only) {
        refuse(b, KEY_PROTECT, CODE_PROTECTED);
        return;
    }
    if (count == 0u) {
        done(b, GOOD);
        return;
    }
    if (b->written != NULL) {
        b->written(b->ctx, &d->media);
    }
    b->at = d->media.data + (size_t)lba * SCSI_BLOCK;
    b->left = count * SCSI_BLOCK;
    b->sectors = count;
    enter(b, SCSI_DATA_OUT);
}

static void request_sense(scsi_bus_t *b)
{
    scsi_disk_t *const d = disk(b);
    uint8_t *const p = b->buffer;
    const uint32_t asked = b->command[4];

    if (b->lun != 0u) {
        d->key = KEY_ILLEGAL;
        d->code = CODE_UNIT;
        d->located = false;
    } else if (d->key == KEY_NONE && d->attention) {
        d->key = KEY_ATTENTION;
        d->code = CODE_RESET;
        d->located = false;
    }
    memset(p, 0, 18u);
    p[0] = d->located ? 0xF0u : 0x70u;
    p[2] = d->key;
    put32(p + 3, d->located ? d->where : 0u);
    p[7] = 10u;
    p[12] = d->code;
    if (d->key == KEY_ATTENTION) {
        d->attention = false;
    }
    d->key = KEY_NONE;
    d->code = 0u;
    d->located = false;
    /* None asked for is four, to the first SCSI. */
    answer(b, 18u, (asked != 0u) ? asked : 4u);
}

static void inquiry(scsi_bus_t *b)
{
    uint8_t *const p = b->buffer;

    if ((b->command[1] & 1u) != 0u || b->command[2] != 0u) {
        refuse(b, KEY_ILLEGAL, CODE_FIELD);
        return;
    }
    memset(p, 0, 5u);
    p[0] = (b->lun != 0u) ? 0x7Fu : 0u; /* a disk; or no such unit */
    p[2] = 2u;
    p[3] = 2u;
    p[4] = 31u;
    memcpy(p + 5, "\0\0\0EMULATEDDISK IMAGE      1.0 ", 31u);
    answer(b, 36u, b->command[4]);
}

/* The two pages a partitioning program asks for a geometry in. */
static uint32_t page(scsi_bus_t *b, uint32_t which, uint8_t *p)
{
    const uint32_t cylinders = blocks(b) / (HEADS * TRACK);

    memset(p, 0, 24u);
    p[0] = (uint8_t)which;
    p[1] = 22u;
    if (which == 3u) {
        p[3] = HEADS;
        p[11] = TRACK;
        p[12] = SCSI_BLOCK >> 8;
        p[15] = 1u;
        p[20] = 0x40u; /* hard sectors */
    } else {
        p[2] = (uint8_t)(cylinders >> 16);
        p[3] = (uint8_t)(cylinders >> 8);
        p[4] = (uint8_t)cylinders;
        p[5] = HEADS;
        p[20] = 3600u >> 8;
        p[21] = 3600u & 0xFFu;
    }
    return 24u;
}

static void mode_sense(scsi_bus_t *b)
{
    uint8_t *const p = b->buffer;
    const uint32_t which = b->command[2] & 0x3Fu;
    const uint32_t control = b->command[2] >> 6;
    uint32_t n = 4u;

    if ((which != 0u && which != 3u && which != 4u && which != 0x3Fu) ||
        control == 3u) {
        refuse(b, KEY_ILLEGAL, CODE_FIELD);
        return;
    }
    memset(p, 0, 12u);
    p[2] = disk(b)->media.read_only ? 0x80u : 0u;
    if ((b->command[1] & 8u) == 0u) {
        const uint32_t all = blocks(b);

        p[3] = 8u;
        put32(p + 4, (all < 0x1000000u) ? all : 0u);
        put32(p + 8, SCSI_BLOCK);
        n = 12u;
    }
    for (uint32_t i = 3u; i <= 4u; i++) {
        if (which == i || which == 0x3Fu) {
            const uint32_t size = page(b, i, p + n);

            if (control == 1u) { /* what may be changed: nothing */
                memset(p + n + 2u, 0, size - 2u);
            }
            n += size;
        }
    }
    p[0] = (uint8_t)(n - 1u);
    answer(b, n, b->command[4]);
}

/* A list of parameters has come: only the size of a block is looked at. */
static void mode_selected(scsi_bus_t *b)
{
    const uint8_t *const p = b->buffer;
    const uint32_t n = b->command[4];

    if (n < 4u || p[3] > n - 4u ||
        (p[3] >= 8u && (be32(p + 8) & 0xFFFFFFu) != SCSI_BLOCK)) {
        refuse(b, KEY_ILLEGAL, CODE_PARAMETER);
    } else {
        done(b, GOOD);
    }
}

static void obey(scsi_bus_t *b)
{
    scsi_disk_t *const d = disk(b);
    const uint8_t *const c = b->command;
    const uint8_t op = c[0];
    const uint32_t lba6 = be32(c) & 0x1FFFFFu;

    b->have = 0u;
    b->sectors = 0u;
    if (op == 0x03u) {
        request_sense(b);
        return;
    }
    d->key = KEY_NONE;
    d->code = 0u;
    d->located = false;
    if (op == 0x12u) {
        inquiry(b);
        return;
    }
    if (b->lun != 0u) {
        refuse(b, KEY_ILLEGAL, CODE_UNIT);
        return;
    }
    if (d->attention) {
        d->attention = false;
        refuse(b, KEY_ATTENTION, CODE_RESET);
        return;
    }
    switch (op) {
    case 0x00u: /* TEST UNIT READY */
    case 0x01u: /* REZERO UNIT */
    case 0x16u: /* RESERVE, there being nobody else */
    case 0x17u: /* RELEASE */
    case 0x1Bu: /* START STOP UNIT */
    case 0x1Eu: /* PREVENT ALLOW MEDIUM REMOVAL */
    case 0x35u: /* SYNCHRONIZE CACHE */
        done(b, GOOD);
        break;
    case 0x04u: /* FORMAT UNIT: what is on it stays */
        if ((c[1] & 0x10u) != 0u) {
            refuse(b, KEY_ILLEGAL, CODE_FIELD);
        } else if (d->media.read_only) {
            refuse(b, KEY_PROTECT, CODE_PROTECTED);
        } else {
            done(b, GOOD);
        }
        break;
    case 0x08u: /* READ */
        read_blocks(b, lba6, (c[4] != 0u) ? c[4] : 256u);
        break;
    case 0x0Au: /* WRITE */
        write_blocks(b, lba6, (c[4] != 0u) ? c[4] : 256u);
        break;
    case 0x0Bu: /* SEEK */
        if (there(b, lba6, 1u)) {
            done(b, GOOD);
        }
        break;
    case 0x15u: /* MODE SELECT */
        if (c[4] == 0u) {
            done(b, GOOD);
        } else {
            b->at = b->buffer;
            b->left = c[4];
            enter(b, SCSI_DATA_OUT);
        }
        break;
    case 0x1Au: /* MODE SENSE */
        mode_sense(b);
        break;
    case 0x1Du: /* SEND DIAGNOSTIC: the self-test alone */
        if (be16(c + 3) != 0u) {
            refuse(b, KEY_ILLEGAL, CODE_FIELD);
        } else {
            done(b, GOOD);
        }
        break;
    case 0x25u: /* READ CAPACITY */
        put32(b->buffer, blocks(b) - 1u);
        put32(b->buffer + 4, SCSI_BLOCK);
        answer(b, 8u, 8u);
        break;
    case 0x28u: /* READ (10) */
        read_blocks(b, be32(c + 2), be16(c + 7));
        break;
    case 0x2Au: /* WRITE (10) */
    case 0x2Eu: /* WRITE AND VERIFY */
        write_blocks(b, be32(c + 2), be16(c + 7));
        break;
    case 0x2Bu: /* SEEK (10) */
        if (there(b, be32(c + 2), 1u)) {
            done(b, GOOD);
        }
        break;
    case 0x2Fu: /* VERIFY, but not against what the initiator has */
        if ((c[1] & 2u) != 0u) {
            refuse(b, KEY_ILLEGAL, CODE_FIELD);
        } else if (there(b, be32(c + 2), be16(c + 7))) {
            later(b, SCSI_STATUS, SEEK_US);
            b->status = GOOD;
            b->message = MSG_COMPLETE;
        }
        break;
    default:
        refuse(b, KEY_ILLEGAL, CODE_OPERATION);
        break;
    }
}

/* How long a command is, by its group; the reserved ones are refused at
 * six. */
static uint32_t length(uint8_t op)
{
    return (op >= 0x20u && op < 0x60u) ? 10u : 6u;
}

/* ------------------------------------------------------------------ */
/* The bytes                                                           */
/* ------------------------------------------------------------------ */

static void message(scsi_bus_t *b, bool atn)
{
    const uint8_t first = b->buffer[0];

    if (first == MSG_EXTENDED &&
        (b->have < 2u ||
         b->have < 2u + ((b->buffer[1] != 0u) ? b->buffer[1] : 256u))) {
        enter(b, SCSI_MESSAGE_OUT); /* there is more of it */
        return;
    }
    b->have = 0u;
    if (first == MSG_ABORT) {
        let_go(b);
    } else if (first == MSG_RESET) {
        disk(b)->attention = true;
        let_go(b);
    } else if (first == MSG_EXTENDED) {
        b->message = MSG_REJECT;
        enter(b, SCSI_MESSAGE_IN);
    } else {
        if (first >= MSG_IDENTIFY) {
            b->lun = first & 7u;
            b->identified = true;
        }
        enter(b, atn ? SCSI_MESSAGE_OUT : SCSI_COMMAND);
    }
}

void scsi_bus_ack(scsi_bus_t *b, uint8_t data)
{
    if (!b->req) {
        return;
    }
    b->req = false;
    switch (b->phase) {
    case SCSI_COMMAND:
        b->command[b->have++] = data;
        break;
    case SCSI_DATA_OUT:
        *b->at++ = data;
        b->left--;
        break;
    case SCSI_DATA_IN:
        b->at++;
        b->left--;
        break;
    case SCSI_MESSAGE_OUT:
        if (b->have < sizeof(b->buffer)) {
            b->buffer[b->have] = data;
        }
        b->have++;
        break;
    default:
        break;
    }
}

void scsi_bus_acked(scsi_bus_t *b, bool atn)
{
    if (!b->bsy || b->req || b->selecting || b->wait_us != 0u) {
        return;
    }
    switch (b->phase) {
    case SCSI_COMMAND:
        if (b->have < length(b->command[0])) {
            enter(b, SCSI_COMMAND);
            return;
        }
        if (!b->identified) {
            b->lun = b->command[1] >> 5; /* as the first SCSI says it */
        }
        obey(b);
        break;
    case SCSI_DATA_OUT:
        if (b->left != 0u) {
            enter(b, SCSI_DATA_OUT);
        } else if (b->sectors != 0u) {
            b->wrote += b->sectors;
            b->status = GOOD;
            b->message = MSG_COMPLETE;
            later(b, SCSI_STATUS, SEEK_US);
        } else {
            mode_selected(b);
        }
        break;
    case SCSI_DATA_IN:
        if (b->left != 0u) {
            enter(b, SCSI_DATA_IN);
        } else {
            b->read += b->sectors;
            enter(b, SCSI_STATUS);
        }
        break;
    case SCSI_STATUS:
        enter(b, SCSI_MESSAGE_IN);
        break;
    case SCSI_MESSAGE_OUT:
        message(b, atn);
        break;
    default:
        if (b->message == MSG_REJECT) {
            enter(b, atn ? SCSI_MESSAGE_OUT : SCSI_COMMAND);
        } else {
            let_go(b);
        }
        break;
    }
}

void scsi_bus_go(scsi_bus_t *b)
{
    if (b->wait_us != 0u) {
        b->wait_us = 0u;
        enter(b, b->next);
    }
}

/* ------------------------------------------------------------------ */
/* Selection                                                           */
/* ------------------------------------------------------------------ */

bool scsi_bus_select(scsi_bus_t *b, uint8_t ids)
{
    uint32_t on = 0u;

    for (uint32_t i = 0u; i < SCSI_IDS; i++) {
        on += (ids >> i) & 1u;
    }
    if (b->bsy || on > 2u) { /* its own address and one other */
        return false;
    }
    for (uint32_t i = 0u; i < SCSI_IDS; i++) {
        if (((ids >> i) & 1u) != 0u && b->disk[i].media.data != NULL &&
            b->disk[i].media.size >= SCSI_BLOCK) {
            b->id = (uint8_t)i;
            b->lun = 0u;
            b->identified = false;
            b->have = 0u;
            b->bsy = true;
            b->selecting = true;
            return true;
        }
    }
    return false;
}

void scsi_bus_selected(scsi_bus_t *b, bool atn)
{
    if (b->selecting) {
        b->selecting = false;
        enter(b, atn ? SCSI_MESSAGE_OUT : SCSI_COMMAND);
    }
}

void scsi_bus_reset(scsi_bus_t *b)
{
    let_go(b);
    for (uint32_t i = 0u; i < SCSI_IDS; i++) {
        b->disk[i].attention = true;
        b->disk[i].key = KEY_NONE;
        b->disk[i].code = 0u;
        b->disk[i].located = false;
    }
}

void scsi_bus_init(scsi_bus_t *b)
{
    scsi_bus_reset(b);
    b->read = 0u;
    b->wrote = 0u;
}
