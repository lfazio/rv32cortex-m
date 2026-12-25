/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tzone.h - what the two halves of the tzone guest agree on: the services
 * the Secure one offers through its gates, and the few registers both use.
 *
 * Two programs, linked apart. The Secure one (tzone_s.c) is linked first
 * and leaves an import library, the addresses of its gates and nothing
 * else; the Non-secure one (tzone_ns.c) is linked against that, and the
 * two images are put in one file at the addresses s.ld and ns.ld give.
 */
#ifndef TZONE_H
#define TZONE_H

#include <stdint.h>

#define REG(a) (*(volatile uint32_t *)(a))
#define UART (*(volatile uint8_t *)0x10000000u)

#define NVIC_ISER0 0xE000E100u
#define NVIC_ISPR0 0xE000E200u
#define NVIC_IPR0 0xE000E400u
#define ICSR 0xE000ED04u
#define VTOR 0xE000ED08u
#define NS_ALIAS 0x20000u /* the Non-secure state's, from the Secure one */

/* Interrupt 0 is the Secure state's and 1 the Non-secure one's. */
#define IRQ_S 0u
#define IRQ_NS 1u

#define ROUNDS 200u

/* What service calls answer when a pointer is not the caller's to use. */
#define REFUSED 0xFFFFFFFFu

typedef uint32_t (*callback_t)(uint32_t);

/* The keyed hash of n bytes at p, eight bytes of it to out: 0, or REFUSED. */
uint32_t svc_mac(const uint8_t *p, uint32_t n, uint32_t *out);
/* v scaled by a factor only the Secure state knows, in floating point. */
uint32_t svc_scale(uint32_t v);
/* f(i) for each i below n, called back in the Non-secure state, summed. */
uint32_t svc_each(callback_t f, uint32_t n);
/* Make an interrupt pending: the Secure state's, or its caller's. */
void svc_pend(uint32_t irq);
/* Where the hash's key is, which is no secret, and is of no use. */
uint32_t svc_key_address(void);
/* The faults the Secure state has had to answer: how many, and the sum of
 * what SFSR said each time. */
uint32_t svc_faults(uint32_t *status);
/* Everything the Non-secure half found out, to print and stop. */
void svc_done(const uint32_t *found, uint32_t n) __attribute__((noreturn));

#endif /* TZONE_H */
