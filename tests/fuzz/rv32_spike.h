/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv32_spike.h - the interpreter beside Spike, an instruction at a time.
 *
 * fuzz-rv32-jit holds the JIT to the interpreter, and what the two have
 * wrong alike it cannot see. This is the third side: the same machine, the
 * same program, and after every instruction the interpreter's state against
 * the state of a hart of Spike's (spike_side.h), which was written by other
 * people from the same specification. The JIT is held to it through the
 * interpreter, by the target this shares its inputs with.
 *
 * Included by fuzz_rv32_jit.c when FZ_SPIKE is set, after the machine.
 *
 * What is not a choice of the specification's must be equal. What is one, is
 * in spk_permit() by name, with the sentence that leaves it open; there the
 * interpreter's answer is given to Spike's hart too, so that what comes after
 * is compared still. Where that cannot be done the run ends.
 */
#ifndef RV32_SPIKE_H
#define RV32_SPIKE_H

#include "rv32/rv_csr.h"
#include "spike_side.h"

#define SPK_BUDGET 3000u

/* Spike's side's memory and its CLINT, behind a bus of its own. */
static side_t g_spk = {.run = {.name = "spike"}};

static struct {
    uint64_t inputs;
    uint64_t steps;
    uint64_t traps;
    uint64_t interrupts;
    uint64_t ended; /* at the trap table, a wait or a halt */
    uint64_t permitted; /* an answer handed over */
    uint64_t cut; /* a run ended by a difference that is permitted */
} g_spk_stats;

static void spk_print_stats(void)
{
    fprintf(stderr,
            "fuzz-rv32-spike: %llu inputs, %llu instructions compared with "
            "Spike's (%llu trapped, %llu interrupts), %llu runs to their end, "
            "%llu answers handed over, %llu runs cut short by one\n",
            (unsigned long long)g_spk_stats.inputs,
            (unsigned long long)g_spk_stats.steps,
            (unsigned long long)g_spk_stats.traps,
            (unsigned long long)g_spk_stats.interrupts,
            (unsigned long long)g_spk_stats.ended,
            (unsigned long long)g_spk_stats.permitted,
            (unsigned long long)g_spk_stats.cut);
}

/* ------------------------------------------------------------------ */
/* Spike's accesses                                                    */
/* ------------------------------------------------------------------ */

static uint8_t *spk_mem(uint32_t addr)
{
    if (addr - RAM_BASE < RAM_SIZE) {
        return &g_spk.ram[addr - RAM_BASE];
    }
    if ((g_cfg & CFG_SMC) != 0u && addr - CODE_BASE < CODE_SIZE) {
        return &g_spk.code[addr - CODE_BASE];
    }
    return NULL;
}

/*
 * Spike makes an access of a device that is not aligned a byte at a time, and
 * no device here takes one; an FLD at 4 mod 8 is two words here, which the
 * CLINT does take. What a device's memory makes of such an access is its own
 * attribute, and a run is not compared past one.
 */
static bool g_spk_bytes;
static uint32_t g_spk_first; /* the first of them */

static bool spk_load(uint32_t addr, uint32_t size, uint8_t *bytes)
{
    if (size == 1u && !g_spk_bytes) {
        g_spk_bytes = true;
        g_spk_first = addr;
    }
    for (uint32_t i = 0; i < size; i += 4u) {
        uint32_t v;

        if (emu_bus_read(&g_spk.bus, addr + i, (size < 4u) ? size : 4u, &v) !=
            EMU_FAULT_NONE) {
            return false;
        }
        memcpy(&bytes[i], &v, (size < 4u) ? size : 4u);
    }
    return true;
}

static bool spk_store(uint32_t addr, uint32_t size, const uint8_t *bytes)
{
    if (size == 1u && !g_spk_bytes) {
        g_spk_bytes = true;
        g_spk_first = addr;
    }
    for (uint32_t i = 0; i < size; i += 4u) {
        uint32_t v = 0u;

        memcpy(&v, &bytes[i], (size < 4u) ? size : 4u);
        if (emu_bus_write(&g_spk.bus, addr + i, (size < 4u) ? size : 4u, v) !=
            EMU_FAULT_NONE) {
            return false;
        }
    }
    return true;
}

/* A ROM is fetched from; a device is not. */
static bool spk_fetch(uint32_t addr, uint8_t *bytes)
{
    if (addr - CODE_BASE < CODE_SIZE) {
        memcpy(bytes, &g_code[addr - CODE_BASE], 2u);
        return true;
    }
    if (addr - TRAP_BASE < sizeof(g_trap)) {
        memcpy(bytes, (const uint8_t *)g_trap + (addr - TRAP_BASE), 2u);
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* The two states                                                      */
/* ------------------------------------------------------------------ */

/* The CSRs compared after an instruction that may have written one. */
static const struct {
    uint16_t csr;
    const char *name;
} k_spk_csr[] = {
    {CSR_MSTATUS, "mstatus"},
    {CSR_MSTATUSH, "mstatush"},
    {CSR_MISA, "misa"},
    {CSR_MEDELEG, "medeleg"},
    {CSR_MIDELEG, "mideleg"},
    {CSR_MIE, "mie"},
    {CSR_MTVEC, "mtvec"},
    {CSR_MCOUNTEREN, "mcounteren"},
    {CSR_MENVCFG, "menvcfg"},
    {CSR_MENVCFGH, "menvcfgh"},
    {CSR_SENVCFG, "senvcfg"},
    {CSR_MSECCFG, "mseccfg"},
    {CSR_MSCRATCH, "mscratch"},
    {CSR_MEPC, "mepc"},
    {CSR_MCAUSE, "mcause"},
    {CSR_MTVAL, "mtval"},
    {CSR_MIP, "mip"},
    {CSR_SSTATUS, "sstatus"},
    {CSR_SIE, "sie"},
    {CSR_SIP, "sip"},
    {CSR_STIMECMP, "stimecmp"},
    {CSR_STIMECMPH, "stimecmph"},
    {CSR_STVEC, "stvec"},
    {CSR_SCOUNTEREN, "scounteren"},
    {CSR_SSCRATCH, "sscratch"},
    {CSR_SEPC, "sepc"},
    {CSR_SCAUSE, "scause"},
    {CSR_STVAL, "stval"},
    {CSR_SATP, "satp"},
    {CSR_TSELECT, "tselect"},
    {CSR_MCOUNTINHIBIT, "mcountinhibit"},
    {CSR_MINSTRET, "minstret"},
    {CSR_MINSTRETH, "minstreth"},
};

static uint32_t spk_ours_csr(rv_hart_t *h, uint32_t csr)
{
    const uint8_t priv = h->priv;
    uint32_t v = 0u;

    h->priv = RV_PRIV_M;
    if (rv_csr_read(h, csr, &v) != RV_EXC_NONE) {
        v = 0xDEADDEADu; /* a CSR of this list that is not there */
    }
    h->priv = priv;
    return v;
}

static uint32_t g_spk_pc; /* of the instruction just run */
static uint32_t g_spk_insn; /* its bits, 0 if it was fetched through satp */
static unsigned g_spk_diffs;
/*
 * FUZZ_SPIKE_LIST set: a line for each run that disagreed, the instruction
 * and what differed first, and on to the next input. A corpus replayed so is
 * the list of what there is to look at; sorted by it, by kind.
 */
static bool g_spk_list;

static void spk_diff(const char *what, unsigned idx, uint64_t a, uint64_t b)
{
    if (a == b) {
        return;
    }
    if (g_spk_diffs++ == 0u) {
        char buf[96];

        if (g_spk_list) {
            const char *const d = spk_disasm(g_spk_insn);

            fprintf(stderr, "DIFF %.*s: %s[%u] ours 0x%llx spike 0x%llx (%08x)\n",
                    (int)strcspn(d, " "), d, what, idx, (unsigned long long)a,
                    (unsigned long long)b, g_spk_insn);
            return;
        }
        rv_disasm(buf, sizeof(buf), g_spk_pc,
                  ((g_spk_insn & 3u) == 3u)
                      ? g_spk_insn
                      : rv_decode_expand_c((uint16_t)g_spk_insn),
                  ((g_spk_insn & 3u) == 3u) ? 4u : 2u);
        fprintf(stderr,
                "fuzz-rv32-spike: the interpreter and Spike disagree after "
                "%08x: %08x  %s  (Spike: %s)\n",
                g_spk_pc, g_spk_insn, buf, spk_disasm(g_spk_insn));
    }
    if (g_spk_list) {
        return;
    }
    fprintf(stderr, "  %-12s[%3u] interp 0x%016llx spike 0x%016llx\n", what,
            idx, (unsigned long long)a, (unsigned long long)b);
}

/*
 * What was true before the instruction, for what it may do.
 */
static struct {
    uint32_t csr; /* the one it names, what it has and what it would write */
    uint32_t old;
    uint32_t to;
    bool reads;
    bool writes;
    bool reserved; /* a reservation, and of which word */
    uint32_t of;
} g_spk_was;

static void spk_before(rv_hart_t *h)
{
    const uint32_t f3 = (g_spk_insn >> 12) & 7u;
    const uint32_t rs1 = (g_spk_insn >> 15) & 31u;

    memset(&g_spk_was, 0, sizeof(g_spk_was));
    g_spk_was.reserved = h->resv_valid;
    g_spk_was.of = h->resv_addr;
    if ((g_spk_insn & 0x7Fu) == 0x73u && (f3 & 3u) != 0u) {
        const uint32_t src = ((f3 & 4u) != 0u) ? rs1 : h->x[rs1];
        uint32_t old;

        g_spk_was.csr = g_spk_insn >> 20;
        old = (g_spk_was.csr == CSR_SEED) ? 0u : spk_ours_csr(h, g_spk_was.csr);
        g_spk_was.old = old;
        g_spk_was.to = ((f3 & 3u) == 1u)   ? src
                       : ((f3 & 3u) == 2u) ? (old | src)
                                           : (old & ~src);
        g_spk_was.reads = ((g_spk_insn >> 7) & 31u) != 0u;
        g_spk_was.writes = (f3 & 3u) == 1u || rs1 != 0u;
    }
}

/* The interpreter's CSR given to Spike's hart, a difference permitted: false
 * if Spike's will not have it. */
static bool spk_hand_over(uint32_t csr, uint32_t v)
{
    uint32_t got = ~v;

    g_spk_stats.permitted++;
    (void)spk_set_csr(csr, v);
    (void)spk_csr(csr, &got);
    return got == v;
}

/* A CSR whose value is the hart's own to have: a read is not compared. */
static bool spk_own_value(uint32_t csr)
{
    return csr == CSR_MVENDORID || csr == CSR_MARCHID || csr == CSR_MIMPID ||
           csr == CSR_SEED || csr == CSR_TDATA1 || csr == CSR_TINFO ||
           /* Which events there are to count, and so what is counted. */
           (csr >= 0xC03u && csr <= 0xC1Fu) ||
           (csr >= 0xC83u && csr <= 0xC9Fu) ||
           (csr >= 0xB03u && csr <= 0xB1Fu) ||
           (csr >= 0xB83u && csr <= 0xB9Fu) ||
           (csr >= 0x323u && csr <= 0x33Fu) ||
           (csr >= 0x723u && csr <= 0x73Fu) || csr == CSR_SCOUNTOVF;
}

/* A CSR instruction that neither hart refused. */
static bool spk_permit_csr(rv_hart_t *h)
{
    const uint32_t csr = g_spk_was.csr;
    const uint32_t to = g_spk_was.to;
    uint32_t v = 0u;

    if (g_spk_was.reads && spk_own_value(csr)) {
        const uint32_t rd = (g_spk_insn >> 7) & 31u;

        if (spk_x(rd) != h->x[rd]) {
            spk_set_x(rd, h->x[rd]);
            g_spk_stats.permitted++;
        }
    }
    if (!g_spk_was.writes) {
        return true;
    }
    if (csr == CSR_MISA) {
        /* Extensions that can be turned off, and that cannot. */
        return spk_hand_over(csr, rv_hart_misa());
    } else if (csr == CSR_MTVEC || csr == CSR_STVEC) {
        /* A reserved mode: the one there was, as Sail's configuration says
         * too, where Spike clears its upper bit. The base is as written. */
        const uint32_t ours = spk_ours_csr(h, csr);

        if ((to & 3u) > MTVEC_MODE_VECTORED &&
            ours == ((to & ~3u) | (g_spk_was.old & 3u))) {
            return spk_hand_over(csr, ours);
        }
    } else if (csr == CSR_MEDELEG) {
        /* A hardware error, 19, which nothing here raises. */
        if (spk_csr(csr, &v) && (v ^ h->medeleg) == (1u << 19)) {
            return spk_hand_over(csr, h->medeleg);
        }
    } else if (csr == CSR_SATP) {
        if (((to >> 20) & 3u) != 0u) { /* over 32 bits of address */
            return spk_hand_over(csr, h->satp);
        }
    } else if (csr >= CSR_PMPADDR0 && csr < CSR_PMPADDR0 + RV_PMP_ENTRIES) {
        /* The same: WARL, because not every address bit has to be there. */
        if ((to >> 30) != 0u) {
            return spk_hand_over(csr, h->pmpaddr[csr - CSR_PMPADDR0]);
        }
    } else if (csr >= CSR_PMPCFG0 && csr < CSR_PMPCFG0 + RV_PMP_ENTRIES / 4u) {
        /* Writable and not readable, which is reserved: no permission here,
         * and in Spike X if it was asked for. */
        const uint32_t ours = h->pmpcfg[csr - CSR_PMPCFG0];
        uint32_t may = 0u;

        for (unsigned i = 0; i < 32u; i += 8u) {
            if (((to >> i) & 7u) == 6u && ((ours >> i) & 7u) == 0u) {
                may |= 4u << i;
            }
        }
        if (may != 0u && spk_csr(csr, &v) && ((v ^ ours) & ~may) == 0u) {
            return spk_hand_over(csr, ours);
        }
    } else if (csr == CSR_MSECCFG) {
        /* Smepmp's three bits, which Spike has and which do not come off. */
        if ((to & 7u) != 0u) {
            return spk_hand_over(csr, spk_ours_csr(h, csr));
        }
    } else if (csr == CSR_TDATA1) {
        /*
         * Of the kinds of trigger Spike has seven and this hart mcontrol, and
         * of that not every match. An empty one is type 15 or type 0.
         */
        const uint32_t ours = spk_ours_csr(h, csr);

        if (spk_csr(csr, &v) && v != ours) {
            if ((ours >> 28) != 0u) {
                return spk_hand_over(csr, ours);
            }
            return spk_hand_over(csr, 0xF0000000u);
        }
    }
    return true;
}

/*
 * What the specification leaves to the hart, before the two are compared.
 * False ends the run: the answer cannot be handed over.
 */
static bool spk_permit(rv_hart_t *h, bool trapped)
{
    const uint32_t op = g_spk_insn & 0x7Fu;
    uint32_t v;

    if (g_spk_bytes && !trapped && (g_spk_first & 3u) == 0u) {
        return false;
    }
    /*
     * An atomic access that is not aligned raises "an address-misaligned
     * exception or an access-fault exception", says the A extension: the
     * second where the hart has misaligned accesses and will not have this
     * one emulated, which is Spike's reading. Here it is the first.
     */
    if (trapped && op == 0x2Fu) {
        const uint32_t csr = (h->priv == RV_PRIV_M) ? CSR_MCAUSE : CSR_SCAUSE;
        const uint32_t ours = (csr == CSR_MCAUSE) ? h->mcause : h->scause;

        if (spk_csr(csr, &v) && ((ours == RV_EXC_STORE_MISALIGNED &&
                                  v == RV_EXC_STORE_ACCESS_FAULT) ||
                                 (ours == RV_EXC_LOAD_MISALIGNED &&
                                  v == RV_EXC_LOAD_ACCESS_FAULT))) {
            return spk_hand_over(csr, ours);
        }
    }
    /*
     * An access refused over a page's end where nothing is translated: Spike
     * makes it a page at a time, stores in the first and reports the second,
     * and here it is one, reported by its address and not made
     * (probes/misaligned.S, where Sail is with this hart).
     */
    if (trapped) {
        const bool to_s = h->priv != RV_PRIV_M;
        const uint32_t cause = to_s ? h->scause : h->mcause;
        const uint32_t ours = to_s ? h->stval : h->mtval;
        const uint32_t next = (ours | 0xFFFu) + 1u;

        if ((cause == RV_EXC_LOAD_ACCESS_FAULT ||
             cause == RV_EXC_STORE_ACCESS_FAULT) &&
            (ours & 7u) != 0u && next - ours < 8u &&
            spk_csr(to_s ? CSR_SCAUSE : CSR_MCAUSE, &v) && v == cause &&
            spk_csr(to_s ? CSR_STVAL : CSR_MTVAL, &v) && v == next) {
            if (cause == RV_EXC_STORE_ACCESS_FAULT) {
                memcpy(g_spk.ram, g_interp.ram, RAM_SIZE);
                memcpy(g_spk.code, g_interp.code, CODE_SIZE);
            }
            return spk_hand_over(to_s ? CSR_STVAL : CSR_MTVAL, ours);
        }
    }
    /*
     * SC.W to another word than LR.W's: it fails here, where what is reserved
     * is the word, and in Spike succeeds within the same 64 bytes. And after
     * a store of the hart's own to that word, which Spike lets pass.
     */
    if (!trapped && op == 0x2Fu && (g_spk_insn >> 27) == 3u) {
        const uint32_t rd = (g_spk_insn >> 7) & 31u;
        const uint32_t rs1 = (g_spk_insn >> 15) & 31u;

        if (rd != 0u && h->x[rd] == 1u && spk_x(rd) == 0u &&
            (!g_spk_was.reserved ||
             (rs1 != rd && g_spk_was.of != h->x[rs1]) || rs1 == rd)) {
            spk_set_x(rd, 1u);
            g_spk_stats.permitted++;
            memcpy(g_spk.ram, g_interp.ram, RAM_SIZE);
            memcpy(g_spk.code, g_interp.code, CODE_SIZE);
        } else if (rd == 0u) {
            return false; /* which of the two it did is not said */
        }
    }
    if (g_spk_was.csr >= CSR_PMPCFG0 + RV_PMP_ENTRIES / 4u &&
        g_spk_was.csr < CSR_PMPADDR0 + 64u &&
        !(g_spk_was.csr >= CSR_PMPADDR0 &&
          g_spk_was.csr < CSR_PMPADDR0 + RV_PMP_ENTRIES) &&
        trapped && h->priv == RV_PRIV_M) {
        return false; /* with 16 entries, the other 48's CSRs: none, or 0 */
    }
    if (trapped && g_spk_was.csr == 0x312u && h->priv == RV_PRIV_M &&
        h->mcause == RV_EXC_ILLEGAL_INSN) {
        return false; /* medelegh, of version 1.13; this hart is of 1.12 */
    }
    if (!trapped && (g_spk_was.reads || g_spk_was.writes)) {
        return spk_permit_csr(h);
    }
    return true;
}

static void spk_compare(bool system, bool memory)
{
    rv_hart_t *const h = &g_interp.hart;
    uint32_t v;

    spk_diff("pc", 0u, h->pc, spk_pc());
    spk_diff("priv", 0u, h->priv, spk_priv());
    for (unsigned i = 1; i < 32u; i++) {
        spk_diff("x", i, h->x[i], spk_x(i));
    }
    for (unsigned i = 0; i < 32u; i++) {
        spk_diff("f", i, h->f[i], spk_f(i));
    }
    if (spk_csr(CSR_FCSR, &v)) {
        spk_diff("fcsr", 0u, h->fcsr, v);
    }
    if (spk_csr(CSR_MSTATUS, &v)) {
        spk_diff("mstatus", 0u, spk_ours_csr(h, CSR_MSTATUS), v);
    }
#if RV_EXT_ZVE32X
    if ((g_spk_insn & 0x7Fu) == 0x57u || (g_spk_insn & 0x5Fu) == 0x07u ||
        system) {
        for (unsigned r = 0; r < 32u; r++) {
            if (memcmp(h->v[r], spk_v(r), RV_VLENB) != 0) {
                for (unsigned k = 0; k < RV_VLENB / 8u; k++) {
                    uint64_t a;
                    uint64_t b;

                    memcpy(&a, &h->v[r][k * 8u], 8u);
                    memcpy(&b, spk_v(r) + k * 8u, 8u);
                    spk_diff("v (reg * 2 + half)", r * 2u + k, a, b);
                }
            }
        }
        (void)spk_csr(CSR_VL, &v);
        spk_diff("vl", 0u, h->vl, v);
        (void)spk_csr(CSR_VTYPE, &v);
        spk_diff("vtype", 0u, h->vtype, v);
        (void)spk_csr(CSR_VSTART, &v);
        spk_diff("vstart", 0u, h->vstart, v);
        (void)spk_csr(CSR_VCSR, &v);
        spk_diff("vcsr", 0u, (h->vxrm << 1) | h->vxsat, v);
    }
#endif
    if (system) {
        for (unsigned i = 0; i < sizeof(k_spk_csr) / sizeof(k_spk_csr[0]);
             i++) {
            if (!spk_csr(k_spk_csr[i].csr, &v)) {
                v = 0xDEADDEADu;
            }
            spk_diff(k_spk_csr[i].name, 0u, spk_ours_csr(h, k_spk_csr[i].csr),
                     v);
        }
        for (unsigned i = 0; i < RV_PMP_ENTRIES / 4u; i++) {
            (void)spk_csr(CSR_PMPCFG0 + i, &v);
            spk_diff("pmpcfg", i, h->pmpcfg[i], v);
        }
        for (unsigned i = 0; i < RV_PMP_ENTRIES; i++) {
            (void)spk_csr(CSR_PMPADDR0 + i, &v);
            spk_diff("pmpaddr", i, h->pmpaddr[i], v);
        }
    }
    if (memory) {
        if (memcmp(g_interp.ram, g_spk.ram, RAM_SIZE) != 0) {
            for (uint32_t i = 0; i < RAM_SIZE; i += 4u) {
                uint32_t a;
                uint32_t b;

                memcpy(&a, &g_interp.ram[i], 4u);
                memcpy(&b, &g_spk.ram[i], 4u);
                spk_diff("ram", i / 4u, a, b);
            }
        }
        if (memcmp(g_interp.code, g_spk.code, CODE_SIZE) != 0) {
            for (uint32_t i = 0; i < CODE_SIZE; i += 4u) {
                uint32_t a;
                uint32_t b;

                memcpy(&a, &g_interp.code[i], 4u);
                memcpy(&b, &g_spk.code[i], 4u);
                spk_diff("code", i / 4u, a, b);
            }
        }
        spk_diff("clint.msip", 0u, g_interp.clint.msip[0], g_spk.clint.msip[0]);
        spk_diff("clint.mtimecmp", 0u, g_interp.clint.mtimecmp[0],
                 g_spk.clint.mtimecmp[0]);
        spk_diff("clint.mtime", 0u, g_interp.clint.mtime, g_spk.clint.mtime);
    }
}

/* ------------------------------------------------------------------ */
/* The run                                                             */
/* ------------------------------------------------------------------ */

static void spk_lines(void)
{
    const uint32_t m = (1u << RV_INT_M_SOFT) | (1u << RV_INT_M_TIMER);

    spk_set_mip(m, g_spk.hart.mip & m);
    spk_set_time(g_spk.clint.mtime);
}

/* Spike's hart in the state build() gave ours. */
static void spk_build(void)
{
    const rv_hart_t *const h = &g_interp.hart;

    build(&g_spk);
    spk_reset(CODE_BASE);
    for (unsigned i = 1; i < 32u; i++) {
        spk_set_x(i, h->x[i]);
    }
    (void)spk_set_csr(CSR_MSTATUS, h->mstatus);
    for (unsigned i = 0; i < 32u; i++) {
        spk_set_f(i, h->f[i]);
    }
#if RV_EXT_ZVE32X
    for (unsigned r = 0; r < 32u; r++) {
        memcpy(spk_v(r), h->v[r], RV_VLENB);
    }
#endif
    (void)spk_set_csr(CSR_MSTATUS, h->mstatus);
    (void)spk_set_csr(CSR_MTVEC, h->mtvec);
    (void)spk_set_csr(CSR_MIE, h->mie);
    /* what a reset leaves there is the hart's to choose, and Spike's is 0 */
    (void)spk_set_csr(CSR_STIMECMP, (uint32_t)h->stimecmp);
    (void)spk_set_csr(CSR_STIMECMPH, (uint32_t)(h->stimecmp >> 32));
    spk_lines();
}

static uint32_t spk_peek(const rv_hart_t *h)
{
    uint8_t b[4] = {0};
    const uint8_t *from = NULL;
    uint32_t w;
    uint32_t left = 0u;

    if (h->priv != RV_PRIV_M && (h->satp >> 31) != 0u) {
        return 0u;
    }
    if (h->pc - CODE_BASE < CODE_SIZE) {
        left = CODE_SIZE - (h->pc - CODE_BASE);
        from = ((g_cfg & CFG_SMC) ? g_interp.code : g_code) +
               (h->pc - CODE_BASE);
    } else if (h->pc - RAM_BASE < RAM_SIZE) {
        left = RAM_SIZE - (h->pc - RAM_BASE);
        from = g_interp.ram + (h->pc - RAM_BASE);
    }
    if (from != NULL) {
        memcpy(b, from, (left < 4u) ? left : 4u);
    }
    memcpy(&w, b, 4u);
    return ((w & 3u) == 3u) ? w : (w & 0xFFFFu);
}

static void spk_once(void)
{
    static const spk_io_t io = {
        .load = spk_load,
        .store = spk_store,
        .fetch = spk_fetch,
        .mem = spk_mem,
    };
    static bool done;

    if (done) {
        return;
    }
    done = true;
    g_spk.run.cpu = (emu_cpu_t *)&g_spk.hart;
    if (!spk_init(FZ_SPIKE_ISA, RV_PMP_ENTRIES, RV_TRIG_COUNT,
                  RV_CACHE_BLOCK_SIZE, &io)) {
        abort();
    }
    g_spk_list = getenv("FUZZ_SPIKE_LIST") != NULL;
    if (getenv("FUZZ_STATS") != NULL) {
        atexit(spk_print_stats);
    }
}

static void spk_input(void)
{
    rv_hart_t *const h = &g_interp.hart;

    spk_once();
    build(&g_interp);
    spk_build();
    *g_target.active = &rv_backend_interp;
    g_fz_entropy = 0u;
    emu_entropy_set(fz_entropy);
    if (rv_backend_interp.reset != NULL) {
        rv_backend_interp.reset(g_interp.run.cpu);
    }
    g_spk_diffs = 0u;
    g_spk_insn = 0u;
    g_spk_stats.inputs++;
    spk_compare(true, true);

    for (unsigned n = 0; n < SPK_BUDGET && g_spk_diffs == 0u; n++) {
        const uint32_t traps = h->trap_count;
        uint32_t ran = 0u;
        uint32_t op;
        bool trapped;
        emu_run_reason_t r;

        if (h->pc - TRAP_BASE < sizeof(g_trap)) {
            g_spk_stats.ended++;
            break; /* where every trap's handler is one ECALL */
        }
        g_spk_pc = h->pc;
        g_spk_insn = spk_peek(h);
        op = g_spk_insn & 0x7Fu;
        spk_before(h);
        g_spk_bytes = false;
        r = rv_backend_interp.run(g_interp.run.cpu, 1u, &ran);
        spk_step();
        spk_lines();
        g_spk_stats.steps++;
        trapped = h->trap_count != traps;
        if (trapped) {
            g_spk_stats.traps++;
            if ((((h->priv == RV_PRIV_M) ? h->mcause : h->scause) &
                 RV_CAUSE_INTERRUPT) != 0u) {
                g_spk_stats.interrupts++;
            }
        }
        if (fz_show) {
            fprintf(stderr, "  %08x: %08x  %s%s\n", g_spk_pc, g_spk_insn,
                    spk_disasm(g_spk_insn), trapped ? "  (trap)" : "");
        }
        if (!spk_permit(h, trapped)) {
            g_spk_stats.cut++;
            return;
        }
        spk_compare(trapped || op == 0x73u || g_spk_insn == 0u,
                    trapped || op == 0x23u || op == 0x27u || op == 0x2Fu ||
                        op == 0x0Fu || (op & 3u) != 3u);
        if (r == EMU_RUN_HALTED || r == EMU_RUN_WFI ||
            h->state != EMU_STATE_RUNNING) {
            g_spk_stats.ended++;
            break;
        }
        if (spk_waiting()) {
            spk_wake();
        }
    }
    if (g_spk_diffs == 0u) {
        spk_compare(true, true);
    }
    if (g_spk_diffs != 0u && !g_spk_list) {
        dump_program();
        abort();
    }
}

#endif /* RV32_SPIKE_H */
