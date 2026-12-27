/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_m68040_fpu.c - the floating-point unit of a 68040 where it is not a
 * 68882: what it leaves to software, when it says so, and the frame it says
 * it in.
 *
 * What an instruction computes is tests/m68k-check/fpsp.py's to ask, which
 * gives this unit the software it was made with. The expected values here are
 * the MC68040 User's Manual's: the frames of figure 9-10 with table 9-16 for
 * what is in them, the times of section 10.7.3, and the exceptions of 9.7.
 */

#include "m68k_bench.h"

#include "../../src/frontend/m68k/m68040_fpu.h"

#define STATE 0x5000u

typedef struct {
    uint32_t w[3];
} x_t;

#define ONE {{0x3FFF0000u, 0x80000000u, 0u}}
#define TWO {{0x40000000u, 0x80000000u, 0u}}
#define NOUGHT {{0u, 0u, 0u}}
#define GREATEST {{0x7FFE0000u, 0xFFFFFFFFu, 0xFFFFFFFFu}}

/* A frame by the manual's names: what is not named is nought. */
typedef struct {
    uint32_t cmd3; /* CMDREG3B, in the upper half of its long word         */
    uint32_t why;  /* the exceptions, which the manual does not draw and
                    * the package reads (fpsp.h, NMNEXC and NMCEXC)        */
    uint32_t stag; /* STAG and the write-back's three bits                 */
    uint32_t cmd1;
    uint32_t dtag; /* DTAG and WBTE15                                      */
    uint32_t e;    /* E1, E3, T                                            */
    x_t fptemp, etemp, wbtemp;
} state_t;

/* The word at $44 or $14, and at $3C or $0C: the type, and bit 15 of the
 * exponent, which is set for one below 4000H. */
#define SMALL 0x10000000u
#define ZERO (0x20000000u | SMALL)
#define NAN_TAG 0x60000000u
#define DENORMAL (0x80000000u | SMALL)
#define DENORMAL_SD (0xA0000000u | SMALL)
#define WB_SMALL 0x00100000u
#define GUARD 0x02000000u
#define ROUND 0x01000000u
#define STICKY 0x00800000u
#define E1 0x04000000u
#define E3 0x02000000u
#define UNDONE 0x00200000u /* the package's U: an instruction left to it */
#define POST 0x00100000u
#define N_OVFL 0x00400000u
#define N_UNFL 0x00200000u
#define C_TYPE 0x00100000u
#define C_SNAN 0x00080000u
#define C_OPERR 0x00040000u
#define C_OVFL 0x00020000u
#define C_UNFL 0x00010000u

typedef enum { IDLE = 1, SHORT = 13, BUSY = 25 } words_t;

static const insn_t k_fsave = {"fsave 0x5000", 2u, {0xF338u, 0x5000u}};
static const insn_t k_frestore = {"frestore 0x5000", 2u, {0xF378u, 0x5000u}};
static const insn_t k_fnop = {"fnop", 2u, {0xF280u, 0x0000u}};
static const insn_t k_add = {"fadd.x %fp1,%fp2", 2u, {0xF200u, 0x0522u}};

/* One instruction and nothing else, wherever the processor is. */
static void make(const insn_t *i)
{
    (void)code(g_cpu.pc, i);
    CHECK_EQ(go(1u), 1u);
}

static void check_state(words_t size, const state_t *s, uint32_t fpsr, uint32_t fpiar)
{
    uint32_t w[25] = {0};
    /* the short frame is the busy one's end: from $34 on */
    const uint32_t first = (size == BUSY) ? 0u : 12u;

    w[0x18 / 4] = s->wbtemp.w[0];
    w[0x1C / 4] = s->wbtemp.w[1];
    w[0x20 / 4] = s->wbtemp.w[2];
    w[0x24 / 4] = fpsr;
    w[0x28 / 4] = fpiar;
    w[0x34 / 4] = s->cmd3 << 16;
    w[0x38 / 4] = s->why;
    w[0x3C / 4] = s->stag;
    w[0x40 / 4] = s->cmd1 << 16;
    w[0x44 / 4] = s->dtag;
    w[0x48 / 4] = s->e;
    for (uint32_t i = 0u; i < 3u; i++) {
        w[0x4C / 4 + i] = s->fptemp.w[i];
        w[0x58 / 4 + i] = s->etemp.w[i];
    }
    CHECK_EQ(get(STATE, 4u), (size == BUSY) ? 0x41600000u : 0x41300000u);
    for (uint32_t i = 1u; i < (uint32_t)size; i++) {
        CHECK_EQ(get(STATE + 4u * i, 4u), w[first + i]);
        if (get(STATE + 4u * i, 4u) != w[first + i]) {
            printf("  at $%02X\n", (unsigned)(4u * i));
        }
    }
    CHECK_EQ(get(STATE + 4u * (uint32_t)size, 4u), 0xA5A5A5A5u);
}

static m68k_cpu_t *with(x_t fp1, x_t fp2, uint32_t fpcr)
{
    m68k_cpu_t *const c = fresh(M68K_MODEL_68040);

    memset(&g_ram[STATE], 0xA5, 0x100u);
    memset(&g_ram[ISP - 0x40u], 0xA5, 0x80u);
    m68k_fpu_set_reg(&c->ext.fpu, 1u, fp1.w);
    m68k_fpu_set_reg(&c->ext.fpu, 2u, fp2.w);
    m68k_fpu_set_control(&c->ext.fpu, 4u, fpcr);
    c->r[M68K_A0] = DATA;
    return c;
}

/* An exception's frame at the top of the stack. */
static void check_exception(uint32_t vector, uint32_t format, uint32_t pc, uint32_t at)
{
    const uint32_t sp = ISP - ((format == 0u) ? 8u : 12u);

    CHECK_EQ(g_cpu.pc, HANDLER(vector));
    CHECK_EQ(g_cpu.r[M68K_SP], sp);
    CHECK_EQ(get(sp, 2u), 0x2000u);
    CHECK_EQ(get(sp + 2u, 4u), pc);
    CHECK_EQ(get(sp + 6u, 2u), (format << 12) | (4u * vector));
    if (format != 0u) {
        CHECK_EQ(get(sp + 8u, 4u), at);
    }
    CHECK_EQ(get(sp - 4u, 4u), 0xA5A5A5A5u);
}

static void check_reg(uint32_t n, const x_t *x)
{
    uint32_t w[3];

    m68k_fpu_get_reg(&g_cpu.ext.fpu, n, w);
    CHECK_EQ(w[0], x->w[0]);
    CHECK_EQ(w[1], x->w[1]);
    CHECK_EQ(w[2], x->w[2]);
}

/*
 * An exception of an arithmetic instruction waits for the next one that is
 * floating point, and goes on doing so: FNOP is refused, the frame is taken
 * and given back, and the FNOP that is made again is refused again. One whose
 * bits are cleared in between is not.
 */
static void test_waiting(void)
{
    static const struct {
        insn_t i;
        x_t fp1, fp2;
        uint32_t fpcr;
        uint32_t data[3]; /* at (a0) */
        uint32_t vector;
        words_t size;
        uint32_t fpsr;
        x_t after; /* fp2 */
        state_t s;
    } k[] = {
        /* The greatest there is twice: one more binary place than it has. */
        {{"fadd.x %fp1,%fp2", 2u, {0xF200u, 0x0522u}},
         GREATEST, GREATEST, 0u, {0u, 0u, 0u}, 53u, BUSY, 0x00001048u, GREATEST,
         {.cmd3 = 0x0112u, .why = N_OVFL, .cmd1 = 0x0522u, .e = E3,
          .etemp = GREATEST, .fptemp = GREATEST,
          .wbtemp = {{0x7FFF0000u, 0xFFFFFFFFu, 0xFFFFFFFFu}}}},
        /* Its mantissa is rounded to where it was going, here a single. */
        {{"fsmul.x %fp1,%fp2", 2u, {0xF200u, 0x0563u}},
         {{0x406F0000u, 0xFFFFFFFFu, 0u}}, {{0xC06F0000u, 0x80000000u, 0u}}, 0u, {0u, 0u, 0u},
         53u, BUSY, 0x00001248u, {{0xC06F0000u, 0x80000000u, 0u}},
         {.cmd3 = 0x0153u, .why = N_OVFL, .cmd1 = 0x0563u, .e = E3,
          .etemp = {{0x406F0000u, 0xFFFFFFFFu, 0u}},
          .fptemp = {{0xC06F0000u, 0x80000000u, 0u}},
          .wbtemp = {{0xC0E00000u, 0x80000000u, 0u}}}},
        /* 1.5 2^-100 by (1 + 2^-63) 2^-40: a half of the last place over. */
        {{"fsmul.x %fp1,%fp2", 2u, {0xF200u, 0x0563u}},
         {{0x3F9B0000u, 0xC0000000u, 0u}}, {{0x3FD70000u, 0x80000000u, 1u}}, 0u, {0u, 0u, 0u},
         51u, BUSY, 0x00000A28u, {{0x3FD70000u, 0x80000000u, 1u}},
         {.cmd3 = 0x0153u, .why = N_UNFL, .stag = SMALL | GUARD, .cmd1 = 0x0563u,
          .dtag = SMALL | WB_SMALL, .e = E3,
          .etemp = {{0x3F9B0000u, 0xC0000000u, 0u}},
          .fptemp = {{0x3FD70000u, 0x80000000u, 1u}},
          .wbtemp = {{0x3F730000u, 0xC0000000u, 1u}}}},
        /* And double, by the other bit that forces it: inexact too, being
         * no double, for all that the fraction is 1 (9.7.7). */
        {{"fddiv.x %fp1,%fp2", 2u, {0xF200u, 0x0564u}},
         {{0x7BFF0000u, 0x80000000u, 0u}}, ONE, 0u, {0u, 0u, 0u},
         51u, BUSY, 0x00000A28u, ONE,
         {.cmd3 = 0x0170u, .why = N_UNFL, .cmd1 = 0x0564u, .dtag = SMALL | WB_SMALL, .e = E3,
          .etemp = {{0x7BFF0000u, 0x80000000u, 0u}}, .fptemp = ONE,
          .wbtemp = {{0x03FF0000u, 0x80000000u, 0u}}}},
        /* Below what fifteen bits of exponent are: it has gone round. */
        {{"fmul.x %fp1,%fp2", 2u, {0xF200u, 0x0523u}},
         {{0x00010000u, 0x80000000u, 0u}}, {{0x80010000u, 0xC0000000u, 0u}}, 0u, {0u, 0u, 0u},
         51u, BUSY, 0x00000A28u, {{0x80010000u, 0xC0000000u, 0u}},
         {.cmd3 = 0x0113u, .why = N_UNFL, .stag = SMALL, .cmd1 = 0x0523u,
          .dtag = SMALL | WB_SMALL, .e = E3,
          .etemp = {{0x00010000u, 0x80000000u, 0u}},
          .fptemp = {{0x80010000u, 0xC0000000u, 0u}},
          .wbtemp = {{0xC0030000u, 0xC0000000u, 0u}}}},
        /* Inexact, which the register has and the program has asked for. */
        {{"fadd.x %fp1,%fp2", 2u, {0xF200u, 0x0522u}},
         {{0x3FB90000u, 0x80000000u, 0u}}, ONE, 0x200u, {0u, 0u, 0u},
         49u, BUSY, 0x00000208u, ONE,
         {.cmd3 = 0x0112u, .stag = SMALL | STICKY, .cmd1 = 0x0522u, .dtag = SMALL | WB_SMALL,
          .e = E3, .etemp = {{0x3FB90000u, 0x80000000u, 0u}}, .fptemp = ONE, .wbtemp = ONE}},
        /* A root's code is not its instruction's: 5, and 21H of it. */
        {{"fsqrt.x %fp1,%fp2", 2u, {0xF200u, 0x0504u}},
         TWO, ONE, 0x200u, {0u, 0u, 0u}, 49u, BUSY, 0x00000208u,
         {{0x3FFF0000u, 0xB504F333u, 0xF9DE6484u}},
         {.cmd3 = 0x0121u, .stag = ROUND | STICKY, .cmd1 = 0x0505u, .dtag = SMALL | WB_SMALL,
          .e = E3, .etemp = TWO, .fptemp = ONE,
          .wbtemp = {{0x3FFF0000u, 0xB504F333u, 0xF9DE6484u}}}},
        /* A move is the conversion unit's: the result is in FPTEMP, and the
         * sign of what it is from is the result's. */
        {{"fsmove.x %fp1,%fp2", 2u, {0xF200u, 0x0540u}},
         {{0x40C70000u, 0xFFFFFFFFu, 0xFFFFFFFFu}}, ONE, 0u, {0u, 0u, 0u},
         53u, SHORT, 0x00001248u, ONE,
         {.why = C_OVFL, .cmd1 = 0x0540u, .e = E1,
          .etemp = {{0x40C70000u, 0xFFFFFFFFu, 0xFFFFFFFFu}},
          .fptemp = {{0x40C80000u, 0x80000000u, 0u}}}},
        {{"fdneg.x %fp1,%fp2", 2u, {0xF200u, 0x055Eu}},
         {{0x3BF00000u, 0xC0000000u, 1u}}, ONE, 0u, {0u, 0u, 0u},
         51u, SHORT, 0x00000A28u, ONE,
         {.why = C_UNFL, .stag = SMALL, .cmd1 = 0x055Eu, .dtag = SMALL, .e = E1,
          .etemp = {{0xBBF00000u, 0xC0000000u, 1u}},
          .fptemp = {{0xBBF00000u, 0xC0000000u, 1u}}}},
        {{"fsabs.x %fp1,%fp2", 2u, {0xF200u, 0x0558u}},
         {{0xBFFF0000u, 0x80000000u, 1u}}, TWO, 0x200u, {0u, 0u, 0u},
         49u, SHORT, 0x00000208u, ONE,
         {.stag = SMALL, .cmd1 = 0x0558u, .dtag = SMALL, .e = E1,
          .etemp = {{0x3FFF0000u, 0x80000000u, 1u}},
          .fptemp = {{0x3FFF0000u, 0x80000000u, 1u}}}},
        /* The three that are only so if they are asked for. */
        {{"fadd.x %fp1,%fp2", 2u, {0xF200u, 0x0522u}},
         {{0x7FFF0000u, 0x80000000u, 1u}}, ONE, 0x4000u, {0u, 0u, 0u},
         54u, SHORT, 0x01004080u, ONE,
         {.why = C_SNAN, .stag = NAN_TAG, .cmd1 = 0x0522u, .dtag = SMALL, .e = E1,
          .etemp = {{0x7FFF0000u, 0x80000000u, 1u}}, .fptemp = ONE}},
        {{"fcmp.x %fp1,%fp2", 2u, {0xF200u, 0x0538u}},
         ONE, {{0xFFFF0000u, 0x00000000u, 1u}}, 0x4000u, {0u, 0u, 0u},
         54u, SHORT, 0x09004080u, {{0xFFFF0000u, 0x00000000u, 1u}},
         {.why = C_SNAN, .stag = SMALL, .cmd1 = 0x0538u, .dtag = NAN_TAG, .e = E1,
          .etemp = ONE, .fptemp = {{0xFFFF0000u, 0x00000000u, 1u}}}},
        {{"fdiv.x %fp1,%fp2", 2u, {0xF200u, 0x0520u}},
         NOUGHT, NOUGHT, 0x2000u, {0u, 0u, 0u}, 52u, SHORT, 0x01002080u, NOUGHT,
         {.why = C_OPERR, .stag = ZERO, .cmd1 = 0x0520u, .dtag = ZERO, .e = E1}},
        {{"fdiv.x %fp1,%fp2", 2u, {0xF200u, 0x0520u}},
         {{0x80000000u, 0u, 0u}}, ONE, 0x400u, {0u, 0u, 0u}, 50u, SHORT, 0x0A000410u, ONE,
         {.stag = ZERO, .cmd1 = 0x0520u, .dtag = SMALL, .e = E1,
          .etemp = {{0x80000000u, 0u, 0u}}, .fptemp = ONE}},
        /* Where the third bit past the last place is the only one set: it is
         * neither the guard nor the round. */
        {{"fmul.x %fp1,%fp2", 2u, {0xF200u, 0x0523u}},
         {{0x3FFF0000u, 0x80000000u, 1u}}, {{0x3FFF0000u, 0x90000000u, 0u}}, 0x200u,
         {0u, 0u, 0u}, 49u, BUSY, 0x00000208u, {{0x3FFF0000u, 0x90000000u, 1u}},
         {.cmd3 = 0x0113u, .stag = SMALL | STICKY, .cmd1 = 0x0523u, .dtag = SMALL | WB_SMALL,
          .e = E3, .etemp = {{0x3FFF0000u, 0x80000000u, 1u}},
          .fptemp = {{0x3FFF0000u, 0x90000000u, 0u}},
          .wbtemp = {{0x3FFF0000u, 0x90000000u, 1u}}}},
        /* 4000H is not below 4000H. */
        {{"fadd.x %fp1,%fp2", 2u, {0xF200u, 0x0522u}},
         {{0x3FB90000u, 0x80000000u, 0u}}, TWO, 0x200u, {0u, 0u, 0u},
         49u, BUSY, 0x00000208u, TWO,
         {.cmd3 = 0x0112u, .stag = SMALL | STICKY, .cmd1 = 0x0522u, .e = E3,
          .etemp = {{0x3FB90000u, 0x80000000u, 0u}}, .fptemp = TWO, .wbtemp = TWO}},
        /* The types it does not take, asked for or not: of either operand,
         * from memory in its own format, and packed ones as they come. */
        {{"fadd.x %fp1,%fp2", 2u, {0xF200u, 0x0522u}},
         {{0x00000000u, 0x40000000u, 0u}}, ONE, 0u, {0u, 0u, 0u}, 55u, BUSY, 0u, ONE,
         {.why = C_TYPE, .stag = DENORMAL, .cmd1 = 0x0522u, .dtag = SMALL, .e = E1,
          .etemp = {{0x00000000u, 0x40000000u, 0u}}, .fptemp = ONE}},
        {{"fsub.x %fp1,%fp2", 2u, {0xF200u, 0x0528u}},
         ONE, {{0x43FF0000u, 0u, 1u}}, 0u, {0u, 0u, 0u}, 55u, BUSY, 0u, {{0x43FF0000u, 0u, 1u}},
         {.why = C_TYPE, .stag = SMALL, .cmd1 = 0x0528u, .dtag = 0x80000000u, .e = E1,
          .etemp = ONE, .fptemp = {{0x43FF0000u, 0u, 1u}}}},
        {{"fmul.s (%a0),%fp2", 2u, {0xF210u, 0x4523u}},
         ONE, ONE, 0u, {0x80400001u, 0u, 0u}, 55u, BUSY, 0u, ONE,
         {.why = C_TYPE, .stag = DENORMAL_SD, .cmd1 = 0x4523u, .dtag = SMALL, .e = E1,
          .etemp = {{0x80000000u, 0x40000100u, 0u}}, .fptemp = ONE}},
        {{"fmove.d (%a0),%fp2", 2u, {0xF210u, 0x5500u}},
         ONE, ONE, 0u, {0x80012345u, 0x6789ABCDu, 0u}, 55u, BUSY, 0u, ONE,
         {.why = C_TYPE, .stag = DENORMAL_SD, .cmd1 = 0x5500u, .dtag = SMALL, .e = E1,
          .etemp = {{0x80000000u, 0x091A2B3Cu, 0x4D5E6800u}}, .fptemp = ONE}},
        /* the greatest bit of a fraction alone, and the least */
        {{"fmul.s (%a0),%fp2", 2u, {0xF210u, 0x4523u}},
         ONE, ONE, 0u, {0x00400000u, 0u, 0u}, 55u, BUSY, 0u, ONE,
         {.why = C_TYPE, .stag = DENORMAL_SD, .cmd1 = 0x4523u, .dtag = SMALL, .e = E1,
          .etemp = {{0u, 0x40000000u, 0u}}, .fptemp = ONE}},
        {{"fmul.s (%a0),%fp2", 2u, {0xF210u, 0x4523u}},
         ONE, ONE, 0u, {0x80010001u, 0u, 0u}, 55u, BUSY, 0u, ONE,
         {.why = C_TYPE, .stag = DENORMAL_SD, .cmd1 = 0x4523u, .dtag = SMALL, .e = E1,
          .etemp = {{0x80000000u, 0x01000100u, 0u}}, .fptemp = ONE}},
        {{"fmove.d (%a0),%fp2", 2u, {0xF210u, 0x5500u}},
         ONE, ONE, 0u, {0x00080000u, 0u, 0u}, 55u, BUSY, 0u, ONE,
         {.why = C_TYPE, .stag = DENORMAL_SD, .cmd1 = 0x5500u, .dtag = SMALL, .e = E1,
          .etemp = {{0u, 0x40000000u, 0u}}, .fptemp = ONE}},
        {{"fmove.d (%a0),%fp2", 2u, {0xF210u, 0x5500u}},
         ONE, ONE, 0u, {0x80000000u, 1u, 0u}, 55u, BUSY, 0u, ONE,
         {.why = C_TYPE, .stag = DENORMAL_SD, .cmd1 = 0x5500u, .dtag = SMALL, .e = E1,
          .etemp = {{0x80000000u, 0u, 0x800u}}, .fptemp = ONE}},
        {{"fadd.p (%a0),%fp2", 2u, {0xF210u, 0x4D22u}},
         ONE, ONE, 0u, {0x40010003u, 0x12345678u, 0x9ABCDEF0u}, 55u, BUSY, 0u, ONE,
         {.why = C_TYPE, .cmd1 = 0x4D22u, .dtag = SMALL, .e = E1,
          .etemp = {{0u, 0x12345678u, 0x9ABCDEF0u}}, .fptemp = {{0u, 0u, 0x40010003u}}}},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        const int before = g_failures;
        m68k_cpu_t *const c = with(k[n].fp1, k[n].fp2, k[n].fpcr);
        const uint32_t next = CODE + 2u * k[n].i.n;

        for (uint32_t i = 0u; i < 3u; i++) {
            put(DATA + 4u * i, 4u, k[n].data[i]);
        }
        make(&k[n].i);
        CHECK_EQ(c->pc, next); /* nothing yet, nor of what is not its own */
        put(next, 2u, 0x4E71u);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, next + 2u);
        CHECK_EQ(m68k_fpu_get_control(&c->ext.fpu, 2u), k[n].fpsr);
        CHECK_EQ(m68k_fpu_get_control(&c->ext.fpu, 1u), CODE);
        check_reg(2u, &k[n].after);
        make(&k_fnop);
        check_exception(k[n].vector, 0u, next + 2u, 0u);
        make(&k_fsave);
        check_state(k[n].size, &k[n].s, k[n].fpsr, CODE);

        /* taken away, it is not reported */
        c->pc = next + 2u;
        c->r[M68K_SP] = ISP;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, next + 6u);
        /* given back, it is, and as it was: the low half of the first long
         * word says nothing */
        put(STATE + 2u, 2u, 0xFFFFu);
        make(&k_frestore);
        make(&k_fnop);
        check_exception(k[n].vector, 0u, next + 10u, 0u);
        memset(&g_ram[STATE], 0xA5, 0x100u);
        make(&k_fsave);
        check_state(k[n].size, &k[n].s, k[n].fpsr, CODE);
        /* unless what it was has been cleared */
        put(STATE + ((k[n].size == BUSY) ? 0x48u : 0x18u), 1u, 0u);
        c->r[M68K_SP] = ISP;
        make(&k_frestore);
        make(&k_fnop);
        CHECK_EQ(c->r[M68K_SP], ISP);
        if (g_failures != before) {
            printf("  `%s`, row %u\n", k[n].i.what, n);
        }
    }
}

/* What it has no hardware for: at once, the operand fetched and its address
 * in the frame, the pc past it. */
static void test_missing(void)
{
    static const struct {
        insn_t i;
        uint32_t at;
        uint32_t a0;
        state_t s;
    } k[] = {
        {{"fsin.x %fp1,%fp2", 2u, {0xF200u, 0x050Eu}}, 0u, DATA,
         {.stag = SMALL, .cmd1 = 0x050Eu, .e = UNDONE, .etemp = ONE, .fptemp = TWO}},
        {{"fmod.x (%a0)+,%fp2", 2u, {0xF218u, 0x4921u}}, DATA, DATA + 12u,
         {.cmd1 = 0x4921u, .e = UNDONE, .fptemp = TWO,
          .etemp = {{0xC0050000u, 0x81234567u, 0x89ABCDEFu}}}},
        {{"fetox.p (%a0),%fp2", 2u, {0xF210u, 0x4D10u}}, DATA, DATA,
         {.cmd1 = 0x4D10u, .e = E1 | UNDONE, .fptemp = {{0u, 0u, 0xC0050000u}},
          .etemp = {{0u, 0x81234567u, 0x89ABCDEFu}}}},
        {{"fint.w -(%a0),%fp2", 2u, {0xF220u, 0x5101u}}, DATA - 2u, DATA - 2u,
         {.cmd1 = 0x5101u, .e = UNDONE, .fptemp = TWO,
          .etemp = {{0x400D0000u, 0xFFFE0000u, 0u}}}},
        {{"fmovecr #0x32,%fp2", 2u, {0xF200u, 0x5D32u}}, 0u, DATA,
         {.stag = 0x20000000u, .cmd1 = 0x5D32u, .e = UNDONE, .fptemp = TWO}},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        const int before = g_failures;
        const x_t one = ONE;
        const x_t two = TWO;
        m68k_cpu_t *const c = with(one, two, 0xFF00u);

        put(DATA - 2u, 2u, 0x7FFFu);
        put(DATA, 4u, 0xC0050000u);
        put(DATA + 4u, 4u, 0x81234567u);
        put(DATA + 8u, 4u, 0x89ABCDEFu);
        m68k_fpu_set_control(&c->ext.fpu, 2u, 0x0F55FFF8u);
        make(&k[n].i);
        check_exception(11u, 2u, CODE + 4u, k[n].at);
        CHECK_EQ(c->r[M68K_A0], k[n].a0);
        CHECK_EQ(m68k_fpu_get_control(&c->ext.fpu, 2u), 0x0F5500F8u);
        CHECK_EQ(m68k_fpu_get_control(&c->ext.fpu, 1u), CODE);
        check_reg(2u, &two);
        make(&k_fsave);
        check_state(SHORT, &k[n].s, 0u, 0u);
        /* It is not an exception that waits: the next instruction is made. */
        make(&k_frestore);
        make(&k_fnop);
        CHECK_EQ(c->r[M68K_SP], ISP - 12u);
        if (g_failures != before) {
            printf("  `%s`\n", k[n].i.what);
        }
    }
}

/* To memory: the exception is the instruction's own, after it, with its
 * operand's address; and there is no operand but the handler's, except where
 * what is asked for is to be told that it was inexact, or a NaN. */
static void test_stores(void)
{
    static const struct {
        insn_t i;
        x_t fp1;
        uint32_t fpcr;
        uint32_t vector; /* or none */
        words_t size;
        uint32_t fpsr;
        uint32_t at;
        uint32_t data[3];
        state_t s;
    } k[] = {
#define KEPT {0xA5A5A5A5u, 0xA5A5A5A5u, 0xA5A5A5A5u}
        {{"fmove.s %fp1,(%a0)", 2u, {0xF210u, 0x6480u}},
         {{0x40C70000u, 0xFFFFFFFFu, 0xFFFFFFFFu}}, 0u, 53u, SHORT, 0x00001248u, DATA, KEPT,
         {.why = C_OVFL, .cmd1 = 0x6480u, .e = E1 | POST,
          .etemp = {{0x40C70000u, 0xFFFFFFFFu, 0xFFFFFFFFu}},
          .fptemp = {{0x40C80000u, 0x80000000u, 0u}}}},
        {{"fmove.d %fp1,(%a0)", 2u, {0xF210u, 0x7480u}},
         {{0x3BF00000u, 0xC0000000u, 1u}}, 0u, 51u, SHORT, 0x00000A28u, DATA, KEPT,
         {.why = C_UNFL, .stag = SMALL, .cmd1 = 0x7480u, .dtag = SMALL, .e = E1 | POST,
          .etemp = {{0x3BF00000u, 0xC0000000u, 1u}},
          .fptemp = {{0x3BF00000u, 0xC0000000u, 1u}}}},
        {{"fmove.s %fp1,(%a0)", 2u, {0xF210u, 0x6480u}},
         {{0x3FFF0000u, 0x80000000u, 1u}}, 0x200u, 49u, SHORT, 0x00000208u, DATA,
         {0x3F800000u, 0xA5A5A5A5u, 0xA5A5A5A5u},
         {.stag = SMALL, .cmd1 = 0x6480u, .dtag = SMALL, .e = E1 | POST,
          .etemp = {{0x3FFF0000u, 0x80000000u, 1u}},
          .fptemp = {{0x3FFF0000u, 0x80000000u, 1u}}}},
        {{"fmove.s %fp1,(%a0)", 2u, {0xF210u, 0x6480u}},
         {{0x3FFF0000u, 0x80000000u, 1u}}, 0u, 0u, IDLE, 0x00000208u, DATA,
         {0x3F800000u, 0xA5A5A5A5u, 0xA5A5A5A5u}, {0}},
        /* An integer that does not go in, whatever is enabled. */
        {{"fmove.l %fp1,(%a0)", 2u, {0xF210u, 0x6080u}},
         {{0x40270000u, 0x80000000u, 0u}}, 0u, 52u, SHORT, 0x00002080u, DATA, KEPT,
         {.why = C_OPERR, .cmd1 = 0x6080u, .e = E1 | POST,
          .etemp = {{0x40270000u, 0x80000000u, 0u}},
          .fptemp = {{0x40270000u, 0x80000000u, 0u}}}},
        {{"fmove.w %fp1,%d0", 2u, {0xF200u, 0x7080u}},
         {{0x7FFF0000u, 0u, 0u}}, 0u, 52u, SHORT, 0x00002080u, 0u, KEPT,
         {.why = C_OPERR, .stag = 0x40000000u, .cmd1 = 0x7080u, .dtag = 0x40000000u,
          .e = E1 | POST, .etemp = {{0x7FFF0000u, 0u, 0u}}, .fptemp = {{0x7FFF0000u, 0u, 0u}}}},
        /* And the least of each, which does: "erroneous". */
        {{"fmove.l %fp1,(%a0)", 2u, {0xF210u, 0x6080u}},
         {{0xC01E0000u, 0x80000000u, 0u}}, 0u, 52u, SHORT, 0u, DATA, KEPT,
         {.why = C_OPERR, .cmd1 = 0x6080u, .e = E1 | POST,
          .etemp = {{0xC01E0000u, 0x80000000u, 0u}},
          .fptemp = {{0xC0000000u, 0xFFFFFFFFu, 0x80000000u}}}},
        {{"fmove.w %fp1,(%a0)", 2u, {0xF210u, 0x7080u}},
         {{0xC00E0000u, 0x80000000u, 0u}}, 0u, 52u, SHORT, 0u, DATA, KEPT,
         {.why = C_OPERR, .cmd1 = 0x7080u, .e = E1 | POST,
          .etemp = {{0xC00E0000u, 0x80000000u, 0u}},
          .fptemp = {{0xC0000000u, 0xFFFFFFFFu, 0xFFFF8000u}}}},
        {{"fmove.b %fp1,(%a0)", 2u, {0xF210u, 0x7880u}},
         {{0xC0060000u, 0x80000000u, 0u}}, 0u, 52u, SHORT, 0u, DATA, KEPT,
         {.why = C_OPERR, .cmd1 = 0x7880u, .e = E1 | POST,
          .etemp = {{0xC0060000u, 0x80000000u, 0u}},
          .fptemp = {{0xC0000000u, 0xFFFFFFFFu, 0xFFFFFF80u}}}},
        {{"fmove.b %fp1,(%a0)", 2u, {0xF210u, 0x7880u}},
         {{0xC0050000u, 0xFE000000u, 0u}}, 0u, 0u, IDLE, 0u, DATA,
         {0x81A5A5A5u, 0xA5A5A5A5u, 0xA5A5A5A5u}, {0}},
        /* A NaN that signals: always to an integer, or if it is asked for. */
        {{"fmove.b %fp1,(%a0)", 2u, {0xF210u, 0x7880u}},
         {{0x7FFF0000u, 0x91234567u, 1u}}, 0u, 54u, SHORT, 0x00004080u, DATA, KEPT,
         {.why = C_SNAN, .stag = NAN_TAG, .cmd1 = 0x7880u, .dtag = NAN_TAG, .e = E1 | POST,
          .etemp = {{0x7FFF0000u, 0x91234567u, 1u}},
          .fptemp = {{0x7FFF0000u, 0x91234567u, 1u}}}},
        {{"fmove.s %fp1,(%a0)", 2u, {0xF210u, 0x6480u}},
         {{0x7FFF0000u, 0x91234567u, 1u}}, 0u, 0u, IDLE, 0x00004080u, DATA,
         {0x7FD12345u, 0xA5A5A5A5u, 0xA5A5A5A5u}, {0}},
        {{"fmove.x %fp1,(%a0)", 2u, {0xF210u, 0x6880u}},
         {{0x7FFF0000u, 0x91234567u, 1u}}, 0x4000u, 54u, SHORT, 0x00004080u, DATA,
         {0x7FFF0000u, 0xD1234567u, 1u},
         {.why = C_SNAN, .stag = NAN_TAG, .cmd1 = 0x6880u, .dtag = NAN_TAG, .e = E1 | POST,
          .etemp = {{0x7FFF0000u, 0x91234567u, 1u}},
          .fptemp = {{0x7FFF0000u, 0x91234567u, 1u}}}},
        /* What it does not take, and what it does not make. */
        {{"fmove.x %fp1,(%a0)", 2u, {0xF210u, 0x6880u}},
         {{0x00000000u, 0x40000000u, 0u}}, 0u, 55u, BUSY, 0u, DATA, KEPT,
         {.why = C_TYPE, .stag = DENORMAL, .cmd1 = 0x6880u, .e = E1 | POST,
          .etemp = {{0x00000000u, 0x40000000u, 0u}}}},
        {{"fmove.p %fp1,(%a0){#17}", 2u, {0xF210u, 0x6C91u}},
         ONE, 0u, 55u, BUSY, 0u, DATA, KEPT,
         {.why = C_TYPE, .stag = SMALL, .cmd1 = 0x6C91u, .e = E1 | POST, .etemp = ONE}},
        {{"fmove.p %fp1,(%a0){%d1}", 2u, {0xF210u, 0x7C90u}},
         ONE, 0u, 55u, BUSY, 0u, DATA, KEPT,
         {.why = C_TYPE, .stag = SMALL, .cmd1 = 0x7C90u, .e = E1 | POST, .etemp = ONE}},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        const int before = g_failures;
        const x_t one = ONE;
        m68k_cpu_t *const c = with(k[n].fp1, one, k[n].fpcr);

        memset(&g_ram[DATA], 0xA5, 12u);
        c->r[0] = 0x12345678u;
        make(&k[n].i);
        CHECK_EQ(m68k_fpu_get_control(&c->ext.fpu, 2u), k[n].fpsr);
        CHECK_EQ(m68k_fpu_get_control(&c->ext.fpu, 1u), CODE);
        CHECK_EQ(c->r[0], 0x12345678u);
        for (uint32_t i = 0u; i < 3u; i++) {
            CHECK_EQ(get(DATA + 4u * i, 4u), k[n].data[i]);
        }
        if (k[n].vector == 0u) {
            CHECK_EQ(c->pc, CODE + 4u);
            make(&k_fsave);
            CHECK_EQ(get(STATE, 4u), 0x41000000u);
        } else {
            check_exception(k[n].vector, 3u, CODE + 4u, k[n].at);
            make(&k_fsave);
            check_state(k[n].size, &k[n].s, k[n].fpsr, CODE);
        }
        if (g_failures != before) {
            printf("  `%s`, row %u\n", k[n].i.what, n);
        }
    }
}

/* One reported to nobody is taken by the next instruction that can take it,
 * and by none of those that cannot. */
static void test_who_takes_it(void)
{
    static const struct {
        insn_t i;
        bool takes;
    } k[] = {
        {{"fnop", 2u, {0xF280u, 0x0000u}}, true},
        {{"fmove.x %fp3,%fp4", 2u, {0xF200u, 0x0E00u}}, true},
        {{"fmove.x %fp3,(%a0)", 2u, {0xF210u, 0x6980u}}, true},
        {{"fcos.x %fp3,%fp4", 2u, {0xF200u, 0x0E1Du}}, true},
        {{"fst %d0", 2u, {0xF240u, 0x000Fu}}, true},
        {{"fdbf %d0,.", 3u, {0xF248u, 0x0000u, 0xFFFCu}}, true},
        {{"ftrapf", 2u, {0xF27Cu, 0x0000u}}, true},
        {{"fbf .+4", 2u, {0xF280u, 0x0002u}}, true},
        {{"fmovem.x %fp3,(%a0)", 2u, {0xF210u, 0xF010u}}, false},
        {{"fmovem.x (%a0),%fp3", 2u, {0xF210u, 0xD010u}}, false},
        {{"fmove.l %fpsr,(%a0)", 2u, {0xF210u, 0xA800u}}, false},
        {{"fmove.l %d0,%fpiar", 2u, {0xF200u, 0x8400u}}, false},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        const x_t max = GREATEST;
        m68k_cpu_t *const c = with(max, max, 0u);

        make(&k_add);
        make(&k[n].i);
        if (k[n].takes) {
            check_exception(53u, 0u, CODE + 4u, 0u);
        } else {
            CHECK_EQ(c->pc, CODE + 4u + 2u * k[n].i.n);
            make(&k_fnop);
            CHECK_EQ(c->pc, HANDLER(53u));
        }
        if (c->pc != HANDLER(53u)) {
            printf("  `%s`\n", k[n].i.what);
        }
    }
}

/* A null frame until something has been asked of it, which a condition is
 * not (9.8); and what each frame does to what there was. */
static void test_null(void)
{
    static const struct {
        insn_t i;
        bool idle;
    } k[] = {
        {{"fnop", 2u, {0xF280u, 0x0000u}}, false},
        {{"fst %d0", 2u, {0xF240u, 0x000Fu}}, false},
        {{"fdbf %d0,.", 3u, {0xF248u, 0x0000u, 0xFFFCu}}, false},
        {{"ftrapf", 2u, {0xF27Cu, 0x0000u}}, false},
        {{"fmove.x %fp3,%fp4", 2u, {0xF200u, 0x0E00u}}, true},
        {{"fmove.x %fp3,(%a0)", 2u, {0xF210u, 0x6980u}}, true},
        {{"fmovem.x %fp3,(%a0)", 2u, {0xF210u, 0xF010u}}, true},
        {{"fmovem.x (%a0),%fp3", 2u, {0xF210u, 0xD010u}}, true},
        {{"fmove.l %fpsr,(%a0)", 2u, {0xF210u, 0xA800u}}, true},
        {{"fmove.l %d0,%fpiar", 2u, {0xF200u, 0x8400u}}, true},
    };
    static const x_t nan = {{0x7FFF0000u, 0xFFFFFFFFu, 0xFFFFFFFFu}};
    const x_t max = GREATEST;
    m68k_cpu_t *c;

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        c = fresh(M68K_MODEL_68040);
        memset(&g_ram[STATE], 0xA5, 8u);
        c->r[M68K_A0] = DATA;
        make(&k_fsave);
        CHECK_EQ(get(STATE, 4u), 0u);
        CHECK_EQ(get(STATE + 4u, 4u), 0xA5A5A5A5u);
        make(&k[n].i);
        make(&k_fsave);
        CHECK_EQ(get(STATE, 4u), k[n].idle ? 0x41000000u : 0u);
        CHECK_EQ(get(STATE + 4u, 4u), 0xA5A5A5A5u);
        if (get(STATE, 4u) != (k[n].idle ? 0x41000000u : 0u)) {
            printf("  after `%s`\n", k[n].i.what);
        }
    }
    /* Any first byte but nought and the version is no frame; nor any size. */
    for (uint32_t i = 0u; i < 0x10000u; i++) {
        const bool frame = i < 0x100u || i == 0x4100u || i == 0x4130u || i == 0x4160u;

        if (m68k_fpu_frame_words(&c->ext.fpu, i << 16) !=
            (!frame ? -1 : i == 0x4130u ? 12 : i == 0x4160u ? 24 : 0)) {
            CHECK_EQ(i, 0u);
        }
        CHECK_EQ(m68k_fpu_frame_words(&c->ext.fpu, (i << 16) | 0x5555u),
                 m68k_fpu_frame_words(&c->ext.fpu, i << 16));
    }
    /* An idle one takes away what waits, and leaves the registers. */
    c = with(max, max, 0x10u);
    make(&k_add);
    put(STATE, 4u, 0x41000000u);
    make(&k_frestore);
    make(&k_fnop);
    CHECK_EQ(c->r[M68K_SP], ISP);
    check_reg(1u, &max);
    CHECK_EQ(m68k_fpu_get_control(&c->ext.fpu, 4u), 0x10u);
    make(&k_fsave);
    CHECK_EQ(get(STATE, 4u), 0x41000000u);
    /* A null one resets it: NaNs, and nothing in the three registers. */
    put(STATE, 4u, 0x00FFFFFFu);
    make(&k_frestore);
    for (uint32_t n = 0u; n < 8u; n++) {
        check_reg(n, &nan);
    }
    for (uint32_t i = 1u; i <= 4u; i <<= 1) {
        CHECK_EQ(m68k_fpu_get_control(&c->ext.fpu, i), 0u);
    }
    make(&k_fsave);
    CHECK_EQ(get(STATE, 4u), 0u);
    /* A frame can be the first thing it is given. */
    c = fresh(M68K_MODEL_68040);
    put(STATE, 4u, 0x41000000u);
    make(&k_frestore);
    make(&k_fsave);
    CHECK_EQ(get(STATE, 4u), 0x41000000u);
}

/* The package asks for the rest of an instruction in a busy frame with no
 * exception in it, whose operands it has made ones the unit takes
 * (res_func.sa, fix_stk): the operation is done as it is given back. */
static void test_go_on(void)
{
    static const x_t third = {{0x3FFD0000u, 0xAAAAAAAAu, 0xAAAAAAABu}};
    static const struct {
        uint32_t cmd;
        uint32_t savepc;
        bool done;
    } k[] = {
        {0x4522u, 0xFE000000u, true},  /* what was a denormalized single */
        {0x0522u, 0xFE000000u, true},
        {0x0522u, 0x00000000u, false}, /* the package has not said so */
        {0x6522u, 0xFE000000u, false}, /* to memory, which it does itself */
        {0x050Eu, 0xFE000000u, false},
        {0x0505u, 0xFE000000u, true},
    };
    const x_t one = ONE;
    const x_t two = TWO;

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        m68k_cpu_t *const c = with(one, one, 0u);
        const bool root = (k[n].cmd & 0x7Fu) == 5u;
        const x_t root2 = {{0x3FFF0000u, 0xB504F333u, 0xF9DE6484u}};

        memset(&g_ram[STATE], 0, 100u);
        put(STATE, 4u, 0x41600000u);
        put(STATE + 0x08u, 4u, k[n].savepc);
        put(STATE + 0x40u, 2u, k[n].cmd);
        /* two and a third, with their tags: a third is below 4000H */
        put(STATE + 0x3Cu, 4u, root ? 0u : 0x10000000u);
        for (uint32_t i = 0u; i < 3u; i++) {
            put(STATE + 0x4Cu + 4u * i, 4u, two.w[i]);
            put(STATE + 0x58u + 4u * i, 4u, root ? two.w[i] : third.w[i]);
        }
        make(&k_frestore);
        if (!k[n].done) {
            check_reg(2u, &one);
        } else if (root) {
            check_reg(2u, &root2);
        } else {
            /* 2.333, whose last place is a quarter of the third's */
            const x_t sum = {{0x40000000u, 0x95555555u, 0x55555555u}};

            check_reg(2u, &sum);
        }
        make(&k_fnop);
        CHECK_EQ(c->r[M68K_SP], ISP);
        make(&k_fsave);
        CHECK_EQ(get(STATE, 4u), 0x41000000u);
    }
}

/* A busy frame to go on from, of these two. */
static void go_on_with(uint32_t cmd, const x_t *src, uint32_t stag, const x_t *dst,
                       uint32_t dtag)
{
    memset(&g_ram[STATE], 0, 100u);
    put(STATE, 4u, 0x41600000u);
    put(STATE + 0x08u, 4u, 0xFE000000u);
    put(STATE + 0x40u, 2u, cmd);
    put(STATE + 0x3Cu, 4u, stag);
    put(STATE + 0x44u, 4u, dtag);
    for (uint32_t i = 0u; i < 3u; i++) {
        put(STATE + 0x4Cu + 4u * i, 4u, dst->w[i]);
        put(STATE + 0x58u + 4u * i, 4u, src->w[i]);
    }
    make(&k_frestore);
    memset(&g_ram[STATE], 0xA5, 0x100u);
}

/* What it goes on with may be past what a register holds: the sixteenth bit
 * of the exponent says on which side. */
static void test_go_on_far(void)
{
    static const x_t huge = {{0x00100000u, 0x80000000u, 0u}};  /* 2^16401 */
    static const x_t tiny = {{0x40000000u, 0xC0000000u, 0u}};  /* 1.5 2^-32767 */
    static const x_t small = {{0x3F9B0000u, 0xA0000000u, 0u}}; /* 1.25 2^-100 */
    static const x_t large = {{0x7FFE0000u, 0x80000000u, 0u}}; /* 2^16383 */
    static const x_t product = {{0x7FAC0000u, 0xA0000000u, 0u}};
    const x_t one = ONE;
    m68k_cpu_t *c = with(one, one, 0u);

    go_on_with(0x0523u, &huge, 0u, &small, SMALL);
    check_reg(2u, &product);
    CHECK_EQ(m68k_fpu_get_control(&c->ext.fpu, 2u), 0u);
    make(&k_fnop);
    CHECK_EQ(c->r[M68K_SP], ISP);

    c = with(one, one, 0u);
    go_on_with(0x0523u, &tiny, SMALL, &large, 0u);
    check_reg(2u, &one);
    make(&k_fnop);
    CHECK_EQ(c->pc, HANDLER(51u));
    make(&k_fsave);
    check_state(BUSY,
                &(state_t){.cmd3 = 0x0113u, .why = N_UNFL, .stag = SMALL, .cmd1 = 0x0523u,
                           .dtag = WB_SMALL, .e = E3, .etemp = tiny, .fptemp = large,
                           .wbtemp = {{0x7FFF0000u, 0xC0000000u, 0u}}},
                0x00000800u, 0u); /* a denormalized one has it exactly */
}

/* A packed operand's own inexactness, which the package has put in FPSR, is
 * the instruction's, though it be one that rounds nothing. */
static void test_go_on_inexact(void)
{
    static const x_t nan = {{0x7FFF0000u, 0xC0000000u, 0u}};
    static const struct {
        uint32_t cmd;
        x_t src;
        uint32_t stag;
        uint32_t fpsr;
        x_t after;
    } k[] = {
        {0x4D38u, ONE, SMALL, 0x04000100u, ONE},              /* fcmp */
        {0x4D3Au, {{0xC0000000u, 0x80000000u, 0u}}, 0u, 0x08000100u, ONE}, /* ftst */
        {0x4D22u, {{0x7FFF0000u, 0xC0000000u, 0u}}, NAN_TAG, 0x01000100u,
         {{0x7FFF0000u, 0xC0000000u, 0u}}},
        {0x4D38u, {{0x7FFF0000u, 0xC0000000u, 0u}}, NAN_TAG, 0x01000100u, ONE},
    };
    const x_t one = ONE;

    CHECK_EQ(nan.w[0], k[2].src.w[0]);
    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        for (uint32_t asked = 0u; asked <= 0x100u; asked += 0x100u) {
            m68k_cpu_t *const c = with(one, one, asked);

            m68k_fpu_set_control(&c->ext.fpu, 2u, 0x100u);
            go_on_with(k[n].cmd, &k[n].src, k[n].stag, &one, SMALL);
            check_reg(2u, &k[n].after);
            CHECK_EQ(m68k_fpu_get_control(&c->ext.fpu, 2u), k[n].fpsr);
            make(&k_fnop);
            CHECK_EQ(c->r[M68K_SP], (asked != 0u) ? ISP - 8u : ISP);
            if (asked != 0u) {
                CHECK_EQ(c->pc, HANDLER(49u));
                make(&k_fsave);
                check_state(SHORT,
                            &(state_t){.stag = k[n].stag, .cmd1 = k[n].cmd, .dtag = SMALL,
                                       .e = E1, .etemp = k[n].src, .fptemp = one},
                            k[n].fpsr, 0u);
            }
        }
    }
}

/* Frames as nobody but a program makes them. */
static void test_odd_frames(void)
{
    const x_t one = ONE;
    m68k_cpu_t *const c = with(one, one, 0x200u);
    uint32_t w[25];

    /* one that says there is something, and nothing that it is */
    memset(&g_ram[STATE], 0, 52u);
    put(STATE, 4u, 0x41300000u);
    put(STATE + 0x18u, 4u, E1);
    make(&k_frestore);
    make(&k_fnop);
    CHECK_EQ(c->r[M68K_SP], ISP);
    make(&k_fsave);
    CHECK_EQ(get(STATE, 4u), 0x41000000u);
    /* an idle one is one word: what is behind it is somebody's */
    for (uint32_t i = 0u; i < 25u; i++) {
        w[i] = 0xFFFFFFFFu;
    }
    w[0] = 0x41000000u;
    m68040_fpu_restore(&c->ext.fpu, w);
    CHECK_EQ(m68040_fpu_report(&c->ext.fpu), 0u);
    CHECK_EQ(m68040_fpu_save(&c->ext.fpu, w), 1u);
    CHECK_EQ(w[0], 0x41000000u);
}

/* Each operation that says itself how it rounds gives what the other gives
 * where FPCR says it; and that is not what an extended one is. */
static void test_precisions(void)
{
    static const uint8_t k_as[][2] = {
        {0x40u, 0x00u}, {0x41u, 0x04u}, {0x58u, 0x18u}, {0x5Au, 0x1Au},
        {0x60u, 0x20u}, {0x62u, 0x22u}, {0x63u, 0x23u}, {0x68u, 0x28u},
    };
    const x_t fp1 = {{0x3FFD0000u, 0xAAAAAAAAu, 0xAAAAAAABu}};
    const x_t fp2 = {{0x40000000u, 0x92492492u, 0x49249249u}};

    for (unsigned n = 0u; n < sizeof(k_as) / sizeof(k_as[0]); n++) {
        x_t got[5];

        for (uint32_t i = 0u; i < 5u; i++) {
            const uint32_t op = (i < 2u) ? k_as[n][0] | (i << 2) : k_as[n][1];
            const uint32_t fpcr = (i < 2u) ? 0x00u : (i < 4u) ? 0x40u << (i - 2u) : 0u;
            const insn_t f = {"f<op>.x %fp1,%fp2", 2u, {0xF200u, (uint16_t)(0x0500u | op)}};
            m68k_cpu_t *const c = with(fp1, fp2, fpcr);

            make(&f);
            CHECK_EQ(c->pc, CODE + 4u);
            make(&k_fnop);
            CHECK_EQ(c->pc, CODE + 8u);
            m68k_fpu_get_reg(&c->ext.fpu, 2u, got[i].w);
        }
        CHECK(memcmp(&got[0], &got[2], sizeof(got[0])) == 0);
        CHECK(memcmp(&got[1], &got[3], sizeof(got[0])) == 0);
        CHECK(memcmp(&got[0], &got[1], sizeof(got[0])) != 0);
        CHECK(memcmp(&got[1], &got[4], sizeof(got[0])) != 0);
    }
}

/* It is not traced over an exception of its own: the frame has the bit, and
 * the handler is to look (8.4.6.2). */
static void test_traced(void)
{
    static const insn_t store = {"fmove.l %fp1,(%a0)", 2u, {0xF210u, 0x6080u}};
    static const insn_t move = {"fmove.x %fp1,%fp2", 2u, {0xF200u, 0x0500u}};
    static const insn_t movem = {"fmovem.x %fp1,(%a0)", 2u, {0xF210u, 0xF040u}};
    const x_t big = {{0x40270000u, 0x80000000u, 0u}};
    const x_t one = ONE;
    m68k_cpu_t *c = with(big, one, 0u);

    m68k_set_sr(c, 0xA000u);
    make(&store);
    CHECK_EQ(c->pc, HANDLER(52u));
    CHECK_EQ(c->r[M68K_SP], ISP - 12u);
    CHECK_EQ(get(ISP - 12u, 2u), 0xA000u);
    CHECK_EQ(m68k_get_sr(c), 0x2000u);
    c = with(big, one, 0u);
    m68k_set_sr(c, 0xA000u);
    make(&move);
    CHECK_EQ(c->pc, HANDLER(9u));
    CHECK_EQ(get(ISP - 6u, 2u), 0x2024u);
    CHECK_EQ(get(ISP - 4u, 4u), CODE);
    /* With T0 a move is not, and one that waits for the unit is. */
    c = with(big, one, 0u);
    m68k_set_sr(c, 0x6000u);
    make(&move);
    CHECK_EQ(c->pc, CODE + 4u);
    make(&movem);
    CHECK_EQ(c->pc, HANDLER(9u));
}

/* Section 10.7.3's clocks: the stage that takes the longest, for numbers. */
static void test_clocks(void)
{
    static const struct {
        uint32_t cmd;
        uint32_t clocks;
    } k[] = {
        {0x0500u, 2u},   {0x0518u, 2u},  {0x051Au, 2u},  {0x0522u, 3u},   {0x0528u, 3u},
        {0x0538u, 3u},   {0x0523u, 5u},  {0x0527u, 5u},  {0x0520u, 38u},  {0x0524u, 38u},
        {0x0504u, 103u}, {0x053Au, 2u},  {0x0562u, 3u},  {0x0567u, 5u},   {0x0560u, 38u},
        {0x0541u, 103u}, {0x4522u, 3u},  {0x4122u, 12u}, {0x5122u, 12u},  {0x5922u, 12u},
        {0x4922u, 3u},   {0x5522u, 3u},  {0x6080u, 9u},  {0x7080u, 9u},   {0x7880u, 9u},
        {0x6480u, 3u},   {0x7480u, 3u},  {0x6880u, 4u},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        CHECK_EQ(m68040_fpu_cycles(k[n].cmd), k[n].clocks);
    }
}

/* And one clock more, as it is made: what fetches its operand. */
static void test_charged(void)
{
    static const struct {
        insn_t i;
        uint32_t clocks;
    } k[] = {
        {{"fadd.x %fp1,%fp2", 2u, {0xF200u, 0x0522u}}, 4u},
        {{"fsqrt.x %fp1,%fp2", 2u, {0xF200u, 0x0504u}}, 104u},
        {{"fmove.l (%a0),%fp2", 2u, {0xF210u, 0x4100u}}, 12u},
        {{"fmove.x %fp1,(%a0)", 2u, {0xF210u, 0x6880u}}, 5u},
        {{"fmove.l %fp1,(%a0)", 2u, {0xF210u, 0x6080u}}, 10u},
    };
    const x_t one = ONE;

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        m68k_cpu_t *const c = with(one, one, 0u);

        c->cycles = 0u;
        make(&k[n].i);
        CHECK_EQ64(c->cycles, k[n].clocks);
        if (c->cycles != k[n].clocks) {
            printf("  `%s`\n", k[n].i.what);
        }
    }
}

/*
 * What is no instruction of anybody's, which is not what the package is to
 * do in its place: an F-line of four words, at its own address. The
 * assembler has no name for them.
 */
static void test_no_such(void)
{
    static const struct {
        uint16_t w[2];
        const char *why;
    } k[] = {
        {{0xF200u, 0x2422u}, "opclass 1, which is nobody's"},
        {{0xF200u, 0x057Fu}, "an operation there is none of"},
        {{0xF201u, 0x5D32u}, "a constant, and an operand"},
        {{0xF208u, 0x4422u}, "from an address register"},
        {{0xF200u, 0x4822u}, "twelve bytes from a data register"},
        {{0xF201u, 0x5422u}, "eight bytes from one"},
        {{0xF208u, 0x6480u}, "to an address register"},
        {{0xF200u, 0x6880u}, "twelve bytes to a data register"},
        {{0xF23Au, 0x6480u}, "to where the program is"},
        {{0xF23Cu, 0x6480u}, "to a constant"},
        {{0xF23Du, 0x4422u}, "from the mode after a constant's"},
    };
    const x_t one = ONE;
    const x_t two = TWO;

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        const int before = g_failures;
        m68k_cpu_t *const c = with(one, two, 0u);
        const insn_t i = {k[n].why, 2u, {k[n].w[0], k[n].w[1]}};

        make(&i);
        check_exception(11u, 0u, CODE, 0u);
        CHECK_EQ(c->r[M68K_A0], DATA);
        check_reg(1u, &one);
        check_reg(2u, &two);
        make(&k_fsave);
        CHECK_EQ(get(STATE, 1u), 0x41u); /* and the unit has not heard of it */
        if (g_failures != before) {
            printf("  %s\n", k[n].why);
        }
    }
}

static void every_test(void)
{
    test_waiting();
    test_missing();
    test_stores();
    test_who_takes_it();
    test_null();
    test_go_on();
    test_go_on_far();
    test_go_on_inexact();
    test_odd_frames();
    test_precisions();
    test_traced();
    test_clocks();
    test_charged();
    test_no_such();
}

void test_m68040_fpu(void)
{
    by_both(every_test);
}
