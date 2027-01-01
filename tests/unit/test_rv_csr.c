/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_rv_csr.c - RV32's rules that both backends had wrong alike, and that
 * no suite asks about.
 *
 * Each was found by fuzz-rv32-spike or fuzz-rv32-vm-spike, and what is
 * expected here is what Sail and Spike both answered (tests/arch-test/probes/
 * warl.S and misaligned.S), where neither may be installed. Programs are the
 * assembler's words.
 */
#include "tests.h"

#include "rv32/rv_backend.h"
#include "rv32/rv_clint.h"
#include "rv32/rv_csr.h"
#include "rv32/rv_hart.h"

#include "emu/emu_bus.h"

#include <string.h>

#define RAM 0x80000000u
#define ROOT 0x80001000u
#define LEAF 0x80002000u
#define VEC 0x80000400u

static struct {
    emu_bus_t bus;
    rv_hart_t h;
    uint8_t ram[0x4000];
} s;

static void put(uint32_t at, uint32_t w) { memcpy(&s.ram[at - RAM], &w, 4u); }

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
    emu_bus_init(&s.bus);
    CHECK(emu_bus_add(&s.bus, &r));
    rv_hart_init(&s.h, &s.bus, 0u);
    rv_hart_reset(&s.h, RAM);
    CHECK_EQ(rv_csr_write(&s.h, CSR_MTVEC, VEC), RV_EXC_NONE);
}

/* `n` instructions from the RAM's start, a turn of the loop each. */
static void run(const uint32_t *words, unsigned n)
{
    build();
    for (unsigned i = 0; i < n; i++) {
        put(RAM + 4u * i, words[i]);
    }
    for (unsigned i = 0; i < n; i++) {
        uint32_t ran = 0u;

        (void)rv_backend_interp.run((emu_cpu_t *)&s.h, 1u, &ran);
    }
}

static uint32_t rd(uint32_t csr)
{
    uint32_t v = 0xDEADBEEFu;

    CHECK_EQ(rv_csr_read(&s.h, csr, &v), RV_EXC_NONE);
    return v;
}

static uint32_t wr(uint32_t csr, uint32_t v)
{
    CHECK_EQ(rv_csr_write(&s.h, csr, v), RV_EXC_NONE);
    return rd(csr);
}

/* 2 is no privilege mode, and MPP holds one that there is. */
static void test_mpp(void)
{
#if RV_EXT_U
    build();
    for (uint32_t was = 0u; was < 4u; was++) {
        if (was == 2u) {
            continue;
        }
        CHECK_EQ(wr(CSR_MSTATUS, was << MSTATUS_MPP_SHIFT) & MSTATUS_MPP_MASK,
                 was << MSTATUS_MPP_SHIFT);
        CHECK_EQ(wr(CSR_MSTATUS, 2u << MSTATUS_MPP_SHIFT) & MSTATUS_MPP_MASK,
                 0u);
    }
#endif
}

/* W without R is reserved: no permission at all, the rest as written. */
static void test_pmpcfg(void)
{
#if RV_EXT_PMP
    build();
    for (uint32_t cfg = 0u; cfg < 32u; cfg++) {
        const uint32_t want = ((cfg & 3u) == 2u) ? (cfg & ~7u) : cfg;

        for (unsigned at = 0; at < 32u; at += 8u) {
            CHECK_EQ(wr(CSR_PMPCFG0, cfg << at), want << at);
        }
    }
#endif
}

/* What every bit written leaves, where it is not the whole. */
static void test_every_bit(void)
{
#if RV_EXT_SV32
    build();
    /* FIOM may be read-only zero where satp.MODE is, and only there. */
    CHECK_EQ(wr(CSR_MENVCFG, ~0u) & 1u, 1u);
    CHECK_EQ(wr(CSR_MENVCFG, 0u), 0u);
    CHECK_EQ(wr(CSR_SENVCFG, ~0u) & 1u, 1u);
    CHECK_EQ(wr(CSR_SENVCFG, 0u), 0u);
    /* Causes that no mode below M can have, or that nothing has, are not
     * delegated: 0 with C, 10, 11, 14 and all above. */
    CHECK_EQ(wr(CSR_MEDELEG, ~0u), RV_EXT_C ? 0xB3FEu : 0xB3FFu);
#endif
}

/* A reserved mode leaves the mode there was, under the base written. */
static void test_tvec(void)
{
    static const uint16_t k_csr[] = {
        CSR_MTVEC,
#if RV_EXT_S
        CSR_STVEC,
#endif
    };

    build();
    for (unsigned i = 0; i < sizeof(k_csr) / sizeof(k_csr[0]); i++) {
        for (uint32_t was = 0u; was < 2u; was++) {
            for (uint32_t mode = 2u; mode < 4u; mode++) {
                CHECK_EQ(wr(k_csr[i], 0x80000400u | was), 0x80000400u | was);
                CHECK_EQ(wr(k_csr[i], 0x80000500u | mode), 0x80000500u | was);
            }
        }
    }
}

/*
 * A write takes effect after the instruction that makes it: the one that
 * stops minstret and mcycle is counted, and the one that lets them go is not.
 */
static void test_inhibit(void)
{
#if RV_EXT_ZICNTR
    static const uint32_t k_code[] = {
        0xB0202573u, /* csrr  a0, minstret */
        0x3202E073u, /* csrsi mcountinhibit, 5 */
        0x00000013u, /* nop */
        0xB02025F3u, /* csrr  a1, minstret */
        0xB0002673u, /* csrr  a2, mcycle */
        0x3202E073u, /* csrsi mcountinhibit, 5, which they were already */
        0x3202F073u, /* csrci mcountinhibit, 5 */
        0x00000013u, /* nop */
        0xB02026F3u, /* csrr  a3, minstret */
        0xB0002773u, /* csrr  a4, mcycle */
    };

    run(k_code, sizeof(k_code) / sizeof(k_code[0]));
    CHECK_EQ(s.h.x[11] - s.h.x[10], 2u); /* the read of it, and the write */
    CHECK_EQ(s.h.x[13] - s.h.x[11], 1u); /* the nop */
    CHECK_EQ(s.h.x[14] - s.h.x[12], 2u); /* and the read before this one */
#endif
}

/* fcsr is the FPU's, by each of its names; and a write is a write. */
static void test_fcsr(void)
{
#if RV_EXT_F
    static const uint16_t k_csr[] = {CSR_FFLAGS, CSR_FRM, CSR_FCSR};

    for (unsigned i = 0; i < 3u; i++) {
        uint32_t v = 0u;

        build();
        (void)wr(CSR_MSTATUS, 0u);
        CHECK_EQ(rv_csr_read(&s.h, k_csr[i], &v), RV_EXC_ILLEGAL_INSN);
        CHECK_EQ(rv_csr_write(&s.h, k_csr[i], 1u), RV_EXC_ILLEGAL_INSN);
        (void)wr(CSR_MSTATUS, 2u << 13); /* Clean */
        CHECK_EQ(rd(k_csr[i]), 0u);
        CHECK_EQ(rd(CSR_MSTATUS) & MSTATUS_FS_MASK, 2u << 13);
        CHECK_EQ(wr(k_csr[i], 0u), 0u); /* what it had */
        CHECK_EQ(rd(CSR_MSTATUS) & MSTATUS_FS_MASK, MSTATUS_FS_MASK);
        CHECK_EQ(wr(k_csr[i], 1u), 1u);
    }
#endif
}

static void test_tinfo(void)
{
#if RV_EXT_SDTRIG
    build();
    const uint32_t v = rd(CSR_TINFO);

    CHECK_EQ(wr(CSR_TINFO, ~v), v);
#endif
}

/* FENCE, FENCE.I and the CBOs are MISC-MEM's: with 3 to 7 it has none. */
static void test_misc_mem(void)
{
    for (uint32_t f3 = 3u; f3 < 8u; f3++) {
        const uint32_t insn = (10u << 15) | (f3 << 12) | 0x0Fu;

        run(&insn, 1u);
        CHECK_EQ(s.h.pc, VEC);
        CHECK_EQ(s.h.mcause, RV_EXC_ILLEGAL_INSN);
        CHECK_EQ(s.h.mtval, insn);
    }
}

/* A block's operation that is refused names rs1, not where the block is. */
static void test_cbo(void)
{
    static const uint32_t k_code[][2] = {
        {0x40000537u, 0x02A50513u}, /* lui a0, 0x40000; addi a0, a0, 42 */
    };

    for (uint32_t f12 = 0u; f12 < 5u; f12++) {
        const uint32_t code[3] = {k_code[0][0], k_code[0][1],
                                  (f12 << 20) | (10u << 15) | (2u << 12) |
                                      0x0Fu};

        if (f12 == 3u || (f12 == 4u ? !RV_EXT_ZICBOZ : !RV_EXT_ZICBOM)) {
            continue;
        }
        run(code, 3u);
        CHECK_EQ(s.h.pc, VEC);
        CHECK_EQ(s.h.mcause, RV_EXC_STORE_ACCESS_FAULT);
        CHECK_EQ(s.h.mtval, 0x4000002Au);
    }
}

/* The CLINT's registers are words where words are. */
static void test_clint(void)
{
    static rv_clint_t clint;

    build();
    rv_clint_init(&clint, &s.h);
    const emu_region_t r = {.base = 0x02000000u,
                            .size = RV_CLINT_SIZE,
                            .name = "clint",
                            .kind = EMU_MEM_MMIO,
                            .perm = EMU_PERM_RW,
                            .widths = EMU_WANY,
                            .ops = &rv_clint_ops,
                            .ctx = &clint};

    CHECK(emu_bus_add(&s.bus, &r));
    for (uint32_t off = 0u; off < 8u; off++) {
        uint32_t v;
        const bool ok = (off & 3u) == 0u;

        CHECK_EQ(emu_bus_read(&s.bus, 0x02004000u + off, 4u, &v),
                 ok ? EMU_FAULT_NONE : EMU_FAULT_LOAD);
        CHECK_EQ(emu_bus_write(&s.bus, 0x02004000u + off, 4u, 7u),
                 ok ? EMU_FAULT_NONE : EMU_FAULT_STORE);
    }
}

#if RV_EXT_SSTC
#define STIP (1u << 5)
/* The specification's numbers, as the words of a program would have them. */
#define CMP 0x14Du
#define CMPH 0x15Du

static uint32_t stip(void)
{
    uint32_t v = 0u;

    CHECK_EQ(rv_csr_read(&s.h, CSR_MIP, &v), RV_EXC_NONE);
    return (v & STIP) != 0u;
}

/*
 * Sstc: STIP is "time >= stimecmp" from whatever moves either, unsigned over
 * all 64 bits, while menvcfg's bit 63 is set, and M's own to write when not.
 */
static void test_stimer(void)
{
    static rv_clint_t clint;
    static const uint64_t k_t[] = {0u,
                                   1u,
                                   0xFFFFFFFFu,
                                   0x100000000ull,
                                   0x100000001ull,
                                   0x7FFFFFFFFFFFFFFFull,
                                   0x8000000000000000ull,
                                   0xFFFFFFFFFFFFFFFEull,
                                   0xFFFFFFFFFFFFFFFFull};
    uint32_t v = 0u;

    build();
    rv_clint_init(&clint, &s.h);

    /* out of reset: not enabled, nothing due, and STIP M's */
    CHECK_EQ(rv_csr_read(&s.h, 0x31Au, &v), RV_EXC_NONE);
    CHECK_EQ(v, 0u);
    rv_clint_set_time(&clint, 5u);
    CHECK_EQ(stip(), 0u);
    CHECK_EQ(rv_csr_write(&s.h, CSR_MIP, STIP), RV_EXC_NONE);
    CHECK_EQ(stip(), 1u);
    rv_clint_set_time(&clint, 6u); /* time leaves it alone */
    CHECK_EQ(stip(), 1u);
    CHECK_EQ(rv_csr_write(&s.h, CMP, 0u), RV_EXC_NONE); /* and so does the compare */
    CHECK_EQ(rv_csr_write(&s.h, CMPH, 0u), RV_EXC_NONE);
    CHECK_EQ(rv_csr_write(&s.h, CSR_MIP, 0u), RV_EXC_NONE);
    CHECK_EQ(stip(), 0u);
    rv_clint_set_time(&clint, 7u);
    CHECK_EQ(stip(), 0u);

    /* enabled, it is the compare's at once, and of the field one bit is */
    CHECK_EQ(rv_csr_write(&s.h, 0x31Au, 0xFFFFFFFFu), RV_EXC_NONE);
    CHECK_EQ(rv_csr_read(&s.h, 0x31Au, &v), RV_EXC_NONE);
    CHECK_EQ(v, 0x80000000u);
    CHECK_EQ(stip(), 1u);

    for (unsigned i = 0; i < sizeof k_t / sizeof k_t[0]; i++) {
        for (unsigned j = 0; j < sizeof k_t / sizeof k_t[0]; j++) {
            const uint32_t due = k_t[j] >= k_t[i];

            /* the compare last, its low half last, its high half last, and
             * time last: whichever moves, STIP follows */
            rv_clint_set_time(&clint, k_t[j]);
            CHECK_EQ(rv_csr_write(&s.h, CMPH, (uint32_t)(k_t[i] >> 32)), RV_EXC_NONE);
            CHECK_EQ(rv_csr_write(&s.h, CMP, (uint32_t)k_t[i]), RV_EXC_NONE);
            CHECK_EQ(stip(), due);
            CHECK_EQ(rv_csr_write(&s.h, CMPH, ~(uint32_t)(k_t[i] >> 32)), RV_EXC_NONE);
            CHECK_EQ(rv_csr_write(&s.h, CMPH, (uint32_t)(k_t[i] >> 32)), RV_EXC_NONE);
            CHECK_EQ(stip(), due);
            rv_clint_set_time(&clint, ~k_t[j]);
            rv_clint_set_time(&clint, k_t[j]);
            CHECK_EQ(stip(), due);
            CHECK_EQ(rv_csr_read(&s.h, CMP, &v), RV_EXC_NONE);
            CHECK_EQ(v, (uint32_t)k_t[i]);
            CHECK_EQ(rv_csr_read(&s.h, CMPH, &v), RV_EXC_NONE);
            CHECK_EQ(v, (uint32_t)(k_t[i] >> 32));

            /* M's other bits are still M's, and this one is not */
            CHECK_EQ(rv_csr_write(&s.h, CSR_MIP, due ? (1u << 9) : (STIP | 2u)), RV_EXC_NONE);
            CHECK_EQ(rv_csr_read(&s.h, CSR_MIP, &v), RV_EXC_NONE);
            CHECK_EQ(v & 0x222u, due ? (STIP | (1u << 9)) : 2u);
        }
    }

    /* time moves four ways: set, advanced, and written by either half */
    CHECK_EQ(rv_csr_write(&s.h, CMPH, 1u), RV_EXC_NONE);
    CHECK_EQ(rv_csr_write(&s.h, CMP, 8u), RV_EXC_NONE);
    for (unsigned low = 0; low < 2u; low++) {
        rv_clint_set_time(&clint, 0x100000007ull);
        CHECK_EQ(stip(), 0u);
        rv_clint_advance(&clint, 1u);
        CHECK_EQ(stip(), 1u);
        CHECK_EQ(rv_clint_ops.write(&clint, RV_CLINT_MTIME + (low ? 0u : 4u),
                                    4u, 0u),
                 EMU_FAULT_NONE);
        CHECK_EQ(stip(), 0u);
        CHECK_EQ(rv_clint_ops.write(&clint, RV_CLINT_MTIME + (low ? 0u : 4u),
                                    4u, 9u),
                 EMU_FAULT_NONE);
        CHECK_EQ(stip(), 1u);
    }

    /* the interrupt reaches S where M delegates it, and a hart in WFI */
    rv_clint_set_time(&clint, 99u);
    CHECK_EQ(rv_csr_write(&s.h, CMPH, 0u), RV_EXC_NONE);
    CHECK_EQ(rv_csr_write(&s.h, CMP, 100u), RV_EXC_NONE);
    CHECK_EQ(rv_csr_write(&s.h, CSR_MIP, 0u), RV_EXC_NONE);
    CHECK_EQ(rv_csr_write(&s.h, CSR_MIE, STIP), RV_EXC_NONE);
    CHECK_EQ(rv_csr_write(&s.h, CSR_MIDELEG, STIP), RV_EXC_NONE);
    s.h.priv = RV_PRIV_S;
    s.h.mstatus |= MSTATUS_SIE;
    CHECK_EQ(rv_hart_pending_irq(&s.h), RV_EXC_NONE);
    CHECK(!rv_hart_wfi_wake(&s.h));
    s.h.irq_dirty = false;
    rv_clint_set_time(&clint, 100u);
    CHECK(s.h.irq_dirty);
    CHECK_EQ(rv_hart_pending_irq(&s.h), RV_INT_S_TIMER);
    CHECK(rv_hart_wfi_wake(&s.h));

    /* who may reach it: each of the four grants, from S and from U */
    for (unsigned k = 0; k < 8u; k++) {
        const bool ok = (k & 3u) == 3u && (k & 4u) == 0u;
        const rv_exc_t want = ok ? RV_EXC_NONE : RV_EXC_ILLEGAL_INSN;

        s.h.priv = RV_PRIV_M;
        CHECK_EQ(rv_csr_write(&s.h, 0x31Au, (k & 1u) << 31), RV_EXC_NONE);
        CHECK_EQ(rv_csr_write(&s.h, CSR_MCOUNTEREN, (k & 2u) ? 2u : ~2u),
                 RV_EXC_NONE);
        CHECK_EQ(rv_csr_write(&s.h, CSR_SCOUNTEREN, 2u), RV_EXC_NONE);
        CHECK_EQ(rv_csr_write(&s.h, CMP, 0x11u), RV_EXC_NONE);
        CHECK_EQ(rv_csr_write(&s.h, CMPH, 0u), RV_EXC_NONE);
        s.h.priv = (k & 4u) != 0u ? RV_PRIV_U : RV_PRIV_S;
        v = 0x77u;
        CHECK_EQ(rv_csr_read(&s.h, CMP, &v), want);
        CHECK_EQ(v, ok ? 0x11u : 0x77u);
        CHECK_EQ(rv_csr_read(&s.h, CMPH, &v), want);
        CHECK_EQ(rv_csr_write(&s.h, CMP, 0x22u), want);
        CHECK_EQ(rv_csr_write(&s.h, CMPH, 0x33u), want);
        CHECK_EQ64(s.h.stimecmp, ok ? 0x3300000022ull : 0x11ull);
    }

    /* and a reset takes it all back */
    rv_hart_reset(&s.h, RAM);
    CHECK_EQ(s.h.menvcfgh, 0u);
    CHECK_EQ64(s.h.stimecmp, UINT64_MAX);
}
#endif

/*
 * An access over two pages, from M by MPRV in S: what refuses the first part
 * is reported, whatever would refuse the second, and none of it is made.
 */
static void test_two_pages(void)
{
#if RV_EXT_SV32 && RV_MISALIGNED_OK
    enum { NOWHERE, UNMAPPED, HERE };
    static const uint32_t k_pte[] = {(0xC0000000u >> 2) | 0xC7u, 0u,
                                     (0x80003000u >> 2) | 0xC7u};

    for (unsigned first = 0; first < 3u; first++) {
        for (unsigned second = 0; second < 3u; second++) {
            for (unsigned store = 0; store < 2u; store++) {
                const unsigned bad = (first != HERE) ? first : second;
                const uint32_t at =
                    (first != HERE) ? 0x00400FFEu : 0x00401000u;
                const uint32_t want =
                    (bad == NOWHERE) ? (store ? RV_EXC_STORE_ACCESS_FAULT
                                              : RV_EXC_LOAD_ACCESS_FAULT)
                                     : (store ? RV_EXC_STORE_PAGE_FAULT
                                              : RV_EXC_LOAD_PAGE_FAULT);
                uint8_t before[sizeof(s.ram)];
                uint32_t v = 0u;

                build();
                put(ROOT + 4u, (LEAF >> 2) | 1u);
                put(LEAF, k_pte[first]);
                put(LEAF + 4u, k_pte[second]);
                memcpy(before, s.ram, sizeof(before));
#if RV_EXT_PMP
                (void)wr(CSR_PMPADDR0, 0xFFFFFFFFu);
                (void)wr(CSR_PMPCFG0, 0x1Fu);
#endif
                (void)wr(CSR_SATP, SATP_MODE_SV32 | (ROOT >> 12));
                (void)wr(CSR_MSTATUS,
                         MSTATUS_MPRV | (1u << MSTATUS_MPP_SHIFT));
                const rv_exc_t e =
                    store ? rv_hart_store(&s.h, 0x00400FFEu, 4u, ~0u)
                          : rv_hart_load(&s.h, 0x00400FFEu, 4u, false, &v);

                if (first == HERE && second == HERE) {
                    CHECK_EQ(e, RV_EXC_NONE);
                    continue;
                }
                CHECK_EQ(e, want);
                rv_hart_trap(&s.h, e, 0x00400FFEu);
                CHECK_EQ(s.h.mtval, at);
                CHECK(memcmp(before, s.ram, sizeof(before)) == 0);
            }
        }
    }
#endif
}

void test_rv_csr(void)
{
    test_mpp();
    test_pmpcfg();
    test_every_bit();
    test_tvec();
    test_inhibit();
    test_fcsr();
    test_tinfo();
    test_misc_mem();
    test_cbo();
    test_clint();
#if RV_EXT_SSTC
    test_stimer();
#endif
    test_two_pages();
}
