/* SPDX-License-Identifier: Apache-2.0 */
/*
 * smp.c - the RP2350's second core, and what is each core's own.
 *
 * Compiled for -DEMU_OS_SMP=ON alone (cmake/freertos.cmake): an emulated core
 * on each of the part's two. Without it core 1 stays in the boot ROM.
 *
 * **What is per core is thread-local to the compiler** (EMU_PER_CORE), and an
 * Armv8-M core has no register for a thread pointer. PSPLIM_NS is one that
 * holds a word for each core and does nothing here: it limits the process
 * stack of a Non-secure state that no code of this firmware ever enters. Its
 * low three bits are always 0, as a thread pointer's are.
 */

#include "smp.h"

#include "board.h"
#include "board_cmsis.h"
#include "hardware/platform_defs.h"
#include "hardware/regs/psm.h"
#include "hardware/regs/sio.h"

#include <stdbool.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* The thread pointer                                                  */
/* ------------------------------------------------------------------ */

extern char __tls_base[];  /* core 0's, which has the initial values */
extern char __tls1_base[]; /* and core 1's */
extern char __arm32_tls_tcb_offset[];
void _init_tls(void *tls);

void board_tls_set(void *tls)
{
    __asm volatile("msr psplim_ns, %0"
                   :
                   : "r"((uintptr_t)tls - (uintptr_t)__arm32_tls_tcb_offset));
}

/* The AAPCS's: r0, and no other register changed. */
__attribute__((naked, used)) void __aeabi_read_tp(void)
{
    __asm volatile("mrs r0, psplim_ns\n"
                   "bx  lr\n");
}

/* ------------------------------------------------------------------ */
/* Core 1                                                              */
/* ------------------------------------------------------------------ */

/* Core 0's is the link script's, 4 KB for start-up and faults too. */
extern uint32_t _estack[];
static uint32_t g_stack1[256] __attribute__((aligned(8)));

uint32_t *rp2350_interrupt_stack(unsigned core)
{
    return core == 0u ? _estack : &g_stack1[256];
}

static void (*g_main1)(uint32_t *top);

#define ACTLR_EXTEXCLALL (1u << 29) /* the M33's, and CMSIS has no name for it */

/* As core 0's start-up has it: startup.c. */
static void set_up(void)
{
    SCB->SHCSR |= SCB_SHCSR_MEMFAULTENA_Msk | SCB_SHCSR_BUSFAULTENA_Msk |
                  SCB_SHCSR_USGFAULTENA_Msk | SCB_SHCSR_SECUREFAULTENA_Msk;
    /*
     * An exclusive goes to the monitor that both cores share only if its
     * address is shareable, which without an MPU no address is: without this
     * bit two STREX to one word both succeed (tests/armv7m-diff/mp.c).
     */
    SCnSCB->ACTLR |= ACTLR_EXTEXCLALL;
    __DSB();
    __ISB();
}

__attribute__((used, noreturn)) void core1_c(void)
{
    set_up();
    _init_tls(__tls1_base);
    board_tls_set(__tls1_base);
    g_main1(rp2350_interrupt_stack(1u));
    for (;;) {
    }
}

__attribute__((naked)) static void core1_entry(void)
{
    __asm volatile("cpsid i\n"
                   "ldr r0, =g_stack1\n"
                   "msr msplim, r0\n"
                   "ldr r0, =0xE000ED88\n" /* CPACR: CP10 and CP11 */
                   "ldr r1, [r0]\n"
                   "orr r1, r1, #0x00F00000\n"
                   "str r1, [r0]\n"
                   "dsb\n"
                   "isb\n"
                   "b core1_c\n");
}

/* About a tenth of a second for each step: a core that is there answers in
 * microseconds. */
#define TURNS 2000000u

static bool wait_for(uint32_t bit)
{
    for (uint32_t n = TURNS; (SIO->FIFO_ST & bit) == 0u; n--) {
        if (n == 0u) {
            return false;
        }
    }
    return true;
}

static void drain(void)
{
    while ((SIO->FIFO_ST & SIO_FIFO_ST_VLD_BITS) != 0u) {
        (void)SIO->FIFO_RD;
    }
}

/*
 * Core 1 into the boot ROM, whatever it was doing: a debugger that starts
 * the firmware again without a reset of the chip finds it in the last one's.
 *
 * It waits there for the redundancy coprocessor's salt, which core 0's boot
 * ROM gives them both. A firmware that a debugger started in the ROM's place
 * has to -- and only that one, for a salt given twice is a fault (3.6.3.1).
 */
static bool to_the_rom(void)
{
    uint32_t salted;

    SCB->CPACR |= 3u << 14; /* the coprocessor, CP7 */
    __DSB();
    __ISB();
    __asm volatile("mrc p7, #1, %0, c0, c0, #0" : "=r"(salted));
    if (salted != 0xA500A500u) {
        __asm volatile("mcrr p7, #8, %0, %0, c0\n\t"
                       "mcrr p7, #8, %0, %0, c1\n\tsev"
                       :
                       : "r"(0x5A17u));
    }
    *(volatile uint32_t *)((uintptr_t)&PSM->FRCE_OFF + 0x2000u) =
        PSM_FRCE_OFF_PROC1_BITS;
    while ((PSM->FRCE_OFF & PSM_FRCE_OFF_PROC1_BITS) == 0u) {
    }
    drain();
    *(volatile uint32_t *)((uintptr_t)&PSM->FRCE_OFF + 0x3000u) =
        PSM_FRCE_OFF_PROC1_BITS;
    return wait_for(SIO_FIFO_ST_VLD_BITS);
}

/* The boot ROM's six words (5.3): each comes back, or it is begun again. */
static bool launch(void)
{
    const uint32_t words[6] = {0u, 0u, 1u, SCB->VTOR,
                               (uint32_t)(uintptr_t)&g_stack1[256],
                               (uint32_t)(uintptr_t)core1_entry};
    unsigned i = 0u;

    for (unsigned tries = 0u; i < 6u && tries < 100u; tries++) {
        if (words[i] == 0u) {
            drain();
            __SEV();
        }
        if (!wait_for(SIO_FIFO_ST_RDY_BITS)) {
            return false;
        }
        SIO->FIFO_WR = words[i];
        __SEV();
        if (!wait_for(SIO_FIFO_ST_VLD_BITS)) {
            return false;
        }
        i = SIO->FIFO_RD == words[i] ? i + 1u : 0u;
    }
    return i == 6u;
}

void rp2350_core1_start(void (*main)(uint32_t *top))
{
    static const char k_said[] = "emu: the RP2350's core 1 does not answer\n";
    int status = 1;

    g_main1 = main;
    set_up();
    if (to_the_rom() && launch()) {
        return;
    }
    /* No scheduler yet, and nobody to share the console with. */
    for (const char *s = k_said; *s != '\0'; s++) {
        board_console_putc((uint8_t)*s);
    }
    board_fatal(&status);
}
