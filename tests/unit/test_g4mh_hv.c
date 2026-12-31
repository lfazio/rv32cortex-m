/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_g4mh_hv.c - the G4MH's virtualization: the host's mode and its
 * guests' (R01UH0865EJ0140, by its tables), the interrupt controller's half
 * (R01UH0923EJ0130 section 6) and the performance counters.
 *
 * The expectations are the manual's tables typed again, or a model of its
 * text written apart from the code. **They are one reader's of one
 * document**: no part here has the function, and nothing else would tell.
 */

#include "tests.h"

#include <stdio.h>
#include <string.h>

#include "emu/emu_cpu.h"
#include "g4mh/g4mh_backend.h"
#include "g4mh/g4mh_cpu.h"
#include "g4mh/g4mh_intc.h"
#include "g4mh/g4mh_memmap.h"
#include "g4mh/g4mh_mpu.h"
#include "g4mh/g4mh_option.h"

#define RAM EMU_GUEST_RAM_BASE
#define RAM_SIZE 0x10000u
/* Where each mode's exceptions go. */
#define RBASE (RAM + 0x1000u)
#define HBASE (RAM + 0x2000u) /* the host's EBASE */
#define GBASE (RAM + 0x3000u) /* a guest's */

static uint8_t g_mem[RAM_SIZE];
static emu_bus_t g_bus;
static emu_core_t g_core;
static g4mh_cpu_t *g_c;

/* As a part comes out of a reset: virtualized, in the host's mode. */
static bool shipped(bool jit)
{
    const emu_cpu_ops_t *const ops = emu_frontend_find("g4mh");
    const emu_boot_info_t boot = {.ram_base = RAM, .ram_size = RAM_SIZE};

    memset(g_mem, 0, sizeof(g_mem));
    emu_bus_init(&g_bus);
    if (ops == NULL || !emu_bus_add_ram(&g_bus, "ram", RAM, g_mem, RAM_SIZE) ||
        !emu_core_open(&g_core, ops, &g_bus, 0u) ||
        !ops->add_shared_devices(&g_bus) ||
        !ops->add_core_devices(g_core.cpu, &g_bus, 0u)) {
        CHECK(false);
        return false;
    }
    if (!jit) {
        g4mh_backend = &g4mh_backend_interp;
    }
    emu_core_reset(&g_core, RAM);
    emu_core_boot(&g_core, &boot);
    g_c = (g4mh_cpu_t *)(void *)g_core.cpu;
    return true;
}

static uint32_t rd(unsigned bank, unsigned reg)
{
    return g4mh_sr_read(g_c, bank, reg);
}

static void wr(unsigned bank, unsigned reg, uint32_t v)
{
    g4mh_sr_write(g_c, bank, reg, v);
}

static uint32_t rnd(void)
{
    static uint32_t s = 0x2545F491u;

    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

/* Into guest `gpid`, with the host's PSW `hpsw` for the time it runs. */
static void to_guest(unsigned gpid, uint32_t hpsw)
{
    wr(0u, G4MH_SR_EIPSWH, G4MH_PSWH_GM | gpid << 8);
    wr(0u, G4MH_SR_EIPSW, hpsw);
    wr(0u, G4MH_SR_EIPC, RAM + 0x101u); /* bit 0 is not transferred */
    CHECK_EQ(g4mh_cpu_eret(g_c, false), RAM + 0x100u);
    CHECK_EQ(g_c->vm, G4MH_VM_GUEST);
}

static void bases(void)
{
    g_c->sr[1][G4MH_SR_RBASE] = RBASE;
    wr(1u, G4MH_SR_EBASE, HBASE);
    wr(G4MH_SELID_GUEST, G4MH_SR_GMEBASE, GBASE);
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

static void test_shipped(void)
{
    uint32_t area[G4MH_OPTION_WORDS];
    g4mh_options_t opts;

    if (!shipped(false)) {
        return;
    }
    /* OPBT9 is FFFC077FH in a part as it is sold: PE0 to PE2. */
    CHECK_EQ(rd(1u, G4MH_SR_HVCFG), 1u);
    CHECK_EQ(g_c->intc->ihvcfg, 1u);
    CHECK_EQ(g_c->vm, G4MH_VM_HOST);
    CHECK_EQ(rd(0u, G4MH_SR_PSWH), 0u);
    g4mh_option_ship(area);
    g4mh_option_read(area, &opts);
    CHECK_EQ(opts.hve, 7u);
    area[G4MH_OPBT(9u)] = 0x00002A00u;
    g4mh_option_read(area, &opts);
    CHECK_EQ(opts.hve, 0x2Au);

    /* A program clears it, and sets it again: into the host's mode. */
    wr(0u, G4MH_SR_EIPSWH, 0x80000300u);
    g_c->irq_dirty = false; /* whose interrupts are whose has changed */
    wr(1u, G4MH_SR_HVCFG, 0xFFFFFFFEu);
    CHECK(g_c->irq_dirty);
    CHECK_EQ(rd(1u, G4MH_SR_HVCFG), 0u);
    CHECK_EQ(g_c->vm, G4MH_VM_OFF);
    CHECK_EQ(rd(0u, G4MH_SR_EIPSWH), 0u); /* undefined, but not cleared */
    wr(0u, G4MH_SR_EIPSWH, 0u);
    wr(1u, G4MH_SR_HVCFG, 1u);
    CHECK_EQ(rd(0u, G4MH_SR_EIPSWH), 0x80000300u);
    CHECK_EQ(g_c->vm, G4MH_VM_HOST);

    /* From a guest: the function goes, and with it GM and GPID. */
    to_guest(5u, 0u);
    g4mh_hv_enable(g_c, false);
    CHECK_EQ(g_c->vm, G4MH_VM_OFF);
    g4mh_hv_enable(g_c, true);
    CHECK_EQ(g_c->vm, G4MH_VM_HOST);
    CHECK_EQ(rd(0u, G4MH_SR_PSWH), 0u);

    /* "When PID.HV is cleared (0), this bit is always cleared (0)." */
    CHECK((rd(1u, G4MH_SR_PID) & G4MH_PID_HV) != 0u);
    g_c->sr[1][G4MH_SR_PID] &= ~G4MH_PID_HV;
    wr(1u, G4MH_SR_HVCFG, 1u);
    CHECK_EQ(g_c->vm, G4MH_VM_OFF);
    CHECK_EQ(rd(1u, G4MH_SR_HVCFG), 0u);
}

/* What section 3.12 gives as the values after a reset. */
static void test_reset_values(void)
{
    static const struct {
        uint8_t bank, reg;
        uint32_t v;
    } k[] = {
        {0, 15, 0},          {0, 18, 0},          {0, 19, 0},
        {1, 17, 0},          {1, 1, 0xFFFFFFFFu}, {3, 0, 0x1FFu},
        {9, 1, 0x20u},       {9, 3, 0x20u},       {9, 5, 0x8020u},
        {9, 13, 0},          {9, 14, 0},          {9, 16, 0},
        {9, 17, 0xFFFFFFFFu}, {9, 21, 0x000F0002u}, {9, 22, 0x3Fu},
        {9, 24, 0},          {9, 25, 0},          {9, 30, 0},
        {11, 9, 0},          {2, 11, 0}, /* IMSR: nothing asks */
    };

    if (!shipped(false)) {
        return;
    }
    for (unsigned i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        CHECK_EQ(rd(k[i].bank, k[i].reg), k[i].v);
    }
}

/*
 * The bits each register keeps: all ones written, then none. The masks are
 * the "R/W" rows of sections 3.10 to 3.12.
 */
static void test_masks(void)
{
    const uint32_t cu =
        (G4MH_EXT_FPU ? G4MH_PSW_CU0 : 0u) | (G4MH_EXT_FXU ? G4MH_PSW_CU1 : 0u);
    const uint32_t psw = 0x43F080FFu; /* UM EIMASK EBV NP EP ID and flags */
    const struct {
        uint8_t bank, reg;
        uint32_t ones, none;
    } k[] = {
        {0, 15, 0, 0},                    /* PSWH: no LDSR changes it */
        {0, 18, 0x80000700u, 0},          /* EIPSWH */
        {0, 19, 0x80000700u, 0},          /* FEPSWH */
        {1, 1, ~0u, ~0u},                 /* the host's SPIDLIST */
        {1, 17, 0x00030013u, 0},          /* GMCFG */
        {1, 20, ~0u, 0},                  /* HVSB */
        {3, 0, 0x1FFu, 0},                /* DBGEN */
        {9, 0, ~0u, 0},                   /* GMEIPC */
        {9, 1, psw | cu, 0},              /* GMEIPSW */
        {9, 2, ~0u, 0},                   /* GMFEPC */
        {9, 3, psw | cu, 0},              /* GMFEPSW */
        {9, 4, 0, 0},                     /* none such */
        {9, 5, psw | cu, G4MH_PSW_EBV},   /* GMPSW, with GCU0 and GCU1 */
        {9, 6, ~0u, 0},                   /* GMMEA */
        {9, 7, 0, 0},
        {9, 8, ~0u, 0},                   /* GMMEI */
        {9, 9, 0, 0},
        {9, 10, 0, 0},
        {9, 11, 0, 0},
        {9, 12, 0, 0},
        {9, 13, ~0u, 0},                  /* GMEIIC */
        {9, 14, ~0u, 0},                  /* GMFEIC */
        {9, 15, 0, 0},
        {9, 16, 0x1Fu, 0},                /* GMSPID */
        {9, 17, ~0u, 0},                  /* GMSPIDLIST */
        {9, 18, 0, 0},
        {9, 19, 0xFFFFFE03u, 0},          /* GMEBASE */
        {9, 20, 0xFFFFFE00u, 0},          /* GMINTBP */
        {9, 21, 0x003F0002u, 2u},         /* GMINTCFG */
        {9, 22, 0x3Fu, 0},                /* GMPLMR */
        {9, 23, 0, 0},
        {9, 24, 1u, 0},                   /* GMSVLOCK */
        {9, 25, 7u, 0},                   /* GMMPM */
        {9, 26, 0, 0},
        {9, 27, 0, 0},
        {9, 28, ~0u, 0},                  /* GMEIWR */
        {9, 29, ~0u, 0},                  /* GMFEWR */
        {9, 30, 0x1Fu, 0},                /* GMPEID */
        {9, 31, 0, 0},
        {11, 9, 0xFFu, 0},                /* PMGMCTRL */
        {14, 0, 0x01FFFF03u, 0},          /* PMCTRL0 */
        {14, 7, 0x01FFFF03u, 0},
    };
    const unsigned n = sizeof(k) / sizeof(k[0]);

    if (!shipped(false)) {
        return;
    }
    for (unsigned i = 0u; i < n; i++) {
        wr(k[i].bank, k[i].reg, ~0u);
        CHECK_EQ(rd(k[i].bank, k[i].reg), k[i].ones);
        wr(k[i].bank, k[i].reg, 0u);
        CHECK_EQ(rd(k[i].bank, k[i].reg), k[i].none);
        wr(k[i].bank, k[i].reg, ~0u);
        wr(9u, 24u, 0u); /* and unlocked, for the next */
    }
    /* Undefined with HVE clear, but for a counter's own bits. */
    g4mh_hv_enable(g_c, false);
    for (unsigned i = 0u; i < n; i++) {
        const uint32_t v = k[i].bank == 14u                        ? 0xFF03u
                           : (k[i].bank == 1u && k[i].reg == 1u) ? ~0u
                                                                 : 0u;

        CHECK_EQ(rd(k[i].bank, k[i].reg), v);
        wr(k[i].bank, k[i].reg, 0u);
    }
    /* What was there is there again: none of those writes was one. */
    g4mh_hv_enable(g_c, true);
    for (unsigned i = 0u; i < n; i++) {
        if (k[i].bank != 14u && !(k[i].bank == 9u && k[i].reg == 24u)) {
            CHECK_EQ(rd(k[i].bank, k[i].reg), k[i].ones);
        }
    }

    /* GMSPID is any that SPIDLIST lists, GMSPIDLIST no more than it. */
    g_c->sr[1][G4MH_SR_SPIDLIST] = 0x0000F00Fu;
    wr(9u, 16u, 3u);
    wr(9u, 16u, 4u);
    CHECK_EQ(rd(9u, 16u), 3u);
    wr(9u, 17u, 0xFF00FFFFu);
    CHECK_EQ(rd(9u, 17u), 0x0000F00Fu);
    wr(9u, 17u, 1u);
    wr(9u, 16u, 12u); /* which the guest itself could not */
    CHECK_EQ(rd(9u, 16u), 12u);

    /* PSW.CU is a guest's as far as GMCFG.GCU gives it. */
    for (uint32_t g = 0u; g < 4u; g++) {
        const uint32_t may = (g << 16) & cu;

        wr(1u, G4MH_SR_GMCFG, 0x00030000u);
        wr(9u, 5u, ~0u);
        CHECK_EQ(rd(9u, 5u), psw | cu);
        wr(1u, G4MH_SR_GMCFG, g << 16);
        CHECK_EQ(rd(9u, 5u), psw | may); /* "cleared (0) if GCUn is" */
        wr(9u, 5u, ~0u);
        CHECK_EQ(rd(9u, 5u), psw | may);
    }
}

/*
 * The twenty registers there are two of, one at a time: what the host
 * wrote for the guest is what the guest reads, what the guest writes is
 * what the host reads back, and the host's own have not moved.
 */
static void test_twice(void)
{
    static const struct {
        uint8_t bank, reg, gm;
        uint32_t host, guest, later;
    } k[] = {
        {0, 0, 0, 0x11111110u, 0x21111110u, 0x31111110u},   /* EIPC */
        {0, 1, 1, 0x00100023u, 0x00208054u, 0x00308001u},   /* EIPSW */
        {0, 2, 2, 0x12111110u, 0x22111110u, 0x32111110u},   /* FEPC */
        {0, 3, 3, 0x00400023u, 0x00508054u, 0x00608001u},   /* FEPSW */
        {0, 5, 5, 0x00700020u, 0x00808023u, 0x00908021u},   /* PSW */
        {0, 13, 13, 0x1301u, 0x1302u, 0x1303u},             /* EIIC */
        {0, 14, 14, 0x1401u, 0x1402u, 0x1403u},             /* FEIC */
        {0, 28, 28, 0x2801u, 0x2802u, 0x2803u},             /* EIWR */
        {0, 29, 29, 0x2901u, 0x2902u, 0x2903u},             /* FEWR */
        {1, 0, 16, 1u, 2u, 3u},                             /* SPID */
        {1, 1, 17, 0xFFFFFFFFu, 0x0000000Eu, 0x0000000Eu},  /* SPIDLIST */
        {1, 3, 19, HBASE | 1u, GBASE, GBASE | 2u},          /* EBASE */
        {1, 4, 20, 0x04000200u, 0x04000400u, 0x04000600u},  /* INTBP */
        {1, 8, 24, 0u, 0u, 1u},                             /* SVLOCK */
        {2, 0, 30, 0u, 5u, 5u},                             /* PEID */
        {2, 6, 6, 0x0601u, 0x0602u, 0x0603u},               /* MEA */
        {2, 8, 8, 0x0801u, 0x0802u, 0x0803u},               /* MEI */
        {2, 13, 21, 0x00010003u, 0x00020002u, 0x00030002u}, /* INTCFG */
        {2, 14, 22, 0x10u, 0x20u, 0x30u},                   /* PLMR */
        {5, 0, 25, 2u, 4u, 6u},                             /* MPM */
    };
    const unsigned n = sizeof(k) / sizeof(k[0]);

    CHECK_EQ(n, 20u);
    if (!shipped(false)) {
        return;
    }
    wr(2u, G4MH_SR_INTCFG, 2u); /* EPL, without which EIMASK stays 0 */
    for (unsigned i = 0u; i < n; i++) {
        wr(k[i].bank, k[i].reg, k[i].host);
        wr(9u, k[i].gm, k[i].guest);
    }
    for (unsigned i = 0u; i < n; i++) {
        CHECK_EQ(rd(k[i].bank, k[i].reg), k[i].host);
        CHECK_EQ(rd(9u, k[i].gm), k[i].guest);
    }
    /* By FERET, which has a pair of its own to return by. */
    wr(0u, G4MH_SR_FEPSWH, 0x80000600u);
    CHECK_EQ(g4mh_cpu_eret(g_c, true), 0x12111110u);
    CHECK_EQ(rd(0u, G4MH_SR_PSWH), 0x80000600u);
    for (unsigned i = 0u; i < n; i++) {
        CHECK_EQ(rd(k[i].bank, k[i].reg), k[i].guest);
        CHECK_EQ(rd(9u, k[i].gm), 0u); /* the host's to see */
    }
    for (unsigned i = 0u; i < n; i++) {
        if (k[i].reg != 8u || k[i].bank != 1u) { /* SVLOCK last */
            wr(k[i].bank, k[i].reg, k[i].later);
        }
        wr(9u, k[i].gm, 0u);
    }
    wr(1u, G4MH_SR_SVLOCK, 1u);
    for (unsigned i = 0u; i < n; i++) {
        CHECK_EQ(rd(k[i].bank, k[i].reg), k[i].later);
    }
    g4mh_cpu_exception(g_c, G4MH_EXC_HVTRAP + 9u, 0x44444444u);
    CHECK_EQ(rd(0u, G4MH_SR_PSWH), 0x600u);
    for (unsigned i = 0u; i < n; i++) {
        const unsigned id = k[i].bank * 32u + k[i].reg;
        uint32_t host = k[i].host;

        CHECK_EQ(rd(9u, k[i].gm), k[i].later);
        host = id == 0u    ? 0x44444444u           /* EIPC, by the HVTRAP */
               : id == 1u  ? 0x00400023u           /* EIPSW, which FEPSW was */
               : id == 5u  ? 0x00400023u | 0x60u   /* and PSW, EP and ID set */
               : id == 13u ? 0xF009u               /* EIIC */
                           : host;
        CHECK_EQ(rd(k[i].bank, k[i].reg), host);
    }
    /* A guest's writes of what is not a guest's are nothing: MPM.GMPE,
     * SPIDLIST, PEID, PSW.EBV, INTCFG.EPL -- and SPID, by its own list. */
    wr(9u, 24u, 0u);
    wr(9u, 25u, 0u);
    to_guest(1u, 0u);
    wr(5u, 0u, 7u);
    CHECK_EQ(rd(5u, 0u), 3u);
    wr(1u, G4MH_SR_SPIDLIST, 0u);
    wr(1u, G4MH_SR_SPID, 4u);
    CHECK_EQ(rd(1u, G4MH_SR_SPID), 3u);
    wr(1u, G4MH_SR_SPID, 1u);
    CHECK_EQ(rd(1u, G4MH_SR_SPID), 1u);
    wr(2u, G4MH_SR_HTCFG0, 1u);
    CHECK_EQ(rd(2u, G4MH_SR_HTCFG0), 5u);
    wr(0u, G4MH_SR_PSW, 0u);
    CHECK_EQ(rd(0u, G4MH_SR_PSW), G4MH_PSW_EBV);
    wr(2u, G4MH_SR_INTCFG, ~0u);
    CHECK_EQ(rd(2u, G4MH_SR_INTCFG), 0x003F0002u);
    wr(1u, G4MH_SR_SVLOCK, 1u);
    wr(1u, G4MH_SR_SPID, 2u);
    CHECK_EQ(rd(1u, G4MH_SR_SPID), 1u);
}

/*
 * Who may reach what (section 2.1.3 and the tables of chapter 3), over
 * every number an LDSR can name. A register that is not listed keeps the
 * permission the U2B's manual gives it, in the host and in a guest alike.
 */
enum { UM, SV, HV };

static void test_privileges(void)
{
    static const struct {
        uint8_t bank, lo, hi, read, write;
    } k[] = {
        {0, 15, 15, UM, HV},  /* PSWH */
        {0, 18, 19, HV, HV},  /* EIPSWH, FEPSWH */
        {0, 21, 21, HV, HV},  /* SNZCFG */
        {1, 16, 17, HV, HV},  /* HVCFG, GMCFG */
        {1, 20, 20, UM, HV},  /* HVSB */
        {3, 0, 0, HV, HV},    /* DBGEN */
        {4, 16, 19, HV, HV},  /* ICTAGL, ICTAGH, ICDATL, ICDATH */
        {4, 24, 24, SV, HV},  /* ICCTRL */
        {5, 2, 2, SV, HV},    /* MPCFG */
        {5, 17, 17, HV, HV},  /* MPBK */
        {5, 24, 31, SV, HV},  /* MPID0 to 7 */
        {9, 0, 31, HV, HV},   /* the guest's, as the host names them */
        {11, 0, 1, UM, HV},   /* TSCOUNTL, TSCOUNTH */
        {11, 2, 2, HV, HV},   /* TSCTRL */
        {11, 9, 9, HV, HV},   /* PMGMCTRL */
        {12, 0, 1, HV, HV},   /* all of it but LSCFG */
        {12, 3, 31, HV, HV},
        {13, 0, 11, HV, HV},  /* and but L1RCFG */
        {13, 13, 31, HV, HV},
    };
    static const uint32_t modes[] = {0u, G4MH_PSW_UM};

    if (!shipped(false)) {
        return;
    }
    for (unsigned id = 0u; id < 1024u; id++) {
        const unsigned bank = id >> 5;
        const unsigned reg = id & 31u;
        int row = -1;

        if (bank == G4MH_SELID_PM || bank == G4MH_SELID_PMSUB) {
            continue; /* test_counter_privileges */
        }
        for (unsigned i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
            if (k[i].bank == bank && reg >= k[i].lo && reg <= k[i].hi) {
                row = (int)i;
            }
        }
        for (unsigned m = 0u; m < 2u; m++) {
            const uint32_t cu = G4MH_PSW_CU0 | G4MH_PSW_CU1;

            for (unsigned w = 0u; w < 2u; w++) {
                const bool user = modes[m] != 0u;
                g4mh_exc_t off, host, guest, want;
                unsigned need;

                g4mh_hv_enable(g_c, false);
                g_c->psw = modes[m] | cu;
                off = g4mh_sr_access(g_c, bank, reg, w != 0u);
                g_c->psw = cu;
                g4mh_hv_enable(g_c, true);
                g_c->psw = modes[m] | cu;
                host = g4mh_sr_access(g_c, bank, reg, w != 0u);
                g_c->psw = cu;
                to_guest(2u, 0u);
                g_c->psw = modes[m] | cu | G4MH_PSW_EBV;
                guest = g4mh_sr_access(g_c, bank, reg, w != 0u);
                g4mh_hv_enter(g_c, G4MH_VM_HOST);
                if (row < 0) {
                    CHECK_EQ(host, off);
                    CHECK_EQ(guest, off);
                    continue;
                }
                need = w != 0u ? k[row].write : k[row].read;
                want = user && need != UM ? G4MH_EXC_PIE : G4MH_EXC_NONE;
                CHECK_EQ(host, want);
                CHECK_EQ(guest, need == HV ? G4MH_EXC_PIE : want);
                if (host != want || (need == HV && guest != G4MH_EXC_PIE)) {
                    printf("  selID %u regID %u, user %u, write %u\n", bank,
                           reg, user, w);
                }
            }
        }
    }
}

/* A channel of the counters: the host's, and given to others by two words
 * (sections 3.8(3) and 3.8(4)). */
static void test_counter_privileges(void)
{
    if (!shipped(false)) {
        return;
    }
    for (unsigned i = 0u; i < 8u * 3u * 16u * 2u; i++) {
        const unsigned n = i & 7u;
        const unsigned kind = (i >> 3) % 3u; /* PMCTRL, PMCOUNT, PMSUBCND */
        const bool um_given = ((i / 24u) & 1u) != 0u;
        const bool gm_given = ((i / 24u) & 2u) != 0u;
        const bool user = ((i / 24u) & 4u) != 0u;
        const bool guest = ((i / 24u) & 8u) != 0u;
        const bool write = i >= 8u * 3u * 16u;
        const bool may = (!user || um_given) && (!guest || gm_given);

        wr(G4MH_SELID_PMU, G4MH_SR_PMUMCTRL, um_given ? 1u << n : ~(1u << n));
        wr(G4MH_SELID_PMU, G4MH_SR_PMGMCTRL, gm_given ? 1u << n : ~(1u << n));
        if (guest) {
            to_guest(7u, 0u);
        }
        g_c->psw = (g_c->psw & ~G4MH_PSW_UM) | (user ? G4MH_PSW_UM : 0u);
        CHECK_EQ(g4mh_sr_access(g_c, kind == 2u ? 15u : 14u,
                                n + (kind == 1u ? 16u : 0u), write),
                 may ? G4MH_EXC_NONE : G4MH_EXC_PIE);
        g4mh_hv_enter(g_c, G4MH_VM_HOST);
        g_c->psw = 0u;
    }
}

/* ------------------------------------------------------------------ */
/* Exceptions                                                          */
/* ------------------------------------------------------------------ */

/*
 * Tables 4.1 and 4.12 to 4.14: whose each is, from a guest, by the GMCFG
 * that says so; what is saved and where it goes. And the same from the
 * host's mode, whose it always is.
 */
static void test_exceptions(void)
{
    enum { GUEST, HOST, GMP, HMP, GSYSE };
    static const struct {
        uint32_t cause;
        uint16_t offset;
        bool fe, ep;
        uint8_t whose;
    } k[] = {
        {G4MH_EXC_SYSERR_BANK, 0x10u, true, true, GSYSE},
        {G4MH_EXC_SYSERR_RESBANK, 0x10u, true, true, GSYSE},
        {0xF000u, 0x20u, false, true, HOST},
        {0xF01Fu, 0x20u, false, true, HOST},
        {G4MH_EXC_FETRAP + 3u, 0x30u, true, true, GUEST},
        {G4MH_EXC_TRAP0 + 7u, 0x40u, false, true, GUEST},
        {G4MH_EXC_TRAP1 + 7u, 0x50u, false, true, GUEST},
        {G4MH_EXC_RIE, 0x60u, true, true, GUEST},
        {G4MH_EXC_UCPOP, 0x80u, true, true, GUEST},
        {0x90u | G4MH_EXC_D_SX, 0x90u, true, true, GMP},
        {0x91u | G4MH_EXC_D_SW, 0x90u, true, true, GMP},
        {0x95u | G4MH_EXC_D_SR, 0x90u, true, true, GMP},
        {0x98u | G4MH_EXC_D_SX, 0x90u, true, true, HMP},
        {0x99u | G4MH_EXC_D_SW, 0x90u, true, true, HMP},
        {0x9Du | G4MH_EXC_D_SR, 0x90u, true, true, HMP},
        {G4MH_EXC_PIE, 0xA0u, true, true, GUEST},
        {G4MH_EXC_MAE, 0xC0u, true, true, GUEST},
        {0xD000u | 6u << 16 | 77u, 0xD0u, false, true, HOST},
        {0xD800u | 6u << 16, 0xD0u, false, true, HOST},
        {G4MH_EXC_FENMI, 0xE0u, true, false, HOST},
    };
    static const uint32_t cfg[] = {0u, 1u, 2u, 16u, 19u};
    /* The host's PSW and a guest's, each with what the other has not. */
    const uint32_t hpsw = 0x00300000u | G4MH_PSW_CY;
    const uint32_t gpsw = 0x00500000u | G4MH_PSW_EBV | G4MH_PSW_UM | G4MH_PSW_Z;

    for (unsigned i = 0u; i < sizeof(k) / sizeof(k[0]) * 5u * 4u; i++) {
        const unsigned row = i / 20u;
        const uint32_t gmcfg = cfg[i % 5u];
        const uint32_t ebv = ((i / 5u) & 1u) != 0u ? G4MH_PSW_EBV : 0u;
        const bool guest = ((i / 5u) & 2u) != 0u;
        const unsigned w = k[row].whose;
        const bool host =
            !guest || w == HOST || (w == GMP && (gmcfg & 1u) != 0u) ||
            (w == HMP && (gmcfg & 2u) != 0u) ||
            (w == GSYSE && (gmcfg & 16u) != 0u);
        const uint32_t was = host ? hpsw | ebv : gpsw;
        uint32_t psw = (was & ~G4MH_PSW_UM) | G4MH_PSW_ID;
        const unsigned pc = k[row].fe ? 2u : 0u; /* FEPC, EIPC */
        const uint32_t code = k[row].cause;
        const int failed = g_failures;

        psw = k[row].ep ? psw | G4MH_PSW_EP : psw & ~G4MH_PSW_EP;
        psw |= k[row].fe ? G4MH_PSW_NP : 0u;
        if (!shipped(false)) {
            return;
        }
        bases();
        wr(2u, G4MH_SR_INTCFG, 2u);
        wr(1u, G4MH_SR_GMCFG, gmcfg);
        for (unsigned r = 0u; r < 4u; r++) {
            wr(9u, r, 0u);
        }
        wr(9u, 13u, 0xEEu);
        wr(9u, 14u, 0xFEu);
        wr(9u, 5u, gpsw);
        wr(0u, G4MH_SR_PSW, hpsw | ebv);
        if (guest) {
            to_guest(5u, hpsw | ebv);
        }
        g_c->fault_addr = 0x12340000u;
        for (unsigned r = 0u; r < 4u; r++) {
            g_c->sr[0][r] = 0u;
            g_c->sr[9][r] = 0u;
        }
        g_c->sr[0][G4MH_SR_EIPSWH] = 0x100u;
        g_c->sr[0][G4MH_SR_FEPSWH] = 0x100u;
        g4mh_cpu_exception(g_c, code, RAM + 0x246u);

        CHECK_EQ(g_c->vm, host ? G4MH_VM_HOST : G4MH_VM_GUEST);
        CHECK_EQ(rd(0u, pc), RAM + 0x246u);
        CHECK_EQ(rd(0u, pc + 1u), was);
        CHECK_EQ(rd(0u, 2u - pc), 0u); /* the other level's is not touched */
        CHECK_EQ(rd(0u, k[row].fe ? 14u : 13u), code);
        CHECK_EQ(rd(0u, G4MH_SR_PSW), psw);
        CHECK_EQ(g_c->pc, (!host        ? GBASE
                           : ebv != 0u ? HBASE
                                       : RBASE) +
                              k[row].offset);
        CHECK_EQ(g_c->sr[0][G4MH_SR_PSWH],
                 !guest  ? 0u
                 : host ? 0x500u /* GPID is kept */
                         : 0x80000500u);
        CHECK_EQ(g_c->sr[0][k[row].fe ? G4MH_SR_FEPSWH : G4MH_SR_EIPSWH],
                 !host   ? 0x100u
                 : guest ? 0x80000500u
                         : 0u);
        CHECK_EQ(g_c->sr[0][k[row].fe ? G4MH_SR_EIPSWH : G4MH_SR_FEPSWH],
                 0x100u);
        if ((code & 0xF0u) == 0x90u && code < 0xD000u) {
            CHECK_EQ(rd(2u, G4MH_SR_MEA), 0x12340000u);
        }
        if (guest && host) { /* the guest as it was */
            CHECK_EQ(rd(9u, 5u), gpsw);
            CHECK_EQ(rd(9u, 0u) | rd(9u, 1u) | rd(9u, 2u) | rd(9u, 3u), 0u);
            CHECK_EQ(rd(9u, 13u), 0xEEu);
            CHECK_EQ(rd(9u, 14u), 0xFEu);
        }
        if (g_failures != failed) {
            printf("  cause %05x gmcfg %02x ebv %u guest %u\n", (unsigned)code,
                   (unsigned)gmcfg, ebv != 0u, guest);
            return;
        }
    }
}

/* The returns: a guest's own is within it, and leaves ISPR alone. */
static void test_returns(void)
{
    if (!shipped(false)) {
        return;
    }
    for (unsigned fe = 0u; fe < 2u; fe++) {
        const unsigned pc = fe * 2u;

        wr(2u, G4MH_SR_INTCFG, 0u);
        g_c->sr[2][G4MH_SR_ISPR] = 0x0011u;
        wr(0u, G4MH_SR_PSW, 0u);
        wr(9u, 5u, G4MH_PSW_NP);
        to_guest(3u, G4MH_PSW_CY);
        CHECK_EQ(g_c->sr[2][G4MH_SR_ISPR], 0x0010u); /* the host's EIRET */
        CHECK_EQ(g_c->sr[9][G4MH_SR_GMPSW], G4MH_PSW_CY);
        wr(0u, pc, 0x500u);
        wr(0u, pc + 1u, G4MH_PSW_UM | G4MH_PSW_CU0 | G4MH_PSW_SAT);
        CHECK_EQ(g4mh_cpu_eret(g_c, fe != 0u), 0x500u);
        CHECK_EQ(g_c->vm, G4MH_VM_GUEST);
        CHECK_EQ(rd(0u, G4MH_SR_PSWH), 0x80000300u);
        /* EBV stays 1 and CU0 is not this guest's to have. */
        CHECK_EQ(g_c->psw, G4MH_PSW_UM | G4MH_PSW_EBV | G4MH_PSW_SAT);
        CHECK_EQ(g_c->sr[2][G4MH_SR_ISPR], 0x0010u);
        CHECK_EQ(g_c->sr[9][G4MH_SR_GMPSW], G4MH_PSW_CY);
        g4mh_cpu_exception(g_c, G4MH_EXC_HVTRAP, 0u);

        /* In the host with GM clear: the host goes on, GPID as saved. */
        wr(0u, fe != 0u ? G4MH_SR_FEPSWH : G4MH_SR_EIPSWH, 0x200u);
        wr(0u, fe != 0u ? G4MH_SR_EIPSWH : G4MH_SR_FEPSWH, 0x80000100u);
        (void)g4mh_cpu_eret(g_c, fe != 0u);
        CHECK_EQ(g_c->vm, G4MH_VM_HOST);
        CHECK_EQ(rd(0u, G4MH_SR_PSWH), 0x200u);
    }
    /* With HVE clear neither pair is looked at. */
    wr(0u, G4MH_SR_EIPSWH, 0x80000100u);
    g4mh_hv_enable(g_c, false);
    (void)g4mh_cpu_eret(g_c, false);
    CHECK_EQ(g_c->vm, G4MH_VM_OFF);
}

/* ------------------------------------------------------------------ */
/* The MPU                                                             */
/* ------------------------------------------------------------------ */

#if G4MH_EXT_MPU
#define AREA (RAM + 0x4000u)

static void entry(unsigned e, uint32_t lo, uint32_t hi, uint32_t at)
{
    wr(5u, G4MH_SR_MPIDX, e);
    wr(5u, G4MH_SR_MPLA, lo);
    wr(5u, G4MH_SR_MPUA, hi);
    wr(5u, G4MH_SR_MPAT, at);
}

/*
 * Tables 5.3 to 5.9: which entries judge an access, by the mode, and whose
 * cause is reported. One entry on each side of MPCFG.HBE, either of which
 * lets the access through or not.
 */
static void test_violations(void)
{
    const unsigned hbe = G4MH_MPU_ENTRIES / 2u;
    const uint32_t open = G4MH_MPAT_E | G4MH_MPAT_RG | G4MH_MPAT_WG | 0x3Fu;

    for (unsigned i = 0u; i < 3u * 16u * 3u; i++) {
        const unsigned mode = i / 48u; /* G4MH_VM_* */
        const bool own = (i & 1u) != 0u;   /* the entry below HBE allows it */
        const bool hosts = (i & 2u) != 0u; /* the one from HBE up */
        const bool mpe = (i & 4u) != 0u;
        const bool gmpe = (i & 8u) != 0u;
        const unsigned kind = (i / 16u) % 3u;
        uint32_t code, want, got, v;

        if (!shipped(false)) {
            return;
        }
        if (mode == G4MH_VM_OFF) {
            g4mh_hv_enable(g_c, false);
        }
        wr(5u, G4MH_SR_MPCFG, hbe << 8);
        entry(0u, AREA, AREA + 0xFFu, own ? open : 0u);
        entry(hbe, AREA, AREA + 0xFFu, hosts ? open : 0u);
        /* Two entries of the wrong side's, that would let it through. */
        if (mode == G4MH_VM_HOST && !hosts) {
            entry(1u, AREA, AREA + 0xFFu, open);
        }
        if (mode == G4MH_VM_GUEST) {
            wr(9u, 25u,
               G4MH_MPM_SVP | (mpe ? G4MH_MPM_MPE : 0u) |
                   (gmpe ? G4MH_MPM_GMPE : 0u));
            wr(9u, 5u, 0u);
            to_guest(4u, 0u);
        } else {
            wr(5u, G4MH_SR_MPM,
               G4MH_MPM_SVP | (mpe ? G4MH_MPM_MPE : 0u) |
                   (gmpe ? G4MH_MPM_GMPE : 0u));
            CHECK_EQ(rd(5u, G4MH_SR_MPM), mpe ? 3u : 2u);
        }
        switch (mode) {
        case G4MH_VM_OFF: /* all of them, together */
            code = mpe && !own && !hosts ? 0x90u : 0u;
            break;
        case G4MH_VM_HOST:
            code = mpe && !hosts ? 0x98u : 0u;
            break;
        default:
            code = mpe && !own ? 0x90u : gmpe && !hosts ? 0x98u : 0u;
            break;
        }
        want = G4MH_EXC_NONE;
        if (code != 0u) {
            want = kind == 0u   ? (code + 1u) | G4MH_EXC_D_SR
                   : kind == 1u ? (code + 1u) | G4MH_EXC_D_SW
                                : code | G4MH_EXC_D_SX;
        }
        got = kind == 0u   ? g4mh_load(g_c, AREA + 8u, 4u, false, &v)
              : kind == 1u ? g4mh_store(g_c, AREA + 8u, 4u, 5u)
              : (g_c->mpu_active &&
                 !g4mh_fetch_permitted(g_c, AREA + 8u, false))
                  ? g4mh_mip(g_c, AREA + 8u)
                  : G4MH_EXC_NONE;
        CHECK_EQ(got, want);
        if (want != G4MH_EXC_NONE) {
            CHECK_EQ(g_c->fault_addr, AREA + 8u);
        }
        if (got != want) {
            printf("  mode %u own %u hosts %u mpe %u gmpe %u kind %u\n", mode,
                   own, hosts, mpe, gmpe, kind);
        }
    }
}

static uint32_t word(uint32_t at);
static void at(uint32_t off);
static void mov(uint32_t v, unsigned r);
static void addi(int v, unsigned r);

/* Two sides that refuse at once, and one of them half of it: which is it? */
static void test_violations_shared(void)
{
    const unsigned hbe = G4MH_MPU_ENTRIES / 2u;
    const uint32_t open = G4MH_MPAT_E | G4MH_MPAT_RG | G4MH_MPAT_WG | 0x3Fu;
    const uint32_t no_w = open & ~(G4MH_MPAT_SW | G4MH_MPAT_UW);
    const uint32_t no_r = open & ~(G4MH_MPAT_SR | G4MH_MPAT_UR);
    const uint32_t w[4] = {1u, 2u, 3u, 4u};
    g4mh_exc_t e;
    uint32_t lo, hi, q[4];

    /* The words of the areas: the guest's own allow the first two and the
     * host's the last two, but for the third step. */
    if (!shipped(false)) {
        return;
    }
    wr(5u, G4MH_SR_MPCFG, hbe << 8);
    entry(0u, AREA, AREA + 7u, open);
    entry(hbe, AREA + 4u, AREA + 15u, open);
    wr(9u, G4MH_SR_GMMPM, G4MH_MPM_SVP | G4MH_MPM_MPE | G4MH_MPM_GMPE);
    to_guest(1u, 0u);
    /* A doubleword is one access: where both refuse it is the guest's. */
    CHECK_EQ(g4mh_load_dw(g_c, AREA, &lo, &hi), 0x98u + 1u + G4MH_EXC_D_SR);
    CHECK_EQ(g4mh_load_dw(g_c, AREA + 4u, &lo, &hi),
             0x91u | G4MH_EXC_D_SR | G4MH_EXC_D_MS);
    CHECK_EQ(g4mh_store_dw(g_c, AREA, 1u, 2u), 0x99u | G4MH_EXC_D_SW);
    CHECK_EQ(g4mh_store_dw(g_c, AREA + 4u, 1u, 2u),
             0x91u | G4MH_EXC_D_SW | G4MH_EXC_D_MS);
    CHECK_EQ(g_c->fault_addr, AREA + 4u);
    CHECK_EQ(g4mh_load_qw(g_c, AREA, q), 0x91u | G4MH_EXC_D_SR);
    CHECK_EQ(g4mh_store_qw(g_c, AREA, w), 0x91u | G4MH_EXC_D_SW);
    CHECK_EQ(word(AREA), 0u); /* and none of it has happened */
    /* An instruction is its halfwords, and the first refused one's: MOV
     * imm32 is refused by the host at the first and by the guest at the
     * last. */
    at(AREA - RAM + 2u);
    mov(0x12345678u, 5u);
    CHECK_EQ(g4mh_mip(g_c, AREA + 2u), 0x98u | G4MH_EXC_D_SX);
    CHECK(!g4mh_fetch_permitted(g_c, AREA + 2u, false));
    at(AREA - RAM + 4u);
    mov(0x12345678u, 5u);
    CHECK_EQ(g4mh_mip(g_c, AREA + 4u), 0x90u | G4MH_EXC_D_SX);
    CHECK_EQ(g_c->fault_addr, AREA + 4u);
    at(AREA - RAM + 6u); /* one that ends where the guest's area does */
    addi(1, 5u);
    CHECK(g4mh_fetch_permitted(g_c, AREA + 6u, false));

    /* GMPE is no matter of SVP, which opens the guest's own alone. */
    g4mh_hv_enter(g_c, G4MH_VM_HOST);
    wr(9u, G4MH_SR_GMMPM, G4MH_MPM_MPE | G4MH_MPM_GMPE);
    to_guest(1u, 0u);
    CHECK_EQ(g4mh_load(g_c, AREA + 8u, 4u, false, &lo), G4MH_EXC_NONE);
    CHECK_EQ(g4mh_load(g_c, AREA, 4u, false, &lo), 0x99u | G4MH_EXC_D_SR);

    /* A read-modify-write that each refuses half of: the guest's half, and
     * nothing of the host's, whichever half it is. */
    for (unsigned i = 0u; i < 2u; i++) {
        if (!shipped(false)) {
            return;
        }
        wr(5u, G4MH_SR_MPCFG, hbe << 8);
        entry(0u, AREA, AREA + 15u, i == 0u ? no_w : no_r);
        entry(hbe, AREA, AREA + 15u, i == 0u ? no_r : no_w);
        wr(9u, G4MH_SR_GMMPM, G4MH_MPM_SVP | G4MH_MPM_MPE | G4MH_MPM_GMPE);
        to_guest(1u, 0u);
        CHECK(g4mh_rmw_ptr(g_c, AREA, 1u, true, &e) == NULL);
        CHECK_EQ(e, 0x91u | G4MH_EXC_D_RMW |
                        (i == 0u ? G4MH_EXC_D_SW : G4MH_EXC_D_SR));
    }
}

/*
 * The setting check (tables 5.7 to 5.9): the answer of each kind of entry
 * in MCR's two upper bytes, and of both together in the lowest; and that a
 * span over 0 or 80000000H has none. The entry of the guests' allows a user
 * to read and a supervisor to run, the host's a user to read and write; and
 * HBE leaves one side without any at 0 and past the last.
 */
static void test_check(void)
{
    enum { URE = 1, UWE = 2, UXE = 4, SRE = 8, SWE = 16, SXE = 32, OV = 256 };
    static const struct {
        uint32_t mca, mcs;
        bool ov;
    } span[] = {
        {AREA, 0x100u, false},          {AREA + 0xFCu, 4u, false},
        {0u, 0xFFFFFFFFu, true},        {0x7FFFFFFFu, 2u, true},
        {0x7FFFFFFFu, 1u, false},       {0x80000000u, 1u, false},
        {0xFFFFFFFCu, 4u, false},       {0xFFFFFFFCu, 5u, true},
        {AREA, 0u, true},               {0x7FFFFFFEu, 3u, true},
    };
    static const uint8_t hbes[] = {0u, 1u, G4MH_MPU_ENTRIES / 2u,
                                   G4MH_MPU_ENTRIES, 63u};
    const uint32_t rw = G4MH_MPAT_E | G4MH_MPAT_RG | G4MH_MPAT_WG;

    if (!shipped(false)) {
        return;
    }
    for (unsigned i = 0u; i < 10u * 5u * 8u * 3u; i++) {
        const unsigned s = i % 10u;
        const unsigned hbe = hbes[(i / 10u) % 5u];
        const unsigned mpm = (i / 50u) % 8u;
        const unsigned vm = i / 400u;
        const bool mpe = (mpm & 1u) != 0u;
        const bool svp = (mpm & 2u) != 0u;
        const bool gmpe = (mpm & 4u) != 0u;
        const bool in = s < 2u; /* the area, and not a place in none */
        /* Entry 0 the guests', unless none is; the last the host's. */
        const uint32_t e0 = in ? URE | SXE : 0u;
        const uint32_t e_last = in ? URE | UWE : 0u;
        const uint32_t guests =
            (hbe > 0u ? e0 : 0u) | (hbe >= G4MH_MPU_ENTRIES ? e_last : 0u);
        const uint32_t hosts =
            (hbe == 0u ? e0 : 0u) | (hbe < G4MH_MPU_ENTRIES ? e_last : 0u);
        const uint32_t sv = svp ? 0u : SRE | SWE | SXE;
        uint32_t h, g, want;

        g_c->psw = 0u;
        wr(5u, G4MH_SR_MPM, 0u);
        wr(5u, G4MH_SR_MPCFG, hbe << 8);
        entry(0u, AREA, AREA + 0xFFu, rw | G4MH_MPAT_UR | G4MH_MPAT_SX);
        entry(G4MH_MPU_ENTRIES - 1u, AREA, AREA + 0xFFu,
              rw | G4MH_MPAT_UR | G4MH_MPAT_UW);
        if (vm == G4MH_VM_OFF) {
            g4mh_hv_enable(g_c, false);
            wr(5u, G4MH_SR_MPM, mpm);
            h = g = 0u;
            want = !mpe            ? 0x3Fu
                   : span[s].ov ? (uint32_t)OV | sv
                                : e0 | e_last | sv;
        } else if (vm == G4MH_VM_HOST) {
            wr(5u, G4MH_SR_MPM, mpm);
            h = !mpe ? 0x3Fu : (span[s].ov ? 0u : hosts) | sv;
            g = 0x3Fu;
            want = h | (mpe && span[s].ov ? (uint32_t)OV : 0u);
        } else {
            wr(9u, 25u, mpm);
            to_guest(1u, 0u);
            h = !gmpe ? 0x3Fu : span[s].ov ? 0u : hosts;
            g = !mpe ? 0x3Fu : (span[s].ov ? 0u : guests) | sv;
            want = (h & g) |
                   ((mpe || gmpe) && span[s].ov ? (uint32_t)OV : 0u);
        }
        wr(5u, G4MH_SR_MCA, span[s].mca);
        wr(5u, G4MH_SR_MCS, span[s].mcs);
        wr(5u, G4MH_SR_MCC, 1u);
        CHECK_EQ(rd(5u, G4MH_SR_MCR), want | g << 16 | h << 24);
        if (rd(5u, G4MH_SR_MCR) != (want | g << 16 | h << 24)) {
            printf("  span %u, HBE %u, MPM %u, mode %u\n", s, hbe, mpm, vm);
        }
        wr(5u, G4MH_SR_MCR, ~0u); /* what can be written there, OV and all */
        CHECK_EQ(rd(5u, G4MH_SR_MCR),
                 vm == G4MH_VM_OFF ? 0x13Fu : 0x3F3F013Fu);
        wr(5u, G4MH_SR_MCR, 0u);
        CHECK_EQ(rd(5u, G4MH_SR_MCR), 0u);
        g4mh_hv_enable(g_c, true);
        g4mh_hv_enter(g_c, G4MH_VM_HOST);
    }
}

/* A guest writes its own entries and not the host's; the host both. HBE is
 * undefined, and all of the entries the conventional mode's, without HVE. */
static void test_entries(void)
{
    const unsigned hbe = G4MH_MPU_ENTRIES / 2u;

    if (!shipped(false)) {
        return;
    }
    wr(5u, G4MH_SR_MPCFG, ~0u);
    CHECK_EQ(rd(5u, G4MH_SR_MPCFG) & 0x3F00u, 0x3F00u);
    wr(5u, G4MH_SR_MPCFG, hbe << 8);
    CHECK_EQ(rd(5u, G4MH_SR_MPCFG) & 0x3F00u, hbe << 8);
    entry(hbe - 1u, 0x100u, 0x1FCu, G4MH_MPAT_E);
    entry(hbe, 0x200u, 0x2FCu, G4MH_MPAT_E);
    to_guest(1u, 0u);
    entry(hbe - 1u, 0x300u, 0x3FCu, 0u);
    entry(hbe, 0x400u, 0x4FCu, 0u);
    CHECK_EQ(rd(5u, G4MH_SR_MPLA), 0x200u); /* and may read them */
    CHECK_EQ(rd(5u, G4MH_SR_MPAT), G4MH_MPAT_E);
    wr(5u, G4MH_SR_MPIDX, hbe - 1u);
    CHECK_EQ(rd(5u, G4MH_SR_MPLA), 0x300u);
    CHECK_EQ(rd(5u, G4MH_SR_MPAT), 0u);
    g4mh_hv_enter(g_c, G4MH_VM_HOST);
    entry(hbe, 0x400u, 0x4FCu, 0u);
    CHECK_EQ(rd(5u, G4MH_SR_MPLA), 0x400u);
    g4mh_hv_enable(g_c, false);
    entry(hbe, 0x500u, 0x5FCu, 0u);
    CHECK_EQ(rd(5u, G4MH_SR_MPLA), 0x500u);
}
#endif /* G4MH_EXT_MPU */

/* ------------------------------------------------------------------ */
/* Interrupts                                                          */
/* ------------------------------------------------------------------ */

/* Four channels, two of each controller's, both PE0's; with FEINT and the
 * pin, all that can ask. */
static const uint16_t k_ch[4] = {0u, 9u, 32u, 700u};

typedef struct {
    bool guest;
    unsigned gpid;
    uint32_t psw, plmr;           /* the running mode's */
    uint32_t hpsw, hplmr, hcfg;   /* the host's, whose this is in it */
    uint32_t ispr;
    bool nmi, fe, fe_masked, bge;
    uint32_t fibd, bgpr, i2bgpr;
    struct {
        uint32_t pri, bind;
        bool asks, masked;
    } ch[4];
} world_t;

static unsigned pick(unsigned n)
{
    return (rnd() >> 7) % n;
}

/* A bind register: the host's, this guest's, or another's. */
static uint32_t some_bind(unsigned gpid)
{
    switch (pick(3u)) {
    case 0u:
        return pick(8u) << 8; /* GPID says nothing with GM clear */
    case 1u:
        return 0x8000u | gpid << 8;
    default:
        return 0x8000u | pick(8u) << 8;
    }
}

static uint32_t some_psw(void)
{
    uint32_t v = (uint32_t)pick(64u) << 20;

    v |= pick(4u) == 0u ? G4MH_PSW_ID : 0u;
    v |= pick(4u) == 0u ? G4MH_PSW_NP : 0u;
    v |= pick(2u) == 0u ? 0x3Fu << 20 : 0u;
    return v;
}

static void eeic(unsigned ch, uint32_t v)
{
    const emu_dev_ops_t *const ops = ch < 32u ? &g4mh_intc1_ops : &g4mh_intc2_ops;

    (void)ops->write(g_c->intc,
                     (ch < 32u ? G4MH_INTC1_EEIC : G4MH_INTC2_EEIC) + 4u * ch,
                     4u, v);
}

static bool asks(unsigned ch)
{
    const emu_dev_ops_t *const ops = ch < 32u ? &g4mh_intc1_ops : &g4mh_intc2_ops;
    uint32_t v = 0u;

    g4mh_hv_enter(g_c, G4MH_VM_HOST); /* who may read any */
    g_c->psw &= ~G4MH_PSW_UM;
    (void)ops->read(g_c->intc,
                    (ch < 32u ? G4MH_INTC1_EEIC : G4MH_INTC2_EEIC) + 4u * ch,
                    4u, &v);
    return (v & G4MH_EEIC_EIRF) != 0u;
}

static void draw(world_t *w)
{
    w->guest = pick(4u) != 0u;
    w->gpid = pick(8u);
    w->hpsw = some_psw();
    w->hplmr = pick(3u) != 0u ? 63u : pick(64u);
    w->hcfg = pick(2u) != 0u ? 2u : 0u;
    w->hpsw &= w->hcfg != 0u ? ~0u : ~(0x3Fu << 20);
    w->ispr = pick(2u) != 0u ? 0u : 1u << pick(16u);
    w->psw = w->guest ? some_psw() | G4MH_PSW_EBV : w->hpsw;
    w->plmr = w->guest ? (pick(3u) != 0u ? 63u : pick(64u)) : w->hplmr;
    w->nmi = pick(16u) == 0u;
    w->fe = pick(3u) == 0u;
    w->fe_masked = pick(4u) == 0u;
    w->bge = pick(2u) != 0u;
    w->fibd = some_bind(w->gpid);
    w->bgpr = pick(64u);
    w->i2bgpr = pick(64u);
    for (unsigned i = 0u; i < 4u; i++) {
        /* Close together, for the ties. */
        w->ch[i].pri = pick(2u) != 0u ? pick(64u) : 14u + pick(4u);
        w->ch[i].bind = some_bind(w->gpid);
        w->ch[i].asks = pick(2u) != 0u;
        w->ch[i].masked = pick(6u) == 0u;
    }
}

static void build(const world_t *w)
{
    g4mh_intc_t *const ic = g_c->intc;

    g4mh_intc_init(ic, g_c, NULL, ic->intc2);
    (void)g4mh_intc1_ops.write(ic, G4MH_INTC1_IHVCFG, 4u, 1u);
    (void)g4mh_intc1_ops.write(ic, G4MH_INTC1_EIBG, 4u, w->bgpr);
    (void)g4mh_intc1_ops.write(ic, G4MH_INTC1_FIBG, 4u, w->bge);
    (void)g4mh_intc1_ops.write(ic, G4MH_INTC1_FIBD, 4u, w->fibd);
    (void)g4mh_intc2_ops.write(ic, G4MH_INTC2_I2EIBG, 4u, w->i2bgpr);
    for (unsigned i = 0u; i < 4u; i++) {
        const unsigned n = k_ch[i];

        (void)(n < 32u ? &g4mh_intc1_ops : &g4mh_intc2_ops)
            ->write(ic,
                    (n < 32u ? G4MH_INTC1_EIBD : G4MH_INTC2_EIBD) + 4u * n, 4u,
                    w->ch[i].bind);
        eeic(n, w->ch[i].pri | (w->ch[i].masked ? G4MH_EEIC_EIMK : 0u));
        if (w->ch[i].asks) {
            g4mh_intc_raise(ic, n);
        }
    }
    (void)g4mh_fenc_ops.write(ic, G4MH_FEINC_PE(0u) + 4u, 4u,
                              w->fe_masked ? 7u : 6u);
    if (w->fe) {
        g4mh_intc_raise_fe(ic, G4MH_FEINT_SWDT);
    }
    if (w->nmi) {
        g4mh_intc_raise_nmi(ic);
    }
    wr(2u, G4MH_SR_INTCFG, w->hcfg);
    wr(2u, G4MH_SR_PLMR, w->hplmr);
    g_c->sr[2][G4MH_SR_ISPR] = w->ispr;
    wr(9u, 22u, w->plmr);
    wr(9u, 5u, w->psw);
    g_c->psw = 0u;
    if (w->guest) {
        const uint32_t ispr = w->ispr;

        g_c->psw = G4MH_PSW_EP; /* so that EIRET leaves ISPR */
        to_guest(w->gpid, w->hpsw);
        CHECK_EQ(g_c->sr[2][G4MH_SR_ISPR], ispr);
    } else {
        wr(0u, G4MH_SR_PSW, w->hpsw);
    }
    CHECK_EQ(g_c->psw & ~G4MH_PSW_EBV, w->psw & ~G4MH_PSW_EBV);
}

/* Tables 9.1, 4.1, 4.7 and 4.8, and 3.4 to 3.9 for IMSR. */
enum { NOTHING, FENMI, FEINT, EIINT, BGFEINT, BGEIINT, GMFEINT, GMEIINT };

static bool level_open(uint32_t cfg, uint32_t psw, uint32_t ispr, uint32_t pri)
{
    if ((cfg & 2u) != 0u) {
        return pri < ((psw >> 20) & 0x3Fu);
    }
    for (uint32_t p = 0u; p < 16u && p <= pri; p++) {
        if (((ispr >> p) & 1u) != 0u) {
            return false;
        }
    }
    return true;
}

static unsigned model(const world_t *w, int *ch, uint32_t *imsr, bool *wakes)
{
    const bool hid = (w->hpsw & G4MH_PSW_ID) != 0u;
    const bool hnp = (w->hpsw & G4MH_PSW_NP) != 0u;
    const bool id = (w->psw & G4MH_PSW_ID) != 0u;
    const bool np = (w->psw & G4MH_PSW_NP) != 0u;
    const uint32_t mine = 0x8000u | w->gpid << 8;
    uint32_t v = 0u;
    int best = -1;
    bool best_host = false;
    bool fe_host = false, fe_mine = false, fe_other = false;
    unsigned which = NOTHING;

    *wakes = w->nmi;
    if (!w->fe_masked) {
        fe_host = (w->fibd & 0x8000u) == 0u;
        fe_mine = !fe_host && w->guest && w->fibd == mine;
        fe_other = !fe_host && w->guest && w->fibd != mine && w->bge;
        *wakes = *wakes || fe_host || fe_mine || fe_other;
    }
    fe_host = fe_host && w->fe;
    fe_mine = fe_mine && w->fe;
    fe_other = fe_other && w->fe;
    for (unsigned i = 0u; i < 4u; i++) {
        const uint32_t pri = w->ch[i].pri;
        const bool host = (w->ch[i].bind & 0x8000u) == 0u;
        const bool told = w->ch[i].bind == mine ||
                          pri < (k_ch[i] < 32u ? w->bgpr : w->i2bgpr);

        if (w->ch[i].masked || (!host && (!w->guest || !told))) {
            continue;
        }
        *wakes = true;
        if (!w->ch[i].asks) {
            continue;
        }
        if (best < 0 || (host && !best_host) ||
            (host == best_host && pri < w->ch[best].pri)) {
            best = (int)i;
            best_host = host;
        }
    }

    if (fe_host) {
        v |= w->guest ? (hnp ? 1u << 12 : 0u) : (hnp ? 1u << 4 : 0u);
        which = hnp ? NOTHING : FEINT;
    }
    if (best >= 0 && best_host) {
        const uint32_t pri = w->ch[best].pri;
        const uint32_t bit = !level_open(w->hcfg, w->hpsw, w->ispr, pri) ? 1u
                             : pri >= w->hplmr                           ? 2u
                             : hid                                       ? 4u
                             : hnp                                       ? 8u
                                                                         : 0u;

        v |= w->guest ? bit << 8 : bit;
        which = which == NOTHING && bit == 0u ? EIINT : which;
    }
    if (fe_mine || fe_other) {
        v |= np ? 1u << 4 : 0u;
    }
    if (fe_other) {
        v |= hid ? 1u << 10 : hnp ? 1u << 11 : 0u;
        which = which == NOTHING && !np && !hid && !hnp ? BGFEINT : which;
    }
    if (best >= 0 && !best_host) {
        const uint32_t pri = w->ch[best].pri;
        const bool other = w->ch[best].bind != mine;
        const uint32_t bit = pri >= ((w->psw >> 20) & 0x3Fu) ? 1u
                             : pri >= w->plmr                ? 2u
                             : id                            ? 4u
                             : np                            ? 8u
                                                             : 0u;
        const bool kept = other && (hid || hnp);

        v |= bit;
        if (kept && bit != 1u && bit != 2u) {
            v |= hid ? 1u << 10 : 1u << 11;
        }
        if (which == NOTHING && bit == 0u && !kept && other) {
            which = BGEIINT;
        }
        if (which == NOTHING && fe_mine && !np) {
            which = GMFEINT;
        }
        if (which == NOTHING && bit == 0u && !other) {
            which = GMEIINT;
        }
    }
    if (which == NOTHING && fe_mine && !np) {
        which = GMFEINT;
    }
    *imsr = v;
    *ch = best;
    return w->nmi ? FENMI : which;
}

static void test_interrupts(void)
{
    unsigned seen[8] = {0u};

    if (!shipped(false)) {
        return;
    }
    bases();
    for (unsigned turn = 0u; turn < 60000u; turn++) {
        const int failed = g_failures;
        unsigned want, got = NOTHING, pri = 0u;
        int best, ch = -1;
        uint32_t imsr;
        bool wakes, fe;
        world_t w;

        draw(&w);
        build(&w);
        want = model(&w, &best, &imsr, &wakes);
        seen[want]++;
        CHECK_EQ(rd(2u, G4MH_SR_IMSR), imsr);
        CHECK_EQ(g4mh_intc_wakeable(g_c->intc, 0u), wakes);

        for (unsigned r = 0u; r < 4u; r++) {
            g_c->sr[0][r] = g_c->sr[9][r] = 0u;
        }
        g_c->sr[0][13] = g_c->sr[9][13] = 0u;
        g_c->sr[0][14] = g_c->sr[9][14] = 0u;
        fe = g4mh_cpu_pending_fe(g_c);
        if (fe) {
            CHECK(g4mh_cpu_take_fe(g_c, RAM + 0x500u));
        } else if ((ch = g4mh_cpu_pending_irq_pri(g_c, &pri)) >= 0) {
            g4mh_cpu_take_eiint(g_c, (uint32_t)ch, pri, RAM + 0x500u);
        }
        if (fe || ch >= 0) {
            const uint32_t ei = g_c->sr[0][G4MH_SR_EIIC];
            const uint32_t f = g_c->sr[0][G4MH_SR_FEIC];
            const bool guest = g_c->vm == G4MH_VM_GUEST;

            got = f == 0xE0u                      ? FENMI
                  : f == 0xF0u                    ? (guest ? GMFEINT : FEINT)
                  : (ei & 0xF800u) == 0xD800u     ? BGFEINT
                  : (ei & 0xF800u) == 0xD000u     ? BGEIINT
                  : (ei & 0xFC00u) == 0x1000u     ? (guest ? GMEIINT : EIINT)
                                                  : 99u;
            CHECK_EQ(g_c->sr[0][f != 0u ? G4MH_SR_FEPC : G4MH_SR_EIPC],
                     RAM + 0x500u);
            CHECK_EQ(g_c->sr[0][f != 0u ? G4MH_SR_FEPSW : G4MH_SR_EIPSW] &
                         ~G4MH_PSW_EBV,
                     (guest ? w.psw : w.hpsw) & ~G4MH_PSW_EBV);
            CHECK_EQ(rd(0u, G4MH_SR_PSWH),
                     (guest ? G4MH_PSWH_GM : 0u) |
                         (w.guest ? w.gpid << 8
                                  : g_c->sr[0][G4MH_SR_PSWH] & 0x700u));
        }
        CHECK_EQ(got, want);
        if (got == BGFEINT) {
            CHECK_EQ(g_c->sr[0][G4MH_SR_EIIC],
                     0xD800u | ((w.fibd >> 8) & 7u) << 16);
            CHECK_EQ(g_c->pc, RBASE + 0xD0u);
        }
        if (got == BGEIINT) {
            CHECK_EQ(g_c->sr[0][G4MH_SR_EIIC],
                     0xD000u | k_ch[best] | ((w.ch[best].bind >> 8) & 7u) << 16);
            CHECK_EQ(g_c->pc, RBASE + 0xD0u);
            CHECK_EQ(g_c->psw & (0x3Fu << 20), w.hpsw & (0x3Fu << 20));
            CHECK_EQ(g_c->sr[2][G4MH_SR_ISPR], w.ispr);
            CHECK(asks(k_ch[best])); /* it is that guest's still */
        }
        if (got == EIINT || got == GMEIINT) {
            const uint32_t p = w.ch[best].pri;
            const uint32_t cfg = got == GMEIINT ? 2u : w.hcfg;

            CHECK_EQ(ch, k_ch[best]);
            CHECK_EQ(g_c->sr[0][G4MH_SR_EIIC], 0x1000u + k_ch[best]);
            CHECK_EQ(g_c->pc, (got == GMEIINT ? GBASE : RBASE) + 0x100u +
                                  0x10u * (p < 15u ? p : 15u));
            CHECK_EQ(g_c->sr[2][G4MH_SR_ISPR],
                     cfg != 0u || p >= 16u ? w.ispr : w.ispr | 1u << p);
            if (cfg != 0u) {
                CHECK_EQ((g_c->psw >> 20) & 0x3Fu, p);
            }
            CHECK(!asks(k_ch[best]));
        }
        if (g_failures != failed) {
            printf("  turn %u: got %u for %u, guest %u gpid %u psw %08x plmr %u"
                   " hpsw %08x %u cfg %u ispr %x fe %u %u %x bg %u %u %u\n",
                   turn, got, want, w.guest, w.gpid, (unsigned)w.psw,
                   (unsigned)w.plmr, (unsigned)w.hpsw, (unsigned)w.hplmr,
                   (unsigned)w.hcfg, (unsigned)w.ispr, w.fe, w.fe_masked,
                   (unsigned)w.fibd, w.bge, (unsigned)w.bgpr,
                   (unsigned)w.i2bgpr);
            for (unsigned i = 0u; i < 4u; i++) {
                printf("    %u: pri %u bind %x asks %u masked %u\n", k_ch[i],
                       (unsigned)w.ch[i].pri, (unsigned)w.ch[i].bind,
                       w.ch[i].asks, w.ch[i].masked);
            }
            return;
        }
        g4mh_hv_enter(g_c, G4MH_VM_HOST);
    }
    for (unsigned i = 0u; i < 8u; i++) {
        CHECK(seen[i] > 400u); /* each is asked, and often */
    }
}

/* ICSR.PMEI, where there is an ICSR: with HVE clear. */
static void test_icsr(void)
{
    if (!shipped(false)) {
        return;
    }
    for (unsigned plm = 10u; plm <= 12u; plm++) {
        eeic(0u, 11u);
        g4mh_intc_raise(g_c->intc, 0u);
        wr(2u, G4MH_SR_PLMR, plm);
        CHECK_EQ(rd(2u, G4MH_SR_ICSR), 0u);
        g4mh_hv_enable(g_c, false);
        CHECK_EQ(rd(2u, G4MH_SR_ICSR), plm <= 11u);
        eeic(0u, 11u);
        CHECK_EQ(rd(2u, G4MH_SR_ICSR), 0u);
        g4mh_hv_enable(g_c, true);
    }
}

/* The U2B's table 6.14: who may reach INTC1's registers. */
#define OWNER(n) (((n) + 1u) % 3u) /* channel 0 a guest's, for the edges */
static void test_intc1_access(void)
{
    static g4mh_cpu_t other;
    g4mh_intc1_port_t port;

    if (!shipped(false)) {
        return;
    }
    port = (g4mh_intc1_port_t){g_c->intc, &other};
    memset(&other, 0, sizeof(other));
    for (unsigned i = 0u; i < 2u * 2u * 3u * 2u; i++) {
        const bool ihve = (i & 1u) != 0u;
        const bool user = (i & 2u) != 0u;
        const unsigned who = (i / 4u) % 3u; /* the host, guest 3, guest 6 */
        const bool far = i >= 12u;          /* from another PE, by its port */
        const unsigned gpid = who * 3u;
        const emu_dev_ops_t *const ops = far ? &g4mh_intc1_port_ops : &g4mh_intc1_ops;
        void *const ctx = far ? (void *)&port : (void *)g_c->intc;
        g4mh_cpu_t *const by = far ? &other : g_c;
        g4mh_intc_t *const ic = g_c->intc;

        for (uint32_t off = 0u; off < 0x300u; off += off < 0x40u ? 2u : 4u) {
            const uint32_t size = off < 0x40u ? 2u : 4u;
            int n = -1; /* the channel, for one that has one */
            bool own = false, may, hv = false;
            uint32_t v = 0xDEADu;
            g4mh_intc_t was;

            g4mh_intc_init(ic, g_c, NULL, ic->intc2);
            /* A third each; and the host's name the guest that asks, which
             * is nothing without GM. */
            for (unsigned k = 0u; k < 32u; k++) {
                ic->eibd[k] = OWNER(k) == 0u ? gpid << 8
                                             : 0x8000u | OWNER(k) * 3u << 8;
            }
            ic->fibd = 0x8300u;
            ic->eibg = 0x2Au;
            ic->fibg = 1u;
            ic->ihvcfg = ihve;
            by->vm = who == 0u ? G4MH_VM_HOST : G4MH_VM_GUEST;
            by->sr[0][G4MH_SR_PSWH] =
                who == 0u ? 0x300u : G4MH_PSWH_GM | gpid << 8;
            by->psw = user ? G4MH_PSW_UM : 0u;

            if (off < 0x40u) {
                n = (int)(off / 2u);
            } else if (off >= 0x200u && off < 0x280u) {
                n = (int)((off - 0x200u) / 4u);
            } else if (off != 0xF0u) {
                hv = true;
            }
            if (n >= 0) {
                own = OWNER((unsigned)n) == who && who != 0u;
            }
            may = !ihve || (!user && (who == 0u || own ||
                                      (!hv && n < 0)));
            if (!ihve && (off == 0x280u || off == 0x2C0u)) {
                may = false; /* "treated as Reserved" */
            }

            (void)ops->read(ctx, off, size, &v);
            if (!may) {
                CHECK_EQ(v, 0u);
            } else if (off == 0xF0u) {
                CHECK_EQ(v, ~0u);
            } else if (n >= 0) {
                CHECK_EQ(v, size == 2u ? 0x8Fu : G4MH_EEIC_RESET);
            } else if (off == 0x2F0u) {
                CHECK_EQ(v, ihve);
            } else if (off >= 0x100u && off < 0x180u) {
                CHECK_EQ(v, ic->eibd[(off - 0x100u) / 4u]);
            } else {
                CHECK_EQ(v, off == 0x1C0u   ? 0x8300u
                            : off == 0x280u ? 0x2Au
                            : off == 0x2C0u ? 1u
                                            : 0u); /* and the holes */
            }

            memcpy(&was, ic, sizeof(was));
            (void)ops->write(ctx, off, size, 0u);
            if (n >= 0) {
                CHECK_EQ(ic->chan[n], may ? 0u : was.chan[n]);
            } else if (off == 0xF0u) {
                for (unsigned k = 0u; k < 32u; k++) {
                    const bool his = !ihve || (!user && (who == 0u ||
                                                         OWNER(k) == who));

                    CHECK_EQ(ic->chan[k], his ? 0xFu : 0x80000Fu);
                }
            } else if (off >= 0x100u && off < 0x180u) {
                CHECK_EQ(ic->eibd[(off - 0x100u) / 4u],
                         may && ihve ? 0u : was.eibd[(off - 0x100u) / 4u]);
            } else if (off == 0x1C0u) {
                CHECK_EQ(ic->fibd, may && ihve ? 0u : 0x8300u);
            } else if (off == 0x280u) {
                CHECK_EQ(ic->eibg, may ? 0u : 0x2Au);
            } else if (off == 0x2C0u) {
                CHECK_EQ(ic->fibg, may ? 0u : 1u);
            } else if (off == 0x2F0u) {
                CHECK_EQ(ic->ihvcfg, may ? 0u : ihve);
            } else {
                CHECK_EQ(memcmp(&was, ic, sizeof(was)), 0);
            }
        }
    }
    g_c->vm = G4MH_VM_HOST;
}

/* The bits of what binds a channel, and INTC2's half. */
static void test_binds(void)
{
    g4mh_intc_t *ic;
    uint32_t v;

    if (!shipped(false)) {
        return;
    }
    ic = g_c->intc;
#define W1(off, val) (void)g4mh_intc1_ops.write(ic, (off), 4u, (val))
#define W2(off, val) (void)g4mh_intc2_ops.write(ic, (off), 4u, (val))
#define R2(off) (v = 0u, (void)g4mh_intc2_ops.read(ic, (off), 4u, &v), v)
    W1(G4MH_INTC1_EIBD + 4u, ~0u);
    CHECK_EQ(ic->eibd[1], 0x8700u); /* PEID is this PE's, 0, and stays */
    W1(G4MH_INTC1_FIBD, ~0u);
    CHECK_EQ(ic->fibd, 0x8700u);
    W1(G4MH_INTC1_EIBG, ~0u);
    CHECK_EQ(ic->eibg, 0x3Fu);
    W1(G4MH_INTC1_FIBG, ~0u);
    CHECK_EQ(ic->fibg, 1u);
    W1(G4MH_INTC1_IHVCFG, ~0u);
    CHECK_EQ(ic->ihvcfg, 1u);

    W2(G4MH_INTC2_EIBD + 4u * 60u, 0x7FFFFFF8u);
    CHECK_EQ(R2(G4MH_INTC2_EIBD + 4u * 60u), 0x03008700u);
    W2(G4MH_INTC2_EIBD + 4u * 60u, 0x80008105u); /* there is no PE5 */
    CHECK_EQ(R2(G4MH_INTC2_EIBD + 4u * 60u), 0x80008705u);
    W1(G4MH_INTC1_IHVCFG, 0u);
    W2(G4MH_INTC2_EIBD + 4u * 60u, 0u);
    CHECK_EQ(R2(G4MH_INTC2_EIBD + 4u * 60u), 0x8700u);
    W2(G4MH_INTC2_I2EIBG, ~0u);
    CHECK_EQ(R2(G4MH_INTC2_I2EIBG), 0x3Fu);
    W2(G4MH_INTC2_I2EIBG + 4u * 5u, ~0u); /* "R if PEm is hidden" */
    CHECK_EQ(R2(G4MH_INTC2_I2EIBG + 4u * 5u), 0u);
    /* Each PE's its own, and what lies behind the last of them none. */
    for (unsigned m = 0u; m < G4MH_INTC2_PES; m++) {
        ic->intc2->i2eibg[m] = 10u + m;
    }
    for (unsigned m = 0u; m < G4MH_INTC2_PES; m++) {
        CHECK_EQ(R2(G4MH_INTC2_I2EIBG + 4u * m), 10u + m);
        W2(G4MH_INTC2_I2EIBG + 4u * m, 20u + m);
        CHECK_EQ(ic->intc2->i2eibg[m], (m == 0u ? 20u : 10u) + m); /* one PE */
        if (m < 7u) {
            CHECK_EQ(ic->intc2->i2eibg[m + 1u], 11u + m);
        }
    }
    CHECK_EQ(R2(G4MH_INTC2_I2EIBG + 4u * G4MH_INTC2_PES), 0u);

    /* A write that lets one through is told to the core at once. */
    W1(G4MH_INTC1_IHVCFG, 1u);
    eeic(5u, 3u);
    g4mh_intc_raise(ic, 5u);
    to_guest(2u, 0u);
    g4mh_hv_enter(g_c, G4MH_VM_HOST);
    static const uint16_t off[] = {G4MH_INTC1_EIBD + 20u, G4MH_INTC1_FIBD,
                                   G4MH_INTC1_EIBG, G4MH_INTC1_FIBG,
                                   G4MH_INTC1_IHVCFG};

    for (unsigned i = 0u; i < 5u; i++) {
        g_c->irq_dirty = false;
        W1(off[i], 1u);
        CHECK(g_c->irq_dirty);
    }
    g_c->irq_dirty = false;
    W2(G4MH_INTC2_I2EIBG, 1u);
    CHECK(g_c->irq_dirty);
#undef W1
#undef W2
#undef R2
}

/* ------------------------------------------------------------------ */
/* Register banks (section 4.5.1)                                      */
/* ------------------------------------------------------------------ */

static uint32_t word(uint32_t at)
{
    uint32_t v;

    memcpy(&v, &g_mem[at - RAM], 4u);
    return v;
}

static void put(uint32_t at, uint32_t v)
{
    memcpy(&g_mem[at - RAM], &v, 4u);
}

static void test_banks(void)
{
    const uint32_t bank = RAM + 0x8000u;

    for (unsigned i = 0u; i < 2u * 2u * 3u * 2u * 2u; i++) {
        const bool guest = (i & 1u) != 0u;    /* the core is in one */
        const bool guests = (i & 2u) != 0u;   /* the interrupt is one's */
        const unsigned bn = (i / 4u) % 3u;    /* against a ULNR of 1 */
        const bool gsyse = (i / 12u) % 2u != 0u;
        const bool nested = i / 24u != 0u;    /* the host's NP is set */
        unsigned pri = 0u;
        int ch;

        if (!shipped(false) || (guests && !guest)) {
            continue; /* which is no request */
        }
        bases();
        put(RAM + 0x5000u + 5u * 4u, RAM + 0x700u); /* the host's table */
        put(RAM + 0x5400u + 5u * 4u, RAM + 0x800u); /* and the guest's */
        put(bank - 0x64u, 0xA5A5A5A5u);
        wr(1u, G4MH_SR_INTBP, RAM + 0x5000u);
        wr(9u, 20u, RAM + 0x5400u);
        wr(2u, G4MH_SR_RBCR0, 0xFFFFu);
        wr(2u, G4MH_SR_RBCR1, 0u); /* NC: with ID left clear */
        wr(2u, G4MH_SR_RBNR, bn);
        wr(2u, G4MH_SR_RBIP, bank + 0x60u);
        wr(2u, G4MH_SR_INTCFG, 0u); /* the host's ULNR, that is not asked */
        wr(9u, 21u, 1u << 16);
        wr(1u, G4MH_SR_GMCFG, gsyse ? G4MH_GMCFG_GSYSE : 0u);
        wr(9u, 5u, 0x3Fu << 20 | G4MH_PSW_CY);
        eeic(5u, 3u | G4MH_EEIC_EITB);
        (void)g4mh_intc1_ops.write(g_c->intc, G4MH_INTC1_EIBD + 20u, 4u,
                                   guests ? 0x8400u : 0u);
        g4mh_intc_raise(g_c->intc, 5u);
        for (unsigned r = 1u; r < 32u; r++) {
            g_c->r[r] = 0x01010101u * r;
        }
        if (guest) {
            to_guest(4u, nested && guests ? G4MH_PSW_NP : 0u);
        } else {
            wr(0u, G4MH_SR_PSW, 0u);
        }
        ch = g4mh_cpu_pending_irq_pri(g_c, &pri);
        CHECK_EQ(ch, 5);
        g4mh_cpu_take_eiint(g_c, 5u, pri, RAM + 0x400u);
        if (!guests) {
            /* The host's: by the table, and no bank whatever RBCR0 says. */
            CHECK_EQ(g_c->vm, G4MH_VM_HOST);
            CHECK_EQ(g_c->pc, RAM + 0x700u);
            CHECK_EQ(rd(2u, G4MH_SR_RBNR), bn);
            CHECK(!asks(5u));
        } else if (bn <= 1u) {
            const uint32_t top = bank + 0x60u - bn * 0x60u;

            CHECK_EQ(g_c->vm, G4MH_VM_GUEST);
            CHECK_EQ(g_c->pc, RAM + 0x800u);
            CHECK_EQ(rd(2u, G4MH_SR_RBNR), bn + 1u);
            CHECK_EQ(g_c->psw, 3u << 20 | G4MH_PSW_EBV | G4MH_PSW_CY);
            CHECK_EQ(word(top - 4u), RAM + 0x400u);
            CHECK_EQ(word(top - 8u), 0x3Fu << 20 | G4MH_PSW_EBV | G4MH_PSW_CY);
            CHECK_EQ(word(top - 12u), 0x1005u);
            CHECK_EQ(word(top - 0x14u), 0x01010101u);
            CHECK(!asks(5u));
        } else if (gsyse && nested) {
            CHECK_EQ(g_c->pc, RAM); /* the two of them wait */
            CHECK_EQ(g_c->vm, G4MH_VM_GUEST);
            CHECK(asks(5u));
        } else {
            CHECK_EQ(g_c->vm, gsyse ? G4MH_VM_HOST : G4MH_VM_GUEST);
            CHECK_EQ(rd(0u, G4MH_SR_FEIC), 0x1Cu);
            CHECK_EQ(g_c->pc, (gsyse ? RBASE : GBASE) + 0x10u);
            CHECK_EQ(rd(2u, G4MH_SR_RBNR), bn);
            CHECK(asks(5u));
        }
    }
}

#if G4MH_EXT_MPU
/* The table of an interrupt of the host's, read as the host: refused, it
 * is a violation of the host's, 9DH, whatever GMCFG says; a guest's own is
 * by its two sides. */
static void test_table_refused(void)
{
    for (unsigned i = 0u; i < 16u; i++) {
        const bool guests = (i & 1u) != 0u;
        const bool by_own = (i & 2u) != 0u;
        const uint32_t gmcfg = i / 4u;
        const bool host = !guests || (gmcfg & (by_own ? 1u : 2u)) != 0u;

        if (!shipped(false)) {
            return;
        }
        bases();
        wr(1u, G4MH_SR_INTBP, RAM + 0x5000u);
        wr(9u, 20u, RAM + 0x5000u);
        wr(1u, G4MH_SR_GMCFG, gmcfg);
        eeic(5u, 3u | G4MH_EEIC_EITB);
        (void)g4mh_intc1_ops.write(g_c->intc, G4MH_INTC1_EIBD + 20u, 4u,
                                   guests ? 0x8400u : 0u);
        g4mh_intc_raise(g_c->intc, 5u);
        wr(5u, G4MH_SR_MPCFG, 4u << 8);
        /* No entry at all: whichever side is on refuses. */
        wr(5u, G4MH_SR_MPM, guests ? 2u : 3u);
        wr(9u, 25u, !guests ? 2u : by_own ? 3u : 6u);
        wr(9u, 5u, 0x3Fu << 20 | G4MH_PSW_UM);
        to_guest(4u, 0u);
        CHECK_EQ(g4mh_cpu_pending_irq(g_c), 5);
        g4mh_cpu_take_eiint(g_c, 5u, 3u, RAM + 0x400u);
        CHECK_EQ(g_c->vm, host ? G4MH_VM_HOST : G4MH_VM_GUEST);
        CHECK_EQ(rd(0u, G4MH_SR_FEIC),
                 (guests && by_own ? 0x95u : 0x9Du) | G4MH_EXC_D_SR);
        CHECK_EQ(rd(2u, G4MH_SR_MEA), RAM + 0x5014u);
        CHECK_EQ(rd(0u, G4MH_SR_FEPC), RAM + 0x400u);
        CHECK_EQ(rd(0u, G4MH_SR_FEPSWH), host ? 0x80000400u : 0u);
        CHECK_EQ(g_c->pc, (host ? RBASE : GBASE) + 0x90u);
        CHECK(asks(5u));
    }
}
#endif /* G4MH_EXT_MPU */

/* ------------------------------------------------------------------ */
/* Programs, on both backends                                          */
/* ------------------------------------------------------------------ */

static uint32_t g_at; /* where the next halfword goes */

static void at(uint32_t off)
{
    g_at = off;
}

static void op(uint32_t hw)
{
    g_mem[g_at] = (uint8_t)hw;
    g_mem[g_at + 1u] = (uint8_t)(hw >> 8);
    g_at += 2u;
}

static void op2(uint32_t a, uint32_t b)
{
    op(a);
    op(b);
}

#define F1(o, r1, r2) ((uint32_t)(r2) << 11 | (uint32_t)(o) << 5 | (uint32_t)(r1))
static void mov(uint32_t v, unsigned r) /* MOV imm32, reg1 */
{
    op(F1(0x31u, r, 0u));
    op(v & 0xFFFFu);
    op(v >> 16);
}
static void addi(int v, unsigned r) /* ADD imm5, reg2 */
{
    op(F1(0x12u, (unsigned)v & 31u, r));
}
static void ldsr(unsigned r, unsigned bank, unsigned reg)
{
    op2(F1(0x3Fu, r, reg), bank << 11 | 0x20u);
}
static void stsr(unsigned bank, unsigned reg, unsigned r)
{
    op2(F1(0x3Fu, reg, r), bank << 11 | 0x40u);
}
static void ldw(unsigned base, unsigned off, unsigned r)
{
    op2(F1(0x39u, base, r), off | 1u);
}
static void bcond(unsigned cond, uint32_t to)
{
    const uint32_t d = to - g_at;

    op((d >> 4 & 0x1Fu) << 11 | 0x0Bu << 7 | (d >> 1 & 7u) << 4 | cond);
}
static void br_far(uint32_t to) /* JR disp22 */
{
    const uint32_t d = to - g_at;

    op2(0x0780u | (d >> 16 & 0x3Fu), d & 0xFFFEu);
}
static void halt(void)
{
    op2(0x07E0u, 0x0120u);
}
static void eiret(void)
{
    op2(0x07E0u, 0x0148u);
}
static void feret(void)
{
    op2(0x07E0u, 0x014Au);
}
static void hvtrap(unsigned v)
{
    op2(0x07E0u | v, 0x0110u);
}
#define BNZ 0xAu
#define BZ 0x2u

/* Every vector of `base` a HALT, so that one nobody asked for is seen. */
static void halts(uint32_t base)
{
    for (uint32_t v = 0x10u; v < 0x200u; v += 0x10u) {
        at(base - RAM + v);
        halt();
    }
}

/*
 * The three instructions, from every mode: HVTRAP's exception with its
 * return address behind it, and what each is refused for (sections 4.1 and
 * 5 of the software manual).
 */
static void test_instructions(void)
{
    static const struct {
        uint16_t w0, w1;
        bool trap;
    } k[] = {
        {0x07E0u, 0x0110u, true},  /* hvtrap 0 */
        {0x07F1u, 0x0110u, true},  /* hvtrap 17 */
        {0x07E6u, 0x9160u, false}, /* stm.gsr [r6] */
        {0x07E6u, 0x9960u, false}, /* ldm.gsr [r6] */
        {0x0FE0u, 0x0110u, true},  /* and none of these */
        {0x07E0u, 0x0910u, true},
        {0x07E6u, 0xA160u, false},
        {0x07E6u, 0x8960u, false},
    };
    enum { HOST, HOST_USER, INSIDE, INSIDE_USER, OFF, OFF_USER };

    for (unsigned i = 0u; i < 8u * 6u * 2u; i++) {
        const unsigned n = i & 7u;
        const unsigned mode = (i / 8u) % 6u;
        const bool jit = i >= 48u;
        const bool user = (mode & 1u) != 0u;
        const bool host = mode < INSIDE;
        uint32_t want = G4MH_EXC_NONE, retired = 0u, got;
        bool ours;

        if (!shipped(jit)) {
            return;
        }
        at(0x100u);
        op2(k[n].w0, k[n].w1);
        halt();
        halts(RBASE);
        halts(GBASE);
        bases();
        g_c->r[6] = RAM + 0x6003u; /* whose low two bits are not looked at */
        put(RAM + 0x6000u, 0x1234u);
        if (mode >= OFF) {
            g4mh_hv_enable(g_c, false);
        }
        wr(9u, 5u, user ? G4MH_PSW_UM : 0u);
        if (mode == INSIDE || mode == INSIDE_USER) {
            to_guest(5u, 0u);
        } else {
            wr(0u, G4MH_SR_PSW, user ? G4MH_PSW_UM : 0u);
        }
        g_c->sr[0][13] = g_c->sr[0][14] = 0u;
        g_c->sr[9][13] = g_c->sr[9][14] = 0u;
        g_c->pc = RAM + 0x100u;
        (void)emu_core_run(&g_core, 3u, &retired);

        if (n >= 4u || mode >= OFF) {
            want = G4MH_EXC_RIE;
        } else if (user || (!k[n].trap && !host)) {
            want = G4MH_EXC_PIE;
        } else if (k[n].trap) {
            want = 0xF000u + (k[n].w0 & 31u);
        }
        ours = want >= 0xF000u && want != G4MH_EXC_NONE;
        got = g_c->sr[0][ours ? G4MH_SR_EIIC : G4MH_SR_FEIC];
        CHECK_EQ(got, want == G4MH_EXC_NONE ? 0u : want);
        if (want == G4MH_EXC_NONE) {
            CHECK_EQ(g_c->pc, RAM + 0x108u);
            CHECK_EQ(g_c->r[6], RAM + 0x6003u);
            CHECK_EQ(g_c->sr[0][G4MH_SR_EIIC], 0u);
        } else {
            CHECK_EQ(g_c->sr[0][ours ? G4MH_SR_EIPC : G4MH_SR_FEPC],
                     RAM + (ours ? 0x104u : 0x100u));
            CHECK_EQ(g_c->vm, mode >= OFF                 ? G4MH_VM_OFF
                              : ours || host              ? G4MH_VM_HOST
                                                          : G4MH_VM_GUEST);
        }
        if (n == 2u && want == G4MH_EXC_NONE) {
            CHECK_EQ(word(RAM + 0x6000u), g_c->sr[0][G4MH_SR_FPSR]);
        }
        if (n == 3u && want == G4MH_EXC_NONE) {
            CHECK_EQ(g_c->sr[1][G4MH_SR_MCTL], 0u);
        }
        if (got != (want == G4MH_EXC_NONE ? 0u : want)) {
            printf("  %04x %04x, mode %u, jit %u\n", k[n].w0, k[n].w1, mode, jit);
        }
    }
}

/*
 * LDM.GSR and STM.GSR: table 4.11's thirty-six, in its order, each word
 * through the register's own rules; and one that is refused partway, which
 * is resumable and here has loaded nothing.
 */
static void test_gsr(void)
{
    static const struct {
        uint8_t reg, bank;
    } k[] = {
        {6, 0},  {7, 0},  {16, 0}, {17, 0}, {20, 0}, {5, 1},  {11, 1}, {12, 1},
        {15, 2}, {16, 2}, {17, 2}, {18, 2}, {8, 5},  {9, 5},  {11, 5}, {12, 5},
        {16, 5}, {0, 9},  {1, 9},  {2, 9},  {3, 9},  {5, 9},  {6, 9},  {8, 9},
        {13, 9}, {14, 9}, {16, 9}, {17, 9}, {19, 9}, {20, 9}, {21, 9}, {22, 9},
        {24, 9}, {25, 9}, {28, 9}, {29, 9},
    };
    const uint32_t from = RAM + 0x6000u;
    const uint32_t to = RAM + 0x6100u;

    CHECK_EQ(sizeof(k) / sizeof(k[0]), 36u);
    for (unsigned pass = 0u; pass < 2u; pass++) {
        uint32_t want[36], retired = 0u;

        if (!shipped(pass != 0u)) {
            return;
        }
        bases();
        wr(1u, G4MH_SR_GMCFG, 0x30000u);
        /* What each keeps of its word, written one at a time by LDSR. */
        for (unsigned i = 0u; i < 36u; i++) {
            const uint32_t v = 0x5A000000u ^ (i * 0x01234567u);

            put(from + 4u * i, v);
            wr(k[i].bank, k[i].reg, v);
        }
        for (unsigned i = 0u; i < 36u; i++) {
            want[i] = rd(k[i].bank, k[i].reg);
        }
        put(to + 36u * 4u, 0x77777777u);
        for (unsigned i = 0u; i < 36u; i++) {
            wr(k[i].bank, k[i].reg, 0u);
        }
        at(0x100u);
        op2(0x07E6u, 0x9960u); /* ldm.gsr [r6] */
        op2(0x07E7u, 0x9160u); /* stm.gsr [r7] */
        halt();
        g_c->r[6] = from;
        g_c->r[7] = to;
        g_c->pc = RAM + 0x100u;
        (void)emu_core_run(&g_core, 3u, &retired);
        CHECK_EQ(g_c->pc, RAM + 0x10Cu);
        for (unsigned i = 0u; i < 36u; i++) {
            CHECK_EQ(rd(k[i].bank, k[i].reg), want[i]);
            CHECK_EQ(word(to + 4u * i), want[i]);
        }
        CHECK_EQ(word(to + 36u * 4u), 0x77777777u);

#if G4MH_EXT_MPU
        /* The last word past the host's one area: MDP, at it, and MEI's row. */
        halts(RBASE);
        wr(5u, G4MH_SR_MPCFG, 0u);
        entry(0u, RAM, RAM + RAM_SIZE - 1u,
              G4MH_MPAT_E | G4MH_MPAT_RG | G4MH_MPAT_WG | 0x3Fu);
        wr(5u, G4MH_SR_MPM, G4MH_MPM_MPE | G4MH_MPM_SVP);
        for (unsigned i = 0u; i < 36u; i++) {
            want[i] = rd(k[i].bank, k[i].reg);
        }
        for (unsigned store = 0u; store < 2u; store++) {
            const uint32_t end = RAM + RAM_SIZE - 35u * 4u;

            for (unsigned i = 0u; i < 35u; i++) {
                put(end + 4u * i, 0u);
            }
            g_c->r[6] = g_c->r[7] = end;
            g_c->pc = RAM + (store != 0u ? 0x104u : 0x100u);
            g_c->state = EMU_STATE_RUNNING;
            wr(0u, G4MH_SR_PSW, 0u);
            (void)emu_core_run(&g_core, 2u, &retired);
            CHECK_EQ(rd(0u, G4MH_SR_FEIC),
                     0x99u | (store != 0u ? G4MH_EXC_D_SW : G4MH_EXC_D_SR));
            CHECK_EQ(rd(0u, G4MH_SR_FEPC),
                     RAM + (store != 0u ? 0x104u : 0x100u));
            CHECK_EQ(rd(2u, G4MH_SR_MEA), RAM + RAM_SIZE);
            /* LEN 4, REG 0, DS a word, ITYPE 01110B, RW. */
            CHECK_EQ(rd(2u, G4MH_SR_MEI), 0x4000041Cu | store);
            for (unsigned i = 0u; i < 36u; i++) {
                CHECK_EQ(rd(k[i].bank, k[i].reg), want[i]);
            }
        }
#endif
    }
}

/*
 * A guest run by a host, whole: the host starts it by EIRET, the guest
 * computes, faults on the host's MPU entry in the middle of a block, is
 * put on behind it, and calls. Its flags are its own across both, and each
 * of the counters has counted one mode's instructions and events.
 */
#define COUNT(n, cnd, who)                                                     \
    do {                                                                       \
        mov(G4MH_PMCTRL_CEN | (cnd) << 8 | (who), 10u);                        \
        ldsr(10u, G4MH_SELID_PM, (n));                                         \
    } while (0)

static void test_a_guest(void)
{
    const uint32_t body = 0x400u;
    uint32_t counts[2][8];

    for (unsigned pass = 0u; pass < 2u; pass++) {
        uint32_t retired = 0u;
        uint32_t loop, fault;

        if (!shipped(pass != 0u)) {
            return;
        }
        halts(RBASE);
        halts(GBASE);
        bases();

        /* The host. */
        at(0u);
        COUNT(1u, G4MH_PM_CND_INSN, G4MH_PMCTRL_GE(3u));
        COUNT(2u, G4MH_PM_CND_INSN, G4MH_PMCTRL_GE(4u));
        COUNT(3u, G4MH_PM_CND_RESUMABLE, G4MH_PMCTRL_HE);
        COUNT(4u, G4MH_PM_CND_RESUMABLE, G4MH_PMCTRL_GE(3u));
        COUNT(5u, G4MH_PM_CND_CYCLE, G4MH_PMCTRL_GE(3u) | G4MH_PMCTRL_HE);
        COUNT(0u, G4MH_PM_CND_INSN, G4MH_PMCTRL_HE);
        eiret(); /* counted: 1 of the host's */

        /* HVTRAP: read them, and stop. */
        at(RBASE - RAM + 0x20u);
        br_far(0x300u); /* 2 */
        at(0x300u);
        for (unsigned n = 0u; n < 6u; n++) {
            stsr(G4MH_SELID_PM, G4MH_SR_PMCOUNT0 + n, 20u + n);
        }
        halt();
        /* MDP: over the instruction, by FERET. */
        at(RBASE - RAM + 0x90u);
        stsr(0u, G4MH_SR_FEPC, 11u);  /* 3 */
        addi(4, 11u);                 /* 4 */
        ldsr(11u, 0u, G4MH_SR_FEPC);  /* 5 */
        feret();                      /* 6 */

        /* The guest: a loop for the translator, then the refused load with
         * Z set before it in the same block, and Z looked at after. */
        at(body);
        mov(100u, 12u);
        loop = g_at;
        addi(2, 13u);
        addi(-1, 12u);
        bcond(BNZ, loop);
        op(F1(0x0Fu, 0u, 0u)); /* cmp r0, r0: Z */
        fault = g_at;
        ldw(14u, 0u, 15u);
        bcond(BZ, g_at + 6u);
        halt();
        addi(7, 16u);
        op2(0x07E4u, 0x0100u); /* trap 4: resumable, and the guest's own */
        hvtrap(1u);
        at(GBASE - RAM + 0x40u);
        eiret();

        wr(0u, G4MH_SR_EIPSWH, G4MH_PSWH_GM | 3u << 8);
        wr(0u, G4MH_SR_EIPC, RAM + body);
        wr(0u, G4MH_SR_EIPSW, G4MH_PSW_CY); /* the host's, not Z */
        wr(9u, 5u, 0u);
        g_c->r[14] = RAM + 0x7000u;
#if G4MH_EXT_MPU
        /* All of it for the guest but the word at 7000H. */
        wr(5u, G4MH_SR_MPCFG, 1u << 8);
        entry(1u, RAM, RAM + 0x6FFFu,
              G4MH_MPAT_E | G4MH_MPAT_RG | G4MH_MPAT_WG | 0x3Fu);
        wr(9u, 25u, G4MH_MPM_GMPE | G4MH_MPM_SVP);
#else
        g_c->r[14] = 0x01000000u; /* no memory at all */
#endif
        wr(1u, G4MH_SR_GMCFG, G4MH_GMCFG_HMP);
        g_c->pc = RAM;
        for (unsigned turn = 0u; turn < 4u; turn++) {
            (void)emu_core_run(&g_core, 200u, &retired);
        }
        CHECK_EQ(g_c->pc, RAM + 0x31Cu);
        CHECK_EQ(g_c->vm, G4MH_VM_HOST);
        CHECK_EQ(g_c->r[13], 200u);
        CHECK_EQ(g_c->r[16], 7u);
        CHECK_EQ(rd(0u, G4MH_SR_FEIC), 0x99u | G4MH_EXC_D_SR);
        CHECK_EQ(rd(0u, G4MH_SR_FEPC), RAM + fault + 4u);
        CHECK_EQ(rd(2u, G4MH_SR_MEA), g_c->r[14]);
        CHECK_EQ(rd(0u, G4MH_SR_EIIC), 0xF001u);
        /* mov, 300 in the loop, cmp, bz, add, and eiret; not the load, nor
         * TRAP and HVTRAP, which do not retire. */
        CHECK_EQ(g_c->r[21], 1u + 300u + 4u);
        CHECK_EQ(g_c->r[20], 6u);      /* as numbered, before the STSR */
        CHECK_EQ(g_c->r[22], 0u);      /* guest 4 never ran */
        CHECK_EQ(g_c->r[23], 2u);      /* the MDP and the HVTRAP */
        CHECK_EQ(g_c->r[24], 1u);      /* the TRAP */
        CHECK_EQ(g_c->r[25], 305u + 6u + 5u + 2u);
        for (unsigned n = 0u; n < 8u; n++) {
            counts[pass][n] = rd(G4MH_SELID_PM, G4MH_SR_PMCOUNT0 + n);
        }
        if (pass != 0u) {
            emu_jit_stats_t st;

            emu_jit_get_stats(&st);
            CHECK_EQ(st.block_entries != 0u, EMU_HAVE_JIT); /* or both are one */
            for (unsigned n = 0u; n < 8u; n++) {
                CHECK_EQ(counts[1][n], counts[0][n]);
            }
        }
    }
}

/*
 * The events of the counters (table 3.92, and 3.8.1.2 for whose they are):
 * each exception by itself, against eight channels set at random -- what
 * they count, for whom, and by PMSUBCND which.
 */
static void test_events(void)
{
    enum { EI = 1, FE = 2, TERM = 4, RESUM = 8, BG = 16 };
    static const struct {
        uint32_t cause;
        uint8_t is;
        uint16_t ch;
    } k[] = {
        {0x1000u, EI | TERM, 0u},
        {0x1005u, EI | TERM, 5u},
        {0x12BCu, EI | TERM, 700u},
        {0xF0u, FE | TERM, 0u},
        {0xE0u, TERM, 0u},
        {G4MH_EXC_SYSERR_BANK, TERM, 0u},
        {G4MH_EXC_SYSERR_RESBANK, RESUM, 0u},
        {0x95u | G4MH_EXC_D_SR, TERM, 0u}, /* a table's word refused */
        {0x9Du | G4MH_EXC_D_SR, TERM, 0u},
        {0x90u | G4MH_EXC_D_SX, RESUM, 0u},
        {0x91u | G4MH_EXC_D_SR, RESUM, 0u},
        {0x98u | G4MH_EXC_D_SX, RESUM, 0u},
        {0x99u | G4MH_EXC_D_SR, RESUM, 0u},
        {G4MH_EXC_RIE, RESUM, 0u},
        {G4MH_EXC_UCPOP, RESUM, 0u},
        {G4MH_EXC_PIE, RESUM, 0u},
        {G4MH_EXC_MAE, RESUM, 0u},
        {G4MH_EXC_TRAP0, RESUM, 0u},
        {G4MH_EXC_FETRAP, RESUM, 0u},
        {0x8000u, RESUM, 0u}, /* SYSCALL */
        {0x80FFu, RESUM, 0u},
        {0xF005u, RESUM, 0u}, /* HVTRAP */
        {0xD005u | 6u << 16, TERM | BG, 6u},
        {0xD800u | 1u << 16, TERM | BG, 1u},
    };
    static const uint8_t conds[] = {0x20u, 0x20u, 0x21u, 0x22u, 0x23u, 0x24u,
                                    0x25u, 0x26u, 0x01u, 0x1Fu};
    const unsigned n_k = sizeof(k) / sizeof(k[0]);
    unsigned told[2] = {0u, 0u};

    if (!shipped(false)) {
        return;
    }
    for (unsigned turn = 0u; turn < 20000u; turn++) {
        const unsigned i = turn % n_k;
        const unsigned mode = pick(3u); /* G4MH_VM_* */
        const unsigned gpid = pick(3u) == 0u ? 6u : pick(8u);
        uint32_t ctl[8], sub[8], start[8];
        uint32_t who;

        g4mh_hv_enable(g_c, true);
        g_c->psw = 0u;
        for (unsigned n = 0u; n < 8u; n++) {
            ctl[n] = (pick(8u) != 0u ? G4MH_PMCTRL_CEN : 0u) |
                     (uint32_t)conds[pick(sizeof(conds))] << 8 |
                     (uint32_t)(pick(2u) != 0u ? 0xFFu : pick(256u)) << 16 |
                     (uint32_t)pick(2u) << 24;
            sub[n] = pick(3u) == 0u ? 0u
                                    : (pick(2u) != 0u ? k[i].ch : pick(4096u)) |
                                          (uint32_t)pick(2u) << 12 |
                                          (uint32_t)pick(2u) << 4;
            start[n] = pick(4u) == 0u ? ~0u : rnd();
            wr(G4MH_SELID_PM, n, ctl[n]);
            wr(G4MH_SELID_PM, G4MH_SR_PMCOUNT0 + n, start[n]);
            wr(G4MH_SELID_PMSUB, n, sub[n]);
        }
        if (mode == G4MH_VM_OFF) {
            g4mh_hv_enable(g_c, false);
        } else if (mode == G4MH_VM_GUEST) {
            to_guest(gpid, 0u);
        }
        if (mode != G4MH_VM_GUEST && (k[i].is & BG) != 0u) {
            continue; /* which only ends a guest */
        }
        g4mh_cpu_exception(g_c, k[i].cause, 0u);
        who = g_c->vm == G4MH_VM_HOST    ? 1u << 24
              : g_c->vm == G4MH_VM_GUEST ? 1u << (16u + gpid)
                                         : ~0u;
        g4mh_hv_enter(g_c, G4MH_VM_HOST);
        g4mh_hv_enable(g_c, true);
        g_c->psw = 0u;
        for (unsigned n = 0u; n < 8u; n++) {
            const uint32_t cnd = (ctl[n] >> 8) & 0xFFu;
            const bool his = (ctl[n] & who) != 0u || who == ~0u;
            const bool of[6] = {
                (k[i].is & EI) != 0u && his &&
                    ((sub[n] & 0x1000u) == 0u ||
                     (sub[n] & 0xFFFu) == k[i].ch),
                (k[i].is & FE) != 0u && his &&
                    ((sub[n] & 0x10u) == 0u || (sub[n] & 0xFu) == k[i].ch),
                (k[i].is & TERM) != 0u && his,
                (k[i].is & RESUM) != 0u && his,
                (k[i].is & BG) != 0u && ((ctl[n] >> (16u + gpid)) & 1u) != 0u,
                (k[i].is & BG) != 0u &&
                    ((ctl[n] >> (16u + k[i].ch)) & 1u) != 0u,
            };
            const bool one = (ctl[n] & 1u) != 0u && cnd >= 0x20u &&
                             cnd <= 0x25u && of[cnd - 0x20u];
            const uint32_t end = start[n] + (one ? 1u : 0u);

            told[one]++;
            CHECK_EQ(rd(G4MH_SELID_PM, G4MH_SR_PMCOUNT0 + n), end);
            CHECK_EQ(rd(G4MH_SELID_PM, n),
                     ctl[n] | (one && end == 0u ? G4MH_PMCTRL_OVF : 0u));
            if (rd(G4MH_SELID_PM, G4MH_SR_PMCOUNT0 + n) != end) {
                printf("  cause %05x mode %u ctl %08x sub %04x\n",
                       (unsigned)k[i].cause, mode, (unsigned)ctl[n],
                       (unsigned)sub[n]);
            }
        }
    }
    CHECK(told[0] > 10000u);
    CHECK(told[1] > 10000u);
}

/*
 * "The LDSR instruction which starts counting is not included, but the
 * LDSR instruction which stops counting is included" (3.8), in the middle
 * of a block and at both ends of it, by both backends.
 */
static void test_a_span(void)
{
    for (unsigned pass = 0u; pass < 2u; pass++) {
        uint32_t retired = 0u;

        if (!shipped(pass != 0u)) {
            return;
        }
        at(0u);
        mov(G4MH_PMCTRL_CEN | G4MH_PM_CND_INSN << 8 | G4MH_PMCTRL_HE, 10u);
        addi(1, 13u);
        ldsr(10u, G4MH_SELID_PM, 2u);
        addi(1, 13u);
        addi(1, 13u);
        stsr(G4MH_SELID_PM, G4MH_SR_PMCOUNT0 + 2u, 20u);
        addi(1, 13u);
        ldsr(0u, G4MH_SELID_PM, 2u);
        addi(1, 13u);
        stsr(G4MH_SELID_PM, G4MH_SR_PMCOUNT0 + 2u, 21u);
        halt();
        g_c->pc = RAM;
        (void)emu_core_run(&g_core, 100u, &retired);
        CHECK_EQ(g_c->r[13], 5u);
        CHECK_EQ(g_c->r[20], 2u);
        CHECK_EQ(g_c->r[21], 5u);
        CHECK(!g_c->pm_active); /* and nothing more is paid */
    }
}

/* A guest asleep: what is the host's wakes it, in the host's mode, to go
 * on after its HALT; and so does what is another guest's, told of. */
static void test_halted_guest(void)
{
    for (unsigned i = 0u; i < 6u; i++) {
        const bool jit = (i & 1u) != 0u;
        const unsigned kind = i / 2u; /* the host's, its own, another's */
        uint32_t retired = 0u;

        if (!shipped(jit)) {
            return;
        }
        halts(RBASE);
        halts(GBASE);
        bases();
        at(0x100u);
        addi(1, 13u);
        halt();
        addi(1, 13u);
        halt();
        (void)g4mh_intc1_ops.write(g_c->intc, G4MH_INTC1_EIBG, 4u, 63u);
        (void)g4mh_intc1_ops.write(g_c->intc, G4MH_INTC1_EIBD + 20u, 4u,
                                   kind == 0u   ? 0u
                                   : kind == 1u ? 0x8300u
                                                : 0x8400u);
        eeic(5u, 2u);
        wr(9u, 5u, 0x3Fu << 20);
        to_guest(3u, 0u);
        g_c->pc = RAM + 0x100u;
        CHECK_EQ(emu_core_run(&g_core, 50u, &retired), EMU_RUN_WFI);
        CHECK_EQ(emu_core_run(&g_core, 50u, &retired), EMU_RUN_WFI);
        CHECK_EQ(g_c->r[13], 1u);
        g4mh_intc_raise(g_c->intc, 5u);
        (void)emu_core_run(&g_core, 50u, &retired);
        CHECK_EQ(g_c->r[13], 1u); /* the handler sleeps in its turn */
        CHECK_EQ(g_c->vm, kind == 1u ? G4MH_VM_GUEST : G4MH_VM_HOST);
        CHECK_EQ(rd(0u, G4MH_SR_EIIC), kind == 2u ? 0x4D005u : 0x1005u);
        CHECK_EQ(rd(0u, G4MH_SR_EIPC), RAM + 0x106u);
        CHECK_EQ(g_c->pc, (kind == 1u ? GBASE : RBASE) +
                              (kind == 2u ? 0xD0u : 0x120u) + 4u);
        if (kind != 1u) {
            CHECK_EQ(rd(0u, G4MH_SR_EIPSWH), 0x80000300u);
            (void)g4mh_cpu_eret(g_c, false);
            CHECK_EQ(g_c->vm, G4MH_VM_GUEST);
        }
    }
}

#if G4MH_EXT_MPU
#define BODY 0x400u

/* Three turns of a loop that reads AREA, and an HVTRAP; `area` is the
 * place that not everybody may touch. The address of the load. */
static uint32_t a_place(uint32_t area)
{
    const uint32_t all = G4MH_MPAT_RG | G4MH_MPAT_WG;
    uint32_t loop;

    halts(RBASE);
    halts(GBASE);
    bases();
    at(BODY);
    mov(3u, 12u);
    loop = g_at;
    ldw(14u, 0u, 15u);
    addi(1, 13u);
    addi(-1, 12u);
    bcond(BNZ, loop);
    hvtrap(3u);
    g_c->r[14] = AREA;
    wr(1u, G4MH_SR_GMCFG, G4MH_GMCFG_GMP | G4MH_GMCFG_HMP);

    /* Entry 0: the place for SPID 1 in a guest's supervisor mode, and
     * entry 4, the host's, for SPID 3. The rest is everybody's. */
    wr(5u, G4MH_SR_MPCFG, 4u << 8);
    for (unsigned e = 0u; e < 8u; e += 4u) {
        const uint32_t open = G4MH_MPAT_E | all | 0x3Fu;

        wr(5u, G4MH_SR_MPID0 + e / 4u, e == 0u ? 1u : 3u);
        entry(e, area, area + 0x3Fu,
              G4MH_MPAT_E | G4MH_MPAT_SX | G4MH_MPAT_SR |
                  1u << (16u + e / 4u));
        entry(e + 1u, RAM, area - 1u, open);
        entry(e + 2u, area + 0x40u, RAM + RAM_SIZE - 1u, open);
    }
    return loop;
}

typedef struct {
    bool guest, user;
    uint8_t spid, mpm;
    uint16_t refused[2]; /* the code, and the data, out of bounds */
} visit_t;

static void visit(const visit_t *k)
{
    uint32_t retired = 0u;

    g_c->state = EMU_STATE_RUNNING;
    wr(5u, G4MH_SR_MPM, 0u);
    wr(0u, G4MH_SR_PSW, 0u);
    wr(0u, G4MH_SR_FEIC, 0u);
    g_c->r[13] = 0u;
    if (k->guest) {
        wr(9u, 16u, k->spid);
        wr(9u, 25u, k->mpm);
        wr(9u, 5u, k->user ? G4MH_PSW_UM : 0u);
        to_guest(1u, 0u);
    } else {
        wr(1u, G4MH_SR_SPID, k->spid);
        wr(5u, G4MH_SR_MPM, k->mpm);
    }
    g_c->pc = RAM + BODY;
    (void)emu_core_run(&g_core, 40u, &retired);
}

/*
 * What a block may be run for is in its key: the mode, MPM and SPID. One
 * piece of code run round and round by a host and its guests, some of whom
 * may fetch it, or read the word it reads, and some not -- each allowed
 * before the refused, whose turn a block is there for. After the first
 * round nothing is translated and nothing thrown away.
 */
static void test_spid_is_a_context(void)
{
    static const visit_t k[] = {
        {true, false, 1u, 3u, {0u, 0u}},
        {true, false, 2u, 3u, {0x90u, 0x91u}},
        {true, false, 2u, 0u, {0u, 0u}},
        {true, false, 1u, 7u, {0x98u, 0x99u}},
        {false, false, 1u, 1u, {0u, 0u}},
        {false, false, 1u, 3u, {0x98u, 0x99u}},
        {true, false, 1u, 6u, {0x98u, 0x99u}},
        {true, false, 2u, 1u, {0u, 0u}}, /* without SVP, a supervisor's */
        {true, true, 1u, 3u, {0x90u, 0x91u}},
        {false, false, 3u, 3u, {0u, 0u}}, /* which the host's entry names */
    };
    const unsigned n_k = sizeof(k) / sizeof(k[0]);

    for (unsigned run = 0u; run < 4u; run++) {
        const bool jit = (run & 1u) != 0u;
        const unsigned data = run / 2u;
        const uint32_t area = data != 0u ? AREA : RAM + BODY;
        emu_jit_stats_t before = {0}, st;
        uint32_t loop;

        if (!shipped(jit)) {
            return;
        }
        loop = a_place(area);
        for (unsigned turn = 0u; turn < 4u * n_k; turn++) {
            const unsigned i = turn % n_k;
            const uint32_t no = k[i].refused[data];
            const int failed = g_failures;

            if (turn == n_k) {
                emu_jit_get_stats(&before);
            }
            visit(&k[i]);
            CHECK_EQ(g_c->r[13], no != 0u ? 0u : 3u);
            CHECK_EQ(g_c->vm, G4MH_VM_HOST);
            if (no != 0u) {
                CHECK_EQ(rd(0u, G4MH_SR_FEIC) & 0xFFu, no);
                CHECK_EQ(rd(0u, G4MH_SR_FEPC),
                         RAM + (data != 0u ? loop : BODY));
            } else if (!k[i].user) {
                CHECK_EQ(rd(0u, G4MH_SR_EIIC), 0xF003u);
                CHECK_EQ(rd(0u, G4MH_SR_FEIC), 0u);
            }
            if (g_failures != failed) {
                printf("  run %u, turn %u, row %u\n", run, turn, i);
            }
        }
        emu_jit_get_stats(&st);
        if (jit && EMU_HAVE_JIT) {
            CHECK_EQ(st.translations, before.translations);
            CHECK_EQ(st.flushes, before.flushes);
            CHECK(st.block_entries > before.block_entries + 12u);
        }
    }
}

/* HVCFG.HVE is not in the key, being written once a start: without it all
 * the entries are asked, and entry 0 lets SPID 1 at what the host's refuse. */
static void test_enabling_discards(void)
{
    static const visit_t k = {false, false, 1u, 3u, {0x98u, 0x99u}};

    for (unsigned run = 0u; run < 4u; run++) {
        const unsigned data = run / 2u;

        if (!shipped((run & 1u) != 0u)) {
            return;
        }
        (void)a_place(data != 0u ? AREA : RAM + BODY);
        for (unsigned turn = 0u; turn < 6u; turn++) {
            const bool on = (turn & 1u) != 0u;

            wr(5u, G4MH_SR_MPM, 0u);
            wr(1u, G4MH_SR_HVCFG, on);
            visit(&k);
            CHECK_EQ(g_c->r[13], on ? 0u : 3u);
            CHECK_EQ(rd(0u, G4MH_SR_FEIC) & 0xFFu,
                     on ? k.refused[data] : G4MH_EXC_RIE);
        }
    }
}
/*
 * A block is discarded by a write to the MPU that changes who may fetch what,
 * and by no other: each of 20,000 writes at random, through the window, of
 * registers whose areas are within 64 bytes, is asked for by looking at every
 * fetch there is before and after it, in each mode and under each MPM, which a
 * block's key has and which is therefore no reason to have discarded it.
 */
static uint64_t fetch_answers(const g4mh_mpu_t *m)
{
    static const uint8_t k_mode[5][2] = {
        {G4MH_VM_OFF, 3u}, {G4MH_VM_HOST, 3u}, {G4MH_VM_GUEST, 3u},
        {G4MH_VM_GUEST, 7u}, {G4MH_VM_GUEST, 4u},
    };
    uint64_t h = 0xCBF29CE484222325u;

    for (unsigned i = 0u; i < 5u; i++) {
        g4mh_mpu_t w = *m;

        w.mpm = k_mode[i][1];
        g4mh_mpu_set_vm(&w, k_mode[i][0]);
        for (unsigned n = 0u; n < 16u * 2u * 4u; n++) {
            h = (h ^ (uint64_t)g4mh_mpu_refuser(&w, 4u * (n / 8u), 2u,
                                                G4MH_MPU_FETCH, (n & 1u) != 0u,
                                                (n >> 1) & 3u)) *
                0x100000001B3u;
        }
    }
    return h;
}

static void test_what_discards(void)
{
    uint32_t seed = 1u;
    unsigned moved = 0u, kept = 0u, wrong = 0u, idle = 0u;
    uint64_t was;

    if (!shipped(false)) {
        return;
    }
    was = fetch_answers(g_c->mpu);
    for (unsigned i = 0u; i < 20000u; i++) {
        static const uint8_t k_reg[8] = {
            G4MH_SR_MPAT, G4MH_SR_MPLA, G4MH_SR_MPUA, G4MH_SR_MPAT,
            G4MH_SR_MPID0, G4MH_SR_MPID0 + 1u, G4MH_SR_MPCFG, G4MH_SR_MPIDX,
        };
        const uint32_t gen = g4mh_jit_gen;
        unsigned reg;
        uint32_t v;
        uint64_t is;

        seed = seed * 1664525u + 1013904223u;
        reg = k_reg[seed >> 29];
        v = seed >> 8;
        if (reg == G4MH_SR_MPAT) {
            /* E, two times of three, and all the rest but the reserved. */
            v = (v & 0x3Fu) | (v % 3u != 0u ? G4MH_MPAT_E : 0u) |
                (v & 0x100u ? G4MH_MPAT_RG : 0u) |
                (v & 0x200u ? G4MH_MPAT_WG : 0u) |
                ((v >> 10) & 3u) << G4MH_MPAT_RMPID_SHIFT |
                ((v >> 12) & 3u) << G4MH_MPAT_WMPID_SHIFT;
        } else if (reg == G4MH_SR_MPCFG) {
            v = (v & 3u) << 8;
        } else if (reg == G4MH_SR_MPLA || reg == G4MH_SR_MPUA) {
            v &= 0x3Cu;
        } else {
            v &= 3u; /* a SPID, or one of four entries */
        }
        wr(5u, reg, v);
        is = fetch_answers(g_c->mpu);
        if (is != was) {
            moved++;
            wrong += g4mh_jit_gen == gen;
        } else {
            kept++;
            idle += g4mh_jit_gen != gen;
        }
        was = is;
    }
    CHECK_EQ(wrong, 0u);
    CHECK(moved > 2000u && kept > 2000u);
    /* Early is allowed, an area hidden by another's; but not for most. */
    CHECK(idle < kept / 2u);

    /* An area of data, whatever is written of it; and one of code again. */
    {
        const uint32_t code = G4MH_MPAT_E | G4MH_MPAT_SX | G4MH_MPAT_UX |
                              G4MH_MPAT_SR | G4MH_MPAT_RG | G4MH_MPAT_WG;
        uint32_t gen;

        entry(2u, 0x100u, 0x1FFu, code);
        entry(3u, 0x300u, 0x3FFu, code & ~(G4MH_MPAT_SX | G4MH_MPAT_UX));
        gen = g4mh_jit_gen;
        entry(2u, 0x100u, 0x1FFu, code);
        entry(2u, 0x100u, 0x1FFu, (code | G4MH_MPAT_SW) & ~G4MH_MPAT_SR);
        entry(3u, 0x500u, 0x7FFu, G4MH_MPAT_E | G4MH_MPAT_SW);
        entry(3u, 0x000u, 0xFFFFFFFFu, 0u);
        entry(3u, 0x000u, 0xFFFu, G4MH_MPAT_SX | G4MH_MPAT_UX);
        CHECK_EQ(g4mh_jit_gen, gen);
        entry(2u, 0x100u, 0x203u, code);
        CHECK(g4mh_jit_gen != gen);
    }
}
#endif /* G4MH_EXT_MPU */

/* What the console says of a core that stopped, in each mode. */
static char g_said[4096];

static void say(void *ctx, const char *s)
{
    (void)ctx;
    (void)snprintf(g_said + strlen(g_said), sizeof(g_said) - strlen(g_said),
                   "%s", s);
}

static void test_dump(void)
{
    const emu_cpu_ops_t *const ops = emu_frontend_find("g4mh");
    static const struct {
        uint32_t cause;
        const char *what;
    } k[] = {
        {0x90u, "(instruction-fetch protection)"},
        {0x98u, "(instruction-fetch protection, the host's)"},
        {0x91u, "(data protection)"},
        {0x99u, "(data protection, the host's)"},
        {0x95u, "(data protection, interrupt table)"},
        {0x9Du, "(data protection, interrupt table, the host's)"},
        {0xF005u, "(hypervisor call)"},
        {0xD004u, "(another guest's interrupt)"},
        {0xD800u, "(another guest's interrupt)"},
    };

    if (ops == NULL || !shipped(false)) {
        return;
    }
    for (unsigned i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        char want[80];

        g_c->sr[0][G4MH_SR_FEIC] = k[i].cause | 0x00200000u;
        g_said[0] = '\0';
        ops->dump(g_core.cpu, say, NULL);
        /* On its own line: EIIC has one too, with a name for a 0. */
        (void)snprintf(want, sizeof(want), "feic    %08x  %s",
                       k[i].cause | 0x00200000u, k[i].what);
        CHECK(strstr(g_said, want) != NULL);
        if (strstr(g_said, want) == NULL) {
            printf("  %s\n", want);
        }
    }
    CHECK(strstr(g_said, "   host   pswh 00000000") != NULL);
    to_guest(6u, 0u);
    g_said[0] = '\0';
    ops->dump(g_core.cpu, say, NULL);
    CHECK(strstr(g_said, "   guest  pswh 80000600") != NULL);
    g4mh_hv_enter(g_c, G4MH_VM_HOST);
    g4mh_hv_enable(g_c, false);
    g_said[0] = '\0';
    ops->dump(g_core.cpu, say, NULL);
    CHECK(strstr(g_said, "  psw ") != NULL && strstr(g_said, "pswh") == NULL);
}

/* An access that the bus refuses is nobody's exception, in a mode or in none:
 * the words that are there are read and written, and the others are 0. */
static void test_bus_refuses(void)
{
    const uint32_t end = RAM + RAM_SIZE;
    const uint32_t w[4] = {1u, 2u, 3u, 4u};
    uint32_t lo, hi, q[4];

    for (unsigned hve = 0u; hve < 2u; hve++) {
        const uint32_t code = G4MH_EXC_NONE;

        if (!shipped(false)) {
            return;
        }
        g4mh_hv_enable(g_c, hve != 0u);
        put(end - 4u, 0x12345678u);
        lo = hi = q[0] = q[1] = q[2] = q[3] = 5u;
        CHECK_EQ(g4mh_load_dw(g_c, end - 4u, &lo, &hi), code);
        CHECK_EQ(lo, 0x12345678u);
        CHECK_EQ(hi, 0u);
        CHECK_EQ(g_c->access_errors, 1u);
        CHECK_EQ(g_c->access_error_at, end);
        CHECK_EQ(g4mh_load_dw(g_c, RAM - 4u, &lo, &hi), code);
        CHECK_EQ(lo, 0u);
        CHECK_EQ(g_c->access_error_at, RAM - 4u);
        CHECK_EQ(g4mh_store_dw(g_c, end - 4u, 0x9ABCDEF0u, 0u), code);
        CHECK_EQ(word(end - 4u), 0x9ABCDEF0u);
        CHECK_EQ(g_c->access_errors, 3u);
        CHECK_EQ(g_c->access_error_at, end);
        CHECK_EQ(g4mh_load_qw(g_c, end, q), code);
        CHECK_EQ(q[0] | q[1] | q[2] | q[3], 0u);
        CHECK_EQ(g_c->access_errors, 7u);
        CHECK_EQ(g_c->access_error_at, end + 12u);
        CHECK_EQ(g4mh_store_qw(g_c, end + 16u, w), code);
        CHECK_EQ(g_c->access_errors, 11u);
        CHECK_EQ(g_c->access_error_at, end + 28u);
        /* And a fetch: a SYSERR, which leaves MEA as it was. */
        g_c->sr[1][G4MH_SR_RBASE] = RBASE;
        halts(RBASE);
        g_c->pc = end;
        (void)emu_core_run(&g_core, 1u, &lo);
        CHECK_EQ(rd(0u, G4MH_SR_FEIC), 0x11u);
        CHECK_EQ(rd(0u, G4MH_SR_FEPC), end);
        CHECK_EQ(rd(2u, G4MH_SR_MEA), 0u);
        CHECK_EQ(g_c->access_errors, 11u);
    }
}

#if G4MH_PE_COUNT > 1
/* OPBT9 has a bit a PE, all of them asked for both ways, and a part is sold
 * with three set; what a guest is told of its PE is the PE's until its host
 * says otherwise. */
static void test_each_pe(void)
{
    static const uint32_t k_opbt9[4] = {0xFFFC077Fu, 0x0500u, 0x3A00u, 0u};
    static emu_core_t core[G4MH_PE_COUNT];
    static emu_bus_t bus[G4MH_PE_COUNT];
    const emu_cpu_ops_t *const ops = emu_frontend_find("g4mh");

    for (unsigned i = 0u; ops != NULL && i < G4MH_PE_COUNT; i++) {
        emu_bus_init(&bus[i]);
        if (!emu_bus_add_ram(&bus[i], "ram", RAM, g_mem, RAM_SIZE) ||
            !emu_core_open(&core[i], ops, &bus[i], i)) {
            CHECK(false);
            return;
        }
    }
    if (ops == NULL || !ops->add_shared_devices(&bus[0])) {
        CHECK(false);
        return;
    }
    for (unsigned n = 0u; n < 4u; n++) {
        if (n != 0u) { /* first as it is shipped */
            CHECK(emu_bus_load(&bus[0], G4MH_OPTION_BASE + 4u * G4MH_OPBT(9u),
                               &k_opbt9[n], 4u));
        }
        for (unsigned i = 0u; i < G4MH_PE_COUNT; i++) {
            const uint32_t on = (k_opbt9[n] >> (8u + i)) & 1u;
            g4mh_cpu_t *const c = (g4mh_cpu_t *)(void *)core[i].cpu;

            emu_core_reset(&core[i], RAM);
            CHECK_EQ(c->vm, on != 0u ? G4MH_VM_HOST : G4MH_VM_OFF);
            CHECK_EQ(c->intc->ihvcfg, on);
            g4mh_sr_write(c, 1u, G4MH_SR_HVCFG, 1u); /* or by the program */
            CHECK_EQ(g4mh_sr_read(c, 9u, G4MH_SR_GMPEID), i);
            CHECK_EQ(g4mh_sr_read(c, 9u, G4MH_SR_GMSPID),
                     g4mh_sr_read(c, 1u, G4MH_SR_SPID));
        }
    }
}
#endif

void test_g4mh_hv(void)
{
    test_shipped();
    test_reset_values();
    test_masks();
    test_twice();
    test_privileges();
    test_counter_privileges();
    test_exceptions();
    test_returns();
    test_interrupts();
    test_icsr();
    test_intc1_access();
    test_binds();
    test_banks();
    test_instructions();
    test_gsr();
    test_a_guest();
    test_events();
    test_a_span();
    test_halted_guest();
    test_dump();
    test_bus_refuses();
#if G4MH_PE_COUNT > 1
    test_each_pe();
#endif
#if G4MH_EXT_MPU
    test_violations();
    test_violations_shared();
    test_check();
    test_entries();
    test_table_refused();
    test_spid_is_a_context();
    test_enabling_discards();
    test_what_discards();
#endif
}
