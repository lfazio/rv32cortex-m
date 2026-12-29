/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_hv.c - the virtualization support function: the host's mode and its
 * guests', the registers there are two of, and what each mode may reach.
 *
 * R01UH0865EJ0140, the RH850G4MH Virtualization User's Manual: Hardware,
 * is the reference throughout, and for the controllers' half and the
 * counters' R01UH0923EJ0130, the RH850/U2B's. **There is no other check**:
 * no board here has one of these, so what these pages were misread to say
 * the tests say too.
 *
 * Twenty system registers are two each (section 2.5.7). The ones in use
 * are always the ordinary ones, `psw`, `spid`, the MPU's MPM and `sr`, so
 * that nothing an instruction does has to ask whose they are; the other
 * mode's wait in sr[9], by the numbers the host knows the guest's by, and
 * the two sets change places when the mode does. In a guest, therefore,
 * sr[9][5] is not GMPSW but the host's PSW -- which a guest cannot see,
 * selID 9 being the host's alone.
 */

#include "g4mh/g4mh_cpu.h"
#include "g4mh/g4mh_intc.h"

static const struct {
    uint8_t bank, reg, gm;
} k_twice[] = {
    {0u, G4MH_SR_EIPC, 0u},
    {0u, G4MH_SR_EIPSW, G4MH_SR_GMEIPSW},
    {0u, G4MH_SR_FEPC, 2u},
    {0u, G4MH_SR_FEPSW, G4MH_SR_GMFEPSW},
    {0u, G4MH_SR_PSW, G4MH_SR_GMPSW},
    {0u, G4MH_SR_EIIC, 13u},
    {0u, G4MH_SR_FEIC, 14u},
    {0u, G4MH_SR_EIWR, 28u},
    {0u, G4MH_SR_FEWR, 29u},
    {1u, G4MH_SR_SPID, G4MH_SR_GMSPID},
    {1u, G4MH_SR_SPIDLIST, G4MH_SR_GMSPIDLIST},
    {1u, G4MH_SR_EBASE, G4MH_SR_GMEBASE},
    {1u, G4MH_SR_INTBP, G4MH_SR_GMINTBP},
    {1u, G4MH_SR_SVLOCK, 24u},
    {G4MH_SELID_INT, G4MH_SR_HTCFG0, G4MH_SR_GMPEID},
    {G4MH_SELID_INT, G4MH_SR_MEA, 6u},
    {G4MH_SELID_INT, G4MH_SR_MEI, 8u},
    {G4MH_SELID_INT, G4MH_SR_INTCFG, G4MH_SR_GMINTCFG},
    {G4MH_SELID_INT, G4MH_SR_PLMR, G4MH_SR_GMPLMR},
    {5u, 0u, G4MH_SR_GMMPM}, /* MPM: the MPU's, in sr for the exchange */
};

/* ------------------------------------------------------------------ */
/* The modes                                                           */
/* ------------------------------------------------------------------ */

static void exchange(g4mh_cpu_t *c)
{
    uint32_t *const other = c->sr[G4MH_SELID_GUEST];

    c->sr[0][G4MH_SR_PSW] = c->psw;
#if G4MH_EXT_MPU
    c->sr[1][G4MH_SR_SPID] = c->spid;
    c->sr[5][0] = c->mpu->mpm;
#endif
    for (unsigned i = 0u; i < sizeof(k_twice) / sizeof(k_twice[0]); i++) {
        uint32_t *const mine = &c->sr[k_twice[i].bank][k_twice[i].reg];
        const uint32_t v = *mine;

        *mine = other[k_twice[i].gm];
        other[k_twice[i].gm] = v;
    }
    c->psw = c->sr[0][G4MH_SR_PSW];
#if G4MH_EXT_MPU
    c->spid = c->sr[1][G4MH_SR_SPID];
    c->mpu->mpm = c->sr[5][0];
#endif
}

/* Never with the flags split: a block's helper has packed them. */
void g4mh_hv_enter(g4mh_cpu_t *c, unsigned vm)
{
    if ((c->vm == G4MH_VM_GUEST) != (vm == G4MH_VM_GUEST)) {
        exchange(c);
    }
    c->vm = (uint8_t)vm;
#if G4MH_EXT_MPU
    g4mh_mpu_set_vm(c->mpu, vm);
    c->mpu_active = g4mh_mpu_is_active(c->mpu);
#endif
    g4mh_jit_ctx_refresh(c);
    c->irq_dirty = true;
}

void g4mh_hv_enable(g4mh_cpu_t *c, bool on)
{
    /* "When PID.HV is cleared ... this bit is always cleared" (3.21). */
    on = on && (c->sr[1][G4MH_SR_PID] & G4MH_PID_HV) != 0u;
    if (on == (c->vm != G4MH_VM_OFF)) {
        return;
    }
    c->sr[1][G4MH_SR_HVCFG] = on ? G4MH_HVCFG_HVE : 0u;
    /* Out of it GM and GPID are 0, and into it is into the host's mode. */
    c->sr[0][G4MH_SR_PSWH] = 0u;
    g4mh_hv_enter(c, on ? G4MH_VM_HOST : G4MH_VM_OFF);
    /* Which of the MPU's entries are asked is not in a block's key. */
    g4mh_jit_gen_bump();
}

/* What of sr is not 0 out of reset, for the function. */
void g4mh_hv_reset(g4mh_cpu_t *c)
{
    uint32_t *const g = c->sr[G4MH_SELID_GUEST];

    c->vm = G4MH_VM_OFF;
    c->sr[1][G4MH_SR_SPIDLIST] = G4MH_SPIDLIST_RESET;
    c->sr[G4MH_SELID_DBG][G4MH_SR_DBGEN] = G4MH_DBGEN_RESET;
    g[G4MH_SR_GMEIPSW] = G4MH_PSW_ID;
    g[G4MH_SR_GMFEPSW] = G4MH_PSW_ID;
    g[G4MH_SR_GMPSW] = G4MH_PSW_EBV | G4MH_PSW_ID;
    g[G4MH_SR_GMSPID] = c->sr[1][G4MH_SR_SPID];
    g[G4MH_SR_GMSPIDLIST] = G4MH_SPIDLIST_RESET;
    g[G4MH_SR_GMINTCFG] = G4MH_GMINTCFG_RESET;
    g[G4MH_SR_GMPLMR] = G4MH_PLMR_PLM_MASK;
    g[G4MH_SR_GMPEID] = c->coreid;
}

/* ------------------------------------------------------------------ */
/* Whose an exception is                                               */
/* ------------------------------------------------------------------ */

/*
 * Section 4.1.8. A guest's own exceptions are its own, but for a refusal
 * of the MPU's and a system error, which GMCFG says; HVTRAP and what comes
 * from outside for the host are the host's. FEINT and EIINT have one cause
 * whoever they are for, and are taken by the function that knows.
 */
bool g4mh_hv_takes(const g4mh_cpu_t *c, g4mh_exc_t cause)
{
    const uint32_t cfg = c->sr[1][G4MH_SR_GMCFG];
    const uint32_t code = G4MH_EXC_CODE(cause);

    if (G4MH_EXC_IS_MIP(code) || G4MH_EXC_IS_MDP(code) ||
        G4MH_EXC_IS_MDP_TABLE(code)) {
        return (cfg & ((code & G4MH_EXC_BY_HOST) != 0u ? G4MH_GMCFG_HMP
                                                       : G4MH_GMCFG_GMP)) != 0u;
    }
    if (G4MH_EXC_IS_SYSERR(code)) {
        return (cfg & G4MH_GMCFG_GSYSE) != 0u;
    }
    return code == G4MH_EXC_FENMI || G4MH_EXC_IS_BG(code) ||
           G4MH_EXC_IS_HVTRAP(code);
}

/* ------------------------------------------------------------------ */
/* Interrupts in a guest                                               */
/* ------------------------------------------------------------------ */

static uint32_t gpid_of(uint32_t bind)
{
    return (bind & G4MH_EIBD_GPID_MASK) >> G4MH_EIBD_GPID_SHIFT;
}

/*
 * The order of table 4.1: FENMI, the host's FEINT and EIINT, the two that
 * are another guest's, and this one's own. The controller reports one
 * channel, the host's before any other whatever its priority (section 9),
 * so that a host's EIINT which is masked keeps the guests' waiting.
 *
 * A background interrupt is an exception to the host made of an interrupt
 * to a guest, and both have a say (tables 4.7 and 4.8): the host's PSW.ID
 * and NP, and this guest's mask for that level.
 */
g4mh_hv_irq_t g4mh_hv_pending(const g4mh_cpu_t *c, int *ch, unsigned *pri)
{
    const uint32_t *const host = c->sr[G4MH_SELID_GUEST];
    const uint32_t hpsw = host[G4MH_SR_GMPSW];
    const bool open = (hpsw & (G4MH_PSW_ID | G4MH_PSW_NP)) == 0u;
    const bool np = (c->psw & G4MH_PSW_NP) != 0u;
    g4mh_intc_for_t fe, ei;
    bool gm_admits;

    *ch = -1;
    if (c->intc == NULL) {
        return G4MH_HV_NONE;
    }
    if (g4mh_intc_fenmi_pending(c->intc)) {
        return G4MH_HV_FENMI;
    }
    fe = g4mh_intc_fe_for(c->intc);
    if (fe == G4MH_FOR_HOST && (hpsw & G4MH_PSW_NP) == 0u) {
        return G4MH_HV_FEINT;
    }
    *ch = g4mh_intc_pending_for(c->intc, c->coreid, pri, &ei);
    if (ei == G4MH_FOR_HOST && open &&
        g4mh_ceiling_admits(host[G4MH_SR_GMINTCFG], host[G4MH_SR_GMPLMR], hpsw,
                            c->sr[G4MH_SELID_INT][G4MH_SR_ISPR], *pri)) {
        return G4MH_HV_EIINT;
    }
    gm_admits = ei > G4MH_FOR_HOST &&
                (c->psw & (G4MH_PSW_ID | G4MH_PSW_NP)) == 0u &&
                g4mh_ceiling_admits(c->sr[G4MH_SELID_INT][G4MH_SR_INTCFG],
                                    c->sr[G4MH_SELID_INT][G4MH_SR_PLMR], c->psw,
                                    0u, *pri);
    if (fe == G4MH_FOR_OTHER && open && !np) {
        return G4MH_HV_BGFEINT;
    }
    if (ei == G4MH_FOR_OTHER && open && gm_admits) {
        return G4MH_HV_BGEIINT;
    }
    if (fe == G4MH_FOR_GUEST && !np) {
        return G4MH_HV_GMFEINT;
    }
    return (ei == G4MH_FOR_GUEST && gm_admits) ? G4MH_HV_GMEIINT : G4MH_HV_NONE;
}

uint32_t g4mh_hv_bg_cause(const g4mh_cpu_t *c, g4mh_hv_irq_t what, int ch)
{
    if (what == G4MH_HV_BGFEINT) { /* FEINT has channel 0 alone here */
        return G4MH_EXC_BGFEINT | gpid_of(c->intc->fibd) << 16;
    }
    return (G4MH_EXC_BGEIINT + (uint32_t)ch) |
           gpid_of(g4mh_intc_bind(c->intc, (uint32_t)ch)) << 16;
}

/*
 * IMSR (section 3.3.1.6), as it is asked for: of each interrupt that the
 * controller reports, the first condition that keeps it waiting -- the
 * ceiling, PLMR, ID, NP, in that order, and none of those behind it. In a
 * guest the bits from 8 up are what the host's registers keep, and the
 * lower ones the guest's; a background interrupt is kept by both sides,
 * and shows both (tables 3.8 and 3.9).
 */
#define IMSR_EEIM 0x001u
#define IMSR_EPLM 0x002u
#define IMSR_EID 0x004u
#define IMSR_ENP 0x008u
#define IMSR_FNP 0x010u
#define IMSR_H 8u

static uint32_t kept_by_psw(uint32_t psw)
{
    return (psw & G4MH_PSW_ID) != 0u   ? IMSR_EID
           : (psw & G4MH_PSW_NP) != 0u ? IMSR_ENP
                                       : 0u;
}

static uint32_t kept_by(uint32_t cfg, uint32_t plmr, uint32_t psw,
                        uint32_t ispr, unsigned pri)
{
    /* With PLMR out of the way the ceiling's is what is left. */
    if (!g4mh_ceiling_admits(cfg, 64u, psw, ispr, pri)) {
        return IMSR_EEIM;
    }
    return pri >= (plmr & G4MH_PLMR_PLM_MASK) ? IMSR_EPLM : kept_by_psw(psw);
}

uint32_t g4mh_imsr(const g4mh_cpu_t *c)
{
    const uint32_t *const host = c->sr[G4MH_SELID_GUEST];
    const uint32_t *const in = c->sr[G4MH_SELID_INT];
    const uint32_t hpsw = host[G4MH_SR_GMPSW];
    const uint32_t fnp = (c->psw & G4MH_PSW_NP) != 0u ? IMSR_FNP : 0u;
    g4mh_intc_for_t fe, ei;
    unsigned pri = 0u;
    uint32_t v = 0u;

    if (c->intc == NULL) {
        return 0u;
    }
    fe = g4mh_intc_fe_for(c->intc);
    (void)g4mh_intc_pending_for(c->intc, c->coreid, &pri, &ei);

    if (fe == G4MH_FOR_HOST && c->vm == G4MH_VM_GUEST) {
        v |= ((hpsw & G4MH_PSW_NP) != 0u ? IMSR_FNP : 0u) << IMSR_H;
    } else if (fe != G4MH_FOR_NONE) {
        v |= fnp;
        if (fe == G4MH_FOR_OTHER) {
            v |= kept_by_psw(hpsw) << IMSR_H;
        }
    }
    if (ei == G4MH_FOR_HOST && c->vm == G4MH_VM_GUEST) {
        v |= kept_by(host[G4MH_SR_GMINTCFG], host[G4MH_SR_GMPLMR], hpsw,
                     in[G4MH_SR_ISPR], pri)
             << IMSR_H;
    } else if (ei != G4MH_FOR_NONE) {
        const uint32_t own = kept_by(in[G4MH_SR_INTCFG], in[G4MH_SR_PLMR],
                                     c->psw, in[G4MH_SR_ISPR], pri);

        v |= own;
        if (ei == G4MH_FOR_OTHER && (own & (IMSR_EEIM | IMSR_EPLM)) == 0u) {
            v |= kept_by_psw(hpsw) << IMSR_H;
        }
    }
    return v;
}

/* ------------------------------------------------------------------ */
/* LDM.GSR and STM.GSR                                                 */
/* ------------------------------------------------------------------ */

/* Table 4.11, in its order: selID in the high bits, regID in the low. */
#define GSR(bank, reg) (uint16_t)(((bank) << 5) | (reg))
static const uint16_t k_gsr[] = {
    GSR(0, 6),  GSR(0, 7),  GSR(0, 16), GSR(0, 17), GSR(0, 20), GSR(1, 5),
    GSR(1, 11), GSR(1, 12), GSR(2, 15), GSR(2, 16), GSR(2, 17), GSR(2, 18),
    GSR(5, 8),  GSR(5, 9),  GSR(5, 11), GSR(5, 12), GSR(5, 16), GSR(9, 0),
    GSR(9, 1),  GSR(9, 2),  GSR(9, 3),  GSR(9, 5),  GSR(9, 6),  GSR(9, 8),
    GSR(9, 13), GSR(9, 14), GSR(9, 16), GSR(9, 17), GSR(9, 19), GSR(9, 20),
    GSR(9, 21), GSR(9, 22), GSR(9, 24), GSR(9, 25), GSR(9, 28), GSR(9, 29),
};
#define GSR_WORDS ((unsigned)(sizeof(k_gsr) / sizeof(k_gsr[0])))

/*
 * Every word is read before the first register is written: a refused one
 * leaves the registers as they were, where the manual lets some have been
 * loaded and asks only that the instruction can be run again.
 */
g4mh_exc_t g4mh_gsr(g4mh_cpu_t *c, uint32_t adr, bool store)
{
    uint32_t w[GSR_WORDS];

    adr &= ~3u;
    for (unsigned i = 0u; i < GSR_WORDS; i++) {
        const uint32_t at = adr + 4u * i;
        const g4mh_exc_t e =
            store ? g4mh_store(c, at, 4u,
                               g4mh_sr_read(c, k_gsr[i] >> 5, k_gsr[i] & 31u))
                  : g4mh_load(c, at, 4u, false, &w[i]);

        if (e != G4MH_EXC_NONE) {
            return e;
        }
    }
    for (unsigned i = 0u; !store && i < GSR_WORDS; i++) {
        g4mh_sr_write(c, k_gsr[i] >> 5, k_gsr[i] & 31u, w[i]);
    }
    return G4MH_EXC_NONE;
}

/* ------------------------------------------------------------------ */
/* The system registers                                                */
/* ------------------------------------------------------------------ */

/*
 * Whether the host's supervisor alone may reach a register, with HVE set
 * (section 2.1.3 and the tables of chapter 3): those of the function, and
 * those that configure what the guests share -- the cache, the counters,
 * the entries' SPIDs. Some of them a supervisor may still read.
 */
static bool hosts(unsigned bank, unsigned reg, bool write)
{
    switch (bank) {
    case 0u:
        return (reg == G4MH_SR_PSWH && write) || reg == G4MH_SR_EIPSWH ||
               reg == G4MH_SR_FEPSWH || reg == G4MH_SR_SNZCFG;
    case 1u:
        return reg == G4MH_SR_HVCFG || reg == G4MH_SR_GMCFG ||
               (reg == G4MH_SR_HVSB && write);
    case G4MH_SELID_DBG:
        return reg == G4MH_SR_DBGEN;
    case 4u: /* ICTAGL, ICTAGH, ICDATL and ICDATH; ICCTRL */
        return (reg >= 16u && reg <= 19u) || (reg == 24u && write);
    case 5u: /* MPBK; MPCFG and the MPIDn */
        return reg == 17u || (write && (reg == 2u || reg >= 24u));
    case G4MH_SELID_GUEST:
        return true;
    case G4MH_SELID_PMU:
        return reg == G4MH_SR_TSCTRL || reg == G4MH_SR_PMGMCTRL ||
               (write && (reg == G4MH_SR_TSCOUNTL || reg == G4MH_SR_TSCOUNTH));
    case 12u: /* but LSCFG */
        return reg != 2u;
    case 13u: /* but L1RCFG */
        return reg != 12u;
    default:
        return false;
    }
}

/* `user_ok`: whether user mode may reach it, HVE set or not. */
g4mh_exc_t g4mh_hv_access(const g4mh_cpu_t *c, unsigned bank, unsigned reg,
                          bool write, bool user_ok)
{
    const bool user = (c->psw & G4MH_PSW_UM) != 0u;
    const bool guest = c->vm == G4MH_VM_GUEST;

    if (bank == G4MH_SELID_PM || bank == G4MH_SELID_PMSUB) {
        /* The host's, a guest's if PMGMCTRL gives it the channel, and a
         * user's, of either, if PMUMCTRL does (`user_ok`). */
        const uint32_t given = c->sr[G4MH_SELID_PMU][G4MH_SR_PMGMCTRL];

        if ((user && !user_ok) || (guest && ((given >> (reg & 7u)) & 1u) == 0u)) {
            return G4MH_EXC_PIE;
        }
        return G4MH_EXC_NONE;
    }
    if (hosts(bank, reg, write)) {
        return (user || guest) ? G4MH_EXC_PIE : G4MH_EXC_NONE;
    }
    /* PSWH and HVSB are anyone's to read. */
    user_ok = user_ok || (bank == 0u && reg == G4MH_SR_PSWH) ||
              (bank == 1u && reg == G4MH_SR_HVSB);
    return (user && !user_ok) ? G4MH_EXC_PIE : G4MH_EXC_NONE;
}

/* The bits of the PSW's own form in EIPSW and FEPSW, a guest's. */
static uint32_t gm_psw_writable(const g4mh_cpu_t *c)
{
    return G4MH_PSW_UM | G4MH_PSW_EIMASK_MASK | G4MH_PSW_EBV | 0xFFu |
           (G4MH_EXT_FPU ? G4MH_PSW_CU0 : 0u) |
           ((G4MH_EXT_FXU && (c->sr[1][G4MH_SR_PID] & G4MH_PID_HAS_FXU) != 0u)
                ? G4MH_PSW_CU1
                : 0u);
}

/* PSW.CU0 and CU1 are a guest's to set if GMCFG says so, and 0 if not. */
uint32_t g4mh_hv_guest_cu(const g4mh_cpu_t *c)
{
    return c->sr[1][G4MH_SR_GMCFG] & (G4MH_GMCFG_GCU0 | G4MH_GMCFG_GCU1);
}

/* selID 9, from the host: section 3.12. */
static void guest_write(g4mh_cpu_t *c, unsigned reg, uint32_t val)
{
    uint32_t *const r = &c->sr[G4MH_SELID_GUEST][reg];
    uint32_t m;

    switch (reg) {
    case 0u: /* GMEIPC, GMFEPC, GMMEA, GMMEI */
    case 2u:
    case 6u:
    case 8u:
    case 13u: /* GMEIIC, GMFEIC, GMEIWR, GMFEWR */
    case 14u:
    case 28u:
    case 29u:
        m = ~0u;
        break;
    case G4MH_SR_GMEIPSW:
    case G4MH_SR_GMFEPSW:
        m = gm_psw_writable(c);
        break;
    case G4MH_SR_GMPSW: /* EBV is 1, always */
        m = gm_psw_writable(c) &
            ~(G4MH_PSW_EBV | G4MH_PSW_CU0 | G4MH_PSW_CU1);
        m |= gm_psw_writable(c) & g4mh_hv_guest_cu(c);
        break;
    case G4MH_SR_GMSPID:
        /* One the host itself may have: GMSPIDLIST limits the guest. */
        if (((c->sr[1][G4MH_SR_SPIDLIST] >> (val & 0x1Fu)) & 1u) == 0u) {
            return;
        }
        m = 0x1Fu;
        break;
    case G4MH_SR_GMSPIDLIST: /* likewise no more than the host's */
        val &= c->sr[1][G4MH_SR_SPIDLIST];
        m = ~0u;
        break;
    case G4MH_SR_GMEBASE:
        m = 0xFFFFFE03u;
        break;
    case G4MH_SR_GMINTBP:
        m = 0xFFFFFE00u;
        break;
    case G4MH_SR_GMINTCFG: /* ULNR; EPL is 1 and ISPC 0, always */
        m = 0x003F0000u;
        break;
    case G4MH_SR_GMPLMR:
        m = G4MH_PLMR_PLM_MASK;
        break;
    case 24u: /* GMSVLOCK, which holds the guest and not the host */
        m = G4MH_SVLOCK_SVL;
        break;
    case G4MH_SR_GMMPM:
        m = G4MH_MPM_MPE | G4MH_MPM_SVP | G4MH_MPM_GMPE;
        break;
    case G4MH_SR_GMPEID:
        m = 0x1Fu;
        break;
    default:
        return; /* undefined: the write is ignored */
    }
    *r = (*r & ~m) | (val & m);
}

bool g4mh_hv_write(g4mh_cpu_t *c, unsigned bank, unsigned reg, uint32_t val)
{
    const bool on = c->vm != G4MH_VM_OFF;

    switch (bank) {
    case 0u:
        if (reg == G4MH_SR_PSWH) {
            return true; /* EIRET's and FERET's to change, and no LDSR's */
        }
        if (reg != G4MH_SR_EIPSWH && reg != G4MH_SR_FEPSWH) {
            return false;
        }
        val &= G4MH_PSWH_MASK;
        break;
    case 1u:
        if (reg == G4MH_SR_HVCFG) {
            g4mh_hv_enable(c, (val & G4MH_HVCFG_HVE) != 0u);
            return true;
        }
        if (reg == G4MH_SR_GMCFG) {
            val &= G4MH_GMCFG_MASK;
            if (on) {
                c->sr[1][reg] = val;
                c->sr[G4MH_SELID_GUEST][G4MH_SR_GMPSW] &=
                    ~(G4MH_PSW_CU0 | G4MH_PSW_CU1) | g4mh_hv_guest_cu(c);
            }
            return true;
        }
        if (reg != G4MH_SR_HVSB) {
            return false;
        }
        break;
    case G4MH_SELID_INT: /* IMSR and ICSR are to be read */
        return reg == G4MH_SR_IMSR || reg == G4MH_SR_ICSR;
    case G4MH_SELID_DBG:
        if (reg != G4MH_SR_DBGEN) {
            return false;
        }
        val &= G4MH_DBGEN_RESET;
        break;
    case G4MH_SELID_GUEST:
        if (c->vm == G4MH_VM_HOST) {
            guest_write(c, reg, val);
        }
        return true;
    case G4MH_SELID_PMU:
        if (reg != G4MH_SR_PMGMCTRL) {
            return false;
        }
        val &= 0xFFu;
        break;
    default:
        return false;
    }
    if (on) { /* else undefined registers, whose values stay */
        c->sr[bank][reg] = val;
    }
    return true;
}

bool g4mh_hv_read(const g4mh_cpu_t *c, unsigned bank, unsigned reg,
                  uint32_t *out)
{
    const bool on = c->vm != G4MH_VM_OFF;

    switch (bank) {
    case 0u:
        if (on || (reg != G4MH_SR_PSWH && reg != G4MH_SR_EIPSWH &&
                   reg != G4MH_SR_FEPSWH)) {
            return false;
        }
        break;
    case 1u:
        if (on || (reg != G4MH_SR_GMCFG && reg != G4MH_SR_HVSB)) {
            return false;
        }
        break;
    case G4MH_SELID_INT:
        if (reg == G4MH_SR_IMSR) {
            *out = g4mh_imsr(c);
            return true;
        }
        if (reg != G4MH_SR_ICSR) {
            return false;
        }
        /*
         * PMEI, "an EIINT with the priority level masked by the PLMR
         * register exists" (the U2B's table 3.47), asked of PLMR alone: a
         * register that HVE makes undefined, IMSR being there.
         */
        if (!on && c->intc != NULL) {
            unsigned pri = 0u;

            *out = (g4mh_intc_pending_pri(c->intc, c->coreid, &pri) >= 0 &&
                    pri >= (c->sr[bank][G4MH_SR_PLMR] & G4MH_PLMR_PLM_MASK))
                       ? 1u
                       : 0u;
            return true;
        }
        break;
    case G4MH_SELID_DBG:
        if (on || reg != G4MH_SR_DBGEN) {
            return false;
        }
        break;
    case G4MH_SELID_GUEST:
        if (c->vm == G4MH_VM_HOST) {
            return false;
        }
        break;
    case G4MH_SELID_PMU:
        if (on || reg != G4MH_SR_PMGMCTRL) {
            return false;
        }
        break;
    case G4MH_SELID_PM:
        if (on || reg >= G4MH_PM_CHANNELS) {
            return false;
        }
        *out = c->sr[bank][reg] & G4MH_PMCTRL_MASK_NO_HV;
        return true;
    default:
        return false;
    }
    *out = 0u; /* an undefined register */
    return true;
}
