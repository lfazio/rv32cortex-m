/* SPDX-License-Identifier: Apache-2.0 */
/*
 * smp.c - the second Cortex-M, as an RP2350 or an RP2040 starts it (--cores 2).
 *
 * tests/armv7m-diff/mp.c is what the RP2350 answered of the block between the
 * two and of its exclusives, one thing at a time and the cores in step. This
 * is the two of them at work, on every Cortex-M there is here:
 *
 *   - core 1 out of the boot ROM by its six words, and who each is;
 *   - a counter under a spinlock of the block's, and one by LDREX and STREX
 *     where the core has them, and a lock made of those;
 *   - DMB, as the two stores and the two loads that need it;
 *   - code: rewritten by one core and run by the other behind an ISB, and by
 *     one that is told by an interrupt; and an address that one core may run
 *     and the other's MPU refuses, the case a JIT gets wrong whose blocks do
 *     not say whose they are;
 *   - WFE and WFI, ended by the other's SEV and by its word, and SysTick on a
 *     core that sleeps;
 *   - and that a BKPT ends the run with the other core asleep, or in a loop.
 *
 * Core 0 alone prints. Every wait is bounded, and a run passes by ARM-SMP-END
 * with its counts alone. SMP_SHORT is for a slice of one instruction.
 */
#include "core1.h"

#include <stdint.h>

#define REG(a) (*(volatile uint32_t *)(a))
#define UART (*(volatile uint8_t *)0x10000000u)
#define ACTLR REG(0xE000E008u)
#define SYST_CSR REG(0xE000E010u)
#define SYST_RVR REG(0xE000E014u)
#define SYST_CVR REG(0xE000E018u)
#define ISER REG(0xE000E100u)
#define ICSR REG(0xE000ED04u)
#define VTOR REG(0xE000ED08u)
#define SHCSR REG(0xE000ED24u)
#define MPU_CTRL REG(0xE000ED94u)
#define MPU_RNR REG(0xE000ED98u)
#define MPU_RBAR REG(0xE000ED9Cu)
#define MPU_RASR REG(0xE000EDA0u) /* RLAR, on ARMv8-M */
#define MPU_MAIR0 REG(0xE000EDC0u)

#if __ARM_ARCH_6M__
#define LINE 15u /* and core 1's is the next */
#else
#define LINE 25u
#define EXCLUSIVES 1
#endif

#ifdef SMP_SHORT
#define ROUNDS 60u
#define MEETINGS 30u
#define VERSIONS 4u
#define AGAIN 6u
#elif defined(SMP_LONG)
#define ROUNDS 20000u
#define MEETINGS 20000u
#define VERSIONS 200u
#define AGAIN 60u
#else
#define ROUNDS 2000u
#define MEETINGS 400u
#define VERSIONS 20u
#define AGAIN 60u
#endif
#define PATIENCE 4000000u

#define dmb() __asm__ volatile("dmb" ::: "memory")
#define dsb() __asm__ volatile("dsb" ::: "memory")
#define isb() __asm__ volatile("isb" ::: "memory")

static uint32_t checks, fails;

static void put(const char *s)
{
    while (*s != '\0') {
        UART = (uint8_t)*s++;
    }
}

static void hex(uint32_t v)
{
    for (int s = 28; s >= 0; s -= 4) {
        UART = (uint8_t) "0123456789abcdef"[(v >> s) & 15u];
    }
}

static void check(const char *what, uint32_t got, uint32_t want)
{
    checks++;
    if (got != want) {
        fails++;
        put("FAIL ");
        put(what);
        put(" got ");
        hex(got);
        put(" want ");
        hex(want);
        put("\n");
    }
}

/* ------------------------------------------------------------------ */
/* Work for the other core                                             */
/* ------------------------------------------------------------------ */

static volatile uint32_t g_ticks[2];
static volatile uint32_t g_words[2];
static volatile uint32_t g_word;
static volatile uint32_t g_faults[2];
static volatile uint32_t g_unexpected;

static uint32_t self(void)
{
    return CPUID;
}

static void on_tick(void)
{
    g_ticks[self()]++;
}

static void on_word(void)
{
    const uint32_t me = self();

    while ((FIFO_ST & VLD) != 0u) {
        g_word = FIFO_RD;
        g_words[me]++;
    }
    FIFO_ST = 0u;
    dsb();
}

/* MOVS r0, #n; BX lr: and forty of them, on two pages. */
static volatile uint16_t g_code[2048] __attribute__((aligned(4096)));

/*
 * A call into what this core may not run faults at its first instruction:
 * back to the caller, with a word that no function here returns. Any other
 * fault ends the run by name.
 */
void refused(uint32_t *frame)
{
    if (frame[6] - (uint32_t)g_code >= sizeof(g_code)) {
        put("FAIL a fault of core ");
        hex(self());
        put(" at ");
        hex(frame[6]);
        put("\n");
        __asm__ volatile("bkpt #1");
    }
    g_faults[self()]++;
    frame[0] = 0xF417u;
    frame[6] = frame[5] & ~1u;
    frame[7] |= 1u << 24;
}

__attribute__((naked)) static void on_fault(void)
{
    __asm__ volatile("mov r0, lr\n\tmovs r1, #4\n\ttst r0, r1\n\t"
                     "mrs r0, msp\n\tbeq 1f\n\tmrs r0, psp\n"
                     "1:\tpush {r1, lr}\n\tbl refused\n\tpop {r1, pc}");
}

static void on_other(void)
{
    uint32_t n;

    __asm__ volatile("mrs %0, ipsr" : "=r"(n));
    g_unexpected = n | 0x100u;
}

static uint32_t g_vectors[2][64] __attribute__((aligned(256)));
static uint32_t g_stack[512] __attribute__((aligned(8)));

static void vectors(uint32_t core)
{
    uint32_t *const v = g_vectors[core];

    for (uint32_t i = 0u; i < 64u; i++) {
        v[i] = (uint32_t)on_other;
    }
    v[3] = (uint32_t)on_fault;
    v[4] = (uint32_t)on_fault;
    v[15] = (uint32_t)on_tick;
#if __ARM_ARCH_6M__
    v[16u + LINE + core] = (uint32_t)on_word;
#else
    v[16u + LINE] = (uint32_t)on_word;
#endif
}

static void ready(void)
{
#if __ARM_ARCH_8M_MAIN__
    ACTLR = 1u << 29; /* EXTEXCLALL: without it an M33 asks nobody */
#endif
#if !__ARM_ARCH_6M__
    SHCSR |= 1u << 16;
#endif
    dsb();
    isb();
}

typedef uint32_t (*job_t)(void);
static volatile job_t g_job;
static volatile uint32_t g_given, g_done, g_answer;

__attribute__((noreturn)) static void core1(void)
{
    ready();
    for (uint32_t seen = 0u;;) {
        while (g_given == seen) {
        }
        dmb();
        seen = g_given;
        g_answer = g_job();
        dmb();
        g_done = seen;
    }
}

static void give(job_t job)
{
    g_job = job;
    dmb();
    g_given++;
}

static uint32_t taken(void)
{
    for (uint32_t i = 0u; i < PATIENCE; i++) {
        if (g_done == g_given) {
            dmb();
            return g_answer;
        }
    }
    return 0xDEADu;
}

static uint32_t on1(job_t job)
{
    give(job);
    return taken();
}

static uint32_t until(volatile uint32_t *w, uint32_t v)
{
    for (uint32_t i = 0u; i < PATIENCE; i++) {
        if (*w == v) {
            dmb();
            return 1u;
        }
    }
    return 0u;
}

static uint32_t who(void)
{
    uint32_t ipsr;

    __asm__ volatile("mrs %0, ipsr" : "=r"(ipsr));
    return self() | (ipsr << 8) | (VTOR == (uint32_t)g_vectors[1] ? 0x10000u : 0u);
}

/* ------------------------------------------------------------------ */
/* What they share                                                     */
/* ------------------------------------------------------------------ */

static volatile uint32_t g_plain;

static uint32_t count_spin(void)
{
    for (uint32_t i = 0u; i < ROUNDS; i++) {
        while (SPIN(7u) == 0u) {
        }
        dmb();
        g_plain = g_plain + 1u;
        dmb();
        SPIN(7u) = 0u;
    }
    return 1u;
}

#ifdef EXCLUSIVES
static volatile uint32_t g_sum;
static volatile uint32_t g_lock;
static volatile uint32_t g_locked;
static volatile uint16_t g_half[2];

static uint32_t add(volatile uint32_t *w, uint32_t n)
{
    uint32_t was, is, no;

    do {
        __asm__ volatile("ldrex %0, [%3]\n\tadd %1, %0, %4\n\t"
                         "strex %2, %1, [%3]"
                         : "=&r"(was), "=&r"(is), "=&r"(no)
                         : "r"(w), "r"(n)
                         : "cc", "memory");
    } while (no != 0u);
    return was;
}

static uint32_t count_excl(void)
{
    const uint32_t me = self();

    for (uint32_t i = 0u; i < ROUNDS; i++) {
        uint32_t v, no;

        (void)add(&g_sum, 3u);
        /* Two halves of one word, a core each: neither may lose its own. */
        do {
            __asm__ volatile("ldrexh %0, [%2]\n\tadd %0, #1\n\t"
                             "strexh %1, %0, [%2]"
                             : "=&r"(v), "=&r"(no)
                             : "r"(&g_half[me])
                             : "cc", "memory");
        } while (no != 0u);
        do {
            __asm__ volatile("ldrex %0, [%2]\n\tcbz %0, 1f\n\tclrex\n\t"
                             "movs %1, #1\n\tb 2f\n1:\tmovs %0, #1\n\t"
                             "strex %1, %0, [%2]\n2:"
                             : "=&l"(v), "=&l"(no)
                             : "r"(&g_lock)
                             : "cc", "memory");
        } while (no != 0u);
        dmb();
        g_locked = g_locked + 1u;
        dmb();
        g_lock = 0u;
    }
    return 1u;
}

/* The other's plain store between an LDREX and its STREX, of the value that
 * was there: the STREX is refused, and one of another granule's is not. */
static volatile uint32_t g_target[8] __attribute__((aligned(16)));
static volatile uint32_t g_step;

static uint32_t store_between(void)
{
    (void)until(&g_step, 1u);
    g_target[2] = g_target[2];
    dmb();
    g_step = 2u;
    (void)until(&g_step, 3u);
    g_target[2] = g_target[2];
    dmb();
    g_step = 4u;
    return 1u;
}

static uint32_t between(volatile uint32_t *w, uint32_t step)
{
    uint32_t v, no;

    __asm__ volatile("ldrex %0, [%1]" : "=r"(v) : "r"(w) : "memory");
    g_step = step;
    while (g_step == step) {
    }
    __asm__ volatile("strex %0, %1, [%2]"
                     : "=&r"(no)
                     : "r"(v), "r"(w)
                     : "memory");
    return no;
}
#endif

/* Two stores and two loads: with a DMB between, one of the two sees the
 * other's. The rounds are begun together, by a count each. */
static volatile uint32_t g_x __attribute__((aligned(64)));
static volatile uint32_t g_y __attribute__((aligned(64)));
static volatile uint32_t g_at[2] __attribute__((aligned(64)));
static volatile uint32_t g_saw;

static void meet(uint32_t me, uint32_t n)
{
    g_at[me] = n;
    dmb();
    while (g_at[me ^ 1u] < n) {
    }
}

static uint32_t litmus1(void)
{
    for (uint32_t i = 1u; i <= MEETINGS; i++) {
        meet(1u, 3u * i);
        g_y = i;
        dmb();
        g_saw = g_x;
        meet(1u, 3u * i + 1u);
        meet(1u, 3u * i + 2u);
    }
    return 1u;
}

static uint32_t litmus0(void)
{
    uint32_t neither = 0u;

    for (uint32_t i = 1u; i <= MEETINGS; i++) {
        uint32_t mine;

        meet(0u, 3u * i);
        g_x = i;
        dmb();
        mine = g_y;
        meet(0u, 3u * i + 1u);
        neither += (mine != i && g_saw != i) ? 1u : 0u;
        meet(0u, 3u * i + 2u);
    }
    return neither;
}

/* ------------------------------------------------------------------ */
/* Code                                                                */
/* ------------------------------------------------------------------ */

static volatile uint32_t g_version;
static volatile uint32_t g_reached; /* the version that core 1 is done with */

static uint32_t call(uint32_t slot)
{
    return ((uint32_t(*)(void))((uint32_t)&g_code[slot] | 1u))();
}

static void write_code(uint32_t n)
{
    for (uint32_t s = 0u; s < 40u; s++) {
        g_code[48u * s] = (uint16_t)(0x2000u | ((n + s) & 0xFFu));
        g_code[48u * s + 1u] = 0x4770u;
    }
}

/* Runs each version until the next is there, an ISB in front of each look. */
static uint32_t run_versions(void)
{
    uint32_t wrong = 0u;

    for (uint32_t n = 1u; n <= VERSIONS; n++) {
        (void)until(&g_version, n);
        isb();
        for (uint32_t k = 0u; k < AGAIN; k++) {
            wrong += (call(48u * (k % 40u)) != ((n + k % 40u) & 0xFFu)) ? 1u : 0u;
        }
        dmb();
        g_reached = n;
    }
    return wrong;
}

static uint32_t rewrite(void)
{
    uint32_t late = 0u;

    for (uint32_t n = 1u; n <= VERSIONS; n++) {
        write_code(n);
        dsb();
        g_version = n;
        late += 1u - until(&g_reached, n);
    }
    return late;
}

/* The same, the news by an interrupt, whose entry and return are what the
 * other synchronises by: it has no ISB. Not on ARMv6-M's model of one. */
static uint32_t run_told(void)
{
    uint32_t wrong = 0u;

#if __ARM_ARCH_6M__
    ISER = 1u << (LINE + 1u);
#else
    ISER = 1u << LINE;
#endif
    for (uint32_t n = 1u; n <= VERSIONS; n++) {
        const uint32_t was = g_words[1];

        g_reached = n;
        while (g_words[1] == was) {
            wrong += call(0u) == 0xFFFFFFFFu ? 1u : 0u; /* any: it is running */
        }
        for (uint32_t k = 0u; k < AGAIN; k++) {
            const uint32_t s = k % 40u;

            wrong += (call(48u * s) != ((g_word + s) & 0xFFu)) ? 1u : 0u;
        }
    }
    return wrong;
}

/*
 * What is being run while it is rewritten may be either, by the
 * architecture for these encodings alone (a MOVS is not among them, and here
 * it is one or the other): core 1 calls slot 0, and core 0 writes the rest
 * first and slot 0 last.
 */
static uint32_t tell(void)
{
    uint32_t late = 0u;

    for (uint32_t n = 1u; n <= VERSIONS; n++) {
        late += 1u - until(&g_reached, n);
        write_code(100u + n);
        dsb();
        FIFO_WR = 100u + n;
    }
    return late;
}

/* One page that core 1's MPU refuses, and core 0 runs. */
static void refuse(uint32_t on)
{
#if __ARM_ARCH_8M_MAIN__ || __ARM_ARCH_8_1M_MAIN__
    MPU_MAIR0 = 0x44u;
    MPU_RNR = 0u;
    MPU_RBAR = (uint32_t)g_code | (1u << 1) | 1u; /* read, write, XN */
    MPU_RASR = (((uint32_t)g_code + 4095u) & ~31u) | on;
#else
    MPU_RNR = 0u;
    MPU_RBAR = (uint32_t)g_code;
    MPU_RASR = (1u << 28) | (3u << 24) | (1u << 17) | (11u << 1) | on;
#endif
    MPU_CTRL = on != 0u ? 5u : 0u;
    dsb();
    isb();
}

static uint32_t call_often(void)
{
    uint32_t sum = 0u;

    for (uint32_t k = 0u; k < AGAIN; k++) {
        sum += call(48u);
    }
    return sum;
}

static uint32_t refused_often(void)
{
    uint32_t sum;

    refuse(1u);
    sum = call_often();
    refuse(0u);
    return sum;
}

/* ------------------------------------------------------------------ */
/* Sleep                                                               */
/* ------------------------------------------------------------------ */

static volatile uint32_t g_flag;
static volatile uint32_t g_dozes; /* core 1 is about to sleep */

/* And has, by all appearances: a few slices of the runner's. */
static void asleep(void)
{
    (void)until(&g_dozes, 1u);
    g_dozes = 0u;
    for (uint32_t i = 0u; i < 20000u; i++) {
        __asm__ volatile("");
    }
}

static uint32_t sleep_wfe(void)
{
    uint32_t n = 0u;

    g_dozes = 1u;
    while (g_flag == 0u) {
        __asm__ volatile("wfe");
        n++;
    }
    return n != 0u ? 1u : 0u;
}

static uint32_t sleep_wfi(void)
{
    const uint32_t was = g_words[1];

    g_dozes = 1u;
    while (g_words[1] == was) {
        __asm__ volatile("wfi");
    }
    return g_word;
}

static uint32_t sleep_tick(void)
{
    const uint32_t was = g_ticks[1];

    SYST_RVR = 5000u;
    SYST_CVR = 0u;
    SYST_CSR = 7u;
    while (g_ticks[1] - was < 3u) {
        __asm__ volatile("wfi");
    }
    SYST_CSR = 0u;
    return 3u;
}

__attribute__((noreturn)) static uint32_t sleep_for_ever(void)
{
    g_dozes = 1u;
#ifdef SMP_LOOP
    for (;;) {
        __asm__ volatile("" ::: "memory");
    }
#else
    for (;;) {
        __asm__ volatile("wfi");
    }
#endif
}

/* ------------------------------------------------------------------ */

int main(void)
{
    vectors(0u);
    vectors(1u);
    dsb();
    VTOR = (uint32_t)g_vectors[0];
    ready();
    check("core 0 is", self(), 0u);
    check("launched again",
          launch((uint32_t)g_vectors[1], (uint32_t)&g_stack[512], core1), 0u);
    check("core 1 is", on1(who), 0x10001u);

    give(count_spin);
    (void)count_spin();
    check("spinning, done", taken(), 1u);
    check("counted under a spinlock", g_plain, 2u * ROUNDS);
#ifdef EXCLUSIVES
    give(count_excl);
    (void)count_excl();
    check("exclusives, done", taken(), 1u);
    check("added", g_sum, 6u * ROUNDS);
    check("under a lock", g_locked, 2u * ROUNDS);
    check("a half", g_half[0], ROUNDS & 0xFFFFu);
    check("the other half", g_half[1], ROUNDS & 0xFFFFu);
    give(store_between);
    check("a store between", between(&g_target[0], 1u), 1u);
    check("a store elsewhere", between(&g_target[4], 3u), 0u);
    check("stores, done", taken(), 1u);
#endif
    give(litmus1);
    check("neither saw the other", litmus0(), 0u);
    check("litmus, done", taken(), 1u);

    give(run_versions);
    check("code late", rewrite(), 0u);
    check("code stale", taken(), 0u);
    write_code(100u);
    g_reached = 0u;
    give(run_told);
    check("told late", tell(), 0u);
    check("told stale", taken(), 0u);

    write_code(7u);
    dsb();
    isb();
    check("may run it", call_often(), 8u * AGAIN);
    check("core 1 too", on1(call_often), 8u * AGAIN);
    check("core 1 may not", on1(refused_often), 0xF417u * AGAIN);
    check("faults", g_faults[1], AGAIN);
    check("core 0 still may", call_often(), 8u * AGAIN);
    check("core 1 again", on1(call_often), 8u * AGAIN);
    check("faults of core 0", g_faults[0], 0u);

    give(sleep_wfe);
    asleep();
    g_flag = 1u;
    dsb();
    __asm__ volatile("sev");
    check("woken by an event", taken(), 1u);
    give(sleep_wfi);
    asleep();
    FIFO_WR = 0x1234u;
    check("woken by a word", taken(), 0x1234u);
    check("ticks while asleep", on1(sleep_tick), 3u);
    check("no other exception", g_unexpected, 0u);

    put("ARM-SMP-END checks=");
    hex(checks);
    put(" fails=");
    hex(fails);
    put("\n");
    give(sleep_for_ever);
    asleep();
    return 0; /* start.S's BKPT, with core 1 where it is */
}
