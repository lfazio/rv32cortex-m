/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ata.h - a disk on an IDE cable: the registers of ATA-2 (ANSI X3.279), and
 * the disk behind them.
 *
 * One drive, the first; the second is not there, and the first answers for
 * it with a status of nothing, as the standard has it do. Sectors go by a
 * port of 16 bits, one by one or, once a program has said so, several to an
 * interrupt. No DMA, no removable media, no security.
 *
 * It has no clock: what takes time says how long, in wait_us, and the
 * machine calls ata_go after that.
 */
#ifndef ATA_H
#define ATA_H

#include "emu/emu_machine.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The registers behind the two selects: 1 to 7, and the one of the second. */
enum {
    ATA_ERROR = 1, /* written, the features */
    ATA_COUNT,
    ATA_SECTOR,
    ATA_CYLINDER_LOW,
    ATA_CYLINDER_HIGH,
    ATA_HEAD,
    ATA_STATUS, /* written, the command */
    ATA_ALTERNATE /* the status, and no interrupt is over; written, control */
};

/* The status, and the error. */
enum {
    ATA_S_ERR = 0x01,
    ATA_S_DRQ = 0x08,
    ATA_S_DSC = 0x10,
    ATA_S_DRDY = 0x40,
    ATA_S_BSY = 0x80,
    ATA_E_ABRT = 0x04,
    ATA_E_IDNF = 0x10,
};

typedef struct {
    /* the machine's */
    emu_media_t media; /* no data: nothing is on the cable */
    /* INTRQ, or wait_us, may have changed. */
    void (*moved)(void *ctx);
    /* It is about to write on it; or NULL. */
    void (*written)(void *ctx, const emu_media_t *disk);
    void *ctx;

    bool irq; /* INTRQ, as the cable has it */
    uint32_t wait_us; /* busy for this long, or 0 */

    uint8_t features;
    uint8_t error;
    uint8_t count;
    uint8_t sector;
    uint8_t cylinder[2];
    uint8_t head;
    uint8_t status;
    uint8_t control;
    bool pending; /* an interrupt nobody has read the status for */

    uint32_t cylinders;
    uint32_t heads[2]; /* its own, and what a program asked for */
    uint32_t sectors[2];
    uint32_t many; /* sectors to an interrupt, for the two commands */

    uint8_t doing;
    uint32_t block; /* sectors to an interrupt, of this command */
    uint32_t left; /* sectors that have not begun */
    uint32_t lba; /* the first of those */
    uint8_t *at; /* what the port reads or writes */
    uint32_t words; /* of it, still */
    uint8_t identity[512];

    uint64_t read; /* sectors */
    uint64_t wrote;
} ata_disk_t;

/* Switched on, or its RESET line. The machine's fields first. */
void ata_reset(ata_disk_t *d);
/* What it was busy with is over. */
void ata_go(ata_disk_t *d);

uint8_t ata_read(ata_disk_t *d, uint32_t reg);
void ata_write(ata_disk_t *d, uint32_t reg, uint8_t v);
/* The port: a sector's first byte is the low half of its first word. */
uint16_t ata_read_data(ata_disk_t *d);
void ata_write_data(ata_disk_t *d, uint16_t v);
/* What is going by is a sector, and not the drive's own words. */
bool ata_sector_goes_by(const ata_disk_t *d);

#ifdef __cplusplus
}
#endif

#endif
