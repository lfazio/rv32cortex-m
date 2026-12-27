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
                if (turn != 0u) {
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
    const uint32_t gen = g_cpu.jit_gen;
    const bool on = g_cpu.code.on;

    g_cpu = g_start;
    g_cpu.jit_gen = gen;
    g_cpu.code.on = on;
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

static void test_every_word(void)
{
    for (uint32_t m = 0u; m < 3u; m++) {
        sweep(k_model[m], 0x10000u, any_first, one_register);
        sweep(k_model[m], 0x4000u, any_command, any_unit);
        sweep(k_model[m], 0x800u, any_condition, each_state);
    }
}

/* A store of the unit's over the instruction after it, which has been
 * translated. */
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

            m68k_backend_jit.reset((emu_cpu_t *)(void *)c);
            registers(0u);
            next = code(CODE, &k[n]);
            put(next, 2u, 0x7001u);
            c->pc = next;
            CHECK_EQ(translated(), 1u);
            CHECK_EQ(c->r[0], 1u);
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

void test_m68020_ir(void)
{
    const uint32_t hot = emu_jit_hot_threshold();

    CHECK(m68k_backend_jit.init((emu_cpu_t *)(void *)&g_cpu));
    emu_jit_set_hot_threshold(1u);
    m68k_ir_set_block_most(1u);
    test_ordinary();
    test_every_word();
    test_store_ahead();
    m68k_ir_set_block_most(0u);
    emu_jit_set_hot_threshold(hot);
}

#else

void test_m68020_ir(void) {}

#endif
