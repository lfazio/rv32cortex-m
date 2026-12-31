/* SPDX-License-Identifier: Apache-2.0 */
/*
 * lock_ns.c - lock.c's half in the Non-secure state, all of it in that
 * state's memory (tz.ld). There the code's own bit, 0x80, is the other way
 * round: it is this state's that runs when it is set.
 */
#define LOCK_NS
#include "tz.h"
volatile uint32_t ns_lock_emu __attribute__((section(".data"))) = 0u;
#define lock_emu ns_lock_emu
#include "lock_act.h"

volatile uint32_t ns_log[NLOG], ns_nlog;
volatile uint32_t ns_out[16], ns_in[16];
static volatile uint32_t g_ns;
volatile uint32_t ns_msp_stack[NSTACK] __attribute__((aligned(8)));
volatile uint32_t ns_psp_stack[NSTACK] __attribute__((aligned(8)));

void ns_do(uint32_t act)
{
    l_park(l_act(act, 0u) ? 0x0A120001u : 0x0A120000u);
}

static void ns_go(uint32_t what, uint32_t er)
{
    CFSR = CFSR;
    HFSR = HFSR;
    if ((what & 0x80u) == 0u) {
        (void)gate_echo(what & 0x7Fu);
        l_park(0x0A120002u);
    }
    l_park(l_act(what & 0x7Fu, er) ? 0x0A120001u : 0x0A120000u);
}

void ns_hook(uint32_t *saved, uint32_t apsr)
{
    const uint32_t what = g_ns;

    (void)apsr;
    if (what != 0u) {
        g_ns = 0u;
        ns_go(what & 0xFFu, saved[13]);
    }
    logv(0xE5000000u | MRS(ipsr));
    logv(saved[13] < 0xFFFFFF00u ? 0u : saved[13]); /* 0: from where nothing is */
    l_park(0x0A120003u);
}

void ns_enter(uint32_t how)
{
    switch (how >> 8) {
    case 1u:
        g_ns = how | 0x10000u;
        __asm__ volatile("udf #0");
        break;
    case 2u:
        g_ns = how | 0x10000u;
        ICSR = PENDNMISET;
        barrier();
        break;
    case 3u:
        __asm__ volatile("cpsid f" ::: "memory");
        ns_go(how & 0xFFu, 0u);
        break;
    default:
        ns_go(how & 0xFFu, 0u);
        break;
    }
    l_park(0x0A12000Fu);
}
