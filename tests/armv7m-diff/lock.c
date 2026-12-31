/* SPDX-License-Identifier: Apache-2.0 */
/*
 * lock.c - a fault where none can be taken, on a Cortex-M7 and in both
 * states of a Cortex-M33 and an M55.
 *
 * One image and one case a run, since most stop the core until a reset:
 * lock.py writes the case's number into lock_case, in the image for the
 * emulator and through the probe for the part, lets it go, and reads what
 * the core left, S_LOCKUP first. A case is a place, a priority below zero
 * in one of the states or the thread; whose code it is that runs there; and
 * what that does (lock_act.h). The thread is on its process stack, so that
 * a frame of its can be taken away and the handlers' stack is there still.
 */
#include "tz.h"

/*
 * Written by lock.py into the one image there is, before it starts: the case,
 * `place << 8 | the other state's code << 7 | what`, and whether this is the
 * emulator.
 */
volatile uint32_t lock_ask[2] __attribute__((section(".data.case"))) = {0xFFFFFFFFu, 0u};
#define lock_case lock_ask[0]
#define lock_emu lock_ask[1]

#include "lock_act.h"

enum { /* the places; the last 9 are a part's with the Security Extension */
    IN_THREAD,
    IN_HARDFAULT,
    IN_NMI,
    IN_FAULTMASK,
    IN_THREAD_1, /* ..._1: with AIRCR.BFHFNMINS set */
    IN_HARDFAULT_1,
    IN_FAULTMASK_1,
    IN_NS_THREAD,
    IN_NS_FAULTMASK,
    IN_NS_THREAD_1,
    IN_NS_HARDFAULT_1,
    IN_NS_NMI_1,
    IN_NS_FAULTMASK_1,
};

extern void s_vectors(void);

static volatile uint32_t g_in;
static uint32_t s_stack[256] __attribute__((aligned(8)));

#ifdef LOCK_TZ
extern volatile uint32_t ns_lock_emu;
extern void ns_enter(uint32_t how);
extern void ns_do(uint32_t act);
extern uint32_t call_ns(uint32_t fn, uint32_t arg);
volatile uint32_t s_in[16], s_out[20];

/* tz.S's, of which this has one use: the gate that a Non-secure handler
 * comes in by. */
void s_bail(uint32_t under) { (void)under; }
void s_gate_skip(uint32_t er, uint32_t msp) { (void)er; (void)msp; }
uint32_t s_gate_echo(uint32_t a, uint32_t lr)
{
    (void)lr;
    l_park(l_act(a, 0u) ? 0x0A110001u : 0x0A110000u);
    return 0u;
}
#else
volatile uint32_t ns_log[NLOG], ns_nlog;
#endif

static void s_go(uint32_t er)
{
    const uint32_t n = lock_case;

    CFSR = CFSR;
    HFSR = HFSR;
#ifdef LOCK_TZ
    SFSR = SFSR;
    NSV(CFSR) = NSV(CFSR);
    if ((n & 0x80u) != 0u) {
        call_ns((uint32_t)ns_do, n & 0x7Fu);
        l_park(0x0A110002u);
    }
#endif
    l_park(l_act(n & 0x7Fu, er) ? 0x0A110001u : 0x0A110000u);
}

void s_hook(uint32_t *saved, uint32_t apsr)
{
    (void)apsr;
    if (g_in != 0u) {
        g_in = 0u;
        s_go(saved[13]);
    }
    logv(0xEE000000u | MRS(ipsr));
    if (saved[13] < 0xFFFFFF00u) {
        logv(0u); /* read back from where nothing is: 0, or 0x67000000 */
    } else {
#if __ARM_ARCH >= 8 && !defined(LOCK_TZ)
        /* A part says which of its states it was, a core with one does not. */
        logv(saved[13] & ~0x41u);
#else
        logv(saved[13]);
#endif
    }
    l_park(0x0A110003u);
}

int main(void)
{
    uint32_t in;

    while (lock_case == 0xFFFFFFFFu) {
    }
    in = lock_case >> 8;
    VTOR = (uint32_t)s_vectors;
#ifdef LOCK_TZ
    SAU_CTRL = 0u;
    for (uint32_t i = 0u; i < 8u; i++) {
        SAU_RNR = i;
        SAU_RBAR = 0u;
        SAU_RLAR = 0u;
    }
    SAU_RNR = 1u;
    SAU_RBAR = AT(0x10000u);
    SAU_RLAR = AT(0x17FE1u);
    SAU_RNR = 2u;
    SAU_RBAR = AT(0x0C000u);
    SAU_RLAR = AT(0x0C3E3u);
    SAU_RNR = 3u;
    SAU_RBAR = HOLE - 0x2000u;
    SAU_RLAR = 0x2FFFFFE1u;
    SAU_RNR = 5u; /* ACT_FETCH_XN's: each part's IDAU has its own of it */
    SAU_RBAR = XN_AT;
    SAU_RLAR = XN_AT + 1u;
    if (lock_emu != 0u) { /* the console, which a part has not here */
        SAU_RNR = 4u;
        SAU_RBAR = 0x10000000u;
        SAU_RLAR = 0x10000FE1u;
        ns_lock_emu = 1u;
    }
    SAU_CTRL = 1u;
    barrier();
    NSV(VTOR) = (uint32_t)ns_vectors;
    NSACR = 0xC00u;
    NSV(CPACR) = 0xFu << 20;
    if ((in >= IN_THREAD_1 && in <= IN_FAULTMASK_1) || in >= IN_NS_THREAD_1) {
        AIRCR = 0x05FA0000u | (AIRCR & 0xD700u) | (1u << 13);
    } else {
        AIRCR = 0x05FA0000u | (AIRCR & 0xD700u);
    }
    MSR(msp_ns, (uint32_t)&ns_msp_stack[NSTACK]);
    MSR(psp_ns, (uint32_t)&ns_psp_stack[NSTACK]);
    MSR(control_ns, 2u);
#endif
    __asm__ volatile("cpsie i"); /* which the N6's start leaves off */
    SHCSR &= ~(0xFu << 16);      /* all of them a HardFault */
    barrier();
    MSR(psp, (uint32_t)&s_stack[256]);
    MSR(control, 2u);
    __asm__ volatile("" ::: "memory");
    switch (in) {
#ifdef LOCK_TZ
    case IN_THREAD_1:
#endif
    case IN_THREAD:
        s_go(0u);
        break;
#ifdef LOCK_TZ
    case IN_HARDFAULT_1:
#endif
    case IN_HARDFAULT:
        g_in = 1u;
        __asm__ volatile("udf #0");
        break;
    case IN_NMI:
        g_in = 1u;
        ICSR = PENDNMISET;
        barrier();
        break;
#ifdef LOCK_TZ
    case IN_FAULTMASK_1:
#endif
    case IN_FAULTMASK:
        __asm__ volatile("cpsid f" ::: "memory");
        s_go(0u);
        break;
#ifdef LOCK_TZ
    case IN_NS_THREAD:
    case IN_NS_THREAD_1:
        call_ns((uint32_t)ns_enter, 0x000u | (lock_case & 0xFFu));
        break;
    case IN_NS_HARDFAULT_1:
        call_ns((uint32_t)ns_enter, 0x100u | (lock_case & 0xFFu));
        break;
    case IN_NS_NMI_1:
        call_ns((uint32_t)ns_enter, 0x200u | (lock_case & 0xFFu));
        break;
    case IN_NS_FAULTMASK:
    case IN_NS_FAULTMASK_1:
        call_ns((uint32_t)ns_enter, 0x300u | (lock_case & 0xFFu));
        break;
#endif
    default:
        break;
    }
    l_park(0x0A11000Fu);
}
