/* SPDX-License-Identifier: Apache-2.0 */
/*
 * reset.c - what AIRCR.SYSRESETREQ leaves, asked of the part.
 *
 * The program gives every register it can a value of its own and resets the
 * system; started again, it prints what it finds. Twice: from Thread mode on
 * the process stack with PRIMASK set, and from inside SVCall, which is active
 * then. What it was doing is in a word of SRAM1 that no start-up code clears,
 * and that it is still there is the first answer.
 *
 * Not asked: VTOR, which an F746 has at its boot address and the emulator at
 * the image (armv7m_ops_reset); and what the start-up code writes itself.
 */
#include "diff.h"

#define REG(a) (*(volatile uint32_t *)(a))

#define AIRCR 0xE000ED0Cu
#define VTOR 0xE000ED08u
#define SHCSR 0xE000ED24u
#define DEMCR 0xE000EDFCu
#define CYCCNT 0xE0001004u
#define UNLOCK 0xC5ACCE55u

#define MAGIC 0x52455345u

#ifndef DBG_QUIET /* turns without one, before it is believed (dbg.c) */
#define DBG_QUIET 0x200000u
#endif

static struct {
    uint32_t magic;
    uint32_t starts;
    uint32_t word;
    uint32_t cyccnt;
} keep __attribute__((section(".sram1")));

static uint32_t vectors[32] __attribute__((aligned(128)));

/* name, address, the bits compared, and what `dirty` writes (0: nothing) */
static const struct {
    const char *name;
    uint32_t addr;
    uint32_t mask;
    uint32_t write;
} k_regs[] = {
    {"icsr", 0xE000ED04u, 0xFFFFFFFFu, 0u},
    {"aircr", AIRCR, 0xFFFFFFFFu, 0x05FA0300u},
    {"scr", 0xE000ED10u, 0xFFFFFFFFu, 0x00000014u},
    {"ccr", 0xE000ED14u, 0xFFFFFFFFu, 0x00000318u},
    {"shpr1", 0xE000ED18u, 0xFFFFFFFFu, 0x00506070u},
    {"shpr2", 0xE000ED1Cu, 0xFFFFFFFFu, 0x20000000u}, /* above BASEPRI */
    {"shpr3", 0xE000ED20u, 0xFFFFFFFFu, 0x10200030u},
    {"cfsr", 0xE000ED28u, 0xFFFFFFFFu, 0u},
    {"hfsr", 0xE000ED2Cu, 0xFFFFFFFFu, 0u},
    {"cpacr", 0xE000ED88u, 0xFF0FFFFFu, 0u},
    {"actlr", 0xE000E008u, 0u, 0u},
    {"syst-rvr", 0xE000E014u, 0u, 0x00123456u}, /* unknown at a reset */
    {"syst-csr", 0xE000E010u, 0xFFFFFFFFu, 5u},
    {"iser0", 0xE000E100u, 0xFFFFFFFFu, 0x00000060u},
    {"iser2", 0xE000E108u, 0xFFFFFFFFu, 0x00000001u},
    {"ispr0", 0xE000E200u, 0xFFFFFFFFu, 0x00000020u},
    {"iabr0", 0xE000E300u, 0xFFFFFFFFu, 0u},
    {"ipr1", 0xE000E404u, 0xFFFFFFFFu, 0x30405060u},
    {"ipr16", 0xE000E440u, 0xFFFFFFFFu, 0x80000000u},
    {"mpu-rnr", 0xE000ED98u, 0xFFFFFFFFu, 3u},
    {"mpu-rbar", 0xE000ED9Cu, 0xFFFFFFFFu, 0x60000000u},
    {"mpu-rasr", 0xE000EDA0u, 0xFFFFFFFFu, 0x13070021u},
    {"mpu-ctrl", 0xE000ED94u, 0xFFFFFFFFu, 5u},
    {"fpccr", 0xE000EF34u, 0xFFFFFFFFu, 0x40000000u},
    {"fpcar", 0xE000EF38u, 0u, 0x20001000u},
    {"fpdscr", 0xE000EF3Cu, 0xFFFFFFFFu, 0x03000000u},
    /* MON_EN, MON_REQ and every vector catch but the reset's, which would stop it. */
    {"trcena", DEMCR, 1u << 24, 0x010907F0u},
    {"demcr", DEMCR, 0x000F07F0u, 0u},
    {"dfsr", 0xE000ED30u, 0xFFFFFFFFu, 0u},
    {"fp-ctrl", 0xE0002000u, 0xFFFFFFFFu, 3u},
    {"fp-comp2", 0xE0002010u, 0xFFFFFFFFu, 0x00001235u}, /* where nothing runs */
    {"fp-lar", 0xE0002FB0u, 0u, 1u},
    {"fp-lsr", 0xE0002FB4u, 0xFFFFFFFFu, 0u},
    {"itm-lar", 0xE0000FB0u, 0u, UNLOCK},
    {"itm-ter", 0xE0000E00u, 0xFFFFFFFFu, 0x80000001u},
    {"itm-tpr", 0xE0000E40u, 0xFFFFFFFFu, 0x00000005u},
    {"itm-tcr", 0xE0000E80u, 0xFF7FFFFFu, 0x00410001u},
    {"itm-lsr", 0xE0000FB4u, 0xFFFFFFFFu, 0u},
    {"dwt-lar", 0xE0001FB0u, 0u, UNLOCK},
    {"dwt-comp1", 0xE0001030u, 0xFFFFFFFFu, 0x60001230u},
    {"dwt-mask1", 0xE0001034u, 0xFFFFFFFFu, 3u},
    {"dwt-function1", 0xE0001038u, 0xFEFFFFFFu, 2u},
    {"dwt-ctrl", 0xE0001000u, 0xFFFFFFFFu, 0x40000A01u},
    {"dwt-lsr", 0xE0001FB4u, 0xFFFFFFFFu, 0u},
    {"tpiu-cspsr", 0xE0040004u, 0xFFFFFFFFu, 1u},
    {"tpiu-acpr", 0xE0040010u, 0xFFFFFFFFu, 7u},
    {"tpiu-sppr", 0xE00400F0u, 0xFFFFFFFFu, 2u},
    {"tpiu-ffcr", 0xE0040304u, 0xFFFFFFFFu, 0x00000100u},
    {"etm-lar", 0xE0041FB0u, 0u, UNLOCK},
    {"etm-lsr", 0xE0041FB4u, 0xFFFFFFFFu, 0u},
    {"etm-oslar", 0xE0041300u, 0u, 0u},
    {"etm-traceidr", 0xE0041040u, 0xFFFFFFFFu, 0x15u},
    {"etm-victlr", 0xE0041080u, 0xFFFFFFFFu, 0x00000201u},
};

#define NREGS (sizeof(k_regs) / sizeof(k_regs[0]))

static void put_s(const char *s)
{
    while (*s != '\0') {
        diff_putc(*s++);
    }
}

static void say(const char *name, uint32_t v)
{
    put_s("t ");
    put_s(name);
    diff_putc(' ');
    for (int i = 28; i >= 0; i -= 4) {
        diff_putc("0123456789abcdef"[(v >> i) & 0xFu]);
    }
    diff_putc('\n');
}

#define SPECIAL(name, mask)                                                              \
    do {                                                                                 \
        uint32_t v_;                                                                     \
        __asm__ volatile("mrs %0, " #name : "=r"(v_));                                   \
        say(#name, v_ & (mask));                                                         \
    } while (0)

static void report(void)
{
    uint32_t fpscr;

    say("sram-kept", keep.word);
    say("itcm-kept", REG(0x00001000u));
    SPECIAL(ipsr, 0xFFFFFFFFu);
    SPECIAL(control, 3u); /* FPCA is the compiler's */
    SPECIAL(primask, 0xFFFFFFFFu);
    SPECIAL(faultmask, 0xFFFFFFFFu);
    SPECIAL(basepri, 0xFFFFFFFFu);
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    say("fpscr", fpscr);
    say("cyccnt-runs-on", REG(CYCCNT) - keep.cyccnt < 0x40000000u);
    for (uint32_t i = 0u; i < NREGS; i++) {
        if (k_regs[i].mask != 0u) {
            say(k_regs[i].name, REG(k_regs[i].addr) & k_regs[i].mask);
        }
    }
    say("shcsr", REG(SHCSR));
}

/* A UDF: first a HardFault with FORCED, its UsageFault not enabled. */
__attribute__((naked)) static void skip_handler(void)
{
    __asm__ volatile("ldr r1, [sp, #24]\n"
                     "adds r1, #2\n"
                     "str r1, [sp, #24]\n"
                     "bx lr\n");
}

__attribute__((naked)) static void reset_handler(void)
{
    __asm__ volatile("str r1, [r0]\n"
                     "dsb\n"
                     "b .\n");
}

static void dirty(void)
{
    for (uint32_t i = 0u; i < 32u; i++) {
        vectors[i] = (uint32_t)(uintptr_t)skip_handler;
    }
    vectors[11] = (uint32_t)(uintptr_t)reset_handler;
    REG(VTOR) = (uint32_t)(uintptr_t)vectors;
    REG(DEMCR) = 1u << 24 | 1u << 16; /* DebugMonitor, for DFSR */
    REG(0xE000ED30u) = 0x1Fu; /* HALTED is the probe's */
    REG(0xE0002FB0u) = UNLOCK;
    __asm__ volatile("dsb; isb");
    __asm__ volatile("bkpt #1" ::: "r0", "r1", "r2", "r3", "r12", "cc", "memory");
    __asm__ volatile("udf #1" ::: "r0", "r1", "r2", "r3", "r12", "cc", "memory");
    __asm__ volatile("cpsid i");
    REG(DEMCR) |= 1u << 24;
    for (uint32_t i = 0u; i < NREGS; i++) {
        if (k_regs[i].write != 0u) {
            REG(k_regs[i].addr) = k_regs[i].write;
        }
    }
    REG(SHCSR) = 0x00070000u;
    keep.word = 0xC0FFEE00u + keep.starts;
    REG(0x00001000u) = 0x17C30000u + keep.starts;
    __asm__ volatile("vmsr fpscr, %0" ::"r"(0xF3000000u));
    __asm__ volatile("msr basepri, %0" ::"r"(0x40u));
    __asm__ volatile("dsb; isb");
    for (volatile uint32_t n = 0u; n < 20000u; n++) { /* the console's last */
    }
    keep.cyccnt = REG(CYCCNT);
    keep.magic = MAGIC;
}

int main(void)
{
    if (keep.magic != MAGIC) {
        keep.starts = 0u;
    }
    keep.magic = 0u; /* a start that is a probe's is the first again */
    keep.starts++;
    diff_putc('\n'); /* what the line says before its first start bit */
    say("start", keep.starts);
    if (keep.starts > 1u) {
        report();
    }
    if (keep.starts == 1u) {
        /* The BKPT is DebugMonitor's only where no debugger is, and run.py's goes. */
        put_s("DBG-WAIT\n");
        for (uint32_t i = 0u, quiet = 0u; i < 0x4000000u && quiet < DBG_QUIET; i++) {
            quiet = (REG(0xE000EDF0u) & 1u) != 0u ? 0u : quiet + 1u;
        }
        dirty();
        __asm__ volatile("mov r2, sp\n"
                         "msr psp, r2\n"
                         "movs r2, #2\n"
                         "msr control, r2\n"
                         "isb\n"
                         "str %1, [%0]\n"
                         "dsb\n"
                         "b .\n"
                         ::"r"(AIRCR), "r"(0x05FA0004u)
                         : "r2");
    }
    if (keep.starts == 2u) {
        dirty();
        /* BASEPRI holds the interrupt that is pending, and not SVCall. */
        __asm__ volatile("mov r0, %0\n"
                         "mov r1, %1\n"
                         "cpsie i\n"
                         "svc #0\n"
                         ::"r"(AIRCR), "r"(0x05FA0004u)
                         : "r0", "r1");
    }
    put_s("DIFF-END\n");
    diff_stop();
}
