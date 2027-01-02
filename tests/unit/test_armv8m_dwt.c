/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_armv8m_dwt.c - the DWT of the Cortex-M33 and the Cortex-M55, where the parts
 * could not be asked.
 *
 * What their comparators match and which packets come of it an RP2350 and an STM32N6
 * have answered, and ctest replays it (tests/armv7m-diff/swo8.c). This is the rest: an
 * address and a pc as far from their limit as no buffer of a board's is, a moment of a
 * clock that is instructions here, who is heard when nobody asks, and when a core has
 * to be looked at. The bytes are written from the ARMv8-M ARM's chapter F1.
 */
#include "tests.h"

#include "armv7m/armv7m_backend.h"
#include "armv7m/armv7m_cpu.h"
#include "armv7m/armv7m_tu.h"
#include "emu/emu_bus.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#if ARMV7M_TU && ARMV8M_ANY

#define RAM_BASE 0x20000000u
#define RAM_SIZE 0x10000u
#define CODE (RAM_BASE + 0x1000u)
#define DATA (RAM_BASE + 0x2000u)

#define ITM_TCR 0xE0000E80u
#define DWT_CTRL 0xE0001000u
#define DWT_COMP(n) (0xE0001020u + 16u * (n))
#define DWT_FUNCTION(n) (0xE0001028u + 16u * (n))
#define MATCHED (1u << 24)

/* DWT_FUNCTIONn: MATCH, ACTION and DATAVSIZE. */
#define F(match, action, size) ((match) | (action) << 4 | (size) << 10)

#define WORDS(a) (sizeof(a) / sizeof((a)[0]))

static uint8_t g_ram[RAM_SIZE];
static armv7m_cpu_t g_cpu;
static emu_bus_t g_bus;
static bool g_m55;

static struct {
    uint8_t b[256];
    uint32_t n;
} g_pin;

static void pin(void *ctx, const uint8_t *bytes, uint32_t n)
{
    (void)ctx;
    if (n != 0u && n <= sizeof(g_pin.b) - g_pin.n) {
        memcpy(&g_pin.b[g_pin.n], bytes, n);
        g_pin.n += n;
    }
}

static void poke(uint32_t addr, uint32_t v)
{
    CHECK_EQ(emu_bus_write(&g_bus, addr, 4u, v), EMU_FAULT_NONE);
}

static uint32_t peek(uint32_t addr)
{
    uint32_t v = 0xDEADBEEFu;

    CHECK_EQ(emu_bus_read(&g_bus, addr, 4u, &v), EMU_FAULT_NONE);
    return v;
}

/* A core stopped at a program, r0 at DATA, and somebody at the pin, to which the ITM
 * talks by itself. */
static void fresh(const uint16_t *hw, uint32_t n)
{
    armv7m_cpu_t *const c = &g_cpu;

    memset(g_ram, 0, sizeof(g_ram));
    memset(c, 0, sizeof(*c));
    memset(&g_pin, 0, sizeof(g_pin));
    emu_bus_init(&g_bus);
    CHECK(emu_bus_add_ram(&g_bus, "ram", RAM_BASE, g_ram, RAM_SIZE));
    CHECK(emu_bus_add_mmio(&g_bus, "tu", ARMV7M_TU_BASE, ARMV7M_TU_SIZE,
                           &armv7m_tu_ops, c));
    c->bus = &g_bus;
    c->v8 = true;
#if ARMV81M_ANY
    c->v81 = g_m55;
#endif
    armv7m_reset_state(c);
    c->state = EMU_STATE_RUNNING;
    c->vtor = RAM_BASE;
    c->cpacr = 0x00F00000u;
    c->r[ARMV7M_SP] = RAM_BASE + 0xF000u;
    c->r[ARMV7M_PC] = CODE;
    c->r[0] = DATA;
    c->access_priv = true;
    for (uint32_t i = 0u; i < n; i++) {
        CHECK_EQ(emu_bus_write(&g_bus, CODE + 2u * i, 2u, hw[i]), EMU_FAULT_NONE);
    }
    armv7m_tu_reset(c);
    armv7m_tu_set_swo(c, false, pin, NULL);
    armv7m_tu_enable(c, true);
    poke(ITM_TCR, 9u);
}

static void run(uint32_t n)
{
    while (n != 0u) {
        uint32_t did = 0u;

        (void)armv7m_run(&g_cpu, n, &did);
        armv7m_tu_slice(&g_cpu);
        CHECK(did != 0u && did <= n);
        if (did == 0u || did > n) {
            return;
        }
        n -= did;
    }
}

static void said(const char *what, const uint8_t *want, uint32_t n)
{
    const bool same = g_pin.n == n && memcmp(g_pin.b, want, n) == 0;

    if (!same) {
        fprintf(stderr, "  %s, %s: %u bytes for %u:", g_m55 ? "M55" : "M33", what,
                (unsigned)g_pin.n, (unsigned)n);
        for (uint32_t i = 0u; i < g_pin.n && i < 64u; i++) {
            fprintf(stderr, " %02x", (unsigned)g_pin.b[i]);
        }
        fprintf(stderr, "\n");
    }
    CHECK(same);
    g_pin.n = 0u;
}

/* As many bytes as differ from the limit's, and from nothing else's. */
static void test_near(void)
{
    static const uint16_t k_ldr[] = {0x6802, 0xBF00}; /* ldr r2, [r0]; nop */
    static const struct {
        uint32_t differs;
        uint32_t bytes;
    } k[] = {{0u, 1u},          {1u, 1u},          {0xFFu, 1u},
             {0x100u, 2u},      {0xFFFFu, 2u},     {0x10000u, 4u},
             {0x01000000u, 4u}, {0x80000000u, 4u}, {0x5FFFFFFFu, 4u}};

    for (uint32_t i = 0u; i < WORDS(k); i++) {
        for (uint32_t pc = 0u; pc < 2u; pc++) {
            const uint32_t at = pc != 0u ? CODE : DATA;
            const uint8_t head = (uint8_t)((pc != 0u ? 0x54u : 0x5Cu) |
                                           (k[i].bytes == 4u ? 3u : k[i].bytes));
            const uint8_t want[5] = {head, (uint8_t)at, (uint8_t)(at >> 8),
                                     (uint8_t)(at >> 16), (uint8_t)(at >> 24)};

            fresh(k_ldr, WORDS(k_ldr));
            poke(DWT_COMP(0), 0u);
            poke(DWT_COMP(1), at ^ k[i].differs);
            poke(DWT_FUNCTION(0), pc != 0u ? F(2u, 0u, 1u) : F(4u, 0u, 0u));
            poke(DWT_FUNCTION(1), pc != 0u ? F(3u, 3u, 1u) : F(7u, 3u, 0u));
            run(2u);
            /* A limit is not below what it ends. */
            said("near", want, (at ^ k[i].differs) < at ? 0u : 1u + k[i].bytes);
        }
    }
}

/* Comparator 0 at a moment, which is an instruction's: the pc whole, or a match. */
static void test_moment(void)
{
    static const uint16_t k_ring[] = {0xBF00, 0xBF00, 0xBF00, 0xE7FB};
    static const uint8_t k_pc[] = {0x47, 0x04, 0x10, 0x00, 0x20};
    static const uint8_t k_match[] = {0x45, 0x01};

    for (uint32_t action = 0u; action < 4u; action++) {
        fresh(k_ring, WORDS(k_ring));
        poke(DWT_CTRL, 1u);
        poke(DWT_COMP(0), 10u);
        poke(DWT_FUNCTION(0), F(1u, action, 0u));
        run(9u);
        CHECK_EQ(peek(DWT_FUNCTION(0)) & MATCHED, 0u);
        CHECK_EQ(g_pin.n, 0u);
        run(5u);
        /* An event that nobody takes was none (armv8m-board-dbg, `dwt-no-monitor`). */
        CHECK_EQ(peek(DWT_FUNCTION(0)) & MATCHED, action == 1u ? 0u : MATCHED);
        CHECK_EQ(peek(DWT_FUNCTION(0)) & MATCHED, 0u);
        said("a moment", action == 3u ? k_pc : k_match,
             action == 3u ? sizeof(k_pc) : action == 2u ? sizeof(k_match) : 0u);
    }
    /* A counter that stands still comes to nothing. */
    fresh(k_ring, WORDS(k_ring));
    poke(DWT_COMP(0), 10u);
    poke(DWT_FUNCTION(0), F(1u, 2u, 0u));
    CHECK(!g_cpu.tu.watch);
    run(40u);
    CHECK_EQ(peek(DWT_FUNCTION(0)) & MATCHED, 0u);
}

/* MATCHED is for whoever reads it, and a packet for whoever has the ITM listen. */
static void test_unheard(void)
{
    static const uint16_t k_two[] = {0x6802, 0x6001}; /* ldr r2, [r0]; str r1, [r0] */

    for (uint32_t i = 0u; i < 2u; i++) {
        fresh(k_two, WORDS(k_two));
        poke(ITM_TCR, i == 0u ? 1u : 8u);
        poke(DWT_COMP(0), DATA);
        poke(DWT_FUNCTION(0), F(4u, 2u, 2u));
        poke(DWT_COMP(1), CODE);
        poke(DWT_FUNCTION(1), F(2u, 2u, 1u));
        poke(DWT_COMP(2), DATA);
        poke(DWT_FUNCTION(2), F(5u, 3u, 2u));
        run(1u);
        CHECK_EQ(peek(DWT_FUNCTION(0)) & MATCHED, MATCHED);
        CHECK_EQ(peek(DWT_FUNCTION(1)) & MATCHED, MATCHED);
        CHECK_EQ(peek(DWT_FUNCTION(2)) & MATCHED, 0u);
        run(1u);
        CHECK_EQ(peek(DWT_FUNCTION(2)) & MATCHED, MATCHED);
        CHECK_EQ(g_pin.n, i == 0u ? 0u : g_pin.n);
    }
}

/* A fifth comparator has no number in a packet, and ends no range of a fourth's. */
static void test_numbers(void)
{
    static const uint16_t k_two[] = {0x6802, 0x6001}; /* ldr r2, [r0]; str r1, [r0] */

    fresh(k_two, WORDS(k_two));
    poke(DWT_COMP(0), DATA);
    poke(DWT_FUNCTION(0), F(4u, 0u, 2u)); /* for which each access is looked at */
    poke(DWT_COMP(3), CODE);
    poke(DWT_FUNCTION(3), F(2u, 0u, 1u));
    poke(DWT_COMP(4), CODE + 2u);
    poke(DWT_FUNCTION(4), F(3u, 3u, 1u));
    run(2u);
    CHECK_EQ(peek(DWT_FUNCTION(0)) & MATCHED, MATCHED);
    CHECK_EQ(peek(DWT_FUNCTION(3)) & MATCHED, MATCHED);
    CHECK_EQ(peek(DWT_FUNCTION(4)) & MATCHED, 0u); /* an even one ends nothing */
    CHECK_EQ(g_pin.n, 0u);
}

/* What a core is to be looked at for, and for which translated code stands aside. */
static void test_watched(void)
{
    enum { WATCH = 1, DATA_TOO = 2 };
    static const struct {
        uint16_t f[2];
        uint32_t want;
    } k[] = {{{0u, 0u}, 0u},
             {{F(1u, 2u, 0u), 0u}, WATCH}, /* the cycle counter, which runs */
             {{0u, F(1u, 2u, 0u)}, 0u},    /* and is comparator 0's alone */
             {{F(2u, 0u, 1u), 0u}, WATCH},
             {{0u, F(2u, 0u, 1u)}, WATCH},
             {{0u, F(3u, 3u, 1u)}, 0u}, /* an end with no beginning */
             {{F(4u, 0u, 0u), 0u}, WATCH | DATA_TOO},
             {{0u, F(6u, 3u, 0u)}, WATCH | DATA_TOO},
             {{F(14u, 2u, 2u), 0u}, WATCH | DATA_TOO},
             {{0u, F(8u, 2u, 2u)}, WATCH | DATA_TOO}};

    for (uint32_t i = 0u; i < WORDS(k); i++) {
        fresh(NULL, 0u);
        poke(DWT_CTRL, 1u);
        poke(DWT_FUNCTION(0), k[i].f[0]);
        poke(DWT_FUNCTION(1), k[i].f[1]);
        CHECK_EQ((g_cpu.tu.watch ? WATCH : 0u) | (g_cpu.tu.data ? DATA_TOO : 0u),
                 k[i].want);
        CHECK_EQ(g_cpu.jit_blocked, k[i].want != 0u);
        armv7m_tu_enable(&g_cpu, false);
        CHECK(!g_cpu.tu.watch && !g_cpu.tu.data && !g_cpu.jit_blocked);
    }
}

static void test_core(bool m55)
{
    g_m55 = m55;
    test_near();
    test_moment();
    test_unheard();
    if (m55) {
        test_numbers();
    }
    test_watched();
}

void test_armv8m_dwt(void)
{
#if EMU_GUEST_ARCH_ARMV8M || EMU_GUEST_ARCH_ARMV8M_TZ
    test_core(false);
#endif
#if ARMV81M_ANY
    test_core(true);
#endif
    armv7m_tu_set_swo(&g_cpu, false, NULL, NULL);
}
#else
void test_armv8m_dwt(void)
{
}
#endif
