/* SPDX-License-Identifier: Apache-2.0 */
/*
 * wd33c93.h - the Western Digital WD33C93A SCSI bus controller, behind two
 * addresses: one that takes a register's number and gives the auxiliary
 * status, and one for the register.
 *
 * Unlike the 5380 (ncr5380.h) it is told what to do and not how: select a
 * target, move so many bytes, or the whole of a command in one, and an
 * interrupt with a status says how that went. From Western Digital's data
 * sheet (WD33C93A Data Sheet and Application Notes, November 1990).
 *
 * As an initiator, on a bus with no other: nothing selects it, and a target
 * here never lets go in the middle of a command, so what the sheet has about
 * being selected, and about a target that comes back, is not here. Neither
 * is Translate Address, which is refused as an invalid command. There is no
 * parity error. The twelve bytes of its FIFO cannot be seen: a byte goes
 * straight between the host and the bus.
 */
#ifndef WD33C93_H
#define WD33C93_H

#include "scsi_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The registers that have more than one use here. */
enum {
    WD33C93_OWN_ID = 0x00,
    WD33C93_CONTROL = 0x01,
    WD33C93_TIMEOUT = 0x02,
    WD33C93_CDB = 0x03, /* twelve of them */
    WD33C93_LUN = 0x0F,
    WD33C93_PHASE = 0x10, /* of a combination command */
    WD33C93_SYNC = 0x11,
    WD33C93_COUNT = 0x12, /* three bytes */
    WD33C93_TO = 0x15,
    WD33C93_FROM = 0x16,
    WD33C93_STATUS = 0x17,
    WD33C93_COMMAND = 0x18,
    WD33C93_NREGS,
    WD33C93_DATA = WD33C93_NREGS,
    WD33C93_AUXILIARY = 0x1F
};

/* The auxiliary status. */
#define WD33C93_INT 0x80u
#define WD33C93_LCI 0x40u /* the last command was ignored */
#define WD33C93_BSY 0x20u
#define WD33C93_DBR 0x01u

typedef struct {
    /* the machine's */
    scsi_bus_t *bus;
    /* INTRQ, DRQ or what is waited for may have changed. */
    void (*moved)(void *ctx);
    void *ctx;
    uint32_t khz; /* its clock */

    /* This many microseconds, or 0, until wd33c93_go: its own time, or its
     * target's (scsi_bus_t::wait_us, which is part of this). */
    uint32_t wait_us;
    bool irq;
    bool drq; /* wd33c93_take or wd33c93_give may be called */

    uint8_t reg[WD33C93_NREGS];
    uint8_t address;
    uint8_t data; /* the last byte that came */
    bool ignored;
    bool advanced; /* the three that a reset has from the own ID register, */
    uint8_t divisor; /* which has another use after it */
    uint8_t own;

    uint8_t command; /* the one of level II that runs, or 0 */
    uint8_t own_wait; /* what of its own wait_us is for */
    uint8_t says; /* the status that comes after it */
    uint32_t left; /* bytes to move */
    bool started; /* a transfer, in this phase: */
    uint8_t phase;
    bool ready; /* a byte is wanted, or is there */

    bool connected;
    bool atn;
    bool held; /* ACK stays, after a message */
    bool told; /* that the target asks for `phase` */
} wd33c93_t;

/* The pin MR. */
void wd33c93_reset(wd33c93_t *w);
/* A0 low: the auxiliary status, and which register comes next. */
uint8_t wd33c93_status(const wd33c93_t *w);
void wd33c93_select(wd33c93_t *w, uint8_t reg);
/* A0 high: that register, and the next one after it. */
uint8_t wd33c93_read(wd33c93_t *w);
void wd33c93_write(wd33c93_t *w, uint8_t v);
/* What it waited for is over. */
void wd33c93_go(wd33c93_t *w);

/* DACK, with DRQ: a byte that came from the bus, or one for it. */
uint8_t wd33c93_take(wd33c93_t *w);
void wd33c93_give(wd33c93_t *w, uint8_t v);
/* Which way DRQ asks: is it for a byte to the bus? */
bool wd33c93_sends(const wd33c93_t *w);
/* How long a byte of data takes, as the registers have it. */
uint32_t wd33c93_byte_ns(const wd33c93_t *w);

#ifdef __cplusplus
}
#endif

#endif /* WD33C93_H */
