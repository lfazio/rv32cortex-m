/* SPDX-License-Identifier: Apache-2.0 */
/*
 * mtb.c - a Cortex-M0+ program with something of each kind in it for an MTB to
 * follow: calls and returns, a recursion, a switch, calls through a table, loops,
 * and a SysTick, an SVC and a PendSV among them, the last from the return of another.
 *
 * By itself it sets the buffer up, runs, and prints each packet, oldest first. With
 * MTB_TOOL the buffer is there and a debugger's to set up, and SysTick, which counts
 * an instruction a tick here, runs until finished(): what tests/armv6m-mtb/session.py
 * holds the packets to.
 */

#include <stdint.h>

#define REG(a) (*(volatile uint32_t *)(a))
#define UART (*(volatile uint8_t *)0x10000000u)
#define MTB_POSITION REG(0xF0000000u)
#define MTB_MASTER REG(0xF0000004u)
#define MTB_FLOW REG(0xF0000008u)
#define MTB_BASE REG(0xF000000Cu)
#define SYST_CSR REG(0xE000E010u)
#define SYST_RVR REG(0xE000E014u)
#define SYST_CVR REG(0xE000E018u)
#define ICSR REG(0xE000ED04u)
#define VTOR REG(0xE000ED08u)
#define PENDSVSET (1u << 28)

#ifdef MTB_TOOL
#define BYTES 4096u
#define ROUNDS 250u
#else
#define BYTES 16384u
#define ROUNDS 12u
#endif

#define NOINLINE __attribute__((noinline))

int main(void);
void finished(void);
void SysTick_Handler(void);
void svc(void);
void pendsv(void);

/* Not in .bss, which start.S clears once a debugger has had the buffer traced to. */
uint32_t mtb_buffer[BYTES / 4u]
    __attribute__((aligned(BYTES), section(".noinit,\"aw\",%nobits @")));
static uint32_t g_vectors[48] __attribute__((aligned(256)));
volatile uint32_t g_ticks, g_svcs, g_pends, g_sum;

NOINLINE void SysTick_Handler(void)
{
    g_ticks++;
    if ((g_ticks & 3u) == 0u) {
        ICSR = PENDSVSET; /* behind this one */
    }
}

NOINLINE void svc(void)
{
    g_svcs++;
    ICSR = PENDSVSET;
}

NOINLINE void pendsv(void) { g_pends++; }

NOINLINE static uint32_t fib(uint32_t n) { return n < 2u ? n : fib(n - 1u) + fib(n - 2u); }

NOINLINE static uint32_t add(uint32_t a, uint32_t b) { return a + b; }
NOINLINE static uint32_t eor(uint32_t a, uint32_t b) { return a ^ b; }
NOINLINE static uint32_t odd(uint32_t a, uint32_t b) { return (b & 1u) != 0u ? a * 3u : a / 7u; }

static uint32_t (*const k_ops[])(uint32_t, uint32_t) = {add, eor, odd};

NOINLINE static uint32_t pick(uint32_t n)
{
    switch (n) {
    case 0u: return 11u;
    case 1u: return g_sum;
    case 2u: return fib(4u);
    case 3u: return 1u << (g_sum & 7u);
    case 4u: return eor(g_sum, 99u);
    case 5u: return g_ticks & 0u;
    default: return n;
    }
}

NOINLINE static void work(uint32_t rounds)
{
    for (uint32_t i = 0u; i < rounds; i++) {
        for (uint32_t k = 0u; k < 9u; k++) {
            g_sum = k_ops[k % 3u](g_sum, pick(k));
        }
        if ((i & 3u) == 1u) {
            __asm__ volatile("svc 0" ::: "memory");
        }
    }
}

static void text(const char *s)
{
    while (*s != '\0') {
        UART = (uint8_t)*s++;
    }
}

static void hex(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        UART = (uint8_t)"0123456789abcdef"[(v >> i) & 15u];
    }
}

/* Where a debugger has it stopped. */
NOINLINE void finished(void) { __asm__ volatile("" ::: "memory"); }

int main(void)
{
    for (uint32_t i = 0u; i < 48u; i++) {
        g_vectors[i] = REG(VTOR + 4u * i);
    }
    g_vectors[11] = (uint32_t)svc;
    g_vectors[14] = (uint32_t)pendsv;
    VTOR = (uint32_t)g_vectors;
#ifndef MTB_TOOL
    MTB_POSITION = (uint32_t)mtb_buffer - MTB_BASE;
    MTB_FLOW = 0u;
    MTB_MASTER = 0x80000000u | (31u - 4u - (uint32_t)__builtin_clz(BYTES));
#endif
    SYST_RVR = 200u;
    SYST_CVR = 0u;
    SYST_CSR = 7u;
    work(ROUNDS);
#ifdef MTB_TOOL
    finished();
#endif
    SYST_CSR = 0u;
#ifndef MTB_TOOL
    MTB_MASTER = 0u;

    const uint32_t at = MTB_POSITION;
    const uint32_t n = (at & 4u) != 0u ? BYTES : at & (BYTES - 1u) & ~7u;
    const uint32_t from = (at & 4u) != 0u ? at & (BYTES - 1u) & ~7u : 0u;

    for (uint32_t i = 0u; i < n; i += 8u) {
        const uint32_t *const p = &mtb_buffer[((from + i) & (BYTES - 1u)) / 4u];

        text("MTB ");
        hex(p[0]);
        text(" ");
        hex(p[1]);
        text("\r\n");
    }
#endif
    text("MTB-SUM ");
    hex(g_sum);
    text(" ");
    hex(g_svcs);
    text("\r\nMTB-END\r\n");
    return 0;
}
