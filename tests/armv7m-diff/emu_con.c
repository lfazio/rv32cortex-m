/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_con.c - the harness's console when it runs as an emulator guest:
 * the NS16550 transmit register every guest here writes to.
 */

#include "diff.h"

/* The N6's alone: diff.h. After what both images have, in emu.ld and its
 * two others, or the rest would be a word further on than the board's. */
__attribute__((section(".con_bss"))) volatile uint32_t diff_strayed;

/* Under -DDIFF_MPU: the guest map's flash, n6_emu.ld's RAM, the UART. */
const uint32_t diff_map[3][2] = {
    { 0x08000000u, 0x080FFFFFu },
    { 0x20000000u, 0x2001FFFFu },
    { 0x10000000u, 0x10000FFFu },
};

void diff_putc(char c)
{
    *(volatile unsigned char *)0x10000000u = (unsigned char)c;
}

/* BKPT is this emulator's "the guest is finished". */
void diff_stop(void)
{
    for (;;) {
        __asm__ volatile("bkpt #0");
    }
}
