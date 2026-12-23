/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_memmap.h - where a 68000 guest finds its memory.
 *
 *   0x00_0000  ROM    the image, read-only: the vector table first, which
 *                     is where the part reads its stack pointer and pc
 *   0x80_0000  RAM    as much as the platform gives, to 0xFF_0000 at most
 *   0xFF_0000  I/O    the shared NS16550 console, and an MC68901 for a
 *                     clock, where the Atari ST has its own
 *
 * Its own map because the shared one (emu_memmap.h) begins at 256 MB and
 * this bus is 24 bits: everything a 68000 can address is below 16 MB. The
 * peripheral passthrough window is at 0x4000_0000 for the same reason out
 * of its reach, so on a board this guest has the console and what devices
 * the frontend gives it, not the host's -- docs/frontend/m68k.md.
 *
 * The I/O page is at the top because that is where the 68000 makes it
 * cheap: `move.b $FFxxxx.w` is a sign-extended word address, two bytes
 * shorter and four cycles quicker than the long form.
 */
#ifndef M68K_MEMMAP_H
#define M68K_MEMMAP_H

#define M68K_GUEST_ROM_BASE 0x000000u
#define M68K_GUEST_RAM_BASE 0x800000u
#define M68K_GUEST_IO_BASE 0xFF0000u
#define M68K_GUEST_RAM_MAX (M68K_GUEST_IO_BASE - M68K_GUEST_RAM_BASE)
#define M68K_GUEST_UART_BASE 0xFF8000u /* within reach of (xxx).W */
#define M68K_GUEST_MFP_BASE 0xFFFA00u

/*
 * The levels a platform's interrupt sources arrive at. 1 to 7 are the
 * levels themselves; the console's is the platform's number for it
 * (EMU_UART_IRQ), at the level a serial port usually has.
 */
#define M68K_UART_SOURCE 10u
#define M68K_UART_LEVEL 5u
/* The MC68901's, which answers the acknowledge with a vector of its own,
 * and the clock on its XTAL1: the ST's, 2.4576 MHz. */
#define M68K_MFP_LEVEL 6u
#define M68K_MFP_HZ 2457600u

#endif /* M68K_MEMMAP_H */
