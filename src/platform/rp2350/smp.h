/* SPDX-License-Identifier: Apache-2.0 */
/*
 * smp.h - the RP2350's second core, for the kernel's port (freertos_smp/).
 */
#ifndef RP2350_SMP_H
#define RP2350_SMP_H

#include <stdint.h>

/* The top of core k's stack for interrupts, which it starts on. */
uint32_t *rp2350_interrupt_stack(unsigned core);

/*
 * Send core 1 to `main`, on its interrupts' stack, with this vector table,
 * the FPU on, exclusives that reach the other core and its own thread
 * pointer. Interrupts are off on it. Does not return if it never comes.
 */
void rp2350_core1_start(void (*main)(uint32_t *top));

#endif /* RP2350_SMP_H */
