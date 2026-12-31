/* SPDX-License-Identifier: Apache-2.0 */
/*
 * startup.c - vectors, reset and faults for the RP2350's Cortex-M33.
 *
 * The STM32 platforms take these from ST's start-up assembly. The Pico
 * SDK's crt0 is not a file one can borrow alone -- it wants the SDK's
 * linker script, its binary-info sections and its runtime initialisers
 * -- so this is the part's own: a vector table, the block the boot ROM
 * looks for, and thirty lines of C.
 */

#include "board.h"
#include "board_cmsis.h"

#include "FreeRTOS.h"
#include "task.h"

#include <stdint.h>
#include <string.h>

extern uint32_t _estack[], _main_stack_limit[];
extern uint32_t _sidata[], _sdata[], _edata[], _sbss[], _ebss[];

int main(int argc, char **argv);
void __libc_init_array(void);

void Reset_Handler(void);
void SVC_Handler(void);          /* FreeRTOS's                         */
void PendSV_Handler(void);       /* FreeRTOS's                         */
void xPortSysTickHandler(void);  /* FreeRTOS's (cmake/freertos.cmake)  */
void SysTick_Handler(void);
void board_irq_entry(void);      /* platform.c: every external line    */
#if EMU_SMP
void port_told(void);            /* freertos_smp/: a word of the other core's */
#endif

/* ------------------------------------------------------------------ */
/* What the boot ROM looks for                                         */
/* ------------------------------------------------------------------ */

/*
 * An IMAGE_DEF: the smallest block that says "an Arm image, secure, for
 * the RP2350" (datasheet 5.9.5.1). The boot ROM scans the first 4 KB of
 * flash for one and, without it, takes the flash for empty and waits on
 * USB. With no vector table item in it, the table is the one at the
 * start of the image; with no signature, nothing is checked. The link
 * script puts it straight after the vectors.
 */
__attribute__((section(".image_def"), used)) const uint32_t g_image_def[] = {
    0xFFFFDED3u, /* the block starts                                    */
    0x10210142u, /* IMAGE_TYPE, one word: EXE, secure, Arm, RP2350      */
    0x000001FFu, /* the last item: one word precedes it                 */
    0x00000000u, /* the next block is this one: a loop of one           */
    0xAB123579u, /* the block ends                                      */
};

/* ------------------------------------------------------------------ */
/* Reset                                                               */
/* ------------------------------------------------------------------ */

/*
 * The boot ROM has set the stack from the table. Whatever a debugger or
 * the ROM left in VTOR, MSPLIM and CPACR is stated here rather than
 * assumed: the FPU is off out of reset, and GCC uses its registers for
 * plain moves, so it goes on before any C that could.
 */
__attribute__((naked, noreturn)) void Reset_Handler(void)
{
    __asm volatile("cpsid i\n"
                   "ldr r0, =_main_stack_limit\n"
                   "msr msplim, r0\n"
                   "ldr r0, =_estack\n"
                   "msr msp, r0\n"
                   "ldr r0, =0xE000ED88\n" /* CPACR: CP10 and CP11 */
                   "ldr r1, [r0]\n"
                   "orr r1, r1, #0x00F00000\n"
                   "str r1, [r0]\n"
                   "dsb\n"
                   "isb\n"
                   "b start_c\n");
}

extern const uintptr_t g_vectors[];

__attribute__((used, noreturn)) void start_c(void)
{
    SCB->VTOR = (uint32_t)g_vectors;
    __DSB();

    memcpy(_sdata, _sidata, (size_t)((uintptr_t)_edata - (uintptr_t)_sdata));
    memset(_sbss, 0, (size_t)((uintptr_t)_ebss - (uintptr_t)_sbss));

    /*
     * MemManage, BusFault, UsageFault and SecureFault each on its own
     * vector rather than all escalated to HardFault: the report below
     * names the one it was.
     */
    SCB->SHCSR |= SCB_SHCSR_MEMFAULTENA_Msk | SCB_SHCSR_BUSFAULTENA_Msk |
                  SCB_SHCSR_USGFAULTENA_Msk | SCB_SHCSR_SECUREFAULTENA_Msk;
    __enable_irq();

    __libc_init_array();
    (void)main(0, NULL); /* board_argv() is the command line */
    for (;;) {
        __WFI();
    }
}

/* Required by picolibc's __libc_init_array; no constructors here. */
void _init(void);
void _init(void)
{
}

/* ------------------------------------------------------------------ */
/* Faults                                                              */
/* ------------------------------------------------------------------ */

/*
 * A fault in the emulator is a bug worth stopping on. The STM32s stop
 * without a word, because their console is a UART behind a driver; this
 * one's is a buffer in SRAM that a debugger reads, and it works from
 * here. So the fault says what it was before it stops -- most likely a
 * guest access the passthrough window let through to an address the bus
 * refuses, whose BFAR is then the guest's own.
 */
static void put_text(const char *s)
{
    while (*s != '\0') {
        board_console_putc((uint8_t)*s++);
    }
}

static void put_hex(const char *name, uint32_t v)
{
    put_text(name);
    for (int shift = 28; shift >= 0; shift -= 4) {
        board_console_putc((uint8_t)"0123456789abcdef"[(v >> shift) & 0xFu]);
    }
}

__attribute__((used, noreturn)) void fault_report(const uint32_t *frame)
{
    static const char *const names[] = {"HardFault", "MemManage", "BusFault",
                                        "UsageFault", "SecureFault"};
    const uint32_t vect = __get_IPSR() & 0x1FFu;

    put_text("\nemu: ");
    put_text((vect >= 3u && vect <= 7u) ? names[vect - 3u] : "NMI");
#if EMU_SMP
    put_text(SIO->CPUID != 0u ? " on core 1" : " on core 0");
#endif
    put_hex(" in the firmware: pc ", frame[6]);
    put_hex(" lr ", frame[5]);
    put_hex(" CFSR ", SCB->CFSR);
    put_hex(" HFSR ", SCB->HFSR);
    put_hex(" MMFAR ", SCB->MMFAR);
    put_hex(" BFAR ", SCB->BFAR);
    put_hex(" SFSR ", SCB->SFSR);
    put_text("\n");
    for (;;) {
        /* The state is a debugger's to read. */
    }
}

/*
 * The frame is on the stack the fault interrupted. The main stack's
 * limit is lifted first: a stack that overflowed is a fault this must
 * still be able to report.
 */
static __attribute__((naked)) void Fault_Handler(void)
{
    __asm volatile("movs r0, #0\n"
                   "msr msplim, r0\n"
                   "tst lr, #4\n"
                   "ite eq\n"
                   "mrseq r0, msp\n"
                   "mrsne r0, psp\n"
                   "b fault_report\n");
}

static void DebugMon_Handler(void)
{
}

/* ------------------------------------------------------------------ */
/* The tick                                                            */
/* ------------------------------------------------------------------ */

#if EMU_PC_PROFILE
/*
 * A PC profile, sampled by the tick, as the F746's (stm32f7xx_it.c):
 * -DEMU_PC_PROFILE=<samples> keeps the interrupted pc of the first that
 * many ticks, at 1 kHz, printed after the run (mcu/board.c).
 */
__attribute__((used)) uint32_t g_pc_profile[EMU_PC_PROFILE];
__attribute__((used)) volatile uint32_t g_pc_profile_n;

__attribute__((used)) void pc_profile_take(const uint32_t *frame)
{
    const uint32_t n = g_pc_profile_n;

    if (n < (uint32_t)EMU_PC_PROFILE) {
        g_pc_profile[n] = frame[6]; /* the stacked pc */
        g_pc_profile_n = n + 1u;
    }
}

__attribute__((used)) void systick_body(void);

/* Find the exception frame on whichever stack it was pushed to. */
__attribute__((naked)) void SysTick_Handler(void)
{
    __asm volatile("tst lr, #4\n"
                   "ite eq\n"
                   "mrseq r0, msp\n"
                   "mrsne r0, psp\n"
                   "push {r4, lr}\n"
                   "bl pc_profile_take\n"
                   "pop {r4, lr}\n"
                   "b systick_body\n");
}

void systick_body(void)
#else
void SysTick_Handler(void)
#endif
{
    /*
     * The kernel's alone, which starts it: this port has no vendor HAL to
     * keep time for. And it is not asked whether it runs: with two cores
     * that takes a critical section, which ends by letting interrupts in.
     */
    xPortSysTickHandler();
}

/* ------------------------------------------------------------------ */
/* The vector table                                                    */
/* ------------------------------------------------------------------ */

#define RP2350_LINES 52u /* RP2350.h's last, SPARE_IRQ_5, is 51 */

_Static_assert(SPARE_IRQ_5_IRQn == RP2350_LINES - 1u,
               "the vector table has one entry for each line");

/* At the start of flash, and VTOR wants 7 bits clear for 68 entries: the
 * link script puts it there. */
__attribute__((section(".isr_vector"), used, aligned(512)))
const uintptr_t g_vectors[16u + RP2350_LINES] = {
    [0] = (uintptr_t)_estack,
    [1] = (uintptr_t)Reset_Handler,
    [2] = (uintptr_t)Fault_Handler, /* NMI: nothing raises one */
    [3] = (uintptr_t)Fault_Handler,
    [4] = (uintptr_t)Fault_Handler,
    [5] = (uintptr_t)Fault_Handler,
    [6] = (uintptr_t)Fault_Handler,
    [7] = (uintptr_t)Fault_Handler,
    [11] = (uintptr_t)SVC_Handler,
    [12] = (uintptr_t)DebugMon_Handler,
    [14] = (uintptr_t)PendSV_Handler,
    [15] = (uintptr_t)SysTick_Handler,
    [16 ... 16u + RP2350_LINES - 1u] = (uintptr_t)board_irq_entry,
#if EMU_SMP
    [16u + SIO_IRQ_FIFO_IRQn] = (uintptr_t)port_told,
#endif
};
