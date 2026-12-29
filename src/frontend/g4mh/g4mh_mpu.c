/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_mpu.c - the RH850 G4MH memory protection unit.
 *
 * Spec references are in g4mh_mpu.h. This file is the check and the
 * register window; the two call sites -- the fetch in g4mh_interp.c and
 * g4mh_load/g4mh_store in g4mh_cpu.c -- are guarded by `mpu_active` and
 * do not appear here.
 */

#include "g4mh/g4mh_mpu.h"
#include "g4mh/g4mh_cpu.h"

#include <string.h>

#if G4MH_EXT_MPU

void g4mh_mpu_reset(g4mh_mpu_t *m)
{
    /*
     * MPM resets to zero, so protection is off and MPAT.E is clear on
     * every entry. The addresses are architecturally *undefined* after
     * reset rather than zero, but an emulator has to pick something and
     * zero is the choice that cannot be mistaken for a configured area:
     * with E clear the entry is not consulted at all.
     */
    memset(m, 0, sizeof(*m));
}

bool g4mh_mpu_is_active(const g4mh_mpu_t *m)
{
    return (m->mpm & (G4MH_MPM_MPE | G4MH_MPM_GMPE)) != 0u;
}

static unsigned host_first(const g4mh_mpu_t *m)
{
    return m->hbe < G4MH_MPU_ENTRIES ? m->hbe : G4MH_MPU_ENTRIES;
}

void g4mh_mpu_set_vm(g4mh_mpu_t *m, unsigned vm)
{
    m->vm = (uint8_t)vm;
    m->first = (uint8_t)(vm == G4MH_VM_HOST ? host_first(m) : 0u);
}

/*
 * Does `spid` appear in one of the eight MPIDn slots, and is the
 * matching permission bit set for it?
 *
 * The SPID group is a second, independent gate: an area can permit
 * supervisor writes through MPAT.SW and still refuse this master because
 * its SPID is not among the eight, unless the group is bypassed by
 * RG/WG. Treating the two groups as alternatives -- permitting on either
 * -- would open every area to every master the moment SW was set.
 */
static bool spid_permits(const g4mh_mpu_t *m, uint32_t at, bool write,
                         uint32_t spid)
{
    if ((at & (write ? G4MH_MPAT_WG : G4MH_MPAT_RG)) != 0u) {
        return true; /* any SPID */
    }

    const unsigned sh = write ? G4MH_MPAT_WMPID_SHIFT : G4MH_MPAT_RMPID_SHIFT;
    const uint32_t perm = (at >> sh) & 0xFFu;

    for (unsigned i = 0; i < 8u; i++) {
        if ((perm & (1u << i)) != 0u &&
            (m->mpid[i] & G4MH_MPID_SPID_MASK) == spid) {
            return true;
        }
    }
    return false;
}

/* Whether one of the entries from `from` up to `to` permits it. */
static bool entries_permit(const g4mh_mpu_t *m, unsigned from, unsigned to,
                           uint32_t addr, uint32_t size, g4mh_mpu_acc_t acc,
                           bool user_mode, uint32_t spid)
{
    /*
     * The whole span must be inside one enabled area. MPUA is the
     * *maximum* address and is inclusive -- "the specified maximum
     * address is included in the range of area matching", and its low
     * two bits are treated as 1 -- so the last byte is mpua | 3.
     *
     * An access straddling the top of an area is a violation even
     * though its first byte is inside, which is why `last` is compared
     * rather than `addr` alone.
     *
     * And one that wraps past 0xFFFFFFFF is refused whatever the areas
     * say -- LD.DW at 0xFFFFFFFC raises MDP under an area covering all
     * of memory (table 3.114). Only the doubleword can: the narrower
     * sizes are aligned, and a fetch is asked a halfword at a time.
     */
    const uint32_t last = addr + size - 1u;

    if (last < addr) {
        return false;
    }

    for (unsigned i = from; i < to; i++) {
        const uint32_t at = m->mpat[i];

        if ((at & G4MH_MPAT_E) == 0u) {
            continue;
        }

        const uint32_t lo = m->mpla[i] & ~3u;
        const uint32_t hi = m->mpua[i] | 3u;

        if (addr < lo || last > hi) {
            continue;
        }

        /*
         * The mode group. RMPIDn covers execution and reading together,
         * so the SPID group is asked about a "read" for both -- but the
         * mode group keeps them apart, and an area that is readable and
         * not executable must refuse a fetch.
         */
        uint32_t need;
        switch (acc) {
        case G4MH_MPU_FETCH:
            need = user_mode ? G4MH_MPAT_UX : G4MH_MPAT_SX;
            break;
        case G4MH_MPU_WRITE:
            need = user_mode ? G4MH_MPAT_UW : G4MH_MPAT_SW;
            break;
        case G4MH_MPU_READ:
        default:
            need = user_mode ? G4MH_MPAT_UR : G4MH_MPAT_SR;
            break;
        }

        if ((at & need) != 0u &&
            spid_permits(m, at, acc == G4MH_MPU_WRITE, spid)) {
            return true;
        }
        /*
         * A matching area that refuses is *not* the end of the search:
         * areas may overlap, and the architecture permits an access
         * allowed by any one of them. Stopping at the first match would
         * make the entry order significant, which it is not.
         */
    }

    /*
     * Matching nothing denies. That is the opposite of the RISC-V PMP's
     * M-mode rule and is worth stating, because this project has been
     * bitten by carrying that assumption across: there is no background
     * region here, so a guest that enables MPM.MPE with no entry
     * covering its own code stops immediately.
     */
    return false;
}

/*
 * R01UH0865EJ0140 figure 5.3: a guest's access is asked of the guests'
 * entries, as MPM.MPE and SVP say, and then of the host's, if MPM.GMPE
 * -- "whether memory protection is enabled or disabled is specified, not
 * by the MPM.MPE but by the MPM.GMPE", and SVP does not reach them: a
 * guest's supervisor is held to the host's entries as its user is.
 */
EMU_NOINLINE g4mh_mpu_by_t g4mh_mpu_refuser(const g4mh_mpu_t *m, uint32_t addr,
                                            uint32_t size, g4mh_mpu_acc_t acc,
                                            bool user_mode, uint32_t spid)
{
    const bool own = (m->mpm & G4MH_MPM_MPE) != 0u &&
                     (user_mode || (m->mpm & G4MH_MPM_SVP) != 0u);
    const unsigned host = host_first(m);

    if (m->vm != G4MH_VM_GUEST) {
        return (own && !entries_permit(m, m->first, G4MH_MPU_ENTRIES, addr,
                                       size, acc, user_mode, spid))
                   ? (m->vm == G4MH_VM_HOST ? G4MH_MPU_BY_HOST
                                            : G4MH_MPU_BY_OWN)
                   : G4MH_MPU_BY_NONE;
    }
    if (own &&
        !entries_permit(m, 0u, host, addr, size, acc, user_mode, spid)) {
        return G4MH_MPU_BY_OWN;
    }
    if ((m->mpm & G4MH_MPM_GMPE) != 0u &&
        !entries_permit(m, host, G4MH_MPU_ENTRIES, addr, size, acc, user_mode,
                        spid)) {
        return G4MH_MPU_BY_HOST;
    }
    return G4MH_MPU_BY_NONE;
}

bool g4mh_mpu_permits(const g4mh_mpu_t *m, uint32_t addr, uint32_t size,
                      g4mh_mpu_acc_t acc, bool user_mode, uint32_t spid)
{
    if (EMU_UNLIKELY(m->vm == G4MH_VM_GUEST)) {
        return g4mh_mpu_refuser(m, addr, size, acc, user_mode, spid) ==
               G4MH_MPU_BY_NONE;
    }

    /*
     * "Enable all accesses in SV mode" when MPM.SVP is clear -- and that
     * is *all* accesses, fetch included, not merely the data ones. A
     * supervisor-mode guest that never sets SVP therefore runs
     * unprotected however its entries are configured, which is the
     * reset arrangement and the reason a guest must set SVP before the
     * MPU means anything to its own code.
     */
    if (!user_mode && (m->mpm & G4MH_MPM_SVP) == 0u) {
        return true;
    }
    return entries_permit(m, m->first, G4MH_MPU_ENTRIES, addr, size, acc,
                          user_mode, spid);
}

/* ------------------------------------------------------------------ */
/* The setting-check function                                          */
/* ------------------------------------------------------------------ */

/*
 * What MCR holds after a write to MCC: R01UH0923EJ0130 3.2.5.1(6), the
 * registers in 3.2.3 (tables 3.67-3.71) and the results in table 3.116.
 *
 * The span is MCA to MCA + MCS - 1, modulo 2^32 (MCS 0 is 2^32 bytes).
 * Each bit is "the same memory protection judgement" an access gets --
 * the span inside one enabled area, the mode bit, the SPID gate with MCI
 * as the SPID, any area permitting -- for both modes at once, whatever
 * PSW.UM is. With MPM.MPE clear everything is permitted; with SVP clear
 * the three supervisor bits are, OV or not.
 *
 * OV is "an area setting error": a span that "crosses 0000 0000H or
 * 7FFF FFFFH". Read here as passing from 0xFFFFFFFF to 0 or from
 * 0x7FFFFFFF to 0x80000000 -- the sense 3.2.5.1(3)(e) gives "spans over
 * address 0000 0000H". MCR's own table says "includes" the address
 * instead, which would make every span starting at 0 an error; the
 * manual is the only authority here and this is a reading of it.
 */
static uint32_t check_entries(const g4mh_mpu_t *m, unsigned from, unsigned to,
                              uint32_t lo, uint32_t hi)
{
    uint32_t r = 0u;

    for (unsigned i = from; i < to; i++) {
        const uint32_t at = m->mpat[i];

        if ((at & G4MH_MPAT_E) == 0u || lo < (m->mpla[i] & ~3u) ||
            hi > (m->mpua[i] | 3u)) {
            continue;
        }
        if (spid_permits(m, at, false, m->mci)) {
            r |= ((at & G4MH_MPAT_SX) ? G4MH_MCR_SXE : 0u) |
                 ((at & G4MH_MPAT_SR) ? G4MH_MCR_SRE : 0u) |
                 ((at & G4MH_MPAT_UX) ? G4MH_MCR_UXE : 0u) |
                 ((at & G4MH_MPAT_UR) ? G4MH_MCR_URE : 0u);
        }
        if (spid_permits(m, at, true, m->mci)) {
            r |= ((at & G4MH_MPAT_SW) ? G4MH_MCR_SWE : 0u) |
                 ((at & G4MH_MPAT_UW) ? G4MH_MCR_UWE : 0u);
        }
    }
    return r;
}

/*
 * With virtualization on there are three answers (R01UH0865EJ0140 tables
 * 5.7 to 5.9): the guests' entries', the host's, and both together, each
 * all ones where that kind is not asked -- the guests' in the host's
 * mode, the host's in a guest's without GMPE -- and nothing refuses while
 * the kind that is asked is off, MPE and GMPE each for its own.
 */
static uint32_t check_span(const g4mh_mpu_t *m)
{
    const uint32_t lo = m->mca;
    const uint32_t hi = m->mca + (m->mcs - 1u);
    const bool ov = hi < lo || (lo <= 0x7FFFFFFFu && hi >= 0x80000000u);
    const bool mpe = (m->mpm & G4MH_MPM_MPE) != 0u;
    const bool gmpe = (m->mpm & G4MH_MPM_GMPE) != 0u;
    const uint32_t sv_free = ((m->mpm & G4MH_MPM_SVP) == 0u)
                                 ? (G4MH_MCR_SXE | G4MH_MCR_SWE | G4MH_MCR_SRE)
                                 : 0u;
    const bool guest = m->vm == G4MH_VM_GUEST;
    uint32_t own = G4MH_MCR_ATTR;
    uint32_t host = G4MH_MCR_ATTR;

    /* What MPM.MPE and SVP hold: the host's entries in its own mode, the
     * guests' in theirs, all of them where there is no such difference. */
    if (mpe) {
        own = sv_free;
        if (!ov) {
            own |= check_entries(m, m->first,
                                 guest ? host_first(m) : G4MH_MPU_ENTRIES, lo,
                                 hi);
        }
    }
    if (gmpe) {
        host = ov ? 0u : check_entries(m, host_first(m), G4MH_MPU_ENTRIES, lo, hi);
    }

    const uint32_t both = (own & host) | ((ov && (mpe || gmpe)) ? G4MH_MCR_OV : 0u);

    if (m->vm == G4MH_VM_OFF) {
        return both;
    }
    if (!guest) {
        return both | (own << G4MH_MCR_HOST_SH) |
               (G4MH_MCR_ATTR << G4MH_MCR_GUEST_SH);
    }
    return both | (host << G4MH_MCR_HOST_SH) | (own << G4MH_MCR_GUEST_SH);
}

/* ------------------------------------------------------------------ */
/* The selID-5 window                                                  */
/* ------------------------------------------------------------------ */

/*
 * MPIDX names the entry that MPLA, MPUA and MPAT refer to. Out of range
 * -- "if the value more than MPCFG.NMPUE is specified" -- the three are
 * "handled as an undefined register", so reads give zero and writes are
 * dropped rather than wrapping onto entry 0, which would corrupt a
 * configured area from a typo.
 */
static bool entry_index(const g4mh_mpu_t *m, unsigned *out)
{
    const uint32_t idx = m->mpidx & 0x1Fu;

    if (idx >= G4MH_MPU_ENTRIES) {
        return false;
    }
    *out = (unsigned)idx;
    return true;
}

bool g4mh_mpu_sr_read(const g4mh_mpu_t *m, unsigned reg, uint32_t *out)
{
    unsigned e;

    switch (reg) {
    case G4MH_SR_MPM:
        *out = m->mpm;
        return true;
    case G4MH_SR_MPCFG:
        *out = G4MH_MPCFG_VALUE | ((uint32_t)m->hbe << G4MH_MPCFG_HBE_SH);
        return true;
    case G4MH_SR_MPIDX:
        *out = m->mpidx;
        return true;
    case G4MH_SR_MPBK:
        *out = 0u;
        return true; /* one bank */
    case G4MH_SR_MCA:
        *out = m->mca;
        return true;
    case G4MH_SR_MCS:
        *out = m->mcs;
        return true;
    case G4MH_SR_MCC:
        *out = 0u; /* "When the MCC register is read, 0 is always returned" */
        return true;
    case G4MH_SR_MCR:
        *out = m->mcr;
        return true;
    case G4MH_SR_MCI:
        *out = m->mci;
        return true;

    case G4MH_SR_MPLA:
        *out = entry_index(m, &e) ? m->mpla[e] : 0u;
        return true;
    case G4MH_SR_MPUA:
        *out = entry_index(m, &e) ? m->mpua[e] : 0u;
        return true;
    case G4MH_SR_MPAT:
        *out = entry_index(m, &e) ? m->mpat[e] : 0u;
        return true;

    default:
        if (reg >= G4MH_SR_MPID0 && reg < G4MH_SR_MPID0 + 8u) {
            *out = m->mpid[reg - G4MH_SR_MPID0];
            return true;
        }
        return false;
    }
}

/* What of an MPAT decides a fetch, or 0 if it lets nobody execute. */
static uint32_t fetches(uint32_t at)
{
    if ((at & G4MH_MPAT_E) == 0u || (at & (G4MH_MPAT_UX | G4MH_MPAT_SX)) == 0u) {
        return 0u;
    }
    return at & (G4MH_MPAT_UX | G4MH_MPAT_SX | G4MH_MPAT_RG |
                 (0xFFu << G4MH_MPAT_RMPID_SHIFT));
}

/*
 * One word of entry `e`: MPLA, MPUA or MPAT as `reg` names it, with the
 * bits each reads back. The window and LDM.MP both write through this,
 * so an entry LDM.MP loads holds what an LDSR of the same words would.
 */
EMU_NOINLINE void g4mh_mpu_entry_write(g4mh_mpu_t *m, unsigned e,
                                       unsigned reg, uint32_t val)
{
    uint32_t la, ua, gave, gives;

    if (e >= G4MH_MPU_ENTRIES ||
        /* The host's, from a guest: "ignore write operations. The PIE
         * exception does not occur" (R01UH0865EJ0140 table 5.2). */
        (m->vm == G4MH_VM_GUEST && e >= m->hbe)) {
        return;
    }
    la = m->mpla[e];
    ua = m->mpua[e];
    gave = fetches(m->mpat[e]);
    switch (reg) {
    /*
     * The addresses keep bits 31:2; bits 1:0 are reserved and read back
     * as zero. Storing them as written would make an entry whose MPLA
     * was set from an unaligned pointer refuse its own first word.
     */
    case G4MH_SR_MPLA:
        m->mpla[e] = val & ~3u;
        break;
    case G4MH_SR_MPUA:
        m->mpua[e] = val & ~3u;
        break;
    case G4MH_SR_MPAT:
        /* Bits 13:8 and 6 are reserved and read back zero. */
        m->mpat[e] = val & 0xFFFFC0BFu;
        break;
    default:
        break;
    }
    gives = fetches(m->mpat[e]);
    if (gives != gave ||
        (gives != 0u && (la != m->mpla[e] || ua != m->mpua[e]))) {
        m->fetch_moved = true;
    }
}

bool g4mh_mpu_sr_write(g4mh_mpu_t *m, unsigned reg, uint32_t val)
{
    unsigned e;

    switch (reg) {
    case G4MH_SR_MPM:
        /* GMPE is a guest's to read and not to write; the host's own MPM
         * has none (R01UH0865EJ0140 table 3.69). */
        m->mpm = (m->mpm & G4MH_MPM_GMPE) |
                 (val & (G4MH_MPM_MPE | G4MH_MPM_SVP));
        return true;

    case G4MH_SR_MPCFG:
        if (m->vm != G4MH_VM_OFF) {
            const uint32_t hbe = (val >> G4MH_MPCFG_HBE_SH) & G4MH_MPCFG_HBE_MASK;

            m->fetch_moved = m->fetch_moved || hbe != m->hbe;
            m->hbe = (uint8_t)hbe;
            g4mh_mpu_set_vm(m, m->vm);
        }
        return true;
    case G4MH_SR_MPBK:
        return true; /* read-only; the write is dropped */

    case G4MH_SR_MPIDX:
        m->mpidx = val & 0x1Fu;
        return true;
    case G4MH_SR_MCA:
        m->mca = val;
        return true;
    case G4MH_SR_MCS:
        m->mcs = val;
        return true;
    case G4MH_SR_MCC:
        /* Any value starts the check; r0 is the recommended source. */
        m->mcr = check_span(m);
        return true;
    case G4MH_SR_MCR:
        /* R/W, table 3.70, and the virtualization manual's 3.15. */
        m->mcr = val & (G4MH_MCR_OV | G4MH_MCR_ATTR |
                        (m->vm == G4MH_VM_OFF
                             ? 0u
                             : (G4MH_MCR_ATTR << G4MH_MCR_GUEST_SH) |
                                   (G4MH_MCR_ATTR << G4MH_MCR_HOST_SH)));
        return true;
    case G4MH_SR_MCI:
        m->mci = val & G4MH_MPID_SPID_MASK;
        return true;

    case G4MH_SR_MPLA:
    case G4MH_SR_MPUA:
    case G4MH_SR_MPAT:
        if (entry_index(m, &e)) {
            g4mh_mpu_entry_write(m, e, reg, val);
        }
        return true;

    default:
        if (reg >= G4MH_SR_MPID0 && reg < G4MH_SR_MPID0 + 8u) {
            uint32_t *const id = &m->mpid[reg - G4MH_SR_MPID0];

            val &= G4MH_MPID_SPID_MASK;
            m->fetch_moved = m->fetch_moved || val != *id;
            *id = val;
            return true;
        }
        return false;
    }
}

#endif /* G4MH_EXT_MPU */
