/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_armv81m_native.c - what translated code is told of a vector instruction
 * that it runs as it is (EMU_IR_NATIVE_V).
 *
 * A host with the unit is given the registers that scripts/mve-table.py says an
 * operation has, and no others: one left out would be whatever the host's had in
 * it. So each encoding is asked of the interpreter twice, from two states that are
 * the same in what the table names and nowhere else, and has to answer alike.
 */
#include "tests.h"

#include "armv7m/armv7m_cpu.h"
#include "emu/emu_ir.h"

#include "../../src/frontend/armv7m/armv81m.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define MVE_NATIVE
#include "../../src/frontend/armv7m/armv81m_mve.inc"
#undef MVE_NATIVE

static uint32_t g_seed = 0x2545F491u;

static uint32_t rnd(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed;
}

/* A word of two halves or a single that arithmetic has something to say about. */
static uint32_t value(void)
{
    static const uint32_t k[] = {0u, 0x80000000u, 0x7FFFFFFFu, 0xFFFFFFFFu, 0x3F800000u,
                                 0x7F800000u, 0x7FC00001u, 0x7FA00000u, 0x00000001u, 0x7F7FFFFFu,
                                 0x3C007C00u, 0x7E01FC00u, 0x80018000u, 0x7FFF8000u};
    const uint32_t r = rnd();

    return (r & 3u) != 0u ? k[(r >> 8) % (sizeof(k) / sizeof(k[0]))] : rnd();
}

/* Everything that is not named. */
static void fill(armv7m_cpu_t *c)
{
    for (uint32_t i = 0u; i < 32u; i++) {
        c->s[i] = value();
    }
    for (uint32_t i = 0u; i < 13u; i++) {
        c->r[i] = rnd();
    }
    c->vpr = rnd() & (VPR_P0 | VPR_MASK);
    /* N Z C V QC, AHP DN FZ RMode, FZ16 and LTPSIZE, and the flags */
    c->fpscr = (rnd() & 0xFFC8009Fu) | ((rnd() % 5u) << 16);
}

static void one(uint32_t w, uint32_t k)
{
    static armv7m_cpu_t a, b, was;
    const bool dup = (k & EMU_IR_NATIVE_V_DUP) == EMU_IR_NATIVE_V_DUP;
    const bool into = (k & EMU_IR_NATIVE_V_DUP) == EMU_IR_NATIVE_V_RDA;
    const bool cmp = (k & EMU_IR_NATIVE_V_CMP) != 0u && !dup; /* no Qd */
    const bool sel = (k & EMU_IR_NATIVE_V_P0) != 0u;
    const mve_insn_t d = armv81m_mve_decode(w);
    const bool x = (d.row->flags & F_SC) != 0u;
    const uint32_t qd = (w >> (dup ? 17 : 13)) & 7u;
    const uint32_t p = sel ? rnd() : (rnd() & 1u) ? 0xFFFFu : rnd();
    const uint32_t rm = value();
    uint32_t named = 0u;
    uint32_t pa;
    uint32_t pb;

    if ((k & EMU_IR_NATIVE_V_N) != 0u) {
        named |= 1u << ((w >> 17) & 7u);
    }
    if ((k & EMU_IR_NATIVE_V_M) != 0u && !x) {
        named |= 1u << ((w >> 1) & 7u);
    }
    if (!cmp && (((k & EMU_IR_NATIVE_V_D) != 0u && !dup) || (!sel && (p & 0xFFFFu) != 0xFFFFu))) {
        named |= 1u << qd;
    }
    fill(&a);
    fill(&b);
    for (uint32_t i = 0u; i < 32u; i++) {
        if (((named >> (i / 4u)) & 1u) != 0u) {
            b.s[i] = a.s[i];
        }
    }
    if ((k & EMU_IR_NATIVE_V_FPS) != 0u) {
        b.fpscr = a.fpscr;
    }
    was = a;
    pa = armv81m_mve_native((emu_cpu_t *)&a, w, p, rm);
    pb = armv81m_mve_native((emu_cpu_t *)&b, w, p, rm);

    const int failed = g_failures;

    if (cmp) {
        CHECK_EQ(pa, pb);
        CHECK(into || (pa & ~0xFFFFu) == 0u);
    } else {
        CHECK(memcmp(&a.s[4u * qd], &b.s[4u * qd], 16u) == 0);
        memcpy(&was.s[4u * qd], &a.s[4u * qd], 16u);
    }
    if ((k & EMU_IR_NATIVE_V_FPS) != 0u) {
        CHECK_EQ(a.fpscr, b.fpscr);
        /* flags alone, and the carry of a VADC */
        CHECK_EQ((a.fpscr ^ was.fpscr) & ~0xF800009Fu, 0u);
        was.fpscr = a.fpscr;
    }
    /* and nothing else of the guest's is touched */
    CHECK(memcmp(a.s, was.s, sizeof(a.s)) == 0);
    CHECK(memcmp(a.r, was.r, sizeof(a.r)) == 0);
    CHECK_EQ(a.fpscr, was.fpscr);
    CHECK_EQ(a.vpr, was.vpr);
    if (g_failures != failed) {
        printf("  of 0x%08x, its shape 0x%02x\n", (unsigned)w, (unsigned)k);
    }
}

void test_armv81m_native(void)
{
    static uint32_t n[MVE_NOPS];
    uint32_t with = 0u;
    uint32_t asked = 0u;

    for (uint32_t i = 0u; i < armv81m_mve_count(); i++) {
        const mve_row_t *const r = armv81m_mve_row(i);
        const uint32_t k = k_native[r->op];

        for (uint32_t t = 0u; k != 0u && t < 3000u; t++) {
            uint32_t w = r->value | (rnd() & ~r->mask);

            if ((k & EMU_IR_NATIVE_V_DUP) == EMU_IR_NATIVE_V_RDA) { /* into r0 */
                w &= r->op == MVE_VADDV || r->op == MVE_VMLADAV ? ~0xE000u : ~0xF000u;
            } else if ((k & EMU_IR_NATIVE_V_CMP) != 0u && r->op != MVE_VDUP) {
                w &= ~0x0040E000u; /* no VPT: the frontend's to take away */
            }

            const mve_insn_t d = armv81m_mve_decode(w);

            if (d.row == r && !d.refused) {
                one(w, k & ~2u);
                n[r->op]++;
                asked++;
            }
        }
    }
    for (uint32_t i = 0u; i < MVE_NOPS; i++) {
        if (k_native[i] != 0u) {
            with++;
            CHECK(n[i] >= 300u); /* every one of them was asked */
        }
    }
    CHECK_EQ(with, 118u);
    CHECK(asked > 100000u);
}
