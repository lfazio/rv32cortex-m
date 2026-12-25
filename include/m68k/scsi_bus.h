/* SPDX-License-Identifier: Apache-2.0 */
/*
 * scsi_bus.h - a SCSI bus with disks on it, as a controller chip sees one:
 * the wires a target drives, and what it does as the initiator moves its
 * own.
 *
 * The machines of this frontend with a hard disk each have another chip to
 * reach it (ncr5380.h is one), and behind it the same bus and the same
 * disks. So a disk here is a target that is selected, takes a command a
 * byte at a time and says what it wants next by its phase, and not a
 * function that reads sectors.
 *
 * ANSI X3.131-1986 and its common command set, with the ten-byte commands
 * and the sense data SCSI-2 has: one unit a target, blocks of 512 bytes,
 * no disconnection, no parity error, no linked command.
 */
#ifndef SCSI_BUS_H
#define SCSI_BUS_H

#include "emu/emu_machine.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The phases, as MSG, C/D and I/O are on the bus. */
enum {
    SCSI_DATA_OUT = 0,
    SCSI_DATA_IN = 1,
    SCSI_COMMAND = 2,
    SCSI_STATUS = 3,
    SCSI_MESSAGE_OUT = 6,
    SCSI_MESSAGE_IN = 7,
};
#define SCSI_IO 1u
#define SCSI_CD 2u
#define SCSI_MSG 4u

#define SCSI_BLOCK 512u
#define SCSI_IDS 8u

typedef struct {
    emu_media_t media; /* no data: nothing has this address */
    bool attention; /* it was reset, and has not said so yet */
    uint8_t key; /* its sense, for REQUEST SENSE */
    uint8_t code; /* the additional code; its qualifier is 0 always */
    uint32_t where; /* the block of the error, if it is about one */
    bool located;
} scsi_disk_t;

typedef struct {
    scsi_disk_t disk[SCSI_IDS];

    /* the target's wires */
    bool bsy;
    bool req;
    uint8_t phase;
    uint8_t data; /* while I/O is on */

    /* It wants this many microseconds, or 0: scsi_bus_go after that. */
    uint32_t wait_us;

    /* the one that is selected, and what it is doing */
    uint8_t id;
    bool selecting; /* SEL is still there */
    uint8_t lun;
    bool identified; /* a message said which unit, not the command */
    uint8_t status;
    uint8_t message;
    uint8_t next; /* the phase to come after the wait */
    uint8_t command[10];
    uint32_t have; /* bytes of it, or of a message */
    uint8_t *at; /* what the data phase reads or writes */
    uint32_t left;
    uint32_t sectors; /* to count, once they have gone */
    uint8_t buffer[256];

    /* The machine is about to write on it; or NULL. */
    void (*written)(void *ctx, const emu_media_t *disk);
    void *ctx;

    uint64_t read; /* sectors */
    uint64_t wrote;
} scsi_bus_t;

/* Nothing selected, and the disks as they are when switched on. The media
 * and `written` are the caller's, and kept. */
void scsi_bus_init(scsi_bus_t *b);
/* RST. */
void scsi_bus_reset(scsi_bus_t *b);
/* SEL is on and BSY off, with these addresses on the data lines: one of
 * them may answer, with BSY. */
void scsi_bus_select(scsi_bus_t *b, uint8_t ids);
/* SEL has gone: the target goes on. */
void scsi_bus_selected(scsi_bus_t *b, bool atn);
/* ACK rises, answering REQ, with this on the data lines; and falls. */
void scsi_bus_ack(scsi_bus_t *b, uint8_t data);
void scsi_bus_acked(scsi_bus_t *b, bool atn);
/* What it waited for is over. */
void scsi_bus_go(scsi_bus_t *b);

#ifdef __cplusplus
}
#endif

#endif /* SCSI_BUS_H */
