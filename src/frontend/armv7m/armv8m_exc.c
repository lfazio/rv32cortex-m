/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv8m_exc.c - where ARMv8-M Mainline's exceptions and MPU are not
 * ARMv7-M's: the frame's EXC_RETURN and the order it is pushed in, the
 * stack limits, faults that are precise where the M7's are not, the lazy
 * FP save, an MPU of base and limit, and TT.
 *
 * Written from the pseudocode of the ARMv8-M ARM (ARM DDI 0553B, chapter
 * E2: PushStack, ExceptionTaken, DerivedLateArrival, ExceptionReturn,
 * PopStack, PreserveFPState, TakePreserveFPException, MPUCheck, TTResp),
 * for a core without the Security Extension: one bank of everything, and
 * S, ES and DCRS of an EXC_RETURN the constants 0, 0 and 1. Where it
 * leaves a choice, the one made is the Cortex-M33's of an RP2350 in the
 * Non-secure state, asked by tests/armv7m-diff (sys.c, sys8.h).
 */

#include "armv7m_exc.h"
#include "armv8m_tz.h"

#include <string.h>

typedef armv7m_exc_t X;
#define OK ARMV7M_X_NONE

/* EXC_RETURN with FType, Mode and SPSEL clear: PREFIX, RES1, DCRS. */
#define EXC_RETURN_BASE 0xFFFFFFA0u
#define EXC_RETURN_FTYPE 0x10u /* a frame without the FP half */
#define EXC_RETURN_MODE 0x08u  /* to Thread mode */
#define EXC_RETURN_SPSEL 0x04u

/* ------------------------------------------------------------------ */
/* The MPU                                                             */
/* ------------------------------------------------------------------ */

/*
 * The region `addr` is in, or -1 for none, or -2 for more than one, which
 * is a fault rather than the higher number's (PMSAv7's rule). Base and
 * limit are both in 32-byte steps and both included.
 */
static int32_t region_of(const armv7m_cpu_t *c, uint32_t addr)
{
    int32_t r = -1;

    for (uint32_t i = 0u; i < ARMV7M_MPU_REGIONS; i++) {
        if ((c->mpu_rasr[i] & 1u) != 0u && addr >= (c->mpu_rbar[i] & ~0x1Fu) &&
            addr <= (c->mpu_rasr[i] | 0x1Fu)) {
            r = (r == -1) ? (int32_t)i : -2;
        }
    }
    return r;
}

/* The MPU is off, or says nothing here: the PPB, and priority -1 and
 * below unless HFNMIENA. The default map answers, whoever asks. */
static bool default_map(const armv7m_cpu_t *c, uint32_t addr)
{
    return (c->mpu_ctrl & MPU_CTRL_ENABLE) == 0u ||
           (addr >= 0xE0000000u && addr < 0xE0100000u) ||
           ((c->mpu_ctrl & MPU_CTRL_HFNMIENA) == 0u &&
            armv7m_exec_priority(c) < 0);
}

/* AP[2:1]: bit 0 lets unprivileged code in, bit 1 keeps writes out. */
static bool ap_permits(uint32_t rbar, bool priv, bool write)
{
    const uint32_t ap = (rbar >> 1) & 3u;

    return (priv || (ap & 1u) != 0u) && !(write && (ap & 2u) != 0u);
}

bool armv8m_mpu_permits(const armv7m_cpu_t *c, uint32_t addr, bool priv,
                        uint32_t acc)
{
    const bool fetch = acc == ARMV7M_ACC_FETCH;
    int32_t r;

    if (default_map(c, addr)) {
        return !(fetch && armv7m_default_xn(addr));
    }
    r = region_of(c, addr);
    if (r == -1) {
        return priv && (c->mpu_ctrl & MPU_CTRL_PRIVDEFENA) != 0u &&
               !(fetch && armv7m_default_xn(addr));
    }
    if (r < 0) {
        return false;
    }
    /* A region says XN for itself, or on ARMv8.1-M for privileged code
     * alone (RLAR.PXN), but nothing makes the system space executable. */
    if (fetch && ((c->mpu_rbar[r] & 1u) != 0u || addr >= 0xE0000000u ||
                  (priv && (c->mpu_rasr[r] & 0x10u) != 0u))) {
        return false;
    }
    return ap_permits(c->mpu_rbar[r], priv, acc == ARMV7M_ACC_WRITE);
}

#if ARMV7M_CORE_COUNT > 1
/*
 * Does the MPU call the address shareable? By its region's SH, or by the
 * memory it names, a device's always; and where no region speaks, memory is
 * its core's own.
 */
bool armv8m_shareable(const armv7m_cpu_t *c, uint32_t addr)
{
    const int32_t r = default_map(c, addr) ? -1 : region_of(c, addr);
    uint32_t attr;

    if (r < 0) {
        return addr >= 0x40000000u && (addr < 0x60000000u || addr >= 0xA0000000u);
    }
    attr = (c->mpu_rasr[r] >> 1) & 7u;
    attr = (c->mpu_mair[attr >> 2] >> (8u * (attr & 3u))) & 0xFFu;
    return (attr & 0xF0u) == 0u || (c->mpu_rbar[r] & (2u << 3)) != 0u;
}
#endif

/*
 * TT and TTT: may the address be read (bit 18) and written (bit 19), by
 * who asks or by unprivileged code, and which region it is in (bits 7:0,
 * valid with bit 16). Zero to unprivileged code, whatever it asks.
 */
uint32_t armv8m_tt(const armv7m_cpu_t *c, uint32_t addr, bool unpriv)
{
    int32_t r;

    if (!armv7m_privileged(c)) {
        return 0u;
    }
    if (default_map(c, addr)) {
        return 3u << 18;
    }
    r = region_of(c, addr);
    if (r == -1) {
        return (!unpriv && (c->mpu_ctrl & MPU_CTRL_PRIVDEFENA) != 0u)
                   ? 3u << 18
                   : 0u;
    }
    if (r < 0) {
        return 0u;
    }
    return (uint32_t)r | (1u << 16) |
           (ap_permits(c->mpu_rbar[r], !unpriv, false) ? 1u << 18 : 0u) |
           (ap_permits(c->mpu_rbar[r], !unpriv, true) ? 1u << 19 : 0u);
}

/* ------------------------------------------------------------------ */
/* The stack limits                                                    */
/* ------------------------------------------------------------------ */

/*
 * ViolatesSPLim, for the stack in use. CCR.STKOFHFNMIGN turns the limits
 * off at a negative priority and nowhere else.
 */
EMU_NOINLINE bool armv8m_below_limit(const armv7m_cpu_t *c, uint32_t v)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_below_limit(c, v);
    }
#endif
    if (v >= (active_bank(c) != 0u ? c->psplim : c->msplim)) {
        return false;
    }
    return (c->ccr & CCR_STKOFHFNMIGN) == 0u || armv7m_exec_priority(c) >= 0;
}

/* ------------------------------------------------------------------ */
/* Faults derived from an exception's own accesses                     */
/* ------------------------------------------------------------------ */

/* What went wrong in a frame, as the CFSR bits that say so. */
#define F_MM (MMFSR_MSTKERR | MMFSR_MUNSTKERR | MMFSR_MLSPERR)
#define F_BF (BFSR_STKERR | BFSR_UNSTKERR | BFSR_LSPERR)
#define F_UF (UFSR_STKOF | UFSR_NOCP)

static uint32_t fault_enable(uint32_t exc)
{
    switch (exc) {
    case ARMV7M_EXC_MEMMANAGE:
        return SHCSR_MEMFAULTENA;
    case ARMV7M_EXC_BUSFAULT:
        return SHCSR_BUSFAULTENA;
    default:
        return SHCSR_USGFAULTENA;
    }
}

/* Could `exc` be taken over the priority the core is at now? */
static bool can_take(const armv7m_cpu_t *c, uint32_t exc)
{
    return (exc == ARMV7M_EXC_HARDFAULT ||
            (c->shcsr & fault_enable(exc)) != 0u) &&
           group(c, exc_prio(c, exc)) < armv7m_exec_priority(c);
}

/* Does `a` go before `b`? The lower priority value, then the lower
 * number. */
static bool outranks(const armv7m_cpu_t *c, uint32_t a, uint32_t b)
{
    const int32_t pa = exc_prio(c, a);
    const int32_t pb = exc_prio(c, b);

    return pa < pb || (pa == pb && a < b);
}

/* ------------------------------------------------------------------ */
/* Entry                                                               */
/* ------------------------------------------------------------------ */

/*
 * One word of a frame. The first one refused, by the limit, the MPU or
 * the bus, is the last one sent (sys.c `stk-bus-straddle`: the pc is
 * past the end of RAM, and r0-r3 inside it are never written). On the M55
 * a bus error is any store's, imprecise: the frame goes on, the exception
 * is entered and the BusFault waits behind it (`stk-bus-*`).
 */
static bool stack_word(armv7m_cpu_t *c, uint32_t addr, uint32_t v, bool priv,
                       uint32_t *faults)
{
    if (armv8m_sp_refused(c, addr)) {
        return false; /* the frame is below the limit, and counted once */
    }
    if (!armv8m_mpu_permits(c, addr, priv, ARMV7M_ACC_WRITE)) {
        *faults |= MMFSR_MSTKERR;
        return false;
    }
    if (emu_bus_write(c->bus, addr, 4u, v) != EMU_FAULT_NONE) {
        if (armv7m_is_v81(c)) {
            pend_imprecise(c);
            return true;
        }
        *faults |= BFSR_STKERR;
        return false;
    }
    armv7m_wrote(c, addr);
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.data)) {
        armv7m_tu_access(c, addr, 4u, v, true);
    }
#endif
    return true;
}

/*
 * The FP half of a frame: S0 to S15, FPSCR, and on ARMv8.1-M VPR in the
 * word ARMv8-M leaves alone.
 */
#if ARMV81M_ANY
#define FP_WORDS(c) (armv7m_is_v81(c) ? 18u : 17u)
#define VPR_PUT(c, v)                    \
    do {                                 \
        if (armv7m_is_v81(c)) {          \
            (c)->vpr = (v) & 0xFFFFFFu;  \
        }                                \
    } while (0)

static uint32_t fp_word(const armv7m_cpu_t *c, uint32_t i)
{
    return i < 16u ? c->s[i] : i == 16u ? c->fpscr : c->vpr;
}
#else
#define FP_WORDS(c) 17u
#define VPR_PUT(c, v) ((void)0)

static uint32_t fp_word(const armv7m_cpu_t *c, uint32_t i)
{
    return i < 16u ? c->s[i] : c->fpscr;
}
#endif

/* InvalidateFPRegs, once they are in a frame: the manual has them UNKNOWN,
 * and on the M33 they are zero (tz.c `tz-fp`). The M55 was not asked. */
static void saved_fp(armv7m_cpu_t *c)
{
    if (!armv7m_is_v81(c)) {
        memset(c->s, 0, 16u * sizeof(c->s[0]));
        c->fpscr = 0u;
    }
}

/* UpdateFPCCR: where the FP half belongs, whose it is, and which faults
 * could be taken while it was reserved. */
static void reserve_fp(armv7m_cpu_t *c, uint32_t at)
{
    const uint32_t cleared = FPCCR_USER | FPCCR_THREAD | FPCCR_HFRDY |
                             FPCCR_MMRDY | FPCCR_BFRDY | FPCCR_MONRDY |
                             FPCCR_SPLIMVIOL | FPCCR_UFRDY;

    c->fpcar = at;
    c->fpccr = (c->fpccr & ~cleared) | FPCCR_LSPACT |
               (armv7m_privileged(c) ? 0u : FPCCR_USER) |
               (armv7m_handler_mode(c) ? 0u : FPCCR_THREAD) |
               (armv7m_exec_priority(c) > -1 ? FPCCR_HFRDY : 0u) |
               (can_take(c, ARMV7M_EXC_MEMMANAGE) ? FPCCR_MMRDY : 0u) |
               (can_take(c, ARMV7M_EXC_BUSFAULT) ? FPCCR_BFRDY : 0u) |
               (can_take(c, ARMV7M_EXC_USAGEFAULT) ? FPCCR_UFRDY : 0u) |
               ARMV7M_MONRDY(c) |
               (armv8m_sp_refused(c, at) ? FPCCR_SPLIMVIOL : 0u);
}

/*
 * PushStack, returning the faults as CFSR bits. The architecture leaves
 * the order of the words open and a refused frame shows it: the M33 sends
 * the pc and xPSR, then r0-r3, r12 and lr, then the FP half -- so a frame
 * across the limit leaves its top two words above it and nothing else
 * (sys8.h `v8-ent-straddle`), and one whose r0-r3 the MPU refuses the
 * same two (`v8-stk-mm-reverse`). The M55 sends them in their order, and
 * leaves nothing of either. sp goes to the limit when the frame is below
 * it.
 */
static uint32_t push_stack(armv7m_cpu_t *c, uint32_t return_pc)
{
    static const uint8_t order[8] = {6u, 7u, 0u, 1u, 2u, 3u, 4u, 5u};
    const bool fp = (c->control & ARMV7M_CONTROL_FPCA) != 0u;
    const bool priv = armv7m_privileged(c);
    const uint32_t sp = c->r[ARMV7M_SP];
    const uint32_t frame = (sp - (fp ? 0x68u : 0x20u)) & ~7u;
    const uint32_t xpsr = (c->xpsr & ~(1u << 9)) | (((sp >> 2) & 1u) << 9);
    const uint32_t words[8] = {c->r[0],  c->r[1],         c->r[2],   c->r[3],
                               c->r[12], c->r[ARMV7M_LR], return_pc, xpsr};
    uint32_t faults = armv8m_sp_refused(c, frame) ? UFSR_STKOF : 0u;
    bool ok = true;

    for (uint32_t i = 0u; i < 8u && ok; i++) {
        const uint32_t w = armv7m_is_v81(c) ? i : order[i];

        ok = stack_word(c, frame + 4u * w, words[w], priv, &faults);
    }
    if (fp && (c->fpccr & FPCCR_LSPEN) != 0u) {
        reserve_fp(c, frame + 0x20u);
    } else if (fp && ok && !cp10_on(c, priv)) {
        faults |= UFSR_NOCP; /* turned off since: sysret.h `fp-off-push` */
    } else if (fp && ok) {
        for (uint32_t i = 0u; i < FP_WORDS(c) && ok; i++) {
            ok = stack_word(c, frame + 0x20u + 4u * i, fp_word(c, i), priv,
                            &faults);
        }
        saved_fp(c);
    }
    c->r[ARMV7M_SP] = ((faults & UFSR_STKOF) == 0u) ? frame
                      : (active_bank(c) != 0u)      ? c->psplim
                                                    : c->msplim;
    sp_save(c);
    c->r[ARMV7M_LR] =
        EXC_RETURN_BASE | (fp ? 0u : EXC_RETURN_FTYPE) |
        (armv7m_handler_mode(c) ? 0u : EXC_RETURN_MODE) |
        ((c->control & ARMV7M_CONTROL_SPSEL) ? EXC_RETURN_SPSEL : 0u);
    return faults;
}

/*
 * Take an exception: push, then vector. Whatever the pushing raised is a
 * derived exception, escalated against the code interrupted and then
 * ranked against the original as two pending exceptions are; the winner
 * is entered on the frame as far as it got and the rest left pending --
 * the original included (sys.c `stk-*`, sys8.h `v8-ent-*`).
 */
bool armv8m_take(armv7m_cpu_t *c, uint32_t exc, uint32_t return_pc)
{
    static const struct {
        uint32_t bits;
        uint32_t exc;
    } derived[3] = {{F_MM, ARMV7M_EXC_MEMMANAGE},
                    {F_BF, ARMV7M_EXC_BUSFAULT},
                    {F_UF, ARMV7M_EXC_USAGEFAULT}};
    /* Asked before the push: the priority of what is interrupted. */
    const int32_t now = armv7m_exec_priority(c);
    uint32_t faults;

#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.exceptions)) {
        armv7m_tu_from(c, return_pc);
    }
#endif
    faults = push_stack(c, return_pc);
    c->cfsr |= faults;
    for (uint32_t i = 0u; i < 3u && faults != 0u; i++) {
        uint32_t d = derived[i].exc;

        if ((faults & derived[i].bits) == 0u) {
            continue;
        }
        if (!can_take(c, d)) {
            if (now <= -1) {
                if (d == ARMV7M_EXC_BUSFAULT && (c->ccr & CCR_BFHFNMIGN) != 0u) {
                    continue; /* lock.py `nmi-stack-ign` */
                }
                stop_in(c, exc, return_pc);
                return false;
            }
            c->hfsr |= HFSR_FORCED;
            d = ARMV7M_EXC_HARDFAULT;
        }
        if (d == exc) {
            continue;
        }
        if (outranks(c, d, exc)) {
            armv7m_set_pending(c, exc, true);
            exc = d;
        } else {
            armv7m_set_pending(c, d, true);
        }
    }
    return vector_to(c, exc, return_pc);
}

/* ------------------------------------------------------------------ */
/* The lazy FP save                                                    */
/* ------------------------------------------------------------------ */

/*
 * PreserveFPState and TakePreserveFPException: the FP half an exception
 * entry reserved, saved when the handler's first FP instruction runs
 * (sys.c `lazy-*`, sys8.h `v8-lazy-*`).
 *
 * Which exception a refusal is comes from the reservation -- MMRDY or
 * BFRDY, or a HardFault (FORCED) without -- and whether it is taken from
 * now: if it can preempt, at the FP instruction, which has not executed,
 * with LSPACT still set for a retry; if not, it pends and the instruction
 * goes on, the save given up. Reserved at a priority where no HardFault
 * could be taken, it is a lockup. A frame that broke the stack's limit is
 * not saved at all. The M55's bus errors are imprecise here too, the save
 * carried on past them (`lazy-bus*`).
 */
EMU_NOINLINE armv7m_exc_t armv8m_fp_lazy_save(armv7m_cpu_t *c)
{
    const bool priv = (c->fpccr & FPCCR_USER) == 0u;
    const bool hfrdy = (c->fpccr & FPCCR_HFRDY) != 0u;
    const bool mpu = hfrdy || (c->mpu_ctrl & MPU_CTRL_HFNMIENA) != 0u;
    const uint32_t words =
        (c->fpccr & FPCCR_SPLIMVIOL) != 0u ? 0u : FP_WORDS(c);
    uint32_t faults = 0u;

    for (uint32_t i = 0u; i < words; i++) {
        const uint32_t addr = c->fpcar + 4u * i;

        if (mpu && !armv8m_mpu_permits(c, addr, priv, ARMV7M_ACC_WRITE)) {
            faults |= MMFSR_MLSPERR;
            break;
        }
        if (emu_bus_write(c->bus, addr, 4u, fp_word(c, i)) != EMU_FAULT_NONE) {
            if (armv7m_is_v81(c)) {
                pend_imprecise(c);
                c->imprecise = true;
                continue;
            }
            faults |= BFSR_LSPERR;
            break;
        }
        armv7m_wrote(c, addr);
#if ARMV7M_TU
        if (EMU_UNLIKELY(c->tu.data)) {
            armv7m_tu_access(c, addr, 4u, fp_word(c, i), true);
        }
#endif
    }
    if (faults != 0u) {
        const bool mm = (faults & MMFSR_MLSPERR) != 0u;
        const bool escalate =
            (c->fpccr & (mm ? FPCCR_MMRDY : FPCCR_BFRDY)) == 0u;
        const uint32_t exc = escalate ? ARMV7M_EXC_HARDFAULT
                             : mm     ? ARMV7M_EXC_MEMMANAGE
                                      : ARMV7M_EXC_BUSFAULT;

        c->cfsr |= faults;
        if (!can_take(c, exc) && !hfrdy) {
            return ARMV7M_X_LOCKUP;
        }
        if (escalate) {
            c->hfsr |= HFSR_FORCED;
        }
        if (can_take(c, exc)) {
            return escalate ? ARMV7M_X_HARDFAULT
                   : mm     ? ARMV7M_X_MEMMANAGE
                            : ARMV7M_X_BUSFAULT;
        }
        armv7m_set_pending(c, exc, true);
    }
    saved_fp(c);
    c->fpccr &= ~FPCCR_LSPACT;
    return OK;
}

/* ------------------------------------------------------------------ */
/* Return                                                              */
/* ------------------------------------------------------------------ */

/*
 * DeActivate: at a negative priority it is the NMI or the HardFault that
 * ends, whatever IPSR says -- so a handler returning through a corrupted
 * one cannot leave the core there -- and FAULTMASK is cleared by the
 * return from anything else.
 */
static void deactivate(armv7m_cpu_t *c, uint32_t exc)
{
    if (bit_get(c->active, ARMV7M_EXC_NMI)) {
        bit_put(c->active, ARMV7M_EXC_NMI, false);
        return;
    }
    if (bit_get(c->active, ARMV7M_EXC_HARDFAULT)) {
        bit_put(c->active, ARMV7M_EXC_HARDFAULT, false);
        return;
    }
    bit_put(c->active, exc, false);
    c->faultmask = 0u;
    /* A level-sensitive line still asserted pends again. */
    if (exc >= ARMV7M_EXC_EXTERNAL &&
        bit_get(c->line, exc - ARMV7M_EXC_EXTERNAL)) {
        pending_put(c, exc, true);
    }
}

/*
 * A return that stops, on the frame it did not pop: the fault is pended,
 * escalated as any is, and what goes first of all that is pending is
 * tail-chained to -- which may be something else (`unstk-chain-*`).
 */
static void return_stops(armv7m_cpu_t *c, uint32_t exc, uint32_t excret)
{
    if (can_take(c, exc)) {
        armv7m_set_pending(c, exc, true);
    } else if (armv7m_exec_priority(c) > -1) {
        c->hfsr |= HFSR_FORCED;
        armv7m_set_pending(c, ARMV7M_EXC_HARDFAULT, true);
    }
    if (!tail_chain(c, excret)) {
        lockup(c, excret);
    }
}

/* INVPC, from a return that is not one. */
static void invalid_return(armv7m_cpu_t *c, uint32_t excret)
{
    c->cfsr |= UFSR_INVPC;
    return_stops(c, ARMV7M_EXC_USAGEFAULT, excret);
}

/* Registers a return was loading, or was about to. */
static void drop_fp(armv7m_cpu_t *c)
{
    memset(c->s, 0, 16u * sizeof(c->s[0]));
    c->fpscr = 0u;
    VPR_PUT(c, 0u);
}

/*
 * PopStack. The words are checked with the privilege of the code being
 * returned to, and any fault -- an access's, or an xPSR that says a mode
 * the EXC_RETURN does not -- is a tail-chain from here: the frame left in
 * place, sp not moved, EXC_RETURN still in LR for a handler that mends
 * what is wrong and returns through it (sys.c `unstk-*`, sys8.h
 * `v8-invpc-*`, sysret.h `unstk-regs-*`).
 *
 * The pc and xPSR come first. The M33 has them before it looks for
 * something to tail-chain to, where the M55 looks first
 * (armv8m_exc_return), so a frame that cannot be read faults beside what
 * was pending. FP registers that were to be loaded are cleared by the M33
 * wherever it stopped, and by the M55 if it had begun on them; not when it
 * is the unit that is off.
 */
static void pop_stack(armv7m_cpu_t *c, uint32_t excret)
{
    const bool to_thread = (excret & EXC_RETURN_MODE) != 0u;
    const bool process = to_thread && (excret & EXC_RETURN_SPSEL) != 0u;
    const bool fp = (excret & EXC_RETURN_FTYPE) == 0u;
    const bool priv = !to_thread || (c->control & ARMV7M_CONTROL_NPRIV) == 0u;
    const uint32_t frame = process ? c->psp : c->msp;
    const bool restore = fp && (c->fpccr & FPCCR_LSPACT) == 0u;
    const bool on = cp10_on(c, priv);
    const bool m33 = !armv7m_is_v81(c);
    bool drop = m33 && restore && on;
    uint32_t w[8];
    uint32_t s[18];
    bool ok = pop_word(c, frame + 0x18u, &w[6], priv) &&
              pop_word(c, frame + 0x1Cu, &w[7], priv);

    if (m33 && ok && c->pending_any && tail_chain(c, excret)) {
        if (drop) {
            drop_fp(c);
        }
        return;
    }
    if (ok && to_thread != ((w[7] & ARMV7M_IPSR_MASK) == 0u)) {
        if (drop) {
            drop_fp(c);
        }
        invalid_return(c, excret);
        return;
    }
    for (uint32_t i = 0u; i < 6u && ok; i++) {
        ok = pop_word(c, frame + 4u * i, &w[i], priv);
    }
    if (ok && restore && !on) {
        c->cfsr |= UFSR_NOCP;
        return_stops(c, ARMV7M_EXC_USAGEFAULT, excret);
        return;
    }
    drop = drop || (ok && restore);
    for (uint32_t i = 0u; i < FP_WORDS(c) && ok && restore; i++) {
        ok = pop_word(c, frame + 0x20u + 4u * i, &s[i], priv);
    }
    if (!ok) {
        if (drop) {
            drop_fp(c);
        }
        return_stops(c,
                     (c->cfsr & MMFSR_MUNSTKERR) != 0u ? ARMV7M_EXC_MEMMANAGE
                                                       : ARMV7M_EXC_BUSFAULT,
                     excret);
        return;
    }
    if (restore) {
        memcpy(c->s, s, 16u * sizeof(s[0]));
        c->fpscr = s[16] & (m33 ? ARMV7M_FPSCR_WRITABLE : ARMV81M_FPSCR_WRITABLE);
        VPR_PUT(c, s[17]);
    } else if (fp) {
        c->fpccr &= ~FPCCR_LSPACT; /* never saved: still in the registers */
    }
    c->control = (c->control & ~ARMV7M_CONTROL_FPCA) |
                 (fp ? ARMV7M_CONTROL_FPCA : 0u);
    if (process) {
        c->psp = (frame + (fp ? 0x68u : 0x20u)) | ((w[7] >> 7) & 4u);
    } else {
        c->msp = (frame + (fp ? 0x68u : 0x20u)) | ((w[7] >> 7) & 4u);
    }
    memcpy(c->r, w, 4u * sizeof(w[0]));
    c->r[12] = w[4];
    c->r[ARMV7M_LR] = w[5];
    c->r[ARMV7M_PC] = w[6] & ~1u;
    c->pc_not_exc_return = armv7m_is_exc_return(c, c->r[ARMV7M_PC]);
    /* APSR, IPSR and EPSR from the frame; bit 9 was only the aligner. */
    c->xpsr = w[7] & 0xFF0FFDFFu;
    sp_load(c);
    c->excl_open = false;
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.exceptions)) {
        armv7m_tu_exception(c, ARMV7M_TU_RETURN, c->xpsr & ARMV7M_IPSR_MASK);
    }
#endif
}

armv7m_exc_t armv8m_exc_return(armv7m_cpu_t *c, uint32_t excret)
{
    const uint32_t from = c->xpsr & ARMV7M_IPSR_MASK;
    /* S and ES clear and DCRS set; bit 1 is reserved, and so are bits 23:7,
     * which the M33 does not read (tz.c `tz-ret-bits`). Anything else is
     * UNPREDICTABLE on a core without the Security Extension. */
    const uint32_t free =
        EXC_RETURN_FTYPE | EXC_RETURN_MODE | EXC_RETURN_SPSEL |
        (armv7m_is_v81(c) ? 0u : 0x00FFFF80u);
    const bool valid = (excret & ~free) == (EXC_RETURN_BASE & ~free) &&
                       bit_get(c->active, from);

    sp_save(c);
    c->control = (c->control & ~ARMV7M_CONTROL_SPSEL) |
                 ((excret & EXC_RETURN_SPSEL) ? ARMV7M_CONTROL_SPSEL : 0u);
    deactivate(c, from);
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.exceptions)) {
        armv7m_tu_exception(c, ARMV7M_TU_EXIT, from);
    }
#endif
    if (!valid) {
        invalid_return(c, excret);
        return OK;
    }
    if ((c->fpccr & FPCCR_CLRONRET) != 0u &&
        (c->control & ARMV7M_CONTROL_FPCA) != 0u) {
        memset(c->s, 0, 16u * sizeof(c->s[0]));
        c->fpscr = 0u;
        VPR_PUT(c, 0u);
    }
    if (armv7m_is_v81(c) && EMU_UNLIKELY(c->pending_any) &&
        tail_chain(c, excret)) {
        return OK;
    }
    pop_stack(c, excret);
    return OK;
}
