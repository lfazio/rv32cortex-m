/* SPDX-License-Identifier: Apache-2.0 */
/*
 * swotrace.c - something of each kind for a trace to show, of a known amount
 * (tests/armv7m-swo).
 *
 * ROUNDS rounds, in each of which a line goes to ITM port 0 as CMSIS would send
 * it, `g_level` is written once, by set_level, and `three` works three times as
 * long as `one`; and SysTick interrupts all of it every PERIOD instructions,
 * counted in `g_ticks`. A debugger that says otherwise is wrong, or the trace.
 *
 * It sets nothing of the trace up, which is the debugger's to do: run by itself
 * the port is off, and the program says so and ends.
 */

#include <stdint.h>

#define REG(a) (*(volatile uint32_t *)(a))
#define UART (*(volatile uint8_t *)0x10000000u)
#define ITM_PORT0 REG(0xE0000000u)
#define ITM_PORT0_BYTE (*(volatile uint8_t *)0xE0000000u)
#define ITM_TER REG(0xE0000E00u)
#define ITM_TCR REG(0xE0000E80u)
#define DEMCR REG(0xE000EDFCu)
#define SYST_CSR REG(0xE000E010u)
#define SYST_RVR REG(0xE000E014u)
#define SYST_CVR REG(0xE000E018u)

#define ROUNDS 40u
#define PERIOD 2000u

volatile uint32_t g_level, g_ticks;

void SysTick_Handler(void);
void HardFault_Handler(void);
void IRQ0_Handler(void);
void finished(void);

void SysTick_Handler(void) { g_ticks++; }
void HardFault_Handler(void) { __asm__ volatile("bkpt #1"); }
void IRQ0_Handler(void) { __asm__ volatile("bkpt #2"); }

static int listened_to(void)
{
    return (DEMCR & (1u << 24)) != 0u && (ITM_TCR & 1u) != 0u &&
           (ITM_TER & 1u) != 0u;
}

static void send(char ch)
{
    UART = (uint8_t)ch;
    if (listened_to()) {
        while (ITM_PORT0 == 0u) {
        }
        ITM_PORT0_BYTE = (uint8_t)ch;
    }
}

static void line(const char *s, uint32_t v)
{
    while (*s != '\0') {
        send(*s++);
    }
    send((char)('0' + v / 10u % 10u));
    send((char)('0' + v % 10u));
    send('\n');
}

__attribute__((noinline)) static void set_level(uint32_t v) { g_level = v; }

/* One loop, and three times as many turns of the same. */
__attribute__((noinline)) static void one(uint32_t n)
{
    __asm__ volatile("1: subs %0, #1\n bne 1b" : "+l"(n) : : "cc");
}

__attribute__((noinline)) static void three(uint32_t n)
{
    n *= 3u;
    __asm__ volatile("1: subs %0, #1\n bne 1b" : "+l"(n) : : "cc");
}

/* Where a debugger waits for the end. */
__attribute__((noinline)) void finished(void) { __asm__ volatile("nop"); }

int main(void)
{
    SYST_RVR = PERIOD - 1u;
    SYST_CVR = 0u;
    SYST_CSR = 7u;
    for (uint32_t i = 0u; i < ROUNDS; i++) {
        line("round ", i);
        set_level(i * i);
        one(500u);
        three(500u);
    }
    SYST_CSR = 0u;
    line(listened_to() ? "SWOTRACE-HEARD " : "SWOTRACE-ALONE ", ROUNDS);
    finished();
    return 0;
}
