/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_armvm_debug.c - what no board can be asked of a Cortex-M's debug events.
 *
 * What a program finds is the boards' (dbg.c, tz_dbg.c, and ctest armv*-board-dbg).
 * Here: that a run is the same however it is cut and by either backend, since a step and
 * a breakpoint have the core made an event at a time from wherever it is; and what the
 * debugger has, which to a board is the probe and here the gdb stub (docs/gdb.md).
 */
#include "tests.h"

#include "armv7m/armv7m_backend.h"
#include "armv7m/armv7m_cpu.h"
#include "emu/emu_bus.h"
#include "emu/emu_cpu.h"
#include "emu/emu_jit.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if ARMV7M_TU

#define RAM 0x20000000u
#define RAM_SIZE 0x8000u
#define AT(off) (RAM + 0x1000u + (off))
#define WORD (RAM + 0x4000u)
#define SP (RAM + 0x7000u)

#define DFSR 0xE000ED30u
#define HFSR 0xE000ED2Cu
#define DHCSR 0xE000EDF0u
#define DEMCR 0xE000EDFCu
#define SHPR2 0xE000ED1Cu
#define FP_CTRL 0xE0002000u
#define FP_COMP1 0xE000200Cu
#define DWT_COMP1 0xE0001030u
#define DWT_FUNCTION1 0xE0001038u

#define MON_EN (1u << 16)
#define MON_PEND (1u << 17)
#define MON_STEP (1u << 18)
#define VC_HARDERR (1u << 10)
#define VC_STATERR (1u << 7)
#define HALTED 1u
#define BKPT 2u
#define DWTTRAP 4u
#define VCATCH 8u

/* The offsets of what is there. r0 counts turns, r4 SVCall, r5 DebugMonitor and r6
 * HardFault; r7 is an address, and r1 what is written there. */
#define LOOP 0x06u
#define STORE 0x08u
#define ENDS 0x14u
#define SVC 0x40u
#define MON 0x60u
#define HARD 0x80u
#define UDF 0xA0u
#define ABKPT 0xA6u
#define HALT 0xC0u
#define STOP 0xE0u
#define PARK 0xE8u

static const uint16_t k_code[0xECu / 2u] = {
    /* thread */
    [0x00 / 2] = 0x2000u, 0xF3BFu, 0x8F6Fu, /*    movs r0, #0; isb  */
    0x3001u,                                /* 1: adds r0, #1       */
    0x6038u,                                /*    str r0, [r7]      */
    0xDF00u,                                /*    svc #0            */
    0x6839u, 0x4281u,                       /*    ldr r1, [r7]; cmp r1, r0 */
    0xBF18u, 0x3601u,                       /*    it ne; addne r6, #1 */
    0xE7F7u,                                /*    b 1b              */
    [SVC / 2] = 0x3401u, 0x4770u,           /* adds r4, #1; bx lr   */
    [MON / 2] = 0x3501u, 0x4770u,           /* adds r5, #1; bx lr   */
    /* HardFault's: on to the next instruction */
    [HARD / 2] = 0x3601u, 0x9A06u, 0x3202u, 0x9206u, 0x4770u,
    [UDF / 2] = 0xBF00u, 0xDE00u, 0xBF00u,  /* nop; udf #0; nop     */
    0xBE01u, 0xBF00u, 0xE7FEu,              /* bkpt #1; nop; b .    */
    [HALT / 2] = 0xBF00u, 0x6039u,          /* nop; str r1, [r7]    */
    0xBF00u, 0xBF00u, 0xE7FEu,              /* nop; nop; b .        */
    [STOP / 2] = 0x3601u, 0xBE02u, 0xE7FEu, /* adds r6, #1; bkpt #2; b . */
    [PARK / 2] = 0x3601u, 0xE7FEu,          /* adds r6, #1; b .     */
};

static uint8_t g_ram[RAM_SIZE];
static emu_bus_t g_bus;
static emu_system_t g_sys;
static armv7m_cpu_t *g_c;

static void poke(uint32_t addr, uint32_t v)
{
    g_c->access_priv = true;
    CHECK_EQ(emu_bus_write(&g_bus, addr, 4u, v), EMU_FAULT_NONE);
}

static uint32_t peek(uint32_t addr)
{
    uint32_t v = 0xDEADBEEFu;

    g_c->access_priv = true;
    CHECK_EQ(emu_bus_read(&g_bus, addr, 4u, &v), EMU_FAULT_NONE);
    return v;
}

static void vector(uint32_t exc, uint32_t to)
{
    const uint32_t v = AT(to) | 1u;

    memcpy(&g_ram[4u * exc], &v, 4u);
}

static void fresh(const char *name, bool jit, uint32_t pc)
{
    const emu_cpu_ops_t *const ops = emu_frontend_find(name);
    const emu_boot_info_t info = {.ram_base = RAM, .ram_size = RAM_SIZE};

    memset(g_ram, 0, sizeof(g_ram));
    memcpy(&g_ram[0x1000], k_code, sizeof(k_code));
    vector(3u, HARD);
    vector(6u, HARD);
    vector(11u, SVC);
    vector(12u, MON);
    memset(&g_sys, 0, sizeof(g_sys));
    emu_bus_init(&g_bus);
    CHECK(emu_bus_add_ram(&g_bus, "ram", RAM, g_ram, RAM_SIZE - 0x60u));
    CHECK(emu_system_open(&g_sys, ops, &g_bus, 1u));
    CHECK(ops->select_backend(g_sys.core[0].cpu, jit));
    emu_system_reset(&g_sys, RAM);
    emu_system_boot(&g_sys, &info);
    g_c = (armv7m_cpu_t *)g_sys.core[0].cpu;
    armv7m_dbg_debugger(g_c, false);
    g_c->vtor = RAM;
    for (uint32_t r = 0u; r < 8u; r++) {
        g_c->r[r] = 0u;
    }
    g_c->r[7] = WORD;
    g_c->r[ARMV7M_SP] = SP;
    g_c->r[ARMV7M_PC] = AT(pc);
}

static emu_run_reason_t run(uint32_t n, uint32_t *did)
{
    return emu_core_run(&g_sys.core[0], n, did);
}

/* `n` retired, at most `stride` at a time; a block may go past the end. */
static void stretch(uint32_t n, uint32_t stride)
{
    uint32_t done = 0u;

    while (done < n) {
        uint32_t did = 0u;

        if (run(n - done < stride ? n - done : stride, &did) != EMU_RUN_BUDGET || did == 0u) {
            break;
        }
        done += did;
    }
    CHECK(done >= n);
}

/* ------------------------------------------------------------------ */

/* The turns that the program has made, which is what it writes: r0 is a handler's to
 * lose where the run has stopped in one. */
static uint32_t turns(void)
{
    return peek(WORD);
}

/*
 * What DebugMonitor is to do is turned on in the middle of a run, and off again: the
 * same program, whatever the strides and the backend. A turn is ten instructions, IT and
 * what it leaves out being one each, and a step is one of them, the SVC's its handler's
 * entry as well (`step-svc`, dbg.c); and behind each are DebugMonitor's two.
 */
static void same_by_steps(const char *name, bool jit)
{
    static const uint32_t k_stride[] = {1u, 2u, 3u, 7u, 64u, 100000u};

    for (uint32_t i = 0u; i < sizeof(k_stride) / sizeof(k_stride[0]); i++) {
        uint32_t n;
        uint32_t did;

        fresh(name, jit, 0u);
        poke(SHPR2, 0x80000000u); /* under DebugMonitor */
        stretch(3000u, k_stride[i]);
        n = turns();
        CHECK(n >= 299u && n <= 301u);
        CHECK_EQ(g_c->r[5], 0u);
        CHECK(!g_c->dbg.each);

        poke(DEMCR, MON_EN | MON_STEP);
        CHECK(g_c->dbg.each);
        stretch(3000u, k_stride[i]);
        CHECK_EQ(turns() - n, 100u);
        CHECK_EQ(g_c->r[5], 1000u);
        CHECK_EQ(peek(DFSR), HALTED);

        /* A breakpoint in its place: once a turn, and then never again. */
        poke(DEMCR, MON_EN);
        poke(DFSR, 0x1Fu);
        vector(12u, HARD); /* over the ADDS there, which r6 counts for r4 */
        (void)run(20u, &did); /* out of DebugMonitor's first */
        g_c->r[5] = 0u;
        g_c->r[6] = 0u;
        n = turns();
        poke(FP_COMP1, AT(SVC) | 1u);
        poke(FP_CTRL, 3u);
        stretch(2800u, k_stride[i]); /* 14 a turn, now */
        CHECK(turns() - n >= 199u && turns() - n <= 201u);
        CHECK(g_c->r[6] >= 199u && g_c->r[6] <= 201u);
        CHECK_EQ(peek(DFSR), BKPT);
        poke(FP_CTRL, 2u);
        CHECK(!g_c->dbg.each);
        (void)run(20u, &did);
        n = g_c->r[6];
        stretch(3000u, k_stride[i]);
        CHECK_EQ(g_c->r[6], n);
        CHECK_EQ(g_c->r[5], 0u);
        CHECK_EQ(g_c->hfsr, 0u);
    }
}

/* An event of a program's own, with somebody there: it goes no further, and can. */
static void stops(const char *name, bool jit)
{
    uint32_t did;
    const bool v8 = strcmp(name, "armv7m") != 0;

    /* Nobody: a BKPT is the end. */
    fresh(name, jit, ABKPT);
    CHECK_EQ(run(100u, &did), EMU_RUN_HALTED);
    CHECK_EQ(peek(DHCSR) & 1u, 0u);

    fresh(name, jit, ABKPT);
    armv7m_dbg_debugger(g_c, true);
    CHECK_EQ(peek(DHCSR) & 1u, 1u);
    CHECK_EQ(run(100u, &did), EMU_RUN_BREAKPOINT);
    CHECK_EQ(g_c->r[ARMV7M_PC], AT(ABKPT));
    CHECK_EQ(g_c->state, EMU_STATE_RUNNING);
    CHECK_EQ(peek(DFSR), BKPT);
    g_c->r[ARMV7M_PC] += 2u;
    CHECK_EQ(run(100u, &did), EMU_RUN_BUDGET);
    CHECK_EQ(g_c->r[ARMV7M_PC], AT(ABKPT + 4u));

    /* ...and not DebugMonitor's, though that is on. */
    fresh(name, jit, ABKPT);
    armv7m_dbg_debugger(g_c, true);
    poke(DEMCR, MON_EN);
    CHECK_EQ(run(100u, &did), EMU_RUN_BREAKPOINT);
    CHECK_EQ(g_c->r[5], 0u);

    /* A comparator that the program set: before the instruction, again and again. */
    fresh(name, jit, 0u);
    armv7m_dbg_debugger(g_c, true);
    poke(FP_COMP1, AT(STORE) | 1u);
    poke(FP_CTRL, 3u);
    for (uint32_t i = 0u; i < 3u; i++) {
        CHECK_EQ(run(1000u, &did), EMU_RUN_BREAKPOINT);
        CHECK_EQ(g_c->r[ARMV7M_PC], AT(STORE));
        CHECK_EQ(g_c->r[0], 1u);
    }
    CHECK_EQ(peek(DFSR), BKPT);

    /* A vector catch, at the handler's first. */
    for (uint32_t i = 0u; i < 3u; i++) {
        fresh(name, jit, UDF);
        armv7m_dbg_debugger(g_c, true);
        poke(DEMCR, i == 0u ? VC_HARDERR : i == 1u ? VC_STATERR : 0u);
        if (i == 0u) {
            CHECK_EQ(run(100u, &did), EMU_RUN_BREAKPOINT);
            CHECK_EQ(g_c->r[ARMV7M_PC], AT(HARD));
            CHECK_EQ(g_c->r[6], 0u);
            CHECK_EQ(peek(DFSR), VCATCH);
            CHECK_EQ(run(5u, &did), EMU_RUN_BUDGET);
        } else { /* a UsageFault's, which this is not: it is not enabled */
            CHECK_EQ(run(7u, &did), EMU_RUN_BUDGET);
            CHECK_EQ(peek(DFSR), 0u);
        }
        CHECK_EQ(g_c->r[6], 1u);
    }
    fresh(name, jit, UDF);
    armv7m_dbg_debugger(g_c, true);
    poke(0xE000ED24u, 1u << 18); /* ...and is now */
    poke(DEMCR, VC_STATERR);
    CHECK_EQ(run(100u, &did), EMU_RUN_BREAKPOINT);
    CHECK_EQ(g_c->r[ARMV7M_PC], AT(HARD));
    CHECK_EQ(peek(DFSR), VCATCH);

    /* C_HALT, from the program itself: once it is made. */
    fresh(name, jit, HALT);
    armv7m_dbg_debugger(g_c, true);
    g_c->r[7] = DHCSR;
    g_c->r[1] = 0xA05F0003u;
    CHECK_EQ(run(100u, &did), EMU_RUN_BREAKPOINT);
    CHECK_EQ(g_c->r[ARMV7M_PC], AT(HALT + 4u));
    CHECK_EQ(peek(DFSR), HALTED);
    fresh(name, jit, HALT); /* and without anybody it is a write like another */
    g_c->r[7] = DHCSR;
    g_c->r[1] = 0xA05F0003u;
    CHECK_EQ(run(100u, &did), EMU_RUN_BUDGET);
    CHECK_EQ(peek(DHCSR) & 1u, 0u);
    CHECK_EQ(peek(DFSR), 0u);

    /* A watchpoint that it set, the store made. */
    fresh(name, jit, 0u);
    armv7m_dbg_debugger(g_c, true);
    poke(DEMCR, 1u << 24);
    poke(0xE0001FB0u, 0xC5ACCE55u);
    poke(DWT_COMP1, WORD);
    poke(DWT_FUNCTION1, v8 ? 5u | 1u << 4 | 2u << 10 : 6u);
    CHECK_EQ(run(1000u, &did), EMU_RUN_BREAKPOINT);
    CHECK_EQ(g_c->r[ARMV7M_PC], AT(STORE + 2u));
    CHECK_EQ(peek(WORD), 1u);
    CHECK_EQ(peek(DFSR), DWTTRAP);
    /* Once they have gone it is DebugMonitor's. */
    armv7m_dbg_debugger(g_c, false);
    poke(DEMCR, 1u << 24 | MON_EN);
    stretch(1000u, 1000u);
    CHECK(g_c->r[5] > 50u);
    CHECK(g_c->r[5] + 2u > turns() && g_c->r[5] < turns() + 2u);
}

/*
 * Which of DEMCR's bits catches which cause: each cause by itself, by setting its bit and
 * having its exception pend, against each of the bits. What the manuals' tables say of it:
 * v7-M's B1.5, "List of Armv7-M faults"; v8-M's, and VectorCatchDebug().
 */
static void catches(const char *name, bool jit)
{
    enum { MM = 4, NOCP = 5, CHK = 6, STAT = 7, BUS = 8, INT = 9, HARDERR = 10, SF = 11 };
    enum { MEMF = 13, BUSF = 14, USGF = 12, SECF = 20 }; /* SHCSR's, pending */
    static const struct {
        uint8_t bit;
        uint8_t pend;
        uint8_t by;
    } k[] = {
        {0, MEMF, MM},    {1, MEMF, MM},    {3, MEMF, INT},   {4, MEMF, INT},
        {5, MEMF, INT},   {8, BUSF, BUS},   {9, BUSF, BUS},   {10, BUSF, BUS},
        {11, BUSF, INT},  {12, BUSF, INT},  {13, BUSF, INT},  {16, USGF, STAT},
        {17, USGF, STAT}, {18, USGF, STAT}, {19, USGF, NOCP}, {20, USGF, INT},
        {24, USGF, CHK},  {25, USGF, CHK},  {32, SECF, SF}, /* whatever it was */
    };
    const bool tz = strstr(name, "-tz") != NULL;
    uint32_t did;

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        for (uint32_t vc = MM; vc <= SF; vc++) {
            if (k[i].pend == SECF && !tz) {
                continue;
            }
            fresh(name, jit, PARK);
            vector(4u, HARD);
            vector(5u, HARD);
            vector(7u, HARD);
            armv7m_dbg_debugger(g_c, true);
            poke(DEMCR, 1u << vc);
            g_c->cfsr = k[i].bit < 32u ? 1u << k[i].bit : 0u;
            poke(0xE000ED24u, 0xFu << 16 | 1u << k[i].pend);
            if (vc == k[i].by) {
                CHECK_EQ(run(1u, &did), EMU_RUN_BREAKPOINT);
                CHECK_EQ(g_c->r[ARMV7M_PC], AT(HARD));
                CHECK_EQ(peek(DFSR), VCATCH);
            } else {
                CHECK_EQ(run(1u, &did), EMU_RUN_BUDGET);
                CHECK_EQ(peek(DFSR), 0u);
            }
        }
    }
    /* HardFault's own: a fault that is one for want of its handler, and a vector that
     * cannot be read, SVCall's, past the end of the RAM. */
    for (uint32_t vc = MM; vc <= SF; vc++) {
        fresh(name, jit, UDF);
        armv7m_dbg_debugger(g_c, true);
        poke(DEMCR, 1u << vc);
        CHECK_EQ(run(5u, &did), vc == HARDERR ? EMU_RUN_BREAKPOINT : EMU_RUN_BUDGET);

        fresh(name, jit, 0u);
        memcpy(&g_ram[RAM_SIZE - 0x80u], g_ram, 0x20u);
        g_c->vtor = RAM + RAM_SIZE - 0x80u;
        armv7m_dbg_debugger(g_c, true);
        poke(DEMCR, 1u << vc);
        (void)run(20u, &did);
        CHECK_EQ(peek(HFSR) & 2u, 2u);
        /* An M33 says FORCED beside it, and both bits are its catch. */
        CHECK_EQ(peek(DFSR), vc == INT || (vc == HARDERR && (peek(HFSR) & 1u << 30) != 0u)
                                 ? VCATCH
                                 : 0u);
    }
}

/* Where DebugMonitor cannot be taken, and no more can a fault. */
static void locks_up(const char *name, bool jit)
{
    uint32_t did;

    fresh(name, jit, UDF);
    vector(3u, STOP);
    poke(DEMCR, MON_EN);
    CHECK_EQ(run(100u, &did), EMU_RUN_HALTED);
    CHECK(g_c->lockup);
    CHECK_EQ(g_c->r[6], 1u);
    CHECK_EQ(g_c->r[5], 0u);

    /* The same handler with nobody at all: the guest's end, as anywhere else. */
    fresh(name, jit, UDF);
    vector(3u, STOP);
    CHECK_EQ(run(100u, &did), EMU_RUN_HALTED);
    CHECK(!g_c->lockup);
}

/* The FPB's 0xFB0 to 0xFFC and the debug block's, as a probe reads them on an STM32F746
 * and on an RP2350; an M55's part is its manual's. */
static void says_what_it_is(const char *name, bool jit)
{
    const uint32_t core = strstr(name, "v81m") != NULL ? 2u : strstr(name, "v8m") != NULL;
    static const uint8_t k_part[3][2] = {{0x0Eu, 0xB0u}, {0x21u, 0xBDu}, {0x22u, 0xBDu}};
    uint32_t v;

    fresh(name, jit, PARK);
    for (uint32_t block = 0u; block < 2u; block++) {
        const uint32_t at = block == 0u ? 0xE0002000u : 0xE000E000u;
        const uint32_t id[12] = {
            4u,    0u, 0u,    0u, k_part[core][0] - (core == 0u ? 2u * block : 0u),
            k_part[core][1],
            0x0Bu, 0u, 0x0Du, core != 0u ? 0x90u : 0xE0u, 0x05u,
            0xB1u};

        for (uint32_t i = 0u; i < 12u; i++) {
            CHECK_EQ(peek(at + 0xFD0u + 4u * i), id[i]);
        }
        CHECK_EQ(peek(at + 0xFBCu), core == 0u   ? 0u
                                    : block == 0u ? 0x47701A03u
                                                  : 0x47702A04u);
    }
    CHECK_EQ(peek(0xE0002FCCu), 0u);
    poke(0xE0002FD0u, 0xFFFFFFFFu);
    CHECK_EQ(peek(0xE0002FD0u), 4u);

    /* FP_CTRL is written with KEY, or is not; and a word of an M7's comparator is there
     * only when it is on. */
    poke(FP_CTRL, 1u);
    CHECK_EQ(peek(FP_CTRL), 0x10000080u);
    poke(FP_CTRL, 3u);
    CHECK_EQ(peek(FP_CTRL), 0x10000081u);
    poke(FP_CTRL, 0u);
    CHECK_EQ(peek(FP_CTRL), 0x10000081u);
    for (uint32_t i = 0u; i < 8u; i++) {
        poke(0xE0002008u + 4u * i, 0x1000u + 4u * i + (i & 1u));
    }
    for (uint32_t i = 0u; i < 8u; i++) {
        CHECK_EQ(peek(0xE0002008u + 4u * i),
                 core != 0u || (i & 1u) != 0u ? 0x1000u + 4u * i + (i & 1u) : 0u);
    }
    CHECK_EQ(peek(0xE0002028u), 0u);

    /* By a program with nobody there: no key, and none of a debugger's bits. */
    poke(DHCSR, 0xA05F000Fu);
    v = peek(DHCSR);
    CHECK_EQ(v & 1u, 0u);
    poke(0xE000EDF8u, 0x12345678u); /* DCRDR */
    CHECK_EQ(peek(0xE000EDF8u), 0x12345678u);
    /* DSCSR, as a debugger reads it: a program gets nothing (tz_dbg.c). */
    CHECK_EQ(peek(0xE000EE08u), strstr(name, "-tz") != NULL ? 0x00030000u : 0u);
    poke(DEMCR, 0xFFFFFFFFu);
    CHECK_EQ(peek(DEMCR) & ~(1u << 20 | 1u << 23), /* SDME, MONPRKEY */
             core == 0u ? 0x010F07F1u : core == 1u ? 0x010F0FF1u : 0x01250FF1u);
}

static void in_state(bool secure)
{
#if ARMV8M_TZ_ANY
    g_c->secure = secure;
#else
    (void)secure;
#endif
}

/* When the core has to be made an event at a time, which is what it all costs. */
static void stands_aside(const char *name, bool jit)
{
    const bool v8 = strcmp(name, "armv7m") != 0;
    const bool tz = strstr(name, "-tz") != NULL;
    uint32_t did;

    fresh(name, jit, PARK);
    poke(DEMCR, 0xFF1u); /* catches, and nobody to catch anything for */
    CHECK(!g_c->dbg.each);
    poke(FP_CTRL, 3u);
    poke(FP_COMP1, 0x1000u); /* there and off */
    CHECK(!g_c->dbg.each);
    poke(FP_COMP1, 0x1001u); /* an M7's is a HardFault, whoever is there */
    CHECK_EQ(g_c->dbg.each, !v8);
    poke(DEMCR, MON_EN);
    CHECK(g_c->dbg.each);
    poke(FP_CTRL, 2u);
    CHECK(!g_c->dbg.each);
    poke(DEMCR, MON_STEP); /* nothing without the other */
    CHECK(!g_c->dbg.each);
    armv7m_dbg_debugger(g_c, true);
    CHECK(!g_c->dbg.each);
    poke(DEMCR, MON_EN | MON_STEP); /* nor with a debugger */
    CHECK(!g_c->dbg.each);
    poke(DEMCR, 1u); /* VC_CORERESET, which catches nothing here */
    CHECK(!g_c->dbg.each);
    for (uint32_t vc = 4u; vc <= 11u; vc++) {
        poke(DEMCR, 1u << vc);
        CHECK_EQ(g_c->dbg.each, vc < 11u || v8);
    }

    /* Once it has not, the budget that is left is run as any other, and no more of it. */
    fresh(name, jit, HALT);
    poke(FP_CTRL, 3u);
    poke(FP_COMP1, 0x1001u);
    poke(DEMCR, MON_EN);
    g_c->r[7] = FP_CTRL;
    g_c->r[1] = 2u;
    CHECK(g_c->dbg.each);
    CHECK_EQ(run(50u, &did), EMU_RUN_BUDGET);
    CHECK(!g_c->dbg.each);
    CHECK(jit ? did >= 50u : did == 50u); /* a block goes past */

    /* VC_CORERESET is no leave for DebugMonitor. */
    fresh(name, jit, ABKPT);
    poke(DEMCR, 1u);
    CHECK_EQ(run(100u, &did), EMU_RUN_HALTED);
    CHECK_EQ(g_c->r[5] + g_c->r[6], 0u);

    /* A breakpoint at what is not Thumb: the fault comes first. */
    fresh(name, jit, STORE);
    armv7m_dbg_debugger(g_c, true);
    poke(FP_COMP1, AT(STORE) | 1u);
    poke(FP_CTRL, 3u);
    g_c->xpsr &= ~ARMV7M_T;
    CHECK_EQ(run(1u, &did), EMU_RUN_BUDGET);
    CHECK_EQ(peek(0xE000ED28u), 1u << 17); /* INVSTATE */
    CHECK_EQ(peek(DFSR), 0u);

    /* C_HALT at the last of a budget: said with it, or before anything else is run. And
     * DHCSR written without it. */
    for (uint32_t i = 0u; i < 2u; i++) {
        fresh(name, jit, HALT);
        armv7m_dbg_debugger(g_c, true);
        poke(DEMCR, i != 0u ? VC_HARDERR : 0u);
        g_c->r[7] = DHCSR;
        g_c->r[1] = 0xA05F0003u;
        if (run(2u, &did) != EMU_RUN_BREAKPOINT) {
            CHECK_EQ(i, 0u);
            CHECK_EQ(run(100u, &did), EMU_RUN_BREAKPOINT);
        }
        CHECK_EQ(g_c->r[ARMV7M_PC], AT(HALT + 4u));
    }
    fresh(name, jit, HALT);
    armv7m_dbg_debugger(g_c, true);
    g_c->r[7] = DHCSR;
    g_c->r[1] = 0xA05F0001u;
    CHECK_EQ(run(50u, &did), EMU_RUN_BUDGET);
    CHECK_EQ(peek(DFSR), 0u);
    /* A debugger finds the core halted, and a program never does. */
    CHECK_EQ(peek(DHCSR) & 1u << 17, 1u << 17);
    fresh(name, jit, STORE + 4u);
    armv7m_dbg_debugger(g_c, true);
    g_c->r[7] = DHCSR;
    CHECK_EQ(run(1u, &did), EMU_RUN_BUDGET);
    CHECK_EQ(g_c->r[1] & (1u << 17 | 1u), 1u);

    /* One that comes finds what the program has set; and a reset leaves no stop behind. */
    fresh(name, jit, HALT);
    poke(FP_COMP1, AT(HALT + 4u) | 1u);
    poke(FP_CTRL, 3u);
    armv7m_dbg_debugger(g_c, true);
    CHECK_EQ(run(50u, &did), EMU_RUN_BREAKPOINT);
    poke(DHCSR, 0xA05F0003u);
    armv7m_dbg_reset(g_c, false);
    poke(FP_CTRL, 2u);
    CHECK_EQ(run(1u, &did), EMU_RUN_BUDGET);

    /* Whose DebugMonitor is, for as long as it is active or pending. */
    fresh(name, jit, PARK);
    for (uint32_t i = 0u; i < 2u && tz; i++) {
        uint32_t *const held = i == 0u ? &g_c->active[0] : &g_c->pending[0];

        poke(0xE000EE04u, 0u); /* DAUTHCTRL */
        g_c->dbg.sdme = true;  /* as an event's pending keeps it */
        CHECK_EQ(peek(DEMCR) & 1u << 20, 1u << 20);
        *held |= 1u << 12;
        poke(0xE000EE04u, 1u);
        CHECK_EQ(peek(DEMCR) & 1u << 20, 1u << 20);
        *held &= ~(1u << 12);
        CHECK_EQ(peek(DEMCR) & 1u << 20, 0u);
        in_state(false);
        CHECK_EQ(peek(0xE000EE08u), 0x00020000u); /* DSCSR: and whose the core is */
        in_state(true);
    }
    CHECK(v8 || peek(0xE000EFB8u) == 0u); /* DAUTHSTATUS, where there is none */

    /* Whether the Secure state is traced: where it may be debugged, or where DAUTHCTRL's
     * SPNIDENSEL does not take that away, or INTSPNIDEN gives it back. */
    for (uint32_t d = 0u; d < 16u; d++) {
        g_c->dbg.dauth = d;
        CHECK_EQ(armv7m_dbg_blind(g_c), tz && (d & 3u) == 1u && (d & 12u) == 4u);
        in_state(false);
        CHECK(!armv7m_dbg_blind(g_c));
        in_state(true);
    }
    g_c->dbg.dauth = 0u;
}

/* What a reset takes back, and the debugger that it does not. */
static void resets(const char *name, bool jit)
{
    fresh(name, jit, 0u);
    armv7m_dbg_debugger(g_c, true);
    poke(DEMCR, MON_EN | VC_HARDERR);
    poke(FP_COMP1, 0x1235u);
    poke(FP_CTRL, 3u);
    emu_system_reset(&g_sys, RAM);
    CHECK_EQ(peek(DEMCR) & ~(1u << 20), 0u); /* but for SDME */
    CHECK_EQ(peek(FP_COMP1), 0u);
    CHECK_EQ(peek(FP_CTRL), 0x10000080u);
    CHECK_EQ(peek(DHCSR) & 1u, 1u);
    CHECK_EQ(peek(DFSR), 0u);
}

/* A counter's overflow, on the instruction that it is of. */
static void overflows(const char *name, bool jit)
{
    static const uint32_t k_stride[] = {1u, 5u, 100000u};
    uint32_t at[3];

    for (uint32_t i = 0u; i < 3u; i++) {
        fresh(name, jit, 0u);
        vector(12u, PARK);
        poke(DEMCR, 1u << 24 | MON_EN);
        poke(0xE0003400u, 8u);              /* INST_RETIRED */
        poke(0xE0003000u, 0x10000u - 2000u);
        poke(0xE0003C40u, 1u);              /* its interrupt */
        poke(0xE0003C00u, 1u);
        poke(0xE0003E04u, 1u);
        for (uint32_t n = 0u; n < 5000u && g_c->r[6] == 0u; n++) {
            uint32_t did;

            (void)run(k_stride[i], &did);
        }
        CHECK_EQ(g_c->r[6], 1u);
        CHECK_EQ(peek(DFSR) & 0x20u, 0x20u);
        at[i] = turns();
        CHECK(at[i] >= 199u && at[i] <= 201u);
    }
    CHECK_EQ(at[0], at[1]);
    CHECK_EQ(at[0], at[2]);
}

void test_armvm_debug(void)
{
    static const char *const k_name[] = {"armv7m", "armv8m", "armv8m-tz", "armv81m",
                                         "armv81m-tz"};
    bool any = false;

    for (uint32_t i = 0u; i < sizeof(k_name) / sizeof(k_name[0]); i++) {
        if (emu_frontend_find(k_name[i]) == NULL) {
            continue;
        }
        any = true;
        for (uint32_t jit = 0u; jit < (EMU_HAVE_JIT ? 2u : 1u); jit++) {
            same_by_steps(k_name[i], jit != 0u);
            stops(k_name[i], jit != 0u);
            catches(k_name[i], jit != 0u);
            locks_up(k_name[i], jit != 0u);
            resets(k_name[i], jit != 0u);
            stands_aside(k_name[i], jit != 0u);
            says_what_it_is(k_name[i], jit != 0u);
            if (i >= 3u) {
                overflows(k_name[i], jit != 0u);
            }
        }
        (void)emu_frontend_find(k_name[i])->select_backend(g_sys.core[0].cpu, false);
    }
    CHECK(any);
}

#else
void test_armvm_debug(void)
{
}
#endif
