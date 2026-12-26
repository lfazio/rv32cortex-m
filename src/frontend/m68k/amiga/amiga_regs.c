/* SPDX-License-Identifier: Apache-2.0 */
/*
 * amiga_regs.c - the custom chips' registers, DFF000 to DFF1FE, and what Paula
 * has beside the sound and the disks: the interrupts, the serial port and the
 * pins of the two ports. Appendix A of the Amiga Hardware Reference Manual.
 */
#include "amiga.h"

/* ------------------------------------------------------------------ */
/* Interrupts                                                          */
/* ------------------------------------------------------------------ */

/* The requests that are let through, as the processor's levels. */
void amiga_interrupts(amiga_t *a)
{
    static const uint8_t k_level[AMIGA_INT_INTEN + 1u] = {1u, 1u, 1u, 2u, 3u, 3u, 3u, 4u,
                                                          4u, 4u, 4u, 5u, 5u, 6u, 6u};
    uint32_t now = 0u;
    uint32_t changed;

    /* a CIA that still asks is a request that comes back */
    for (uint32_t i = 0u; i < 2u; i++) {
        if (a->cia[i].irq_on) {
            a->intreq |= (uint16_t)(1u << ((i == 0u) ? AMIGA_INT_PORTS : AMIGA_INT_EXTER));
        }
    }
    if (amiga_board_asks(a)) {
        a->intreq |= 1u << AMIGA_INT_PORTS;
    }
    if ((a->intena >> AMIGA_INT_INTEN & 1u) != 0u && !a->board.no_irqs) {
        const uint32_t on = a->intreq & a->intena;

        for (uint32_t i = 0u; i <= AMIGA_INT_INTEN; i++) {
            now |= (on >> i & 1u) << k_level[i];
        }
    }
    changed = now ^ a->levels;
    a->levels = now;
    for (uint32_t i = 1u; changed != 0u && i < 7u; i++) {
        if ((changed >> i & 1u) != 0u) {
            m68k_set_line(a->cpu, i, (now >> i & 1u) != 0u);
        }
    }
}

void amiga_raise(amiga_t *a, uint32_t bit)
{
    if ((a->intreq >> bit & 1u) == 0u) {
        a->intreq |= (uint16_t)(1u << bit);
        amiga_interrupts(a);
    }
}

/* A register whose bit 15 says whether the others are set or cleared. */
static uint16_t set_or_clear(uint16_t reg, uint16_t v)
{
    v &= 0x7FFFu;
    return reg | v;
}

static uint16_t with(uint16_t reg, uint16_t v)
{
    return ((v & 0x8000u) != 0u) ? set_or_clear(reg, v) : (uint16_t)(reg & ~v);
}

/* ------------------------------------------------------------------ */
/* The serial port                                                     */
/* ------------------------------------------------------------------ */

static uint64_t bit_time(const amiga_t *a)
{
    return (a->serper & 0x7FFFu) + 1u;
}

static void begin(amiga_t *a, uint64_t now)
{
    uint32_t bits = 1u; /* the start bit */

    a->tx_shift = a->serdat;
    a->tx_waits = false;
    a->tx_busy = true;
    /* it is over when there is nothing left but noughts: the stop bit is the
     * program's to write */
    while (a->tx_shift >> (bits - 1u) != 0u) {
        bits++;
    }
    a->tx_at = now + bits * bit_time(a);
    amiga_raise(a, AMIGA_INT_TBE);
}

void amiga_serial_run(amiga_t *a, uint64_t now)
{
    int c;

    while (a->tx_busy && now >= a->tx_at) {
        const uint64_t at = a->tx_at;

        a->tx_busy = false;
        if (a->io.serial_tx != NULL) {
            a->io.serial_tx(a->io.serial_ctx, (uint8_t)a->tx_shift);
        }
        if (a->tx_waits) {
            begin(a, at);
        }
    }
    if (a->io.serial_rx == NULL || now < a->rx_at ||
        (a->intreq >> AMIGA_INT_RBF & 1u) != 0u) {
        return;
    }
    c = a->io.serial_rx(a->io.serial_ctx);
    a->rx_at = now + 10u * bit_time(a);
    if (c >= 0) {
        a->serdatr = (uint16_t)(0x100u | (uint32_t)c);
        amiga_raise(a, AMIGA_INT_RBF);
    }
}

static uint16_t serial_says(const amiga_t *a)
{
    return (uint16_t)(a->serdatr | ((a->intreq >> AMIGA_INT_RBF & 1u) << 14) |
                      (a->tx_waits ? 0u : 0x2000u) |
                      ((a->tx_waits || a->tx_busy) ? 0u : 0x1000u) | 0x0800u);
}

/* ------------------------------------------------------------------ */
/* Reading                                                             */
/* ------------------------------------------------------------------ */

/* Agnus's number: which it is, and bit 4 for one of 60 Hz. */
static uint32_t agnus_id(const amiga_t *a)
{
    static const uint8_t k_id[] = {[AMIGA_OCS] = 0x00u, [AMIGA_ECS] = 0x20u,
                                   [AMIGA_AGA] = 0x23u};

    return k_id[a->chips] | (a->pal_made ? 0u : 0x10u);
}

uint16_t amiga_reg_read(amiga_t *a, uint32_t reg)
{
    const agnus_t *const g = &a->agnus;
    uint16_t v;

    switch (reg) {
    case 0x002u: /* DMACONR */
        return (uint16_t)(g->dmacon | (a->blit.busy ? 0x4000u : 0u) |
                          (a->blit.zero ? 0x2000u : 0u));
    case 0x004u: /* VPOSR */
        return (uint16_t)((g->lof ? 0x8000u : 0u) | agnus_id(a) << 8 |
                          ((g->lol && a->chips != AMIGA_OCS) ? 0x80u : 0u) |
                          (g->v >> 8 & ((a->chips == AMIGA_OCS) ? 1u : 7u)));
    case 0x006u: /* VHPOSR */
        return (uint16_t)((g->v & 0xFFu) << 8 | g->h);
    case 0x00Au:
    case 0x00Cu:
        return amiga_input_joy(a, (reg - 0x00Au) / 2u);
    case 0x010u:
        return a->adkcon;
    case 0x012u:
    case 0x014u:
        return 0u; /* no paddles */
    case 0x016u:
        return amiga_input_pots(a);
    case 0x018u:
        return serial_says(a);
    case 0x01Au:
        return amiga_disk_byte(a);
    case 0x01Cu:
        return a->intena;
    case 0x01Eu:
        return a->intreq;
    case 0x088u:
    case 0x08Au: /* a strobe is one whichever way */
        agnus_jump(a, (reg - 0x088u) / 2u);
        return 0xFFFFu;
    default:
        return amiga_denise_read(&a->denise, g->h, reg, &v) ? v : 0xFFFFu;
    }
}

/* ------------------------------------------------------------------ */
/* Writing                                                             */
/* ------------------------------------------------------------------ */

static void high_of(uint32_t *p, uint16_t v)
{
    *p = (*p & 0xFFFFu) | (uint32_t)(v & 0x1Fu) << 16;
}

static void low_of(uint32_t *p, uint16_t v)
{
    *p = (*p & 0x1F0000u) | (v & 0xFFFEu);
}

static void half_of(uint32_t *p, uint32_t reg, uint16_t v)
{
    ((reg & 2u) == 0u) ? high_of(p, v) : low_of(p, v);
}

static void write_blitter(amiga_t *a, uint32_t reg, uint16_t v)
{
    static const uint8_t k_ptr[] = {AMIGA_BLIT_C, AMIGA_BLIT_B, AMIGA_BLIT_A,
                                    AMIGA_BLIT_D};
    amiga_blit_t *const b = &a->blit;
    const bool later = a->chips != AMIGA_OCS;

    switch (reg) {
    case 0x040u:
        b->con0 = v;
        break;
    case 0x042u:
        b->con1 = v;
        break;
    case 0x044u:
        b->first = v;
        break;
    case 0x046u:
        b->last = v;
        break;
    case 0x048u:
    case 0x04Au:
    case 0x04Cu:
    case 0x04Eu:
    case 0x050u:
    case 0x052u:
    case 0x054u:
    case 0x056u:
        half_of(&b->ptr[k_ptr[(reg - 0x048u) / 4u]], reg, v);
        break;
    case 0x058u:
        amiga_blit_start(b, ((v & 0x3Fu) != 0u) ? v & 0x3Fu : 64u,
                         (v >> 6 != 0u) ? (uint32_t)v >> 6 : 1024u);
        break;
    case 0x05Au: /* the enhanced chips': the minterm alone */
        if (later) {
            b->con0 = (uint16_t)((b->con0 & 0xFF00u) | (v & 0xFFu));
        }
        break;
    case 0x05Cu:
        if (later) {
            a->agnus.blit_height = v & 0x7FFFu;
        }
        break;
    case 0x05Eu:
        if (later) {
            amiga_blit_start(b, ((v & 0x7FFu) != 0u) ? v & 0x7FFu : 2048u,
                             (a->agnus.blit_height != 0u) ? a->agnus.blit_height
                                                          : 32768u);
        }
        break;
    case 0x060u:
    case 0x062u:
    case 0x064u:
    case 0x066u:
        b->mod[k_ptr[(reg - 0x060u) / 2u]] = v & 0xFFFEu;
        break;
    case 0x070u:
        b->dat[AMIGA_BLIT_C] = v;
        break;
    case 0x072u:
        amiga_blit_b(b, v);
        break;
    case 0x074u:
        b->dat[AMIGA_BLIT_A] = v;
        break;
    default:
        break;
    }
}

static void write_dmacon(amiga_t *a, uint16_t v)
{
    agnus_t *const g = &a->agnus;

    g->dmacon = with(g->dmacon, v & 0x87FFu);
    amiga_audio_run(&a->audio, g->at);
    amiga_audio_dma(&a->audio, ((g->dmacon & AMIGA_DMA_ON) != 0u)
                                   ? g->dmacon & AMIGA_DMA_AUD
                                   : 0u);
}

void amiga_reg_write(amiga_t *a, uint32_t reg, uint16_t v)
{
    agnus_t *const g = &a->agnus;

    if (reg >= 0x040u && reg < 0x07Eu) {
        write_blitter(a, reg, v);
        return;
    }
    if (reg >= 0x0A0u && reg < 0x0E0u) {
        amiga_audio_run(&a->audio, g->at);
        amiga_audio_write(&a->audio, (reg - 0x0A0u) / 16u, reg & 0xEu, v);
        return;
    }
    if (reg >= 0x0E0u && reg < 0x100u) {
        half_of(&g->bplpt[(reg - 0x0E0u) / 4u], reg, v);
        return;
    }
    if (reg >= 0x120u && reg < 0x140u) {
        half_of(&g->sprpt[(reg - 0x120u) / 4u], reg, v);
        return;
    }
    switch (reg) {
    case 0x020u:
    case 0x022u:
        half_of(&a->disk.pt, reg, v);
        return;
    case 0x024u:
        amiga_disk_run(a, g->at);
        amiga_disk_length(a, v);
        return;
    case 0x02Au: /* VPOSW: which kind of frame it is */
        g->lof = (v & 0x8000u) != 0u;
        return;
    case 0x02Eu:
        g->danger = (v & 2u) != 0u;
        return;
    case 0x030u:
        a->serdat = v;
        a->tx_waits = true;
        if (!a->tx_busy) {
            begin(a, g->at);
        }
        return;
    case 0x032u:
        a->serper = v;
        return;
    case 0x034u:
        a->potgo = v;
        return;
    case 0x036u:
        amiga_input_joytest(a, v);
        return;
    case 0x07Eu:
        amiga_disk_run(a, g->at);
        a->disk.sync = v;
        return;
    case 0x080u:
    case 0x082u:
    case 0x084u:
    case 0x086u:
        half_of(&g->coplc[(reg - 0x080u) / 4u], reg, v);
        return;
    case 0x088u:
    case 0x08Au:
        agnus_jump(a, (reg - 0x088u) / 2u);
        return;
    case 0x08Eu:
        g->diwstrt = v;
        g->high_counts = false;
        break;
    case 0x090u:
        g->diwstop = v;
        g->high_counts = false;
        break;
    case 0x092u:
        g->ddfstrt = v;
        return;
    case 0x094u:
        g->ddfstop = v;
        return;
    case 0x096u:
        write_dmacon(a, v);
        return;
    case 0x09Au:
        a->intena = with(a->intena, v);
        amiga_interrupts(a);
        return;
    case 0x09Cu:
        /* what was asked for before it is what it answers: the Copper writes
         * when these are where the last line left them */
        amiga_audio_run(&a->audio, g->at);
        mos8520_run(&a->cia[0]);
        mos8520_run(&a->cia[1]);
        a->intreq = with(a->intreq, v);
        amiga_interrupts(a);
        return;
    case 0x09Eu:
        amiga_disk_run(a, g->at);
        amiga_audio_run(&a->audio, g->at);
        a->adkcon = with(a->adkcon, v);
        a->audio.attached = (uint8_t)a->adkcon;
        return;
    case 0x100u:
        g->bplcon0 = v;
        break;
    case 0x108u:
    case 0x10Au:
        g->bplmod[(reg - 0x108u) / 2u] = (int16_t)(v & 0xFFFEu);
        return;
    case 0x1DCu: /* BEAMCON0: 50 or 60 Hz, of it */
        if (a->chips != AMIGA_OCS) {
            a->pal = (v & 0x20u) != 0u;
            g->alike = (v & 0x800u) != 0u;
        }
        return;
    case 0x1E4u:
        if (a->chips != AMIGA_OCS) {
            g->diwhigh = v;
            g->high_counts = true;
        }
        break;
    case 0x1FCu:
        if (a->chips == AMIGA_AGA) {
            g->fmode = v;
        }
        break;
    default:
        if (reg >= 0x140u && reg < 0x180u && (reg & 4u) == 0u) {
            /* where a sprite is: Agnus wants to know too */
            if ((reg & 2u) == 0u) {
                g->spr[(reg - 0x140u) / 8u].pos = v;
            } else {
                g->spr[(reg - 0x140u) / 8u].ctl = v;
            }
        }
        break;
    }
    amiga_denise_write(&a->denise, g->h, reg, v);
}

/* As the pin RESET leaves them. */
void amiga_regs_reset(amiga_t *a)
{
    a->intreq = 0u;
    a->intena = 0u;
    a->adkcon = 0u;
    a->potgo = 0u;
    a->tx_waits = false;
    a->tx_busy = false;
    a->serdatr = 0u;
    a->rx_at = 0u;
    a->audio.attached = 0u;
    amiga_interrupts(a);
}
