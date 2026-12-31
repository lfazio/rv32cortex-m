/* SPDX-License-Identifier: Apache-2.0 */
/*
 * amiga_disk.c - the floppy drives, and the half of Paula that reads and
 * writes them.
 *
 * The lines of a drive are chapter 8's of the Amiga Hardware Reference Manual
 * and appendix E's; the registers, chapter 8's. A disk here is an image of
 * AmigaDOS's sectors, 11 of 512 bytes on each of 160 tracks, and what is under
 * the head is made of them: each track as trackdisk writes it, which is a
 * convention of the system's software and not of the machine's -- two words of
 * nothing, the sync word twice, and the sector's place, a label, two sums and
 * the data, each long word's odd bits before its even ones. A track that is
 * written is read back into the image by the same convention; what is not such
 * a sector stays until the head leaves, and is counted as lost.
 *
 * A cell lasts seven colour clocks, 1.97 us, and a turn 101,344 of them.
 */
#include "amiga.h"

#include <string.h>

#define CELL 7u /* colour clocks */
#define TURN (AMIGA_TRACK_BYTES * 8u)
#define SECTORS 11u
#define SECTOR 512u
#define CYLINDERS 84u /* an image may have more than the usual 80 */
#define NO_TRACK 0xFFFFu
#define SPIN_UP 1400000u /* colour clocks: 0.4 s */
#define SWAP 3500000u    /* between two disks: a second */

#define LEN_ON 0x8000u
#define LEN_WRITE 0x4000u
#define ADK_WORDSYNC 0x0400u

/* CIA B's port B, all low when it is so */
#define PB_STEP 0x01u
#define PB_OUTWARDS 0x02u /* high: to track 0 */
#define PB_LOWER 0x04u    /* high: the lower head, side 0 */
#define PB_SEL0 0x08u
#define PB_MOTOR 0x80u

/* CIA A's port A */
#define PA_CHANGE 0x04u
#define PA_PROTECT 0x08u
#define PA_TRACK0 0x10u
#define PA_READY 0x20u

/* ------------------------------------------------------------------ */
/* A track's cells                                                     */
/* ------------------------------------------------------------------ */

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

/* A long word's worth of cells, the data in the even ones: a clock is written
 * between two noughts. `prev` is the cell before. */
static uint32_t with_clocks(uint32_t data, uint32_t prev)
{
    data &= 0x55555555u;
    return data | (~(data << 1 | data >> 1 | prev << 31) & 0xAAAAAAAAu);
}

typedef struct {
    uint8_t *p;
    uint32_t last;
} pen_t;

static void put_cells(pen_t *w, uint32_t data)
{
    const uint32_t v = with_clocks(data, w->last & 1u);

    put16(w->p, v >> 16);
    put16(w->p + 2, v);
    w->p += 4;
    w->last = v;
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* What a long word adds to a sum: its odd bits over its even ones. */
static uint32_t folded(uint32_t v)
{
    return (v ^ v >> 1) & 0x55555555u;
}

/* A sum has no odd bits. */
static void put_sum(pen_t *w, uint32_t sum)
{
    put_cells(w, 0u);
    put_cells(w, sum);
}

static uint32_t tracks_of(const emu_media_t *m)
{
    const uint32_t n = m->size / (SECTORS * SECTOR);

    return (n < 2u * CYLINDERS) ? n : 2u * CYLINDERS;
}

static void draw_track(amiga_drive_t *d, uint32_t track)
{
    pen_t w = {d->track, 0u};

    if (track >= tracks_of(&d->disk)) {
        memset(d->track, 0xAA, AMIGA_TRACK_BYTES);
        return;
    }
    for (uint32_t s = 0u; s < SECTORS; s++) {
        const uint8_t *const data = d->disk.data + (track * SECTORS + s) * SECTOR;
        const uint32_t info = 0xFF000000u | track << 16 | s << 8 | (SECTORS - s);
        uint32_t sum = 0u;

        put_cells(&w, 0u);
        put16(w.p, 0x4489u);
        put16(w.p + 2, 0x4489u);
        w.p += 4;
        w.last = 0x4489u;
        /* odd bits before even ones: which sector it is, a label of four long
         * words with nothing in it, their sum, the data's, and the data */
        put_cells(&w, info >> 1);
        put_cells(&w, info);
        for (uint32_t i = 0u; i < 8u; i++) {
            put_cells(&w, 0u);
        }
        put_sum(&w, folded(info));
        for (uint32_t i = 0u; i < SECTOR / 4u; i++) {
            sum ^= folded(get32(data + 4u * i));
        }
        put_sum(&w, sum);
        for (uint32_t i = 0u; i < SECTOR / 4u; i++) {
            put_cells(&w, get32(data + 4u * i) >> 1);
        }
        for (uint32_t i = 0u; i < SECTOR / 4u; i++) {
            put_cells(&w, get32(data + 4u * i));
        }
    }
    while (w.p < d->track + AMIGA_TRACK_BYTES) {
        put_cells(&w, 0u);
    }
}

/* 32 cells from any place of the turn. */
static uint32_t cells_at(const amiga_drive_t *d, uint32_t at)
{
    uint64_t v = 0u;

    for (uint32_t i = 0u; i < 5u; i++) {
        v = v << 8 | d->track[(at / 8u + i) % AMIGA_TRACK_BYTES];
    }
    return (uint32_t)(v >> (8u - at % 8u));
}

static uint32_t read_long(const amiga_drive_t *d, uint32_t at, uint32_t apart)
{
    return (cells_at(d, at) & 0x55555555u) << 1 |
           (cells_at(d, at + 8u * apart) & 0x55555555u);
}

/* Is there a sector whose sync words begin there? It goes into the image. */
static bool take_sector(amiga_drive_t *d, uint32_t track, uint32_t at)
{
    const uint32_t info = read_long(d, at + 32u, 4u);
    const uint32_t s = info >> 8 & 0xFFu;
    const uint32_t body = at + 8u * (4u + 8u + 32u + 8u + 8u);
    uint32_t sum = 0u;
    uint8_t *data;

    if (info >> 24 != 0xFFu || (info >> 16 & 0xFFu) != track || s >= SECTORS) {
        return false;
    }
    for (uint32_t i = 0u; i < 10u; i++) {
        sum ^= cells_at(d, at + 32u + 32u * i);
    }
    if ((sum & 0x55555555u) != read_long(d, at + 8u * 44u, 4u)) {
        return false;
    }
    sum = 0u;
    for (uint32_t i = 0u; i < 2u * SECTOR / 4u; i++) {
        sum ^= cells_at(d, body + 32u * i);
    }
    if ((sum & 0x55555555u) != read_long(d, at + 8u * 52u, 4u)) {
        return false;
    }
    data = d->disk.data + (track * SECTORS + s) * SECTOR;
    for (uint32_t i = 0u; i < SECTOR / 4u; i++) {
        const uint32_t v = read_long(d, body + 32u * i, SECTOR);

        put16(data + 4u * i, v >> 16);
        put16(data + 4u * i + 2, v);
    }
    return true;
}

/* What was written goes into the image, as far as it is sectors. */
static void keep_track(amiga_t *a, amiga_drive_t *d)
{
    uint32_t found = 0u;

    if (!d->dirty) {
        return;
    }
    d->dirty = false;
    if (d->loaded < tracks_of(&d->disk)) {
        if (!d->told && a->io.disk_written != NULL) {
            a->io.disk_written(a->io.disk_ctx, &d->disk);
        }
        d->told = true;
        for (uint32_t at = 0u; at < TURN; at++) {
            if (cells_at(d, at) == 0x44894489u && take_sector(d, d->loaded, at)) {
                found++;
            }
        }
    }
    a->disk.lost += (found < SECTORS) ? SECTORS - found : 0u;
}

/* The track under the head that is chosen. */
static const uint8_t *under(amiga_t *a, amiga_drive_t *d)
{
    const uint32_t track = 2u * d->cylinder + a->disk.side;

    if (d->loaded != track) {
        keep_track(a, d);
        draw_track(d, track);
        d->loaded = track;
    }
    return d->track;
}

/* ------------------------------------------------------------------ */
/* The drives' lines                                                   */
/* ------------------------------------------------------------------ */

static void lit(amiga_drive_t *d, uint8_t what)
{
    d->did = (d->did < what) ? what : d->did;
}

void amiga_disk_lights(amiga_t *a, uint8_t drive[EMU_FB_DRIVES])
{
    for (uint32_t i = 0u; i < EMU_FB_DRIVES; i++) {
        amiga_drive_t *const d = &a->disk.drive[i];

        if (d->motor) {
            lit(d, EMU_FB_DRIVE_TURNS);
        }
        drive[i] = d->here ? d->did : EMU_FB_DRIVE_IDLE;
        d->did = EMU_FB_DRIVE_IDLE;
    }
}

void amiga_disk_port(amiga_t *a, uint8_t pins)
{
    amiga_disk_t *const f = &a->disk;
    const uint8_t was = f->pins;

    amiga_disk_run(a, a->agnus.at);
    f->pins = pins;
    f->side = ((pins & PB_LOWER) != 0u) ? 0u : 1u;
    for (uint32_t i = 0u; i < AMIGA_DRIVES; i++) {
        amiga_drive_t *const d = &f->drive[i];
        const bool selected = (pins & PB_SEL0 << i) == 0u;

        if (selected && !d->selected) {
            const bool motor = (pins & PB_MOTOR) == 0u;

            if (motor && !d->motor) {
                d->spins_at = a->agnus.at + SPIN_UP;
            }
            d->motor = motor;
        }
        d->selected = selected;
        /* the head moves as the pulse ends */
        if (selected && (pins & PB_STEP) != 0u && (was & PB_STEP) == 0u) {
            lit(d, EMU_FB_DRIVE_READS);
            if ((pins & PB_OUTWARDS) != 0u) {
                d->cylinder -= (d->cylinder != 0u) ? 1u : 0u;
            } else if (d->cylinder < CYLINDERS - 1u) {
                d->cylinder++;
            }
            if (d->disk.data != NULL) {
                d->changed = false;
            }
        }
    }
}

uint8_t amiga_disk_says(amiga_t *a)
{
    uint8_t v = PA_CHANGE | PA_PROTECT | PA_TRACK0 | PA_READY;

    for (uint32_t i = 0u; i < AMIGA_DRIVES; i++) {
        const amiga_drive_t *const d = &a->disk.drive[i];

        if (!d->here || !d->selected) {
            continue;
        }
        if (d->changed) {
            v &= (uint8_t)~PA_CHANGE;
        }
        if (d->disk.data == NULL || d->disk.read_only) {
            v &= (uint8_t)~PA_PROTECT;
        }
        if (d->cylinder == 0u) {
            v &= (uint8_t)~PA_TRACK0;
        }
        /* up to speed; or with the motor off its identification, which is 32
         * ones and a one is low. The drive in the case has none. */
        if (d->motor ? d->disk.data != NULL && a->agnus.at >= d->spins_at : i != 0u) {
            v &= (uint8_t)~PA_READY;
        }
    }
    return v;
}

/* ------------------------------------------------------------------ */
/* Paula                                                               */
/* ------------------------------------------------------------------ */

static bool dma_on(const amiga_t *a)
{
    return a->disk.on &&
           (a->agnus.dmacon & (AMIGA_DMA_ON | AMIGA_DMA_DSK)) ==
               (AMIGA_DMA_ON | AMIGA_DMA_DSK);
}

static void finished(amiga_t *a)
{
    a->disk.on = false;
    amiga_raise(a, AMIGA_INT_DSKBLK);
}

void amiga_disk_length(amiga_t *a, uint16_t v)
{
    amiga_disk_t *const f = &a->disk;
    const bool twice = (v & LEN_ON) != 0u && (f->len & LEN_ON) != 0u;

    f->len = v;
    if (!twice) {
        if ((v & LEN_ON) == 0u) {
            f->on = false;
        }
        return;
    }
    f->on = true;
    f->left = v & 0x3FFFu;
    f->held = 0u;
    f->synced = (a->adkcon & ADK_WORDSYNC) == 0u || (v & LEN_WRITE) != 0u;
    f->out = 0u;
    if (f->left == 0u) {
        finished(a);
    }
}

/* One of the three slots of a line. True if it was used. */
bool amiga_disk_slot(amiga_t *a)
{
    amiga_disk_t *const f = &a->disk;

    if (!f->on) {
        return false;
    }
    amiga_disk_run(a, a->agnus.at);
    if (!dma_on(a)) {
        return false;
    }
    if ((f->len & LEN_WRITE) != 0u) {
        if (f->left == 0u || f->held == AMIGA_DISK_FIFO) {
            return false;
        }
        f->fifo[f->held++] = amiga_get(a, f->pt);
        f->pt += 2u;
        f->left--;
        f->writes++;
        return true;
    }
    if (f->held == 0u || f->left == 0u) {
        return false;
    }
    {
        uint8_t *const p = a->chip + (f->pt & a->mask);

        amiga_dma_writes(a, f->pt & a->mask);
        put16(p, f->fifo[0]);
    }
    f->held--;
    memmove(&f->fifo[0], &f->fifo[1], sizeof(f->fifo) - sizeof(f->fifo[0]));
    f->pt += 2u;
    f->reads++;
    if (--f->left == 0u) {
        finished(a);
    }
    return true;
}

uint16_t amiga_disk_byte(amiga_t *a)
{
    amiga_disk_t *const f = &a->disk;
    uint16_t v;

    amiga_disk_run(a, a->agnus.at);
    v = (uint16_t)(f->byte | (f->byte_ready ? 0x8000u : 0u) |
                   (dma_on(a) ? 0x4000u : 0u) | ((f->len & LEN_WRITE) >> 1) |
                   ((f->shift == f->sync) ? 0x1000u : 0u));
    f->byte_ready = false;
    return v;
}

/* A cell comes by. */
static void cell_in(amiga_t *a, bool one)
{
    amiga_disk_t *const f = &a->disk;

    f->shift = (uint16_t)(f->shift << 1 | (one ? 1u : 0u));
    f->bits++;
    if (f->shift != f->sync) {
        f->equal = false;
    } else if (!f->equal) {
        f->equal = true;
        amiga_raise(a, AMIGA_INT_DSKSYN);
        if ((a->adkcon & ADK_WORDSYNC) != 0u) {
            /* the words are counted from here, and it is none of them if it is
             * the first */
            if (!f->synced || f->bits != 16u) {
                f->bits = 0u;
            }
            f->synced = true;
        }
    }
    if (f->bits == 8u || f->bits == 16u) {
        f->byte = (uint8_t)f->shift;
        f->byte_ready = true;
    }
    if (f->bits == 16u) {
        f->bits = 0u;
        if (dma_on(a) && f->synced && (f->len & LEN_WRITE) == 0u &&
            f->held < AMIGA_DISK_FIFO) {
            f->fifo[f->held++] = f->shift;
        }
    }
}

/* And one goes out. False if there is none. */
static bool cell_out(amiga_t *a, bool *one)
{
    amiga_disk_t *const f = &a->disk;

    if (f->out == 0u) {
        if (f->held == 0u) {
            return false;
        }
        f->word = f->fifo[0];
        f->held--;
        memmove(&f->fifo[0], &f->fifo[1], sizeof(f->fifo) - sizeof(f->fifo[0]));
        f->out = 16u;
    }
    f->out--;
    *one = (f->word >> f->out & 1u) != 0u;
    if (f->out == 0u && f->held == 0u && f->left == 0u) {
        finished(a);
    }
    return true;
}

void amiga_disk_run(amiga_t *a, uint64_t to)
{
    amiga_disk_t *const f = &a->disk;
    amiga_drive_t *d = NULL;
    uint8_t *cells = NULL;

    if (to < f->at + CELL) {
        return;
    }
    for (uint32_t i = 0u; i < AMIGA_DRIVES; i++) {
        amiga_drive_t *const it = &f->drive[i];

        if (it->here && it->selected && it->motor && it->disk.data != NULL) {
            d = it;
            break;
        }
    }
    if (d == NULL) {
        const uint64_t n = (to - f->at) / CELL;

        if (dma_on(a)) {
            /* it reads nothing, for as long as it is let */
            for (uint64_t i = 0u; i < n; i++) {
                bool one;

                if ((f->len & LEN_WRITE) != 0u) {
                    (void)cell_out(a, &one);
                } else {
                    cell_in(a, false);
                }
            }
        }
        f->at += n * CELL;
        f->cell = (uint32_t)((f->cell + n) % TURN);
        return;
    }
    (void)under(a, d);
    cells = d->track;
    if (dma_on(a)) {
        lit(d, ((f->len & LEN_WRITE) != 0u && !d->disk.read_only) ? EMU_FB_DRIVE_WRITES
                                                                  : EMU_FB_DRIVE_READS);
    }
    while (f->at + CELL <= to) {
        const uint32_t bit = 0x80u >> (f->cell & 7u);
        bool one;

        if ((f->len & LEN_WRITE) != 0u && dma_on(a) && !d->disk.read_only) {
            if (cell_out(a, &one)) {
                cells[f->cell / 8u] =
                    (uint8_t)((cells[f->cell / 8u] & ~bit) | (one ? bit : 0u));
                d->dirty = true;
            }
        } else if ((f->len & LEN_WRITE) != 0u && dma_on(a)) {
            (void)cell_out(a, &one);
        } else {
            cell_in(a, (cells[f->cell / 8u] & bit) != 0u);
        }
        f->at += CELL;
        if (++f->cell == TURN) {
            f->cell = 0u;
            mos8520_flag(&a->cia[1]); /* the index */
        }
    }
}

/* ------------------------------------------------------------------ */
/* Disks                                                               */
/* ------------------------------------------------------------------ */

static void insert(amiga_t *a, amiga_drive_t *d, const emu_media_t *m)
{
    keep_track(a, d);
    d->disk = *m;
    if (d->disk.size < SECTORS * SECTOR) {
        d->disk.data = NULL;
    }
    d->loaded = NO_TRACK;
    d->told = false;
    d->changed = true;
}

void amiga_disk_poll(amiga_t *a)
{
    static const emu_media_t k_none;
    unsigned which;
    emu_media_t disk;

    /* the platform may be asked for the image at any time */
    for (uint32_t i = 0u; i < AMIGA_DRIVES; i++) {
        amiga_drive_t *const d = &a->disk.drive[i];

        if (d->dirty && !a->disk.on) {
            keep_track(a, d);
        }
        if (d->next_at != 0u && a->agnus.at >= d->next_at) {
            d->next_at = 0u;
            insert(a, d, &d->next);
        }
    }
    if (a->io.new_disk != NULL &&
        a->io.new_disk(a->io.disk_ctx, a->agnus.frames, &which, &disk) &&
        which < AMIGA_DRIVES) {
        amiga_drive_t *const d = &a->disk.drive[which];

        insert(a, d, &k_none);
        d->here = true;
        d->next = disk;
        d->next_at = a->agnus.at + SWAP;
    }
}

void amiga_disk_reset(amiga_t *a)
{
    amiga_disk_t *const f = &a->disk;

    f->on = false;
    f->len = 0u;
    f->sync = 0u;
    f->held = 0u;
    f->left = 0u;
    f->byte_ready = false;
    f->pins = 0xFFu;
    f->side = 0u;
    for (uint32_t i = 0u; i < AMIGA_DRIVES; i++) {
        f->drive[i].motor = false;
        f->drive[i].selected = false;
    }
}

/* As it is switched on: what is in the drives is what the platform said. */
void amiga_disk_start(amiga_t *a)
{
    a->disk.at = a->agnus.at;
    for (uint32_t i = 0u; i < AMIGA_DRIVES; i++) {
        amiga_drive_t *const d = &a->disk.drive[i];

        insert(a, d, &a->io.floppy[i]);
        d->here = i == 0u || d->disk.data != NULL || a->drives > i;
    }
    amiga_disk_reset(a);
}
