/* SPDX-License-Identifier: Apache-2.0 */
/*
 * again.c - a program that resets the system and goes on in its next start
 * (AIRCR.SYSRESETREQ).
 *
 * What the registers of a Cortex-M7 hold then is the F746's to say
 * (tests/armv7m-diff/reset.c). Here is what a program does with it, on every
 * Cortex-M there is here: a count past .bss that the start-up code leaves
 * alone, .data that it makes new, the console's registers and the timer's as
 * a reset finds them, and a reset from each place there is to ask for one --
 * a line of a program, a loop that is in translated code by then, and
 * SysTick's handler. With AGAIN_CORES, two cores (--cores 2): the second is
 * running when the first resets the system, has stopped after it, waits to be
 * started again, and is then the one that asks.
 */
#ifdef AGAIN_CORES
#include "core1.h"
#endif

#include <stdint.h>

#define REG(a) (*(volatile uint32_t *)(a))
#define UART8(off) (*(volatile uint8_t *)(0x10000000u + (off)))
#define AIRCR REG(0xE000ED0Cu)
#define SYST_CSR REG(0xE000E010u)
#define SYST_RVR REG(0xE000E014u)
#define SYST_CVR REG(0xE000E018u)
#define ISER REG(0xE000E100u)
#define SHPR3 REG(0xE000ED20u)
#define RESET 0x05FA0004u

#define MAGIC 0x41474149u

extern uint32_t __bss_end[];
/* Past what start.S clears, and far below the stack. */
#define KEPT ((volatile struct kept *)(__bss_end + 64))

struct kept {
    uint32_t magic;
    uint32_t starts;
    uint32_t count; /* core 1's, as long as it runs */
};

static volatile uint32_t data = 0x600Du;
static volatile uint32_t zero;
static uint32_t failures;

static void put_s(const char *s)
{
    while (*s != '\0') {
        UART8(0u) = (uint8_t)*s++;
    }
}

static void put_u(uint32_t v)
{
    if (v >= 10u) {
        put_u(v / 10u);
    }
    UART8(0u) = (uint8_t)('0' + v % 10u);
}

static void check(const char *what, uint32_t got, uint32_t want)
{
    if (got != want) {
        failures++;
        put_s("AGAIN-BAD ");
        put_s(what);
        put_s(" in start ");
        put_u(KEPT->starts);
        put_s("\n");
    }
}

void HardFault_Handler(void)
{
    put_s("AGAIN-BAD fault\n");
    __asm__ volatile("bkpt #0");
}

void SysTick_Handler(void)
{
    AIRCR = RESET;
    for (;;) {
    }
}

void IRQ0_Handler(void)
{
}

/* As a reset leaves it, and then as no reset does. */
static void look_and_dirty(void)
{
    uint32_t primask;
    uint32_t control;

    __asm__ volatile("mrs %0, primask" : "=r"(primask));
    __asm__ volatile("mrs %0, control" : "=r"(control));
    check("data", data, 0x600Du);
    check("bss", zero, 0u);
    check("primask", primask, 0u);
    check("control", control & 3u, 0u);
    check("systick", SYST_CSR, 0u);
    check("iser", ISER, 0u);
    check("shpr3", SHPR3, 0u);
    check("uart-ier", UART8(1u), 0u);
    check("uart-scratch", UART8(7u), 0u);
    data = 0xBADu;
    zero = 1u;
    ISER = 2u;
    SHPR3 = 0x40800000u;
    UART8(1u) = 1u;
    UART8(7u) = 0x5Au;
}

/* The thousandth turn is the one that stores to AIRCR. */
__attribute__((noinline)) static void in_a_loop(volatile uint32_t *other)
{
    for (uint32_t n = 0u;; n++) {
        volatile uint32_t *const at = (n == 1000u) ? &AIRCR : other;

        *at = RESET;
    }
}

#ifdef AGAIN_CORES
static uint32_t stack1[64];

static void core1(void)
{
    const uint32_t ask = KEPT->starts == 4u;

    for (uint32_t n = 0u;; n++) {
        KEPT->count++;
        if (ask && n == 1000u) {
            AIRCR = RESET;
        }
    }
}

static void other_core(void)
{
    const uint32_t was = KEPT->count;

    for (volatile uint32_t n = 0u; n < 5000u; n++) {
    }
    check("core 1 held", KEPT->count, was);
    check("launch", launch(REG(0xE000ED08u), (uint32_t)(stack1 + 64), core1), 0u);
    for (volatile uint32_t n = 0u; n < 5000u && KEPT->count - was < 100u; n++) {
    }
    check("core 1 runs", KEPT->count - was >= 100u, 1u);
}
#endif

int main(void)
{
    if (KEPT->magic != MAGIC) {
        KEPT->magic = MAGIC;
        KEPT->starts = 0u;
        KEPT->count = 0u;
    }
    KEPT->starts++;
    look_and_dirty();
#ifdef AGAIN_CORES
    other_core();
#endif
    switch (KEPT->starts) {
    case 1u:
        __asm__ volatile("cpsid i");
        AIRCR = 0xFA050004u; /* not the key: nothing */
        AIRCR = RESET;
        break;
    case 2u: {
        static volatile uint32_t sink;

        in_a_loop(&sink);
        break;
    }
    case 3u:
        SYST_RVR = 500u;
        SYST_CVR = 0u;
        SYST_CSR = 7u;
        break;
#ifdef AGAIN_CORES
    case 4u: /* and core 1 does */
        break;
#endif
    default:
        put_s(failures == 0u ? "AGAIN-OK " : "AGAIN-FAILED ");
        put_u(KEPT->starts);
        put_s(" starts\n");
        KEPT->magic = 0u;
        __asm__ volatile("bkpt #0");
    }
    for (;;) {
    }
}
