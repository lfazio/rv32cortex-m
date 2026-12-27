/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_pins.h - the pins of the part a frontend is, seen from outside it.
 *
 * A frontend whose guests drive port pins of their own part has nowhere to
 * put them: the passthrough window gives a guest the host's peripherals, and
 * an RH850's program knows nothing of an STM32's GPIO. So the frontend's
 * port controller works out what each of its pins does and says it here, and
 * the platform makes of it what it can: a pin of the board, a line on a
 * wire. The names are the guest part's own.
 *
 * A pin is an output that drives a level, an output that does not (an open
 * drain let go), or no output, which a resistor may pull. That is all there
 * is: how it came to be so -- an inverted output, an error that turned it
 * off -- is the frontend's.
 */
#ifndef EMU_PINS_H
#define EMU_PINS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What the sixteen pins of a bank do, a bit a pin. */
typedef struct emu_pin_state {
    uint16_t out; /* outputs                                             */
    uint16_t driven; /* and of those, the ones that drive the pin          */
    uint16_t level; /* the level those drive; nothing but theirs is set   */
    uint16_t up; /* pulled up, of those that are no output             */
    uint16_t down; /* pulled down, likewise                              */
} emu_pin_state_t;

typedef struct emu_pin_bank {
    const char *name; /* what the part's manual calls it: "P32"           */
    uint16_t pins; /* the pins there are                               */
    emu_pin_state_t now;
    uint16_t shown; /* the pins that were an output since the reset     */
    uint32_t changes; /* pins times the changes of what they show         */
} emu_pin_bank_t;

struct emu_pins;

/*
 * What the platform does with them, both optional.
 *
 * `drive`: the state of `bank` has just become what it says, from a write of
 * the guest's; called with the guest stopped at it, so it is short.
 * `sense`: the levels outside, of the pins in `*wired`, which it sets: those
 * that something is connected to.
 */
typedef struct emu_pins_board {
    void (*drive)(void *ctx, const emu_pin_bank_t *bank, unsigned index);
    uint16_t (*sense)(void *ctx, unsigned index, uint16_t *wired);
} emu_pins_board_t;

typedef struct emu_pins {
    emu_pin_bank_t *bank;
    unsigned count;
    uint32_t changes; /* of all of them, and one a reset */
    const emu_pins_board_t *board;
    void *board_ctx;
} emu_pins_t;

/* Out of reset: no output, no pull, nothing counted. The board is told. */
void emu_pins_reset(emu_pins_t *p);

/* Connect the platform's side, or NULL, and tell it how each bank stands. */
void emu_pins_connect(emu_pins_t *p, const emu_pins_board_t *board, void *ctx);

/* The frontend's: bank `index` does this now. */
void emu_pins_set(emu_pins_t *p, unsigned index, const emu_pin_state_t *to);

/*
 * The level at each pin of a bank: what drives it, else what is wired to it,
 * else its resistor's. A pin that nothing holds reads 0.
 */
uint16_t emu_pins_level(const emu_pins_t *p, unsigned index);

/* The index of the bank of this name, or `count`. */
unsigned emu_pins_find(const emu_pins_t *p, const char *name);

/*
 * The outputs as text, a line a bank that has ever had one:
 *
 *     pins 42 1234
 *     P02 -----0..1....... 12
 *     P32 ---------..z.10. 3
 *
 * `seq` and `ms` are the caller's: which report this is and when. A bank's
 * line is its name, a character a pin from 15 down to 0, and `changes`. The
 * characters are 0 and 1, `z` for an output that does not drive, `.` for a
 * pin that is no output and `-` where there is no pin.
 *
 * Whole each time and not what has changed: a report that is lost is made up
 * for by the next, and what a pin did between two shows in the count. The
 * length, without its NUL. `size` is EMU_PINS_TEXT for any frontend here: a
 * bank that does not fit is left out.
 */
#define EMU_PINS_LINE 40u
#define EMU_PINS_TEXT (32u + 24u * EMU_PINS_LINE)
size_t emu_pins_text(const emu_pins_t *p, char *buf, size_t size, uint32_t seq,
                     uint32_t ms);

#ifdef __cplusplus
}
#endif

#endif /* EMU_PINS_H */
