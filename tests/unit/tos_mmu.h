/* SPDX-License-Identifier: Apache-2.0 */
/*
 * tos_mmu.h - the 68030's table of translations as TOS 3 and TOS 4 make it,
 * at 000700, a program written over it, and `--machine mmu=off`: for the
 * tests of the TT and of the Falcon, whose `c`, `g_ram`, `g_rom`, `put32`,
 * `fresh` and `run_insns` it takes.
 */
#ifndef TOS_MMU_H
#define TOS_MMU_H

/* CRP and TC as TOS 4.04 writes them: three levels of sixteen, a page of a
 * megabyte at the last. */
#define TOS_TABLE 0x700u
#define TOS_CRP ((uint64_t)0x80000002u << 32 | TOS_TABLE)
#define TOS_TC 0x80F04445u

static void tos_table(void)
{
    for (uint32_t i = 0u; i < 16u; i++) {
        put32(&g_ram[TOS_TABLE + 4u * i], i << 28 | 1u);
        put32(&g_ram[TOS_TABLE + 0x40u + 4u * i], i << 24 | 1u);
        put32(&g_ram[TOS_TABLE + 0x80u + 4u * i], i << 20 | 1u);
    }
    put32(&g_ram[TOS_TABLE], (TOS_TABLE + 0x40u) | 2u);
    put32(&g_ram[TOS_TABLE + 0x40u], (TOS_TABLE + 0x80u) | 2u);
    CHECK(m68030_mmu_set(c, 0x4C00u, TOS_CRP));
    CHECK(m68030_mmu_set(c, 0x4000u, TOS_TC));
    CHECK_EQ(m68030_mmu_get(c, 0x4000u), TOS_TC);
}

static void test_mmu_option(void)
{
    static const struct {
        const char *options;
        bool on;
    } k[] = {{NULL, true}, {"mmu=off", false}, {"mmu=on", true}, {"mmu=off", false},
             {NULL, true}};

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const uint32_t loop = (fresh(k[i].options), c->pc);

        tos_table();
        CHECK_EQ(c->ext.mapped, k[i].on);
        run_insns(4u);
        CHECK_EQ(c->state, EMU_STATE_RUNNING);
        CHECK_EQ(c->pc, loop);

        /* a program there: what is known of the pages it does not ask again */
        memset(&g_ram[TOS_TABLE], 0, 0x100u);
        run_insns(4u);
        CHECK_EQ(c->state, EMU_STATE_RUNNING);
        /* and once that is lost */
        m68030_mmu_flush(&c->ext.mmu);
        m68020_code_moved(&c->ext);
        run_insns(4u);
        CHECK_EQ(c->state, k[i].on ? EMU_STATE_HALTED : EMU_STATE_RUNNING);
        if (k[i].on) {
            CHECK(strstr(c->halt_why, "--machine mmu=off") != NULL);
        }
    }

    /* a stack where there is a page, and no memory, is another matter */
    fresh(NULL);
    tos_table();
    c->r[M68K_SP] = 0xF08000u;
    c->r[8] = 0xF08000u;
    g_rom[LOOP] = 0x4Au; /* tst.w (%a0) */
    g_rom[LOOP + 1u] = 0x50u;
    run_insns(1u);
    CHECK_EQ(c->state, EMU_STATE_HALTED);
    CHECK(strcmp(c->halt_why, "a bus or address error while taking one") == 0);

    CHECK(!switch_on(6u * MB, "mmu="));
    CHECK(!switch_on(6u * MB, "mmu=no"));
}

#endif /* TOS_MMU_H */
