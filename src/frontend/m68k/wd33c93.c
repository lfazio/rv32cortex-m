/* SPDX-License-Identifier: Apache-2.0 */
/*
 * wd33c93.c - the WD33C93A SCSI bus controller; see wd33c93.h. The numbers in
 * brackets are the sections of its data sheet.
 */
#include "m68k/wd33c93.h"

#include <string.h>

/* The commands (7.1), without bit 7: one byte only. */
enum {
    RESET = 0x00,
    ABORT = 0x01,
    ASSERT_ATN = 0x02,
    NEGATE_ACK = 0x03,
    DISCONNECT = 0x04,
    RESELECT = 0x05,
    SELECT_ATN = 0x06,
    SELECT = 0x07,
    SELECT_ATN_TRANSFER = 0x08,
    SELECT_TRANSFER = 0x09,
    RESELECT_RECEIVE = 0x0A,
    RESELECT_SEND = 0x0B,
    WAIT_FOR_SELECT = 0x0C,
    SET_IDI = 0x0F,
    TRANSFER = 0x20,
};
#define ONE_BYTE 0x80u

/* The SCSI status (6.2.19); the last four with the phase added. */
#define SAYS_RESET 0x00u
#define SAYS_SELECTED 0x11u
#define SAYS_ALL_DONE 0x16u
#define SAYS_MESSAGE_HELD 0x20u
#define SAYS_SELECT_ABORTED 0x22u
#define SAYS_INVALID 0x40u
#define SAYS_BUS_LOST 0x41u
#define SAYS_TIMEOUT 0x42u
#define SAYS_BUS_FREE 0x85u
#define SAYS_DONE 0x18u
#define SAYS_ABORTED 0x28u
#define SAYS_UNEXPECTED 0x48u
#define SAYS_WANTED 0x88u

/* The control register. */
#define DMA_MODES 0xE0u
#define EDI 0x08u
#define IDI 0x04u

#define ADVANCED 0x08u /* of the own ID */
#define TO_IN 0x40u    /* of the destination's: the data should come in */

/* What it waits for by itself. */
enum { NOTHING = 0, AN_ANSWER, TO_SAY };

/* Arbitration and selection with a target that is quick, and how long after
 * something happened the interrupt says so: neither is in the sheet but as
 * the bus's own delays, and "within seven microseconds" of a command. */
#define SELECT_US 10u
#define SAY_US 5u

/* ------------------------------------------------------------------ */
/* What can be seen                                                    */
/* ------------------------------------------------------------------ */

static uint32_t count_of(const wd33c93_t *w)
{
    const uint8_t *const p = &w->reg[WD33C93_COUNT];

    return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
}

static void set_count(wd33c93_t *w, uint32_t n)
{
    w->reg[WD33C93_COUNT] = (uint8_t)(n >> 16);
    w->reg[WD33C93_COUNT + 1] = (uint8_t)(n >> 8);
    w->reg[WD33C93_COUNT + 2] = (uint8_t)n;
}

static bool in_data(const wd33c93_t *w)
{
    return w->phase == SCSI_DATA_IN || w->phase == SCSI_DATA_OUT;
}

static void moved(wd33c93_t *w)
{
    if (w->own_wait == NOTHING) {
        w->wait_us = w->bus->wait_us;
    }
    w->drq = w->ready && in_data(w) && (w->reg[WD33C93_CONTROL] & DMA_MODES) != 0u;
    if (w->moved != NULL) {
        w->moved(w->ctx);
    }
}

/* The command is over, or something happened: an interrupt, in a moment. */
static void say_after(wd33c93_t *w, uint8_t status, uint32_t us)
{
    w->ready = false;
    w->says = status;
    w->own_wait = TO_SAY;
    w->wait_us = us;
}

static void say(wd33c93_t *w, uint8_t status)
{
    say_after(w, status, SAY_US);
}

/* One of the four that end in the phase the target asks for. */
static void say_phase(wd33c93_t *w, uint8_t group)
{
    w->phase = w->bus->phase;
    w->told = true;
    say(w, group | w->phase);
}

static void lost(wd33c93_t *w, uint8_t status)
{
    w->connected = false;
    w->held = false;
    w->atn = false;
    w->told = false;
    say(w, status);
}

/* ------------------------------------------------------------------ */
/* One byte over the bus                                               */
/* ------------------------------------------------------------------ */

static void send(wd33c93_t *w, uint8_t v)
{
    scsi_bus_ack(w->bus, v);
    scsi_bus_acked(w->bus, w->atn);
}

static uint8_t receive(wd33c93_t *w, bool hold)
{
    w->data = w->bus->data;
    scsi_bus_ack(w->bus, 0u);
    w->held = hold;
    if (!hold) {
        scsi_bus_acked(w->bus, w->atn);
    }
    return w->data;
}

static void let_ack_go(wd33c93_t *w)
{
    if (w->held) {
        w->held = false;
        scsi_bus_acked(w->bus, w->atn);
    }
}

/* ------------------------------------------------------------------ */
/* The commands of level II: a step, and is there another?             */
/* ------------------------------------------------------------------ */

/* No command: what the target does is told all the same (7.5.6). */
static bool idle(wd33c93_t *w)
{
    if (!w->connected) {
        return false;
    }
    if (!w->bus->bsy) {
        lost(w, SAYS_BUS_FREE);
    } else if (w->bus->req && !(w->told && w->phase == w->bus->phase)) {
        say_phase(w, SAYS_WANTED);
    }
    return false;
}

/* The byte is wanted, or there: the host's turn. */
static bool offer(wd33c93_t *w)
{
    w->started = true;
    w->phase = w->bus->phase;
    w->ready = true;
    return false;
}

/* Transfer Info: so many bytes of whatever the target asks for (7.5.6). */
static bool transfer(wd33c93_t *w)
{
    if (!w->bus->bsy) {
        lost(w, SAYS_BUS_LOST);
    } else if (w->bus->req && !w->ready) {
        if (w->left == 0u) {
            set_count(w, 0u);
            say_phase(w, SAYS_DONE);
        } else if (w->started && w->phase != w->bus->phase) {
            set_count(w, w->left);
            say_phase(w, SAYS_UNEXPECTED);
        } else {
            return offer(w);
        }
    }
    return false;
}

/* A command's length by its group; of those the standard leaves open, what
 * the host has said if the features are on (7.3.2). */
static uint32_t cdb_length(const wd33c93_t *w)
{
    static const uint8_t k_length[8] = {6u, 10u, 0u, 0u, 0u, 12u, 0u, 0u};
    const uint32_t known = k_length[w->reg[WD33C93_CDB] >> 5];
    const uint32_t told = w->reg[WD33C93_OWN_ID] & 15u;

    if (known != 0u) {
        return known;
    }
    return (w->advanced && told <= 12u) ? told : 6u;
}

/* Is it data, and the data that was expected? */
static bool good_data(const wd33c93_t *w)
{
    const bool in = w->bus->phase == SCSI_DATA_IN;

    return w->left != 0u && (in || w->bus->phase == SCSI_DATA_OUT) &&
           (!w->advanced || in == ((w->reg[WD33C93_TO] & TO_IN) != 0u));
}

/*
 * Select And Transfer, once there is a target (7.6.1). The phase register
 * says how far it is, in the sheet's numbers, and it goes on from what the
 * host puts there.
 */
static bool all_of_it(wd33c93_t *w)
{
    uint8_t *const at = &w->reg[WD33C93_PHASE];
    const uint8_t phase = w->bus->phase;
    const bool edi = (w->reg[WD33C93_CONTROL] & EDI) != 0u;

    if (!w->bus->bsy) {
        lost(w, (*at == 0x60u) ? SAYS_ALL_DONE : SAYS_BUS_LOST);
        return false;
    }
    if (!w->bus->req || w->ready) {
        return false;
    }
    if (*at < 0x20u && w->command == SELECT_ATN_TRANSFER) {
        if (phase == SCSI_MESSAGE_OUT) {
            w->atn = false;
            send(w, (uint8_t)(0x80u | (w->reg[WD33C93_FROM] >> 7 & 1u) << 6 |
                              (w->reg[WD33C93_LUN] & 7u)));
            *at = 0x20u;
            return true;
        }
    } else if (*at < 0x30u + cdb_length(w)) {
        if (phase == SCSI_COMMAND) {
            *at = (*at < 0x30u) ? 0x30u : *at;
            send(w, w->reg[WD33C93_CDB + (*at & 15u)]);
            ++*at;
            return true;
        }
    } else if (*at < 0x46u && w->left != 0u) {
        if (good_data(w)) {
            return offer(w);
        }
    } else if (*at < 0x50u) {
        if (phase == SCSI_STATUS) {
            w->reg[WD33C93_LUN] = receive(w, false);
            *at = 0x50u;
            return true;
        }
    } else if (*at < 0x60u && phase == SCSI_MESSAGE_IN && w->bus->data == 0u) {
        (void)receive(w, false);
        *at = 0x60u;
        if (!edi) {
            say(w, SAYS_ALL_DONE);
        }
        return edi;
    } else if (*at < 0x60u && phase == SCSI_MESSAGE_IN) {
        (void)receive(w, true); /* for the host to look at */
        say_phase(w, SAYS_UNEXPECTED);
        return false;
    } else if (*at == 0x60u) { /* it goes on, with a linked command */
        say(w, SAYS_ALL_DONE);
        return false;
    }
    set_count(w, w->left);
    say_phase(w, SAYS_UNEXPECTED);
    return false;
}

static bool step(wd33c93_t *w)
{
    if (w->own_wait != NOTHING || w->irq) {
        return false; /* one thing at a time */
    }
    switch (w->command) {
    case 0u:
        return idle(w);
    case TRANSFER:
        return transfer(w);
    case SELECT_ATN_TRANSFER:
    case SELECT_TRANSFER:
        return w->connected && all_of_it(w);
    default:
        return false; /* it selects, and nobody has answered */
    }
}

static void run(wd33c93_t *w)
{
    while (step(w)) {
    }
    moved(w);
}

/* A byte has gone or come. */
static void one_less(wd33c93_t *w)
{
    w->ready = false;
    w->left--;
    if (w->command != TRANSFER && w->left == 0u) {
        w->reg[WD33C93_PHASE] = 0x46u;
        set_count(w, 0u);
    }
}

static uint8_t take(wd33c93_t *w)
{
    uint8_t v = w->data;

    if (w->ready && (w->phase & SCSI_IO) != 0u) {
        const bool last = w->phase == SCSI_MESSAGE_IN && w->left == 1u;

        one_less(w);
        v = receive(w, last);
        if (last) { /* the host may want to refuse it */
            set_count(w, 0u);
            w->told = false;
            say(w, SAYS_MESSAGE_HELD);
        }
        run(w); /* which may have the status come, over it */
    }
    return v;
}

static void give(wd33c93_t *w, uint8_t v)
{
    if (w->ready && (w->phase & SCSI_IO) == 0u) {
        if (w->phase == SCSI_MESSAGE_OUT && w->left == 1u) {
            w->atn = false;
        }
        one_less(w);
        send(w, v);
        run(w);
    }
}

/* ------------------------------------------------------------------ */
/* Taking a command                                                    */
/* ------------------------------------------------------------------ */

/* Eight times ten to the fourth over the clock, for each of the timeout's
 * (6.2.5); 0 of them is for ever. */
static uint32_t timeout_us(const wd33c93_t *w)
{
    return w->reg[WD33C93_TIMEOUT] * (80000000u / w->khz);
}

static void select_one(wd33c93_t *w, uint8_t command)
{
    const uint8_t to = w->reg[WD33C93_TO] & 7u;

    w->command = command;
    w->atn = command == SELECT_ATN || command == SELECT_ATN_TRANSFER;
    w->reg[WD33C93_PHASE] = 0u;
    if (w->bus->bsy || command == WAIT_FOR_SELECT) {
        return; /* the bus is never free; or this never happens */
    }
    if (command != RESELECT && command != RESELECT_RECEIVE && command != RESELECT_SEND &&
        to != w->own) {
        scsi_bus_select(w->bus, (uint8_t)(1u << to | 1u << w->own));
    }
    if (w->bus->bsy) {
        w->own_wait = AN_ANSWER;
        w->wait_us = SELECT_US;
    } else if (timeout_us(w) != 0u) {
        say_after(w, SAYS_TIMEOUT, timeout_us(w));
    }
}

static void software_reset(wd33c93_t *w)
{
    const uint8_t own = w->reg[WD33C93_OWN_ID];

    memset(&w->reg[1], 0, sizeof(w->reg) - 1u);
    w->advanced = (own & ADVANCED) != 0u;
    w->divisor = (uint8_t)(2u + (own >> 6 & 3u));
    w->own = own & 7u;
    w->command = 0u;
    w->irq = false;
    w->ignored = false;
    w->connected = false;
    w->atn = false;
    w->told = false;
    let_ack_go(w);
    say(w, SAYS_RESET | (w->advanced ? 1u : 0u));
}

static void abort_it(wd33c93_t *w)
{
    if (w->connected) {
        if (w->command != 0u) {
            set_count(w, w->left);
        }
        say_phase(w, SAYS_ABORTED);
    } else if (w->own_wait != AN_ANSWER) { /* else it has a target after all */
        say(w, SAYS_SELECT_ABORTED);
    }
}

static void obey(wd33c93_t *w, uint8_t v)
{
    const uint8_t command = v & (uint8_t)~ONE_BYTE;

    if (command == RESET) {
        software_reset(w);
        return;
    }
    if (w->irq || (w->own_wait == TO_SAY && w->command == 0u)) {
        w->ignored = true; /* there is something to be read first */
        return;
    }
    w->ignored = false;
    switch (command) { /* those of level I, at any time */
    case ABORT:
        abort_it(w);
        return;
    case ASSERT_ATN:
        w->atn = w->connected;
        return;
    case NEGATE_ACK:
        let_ack_go(w);
        return;
    case DISCONNECT:
        let_ack_go(w);
        w->command = 0u;
        w->own_wait = NOTHING;
        w->ready = false;
        w->connected = false;
        w->atn = false;
        w->told = false;
        return;
    case SET_IDI:
        w->reg[WD33C93_CONTROL] |= IDI;
        return;
    default:
        break;
    }
    if (w->command != 0u) {
        return; /* "unpredictable" (7.2) */
    }
    w->started = false;
    w->left = count_of(w);
    if (command == TRANSFER && w->connected) {
        w->command = TRANSFER;
        if ((v & ONE_BYTE) != 0u || w->left == 0u) {
            w->left = 1u;
        }
    } else if (command >= RESELECT && command <= WAIT_FOR_SELECT && !w->connected) {
        select_one(w, command);
    } else if (command == SELECT_ATN_TRANSFER || command == SELECT_TRANSFER) {
        w->command = command; /* it goes on */
        let_ack_go(w);
    } else {
        say(w, SAYS_INVALID);
    }
}

/* ------------------------------------------------------------------ */
/* The pins                                                            */
/* ------------------------------------------------------------------ */

void wd33c93_reset(wd33c93_t *w)
{
    w->reg[WD33C93_OWN_ID] = 0u;
    w->reg[WD33C93_FROM] &= 15u;
    {
        uint8_t kept[WD33C93_NREGS];

        memcpy(kept, w->reg, sizeof(kept));
        software_reset(w);
        memcpy(w->reg, kept, sizeof(kept));
    }
    w->reg[WD33C93_STATUS] = 0u;
    moved(w);
}

uint8_t wd33c93_status(const wd33c93_t *w)
{
    return (uint8_t)((w->irq ? WD33C93_INT : 0u) | (w->ignored ? WD33C93_LCI : 0u) |
                     ((w->command != 0u) ? WD33C93_BSY : 0u) |
                     ((w->ready && !w->drq) ? WD33C93_DBR : 0u));
}

void wd33c93_select(wd33c93_t *w, uint8_t reg)
{
    w->address = reg;
}

/* All but three of them move on to the next (6.2.2). */
static uint8_t which(wd33c93_t *w)
{
    const uint8_t reg = w->address;

    if (reg != WD33C93_COMMAND && reg != WD33C93_DATA && reg != WD33C93_AUXILIARY) {
        w->address++;
    }
    return reg;
}

uint8_t wd33c93_read(wd33c93_t *w)
{
    const uint8_t reg = which(w);

    switch (reg) {
    case WD33C93_STATUS:
        if (w->irq) {
            const uint8_t v = w->reg[reg];

            w->irq = false;
            run(w);
            return v;
        }
        return w->reg[reg];
    case WD33C93_DATA:
        return w->drq ? w->data : take(w);
    case WD33C93_AUXILIARY:
        return wd33c93_status(w);
    default:
        return (reg < WD33C93_NREGS) ? w->reg[reg] : 0xFFu;
    }
}

void wd33c93_write(wd33c93_t *w, uint8_t v)
{
    const uint8_t reg = which(w);

    if (reg == WD33C93_DATA) {
        if (!w->drq) {
            give(w, v);
        }
    } else if (reg < WD33C93_NREGS && reg != WD33C93_STATUS) {
        w->reg[reg] = v;
        if (reg == WD33C93_COMMAND) {
            obey(w, v);
            run(w);
        }
    }
}

void wd33c93_go(wd33c93_t *w)
{
    const uint8_t what = w->own_wait;

    w->own_wait = NOTHING;
    w->wait_us = 0u;
    if (what == NOTHING) {
        scsi_bus_go(w->bus);
    } else if (what == AN_ANSWER) {
        scsi_bus_selected(w->bus, w->atn);
        w->connected = true;
        w->reg[WD33C93_PHASE] = 0x10u;
        if (w->command == SELECT_ATN || w->command == SELECT) {
            say(w, SAYS_SELECTED);
        }
    } else {
        w->reg[WD33C93_STATUS] = w->says;
        w->irq = true;
        w->command = 0u;
    }
    run(w);
}

uint8_t wd33c93_take(wd33c93_t *w)
{
    return w->drq ? take(w) : w->data;
}

void wd33c93_give(wd33c93_t *w, uint8_t v)
{
    if (w->drq) {
        give(w, v);
    }
}

bool wd33c93_sends(const wd33c93_t *w)
{
    return w->phase == SCSI_DATA_OUT;
}

/* The transfer period, in half periods of the clock over its divisor
 * (6.2.15). */
uint32_t wd33c93_byte_ns(const wd33c93_t *w)
{
    static const uint8_t k_cycles[8] = {8u, 8u, 2u, 3u, 4u, 5u, 6u, 7u};

    return k_cycles[w->reg[WD33C93_SYNC] >> 4 & 7u] * (w->divisor * (500000000u / w->khz)) /
           1000u;
}
