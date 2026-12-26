/* SPDX-License-Identifier: Apache-2.0 */
/*
 * mos8520.h - the 8520 complex interface adapter: two ports of eight pins, two
 * timers of sixteen bits, a counter of 24 with an alarm, a shift register and
 * the interrupt that any of them makes. An Amiga has two.
 *
 * From the Amiga Hardware Reference Manual's appendix F (Commodore, third
 * edition), and the data sheet it repeats.
 *
 * Time is the machine's, in periods of the chip's clock (02, a tenth of an
 * Amiga's 7 MHz), and is asked for: the timers are worked out when somebody
 * looks. What counts other things -- the pin CNT, the pin TOD -- is told of
 * each. mos8520_next() says when the chip will next have something to say by
 * itself.
 */
#ifndef MOS8520_H
#define MOS8520_H

#include "emu/emu_types.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    MOS8520_PRA = 0,
    MOS8520_PRB,
    MOS8520_DDRA,
    MOS8520_DDRB,
    MOS8520_TALO,
    MOS8520_TAHI,
    MOS8520_TBLO,
    MOS8520_TBHI,
    MOS8520_TODLO,
    MOS8520_TODMID,
    MOS8520_TODHI,
    MOS8520_NONE,
    MOS8520_SDR,
    MOS8520_ICR,
    MOS8520_CRA,
    MOS8520_CRB,
    MOS8520_NREGS
};

/* The interrupt register's bits. */
#define MOS8520_TA 0x01u
#define MOS8520_TB 0x02u
#define MOS8520_ALARM 0x04u
#define MOS8520_SERIAL 0x08u
#define MOS8520_FLAG 0x10u
#define MOS8520_IR 0x80u /* read: it asks; written: set, and not clear */

#define MOS8520_NEVER UINT64_MAX

typedef struct {
    uint16_t latch;
    uint16_t count; /* while the clock does not move it */
    uint8_t cr; /* its control register, without the strobe */
    bool toggle; /* its output, in that mode */
    uint64_t zero_at; /* the period after its count is 0, by the clock */
} mos8520_timer_t;

typedef struct {
    /* --- the machine's: set before mos8520_init --- */
    uint64_t (*clock)(void *ctx); /* now, in its clock's periods */
    void (*irq)(void *ctx, bool on);
    void (*moved)(void *ctx); /* next() may be another; or NULL */
    /* Port `which`, 0 or 1, as it is seen from outside: a pin that is not
     * driven is high. Told when it changes. */
    void (*port)(void *ctx, uint32_t which, uint8_t pins);
    void (*strobe)(void *ctx); /* the pin PC: port B was read or written; or NULL */
    void (*sp)(void *ctx, bool high); /* the pin SP, open drain; or NULL */
    void *ctx;

    /* --- from outside --- */
    uint8_t pins[2]; /* the ports', where nothing drives them */
    bool cnt;
    bool sp_in;

    /* --- registers --- */
    uint8_t pr[2];
    uint8_t ddr[2];
    mos8520_timer_t t[2];
    uint32_t tod;
    uint32_t alarm;
    uint32_t tod_read; /* what is read, while it is held */
    bool tod_held;
    bool tod_stopped;
    uint8_t sdr;
    uint8_t icr;
    uint8_t mask;

    /* --- the shift register --- */
    uint8_t shift;
    uint8_t bits; /* half bits to go out, or bits that came in */
    bool sdr_full; /* it waits for the one that goes out */
    bool sp_out;

    uint8_t seen[2]; /* the ports as they were told of */
    bool irq_on;
    bool sp_seen;
} mos8520_t;

/* As it is after its reset, with `pins` high. */
void mos8520_init(mos8520_t *m);
void mos8520_reset(mos8520_t *m);

uint8_t mos8520_read(mos8520_t *m, uint32_t reg);
void mos8520_write(mos8520_t *m, uint32_t reg, uint8_t v);

/* The timers up to now. */
void mos8520_run(mos8520_t *m);
/* When run() will ask for an interrupt that nobody has seen, or NEVER. */
uint64_t mos8520_next(const mos8520_t *m);

/* The pins that are told of: TOD's rising edge, FLAG's falling one, CNT and SP
 * as they are from now on, where this chip does not drive them. */
void mos8520_tod(mos8520_t *m);
void mos8520_flag(mos8520_t *m);
void mos8520_cnt(mos8520_t *m, bool high);

#ifdef __cplusplus
}
#endif

#endif /* MOS8520_H */
