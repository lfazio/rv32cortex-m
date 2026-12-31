/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_rv_harts.c - what harts share: reservations, the CLINT, the APLIC,
 * and what a hart owes the others.
 *
 * tests/guest/smp.c asks most of this of the whole emulator. Here is what a
 * guest cannot see -- a byte left up costs every hart time and changes no
 * answer -- and what it does not reach: the end of the address space, a
 * device's registers of harts there are not, each kind of vector store.
 */
#include "tests.h"

#include "rv32/rv_aplic.h"
#include "rv32/rv_backend.h"
#include "rv32/rv_clint.h"
#include "rv32/rv_csr.h"
#include "rv32/rv_decode.h"
#include "rv32/rv_hart.h"
#include "rv32/rv_jit.h"

#include "emu/emu_bus.h"
#include "emu/emu_cpu.h"
#if EMU_HAVE_JIT
#include "emu/emu_ir.h"
#endif

#include <string.h>

#if RV_HART_COUNT > 1u

#define RAM 0x80000000u
#define N 2u /* the harts here, of the RV_HART_COUNT there may be */

#if EMU_HAVE_JIT
extern const emu_ir_frontend_t rv_ir_frontend;
#endif

static struct {
    emu_bus_t bus[N];
    rv_hart_t h[N];
    rv_clint_t clint;
    rv_aplic_t aplic;
    uint32_t ram[0x1000];
} s;

static void build(void)
{
    const emu_region_t r = {.base = RAM,
                            .size = sizeof(s.ram),
                            .host = s.ram,
                            .name = "ram",
                            .kind = EMU_MEM_RAM,
                            .perm = EMU_PERM_RWX,
                            .widths = EMU_WANY};

    memset(&s, 0, sizeof(s));
    for (unsigned k = 0u; k < N; k++) {
        emu_bus_init(&s.bus[k]);
        CHECK(emu_bus_add(&s.bus[k], &r));
        rv_hart_init(&s.h[k], &s.bus[k], k);
        rv_hart_join(&s.h[k]);
    }
    for (unsigned k = 0u; k < N; k++) {
        rv_hart_reset(&s.h[k], RAM);
    }
}

static void step(unsigned k, uint32_t insn)
{
    uint32_t ran = 0u;

    s.ram[0x3F0u + k] = insn;
    s.h[k].pc = RAM + 4u * (0x3F0u + k);
    (void)rv_backend_interp.run((emu_cpu_t *)&s.h[k], 1u, &ran);
}

#if RV_EXT_A
#define LR(rd, rs1) (0x1000202Fu | ((rd) << 7) | ((rs1) << 15))
#define SC(rd, rs1, rs2) (0x1800202Fu | ((rd) << 7) | ((rs1) << 15) | ((rs2) << 20))
#define WFI 0x10500073u
#define WRS_NTO 0x00D00073u

static void hold(unsigned k, uint32_t at)
{
    s.h[k].x[10] = at;
    step(k, LR(11u, 10u));
    CHECK(s.h[k].resv_valid);
}

/* Both bytes say what is so: that some hart holds one, or that none does. */
static void guards(bool any)
{
    CHECK_EQ(s.h[0].resv_guard, any ? 1u : 0u);
    CHECK_EQ(s.h[1].resv_guard, any ? 1u : 0u);
}

static void test_guard(void)
{
    const uint32_t at = RAM + 0x100u;

    build();
    guards(false);
    hold(1u, at);
    guards(true);
    s.h[1].x[12] = 7u;
    step(1u, SC(13u, 10u, 12u));
    CHECK_EQ(s.h[1].x[13], 0u);
    CHECK_EQ(s.ram[0x40], 7u);
    guards(false);

    /* Two of them, and one ends. */
    hold(0u, at);
    hold(1u, at + 4u);
    CHECK_EQ(rv_hart_store(&s.h[0], at + 4u, 4u, 1u), RV_EXC_NONE);
    CHECK(s.h[0].resv_valid);
    CHECK(!s.h[1].resv_valid);
    guards(true);
    CHECK_EQ(rv_hart_store(&s.h[1], at, 1u, 1u), RV_EXC_NONE);
    guards(false);

    /* A trap, a sleep and a reset each give it up. */
    hold(1u, at);
    rv_hart_trap(&s.h[1], RV_EXC_ILLEGAL_INSN, 0u);
    guards(false);
    hold(1u, at);
    step(1u, WFI);
    CHECK_EQ(s.h[1].state, EMU_STATE_WFI);
    guards(false);
    build();
    hold(1u, at);
    rv_hart_reset(&s.h[1], RAM);
    guards(false);

#if RV_EXT_ZAWRS
    /* But the sleep that waits for it: awake once it has gone. */
    build();
    hold(1u, at);
    step(1u, WRS_NTO);
    CHECK_EQ(s.h[1].state, EMU_STATE_WFI);
    CHECK(s.h[1].resv_valid);
    CHECK(!rv_hart_wfi_wake(&s.h[1]));
    CHECK_EQ(rv_hart_store(&s.h[0], at - 4u, 4u, 1u), RV_EXC_NONE);
    CHECK(!rv_hart_wfi_wake(&s.h[1]));
    CHECK_EQ(rv_hart_store(&s.h[0], at + 2u, 2u, 1u), RV_EXC_NONE);
    CHECK(rv_hart_wfi_wake(&s.h[1]));
#endif

    /* A hart of nobody's -- a test's own -- breaks nothing but its own. */
    static rv_hart_t alone;

    build();
    hold(1u, at);
    rv_hart_init(&alone, &s.bus[0], 0u);
    rv_hart_reset(&alone, RAM);
    CHECK(s.h[1].resv_valid);
    CHECK_EQ(alone.resv_guard, 0u);
    CHECK_EQ(rv_hart_store(&alone, at, 4u, 1u), RV_EXC_NONE);
    CHECK(s.h[1].resv_valid);
}

/* Which words a store of `size` at an address reaches: every pair. */
static void test_ranges(void)
{
    static const uint32_t k_at[] = {0u, 4u, 0x200u, 0xFFFFFFF8u, 0xFFFFFFFCu};

    for (unsigned a = 0u; a < 5u; a++) {
        for (int32_t off = -20; off < 24; off++) {
            for (uint32_t size = 1u; size <= 16u; size++) {
                const uint32_t from = k_at[a] + (uint32_t)off;
                bool hit = false;

                for (uint32_t i = 0u; i < size; i++) {
                    hit = hit || ((from + i) & ~3u) == k_at[a];
                }
                for (unsigned own = 0u; own < 2u; own++) {
                    build();
                    for (unsigned k = 0u; k < N; k++) {
                        s.h[k].resv_addr = k_at[a];
                        s.h[k].resv_valid = true;
                        s.h[k].resv_guard = 1u;
                    }
                    rv_resv_break(&s.h[0], from, size, own != 0u);
                    CHECK_EQ(s.h[1].resv_valid ? 1u : 0u, hit ? 0u : 1u);
                    CHECK_EQ(s.h[0].resv_valid ? 1u : 0u, hit && own != 0u ? 0u : 1u);
                }
            }
        }
    }
}

/* A store of two halves, over two words, breaks either's. */
static void test_misaligned(void)
{
#if RV_MISALIGNED_OK
    for (uint32_t off = 1u; off < 4u; off++) {
        for (unsigned second = 0u; second < 2u; second++) {
            build();
            hold(1u, RAM + 0x100u + 4u * second);
            CHECK_EQ(rv_hart_store(&s.h[0], RAM + 0x100u + off, 4u, 1u), RV_EXC_NONE);
            CHECK(!s.h[1].resv_valid);
            guards(false);
        }
    }
#endif
}

#if RV_EXT_ZVE32X
/* vse32.v, vsse32.v and vsuxei32.v of v8, by another hart than who holds. */
static void test_vector_stores(void)
{
    static const uint32_t k_insn[] = {
        0x02056427u, /* vse32.v v8, (a0) */
        0x0AB56427u, /* vsse32.v v8, (a0), a1 */
        0x06C56427u, /* vsuxei32.v v8, (a0), v12 */
    };

    for (unsigned i = 0u; i < 3u; i++) {
        for (uint32_t w = 0u; w < 6u; w++) {
            build();
            s.h[0].mstatus |= MSTATUS_VS_MASK;
            step(0u, 0xCD027057u); /* vsetivli zero, 4, e32, m1, ta, ma */
            CHECK_EQ(s.h[0].vl, 4u);
            for (uint32_t e = 0u; e < 4u; e++) {
                const uint32_t at = 4u * e;

                memcpy((uint8_t *)s.h[0].v + 12u * RV_VLENB + 4u * e, &at, 4u);
            }
            hold(1u, RAM + 0x100u + 4u * w);
            s.h[0].x[10] = RAM + 0x104u; /* words 1 to 4 */
            s.h[0].x[11] = 4u;
            step(0u, k_insn[i]);
            CHECK_EQ(s.h[0].mcause, 0u);
            CHECK_EQ(s.h[1].resv_valid ? 1u : 0u, (w >= 1u && w <= 4u) ? 0u : 1u);
        }
    }
}
#endif
#endif /* RV_EXT_A */

/* ------------------------------------------------------------------ */
/* The CLINT                                                           */
/* ------------------------------------------------------------------ */

static uint32_t rd(const emu_dev_ops_t *ops, void *dev, uint32_t off)
{
    uint32_t v = 0xDEADBEEFu;

    CHECK_EQ(ops->read(dev, off, 4u, &v), EMU_FAULT_NONE);
    return v;
}

static void wr(const emu_dev_ops_t *ops, void *dev, uint32_t off, uint32_t v)
{
    CHECK_EQ(ops->write(dev, off, 4u, v), EMU_FAULT_NONE);
}

static void test_clint_harts(void)
{
    build();
    rv_clint_init(&s.clint, &s.h[0]);
    rv_clint_add_hart(&s.clint, 1u, &s.h[1]);
    rv_clint_add_hart(&s.clint, RV_HART_COUNT, &s.h[1]); /* none: ignored */

    for (uint32_t k = 0u; k < 6u; k++) {
        wr(&rv_clint_ops, &s.clint, 4u * k, 0xFFFFFFFFu);
        CHECK_EQ(rd(&rv_clint_ops, &s.clint, 4u * k), k < N ? 1u : 0u);
        for (uint32_t j = 0u; j < N; j++) {
            CHECK_EQ(s.h[j].mip, j == k ? MIP_MSIP : 0u);
        }
        wr(&rv_clint_ops, &s.clint, 4u * k, 0u);
        CHECK_EQ(s.h[0].mip | s.h[1].mip, 0u);
    }

    /* Each its own time: one's reached and not the other's, both ways. */
    for (uint32_t k = 0u; k < N; k++) {
        rv_clint_set_time(&s.clint, 0x5000000FFull);
        wr(&rv_clint_ops, &s.clint, 0x4000u + 8u * k, 0x100u);
        CHECK_EQ(s.h[k].mip, 0u); /* its high half is as it was, all ones */
        wr(&rv_clint_ops, &s.clint, 0x4004u + 8u * k, 5u);
        CHECK_EQ(rd(&rv_clint_ops, &s.clint, 0x4000u + 8u * k), 0x100u);
        CHECK_EQ(rd(&rv_clint_ops, &s.clint, 0x4004u + 8u * k), 5u);
        CHECK_EQ(s.h[k].mip, 0u);
        rv_clint_advance(&s.clint, 1u);
        CHECK_EQ(s.h[k].mip, MIP_MTIP);
        CHECK_EQ(s.h[1u - k].mip, 0u);
        wr(&rv_clint_ops, &s.clint, 0x4004u + 8u * k, 6u);
        CHECK_EQ(s.h[k].mip, 0u);
        wr(&rv_clint_ops, &s.clint, 0xBFFCu, 7u); /* mtime, and all look */
        CHECK_EQ(s.h[k].mip, MIP_MTIP);
        wr(&rv_clint_ops, &s.clint, 0x4004u + 8u * k, 0xFFFFFFFFu);
    }
    /* A hart there is not has no alarm, and what is past the last nothing. */
    for (uint32_t k = N; k < 6u; k++) {
        const uint32_t was = rd(&rv_clint_ops, &s.clint, 0x4000u + 8u * k);

        wr(&rv_clint_ops, &s.clint, 0x4000u + 8u * k, 1u);
        CHECK_EQ(rd(&rv_clint_ops, &s.clint, 0x4000u + 8u * k), was);
    }
}

/* ------------------------------------------------------------------ */
/* The APLIC                                                           */
/* ------------------------------------------------------------------ */

#define IDC(k, r) (RV_APLIC_IDC + 32u * (k) + (r))
#define A_WR(o, v) wr(&rv_aplic_ops, &s.aplic, (o), (v))
#define A_RD(o) rd(&rv_aplic_ops, &s.aplic, (o))

static void test_aplic_harts(void)
{
    build();
    rv_aplic_init(&s.aplic, &s.h[0]);
    rv_aplic_add_hart(&s.aplic, 1u, &s.h[1]);

    A_WR(RV_APLIC_DOMAINCFG, RV_APLIC_DOMAINCFG_IE);
    for (uint32_t i = 1u; i <= 4u; i++) {
        const uint32_t k = i & 1u; /* 1 and 3 are hart 1's */

        A_WR(RV_APLIC_SOURCECFG + 4u * (i - 1u), RV_APLIC_SM_EDGE_RISE);
        A_WR(RV_APLIC_TARGET + 4u * (i - 1u), (k << 18) | (10u - i));
        CHECK_EQ(A_RD(RV_APLIC_TARGET + 4u * (i - 1u)), (k << 18) | (10u - i));
        A_WR(RV_APLIC_SETIENUM, i);
    }
    /* A hart there is not: the index stays, the priority is written. */
    A_WR(RV_APLIC_TARGET, (N << 18) | 9u);
    CHECK_EQ(A_RD(RV_APLIC_TARGET), (1u << 18) | 9u);

    A_WR(RV_APLIC_SETIPNUM, 1u);
    A_WR(RV_APLIC_SETIPNUM, 2u);
    A_WR(RV_APLIC_SETIPNUM, 3u);
    CHECK_EQ(s.h[0].mip | s.h[1].mip, 0u); /* neither has its IDC on */
    A_WR(IDC(1u, RV_APLIC_IDC_IDELIVERY), 1u);
    CHECK_EQ(A_RD(IDC(1u, RV_APLIC_IDC_IDELIVERY)), 1u);
    CHECK_EQ(A_RD(IDC(0u, RV_APLIC_IDC_IDELIVERY)), 0u);
    CHECK_EQ(s.h[0].mip, 0u);
    CHECK_EQ(s.h[1].mip, MIP_MEIP);
    A_WR(IDC(0u, RV_APLIC_IDC_IDELIVERY), 1u);
    CHECK_EQ(s.h[0].mip, MIP_MEIP);

    /* The best of each's own: 3 before 1, by its priority. */
    CHECK_EQ(A_RD(IDC(0u, RV_APLIC_IDC_TOPI)), (2u << 16) | 8u);
    CHECK_EQ(A_RD(IDC(1u, RV_APLIC_IDC_TOPI)), (3u << 16) | 7u);
    /* A threshold is one hart's. */
    A_WR(IDC(1u, RV_APLIC_IDC_ITHRESHOLD), 7u);
    CHECK_EQ(A_RD(IDC(1u, RV_APLIC_IDC_ITHRESHOLD)), 7u);
    CHECK_EQ(A_RD(IDC(0u, RV_APLIC_IDC_ITHRESHOLD)), 0u);
    CHECK_EQ(s.h[1].mip, 0u);
    CHECK_EQ(s.h[0].mip, MIP_MEIP);
    A_WR(IDC(1u, RV_APLIC_IDC_ITHRESHOLD), 0u);

    /* A claim is of the claimer's. */
    CHECK_EQ(A_RD(IDC(1u, RV_APLIC_IDC_CLAIMI)), (3u << 16) | 7u);
    CHECK_EQ(A_RD(IDC(1u, RV_APLIC_IDC_CLAIMI)), (1u << 16) | 9u);
    CHECK_EQ(s.h[1].mip, 0u);
    CHECK_EQ(A_RD(IDC(1u, RV_APLIC_IDC_CLAIMI)), 0u);
    CHECK_EQ(s.h[0].mip, MIP_MEIP);
    CHECK_EQ(A_RD(IDC(0u, RV_APLIC_IDC_CLAIMI)), (2u << 16) | 8u);
    CHECK_EQ(s.h[0].mip, 0u);

    /* iforce: one hart's, and a claim of nothing ends it. */
    A_WR(IDC(1u, RV_APLIC_IDC_IFORCE), 1u);
    CHECK_EQ(A_RD(IDC(1u, RV_APLIC_IDC_IFORCE)), 1u);
    CHECK_EQ(s.h[0].mip, 0u);
    CHECK_EQ(s.h[1].mip, MIP_MEIP);
    CHECK_EQ(A_RD(IDC(0u, RV_APLIC_IDC_CLAIMI)), 0u);
    CHECK_EQ(s.h[1].mip, MIP_MEIP);
    CHECK_EQ(A_RD(IDC(1u, RV_APLIC_IDC_CLAIMI)), 0u);
    CHECK_EQ(s.h[1].mip, 0u);

    /* The IDC of a hart there is not takes nothing. */
    for (uint32_t k = N; k < 5u; k++) {
        A_WR(IDC(k, RV_APLIC_IDC_IDELIVERY), 1u);
        CHECK_EQ(A_RD(IDC(k, RV_APLIC_IDC_IDELIVERY)), 0u);
    }

    /* A new target takes what is pending with it. */
    A_WR(RV_APLIC_SETIPNUM, 4u);
    CHECK_EQ(s.h[0].mip, MIP_MEIP);
    A_WR(RV_APLIC_TARGET + 12u, (1u << 18) | 1u);
    CHECK_EQ(s.h[0].mip, 0u);
    CHECK_EQ(s.h[1].mip, MIP_MEIP);
}

/* ------------------------------------------------------------------ */
/* The rest                                                            */
/* ------------------------------------------------------------------ */

#if EMU_HAVE_JIT
static uint32_t gen(unsigned k)
{
    rv_ir_frontend.after_interp((emu_cpu_t *)&s.h[k]);
    return s.h[k].jit_gen;
}

/* One code cache, so one count: whoever fences, everybody's has moved, and
 * at a change of turn it has not. */
static void test_one_generation(void)
{
    build();
    const uint32_t was = gen(0u);

    CHECK_EQ(gen(1u), was);
#if RV_EXT_SV32
    rv_mmu_flush(&s.h[1]);
    CHECK(gen(0u) != was);
    CHECK_EQ(gen(0u), gen(1u));
#endif
#if RV_EXT_PMP
    const uint32_t now = gen(0u);

    CHECK_EQ(rv_csr_write(&s.h[0], CSR_PMPADDR0, 1u), RV_EXC_NONE);
    CHECK(gen(1u) != now);
    CHECK_EQ(gen(0u), gen(1u));
    /* And a block is this hart's own once its PMP says anything. */
    s.h[1].mstatus = s.h[0].mstatus;
    CHECK_EQ64(rv_jit_ctx_key(&s.h[0]), rv_jit_ctx_key(&s.h[1]));
    for (unsigned k = 0u; k < N; k++) {
        CHECK_EQ(rv_csr_write(&s.h[k], CSR_PMPCFG0, 0x9Fu), RV_EXC_NONE);
    }
    CHECK(rv_jit_ctx_key(&s.h[0]) != rv_jit_ctx_key(&s.h[1]));
#endif
}
#endif

/* The contract: how many may be asked for, and that more is refused. */
static void test_asked_for(void)
{
    static emu_bus_t buses[EMU_MAX_CORES];
    static emu_system_t sys;
    const emu_cpu_ops_t *rv = NULL;

    for (const emu_cpu_ops_t *const *p = emu_frontends; *p != NULL; p++) {
        CHECK(emu_frontend_max_cores(*p) >= 1u);
        CHECK(emu_frontend_max_cores(*p) >= (*p)->ncores);
        CHECK(emu_frontend_max_cores(*p) <= EMU_MAX_CORES);
        if (strcmp((*p)->name, "rv32") == 0) {
            rv = *p;
        }
    }
    CHECK(rv != NULL);
    CHECK_EQ(emu_frontend_max_cores(rv), RV_HART_COUNT);
    for (unsigned n = 0u; n <= RV_HART_COUNT + 1u; n++) {
        for (unsigned i = 0; i < EMU_MAX_CORES; i++) {
            emu_bus_init(&buses[i]);
        }
        const bool ok = emu_system_open(&sys, rv, buses, n);

        CHECK_EQ(ok ? 1u : 0u, n <= RV_HART_COUNT ? 1u : 0u);
        if (!ok) {
            continue;
        }
        CHECK_EQ(sys.ncores, n == 0u ? 1u : n);
        /* One stops, and with it the rest: exit() is the program's end. */
        emu_system_reset(&sys, 0u);
        rv->halt(sys.core[sys.ncores - 1u].cpu);
        for (unsigned i = 0u; i < sys.ncores; i++) {
            CHECK(!emu_core_runnable(&sys.core[i]));
        }
        emu_system_reset(&sys, 0u);
        for (unsigned i = 0u; i < sys.ncores; i++) {
            CHECK(emu_core_runnable(&sys.core[i]));
        }
    }
}

void test_rv_harts(void)
{
#if RV_EXT_A
    test_guard();
    test_ranges();
    test_misaligned();
#if RV_EXT_ZVE32X
    test_vector_stores();
#endif
#endif
    test_clint_harts();
    test_aplic_harts();
#if EMU_HAVE_JIT
    test_one_generation();
#endif
    test_asked_for();
}

#else
void test_rv_harts(void)
{
}
#endif
