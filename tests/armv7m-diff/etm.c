/* SPDX-License-Identifier: Apache-2.0 */
/*
 * etm.c - what a Cortex-M7's ETM says of a few instructions, by the bytes.
 *
 * On the part the bytes leave by the SWO, in the TPIU's frames, with those of the
 * ITM, which numbers each test on port 31 (etm.py takes them apart). The ETM is on
 * for one routine of etm.S's and the few instructions round it, so that each test's
 * bytes begin with a synchronization and are what one sequence makes.
 */
#include "diff.h"

#define REG(a) (*(volatile uint32_t *)(a))
#define REG8(a) (*(volatile uint8_t *)(a))
#define DEMCR REG(0xE000EDFCu)
#define VTOR REG(0xE000ED08u)
#define CFSR REG(0xE000ED28u)
#define HFSR REG(0xE000ED2Cu)
#define ICSR 0xE000ED04u
#define STIM(n) REG(0xE0000000u + 4u * (n))
#define ITM_TER REG(0xE0000E00u)
#define ITM_TCR REG(0xE0000E80u)
#define ITM_LAR REG(0xE0000FB0u)
#define DWT_LAR REG(0xE0001FB0u)
#define TPIU_FFCR REG(0xE0040304u)

/* The way out: a probe reads the M7's SWO, and the other parts keep what they say in
 * their memory and print it (rp2350_pin.c, n6_pin.c). */
#ifdef DIFF_PIN
#define STALL 0u /* it keeps up; and an M33 told to wait for it waited for ever */
void pin_begin(void);
void pin_flush(void);
void pin_end(void);
#else
#define STALL 0x10Cu /* the core waits for the pin, and nothing is lost */
static void pin_begin(void)
{
    TPIU_FFCR = 0x102u;
}
static void pin_flush(void)
{
}
static void pin_end(void)
{
}
#endif
#ifndef HOLE
#define HOLE 0x20080000u /* where there is no memory */
#endif

#define ETM 0xE0041000u
#define TRC(off) REG(ETM + (off))
#define PRGCTLR 0x004u
#define STATR 0x00Cu
#define CONFIGR 0x010u
#define EVENTCTL0R 0x020u
#define EVENTCTL1R 0x024u
#define STALLCTLR 0x02Cu
#define TSCTLR 0x030u
#define SYNCPR 0x034u
#define CCCTLR 0x038u
#define BBCTLR 0x03Cu
#define TRACEIDR 0x040u
#define VICTLR 0x080u
#define VIIECTLR 0x084u
#define VISSCTLR 0x088u
#define VIPCSSCTLR 0x08Cu
#define CNTRLDVR0 0x140u
#define CNTCTLR0 0x150u
#define CNTVR0 0x160u
#define RSCTLR(n) (0x200u + 4u * (n))
#define SSCCR0 0x280u
#define SSCSR0 0x2A0u
#define SSPCICR0 0x2C0u
#define LAR 0xFB0u
#define LSR 0xFB4u

/* CONFIGR */
#define BB (1u << 3)
#define CCI (1u << 4)
#define COND(n) ((n) << 8)
#define TS (1u << 11)
#define RS (1u << 12)

#define DWT_COMP(n) REG(0xE0001020u + 16u * (n))
#define DWT_MASK(n) REG(0xE0001024u + 16u * (n))
#define DWT_FUNCTION(n) REG(0xE0001028u + 16u * (n))

/*
 * The two comparators of the tests: which of the ETM's inputs each is, and its place.
 * An ARMv8-M's has no mask. It has a second that is the end of what the one before it
 * begins, so each of the two is a pair there, and what the ETM hears is the second's.
 */
#if defined(__ARM_ARCH_8M_MAIN__) || defined(__ARM_ARCH_8_1M_MAIN__)
#define A 2u
#define B 8u
static void watch(uint32_t n, uint32_t function, uint32_t at, uint32_t mask)
{
    static const uint8_t k_match[] = {[0u] = 0u, [1u] = 4u, [8u] = 2u, [9u] = 5u, [0xBu] = 6u};
    const uint32_t match = k_match[function];

    DWT_FUNCTION(2u * n) = 0u;
    DWT_FUNCTION(2u * n + 1u) = 0u;
    DWT_COMP(2u * n) = at;
    DWT_COMP(2u * n + 1u) = mask != 0u ? at + (1u << mask) - 2u : at;
    DWT_FUNCTION(2u * n) = mask != 0u ? match : 0u;
    DWT_FUNCTION(2u * n + 1u) = mask != 0u ? match + 1u : match;
}
#else
#define A 1u
#define B 2u
static void watch(uint32_t n, uint32_t function, uint32_t at, uint32_t mask)
{
    DWT_COMP(n) = at;
    DWT_MASK(n) = mask;
    DWT_FUNCTION(n) = function;
}
#endif

typedef void op_t(uint32_t a, uint32_t b);
typedef void trace_t(op_t *op, uint32_t a, uint32_t b, volatile uint32_t *prgctlr);

extern const uint8_t etm_code[], etm_code_end[];
#define OPS                                                                             \
    X(trace) X(none) X(nops) X(loop) X(bits) X(straight) X(leaf) X(calls) X(nested)     \
    X(deep) X(reg) X(two) X(it) X(cbz) X(barriers) X(table) X(loads) X(memory) X(svc)   \
    X(svcs) X(pend) X(pend_loop) X(undefined) X(badload) X(branch_fault) X(sleep)       \
    X(handler) X(busy) X(step_over) X(to_caller) X(nesting) X(pend_tail) X(jumps)       \
    X(it_branches) X(it_svc) X(it_isb) X(conds) X(plain) X(user) X(into_user)           \
    X(user_access) X(unready) X(float) X(uses_float) X(far) X(later) X(slowly)          \
    X(returned) X(deeper) X(to_lr) X(at_target) X(not_target) X(paced) X(steps)         \
    X(peek) X(pends_irq) X(over) X(svc_one) X(always)      \
    X(blocks) X(windows) X(uses_float_late) X(one) X(one_insn) X(flags) X(flags_it) X(flags_b) X(flags_w)
#define X(n) extern void etm_##n(void);
OPS
#undef X

/* Where the code runs, and a second place for a leaf, far from it; and behind that
 * t_time's stretch without a branch. */
static uint32_t pool[1024 + 2600] __attribute__((section(".sram1"), aligned(1024)));
static uint32_t vectors[32] __attribute__((section(".sram1"), aligned(128)));
static uint32_t nowhere;
static uint32_t test;
static uint32_t loose; /* where things fall in a trace is the time's */

#define AT(n) ((uint32_t)pool + (((uint32_t)etm_##n & ~1u) - (uint32_t)etm_code))

static void put_s(const char *s)
{
    while (*s != '\0') {
        diff_putc(*s++);
    }
}

static void put_x(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        diff_putc("0123456789abcdef"[(v >> i) & 15u]);
    }
}

static void say(const char *name, uint32_t v)
{
    put_s("t ");
    put_s(name);
    diff_putc(' ');
    put_x(v);
    diff_putc('\n');
}

/* Time for the pin, which is 2 MHz to the core's 16. */
static void drain(uint32_t turns)
{
    for (volatile uint32_t i = 0u; i < turns; i++) {
    }
}

static void idle(void)
{
    for (uint32_t i = 0u; i < 100000u && (TRC(STATR) & 1u) == 0u; i++) {
    }
}

static void mark(void)
{
    pin_flush(); /* the ETM's and the ITM's words wait each in a place of its own */
    STIM(31u) = ++test | loose << 15;
    drain(300u);
    pin_flush();
}

/* As GdbTrace has it: all code, no comparator, and a trace ID of 2. */
static void set_up(uint32_t configr)
{
    TRC(PRGCTLR) = 0u;
    idle();
    TRC(CONFIGR) = 1u | configr;
    TRC(EVENTCTL0R) = 0u;
    TRC(EVENTCTL1R) = 0u;
    TRC(STALLCTLR) = STALL;
    TRC(TSCTLR) = 0u;
    TRC(CCCTLR) = (configr & 0x10u) != 0u ? 4u : 0u;
    TRC(BBCTLR) = 0u;
    TRC(TRACEIDR) = 2u;
    TRC(VICTLR) = 0x201u;
    TRC(VIIECTLR) = 0u;
    TRC(VISSCTLR) = 0u;
    TRC(VIPCSSCTLR) = 0u;
    loose = (configr & (CCI | TS)) != 0u ? 1u : 0u;
}

static void traced(const char *name, uint32_t op, uint32_t a, uint32_t b)
{
    mark();
    ((trace_t *)(AT(trace) | 1u))((op_t *)(op | 1u), a, b, &TRC(PRGCTLR));
    idle();
    put_s("t is ");
    put_x(test);
    diff_putc(' ');
    put_s(name);
    diff_putc('\n');
    drain(6000u);
}

#define T(n, a, b) traced(#n, AT(n), (a), (b))

static void handler(uint32_t exc, uint32_t at)
{
    vectors[exc] = at | 1u;
    __asm__ volatile("dsb; isb");
}

static void t_registers(void)
{
    static const uint16_t ids[] = {
        0x180u, 0x184u, 0x188u, 0x18Cu, 0x190u, 0x194u, 0x1C0u, 0x1E0u, 0x1E4u, 0x1E8u,
        0x1ECu, 0x1F0u, 0x1F4u, 0x1F8u, 0x1FCu, 0x304u, 0x310u, 0x314u, 0xFA8u, 0xFACu,
        0xFB4u, 0xFB8u, 0xFBCu, 0xFC0u, 0xFC4u, 0xFC8u, 0xFCCu, 0xFD0u, 0xFD4u, 0xFD8u,
        0xFDCu, 0xFE0u, 0xFE4u, 0xFE8u, 0xFECu, 0xFF0u, 0xFF4u, 0xFF8u, 0xFFCu};
    static const uint16_t rw[] = {
        0x008u, 0x010u, 0x018u, 0x020u, 0x024u, 0x02Cu, 0x030u, 0x034u, 0x038u, 0x03Cu,
        0x040u, 0x044u, 0x080u, 0x084u, 0x088u, 0x08Cu, 0x0A0u, 0x100u, 0x118u, 0x11Cu,
        0x120u, 0x140u, 0x144u, 0x150u, 0x154u, 0x160u, 0x164u, 0x200u, 0x204u, 0x208u,
        0x20Cu, 0x210u, 0x280u, 0x284u, 0x2A0u, 0x2C0u, 0x310u, 0x400u, 0x480u, 0x600u,
        0xF00u, 0xFA0u, 0xFA4u};

    /* Neither is the reset's that a probe makes. */
    TRC(LAR) = 0xC5ACCE55u;
    TRC(SSCSR0) = 0u;
    TRC(LAR) = 0u;
    __asm__ volatile("dsb");
    say("lsr-locked", TRC(LSR));
    say("oslsr", TRC(0x304u));
    TRC(0x300u) = 0u; /* TRCOSLAR */
    TRC(LAR) = 0xC5ACCE55u;
    __asm__ volatile("dsb");
    say("lsr", TRC(LSR));
    say("oslsr", TRC(0x304u));
    TRC(PRGCTLR) = 0u;
    __asm__ volatile("dsb");
    idle();
    say("statr", TRC(STATR));
    for (uint32_t i = 0u; i < sizeof(ids) / sizeof(ids[0]); i++) {
        say("id", (uint32_t)ids[i]);
        say("id-is", TRC(ids[i]));
    }
    for (uint32_t i = 0u; i < sizeof(rw) / sizeof(rw[0]); i++) {
        const uint32_t was = TRC(rw[i]);

        say("rw", rw[i]);
        TRC(rw[i]) = 0xFFFFFFFFu;
        __asm__ volatile("dsb");
        say("ones", TRC(rw[i]));
        TRC(rw[i]) = 0u;
        __asm__ volatile("dsb");
        say("noughts", TRC(rw[i]));
        TRC(rw[i]) = was;
        __asm__ volatile("dsb");
    }
    TRC(0xF00u) = 0u;
    TRC(0xFA4u) = 0xFFFFFFFFu;
    TRC(SSPCICR0) = 0u; /* no reset's, and an M55's was something */
    TRC(SSCCR0) = 0u;
    TRC(SSCSR0) = 0u;
    /* With TRCENA off. */
    TRC(VICTLR) = 0u;
    DEMCR &= ~(1u << 24);
    __asm__ volatile("dsb; isb");
    say("off-idr1", TRC(0x1E4u));
    TRC(VICTLR) = 0x201u;
    __asm__ volatile("dsb");
    say("off-victlr", TRC(VICTLR));
    DEMCR |= 1u << 24;
    __asm__ volatile("dsb; isb");
    say("victlr", TRC(VICTLR));
    /* A user's. */
    handler(3u, AT(step_over));
    handler(11u, AT(into_user));
    TRC(VICTLR) = 0x200u;
    CFSR = 0xFFFFFFFFu;
    ((op_t *)(AT(user_access) | 1u))((uint32_t)&TRC(VICTLR), 0u);
    say("user", CFSR);
    CFSR = 0xFFFFFFFFu;
    HFSR = 0xFFFFFFFFu;
    handler(3u, AT(handler));
    handler(11u, AT(handler));
}

static void t_flow(void)
{
    T(none, 0u, 0u);
    T(nops, 0u, 0u);
    for (uint32_t n = 1u; n <= 30u; n++) {
        T(loop, n, 0u);
    }
    T(loop, 1000u, 0u);
    static const uint32_t k_bits[] = {0u,          0xFFFFFFFFu, 0x55555555u, 0x33333333u,
                                      0x0F0F0F0Fu, 0x12345678u, 0x9ABCDEF0u, 0xDEADBEEFu};
    for (uint32_t i = 0u; i < 8u; i++) {
        T(bits, k_bits[i], 0u);
    }
    for (uint32_t i = 0u; i < 256u; i += 5u) {
        T(straight, i, 0u);
    }
    T(calls, 0u, 0u);
    T(deep, 1u, 0u);
    T(deep, 5u, 0u);
    T(reg, 1u, AT(leaf) | 1u);
    T(reg, 6u, AT(leaf) | 1u);
    T(two, AT(leaf) | 1u, AT(handler) | 1u);
    T(two, AT(leaf) | 1u, (uint32_t)&pool[1023] | 1u);
    T(two, (uint32_t)&pool[1022] | 1u, (uint32_t)&pool[1023] | 1u);
    T(it, 1u, 1u);
    T(it, 1u, 2u);
    T(cbz, 0u, 0u);
    T(cbz, 1u, 0u);
    T(barriers, 0u, 0u);
    T(table, 0u, 0u);
    T(table, 2u, 0u);
    T(loads, 0u, 0u);
    T(memory, 0u, 0u);
    T(sleep, 0u, 0u);
}

static void t_exceptions(void)
{
    static const uint32_t k_handler[] = {0u, 1u};

    for (uint32_t i = 0u; i < 2u; i++) {
        for (uint32_t e = 1u; e < 32u; e++) {
            handler(e, k_handler[i] == 0u ? AT(handler) : AT(busy));
        }
        T(svc, 0u, 0u);
        T(svcs, 0u, 0u);
        T(pend, ICSR, 1u << 28);
        T(pend, ICSR, 1u << 26);
        T(pend, ICSR, 1u << 28 | 1u << 26);
        T(pend_loop, ICSR, 1u << 28);
        /* An interrupt, by its set-enable and set-pending registers. */
        REG(0xE000E100u) = 0xFFFFu;
        __asm__ volatile("dsb");
        T(pend, 0xE000E200u, 1u << 0);
        T(pend, 0xE000E200u, 1u << 7);
        T(pend, 0xE000E200u, 1u << 8);
        T(pend, 0xE000E200u, 1u << 15);
        REG(0xE000E180u) = 0xFFFFu;
    }
    handler(3u, AT(step_over));
    T(undefined, 0u, 0u);
    T(badload, HOLE, 0u);
    handler(3u, AT(to_caller));
    T(branch_fault, 0x50000001u, 0u);
    handler(3u, AT(handler));
    REG(0xE000ED20u) = 0x00800000u; /* PendSV below SysTick */
    handler(14u, AT(nesting));
    T(pend, ICSR, 1u << 28);
    REG(0xE000ED20u) = 0u;
    handler(14u, AT(pend_tail));
    T(pend, ICSR, 1u << 28);
}

/* One thing of the configuration at a time, over the same few routines. */
static void t_options(void)
{
    static const uint32_t k_options[] = {BB, RS, BB | RS, COND(1u), COND(2u), COND(3u),
                                         COND(7u), RS | COND(7u)};

    T(jumps, 0u, 0u);
    T(it_branches, 0u, 0u);
    T(it_branches, 0u, 1u);
    T(it_svc, 0u, 0u);
    T(it_svc, 0u, 1u);
    T(it_isb, 0u, 0u);
    T(it_isb, 0u, 1u);
    T(conds, 0u, 0u);
    T(conds, 0u, 1u);
    T(plain, 0u, 0u);
    for (uint32_t i = 0u; i < sizeof(k_options) / sizeof(k_options[0]); i++) {
        set_up(k_options[i]);
        T(straight, 0x55u, 0u);
        T(loop, 5u, 0u);
        T(calls, 0u, 0u);
        T(deep, 6u, 0u);
        T(reg, 2u, AT(leaf) | 1u);
        T(table, 1u, 0u);
        T(loads, 0u, 0u);
        T(barriers, 0u, 0u);
        T(conds, 0u, 0u);
        T(conds, 0u, 1u);
        T(plain, 0u, 0u);
        T(it_branches, 0u, 0u);
        T(it_branches, 0u, 1u);
        T(svc, 0u, 0u);
    }
    set_up(0u);
}

static void t_privilege(void)
{
    handler(11u, AT(into_user));
    T(user, 0u, 0u);
    handler(11u, AT(handler));
    /* Levels left out: Thread, then Handler, then both. */
    for (uint32_t i = 1u; i < 4u; i++) {
        TRC(VICTLR) = 0x201u | (i & 1u) << 16 | (i >> 1) << 19;
        T(svc, 0u, 0u);
        T(undefined, 0u, 0u);
    }
    /* TRCRESET and TRCERR with Handler left out. */
    TRC(VICTLR) = 0x201u | 1u << 19 | 1u << 11 | 1u << 10;
    T(undefined, 0u, 0u);
    T(svc, 0u, 0u);
    set_up(0u);
}

/* The FPU's registers, kept where they are first used by another. */
static void t_float(void)
{
    REG(0xE000ED88u) |= 0xFu << 20;
    __asm__ volatile("dsb; isb");
    handler(11u, AT(uses_float));
    T(float, 0u, 0u);
    __asm__ volatile("mrs r0, control; bic r0, #4; msr control, r0; isb" ::: "r0");
    handler(11u, AT(uses_float_late));
    T(float, 0u, 0u);
    __asm__ volatile("mrs r0, control; bic r0, #4; msr control, r0; isb" ::: "r0");
    handler(11u, AT(handler));
    T(float, 0u, 0u);
    __asm__ volatile("mrs r0, control; bic r0, #4; msr control, r0; isb" ::: "r0");
}

static void left(void)
{
    say("victlr", TRC(VICTLR));
    say("cntvr", TRC(CNTVR0));
    say("sscsr", TRC(SSCSR0));
    say("statr", TRC(STATR));
}

/* ViewInst, by the DWT's comparators and the resources. */
static void t_filter(void)
{
    static const uint32_t k_function[] = {8u, 9u, 0xBu, 1u}; /* 4 would stop it */

    TRC(VICTLR) = 0x200u; /* resource 0 is never */
    T(calls, 0u, 0u);
    left();
    TRC(VICTLR) = 0x001u; /* not started */
    T(calls, 0u, 0u);
    left();
    TRC(VICTLR) = 0x281u | 1u; /* a pair, of which 0 is false and 1 true */
    T(calls, 0u, 0u);
    TRC(VICTLR) = 0x280u;
    T(calls, 0u, 0u);
    for (uint32_t i = 0u; i < 4u; i++) {
        watch(0u, k_function[i], AT(nested), 0u);
        watch(1u, k_function[i], AT(nested) + 6u, 0u);
        TRC(VICTLR) = 0x001u;
        TRC(VIPCSSCTLR) = A | B << 16; /* on at the first, off at the second */
        T(calls, 0u, 0u);
        left();
        TRC(VIPCSSCTLR) = 0u;
    }
    watch(0u, 8u, AT(leaf), 0u);
    watch(1u, 8u, AT(nested) + 6u, 0u);
    TRC(VIPCSSCTLR) = A | B | (A | B) << 16; /* both on and off */
    TRC(VICTLR) = 0x001u;
    T(calls, 0u, 0u);
    left();
    TRC(VIPCSSCTLR) = B << 16; /* off, of a trace that is on */
    TRC(VICTLR) = 0x201u;
    T(calls, 0u, 0u);
    left();
    TRC(VIPCSSCTLR) = 0u;
    /* A block of 8 bytes by a mask, as the event: traced where it is. */
    watch(0u, 8u, AT(calls) & ~7u, 3u);
    TRC(RSCTLR(2u)) = 1u << 16 | A;
    TRC(VICTLR) = 0x202u;
    T(calls, 0u, 0u);
    left();
    TRC(RSCTLR(2u)) = 1u << 16 | 1u << 20 | A; /* and where it is not: INV */
    T(calls, 0u, 0u);
    /* A pair: the second's, and both. */
    watch(0u, 8u, AT(calls) & ~15u, 4u);
    TRC(RSCTLR(2u)) = 1u << 16 | A;
    TRC(RSCTLR(3u)) = 1u << 16 | B;
    TRC(VICTLR) = 0x281u;
    T(calls, 0u, 0u);
    TRC(RSCTLR(2u)) = 1u << 21 | 1u << 16 | A; /* PAIRINV */
    T(calls, 0u, 0u);
    watch(0u, 0u, 0u, 0u);
    watch(1u, 0u, 0u, 0u);
    set_up(0u);
}

/* Enough of it for the synchronization that comes by itself, and another's ID. */
static void t_long(void)
{
    loose = 1u; /* where among the branches the synchronizations fall */
    T(paced, 60000u, 0u);
    T(slowly, 260u, (uint32_t)&pool[1023] | 1u);
    loose = 0u;
    TRC(TRACEIDR) = 0x55u;
    T(calls, 0u, 0u);
    TRC(TRACEIDR) = 0u;
    T(calls, 0u, 0u);
    TRC(TRACEIDR) = 2u;
}

#define LATER(n, a) traced(#n "-later", AT(later), AT(n) | 1u, (a))

/* What waits for room: the cycles and the time. */
static void t_time(void)
{
    static const uint32_t k_options[] = {0u, CCI, TS, CCI | TS};

    handler(11u, AT(handler));
    handler(14u, AT(handler));
    for (uint32_t i = 0u; i < 4u; i++) {
        set_up(k_options[i]);
        LATER(leaf, 0u);
        LATER(nops, 0u);
        LATER(loop, 3u);
        LATER(loop, 60u);
        LATER(calls, 0u);
        LATER(straight, 0x35u);
        LATER(svc, 0u);
        LATER(barriers, 0u);
        LATER(it_isb, 0u);
        LATER(pend, (uint32_t)&nowhere); /* which has no exception to pend */
        handler(11u, AT(busy));
        LATER(svcs, 0u);
        handler(11u, AT(handler));
    }
    set_up(CCI);
    TRC(CCCTLR) = 0x100u;
    LATER(loop, 60u);
    LATER(svc, 0u);
    /* A count that its 12 bits do not hold, and one that they do: each instruction
     * waits for the one before, and there is no branch among them. */
    static const uint32_t k_long[] = {900u, 5100u};
    volatile uint16_t *const sled = (volatile uint16_t *)&pool[1024];

    for (uint32_t i = 0u; i < 2u; i++) {
        for (uint32_t n = 0u; n < k_long[i]; n++) {
            sled[n] = 0x4352u; /* muls r2, r2 */
        }
        sled[k_long[i]] = 0x4770u;
        __asm__ volatile("dsb; isb");
        T(over, (uint32_t)sled | 1u, 0u);
    }
    set_up(TS);
    TRC(CNTRLDVR0) = 0x3FFu;
    TRC(RSCTLR(2u)) = 2u << 16 | 1u;
    TRC(TSCTLR) = 2u;
    LATER(leaf, 0u);
    set_up(0u);
    TRC(EVENTCTL0R) = 2u;
    TRC(EVENTCTL1R) = 1u;
    TRC(CNTRLDVR0) = 0x3FFu;
    loose = 1u;
    LATER(leaf, 0u);
    TRC(EVENTCTL0R) = 2u | 2u << 8;
    TRC(EVENTCTL1R) = 3u;
    LATER(leaf, 0u);
    TRC(EVENTCTL1R) = 2u;
    LATER(leaf, 0u);
    TRC(RSCTLR(2u)) = 0u;
    set_up(0u);
}

/* Which masks a comparator needs to be heard at all, and by whom. */
static void t_masks(void)
{
    for (uint32_t m = 0u; m < 5u; m++) {
        watch(0u, 8u, (AT(steps) + 2u * 9u) & ~((1u << m) - 1u), m);
        watch(1u, 8u, (AT(steps) + 2u * 17u) & ~((1u << m) - 1u), m);
        TRC(RSCTLR(2u)) = 1u << 16 | A;
        TRC(VICTLR) = 0x202u;
        T(steps, 0u, 0u);
        TRC(VICTLR) = 0x001u;
        TRC(VIPCSSCTLR) = A;
        T(steps, 0u, 0u);
        left();
        TRC(VIPCSSCTLR) = A | B << 16;
        TRC(VICTLR) = 0x001u;
        T(steps, 0u, 0u);
        left();
        TRC(VIPCSSCTLR) = A << 16;
        TRC(VICTLR) = 0x201u;
        T(steps, 0u, 0u);
        left();
        TRC(VIPCSSCTLR) = 0u;
        TRC(VICTLR) = 0x201u;
        TRC(EVENTCTL0R) = 2u;
        TRC(EVENTCTL1R) = 1u;
        T(steps, 0u, 0u);
        LATER(steps, 0u);
        TRC(EVENTCTL0R) = 0u;
        TRC(EVENTCTL1R) = 0u;
        set_up(0u);
    }
    watch(0u, 0u, 0u, 0u);
    watch(1u, 0u, 0u, 0u);
    TRC(RSCTLR(2u)) = 0u;
}

static void t_returns(void)
{
    set_up(RS);
    handler(11u, AT(to_lr));
    T(returned, 0u, 0u);
    handler(11u, AT(handler));
    T(deeper, 0u, 0u);
    handler(11u, AT(busy));
    T(deeper, 0u, 0u);
    set_up(COND(7u));
    T(it_svc, 0u, 0u);
    T(it_svc, 0u, 1u);
    T(it_isb, 0u, 0u);
    T(it_isb, 0u, 1u);
    set_up(0u);
}

/* Where a comparator's start and stop fall, in code that does not branch away. */
static void t_edges(void)
{
    static const struct {
        uint32_t from, to;
    } k[] = {{9u, 17u}, {10u, 18u}, {2u, 24u}, {9u, 9u}, {10u, 12u}, {10u, 14u}, {10u, 15u}};

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        watch(0u, 8u, AT(steps) + 2u * k[i].from, 0u);
        watch(1u, 8u, AT(steps) + 2u * k[i].to, 0u);
        TRC(VICTLR) = 0x001u;
        TRC(VIPCSSCTLR) = A | B << 16;
        T(steps, 0u, 0u);
        TRC(VIPCSSCTLR) = 0u;
        TRC(RSCTLR(2u)) = 1u << 16 | A | B;
        TRC(VICTLR) = 0x202u; /* and as the event */
        T(steps, 0u, 0u);
        TRC(VICTLR) = 0x201u;
        TRC(RSCTLR(2u)) = 1u << 16 | A | B;
        TRC(EVENTCTL0R) = 2u;
        TRC(EVENTCTL1R) = 1u;
        T(steps, 0u, 0u);
        TRC(EVENTCTL0R) = 0u;
        TRC(EVENTCTL1R) = 0u;
    }
    watch(0u, 0u, 0u, 0u);
    watch(1u, 0u, 0u, 0u);
    TRC(RSCTLR(2u)) = 0u;
    set_up(0u);
}

/* Which instructions are a load, a store or another to TRCCONFIGR.COND, and which are
 * a branch: each alone in an IT block, and not made. */
static void t_kinds(void)
{
    static const uint32_t k[] = {
        /* 16 bits */
        0x0000u, 0x1840u, 0x2001u, 0x4000u, 0x4340u, 0x4408u, 0x4608u, 0x4800u, 0x4F01u,
        0x5008u, 0x5208u, 0x5408u, 0x5608u, 0x5808u, 0x5A08u, 0x5C08u, 0x5E08u, 0x6008u,
        0x6808u, 0x7008u, 0x7808u, 0x8008u, 0x8808u, 0x9000u, 0x9800u, 0xA000u, 0xA801u,
        0xB001u, 0xB081u, 0xB208u, 0xB401u, 0xB501u, 0xBA08u, 0xBC01u, 0xBF00u, 0xBF20u,
        0xBF30u, 0xC002u, 0xC802u,
        /* 32: of several words, exclusive */
        0xE8A00006u, 0xE8B00006u, 0xE9200006u, 0xE9300006u, 0xE9C01200u, 0xE9D01200u,
        0xE8401200u, 0xE8501F00u, 0xE8C01F42u, 0xE8D01F4Fu,
        /* arithmetic, and the system's */
        0xEA400000u, 0xF0400001u, 0xF2400000u, 0xF3BF8F5Fu, 0xF3BF8F4Fu, 0xF3EF8000u,
        0xF3808800u, 0xF3AF8000u, 0xFA00F000u, 0xFB00F000u, 0xFB800100u, 0xFBB0F0F0u,
        0xFAB0F080u,
        /* of one */
        0xF8001000u, 0xF8101000u, 0xF8201000u, 0xF8301000u, 0xF8401000u, 0xF8501000u,
        0xF8801000u, 0xF8901000u, 0xF8C01000u, 0xF8D01000u, 0xF8DF1000u, 0xF9101000u,
        0xF9901000u, 0xF9B01000u, 0xF890F000u, 0xF810FC00u, 0xF910F000u,
        0xF8B0F000u, 0xF810F000u, 0xF830F000u, 0xF81FF000u, 0xF990F000u, 0xF9B0F000u,
        /* the FPU's */
        0xED800A00u, 0xED900A00u, 0xEC800A01u, 0xEC900A01u, 0xED200A01u, 0xED300A01u,
        0xEC410B10u, 0xEC510B10u, 0xEC410A10u, 0xEC510A10u, 0xEE000A10u, 0xEE100A10u,
        0xEE300A00u, 0xEEF10A10u, 0xEEF1FA10u, 0xEEB00A40u,
        /* branches */
        0x4700u, 0x4780u, 0x4487u, 0x4687u, 0xBD00u, 0xBD02u, 0xE000u, 0xF000B800u,
        0xF000F800u, 0xF8D0F000u, 0xF850F000u, 0xF85DFB04u, 0xE8B08002u, 0xE9308002u,
        0xE8D0F001u, 0xE8D0F011u};
    static const uint32_t k_cond[] = {1u, 2u, 7u};
    volatile uint16_t *const at = (volatile uint16_t *)AT(one_insn);

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        at[0] = (uint16_t)(k[i] >> 16 != 0u ? k[i] >> 16 : k[i]);
        at[1] = (uint16_t)(k[i] >> 16 != 0u ? k[i] : 0xBF00u);
        __asm__ volatile("dsb; isb");
        say("insn", k[i]);
        for (uint32_t c = 0u; c < 3u; c++) {
            set_up(COND(k_cond[c]));
            T(one, 0u, 1u);
        }
    }
    for (uint32_t c = 0u; c < 14u; c++) {
        *(volatile uint16_t *)AT(flags_it) = (uint16_t)(0xBF08u | c << 4);
        *(volatile uint16_t *)AT(flags_b) = (uint16_t)(0xD0FFu | c << 8);
        *(volatile uint16_t *)AT(flags_w) = (uint16_t)(0xF000u | c << 6);
        __asm__ volatile("dsb; isb");
        loose = 1u; /* the results leave when the part has six, branches held or not */
        T(flags, 0u, 0u);
    }
    set_up(0u);
}

static void t_nested(void)
{
    volatile uint32_t *const seen = &pool[900];

    T(svc_one, 0u, 0u);
    T(always, 0u, 0u);
    /* Traced in two blocks, the second without a branch: nothing is uncertain there. */
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t base = (AT(blocks) + 15u) & ~15u;

        watch(0u, 8u, base, 4u);
        watch(1u, 8u, base + 48u + 16u * i, 4u);
        TRC(RSCTLR(2u)) = 1u << 16 | A | B;
        TRC(VICTLR) = 0x202u;
        T(blocks, 0u, 0u);
    }
    watch(1u, 0u, 0u, 0u);
    /* Two instructions of those, wherever, and all but them: the M7 makes such two at
     * once, and has both where a comparator has one. */
    for (uint32_t i = 0u; i < 22u; i++) {
        watch(0u, 8u, AT(windows) + 2u * (i & ~1u), 2u);
        TRC(RSCTLR(2u)) = 1u << 16 | (i & 1u) << 20 | A;
        TRC(VICTLR) = 0x202u;
        T(windows, 0u, 0u);
    }
    /* On at the first of two, and off at a second. */
    for (uint32_t i = 0u; i < 33u; i++) {
        watch(0u, 8u, AT(windows) + 4u * (i % 11u), 0u);
        watch(1u, 8u, AT(windows) + 4u * ((i + i / 11u * 4u) % 11u) + 2u, 0u);
        TRC(VIPCSSCTLR) = A | B << 16;
        TRC(VICTLR) = 0x001u;
        T(windows, 0u, 0u);
        say("victlr", TRC(VICTLR));
    }
    TRC(VIPCSSCTLR) = 0u;
    /* An event at each. */
    watch(1u, 0u, 0u, 0u);
    TRC(RSCTLR(2u)) = 1u << 16 | A;
    TRC(VICTLR) = 0x201u;
    TRC(EVENTCTL0R) = 2u;
    TRC(EVENTCTL1R) = 1u;
    for (uint32_t i = 0u; i < 22u; i++) {
        watch(0u, 8u, AT(windows) + 2u * i, 0u);
        T(windows, 0u, 0u);
    }
    /* And where a trace begins, in front of its first branch. Past the window, on
     * the way to that branch, the part has some of them behind it. */
    TRC(RSCTLR(3u)) = 1u << 16 | B;
    TRC(VICTLR) = 0x203u;
    for (uint32_t i = 0u; i < 8u; i++) {
        watch(1u, 8u, AT(windows) + (i < 2u ? 16u : 32u), 2u);
        watch(0u, 8u, AT(windows) + (i < 2u ? 16u : 28u) + 2u * i, 0u);
        T(windows, 0u, 0u);
    }
    watch(1u, 0u, 0u, 0u);
    TRC(EVENTCTL0R) = 0u;
    TRC(EVENTCTL1R) = 0u;
    watch(0u, 0u, 0u, 0u);
    set_up(0u);
    handler(3u, AT(step_over));
    T(at_target, 0u, 0u);
    T(not_target, 0u, 0u);
    /* PendSV below the others: it pends SysTick, whose handler pends an interrupt,
     * which is entered from SysTick's return and goes back to PendSV's. */
    REG(0xE000ED20u) = 0x00800000u;
    REG(0xE000E100u) = 0x80u;
    handler(14u, AT(nesting));
    handler(15u, AT(pends_irq));
    handler(23u, AT(handler));
    T(pend, ICSR, 1u << 28);
    set_up(RS);
    T(pend, ICSR, 1u << 28);
    set_up(COND(7u));
    T(pend, ICSR, 1u << 28);
    set_up(0u);
    REG(0xE000ED20u) = 0u;
    REG(0xE000E180u) = 0x80u;
    handler(3u, AT(handler));
    T(peek, (uint32_t)&TRC(STATR), (uint32_t)seen);
    say("statr-on", seen[0]);
    say("configr-on", seen[1]);
}

/* Whether the return stack takes the call that a trace begins with, at each of three;
 * and that it comes on again with, having gone off in the routine before it. */
static void t_first(void)
{
    static const uint32_t k_from[] = {0u, 6u, 16u};

    for (uint32_t i = 0u; i < 3u; i++) {
        set_up(RS);
        watch(0u, 8u, AT(calls) + k_from[i], 0u);
        TRC(VIPCSSCTLR) = A;
        TRC(VICTLR) = 0x001u;
        T(calls, 0u, 0u);
    }
    set_up(RS);
    watch(0u, 8u, AT(calls) + 16u, 0u);
    watch(1u, 8u, AT(calls) + 10u, 0u);
    TRC(VIPCSSCTLR) = A | B << 16;
    T(calls, 0u, 0u);
    watch(0u, 0u, 0u, 0u);
    watch(1u, 0u, 0u, 0u);
    set_up(0u);
}

#include "etm8.h"

int main(void)
{
    put_s("DIFF-BEGIN\n");
    for (uint32_t i = 0u; i < (uint32_t)(etm_code_end - etm_code) / 4u; i++) {
        pool[i] = ((const uint32_t *)(const void *)etm_code)[i];
    }
    pool[1022] = pool[1023] = 0x47704770u; /* bx lr */
    __asm__ volatile("dsb; isb");
    const uint32_t was = VTOR;

    for (uint32_t i = 0u; i < 32u; i++) {
        vectors[i] = AT(handler) | 1u;
    }
    __asm__ volatile("mrs %0, msp" : "=r"(vectors[0]));
    VTOR = (uint32_t)vectors;
    DEMCR |= 1u << 24;
    __asm__ volatile("dsb; isb");
    ITM_LAR = 0xC5ACCE55u;
    DWT_LAR = 0xC5ACCE55u;
    say("code", (uint32_t)pool);
    t_registers();
    ITM_TER = 0xFFFFFFFFu;
    ITM_TCR = 1u << 16 | 1u;
    pin_begin();
    set_up(0u);
    STIM(31u) = 0xFFFFu; /* the first of all that leaves may not arrive */
    drain(6000u);
    t_flow();
    t_exceptions();
    handler(3u, AT(step_over));
    t_options();
    t_privilege();
    t_float();
    t_filter();
    t_time();
    t_masks();
    t_returns();
    t_edges();
    t_kinds();
    t_nested();
    t_long();
    t_first();
    t_more();
    pin_flush();
    STIM(31u) = 0xFFFFu;
    for (uint32_t i = 0u; i < 32u; i++) { /* the last frame is full, and is sent */
        STIM(0u) = 0u;
        drain(200u);
    }
    pin_end();
    VTOR = was;
    say("tests", test);
    put_s("DIFF-END\n");
    diff_stop();
    return 0;
}
