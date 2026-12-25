/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tt_dma.c - the DMA channel the TT has two of, for SCSI and for the SCC:
 * an address, a count, and a long word that bytes are gathered in.
 *
 * It writes the memory a long word at a time. One that starts in the middle
 * of a long word is written so from there; one that ends in the middle
 * leaves its last bytes in the residue registers, where the program finds
 * them and puts them in place itself (II.6.1 of the manual).
 */

#include "tt.h"

/* Offsets in the channel's registers; each byte is the odd one of a word. */
enum { AT = 0x00, LEFT = 0x08, RESIDUE = 0x10, CONTROL = 0x14 };

enum {
    CTRL_OUT = 0x01,
    CTRL_ON = 0x02,
    CTRL_ZERO = 0x40,
    CTRL_ERROR = 0x80,
};

uint8_t *tt_memory(tt_t *t, uint32_t a)
{
    if (a >= 0xFF000000u) {
        a &= 0xFFFFFFu;
    }
    if (a < t->s->ram_size) {
        return t->s->ram + a;
    }
    return (a - TT_FAST_BASE < t->fast_size) ? t->fast + (a - TT_FAST_BASE) : NULL;
}

void tt_dma_reset(tt_dma_t *d)
{
    d->at = 0u;
    d->left = 0u;
    d->residue = 0u;
    d->lanes = 0u;
    d->out = false;
    d->on = false;
    d->zero = false;
    d->error = false;
}

static void count(tt_dma_t *d)
{
    d->at++;
    d->left--;
    if (d->left == 0u) {
        d->zero = true;
        d->on = false;
    }
}

static void failed(tt_dma_t *d)
{
    d->error = true;
    d->on = false;
}

/* The bytes gathered, of the long word that has just been filled. */
static bool store(tt_t *t, const tt_dma_t *d)
{
    const uint32_t a = d->at & ~3u;
    uint8_t *const p = tt_memory(t, a);

    if (p == NULL) {
        return false;
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        if (((d->lanes >> i) & 1u) != 0u) {
            p[i] = (uint8_t)(d->residue >> (24u - 8u * i));
        }
    }
#if EMU_HAVE_JIT
    m68k_code_wrote(t->s->cpu, a, 4u);
#endif
    return true;
}

void tt_dma_in(tt_t *t, tt_dma_t *d, uint8_t v)
{
    const uint32_t lane = d->at & 3u;
    const uint32_t shift = 24u - 8u * lane;

    d->residue = (d->residue & ~(0xFFu << shift)) | ((uint32_t)v << shift);
    d->lanes |= (uint8_t)(1u << lane);
    if (lane == 3u) {
        if (!store(t, d)) {
            failed(d);
            return;
        }
        d->lanes = 0u;
    }
    count(d);
}

bool tt_dma_out(tt_t *t, tt_dma_t *d, uint8_t *v)
{
    const uint8_t *const p = tt_memory(t, d->at);

    if (p == NULL) {
        failed(d);
        return false;
    }
    *v = *p;
    count(d);
    return true;
}

/* ------------------------------------------------------------------ */
/* Its registers                                                       */
/* ------------------------------------------------------------------ */

static uint8_t byte_of(uint32_t v, uint32_t i)
{
    return (uint8_t)(v >> (24u - 8u * i));
}

static uint32_t with_byte(uint32_t v, uint32_t i, uint8_t b)
{
    const uint32_t shift = 24u - 8u * i;

    return (v & ~(0xFFu << shift)) | ((uint32_t)b << shift);
}

bool tt_dma_read(tt_dma_t *d, uint32_t off, uint32_t size, uint32_t *out)
{
    uint8_t v = 0xFFu;

    if (off >= CONTROL + 2u) {
        return false;
    }
    if (off >= RESIDUE && off < CONTROL) {
        const uint32_t i = off - RESIDUE;

        *out = byte_of(d->residue, i);
        if (size == 2u) {
            *out = (*out << 8) | byte_of(d->residue, i + 1u);
        }
        return true;
    }
    if (size == 2u || (off & 1u) != 0u) {
        const uint32_t reg = off & ~1u;

        if (reg < LEFT) {
            v = byte_of(d->at, reg / 2u);
        } else if (reg < RESIDUE) {
            v = byte_of(d->left, (reg - LEFT) / 2u);
        } else { /* what it says of the transfer, it says once */
            v = (uint8_t)((d->out ? CTRL_OUT : 0u) | (d->on ? CTRL_ON : 0u) |
                          (d->zero ? CTRL_ZERO : 0u) |
                          (d->error ? CTRL_ERROR : 0u));
            d->zero = false;
            d->error = false;
        }
    }
    *out = (size == 2u) ? 0xFF00u | v : v;
    return true;
}

bool tt_dma_write(tt_dma_t *d, uint32_t off, uint32_t size, uint32_t v)
{
    const uint32_t reg = off & ~1u;

    if (off >= CONTROL + 2u) {
        return false;
    }
    if (size == 1u && (off & 1u) == 0u) {
        return true;
    }
    if (reg < LEFT) {
        d->at = with_byte(d->at, reg / 2u, (uint8_t)v);
        d->lanes = 0u;
    } else if (reg < RESIDUE) {
        d->left = with_byte(d->left, (reg - LEFT) / 2u, (uint8_t)v);
    } else if (reg == CONTROL) {
        d->out = (v & CTRL_OUT) != 0u;
        d->on = (v & CTRL_ON) != 0u;
    }
    return true;
}
