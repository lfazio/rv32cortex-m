/* SPDX-License-Identifier: Apache-2.0 */
/*
 * etm8.h - etm.c's second half, asked once an M33 and an M55 had answered the first:
 * when an exception that is let in comes, what a comparator and the single shot say, and
 * what those two have and an M7 has not. etm8.S has the routines.
 */
#if defined(__ARM_ARCH_8M_MAIN__) || defined(__ARM_ARCH_8_1M_MAIN__)
#define V8 1
#else
#define V8 0
#endif

extern const uint8_t etm_more_code[], etm_more_end[], etm_ns_code[], etm_gate_code[],
    etm_ns_end[];
#define MORE                                                                            \
    X(let_nops) X(let_odd) X(let_adds) X(let_wide) X(let_loads) X(let_dsb)              \
    X(let_branch) X(let_return) X(let_late_isb) X(let_and_not) X(let_msr)               \
    X(let_msr_isb) X(let_svc) X(let_basepri) X(let_store) X(let_store_dsb)              \
    X(let_store_isb) X(let_store_only_isb) X(look) X(ns_call) X(ns_twice) X(step_ns)    \
    X(ns_to_caller) X(ns_leaf) X(ns_calls) X(ns_enter) X(ns_enter_twice) X(ns_svc)      \
    X(ns_load) X(ns_branches) X(ns_pends) X(ns_handler) X(gate) X(gate_calls)           \
    X(loop_dls) X(loop_wls) X(loop_wlstp) X(loop_dlstp) X(loop_lctp) X(loop_ever)       \
    X(loop_let) X(loop_calls) X(future) X(selects) X(clears) X(predicated)              \
    X(in_it) X(in_it_insn)
#define X(n) extern void etm_##n(void);
MORE
#undef X

/*
 * Behind etm.c's own, all of it at a distance that is said in a trace: the routines, a
 * gate into the Secure state, what is the other state's, and a place that is the same
 * from bit 16 on and not in bit 15.
 */
static struct {
    uint32_t code[0x1800 / 4];
    uint32_t gate[0x800 / 4];
    uint32_t ns[0x2000 / 4];
    uint32_t yonder[128];
} more __attribute__((section(".sram1_more"), aligned(16384)));

#define MORE_AT(n)                                                                      \
    ((uint32_t)more.code + (((uint32_t)etm_##n & ~1u) - (uint32_t)etm_more_code))
/* An STM32N6 has its RAM twice, and it is bit 28 that says to which state. */
#define THEIRS(a) ((uint32_t)(a) & ~0x10000000u)
#define NS_AT(n)                                                                        \
    (THEIRS(more.ns) + (((uint32_t)etm_##n & ~1u) - (uint32_t)etm_ns_code))
#define GATE_AT(n)                                                                      \
    (THEIRS(more.gate) + (((uint32_t)etm_##n & ~1u) - (uint32_t)etm_gate_code))

#define M(n, a, b) traced(#n, MORE_AT(n), (a), (b))

static void copy(volatile uint32_t *to, const uint8_t *from, const uint8_t *end)
{
    const uint32_t *const w = (const uint32_t *)(const void *)from;

    for (uint32_t i = 0u; i < (uint32_t)(end - from) / 4u; i++) {
        to[i] = w[i];
    }
}

/* When an exception comes that has been waiting. */
static void t_let(void)
{
    handler(14u, AT(handler));
    handler(11u, AT(handler));
    M(let_nops, ICSR, 1u << 28);
    M(let_odd, ICSR, 1u << 28);
    M(let_adds, ICSR, 1u << 28);
    M(let_wide, ICSR, 1u << 28);
    M(let_loads, ICSR, 1u << 28);
    M(let_dsb, ICSR, 1u << 28);
    M(let_branch, ICSR, 1u << 28);
    M(let_return, ICSR, 1u << 28);
    M(let_late_isb, ICSR, 1u << 28);
    M(let_and_not, ICSR, 1u << 28);
    M(let_msr, ICSR, 1u << 28);
    M(let_msr_isb, ICSR, 1u << 28);
    M(let_svc, ICSR, 1u << 28);
    REG(0xE000ED20u) = 0x00800000u;
    M(let_basepri, ICSR, 1u << 28);
    REG(0xE000ED20u) = 0u;
    M(let_store, ICSR, 1u << 28);
    M(let_store_dsb, ICSR, 1u << 28);
    M(let_store_isb, ICSR, 1u << 28);
    M(let_store_only_isb, ICSR, 1u << 28);
}

/* In how few bytes a place is said, by the highest bit that is another. */
static void t_places(void)
{
    static const uint8_t k_at[] = {1u, 32u, 33u, 64u, 96u};

    for (uint32_t i = 0u; i < 128u; i++) {
        more.yonder[i] = 0x47704770u; /* bx lr */
    }
    __asm__ volatile("dsb; isb");
    T(two, AT(leaf) | 1u, (uint32_t)&more.yonder[0] | 1u);
    T(two, AT(handler) | 1u, (uint32_t)&more.yonder[0] | 1u);
    for (uint32_t i = 0u; i < sizeof(k_at); i++) {
        T(two, (uint32_t)&more.yonder[0] | 1u, (uint32_t)&more.yonder[k_at[i]] | 1u);
    }
}

/* What the units say that they are, and what a comparator keeps. */
static void t_units(void)
{
    static const uint32_t k_unit[] = {0xE0000000u, 0xE0001000u};
    static const uint16_t k_id[] = {0xFB0u, 0xFB4u, 0xFB8u, 0xFBCu, 0xFC8u, 0xFCCu,
                                    0xFD0u, 0xFE0u, 0xFE4u, 0xFE8u, 0xFECu, 0xFF0u,
                                    0xFF4u, 0xFF8u, 0xFFCu};
    static uint32_t seen;

    handler(3u, AT(step_over));
    for (uint32_t u = 0u; u < sizeof(k_unit) / sizeof(k_unit[0]); u++) {
        for (uint32_t i = 0u; i < sizeof(k_id) / sizeof(k_id[0]); i++) {
            seen = 0xDEADBEEFu;
            ((op_t *)(MORE_AT(look) | 1u))(k_unit[u] + k_id[i], (uint32_t)&seen);
            say("unit", k_unit[u] + k_id[i]);
            say("unit-is", seen);
        }
    }
    CFSR = 0xFFFFFFFFu;
    HFSR = 0xFFFFFFFFu;
    handler(3u, AT(handler));
    say("dwt-ctrl", REG(0xE0001000u) & ~1u); /* the probe may have started the clock */
#if V8
    const uint32_t n = REG(0xE0001000u) >> 28;

    for (uint32_t i = 0u; i < n; i++) {
        DWT_FUNCTION(i) = 0u;
        DWT_COMP(i) = 0xFFFFFFFFu;
        say("comp", DWT_COMP(i));
        DWT_COMP(i) = 0xDEADBEE0u; /* where nothing is, and no number of ours */
        for (uint32_t m = 0u; m < 16u; m++) {
            DWT_FUNCTION(i) = m;
            say("function", DWT_FUNCTION(i));
            DWT_FUNCTION(i) = 0u;
        }
        for (uint32_t a = 2u; a < 4u; a++) {
            DWT_FUNCTION(i) = a << 4 | 2u;
            say("action", DWT_FUNCTION(i));
            DWT_FUNCTION(i) = 0u;
        }
        for (uint32_t v = 1u; v < 4u; v++) {
            DWT_FUNCTION(i) = v << 10 | 4u;
            say("size", DWT_FUNCTION(i));
            DWT_FUNCTION(i) = 0u;
        }
    }
#endif
}

/* The single shot: what sets its status, what clears that, and when it fires. */
static void single(uint32_t select, uint32_t again)
{
    TRC(SSCSR0) = 0u;
    __asm__ volatile("dsb");
    say("sscsr-cleared", TRC(SSCSR0));
    TRC(SSPCICR0) = select;
    TRC(SSCCR0) = again;
    TRC(RSCTLR(2u)) = 3u << 16 | 1u;
    TRC(EVENTCTL0R) = 2u;
    TRC(EVENTCTL1R) = 1u;
    T(calls, 0u, 0u);
    say("sscsr", TRC(SSCSR0));
    T(calls, 0u, 0u);
    say("sscsr", TRC(SSCSR0));
}

static void t_single(void)
{
    set_up(0u);
    single(0u, 0u);
    watch(0u, 8u, AT(leaf), 0u);
    single(0u, 0u);
    single(A, 0u);
    single(A, 1u << 24);
    single(B, 0u);
    watch(1u, 8u, AT(nested) + 6u, 0u);
    single(B, 0u);
    single(A | B, 1u << 24);
    watch(0u, 0u, 0u, 0u);
    watch(1u, 0u, 0u, 0u);
    single(0u, 0u);
    TRC(SSCSR0) = 0u;
    TRC(SSPCICR0) = 0u;
    TRC(SSCCR0) = 0u;
    TRC(RSCTLR(2u)) = 0u;
    set_up(0u);
}

#if V8
/* Which of a pair of comparators is heard, and what each says of itself. */
static void pair(uint32_t first, uint32_t second, uint32_t from, uint32_t to)
{
    DWT_FUNCTION(0u) = 0u;
    DWT_FUNCTION(1u) = 0u;
    DWT_COMP(0u) = from;
    DWT_COMP(1u) = to;
    DWT_FUNCTION(0u) = first;
    DWT_FUNCTION(1u) = second;
    for (uint32_t i = 0u; i < 3u; i++) {
        TRC(RSCTLR(2u)) = 1u << 16 | 1u << i;
        TRC(VICTLR) = 0x202u;
        T(calls, 0u, 0u);
    }
    (void)DWT_FUNCTION(0u);
    (void)DWT_FUNCTION(1u);
    TRC(VICTLR) = 0x201u;
    T(calls, 0u, 0u);
    say("matched", DWT_FUNCTION(0u));
    say("matched", DWT_FUNCTION(1u));
    say("matched", DWT_FUNCTION(0u));
    say("matched", DWT_FUNCTION(1u));
}

static void t_pairs(void)
{
    pair(2u, 0u, AT(leaf), AT(nested));
    pair(0u, 2u, AT(leaf), AT(nested));
    pair(2u, 2u, AT(leaf), AT(nested));
    pair(2u, 3u, AT(calls), AT(calls) + 6u);
    pair(0u, 3u, AT(calls), AT(calls) + 6u); /* the end of nothing */
    pair(3u, 0u, AT(calls) + 6u, AT(calls));
    pair(2u, 3u, AT(calls) + 6u, AT(calls));  /* and one that ends before it begins */
    pair(2u, 3u, AT(calls) + 1u, AT(calls) + 7u);
    pair(2u, 0u, AT(leaf) + 1u, 0u);
    pair(4u, 5u, AT(calls), AT(calls) + 6u); /* of data */
    watch(0u, 0u, 0u, 0u);
    TRC(RSCTLR(2u)) = 0u;
    set_up(0u);
}

/* With DEMCR.TRCENA off, which is the DWT's and the ITM's. */
static void off(const char *name, uint32_t op)
{
    mark();
    DEMCR &= ~(1u << 24);
    __asm__ volatile("dsb; isb");
    ((trace_t *)(AT(trace) | 1u))((op_t *)(op | 1u), 0u, 0u, &TRC(PRGCTLR));
    idle();
    DEMCR |= 1u << 24;
    __asm__ volatile("dsb; isb");
    ITM_TER = 0xFFFFFFFFu;
    ITM_TCR = 1u << 16 | 1u;
    put_s("t is ");
    put_x(test);
    diff_putc(' ');
    put_s(name);
    diff_putc('\n');
    drain(6000u);
}

static void t_off(void)
{
    off("off-calls", AT(calls));
    watch(0u, 8u, AT(calls) & ~7u, 3u);
    TRC(RSCTLR(2u)) = 1u << 16 | A;
    TRC(VICTLR) = 0x202u;
    off("off-watched", AT(calls));
    T(calls, 0u, 0u);
    TRC(RSCTLR(2u)) = 1u << 16 | 1u << 20 | A;
    off("off-not-watched", AT(calls));
    watch(0u, 0u, 0u, 0u);
    TRC(RSCTLR(2u)) = 0u;
    set_up(0u);
}

/* ------------------------------------------------------------------ */
/* The Security Extension                                              */
/* ------------------------------------------------------------------ */

#define SAU(off) REG(0xE000EDD0u + (off))
#define NVIC(off) REG(0xE000E000u + (off))
#define NVIC_NS(off) REG(0xE002E000u + (off))
#define IRQ7 0x80u

static void region(uint32_t n, uint32_t from, uint32_t size, uint32_t nsc)
{
    SAU(8u) = n;
    SAU(0xCu) = from;
    SAU(0x10u) = (from + size - 32u) | nsc << 1 | 1u;
}

static void open_theirs(void)
{
    uint32_t *const v = (uint32_t *)(THEIRS(more.ns) + 0x400u);

    SAU(0u) = 0u;
    for (uint32_t i = 0u; i < 8u; i++) {
        SAU(8u) = i;
        SAU(0x10u) = 0u;
    }
    region(0u, THEIRS(more.ns), sizeof(more.ns), 0u);
    region(1u, THEIRS(more.gate), sizeof(more.gate), 1u);
    copy(more.gate, etm_gate_code, etm_ns_end);
#if defined(DIFF_V81M) && defined(DIFF_SECURE)
    /* The gate of the DTCM: a block is one state's, or the other's. */
    const uint32_t shift = (REG(0xE001E604u) & 15u) + 5u;

    for (uint32_t at = (uint32_t)more.ns & 0x1FFFFu, end = at + sizeof(more.ns); at < end;
         at += 1u << shift) {
        REG(0xE001E610u + 4u * ((at >> shift) / 32u)) |= 1u << ((at >> shift) & 31u);
    }
#endif
    SAU(0u) = 1u;
    __asm__ volatile("dsb; isb");
    copy((volatile uint32_t *)THEIRS(more.ns), etm_ns_code, etm_gate_code);
    for (uint32_t i = 0u; i < 32u; i++) {
        v[i] = NS_AT(ns_handler) | 1u;
    }
    REG(0xE002ED08u) = (uint32_t)v;
    __asm__ volatile("msr msp_ns, %0; msr control_ns, %1; msr primask_ns, %1;"
                     "msr basepri_ns, %1; msr faultmask_ns, %1; msr msplim_ns, %1;"
                     "dsb; isb"
                     :
                     : "r"(THEIRS(more.ns) + sizeof(more.ns)), "r"(0u));
}

static void t_theirs(void)
{
    static const uint32_t k_options[] = {0u, RS, COND(7u), BB};

    open_theirs();
    say("sfsr", REG(0xE000EDE4u));
    for (uint32_t i = 0u; i < 4u; i++) {
        set_up(k_options[i]);
        M(ns_call, NS_AT(ns_leaf), 0u);
        M(ns_call, NS_AT(ns_calls), 0u);
        M(ns_call, NS_AT(ns_branches), 0u);
        M(ns_twice, NS_AT(ns_leaf), 0u);
        M(ns_twice, NS_AT(ns_calls), 0u);
        M(ns_call, NS_AT(ns_enter), GATE_AT(gate) | 1u);
        M(ns_call, NS_AT(ns_enter), GATE_AT(gate_calls) | 1u);
        M(ns_call, NS_AT(ns_enter_twice), GATE_AT(gate_calls) | 1u);
        M(ns_twice, NS_AT(ns_enter_twice), GATE_AT(gate) | 1u);
        M(ns_call, NS_AT(ns_svc), 0u);
        /* Faults of theirs, which are ours to take. */
        handler(3u, MORE_AT(step_ns));
        M(ns_call, NS_AT(ns_load), HOLE);
        handler(3u, MORE_AT(ns_to_caller));
        M(ns_call, NS_AT(ns_enter), MORE_AT(look) | 1u);
        handler(3u, AT(handler));
        /* An interrupt of theirs, while they run and while we do; and one of ours. */
        NVIC(0x380u) = IRQ7;
        NVIC(0x100u) = IRQ7;
        M(ns_call, NS_AT(ns_pends), 0xE000E200u);
        M(let_store_isb, 0xE000E200u, IRQ7);
        NVIC(0x180u) = IRQ7;
        NVIC(0x280u) = IRQ7;
        NVIC(0x380u) = 0u;
        say("sfsr", REG(0xE000EDE4u));
        REG(0xE000EDE4u) = 0xFFu;
        CFSR = 0xFFFFFFFFu;
        HFSR = 0xFFFFFFFFu;
    }
    /* What is left out by the level, and a trace that begins in theirs. */
    set_up(0u);
    TRC(VICTLR) = 0x201u | 1u << 16;
    M(ns_call, NS_AT(ns_svc), 0u);
    TRC(VICTLR) = 0x201u | 1u << 19;
    M(ns_call, NS_AT(ns_svc), 0u);
    watch(0u, 8u, NS_AT(ns_calls), 0u);
    TRC(VIPCSSCTLR) = A;
    TRC(VICTLR) = 0x001u;
    M(ns_call, NS_AT(ns_calls), 0u);
    TRC(VIPCSSCTLR) = 0u;
    watch(0u, 0u, 0u, 0u);
    set_up(0u);
    SAU(0u) = 0u;
    __asm__ volatile("dsb; isb");
}
#endif

/* ------------------------------------------------------------------ */
/* ARMv8.1-M                                                           */
/* ------------------------------------------------------------------ */

#ifdef DIFF_V81M
static void t_loops(void)
{
    static const uint32_t k_options[] = {0u, RS, COND(7u), BB};

    handler(14u, AT(handler));
    for (uint32_t i = 0u; i < 4u; i++) {
        set_up(k_options[i]);
        M(loop_dls, 1u, 0u);
        M(loop_dls, 5u, 0u);
        M(loop_wls, 0u, 0u);
        M(loop_wls, 3u, 0u);
        M(loop_wlstp, 0u, 0u);
        M(loop_wlstp, 4u, 0u);
        M(loop_wlstp, 13u, 0u);
        M(loop_dlstp, 40u, 0u);
        M(loop_lctp, 9u, 0u);
        M(loop_lctp, 9u, 9u);
        M(loop_ever, 4u, 0u);
        M(loop_let, ICSR, 1u << 28);
        M(loop_calls, 3u, 0u);
        M(future, 0u, 0u);
        M(selects, 0u, 0u);
        M(selects, 0u, 1u);
        M(clears, 0u, 0u);
        M(predicated, 0u, 1u);
    }
    set_up(0u);
}
#endif

#if V8
/* Which of ARMv8-M's instructions are a load, a store, another or a branch: t_kinds. */
static void t_kinds8(void)
{
    static const uint32_t k[] = {
        0xE8D01F8Fu, 0xE8D01F9Fu, 0xE8D01FAFu, 0xE8C01F8Fu, 0xE8C01F9Fu, 0xE8C01FAFu,
        0xE8D01FEFu, 0xE8C01FE2u, 0xE840F100u, 0xE840F180u, 0xFB90F0F0u, 0xF3EF8188u,
        0xF3818888u, 0x4704u,     0x4784u,     0xEC300A00u, 0xEC200A00u,
#ifdef DIFF_V81M
        0xE89F0004u, 0xE89F8004u, 0xEC9F0A01u, 0xEA5001CFu, 0xEA50212Du, 0xED904F80u,
        0xED804F80u, 0xED900900u, 0xED800900u, 0xEE401B10u, 0xEE501B10u, 0xEE001910u,
        0xEEED1A10u, 0xEEFD1A10u, 0xEDD0AF80u,
        0xEE300901u, 0xEF200840u, 0xEA508001u,
#endif
    };
    static const uint32_t k_cond[] = {1u, 2u, 7u};
    volatile uint16_t *const at = (volatile uint16_t *)AT(one_insn);

    handler(3u, AT(step_over)); /* of what may not be in an IT block */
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
    CFSR = 0xFFFFFFFFu;
    HFSR = 0xFFFFFFFFu;
    handler(3u, AT(handler));
    set_up(0u);
}
#endif

#if V8
/* What a part refuses in an IT block, of all that ARM keeps out of one: where the
 * condition does not hold, so that none of them is made. */
static void t_in_it(void)
{
    static const uint32_t k[] = {
#include "in-it.inc"
    };
    volatile uint16_t *const at = (volatile uint16_t *)MORE_AT(in_it_insn);
    uint32_t run = 0u;

    handler(3u, AT(step_over));
    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        at[0] = (uint16_t)(k[i] >> 16);
        at[1] = (uint16_t)k[i];
        __asm__ volatile("dsb; isb");
        CFSR = 0xFFFFFFFFu;
        ((void (*)(uint32_t, uint32_t))(MORE_AT(in_it) | 1u))(0u, 1u);
        if (CFSR == 0u) {
            run++;
            say("in-it-may-be", k[i]);
        } else if (CFSR != 0x10000u) { /* not UNDEFINSTR */
            say("in-it-cfsr", CFSR);
        }
    }
    say("in-it-asked", sizeof(k) / sizeof(k[0]));
    say("in-it-may-be-all", run);
    CFSR = 0xFFFFFFFFu;
    HFSR = 0xFFFFFFFFu;
    handler(3u, AT(handler));
}
#endif

static void t_more(void)
{
    copy(more.code, etm_more_code, etm_more_end);
    __asm__ volatile("dsb; isb");
    t_let();
    t_places();
    t_units();
    t_single();
#if V8
    t_pairs();
    t_off();
    t_kinds8();
    t_in_it();
    t_theirs();
#endif
#ifdef DIFF_V81M
    t_loops();
#endif
}
