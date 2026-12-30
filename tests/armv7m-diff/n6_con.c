/* SPDX-License-Identifier: Apache-2.0 */
/*
 * n6_con.c - USART1 on the Nucleo-N657X0-Q, polled: PE5 and PE6, the
 * ST-LINK's virtual COM port. Its clock and its pins are the Secure half's
 * to set (n6_part.inc); the UART itself is Non-secure out of reset, which
 * both states may use, each by the address that is its own: TZ_RAM is the
 * Security Extension's suite, which prints from the Secure one, as the trace
 * units' does (DIFF_SECURE).
 */

#include "diff.h"

#define REG(a) (*(volatile uint32_t *)(a))

#if defined(TZ_RAM) || defined(DIFF_SECURE)
#define USART1 0x52001000u
#else
#define USART1 0x42001000u
#endif
#define USART1_CR1 REG(USART1 + 0x00u)
#define USART1_BRR REG(USART1 + 0x0Cu)
#define USART1_ISR REG(USART1 + 0x1Cu)
#define USART1_TDR REG(USART1 + 0x28u)

__attribute__((section(".con_bss"))) volatile uint32_t diff_strayed; /* n6_start.S's SecureFault_Handler */

const uint32_t diff_map[3][2] = {
    { 0x24190000u, 0x241FFFFFu },
    { 0x20000000u, 0x2001FFFFu },
    { 0x42001000u, 0x420013FFu },
};

void board_init(void)
{
    USART1_CR1 = 0u;
    USART1_BRR = 69u; /* 921600 from 64 MHz, 0.6% fast */
    USART1_CR1 = (1u << 3) | (1u << 0);
}

void diff_putc(char c)
{
    while ((USART1_ISR & (1u << 7)) == 0u) { /* TXE */
    }
    USART1_TDR = (uint8_t)c;
}

static void putx(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        diff_putc("0123456789abcdef"[(v >> i) & 0xFu]);
    }
}

static void puts_(const char *s)
{
    while (*s != '\0') {
        diff_putc(*s++);
    }
}

/* A fault no test expected, said as board_con.c says it. */
void board_fault(const uint32_t *frame, uint32_t ipsr)
{
    puts_("\nDIFF-FAULT exc ");
    putx(ipsr);
    puts_(" pc ");
    putx(frame[6]);
    puts_(" cfsr ");
    putx(REG(0xE000ED28u));
    puts_(" hfsr ");
    putx(REG(0xE000ED2Cu));
    puts_(" mmfar ");
    putx(REG(0xE000ED34u));
    puts_(" bfar ");
    putx(REG(0xE000ED38u));
    puts_("\nDIFF-END\n");
    for (;;) {
    }
}

void diff_stop(void)
{
    for (;;) {
    }
}
