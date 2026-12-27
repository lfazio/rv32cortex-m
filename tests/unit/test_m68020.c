/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_m68020.c - the MC68020 and the MC68030 outside their instructions:
 * exceptions and the frames they leave, three stacks, trace, and the memory
 * management unit.
 *
 * What an instruction computes is tests/m68k-check/later.py's to ask, with
 * faults at any of its accesses. The words here are the assembler's, held to
 * it by tests/m68k-check/words.py, and the expected values the 68030 User's
 * Manual's, sections 8 and 9.
 */

#include "m68k_bench.h"

/* One level of 16 pages of 4 KB from address 0, each on itself, for what is
 * asked through instructions. */
#define SMALL_TC 0x80CC4400u /* 12 of a page, 12 ignored, 4 and 4 */
static void small_tree(m68k_cpu_t *c)
{
    for (uint32_t i = 0u; i < 16u; i++) {
        put(TREE + 4u * i, 4u, (TREE + 0x100u + 0x40u * (i & 1u)) | 2u);
        put(TREE + 0x100u + 4u * i, 4u, (i << 12) | 1u);
        put(TREE + 0x140u + 4u * i, 4u, (0x10u + i) << 12 | 1u);
    }
    CHECK(m68030_mmu_set(c, 0x4C00u, ((uint64_t)0x7FFF0002u << 32) | TREE));
    CHECK(m68030_mmu_set(c, 0x4000u, SMALL_TC));
}

/* ------------------------------------------------------------------ */
/* Exceptions                                                          */
/* ------------------------------------------------------------------ */

/* What each leaves: its vector, its frame's format, the pc in it, and in six
 * words the instruction's own. */
static void test_frames(void)
{
    static const struct {
        insn_t i;
        uint32_t sr;
        uint32_t vector;
        uint32_t format;
        uint32_t length; /* the pc in the frame, from the instruction's */
    } k[] = {
        {{"trap #3", 1u, {0x4E43u}}, 0x2000u, 35u, 0u, 2u},
        {{"trap #3", 1u, {0x4E43u}}, 0x0015u, 35u, 0u, 2u},
        {{"trap #3", 1u, {0x4E43u}}, 0x1000u, 35u, 0u, 2u},
        {{"trap #3", 1u, {0x4E43u}}, 0x3700u, 35u, 0u, 2u},
        {{"trapv", 1u, {0x4E76u}}, 0x2002u, 7u, 2u, 2u},
        {{"trapt", 1u, {0x50FCu}}, 0x2000u, 7u, 2u, 2u},
        {{"trapt.w #1", 2u, {0x50FAu, 0x0001u}}, 0x2000u, 7u, 2u, 4u},
        {{"trapeq.l #1", 3u, {0x57FBu, 0x0000u, 0x0001u}}, 0x2004u, 7u, 2u, 6u},
        {{"divu.w %d0,%d1", 1u, {0x82C0u}}, 0x2000u, 5u, 2u, 2u},
        {{"divs.w #0,%d1", 2u, {0x83FCu, 0x0000u}}, 0x2000u, 5u, 2u, 4u},
        {{"divul.l %d0,%d1:%d2", 2u, {0x4C40u, 0x2001u}}, 0x2000u, 5u, 2u, 4u},
        {{"chk.w %d0,%d7", 1u, {0x4F80u}}, 0x2000u, 6u, 2u, 2u},
        {{"chk.l %d0,%d7", 1u, {0x4F00u}}, 0x2000u, 6u, 2u, 2u},
        {{"chk2.b 0x3000,%d7", 3u, {0x00F8u, 0x7800u, 0x3000u}}, 0x2000u, 6u, 2u, 6u},
        {{"ftrapt", 2u, {0xF27Cu, 0x000Fu}}, 0x2000u, 7u, 2u, 4u},
        {{"ftrapt.w #1", 3u, {0xF27Au, 0x000Fu, 0x0001u}}, 0x2000u, 7u, 2u, 6u},
        {{"illegal", 1u, {0x4AFCu}}, 0x2000u, 4u, 0u, 0u},
        {{"bkpt #1", 1u, {0x4849u}}, 0x2000u, 4u, 0u, 0u},
        /* a control register there is not */
        {{"0x4E7A 0x0805", 2u, {0x4E7Au, 0x0805u}}, 0x2000u, 4u, 0u, 0u},
        {{"0xA123", 1u, {0xA123u}}, 0x2000u, 10u, 0u, 0u},
        {{"0xFFFF", 1u, {0xFFFFu}}, 0x2000u, 11u, 0u, 0u},
        /* a user's */
        {{"move.w %sr,%d0", 1u, {0x40C0u}}, 0x0000u, 8u, 0u, 0u},
        {{"move.w %d0,%sr", 1u, {0x46C0u}}, 0x0000u, 8u, 0u, 0u},
        {{"stop #0x2000", 2u, {0x4E72u, 0x2000u}}, 0x0000u, 8u, 0u, 0u},
        {{"reset", 1u, {0x4E70u}}, 0x0000u, 8u, 0u, 0u},
        {{"rte", 1u, {0x4E73u}}, 0x0000u, 8u, 0u, 0u},
        {{"movec %d0,%vbr", 2u, {0x4E7Bu, 0x0801u}}, 0x0000u, 8u, 0u, 0u},
        {{"moves.b %d0,(%a0)", 2u, {0x0E10u, 0x0800u}}, 0x0000u, 8u, 0u, 0u},
        {{"pflusha", 2u, {0xF000u, 0x2400u}}, 0x0000u, 8u, 0u, 0u},
        {{"fsave -(%a0)", 1u, {0xF320u}}, 0x0000u, 8u, 0u, 0u},
        {{"frestore (%a0)", 1u, {0xF350u}}, 0x0000u, 8u, 0u, 0u},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        for (uint32_t later = 0u; later < 2u; later++) {
            m68k_cpu_t *const c = fresh(later ? M68K_MODEL_68030 : M68K_MODEL_68020);
            const uint32_t top = ((k[n].sr & 0x1000u) != 0u) ? MSP : ISP;
            const uint32_t sp = top - ((k[n].format == 2u) ? 12u : 8u);
            const int before = g_failures;

            if (!later && k[n].i.w[0] == 0xF000u) {
                continue; /* a 68020 has no such unit */
            }
            (void)code(CODE, &k[n].i);
            c->r[7] = 5u; /* past zero, for the bounds */
            m68k_set_sr(c, k[n].sr);
            CHECK_EQ(go(1u), 1u);
            CHECK_EQ(c->pc, HANDLER(k[n].vector));
            /* both trace bits off; the master bit stays where it was */
            CHECK_EQ(m68k_get_sr(c) & 0xFFE0u, (k[n].sr | 0x2000u) & 0x3FE0u);
            CHECK_EQ(c->r[M68K_SP], sp);
            CHECK_EQ(get(sp, 2u) & 0xFFE0u, k[n].sr & 0xFFE0u);
            CHECK_EQ(get(sp + 2u, 4u), CODE + k[n].length);
            CHECK_EQ(get(sp + 6u, 2u), (k[n].format << 12) | (4u * k[n].vector));
            if (k[n].format == 2u) {
                CHECK_EQ(get(sp + 8u, 4u), CODE);
            }
            /* and back: past it, or to it again */
            put(HANDLER(k[n].vector), 2u, 0x4E73u);
            CHECK_EQ(go(1u), 1u);
            CHECK_EQ(c->pc, CODE + k[n].length);
            CHECK_EQ(m68k_get_sr(c) & 0xFFE0u, k[n].sr & 0xFFE0u);
            CHECK_EQ(((k[n].sr & 0x1000u) != 0u) ? m68020_get_msp(c) : m68020_get_isp(c), top);
            if (g_failures != before) {
                printf("  in `%s` on a %s\n", k[n].i.what, later ? "68030" : "68020");
            }
        }
    }
}

/* The interrupt goes by the interrupt stack, with a frame on each when it
 * was the master's that was in use, and RTE takes the two. */
static void test_interrupt_stacks(void)
{
    static const insn_t nop = {"nop", 1u, {0x4E71u}};
    static const insn_t rte = {"rte", 1u, {0x4E73u}};

    for (uint32_t k = 0u; k < 3u; k++) {
        static const uint32_t srs[3] = {0x2000u, 0x3104u, 0x101Fu};
        const uint32_t sr = srs[k];
        const bool master = (sr & 0x1000u) != 0u;
        m68k_cpu_t *const c = fresh(M68K_MODEL_68030);

        (void)code(CODE, &nop);
        (void)code(HANDLER(29u), &rte);
        m68k_set_sr(c, sr);
        m68k_set_line(c, 5u, true);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(29u));
        CHECK_EQ(m68k_get_sr(c), 0x2500u | (sr & 0x1Fu));
        CHECK_EQ(c->r[M68K_SP], ISP - 8u);
        CHECK_EQ(m68020_get_msp(c), master ? MSP - 8u : MSP);
        CHECK_EQ(m68k_get_usp(c), USP);
        if (master) {
            CHECK_EQ(get(MSP - 8u, 2u), sr);
            CHECK_EQ(get(MSP - 6u, 4u), CODE);
            CHECK_EQ(get(MSP - 2u, 2u), 4u * 29u);
            CHECK_EQ(get(ISP - 8u, 2u), sr | 0x2000u);
            CHECK_EQ(get(ISP - 2u, 2u), 0x1000u | (4u * 29u));
        } else {
            CHECK_EQ(get(ISP - 8u, 2u), sr);
            CHECK_EQ(get(ISP - 2u, 2u), 4u * 29u);
        }
        CHECK_EQ(get(ISP - 6u, 4u), CODE);
        m68k_set_line(c, 5u, false);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, CODE);
        CHECK_EQ(m68k_get_sr(c), sr);
        CHECK_EQ(m68020_get_isp(c), ISP);
        CHECK_EQ(m68020_get_msp(c), MSP);
        CHECK_EQ(m68k_get_usp(c), USP);
    }
}

/* MOVEC names the pointers whichever of them is A7. */
static void test_named_stacks(void)
{
    static const insn_t set[3] = {{"movec %d0,%usp", 2u, {0x4E7Bu, 0x0800u}},
                                  {"movec %d0,%msp", 2u, {0x4E7Bu, 0x0803u}},
                                  {"movec %d0,%isp", 2u, {0x4E7Bu, 0x0804u}}};
    static const insn_t read[3] = {{"movec %usp,%d1", 2u, {0x4E7Au, 0x1800u}},
                                   {"movec %msp,%d1", 2u, {0x4E7Au, 0x1803u}},
                                   {"movec %isp,%d1", 2u, {0x4E7Au, 0x1804u}}};

    for (uint32_t m = 0u; m < 2u; m++) {
        for (uint32_t i = 0u; i < 3u; i++) {
            m68k_cpu_t *const c = fresh(M68K_MODEL_68020);
            const uint32_t want[3] = {i == 0u ? 0x1234u : USP, i == 1u ? 0x1234u : MSP,
                                      i == 2u ? 0x1234u : ISP};

            (void)code(code(CODE, &set[i]), &read[i]);
            m68k_set_sr(c, 0x2000u | (m << 12));
            c->r[0] = 0x1234u;
            CHECK_EQ(go(2u), 2u);
            CHECK_EQ(c->r[1], 0x1234u);
            CHECK_EQ(m68k_get_usp(c), want[0]);
            CHECK_EQ(m68020_get_msp(c), want[1]);
            CHECK_EQ(m68020_get_isp(c), want[2]);
            CHECK_EQ(c->r[M68K_SP], want[m ? 1u : 2u]);
        }
    }
}

static void test_control_registers(void)
{
    static const struct {
        insn_t set;
        insn_t read;
        uint32_t want[2]; /* of all ones, on each */
    } k[] = {
        {{"movec %d0,%sfc", 2u, {0x4E7Bu, 0x0000u}},
         {"movec %sfc,%a1", 2u, {0x4E7Au, 0x9000u}},
         {7u, 7u}},
        {{"movec %d0,%dfc", 2u, {0x4E7Bu, 0x0001u}},
         {"movec %dfc,%a1", 2u, {0x4E7Au, 0x9001u}},
         {7u, 7u}},
        {{"movec %d0,%vbr", 2u, {0x4E7Bu, 0x0801u}},
         {"movec %vbr,%a1", 2u, {0x4E7Au, 0x9801u}},
         {~0u, ~0u}},
        {{"movec %d0,%caar", 2u, {0x4E7Bu, 0x0802u}},
         {"movec %caar,%a1", 2u, {0x4E7Au, 0x9802u}},
         {~0u, ~0u}},
        /* the bits that clear something read as zero (6.3.1) */
        {{"movec %d0,%cacr", 2u, {0x4E7Bu, 0x0002u}},
         {"movec %cacr,%a1", 2u, {0x4E7Au, 0x9002u}},
         {3u, 0x3313u}},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        for (uint32_t later = 0u; later < 2u; later++) {
            m68k_cpu_t *const c = fresh(later ? M68K_MODEL_68030 : M68K_MODEL_68020);

            (void)code(code(CODE, &k[n].set), &k[n].read);
            c->r[0] = ~0u;
            CHECK_EQ(go(2u), 2u);
            CHECK_EQ(c->r[9], k[n].want[later]);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Trace                                                               */
/* ------------------------------------------------------------------ */

static void test_trace(void)
{
    static const struct {
        insn_t i;
        uint32_t next; /* from the instruction's */
        bool flow;     /* T0 traces it */
    } k[] = {
        {{"nop", 1u, {0x4E71u}}, 2u, false},
        {{"moveq #1,%d0", 1u, {0x7001u}}, 2u, false},
        {{"bra.b .+8", 1u, {0x6006u}}, 8u, true},
        {{"beq.b .+8", 1u, {0x6706u}}, 2u, false}, /* not taken */
        {{"bne.b .+8", 1u, {0x6606u}}, 8u, true},
        {{"jmp 8(%pc)", 2u, {0x4EFAu, 0x0008u}}, 10u, true},
        {{"bsr.b .+8", 1u, {0x6106u}}, 8u, true},
        {{"dbf %d3,.+8", 2u, {0x51CBu, 0x0006u}}, 8u, true},
        {{"move.w %d2,%sr", 1u, {0x46C2u}}, 2u, true},
        {{"ori.w #0,%sr", 2u, {0x007Cu, 0x0000u}}, 4u, true},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        for (uint32_t t = 1u; t < 3u; t++) {
            m68k_cpu_t *const c = fresh(M68K_MODEL_68030);
            const uint32_t sr = 0x2000u | (t << 14);
            const bool traced = t == 2u || k[n].flow;
            const uint32_t pushed = (k[n].i.w[0] == 0x6106u) ? 4u : 0u;
            const uint32_t sp = ISP - pushed - 12u;
            const int before = g_failures;

            (void)code(CODE, &k[n].i);
            c->r[2] = sr;
            c->r[3] = 1u;
            m68k_set_sr(c, sr);
            CHECK_EQ(go(1u), 1u);
            CHECK_EQ(c->pc, traced ? HANDLER(9u) : CODE + k[n].next);
            if (traced) {
                CHECK_EQ(c->r[M68K_SP], sp);
                CHECK_EQ(get(sp, 2u), sr);
                CHECK_EQ(get(sp + 2u, 4u), CODE + k[n].next);
                CHECK_EQ(get(sp + 6u, 2u), 0x2024u);
                CHECK_EQ(get(sp + 8u, 4u), CODE);
                CHECK_EQ(m68k_get_sr(c) & 0xE000u, 0x2000u);
            }
            if (g_failures != before) {
                printf("  in `%s` with T%u\n", k[n].i.what, (unsigned)(t - 1u));
            }
        }
    }
    {
        /* TRAP's exception first, then the trace's: its handler is what the
         * trace's frame goes back to */
        static const insn_t trap = {"trap #3", 1u, {0x4E43u}};
        m68k_cpu_t *const c = fresh(M68K_MODEL_68030);

        (void)code(CODE, &trap);
        m68k_set_sr(c, 0xA000u);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(9u));
        CHECK_EQ(c->r[M68K_SP], ISP - 20u);
        CHECK_EQ(get(ISP - 18u, 4u), HANDLER(35u));
        CHECK_EQ(get(ISP - 20u, 2u), 0x2000u);
        CHECK_EQ(get(ISP - 6u, 4u), CODE + 2u);
    }
}

/* ------------------------------------------------------------------ */
/* Faults                                                              */
/* ------------------------------------------------------------------ */

static void test_faults(void)
{
    static const struct {
        insn_t i;
        uint32_t ssw;
        uint32_t addr;
        uint32_t out;
    } k[] = {
        {{"move.b (%a0),%d0", 1u, {0x1010u}}, 0x0155u, HOLE + 2u, 0u},
        {{"move.w (%a0),%d0", 1u, {0x3010u}}, 0x0165u, HOLE + 2u, 0u},
        {{"move.l (%a0),%d0", 1u, {0x2010u}}, 0x0145u, HOLE + 2u, 0u},
        {{"move.b %d1,(%a0)", 1u, {0x1081u}}, 0x0115u, HOLE + 2u, 0x78u},
        {{"move.w %d1,(%a0)+", 1u, {0x30C1u}}, 0x0125u, HOLE + 2u, 0x5678u},
        {{"move.l %d1,-(%a0)", 1u, {0x2101u}}, 0x0105u, HOLE - 2u, 0x12345678u},
        {{"tas (%a0)", 1u, {0x4AD0u}}, 0x01D5u, HOLE + 2u, 0u},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        m68k_cpu_t *const c = fresh(M68K_MODEL_68030);
        const uint32_t sp = ISP - 92u;
        const int before = g_failures;

        (void)code(CODE, &k[n].i);
        c->r[8] = HOLE + 2u;
        c->r[0] = 0xAAAAAAAAu;
        c->r[1] = 0x12345678u;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(2u));
        CHECK_EQ(c->r[8], HOLE + 2u); /* it has not happened */
        CHECK_EQ(c->r[M68K_SP], sp);
        CHECK_EQ(get(sp, 2u), 0x2000u);
        CHECK_EQ(get(sp + 2u, 4u), CODE);
        CHECK_EQ(get(sp + 6u, 2u), 0xB008u);
        CHECK_EQ(get(sp + 10u, 2u), k[n].ssw);
        CHECK_EQ(get(sp + 0x10u, 4u), k[n].addr);
        CHECK_EQ(get(sp + 0x18u, 4u), k[n].out);
        /* the handler answers in the memory's place, and an interrupt that
         * has come in the meantime waits for the instruction */
        put(sp + 10u, 2u, k[n].ssw & ~0x0100u);
        put(sp + 0x2Cu, 4u, 0x12345699u); /* of which it takes its size */
        put(HANDLER(2u), 2u, 0x4E73u);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, CODE);
        CHECK_EQ(c->r[M68K_SP], ISP);
        m68k_set_line(c, 7u, true);
        if (k[n].i.w[0] == 0x4AD0u) {
            continue; /* its write is refused in turn */
        }
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, CODE + 2u);
        if (k[n].out == 0u) {
            CHECK_EQ(c->r[0], (n == 0u) ? 0xAAAAAA99u : (n == 1u) ? 0xAAAA5699u : 0x12345699u);
        }
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(31u));
        if (g_failures != before) {
            printf("  in `%s`\n", k[n].i.what);
        }
    }
}

/* An instruction whose words end where memory does; a jump to an odd address;
 * a stack that is not there. */
static void test_fetch_faults(void)
{
    static const insn_t jump = {"jmp 0x3001", 2u, {0x4EF8u, 0x3001u}};
    static const insn_t moveq = {"moveq #1,%d0", 1u, {0x7001u}};
    m68k_cpu_t *c = fresh(M68K_MODEL_68030);

    put(RAM_SIZE - 4u, 4u, 0x20390000u); /* move.l a long address, half of it */
    c->pc = RAM_SIZE - 4u;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->pc, HANDLER(2u));
    CHECK_EQ(get(ISP - 90u, 4u), RAM_SIZE - 4u);
    CHECK_EQ(get(ISP - 82u, 2u), 0x5006u);
    CHECK_EQ(get(ISP - 92u + 0x24u, 4u), RAM_SIZE);

    c = fresh(M68K_MODEL_68030);
    (void)code(CODE, &jump);
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->pc, HANDLER(3u));
    CHECK_EQ(get(ISP - 86u, 2u), 0xB00Cu);
    CHECK_EQ(get(ISP - 92u + 0x24u, 4u), 0x3001u);

    /* and one that a vector has */
    c = fresh(M68K_MODEL_68030);
    put(CODE, 2u, 0x4E43u); /* trap #3 */
    put(VBR + 4u * 35u, 4u, 0x3001u);
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->pc, HANDLER(3u));
    CHECK_EQ(get(ISP - 90u, 4u), CODE);
    CHECK_EQ(get(ISP - 82u, 2u), 0x3006u);
    CHECK_EQ(get(ISP - 92u + 0x18u, 4u), 0u);
    CHECK_EQ(get(ISP - 92u + 0x24u, 4u), 0x3001u);

    /* a fault while taking one, and only then */
    c = fresh(M68K_MODEL_68030);
    (void)code(CODE, &moveq);
    c->pc = HOLE;
    m68020_set_isp(c, HOLE + 0x100u);
    CHECK_EQ(go(3u), 1u);
    CHECK_EQ(c->state, EMU_STATE_HALTED);

    c = fresh(M68K_MODEL_68030);
    put(VBR + 8u, 4u, HANDLER(2u) + 1u);
    c->pc = HOLE;
    CHECK_EQ(go(3u), 1u);
    CHECK_EQ(c->state, EMU_STATE_HALTED);

    /* another exception's stack refused is a bus error like any other */
    c = fresh(M68K_MODEL_68030);
    put(CODE, 2u, 0x4E43u); /* trap #3 */
    c->ext.vbr = HOLE;
    CHECK_EQ(go(3u), 1u);
    CHECK_EQ(c->state, EMU_STATE_HALTED);
}

/* Every word of a fault's frame, on a stack that had something else in it,
 * and the handler's own status: untraced. */
static void test_fault_words(void)
{
    static const struct {
        insn_t i;
        uint32_t vector;
        uint32_t ssw;
        uint32_t addr;
        uint32_t out;
        uint32_t stage_b;
        uint32_t part;
    } k[] = {
        {{"move.w %d1,(%a0)", 1u, {0x3081u}}, 2u, 0x0125u, HOLE, 0x5678u, CODE + 4u, 1u},
        {{"move.w (%a1),(%a0)", 1u, {0x3091u}}, 2u, 0x0125u, HOLE, 0x4321u, CODE + 4u, 2u},
        {{"jmp (%a0)", 1u, {0x4ED0u}}, 2u, 0x5006u, 0u, 0u, HOLE, 0u},
        {{"jmp 1(%a0)", 2u, {0x4EE8u, 1u}}, 3u, 0x3006u, 0u, 0u, HOLE + 1u, 0u},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        for (uint32_t trace = 0u; trace < 2u; trace++) {
            m68k_cpu_t *const c = fresh(M68K_MODEL_68030);
            const uint32_t sp = ISP - 92u;
            const uint32_t sr = (trace != 0u) ? 0x6000u : 0x2000u;
            const uint32_t pc = (k[n].addr == 0u && k[n].vector == 2u) ? HOLE : CODE;

            memset(&g_ram[ISP - 0x200u], 0xA5, 0x300u);
            (void)code(CODE, &k[n].i);
            put(DATA, 2u, 0x4321u);
            c->r[8] = HOLE;
            c->r[9] = DATA;
            c->r[1] = 0x12345678u;
            m68k_set_sr(c, 0x2000u);
            if (pc == HOLE) {
                /* the jump, and then its target; a trace would be between */
                CHECK_EQ(go(1u), 1u);
            }
            m68k_set_sr(c, sr);
            CHECK_EQ(go(1u), 1u);
            CHECK_EQ(c->pc, HANDLER(k[n].vector));
            CHECK_EQ(m68k_get_sr(c), 0x2000u);
            for (uint32_t at = 0u; at < 92u; at += 2u) {
                uint32_t want = 0u;

                switch (at) {
                case 0x00u:
                    want = sr;
                    break;
                case 0x02u:
                    want = pc >> 16;
                    break;
                case 0x04u:
                    want = pc & 0xFFFFu;
                    break;
                case 0x06u:
                    want = 0xB000u + 4u * k[n].vector;
                    break;
                case 0x0Au:
                    want = k[n].ssw;
                    break;
                case 0x10u:
                    want = k[n].addr >> 16;
                    break;
                case 0x12u:
                    want = k[n].addr & 0xFFFFu;
                    break;
                case 0x1Au:
                    want = k[n].out;
                    break;
                case 0x24u:
                    want = k[n].stage_b >> 16;
                    break;
                case 0x26u:
                    want = k[n].stage_b & 0xFFFFu;
                    break;
                case 0x36u:
                    want = 0x1000u;
                    break;
                case 0x38u:
                    want = k[n].part;
                    break;
                case 0x3Au: /* one access was made before it: */
                    want = (k[n].part == 2u) ? 1u : 0u;
                    break;
                case 0x40u: /* the first, all of it, */
                    want = (k[n].part == 2u) ? 0x0301u : 0u;
                    break;
                case 0x44u: /* and what it read */
                    want = (k[n].part == 2u) ? 0x4321u : 0u;
                    break;
                default:
                    break;
                }
                CHECK_EQ(get(sp + at, 2u), want);
                if (get(sp + at, 2u) != want) {
                    printf("  word %02x of `%s`\n", (unsigned)at, k[n].i.what);
                }
            }
            CHECK_EQ(get(sp - 4u, 4u), 0xA5A5A5A5u);
            CHECK_EQ(get(ISP, 4u), 0xA5A5A5A5u);
        }
    }
}

/* What a reset does, to a core that had everything set. */
static void test_reset(void)
{
    m68k_cpu_t *const c = fresh(M68K_MODEL_68030);

    c->ext.cacr = 0x3313u;
    c->ext.caar = 0x100u;
    c->ext.sfc = 5u;
    c->ext.dfc = 6u;
    CHECK(m68030_mmu_set(c, 0x0800u, 0x12348777u));
    CHECK(m68030_mmu_set(c, 0x0C00u, 0x56788777u));
    CHECK(m68030_mmu_set(c, 0x4C00u, ((uint64_t)0x7FFF0002u << 32) | TREE));
    CHECK(m68030_mmu_set(c, 0x4000u, 0x80CC4400u));
    CHECK(c->ext.mapped);
    m68k_cpu_reset(c, CODE);
    CHECK_EQ(c->ext.vbr, 0u);
    CHECK_EQ(c->ext.cacr, 0u);
    CHECK_EQ(c->ext.caar, 0u);
    CHECK_EQ(c->ext.sfc, 0u);
    CHECK_EQ(c->ext.dfc, 0u);
    CHECK(!c->ext.mapped);
    CHECK(c->ext.direct);
    CHECK(!c->ext.flow);
    CHECK_EQ(c->ext.mmu.tc, 0x00CC4400u);
    CHECK_EQ(c->ext.mmu.tt0, 0x12340777u);
    CHECK_EQ(c->ext.mmu.tt1, 0x56780777u);
    CHECK_EQ(m68k_get_sr(c), 0x2700u);
    /* and the translations it had are gone, for a unit that is turned on
     * again without a flush */
    small_tree(c);
    {
        uint32_t phys;

        CHECK(m68030_translate(c, 0x5000u, 5u, false, false, &phys));
        put(TREE + 0x100u + 20u, 4u, 0x6001u);
        m68k_cpu_reset(c, CODE);
        CHECK(m68030_mmu_set(c, 0x4100u, SMALL_TC));
        CHECK(m68030_translate(c, 0x5000u, 5u, false, false, &phys));
        CHECK_EQ(phys, 0x6000u);
    }
}

/* A port is asked in the largest aligned pieces it takes, and the bytes are
 * put together in their order. */
static void test_ports(void)
{
    enum { WIDE = 0xFFE00000u, HALF = 0xFFD00000u, NARROW = 0xFFC00000u };
    static const struct {
        uint32_t at;
        uint32_t size;
        uint32_t n;
        uint32_t cycles[4]; /* size and offset */
    } k[] = {
        {WIDE, 4u, 1u, {0x04000000u}},
        {WIDE + 1u, 4u, 3u, {0x01000001u, 0x02000002u, 0x01000004u}},
        {WIDE + 2u, 4u, 2u, {0x02000002u, 0x02000004u}},
        {WIDE + 3u, 4u, 3u, {0x01000003u, 0x02000004u, 0x01000006u}},
        {WIDE + 2u, 2u, 1u, {0x02000002u}},
        {WIDE + 3u, 2u, 2u, {0x01000003u, 0x01000004u}},
        {WIDE + 3u, 1u, 1u, {0x01000003u}},
        {HALF, 4u, 2u, {0x02000000u, 0x02000002u}},
        {HALF + 1u, 4u, 3u, {0x01000001u, 0x02000002u, 0x01000004u}},
        {HALF + 4u, 2u, 1u, {0x02000004u}},
        {HALF + 5u, 2u, 2u, {0x01000005u, 0x01000006u}},
        {NARROW, 4u, 4u, {0x01000000u, 0x01000001u, 0x01000002u, 0x01000003u}},
        {NARROW + 6u, 2u, 2u, {0x01000006u, 0x01000007u}},
        {NARROW + 7u, 1u, 1u, {0x01000007u}},
    };
    static const struct {
        uint32_t base;
        uint32_t widths;
    } ports[] = {{WIDE, EMU_WANY}, {HALF, EMU_W8 | EMU_W16}, {NARROW, EMU_W8}};
    static const uint16_t in[5] = {0u, 0x1010u, 0x3010u, 0u, 0x2010u};
    static const uint16_t out[5] = {0u, 0x1081u, 0x3081u, 0u, 0x2081u};

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        m68k_cpu_t *const c = fresh(M68K_MODEL_68030);
        const uint32_t from = k[n].at & 0xFFu;
        const uint32_t ones = 0xFFFFFFFFu >> (32u - 8u * k[n].size);
        uint32_t want = 0u;

        for (unsigned p = 0u; p < 3u; p++) {
            const emu_region_t r = {
                .base = ports[p].base,
                .size = 0x100u,
                .ops = &k_port,
                .name = "port",
                .kind = EMU_MEM_MMIO,
                .perm = EMU_PERM_R | EMU_PERM_W,
                .widths = ports[p].widths,
            };

            CHECK(emu_bus_add(&g_bus, &r));
        }
        for (uint32_t i = 0u; i < k[n].size; i++) {
            want = (want << 8) | (from + i);
        }
        put(CODE, 2u, in[k[n].size]);
        put(CODE + 2u, 2u, out[k[n].size]);
        c->r[8] = k[n].at;
        c->r[1] = 0x89ABCDEFu;
        g_ncycles = 0u;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, CODE + 2u);
        CHECK_EQ(c->r[0] & ones, want);
        CHECK_EQ(g_ncycles, k[n].n);
        for (uint32_t i = 0u; i < k[n].n; i++) {
            CHECK_EQ(g_cycles[i], k[n].cycles[i]);
        }
        g_ncycles = 0u;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, CODE + 4u);
        CHECK_EQ(g_ncycles, 2u * k[n].n);
        want = 0u;
        for (uint32_t i = 0u; i < k[n].n; i++) {
            const uint32_t size = k[n].cycles[i] >> 24;

            CHECK_EQ(g_cycles[2u * i], k[n].cycles[i]);
            CHECK_EQ(g_cycles[2u * i + 1u] & ~(0xFFFFFFFFu >> (32u - 8u * size)), 0u);
            want = ((size == 4u) ? 0u : want << (8u * size)) | g_cycles[2u * i + 1u];
        }
        CHECK_EQ(want, 0x89ABCDEFu & ones);
    }

    /* a port that refuses is a bus error, at a long word's second half too */
    for (uint32_t n = 0u; n < 4u; n++) {
        m68k_cpu_t *const c = fresh(M68K_MODEL_68030);
        const uint32_t at = HALF + ((n >= 2u) ? 0xFEu : 0x100u);

        CHECK(emu_bus_add_mmio(&g_bus, "half", HALF, 0x100u, &k_port, NULL));
        CHECK(emu_bus_add_mmio(&g_bus, "deaf", HALF + 0x100u, 0x100u, &k_deaf, NULL));
        put(CODE, 2u, ((n & 1u) != 0u) ? 0x2081u : 0x2010u);
        c->r[8] = at;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(2u));
        CHECK_EQ(get(ISP - 92u + 0x10u, 4u), at);
        CHECK_EQ(get(ISP - 92u + 0x0Au, 2u), ((n & 1u) != 0u) ? 0x0105u : 0x0145u);
    }
}

/* RTE takes the frames there are, in whole, and refuses the rest. */
static void test_rte_formats(void)
{
    static const uint8_t length[16] = {8u, 0xFFu, 12u, 0u, 0u, 0u, 0u, 0u,
                                       0u, 20u,   32u, 0u, 0u, 0u, 0u, 0u};

    for (uint32_t f = 0u; f < 16u; f++) {
        m68k_cpu_t *const c = fresh(M68K_MODEL_68030);
        const uint32_t sp = ISP - 0x100u;

        if (f == 1u) {
            continue; /* test_interrupt_stacks */
        }
        put(CODE, 2u, 0x4E73u);
        m68020_set_isp(c, sp);
        put(sp, 2u, 0x0014u);
        put(sp + 2u, 4u, DATA);
        put(sp + 6u, 2u, (f << 12) | 0x123u);
        CHECK_EQ(go(1u), 1u);
        if (length[f] != 0u) {
            CHECK_EQ(c->pc, DATA);
            CHECK_EQ(m68k_get_sr(c), 0x0014u);
            CHECK_EQ(m68020_get_isp(c), sp + length[f]);
        } else {
            /* 11 with a version that is not this part's, too */
            CHECK_EQ(c->pc, HANDLER(14u));
            CHECK_EQ(m68020_get_isp(c), sp - 8u);
            CHECK_EQ(get(sp - 6u, 4u), CODE);
            CHECK_EQ(get(sp - 2u, 2u), 4u * 14u);
            CHECK_EQ(get(sp + 2u, 4u), DATA); /* and it is still there */
        }
    }
}

/* RTE to an odd address is that exception and not a return; and one that is
 * traced for a change of flow is, with what it returned to in the frame. */
static void test_rte_odd_and_traced(void)
{
    m68k_cpu_t *c = fresh(M68K_MODEL_68030);
    const uint32_t sp = ISP - 0x100u;

    for (uint32_t odd = 0u; odd < 2u; odd++) {
        c = fresh(M68K_MODEL_68030);
        put(CODE, 2u, 0x4E73u);
        put(sp, 2u, 0x2004u);
        put(sp + 2u, 4u, DATA + odd);
        put(sp + 6u, 2u, 0x0080u);
        m68020_set_isp(c, sp);
        m68k_set_sr(c, 0x6000u);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(m68k_get_sr(c), (odd != 0u) ? 0x2000u : 0x2004u);
        if (odd != 0u) {
            CHECK_EQ(c->pc, HANDLER(3u));
            CHECK_EQ(c->r[M68K_SP], sp - 92u);
            CHECK_EQ(get(sp - 92u, 2u), 0x6000u);
            CHECK_EQ(get(sp - 90u, 4u), CODE);
            CHECK_EQ(get(sp - 92u + 0x0Au, 2u), 0x3006u);
            CHECK_EQ(get(sp - 92u + 0x24u, 4u), DATA + 1u);
            CHECK_EQ(get(sp - 92u + 0x38u, 2u), 0u);
        } else {
            CHECK_EQ(c->pc, HANDLER(9u));
            CHECK_EQ(c->r[M68K_SP], sp + 8u - 12u);
            CHECK_EQ(get(sp - 4u, 2u), 0x2004u);
            CHECK_EQ(get(sp - 2u, 4u), DATA);
            CHECK_EQ(get(sp + 2u, 2u), 0x2024u);
            CHECK_EQ(get(sp + 4u, 4u), CODE);
        }
    }
}

/* A user's TRAP whose vector is refused: the fault is the user's
 * instruction's, which is run again. */
static void test_trap_fault(void)
{
    m68k_cpu_t *const c = fresh(M68K_MODEL_68030);

    small_tree(c);
    /* the vectors from 3F80: 20 to 9F are in the next page */
    memmove(&g_ram[0x3F80], &g_ram[VBR], 0x80u);
    put(0x3F88u, 4u, 0x2300u);
    put(TREE + 0x100u + 16u, 4u, 0u);
    c->ext.vbr = 0x3F80u;
    put(CODE, 2u, 0x4E43u); /* trap #3 */
    m68k_set_sr(c, 0x0011u);
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->pc, 0x2300u);
    CHECK_EQ(m68k_get_sr(c), 0x2011u);
    CHECK_EQ(c->r[M68K_SP], ISP - 92u);
    CHECK_EQ(m68k_get_usp(c), USP);
    CHECK_EQ(get(ISP - 92u, 2u), 0x0011u);
    CHECK_EQ(get(ISP - 90u, 4u), CODE);
    CHECK_EQ(get(ISP - 92u + 0x10u, 4u), 0x3F80u + 4u * 35u);
}

/* A read that a later access's fault had made again would ask its device
 * twice. */
static void test_device_once(void)
{
    static const insn_t move = {"move.b (%a0),(%a1)", 1u, {0x1290u}};
    m68k_cpu_t *const c = fresh(M68K_MODEL_68030);

    (void)code(CODE, &move);
    c->r[8] = DEV + 5u;
    c->r[9] = HOLE;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->pc, HANDLER(2u));
    CHECK_EQ(g_reads, 1u);
    put(HANDLER(2u), 2u, 0x4E73u);
    c->r[9] = DATA; /* where the handler's table would have put it */
    CHECK_EQ(go(2u), 2u);
    CHECK_EQ(c->pc, CODE + 2u);
    CHECK_EQ(get(DATA, 1u), 0x45u);
    CHECK_EQ(g_reads, 1u);
}

/* And so has memory, however it was reached: the pointer an address came from
 * is not read again, whatever it is by then. */
static void test_pointer_once(void)
{
    static const insn_t k[2] = {{"move.b (%a2),%d2", 1u, {0x1412u}},
                                {"move.l %d1,([%a0])", 2u, {0x2181u, 0x0151u}}};

    for (uint32_t device = 0u; device < 2u; device++) {
        m68k_cpu_t *const c = fresh(M68K_MODEL_68030);
        uint32_t at = CODE;

        at = code(at, &k[0]);
        (void)code(at, &k[1]);
        put(DATA, 4u, HOLE);
        c->r[8] = DATA;
        c->r[10] = (device != 0u) ? DEV + 5u : DATA; /* what was read last */
        CHECK_EQ(go(2u), 2u);
        CHECK_EQ(c->pc, HANDLER(2u));
        put(HANDLER(2u), 2u, 0x4E73u);
        put(DATA, 4u, DATA + 0x40u);
        CHECK_EQ(go(2u), 2u);
        CHECK_EQ(c->pc, HANDLER(2u));
        CHECK_EQ(get(c->r[M68K_SP] + 0x10u, 4u), HOLE);
    }
}

/* ------------------------------------------------------------------ */
/* The memory management unit                                          */
/* ------------------------------------------------------------------ */

/*
 * The search from its flowcharts (UM 9.5.2, figures 9-26 to 9-28), for the
 * core's to be held to: the levels are listed first, then gone through.
 */
typedef struct {
    uint32_t status;
    uint32_t phys;
    uint32_t last;
} found_t;

static bool ref_load(uint32_t at, uint32_t *v)
{
    if (at >= RAM_SIZE || at + 4u > RAM_SIZE) {
        return false;
    }
    *v = get(at, 4u);
    return true;
}

static bool within(uint32_t limit_word, uint32_t index)
{
    const uint32_t limit = limit_word & 0x7FFFu;

    return ((limit_word & 0x8000u) != 0u) ? index >= limit : index <= limit;
}

static found_t reference(uint64_t root, uint32_t tc, uint32_t addr, uint32_t fc, bool write,
                         uint32_t levels, bool history)
{
    enum { FC_LEVEL, INDEX_LEVEL, POINTER_LEVEL };
    struct {
        uint32_t kind;
        uint32_t index;
        uint32_t below; /* the address's bits under this index */
    } level[7];
    uint32_t count = 0u;
    uint32_t under = 32u - ((tc >> 16) & 15u);
    const uint32_t page = (1u << ((tc >> 20) & 15u)) - 1u;
    found_t f = {0u, 0u, 0u};
    uint32_t type = (uint32_t)(root >> 32) & 3u;
    uint32_t limit = (uint32_t)(root >> 48);
    bool has_limit = true;
    uint32_t base = (uint32_t)root & 0xFFFFFFF0u;

    if ((tc & 0x01000000u) != 0u) {
        level[count].kind = FC_LEVEL;
        level[count].index = fc;
        level[count++].below = under;
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        const uint32_t bits = (tc >> (12u - 4u * i)) & 15u;

        if (bits == 0u) {
            break;
        }
        under -= bits;
        level[count].kind = INDEX_LEVEL;
        level[count].index = (addr >> under) & ((1u << bits) - 1u);
        level[count++].below = under;
    }
    level[count].kind = POINTER_LEVEL;
    level[count].index = 0u;
    level[count++].below = under;

    if (type == 1u) {
        const uint32_t first = (level[0].kind == FC_LEVEL) ? 1u : 0u;

        if (level[first].kind == INDEX_LEVEL && !within(limit, level[first].index)) {
            f.status = 0x4400u;
        } else {
            /* a page's number is what the cache keeps of the sum */
            f.phys = ((addr + base) & ~page) | (addr & page);
        }
        return f;
    }
    for (uint32_t i = 0u; i < count && i < levels; i++) {
        const bool wide = type == 3u;
        uint32_t first;
        uint32_t second;

        if (level[i].kind == INDEX_LEVEL && has_limit && !within(limit, level[i].index)) {
            f.status |= 0x4400u;
            return f;
        }
        f.last = base + level[i].index * (wide ? 8u : 4u);
        if (!ref_load(f.last, &first)) {
            f.status |= 0x8400u;
            return f;
        }
        second = first;
        if (wide && !ref_load(f.last + 4u, &second)) {
            f.status |= 0x8400u;
            return f;
        }
        f.status++;
        type = first & 3u;
        if (type == 0u || (level[i].kind == POINTER_LEVEL && type != 1u)) {
            f.status |= 0x0400u;
            return f;
        }
        f.status |= ((first & 4u) != 0u) ? 0x0800u : 0u;
        f.status |= (wide && (first & 0x100u) != 0u && fc < 4u) ? 0x2000u : 0u;
        if (type == 1u && (first & 0x10u) != 0u) {
            f.status |= 0x0200u;
        }
        if (history && (f.status & 0x2000u) == 0u) {
            uint32_t to = first | 8u;

            if (type == 1u && write && (f.status & 0x0800u) == 0u) {
                to |= 0x10u;
                f.status |= 0x0200u;
            }
            put(f.last, 4u, to);
        }
        limit = first >> 16;
        has_limit = wide;
        if (type == 1u) {
            if (i + 1u < count && level[i].kind != POINTER_LEVEL &&
                level[i + 1u].kind == INDEX_LEVEL && wide &&
                !within(limit, level[i + 1u].index)) {
                f.status |= 0x4400u;
                return f;
            }
            f.phys = (second & 0xFFFFFF00u & ~page) +
                     (addr & ((level[i].below >= 32u) ? ~0u : (1u << level[i].below) - 1u));
            return f;
        }
        base = second & ((level[i + 1u].kind == POINTER_LEVEL) ? 0xFFFFFFFCu : 0xFFFFFFF0u);
    }
    return f;
}

/* One that a table of a few entries has on both of its sides. */
static uint32_t near_limit(void)
{
    return (draw(2u) << 15) | draw(16u);
}

/* A descriptor somewhere, most of them of a table or a page that is there. */
static uint32_t descriptor(uint32_t *second)
{
    const uint32_t k = draw(16u);
    const uint32_t type = (k == 0u) ? 0u : (k < 6u) ? 1u : (k < 11u) ? 2u : 3u;
    const uint32_t where = (draw(20u) == 0u) ? draw(0x40000000u) * 4u
                                             : TREE + 16u * draw(0x1000u) + 4u * draw(4u);
    const uint32_t flags = ((draw(8u) == 0u) ? 4u : 0u) | (draw(4u) << 3);

    *second = where;
    if (draw(2u) != 0u) { /* a long one's first word, or a short one's all */
        const uint32_t limit = (draw(4u) == 0u)   ? draw(0x10000u)
                               : (draw(4u) == 0u) ? near_limit()
                               : (draw(2u) != 0u) ? 0x7FFFu
                                                  : 0x8000u;

        return (limit << 16) | ((draw(6u) == 0u) ? 0x100u : 0u) | 0xFC00u | flags | type;
    }
    return (where & ~0xFFu) | (where & 0xF0u & ((type == 1u) ? 0u : ~0u)) | flags | type;
}

static void test_searches(void)
{
    uint32_t good = 0u;
    uint32_t seen = 0u;

    for (uint32_t n = 0u; n < 60000u; n++) {
        static m68k_cpu_t *c;
        static uint8_t was[RAM_SIZE - TREE];
        static uint32_t tc;
        const uint32_t fcs[4] = {1u, 2u, 5u, 6u};
        const uint32_t fc = fcs[draw(4u)];
        const bool write = draw(2u) != 0u;
        const uint32_t addr = (draw(3u) == 0u) ? draw(0x7FFFFFFu) * 32u + draw(32u)
                                               : draw(0x40000u);
        const uint32_t level = 1u + draw(7u);
        const uint32_t insn = 0x8000u | (level << 10) | (write ? 0u : 0x200u) | 0x100u |
                              (2u << 5) | 0x10u | fc;
        uint64_t root;
        found_t want;
        uint32_t phys;
        uint32_t want_status;
        bool ok;
        bool allowed;

        if (n % 64u == 0u) {
            uint32_t left;

            c = fresh(M68K_MODEL_68030);
            tc = 0x80000000u | (draw(4u) << 24);
            tc |= (8u + draw(8u)) << 20;
            left = 32u - ((tc >> 20) & 15u);
            for (uint32_t at = 20u; at != 0u && left != 0u; at -= 4u) {
                /* the shift, then the four, which take what is left */
                uint32_t bits = draw(((left < 15u) ? left : 15u) + 1u);

                if (at < 20u && bits == 0u) {
                    bits = 1u;
                }
                if (at == 4u) {
                    bits = left;
                }
                if (bits > 15u) {
                    break;
                }
                tc |= bits << (at - 4u);
                left -= bits;
            }
            if (left != 0u) {
                tc = 0x80C0A550u | (tc & 0x03000000u); /* the usual, of 4 KB */
            }
            for (uint32_t at = TREE; at < RAM_SIZE; at += 8u) {
                uint32_t second;

                put(at, 4u, descriptor(&second));
                put(at + 4u, 4u, (draw(2u) != 0u) ? second : descriptor(&phys));
            }
            for (uint32_t i = 0u; i < 2u; i++) {
                (void)descriptor(&phys);
                root = ((uint64_t)((draw(2u) != 0u)   ? 0x7FFFu
                                   : (draw(2u) != 0u) ? near_limit()
                                                      : draw(0x10000u))
                        << 48) |
                       ((uint64_t)((draw(12u) == 0u) ? 1u : 2u + draw(2u)) << 32) |
                       (phys & ~15u);
                CHECK(m68030_mmu_set(c, (i == 0u) ? 0x4800u : 0x4C00u, root));
            }
            CHECK(m68030_mmu_set(c, 0x4000u, tc));
        }
        root = ((tc & 0x02000000u) != 0u && fc > 3u) ? c->ext.mmu.srp : c->ext.mmu.crp;

        /* PTEST as an instruction: ptestr #fc,(a0),#level,a2 */
        memcpy(was, &g_ram[TREE], sizeof(was));
        c->ext.mapped = false; /* the code is not in these tables */
        m68020_directly(&c->ext);
        put(CODE, 2u, 0xF010u);
        put(CODE + 2u, 2u, insn);
        c->pc = CODE;
        c->r[8] = addr;
        CHECK_EQ(go(1u), 1u);
        c->ext.mapped = true;
        m68020_directly(&c->ext);
        want = reference(root, tc, addr, fc, write, level, false);
        CHECK_EQ(c->ext.mmu.mmusr, want.status);
        CHECK_EQ(c->r[10], want.last);
        CHECK(memcmp(was, &g_ram[TREE], sizeof(was)) == 0); /* it leaves no history */

        /* an access, with its history, and again from the cache */
        m68030_mmu_flush(&c->ext.mmu);
        ok = m68030_translate(c, addr, fc, write, false, &phys);
        {
            static uint8_t after[RAM_SIZE - TREE];

            memcpy(after, &g_ram[TREE], sizeof(after));
            memcpy(&g_ram[TREE], was, sizeof(was));
            want = reference(root, tc, addr, fc, write, 7u, true);
            CHECK(memcmp(after, &g_ram[TREE], sizeof(after)) == 0);
        }
        allowed = (want.status & 0xE400u) == 0u && !(write && (want.status & 0x0800u) != 0u);
        CHECK_EQ(ok, allowed);
        if (allowed) {
            const uint32_t before = (uint32_t)c->ext.mmu.searches;
            uint32_t again;

            CHECK_EQ(phys, want.phys);
            CHECK(m68030_translate(c, addr ^ 1u, fc, write, false, &again));
            CHECK_EQ(again, want.phys ^ 1u);
            CHECK_EQ((uint32_t)c->ext.mmu.searches, before);
            good++;
        }
        /* PTEST of the cache: one entry's answer */
        want_status = (want.status & 0x0A00u) | (((want.status & 0xE400u) != 0u) ? 0x8400u : 0u);
        (void)m68030_ptest(c, 0x8000u, fc, addr);
        CHECK_EQ(c->ext.mmu.mmusr & 0xFDFFu, want_status & 0xFDFFu);
        if (allowed) {
            /* the entry's own M is a write's, wherever the page came from */
            CHECK_EQ(c->ext.mmu.mmusr, want_status | (write ? 0x0200u : 0u));
        }
        seen |= want.status;
    }
    /* each of the outcomes has been met, and a good many found their page */
    CHECK_EQ(seen & 0xEE00u, 0xEE00u);
    CHECK(good > 6000u);
}

static void test_mmu_instructions(void)
{
    static const struct {
        insn_t set;
        insn_t read;
        uint32_t bytes;
        uint64_t want; /* of all ones but the type */
    } k[] = {
        {{"pmove (%a0),%tt0", 2u, {0xF010u, 0x0800u}},
         {"pmove %tt0,(%a1)", 2u, {0xF011u, 0x0A00u}},
         4u,
         0xFFFF8777u},
        {{"pmove (%a0),%tt1", 2u, {0xF010u, 0x0C00u}},
         {"pmove %tt1,(%a1)", 2u, {0xF011u, 0x0E00u}},
         4u,
         0xFFFF8777u},
        {{"pmove (%a0),%psr", 2u, {0xF010u, 0x6000u}},
         {"pmove %psr,(%a1)", 2u, {0xF011u, 0x6200u}},
         2u,
         0xEE47u},
        {{"pmove (%a0),%srp", 2u, {0xF010u, 0x4800u}},
         {"pmove %srp,(%a1)", 2u, {0xF011u, 0x4A00u}},
         8u,
         0xFFFF0003FFFFFFF0u},
        {{"pmove (%a0),%crp", 2u, {0xF010u, 0x4C00u}},
         {"pmove %crp,(%a1)", 2u, {0xF011u, 0x4E00u}},
         8u,
         0xFFFF0003FFFFFFF0u},
    };
    static const insn_t tc = {"pmove (%a0),%tc", 2u, {0xF010u, 0x4000u}};
    static const insn_t flush_all = {"pflusha", 2u, {0xF000u, 0x2400u}};
    static const insn_t flush_fc = {"pflush #1,#7", 2u, {0xF000u, 0x30F1u}};
    static const insn_t flush_one = {"pflush #5,#7,(%a2)", 2u, {0xF012u, 0x38F5u}};
    static const insn_t load_write = {"ploadw #5,(%a2)", 2u, {0xF012u, 0x2015u}};
    static const insn_t load_read = {"ploadr %d3,(%a2)", 2u, {0xF012u, 0x220Bu}};
    static const insn_t move_in = {"move.b (%a2),%d0", 1u, {0x1012u}};
    static const insn_t moves_in = {"moves.b (%a2),%d0", 2u, {0x0E12u, 0x0000u}};
    m68k_cpu_t *c;

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        c = fresh(M68K_MODEL_68030);
        (void)code(code(CODE, &k[n].set), &k[n].read);
        memset(&g_ram[DATA], 0xFF, 8u);
        c->r[8] = DATA;
        c->r[9] = DATA + 0x10u;
        CHECK_EQ(go(2u), 2u);
        CHECK_EQ(c->pc, CODE + 8u);
        CHECK_EQ(get(DATA + 0x10u, (k[n].bytes < 4u) ? 2u : 4u),
                 (uint32_t)(k[n].want >> ((k[n].bytes == 8u) ? 32u : 0u)));
        CHECK_EQ(get(DATA + 0x14u, 4u), (k[n].bytes == 8u) ? (uint32_t)k[n].want : 0u);
    }
    /* a root of no type, and a sum that is not 32, are its own exception,
     * and the register has been written but for E */
    c = fresh(M68K_MODEL_68030);
    (void)code(CODE, &k[4].set);
    c->r[8] = DATA;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->pc, HANDLER(56u));
    CHECK_EQ(get(ISP - 10u, 4u), CODE + 4u);
    CHECK_EQ(get(ISP - 6u, 2u), 0x20E0u);
    CHECK_EQ(get(ISP - 4u, 4u), CODE);
    c = fresh(M68K_MODEL_68030);
    (void)code(CODE, &tc);
    put(DATA, 4u, SMALL_TC + 0x100u);
    c->r[8] = DATA;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->pc, HANDLER(56u));
    CHECK_EQ(c->ext.mmu.tc, 0x00CC4500u);
    CHECK(!c->ext.mapped);

    /* A changed table is seen after a flush of its entry and not before, and
     * a flush of another space's leaves it. */
    c = fresh(M68K_MODEL_68030);
    small_tree(c);
    for (uint32_t i = 0u; i < 16u; i++) {
        put(0x5000u + 0x1000u * (i & 1u), 1u, 0x50u + 0x10u * (i & 1u));
    }
    {
        uint32_t at = code(CODE, &move_in);

        at = code(at, &move_in);
        at = code(at, &flush_fc);
        at = code(at, &move_in);
        at = code(at, &flush_one);
        at = code(at, &move_in);
        (void)code(code(at, &flush_all), &move_in);
    }
    c->r[10] = 0x5000u;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->r[0], 0x50u);
    put(TREE + 0x100u + 4u * 5u, 4u, 0x6001u);
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->r[0], 0x50u);
    CHECK_EQ(go(2u), 2u);
    CHECK_EQ(c->r[0], 0x50u);
    CHECK_EQ(go(2u), 2u);
    CHECK_EQ(c->r[0], 0x60u);
    put(TREE + 0x100u + 4u * 5u, 4u, 0x5001u);
    CHECK_EQ(go(2u), 2u);
    CHECK_EQ(c->r[0], 0x50u);
    CHECK_EQ(c->pc, CODE + 22u);

    /* PLOAD leaves an access's history, a write's or a read's, and a page
     * that is not there is no fault */
    c = fresh(M68K_MODEL_68030);
    small_tree(c);
    (void)code(code(CODE, &load_write), &load_read);
    c->r[10] = 0x5678u;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(get(TREE + 0x100u + 20u, 4u), 0x5019u);
    c->r[10] = 0x6789u;
    c->r[3] = 5u;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(get(TREE + 0x100u + 24u, 4u), 0x6009u);
    put(TREE + 0x100u + 28u, 4u, 0u);
    c->r[10] = 0x7000u;
    c->pc = CODE;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->pc, CODE + 4u);

    /* MOVES goes by SFC: the user's root when the supervisor has one of its
     * own, whose page is refused to nobody */
    c = fresh(M68K_MODEL_68030);
    small_tree(c);
    put(0x15000u, 1u, 0x99u);
    put(0x5000u, 1u, 0x55u);
    CHECK(m68030_mmu_set(c, 0x4800u, ((uint64_t)0x7FFF0002u << 32) | TREE));
    for (uint32_t i = 0u; i < 16u; i++) {
        put(TREE + 0x40u + 4u * i, 4u, (TREE + 0x140u) | 2u);
    }
    CHECK(m68030_mmu_set(c, 0x4C00u, ((uint64_t)0x7FFF0002u << 32) | (TREE + 0x40u)));
    CHECK(m68030_mmu_set(c, 0x4000u, SMALL_TC | 0x02000000u));
    (void)code(code(CODE, &moves_in), &move_in);
    c->ext.sfc = 1u;
    c->r[10] = 0x5000u;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->r[0], 0x99u);
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->r[0], 0x55u);
    /* the CPU's own space answers nothing here */
    c->ext.sfc = 7u;
    c->pc = CODE;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->pc, HANDLER(2u));
}

/* The words there are, from the instructions' own pages (PRM section 6), of
 * the 65,536 there could be. */
static void test_mmu_words(void)
{
    static const uint16_t k_moves[] = {
        0x0800u, 0x0900u, 0x0A00u, 0x0C00u, 0x0D00u, 0x0E00u, /* TT0, TT1 */
        0x4000u, 0x4100u, 0x4200u,                            /* TC       */
        0x4800u, 0x4900u, 0x4A00u, 0x4C00u, 0x4D00u, 0x4E00u, /* SRP, CRP */
        0x6000u, 0x6200u,                                     /* MMUSR    */
    };
    static uint8_t want[0x10000];
    static uint8_t bytes[0x10000];

    memset(want, M68030_MMU_BAD, sizeof(want));
    memset(bytes, 0, sizeof(bytes));
    for (unsigned i = 0u; i < sizeof(k_moves) / sizeof(k_moves[0]); i++) {
        want[k_moves[i]] = M68030_MMU_PMOVE;
        bytes[k_moves[i]] = (i < 9u) ? 4u : (i < 15u) ? 8u : 2u;
    }
    want[0x2400] = M68030_MMU_PFLUSHA;
    for (uint32_t fc = 0u; fc < 24u; fc++) {
        if (fc >= 2u && fc < 8u) {
            continue; /* SFC, DFC, a data register, or a number */
        }
        for (uint32_t rw = 0u; rw < 2u; rw++) {
            want[0x2000u | (rw << 9) | fc] = M68030_MMU_PLOAD;
            for (uint32_t level = 0u; level < 8u; level++) {
                want[0x8000u | (level << 10) | (rw << 9) | fc] = M68030_MMU_PTEST;
                for (uint32_t an = 0u; an < 8u && level != 0u; an++) {
                    want[0x8100u | (level << 10) | (rw << 9) | (an << 5) | fc] =
                        M68030_MMU_PTEST;
                }
            }
        }
        for (uint32_t mask = 0u; mask < 8u; mask++) {
            want[0x3000u | (mask << 5) | fc] = M68030_MMU_PFLUSH;
            want[0x3800u | (mask << 5) | fc] = M68030_MMU_PFLUSH;
        }
    }
    for (uint32_t ext = 0u; ext < 0x10000u; ext++) {
        uint32_t size;
        const m68030_mmu_op_t op = m68030_mmu_decode(ext, &size);

        CHECK_EQ(op, want[ext]);
        if (op == M68030_MMU_PMOVE) {
            CHECK_EQ(size, bytes[ext]);
        }
    }
}

/* Which of 16 pages in four spaces the cache still has, as PTEST of level 0
 * says: a bit a page. */
static void cached(m68k_cpu_t *c, uint32_t has[4])
{
    static const uint32_t k_fc[4] = {1u, 2u, 5u, 6u};

    for (uint32_t f = 0u; f < 4u; f++) {
        has[f] = 0u;
        for (uint32_t p = 0u; p < 16u; p++) {
            (void)m68030_ptest(c, 0x8000u, k_fc[f], p << 12);
            has[f] |= ((c->ext.mmu.mmusr & M68030_MMUSR_I) == 0u) ? 1u << p : 0u;
        }
    }
}

static void fill(m68k_cpu_t *c)
{
    uint32_t phys;
    uint32_t used = 0u;

    m68030_mmu_flush(&c->ext.mmu);
    /* all of it, whatever goes where: a megabyte of pages in two spaces */
    for (uint32_t p = 0u; p < 0x200u; p++) {
        CHECK(m68030_translate(c, p << 12, 1u + 4u * (p & 1u), false, false, &phys));
    }
    for (uint32_t i = 0u; i < M68030_ATC_SIZE; i++) {
        used += (c->ext.mmu.atc[i].page != M68030_ATC_NONE) ? 1u : 0u;
    }
    CHECK_EQ(used, M68030_ATC_SIZE);
    for (uint32_t p = 0u; p < 16u; p++) {
        for (uint32_t f = 0u; f < 4u; f++) {
            static const uint32_t k_fc[4] = {1u, 2u, 5u, 6u};

            CHECK(m68030_translate(c, p << 12, k_fc[(f + p) & 3u], false, false, &phys));
        }
    }
}

/* What each instruction takes out of the cache, and what it leaves. */
static void test_flushes(void)
{
    static const uint32_t k_fc[4] = {1u, 2u, 5u, 6u};
    m68k_cpu_t *const c = fresh(M68K_MODEL_68030);
    uint32_t before[4];
    uint32_t after[4];
    uint32_t had = 0u;

    small_tree(c);
    for (uint32_t n = 0u; n < 8u * 8u * 17u; n++) {
        const uint32_t mask = n & 7u;
        const uint32_t fc = (n >> 3) & 7u;
        const uint32_t page = n >> 6; /* 16: any, by the space alone */

        fill(c);
        cached(c, before);
        m68030_pflush(c, ((page == 16u) ? 0x3000u : 0x3800u) | (mask << 5) | 0x10u | fc, fc,
                      (page << 12) + 0x123u);
        cached(c, after);
        for (uint32_t f = 0u; f < 4u; f++) {
            uint32_t gone = 0u;

            if (((k_fc[f] ^ fc) & mask) == 0u) {
                gone = (page == 16u) ? 0xFFFFu : 1u << page;
            }
            CHECK_EQ(after[f], before[f] & ~gone);
            had |= before[f] & gone;
        }
    }
    CHECK_EQ(had, 0xFFFFu);

    /* a write to a root, to TC or to a transparent register does, unless it
     * is told not to; one to the status register never */
    for (uint32_t n = 0u; n < 6u; n++) {
        static const uint16_t k_ext[6] = {0x0800u, 0x0C00u, 0x4000u, 0x4800u, 0x4C00u, 0x6000u};

        for (uint32_t fd = 0u; fd < 2u; fd++) {
            const uint32_t ext = k_ext[n] | (fd << 8);
            const uint64_t v = (n < 2u)    ? 0x01000777u
                               : (n == 2u) ? SMALL_TC
                               : (n == 5u) ? 0u
                                           : ((uint64_t)0x7FFF0002u << 32) | TREE;

            fill(c);
            cached(c, before);
            CHECK((before[0] | before[1] | before[2] | before[3]) != 0u);
            CHECK(m68030_mmu_set(c, ext, v));
            cached(c, after);
            CHECK_EQ(after[0] | after[1] | after[2] | after[3],
                     (fd != 0u || n == 5u) ? before[0] | before[1] | before[2] | before[3]
                                           : 0u);
            for (uint32_t i = 0u; i < M68030_ATC_SIZE && fd == 0u && n != 5u; i++) {
                CHECK_EQ(c->ext.mmu.atc[i].page, M68030_ATC_NONE);
            }
        }
    }
    /* a flush of every space is of every entry */
    fill(c);
    m68030_pflush(c, 0x3010u, 0u, 0u);
    for (uint32_t i = 0u; i < M68030_ATC_SIZE; i++) {
        CHECK_EQ(c->ext.mmu.atc[i].page, M68030_ATC_NONE);
    }
    /* pages of another size are none of those that are there */
    fill(c);
    CHECK(m68030_mmu_set(c, 0x4100u, 0x80BD4400u));
    cached(c, after);
    CHECK_EQ(after[0] | after[1] | after[2] | after[3], 0u);
    CHECK_EQ(c->ext.mmu.offset, 0x7FFu);
    /* the smallest, and a smaller, with which the unit is not turned on */
    CHECK(m68030_mmu_set(c, 0x4000u, 0x808F4500u));
    CHECK_EQ(c->ext.mmu.offset, 0xFFu);
    CHECK(c->ext.mapped);
    CHECK(!m68030_mmu_set(c, 0x4000u, 0x807F4600u));
    CHECK(!c->ext.mapped);
    CHECK_EQ(c->ext.mmu.offset, 0xFFu);
    /* a sum that is wrong is nothing while the unit is off */
    CHECK(m68030_mmu_set(c, 0x4000u, 0x00CC4500u));
    CHECK(!c->ext.mapped);
}

/* Who may do what to a page, at the core's own accesses: a read of one that
 * is write protected is no fault and no change to it; a write is one, in
 * whichever of its two pages. */
static void test_page_rights(void)
{
    static const insn_t read = {"move.l (%a0),%d0", 1u, {0x2010u}};
    static const insn_t write = {"move.l %d1,(%a0)", 1u, {0x2081u}};
    const uint32_t page5 = TREE + 0x100u + 20u;
    const uint32_t page6 = TREE + 0x100u + 24u;
    m68k_cpu_t *c;

    for (uint32_t cross = 0u; cross < 5u; cross++) {
        /* 4: all in page 5; else so many bytes of the four */
        const uint32_t at = (cross == 4u) ? 0x5800u : 0x6000u - cross;
        const uint32_t sp = ISP - 92u;

        /* reading */
        c = fresh(M68K_MODEL_68030);
        small_tree(c);
        put(page5, 4u, 0x5005u);
        put(page6, 4u, 0x6005u);
        (void)code(code(CODE, &read), &write);
        put(at, 4u, 0x01020304u);
        c->r[8] = at;
        c->r[1] = 0x89ABCDEFu;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, CODE + 2u);
        CHECK_EQ(c->r[0], 0x01020304u);
        CHECK_EQ(get(page5, 4u), (cross != 0u) ? 0x500Du : 0x5005u);
        CHECK_EQ(get(page6, 4u), (cross != 4u) ? 0x600Du : 0x6005u);

        /* and writing, refused at its first part */
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(2u));
        CHECK_EQ(get(at, 4u), 0x01020304u);
        CHECK_EQ(get(sp + 0x10u, 4u), at);
        CHECK_EQ(get(page5, 4u) & 0x10u, 0u);

        if (cross == 0u || cross == 4u) {
            continue;
        }
        /* at its second alone, before anything is written */
        c = fresh(M68K_MODEL_68030);
        small_tree(c);
        put(page6, 4u, 0x6005u);
        (void)code(CODE, &write);
        put(at, 4u, 0x01020304u);
        c->r[8] = at;
        c->r[1] = 0x89ABCDEFu;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(2u));
        CHECK_EQ(get(at, 4u), 0x01020304u);
        CHECK_EQ(get(sp + 0x10u, 4u), 0x6000u);
        CHECK_EQ(get(sp + 0x18u, 4u), 0x89ABCDEFu & (0xFFFFFFFFu >> (8u * cross)));
        CHECK_EQ(get(sp + 0x0Au, 2u), 0x0105u | ((4u - cross) << 4));

        /* and where the second page is one there is no memory at: the first
         * part has been written, and is not again */
        c = fresh(M68K_MODEL_68030);
        small_tree(c);
        put(page6, 4u, 0x80001u);
        (void)code(CODE, &write);
        put(at, 4u, 0x01020304u);
        c->r[8] = at;
        c->r[1] = 0x89ABCDEFu;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(2u));
        CHECK_EQ(get(0x6000u - cross, cross), 0x89ABCDEFu >> (32u - 8u * cross));
        CHECK_EQ(get(sp + 0x10u, 4u), 0x6000u);
        CHECK_EQ(get(sp + 0x18u, 4u), 0x89ABCDEFu & (0xFFFFFFFFu >> (8u * cross)));
        CHECK_EQ(get(sp + 0x0Au, 2u), 0x0105u | ((4u - cross) << 4));
        CHECK_EQ(get(sp + 0x38u, 2u), 0x0101u);
    }

    /* a handler that makes the second half of a cycle in the page's place:
     * it is not asked again, and what a read got is the handler's */
    for (uint32_t n = 0u; n < 2u; n++) {
        const uint32_t sp = ISP - 92u;

        c = fresh(M68K_MODEL_68030);
        small_tree(c);
        put(page6, 4u, 0u);
        (void)code(CODE, (n == 0u) ? &read : &write);
        put(0x5FFEu, 2u, 0x0102u);
        put(HANDLER(2u), 2u, 0x4E73u);
        c->r[8] = 0x5FFEu;
        c->r[1] = 0x89ABCDEFu;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(2u));
        CHECK_EQ(get(sp + 0x10u, 4u), 0x6000u);
        put(sp + 0x0Au, 2u, get(sp + 0x0Au, 2u) & ~0x0100u);
        put(sp + 0x2Cu, 4u, 0xDEAD3344u);
        CHECK_EQ(go(2u), 2u);
        CHECK_EQ(c->pc, CODE + 2u);
        if (n == 0u) {
            CHECK_EQ(c->r[0], 0x01023344u);
        } else {
            CHECK_EQ(get(0x5FFEu, 2u), 0x89ABu);
        }

        /* or both, one after the other: the second fault knows of the first */
        c = fresh(M68K_MODEL_68030);
        small_tree(c);
        put(page5, 4u, 0u);
        put(page6, 4u, 0u);
        (void)code(CODE, (n == 0u) ? &read : &write);
        put(HANDLER(2u), 2u, 0x4E73u);
        c->r[8] = 0x5FFEu;
        c->r[1] = 0x89ABCDEFu;
        for (uint32_t half = 0u; half < 2u; half++) {
            CHECK_EQ(go(1u), 1u);
            CHECK_EQ(c->pc, HANDLER(2u));
            CHECK_EQ(get(sp + 0x10u, 4u), 0x5FFEu + 2u * half);
            CHECK_EQ(get(sp + 0x18u, 4u), (n == 0u)      ? 0u
                                          : (half == 0u) ? 0x89ABu
                                                         : 0xCDEFu);
            put(sp + 0x0Au, 2u, get(sp + 0x0Au, 2u) & ~0x0100u);
            put(sp + 0x2Cu, 4u, (half == 0u) ? 0xDEAD1122u : 0xDEAD3344u);
            CHECK_EQ(go(1u), 1u);
            CHECK_EQ(c->pc, CODE);
        }
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, CODE + 2u);
        CHECK_EQ(c->r[0], (n == 0u) ? 0x11223344u : 0u);
    }

    /* the unit is on for the instruction after the one that says so */
    c = fresh(M68K_MODEL_68030);
    small_tree(c);
    put(page5, 4u, 0x7001u);
    CHECK(m68030_mmu_set(c, 0x4000u, 0u));
    put(DATA, 4u, SMALL_TC);
    put(0x5800u, 4u, 0x55555555u);
    put(0x7800u, 4u, 0x77777777u);
    put(CODE, 4u, 0xF0114000u); /* pmove (a1),%tc */
    (void)code(CODE + 4u, &read);
    c->r[9] = DATA;
    c->r[8] = 0x5800u;
    CHECK_EQ(go(2u), 2u);
    CHECK_EQ(c->r[0], 0x77777777u);

    /* tables in a memory that takes no write: the history cannot be left */
    c = fresh(M68K_MODEL_68030);
    small_tree(c);
    {
        static uint8_t rom[0x200];
        uint32_t phys;

        memcpy(rom, &g_ram[TREE], sizeof(rom));
        for (uint32_t i = 0u; i < 16u; i++) { /* the tables' address there */
            rom[4u * i] = 0xFFu;
            rom[4u * i + 1u] = 0xE0u;
            rom[4u * i + 2u] = 0x01u;
        }
        CHECK(emu_bus_add_rom(&g_bus, "rom", 0xFFE00000u, rom, sizeof(rom)));
        CHECK(m68030_mmu_set(c, 0x4C00u, ((uint64_t)0x7FFF0002u << 32) | 0xFFE00000u));
        CHECK(!m68030_translate(c, 0x5000u, 5u, false, false, &phys));
        /* PTEST leaves none, and finds the page; of the cache it says B */
        (void)m68030_ptest(c, 0x8000u | (7u << 10) | 0x200u, 5u, 0x5000u);
        CHECK_EQ(c->ext.mmu.mmusr, 2u);
        (void)m68030_ptest(c, 0x8200u, 5u, 0x5000u);
        CHECK_EQ(c->ext.mmu.mmusr, 0x8400u);
    }
}

/* An interrupt whose vector is in a page that is not there: the fault comes
 * first, on the stacks as they were, and the interrupt after it. */
static uint32_t vector_40(void *ctx, uint32_t level)
{
    (void)ctx;
    (void)level;
    return 0x40u;
}

static void test_interrupt_fault(void)
{
    static const insn_t nop = {"nop", 1u, {0x4E71u}};

    for (uint32_t master = 0u; master < 2u; master++) {
        m68k_cpu_t *const c = fresh(M68K_MODEL_68030);

        small_tree(c);
        /* the vectors from 3F00: 40 to FF are in the next page */
        memmove(&g_ram[0x3F00], &g_ram[VBR], 0x100u);
        put(TREE + 0x100u + 16u, 4u, 0u);
        for (uint32_t i = 0u; i < 0xC0u; i++) {
            put(0x9000u + 4u * i, 4u, 0x2400u + 16u * i);
        }
        put(0x3F08u, 4u, 0x2300u);
        put(TREE + 0x100u + 12u, 4u, 0x3005u); /* and may be write protected */
        c->ext.vbr = 0x3F00u;
        c->iack = vector_40;
        (void)code(CODE, &nop);
        m68k_set_sr(c, 0x2000u | (master << 12));
        m68k_set_line(c, 5u, true);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, 0x2300u);
        CHECK_EQ(get(TREE + 0x100u + 16u, 4u), 0u);
        if (master != 0u) {
            CHECK_EQ(c->r[M68K_SP], MSP - 92u);
            CHECK_EQ(m68020_get_isp(c), ISP);
        } else {
            CHECK_EQ(c->r[M68K_SP], ISP - 92u);
            CHECK_EQ(m68020_get_msp(c), MSP);
        }
        CHECK_EQ(m68k_get_usp(c), USP);
        CHECK_EQ(get(c->r[M68K_SP], 2u), 0x2000u | (master << 12));
        CHECK_EQ(get(c->r[M68K_SP] + 2u, 4u), CODE);
        CHECK_EQ(get(c->r[M68K_SP] + 0x10u, 4u), 0x4000u);
        /* its handler puts the page there: pflusha, rte */
        put(TREE + 0x100u + 16u, 4u, 0x9001u);
        put(0x2300u, 4u, 0xF0002400u);
        put(0x2304u, 2u, 0x4E73u);
        m68k_set_sr(c, m68k_get_sr(c) | 0x0700u);
        CHECK_EQ(go(2u), 2u);
        CHECK_EQ(c->pc, CODE);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, 0x2400u);
        CHECK_EQ(m68k_get_sr(c), 0x2500u);
        CHECK_EQ(m68020_get_isp(c), ISP - 8u);
        CHECK_EQ(m68020_get_msp(c), (master != 0u) ? MSP - 8u : MSP);
        CHECK_EQ(get(ISP - 2u, 2u), (master != 0u) ? 0x1100u : 0x0100u);
    }
}

/* A frame that goes on in a page that is not there: RTE is refused with
 * nothing of it taken, and run again when the page is. */
static void test_rte_in_two_pages(void)
{
    static const insn_t rte = {"rte", 1u, {0x4E73u}};

    for (uint32_t in = 2u; in <= 92u; in += 2u) {
        m68k_cpu_t *const c = fresh(M68K_MODEL_68030);
        const uint32_t sp = 0x6000u - in;
        uint32_t taken;
        uint32_t left = 3u;

        small_tree(c);
        (void)code(CODE, &rte);
        put(sp, 2u, 0x0014u);
        put(sp + 2u, 4u, DATA);
        put(sp + 6u, 2u, 0xB008u);
        put(sp + 0x0Au, 2u, 0x0145u); /* a read refused, to be made again */
        put(sp + 0x36u, 2u, 0x1000u);
        put(sp + 0x38u, 2u, 0x0001u);
        put(sp + 0x3Au, 2u, 0x0504u); /* five registers moved, four reads */
        put(sp + 0x3Cu, 4u, 0x00ABCDEFu);
        for (uint32_t i = 0u; i < 4u; i++) {
            put(sp + 0x40u + 6u * i, 2u, 0x0302u + i);
            put(sp + 0x42u + 6u * i, 4u, 0x11111111u * (i + 1u));
        }
        put(TREE + 0x100u + 24u, 4u, 0u);
        m68020_set_isp(c, sp);
        m68020_set_msp(c, MSP);
        if (in == 92u) {
            left = 1u; /* it ends where the page does: nothing is refused */
        } else {
            CHECK_EQ(go(1u), 1u);
            CHECK_EQ(c->pc, HANDLER(2u));
            CHECK_EQ(c->r[M68K_SP], sp - 92u);
            CHECK_EQ(get(sp - 92u, 2u), 0x2000u);
            CHECK_EQ(get(sp - 90u, 4u), CODE);
            taken = get(sp - 92u + 0x10u, 4u);
            CHECK(taken >= 0x6000u && taken < 0x6000u + 92u);
            CHECK(!m68020_redoing(&c->ext.redo));
            put(TREE + 0x100u + 24u, 4u, 0x6001u);
        }
        put(HANDLER(2u), 4u, 0xF0002400u);
        put(HANDLER(2u) + 4u, 2u, 0x4E73u);
        CHECK_EQ(go(left), left);
        CHECK_EQ(c->pc, DATA);
        CHECK_EQ(m68k_get_sr(c), 0x0014u);
        CHECK_EQ(m68020_get_isp(c), sp + 92u);
        CHECK_EQ(c->ext.redo.n, 4u);
        CHECK_EQ(c->ext.redo.moved, 5u);
        CHECK_EQ(c->ext.redo.ea, 0x00ABCDEFu);
        for (uint32_t i = 0u; i < 4u; i++) {
            CHECK_EQ(c->ext.redo.was[i].nth, 2u + i);
            CHECK_EQ(c->ext.redo.was[i].parts, 3u);
            CHECK_EQ(c->ext.redo.was[i].value, 0x11111111u * (i + 1u));
        }
        CHECK(!c->ext.direct);
    }
}

/* A block of addresses let through untranslated: by the high byte and its
 * mask, the space and its mask, and the direction. */
static void test_transparent(void)
{
    static const struct {
        uint32_t tt;
        uint32_t addr;
        uint32_t fc;
        bool write;
        bool locked;
        bool through;
    } k[] = {
        {0x00008177u, 0x00005000u, 5u, false, false, true},
        {0x00000177u, 0x00005000u, 5u, false, false, false}, /* E */
        {0x00008177u, 0x01005000u, 5u, false, false, false},
        {0x00018177u, 0x01005000u, 5u, false, false, true},
        {0x40018177u, 0x41005000u, 5u, false, false, true},
        {0x40018177u, 0x42005000u, 5u, false, false, false},
        {0x00008150u, 0x00005000u, 5u, false, false, true},
        {0x00008150u, 0x00005000u, 1u, false, false, false},
        {0x00008154u, 0x00005000u, 1u, false, false, true},
        {0x00008077u, 0x00005000u, 5u, false, false, false}, /* writes */
        {0x00008077u, 0x00005000u, 5u, true, false, true},
        {0x00008277u, 0x00005000u, 5u, false, false, true}, /* reads */
        {0x00008277u, 0x00005000u, 5u, true, false, false},
        /* neither has a read-modify-write, of which each cycle asks */
        {0x00008077u, 0x00005000u, 5u, true, true, false},
        {0x00008277u, 0x00005000u, 5u, false, true, false},
        {0x00008177u, 0x00005000u, 5u, false, true, true},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        for (uint32_t which = 0u; which < 2u; which++) {
            m68k_cpu_t *const c = fresh(M68K_MODEL_68030);
            uint32_t phys = 0u;

            small_tree(c);
            put(TREE + 0x100u + 20u, 4u, 0u); /* nothing at 5000 */
            CHECK(m68030_mmu_set(c, (which == 0u) ? 0x0800u : 0x0C00u, k[n].tt));
            CHECK_EQ(m68030_translate(c, k[n].addr, k[n].fc, k[n].write, k[n].locked, &phys),
                     k[n].through);
            if (k[n].through) {
                CHECK_EQ(phys, k[n].addr);
            }
            if (!k[n].locked) {
                (void)m68030_ptest(c, k[n].write ? 0x8000u : 0x8200u, k[n].fc, k[n].addr);
                CHECK_EQ(c->ext.mmu.mmusr == 0x0040u, k[n].through);
            }
        }
    }
}

/* Code found through the unit follows it: a page's end is not the next one's
 * beginning, and one that is moved is fetched from where it is. */
static void test_mapped_code(void)
{
    static const insn_t add = {"addi.l #0x12345678,%d0", 3u, {0x0680u, 0x1234u, 0x5678u}};
    m68k_cpu_t *const c = fresh(M68K_MODEL_68030);

    small_tree(c);
    /* 5000 is at 9000 and 6000 at 3000: the instruction is on both */
    put(TREE + 0x100u + 20u, 4u, 0x9001u);
    put(TREE + 0x100u + 24u, 4u, 0x3001u);
    put(0x9FFCu, 2u, add.w[0]);
    put(0x9FFEu, 2u, add.w[1]);
    put(0x3000u, 2u, add.w[2]);
    put(0x3002u, 2u, 0x7001u); /* moveq #1,d0 */
    c->pc = 0x5FFCu;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->r[0], 0x12345678u);
    CHECK_EQ(c->pc, 0x6002u);
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->r[0], 1u);
    /* back into the page before, which is somewhere else again: bra 4F00 */
    put(TREE + 0x100u + 16u, 4u, 0xA001u);
    put(0x9000u, 4u, 0x6000FEFEu);
    put(0x8F00u, 2u, 0x7003u);
    put(0xAF00u, 2u, 0x7004u);
    c->pc = 0x5000u;
    CHECK_EQ(go(2u), 2u);
    CHECK_EQ(c->r[0], 4u);
    CHECK_EQ(c->pc, 0x4F02u);
    /* a store over it there, at its physical address, is what runs */
    put(0x3002u, 2u, 0x7002u);
    c->pc = 0x6002u;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->r[0], 2u);
    /* and a page only a supervisor has is no user's to run */
    put(TREE + 0x40u, 4u, 0x7FFFFC02u); /* long descriptors for the first */
    for (uint32_t i = 0u; i < 16u; i++) {
        put(TREE + 0x40u + 8u * i, 4u, 0x7FFFFD02u);
        put(TREE + 0x44u + 8u * i, 4u, TREE + 0x100u);
    }
    CHECK(m68030_mmu_set(c, 0x4C00u, ((uint64_t)0x7FFF0003u << 32) | (TREE + 0x40u)));
    c->pc = 0x6002u;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->pc, 0x6004u);
    m68k_set_sr(c, 0u);
    c->pc = 0x6002u;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->pc, HANDLER(2u));
    CHECK_EQ(get(ISP - 82u, 2u), 0x5002u);
}

/* The page the program is in is put elsewhere, and the instruction that says
 * so is the last from the old one. */
static void test_moving_code(void)
{
    static const insn_t k[] = {
        {"pflusha", 2u, {0xF000u, 0x2400u}},
        {"pflush #6,#7", 2u, {0xF000u, 0x30F6u}},
        {"pflush #6,#7,(%a2)", 2u, {0xF012u, 0x38F6u}},
        {"ploadr #6,(%a2)", 2u, {0xF012u, 0x2216u}},
        {"pmove (%a0),%crp", 2u, {0xF010u, 0x4C00u}},
        {"pmove (%a0),%tt1", 2u, {0xF010u, 0x0C00u}},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        m68k_cpu_t *const c = fresh(M68K_MODEL_68030);

        small_tree(c);
        for (uint32_t p = 0u; p < 2u; p++) {
            const uint32_t at = 0x5000u + 0x1000u * p;

            put(at, 2u, 0x4E71u);
            (void)code(at + 2u, &k[n]);
            put(at + 6u, 2u, 0x7001u + p); /* moveq #1 or #2,d0 */
        }
        put(DATA, 4u, (n == 5u) ? 0x01000777u : 0x7FFF0002u);
        put(DATA + 4u, 4u, TREE);
        c->r[8] = DATA;
        c->r[10] = 0x5000u;
        c->pc = 0x5000u;
        CHECK_EQ(go(1u), 1u);
        put(TREE + 0x100u + 20u, 4u, 0x6001u);
        CHECK_EQ(go(2u), 2u);
        CHECK_EQ(c->pc, 0x5008u);
        CHECK_EQ(c->r[0], 2u);
    }
}

/* One address, two programs: the supervisor's space has pages of its own. */
static void test_two_spaces(void)
{
    m68k_cpu_t *const c = fresh(M68K_MODEL_68030);

    small_tree(c);
    /* a table by function code in front: all but the user program's as the
     * others are, and that one with page 4 in 6 */
    memcpy(&g_ram[TREE + 0x400u], &g_ram[TREE], 0x200u);
    for (uint32_t i = 0u; i < 16u; i++) {
        put(TREE + 0x400u + 4u * i, 4u, (TREE + 0x500u) | 2u);
    }
    put(TREE + 0x500u + 16u, 4u, 0x6001u);
    for (uint32_t fc = 0u; fc < 8u; fc++) {
        put(TREE + 0x300u + 4u * fc, 4u, ((fc == 2u) ? TREE + 0x400u : TREE) | 2u);
    }
    CHECK(m68030_mmu_set(c, 0x4C00u, ((uint64_t)0x7FFF0002u << 32) | (TREE + 0x300u)));
    CHECK(m68030_mmu_set(c, 0x4000u, SMALL_TC | 0x01000000u));
    put(VBR + 4u * 32u, 4u, 0x4002u);
    put(0x6000u, 2u, 0x4E40u); /* the user's 4000: trap #0 */
    put(0x6002u, 2u, 0x7001u); /* ... moveq #1,d0          */
    put(0x4002u, 2u, 0x7202u); /* the supervisor's: moveq #2,d1; rte */
    put(0x4004u, 2u, 0x4E73u);
    m68k_set_sr(c, 0u);
    c->pc = 0x4000u;
    CHECK_EQ(go(3u), 3u);
    CHECK_EQ(c->pc, 0x4002u);
    CHECK_EQ(m68k_get_sr(c) & 0x2000u, 0u);
    CHECK_EQ(c->r[1], 2u);
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->r[0], 1u);
    /* and so are the numbers in it: 1.0 there, and 2.0 at the same addresses
     * of the data's */
    {
        static const insn_t pc_relative = {"fmove.x (%pc,0x20),%fp0", 3u,
                                           {0xF23Au, 0x4800u, 0x001Eu}};
        static const insn_t immediate = {"fmove.d #0x3FF0000000000000,%fp1", 6u,
                                         {0xF23Cu, 0x5480u, 0x3FF0u, 0u, 0u, 0u}};
        const uint32_t next = code(0x6100u, &pc_relative) - 0x2000u;

        (void)code(next + 0x2000u, &immediate);
        put(0x6122u, 4u, 0x3FFF0000u);
        put(0x6126u, 4u, 0x80000000u);
        put(0x4122u, 4u, 0x40000000u);
        put(0x4126u, 4u, 0x80000000u);
        put(next + 4u, 4u, 0x40000000u);
        c->pc = 0x4100u;
        CHECK_EQ(go(2u), 2u);
        CHECK_EQ(c->pc, next + 12u);
        CHECK_EQ(c->ext.fpu.fp[0].se, 0x3FFFu);
        CHECK_EQ(c->ext.fpu.fp[1].se, 0x3FFFu);
    }
}

/* A memory smaller than a page, or one that begins and ends inside of it: a
 * program runs to its last word and not past it. */
static void test_small_memories(void)
{
    static uint8_t small[0x600];
    static const struct {
        uint32_t base; /* where the memory is */
        uint32_t page; /* the page's address that goes to 0x40000 */
    } k[] = {{0x41200u, 0x5000u}, {0x40000u, 0x5000u}, {0x3FE00u, 0x5000u}, {0x40C00u, 0x5000u}};

    for (uint32_t mapped = 0u; mapped < 2u; mapped++) {
        for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
            m68k_cpu_t *const c = fresh(M68K_MODEL_68030);
            const uint32_t from = (k[n].base < 0x40000u) ? 0x40000u : k[n].base;
            const uint32_t to = k[n].base + 0x600u;
            const uint32_t moved = (mapped != 0u) ? 0x40000u - k[n].page : 0u;

            for (uint32_t i = 0u; i < 0x600u; i += 2u) { /* moveq #i,d0 */
                small[i] = 0x70u;
                small[i + 1u] = (uint8_t)(i >> 1);
            }
            CHECK(emu_bus_add_ram(&g_bus, "small", k[n].base, small, sizeof(small)));
            if (mapped != 0u) {
                small_tree(c);
                put(TREE + 0x100u + 20u, 4u, 0x40001u);
                put(TREE + 0x100u + 24u, 4u, 0x41001u);
            }
            for (uint32_t at = from; at < to; at += 2u) {
                /* forwards from the start, and each by itself */
                c->pc = at - moved;
                CHECK_EQ(go(1u), 1u);
                CHECK_EQ(c->r[0] & 0xFFu, ((at - k[n].base) >> 1) & 0xFFu);
                CHECK_EQ(c->pc, at - moved + 2u);
            }
            /* all of it at once, and there is nothing after it */
            c->pc = from - moved;
            CHECK_EQ(go((to - from) / 2u + 1u), (to - from) / 2u + 1u);
            CHECK_EQ(c->pc, HANDLER(2u));
            CHECK_EQ(get(ISP - 90u, 4u), to - moved);
            if (k[n].base > 0x40000u) {
                m68020_set_isp(c, ISP);
                c->pc = from - moved - 2u;
                CHECK_EQ(go(1u), 1u);
                CHECK_EQ(c->pc, HANDLER(2u));
            }
        }
    }
}

/* A device that changes what is where, written by the program that is in it:
 * the next instruction is the new memory's. */
static uint8_t g_bank[2][0x100];

static emu_fault_t bank_write(void *ctx, uint32_t off, uint32_t size, uint32_t val)
{
    (void)ctx;
    (void)off;
    (void)size;
    (void)emu_bus_remove(&g_bus, 0x40000u);
    CHECK(emu_bus_add_ram(&g_bus, "bank", 0x40000u, g_bank[val & 1u], sizeof(g_bank[0])));
    return EMU_FAULT_NONE;
}

static void test_bank_switch(void)
{
    static const emu_dev_ops_t ops = {dev_read, bank_write, NULL};
    m68k_cpu_t *const c = fresh(M68K_MODEL_68030);

    for (uint32_t i = 0u; i < 2u; i++) {
        g_bank[i][0] = 0x10u; /* move.b d1,(a0) */
        g_bank[i][1] = 0x81u;
        g_bank[i][2] = 0x70u; /* moveq #1 or #2,d0 */
        g_bank[i][3] = (uint8_t)(1u + i);
    }
    CHECK(emu_bus_add_ram(&g_bus, "bank", 0x40000u, g_bank[0], sizeof(g_bank[0])));
    CHECK(emu_bus_add_mmio(&g_bus, "switch", 0xFFE00000u, 0x100u, &ops, NULL));
    c->pc = 0x40000u;
    c->r[8] = 0xFFE00000u;
    c->r[1] = 1u;
    CHECK_EQ(go(2u), 2u);
    CHECK_EQ(c->r[0], 2u);
    CHECK_EQ(c->pc, 0x40004u);
}

/*
 * FMOVE and FMOVEM of the control registers at each of the 64 addresses there
 * are to be named (PRM, FMOVEM of control registers): one alone goes to a data
 * register, FPIAR alone to an address register, any to memory, and nothing is
 * stored where the program is. FPCR is the lowest in memory, whatever the mode.
 */
static void test_fp_controls(void)
{
    static const uint32_t k_value[3] = {0x0000F1F0u, 0x0A5512F8u, 0x12345679u};

    for (uint32_t n = 0u; n < 3u * 2u * 8u * 64u; n++) {
        const uint32_t ea = n & 63u;
        const uint32_t which = (n >> 6) & 7u; /* none is FPIAR, as here */
        const bool out = ((n >> 9) & 1u) != 0u;
        const m68k_model_t model = (n >= 0x800u)   ? M68K_MODEL_68040
                                   : (n >= 0x400u) ? M68K_MODEL_68030
                                                   : M68K_MODEL_68020;
        const uint32_t select = (which == 0u) ? 1u : which;
        const uint32_t many = (select & 1u) + ((select >> 1) & 1u) + (select >> 2);
        const uint32_t mode = ea >> 3;
        const uint32_t reg = ea & 7u;
        const uint32_t bytes = 4u * many;
        const bool legal = (mode == 0u)   ? many == 1u
                           : (mode == 1u) ? select == 1u
                           : (mode != 7u) ? true
                                          : reg <= (out ? 1u : 4u);
        uint32_t words = 2u;
        uint32_t at = DATA;
        uint32_t want[16];
        m68k_cpu_t *const c = fresh(model);
        const int before = g_failures;

        for (uint32_t r = 0u; r < 16u; r++) {
            c->r[r] = (r < 8u) ? 0x11110000u * r : DATA + 0x100u * (r - 8u);
        }
        put(CODE, 2u, 0xF200u | ea);
        put(CODE + 2u, 2u, 0x8000u | (out ? 0x2000u : 0u) | (which << 10));
        at = c->r[8u + reg];
        if (mode == 4u) {
            at -= bytes;
        } else if (mode == 5u) {
            put(CODE + 4u, 2u, 0x0010u);
            at += 0x10u;
            words = 3u;
        } else if (mode == 6u) {
            put(CODE + 4u, 2u, 0x0820u); /* D0, which is 0, and 32 */
            at += 0x20u;
            words = 3u;
        } else if (mode == 7u && reg == 0u) {
            put(CODE + 4u, 2u, DATA + 0x40u);
            at = DATA + 0x40u;
            words = 3u;
        } else if (mode == 7u && reg == 1u) {
            put(CODE + 4u, 4u, DATA + 0x50u);
            at = DATA + 0x50u;
            words = 4u;
        } else if (mode == 7u && reg == 2u) {
            put(CODE + 4u, 2u, 0x0060u);
            at = CODE + 4u + 0x60u;
            words = 3u;
        } else if (mode == 7u && reg == 3u) {
            put(CODE + 4u, 2u, 0x0870u);
            at = CODE + 4u + 0x70u;
            words = 3u;
        } else if (mode == 7u && reg == 4u) {
            at = CODE + 4u;
            words = 2u + 2u * many;
        }
        for (uint32_t i = 0u, m = 0u; i < 3u; i++) {
            const uint32_t bit = 4u >> i;

            if (out) {
                m68k_fpu_set_control(&c->ext.fpu, bit, k_value[i]);
            } else if (legal && (select & bit) != 0u) {
                if (mode < 2u) {
                    c->r[ea] = k_value[i];
                } else {
                    put(at + 4u * m++, 4u, k_value[i]);
                }
            }
        }
        memcpy(want, c->r, sizeof(want));
        if (legal && mode == 3u) {
            want[8u + reg] += bytes;
        } else if (legal && mode == 4u) {
            want[8u + reg] -= bytes;
        }
        CHECK_EQ(go(1u), 1u);
        if (!legal) {
            want[15] -= 8u;
            CHECK_EQ(c->pc, HANDLER(11u));
            CHECK_EQ(get(want[15] + 2u, 4u), CODE);
        } else {
            CHECK_EQ(c->pc, CODE + 2u * words);
        }
        for (uint32_t i = 0u, m = 0u; i < 3u; i++) {
            const uint32_t bit = 4u >> i;
            const bool named = legal && (select & bit) != 0u;

            CHECK_EQ(m68k_fpu_get_control(&c->ext.fpu, bit),
                     (out || named) ? k_value[i] : 0u);
            if (out && named && mode < 2u) {
                want[ea] = k_value[i];
            } else if (out && named) {
                CHECK_EQ(get(at + 4u * m++, 4u), k_value[i]);
            }
        }
        if (out && legal && mode >= 2u) {
            CHECK_EQ(get(at - 4u, 4u), 0u);
            CHECK_EQ(get(at + bytes, 4u), 0u);
        }
        CHECK_EQ(memcmp(want, c->r, sizeof(want)), 0);
        if (g_failures != before) {
            printf("  FMOVEM of controls %u %s ea %02x of a %s\n", (unsigned)which,
                   out ? "to" : "from", (unsigned)ea,
                   (model == M68K_MODEL_68040)   ? "68040"
                   : (model == M68K_MODEL_68030) ? "68030"
                                                 : "68020");
            return;
        }
    }
}

static void every_test(void)
{
    test_fp_controls();
    test_frames();
    test_interrupt_stacks();
    test_named_stacks();
    test_control_registers();
    test_trace();
    test_faults();
    test_fetch_faults();
    test_fault_words();
    test_reset();
    test_ports();
    test_rte_formats();
    test_rte_odd_and_traced();
    test_trap_fault();
    test_device_once();
    test_pointer_once();
    test_searches();
    test_mmu_instructions();
    test_mmu_words();
    test_flushes();
    test_page_rights();
    test_interrupt_fault();
    test_rte_in_two_pages();
    test_transparent();
    test_mapped_code();
    test_moving_code();
    test_two_spaces();
    test_small_memories();
    test_bank_switch();
}

void test_m68020(void)
{
    by_both(every_test);
}
