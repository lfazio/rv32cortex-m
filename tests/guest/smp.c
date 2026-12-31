/* SPDX-License-Identifier: Apache-2.0 */
/*
 * smp.c - several RV32 harts (`--cores N`), each seen by the others.
 *
 * Every hart starts at reset, a0 and mhartid its number, and start.S sends
 * all but the first to sleep until their msip is written. From then on they
 * share memory, the CLINT and the APLIC, and nothing else: each has its own
 * registers, CSRs, PMP, page tables and reservation. What is checked is what
 * one hart can see of another:
 *
 *   - who each is, and a stack each;
 *   - msip and mtimecmp of every hart, by that hart and by another, and the
 *     APLIC's target, IDC by IDC;
 *   - that LR/SC, the AMOs and AMOCAS are atomic between harts, and that a
 *     lock made of them guards a plain counter;
 *   - that a reservation is lost to another hart's store to its word, of
 *     each kind there is, the value written being the value that was there,
 *     and to nothing else; and that WRS.NTO ends for it;
 *   - FENCE, as the two stores and two loads that need it;
 *   - code: rewritten by one hart and run by another behind a FENCE.I; an
 *     address one hart may run and another's PMP refuses; and one virtual
 *     address that is another function on each hart, the case a JIT gets
 *     wrong whose blocks do not say whose they are;
 *   - and that exit() ends the run with the others asleep and in a loop.
 *
 * Hart 0 alone prints. Every wait is bounded, so a hart that never answers
 * fails a check, and a run passes by RV-SMP-END with its counts alone.
 */
#include <stdint.h>

#define UART (*(volatile uint8_t *)0x10000000u)
#define MSIP(k) (((volatile uint32_t *)0x02000000u)[k])
#define MTIMECMP(k) ((volatile uint32_t *)0x02004000u + 2u * (k))
#define MTIME ((volatile uint32_t *)0x0200BFF8u)
#define APLIC(off) (*(volatile uint32_t *)(0x0C000000u + (off)))
#define IDC(k, off) APLIC(0x4000u + 32u * (k) + (off))

#define HARTS 4u
#define PATIENCE 4000000u
/*
 * How often each thing is done. Short is for a quantum of one instruction,
 * where the runner changes harts at each: the interleaving is what is asked
 * for there, and it is as fine the first hundred times.
 */
#ifdef SMP_SHORT
#define ROUNDS 40u
#define SENT 10u
#define MEETINGS 20u
#define AGAIN 6u
#define VERSIONS 3u
#elif defined(SMP_LONG) /* for harts that run at once, and may meet */
#define ROUNDS 1000u
#define SENT 20000u
#define MEETINGS 20000u
#define AGAIN 200u
#define VERSIONS 20u
#else
#define ROUNDS 1000u
#define SENT 400u
#define MEETINGS 300u
#define AGAIN 200u
#define VERSIONS 20u
#endif

#define csr_read(n)                                                            \
    ({                                                                         \
        uint32_t v_;                                                           \
        __asm__ volatile("csrr %0, " n : "=r"(v_)::"memory");                  \
        v_;                                                                    \
    })
#define csr_write(n, v)                                                        \
    __asm__ volatile("csrw " n ", %0" ::"r"((uint32_t)(v)) : "memory")

static uint32_t checks, fails, harts;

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
/* Work for another hart                                               */
/* ------------------------------------------------------------------ */

typedef uint32_t (*job_t)(uint32_t hart);
static volatile job_t g_job[HARTS];
static volatile uint32_t g_answer[HARTS];
static volatile uint32_t g_done[HARTS];
static volatile uint32_t g_kind; /* which of several, for the work given */

void hart_main(uint32_t hart)
{
    g_answer[hart] = g_job[hart](hart);
    __asm__ volatile("fence rw, rw");
    g_done[hart] = 1u;
}

static void give(uint32_t hart, job_t job)
{
    g_job[hart] = job;
    g_done[hart] = 0u;
    __asm__ volatile("fence rw, rw");
    MSIP(hart) = 1u;
}

static uint32_t until(volatile uint32_t *w, uint32_t v)
{
    for (uint32_t i = 0u; i < PATIENCE; i++) {
        if (*w == v) {
            __asm__ volatile("fence rw, rw");
            return 1u;
        }
    }
    return 0u;
}

static uint32_t answer(uint32_t hart)
{
    return until(&g_done[hart], 1u) ? g_answer[hart] : 0xDEADDEADu;
}

/* All of them at one thing, hart 0 with the rest. */
static void all(job_t job)
{
    for (uint32_t k = 1u; k < harts; k++) {
        give(k, job);
    }
    (void)job(0u);
    for (uint32_t k = 1u; k < harts; k++) {
        check("a hart ended its work", until(&g_done[k], 1u), 1u);
    }
}

/* ------------------------------------------------------------------ */
/* Who, and interrupts from one to another                             */
/* ------------------------------------------------------------------ */

static uint32_t who(uint32_t hart)
{
    uint32_t sp;

    __asm__ volatile("mv %0, sp" : "=r"(sp));
    return (csr_read("mhartid") << 28) | (hart << 24) | (sp & 0x00FFFFFFu);
}

static volatile uint32_t g_ring;
static uint32_t pass_on(uint32_t hart)
{
    g_ring = g_ring * 16u + hart;
    if (hart + 1u < harts) {
        give(hart + 1u, pass_on);
    }
    return hart;
}

/* A hart with interrupts off, asleep until one of `bits` is up in its mip. */
static uint32_t sleep_for(uint32_t bits)
{
    uint32_t ip = 0u;

    csr_write("mie", bits);
    for (uint32_t i = 0u; i < 1000u && (ip & bits) == 0u; i++) {
        __asm__ volatile("wfi");
        ip = csr_read("mip");
    }
    csr_write("mie", 0u);
    return ip & 0x888u;
}

static void set_alarm(uint32_t hart, uint32_t ahead)
{
    const uint32_t now = MTIME[0];

    MTIMECMP(hart)[1] = 0xFFFFFFFFu;
    MTIMECMP(hart)[0] = now + ahead;
    MTIMECMP(hart)[1] = MTIME[1] + (now + ahead < now ? 1u : 0u);
}

static uint32_t own_alarm(uint32_t hart)
{
    set_alarm(hart, 500u + 300u * hart);
    const uint32_t ip = sleep_for(0x80u);
    MTIMECMP(hart)[1] = 0xFFFFFFFFu;
    return ip | ((csr_read("mip") & 0x80u) << 8);
}

static uint32_t others_alarm(uint32_t hart)
{
    (void)hart;
    return sleep_for(0x80u);
}

static uint32_t claim(uint32_t hart)
{
    const uint32_t ip = sleep_for(0x800u);
    const uint32_t id = IDC(hart, 0x1Cu) >> 16;

    return (ip << 16) | (id << 8) | ((csr_read("mip") >> 11) & 1u);
}

/*
 * Interrupts sent to a hart that is running, one the moment the last is
 * answered: it comes while the hart returns from its handler, looks at its
 * lines and writes its own mip, and each of those is a way to lose it.
 */
static volatile uint32_t g_taken[16] __attribute__((aligned(64)));

/*
 * Four lines that harts write at the same time: a host's core that must wait
 * for them holds its later stores back meanwhile, and its loads go on. With
 * FENCE left out of what the JIT makes, one meeting in four below ended out
 * of order with this in front of it, and one in 18 without.
 */
static volatile uint32_t g_far[4][16] __attribute__((aligned(64)));

static inline void contend(uint32_t v)
{
    for (uint32_t j = 0u; j < 4u; j++) {
        g_far[j][0] = v;
    }
}

static __attribute__((naked, aligned(4))) void on_msip(void)
{
    __asm__ volatile("addi sp, sp, -16\n sw t0, 0(sp)\n sw t1, 4(sp)\n"
                     "csrr t0, mhartid\n slli t0, t0, 2\n"
                     "li t1, 0x02000000\n add t0, t0, t1\n sw zero, 0(t0)\n"
                     "la t0, g_taken\n lw t1, 0(t0)\n addi t1, t1, 1\n"
                     "sw t1, 0(t0)\n"
                     /* and a while, never the same: the next may come at
                      * any moment of the way back */
                     "andi t1, t1, 127\n 1: beqz t1, 2f\n addi t1, t1, -1\n"
                     "j 1b\n 2:\n"
                     "la t0, g_far\n sw t1, 0(t0)\n sw t1, 64(t0)\n"
                     "sw t1, 128(t0)\n sw t1, 192(t0)\n"
                     "lw t0, 0(sp)\n lw t1, 4(sp)\n addi sp, sp, 16\n mret");
}

static uint32_t take_them(uint32_t hart)
{
    uint32_t n = 0u;

    (void)hart;
    csr_write("mtvec", (uint32_t)&on_msip);
    csr_write("mie", 8u);
    __asm__ volatile("csrsi mstatus, 8");
    if (g_kind == 0u) {
        while (g_taken[0] < SENT && n < 50u * PATIENCE) {
            n++; /* nothing here looks at an interrupt line */
        }
    } else {
        while (g_taken[0] < SENT && n < 50u * PATIENCE) {
            __asm__ volatile("csrsi mip, 2\n csrci mip, 2"); /* SSIP */
            n++;
        }
    }
    __asm__ volatile("csrci mstatus, 8");
    csr_write("mie", 0u);
    return g_taken[0];
}

static void while_running(uint32_t k)
{
    for (g_kind = 0u; g_kind < 2u; g_kind = g_kind + 1u) {
        g_taken[0] = 0u;
        give(k, take_them);
        for (uint32_t i = 0u; i < 100000u && MSIP(k) != 0u; i++) {
        } /* start.S has cleared the one that woke it */
        for (uint32_t n = 0u; n < SENT; n++) {
            uint32_t w = 0u;

            contend(n);
            MSIP(k) = 1u;
            while (g_taken[0] == n && w < PATIENCE) {
                w++;
            }
            if (w == PATIENCE) {
                break; /* lost: it is not sent again */
            }
        }
        check("interrupts while it runs", g_taken[0], SENT);
        g_taken[0] = SENT;
        (void)answer(k);
    }
}

static void interrupts(void)
{
    if (harts > 1u) {
        g_ring = 0u;
        give(1u, pass_on);
        for (uint32_t k = 1u; k < harts; k++) {
            /* The last is given its work by the one before it. */
            (void)until(&g_ring, harts == 4u ? 0x123u : harts == 3u ? 0x12u : 1u);
            check("round the ring", answer(k), k);
        }
        check("in its order", g_ring,
              harts == 4u ? 0x123u : harts == 3u ? 0x12u : 1u);
    }
    all(own_alarm);
    for (uint32_t k = 1u; k < harts; k++) {
        check("its own alarm", g_answer[k], 0x80u);
    }
    for (uint32_t k = 1u; k < harts; k++) {
        give(k, others_alarm);
        set_alarm(k, 200u);
        check("an alarm set by another", answer(k), 0x80u);
        check("and nobody else's", csr_read("mip") & 0x80u, 0u);
        MTIMECMP(k)[1] = 0xFFFFFFFFu;
    }

    for (uint32_t k = 1u; k < harts; k++) {
        while_running(k);
    }

    /* A source a hart: 40 + k, level 3, by software. */
    APLIC(0u) = 0x100u;
    for (uint32_t k = 0u; k < harts; k++) {
        const uint32_t s = 40u + k;

        APLIC(4u * s) = 4u;                        /* sourcecfg: rising */
        APLIC(0x3000u + 4u * s) = (k << 18) | 3u;  /* target */
        check("target keeps its hart", APLIC(0x3000u + 4u * s), (k << 18) | 3u);
        APLIC(0x1EDCu) = s;                        /* setienum */
        IDC(k, 0u) = 1u;
    }
    APLIC(0x3000u + 4u * 50u) = (HARTS + 3u) << 18 | 9u;
    check("a hart there is not", APLIC(0x3000u + 4u * 50u) >> 18, 0u);
    for (uint32_t k = 1u; k < harts; k++) {
        APLIC(0x1CDCu) = 40u + k; /* setipnum */
        for (uint32_t j = 0u; j < harts; j++) {
            check("the APLIC's, whose", IDC(j, 0x18u), j == k ? ((40u + k) << 16) | 3u : 0u);
        }
        check("and in no other's mip", csr_read("mip") & 0x800u, 0u);
        give(k, claim);
        check("claimed by its hart", answer(k), (0x800u << 16) | ((40u + k) << 8));
    }
}

/* ------------------------------------------------------------------ */
/* Atomics                                                             */
/* ------------------------------------------------------------------ */

static volatile uint32_t g_sum[8] __attribute__((aligned(64)));
static volatile uint64_t g_wide __attribute__((aligned(64)));
static volatile uint32_t g_lock __attribute__((aligned(64)));
static volatile uint32_t g_plain;

static uint32_t work(uint32_t hart)
{
    for (uint32_t i = 0u; i < ROUNDS; i++) {
        uint32_t t, f;

        __asm__ volatile("amoadd.w zero, %1, (%0)" ::"r"(&g_sum[0]), "r"(1u)
                         : "memory");
        __asm__ volatile("amoxor.w zero, %1, (%0)" ::"r"(&g_sum[1]),
                         "r"(1u << (8u * hart + (i & 7u)))
                         : "memory");
        __asm__ volatile("amomaxu.w zero, %1, (%0)" ::"r"(&g_sum[2]),
                         "r"(i * 4u + hart)
                         : "memory");
        __asm__ volatile("1: lr.w %0, (%2)\n addi %0, %0, 1\n"
                         "sc.w %1, %0, (%2)\n bnez %1, 1b"
                         : "=&r"(t), "=&r"(f)
                         : "r"(&g_sum[3])
                         : "memory");

        /* AMOCAS.W: rd is what is expected and what was there. */
        uint32_t was = g_sum[4];
        for (;;) {
            register uint32_t e __asm__("a4") = was;
            const uint32_t to = was + 3u;

            __asm__ volatile("amocas.w.aqrl %0, %2, (%1)"
                             : "+r"(e)
                             : "r"(&g_sum[4]), "r"(to)
                             : "memory");
            if (e == was) {
                break;
            }
            was = e;
        }
        /* AMOCAS.D, of a value whose halves both move. */
        uint64_t old = g_wide;
        for (;;) {
            register uint64_t e __asm__("a4") = old;
            register uint64_t to __asm__("a6") = old + 0x100000001ull;

            __asm__ volatile("amocas.d.aqrl %0, %2, (%1)"
                             : "+r"(e)
                             : "r"(&g_wide), "r"(to)
                             : "memory");
            if (e == old) {
                break;
            }
            old = e;
        }

        do {
            __asm__ volatile("amoswap.w.aq %0, %2, (%1)"
                             : "=r"(t)
                             : "r"(&g_lock), "r"(1u)
                             : "memory");
        } while (t != 0u);
        g_plain = g_plain + 1u;
        __asm__ volatile("amoswap.w.rl zero, zero, (%0)" ::"r"(&g_lock)
                         : "memory");
    }
    return hart;
}

static void atomics(void)
{
    uint32_t bits = 0u;

    all(work);
    check("amoadd", g_sum[0], harts * ROUNDS);
    for (uint32_t k = 0u; k < harts; k++) {
        /* 125 of each of the eight, or 5: odd, so every bit is left. */
        bits |= 0xFFu << (8u * k);
    }
    check("amoxor", g_sum[1], bits);
    check("amomaxu", g_sum[2], (ROUNDS - 1u) * 4u + harts - 1u);
    check("lr and sc", g_sum[3], harts * ROUNDS);
    check("amocas.w", g_sum[4], 3u * harts * ROUNDS);
    check("amocas.d, low", (uint32_t)g_wide, harts * ROUNDS);
    check("amocas.d, high", (uint32_t)(g_wide >> 32), harts * ROUNDS);
    check("under the lock", g_plain, harts * ROUNDS);
}

/* ------------------------------------------------------------------ */
/* Reservations                                                        */
/* ------------------------------------------------------------------ */

/* 64 bytes, so a cbo.zero of the one is of nothing else. */
static volatile uint32_t g_word[32] __attribute__((aligned(64)));

/* In a function of its own, run until it is translated and then once. */
#define STORES 12u
static __attribute__((noinline)) void store_as(uint32_t kind, volatile uint32_t *w)
{
    uint32_t t;

    switch (kind) {
    case 0u:
        *w = 0u;
        break;
    case 1u:
        ((volatile uint8_t *)w)[3] = 0u;
        break;
    case 2u:
        ((volatile uint16_t *)w)[1] = 0u;
        break;
    case 3u:
        __asm__ volatile("amoor.w zero, zero, (%0)" ::"r"(w) : "memory");
        break;
    case 4u:
        __asm__ volatile("lr.w %0, (%1)\n sc.w %0, zero, (%1)" : "=&r"(t) : "r"(w)
                         : "memory");
        break;
    case 5u:
        __asm__ volatile("li a4, 0\n amocas.w a4, zero, (%0)" ::"r"(w)
                         : "a4", "memory");
        break;
    case 6u: /* the word is the pair's second */
        __asm__ volatile("li a4, 0\n li a5, 0\n amocas.d a4, zero, (%0)" ::"r"(w - 1)
                         : "a4", "a5", "memory");
        break;
    case 7u:
        __asm__ volatile("fmv.w.x ft0, zero\n fsw ft0, 0(%0)" ::"r"(w)
                         : "ft0", "memory");
        break;
    case 8u:
        /* sw.rl zero, (w): Zalasr, which this compiler has no name for. */
        __asm__ volatile(".insn r 0x2F, 2, 0x1D, x0, %0, x0" ::"r"(w) : "memory");
        break;
    case 9u:
        __asm__ volatile("cbo.zero (%0)" ::"r"(w) : "memory");
        break;
    /* These leave it alone. */
    case 10u:
        w[1] = 0u;
        break;
    default:
        w[-1] = 0u;
        break;
    }
}

static uint32_t warm(uint32_t hart)
{
    (void)hart;
    csr_write("mstatus", csr_read("mstatus") | (1u << 13)); /* FS */
    for (uint32_t i = 0u; i < 2u * AGAIN; i++) {
        store_as(i % STORES, &g_word[17]);
    }
    return 0u;
}

static uint32_t store_it(uint32_t hart)
{
    (void)hart;
    store_as(g_kind, &g_word[1]);
    return 0u;
}

/* LR; the store of another; SC. What SC says. */
static uint32_t held_through(uint32_t other)
{
    uint32_t v, f;

    __asm__ volatile("lr.w %0, (%1)" : "=r"(v) : "r"(&g_word[1]) : "memory");
    give(other, store_it);
    (void)answer(other);
    __asm__ volatile("sc.w %0, %1, (%2)" : "=&r"(f) : "r"(v), "r"(&g_word[1])
                     : "memory");
    return f;
}

static uint32_t wait_for_store(uint32_t hart)
{
    uint32_t v, turns = 0u;

    (void)hart;
    csr_write("mie", 0u);
    do {
        __asm__ volatile("lr.w %0, (%1)" : "=r"(v) : "r"(&g_word[1]) : "memory");
        g_word[20] = 1u; /* about to sleep */
        if (v == 0u) {
            __asm__ volatile(".insn i 0x73, 0, x0, x0, 0x00D"); /* wrs.nto */
        }
        turns++;
    } while (v == 0u && turns < PATIENCE);
    return v;
}

static void reservations(void)
{
    static const char *const name[STORES] = {
        "a word store",    "a byte store",  "a halfword store", "an AMO",
        "an SC",           "an AMOCAS.W",   "an AMOCAS.D",      "a float store",
        "a store-release", "a CBO.ZERO",    "the word after",   "the word before"};

    for (uint32_t k = 1u; k < harts; k++) {
        give(k, warm);
        (void)answer(k);
        for (uint32_t kind = 0u; kind < STORES; kind++) {
            g_kind = kind;
            check(name[kind], held_through(k), kind < 10u ? 1u : 0u);
        }
        g_word[1] = 0u;
        g_word[20] = 0u;
        give(k, wait_for_store);
        (void)until(&g_word[20], 1u);
        for (volatile uint32_t i = 0u; i < 2000u; i++) {
        }
        store_as(10u, &g_word[1]);
        g_word[1] = 0x55u;
        check("wrs.nto, ended by a store", answer(k), 0x55u);
    }
}

/* ------------------------------------------------------------------ */
/* FENCE: each stores its own word and reads the other's, and one of   */
/* the two is seen. Only harts that run at once can show it.           */
/* ------------------------------------------------------------------ */

static volatile uint32_t g_x[2][16] __attribute__((aligned(64)));
static volatile uint32_t g_saw[2][16] __attribute__((aligned(64)));
static volatile uint32_t g_at[2][16] __attribute__((aligned(64)));
static uint32_t g_neither, g_late;

static uint32_t meet(uint32_t hart, uint32_t n)
{
    uint32_t w = 0u;

    __asm__ volatile("fence rw, rw");
    g_at[hart][0] = n;
    while (g_at[hart ^ 1u][0] < n && w < PATIENCE) {
        w++;
    }
    __asm__ volatile("fence rw, rw");
    /*
     * Who comes last goes on at once, and who waited only once it has seen
     * it: always the same one first, by more than what is looked for. So the
     * last waits too, for as long as it may take the other, a time of every
     * length.
     */
    if (w == 0u) {
        for (uint32_t j = (n * 5u) & 63u; j != 0u; j--) {
            __asm__ volatile("");
        }
    }
    return w < PATIENCE ? 0u : 1u;
}

static uint32_t litmus(uint32_t hart)
{
    for (uint32_t i = 1u; i <= MEETINGS; i++) {
        if (meet(hart, 2u * i) != 0u) {
            return 1u;
        }
        contend(i + hart); /* what the host's core has to wait for first */
        g_x[hart][0] = i;
        __asm__ volatile("fence rw, rw");
        g_saw[hart][0] = g_x[hart ^ 1u][0];
        if (meet(hart, 2u * i + 1u) != 0u) {
            return 1u;
        }
        if (hart == 0u && g_saw[0][0] < i && g_saw[1][0] < i) {
            g_neither++;
        }
    }
    return 0u;
}

/* ------------------------------------------------------------------ */
/* Code                                                                */
/* ------------------------------------------------------------------ */

#define ADDI_A0(rs1, n) (((uint32_t)(n) << 20) | ((rs1) << 15) | (10u << 7) | 0x13u)
#define RET 0x00008067u
#define ECALL 0x00000073u

/*
 * A jump to the next instruction, and five that return n. What a JIT leaves
 * to its interpreter, the MRET that comes here for one, takes with it what
 * follows as far as a jump: without one here none of this was translated.
 */
static void make(volatile uint32_t *at, uint32_t n, uint32_t end)
{
    at[0] = 0x0040006Fu; /* j .+4 */
    at[1] = ADDI_A0(0u, n);
    for (uint32_t i = 2u; i < 6u; i++) {
        at[i] = ADDI_A0(10u, 0u);
    }
    at[6] = end;
}

/* Call `at`; what it returned, or E and the cause of the trap it was. */
static __attribute__((noinline)) uint32_t try_call(uint32_t at)
{
    register uint32_t a0 __asm__("a0") = at;

    __asm__ volatile("la t1, 1f\n csrw mtvec, t1\n jalr a0\n j 2f\n"
                     ".balign 4\n"
                     "1: csrr a0, mcause\n li t1, 0xE0000000\n or a0, a0, t1\n"
                     "2:\n"
                     : "+r"(a0)::"ra", "t0", "t1", "t2", "a1", "a2", "a3", "a4", "a5",
                       "a6", "a7", "memory");
    return a0;
}

static volatile uint32_t g_code[16] __attribute__((aligned(64)));
static volatile uint32_t g_version[2];

static uint32_t run_code(uint32_t hart)
{
    uint32_t v = 0u, wrong = 0u;

    (void)hart;
    for (uint32_t n = 1u; n <= VERSIONS; n++) {
        if (until(&g_version[0], n) == 0u) {
            return 0xBADu;
        }
        __asm__ volatile("fence.i");
        for (uint32_t i = 0u; i < AGAIN / 4u; i++) {
            v = try_call((uint32_t)&g_code[0]);
            wrong += (v != 100u + n) ? 1u : 0u;
        }
        __asm__ volatile("fence rw, rw");
        g_version[1] = n;
    }
    return wrong;
}

/* Entry 0, locked, so it binds machine mode: 64 bytes, read and write. And
 * not tried here: a pc refused once is remembered as one not to translate,
 * and hart 0's block would not be there to be found. */
static uint32_t refuse(uint32_t hart)
{
    (void)hart;
    csr_write("pmpaddr0", ((uint32_t)&g_code[0] >> 2) | 7u);
    csr_write("pmpcfg0", 0x9Bu);
    return csr_read("pmpcfg0");
}

static uint32_t try_it(uint32_t hart)
{
    (void)hart;
    return try_call((uint32_t)&g_code[0]);
}

static uint32_t allowed(uint32_t hart)
{
    uint32_t v = 0u;

    (void)hart;
    for (uint32_t i = 0u; i < AGAIN; i++) {
        v = try_call((uint32_t)&g_code[0]);
    }
    return v;
}

/*
 * One virtual address, another function on each hart. A page a hart is both
 * tables and the code: entry 0x100, the address' in the root, points back at
 * the page, whose entry 0 is then the leaf, and the code is in its half that
 * no walk looks at. A board has no room for three.
 */
#define VA 0x40000800u
static volatile uint32_t g_page[HARTS][1024] __attribute__((aligned(4096)));

/* To supervisor mode at VA, and back by the ECALL that ends it. */
static __attribute__((noinline)) uint32_t supervisor(void)
{
    register uint32_t a0 __asm__("a0") = VA;

    __asm__ volatile("la t1, 1f\n csrw mtvec, t1\n csrw mepc, a0\n"
                     "li t1, 0x1800\n csrc mstatus, t1\n"
                     "li t1, 0x0800\n csrs mstatus, t1\n mret\n"
                     ".balign 4\n"
                     "1: csrr t1, mcause\n li t2, 9\n beq t1, t2, 2f\n"
                     "li a0, 0xE0000000\n or a0, a0, t1\n"
                     "2:\n"
                     : "+r"(a0)::"t1", "t2", "memory");
    return a0;
}

static volatile uint32_t g_second[1024] __attribute__((aligned(4096)));
static uint32_t g_expect[HARTS];

/* Map this hart's own function, or with g_kind the one they all have. */
static uint32_t own_page(uint32_t hart)
{
    const uint32_t ppn = (uint32_t)&g_page[hart][0] >> 12;
    const uint32_t at = g_kind != 0u ? (uint32_t)&g_second[0] >> 12 : ppn;

    if (csr_read("satp") == 0u) {
        make(&g_page[hart][512], 700u + hart, ECALL);
    }
    g_page[hart][0] = (at << 10) | 0xCBu; /* D A X R V */
    g_page[hart][VA >> 22] = (ppn << 10) | 1u;
    g_expect[hart] = g_kind != 0u ? 777u : 700u + hart;
    if (csr_read("satp") == 0u) {
        csr_write("pmpaddr1", 0xFFFFFFFFu);
        csr_write("pmpcfg0", csr_read("pmpcfg0") | 0x1F00u);
        csr_write("satp", 0x80000000u | ppn);
        __asm__ volatile("fence.i");
    }
    __asm__ volatile("sfence.vma"); /* and no FENCE.I: the code is older */
    return 0u;
}

/* Hart 0's tables, for a hart beside it, and back to its own. */
static uint32_t share_page(uint32_t hart)
{
    csr_write("satp", 0x80000000u | ((uint32_t)&g_page[0][0] >> 12));
    __asm__ volatile("sfence.vma");
    g_expect[hart] = 700u;
    return 0u;
}

static uint32_t unshare_page(uint32_t hart)
{
    csr_write("satp", 0x80000000u | ((uint32_t)&g_page[hart][0] >> 12));
    __asm__ volatile("sfence.vma");
    g_expect[hart] = 700u + hart;
    return 0u;
}

static uint32_t run_page(uint32_t hart)
{
    uint32_t wrong = 0u;

    for (uint32_t i = 0u; i < AGAIN; i++) {
        wrong += (supervisor() != g_expect[hart]) ? 1u : 0u;
    }
    return wrong;
}

static void code(void)
{
    make(&g_code[0], 100u + VERSIONS, RET);
    make(&g_second[512], 777u, ECALL);
    __asm__ volatile("fence.i");
    for (uint32_t k = 1u; k < harts; k++) {
        uint32_t wrong = 0u;

        g_version[0] = 0u;
        g_version[1] = 0u;
        give(k, run_code);
        for (uint32_t n = 1u; n <= VERSIONS; n++) {
            make(&g_code[0], 100u + n, RET);
            __asm__ volatile("fence rw, rw\n fence.i");
            wrong += (allowed(0u) != 100u + n) ? 1u : 0u;
            g_version[0] = n;
            (void)until(&g_version[1], n);
        }
        check("code of its own writing", wrong, 0u);
        check("code another wrote", answer(k), 0u);
    }
    check("allowed", allowed(0u), 100u + VERSIONS);
    for (uint32_t k = 1u; k < harts; k++) {
        give(k, refuse);
        check("its own PMP", answer(k), 0x9Bu);
        check("which hart 0 has not", allowed(0u), 100u + VERSIONS);
        give(k, try_it);
        check("refused what another runs", answer(k), 0xE0000001u);
        check("and still allowed here", allowed(0u), 100u + VERSIONS);
    }
    /*
     * The tables first, on every hart, and nothing fenced after: a fence
     * empties the code cache, and with it what one would find of another's.
     */
    g_kind = 0u; /* each its own: what was asked before left it at another */
    all(own_page);
    check("another function a hart", g_expect[harts - 1u], 700u + harts - 1u);
    for (uint32_t turn = 0u; turn < 3u; turn++) {
        check("hart 0's page", run_page(0u), 0u);
        for (uint32_t k = 1u; k < harts; k++) {
            give(k, run_page);
            check("then another's", answer(k), 0u);
        }
    }
    all(run_page);
    for (uint32_t k = 1u; k < harts; k++) {
        check("and all at once", g_answer[k], 0u);
    }
    /* Another page there, with a fence on this hart alone. */
    for (uint32_t k = 1u; k < harts; k++) {
        g_kind = 1u;
        give(k, own_page);
        (void)answer(k);
        give(k, run_page);
        check("its new page", answer(k), 0u);
        g_kind = 0u;
        check("and hart 0's as it was", run_page(0u), 0u);
        give(k, own_page);
        (void)answer(k);
        give(k, run_page);
        check("the first again", answer(k), 0u);
    }
    /*
     * One table for two harts, and one entry of it changed: hart 0 fences,
     * and the other, which has not been asked to, may go on with what it
     * remembers. What it runs meanwhile is no answer for hart 0.
     */
    uint32_t old = 0u;

    for (uint32_t k = 1u; k < harts; k++) {
        give(k, share_page);
        (void)answer(k);
        give(k, run_page);
        check("a table of two", answer(k), 0u);
        g_kind = 1u;
        (void)own_page(0u);
        g_kind = 0u;
        give(k, run_page);
        old += answer(k) == 0u ? 1u : 0u;
        check("its fence is its own", run_page(0u), 0u);
        (void)own_page(0u);
        give(k, unshare_page);
        (void)answer(k);
        give(k, run_page);
        check("a table each again", answer(k), 0u);
    }
    put("harts that ran on in the old page: ");
    hex(old);
    put("\n");
}

/* One in a loop, and the others where nothing will wake them. */
static uint32_t for_ever(uint32_t hart)
{
    csr_write("mie", 0u);
    while (hart != 0u) {
        if (hart != 1u) {
            __asm__ volatile("wfi");
        }
    }
    return 0u;
}

int main(uint32_t a0)
{
    const uint32_t here = who(a0);
    uint32_t sp = here & 0x00FFFFFFu;

    for (harts = 1u; harts < HARTS; harts++) {
        give(harts, who);
        if (MSIP(harts) == 0u && g_done[harts] == 0u && until(&g_done[harts], 1u) == 0u) {
            break; /* no such hart: its msip takes nothing */
        }
        const uint32_t w = answer(harts);

        check("who it is", w >> 24, (harts << 4) | harts);
        check("a stack of its own", (w & 0x00FFFFFFu) + 2048u < sp, 1u);
        sp = w & 0x00FFFFFFu;
    }
    check("who the first is", here >> 24, 0u);

    interrupts();
    atomics();
    reservations();
    if (harts > 1u) {
        give(1u, litmus);
        g_late = litmus(0u);
        check("they met", g_late + answer(1u), 0u);
        check("neither saw the other", g_neither, 0u);
    }
    code();
    for (uint32_t k = 1u; k < harts; k++) {
        give(k, for_ever);
    }

    put("RV-SMP-END harts=");
    hex(harts);
    put(" checks=");
    hex(checks);
    put(" fails=");
    hex(fails);
    put("\n");
    return fails != 0u ? 1 : 0;
}
