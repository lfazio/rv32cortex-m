/* SPDX-License-Identifier: Apache-2.0 */
/*
 * st_fdc.c - the DMA chip and the WD1772, with a drive or two behind it.
 *
 * A disk is its sectors, in order, 512 bytes each: what a .ST file is. So
 * what lies between sectors is made up when it is read, and a disk whose
 * protection was there has lost it already.
 *
 * The disk turns: a sector is read when it comes under the head, at the
 * speed it goes by, and a whole one at a time -- what a program sees of
 * the address counter while one is being read is where it began.
 */

#include "st.h"

#include <string.h>

#define SECTOR 512u
#define TURN (ST_HZ / 5u) /* 300 a minute */
#define TRACK_BYTES 6250u /* of a turn, at 250 kbit/s */

/* The status register. The first four are lines, on type I's. */
#define S_MOTOR 0x80u
#define S_PROTECT 0x40u
#define S_SPUN_UP 0x20u
#define S_NOT_FOUND 0x10u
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
    SPIN_UP,   /* six turns                       */
    START,     /* the disk is at speed            */
    SEEK,      /* a type I command is over        */
    VERIFY,    /* ... and an ID has been read     */
    TRANSFER,  /* a sector has gone by            */
    ADDRESS,   /* an ID, for Read Address         */
    TRACK,     /* a whole turn                    */
    NOT_FOUND, /* five of them, for nothing       */
    INDEX,     /* the interrupt on an index pulse */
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
static bool dma_put(st_t *s, uint8_t v)
{
    st_fdc_t *const f = &s->fdc;

    if ((f->mode & (M_OFF | M_WRITE | M_FLOPPY)) != M_FLOPPY || f->count == 0u) {
        return false;
    }
    f->fifo[f->held++] = v;
    if (f->held == sizeof(f->fifo)) {
        f->held = 0u;
        if (f->address + sizeof(f->fifo) <= s->ram_size) {
            memcpy(s->ram + f->address, f->fifo, sizeof(f->fifo));
        }
        count_down(f);
    }
    return true;
}

/* A byte for it. */
static bool dma_get(st_t *s, uint8_t *v)
{
    st_fdc_t *const f = &s->fdc;

    *v = 0u;
    if ((f->mode & (M_OFF | M_WRITE | M_FLOPPY)) != (M_WRITE | M_FLOPPY)) {
        return false;
    }
    if (f->held == 0u) {
        if (f->count == 0u) {
            return false;
        }
        for (uint32_t i = 0u; i < sizeof(f->fifo); i++) {
            f->fifo[i] = (f->address + i < s->ram_size) ? s->ram[f->address + i] : 0xFFu;
        }
        f->held = sizeof(f->fifo);
        count_down(f);
    }
    *v = f->fifo[sizeof(f->fifo) - f->held--];
    return true;
}

/* ------------------------------------------------------------------ */
/* The disks                                                           */
/* ------------------------------------------------------------------ */

static uint32_t le16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

/* What the disk is, from its boot sector if that agrees with the size of
 * it and from the size alone if not. */
static void measure(st_drive_t *d)
{
    static const uint8_t k_sectors[] = {9u, 10u, 11u, 18u, 20u, 21u, 36u};
    const uint32_t all = d->media->size / SECTOR;
    uint32_t spt = le16(&d->data[0x18]);
    uint32_t sides = le16(&d->data[0x1A]);

    d->sectors = 0u;
    if (d->media->size % SECTOR != 0u) {
        return;
    }
    if (sides >= 1u && sides <= 2u && spt >= 1u && spt <= 48u &&
        all % (spt * sides) == 0u && all / (spt * sides) <= 86u) {
        d->sectors = spt;
        d->sides = sides;
        d->tracks = all / (spt * sides);
        return;
    }
    /* 80 tracks, or a few more, on two sides or on one; then 40, which no
     * Atari drive wrote: 360 KB is one side of 80 */
    for (uint32_t few = 78u; few >= 40u; few -= 38u) {
        for (sides = 2u; sides != 0u; sides--) {
            for (uint32_t i = 0u; i < sizeof(k_sectors); i++) {
                spt = k_sectors[i];
                if (all % (spt * sides) == 0u && all / (spt * sides) >= few &&
                    all / (spt * sides) <= 86u) {
                    d->sectors = spt;
                    d->sides = sides;
                    d->tracks = all / (spt * sides);
                    return;
                }
            }
        }
    }
}

/* The sector's bytes, where the selected drive's head is, or NULL. */
static uint8_t *find(st_t *s, uint32_t sector, st_drive_t **drive)
{
    uint32_t side;
    st_drive_t *const d = st_psg_drive(s, &side);

    *drive = d;
    if (d == NULL || d->sectors == 0u || side >= d->sides || d->head >= d->tracks ||
        sector == 0u || sector > d->sectors) {
        return NULL;
    }
    return d->data + SECTOR * ((d->head * d->sides + side) * d->sectors + sector - 1u);
}

/* When the nth of a track's sectors next begins, from `from` on. */
static uint64_t passes(const st_fdc_t *f, uint64_t from, uint32_t n, uint32_t sectors)
{
    const uint64_t at = (from - f->index_at) % TURN;
    const uint64_t start = (uint64_t)n * TURN / sectors;

    return from + ((start >= at) ? start - at : start + TURN - at);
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

/* An ID field and its CRC, which covers the marks before it. */
static void id_field(uint8_t id[6], uint32_t track, uint32_t side, uint32_t sector)
{
    uint32_t crc = 0xCDB4u; /* of A1 A1 A1 */

    id[0] = (uint8_t)track;
    id[1] = (uint8_t)side;
    id[2] = (uint8_t)sector;
    id[3] = 2u; /* 512 bytes */
    crc = crc_of(crc, 0xFEu);
    for (uint32_t i = 0u; i < 4u; i++) {
        crc = crc_of(crc, id[i]);
    }
    id[4] = (uint8_t)(crc >> 8);
    id[5] = (uint8_t)crc;
}

/* ------------------------------------------------------------------ */
/* A command                                                           */
/* ------------------------------------------------------------------ */

static void set_intrq(st_t *s, bool on)
{
    s->fdc.intrq = on;
    st_line(s, ST_LINE_DISK, !on);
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

static void finish(st_t *s, uint32_t status, uint64_t when)
{
    st_fdc_t *const f = &s->fdc;

    f->status = (uint8_t)((f->status & ~S_BUSY) | status);
    f->step = NOTHING;
    f->motor_until = when + 10u * (uint64_t)TURN;
    set_intrq(s, true);
}

static bool type_one(const st_fdc_t *f)
{
    return (f->command & 0x80u) == 0u || (f->command & 0xF0u) == 0xD0u;
}

/* The next sector of a read or a write, or the search that fails. */
static void seek_sector(st_t *s, uint64_t when)
{
    st_fdc_t *const f = &s->fdc;
    st_drive_t *d;
    const uint8_t *const at = find(s, f->sector, &d);

    /* the ID's track is the one the head is on: the controller compares
     * it with its register, which may say another */
    if (at == NULL || f->track != d->head) {
        then(s, NOT_FOUND, when + 5u * (uint64_t)TURN);
        return;
    }
    then(s, TRANSFER,
         passes(f, when, f->sector - 1u, d->sectors) + (uint64_t)TURN / d->sectors * 7u / 8u);
}

static void transfer(st_t *s, uint64_t when)
{
    st_fdc_t *const f = &s->fdc;
    st_drive_t *d;
    uint8_t *const at = find(s, f->sector, &d);
    uint32_t lost = 0u;

    if (at == NULL) { /* another drive has been selected meanwhile */
        finish(s, S_NOT_FOUND, when);
        return;
    }
    if ((f->command & 0x20u) == 0u) {
        for (uint32_t i = 0u; i < SECTOR; i++) {
            if (!dma_put(s, at[i])) {
                lost = S_LOST;
            }
        }
        f->reads++;
    } else {
        for (uint32_t i = 0u; i < SECTOR; i++) {
            uint8_t v;

            if (!dma_get(s, &v)) {
                lost = S_LOST;
                if (i == 0u) {
                    break; /* nothing came in time: nothing is written */
                }
            }
            at[i] = v;
        }
        f->writes++;
    }
    f->status |= (uint8_t)lost;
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
    uint8_t id[6];
    uint32_t side;
    const st_drive_t *const d = st_psg_drive(s, &side);
    const uint32_t n =
        (uint32_t)(((when - f->index_at) % TURN + TURN / 100u) * d->sectors / TURN);

    id_field(id, d->head, side, n % d->sectors + 1u);
    for (uint32_t i = 0u; i < sizeof(id); i++) {
        (void)dma_put(s, id[i]);
    }
    f->sector = id[0];
    finish(s, 0u, when);
}

/* The bytes that go by in a turn: twice as many at each density above the
 * one of nine sectors to a track. */
static uint32_t track_bytes(const st_drive_t *d)
{
    return TRACK_BYTES * ((d->sectors > 24u) ? 4u : (d->sectors > 12u) ? 2u : 1u);
}

static void put(st_t *s, uint8_t v, uint32_t n)
{
    while (n-- != 0u) {
        (void)dma_put(s, v);
    }
}

/* A track as a format would have left it: TOS's gaps, or where there are
 * too many sectors for those, what programs that write eleven leave. */
static void read_track(st_t *s, uint64_t when)
{
    st_drive_t *d;
    const uint8_t *const at = find(s, 1u, &d);
    const uint32_t turn = track_bytes(d);
    const bool tight = 60u + 614u * d->sectors > turn;
    uint32_t side;
    uint32_t used = tight ? 10u : 60u;

    (void)st_psg_drive(s, &side);
    if (at == NULL) {
        put(s, 0x4Eu, turn);
        finish(s, 0u, when);
        return;
    }
    put(s, 0x4Eu, used);
    for (uint32_t i = 0u; i < d->sectors; i++) {
        uint8_t id[6];
        uint32_t crc = crc_of(0xCDB4u, 0xFBu);

        id_field(id, d->head, side, i + 1u);
        put(s, 0u, tight ? 3u : 12u);
        put(s, 0xA1u, 3u);
        put(s, 0xFEu, 1u);
        for (uint32_t k = 0u; k < sizeof(id); k++) {
            put(s, id[k], 1u);
        }
        put(s, 0x4Eu, 22u);
        put(s, 0u, 12u);
        put(s, 0xA1u, 3u);
        put(s, 0xFBu, 1u);
        for (uint32_t k = 0u; k < SECTOR; k++) {
            put(s, at[SECTOR * i + k], 1u);
            crc = crc_of(crc, at[SECTOR * i + k]);
        }
        put(s, (uint8_t)(crc >> 8), 1u);
        put(s, (uint8_t)crc, 1u);
        put(s, 0x4Eu, tight ? 1u : 40u);
        used += tight ? 566u : 614u;
    }
    put(s, 0x4Eu, (used < turn) ? turn - used : 0u);
    finish(s, 0u, when);
}

/*
 * A format: what goes on the track is what the program sends, marks and
 * all, and of it this disk can keep the sectors. F5 is the mark before a
 * field, FE and FB begin an ID and data, F7 is a CRC.
 */
static void write_track(st_t *s, uint64_t when)
{
    enum { GAP, MARK, ID, DATA } in = GAP;
    st_drive_t *d;
    uint32_t side;
    uint32_t n = 0u;
    uint8_t id[4] = {0u};
    uint8_t *to = NULL;
    uint32_t bytes;

    (void)find(s, 1u, &d);
    (void)st_psg_drive(s, &side);
    bytes = track_bytes(d);
    while (bytes-- != 0u) {
        uint8_t v;

        (void)dma_get(s, &v);
        switch (in) {
        case GAP:
            in = (v == 0xF5u) ? MARK : GAP;
            break;
        case MARK:
            n = 0u;
            if (v == 0xFEu) {
                in = ID;
            } else if (v == 0xFBu && to != NULL) {
                in = DATA;
            } else if (v != 0xF5u) {
                in = GAP;
            }
            break;
        case ID:
            id[n++] = v;
            if (n == sizeof(id)) {
                to = (id[0] == d->head && id[1] == side && id[3] == 2u)
                         ? find(s, id[2], &d)
                         : NULL;
                in = GAP;
            }
            break;
        case DATA:
            if (n == SECTOR) {
                s->fdc.writes++;
                to = NULL;
                in = GAP;
            } else {
                to[n++] = v;
            }
            break;
        }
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

        d->head = (to < 0) ? 0u : (to > 85) ? 85u : (uint32_t)to;
    }
    then(s, SEEK, when + ST_MS(k_ms[f->command & 3u]) * steps + ST_US(100u));
}

static void start(st_t *s, uint64_t when)
{
    st_fdc_t *const f = &s->fdc;
    st_drive_t *d;
    const bool readable = find(s, 1u, &d) != NULL;

    if (type_one(f)) {
        step_head(s, when);
        return;
    }
    if ((f->command & 0x04u) != 0u) {
        when += ST_MS(30u);
    }
    if (((f->command & 0xE0u) == 0xA0u || (f->command & 0xF0u) == 0xF0u) && d != NULL &&
        d->sectors != 0u && d->media->read_only) {
        finish(s, S_PROTECT, when);
        return;
    }
    switch (f->command & 0xF0u) {
    case 0xC0u:
        if (!readable) {
            then(s, NOT_FOUND, when + 5u * (uint64_t)TURN);
        } else {
            /* the next ID to come by is the next sector's */
            const uint64_t slot = TURN / d->sectors;
            const uint64_t in = (when - f->index_at) % TURN % slot;

            then(s, ADDRESS, when + slot - in);
        }
        break;
    case 0xE0u:
    case 0xF0u:
        if (d == NULL || d->sectors == 0u) {
            then(s, NOT_FOUND, when + 5u * (uint64_t)TURN); /* no index either */
        } else {
            then(s, TRACK, passes(f, when, 0u, 1u) + TURN);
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
            then(s, INDEX, passes(f, now, 0u, 1u));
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
    st_drive_t *d;

    switch (f->step) {
    case SPIN_UP:
    case START:
        start(s, when);
        break;
    case SEEK:
        if ((f->command & 0x04u) == 0u) {
            finish(s, 0u, when);
        } else if (find(s, 1u, &d) == NULL || f->track != d->head) {
            then(s, NOT_FOUND, when + 5u * (uint64_t)TURN);
        } else {
            then(s, VERIFY, when + ST_MS(30u) + TURN / d->sectors);
        }
        break;
    case VERIFY:
        finish(s, 0u, when);
        break;
    case TRANSFER:
        transfer(s, when);
        break;
    case ADDRESS:
        if (find(s, 1u, &d) == NULL) {
            finish(s, S_NOT_FOUND, when);
        } else {
            read_address(s, when);
        }
        break;
    case TRACK:
        if ((f->command & 0x10u) == 0u) {
            read_track(s, when);
        } else if (find(s, 1u, &d) != NULL) {
            write_track(s, when);
        } else {
            finish(s, 0u, when); /* a track the image has no room for */
        }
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
        if (d != NULL && d->sectors != 0u) {
            v |= d->media->read_only ? S_PROTECT : 0u;
            if (motor(s) && (st_now(s) - f->index_at) % TURN < ST_MS(4u)) {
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
        return 0xFFu; /* no hard disk */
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
        f->error = false;
    }
    f->mode = (uint16_t)(v & 0x1FEu);
}

static uint8_t read_status_of_dma(const st_fdc_t *f)
{
    return (uint8_t)((f->error ? 0u : 1u) | ((f->count != 0u) ? 2u : 0u));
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
        f->address = (f->address & 0x00FFFFu) | ((v & 0x3Fu) << 16);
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
    default:
        return false;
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
        st_drive_t *const d = &f->drive[i];

        d->media = &s->io.floppy[i];
        d->data = d->media->data;
        /* the first is built in; the second is there if it has a disk */
        d->present = i == 0u || d->data != NULL;
        if (d->data != NULL && d->media->size >= SECTOR) {
            measure(d);
        }
    }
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
