/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv32_vm_spike.h - Spike as fuzz_rv32_vm.c's third side.
 *
 * What the two backends are held to there is rv32_ref.h, a walk and a PMP
 * written from the specification by whoever wrote the hart's: a rule misread
 * twice passes. Here each run is made by a hart of Spike's as well, from the
 * same page tables, CSRs and registers, and held to the same answers -- the
 * reference's, or the interpreter's for the runs that it does not model.
 *
 * Included by fuzz_rv32_vm.c, inside its machine, when FZ_SPIKE is defined
 * (fuzz-rv32-vm-spike).
 */
#ifndef RV32_VM_SPIKE_H
#define RV32_VM_SPIKE_H

#include "spike_side.h"

/* A run takes a few instructions, and what neither side ends is set aside
 * before it comes here. */
#define SPK_RUN_MAX 20000u

static uint8_t g_spk_ram[RAM_SIZE];

/* The RAM has no execute permission, and Spike fetches from whatever it is
 * given the address of: each access is asked for instead. */
static uint8_t *vspk_mem(uint32_t addr)
{
    (void)addr;
    return NULL;
}

static bool vspk_rom(uint32_t addr, uint32_t size, uint8_t *bytes)
{
    if (addr - ROM_BASE <= ROM_SIZE - size) {
        memcpy(bytes, &g_rom[addr - ROM_BASE], size);
        return true;
    }
    if (addr - MROM_BASE <= PG - size) {
        memcpy(bytes, &g_mrom[addr - MROM_BASE], size);
        return true;
    }
    return false;
}

static bool vspk_load(uint32_t addr, uint32_t size, uint8_t *bytes)
{
    if (addr - RAM_BASE <= RAM_SIZE - size) {
        memcpy(bytes, &g_spk_ram[addr - RAM_BASE], size);
        return true;
    }
    return vspk_rom(addr, size, bytes);
}

static bool vspk_store(uint32_t addr, uint32_t size, const uint8_t *bytes)
{
    if (addr - RAM_BASE <= RAM_SIZE - size) {
        memcpy(&g_spk_ram[addr - RAM_BASE], bytes, size);
        return true;
    }
    return false;
}

static bool vspk_fetch(uint32_t addr, uint8_t *bytes)
{
    return vspk_rom(addr, 2u, bytes);
}

static void vspk_init(void)
{
    static const spk_io_t io = {
        .load = vspk_load,
        .store = vspk_store,
        .fetch = vspk_fetch,
        .mem = vspk_mem,
    };

    if (!spk_init(FZ_SPIKE_ISA, RV_PMP_ENTRIES, 0u, RV_CACHE_BLOCK_SIZE, &io)) {
        abort();
    }
}

static void vspk_reset(void)
{
    spk_reset(MROM_BASE);
    (void)spk_set_csr(CSR_MTVEC, MROM_BASE + MROM_TRAP);
}

/* A CSR as the interpreter has it: what a write becomes is asked of both by
 * fuzz-rv32-spike. */
static void vspk_csr(uint32_t csr, uint32_t ours)
{
    uint32_t got = ~ours;

    if (!spk_set_csr(csr, ours) || !spk_csr(csr, &got) ||
        (got ^ ours) != 0u) {
        /* mstatus has fields here that no run asks about. */
        if (csr != CSR_MSTATUS ||
            ((got ^ ours) & (MSTATUS_SUM | MSTATUS_MXR | MSTATUS_MPRV |
                             MSTATUS_MPP_MASK)) != 0u) {
            fprintf(stderr, "fuzz-rv32-vm: Spike has CSR 0x%03x 0x%08x for 0x%08x\n",
                    csr, got, ours);
            abort();
        }
    }
}

/* The memory a run starts from, before the reference makes it. */
static void vspk_before(void) { memcpy(g_spk_ram, g_shadow, RAM_SIZE); }

static void vspk_run(uint32_t va, uint32_t priv, const uint32_t *x,
                     uint32_t mstatus)
{
    uint32_t n = 0u;

    spk_set_priv(RV_PRIV_M);
    spk_flush();
    for (unsigned i = 1; i < 32u; i++) {
        spk_set_x(i, x[i]);
    }
    vspk_csr(CSR_MEPC, va);
    vspk_csr(CSR_MSTATUS, (mstatus & ~(MSTATUS_MPP_MASK | MSTATUS_MPRV)) |
                              (priv << MSTATUS_MPP_SHIFT));
    spk_set_pc(MROM_BASE);
    do {
        spk_step();
    } while (++n < SPK_RUN_MAX && !(spk_priv() == RV_PRIV_M &&
                                    spk_pc() == MROM_BASE + MROM_TRAP));
    g_spk_runs++;
    if (n >= SPK_RUN_MAX) {
        fail("spike", "not stopped, pc", spk_pc(), MROM_BASE + MROM_TRAP);
    }
}

/* `ram`: what the memory is to be, the reference's or the interpreter's. */
static void vspk_compare(const uint8_t *ram)
{
    uint32_t v = 0u;

    if (!E.trap_either) {
        (void)spk_csr(CSR_MCAUSE, &v);
        if (v != E.mcause) {
            fail("spike", "mcause", v, E.mcause);
        }
        const bool data = E.mcause == RV_EXC_LOAD_ACCESS_FAULT ||
                          E.mcause == RV_EXC_STORE_ACCESS_FAULT ||
                          E.mcause == RV_EXC_LOAD_PAGE_FAULT ||
                          E.mcause == RV_EXC_STORE_PAGE_FAULT;

        (void)spk_csr(CSR_MEPC, &v);
        if (v != E.mepc) {
            fail("spike", "mepc", v, E.mepc);
        }
        (void)spk_csr(CSR_MTVAL, &v);
        if (v != E.mtval) {
            /* With no translation an access over a page's end is one access
             * here, and two of Spike's (probes/misaligned.S). */
            const uint32_t next = (E.mtval | (PG - 1u)) + 1u;

            if (data && g_ref.satp == 0u && v == next &&
                (E.mtval & 3u) != 0u && next - E.mtval < 4u) {
                g_spk_portion++;
            } else {
                fail("spike", "mtval", v, E.mtval);
            }
        }
        /* And a store refused in its second page has been made in its
         * first, which none of it is here. */
        if (E.mcause == RV_EXC_STORE_ACCESS_FAULT ||
            E.mcause == RV_EXC_STORE_PAGE_FAULT) {
            memcpy(g_spk_ram, ram, RAM_SIZE);
        }
    }
    for (unsigned i = 1; i < 32u; i++) {
        if (spk_x(i) != E.x[i]) {
            char what[16];

            snprintf(what, sizeof(what), "x%u", i);
            fail("spike", what, spk_x(i), E.x[i]);
        }
    }
    if (memcmp(g_spk_ram, ram, RAM_SIZE) != 0) {
        uint32_t i = 0;

        while (g_spk_ram[i] == ram[i]) {
            i++;
        }
        fail("spike", "ram byte at", RAM_BASE + i, ram[i]);
    }
}

#endif /* RV32_VM_SPIKE_H */
