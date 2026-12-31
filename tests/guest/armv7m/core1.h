/* SPDX-License-Identifier: Apache-2.0 */
/*
 * core1.h - an RP2350's second core out of the boot ROM, as its datasheet
 * has the first do it (5.3): six words, each said back, from the beginning
 * again if one is not.
 */
#ifndef CORE1_H
#define CORE1_H

#include <stdint.h>

#define SIO 0xD0000000u
#define SIO_REG(off) (*(volatile uint32_t *)(SIO + (off)))
#define CPUID SIO_REG(0x000u)
#define FIFO_ST SIO_REG(0x050u)
#define FIFO_WR SIO_REG(0x054u)
#define FIFO_RD SIO_REG(0x058u)
#define SPIN(n) SIO_REG(0x100u + 4u * (n))
#define VLD 1u
#define RDY 2u

/* How often it had to begin again: 0, or 100 and no core 1. */
static uint32_t launch(uint32_t vtor, uint32_t sp, void (*entry)(void))
{
    const uint32_t says[6] = {0u, 0u, 1u, vtor, sp, (uint32_t)entry | 1u};
    uint32_t tries = 0u;

    for (uint32_t i = 0u; i < 6u && tries < 100u;) {
        uint32_t wait = 0u;

        if (says[i] == 0u) {
            while ((FIFO_ST & VLD) != 0u) {
                (void)FIFO_RD;
            }
            __asm__ volatile("sev");
        }
        while ((FIFO_ST & RDY) == 0u && wait++ < 100000u) {
        }
        FIFO_WR = says[i];
        __asm__ volatile("sev");
        while ((FIFO_ST & VLD) == 0u && wait++ < 100000u) {
        }
        if (FIFO_RD == says[i]) {
            i++;
        } else {
            i = 0u;
            tries++;
        }
    }
    return tries;
}

#endif
