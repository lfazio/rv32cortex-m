/* SPDX-License-Identifier: Apache-2.0 */
/*
 * spike_side.cc - see spike_side.h. The only C++ of this tree, because
 * Spike's interface is C++; nothing but a fuzz build compiles it.
 */

#include "spike_side.h"

#include <cstdio>
#include <iostream>
#include <map>
#include <memory>
#include <string>

#include "cfg.h"
#include "csrs.h"
#include "disasm.h"
#include "mmu.h"
#include "processor.h"
#include "simif.h"
#include "trap.h"

namespace {

class machine_t : public simif_t {
public:
    cfg_t cfg;
    spk_io_t io{};
    std::unique_ptr<processor_t> hart;
    std::map<size_t, processor_t *> harts;

    char *addr_to_mem(reg_t paddr) override
    {
        return (paddr >> 32) != 0u
                   ? nullptr
                   : reinterpret_cast<char *>(io.mem((uint32_t)paddr));
    }
    bool mmio_fetch(reg_t paddr, size_t len, uint8_t *bytes) override
    {
        return (paddr >> 32) == 0u && len == 2u &&
               io.fetch((uint32_t)paddr, bytes);
    }
    bool mmio_load(reg_t paddr, size_t len, uint8_t *bytes) override
    {
        return (paddr >> 32) == 0u &&
               io.load((uint32_t)paddr, (uint32_t)len, bytes);
    }
    bool mmio_store(reg_t paddr, size_t len, const uint8_t *bytes) override
    {
        return (paddr >> 32) == 0u &&
               io.store((uint32_t)paddr, (uint32_t)len, bytes);
    }
    void proc_reset(unsigned) override {}
    const cfg_t &get_cfg() const override { return cfg; }
    const std::map<size_t, processor_t *> &get_harts() const override
    {
        return harts;
    }
    const char *get_symbol(uint64_t) override { return nullptr; }
};

machine_t *g_m;

state_t *state() { return g_m->hart->get_state(); }

} // namespace

bool spk_init(const char *isa, unsigned pmp_entries, unsigned triggers,
              unsigned cache_block, const spk_io_t *io)
{
    static std::string isa_kept;

    isa_kept = isa;
    g_m = new machine_t; /* the process's, and never let go */
    g_m->io = *io;
    g_m->cfg.isa = isa_kept.c_str();
    g_m->cfg.priv = "MSU";
    g_m->cfg.pmpregions = pmp_entries;
    g_m->cfg.pmpgranularity = 4;
    g_m->cfg.trigger_count = triggers;
    g_m->cfg.cache_blocksz = cache_block;
    try {
        g_m->hart = std::make_unique<processor_t>(
            g_m->cfg.isa, g_m->cfg.priv, &g_m->cfg, g_m, 0, false, stderr,
            std::cerr);
    } catch (const std::exception &e) {
        fprintf(stderr, "spike: %s: %s\n", isa, e.what());
        return false;
    }
    g_m->harts[0] = g_m->hart.get();
    /*
     * The slow path fetches every instruction from memory again, which is
     * what an interpreter with no instruction cache does: a program that
     * writes over itself runs what it wrote at once on both sides.
     */
    g_m->hart->set_histogram(true);
    /* Sv32, and the A and D bits by a fault (Svade), as here. */
    g_m->hart->set_max_vaddr_bits(32);
    return true;
}

void spk_reset(uint32_t pc)
{
    processor_t *const p = g_m->hart.get();

    p->reset();
    /* Spike's reset leaves the triggers as they are: none, as here. */
    for (reg_t i = 0; i < g_m->cfg.trigger_count; i++) {
        state()->csrmap[CSR_TSELECT]->write(i);
        state()->csrmap[CSR_TDATA1]->write(0xF0000000u);
        state()->csrmap[CSR_TDATA2]->write(0);
    }
    state()->csrmap[CSR_TSELECT]->write(0);
    p->get_mmu()->yield_load_reservation();
    if (g_m->cfg.pmpregions != 0u) {
        p->put_csr(CSR_PMPCFG0, 0);
        p->put_csr(CSR_PMPADDR0, 0);
    }
    state()->pc = pc;
}

void spk_step(void) { g_m->hart->step(1); }

void spk_flush(void) { g_m->hart->get_mmu()->flush_tlb(); }

uint32_t spk_pc(void) { return (uint32_t)state()->pc; }
void spk_set_pc(uint32_t pc) { state()->pc = (sreg_t)(int32_t)pc; }
unsigned spk_priv(void) { return (unsigned)state()->prv; }
void spk_set_priv(unsigned priv) { g_m->hart->set_privilege(priv, false); }
bool spk_waiting(void) { return g_m->hart->is_waiting_for_interrupt(); }
void spk_wake(void) { g_m->hart->clear_waiting_for_interrupt(); }

uint32_t spk_x(unsigned i) { return (uint32_t)state()->XPR[i]; }
void spk_set_x(unsigned i, uint32_t v)
{
    state()->XPR.write(i, (sreg_t)(int32_t)v);
}

uint64_t spk_f(unsigned i) { return state()->FPR[i].v[0]; }
bool spk_f_boxed(unsigned i) { return state()->FPR[i].v[1] == ~uint64_t(0); }
void spk_set_f(unsigned i, uint64_t v)
{
    freg_t f;

    f.v[0] = v;
    f.v[1] = ~uint64_t(0);
    state()->FPR.write(i, f);
}

uint8_t *spk_v(unsigned i)
{
    vectorUnit_t &vu = g_m->hart->VU;

    return vu.reg_file == nullptr
               ? nullptr
               : static_cast<uint8_t *>(vu.reg_file) + i * vu.vlenb;
}

bool spk_csr(unsigned csr, uint32_t *v)
{
    auto &map = state()->csrmap;
    const auto it = map.find(csr);

    if (it == map.end()) {
        return false;
    }
    *v = (uint32_t)it->second->read();
    return true;
}

bool spk_set_csr(unsigned csr, uint32_t v)
{
    auto &map = state()->csrmap;
    const auto it = map.find(csr);

    if (it == map.end()) {
        return false;
    }
    it->second->write(v);
    return true;
}

void spk_set_mip(uint32_t mask, uint32_t v)
{
    state()->mip->backdoor_write_with_mask(mask, v);
}

void spk_set_time(uint64_t v) { state()->time->sync(v); }

const char *spk_disasm(uint32_t insn)
{
    static std::string s;

    s = g_m->hart->get_disassembler()->disassemble(insn_t(insn));
    return s.c_str();
}
