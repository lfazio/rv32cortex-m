/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_guest.h - the console and the vectors, for the C guests.
 */
#ifndef M68K_GUEST_H
#define M68K_GUEST_H

#include <stdint.h>

/* start.S: the handler of each vector, entered with the exception's own
 * frame on the stack; 0 is the one that names the trap and exits. */
extern void (*g_vec[256])(void);
extern uint32_t g_vec_taken;

#define UART(r) (*(volatile uint8_t *)(0xFFFF8000u + (r)))

static inline void putch(char c)
{
    while ((UART(5) & 0x20u) == 0u) {
    }
    UART(0) = (uint8_t)c;
}

static inline void puts_(const char *s)
{
    while (*s != '\0') {
        putch(*s++);
    }
}

static inline void puthex(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        putch("0123456789abcdef"[(v >> i) & 15u]);
    }
}

#endif /* M68K_GUEST_H */
