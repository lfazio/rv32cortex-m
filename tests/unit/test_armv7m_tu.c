/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_armv7m_tu.c - the times of the Cortex-M7's trace units, and what a
 * debugger sees of them.
 *
 * What the units match and which packets they make is the F746's to say, and
 * armv7m-board-swo holds them to it. Its cycles are not instructions, though, so
 * that comparison leaves out every timestamp and every moment; and it asks as a
 * program, never as the probe. Those are here, with the bytes written by hand
 * from the ARMv7-M ARM's appendix D4.
 */

#include "tests.h"

#include "armv7m/armv7m_cpu.h"
#include "emu/emu_bus.h"

#include <string.h>

#if ARMV7M_TU

#define RAM_BASE 0x20000000u
#define RAM_SIZE 0x10000u
#define CODE (RAM_BASE + 0x1000u)
#define RING 50u /* 49 NOPs and a branch back to the first */

#define ITM 0xE0000000u
#define ITM_TER (ITM + 0xE00u)
#define ITM_TCR (ITM + 0xE80u)
#define ITM_LAR (ITM + 0xFB0u)
#define ITM_LSR (ITM + 0xFB4u)
#define DWT 0xE0001000u
#define DWT_CYCCNT (DWT + 0x04u)
#define DWT_PCSR (DWT + 0x1Cu)
#define DWT_COMP0 (DWT + 0x20u)
#define DWT_MASK0 (DWT + 0x24u)
#define DWT_FUNCTION0 (DWT + 0x28u)
#define DWT_LSR (DWT + 0xFB4u)
#define TPIU_SPPR 0xE00400F0u
#define TPIU_FFCR 0xE0040304u

static uint8_t g_ram[RAM_SIZE];
static armv7m_cpu_t g_cpu;
static emu_bus_t g_bus;
static uint64_t g_began; /* retired, which a reset leaves */

static struct {
    uint8_t b[1u << 20];
    uint32_t n;
    uint32_t ends; /* calls that said "that is all for now" */
} g_pin;

static void pin(void *ctx, const uint8_t *bytes, uint32_t n)
{
    (void)ctx;
    if (n == 0u) {
        g_pin.ends++;
    } else if (n <= sizeof(g_pin.b) - g_pin.n) {
        memcpy(&g_pin.b[g_pin.n], bytes, n);
        g_pin.n += n;
    }
}

static void poke(uint32_t addr, uint32_t v)
{
    CHECK_EQ(emu_bus_write(&g_bus, addr, 4u, v), EMU_FAULT_NONE);
}

/* A byte to stimulus port 0. */
static void letter(uint32_t v)
{
    CHECK_EQ(emu_bus_write(&g_bus, ITM, 1u, v), EMU_FAULT_NONE);
}

static uint32_t peek(uint32_t addr)
{
    uint32_t v = 0xDEADBEEFu;

    CHECK_EQ(emu_bus_read(&g_bus, addr, 4u, &v), EMU_FAULT_NONE);
    return v;
}

static void code(const uint16_t *hw, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        g_ram[0x1000u + 2u * i] = (uint8_t)hw[i];
        g_ram[0x1001u + 2u * i] = (uint8_t)(hw[i] >> 8);
    }
}

/* A core stopped at CODE, a ring of NOPs there, somebody at the pin. */
static void fresh(void)
{
    uint16_t ring[RING];
    armv7m_cpu_t *const c = &g_cpu;

    memset(g_ram, 0, sizeof(g_ram));
    for (uint32_t i = 0u; i < RING - 1u; i++) {
        ring[i] = 0xBF00u;
    }
    ring[RING - 1u] = (uint16_t)(0xE000u | ((0u - (RING + 1u)) & 0x7FFu));
    code(ring, RING);
    emu_bus_init(&g_bus);
    CHECK(emu_bus_add_ram(&g_bus, "ram", RAM_BASE, g_ram, RAM_SIZE));
    CHECK(emu_bus_add_mmio(&g_bus, "tu", ARMV7M_TU_BASE, ARMV7M_TU_SIZE,
                           &armv7m_tu_ops, c));
    CHECK(emu_bus_add_mmio(&g_bus, "tpiu", ARMV7M_TPIU_BASE, ARMV7M_TPIU_SIZE,
                           &armv7m_tpiu_ops, c));
    armv7m_reset_state(c);
    c->bus = &g_bus;
    c->state = EMU_STATE_RUNNING;
    c->vtor = RAM_BASE;
    c->r[ARMV7M_SP] = RAM_BASE + 0xF000u;
    c->r[ARMV7M_PC] = CODE;
    c->access_priv = true;
    memset(&g_pin, 0, sizeof(g_pin));
    armv7m_tu_set_swo(c, pin, NULL);
    armv7m_tu_enable(c, true);
    g_began = c->retired;
}

/* n instructions, a slice of at most `stride` at a time. */
static void run(uint32_t n, uint32_t stride)
{
    while (n != 0u) {
        uint32_t did = 0u;

        (void)armv7m_run(&g_cpu, n < stride ? n : stride, &did);
        armv7m_tu_slice(&g_cpu);
        CHECK_EQ(did, n < stride ? n : stride);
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
        fprintf(stderr, "  %s: %u bytes for %u:", what, (unsigned)g_pin.n,
                (unsigned)n);
        for (uint32_t i = 0u; i < g_pin.n && i < 24u; i++) {
            fprintf(stderr, " %02x", (unsigned)g_pin.b[i]);
        }
        fprintf(stderr, "\n");
    }
    CHECK(same);
    g_pin.n = 0u;
}

/*
 * A byte to port 0 every so often, each with its time behind it: in one byte
 * from 1 to 6, and otherwise C0 and seven bits at a time, the lowest first
 * (D4.2.4).
 */
static void test_stamps(void)
{
    static const struct {
        uint32_t after;
        uint8_t n;
        uint8_t stamp[4];
    } k[] = {
        {1u, 1u, {0x10}},
        {6u, 1u, {0x60}},
        {7u, 2u, {0xC0, 0x07}},
        {127u, 2u, {0xC0, 0x7F}},
        {128u, 3u, {0xC0, 0x80, 0x01}},
        {16383u, 3u, {0xC0, 0xFF, 0x7F}},
        {16384u, 4u, {0xC0, 0x80, 0x80, 0x01}},
        {2u, 1u, {0x20}},
    };

    for (uint32_t stride = 1u; stride < 100000u; stride *= 317u) {
        fresh();
        poke(ITM_TER, 1u);
        poke(ITM_TCR, 3u);
        for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
            uint8_t want[6] = {0x01, (uint8_t)(0x41u + i)};

            run(k[i].after, stride);
            CHECK_EQ(g_pin.n, 0u); /* a time alone is not worth saying */
            letter(0x41u + i);
            memcpy(&want[2], k[i].stamp, k[i].n);
            /* Behind all that is said at one time: when that has gone by, or
             * nobody can say more. */
            armv7m_tu_enable(&g_cpu, true);
            said("stamp", want, 2u + k[i].n);
        }
    }

    /* Two at one time have one between them, and two registers' width. */
    static const uint8_t k_two[] = {0x02, 0x34, 0x12, 0x0B, 0x78, 0x56, 0x34, 0x12,
                                    0x50};
    fresh();
    poke(ITM_TER, 3u);
    poke(ITM_TCR, 3u);
    run(5u, 5u);
    CHECK_EQ(emu_bus_write(&g_bus, ITM, 2u, 0x1234u), EMU_FAULT_NONE);
    poke(ITM + 4u, 0x12345678u);
    run(1u, 1u);
    said("two at once", k_two, sizeof(k_two));

    /* A port that is not there, beside the last, and a byte with noise above it. */
    fresh();
    poke(ITM_TER, 0xFFFFFFFFu);
    poke(ITM_TCR, 1u);
    poke(ITM + 0x80u, 0x12345678u);
    CHECK_EQ(g_pin.n, 0u);
    CHECK_EQ(emu_bus_write(&g_bus, ITM + 0xE01u, 1u, 0xABCDEF55u), EMU_FAULT_NONE);
    CHECK_EQ(peek(ITM_TER), 0x5500u);

    /* Nothing said for long is said all the same: 1,999,999, as the F746 does. */
    static const uint8_t k_idle[] = {0xC0, 0xFF, 0x88, 0x7A};
    fresh();
    poke(ITM_TCR, 3u);
    run(1999998u, 4096u);
    CHECK_EQ(g_pin.n, 0u);
    run(1u, 1u);
    said("idle", k_idle, sizeof(k_idle));
    /* and counted on from there */
    static const uint8_t k_on[] = {0x01, 0x5A, 0x30};
    poke(ITM_TER, 1u);
    run(3u, 3u);
    letter(0x5Au);
    run(1u, 1u);
    said("after idle", k_on, sizeof(k_on));
}

/* 00 00 00 00 00 80 as a bit of CYCCNT turns, 24, 26 or 28; and tap 0 never. */
static void test_syncs(void)
{
    static const uint8_t k_sync[] = {0u, 0u, 0u, 0u, 0u, 0x80u};

    for (uint32_t tap = 0u; tap < 4u; tap++) {
        for (uint32_t bit = 22u; bit < 30u; bit++) {
            fresh();
            poke(ITM_TCR, 1u | 4u);
            poke(DWT, 1u | (tap << 10));
            poke(DWT_CYCCNT, (1u << bit) - 5u);
            run(4u, 3u);
            CHECK_EQ(g_pin.n, 0u);
            run(6u, 6u);
            /* A bit above the one that is watched turns it too as it turns. */
            said("sync", k_sync, tap != 0u && bit >= 22u + 2u * tap ? 6u : 0u);
        }
    }
    /* Each at its time, in one long quiet slice: this one, and then a stamp. */
    static const uint8_t k_both[] = {0u, 0u, 0u, 0u, 0u, 0x80u, 0xC0, 0xFF, 0x88, 0x7A};
    fresh();
    poke(ITM_TCR, 1u | 2u | 4u);
    poke(DWT, 1u | (1u << 10));
    poke(DWT_CYCCNT, (1u << 24) - 1000000u);
    run(1999999u, 1999999u);
    said("sync, and idle", k_both, sizeof(k_both));

    /* Off with SYNCENA, or the ITM. */
    for (uint32_t tcr = 1u; tcr < 5u; tcr += 3u) {
        fresh();
        poke(ITM_TCR, tcr);
        poke(DWT, 1u | (1u << 10));
        poke(DWT_CYCCNT, (1u << 24) - 5u);
        run(10u, 10u);
        said("no sync", k_sync, 0u);
    }
}

/*
 * The pc, each (POSTPRESET + 1) turns of CYCCNT's bit 6 or 10, the first after
 * POSTINIT + 1: which in this ring is known, for any slices.
 */
static void test_samples(void)
{
    static const struct {
        uint32_t init, preset, tap;
    } k[] = {{0u, 0u, 0u}, {0u, 1u, 0u}, {3u, 0u, 0u}, {15u, 15u, 0u},
             {0u, 0u, 1u}, {2u, 1u, 1u}};

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const uint32_t turn = k[i].tap != 0u ? 1024u : 64u;

        for (uint32_t stride = 1u; stride < 100000u; stride = stride * 40u + 7u) {
            uint32_t at = (k[i].init + 1u) * turn;
            uint32_t seen = 0u;

            fresh();
            g_cpu.xpsr |= i & 1u ? 11u : 0u; /* and in a handler */
            poke(ITM_TCR, 9u);
            poke(DWT, 1u | (k[i].preset << 1) | (k[i].init << 5) | (k[i].tap << 9) |
                          (1u << 12));
            run(20000u, stride);
            for (uint32_t b = 0u; b + 5u <= g_pin.n; b += 5u) {
                const uint8_t *const p = &g_pin.b[b];

                CHECK_EQ(p[0], 0x17u);
                CHECK_EQ(p[1] | ((uint32_t)p[2] << 8) | ((uint32_t)p[3] << 16) |
                             ((uint32_t)p[4] << 24),
                         CODE + 2u * (at % RING));
                at += (k[i].preset + 1u) * turn;
                seen++;
            }
            CHECK(at > 20000u && seen != 0u && g_pin.n == 5u * seen);
        }
    }

    /* Without PCSAMPLENA, CYCEVTENA's: an event packet, of the cycle counter. */
    static const uint8_t k_event[] = {0x05, 0x20, 0x05, 0x20};
    fresh();
    poke(ITM_TCR, 9u);
    poke(DWT, 1u | (1u << 22));
    run(191u, 191u);
    said("event", k_event, sizeof(k_event));
}

/* Comparator 0 against the cycle counter: the moment, whatever the slices. */
static void test_cycle_match(void)
{
    const uint32_t pc = CODE + 2u * (1000u % RING);
    const uint8_t want[] = {0x47, (uint8_t)pc, (uint8_t)(pc >> 8),
                            (uint8_t)(pc >> 16), (uint8_t)(pc >> 24)};

    for (uint32_t stride = 1u; stride < 5000u; stride += 499u) {
        fresh();
        poke(ITM_TCR, 9u);
        poke(DWT, 1u);
        poke(DWT_CYCCNT, 700u);
        poke(DWT_COMP0, 1700u);
        poke(DWT_FUNCTION0, 0x81u);
        run(999u, stride);
        CHECK_EQ(peek(DWT_FUNCTION0), 0x81u);
        CHECK_EQ(g_pin.n, 0u);
        run(1u, 1u);
        CHECK_EQ(peek(DWT_FUNCTION0), 0x01000081u);
        CHECK_EQ(peek(DWT_FUNCTION0), 0x81u); /* cleared by being read */
        run(2000u, stride);
        CHECK_EQ(peek(DWT_FUNCTION0), 0x81u);
        said("cycle", want, sizeof(want));
    }
}

/*
 * A program that reads the cycle counter in the middle of a slice has it to the
 * instruction, and one that sets a register up has what it set from the next on.
 */
static void test_counter_read(void)
{
    static const uint16_t k_code[] = {
        0x6801, /* ldr  r1, [r0]: CYCCNT  */
        0xBF00, /* nop                    */
        0xBF00, /* nop                    */
        0x6802, /* ldr  r2, [r0]          */
        0x6003, /* str  r3, [r0]          */
        0x6804, /* ldr  r4, [r0]          */
        0xE7FE, /* b    .                 */
    };

    for (uint32_t stride = 1u; stride <= 64u; stride *= 4u) {
        for (uint32_t open = 0u; open < 2u; open++) {
            fresh();
            code(k_code, sizeof(k_code) / sizeof(k_code[0]));
            poke(DWT, 1u);
            if (open != 0u) {
                poke(DWT + 0xFB0u, 0xC5ACCE55u);
            }
            g_cpu.r[0] = DWT_CYCCNT;
            g_cpu.r[3] = 5000u;
            run(100u, stride);
            CHECK_EQ(g_cpu.r[1], 0u);
            CHECK_EQ(g_cpu.r[2], 3u);
            /* The lock keeps a program out until it has been opened. */
            CHECK_EQ(g_cpu.r[4], open != 0u ? 5001u : 5u);
            CHECK_EQ(peek(DWT_CYCCNT), open != 0u ? 5096u : 100u);
            CHECK_EQ64(g_cpu.retired - g_began, 100u);
        }
    }
}

/* What the probe sees, whose accesses no lock stops. */
static void test_as_a_debugger(void)
{
    fresh();
    CHECK_EQ(peek(ITM_LSR), 0u);
    CHECK_EQ(peek(DWT_LSR), 0u);
    CHECK_EQ(peek(DWT_PCSR), 0xFFFFFFFFu);
    CHECK_EQ(peek(DWT), 0x40000000u);
    poke(DWT_MASK0, 0xFFFFFFFFu);
    CHECK_EQ(peek(DWT_MASK0), 0x1Fu);

    /* NRZ and no formatter, set for whoever listens, a reset or not. */
    CHECK_EQ(peek(TPIU_SPPR), 2u);
    CHECK_EQ(peek(TPIU_FFCR), 0x100u);
    armv7m_tu_set_swo(&g_cpu, NULL, NULL);
    armv7m_reset_state(&g_cpu);
    g_cpu.bus = &g_bus;
    CHECK_EQ(peek(TPIU_SPPR), 1u);
    CHECK_EQ(peek(TPIU_FFCR), 0x102u);
    CHECK_EQ(peek(DWT), 0u); /* TRCENA is off, and nothing answers */

    armv7m_tu_set_swo(&g_cpu, pin, NULL);
    CHECK_EQ(peek(TPIU_SPPR), 2u);
    CHECK_EQ(peek(TPIU_FFCR), 0x100u);

    /* A counter does not count while TRCENA is off, and goes on behind it. */
    fresh();
    poke(DWT, 1u);
    run(7u, 7u);
    armv7m_tu_enable(&g_cpu, false);
    run(500u, 500u);
    armv7m_tu_enable(&g_cpu, true);
    CHECK_EQ(peek(DWT_CYCCNT), 7u);
    run(10u, 10u);
    CHECK_EQ(peek(DWT_CYCCNT), 17u);

    /* Past the last comparator there is none. */
    for (uint32_t n = 0u; n < 4u; n++) {
        poke(DWT_COMP0 + 16u * n, 0x01010101u * (n + 1u));
        poke(DWT_MASK0 + 16u * n, n + 1u);
    }
    for (uint32_t off = 0x60u; off < 0x80u; off += 4u) {
        CHECK_EQ(peek(DWT + off), 0u);
        poke(DWT + off, 0xFFFFFFFFu);
        CHECK_EQ(peek(DWT + off), 0u);
    }
    for (uint32_t n = 0u; n < 4u; n++) {
        CHECK_EQ(peek(DWT_COMP0 + 16u * n), 0x01010101u * (n + 1u));
        CHECK_EQ(peek(DWT_MASK0 + 16u * n), n + 1u);
    }

    /* The parallel port's protocol: not by this pin. */
    fresh();
    poke(ITM_TER, 1u);
    poke(ITM_TCR, 1u);
    poke(TPIU_SPPR, 0u);
    letter(0x41u);
    run(1u, 1u);
    CHECK_EQ(g_pin.n + g_pin.ends, 0u);
    poke(TPIU_SPPR, 2u);
    letter(0x42u);
    CHECK_EQ(g_pin.n, 2u);
    CHECK_EQ(g_pin.ends, 0u);
    run(1u, 1u);
    CHECK_EQ(g_pin.ends, 1u); /* once, and not for a slice that said nothing */
    run(1u, 1u);
    CHECK_EQ(g_pin.ends, 1u);
}

/* A trace is what the program did, not how it was cut up. */
static void test_strides(void)
{
    /* A store to where comparator 1 looks, unaligned and not, in a loop. */
    static const uint16_t k_code[] = {
        0x6001,         /* str  r1, [r0]      */
        0xF8C0, 0x1002, /* str  r1, [r0, #2]  */
        0x3101,         /* adds r1, #1        */
        0x6802,         /* ldr  r2, [r0]      */
        0xE7F9,         /* b    back          */
    };
    static uint8_t first[sizeof(g_pin.b)];
    uint32_t n = 0u;

    for (uint32_t stride = 1u; stride < 10000u; stride = stride * 7u + 3u) {
        fresh();
        code(k_code, sizeof(k_code) / sizeof(k_code[0]));
        poke(ITM_TCR, 0xFu);
        poke(DWT, 0x00001401u); /* the pc too, and synchronization */
        poke(DWT_COMP0 + 0x10u, RAM_BASE + 0x8000u);
        poke(DWT_MASK0 + 0x10u, 2u);
        poke(DWT_FUNCTION0 + 0x10u, 3u);
        g_cpu.r[0] = RAM_BASE + 0x8000u;
        run(5000u, stride);
        if (n == 0u) {
            n = g_pin.n;
            memcpy(first, g_pin.b, n);
            CHECK(n > 5000u);
        }
        CHECK(g_pin.n == n && memcmp(first, g_pin.b, n) == 0);
        CHECK_EQ64(g_cpu.retired - g_began, 5000u);
    }
}

/*
 * What has to be watched, and no more: translated code runs only while nothing is,
 * and the interpreter's loop by itself.
 */
static void test_watched(void)
{
    enum { WATCH = 1, DATA = 2, EXC = 4, DEAF = 8, OFF = 16 };
    static const struct {
        uint32_t tcr, ctrl;
        uint32_t function[4];
        uint32_t want;
    } k[] = {
        {9u, 0u, {0u}, 0u},
        {9u, 1u, {0u}, 0u},
        {9u, 1u | 1u << 16, {0u}, EXC}, /* its packets, and no time in them */
        {11u, 1u | 1u << 16, {0u}, EXC | WATCH},
        {3u, 1u | 1u << 16, {0u}, 0u},
        {11u, 1u | 1u << 16, {0u}, DEAF},
        {9u, 1u | 1u << 12, {0u}, WATCH},
        {9u, 1u | 1u << 22, {0u}, WATCH},
        {9u, 1u << 12, {0u}, 0u}, /* a counter that stands */
        {1u, 1u | 1u << 12, {0u}, 0u},
        {9u, 1u | 1u << 12, {0u}, DEAF},
        {0u, 0u, {0x81u}, 0u},
        {0u, 1u, {0x81u}, WATCH},
        {0u, 1u, {0x88u}, WATCH | DEAF}, /* MATCHED, for who reads it */
        {0u, 0u, {8u}, WATCH | EXC},
        {0u, 0u, {0u, 4u}, WATCH | EXC | DEAF},
        {0u, 0u, {0u, 0u, 5u}, WATCH | DATA | EXC},
        {0u, 0u, {0u, 0u, 0u, 3u}, WATCH | DATA | EXC | DEAF},
        {0u, 0u, {1u}, WATCH | DATA | EXC},
        {11u, 1u | 1u << 16 | 1u << 12, {1u, 8u, 5u, 3u}, OFF},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        for (uint32_t order = 0u; order < 3u; order++) {
            const bool deaf = (k[i].want & DEAF) != 0u;

            fresh();
            armv7m_tu_set_swo(&g_cpu, NULL, NULL);
            for (uint32_t step = 0u; step < 3u; step++) {
                switch ((order + step) % 3u) {
                case 0u:
                    poke(ITM_TCR, k[i].tcr);
                    break;
                case 1u:
                    armv7m_tu_set_swo(&g_cpu, deaf ? NULL : pin, NULL);
                    break;
                default:
                    poke(DWT, k[i].ctrl);
                    for (uint32_t n = 0u; n < 4u; n++) {
                        poke(DWT_FUNCTION0 + 16u * n, k[i].function[n]);
                    }
                    break;
                }
            }
            if ((k[i].want & OFF) != 0u) {
                CHECK(g_cpu.tu.watch);
                armv7m_tu_enable(&g_cpu, false);
            }
            const uint32_t got = (g_cpu.tu.watch ? WATCH : 0u) |
                                 (g_cpu.tu.data ? DATA : 0u) |
                                 (g_cpu.tu.exceptions ? EXC : 0u);

            if (got != (k[i].want & 7u)) {
                fprintf(stderr, "  watched: row %u, order %u\n", (unsigned)i,
                        (unsigned)order);
            }
            CHECK_EQ(got, k[i].want & 7u);
            CHECK(g_cpu.jit_blocked == g_cpu.tu.watch);
        }
    }
}

/*
 * The functions that the board was not asked about, being debug events: the probe
 * would have had the core. Table C1-14: 4 is of a pc, 5 of a read, 6 of a write and
 * 7 of either; and with DATAVMATCH the last three have a value.
 */
static void test_debug_events(void)
{
    static const uint16_t k_code[] = {
        0x6802, /* ldr r2, [r0] */
        0x6001, /* str r1, [r0] */
        0xE7FE, /* b   .        */
    };
    const uint32_t matched = 1u << 24;

    for (uint32_t fn = 0u; fn < 16u; fn++) {
        for (uint32_t value = 0u; value < 3u; value++) { /* none, its own, another */
            for (uint32_t at = 0u; at < 2u; at++) { /* the address, or the ldr's */
                const uint32_t to = RAM_BASE + 0x8000u;
                const uint32_t f = DWT_FUNCTION0 + 16u;
                bool read, wrote;

                fresh();
                code(k_code, sizeof(k_code) / sizeof(k_code[0]));
                g_cpu.r[0] = to;
                g_cpu.r[1] = 0x33445566u;
                poke(to, 0x33445566u);
                poke(DWT_COMP0 + 16u, value == 1u   ? 0x33445566u
                                      : value == 2u ? 0x33445567u
                                      : at == 0u    ? to
                                                    : CODE);
                poke(f + 32u, 3u); /* another's, so that accesses are looked at */
                poke(f, fn | (value != 0u ? 1u << 8 | 2u << 10 | 1u << 12 | 1u << 16 : 0u));
                run(1u, 1u);
                read = (peek(f) & matched) != 0u;
                run(1u, 1u);
                wrote = (peek(f) & matched) != 0u;
                if (value == 0u) {
                    const bool data = at == 0u && fn != 0u && fn != 4u && fn != 8u;

                    CHECK(read == ((data && fn != 6u && fn != 10u && fn != 13u &&
                                    fn != 15u) ||
                                   (at == 1u && (fn == 4u || fn == 8u))));
                    CHECK(wrote == (data && fn != 5u && fn != 9u && fn != 12u &&
                                    fn != 14u));
                } else {
                    const bool has = value == 1u && ((fn >= 5u && fn <= 7u) ||
                                                     (fn >= 9u && fn <= 11u));

                    if (fn == 4u || fn == 8u) {
                        continue; /* a pc's, whose value this is not */
                    }
                    CHECK(read == (has && fn != 6u && fn != 10u));
                    CHECK(wrote == (has && fn != 5u && fn != 9u));
                }
            }
        }
    }
}

/* Under watch or not, an access across words has its bytes, and its registers. */
static void test_unaligned(void)
{
    static const uint16_t k_code[] = {
        0xF8C0, 0x1001, /* str.w   r1, [r0, #1] */
        0xF8D0, 0x2001, /* ldr.w   r2, [r0, #1] */
        0xF8A0, 0x1007, /* strh.w  r1, [r0, #7] */
        0xF8B0, 0x3007, /* ldrh.w  r3, [r0, #7] */
        0xF9B0, 0x4003, /* ldrsh.w r4, [r0, #3] */
    };
    static const uint8_t k_want[] = {
        0x47, 0x00, 0x10, 0x00, 0x20, 0x8F, 0xD4, 0xC3, 0xB2, 0xA1, /* pc, value */
        0x47, 0x04, 0x10, 0x00, 0x20, 0x87, 0xD4, 0xC3, 0xB2, 0xA1,
        0x47, 0x08, 0x10, 0x00, 0x20, 0x8E, 0xD4, 0xC3,
        0x47, 0x0C, 0x10, 0x00, 0x20, 0x86, 0xD4, 0xC3,
        0x47, 0x10, 0x10, 0x00, 0x20, 0x86, 0xB2, 0xA1};
    static const uint8_t k_bytes[12] = {0xEE, 0xD4, 0xC3, 0xB2, 0xA1, 0xEE,
                                        0xEE, 0xD4, 0xC3, 0xEE, 0xEE, 0xEE};

    for (uint32_t watched = 0u; watched < 2u; watched++) {
        fresh();
        code(k_code, sizeof(k_code) / sizeof(k_code[0]));
        memset(&g_ram[0x8000], 0xEE, 16u);
        g_cpu.r[0] = RAM_BASE + 0x8000u;
        g_cpu.r[1] = 0xA1B2C3D4u;
        if (watched != 0u) {
            poke(ITM_TCR, 9u);
            poke(DWT_COMP0, RAM_BASE + 0x8000u);
            poke(DWT_MASK0, 4u);
            poke(DWT_FUNCTION0, 3u);
        }
        run(5u, 5u);
        CHECK(memcmp(&g_ram[0x8000], k_bytes, sizeof(k_bytes)) == 0);
        CHECK_EQ(g_cpu.r[2], 0xA1B2C3D4u);
        CHECK_EQ(g_cpu.r[3], 0xC3D4u);
        CHECK_EQ(g_cpu.r[4], 0xFFFFA1B2u);
        said("unaligned", k_want, watched != 0u ? sizeof(k_want) : 0u);
        CHECK(g_cpu.tu.data == (watched != 0u));
        CHECK((g_bus.data_span | g_bus.rodata_span) == 0u || watched == 0u);
    }
}

/*
 * An access is seen whatever has just been read by another way: a debugger's look at
 * the same memory, or the vector of the exception whose handler makes it.
 */
static void test_seen_behind_another(void)
{
    static const uint16_t k_code[] = {
        0x6802, /* ldr r2, [r0]: thread's */
        0xE7FD, /* b   back               */
        0x6802, /* ldr r2, [r0]: PendSV's */
        0x4770, /* bx  lr                 */
    };
    static const uint8_t k_thread[] = {0x47, 0x00, 0x10, 0x00, 0x20};
    static const uint8_t k_handler[] = {0x47, 0x04, 0x10, 0x00, 0x20};

    fresh();
    code(k_code, sizeof(k_code) / sizeof(k_code[0]));
    g_cpu.r[0] = RAM_BASE + 0x8000u;
    poke(RAM_BASE + 4u * 14u, CODE + 5u);
    poke(ITM_TCR, 9u);
    poke(DWT_COMP0, RAM_BASE + 0x8000u);
    poke(DWT_FUNCTION0, 1u);
    run(2u, 2u);
    said("a load", k_thread, sizeof(k_thread));
    (void)peek(RAM_BASE + 0x8000u);
    (void)peek(RAM_BASE + 0x8010u);
    run(2u, 2u);
    said("behind a debugger", k_thread, sizeof(k_thread));
    armv7m_set_pending(&g_cpu, ARMV7M_EXC_PENDSV, true);
    run(1u, 1u);
    said("behind a vector", k_handler, sizeof(k_handler));
}

/* A pc, in a handler: its first instruction, which goes by with the entry. */
static void test_handler_pc(void)
{
    static const uint16_t k_code[] = {
        0xDF00, /* svc #0        */
        0xBF00, /* nop           */
        0xE7FC, /* b   back      */
        0xBF00, /* nop: handler  */
        0x4770, /* bx  lr        */
    };
    const uint32_t matched = 1u << 24;
    const uint32_t f = DWT_FUNCTION0 + 16u;

    for (uint32_t pended = 0u; pended < 2u; pended++) {
        fresh();
        code(k_code, sizeof(k_code) / sizeof(k_code[0]));
        poke(RAM_BASE + 4u * 11u, CODE + 7u);
        poke(RAM_BASE + 4u * 14u, CODE + 7u);
        poke(DWT_COMP0 + 16u, CODE + 6u);
        poke(f, 8u);
        if (pended != 0u) {
            g_cpu.r[ARMV7M_PC] = CODE + 2u;
            armv7m_set_pending(&g_cpu, ARMV7M_EXC_PENDSV, true);
        } else {
            run(1u, 1u); /* the SVC, and nothing yet of its handler */
            CHECK_EQ(g_cpu.r[ARMV7M_PC], CODE + 6u);
            CHECK_EQ(peek(f) & matched, 0u);
        }
        run(1u, 1u);
        CHECK_EQ(g_cpu.r[ARMV7M_PC], CODE + 8u);
        CHECK_EQ(peek(f) & matched, matched);
        CHECK_EQ(peek(f) & matched, 0u);
        run(3u, 1u); /* back, and on without it */
        CHECK_EQ(peek(f) & matched, 0u);
    }
}

/* By comparator 0 too, which has another use; and all the pcs of a return, its own
 * and then that of what it goes back to. */
static void test_return_pcs(void)
{
    static const uint16_t k_code[] = {
        0xDF00, /* svc #0       */
        0x6802, /* ldr r2, [r0] */
        0xE7FE, /* b   .        */
        0x4770, /* bx  lr       */
    };
    uint8_t want[45];

    for (uint32_t i = 0u; i < 9u; i++) {
        static const uint8_t k_pc[] = {0x47, 0x06, 0x10, 0x00, 0x20};

        memcpy(&want[5u * i], k_pc, 5u);
        want[5u * i + 1u] = i < 8u ? 0x06u : 0x02u;
    }
    fresh();
    code(k_code, sizeof(k_code) / sizeof(k_code[0]));
    poke(RAM_BASE + 4u * 11u, CODE + 7u);
    g_cpu.r[0] = RAM_BASE + 0x8000u;
    run(1u, 1u);
    poke(ITM_TCR, 9u);
    poke(DWT_MASK0, 31u);
    poke(DWT_FUNCTION0, 1u);
    run(3u, 1u); /* bx lr, ldr, b */
    said("a return's pcs", want, sizeof(want));

    fresh();
    poke(DWT_COMP0, CODE + 2u);
    poke(DWT_FUNCTION0, 8u);
    run(1u, 1u);
    CHECK_EQ(peek(DWT_FUNCTION0), 8u);
    run(1u, 1u);
    CHECK_EQ(peek(DWT_FUNCTION0), 0x01000008u);
}

/* What a program stops watching, the rest of its slice is run without. */
static void test_unwatched_by_a_program(void)
{
    static const uint16_t k_code[] = {
        0x6802, /* ldr r2, [r0]                    */
        0x6019, /* str r1, [r3]: DWT_FUNCTION0 = 0 */
        0x6802, /* ldr r2, [r0]                    */
        0xE7FE, /* b   .                           */
    };
    static const uint8_t k_want[] = {0x47, 0x00, 0x10, 0x00, 0x20};

    for (uint32_t stride = 1u; stride <= 100u; stride += 33u) {
        fresh();
        code(k_code, sizeof(k_code) / sizeof(k_code[0]));
        poke(ITM_TCR, 9u);
        poke(DWT + 0xFB0u, 0xC5ACCE55u);
        poke(DWT_COMP0, RAM_BASE + 0x8000u);
        poke(DWT_FUNCTION0, 1u);
        g_cpu.r[0] = RAM_BASE + 0x8000u;
        g_cpu.r[1] = 0u;
        g_cpu.r[3] = DWT_FUNCTION0;
        run(100u, stride);
        said("unwatched", k_want, sizeof(k_want));
        CHECK(!g_cpu.tu.watch);
        CHECK_EQ64(g_cpu.retired - g_began, 100u);
    }
}

/* A user's program says things with its own times, whatever the slices. */
static void test_stamped_by_a_program(void)
{
    static const uint16_t k_code[] = {
        0x7001,                                         /* strb r1, [r0] */
        0xBF00, 0xBF00, 0xBF00, 0xBF00, 0xBF00, 0xBF00, /* nop           */
        0xBF00, 0xBF00, 0xE7F5,                         /* b    back     */
    };

    for (uint32_t stride = 1u; stride < 10000u; stride = stride * 6u + 1u) {
        fresh();
        code(k_code, sizeof(k_code) / sizeof(k_code[0]));
        poke(ITM_TER, 1u);
        poke(ITM_TCR, 3u);
        g_cpu.r[0] = ITM;
        g_cpu.r[1] = 0x41u;
        run(1000u, stride);
        CHECK_EQ(g_pin.n, 400u);
        for (uint32_t i = 1u; i < 100u; i++) {
            static const uint8_t k_each[] = {0x01, 0x41, 0xC0, 0x0A};

            if (memcmp(&g_pin.b[4u * i], k_each, 4u) != 0) {
                CHECK(false);
                break;
            }
        }
    }

    /* What was said has its time even if the times are turned off behind it. */
    static const uint8_t k_last[] = {0x01, 0x42, 0x50};
    for (uint32_t how = 0u; how < 2u; how++) {
        fresh();
        poke(ITM_TER, 1u);
        poke(ITM_TCR, 3u);
        run(5u, 5u);
        letter(0x42u);
        if (how == 0u) {
            poke(ITM_TCR, 1u);
        } else {
            armv7m_tu_enable(&g_cpu, false);
        }
        run(5u, 5u);
        said("the last time", k_last, sizeof(k_last));
    }

    /* And they begin where they are turned on. */
    static const uint8_t k_first[] = {0x01, 0x43, 0x30};
    fresh();
    poke(ITM_TER, 1u);
    run(500u, 500u);
    poke(ITM_TCR, 3u);
    run(3u, 3u);
    letter(0x43u);
    run(1u, 1u);
    said("the first time", k_first, sizeof(k_first));
}

/* A load of 32 words whose last faults, and the frame that this stores: more values
 * than one instruction has. */
static void test_values_of_a_fault(void)
{
    static const uint16_t k_code[] = {
        0xEC90, 0x0A20, /* vldmia r0, {s0-s31} */
        0xE7FE,         /* b      .            */
    };

    fresh();
    code(k_code, sizeof(k_code) / sizeof(k_code[0]));
    poke(RAM_BASE + 4u * 3u, CODE + 5u);
    g_cpu.cpacr = 0xFu << 20;
    g_cpu.fpccr = 1u << 31; /* the whole frame, and now */
    g_cpu.r[0] = RAM_BASE + RAM_SIZE - 31u * 4u;
    for (uint32_t i = 0u; i < 31u; i++) {
        poke(g_cpu.r[0] + 4u * i, 0xABCD0000u + i);
    }
    poke(ITM_TCR, 9u);
    poke(DWT_MASK0, 31u);
    poke(DWT_FUNCTION0, 2u);
    run(2u, 1u);
    CHECK_EQ(g_cpu.r[ARMV7M_PC], CODE + 4u);
    CHECK_EQ(g_cpu.xpsr & 0x1FFu, 3u);
    CHECK_EQ(g_pin.n, 5u * (31u + 8u + 17u));
    for (uint32_t i = 0u; i < g_pin.n / 5u; i++) {
        CHECK_EQ(g_pin.b[5u * i], i < 31u ? 0x87u : 0x8Fu);
        if (i < 31u) {
            CHECK_EQ(g_pin.b[5u * i + 1u], i);
        }
    }
}

/* A second start is as the first, whatever the first left. */
static void test_reset(void)
{
    static const uint16_t k_code[] = {
        0x6801, /* ldr r1, [r0]: ITM_LSR */
        0x6813, /* ldr r3, [r2]: DWT_LSR */
        0xE7FE, /* b   .                 */
    };
    static const struct {
        uint32_t addr, want;
    } k[] = {{ITM_TER, 0u}, {ITM_TCR, 0u}, {ITM + 0xE40u, 0u}, {DWT, 0x40000000u},
             {DWT_CYCCNT, 0u}, {DWT + 0x08u, 0u}, {DWT_COMP0, 0u}, {DWT_MASK0, 0u},
             {DWT_FUNCTION0, 0u}, {DWT_FUNCTION0 + 0x30u, 0u}, {0xE0040004u, 1u},
             {0xE0040010u, 0u}, {0xE0040F00u, 0u}, {0xE0040FA4u, 0u}};

    fresh();
    code(k_code, sizeof(k_code) / sizeof(k_code[0]));
    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        poke(k[i].addr, 0x0000000Bu);
    }
    poke(DWT + 0xFB0u, 0xC5ACCE55u);
    poke(ITM_LAR, 0xC5ACCE55u);
    poke(TPIU_SPPR, 0u);
    letter(0x41u);
    CHECK(g_cpu.jit_blocked);
    armv7m_reset_state(&g_cpu);
    CHECK(!g_cpu.jit_blocked && !g_cpu.tu.watch);
    CHECK_EQ(peek(TPIU_SPPR), 2u); /* for whoever listens still */
    CHECK_EQ(peek(TPIU_FFCR), 0x100u);
    armv7m_tu_enable(&g_cpu, true);
    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        CHECK_EQ(peek(k[i].addr), k[i].want);
    }
    g_pin.n = 0u;
    g_cpu.bus = &g_bus;
    g_cpu.state = EMU_STATE_RUNNING;
    g_cpu.r[ARMV7M_PC] = CODE;
    g_cpu.access_priv = true;
    g_cpu.r[0] = ITM_LSR;
    g_cpu.r[2] = DWT_LSR;
    run(3u, 3u);
    CHECK_EQ(g_cpu.r[1], 3u); /* locked, and with a lock */
    CHECK_EQ(g_cpu.r[3], 3u);
    CHECK_EQ(g_pin.n, 0u);
}

void test_armv7m_tu(void)
{
    test_stamps();
    test_syncs();
    test_samples();
    test_cycle_match();
    test_counter_read();
    test_as_a_debugger();
    test_strides();
    test_watched();
    test_debug_events();
    test_unaligned();
    test_seen_behind_another();
    test_handler_pc();
    test_return_pcs();
    test_unwatched_by_a_program();
    test_stamped_by_a_program();
    test_values_of_a_fault();
    test_reset();
    armv7m_tu_set_swo(&g_cpu, NULL, NULL);
}
#else
void test_armv7m_tu(void)
{
}
#endif
