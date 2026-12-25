/* SPDX-License-Identifier: Apache-2.0 */
/* ncr5380.c - the NCR 5380 SCSI bus controller (ncr5380.h). */

#include "m68k/ncr5380.h"

/* Initiator command register. */
enum {
    ICR_DATA = 0x01,
    ICR_ATN = 0x02,
    ICR_SEL = 0x04,
    ICR_BSY = 0x08,
    ICR_ACK = 0x10,
    ICR_AIP = 0x40, /* read: arbitration is in progress */
    ICR_RST = 0x80,
    ICR_KEPT = 0x9F,
};
/* Mode register. */
enum {
    MODE_ARBITRATE = 0x01,
    MODE_DMA = 0x02,
    MODE_MONITOR = 0x04,
    MODE_END_IRQ = 0x08,
    MODE_TARGET = 0x40,
};

/* ------------------------------------------------------------------ */
/* The wires                                                           */
/* ------------------------------------------------------------------ */

static bool target(const ncr5380_t *n)
{
    return (n->mode & MODE_TARGET) != 0u;
}

static bool sel(const ncr5380_t *n)
{
    return (n->icr & ICR_SEL) != 0u;
}

static bool bsy(const ncr5380_t *n)
{
    return n->bus->bsy || n->arbitrating || (n->icr & ICR_BSY) != 0u;
}

static bool atn(const ncr5380_t *n)
{
    return (n->icr & ICR_ATN) != 0u && !target(n);
}

/* The three phase lines and REQ, as the target command register has them. */
static uint8_t phase(const ncr5380_t *n)
{
    return (uint8_t)(n->bus->phase | (n->bus->req ? 8u : 0u) |
                     (target(n) ? n->tcr & 15u : 0u));
}

static bool match(const ncr5380_t *n)
{
    return ((phase(n) ^ n->tcr) & 7u) == 0u;
}

static uint8_t lines(const ncr5380_t *n)
{
    const bool input = (phase(n) & SCSI_IO) != 0u;

    if (n->bus->bsy && (n->bus->phase & SCSI_IO) != 0u) {
        return n->bus->data;
    }
    if (n->arbitrating ||
        ((n->icr & ICR_DATA) != 0u && (target(n) || (!input && match(n))))) {
        return n->odr;
    }
    return 0u;
}

/* ------------------------------------------------------------------ */
/* What follows from a change of any of them                           */
/* ------------------------------------------------------------------ */

static void interrupt(ncr5380_t *n)
{
    n->irq = true;
}

/* The DMA side's part of the handshake, as far as it goes without a byte
 * from the channel. */
static void hand(ncr5380_t *n)
{
    if (n->dma == NCR5380_IDLE || !n->bus->req || !match(n)) {
        return;
    }
    if (n->dma == NCR5380_RECEIVE && !n->drq && !n->end) {
        n->idr = n->bus->data;
        n->drq = true;
        scsi_bus_ack(n->bus, 0u); /* until the channel has it */
    } else if (n->dma == NCR5380_SEND && n->full) {
        n->full = false;
        scsi_bus_ack(n->bus, n->odr);
        n->drq = !n->end;
        scsi_bus_acked(n->bus, atn(n));
    }
}

static void leave_dma(ncr5380_t *n)
{
    const bool held = n->dma == NCR5380_RECEIVE && n->drq;

    n->mode &= (uint8_t)~MODE_DMA;
    n->dma = NCR5380_IDLE;
    n->drq = false;
    n->full = false;
    n->end = false;
    if (held) {
        scsi_bus_acked(n->bus, atn(n));
    }
}

static void settle(ncr5380_t *n)
{
    const bool acked = (n->icr & ICR_ACK) != 0u && !target(n);
    bool asked;

    if (sel(n) && !bsy(n)) {
        (void)scsi_bus_select(n->bus, lines(n));
    } else if (!sel(n) && n->bus->selecting) {
        scsi_bus_selected(n->bus, atn(n));
    }
    if (acked && !n->was_acked) {
        scsi_bus_ack(n->bus, lines(n));
    } else if (!acked && n->was_acked) {
        scsi_bus_acked(n->bus, atn(n));
    }
    n->was_acked = acked;

    /* Each byte may bring the next one's REQ, or another phase. */
    hand(n);
    if (n->bus->req && !n->was_req && (n->mode & MODE_DMA) != 0u && !match(n)) {
        interrupt(n);
    }
    n->was_req = n->bus->req;

    if (!bsy(n) && (n->mode & MODE_MONITOR) != 0u) {
        n->busy_error = true;
        n->icr &= ICR_RST;
        leave_dma(n);
        if (n->was_bsy) {
            interrupt(n);
        }
    }
    n->was_bsy = bsy(n);

    asked = sel(n) && !bsy(n) && (lines(n) & n->enable) != 0u;
    if (asked && !n->was_asked) {
        interrupt(n);
    }
    n->was_asked = asked;

    n->moved(n->ctx);
}

void ncr5380_bus_moved(ncr5380_t *n)
{
    settle(n);
}

/* ------------------------------------------------------------------ */
/* The channel                                                         */
/* ------------------------------------------------------------------ */

static void last_byte(ncr5380_t *n)
{
    n->end = true;
    if ((n->mode & MODE_END_IRQ) != 0u) {
        interrupt(n);
    }
}

uint8_t ncr5380_take(ncr5380_t *n, bool last)
{
    const uint8_t v = n->idr;

    if (n->dma == NCR5380_RECEIVE && n->drq) {
        n->drq = false;
        if (last) {
            last_byte(n);
        }
        n->was_req = false;
        scsi_bus_acked(n->bus, atn(n));
        settle(n);
    }
    return v;
}

void ncr5380_give(ncr5380_t *n, uint8_t v, bool last)
{
    if (n->dma == NCR5380_SEND && n->drq) {
        n->drq = false;
        n->odr = v;
        n->full = true;
        if (last) {
            last_byte(n);
        }
        n->was_req = false;
        settle(n);
    }
}

/* ------------------------------------------------------------------ */
/* The registers                                                       */
/* ------------------------------------------------------------------ */

static void clear(ncr5380_t *n)
{
    n->odr = 0u;
    n->icr = 0u;
    n->mode = 0u;
    n->tcr = 0u;
    n->enable = 0u;
    n->idr = 0u;
    n->drq = false;
    n->busy_error = false;
    n->end = false;
    n->arbitrating = false;
    n->dma = NCR5380_IDLE;
    n->full = false;
    n->was_acked = false;
    n->was_req = false;
    n->was_bsy = false;
    n->was_asked = false;
}

void ncr5380_reset(ncr5380_t *n)
{
    clear(n);
    n->irq = false;
    n->moved(n->ctx);
}

static uint8_t parity(uint8_t v)
{
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return (v & 1u) ^ 1u; /* odd, with its bit */
}

uint8_t ncr5380_read(ncr5380_t *n, uint32_t reg)
{
    switch (reg) {
    case NCR5380_DATA:
        return lines(n);
    case NCR5380_INITIATOR:
        return n->icr | (n->arbitrating ? ICR_AIP : 0u);
    case NCR5380_MODE:
        return n->mode;
    case NCR5380_TARGET:
        return n->tcr;
    case NCR5380_BUS:
        return (uint8_t)((n->icr & ICR_RST) | (bsy(n) ? 0x40u : 0u) |
                         (phase(n) << 2) | (sel(n) ? 2u : 0u) | parity(lines(n)));
    case NCR5380_STATUS:
        return (uint8_t)((n->end ? 0x80u : 0u) | (n->drq ? 0x40u : 0u) |
                         (n->irq ? 0x10u : 0u) | (match(n) ? 8u : 0u) |
                         (n->busy_error ? 4u : 0u) | (atn(n) ? 2u : 0u) |
                         (n->was_acked || (n->dma == NCR5380_RECEIVE && n->drq)));
    case NCR5380_INPUT:
        return n->idr;
    default:
        n->irq = false;
        n->busy_error = false;
        settle(n);
        return 0u;
    }
}

static void write_mode(ncr5380_t *n, uint8_t v)
{
    if ((v & MODE_DMA) == 0u) {
        leave_dma(n);
    } else if (!bsy(n)) {
        v &= (uint8_t)~MODE_DMA;
    }
    if ((v & MODE_ARBITRATE) == 0u) {
        n->arbitrating = false;
    } else if (!bsy(n) && !sel(n)) {
        n->arbitrating = true; /* and won, there being nobody else */
    }
    n->mode = v;
}

static void start(ncr5380_t *n, uint8_t way)
{
    if ((n->mode & MODE_DMA) != 0u && !target(n)) {
        n->dma = way;
        n->drq = way == NCR5380_SEND;
        n->full = false;
        n->end = false;
    }
}

void ncr5380_write(ncr5380_t *n, uint32_t reg, uint8_t v)
{
    if ((n->icr & ICR_RST) != 0u && reg != NCR5380_INITIATOR) {
        return; /* held in reset by its own hand */
    }
    switch (reg) {
    case NCR5380_DATA:
        n->odr = v;
        break;
    case NCR5380_INITIATOR:
        if ((v & ICR_RST) != 0u) {
            if ((n->icr & ICR_RST) == 0u) {
                scsi_bus_reset(n->bus);
                clear(n);
                interrupt(n);
            }
            n->icr = ICR_RST;
        } else {
            n->icr = v & ICR_KEPT;
        }
        break;
    case NCR5380_MODE:
        write_mode(n, v);
        break;
    case NCR5380_TARGET:
        n->tcr = v & 15u;
        break;
    case NCR5380_BUS:
        n->enable = v;
        break;
    case NCR5380_STATUS:
        start(n, NCR5380_SEND);
        break;
    case NCR5380_INPUT: /* a target's receive */
        break;
    default:
        start(n, NCR5380_RECEIVE);
        break;
    }
    settle(n);
}
