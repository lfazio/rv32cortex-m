/* SPDX-License-Identifier: Apache-2.0 */
/*
 * st_fdc.c - the DMA chip and the WD1772, with a drive or two behind it.
 *
 * A disk is a .ST file -- its sectors, in order, 512 bytes each, so what
 * lies between them is made up and a protection that was there is lost --
 * or a .STX, which has for every track where each sector began, how long
 * it took to read, what the controller said of it and which of its bits
 * read differently each time. That is what a protection asks about: a
 * sector written slowly, with a CRC that is wrong on purpose. (Pasti's
 * format, from J. Louis-Guerin's "Pasti File Documentation" 0.5 and P.
 * Putnik's description; its author published none.)
 *
 * The disk turns: a sector is read when it comes under the head, at the
 * speed it goes by, sixteen bytes at a time, which is what the DMA chip
 * puts in memory at once and so all of it a program can watch.
 */

#include "st.h"

#include <string.h>

#define SECTOR 512u
#define TURN (ST_HZ / 5u) /* 300 a minute */
#define TRACK_BYTES 6250u /* of a turn, at 250 kbit/s */
#define MOST_IDS (TRACK_BYTES / 16u) /* and no data: more is a broken file */
#define BLOCK 16u /* the DMA chip's */

/* A .STX's flags: of a track, and of a sector -- which are the status the
 * controller gave, where they are not the format's own. */
#define T_DESCRIBED 0x01u
#define T_IMAGE 0x40u
#define T_SYNC 0x80u
#define F_UNEVEN 0x01u
#define F_CRC 0x08u
#define F_NO_DATA 0x10u
#define F_DELETED 0x20u
#define F_FUZZY 0x80u

/* The status register. The first four are lines, on type I's. */
#define S_MOTOR 0x80u
#define S_PROTECT 0x40u
#define S_SPUN_UP 0x20u
#define S_DELETED 0x20u
#define S_NOT_FOUND 0x10u
#define S_CRC 0x08u
#define S_LOST 0x04u
#define S_TRACK0 0x04u
#define S_INDEX 0x02u
#define S_BUSY 0x01u

/* The DMA mode register. */
#define M_REGISTER 6u /* A1 A0, above bit 0 */
#define M_HARD_DISK 0x08u
#define M_COUNT 0x10u
#define M_OFF 0x40u
#define M_FLOPPY 0x80u
#define M_WRITE 0x100u

enum {
    NOTHING,
    SPIN_UP, /* six turns                       */
    START, /* the disk is at speed            */
    SEEK, /* a type I command is over        */
    VERIFY, /* ... and an ID has been read     */
    SECTOR_IN, /* sixteen bytes of one            */
    SECTOR_END,
    ADDRESS, /* an ID, for Read Address         */
    TRACK, /* the index, for a whole turn     */
    TRACK_IN, /* sixteen bytes of it             */
    NOT_FOUND, /* five turns, for nothing         */
    INDEX, /* the interrupt on an index pulse */
};

/* ------------------------------------------------------------------ */
/* The DMA chip                                                        */
/* ------------------------------------------------------------------ */

static void count_down(st_fdc_t *f)
{
    f->address = (f->address + 16u) & 0xFFFFFEu;
    f->left -= 16u;
    if (f->left == 0u) {
        f->left = SECTOR;
        f->count--;
    }
}

/* A byte from the disk. It reaches memory sixteen at a time: six bytes of
 * an address stay in the chip until ten more follow. */
bool st_dma_put(st_t *s, uint8_t v)
{
    st_fdc_t *const f = &s->fdc;

    if (f->count == 0u) {
        return false;
    }
    f->fifo[f->held++] = v;
    if (f->held == sizeof(f->fifo)) {
        f->held = 0u;
        if (f->address + sizeof(f->fifo) <= s->ram_size) {
            m68k_dma_writes(s->cpu, f->address, sizeof(f->fifo),
                            st_cpu_time(s, s->happening));
            memcpy(s->ram + f->address, f->fifo, sizeof(f->fifo));
#if EMU_HAVE_JIT
            m68k_code_wrote(s->cpu, f->address, sizeof(f->fifo));
#endif
        }
        count_down(f);
    }
    return true;
}

/* A byte for it. */
bool st_dma_get(st_t *s, uint8_t *v)
{
    st_fdc_t *const f = &s->fdc;

    *v = 0u;
    if (f->held == 0u) {
        if (f->count == 0u) {
            return false;
        }
        for (uint32_t i = 0u; i < sizeof(f->fifo); i++) {
            f->fifo[i] =
                (f->address + i < s->ram_size) ? s->ram[f->address + i] : 0xFFu;
        }
        f->held = sizeof(f->fifo);
        count_down(f);
    }
    *v = f->fifo[sizeof(f->fifo) - f->held--];
    return true;
}

bool st_dma_flows(const st_t *s, bool out)
{
    const st_fdc_t *const f = &s->fdc;

    return (f->mode & (M_OFF | M_WRITE)) == (out ? M_WRITE : 0u) &&
           (f->count != 0u || (out && f->held != 0u));
}

/* The same two for the floppy disk, whose request it has to be listening
 * to. */
static bool dma_put(st_t *s, uint8_t v)
{
    return (s->fdc.mode & (M_OFF | M_WRITE | M_FLOPPY)) == M_FLOPPY &&
           st_dma_put(s, v);
}

static bool dma_get(st_t *s, uint8_t *v)
{
    *v = 0u;
    return (s->fdc.mode & (M_OFF | M_WRITE | M_FLOPPY)) == (M_WRITE | M_FLOPPY) &&
           st_dma_get(s, v);
}

/* ------------------------------------------------------------------ */
/* The disks                                                           */
/* ------------------------------------------------------------------ */

static uint32_t le16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
    return le16(p) | (le16(p + 2) << 16);
}

/* `n` bytes of the file at `at`, or NULL. Every address below comes from
 * the file, and is asked about here each time it is used. */
static uint8_t *bytes_at(const st_drive_t *d, uint64_t at, uint64_t n)
{
    return (at + n <= d->disk.size) ? d->disk.data + at : NULL;
}

/* A .ST: what it is, from its boot sector if that agrees with the size of
 * it and from the size alone if not. */
static void measure(st_drive_t *d)
{
    static const uint8_t k_sectors[] = {9u, 10u, 11u, 18u, 20u, 21u, 36u};
    const uint32_t all = d->disk.size / SECTOR;
    uint32_t spt = le16(&d->disk.data[0x18]);
    uint32_t sides = le16(&d->disk.data[0x1A]);

    if (d->disk.size % SECTOR != 0u) {
        return;
    }
    if (sides >= 1u && sides <= 2u && spt >= 1u && spt <= 48u &&
        all % (spt * sides) == 0u && all / (spt * sides) <= ST_TRACKS) {
        d->sectors = spt;
        d->sides = sides;
        d->tracks = all / (spt * sides);
        return;
    }
    /* 80 tracks, on two sides or on one; then about as many, 21 sectors on
     * 80 being also 20 on 84; then 40, which no Atari drive wrote: 360 KB
     * is one side of 80 */
    for (uint32_t pass = 0u; pass < 3u; pass++) {
        static const uint8_t k_least[3] = {80u, 78u, 40u};
        const uint32_t most = (pass == 0u) ? 80u : ST_TRACKS;

        for (sides = 2u; sides != 0u; sides--) {
            for (uint32_t i = 0u; i < sizeof(k_sectors); i++) {
                spt = k_sectors[i];
                if (all % (spt * sides) == 0u &&
                    all / (spt * sides) >= k_least[pass] &&
                    all / (spt * sides) <= most) {
                    d->sectors = spt;
                    d->sides = sides;
                    d->tracks = all / (spt * sides);
                    return;
                }
            }
        }
    }
}

/* A .STX: where each track's record is. */
static void index_tracks(st_drive_t *d)
{
    uint64_t at = 16u;

    for (uint32_t i = d->disk.data[10]; i != 0u; i--) {
        const uint8_t *const r = bytes_at(d, at, 16u);

        if (r == NULL) {
            return;
        }
        if ((r[14] & 0x7Fu) < ST_TRACKS) {
            d->record[r[14] >> 7][r[14] & 0x7Fu] = (uint32_t)at;
        }
        if (le32(r) < 16u) {
            return;
        }
        at += le32(r);
    }
}

static void insert(st_drive_t *d, const emu_media_t *disk)
{
    d->disk = *disk;
    d->told = false;
    d->pasti = false;
    d->tracks = 0u;
    d->sides = 0u;
    d->sectors = 0u;
    memset(d->record, 0, sizeof(d->record));
    if (d->disk.data == NULL) {
        return;
    }
    d->present = true;
    if (d->disk.size >= 16u && memcmp(d->disk.data, "RSY", 4u) == 0 &&
        le16(&d->disk.data[4]) == 3u) {
        d->pasti = true;
        index_tracks(d);
    } else if (d->disk.size >= SECTOR) {
        measure(d);
    }
}

/* What is under one of a drive's heads. */
typedef struct {
    const st_drive_t *drive;
    uint32_t side;
    uint32_t count; /* of sectors, or of IDs */
    uint32_t bytes; /* that go by in a turn */
    bool tight; /* more sectors than TOS's gaps have room for */

    /* a .STX's, from the start of the file */
    uint32_t about; /* the sectors' descriptions, or 0 */
    uint64_t fuzzy;
    uint64_t data;
    uint64_t timing; /* 0 if there is none */
    const uint8_t *image;
    uint32_t image_bytes;
} track_t;

static uint32_t sector_bytes(uint8_t size)
{
    return 128u << (size & 3u);
}

static bool track_of(const st_drive_t *d, uint32_t side, track_t *t)
{
    uint32_t at;
    const uint8_t *r;

    memset(t, 0, sizeof(*t));
    t->drive = d;
    t->side = side;
    t->bytes = TRACK_BYTES;
    if (d == NULL || d->disk.data == NULL) {
        return false;
    }
    if (!d->pasti) {
        if (side < d->sides && d->head < d->tracks) {
            t->count = d->sectors;
        }
        /* twice as many bytes at each density above that of nine */
        t->bytes *= (d->sectors > 24u) ? 4u : (d->sectors > 12u) ? 2u : 1u;
        t->tight = 60u + 614u * d->sectors > t->bytes;
        return t->count != 0u;
    }

    at = (d->head < ST_TRACKS) ? d->record[side][d->head] : 0u;
    r = bytes_at(d, at, 16u);
    if (at == 0u || r == NULL) {
        return false;
    }
    t->count = (le16(r + 8) < MOST_IDS) ? le16(r + 8) : MOST_IDS;
    t->bytes = (le16(r + 12) >= 4000u) ? le16(r + 12) : TRACK_BYTES;
    t->data = (uint64_t)at + 16u;
    if ((r[10] & T_DESCRIBED) != 0u) {
        uint64_t end = 0u;

        t->about = at + 16u;
        t->fuzzy = (uint64_t)t->about + 16u * (uint64_t)t->count;
        t->data = t->fuzzy + le32(r + 4);
        if ((r[10] & T_IMAGE) != 0u) {
            const bool sync = (r[10] & T_SYNC) != 0u;
            const uint8_t *const h = bytes_at(d, t->data, 4u);

            if (h != NULL) {
                t->image_bytes = le16(sync ? h + 2 : h);
                end = (sync ? 4u : 2u) + (uint64_t)t->image_bytes;
                /* a turn of nothing is no turn */
                t->image = (t->image_bytes != 0u)
                               ? bytes_at(d, t->data + (sync ? 4u : 2u),
                                          t->image_bytes)
                               : NULL;
            }
        }
        /* The speeds, where there are any, follow the last of the data. */
        if (d->disk.data[11] == 2u) {
            for (uint32_t i = 0u; i < t->count; i++) {
                const uint8_t *const q = bytes_at(d, t->about + 16u * i, 16u);

                if (q != NULL && (q[14] & F_NO_DATA) == 0u &&
                    end < (uint64_t)le32(q) + sector_bytes(q[11])) {
                    end = (uint64_t)le32(q) + sector_bytes(q[11]);
                }
            }
            end = t->data + ((end + 1u) & ~(uint64_t)1u) + 4u;
            t->timing = (end < (uint64_t)at + le32(r)) ? end : 0u;
        }
    }
    return t->count != 0u;
}

/* CRC-CCITT, as the controller makes it. */
static uint32_t crc_of(uint32_t crc, uint32_t v)
{
    crc ^= v << 8;
    for (uint32_t i = 0u; i < 8u; i++) {
        crc = ((crc & 0x8000u) != 0u) ? (crc << 1) ^ 0x1021u : crc << 1;
    }
    return crc & 0xFFFFu;
}

#define CRC_MARKS 0xCDB4u /* of A1 A1 A1, which a CRC covers */

static uint32_t cycles_of(const track_t *t, uint32_t bytes)
{
    return (uint32_t)((uint64_t)bytes * TURN / t->bytes);
}

/* The nth of a track's sectors, in the order the file has them. */
static void sector_of(const track_t *t, uint32_t n, st_sector_t *x)
{
    const st_drive_t *const d = t->drive;
    const uint8_t *r = NULL;

    memset(x, 0, sizeof(*x));
    /* the rest of the ID and its CRC, a gap of 22, twelve zeros, a mark */
    x->start = cycles_of(t, 6u + 22u + 12u + 4u);
    if (t->about != 0u) {
        r = bytes_at(d, t->about + 16u * n, 16u);
        if (r == NULL) {
            x->flags = F_NO_DATA;
            return;
        }
        memcpy(x->id, r + 8, 6u);
        x->flags = r[14];
        x->size = sector_bytes(r[11]);
        x->at =
            (uint32_t)((uint64_t)le16(r + 4) * TURN / (8u * t->bytes)) % TURN;
        x->takes =
            (le16(r + 6) != 0u) ? ST_US(le16(r + 6)) : cycles_of(t, x->size);
        if ((x->flags & F_NO_DATA) != 0u) {
            return;
        }
        x->data = bytes_at(d, t->data + le32(r), x->size);
        if ((x->flags & (F_FUZZY | F_UNEVEN)) != 0u) {
            uint64_t fuzzy = t->fuzzy;
            uint64_t timing = t->timing;

            for (uint32_t i = 0u; i < n; i++) {
                const uint8_t *const q = bytes_at(d, t->about + 16u * i, 16u);

                fuzzy += ((q[14] & F_FUZZY) != 0u) ? sector_bytes(q[11]) : 0u;
                timing +=
                    ((q[14] & F_UNEVEN) != 0u) ? sector_bytes(q[11]) / 8u : 0u;
            }
            x->fuzzy = ((x->flags & F_FUZZY) != 0u)
                           ? bytes_at(d, fuzzy, x->size)
                           : NULL;
            x->timing = ((x->flags & F_UNEVEN) != 0u && t->timing != 0u)
                            ? bytes_at(d, timing, x->size / 8u)
                            : NULL;
        }
        return;
    }

    {
        uint32_t crc = crc_of(CRC_MARKS, 0xFEu);

        x->id[0] = (uint8_t)d->head;
        x->id[1] = (uint8_t)t->side;
        x->id[2] = (uint8_t)(n + 1u);
        x->id[3] = 2u; /* 512 bytes */
        for (uint32_t i = 0u; i < 4u; i++) {
            crc = crc_of(crc, x->id[i]);
        }
        x->id[4] = (uint8_t)(crc >> 8);
        x->id[5] = (uint8_t)crc;
    }
    x->size = SECTOR;
    x->takes = cycles_of(t, SECTOR);
    /* TOS's gaps, or where there are too many sectors for those, what the
     * programs leave that write eleven */
    x->at = cycles_of(t, t->tight ? 10u + 3u + 4u + 566u * n
                                  : 60u + 12u + 4u + 614u * n);
    x->data = bytes_at(
        d,
        d->pasti ? t->data + (uint64_t)SECTOR * n
                 : (uint64_t)SECTOR *
                       ((d->head * d->sides + t->side) * d->sectors + n),
        SECTOR);
}

/* The bit of a turn the head is over. */
static uint32_t angle(const st_fdc_t *f, uint64_t when)
{
    return (uint32_t)((when - f->index_at) % TURN);
}

static uint64_t next_index(const st_fdc_t *f, uint64_t when)
{
    return when + TURN - angle(f, when);
}

enum { ANY, TRACK_ONLY, TRACK_AND_SECTOR };

/*
 * The first ID to come by that the controller is looking for, and when. An
 * ID whose own CRC is wrong is not one, nor, to read or write its sector,
 * is one with nothing behind it; `status` says if any was of the first.
 */
static bool find(st_t *s, uint32_t what, uint64_t from, st_sector_t *x,
                 uint64_t *when, uint32_t *status)
{
    st_fdc_t *const f = &s->fdc;
    uint32_t side;
    const st_drive_t *const d = st_psg_drive(s, &side);
    uint32_t soonest = UINT32_MAX;
    track_t t;

    *status = 0u;
    if (!track_of(d, side, &t)) {
        return false;
    }
    for (uint32_t i = 0u; i < t.count; i++) {
        st_sector_t y;
        const uint32_t now = angle(f, from);
        uint32_t wait;

        sector_of(&t, i, &y);
        if (what != ANY) {
            if (y.id[0] != f->track ||
                (what == TRACK_AND_SECTOR && y.id[2] != f->sector)) {
                continue;
            }
            if ((y.flags & (F_NO_DATA | F_CRC)) == (F_NO_DATA | F_CRC)) {
                *status = S_CRC;
                continue;
            }
            if (what == TRACK_AND_SECTOR && y.data == NULL) {
                continue;
            }
        }
        wait = (y.at >= now) ? y.at - now : y.at + TURN - now;
        if (wait < soonest) {
            soonest = wait;
            *x = y;
        }
    }
    if (soonest == UINT32_MAX) {
        return false;
    }
    *when = from + soonest;
    return true;
}

/* How long the next sixteen bytes of a sector take. */
static uint32_t block_time(const st_sector_t *x, uint32_t done)
{
    /* What a file from before they were measured means by it, by quarters,
     * four microseconds each. */
    static const uint8_t k_quarter[4] = {127u, 133u, 121u, 127u};
    uint32_t ticks;

    if ((x->flags & F_UNEVEN) == 0u) {
        return x->takes / (x->size / BLOCK);
    }
    ticks = (x->timing != NULL) ? ((uint32_t)x->timing[done / 8u] << 8) |
                                      x->timing[done / 8u + 1u]
                                : k_quarter[done / (x->size / 4u)];
    return ST_US(4u * ticks);
}

/* ------------------------------------------------------------------ */
/* A command                                                           */
/* ------------------------------------------------------------------ */

static void set_intrq(st_t *s, bool on)
{
    s->fdc.intrq = on;
    st_line(s, ST_LINE_DISK, !(on || s->drive_asks));
}

void st_drive_asks(st_t *s, bool on)
{
    s->drive_asks = on;
    st_line(s, ST_LINE_DISK, !(on || s->fdc.intrq));
}

static bool motor(const st_t *s)
{
    return (s->fdc.status & S_BUSY) != 0u || st_now(s) < s->fdc.motor_until;
}

static void then(st_t *s, uint8_t step, uint64_t when)
{
    s->fdc.step = step;
    st_at(s, ST_EV_FDC, when);
}

static bool protected_disk(const st_drive_t *d)
{
    /* The sensor sees the light through the hole of a protected disk, and
     * where there is no disk: which is how a change of one is noticed. */
    return d->disk.data == NULL || d->disk.read_only;
}

/* The drive that is selected has done some of what the command says. */
static void lit(st_t *s)
{
    const uint32_t v = s->fdc.command;
    const bool writes = (v & 0xE0u) == 0xA0u || (v & 0xF0u) == 0xF0u;
    uint32_t side;
    st_drive_t *const d = st_psg_drive(s, &side);

    if (d != NULL && d->did != EMU_FB_DRIVE_WRITES) {
        d->did = (writes && !protected_disk(d)) ? EMU_FB_DRIVE_WRITES : EMU_FB_DRIVE_READS;
    }
}

void st_fdc_lights(st_t *s, uint8_t drive[EMU_FB_DRIVES])
{
    uint32_t side;
    const st_drive_t *const selected = st_psg_drive(s, &side);

    if ((s->fdc.status & S_BUSY) != 0u && s->fdc.step != SPIN_UP) {
        lit(s);
    }
    for (uint32_t i = 0u; i < EMU_FB_DRIVES; i++) {
        st_drive_t *const d = &s->fdc.drive[i];

        if (d->did == EMU_FB_DRIVE_IDLE && d == selected && motor(s)) {
            d->did = EMU_FB_DRIVE_TURNS;
        }
        drive[i] = d->present ? d->did : EMU_FB_DRIVE_IDLE;
        d->did = EMU_FB_DRIVE_IDLE;
    }
}

static void finish(st_t *s, uint32_t status, uint64_t when)
{
    st_fdc_t *const f = &s->fdc;

    lit(s);
    f->status = (uint8_t)((f->status & ~S_BUSY) | status);
    f->step = NOTHING;
    f->motor_until = when + 10u * (uint64_t)TURN;
    set_intrq(s, true);
}

/* Five turns of the disk without what it was looking for. */
static void give_up(st_t *s, uint32_t status, uint64_t when)
{
    s->fdc.status |= (uint8_t)status;
    then(s, NOT_FOUND, when + 5u * (uint64_t)TURN);
}

static bool type_one(const st_fdc_t *f)
{
    return (f->command & 0x80u) == 0u || (f->command & 0xF0u) == 0xD0u;
}

/* Before the first of its bytes changes: it is the platform's to find them
 * a place (emu_machine.h). */
static void will_write(st_t *s, st_drive_t *d)
{
    if (!d->told && s->io.disk_written != NULL) {
        s->io.disk_written(s->io.disk_ctx, &d->disk);
    }
    d->told = true;
}

/* The next sector of a read or a write. */
static void seek_sector(st_t *s, uint64_t when)
{
    st_fdc_t *const f = &s->fdc;
    uint32_t status;

    if (!find(s, TRACK_AND_SECTOR, when, &f->now, &when, &status)) {
        give_up(s, status, when);
        return;
    }
    if ((f->command & 0x20u) != 0u) {
        uint32_t side;

        will_write(s, st_psg_drive(s, &side));
    }
    f->done = 0u;
    then(s, SECTOR_IN, when + f->now.start + block_time(&f->now, 0u));
}

static void sector_in(st_t *s, uint64_t when)
{
    st_fdc_t *const f = &s->fdc;
    const st_sector_t *const x = &f->now;
    const bool writing = (f->command & 0x20u) != 0u;

    for (uint32_t i = 0u; i < BLOCK; i++) {
        uint8_t v = x->data[f->done];

        if (writing) {
            if (!dma_get(s, &v)) {
                f->status |= S_LOST;
                if (f->done == 0u) {
                    /* nothing came in time: nothing is written */
                    finish(s, 0u, when);
                    return;
                }
            }
            x->data[f->done] = v;
        } else {
            if (x->fuzzy != NULL) {
                f->noise ^= f->noise << 13;
                f->noise ^= f->noise >> 17;
                f->noise ^= f->noise << 5;
                v = (uint8_t)((v & x->fuzzy[f->done]) |
                              (f->noise & ~(uint32_t)x->fuzzy[f->done]));
            }
            if (!dma_put(s, v)) {
                f->status |= S_LOST;
            }
        }
        f->done++;
    }
    if (f->done < x->size) {
        then(s, SECTOR_IN, when + block_time(x, f->done));
    } else {
        then(s, SECTOR_END, when + ST_US(64u)); /* its CRC */
    }
}

static void sector_end(st_t *s, uint64_t when)
{
    st_fdc_t *const f = &s->fdc;

    if ((f->command & 0x20u) != 0u) {
        f->writes++;
    } else {
        f->reads++;
        f->status |= ((f->now.flags & F_DELETED) != 0u) ? S_DELETED : 0u;
        if ((f->now.flags & F_CRC) != 0u) {
            finish(s, S_CRC, when);
            return;
        }
    }
    if ((f->command & 0x10u) != 0u) {
        f->sector++;
        seek_sector(s, when);
        return;
    }
    finish(s, 0u, when);
}

static void read_address(st_t *s, uint64_t when)
{
    st_fdc_t *const f = &s->fdc;
    const uint8_t bad = F_NO_DATA | F_CRC;

    for (uint32_t i = 0u; i < sizeof(f->now.id); i++) {
        (void)dma_put(s, f->now.id[i]);
    }
    f->sector = f->now.id[0];
    finish(s, ((f->now.flags & bad) == bad) ? S_CRC : 0u, when);
}

static uint32_t put(uint8_t *raw, uint32_t at, uint8_t v, uint32_t n)
{
    while (n-- != 0u) {
        if (at < ST_TRACK_BYTES) {
            raw[at] = v;
        }
        at++;
    }
    return at;
}

static uint32_t put_all(uint8_t *raw, uint32_t at, const uint8_t *v, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        at = put(raw, at, v[i], 1u);
    }
    return at;
}

/* A track as it would be read: the file's, if it has it whole, and if not
 * as a format would have left it with each sector where it is. */
static void lay_track(st_fdc_t *f, const track_t *t)
{
    f->turn = (t->bytes < ST_TRACK_BYTES) ? t->bytes : ST_TRACK_BYTES;
    if (t->image != NULL) {
        f->turn =
            (t->image_bytes < ST_TRACK_BYTES) ? t->image_bytes : ST_TRACK_BYTES;
        memcpy(f->raw, t->image, f->turn);
        return;
    }
    memset(f->raw, 0x4E, sizeof(f->raw));
    for (uint32_t i = 0u; i < t->count; i++) {
        const uint32_t zeros = t->tight ? 3u : 12u;
        st_sector_t x;
        uint32_t crc;
        uint32_t at;

        sector_of(t, i, &x);
        at = (uint32_t)(((uint64_t)x.at * t->bytes + TURN / 2u) / TURN);
        at = (at > zeros + 4u) ? at - zeros - 4u : 0u;
        at = put(f->raw, at, 0u, zeros);
        at = put(f->raw, at, 0xA1u, 3u);
        at = put(f->raw, at, 0xFEu, 1u);
        at = put_all(f->raw, at, x.id, sizeof(x.id));
        if (x.data == NULL) {
            continue;
        }
        at = put(f->raw, at, 0x4Eu, 22u);
        at = put(f->raw, at, 0u, 12u);
        at = put(f->raw, at, 0xA1u, 3u);
        at = put(f->raw, at, (x.flags & F_DELETED) != 0u ? 0xF8u : 0xFBu, 1u);
        crc = crc_of(CRC_MARKS, (x.flags & F_DELETED) != 0u ? 0xF8u : 0xFBu);
        for (uint32_t k = 0u; k < x.size; k++) {
            crc = crc_of(crc, x.data[k]);
        }
        crc ^= (x.flags & F_CRC) != 0u ? 0xFFFFu : 0u;
        at = put_all(f->raw, at, x.data, x.size);
        at = put(f->raw, at, (uint8_t)(crc >> 8), 1u);
        (void)put(f->raw, at, (uint8_t)crc, 1u);
    }
}

/*
 * A format: what goes on the track is what the program sends, marks and
 * all, and of it this disk can keep the sectors. F5 is the mark before a
 * field, FE and FB begin an ID and data, F7 is a CRC.
 */
static void keep_track(st_t *s)
{
    enum { GAP, MARK, ID, DATA } in = GAP;
    st_fdc_t *const f = &s->fdc;
    uint32_t side;
    st_drive_t *const d = st_psg_drive(s, &side);
    uint32_t n = 0u;
    uint8_t id[4] = {0u};
    st_sector_t to;
    track_t t;

    memset(&to, 0, sizeof(to));
    if (!track_of(d, side, &t)) {
        return; /* a track the file has no room for */
    }
    will_write(s, d);
    for (uint32_t i = 0u; i < f->turn; i++) {
        const uint8_t v = f->raw[i];

        switch (in) {
        case GAP:
            in = (v == 0xF5u) ? MARK : GAP;
            break;
        case MARK:
            n = 0u;
            if (v == 0xFEu) {
                in = ID;
            } else if (v == 0xFBu && to.data != NULL) {
                in = DATA;
            } else if (v != 0xF5u) {
                in = GAP;
            }
            break;
        case ID:
            id[n++] = v;
            if (n == sizeof(id)) {
                to.data = NULL;
                for (uint32_t k = 0u; k < t.count && to.data == NULL; k++) {
                    sector_of(&t, k, &to);
                    if (memcmp(to.id, id, sizeof(id)) != 0) {
                        to.data = NULL;
                    }
                }
                in = GAP;
            }
            break;
        case DATA:
            if (n < to.size) {
                to.data[n++] = v;
            }
            if (n == to.size) {
                f->writes++;
                to.data = NULL;
                in = GAP;
            }
            break;
        }
    }
}

/* The index has come round. */
static void track_begins(st_t *s, uint64_t when)
{
    st_fdc_t *const f = &s->fdc;
    uint32_t side;
    const st_drive_t *const d = st_psg_drive(s, &side);
    track_t t;

    (void)track_of(d, side, &t);
    lay_track(f, &t);
    f->done = 0u;
    then(s, TRACK_IN, when + (uint64_t)TURN * BLOCK / f->turn);
}

static void track_in(st_t *s, uint64_t when)
{
    st_fdc_t *const f = &s->fdc;
    const bool writing = (f->command & 0x10u) != 0u;

    for (uint32_t i = 0u; i < BLOCK && f->done < f->turn; i++) {
        if (writing ? !dma_get(s, &f->raw[f->done])
                    : !dma_put(s, f->raw[f->done])) {
            f->status |= S_LOST;
            if (writing && f->done == 0u) {
                finish(s, 0u, when);
                return;
            }
        }
        f->done++;
    }
    if (f->done < f->turn) {
        then(s, TRACK_IN, when + (uint64_t)TURN * BLOCK / f->turn);
        return;
    }
    if (writing) {
        keep_track(s);
    }
    finish(s, 0u, when);
}

/* Type I: where the head goes and how long it takes to. */
static void step_head(st_t *s, uint64_t when)
{
    /* the WD1772's rates; Atari's seekrate variable is these two bits */
    static const uint8_t k_ms[4] = {6u, 12u, 2u, 3u};
    st_fdc_t *const f = &s->fdc;
    uint32_t side;
    st_drive_t *const d = st_psg_drive(s, &side);
    const bool there = d != NULL && d->present;
    uint32_t steps = 0u;
    int32_t by = 0;

    switch (f->command >> 5) {
    case 0u:
        if ((f->command & 0x10u) == 0u) {
            /* Restore: until the drive says it is there, 255 at most */
            steps = there ? d->head : 255u;
            by = -(int32_t)steps;
            f->track = there ? 0u : f->track;
        } else {
            by = (int32_t)f->data - (int32_t)f->track;
            steps = (uint32_t)((by < 0) ? -by : by);
            f->track = f->data;
        }
        break;
    case 1u: /* as last time */
    case 2u: /* in */
    default: /* out */
        if ((f->command >> 5) != 1u) {
            f->step_out = (f->command >> 5) == 3u;
        }
        steps = 1u;
        by = f->step_out ? -1 : 1;
        if ((f->command & 0x10u) != 0u) {
            f->track = (uint8_t)((int32_t)f->track + by);
        }
        break;
    }
    if (by != 0) {
        f->step_out = by < 0;
    }
    if (there) {
        const int32_t to = (int32_t)d->head + by;

        d->head = (to < 0)                        ? 0u
                  : (to > (int32_t)ST_TRACKS - 1) ? ST_TRACKS - 1u
                                                  : (uint32_t)to;
    }
    then(s, SEEK, when + ST_MS(k_ms[f->command & 3u]) * steps + ST_US(100u));
}

static void start(st_t *s, uint64_t when)
{
    st_fdc_t *const f = &s->fdc;
    uint32_t side;
    const st_drive_t *const d = st_psg_drive(s, &side);
    uint32_t status;

    if (type_one(f)) {
        step_head(s, when);
        return;
    }
    if ((f->command & 0x04u) != 0u) {
        when += ST_MS(30u);
    }
    if (((f->command & 0xE0u) == 0xA0u || (f->command & 0xF0u) == 0xF0u) &&
        d != NULL && d->present && protected_disk(d)) {
        finish(s, S_PROTECT, when);
        return;
    }
    switch (f->command & 0xF0u) {
    case 0xC0u:
        if (find(s, ANY, when, &f->now, &when, &status)) {
            then(s, ADDRESS, when + f->now.start * 6u / 44u);
        } else {
            give_up(s, 0u, when);
        }
        break;
    case 0xE0u:
    case 0xF0u:
        if (d == NULL || d->disk.data == NULL) {
            give_up(s, 0u, when); /* no index either */
        } else {
            then(s, TRACK, next_index(f, when));
        }
        break;
    default:
        seek_sector(s, when);
        break;
    }
}

static void force_interrupt(st_t *s)
{
    st_fdc_t *const f = &s->fdc;
    const uint64_t now = st_now(s);

    if ((f->status & S_BUSY) != 0u) {
        lit(s);
        f->status &= (uint8_t)~S_BUSY;
        f->motor_until = now + 10u * (uint64_t)TURN;
        /* and the status stays the interrupted command's */
    } else {
        f->status = 0u;
        f->command = 0xD0u;
    }
    f->step = NOTHING;
    st_at(s, ST_EV_FDC, ST_NEVER);
}

static void write_command(st_t *s, uint8_t v)
{
    st_fdc_t *const f = &s->fdc;
    const uint64_t now = st_now(s);
    const bool turning = motor(s);

    if ((v & 0xF0u) == 0xD0u) {
        force_interrupt(s);
        f->intrq_held = (v & 0x08u) != 0u;
        set_intrq(s, f->intrq_held);
        if ((v & 0x04u) != 0u && turning) {
            then(s, INDEX, next_index(f, now));
        }
        return;
    }
    if ((f->status & S_BUSY) != 0u) {
        return; /* only that one is listened to */
    }
    if (!f->intrq_held) {
        set_intrq(s, false);
    }
    f->command = v;
    f->status = S_BUSY;
    if (!turning) {
        f->index_at = now;
    }
    if (!turning && (v & 0x08u) == 0u) {
        then(s, SPIN_UP, now + 6u * (uint64_t)TURN);
    } else {
        then(s, START, now + ST_US(20u));
    }
}

void st_fdc_event(st_t *s, uint64_t when)
{
    st_fdc_t *const f = &s->fdc;
    uint32_t status;

    switch (f->step) {
    case SPIN_UP:
    case START:
        start(s, when);
        break;
    case SEEK:
        if ((f->command & 0x04u) == 0u) {
            finish(s, 0u, when);
        } else if (find(s, TRACK_ONLY, when + ST_MS(30u), &f->now, &when,
                        &status)) {
            then(s, VERIFY, when + f->now.start * 6u / 44u);
        } else {
            give_up(s, status, when);
        }
        break;
    case VERIFY:
        finish(s, 0u, when);
        break;
    case SECTOR_IN:
        sector_in(s, when);
        break;
    case SECTOR_END:
        sector_end(s, when);
        break;
    case ADDRESS:
        read_address(s, when);
        break;
    case TRACK:
        track_begins(s, when);
        break;
    case TRACK_IN:
        track_in(s, when);
        break;
    case NOT_FOUND:
        finish(s, S_NOT_FOUND, when);
        break;
    case INDEX:
        set_intrq(s, true);
        then(s, INDEX, when + TURN);
        break;
    default:
        break;
    }
}

/* A disk changed by hand: for a second there is none, which is the only
 * way the system has of noticing. */
void st_fdc_poll(st_t *s)
{
    st_fdc_t *const f = &s->fdc;
    static const emu_media_t k_none;
    unsigned which;
    emu_media_t disk;

    if (s->io.new_disk != NULL &&
        s->io.new_disk(s->io.disk_ctx, s->video.frames, &which, &disk) &&
        which < EMU_MACHINE_FLOPPIES) {
        st_drive_t *const d = &f->drive[which];

        if (f->step == SECTOR_IN || f->step == SECTOR_END) {
            f->status |= S_LOST;
            finish(s, S_NOT_FOUND, st_now(s));
        }
        insert(d, &k_none);
        d->next = disk;
        d->in_at = st_now(s) + ST_HZ;
    }
    for (uint32_t i = 0u; i < EMU_MACHINE_FLOPPIES; i++) {
        if (st_now(s) >= f->drive[i].in_at) {
            f->drive[i].in_at = ST_NEVER;
            insert(&f->drive[i], &f->drive[i].next);
        }
    }
}

static uint8_t read_status(st_t *s)
{
    st_fdc_t *const f = &s->fdc;
    uint8_t v = f->status;
    uint32_t side;
    const st_drive_t *const d = st_psg_drive(s, &side);

    if (motor(s)) {
        v |= S_MOTOR;
    }
    if (type_one(f)) {
        if (motor(s) && f->step != SPIN_UP) {
            v |= S_SPUN_UP;
        }
        if (d != NULL && d->present && d->head == 0u) {
            v |= S_TRACK0;
        }
        if (d != NULL && d->present) {
            v |= protected_disk(d) ? S_PROTECT : 0u;
            if (d->disk.data != NULL && motor(s) &&
                angle(f, st_now(s)) < ST_MS(4u)) {
                v |= S_INDEX;
            }
        }
    }
    if (!f->intrq_held) {
        set_intrq(s, false);
    }
    return v;
}

/* ------------------------------------------------------------------ */
/* Registers, from FF8600                                              */
/* ------------------------------------------------------------------ */

static uint8_t read_data(st_t *s)
{
    st_fdc_t *const f = &s->fdc;

    if ((f->mode & M_COUNT) != 0u) {
        return f->count;
    }
    if ((f->mode & M_HARD_DISK) != 0u) {
        return (s->board != NULL && s->board->disk_read != NULL)
                   ? s->board->disk_read(s, f->mode & 7u)
                   : 0xFFu; /* no hard disk */
    }
    switch ((f->mode & M_REGISTER) >> 1) {
    case 0u:
        return read_status(s);
    case 1u:
        return f->track;
    case 2u:
        return f->sector;
    default:
        return f->data;
    }
}

static void write_data(st_t *s, uint8_t v)
{
    st_fdc_t *const f = &s->fdc;

    if ((f->mode & M_COUNT) != 0u) {
        f->count = v;
        f->left = SECTOR;
        return;
    }
    if ((f->mode & M_HARD_DISK) != 0u) {
        if (s->board != NULL && s->board->disk_write != NULL) {
            s->board->disk_write(s, f->mode & 7u, v);
        }
        return;
    }
    switch ((f->mode & M_REGISTER) >> 1) {
    case 0u:
        write_command(s, v);
        break;
    case 1u:
        f->track = v;
        break;
    case 2u:
        f->sector = v;
        break;
    default:
        f->data = v;
        break;
    }
}

/* Changing its direction is how the chip is told to start afresh. */
static void write_mode(st_t *s, uint32_t v)
{
    st_fdc_t *const f = &s->fdc;

    if (((v ^ f->mode) & M_WRITE) != 0u) {
        f->held = 0u;
        f->count = 0u;
        f->left = SECTOR;
    }
    f->mode = (uint16_t)(v & 0x1FFu); /* the first is for a Falcon alone */
}

/* Bit 0 is that there was no error, and here the chip always gets the bus
 * in time. */
static uint8_t read_status_of_dma(const st_fdc_t *f)
{
    return (f->count != 0u) ? 3u : 1u;
}

bool st_fdc_read(st_t *s, uint32_t reg, uint32_t size, uint32_t *out)
{
    const st_fdc_t *const f = &s->fdc;
    const uint32_t odd = (size == 2u) ? reg + 1u : reg;

    switch (odd) {
    case 0x05u:
        *out = read_data(s);
        break;
    case 0x07u:
        *out = read_status_of_dma(f);
        break;
    case 0x09u:
        *out = f->address >> 16;
        break;
    case 0x0Bu:
        *out = (f->address >> 8) & 0xFFu;
        break;
    case 0x0Du:
        *out = f->address & 0xFFu;
        break;
    case 0x04u: /* the high half of either word */
    case 0x06u:
        *out = 0u;
        break;
    case 0x08u:
    case 0x0Au:
    case 0x0Cu:
        *out = 0xFFu;
        break;
    case 0x0Eu: /* below */
    case 0x0Fu:
        *out = 0xFFu;
        return s->ste;
    default:
        return false;
    }
    return true;
}

bool st_fdc_write(st_t *s, uint32_t reg, uint32_t size, uint32_t v)
{
    st_fdc_t *const f = &s->fdc;
    const uint32_t odd = (size == 2u) ? reg + 1u : reg;

    switch (odd) {
    case 0x05u:
        write_data(s, (uint8_t)v);
        break;
    case 0x07u:
        write_mode(s, v);
        break;
    case 0x09u:
        f->address = (f->address & 0x00FFFFu) |
                     ((v & ((s->space > 0x400000u) ? 0xFFu : 0x3Fu)) << 16);
        break;
    case 0x0Bu:
        f->address = (f->address & 0xFF00FFu) | ((v & 0xFFu) << 8);
        break;
    case 0x0Du:
        f->address = (f->address & 0xFFFF00u) | (v & 0xFEu);
        break;
    case 0x04u:
    case 0x06u:
    case 0x08u:
    case 0x0Au:
    case 0x0Cu:
        break;
    case 0x0Eu:
    case 0x0Fu:
        /* A Mega STE's density. An STE has none and is written to all the
         * same: TOS 2.06 does at each drive command, with no guard. */
        return s->ste;
    default:
        return false;
    }
    if (s->board != NULL && s->board->dma_moved != NULL) {
        s->board->dma_moved(s);
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* The start                                                           */
/* ------------------------------------------------------------------ */

void st_fdc_init(st_t *s)
{
    st_fdc_t *const f = &s->fdc;

    memset(f, 0, sizeof(*f));
    f->left = SECTOR;
    for (uint32_t i = 0u; i < EMU_MACHINE_FLOPPIES; i++) {
        /* the first is built in; the second is there if it has a disk */
        f->drive[i].present = i == 0u;
        f->drive[i].in_at = ST_NEVER;
        insert(&f->drive[i], &s->io.floppy[i]);
    }
    f->noise = 2463534242u;
}

/* The controller's reset pin. The DMA chip's address is what it was. */
void st_fdc_reset(st_t *s)
{
    st_fdc_t *const f = &s->fdc;

    f->status = 0u;
    f->command = 0u;
    f->step = NOTHING;
    f->intrq_held = false;
    f->motor_until = 0u;
    set_intrq(s, false);
    st_at(s, ST_EV_FDC, ST_NEVER);
}
