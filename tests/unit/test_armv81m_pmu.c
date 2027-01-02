/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_armv81m_pmu.c - a Cortex-M55's performance counters by both backends, and
 * the registers it has of its own.
 *
 * What each event counts was asked of an STM32N6 and ctest replays the answers
 * (tests/armv7m-diff/pmu.c, tz_v81.c). This is what those cannot ask: that counting
 * instructions leaves the program translated and that looking at them gives the same
 * numbers, where a counter stops, what a reset leaves, and the registers that a
 * board's own memory hangs from.
 */
#include "tests.h"

#include "armv7m/armv7m_backend.h"
#include "armv7m/armv7m_cpu.h"
#include "armv7m/armv7m_tu.h"
#include "emu/emu_bus.h"
#include "emu/emu_jit.h"

#include "../../src/frontend/armv7m/armv81m_pmu.h"
#include "../../src/frontend/armv7m/armv8m_tz.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#if ARMV81M_PMU

#define RAM_BASE 0x20000000u
#define RAM_SIZE 0x10000u
#define CODE (RAM_BASE + 0x1000u)
#define HANDLER_AT (RAM_BASE + 0x0800u)
#define DATA (RAM_BASE + 0x4000u)

#define EVCNTR(n) (0xE0003000u + 4u * (n))
#define CCNTR 0xE000307Cu
#define EVTYPER(n) (0xE0003400u + 4u * (n))
#define CNTENSET 0xE0003C00u
#define CNTENCLR 0xE0003C20u
#define OVSCLR 0xE0003C80u
#define SWINC 0xE0003CA0u
#define OVSSET 0xE0003CC0u
#define CTRL 0xE0003E04u
#define CTRL_E 1u
#define CTRL_FZO (1u << 9)
#define CYCLES (1u << 31)

#define SCS(r) (0xE000E000u + (r))
#define CPPWR SCS(0x00Cu)
#define RFSR SCS(0xF04u)
#define OWN(r) (0xE001E000u + (r))
#define ERRADDR0 0xE0005018u

#define WORDS(a) (sizeof(a) / sizeof((a)[0]))

static uint8_t g_ram[RAM_SIZE];
static armv7m_cpu_t g_cpu;
static emu_bus_t g_bus;
static uint64_t g_began;
#if EMU_HAVE_JIT
static uint32_t g_entered;
#endif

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

static void put(uint32_t at, const uint16_t *hw, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        CHECK_EQ(emu_bus_write(&g_bus, at + 2u * i, 2u, hw[i]), EMU_FAULT_NONE);
    }
}

static void fresh(const uint16_t *hw, uint32_t n, bool tz)
{
    static const uint16_t k_handler[] = {0x3601, 0x4770}; /* adds r6, #1; bx lr */
    armv7m_cpu_t *const c = &g_cpu;
    const struct emu_dev_ops *scs = &armv7m_scs_ops;

    memset(g_ram, 0, sizeof(g_ram));
    memset(c, 0, sizeof(*c));
    emu_bus_init(&g_bus);
    c->bus = &g_bus;
    c->v8 = true;
    c->v81 = true;
#if ARMV8M_TZ_ANY
    c->tz = tz;
    if (tz) {
        scs = &armv8m_tz_scs_ops;
    }
#else
    (void)tz;
#endif
    CHECK(emu_bus_add_ram(&g_bus, "ram", RAM_BASE, g_ram, RAM_SIZE));
    CHECK(emu_bus_add_mmio(&g_bus, "tu", ARMV7M_TU_BASE, ARMV81M_PAGES, &armv7m_tu_ops,
                           c));
    CHECK(emu_bus_add_mmio(&g_bus, "m55", ARMV81M_OWN_BASE, ARMV81M_OWN_SIZE,
                           &armv81m_own_ops, c));
    CHECK(emu_bus_add_mmio(&g_bus, "scs", ARMV7M_SCS_BASE, ARMV7M_SCS_SIZE, scs, c));
    armv7m_reset_state(c);
    c->state = EMU_STATE_RUNNING;
    c->vtor = RAM_BASE;
    c->cpacr = 0x00F00000u;
    c->r[ARMV7M_SP] = RAM_BASE + 0xF000u;
    c->r[ARMV7M_PC] = CODE;
    c->r[1] = DATA;
    c->access_priv = true;
    put(CODE, hw, n);
    put(HANDLER_AT, k_handler, WORDS(k_handler));
    poke(RAM_BASE + 4u * ARMV7M_EXC_PENDSV, HANDLER_AT | 1u);
    armv7m_tu_reset(c);
    armv7m_tu_enable(c, true);
    g_began = c->retired;
}

static void event(uint32_t n, uint32_t type, uint32_t from)
{
    poke(EVTYPER(n), type);
    poke(EVCNTR(n), from);
    poke(CNTENSET, 1u << n);
}

/* The program to its BKPT: instructions, in slices of `stride` after a few short. */
static uint32_t go(bool jit, uint32_t stride)
{
    const emu_backend_t *by = &armv7m_backend_interp;
    const emu_backend_t *const was = armv7m_backend;
    emu_cpu_t *const cpu = (emu_cpu_t *)(void *)&g_cpu;

#if EMU_HAVE_JIT
    emu_jit_stats_t before;
    emu_jit_stats_t after;

    if (jit) {
        by = &armv7m_backend_jit;
        CHECK(by->init(cpu));
        by->reset(cpu);
    }
    emu_jit_get_stats(&before);
#else
    (void)jit;
#endif
    armv7m_backend = by;
    for (uint32_t i = 0u; i < 400000u && g_cpu.state == EMU_STATE_RUNNING; i++) {
        uint32_t did = 0u;

        (void)by->run(cpu, i < 4u ? 3u : stride, &did);
        armv7m_tu_slice(&g_cpu);
    }
#if EMU_HAVE_JIT
    emu_jit_get_stats(&after);
    g_entered = after.block_entries - before.block_entries;
#endif
    armv7m_backend = was;
    CHECK_EQ(g_cpu.state, EMU_STATE_HALTED);
    return (uint32_t)(g_cpu.retired - g_began);
}

/* Nine instructions a turn, among them a load, a store, a call and its return, an
 * unaligned load and the branch back; and one at each end. */
static const uint16_t k_loop[] = {
    0xF242, 0x7510, /*    movw r5, #10000   */
    0x680A,         /* 1: ldr  r2, [r1]     */
    0x3201,         /*    adds r2, #1       */
    0x600A,         /*    str  r2, [r1]     */
    0xF000, 0xF805, /*    bl   2f           */
    0xF8D1, 0x3001, /*    ldr  r3, [r1, #1] */
    0x3D01,         /*    subs r5, #1       */
    0xD1F6,         /*    bne  1b           */
    0xBE00,         /*    bkpt              */
    0xBF00,         /* 2: nop               */
    0x4770,         /*    bx   lr           */
};
#define TURNS 10000u
#define TOLD (2u + 9u * TURNS)

/* Counted by the number, by either backend and at any slice, into a second counter
 * where the first wraps; and the program is translated as it would be. */
static void test_by_the_number(void)
{
    static const uint32_t k_strides[] = {1u, 7u, 1000u, 100000u};

    for (uint32_t i = 0u; i < 2u * WORDS(k_strides); i++) {
        const bool jit = (i & 1u) != 0u;

        fresh(k_loop, WORDS(k_loop), false);
        event(0u, 0x008u, 0u); /* INST_RETIRED */
        event(1u, 0x01Eu, 5u); /* CHAIN */
        event(2u, 0x011u, 1u); /* CPU_CYCLES */
        event(4u, 0x01Eu, 9u); /* behind nothing that wraps into it */
        poke(CCNTR, 0xFFFFFFF0u);
        poke(CNTENSET, CYCLES);
        poke(CTRL, CTRL_E);
        const uint32_t n = go(jit, k_strides[i >> 1]);

        CHECK_EQ(n, TOLD);
        CHECK_EQ(peek(EVCNTR(0)), n & 0xFFFFu);
        CHECK_EQ(peek(EVCNTR(1)), 5u + (n >> 16));
        CHECK_EQ(peek(EVCNTR(2)), (n + 1u) & 0xFFFFu);
        CHECK_EQ(peek(EVCNTR(4)), 9u);
        CHECK_EQ(peek(CCNTR), n - 16u);
        CHECK_EQ(peek(OVSSET), CYCLES | 5u);
#if EMU_HAVE_JIT
        if (jit && k_strides[i >> 1] >= 1000u) {
            CHECK(g_entered > 100u);
        }
#endif
    }
}

/* Looked at one by one, and by the interpreter while they are: the same numbers from
 * both, which are the program's own. */
static void test_looked_for(void)
{
    static const struct {
        uint16_t type;
        uint32_t want;
    } k_each[] = {
        {0x006u, 2u * TURNS},      /* LD_RETIRED */
        {0x007u, TURNS},           /* ST_RETIRED */
        {0x00Cu, 3u * TURNS - 1u}, /* PC_WRITE_RETIRED */
        {0x00Du, 2u * TURNS},      /* BR_IMMED_RETIRED */
        {0x00Eu, TURNS},           /* BR_RETURN_RETIRED */
        {0x00Fu, TURNS},           /* UNALIGNED_LDST_RETIRED */
        {0x021u, 3u * TURNS},      /* BR_RETIRED */
        {0x008u, TOLD},
    };

    for (uint32_t jit = 0u; jit < 2u; jit++) {
        fresh(k_loop, WORDS(k_loop), false);
        for (uint32_t i = 0u; i < WORDS(k_each); i++) {
            event(i, k_each[i].type, 0u);
        }
        poke(CTRL, CTRL_E);
        CHECK_EQ(go(jit != 0u, 1000u), TOLD);
        for (uint32_t i = 0u; i < WORDS(k_each); i++) {
            CHECK_EQ(peek(EVCNTR(i)), k_each[i].want & 0xFFFFu);
        }
        CHECK_EQ(peek(OVSSET), 1u << 7); /* and only the instructions wrapped */
#if EMU_HAVE_JIT
        CHECK(jit == 0u || g_entered == 0u);
#endif
    }

    /* None of it once they are off, and the program is translated again. */
    for (uint32_t how = 0u; how < 4u; how++) {
        fresh(k_loop, WORDS(k_loop), false);
        event(0u, 0x006u, 0u);
        poke(CTRL, how == 0u ? 0u : CTRL_E | (how == 3u ? CTRL_FZO : 0u));
        if (how == 1u) {
            poke(CNTENCLR, 1u);
        } else if (how == 2u) {
            armv7m_tu_enable(&g_cpu, false);
        } else if (how == 3u) {
            poke(OVSSET, 0x80u); /* another's, which stops them all */
        }
        (void)go(true, 1000u);
        CHECK_EQ(peek(EVCNTR(0)), 0u);
#if EMU_HAVE_JIT
        CHECK(g_entered > 100u);
#endif
    }
}

/* PMU_CTRL.FZO: where the first counter wraps the others stop, whatever the slice, and
 * the cycles' own does not. */
static void test_frozen(void)
{
    for (uint32_t i = 0u; i < 4u; i++) {
        fresh(k_loop, WORDS(k_loop), false);
        event(0u, 0x008u, 0xFFF0u);
        event(1u, 0x008u, 0u);
        event(3u, 0x011u, 100u);
        poke(CNTENSET, CYCLES);
        poke(CCNTR, 0xFFFFFFFEu);
        poke(CTRL, CTRL_E | CTRL_FZO);
        const uint32_t n = go((i & 1u) != 0u, i < 2u ? 1u : 100000u);

        CHECK_EQ(peek(EVCNTR(0)), 0u);
        CHECK_EQ(peek(EVCNTR(1)), 16u);
        CHECK_EQ(peek(EVCNTR(3)), 116u);
        CHECK_EQ(peek(CCNTR), n - 2u);
        CHECK_EQ(peek(OVSSET), CYCLES | 1u);
        poke(OVSCLR, 1u); /* and they go on, by software here */
        poke(EVTYPER(0), 0u);
        poke(SWINC, 1u);
        CHECK_EQ(peek(EVCNTR(0)), 1u);
    }
}

/* Told at once that so many went by: no more of them than it takes the first of two to
 * wrap, and the rest not at all. One counter alone is enough to be told for. */
static void test_told(void)
{
    static const uint16_t hw[] = {0xBE00};

    for (uint32_t n = 0u; n < 8u; n++) {
        fresh(hw, WORDS(hw), false);
        event(n, 0x008u, 0xFFFEu);
        event((n + 3u) & 7u, 0x011u, 0xFFF0u);
        event((n + 5u) & 7u, 0x006u, 0u);
        poke(CTRL, CTRL_E | CTRL_FZO);
        CHECK(armv81m_pmu_times());
        armv81m_pmu_went(1u, false);
        CHECK_EQ(peek(EVCNTR(n)), 0xFFFFu);
        CHECK(armv81m_pmu_watches(true));
        armv81m_pmu_went(100u, false);
        CHECK_EQ(peek(EVCNTR(n)), 0u);
        CHECK_EQ(peek(EVCNTR((n + 3u) & 7u)), 0xFFF2u);
        CHECK_EQ(peek(EVCNTR((n + 5u) & 7u)), 0u);
        CHECK_EQ(peek(OVSSET), 1u << n);
        CHECK(!armv81m_pmu_times());
        CHECK(!armv81m_pmu_watches(true));

        poke(OVSCLR, 1u << n); /* and another time, with nothing to stop it */
        poke(CTRL, CTRL_E);
        armv81m_pmu_went(0x10005u, false);
        CHECK_EQ(peek(EVCNTR(n)), 5u);
        CHECK_EQ(peek(EVCNTR((n + 3u) & 7u)), 0xFFF7u);
        poke(CNTENCLR, 1u << n | 1u << ((n + 3u) & 7u));
        CHECK(!armv81m_pmu_times());
        CHECK(armv81m_pmu_watches(true));
        CHECK(!armv81m_pmu_watches(false));
        poke(CNTENCLR, 0xFFu);
        CHECK(!armv81m_pmu_watches(true));
    }
}

static uint32_t g_read;

static emu_fault_t noticed(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    (void)ctx;
    (void)off;
    (void)size;
    g_read++;
    *out = 0x6809u; /* ldr r1, [r1] */
    return EMU_FAULT_NONE;
}

/* What is about to be made is read where there may be code, and a device that is
 * jumped to is not asked for it. */
static void test_not_a_device(void)
{
    static const uint16_t hw[] = {0xBE00};
    static const struct emu_dev_ops ops = {.read = noticed};
    static const struct {
        uint32_t at;
        uint32_t reads;
    } k_at[] = {{0x1FFFF000u, 1u}, {0x40000000u, 0u}, {0x5FFFF000u, 0u},
                {0x60000000u, 1u}, {0x9FFFF000u, 1u}, {0xA0000000u, 0u},
                {0xC0000000u, 0u}};

    for (uint32_t i = 0u; i < WORDS(k_at); i++) {
        fresh(hw, WORDS(hw), false);
        CHECK(emu_bus_add_mmio(&g_bus, "dev", k_at[i].at, 0x1000u, &ops, NULL));
        event(0u, 0x006u, 0u);
        poke(CTRL, CTRL_E);
        g_read = 0u;
        armv81m_pmu_next(&g_cpu, k_at[i].at);
        CHECK_EQ(g_read, k_at[i].reads);
        armv81m_pmu_made(&g_cpu);
        CHECK_EQ(peek(EVCNTR(0)), k_at[i].reads);
    }
}

/* An exception raised forty times: each entry and each return once, by both, and the
 * handler's instructions beside the program's. */
static void test_exceptions(void)
{
    static const uint16_t hw[] = {
        0xF04F, 0x20E0, /*    mov.w r0, #0xE000E000   */
        0xF04F, 0x5480, /*    mov.w r4, #0x10000000   */
        0x2528,         /*    movs  r5, #40           */
        0xF8C0, 0x4D04, /* 1: str.w r4, [r0, #0xD04]  */
        0xF3BF, 0x8F4F, /*    dsb                     */
        0x3D01,         /*    subs  r5, #1            */
        0xD1F9,         /*    bne   1b                */
        0xBE00,         /*    bkpt                    */
    };
    static const struct {
        uint16_t type;
        uint32_t want;
    } k_each[] = {
        {0x009u, 40u}, /* EXC_TAKEN */
        {0x00Au, 40u}, /* EXC_RETURN */
        {0x007u, 40u},
        {0x021u, 80u}, /* the loop's branch and the handler's */
        {0x00Eu, 40u},
        {0x00Cu, 79u},
        {0x008u, 4u + 4u * 40u + 2u * 40u},
    };

    for (uint32_t i = 0u; i < 4u; i++) {
        fresh(hw, WORDS(hw), false);
        for (uint32_t k = 0u; k < WORDS(k_each); k++) {
            event(k, k_each[k].type, 0u);
        }
        poke(CTRL, CTRL_E);
        CHECK_EQ(go((i & 1u) != 0u, i < 2u ? 1u : 1000u), k_each[6].want);
        CHECK_EQ(g_cpu.r[6], 40u);
        for (uint32_t k = 0u; k < WORDS(k_each); k++) {
            CHECK_EQ(peek(EVCNTR(k)), k_each[k].want);
        }
    }
}

/* ---- the registers ---- */

static void written(uint32_t at, uint32_t reset, uint32_t ones, uint32_t zeros)
{
    CHECK_EQ(peek(at), reset);
    poke(at, 0xFFFFFFFFu);
    CHECK_EQ(peek(at), ones);
    poke(at, 0u);
    CHECK_EQ(peek(at), zeros);
}

/* The M55's own page, in a core of one state: the two that hold an STM32N6's memories
 * were only read there. What the Secure state alone has is 0. */
static void test_own_page(void)
{
    static const uint16_t hw[] = {0xBE00};
    static const uint16_t k_zero[] = {0x008u, 0x01Cu, 0x100u, 0x114u, 0x128u, 0x210u,
                                      0x400u, 0x500u, 0x504u, 0x61Cu, 0x704u, 0xFFCu};
    uint32_t v = 0u;

    fresh(hw, WORDS(hw), false);
    written(OWN(0x000u), 0x0001300Au, 0x0001301Eu, 0x00000002u); /* MSCR */
    written(OWN(0x004u), 0x00000165u, 0x000003FFu, 0u);          /* PFCR */
    written(OWN(0x010u), 0x00000039u, 0x00000039u, 0x00000038u); /* ITCMCR */
    written(OWN(0x014u), 0x00000041u, 0x00000041u, 0x00000040u); /* DTCMCR */
    written(OWN(0x018u), 7u, 7u, 7u);                            /* PAHBCR */
    written(OWN(0x300u), 0x333u, 0x333u, 0u);
    written(OWN(0x304u), 3u, 3u, 0u);
    written(OWN(0x480u), 2u, 2u, 2u);
    written(OWN(0x700u), 0u, 0x7Fu, 0u);
    for (uint32_t i = 0u; i < WORDS(k_zero); i++) {
        written(OWN(k_zero[i]), 0u, 0u, 0u);
    }
    CHECK_EQ(emu_bus_read(&g_bus, OWN(0x005u), 1u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0u);
    poke(OWN(0x004u), 0x0365u);
    CHECK_EQ(emu_bus_read(&g_bus, OWN(0x005u), 1u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 3u);
    CHECK_EQ(emu_bus_read(&g_bus, OWN(0x004u), 2u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x365u);
    CHECK_EQ(emu_bus_write(&g_bus, OWN(0x005u), 1u, 1u), EMU_FAULT_NONE);
    CHECK_EQ(peek(OWN(0x004u)), 0x100u);

    /* Of a byte or a halfword, no more than that, each way. */
    poke(OWN(0x004u), 0x0365u);
    CHECK_EQ(emu_bus_read(&g_bus, OWN(0x004u), 1u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 0x65u);
    CHECK_EQ(emu_bus_write(&g_bus, OWN(0x004u), 1u, 0x3FFu), EMU_FAULT_NONE);
    CHECK_EQ(peek(OWN(0x004u)), 0xFFu);
    CHECK_EQ(emu_bus_write(&g_bus, OWN(0x000u), 2u, 0xFFFFFFFFu), EMU_FAULT_NONE);
    CHECK_EQ(peek(OWN(0x000u)), 0x0000301Eu);

    /* Nor is any of it a program's without privilege. */
    static const uint32_t k_at[] = {OWN(0u), EVCNTR(0), ERRADDR0, 0xE0004000u};

    g_cpu.access_priv = false;
    for (uint32_t i = 0u; i < WORDS(k_at); i++) {
        CHECK_EQ(emu_bus_read(&g_bus, k_at[i], 4u, &v), EMU_FAULT_LOAD);
        CHECK_EQ(emu_bus_write(&g_bus, k_at[i], 4u, 1u), EMU_FAULT_STORE);
    }
    g_cpu.access_priv = true;
    /* A page with nothing in it, and the one with the breakpoints. */
    written(0xE0004000u, 0u, 0u, 0u);
    CHECK_EQ(peek(0xE0002000u), 0x10000080u);
}

/* Behind the last counter and the last of their events there is nothing, nor is there
 * in the error's record but its address. */
static void test_nothing_behind(void)
{
    static const uint16_t hw[] = {0xBE00};

    fresh(hw, WORDS(hw), false);
    for (uint32_t i = 0u; i < 8u; i++) {
        event(i, 0x111u * (i + 1u), 0x1111u * (i + 1u));
    }
    written(EVCNTR(8), 0u, 0u, 0u);
    written(EVCNTR(9), 0u, 0u, 0u);
    written(EVTYPER(8), 0u, 0u, 0u);
    written(EVTYPER(9), 0u, 0u, 0u);
    for (uint32_t i = 0u; i < 8u; i++) {
        CHECK_EQ(peek(EVCNTR(i)), 0x1111u * (i + 1u));
        CHECK_EQ(peek(EVTYPER(i)), 0x111u * (i + 1u));
    }
    poke(ERRADDR0, 0x24000100u);
    poke(ERRADDR0 - 8u, 0xFFFFFFFFu);
    poke(ERRADDR0 + 8u, 0xFFFFFFFFu);
    CHECK_EQ(peek(ERRADDR0), 0x24000100u);
}

/* Coprocessor 11's bits of CPPWR are 10's: written alone they do nothing. */
static void test_scs(void)
{
    static const uint16_t hw[] = {0xBE00};

    fresh(hw, WORDS(hw), false);
    written(SCS(0x008u), 0u, 0x0803DCFCu, 0u); /* ACTLR */
    written(RFSR, 0u, 0x7FFF0003u, 0u);
    written(CPPWR, 0u, 0x00500000u, 0u);
    poke(CPPWR, 0x00400000u);
    CHECK_EQ(peek(CPPWR), 0u);
    poke(CPPWR, 0x00100000u);
    CHECK_EQ(peek(CPPWR), 0x00500000u);
}

/* The counters go through a reset that the program asked for, as the DWT does, and
 * the error's address; the memories' and the power's registers begin again. */
static void test_reset_again(void)
{
    static const uint16_t hw[] = {0xBE00};
    const emu_boot_info_t info = {.ram_base = RAM_BASE, .ram_size = RAM_SIZE};
    emu_cpu_t *const cpu = (emu_cpu_t *)(void *)&g_cpu;
    const emu_cpu_ops_t *const ops = emu_frontend_find("armv81m");

    for (uint32_t asked = 0u; asked < 2u; asked++) {
        fresh(hw, WORDS(hw), false);
        g_ram[4] = (uint8_t)((CODE + 1u) & 0xFFu);
        g_ram[5] = (uint8_t)((CODE >> 8) & 0xFFu);
        g_ram[7] = (uint8_t)(CODE >> 24);
        event(3u, 0x006u, 0x1234u);
        poke(ERRADDR0, 0x5678u);
        poke(RFSR, 3u);
        poke(CPPWR, 0x00500000u);
        poke(OWN(0x000u), 0u);
        poke(OWN(0x004u), 0u);
        poke(OWN(0x300u), 0u);
        if (asked != 0u) {
            CHECK_EQ(armv7m_scs_ops.write(&g_cpu, 0xD0Cu, 4u, 0x05FA0004u),
                     EMU_FAULT_NONE);
        }
        ops->reset(cpu, RAM_BASE);
        ops->boot(cpu, &info);
        g_cpu.access_priv = true;
        CHECK_EQ(peek(EVCNTR(3)), asked != 0u ? 0x1234u : 0u);
        CHECK_EQ(peek(EVTYPER(3)), asked != 0u ? 6u : 0u);
        CHECK_EQ(peek(CNTENSET), asked != 0u ? 8u : 0u);
        CHECK_EQ(peek(ERRADDR0), asked != 0u ? 0x5678u : 0u);
        CHECK_EQ(peek(RFSR), asked != 0u ? 3u : 0u);
        CHECK_EQ(peek(CPPWR), 0u);
        CHECK_EQ(peek(OWN(0x000u)), 0x0001300Au);
        CHECK_EQ(peek(OWN(0x004u)), 0x165u);
        CHECK_EQ(peek(OWN(0x300u)), 0x333u);
    }
}

#if ARMV8M_TZ_ANY
/* From the Secure state, whose the error banks are; what the other one may see of all
 * this is the board's answers. And a reset leaves the banks. */
static void test_secure(void)
{
    static const uint16_t hw[] = {0xBE00};

    static const struct {
        uint16_t at;
        uint32_t reset;
        uint32_t ones;
        uint32_t zeros;
    } k_its[] = {
        {0x100u, 0u, 0xC001BFFFu, 0u},
        {0x104u, 0u, 0xC001BFFFu, 0u},
        {0x110u, 0u, 0xC003DFFFu, 0u},
        {0x114u, 0u, 0xC003DFFFu, 0u},
        {0x120u, 0u, 0xDFFFFFFFu, 0u},
        {0x124u, 0u, 0u, 0u},
        {0x128u, 0u, 0xDFFFFFFFu, 0u},
        {0x210u, 0u, 0xC0001FFDu, 0u},
        {0x214u, 0u, 0x40007FFDu, 0u},
        {0x500u, 3u, 3u, 0u},
        {0x504u, 0x80000605u, 0x80000605u, 0x80000605u},
        {0x510u, 0u, 0xFFFFFFFFu, 0u},
        {0x514u, 0u, 0xFFFFFFFFu, 0u},
        {0x600u, 3u, 3u, 0u},
        {0x604u, 0x80000705u, 0x80000705u, 0x80000705u},
        {0x610u, 0u, 0xFFFFFFFFu, 0u},
        {0x614u, 0u, 0xFFFFFFFFu, 0u},
        {0x618u, 0u, 0xFFFFFFFFu, 0u},
        {0x61Cu, 0u, 0xFFFFFFFFu, 0u},
    };

    fresh(hw, WORDS(hw), true);
    CHECK(g_cpu.secure);
    for (uint32_t i = 0u; i < WORDS(k_its); i++) {
        written(OWN(k_its[i].at), k_its[i].reset, k_its[i].ones, k_its[i].zeros);
    }
    written(CPPWR, 0u, 0x00F00000u, 0u);
    poke(OWN(0x100u), 0x5u);
    poke(OWN(0x210u), 0x5u);
    armv81m_pmu_reset_again();
    CHECK_EQ(peek(OWN(0x100u)), 5u);
    CHECK_EQ(peek(OWN(0x210u)), 0u);
    written(OWN(0x000u), 0x0001300Au, 0x0001301Eu, 0x00000002u);
    g_cpu.secure = false;
    CHECK_EQ(peek(OWN(0x000u)), 0u);
    CHECK_EQ(peek(OWN(0x100u)), 0u);
    g_cpu.tz_aircr |= AIRCR_BFHFNMINS;
    CHECK_EQ(peek(OWN(0x000u)), 2u);
    CHECK_EQ(peek(OWN(0x100u)), 0u);
}
#endif

void test_armv81m_pmu(void)
{
    test_by_the_number();
    test_looked_for();
    test_frozen();
    test_told();
    test_not_a_device();
    test_exceptions();
    test_nothing_behind();
    /* Built for the core with TrustZone alone, there is none of one state. */
    if (emu_frontend_find("armv81m") != NULL) {
        test_own_page();
        test_scs();
        test_reset_again();
    }
#if ARMV8M_TZ_ANY
    test_secure();
#endif
}

#else

void test_armv81m_pmu(void)
{
}

#endif
