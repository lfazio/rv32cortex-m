/* SPDX-License-Identifier: Apache-2.0 */
/*
 * execprio.c - one function the MPU makes execute-never, called where the
 * MPU applies and where it does not.
 *
 * With MPU_CTRL.HFNMIENA clear the MPU says nothing at a negative priority:
 * in a HardFault or an NMI handler, or with FAULTMASK set, the default map
 * answers and `leaf` runs. In a handler of any other exception, or in the
 * thread, the same address is an IACCVIOL. Handler mode and privilege are
 * the same in a HardFault's handler and in SVCall's, so a translator that
 * tells blocks apart by those alone runs in the second what it was allowed
 * to translate in the first.
 *
 * And the MPU turned on from inside the HardFault handler, which changes
 * nothing there and everything after it, with no barrier: none is owed for
 * the handler's own code, and the exception return is one for the rest.
 *
 * It ends in a lockup: with FAULTMASK set the MPU is made to apply after
 * all, with nothing in it, by a store in the middle of a block, and the
 * next instruction is refused where nothing can take the fault. How many
 * instructions that was is for same-on-both-backends.py to compare.
 */

#include <stdint.h>

#define REG(a) (*(volatile uint32_t *)(a))
#define UART (*(volatile uint8_t *)0x10000000u)
#define ICSR REG(0xE000ED04u)
#define VTOR REG(0xE000ED08u)
#define SHPR2 REG(0xE000ED1Cu)
#define SHCSR REG(0xE000ED24u)
#define CFSR REG(0xE000ED28u)
#define HFSR REG(0xE000ED2Cu)
#define MPU_CTRL REG(0xE000ED94u)
#define MPU_RNR REG(0xE000ED98u)
#define MPU_RBAR REG(0xE000ED9Cu)
#define MPU_RASR REG(0xE000EDA0u) /* RLAR on ARMv8-M */

#define ON 5u /* ENABLE, PRIVDEFENA; not HFNMIENA */
#define CALLS 20u

uint32_t leaf(uint32_t n);
void hard_entry(void);
void nmi_entry(void);
void mem_entry(void);
void svc_entry(void);
void stop_entry(void);
void hard(uint32_t *frame);
void nmi(void);
void mem(uint32_t *frame);
void svc(void);
void unexpected(uint32_t *frame, uint32_t exc);
void HardFault_Handler(void);
void SysTick_Handler(void);
void IRQ0_Handler(void);

__asm__(".syntax unified\n"
        ".text\n"
        ".balign 32\n"
        ".thumb_func\n.global leaf\n"
        "leaf: adds r0, #1\n"
        "      bx   lr\n"
        ".balign 32\n"
        ".thumb_func\n.global hard_entry\n"
        "hard_entry: mov r0, sp\n"
        "      b.w  hard\n"
        ".thumb_func\n.global nmi_entry\n"
        "nmi_entry: b.w nmi\n"
        ".thumb_func\n.global mem_entry\n"
        "mem_entry: mov r0, sp\n"
        "      b.w  mem\n"
        ".thumb_func\n.global svc_entry\n"
        "svc_entry: b.w svc\n"
        ".thumb_func\n.global stop_entry\n"
        "stop_entry: mov r0, sp\n"
        "      mrs  r1, ipsr\n"
        "      b.w  unexpected\n");

static uint32_t g_vec[64] __attribute__((aligned(512)));
static volatile uint32_t g_ran, g_refused, g_enable;
static uint32_t g_bad;

static void ps_(const char *s)
{
    while (*s != '\0') {
        UART = (uint8_t)*s++;
    }
}

static void pd_(uint32_t v)
{
    char b[11];
    uint32_t i = sizeof(b);

    b[--i] = '\0';
    do {
        b[--i] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0u);
    ps_(&b[i]);
}

static void px_(uint32_t v)
{
    for (int32_t i = 28; i >= 0; i -= 4) {
        UART = (uint8_t)"0123456789abcdef"[(v >> i) & 15u];
    }
}

/* A refused call comes back with its argument: mem() returns for it. */
static __attribute__((noinline)) void calls(void)
{
    for (uint32_t i = 0u; i < CALLS; i++) {
        if (leaf(i) == i + 1u) {
            g_ran++;
        }
    }
}

void unexpected(uint32_t *frame, uint32_t exc)
{
    ps_("EXECPRIO-FAULT exception ");
    pd_(exc);
    ps_(" cfsr ");
    px_(CFSR);
    ps_(" pc ");
    px_(frame[6]);
    ps_("\n");
    __asm__ volatile("bkpt #0");
}

void HardFault_Handler(void) { __asm__ volatile("bkpt #1"); }
void SysTick_Handler(void) { __asm__ volatile("bkpt #2"); }
void IRQ0_Handler(void) { __asm__ volatile("bkpt #3"); }

/* From a UDF, UsageFault not enabled. */
void hard(uint32_t *frame)
{
    if (HFSR != (1u << 30) || CFSR != (1u << 16)) {
        unexpected(frame, 3u);
    }
    CFSR = 1u << 16;
    HFSR = 1u << 30;
    if (g_enable != 0u) {
        calls();
        MPU_CTRL = g_enable - 1u;
    }
    calls();
    frame[6] += 2u;
}

void nmi(void) { calls(); }
void svc(void) { calls(); }

void mem(uint32_t *frame)
{
    if (CFSR != 1u || frame[6] != ((uint32_t)leaf & ~1u)) {
        unexpected(frame, 4u);
    }
    CFSR = 1u;
    g_refused++;
    frame[6] = frame[5] & ~1u;
}

enum { THREAD, SVCALL, NMI, HARDFAULT, FAULTMASK };

static void ask(const char *what, uint32_t where, uint32_t ran,
                uint32_t refused)
{
    g_ran = 0u;
    g_refused = 0u;
    switch (where) {
    case THREAD:
        calls();
        break;
    case SVCALL:
        __asm__ volatile("svc #0" ::: "memory");
        break;
    case NMI:
        ICSR = 1u << 31;
        __asm__ volatile("dsb\n isb" ::: "memory");
        break;
    case HARDFAULT:
        __asm__ volatile("udf #0" ::: "memory");
        break;
    default:
        __asm__ volatile("cpsid f" ::: "memory");
        calls();
        __asm__ volatile("cpsie f" ::: "memory");
        break;
    }
    ps_(what);
    ps_(": ran ");
    pd_(g_ran);
    ps_(" refused ");
    pd_(g_refused);
    if (g_ran != ran || g_refused != refused) {
        ps_(" FAIL");
        g_bad++;
    }
    ps_("\n");
}

static void mpu(uint32_t ctrl)
{
    MPU_CTRL = ctrl;
    __asm__ volatile("dsb\n isb" ::: "memory");
}

int main(void)
{
    const uint32_t at = (uint32_t)leaf & ~1u;

    for (uint32_t i = 0u; i < 64u; i++) {
        g_vec[i] = (uint32_t)stop_entry;
    }
    g_vec[2] = (uint32_t)nmi_entry;
    g_vec[3] = (uint32_t)hard_entry;
    g_vec[4] = (uint32_t)mem_entry;
    g_vec[11] = (uint32_t)svc_entry;
    VTOR = (uint32_t)g_vec;
    SHPR2 = 0x80000000u;  /* SVCall, under MemManage */
    SHCSR |= 1u << 16;    /* MemManage alone */
    MPU_RNR = 0u;
#if __ARM_ARCH >= 8
    MPU_RBAR = at | (1u << 1) | 1u; /* read-write for all, XN */
    MPU_RASR = at | 1u;             /* its limit is its own 32 bytes */
#else
    MPU_RBAR = at;
    MPU_RASR = (1u << 28) | (3u << 24) | (4u << 1) | 1u;
#endif

    /* Allowed first each time, and the MPU written before each: a JIT that
     * had been refused the address would remember that, and ask no more. */
    mpu(ON);
    ask("on, HardFault", HARDFAULT, CALLS, 0u);
    ask("on, SVCall", SVCALL, 0u, CALLS);
    ask("on, HardFault", HARDFAULT, CALLS, 0u);
    mpu(ON);
    ask("on, NMI", NMI, CALLS, 0u);
    ask("on, SVCall", SVCALL, 0u, CALLS);
    ask("on, NMI", NMI, CALLS, 0u);
    mpu(ON);
    ask("on, FAULTMASK", FAULTMASK, CALLS, 0u);
    ask("on, thread", THREAD, 0u, CALLS);
    ask("on, FAULTMASK", FAULTMASK, CALLS, 0u);
    mpu(0u);
    ask("off, SVCall", SVCALL, CALLS, 0u);
    ask("off, thread", THREAD, CALLS, 0u);
    g_enable = 1u + ON;
    ask("on in HardFault", HARDFAULT, 2u * CALLS, 0u);
    ask("then SVCall", SVCALL, 0u, CALLS);
    ask("then thread", THREAD, 0u, CALLS);
    g_enable = 1u;
    ask("off in HardFault", HARDFAULT, 2u * CALLS, 0u);
    ask("then SVCall", SVCALL, CALLS, 0u);
    ask("then thread", THREAD, CALLS, 0u);
    ps_(g_bad == 0u ? "EXECPRIO-OK\n" : "EXECPRIO-FAILED\n");
    mpu(ON);
    __asm__ volatile("   cpsid f\n"
                     "   movs  r0, #3\n" /* ENABLE, HFNMIENA */
                     "   movs  r1, #9\n"
                     "1: subs  r1, #1\n"
                     "   bne   1b\n"
                     "   str   r0, [%0]\n"
                     "   adds  r1, #1\n"
                     "   adds  r1, #1\n"
                     "   bkpt  #0\n"
                     :: "r"(&MPU_CTRL) : "r0", "r1", "cc", "memory");
    return 0;
}
