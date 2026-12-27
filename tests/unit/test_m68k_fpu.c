/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_m68k_fpu.c - the 68881 as a part: what it says to whoever drives it.
 *
 * Expected values are the MC68881/MC68882 User's Manual's (first edition,
 * 1987): the primitives of table 7-7, the dialogues of 7.5, the frames of
 * 6.4.2, the predicates of table 4-19, the k-factor's examples of FMOVE.
 * Whether it computes right is tests/m68k-check/fpu.py's to ask.
 */
#include "tests.h"

#include "m68k/m68k_fpcir.h"

#include "../../src/frontend/m68k/m68k_fpquick.h"

#include <string.h>

static m68k_fpcir_t g_c;
static uint64_t g_t;

/* Command words. */
#define FADD_1_0 0x0422u          /* FADD.X FP1,FP0                 */
#define EA(fmt, n, op) (0x4000u | (fmt) << 10 | (n) << 7 | (op))
#define STORE(fmt, n) (0x6000u | (fmt) << 10 | (n) << 7)
#define DIV 0x20u

static uint32_t rd(uint32_t offset)
{
    return m68k_fpcir_read(&g_c, offset, offset == 0x10u ? 4u : 2u, g_t);
}

static void wr(uint32_t offset, uint32_t val)
{
    m68k_fpcir_write(&g_c, offset, offset == 0x10u ? 4u : 2u, val, g_t);
}

static void fresh(m68k_fpu_model_t model)
{
    memset(&g_c, 0xA5, sizeof g_c);
    g_c.fpu.model = (uint8_t)model;
    m68k_fpcir_reset(&g_c);
    g_t = 1000u;
}

/* Until it has finished; the response while it had not. */
static uint32_t settle(void)
{
    const uint32_t r = rd(0u);

    g_t += 3000u;
    return r;
}

static void set_enables(uint32_t fpcr)
{
    wr(0x0Au, 0x9000u);
    CHECK_EQ(rd(0u), 0x9504u);
    wr(0x10u, fpcr);
    CHECK_EQ(rd(0u), 0x0802u);
}

static uint32_t get_fpsr(void)
{
    uint32_t v;

    wr(0x0Au, 0xA800u);
    CHECK_EQ(rd(0u), 0xB104u);
    v = rd(0x10u);
    CHECK_EQ(rd(0u), 0x0802u);
    return v;
}

/* An integer into a register. */
static void load(uint32_t n, int32_t v)
{
    wr(0x0Au, EA(M68K_FPF_L, n, 0u));
    CHECK_EQ(rd(0u) & 0xBFFFu, 0x9504u);
    wr(0x10u, (uint32_t)v);
    (void)settle();
    CHECK_EQ(rd(0u), 0x0802u);
}

static void test_dialogues(void)
{
    fresh(M68K_FPU_68881);
    CHECK_EQ(rd(0u), 0x0802u); /* idle */
    CHECK_EQ(rd(2u), 0xFFFFu); /* written only */

    /* An operand in: asked for, taken, worked on, done. */
    wr(0x0Au, EA(M68K_FPF_L, 1u, 0u));
    CHECK_EQ(rd(0u), 0x9504u);
    CHECK_EQ(rd(0u), 0x8900u); /* said once */
    wr(0x10u, 3u);
    CHECK_EQ(rd(0u), 0x0900u);
    g_t += m68k_fpu_periods(EA(M68K_FPF_L, 1u, 0u)) - 1u;
    CHECK_EQ(rd(0u), 0x0900u);
    g_t++;
    CHECK_EQ(rd(0u), 0x0802u);

    /* One after another: the second waits with 8900, and starts at the
     * first read after that. */
    load(0u, 4);
    wr(0x0Au, FADD_1_0);
    CHECK_EQ(rd(0u), 0x0900u);
    wr(0x0Au, FADD_1_0);
    CHECK_EQ(rd(0u), 0x8900u);
    g_t += 51u;
    CHECK_EQ(rd(0u), 0x0900u);
    CHECK_EQ(settle(), 0x0900u);

    /* And out: 10, by the word, at the top of the register. */
    wr(0x0Au, STORE(M68K_FPF_W, 0u));
    CHECK_EQ(rd(0u), 0x8900u);
    CHECK_EQ(rd(0u), 0x8900u);
    g_t += 100u;
    CHECK_EQ(rd(0u), 0xB102u);
    CHECK_EQ(m68k_fpcir_read(&g_c, 0x10u, 2u, g_t), 10u);
    CHECK_EQ(rd(0u), 0x0802u);

    /* A double in two halves of two, as a 68000's bus has it. */
    wr(0x0Au, STORE(M68K_FPF_D, 0u));
    CHECK_EQ(settle(), 0x8900u);
    CHECK_EQ(rd(0u), 0xB208u);
    CHECK_EQ(m68k_fpcir_read(&g_c, 0x10u, 2u, g_t), 0x4024u);
    CHECK_EQ(m68k_fpcir_read(&g_c, 0x12u, 2u, g_t), 0u);
    CHECK_EQ(rd(0u), 0x8900u);
    CHECK_EQ(rd(0x10u), 0u);
    CHECK_EQ(rd(0u), 0x0802u);

    /* The k-factor is a register's to give. */
    wr(0x0Au, STORE(M68K_FPF_PD, 0u) | 5u << 4);
    CHECK_EQ(rd(0u), 0x8C05u);
    wr(0x10u, 0xFFFFFF02u); /* and 25 of its bits nobody's */
    CHECK_EQ(settle(), 0x8900u);
    CHECK_EQ(rd(0u), 0xB20Cu);
    CHECK_EQ(rd(0x10u), 0x00010001u);
    CHECK_EQ(rd(0x10u), 0u);
    CHECK_EQ(rd(0x10u), 0u);
    CHECK_EQ(rd(0u), 0x0802u);

    /* Three long words, each where it goes, and a register back. */
    wr(0x0Au, STORE(M68K_FPF_X, 0u));
    CHECK_EQ(settle(), 0x8900u);
    CHECK_EQ(rd(0u), 0xB20Cu);
    CHECK_EQ(rd(0x10u), 0x40020000u);
    CHECK_EQ(rd(0x10u), 0xA0000000u);
    CHECK_EQ(rd(0x10u), 0u);

    /* A constant needs nothing. */
    wr(0x0Au, 0x5C00u);
    CHECK_EQ(settle(), 0x0900u);
    CHECK_EQ64(g_c.fpu.fp[0].man, 0xC90FDAA22168C235u);
    CHECK_EQ(g_c.fpu.fp[0].se, 0x4000u);
}

/* The registers by a byte and by a long word: a bus of eight bits, and one
 * of 32. A 68000's byte is on both halves of its bus. */
static void test_widths(void)
{
    fresh(M68K_FPU_68881);
    CHECK_EQ(m68k_fpcir_read(&g_c, 0u, 1u, g_t), 0x08u);
    CHECK_EQ(m68k_fpcir_read(&g_c, 1u, 1u, g_t), 0x02u);
    CHECK_EQ(m68k_fpcir_read(&g_c, 0u, 4u, g_t), 0x0802FFFFu);
    CHECK_EQ(m68k_fpcir_read(&g_c, 4u, 4u, g_t), 0u); /* save, restore */
    m68k_fpcir_write(&g_c, 8u, 4u, 0xF2005C32u, g_t); /* FMOVECR #$32 */
    CHECK_EQ(settle(), 0x0900u);
    CHECK_EQ(rd(0u), 0x0802u);
    CHECK_EQ(g_c.fpu.fp[0].se, 0x3FFFu);
    m68k_fpcir_write(&g_c, 0x0Fu, 1u, 0x0Eu, g_t); /* NE */
    CHECK_EQ(rd(0u), 0x0801u);
    /* The restore register is the high half of its long word. */
    m68k_fpcir_write(&g_c, 4u, 4u, 0xFFFF0000u, g_t);
    CHECK_EQ(rd(6u), 0u);
    CHECK_EQ(rd(4u), 0u); /* so it was a reset */
    /* FPIAR by the byte. */
    m68k_fpcir_write(&g_c, 0x18u, 4u, 0x11223344u, g_t);
    m68k_fpcir_write(&g_c, 0x19u, 1u, 0xAAu, g_t);
    CHECK_EQ(g_c.fpu.fpiar, 0x11AA3344u);
    m68k_fpcir_write(&g_c, 0x18u, 1u, 0xBBu, g_t);
    CHECK_EQ(g_c.fpu.fpiar, 0xBBAA3344u);
    m68k_fpcir_write(&g_c, 0x1Au, 1u, 0xCCu, g_t);
    CHECK_EQ(g_c.fpu.fpiar, 0xBBAACC44u);
    m68k_fpcir_write(&g_c, 0x1Bu, 1u, 0xDDu, g_t);
    CHECK_EQ(g_c.fpu.fpiar, 0xBBAACCDDu);
    m68k_fpcir_write(&g_c, 0x1Au, 2u, 0x0100u, g_t);
    CHECK_EQ(g_c.fpu.fpiar, 0xBBAA0100u);
    m68k_fpcir_write(&g_c, 0x18u, 4u, 0xFFFFFFFFu, g_t);
    CHECK_EQ(g_c.fpu.fpiar, 0xFFFFFFFFu);
    m68k_fpcir_write(&g_c, 0x18u, 4u, 0u, g_t);
    CHECK_EQ(g_c.fpu.fpiar, 0u);

    /* A long word read where a byte was left: the rest is nobody's. */
    load(0u, 3);
    wr(0x0Au, STORE(M68K_FPF_B, 0u));
    CHECK_EQ(settle(), 0x8900u);
    CHECK_EQ(rd(0u), 0xB101u);
    CHECK_EQ(rd(0x10u), 0x03FFFFFFu);
    CHECK_EQ(rd(0u), 0x0802u);
    CHECK_EQ(rd(0x10u), 0xFFFFFFFFu); /* and nothing is left now */
    CHECK_EQ(rd(0u), 0x1D0Du);
}

/* Nothing is taken from a program that has it wrong, and the part says so. */
static void test_violations(void)
{
    fresh(M68K_FPU_68881);
    /* read, where it is to be written */
    wr(0x0Au, EA(M68K_FPF_D, 1u, 0u));
    CHECK_EQ(rd(0u), 0x9608u);
    CHECK_EQ(rd(0x10u), 0xFFFFFFFFu);
    CHECK_EQ(rd(0u), 0x1D0Du);
    wr(2u, 0u);
    /* written before it is asked for */
    wr(0x0Au, EA(M68K_FPF_D, 1u, 0u));
    wr(0x10u, 0x40000000u);
    CHECK_EQ(rd(0u), 0x1D0Du);
    wr(2u, 0u);
    CHECK_EQ(rd(0u), 0x0802u);
    /* and an abort stops what is being done, at once */
    wr(0x0Au, 0x5C00u);
    CHECK_EQ(rd(0u), 0x0900u);
    CHECK_EQ(rd(4u), 0x0100u); /* not while it is at it */
    CHECK_EQ(rd(0u), 0x0900u);
    wr(2u, 0u);
    CHECK_EQ(rd(0u), 0x0802u);
    g_t = 0u; /* the first period there is is one like another */
    wr(0x0Au, 0x5C00u);
    CHECK_EQ(rd(0u), 0x0900u);
    wr(2u, 0u);
    CHECK_EQ(rd(0u), 0x0802u);
    wr(0x0Au, 0x5C00u);
    CHECK_EQ(rd(0u), 0x0900u);
    wr(6u, 0u);
    CHECK_EQ(rd(0u), 0x0802u);
    /* A list of none has no operand, before its response is read either. */
    wr(0x0Au, 0xF000u);
    CHECK_EQ(rd(0x10u), 0xFFFFFFFFu);
    CHECK_EQ(rd(0u), 0x1D0Du);
    wr(2u, 0u);
    /* A frame put back ends what was being said, whichever it is: none, or
     * one the part does not know. */
    for (uint32_t i = 0u; i < 2u; i++) {
        load(1u, 1);
        wr(0x0Au, EA(M68K_FPF_D, 1u, 0u));
        CHECK_EQ(rd(0u), 0x9608u);
        wr(6u, i == 0u ? 0u : 0x7718u);
        CHECK_EQ(rd(6u), i == 0u ? 0u : 0x0200u);
        CHECK_EQ(rd(0u), 0x0802u);
    }
    /* It can be saved from the period it ends in. */
    load(1u, 1);
    wr(0x0Au, 0x5C00u);
    CHECK_EQ(rd(0u), 0x0900u);
    g_t += 28u;
    CHECK_EQ(rd(4u), 0x0100u);
    g_t += 1u;
    CHECK_EQ(rd(4u), 0x1F18u);
    wr(2u, 0u);
}

static void test_control_registers(void)
{
    fresh(M68K_FPU_68881);
    wr(0x0Au, 0x9C00u); /* all three */
    CHECK_EQ(rd(0u), 0x960Cu);
    wr(0x10u, 0xFFFFFFFFu);
    wr(0x10u, 0xFFFFFFFFu);
    wr(0x10u, 0x12345679u);
    CHECK_EQ(rd(0u), 0x0802u);
    wr(0x0Au, 0xBC00u);
    CHECK_EQ(rd(0u), 0xB20Cu);
    CHECK_EQ(rd(0x10u), 0x0000FFF0u); /* and what is not there is zero */
    CHECK_EQ(rd(0x10u), 0x0FFFFFF8u);
    CHECK_EQ(rd(0x10u), 0x12345679u);
    CHECK_EQ(rd(0u), 0x0802u);
    wr(0x0Au, 0xA400u);
    CHECK_EQ(rd(0u), 0xB304u); /* an address register will do */
    CHECK_EQ(rd(0x10u), 0x12345679u);
    wr(0x0Au, 0xA000u); /* no register named is that one (4-66) */
    CHECK_EQ(rd(0u), 0xB304u);
    CHECK_EQ(rd(0x10u), 0x12345679u);
    wr(0x0Au, 0x8000u);
    CHECK_EQ(rd(0u), 0x9704u);
    wr(0x10u, 0x00FC0000u);
    CHECK_EQ(g_c.fpu.fpiar, 0x00FC0000u);
    /* An exception written there is not one that happened (4-67). */
    wr(0x0Au, 0x0000u);
    CHECK_EQ(rd(0u), 0x4900u);
    m68k_fpcir_write(&g_c, 0x18u, 2u, 0x00FCu, g_t);
    m68k_fpcir_write(&g_c, 0x1Au, 2u, 0x0102u, g_t);
    CHECK_EQ(g_c.fpu.fpiar, 0x00FC0102u);
}

static void test_movem(void)
{
    fresh(M68K_FPU_68881);
    for (uint32_t n = 0u; n < 8u; n++) {
        load(n, (int32_t)n + 1);
    }
    /* FP0, FP1 and FP7, for a predecrement: FP7 first. */
    wr(0x0Au, 0xE083u);
    CHECK_EQ(rd(0u), 0xA10Cu);
    CHECK_EQ(rd(0x14u), 0x8300u);
    CHECK_EQ(rd(0x10u), 0x40020000u);
    CHECK_EQ(rd(0x10u), 0x80000000u);
    CHECK_EQ(rd(0x10u), 0u);
    CHECK_EQ(rd(0x10u), 0x40000000u);
    (void)rd(0x10u);
    (void)rd(0x10u);
    CHECK_EQ(rd(0x10u), 0x3FFF0000u);
    (void)rd(0x10u);
    CHECK_EQ(rd(0u), 0x8900u);
    (void)rd(0x10u);
    CHECK_EQ(rd(0u), 0x0802u);
    /* And back into others, the list in D3: FP2 and FP5, FP2 first. */
    wr(0x0Au, 0xD830u);
    CHECK_EQ(rd(0u), 0x8C03u);
    wr(0x10u, 0x24u);
    CHECK_EQ(rd(0u), 0x810Cu);
    CHECK_EQ(rd(0x14u), 0x2400u);
    wr(0x10u, 0x7FFF1234u);
    wr(0x10u, 0x00000001u); /* a signaling one, which nothing looks at */
    wr(0x10u, 2u);
    wr(0x10u, 0xC0000000u);
    wr(0x10u, 0x80000000u);
    wr(0x10u, 0u);
    CHECK_EQ(rd(0u), 0x0802u);
    CHECK_EQ64(g_c.fpu.fp[2].man, 0x0000000100000002u);
    CHECK_EQ(g_c.fpu.fp[2].se, 0x7FFFu);
    CHECK_EQ(g_c.fpu.fp[5].se, 0xC000u);
    CHECK_EQ(g_c.fpu.fp[4].se, 0x4001u);
    CHECK_EQ(get_fpsr(), 0u);
    /* All eight, and none: a list in a register can be either. */
    wr(0x0Au, 0xF810u);
    CHECK_EQ(rd(0u), 0x8C01u);
    wr(0x10u, 0xFFu);
    CHECK_EQ(rd(0u), 0xA10Cu);
    CHECK_EQ(rd(0x14u), 0xFF00u);
    for (uint32_t i = 0u; i < 8u; i++) {
        CHECK_EQ(rd(0x10u) >> 16, g_c.fpu.fp[i].se);
        CHECK_EQ(rd(0x10u), (uint32_t)(g_c.fpu.fp[i].man >> 32));
        CHECK_EQ(rd(0x10u), (uint32_t)g_c.fpu.fp[i].man);
    }
    CHECK_EQ(rd(0u), 0x0802u);
    wr(0x0Au, 0xF810u);
    CHECK_EQ(rd(0u), 0x8C01u);
    wr(0x10u, 0xFFFFFF00u);
    CHECK_EQ(rd(0u), 0xA10Cu);
    CHECK_EQ(rd(0u), 0x0802u);
}

/* Tables 4-18 and 4-19: the answer for each of N, Z and NAN. */
static void test_conditions(void)
{
    /* Bit i is for the codes i: N 4, Z 2, NAN 1. So greater is bit 0, less
     * bit 4, equal bits 2 and 6, and a NaN bits 1 and 5. */
    static const uint8_t yes[16] = {
        0x00u, 0x44u, 0x01u, 0x45u, 0x10u, 0x54u, 0x11u, 0x55u, /* F to OR */
        0x22u, 0x66u, 0x23u, 0x67u, 0x32u, 0x76u, 0x33u, 0x77u, /* UN to T */
    };

    for (uint32_t p = 0u; p < 32u; p++) {
        for (uint32_t i = 0u; i < 8u; i++) {
            const uint32_t cc = ((i & 4u) != 0u ? M68K_FPSR_N : 0u) |
                                ((i & 2u) != 0u ? M68K_FPSR_Z : 0u) |
                                ((i & 1u) != 0u ? M68K_FPSR_NAN : 0u);
            const bool bsun = p >= 16u && (i & 1u) != 0u;
            uint32_t want = (uint32_t)(yes[p & 15u] >> i) & 1u;

            /* No operation leaves both. */
            if ((i & 3u) == 3u) {
                continue;
            }
            fresh(M68K_FPU_68881);
            g_c.fpu.fpsr = cc;
            wr(0x0Eu, p);
            CHECK_EQ(rd(0u), 0x0800u | want);
            CHECK_EQ(rd(0u), 0x0802u);
            CHECK_EQ(g_c.fpu.fpsr, cc | (bsun ? 0x8080u : 0u));
        }
    }
    fresh(M68K_FPU_68881);
    g_c.fpu.fpcr = M68K_FPEXC_BSUN;
    g_c.fpu.fpsr = M68K_FPSR_NAN;
    wr(0x0Eu, 0x11u);
    CHECK_EQ(rd(0u), 0x5C30u);
    CHECK_EQ(rd(0u), 0x5C30u); /* until it is acknowledged */
    wr(2u, 2u);
    CHECK_EQ(rd(0u), 0x0802u);
    wr(0x0Eu, 0x01u); /* one that a NaN does not disturb */
    CHECK_EQ(rd(0u), 0x0800u);
}

static void test_exceptions(void)
{
    fresh(M68K_FPU_68881);
    set_enables(M68K_FPEXC_DZ);
    load(0u, 5);
    wr(0x0Au, EA(M68K_FPF_W, 0u, DIV));
    CHECK_EQ(rd(0u), 0xD502u); /* wants the address now */
    m68k_fpcir_write(&g_c, 0x18u, 4u, 0x00FC0102u, g_t);
    m68k_fpcir_write(&g_c, 0x10u, 2u, 0u, g_t);
    (void)settle();
    CHECK_EQ(rd(0u), 0x0802u); /* it is the next one's */
    CHECK_EQ(g_c.fpu.fp[0].se, 0x4001u); /* 5, still */
    CHECK_EQ(get_fpsr(), 0x0410u); /* and these ask nobody */
    CHECK_EQ(g_c.fpu.fpiar, 0x00FC0102u);
    wr(0x0Au, FADD_1_0);
    CHECK_EQ(rd(0u), 0x1C32u);
    wr(2u, 2u);
    CHECK_EQ(rd(0u), 0x0802u);
    wr(0x0Au, FADD_1_0);
    CHECK_EQ(rd(0u), 0x4900u);
    CHECK_EQ(settle(), 0x0900u);
    /* A condition asks too, and a store. */
    g_c.fpu.pending = true;
    g_c.fpu.fpsr |= M68K_FPEXC_DZ;
    wr(0x0Eu, 0x0Fu);
    CHECK_EQ(rd(0u), 0x1C32u);
    wr(2u, 2u);
    g_c.fpu.pending = true;
    wr(0x0Au, STORE(M68K_FPF_L, 0u));
    CHECK_EQ(rd(0u), 0x1C32u);
    wr(2u, 2u);
    CHECK_EQ(rd(0u), 0x0802u);

    /* A store's own comes at its end, with what it stored. */
    set_enables(M68K_FPEXC_OPERR);
    load(2u, 300);
    wr(0x0Au, STORE(M68K_FPF_B, 2u));
    CHECK_EQ(settle(), 0xC900u);
    g_t += 3000u;
    CHECK_EQ(rd(0u), 0xB101u);
    CHECK_EQ(m68k_fpcir_read(&g_c, 0x10u, 1u, g_t), 0x7Fu);
    CHECK_EQ(rd(0u), 0x1D34u);
    wr(2u, 2u);
    CHECK_EQ(get_fpsr() & 0xFFFFu, 0x2090u);

    /* What it does not know. */
    wr(0x0Au, 0x2000u);
    CHECK_EQ(rd(0u), 0x1C0Bu);
    wr(2u, 1u);
    wr(0x0Au, 0x0040u);
    CHECK_EQ(rd(0u), 0x1C0Bu);
    wr(2u, 1u);
    wr(0x0Au, EA(M68K_FPF_L, 0u, 0x40u));
    CHECK_EQ(rd(0u), 0x1C0Bu);
    wr(2u, 1u);

    /* And what is not done: an operand nobody wants, a command before the
     * first response. */
    wr(0x10u, 0u);
    CHECK_EQ(rd(0u), 0x1D0Du);
    wr(2u, 1u);
    wr(0x0Au, FADD_1_0);
    wr(0x0Au, FADD_1_0);
    CHECK_EQ(rd(0u), 0x1D0Du);
    wr(2u, 1u);
    CHECK_EQ(rd(0x14u), 0u);
    CHECK_EQ(rd(0u), 0x1D0Du);
    wr(2u, 1u);
    CHECK_EQ(rd(0u), 0x0802u);
}

static void test_frames(void)
{
    uint32_t w[M68K_FPU_FRAME_WORDS];

    fresh(M68K_FPU_68881);
    CHECK_EQ(rd(4u), 0u); /* null: nothing follows */
    CHECK_EQ(rd(0u), 0x0802u);
    set_enables(M68K_FPEXC_SNAN);
    /* A signaling NaN into FP3: pending, with the operand kept. */
    wr(0x0Au, EA(M68K_FPF_S, 3u, 0u));
    CHECK_EQ(rd(0u), 0xD504u);
    wr(0x10u, 0x7F812345u);
    (void)settle();
    CHECK_EQ(rd(4u), 0x1F18u);
    CHECK_EQ(rd(4u), 0x0200u); /* not while it is being read */
    for (uint32_t i = 6u; i > 0u; i--) {
        w[i] = rd(0x10u);
    }
    CHECK_EQ(rd(0u), 0x0802u);
    CHECK_EQ(w[1] >> 16, EA(M68K_FPF_S, 3u, 0u));
    CHECK_EQ(w[2], 0x7FFF0000u);
    CHECK_EQ(w[3], 0x01234500u);
    CHECK_EQ(w[4], 0u);
    CHECK_EQ(w[6] & 0x08000000u, 0u); /* bit 27: one is waiting */
    wr(0x0Au, FADD_1_0); /* but not here any more */
    CHECK_EQ(settle(), 0x4900u);

    /* Put back, it is. */
    wr(6u, 0x1F18u);
    CHECK_EQ(rd(6u), 0x1F18u);
    for (uint32_t i = 1u; i <= 6u; i++) {
        wr(0x10u, w[i]);
    }
    CHECK_EQ(rd(0u), 0x0802u);
    CHECK_EQ(g_c.fpu.command, EA(M68K_FPF_S, 3u, 0u));
    CHECK_EQ(g_c.fpu.exceptional.se, 0x7FFFu);
    CHECK_EQ64(g_c.fpu.exceptional.man, 0x0123450000000000ull);
    CHECK_EQ(g_c.fpu.fpcr, M68K_FPEXC_SNAN); /* an idle frame resets nothing */
    g_c.fpu.fpsr |= M68K_FPEXC_SNAN; /* FPSR is the handler's to restore */
    wr(0x0Au, FADD_1_0);
    CHECK_EQ(rd(0u), 0x1C36u);
    wr(2u, 2u);

    /* The format word is the frame's, not what the operand register held:
     * a zero there would be a null frame. */
    load(1u, 0);
    wr(6u, 0x1F18u);
    for (uint32_t i = 1u; i <= 6u; i++) {
        wr(0x10u, i == 6u ? w[6] | 0x08000000u : w[i]);
    }
    CHECK_EQ(g_c.fpu.fpcr, M68K_FPEXC_SNAN);
    CHECK_EQ(g_c.fpu.pending, 0u);

    wr(6u, 0x1F38u); /* the other part's */
    CHECK_EQ(rd(6u), 0x0200u);
    wr(6u, 0x0012u); /* null, of any size: a reset */
    CHECK_EQ(rd(6u), 0x0012u);
    CHECK_EQ(g_c.fpu.fpcr, 0u);
    CHECK_EQ64(g_c.fpu.fp[0].man, ~0ull);
    CHECK_EQ(rd(4u), 0u);

    /* The 68882's is 32 bytes longer, at the front. */
    fresh(M68K_FPU_68882);
    load(0u, 1);
    CHECK_EQ(m68k_fpu_save(&g_c.fpu, w), 15u);
    CHECK_EQ(w[0], 0x1F380000u);
    CHECK_EQ(w[14] & 0x08000000u, 0x08000000u);
    CHECK_EQ(m68k_fpu_frame_words(&g_c.fpu, 0x1F180000u), (uint32_t)-1);

    /* Nor does acknowledging it do: the 68881's way. */
    g_c.fpu.fpcr = M68K_FPEXC_DZ;
    g_c.fpu.fpsr = M68K_FPEXC_DZ;
    g_c.fpu.pending = true;
    wr(0x0Au, FADD_1_0);
    CHECK_EQ(rd(0u), 0x1C32u);
    wr(2u, 2u);
    wr(0x0Au, FADD_1_0);
    CHECK_EQ(rd(0u), 0x1C32u);
    wr(2u, 2u);

    /* It goes on reporting until a frame says that it is dealt with. */
    g_c.fpu.fpcr = M68K_FPEXC_DZ;
    g_c.fpu.fpsr = M68K_FPEXC_DZ;
    g_c.fpu.pending = true;
    CHECK_EQ(m68k_fpu_report(&g_c.fpu), 50u);
    CHECK_EQ(m68k_fpu_report(&g_c.fpu), 50u);
    (void)m68k_fpu_save(&g_c.fpu, w);
    CHECK_EQ(w[14] & 0x08000000u, 0u);
    w[14] |= 0x08000000u;
    m68k_fpu_restore(&g_c.fpu, w);
    CHECK_EQ(m68k_fpu_report(&g_c.fpu), 0u);
}

/* Table 8-2 whole: from a register, then from memory as an integer, a
 * single, a double, an extended and a packed number. */
static void test_periods(void)
{
    static const struct {
        uint32_t op, periods[6];
    } row[] = {
        {0x00u, {33u, 60u, 52u, 58u, 56u, 870u}}, /* FMOVE */
        {0x01u, {55u, 82u, 74u, 80u, 78u, 892u}}, /* FINT */
        {0x02u, {687u, 714u, 706u, 712u, 710u, 1524u}}, /* FSINH */
        {0x03u, {55u, 82u, 74u, 80u, 78u, 892u}}, /* FINTRZ */
        {0x04u, {107u, 134u, 126u, 132u, 130u, 944u}}, /* FSQRT */
        {0x06u, {571u, 598u, 590u, 596u, 594u, 1408u}}, /* FLOGNP1 */
        {0x08u, {545u, 572u, 564u, 570u, 568u, 1382u}}, /* FETOXM1 */
        {0x09u, {661u, 688u, 680u, 686u, 684u, 1498u}}, /* FTANH */
        {0x0Au, {403u, 430u, 422u, 428u, 426u, 1240u}}, /* FATAN */
        {0x0Cu, {581u, 608u, 600u, 606u, 604u, 1418u}}, /* FASIN */
        {0x0Du, {693u, 720u, 712u, 718u, 716u, 1530u}}, /* FATANH */
        {0x0Eu, {391u, 418u, 410u, 416u, 414u, 1228u}}, /* FSIN */
        {0x0Fu, {473u, 500u, 492u, 498u, 496u, 1310u}}, /* FTAN */
        {0x10u, {497u, 524u, 516u, 522u, 520u, 1334u}}, /* FETOX */
        {0x11u, {567u, 594u, 586u, 592u, 590u, 1404u}}, /* FTWOTOX */
        {0x12u, {567u, 594u, 586u, 592u, 590u, 1404u}}, /* FTENTOX */
        {0x14u, {525u, 552u, 544u, 550u, 548u, 1362u}}, /* FLOGN */
        {0x15u, {581u, 608u, 600u, 606u, 604u, 1418u}}, /* FLOG10 */
        {0x16u, {581u, 608u, 600u, 606u, 604u, 1418u}}, /* FLOG2 */
        {0x18u, {35u, 62u, 54u, 60u, 58u, 872u}}, /* FABS */
        {0x19u, {607u, 634u, 626u, 632u, 630u, 1444u}}, /* FCOSH */
        {0x1Au, {35u, 62u, 54u, 60u, 58u, 872u}}, /* FNEG */
        {0x1Cu, {625u, 652u, 644u, 650u, 648u, 1462u}}, /* FACOS */
        {0x1Du, {391u, 418u, 410u, 416u, 414u, 1228u}}, /* FCOS */
        {0x1Eu, {45u, 72u, 64u, 70u, 68u, 882u}}, /* FGETEXP */
        {0x1Fu, {31u, 58u, 50u, 56u, 54u, 868u}}, /* FGETMAN */
        {0x20u, {103u, 132u, 124u, 130u, 128u, 940u}}, /* FDIV */
        {0x21u, {70u, 99u, 91u, 97u, 95u, 907u}}, /* FMOD */
        {0x22u, {51u, 80u, 72u, 78u, 76u, 888u}}, /* FADD */
        {0x23u, {71u, 100u, 92u, 98u, 96u, 908u}}, /* FMUL */
        {0x24u, {69u, 98u, 90u, 96u, 94u, 906u}}, /* FSGLDIV */
        {0x25u, {100u, 129u, 121u, 127u, 125u, 937u}}, /* FREM */
        {0x26u, {41u, 70u, 62u, 68u, 66u, 878u}}, /* FSCALE */
        {0x27u, {59u, 88u, 80u, 86u, 84u, 896u}}, /* FSGLMUL */
        {0x28u, {51u, 80u, 72u, 78u, 76u, 888u}}, /* FSUB */
        {0x30u, {451u, 478u, 470u, 476u, 474u, 1288u}}, /* FSINCOS */
        {0x38u, {33u, 62u, 54u, 60u, 58u, 870u}}, /* FCMP */
        {0x3Au, {33u, 60u, 52u, 58u, 56u, 870u}}, /* FTST */
    };
    static const uint32_t format[6] = {0u, M68K_FPF_L, M68K_FPF_S, M68K_FPF_D,
                                       M68K_FPF_X, M68K_FPF_P};

    for (uint32_t i = 0u; i < sizeof row / sizeof row[0]; i++) {
        CHECK_EQ(m68k_fpu_periods(row[i].op), row[i].periods[0]);
        for (uint32_t j = 1u; j < 6u; j++) {
            CHECK_EQ(m68k_fpu_periods(EA(format[j], 3u, row[i].op)),
                     row[i].periods[j]);
        }
    }
    CHECK_EQ(m68k_fpu_periods(EA(M68K_FPF_B, 0u, 0u)), 60u);
    CHECK_EQ(m68k_fpu_periods(EA(M68K_FPF_W, 0u, 0u)), 60u);
    CHECK_EQ(m68k_fpu_periods(0x5C32u), 29u);
    CHECK_EQ(m68k_fpu_periods(STORE(M68K_FPF_L, 0u)), 100u);
    CHECK_EQ(m68k_fpu_periods(STORE(M68K_FPF_W, 0u)), 100u);
    CHECK_EQ(m68k_fpu_periods(STORE(M68K_FPF_B, 0u)), 100u);
    CHECK_EQ(m68k_fpu_periods(STORE(M68K_FPF_S, 0u)), 80u);
    CHECK_EQ(m68k_fpu_periods(STORE(M68K_FPF_D, 0u)), 86u);
    CHECK_EQ(m68k_fpu_periods(STORE(M68K_FPF_X, 0u)), 72u);
    CHECK_EQ(m68k_fpu_periods(STORE(M68K_FPF_P, 0u)), 2002u);
    CHECK_EQ(m68k_fpu_periods(STORE(M68K_FPF_PD, 0u)), 2016u);
    CHECK_EQ(m68k_fpu_periods(0xD0FFu), 0u); /* nothing to work out */
}

/* A state goes out and comes back whole, and every way of having been used
 * is one: a null frame is a part nobody has touched since its reset. */
static void test_state(void)
{
    static const uint32_t one[3] = {0x3FFF0000u, 0x80000000u, 0u};
    uint32_t w[M68K_FPU_FRAME_WORDS], v[M68K_FPU_FRAME_WORDS], op[3];
    m68k_fpu_t *const f = &g_c.fpu;
    bool yes;

    for (uint32_t i = 0u; i < 6u; i++) {
        fresh(i % 2u != 0u ? M68K_FPU_68882 : M68K_FPU_68881);
        CHECK_EQ(m68k_fpu_save(f, w), 1u);
        CHECK_EQ(w[0], 0u);
        switch (i) {
        case 0u:
            (void)m68k_fpu_operate(f, 0u, one);
            break;
        case 1u:
            (void)m68k_fpu_store(f, STORE(M68K_FPF_X, 0u), 0u, op);
            break;
        case 2u:
            (void)m68k_fpu_condition(f, 0u, &yes);
            break;
        case 3u:
            m68k_fpu_set_control(f, 4u, 0u);
            break;
        case 4u:
            m68k_fpu_set_reg(f, 0u, one);
            break;
        default:
            /* and to have been given another's state */
            w[0] = 0x1F380000u;
            m68k_fpu_restore(f, w);
            break;
        }
        CHECK_EQ(m68k_fpu_save(f, w), i % 2u != 0u ? 15u : 7u);
        CHECK_EQ(m68k_fpu_frame_words(f, w[0]), i % 2u != 0u ? 14u : 6u);
        m68k_fpu_reset(f);
        CHECK_EQ(m68k_fpu_save(f, w), 1u);
    }

    for (uint32_t model = M68K_FPU_68881; model <= M68K_FPU_68882; model++) {
        fresh((m68k_fpu_model_t)model);
        f->null = false;
        f->command = 0x1234u;
        f->exceptional.se = 0xC123u;
        f->exceptional.man = 0x89ABCDEF01234567u;
        f->pending = true;
        CHECK_EQ(m68k_fpu_save(f, w), model == M68K_FPU_68882 ? 15u : 7u);
        CHECK(!f->pending);
        m68k_fpu_reset(f);
        CHECK_EQ(f->command, 0u);
        m68k_fpu_restore(f, w);
        CHECK_EQ(f->command, 0x1234u);
        CHECK_EQ(f->exceptional.se, 0xC123u);
        CHECK_EQ64(f->exceptional.man, 0x89ABCDEF01234567u);
        CHECK(f->pending);
        CHECK_EQ(m68k_fpu_save(f, v), model == M68K_FPU_68882 ? 15u : 7u);
        CHECK_EQ(memcmp(v, w, sizeof v), 0);
    }

    /* A null frame is a reset. */
    fresh(M68K_FPU_68881);
    m68k_fpu_set_control(f, 4u, 0x30u);
    m68k_fpu_set_reg(f, 3u, one);
    w[0] = 0x00380000u; /* whose size says nothing */
    m68k_fpu_restore(f, w);
    CHECK_EQ(f->fpcr, 0u);
    CHECK_EQ64(f->fp[3].man, ~0ull);
    CHECK_EQ(m68k_fpu_save(f, w), 1u);

    /* The 68881 reports an exception once; and one whose enable has gone
     * is not one any more, on either. */
    for (uint32_t model = M68K_FPU_68881; model <= M68K_FPU_68882; model++) {
        fresh((m68k_fpu_model_t)model);
        f->fpcr = M68K_FPEXC_DZ;
        f->fpsr = M68K_FPEXC_DZ;
        f->pending = true;
        CHECK_EQ(m68k_fpu_report(f), 50u);
        CHECK_EQ(m68k_fpu_report(f), model == M68K_FPU_68881 ? 0u : 50u);
        f->pending = true;
        f->fpcr = 0u;
        CHECK_EQ(m68k_fpu_report(f), 0u);
        f->fpcr = M68K_FPEXC_DZ;
        CHECK_EQ(m68k_fpu_report(f), 0u);
    }

    /* A 68881 takes the frame of the mask before it too (6.4.2). */
    fresh(M68K_FPU_68881);
    CHECK_EQ(m68k_fpu_frame_words(f, 0x3F180000u), 6u);
    CHECK_EQ(m68k_fpu_frame_words(f, 0x3F190000u), (uint32_t)-1);
    CHECK_EQ(m68k_fpu_frame_words(f, 0x01000000u), (uint32_t)-1);
    fresh(M68K_FPU_68882);
    CHECK_EQ(m68k_fpu_frame_words(f, 0x3F180000u), (uint32_t)-1);

    /* The encodings that are another's (table 4-13, note 3). */
    fresh(M68K_FPU_68881);
    for (uint32_t op_ = 0x29u; op_ <= 0x2Fu; op_++) {
        m68k_fpu_set_reg(f, 0u, one);
        m68k_fpu_set_reg(f, 1u, one);
        CHECK_EQ(m68k_fpu_operate(f, 1u << 10 | op_, one), 0u);
        CHECK_EQ(f->fp[0].se, 0u); /* FSUB: 1 less 1 */
        CHECK_EQ64(f->fp[0].man, 0u);
    }
    for (uint32_t op_ = 0x39u; op_ <= 0x3Fu; op_++) {
        m68k_fpu_set_reg(f, 0u, one);
        m68k_fpu_set_reg(f, 1u, one);
        CHECK_EQ(m68k_fpu_operate(f, 1u << 10 | op_, one), 0u);
        CHECK_EQ(f->fpsr & 0x0F000000u, /* FCMP's equal; FTST's nothing */
                 op_ == 0x39u ? M68K_FPSR_Z : 0u);
        CHECK_EQ(f->fp[0].se, 0x3FFFu);
    }
}

/* The manual's own examples of a k-factor, of 12345.678765. */
static void test_k_factor(void)
{
    static const struct {
        int32_t k;
        uint32_t w[3];
    } example[] = {
        {-5, {0x00040001u, 0x23456787u, 0x70000000u}},
        {-3, {0x00040001u, 0x23456790u, 0u}},
        {-1, {0x00040001u, 0x23457000u, 0u}},
        {0, {0x00040001u, 0x23460000u, 0u}},
        {1, {0x00040001u, 0u, 0u}},
        {3, {0x00040001u, 0x23000000u, 0u}},
        {5, {0x00040001u, 0x23460000u, 0u}},
    };
    static const uint32_t in[3] = {0x00040001u, 0x23456787u, 0x65000000u};
    uint32_t op[3];

    fresh(M68K_FPU_68881);
    CHECK_EQ(m68k_fpu_operate(&g_c.fpu, EA(M68K_FPF_P, 1u, 0u), in), 0u);
    for (uint32_t i = 0u; i < sizeof example / sizeof example[0]; i++) {
        (void)m68k_fpu_store(&g_c.fpu, STORE(M68K_FPF_P, 1u) |
                                           ((uint32_t)example[i].k & 0x7Fu),
                             0u, op);
        CHECK_EQ(op[0], example[i].w[0]);
        CHECK_EQ(op[1], example[i].w[1]);
        CHECK_EQ(op[2], example[i].w[2]);
    }
}

/* ------------------------------------------------------------------ */
/* The short way                                                       */
/* ------------------------------------------------------------------ */

static uint32_t draw(uint32_t n)
{
    static uint32_t s = 1u;

    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return (s >> 4) % n;
}

#define FIRST (1ull << 63)
#define NOT_INEXACT (0xFF00u & ~(M68K_FPEXC_INEX2 | M68K_FPEXC_INEX1))

/* The mantissas that a rounding to 24, 53 or 64 bits hesitates over: the ends,
 * the halves, and those next to them. */
static uint64_t mantissa(void)
{
    const uint64_t any = ((uint64_t)draw(1u << 28) << 40) ^ ((uint64_t)draw(1u << 28) << 20) ^
                         draw(1u << 28) ^ FIRST;
    const uint32_t cut = (draw(2u) != 0u) ? 40u : 11u;
    const uint64_t whole = (any | FIRST) & ~((1ull << cut) - 1u);

    switch (draw(10u)) {
    case 0u:
    case 1u:
        return FIRST;
    case 2u:
        return FIRST | (1ull << draw(63u));
    case 3u:
        return ~0ull;
    case 4u:
        return ~0ull << draw(63u);
    case 5u:
        return whole;
    case 6u:
        return whole | (1ull << (cut - 1u));
    case 7u:
        return (whole | (1ull << (cut - 1u))) + 1u - 2u * draw(2u);
    default:
        return any | FIRST;
    }
}

/* Exponents near the middle and near both ends of what each format has. */
static int32_t exponent(void)
{
    static const int32_t k_near[] = {16383,       16383, 16383,        16383,       16383 - 126,
                                     16383 + 127, 1,     16383 - 1022, 16383 + 1023, 0x7FFE,
                                     8192,        24575, 16383 + 31,   16383 + 15};
    const int32_t e = k_near[draw(sizeof k_near / sizeof k_near[0])] + (int32_t)draw(9u) - 4;

    return (e < 0) ? 0 : (e > 0x7FFE) ? 0x7FFE : e;
}

static m68k_fpreg_t number(int32_t e)
{
    m68k_fpreg_t r = {mantissa(), (uint16_t)((draw(2u) << 15) | (uint32_t)e)};

    if (draw(12u) == 0u) {
        r.man = 0u;
        r.se &= 0x8000u;
    }
    return r;
}

/* `r` as an operand of a format: cut, and with an exponent it has. */
static void in_memory(uint32_t fmt, m68k_fpreg_t r, uint32_t op[3])
{
    const uint32_t sign = (uint32_t)(r.se & 0x8000u) << 16;
    const int32_t e = (int32_t)(r.se & 0x7FFFu) - 16383;
    static const uint32_t k_whole[] = {0u, 1u, 2u, 0x7Fu, 0x80u, 0x7FFFu, 0x8000u,
                                       0x7FFFFFFFu, 0x80000000u};
    const uint32_t n = (draw(2u) != 0u) ? k_whole[draw(9u)] : draw(1u << 28) >> draw(28u);

    memset(op, 0, 3u * sizeof op[0]);
    switch (fmt) {
    case M68K_FPF_S:
        op[0] = sign;
        if (r.man != 0u) {
            op[0] |= ((uint32_t)((e < -126) ? 1 : (e > 127) ? 254 : e + 127) << 23) |
                     ((uint32_t)(r.man >> 40) & 0x7FFFFFu);
        }
        break;
    case M68K_FPF_D:
        op[0] = sign;
        if (r.man != 0u) {
            op[0] |= ((uint32_t)((e < -1022) ? 1 : (e > 1023) ? 2046 : e + 1023) << 20) |
                     ((uint32_t)(r.man >> 43) & 0xFFFFFu);
            op[1] = (uint32_t)(r.man >> 11);
        }
        break;
    case M68K_FPF_X:
        op[0] = ((uint32_t)r.se << 16) | draw(65536u); /* that half is nobody's */
        op[1] = (uint32_t)(r.man >> 32);
        op[2] = (uint32_t)r.man;
        break;
    default:
        op[0] = ((sign != 0u) ? 0u - n : n) &
                (0xFFFFFFFFu >> (32u - 8u * m68k_fpu_bytes[fmt]));
        break;
    }
}

static bool is_nought(m68k_fpreg_t r)
{
    return (r.se & 0x7FFFu) == 0u && r.man == 0u;
}

/* A number, and not what the compiler left beside it. */
static void only_number(m68k_fpreg_t *r)
{
    const m68k_fpreg_t v = *r;

    memset(r, 0, sizeof *r);
    r->man = v.man;
    r->se = v.se;
}

static bool same_unit(const m68k_fpu_t *a, const m68k_fpu_t *b)
{
    m68k_fpu_t u[2] = {*a, *b};

    for (uint32_t n = 0u; n < 2u; n++) {
        for (uint32_t i = 0u; i < 8u; i++) {
            only_number(&u[n].fp[i]);
        }
        only_number(&u[n].exceptional);
    }
    return memcmp(&u[0], &u[1], sizeof u[0]) == 0;
}

/*
 * m68k_fpquick.c against the long way, whose results fpu.py has: where it says
 * yes the unit is the same to the byte, and it says yes to all that is
 * ordinary, or it would be right and of no use. A 68040's forms with their own
 * precision are the 68881's with that in FPCR.
 */
static void test_quick(void)
{
    static const uint8_t k_op[] = {0x00u, 0x18u, 0x1Au, 0x20u, 0x22u, 0x23u, 0x28u, 0x38u, 0x3Au};
    static const uint8_t k_own[] = {0x40u, 0x58u, 0x5Au, 0x60u, 0x62u, 0x63u, 0x68u};
    static const uint8_t k_fmt[] = {M68K_FPF_L, M68K_FPF_S, M68K_FPF_X,
                                    M68K_FPF_W, M68K_FPF_D, M68K_FPF_B};
    uint32_t taken = 0u;

    for (uint32_t n = 0u; n < 400000u && g_failures == 0; n++) {
        const bool own = draw(4u) == 0u;
        const uint32_t op_ = own ? k_own[draw(sizeof k_own)] : k_op[draw(sizeof k_op)];
        const uint32_t twice = own ? 4u * draw(2u) : 0u; /* FDxxx */
        const uint32_t base = op_ & ~0x40u;
        const bool dyadic = base >= 0x20u && base <= 0x38u;
        const bool memory = draw(2u) != 0u;
        const uint32_t from = memory ? k_fmt[draw(6u)] : 2u;
        const uint32_t cmd = (memory ? 0x4000u : 0u) | (from << 10) | (3u << 7);
        const uint32_t enables = (draw(4u) == 0u) ? draw(256u) << 8 : 0u;
        const uint32_t mode = draw(4u) << 4;
        const uint32_t wide = draw(4u) << 6; /* the fourth is reserved: as the first */
        const int32_t e = exponent();
        const m68k_fpreg_t y = number(e);
        const int32_t apart = (int32_t)draw(2u) * ((int32_t)draw(5u) - 2) +
                              ((int32_t)draw(3u) - 1) * 32 * (int32_t)draw(6u);
        const int32_t e2 = (draw(2u) != 0u)              ? exponent()
                           : (e + apart < 0)             ? 0
                           : (e + apart > 0x7FFE) ? 0x7FFE : e + apart;
        m68k_fpreg_t x = number(e2);
        m68k_fpu_t was;
        m68k_fpu_t q;
        m68k_fpu_t l;
        uint32_t op[3];
        uint32_t exc;
        uint32_t vector;
        bool yes;
        bool must;

        if (draw(16u) == 0u) {
            x = y;
        }
        fresh(M68K_FPU_68881);
        in_memory(memory ? from : (uint32_t)M68K_FPF_X, x, op);
        was = g_c.fpu;
        was.null = false;
        was.fp[3] = y;
        was.fp[2] = x;
        was.fpcr = enables | mode | wide;
        was.fpsr = (draw(256u) << 24 & 0x0F000000u) | draw(256u) << 16 | (draw(256u) << 8) |
                   (draw(32u) << 3);
        q = was;
        l = was;
        yes = m68k_fpu_quick(&q, cmd | op_ | twice, op);
        if (own) {
            l.fpcr = enables | mode | ((twice != 0u) ? 0x80u : 0x40u);
        }
        vector = m68k_fpu_operate_long(&l, cmd | base, op);
        exc = l.fpsr & 0xFF00u;
        if (yes) {
            taken++;
            CHECK_EQ(vector, 0u);
            CHECK(!l.pending);
            l.command = (uint16_t)(cmd | op_ | twice);
            l.fpcr = was.fpcr;
            l.exceptional = q.exceptional; /* below, once there is an exception */
            CHECK(same_unit(&q, &l));
        } else {
            CHECK(same_unit(&q, &was));
        }
        /* and what it may refuse */
        must = (exc & NOT_INEXACT) == 0u &&
               !((exc & M68K_FPEXC_INEX2) != 0u &&
                 (enables & (M68K_FPEXC_INEX2 | M68K_FPEXC_INEX1)) != 0u);
        if ((x.se & 0x7FFFu) == 0u && !is_nought(x) && (!memory || from == M68K_FPF_X)) {
            must = false; /* the least exponent there is */
        }
        if (dyadic && (y.se & 0x7FFFu) == 0u && !is_nought(y)) {
            must = false;
        }
        if (base < 0x38u && (l.fp[3].se & 0x7FFFu) == 0u && l.fp[3].man != 0u) {
            must = false;
        }
        if (base == 0x22u || base == 0x28u) {
            /* nothing left of two, or next to it: the last of 64 bits */
            const int32_t lost = (int32_t)(y.se & 0x7FFFu) - (int32_t)(l.fp[3].se & 0x7FFFu);

            must = must && !is_nought(l.fp[3]) && lost < 62;
        }
        CHECK(yes || !must);
        if (g_failures != 0) {
            printf("  case %u: %04x fpcr %04x y %04x %08x%08x x %04x %08x%08x op %08x %08x %08x\n",
                   (unsigned)n, (unsigned)(cmd | op_ | twice), (unsigned)was.fpcr, y.se,
                   (unsigned)(y.man >> 32), (unsigned)y.man, x.se, (unsigned)(x.man >> 32),
                   (unsigned)x.man, (unsigned)op[0], (unsigned)op[1], (unsigned)op[2]);
        }
    }
    CHECK(taken > 200000u);
}

/* Two numbers any distance apart, of the mantissas for which a last bit far
 * below is all that says a sum is not exact, or not a half. */
static void test_quick_sums(void)
{
    static const uint64_t k_man[] = {FIRST, FIRST | 1u, FIRST | 2u, ~0ull, ~0ull - 1u};

    for (uint32_t n = 0u; n < 5u * 5u * 2u * 2u * 3u * 4u * 132u && g_failures == 0; n++) {
        const m68k_fpreg_t y = {k_man[n % 5u], 16383u};
        const uint32_t minus = n / 25u % 2u;
        const uint32_t cmd = (2u << 10) | (3u << 7) | ((n / 50u % 2u != 0u) ? 0x28u : 0x22u);
        const uint32_t apart = n / 1200u;
        const m68k_fpreg_t x = {k_man[n / 5u % 5u],
                                (uint16_t)((minus << 15) | (16383u - apart))};
        const uint32_t op[3] = {0u, 0u, 0u};
        m68k_fpu_t q;
        m68k_fpu_t l;

        fresh(M68K_FPU_68881);
        q = g_c.fpu;
        q.null = false;
        q.fp[3] = y;
        q.fp[2] = x;
        q.fpcr = (n / 100u % 3u << 6) | (n / 300u % 4u << 4);
        l = q;
        if (m68k_fpu_quick(&q, cmd, op)) {
            (void)m68k_fpu_operate_long(&l, cmd, op);
            l.exceptional = q.exceptional;
            CHECK(same_unit(&q, &l));
        } else {
            CHECK(apart < 2u); /* it goes, or nearly */
        }
        if (g_failures != 0) {
            printf("  case %u: %04x fpcr %02x, %u apart\n", (unsigned)n, (unsigned)cmd,
                   (unsigned)q.fpcr, (unsigned)apart);
        }
    }
}

/* And FMOVE to memory. */
static void test_quick_stores(void)
{
    static const uint8_t k_fmt[] = {M68K_FPF_L, M68K_FPF_S, M68K_FPF_X,
                                    M68K_FPF_W, M68K_FPF_D, M68K_FPF_B};
    uint32_t taken = 0u;

    for (uint32_t n = 0u; n < 200000u && g_failures == 0; n++) {
        const uint32_t fmt = k_fmt[draw(6u)];
        const uint32_t bits = 8u * m68k_fpu_bytes[fmt];
        const bool whole = fmt == M68K_FPF_L || fmt == M68K_FPF_W || fmt == M68K_FPF_B;
        const uint32_t cmd = STORE(fmt, 3u);
        const m68k_fpreg_t x = number(whole ? 16383 + (int32_t)draw(bits + 6u) - 4 : exponent());
        m68k_fpu_t was;
        m68k_fpu_t q;
        m68k_fpu_t l;
        uint32_t a[3] = {0u, 0u, 0u};
        uint32_t b[3] = {0u, 0u, 0u};
        uint32_t exc;
        bool yes;
        bool must;

        fresh(M68K_FPU_68881);
        was = g_c.fpu;
        was.null = false;
        was.fp[3] = x;
        was.fpcr = ((draw(4u) == 0u) ? draw(256u) << 8 : 0u) | (draw(16u) << 4);
        was.fpsr = (draw(16u) << 24) | (draw(256u) << 16) | (draw(256u) << 8) | (draw(32u) << 3);
        q = was;
        l = was;
        yes = m68k_fpu_quick_store(&q, cmd, a);
        (void)m68k_fpu_store_long(&l, cmd, 0u, b);
        exc = l.fpsr & 0xFF00u;
        if (yes) {
            taken++;
            CHECK_EQ(memcmp(a, b, m68k_fpu_bytes[fmt] < 4u ? 4u : m68k_fpu_bytes[fmt]), 0);
            CHECK(same_unit(&q, &l));
        } else {
            CHECK(same_unit(&q, &was));
        }
        must = (exc & NOT_INEXACT) == 0u &&
               !((exc & M68K_FPEXC_INEX2) != 0u &&
                 (was.fpcr & (M68K_FPEXC_INEX2 | M68K_FPEXC_INEX1)) != 0u) &&
               ((x.se & 0x7FFFu) != 0u || is_nought(x)) &&
               !(whole && b[0] == 1u << (bits - 1u)); /* which a 68040 takes for an error */
        CHECK(yes || !must);
        if (g_failures != 0) {
            printf("  case %u: %04x fpcr %04x x %04x %08x%08x: %08x %08x %08x, %08x %08x %08x\n",
                   (unsigned)n, (unsigned)cmd, (unsigned)was.fpcr, x.se, (unsigned)(x.man >> 32),
                   (unsigned)x.man, (unsigned)a[0], (unsigned)a[1], (unsigned)a[2],
                   (unsigned)b[0], (unsigned)b[1], (unsigned)b[2]);
        }
    }
    CHECK(taken > 100000u);
}

void test_m68k_fpu(void)
{
    test_quick();
    test_quick_sums();
    test_quick_stores();
    test_dialogues();
    test_widths();
    test_violations();
    test_control_registers();
    test_movem();
    test_conditions();
    test_exceptions();
    test_frames();
    test_state();
    test_periods();
    test_k_factor();
}
