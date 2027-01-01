/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv_csr.c - Machine-mode control and status registers.
 *
 * Only the CSRs this core actually implements are
 * implemented. Anything else raises an illegal-instruction exception, which
 * is the architecturally correct response to an access to a non-existent
 * CSR and is also how guest software probes for optional features.
 */

#include "rv32/rv_hart.h"
#include "rv32/rv_csr.h"

#include "emu/emu_entropy.h"

#if RV_EXT_ZICSR

/* ------------------------------------------------------------------ */

/* csr[11:10] == 0b11 marks a read-only CSR. */
static EMU_ALWAYS_INLINE bool csr_is_readonly(uint32_t csr)
{
    return ((csr >> 10) & 0x3u) == 0x3u;
}

/* csr[9:8] is the lowest privilege level allowed to access it. */
static EMU_ALWAYS_INLINE uint32_t csr_min_priv(uint32_t csr)
{
    return (csr >> 8) & 0x3u;
}

/*
 * Which bits of mcounteren, scounteren and mcountinhibit exist.
 *
 * With Zihpm every counter does, so every bit of the two enables is
 * writable and all but TM of the inhibit. Without it only the three
 * fixed counters do, and the rest read as zero -- which is how a guest
 * asks whether a counter is there.
 */
#if RV_EXT_ZIHPM
#define COUNTEREN_WMASK 0xFFFFFFFFu
#define COUNTINHIBIT_WMASK 0xFFFFFFFDu
#else
#define COUNTEREN_WMASK 0x7u
#define COUNTINHIBIT_WMASK 0x5u
#endif

/*
 * menvcfg and senvcfg as they are stored. CBIE is two bits with three
 * legal values; the fourth is reserved, and writing it selects "cbo.inval
 * is illegal", which is what the reference model does with it and the
 * one reading that cannot grant something by accident.
 */
static uint32_t envcfg_legal(uint32_t val)
{
    val &= ENVCFG_WMASK;
    if ((val & ENVCFG_CBIE) == ENVCFG_CBIE_RSVD) {
        val &= ~ENVCFG_CBIE;
    }
    return val;
}

#if RV_EXT_ZKR
/* What mseccfg holds: USEED where there is a U-mode, SSEED where S. */
#define MSECCFG_WMASK                                                          \
    ((RV_EXT_U ? MSECCFG_USEED : 0u) | (RV_EXT_S ? MSECCFG_SSEED : 0u))

/*
 * Whether the hart's privilege may poll `seed`: M always, S and U as
 * mseccfg says. The read-only forms of the CSR instructions are refused
 * before this, in the interpreter, which alone knows the form -- and the
 * translator declines every CSR instruction but a read of time, so the
 * interpreter is the one path.
 */
static bool seed_allowed(const rv_hart_t *h)
{
    if (h->priv == RV_PRIV_M) {
        return true;
    }
    return (h->mseccfg & ((h->priv == RV_PRIV_S) ? MSECCFG_SSEED
                                                 : MSECCFG_USEED)) != 0u;
}

/*
 * One poll of the platform's source (emu_entropy.h), as OPST and sixteen
 * bits; everything else reads zero. Out of line: no loop polls it hot.
 */
static EMU_NOINLINE uint32_t seed_poll(void)
{
    uint16_t e = 0u;

    switch (emu_entropy16(&e)) {
    case EMU_ENTROPY_OK:
        return SEED_OPST_ES16 | (uint32_t)e;
    case EMU_ENTROPY_WAIT:
        return SEED_OPST_WAIT;
    case EMU_ENTROPY_TESTING:
        return SEED_OPST_BIST;
    default:
        return SEED_OPST_DEAD;
    }
}
#endif

static uint64_t read_time(const rv_hart_t *h)
{
    /*
     * `time` is architecturally the memory-mapped CLINT counter, not hart
     * state. If no timer is wired up, fall back to the cycle counter so
     * guests that busy-wait on time still make progress.
     */
    if (h->mtime != NULL) {
        return *h->mtime;
    }
    return h->mcycle;
}

/*
 * mstatus as software sees it.
 *
 * SD is read-only and summarises the extension state fields: it reads as
 * one exactly when some of them is Dirty. It is not stored, because
 * storing it would mean every write to FS had to remember to maintain it,
 * and the one place that cannot forget is the read itself.
 */
static uint32_t mstatus_read(const rv_hart_t *h)
{
#if RV_EXT_F
    if ((h->mstatus & MSTATUS_FS_MASK) == MSTATUS_FS_MASK) {
        return h->mstatus | MSTATUS_SD;
    }
#endif
#if RV_EXT_ZVE32X
    if ((h->mstatus & MSTATUS_VS_MASK) == MSTATUS_VS_MASK) {
        return h->mstatus | MSTATUS_SD;
    }
#endif
    return h->mstatus & ~MSTATUS_SD;
}

#if RV_EXT_F
/* And fcsr, by each of its three names, while FS is. */
static bool fs_off(const rv_hart_t *h)
{
    return (h->mstatus & MSTATUS_FS_MASK) == 0u;
}
#endif

#if RV_EXT_ZVE32X
/* The vector CSRs, every one of them, are refused while VS is Off. */
static bool vs_off(const rv_hart_t *h)
{
    return (h->mstatus & MSTATUS_VS_MASK) == 0u;
}

static void vs_dirty(rv_hart_t *h)
{
    h->mstatus |= MSTATUS_VS_MASK;
}
#endif

/*
 * May the current privilege read this unprivileged counter shadow?
 *
 * mcounteren gates S-mode, and scounteren gates U-mode *in addition* --
 * a supervisor can withhold from its users what M-mode granted it, but
 * cannot grant what it was not given. M-mode is never gated.
 */
static bool counter_enabled(const rv_hart_t *h, uint32_t csr)
{
    if (h->priv == RV_PRIV_M) {
        return true;
    }
    /*
     * A counter's bit in both registers is its number: cycle, time and
     * instret are 0, 1 and 2, and hpmcounter3-31 follow. The low five
     * bits of the CSR number are that number for the low and the high
     * half alike.
     */
    const uint32_t bit = 1u << (csr & 0x1Fu);

    if ((h->mcounteren & bit) == 0u) {
        return false;
    }
#if RV_EXT_S
    if (h->priv == RV_PRIV_U && (h->scounteren & bit) == 0u) {
        return false;
    }
#endif
    return true;
}

#if RV_EXT_SSTC
/*
 * May stimecmp be reached? M always may. S with STCE set, and with `time`
 * itself, which mcounteren's TM gives; U cannot, by the CSR's number.
 */
static bool stimecmp_allowed(const rv_hart_t *h)
{
    return h->priv == RV_PRIV_M || ((h->menvcfgh & MENVCFGH_STCE) != 0u &&
                                    counter_enabled(h, CSR_TIME));
}

/* Out of line, as the write is: the reads are in the interpreter's loop. */
static EMU_NOINLINE rv_exc_t stimecmp_read(const rv_hart_t *h, uint32_t csr,
                                           uint32_t *out)
{
    if (!stimecmp_allowed(h)) {
        return RV_EXC_ILLEGAL_INSN;
    }
    *out = (uint32_t)((csr == CSR_STIMECMP) ? h->stimecmp : h->stimecmp >> 32);
    return RV_EXC_NONE;
}
#endif

#if RV_EXT_ZIHPM
/* ------------------------------------------------------------------ */
/* Zihpm                                                               */
/* ------------------------------------------------------------------ */

/*
 * If `csr` is counter 3..31 of the bank whose counter zero is `base`,
 * its index into the hart's arrays.
 *
 * mcycle and minstret sit at base + 0 and base + 2 of the same banks,
 * and base + 1 is the hole mtime leaves; none of the three is ours, so
 * the range starts at 3 and the callers reach them by name first.
 */
static EMU_ALWAYS_INLINE bool hpm_index(uint32_t csr, uint32_t base,
                                        uint32_t *idx)
{
    if (csr >= base + RV_HPM_FIRST && csr <= base + 31u) {
        *idx = csr - base - RV_HPM_FIRST;
        return true;
    }
    return false;
}

/*
 * Does this selector name something rv_hpm_note_trap counts? Asked when
 * mhpmevent is written, which is what makes the register WARL: a value
 * that fails this is never stored.
 */
static bool hpm_event_known(uint32_t ev)
{
    const uint32_t kind = ev & ~(RV_HPM_EVENT_CAUSES - 1u);

    return ev == RV_HPM_EVENT_EXCEPTION || ev == RV_HPM_EVENT_INTERRUPT ||
           kind == RV_HPM_EVENT_EXC_CAUSE || kind == RV_HPM_EVENT_IRQ_CAUSE;
}

void rv_hpm_rearm(rv_hart_t *h)
{
    uint32_t armed = 0u;

    for (uint32_t i = 0; i < RV_HPM_COUNT; i++) {
        if (h->mhpmevent[i] != RV_HPM_EVENT_NONE &&
            (h->mcountinhibit & (1u << (i + RV_HPM_FIRST))) == 0u) {
            armed |= 1u << i;
        }
    }
    h->hpm_armed = armed;
}

#if RV_EXT_SSCOFPMF
/* The inhibit bit for counting in `priv`. */
static EMU_ALWAYS_INLINE uint32_t hpm_inhibit_for(uint32_t priv)
{
    return (priv == RV_PRIV_M)   ? MHPMEVENTH_MINH
           : (priv == RV_PRIV_S) ? MHPMEVENTH_SINH
                                 : MHPMEVENTH_UINH;
}
#endif

/*
 * A trap happened in `from_priv`: count it on every counter selecting it.
 *
 * With Sscofpmf, a counter whose inhibit bit names that mode does not
 * count it, and one that wraps to zero sets its OF bit -- raising the
 * overflow interrupt only if OF was clear, which is what lets a handler
 * leave OF set to mean "seen, do not interrupt me again" (Sscofpmf,
 * "OF"). The interrupt is pending from here; whether and where it is
 * taken is mie, mideleg and the enables, as for any other.
 */
void rv_hpm_note_trap(rv_hart_t *h, uint32_t cause, uint32_t from_priv)
{
    const bool irq = (cause & RV_CAUSE_INTERRUPT) != 0u;
    const uint32_t code = cause & ~RV_CAUSE_INTERRUPT;
    const uint32_t any = irq ? RV_HPM_EVENT_INTERRUPT : RV_HPM_EVENT_EXCEPTION;
    /*
     * A cause with no selector of its own matches nothing: NONE is never
     * armed, so comparing against it is the same as not comparing.
     */
    const uint32_t exact =
        (code < RV_HPM_EVENT_CAUSES)
            ? ((irq ? RV_HPM_EVENT_IRQ_CAUSE : RV_HPM_EVENT_EXC_CAUSE) | code)
            : RV_HPM_EVENT_NONE;
    uint32_t armed = h->hpm_armed;
#if RV_EXT_SSCOFPMF
    const uint32_t inh = hpm_inhibit_for(from_priv);
#else
    (void)from_priv;
#endif

    for (uint32_t i = 0; armed != 0u; i++, armed >>= 1) {
        if ((armed & 1u) == 0u ||
            (h->mhpmevent[i] != any && h->mhpmevent[i] != exact)) {
            continue;
        }
#if RV_EXT_SSCOFPMF
        if ((h->mhpmeventh[i] & inh) != 0u) {
            continue;
        }
        if (++h->mhpmcounter[i] == 0u &&
            (h->mhpmeventh[i] & MHPMEVENTH_OF) == 0u) {
            h->mhpmeventh[i] |= MHPMEVENTH_OF;
            rv_hart_set_irq(h, RV_INT_LCOF, true);
        }
#else
        h->mhpmcounter[i]++;
#endif
    }
}

/* The counter CSRs, both halves and both privileges. False if not one. */
static bool hpm_read(const rv_hart_t *h, uint32_t csr, uint32_t *out)
{
    uint32_t i;

    if (hpm_index(csr, CSR_MHPMCOUNTER_BASE, &i) ||
        hpm_index(csr, CSR_HPMCOUNTER_BASE, &i)) {
        *out = (uint32_t)h->mhpmcounter[i];
        return true;
    }
    if (hpm_index(csr, CSR_MHPMCOUNTERH_BASE, &i) ||
        hpm_index(csr, CSR_HPMCOUNTERH_BASE, &i)) {
        *out = (uint32_t)(h->mhpmcounter[i] >> 32);
        return true;
    }
    if (hpm_index(csr, CSR_MHPMEVENT_BASE, &i)) {
        *out = h->mhpmevent[i];
        return true;
    }
#if RV_EXT_SSCOFPMF
    if (hpm_index(csr, CSR_MHPMEVENTH_BASE, &i)) {
        *out = h->mhpmeventh[i];
        return true;
    }
#endif
    return false;
}

#if RV_EXT_SSCOFPMF
/*
 * scountovf: the OF bits, bit n for counter n. From S-mode only the
 * counters mcounteren grants are visible, the rest reading zero; from M,
 * all of them. U-mode cannot reach it -- it is an S-level number.
 */
static uint32_t scountovf_read(const rv_hart_t *h)
{
    uint32_t v = 0u;

    for (uint32_t i = 0; i < RV_HPM_COUNT; i++) {
        if ((h->mhpmeventh[i] & MHPMEVENTH_OF) != 0u) {
            v |= 1u << (i + RV_HPM_FIRST);
        }
    }
    return (h->priv == RV_PRIV_M) ? v : (v & h->mcounteren);
}
#endif
#endif /* RV_EXT_ZIHPM */

/* ------------------------------------------------------------------ */
/* Read                                                                */
/* ------------------------------------------------------------------ */

rv_exc_t rv_csr_read(rv_hart_t *h, uint32_t csr, uint32_t *out)
{
    if (EMU_UNLIKELY(csr_min_priv(csr) > h->priv)) {
        return RV_EXC_ILLEGAL_INSN;
    }

    switch (csr) {
#if RV_EXT_ZVE32X
    case CSR_VSTART:
    case CSR_VXSAT:
    case CSR_VXRM:
    case CSR_VCSR:
    case CSR_VL:
    case CSR_VTYPE:
    case CSR_VLENB:
        if (vs_off(h)) {
            return RV_EXC_ILLEGAL_INSN;
        }
        *out = (csr == CSR_VSTART) ? h->vstart
               : (csr == CSR_VXSAT) ? h->vxsat
               : (csr == CSR_VXRM)  ? h->vxrm
               : (csr == CSR_VCSR)  ? ((h->vxrm << 1) | h->vxsat)
               : (csr == CSR_VL)    ? h->vl
               : (csr == CSR_VTYPE) ? h->vtype
                                    : RV_VLENB;
        break;
#endif
#if RV_EXT_F
    case CSR_FFLAGS:
    case CSR_FRM:
    case CSR_FCSR:
        if (fs_off(h)) {
            return RV_EXC_ILLEGAL_INSN;
        }
        *out = (csr == CSR_FFLAGS) ? h->fcsr & 0x1Fu
               : (csr == CSR_FRM)  ? (h->fcsr >> 5) & 0x7u
                                   : h->fcsr & 0xFFu;
        break;
#endif

    /* --- machine information --- */
    case CSR_MVENDORID:
        *out = RV_MVENDORID;
        break;
    case CSR_MARCHID:
        *out = RV_MARCHID;
        break;
    case CSR_MIMPID:
        *out = RV_MIMPID;
        break;
    case CSR_MHARTID:
        *out = h->hartid;
        break;
    case CSR_MCONFIGPTR:
        *out = 0u;
        break;

#if RV_EXT_ZKR
    /* --- the entropy source (Zkr) --- */
    case CSR_SEED:
        if (!seed_allowed(h)) {
            return RV_EXC_ILLEGAL_INSN;
        }
        *out = seed_poll();
        break;
    case CSR_MSECCFG:
        *out = h->mseccfg;
        break;
    case CSR_MSECCFGH:
        *out = 0u; /* every field belongs to an absent extension */
        break;
#endif

    /* --- trap setup --- */
    case CSR_MSTATUS:
        *out = mstatus_read(h);
        break;
    case CSR_MSTATUSH:
        *out = 0u;
        break;
    case CSR_MISA:
        *out = rv_hart_misa();
        break;
    case CSR_MIE:
        *out = h->mie;
        break;
    case CSR_MTVEC:
        *out = h->mtvec;
        break;
#if RV_EXT_S
    case CSR_MEDELEG:
        *out = h->medeleg;
        break;
    case CSR_MIDELEG:
        *out = h->mideleg;
        break;
#else
    /* Nothing to delegate to, so both read as zero (WARL). */
    case CSR_MEDELEG:
    case CSR_MIDELEG:
        *out = 0u;
        break;
#endif
    case CSR_MCOUNTEREN:
        *out = h->mcounteren;
        break;
    case CSR_MENVCFG:
        *out = h->menvcfg;
        break;
    case CSR_MENVCFGH:
#if RV_EXT_SSTC
        *out = h->menvcfgh;
#else
        *out = 0u; /* entirely fields of extensions this core lacks */
#endif
        break;

#if RV_EXT_S
    /* --- supervisor trap setup --- */
    case CSR_SSTATUS:
        *out = mstatus_read(h) & SSTATUS_RMASK;
        break;
    /*
     * sie and sip show only the delegated interrupts. An interrupt M-mode
     * has kept is not the supervisor's to see, let alone to mask.
     */
    case CSR_SIE:
        *out = h->mie & h->mideleg;
        break;
    case CSR_SIP:
        *out = h->mip & h->mideleg;
        break;
#if RV_EXT_SSTC
    case CSR_STIMECMP:
    case CSR_STIMECMPH:
        return stimecmp_read(h, csr, out);
#endif
    case CSR_STVEC:
        *out = h->stvec;
        break;
    case CSR_SCOUNTEREN:
        *out = h->scounteren;
        break;
#if RV_EXT_SSCOFPMF
    case CSR_SCOUNTOVF:
        *out = scountovf_read(h);
        break;
#endif
    case CSR_SENVCFG:
        *out = h->senvcfg;
        break;

    /* --- supervisor trap handling --- */
    case CSR_SSCRATCH:
        *out = h->sscratch;
        break;
    case CSR_SEPC:
        *out = h->sepc;
        break;
    case CSR_SCAUSE:
        *out = h->scause;
        break;
    case CSR_STVAL:
        *out = h->stval;
        break;

    case CSR_SATP:
#if RV_EXT_SV32
        /*
         * TVM lets M-mode trap a supervisor touching address translation,
         * which is the hook a hypervisor needs. It covers reads as well as
         * writes, and never applies to M-mode itself.
         */
        if (h->priv == RV_PRIV_S && (h->mstatus & MSTATUS_TVM) != 0u) {
            return RV_EXC_ILLEGAL_INSN;
        }
        *out = h->satp;
#else
        /* Bare is the only mode, so satp has no state -- but it must still
         * read rather than trap: software reads it to discover what
         * translation exists, and an illegal instruction is not an answer
         * to that question. */
        *out = 0u;
#endif
        break;
#endif

    /* --- trap handling --- */
    case CSR_MSCRATCH:
        *out = h->mscratch;
        break;
    case CSR_MEPC:
        *out = h->mepc;
        break;
    case CSR_MCAUSE:
        *out = h->mcause;
        break;
    case CSR_MTVAL:
        *out = h->mtval;
        break;
    case CSR_MIP:
        *out = h->mip;
        break;

#if RV_EXT_SDTRIG
    /* --- debug triggers --- */
    case CSR_TSELECT:
        *out = h->tselect;
        break;
    case CSR_TDATA1:
        *out = (h->tselect < RV_TRIG_COUNT) ? h->tdata1[h->tselect] : 0u;
        break;
    case CSR_TDATA2:
        *out = (h->tselect < RV_TRIG_COUNT) ? h->tdata2[h->tselect] : 0u;
        break;
    case CSR_TDATA3:
        *out = 0u;
        break;
    case CSR_TINFO:
        /* Bit n set means trigger type n is supported; only mcontrol. */
        *out = 1u << 2;
        break;
#endif

#if RV_EXT_PMP
    /* --- physical memory protection --- */
    case CSR_PMPCFG0:
    case CSR_PMPCFG0 + 1:
    case CSR_PMPCFG0 + 2:
    case CSR_PMPCFG0 + 3:
        *out = h->pmpcfg[csr - CSR_PMPCFG0];
        break;
#endif

    /*
     * Everything that is a *range* of CSR numbers, and then the answer
     * for a CSR that does not exist.
     *
     * **This arm used to be inside `#if RV_EXT_PMP`**, because the PMP
     * address registers were the only range. So a build without PMP had
     * no default at all: a read of a CSR that does not exist fell out of
     * the switch and returned success, with `*out` whatever the caller's
     * stack held. The default build has PMP, which is why nothing saw it.
     */
    default:
#if RV_EXT_PMP
        if (csr >= CSR_PMPADDR0 && csr < CSR_PMPADDR0 + RV_PMP_ENTRIES) {
            *out = h->pmpaddr[csr - CSR_PMPADDR0];
            break;
        }
#endif
#if RV_EXT_ZIHPM
        /*
         * hpmcounter3-31 are the shadows a lower privilege reads, and
         * they are gated exactly as cycle and instret are; the machine
         * numbers have their privilege from csr_min_priv already.
         */
        if ((csr & 0xF00u) == 0xC00u && !counter_enabled(h, csr)) {
            return RV_EXC_ILLEGAL_INSN;
        }
        if (hpm_read(h, csr, out)) {
            break;
        }
#endif
        return RV_EXC_ILLEGAL_INSN;

        /* --- counters --- */
#if RV_EXT_ZICNTR
    /*
     * The unprivileged shadows are readable only where mcounteren (for
     * S-mode) and then scounteren (for U-mode) allow it. The machine
     * numbers above have their own privilege from csr_min_priv and are not
     * affected; this is only about cycle/time/instret.
     */
    case CSR_CYCLE:
    case CSR_CYCLEH:
    case CSR_TIME:
    case CSR_TIMEH:
    case CSR_INSTRET:
    case CSR_INSTRETH:
        if (!counter_enabled(h, csr)) {
            return RV_EXC_ILLEGAL_INSN;
        }
        switch (csr) {
        case CSR_CYCLE:
            *out = (uint32_t)h->mcycle;
            break;
        case CSR_CYCLEH:
            *out = (uint32_t)(h->mcycle >> 32);
            break;
        case CSR_INSTRET:
            *out = (uint32_t)h->minstret;
            break;
        case CSR_INSTRETH:
            *out = (uint32_t)(h->minstret >> 32);
            break;
        case CSR_TIME:
            *out = (uint32_t)read_time(h);
            break;
        default:
            *out = (uint32_t)(read_time(h) >> 32);
            break;
        }
        break;

    case CSR_MCYCLE:
        *out = (uint32_t)h->mcycle;
        break;
    case CSR_MCYCLEH:
        *out = (uint32_t)(h->mcycle >> 32);
        break;
    case CSR_MINSTRET:
        *out = (uint32_t)h->minstret;
        break;
    case CSR_MINSTRETH:
        *out = (uint32_t)(h->minstret >> 32);
        break;
    case CSR_MCOUNTINHIBIT:
        *out = h->mcountinhibit;
        break;
#endif
    }

    return RV_EXC_NONE;
}

/* ------------------------------------------------------------------ */
/* Write                                                               */
/* ------------------------------------------------------------------ */

/*
 * Out of line: the interpreter's CSR instruction is its only caller, and
 * LTO inlined all of it there -- about 500 instructions of interp_run in
 * the F746's ITCM, for an instruction the loop rarely meets, and which
 * grew with every CSR given a rule (Sdtrig's actions took the default
 * firmware past ITCM, 01d9402).
 */
EMU_NOINLINE rv_exc_t rv_csr_write(rv_hart_t *h, uint32_t csr, uint32_t val)
{
    if (EMU_UNLIKELY(csr_min_priv(csr) > h->priv || csr_is_readonly(csr))) {
        return RV_EXC_ILLEGAL_INSN;
    }

    switch (csr) {
#if RV_EXT_ZVE32X
    case CSR_VSTART:
    case CSR_VXSAT:
    case CSR_VXRM:
    case CSR_VCSR:
        if (vs_off(h)) {
            return RV_EXC_ILLEGAL_INSN;
        }
        if (csr == CSR_VSTART) {
            /* As many bits as the largest element index needs: VLMAX at
             * LMUL 8 and SEW 8, 128 at VLEN 128 -- seven bits, as Spike
             * keeps them. */
            h->vstart = val & ((RV_VLEN * 8u / 8u) - 1u);
        } else if (csr == CSR_VXSAT) {
            h->vxsat = val & 1u;
        } else if (csr == CSR_VXRM) {
            h->vxrm = val & 3u;
        } else {
            h->vxsat = val & 1u;
            h->vxrm = (val >> 1) & 3u;
        }
        vs_dirty(h);
        break;
#endif
#if RV_EXT_F
    case CSR_FFLAGS:
    case CSR_FRM:
    case CSR_FCSR:
        if (fs_off(h)) {
            return RV_EXC_ILLEGAL_INSN;
        }
        h->fcsr = (csr == CSR_FFLAGS) ? (h->fcsr & ~0x1Fu) | (val & 0x1Fu)
                  : (csr == CSR_FRM)
                      ? (h->fcsr & 0x1Fu) | ((val & 0x7u) << 5)
                      : val & 0xFFu;
        /* Whatever the value: Dirty, as Sail and Spike have it (warl.S). */
        h->mstatus |= MSTATUS_FS_MASK;
        break;
#endif

    case CSR_MSTATUS:
        /* WARL: keep the bits we implement, ignore the rest. MPP holds a
         * mode there is, and 2 is none: it reads back as U, which is what
         * Sail and Spike make of it (probes/warl.S). */
#if RV_EXT_U
        if ((val & MSTATUS_MPP_MASK) == (2u << MSTATUS_MPP_SHIFT)) {
            val &= ~MSTATUS_MPP_MASK;
        }
#endif
        h->mstatus = (h->mstatus & ~MSTATUS_WMASK) | (val & MSTATUS_WMASK);
#if RV_LAZY_IRQ_CHECK
        h->irq_dirty = true; /* MIE may have been set */
#endif
#if RV_EXT_U && RV_EXT_PMP
        /*
         * MPRV and MPP together decide the privilege a load or store is
         * checked at, so writing mstatus can arm PMP without touching a
         * single pmpcfg. Missing this leaves the access path skipping the
         * check that MPRV just made necessary.
         */
        rv_pmp_refresh(h);
#endif
#if RV_EXT_SV32
        /* MPRV and MPP decide the privilege data accesses translate at, so
         * writing mstatus can start or stop translation on its own. */
        rv_mmu_refresh(h);
#endif
        break;

    case CSR_MSTATUSH:
        break; /* all implemented fields are read-only zero */

#if RV_EXT_S
    case CSR_SSTATUS:
        /*
         * A view, not a register: only the S-visible bits move, and the
         * machine bits sharing the word are left exactly as they were.
         * Writing mstatus wholesale here would let a supervisor clear MIE.
         */
        h->mstatus = (h->mstatus & ~SSTATUS_WMASK) | (val & SSTATUS_WMASK);
#if RV_LAZY_IRQ_CHECK
        h->irq_dirty = true; /* SIE may have been set */
#endif
        break;

    case CSR_SIE:
        /* Only the delegated bits, and only those, are the supervisor's. */
        h->mie = (h->mie & ~h->mideleg) | (val & h->mideleg & MIE_WMASK);
#if RV_LAZY_IRQ_CHECK
        h->irq_dirty = true;
#endif
        break;

    case CSR_SIP:
        /*
         * Of the delegated interrupts a supervisor may only write its own
         * software one and, with Sscofpmf, the overflow one, which it
         * clears; the timer and external bits belong to whatever raises
         * them.
         */
        rv_hart_mip_write(h, h->mideleg & SIP_WMASK, val);
#if RV_LAZY_IRQ_CHECK
        h->irq_dirty = true;
#endif
        break;

    case CSR_STVEC:
        /* Same WARL rule as mtvec: a reserved mode keeps the one there was,
         * and the base is written all the same. */
        if ((val & MTVEC_MODE_MASK) > MTVEC_MODE_VECTORED) {
            val = (val & ~MTVEC_MODE_MASK) | (h->stvec & MTVEC_MODE_MASK);
        }
        h->stvec = val;
        break;

    case CSR_SCOUNTEREN:
        h->scounteren = val & COUNTEREN_WMASK;
        break;
    case CSR_SENVCFG:
        h->senvcfg = envcfg_legal(val);
        break;
#if RV_EXT_SSTC
    case CSR_STIMECMP:
    case CSR_STIMECMPH:
        if (!stimecmp_allowed(h)) {
            return RV_EXC_ILLEGAL_INSN;
        }
        h->stimecmp = (csr == CSR_STIMECMP)
                          ? (h->stimecmp & 0xFFFFFFFF00000000ull) | val
                          : (h->stimecmp & 0xFFFFFFFFull) | ((uint64_t)val << 32);
        rv_hart_stimer(h);
        break;
#endif
    case CSR_SSCRATCH:
        h->sscratch = val;
        break;
    case CSR_SEPC:
        h->sepc = val & ~1u;
        break;
    case CSR_SCAUSE:
        h->scause = val;
        break;
    case CSR_STVAL:
        h->stval = val;
        break;

    case CSR_SATP:
#if RV_EXT_SV32
        if (h->priv == RV_PRIV_S && (h->mstatus & MSTATUS_TVM) != 0u) {
            return RV_EXC_ILLEGAL_INSN;
        }
        /*
         * MODE is WARL over {Bare, Sv32}; on RV32 those are the only two
         * encodings, so every value is legal and none has to be rejected.
         * Changing the root table or the ASID invalidates everything
         * cached -- the conservative reading of the spec's "no ordering
         * guarantee without SFENCE.VMA", and cheaper than being clever
         * about it.
         */
        h->satp = val & (SATP_MODE_SV32 | SATP_ASID_MASK | SATP_PPN_MASK);
        /*
         * The TLB only. satp is part of a translated block's identity,
         * so blocks from the old address space stay valid and simply
         * stop matching -- see rv_mmu_flush_tlb.
         */
        rv_mmu_flush_tlb(h);
        rv_mmu_refresh(h);
#endif
        break;

    case CSR_MEDELEG:
        h->medeleg = val & MEDELEG_WMASK;
        break;

    case CSR_MIDELEG:
        h->mideleg = val & MIDELEG_WMASK;
#if RV_LAZY_IRQ_CHECK
        /* Moving an interrupt between M and S changes who may take it. */
        h->irq_dirty = true;
#endif
        break;
#endif /* RV_EXT_S */

    case CSR_MCOUNTEREN:
        h->mcounteren = val & COUNTEREN_WMASK;
        break;

    case CSR_MENVCFG:
        h->menvcfg = envcfg_legal(val);
        break;
    case CSR_MENVCFGH:
#if RV_EXT_SSTC
        h->menvcfgh = val & MENVCFGH_STCE;
        rv_hart_stimer(h);
#endif
        break; /* the other fields belong to absent extensions */

#if RV_EXT_ZKR
    case CSR_SEED:
        /* The value is ignored -- but only where a read is allowed. */
        if (!seed_allowed(h)) {
            return RV_EXC_ILLEGAL_INSN;
        }
        break;
    case CSR_MSECCFG:
        h->mseccfg = val & MSECCFG_WMASK;
        break;
    case CSR_MSECCFGH:
        break;
#endif

    case CSR_MISA:
        break; /* the extension set is fixed at build time */

    case CSR_MIE:
        h->mie = val & MIE_WMASK;
#if RV_LAZY_IRQ_CHECK
        h->irq_dirty = true;
#endif
        break;

    case CSR_MTVEC:
        /*
         * Modes other than direct (0) and vectored (1) are reserved; WARL
         * lets us keep the previous mode rather than adopt a bad one.
         */
        if ((val & MTVEC_MODE_MASK) > MTVEC_MODE_VECTORED) {
            val = (val & ~MTVEC_MODE_MASK) | (h->mtvec & MTVEC_MODE_MASK);
        }
        h->mtvec = val;
        break;

#if !RV_EXT_S
    case CSR_MEDELEG:
    case CSR_MIDELEG:
        break; /* nothing to delegate to; hardwired zero */
#endif

    case CSR_MSCRATCH:
        h->mscratch = val;
        break;

    case CSR_MEPC:
        /*
         * mepc always holds a legal instruction address. With C the low bit
         * is masked; without it, the low two bits are.
         */
#if RV_EXT_C
        h->mepc = val & ~1u;
#else
        h->mepc = val & ~3u;
#endif
        break;

    case CSR_MCAUSE:
        h->mcause = val;
        break;

    case CSR_MTVAL:
        h->mtval = val;
        break;

    case CSR_MIP:
        /*
         * M's own bits are driven by devices (CLINT, external controller),
         * so software writes are dropped; the supervisor's are M's to
         * post, but STIP, while it is a compare's.
         */
#if RV_EXT_SSTC
        if ((h->menvcfgh & MENVCFGH_STCE) != 0u) {
            rv_hart_mip_write(h, MIP_WMASK & ~MIP_STIP, val);
            break;
        }
#endif
        rv_hart_mip_write(h, MIP_WMASK, val);
        break;

#if RV_EXT_SDTRIG
    case CSR_TSELECT:
        /* WARL: an out-of-range index leaves the previous selection. */
        if (val < RV_TRIG_COUNT) {
            h->tselect = val;
        }
        break;
    case CSR_TDATA1:
        rv_trig_write_tdata1(h, val);
        break;
    case CSR_TDATA2:
        if (h->tselect < RV_TRIG_COUNT) {
            h->tdata2[h->tselect] = val;
        }
        break;
    case CSR_TDATA3:
    case CSR_TINFO: /* "writing this read/write CSR has no effect" */
        break;
#endif

#if RV_EXT_PMP
    case CSR_PMPCFG0:
    case CSR_PMPCFG0 + 1:
    case CSR_PMPCFG0 + 2:
    case CSR_PMPCFG0 + 3: {
        /*
         * A locked entry is locked until reset: neither its cfg byte nor
         * its address register may be changed, which is what makes PMP
         * usable to constrain M-mode itself.
         */
        const uint32_t idx = csr - CSR_PMPCFG0;
        uint32_t cur = h->pmpcfg[idx];
        for (uint32_t b = 0; b < 4u; b++) {
            const uint32_t sh = b * 8u;
            if ((cur >> sh) & 0x80u) {
                continue; /* locked byte */
            }
            /* A == 2 (NA4) is reserved when the grain exceeds 4 bytes;
             * this implementation supports it, so nothing is masked out
             * beyond the bits that have no meaning. */
            uint32_t nb = (val >> sh) & 0x9Fu;

            /* Writable and not readable is reserved, and what a reserved
             * value becomes is the hart's to say: no permission at all, as
             * tests/arch-test's sail.json has it. */
            if ((nb & 3u) == 2u) {
                nb &= ~7u;
            }
            cur = (cur & ~(0xFFu << sh)) | (nb << sh);
        }
        h->pmpcfg[idx] = cur;
        h->pmp_gen++; /* translated blocks baked this in */
        RV_CODE_MOVED();
#if RV_HAVE_DTLB
        rv_dtlb_flush(h); /* and so did the data TLB */
#endif
        rv_pmp_refresh(h);
        break;
    }
#endif

#if RV_EXT_ZICNTR
    case CSR_MCYCLE:
        h->mcycle = (h->mcycle & 0xFFFFFFFF00000000ull) | val;
        break;
    case CSR_MCYCLEH:
        h->mcycle = (h->mcycle & 0xFFFFFFFFull) | ((uint64_t)val << 32);
        break;
    case CSR_MINSTRET:
        h->minstret = (h->minstret & 0xFFFFFFFF00000000ull) | val;
        break;
    case CSR_MINSTRETH:
        h->minstret = (h->minstret & 0xFFFFFFFFull) | ((uint64_t)val << 32);
        break;
    case CSR_MCOUNTINHIBIT:
        /*
         * CY (bit 0), IR (bit 2) and one bit per HPM counter. TM (bit 1)
         * is hardwired zero: `time` is the platform's and is not this
         * register's to stop.
         */
        val &= COUNTINHIBIT_WMASK;
        /*
         * A write takes effect once the instruction that makes it is over,
         * so that one counts as those before it did. The loop counts it by
         * what is written here: put right by the one it will be out.
         */
        if (((h->mcountinhibit ^ val) & 1u) != 0u) {
            h->mcycle += ((val & 1u) != 0u) ? 1u : ~0ull;
        }
        if (((h->mcountinhibit ^ val) & 4u) != 0u) {
            h->minstret += ((val & 4u) != 0u) ? 1u : ~0ull;
        }
        h->mcountinhibit = val;
#if RV_EXT_ZIHPM
        rv_hpm_rearm(h);
#endif
        break;
#endif

    default:
#if RV_EXT_ZIHPM
    {
        uint32_t i;

        if (hpm_index(csr, CSR_MHPMCOUNTER_BASE, &i)) {
            h->mhpmcounter[i] =
                (h->mhpmcounter[i] & 0xFFFFFFFF00000000ull) | val;
            break;
        }
        if (hpm_index(csr, CSR_MHPMCOUNTERH_BASE, &i)) {
            h->mhpmcounter[i] =
                (h->mhpmcounter[i] & 0xFFFFFFFFull) | ((uint64_t)val << 32);
            break;
        }
        if (hpm_index(csr, CSR_MHPMEVENT_BASE, &i)) {
            h->mhpmevent[i] = hpm_event_known(val) ? val : RV_HPM_EVENT_NONE;
            rv_hpm_rearm(h);
            break;
        }
#if RV_EXT_SSCOFPMF
        if (hpm_index(csr, CSR_MHPMEVENTH_BASE, &i)) {
            /*
             * OF as written: software clears it to re-arm the interrupt,
             * and may set it. Neither moves mip -- LCOFIP is cleared by
             * writing mip or sip, as the extension says.
             */
            h->mhpmeventh[i] = val & MHPMEVENTH_WMASK;
            break;
        }
#endif
    }
#endif
#if RV_EXT_PMP
        if (csr >= CSR_PMPADDR0 && csr < CSR_PMPADDR0 + RV_PMP_ENTRIES) {
            const uint32_t i = csr - CSR_PMPADDR0;
            /*
             * An address register is read-only while its own entry is
             * locked, and also while the *next* entry is a locked TOR --
             * that entry uses this register as its lower bound, so allowing
             * a write here would let software move a locked range.
             */
            const uint32_t own = (h->pmpcfg[i / 4u] >> ((i % 4u) * 8u)) & 0xFFu;
            if ((own & 0x80u) != 0u) {
                break;
            }
            if (i + 1u < RV_PMP_ENTRIES) {
                const uint32_t j = i + 1u;
                const uint32_t nxt =
                    (h->pmpcfg[j / 4u] >> ((j % 4u) * 8u)) & 0xFFu;
                if ((nxt & 0x80u) != 0u && ((nxt & 0x18u) >> 3) == 1u) {
                    break;
                }
            }
            h->pmpaddr[i] = val & RV_PMPADDR_MASK;
            h->pmp_gen++; /* translated blocks baked this in */
        RV_CODE_MOVED();
#if RV_HAVE_DTLB
            rv_dtlb_flush(h); /* and so did the data TLB */
#endif
            break;
        }
#endif
        return RV_EXC_ILLEGAL_INSN;
    }

    return RV_EXC_NONE;
}

/* ------------------------------------------------------------------ */

bool rv_csr_exists(uint32_t csr)
{
    /* The name table below lists exactly the implemented CSRs. */
    return rv_csr_name(csr) != NULL;
}

const char *rv_csr_name(uint32_t csr)
{
    switch (csr) {
#if RV_EXT_ZVE32X
    case CSR_VSTART:
        return "vstart";
    case CSR_VXSAT:
        return "vxsat";
    case CSR_VXRM:
        return "vxrm";
    case CSR_VCSR:
        return "vcsr";
    case CSR_VL:
        return "vl";
    case CSR_VTYPE:
        return "vtype";
    case CSR_VLENB:
        return "vlenb";
#endif
#if RV_EXT_F
    case CSR_FFLAGS:
        return "fflags";
    case CSR_FRM:
        return "frm";
    case CSR_FCSR:
        return "fcsr";
#endif
    case CSR_CYCLE:
        return "cycle";
    case CSR_TIME:
        return "time";
    case CSR_INSTRET:
        return "instret";
    case CSR_CYCLEH:
        return "cycleh";
    case CSR_TIMEH:
        return "timeh";
    case CSR_INSTRETH:
        return "instreth";
    case CSR_MVENDORID:
        return "mvendorid";
    case CSR_MARCHID:
        return "marchid";
    case CSR_MIMPID:
        return "mimpid";
    case CSR_MHARTID:
        return "mhartid";
    case CSR_MCONFIGPTR:
        return "mconfigptr";
    case CSR_MSTATUS:
        return "mstatus";
    case CSR_MISA:
        return "misa";
    case CSR_MEDELEG:
        return "medeleg";
    case CSR_MIDELEG:
        return "mideleg";
    case CSR_MIE:
        return "mie";
    case CSR_MTVEC:
        return "mtvec";
    case CSR_MCOUNTEREN:
        return "mcounteren";
    case CSR_MENVCFG:
        return "menvcfg";
    case CSR_MENVCFGH:
        return "menvcfgh";
#if RV_EXT_ZKR
    case CSR_SEED:
        return "seed";
    case CSR_MSECCFG:
        return "mseccfg";
    case CSR_MSECCFGH:
        return "mseccfgh";
#endif
#if RV_EXT_S
    case CSR_SSTATUS:
        return "sstatus";
    case CSR_SIE:
        return "sie";
    case CSR_STVEC:
        return "stvec";
    case CSR_SCOUNTEREN:
        return "scounteren";
#if RV_EXT_SSCOFPMF
    case CSR_SCOUNTOVF:
        return "scountovf";
#endif
    case CSR_SENVCFG:
        return "senvcfg";
#if RV_EXT_SSTC
    case CSR_STIMECMP:
        return "stimecmp";
    case CSR_STIMECMPH:
        return "stimecmph";
#endif
    case CSR_SSCRATCH:
        return "sscratch";
    case CSR_SEPC:
        return "sepc";
    case CSR_SCAUSE:
        return "scause";
    case CSR_STVAL:
        return "stval";
    case CSR_SIP:
        return "sip";
    case CSR_SATP:
        return "satp";
#endif
    case CSR_MSTATUSH:
        return "mstatush";
    case CSR_MSCRATCH:
        return "mscratch";
    case CSR_MEPC:
        return "mepc";
    case CSR_MCAUSE:
        return "mcause";
    case CSR_MTVAL:
        return "mtval";
    case CSR_MIP:
        return "mip";
    case CSR_MCYCLE:
        return "mcycle";
    case CSR_MINSTRET:
        return "minstret";
    case CSR_MCYCLEH:
        return "mcycleh";
    case CSR_MINSTRETH:
        return "minstreth";
    case CSR_MCOUNTINHIBIT:
        return "mcountinhibit";
#if RV_EXT_SDTRIG
    case CSR_TSELECT:
        return "tselect";
    case CSR_TDATA1:
        return "tdata1";
    case CSR_TDATA2:
        return "tdata2";
    case CSR_TDATA3:
        return "tdata3";
    case CSR_TINFO:
        return "tinfo";
#endif
#if RV_EXT_PMP
    case CSR_PMPCFG0:
    case CSR_PMPCFG0 + 1:
    case CSR_PMPCFG0 + 2:
    case CSR_PMPCFG0 + 3:
        return "pmpcfg";
#endif
    default:
#if RV_EXT_PMP
        if (csr >= CSR_PMPADDR0 && csr < CSR_PMPADDR0 + RV_PMP_ENTRIES) {
            return "pmpaddr";
        }
#endif
#if RV_EXT_ZIHPM
        /* Unnumbered, as pmpaddr is: the caller has the number. */
        if (csr >= CSR_MHPMCOUNTER_BASE + RV_HPM_FIRST &&
            csr <= CSR_MHPMCOUNTER_BASE + 31u) {
            return "mhpmcounter";
        }
        if (csr >= CSR_MHPMCOUNTERH_BASE + RV_HPM_FIRST &&
            csr <= CSR_MHPMCOUNTERH_BASE + 31u) {
            return "mhpmcounterh";
        }
        if (csr >= CSR_MHPMEVENT_BASE + RV_HPM_FIRST &&
            csr <= CSR_MHPMEVENT_BASE + 31u) {
            return "mhpmevent";
        }
        if (csr >= CSR_HPMCOUNTER_BASE + RV_HPM_FIRST &&
            csr <= CSR_HPMCOUNTER_BASE + 31u) {
            return "hpmcounter";
        }
        if (csr >= CSR_HPMCOUNTERH_BASE + RV_HPM_FIRST &&
            csr <= CSR_HPMCOUNTERH_BASE + 31u) {
            return "hpmcounterh";
        }
#endif
#if RV_EXT_SSCOFPMF
        if (csr >= CSR_MHPMEVENTH_BASE + RV_HPM_FIRST &&
            csr <= CSR_MHPMEVENTH_BASE + 31u) {
            return "mhpmeventh";
        }
#endif
        return NULL;
    }
}

#endif /* RV_EXT_ZICSR */
