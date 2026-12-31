/* SPDX-License-Identifier: Apache-2.0 */
/*
 * portmacro.h - FreeRTOS on the RP2350's two Cortex-M33 at once. See port.c.
 *
 * The kernel's own port for the core (portable/GCC/ARM_CM33_NTZ) runs one of
 * it. This is what SMP asks for in its place: which core this is, two locks,
 * a way to have the other core choose again, and critical sections that the
 * kernel counts in the task.
 */
#ifndef PORTMACRO_H
#define PORTMACRO_H

#include <stdint.h>

#define portCHAR char
#define portFLOAT float
#define portDOUBLE double
#define portLONG long
#define portSHORT short
#define portSTACK_TYPE uint32_t
#define portBASE_TYPE long
#define portPOINTER_SIZE_TYPE uintptr_t

typedef portSTACK_TYPE StackType_t;
typedef long BaseType_t;
typedef unsigned long UBaseType_t;
typedef uint32_t TickType_t;

#define portMAX_DELAY ((TickType_t)0xFFFFFFFFu)
#define portTICK_TYPE_IS_ATOMIC 1

#define portARCH_NAME "RP2350"
#define portSTACK_GROWTH (-1)
#define portHAS_STACK_OVERFLOW_CHECKING 1 /* PSPLIM, a task's own */
#define portTICK_PERIOD_MS ((TickType_t)1000 / configTICK_RATE_HZ)
#define portBYTE_ALIGNMENT 8
#define portNOP() __asm volatile("nop")
#define portINLINE __inline
#define portFORCE_INLINE inline __attribute__((always_inline))

/* ------------------------------------------------------------------ */
/* Interrupts                                                          */
/* ------------------------------------------------------------------ */

/*
 * PRIMASK, all of them: a section is a few hundred cycles, and the lines the
 * guest is given are masked for a longer time by the emulator's own locks
 * (emu/emu_lock.h). With the ISB what was pending is taken before the next
 * instruction, which the kernel counts on when a section ends.
 */
static portFORCE_INLINE void vPortDisableInterrupts(void)
{
    __asm volatile("cpsid i" : : : "memory");
}

static portFORCE_INLINE void vPortEnableInterrupts(void)
{
    __asm volatile("cpsie i\n\tisb" : : : "memory");
}

static portFORCE_INLINE UBaseType_t uxPortSetInterruptMask(void)
{
    UBaseType_t was;

    __asm volatile("mrs %0, primask\n\tcpsid i" : "=r"(was) : : "memory");
    return was;
}

static portFORCE_INLINE void vPortClearInterruptMask(UBaseType_t was)
{
    __asm volatile("msr primask, %0\n\tisb" : : "r"(was) : "memory");
}

static portFORCE_INLINE BaseType_t xPortCheckIfInISR(void)
{
    uint32_t ipsr;

    __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
    return ipsr != 0u ? 1 : 0;
}

#define portDISABLE_INTERRUPTS() vPortDisableInterrupts()
#define portENABLE_INTERRUPTS() vPortEnableInterrupts()
#define portSET_INTERRUPT_MASK() uxPortSetInterruptMask()
#define portCLEAR_INTERRUPT_MASK(x) vPortClearInterruptMask(x)
#define portSET_INTERRUPT_MASK_FROM_ISR() uxPortSetInterruptMask()
#define portCLEAR_INTERRUPT_MASK_FROM_ISR(x) vPortClearInterruptMask(x)

/* ------------------------------------------------------------------ */
/* Yields                                                              */
/* ------------------------------------------------------------------ */

/* ICSR.PENDSVSET, this core's: taken here, or when interrupts are on. */
static portFORCE_INLINE void vPortYield(void)
{
    *(volatile uint32_t *)0xE000ED04u = 1u << 28;
    __asm volatile("dsb\n\tisb" : : : "memory");
}

void vPortYieldCore(BaseType_t core);

#define portYIELD() vPortYield()
#define portEND_SWITCHING_ISR(xSwitchRequired)                                 \
    do {                                                                       \
        if ((xSwitchRequired) != pdFALSE) {                                    \
            vPortYield();                                                      \
        }                                                                      \
    } while (0)
#define portYIELD_FROM_ISR(x) portEND_SWITCHING_ISR(x)
#define portYIELD_CORE(x) vPortYieldCore(x)

/* ------------------------------------------------------------------ */
/* SMP                                                                 */
/* ------------------------------------------------------------------ */

#define portCRITICAL_NESTING_IN_TCB 1
#define portENTER_CRITICAL() vTaskEnterCritical()
#define portEXIT_CRITICAL() vTaskExitCritical()
#define portENTER_CRITICAL_FROM_ISR() vTaskEnterCriticalFromISR()
#define portEXIT_CRITICAL_FROM_ISR(x) vTaskExitCriticalFromISR(x)

void vPortRecursiveLock(unsigned which, BaseType_t acquire);

/* SIO's CPUID: one cycle away, and 0 or 1. */
#define portGET_CORE_ID() ((BaseType_t) * (volatile uint32_t *)0xD0000000u)
#define portCHECK_IF_IN_ISR() xPortCheckIfInISR()
#define portGET_TASK_LOCK() vPortRecursiveLock(0u, 1)
#define portRELEASE_TASK_LOCK() vPortRecursiveLock(0u, 0)
#define portGET_ISR_LOCK() vPortRecursiveLock(1u, 1)
#define portRELEASE_ISR_LOCK() vPortRecursiveLock(1u, 0)

/* How often a round's barrier is looked at before a task sleeps on it
 * (emu_os.c): longer than a slice of the other core's. */
#define portROUND_SPINS 4096u

/* What a core with nothing to run does, from the idle hooks (emu_os.c). */
void vPortIdleWait(void);

#define portTASK_FUNCTION_PROTO(vFunction, pvParameters)                       \
    void vFunction(void *pvParameters) __attribute__((noreturn))
#define portTASK_FUNCTION(vFunction, pvParameters)                             \
    void vFunction(void *pvParameters)

#define portMEMORY_BARRIER() __asm volatile("dmb" : : : "memory")
#define portSOFTWARE_BARRIER() __asm volatile("" : : : "memory")

#define portCONFIGURE_TIMER_FOR_RUN_TIME_STATS()
#define portGET_RUN_TIME_COUNTER_VALUE() 0u

#endif /* PORTMACRO_H */
