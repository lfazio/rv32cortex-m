/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tz_idau.c - the Security Extension's suite, for a part with an attribution
 * unit of its own beside the SAU: the RP2350's, whose map is in its datasheet
 * (10.2.2). What TT says of an address, and what becomes of an access to it
 * and of an instruction there.
 *
 * Of an access only SFSR is logged: behind these addresses the part has its
 * boot ROM and its peripherals, and the emulator nothing, so what is read, and
 * the bus error, are not the question.
 */
#include "tz_ask.h"

enum { U_OFF, U_NONE, U_NS, U_NSC, U_TWO, U_N };

/* The SAU's answer for the 32 bytes at `addr`, by region 7 and region 6. Not
 * SAU_CTRL.ALLNS: the program that asks would be Non-secure memory. */
static void unit(uint32_t how, uint32_t addr)
{
    SAU_CTRL = 0u;
    for (uint32_t r = 6u; r < 8u; r++) {
        const uint32_t on = how == U_NS || how == U_NSC ? r == 7u : how == U_TWO;

        SAU_RNR = r;
        SAU_RBAR = addr & ~0x1Fu;
        SAU_RLAR = (addr & ~0x1Fu) | (how == U_NSC ? 2u : 0u) | on;
    }
    SAU_CTRL = how == U_OFF ? 0u : 1u;
    barrier();
}

static uint32_t whose(uint32_t addr)
{
    uint32_t v;

    __asm__ volatile("tt %0, %1" : "=r"(v) : "r"(addr));
    return v;
}

static void t_attributes(void)
{
    static const uint32_t k_at[] = {
        0x00000000u, 0x000042FFu, 0x00004300u, 0x00007DFFu, 0x00007E00u,
        0x00007FFFu, 0x00008000u, 0x0800C300u, 0x0FFFFE00u, 0x0FFFFFFFu,
        0x10000000u, 0x1FFFFFFFu, 0x20081FFFu, 0x20082000u, 0x30000000u,
        0x3FFFFFFFu, 0x40000000u, 0x4FFFFFFFu, 0x50000000u, 0x5FFFFFFFu,
        0x60000000u, 0x80000000u, 0xA0000000u, 0xCFFFFFFFu, 0xD0000000u,
        0xDFFFFFFFu, 0xE0000000u, 0xE0003000u, 0xE0100000u, 0xEFFFFFFFu,
        0xF0000000u, 0xFFFFFFFFu};

    clean_all();
    for (uint32_t i = 0u; i < sizeof(k_at) / sizeof(k_at[0]); i++) {
        logv(k_at[i]);
        for (uint32_t u = 0u; u < U_N; u++) {
            unit(u, k_at[i]);
            logv(whose(k_at[i])); /* the unit's region number and all */
        }
        emit("tz-idau-tt");
    }
    /* Secure or not: each 32 bytes of the boot ROM, each megabyte. */
    for (uint32_t u = U_NONE; u <= U_NS; u++) {
        for (uint32_t w = 0u; w < 32u; w++) {
            uint32_t s = 0u;

            for (uint32_t b = 0u; b < 32u; b++) {
                const uint32_t at = (32u * w + b) << 5;

                unit(u, at);
                s |= ((whose(at) >> 22) & 1u) << b;
            }
            logv(s);
        }
        emit("tz-idau-rom");
        for (uint32_t w = 0u; w < 128u; w++) {
            uint32_t s = 0u;

            for (uint32_t b = 0u; b < 32u; b++) {
                const uint32_t at = ((32u * w + b) << 20) | 0xFFFE0u;

                unit(u, at);
                s |= ((whose(at) >> 22) & 1u) << b;
            }
            logv(s);
        }
        emit("tz-idau-map");
    }
    unit(U_NONE, 0u);
}

#define ALL ((1u << U_NONE) | (1u << U_NS) | (1u << U_NSC) | (1u << U_TWO))

/* One instruction that goes to `at`, in each state and under each of `units`:
 * what SFSR has to say. */
static void went(const char *name, uint32_t at, const uint16_t insn,
                 uint32_t units)
{
    logv(at);
    for (uint32_t u = U_NONE; u <= U_TWO; u++) {
        if (((units >> u) & 1u) == 0u) {
            continue;
        }
        for (uint32_t bg = S_PSP; bg <= NS_PSP; bg += 2u) {
            const uint32_t n = ns_nlog;
            uint32_t why;

            clean_all();
            unit(u, at);
            code(bg, &insn, 1u);
            (bg < NS_MSP ? s_in : ns_in)[3] = at;
            step(ALWAYS, ACT_SKIP, 0u, 0u);
            run(bg);
            why = SFSR;
            ns_nlog = n;
            logv(why);
            logv((why & 0x40u) != 0u ? SFAR : 0u);
        }
    }
    unit(U_NONE, 0u);
    emit(name);
}

static void t_accesses(void)
{
    static const uint32_t k_data[] = {
        0x00000010u, 0x00004310u, 0x00007E10u, 0x00008010u, 0x0000FE10u,
        0x0FFFFFF0u, 0x30000000u, 0x40000000u, 0x60000000u, 0xD0000000u};
    /* Where this board's ROM has a BX LR, two in each of its three parts, and
     * the mirror of each, where the bus has nothing. Of memory with gates
     * that is no SG the Non-secure state is told so, which is another
     * question (tz_exc.c), and not where there is nothing to read. */
#define NO_GATE (ALL & ~(1u << U_NSC))
#define NO_GATES ((1u << U_NONE) | (1u << U_TWO))
    static const struct {
        uint32_t at, units;
    } k_code[] = {{0x0000008Au, ALL},      {0x00004228u, ALL},
                  {0x000044A2u, NO_GATE},  {0x000057B8u, NO_GATE},
                  {0x00007F2Cu, NO_GATES}, {0x00007FFAu, NO_GATES},
                  {0x0000808Au, ALL},      {0x0000C4A2u, ALL},
                  {0x0000FF2Cu, ALL},      {0x0400C300u, ALL},
                  /* an end of each, and what begins there */
                  {0x0000C2FCu, ALL},      {0x0000C300u, ALL},
                  {0x0000FDFCu, ALL},      {0x0000FE00u, ALL},
                  {0x0000FFFCu, ALL},      {0x00010000u, ALL}};

    for (uint32_t i = 0u; i < sizeof(k_data) / sizeof(k_data[0]); i++) {
        went("tz-idau-read", k_data[i], LDR_R2_R3, ALL);
    }
    for (uint32_t i = 0u; i < sizeof(k_code) / sizeof(k_code[0]); i++) {
        went("tz-idau-run", k_code[i].at | 1u, BLX_R3, k_code[i].units);
    }
}

void ask_idau(void)
{
    t_attributes();
    t_accesses();
}
