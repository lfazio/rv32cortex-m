/* SPDX-License-Identifier: Apache-2.0 */
/*
 * amiga_scsi.c - the 3000's SCSI port: its WD33C93A, the DMA controller
 * between that and memory, and the machine's hard disk at address 6, where
 * Commodore put it.
 *
 * From the A3000+ System Specification, 2.4, which describes the later of the
 * two controllers and says where the earlier, the 3000's, differs. A register
 * is a long word, whichever part of it is asked for; those that only make
 * something happen do so for a read or a write.
 *
 *   DD_0004  how many words, which nothing here counts
 *   DD_0008  control          DD_001C  what interrupts
 *   DD_000C  the address      DD_003C  stop
 *   DD_0010  start            DD_0040  the WD33C93A's first address
 *   DD_0014  flush            DD_0042  and its second; both again at 44
 *   DD_0018  no interrupt, for as long as the WD33C93A's line is down: it is
 *            its line that interrupts, and the Kickstart counts on it to do
 *            so again after this
 *
 * What comes in goes to memory by whole long words, and the last few bytes
 * stay in the FIFO until it is flushed.
 */
#include "amiga.h"

#include <string.h>

#define DISK_ID 6u
#define KHZ 14300u /* the WD33C93A's clock */
#define BURST 512u /* bytes, that are moved at one time */

/* The control register. */
#define ENABLED 0x100u
#define RESET 0x010u
#define INTERRUPTS 0x004u
#define TO_SCSI 0x002u

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

static uint8_t *at(amiga_t *a, uint32_t addr)
{
    if (addr < a->chip_size) {
        return a->chip + addr;
    }
    if (addr - (0x08000000u - a->near_size) < a->near_size) {
        return a->near + (addr - (0x08000000u - a->near_size));
    }
    if (a->fast_at != 0u && addr - a->fast_at < a->fast_size) {
        return a->fast + (addr - a->fast_at);
    }
    return NULL;
}

/* The bytes that are held, to where they belong. */
static void empty(amiga_t *a)
{
    amiga_scsi_t *const s = &a->scsi;
    const uint32_t from = s->addr - s->nheld;

    for (uint32_t i = 0u; i < s->nheld; i++) {
        uint8_t *const p = at(a, from + i);

        if (p != NULL) {
            *p = s->held[i];
        }
    }
    if (s->nheld != 0u) {
        amiga_wrote(a, from & ~3u);
        amiga_wrote(a, (from & ~3u) + 2u);
    }
    s->nheld = 0u;
}

static void in(amiga_t *a, uint8_t v)
{
    amiga_scsi_t *const s = &a->scsi;

    s->held[s->nheld++] = v;
    s->addr++;
    if ((s->addr & 3u) == 0u) {
        empty(a);
    }
}

static uint8_t out(amiga_t *a)
{
    const uint8_t *const p = at(a, a->scsi.addr++);

    return (p != NULL) ? *p : 0xFFu;
}

/* ------------------------------------------------------------------ */
/* What happens, and when                                              */
/* ------------------------------------------------------------------ */

/* DRQ, and the controller on and going the same way. */
static bool flows(const amiga_scsi_t *s)
{
    return s->wd.drq && (s->control & ENABLED) != 0u &&
           ((s->control & TO_SCSI) != 0u) == wd33c93_sends(&s->wd);
}

static uint64_t in_ns(const amiga_t *a, uint64_t ns)
{
    return a->agnus.at + ns * (a->audio.clock_hz / 1000u) / 1000000u + 1u;
}

static void moved(void *ctx)
{
    amiga_t *const a = ctx;
    amiga_scsi_t *const s = &a->scsi;

    if (s->busy) {
        return; /* once, at the burst's end */
    }
    if (s->wd.wait_us != s->waits) { /* another wait, or none */
        s->waits = s->wd.wait_us;
        s->at = (s->waits != 0u) ? in_ns(a, (uint64_t)s->waits * 1000u) : AMIGA_NEVER;
        s->moves = false;
    }
    if (s->waits == 0u && flows(s) != s->moves) {
        s->moves = !s->moves;
        s->at = s->moves ? in_ns(a, (uint64_t)BURST * wd33c93_byte_ns(&s->wd)) : AMIGA_NEVER;
    }
    amiga_interrupts(a);
}

void amiga_scsi_run(amiga_t *a)
{
    amiga_scsi_t *const s = &a->scsi;

    if (a->agnus.at < s->at) {
        return;
    }
    s->at = AMIGA_NEVER;
    if (s->waits != 0u) {
        s->waits = 0u;
        s->busy = true; /* it may wait again, for as long */
        wd33c93_go(&s->wd);
        s->busy = false;
    } else {
        s->moves = false;
        s->busy = true;
        for (uint32_t i = 0u; i < BURST && flows(s); i++) {
            if ((s->control & TO_SCSI) != 0u) {
                wd33c93_give(&s->wd, out(a));
            } else {
                in(a, wd33c93_take(&s->wd));
            }
        }
        s->busy = false;
    }
    moved(a);
}

bool amiga_scsi_asks(const amiga_t *a)
{
    return a->scsi.wd.irq && (a->scsi.control & INTERRUPTS) != 0u;
}

/* ------------------------------------------------------------------ */
/* The registers                                                       */
/* ------------------------------------------------------------------ */

static void control(amiga_t *a, uint32_t v)
{
    amiga_scsi_t *const s = &a->scsi;
    const bool reset = (v & ~(uint32_t)s->control & RESET) != 0u;

    s->control = (uint16_t)((s->control & ENABLED) | (v & 0xFFu));
    if (reset) {
        wd33c93_reset(&s->wd);
    }
    moved(a);
}

/* One of those that make something happen. */
static void strobe(amiga_t *a, uint32_t reg)
{
    amiga_scsi_t *const s = &a->scsi;

    switch (reg) {
    case 0x10u:
        s->control |= ENABLED;
        break;
    case 0x14u:
        empty(a);
        break;
    case 0x3Cu:
        s->control &= (uint16_t)~ENABLED;
        s->nheld = 0u;
        break;
    default:
        return;
    }
    moved(a);
}

/* A half of a long word. */
static uint32_t get(amiga_t *a, uint32_t reg)
{
    const amiga_scsi_t *const s = &a->scsi;
    uint32_t v;

    switch (reg & ~2u) {
    case 0x04u:
        v = s->words;
        break;
    case 0x08u:
        v = s->control;
        break;
    case 0x0Cu:
        v = s->addr;
        break;
    case 0x1Cu: /* all it has gone at once: the FIFO is empty */
        v = 1u | (s->wd.irq ? 0xE0u : 0u) | (amiga_scsi_asks(a) ? 0x10u : 0u);
        break;
    default:
        strobe(a, reg & ~2u);
        return 0u;
    }
    return ((reg & 2u) != 0u) ? v & 0xFFFFu : v >> 16;
}

static void put(amiga_t *a, uint32_t reg, uint32_t v)
{
    amiga_scsi_t *const s = &a->scsi;
    const bool low = (reg & 2u) != 0u;

    switch (reg & ~2u) {
    case 0x04u:
        s->words = low ? (s->words & 0xFFFF0000u) | v : (s->words & 0xFFFFu) | v << 16;
        break;
    case 0x08u:
        if (low) {
            control(a, v);
        }
        break;
    case 0x0Cu: /* a transfer begins at a word */
        s->addr = low ? (s->addr & 0xFFFF0000u) | (v & 0xFFFEu)
                      : (s->addr & 0xFFFFu) | v << 16;
        s->nheld = 0u;
        break;
    default:
        strobe(a, reg & ~2u);
        break;
    }
}

/* DD_0000 to DD_00FF, over and over; a word, or a byte. */
bool amiga_scsi_read(amiga_t *a, uint32_t addr, uint32_t size, uint32_t *out_)
{
    const uint32_t reg = addr & 0xFEu;
    uint32_t v = 0xFFFFu;

    if (reg < 0x40u) {
        v = get(a, reg);
    } else if (reg < 0x4Au && (size == 2u || (addr & 1u) != 0u)) {
        v = 0xFF00u | (((reg & 2u) != 0u) ? wd33c93_read(&a->scsi.wd)
                                         : wd33c93_status(&a->scsi.wd));
    }
    *out_ = (size == 2u) ? v : ((addr & 1u) != 0u) ? v & 0xFFu : v >> 8;
    return true;
}

bool amiga_scsi_write(amiga_t *a, uint32_t addr, uint32_t size, uint32_t v)
{
    const uint32_t reg = addr & 0xFEu;

    if (reg < 0x40u) {
        put(a, reg, v & 0xFFFFu);
    } else if (reg < 0x4Au && (size == 2u || (addr & 1u) != 0u)) {
        if ((reg & 2u) != 0u) {
            wd33c93_write(&a->scsi.wd, (uint8_t)v);
        } else {
            wd33c93_select(&a->scsi.wd, (uint8_t)v);
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Starting it                                                         */
/* ------------------------------------------------------------------ */

static void written(void *ctx, const emu_media_t *disk)
{
    const amiga_t *const a = ctx;

    if (a->io.disk_written != NULL) {
        a->io.disk_written(a->io.disk_ctx, disk);
    }
}

void amiga_scsi_reset(amiga_t *a)
{
    amiga_scsi_t *const s = &a->scsi;

    s->control = 0u;
    s->nheld = 0u;
    s->moves = s->busy = false;
    s->waits = 0u;
    s->at = AMIGA_NEVER;
    scsi_bus_reset(&s->bus);
    wd33c93_reset(&s->wd);
}

void amiga_scsi_start(amiga_t *a)
{
    amiga_scsi_t *const s = &a->scsi;

    memset(s, 0, sizeof(*s));
    if (a->board.scsi_here) {
        s->bus.disk[DISK_ID].media = a->io.disk;
    }
    s->bus.written = written;
    s->bus.ctx = a;
    scsi_bus_init(&s->bus);
    s->wd.bus = &s->bus;
    s->wd.moved = moved;
    s->wd.ctx = a;
    s->wd.khz = KHZ;
}
