/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv8m_tz.c - the exception model with the Security Extension, and the
 * ways from one state to the other. PushStack, ExceptionTaken,
 * PushCalleeStack, DerivedLateArrival, ExceptionReturn, PopStack,
 * PreserveFPState and FunctionReturn of the ARMv8-M ARM each have a
 * function here of the same shape (see armv8m_tz.h).
 *
 * **While an exception is being entered or left, sp is in its bank** and
 * r[13] is nothing: each of tz_take, tz_exc_return and tz_function_return
 * puts it there first, and what activates a context takes it back.
 */

#include "armv8m_tz.h"

#include <string.h>

typedef armv7m_exc_t X;
#define OK ARMV7M_X_NONE

#define NS ARMV8M_EXC_NS
#define EXC(n) ((n) & 0x1FFu)
#define SECURE(n) (((n) & NS) == 0u)

/* ------------------------------------------------------------------ */
/* The two banks                                                       */
/* ------------------------------------------------------------------ */

static void swap(uint32_t *a, uint32_t *b, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        const uint32_t t = a[i];

        a[i] = b[i];
        b[i] = t;
    }
}

void tz_bank_swap(armv7m_cpu_t *c)
{
    const uint32_t banked = ARMV7M_CONTROL_NPRIV | ARMV7M_CONTROL_SPSEL;
    const uint32_t control = c->control;
    const bool countflag = c->systick_countflag;

#define SWAP(f) swap(&c->f, &c->o.f, 1u)
    SWAP(msp);
    SWAP(psp);
    SWAP(primask);
    SWAP(faultmask);
    SWAP(basepri);
    SWAP(msplim);
    SWAP(psplim);
    SWAP(vtor);
    SWAP(prigroup);
    SWAP(scr);
    SWAP(ccr);
    SWAP(shcsr);
    SWAP(cfsr);
    SWAP(far);
    SWAP(cpacr);
    SWAP(fpccr);
    SWAP(fpcar);
    SWAP(fpdscr);
    SWAP(systick_ctrl);
    SWAP(systick_reload);
    SWAP(systick_value);
    SWAP(mpu_ctrl);
    SWAP(actlr);
    SWAP(mpu_rnr);
    SWAP(win_lo);
    SWAP(win_span);
    SWAP(win_f_lo);
    SWAP(win_f_span);
#undef SWAP
    swap(c->mpu_rbar, c->o.mpu_rbar, ARMV7M_MPU_REGIONS);
    swap(c->mpu_rasr, c->o.mpu_rasr, ARMV7M_MPU_REGIONS);
    swap(c->mpu_mair, c->o.mpu_mair, 2u);
    c->systick_countflag = c->o.systick_countflag;
    c->o.systick_countflag = countflag;
    c->control = (control & ~banked) | (c->o.control & banked);
    c->o.control = control & banked;
    c->secure = !c->secure;
}

void tz_set_state(armv7m_cpu_t *c, bool s)
{
    if (s != c->secure) {
        sp_save(c);
        tz_bank_swap(c);
        sp_load(c);
    }
}

/*
 * Out of reset: Secure, every interrupt and all of memory Secure too, and
 * the Non-secure state's registers what they would be for a core that had
 * no other. Called with the shared reset done, the rest of it here.
 */
void tz_reset(armv7m_cpu_t *c)
{
    c->secure = true;
    memset(&c->o, 0, sizeof(c->o));
    c->pending_ns = 0u;
    c->active_ns = 0u;
    memset(c->prio_ns, 0, sizeof(c->prio_ns));
    memset(c->itns, 0, sizeof(c->itns));
    c->ccr = CCR_STKALIGN | CCR_NONBASETHRDENA;
    c->o.ccr = c->ccr;
    c->fpccr = FPCCR_ASPEN;
    c->o.fpccr = FPCCR_ASPEN;
    c->o.fpdscr = c->fpdscr; /* ARMv8.1-M's LTPSIZE, 4 */
    c->tz_fpccr = FPCCR_LSPEN | FPCCR_S;
    c->tz_aircr = 0u;
    c->tz_scr = 0u;
    c->tz_ccr = 0u;
    c->tz_shcsr = 0u;
    c->tz_bfsr = 0u;
    c->nsacr = 0u;
    c->sfsr = 0u;
    c->sau_ctrl = 0u;
    c->sau_rnr = 0u;
    memset(c->sau_rbar, 0, sizeof(c->sau_rbar));
    memset(c->sau_rlar, 0, sizeof(c->sau_rlar));
    c->tz_exc = 0u;
    tz_windows_drop(c);
}

/* ------------------------------------------------------------------ */
/* Exceptions, and whose they are                                      */
/* ------------------------------------------------------------------ */

/* ExceptionTargetsSecure, `s` being the state it was raised in. */
uint32_t tz_target(const armv7m_cpu_t *c, uint32_t exc, bool s)
{
    switch (exc) {
    case ARMV7M_EXC_NMI:
    case ARMV7M_EXC_BUSFAULT:
        s = !TZ_BFHFNMINS(c);
        break;
    case ARMV7M_EXC_HARDFAULT:
        s = s || !TZ_BFHFNMINS(c);
        break;
    case ARMV7M_EXC_DEBUGMON:
        s = TZ_SDME(c);
        break;
    case ARMV7M_EXC_MEMMANAGE:
    case ARMV7M_EXC_USAGEFAULT:
    case ARMV7M_EXC_SVCALL:
    case ARMV7M_EXC_PENDSV:
    case ARMV7M_EXC_SYSTICK:
        break;
    default:
        s = exc < ARMV7M_EXC_EXTERNAL ||
            !bit_get(c->itns, exc - ARMV7M_EXC_EXTERNAL);
        break;
    }
    return exc | (s ? 0u : NS);
}

bool tz_active_get(const armv7m_cpu_t *c, uint32_t excn)
{
    const uint32_t exc = EXC(excn);

    if (exc >= ARMV7M_NEXC) {
        return false;
    }
    if (tz_banked(exc)) {
        return SECURE(excn) ? bit_get(c->active, exc)
                            : ((c->active_ns >> exc) & 1u) != 0u;
    }
    return bit_get(c->active, exc) && tz_target(c, exc, true) == excn;
}

void tz_active_put(armv7m_cpu_t *c, uint32_t excn, bool on)
{
    const uint32_t exc = EXC(excn);

    if (!SECURE(excn) && tz_banked(exc)) {
        bit_put(&c->active_ns, exc, on);
    } else if (exc < ARMV7M_NEXC) {
        bit_put(c->active, exc, on);
    }
}

bool tz_pending_get(const armv7m_cpu_t *c, uint32_t excn)
{
    const uint32_t exc = EXC(excn);

    if (!SECURE(excn) && tz_banked(exc)) {
        return ((c->pending_ns >> exc) & 1u) != 0u;
    }
    return exc < ARMV7M_NEXC && bit_get(c->pending, exc);
}

void tz_pend(armv7m_cpu_t *c, uint32_t excn, bool on)
{
    const uint32_t exc = EXC(excn);

    if (exc < ARMV7M_EXC_NMI || exc >= ARMV7M_NEXC) {
        return;
    }
    if (!SECURE(excn) && tz_banked(exc)) {
        bit_put(&c->pending_ns, exc, on);
        pending_put(c, 0u, false); /* for `pending_any` */
    } else {
        pending_put(c, exc, on);
    }
    if (on) {
        c->irq_maybe = true;
    }
}

/* ExceptionEnabled. */
static bool enabled(const armv7m_cpu_t *c, uint32_t excn)
{
    const uint32_t exc = EXC(excn);
    const uint32_t shcsr = TZ_BK(c, SECURE(excn), shcsr);

    switch (exc) {
    case ARMV7M_EXC_HARDFAULT:
        return SECURE(excn) || TZ_BFHFNMINS(c);
    case ARMV7M_EXC_MEMMANAGE:
        return (shcsr & SHCSR_MEMFAULTENA) != 0u;
    case ARMV7M_EXC_BUSFAULT:
        return (c->tz_shcsr & SHCSR_BUSFAULTENA) != 0u;
    case ARMV7M_EXC_USAGEFAULT:
        return (shcsr & SHCSR_USGFAULTENA) != 0u;
    case ARMV8M_EXC_SECUREFAULT:
        return (c->tz_shcsr & SHCSR_SECUREFAULTENA) != 0u;
    case ARMV7M_EXC_NMI:
    case ARMV7M_EXC_SVCALL:
    case ARMV7M_EXC_DEBUGMON: /* DEMCR.MON_PEND has it whatever MON_EN says */
    case ARMV7M_EXC_PENDSV:
    case ARMV7M_EXC_SYSTICK:
        return true;
    default:
        return exc >= ARMV7M_EXC_EXTERNAL &&
               bit_get(c->enabled, exc - ARMV7M_EXC_EXTERNAL);
    }
}

/* ------------------------------------------------------------------ */
/* Priorities                                                          */
/* ------------------------------------------------------------------ */

static int32_t grouped_by(int32_t p, uint32_t prigroup)
{
    return p - (p % (2 << prigroup));
}

/* RestrictedNSPri: 0 to 0xFF put into the lower half. */
static int32_t restricted(int32_t p)
{
    return (p >> 1) + 0x80;
}

int32_t tz_prio(const armv7m_cpu_t *c, uint32_t excn, bool grouped)
{
    const uint32_t exc = EXC(excn);
    const bool s = SECURE(excn);
    int32_t p;

    switch (exc) {
    case ARMV7M_EXC_RESET:
        return -4;
    case ARMV7M_EXC_NMI:
        return -2;
    case ARMV7M_EXC_HARDFAULT:
        return (s && TZ_BFHFNMINS(c)) ? -3 : -1;
    default:
        p = (!s && tz_banked(exc)) ? c->prio_ns[exc] : c->prio[exc];
        break;
    }
    if (grouped) {
        p = grouped_by(p, TZ_BK(c, s, prigroup));
    }
    return (!s && TZ_PRIS(c)) ? restricted(p) : p;
}

/* RawExecutionPriority: what is active alone, no mask. */
static int32_t raw_priority(const armv7m_cpu_t *c)
{
    int32_t highest = 256;

    for (uint32_t w = 0u; w < ARMV7M_NEXC_WORDS; w++) {
        for (uint32_t bits = c->active[w]; bits != 0u; bits &= bits - 1u) {
            const uint32_t exc = w * 32u + (uint32_t)__builtin_ctz(bits);
            const int32_t p = tz_prio(c, tz_target(c, exc, true), true);

            highest = (p < highest) ? p : highest;
        }
    }
    for (uint32_t bits = c->active_ns; bits != 0u; bits &= bits - 1u) {
        const int32_t p =
            tz_prio(c, (uint32_t)__builtin_ctz(bits) | NS, true);

        highest = (p < highest) ? p : highest;
    }
    return highest;
}

int32_t tz_exec_priority(const armv7m_cpu_t *c)
{
    const int32_t raw = raw_priority(c);
    const uint32_t base_ns = TZ_BK(c, false, basepri) & ARMV7M_PRIO_MASK;
    const uint32_t base_s = TZ_BK(c, true, basepri) & ARMV7M_PRIO_MASK;
    const int32_t top_ns = TZ_PRIS(c) ? 0x80 : 0;
    int32_t p = 256;

    if (base_ns != 0u) {
        p = grouped_by((int32_t)base_ns, TZ_BK(c, false, prigroup));
        p = TZ_PRIS(c) ? restricted(p) : p;
    }
    if (base_s != 0u) {
        const int32_t b =
            grouped_by((int32_t)base_s, TZ_BK(c, true, prigroup));

        p = (b < p) ? b : p;
    }
    if (TZ_BK(c, false, primask) != 0u && top_ns < p) {
        p = top_ns;
    }
    if (TZ_BK(c, true, primask) != 0u) {
        p = 0;
    }
    if (TZ_BK(c, false, faultmask) != 0u) {
        const int32_t f = TZ_BFHFNMINS(c) ? -1 : top_ns;

        p = (f < p) ? f : p;
    }
    if (TZ_BK(c, true, faultmask) != 0u) {
        p = TZ_BFHFNMINS(c) ? -3 : -1;
    }
    return (raw < p) ? raw : p;
}

bool tz_neg(const armv7m_cpu_t *c, bool s)
{
    const uint32_t ns = s ? 0u : NS;

    return TZ_BK(c, s, faultmask) != 0u ||
           tz_active_get(c, ARMV7M_EXC_NMI | ns) ||
           tz_active_get(c, ARMV7M_EXC_HARDFAULT | ns);
}

bool armv8m_tz_neg_prio(const armv7m_cpu_t *c)
{
    return tz_neg(c, c->secure);
}

/* ComparePriorities: the priority, then the lower number, then the Secure
 * one of a pair. */
static bool outranks(const armv7m_cpu_t *c, uint32_t a, uint32_t b)
{
    const int32_t pa = tz_prio(c, a, false);
    const int32_t pb = tz_prio(c, b, false);

    if (pa != pb) {
        return pa < pb;
    }
    if (EXC(a) != EXC(b)) {
        return EXC(a) < EXC(b);
    }
    return SECURE(a) && !SECURE(b);
}

static uint32_t better(const armv7m_cpu_t *c, uint32_t best, uint32_t excn)
{
    return (enabled(c, excn) && (best == 0u || outranks(c, excn, best)))
               ? excn
               : best;
}

/* PendingExceptionDetails, and VECTPENDING's answer. */
uint32_t tz_pending_exc(const armv7m_cpu_t *c, bool *preempts)
{
    uint32_t best = 0u;

    for (uint32_t w = 0u; w < ARMV7M_NEXC_WORDS; w++) {
        for (uint32_t bits = c->pending[w]; bits != 0u; bits &= bits - 1u) {
            const uint32_t exc = w * 32u + (uint32_t)__builtin_ctz(bits);

            best = better(c, best, tz_target(c, exc, true));
        }
    }
    for (uint32_t bits = c->pending_ns; bits != 0u; bits &= bits - 1u) {
        best = better(c, best, (uint32_t)__builtin_ctz(bits) | NS);
    }
    *preempts = best != 0u && tz_prio(c, best, true) < tz_exec_priority(c);
    return best;
}

/* RETTOBASE: one exception active, in Thread mode too, and the one being
 * handled or not (tz_corners.c `tz-inactive`). */
uint32_t tz_rettobase(const armv7m_cpu_t *c)
{
    uint32_t n = (uint32_t)__builtin_popcount(c->active_ns);

    for (uint32_t w = 0u; w < ARMV7M_NEXC_WORDS; w++) {
        n += (uint32_t)__builtin_popcount(c->active[w]);
    }
    return n == 1u ? 1u : 0u;
}

/* ------------------------------------------------------------------ */
/* CreateException                                                     */
/* ------------------------------------------------------------------ */

/* ExcInfo. */
typedef struct {
    uint32_t exc;  /* what to take, 0 for no fault */
    uint32_t orig; /* before it was escalated      */
    bool lockup;
    bool terminal; /* a vector that could not be fetched */
    uint32_t into; /* from `taken`, which was going into that: lr is
                    * already the new EXC_RETURN                       */
} info_t;

static bool can_take(const armv7m_cpu_t *c, uint32_t excn)
{
    return enabled(c, excn) && tz_prio(c, excn, true) < tz_exec_priority(c);
}

/*
 * A synchronous exception raised in the state `s`, or for it whatever the
 * number says if `force`: a HardFault if it cannot be taken over what the
 * core is doing, and a lockup if that cannot either.
 */
static info_t create(const armv7m_cpu_t *c, uint32_t exc, bool force, bool s)
{
    info_t x = {0};

    x.orig = force ? (exc | (s ? 0u : NS)) : tz_target(c, exc, s);
    x.exc = x.orig;
    if (!can_take(c, x.exc)) {
        x.exc = tz_target(c, ARMV7M_EXC_HARDFAULT, SECURE(x.orig));
        x.lockup = !can_take(c, x.exc);
    }
    return x;
}

/* HandleException, once it is known not to be a lockup. */
static void pend(armv7m_cpu_t *c, info_t x)
{
    if (EXC(x.exc) == ARMV7M_EXC_HARDFAULT &&
        EXC(x.orig) != ARMV7M_EXC_HARDFAULT) {
        c->hfsr |= HFSR_FORCED;
    }
    tz_pend(c, x.exc, true);
}

/*
 * MergeExcInfo: two faults of one entry, and which is taken. The other one
 * pends, where the manual leaves it to the implementation.
 */
static info_t merge(armv7m_cpu_t *c, info_t a, info_t b)
{
    if (b.exc == 0u || a.exc == b.exc) {
        return a;
    }
    if (a.exc == 0u) {
        return b;
    }
    if (outranks(c, a.exc, b.exc)) {
        pend(c, b);
        return a;
    }
    pend(c, a);
    return b;
}

/* ------------------------------------------------------------------ */
/* The FPU                                                             */
/* ------------------------------------------------------------------ */

/*
 * IsCPEnabled(10) for the state `s`: 0, or the UsageFault that says it is
 * not -- that state's where CPACR says so, and the Secure one's where it
 * is NSACR that does.
 */
static uint32_t cp10_no(const armv7m_cpu_t *c, bool s, bool priv)
{
    const uint32_t cp10 = (TZ_BK(c, s, cpacr) >> 20) & 3u;

    if (cp10 != 3u && !(cp10 == 1u && priv)) {
        return ARMV7M_EXC_USAGEFAULT | (s ? 0u : NS);
    }
    return (!s && (c->nsacr & NSACR_CP10) == 0u) ? ARMV7M_EXC_USAGEFAULT : 0u;
}

static uint32_t cp10_refused(armv7m_cpu_t *c, bool s, bool priv)
{
    const uint32_t no = cp10_no(c, s, priv);

    if (no != 0u) {
        TZ_BK(c, SECURE(no), cfsr) |= UFSR_NOCP;
    }
    return no;
}

/* What an instruction raises for that, or for anything whose status is
 * set and whose state is known. */
static X fault_of(armv7m_cpu_t *c, uint32_t excn)
{
    if (excn == 0u) {
        return OK;
    }
    if (EXC(excn) == ARMV8M_EXC_SECUREFAULT) {
        return ARMV7M_X_SECURE;
    }
    if (EXC(excn) == ARMV7M_EXC_BUSFAULT) {
        return ARMV7M_X_BUSFAULT;
    }
    if (EXC(excn) == ARMV7M_EXC_MEMMANAGE && SECURE(excn) == c->secure) {
        return ARMV7M_X_MEMMANAGE;
    }
    c->tz_exc = excn;
    return ARMV7M_X_FORCED;
}

static bool lspact(const armv7m_cpu_t *c)
{
    const bool s = (c->tz_fpccr & FPCCR_S) != 0u;

    return (TZ_BK(c, s, fpccr) & FPCCR_LSPACT) != 0u;
}

static void clear_fp(armv7m_cpu_t *c, bool callee)
{
    memset(c->s, 0, (callee ? 32u : 16u) * sizeof(c->s[0]));
    c->fpscr = 0u;
#if ARMV81M_ANY
    c->vpr = 0u;
#endif
}

/*
 * InvalidateFPRegs, of registers that are in a frame by then. What they hold
 * is UNKNOWN unless FPCCR.TS says that it is Secure: zero on the M33, and on
 * the M55 what it was (tz.c `tz-fp`).
 */
static void saved_fp(armv7m_cpu_t *c, bool callee)
{
    if (callee || !armv7m_is_v81(c)) {
        clear_fp(c, callee);
    }
}

/* The words of the FP half, in their order: S0 to S15, FPSCR, VPR -- which
 * ARMv8-M leaves a hole for -- and S16 to S31, there only for Secure state
 * with FPCCR.TS. */
#define FP_WORDS(callee) ((callee) ? 34u : 18u)
#define FP_FPSCR 16u
#define FP_VPR 17u
#define FP_HOLE(c, i) ((i) == FP_VPR && !armv7m_is_v81(c))

static uint32_t *fp_word(armv7m_cpu_t *c, uint32_t i)
{
#if ARMV81M_ANY
    if (i == FP_VPR) {
        return &c->vpr;
    }
#endif
    return i < FP_FPSCR ? &c->s[i] : i == FP_FPSCR ? &c->fpscr : &c->s[i - 2u];
}

static void fp_put(armv7m_cpu_t *c, uint32_t i, uint32_t v)
{
    if (i == FP_FPSCR) {
        v &= armv7m_is_v81(c) ? ARMV81M_FPSCR_WRITABLE : ARMV7M_FPSCR_WRITABLE;
    } else if (i == FP_VPR) {
        v &= 0xFFFFFFu;
    }
    *fp_word(c, i) = v;
}

static bool violates(const armv7m_cpu_t *c, bool s, bool process, uint32_t v);

/* UpdateFPCCR, for the frame of an exception and for VLSTM. */
static void reserve_fp(armv7m_cpu_t *c, uint32_t at, bool over)
{
    const bool s = c->secure;
    const int32_t now = tz_exec_priority(c);
    const uint32_t ns = s ? 0u : NS;
    const uint32_t bf = tz_target(c, ARMV7M_EXC_BUSFAULT, s);

#define READY(excn) (enabled(c, (excn)) && tz_prio(c, (excn), false) < now)
    c->fpcar = at & ~7u;
    c->fpccr = (c->fpccr & FPCCR_ASPEN) | FPCCR_LSPACT |
               (armv7m_privileged(c) ? 0u : FPCCR_USER) |
               (armv7m_handler_mode(c) ? 0u : FPCCR_THREAD) |
               (over ? FPCCR_SPLIMVIOL : 0u) |
               (READY(ARMV7M_EXC_MEMMANAGE | ns) ? FPCCR_MMRDY : 0u) |
               (READY(ARMV7M_EXC_USAGEFAULT | ns) ? FPCCR_UFRDY : 0u);
    c->o.fpccr = (c->o.fpccr & ~FPCCR_UFRDY) |
                 (READY(ARMV7M_EXC_USAGEFAULT | (ns ^ NS)) ? FPCCR_UFRDY : 0u);
    c->tz_fpccr = (c->tz_fpccr & ~(FPCCR_S | FPCCR_HFRDY | FPCCR_BFRDY |
                                   FPCCR_SFRDY | FPCCR_MONRDY)) |
                  (s ? FPCCR_S : 0u) | (now > -1 ? FPCCR_HFRDY : 0u) |
                  (READY(bf) ? FPCCR_BFRDY : 0u) |
                  (READY(ARMV8M_EXC_SECUREFAULT) ? FPCCR_SFRDY : 0u) |
                  ARMV7M_MONRDY(c);
#undef READY
}

/* The exception a refused word of a frame of the state `s` is. */
static uint32_t frame_fault(const armv7m_cpu_t *c, tz_fault_t f, bool s)
{
    switch (f) {
    case TZ_F_SECURE:
        return ARMV8M_EXC_SECUREFAULT;
    case TZ_F_MEM:
        return ARMV7M_EXC_MEMMANAGE | (s ? 0u : NS);
    case TZ_F_BUS:
        return tz_target(c, ARMV7M_EXC_BUSFAULT, s);
    default:
        return 0u;
    }
}

/*
 * PreserveFPState and TakePreserveFPException: the FP half left for later,
 * for the state it belongs to, which need not be the one whose instruction
 * found it there. The rules are armv8m_fp_lazy_save's, with a third fault.
 */
static EMU_NOINLINE X lazy_save(armv7m_cpu_t *c)
{
    const bool s = (c->tz_fpccr & FPCCR_S) != 0u;
    const uint32_t fpccr = TZ_BK(c, s, fpccr);
    const uint32_t at = TZ_BK(c, s, fpcar);
    const bool priv = (fpccr & FPCCR_USER) == 0u;
    const bool all = s && (c->tz_fpccr & FPCCR_TS) != 0u;
    uint32_t excn = cp10_refused(c, s, priv);

    for (uint32_t i = 0u; i < FP_WORDS(all) && excn == 0u &&
                          (fpccr & FPCCR_SPLIMVIOL) == 0u;
         i++) {
        if (FP_HOLE(c, i)) {
            continue;
        }
        excn = frame_fault(c,
                           tz_frame_write(c, s, at + 4u * i, *fp_word(c, i),
                                          priv, TZ_LAZY),
                           s);
    }
    if (excn != 0u) {
        const uint32_t own = TZ_BK(c, SECURE(excn), fpccr);
        bool ready;
        bool now;

        switch (EXC(excn)) {
        case ARMV7M_EXC_MEMMANAGE:
            ready = (own & FPCCR_MMRDY) != 0u;
            break;
        case ARMV7M_EXC_USAGEFAULT:
            ready = (own & FPCCR_UFRDY) != 0u;
            break;
        case ARMV7M_EXC_BUSFAULT:
            ready = (c->tz_fpccr & FPCCR_BFRDY) != 0u;
            break;
        default:
            ready = (c->tz_fpccr & FPCCR_SFRDY) != 0u;
            break;
        }
        if (!ready) {
            excn = tz_target(c, ARMV7M_EXC_HARDFAULT, SECURE(excn));
        }
        now = can_take(c, excn);
        if (!now && (c->tz_fpccr & FPCCR_HFRDY) == 0u) {
            return ARMV7M_X_LOCKUP;
        }
        c->hfsr |= ready ? 0u : HFSR_FORCED;
        tz_pend(c, excn, true);
        if (now) {
            return ARMV7M_X_PENDED;
        }
    }
    saved_fp(c, all);
    TZ_BK(c, s, fpccr) &= ~FPCCR_LSPACT;
    return OK;
}

/* The FP bits of CONTROL that say the state in use has a context. */
static uint32_t own_context(const armv7m_cpu_t *c)
{
    return ARMV7M_CONTROL_FPCA | (c->secure ? ARMV8M_CONTROL_SFPA : 0u);
}

X tz_cp_check(armv7m_cpu_t *c)
{
    return fault_of(c, cp10_refused(c, c->secure, armv7m_privileged(c)));
}

X tz_fp_preserve(armv7m_cpu_t *c)
{
    return EMU_UNLIKELY(lspact(c)) ? lazy_save(c) : OK;
}

X tz_fp_context(armv7m_cpu_t *c)
{
    const uint32_t mine = own_context(c);
    const X x = tz_fp_preserve(c);

    if (x != OK) {
        return x;
    }
    c->tz_fpccr = (c->tz_fpccr & ~FPCCR_S) | (c->secure ? FPCCR_S : 0u);
    if ((c->fpccr & FPCCR_ASPEN) != 0u && (c->control & mine) != mine) {
        c->control |= mine;
        c->fpscr = c->fpdscr;
#if ARMV81M_ANY
        c->vpr = 0u;
#endif
    }
    return OK;
}

X tz_fp_check(armv7m_cpu_t *c)
{
    const X x = tz_cp_check(c);

    return x != OK ? x : tz_fp_context(c);
}

/* Whether tz_fp_context would find nothing to do: the unit's part of a
 * translated block's context. */
bool tz_fp_live(const armv7m_cpu_t *c)
{
    const uint32_t mine = own_context(c);

    return !lspact(c) && ((c->tz_fpccr & FPCCR_S) != 0u) == c->secure &&
           ((c->control & mine) == mine || (c->fpccr & FPCCR_ASPEN) == 0u);
}

/* ------------------------------------------------------------------ */
/* Frames                                                              */
/* ------------------------------------------------------------------ */

/* A stack, and what has gone wrong on it. */
typedef struct {
    bool s;
    bool process;
    bool priv;
    bool stop; /* a word was refused: no more of them */
    info_t x;
} stack_t;

static uint32_t *stack_sp(armv7m_cpu_t *c, const stack_t *k)
{
    return k->process ? &TZ_BK(c, k->s, psp) : &TZ_BK(c, k->s, msp);
}

static uint32_t stack_limit(const armv7m_cpu_t *c, bool s, bool process)
{
    return process ? TZ_BK(c, s, psplim) : TZ_BK(c, s, msplim);
}

/* ViolatesSPLim. */
static bool violates(const armv7m_cpu_t *c, bool s, bool process, uint32_t v)
{
    return v < stack_limit(c, s, process) &&
           !((TZ_BK(c, s, ccr) & CCR_STKOFHFNMIGN) != 0u && tz_neg(c, s));
}

bool tz_below_limit(const armv7m_cpu_t *c, uint32_t v)
{
    return violates(c, c->secure, active_bank(c) != 0u, v);
}

/* The stack of the state `s` in a mode, whichever the core is in. */
static stack_t stack_of(const armv7m_cpu_t *c, bool s, bool thread,
                        uint32_t spsel)
{
    return (stack_t){
        .s = s,
        .process = thread && spsel != 0u,
        .priv = !thread ||
                (TZ_BK(c, s, control) & ARMV7M_CONTROL_NPRIV) == 0u,
    };
}

static void put(armv7m_cpu_t *c, stack_t *k, uint32_t addr, uint32_t v)
{
    uint32_t excn;

    if (k->stop) {
        return;
    }
    if (violates(c, k->s, k->process, addr)) {
        k->stop = true;
        return;
    }
    excn = frame_fault(c, tz_frame_write(c, k->s, addr, v, k->priv, TZ_STACK),
                       k->s);
    if (excn != 0u) {
        k->stop = true;
        k->x = create(c, EXC(excn), true, SECURE(excn));
    }
}

static uint32_t get(armv7m_cpu_t *c, stack_t *k, uint32_t addr)
{
    uint32_t v = 0u;
    uint32_t excn;

    if (k->stop) {
        return 0u;
    }
    excn = frame_fault(c, tz_frame_read(c, k->s, addr, &v, k->priv), k->s);
    if (excn != 0u) {
        k->stop = true;
        k->x = create(c, EXC(excn), true, SECURE(excn));
    }
    return v;
}

/* _SP() on an entry: at the limit rather than past it, which is STKOF. */
static void lower_sp(armv7m_cpu_t *c, stack_t *k, uint32_t v)
{
    if (violates(c, k->s, k->process, v)) {
        *stack_sp(c, k) = stack_limit(c, k->s, k->process);
        TZ_BK(c, k->s, cfsr) |= UFSR_STKOF;
        k->x = merge(c, k->x, create(c, ARMV7M_EXC_USAGEFAULT, true, k->s));
    } else {
        *stack_sp(c, k) = v;
    }
}

/*
 * PushStack. The order of the first eight words is armv8m_exc.c's. The FP
 * half is refused in two ways the core without the extension has not:
 * where a lazy save is outstanding while CONTROL.FPCA says that the
 * registers are in use, and where the Secure state keeps the unit to
 * itself, for which no room is made.
 */
static info_t push_stack(armv7m_cpu_t *c, uint32_t return_pc, uint32_t *er)
{
    static const uint8_t order[8] = {6u, 7u, 0u, 1u, 2u, 3u, 4u, 5u};
    const bool rising = armv7m_is_v81(c);
    const bool s = c->secure;
    const bool thread = !armv7m_handler_mode(c);
    const bool fp = (c->control & ARMV7M_CONTROL_FPCA) != 0u;
    const bool room = fp && (s || (c->nsacr & NSACR_CP10) != 0u);
    const bool callee = fp && s && (c->tz_fpccr & FPCCR_TS) != 0u;
    stack_t k = stack_of(c, s, thread, c->control & ARMV7M_CONTROL_SPSEL);
    const uint32_t sp = *stack_sp(c, &k);
    const uint32_t frame =
        (sp - 0x20u - (room ? 0x48u : 0u) - (callee ? 0x40u : 0u)) & ~7u;
    const uint32_t psr =
        (c->xpsr & ~((1u << 9) | (1u << 20))) | (((sp >> 2) & 1u) << 9) |
        ((s && (c->control & ARMV8M_CONTROL_SFPA) != 0u) ? 1u << 20 : 0u);
    const uint32_t words[8] = {c->r[0],  c->r[1],         c->r[2],   c->r[3],
                               c->r[12], c->r[ARMV7M_LR], return_pc, psr};

    for (uint32_t i = 0u; i < 8u; i++) {
        const uint32_t w = rising ? i : order[i];

        put(c, &k, frame + 4u * w, words[w]);
    }
    if (fp) {
        info_t x = {0};

        if (lspact(c)) {
            c->sfsr |= SFSR_LSERR;
            x = create(c, ARMV8M_EXC_SECUREFAULT, false, s);
        } else if (!room) {
            TZ_BK(c, true, cfsr) |= UFSR_NOCP;
            x = create(c, ARMV7M_EXC_USAGEFAULT, true, true);
        } else if ((c->tz_fpccr & FPCCR_LSPEN) != 0u) {
            reserve_fp(c, frame + 0x20u,
                       violates(c, s, k.process, frame + 0x20u));
        } else if (!k.stop) {
            const uint32_t no = cp10_refused(c, s, k.priv);

            if (no != 0u) {
                x = create(c, EXC(no), true, SECURE(no));
            }
            for (uint32_t i = 0u; i < FP_WORDS(callee) && no == 0u; i++) {
                if (!FP_HOLE(c, i)) {
                    put(c, &k, frame + 0x20u + 4u * i, *fp_word(c, i));
                }
            }
            if (no == 0u) {
                saved_fp(c, callee);
            }
        }
        k.x = merge(c, k.x, x);
    }
    if (EXC(k.x.orig) == ARMV7M_EXC_BUSFAULT &&
        (c->tz_ccr & CCR_BFHFNMIGN) != 0u && tz_neg(c, s)) {
        k.x = (info_t){0}; /* lock.py `nmi-stack-ign`; not r4 to r11's */
    }
    lower_sp(c, &k, frame);
    *er = TZ_ER_BASE | TZ_ER_DCRS | (s ? TZ_ER_S : 0u) |
          (fp ? 0u : TZ_ER_FTYPE) | (thread ? TZ_ER_MODE : 0u);
    return k.x;
}

/*
 * PushCalleeStack: r4 to r11, below the frame of Secure code that a
 * Non-secure handler is about to run over, and a word that says so, which
 * the return looks for.
 */
static info_t push_callee(armv7m_cpu_t *c, bool tail, uint32_t er)
{
    stack_t k = tail ? stack_of(c, true, (er & TZ_ER_MODE) != 0u,
                                er & TZ_ER_SPSEL)
                     : stack_of(c, true, !armv7m_handler_mode(c),
                                c->control & ARMV7M_CONTROL_SPSEL);
    const uint32_t frame = *stack_sp(c, &k) - 0x28u;

    put(c, &k, frame, TZ_SIGNATURE | ((er & TZ_ER_FTYPE) ? 1u : 0u));
    for (uint32_t i = 0u; i < 8u; i++) {
        put(c, &k, frame + 8u + 4u * i, c->r[4u + i]);
    }
    lower_sp(c, &k, frame);
    return k.x;
}

/* ------------------------------------------------------------------ */
/* Entry                                                               */
/* ------------------------------------------------------------------ */

/* Vector[]: a table the Non-secure state may not read, or that nothing
 * answers for, is a HardFault, and one the exception cannot survive. HFSR
 * says VECTTBL, and the M33's FORCED beside it, but for the NMI's own (lock.py
 * `nmi-vector`). */
static info_t vector(armv7m_cpu_t *c, uint32_t excn, uint32_t *out)
{
    const bool s = SECURE(excn);
    /* Not added: see armv7m_exc.c's exception_taken. */
    const uint32_t at = (TZ_BK(c, s, vtor) & ~0x7Fu) | (4u * EXC(excn));
    info_t x = {0};

    if (!s && !tz_attr(c, at, false, s).ns) {
        x = create(c, ARMV7M_EXC_HARDFAULT, true, true);
    } else if (emu_bus_read(c->bus, at, 4u, out) != EMU_FAULT_NONE) {
        x = create(c, ARMV7M_EXC_HARDFAULT, true, !TZ_BFHFNMINS(c));
    } else {
        return x;
    }
    *out = 0u;
    c->hfsr |= HFSR_VECTTBL |
               ((armv7m_is_v81(c) || EXC(excn) == ARMV7M_EXC_NMI) ? 0u
                                                                  : HFSR_FORCED);
    x.terminal = true;
    return x;
}

/* Where a branch that is not a return ends up: see pc_not_exc_return. */
static void branch(armv7m_cpu_t *c, uint32_t to)
{
    c->r[ARMV7M_PC] = to & ~1u;
    c->xpsr = (c->xpsr & ~ARMV7M_T) | ((to & 1u) ? ARMV7M_T : 0u);
    c->pc_not_exc_return = armv7m_is_exc_return(c, c->r[ARMV7M_PC]);
}

/* ActivateException, and the branch. */
static void activate(armv7m_cpu_t *c, uint32_t excn, uint32_t vec)
{
    if (SECURE(excn) != c->secure) {
        tz_bank_swap(c);
    }
    c->xpsr = armv7m_it_put((c->xpsr & ~ARMV7M_IPSR_MASK) | EXC(excn), 0u);
    c->control &=
        ~(ARMV7M_CONTROL_FPCA | ARMV8M_CONTROL_SFPA | ARMV7M_CONTROL_SPSEL);
    tz_active_put(c, excn, true);
    tz_pend(c, excn, false);
    c->excl_open = false;
    sp_load(c);
    branch(c, vec);
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.exceptions)) {
        armv7m_tu_exception(c, ARMV7M_TU_ENTER, EXC(excn));
    }
#endif
}

typedef enum { IGNORE_NONE, IGNORE_STACK, IGNORE_ALL } ignore_t;

/*
 * What to enter, on a frame just written for `excn`. A store's bus error is
 * imprecise on ARMv8.1-M, a frame's too: it has pended by the time the
 * vector is looked for, and may go first (tz.c `tz-stk`, `tz-two-wrong`).
 */
static uint32_t first_now(const armv7m_cpu_t *c, uint32_t excn)
{
    bool preempts;
    uint32_t first;

    if (!armv7m_is_v81(c)) {
        return excn;
    }
    first = tz_pending_exc(c, &preempts);
    return (first != 0u && outranks(c, first, excn)) ? first : excn;
}

/*
 * ExceptionTaken, on a frame that is there. `er` is the EXC_RETURN so far:
 * the state and mode of what was interrupted, and with `tail` the
 * exception that is being left. What the frame holds is cleared from the
 * registers before a Non-secure handler, whoever was interrupted (sys8.h
 * `v8-entry-regs`); a Secure one finds them as they were, which the manual
 * leaves open and the M33 does (tz.c `tz-ret-bits`). What r4 to r11 held of
 * Secure code goes before Non-secure code runs -- those alone if they could
 * not be pushed on the way in, and a Secure fault comes instead.
 */
static info_t taken(armv7m_cpu_t *c, uint32_t excn, bool tail, ignore_t ign,
                    uint32_t *er)
{
    const bool s = SECURE(excn);
    const bool from_ns = tail && (*er & TZ_ER_ES) == 0u;
    uint32_t vec = 0u;
    info_t x = {0};

    if ((*er & TZ_ER_S) != 0u && s) {
        if (from_ns) {
            *er &= ~TZ_ER_DCRS; /* pushed on the way there, and still are */
        }
    } else if ((*er & TZ_ER_S) != 0u) {
        if ((*er & TZ_ER_DCRS) != 0u && !from_ns) {
            x = push_callee(c, tail, *er);
        }
        *er |= TZ_ER_DCRS;
    }
    *er = (*er & ~(TZ_ER_SPSEL | TZ_ER_ES)) | (s ? TZ_ER_ES : 0u) |
          ((TZ_BK(c, s, control) & ARMV7M_CONTROL_SPSEL) ? TZ_ER_SPSEL : 0u);
    c->r[ARMV7M_LR] = *er;
    if ((!s || armv7m_is_v81(c)) &&
        (tail || x.exc == 0u || ign != IGNORE_NONE)) {
        c->r[0] = c->r[1] = c->r[2] = c->r[3] = c->r[12] = 0u;
        c->xpsr &= ~ARMV7M_APSR_MASK;
    }
    /* UNKNOWN to a Secure handler, once they are in the frame: the M33 has
     * cleared them, and the M55 not. */
    if ((*er & TZ_ER_S) != 0u &&
        (!s || ((*er & TZ_ER_DCRS) == 0u && !armv7m_is_v81(c)))) {
        memset(&c->r[4], 0, 8u * sizeof(c->r[0]));
    }
    if ((*er & (TZ_ER_S | TZ_ER_FTYPE)) == TZ_ER_S && !s && !lspact(c) &&
        !armv7m_is_v81(c)) {
        clear_fp(c, (c->tz_fpccr & FPCCR_TS) != 0u);
    }
    if (x.exc == 0u && ign == IGNORE_NONE && first_now(c, excn) != excn) {
        return taken(c, first_now(c, excn), true, ign, er);
    }
    if (x.exc == 0u || ign != IGNORE_NONE) {
        x = vector(c, excn, &vec);
    }
    if (x.exc == 0u || ign == IGNORE_ALL) {
        activate(c, excn, vec);
    }
    x.into = x.exc != 0u ? excn : 0u;
    return x;
}

/*
 * DerivedLateArrival: `x` went wrong on the way into `oe`. The fault goes
 * first if it outranks what was being entered, which stays pending, and
 * otherwise waits behind it -- unless it cannot: the core has then nowhere
 * to go, and stops in the exception it did not get into.
 */
static void late(armv7m_cpu_t *c, uint32_t oe, info_t x, uint32_t er,
                 uint32_t pc)
{
    while (x.exc != 0u) {
        const bool tail = x.into != 0u;

        oe = tail ? x.into : oe;
        if (outranks(c, x.exc, oe)) {
            oe = x.exc;
        } else if (x.terminal || x.lockup) {
            (void)taken(c, oe, tail, IGNORE_ALL, &er);
#if ARMV7M_TU
            armv7m_tu_stops_in(c);
#endif
            lockup(c, pc);
            return;
        }
        pend(c, x);
        oe = first_now(c, oe);
        x = taken(c, oe, tail, IGNORE_STACK, &er);
    }
}

/* ExceptionEntry. `excn` is pending, and preempts. */
bool tz_take(armv7m_cpu_t *c, uint32_t excn, uint32_t return_pc)
{
    uint32_t er;
    info_t x;

#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.exceptions)) {
        armv7m_tu_from(c, return_pc);
    }
#endif
    sp_save(c);
    x = push_stack(c, return_pc, &er);
    if (x.exc == 0u) {
        x = taken(c, excn, false, IGNORE_NONE, &er);
    }
    late(c, excn, x, er, return_pc);
    return c->state != EMU_STATE_HALTED;
}

/*
 * An instruction's exception: pended, and then the first of what is
 * pending taken, which may be another.
 */
void tz_raise(armv7m_cpu_t *c, armv7m_exc_t x, uint32_t pc)
{
    const bool s = c->secure;
    uint32_t excn;
    bool preempts;

    switch (x) {
    case ARMV7M_X_INVSTATE:
        /* Not from a place the state may not be at. */
        if (tz_attr(c, pc, true, s).ns == s) {
            c->sfsr |= s ? SFSR_INVTRAN : SFSR_INVEP;
            excn = ARMV8M_EXC_SECUREFAULT;
            break;
        }
        c->cfsr |= UFSR_INVSTATE;
        excn = tz_target(c, ARMV7M_EXC_USAGEFAULT, s);
        break;
    case ARMV7M_X_UNDEF:
        c->cfsr |= UFSR_UNDEFINSTR;
        excn = tz_target(c, ARMV7M_EXC_USAGEFAULT, s);
        break;
    case ARMV7M_X_NOCP:
        c->cfsr |= UFSR_NOCP;
        excn = tz_target(c, ARMV7M_EXC_USAGEFAULT, s);
        break;
    case ARMV7M_X_UNALIGNED:
        c->cfsr |= UFSR_UNALIGNED;
        excn = tz_target(c, ARMV7M_EXC_USAGEFAULT, s);
        break;
    case ARMV7M_X_DIVBYZERO:
        c->cfsr |= UFSR_DIVBYZERO;
        excn = tz_target(c, ARMV7M_EXC_USAGEFAULT, s);
        break;
    case ARMV7M_X_STKOF:
        c->cfsr |= UFSR_STKOF;
        excn = tz_target(c, ARMV7M_EXC_USAGEFAULT, s);
        break;
    case ARMV7M_X_MEMMANAGE:
        excn = tz_target(c, ARMV7M_EXC_MEMMANAGE, s);
        break;
    case ARMV7M_X_BUSFAULT:
        excn = tz_target(c, ARMV7M_EXC_BUSFAULT, s);
        break;
    case ARMV7M_X_SECURE:
        excn = ARMV8M_EXC_SECUREFAULT;
        break;
    case ARMV7M_X_SVC:
        excn = tz_target(c, ARMV7M_EXC_SVCALL, s);
        break;
    case ARMV7M_X_FORCED:
        excn = c->tz_exc;
        break;
    case ARMV7M_X_PENDED:
        excn = 0u;
        break;
#if ARMV7M_TU
    case ARMV7M_X_DEBUG: /* of the state's, or of the one DebugMonitor is for */
        excn = tz_target(c, armv7m_dbg_raised(c), s || TZ_SDME(c));
        break;
#endif
    default:
        lockup(c, pc);
        return;
    }
    if (excn != 0u) {
        const info_t i = create(c, EXC(excn), true, SECURE(excn));

        if (i.lockup) {
            lockup(c, pc);
            return;
        }
        pend(c, i);
    }
    c->r[ARMV7M_PC] = pc;
    excn = tz_pending_exc(c, &preempts);
    if (preempts) {
        (void)tz_take(c, excn, pc);
    }
}

/* ------------------------------------------------------------------ */
/* Return                                                              */
/* ------------------------------------------------------------------ */

/* DeActivate: see armv8m_exc.c. */
static void deactivate(armv7m_cpu_t *c, uint32_t excn)
{
    switch (raw_priority(c)) {
    case -1:
        excn = tz_target(c, ARMV7M_EXC_HARDFAULT, false);
        break;
    case -2:
        excn = tz_target(c, ARMV7M_EXC_NMI, false);
        break;
    case -3:
        excn = ARMV7M_EXC_HARDFAULT;
        break;
    default:
        TZ_BK(c, SECURE(excn), faultmask) = 0u;
        if (!tz_banked(EXC(excn)) &&
            tz_target(c, EXC(excn), SECURE(excn)) != excn) {
            return; /* there is one, and it is the other state's */
        }
        break;
    }
    tz_active_put(c, excn, false);
    /* A level-sensitive line still asserted pends again. */
    if (EXC(excn) >= ARMV7M_EXC_EXTERNAL && EXC(excn) < ARMV7M_NEXC &&
        bit_get(c->line, EXC(excn) - ARMV7M_EXC_EXTERNAL)) {
        tz_pend(c, excn, true);
    }
}

/* Whether something is to be taken rather than gone back. */
static bool another(const armv7m_cpu_t *c)
{
    bool preempts = false;

    if (c->pending_any) {
        (void)tz_pending_exc(c, &preempts);
    }
    return preempts;
}

/* TailChain to it, on the frame still there. */
static bool chain(armv7m_cpu_t *c, uint32_t er)
{
    const uint32_t pc = er;
    bool preempts;
    const uint32_t excn = tz_pending_exc(c, &preempts);

    if (preempts) {
        const info_t x = taken(c, excn, true, IGNORE_NONE, &er);

        late(c, excn, x, er, pc);
    }
    return preempts;
}

/* A return that failed, its frame not popped. */
static void return_fault(armv7m_cpu_t *c, info_t x, uint32_t er)
{
    if (!x.lockup) {
        pend(c, x);
    }
    if (!chain(c, er)) {
        sp_load(c);
        lockup(c, er);
    }
}

/*
 * PopStack, into the state the core is already in, and what stops it.
 *
 * The M33 reads the pc and xPSR first, before it looks whether something
 * else is to be taken: a frame it cannot read is a fault beside that one,
 * and the first of the two is entered (tz.c `tz-unstk-chain`) -- before the
 * signature is looked at, though it is below them (`tz-unstk-sig`). The
 * other registers are loaded as their words come, so that a handler entered
 * instead sees those which had. sp is not moved, nor r4 to r11 loaded,
 * until there is nothing left to go wrong; and FP registers that were
 * being loaded, or were about to be, are cleared, unless it is the unit
 * that is refused.
 *
 * The M55 has looked for something else before it comes here. It looks at
 * no word of the frame where the FP registers are another's (LSERR), has
 * loaded what of r4 to r11 came before a fault, and clears the FP registers
 * only if it is among theirs.
 */
static void pop_stack(armv7m_cpu_t *c, uint32_t er)
{
    const bool s = c->secure;
    const bool thread = (er & TZ_ER_MODE) != 0u;
    const bool fp = (er & TZ_ER_FTYPE) == 0u;
    const bool callee =
        s && ((er & TZ_ER_ES) == 0u || (er & TZ_ER_DCRS) == 0u);
    const bool all = s && (c->tz_fpccr & FPCCR_TS) != 0u;
    stack_t k = stack_of(c, s, thread, c->control & ARMV7M_CONTROL_SPSEL);
    const uint32_t low = *stack_sp(c, &k);
    const uint32_t at = low + (callee ? 0x28u : 0u);
    /* Not the registers of a frame that was never written. */
    const bool restore = fp && (c->fpccr & FPCCR_LSPACT) == 0u;
    const bool v81 = armv7m_is_v81(c);
    const bool lserr =
        fp && !s && (TZ_BK(c, true, fpccr) & FPCCR_LSPACT) != 0u;
    bool drop = !v81 && restore && cp10_no(c, s, k.priv) == 0u;
    bool has_psr;
    uint32_t r4[8];
    uint32_t w[8];

    if (v81 && lserr) {
        c->sfsr |= SFSR_LSERR;
        return_fault(c, create(c, ARMV8M_EXC_SECUREFAULT, false, s), er);
        return;
    }
    w[6] = get(c, &k, at + 0x18u);
    w[7] = get(c, &k, at + 0x1Cu);
    has_psr = !k.stop;
    if (!v81 && !k.stop && another(c)) {
        if (drop) {
            clear_fp(c, all);
        }
        (void)chain(c, er);
        return;
    }
    if (callee) {
        const uint32_t sig = get(c, &k, low);

        if (!k.stop &&
            sig != (TZ_SIGNATURE | ((er & TZ_ER_FTYPE) ? 1u : 0u))) {
            c->sfsr |= SFSR_INVIS;
            k.x = create(c, ARMV8M_EXC_SECUREFAULT, false, s);
            k.stop = true;
            has_psr = false;
        }
        for (uint32_t i = 0u; i < 8u; i++) {
            r4[i] = get(c, &k, low + 8u + 4u * i);
            if (v81 && !k.stop) {
                c->r[4u + i] = r4[i];
            }
        }
    }
    if (has_psr) {
        c->xpsr = (c->xpsr & ~ARMV7M_APSR_MASK) | (w[7] & ARMV7M_APSR_MASK);
    }
    for (uint32_t i = 0u; i < 6u; i++) {
        w[i] = get(c, &k, at + 4u * i);
        if (!k.stop && i < 5u) {
            c->r[i < 4u ? i : 12u] = w[i];
        }
        if (!k.stop && thread != ((w[7] & ARMV7M_IPSR_MASK) == 0u)) {
            /* With r0 loaded, by then: tz.c `tz-ret-bits`. */
            c->cfsr |= UFSR_INVPC;
            k.x = create(c, ARMV7M_EXC_USAGEFAULT, false, s);
            k.stop = true;
        }
    }
    if (lserr) {
        c->sfsr |= SFSR_LSERR;
        return_fault(
            c, merge(c, k.x, create(c, ARMV8M_EXC_SECUREFAULT, false, s)), er);
        return;
    }
    if (restore && !k.stop) {
        const uint32_t no = cp10_refused(c, s, k.priv);

        if (no != 0u) {
            k.stop = true;
            k.x = create(c, EXC(no), true, SECURE(no));
        }
        drop = no == 0u;
        for (uint32_t i = 0u; i < FP_WORDS(all) && !k.stop; i++) {
            if (!FP_HOLE(c, i)) {
                fp_put(c, i, get(c, &k, at + 0x20u + 4u * i));
            }
        }
    }
    if (k.stop) {
        if (drop) {
            clear_fp(c, all);
        }
        return_fault(c, k.x, er);
        return;
    }
    if (fp && !restore) {
        c->fpccr &= ~FPCCR_LSPACT; /* never saved: still in the registers */
    }
    c->control = (c->control & ~ARMV7M_CONTROL_FPCA) |
                 (fp ? ARMV7M_CONTROL_FPCA : 0u);
    if (s) {
        c->control = (c->control & ~ARMV8M_CONTROL_SFPA) |
                     ((w[7] & (1u << 20)) ? ARMV8M_CONTROL_SFPA : 0u);
    }
    if (callee) {
        memcpy(&c->r[4], r4, sizeof(r4));
    }
    *stack_sp(c, &k) = (at + 0x20u + (fp ? 0x48u : 0u) +
                        ((fp && all) ? 0x40u : 0u)) |
                       ((w[7] >> 7) & 4u);
    c->r[ARMV7M_LR] = w[5];
    /* APSR, IPSR and EPSR from the frame, its T whatever the pc's bit 0. */
    c->xpsr = w[7] & 0xFF0FFDFFu;
    c->r[ARMV7M_PC] = w[6] & ~1u;
    c->pc_not_exc_return = armv7m_is_exc_return(c, c->r[ARMV7M_PC]);
    sp_load(c);
    c->excl_open = false;
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.exceptions)) {
        armv7m_tu_exception(c, ARMV7M_TU_RETURN, c->xpsr & ARMV7M_IPSR_MASK);
    }
#endif
}

/* The value was put in the pc by something that only branches: an address
 * with no memory behind it, and the fetch says so. */
static X not_a_return(armv7m_cpu_t *c, uint32_t pc)
{
    uint16_t hw;

    c->pc_not_exc_return = false;
    return (c->xpsr & ARMV7M_T) == 0u ? armv7m_arm_state(c, pc)
                                      : tz_mem_fetch16(c, pc, &hw);
}

/* ExceptionReturn, ValidateExceptionReturn first. */
X tz_exc_return(armv7m_cpu_t *c, uint32_t excret)
{
    const uint32_t from = c->xpsr & ARMV7M_IPSR_MASK;
    uint32_t er = excret;
    bool es = (er & TZ_ER_ES) != 0u;
    info_t x = {0};
    bool inver;
    bool invpc;

    if (EMU_UNLIKELY(c->pc_not_exc_return)) {
        return not_a_return(c, excret);
    }
    sp_save(c);
    inver = (es && !c->secure) || (!es && (er & TZ_ER_DCRS) == 0u);
    if (es && !c->secure) {
        er &= ~TZ_ER_ES; /* it is the Non-secure exception that ends */
        es = false;
    }
    /* UNPREDICTABLE: bit 1 set is refused by the M33, and neither core
     * reads bits 23:7. */
    invpc = !inver && (((er & 2u) != 0u && !armv7m_is_v81(c)) ||
                       !tz_active_get(c, from | (es ? 0u : NS)));
    TZ_BK(c, es, control) =
        (TZ_BK(c, es, control) & ~ARMV7M_CONTROL_SPSEL) |
        ((er & TZ_ER_SPSEL) ? ARMV7M_CONTROL_SPSEL : 0u);
    deactivate(c, from | (es ? 0u : NS));
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.exceptions)) {
        armv7m_tu_exception(c, ARMV7M_TU_EXIT, from);
    }
#endif
    if (inver || invpc) {
        c->sfsr |= inver ? SFSR_INVER : 0u;
        c->cfsr |= invpc ? UFSR_INVPC : 0u;
        x = create(c, inver ? ARMV8M_EXC_SECUREFAULT : ARMV7M_EXC_USAGEFAULT,
                   false, c->secure);
        return_fault(c, x, er);
        return OK;
    }
    if ((c->tz_fpccr & FPCCR_CLRONRET) != 0u &&
        (c->control & ARMV7M_CONTROL_FPCA) != 0u) {
        if ((TZ_BK(c, true, fpccr) & FPCCR_LSPACT) != 0u) {
            c->sfsr |= SFSR_LSERR;
            return_fault(
                c, create(c, ARMV8M_EXC_SECUREFAULT, false, c->secure), er);
            return OK;
        }
        if (armv7m_is_v81(c)) {
            const uint32_t no = cp10_refused(c, es, true);

            if (no != 0u) {
                return_fault(c, create(c, EXC(no), true, SECURE(no)), er);
                return OK;
            }
        }
        clear_fp(c, false);
    }
    if (armv7m_is_v81(c) && another(c)) {
        (void)chain(c, er);
        return OK;
    }
    if (((er & TZ_ER_S) != 0u) != c->secure) {
        tz_bank_swap(c);
    }
    pop_stack(c, er);
    return OK;
}

/* ------------------------------------------------------------------ */
/* From one state to the other                                         */
/* ------------------------------------------------------------------ */

/*
 * SG. In Secure memory it is the way in, bit 0 of lr clear to say that the
 * way back is a BXNS -- and to Secure code that comes across one, an end
 * to an IT block. Anywhere else it is nothing at all.
 *
 * **On ARMv8.1-M Thread mode looks at the Secure stack on the way in**, and
 * is refused by what that word cannot be read for even where CCR.TRD, which
 * is what it looks for, is clear: whether Secure code was interrupted and
 * is still under a Non-secure handler, whose return would find the frame
 * written over.
 */
X tz_sg(armv7m_cpu_t *c, uint32_t pc)
{
    if (tz_attr(c, pc, true, c->secure).ns) {
        return OK;
    }
    if (!c->secure && armv7m_is_v81(c) && !armv7m_handler_mode(c)) {
        const stack_t k =
            stack_of(c, true, true,
                     TZ_BK(c, true, control) & ARMV7M_CONTROL_SPSEL);
        uint32_t v = 0u;
        const X x = tz_secure_word(c, *stack_sp(c, &k), k.priv, &v);

        if (x != OK) {
            return x;
        }
        if ((TZ_BK(c, true, ccr) & CCR_TRD) != 0u &&
            ((v & ~1u) == TZ_SIGNATURE || !k.process)) {
            c->sfsr |= SFSR_INVEP;
            return ARMV7M_X_SECURE;
        }
    }
    if (!c->secure) {
        c->r[ARMV7M_LR] &= ~1u;
        c->control &= ~ARMV8M_CONTROL_SFPA;
        tz_set_state(c, true);
    }
    c->xpsr = armv7m_it_put(c->xpsr, 0u);
    return OK;
}

void tz_bxns(armv7m_cpu_t *c, uint32_t target)
{
    c->control &= ~ARMV8M_CONTROL_SFPA;
    tz_set_state(c, false);
    branch(c, target | 1u);
}

/*
 * BLXNS: the return address and the exception number go on the Secure
 * stack, where the Non-secure state cannot see them, and lr and IPSR say
 * nothing of either. Past the limit neither of them is written.
 */
X tz_blxns(armv7m_cpu_t *c, uint32_t target, uint32_t next)
{
    const bool handler = armv7m_handler_mode(c);
    stack_t k = stack_of(c, true, !handler, c->control & ARMV7M_CONTROL_SPSEL);
    const uint32_t frame = c->r[ARMV7M_SP] - 8u;
    const uint32_t words[2] = {
        next | 1u,
        (c->xpsr & ARMV7M_IPSR_MASK) |
            ((c->control & ARMV8M_CONTROL_SFPA) ? 1u << 20 : 0u)};

    if (violates(c, true, k.process, frame)) {
        return ARMV7M_X_STKOF;
    }
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint32_t excn =
            frame_fault(c,
                        tz_frame_write(c, true, frame + 4u * i, words[i],
                                       k.priv, TZ_STACK),
                        true);

        if (excn != 0u) {
            return fault_of(c, excn);
        }
    }
    c->r[ARMV7M_SP] = frame;
    c->r[ARMV7M_LR] = ARMV8M_FNC_RETURN | 1u;
    if (handler) {
        c->xpsr = (c->xpsr & ~ARMV7M_IPSR_MASK) | 1u;
    }
    tz_bxns(c, target);
    return OK;
}

/* FunctionReturn: the other end of a BLXNS, whichever state it is in. */
X tz_function_return(armv7m_cpu_t *c)
{
    const uint32_t ipsr = c->xpsr & ARMV7M_IPSR_MASK;
    stack_t k = stack_of(c, true, ipsr == 0u,
                         TZ_BK(c, true, control) & ARMV7M_CONTROL_SPSEL);
    uint32_t w[2] = {0u, 0u};
    uint32_t to;

    sp_save(c);
    for (uint32_t i = 2u; i-- > 0u;) {
        const uint32_t excn = frame_fault(
            c, tz_frame_read(c, true, *stack_sp(c, &k) + 4u * i, &w[i], k.priv),
            true);

        if (excn != 0u) {
            return fault_of(c, excn);
        }
    }
    to = w[1] & ARMV7M_IPSR_MASK;
    if (ipsr > 1u || (ipsr == 0u) != (to == 0u)) {
        TZ_BK(c, true, cfsr) |= UFSR_INVPC;
        return fault_of(c, ARMV7M_EXC_USAGEFAULT);
    }
    *stack_sp(c, &k) += 8u;
    if (!c->secure) {
        tz_bank_swap(c);
    }
    c->control = (c->control & ~ARMV8M_CONTROL_SFPA) |
                 ((w[1] & (1u << 20)) ? ARMV8M_CONTROL_SFPA : 0u);
    c->xpsr = armv7m_it_put((c->xpsr & ~ARMV7M_IPSR_MASK) | to, 0u);
    sp_load(c);
    branch(c, w[0]);
    return OK;
}

/* ------------------------------------------------------------------ */
/* VLSTM and VLLDM                                                     */
/* ------------------------------------------------------------------ */

/*
 * Around a call into the Non-secure state: the whole FP context put aside,
 * lazily if it can be, and taken back. Nothing where the Secure state has
 * none (SFPA), and UNDEFINED outside it.
 */
bool tz_vlldm_vlstm(armv7m_cpu_t *c, uint16_t w0, uint16_t w1, X *x)
{
    const bool load = (w0 & 0x10u) != 0u;
    const bool all = (c->tz_fpccr & FPCCR_TS) != 0u;
    const bool priv = armv7m_privileged(c);
    const uint32_t rn = w0 & 15u;
    const uint32_t at = c->r[rn];
    uint32_t no;

    /* ARMv8.1-M's list goes up to D31, past the registers there are, and
     * the M55 looks at none of the bits that should be zero. */
    if (armv7m_is_v81(c)
            ? (w0 & 0xFFA0u) != 0xEC20u || (w1 & 0x0F00u) != 0x0A00u
            : (w0 & 0xFFE0u) != 0xEC20u || (w1 & 0xFF7Fu) != 0x0A00u) {
        return false;
    }
    *x = OK;
    if (!c->secure || rn == ARMV7M_PC) {
        *x = ARMV7M_X_UNDEF;
        return true;
    }
    if ((c->control & ARMV8M_CONTROL_SFPA) == 0u) {
        return true;
    }
    no = cp10_refused(c, true, priv);
    if (no != 0u) {
        *x = fault_of(c, no);
        return true;
    }
    if (load ? (c->fpccr & FPCCR_LSPACT) != 0u : lspact(c)) {
        if (load) {
            c->fpccr &= ~FPCCR_LSPACT;
            c->control |= ARMV7M_CONTROL_FPCA;
        } else {
            c->sfsr |= SFSR_LSERR;
            *x = ARMV7M_X_SECURE;
        }
        return true;
    }
    if ((at & 7u) != 0u) {
        *x = ARMV7M_X_UNALIGNED;
        return true;
    }
    if (!load && (c->tz_fpccr & FPCCR_LSPEN) != 0u) {
        reserve_fp(c, at, false);
        c->control &= ~ARMV7M_CONTROL_FPCA;
        return true;
    }
    for (uint32_t i = 0u; i < FP_WORDS(all); i++) {
        uint32_t v;

        if (FP_HOLE(c, i)) {
            continue;
        }
        v = *fp_word(c, i);
        *x = load ? armv7m_mem_read(c, at + 4u * i, 4u, false, &v)
                  : armv7m_mem_write(c, at + 4u * i, 4u, false, v);
        if (*x != OK) {
            if (load && armv7m_is_v81(c)) {
                clear_fp(c, all); /* and the M33 has those before it */
            }
            return true;
        }
        fp_put(c, i, v);
    }
    if (load) {
        c->control |= ARMV7M_CONTROL_FPCA;
    } else {
        saved_fp(c, all);
        c->control &= ~ARMV7M_CONTROL_FPCA;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* MRS and MSR                                                         */
/* ------------------------------------------------------------------ */

/*
 * MSR CONTROL. The FP bits are not the state's own: FPCA is refused to the
 * Non-secure one where NSACR keeps the unit from it, and SFPA, which only
 * the Secure one sees, takes an unprivileged write.
 */
void tz_write_control(armv7m_cpu_t *c, uint32_t v)
{
    uint32_t mask = c->secure ? ARMV8M_CONTROL_SFPA : 0u;

    if (armv7m_privileged(c)) {
        mask |= ARMV7M_CONTROL_NPRIV | ARMV7M_CONTROL_SPSEL;
        if (c->secure || (c->nsacr & NSACR_CP10) != 0u) {
            mask |= ARMV7M_CONTROL_FPCA;
        }
    }
    sp_save(c);
    c->control = (c->control & ~mask) | (v & mask);
    sp_load(c);
}

/* The Non-secure state's sp in this mode, for SP_NS. */
static bool ns_process(const armv7m_cpu_t *c)
{
    return !armv7m_handler_mode(c) &&
           (c->o.control & ARMV7M_CONTROL_SPSEL) != 0u;
}

uint32_t tz_mrs_ns(armv7m_cpu_t *c, uint32_t sysm)
{
    const bool priv = armv7m_privileged(c);

    if (!c->secure) {
        return 0u;
    }
    switch (sysm) {
    case 0x88u:
        return priv ? c->o.msp : 0u;
    case 0x89u:
        return priv ? c->o.psp : 0u;
    case 0x8Au:
        return priv ? c->o.msplim : 0u;
    case 0x8Bu:
        return priv ? c->o.psplim : 0u;
    case 0x90u:
        return priv ? c->o.primask : 0u;
    case 0x91u:
        return priv ? c->o.basepri : 0u;
    case 0x93u:
        return priv ? c->o.faultmask : 0u;
    case 0x94u:
        return c->o.control | (c->control & ARMV7M_CONTROL_FPCA);
    case 0x98u:
        return ns_process(c) ? c->o.psp : c->o.msp;
    default:
        return 0u;
    }
}

X tz_msr_ns(armv7m_cpu_t *c, uint32_t sysm, uint32_t v)
{
    if (!c->secure) {
        return OK;
    }
    if (sysm == 0x98u) {
        if (violates(c, false, ns_process(c), v)) {
            if (armv7m_is_v81(c)) { /* of the state whose sp it is */
                c->o.cfsr |= UFSR_STKOF;
                return fault_of(c, ARMV7M_EXC_USAGEFAULT | NS);
            }
            return ARMV7M_X_STKOF; /* ...or whose MSR, to the M33 */
        }
        *(ns_process(c) ? &c->o.psp : &c->o.msp) = v & ~3u;
        return OK;
    }
    if (!armv7m_privileged(c)) {
        return OK;
    }
    switch (sysm) {
    case 0x88u:
        c->o.msp = v & ~3u;
        break;
    case 0x89u:
        c->o.psp = v & ~3u;
        break;
    case 0x8Au:
        c->o.msplim = v & ~7u;
        break;
    case 0x8Bu:
        c->o.psplim = v & ~7u;
        break;
    case 0x90u:
        c->o.primask = v & 1u;
        break;
    case 0x91u:
        c->o.basepri = v & ARMV7M_PRIO_MASK;
        break;
    case 0x93u:
        if ((v & 1u) == 0u || tz_exec_priority(c) > -1) {
            c->o.faultmask = v & 1u;
        }
        break;
    case 0x94u:
        c->o.control = v & (ARMV7M_CONTROL_NPRIV | ARMV7M_CONTROL_SPSEL);
        c->control = (c->control & ~ARMV7M_CONTROL_FPCA) |
                     (v & ARMV7M_CONTROL_FPCA);
        break;
    default:
        break;
    }
    return OK;
}
