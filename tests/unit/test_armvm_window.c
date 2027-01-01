/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_armvm_window.c - the memory a Cortex-M's translated code reaches
 * without a call, which no output shows: an access by the helper is as
 * right and only slower.
 *
 * So it is asked by where the bytes go. A block is made with the address its
 * window had then; the bus is then given other memory there. A helper asks
 * the bus and writes to that, translated code goes on with the first. Both
 * ways are asked, since a test that only ever finds one cannot tell.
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

#define WIN_ROM 0x08000000u
#define WIN_SP 0x3000u /* from the RAM's first byte */
#define WIN_WORD ((WIN_SP + 4u) / 4u)
#define WIN_RUN 4000u

static uint32_t g_win_ram[2][0x1000];

/* loop: str r1, [sp, #4]; ldr r2, [sp, #4]; adds r1, #1; b loop */
static const uint16_t k_win_code[8] = {0x9101u, 0x9A01u, 0x3101u, 0xE7FBu,
                                       0xBF00u, 0xBF00u, 0xBF00u, 0xBF00u};

/* The stores that the second half of a run made to the memory it was made
 * with, and those that went by the bus: one is all of them. */
static void win_run(const char *name, uint32_t base, bool jit, bool mpu)
{
    static emu_bus_t bus;
    static emu_system_t sys;
    const emu_cpu_ops_t *const ops = emu_frontend_find(name);
    const emu_boot_info_t info = {.ram_base = base, .ram_size = sizeof(g_win_ram[0])};
    armv7m_cpu_t *c;
    uint32_t n = 0u;
    uint32_t half;

    memset(g_win_ram, 0, sizeof(g_win_ram));
    memset(&sys, 0, sizeof(sys));
    emu_bus_init(&bus);
    CHECK(emu_bus_add_rom(&bus, "rom", WIN_ROM, k_win_code, sizeof(k_win_code)));
    CHECK(emu_bus_add_ram(&bus, "ram", base, g_win_ram[0], sizeof(g_win_ram[0])));
    CHECK(emu_system_open(&sys, ops, &bus, 1u));
    CHECK(ops->select_backend(sys.core[0].cpu, jit));
    emu_system_reset(&sys, WIN_ROM);
    emu_system_boot(&sys, &info);
    c = (armv7m_cpu_t *)sys.core[0].cpu;
    c->r[ARMV7M_SP] = base + WIN_SP;
    c->r[ARMV7M_PC] = WIN_ROM;
    if (mpu) { /* on, and nothing refused: PRIVDEFENA */
        c->access_priv = true;
        CHECK_EQ(emu_bus_write(&bus, 0xE000ED94u, 4u, 5u), EMU_FAULT_NONE);
        CHECK_EQ(c->mpu_ctrl, 5u);
    }

    (void)emu_core_run(&sys.core[0], WIN_RUN, &n);
    CHECK(n >= WIN_RUN);
    half = g_win_ram[0][WIN_WORD];
    CHECK(half >= WIN_RUN / 4u - 1u);
    CHECK_EQ(g_win_ram[1][WIN_WORD], 0u);

    /* The bus made again over the other memory: it has copies of its own. */
    emu_bus_init(&bus);
    CHECK(emu_bus_add_rom(&bus, "rom", WIN_ROM, k_win_code, sizeof(k_win_code)));
    CHECK(emu_bus_add_ram(&bus, "ram", base, g_win_ram[1], sizeof(g_win_ram[1])));
    (void)emu_core_run(&sys.core[0], WIN_RUN, &n);

    const bool inlined = g_win_ram[1][WIN_WORD] == 0u && g_win_ram[0][WIN_WORD] > half;
    const bool called = g_win_ram[1][WIN_WORD] > half && g_win_ram[0][WIN_WORD] == half;

    if (inlined != (jit && !mpu) || called == inlined) {
        fprintf(stderr, "  window: %s, ram %08x, jit %d, mpu %d: %u and %u\n", name,
                (unsigned)base, (int)jit, (int)mpu, (unsigned)g_win_ram[0][WIN_WORD],
                (unsigned)g_win_ram[1][WIN_WORD]);
    }
    CHECK_EQ(inlined, jit && !mpu);
    CHECK_EQ(called, !inlined);
}

void test_armvm_window(void)
{
    static const char *const k_names[] = {"armv7m",  "armv8m",     "armv8m-tz",
                                          "armv81m", "armv81m-tz", "armv6m"};
    /* an M7's ITCM, memory above it, and where every guest here has its own */
    static const uint32_t k_base[] = {0u, 0x00010000u, 0x20000000u};
    unsigned ran = 0u;

    for (unsigned i = 0u; i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        if (emu_frontend_find(k_names[i]) == NULL) {
            continue;
        }
        for (unsigned k = 0u; k < sizeof(k_base) / sizeof(k_base[0]); k++) {
            win_run(k_names[i], k_base[k], false, false);
#if EMU_HAVE_JIT
            win_run(k_names[i], k_base[k], true, false);
            win_run(k_names[i], k_base[k], true, true);
#endif
        }
        ran++;
    }
    CHECK(ran > 0u);
}
