/* SPDX-License-Identifier: Apache-2.0 */
/*
 * falcon_disk.c - the Falcon's two cables for a hard disk: IDE inside, and
 * an NCR 5380 with a SCSI bus behind the ST's DMA chip. The machine's disk
 * is on one of them, and the other is empty.
 *
 * The IDE port is sixteen bits, and a sector's first byte is the low half of
 * the drive's first word, the high half of the processor's bus: so a disk
 * written by a Falcon has its bytes in pairs the other way about to a PC.
 * An image here is in the order the machine's memory has, as one of a SCSI
 * disk is, and the pairs are turned as they go by. What the drive says of
 * itself is words, and comes as they are.
 */

#include "falcon.h"

#define BURST 512u
#define PERIODS_A_BYTE 4u /* 2 MB a second: half of what a TT's can */
#define PERIODS_A_US 8u

enum { FOR_NOTHING = 0, FOR_THE_BUS, FOR_BYTES };

/* One wire, active low, with the floppy controller on it too. */
static void asks(falcon_t *f)
{
    st_drive_asks(f->s, f->ide.irq || f->ncr.irq);
}

static void written(void *ctx, const emu_media_t *disk)
{
    const st_t *const s = ((falcon_t *)ctx)->s;

    if (s->io.disk_written != NULL) {
        s->io.disk_written(s->io.disk_ctx, disk);
    }
}

/* ------------------------------------------------------------------ */
/* IDE                                                                 */
/* ------------------------------------------------------------------ */

static void ide_moved(void *ctx)
{
    falcon_t *const f = ctx;

    asks(f);
    if (f->ide.wait_us == 0u) {
        falcon_at(f, FALCON_EV_IDE, ST_NEVER);
    } else if (f->at[FALCON_EV_IDE] == ST_NEVER) {
        falcon_at(f, FALCON_EV_IDE,
                  st_now(f->s) + (uint64_t)f->ide.wait_us * PERIODS_A_US);
    }
}

/* The drive's register: a long word has each, so that one of the port is two
 * words of a sector. Four address lines, the highest its second select;
 * PORT, or NOTHING's. */
enum { PORT = 0, NOT_ONE = ATA_ALTERNATE + 1 };

static uint32_t ide_reg(uint32_t off)
{
    const uint32_t reg = off >> 2;

    return (reg < 8u) ? reg : (reg == 14u) ? (uint32_t)ATA_ALTERNATE : NOT_ONE;
}

static uint32_t swap(uint32_t v)
{
    return ((v & 0xFFu) << 8) | ((v >> 8) & 0xFFu);
}

emu_fault_t falcon_ide_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    falcon_t *const f = ctx;
    const uint32_t reg = ide_reg(off);

    if (reg == PORT) {
        const bool turned = ata_sector_goes_by(&f->ide);
        const uint32_t v = ata_read_data(&f->ide);

        *out = turned ? swap(v) : v;
        if (size == 1u) {
            *out = ((off & 1u) != 0u) ? *out & 0xFFu : *out >> 8;
        }
        return EMU_FAULT_NONE;
    }
    *out = (size == 2u) ? 0xFFFFu : 0xFFu;
    if (reg != NOT_ONE && (size == 2u || (off & 1u) != 0u)) {
        *out = (*out & 0xFF00u) | ata_read(&f->ide, reg);
    }
    return EMU_FAULT_NONE;
}

emu_fault_t falcon_ide_write(void *ctx, uint32_t off, uint32_t size, uint32_t v)
{
    falcon_t *const f = ctx;
    const uint32_t reg = ide_reg(off);

    if (reg == PORT) {
        const uint32_t w = (size == 2u) ? v : ((off & 1u) != 0u) ? v & 0xFFu : v << 8;

        ata_write_data(&f->ide,
                       (uint16_t)(ata_sector_goes_by(&f->ide) ? swap(w) : w));
    } else if (reg != NOT_ONE && (size == 2u || (off & 1u) != 0u)) {
        ata_write(&f->ide, reg, (uint8_t)v);
    }
    return EMU_FAULT_NONE;
}

/* ------------------------------------------------------------------ */
/* SCSI                                                                */
/* ------------------------------------------------------------------ */

/* The chip wants a byte moved, and the DMA chip is set to go that way. */
static bool flows(const falcon_t *f)
{
    return f->ncr.drq && st_dma_flows(f->s, f->ncr.dma == NCR5380_SEND);
}

static void scsi_moved(void *ctx)
{
    falcon_t *const f = ctx;
    uint8_t what = FOR_NOTHING;
    uint64_t when = ST_NEVER;

    if (f->scsi_busy) {
        return; /* once, at the burst's end */
    }
    asks(f);
    if (f->scsi.wait_us != 0u) {
        what = FOR_THE_BUS;
        when = st_now(f->s) + (uint64_t)f->scsi.wait_us * PERIODS_A_US;
    } else if (flows(f)) {
        what = FOR_BYTES;
        when = st_now(f->s) + BURST * PERIODS_A_BYTE;
    }
    if (what != f->scsi_for) {
        f->scsi_for = what;
        falcon_at(f, FALCON_EV_SCSI, when);
    }
}

void falcon_scsi_event(falcon_t *f)
{
    const uint8_t what = f->scsi_for;

    f->scsi_for = FOR_NOTHING;
    if (what == FOR_THE_BUS) {
        scsi_bus_go(&f->scsi);
        ncr5380_bus_moved(&f->ncr);
        return;
    }
    /* Nobody tells the chip which byte is the last: it finds the bus in
     * another phase. */
    f->scsi_busy = true;
    for (uint32_t i = 0u; i < BURST && flows(f); i++) {
        uint8_t v;

        if (f->ncr.dma != NCR5380_SEND) {
            (void)st_dma_put(f->s, ncr5380_take(&f->ncr, false));
        } else if (st_dma_get(f->s, &v)) {
            ncr5380_give(&f->ncr, v, false);
        }
    }
    f->scsi_busy = false;
    scsi_moved(f);
}

uint8_t falcon_scsi_read(st_t *s, uint32_t reg)
{
    return ncr5380_read(&falcon_of(s)->ncr, reg);
}

void falcon_scsi_write(st_t *s, uint32_t reg, uint8_t v)
{
    ncr5380_write(&falcon_of(s)->ncr, reg, v);
}

void falcon_dma_moved(st_t *s)
{
    scsi_moved(falcon_of(s));
}

/* ------------------------------------------------------------------ */
/* Both                                                                */
/* ------------------------------------------------------------------ */

void falcon_disk_init(falcon_t *f)
{
    static const emu_media_t k_none;

    f->ide.media = f->scsi_disk ? k_none : f->s->io.disk;
    f->ide.moved = ide_moved;
    f->ide.written = written;
    f->ide.ctx = f;
    f->ide.read = f->ide.wrote = 0u;

    f->scsi.disk[0].media = f->scsi_disk ? f->s->io.disk : k_none;
    f->scsi.written = written;
    f->scsi.ctx = f;
    scsi_bus_init(&f->scsi);
    f->ncr.bus = &f->scsi;
    f->ncr.moved = scsi_moved;
    f->ncr.ctx = f;
}

void falcon_disk_reset(falcon_t *f)
{
    f->scsi_busy = false;
    f->scsi_for = FOR_NOTHING;
    falcon_at(f, FALCON_EV_SCSI, ST_NEVER);
    ncr5380_reset(&f->ncr);
    falcon_at(f, FALCON_EV_IDE, ST_NEVER);
    ata_reset(&f->ide);
}
