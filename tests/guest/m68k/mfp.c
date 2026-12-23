/* SPDX-License-Identifier: Apache-2.0 */
/*
 * mfp.c - the bare board's MC68901, from a program.
 *
 * test_mc68901.c has the device to itself; this is the path from it to a
 * handler: a time-out, level 6 past the status register's mask, the
 * acknowledge that asks the device for a vector, and STOP, which only an
 * interrupt ends. Two timers at once, so that priority and the in-service
 * register decide something: C is every 2 ms and its handler lets A, above
 * it, in; A is every 5 ms and lets nothing in.
 */

#include "m68k_guest.h"
#include "mfp_regs.h"

static volatile uint32_t g_a;
static volatile uint32_t g_c;
static volatile uint32_t g_nested;
static volatile uint32_t g_bad;

static uint16_t sr(void)
{
    uint16_t v;

    __asm__ volatile("move.w %%sr, %0" : "=d"(v));
    return v;
}

__attribute__((interrupt)) static void on_a(void)
{
    g_a++;
    if ((sr() & 0x0700u) != 0x0600u || (MFP(MFP_ISRA) & 0x20u) == 0u) {
        g_bad++;
    }
    if ((MFP(MFP_ISRB) & 0x20u) != 0u) {
        g_nested++;
    }
    MFP(MFP_ISRA) = (uint8_t)~0x20u;
}

__attribute__((interrupt)) static void on_c(void)
{
    const uint32_t a = g_a;
    const uint32_t c = ++g_c;

    if ((MFP(MFP_ISRB) & 0x20u) == 0u || (MFP(MFP_ISRA) & 0x20u) != 0u) {
        g_bad++; /* A in service, and C came through it */
    }
    if (c == 3u) {
        /* until A has been: only the mask is in its way */
        __asm__ volatile("move.w #0x2500, %%sr" : : : "cc");
        while (g_a == a) {
        }
        if (g_c != c) {
            g_bad++; /* C on top of itself */
        }
    }
    MFP(MFP_ISRB) = (uint8_t)~0x20u;
}

int main(void)
{
    uint32_t stops = 0u;

    g_vec[0x50u + MFP_TIMER_A] = on_a;
    g_vec[0x50u + MFP_TIMER_C] = on_c;
    MFP(MFP_VR) = 0x58u; /* vectors at 0x50, software end of interrupt */
    MFP(MFP_TADR) = 192u; /* / 64: 200 Hz */
    MFP(MFP_TCDR) = 77u;  /* / 64: 499 Hz */
    MFP(MFP_IERA) = 0x20u;
    MFP(MFP_IERB) = 0x20u;
    MFP(MFP_IMRA) = 0x20u;
    MFP(MFP_IMRB) = 0x20u;
    MFP(MFP_TACR) = 5u;
    MFP(MFP_TCDCR) = 0x50u;
    while (g_a < 10u || g_c < 10u) {
        __asm__ volatile("stop #0x2000" : : : "cc");
        stops++;
    }
    __asm__ volatile("move.w #0x2700, %%sr" : : : "cc");
    MFP(MFP_TACR) = 0u;
    MFP(MFP_TCDCR) = 0u;

    puts_("M68K-MFP a=");
    puthex(g_a);
    puts_(" c=");
    puthex(g_c);
    puts_(" nested=");
    puthex(g_nested);
    puts_(" bad=");
    puthex(g_bad);
    puts_((g_bad == 0u && g_nested != 0u && stops != 0u) ? " M68K-MFP-OK\n" : " FAIL\n");
    return (g_bad == 0u && g_nested != 0u && stops != 0u) ? 0 : 1;
}
