/* SPDX-License-Identifier: Apache-2.0 */
/*
 * mfp_clock.h - a monotonic clock in microseconds, for a 68000 guest.
 *
 * Timer A of the board's MC68901, at its slowest: 2.4576 MHz divided by
 * 200 and then by 256, 48 interrupts a second. The handler counts them and
 * the counter's own position is the rest, so the clock's grain is 200
 * periods, 81.4 us -- and the interrupt lands wherever the program is,
 * which makes a benchmark with a checksum a test of them too.
 *
 * Include it in exactly one file of an image: it defines the handler.
 */
#ifndef M68K_MFP_CLOCK_H
#define M68K_MFP_CLOCK_H

#include "mfp_regs.h"

extern void (*g_vec[256])(void);

static volatile unsigned int g_mfp_periods;
static unsigned int g_mfp_started;

__attribute__((interrupt)) static void mfp_tick(void)
{
    g_mfp_periods++;
}

static void mfp_clock_start(void)
{
    if (g_mfp_started != 0u) {
        return;
    }
    g_mfp_started = 1u;
    g_vec[0x40u + MFP_TIMER_A] = mfp_tick;
    MFP(MFP_VR) = 0x40u; /* the vectors, automatic end of interrupt */
    MFP(MFP_TADR) = 0u;
    MFP(MFP_IERA) = 0x20u;
    MFP(MFP_IMRA) = 0x20u;
    MFP(MFP_TACR) = 7u;
    __asm__ volatile("move.w #0x2000, %%sr" : : : "cc");
}

static unsigned int mfp_clock_now(void)
{
    unsigned int n;
    unsigned int left;

    mfp_clock_start();
    /* Read both until the handler has not run in between. */
    do {
        n = g_mfp_periods;
        left = MFP(MFP_TADR);
    } while (n != g_mfp_periods);
    n = 256u * n + ((256u - left) & 255u);
    /* 200 / 2.4576 is 15625 / 192, in two parts to stay in 32 bits */
    return n / 192u * 15625u + n % 192u * 15625u / 192u;
}

#endif /* M68K_MFP_CLOCK_H */
