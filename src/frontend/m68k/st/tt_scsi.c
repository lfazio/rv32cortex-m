/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tt_scsi.c - the TT's SCSI bus: its NCR 5380, the DMA channel beside it,
 * and the machine's hard disk at address 0.
 *
 * The chip answers at once (ncr5380.h); what lasts is a disk finding its
 * place, and a transfer: a block at a time, at the 4 MB a second that the
 * manual gives the chip.
 */

#include "tt.h"

#define BURST 512u
#define PERIODS_A_BYTE 2u
#define PERIODS_A_US 8u

enum { FOR_NOTHING = 0, FOR_THE_BUS, FOR_BYTES };

/* The channel is on, and it goes the way the chip does. */
static bool flows(const tt_t *t)
{
    return t->ncr.drq && t->scsi_dma.on &&
           t->scsi_dma.out == (t->ncr.dma == NCR5380_SEND);
}

static void scsi_moved(void *ctx)
{
    tt_t *const t = ctx;
    const tt_dma_t *const d = &t->scsi_dma;
    uint8_t what = FOR_NOTHING;
    uint64_t when = ST_NEVER;

    if (t->scsi_busy) {
        return; /* once, at the burst's end */
    }
    mc68901_set_input(&t->mfp, TT_LINE_SCSI, t->ncr.irq);
    mc68901_set_input(&t->mfp, TT_LINE_SCSI_DMA, !d->zero && !d->error);
    if (t->scsi.wait_us != 0u) {
        what = FOR_THE_BUS;
        when = st_now(t->s) + (uint64_t)t->scsi.wait_us * PERIODS_A_US;
    } else if (flows(t)) {
        what = FOR_BYTES;
        when = st_now(t->s) + BURST * PERIODS_A_BYTE;
    }
    if (what != t->scsi_for) {
        t->scsi_for = what;
        tt_at(t, TT_EV_SCSI, when);
    }
}

void tt_scsi_event(tt_t *t)
{
    const uint8_t what = t->scsi_for;
    tt_dma_t *const d = &t->scsi_dma;

    t->scsi_for = FOR_NOTHING;
    if (what == FOR_THE_BUS) {
        scsi_bus_go(&t->scsi);
        ncr5380_bus_moved(&t->ncr);
        return;
    }
    t->scsi_busy = true;
    for (uint32_t i = 0u; i < BURST && flows(t); i++) {
        uint8_t v;

        if (!d->out) {
            tt_dma_in(t, d, ncr5380_take(&t->ncr, d->left == 1u));
        } else if (tt_dma_out(t, d, &v)) {
            ncr5380_give(&t->ncr, v, d->zero);
        }
    }
    t->scsi_busy = false;
    scsi_moved(t);
}

static void written(void *ctx, const emu_media_t *disk)
{
    const st_t *const s = ((tt_t *)ctx)->s;

    if (s->io.disk_written != NULL) {
        s->io.disk_written(s->io.disk_ctx, disk);
    }
}

void tt_scsi_init(tt_t *t)
{
    t->scsi.disk[0].media = t->s->io.disk;
    t->scsi.written = written;
    t->scsi.ctx = t;
    scsi_bus_init(&t->scsi);
    t->ncr.bus = &t->scsi;
    t->ncr.moved = scsi_moved;
    t->ncr.ctx = t;
}

void tt_scsi_reset(tt_t *t)
{
    t->scsi_busy = false;
    t->scsi_for = FOR_NOTHING;
    tt_at(t, TT_EV_SCSI, ST_NEVER);
    tt_dma_reset(&t->scsi_dma);
    ncr5380_reset(&t->ncr);
}

bool tt_scsi_read(tt_t *t, uint32_t off, uint32_t size, uint32_t *out)
{
    if (off < 0x80u) {
        const bool ok = tt_dma_read(&t->scsi_dma, off, size, out);

        scsi_moved(t);
        return ok;
    }
    if (off >= 0x90u) {
        return false;
    }
    *out = 0xFFu;
    if (size == 2u || (off & 1u) != 0u) {
        *out = ncr5380_read(&t->ncr, (off - 0x80u) / 2u);
    }
    if (size == 2u) {
        *out |= 0xFF00u;
    }
    return true;
}

bool tt_scsi_write(tt_t *t, uint32_t off, uint32_t size, uint32_t v)
{
    if (off < 0x80u) {
        const bool ok = tt_dma_write(&t->scsi_dma, off, size, v);

        scsi_moved(t);
        return ok;
    }
    if (off >= 0x90u) {
        return false;
    }
    if (size == 2u || (off & 1u) != 0u) {
        ncr5380_write(&t->ncr, (off - 0x80u) / 2u, (uint8_t)v);
    }
    return true;
}
