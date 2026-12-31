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
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if ARMV7M_CORE_COUNT > 1

#define RAM 0x20000000u
#define CODE (RAM + 0x1000u) /* core k's own, 1 KB each */
#define SIO 0xD0000000u
#define ROM 0x10000000u /* that nobody may write */
#define NS 0x20000u
#define CPUID 0x000u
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
    uint32_t rom[4];
    armv7m_cpu_t *c[2];
    const char *name;
} s;

/* Both as they were before they had run anything. */
static armv7m_cpu_t g_first[2];

/* What a platform with such a block of its own has given the guest of it. */
static uint32_t g_pins[2][0x20];
static bool g_has_pins;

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
    const emu_region_t rom = {.base = ROM,
                              .size = sizeof(s.rom),
                              .host = s.rom,
                              .name = "rom",
                              .kind = EMU_MEM_ROM,
                              .perm = EMU_PERM_R,
                              .widths = EMU_WANY};

    if (ops == NULL) {
        return false;
    }
    memset(&s, 0, sizeof(s));
    s.name = name;
    for (unsigned k = 0u; k < cores; k++) {
        emu_bus_init(&s.bus[k]);
        CHECK(emu_bus_add(&s.bus[k], &r));
        CHECK(emu_bus_add(&s.bus[k], &rom));
        if (g_has_pins) { /* src/platform/rp2350/platform.c's two */
            CHECK(emu_bus_add_passthru(&s.bus[k], "pins", SIO, 0x50u,
                                       (uintptr_t)g_pins[0], EMU_PERM_RW,
                                       EMU_WANY));
            CHECK(emu_bus_add_passthru(&s.bus[k], "rest", SIO + 0x180u, 0x80u,
                                       (uintptr_t)g_pins[1], EMU_PERM_RW,
                                       EMU_WANY));
        }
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
static uint32_t launch_at(uint32_t vtor, uint32_t sp, uint32_t entry)
{
    const uint32_t says[6] = {0u, 0u, 1u, vtor, sp, entry};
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

static uint32_t launch(void)
{
    return launch_at(RAM + 0x1000u, RAM + 0x7000u, CODE + 0x200u + 1u);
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

/*
 * On a part that has such a block itself the pins in it stay the part's, and
 * so does what is behind the doorbells; which core it is, the FIFOs, the
 * spinlocks and the doorbells are these two's.
 */
static void test_pins(void)
{
    const bool bells = strcmp(s.name, "armv6m") != 0;

    for (unsigned i = 0u; i < 0x20u; i++) {
        g_pins[0][i] = 0xA0000000u + i;
        g_pins[1][i] = 0xB0000000u + i;
    }
    g_has_pins = true;
    CHECK(start(s.name, 2u));
    g_has_pins = false;
    for (unsigned k = 0u; k < 2u; k++) {
        CHECK_EQ(rd(k, SIO), k);
        for (uint32_t off = 4u; off < 0x50u; off += 4u) {
            CHECK_EQ(rd(k, SIO + off), 0xA0000000u + off / 4u);
        }
        for (uint32_t off = 0x190u; off < 0x200u; off += 4u) {
            CHECK_EQ(rd(k, SIO + off), 0xB0000000u + (off - 0x180u) / 4u);
        }
        wr(k, SIO + 0x10u, 0x55u + k);
        CHECK_EQ(g_pins[0][4], 0x55u + k);
        g_pins[0][4] = 0xA0000004u; /* as the other is to find it */
    }
    CHECK_EQ(launch(), 0u);
    wr(0u, SIO + FIFO_WR, 0x1234u);
    CHECK_EQ(rd(1u, SIO + FIFO_RD), 0x1234u);
    CHECK_EQ(rd(0u, SIO + SPIN + 4u * 7u), 1u << 7);
    CHECK_EQ(rd(1u, SIO + SPIN + 4u * 7u), 0u);
    CHECK_EQ(rd(1u, SIO + SPIN_ST), 1u << 7);
    if (bells) {
        wr(0u, SIO + BELL_SET, 0x24u);
        CHECK_EQ(rd(1u, SIO + BELL_IN_CLR), 0x24u);
        CHECK_EQ(g_pins[1][0], 0xB0000000u); /* and nothing of it out there */
    }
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
    CHECK_EQ(s.c[1]->xpsr, ARMV7M_T);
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

/*
 * The board's own lines, which both cores have: any of them, up and down at
 * any time, against a model that has a level and a latch for each. A line
 * that went up and down before the core looked was still up; one that the
 * core has not got is nobody's.
 */
static void test_lines(void)
{
    static const uint32_t k_source[] = {1u, 2u, 14u, 33u, 40u, 51u, 64u, 97u};
    /* An M0+ has 32 of them here, an M33 the RP2350's 52. */
    const uint32_t n = armv7m_is_v6(s.c[0]) ? 3u
                       : armv7m_is_v8(s.c[0]) && !armv7m_is_v81(s.c[0]) ? 6u
                                                                        : 8u;
    bool level[8] = {false}, latch[2][8] = {{false}};
    uint32_t seed = 5u, wrong = 0u, short_ones = 0u;

    for (unsigned k = 0u; k < 2u; k++) {
        for (uint32_t w = 0u; w < 4u; w++) {
            wr(k, ICPR + 4u * w, 0xFFFFFFFFu);
        }
    }
    for (uint32_t i = 0u; i < 20000u; i++) {
        seed = seed * 1103515245u + 12345u;
        /* Some of them at once, and then somebody looks. */
        for (uint32_t t = (seed >> 9) & 3u; t != 0u; t--) {
            seed = seed * 1103515245u + 12345u;
            const uint32_t j = (seed >> 12) % n;

            level[j] = !level[j];
            latch[0][j] = latch[0][j] || level[j];
            latch[1][j] = latch[1][j] || level[j];
            armv7m_mp_line(k_source[j], level[j]);
            if ((seed & 0x100000u) != 0u && level[j]) {
                level[j] = false;
                armv7m_mp_line(k_source[j], false);
                short_ones++;
            }
        }
        armv7m_mp_line(ARMV7M_NIRQ, true);
        armv7m_mp_line(0xFFFFFFFFu, true);
        const unsigned k = (seed >> 16) & 1u;
        const uint32_t j = (seed >> 17) % n;
        const uint32_t w = k_source[j] >> 5, b = 1u << (k_source[j] & 31u);

        if ((seed & 0x400000u) != 0u) {
            wr(k, ICPR + 4u * w, b);
            latch[k][j] = level[j];
        }
        for (uint32_t o = 0u; o < n; o++) {
            const uint32_t at = k_source[o];

            wrong += (((rd(k, ISPR + 4u * (at >> 5)) >> (at & 31u)) & 1u) != 0u) !=
                             latch[k][o]
                         ? 1u
                         : 0u;
        }
    }
    CHECK_EQ(wrong, 0u);
    CHECK(short_ones > 1000u);
    for (uint32_t j = 0u; j < n; j++) {
        armv7m_mp_line(k_source[j], false);
        for (unsigned k = 0u; k < 2u; k++) {
            wr(k, ICPR + 4u * (k_source[j] >> 5), 1u << (k_source[j] & 31u));
        }
    }
}

/* A byte and a halfword of the block's registers, and what is none. */
static void test_narrow(void)
{
    const emu_fault_t bells =
        armv7m_is_v6(s.c[0]) ? EMU_FAULT_LOAD : EMU_FAULT_NONE;
    uint32_t v = 0u;

    CHECK_EQ(rd(0u, SIO + CPUID), 0u);
    CHECK_EQ(rd(1u, SIO + CPUID), 1u);
    CHECK_EQ(rd(1u, SIO + FIFO_WR), 0u); /* it is for writing */
    wr(1u, SIO + SPIN_ST, 0xFFu); /* and these for reading */
    wr(1u, SIO + CPUID, 0xFFu);
    CHECK_EQ(rd(1u, SIO + SPIN_ST), 0u);
    CHECK_EQ(rd(0u, SIO + SPIN + 4u * 17u), 1u << 17);
    CHECK_EQ(rd(1u, SIO + SPIN + 4u * 17u), 0u);
    for (uint32_t a = 0u; a < 4u; a++) {
        CHECK_EQ(emu_bus_read(&s.bus[1], SIO + SPIN_ST + a, 1u, &v), EMU_FAULT_NONE);
        CHECK_EQ(v, a == 2u ? 2u : 0u);
        if ((a & 1u) == 0u) {
            CHECK_EQ(emu_bus_read(&s.bus[1], SIO + SPIN_ST + a, 2u, &v),
                     EMU_FAULT_NONE);
            CHECK_EQ(v, a == 2u ? 2u : 0u);
        }
    }
    CHECK_EQ(rd(0u, SIO + SPIN + 4u * 24u), 1u << 24);
    CHECK_EQ(emu_bus_read(&s.bus[1], SIO + SPIN_ST + 2u, 1u, &v), EMU_FAULT_NONE);
    CHECK_EQ(v, 2u); /* and nothing of the byte above it */
    wr(1u, SIO + SPIN + 4u * 17u, 0u);
    wr(1u, SIO + SPIN + 4u * 24u, 0u);
    CHECK_EQ(rd(0u, SIO + SPIN_ST), 0u);

    s.c[0]->access_priv = true;
    CHECK_EQ(emu_bus_read(&s.bus[0], SIO + BELL_SET, 4u, &v), bells);
    CHECK_EQ(emu_bus_read(&s.bus[0], SIO + BELL_IN_CLR, 4u, &v), bells);
    CHECK_EQ(emu_bus_write(&s.bus[0], SIO + BELL_SET, 4u, 0u),
             bells != EMU_FAULT_NONE ? EMU_FAULT_STORE : EMU_FAULT_NONE);
    CHECK_EQ(emu_bus_read(&s.bus[0], SIO + 0x1F0u, 4u, &v), EMU_FAULT_LOAD);
    CHECK_EQ(v, 0u);
    CHECK_EQ(emu_bus_write(&s.bus[0], SIO + 0x1F0u, 4u, 0u), EMU_FAULT_STORE);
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

#define LDREX 0xE850u, 0x1F00u  /* r1, [r0] */
#define STREX 0xE840u, 0x1200u  /* r2, r1, [r0] */
#define LDREXB 0xE8D0u, 0x1F4Fu /* r1, [r0] */

/* What a STREX answers behind what has happened since its LDREX. */
static void test_exclusives(void)
{
    const uint32_t at = RAM + 0x4010u;
    uint32_t *const word = &s.ram[0x4010u / 4u];
    armv7m_cpu_t *c, *o;

    if (armv7m_is_v6(s.c[0])) {
        return;
    }
    for (unsigned k = 0u; k < 2u; k++) {
        c = s.c[k];
        o = s.c[k ^ 1u];
        for (unsigned i = 0u; i < 11u; i++) {
            const uint32_t before = 0x1000u + i;
            bool fails = true;

            c->state = o->state = EMU_STATE_RUNNING;
            c->r[0] = o->r[0] = at;
            *word = before;
            (void)run(k, LDREX, 1u);
            CHECK_EQ(c->r[1], before);
            switch (i) {
            case 0u: /* nothing */
                fails = false;
                break;
            case 1u: /* the other's store to its last byte */
                armv7m_mp_hit(o, at + 15u);
                break;
            case 2u: /* and behind it, and in front of it */
                armv7m_mp_hit(o, at + 16u);
                armv7m_mp_hit(o, at - 1u);
                fails = false;
                break;
            case 3u: /* its own store, wherever */
                armv7m_mp_hit(c, at);
                fails = false;
                break;
            case 4u: /* the other's exclusive, which was first */
                (void)run(k ^ 1u, LDREX, 1u);
                o->r[1] = 0x77u;
                (void)run(k ^ 1u, STREX, 1u);
                CHECK_EQ(o->r[2], 0u);
                CHECK_EQ(*word, 0x77u);
                break;
            case 10u: /* and one that left the word as it was */
                (void)run(k ^ 1u, LDREX, 1u);
                (void)run(k ^ 1u, STREX, 1u);
                CHECK_EQ(o->r[2], 0u);
                CHECK_EQ(*word, before);
                break;
            case 5u: /* the other's, of another granule */
                o->r[0] = at + 0x40u;
                (void)run(k ^ 1u, LDREX, 1u);
                (void)run(k ^ 1u, STREX, 1u);
                CHECK_EQ(o->r[2], 0u);
                fails = false;
                break;
            case 6u: /* the other's reservation alone, which is its own */
                (void)run(k ^ 1u, LDREX, 1u);
                fails = false;
                break;
            case 7u: /* a sleep */
                (void)run(k, WFE, NOP, 1u);
                c->state = EMU_STATE_RUNNING;
                break;
            case 8u: /* a STREX of another size */
                (void)run(k, LDREXB, 1u);
                break;
            default: /* one that has been used */
                (void)run(k, STREX, 1u);
                CHECK_EQ(c->r[2], 0u);
                break;
            }
            {
                const uint32_t now = *word;

                c->r[1] = 0xABCDu;
                (void)run(k, STREX, 1u);
                CHECK_EQ(c->r[2], fails ? 1u : 0u);
                CHECK_EQ(*word, fails ? now : 0xABCDu);
            }
            (void)run(k ^ 1u, 0xF3BFu, 0x8F2Fu, 1u);
        }
        /* Nothing is there, or nothing that may be written: a store's error,
         * and the reservation is not asked about. */
        CHECK_EQ(armv7m_mp_strex_bus(c, 0x60000000u, 4u, 1u), EMU_FAULT_STORE);
        CHECK_EQ(armv7m_mp_strex_bus(c, ROM, 4u, 1u), EMU_FAULT_STORE);
        CHECK_EQ(s.rom[0], 0u);
        c->strex = o->strex = ARMV7M_STREX_NONE;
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

/* And at random: the pages against a set of them, four megabytes' worth,
 * with what a reservation adds in front of them or behind. */
static void test_pages(void)
{
    static bool is[1024];
    const uint32_t base = RAM & ~0x3FFFFFu;
    uint32_t seed = 3u, wrong = 0u, hits = 0u;

    armv7m_mp_mark(s.c[0], base, base + 4u);
    armv7m_mp_hit(s.c[0], base);
    memset(is, 0, sizeof(is));
    for (uint32_t i = 0u; i < 60000u; i++) {
        seed = seed * 1103515245u + 12345u;
        const uint32_t r = seed >> 7;
        armv7m_cpu_t *const c = s.c[r & 1u];
        const uint32_t page = (r >> 3) % 1024u;

        if ((r & 6u) != 0u) {
            uint32_t n = 1u + ((r >> 13) % 3u);

            n = page + n > 1024u ? 1024u - page : n;
            armv7m_mp_mark(c, base + 4096u * page + ((r >> 16) & 0xFFFu),
                           base + 4096u * (page + n) - ((r >> 18) & 0x7FFu));
            for (uint32_t p = page; p < page + n; p++) {
                is[p] = true;
            }
            wrong += watched(0u, base + 4096u * page) ? 0u : 1u;
            wrong += watched(1u, base + 4096u * (page + n) - 1u) ? 0u : 1u;
        } else {
            c->smc_stop = false;
            armv7m_mp_hit(c, base + 4096u * page + ((r >> 16) & 0xFFFu));
            wrong += c->smc_stop != is[page] ? 1u : 0u;
            if (c->smc_stop) {
                memset(is, 0, sizeof(is));
                hits++;
            }
        }
    }
    CHECK_EQ(wrong, 0u);
    CHECK(hits > 500u);
    armv7m_mp_mark(s.c[0], base, base + 4u);
    armv7m_mp_hit(s.c[0], base);

    if (!armv7m_is_v6(s.c[0])) {
        for (unsigned k = 0u; k < 2u; k++) {
            for (unsigned i = 0u; i < 3u; i++) {
                const uint32_t at = RAM + 0x4010u - 0x2000u * i;
                const uint32_t lo = at < RAM + 0x2000u ? at : RAM + 0x2000u;
                const uint32_t hi = i == 0u ? at + 16u : RAM + 0x3000u;

                s.c[k]->r[0] = at;
                armv7m_mp_mark(s.c[0], RAM + 0x2000u, RAM + 0x2004u);
                (void)run(k, LDREX, 1u);
                CHECK_EQ(s.c[k ^ 1u]->smc_lo, lo);
                CHECK_EQ(s.c[k ^ 1u]->smc_span, hi - lo);
                (void)run(k, 0xF3BFu, 0x8F2Fu, 1u);
                CHECK_EQ(s.c[k ^ 1u]->smc_lo, RAM + 0x2000u);
                CHECK_EQ(s.c[k ^ 1u]->smc_span, 0x1000u);
                armv7m_mp_hit(s.c[0], RAM + 0x2000u);
            }
        }
    }
}

/* What is left of a slice that ended in a WFI is time to SysTick, as if it
 * had been counted one by one. */
static void test_ticks(void)
{
    static armv7m_cpu_t by_one, was;
    uint32_t seed = 99u, fired = 0u, others = 0u, wrong = 0u;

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
#if ARMV8M_TZ_ANY
        if (armv7m_is_tz(c)) {
            c->o.systick_ctrl = (seed >> 7) % 8u;
            c->o.systick_reload = (seed >> 18) % 400u;
            c->o.systick_value =
                ((seed >> 14) % 400u) |
                ((c->o.systick_ctrl & 1u) != 0u ? ARMV7M_SYSTICK_ON : 0u);
            c->o.systick_countflag = false;
        }
#endif
        c->state = EMU_STATE_WFI;
        by_one = *c;
        for (uint32_t t = 0u; t < n; t++) {
#if ARMV8M_TZ_ANY
            if (armv7m_is_tz(c)) {
                tz_systick_tick(&by_one, 1u);
                continue;
            }
#endif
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
#if ARMV8M_TZ_ANY
        wrong += memcmp(&c->o, &by_one.o, sizeof(c->o)) != 0 ? 1u : 0u;
        others += c->o.systick_countflag ? 1u : 0u;
#endif
        *c = was;
    }
    CHECK_EQ(wrong, 0u);
    CHECK(fired > 400u);
    CHECK(!armv7m_is_tz(s.c[0]) || others > 400u);
}

/* Asleep, and what could end it. A write to the SCS has the core look once
 * more, which would answer for all that follows it: put away each time. */
static bool wakeable(void)
{
    emu_cpu_status_t st;

    s.c[1]->pending_any = false;
    emu_core_status(&s.sys.core[1], &st);
    CHECK_EQ(st.state, EMU_STATE_WFI);
    return st.wakeable;
}

static void test_wakeable(void)
{
    const uint32_t high = armv7m_is_v6(s.c[1]) ? 0u : 4u * (ARMV7M_NIRQ / 32u - 1u);
    const uint32_t passes = s.c[1]->passes;

    wr(1u, ICER, 0xFFFFFFFFu);
    s.c[1]->state = EMU_STATE_RUNNING;
    CHECK_EQ(run(1u, WFI, NOP, 4u), 1u); /* the rest is the other core's */
    CHECK_EQ(s.c[1]->passes, passes + 2u); /* odd inside a slice */
    CHECK(!wakeable());
    wr(1u, ISER, 1u << 3);
    CHECK(wakeable());
    wr(1u, ICER, 1u << 3);
    CHECK(!wakeable());
    s.c[1]->enabled[high / 4u] = 1u;
    CHECK(wakeable());
    s.c[1]->enabled[high / 4u] = 0u;
    s.c[1]->systick_ctrl = 1u;
    CHECK(wakeable());
    s.c[1]->systick_ctrl = 6u; /* its interrupt, and it does not run */
    CHECK(!wakeable());
    s.c[1]->systick_ctrl = 0u;
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(s.c[1])) {
        s.c[1]->o.systick_ctrl = 1u;
        CHECK(wakeable());
        s.c[1]->o.systick_ctrl = 6u;
        CHECK(!wakeable());
        s.c[1]->o.systick_ctrl = 0u;
    }
#endif
    (void)run(1u, WFE, NOP, 4u);
    CHECK(wakeable()); /* an event ends it, and any may be one */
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
    /* Again by words whose low bits are nobody's, and an entry that is not
     * Thumb's, which is that core's to find out. */
    CHECK_EQ(launch_at(RAM + 0x107Fu, RAM + 0x7007u, CODE + 0x200u), 0u);
    CHECK_EQ(s.c[1]->state, EMU_STATE_RUNNING);
    CHECK_EQ(s.c[1]->vtor, RAM + 0x1000u);
    CHECK_EQ(s.c[1]->r[ARMV7M_SP], RAM + 0x7004u);
    CHECK_EQ(s.c[1]->r[ARMV7M_PC], CODE + 0x200u);
    CHECK_EQ(s.c[1]->xpsr, 0u);
}

/* And the second start is the first, by the byte, but for what goes on: the
 * count of instructions, on one core as well, and `passes`, which asks only
 * whether a slice is another one. */
static void test_reset(void)
{
    const emu_boot_info_t info = {.ram_base = RAM, .ram_size = sizeof(s.ram)};

    for (unsigned k = 0u; k < 2u; k++) {
        s.c[k]->wfe = true;
        s.c[k]->mail = true;
        s.c[k]->fresh = true;
        s.c[k]->strex = ARMV7M_STREX_FAILED;
    }
    armv7m_mp_mark(s.c[0], RAM, RAM + 4u);
    armv7m_mp_line(3u, true);
    emu_system_reset(&s.sys, CODE);
    emu_system_boot(&s.sys, &info);
    for (unsigned k = 0u; k < 2u; k++) {
        const uint8_t *const now = (const uint8_t *)s.c[k];
        const uint8_t *const was = (const uint8_t *)&g_first[k];
        uint32_t wrong = 0u;

        g_first[k].retired = s.c[k]->retired;
        g_first[k].passes = s.c[k]->passes;
        g_first[k].fresh_at = s.c[k]->fresh_at;
        for (size_t i = 0u; i < sizeof(armv7m_cpu_t); i++) {
            if (now[i] != was[i]) {
                printf("%s core %u: byte %u is %02x and was %02x\n", s.name, k,
                       (unsigned)i, now[i], was[i]);
                wrong++;
            }
        }
        CHECK_EQ(wrong, 0u);
    }
    /* The line was up when the reset came, and a reset forgets it. */
    armv7m_mp_line(3u, false);
    CHECK_EQ(rd(0u, ISPR) & 8u, 0u);
    armv7m_mp_line(3u, true);
    CHECK_EQ(rd(0u, ISPR) & 8u, 8u);
    armv7m_mp_line(3u, false);
}

void test_armv7m_cores(void)
{
    unsigned ran = 0u;

    for (unsigned i = 0u; i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        if (!start(k_names[i], 1u)) {
            continue;
        }
        test_alone();
        test_pins();
        CHECK(start(k_names[i], 2u));
        memcpy(&g_first[0], s.c[0], sizeof(g_first[0]));
        memcpy(&g_first[1], s.c[1], sizeof(g_first[1]));
        test_launch();
        test_waiting();
        test_lines();
        test_narrow();
        test_reservations();
        test_exclusives();
        test_marks();
        test_pages();
        test_ticks();
        test_wakeable();
        test_fifos();
        test_again();
        test_reset();
        ran++;
    }
    CHECK(ran > 0u);
}

#else

void test_armv7m_cores(void)
{
}

#endif
