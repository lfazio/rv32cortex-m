/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_rv_fp.c - every floating-point instruction's word, by the interpreter
 * and in translated code.
 *
 * Both go to rv_hart_fp for what neither does itself, so this is about the
 * translator: which words it takes for its own, and what its host's
 * instructions say where SoftFloat says it in the other. Written for the
 * double multiply-adds, which were translated as singles on each host with an
 * FMA, x86-64 not being one then.
 */

#include <stdio.h>
#include <string.h>

#include "emu/emu_bus.h"
#include "emu/emu_ir.h"
#include "emu/emu_jit.h"
#include "rv32/rv_backend.h"
#include "rv32/rv_csr.h"
#include "rv32/rv_hart.h"
#include "rv32/rv_jit.h"

#include "tests.h"

#if RV_EXT_F && EMU_HAVE_JIT

#define CODE 0x80000000u
#define NINSN 48u
#define PARK 0x0000006Fu /* j . */

typedef struct {
    const emu_backend_t *by;
    emu_bus_t bus;
    rv_hart_t h;
    uint32_t ram[NINSN + 2u];
} side_t;

static side_t g_i = {.by = &rv_backend_interp};
static side_t g_j = {.by = &rv_backend_jit};
static uint32_t g_seed = 0x13579BDFu;

static uint32_t rnd(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed;
}

/* A number of each kind there is, in each format, and some that are no format's:
 * what matters is which ones meet. */
static uint64_t operand(void)
{
    static const uint32_t k_s[] = {0u,          0x80000000u, 0x3F800000u, 0xBF800000u,
                                   0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7F800001u,
                                   0xFFC12345u, 1u,          0x80000001u, 0x007FFFFFu,
                                   0x00800000u, 0x7F7FFFFFu, 0x3F800001u, 0x40490FDBu,
                                   0x4B800001u, 0x33800000u, 0xCF000000u, 0x4F000000u};
    static const uint64_t k_d[] = {
        0u,
        UINT64_C(0x8000000000000000),
        UINT64_C(0x3FF0000000000000),
        UINT64_C(0xBFF0000000000001),
        UINT64_C(0x7FF0000000000000),
        UINT64_C(0xFFF0000000000000),
        UINT64_C(0x7FF8000000000000),
        UINT64_C(0x7FF0000000000001),
        1u,
        UINT64_C(0x000FFFFFFFFFFFFF),
        UINT64_C(0x7FEFFFFFFFFFFFFF),
        UINT64_C(0x4008000000000000),
        UINT64_C(0xC1E0000000000000),
        UINT64_C(0x36A0000000000000),
    };
    static const uint16_t k_h[] = {0u,      0x8000u, 0x3C00u, 0xBC00u, 0x7C00u, 0xFC00u,
                                   0x7E00u, 0x7C01u, 1u,      0x8001u, 0x03FFu, 0x0400u,
                                   0x7BFFu, 0x3C01u, 0x4248u, 0x3555u};
    const uint32_t r = rnd();

    switch (r % 8u) {
    case 0u:
    case 1u:
    case 2u:
        return UINT64_C(0xFFFFFFFF00000000) | k_s[(r >> 8) % (sizeof k_s / sizeof k_s[0])];
    case 3u:
        return UINT64_C(0xFFFFFFFF00000000) | rnd();
    case 4u:
        return k_d[(r >> 8) % (sizeof k_d / sizeof k_d[0])];
    case 5u:
        return ((uint64_t)rnd() << 32) | rnd();
    case 6u:
        return UINT64_C(0xFFFFFFFFFFFF0000) | k_h[(r >> 8) % (sizeof k_h / sizeof k_h[0])];
    default:
        return UINT64_C(0xFFFFFFFFFFFF0000) | (rnd() & 0xFFFFu);
    }
}

/*
 * A word of OP-FP or of the multiply-adds: of OP-FP, each funct5 there is with
 * each format, and in half of them the rest as an instruction has it.
 */
static uint32_t word(void)
{
    static const uint8_t k_f5[] = {0x00u, 0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x08u,
                                   0x0Bu, 0x14u, 0x18u, 0x1Au, 0x1Cu, 0x1Eu};
    static const uint8_t k_rm[] = {0u, 0u, 0u, 7u, 1u, 2u, 3u, 4u};
    const uint32_t r = rnd();
    const uint32_t regs = ((r & 7u) << 7) | (((r >> 3) & 7u) << 15) | (((r >> 6) & 7u) << 20);
    const uint32_t fmt = (r >> 9) & 3u;
    const uint32_t rm = (uint32_t)k_rm[(r >> 11) & 7u] << 12;

    if (((r >> 14) & 1u) != 0u) {
        return 0x43u | (((r >> 15) & 3u) << 2) | regs | rm | (fmt << 25) |
               (((r >> 17) & 7u) << 27);
    }

    const uint32_t f5 = k_f5[(r >> 15) % sizeof k_f5];
    uint32_t w = 0x53u | regs | rm | (fmt << 25) | (f5 << 27);

    if (f5 == 0x0Bu || f5 >= 0x1Cu || (f5 == 0x08u && ((r >> 20) & 1u) != 0u)) {
        w &= ~(0x1Fu << 20); /* rs2 is part of the operation */
    } else if (f5 == 0x18u || f5 == 0x1Au) {
        w &= ~(0x1Eu << 20);
    }
    return w;
}

static void build(side_t *s)
{
    const emu_region_t r = {.base = CODE,
                            .size = sizeof(s->ram),
                            .host = (uint8_t *)s->ram,
                            .name = "ram",
                            .kind = EMU_MEM_RAM,
                            .perm = EMU_PERM_RWX,
                            .widths = EMU_WANY};

    emu_bus_init(&s->bus);
    CHECK(emu_bus_add(&s->bus, &r));
    rv_hart_init(&s->h, &s->bus, 0u);
    rv_hart_reset(&s->h, CODE);
}

/* The same `n` words from the same state; the number of registers that differ. */
static unsigned both(const uint32_t *w, unsigned n, const uint64_t *f, const uint32_t *x,
                     uint32_t fcsr)
{
    side_t *const k_side[] = {&g_i, &g_j};
    unsigned differ = 0u;

    for (unsigned k = 0u; k < 2u; k++) {
        side_t *const s = k_side[k];

        memcpy(s->ram, w, n * sizeof(w[0]));
        s->ram[n] = PARK;
        if (s->by->invalidate != NULL) {
            s->by->invalidate((emu_cpu_t *)&s->h, CODE, sizeof(s->ram));
        }
        s->h.pc = CODE;
        s->h.fcsr = fcsr;
        s->h.mstatus = (s->h.mstatus & ~MSTATUS_FS_MASK) | (2u << MSTATUS_FS_SHIFT);
        for (unsigned i = 0u; i < 32u; i++) {
            /* without D nothing writes a register's upper half, or reads it */
            s->h.f[i] = RV_EXT_D ? f[i & 7u] : (uint32_t)f[i & 7u];
            s->h.x[i] = (i == 0u) ? 0u : x[i & 7u];
        }

        const uint64_t until = s->h.minstret + n;

        while (s->h.minstret < until) {
            uint32_t did = 0u;

            (void)s->by->run((emu_cpu_t *)&s->h, 64u, &did);
            if (did == 0u) {
                break;
            }
        }
    }
    differ += g_i.h.pc != g_j.h.pc ? 1u : 0u;
    differ += g_i.h.fcsr != g_j.h.fcsr ? 1u : 0u;
    differ += g_i.h.mstatus != g_j.h.mstatus ? 1u : 0u;
    for (unsigned i = 0u; i < 32u; i++) {
        differ += g_i.h.f[i] != g_j.h.f[i] ? 1u : 0u;
        differ += g_i.h.x[i] != g_j.h.x[i] ? 1u : 0u;
    }
    return differ;
}

static bool legal(uint32_t w)
{
    uint32_t tval = 0u;

    g_i.h.mstatus |= MSTATUS_FS_MASK;
    return rv_hart_fp(&g_i.h, w, &tval) == RV_EXC_NONE;
}

static void test_words(void)
{
    emu_jit_stats_t was, is;
    unsigned ran = 0u, by_helper = 0u;

    emu_jit_get_stats(&was);
    for (unsigned t = 0u; t < 4000u; t++) {
        uint32_t w[NINSN], x[8];
        uint64_t f[8];
        const uint32_t fcsr = (rnd() % 5u) << 5;
        const unsigned n = 1u + rnd() % NINSN;

        for (unsigned i = 0u; i < 8u; i++) {
            f[i] = operand();
            x[i] = (rnd() & 1u) != 0u ? rnd() : (uint32_t)operand();
        }
        g_i.h.fcsr = fcsr;
        for (unsigned i = 0u; i < n; i++) {
            do {
                w[i] = word();
            } while (!legal(w[i]));
        }
        ran += n;
        if (both(w, n, f, x, fcsr) == 0u) {
            continue;
        }
        /* which one: the first after which they differ */
        unsigned k = 1u;

        while (k < n && both(w, k, f, x, fcsr) == 0u) {
            k++;
        }
        (void)both(w, k, f, x, fcsr);

        const uint32_t rd = (w[k - 1u] >> 7) & 0x1Fu;

        printf("    %08x after %u: f%u %08x%08x for %08x%08x, x %08x for %08x, fcsr %02x for "
               "%02x\n",
               w[k - 1u], k - 1u, rd, (uint32_t)((uint64_t)g_j.h.f[rd] >> 32),
               (uint32_t)g_j.h.f[rd], (uint32_t)((uint64_t)g_i.h.f[rd] >> 32),
               (uint32_t)g_i.h.f[rd], g_j.h.x[rd], g_i.h.x[rd], g_j.h.fcsr, g_i.h.fcsr);
        CHECK_EQ(w[k - 1u], 0u);
        by_helper++;
        if (by_helper > 7u) {
            break;
        }
    }
    emu_jit_get_stats(&is);
    printf("    %u instructions, %u blocks\n", ran, (unsigned)(is.translations - was.translations));
    CHECK(is.translations - was.translations >= 4000u);
}

/*
 * A product halfway between two singles and an addend far below it, which says
 * to which of them: what rounding twice gets wrong, and no draw above holds.
 */
static void test_ties(void)
{
    static const uint32_t k_ab[][2] = {
        {0x3F800001u, 0x3FC00000u}, /* (1 + 2^-23) * 1.5: an odd one below */
        {0x3F800003u, 0x3FC00000u}, /* ... and an even one */
        {0x40800005u, 0x3F200000u}, /* of a quarter: no tie, as near as that */
        {0x00800001u, 0x3F000000u}, /* between two subnormals */
        {0x7F7FFFFFu, 0x3F800001u}, /* past the largest */
    };
    /* the last but one a little less than the last place of a double near 1 */
    static const uint32_t k_c[] = {0x00000001u, 0x0D800000u, 0x21800000u,
                                   0x32000000u, 0x257FFFFFu, 0u};

    for (unsigned i = 0u; i < sizeof k_ab / sizeof k_ab[0]; i++) {
        for (unsigned j = 0u; j < sizeof k_c / sizeof k_c[0]; j++) {
            for (unsigned signs = 0u; signs < 8u; signs++) {
                uint32_t w[4], x[8] = {0};
                uint64_t f[8] = {0};

                f[1] = UINT64_C(0xFFFFFFFF00000000) | (k_ab[i][0] ^ (signs << 31));
                f[2] = UINT64_C(0xFFFFFFFF00000000) | (k_ab[i][1] ^ ((signs >> 1) << 31));
                f[3] = UINT64_C(0xFFFFFFFF00000000) | (k_c[j] ^ ((signs >> 2) << 31));
                for (unsigned k = 0u; k < 4u; k++) {
                    w[k] = 0x43u | (k << 2) | ((4u + k) << 7) | (1u << 15) | (2u << 20) |
                           (3u << 27);
                }
                CHECK_EQ(both(w, 4u, f, x, 0u), 0u);
            }
        }
    }
}

void test_rv_fp(void)
{
    build(&g_i);
    build(&g_j);
    CHECK(rv_backend_jit.init((emu_cpu_t *)&g_j.h));
    test_words();
    test_ties();
}

#else
void test_rv_fp(void) {}
#endif
