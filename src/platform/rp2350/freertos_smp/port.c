/* SPDX-License-Identifier: Apache-2.0 */
/*
 * port.c - FreeRTOS on the RP2350's two Cortex-M33 at once.
 *
 * A core runs a task as the kernel's own port has it: on the process stack,
 * its registers on that stack while it does not run, PendSV to change it.
 * What two of them add:
 *
 *   - each starts in an idle task of its own, core 0 from the kernel's
 *     start and core 1 from the boot ROM, which waits for the address to go
 *     to (smp.c);
 *   - one has the other choose again with a word in the FIFO between them.
 *     It is an interrupt there, whose handler empties the FIFO and pends its
 *     own PendSV. The guest cannot reach the FIFO (platform.c), and the
 *     doorbells, which would do as well, it can;
 *   - the kernel's two locks, which a core may take again while it has them;
 *   - the tick on core 0 alone.
 *
 * PSPLIM_NS is not saved with a task, though it is where a core finds what
 * is per core: it is the core's, and each task keeps to one (emu_os.c).
 */

#include "FreeRTOS.h"
#include "task.h"

#include "board_cmsis.h"
#include "hardware/platform_defs.h"
#include "hardware/regs/sio.h"
#include "smp.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

/* The first member of a TCB is the top of its stack. */
extern void *volatile pxCurrentTCBs[configNUMBER_OF_CORES];

#define XPSR_T 0x01000000u
/* To Thread mode on the process stack, no FP frame, Secure from Secure. */
#define FIRST_EXC_RETURN 0xFFFFFFFDu

#define LOWEST 15u /* of the four bits' priorities */

/* ------------------------------------------------------------------ */
/* A task's stack                                                      */
/* ------------------------------------------------------------------ */

/* A task function that returned: nothing is behind it. */
static void task_returned(void)
{
    configASSERT(pdFALSE);
    for (;;) {
    }
}

/*
 * From low to high as PendSV leaves it: the limit, EXC_RETURN, r4 to r11,
 * and the frame of the exception.
 */
StackType_t *pxPortInitialiseStack(StackType_t *top, StackType_t *end,
                                   TaskFunction_t code, void *params)
{
    static const uint32_t others = 0u;

    *--top = XPSR_T;
    *--top = (uint32_t)(uintptr_t)code & ~1u;
    *--top = (uint32_t)(uintptr_t)task_returned;
    for (unsigned i = 0u; i < 4u; i++) {
        *--top = others; /* r12, r3, r2, r1 */
    }
    *--top = (uint32_t)(uintptr_t)params;
    for (unsigned i = 0u; i < 8u; i++) {
        *--top = others; /* r11 to r4 */
    }
    *--top = FIRST_EXC_RETURN;
    *--top = ((uint32_t)(uintptr_t)end + 7u) & ~7u;
    return top;
}

/* ------------------------------------------------------------------ */
/* Switching                                                           */
/* ------------------------------------------------------------------ */

/* With the registers of the task that ran on its stack: the next one's. */
__attribute__((used)) uint32_t *port_switch(uint32_t *sp)
{
    const BaseType_t core = portGET_CORE_ID();
    const UBaseType_t was = portSET_INTERRUPT_MASK_FROM_ISR();

    *(uint32_t **)pxCurrentTCBs[core] = sp;
    vTaskSwitchContext(core);
    sp = *(uint32_t **)pxCurrentTCBs[core];
    portCLEAR_INTERRUPT_MASK_FROM_ISR(was);
    return sp;
}

__attribute__((naked)) void PendSV_Handler(void)
{
    __asm volatile("mrs     r0, psp\n"
                   "tst     lr, #0x10\n" /* clear: the frame has FP room */
                   "it      eq\n"
                   "vstmdbeq r0!, {s16-s31}\n"
                   "mrs     r2, psplim\n"
                   "mov     r3, lr\n"
                   "stmdb   r0!, {r2-r11}\n"
                   "bl      port_switch\n"
                   "ldmia   r0!, {r2-r11}\n"
                   "tst     r3, #0x10\n"
                   "it      eq\n"
                   "vldmiaeq r0!, {s16-s31}\n"
                   "msr     psplim, r2\n"
                   "msr     psp, r0\n"
                   "bx      r3\n");
}

__attribute__((used)) uint32_t *port_first(void)
{
    return *(uint32_t **)pxCurrentTCBs[portGET_CORE_ID()];
}

/* The first task of a core, and nothing else: start_first(). */
__attribute__((naked)) void SVC_Handler(void)
{
    __asm volatile("bl      port_first\n"
                   "ldmia   r0!, {r2-r11}\n"
                   "msr     psplim, r2\n"
                   "msr     psp, r0\n"
                   "movs    r0, #0\n"
                   "msr     basepri, r0\n"
                   "isb\n"
                   "bx      r3\n");
}

/*
 * On the interrupts' stack from its top: what called this is over. The
 * kernel's own interrupts wait behind BASEPRI until the process stack is
 * there: one of them pends PendSV, which would save a task that is none.
 */
__attribute__((naked, noreturn)) static void start_first(uint32_t *top)
{
    (void)top;
    __asm volatile("msr     msp, r0\n"
                   "movs    r0, #0x10\n" /* all but the highest priority */
                   "msr     basepri, r0\n"
                   "cpsie   i\n"
                   "dsb\n"
                   "isb\n"
                   "svc     0\n"
                   "b       .\n");
}

/* ------------------------------------------------------------------ */
/* Between the cores                                                   */
/* ------------------------------------------------------------------ */

/* A FIFO that is full has a word that the other core has not looked at. */
void vPortYieldCore(BaseType_t core)
{
    if (core == portGET_CORE_ID()) {
        vPortYield();
    } else if ((SIO->FIFO_ST & SIO_FIFO_ST_RDY_BITS) != 0u) {
        __DMB();
        SIO->FIFO_WR = 1u;
    }
}

void port_told(void);
void port_told(void)
{
    while ((SIO->FIFO_ST & SIO_FIFO_ST_VLD_BITS) != 0u) {
        (void)SIO->FIFO_RD;
    }
    SIO->FIFO_ST = 0xFFu; /* its flags, which hold the line up too */
    vPortYield();
}

typedef struct {
    atomic_long owner; /* core, or -1 */
    unsigned count; /* only touched by the owner */
} port_lock_t;

static port_lock_t s_lock[2] = {{-1, 0u}, {-1, 0u}};

/* Interrupts are off whenever the kernel comes here. */
void vPortRecursiveLock(unsigned which, BaseType_t acquire)
{
    port_lock_t *const l = &s_lock[which];
    const long me = (long)portGET_CORE_ID();

    if (!acquire) {
        configASSERT(atomic_load_explicit(&l->owner, memory_order_relaxed) == me);
        if (--l->count == 0u) {
            atomic_store_explicit(&l->owner, -1, memory_order_release);
        }
        return;
    }
    if (atomic_load_explicit(&l->owner, memory_order_relaxed) != me) {
        long expected;

        do {
            expected = -1;
        } while (!atomic_compare_exchange_weak_explicit(
            &l->owner, &expected, me, memory_order_acquire,
            memory_order_relaxed));
    }
    l->count++;
}

/* ------------------------------------------------------------------ */
/* The tick, and waiting                                               */
/* ------------------------------------------------------------------ */

void xPortSysTickHandler(void);
void xPortSysTickHandler(void)
{
    const UBaseType_t was = taskENTER_CRITICAL_FROM_ISR();
    const BaseType_t choose = xTaskIncrementTick();

    taskEXIT_CRITICAL_FROM_ISR(was);
    portYIELD_FROM_ISR(choose);
}

/*
 * Core 1 sleeps, between two rounds or for the whole run of a guest with one
 * core. Core 0 does not: its cycle counter is the guest's clock and stops
 * while it sleeps, and what it waits for is the end of a slice that began
 * with its own. In SRAM, to leave the flash to the other.
 */
__attribute__((section(".ramfunc"), noinline)) void vPortIdleWait(void)
{
    if (portGET_CORE_ID() != 0) {
        __WFI();
        return;
    }
    for (unsigned i = 0u; i < 64u; i++) {
        portNOP();
    }
}

/* ------------------------------------------------------------------ */
/* Starting                                                            */
/* ------------------------------------------------------------------ */

/* Each core's own: its interrupts' priorities, and the FIFO's line. */
static void start_here(void)
{
    portDISABLE_INTERRUPTS();
    NVIC_SetPriority(PendSV_IRQn, LOWEST);
    NVIC_SetPriority(SysTick_IRQn, LOWEST);
    NVIC_SetPriority(SVCall_IRQn, 0u);
    NVIC_SetPriority(SIO_IRQ_FIFO_IRQn, LOWEST);
    while ((SIO->FIFO_ST & SIO_FIFO_ST_VLD_BITS) != 0u) {
        (void)SIO->FIFO_RD;
    }
    SIO->FIFO_ST = 0xFFu;
    NVIC_ClearPendingIRQ(SIO_IRQ_FIFO_IRQn);
    NVIC_EnableIRQ(SIO_IRQ_FIFO_IRQn);
}

/*
 * Neither runs a task before the other can be told to yield: start_here()
 * empties the FIFO, and a word lost there is a task that the kernel waits
 * for and that never gives way.
 */
static _Atomic(bool) s_ready[2];

static void meet(unsigned me)
{
    start_here();
    atomic_store(&s_ready[me], true);
    while (!atomic_load(&s_ready[me ^ 1u])) {
    }
}

/* Core 1, from smp.c: what is its own has been set up. */
static void core1_main(uint32_t *top)
{
    meet(1u);
    start_first(top);
}

BaseType_t xPortStartScheduler(void)
{
    portDISABLE_INTERRUPTS();
    /* The boot ROM's words go through the FIFO: before it is the kernel's. */
    rp2350_core1_start(core1_main);
    meet(0u);

    SysTick->CTRL = 0u;
    SysTick->LOAD = configCPU_CLOCK_HZ / configTICK_RATE_HZ - 1u;
    SysTick->VAL = 0u;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_TICKINT_Msk |
                    SysTick_CTRL_ENABLE_Msk;
    start_first(rp2350_interrupt_stack(0u));
}

void vPortEndScheduler(void)
{
    configASSERT(pdFALSE); /* a board has nothing to go back to */
}
