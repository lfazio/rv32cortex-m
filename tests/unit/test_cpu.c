/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_cpu.c - the frontend contract, for every frontend compiled in.
 *
 * The other files here test one frontend each. What belongs in this one
 * is a property the contract states about *all* of them, where the
 * defect is a frontend that did not hear about it.
 */

#include "tests.h"

#include "emu/emu_bus.h"
#include "emu/emu_cpu.h"

#include <stdio.h>
#include <string.h>

/*
 * A core that has done nothing has not faulted.
 *
 * `emu_cpu_status_t` grew `faulted`, `fault_pc` and `fault_insn` for a
 * frontend that halts on an instruction it cannot execute, with the
 * contract saying everyone else "leaves them clear". The callers pass a
 * stack variable, and two of the four frontends assigned only the
 * members they had always assigned -- so every RV32 run was reported as
 * stopping on an instruction it could not execute, at a pc that was
 * whatever the stack held.
 *
 * The struct is poisoned first because that is the bug: zero-initialised
 * storage passes against it, and so did every run where the stack
 * happened to hold a zero in that byte.
 */
static void test_status_starts_clear(void)
{
    static emu_bus_t bus;

    for (const emu_cpu_ops_t *const *p = emu_frontends; *p != NULL; p++) {
        emu_core_t core;
        emu_cpu_status_t st;

        emu_bus_init(&bus);
        if (!emu_core_open(&core, *p, &bus, 0u)) {
            CHECK(false);
            continue;
        }

        memset(&st, 0xA5, sizeof(st));
        emu_core_status(&core, &st);

        CHECK(!st.faulted);
        CHECK_EQ(st.fault_pc, 0u);
        CHECK_EQ(st.fault_insn, 0u);
        CHECK(st.fault_why == NULL);
        /* And it really did answer: the name is the frontend's own. */
        CHECK(st.backend != NULL);
    }
}

/*
 * A frontend's devices fit its share of the bus's region table
 * (CMakeLists.txt, _regions_<frontend>), the TCM its guest map asks
 * emu_build_address_space for included. A full table fails at start-up,
 * as "could not bring the cores up", and on a board, where no test runs:
 * each board asserts its own share at compile time (BOARD_REGIONS_FIT),
 * and this holds the frontends to theirs -- each to its own, not to the
 * build's largest, or with G4MH compiled in every other frontend would
 * have G4MH's 26 and the check would hold nothing. A frontend with no
 * term has a share of 0.
 */
static unsigned region_share(const char *name)
{
    static const struct {
        const char *name;
        unsigned share;
    } k_shares[] = {
        {"rv32", EMU_REGIONS_RV32},
        {"g4mh", EMU_REGIONS_G4MH},
        {"ppc", EMU_REGIONS_PPC},
        {"armv7m", EMU_REGIONS_ARMV7M},
        {"armv8m", EMU_REGIONS_ARMV8M},
        {"armv8m-tz", EMU_REGIONS_ARMV8M_TZ},
        {"armv81m", EMU_REGIONS_ARMV81M},
        {"armv81m-tz", EMU_REGIONS_ARMV81M_TZ},
        {"armv6m", EMU_REGIONS_ARMV6M},
        {"m68k", EMU_REGIONS_M68K},
        {"m68020", EMU_REGIONS_M68K},
        {"m68030", EMU_REGIONS_M68K},
        {"m68040", EMU_REGIONS_M68K},
        {"atari-st", EMU_REGIONS_M68K},
        {"atari-tt", EMU_REGIONS_M68K},
        {"atari-falcon", EMU_REGIONS_M68K},
        {"amiga", EMU_REGIONS_M68K},
    };

    for (unsigned i = 0; i < sizeof(k_shares) / sizeof(k_shares[0]); i++) {
        if (strcmp(name, k_shares[i].name) == 0) {
            return k_shares[i].share;
        }
    }
    return 0u;
}

static void test_devices_fit_their_share(void)
{
    static emu_bus_t buses[EMU_MAX_CORES];
    static emu_system_t sys;

    for (const emu_cpu_ops_t *const *p = emu_frontends; *p != NULL; p++) {
        const emu_cpu_ops_t *const ops = *p;
        const unsigned share = region_share(ops->name);
        const unsigned tcm =
            (ops->guest_map != NULL && ops->guest_map->tcm_size != 0u) ? 1u : 0u;

        for (unsigned i = 0; i < EMU_MAX_CORES; i++) {
            emu_bus_init(&buses[i]);
        }
        if (!emu_system_open(&sys, ops, buses, 0u)) {
            CHECK(false);
            continue;
        }
        for (unsigned i = 0; i < sys.ncores; i++) {
            const unsigned n = emu_bus_region_count(&buses[i]) + tcm;

            if (n > share) {
                printf("  %s, core %u: %u regions, its share %u\n", ops->name, i, n,
                       share);
            }
            CHECK(n <= share);
            /* And the build's table holds the largest share. */
            CHECK(share <= EMU_REGIONS_FRONTEND);
        }
    }
}

void test_cpu(void)
{
    test_status_starts_clear();
    test_devices_fit_their_share();
}
