/* SPDX-License-Identifier: Apache-2.0 */
/*
 * mc68901.h - the MC68901 multi-function peripheral: four timers, eight
 * interrupt lines, a serial port, and a vectored interrupt controller for
 * all of them. It is the 68000 family's own companion chip, and the one
 * device both of this frontend's machines have -- the bare board, for a
 * clock, and the Atari ST, for nearly everything that interrupts.
 *
 * From the MC68901 data sheet (Motorola, January 1984). Where its text and
 * its figure 3-4 disagree on the sense of the vector register's S bit, the
 * text and figure 3-2 are followed: 1 is software end-of-interrupt.
 *
 * Time is the machine's. It is asked for in periods of the timer clock,
 * XTAL1, and the device works out what happened since it was last asked:
 * nothing here ticks. mc68901_next() says when it will next want an
 * interrupt, for a machine that wants to stop there.
 */
#ifndef MC68901_H
#define MC68901_H

#include "emu/emu_bus.h"
#include "emu/emu_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Registers, in address order: each is the odd byte of a word. */
enum {
    MC68901_GPIP = 0,
    MC68901_AER,
    MC68901_DDR,
    MC68901_IERA,
    MC68901_IERB,
    MC68901_IPRA,
    MC68901_IPRB,
    MC68901_ISRA,
    MC68901_ISRB,
    MC68901_IMRA,
    MC68901_IMRB,
    MC68901_VR,
    MC68901_TACR,
    MC68901_TBCR,
    MC68901_TCDCR,
    MC68901_TADR,
    MC68901_TBDR,
    MC68901_TCDR,
    MC68901_TDDR,
    MC68901_SCR,
    MC68901_UCR,
    MC68901_RSR,
    MC68901_TSR,
    MC68901_UDR,
    MC68901_NREGS
};
#define MC68901_SIZE 0x30u

/* Interrupt channels, the lowest in priority first (table 3-1). */
enum {
    MC68901_CH_I0 = 0,
    MC68901_CH_I1,
    MC68901_CH_I2,
    MC68901_CH_I3,
    MC68901_CH_TD,
    MC68901_CH_TC,
    MC68901_CH_I4,
    MC68901_CH_I5,
    MC68901_CH_TB,
    MC68901_CH_TX_ERROR,
    MC68901_CH_TX_EMPTY,
    MC68901_CH_RX_ERROR,
    MC68901_CH_RX_FULL,
    MC68901_CH_TA,
    MC68901_CH_I6,
    MC68901_CH_I7,
    MC68901_CHANNELS
};

#define MC68901_VR_S 0x08u /* software end-of-interrupt */

#define MC68901_RSR_BF 0x80u
#define MC68901_RSR_OE 0x40u
#define MC68901_RSR_SS 0x02u
#define MC68901_RSR_RE 0x01u
#define MC68901_TSR_BE 0x80u
#define MC68901_TSR_UE 0x40u
#define MC68901_TSR_END 0x10u
#define MC68901_TSR_TE 0x01u

#define MC68901_SPURIOUS 24u /* what a 68000 takes when nothing answers */
#define MC68901_NEVER UINT64_MAX

typedef struct {
    uint8_t mode;     /* TxCR: 0 stopped, 1-7 delay, 8 events, 9-15 pulse */
    uint8_t data;     /* TxDR, what is reloaded; 0 is 256                 */
    uint16_t count;   /* 1 to 256, while the prescaler is not running     */
    bool running;     /* it is, and `zero_at` is the next time-out        */
    bool out;         /* TxO, which toggles there                         */
    uint64_t zero_at;
} mc68901_timer_t;

typedef struct {
    /* --- the machine's: set before mc68901_reset --- */
    uint64_t (*clock)(void *ctx);           /* now, in XTAL1 periods        */
    void (*irq)(void *ctx, bool on);        /* the IRQ output               */
    void (*moved)(void *ctx);               /* next() may be sooner; or NULL */
    void (*tx)(void *ctx, uint8_t byte);    /* a character left; or NULL    */
    void *ctx;

    /* --- inputs --- */
    uint8_t pins; /* I0 to I7 as they are driven from outside */
    bool tai;
    bool tbi;

    /* --- registers --- */
    uint8_t gpdr;
    uint8_t aer;
    uint8_t ddr;
    uint8_t vr;
    uint16_t ier;
    uint16_t ipr;
    uint16_t isr;
    uint16_t imr;
    mc68901_timer_t t[4]; /* A, B, C, D */
    uint8_t scr;
    uint8_t ucr;
    uint8_t rsr;
    uint8_t tsr;
    uint8_t rx_data;
    uint8_t tx_data;

    /* --- the serial port's shift registers --- */
    bool rx_lost; /* a character came with the buffer full: OE when read */
    uint64_t rx_next;
    bool tx_busy;
    uint8_t tx_shift;
    uint64_t tx_end;

    bool irq_on;
} mc68901_t;

/* `pins` high and everything else as RESET leaves it. The four callbacks
 * and their context are the caller's to set, before or after. */
void mc68901_init(mc68901_t *m);
/* The RESET pin: registers clear, but the timers' data, the serial data
 * and the vector register's own value. */
void mc68901_reset(mc68901_t *m);

uint8_t mc68901_read(mc68901_t *m, uint32_t reg);
void mc68901_write(mc68901_t *m, uint32_t reg, uint8_t v);

/* The registers as the machine's memory map has them, from offset 1. */
extern const emu_dev_ops_t mc68901_dev_ops;

/* An input line's level. */
void mc68901_set_input(mc68901_t *m, uint32_t line, bool high);
/* The timers' own inputs, for event counting and pulse measurement. */
void mc68901_set_tai(mc68901_t *m, bool high);
void mc68901_set_tbi(mc68901_t *m, bool high);

/*
 * How long timer B's input may be left alone: the edge to be told of in
 * time -- for the others may as well come late, as long as each comes
 * before anything else is asked of the device -- and which of them, 1 for
 * the next. MC68901_EDGE_NONE when none can move the interrupt output.
 */
typedef enum {
    MC68901_EDGE_NONE,
    MC68901_EDGE_RISE,
    MC68901_EDGE_FALL,
    MC68901_EDGE_EITHER,
} mc68901_edge_t;
mc68901_edge_t mc68901_tbi_wants(const mc68901_t *m, uint32_t *nth);

/* Everything up to now. The machine calls it at next(). */
void mc68901_run(mc68901_t *m);
/* When the interrupt output may next go on by itself, or NEVER. */
uint64_t mc68901_next(const mc68901_t *m);
/* Interrupt acknowledge: the vector, or MC68901_SPURIOUS. */
uint32_t mc68901_iack(mc68901_t *m);

/* A character arrived. Ask first: a receiver that is off, full or still
 * shifting the last one in loses it, as the wire would. */
bool mc68901_rx_ready(const mc68901_t *m);
void mc68901_rx(mc68901_t *m, uint8_t byte);

/* A channel's name, for reports. */
const char *mc68901_channel_name(uint32_t ch);

#ifdef __cplusplus
}
#endif

#endif /* MC68901_H */
