/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ppc_gdb.c - what gdb needs to know about the e200z7, and nothing else.
 * The counterpart of rv_gdb.c, g4mh_gdb.c and armv7m_gdb.c: the protocol
 * is src/emu/emu_gdb.c and has no ISA in it.
 *
 * The register file is gdb's "org.gnu.gdb.power.core" feature, which
 * gdb insists on by name and checks register by register: r0..r31, pc,
 * msr, cr, lr, ctr, xer. Thirty-eight registers numbered by position,
 * and the pc is 32 -- five control registers follow it, so it is *not*
 * the last, which the stub assumed until there was a target here to
 * make that wrong.
 *
 * **This is the first big-endian target, and the stub encoded every
 * register little-endian.** gdb reads a `g` packet in the target's
 * byte order; the stub now takes that order from the bus, where
 * ppc_frontend.c states it once, so nothing here says it again.
 * scripts/gdb-check.sh holds the pc at a breakpoint against the ELF's
 * symbol for `main`, which is the comparison that can see it: a
 * register written and read back cannot, because a swapped encoding is
 * swapped both ways.
 *
 * Then gdb's "org.gnu.gdb.power.spe": the SPE's upper halves ev0h..ev31h,
 * its 64-bit `acc` and SPEFSCR (ppc_spe.c). gdb combines r<n> and
 * ev<n>h into ev0..ev31 itself. SPEFSCR sat in a feature of its own
 * while the model had no upper halves, because describing them would
 * have meant registers that read zero and dropped every write, which a
 * debugger shows as values; now they are the state.
 *
 * Then a feature of our own with the SPRs, past the end of the `g` packet.
 */

#include "emu/emu_gdb.h"
#include "ppc/ppc_cpu.h"

#define PPC_GDB_PC 32u
#define PPC_GDB_MSR 33u
#define PPC_GDB_CR 34u
#define PPC_GDB_LR 35u
#define PPC_GDB_CTR 36u
#define PPC_GDB_XER 37u
/*
 * gdb's SPE feature after the core: the 32 upper halves, the 64-bit
 * accumulator and SPEFSCR, in that order -- gdb checks the feature for
 * all three by name, and builds ev0..ev31 from r<n> and ev<n>h itself.
 */
#define PPC_GDB_EVH 38u
#define PPC_GDB_ACC 70u
#define PPC_GDB_SPEFSCR 71u
#define PPC_GDB_SPR0 72u /* and the special purpose registers after it */

/*
 * The special purpose registers, by number, less those that are above
 * already (lr, ctr, xer, spefscr) and the second numbers of one that is here
 * (sprg4..7 as a user reads them, the time base as it is written). gdb has no
 * feature for them and takes any name in a feature of ours; `info registers
 * spr` prints them. Each name is also its row in the description below, so
 * that the two cannot come apart.
 */
#define PPC_GDB_SPRS(X) \
    X(dec, PPC_SPR_DEC) \
    X(srr0, PPC_SPR_SRR0) \
    X(srr1, PPC_SPR_SRR1) \
    X(pid0, PPC_SPR_PID0) \
    X(decar, PPC_SPR_DECAR) \
    X(csrr0, PPC_SPR_CSRR0) \
    X(csrr1, PPC_SPR_CSRR1) \
    X(dear, PPC_SPR_DEAR) \
    X(esr, PPC_SPR_ESR) \
    X(ivpr, PPC_SPR_IVPR) \
    X(usprg0, PPC_SPR_USPRG0) \
    X(tbl, PPC_SPR_TBL_R) \
    X(tbu, PPC_SPR_TBU_R) \
    X(sprg0, PPC_SPR_SPRG0 + 0u) \
    X(sprg1, PPC_SPR_SPRG0 + 1u) \
    X(sprg2, PPC_SPR_SPRG0 + 2u) \
    X(sprg3, PPC_SPR_SPRG0 + 3u) \
    X(sprg4, PPC_SPR_SPRG0 + 4u) \
    X(sprg5, PPC_SPR_SPRG0 + 5u) \
    X(sprg6, PPC_SPR_SPRG0 + 6u) \
    X(sprg7, PPC_SPR_SPRG0 + 7u) \
    X(pir, PPC_SPR_PIR) \
    X(pvr, PPC_SPR_PVR) \
    X(dbsr, PPC_SPR_DBSR) \
    X(dbcr0, PPC_SPR_DBCR0 + 0u) \
    X(dbcr1, PPC_SPR_DBCR0 + 1u) \
    X(dbcr2, PPC_SPR_DBCR0 + 2u) \
    X(iac1, PPC_SPR_IAC1 + 0u) \
    X(iac2, PPC_SPR_IAC1 + 1u) \
    X(iac3, PPC_SPR_IAC1 + 2u) \
    X(iac4, PPC_SPR_IAC1 + 3u) \
    X(dac1, PPC_SPR_DAC1) \
    X(dac2, PPC_SPR_DAC1 + 1u) \
    X(dvc1, PPC_SPR_DVC1) \
    X(dvc2, PPC_SPR_DVC1 + 1u) \
    X(tsr, PPC_SPR_TSR) \
    X(tcr, PPC_SPR_TCR) \
    X(ivor0, PPC_SPR_IVOR0 + 0u) \
    X(ivor1, PPC_SPR_IVOR0 + 1u) \
    X(ivor2, PPC_SPR_IVOR0 + 2u) \
    X(ivor3, PPC_SPR_IVOR0 + 3u) \
    X(ivor4, PPC_SPR_IVOR0 + 4u) \
    X(ivor5, PPC_SPR_IVOR0 + 5u) \
    X(ivor6, PPC_SPR_IVOR0 + 6u) \
    X(ivor7, PPC_SPR_IVOR0 + 7u) \
    X(ivor8, PPC_SPR_IVOR0 + 8u) \
    X(ivor9, PPC_SPR_IVOR0 + 9u) \
    X(ivor10, PPC_SPR_IVOR0 + 10u) \
    X(ivor11, PPC_SPR_IVOR0 + 11u) \
    X(ivor12, PPC_SPR_IVOR0 + 12u) \
    X(ivor13, PPC_SPR_IVOR0 + 13u) \
    X(ivor14, PPC_SPR_IVOR0 + 14u) \
    X(ivor15, PPC_SPR_IVOR0 + 15u) \
    X(l1cfg0, PPC_SPR_L1CFG0) \
    X(l1cfg1, PPC_SPR_L1CFG1) \
    X(ivor32, PPC_SPR_IVOR32 + 0u) \
    X(ivor33, PPC_SPR_IVOR32 + 1u) \
    X(ivor34, PPC_SPR_IVOR32 + 2u) \
    X(ivor35, PPC_SPR_IVOR32 + 3u) \
    X(dbcr3, PPC_SPR_DBCR3) \
    X(dbcnt, PPC_SPR_DBCNT) \
    X(dbcr4, PPC_SPR_DBCR4) \
    X(dbcr5, PPC_SPR_DBCR5) \
    X(iac5, PPC_SPR_IAC5 + 0u) \
    X(iac6, PPC_SPR_IAC5 + 1u) \
    X(iac7, PPC_SPR_IAC5 + 2u) \
    X(iac8, PPC_SPR_IAC5 + 3u) \
    X(dberc0, PPC_SPR_DBERC0) \
    X(mcsrr0, PPC_SPR_MCSRR0) \
    X(mcsrr1, PPC_SPR_MCSRR1) \
    X(mcsr, PPC_SPR_MCSR) \
    X(mcar, PPC_SPR_MCAR) \
    X(dsrr0, PPC_SPR_DSRR0) \
    X(dsrr1, PPC_SPR_DSRR1) \
    X(ddam, PPC_SPR_DDAM) \
    X(dbcr6, PPC_SPR_DBCR6) \
    X(sprg8, PPC_SPR_SPRG8) \
    X(sprg9, PPC_SPR_SPRG9) \
    X(mas0, PPC_SPR_MAS0) \
    X(mas1, PPC_SPR_MAS1) \
    X(mas2, PPC_SPR_MAS2) \
    X(mas3, PPC_SPR_MAS3) \
    X(mas4, PPC_SPR_MAS4) \
    X(mas6, PPC_SPR_MAS6) \
    X(tlb0cfg, PPC_SPR_TLB0CFG) \
    X(tlb1cfg, PPC_SPR_TLB1CFG) \
    X(l1finv1, PPC_SPR_L1FINV1) \
    X(devent, PPC_SPR_DEVENT) \
    X(hid0, PPC_SPR_HID0) \
    X(hid1, PPC_SPR_HID1) \
    X(l1csr0, PPC_SPR_L1CSR0) \
    X(l1csr1, PPC_SPR_L1CSR1) \
    X(mmucsr0, PPC_SPR_MMUCSR0) \
    X(bucsr, PPC_SPR_BUCSR) \
    X(mmucfg, PPC_SPR_MMUCFG) \
    X(l1finv0, PPC_SPR_L1FINV0) \
    X(svr, PPC_SPR_SVR)

#define SPR_NUMBER(name, number) (number),
static const uint16_t k_spr[] = {PPC_GDB_SPRS(SPR_NUMBER)};
#undef SPR_NUMBER
#define PPC_GDB_NSPR ((unsigned)(sizeof(k_spr) / sizeof(k_spr[0])))
#define PPC_GDB_NREGS (PPC_GDB_SPR0 + PPC_GDB_NSPR)

/* Every register four bytes but acc, which is the `g` packet's only
 * eight: 72 registers, 292 bytes, 584 digits of EMU_GDB_MAX_PACKET. The
 * SPRs are past its end, asked for by one. */
#define W4X8 4u, 4u, 4u, 4u, 4u, 4u, 4u, 4u
#define SPR_WIDTH(name, number) 4u,
static const uint8_t k_ppc_widths[PPC_GDB_NREGS] = {
    W4X8, W4X8, W4X8, W4X8, W4X8, W4X8, W4X8, W4X8, /* r, pc..xer, ev0h.. */
    4u, 4u, 4u, 4u, 4u, 4u, /* ..ev31h */
    8u, /* acc */
    4u, /* spefscr */
    PPC_GDB_SPRS(SPR_WIDTH)
};
#undef W4X8
#undef SPR_WIDTH
_Static_assert(sizeof(k_ppc_widths) == PPC_GDB_NREGS, "a width per register");

static ppc_cpu_t *cpu_of_gdb(const emu_cpu_t *cpu)
{
    /* Same cast ppc_frontend.c makes: the core *is* the cpu. */
    return (ppc_cpu_t *)(void *)(uintptr_t)cpu;
}

/*
 * As mfspr and mtspr in supervisor state, whichever state the guest was
 * stopped in: a debugger looking at a user program's page fault wants
 * DEAR. So a write to tsr, dbsr or mcsr clears the bits that are ones in
 * it, and one to a register that is only read changes nothing, which gdb
 * shows by reading it back.
 */
static uint32_t spr_get(ppc_cpu_t *c, uint32_t spr)
{
    const uint32_t msr = c->msr;
    uint32_t v = 0u;

    c->msr = msr & ~PPC_MSR_PR;
    (void)ppc_spr_read(c, spr, &v);
    c->msr = msr;
    return v;
}

static void spr_set(ppc_cpu_t *c, uint32_t spr, uint32_t v)
{
    const uint32_t msr = c->msr;

    if (spr == PPC_SPR_TBL_R || spr == PPC_SPR_TBU_R) {
        spr = (spr == PPC_SPR_TBL_R) ? PPC_SPR_TBL_W : PPC_SPR_TBU_W;
    }
    c->msr = msr & ~PPC_MSR_PR;
    (void)ppc_spr_write(c, spr, v);
    c->msr = msr;
}

static uint64_t ppc_gdb_reg_get(const emu_cpu_t *cpu, unsigned n)
{
    const ppc_cpu_t *c = cpu_of_gdb(cpu);

    if (n >= PPC_GDB_SPR0) {
        return (n < PPC_GDB_NREGS) ? spr_get(cpu_of_gdb(cpu), k_spr[n - PPC_GDB_SPR0])
                                   : 0u;
    }
    if (n < 32u) {
        return c->r[n];
    }
    if (n >= PPC_GDB_EVH && n < PPC_GDB_EVH + 32u) {
        return c->gprh[n - PPC_GDB_EVH];
    }
    switch (n) {
    case PPC_GDB_PC:
        return c->pc;
    case PPC_GDB_MSR:
        return c->msr;
    case PPC_GDB_CR:
        return ppc_cr_get(c);
    case PPC_GDB_LR:
        return c->lr;
    case PPC_GDB_CTR:
        return c->ctr;
    case PPC_GDB_XER:
        return c->xer;
    case PPC_GDB_ACC:
        return c->acc;
    case PPC_GDB_SPEFSCR:
        return c->spefscr;
    default:
        return 0u;
    }
}

static void ppc_gdb_reg_set(emu_cpu_t *cpu, unsigned n, uint64_t v64)
{
    const uint32_t v = (uint32_t)v64; /* every register but acc is 32 bits */
    ppc_cpu_t *c = cpu_of_gdb(cpu);

    if (n >= PPC_GDB_SPR0) {
        if (n < PPC_GDB_NREGS) {
            spr_set(c, k_spr[n - PPC_GDB_SPR0], v);
        }
        return;
    }
    if (n < 32u) {
        c->r[n] = v;
        return;
    }
    if (n >= PPC_GDB_EVH && n < PPC_GDB_EVH + 32u) {
        c->gprh[n - PPC_GDB_EVH] = v;
        return;
    }
    if (n == PPC_GDB_ACC) {
        c->acc = v64;
        return;
    }
    switch (n) {
    case PPC_GDB_PC:
        c->pc = v & ~1u; /* see ppc_gdb_pc_set */
        break;
    case PPC_GDB_MSR:
        /*
         * Written whole, as mtmsr would not be: a debugger setting
         * EE has to see what EE does. Interrupt delivery re-reads MSR
         * before each run, and the translator's context is taken from
         * the state when the next run binds.
         */
        c->msr = v;
        c->irq_dirty = true;
        ppc_mmu_refresh(c); /* IS and DS choose the address space */
        break;
    case PPC_GDB_CR:
        ppc_cr_set(c, v);
        break;
    case PPC_GDB_LR:
        c->lr = v;
        break;
    case PPC_GDB_CTR:
        c->ctr = v;
        break;
    case PPC_GDB_XER:
        c->xer = v;
        break;
    case PPC_GDB_SPEFSCR:
        c->spefscr = v & PPC_SPEFSCR_IMPL; /* as mtspr leaves it */
        break;
    default:
        break;
    }
}

static uint32_t ppc_gdb_pc_get(const emu_cpu_t *cpu)
{
    return cpu_of_gdb(cpu)->pc;
}

/* Bit 0 is 0 in Book E and in VLE alike; only a debugger's write could
 * make it 1 (fuzz-gdb). */
static void ppc_gdb_pc_set(emu_cpu_t *cpu, uint32_t pc)
{
    cpu_of_gdb(cpu)->pc = pc & ~1u;
}

/*
 * gdb's core feature, in reg_get's order, as `powerpc:e500` -- the
 * nearest core gdb has: Book E, the SPE and embedded floating point, the
 * MAS TLB. Attached, gdb takes this over the file's architecture, so it
 * decides every name. Under `powerpc:common` the start-up's IVOR writes
 * read as 603 BAT writes (`mtibatu 0` for IVOR32), and at an address no
 * file covers `tlbwe` was the 603e's `tlbld` and `efsmul` AltiVec's
 * `vmuleud`. e500 lacks `rfdi` and `wait`, which print as `.long`.
 * Not `powerpc:vle`: the frontend runs Book E images as well as VLE ones.
 *
 * The SPRs are not saved and put back round a function that gdb calls in the
 * guest (`save-restore`): tsr's bits would be cleared by it, and dec go back.
 */
#define SPR_ROW(name, number)                        \
    "<reg name=\"" #name "\" bitsize=\"32\" type=\"uint32\" " \
    "save-restore=\"no\" group=\"spr\"/>"
static const char k_ppc_xml[] =
    "<?xml version=\"1.0\"?>"
    "<!DOCTYPE target SYSTEM \"gdb-target.dtd\">"
    "<target version=\"1.0\">"
    "<architecture>powerpc:e500</architecture>"
    "<feature name=\"org.gnu.gdb.power.core\">"
    "<reg name=\"r0\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r1\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r2\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r3\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r4\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r5\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r6\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r7\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r8\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r9\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r10\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r11\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r12\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r13\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r14\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r15\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r16\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r17\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r18\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r19\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r20\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r21\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r22\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r23\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r24\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r25\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r26\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r27\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r28\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r29\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r30\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"r31\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"pc\" bitsize=\"32\" type=\"code_ptr\"/>"
    "<reg name=\"msr\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"cr\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"lr\" bitsize=\"32\" type=\"code_ptr\"/>"
    "<reg name=\"ctr\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"xer\" bitsize=\"32\" type=\"uint32\"/>"
    "</feature>"
    "<feature name=\"org.gnu.gdb.power.spe\">"
    "<reg name=\"ev0h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev1h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev2h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev3h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev4h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev5h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev6h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev7h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev8h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev9h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev10h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev11h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev12h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev13h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev14h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev15h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev16h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev17h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev18h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev19h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev20h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev21h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev22h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev23h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev24h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev25h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev26h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev27h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev28h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev29h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev30h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"ev31h\" bitsize=\"32\" type=\"uint32\"/>"
    "<reg name=\"acc\" bitsize=\"64\" type=\"uint64\"/>"
    "<reg name=\"spefscr\" bitsize=\"32\" type=\"uint32\"/>"
    "</feature>"
    "<feature name=\"rv32cortex-m.e200.spr\">"
    PPC_GDB_SPRS(SPR_ROW)
    "</feature>"
    "</target>";

static const emu_gdb_target_t k_ppc_gdb_target = {
    .nregs = PPC_GDB_NREGS,
    .g_nregs = PPC_GDB_SPR0,
    .reg_bytes = 4u,
    .reg_width = k_ppc_widths,
    .pc_regno = PPC_GDB_PC, /* not the last: msr..xer follow it */
    .reg_get = ppc_gdb_reg_get,
    .reg_set = ppc_gdb_reg_set,
    .pc_get = ppc_gdb_pc_get,
    .pc_set = ppc_gdb_pc_set,
    .stop_signal = 5, /* SIGTRAP: an attach looks like a trap */
    .arch = "powerpc:e500",
    .target_xml = k_ppc_xml,
};

const emu_gdb_target_t *ppc_gdb_target(void);
const emu_gdb_target_t *ppc_gdb_target(void)
{
    return &k_ppc_gdb_target;
}
