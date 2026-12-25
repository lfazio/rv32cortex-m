/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ata.c - see ata.h.
 */

#include "m68k/ata.h"

#include <string.h>

#define SECTOR 512u

/* What finding a sector takes, and what each one after it does: a drive of
 * those years, four milliseconds of head and turn, and two megabytes a
 * second. */
#define FIND_US 4000u
#define NEXT_US 250u
#define SOON_US 50u /* a command that reaches no sector */

#define MOST_AT_ONCE 16u

/* The head register; the control register. */
#define H_LBA 0x40u
#define H_SECOND 0x10u
#define C_NO_INTERRUPT 0x02u
#define C_RESET 0x04u

enum { NOTHING, READING, WRITING, TELLING, FINISHING, STARTING };

#define READY (ATA_S_DRDY | ATA_S_DSC)

static uint32_t total(const ata_disk_t *d)
{
    return d->media.size / SECTOR;
}

static bool there(const ata_disk_t *d)
{
    return d->media.data != NULL && total(d) != 0u;
}

static bool second(const ata_disk_t *d)
{
    return (d->head & H_SECOND) != 0u;
}

/* The line, from what waits and what is allowed. */
static void moved(ata_disk_t *d)
{
    d->irq = d->pending && (d->control & C_NO_INTERRUPT) == 0u && !second(d);
    d->moved(d->ctx);
}

static void busy(ata_disk_t *d, uint8_t doing, uint32_t us)
{
    d->doing = doing;
    d->status = ATA_S_BSY;
    d->words = 0u;
    d->wait_us = us;
}

static void end(ata_disk_t *d, uint8_t error)
{
    d->doing = NOTHING;
    d->words = 0u;
    d->error = error;
    d->status = (uint8_t)(READY | ((error != 0u) ? ATA_S_ERR : 0u));
    d->pending = true;
}

/* ------------------------------------------------------------------ */
/* Where a sector is                                                   */
/* ------------------------------------------------------------------ */

/* The one the registers name, or none: UINT32_MAX. */
static uint32_t named(const ata_disk_t *d)
{
    const uint32_t cylinder = d->cylinder[0] | ((uint32_t)d->cylinder[1] << 8);
    const uint32_t head = d->head & 15u;

    if ((d->head & H_LBA) != 0u) {
        return d->sector | (cylinder << 8) | (head << 24);
    }
    if (d->sector == 0u || d->sector > d->sectors[1] || head >= d->heads[1]) {
        return UINT32_MAX;
    }
    return (cylinder * d->heads[1] + head) * d->sectors[1] + d->sector - 1u;
}

/* And the registers, naming this one. */
static void name(ata_disk_t *d, uint32_t lba)
{
    uint32_t cylinder = lba >> 8;
    uint32_t head = lba >> 24;

    if ((d->head & H_LBA) != 0u) {
        d->sector = (uint8_t)lba;
    } else {
        d->sector = (uint8_t)(lba % d->sectors[1] + 1u);
        cylinder = lba / d->sectors[1] / d->heads[1];
        head = lba / d->sectors[1] % d->heads[1];
    }
    d->cylinder[0] = (uint8_t)cylinder;
    d->cylinder[1] = (uint8_t)(cylinder >> 8);
    d->head = (uint8_t)((d->head & 0xF0u) | (head & 15u));
}

/*
 * A drive of this many sectors says it has so many heads and so many sectors
 * to a track: the largest cylinder of a few that divides it, so that a
 * program which counts by them reaches the last one.
 */
static void geometry(ata_disk_t *d)
{
    static const uint8_t k[][2] = {{16u, 63u}, {15u, 63u}, {16u, 32u}, {8u, 32u},
                                   {4u, 32u},  {4u, 16u},  {2u, 16u},  {2u, 8u},
                                   {1u, 8u},   {1u, 1u}};
    uint32_t i = 0u;

    while (total(d) % ((uint32_t)k[i][0] * k[i][1]) != 0u) {
        i++;
    }
    if (total(d) / ((uint32_t)k[i][0] * k[i][1]) > 65535u) {
        i = 0u; /* and the last few are for the ones that count from 0 */
    }
    d->heads[0] = d->heads[1] = k[i][0];
    d->sectors[0] = d->sectors[1] = k[i][1];
    d->cylinders = total(d) / ((uint32_t)k[i][0] * k[i][1]);
    d->cylinders = (d->cylinders < 65535u) ? d->cylinders : 65535u;
}

/* ------------------------------------------------------------------ */
/* IDENTIFY                                                            */
/* ------------------------------------------------------------------ */

static void put(ata_disk_t *d, uint32_t word, uint32_t v)
{
    d->identity[2u * word] = (uint8_t)v;
    d->identity[2u * word + 1u] = (uint8_t)(v >> 8);
}

/* A text has its first character in a word's high half. */
static void put_text(ata_disk_t *d, uint32_t word, uint32_t words, const char *s)
{
    for (uint32_t i = 0u; i < 2u * words; i++) {
        d->identity[2u * word + (i ^ 1u)] = (uint8_t)((*s != '\0') ? *s++ : ' ');
    }
}

static void identify(ata_disk_t *d)
{
    const uint32_t reached = total(d) / d->heads[1] / d->sectors[1];
    const uint32_t cylinders = (reached < 65535u) ? reached : 65535u;
    const uint32_t capacity = cylinders * d->heads[1] * d->sectors[1];

    memset(d->identity, 0, sizeof(d->identity));
    put(d, 0u, 0x0040u); /* fixed */
    put(d, 1u, d->cylinders);
    put(d, 3u, d->heads[0]);
    put(d, 4u, d->sectors[0] * SECTOR);
    put(d, 5u, SECTOR);
    put(d, 6u, d->sectors[0]);
    put_text(d, 10u, 10u, "1");
    put_text(d, 23u, 4u, "1.0");
    put_text(d, 27u, 20u, "EMULATED DISK");
    put(d, 47u, MOST_AT_ONCE);
    put(d, 49u, 0x0200u); /* LBA */
    put(d, 51u, 0x0200u); /* the port's mode 2 */
    put(d, 53u, 1u); /* the five that follow */
    put(d, 54u, cylinders);
    put(d, 55u, d->heads[1]);
    put(d, 56u, d->sectors[1]);
    put(d, 57u, capacity);
    put(d, 58u, capacity >> 16);
    put(d, 59u, (d->many != 0u) ? 0x100u | d->many : 0u);
    put(d, 60u, total(d));
    put(d, 61u, total(d) >> 16);
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */

/* How many sectors this turn of the port is: none past the last there is. */
static uint32_t turn(const ata_disk_t *d)
{
    const uint32_t asked = (d->left < d->block) ? d->left : d->block;
    const uint32_t more = total(d) - d->lba;

    return (asked < more) ? asked : more;
}

/* The port has the next ones of a command, to read or to fill. */
static void offer(ata_disk_t *d)
{
    d->at = d->media.data + (size_t)d->lba * SECTOR;
    d->words = turn(d) * SECTOR / 2u;
    d->status = READY | ATA_S_DRQ;
}

/* Sectors, one way or the other, `block` at a time. */
static void move(ata_disk_t *d, bool out, uint32_t block)
{
    const uint32_t from = named(d);

    d->left = (d->count != 0u) ? d->count : 256u;
    d->block = block;
    if (from >= total(d)) {
        end(d, ATA_E_IDNF);
        return;
    }
    d->lba = from;
    if (!out) {
        busy(d, READING, FIND_US);
        return;
    }
    if (d->media.read_only) {
        end(d, ATA_E_ABRT);
        return;
    }
    if (d->written != NULL) {
        d->written(d->ctx, &d->media);
    }
    /* The first is asked for by the status alone. */
    d->doing = WRITING;
    offer(d);
}

/* The signature, and nothing wrong with it. */
static void started(ata_disk_t *d)
{
    end(d, 0u);
    d->error = 1u;
    d->count = 1u;
    d->sector = 1u;
    d->cylinder[0] = d->cylinder[1] = 0u;
    d->head = 0u;
}

static void command(ata_disk_t *d, uint8_t v)
{
    d->pending = false;
    d->error = 0u;
    d->wait_us = 0u;
    if (v == 0x90u) { /* EXECUTE DIAGNOSTIC: for both, and neither is chosen */
        d->head &= (uint8_t)~H_SECOND;
        busy(d, STARTING, FIND_US);
        return;
    }
    if (second(d)) {
        return;
    }
    switch (v) {
    case 0x20u: /* READ SECTORS */
    case 0x21u:
        move(d, false, 1u);
        return;
    case 0x30u: /* WRITE SECTORS */
    case 0x31u:
        move(d, true, 1u);
        return;
    case 0xC4u: /* READ MULTIPLE */
    case 0xC5u: /* WRITE MULTIPLE */
        if (d->many == 0u) {
            end(d, ATA_E_ABRT);
        } else {
            move(d, v == 0xC5u, d->many);
        }
        return;
    case 0xC6u: /* SET MULTIPLE MODE */
        if (d->count > MOST_AT_ONCE || (d->count & (d->count - 1u)) != 0u) {
            d->many = 0u;
            end(d, ATA_E_ABRT);
            return;
        }
        d->many = d->count;
        break;
    case 0x40u: /* READ VERIFY SECTORS */
    case 0x41u:
    case 0x70u: /* SEEK */
        if (named(d) >= total(d)) {
            end(d, ATA_E_IDNF);
            return;
        }
        break;
    case 0x91u: /* INITIALIZE DEVICE PARAMETERS */
        if (d->count == 0u) {
            end(d, ATA_E_ABRT);
            return;
        }
        d->heads[1] = (d->head & 15u) + 1u;
        d->sectors[1] = d->count;
        break;
    case 0xECu: /* IDENTIFY DEVICE */
        busy(d, TELLING, NEXT_US);
        return;
    case 0xE5u: /* CHECK POWER MODE: it turns */
    case 0x98u:
        d->count = 0xFFu;
        break;
    case 0x10u: /* RECALIBRATE */
    case 0x94u: /* STANDBY, IDLE, and SLEEP, by their two names */
    case 0x95u:
    case 0x96u:
    case 0x97u:
    case 0x99u:
    case 0xE0u:
    case 0xE1u:
    case 0xE2u:
    case 0xE3u:
    case 0xE6u:
    case 0xE7u: /* FLUSH CACHE */
    case 0xEFu: /* SET FEATURES */
        break;
    default:
        end(d, ATA_E_ABRT);
        return;
    }
    busy(d, FINISHING, SOON_US);
}

void ata_go(ata_disk_t *d)
{
    d->wait_us = 0u;
    switch (d->doing) {
    case READING:
        offer(d);
        d->pending = true;
        break;
    case WRITING: /* what was put in the port is on the disk */
        if (d->left == 0u) {
            end(d, 0u);
        } else if (d->lba >= total(d)) {
            name(d, d->lba);
            end(d, ATA_E_IDNF);
        } else {
            offer(d);
            d->pending = true;
        }
        break;
    case TELLING:
        identify(d);
        d->at = d->identity;
        d->words = sizeof(d->identity) / 2u;
        d->status = READY | ATA_S_DRQ;
        d->pending = true;
        break;
    case STARTING:
        started(d);
        break;
    default:
        end(d, 0u);
        break;
    }
    moved(d);
}

/* ------------------------------------------------------------------ */
/* The port                                                            */
/* ------------------------------------------------------------------ */

/* All of this turn has gone by. */
static void turned(ata_disk_t *d)
{
    uint32_t n;

    if (d->doing == TELLING) {
        d->doing = NOTHING;
        d->status = READY;
        return;
    }
    n = turn(d);
    d->lba += n;
    d->left -= n;
    d->count = (uint8_t)d->left;
    if (d->doing == WRITING) {
        d->wrote += n;
        name(d, d->lba - 1u);
        busy(d, WRITING, NEXT_US * n);
        return;
    }
    d->read += n;
    name(d, d->lba - 1u);
    if (d->left == 0u) {
        d->doing = NOTHING;
        d->status = READY; /* and nothing says so */
    } else if (d->lba >= total(d)) {
        name(d, d->lba);
        end(d, ATA_E_IDNF);
    } else {
        busy(d, READING, NEXT_US * turn(d));
    }
}

bool ata_sector_goes_by(const ata_disk_t *d)
{
    return d->words != 0u && d->doing != TELLING;
}

uint16_t ata_read_data(ata_disk_t *d)
{
    uint16_t v;

    if (d->words == 0u || d->doing == WRITING || second(d)) {
        return 0xFFFFu;
    }
    v = (uint16_t)(d->at[0] | (d->at[1] << 8));
    d->at += 2;
    if (--d->words == 0u) {
        turned(d);
        moved(d);
    }
    return v;
}

void ata_write_data(ata_disk_t *d, uint16_t v)
{
    if (d->words == 0u || d->doing != WRITING || second(d)) {
        return;
    }
    d->at[0] = (uint8_t)v;
    d->at[1] = (uint8_t)(v >> 8);
    d->at += 2;
    if (--d->words == 0u) {
        turned(d);
        moved(d);
    }
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

void ata_reset(ata_disk_t *d)
{
    d->features = 0u;
    d->control = 0u;
    d->pending = false;
    d->many = 0u;
    d->head = 0u;
    d->wait_us = 0u;
    d->doing = NOTHING;
    d->words = 0u;
    d->left = 0u;
    if (there(d)) {
        /* it turns already: a machine that is switched on has waited */
        geometry(d);
        started(d);
        d->pending = false; /* and this interrupts nobody */
    }
    moved(d);
}

uint8_t ata_read(ata_disk_t *d, uint32_t reg)
{
    if (!there(d)) {
        return 0xFFu; /* the cable's own resistors */
    }
    if ((d->status & ATA_S_BSY) != 0u && reg != ATA_STATUS && !second(d)) {
        return d->status; /* the others are not the program's to read */
    }
    switch (reg) {
    case ATA_ERROR:
        return d->error;
    case ATA_COUNT:
        return d->count;
    case ATA_SECTOR:
        return d->sector;
    case ATA_CYLINDER_LOW:
        return d->cylinder[0];
    case ATA_CYLINDER_HIGH:
        return d->cylinder[1];
    case ATA_HEAD:
        return d->head | 0xA0u;
    case ATA_STATUS:
        if (second(d)) {
            return 0u;
        }
        d->pending = false;
        moved(d);
        return d->status;
    default:
        return second(d) ? 0u : d->status;
    }
}

void ata_write(ata_disk_t *d, uint32_t reg, uint8_t v)
{
    if (!there(d)) {
        return;
    }
    if (reg == ATA_ALTERNATE) {
        const uint8_t was = d->control;

        d->control = v;
        if ((v & C_RESET) != 0u) {
            /* for as long as it is set, and a little */
            busy(d, STARTING, 0u);
            d->pending = false;
            d->many = 0u;
        } else if ((was & C_RESET) != 0u) {
            busy(d, STARTING, FIND_US);
        }
        moved(d);
        return;
    }
    if ((d->status & ATA_S_BSY) != 0u) {
        return; /* none is heard but that one */
    }
    switch (reg) {
    case ATA_ERROR:
        d->features = v;
        break;
    case ATA_COUNT:
        d->count = v;
        break;
    case ATA_SECTOR:
        d->sector = v;
        break;
    case ATA_CYLINDER_LOW:
        d->cylinder[0] = v;
        break;
    case ATA_CYLINDER_HIGH:
        d->cylinder[1] = v;
        break;
    case ATA_HEAD:
        d->head = v;
        moved(d);
        break;
    default:
        command(d, v);
        moved(d);
        break;
    }
}
