/* SPDX-License-Identifier: Apache-2.0 */
/*
 * v6m.c - what a Cortex-M0+ does that a Cortex-M4 does not.
 *
 * The rest of ARMv6-M is ARMv7-M's with less in it, and the other guests
 * ask that. Here is the difference, as a program meets it, each line's
 * expectation from the manual (ARM DDI 0419E):
 *
 *   - an instruction that ARMv7-M added is UNDEFINED, and an address that is
 *     not aligned is a fault, in a load that has run aligned fifty times
 *     as much as in one alone;
 *   - every fault is a HardFault, there being nothing else for it to be,
 *     and SVC where SVCall cannot preempt is one too, with the address
 *     behind it;
 *   - the MPU's refusal is one as well, whose handler, at a negative
 *     priority, runs what the thread was refused: the same address, mode
 *     and privilege as in SVCall's handler, which is refused it again
 *     (see execprio.c);
 *   - 32 interrupts at four priorities, the two top bits of a byte.
 *
 * It ends in a lockup, a fault in HardFault's handler. How many
 * instructions that was is for same-on-both-backends.py to compare.
 */

#include <stdint.h>

#define REG(a) (*(volatile uint32_t *)(a))
#define UART (*(volatile uint8_t *)0x10000000u)
#define ISER REG(0xE000E100u)
#define ISPR REG(0xE000E200u)
#define IPR(n) REG(0xE000E400u + 4u * (n))
#define ICSR REG(0xE000ED04u)
#define VTOR REG(0xE000ED08u)
#define SHPR2 REG(0xE000ED1Cu)
#define MPU_CTRL REG(0xE000ED94u)
#define MPU_RNR REG(0xE000ED98u)
#define MPU_RBAR REG(0xE000ED9Cu)
#define MPU_RASR REG(0xE000EDA0u)

#define CALLS 20u

uint32_t leaf(uint32_t n);
void hard_entry(void);
void hard(uint32_t *frame);
void svc(void);
void irq0(void);
void irq30(void);
void irq31(void);
void stop_entry(void);
void unexpected(uint32_t *frame, uint32_t exc);
void HardFault_Handler(void);
void SysTick_Handler(void);
void IRQ0_Handler(void);

/* `leaf` has the smallest region there is to itself, 256 bytes. */
__asm__(".syntax unified\n"
        ".text\n"
        ".balign 256\n"
        ".thumb_func\n.global leaf\n"
        "leaf: adds r0, #1\n"
        "      bx   lr\n"
        ".balign 256\n"
        ".thumb_func\n.global hard_entry\n"
        "hard_entry:\n"
        "      mov  r0, sp\n"
        "      ldr  r1, =hard\n"
        "      bx   r1\n"
        ".thumb_func\n.global stop_entry\n"
        "stop_entry:\n"
        "      mov  r0, sp\n"
        "      mrs  r1, ipsr\n"
        "      ldr  r2, =unexpected\n"
        "      bx   r2\n"
        ".ltorg\n");

/*
 * One instruction each and a return, which the handler makes for the one
 * that faults: it goes on at the frame's lr. Called with r0 one past a
 * word, and no register changed by any of them but r0-r3 and r12.
 */
#define ONE(name, code)                                                      \
    void name(uint32_t);                                                     \
    __asm__(".thumb_func\n.global " #name "\n" #name ": " code               \
            "\n bx lr\n")

ONE(o_cbz, ".short 0xB108");           /* cbz   r0, . + 6              */
ONE(o_cbnz, ".short 0xB908");          /* cbnz  r0, . + 6              */
ONE(o_it, ".short 0xBF08");            /* it    eq                     */
ONE(o_cpsf, ".short 0xB671");          /* cpsid f                      */
ONE(o_cpsif, ".short 0xB673");         /* cpsid if                     */
ONE(o_movw, ".short 0xF240, 0x0301");  /* movw  r3, #1                 */
ONE(o_movwide, ".short 0xF04F, 0x0301"); /* mov.w r3, #1               */
ONE(o_bw, ".short 0xF000, 0xB801");    /* b.w   . + 6                  */
ONE(o_bcw, ".short 0xF000, 0x8001");   /* beq.w . + 6                  */
ONE(o_ldrw, ".short 0xF8D0, 0x3000");  /* ldr.w r3, [r0]               */
ONE(o_udiv, ".short 0xFBB1, 0xF3F2");  /* udiv  r3, r1, r2             */
ONE(o_umull, ".short 0xFBA1, 0x3C02"); /* umull r3, r12, r1, r2        */
ONE(o_ldrex, ".short 0xE850, 0x3F00"); /* ldrex r3, [r0]               */
ONE(o_clrex, ".short 0xF3BF, 0x8F2F"); /* clrex                        */
ONE(o_tbb, ".short 0xE8D0, 0xF001");   /* tbb   [r0, r1]               */
ONE(o_vmov, ".short 0xEE00, 0x3A10");  /* vmov  s0, r3                 */
ONE(o_udf, "udf #0");
ONE(o_ldr, "ldr r3, [r0]");
ONE(o_ldrh, "ldrh r3, [r0]");
ONE(o_str, "str r3, [r0]");
ONE(o_strh, "strh r3, [r0]");
ONE(o_ldm, "ldm r0!, {r1, r2}");
ONE(o_stm, "stm r0!, {r1, r2}");

static void (*const k_refused[])(uint32_t) = {
    o_cbz,  o_cbnz,  o_it,    o_cpsf,  o_cpsif, o_movw, o_movwide, o_bw,
    o_bcw,  o_ldrw,  o_udiv,  o_umull, o_ldrex, o_clrex, o_tbb,    o_vmov,
    o_udf,  o_ldr,   o_ldrh,  o_str,   o_strh,  o_ldm,  o_stm,
};
#define N_REFUSED (sizeof(k_refused) / sizeof(k_refused[0]))

/* These run, beside them: a nop, a yield, cpsid i, barriers, and an aligned
 * load of each width. */
ONE(r_hints, "nop\n yield\n wfe\n sev\n cpsid i\n cpsie i");
ONE(r_bars, "dsb\n dmb\n isb");
ONE(r_loads, "subs r0, #1\n ldr r3, [r0]\n ldrh r3, [r0, #2]\n"
             "ldrb r3, [r0, #1]\n ldrsb r3, [r0, r1]\n");

static uint32_t g_vec[64] __attribute__((aligned(256)));
static uint32_t g_word[4];
static volatile uint32_t g_ran, g_faults, g_at, g_skip, g_order, g_enable;
static volatile uint32_t g_last;
static uint32_t g_bad;

static void ps_(const char *s)
{
    while (*s != '\0') {
        UART = (uint8_t)*s++;
    }
}

static void px_(uint32_t v)
{
    for (int32_t i = 28; i >= 0; i -= 4) {
        UART = (uint8_t)"0123456789abcdef"[(v >> i) & 15u];
    }
}

static void want(const char *what, uint32_t got, uint32_t expect)
{
    ps_(what);
    ps_(" ");
    px_(got);
    if (got != expect) {
        ps_(" FAIL, for ");
        px_(expect);
        g_bad++;
    }
    ps_("\n");
}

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
    ps_("V6M-FAULT exception ");
    px_(exc);
    ps_(" pc ");
    px_(frame[6]);
    ps_("\n");
    __asm__ volatile("bkpt #0");
}

void HardFault_Handler(void) { __asm__ volatile("bkpt #1"); }
void SysTick_Handler(void) { __asm__ volatile("bkpt #2"); }
void IRQ0_Handler(void) { __asm__ volatile("bkpt #3"); }

enum { TO_LR, PAST, HERE };

/* Where it was, how many; then on at the caller's, past the halfword, or
 * where the frame says. */
void hard(uint32_t *frame)
{
    g_faults++;
    g_at = frame[6];
    if (g_last != 0u) { /* the last: a fault where nothing takes one */
        o_udf(0u);
    }
    if (g_enable != 0u) {
        calls();
        MPU_CTRL = g_enable - 1u;
        calls();
    }
    if (g_skip == TO_LR) {
        frame[6] = frame[5] & ~1u;
    } else if (g_skip == PAST) {
        frame[6] += 2u;
    }
}

void svc(void) { calls(); }

/* The order they came in, a digit each: 1, 2 and irq31's own three. */
void irq0(void) { g_order = g_order << 4 | 1u; }
void irq30(void) { g_order = g_order << 4 | 2u; }

/* Pends the one of the same priority, which waits, and one above, which
 * does not. */
void irq31(void)
{
    g_order = g_order << 4 | 0xAu;
    ISPR = 1u << 30;
    __asm__ volatile("dsb\n isb");
    g_order = g_order << 4 | 0xBu;
    ISPR = 1u << 0;
    __asm__ volatile("dsb\n isb");
    g_order = g_order << 4 | 0xCu;
}

/* A loop of aligned loads that comes to one that is not: enough turns for a
 * translator to have made it by then. */
static __attribute__((noinline)) uint32_t walk(const uint32_t *p,
                                               const uint8_t *step, uint32_t n)
{
    uint32_t sum = 0u;

    for (uint32_t i = 0u; i < n; i++) {
        uint32_t v = 0u;

        __asm__ volatile("ldr %0, [%1]" : "+l"(v) : "l"(p) : "memory");
        sum += v;
        p = (const uint32_t *)((uintptr_t)p + step[i]);
    }
    return sum;
}

static void mpu(uint32_t ctrl)
{
    MPU_CTRL = ctrl;
    __asm__ volatile("dsb\n isb" ::: "memory");
}

static void ran(const char *what, void (*fn)(void), uint32_t calls_run,
                uint32_t refused)
{
    g_ran = 0u;
    g_faults = 0u;
    fn();
    want(what, g_ran << 16 | g_faults, calls_run << 16 | refused);
}

static void by_svc(void) { __asm__ volatile("svc #0" ::: "memory"); }

static void in_hard(void)
{
    g_skip = PAST;
    __asm__ volatile("udf #1" ::: "memory");
    g_skip = TO_LR;
    g_enable = 0u;
}

int main(void)
{
    const uint32_t odd = (uint32_t)&g_word[0] + 1u;
    static const uint8_t k_to_odd[60] = {[50] = 1u};
    static const uint8_t k_to_half[60] = {[57] = 2u};
    uint32_t psr;

    for (uint32_t i = 0u; i < 64u; i++) {
        g_vec[i] = (uint32_t)stop_entry;
    }
    g_vec[3] = (uint32_t)hard_entry;
    g_vec[11] = (uint32_t)svc;
    g_vec[16] = (uint32_t)irq0;
    g_vec[16 + 30] = (uint32_t)irq30;
    g_vec[16 + 31] = (uint32_t)irq31;
    VTOR = (uint32_t)g_vec;
    want("vtor", VTOR, (uint32_t)g_vec);

    for (uint32_t i = 0u; i < N_REFUSED; i++) {
        g_faults = 0u;
        g_at = 0u;
        k_refused[i](odd);
        if (g_faults != 1u || g_at != ((uint32_t)k_refused[i] & ~1u)) {
            want("ran", i, 0xFFFFFFFFu);
        }
    }
    want("refused", g_faults, 1u);
    g_faults = 0u;
    r_hints(odd);
    r_bars(odd);
    __asm__ volatile("movs r1, #0" ::: "r1");
    r_loads(odd);
    want("run", g_faults, 0u);

    /* Fifty turns that load, then ten that fault, each stepped over. */
    g_skip = PAST;
    for (uint32_t i = 0u; i < 4u; i++) {
        g_word[i] = 3u;
    }
    want("walk", walk(g_word, k_to_odd, 60u), 51u * 3u);
    want("walk faults", g_faults, 9u);
    g_faults = 0u;
    want("walk by two", walk(g_word, k_to_half, 60u), 58u * 3u);
    want("walk faults", g_faults, 2u);

    /* SVC with SVCall masked: HardFault, and the address behind it. */
    g_skip = HERE;
    g_faults = 0u;
    {
        uint32_t after;

        __asm__ volatile("   cpsid i\n"
                         "   svc   #0\n"
                         "1: cpsie i\n"
                         "   ldr   %0, =1b\n"
                         "   b     2f\n"
                         "   .ltorg\n"
                         "2:\n"
                         : "=l"(after)::"memory");
        want("svc masked", g_faults << 16 | (g_at - after), 1u << 16);
    }
    g_skip = TO_LR;

    /* N, Z, C and V are all there is of APSR. */
    __asm__ volatile("msr apsr_nzcvq, %1\n mrs %0, apsr"
                     : "=r"(psr) : "r"(0xF0000000u) : "cc");
    want("apsr", psr, 0xF0000000u);

    /* Of a priority's byte the top two bits, and 32 to be enabled. */
    IPR(0u) = 0xFFFFFFFFu;
    want("ipr", IPR(0u), 0xC0C0C0C0u);
    IPR(0u) = 0x40u;
    IPR(7u) = 0xC0C00000u;
    ISER = 0xFFFFFFFFu;
    want("iser", ISER, 0xFFFFFFFFu);
    ISPR = 1u << 31;
    __asm__ volatile("dsb\n isb");
    want("order", g_order, 0xAB1C2u);
    g_order = 0u;
    ISPR = 1u << 30 | 1u << 31;
    __asm__ volatile("dsb\n isb");
    want("lower first", g_order, 0x2AB1C2u);

    /* `leaf` execute-never, called where the MPU applies and where not. */
    SHPR2 = 0x80000000u;
    MPU_RNR = 0u;
    MPU_RBAR = (uint32_t)leaf & ~1u;
    MPU_RASR = (1u << 28) | (3u << 24) | (7u << 1) | 1u;
    mpu(5u); /* ENABLE, PRIVDEFENA; not HFNMIENA */
    g_enable = 1u + 5u;
    ran("on, HardFault", in_hard, 2u * CALLS, 1u);
    ran("on, SVCall", by_svc, 0u, CALLS);
    g_enable = 1u + 5u;
    ran("on, HardFault", in_hard, 2u * CALLS, 1u);
    ran("on, thread", calls, 0u, CALLS);
    g_enable = 1u;
    ran("off in HardFault", in_hard, 2u * CALLS, 1u);
    ran("then SVCall", by_svc, CALLS, 0u);
    ran("then thread", calls, CALLS, 0u);

    ps_(g_bad == 0u ? "V6M-OK\n" : "V6M-FAILED\n");
    g_last = 1u;
    o_udf(0u);
    return 0;
}
