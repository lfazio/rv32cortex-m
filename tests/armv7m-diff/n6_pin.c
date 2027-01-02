/* SPDX-License-Identifier: Apache-2.0 */
/*
 * n6_pin.c - the STM32N6's trace, for the program that is traced to print.
 *
 * The core has no TPIU. What its ETM and ITM say goes through a funnel, a FIFO of 4 KB
 * (the ETF) and a replicator to the ETR, a CoreSight TMC that writes the frames of its
 * own formatter to memory (RM0486, "Debug support"). It is a master of the bus, and comes
 * out of reset one that the memory refuses without a word: Non-secure, compartment 0.
 */
#include "pin.h"

#define RCC_MISCENSR REG(0x56028A48u)
#define DBGEN 1u /* without which the ETR writes nothing, and its flush does not end */
#define DBGMCU_CR REG(0x54001004u)
#define TRACE_CLOCKS (1u << 20 | 1u << 21)
#define ETR_MASTER REG(0x54024C10u) /* RIFSC_RIMC_ATTR0 */
#define MASTER_OURS (1u << 9 | 1u << 8 | 1u << 4) /* privileged, Secure, compartment 1 */

#define FUNNEL 0xE0081000u
#define ETF 0xE0082000u
#define ETR 0xE0083000u
#define REPLICATOR 0xE0085000u /* 0 to the ETR, 1 to the port nobody reads */

#define RSZ 0x004u
#define STS 0x00Cu
#define RRP 0x014u
#define RWP 0x018u
#define CTL 0x020u
#define MODE 0x028u
#define RRPHI 0x038u
#define RWPHI 0x03Cu
#define AXICTL 0x110u
#define DBALO 0x118u
#define DBAHI 0x11Cu
#define FFSR 0x300u
#define FFCR 0x304u
#define LAR 0xFB0u

#define READY (1u << 2)
#define FLUSH (1u << 6)
#define STOP_ON_FLUSH (1u << 12)

static uint32_t took[PIN_WORDS] __attribute__((aligned(4096)));

static void ready(uint32_t tmc)
{
    for (uint32_t i = 0u; i < 100000u && (REG(tmc + STS) & READY) == 0u; i++) {
    }
}

void pin_flush(void)
{
    REG(ETR + FFCR) |= FLUSH;
    for (uint32_t i = 0u; i < 10000u && (REG(ETR + FFCR) & FLUSH) != 0u; i++) {
    }
}

void pin_begin(void)
{
    static const uint32_t k_unit[] = {FUNNEL, ETF, ETR, REPLICATOR};

    RCC_MISCENSR = DBGEN;
    __asm__ volatile("dsb");
    DBGMCU_CR |= TRACE_CLOCKS;
    (void)DBGMCU_CR;
    ETR_MASTER = MASTER_OURS;
    for (uint32_t i = 0u; i < 4u; i++) {
        REG(k_unit[i] + LAR) = UNLOCK;
    }
    for (uint32_t i = 0u; i < PIN_WORDS; i++) {
        took[i] = 0u; /* written before it is read: the memory has an ECC */
    }
    REG(FUNNEL) = 3u << 8 | 0xFFu;
    REG(REPLICATOR) = 0u;
    REG(REPLICATOR + 4u) = 0xFFu;
    REG(ETR + CTL) = 0u;
    ready(ETR);
    REG(ETR + RSZ) = PIN_WORDS;
    REG(ETR + MODE) = 0u; /* a buffer, and round again */
    REG(ETR + AXICTL) = 0xFu << 8 | 1u;
    REG(ETR + DBALO) = (uint32_t)took;
    REG(ETR + DBAHI) = 0u;
    if (REG(ETR + DBALO) != (uint32_t)took) {
        /* Once a run has been cut short it is never ready again, whatever is reset, and
         * keeps the place that it had: n6_s.ld has one for it that does not move. */
        pin_puts("the ETR does not take its place\n");
        return;
    }
    REG(ETR + RWP) = (uint32_t)took;
    REG(ETR + RRP) = (uint32_t)took;
    REG(ETR + RWPHI) = 0u;
    REG(ETR + RRPHI) = 0u;
    REG(ETR + FFCR) = 1u | 1u << 4; /* frames, and a flush that is asked for */
    REG(ETR + CTL) = 1u;
    REG(ETF + CTL) = 0u;
    ready(ETF);
    REG(ETF + MODE) = 2u; /* a FIFO */
    REG(ETF + FFCR) = 1u;
    REG(ETF + CTL) = 1u;
}

void pin_end(void)
{
    REG(ETR + FFCR) |= STOP_ON_FLUSH;
    pin_flush();
    ready(ETR);
    pin_say("PIN-ETF ", REG(ETF + STS));
    pin_say("PIN-ETR ", REG(ETR + STS));
    pin_say("PIN-RWP ", REG(ETR + RWP));
    pin_say("PIN-FUNNEL ", REG(FUNNEL));
    pin_print(took, (REG(ETR + RWP) - (uint32_t)took) / 4u);
    REG(ETR + CTL) = 0u;
    REG(ETF + CTL) = 0u;
}
