/* SPDX-License-Identifier: Apache-2.0 */
/*
 * hyper.c - a hypervisor and two guests: G4MH's virtualization as a program
 * uses it, where the unit tests ask it one rule at a time.
 *
 * Both guests are the same function, work(), in the guest's supervisor mode:
 * a checksum of its own, in 64 rounds, and in some of them a thing that the
 * mode is for. It gives up the processor (HVTRAP 1); asks for an interrupt to
 * the other guest (HVTRAP 2), which the host raises, and which comes back as a
 * background interrupt since that guest is not running; stores where its own
 * MPU entries refuse, which it handles itself; stores into the other's memory,
 * and into an interrupt's register that is not its own. The first of these two
 * the host's entries refuse and the host handles, the second the controller
 * ignores.
 *
 * The host changes guests as the manual has it: the general registers and the
 * return's by hand, the guest's system registers by STM.GSR and LDM.GSR and its
 * MPU entries by STM.MP and LDM.MP (hyper.handlers.asm). A register that is not
 * changed, or a mode that is not left, shows in the checksums, which have to be
 * those of the same function run by the host alone, before there was a guest.
 *
 * What each guest ran is counted by the performance counters, one a guest, and
 * printed: nothing here depends on a clock, so it is the same on every backend
 * and on every machine.
 *
 * Built by CC-RH (scripts/g4mh-build-guest.sh, which links the .handlers.asm);
 * the .bin beside this is the committed build.
 */

#define UART_THR (*(volatile unsigned char *)0x10000000u)
#define R16(a) (*(volatile unsigned short *)(a))
#define R32(a) (*(volatile unsigned *)(a))

/* INTC1: a channel a guest, taken by its priority. */
#define EIC(n) R16(0xFFFC0000u + 2u * (n))
#define EIBD(n) R32(0xFFFC0100u + 4u * (n))
#define EIBG R32(0xFFFC0280u)
#define FIRST_CH 8u
#define EIC_EIRF 0x1000u
#define EIC_EIMK 0x0080u
#define PRIORITY 3u /* slot 130H of a guest's table */

#define ROUNDS 64u
#define GUESTS 2u
#define MARK 0x5AFE5AFEu

/* What a guest has to itself. The assembly knows the first words. */
struct area {
    unsigned interrupts; /* +0:  its handler's */
    unsigned refused;    /* +4:  its own entries', its handler's */
    unsigned feic;       /* +8 */
    unsigned id;
    unsigned *other;
    unsigned sum;
    unsigned guard; /* its own entries refuse a store here */
    unsigned mark;  /* and the host's refuse the other's here */
    unsigned stack[128];
};

/* What the host keeps of one that is not running. */
struct context {
    unsigned r[32];
    unsigned pc;     /* +128 */
    unsigned pswh;   /* +132 */
    unsigned mp[12]; /* +136: entries 0 to 3 */
    unsigned gsr[36]; /* +184 */
};

static struct area g_area[GUESTS];
static struct context g_guest[GUESTS];
struct context *g_running;
static unsigned g_asked[GUESTS]; /* interrupts, of the host for it */
static unsigned g_done[GUESTS];
static unsigned g_yields, g_background, g_stopped, g_checks, g_failures;
static unsigned g_mdp_feic, g_mdp_mea;

extern void hyper_vectors(void);  /* the host's table */
extern void guest_vectors(void);  /* the guests' */
extern void hyper_enter(struct context *c); /* and does not come back */
extern void refused_store(volatile unsigned *at, unsigned v);
extern void hyper_save(struct context *c); /* STM.GSR and STM.MP */

/* clang-format off */
#pragma inline_asm halt_
static void halt_(void)
{
    halt
}
#pragma inline_asm yield
static void yield(void)
{
    hvtrap 1
}
#pragma inline_asm ask
static void ask(void)
{
    hvtrap 2
}
#pragma inline_asm finish
static void finish(void)
{
    hvtrap 0
}
/* clang-format on */

static void puts_(const char *s)
{
    while (*s != '\0') {
        UART_THR = (unsigned char)*s++;
    }
}

static void dec_(unsigned v)
{
    char b[12];
    int i = 11;

    b[i] = '\0';
    do {
        b[--i] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0u);
    puts_(&b[i]);
}

static void hex_(unsigned v)
{
    int i;

    for (i = 28; i >= 0; i -= 4) {
        UART_THR = (unsigned char)"0123456789abcdef"[(v >> i) & 15u];
    }
}

static void check(const char *what, unsigned got, unsigned want)
{
    g_checks++;
    if (got != want) {
        g_failures++;
        puts_("FAIL ");
        puts_(what);
        puts_(" got ");
        hex_(got);
        puts_(" want ");
        hex_(want);
        puts_("\n");
    }
}

/* What an area gives: E, RG and WG, and the two modes' R and X or R and W. */
#define CODE 0xC0ADu
#define DATA 0xC09Bu

static void entry(unsigned n, unsigned first, unsigned last, unsigned at)
{
    __ldsr_rh(16, 5, n);
    __ldsr_rh(20, 5, first);
    __ldsr_rh(21, 5, last);
    __ldsr_rh(22, 5, at);
}

/* ------------------------------------------------------------------ */
/* The guest                                                           */
/* ------------------------------------------------------------------ */

/* The part that both the host and a guest can run. */
static unsigned round_(unsigned sum, unsigned id, unsigned round)
{
    unsigned k;

    for (k = 0u; k < 200u; k++) {
        sum = ((sum << 5) | (sum >> 27)) ^ (sum * 0x9E3779B1u + id + k);
        sum += round;
    }
    return sum;
}

static void work(struct area *a)
{
    const unsigned other_ch = FIRST_CH + (a->id ^ 1u);
    unsigned round;
    unsigned sum = a->id;

    /* Entries of its own: the code, and all else but one word; then on. */
    entry(0u, 0x80000000u, 0x8000FFFCu, CODE);
    entry(1u, 0u, (unsigned)&a->guard - 4u, DATA);
    entry(2u, (unsigned)&a->guard + 4u, 0xFFFFFFFCu, DATA);
    __ldsr_rh(0, 5, 3u);
    __EI();
    for (round = 0u; round < ROUNDS; round++) {
        sum = round_(sum, a->id, round);
        switch ((round + a->id) % 8u) {
        case 1:
        case 6:
            yield();
            break;
        case 3:
            ask();
            break;
        case 4:
            refused_store(&a->guard, round);
            break;
        case 5:
            refused_store(a->other, round);
            break;
        case 7:
            EIC(other_ch) = EIC_EIRF | PRIORITY;
            break;
        default:
            break;
        }
    }
    a->sum = sum;
    finish();
}

/* ------------------------------------------------------------------ */
/* The host                                                            */
/* ------------------------------------------------------------------ */

static void report(void)
{
    unsigned g;

    for (g = 0u; g < GUESTS; g++) {
        const struct area *const a = &g_area[g];
        unsigned round;
        unsigned sum = g;

        for (round = 0u; round < ROUNDS; round++) {
            sum = round_(sum, g, round);
        }
        puts_("guest ");
        dec_(g);
        puts_(": sum ");
        hex_(a->sum);
        puts_(", ");
        dec_(a->interrupts);
        puts_(" interrupts, ");
        dec_(a->refused);
        puts_(" stores refused by its own entries, ");
        dec_(g == 0u ? __stsr_rh(16, 14) : __stsr_rh(17, 14));
        puts_(" instructions\n");
        check("the sum", a->sum, sum);
        check("its interrupts", a->interrupts, g_asked[g]);
        check("its refusals", a->refused, ROUNDS / 8u);
        check("their cause", a->feic, 0x00100091u);
        check("its guard", a->guard, MARK);
        check("its mark", a->mark, MARK);
    }
    puts_("host: ");
    dec_(g_yields);
    puts_(" yields, ");
    dec_(g_background);
    puts_(" background interrupts, ");
    dec_(g_stopped);
    puts_(" stores stopped\n");
    check("the stores stopped", g_stopped, GUESTS * ROUNDS / 8u);
    check("their cause", g_mdp_feic, 0x00100099u);
    check("their address", g_mdp_mea, (unsigned)&g_area[0].mark);
    check("yields", g_yields, GUESTS * ROUNDS / 4u);
    check("some were in the background", g_background != 0u, 1u);
    puts_("HYPER-END checks ");
    dec_(g_checks);
    puts_(" failures ");
    dec_(g_failures);
    puts_("\n");
    halt_();
}

/* To guest `g`, if it has not finished, or to the other. */
static struct context *go(unsigned g)
{
    if (g_done[g] != 0u) {
        g ^= 1u;
    }
    if (g_done[g] != 0u) {
        report();
    }
    __ldsr_rh(20, 1, (unsigned)&g_area[g]); /* HVSB, for its handlers */
    /* What it may write is its own; the entries are the host's. */
    entry(5u, (unsigned)&g_area[g], (unsigned)&g_area[g + 1u] - 4u, DATA);
    return &g_guest[g];
}

/*
 * Why the guest that `c` is of stopped, `cause` being EIIC or FEIC: which
 * runs next.
 */
struct context *hyper_trap(struct context *c, unsigned cause)
{
    const unsigned g = c == &g_guest[0] ? 0u : 1u;

    if ((cause & 0xFFFFu) == 0x99u) {
        g_stopped++;
        g_mdp_feic = cause;
        g_mdp_mea = __stsr_rh(6, 2) - (g == 0u ? sizeof(struct area) : 0u);
        c->pc += 4u;
        return c;
    }
    if ((cause & 0xFFE0u) == 0xD000u) {
        g_background++;
        check("whose it is", cause >> 16, (cause & 0x1Fu) - FIRST_CH + 1u);
        return go((cause >> 16) - 1u);
    }
    switch (cause) {
    case 0xF000u:
        g_done[g] = 1u;
        return go(g ^ 1u);
    case 0xF001u:
        g_yields++;
        return go(g ^ 1u);
    case 0xF002u:
        if (g_done[g ^ 1u] == 0u) {
            g_asked[g ^ 1u]++;
            EIC(FIRST_CH + (g ^ 1u)) = EIC_EIRF | PRIORITY;
        }
        return c;
    default:
        puts_("a guest stopped: cause ");
        hex_(cause);
        puts_(" at ");
        hex_(c->pc);
        puts_("\n");
        g_failures++;
        report();
        return c;
    }
}

void main(void)
{
    unsigned g;

    puts_("HYPER-START\n");
    check("virtualized out of the reset", __stsr_rh(16, 1), 1u);
    /* The host's table, and its entries: from 4 up, the least there are
     * being 8. */
    __ldsr_rh(3, 1, (unsigned)&hyper_vectors);
    __ldsr_rh(5, 0, __stsr_rh(5, 0) | 0x8000u);
    __ldsr_rh(2, 5, 4u << 8);
    entry(4u, 0x80000000u, 0x8000FFFCu, CODE);
    entry(6u, 0xFFFC0000u, 0xFFFC03FCu, DATA);
    __ldsr_rh(17, 1, 2u); /* GMCFG.HMP: what they refuse is the host's */
    EIBG = PRIORITY + 1u;
    for (g = 0u; g < GUESTS; g++) {
        struct area *const a = &g_area[g];
        struct context *const c = &g_guest[g];

        a->id = g;
        a->other = &g_area[g ^ 1u].mark;
        a->guard = MARK;
        a->mark = MARK;
        c->r[3] = (unsigned)&a->stack[128];
        c->r[6] = (unsigned)a;
        c->pc = (unsigned)&work;
        c->pswh = 0x80000000u | (g + 1u) << 8;
        EIBD(FIRST_CH + g) = 0x8000u | (g + 1u) << 8;
        EIC(FIRST_CH + g) = PRIORITY;
        __ldsr_rh(5, 9, 0x03F08020u); /* GMPSW: EIMASK open, EBV, ID */
        __ldsr_rh(19, 9, (unsigned)&guest_vectors);
        __ldsr_rh(25, 9, 4u); /* GMMPM.GMPE: behind the host's entries */
        hyper_save(c);
    }
    /* A channel a guest: the instructions of each. */
    __ldsr_rh(0, 14, 0x00001001u | 1u << 17);
    __ldsr_rh(1, 14, 0x00001001u | 1u << 18);
    g_running = go(0u);
    hyper_enter(g_running);
}
