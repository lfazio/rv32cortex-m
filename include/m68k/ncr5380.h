/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ncr5380.h - the NCR 5380 SCSI bus controller: a latch for each wire of
 * the bus, and a little logic for what is too quick for a program -- the
 * handshake of a DMA transfer, the arbitration, and noticing that the
 * phase changed or that the target went away.
 *
 * From NCR's data sheet. It has no clock, and neither has this: each write
 * is worked out to the end, and what takes time is the target's
 * (scsi_bus_t::wait_us) or the DMA channel's. As an initiator; nothing on
 * the bus would select it as a target.
 *
 * Two places where the sheet leaves a choice:
 *  - a DMA send whose end the channel says (EOP) finishes the handshake of
 *    its last byte. Section 8.2 has the phase's change interrupt then, and
 *    10.3 has ACK stay until another byte comes or the mode is left;
 *  - the loss of BSY interrupts once, though its status bit comes back for
 *    as long as BSY is off and watched.
 */
#ifndef NCR5380_H
#define NCR5380_H

#include "scsi_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Registers, as they are read; written, the first is the output data, 4 to
 * 7 the select enable and the three that start a transfer. */
enum {
    NCR5380_DATA = 0,
    NCR5380_INITIATOR,
    NCR5380_MODE,
    NCR5380_TARGET,
    NCR5380_BUS,
    NCR5380_STATUS,
    NCR5380_INPUT,
    NCR5380_RESET,
    NCR5380_NREGS
};

/* What a write to one of the last three started. */
enum { NCR5380_IDLE = 0, NCR5380_SEND, NCR5380_RECEIVE };

typedef struct {
    /* the machine's */
    scsi_bus_t *bus;
    /* IRQ, DRQ, or something the bus waits for, may have changed. */
    void (*moved)(void *ctx);
    void *ctx;

    uint8_t odr;
    uint8_t icr; /* what was asked: no status bits */
    uint8_t mode;
    uint8_t tcr;
    uint8_t enable;
    uint8_t idr;

    bool irq;
    bool drq;
    bool busy_error;
    bool end; /* of DMA */
    bool arbitrating;

    uint8_t dma;
    bool full; /* a send has a byte the target has not asked for */

    /* the wires as they were, for the edges */
    bool was_acked;
    bool was_req;
    bool was_bsy;
    bool was_asked;
} ncr5380_t;

/* The RESET pin. */
void ncr5380_reset(ncr5380_t *n);
uint8_t ncr5380_read(ncr5380_t *n, uint32_t reg);
void ncr5380_write(ncr5380_t *n, uint32_t reg, uint8_t v);

/* The DMA channel's side, while drq: a byte, and whether it is the last. */
uint8_t ncr5380_take(ncr5380_t *n, bool last);
void ncr5380_give(ncr5380_t *n, uint8_t v, bool last);

/* The bus moved by itself: after scsi_bus_go. */
void ncr5380_bus_moved(ncr5380_t *n);

#ifdef __cplusplus
}
#endif

#endif /* NCR5380_H */
