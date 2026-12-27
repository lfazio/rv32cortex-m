/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_pinout.h - the guest part's pins, outside the emulator.
 *
 * What a frontend's port controller drives (emu_pins.h) goes two ways: to
 * pins of the board there are for it, by the platform's board_pins_start,
 * and as text to whoever listens, a datagram each time an output changes.
 * This is the second, and the starting of both.
 *
 * A datagram is the whole state, so that one lost costs nothing: the next
 * has it, and there is one a second whatever happens. It is not sent more
 * often than every EMU_PINOUT_GAP_MS, which a program that writes a pin in a
 * loop would fill a serial link with: what changed between two shows in the
 * counts. docs/network.md has the format.
 */
#ifndef EMU_PLATFORM_PINOUT_H
#define EMU_PLATFORM_PINOUT_H

#include "emu/emu_cpu.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EMU_PINOUT_GAP_MS 20u
#define EMU_PINOUT_ALIVE_MS 1000u

/* Once, with the frontend started and the link, if there is one, up. */
void emu_pinout_start(const emu_cpu_ops_t *ops);

/* Between slices: a report, if one is due. */
void emu_pinout_poll(void);

/* The run is over: what no report has said yet. */
void emu_pinout_end(void);

#ifdef __cplusplus
}
#endif

#endif /* EMU_PLATFORM_PINOUT_H */
