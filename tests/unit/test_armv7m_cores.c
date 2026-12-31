/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_armv7m_cores.c - two Cortex-Ms, and what is between them.
 *
 * An RP2350 answered for the block they share and for their exclusives
 * (tests/armv7m-diff/mp.c), and tests/guest/armv7m/smp.c has the two at work.
 * Here is what neither sees: that a reservation nobody will ask about is not
 * left to be looked at by every store of the other core, that an interrupt
 * which waits behind a disabled line costs nothing, the time of a core that
 * sleeps against the time one that does not sleep has, the FIFOs over a long
 * walk against a second model of them, and a second start against the first.
 */
#include "tests.h"

#include "armv7m/armv7m_backend.h"
#include "armv7m/armv7m_cpu.h"
#include "emu/emu_bus.h"
#include "emu/emu_cpu.h"

#include "../../src/frontend/armv7m/armv7m_exc.h"
#include "../../src/frontend/armv7m/armv7m_mp.h"
#include "../../src/frontend/armv7m/armv8m_tz.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#if ARMV7M_CORE_COUNT > 1

#define RAM 0x20000000u
#define CODE (RAM + 0x1000u) /* core k's own, 1 KB each */
#define SIO 0xD0000000u
#define NS 0x20000u
#define FIFO_ST 0x050u
#define FIFO_WR 0x054u
#define FIFO_RD 0x058u
#define SPIN_ST 0x05Cu
#define SPIN 0x100u
#define BELL_SET 0x180u
#define BELL_IN_CLR 0x18Cu
#define SCS 0xE000E000u
#define ACTLR (SCS + 0x008u)
#define ISER (SCS + 0x100u)
#define ICER (SCS + 0x180u)
#define ISPR (SCS + 0x200u)
#define ICPR (SCS + 0x280u)

#define NOP 0xBF00u
#define WFE 0xBF20u
#define WFI 0xBF30u
#define SVC 0xDF00u

static const char *const k_names[] = {"armv7m",      "armv8m",  "armv8m-tz",
                                      "armv81m",     "armv81m-tz", "armv6m"};

static struct {
    emu_system_t sys;
    emu_bus_t bus[2];
    uint32_t ram[0x8000];
    armv7m_cpu_t *c[2];
    const char *name;
} s;

static bool start(const char *name, unsigned cores)
{
    const emu_cpu_ops_t *const ops = emu_frontend_find(name);
    const emu_boot_info_t info = {.ram_base = RAM, .ram_size = sizeof(s.ram)};
    const emu_region_t r = {.base = RAM,
                            .size = sizeof(s.ram),
                            .host = s.ram,
                            .name = "ram",
                            .kind = EMU_MEM_RAM,
                            .perm = EMU_PERM_RWX,
                            .widths = EMU_WANY};

    if (ops == NULL) {
        return false;
    }
    memset(&s, 0, sizeof(s));
    s.name = name;
    for (unsigned k = 0u; k < cores; k++) {
        emu_bus_init(&s.bus[k]);
        CHECK(emu_bus_add(&s.bus[k], &r));
    }
    /* The vector table: the stack, the entry, and a handler that returns. */
    s.ram[0x400] = RAM + 0x8000u;
    s.ram[0x401] = CODE + 0x200u + 1u;
    for (unsigned i = 2u; i < 64u; i++) {
        s.ram[0x400u + i] = CODE + 0x300u + 1u;
    }
    s.ram[(0x1300u) / 4u] = 0x47704770u; /* BX lr */
    CHECK(emu_system_open(&s.sys, ops, s.bus, cores));
    CHECK(ops->select_backend(s.sys.core[0].cpu, false));
    emu_system_reset(&s.sys, CODE);
    emu_system_boot(&s.sys, &info);
    for (unsigned k = 0u; k < cores; k++) {
        s.c[k] = (armv7m_cpu_t *)s.sys.core[k].cpu;
    }
    return true;
}

/* As core k would: privileged, from its own bus. */
static uint32_t rd(unsigned k, uint32_t addr)
{
    uint32_t v = 0xBADu;

    s.c[k]->access_priv = true;
    CHECK_EQ(emu_bus_read(&s.bus[k], addr, 4u, &v), EMU_FAULT_NONE);
    return v;
}

static void wr(unsigned k, uint32_t addr, uint32_t v)
{
    s.c[k]->access_priv = true;
    CHECK_EQ(emu_bus_write(&s.bus[k], addr, 4u, v), EMU_FAULT_NONE);
}

/* `n` instructions of core k's from these halfwords, in a slice of theirs. */
static uint32_t run(unsigned k, uint32_t a, uint32_t b, uint32_t n)
{
    uint32_t ran = 0u;
    uint16_t *const at = (uint16_t *)s.ram + (0x1800u + 0x400u * k) / 2u;

    at[0] = (uint16_t)a;
    at[1] = (uint16_t)b;
    at[2] = (uint16_t)NOP;
    at[3] = (uint16_t)NOP;
    s.c[k]->r[ARMV7M_PC] = RAM + 0x1800u + 0x400u * k;
    (void)emu_core_run(&s.sys.core[k], n, &ran);
    return ran;
}

/* Core 1 by the boot ROM's words. */
static uint32_t launch(void)
{
    const uint32_t says[6] = {0u, 0u, 1u, RAM + 0x1000u, RAM + 0x7000u,
                              CODE + 0x200u + 1u};
    uint32_t wrong = 0u;

    while ((rd(0u, SIO + FIFO_ST) & 1u) != 0u) {
        (void)rd(0u, SIO + FIFO_RD);
    }
    for (unsigned i = 0u; i < 6u; i++) {
        wr(0u, SIO + FIFO_WR, says[i]);
        wrong += rd(0u, SIO + FIFO_RD) != says[i] ? 1u : 0u;
    }
    return wrong;
}

/* ------------------------------------------------------------------ */

/* One core is what it was: no block on its bus, and nothing that asks. */
static void test_alone(void)
{
    uint32_t v = 0u;

    CHECK(start(s.name, 1u));
    CHECK(!s.c[0]->mp);
    CHECK_EQ(emu_bus_read(&s.bus[0], SIO, 4u, &v), EMU_FAULT_LOAD);
}

static void test_launch(void)
{
    emu_cpu_status_t st;

    CHECK(s.c[0]->mp && s.c[1]->mp);
    CHECK_EQ(s.c[0]->state, EMU_STATE_RUNNING);
    CHECK_EQ(s.c[1]->state, EMU_STATE_HELD);
    CHECK_EQ(rd(0u, SIO + FIFO_ST), 3u); /* its nought, and there is room */
    CHECK_EQ(launch(), 0u);
    CHECK_EQ(s.c[1]->state, EMU_STATE_RUNNING);
    CHECK_EQ(s.c[1]->r[ARMV7M_PC], CODE + 0x200u);
    CHECK_EQ(s.c[1]->r[ARMV7M_SP], RAM + 0x7000u);
    CHECK_EQ(s.c[1]->vtor, RAM + 0x1000u);
    emu_core_status(&s.sys.core[1], &st);
    CHECK_EQ(st.state, EMU_STATE_RUNNING);
    /* And once it runs a word is a word. */
    wr(0u, SIO + FIFO_WR, 0u);
    CHECK_EQ(rd(0u, SIO + FIFO_ST) & 1u, 0u);
}

/*
 * The FIFOs, their flags and their interrupts: any core, either block,
 * twenty thousand times. The second model is from the datasheet's 3.1.5 and
 * what the RP2350 answered: a queue each way, a stale word for a read too
 * many, and an interrupt that is up while there is a word or a flag.
 */
static void test_fifos(void)
{
    static uint32_t q[2][2][20000];
    uint32_t in[2][2] = {{0u}}, out[2][2] = {{0u}};
    bool wof[2][2] = {{false}}, roe[2][2] = {{false}};
    const bool tz = armv7m_is_tz(s.c[0]);
    const bool v6 = armv7m_is_v6(s.c[0]);
    const uint32_t deep = v6 ? 8u : 4u;
    uint32_t seed = 7u, wrong = 0u, full = 0u, empty = 0u;

    /* From nothing: what the launch left goes first. */
    for (unsigned k = 0u; k < 2u; k++) {
        for (unsigned b = 0u; b <= (tz ? 1u : 0u); b++) {
            while ((rd(k, SIO + NS * b + FIFO_ST) & 1u) != 0u) {
                (void)rd(k, SIO + NS * b + FIFO_RD);
            }
            wr(k, SIO + NS * b + FIFO_ST, 0u);
        }
        wr(k, ICPR, 0xFFFFFFFFu);
    }
    for (uint32_t i = 0u; i < 20000u; i++) {
        seed = seed * 1103515245u + 12345u;
        const uint32_t r = seed >> 8;
        const unsigned k = r & 1u;
        const unsigned b = tz ? (r >> 1) & 1u : 0u;
        const uint32_t at = SIO + NS * b;
        const uint32_t held = in[b][k] - out[b][k];

        switch ((r >> 4) % 8u) {
        case 0u:
        case 1u:
        case 2u:
            if (in[b][k ^ 1u] - out[b][k ^ 1u] == deep) {
                wof[b][k] = true;
                full++;
            } else {
                q[b][k ^ 1u][in[b][k ^ 1u]++] = seed;
            }
            wr(k, at + FIFO_WR, seed);
            break;
        case 3u:
        case 4u:
        case 5u: {
            const uint32_t v = rd(k, at + FIFO_RD);

            if (held == 0u) {
                roe[b][k] = true;
                empty++;
            } else {
                wrong += v != q[b][k][out[b][k]++] ? 1u : 0u;
            }
            break;
        }
        case 6u:
            wof[b][k] = roe[b][k] = false;
            wr(k, at + FIFO_ST, r >> 12);
            break;
        default:
            break;
        }
        for (unsigned o = 0u; o < 2u; o++) {
            const uint32_t v = (in[b][o] != out[b][o] ? 1u : 0u) |
                               (in[b][o ^ 1u] - out[b][o ^ 1u] < deep ? 2u : 0u) |
                               (wof[b][o] ? 4u : 0u) | (roe[b][o] ? 8u : 0u);
            const uint32_t line = v6 ? 15u + o : 25u + 2u * b;

            wrong += rd(o, at + FIFO_ST) != v ? 1u : 0u;
            /* What waited and is up again, by an unpend: the level. */
            wr(o, ICPR, 1u << line);
            wrong += ((rd(o, ISPR) >> line) & 1u) != ((v & ~2u) != 0u ? 1u : 0u)
                         ? 1u
                         : 0u;
        }
    }
    CHECK_EQ(wrong, 0u);
    CHECK(full > 200u && empty > 200u);
}

/* An interrupt behind a disabled line: seen by nobody until it is enabled,
 * and then at once, on the core that the other sent it to. */
static void test_waiting(void)
{
    const uint32_t line = armv7m_is_v6(s.c[1]) ? 16u : 25u;
    const uint32_t bit = 1u << line;

    wr(1u, ICER, 0xFFFFFFFFu);
    wr(0u, SIO + FIFO_WR, 5u);
    CHECK(s.c[1]->pending_any);
    CHECK_EQ(run(1u, NOP, NOP, 2u), 2u);
    CHECK_EQ(rd(1u, ISPR) & bit, bit);
    CHECK(!s.c[1]->pending_any); /* asked once, and not again */
    wr(1u, ISER, bit);
    CHECK(s.c[1]->pending_any);
    (void)run(1u, NOP, NOP, 1u);
    CHECK_EQ(s.c[1]->xpsr & ARMV7M_IPSR_MASK, 16u + line);
    s.c[1]->xpsr &= ~ARMV7M_IPSR_MASK; /* and as if it had returned */
    memset(s.c[1]->active, 0, sizeof(s.c[1]->active));
    (void)rd(1u, SIO + FIFO_RD);
    wr(1u, SIO + FIFO_ST, 0u);
    wr(1u, ICPR, bit);
    CHECK_EQ(rd(1u, ISPR) & bit, 0u);
    wr(1u, ICER, bit);
    /* A write that enables nothing costs one question. */
    (void)run(1u, NOP, NOP, 1u);
    CHECK(!s.c[1]->pending_any);
}

/* Is the other core's every store near `at` looked at? */
static bool watched(unsigned k, uint32_t at)
{
    const armv7m_cpu_t *const c = s.c[k];

    return at - c->smc_lo < c->smc_span;
}

/*
 * A reservation is there from the LDREX to what ends it, sixteen bytes and no
 * more, and each thing that closes this core's own monitor takes it away:
 * left there it changes no answer, and every store near it is slow.
 */
static void test_reservations(void)
{
    static const struct {
        uint32_t a, b;
        bool ends;
    } k_after[] = {
        {NOP, NOP, false},       {0xF3BFu, 0x8F2Fu, true}, /* CLREX */
        {0xE840u, 0x1200u, true},                          /* STREX r2, r1, [r0] */
        {0xE842u, 0x1300u, true},  /* STREX r3, r1, [r2]: another granule's */
        {WFE, NOP, true},        {WFI, NOP, true},
        {0xE850u, 0x1F08u, true}, /* LDREX r1, [r0, #32]: it moves */
    };
    const uint32_t at = RAM + 0x4010u;

    if (armv7m_is_v6(s.c[0])) {
        return;
    }
    for (unsigned k = 0u; k < 2u; k++) {
        if (armv7m_is_v8(s.c[k]) && !armv7m_is_v81(s.c[k])) {
            /* Without EXTEXCLALL an M33 asks nobody. */
            wr(k, ACTLR, 0u);
            s.c[k]->r[0] = at;
            (void)run(k, 0xE850u, 0x1F00u, 1u);
            CHECK(!watched(k ^ 1u, at));
            wr(k, ACTLR, 0xFFFFFFFFu);
            CHECK_EQ(rd(k, ACTLR), 0x20001605u);
        }
        for (unsigned i = 0u; i < sizeof(k_after) / sizeof(k_after[0]); i++) {
            s.c[k]->state = EMU_STATE_RUNNING;
            s.c[k]->r[0] = at + 4u;
            s.c[k]->r[2] = at + 0x100u;
            (void)run(k, 0xE850u, 0x1F00u, 1u); /* LDREX r1, [r0] */
            CHECK(watched(k ^ 1u, at) && watched(k ^ 1u, at + 15u));
            CHECK(!watched(k ^ 1u, at - 1u) && !watched(k ^ 1u, at + 16u));
            CHECK(s.c[k ^ 1u]->smc_watch != 0u);
            (void)run(k, k_after[i].a, k_after[i].b, 1u);
            CHECK_EQ(watched(k ^ 1u, at), !k_after[i].ends);
        }
        s.c[k]->state = EMU_STATE_RUNNING;
        (void)run(k, 0xF3BFu, 0x8F2Fu, 1u);
        CHECK_EQ(s.c[k ^ 1u]->smc_watch, 0u);
    }
}

/*
 * Pages that code came from: a store to one of them is noticed on either
 * core, one to the page between is not, and once noticed all is forgotten.
 * And two that are further apart than the map is long are not forgotten.
 */
static void test_marks(void)
{
    for (unsigned k = 0u; k < 2u; k++) {
        armv7m_cpu_t *const c = s.c[k];

        for (unsigned far = 0u; far < 2u; far++) {
            const uint32_t b = far != 0u ? RAM + 0x4000000u : RAM + 0x3000u;

            armv7m_mp_mark(s.c[0], RAM + 0x1004u, RAM + 0x1010u);
            armv7m_mp_mark(s.c[1], b + 8u, b + 0x20u);
            c->smc_stop = false;
            if (far == 0u) {
                armv7m_wrote(c, RAM + 0x2FFCu);
                CHECK(!c->smc_stop);
                armv7m_wrote(c, RAM + 0x0FFFu);
                armv7m_wrote(c, RAM + 0x4000u);
                CHECK(!c->smc_stop);
            }
            CHECK(watched(k, b + 0xFFFu) && !watched(k, b + 0x1000u));
            armv7m_wrote(c, k == 0u ? b + 0xFFFu : RAM + 0x1000u);
            CHECK(c->smc_stop);
            CHECK_EQ(s.c[0]->smc_span, 0u);
            CHECK_EQ(s.c[1]->smc_watch, 0u);
            c->smc_stop = false;
            armv7m_wrote(c, RAM + 0x1000u);
            CHECK(!c->smc_stop);
        }
    }
}

/* What is left of a slice that ended in a WFI is time to SysTick, as if it
 * had been counted one by one. */
static void test_ticks(void)
{
    static armv7m_cpu_t by_one, was;
    uint32_t seed = 99u, fired = 0u, wrong = 0u;

    for (uint32_t i = 0u; i < 4000u; i++) {
        armv7m_cpu_t *const c = s.c[i & 1u];
        uint32_t n;

        seed = seed * 1103515245u + 12345u;
        n = (seed >> 9) % 300u;
        was = *c;
        c->systick_ctrl = (seed >> 4) % 8u;
        c->systick_reload = (seed >> 20) % 400u;
        c->systick_value =
            ((seed >> 12) % 400u) | ((c->systick_ctrl & 1u) != 0u ? ARMV7M_SYSTICK_ON : 0u);
        c->systick_countflag = false;
        c->state = EMU_STATE_WFI;
        by_one = *c;
        for (uint32_t t = 0u; t < n; t++) {
            armv7m_systick_tick(&by_one, 1u);
        }
        armv7m_mp_end(c, n);
        by_one.passes++;
        wrong += c->systick_value != by_one.systick_value ||
                         c->systick_countflag != by_one.systick_countflag ||
                         memcmp(c->pending, by_one.pending, sizeof(c->pending)) != 0
                     ? 1u
                     : 0u;
        fired += c->systick_countflag ? 1u : 0u;
        *c = was;
    }
    CHECK_EQ(wrong, 0u);
    CHECK(fired > 400u);
}

/* Asleep, and what could end it. */
static void test_wakeable(void)
{
    emu_cpu_status_t st;

    wr(1u, ICER, 0xFFFFFFFFu);
    s.c[1]->state = EMU_STATE_RUNNING;
    CHECK_EQ(run(1u, WFI, NOP, 4u), 1u); /* the rest is the other core's */
    emu_core_status(&s.sys.core[1], &st);
    CHECK_EQ(st.state, EMU_STATE_WFI);
    CHECK(!st.wakeable);
    wr(1u, ISER, 1u << 3);
    emu_core_status(&s.sys.core[1], &st);
    CHECK(st.wakeable);
    wr(1u, ICER, 1u << 3);
    s.c[1]->systick_ctrl = 1u;
    emu_core_status(&s.sys.core[1], &st);
    CHECK(st.wakeable);
    s.c[1]->systick_ctrl = 0u;
    (void)run(1u, WFE, NOP, 4u);
    emu_core_status(&s.sys.core[1], &st);
    CHECK(st.wakeable); /* an event ends it, and any may be one */
}

/* A BKPT of one is the end of both, and starting again is starting. */
static void test_again(void)
{
    const emu_boot_info_t info = {.ram_base = RAM, .ram_size = sizeof(s.ram)};
    const bool bells = !armv7m_is_v6(s.c[0]);
    emu_cpu_status_t st;

    wr(1u, SIO + FIFO_WR, 77u);
    if (bells) {
        wr(1u, SIO + BELL_SET, 1u);
    }
    (void)rd(1u, SIO + SPIN + 4u * 9u);
    (void)run(1u, 0xBE00u, NOP, 4u);
    emu_core_status(&s.sys.core[0], &st);
    CHECK_EQ(st.state, EMU_STATE_HALTED);

    emu_system_reset(&s.sys, CODE);
    emu_system_boot(&s.sys, &info);
    emu_core_status(&s.sys.core[0], &st);
    CHECK_EQ(st.state, EMU_STATE_RUNNING);
    CHECK_EQ(rd(0u, SIO + SPIN_ST), 0u); /* none claimed */
    CHECK(!bells || rd(0u, SIO + BELL_IN_CLR) == 0u);
    CHECK_EQ(rd(0u, SIO + FIFO_ST), 3u);
    CHECK_EQ(rd(0u, SIO + FIFO_RD), 0u); /* the ROM's, and not the 77 */
    CHECK_EQ(rd(1u, SIO + FIFO_ST), 0xAu);
    CHECK_EQ(s.c[0]->smc_watch, 0u);
    CHECK_EQ(launch(), 0u);
    CHECK_EQ(s.c[1]->state, EMU_STATE_RUNNING);
}

void test_armv7m_cores(void)
{
    unsigned ran = 0u;

    for (unsigned i = 0u; i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        if (!start(k_names[i], 1u)) {
            continue;
        }
        test_alone();
        CHECK(start(k_names[i], 2u));
        test_launch();
        test_waiting();
        test_reservations();
        test_marks();
        test_ticks();
        test_wakeable();
        test_fifos();
        test_again();
        ran++;
    }
    CHECK(ran > 0u);
}

#else

void test_armv7m_cores(void)
{
}

#endif
