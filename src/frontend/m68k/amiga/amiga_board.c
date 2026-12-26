/* SPDX-License-Identifier: Apache-2.0 */
/*
 * amiga_board.c - what the later Amigas have on their boards beside the chips:
 * the 600's and 1200's Gayle, the 3000's and 4000's Gary and Ramsey, the IDE
 * port that three of them have, and the clock that the battery keeps, which
 * most do.
 *
 *            600 and 1200                  3000 and 4000
 *   A0_0000  the card's slot, with none
 *   BF_0000  the CIAs                      the same
 *   DA_0000  IDE
 *   DA_8000  Gayle's four registers
 *   DC_0000  a clock, if it has one        the Ricoh
 *   DD_0000                                SCSI (amiga_scsi.c), the 3000's
 *   DD_2020                                IDE, the 4000's
 *   DE_0000                                Gary and Ramsey
 *   DE_1000  Gayle's number, a bit a read
 *   DF_8000                                may anything interrupt
 *   DF_F000  the chips' registers          the same
 *
 * Gary, Ramsey and the clock are from Commodore's A3000+ System Specification
 * (Haynie, 1991), chapter 2. For Gayle there is no document of Commodore's to
 * be had: where its registers are is what NetBSD's drivers know (gayle.h,
 * wdc_amiga.c), and how they answer what its ROM expects of them.
 */
#include "amiga.h"

#include <string.h>

#define RAMSEY_VERSION 0x0Fu

/* Gayle's change register and its enables, IDE's bit of them */
#define GAYLE_IDE 0x80u
#define GAYLE_ID(a) (((a)->chips == AMIGA_AGA) ? 0xD1u : 0xD0u)

/* ------------------------------------------------------------------ */
/* Interrupts                                                          */
/* ------------------------------------------------------------------ */

/* The line to Paula's INT2 that the board has. */
bool amiga_board_asks(const amiga_t *a)
{
    const amiga_board_t *const b = &a->board;

    if (b->kind == AMIGA_GAYLE) {
        return (b->change & b->enable & GAYLE_IDE) != 0u;
    }
    return b->scsi_here ? amiga_scsi_asks(a) : b->ide_here && b->ide.irq;
}

/* ------------------------------------------------------------------ */
/* IDE                                                                 */
/* ------------------------------------------------------------------ */

static void ide_moved(void *ctx)
{
    amiga_t *const a = ctx;
    amiga_board_t *const b = &a->board;

    if (b->ide.irq && !b->ide_was) {
        b->change |= GAYLE_IDE;
    }
    b->ide_was = b->ide.irq;
    if (b->ide.wait_us == 0u) {
        b->ide_at = AMIGA_NEVER;
    } else if (b->ide_at == AMIGA_NEVER) {
        b->ide_at = a->agnus.at + (uint64_t)b->ide.wait_us * a->audio.clock_hz / 1000000u;
    }
    amiga_interrupts(a);
}

static void written(void *ctx, const emu_media_t *disk)
{
    const amiga_t *const a = ctx;

    if (a->io.disk_written != NULL) {
        a->io.disk_written(a->io.disk_ctx, disk);
    }
}

/* A long word has each register, in the upper byte of its second half, and
 * A12 is the drive's other select. Gayle does not look at which half: its own
 * ROM takes the first, at DA_2000, and NetBSD the second, at DA_0002. The
 * port's halves are the other way about to a PC's, so that a sector is in
 * memory as it is on the disk. */
static bool ide_half(const amiga_t *a, uint32_t addr)
{
    return a->board.kind == AMIGA_GAYLE || (addr & 2u) != 0u;
}

static uint32_t ide_reg(uint32_t addr)
{
    return (addr >> 2 & 7u) | ((addr & 0x1000u) != 0u ? 8u : 0u);
}

static uint32_t swap(uint32_t v)
{
    return (v & 0xFFu) << 8 | (v >> 8 & 0xFFu);
}

static uint32_t ide_read(amiga_t *a, uint32_t addr)
{
    amiga_board_t *const b = &a->board;
    const uint32_t reg = ide_reg(addr);

    if (reg == 0u) {
        return swap(ata_read_data(&b->ide));
    }
    if (reg == 8u && b->kind == AMIGA_FAT_GARY) {
        return b->ide.irq ? 0xFFFFu : 0x7FFFu;
    }
    if (!ide_half(a, addr) || (reg > 7u && reg != 14u)) {
        return 0xFFFFu;
    }
    return (uint32_t)ata_read(&b->ide, (reg == 14u) ? (uint32_t)ATA_ALTERNATE : reg) << 8 |
           0xFFu;
}

static void ide_write(amiga_t *a, uint32_t addr, uint32_t v)
{
    amiga_board_t *const b = &a->board;
    const uint32_t reg = ide_reg(addr);

    if (reg == 0u) {
        ata_write_data(&b->ide, (uint16_t)swap(v));
    } else if (ide_half(a, addr) && (reg < 8u || reg == 14u)) {
        ata_write(&b->ide, (reg == 14u) ? (uint32_t)ATA_ALTERNATE : reg,
                  (uint8_t)(v >> 8));
    }
}

/* ------------------------------------------------------------------ */
/* The 600's and the 1200's                                            */
/* ------------------------------------------------------------------ */

static uint32_t gayle_read(amiga_t *a, uint32_t addr)
{
    amiga_board_t *const b = &a->board;

    switch (addr >> 12) {
    case 0xDA8u: /* what the card and the drive say now; there is no card */
        return b->ide.irq ? GAYLE_IDE : 0u;
    case 0xDA9u:
        return b->change;
    case 0xDAAu:
        return b->enable;
    case 0xDABu:
        return b->timing;
    default:
        /* its number, from the top; what comes after is not known */
        return (GAYLE_ID(a) << (b->id_bit++ & 7u) & 0x80u) | 0x7Fu;
    }
}

static void gayle_write(amiga_t *a, uint32_t addr, uint8_t v)
{
    amiga_board_t *const b = &a->board;

    switch (addr >> 12) {
    case 0xDA8u:
        break;
    case 0xDA9u: /* a nought takes back what has happened */
        b->change &= v;
        amiga_interrupts(a);
        break;
    case 0xDAAu:
        b->enable = v;
        amiga_interrupts(a);
        break;
    case 0xDABu:
        b->timing = v;
        break;
    default:
        b->id_bit = 0u;
        break;
    }
}

/* ------------------------------------------------------------------ */
/* The 3000's and the 4000's                                           */
/* ------------------------------------------------------------------ */

/* One of the bytes, of which Gary's have one bit. */
static uint32_t gary_read(amiga_t *a, uint32_t addr)
{
    amiga_board_t *const b = &a->board;
    bool on = false;

    switch (addr & 3u) {
    case 0u:
        on = b->timed_out;
        b->timed_out = false;
        break;
    case 1u:
        on = b->waits_for_ever;
        break;
    case 2u:
        on = b->cold;
        break;
    default:
        return ((addr & 0x40u) != 0u) ? RAMSEY_VERSION : b->ramsey;
    }
    return on ? 0x80u : 0u;
}

static void gary_write(amiga_t *a, uint32_t addr, uint8_t v)
{
    amiga_board_t *const b = &a->board;
    const bool on = (v & 0x80u) != 0u;

    switch (addr & 3u) {
    case 0u:
        b->fails = on;
        break;
    case 1u:
        b->waits_for_ever = on;
        break;
    case 2u:
        b->cold = on;
        break;
    default:
        if ((addr & 0x40u) == 0u) {
            b->ramsey = v;
        }
        break;
    }
}

/* Nothing answers at this address, and Gary ends the cycle: with a bus error,
 * once the system has asked for one, or as if something had. */
bool amiga_board_nobody(amiga_t *a)
{
    amiga_board_t *const b = &a->board;

    a->strange++;
    if (b->kind != AMIGA_FAT_GARY) {
        return true;
    }
    b->timed_out = true;
    if (!b->fails) {
        a->cpu->cycles += 32u * a->cck; /* 9 us */
        return true;
    }
    a->cpu->cycles += (uint64_t)(a->audio.clock_hz / 4u) * a->cck; /* 250 ms */
    return false;
}

/* ------------------------------------------------------------------ */
/* Who is at an address                                                */
/* ------------------------------------------------------------------ */

typedef enum { NOBODY = 0, IDE, GAYLE, GARY, CLOCK, SCSI, IRQS, ROM } who_t;

static who_t who(const amiga_t *a, uint32_t addr)
{
    const amiga_board_t *const b = &a->board;

    if (addr >> 16 == 0xDCu) {
        return (b->clock != AMIGA_NO_CLOCK) ? CLOCK : NOBODY;
    }
    if (b->kind == AMIGA_GAYLE) {
        if (addr >> 14 == 0xDA0000u >> 14) {
            return IDE;
        }
        return (addr >> 14 == 0xDA8000u >> 14 || addr >> 12 == 0xDE1u) ? GAYLE : NOBODY;
    }
    if (b->kind == AMIGA_FAT_GARY) {
        if (addr >> 15 == 0xDE0000u >> 15) {
            return GARY;
        }
        if (addr >> 14 == 0xDF8000u >> 14) {
            return IRQS;
        }
        if (addr >> 16 == 0xDDu) {
            return b->scsi_here ? SCSI : (addr >> 13 == 0xDD2000u >> 13) ? IDE : NOBODY;
        }
        /* Gary ends a cycle in a ROM's place whether there is a ROM or not:
         * both Kickstarts look for one at F0_0000 with the bus error on, and
         * are not ready for one. */
        if (addr >> 19 == 0xF00000u >> 19) {
            return ROM;
        }
    }
    return NOBODY;
}

/* A byte or a word; false when there is nothing there. */
bool amiga_board_read(amiga_t *a, uint32_t addr, uint32_t size, uint32_t *out)
{
    amiga_board_t *const b = &a->board;
    const who_t w = who(a, addr);
    uint32_t v = 0xFFFFu;

    switch (w) {
    case NOBODY:
        return false;
    case IDE:
        v = ide_read(a, addr);
        break;
    case GAYLE:
        v = gayle_read(a, addr) * 0x101u;
        break;
    case CLOCK:
        if (size == 2u || (addr & 1u) != 0u) {
            v = 0xFFF0u | nibble_rtc_read(&b->rtc, addr >> 2 & 15u);
        }
        break;
    case IRQS:
        v = b->no_irqs ? 0x7FFFu : 0xFFFFu;
        break;
    case ROM:
        break;
    case SCSI:
        return amiga_scsi_read(a, addr, size, out);
    case GARY:
        *out = gary_read(a, addr);
        if (size == 2u) {
            *out = *out << 8 | gary_read(a, addr + 1u);
        }
        return true;
    }
    *out = (size == 2u) ? v : ((addr & 1u) != 0u) ? v & 0xFFu : v >> 8;
    return true;
}

/* `v` is a word, or a byte on both halves of the bus. */
bool amiga_board_write(amiga_t *a, uint32_t addr, uint32_t size, uint32_t v)
{
    amiga_board_t *const b = &a->board;

    switch (who(a, addr)) {
    case IDE:
        ide_write(a, addr, v);
        break;
    case GAYLE:
        gayle_write(a, addr, (uint8_t)(v >> 8));
        break;
    case CLOCK:
        if (size == 2u || (addr & 1u) != 0u) {
            nibble_rtc_write(&b->rtc, addr >> 2 & 15u, (uint8_t)v);
        }
        break;
    case IRQS:
        b->no_irqs = (v & 0x8000u) == 0u;
        amiga_interrupts(a);
        break;
    case GARY:
        gary_write(a, addr, (uint8_t)(v >> 8));
        if (size == 2u) {
            gary_write(a, addr + 1u, (uint8_t)v);
        }
        break;
    case ROM:
        break;
    case SCSI:
        return amiga_scsi_write(a, addr, size, v);
    case NOBODY:
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Time, and starting it                                               */
/* ------------------------------------------------------------------ */

uint64_t amiga_board_next(const amiga_t *a)
{
    return a->board.scsi_here ? a->scsi.at : a->board.ide_at;
}

void amiga_board_run(amiga_t *a)
{
    amiga_board_t *const b = &a->board;

    if (a->agnus.at >= b->ide_at) {
        b->ide_at = AMIGA_NEVER;
        ata_go(&b->ide);
    }
    if (b->scsi_here) {
        amiga_scsi_run(a);
    }
}

static uint64_t clock_now(void *ctx)
{
    return ((const amiga_t *)ctx)->agnus.at;
}

/* The pin RESET. */
void amiga_board_reset(amiga_t *a)
{
    amiga_board_t *const b = &a->board;

    b->change = b->enable = b->timing = 0u;
    b->id_bit = 0u;
    b->fails = b->waits_for_ever = b->timed_out = false;
    b->no_irqs = false;
    /* static columns, by four, and of which density */
    b->ramsey = (uint8_t)(0x10u | ((a->near_size >= 4u * 0x100000u) ? 8u : 0u));
    b->ide_was = false;
    b->ide_at = AMIGA_NEVER;
    ata_reset(&b->ide);
    if (b->scsi_here) {
        amiga_scsi_reset(a);
    }
}

void amiga_board_start(amiga_t *a)
{
    amiga_board_t *const b = &a->board;

    memset(&b->ide, 0, sizeof(b->ide));
    if (b->ide_here) {
        b->ide.media = a->io.disk;
    }
    b->ide.moved = ide_moved;
    b->ide.written = written;
    b->ide.ctx = a;
    b->cold = true;
    if (b->scsi_here) {
        amiga_scsi_start(a);
    }
    b->rtc.clock = clock_now;
    b->rtc.ctx = a;
    b->rtc.hz = a->audio.clock_hz;
    b->rtc.ricoh = b->clock == AMIGA_RICOH;
    nibble_rtc_init(&b->rtc,
                    (a->io.wall_time != 0u) ? a->io.wall_time : 725846400u); /* 1993 */
}
