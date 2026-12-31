/* SPDX-License-Identifier: Apache-2.0 */
/*
 * mp.c - two cores: what the RP2350's say to each other.
 *
 * The first core starts the second as any program for the part does, by the
 * boot ROM's six words, and from then on tells it what to do one thing at a
 * time and waits for it: so a line says what happens when the other core's
 * store comes between an LDREX and its STREX, and not what happened that
 * day. Printed as sys.c prints, a line a question; run.py --suite mp.
 *
 * In the Secure state (run.py's DIFF_SECURE), which is the boot ROM's.
 */
#include "diff.h"

#define REG(a) (*(volatile uint32_t *)(a))
#define REG8(a) (*(volatile uint8_t *)(a))
#define REG16(a) (*(volatile uint16_t *)(a))

#define SIO 0xD0000000u
#define CPUID (SIO + 0x000u)
#define FIFO_ST (SIO + 0x050u)
#define FIFO_WR (SIO + 0x054u)
#define FIFO_RD (SIO + 0x058u)
#define SPIN_ST (SIO + 0x05Cu)
#define SPIN(n) (SIO + 0x100u + 4u * (n))
#define BELL_OUT_SET (SIO + 0x180u)
#define BELL_OUT_CLR (SIO + 0x184u)
#define BELL_IN_SET (SIO + 0x188u)
#define BELL_IN_CLR (SIO + 0x18Cu)
#define NS 0x20000u

#define PSM_FRCE_OFF 0x40018004u /* the part's alone */
#define PROC1 (1u << 24)

#define ACTLR 0xE000E008u
#define EXTEXCLALL (1u << 29)
#define ICSR 0xE000ED04u
#define VTOR 0xE000ED08u
#define ISER 0xE000E100u
#define ICER 0xE000E180u
#define ISPR 0xE000E200u
#define ICPR 0xE000E280u

static void out_x(uint32_t v)
{
    for (int i = 28; i >= 0; i -= 4) {
        diff_putc("0123456789abcdef"[(v >> i) & 0xFu]);
    }
}

static void out_s(const char *s)
{
    while (*s != '\0') {
        diff_putc(*s++);
    }
}

static uint32_t g_v[32];
static uint32_t g_n;

static void say(uint32_t v)
{
    if (g_n < 32u) {
        g_v[g_n++] = v;
    }
}

static void end(const char *name)
{
    out_s("t ");
    out_s(name);
    for (uint32_t i = 0u; i < g_n; i++) {
        diff_putc(' ');
        out_x(g_v[i]);
    }
    diff_putc('\n');
    g_n = 0u;
}

static void dsb(void)
{
    __asm__ volatile("dsb\n\tisb" ::: "memory");
}

/* ------------------------------------------------------------------ */
/* The other core                                                      */
/* ------------------------------------------------------------------ */

/* A granule each, and away from what the questions are about. */
static struct {
    volatile uint32_t n __attribute__((aligned(64)));
    volatile uint32_t done __attribute__((aligned(64)));
    void (*volatile fn)(void) __attribute__((aligned(64)));
    volatile uint32_t arg[8] __attribute__((aligned(64)));
    volatile uint32_t got[32] __attribute__((aligned(64)));
    volatile uint32_t gots;
} g_two;

static uint32_t g_stack1[256] __attribute__((aligned(8)));
static uint32_t g_table[16 + 32] __attribute__((aligned(256)));
static uint32_t g_table1[16 + 32] __attribute__((aligned(256)));

/* On core 1, and waited for. */
static void on1(void (*fn)(void))
{
    g_two.fn = fn;
    __asm__ volatile("dmb" ::: "memory");
    g_two.n = g_two.n + 1u;
    while (g_two.done != g_two.n) {
    }
    __asm__ volatile("dmb" ::: "memory");
}

static void got(uint32_t v)
{
    if (g_two.gots < 32u) {
        g_two.got[g_two.gots] = v;
        g_two.gots = g_two.gots + 1u;
    }
}

/* What core 1 has said since, behind what this one has. */
static void hear(void)
{
    for (uint32_t i = 0u; i < g_two.gots; i++) {
        say(g_two.got[i]);
    }
    g_two.gots = 0u;
}

static void loop1(void)
{
    uint32_t seen = 0u;

    for (;;) {
        while (g_two.n == seen) {
        }
        __asm__ volatile("dmb" ::: "memory");
        g_two.fn();
        __asm__ volatile("dmb" ::: "memory");
        seen++;
        g_two.done = seen;
    }
}

static void fault1(void)
{
    uint32_t ipsr;

    __asm__ volatile("mrs %0, ipsr" : "=r"(ipsr));
    g_two.got[31] = 0xFA170000u | ipsr;
    for (;;) {
    }
}

/* ------------------------------------------------------------------ */
/* The boot ROM                                                        */
/* ------------------------------------------------------------------ */

/* A word to it, and what it says back: 0xA05E for nothing in a while. */
static uint32_t rom_says(uint32_t v)
{
    while ((REG(FIFO_ST) & 2u) == 0u) {
    }
    REG(FIFO_WR) = v;
    __asm__ volatile("sev");
    for (uint32_t i = 0u; i < 200000u; i++) {
        if ((REG(FIFO_ST) & 1u) != 0u) {
            return REG(FIFO_RD);
        }
    }
    return 0xA05Eu;
}

static void rom_drain(void)
{
    while ((REG(FIFO_ST) & 1u) != 0u) {
        (void)REG(FIFO_RD);
    }
}

#define MRS(name)                                            \
    __extension__({                                          \
        uint32_t v_;                                         \
        __asm__ volatile("mrs %0, " #name : "=r"(v_));       \
        v_;                                                  \
    })

/* Core 1's first lines: what the ROM left it with. */
static void __attribute__((used)) first1(uint32_t sp, uint32_t lr)
{
    (void)lr;
    got(sp - (uint32_t)&g_stack1[0]);
    got(REG(CPUID));
    got(REG(VTOR) == (uint32_t)&g_table1[0]);
    got(MRS(control));
    got(MRS(ipsr));
    got(MRS(primask));
    got(MRS(faultmask));
    got(MRS(basepri));
    got(REG(ACTLR));
    got(REG(0xE000E010u)); /* SYST_CSR */
    got(REG(0xE000ED14u)); /* CCR      */
    got(REG(0xE000ED24u)); /* SHCSR    */
    got(REG(0xE000ED94u)); /* MPU_CTRL */
    got(REG(0xE000EF34u) & 0xC0000000u); /* FPCCR's two */
    got(REG(FIFO_ST));
    loop1();
}

static void __attribute__((naked, used)) entry1(void)
{
    __asm__ volatile("mov r0, sp\n\tmov r1, lr\n\tb first1");
}

static void t_rom(void)
{
    static const uint32_t k_wrong[][4] = {
        {7u, 0u, 0u, 1u},          /* not a nought to begin with */
        {0u, 5u, 0u, 1u},          /* the second is wrong        */
        {0u, 0u, 2u, 3u},          /* the third                  */
        {0u, 1u, 0u, 0u},          /* a one too early            */
        {0u, 0u, 0u, 1u},          /* a nought too many          */
        {1u, 1u, 1u, 0u},
    };

#ifdef DIFF_SECURE
    /* The probe started this in the boot ROM's place, which leaves core 1
     * waiting for what core 0's half of it gives both: the redundancy
     * coprocessor's salt. Then out of reset again, and it says a nought. */
    REG(0xE000ED88u) |= 3u << 14;
    dsb();
    __asm__ volatile("mcrr p7, #8, %0, %0, c0\n\t"
                     "mcrr p7, #8, %0, %0, c1\n\tsev" ::"r"(0x5A17u));
    REG(PSM_FRCE_OFF + 0x2000u) = PROC1;
    while ((REG(PSM_FRCE_OFF) & PROC1) == 0u) {
    }
    REG(PSM_FRCE_OFF + 0x3000u) = PROC1;
#endif
    while ((REG(FIFO_ST) & 1u) == 0u) {
    }
    say(REG(FIFO_RD));
    say(REG(CPUID));
    say(REG(FIFO_ST));
    end("rom-before");
    for (uint32_t i = 0u; i < sizeof(k_wrong) / sizeof(k_wrong[0]); i++) {
        for (uint32_t k = 0u; k < 4u; k++) {
            say(rom_says(k_wrong[i][k]));
        }
        /* And back to its beginning, which a nought is anywhere. */
        say(rom_says(0u));
        rom_drain();
        end("rom-wrong");
    }
}

/*
 * What the last run left in the Non-secure block, for this core: a reset by
 * the probe does not empty the FIFOs, and a word in one is an interrupt
 * pending in every answer after it.
 */
static void empty_ns(void)
{
    while ((REG(FIFO_ST + NS) & 1u) != 0u) {
        (void)REG(FIFO_RD + NS);
    }
    REG(FIFO_ST + NS) = 0u;
    REG(BELL_IN_CLR + NS) = 0xFFu;
    dsb();
}

static void t_launch(void)
{
    const uint32_t w[6] = {0u, 0u, 1u, (uint32_t)&g_table1[0],
                           (uint32_t)&g_stack1[256], (uint32_t)&entry1};
    uint32_t tries = 0u;

    for (uint32_t i = 0u; i < 16u; i++) {
        g_table1[i] = (uint32_t)&fault1;
    }
    dsb();
    for (uint32_t i = 0u; i < 6u && tries < 100u;) {
        uint32_t a;

        if (w[i] == 0u) {
            rom_drain();
        }
        a = rom_says(w[i]);
        i = (a == w[i]) ? i + 1u : 0u;
        tries++;
    }
    say(tries);
    end("launch");
    on1(dsb);
    hear();
    end("launch-state");
    on1(empty_ns);
    empty_ns();
}

/* ------------------------------------------------------------------ */
/* ACTLR, the FIFO, the locks and the bells                            */
/* ------------------------------------------------------------------ */

static void t_actlr(void)
{
    const uint32_t was = REG(ACTLR);

    say(was);
    REG(ACTLR) = 0xFFFFFFFFu;
    dsb();
    say(REG(ACTLR));
    REG(ACTLR) = 0u;
    dsb();
    say(REG(ACTLR));
    REG(ACTLR) = EXTEXCLALL;
    dsb();
    say(REG(ACTLR));
    say(REG(ACTLR + NS));
    REG(ACTLR + NS) = 0xFFFFFFFFu;
    dsb();
    say(REG(ACTLR + NS));
    say(REG(ACTLR));
    REG(ACTLR + NS) = 0u;
    REG(ACTLR) = EXTEXCLALL;
    dsb();
    end("actlr");
}

static void st1(void)
{
    got(REG(FIFO_ST));
}

static void rd1(void)
{
    got(REG(FIFO_RD));
    got(REG(FIFO_ST));
}

static void clear1(void)
{
    REG(FIFO_ST) = g_two.arg[0];
    got(REG(FIFO_ST));
}

static void wr1(void)
{
    REG(FIFO_WR) = g_two.arg[0];
    got(REG(FIFO_ST));
}

static void t_fifo(void)
{
    for (uint32_t i = 0u; i < 6u; i++) {
        REG(FIFO_WR) = 0x100u + i;
        say(REG(FIFO_ST));
        on1(st1);
        hear();
    }
    end("fifo-fill");
    for (uint32_t i = 0u; i < 6u; i++) {
        on1(rd1);
        hear();
        say(REG(FIFO_ST));
    }
    end("fifo-empty");
    REG(FIFO_ST) = 0u;
    say(REG(FIFO_ST));
    REG(FIFO_ST) = 8u;
    say(REG(FIFO_ST));
    REG(FIFO_ST) = 4u;
    say(REG(FIFO_ST));
    g_two.arg[0] = 4u;
    on1(clear1);
    g_two.arg[0] = 0u;
    on1(clear1);
    g_two.arg[0] = 8u;
    on1(clear1);
    hear();
    end("fifo-flags");

    REG8(FIFO_WR) = 0xA5u;
    REG16(FIFO_WR) = 0x1234u;
    REG8(FIFO_WR + 1u) = 0x5Au;
    REG16(FIFO_WR + 2u) = 0xBEEFu;
    for (uint32_t i = 0u; i < 4u; i++) {
        on1(rd1);
    }
    hear();
    end("fifo-narrow");

    /* Read by the byte: does each take a word? */
    g_two.arg[0] = 0x44332211u;
    on1(wr1);
    g_two.arg[0] = 0x88776655u;
    on1(wr1);
    hear();
    say(REG8(FIFO_RD));
    say(REG(FIFO_ST));
    say(REG8(FIFO_RD + 3u));
    say(REG(FIFO_ST));
    end("fifo-by-the-byte");

    /* What is read only, written; and what is written only, read. */
    REG(FIFO_RD) = 1u;
    REG(CPUID) = 5u;
    REG(SPIN_ST) = 0xFFFFFFFFu;
    say(REG(FIFO_ST));
    say(REG(FIFO_WR));
    say(REG(CPUID));
    on1(st1);
    hear();
    end("sio-wrong-way");
}

static void claim1(void)
{
    got(REG(SPIN(g_two.arg[0])));
}

static void give1(void)
{
    REG(SPIN(g_two.arg[0])) = 0u;
}

static void t_spin(void)
{
    say(REG(SPIN_ST));
    say(REG(SPIN(9)));
    say(REG(SPIN(9)));
    say(REG(SPIN_ST));
    g_two.arg[0] = 9u;
    on1(claim1);
    hear();
    on1(give1); /* by who has not got it */
    say(REG(SPIN_ST));
    on1(claim1);
    hear();
    say(REG(SPIN(9)));
    REG(SPIN(9)) = 1u;
    say(REG(SPIN(31)));
    say(REG(SPIN_ST));
    REG(SPIN(31)) = 1u;
    say(REG(SPIN_ST));
    end("spinlock");

    /* By the byte, a lock past the first eight. */
    say(REG8(SPIN(10)));
    say(REG(SPIN_ST));
    REG(SPIN(10)) = 0u;
    say(REG8(SPIN(10) + 1u));
    say(REG(SPIN_ST));
    REG8(SPIN(10) + 1u) = 0u;
    say(REG(SPIN_ST));
    end("spinlock-narrow");

    /* E2: the bells' writes and the locks 128 bytes below them. */
    for (uint32_t n = 0u; n < 6u; n++) {
        (void)REG(SPIN(n));
    }
    say(REG(SPIN_ST));
    REG(BELL_OUT_CLR) = 0u;
    say(REG(SPIN_ST));
    REG(BELL_IN_CLR) = 0u;
    say(REG(SPIN_ST));
    REG(BELL_OUT_SET) = 0u;
    say(REG(SPIN_ST));
    (void)REG(BELL_IN_SET);
    say(REG(SPIN_ST));
    for (uint32_t n = 0u; n < 6u; n++) {
        REG(SPIN(n)) = 0u;
    }
    say(REG(SPIN_ST));
    end("spinlock-e2");

    (void)REG(SPIN(12));
    say(REG(SPIN_ST));
    say(REG(SPIN_ST + NS));
    say(REG(SPIN(12) + NS));
    say(REG(SPIN(13) + NS));
    REG(SPIN(12)) = 0u;
    say(REG(SPIN_ST));
    say(REG(SPIN_ST + NS));
    REG(SPIN(12) + NS) = 0u;
    REG(SPIN(13) + NS) = 0u;
    end("spinlock-ns");
}

static void bells(void)
{
    for (uint32_t i = 0u; i < 4u; i++) {
        say(REG(BELL_OUT_SET + 4u * i));
    }
}

static void bells1(void)
{
    for (uint32_t i = 0u; i < 4u; i++) {
        got(REG(BELL_OUT_SET + 4u * i));
    }
}

static void t_bell(void)
{
    bells();
    REG(BELL_OUT_SET) = 0xFFFFFFFFu;
    bells();
    on1(bells1);
    hear();
    end("bell-out");
    REG(BELL_OUT_CLR) = 0x0Fu;
    REG(BELL_IN_SET) = 0x81u;
    bells();
    on1(bells1);
    hear();
    REG(BELL_IN_CLR) = 0x01u;
    say(REG(BELL_IN_SET));
    REG(BELL_IN_CLR) = 0xFFu;
    REG(BELL_OUT_CLR) = 0xFFu;
    bells();
    end("bell-in");
}

/* ------------------------------------------------------------------ */
/* Their interrupts                                                    */
/* ------------------------------------------------------------------ */

static volatile uint32_t g_took[8];
static volatile uint32_t g_tooks;

static void irq(void)
{
    const uint32_t n = MRS(ipsr);

    if (g_tooks < 8u) {
        g_took[g_tooks] = n;
        g_tooks = g_tooks + 1u;
    }
    if (n == 16u + 25u && g_tooks >= g_two.arg[1]) {
        rom_drain(); /* only so late: it comes again while a word is there */
        REG(FIFO_ST) = 0xFFu;
    }
    if (n == 16u + 26u) {
        REG(BELL_IN_CLR) = 0xFFu;
    }
    dsb();
}

static uint32_t pends(void)
{
    dsb();
    return REG(ISPR) & 0x1E000000u;
}

static void pends1(void)
{
    got(pends());
}

static void unpend1(void)
{
    REG(ICPR) = 0x1E000000u;
    got(pends());
}

static void ring1(void)
{
    REG(BELL_OUT_SET) = 2u;
}

static void t_irq(void)
{
    const uint32_t was = REG(VTOR);

    REG(ICER) = 0x1E000000u;
    REG(ICPR) = 0x1E000000u;
    on1(unpend1);
    hear();
    say(pends());
    REG(FIFO_WR) = 1u;
    on1(pends1);
    on1(unpend1); /* and the word is still there */
    on1(rd1);
    on1(pends1);
    on1(unpend1);
    hear();
    say(pends());
    end("irq-fifo");

    REG(BELL_OUT_SET) = 1u;
    on1(pends1);
    on1(unpend1);
    REG(BELL_OUT_CLR) = 1u;
    on1(pends1);
    on1(unpend1);
    hear();
    REG(FIFO_WR + NS) = 1u;
    REG(BELL_OUT_SET + NS) = 1u;
    on1(pends1);
    hear();
    say(REG(FIFO_ST + NS));
    say(REG(BELL_OUT_SET + NS));
    REG(BELL_OUT_CLR + NS) = 1u;
    end("irq-bell");

    for (uint32_t i = 0u; i < 48u; i++) {
        g_table[i] = (uint32_t)&irq;
    }
    REG(VTOR) = (uint32_t)&g_table[0];
    dsb();
    g_tooks = 0u;
    g_two.arg[0] = 0xAAu;
    g_two.arg[1] = 3u;
    on1(wr1);
    on1(ring1);
    hear();
    say(pends());
    REG(ISER) = 0x06000000u;
    dsb();
    REG(ICER) = 0x06000000u;
    dsb();
    say(g_tooks);
    for (uint32_t i = 0u; i < g_tooks; i++) {
        say(g_took[i]);
    }
    say(pends());
    say(REG(FIFO_ST));
    REG(VTOR) = was;
    dsb();
    end("irq-taken");
}

/* ------------------------------------------------------------------ */
/* The exclusives                                                      */
/* ------------------------------------------------------------------ */

static volatile uint32_t g_mem[16] __attribute__((aligned(64)));

#define LOADS(name, insn, type)                                            \
    static uint32_t name(volatile void *p)                                 \
    {                                                                      \
        uint32_t v;                                                        \
        __asm__ volatile(insn " %0, [%1]" : "=r"(v) : "r"(p) : "memory");  \
        return v;                                                          \
    }
#define STORES(name, insn)                                                 \
    static uint32_t name(volatile void *p, uint32_t v)                     \
    {                                                                      \
        uint32_t no;                                                       \
        __asm__ volatile(insn " %0, %2, [%1]"                              \
                         : "=&r"(no) : "r"(p), "r"(v) : "memory");         \
        return no;                                                         \
    }
LOADS(ldrex, "ldrex", uint32_t)
LOADS(ldrexb, "ldrexb", uint8_t)
LOADS(ldrexh, "ldrexh", uint16_t)
LOADS(ldaex, "ldaex", uint32_t)
STORES(strex, "strex")
STORES(strexb, "strexb")
STORES(strexh, "strexh")
STORES(stlex, "stlex")

static void clrex(void)
{
    __asm__ volatile("clrex" ::: "memory");
}

/* On core 1: arg[2] the address, arg[3] the value. */
static void str1(void)
{
    REG(g_two.arg[2]) = g_two.arg[3];
}

static void strb1(void)
{
    REG8(g_two.arg[2]) = (uint8_t)g_two.arg[3];
}

static void ldr1(void)
{
    got(REG(g_two.arg[2]));
}

static void ldrex1(void)
{
    got(ldrex((volatile void *)g_two.arg[2]));
}

static void strex1(void)
{
    got(strex((volatile void *)g_two.arg[2], g_two.arg[3]));
}

static void clrex1(void)
{
    clrex();
}

static void at1(void (*fn)(void), volatile void *p, uint32_t v)
{
    g_two.arg[2] = (uint32_t)p;
    g_two.arg[3] = v;
    on1(fn);
}

static void fresh(void)
{
    clrex();
    on1(clrex1);
    for (uint32_t i = 0u; i < 16u; i++) {
        g_mem[i] = 0x1000u + i;
    }
    dsb();
}

static void unprivileged(int on);

/* The whole table, for the two values of the bit that decides. */
static void excl(const char *const *name)
{
    volatile uint32_t *const m = g_mem;

    /* One core by itself. */
    fresh();
    say(ldrex(m));
    say(strex(m, 1u));
    say(strex(m, 2u));
    say(m[0]);
    say(ldrex(m));
    clrex();
    say(strex(m, 3u));
    say(ldrex(m));
    m[0] = 4u;
    say(strex(m, 5u));
    say(m[0]);
    end(*name++);

    /* The other's store between, near and far. */
    for (uint32_t i = 0u; i < 9u; i++) {
        static const struct {
            uint8_t at;
            uint8_t bytes;
        } k[9] = {{16, 4}, {20, 4}, {28, 4}, {32, 4}, {12, 4},
                  {31, 1}, {32, 1}, {15, 1}, {13, 4}};

        fresh();
        (void)ldrex(&m[4]);
        at1(k[i].bytes == 1u ? strb1 : str1, (volatile uint8_t *)m + k[i].at,
            m[4]);
        say(strex(&m[4], 0xAu));
        say(m[4]);
    }
    end(*name++);

    /* The word it held, again; and the other only reads. */
    fresh();
    (void)ldrex(m);
    at1(str1, m, 0x1000u);
    say(strex(m, 1u));
    say(m[0]);
    fresh();
    (void)ldrex(m);
    at1(ldr1, m, 0u);
    say(strex(m, 1u));
    say(m[0]);
    hear();
    end(*name++);

    /* Both hold it: the first to store has it. */
    fresh();
    (void)ldrex(m);
    at1(ldrex1, m, 0u);
    say(strex(m, 1u));
    at1(strex1, m, 2u);
    hear();
    say(m[0]);
    fresh();
    (void)ldrex(m);
    at1(ldrex1, m, 0u);
    at1(strex1, m, 2u);
    hear();
    say(strex(m, 1u));
    say(m[0]);
    end(*name++);

    /* One of the other's that fails takes nothing away. */
    fresh();
    (void)ldrex(m);
    at1(strex1, m, 2u);
    say(strex(m, 1u));
    fresh();
    at1(ldrex1, m, 0u);
    (void)ldrex(m);
    m[0] = 7u;
    (void)ldrex(m);
    at1(strex1, m, 2u);
    say(strex(m, 1u));
    say(m[0]);
    fresh();
    (void)ldrex(m);
    at1(ldrex1, &m[8], 0u);
    at1(strex1, &m[8], 2u);
    say(strex(m, 1u));
    say(m[0]);
    say(m[8]);
    hear();
    end(*name++);

    /* Somewhere else than it was read, and a second reservation. */
    fresh();
    (void)ldrex(m);
    say(strex(&m[1], 1u));
    say(m[1]);
    (void)ldrex(m);
    say(strex(&m[4], 1u));
    say(m[4]);
    say(strex(m, 1u));
    (void)ldrex(m);
    (void)ldrex(&m[8]);
    say(strex(m, 3u));
    say(m[0]);
    (void)ldrex(m);
    (void)ldrex(&m[8]);
    say(strex(&m[8], 3u));
    say(m[8]);
    end(*name++);

    /* Of another size. */
    fresh();
    (void)ldrexb(m);
    say(strex(m, 1u));
    (void)ldrex(m);
    say(strexb(m, 2u));
    (void)ldrexh(m);
    say(strexb(m, 3u));
    (void)ldrexh(m);
    say(strexh(m, 4u));
    (void)ldrexb((volatile uint8_t *)m + 5u);
    say(strexb((volatile uint8_t *)m + 5u, 6u));
    (void)ldrexb((volatile uint8_t *)m + 5u);
    say(strexb((volatile uint8_t *)m + 6u, 7u));
    (void)ldaex(m);
    say(stlex(m, 8u));
    (void)ldaex(m);
    at1(str1, m, 9u);
    say(stlex(m, 10u));
    (void)ldrex(m);
    say(stlex(m, 11u));
    say(m[0]);
    say(m[1]);
    end(*name++);

    /* An exception between, and the other privilege. */
    fresh();
    (void)ldrex(m);
    __asm__ volatile("svc #0" ::: "memory");
    say(strex(m, 1u));
    (void)ldrex(m);
    unprivileged(1);
    say(strex(m, 2u));
    (void)ldrex(m);
    say(strex(m, 3u));
    (void)ldrex(m);
    unprivileged(0);
    say(strex(m, 4u));
    say(m[0]);
    end(*name++);
}

static void unprivileged(int on)
{
    if (on) {
        __asm__ volatile("msr control, %0\n\tisb" ::"r"(MRS(control) | 1u)
                         : "memory");
    } else {
        __asm__ volatile("svc #1" ::: "memory");
    }
}

static void priv_back(void)
{
    __asm__ volatile("msr control, %0\n\tisb" ::"r"(MRS(control) & ~1u)
                     : "memory");
}

static void ext1(void)
{
    REG(ACTLR) = g_two.arg[0];
    dsb();
}

/* ACTLR of the one core and of the other. */
static void actlr(uint32_t c0, uint32_t c1)
{
    g_two.arg[0] = c1;
    on1(ext1);
    REG(ACTLR) = c0;
    dsb();
}

static void region(uint32_t n, uint32_t from, uint32_t to, uint32_t sh)
{
    REG(0xE000ED98u) = n;
    REG(0xE000ED9Cu) = from | (sh << 3) | (1u << 1);
    REG(0xE000EDA0u) = ((to - 1u) & ~31u) | 1u;
}

static void t_excl(void)
{
    static const char *const k_all[] = {
        "excl-alone", "excl-near",   "excl-same", "excl-both",
        "excl-fails", "excl-other",  "excl-size", "excl-between"};
    static const char *const k_own[] = {
        "excl-own-alone", "excl-own-near",  "excl-own-same", "excl-own-both",
        "excl-own-fails", "excl-own-other", "excl-own-size", "excl-own-between"};
    static const char *const k_mpu[] = {
        "excl-mpu-alone", "excl-mpu-near",  "excl-mpu-same", "excl-mpu-both",
        "excl-mpu-fails", "excl-mpu-other", "excl-mpu-size", "excl-mpu-between"};
    static const char *const k_out[] = {
        "excl-out-alone", "excl-out-near",  "excl-out-same", "excl-out-both",
        "excl-out-fails", "excl-out-other", "excl-out-size", "excl-out-between"};
    const uint32_t at = (uint32_t)g_mem;
    const uint32_t was = REG(VTOR);

    for (uint32_t i = 0u; i < 48u; i++) {
        g_table[i] = (uint32_t)&priv_back;
    }
    REG(VTOR) = (uint32_t)&g_table[0];
    dsb();
    actlr(EXTEXCLALL, EXTEXCLALL);
    excl(k_all);
    actlr(0u, 0u);
    excl(k_own);
    /* Neither bit, and an MPU that calls the words shareable: this core's. */
    actlr(0u, EXTEXCLALL);
    REG(0xE000EDC0u) = 0x44u; /* MAIR0: normal, not cached */
    region(0u, 0u, at, 0u);
    region(1u, at, at + 64u, 3u); /* inner */
    region(2u, at + 64u, 0x30000000u, 0u);
    REG(0xE000ED94u) = 5u;
    dsb();
    excl(k_mpu);
    region(1u, at, at + 64u, 2u); /* outer */
    dsb();
    excl(k_out);
    REG(0xE000ED94u) = 0u;
    REG(VTOR) = was;
    dsb();
}

/* ------------------------------------------------------------------ */
/* Events, and the locks themselves                                    */
/* ------------------------------------------------------------------ */

static void sev1(void)
{
    __asm__ volatile("sev");
}

static void add(uint32_t n)
{
    while (n-- != 0u) {
        do {
        } while (strex(&g_mem[2], ldrex(&g_mem[2]) + 1u) != 0u);
    }
}

static void add1(void)
{
    add(20000u);
}

static void swap_locks(uint32_t n)
{
    while (n-- != 0u) {
        while (REG(SPIN(20)) == 0u) {
        }
        g_mem[5] = g_mem[5] + 1u;
        __asm__ volatile("dmb" ::: "memory");
        REG(SPIN(20)) = 0u;
    }
}

static void locks1(void)
{
    swap_locks(20000u);
}

/* Started, and not waited for: both at once. */
static void both(void (*fn1)(void), void (*fn0)(uint32_t))
{
    g_two.fn = fn1;
    __asm__ volatile("dmb" ::: "memory");
    g_two.n = g_two.n + 1u;
    fn0(20000u);
    while (g_two.done != g_two.n) {
    }
}

static void t_together(void)
{
    __asm__ volatile("sev\n\twfe"); /* its own */
    on1(sev1);
    __asm__ volatile("wfe"); /* and the other's */
    say(1u);
    end("event");
    fresh();
    actlr(EXTEXCLALL, EXTEXCLALL);
    g_mem[2] = 0u;
    g_mem[5] = 0u;
    both(add1, add);
    say(g_mem[2]);
    both(locks1, swap_locks);
    say(g_mem[5]);
    end("together");
}

int main(void)
{
    out_s("SYS-BEGIN\n");
    t_rom();
    t_launch();
    t_actlr();
    t_fifo();
    t_spin();
    t_bell();
    t_irq();
    t_excl();
    t_together();
    out_s("DIFF-END\n");
    diff_stop();
}
