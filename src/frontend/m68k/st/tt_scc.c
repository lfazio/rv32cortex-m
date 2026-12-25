/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tt_scc.c - the TT's Z85C30, its two serial ports and the DMA channel
 * that the first of them has.
 *
 * Port B is what TOS calls the second modem, and the machine's console can
 * be on it (option port=modem2). Nothing is plugged into port A, whether
 * the sound chip's port sends it to its own connector or to the LAN's.
 */

#include "tt.h"

#define RTXCA_HZ 3672000u
#define RTXCB_HZ 2457600u
#define TIMER_C 2u

static uint64_t scc_clock(void *ctx)
{
    const tt_t *const t = ctx;

    return st_now(t->s);
}

/* The channel moves what port A asks it to: a character or three, and not
 * from in here again. */
static void dma(tt_t *t)
{
    tt_dma_t *const d = &t->scc_dma;
    const z85c30_request_t way = d->out ? Z85C30_SEND : Z85C30_RECEIVE;

    if (t->scc_busy) {
        return;
    }
    t->scc_busy = true;
    while (d->on && z85c30_request(&t->scc, Z85C30_A) == way) {
        uint8_t v;

        if (!d->out) {
            tt_dma_in(t, d, z85c30_read(&t->scc, Z85C30_A, true));
        } else if (tt_dma_out(t, d, &v)) {
            z85c30_write(&t->scc, Z85C30_A, true, v);
        }
    }
    t->scc_busy = false;
    mc68901_set_input(&t->mfp, TT_LINE_SCC_DMA, !d->zero && !d->error);
}

static void scc_moved(void *ctx)
{
    tt_t *const t = ctx;

    dma(t);
    tt_scc_asks(t, z85c30_irq(&t->scc));
    tt_at(t, TT_EV_SCC, z85c30_next(&t->scc));
}

static void scc_tx(void *ctx, uint32_t ch, uint8_t byte)
{
    const tt_t *const t = ctx;
    const st_t *const s = t->s;

    if (ch == Z85C30_B && t->modem2 && s->io.serial_tx != NULL) {
        s->io.serial_tx(s->io.serial_ctx, byte);
    }
}

void tt_scc_init(tt_t *t)
{
    z85c30_t *const z = &t->scc;

    z->clock = scc_clock;
    z->moved = scc_moved;
    z->tx = scc_tx;
    z->ctx = t;
    z->pclk_hz = ST_HZ;
    z->rtxc_hz[Z85C30_A] = RTXCA_HZ;
    z->rtxc_hz[Z85C30_B] = RTXCB_HZ;
    z->trxc_hz[Z85C30_A] = 0u;
    z->trxc_hz[Z85C30_B] = 0u;
    t->scc_busy = false;
    tt_dma_reset(&t->scc_dma);
    z85c30_init(z);
    if (t->modem2) {
        z85c30_set_pin(z, Z85C30_B, Z85C30_CTS | Z85C30_DCD, true);
    }
}

void tt_scc_reset(tt_t *t)
{
    tt_dma_reset(&t->scc_dma);
    z85c30_reset(&t->scc);
    scc_moved(t);
}

void tt_scc_event(tt_t *t)
{
    z85c30_run(&t->scc);
    scc_moved(t);
}

/* Port B's second clock is what the TT's MFP makes of its timer C, whose
 * output turns over at each time-out. */
void tt_scc_clock(tt_t *t)
{
    static const uint8_t k_prescale[8] = {0u, 4u, 10u, 16u, 50u, 64u, 100u, 200u};
    const mc68901_timer_t *const c = &t->mfp.t[TIMER_C];
    const uint32_t by = k_prescale[c->mode & 7u] * ((c->data != 0u) ? c->data : 256u);

    z85c30_set_trxc(&t->scc, Z85C30_B, (by != 0u) ? ST_MFP_HZ / (2u * by) : 0u);
}

bool tt_scc_read(tt_t *t, uint32_t off, uint32_t size, uint32_t *out)
{
    if (off < 0x80u) {
        const bool ok = tt_dma_read(&t->scc_dma, off, size, out);

        scc_moved(t);
        return ok;
    }
    if (off >= 0x88u) {
        return false;
    }
    *out = 0xFFu;
    if (size == 2u || (off & 1u) != 0u) {
        *out = z85c30_read(&t->scc, (off >> 2) & 1u, (off & 2u) != 0u);
    }
    if (size == 2u) {
        *out |= 0xFF00u;
    }
    return true;
}

bool tt_scc_write(tt_t *t, uint32_t off, uint32_t size, uint32_t v)
{
    if (off < 0x80u) {
        const bool ok = tt_dma_write(&t->scc_dma, off, size, v);

        scc_moved(t);
        return ok;
    }
    if (off >= 0x88u) {
        return false;
    }
    if (size == 2u || (off & 1u) != 0u) {
        z85c30_write(&t->scc, (off >> 2) & 1u, (off & 2u) != 0u, (uint8_t)v);
    }
    return true;
}
