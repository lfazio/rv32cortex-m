/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_m68020_ir.c - the translator of the 68020, the 68030 and the 68040: that
 * it translates. What it makes of an instruction is the interpreter's to say,
 * and later.py's and the fuzzer's to ask; but a block may hand any instruction
 * back to the interpreter, and one that always does is right, and slow, and
 * nobody hears of it. So here what is ordinary has to stay in translated code
 * (m68020_ordinary.h), and whatever a first word and the words after it may
 * say, sense or not, both have to make the same of it.
 */
#define RAM_SIZE 0xC000u
#include "m68k_bench.h"

#if EMU_HAVE_JIT

#define put ir_put /* the bench has one */
#include "../../src/frontend/m68k/m68k_ir_build.h"
#undef put
#include "m68k/m68k_fpu.h"

#define M020 1u
#define M030 2u
#define M040 4u
#define ALL (M020 | M030 | M040)

static const m68k_model_t k_model[3] = {M68K_MODEL_68020, M68K_MODEL_68030, M68K_MODEL_68040};

/* What a program can see, and the clock. */
typedef struct {
    uint32_t r[16];
    uint32_t pc;
    uint32_t sr;
    uint32_t sp[3];
    uint32_t control[6];
    uint32_t mmu[8];
    uint32_t state;
    uint64_t cycles;
    m68k_fpu_t fpu;
} seen_t;

static uint64_t g_from;
static uint8_t g_was[RAM_SIZE];
static uint8_t g_want[RAM_SIZE];

/* A number, and not what the compiler left beside it. */
static void number(m68k_fpreg_t *to, const m68k_fpreg_t *from)
{
    memset(to, 0, sizeof *to);
    to->man = from->man;
    to->se = from->se;
}

static void look(seen_t *s)
{
    m68k_cpu_t *const c = &g_cpu;

    memset(s, 0, sizeof *s);
    memcpy(s->r, c->r, sizeof s->r);
    s->pc = c->pc;
    s->sr = m68k_get_sr(c);
    s->sp[0] = m68k_get_usp(c);
    s->sp[1] = m68020_get_isp(c);
    s->sp[2] = m68020_get_msp(c);
    s->control[0] = c->ext.vbr;
    s->control[1] = c->ext.sfc;
    s->control[2] = c->ext.dfc;
    s->control[3] = c->ext.cacr;
    s->control[4] = c->ext.caar;
    s->mmu[0] = c->ext.mmu.tc;
    s->mmu[1] = c->ext.mmu.tt0;
    s->mmu[2] = c->ext.mmu.tt1;
    s->state = (uint32_t)c->state;
    s->cycles = c->cycles - g_from;
    s->fpu = c->ext.fpu;
    for (uint32_t i = 0u; i < 8u; i++) {
        number(&s->fpu.fp[i], &c->ext.fpu.fp[i]);
    }
    number(&s->fpu.exceptional, &c->ext.fpu.exceptional);
}

/* Memory that is an ordinary number in every format, at every twelve bytes:
 * 3.0 extended, a little over 2.0 double, 2.0 single, and whole numbers. And
 * pointers to it, for an address that is in memory. */
static void memory(void)
{
    for (uint32_t a = DATA; a < DATA + 0x600u; a += 12u) {
        put(a, 4u, 0x40000000u);
        put(a + 4u, 4u, 0xC0000000u);
        put(a + 8u, 4u, 0u);
    }
    for (uint32_t a = DATA + 0x600u; a < DATA + 0x700u; a += 4u) {
        put(a, 4u, DATA + 0x120u);
    }
    for (uint32_t a = ISP; a < ISP + 0x20u; a += 4u) { /* and to go to */
        put(a, 4u, CODE + 0x100u);
    }
}

static void registers(uint32_t flags)
{
    static const uint32_t r[15] = {0x40000000u, 5u, 7u, 3u, 0x1234u, 0xFFFFFFFEu, 12u, 100u,
                                   DATA, DATA + 0x60u, DATA + 0x120u, DATA + 0x600u,
                                   DATA + 0x240u, DATA + 0x300u, DATA + 0x480u};
    static const m68k_fpreg_t fp[8] = {
        {0xC000000000000000ull, 0x3FFFu}, {0x9000000000000000ull, 0x4000u},
        {0xC000000000000000ull, 0x4000u}, {0xC000000000000000ull, 0x3FFEu},
        {0x8000000000000000ull, 0xC001u}, {0xC800000000000000ull, 0x4005u},
        {0xCCCCCCCCCCCCCCCDull, 0xBFFBu}, {0xE000000000000000ull, 0x4001u}};

    memcpy(g_cpu.r, r, sizeof r);
    g_cpu.r[15] = ISP;
    memcpy(g_cpu.ext.fpu.fp, fp, sizeof fp);
    g_cpu.ext.fpu.busy = 0u; /* it has nothing to say */
    m68k_set_sr(&g_cpu, 0x2000u | flags);
    g_cpu.pc = CODE;
    g_from = g_cpu.cycles; /* which never stand still: no two start at one time */
}

/* How often a block had the interpreter do something, or was not there. */
static uint64_t handed_back(void)
{
    const m68k_ir_stats_t *const s = m68k_ir_get_stats();
    emu_jit_stats_t j;

    emu_jit_get_stats(&j);
    return s->steps + s->whole + s->short_blocks + j.interp_fallbacks;
}

/* One, in translated code if it is to be found there. */
static uint32_t translated(void)
{
    uint32_t did = 0u;

    g_cpu.timed = true;
    g_cpu.deadline = g_cpu.cycles + 1u;
    (void)m68k_backend_jit.run((emu_cpu_t *)(void *)&g_cpu, 1u, &did);
    return did;
}

typedef struct {
    insn_t i;
    uint32_t on; /* the models that have it, and translate it */
} ordinary_t;

static void test_ordinary(void)
{
    static const ordinary_t k[] = {
#include "m68020_ordinary.h"
    };
    uint32_t asked = 0u;

    for (uint32_t m = 0u; m < 3u; m++) {
        (void)fresh(k_model[m]);
        m68k_backend_jit.reset((emu_cpu_t *)(void *)&g_cpu);
        memory();
        memcpy(g_was, g_ram, sizeof g_was);
        for (uint32_t n = 0u; n < sizeof k / sizeof k[0]; n++) {
            seen_t want;
            seen_t have;

            if ((k[n].on & (1u << m)) == 0u) {
                continue;
            }
            asked++;
            CHECK(k[n].i.n != 0u); /* words.py --write */
            memcpy(g_ram, g_was, sizeof g_ram);
            (void)code(CODE, &k[n].i);
            registers(0u);
            CHECK_EQ(go(1u), 1u);
            look(&want);
            memcpy(g_want, g_ram, sizeof g_want);
            CHECK(want.pc < HANDLER(0u) || want.pc >= HANDLER(256u));
            m68k_code_forget(&g_cpu); /* what was here is another's */
            /* the first asks where its pages are; and then it knows */
            for (uint32_t turn = 0u; turn < 2u; turn++) {
                const uint64_t back = handed_back();
                const uint64_t called = m68k_ir_get_stats()->called;
                const uint32_t blocks = entered();

                memcpy(g_ram, g_was, sizeof g_ram);
                (void)code(CODE, &k[n].i);
                registers(0u);
                CHECK_EQ(translated(), 1u);
                look(&have);
                CHECK_EQ(memcmp(&want, &have, sizeof want), 0);
                CHECK_EQ(memcmp(g_ram, g_want, sizeof g_want), 0);
                CHECK_EQ(entered() - blocks, 1u);
                CHECK_EQ(handed_back() - back, 0u);
                if (M68K_DTLB && turn != 0u) { /* a board's stores are calls */
                    CHECK_EQ(m68k_ir_get_stats()->called - called, 0u);
                }
                if (g_failures != 0) {
                    printf("  %s on a 680%u0, turn %u\n", k[n].i.what, (unsigned)m + 2u,
                           (unsigned)turn);
                    return;
                }
            }
        }
    }
    CHECK(asked > 100u);
}

/* A word for after the first: a short way, an index, a list of registers, a
 * command of the floating-point unit's, or nothing one would write. */
static uint32_t word(void)
{
    switch (draw(8u)) {
    case 0u:
    case 1u:
    case 2u:
        return 2u * draw(64u);
    case 3u: /* what each class of command words begins with */
        return (draw(8u) << 13) | (draw(8u) << 10) | (draw(8u) << 7) | draw(128u);
    case 4u:
        return 1u << draw(16u);
    default:
        return (draw(256u) << 8) | draw(256u);
    }
}

/* The machine as it was: all of it but how often its code has changed, and
 * whether there is a block. It knows of no page. */
static m68k_cpu_t g_start;

static void as_it_was(void)
{
    static m68k_cpu_t was;

    was = g_cpu;
    g_cpu = g_start;
    g_cpu.jit_gen = was.jit_gen; /* but for what is known of the memory */
    g_cpu.code = was.code;
}

/* What differs from registers(). */
typedef struct {
    uint32_t r[15];
    uint32_t ccr;
    uint32_t fpcr, fpsr, fpiar;
    uint32_t busy;
} state_t;

static void from(const state_t *s, uint32_t at)
{
    as_it_was();
    registers(s->ccr);
    memcpy(g_cpu.r, s->r, sizeof s->r);
    g_cpu.ext.fpu.fpcr = s->fpcr;
    g_cpu.ext.fpu.fpsr = s->fpsr;
    g_cpu.ext.fpu.fpiar = s->fpiar;
    g_cpu.ext.fpu.busy = s->busy;
    g_cpu.pc = at;
}

/* Whether it was done in the time that a block leaves for it, which is what
 * tells the block whether a deadline may come before its end. An exception's is
 * its own, and RESET ends its block. */
static bool in_its_time(uint32_t at, const uint16_t *w, uint64_t periods)
{
    uint16_t all[WORDS_MOST] = {0u};
    I d;
    T t = {.d = &d, .w = all};

    memcpy(all, w, 6u * sizeof w[0]);
    m68020_decode(w[0], (m68k_model_t)g_cpu.ext.model, &d);
    t.model = g_cpu.ext.model;
    return g_cpu.pc - at > 2u * WORDS_MOST || w[0] == 0x4E70u ||
           periods <= d.cycles + m68020_ir_most(&t);
}

/* One instruction by each, from the same state. */
static bool by_each(uint32_t at, const uint16_t *w, const state_t *s)
{
    seen_t want;
    seen_t have;
    uint32_t did[2] = {0u, 0u};
    bool wrote;
    bool same;

    from(s, at);
    (void)m68020_run(&g_cpu, 1u, &did[0]);
    look(&want);
    if (!in_its_time(at, w, want.cycles)) {
        printf("  %04x %04x: %u periods\n", w[0], w[1], (unsigned)want.cycles);
        CHECK(false);
    }
    wrote = memcmp(g_ram, g_was, sizeof g_ram) != 0;
    if (wrote) {
        memcpy(g_want, g_ram, sizeof g_want);
        memcpy(g_ram, g_was, sizeof g_ram);
    }
    from(s, at);
    did[1] = translated();
    look(&have);
    same = did[0] == did[1] && memcmp(&want, &have, sizeof want) == 0 &&
           memcmp(wrote ? g_want : g_was, g_ram, sizeof g_ram) == 0;
    if (wrote || !same) {
        memcpy(g_ram, g_was, sizeof g_ram);
    }
    if (!same) {
        printf("  %04x %04x %04x %04x %04x %04x: did %u %u, pc %x %x, sr %x %x, periods %u %u\n",
               w[0], w[1], w[2], w[3], w[4], w[5], (unsigned)did[0],
               (unsigned)did[1], (unsigned)want.pc, (unsigned)have.pc, (unsigned)want.sr,
               (unsigned)have.sr, (unsigned)want.cycles, (unsigned)have.cycles);
    }
    return same;
}

/* As many at a time as there is room for: what they were is forgotten with
 * them. */
#define SLOTS 256u
#define SLOT(n) (0x9000u + 32u * (n))

/* `count` instructions, each as `words` has it, from states that `state`
 * changes. */
static void sweep(m68k_model_t model, uint32_t count, void (*words)(uint32_t n, uint16_t w[6]),
                  void (*state)(uint32_t n, state_t *s))
{
    static uint16_t w[SLOTS][6];
    uint32_t wrong = 0u;
    const uint64_t blocks = entered();

    (void)fresh(model);
    memory();
    put(CODE, 2u, 0x4E71u);
    registers(0u);
    (void)translated(); /* and the two have met */
    registers(0u);
    m68k_code_forget(&g_cpu);
    g_start = g_cpu;
    for (uint32_t n = 0u; n < count && wrong < 20u; n++) {
        state_t s = {.ccr = draw(32u)};

        if (n % SLOTS == 0u) {
            for (uint32_t i = 0u; i < SLOTS; i++) {
                for (uint32_t k = 0u; k < 6u; k++) {
                    w[i][k] = (uint16_t)word();
                }
                words(n + i, w[i]);
                for (uint32_t k = 0u; k < 6u; k++) {
                    put(SLOT(i) + 2u * k, 2u, w[i][k]);
                }
            }
            memcpy(g_was, g_ram, sizeof g_was);
            m68k_code_forget(&g_cpu);
        }
        memcpy(s.r, g_start.r, sizeof s.r);
        state(n, &s);
        wrong += by_each(SLOT(n % SLOTS), w[n % SLOTS], &s) ? 0u : 1u;
    }
    CHECK_EQ(wrong, 0u);
    CHECK(entered() - blocks > count / 2u);
}

static void any_first(uint32_t n, uint16_t w[6])
{
    w[0] = (uint16_t)n;
}

static void one_register(uint32_t n, state_t *s)
{
    (void)n;
    s->r[draw(8u)] = (draw(2u) != 0u) ? draw(64u) : (draw(1u << 16) << 16) | draw(1u << 16);
}

/* Every place an operand of the floating-point unit's can be, and those it
 * cannot; a unit that has something to say, or has been reset. */
static void any_command(uint32_t n, uint16_t w[6])
{
    w[0] = (uint16_t)(0xF200u | (n & 63u));
    w[1] = (uint16_t)((draw(8u) << 13) | (draw(8u) << 10) | (draw(8u) << 7) |
                      ((draw(2u) != 0u) ? draw(128u) : 0u));
}

static uint32_t busy(uint32_t pending, uint32_t null)
{
    m68k_fpu_t f = {.busy = 0u};

    f.pending = pending != 0u;
    f.null = null != 0u;
    return f.busy;
}

static void any_unit(uint32_t n, state_t *s)
{
    one_register(n, s);
    s->fpcr = (draw(256u) << 8) | (draw(16u) << 4);
    s->fpsr = (draw(16u) << 24) | (draw(256u) << 16) | (draw(256u) << 8) | (draw(32u) << 3);
    s->fpiar = draw(1u << 20);
    if (draw(3u) != 0u) {
        s->fpcr &= 0xFFu;
        s->busy = busy(0u, draw(8u) == 0u);
    } else {
        s->busy = busy(draw(3u) == 0u, 0u);
    }
}

/* Each condition, there are 64 codes, of each of the 16 states. */
static void any_condition(uint32_t n, uint16_t w[6])
{
    const uint32_t code = n & 63u;

    if ((n >> 10) == 0u) { /* FScc d1 */
        w[0] = 0xF241u;
        w[1] = (uint16_t)code;
    } else { /* FBcc */
        w[0] = (uint16_t)(0xF280u | code);
        w[1] = 0x0040u;
    }
}

static void each_state(uint32_t n, state_t *s)
{
    s->fpsr = ((n >> 6) & 15u) << 24;
    s->fpcr = draw(2u) << 15; /* BSUN's */
    s->busy = busy(0u, draw(8u) == 0u);
}

/* The numbers that go together, which two draws seldom bring together: one
 * that divides a long word and leaves no room for the quotient, a bound that
 * is met, a list of no registers, a field at the end of a byte. */
static void any_related(uint32_t n, uint16_t w[6])
{
    static const uint16_t k_list[4] = {0u, 0xFFFFu, 0x8000u, 0x0001u};
    const uint32_t reg = draw(8u);

    switch (n % 8u) {
    case 0u: /* DIVS.L, DIVU.L, DIVSL.L ... d1,dr:dq */
        w[0] = 0x4C41u;
        w[1] &= 0x7C07u;
        break;
    case 1u: /* DIVU.W or DIVS.W d1,dn */
        w[0] = (uint16_t)(0x80C1u | (reg << 9) | (draw(2u) << 8));
        break;
    case 2u: /* CHK.L or CHK.W d1,dn */
        w[0] = (uint16_t)(0x4101u | (reg << 9) | (draw(2u) << 7));
        break;
    case 3u: /* MULS.L, MULU.L d1,dh:dl */
        w[0] = 0x4C01u;
        w[1] &= 0x7C07u;
        break;
    case 4u: /* MOVEM either way */
        w[0] = (uint16_t)(0x4880u | (draw(2u) << 10) | (draw(2u) << 6) | draw(56u));
        w[1] = (draw(2u) != 0u) ? k_list[draw(4u)] : w[1];
        break;
    case 5u: /* a field at (a0) or (a1), nearly always in a register's bits */
        w[0] = (uint16_t)(0xE8D0u | (reg << 8) | draw(2u));
        w[1] = (uint16_t)((w[1] & 0x7000u) | 0x0800u | (draw(8u) << 6) | draw(32u));
        break;
    case 6u: /* RTD: where to is in memory, and odd in every other */
        w[0] = 0x4E74u;
        put(ISP, 4u, (CODE + 0x100u) | (n >> 8 & 1u));
        break;
    default: /* TRAPcc */
        w[0] = (uint16_t)(0x50FCu | (draw(16u) << 8));
        break;
    }
}

static void related(uint32_t n, state_t *s)
{
    static const uint32_t k[12] = {0u, 1u, 0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, 0x8000u,
                                   0xFFFF8000u, 0x7FFFu, 0xFFFFu, 0x80000001u, 2u, 0x10000u};

    (void)n;
    for (uint32_t i = 0u; i < 8u; i++) {
        s->r[i] = k[draw(12u)] + ((draw(4u) == 0u) ? draw(8u) : 0u);
    }
}

static void test_every_word(void)
{
    for (uint32_t m = 0u; m < 3u; m++) {
        sweep(k_model[m], 0x4000u, any_related, related);
        sweep(k_model[m], 0x10000u, any_first, one_register);
        sweep(k_model[m], 0x4000u, any_command, any_unit);
        sweep(k_model[m], 0x800u, any_condition, each_state);
    }
}

/* A store of the unit's over the instruction after it, which has been
 * translated. */
static uint32_t translations(void)
{
    emu_jit_stats_t j;

    emu_jit_get_stats(&j);
    return j.translations;
}

static bool alike(uint32_t at);
static bool g_same; /* translated code alone did the last of `runs` */

static void test_store_ahead(void)
{
    static const insn_t k[] = {
        {"fmove.l fp0,(a0)", 2u, {0xF210u, 0x6000u}},
        {"fmovem.x fp0,(a0)", 2u, {0xF210u, 0xF080u}},
        {"fmove.l fpcr,(a0)", 2u, {0xF210u, 0xB000u}},
        {"movem.l d1-d2,(a0)", 2u, {0x48D0u, 0x0006u}},
    };
    /* moveq #1,d0 is there; and then what these write is, which begins with
     * the high half of an integer, of an exponent or of a register: 7002. */
    static const m68k_fpreg_t v = {0xE004000000000000ull, 0x401Du}; /* 70020000H */

    for (uint32_t m = 0u; m < 3u; m++) {
        for (uint32_t n = 0u; n < sizeof k / sizeof k[0]; n++) {
            m68k_cpu_t *const c = fresh(k_model[m]);
            uint32_t next;
            uint32_t made = 0u;

            m68k_backend_jit.reset((emu_cpu_t *)(void *)c);
            registers(0u);
            next = code(CODE, &k[n]);
            put(next, 2u, 0x7001u);
            /* until there is a block of each, which stay: the first of a
             * program in RAM has all the others made again */
            for (uint32_t turn = 0u; turn < 3u; turn++) {
                made = translations();
                c->pc = CODE; /* and it writes elsewhere */
                CHECK_EQ(translated(), 1u);
                c->r[0] = 0u;
                CHECK_EQ(translated(), 1u);
                CHECK_EQ(c->r[0], 1u);
            }
            CHECK_EQ(translations(), made);
            c->r[8] = next;
            c->r[1] = 0x70020000u;
            c->ext.fpu.fp[0] = v;
            if (n == 1u) {
                c->ext.fpu.fp[0].se = 0x7002u;
            }
            c->ext.fpu.fpcr = 0u;
            c->pc = CODE;
            CHECK_EQ(translated(), 1u);
            CHECK_EQ(c->pc, next);
            CHECK_EQ(translated(), 1u);
            if (n == 2u) { /* ori.b #0,d0: FPCR has no such bits */
                CHECK_EQ(get(next, 4u), 0u);
                CHECK_EQ(c->pc, next + 4u);
            } else {
                CHECK_EQ(get(next, 2u), 0x7002u);
                CHECK_EQ(c->r[0], 2u);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Two users and a supervisor, on a 68040                               */
/* ------------------------------------------------------------------ */

/* A root, a pointer table and a table of pages for each: the supervisor's
 * first, whose addresses are the bus's. */
#define ROOT(who) (0xA000u + 0x200u * (who))
#define POINTERS(who) (0xA600u + 0x200u * (who))
#define PAGE_OF(who, page) (0xAC00u + 0x100u * (who) + 4u * (page))
#define ANN 1u
#define BOB 2u

static uint64_t moved(void)
{
    return m68k_ir_get_stats()->tables_moved;
}

static uint64_t looked(void)
{
    return m68k_ir_get_stats()->tables;
}

/* As Linux does: the cached ones that are not everybody's, then the root. */
static void switch_to(m68k_cpu_t *c, uint32_t who)
{
    m68k_set_sr(c, 0x2000u);
    m68040_pflush(c, 2u, 0u);
    CHECK(m68040_mmu_set(c, 0x806u, ROOT(who)));
}

/* What the word at `at` leaves in d0, a MOVEQ of the user's. */
static uint32_t runs(m68k_cpu_t *c, uint32_t at)
{
    m68k_set_sr(c, 0u);
    c->r[0] = 0x55u;
    g_same = alike(at);
    return c->r[0];
}

static void test_two_users(void)
{
    m68k_cpu_t *const c = fresh(M68K_MODEL_68040);
    uint32_t made;
    uint64_t was;
    uint64_t asked;

    m68k_backend_jit.reset((emu_cpu_t *)(void *)c);
    memory();
    for (uint32_t who = 0u; who < 3u; who++) {
        put(ROOT(who), 4u, POINTERS(who) | 0xAu);
        put(POINTERS(who), 4u, PAGE_OF(who, 0u) | 0xAu);
        for (uint32_t i = 0u; i < 12u; i++) {
            put(PAGE_OF(who, i), 4u, (i << 12) | 0x19u);
        }
    }
    put(PAGE_OF(ANN, 2u), 4u, 0x5019u); /* the same address, */
    put(PAGE_OF(BOB, 2u), 4u, 0x6019u); /* two programs */
    put(PAGE_OF(BOB, 3u), 4u, 0u);
    put(CODE, 2u, 0x7003u); /* moveq #3,d0: the supervisor's */
    put(0x5000u, 2u, 0x7001u);
    put(0x6000u, 2u, 0x7002u);
    put(0x3000u, 2u, 0x7004u);
    put(0x9000u, 2u, 0x7009u);
    registers(0u);
    CHECK(m68040_mmu_set(c, 0x807u, ROOT(0u)));
    CHECK(m68040_mmu_set(c, 0x806u, ROOT(ANN)));
    CHECK(m68040_mmu_set(c, 3u, 0x8000u));

    /* each has its own, and has it still when it is back -- the second time
     * round: the first block in RAM has those before it made again */
    for (uint32_t turn = 0u; turn < 2u; turn++) {
        switch_to(c, ANN);
        CHECK_EQ(runs(c, CODE), 1u);
        switch_to(c, BOB);
        CHECK_EQ(runs(c, CODE), 2u);
        m68k_set_sr(c, 0x2000u);
        CHECK(alike(CODE));
        CHECK_EQ(c->r[0], 3u);
        CHECK(alike(0x9000u)); /* a second page of the same program's */
        CHECK_EQ(c->r[0], 9u);
    }
    made = translations();
    was = moved();
    asked = looked();
    for (uint32_t turn = 0u; turn < 20u; turn++) {
        switch_to(c, (turn & 1u) != 0u ? BOB : ANN);
        CHECK_EQ(runs(c, CODE), (turn & 1u) != 0u ? 2u : 1u);
        CHECK(g_same);
        m68k_set_sr(c, 0x2000u);
        CHECK(alike(CODE));
        CHECK_EQ(c->r[0], 3u);
        CHECK(alike(0x9000u));
        /* one page named, whose code is where it was */
        c->ext.dfc = 5u;
        m68040_pflush(c, 1u, CODE);
    }
    CHECK_EQ(translations(), made);
    CHECK_EQ64(moved(), was);
    CHECK_EQ64(looked(), asked + 60u);

    /* the other's changes while it is not there, and is found when it is */
    put(PAGE_OF(ANN, 2u), 4u, 0x9019u);
    CHECK_EQ(runs(c, CODE), 2u);
    CHECK_EQ64(moved(), was);
    switch_to(c, ANN);
    CHECK_EQ64(moved(), was + 1u);
    CHECK_EQ(runs(c, CODE), 9u);

    /* one's own: when the cache of translations is told of that page, and
     * not of another */
    put(PAGE_OF(ANN, 2u), 4u, 0x5019u);
    c->ext.dfc = 1u;
    m68040_pflush(c, 0u, 0x3000u);
    CHECK_EQ(runs(c, CODE), 9u);
    CHECK_EQ64(moved(), was + 1u);
    m68040_pflush(c, 0u, CODE + 0xFFEu);
    CHECK_EQ(runs(c, CODE), 1u);
    CHECK_EQ64(moved(), was + 2u);
    /* PTEST loads that cache, and is as good as being told */
    put(PAGE_OF(ANN, 2u), 4u, 0x6019u);
    CHECK_EQ(runs(c, CODE), 1u);
    c->ext.dfc = 2u;
    m68040_ptest(c, CODE, false);
    CHECK_EQ(runs(c, CODE), 2u);
    CHECK_EQ64(moved(), was + 3u);

    /* the supervisor's, whoever its user is */
    m68k_set_sr(c, 0x2000u);
    (void)alike(CODE);
    put(PAGE_OF(0u, 2u), 4u, 0x9019u);
    CHECK(alike(CODE));
    CHECK_EQ(c->r[0], 3u);
    m68040_pflush(c, 2u, 0u);
    CHECK_EQ64(moved(), was + 4u);
    (void)alike(CODE);
    CHECK_EQ(c->r[0], 9u);
    /* which is no reason to look when it is only the user that is another */
    put(PAGE_OF(0u, 2u), 4u, 0x5019u);
    CHECK(m68040_mmu_set(c, 0x806u, ROOT(BOB)));
    CHECK_EQ64(moved(), was + 4u);
    m68040_pflush(c, 3u, 0u);
    CHECK_EQ64(moved(), was + 5u);

    /* a page that has been used says so again if it is asked to: the search
     * that marks it is the translation's */
    CHECK_EQ(runs(c, CODE), 2u);
    put(PAGE_OF(BOB, 2u), 4u, 0x6011u);
    m68040_pflush(c, 2u, 0u);
    CHECK_EQ64(moved(), was + 6u);
    CHECK_EQ(runs(c, CODE), 2u);
    CHECK_EQ(get(PAGE_OF(BOB, 2u), 4u), 0x6019u);

    /* there was none, and there is one: translated, once it is */
    for (uint32_t all = 0u; all < 2u; all++) {
        put(PAGE_OF(BOB, 3u), 4u, 0u);
        m68040_pflush(c, 2u, 0u);
        for (uint32_t turn = 0u; turn < 3u; turn++) {
            (void)runs(c, 0x3000u);
            CHECK_EQ(c->pc, HANDLER(2u));
        }
        m68k_set_sr(c, 0x2000u);
        put(PAGE_OF(BOB, 3u), 4u, 0x3019u);
        if (all != 0u) {
            m68040_pflush(c, 2u, 0u);
        } else {
            c->ext.dfc = 1u;
            m68040_pflush(c, 1u, 0x3000u);
        }
        CHECK_EQ(runs(c, 0x3000u), 4u);
        CHECK(g_same);
    }

    /* the root alone, with some of the last one's in the cache: they are what
     * the program is, until they are not, whatever one had before */
    put(PAGE_OF(ANN, 2u), 4u, 0x5019u);
    switch_to(c, ANN);
    CHECK_EQ(runs(c, CODE), 1u);
    CHECK_EQ(runs(c, CODE), 1u);
    switch_to(c, BOB);
    CHECK_EQ(runs(c, CODE), 2u);
    CHECK(m68040_mmu_set(c, 0x806u, ROOT(ANN)));
    CHECK_EQ(runs(c, CODE), 2u);
    m68040_pflush(c, 2u, 0u);
    CHECK_EQ(runs(c, CODE), 1u);

    /* a store finds the code of the one that is not there */
    switch_to(c, BOB);
    CHECK_EQ(runs(c, CODE), 2u);
    m68k_set_sr(c, 0x2000u);
    put(0x9100u, 2u, 0x3081u); /* move.w d1,(a0) */
    c->r[8] = 0x5000u;
    c->r[1] = 0x7007u;
    (void)alike(0x9100u);
    CHECK_EQ(get(0x5000u, 2u), 0x7007u);
    switch_to(c, ANN);
    CHECK_EQ(runs(c, CODE), 7u);
    /* and data is not where the last user had it */
    put(PAGE_OF(ANN, 7u), 4u, 0x5019u);
    put(PAGE_OF(BOB, 7u), 4u, 0x6019u);
    put(0x9000u, 2u, 0x3010u); /* move.w (a0),d0 */
    put(PAGE_OF(ANN, 9u), 4u, 0x9019u);
    put(PAGE_OF(BOB, 9u), 4u, 0x9019u);
    m68k_code_forget(c);
    c->r[8] = 0x7000u;
    for (uint32_t turn = 0u; turn < 6u; turn++) {
        switch_to(c, (turn & 1u) != 0u ? BOB : ANN);
        c->r[8] = 0x7000u;
        CHECK_EQ(runs(c, 0x9000u), (turn & 1u) != 0u ? 0x7002u : 0x7007u);
        CHECK_EQ(runs(c, 0x9000u), 0x7002u + ((turn & 1u) != 0u ? 0u : 5u));
    }

    /* the cache of translations lost one, and nobody was told: the next block
     * made of the page says where it is, and those before go */
    switch_to(c, ANN);
    put(0x5000u, 4u, 0x70017002u);
    put(0x6000u, 4u, 0x70037004u);
    m68k_code_forget(c);
    CHECK_EQ(runs(c, CODE), 1u);
    CHECK_EQ(runs(c, CODE), 1u);
    put(PAGE_OF(ANN, 2u), 4u, 0x6019u);
    m68030_mmu_flush(&c->ext.mmu);
    c->pc = CODE + 2u;
    (void)translated();
    CHECK_EQ(c->r[0], 4u);
    c->pc = CODE;
    (void)translated();
    CHECK_EQ(c->r[0], 3u);
    registers(0u);
}

/* Where data is, when one page is named or all are, in pages of either size
 * and for either mode. */
static void test_data_moves(void)
{
    for (uint32_t n = 0u; n < 24u; n++) {
        const bool super = (n & 1u) != 0u;
        const bool large = (n & 2u) != 0u;
        const uint32_t how = (n < 16u) ? (n >> 2) & 1u : 2u;
        /* the page's second half, or the same place in one of 4 KB */
        const uint32_t at =
            0x6000u + (((n & ((n < 16u) ? 8u : 4u)) != 0u) ? 0x1000u : 0u);
        const uint32_t leaf = 0xAC00u + 4u * (at >> (large ? 13u : 12u));
        m68k_cpu_t *const c = fresh(M68K_MODEL_68040);

        m68k_backend_jit.reset((emu_cpu_t *)(void *)c);
        memory();
        put(ROOT(0u), 4u, POINTERS(0u) | 0xAu);
        put(POINTERS(0u), 4u, 0xAC00u | 0xAu);
        for (uint32_t i = 0u; i < 12u; i++) {
            put(0xAC00u + 4u * i, 4u, (i << (large ? 13u : 12u)) | 0x19u);
        }
        put(CODE, 2u, 0x3010u); /* move.w (a0),d0 */
        put(at + 0x20u, 2u, 0x1111u);
        put(at + 0x20u - 0x2000u, 2u, 0x2222u);
        registers(0u);
        CHECK(m68040_mmu_set(c, 0x807u, ROOT(0u)));
        CHECK(m68040_mmu_set(c, 0x806u, ROOT(0u)));
        CHECK(m68040_mmu_set(c, 3u, large ? 0xC000u : 0x8000u));
        m68k_set_sr(c, super ? 0x2000u : 0u);
        c->r[8] = at + 0x20u;
        for (uint32_t turn = 0u; turn < 3u; turn++) {
            (void)alike(CODE);
        }
        CHECK(alike(CODE)); /* by itself */
        CHECK_EQ(c->r[0] & 0xFFFFu, 0x1111u);
        put(leaf, 4u, get(leaf, 4u) - 0x2000u);
        c->ext.dfc = super ? 5u : 1u;
        if (how == 2u) { /* the translation turned off, and on again */
            CHECK(m68040_mmu_set(c, 3u, 0u));
            m68030_mmu_flush(&c->ext.mmu);
            CHECK(m68040_mmu_set(c, 3u, large ? 0xC000u : 0x8000u));
        } else {
            m68040_pflush(c, (how != 0u) ? 3u : 1u, at + 0x20u);
        }
        (void)alike(CODE);
        CHECK_EQ(c->r[0] & 0xFFFFu, 0x2222u);
    }
}

/* A block is for the mode it was made in, whatever the part. */
static void test_two_modes(void)
{
    m68k_cpu_t *const c = fresh(M68K_MODEL_68020);

    m68k_backend_jit.reset((emu_cpu_t *)(void *)c);
    registers(0u);
    CHECK_EQ(m68k_code_space(c), 1u);
    m68k_set_sr(c, 0u);
    CHECK_EQ(m68k_code_space(c), 0u);
}

/* More pages of code than are remembered: all of it is forgotten, and none of
 * it is wrong. */
static void test_many_pages(void)
{
    m68k_cpu_t *const c = fresh(M68K_MODEL_68040);
    uint32_t wrong = 0u;
    uint32_t gen;

    m68k_backend_jit.reset((emu_cpu_t *)(void *)c);
    memory();
    for (uint32_t i = 0u; i < 64u; i++) { /* the same 64 pages, 128 times over */
        put(0xB000u + 4u * i, 4u, (((i & 1u) != 0u) ? 0x6000u : 0x5000u) | 0x19u);
    }
    for (uint32_t i = 0u; i < 128u; i++) {
        put(ROOT(1u) + 4u * i, 4u, POINTERS(1u) | 0xAu);
        put(POINTERS(1u) + 4u * i, 4u, 0xB000u | 0xAu);
    }
    put(0x5000u, 2u, 0x7001u);
    put(0x6000u, 2u, 0x7002u);
    registers(0u);
    CHECK(m68040_mmu_set(c, 0x807u, ROOT(1u)));
    CHECK(m68040_mmu_set(c, 0x806u, ROOT(1u)));
    CHECK(m68040_mmu_set(c, 3u, 0x8000u));
    c->pc = 0u;
    (void)translated(); /* the first, which is for a new bus and new RAM */
    gen = c->jit_gen;
    for (uint32_t page = 0u; page < 5000u; page++) {
        c->r[0] = 0u;
        c->pc = page << 12;
        (void)translated();
        wrong += c->r[0] != 1u + (page & 1u);
    }
    CHECK_EQ(wrong, 0u);
    CHECK_EQ(c->jit_gen - gen, 4999u / (M68K_DTLB ? 2048u : 64u));
    /* the last of them and the first, once they are elsewhere */
    put(0xB000u + 4u * (4999u & 63u), 4u, 0x5019u);
    put(0xB000u, 4u, 0x6019u);
    m68040_pflush(c, 2u, 0u);
    c->pc = 4999u << 12;
    (void)translated();
    CHECK_EQ(c->r[0], 1u);
    c->pc = 0u;
    (void)translated();
    CHECK_EQ(c->r[0], 2u);
}

/* ------------------------------------------------------------------ */
/* With the memory management unit on                                  */
/* ------------------------------------------------------------------ */

#define PAGES 0xB000u /* the tables */
#define ROM 0x40000u /* the page at 8000 is there: most of one, no more */
#define ROM_SIZE 0xF00u
#define BARE 0x50000u /* ... at 9000 there: memory that is not to be run */
#define LEAF(space, page) (PAGES + 0x100u + 0x80u * (space) + 4u * (page))

static uint8_t g_rom[ROM_SIZE + 0x40u]; /* and what is no part of it */
static uint8_t g_bare[0x1000u];

/* Pages of 4 KB. The data's and the user's are by the first table, and the
 * supervisor's program by the second if they are told apart, in which page 6 is
 * at 5000. */
static m68k_cpu_t *mapped(bool by_code)
{
    static const emu_region_t bare = {.name = "bare", .base = BARE, .size = sizeof g_bare,
                                      .kind = EMU_MEM_RAM, .perm = EMU_PERM_R | EMU_PERM_W,
                                      .widths = EMU_WANY, .host = g_bare};
    m68k_cpu_t *const c = fresh(M68K_MODEL_68030);

    m68k_backend_jit.reset((emu_cpu_t *)(void *)c);
    memory();
    CHECK(emu_bus_add_rom(&g_bus, "rom", ROM, g_rom, ROM_SIZE));
    CHECK(emu_bus_add(&g_bus, &bare));
    for (uint32_t space = 0u; space < 2u; space++) {
        for (uint32_t i = 0u; i < 16u; i++) {
            put(LEAF(space, i), 4u, (i << 12) | 1u);
        }
        put(LEAF(space, 8u), 4u, ROM | 1u);
        put(LEAF(space, 9u), 4u, BARE | 1u);
    }
    put(LEAF(1u, 6u), 4u, 0x5000u | 1u);
    registers(0u);
    if (by_code) {
        for (uint32_t fc = 0u; fc < 8u; fc++) {
            put(PAGES + 4u * fc, 4u, LEAF((fc == 6u) ? 1u : 0u, 0u) | 2u);
        }
        CHECK(m68030_mmu_set(c, 0x4C00u, ((uint64_t)0x7FFF0002u << 32) | PAGES));
        CHECK(m68030_mmu_set(c, 0x4000u, 0x81CF5000u));
    } else {
        CHECK(m68030_mmu_set(c, 0x4C00u, ((uint64_t)0x7FFF0002u << 32) | LEAF(0u, 0u)));
        CHECK(m68030_mmu_set(c, 0x4000u, 0x80CF5000u));
    }
    return c;
}

/* One by the interpreter and one by the other from here; and whether it was
 * translated code alone that did it. */
static bool alike(uint32_t at)
{
    static m68k_cpu_t was;
    static uint8_t before[RAM_SIZE];
    const uint64_t back = handed_back();
    const uint32_t blocks = entered();
    uint32_t did = 0u;
    seen_t want;
    seen_t have;

    g_cpu.pc = at;
    g_from = g_cpu.cycles;
    was = g_cpu;
    memcpy(before, g_ram, sizeof before);
    CHECK_EQ(translated(), 1u);
    look(&have);
    memcpy(g_want, g_ram, sizeof g_want);
    memcpy(g_ram, before, sizeof before);
    {
        static m68k_cpu_t after;

        after = g_cpu;
        g_cpu = was;
        (void)m68020_run(&g_cpu, 1u, &did);
        look(&want);
        CHECK_EQ(memcmp(g_ram, g_want, sizeof g_want), 0);
        CHECK_EQ(memcmp(&want, &have, sizeof want), 0);
        g_cpu = after;
        memcpy(g_ram, g_want, sizeof g_want);
    }
    return handed_back() == back && entered() - blocks == 1u;
}

static void test_mapped_fetch(void)
{
    static const insn_t add = {"addi.l #0x12345678,%d0", 3u, {0x0680u, 0x1234u, 0x5678u}};
    static const insn_t tas = {"tas (%a0)", 1u, {0x4AD0u}};
    m68k_cpu_t *const c = mapped(false);

    /* out of a ROM as out of anything, to its last word and no further */
    memset(g_rom, 0x70, sizeof g_rom); /* moveq #0x70,d0 */
    memset(g_bare, 0x70, sizeof g_bare);
    for (uint32_t k = 0u; k < 3u; k++) {
        g_rom[ROM_SIZE - 6u + 2u * k] = (uint8_t)(add.w[k] >> 8);
        g_rom[ROM_SIZE - 5u + 2u * k] = (uint8_t)add.w[k];
    }
    CHECK(alike(0x8000u));
    CHECK_EQ(c->r[0], 0x70u);
    CHECK(alike(0x8000u + ROM_SIZE - 6u));
    CHECK_EQ(c->r[0], 0x12345678u + 0x70u);
    for (uint32_t k = 0u; k < 3u; k++) {
        g_rom[ROM_SIZE - 4u + 2u * k] = (uint8_t)(add.w[k] >> 8);
        g_rom[ROM_SIZE - 3u + 2u * k] = (uint8_t)add.w[k];
    }
    m68k_code_forget(c);
    (void)alike(0x8000u + ROM_SIZE - 4u);
    CHECK_EQ(c->pc, HANDLER(2u));
    /* nor out of what is not to be run */
    registers(0u);
    (void)alike(0x9000u);
    CHECK_EQ(c->pc, HANDLER(2u));
    /* a page no one may write to is a page to run, and has not been written */
    registers(0u);
    put(LEAF(0u, 2u), 4u, 0x2005u);
    (void)m68030_mmu_set(c, 0x4C00u, ((uint64_t)0x7FFF0002u << 32) | LEAF(0u, 0u));
    put(CODE, 2u, 0x7001u);
    CHECK(alike(CODE));
    CHECK_EQ(get(LEAF(0u, 2u), 4u), 0x200Du);
    /* TAS in one is refused at its read, as a write */
    put(0x5000u, 2u, tas.w[0]);
    c->r[8] = CODE;
    (void)alike(0x5000u);
    CHECK_EQ(c->pc, HANDLER(2u));
    /* and what is stored over code is what runs, wherever it was reached by */
    registers(0u);
    put(LEAF(0u, 4u), 4u, 0x5001u);
    (void)m68030_mmu_set(c, 0x4C00u, ((uint64_t)0x7FFF0002u << 32) | LEAF(0u, 0u));
    put(0x5000u, 2u, 0x7001u);
    put(0x5100u, 2u, 0x3081u); /* move.w d1,(a0) */
    CHECK(alike(0x5000u));
    c->r[8] = 0x4000u;
    c->r[1] = 0x7003u;
    CHECK(alike(0x5100u) || get(0x5000u, 2u) == 0x7003u);
    CHECK(alike(0x5000u));
    CHECK_EQ(c->r[0], 3u);
}

/* A register that lets reads through and not writes: two places at one
 * address, whichever of them has been asked for first. */
static void test_one_way(void)
{
    static const uint16_t k_code[3] = {0x2010u, 0x2081u, 0x2410u}; /* a0: d0; d1; d2 */

    for (uint32_t which = 0u; which < 2u; which++) {
        for (uint32_t reads = 0u; reads < 2u; reads++) {
            m68k_cpu_t *const c = mapped(false);
            const uint32_t there = (reads != 0u) ? 0x5010u : 0x6010u;

            put(LEAF(0u, 5u), 4u, 0x6001u);
            for (uint32_t k = 0u; k < 3u; k++) {
                put(CODE + 2u * k, 2u, k_code[k]);
            }
            (void)m68030_mmu_set(c, (which == 0u) ? 0x0800u : 0x0C00u,
                                 (reads != 0u) ? 0x00008277u : 0x00008077u);
            put(0x5010u, 4u, 0x55555555u);
            put(0x6010u, 4u, 0x66666666u);
            c->r[8] = 0x5010u;
            for (uint32_t turn = 0u; turn < 4u; turn++) {
                const uint32_t v = (reads != 0u) ? 0x55555555u : 0x66666666u;

                c->r[1] = turn;
                for (uint32_t k = 0u; k < 3u; k++) {
                    (void)alike(CODE + 2u * k);
                }
                CHECK_EQ(c->r[0], v);
                CHECK_EQ(c->r[2], v);
                CHECK_EQ(get(there, 4u), v);
                CHECK_EQ(get(there ^ 0x3000u, 4u), turn);
            }
        }
    }
    /* one that lets both through, or nothing, takes no page's quickness away */
    for (uint32_t which = 0u; which < 4u; which++) {
        static const uint32_t k[2] = {0x00008177u, 0x00000277u};
        m68k_cpu_t *const c = mapped(false);

        for (uint32_t i = 0u; i < 3u; i++) {
            put(CODE + 2u * i, 2u, k_code[i]);
        }
        (void)m68030_mmu_set(c, ((which & 1u) == 0u) ? 0x0800u : 0x0C00u, k[which >> 1]);
        c->r[8] = 0x5010u;
        for (uint32_t turn = 0u; turn < 3u; turn++) {
            const uint64_t called = m68k_ir_get_stats()->called;

            for (uint32_t i = 0u; i < 3u; i++) {
                CHECK(alike(CODE + 2u * i));
            }
            if (M68K_DTLB && turn == 2u) {
                CHECK_EQ(m68k_ir_get_stats()->called - called, 0u);
            }
        }
    }
}

/* What is relative to the pc is the program's, and so is a constant, where the
 * program's space is not data's: here page 6 is 5000 to the one and 6000 to
 * the other. */
static void test_apart(void)
{
    static const insn_t k[] = {
        {"move.l (%pc,0x100),%d0", 2u, {0x203Au, 0x0100u}},
        {"movem.l (%pc,0x100),%d0-%d1", 3u, {0x4CFAu, 0x0003u, 0x0100u}},
        {"fmove.d (%pc,0x100),%fp0", 3u, {0xF23Au, 0x5400u, 0x0100u}},
        {"0xF23A: fmovem.x (%pc,0x100),%fp0", 3u, {0xF23Au, 0xD080u, 0x00FCu}},
        {"fmove.d #0x4008000000000000,%fp1", 6u, {0xF23Cu, 0x5480u, 0x4008u, 0u, 0u, 0u}},
    };
    static const struct {
        bool by_code;
        uint16_t reg;
        uint32_t tt; /* of the supervisor's program, or of all */
        bool apart;
    } how[] = {
        {true, 0x0800u, 0u, true},
        {false, 0x0800u, 0x00008160u, true},
        {false, 0x0C00u, 0x00008160u, true},
        {false, 0x0800u, 0x00008147u, false},
        {false, 0x0C00u, 0x00000160u, false},
    };

    for (uint32_t h = 0u; h < sizeof how / sizeof how[0]; h++) {
        for (uint32_t n = 0u; n < sizeof k / sizeof k[0]; n++) {
            m68k_cpu_t *const c = mapped(how[h].by_code);
            const uint32_t program = how[h].by_code ? 0x5000u : 0x6000u;
            const uint32_t data = (how[h].by_code || !how[h].apart) ? 0x6000u : 0x5000u;

            if (!how[h].by_code) {
                /* the register has the program at 6000, the table data at 5000 */
                put(LEAF(0u, 6u), 4u, 0x5001u);
                (void)m68030_mmu_set(c, how[h].reg, how[h].tt);
                if (!how[h].apart) {
                    put(LEAF(0u, 6u), 4u, 0x6001u);
                }
            }
            (void)code(program, &k[n]);
            /* 3.0 here and 2.0 there, but where the code is here */
            for (uint32_t i = 0u; i < 0x200u; i += 8u) {
                if (i >= 0x40u) {
                    put(program + i, 4u, 0x40080000u);
                    put(program + i + 4u, 4u, 0u);
                }
                if (data != program) {
                    put(data + i + ((i < 0x40u) ? 4u : 0u), 4u, 0x40000000u);
                    put(data + i + ((i < 0x40u) ? 8u : 4u), 4u, 0u);
                }
            }
            for (uint32_t turn = 0u; turn < 2u; turn++) {
                const bool all = alike(0x6000u);

                CHECK_EQ(c->pc, 0x6000u + 2u * k[n].n);
                if (how[h].apart) {
                    CHECK_EQ(all, false);
                } else {
                    CHECK(all);
                }
            }
            if (n == 4u) {
                CHECK_EQ(c->ext.fpu.fp[1].man >> 32, 0xC0000000u);
            }
        }
    }
}

/* Where a block stops for a deadline, wherever that is: no instruction starts
 * at one or after it, whoever does it and however long it may take. */
static void test_deadlines(void)
{
    static const struct {
        insn_t i;
        uint32_t on;
    } k[] = {
        {{"movem.l %d0-%d7/%a0-%a6,(%a2)", 2u, {0x48D2u, 0x7FFFu}}, ALL},
        {{"fmovem.x %d0,(%a2)", 2u, {0xF212u, 0xF800u}}, ALL},
        {{"fmove.p (%a2),%fp1", 2u, {0xF212u, 0x4C80u}}, M020 | M030},
        {{"fmove.p %fp1,(%a2){#5}", 2u, {0xF212u, 0x6C85u}}, M020 | M030},
        {{"fsqrt.x %fp1", 2u, {0xF200u, 0x0484u}}, ALL},
        {{"fdiv.x (%a2),%fp1", 2u, {0xF212u, 0x48A0u}}, ALL},
        {{"fmovem.x (%a2),%fp0-%fp7", 2u, {0xF212u, 0xD0FFu}}, ALL},
        {{"fadd.d #5,%fp1", 6u, {0xF23Cu, 0x54A2u, 0x4014u, 0u, 0u, 0u}}, ALL},
        {{"cpusha %bc", 1u, {0xF4F8u}}, M040},
        {{"movec %d1,%cacr", 2u, {0x4E7Bu, 0x1002u}}, M020 | M030},
    };

    m68k_ir_set_block_most(0u);
    for (uint32_t m = 0u; m < 3u; m++) {
        for (uint32_t n = 0u; n < sizeof k / sizeof k[0]; n++) {
            uint32_t did[2] = {0u, 0u};

            if ((k[n].on & (1u << m)) == 0u) {
                continue;
            }
            (void)fresh(k_model[m]);
            m68k_backend_jit.reset((emu_cpu_t *)(void *)&g_cpu);
            memory();
            {
                uint32_t at = CODE;

                for (uint32_t i = 0u; i < 3u; i++) {
                    put(at, 2u, 0x5283u); /* addq.l #1,d3 */
                    at = code(at + 2u, &k[n].i);
                }
                for (uint32_t i = 0u; i < 40u; i++) {
                    put(at + 2u * i, 2u, 0x5283u);
                }
                put(at + 80u, 2u, 0x60FEu); /* bra to itself */
            }
            memcpy(g_was, g_ram, sizeof g_was);
            for (uint32_t due = 1u; did[0] < 40u; due++) {
                seen_t want;
                seen_t have;

                did[0] = 0u;
                for (uint32_t which = 0u; which < 2u; which++) {
                    memcpy(g_ram, g_was, sizeof g_ram);
                    registers(0u);
                    g_cpu.r[0] = 0xFFu;
                    g_cpu.r[1] = 0u;
                    g_cpu.timed = true;
                    g_cpu.deadline = g_cpu.cycles + due;
                    if (which == 0u) {
                        do {
                            uint32_t one = 0u;

                            (void)m68020_run(&g_cpu, 1u, &one);
                            did[0] += one;
                        } while (did[0] < 40u && g_cpu.cycles < g_cpu.deadline);
                        look(&want);
                    } else {
                        (void)m68k_backend_jit.run((emu_cpu_t *)(void *)&g_cpu, 40u, &did[1]);
                        look(&have);
                    }
                }
                CHECK_EQ(did[0], did[1]);
                CHECK_EQ(want.pc, have.pc);
                CHECK_EQ(want.cycles, have.cycles);
                CHECK(due < 20000u);
            }
        }
    }
    m68k_ir_set_block_most(1u);
}

/* ------------------------------------------------------------------ */
/* Waiting for a device                                                */
/* ------------------------------------------------------------------ */

#define SLOW 0x60000u

static uint32_t g_turns; /* how often it is asked before it says yes */

static emu_fault_t slow_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    (void)ctx;
    (void)off;
    (void)size;
    g_reads++;
    *out = (g_reads % g_turns == 0u) ? 0x80u : 0u;
    return EMU_FAULT_NONE;
}

/* From CODE to a moment, by one or the other. */
static void until(uint32_t which, uint32_t due, seen_t *s)
{
    memcpy(g_ram, g_was, sizeof g_ram);
    registers(0u);
    g_cpu.r[8] = SLOW;
    g_cpu.retired = 0u;
    g_reads = 0u;
    g_cpu.timed = true;
    g_cpu.deadline = g_cpu.cycles + due;
    while (g_cpu.cycles < g_cpu.deadline) {
        uint32_t did = 0u;

        if (which == 0u) {
            (void)m68020_run(&g_cpu, 1u, &did);
        } else {
            (void)m68k_backend_jit.run((emu_cpu_t *)(void *)&g_cpu, 1000u, &did);
        }
    }
    look(s);
}

/*
 * A loop that asks a device until it says yes, and one that asks it once a
 * turn and works: the same, to the period, wherever it is stopped; the first
 * is left to the interpreter, some turns at a time, and of the second no more
 * than the instruction that asks.
 */
static void test_waiting(void)
{
    static const emu_dev_ops_t k_slow = {slow_read, dev_write, NULL};
    const m68k_ir_stats_t *const stats = m68k_ir_get_stats();

    m68k_ir_set_block_most(0u);
    for (uint32_t m = 0u; m < 3u; m++) {
        for (uint32_t work = 0u; work <= 300u; work += 300u) {
            m68k_ir_stats_t before;
            uint32_t at = CODE + 4u;
            seen_t want;
            seen_t have;
            uint32_t reads;
            uint64_t retired;

            (void)fresh(k_model[m]);
            CHECK(emu_bus_add_mmio(&g_bus, "slow", SLOW, 0x100u, &k_slow, NULL));
            m68k_backend_jit.reset((emu_cpu_t *)(void *)&g_cpu);
            put(CODE, 2u, 0x4A10u); /* tst.b (a0) */
            put(CODE + 2u, 2u, (work == 0u) ? 0x6AFCu : 0x4E71u); /* bpl to it, or nop */
            for (uint32_t i = 0u; i < work; i++, at += 2u) {
                put(at, 2u, 0x5280u); /* addq.l #1,d0 */
            }
            put(at, 2u, 0x5281u); /* addq.l #1,d1 */
            put(at + 2u, 2u, 0x6000u); /* bra to the start */
            put(at + 4u, 2u, CODE - (at + 4u));
            memcpy(g_was, g_ram, sizeof g_was);
            g_turns = 500u;
            for (uint32_t n = 0u; n < 40u; n++) {
                const uint32_t due = 1u + draw((n < 20u) ? 300u : 20000u);

                until(0u, due, &want);
                reads = g_reads;
                retired = g_cpu.retired;
                until(1u, due, &have);
                CHECK(memcmp(&want, &have, sizeof want) == 0);
                CHECK_EQ(g_reads, reads);
                CHECK_EQ64(g_cpu.retired, retired);
            }
            before = *stats;
            until(1u, 100000u, &have);
            reads = g_reads;
            CHECK(reads > 100u);
            if (work == 0u) {
                CHECK((stats->whole - before.whole) * 20u < reads);
            } else {
                /* or one more, the run before having ended just there */
                CHECK(stats->whole_insns - before.whole_insns - reads <= 1u);
                CHECK_EQ64(stats->whole - before.whole, reads);
            }
        }
    }
    m68k_ir_set_block_most(1u);
}

void test_m68020_ir(void)
{
    const uint32_t hot = emu_jit_hot_threshold();

    CHECK(m68k_backend_jit.init((emu_cpu_t *)(void *)&g_cpu));
    emu_jit_set_hot_threshold(1u);
    m68k_ir_set_block_most(1u);
    test_ordinary();
    test_every_word();
    test_store_ahead();
    test_mapped_fetch();
    test_two_users();
    test_many_pages();
    test_data_moves();
    test_two_modes();
    test_one_way();
    test_apart();
    test_deadlines();
    test_waiting();
    m68k_ir_set_block_most(0u);
    emu_jit_set_hot_threshold(hot);
}

#else

void test_m68020_ir(void) {}

#endif
