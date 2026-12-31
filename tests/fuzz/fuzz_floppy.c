/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_floppy.c - a disk's image, which is somebody else's file.
 *
 * Two readers of one: the .MSA unpacker of the host runner (host_msa.c),
 * and the Atari ST's disk controller (st_fdc.c), which reads a .ST or a
 * .STX where it is, at each command, and writes in it. The first byte of an
 * input says which, and whether the rest is the file itself or a
 * description of one, written here:
 *
 *   MSA    unpacked by the reader and by a reference made from the
 *          format's text, which must agree on whether it is a disk and on
 *          every byte of it; and a disk packed here must come back.
 *   disk   commands a program could give, one after the other: seeks,
 *          sectors read and written, one or several, IDs, whole tracks,
 *          at any place in the machine's memory and with any count, and
 *          interrupted. For a file made here, what the reference knows is
 *          on a track -- where, under which ID, with which flags -- says
 *          which sector must be found, when it is over, the status, every
 *          byte of the machine's memory and every byte of the file
 *          afterwards. For one that is only bytes, or was made here and
 *          then damaged: that the command ends, and that nothing but a
 *          write changes the file.
 *
 * The file is a heap block of exactly its size, and so is the memory, so
 * that a step outside either is ASan's to report.
 *
 * The controller's source is #included: what it asks of the machine around
 * it is here, its time first, which goes from one of its events to the
 * next.
 *
 * FUZZ_STATS=1 prints what the run covered at exit; FUZZ_SHOW=1 traces
 * each command.
 */

#include "../../src/frontend/m68k/st/st_fdc.c"
#include "../../src/platform/host/host_msa.c"

#include <stdio.h>
#include <stdlib.h>

/* ------------------------------------------------------------------ */
/* The machine around the controller                                   */
/* ------------------------------------------------------------------ */

#define RAM 0x8000u

static st_t g_s;
static m68k_cpu_t g_cpu;
static uint8_t *g_ram, *g_ram_was;
static uint8_t *g_file, *g_file_was;
static uint32_t g_size;
static uint64_t g_due;
static uint8_t g_port;
static bool g_told;
static bool g_show;

static struct {
    unsigned long long msa, msa_ok, st, stx, raw, commands, reads, writes,
        tracks, ids, lost, crc, none, fuzzy, uneven, cut, hurt;
} g_n;

void st_at(st_t *s, uint32_t event, uint64_t when)
{
    (void)s;
    if (event == ST_EV_FDC) {
        g_due = when;
    }
}

void st_line(st_t *s, uint32_t line, bool high)
{
    (void)s;
    (void)line;
    (void)high;
}

st_drive_t *st_psg_drive(st_t *s, uint32_t *side)
{
    *side = g_port & 1u;
    return ((g_port & 6u) == 6u) ? NULL : &s->fdc.drive[(g_port >> 1) & 1u];
}

void m68k_code_wrote(m68k_cpu_t *c, uint32_t a, uint32_t size)
{
    (void)c;
    (void)a;
    (void)size;
}

/* What the processor may have fetched already is no question of a disk's. */
uint64_t st_cpu_time(const st_t *s, uint64_t when)
{
    (void)s;
    return when;
}

void m68k_dma_near(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint64_t when)
{
    (void)c;
    (void)addr;
    (void)size;
    (void)when;
}

static void disk_written(void *ctx, const emu_media_t *disk)
{
    (void)ctx;
    (void)disk;
    g_told = true;
}

static void fail(const char *what, uint32_t a, uint32_t b)
{
    fprintf(stderr, "fuzz-floppy: %s (%u, %u)\n", what, (unsigned)a,
            (unsigned)b);
    abort();
}

/* ------------------------------------------------------------------ */
/* An input, a byte at a time                                          */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *p;
    size_t n;
} in_t;

static uint32_t take(in_t *in, uint32_t bytes)
{
    uint32_t v = 0u;

    while (bytes-- != 0u) {
        v = (v << 8) | (in->n != 0u ? (in->n--, *in->p++) : 0u);
    }
    return v;
}

static uint8_t *copy_of(const uint8_t *p, size_t n)
{
    uint8_t *const q = malloc(n != 0u ? n : 1u);

    if (q == NULL) {
        abort();
    }
    if (n != 0u) {
        memcpy(q, p, n);
    }
    return q;
}

/* A byte of a file made here is another, or one more or less: which is
 * what an end off by one looks like. In its first bytes, half the time. */
static uint32_t hurt(uint8_t *file, uint32_t n, in_t *in)
{
    const uint32_t how = take(in, 1u);
    const uint32_t at =
        take(in, 2u) % (((how & 1u) != 0u && n > 48u) ? 48u : n);

    file[at] = (uint8_t)(((how & 2u) != 0u)   ? take(in, 1u)
                         : ((how & 4u) != 0u) ? file[at] + 1u
                                              : file[at] - 1u);
    return at;
}

/* ------------------------------------------------------------------ */
/* .MSA                                                                */
/* ------------------------------------------------------------------ */

/*
 * The format by its text, a byte of the disk at a time. False if there is
 * no disk in it; `out`, if given, has room for `most`.
 */
static bool ref_msa(const uint8_t *in, size_t n, uint8_t *out, uint64_t *size)
{
    uint32_t w[5];
    size_t at = 10u;
    uint64_t made = 0u;

    if (n < 10u) {
        return false;
    }
    for (uint32_t i = 0u; i < 5u; i++) {
        w[i] = in[2u * i] * 256u + in[2u * i + 1u];
    }
    if (w[0] != 0x0E0Fu || w[1] == 0u || w[1] > 255u || w[2] > 1u ||
        w[3] != 0u || w[4] > 255u) {
        return false;
    }
    *size = (uint64_t)512u * w[1] * (w[2] + 1u) * (w[4] + 1u);
    for (uint32_t t = 0u; t < (w[2] + 1u) * (w[4] + 1u); t++) {
        uint32_t len;
        uint32_t got = 0u;
        size_t end;

        if (at + 2u > n) {
            return false;
        }
        len = in[at] * 256u + in[at + 1u];
        at += 2u;
        end = at + len;
        if (end > n) {
            return false;
        }
        while (at < end) {
            uint32_t times = 1u;
            uint8_t v = in[at++];

            if (v == 0xE5u && len != 512u * w[1]) {
                if (at + 3u > end) {
                    return false;
                }
                v = in[at];
                times = in[at + 1u] * 256u + in[at + 2u];
                at += 3u;
            }
            while (times-- != 0u) {
                if (got++ == 512u * w[1]) {
                    return false;
                }
                if (out != NULL) {
                    out[made] = v;
                }
                made++;
            }
        }
        if (got != 512u * w[1]) {
            return false;
        }
    }
    return true;
}

static void msa_agrees(const uint8_t *file, size_t n, const uint8_t *disk)
{
    uint8_t *const in = copy_of(file, n);
    const char *why = NULL;
    uint64_t want = 0u;
    const bool ok = ref_msa(in, n, NULL, &want);
    const uint32_t size = host_msa_size(in, n, &why);

    g_n.msa++;
    if (size == 0u) {
        if (ok || why == NULL) {
            fail("a .MSA refused by its header", 0u, 0u);
        }
    } else if (size <= 1u << 20) {
        uint8_t *const out = malloc(size);
        uint8_t *const ref = malloc(size);

        if (out == NULL || ref == NULL) {
            abort();
        }
        why = host_msa_unpack(in, n, out);
        if ((why == NULL) != ok) {
            fail(ok ? why : "a .MSA with no disk was unpacked", size, 0u);
        }
        if (ok) {
            (void)ref_msa(in, n, ref, &want);
            if (size != want || memcmp(out, ref, size) != 0) {
                fail("a .MSA unpacked wrong", size, (uint32_t)want);
            }
            g_n.msa_ok++;
        }
        if (disk != NULL && (!ok || memcmp(out, disk, size) != 0)) {
            fail("a packed disk did not come back", size, 0u);
        }
        free(out);
        free(ref);
    }
    free(in);
}

/* A small disk of runs, packed as the archiver does -- and then, the
 * input willing, damaged. */
static void msa_made(in_t *in)
{
    static uint8_t disk[8u * 512u];
    static uint8_t file[2u * sizeof(disk) + 64u];
    const uint32_t spt = 1u + take(in, 1u) % 2u;
    const uint32_t sides = 1u + take(in, 1u) % 2u;
    const uint32_t tracks = 1u + take(in, 1u) % 2u;
    const uint32_t size = spt * sides * tracks * 512u;
    uint32_t times = take(in, 1u) % 4u;
    size_t n = 10u;

    for (uint32_t i = 0u; i < size;) {
        const uint32_t how = take(in, 1u);
        const uint8_t v = (how & 0x80u) != 0u ? 0xE5u : (uint8_t)take(in, 1u);

        for (uint32_t k = 0u; k <= (how & 0x7Fu) * 5u && i < size; k++) {
            disk[i++] = (uint8_t)(v + (((how & 0x83u) == 3u) ? k : 0u));
        }
    }
    memset(file, 0, n);
    file[0] = 0x0Eu;
    file[1] = 0x0Fu;
    file[3] = (uint8_t)spt;
    file[5] = (uint8_t)(sides - 1u);
    file[9] = (uint8_t)(tracks - 1u);
    for (uint32_t t = 0u; t < sides * tracks; t++) {
        const uint8_t *const p = &disk[t * spt * 512u];
        const size_t len = n;

        n += 2u;
        for (uint32_t i = 0u; i < spt * 512u && n - len < spt * 512u + 8u;) {
            uint32_t run = 1u;

            while (i + run < spt * 512u && p[i + run] == p[i]) {
                run++;
            }
            if (run >= 4u || p[i] == 0xE5u) {
                file[n++] = 0xE5u;
                file[n++] = p[i];
                file[n++] = (uint8_t)(run >> 8);
                file[n++] = (uint8_t)run;
            } else {
                memset(&file[n], p[i], run);
                n += run;
            }
            i += run;
        }
        if (n - len - 2u >= spt * 512u) { /* no shorter: as it is */
            memcpy(&file[len + 2u], p, spt * 512u);
            n = len + 2u + spt * 512u;
        }
        file[len] = (uint8_t)((n - len - 2u) >> 8);
        file[len + 1u] = (uint8_t)(n - len - 2u);
    }
    msa_agrees(file, n, disk);
    for (; times != 0u; times--) {
        const uint32_t at = hurt(file, (uint32_t)n, in);

        msa_agrees(file, n - ((times == 3u) ? at % 8u : 0u), NULL);
    }
}

/* ------------------------------------------------------------------ */
/* What is on a disk made here                                         */
/* ------------------------------------------------------------------ */

#define TRACKS 4u /* and two sides */
#define SECTORS 6u
#define NOWHERE UINT32_MAX

typedef struct {
    uint8_t id[6];
    uint8_t flags;
    uint32_t size;
    uint32_t bit; /* of the turn; or NOWHERE, where it is not told */
    uint32_t data; /* in the file, or NOWHERE */
    uint32_t mask; /* the same, of which bits can be trusted */
    uint32_t us; /* that its data takes; 0 if as long as so many should */
} ref_sector_t;

typedef struct {
    bool there;
    uint32_t n;
    uint32_t bytes; /* a turn */
    ref_sector_t sector[SECTORS];
    uint32_t image; /* in the file, or NOWHERE */
    uint32_t image_bytes;
} ref_track_t;

static ref_track_t g_ref[2][TRACKS];
static bool g_known;

static void w16(uint8_t *f, uint32_t at, uint32_t v)
{
    f[at] = (uint8_t)v;
    f[at + 1u] = (uint8_t)(v >> 8);
}

static void w32(uint8_t *f, uint32_t at, uint32_t v)
{
    w16(f, at, v & 0xFFFFu);
    w16(f, at + 2u, v >> 16);
}

static uint8_t pattern(uint32_t at)
{
    return (uint8_t)(at * 151u + (at >> 8) * 29u + 7u);
}

/* The sectors of a disk that has nothing else, by what its boot sector
 * says of it. */
static void ref_plain(ref_track_t *t, uint32_t track, uint32_t side,
                      uint32_t spt, uint32_t first)
{
    t->there = true;
    t->n = spt;
    t->bytes = TRACK_BYTES;
    t->image = NOWHERE;
    for (uint32_t i = 0u; i < spt; i++) {
        ref_sector_t *const x = &t->sector[i];

        memset(x, 0, sizeof(*x));
        x->id[0] = (uint8_t)track;
        x->id[1] = (uint8_t)side;
        x->id[2] = (uint8_t)(i + 1u);
        x->id[3] = 2u;
        x->size = 512u;
        x->bit = NOWHERE;
        x->data = first + 512u * i;
        x->mask = NOWHERE;
    }
}

/* A .ST: up to four tracks. */
static void make_st(in_t *in)
{
    const uint32_t spt = 1u + take(in, 1u) % SECTORS;
    const uint32_t sides = 1u + take(in, 1u) % 2u;
    const uint32_t tracks = 1u + take(in, 1u) % TRACKS;

    g_size = spt * sides * tracks * 512u;
    g_file = malloc(g_size);
    if (g_file == NULL) {
        abort();
    }
    for (uint32_t i = 0u; i < g_size; i++) {
        g_file[i] = pattern(i);
    }
    w16(g_file, 0x18u, spt);
    w16(g_file, 0x1Au, sides);
    for (uint32_t t = 0u; t < tracks; t++) {
        for (uint32_t h = 0u; h < sides; h++) {
            ref_plain(&g_ref[h][t], t, h, spt, 512u * spt * (sides * t + h));
        }
    }
    g_n.st++;
}

/* A .STX: each track described with whatever the input says of it. */
static void make_stx(in_t *in)
{
    static uint8_t f[192u * 1024u];
    const uint32_t records = 1u + take(in, 1u) % 5u;
    const uint32_t revision = (take(in, 1u) & 1u) * 2u;
    uint32_t end = 16u;

    memset(f, 0, 16u);
    memcpy(f, "RSY", 4u);
    w16(f, 4u, 3u);
    f[10] = (uint8_t)records;
    f[11] = (uint8_t)revision;
    for (uint32_t k = 0u; k < records; k++) {
        const uint32_t start = end;
        const uint32_t what = take(in, 1u);
        const uint32_t where = take(in, 1u);
        /* or one about where a drive's head stops, which no seek here
         * goes to */
        static ref_track_t far;
        const bool is_far = (where & 0x7Cu) == 0x7Cu;
        const uint32_t track =
            is_far ? ST_TRACKS - 2u + where % 4u : where % TRACKS;
        const uint32_t side = (where >> 7) & 1u;
        ref_track_t *const t = is_far ? &far : &g_ref[side][track];
        const uint32_t n = take(in, 1u) % (SECTORS + 1u);
        uint32_t uneven = 0u;
        uint32_t data;

        memset(t, 0, sizeof(*t));
        t->there = n != 0u;
        t->n = n;
        t->bytes = 6000u + take(in, 1u) * 2u;
        t->bytes *= ((what & 0x0Eu) == 2u) ? 2u : 1u; /* 13,020 at most */
        t->image = NOWHERE;
        memset(&f[start], 0, 16u);
        w16(f, start + 8u, n);
        w16(f, start + 12u, t->bytes);
        f[start + 14u] = (uint8_t)(track | side << 7);
        end = start + 16u;
        if ((what & 0x0Fu) == 0u) { /* no more than its sectors */
            ref_plain(t, track, side, n, end);
            t->there = n != 0u;
            t->bytes = 6000u;
            w16(f, start + 12u, 6000u);
            for (uint32_t i = 0u; i < 512u * n; i++) {
                f[end + i] = pattern(end + i);
            }
            end += 512u * n;
            w32(f, start, end - start);
            continue;
        }
        w16(f, start + 10u,
            0x21u | (((what & 0x10u) != 0u) ? 0x40u : 0u) |
                (((what & 0x30u) == 0x30u) ? 0x80u : 0u));
        for (uint32_t i = 0u; i < n; i++) { /* the descriptions */
            static const uint8_t k_flags[16] = {
                0u,    0u,    0u,    0x08u, 0x10u, 0x18u, 0x20u, 0x80u,
                0x01u, 0x81u, 0x28u, 0x88u, 0u,    0x09u, 0x30u, 0xA9u};
            ref_sector_t *const x = &t->sector[i];
            const uint32_t d = end + 16u * i;
            const uint32_t v = take(in, 1u);

            x->flags = k_flags[v & 15u];
            x->id[0] = (uint8_t)(((v & 0xC0u) == 0xC0u) ? track + 1u : track);
            x->id[1] = (uint8_t)side;
            x->id[2] = (uint8_t)(1u + ((v >> 4) & 3u));
            x->id[3] = (uint8_t)take(in, 1u);
            x->id[4] = (uint8_t)i;
            x->id[5] = (uint8_t)k;
            x->size = 128u << (x->id[3] & 3u);
            x->bit = take(in, 2u) % (8u * t->bytes);
            x->data = NOWHERE;
            x->mask = NOWHERE;
            memset(&f[d], 0, 16u);
            w16(f, d + 4u, x->bit);
            x->us = ((v & 0x40u) != 0u) ? 1000u + 40u * v : 0u;
            w16(f, d + 6u, x->us);
            if ((x->flags & F_UNEVEN) != 0u) { /* 508 us in all, a block */
                x->us = 32u * x->size - x->size / 16u * 4u;
            }
            memcpy(&f[d + 8u], x->id, 6u);
            f[d + 14u] = x->flags;
        }
        data = end;
        end += 16u * n;
        for (uint32_t i = 0u; i < n; i++) { /* the masks */
            ref_sector_t *const x = &t->sector[i];

            uneven += x->flags & F_UNEVEN;
            if ((x->flags & F_FUZZY) != 0u) {
                x->mask = end;
                for (uint32_t b = 0u; b < x->size; b++) {
                    f[end++] = ((b * 7u + i) % 11u == 0u) ? 0x0Fu : 0xFFu;
                }
            }
        }
        w32(f, start + 4u, end - data - 16u * n);
        {
            const uint32_t from = end;

            if ((what & 0x10u) != 0u) { /* the track as it was read */
                if ((what & 0x20u) != 0u) {
                    w16(f, end, 17u);
                    end += 2u;
                }
                t->image_bytes = 4u * take(in, 1u);
                t->image_bytes += (t->image_bytes >= 1000u)  ? 12000u
                                  : (t->image_bytes >= 512u) ? 5000u
                                                             : 0u;
                w16(f, end, t->image_bytes);
                end += 2u;
                t->image = (t->image_bytes != 0u) ? end : NOWHERE;
                for (uint32_t b = 0u; b < t->image_bytes; b++) {
                    f[end] = pattern(end ^ 0x155u);
                    end++;
                }
            }
            for (uint32_t i = 0u; i < n; i++) { /* the sectors */
                ref_sector_t *const x = &t->sector[i];

                if ((x->flags & F_NO_DATA) != 0u) {
                    continue;
                }
                if (i != 0u && (what & 0xC0u) == 0xC0u &&
                    t->sector[i - 1u].data != NOWHERE &&
                    t->sector[i - 1u].data + x->size <= end) {
                    x->data = t->sector[i - 1u].data; /* one for the two */
                } else if ((what & 0x40u) != 0u && t->image != NOWHERE &&
                           t->image_bytes >= 5000u) {
                    x->data = t->image + 700u * i; /* where it was read */
                } else {
                    x->data = end;
                    for (uint32_t b = 0u; b < x->size; b++) {
                        f[end] = pattern(end);
                        end++;
                    }
                }
                w32(f, data + 16u * i, x->data - from);
            }
            end = from + ((end - from + 1u) & ~1u);
        }
        if (revision == 2u && uneven != 0u) { /* and how fast they went */
            w16(f, end, 5u);
            w16(f, end + 2u, 4u);
            end += 4u;
            for (uint32_t i = 0u; i < n; i++) {
                if ((t->sector[i].flags & F_UNEVEN) != 0u) {
                    t->sector[i].us = 0u;
                    for (uint32_t b = 0u; b < t->sector[i].size / 16u; b++) {
                        const uint32_t ticks = 100u + 9u * b + 70u * i;

                        f[end++] = (uint8_t)(ticks >> 8);
                        f[end++] = (uint8_t)ticks;
                        t->sector[i].us += 4u * ticks;
                    }
                }
            }
        }
        w32(f, start, end - start);
    }
    g_size = end;
    g_file = copy_of(f, end);
    g_n.stx++;
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */

static void wreg(uint32_t n, uint32_t v)
{
    g_s.fdc.mode = (uint16_t)((g_s.fdc.mode & 0x100u) | 0x80u | (n << 1));
    (void)st_fdc_write(&g_s, 4u, 2u, v);
}

static uint32_t rreg(uint32_t n)
{
    uint32_t v = 0u;

    g_s.fdc.mode = (uint16_t)((g_s.fdc.mode & 0x100u) | 0x80u | (n << 1));
    (void)st_fdc_read(&g_s, 4u, 2u, &v);
    return v;
}

static void dma(uint32_t addr, uint32_t count, bool write)
{
    const uint32_t mode = write ? 0x190u : 0x90u;

    (void)st_fdc_write(&g_s, 0x0Du, 1u, addr & 0xFFu);
    (void)st_fdc_write(&g_s, 0x0Bu, 1u, (addr >> 8) & 0xFFu);
    (void)st_fdc_write(&g_s, 0x09u, 1u, addr >> 16);
    (void)st_fdc_write(&g_s, 6u, 2u, mode ^ 0x100u);
    (void)st_fdc_write(&g_s, 6u, 2u, mode);
    (void)st_fdc_write(&g_s, 4u, 2u, count);
}

/* To the command's end, or to its `most`th event. */
static void run(uint32_t most)
{
    const uint64_t from = g_cpu.cycles;
    const uint32_t mode = g_s.fdc.mode; /* and what is behind `raw` */

    for (uint32_t i = 0u; (g_s.fdc.status & S_BUSY) != 0u; i++) {
        const uint64_t when = g_due;

        if (when == ST_NEVER) {
            fail("a command that nothing will end", g_s.fdc.command,
                 g_s.fdc.step);
        }
        if (when < g_cpu.cycles) {
            fail("an event in the past", g_s.fdc.command, g_s.fdc.step);
        }
        /* one that reads whatever comes, on a disk of nothing but that */
        if (i == most || when > from + 200u * (uint64_t)TURN) {
            wreg(0u, 0xD0u);
            g_n.cut++;
            return;
        }
        if (i > 200000u) {
            fail("a command of more events than a disk has", g_s.fdc.command,
                 g_s.fdc.step);
        }
        g_cpu.cycles = when;
        g_due = ST_NEVER;
        st_fdc_event(&g_s, when);
    }
    if (g_s.fdc.mode != mode) {
        fail("a command wrote on the DMA chip's mode", g_s.fdc.mode, mode);
    }
}

/* The file and the memory are what they should be, all of them. */
static void same(const char *what)
{
    if (memcmp(g_file, g_file_was, g_size) != 0) {
        uint32_t i = 0u;

        while (g_file[i] == g_file_was[i]) {
            i++;
        }
        fprintf(stderr, "after %s, byte %u of the file is %02x, not %02x\n",
                what, (unsigned)i, g_file[i], g_file_was[i]);
        fail("the file", i, g_size);
    }
    if (memcmp(g_ram, g_ram_was, RAM) != 0) {
        uint32_t i = 0u;

        while (g_ram[i] == g_ram_was[i]) {
            i++;
        }
        fprintf(stderr, "after %s, byte %u of memory is %02x, not %02x\n", what,
                (unsigned)i, g_ram[i], g_ram_was[i]);
        fail("the memory", i, 0u);
    }
}

static void keep(void)
{
    memcpy(g_file_was, g_file, g_size);
    memcpy(g_ram_was, g_ram, RAM);
}

static const ref_track_t *under(void)
{
    static const ref_track_t k_none;
    const uint32_t drive = (g_port >> 1) & 3u;
    const uint32_t head = g_s.fdc.drive[0].head;

    return (drive != 0u || head >= TRACKS) ? &k_none
                                           : &g_ref[g_port & 1u][head];
}

/*
 * Which of a track's sectors the controller comes to first from `when`: of
 * any ID, or of those of a track, or of a track and a sector. More than one
 * where the file does not say, or two are at one place: a bit for each.
 */
static uint32_t first_of(const ref_track_t *t, uint32_t what, uint64_t when,
                         uint32_t *bad)
{
    const uint32_t angle_now = (uint32_t)((when - g_s.fdc.index_at) % TURN);
    uint32_t least = UINT32_MAX;
    uint32_t bits = 0u;

    *bad = 0u;
    for (uint32_t i = 0u; t->there && i < t->n; i++) {
        const ref_sector_t *const x = &t->sector[i];
        uint32_t wait = 0u;

        if (what != ANY) {
            if (x->id[0] != g_s.fdc.track ||
                (what == TRACK_AND_SECTOR && x->id[2] != g_s.fdc.sector)) {
                continue;
            }
            if ((x->flags & 0x18u) == 0x18u) {
                *bad = S_CRC;
                continue;
            }
            if (what == TRACK_AND_SECTOR && x->data == NOWHERE) {
                continue;
            }
        }
        if (x->bit != NOWHERE) {
            const uint32_t is =
                (uint32_t)((uint64_t)x->bit * TURN / (8u * t->bytes));

            wait = (is + TURN - angle_now) % TURN;
        }
        /* A cycle either side of the index is a turn: say nothing then. */
        if (wait > TURN - 8u) {
            return UINT32_MAX;
        }
        if (least != UINT32_MAX && wait <= least + 8u && wait + 8u >= least) {
            bits |= 1u << i;
            least = (wait < least) ? wait : least;
        } else if (wait < least) {
            bits = 1u << i;
            least = wait;
        }
    }
    return bits;
}

/*
 * Whether a sector looked for from `when` can be over now: it comes round,
 * 44 bytes go by to its data, that takes what the file says, and its CRC is
 * two bytes more.
 */
static bool is_time(const ref_track_t *t, const ref_sector_t *x, uint64_t when)
{
    const uint64_t us32 = (uint64_t)TURN * 1000u / t->bytes; /* a byte */
    const uint64_t data =
        (x->us != 0u) ? (uint64_t)x->us * (ST_HZ / 1000u) : us32 * x->size;
    const uint64_t after = (44u * us32 + data) / 1000u + ST_US(64u);
    uint64_t at = g_cpu.cycles - after - g_s.fdc.index_at;

    if (x->bit == NOWHERE) {
        return true;
    }
    if (g_cpu.cycles + 200u < when + after) {
        return false;
    }
    /* and to 200 cycles, a byte's time being 256 */
    at += 200u;
    at -= (uint64_t)x->bit * TURN / (8u * t->bytes);
    return at % TURN <= 400u;
}

/* Whether these bytes, at `got`, are that sector's. */
static bool is_data(const ref_sector_t *x, const uint8_t *got, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        const uint32_t mask =
            (x->mask != NOWHERE) ? g_file_was[x->mask + i] : 0xFFu;

        if (((got[i] ^ g_file_was[x->data + i]) & mask) != 0u) {
            return false;
        }
    }
    return true;
}

static void sector_command(uint32_t v, uint32_t sector, uint32_t addr,
                           uint32_t count, bool write)
{
    const ref_track_t *const t = under();
    const bool several = (v & 0x10u) != 0u;
    const bool turning = g_cpu.cycles < g_s.fdc.motor_until;
    uint32_t room = count * 512u;
    uint32_t to = addr;
    uint32_t expect = 0u;
    uint32_t status;
    uint64_t when;

    wreg(2u, sector);
    dma(addr, count, write);
    g_told = false;
    g_s.fdc.drive[0].told = false;
    wreg(0u, v);
    when = g_cpu.cycles +
           ((turning || (v & 8u) != 0u) ? ST_US(20u) : 6u * (uint64_t)TURN);
    when += ((v & 4u) != 0u) ? ST_MS(30u) : 0u;

    /* As far as the first of its sectors is known: the next begins when
     * this one ends, which is not this one's to say. */
    {
        uint32_t bad;
        const uint32_t bits =
            g_known ? first_of(t, TRACK_AND_SECTOR, when, &bad) : UINT32_MAX;

        run(several ? 400u : UINT32_MAX);
        status = rreg(0u) & 0x7Fu;
        if (g_show) {
            fprintf(stderr,
                    "  %s %u%s, %u from %05x: first of %x, status %02x\n",
                    write ? "write" : "read", (unsigned)sector,
                    several ? " and on" : "", (unsigned)count, (unsigned)addr,
                    (unsigned)bits, (unsigned)status);
        }
        if (!g_known) {
            if (!write && memcmp(g_file, g_file_was, g_size) != 0) {
                fail("a read changed the file", v, sector);
            }
            keep();
            return;
        }
        if (bits == UINT32_MAX || several) {
            if (!write) {
                memcpy(g_ram_was, g_ram, RAM);
                same("sectors read");
            }
            keep();
            return;
        }
        if (bits == 0u) {
            g_n.none++;
            if (status != (S_NOT_FOUND | bad)) {
                fail("a sector that is not there: its status", status, bad);
            }
            if (g_told) {
                fail("told of writing with no sector", v, sector);
            }
            same("no sector");
            return;
        }
        for (uint32_t i = 0u; i < t->n; i++) {
            const ref_sector_t *const x = &t->sector[i];
            uint32_t moved = (x->size < room) ? x->size : room;

            if ((bits >> i & 1u) == 0u) {
                continue;
            }
            expect = (moved < x->size) ? S_LOST : 0u;
            if (write) {
                if (count == 0u) { /* nothing comes: nothing is written */
                    moved = 0u;
                } else {
                    /* past the count, or the memory: what the chip gives */
                    bool ok = true;

                    for (uint32_t b = 0u; b < x->size; b++) {
                        const uint32_t from = to + b;
                        const uint8_t gives = (b >= moved)   ? 0u
                                              : (from < RAM) ? g_ram_was[from]
                                                             : 0xFFu;

                        ok = ok && g_file[x->data + b] == gives;
                    }
                    if (!ok) {
                        continue;
                    }
                    memcpy(&g_file_was[x->data], &g_file[x->data], x->size);
                }
                if (!g_told) {
                    fail("not told of writing", v, sector);
                }
            } else {
                uint32_t here = 0u;

                expect |= ((x->flags & F_DELETED) != 0u) ? S_DELETED : 0u;
                expect |= ((x->flags & F_CRC) != 0u) ? S_CRC : 0u;
                /* sixteen bytes at a time, where there is room for them */
                while (here < moved && to + here + 16u <= RAM) {
                    here += 16u;
                }
                if (!is_data(x, &g_ram[(to < RAM) ? to : 0u], here)) {
                    continue;
                }
                memcpy(&g_ram_was[(to < RAM) ? to : 0u],
                       &g_ram[(to < RAM) ? to : 0u], here);
                g_n.fuzzy += x->mask != NOWHERE;
                g_n.uneven += x->flags & F_UNEVEN;
            }
            if (status != expect) {
                fail("a sector's status", status, expect);
            }
            if ((!write || count != 0u) && !is_time(t, x, when)) {
                fail("a sector over when it is not", i, sector);
            }
            g_n.lost += (expect & S_LOST) != 0u;
            g_n.crc += (expect & S_CRC) != 0u;
            same(write ? "a sector written" : "a sector read");
            if (write) {
                g_n.writes++;
            } else {
                g_n.reads++;
            }
            return;
        }
        fail(write ? "none of the sectors was written"
                   : "none of the sectors was read",
             bits, sector);
    }
}

/* A seek: whether the track it is on is the one it is asked for. */
static void seek(uint32_t v, uint32_t to)
{
    uint32_t bad = 0u;
    bool found = false;
    const ref_track_t *t;
    uint32_t status;

    wreg(3u, to);
    wreg(0u, v);
    run(UINT32_MAX);
    status = rreg(0u) & 0x18u;
    t = under();
    if (g_show) {
        fprintf(stderr, "  %02x to %u: on %u, side %u, status %02x\n",
                (unsigned)v, (unsigned)to, (unsigned)g_s.fdc.drive[0].head,
                (unsigned)(g_port & 1u), (unsigned)status);
    }
    same("a seek");
    if (!g_known || (v & 4u) == 0u) {
        return;
    }
    for (uint32_t i = 0u; t->there && i < t->n; i++) {
        if (t->sector[i].id[0] == g_s.fdc.track) {
            if ((t->sector[i].flags & 0x18u) == 0x18u) {
                bad = S_CRC;
            } else {
                found = true;
            }
        }
    }
    if (status != (found ? 0u : S_NOT_FOUND | bad)) {
        fail("a seek's status", status, found);
    }
}

/* One ID, whichever comes by: its track is left in the sector register. */
static void read_id(uint32_t v)
{
    const ref_track_t *const t = under();
    const bool turning = g_cpu.cycles < g_s.fdc.motor_until;
    uint32_t bad;
    uint32_t bits;
    uint64_t when;
    uint32_t status;

    dma(0x100u, 1u, false);
    wreg(0u, v);
    when = g_cpu.cycles +
           ((turning || (v & 8u) != 0u) ? ST_US(20u) : 6u * (uint64_t)TURN);
    when += ((v & 4u) != 0u) ? ST_MS(30u) : 0u;
    bits = first_of(t, ANY, when, &bad);
    run(UINT32_MAX);
    status = rreg(0u) & 0x7Fu;
    same("an ID"); /* six bytes: they stay in the DMA chip */
    if (!g_known || bits == UINT32_MAX) {
        return;
    }
    if (bits == 0u) {
        if (status != S_NOT_FOUND) {
            fail("an ID where there is none", status, 0u);
        }
        return;
    }
    for (uint32_t i = 0u; i < t->n; i++) {
        const ref_sector_t *const x = &t->sector[i];

        if ((bits >> i & 1u) != 0u &&
            memcmp(g_s.fdc.fifo, x->id, (x->bit == NOWHERE) ? 4u : 6u) == 0 &&
            g_s.fdc.held == 6u && rreg(2u) == x->id[0] &&
            status == (((x->flags & 0x18u) == 0x18u) ? S_CRC : 0u)) {
            g_n.ids++;
            return;
        }
    }
    fail("an ID that is none of the next", bits, status);
}

static void read_track(uint32_t v, uint32_t addr, uint32_t count)
{
    const ref_track_t *const t = under();
    uint32_t n;

    dma(addr, count, false);
    wreg(0u, v);
    run(UINT32_MAX);
    if (g_known && t->there && t->image != NOWHERE) {
        n = t->image_bytes;
        n = (n < 512u * count) ? n : 512u * count;
        for (uint32_t i = 0u; i + 16u <= n && addr + i + 16u <= RAM; i += 16u) {
            if (memcmp(&g_ram[addr + i], &g_file_was[t->image + i], 16u) != 0) {
                fail("a track that is not the file's", i, n);
            }
        }
        g_n.tracks++;
    }
    memcpy(g_ram_was, g_ram, RAM);
    same("a track read");
}

/* A format: a sector or two with these IDs, and what the file has that
 * matches is written. */
static void write_track(uint32_t v, in_t *in)
{
    const ref_track_t *const t = under();
    uint32_t at = 40u;
    bool some = false;

    memset(&g_ram[0x400u], 0x4E, 0x3400u);
    for (uint32_t k = 0u; k < 3u; k++) {
        const uint32_t r = take(in, 1u);
        const ref_sector_t *const like =
            &t->sector[(t->there && t->n != 0u) ? r % t->n : 0u];
        uint8_t *const p = &g_ram[0x400u + at];
        uint8_t id[4];
        uint32_t size = 0u;

        memcpy(id, like->id, sizeof(id));
        id[2] = (uint8_t)(id[2] + ((r >= 0xE0u) ? 1u : 0u));
        memset(p, 0xF5, 3u);
        p[3] = 0xFEu;
        memcpy(p + 4, id, 4u);
        p[8] = 0xF7u;
        memset(p + 31, 0xF5, 3u);
        p[34] = 0xFBu;
        memset(p + 35, (int)(0x30u + k), 1024u);
        at += 35u + 1024u + 40u;
        for (uint32_t i = 0u; g_known && t->there && i < t->n && size == 0u;
             i++) {
            if (memcmp(t->sector[i].id, id, 4u) == 0 &&
                t->sector[i].data != NOWHERE) {
                size = t->sector[i].size;
                some = true;
                memset(&g_file_was[t->sector[i].data], (int)(0x30u + k), size);
            }
        }
    }
    memcpy(g_ram_was, g_ram, RAM);
    dma(0x400u, 26u, true);
    g_told = false;
    g_s.fdc.drive[0].told = false;
    wreg(0u, v);
    run(UINT32_MAX);
    if (!g_known || (t->image != NOWHERE && t->image_bytes < 5000u)) {
        keep(); /* a turn too short for it */
        return;
    }
    same("a format");
    if (some && !g_told) {
        fail("not told of a format", v, 0u);
    }
    g_n.tracks++;
}

static void commands(in_t *in)
{
    const uint32_t most = 24u;

    for (uint32_t i = 0u; i < most && in->n != 0u; i++) {
        const uint32_t op = take(in, 1u);
        const uint32_t a = take(in, 1u);
        /* anywhere, and as far past the end */
        const ref_track_t *const t = under();
        const uint32_t sector =
            ((op & 0x40u) != 0u && t->n != 0u)
                ? t->sector[a % t->n].id[2] /* one that is there */
                : 1u + ((op >> 3) & 3u) + ((a == 0u) ? 7u : 0u);
        const uint32_t addr =
            (((a & 0x80u) != 0u) ? RAM - 1024u : 0x400u) + 16u * (a & 0x7Fu);

        g_n.commands++;
        switch (op & 7u) {
        case 0u:
        case 1u: /* restore, seek, and the steps; with and without looking */
            seek(((op >> 3) & 1u) != 0u ? 0x10u | ((op >> 4) & 0x0Fu)
                                        : ((op >> 1) & 0x7Cu),
                 a % (TRACKS + 1u));
            break;
        case 2u:
        case 3u:
            sector_command(0x80u | ((op >> 3) & 0x0Cu) |
                               ((op >= 0xE0u) ? 0x10u : 0u),
                           sector, addr, take(in, 1u) % 4u, false);
            break;
        case 4u:
            sector_command(0xA0u | ((op >> 3) & 0x0Cu) |
                               ((op >= 0xE0u) ? 0x10u : 0u),
                           sector, addr, take(in, 1u) % 4u, true);
            break;
        case 5u:
            read_id(0xC0u | ((op >> 3) & 0x0Cu));
            break;
        case 6u:
            if ((op & 0x80u) != 0u) {
                write_track(0xF0u | ((op >> 3) & 0x0Cu), in);
            } else {
                read_track(0xE0u | ((op >> 3) & 0x0Cu), addr, a % 16u);
            }
            break;
        default: /* the wires, the registers, time; and a command cut */
            if ((op & 0x40u) != 0u) {
                dma(addr, 1u + (a & 1u), (op & 0x20u) != 0u);
                wreg(0u, ((op & 0x20u) != 0u ? 0xA8u : 0x88u) |
                             ((a & 2u) != 0u ? 0x10u : 0u));
                run(a >> 2);
                keep();
            } else if ((op & 0x20u) != 0u) {
                g_port = (uint8_t)((a & 7u) == 7u ? 7u : (a & 1u));
            } else if ((op & 0x10u) != 0u) {
                wreg(1u, a % (TRACKS + 1u));
            } else {
                g_cpu.cycles += (uint64_t)a * a * 977u;
            }
            break;
        }
    }
}

/* ------------------------------------------------------------------ */

static void stats_at_exit(void)
{
    fprintf(stderr,
            "fuzz-floppy: %llu .MSA, %llu of them disks; %llu .ST, %llu .STX, "
            "%llu damaged, %llu raw; %llu commands: %llu sectors read, %llu "
            "written, %llu "
            "IDs, %llu tracks; %llu lost, %llu bad CRCs, %llu not found, %llu "
            "fuzzy, %llu uneven, %llu cut\n",
            g_n.msa, g_n.msa_ok, g_n.st, g_n.stx, g_n.hurt, g_n.raw,
            g_n.commands, g_n.reads, g_n.writes, g_n.ids, g_n.tracks, g_n.lost,
            g_n.crc, g_n.none, g_n.fuzzy, g_n.uneven, g_n.cut);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static bool once;
    in_t in = {data, size};
    uint32_t kind;

    if (!once) {
        once = true;
        g_show = getenv("FUZZ_SHOW") != NULL;
        g_ram = malloc(RAM);
        g_ram_was = malloc(RAM);
        if (g_ram == NULL || g_ram_was == NULL) {
            abort();
        }
        if (getenv("FUZZ_STATS") != NULL) {
            atexit(stats_at_exit);
        }
    }
    kind = take(&in, 1u) % 8u;
    if (kind == 0u) {
        msa_agrees(in.p, in.n, NULL);
        return 0;
    }
    if (kind == 1u) {
        msa_made(&in);
        return 0;
    }

    memset(g_ref, 0, sizeof(g_ref));
    g_known = kind != 2u;
    if (kind == 2u) { /* the file, and some of it again as commands */
        g_size = (uint32_t)in.n;
        g_file = copy_of(in.p, in.n);
        in.p += in.n - in.n / 4u;
        in.n /= 4u;
        g_n.raw++;
    } else if (kind == 3u) {
        make_st(&in);
    } else {
        make_stx(&in);
    }
    if (kind == 4u) { /* and then one that something went wrong with */
        uint8_t *const whole = g_file;

        g_known = false;
        for (uint32_t i = take(&in, 1u) % 4u; i != 0u; i--) {
            (void)hurt(g_file, g_size, &in);
        }
        g_size -= take(&in, 1u) % 8u;
        g_file = copy_of(whole, g_size);
        free(whole);
        g_n.hurt++;
    }
    g_file_was = copy_of(g_file, g_size);
    for (uint32_t i = 0u; i < RAM; i++) {
        g_ram[i] = (uint8_t)(i * 7u + (i >> 8) + 3u);
    }
    memcpy(g_ram_was, g_ram, RAM);

    memset(&g_s, 0, sizeof(g_s));
    memset(&g_cpu, 0, sizeof(g_cpu));
    g_s.cpu = &g_cpu;
    g_s.ram = g_ram;
    g_s.ram_size = RAM;
    g_s.io.disk_written = disk_written;
    g_s.io.floppy[0].data = g_file;
    g_s.io.floppy[0].size = g_size;
    g_cpu.cycles = 1000u;
    g_due = ST_NEVER;
    g_port = 0u;
    st_fdc_init(&g_s);
    commands(&in);

    free(g_file);
    free(g_file_was);
    return 0;
}
