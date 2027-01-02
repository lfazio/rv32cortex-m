/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv8m_tz_mem.c - memory with the Security Extension: whose an address
 * is, which of the two MPUs answers for it, and the accesses that ask
 * both. SecurityCheck, ValidateAddress, MPUCheck, FetchInstr and TTResp of
 * the ARMv8-M ARM (see armv8m_tz.h).
 *
 * A part may have an attribution unit of its own beside the core's, the IDAU,
 * and the more restrictive of the two wins. The RP2350's is here
 * (`--part rp2350`); a core alone has the SAU, and out of reset all of memory
 * is Secure.
 */

#include "armv7m_mp.h"
#include "armv8m_tz.h"

#include <string.h>

typedef armv7m_exc_t X;
#define OK ARMV7M_X_NONE

/* ------------------------------------------------------------------ */
/* SecurityCheck                                                       */
/* ------------------------------------------------------------------ */

/* What belongs to whoever asks: the private peripherals that have a view
 * of each state, and all of 0xExxxxxxx to a fetch. By the page, as the M33
 * has them (tz.c `tz-tt-pages`): not the PMU's at 0xE0003000 nor the error
 * records' at 0xE0005000, which it has not got, and four pages of trace
 * where the manual names two. The M55's are all of the megabyte. */
static bool exempt(const armv7m_cpu_t *c, uint32_t addr, bool fetch)
{
    const uint32_t page = (addr >> 12) & 0xFFFFu;

    (void)c;
    if ((addr >> 28) != 0xEu) {
        return false;
    }
    if (armv7m_is_v81(c)) {
        return fetch || page < 0x100u;
    }
    return fetch || page < 3u || page == 0xEu || page == 0x2Eu ||
           (page >= 0x40u && page < 0x44u) || page == 0xFFu;
}

/*
 * The IDAU's answer, for all from `lo` to `hi`: the SAU's to say, the asker's
 * own, or Secure with gates at the most. It numbers the last and no other
 * (tz_idau.c, `tz-idau-tt`).
 */
typedef struct {
    enum { IDAU_NS, IDAU_EXEMPT, IDAU_GATES } is;
    uint32_t lo;
    uint32_t hi;
} idau_t;

static bool g_rp2350;

bool tz_set_part(const char *name)
{
    g_rp2350 = name != NULL && strcmp(name, "rp2350") == 0;
    return name == NULL || g_rp2350;
}

/*
 * The RP2350's (its datasheet, 10.2.2), below the system's space. The boot
 * ROM's 32 KB are again at each 32 KB of the first 256 MB: what both states
 * call, what a fetch alone finds Non-secure, and its gates.
 */
#define GATES_REGION 2

static idau_t idau(uint32_t addr, bool fetch)
{
    idau_t i = {.is = IDAU_NS, .lo = 0u, .hi = 0xDFFFFFFFu};
    const uint32_t rom = addr & ~0x7FFFu;

    if (!g_rp2350 || addr >= 0xE0000000u) {
        return i;
    }
    if (addr >= 0x10000000u) {
        if ((addr >> 29) == 2u || (addr >> 28) == 0xDu) {
            i.is = IDAU_EXEMPT; /* the peripherals */
        }
        i.lo = addr & 0xF0000000u;
        i.hi = addr | 0x0FFFFFFFu;
    } else if ((addr & 0x7FFFu) < 0x4300u) {
        i.is = IDAU_EXEMPT;
        i.lo = rom;
        i.hi = rom + 0x42FFu;
    } else if ((addr & 0x7FFFu) < 0x7E00u) {
        i.is = fetch ? IDAU_NS : IDAU_EXEMPT;
        i.lo = rom + 0x4300u;
        i.hi = rom + 0x7DFFu;
    } else {
        i.is = IDAU_GATES;
        i.lo = rom + 0x7E00u;
        i.hi = rom + 0x7FFFu;
    }
    return i;
}

static bool sau_hit(const armv7m_cpu_t *c, uint32_t r, uint32_t addr)
{
    return (c->sau_rlar[r] & 1u) != 0u && addr >= (c->sau_rbar[r] & ~0x1Fu) &&
           addr <= (c->sau_rlar[r] | 0x1Fu);
}

static tz_attr_t sau_attr(const armv7m_cpu_t *c, uint32_t addr)
{
    tz_attr_t a = {.ns = false, .nsc = false, .region = -1, .iregion = -1};

    if ((c->sau_ctrl & 1u) == 0u) {
        a.ns = (c->sau_ctrl & 2u) != 0u; /* ALLNS */
        return a;
    }
    for (uint32_t r = 0u; r < ARMV8M_TZ_SAU_REGIONS; r++) {
        if (!sau_hit(c, r, addr)) {
            continue;
        }
        if (a.region >= 0) { /* two regions: Secure, and no number */
            a.region = -1;
            a.ns = a.nsc = false;
            return a;
        }
        a.region = (int32_t)r;
        a.nsc = (c->sau_rlar[r] & 2u) != 0u;
        a.ns = !a.nsc;
    }
    return a;
}

/* `s`, the state asking, matters only where the answer is "yours". */
tz_attr_t tz_attr(const armv7m_cpu_t *c, uint32_t addr, bool fetch, bool s)
{
    tz_attr_t a = {.ns = false, .nsc = false, .region = -1, .iregion = -1};
    idau_t i;

    if (fetch && (addr >> 28) == 0xFu) {
        return a;
    }
    i = idau(addr, fetch);
    if (i.is == IDAU_EXEMPT || exempt(c, addr, fetch)) {
        a.ns = !s;
        return a;
    }
    a = sau_attr(c, addr);
    if (i.is == IDAU_GATES) {
        a.nsc = a.ns || a.nsc;
        a.ns = false;
        a.iregion = GATES_REGION;
    }
    return a;
}

/*
 * The addresses around `addr`, one below the system space, that no region
 * tells from it: inside all it is inside of and outside all the others. So
 * whatever tz_attr says of one it says of them all.
 */
static void alike(const armv7m_cpu_t *c, uint32_t addr, uint32_t *lo,
                  uint32_t *hi)
{
    const idau_t i = idau(addr, false); /* a fetch's are as wide */
    uint32_t l = i.lo;
    uint32_t h = i.hi;

    for (uint32_t r = 0u;
         (c->sau_ctrl & 1u) != 0u && r < ARMV8M_TZ_SAU_REGIONS; r++) {
        const uint32_t base = c->sau_rbar[r] & ~0x1Fu;
        const uint32_t end = c->sau_rlar[r] | 0x1Fu;

        if ((c->sau_rlar[r] & 1u) == 0u || base > end) {
            continue;
        }
        if (addr < base) {
            h = (h < base - 1u) ? h : base - 1u;
        } else if (addr > end) {
            l = (l > end + 1u) ? l : end + 1u;
        } else {
            l = (l > base) ? l : base;
            h = (h < end) ? h : end;
        }
    }
    *lo = l;
    *hi = h;
}

/*
 * The windows of armv7m_mem_read and the rest. Filled from an access that
 * got past the attribution unit, so what is in one is what the state in
 * use may touch. Three short, so that a word that starts inside ends there.
 */
static void window(const armv7m_cpu_t *c, uint32_t addr, uint32_t *lo,
                   uint32_t *span)
{
    uint32_t hi;

    if (addr < 0xE0000000u) {
        alike(c, addr, lo, &hi);
        *span = hi - *lo - 3u;
    }
}

/* Empty is a window at an address no access has: `span` 0 at 0xFFFFFFFF. */
void tz_windows_drop(armv7m_cpu_t *c)
{
    const uint32_t none = 0xFFFFFFFFu;

    TZ_BK(c, false, win_lo) = none;
    TZ_BK(c, false, win_span) = 0u;
    TZ_BK(c, false, win_f_lo) = none;
    TZ_BK(c, false, win_f_span) = 0u;
    TZ_BK(c, true, win_lo) = 0u; /* Secure data accesses go anywhere */
    TZ_BK(c, true, win_span) = none;
    TZ_BK(c, true, win_f_lo) = none;
    TZ_BK(c, true, win_f_span) = 0u;
}

bool tz_data_span(const armv7m_cpu_t *c, uint32_t addr, uint32_t *lo,
                  uint32_t *hi)
{
    if (c->secure) {
        *lo = 0u;
        *hi = 0xFFFFFFFFu;
        return true;
    }
    if (addr >= 0xE0000000u || !tz_attr(c, addr, false, false).ns) {
        return false;
    }
    alike(c, addr, lo, hi);
    return true;
}

/* ------------------------------------------------------------------ */
/* The MPUs                                                            */
/* ------------------------------------------------------------------ */

typedef struct {
    bool read;
    bool write;
    bool exec;
    int32_t region; /* -1: the default map, or no region at all */
} perms_t;

/*
 * MPUCheck, of the state `s`'s: `neg` is whether that state is where
 * HFNMIENA has its say. The rules are armv8m_exc.c's; PXN is ARMv8.1-M's.
 */
static perms_t mpu_check(const armv7m_cpu_t *c, bool s, uint32_t addr,
                         bool priv, bool neg)
{
    const uint32_t ctrl = TZ_BK(c, s, mpu_ctrl);
    const uint32_t *const rbar = TZ_BK(c, s, mpu_rbar);
    const uint32_t *const rlar = TZ_BK(c, s, mpu_rasr);
    const bool map = (ctrl & MPU_CTRL_ENABLE) == 0u ||
                     (addr >= 0xE0000000u && addr < 0xE0100000u) ||
                     ((ctrl & MPU_CTRL_HFNMIENA) == 0u && neg);
    perms_t p = {.region = -1};

    if (!map) {
        for (uint32_t i = 0u; i < ARMV7M_MPU_REGIONS_OF(c); i++) {
            if ((rlar[i] & 1u) != 0u && addr >= (rbar[i] & ~0x1Fu) &&
                addr <= (rlar[i] | 0x1Fu)) {
                if (p.region >= 0) { /* two regions: nobody's */
                    return (perms_t){.region = -1};
                }
                p.region = (int32_t)i;
            }
        }
        if (p.region >= 0) {
            const uint32_t b = rbar[p.region];

            p.read = priv || (b & 2u) != 0u; /* AP[1] */
            p.write = p.read && (b & 4u) == 0u; /* AP[2] */
            p.exec = p.read && (b & 1u) == 0u && addr < 0xE0000000u &&
                     !(priv && (rlar[p.region] & 0x10u) != 0u); /* PXN */
            return p;
        }
    }
    p.read = p.write = map || (priv && (ctrl & MPU_CTRL_PRIVDEFENA) != 0u);
    p.exec = p.read && !armv7m_default_xn(addr);
    return p;
}

static bool privileged_in(const armv7m_cpu_t *c, bool s)
{
    return armv7m_handler_mode(c) ||
           (TZ_BK(c, s, control) & ARMV7M_CONTROL_NPRIV) == 0u;
}

/* ------------------------------------------------------------------ */
/* Data                                                                */
/* ------------------------------------------------------------------ */

/*
 * The fault addresses are two registers and not five: the Secure MMFAR and
 * SFAR are one, the Non-secure MMFAR the other, and BFAR is the one of
 * whichever state AIRCR.BFHFNMINS gives the bus's faults to. Each keeps the
 * first address until its valid bit is cleared, and a second fault does not
 * say that its own is there (tz_corners.c `tz-far`).
 */
static bool far_held(const armv7m_cpu_t *c, bool s)
{
    return (TZ_BK(c, s, cfsr) & MMFSR_MMARVALID) != 0u ||
           (s && (c->sfsr & SFSR_SFARVALID) != 0u) ||
           (s != TZ_BFHFNMINS(c) && (c->tz_bfsr & BFSR_BFARVALID) != 0u);
}

/* A fault with an address: the valid bit, if it is this one's. */
static uint32_t fault_at(armv7m_cpu_t *c, bool s, uint32_t valid,
                         uint32_t addr)
{
    if (far_held(c, s)) {
        return 0u;
    }
    TZ_BK(c, s, far) = addr;
    return valid;
}

/*
 * One of them, read at `at`. The one that is BFAR too follows the core's
 * accesses while it holds nothing, so that it reads as its own address; the
 * other keeps what it has, as the M55's all do.
 */
uint32_t tz_fault_addr(const armv7m_cpu_t *c, bool s, uint32_t at)
{
    return (!armv7m_is_v81(c) && s != TZ_BFHFNMINS(c) && !far_held(c, s))
               ? at
               : TZ_BK(c, s, far);
}

static X violation(armv7m_cpu_t *c, uint32_t addr)
{
    c->sfsr |= SFSR_AUVIOL | fault_at(c, true, SFSR_SFARVALID, addr);
    return ARMV7M_X_SECURE;
}

static X refused(armv7m_cpu_t *c, uint32_t addr)
{
    c->cfsr |=
        MMFSR_DACCVIOL | fault_at(c, c->secure, MMFSR_MMARVALID, addr);
    return ARMV7M_X_MEMMANAGE;
}

/* A precise bus error, which CCR.BFHFNMIGN drops at a negative priority. */
static X bus_error(armv7m_cpu_t *c, uint32_t addr)
{
    c->tz_bfsr |= BFSR_PRECISERR |
                  fault_at(c, !TZ_BFHFNMINS(c), BFSR_BFARVALID, addr);
    return ((c->tz_ccr & CCR_BFHFNMIGN) != 0u && tz_neg(c, c->secure))
               ? OK
               : ARMV7M_X_BUSFAULT;
}

/* ...and the M55's of a store, which has happened by then: see
 * pend_imprecise. */
void tz_bus_late(armv7m_cpu_t *c)
{
    uint32_t excn = tz_target(c, ARMV7M_EXC_BUSFAULT, c->secure);

    c->tz_bfsr |= BFSR_IMPRECISERR;
    if ((c->tz_shcsr & SHCSR_BUSFAULTENA) == 0u) {
        c->hfsr |= HFSR_FORCED;
        excn = tz_target(c, ARMV7M_EXC_HARDFAULT, !TZ_BFHFNMINS(c));
    }
    tz_pend(c, excn, true);
    c->imprecise = true;
}

/* Both checks of a data access, before the bus. */
static X permitted(armv7m_cpu_t *c, uint32_t addr, bool priv, bool write)
{
    const bool s = c->secure;

    if (!s) {
        if (!tz_attr(c, addr, false, s).ns) {
            return violation(c, addr);
        }
        window(c, addr, &c->win_lo, &c->win_span);
    }
    {
        const perms_t p = mpu_check(c, s, addr, priv, tz_neg(c, s));

        return (write ? p.write : p.read) ? OK : refused(c, addr);
    }
}

X tz_mem_read(armv7m_cpu_t *c, uint32_t addr, uint32_t size, bool unpriv,
              uint32_t *out)
{
    const bool priv = !unpriv && armv7m_privileged(c);
    const X x = permitted(c, addr, priv, false);
    emu_fault_t f;

    if (x != OK) {
        return x;
    }
    c->access_priv = priv;
    f = emu_bus_read(c->bus, addr, size, out);
    c->access_priv = true;
    if (f != EMU_FAULT_NONE) {
        *out = 0u;
#if ARMV7M_TU
        if (armv7m_tu_again(c)) {
            return ARMV7M_X_AGAIN;
        }
        if (EMU_UNLIKELY(c->tu.data)) {
            armv7m_tu_refused(c, addr, size, 0u, false);
        }
#endif
        return bus_error(c, addr);
    }
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.data)) {
        armv7m_tu_access(c, addr, size, *out, false);
    }
#endif
    return OK;
}

X tz_mem_write(armv7m_cpu_t *c, uint32_t addr, uint32_t size, bool unpriv,
               uint32_t v)
{
    const bool priv = !unpriv && armv7m_privileged(c);
    const X x = permitted(c, addr, priv, true);
    emu_fault_t f;

    if (x != OK) {
        return x;
    }
    c->access_priv = priv;
    f = armv7m_bus_write(c, addr, size, v);
    c->access_priv = true;
    if (f != EMU_FAULT_NONE) {
#if ARMV7M_TU
        if (armv7m_tu_again(c)) {
            return ARMV7M_X_AGAIN;
        }
        if (EMU_UNLIKELY(c->tu.data)) {
            armv7m_tu_refused(c, addr, size, v, true);
        }
#endif
        if (armv7m_is_v81(c) && (addr >> 20) != 0xE00u) {
            tz_bus_late(c);
            return OK;
        }
        return bus_error(c, addr);
    }
    armv7m_wrote(c, addr);
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.data)) {
        armv7m_tu_access(c, addr, size, v, true);
    }
#endif
    return OK;
}

X tz_secure_word(armv7m_cpu_t *c, uint32_t addr, bool priv, uint32_t *out)
{
    if (!mpu_check(c, true, addr, priv, tz_neg(c, true)).read) {
        TZ_BK(c, true, cfsr) |=
            MMFSR_DACCVIOL | fault_at(c, true, MMFSR_MMARVALID, addr);
        c->tz_exc = ARMV7M_EXC_MEMMANAGE;
        return ARMV7M_X_FORCED;
    }
    if (emu_bus_read(c->bus, addr, 4u, out) != EMU_FAULT_NONE) {
        return bus_error(c, addr);
    }
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.data)) {
        armv7m_tu_access(c, addr, 4u, *out, false);
    }
#endif
    return OK;
}

/* ------------------------------------------------------------------ */
/* Frames                                                              */
/* ------------------------------------------------------------------ */

/*
 * A word of a frame, for the state whose stack it is: that state's MPU and
 * that state's fault, whichever the core is in. A lazy save's address is
 * recorded, as a stacking's is.
 */
static tz_fault_t frame_check(armv7m_cpu_t *c, bool s, uint32_t addr,
                              bool priv, tz_why_t why)
{
    static const uint32_t mm[3] = {MMFSR_MSTKERR, MMFSR_MUNSTKERR,
                                   MMFSR_MLSPERR};
    const bool neg = (why == TZ_LAZY) ? (c->tz_fpccr & FPCCR_HFRDY) == 0u
                                      : tz_neg(c, s);
    perms_t p;

    if (!s && !tz_attr(c, addr, false, s).ns) {
        c->sfsr |= (why == TZ_LAZY ? SFSR_LSPERR : SFSR_AUVIOL) |
                   fault_at(c, true, SFSR_SFARVALID, addr);
        return TZ_F_SECURE;
    }
    p = mpu_check(c, s, addr, priv, neg);
    if (!(why == TZ_UNSTACK ? p.read : p.write)) {
        TZ_BK(c, s, cfsr) |= mm[why];
        return TZ_F_MEM;
    }
    return TZ_F_NONE;
}

tz_fault_t tz_frame_write(armv7m_cpu_t *c, bool s, uint32_t addr, uint32_t v,
                          bool priv, tz_why_t why)
{
    const tz_fault_t f = frame_check(c, s, addr, priv, why);

    if (f != TZ_F_NONE) {
        return f;
    }
    if (emu_bus_write(c->bus, addr, 4u, v) != EMU_FAULT_NONE) {
        if (armv7m_is_v81(c)) {
            tz_bus_late(c);
            return TZ_F_NONE;
        }
        c->tz_bfsr |= (why == TZ_LAZY) ? BFSR_LSPERR : BFSR_STKERR;
        return TZ_F_BUS;
    }
    armv7m_wrote(c, addr);
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.data)) {
        armv7m_tu_access(c, addr, 4u, v, true);
    }
#endif
    return TZ_F_NONE;
}

tz_fault_t tz_frame_read(armv7m_cpu_t *c, bool s, uint32_t addr, uint32_t *v,
                         bool priv)
{
    const tz_fault_t f = frame_check(c, s, addr, priv, TZ_UNSTACK);

    if (f != TZ_F_NONE) {
        return f;
    }
    if (emu_bus_read(c->bus, addr, 4u, v) != EMU_FAULT_NONE) {
        c->tz_bfsr |= BFSR_UNSTKERR;
        return TZ_F_BUS;
    }
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.data)) {
        armv7m_tu_access(c, addr, 4u, *v, false);
    }
#endif
    return TZ_F_NONE;
}

/* ------------------------------------------------------------------ */
/* Instructions                                                        */
/* ------------------------------------------------------------------ */

/*
 * A halfword of an instruction. **The MPU asked is the memory's, not the
 * core's**: a gate is fetched by the Non-secure state from Secure memory,
 * and is checked by the Secure MPU, with the privilege this mode has in
 * that state.
 */
X tz_mem_fetch16(armv7m_cpu_t *c, uint32_t addr, uint16_t *out)
{
    const bool s = c->secure;
    const tz_attr_t a = tz_attr(c, addr, true, s);
    const bool of = !a.ns;

    if (s && a.ns) {
        c->sfsr |= SFSR_INVTRAN;
        return ARMV7M_X_SECURE;
    }
    if (!s && !a.ns && !a.nsc) {
        c->sfsr |= SFSR_INVEP;
        return ARMV7M_X_SECURE;
    }
    if (!mpu_check(c, of, addr, privileged_in(c, of), tz_neg(c, of)).exec) {
        TZ_BK(c, of, cfsr) |= MMFSR_IACCVIOL;
        if (of == s) {
            return ARMV7M_X_MEMMANAGE;
        }
        c->tz_exc = ARMV7M_EXC_MEMMANAGE;
        return ARMV7M_X_FORCED;
    }
    if (of == s) {
        window(c, addr, &c->win_f_lo, &c->win_f_span);
    }
    if (emu_bus_fetch16(c->bus, addr, out) != EMU_FAULT_NONE) {
        c->tz_bfsr |= BFSR_IBUSERR;
        return ARMV7M_X_BUSFAULT;
    }
    return OK;
}

/*
 * FetchInstr. The Non-secure state may be at an address of Secure memory
 * for one instruction only, an SG in a Non-secure Callable region, and may
 * not straddle the two.
 */
X tz_fetch_insn(armv7m_cpu_t *c, uint32_t pc, uint16_t *hw, uint16_t *w1,
                uint32_t *len)
{
    X x = tz_mem_fetch16(c, pc, hw);

    if (x != OK) {
        return x;
    }
    *len = armv7m_insn_len(*hw);
    if (!c->secure) {
        const bool ns = tz_attr(c, pc, true, false).ns;

        if ((*len == 4u && ns != tz_attr(c, pc + 2u, true, false).ns) ||
            (!ns && *hw != 0xE97Fu)) {
            c->sfsr |= SFSR_INVEP;
            return ARMV7M_X_SECURE;
        }
        if (*len == 4u) {
            x = tz_mem_fetch16(c, pc + 2u, w1);
        }
        if (x == OK && !ns && *w1 != 0xE97Fu) {
            c->sfsr |= SFSR_INVEP;
            return ARMV7M_X_SECURE;
        }
        return x;
    }
    return (*len == 4u) ? tz_mem_fetch16(c, pc + 2u, w1) : OK;
}

/*
 * For the translator, which is told no at a gate: the block ends before
 * it, and the interpreter goes through.
 */
bool tz_fetch_probe(const armv7m_cpu_t *c, uint32_t addr, uint16_t *out)
{
    const bool s = c->secure;

    return tz_attr(c, addr, true, s).ns == !s &&
           mpu_check(c, s, addr, armv7m_privileged(c), tz_neg(c, s)).exec &&
           emu_bus_fetch16(c->bus, addr, out) == EMU_FAULT_NONE;
}

/* ------------------------------------------------------------------ */
/* TT                                                                  */
/* ------------------------------------------------------------------ */

/*
 * TT and TTT, and from the Secure state TTA and TTAT, which ask the other
 * state's MPU. To the Secure state the answer says whose the address is
 * and by which region, and whether the Non-secure state may read and
 * write it -- how a gate checks a pointer it was handed.
 */
uint32_t tz_tt(const armv7m_cpu_t *c, uint32_t addr, bool alt, bool unpriv)
{
    const bool s = c->secure;
    const bool of = alt != s;
    uint32_t v = 0u;
    bool ns = false;

    if (s) {
        const tz_attr_t a = tz_attr(c, addr, false, s);

        ns = a.ns;
        if (a.region >= 0) {
            v |= ((uint32_t)a.region << 8) | (1u << 17);
        }
        if (a.iregion >= 0) {
            v |= ((uint32_t)a.iregion << 24) | (1u << 23);
        }
        v |= ns ? 0u : 1u << 22;
    }
    if (armv7m_privileged(c) || alt) {
        const perms_t p = mpu_check(c, of, addr, !unpriv && privileged_in(c, of),
                                    tz_neg(c, of));

        if (p.region >= 0) {
            v |= (uint32_t)p.region | (1u << 16);
        }
        v |= p.read ? (1u << 18) | (ns ? 1u << 20 : 0u) : 0u;
        v |= p.write ? (1u << 19) | (ns ? 1u << 21 : 0u) : 0u;
    }
    return v;
}
