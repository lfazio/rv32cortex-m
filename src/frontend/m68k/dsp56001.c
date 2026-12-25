/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The DSP56001. See dsp56001.h.
 *
 * Section and table numbers are the user's manual's. An instruction reads
 * all it needs, computes, and then writes: the moves beside an operation
 * take the registers as they were before it.
 */
#include "m68k/dsp56001.h"

#include <stddef.h>
#include <string.h>

#define M24 0xFFFFFFu
#define M56 0xFFFFFFFFFFFFFFull

/* Interrupts that nothing masks, by the order they are taken in. */
enum {
    TRAP_ILLEGAL = 1u << 0,
    TRAP_STACK = 1u << 1,
    TRAP_TRACE = 1u << 2,
    TRAP_SWI = 1u << 3
};

enum { MODE_EXTERNAL = 3u, OMR_DE = 1u << 2, OMR_BITS = 0xC7u };

/* The host port's registers. */
enum {
    ICR_RREQ = 1u << 0,
    ICR_TREQ = 1u << 1,
    ICR_HF0 = 1u << 3,
    ICR_HM = 3u << 5,
    ICR_INIT = 1u << 7,
    CVR_HC = 1u << 7,
    HCR_HRIE = 1u << 0,
    HCR_HTIE = 1u << 1,
    HCR_HCIE = 1u << 2,
    HCR_HF = 3u << 3
};

/* The serial port's. */
enum {
    CRB_MOD = 1u << 11,
    CRB_TE = 1u << 12,
    CRB_RE = 1u << 13,
    CRB_TIE = 1u << 14,
    CRB_RIE = 1u << 15,
    ST_TFS = 1u << 2,
    ST_RFS = 1u << 3,
    ST_TUE = 1u << 4,
    ST_ROE = 1u << 5,
    ST_TDE = 1u << 6,
    ST_RDF = 1u << 7,
    PCC_SRD = 1u << 7,
    PCC_STD = 1u << 8,
    PCC_SSI = 0x1F8u
};

static int64_t sext56(int64_t v)
{
    return (int64_t)((uint64_t)v << 8) >> 8;
}

static int64_t sext24(uint32_t v)
{
    return (int32_t)(v << 8) >> 8;
}

/* ------------------------------------------------------------------ */
/* The tables on the chip: the data sheet's appendices C and D         */
/* ------------------------------------------------------------------ */

/* A quarter of a sine, its end being one, which no word can hold. */
static const uint32_t k_sine[65] = {
    0x000000u, 0x03242Bu, 0x0647D9u, 0x096A90u, 0x0C8BD3u, 0x0FAB27u, 0x12C810u,
    0x15E214u, 0x18F8B8u, 0x1C0B82u, 0x1F19F9u, 0x2223A5u, 0x25280Cu, 0x2826B9u,
    0x2B1F35u, 0x2E110Au, 0x30FBC5u, 0x33DEF3u, 0x36BA20u, 0x398CDDu, 0x3C56BAu,
    0x3F174Au, 0x41CE1Eu, 0x447ACDu, 0x471CEDu, 0x49B415u, 0x4C3FE0u, 0x4EBFE9u,
    0x5133CDu, 0x539B2Bu, 0x55F5A5u, 0x5842DDu, 0x5A827Au, 0x5CB421u, 0x5ED77Du,
    0x60EC38u, 0x62F202u, 0x64E889u, 0x66CF81u, 0x68A69Fu, 0x6A6D99u, 0x6C2429u,
    0x6DCA0Du, 0x6F5F03u, 0x70E2CCu, 0x72552Du, 0x73B5ECu, 0x7504D3u, 0x7641AFu,
    0x776C4Fu, 0x788484u, 0x798A24u, 0x7A7D05u, 0x7B5D04u, 0x7C29FCu, 0x7CE3CFu,
    0x7D8A5Fu, 0x7E1D94u, 0x7E9D56u, 0x7F0992u, 0x7F6237u, 0x7FA737u, 0x7FD888u,
    0x7FF622u, 0x800000u};

static uint32_t rom_y(uint32_t i)
{
    const uint32_t part = i & 0x7Fu;
    const uint32_t v = k_sine[(part <= 64u) ? part : 128u - part];

    if (i >= 128u) {
        return (0u - v) & M24;
    }
    return (v == 0x800000u) ? 0x7FFFFFu : v;
}

/* The positive halves of the two laws, straightened out: 128 words of
 * mu-law, 14 bits at the top, and 128 of A-law, 13 bits. */
static uint32_t rom_x(uint32_t i)
{
    const uint32_t code = (i < 128u) ? ~i & 0x7Fu : (i & 0x7Fu) ^ 0x55u;
    const uint32_t part = code >> 4;
    const uint32_t step = 2u * (code & 15u);

    if (i < 128u) {
        return (((step + 33u) << part) - 33u) << 10;
    }
    return ((part == 0u) ? step + 1u : (step + 33u) << (part - 1u)) << 11;
}

/* ------------------------------------------------------------------ */
/* The host port: section 10.2                                         */
/* ------------------------------------------------------------------ */

static void host_moved(dsp56001_t *d)
{
    bool on;

    if (!d->txde && !d->hrdf) {
        d->hrx = d->tx;
        d->hrdf = true;
        d->txde = true;
    }
    if (!d->htde && !d->rxdf) {
        d->rx = d->htx;
        d->rxdf = true;
        d->htde = true;
    }
    on = ((d->icr & ICR_RREQ) != 0u && d->rxdf) ||
         ((d->icr & ICR_TREQ) != 0u && d->txde);
    if (on != d->hreq_is) {
        d->hreq_is = on;
        if (d->hreq != NULL) {
            d->hreq(d->ctx, on);
        }
    }
    d->look = true;
}

/* Table 10-5: what all four kinds of reset do. */
static void host_reset(dsp56001_t *d)
{
    d->icr = 0u;
    d->cvr = 0x12u;
    d->txde = true;
    d->rxdf = false;
    d->htde = true;
    d->hrdf = false;
    host_moved(d);
}

static uint8_t host_status(const dsp56001_t *d)
{
    return (uint8_t)((d->hrdf ? 1u : 0u) | (d->htde ? 2u : 0u) |
                     (((d->cvr & CVR_HC) != 0u) ? 4u : 0u) | (d->icr & 0x18u) |
                     (((d->icr & ICR_HM) != 0u) ? 0x80u : 0u));
}

uint8_t dsp56001_host_read(dsp56001_t *d, uint32_t reg)
{
    uint8_t v = 0u;

    switch (reg) {
    case DSP56001_ICR:
        return d->icr;
    case DSP56001_CVR:
        return d->cvr;
    case DSP56001_ISR:
        return (uint8_t)((d->rxdf ? 1u : 0u) | (d->txde ? 2u : 0u) |
                         ((d->txde && !d->hrdf) ? 4u : 0u) | (d->hcr & HCR_HF) |
                         (((d->icr & ICR_HM) != 0u) ? 0x40u : 0u) |
                         (d->hreq_is ? 0x80u : 0u));
    case DSP56001_IVR:
        return d->ivr;
    case DSP56001_RXH:
        return (uint8_t)(d->rx >> 16);
    case DSP56001_RXM:
        return (uint8_t)(d->rx >> 8);
    case DSP56001_RXL:
        v = (uint8_t)d->rx;
        d->rxdf = false;
        host_moved(d);
        return v;
    default:
        return 0u;
    }
}

void dsp56001_host_write(dsp56001_t *d, uint32_t reg, uint8_t v)
{
    if ((d->pbc & 1u) == 0u) { /* the pins are port B's */
        return;
    }
    switch (reg) {
    case DSP56001_ICR:
        d->icr = v & 0x7Bu;
        if ((v & ICR_INIT) != 0u) { /* table 10-5's, and it clears itself */
            if ((v & ICR_TREQ) != 0u) {
                d->txde = true;
                d->hrdf = false;
            }
            if ((v & ICR_RREQ) != 0u) {
                d->rxdf = false;
                d->htde = true;
            }
        }
        break;
    case DSP56001_CVR:
        d->cvr = v & 0x9Fu;
        break;
    case DSP56001_IVR:
        d->ivr = v;
        break;
    case DSP56001_RXH:
        d->tx = (d->tx & 0x00FFFFu) | (uint32_t)v << 16;
        return;
    case DSP56001_RXM:
        d->tx = (d->tx & 0xFF00FFu) | (uint32_t)v << 8;
        return;
    case DSP56001_RXL:
        d->tx = (d->tx & 0xFFFF00u) | v;
        d->txde = false;
        break;
    default:
        return;
    }
    host_moved(d);
}

/* ------------------------------------------------------------------ */
/* The synchronous serial port: section 11.3                           */
/* ------------------------------------------------------------------ */

static void ssi_reset(dsp56001_t *d)
{
    d->ssisr = ST_TDE;
    d->tue_seen = d->roe_seen = false;
    d->tx_on = d->rx_on = d->tx_skip = false;
    d->look = true;
}

static uint32_t ssi_word(const dsp56001_t *d, uint32_t v)
{
    static const uint32_t k_kept[4] = {0xFF0000u, 0xFFF000u, 0xFFFF00u, 0xFFFFFFu};

    return v & k_kept[(d->cra >> 13) & 3u];
}

/* A frame is one word, or in network mode as many as DC4-DC0 say and one.
 * What is on the line between those and the next frame's sync is not this
 * port's. */
static bool in_frame(const dsp56001_t *d, uint8_t *slot, bool first)
{
    if (first) {
        *slot = 0u;
        return true;
    }
    if ((d->crb & CRB_MOD) == 0u || *slot >= ((d->cra >> 8) & 31u)) {
        return false;
    }
    (*slot)++;
    return true;
}

void dsp56001_ssi_receive(dsp56001_t *d, uint32_t word, bool first)
{
    if ((d->pcc & PCC_SRD) == 0u || !in_frame(d, &d->rx_slot, first)) {
        return;
    }
    if (first) {
        d->rx_on = (d->crb & CRB_RE) != 0u;
    }
    if (d->rx_on) {
        d->ssisr = (uint8_t)((d->ssisr & ~ST_RFS) | (first ? ST_RFS : 0u));
        if ((d->ssisr & ST_RDF) != 0u) {
            d->ssisr |= ST_ROE; /* and this one is lost */
        } else {
            d->ssi_rx = ssi_word(d, word);
            d->ssisr |= ST_RDF;
        }
        d->look = true;
    }
    d->rx_on = d->rx_on && (d->crb & CRB_RE) != 0u;
}

bool dsp56001_ssi_send(dsp56001_t *d, uint32_t *word, bool first)
{
    bool sent = false;

    if ((d->pcc & PCC_SSI) == 0u || !in_frame(d, &d->tx_slot, first)) {
        return false;
    }
    d->ssisr = (uint8_t)((d->ssisr & ~ST_TFS) | (first ? ST_TFS : 0u));
    d->tx_on = (first || d->tx_on) && (d->crb & CRB_TE) != 0u;
    if (d->tx_on) {
        sent = !d->tx_skip && (d->pcc & PCC_STD) != 0u;
        *word = ssi_word(d, d->ssi_tx);
        if ((d->ssisr & ST_TDE) != 0u) {
            d->ssisr |= ST_TUE; /* the same again */
        }
        d->ssisr |= ST_TDE;
        d->tx_skip = false;
        d->look = true;
    }
    return sent;
}

static void ssi_written(dsp56001_t *d)
{
    d->ssisr &= (uint8_t)~(ST_TDE | (d->tue_seen ? ST_TUE : 0u));
    d->tue_seen = false;
    d->look = true;
}

/* ------------------------------------------------------------------ */
/* The peripherals, from X:$FFC0: figure 3-9                           */
/* ------------------------------------------------------------------ */

static uint32_t io_read(dsp56001_t *d, uint32_t a)
{
    uint32_t v;

    switch (a) {
    case 0xFFE0u:
        return d->pbc;
    case 0xFFE1u:
        return d->pcc;
    case 0xFFE2u:
        return d->pbddr;
    case 0xFFE3u:
        return d->pcddr;
    case 0xFFE4u:
        return d->pbd & d->pbddr;
    case 0xFFE5u: /* an input's pin, an output's latch */
        return ((d->pcd & d->pcddr) | (d->pc_pins & ~d->pcddr)) & 0x1FFu;
    case 0xFFE8u:
        return d->hcr;
    case 0xFFE9u:
        return host_status(d);
    case 0xFFEBu:
        v = d->hrx;
        d->hrdf = false;
        host_moved(d);
        return v;
    case 0xFFECu:
        return d->cra;
    case 0xFFEDu:
        return d->crb;
    case 0xFFEEu:
        d->tue_seen = (d->ssisr & ST_TUE) != 0u;
        d->roe_seen = (d->ssisr & ST_ROE) != 0u;
        return d->ssisr;
    case 0xFFEFu:
        d->ssisr &= (uint8_t)~(ST_RDF | (d->roe_seen ? ST_ROE : 0u));
        d->roe_seen = false;
        return d->ssi_rx;
    case 0xFFF0u:
        return d->scr;
    case 0xFFF1u: /* all gone out, and nothing came */
        return 3u;
    case 0xFFF2u:
        return d->sccr;
    case 0xFFFEu:
        return d->bcr;
    case 0xFFFFu:
        return d->ipr;
    default:
        return 0u;
    }
}

static void io_write(dsp56001_t *d, uint32_t a, uint32_t v)
{
    switch (a) {
    case 0xFFE0u:
        if ((v & 1u) == 0u) {
            host_reset(d);
        }
        d->pbc = v & 1u;
        break;
    case 0xFFE1u:
        d->pcc = v & 0x1FFu;
        if ((v & PCC_SSI) == 0u) {
            ssi_reset(d);
        }
        break;
    case 0xFFE2u:
        d->pbddr = v & 0x7FFFu;
        break;
    case 0xFFE3u:
        d->pcddr = v & 0x1FFu;
        break;
    case 0xFFE4u:
        d->pbd = v & 0x7FFFu;
        break;
    case 0xFFE5u:
        d->pcd = v & 0x1FFu;
        break;
    case 0xFFE8u:
        d->hcr = v & 0x1Fu;
        d->look = true;
        break;
    case 0xFFEBu:
        d->htx = v;
        d->htde = false;
        host_moved(d);
        break;
    case 0xFFECu:
        d->cra = (uint16_t)v;
        break;
    case 0xFFEDu:
        d->crb = (uint16_t)v;
        d->look = true;
        break;
    case 0xFFEEu:
        d->tx_skip = true;
        ssi_written(d);
        break;
    case 0xFFEFu:
        d->ssi_tx = v;
        d->tx_skip = false;
        ssi_written(d);
        break;
    case 0xFFF0u:
        d->scr = (uint16_t)v;
        break;
    case 0xFFF2u:
        d->sccr = (uint16_t)v;
        break;
    case 0xFFFEu:
        d->bcr = (uint16_t)v;
        break;
    case 0xFFFFu:
        d->ipr = v & 0xFC3Fu;
        d->look = true;
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Memory: section 3.3                                                 */
/* ------------------------------------------------------------------ */

/* The word on the chip, or NULL. */
static uint32_t *inside(dsp56001_t *d, uint32_t space, uint32_t a)
{
    if (space == DSP56001_P) {
        return (a < 512u && (d->omr & 3u) != MODE_EXTERNAL) ? &d->p[a] : NULL;
    }
    return (a >= 256u) ? NULL : (space == DSP56001_X) ? &d->x[a] : &d->y[a];
}

static uint32_t *outside(dsp56001_t *d, uint32_t space, uint32_t a)
{
    static const uint8_t k_field[DSP56001_SPACES] = {12u, 8u, 4u};
    const uint32_t field =
        (space == DSP56001_Y && a >= 0xFFC0u) ? 0u : k_field[space];

    d->bus++;
    d->waits += (d->bcr >> field) & 15u;
    return (d->outside[space] == NULL)
               ? NULL
               : &d->outside[space][a & d->outside_mask[space]];
}

static bool in_rom(const dsp56001_t *d, uint32_t space, uint32_t a)
{
    return space != DSP56001_P && a >= 256u && a < 512u && (d->omr & OMR_DE) != 0u;
}

static uint32_t rd(dsp56001_t *d, uint32_t space, uint32_t a)
{
    const uint32_t *p = inside(d, space, a);

    if (p == NULL) {
        if (in_rom(d, space, a)) {
            return (space == DSP56001_X) ? rom_x(a - 256u) : rom_y(a - 256u);
        }
        if (space == DSP56001_X && a >= 0xFFC0u) {
            return io_read(d, a);
        }
        p = outside(d, space, a);
    }
    return (p == NULL) ? 0u : *p;
}

static void wr(dsp56001_t *d, uint32_t space, uint32_t a, uint32_t v)
{
    uint32_t *p = inside(d, space, a);

    if (p == NULL) {
        if (in_rom(d, space, a)) {
            return;
        }
        if (space == DSP56001_X && a >= 0xFFC0u) {
            io_write(d, a, v);
            return;
        }
        p = outside(d, space, a);
    }
    if (p != NULL) {
        *p = v & M24;
    }
}

static uint32_t fetch(dsp56001_t *d)
{
    const uint32_t a = d->pc++;

    return (a < 512u && (d->omr & 3u) != MODE_EXTERNAL) ? d->p[a]
                                                        : rd(d, DSP56001_P, a);
}

/* A jump, taken or not, has fetched the word behind it for nothing: tables
 * A-11 and A-12. */
static void refill(dsp56001_t *d)
{
    if (d->pc >= 512u || (d->omr & 3u) == MODE_EXTERNAL) {
        (void)outside(d, DSP56001_P, d->pc);
    }
}

/* ------------------------------------------------------------------ */
/* The program controller's registers: section 6                       */
/* ------------------------------------------------------------------ */

/* 6.4.4: four bits that count, and two flags that stay once set. */
static void sp_move(dsp56001_t *d, uint32_t by)
{
    const uint32_t was = d->sp;

    if ((was & 0x10u) != 0u) {
        d->sp = (uint8_t)((was & 0x30u) | ((was + by) & 15u));
    } else {
        d->sp = (was + by) & 0x3Fu;
        if ((d->sp & 0x10u) != 0u) {
            d->traps |= TRAP_STACK;
            d->look = true;
        }
    }
}

static void push(dsp56001_t *d, uint32_t high, uint32_t low)
{
    sp_move(d, 1u);
    d->ssh[d->sp & 15u] = (uint16_t)high;
    d->ssl[d->sp & 15u] = (uint16_t)low;
}

static void set_sr(dsp56001_t *d, uint32_t v)
{
    d->sr = v & DSP56001_SR_BITS;
    d->look = true;
}

static void set_omr(dsp56001_t *d, uint32_t v)
{
    if ((v & 3u) == 1u && (d->omr & 3u) != 1u) {
        d->state = DSP56001_BOOTING;
        d->boot_at = 0u;
        d->r[0] = 0u;
        d->r[1] = 0xC000u; /* where another machine has it in a ROM */
        d->r[2] = 0xFFE9u;
        d->pbc = 1u;
    }
    d->omr = v & OMR_BITS;
}

/* ------------------------------------------------------------------ */
/* Registers by their codes: table A-21                                */
/* ------------------------------------------------------------------ */

/* Which bit is the sign's place: 47, or one more or less as the scaling
 * mode says. Its fourth value is reserved, and is none here. */
static uint32_t top_bit(const dsp56001_t *d)
{
    static const uint8_t k_top[4] = {47u, 48u, 46u, 47u};

    return k_top[(d->sr >> 10) & 3u];
}

/* Through the shifter and the limiter: 48 bits. */
static uint64_t limited(dsp56001_t *d, uint32_t which)
{
    const int64_t v = d->acc[which];
    const uint32_t top = top_bit(d);
    const int64_t beyond = v >> top;

    if (beyond != 0 && beyond != -1) {
        d->sr |= DSP56001_SR_L;
        return (v < 0) ? 0x800000000000ull : 0x7FFFFFFFFFFFull;
    }
    return (((top == 46u) ? (uint64_t)v << 1 : (uint64_t)(v >> (top - 47u)))) &
           0xFFFFFFFFFFFFull;
}

static uint32_t reg_read(dsp56001_t *d, uint32_t code)
{
    const uint32_t i = code & 7u;
    uint32_t v;

    switch (code >> 3) {
    case 0u:
        return (i >= 4u) ? d->in[i - 4u] : 0u;
    case 1u:
        switch (i) {
        case 0u:
        case 1u:
            return (uint32_t)d->acc[i] & M24;
        case 2u:
        case 3u:
            return (uint32_t)(d->acc[i & 1u] >> 48) & M24;
        case 4u:
        case 5u:
            return (uint32_t)(d->acc[i & 1u] >> 24) & M24;
        default:
            return (uint32_t)(limited(d, i & 1u) >> 24);
        }
    case 2u:
        return d->r[i];
    case 3u:
        return d->n[i];
    case 4u:
        return d->m[i];
    case 7u:
        switch (code) {
        case DSP56001_SR:
            return d->sr;
        case DSP56001_OMR:
            return d->omr;
        case DSP56001_SP:
            return d->sp;
        case DSP56001_SSH:
            v = d->ssh[d->sp & 15u];
            sp_move(d, ~0u);
            return v;
        case DSP56001_SSL:
            return d->ssl[d->sp & 15u];
        case DSP56001_LA:
            return d->la;
        case DSP56001_LC:
            return d->lc;
        default:
            return 0u;
        }
    default:
        return 0u;
    }
}

static void address_reg(dsp56001_t *d, uint32_t code, uint16_t *reg, uint32_t v)
{
    d->fresh = (uint8_t)code;
    d->fresh_was = *reg;
    *reg = (uint16_t)v;
}

static void reg_write(dsp56001_t *d, uint32_t code, uint32_t v)
{
    const uint32_t i = code & 7u;
    int64_t *const acc = &d->acc[i & 1u];

    v &= M24;
    switch (code >> 3) {
    case 0u:
        if (i >= 4u) {
            d->in[i - 4u] = v;
        }
        break;
    case 1u:
        switch (i) {
        case 0u:
        case 1u:
            *acc = (*acc & ~(int64_t)M24) | v;
            break;
        case 2u:
        case 3u:
            *acc = sext56((*acc & 0xFFFFFFFFFFFFll) | (int64_t)(v & 0xFFu) << 48);
            break;
        case 4u:
        case 5u:
            *acc = (*acc & ~((int64_t)M24 << 24)) | (int64_t)v << 24;
            break;
        default:
            *acc = sext24(v) * (1 << 24);
            break;
        }
        break;
    case 2u:
        address_reg(d, code, &d->r[i], v);
        break;
    case 3u:
        address_reg(d, code, &d->n[i], v);
        break;
    case 4u:
        address_reg(d, code, &d->m[i], v);
        break;
    case 7u:
        switch (code) {
        case DSP56001_SR:
            set_sr(d, v);
            break;
        case DSP56001_OMR:
            set_omr(d, v);
            break;
        case DSP56001_SP:
            d->sp = v & 0x3Fu;
            break;
        case DSP56001_SSH:
            sp_move(d, 1u);
            d->ssh[d->sp & 15u] = (uint16_t)v;
            break;
        case DSP56001_SSL:
            d->ssl[d->sp & 15u] = (uint16_t)v;
            break;
        case DSP56001_LA:
            d->la = (uint16_t)v;
            break;
        case DSP56001_LC:
            d->lc = (uint16_t)v;
            break;
        default:
            break;
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Addresses: section 5                                                */
/* ------------------------------------------------------------------ */

static uint32_t reversed(uint32_t v)
{
    uint32_t out = 0u;

    for (uint32_t i = 0u; i < 16u; i++) {
        out |= ((v >> i) & 1u) << (15u - i);
    }
    return out;
}

/* 5.3.2: `r` moved by `by`, a signed 16 bits, under a modifier. */
static uint16_t moved(uint32_t r, uint32_t by, uint32_t m)
{
    if (m >= 0x8000u) { /* FFFF; the others are reserved */
        return (uint16_t)(r + by);
    }
    if (m == 0u) {
        return (uint16_t)reversed(reversed(r) + reversed(by));
    }
    uint32_t mask = m;

    mask |= mask >> 1;
    mask |= mask >> 2;
    mask |= mask >> 4;
    mask |= mask >> 8;
    if (by != 0u && (by & mask) == 0u) { /* whole blocks */
        return (uint16_t)(r + by);
    }
    int32_t in = (int32_t)(r & mask) + (int16_t)by;

    if (in > (int32_t)m) {
        in -= (int32_t)m + 1;
    } else if (in < 0) {
        in += (int32_t)m + 1;
    }
    return (uint16_t)((r & ~mask) + (uint32_t)in);
}

/* As the address unit has it: a move's write is not there yet for the
 * instruction behind it. */
static uint32_t agu(const dsp56001_t *d, uint32_t code, uint32_t is)
{
    return (d->late == code) ? d->late_was : is;
}

static uint16_t moved_back(uint32_t r, uint32_t by, uint32_t m)
{
    return (m == 0u) ? (uint16_t)reversed(reversed(r) - reversed(by))
                     : moved(r, 0u - by, m);
}

/* Table A-26, without its two in the instruction's second word. */
static uint32_t ea(dsp56001_t *d, uint32_t mode, uint32_t i)
{
    const uint32_t r = agu(d, DSP56001_R0 + i, d->r[i]);
    const uint32_t m = agu(d, DSP56001_M0 + i, d->m[i]);
    const uint32_t n = agu(d, DSP56001_N0 + i, d->n[i]);

    switch (mode) {
    case 0u:
        d->r[i] = moved_back(r, n, m);
        return r;
    case 1u:
        d->r[i] = moved(r, n, m);
        return r;
    case 2u:
        d->r[i] = moved_back(r, 1u, m);
        return r;
    case 3u:
        d->r[i] = moved(r, 1u, m);
        return r;
    case 5u:
        return moved(r, n, m);
    case 7u:
        d->r[i] = moved_back(r, 1u, m);
        return d->r[i];
    default:
        return r;
    }
}

/* What a mode costs: table A-9's "additional clocks". */
static uint32_t ea_cost(uint32_t mode)
{
    return (mode >= 5u) ? 2u : 0u;
}

/* ------------------------------------------------------------------ */
/* The data ALU: A.4 for the flags, tables A-27 to A-31                */
/* ------------------------------------------------------------------ */

/* E, U, N, Z and V of a result, and L with V. */
static void flags(dsp56001_t *d, int64_t r, bool v)
{
    const uint32_t top = top_bit(d);
    const int64_t beyond = r >> top;
    uint32_t f = d->sr & ~(uint32_t)(DSP56001_SR_E | DSP56001_SR_U | DSP56001_SR_N |
                                     DSP56001_SR_Z | DSP56001_SR_V);

    if (beyond != 0 && beyond != -1) {
        f |= DSP56001_SR_E;
    }
    if (((beyond ^ (r >> (top - 1u))) & 1) == 0) {
        f |= DSP56001_SR_U;
    }
    f |= (r < 0) ? DSP56001_SR_N : (r == 0) ? DSP56001_SR_Z : 0u;
    f |= v ? DSP56001_SR_V | DSP56001_SR_L : 0u;
    d->sr = (uint16_t)f;
}

static void carry(dsp56001_t *d, bool c)
{
    d->sr = (uint16_t)((d->sr & ~DSP56001_SR_C) | (c ? DSP56001_SR_C : 0u));
}

/* The result as 56 bits have it, with its flags; `v` if it overflowed on
 * the way here. */
static int64_t result(dsp56001_t *d, int64_t r, bool v)
{
    const int64_t kept = sext56(r);

    flags(d, kept, v || kept != r);
    return kept;
}

static int64_t sum(dsp56001_t *d, int64_t a, int64_t b, uint32_t c, bool v)
{
    carry(d, ((((uint64_t)a & M56) + ((uint64_t)b & M56) + c) >> 56) != 0u);
    return result(d, a + b + (int64_t)c, v);
}

static int64_t difference(dsp56001_t *d, int64_t a, int64_t b, uint32_t c, bool v)
{
    carry(d, ((uint64_t)a & M56) < ((uint64_t)b & M56) + c);
    return result(d, a - b - (int64_t)c, v);
}

/* Convergent: a half goes to the even one. */
static int64_t rounded(const dsp56001_t *d, int64_t v)
{
    const int64_t half = 1ll << (top_bit(d) - 24u);

    v += half;
    if ((v & (2 * half - 1)) == 0) {
        v &= ~(2 * half);
    }
    return v & ~(2 * half - 1);
}

/* The flags of what works on the middle of an accumulator alone. */
static int64_t logical(dsp56001_t *d, int64_t acc, uint32_t v)
{
    v &= M24;
    d->sr = (uint16_t)((d->sr & ~(DSP56001_SR_N | DSP56001_SR_Z | DSP56001_SR_V)) |
                       (((v >> 23) != 0u) ? DSP56001_SR_N : 0u) |
                       ((v == 0u) ? DSP56001_SR_Z : 0u));
    return (acc & ~((int64_t)M24 << 24)) | (int64_t)v << 24;
}

static int64_t word(const dsp56001_t *d, uint32_t which)
{
    return sext24(d->in[which]) * (1 << 24);
}

/* The most negative has none, and stays. */
static int64_t magnitude(int64_t v)
{
    return (v < 0) ? sext56(-v) : v;
}

/* 1QQQ dkkk */
static void multiply(dsp56001_t *d, uint32_t op)
{
    static const uint8_t k_pairs[8][2] = {{0u, 0u}, {2u, 2u}, {1u, 0u}, {3u, 2u},
                                          {0u, 3u}, {2u, 0u}, {1u, 2u}, {3u, 1u}};
    const uint8_t *const q = k_pairs[(op >> 4) & 7u];
    int64_t *const acc = &d->acc[(op >> 3) & 1u];
    int64_t v = sext24(d->in[q[0]]) * sext24(d->in[q[1]]) * 2;

    v = ((op & 4u) != 0u) ? -v : v;
    v += ((op & 2u) != 0u) ? *acc : 0;
    *acc = result(d, ((op & 1u) != 0u) ? rounded(d, v) : v, false);
}

/* 0JJJ dkkk with JJJ of four or more: a word against an accumulator. */
static void with_word(dsp56001_t *d, uint32_t op)
{
    static const uint8_t k_from[4] = {0u, 2u, 1u, 3u};
    const uint32_t which = k_from[(op >> 4) & 3u];
    int64_t *const acc = &d->acc[(op >> 3) & 1u];
    const int64_t s = word(d, which);
    const uint32_t middle = (uint32_t)(*acc >> 24);

    switch (op & 7u) {
    case 0u:
        *acc = sum(d, *acc, s, 0u, false);
        break;
    case 1u: /* TFR: no flags */
        *acc = s;
        break;
    case 2u:
        *acc = logical(d, *acc, middle | d->in[which]);
        break;
    case 3u:
        *acc = logical(d, *acc, middle ^ d->in[which]);
        break;
    case 4u:
        *acc = difference(d, *acc, s, 0u, false);
        break;
    case 5u:
        (void)difference(d, *acc, s, 0u, false);
        break;
    case 6u:
        *acc = logical(d, *acc, middle & d->in[which]);
        break;
    default:
        (void)difference(d, magnitude(*acc), magnitude(s), 0u, false);
        break;
    }
}

/* The other half. False for the three codes that are reserved. */
static bool with_acc(dsp56001_t *d, uint32_t op)
{
    const uint32_t which = (op >> 3) & 1u;
    int64_t *const acc = &d->acc[which];
    const int64_t s = d->acc[which ^ 1u];
    const int64_t twice = sext56(*acc * 2);
    const bool lost = twice != *acc * 2; /* its sign, by the shift */
    const uint32_t middle = (uint32_t)(*acc >> 24) & M24;
    const uint32_t c = d->sr & DSP56001_SR_C;
    const uint32_t pair = (op >> 3) & 2u; /* X, or Y: a long word */
    const int64_t both =
        (word(d, pair + 1u) & ~(int64_t)M24) | (int64_t)d->in[pair];

    switch (op & 0x77u) {
    case 0x01u:
        *acc = s;
        break;
    case 0x02u:
        *acc = sum(d, *acc >> 1, s, 0u, false);
        break;
    case 0x03u:
        flags(d, *acc, false);
        break;
    case 0x05u:
        (void)difference(d, *acc, s, 0u, false);
        break;
    case 0x06u:
        *acc = difference(d, *acc >> 1, s, 0u, false);
        break;
    case 0x07u:
        (void)difference(d, magnitude(*acc), magnitude(s), 0u, false);
        break;
    case 0x10u:
        *acc = sum(d, *acc, s, 0u, false);
        break;
    case 0x11u:
        *acc = result(d, rounded(d, *acc), false);
        break;
    case 0x12u:
        *acc = sum(d, twice, s, 0u, lost);
        break;
    case 0x13u:
        *acc = result(d, 0, false);
        break;
    case 0x14u:
        *acc = difference(d, *acc, s, 0u, false);
        break;
    case 0x16u:
        *acc = difference(d, twice, s, 0u, lost);
        break;
    case 0x17u:
        *acc = logical(d, *acc, ~middle);
        break;
    case 0x20u:
    case 0x30u:
        *acc = sum(d, *acc, both, 0u, false);
        break;
    case 0x21u:
    case 0x31u:
        *acc = sum(d, *acc, both, c, false);
        break;
    case 0x22u:
        carry(d, (*acc & 1) != 0);
        *acc = result(d, *acc >> 1, false);
        break;
    case 0x23u:
        carry(d, (middle & 1u) != 0u);
        *acc = logical(d, *acc, middle >> 1);
        break;
    case 0x24u:
    case 0x34u:
        *acc = difference(d, *acc, both, 0u, false);
        break;
    case 0x25u:
    case 0x35u:
        *acc = difference(d, *acc, both, c, false);
        break;
    case 0x26u:
        *acc = result(d, (*acc < 0) ? -*acc : *acc, false);
        break;
    case 0x27u:
        carry(d, (middle & 1u) != 0u);
        *acc = logical(d, *acc, middle >> 1 | c << 23);
        break;
    case 0x32u:
        carry(d, *acc < 0);
        *acc = result(d, twice, lost);
        break;
    case 0x33u:
        carry(d, (middle >> 23) != 0u);
        *acc = logical(d, *acc, middle << 1);
        break;
    case 0x36u:
        *acc = result(d, -*acc, false);
        break;
    case 0x37u:
        carry(d, (middle >> 23) != 0u);
        *acc = logical(d, *acc, middle << 1 | c);
        break;
    default:
        return op == 0u; /* MOVE; 04, 08, 0C, 15 and 1D are nothing */
    }
    return true;
}

static bool alu(dsp56001_t *d, uint32_t op)
{
    if ((op & 0x80u) != 0u) {
        multiply(d, op);
    } else if ((op & 0x40u) != 0u) {
        with_word(d, op);
    } else {
        return with_acc(d, op);
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Going elsewhere                                                     */
/* ------------------------------------------------------------------ */

static void go(dsp56001_t *d, uint32_t to)
{
    d->pc = (uint16_t)to;
    d->jumped = true;
}

/* A subroutine, with where it comes back to. From an interrupt's two words
 * that is the program they broke into, and the interrupt is a long one. */
static void call(dsp56001_t *d, uint32_t to)
{
    push(d, (d->breaking != 0u) ? d->back : d->pc, d->sr);
    if (d->breaking != 0u) {
        d->sr = (uint16_t)((d->sr & (0xFFu)) |
                           ((d->breaking > 3u) ? 3u : d->breaking) << 8);
    }
    go(d, to);
}

/* The address behind an instruction in its second word, or its mode's. */
static uint32_t target(dsp56001_t *d, uint32_t field, uint32_t *cost)
{
    const uint32_t mode = field >> 3 & 7u;

    *cost += ea_cost(mode);
    return (mode == 6u) ? fetch(d) & 0xFFFFu : ea(d, mode, field & 7u);
}

/* Table A-19(b). */
static bool condition(const dsp56001_t *d, uint32_t cccc)
{
    const uint32_t f = d->sr;
    const bool less = ((f & DSP56001_SR_N) != 0u) != ((f & DSP56001_SR_V) != 0u);
    const bool zero = (f & DSP56001_SR_Z) != 0u;
    bool is;

    switch (cccc & 7u) {
    case 0u:
        is = (f & DSP56001_SR_C) != 0u;
        break;
    case 1u:
        is = less;
        break;
    case 2u:
        is = zero;
        break;
    case 3u:
        is = (f & DSP56001_SR_N) != 0u;
        break;
    case 4u:
        is = zero || (f & (DSP56001_SR_U | DSP56001_SR_E)) == 0u;
        break;
    case 5u:
        is = (f & DSP56001_SR_E) != 0u;
        break;
    case 6u:
        is = (f & DSP56001_SR_L) != 0u;
        break;
    default:
        is = zero || less;
        break;
    }
    return is == ((cccc & 8u) != 0u);
}

static uint32_t illegal(dsp56001_t *d)
{
    d->traps |= TRAP_ILLEGAL;
    d->look = true;
    if (!d->repeat && d->breaking == 0u) {
        d->pc = d->at; /* it comes back to it */
        d->jumped = true;
    }
    return 8u;
}

/* ------------------------------------------------------------------ */
/* What moves beside an operation: A.9.2                               */
/* ------------------------------------------------------------------ */

/* A register that waits for the operation to be over. */
typedef struct {
    uint32_t code;
    uint32_t v;
} landing_t;

/* The eight of a long word, table A-18's LLL: 0 to 3 as they are, 4 to 7
 * with their signs. */
static void long_out(dsp56001_t *d, uint32_t lll, uint32_t a)
{
    uint32_t high;
    uint32_t low;

    if (lll < 2u) {
        high = reg_read(d, DSP56001_A1 + lll);
        low = reg_read(d, DSP56001_A0 + lll);
    } else if (lll < 4u) {
        high = d->in[(lll - 2u) * 2u + 1u];
        low = d->in[(lll - 2u) * 2u];
    } else if (lll < 6u) {
        const uint64_t v = limited(d, lll & 1u);

        high = (uint32_t)(v >> 24);
        low = (uint32_t)v & M24;
    } else {
        high = reg_read(d, DSP56001_A + (lll & 1u));
        low = reg_read(d, DSP56001_B - (lll & 1u));
    }
    wr(d, DSP56001_X, a, high);
    wr(d, DSP56001_Y, a, low);
}

static void long_in(dsp56001_t *d, uint32_t lll, uint32_t high, uint32_t low)
{
    if (lll < 2u) {
        reg_write(d, DSP56001_A1 + lll, high);
        reg_write(d, DSP56001_A0 + lll, low);
    } else if (lll < 4u) {
        d->in[(lll - 2u) * 2u + 1u] = high;
        d->in[(lll - 2u) * 2u] = low;
    } else if (lll < 6u) {
        d->acc[lll & 1u] = sext24(high) * (1 << 24) | (int64_t)low;
    } else {
        reg_write(d, DSP56001_A + (lll & 1u), high);
        reg_write(d, DSP56001_B - (lll & 1u), low);
    }
}

/* One word between a register and a memory, whose address is a mode's.
 * What comes in waits; a word that is in the instruction itself too. */
static landing_t one_word(dsp56001_t *d, uint32_t field, bool in, uint32_t space,
                          uint32_t code, uint32_t *cost)
{
    if ((field & 0x3Cu) == 0x34u) {
        *cost += 2u;
        return (landing_t){in ? code : 0u, fetch(d)};
    }

    const uint32_t a = target(d, field, cost);

    if (in) {
        return (landing_t){code, rd(d, space, a)};
    }
    wr(d, space, a, reg_read(d, code));
    return (landing_t){0u, 0u};
}

/* The same with an address of six bits as well: bit 14 tells which. */
static landing_t one_word_or_short(dsp56001_t *d, uint32_t op, uint32_t space,
                                   uint32_t code, uint32_t *cost)
{
    const uint32_t field = (op >> 8) & 0x3Fu;
    const bool in = (op & 0x8000u) != 0u;

    if ((op & 0x4000u) != 0u) {
        return one_word(d, field, in, space, code, cost);
    }
    if (in) {
        return (landing_t){code, rd(d, space, field)};
    }
    wr(d, space, field, reg_read(d, code));
    return (landing_t){0u, 0u};
}

static uint32_t parallel(dsp56001_t *d, uint32_t op)
{
    static const uint8_t k_x[4] = {DSP56001_X0, DSP56001_X1, DSP56001_A, DSP56001_B};
    static const uint8_t k_y[4] = {DSP56001_Y0, DSP56001_Y1, DSP56001_A, DSP56001_B};
    static const uint8_t k_modes[4] = {4u, 1u, 2u, 3u};
    const uint32_t field = (op >> 8) & 0x3Fu;
    const bool in = (op & 0x8000u) != 0u;
    landing_t to[2] = {{0u, 0u}, {0u, 0u}};
    uint32_t cost = 2u;
    uint32_t lll = 8u; /* a long word that comes in */
    bool legal = true;

    if (op >= 0x800000u) { /* X: and Y: */
        const uint32_t i = (op >> 8) & 7u;
        const uint32_t j = ((op >> 13) & 3u) | (~i & 4u);
        const uint32_t x = ea(d, k_modes[(op >> 11) & 3u], i);
        const uint32_t y = ea(d, k_modes[(op >> 20) & 3u], j);
        const uint32_t cx = k_x[(op >> 18) & 3u];
        const uint32_t cy = k_y[(op >> 16) & 3u];

        if (in) {
            to[0] = (landing_t){cx, rd(d, DSP56001_X, x)};
        } else {
            wr(d, DSP56001_X, x, reg_read(d, cx));
        }
        if ((op & 0x400000u) != 0u) {
            to[1] = (landing_t){cy, rd(d, DSP56001_Y, y)};
        } else {
            wr(d, DSP56001_Y, y, reg_read(d, cy));
        }
    } else if ((op & 0xF40000u) == 0x400000u) { /* L: */
        const uint32_t a = ((op & 0x4000u) != 0u) ? target(d, field, &cost) : field;
        const uint32_t which = ((op >> 17) & 4u) | ((op >> 16) & 3u);

        if (in) {
            lll = which;
            to[0].v = rd(d, DSP56001_X, a);
            to[1].v = rd(d, DSP56001_Y, a);
        } else {
            long_out(d, which, a);
        }
    } else if (op >= 0x400000u) { /* X: or Y: */
        to[0] = one_word_or_short(d, op, (op >> 19) & 1u,
                                  ((op >> 17) & 0x18u) | ((op >> 16) & 7u), &cost);
    } else if (op >= 0x240000u) { /* a short word */
        const uint32_t code = (op >> 16) & 0x1Fu;
        const uint32_t v = (op >> 8) & 0xFFu;
        const bool fraction = code < DSP56001_A0 || (code & 0x1Eu) == DSP56001_A;

        to[0] = (landing_t){code, fraction ? v << 16 : v};
    } else if (op >= 0x200000u) {
        const uint32_t from = (op >> 13) & 0x1Fu;
        const uint32_t code = (op >> 8) & 0x1Fu;

        if (from >= DSP56001_X0) {
            legal = code >= DSP56001_X0;
            if (legal) {
                to[0] = (landing_t){code, reg_read(d, from)};
            }
        } else if (from == 2u) {
            (void)ea(d, code >> 3, code & 7u);
        } else {
            legal = from == 0u && code == 0u;
        }
    } else if (op >= 0x100000u) { /* a register beside a memory */
        if ((op & 0x4000u) != 0u) {
            to[1] = (landing_t){DSP56001_X0 + ((op >> 18) & 1u),
                                reg_read(d, DSP56001_A + ((op >> 19) & 1u))};
            to[0] = one_word(d, field, in, DSP56001_Y, k_y[(op >> 16) & 3u], &cost);
        } else {
            to[1] = (landing_t){DSP56001_Y0 + ((op >> 16) & 1u),
                                reg_read(d, DSP56001_A + ((op >> 17) & 1u))};
            to[0] = one_word(d, field, in, DSP56001_X, k_x[(op >> 18) & 3u], &cost);
        }
    } else { /* class II: an accumulator goes out, and X0 or Y0 takes its place */
        const uint32_t code = DSP56001_A + ((op >> 16) & 1u);
        const uint32_t y = (op >> 15) & 1u;

        to[1] = (landing_t){code, d->in[2u * y]};
        (void)one_word(d, field, false, y, code, &cost);
    }

    if (!legal || !alu(d, op & 0xFFu)) {
        return illegal(d);
    }
    if (lll < 8u) {
        long_in(d, lll, to[0].v, to[1].v);
        return cost;
    }
    for (uint32_t i = 0u; i < 2u; i++) {
        if (to[i].code != 0u) {
            reg_write(d, to[i].code, to[i].v);
        }
    }
    return cost;
}

/* ------------------------------------------------------------------ */
/* The others: A.9.3                                                   */
/* ------------------------------------------------------------------ */

static uint32_t peripheral(uint32_t field)
{
    return 0xFFC0u | (field & 0x3Fu);
}

/* 0A and 0B: one bit of a memory or of a register, tested and perhaps
 * written, or jumped by; and the jumps to a mode's address. */
static uint32_t one_bit(dsp56001_t *d, uint32_t op)
{
    const uint32_t field = (op >> 8) & 0x3Fu;
    const uint32_t kind = (op >> 14) & 3u;
    const uint32_t space = (op >> 6) & 1u;
    const uint32_t bit = 1u << (op & 31u);
    const bool second = (op & 0x010000u) != 0u;
    const bool wants = (op & 0x20u) != 0u;
    const bool jumps = (kind == 3u) ? (op & 0xC0u) == 0u : (op & 0x80u) != 0u;
    const bool still = kind == 0u || kind == 2u || (kind == 1u && field >> 3 == 4u);
    uint32_t cost = 4u;
    uint32_t a = field;
    uint32_t v;

    if (kind == 3u && (op & 0x80u) != 0u) {
        const bool goes = (op & 0xF0u) == 0xA0u;

        if ((op & 0xFFu) != 0x80u && !goes) {
            return illegal(d);
        }
        a = target(d, field, &cost);
        refill(d);
        if (!goes || condition(d, op & 15u)) {
            if (second) {
                call(d, a);
            } else {
                go(d, a);
                d->spins = a == d->at && field >> 3 >= 4u && field >> 3 != 7u;
            }
        }
        return cost;
    }
    if (bit > M24) {
        return illegal(d);
    }
    if (kind == 3u) {
        v = reg_read(d, field);
    } else {
        a = (kind == 0u) ? field : (kind == 2u) ? peripheral(field)
                                                : target(d, field, &cost);
        v = rd(d, space, a);
    }
    if (jumps) {
        const uint32_t to = fetch(d) & 0xFFFFu;

        refill(d);
        cost += 2u;
        if (((v & bit) != 0u) != wants) {
            return cost;
        }
        if (second) {
            call(d, to);
            return cost;
        }
        go(d, to);
        /* It waits for the outside, and that does not come during a run.
         * Only what a read leaves as it was. */
        d->spins = to == d->at && still && a != 0xFFEBu && a != 0xFFEFu;
        return cost;
    }
    carry(d, (v & bit) != 0u);
    if (second && wants) { /* BTST */
        return cost;
    }
    v = second ? v ^ bit : wants ? v | bit : v & ~bit;
    if (kind == 3u) {
        reg_write(d, field, v);
    } else {
        wr(d, space, a, v);
    }
    return cost;
}

/* 08 and 09: MOVEP. */
static uint32_t to_peripheral(dsp56001_t *d, uint32_t op)
{
    const uint32_t field = (op >> 8) & 0x3Fu;
    const uint32_t space = (op >> 16) & 1u;
    const uint32_t a = peripheral(op);
    const bool out = (op & 0x8000u) != 0u;
    const uint32_t other = ((op & 0x80u) != 0u) ? (op >> 6) & 1u : DSP56001_P;
    uint32_t cost = 4u;
    uint32_t b;

    if ((op & 0xC0u) == 0u) {
        if (out) {
            wr(d, space, a, reg_read(d, field));
        } else {
            reg_write(d, field, rd(d, space, a));
        }
        return cost;
    }
    cost += (other == DSP56001_P) ? 2u : 0u;
    if ((field & 0x3Cu) == 0x34u) {
        b = fetch(d);
        if (out) {
            wr(d, space, a, b);
        }
        return cost + 2u;
    }
    b = target(d, field, &cost);
    if (out) {
        wr(d, space, a, rd(d, other, b));
    } else {
        wr(d, other, b, rd(d, space, a));
    }
    return cost;
}

/* 04, 05: MOVEC, and LUA. */
static uint32_t control(dsp56001_t *d, uint32_t op)
{
    const uint32_t field = (op >> 8) & 0x3Fu;
    const uint32_t code = op & 0x3Fu;
    const bool in = (op & 0x8000u) != 0u;
    landing_t to;
    uint32_t cost = 2u;

    if ((op & 0x010000u) == 0u) {
        if ((op & 0xE0F0u) == 0x4010u) {
            const uint32_t i = field & 7u;
            const uint16_t was = d->r[i];
            uint32_t v;

            (void)ea(d, (field >> 3) & 3u, i);
            v = d->r[i];
            d->r[i] = was;
            reg_write(d, DSP56001_R0 + (op & 15u), v);
            return 4u;
        }
        if ((op & 0x40E0u) != 0x40A0u) {
            return illegal(d);
        }
        if (in) {
            reg_write(d, code, reg_read(d, field));
        } else {
            reg_write(d, field, reg_read(d, code));
        }
        return cost;
    }
    if ((op & 0xE0u) == 0xA0u) {
        reg_write(d, code, (op >> 8) & 0xFFu);
        return cost;
    }
    if ((op & 0xA0u) != 0x20u) {
        return illegal(d);
    }
    to = one_word_or_short(d, op, (op >> 6) & 1u, code, &cost);
    if (to.code != 0u) {
        reg_write(d, to.code, to.v);
    }
    return cost;
}

/* 07: MOVEM. */
static uint32_t to_program(dsp56001_t *d, uint32_t op)
{
    const uint32_t field = (op >> 8) & 0x3Fu;
    const uint32_t code = op & 0x3Fu;
    uint32_t cost = 6u;
    uint32_t a = field;

    if ((op & 0xC0u) != (((op & 0x4000u) != 0u) ? 0x80u : 0u)) {
        return illegal(d);
    }
    if ((op & 0x4000u) != 0u) {
        a = target(d, field, &cost);
    }
    if ((op & 0x8000u) != 0u) {
        reg_write(d, code, rd(d, DSP56001_P, a));
    } else {
        wr(d, DSP56001_P, a, reg_read(d, code));
    }
    return cost;
}

/* 06: DO and REP, by where their count is. */
static uint32_t loop(dsp56001_t *d, uint32_t op)
{
    const uint32_t field = (op >> 8) & 0x3Fu;
    const uint32_t space = (op >> 6) & 1u;
    const uint32_t kind = (op >> 14) & 3u;
    const bool rep = (op & 0x20u) != 0u;
    const bool number = (op & 0xD0u) == 0x80u;
    uint32_t cost = 4u;
    uint32_t n;

    if (!number &&
        ((op & 0x9Fu) != 0u || kind == 2u || (kind == 3u && space != 0u))) {
        return illegal(d);
    }
    if (!rep) { /* first of all: DO SP and DO SSL see it */
        push(d, d->la, d->lc);
    }
    if (number) {
        n = ((op >> 8) & 0xFFu) | (op & 15u) << 8;
    } else if (kind == 3u) {
        n = reg_read(d, field);
    } else {
        n = rd(d, space, (kind == 0u) ? field : target(d, field, &cost));
    }
    if (rep) {
        d->repeat_lc = d->lc;
        d->lc = (uint16_t)n;
        d->repeat = true;
        return cost;
    }
    d->lc = (uint16_t)n;
    d->la = (uint16_t)fetch(d);
    push(d, d->pc, d->sr);
    d->sr |= DSP56001_SR_LF;
    return cost + 2u;
}

/* The end of a loop, by its last instruction or by ENDDO: SR gives back its
 * flag of the loop around, and no more. */
static void leave_loop(dsp56001_t *d)
{
    const uint32_t outer = d->ssl[d->sp & 15u];

    d->sr = (uint16_t)((d->sr & ~DSP56001_SR_LF) | (outer & DSP56001_SR_LF));
    sp_move(d, ~0u);
    d->la = d->ssh[d->sp & 15u];
    d->lc = d->ssl[d->sp & 15u];
    sp_move(d, ~0u);
}

/* A software reset: the peripherals and the interrupts' levels. */
static void quiet(dsp56001_t *d)
{
    host_reset(d);
    d->ivr = 0x0Fu;
    d->hcr = 0u;
    d->ipr = 0u;
    d->pbc = d->pbddr = d->pbd = 0u;
    d->pcc = d->pcddr = d->pcd = 0u;
    d->scr = d->sccr = 0u;
    d->cra = d->crb = 0u;
    ssi_reset(d);
}

/* 00: what has no operand, and the two on a byte of the status. */
static uint32_t plain(dsp56001_t *d, uint32_t op)
{
    static const uint8_t k_reg[4] = {DSP56001_SR, DSP56001_SR, DSP56001_OMR, 0u};

    if ((op & 0xBCu) == 0xB8u) { /* ANDI, ORI */
        const uint32_t which = op & 3u;
        const uint32_t shift = (which == 0u) ? 8u : 0u;
        const uint32_t v = ((op >> 8) & 0xFFu) << shift;
        uint32_t was = 0u;

        if (which == 3u) {
            return illegal(d);
        }
        was = reg_read(d, k_reg[which]);
        reg_write(d, k_reg[which],
                  ((op & 0x40u) != 0u) ? was | v : was & (v | ~(0xFFu << shift)));
        return 2u;
    }
    switch (op) {
    case 0x00u: /* NOP */
        return 2u;
    case 0x04u: { /* RTI */
        const uint32_t sr = d->ssl[d->sp & 15u];

        refill(d);
        go(d, reg_read(d, DSP56001_SSH));
        set_sr(d, sr);
        return 4u;
    }
    case 0x06u: /* SWI, which is ignored while tracing: 8.2.3 */
        d->traps |= ((d->sr & DSP56001_SR_T) != 0u) ? 0u : TRAP_SWI;
        d->look = true;
        return 8u;
    case 0x0Cu: /* RTS */
        refill(d);
        go(d, reg_read(d, DSP56001_SSH));
        return 4u;
    case 0x84u:
        quiet(d);
        return 4u;
    case 0x86u:
        d->state = DSP56001_WAITING;
        d->look = true;
        return 16u;
    case 0x87u: /* tables 8-7 to 8-9's third kind of reset */
        host_reset(d);
        ssi_reset(d);
        d->state = DSP56001_STOPPED;
        return 2u;
    case 0x8Cu:
        leave_loop(d);
        return 2u;
    default: /* 05 is this by name */
        return illegal(d);
    }
}

/* 01: DIV and NORM. */
static uint32_t iteration(dsp56001_t *d, uint32_t op)
{
    static const uint8_t k_from[4] = {0u, 2u, 1u, 3u};
    int64_t *const acc = &d->acc[(op >> 3) & 1u];
    const int64_t twice = sext56(*acc * 2);
    const bool lost = twice != *acc * 2;

    if ((op & 0xFFC7u) == 0x8040u) { /* one bit of a quotient */
        const int64_t s = word(d, k_from[(op >> 4) & 3u]);
        const bool plus = (*acc < 0) != (s < 0);

        *acc = sext56((twice | (d->sr & DSP56001_SR_C)) + (plus ? s : -s));
        d->sr = (uint16_t)((d->sr & ~(DSP56001_SR_V | DSP56001_SR_C)) |
                           ((*acc >= 0) ? DSP56001_SR_C : 0u) |
                           (lost ? DSP56001_SR_V | DSP56001_SR_L : 0u));
        return 2u;
    }
    if ((op & 0xF8F7u) == 0xD815u) {
        const uint32_t i = (op >> 8) & 7u;

        if ((d->sr & DSP56001_SR_E) != 0u) {
            *acc = result(d, *acc >> 1, false);
            (void)ea(d, 3u, i);
        } else if ((d->sr & (DSP56001_SR_U | DSP56001_SR_Z)) == DSP56001_SR_U) {
            *acc = result(d, twice, lost);
            (void)ea(d, 2u, i);
        } else {
            flags(d, *acc, false);
        }
        return 2u;
    }
    return illegal(d);
}

/* 02 and 03: Tcc. */
static uint32_t transfer(dsp56001_t *d, uint32_t op)
{
    static const uint8_t k_from[4] = {0u, 2u, 1u, 3u};
    const uint32_t jjj = (op >> 4) & 7u;
    const uint32_t to = (op >> 3) & 1u;
    const bool two = (op & 0x010000u) != 0u;

    if ((op & 0x0880u) != 0u || (jjj != 0u && jjj < 4u) ||
        (!two && (op & 0x0707u) != 0u)) {
        return illegal(d);
    }
    if (condition(d, (op >> 12) & 15u)) {
        d->acc[to] = (jjj == 0u) ? d->acc[to ^ 1u] : word(d, k_from[jjj & 3u]);
        if (two) {
            reg_write(d, DSP56001_R0 + (op & 7u), d->r[(op >> 8) & 7u]);
        }
    }
    return 2u;
}

/* 0C to 0F: to one of the first 4,096 words. */
static uint32_t short_jump(dsp56001_t *d, uint32_t op)
{
    const uint32_t to = op & 0xFFFu;

    refill(d);
    if ((op & 0x020000u) != 0u) {
        if (!condition(d, (op >> 12) & 15u)) {
            return 4u;
        }
    } else if ((op & 0xF000u) != 0u) {
        return illegal(d);
    }
    if ((op & 0x010000u) != 0u) {
        call(d, to);
    } else {
        go(d, to);
        d->spins = to == d->at;
    }
    return 4u;
}

/* One instruction, and what it costs in a memory that is all inside. */
static uint32_t execute(dsp56001_t *d, uint32_t op)
{
    if (op >= 0x100000u || (op & 0xFE4000u) == 0x080000u) {
        return parallel(d, op);
    }
    switch (op >> 16) {
    case 0x00u:
        return plain(d, op);
    case 0x01u:
        return iteration(d, op);
    case 0x02u:
    case 0x03u:
        return transfer(d, op);
    case 0x04u:
    case 0x05u:
        return control(d, op);
    case 0x06u:
        return loop(d, op);
    case 0x07u:
        return to_program(d, op);
    case 0x08u:
    case 0x09u:
        return to_peripheral(d, op);
    case 0x0Au:
    case 0x0Bu:
        return one_bit(d, op);
    default:
        return short_jump(d, op);
    }
}

/* ------------------------------------------------------------------ */
/* Interrupts: section 8.2                                             */
/* ------------------------------------------------------------------ */

/* Which one is taken now, with its level: 1 to 4, or 0. Table 8-3 is their
 * order inside a level. */
static uint32_t chosen(dsp56001_t *d, uint32_t *vector)
{
    const uint32_t mask = (d->sr >> 8) & 3u;
    const uint32_t host = (d->ipr >> 10) & 3u;
    const uint32_t ssi = (d->ipr >> 12) & 3u;
    uint32_t host_at = 0u;
    uint32_t ssi_at = 0u;

    if (d->traps != 0u) {
        static const uint8_t k_at[4] = {0x3Eu, 0x02u, 0x04u, 0x06u};
        uint32_t i = 0u;

        while ((d->traps >> i & 1u) == 0u) {
            i++;
        }
        d->traps &= (uint8_t)~(1u << i);
        *vector = k_at[i];
        return 4u;
    }
    if ((d->sr & DSP56001_SR_T) != 0u) { /* and nothing else then */
        return 0u;
    }
    if ((d->hcr & HCR_HCIE) != 0u && (d->cvr & CVR_HC) != 0u) {
        host_at = 0x100u | (d->cvr & 31u) << 1;
    } else if ((d->hcr & HCR_HRIE) != 0u && d->hrdf) {
        host_at = 0x20u;
    } else if ((d->hcr & HCR_HTIE) != 0u && d->htde) {
        host_at = 0x22u;
    }
    if ((d->crb & CRB_RIE) != 0u && (d->ssisr & ST_RDF) != 0u) {
        ssi_at = ((d->ssisr & ST_ROE) != 0u) ? 0x0Eu : 0x0Cu;
    } else if ((d->crb & CRB_TIE) != 0u && (d->ssisr & ST_TDE) != 0u) {
        ssi_at = ((d->ssisr & ST_TUE) != 0u) ? 0x12u : 0x10u;
    }
    if (host_at != 0u && host > mask && (ssi_at == 0u || host >= ssi)) {
        if (host_at >= 0x100u) {
            d->cvr &= 0x7Fu; /* it is under way */
        }
        *vector = host_at & 0x3Eu;
        return host;
    }
    if (ssi_at != 0u && ssi > mask) {
        *vector = ssi_at;
        return ssi;
    }
    return 0u;
}

static void charge(dsp56001_t *d, uint32_t cost)
{
    const uint32_t slots = cost / 2u;

    /* the bus outside has one access an instruction cycle: section 9 */
    d->cycles += cost + d->waits + ((d->bus > slots) ? 2u * (d->bus - slots) : 0u);
    d->bus = 0u;
    d->waits = 0u;
    d->retired++;
}

static void settle(dsp56001_t *d)
{
    d->late = d->fresh;
    d->late_was = d->fresh_was;
    d->fresh = 0u;
}

/* The two words at the vector, between two instructions of the program. A
 * subroutine among them makes it a long one. */
static bool interrupted(dsp56001_t *d)
{
    uint32_t vector = 0u;
    const uint32_t level = chosen(d, &vector);

    if (level == 0u) {
        return false;
    }
    d->state = DSP56001_RUNNING;
    d->back = d->pc;
    d->breaking = (uint8_t)level;
    d->jumped = false;
    d->pc = (uint16_t)vector;
    do {
        d->at = d->pc;
        charge(d, execute(d, fetch(d)));
        settle(d);
    } while (!d->jumped && d->pc == vector + 1u);
    if (!d->jumped) {
        d->pc = d->back;
    }
    d->breaking = 0u;
    d->spins = false;
    d->hold = 3u; /* and the one that follows at once */
    return true;
}

/* ------------------------------------------------------------------ */
/* Running                                                             */
/* ------------------------------------------------------------------ */

static void step(dsp56001_t *d)
{
    const bool repeats = d->repeat;
    const bool traced = (d->sr & DSP56001_SR_T) != 0u;

    uint32_t op;

    d->at = d->pc;
    d->jumped = false;
    op = fetch(d);
    if (repeats) { /* it is fetched once, and that was the REP's */
        d->bus = 0u;
        d->waits = 0u;
    }
    charge(d, execute(d, op));
    if ((d->late | d->fresh) != 0u) {
        settle(d);
    }
    if (repeats) {
        if (d->lc != 1u) { /* 0 is 65,536 */
            d->lc--;
            d->pc = d->at;
            return;
        }
        d->lc = d->repeat_lc;
        d->repeat = false;
    }
    if ((d->sr & DSP56001_SR_LF) != 0u && !d->jumped &&
        d->pc == (uint16_t)(d->la + 1u) && !d->repeat) {
        if (d->lc == 1u) {
            leave_loop(d);
        } else {
            d->lc--;
            d->pc = d->ssh[d->sp & 15u];
        }
    }
    if (traced && !d->repeat) { /* a REP and the rest are one */
        d->cycles += 6u; /* three NOPs behind it: 8.2.2.3 */
        d->traps |= TRAP_TRACE;
        d->look = true;
    }
}

/* The bootstrap ROM's program, as far as it is seen from outside: 512 words
 * of the host's or as many as come before its flag 0, and the start. */
static void boot(dsp56001_t *d, uint64_t until)
{
    if ((d->icr & ICR_HF0) == 0u && d->boot_at < 512u) {
        if (!d->hrdf) {
            d->cycles = until;
            return;
        }
        d->p[d->boot_at++] = d->hrx;
        d->r[0] = (uint16_t)d->boot_at;
        reg_write(d, DSP56001_A1, d->hrx);
        d->hrdf = false;
        host_moved(d);
        d->cycles += 30u; /* once around its loop */
        return;
    }
    d->omr = (uint8_t)((d->omr & ~3u) | 2u);
    d->sr &= 0xFF00u;
    d->pc = 0u;
    d->state = DSP56001_RUNNING;
    d->cycles += 10u;
}

void dsp56001_run(dsp56001_t *d, uint64_t until)
{
    while (d->cycles < until) {
        if (d->state == DSP56001_BOOTING) {
            boot(d, until);
            continue;
        }
        if (d->state == DSP56001_STOPPED) {
            d->cycles = until;
            return;
        }
        if (d->look && !d->repeat) {
            /* one in every six instructions at the most: figure 8-7 */
            if (d->hold != 0u && d->traps == 0u && d->state == DSP56001_RUNNING) {
                d->hold--;
            } else {
                d->look = interrupted(d); /* and there may be another */
            }
        }
        if (d->state == DSP56001_RUNNING) {
            const uint64_t before = d->cycles;

            step(d);
            if (d->spins) {
                const uint64_t cost = d->cycles - before;

                d->spins = false;
                if (!d->look && d->cycles < until) {
                    const uint64_t n = (until - d->cycles + cost - 1u) / cost;

                    d->cycles += n * cost;
                    d->retired += n;
                }
            }
        } else if (d->state == DSP56001_WAITING) {
            d->cycles = until;
        }
    }
}

void dsp56001_reset(dsp56001_t *d, bool held)
{
    static const uint16_t k_start[4] = {0u, 0u, 0xE000u, 0u};

    if (held) {
        quiet(d);
        for (uint32_t i = 0u; i < 8u; i++) {
            d->m[i] = 0xFFFFu;
        }
        d->bcr = 0xFFFFu;
        d->sp = 0u;
        d->sr = DSP56001_SR_I;
        d->omr = 0u;
        d->traps = 0u;
        d->late = d->fresh = d->hold = 0u;
        d->repeat = d->spins = false;
        d->state = DSP56001_STOPPED;
        return;
    }
    d->state = DSP56001_RUNNING;
    d->pc = k_start[d->mode & 3u];
    set_omr(d, d->mode & 3u);
}

void dsp56001_init(dsp56001_t *d)
{
    dsp56001_t was = {.mode = d->mode, .hreq = d->hreq, .ctx = d->ctx};

    memcpy(was.outside, d->outside, sizeof(was.outside));
    memcpy(was.outside_mask, d->outside_mask, sizeof(was.outside_mask));
    *d = was;
    dsp56001_reset(d, true);
}

/* ------------------------------------------------------------------ */
/* From outside                                                        */
/* ------------------------------------------------------------------ */

uint32_t dsp56001_peek(const dsp56001_t *d, uint32_t code)
{
    dsp56001_t copy = *d;

    return reg_read(&copy, code);
}

void dsp56001_poke(dsp56001_t *d, uint32_t code, uint32_t v)
{
    reg_write(d, code, v);
    d->fresh = 0u;
}

static bool is_io(uint32_t space, uint32_t a)
{
    return space == DSP56001_X && a >= 0xFFC0u;
}

uint32_t dsp56001_peek_mem(const dsp56001_t *d, uint32_t space, uint16_t a)
{
    dsp56001_t copy = *d;

    return is_io(space, a) ? 0u : rd(&copy, space, a);
}

void dsp56001_poke_mem(dsp56001_t *d, uint32_t space, uint16_t a, uint32_t v)
{
    if (!is_io(space, a)) {
        wr(d, space, a, v);
        d->bus = 0u;
        d->waits = 0u;
    }
}
