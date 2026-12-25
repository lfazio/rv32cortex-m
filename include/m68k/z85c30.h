/* SPDX-License-Identifier: Apache-2.0 */
/*
 * z85c30.h - Zilog's Z85C30, the SCC: two serial channels, each with a baud
 * rate generator, three characters of receive FIFO and three sources of
 * interrupt.
 *
 * From Zilog's SCC/ESCC User's Manual. **Asynchronous modes alone**: in a
 * synchronous one (WR4's bits 3 and 2 clear: SDLC, which a LAN is) a
 * character that is written never leaves, and none arrives. The digital
 * phase-locked loop is no clock either, and the SDLC frame FIFO is not
 * there: RR6 and RR7 read as on the parts without it.
 *
 * Four places where the manual leaves a choice:
 *  - a source's IP goes when its enable does ("will never be set" without
 *    it says less);
 *  - a break is seen when it starts, not a character later;
 *  - RR2 of channel B has the status of the highest IP, one that is under
 *    service like another;
 *  - a new time constant counts from when it is written, not from the next
 *    time the counter is loaded.
 */
#ifndef Z85C30_H
#define Z85C30_H

#include "emu/emu_types.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { Z85C30_A = 0, Z85C30_B = 1 };

/* The inputs a program sees in RR0, by their bits there; `on` is a pin that
 * is low. */
enum {
    Z85C30_DCD = 0x08,
    Z85C30_SYNC = 0x10,
    Z85C30_CTS = 0x20,
};

/* What the /W//REQ pin asks a DMA channel for. */
typedef enum { Z85C30_IDLE, Z85C30_SEND, Z85C30_RECEIVE } z85c30_request_t;

#define Z85C30_NEVER UINT64_MAX
#define Z85C30_NO_VECTOR 0x100u
#define Z85C30_FIFO 3u

typedef struct {
    uint8_t wr[16];
    uint8_t pins;

    bool tx_full;
    uint8_t tx_data;
    bool tx_ip;
    bool tx_busy;
    uint8_t tx_char; /* leaving, and with what follows its start bit */
    uint32_t tx_line;
    uint64_t tx_end; /* NEVER: its clock is not running */
    bool eom;

    uint8_t data[Z85C30_FIFO]; /* the first is the exit, and keeps the last */
    uint8_t error[Z85C30_FIFO];
    uint8_t count;
    uint8_t latched; /* the parity and overrun errors that were read */
    bool locked; /* a special condition holds the one at the exit */
    bool first; /* the next character is one that interrupts     */
    uint64_t rx_next;

    bool breaking;
    bool changed; /* the break did while the latches were closed */
    bool closed; /* they are: the external interrupt is pending */
    uint8_t held;
    uint64_t zero_at; /* the baud rate counter is there, if that matters */
    uint64_t brg_from;
} z85c30_channel_t;

typedef struct {
    /* --- the machine's: set before z85c30_reset --- */
    uint64_t (*clock)(void *ctx); /* now, in PCLK's periods */
    void (*moved)(void *ctx); /* the outputs, or next(), may have changed */
    void (*tx)(void *ctx, uint32_t ch, uint8_t byte); /* or NULL */
    void *ctx;
    uint32_t pclk_hz;
    uint32_t rtxc_hz[2]; /* 0: nothing drives the pin */
    uint32_t trxc_hz[2]; /* by z85c30_set_trxc once it runs */

    z85c30_channel_t ch[2];
    uint8_t pointer;
    uint8_t vector;
    uint8_t wr9;
    uint8_t service; /* IUS, a bit a source as in RR3 */
} z85c30_t;

void z85c30_init(z85c30_t *z);
void z85c30_reset(z85c30_t *z);

/* The two addresses of a channel: D//C is `data`. */
uint8_t z85c30_read(z85c30_t *z, uint32_t ch, bool data);
void z85c30_write(z85c30_t *z, uint32_t ch, bool data, uint8_t v);

/* Everything up to now; and when something next happens by itself. */
void z85c30_run(z85c30_t *z);
uint64_t z85c30_next(const z85c30_t *z);

bool z85c30_irq(const z85c30_t *z);
/* Interrupt acknowledge: the vector, or NO_VECTOR where it gives none. */
uint32_t z85c30_iack(z85c30_t *z);
z85c30_request_t z85c30_request(const z85c30_t *z, uint32_t ch);

void z85c30_set_pin(z85c30_t *z, uint32_t ch, uint8_t pin, bool on);
void z85c30_set_trxc(z85c30_t *z, uint32_t ch, uint32_t hz);

/* A character from outside, well formed. Ask first: a receiver that is off,
 * full or still shifting the last one in loses it, as the wire would. */
bool z85c30_rx_ready(const z85c30_t *z, uint32_t ch);
void z85c30_rx(z85c30_t *z, uint32_t ch, uint8_t byte);

#ifdef __cplusplus
}
#endif

#endif /* Z85C30_H */
