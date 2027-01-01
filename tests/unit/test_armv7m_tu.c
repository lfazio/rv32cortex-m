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

#include "armv7m/armv7m_backend.h"
#include "armv7m/armv7m_cpu.h"
#include "armv7m/armv7m_etm.h"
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
#define TRCPRGCTLR 0xE0041004u
#define TRCCONFIGR 0xE0041010u
#define TRCEVENTCTL0R 0xE0041020u
#define TRCEVENTCTL1R 0xE0041024u
#define TRCTSCTLR 0xE0041030u
#define TRCCCCTLR 0xE0041038u
#define TRCTRACEIDR 0xE0041040u
#define TRCVICTLR 0xE0041080u
#define TRCCNTRLDVR0 0xE0041140u
#define TRCRSCTLR2 0xE0041208u
#define TRCRSCTLR3 0xE004120Cu
#define TRCSSCCR0 0xE0041280u
#define TRCSSCSR0 0xE00412A0u
#define TRCSSPCICR0 0xE00412C0u
#define TRCCLAIMSET 0xE0041FA0u
#define TRCCLAIMCLR 0xE0041FA4u
#define TRCLAR 0xE0041FB0u
#define TRCLSR 0xE0041FB4u

extern const emu_cpu_ops_t armv7m_frontend;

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
    armv7m_tu_set_swo(c, false, pin, NULL);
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
        for (uint32_t i = 0u; i < g_pin.n && i < 64u; i++) {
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
        CHECK_EQ(peek(DWT_FUNCTION0 + 0x10u), 0x200u); /* LNK1ENA, the second's alone */
        CHECK_EQ(peek(DWT_FUNCTION0 + 0x20u), 0u);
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
    armv7m_tu_set_swo(&g_cpu, false, NULL, NULL);
    armv7m_reset_state(&g_cpu);
    g_cpu.bus = &g_bus;
    CHECK_EQ(peek(TPIU_SPPR), 1u);
    CHECK_EQ(peek(TPIU_FFCR), 0x102u);
    CHECK_EQ(peek(DWT), 0u); /* TRCENA is off, and nothing answers */

    armv7m_tu_set_swo(&g_cpu, false, pin, NULL);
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
    CHECK_EQ(g_pin.ends, 1u); /* at once: nothing runs that would end */
    run(2u, 1u);
    CHECK_EQ(g_pin.ends, 1u); /* and not for a slice that said nothing */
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
 * What has to be watched, and no more: the interpreter's loop runs by itself only
 * while nothing is, and translated code too, but where exceptions want the time, which
 * it has at its blocks' ends (BLOCKS).
 */
static void test_watched(void)
{
    enum { WATCH = 1, DATA = 2, EXC = 4, DEAF = 8, OFF = 16, BLOCKS = 32 };
    static const struct {
        uint32_t tcr, ctrl;
        uint32_t function[4];
        uint32_t want;
    } k[] = {
        {9u, 0u, {0u}, 0u},
        {9u, 1u, {0u}, 0u},
        {9u, 1u | 1u << 16, {0u}, EXC}, /* its packets, and no time in them */
        {11u, 1u | 1u << 16, {0u}, EXC | WATCH | BLOCKS},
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
            armv7m_tu_set_swo(&g_cpu, false, NULL, NULL);
            for (uint32_t step = 0u; step < 3u; step++) {
                switch ((order + step) % 3u) {
                case 0u:
                    poke(ITM_TCR, k[i].tcr);
                    break;
                case 1u:
                    armv7m_tu_set_swo(&g_cpu, false, deaf ? NULL : pin, NULL);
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
            CHECK(g_cpu.jit_blocked == g_cpu.tu.aside);
            CHECK_EQ(g_cpu.jit_blocked, (k[i].want & (WATCH | BLOCKS | OFF)) == WATCH);
            CHECK(!g_cpu.tu.traced);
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

/*
 * One that the program asked for is not a start to these units: an F746 has all
 * of them as they were, CYCCNT counting, and its DWT says that exception 1 has
 * been entered (tests/armv7m-diff/reset.c, for the registers).
 */
static void test_system_reset(void)
{
    static const uint8_t k_said[] = {0x0Eu, 0x01u, 0x10u};
    const emu_boot_info_t info = {.ram_base = RAM_BASE, .ram_size = RAM_SIZE};
    emu_cpu_t *const cpu = (emu_cpu_t *)(void *)&g_cpu;

    for (unsigned asked = 0u; asked < 2u; asked++) {
        fresh();
        code((const uint16_t[]){0xE7FEu}, 1u);
        g_ram[4] = (uint8_t)((CODE + 1u) & 0xFFu);
        g_ram[5] = (uint8_t)((CODE >> 8) & 0xFFu);
        g_ram[7] = (uint8_t)(CODE >> 24);
        poke(ITM_LAR, 0xC5ACCE55u);
        poke(DWT + 0xFB0u, 0xC5ACCE55u);
        poke(ITM_TER, 1u);
        poke(ITM_TCR, 1u | (1u << 3) | (1u << 16));
        poke(DWT, 1u | (1u << 16));
        run(100u, 7u);
        g_pin.n = 0u;
        if (asked != 0u) {
            CHECK_EQ(armv7m_scs_ops.write(&g_cpu, 0xD0Cu, 4u, 0x05FA0004u),
                     EMU_FAULT_NONE);
            CHECK_EQ(g_cpu.state, EMU_STATE_HALTED);
        }
        armv7m_frontend.reset(cpu, RAM_BASE);
        armv7m_frontend.boot(cpu, &info);
        CHECK_EQ(g_cpu.r[ARMV7M_PC], CODE);
        CHECK_EQ(armv7m_tu_enabled(), asked != 0u);
        armv7m_tu_slice(&g_cpu);
        said("a system reset", k_said, asked != 0u ? sizeof(k_said) : 0u);
        if (asked != 0u) {
            CHECK_EQ(peek(DWT_CYCCNT), 100u);
            run(10u, 10u);
            CHECK_EQ(peek(DWT_CYCCNT), 110u);
        }
    }
}

/*
 * The formatter's frames, read as IHI 0029 chapter D4 has them read and with nothing
 * of the writer's: sixteen bytes, of which the even ones are a stream's name or a byte
 * whose lowest bit is in the last.
 */
static struct {
    uint8_t b[64u * 1024u];
    uint8_t of[64u * 1024u];
    uint32_t n;
    uint32_t frames;
    uint32_t marks; /* full synchronizations */
} g_read;

static void read_frames(void)
{
    uint32_t id = 0u;
    uint32_t at = 0u;

    memset(&g_read, 0, sizeof(g_read));
    while (at < g_pin.n) {
        const uint8_t *const f = &g_pin.b[at];

        if (g_pin.n - at >= 4u && f[0] == 0xFFu && f[1] == 0xFFu && f[2] == 0xFFu &&
            f[3] == 0x7Fu) {
            g_read.marks++;
            at += 4u;
            continue;
        }
        CHECK(g_pin.n - at >= 16u);
        if (g_pin.n - at < 16u) {
            break;
        }
        for (uint32_t i = 0u; i < 15u; i++) {
            uint32_t v = f[i];
            uint32_t whose = id;

            if ((i & 1u) == 0u) {
                const uint32_t bit = (f[15] >> (i / 2u)) & 1u;

                if ((v & 1u) != 0u) {
                    id = v >> 1;
                    if (bit == 0u || i == 14u) {
                        continue;
                    }
                    /* The next byte is of the stream before still. */
                    i++;
                    v = f[i];
                } else {
                    v |= bit;
                }
            }
            if (whose != 0u && g_read.n < sizeof(g_read.b)) {
                g_read.b[g_read.n] = (uint8_t)v;
                g_read.of[g_read.n++] = (uint8_t)whose;
            }
        }
        g_read.frames++;
        at += 16u;
    }
    g_pin.n = 0u;
}

/* The ITM's on, its stream `id`, behind the formatter. */
static void formatted(uint32_t id)
{
    fresh();
    poke(TPIU_FFCR, 0x102u);
    poke(ITM_TER, 1u);
    poke(ITM_TCR, 1u | (id << 16));
}

/* The program's end, at a BKPT. */
static void halt(void)
{
    static const uint16_t k_bkpt[] = {0xBE00u};
    uint32_t did = 0u;

    code(k_bkpt, 1u);
    g_cpu.r[ARMV7M_PC] = CODE;
    CHECK_EQ(armv7m_run(&g_cpu, 1u, &did), EMU_RUN_HALTED);
    armv7m_tu_slice(&g_cpu);
}

static void test_frames(void)
{
    /* By hand: whose they are, three packets of two bytes, and nobody's to the end. */
    static const uint8_t k_three[16] = {0x03, 0x01, 0x40, 0x01, 0x42, 0x01, 0x01, 0x43,
                                        0,    0,    0,    0,    0,    0,    0,    0x0A};
    /* An even number of bytes, whose end is a name with nothing late about it. */
    static const uint8_t k_word[16] = {0x03, 0x03, 0x44, 0x33, 0x22, 0x11, 0x01, 0,
                                       0,    0,    0,    0,    0,    0,    0,    0};

    formatted(1u);
    letter(0x41u);
    letter(0x42u);
    letter(0x43u);
    CHECK_EQ(g_pin.n, 0u);
    halt();
    said("three packets", k_three, sizeof(k_three));
    formatted(1u);
    poke(ITM, 0x11223344u);
    halt();
    said("a word", k_word, 16u);

    /* Two streams whose turns are of any length: each byte is its own stream's, in
     * order, and a frame has 15 but for the names. */
    static uint8_t want[8000];
    static uint8_t of[8000];
    uint32_t seed = 12345u;

    for (uint32_t most = 1u; most < 40u; most += most < 6u ? 1u : 11u) {
        uint32_t n = 0u;
        uint32_t turns = 0u;

        formatted(1u);
        while (n < 7900u) {
            uint8_t b[40];
            const uint32_t id = (turns & 1u) != 0u ? 0x45u : 2u;

            seed = seed * 1103515245u + 12345u;
            const uint32_t len = 1u + (seed >> 16) % most;

            for (uint32_t i = 0u; i < len; i++) {
                seed = seed * 1103515245u + 12345u;
                b[i] = (uint8_t)(seed >> 16);
                want[n] = b[i];
                of[n++] = (uint8_t)id;
            }
            armv7m_tu_etm_says(id, b, len);
            turns++;
        }
        const uint32_t before = g_pin.n;

        CHECK_EQ(before % 16u, 0u);
        halt();
        CHECK_EQ(g_pin.n, before + 16u);
        read_frames();
        CHECK_EQ(g_read.n, n);
        CHECK(memcmp(g_read.b, want, n) == 0 && memcmp(g_read.of, of, n) == 0);
        CHECK_EQ(g_read.marks, 0u); /* the part's pin has none */
        /* A name a turn, and at most a byte beside it where it falls ill. */
        CHECK(g_read.frames * 15u < n + 2u * turns + 32u);
        CHECK(g_read.frames * 15u >= n);
    }
    /* One stream alone needs its name once: 14 bytes and then 15 a frame. */
    formatted(1u);
    for (uint32_t i = 0u; i < 15u * 10u; i++) {
        static const uint8_t k_byte = 0xA5u;

        armv7m_tu_etm_says(2u, &k_byte, 1u);
    }
    CHECK_EQ(g_pin.n, 160u);

    /* However many they are, no more frames than hold them and their name. */
    for (uint32_t n = 1u; n <= 64u; n++) {
        formatted(1u);
        for (uint32_t i = 0u; i < n; i++) {
            const uint8_t b = (uint8_t)(0x91u + i);

            armv7m_tu_etm_says(2u, &b, 1u);
        }
        halt();
        read_frames();
        CHECK_EQ(g_read.n, n);
        CHECK_EQ(g_read.frames, (n + 15u) / 15u);
        for (uint32_t i = 0u; i < n; i++) {
            CHECK(g_read.b[i] == (uint8_t)(0x91u + i) && g_read.of[i] == 2u);
        }
    }

    /* A stream with no number is nobody's. */
    formatted(0u);
    letter(0x41u);
    armv7m_tu_etm_says(0u, k_word, 16u);
    halt();
    CHECK_EQ(g_pin.n, 0u);
}

/*
 * A stop is not the end. What the ETM holds, and a frame that is not full, stay where
 * they are however often the run is cut, as they do on the part; a debugger that wants
 * them turns the ETM off and sends something behind, and has it then and not at the
 * next step (which is GdbTrace's way).
 */
static void test_held(void)
{
    static const uint8_t k_start[] = {
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x80,  /* synchronization */
        0x01, 0x05, 0x00, 0x00,                 /* and what there is to know: nothing */
        0x04,                                   /* on */
        0x83, 0x00, 0x10, 0x00, 0x20, 0x00,     /* at CODE, Thread mode */
        0xC0,                                   /* round, four times */
        0x2D, 0x01,                             /* off: that was certain */
        0x00, 0x03,                             /* and what is behind it is no trace */
    };

    for (uint32_t stride = 1u; stride <= 200u; stride += 199u) {
        formatted(1u);
        poke(TRCTRACEIDR, 2u);
        poke(TRCVICTLR, 0x201u);
        poke(TRCPRGCTLR, 1u);
        run(4u * RING, stride);
        CHECK_EQ(g_pin.n, 16u); /* of the 23 before the first of the atoms */
        g_pin.ends = 0u;
        poke(TRCPRGCTLR, 0u);
        CHECK(g_pin.n <= 32u);
        for (uint32_t i = 0u; i < 8u; i++) {
            poke(ITM, 0x48535550u);
        }
        CHECK(g_pin.ends != 0u); /* it is told of each frame that leaves */
        const uint32_t ends = g_pin.ends;

        poke(ITM_TER, 1u); /* and of nothing else */
        CHECK_EQ(g_pin.ends, ends);
        read_frames();
        uint32_t n = 0u;

        for (uint32_t i = 0u; i < g_read.n; i++) {
            if (g_read.of[i] == 2u) {
                CHECK(n < sizeof(k_start) && g_read.b[i] == k_start[n]);
                n++;
            }
        }
        CHECK_EQ(n, sizeof(k_start));
    }

    /* The program's end is: nothing more will come. */
    formatted(1u);
    poke(TRCTRACEIDR, 2u);
    poke(TRCVICTLR, 0x201u);
    poke(TRCPRGCTLR, 1u);
    run(4u * RING, 1000u);
    halt();
    read_frames();
    CHECK(g_read.n >= 24u && memcmp(g_read.b, k_start, 24u) == 0);

    /* And the formatter's: what is in it leaves before what does not go through. */
    formatted(1u);
    letter(0x41u);
    poke(TPIU_FFCR, 0x102u); /* again, which is no change */
    CHECK_EQ(g_pin.n, 0u);
    poke(TPIU_FFCR, 0x100u);
    CHECK_EQ(g_pin.n, 16u);
    CHECK_EQ(g_pin.ends, 1u);
    letter(0x42u);
    CHECK_EQ(g_pin.n, 18u);
    poke(TPIU_FFCR, 0x100u);
    CHECK_EQ(g_pin.n, 18u);
    poke(TPIU_FFCR, 0x102u);
    letter(0x43u);
    poke(TPIU_FFCR, 0x101u); /* triggers alone, which do not turn it on */
    CHECK_EQ(g_pin.n, 34u);
}

/*
 * The ETM's packets, a byte at a time from IHI 0064's chapter 6. The part has said
 * which come and in what order (etm.c, tests/armv7m-diff); what it cannot be asked is
 * what these ask: a time, which here is instructions, and which of its forms a packet
 * takes, which is the shortest.
 */
#define NOP 0xBF00u
#define TAKEN 0xD0FFu /* beq to the next, Z being set */
#define NOT 0xD1FFu   /* bne to the next              */
#define ASYNC 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x80
#define AT_CODE 0x83, 0x00, 0x10, 0x00, 0x20, 0x00
#define START ASYNC, 0x01, 0x05, 0x00, 0x00, 0x04, AT_CODE /* no option */
#define OFF 0x2D, 0x01, 0x00, 0x03 /* the last was certain; and no trace behind */

/* Set up, and yet to be turned on. */
static void etm(uint32_t configr)
{
    formatted(1u);
    poke(TRCTRACEIDR, 2u);
    poke(TRCVICTLR, 0x201u);
    poke(TRCCONFIGR, configr);
    g_cpu.xpsr |= ARMV7M_Z;
}

/* `n` instructions of those, and all that the ETM has said of them, in g_pin. */
static void etm_run(const uint16_t *hw, uint32_t count, uint32_t n)
{
    code(hw, count);
    poke(TRCPRGCTLR, 1u);
    run(n, 7u);
    poke(TRCPRGCTLR, 0u);
    for (uint32_t i = 0u; i < 8u; i++) {
        poke(ITM, 0u);
    }
    read_frames();
    for (uint32_t i = 0u; i < g_read.n; i++) {
        if (g_read.of[i] == 2u) {
            g_pin.b[g_pin.n++] = g_read.b[i];
        }
    }
}

#define ETM_SAID(what, ...)                                                             \
    do {                                                                                \
        static const uint8_t k_want[] = {__VA_ARGS__};                                  \
                                                                                        \
        said(what, k_want, sizeof(k_want));                                             \
    } while (0)

/* The atoms of a byte, the oldest in bit 0, and how many; 0 of what is no atom. */
static uint32_t atoms_of(uint32_t h, uint32_t *v)
{
    static const uint8_t k_four[] = {0x0E, 0x00, 0x0A, 0x05};

    if ((h & 0xC0u) != 0xC0u) {
        return 0u;
    }
    *v = h;
    if ((h & 0xFEu) == 0xF6u) {
        return 1u;
    }
    if ((h & 0xFCu) == 0xD8u) {
        return 2u;
    }
    if ((h & 0xF8u) == 0xF8u) {
        return 3u;
    }
    if ((h & 0xFCu) == 0xDCu) {
        *v = k_four[h & 3u];
        return 4u;
    }
    if (h == 0xF5u || (h >= 0xD5u && h <= 0xD7u)) {
        *v = h == 0xF5u ? 0x1Eu : h == 0xD5u ? 0u : h == 0xD6u ? 0x0Au : 0x15u;
        return 5u;
    }
    if ((h & 0x1Fu) <= 0x14u) { /* so many taken, and one more or one that is not */
        const uint32_t n = (h & 0x1Fu) + 3u;

        *v = ((1u << n) - 1u) | ((h & 0x20u) != 0u ? 0u : 1u << n);
        return n + 1u;
    }
    return 0u;
}

static void test_etm_atoms(void)
{
    static const uint8_t k_start[] = {START};
    static const uint8_t k_off[] = {OFF};
    uint32_t seed = 99u;

    for (uint32_t n = 1u; n <= 24u; n++) {
        const uint32_t all = (1u << n) - 1u;

        for (uint32_t i = 0u; i < (n <= 7u ? all + 1u : 24u); i++) {
            uint16_t hw[24];
            uint32_t wanted = i;
            uint32_t got = 0u;
            uint32_t have = 0u;
            bool one = false; /* packet has them all */

            if (n > 7u) {
                seed = seed * 1103515245u + 12345u;
                wanted = i == 0u ? all : i == 1u ? all >> 1 : (seed >> 7) & all;
            }
            for (uint32_t b = 0u; b < n; b++) {
                hw[b] = (wanted >> b & 1u) != 0u ? TAKEN : NOT;
            }
            etm(0u);
            etm_run(hw, n, n);
            CHECK(g_pin.n > sizeof(k_start) + sizeof(k_off) &&
                  memcmp(g_pin.b, k_start, sizeof(k_start)) == 0 &&
                  memcmp(&g_pin.b[g_pin.n - sizeof(k_off)], k_off, sizeof(k_off)) == 0);
            if (g_pin.n < sizeof(k_start) + sizeof(k_off)) {
                g_pin.n = 0u;
                continue;
            }
            const uint32_t bytes = g_pin.n - sizeof(k_start) - sizeof(k_off);

            for (uint32_t b = 0u; b < bytes && have < n; b++) {
                uint32_t v = 0u;
                const uint32_t more = atoms_of(g_pin.b[sizeof(k_start) + b], &v);

                CHECK(more != 0u);
                got |= (v & ((1u << more) - 1u)) << have;
                have += more;
            }
            CHECK_EQ(have, n);
            CHECK_EQ(got, wanted);
            for (uint32_t h = 0xC0u; h < 0x100u; h++) {
                uint32_t v = 0u;

                one = one || (atoms_of(h, &v) == n && (v & all) == wanted);
            }
            CHECK(!one || bytes == 1u);
            g_pin.n = 0u;
        }
    }
}

static uint16_t g_long[0x6400];

/* Branches that far from each other, the first at once. */
static uint32_t apart(const uint16_t *distance, uint32_t n)
{
    uint32_t at = 0u;

    for (uint32_t i = 0u; i < sizeof(g_long) / sizeof(g_long[0]); i++) {
        g_long[i] = NOP;
    }
    for (uint32_t i = 0u; i < n; i++) {
        at += distance[i];
        g_long[at - 1u] = TAKEN;
    }
    return at;
}

/* Cycle counts, from 4 up, which is what they are counted from. */
static void test_etm_counts(void)
{
    static const uint16_t k_far[] = {1,  4,   5,   7,    8,    19, 20,
                                     131, 132, 4095, 4096, 3,  1,  6};
    static const uint16_t k_wide[] = {1, 99, 100, 101};
    uint32_t n = apart(k_far, 14u);

    etm(0x10u);
    poke(TRCCCCTLR, 4u);
    etm_run(g_long, n, n);
    ETM_SAID("cycle counts", ASYNC, 0x01, 0x0D, 0x01, 0x00, 0x04, 0x04, AT_CODE, /**/
             0xF7, 0x0F, 0x01,                      /* since when, nobody knows   */
             0xF7, 0x10, 0xF7, 0x11, 0xF7, 0x13,    /* 4, 5, 7                    */
             0xF7, 0x0C, 0x04, 0xF7, 0x0C, 0x0F,    /* 8, 19                      */
             0xF7, 0x0E, 0x01, 0x10,                /* 20                         */
             0xF7, 0x0E, 0x01, 0x7F,                /* 131                        */
             0xF7, 0x0E, 0x01, 0x80, 0x01,          /* 132                        */
             0xF7, 0x0E, 0x01, 0xFB, 0x1F,          /* 4095                       */
             0xF7, 0x0F, 0x01,                      /* one more than 12 bits have */
             0xDB, 0x10,                            /* 3, too few; and one        */
             0xF7, 0x12, 0x00, 0x03);               /* each certain already       */
    n = apart(k_wide, 4u);
    etm(0x10u);
    poke(TRCCCCTLR, 100u);
    etm_run(g_long, n, n);
    ETM_SAID("from 100", ASYNC, 0x01, 0x0D, 0x01, 0x00, 0x64, 0x04, AT_CODE, 0xF7, 0x0F,
             0x01, 0xDB, 0x0E, 0x01, 0x63, 0xF7, 0x11, 0x00, 0x03);
}

/* A timestamp, of 0: behind the first branch, an ISB, and what TRCTSCTLR asks; an
 * exception and its return at once. With counts, the cycles since the last one. */
static void test_etm_times(void)
{
    static const uint16_t k_code[] = {TAKEN,  NOP,    TAKEN, 0xF3BF, 0x8F6F, TAKEN,
                                      0xBF18, 0xF3BF, 0x8F6F, NOP,    TAKEN};
    uint16_t many[40];

    etm(0x800u);
    etm_run(k_code, 11u, 9u);
    ETM_SAID("times", START, 0xF7, 0x02, 0x00, 0xDB, 0x02, 0x00, 0xFD, OFF);
    etm(0x810u);
    poke(TRCCCCTLR, 4u);
    etm_run(k_code, 11u, 9u);
    ETM_SAID("times and counts", ASYNC, 0x01, 0x0D, 0x01, 0x00, 0x04, 0x04, AT_CODE, /**/
             0xF7, 0x0F, 0x01, 0x03, 0x00, 0x00, /**/
             0xDB, 0x03, 0x00, 0x03,             /* 3 behind the count             */
             0xF7, 0x10, 0xDA, 0x10, 0x00, 0x03);

    for (uint32_t i = 0u; i < 40u; i++) {
        many[i] = TAKEN;
    }
    etm(0x800u);
    poke(TRCRSCTLR3, (2u << 16) | 1u); /* the counter's, at each 10 */
    poke(TRCCNTRLDVR0, 9u);
    poke(TRCTSCTLR, 3u);
    etm_run(many, 40u, 25u);
    ETM_SAID("times by a counter", START, 0xF7, 0x02, 0x00, 0xC6, 0x02, 0x00, 0xC6, 0x02,
             0x00, 0xC0, OFF);
    /* What the counter's first bit does not name is nobody. */
    etm(0x800u);
    poke(TRCRSCTLR3, (2u << 16) | 2u);
    poke(TRCCNTRLDVR0, 9u);
    poke(TRCTSCTLR, 3u);
    etm_run(many, 40u, 24u);
    ETM_SAID("times by nothing", START, 0xF7, 0x02, 0x00, 0xD3, OFF);
}

/* Events, of a trace that is off and has begun for them; and in one that is on. */
static void test_etm_events(void)
{
    uint16_t ring[RING];

    for (uint32_t i = 0u; i < RING; i++) {
        ring[i] = NOP;
    }
    ring[RING - 1u] = 0xE7CDu; /* b back to the first */
    etm(0u);
    poke(TRCVICTLR, 0x200u);
    poke(TRCRSCTLR2, (2u << 16) | 1u);
    poke(TRCCNTRLDVR0, 9u);
    poke(TRCEVENTCTL0R, 2u);
    poke(TRCEVENTCTL1R, 1u);
    etm_run(ring, RING, 35u);
    ETM_SAID("events alone", ASYNC, 0x01, 0x05, 0x00, 0x00, 0x71, 0x71, 0x71, 0x00,
             0x03);

    /* The single-shot control's, the second event: once, and then each time. */
    for (uint32_t again = 0u; again < 2u; again++) {
        etm(0u);
        poke(DWT_COMP0, CODE + 4u);
        poke(DWT_FUNCTION0, 8u);
        poke(TRCRSCTLR3, (3u << 16) | 1u);
        poke(TRCEVENTCTL0R, 3u << 8);
        poke(TRCEVENTCTL1R, 2u);
        poke(TRCSSPCICR0, 1u);
        poke(TRCSSCCR0, again << 24);
        CHECK_EQ(peek(TRCSSCSR0), 8u);
        etm_run(ring, RING, 110u);
        if (again == 0u) {
            ETM_SAID("one shot", START, 0x72, 0xDB, OFF);
        } else {
            ETM_SAID("each shot", START, 0x72, 0xF7, 0x72, 0xF7, 0x72, OFF);
        }
        CHECK_EQ(peek(TRCSSCSR0), 0x80000008u);
        poke(TRCSSCSR0, 0u);
        CHECK_EQ(peek(TRCSSCSR0), 8u);
    }
    /* Both at once, and neither one's that nobody names. */
    etm(0u);
    poke(TRCRSCTLR2, (2u << 16) | 1u);
    poke(TRCCNTRLDVR0, 9u);
    poke(TRCEVENTCTL0R, 0x0202u);
    poke(TRCEVENTCTL1R, 3u);
    etm_run(ring, RING, 11u);
    ETM_SAID("both", START, 0x73, 0x00, 0x03);
    etm(0u);
    poke(DWT_COMP0, CODE + 4u);
    poke(DWT_FUNCTION0, 8u);
    poke(TRCSSPCICR0, 1u);
    poke(TRCRSCTLR2, (3u << 16) | 2u);
    poke(TRCEVENTCTL0R, 2u);
    poke(TRCEVENTCTL1R, 1u);
    etm_run(ring, RING, 11u);
    ETM_SAID("nobody's", ASYNC, 0x01, 0x05, 0x00, 0x00, 0x04, AT_CODE, 0x00, 0x03);
}

/* Traced where two comparators' blocks are both, and where they are not. */
static void test_etm_pairs(void)
{
    uint16_t hw[16];

    for (uint32_t i = 0u; i < 16u; i++) {
        hw[i] = TAKEN;
    }
    for (uint32_t out = 0u; out < 2u; out++) {
        etm(0u);
        poke(DWT_COMP0, CODE);
        poke(DWT_MASK0, 4u); /* 8 of them    */
        poke(DWT_FUNCTION0, 8u);
        poke(DWT_COMP0 + 16u, CODE + 8u);
        poke(DWT_MASK0 + 16u, 3u); /* and 4, within */
        poke(DWT_FUNCTION0 + 16u, 8u);
        poke(TRCRSCTLR2, (1u << 16) | 1u | (out << 21));
        poke(TRCRSCTLR3, (1u << 16) | 2u);
        poke(TRCVICTLR, 0x281u);
        etm_run(hw, 16u, 16u);
        if (out == 0u) {
            ETM_SAID("both blocks", ASYNC, 0x01, 0x05, 0x00, 0x00, 0x04, /**/
                     0x83, 0x04, 0x10, 0x00, 0x20, 0x00, 0xC0, OFF);
        } else {
            ETM_SAID("but for both", START, 0xC0, 0x2D, 0x01, 0x04, /**/
                     0x83, 0x08, 0x10, 0x00, 0x20, 0x00, 0xC4, OFF);
        }
    }
    /* A resource, and a pair, that are not there. */
    for (uint32_t n = 2u; n < 8u; n++) {
        etm(0u);
        poke(TRCRSCTLR2, (1u << 16) | (1u << 20));
        poke(TRCRSCTLR3, (1u << 16) | (1u << 20));
        poke(TRCVICTLR, 0x200u | n);
        etm_run(hw, 16u, 4u);
        if (n < 4u) {
            ETM_SAID("another that is", START, 0xC0, OFF);
        } else {
            CHECK_EQ(g_pin.n, 0u);
        }
        etm(0u);
        poke(TRCVICTLR, 0x280u | n);
        etm_run(hw, 16u, 4u);
        CHECK_EQ(g_pin.n, 0u);
    }
}

/* What came of conditional instructions: one, two in a packet padded, and seven. */
static void test_etm_results(void)
{
    static const uint16_t k_one[] = {0xBF08, 0x4408};         /* it eq: add */
    static const uint16_t k_two[] = {0xBF0C, 0x4408, 0x4408}; /* ite eq     */
    static const uint16_t k_seven[] = {0xBF01, 0x4408, 0x4408, 0x4408, 0x4408,
                                       0xBF1A, 0x4408, 0x4408, 0x4408, TAKEN};

    etm(0x700u);
    etm_run(k_one, 2u, 2u);
    ETM_SAID("a result", ASYNC, 0x01, 0x05, 0x0E, 0x00, 0x04, AT_CODE, 0x49, 0x00, 0x03);
    etm(0x700u);
    etm_run(k_two, 3u, 3u);
    ETM_SAID("two results", ASYNC, 0x01, 0x05, 0x0E, 0x00, 0x04, AT_CODE, 0x51, 0xFF,
             0x00, 0x03); /* the oldest lowest, and nobody's below, as the part has it */
    /* Yes four times, no twice, and yes. */
    etm(0x700u);
    etm_run(k_seven, 10u, 10u);
    ETM_SAID("seven", ASYNC, 0x01, 0x05, 0x0E, 0x00, 0x04, AT_CODE, 0x50, 0x55, 0xF7,
             0x49, OFF);
}

/*
 * What an instruction is to TRCCONFIGR.COND, whatever its registers: a load, a store,
 * neither, or a branch, which has an atom. From the tables of DDI 0403E's A5.2 and
 * A5.3, and each is one that is not made, for what it is does not turn on that.
 */
enum { LOAD = 1, STORE = 2, OTHER = 4, BRANCH = 8 };

static const struct {
    uint16_t is;
    uint16_t any; /* the bits that may be so or so */
    uint16_t is1;
    uint16_t any1;
    uint8_t kind;
} k_kinds[] = {
    {0x0000, 0x3FFF, 0, 0, OTHER},       /* shifts, adds, compares: 0000 to 3FFF */
    {0x4000, 0x03FF, 0, 0, OTHER},       /* data processing                      */
    {0x4400, 0x007B, 0, 0, OTHER},       /* add, not to the pc                   */
    {0x4600, 0x007B, 0, 0, OTHER},       /* mov                                  */
    {0x4487, 0x0068, 0, 0, BRANCH},      /* add pc, r                            */
    {0x4687, 0x0068, 0, 0, BRANCH},      /* mov pc, r                            */
    {0x4700, 0x0068, 0, 0, BRANCH},      /* bx                                   */
    {0x4780, 0x0068, 0, 0, BRANCH},      /* blx                                  */
    {0x4800, 0x07FF, 0, 0, LOAD},        /* ldr, by the pc                       */
    {0x5000, 0x01FF, 0, 0, STORE},       /* str, strh, strb                      */
    {0x5200, 0x01FF, 0, 0, STORE},       {0x5400, 0x01FF, 0, 0, STORE},
    {0x5600, 0x01FF, 0, 0, LOAD},        /* ldrsb, ldr, ldrh, ldrb, ldrsh        */
    {0x5800, 0x07FF, 0, 0, LOAD},        {0x6000, 0x07FF, 0, 0, STORE},
    {0x6800, 0x07FF, 0, 0, LOAD},        {0x7000, 0x07FF, 0, 0, STORE},
    {0x7800, 0x07FF, 0, 0, LOAD},        {0x8000, 0x07FF, 0, 0, STORE},
    {0x8800, 0x07FF, 0, 0, LOAD},        {0x9000, 0x07FF, 0, 0, STORE},
    {0x9800, 0x07FF, 0, 0, LOAD},        {0xA000, 0x0FFF, 0, 0, OTHER},
    {0xB000, 0x00FF, 0, 0, OTHER},       /* sp up and down                       */
    {0xB200, 0x00FF, 0, 0, OTHER},       /* extends                              */
    {0xB401, 0x01FE, 0, 0, STORE},       /* push                                 */
    {0xBA00, 0x007F, 0, 0, OTHER},       /* rev, rev16                           */
    {0xBC01, 0x00FE, 0, 0, LOAD},        /* pop                                  */
    {0xBD00, 0x00FF, 0, 0, BRANCH},      /* and to the pc                        */
    {0xC001, 0x07FE, 0, 0, STORE},       /* stm                                  */
    {0xC801, 0x07FE, 0, 0, LOAD},        /* ldm                                  */
    {0xE000, 0x07FF, 0, 0, BRANCH},      /* b                                    */
    {0xE880, 0x0027, 0x0003, 0x1FFC, STORE},  /* stm.w                           */
    {0xE890, 0x0027, 0x0003, 0x1FFC, LOAD},   /* ldm.w                           */
    {0xE890, 0x0027, 0x8001, 0x1FFE, BRANCH}, /* with the pc                     */
    {0xE900, 0x0027, 0x0003, 0x1FFC, STORE},  /* stmdb                           */
    {0xE910, 0x0027, 0x0003, 0x1FFC, LOAD},   /* ldmdb                           */
    {0xE910, 0x0027, 0x8001, 0x1FFE, BRANCH}, {0xE840, 0x0007, 0x1800, 0x01FF, STORE},
    {0xE850, 0x0007, 0x1F00, 0x00FF, LOAD},   /* strex, ldrex                    */
    {0xE8C0, 0x0007, 0x1F48, 0x0013, STORE},  /* strexb, strexh                  */
    {0xE8D0, 0x0007, 0x1F4F, 0x0010, LOAD},   /* ldrexb, ldrexh                  */
    {0xE8D0, 0x0007, 0xF000, 0x0017, BRANCH}, /* tbb, tbh                        */
    {0xE940, 0x0087, 0x1200, 0x00FF, STORE},  /* strd                            */
    {0xE950, 0x0087, 0x1200, 0x00FF, LOAD},   /* ldrd                            */
    {0xE860, 0x0087, 0x1200, 0x00FF, STORE},  {0xE870, 0x0087, 0x1200, 0x00FF, LOAD},
    {0xEA00, 0x0017, 0x0100, 0x70F7, OTHER},  /* and, and so on                  */
    {0xEB00, 0x0017, 0x0100, 0x70F7, OTHER},  {0xEE00, 0x0007, 0x0A00, 0xF02F, OTHER},
    {0xEC40, 0x0007, 0x1A10, 0x002F, OTHER},  /* vmov, of two registers          */
    {0xEC50, 0x0007, 0x1A10, 0x002F, OTHER},  {0xEC80, 0x0047, 0x0A02, 0x0000, STORE},
    {0xEC90, 0x0047, 0x0A02, 0x0000, LOAD},   /* vstm, vldm                      */
    {0xED20, 0x0007, 0x0A02, 0x0000, STORE},  {0xED30, 0x0007, 0x0A02, 0x0000, LOAD},
    {0xED00, 0x00C7, 0x0A00, 0xF0FF, STORE},  /* vstr                            */
    {0xED10, 0x00C7, 0x0A00, 0xF0FF, LOAD},   /* vldr                            */
    {0xF000, 0x0417, 0x0100, 0x70FF, OTHER},  /* and.w, an immediate             */
    {0xF100, 0x0417, 0x0100, 0x70FF, OTHER},  {0xF240, 0x048F, 0x0100, 0x70FF, OTHER},
    {0xF3BF, 0x0000, 0x8F4F, 0x0010, OTHER},  /* dsb, dmb                        */
    {0xF3BF, 0x0000, 0x8F6F, 0x0000, BRANCH}, /* isb, which has an atom          */
    {0xF3EF, 0x0000, 0x8003, 0x0000, OTHER},  /* mrs                             */
    {0xF3AF, 0x0000, 0x8000, 0x0000, OTHER},  /* nop.w                           */
    {0xF000, 0x07FF, 0x9000, 0x2FFF, BRANCH}, /* b.w                             */
    {0xF000, 0x07FF, 0xD000, 0x2FFF, BRANCH}, /* bl                              */
    {0xF800, 0x0007, 0x1C01, 0x01FE, STORE},  /* strb, strh, str                 */
    {0xF820, 0x0007, 0x1C01, 0x01FE, STORE},  {0xF840, 0x0007, 0x1C01, 0x01FE, STORE},
    {0xF880, 0x0047, 0x1000, 0x6FFF, STORE},  {0xF8A0, 0x0007, 0x1000, 0x6FFF, STORE},
    {0xF810, 0x0107, 0x1C01, 0x01FE, LOAD},   /* ldrb, ldrsb                     */
    {0xF830, 0x0107, 0x1C01, 0x01FE, LOAD},   /* ldrh, ldrsh                     */
    {0xF850, 0x0007, 0x1C01, 0x01FE, LOAD},   /* ldr                             */
    {0xF890, 0x0107, 0x1000, 0x6FFF, LOAD},   {0xF8B0, 0x0107, 0x1000, 0x6FFF, LOAD},
    {0xF8D0, 0x0007, 0x1000, 0x6FFF, LOAD},   {0xF850, 0x0007, 0xF000, 0x0037, BRANCH},
    {0xF8D0, 0x0007, 0xF000, 0x0FFF, BRANCH}, /* ldr pc                          */
    {0xF810, 0x0107, 0xF000, 0x0037, OTHER},  /* pld and pli                     */
    {0xF890, 0x0107, 0xF000, 0x0FFF, OTHER},  {0xFA00, 0x0077, 0xF000, 0x0F07, OTHER},
    {0xFB00, 0x0007, 0x1000, 0x0F07, OTHER},  /* mla                             */
    {0xFB80, 0x0007, 0x1200, 0x0007, OTHER},  /* smull                           */
};

static void test_etm_kinds(void)
{
    uint32_t seed = 7u;

    for (uint32_t i = 0u; i < sizeof(k_kinds) / sizeof(k_kinds[0]); i++) {
        const bool wide = (k_kinds[i].is & 0xF800u) >= 0xE800u;
        uint32_t asked = 0u;

        for (uint32_t n = 0u; n < 72u; n++) {
            const uint32_t cond = n % 3u == 2u ? 7u : n % 3u + 1u; /* 1, 2 and 7 */
            uint16_t hw[3] = {0xBF18, 0, 0};                       /* it ne      */
            uint32_t got = 0u;

            if (n % 3u == 0u) { /* none of the bits, all of them, and any */
                seed = seed * 1103515245u + 12345u;
            }
            const uint32_t any = n < 3u ? 0u : n < 6u ? ~0u : (seed >> 8) ^ (seed << 13);

            hw[1] = (uint16_t)(k_kinds[i].is | (k_kinds[i].any & any));
            hw[2] = (uint16_t)(k_kinds[i].is1 | (k_kinds[i].any1 & (any >> 11)));
            etm(cond << 8);
            etm_run(hw, wide ? 3u : 2u, 2u);
            if (g_cpu.r[ARMV7M_PC] != CODE + (wide ? 6u : 4u)) {
                g_pin.n = 0u;
                continue; /* it is refused */
            }
            asked++;
            for (uint32_t b = 23u; b < g_pin.n; b++) {
                const uint8_t v = g_pin.b[b];

                if ((v & 0xF0u) == 0x40u) {
                    got |= 1u;
                } else if (v == 0xF6u) {
                    got |= 2u;
                } else if (v == 0x2Du) {
                    break;
                }
            }
            const uint32_t want = k_kinds[i].kind == BRANCH      ? 2u
                                  : (k_kinds[i].kind & cond) != 0u ? 1u
                                                                   : 0u;
            if (got != want) {
                printf("  %04X %04X, COND %u\n", hw[1], hw[2], cond);
            }
            CHECK_EQ(got, want);
            g_pin.n = 0u;
        }
        CHECK(asked >= 36u);
    }
}

static void jump(uint8_t *ram, uint32_t at, uint32_t reg)
{
    ram[at] = (uint8_t)(reg << 3);
    ram[at + 1u] = 0x47u; /* bx */
}

/* An address in as few bytes as say it: one of the last three, the bits that differ,
 * or all of them; and of the last three, those there have been none of are 0. */
static void test_etm_addresses(void)
{
    static uint8_t low[0x100];
    static uint8_t high[0x2000];
    static const uint16_t k_hw[] = {0x4700, 0x4710}; /* bx r0; bx r2 */

    etm(0u);
    CHECK(emu_bus_add_ram(&g_bus, "low", 0u, low, sizeof(low)));
    CHECK(emu_bus_add_ram(&g_bus, "high", RAM_BASE + RAM_SIZE, high, sizeof(high)));
    jump(low, 0u, 1u);
    jump(g_ram, 0x1080u, 3u);
    jump(g_ram, 0x1200u, 4u);
    jump(high, 0x1200u, 5u);
    g_cpu.r[0] = 1u;
    g_cpu.r[1] = CODE + 3u;
    g_cpu.r[2] = CODE + 0x81u;
    g_cpu.r[3] = CODE + 0x201u;
    g_cpu.r[4] = RAM_BASE + RAM_SIZE + 0x1201u;
    g_cpu.r[5] = CODE + 0x81u;
    etm_run(k_hw, 2u, 8u);
    ETM_SAID("addresses", START, 0xF7, 0x91,          /* to 0, which is not said yet */
             0xF7, 0x9B, 0x01, 0x10, 0x00, 0x20,      /* CODE + 2                    */
             0xF7, 0x96, 0x40,                        /* + 80                        */
             0xF7, 0x96, 0x80, 0x12,                  /* + 200                       */
             0xF7, 0x9B, 0x00, 0x12, 0x01, 0x20,      /* one bit, the 17th           */
             0xF7, 0x92,                              /* + 80 again                  */
             0xF7, 0x92, 0xF7, OFF);                  /* + 200; the last is not run  */
    etm(0u);
    jump(g_ram, 0x1200u, 4u);
    g_cpu.r[0] = CODE + 0x201u;
    g_cpu.r[4] = CODE + 0x201u;
    etm_run(k_hw, 1u, 3u);
    ETM_SAID("where it is", START, 0xF7, 0x96, 0x80, 0x12, 0xF7, 0x90, 0xF7, OFF);
}

/* Each 1,024 bytes the trace is begun again, for whoever comes then: what is held
 * goes before, the last branch is not certain yet, and the address is said again. */
static void test_etm_sync(void)
{
    static const uint8_t k_start[] = {START};
    static const uint8_t k_again[] = {0xF7, ASYNC, 0x01, 0x05, 0x00, 0x01,
                                      0xF7, 0x83,  0x1A, 0x10, 0x00, 0x20,
                                      0x00};
    uint16_t ring[RING];
    uint32_t n = 0u;

    for (uint32_t i = 0u; i < RING - 1u; i++) {
        ring[i] = TAKEN;
    }
    ring[RING - 1u] = 0xE7CDu;
    etm(0u);
    /* 23 bytes, 1,001 of 24 branches, one more, and the one that it is seen at. */
    etm_run(ring, RING, 24024u + 2u + 25u);
    CHECK_EQ(g_pin.n, 23u + 1001u + sizeof(k_again) + 2u + 4u);
    CHECK(memcmp(g_pin.b, k_start, 23u) == 0);
    for (n = 23u; n < 1024u; n++) {
        CHECK_EQ(g_pin.b[n], 0xD4u);
    }
    CHECK(memcmp(&g_pin.b[1024], k_again, sizeof(k_again)) == 0);
    CHECK_EQ(g_pin.b[1024u + sizeof(k_again)], 0xD4u);
    CHECK_EQ(g_pin.b[1024u + sizeof(k_again) + 1u], 0xF7u);
    g_pin.n = 0u;
}

/* What is held leaves with the program that is over, and not when it is stopped. */
static void test_etm_ends(void)
{
    static const uint16_t k_code[] = {TAKEN, NOT, TAKEN, 0xBE00};
    static const uint8_t k_want[] = {START, 0xFD};

    for (uint32_t over = 0u; over < 2u; over++) {
        etm(0u);
        code(k_code, 4u);
        poke(TRCPRGCTLR, 1u);

        const uint32_t ends = g_pin.ends;

        run(3u, 1u);
        CHECK_EQ(g_pin.ends, ends + 1u); /* the first's, which has a frame's worth */
        if (over != 0u) {
            halt();
        }
        read_frames();
        if (over == 0u) { /* one frame, and what is behind it stays */
            CHECK(g_read.n < 23u);
        } else {
            CHECK(g_read.n == 24u && memcmp(g_read.b, k_want, 24u) == 0);
        }
    }
    g_pin.n = 0u;
}

#if EMU_HAVE_JIT
/* The program there to its end by either backend, three instructions a slice at first;
 * `at` is asked before each. */
static uint32_t g_entered;
static uint32_t g_fell;

static void by_backend(bool jit, void (*at)(uint32_t slice))
{
    const emu_backend_t *const by = jit ? &armv7m_backend_jit : &armv7m_backend_interp;
    const emu_backend_t *const was = armv7m_backend;
    emu_cpu_t *const cpu = (emu_cpu_t *)(void *)&g_cpu;
    emu_jit_stats_t before;
    emu_jit_stats_t after;

    armv7m_backend = by;
    if (jit) {
        CHECK(by->init(cpu));
        by->reset(cpu);
    }
    emu_jit_get_stats(&before);
    for (uint32_t i = 0u; i < 100u && g_cpu.state == EMU_STATE_RUNNING; i++) {
        uint32_t did = 0u;

        if (at != NULL) {
            at(i);
        }
        (void)by->run(cpu, i < 4u ? 3u : 1000u, &did);
        armv7m_tu_slice(&g_cpu);
    }
    emu_jit_get_stats(&after);
    armv7m_backend = was;
    CHECK_EQ(g_cpu.state, EMU_STATE_HALTED);
    g_entered = after.block_entries - before.block_entries;
    g_fell = after.interp_fallbacks - before.interp_fallbacks;
}

enum { FEW = 60 };

/* The interpreter's bytes, `least` or more; and then the JIT's, which have to be the
 * same, of blocks: one instruction in `few`, if that is not 0, is the most that the
 * interpreter may have been left. */
static void as_interpreted(bool jit, uint32_t least, uint32_t few)
{
    static uint8_t s_want[sizeof(g_pin.b)];
    static uint32_t s_n;
    static uint64_t s_retired;
    const uint64_t retired = g_cpu.retired - g_began;

    if (!jit) {
        s_n = g_pin.n;
        s_retired = retired;
        memcpy(s_want, g_pin.b, s_n);
        CHECK(s_n >= least);
        return;
    }
    CHECK_EQ(g_pin.n, s_n);
    CHECK(memcmp(g_pin.b, s_want, s_n) == 0);
    CHECK_EQ(retired, s_retired);
    if (few != 0u) {
        CHECK(g_entered != 0u && g_fell < s_retired / few);
    }
}

/*
 * Translated code tells the ETM of its branches by itself: one of every kind here,
 * two hundred times, and the bytes are those that the interpreter's instructions make
 * -- **and it was translated code**, but for LDRT, which is the interpreter's from
 * inside of a block, and the few turns before the loop was one.
 */
static const uint16_t k_branches[] = {
    0x25C8,         /*    movs  r5, #200             */
    0x2001,         /* 1: movs  r0, #1               */
    0xF000, 0xF822, /*    bl    7f                   */
    0xB110,         /*    cbz   r0, 2f: it is not    */
    0xB908,         /*    cbnz  r0, 2f: it is        */
    NOP, NOP,       /*                               */
    0x2D64,         /* 2: cmp   r5, #100             */
    0xD100,         /*    bne   3f: once it is not   */
    NOP,            /*                               */
    0xE8DF, 0xF000, /* 3: tbb   [pc, r0]             */
    0x0101,         /*    both to the next           */
    0xF20F, 0x0335, /*    adr   r3, 8f + 1           */
    0x4798,         /*    blx   r3                   */
    0xE002,         /*    b     6f                   */
    NOP, NOP, NOP,  /*                               */
    0xF3BF, 0x8F6F, /* 6: isb                        */
    0xF015, 0x0F01, /*    tst   r5, #1               */
    0xBF08,         /*    it    eq                   */
    0xE001,         /*    beq   4f                   */
    0x3701,         /*    adds  r7, #1               */
    NOP,            /*                               */
    0xBF0C,         /* 4: ite   eq                   */
    0x3601,         /*    addeq r6, #1               */
    0x3701,         /*    addne r7, #1               */
    0x4C06,         /*    ldr   r4, =RAM + 0xF000    */
    0xF854, 0x4E00, /*    ldrt  r4, [r4]             */
    0x3D01,         /*    subs  r5, #1               */
    0xD1DB,         /*    bne   1b                   */
    0xBE00,         /*    bkpt                       */
    0x3201,         /* 7: adds  r2, #1               */
    0x4770,         /*    bx    lr                   */
    NOP, NOP,       /*                               */
    0xB510,         /* 8: push  {r4, lr}             */
    0x3201,         /*    adds  r2, #1               */
    0xBD10,         /*    pop   {r4, pc}             */
    0x0000,         /*                               */
    0xF000, 0x2000, /*    RAM + 0xF000               */
};

/* By both, and `traced` is what the JIT is to have been. */
static void branches(uint32_t configr, const uint32_t *regs, bool traced)
{
    for (uint32_t jit = 0u; jit < 2u; jit++) {
        etm(configr);
        if (regs != NULL) {
            poke(TRCVICTLR, 0x200u | regs[0]);
            poke(TRCTSCTLR, regs[1]);
            poke(TRCEVENTCTL0R, regs[2]);
            poke(TRCEVENTCTL1R, regs[3]);
            poke(TRCRSCTLR2, regs[4]);
            poke(TRCRSCTLR3, regs[5]);
            poke(TRCCNTRLDVR0, 9u);
        }
        code(k_branches, sizeof(k_branches) / sizeof(k_branches[0]));
        poke(TRCPRGCTLR, 1u);
        CHECK_EQ(g_cpu.tu.traced, traced);
        CHECK_EQ(g_cpu.tu.aside, !traced);
        CHECK_EQ(g_cpu.jit_blocked, !traced);
        by_backend(jit != 0u, NULL);
        CHECK_EQ(g_cpu.r[2], 400u);
        CHECK_EQ(g_cpu.r[6], 100u);
        CHECK_EQ(g_cpu.r[7], 200u);
        as_interpreted(jit != 0u, 0u, traced ? FEW : 0u);
    }
    g_pin.n = 0u;
}

static void test_etm_in_blocks(void)
{
    static const uint32_t k_options[] = {
        0u, 1u << 3, 1u << 4, 1u << 11, 1u << 12, (1u << 4) | (1u << 11),
        (1u << 3) | (1u << 4) | (1u << 11) | (1u << 12),
    };

    for (uint32_t i = 0u; i < sizeof(k_options) / sizeof(k_options[0]); i++) {
        branches(k_options[i], NULL, true);
    }
}

/*
 * A branch in an IT block that the translator leaves to the interpreter: the whole of the
 * IT is, and what stands behind it is run only where the branch is not taken. Traced or
 * not: what the ETM is not told of is refused by itself, and would hide the other.
 */
static void test_etm_left_in_it(void)
{
    static const uint16_t k_code[] = {
        0x25C8,         /*  0: movs r5, #200          */
        0xA304,         /*  2: add r3, pc, #16        */
        0x3301,         /*  4: adds r3, #1            */
        0x3101,         /*  6: adds r1, #1            */
        0x07E8,         /*  8: lsls r0, r5, #31       */
        0xBF08,         /*  a: it eq                  */
        0x4718,         /*  c: bxeq r3                */
        0x3601,         /*  e: adds r6, #1            */
        0xBF00,         /* 10: nop                    */
        0xBF00,         /* 12: nop                    */
        0x3D01,         /* 14: subs r5, #1            */
        0xD1F6,         /* 16: bne.n 6 <.text+0x6>    */
        0xBE00,         /* 18: bkpt 0x0000            */
        0xBF00,         /* 1a: nop                    */
    };

    for (uint32_t i = 0u; i < 4u; i++) {
        const bool jit = (i & 1u) != 0u;
        const bool traced = i >= 2u;

        etm(0u);
        code(k_code, sizeof(k_code) / sizeof(k_code[0]));
        poke(TRCPRGCTLR, traced ? 1u : 0u);
        CHECK(g_cpu.tu.traced == traced && !g_cpu.tu.aside);
        by_backend(jit, NULL);
        CHECK_EQ(g_cpu.r[1], 200u);
        CHECK_EQ(g_cpu.r[6], 100u);
        CHECK(!jit || g_entered >= 100u);
        as_interpreted(jit, traced ? 60u : 0u, 0u);
    }
    g_pin.n = 0u;
}

/*
 * When a branch is all that there is to tell, and when the JIT has to stand aside: an
 * event that is said at each instruction, or that the counter decides, which goes at each.
 * Selector 0 is never and 1 always; 2 and 3 are TRCRSCTLR2 and 3, whose bits 19:16
 * are the kind, 2 the counter's; and with bit 7, the pair of them that is numbered.
 */
static void test_etm_when_aside(void)
{
    enum { CNT = (2u << 16) | 1u, PCS = (1u << 16) | 1u, NEG = 1u << 20 };
    static const struct {
        uint32_t reg[6]; /* TRCVICTLR, TSCTLR, EVENTCTL0R, EVENTCTL1R, RSCTLR2, RSCTLR3 */
        bool traced;
    } k_rows[] = {
        /* What is traced at all. */
        {{0x01u, 0u, 0u, 0u, CNT, CNT}, true},
        {{0x00u, 0u, 0u, 0u, CNT, CNT}, true},
        {{0x02u, 0u, 0u, 0u, CNT, 0u}, false},
        {{0x02u, 0u, 0u, 0u, 0u, CNT}, true},
        {{0x02u, 0u, 0u, 0u, PCS, CNT}, true},
        {{0x02u, 0u, 0u, 0u, 3u << 16, CNT}, true},
        {{0x02u, 0u, 0u, 0u, 6u << 16, CNT}, true},
        {{0x03u, 0u, 0u, 0u, 0u, CNT}, false},
        {{0x03u, 0u, 0u, 0u, CNT, 0u}, true},
        {{0x03u, 0u, 0u, 0u, CNT, PCS | NEG}, true},
        {{0x04u, 0u, 0u, 0u, CNT, CNT}, true},
        {{0x80u, 0u, 0u, 0u, CNT, CNT}, true},
        {{0x81u, 0u, 0u, 0u, CNT, 0u}, false},
        {{0x81u, 0u, 0u, 0u, 0u, CNT}, false},
        {{0x81u, 0u, 0u, 0u, NEG, NEG}, true},
        {{0x82u, 0u, 0u, 0u, CNT, CNT}, true},
        /* When there is a timestamp. */
        {{0x01u, 0x02u, 0u, 0u, CNT, 0u}, false},
        {{0x01u, 0x03u, 0u, 0u, CNT, 0u}, true},
        {{0x01u, 0x81u, 0u, 0u, 0u, CNT}, false},
        /* The first event, and the second: if they are said at all. */
        {{0x01u, 0u, 0x01u, 0u, 0u, 0u}, true},
        {{0x01u, 0u, 0x01u, 1u, 0u, 0u}, false},
        {{0x01u, 0u, 0x01u, 2u, 0u, 0u}, true},
        {{0x01u, 0u, 0x00u, 3u, CNT, CNT}, true},
        {{0x01u, 0u, 0x02u, 1u, CNT, 0u}, false},
        {{0x01u, 0u, 0x02u, 1u, 0u, CNT}, true},
        {{0x01u, 0u, 0x02u, 1u, NEG, 0u}, false},
        {{0x01u, 0u, 0x0100u, 1u, 0u, 0u}, true},
        {{0x01u, 0u, 0x0100u, 2u, 0u, 0u}, false},
        {{0x01u, 0u, 0x0300u, 2u, 0u, CNT}, false},
        {{0x01u, 0u, 0x0300u, 2u, CNT, 0u}, true},
        {{0x01u, 0u, 0x8100u, 2u, CNT, NEG}, false},
    };

    for (uint32_t i = 0u; i < sizeof(k_rows) / sizeof(k_rows[0]); i++) {
        branches(1u << 11, k_rows[i].reg, k_rows[i].traced);
    }
    /* And conditional instructions, each of which is told of. */
    branches(1u << 8, NULL, false);
}

/*
 * And the DWT's packets of exceptions, with their times: a fault in the middle of a
 * block, whose count is not written down until it ends. The ETM's beside them: which
 * unit speaks first is another matter there, a block's branches being told as they are
 * made, so each stream has to be the same by itself.
 */
static void test_exceptions_in_blocks(void)
{
    static const uint16_t k_code[] = {
        0x253C,         /*    movs r5, #60                      */
        0xF04F, 0x5040, /*    mov  r0, #0x30000000: no memory   */
        0x3101,         /* 1: adds r1, #1                       */
        0x3101,         /*    adds r1, #1                       */
        0x6802,         /*    ldr  r2, [r0]                     */
        0x3101,         /*    adds r1, #1                       */
        0x3D01,         /*    subs r5, #1                       */
        0xD1F9,         /*    bne  1b                           */
        0xBE00,         /*    bkpt                              */
        0x9B06,         /* HardFault: ldr r3, [sp, #24]         */
        0x3302,         /*    adds r3, #2: past the load        */
        0x9306,         /*    str  r3, [sp, #24]                */
        0x4770,         /*    bx   lr                           */
    };
    static struct {
        uint8_t b[2][1u << 16];
        uint32_t n[2];
    } s_by[2];

    for (uint32_t both = 0u; both < 2u; both++) {
        memset(s_by, 0, sizeof(s_by));
        for (uint32_t jit = 0u; jit < 2u; jit++) {
            etm(0u);
            code(k_code, sizeof(k_code) / sizeof(k_code[0]));
            poke(RAM_BASE + 4u * ARMV7M_EXC_HARDFAULT, CODE + 21u);
            poke(ITM_TCR, 0x0001000Bu);
            poke(DWT, 0x00010001u);
            poke(TRCPRGCTLR, both);
            CHECK(g_cpu.tu.traced == (both != 0u) && !g_cpu.tu.aside);
            by_backend(jit != 0u, NULL);
            CHECK_EQ(g_cpu.r[1], 180u);
            read_frames();
            for (uint32_t i = 0u; i < g_read.n; i++) {
                const uint32_t of = g_read.of[i] - 1u;

                if (of < 2u && s_by[jit].n[of] < sizeof(s_by[jit].b[of])) {
                    s_by[jit].b[of][s_by[jit].n[of]++] = g_read.b[i];
                }
            }
            g_pin.n = 0u;
        }
        /* In with a time, and out and back with one for the two. */
        CHECK(s_by[0].n[0] >= 60u * (4u + 7u));
        CHECK(both == 0u ? s_by[0].n[1] == 0u : s_by[0].n[1] > 60u * 8u);
        CHECK(memcmp(&s_by[0], &s_by[1], sizeof(s_by[0])) == 0);
    }
}

/*
 * That a trace has begun is said with its first instruction, and translated code tells the
 * ETM of nothing until there is a branch: it is before what the program has another unit
 * do, a word of its own, or the formatter turned off, which leaves out what the ETM says
 * after; and before what is done from outside, between one run and the next.
 */
static void from_outside(uint32_t slice)
{
    if (slice == 1u) {
        poke(ITM, 0x55u);
    }
}

static void test_etm_beside(void)
{
    static const uint16_t k_code[3][5] = {
        {NOP, NOP, 0x6001 /* str r1, [r0] */, NOP, 0xBE00},
        {NOP, NOP, 0x6026 /* str r6, [r4] */, NOP, 0xBE00},
        {NOP, NOP, NOP, NOP, 0xBE00},
    };

    for (uint32_t i = 0u; i < 3u; i++) {
        for (uint32_t jit = 0u; jit < 2u; jit++) {
            etm(0u);
            code(k_code[i], 5u);
            g_cpu.r[0] = ITM;
            g_cpu.r[1] = 0x12345678u;
            g_cpu.r[4] = TPIU_FFCR;
            g_cpu.r[6] = 0x100u;
            poke(TRCPRGCTLR, 1u);
            CHECK(g_cpu.tu.traced && !g_cpu.tu.aside);
            by_backend(jit != 0u, i == 2u ? from_outside : NULL);
            CHECK(jit == 0u || g_entered != 0u);
            for (uint32_t w = 0u; w < 8u; w++) {
                poke(ITM, w);
            }
            as_interpreted(jit != 0u, 40u, 0u);
        }
    }
    g_pin.n = 0u;
}

static void interrupted(uint32_t slice)
{
    if (slice == 2u) {
        g_cpu.enabled[0] = 1u << 24;
        armv7m_set_pending(&g_cpu, 40u, true);
    }
}

/* An interrupt that the JIT's dispatcher takes, though the interpreter is all that runs:
 * the ETM is to say an event at every instruction. The one before it is not made twice. */
static void test_etm_interrupted(void)
{
    static const uint16_t k_code[] = {NOP, NOP, NOP, NOP, NOP, NOP, NOP, 0xBE00,
                                      NOP, NOP, 0x4770 /* handler: bx lr */};

    for (uint32_t jit = 0u; jit < 2u; jit++) {
        etm(0u);
        poke(TRCEVENTCTL0R, 1u);
        poke(TRCEVENTCTL1R, 1u);
        code(k_code, sizeof(k_code) / sizeof(k_code[0]));
        poke(RAM_BASE + 4u * 40u, CODE + 17u);
        poke(TRCPRGCTLR, 1u);
        CHECK(!g_cpu.tu.traced && g_cpu.tu.aside);
        by_backend(jit != 0u, interrupted);
        as_interpreted(jit != 0u, 40u, 0u);
    }
    g_pin.n = 0u;
}
#endif

/* The return stack is empty where a trace is on again, and where a handler begins. Each
 * program begins with a branch, since the first of a trace puts nothing in it. */
static void test_etm_returns(void)
{
    static const uint16_t k_off[] = {
        0xE7FF,         /* b   to the next */
        0xF000, 0xF802, /* bl  f        */
        NOP,    NOP,    /*              */
        NOP,            /* f: not traced */
        0x4770,         /* bx  lr       */
    };
    static const uint16_t k_later[] = {
        0xE7FF,         /*                      */
        0xF000, 0xF800, /* bl  to the next      */
        0xF000, 0xF802, /* and bl f: two are in */
        NOP,    NOP,    /*                      */
        NOP,            /* f: not traced        */
        TAKEN,          /*                      */
        0x4700,         /* bx  r0: the first's  */
    };
    static const uint16_t k_none[] = {TAKEN, NOP, NOP, NOP};
    static const uint16_t k_never[] = {0xBFF8, 0xE7FF}; /* it "never", b */
    static const uint16_t k_long_way[] = {
        0xE7FF,         /*              */
        0xF000, 0xF802, /* bl  f        */
        NOP,    NOP,    /*              */
        0x3801,         /* f: subs r0   */
        0xD1FD,         /* bne f        */
        0x4770,         /* bx  lr       */
    };
    static const uint16_t k_svc[] = {
        0xE7FF,         /*            */
        0xF000, 0xF801, /* bl  f      */
        NOP,            /*            */
        0xDF00,         /* f: svc #0  */
        0x4700,         /* handler: bx r0, to behind the bl */
    };

    etm(0x1000u);
    poke(DWT_COMP0, CODE + 10u);
    poke(DWT_FUNCTION0, 8u);
    poke(TRCRSCTLR2, (1u << 16) | (1u << 20) | 1u);
    poke(TRCVICTLR, 0x202u);
    etm_run(k_off, 7u, 5u);
    ETM_SAID("on again", START, 0xDB, 0x2D, 0x01, 0x04, 0x83, 0x06, 0x10, 0x00, 0x20,
             0x00, 0xF7, 0x96, 0x03, OFF);
    /* Nor is it there again a branch later, when addresses are said as ever. */
    etm(0x1000u);
    poke(DWT_COMP0, CODE + 14u);
    poke(DWT_FUNCTION0, 8u);
    poke(TRCRSCTLR2, (1u << 16) | (1u << 20) | 1u);
    poke(TRCVICTLR, 0x202u);
    g_cpu.r[0] = CODE + 7u;
    etm_run(k_later, 10u, 7u);
    ETM_SAID("on again, and later", START, 0xFF, 0x2D, 0x01, 0x04, /**/
             0x83, 0x08, 0x10, 0x00, 0x20, 0x00, 0xDB, 0x96, 0x03, 0xF7, OFF);
    /* And with no branch there, there is none to be certain of. */
    etm(0u);
    poke(DWT_COMP0, CODE + 2u);
    poke(DWT_FUNCTION0, 8u);
    poke(TRCRSCTLR2, (1u << 16) | (1u << 20) | 1u);
    poke(TRCVICTLR, 0x202u);
    etm_run(k_none, 4u, 4u);
    ETM_SAID("on again, for nothing", START, 0xF7, 0x2D, 0x01, 0x04, /**/
             0x83, 0x02, 0x10, 0x00, 0x20, 0x00, 0x00, 0x03);
    /* A condition of 15 is no other than 14. */
    etm(0u);
    etm_run(k_never, 2u, 2u);
    ETM_SAID("never", START, 0xF7, OFF);
    /* A synchronization empties it too: the same loop, short of one and past it. */
    for (uint32_t past = 0u; past < 2u; past++) {
        const uint32_t turns = past != 0u ? 25000u : 1000u;

        etm(0x1000u);
        g_cpu.r[0] = turns;
        etm_run(k_long_way, 8u, 2u * turns + 4u);
        CHECK_EQ(g_cpu.r[ARMV7M_PC], CODE + 8u);
        CHECK_EQ(g_pin.n > 1024u, past != 0u);
        /* To CODE + 6, a short address or none. */
        CHECK_EQ(g_pin.b[g_pin.n - 6u] == 0x96u, past != 0u);
        CHECK_EQ(g_pin.b[g_pin.n - 5u] == 0x03u, past != 0u);
        g_pin.n = 0u;
    }
    etm(0x1000u);
    poke(TRCRSCTLR2, 0u);
    etm_run(k_off, 7u, 5u);
    ETM_SAID("with none between", START, 0xFF, OFF);
    /* The same call without the branch before it: it is the first. */
    etm(0x1000u);
    etm_run(k_off + 1u, 6u, 4u);
    ETM_SAID("called first", START, 0xDB, 0x96, 0x02, OFF);

    etm(0x1000u);
    poke(RAM_BASE + 4u * 11u, CODE + 11u);
    g_cpu.r[0] = CODE + 7u;
    etm_run(k_svc, 6u, 5u);
    ETM_SAID("in a handler", START, 0xDB, 0x06, 0x17, 0x96, 0x05, /* from CODE + 10 */
             0x90, 0x81, 0x03, 0xF7, 0x96, 0x03, OFF);
}

/* Exceptions, with the time at once; one behind another that is an interrupt; and one
 * that is the last there is. */
static void test_etm_exceptions(void)
{
    static const uint16_t k_code[] = {
        0xDF00, /* svc #0       */
        NOP,    /*              */
        NOP,    /*              */
        0x4770, /* handler: bx lr */
    };

    etm(0x800u);
    poke(RAM_BASE + 4u * 11u, CODE + 7u);
    etm_run(k_code, 4u, 3u);
    ETM_SAID("an exception", START, 0x06, 0x17, 0x96, 0x01, /* back to CODE + 2 */
             0x96, 0x03, 0x81, 0x03, 0x02, 0x00,            /* the handler      */
             0xF7, 0x07, 0x02, 0x00, 0x91, 0x81, 0x00, OFF);
    etm(0u);
    poke(RAM_BASE + 4u * 11u, CODE + 7u);
    etm_run(k_code, 4u, 1u);
    ETM_SAID("the last", START, 0x06, 0x17, 0x96, 0x01, OFF);

    etm(0u);
    poke(RAM_BASE + 4u * 11u, CODE + 7u);
    poke(RAM_BASE + 4u * 40u, CODE + 3u);
    code(k_code, 4u);
    poke(TRCPRGCTLR, 1u);
    run(1u, 1u);
    g_cpu.enabled[0] = 1u << 24;
    armv7m_set_pending(&g_cpu, 40u, true);
    etm_run(k_code, 4u, 2u);
    ETM_SAID("an interrupt behind", START, 0x06, 0x17, 0x96, 0x01, /**/
             0x96, 0x03, 0x81, 0x03, 0xF7, 0x07,                   /* and back, but no */
             0x06, 0xF0, 0x10, 0x83, 0x7F, 0xFF, 0xFF, 0xFF, 0x00, /**/
             0x92, 0x81, 0x03, OFF);
}

/* The FPU's state saved late, in a handler, which this ETM calls an exception: said where
 * the handler is traced, and nothing at all where nothing is. */
static void test_etm_lazy(void)
{
    static const uint16_t k_code[] = {
        0xDF00,         /* svc #0                    */
        NOP,            /*                           */
        0xEE30, 0x0A00, /* handler: vadd.f32 s0, s0, s0 */
        NOP,
    };

    for (uint32_t traced = 0u; traced < 2u; traced++) {
        uint32_t late = 0u;

        etm(0u);
        poke(TRCVICTLR, traced != 0u ? 0x201u : 0x001u);
        g_cpu.cpacr = 0xFu << 20;
        g_cpu.control |= ARMV7M_CONTROL_FPCA;
        g_cpu.fpccr = 3u << 30; /* the frame has its place, and is filled later */
        poke(RAM_BASE + 4u * 11u, CODE + 5u);
        etm_run(k_code, 5u, 3u);
        CHECK_EQ(g_cpu.r[ARMV7M_PC], CODE + 10u);
        for (uint32_t i = 0u; i + 1u < g_pin.n; i++) {
            late += g_pin.b[i] == 0x06u && g_pin.b[i + 1u] == 0x72u;
        }
        CHECK_EQ(late, traced);
        CHECK(traced != 0u || g_pin.n == 0u);
        g_pin.n = 0u;
    }
}

/* A program's own hand, a debugger's, and a reset. */
static void test_etm_registers(void)
{
    fresh();
    CHECK_EQ(peek(TRCLSR), 0u);
    poke(TRCCLAIMSET, 0xFFFFFFFFu);
    CHECK_EQ(peek(TRCCLAIMSET), 15u);
    CHECK_EQ(peek(TRCCLAIMCLR), 15u);
    poke(TRCCLAIMCLR, 5u);
    CHECK_EQ(peek(TRCCLAIMCLR), 10u);
    poke(TRCCLAIMSET, 1u);
    CHECK_EQ(peek(TRCCLAIMCLR), 11u);
    poke(TRCTRACEIDR, 0x7Fu);
    CHECK_EQ(emu_bus_write(&g_bus, TRCTRACEIDR + 1u, 1u, 0x12u), EMU_FAULT_NONE);
    CHECK_EQ(peek(TRCTRACEIDR), 0u); /* a word written, the rest of it 0 */
    poke(TRCTRACEIDR, 0x7Fu);
    for (uint32_t i = 0u; i < 4u; i++) { /* TRCIDR1 */
        uint32_t v = 0u;

        CHECK_EQ(emu_bus_read(&g_bus, 0xE00411E4u + i, 1u, &v), EMU_FAULT_NONE);
        CHECK_EQ(v, (0x4100F400u >> (8u * i)) & 0xFFu);
    }
    CHECK_EQ(peek(TRCPRGCTLR), 0u);
    poke(TRCPRGCTLR, 1u);
    CHECK_EQ(peek(TRCPRGCTLR), 1u);
    CHECK_EQ(peek(0xE004100Cu), 0u);
    poke(TRCTRACEIDR, 1u); /* not now */
    CHECK_EQ(peek(TRCTRACEIDR), 0x7Fu);
    poke(TRCPRGCTLR, 2u);
    CHECK_EQ(peek(TRCPRGCTLR), 0u);
    CHECK_EQ(peek(0xE004100Cu), 3u);
    poke(TRCPRGCTLR, 1u);
    armv7m_tu_enable(&g_cpu, true); /* as it was */
    CHECK_EQ(peek(TRCPRGCTLR), 1u);
    armv7m_tu_enable(&g_cpu, false); /* TRCENA is its clock */
    armv7m_tu_enable(&g_cpu, true);
    CHECK_EQ(peek(TRCPRGCTLR), 0u);
    CHECK_EQ(peek(TRCTRACEIDR), 0x7Fu);

    poke(TRCLAR, 0xC5ACCE55u);
    armv7m_reset_state(&g_cpu);
    g_cpu.bus = &g_bus;
    armv7m_tu_enable(&g_cpu, true);
    CHECK_EQ(peek(TRCTRACEIDR), 0u);
    CHECK_EQ(peek(TRCCLAIMCLR), 0u);
    CHECK_EQ(peek(TRCCONFIGR), 1u);
    /* And locked, whatever it was: ldr r2, [r3]. */
    static const uint16_t k_locked[] = {0x681A};

    code(k_locked, 1u);
    g_cpu.r[3] = TRCLSR;
    g_cpu.r[ARMV7M_PC] = CODE;
    g_cpu.xpsr |= ARMV7M_T;
    run(1u, 1u);
    CHECK_EQ(g_cpu.r[2], 3u);

    /* str r0, [r1]; ldr r2, [r3]; twice, and the lock between. */
    static const uint16_t k_code[] = {0x6008, 0x680A, 0x681B, 0x6025,
                                      0x6008, 0x680A, 0x6823};

    fresh();
    poke(TRCLAR, 0u);
    code(k_code, 7u);
    g_cpu.r[0] = 0x33u;
    g_cpu.r[1] = TRCTRACEIDR;
    g_cpu.r[3] = TRCLSR;
    g_cpu.r[4] = TRCLAR;
    g_cpu.r[5] = 0xC5ACCE55u;
    run(3u, 3u);
    CHECK_EQ(g_cpu.r[2], 0u);
    CHECK_EQ(g_cpu.r[3], 3u); /* there is a lock, and it is on */
    run(3u, 3u);
    CHECK_EQ(g_cpu.r[2], 0x33u);
    g_cpu.r[4] = TRCLSR;
    run(1u, 1u);
    CHECK_EQ(g_cpu.r[3], 1u);
}

static uint32_t g_touched;

static emu_fault_t touch(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    (void)ctx;
    (void)off;
    (void)size;
    g_touched++;
    *out = 0xBF00BF00u;
    return EMU_FAULT_NONE;
}

static emu_fault_t touched(void *ctx, uint32_t off, uint32_t size, uint32_t v)
{
    (void)ctx;
    (void)off;
    (void)size;
    (void)v;
    g_touched++;
    return EMU_FAULT_NONE;
}

/* To know what is run next it is read, and where nothing can be run it is not: that
 * would be a device's register, which a read may change. */
static void test_etm_reads_no_device(void)
{
    static const struct emu_dev_ops k_ops = {.read = touch, .write = touched};
    static const uint32_t k_at[] = {0x40000000u, 0x5FFFFFFCu, 0xA0000000u, 0xDFFFFFFCu};

    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t did = 0u;

        etm(0u);
        poke(RAM_BASE + 4u * 3u, CODE + 1u);
        CHECK(emu_bus_add_mmio(&g_bus, "device", k_at[i] & ~0xFFFu, 0x1000u, &k_ops,
                               NULL));
        poke(TRCPRGCTLR, 1u);
        g_cpu.r[ARMV7M_PC] = k_at[i];
        g_touched = 0u;
        (void)armv7m_run(&g_cpu, 3u, &did);
        CHECK_EQ(g_touched, 0u);
        CHECK((g_cpu.cfsr & 1u) != 0u); /* IACCVIOL */
    }
}

/* The parallel port: its own listener, always formatted, and marks between frames. */
static void test_parallel(void)
{
    static const uint8_t k_mark[] = {0xFF, 0xFF, 0xFF, 0x7F, 0x03, 0x01};

    formatted(1u);
    g_pin.n = 0u;
    armv7m_tu_set_swo(&g_cpu, true, pin, NULL);
    CHECK_EQ(peek(TPIU_SPPR), 0u);
    poke(TPIU_FFCR, 0x100u); /* which it does not ask */
    for (uint32_t i = 0u; i < 100u; i++) {
        letter(i);
    }
    CHECK(g_pin.n > 200u && memcmp(g_pin.b, k_mark, sizeof(k_mark)) == 0);
    halt();
    read_frames();
    CHECK_EQ(g_read.marks, 1u);
    CHECK_EQ(g_read.n, 200u);
    for (uint32_t i = 0u; i < 200u; i++) {
        CHECK_EQ(g_read.b[i], (i & 1u) != 0u ? i / 2u : 1u);
    }

    /* The DWT's synchronization ends the frame, and marks the next. */
    formatted(1u);
    armv7m_tu_set_swo(&g_cpu, true, pin, NULL);
    poke(ITM_TCR, 1u | 4u | (1u << 16));
    poke(DWT, 1u | (1u << 10));
    letter(0x41u);
    poke(DWT_CYCCNT, (1u << 24) - 5u);
    run(10u, 10u);
    CHECK_EQ(g_pin.n, 4u + 16u);
    letter(0x42u);
    halt();
    CHECK_EQ(g_pin.n, 2u * 20u);
    CHECK(memcmp(&g_pin.b[20], k_mark, sizeof(k_mark)) == 0);
    read_frames();
    CHECK_EQ(g_read.n, 10u); /* two letters', and six of the ITM's own */

    /* The other pin has another listener, and it had the other's. */
    formatted(1u);
    armv7m_tu_set_swo(&g_cpu, true, pin, NULL);
    letter(0x41u);
    poke(TPIU_SPPR, 1u);
    CHECK_EQ(g_pin.n, 20u);
    for (uint32_t i = 0u; i < 100u; i++) {
        letter(i);
    }
    CHECK_EQ(g_pin.n, 20u);
    poke(TPIU_SPPR, 0u); /* a mark again: who knows what was between */
    letter(0x42u);
    poke(TPIU_SPPR, 0u);
    CHECK_EQ(g_pin.n, 24u);
    halt();
    read_frames();
    CHECK_EQ(g_read.marks, 2u);
    CHECK_EQ(g_read.n, 4u);
    armv7m_reset_state(&g_cpu);
    CHECK_EQ(peek(TPIU_SPPR), 0u);
}

void test_armv7m_tu(void)
{
    test_frames();
    test_held();
    test_etm_atoms();
    test_etm_counts();
    test_etm_times();
    test_etm_events();
    test_etm_pairs();
    test_etm_results();
    test_etm_kinds();
    test_etm_addresses();
    test_etm_sync();
    test_etm_ends();
#if EMU_HAVE_JIT
    test_etm_in_blocks();
    test_etm_left_in_it();
    test_etm_when_aside();
    test_exceptions_in_blocks();
    test_etm_beside();
    test_etm_interrupted();
#endif
    test_etm_returns();
    test_etm_exceptions();
    test_etm_lazy();
    test_etm_registers();
    test_etm_reads_no_device();
    test_parallel();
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
    test_system_reset();
    armv7m_tu_set_swo(&g_cpu, false, NULL, NULL);
}
#else
void test_armv7m_tu(void)
{
}
#endif
