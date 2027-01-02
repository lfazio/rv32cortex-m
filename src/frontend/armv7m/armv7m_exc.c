/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_exc.c - the ARMv7-M exception model, the two stacks, and the
 * memory path every access takes: MPU, then bus. What ARMv8-M does
 * otherwise -- entry, return, the lazy FP save, the MPU -- is in
 * armv8m_exc.c, called from here.
 *
 * Written from the ARM ARM's own pseudocode (B1.5) rather than from a
 * description of it -- ExecutionPriority, PushStack, ExceptionTaken,
 * ExceptionReturn, PopStack and DeActivate each have a function here of
 * the same shape. The priority rules are where a paraphrase goes wrong:
 * FAULTMASK, PRIMASK and BASEPRI do not *gate* exceptions, they raise the
 * execution priority, and escalation to HardFault is nothing more than
 * a synchronous fault discovering it cannot preempt.
 */

#include "armv7m_exc.h"
#include "armv7m_mp.h"
#include "armv81m_pmu.h"
#include "armv8m_tz.h"

#include <string.h>

typedef armv7m_exc_t X;
#define OK ARMV7M_X_NONE

/* ------------------------------------------------------------------ */
/* Bitmaps                                                             */
/* ------------------------------------------------------------------ */

/*
 * What another core left for this one is pending too, unread. It writes
 * `mail` and then `pending_any`, and this one the other way about, so that
 * one of the two sees it.
 */
static void pending_mail(armv7m_cpu_t *c)
{
#if ARMV7M_CORE_COUNT > 1
    if (c->mp) {
        armv7m_fence_all(c);
        if (__atomic_load_n(&c->mail, __ATOMIC_RELAXED)) {
            c->pending_any = true;
        }
    }
#else
    (void)c;
#endif
}

/*
 * Every write of `pending` comes through here, so that `pending_any`
 * follows it: recomputed from all the words rather than adjusted, so
 * that it cannot drift from them however the bits change.
 */
A7_SHARED void pending_put(armv7m_cpu_t *c, uint32_t exc, bool on)
{
#if ARMV8M_TZ_ANY
    uint32_t any = c->pending_ns;
#else
    uint32_t any = 0u;
#endif

    bit_put(c->pending, exc, on);
    for (uint32_t w = 0u; w < ARMV7M_NEXC_WORDS; w++) {
        any |= c->pending[w];
    }
    c->pending_any = any != 0u;
    pending_mail(c);
}

/*
 * Pending, and none of it enabled: nobody asks again before a write of the
 * System Control Space, which is what enables one, or another arrives. An
 * interrupt left pending behind a disabled line -- a core's FIFO is, out of
 * the boot ROM -- had every instruction ask, and the interpreter at half its
 * speed.
 */
static uint32_t none_enabled(const armv7m_cpu_t *cc)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)(uintptr_t)cc;

    c->pending_any = false;
    pending_mail(c);
    return 0u;
}

/*
 * With the Security Extension these three are asked by the state in use
 * about its own exceptions; armv8m_tz.c has the other's.
 */
#if ARMV8M_TZ_ANY
static uint32_t own(const armv7m_cpu_t *c, uint32_t exc)
{
    return (!c->secure && tz_banked(exc)) ? exc | ARMV8M_EXC_NS : exc;
}
#endif

bool armv7m_is_pending(const armv7m_cpu_t *c, uint32_t exc)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_pending_get(c, own(c, exc));
    }
#endif
    return exc < ARMV7M_NEXC && bit_get(c->pending, exc);
}

bool armv7m_is_active(const armv7m_cpu_t *c, uint32_t exc)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_active_get(c, own(c, exc));
    }
#endif
    return exc < ARMV7M_NEXC && bit_get(c->active, exc);
}

void armv7m_set_pending(armv7m_cpu_t *c, uint32_t exc, bool on)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        tz_pend(c, own(c, exc), on);
        return;
    }
#endif
    if (exc >= 2u && exc < ARMV7M_NEXC) {
        pending_put(c, exc, on);
        if (on) {
            c->irq_maybe = true;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Reset                                                               */
/* ------------------------------------------------------------------ */

/*
 * The architectural reset values, and the F746's where the architecture
 * leaves a choice: CCR.STKALIGN set, the FPU's automatic and lazy state
 * preservation both on.
 */
void armv7m_reset_state(armv7m_cpu_t *c)
{
#if ARMV7M_TU
    const bool again = c->reset_by != NULL;

    if (again && armv7m_has_tu(c)) {
        armv7m_tu_sleeps(c);
    }
#endif
    memset(c->r, 0, sizeof(c->r));
    c->xpsr = ARMV7M_T;
    c->msp = 0u;
    c->psp = 0u;
    c->control = 0u;
    c->primask = 0u;
    c->faultmask = 0u;
    c->basepri = 0u;
    memset(c->pending, 0, sizeof(c->pending));
    c->pending_any = false;
    memset(c->active, 0, sizeof(c->active));
    memset(c->enabled, 0, sizeof(c->enabled));
    memset(c->prio, 0, sizeof(c->prio));
    memset(c->line, 0, sizeof(c->line));
    c->prigroup = 0u;
    c->scr = 0u;
    /* STKALIGN and BP read as one and ignore writes on the M7: 0x00040200. */
    c->ccr = CCR_STKALIGN | (armv7m_is_v8(c) ? CCR_NONBASETHRDENA : CCR_BP);
    if (armv7m_is_v6(c)) { /* the two it has, and neither can be written */
        c->ccr = CCR_STKALIGN | CCR_UNALIGN_TRP;
    }
    c->shcsr = 0u;
    c->cfsr = 0u;
    c->hfsr = 0u;
    c->far = 0u;
    c->cpacr = 0u;
    c->systick_ctrl = 0u;
    c->systick_reload = 0u;
    c->systick_value = 0u;
    c->systick_countflag = false;
    c->mpu_ctrl = 0u;
    c->mpu_rnr = 0u;
    memset(c->mpu_rbar, 0, sizeof(c->mpu_rbar));
    memset(c->mpu_rasr, 0, sizeof(c->mpu_rasr));
    c->excl_open = false;
    c->excl_addr = 0u;
    memset(c->s, 0, sizeof(c->s));
    c->fpscr = 0u;
    c->fpccr = FPCCR_ASPEN | FPCCR_LSPEN;
    c->fpcar = 0u;
    c->fpdscr = 0u;
    c->faulted = false;
    c->lockup = false;
    c->pc_not_exc_return = false;
    c->reset_by = NULL;
    c->fault_pc = 0u;
    c->fault_insn = 0u;
#if ARMV8M_ANY
    c->msplim = 0u;
    c->psplim = 0u;
    memset(c->mpu_mair, 0, sizeof(c->mpu_mair));
    c->actlr = 0u;
    if (armv7m_is_v8(c)) {
        c->r[ARMV7M_LR] = 0xFFFFFFFFu; /* "an illegal exception return" */
    }
#endif
#if ARMV81M_ANY
    c->vpr = 0u;
    if (armv7m_is_v81(c)) { /* LTPSIZE 4: no tail predication */
        c->fpscr = 0x00040000u;
        c->fpdscr = 0x00040000u;
    }
#endif
#if ARMV7M_TU
    /* A power-on's alone: what SYSRESETREQ finds in DEMCR.TRCENA, the DWT,
     * the ITM, the TPIU and the ETM it leaves there, and CYCCNT counts on
     * (reset.c, which an F746 answered). */
    if (armv7m_has_tu(c)) {
        armv7m_dbg_reset(c, !again);
    }
    if (!again && armv7m_has_tu(c)) {
        armv7m_tu_reset(c);
    } else if (armv7m_has_tu(c)) {
        armv7m_tu_look(c);
    }
#if ARMV81M_PMU
    if (again && armv7m_is_v81(c)) {
        armv81m_pmu_reset_again();
    }
#endif
#endif
#if ARMV6M_MTB
    if (armv7m_is_v6(c)) {
        armv6m_mtb_reset(c);
    }
#endif
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        tz_reset(c);
    } else { /* one state, and all of memory open to it */
        c->win_lo = 0u;
        c->win_span = 0xFFFFFFFFu;
        c->win_f_lo = 0u;
        c->win_f_span = 0xFFFFFFFFu;
    }
#endif
}

/* ------------------------------------------------------------------ */
/* The two stack pointers                                              */
/* ------------------------------------------------------------------ */

/* Put r[13] back into its bank before anything changes which bank it is. */
A7_SHARED void sp_save(armv7m_cpu_t *c)
{
    if (active_bank(c) != 0u) {
        c->psp = c->r[ARMV7M_SP];
    } else {
        c->msp = c->r[ARMV7M_SP];
    }
}

A7_SHARED void sp_load(armv7m_cpu_t *c)
{
    c->r[ARMV7M_SP] = (active_bank(c) != 0u) ? c->psp : c->msp;
}

uint32_t armv7m_get_sp(const armv7m_cpu_t *c, uint32_t which)
{
    if (which > 1u) {
        return 0u;
    }
    if (which == active_bank(c)) {
        return c->r[ARMV7M_SP];
    }
    return (which != 0u) ? c->psp : c->msp;
}

void armv7m_set_sp(armv7m_cpu_t *c, uint32_t which, uint32_t v)
{
    /* SP bits [1:0] read as zero and ignore writes. */
    v &= ~3u;
    if (which > 1u) {
        return;
    }
    if (which == active_bank(c)) {
        c->r[ARMV7M_SP] = v;
    }
    if (which != 0u) {
        c->psp = v;
    } else {
        c->msp = v;
    }
}

void armv7m_write_control(armv7m_cpu_t *c, uint32_t v)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        tz_write_control(c, v);
        return;
    }
#endif
    sp_save(c);
    c->control = (c->control & ~ARMV7M_CONTROL_NPRIV) | (v & ARMV7M_CONTROL_NPRIV);
    /* In Handler mode ARMv8-M takes SPSEL too, and shows it: the main stack
     * stays the one in use, and a nested exception's EXC_RETURN has the bit
     * (sys8.h `v8-core-regs`). */
    if (!armv7m_handler_mode(c) || armv7m_is_v8(c)) {
        c->control =
            (c->control & ~ARMV7M_CONTROL_SPSEL) | (v & ARMV7M_CONTROL_SPSEL);
    }
    c->control = (c->control & ~ARMV7M_CONTROL_FPCA) | (v & ARMV7M_CONTROL_FPCA);
    sp_load(c);
}

/* ------------------------------------------------------------------ */
/* Priorities                                                          */
/* ------------------------------------------------------------------ */

A7_SHARED int32_t exc_prio(const armv7m_cpu_t *c, uint32_t exc)
{
    switch (exc) {
    case ARMV7M_EXC_RESET:
        return -3;
    case ARMV7M_EXC_NMI:
        return -2;
    case ARMV7M_EXC_HARDFAULT:
        return -1;
    default:
        return c->prio[exc];
    }
}

/* The group priority: the subpriority bits PRIGROUP selects, cleared. */
A7_SHARED int32_t group(const armv7m_cpu_t *c, int32_t p)
{
    const int32_t groupvalue = 2 << c->prigroup;

    if (p < 0) {
        return p;
    }
    return p - (p % groupvalue);
}

int32_t armv7m_exec_priority(const armv7m_cpu_t *c)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_exec_priority(c);
    }
#endif
    int32_t highest = 256;
    int32_t boosted = 256;

    for (uint32_t w = 0u; w < ARMV7M_NEXC_WORDS; w++) {
        uint32_t bits = c->active[w];

        while (bits != 0u) {
            const uint32_t exc = w * 32u + (uint32_t)__builtin_ctz(bits);
            const int32_t p = exc_prio(c, exc);

            bits &= bits - 1u;
            if (p < highest) {
                highest = p;
            }
        }
    }
    highest = group(c, highest);
    if ((c->basepri & ARMV7M_PRIO_MASK) != 0u) {
        boosted = group(c, (int32_t)(c->basepri & ARMV7M_PRIO_MASK));
    }
    if (c->primask != 0u) {
        boosted = 0;
    }
    if (c->faultmask != 0u) {
        boosted = -1;
    }
    return (boosted < highest) ? boosted : highest;
}

/*
 * Which pending exceptions may be taken, as a mask over the word: the
 * system exceptions always, an external line only while it is enabled.
 * The enable bits are numbered by interrupt and the pending bits by
 * exception, sixteen apart, so a word of one straddles two of the other.
 */
static uint32_t takeable(const armv7m_cpu_t *c, uint32_t w)
{
    const uint32_t nbank = ARMV7M_NIRQ / 32u;
    const uint32_t lo = (w >= 1u && w - 1u < nbank) ? c->enabled[w - 1u] >> 16 : 0u;
    const uint32_t hi = (w < nbank) ? c->enabled[w] << 16 : 0u;

    /* A fault pending while SHCSR has it disabled waits (sys.c
     * `lazy-mm-off-at-save`): MemManage, BusFault, UsageFault. */
    const uint32_t off = (~c->shcsr >> 12) & 0x70u;

    return (w == 0u) ? ((0xFFFFu & ~off) | hi) : (lo | hi);
}

/*
 * The pending exception that would be taken next, and whether it can
 * preempt what is running now. Priority first, then the lower exception
 * number -- which is also how equal-priority interrupts are ordered on
 * the board.
 *
 * It runs before every instruction while `pending_any` is set, which one
 * that is enabled and masked keeps so, and nothing else (none_enabled).
 */
uint32_t armv7m_pending_exc(const armv7m_cpu_t *c, bool *preempts)
{
    ARMV7M_READ_MAIL((armv7m_cpu_t *)(uintptr_t)c);
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        const uint32_t exc = tz_pending_exc(c, preempts);

        return exc != 0u ? exc : none_enabled(c);
    }
#endif
    uint32_t best = 0u;
    int32_t best_p = 0x7FFFFFFF;

    *preempts = false;
    for (uint32_t w = 0u; w < ARMV7M_NEXC_WORDS; w++) {
        uint32_t bits = c->pending[w] & takeable(c, w);

        while (bits != 0u) {
            const uint32_t exc = w * 32u + (uint32_t)__builtin_ctz(bits);
            const int32_t p = exc_prio(c, exc);

            bits &= bits - 1u;
            if (p < best_p) {
                best_p = p;
                best = exc;
            }
        }
    }
    if (best == 0u) {
        return none_enabled(c);
    }
    *preempts = group(c, best_p) < armv7m_exec_priority(c);
    return best;
}

/*
 * RETTOBASE: no other exception is active than the one being handled, whether
 * that one is or not; and in Thread mode, where nothing is being handled, 0.
 * So the M7. ARMv8-M's cores have it that one is active, and ask no more
 * (sysret.h `rettobase-thread`, `rettobase-handler`).
 */
uint32_t armv7m_rettobase(const armv7m_cpu_t *c)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_rettobase(c);
    }
#endif
    const uint32_t exc = c->xpsr & ARMV7M_IPSR_MASK;
    uint32_t n = 0u;

    for (uint32_t w = 0u; w < ARMV7M_NEXC_WORDS; w++) {
        n += (uint32_t)__builtin_popcount(c->active[w]);
    }
    if (armv7m_is_v8(c)) {
        return n == 1u ? 1u : 0u;
    }
    return (exc != 0u && n == ((c->active[exc >> 5] >> (exc & 31u)) & 1u))
               ? 1u
               : 0u;
}

/* ------------------------------------------------------------------ */
/* The MPU                                                             */
/* ------------------------------------------------------------------ */

/*
 * Is this access permitted? `acc` is read, write or fetch.
 *
 * The highest-numbered enabled region that matches decides, with its
 * eight subregions able to drop out of it. No match is the default map
 * for privileged code when PRIVDEFENA is set, and a fault otherwise. The
 * PPB -- the SCS itself -- is never subject to the MPU, and neither is
 * any access made at priority -1 or below unless HFNMIENA says so.
 */
static bool mpu_permits(const armv7m_cpu_t *c, uint32_t addr, bool priv,
                        uint32_t acc)
{
#if ARMV8M_ANY
    if (armv7m_is_v8(c)) {
        return armv8m_mpu_permits(c, addr, priv, acc);
    }
#endif
    if ((c->mpu_ctrl & MPU_CTRL_ENABLE) == 0u ||
        (addr >= 0xE0000000u && addr < 0xE0100000u) ||
        (armv7m_exec_priority(c) < 0 &&
         (c->mpu_ctrl & MPU_CTRL_HFNMIENA) == 0u)) {
        return !(acc == ARMV7M_ACC_FETCH && armv7m_default_xn(addr));
    }
    for (int32_t r = (int32_t)ARMV7M_MPU_REGIONS - 1; r >= 0; r--) {
        const uint32_t rasr = c->mpu_rasr[r];
        const uint32_t sz = (rasr >> 1) & 31u;

        /* 32 bytes, or on ARMv6-M 256, at the least. */
        if ((rasr & 1u) == 0u || sz < (armv7m_is_v6(c) ? 7u : 4u)) {
            continue;
        }
        const uint64_t size = (uint64_t)1 << (sz + 1u);
        const uint32_t base = c->mpu_rbar[r] & ~(uint32_t)(size - 1u);

        if ((uint64_t)(addr - base) >= size) {
            continue;
        }
        if (sz >= 7u) { /* subregions exist from 256 bytes up */
            const uint32_t sub = (uint32_t)((addr - base) / (size / 8u));

            if (((rasr >> 8) >> sub) & 1u) {
                continue;
            }
        }
        if (acc == ARMV7M_ACC_FETCH &&
            (((rasr >> 28) & 1u) != 0u || addr >= 0xE0000000u)) {
            return false; /* the System region, whatever RASR says */
        }
        switch ((rasr >> 24) & 7u) {
        case 1u:
            return priv;
        case 2u:
            return priv || acc != ARMV7M_ACC_WRITE;
        case 3u:
            return true;
        case 5u:
            return priv && acc != ARMV7M_ACC_WRITE;
        case 6u:
        case 7u:
            return acc != ARMV7M_ACC_WRITE;
        default:
            return false; /* no access, and the reserved encoding */
        }
    }
    if (priv && (c->mpu_ctrl & MPU_CTRL_PRIVDEFENA) != 0u) {
        return !(acc == ARMV7M_ACC_FETCH && armv7m_default_xn(addr));
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* The memory path                                                     */
/* ------------------------------------------------------------------ */

/*
 * CCR.BFHFNMIGN: an access's precise bus error, at a priority below zero,
 * is recorded and otherwise ignored -- how code asks whether something is
 * there, FAULTMASK set around a load. Asked of the M33 (sys.c
 * `bus-str-faultmask`) and of the M7 (lock.py `bus-load-ign`), which until
 * then locked up here whatever the bit said. The register gets something
 * else than it had, 0 on those two, and a base is written back.
 */
#define bus_error_ignored(c) \
    (((c)->ccr & CCR_BFHFNMIGN) != 0u && armv7m_exec_priority(c) < 0)

/*
 * A fault with an address. There is one register for them, and it keeps the
 * first until its valid bit is cleared: the M33 and the M55 do not say that
 * the second's is valid, and the M7 does, the address being the first's
 * (sysret.h `far-two`).
 */
static EMU_NOINLINE void fault_at(armv7m_cpu_t *c, uint32_t why, uint32_t valid,
                                  uint32_t addr)
{
    if ((c->cfsr & FAR_VALID) == 0u) {
        c->far = addr;
    } else if (armv7m_is_v8(c)) {
        valid = 0u;
    }
    c->cfsr |= why | valid;
}

/*
 * MMFAR and BFAR, read. While it holds nothing the M33's is the address of
 * the last access there was, which is this one's (`far-none`).
 */
uint32_t armv7m_fault_addr(const armv7m_cpu_t *c, uint32_t off)
{
    return (armv7m_is_v8(c) && !armv7m_is_v81(c) &&
            (c->cfsr & FAR_VALID) == 0u)
               ? ARMV7M_SCS_BASE + off
               : c->far;
}

armv7m_exc_t armv7m_mem_read_checked(armv7m_cpu_t *c, uint32_t addr,
                                     uint32_t size, bool unpriv, uint32_t *out)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_mem_read(c, addr, size, unpriv, out);
    }
#endif
    const bool priv = !unpriv && armv7m_privileged(c);

    if (!mpu_permits(c, addr, priv, ARMV7M_ACC_READ)) {
        fault_at(c, MMFSR_DACCVIOL, MMFSR_MMARVALID, addr);
        return ARMV7M_X_MEMMANAGE;
    }
    c->access_priv = priv;
    if (emu_bus_read(c->bus, addr, size, out) != EMU_FAULT_NONE) {
        c->access_priv = true;
#if ARMV7M_UNITS
        if (armv7m_tu_again(c)) {
            return ARMV7M_X_AGAIN;
        }
#endif
#if ARMV7M_TU && ARMV8M_ANY
        if (EMU_UNLIKELY(c->tu.data) && armv7m_is_v8(c)) {
            armv7m_tu_refused(c, addr, size, 0u, false);
        }
#endif
        fault_at(c, BFSR_PRECISERR, BFSR_BFARVALID, addr);
        if (bus_error_ignored(c)) {
            *out = 0u;
            return OK;
        }
        return ARMV7M_X_BUSFAULT;
    }
    c->access_priv = true;
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.data)) {
        armv7m_tu_access(c, addr, size, *out, false);
    }
#endif
    return OK;
}

/*
 * A store's bus error, as the F746 reports it: **imprecise**. Every store
 * sys.c made into nothing past the end of RAM -- aligned or not, word or
 * halfword -- raised IMPRECISERR with BFAR not valid, taken after the
 * instruction after the store, and an unaligned one's bytes inside RAM
 * were written (`bus-str-*`, `bus-ua-str-*`); loads stay precise. So the
 * store retires and the BusFault is set pending, entered "according to
 * normal priority rules" and "treated as HardFault ... when disabled",
 * never a lockup (ARM DDI 0403E B1.5.4, B1.5.15). The interpreter takes
 * it before the next instruction; the JIT's store helper reads
 * `imprecise` to do the same. Exception entry's stores are made the same
 * way (pend_imprecise, from push_word).
 */
A7_SHARED void pend_imprecise(armv7m_cpu_t *c)
{
    c->cfsr |= BFSR_IMPRECISERR;
    if ((c->shcsr & SHCSR_BUSFAULTENA) != 0u) {
        armv7m_set_pending(c, ARMV7M_EXC_BUSFAULT, true);
    } else {
        c->hfsr |= HFSR_FORCED;
        armv7m_set_pending(c, ARMV7M_EXC_HARDFAULT, true);
    }
}

static void bus_error_imprecise(armv7m_cpu_t *c)
{
    pend_imprecise(c);
    c->imprecise = true;
}

armv7m_exc_t armv7m_mem_write_checked(armv7m_cpu_t *c, uint32_t addr,
                                      uint32_t size, bool unpriv, uint32_t v)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_mem_write(c, addr, size, unpriv, v);
    }
#endif
    const bool priv = !unpriv && armv7m_privileged(c);

    if (!mpu_permits(c, addr, priv, ARMV7M_ACC_WRITE)) {
        fault_at(c, MMFSR_DACCVIOL, MMFSR_MMARVALID, addr);
        return ARMV7M_X_MEMMANAGE;
    }
    /*
     * A store to the address the monitor holds is what a second core
     * would do to break a reservation; a single core only loses its own
     * by STREX, CLREX or an exception. So nothing here.
     */
    c->access_priv = priv;
    if (armv7m_bus_write(c, addr, size, v) != EMU_FAULT_NONE) {
        c->access_priv = true;
#if ARMV7M_UNITS
        if (armv7m_tu_again(c)) {
            return ARMV7M_X_AGAIN;
        }
#endif
#if ARMV7M_TU && ARMV8M_ANY
        if (EMU_UNLIKELY(c->tu.data) && armv7m_is_v8(c)) {
            armv7m_tu_refused(c, addr, size, v, true);
        }
#endif
        if (armv7m_is_v6(c) ||
            (armv7m_is_v8(c) &&
             (!armv7m_is_v81(c) || (addr >> 20) == 0xE00u))) {
            /* Precise on the M33, as a load's: sys.c `bus-*`. The M55 is
             * the M7 again, but for a register of its own that it may not
             * write (sysret.h `stir-unpriv`). ARMv6-M allows either (Table
             * B1-6), and the M0+ has no buffer for a store to wait in. */
            fault_at(c, BFSR_PRECISERR, BFSR_BFARVALID, addr);
            return bus_error_ignored(c) ? OK : ARMV7M_X_BUSFAULT;
        }
        bus_error_imprecise(c);
        return OK;
    }
    c->access_priv = true;
    armv7m_wrote(c, addr);
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.data)) {
        armv7m_tu_access(c, addr, size, v, true);
    }
#endif
    return OK;
}

bool armv7m_fetch_probe(const armv7m_cpu_t *c, uint32_t addr, uint16_t *out)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_fetch_probe(c, addr, out);
    }
#endif
    return mpu_permits(c, addr, armv7m_privileged(c), ARMV7M_ACC_FETCH) &&
           emu_bus_fetch16(c->bus, addr, out) == EMU_FAULT_NONE;
}

/* Instruction fetch: IACCVIOL leaves MMFAR alone, IBUSERR leaves BFAR. */
armv7m_exc_t armv7m_mem_fetch16_checked(armv7m_cpu_t *c, uint32_t addr,
                                        uint16_t *out)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_mem_fetch16(c, addr, out);
    }
#endif
    uint32_t v = 0u;

    if (!mpu_permits(c, addr, armv7m_privileged(c), ARMV7M_ACC_FETCH)) {
        c->cfsr |= MMFSR_IACCVIOL;
        return ARMV7M_X_MEMMANAGE;
    }
    if (emu_bus_fetch16(c->bus, addr, out) != EMU_FAULT_NONE) {
        c->cfsr |= BFSR_IBUSERR;
        return ARMV7M_X_BUSFAULT;
    }
    (void)v;
    return OK;
}

/* ------------------------------------------------------------------ */
/* Lockup                                                              */
/* ------------------------------------------------------------------ */

/*
 * A fault at priority -1 or below has nowhere to go. The architecture
 * stops the core with the pc at 0xEFFFFFFE until a reset or an NMI; this
 * stops the emulator and keeps the address of what caused it, because a
 * run that ends here needs to say where.
 */
A7_SHARED void lockup(armv7m_cpu_t *c, uint32_t pc)
{
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.traced)) {
        armv7m_tu_locks_up(c, pc);
    }
#endif
    c->lockup = true;
    c->faulted = true;
    c->fault_pc = pc;
    c->state = EMU_STATE_HALTED;
    c->r[ARMV7M_PC] = armv7m_is_v6(c) ? 0xFFFFFFFEu : 0xEFFFFFFEu;
}

/* ------------------------------------------------------------------ */
/* Entry                                                               */
/* ------------------------------------------------------------------ */

/*
 * One word of a frame, as the F746 pushes it (sys.c `stk-*`): checked
 * by the MPU with the privilege of the code being interrupted -- an
 * unprivileged thread's frame into memory it may only read is MSTKERR
 * -- and a bus error is a store's, imprecise: IMPRECISERR, not STKERR,
 * the rest of the frame still pushed and the entry completed, the
 * BusFault pending behind the exception being entered.
 */
static bool push_word(armv7m_cpu_t *c, uint32_t addr, uint32_t v, bool priv)
{
    if (!mpu_permits(c, addr, priv, ARMV7M_ACC_WRITE)) {
        c->cfsr |= MMFSR_MSTKERR;
        return false;
    }
    if (emu_bus_write(c->bus, addr, 4u, v) != EMU_FAULT_NONE) {
        if (armv7m_is_v6(c)) {
            c->cfsr |= BFSR_STKERR; /* precise, as its stores are */
            return false;
        }
        pend_imprecise(c);
        return true;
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
 * PreserveFPState: the FP half an exception entry reserved, saved when
 * the handler's first FP instruction runs -- as the F746 does it (sys.c
 * `lazy-*`), which is ARMv8-M's pseudocode in all but one place.
 *
 * The words go to FPCAR in order, checked by the MPU with the privilege
 * recorded at the reservation (FPCCR.USER), and the save stops at the
 * first one refused: those before it land, FPSCR after it does not. A
 * bus error is a store's -- imprecise, IMPRECISERR and not LSPERR, the
 * save carried on and the instruction completed (`lazy-bus*`).
 *
 * A refusal is MLSPERR, MMFAR not recorded, and two decisions the M7
 * makes from different state:
 *
 *   - which exception, from MMRDY -- what could have been taken when the
 *     space was reserved: MemManage, or a HardFault (FORCED) if not,
 *     whatever SHCSR says now (`lazy-mm-on-at-save`). If it can preempt,
 *     it is taken at the FP instruction, which has not executed; if not,
 *     it pends -- even disabled, and then waits (`lazy-mm-off-at-save`)
 *     -- and the instruction goes on (`lazy-mm-pend`).
 *   - whether LSPACT stays set for a retry, from now: only if a
 *     MemManage is enabled and could preempt (`lazy-mm`). An escalated
 *     HardFault keeps it when MemManage has been enabled since
 *     (`lazy-mm-on-at-save`) and clears it when not (`lazy-mm-disabled`),
 *     where ARMv8-M's pseudocode keeps it whenever the fault preempts.
 *
 * The MPU applies as at priority -1 if the space was reserved there
 * (HFRDY clear), and a HardFault nothing could take then is a lockup
 * (`lazy-lockup`, the board read through the probe once locked up).
 * Out of line: it runs only while a save is outstanding.
 */
EMU_NOINLINE armv7m_exc_t armv7m_fp_lazy_save(armv7m_cpu_t *c)
{
#if ARMV8M_ANY
    if (armv7m_is_v8(c)) {
        return armv8m_fp_lazy_save(c);
    }
#endif
    const bool priv = (c->fpccr & FPCCR_USER) == 0u;
    const bool hfrdy = (c->fpccr & FPCCR_HFRDY) != 0u;
    const bool mpu = hfrdy || (c->mpu_ctrl & MPU_CTRL_HFNMIENA) != 0u;
    int32_t now;

    for (uint32_t i = 0u; i < 17u; i++) {
        const uint32_t addr = c->fpcar + 4u * i;

        if (mpu && !mpu_permits(c, addr, priv, ARMV7M_ACC_WRITE)) {
            goto refused;
        }
        if (emu_bus_write(c->bus, addr, 4u, i < 16u ? c->s[i] : c->fpscr) !=
            EMU_FAULT_NONE) {
            bus_error_imprecise(c);
        } else {
            armv7m_wrote(c, addr);
#if ARMV7M_TU
            if (EMU_UNLIKELY(c->tu.data)) {
                armv7m_tu_access(c, addr, 4u, i < 16u ? c->s[i] : c->fpscr, true);
            }
#endif
        }
    }
    c->fpccr &= ~FPCCR_LSPACT;
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.exceptions)) {
        armv7m_tu_exception(c, ARMV7M_TU_LAZY, 0u);
    }
#endif
    return OK;

refused:
    c->cfsr |= MMFSR_MLSPERR;
    now = armv7m_exec_priority(c);
    if ((c->shcsr & SHCSR_MEMFAULTENA) == 0u ||
        group(c, exc_prio(c, ARMV7M_EXC_MEMMANAGE)) >= now) {
        c->fpccr &= ~FPCCR_LSPACT;
    } else if ((c->fpccr & FPCCR_MMRDY) != 0u) {
        return ARMV7M_X_MEMMANAGE;
    }
    if ((c->fpccr & FPCCR_MMRDY) != 0u) {
        armv7m_set_pending(c, ARMV7M_EXC_MEMMANAGE, true);
        return OK;
    }
    if (now <= -1 && !hfrdy) {
        /*
         * Escalated -- FORCED, as any escalation -- and nothing can take
         * the HardFault: lockup. With IACCVIOL beside MLSPERR, which the
         * F746 sets here and in none of four other lockups it was asked
         * about: a fault in the HardFault handler, the same with the MPU
         * and HFNMIENA on, one in an NMI handler, and that with a
         * no-access region as well (sys.c `lazy-lockup`, and run.py
         * --define SYS_LOCKUP_*).
         */
        c->cfsr |= MMFSR_IACCVIOL;
        c->hfsr |= HFSR_FORCED;
        return ARMV7M_X_LOCKUP;
    }
    c->hfsr |= HFSR_FORCED;
    if (now > -1) {
        return ARMV7M_X_HARDFAULT;
    }
    armv7m_set_pending(c, ARMV7M_EXC_HARDFAULT, true);
    return OK;
}

/* Is the FPU there for code of this privilege? CPACR's CP10. */
A7_SHARED bool cp10_on(const armv7m_cpu_t *c, bool priv)
{
    const uint32_t cp10 = (c->cpacr >> 20) & 3u;

    return cp10 == 3u || (cp10 == 1u && priv);
}

/*
 * PushStack. The frame goes on the stack the interrupted code was
 * using, eight words -- or twenty-six with the FP state, when the
 * interrupted context had used the FPU (CONTROL.FPCA). With lazy state
 * preservation on, the FP half is only *reserved*: FPCAR records where
 * it is and the first FP instruction in the handler fills it in.
 *
 * Returns the fault that came of it, or 0; the status bit is already set.
 * An FP half to be saved now, by a unit that has been turned off since, is
 * NOCP, and the M7 finds it before it has written a word: the room is made,
 * the exception is entered, and the frame is what was there (sysret.h
 * `fp-off-push`).
 */
static uint32_t push_stack(armv7m_cpu_t *c, uint32_t return_pc)
{
    const bool fp = (c->control & ARMV7M_CONTROL_FPCA) != 0u;
    const uint32_t framesize = fp ? 0x68u : 0x20u;
    const bool forcealign = fp || (c->ccr & CCR_STKALIGN) != 0u;
    const uint32_t spmask = forcealign ? ~7u : ~3u;
    const bool process = active_bank(c) != 0u;
    const uint32_t sp = c->r[ARMV7M_SP];
    const uint32_t align = (forcealign && (sp & 4u)) ? 1u : 0u;
    const uint32_t frame = (sp - framesize) & spmask;
    const uint32_t xpsr =
        (c->xpsr & ~(1u << 9)) | (align << 9);
    const uint32_t words[8] = {c->r[0],  c->r[1],         c->r[2],   c->r[3],
                               c->r[12], c->r[ARMV7M_LR], return_pc, xpsr};
    const bool priv = armv7m_privileged(c);
    const bool nocp =
        fp && (c->fpccr & FPCCR_LSPEN) == 0u && !cp10_on(c, priv);
    bool ok = !nocp;

    /* The new SP is committed even if a store faults, as on silicon. */
    c->r[ARMV7M_SP] = frame;
    if (process) {
        c->psp = frame;
    } else {
        c->msp = frame;
    }
    for (uint32_t i = 0u; i < 8u && ok; i++) {
        ok = push_word(c, frame + 4u * i, words[i], priv);
    }
    if (fp && ok) {
        if ((c->fpccr & FPCCR_LSPEN) == 0u) {
            for (uint32_t i = 0u; i < 16u && ok; i++) {
                ok = push_word(c, frame + 0x20u + 4u * i, c->s[i], priv);
            }
            if (ok) {
                ok = push_word(c, frame + 0x60u, c->fpscr, priv);
            }
        } else {
            /*
             * UpdateFPCCR: remember where the state belongs, and which
             * fault handlers could take an exception during the save.
             */
            /*
             * And which faults *could* be taken during the save, from the
             * priority at the moment the space was reserved: HFRDY, and
             * MMRDY/BFRDY for the two that must also be enabled. The
             * board set HFRDY where the first version of this did not.
             */
            const int32_t now = armv7m_exec_priority(c);
            const bool mm = (c->shcsr & SHCSR_MEMFAULTENA) != 0u &&
                            group(c, exc_prio(c, ARMV7M_EXC_MEMMANAGE)) < now;
            const bool bf = (c->shcsr & SHCSR_BUSFAULTENA) != 0u &&
                            group(c, exc_prio(c, ARMV7M_EXC_BUSFAULT)) < now;

            c->fpcar = frame + 0x20u;
            c->fpccr |= FPCCR_LSPACT;
            c->fpccr = (c->fpccr & ~(FPCCR_USER | FPCCR_THREAD | FPCCR_HFRDY |
                                     FPCCR_MMRDY | FPCCR_BFRDY | FPCCR_MONRDY)) |
                       (armv7m_privileged(c) ? 0u : FPCCR_USER) |
                       (armv7m_handler_mode(c) ? 0u : FPCCR_THREAD) |
                       ((now > -1) ? FPCCR_HFRDY : 0u) | (mm ? FPCCR_MMRDY : 0u) |
                       (bf ? FPCCR_BFRDY : 0u) | ARMV7M_MONRDY(c);
        }
    }
    if (armv7m_handler_mode(c)) {
        c->r[ARMV7M_LR] = 0xFFFFFFE1u | (fp ? 0u : 0x10u);
    } else {
        c->r[ARMV7M_LR] = 0xFFFFFFE9u | (fp ? 0u : 0x10u) |
                          ((c->control & ARMV7M_CONTROL_SPSEL) ? 4u : 0u);
    }
    if (nocp) {
        c->cfsr |= UFSR_NOCP;
        return ARMV7M_EXC_USAGEFAULT;
    }
    return ok ? 0u : ARMV7M_EXC_MEMMANAGE;
}

/*
 * ExceptionTaken, from the vector on: the mode, IPSR, a clear ITSTATE, the
 * main stack, the FP context marked inactive. The frame is already pushed.
 */
static void enter_at(armv7m_cpu_t *c, uint32_t exc, uint32_t vec)
{
    sp_save(c);
    c->xpsr = (c->xpsr & ~(ARMV7M_IPSR_MASK | ARMV7M_T)) | exc |
              ((vec & 1u) ? ARMV7M_T : 0u);
    c->xpsr = armv7m_it_put(c->xpsr, 0u);
    c->control &= ~(ARMV7M_CONTROL_FPCA | ARMV7M_CONTROL_SPSEL);
    sp_load(c);
#if ARMV8M_ANY
    if (armv7m_is_v8(c)) {
        /* What the frame holds is cleared, a tail-chain's too: the M33's
         * Security Extension at work, and UNKNOWN on a core without one
         * (sys8.h `v8-entry-regs`). */
        c->r[0] = c->r[1] = c->r[2] = c->r[3] = c->r[12] = 0u;
        c->xpsr &= ~ARMV7M_APSR_MASK;
    }
#endif
    c->r[ARMV7M_PC] = vec & ~1u;
    /* a branch: see the flag */
    c->pc_not_exc_return = armv7m_is_exc_return(c, c->r[ARMV7M_PC]);
    bit_put(c->active, exc, true);
    pending_put(c, exc, false);
    c->excl_open = false;
#if ARMV7M_UNITS
    if (EMU_UNLIKELY(c->tu.exceptions)) {
        armv7m_tell_exception(c, ARMV7M_TU_ENTER, exc);
    }
#endif
}

/* The same from the start: false if the vector itself could not be read. */
static bool exception_taken(armv7m_cpu_t *c, uint32_t exc)
{
    uint32_t vec = 0u;
    /* A table not aligned to its size repeats: the exception's bits are put
     * into the address, not added to it (sysret.h `vect-bus`). ARMv6-M's are
     * added, as every manual has it: no M0+ has been asked. */
    const uint32_t at = armv7m_is_v6(c) ? (c->vtor & ~0x7Fu) + 4u * exc
                                        : (c->vtor & ~0x7Fu) | (4u * exc);

    if (emu_bus_read(c->bus, at, 4u, &vec) != EMU_FAULT_NONE) {
        return false;
    }
    enter_at(c, exc, vec);
    return true;
}

/*
 * Take an exception: push, then vector. A stacking fault -- MSTKERR;
 * a bus error is imprecise and already pending -- is a derived
 * MemManage, escalated as any fault is, and then ranked against the
 * original as two pending exceptions are: priority, then the lower
 * number. The winner is entered on the frame as far as it got, the
 * other left pending. The F746 took the SVC first when it outranked the
 * MemManage, and the MemManage first at equal priority (sys.c
 * `stk-mm-prio`, `stk-mm`). A bad vector is a HardFault.
 */
/*
 * An exception that cannot be entered, nor another in its place: it is the
 * active one all the same, and the core stops there. The M7 goes on to a
 * vector of all ones, a fetch where none may be (lock.py `nmi-vector`,
 * `nmi-mpu-ign`).
 */
A7_SHARED EMU_NOINLINE void stop_in(armv7m_cpu_t *c, uint32_t exc, uint32_t pc)
{
    enter_at(c, exc, 0xFFFFFFFFu);
#if ARMV7M_TU
    armv7m_tu_stops_in(c);
#endif
    if (!armv7m_is_v8(c) && !armv7m_is_v6(c)) {
        c->cfsr |= MMFSR_IACCVIOL;
        pc = 0xFFFFFFFEu;
    }
    lockup(c, pc);
}

/*
 * ExceptionTaken on a frame already in place. A vector that cannot be read is
 * a HardFault, VECTTBL, and what was being entered pends again; a HardFault's
 * or an NMI's own is the end. The M33 says FORCED beside VECTTBL, but for the
 * NMI's (lock.py `nmi-vector`, `fault-vector`, `svc-vector`).
 */
A7_SHARED bool vector_to(armv7m_cpu_t *c, uint32_t exc, uint32_t pc)
{
    if (exception_taken(c, exc)) {
        return true;
    }
    c->hfsr |= HFSR_VECTTBL;
    if (armv7m_is_v8(c) && !armv7m_is_v81(c) && exc != ARMV7M_EXC_NMI) {
        c->hfsr |= HFSR_FORCED;
    }
    if (exc != ARMV7M_EXC_HARDFAULT && exc != ARMV7M_EXC_NMI) {
        armv7m_set_pending(c, exc, true);
        exc = ARMV7M_EXC_HARDFAULT;
        if (exception_taken(c, exc)) {
            return true;
        }
    }
    stop_in(c, exc, pc);
    return false;
}

bool armv7m_take(armv7m_cpu_t *c, uint32_t exc, uint32_t return_pc)
{
    ARMV7M_SYNCHRONISE(c);
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_take(c, exc, return_pc);
    }
#endif
#if ARMV8M_ANY
    if (armv7m_is_v8(c)) {
        return armv8m_take(c, exc, return_pc);
    }
#endif
#if ARMV7M_UNITS
    if (EMU_UNLIKELY(c->tu.exceptions)) {
        armv7m_tell_from(c, return_pc);
    }
#endif
    uint32_t d = push_stack(c, return_pc);

    if (d != 0u) {
        if ((c->shcsr & (d == ARMV7M_EXC_MEMMANAGE ? SHCSR_MEMFAULTENA
                                                   : SHCSR_USGFAULTENA)) == 0u ||
            group(c, exc_prio(c, d)) >= armv7m_exec_priority(c)) {
            if (armv7m_exec_priority(c) <= -1) {
                stop_in(c, exc, return_pc);
                return false;
            }
            c->hfsr |= HFSR_FORCED;
            d = ARMV7M_EXC_HARDFAULT;
        }
        if (exc_prio(c, d) < exc_prio(c, exc) ||
            (exc_prio(c, d) == exc_prio(c, exc) && d < exc)) {
            armv7m_set_pending(c, exc, true);
            exc = d;
        } else {
            armv7m_set_pending(c, d, true);
        }
    }
    return vector_to(c, exc, return_pc);
}

/*
 * A synchronous exception -- a fault, or SVC -- and the escalation rule:
 * it must be taken *now*, so if it is disabled or cannot preempt, it
 * becomes a HardFault, and if a HardFault cannot preempt either, the core
 * locks up.
 */
void armv7m_raise(armv7m_cpu_t *c, armv7m_exc_t x, uint32_t pc)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        tz_raise(c, x, pc);
        return;
    }
#endif
    uint32_t exc;
    uint32_t ena = 0u;

    switch (x) {
    case ARMV7M_X_UNDEF:
        c->cfsr |= UFSR_UNDEFINSTR;
        exc = ARMV7M_EXC_USAGEFAULT;
        break;
    case ARMV7M_X_INVSTATE:
        c->cfsr |= UFSR_INVSTATE;
        exc = ARMV7M_EXC_USAGEFAULT;
        break;
    case ARMV7M_X_NOCP:
        c->cfsr |= UFSR_NOCP;
        exc = ARMV7M_EXC_USAGEFAULT;
        break;
    case ARMV7M_X_UNALIGNED:
        c->cfsr |= UFSR_UNALIGNED;
        exc = ARMV7M_EXC_USAGEFAULT;
        break;
    case ARMV7M_X_DIVBYZERO:
        c->cfsr |= UFSR_DIVBYZERO;
        exc = ARMV7M_EXC_USAGEFAULT;
        break;
#if ARMV8M_ANY
    case ARMV7M_X_STKOF:
        c->cfsr |= UFSR_STKOF;
        exc = ARMV7M_EXC_USAGEFAULT;
        break;
#endif
    case ARMV7M_X_MEMMANAGE:
        exc = ARMV7M_EXC_MEMMANAGE;
        break;
    case ARMV7M_X_BUSFAULT:
        exc = ARMV7M_EXC_BUSFAULT;
        break;
    case ARMV7M_X_SVC:
        exc = ARMV7M_EXC_SVCALL;
        break;
    case ARMV7M_X_HARDFAULT:
        exc = ARMV7M_EXC_HARDFAULT;
        break;
#if ARMV7M_TU
    case ARMV7M_X_DEBUG:
        exc = armv7m_dbg_raised(c);
        break;
#endif
    default:
        lockup(c, pc);
        return;
    }
    switch (exc) {
    case ARMV7M_EXC_MEMMANAGE:
        ena = SHCSR_MEMFAULTENA;
        break;
    case ARMV7M_EXC_BUSFAULT:
        ena = SHCSR_BUSFAULTENA;
        break;
    case ARMV7M_EXC_USAGEFAULT:
        ena = SHCSR_USGFAULTENA;
        break;
    default:
        ena = 0u;
        break;
    }
    {
        const int32_t now = armv7m_exec_priority(c);
        const bool disabled = ena != 0u && (c->shcsr & ena) == 0u;

        if (disabled || group(c, exc_prio(c, exc)) >= now) {
            if (now <= -1) {
                lockup(c, pc);
                if (x == ARMV7M_X_SVC) {
                    c->fault_pc = pc - 2u; /* not what is behind it */
                }
                return;
            }
            c->hfsr |= HFSR_FORCED;
            exc = ARMV7M_EXC_HARDFAULT;
        }
    }
    (void)armv7m_take(c, exc, pc);
}

/* ------------------------------------------------------------------ */
/* Return                                                              */
/* ------------------------------------------------------------------ */

static void deactivate(armv7m_cpu_t *c, uint32_t exc)
{
    bit_put(c->active, exc, false);
    if (exc != ARMV7M_EXC_NMI) {
        c->faultmask = 0u;
    }
    /* A level-sensitive line still asserted pends again. */
    if (exc >= ARMV7M_EXC_EXTERNAL &&
        bit_get(c->line, exc - ARMV7M_EXC_EXTERNAL)) {
        pending_put(c, exc, true);
    }
#if ARMV7M_UNITS
    if (EMU_UNLIKELY(c->tu.exceptions)) {
        armv7m_tell_exception(c, ARMV7M_TU_EXIT, exc);
    }
#endif
}

/*
 * A fault in ExceptionReturn, taken *without* a new frame -- the one
 * being returned through is still on the stack, where it was -- with LR
 * the EXC_RETURN value that failed: a tail-chain from the return. The
 * fault is escalated as any other, against the priority left once the
 * returning exception is no longer active.
 */
A7_SHARED EMU_NOINLINE void return_chain(armv7m_cpu_t *c, uint32_t f,
                                         uint32_t ena, uint32_t excret)
{
    c->r[ARMV7M_LR] = excret;
    if ((c->shcsr & ena) != 0u &&
        group(c, exc_prio(c, f)) < armv7m_exec_priority(c)) {
        (void)vector_to(c, f, excret);
    } else if (armv7m_exec_priority(c) > -1) {
        c->hfsr |= HFSR_FORCED;
        (void)vector_to(c, ARMV7M_EXC_HARDFAULT, excret);
    } else {
        lockup(c, excret);
    }
}

/*
 * The INVPC cases of ExceptionReturn. Out of line, as unstack_fault is:
 * armv7m_exc_return is inlined into the run loop, and with this inlined
 * at its four call sites LTO moved t32_dp_reg out of the loop instead --
 * interpreted CoreMark 1.5% slower on the F746 at every layout.
 */
static EMU_NOINLINE void return_fault(armv7m_cpu_t *c, uint32_t ret_exc,
                                      uint32_t excret)
{
    deactivate(c, ret_exc);
    c->cfsr |= UFSR_INVPC;
    return_chain(c, ARMV7M_EXC_USAGEFAULT, SHCSR_USGFAULTENA, excret);
}

/* A frame that says a mode the EXC_RETURN does not, or one with FP state
 * for a unit that is off: a UsageFault, on the frame that says it. */
static EMU_NOINLINE void frame_fault(armv7m_cpu_t *c, uint32_t why,
                                     uint32_t excret)
{
    c->cfsr |= why;
    return_chain(c, ARMV7M_EXC_USAGEFAULT, SHCSR_USGFAULTENA, excret);
}

/*
 * One word of a frame, read with the privilege of the code being
 * returned to: an unprivileged thread's frame where it may not read is
 * MUNSTKERR (sys.c `unstk-mm-unpriv`). Reads are precise, so a bus
 * error is UNSTKERR (`unstk-bus`).
 */
A7_SHARED bool pop_word(armv7m_cpu_t *c, uint32_t addr, uint32_t *v, bool priv)
{
    if (!mpu_permits(c, addr, priv, ARMV7M_ACC_READ)) {
        c->cfsr |= MMFSR_MUNSTKERR;
        return false;
    }
    if (emu_bus_read(c->bus, addr, 4u, v) != EMU_FAULT_NONE) {
        c->cfsr |= BFSR_UNSTKERR;
        return false;
    }
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.data)) {
        armv7m_tu_access(c, addr, 4u, *v, false);
    }
#endif
    return true;
}

/*
 * EPSR.T clear: there is no ARM state, but the instruction is fetched
 * before that is seen, and what refuses the fetch goes first. All three
 * boards say so (sysret.h `even-no-code`). Out of the run loop, which asks
 * it of nothing that runs.
 */
EMU_COLD_NOINLINE armv7m_exc_t armv7m_arm_state(armv7m_cpu_t *c, uint32_t pc)
{
    uint16_t hw;
    armv7m_exc_t x;

#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        x = tz_mem_fetch16(c, pc, &hw);
        return x != OK ? x : ARMV7M_X_INVSTATE;
    }
#endif
    x = armv7m_mem_fetch16_checked(c, pc, &hw);
    return x != OK ? x : ARMV7M_X_INVSTATE;
}

/*
 * TailChain (B1.5.12), once the returning exception is deactivated: an
 * exception pending that can preempt what the return goes back to is
 * entered on the frame where it is, LR the EXC_RETURN -- no pop and no
 * push. The manual leaves it to the implementation and the M7 does it:
 * the FP half reserved for the code below is still reserved, as it was
 * (sys.c `lazy-mm-pend`: LSPACT clear in the chained handler, where a
 * pop and a fresh push reserved it again), as an unstacking fault
 * tail-chains (`unstk-*`). Out of line, behind `pending_any`: the
 * return is inlined into the run loop.
 */
A7_SHARED EMU_NOINLINE bool tail_chain(armv7m_cpu_t *c, uint32_t excret)
{
    bool preempts = false;
    const uint32_t exc = armv7m_pending_exc(c, &preempts);

    if (!preempts) {
        return false;
    }
    c->r[ARMV7M_LR] = excret;
    (void)vector_to(c, exc, excret);
    return true;
}

/* Which fault an unstacking fault is, and the tail-chain to it. */
static EMU_NOINLINE void unstack_fault(armv7m_cpu_t *c, uint32_t excret)
{
    if (armv7m_is_v6(c) && (excret & 4u) == 0u) {
        /* The main stack is the one a handler would use: "a lockup at
         * HardFault priority occurs" (DDI 0419E B1.5.8). */
        lockup(c, excret);
        return;
    }
    if ((c->cfsr & MMFSR_MUNSTKERR) != 0u) {
        return_chain(c, ARMV7M_EXC_MEMMANAGE, SHCSR_MEMFAULTENA, excret);
    } else {
        return_chain(c, ARMV7M_EXC_BUSFAULT, SHCSR_BUSFAULTENA, excret);
    }
}

armv7m_exc_t armv7m_exc_return(armv7m_cpu_t *c, uint32_t excret)
{
    ARMV7M_SYNCHRONISE(c);
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_exc_return(c, excret);
    }
#endif
    /*
     * Not a return at all, when exception entry or a frame put the
     * value in the pc: those *branch* to what they load, and only POP,
     * LDM, LDR and BX return (B1.5.8). So the address is fetched, and
     * the fetch faults -- execute-never, or INVSTATE if there is code
     * there and the vector left EPSR.T clear. Read as a return
     * instead, a vector table of such values made a failed return take
     * a fault into the same vector for ever, retiring nothing, and the
     * slice never ended (armv7m-jit/vector-exc-return-shape).
     *
     * Here rather than in the run loop, whose only caller this is: the
     * same test written there cost interpreted CoreMark 1.3% on the
     * F746 with the branch never taken, and out of line as a helper of
     * its own, 17%.
     */
    if (EMU_UNLIKELY(c->pc_not_exc_return)) {
        uint16_t hw;

        c->pc_not_exc_return = false;
        return (c->xpsr & ARMV7M_T) == 0u
                   ? armv7m_arm_state(c, excret)
                   : armv7m_mem_fetch16_checked(c, excret, &hw);
    }
#if ARMV8M_ANY
    if (armv7m_is_v8(c)) {
        return armv8m_exc_return(c, excret);
    }
#endif

    const uint32_t ret_exc = c->xpsr & ARMV7M_IPSR_MASK;
    uint32_t nested = 0u;

    for (uint32_t w = 0u; w < ARMV7M_NEXC_WORDS; w++) {
        nested += (uint32_t)__builtin_popcount(c->active[w]);
    }
    /* Bits 27:5 must be ones; bit 4 is the frame type, of which ARMv6-M has
     * one, without FP state. */
    const uint32_t ones = armv7m_is_v6(c) ? 0x0FFFFFF0u : 0x0FFFFFE0u;

    if ((excret & ones) != ones || !bit_get(c->active, ret_exc)) {
        return_fault(c, ret_exc, excret);
        return OK;
    }

    bool to_thread;
    bool process;

    switch (excret & 15u) {
    case 1u:
        to_thread = false;
        process = false;
        break;
    case 9u:
        to_thread = true;
        process = false;
        break;
    case 13u:
        to_thread = true;
        process = true;
        break;
    default:
        return_fault(c, ret_exc, excret);
        return OK;
    }
    if (to_thread && nested != 1u && (c->ccr & CCR_NONBASETHRDENA) == 0u) {
        return_fault(c, ret_exc, excret);
        return OK;
    }

    deactivate(c, ret_exc);
    if (EMU_UNLIKELY(c->pending_any) && tail_chain(c, excret)) {
        return OK;
    }

    /*
     * PopStack, in the order the F746 does it (sysret.h `unstk-regs-*`),
     * which a frame that is refused shows: the pc and xPSR first, and the
     * flags with them, then the mode the frame says, then r0 to r12, and
     * then the FP half, each register as it comes. A fault is a tail-chain
     * from this return with what is loaded by then, the stack pointer and
     * the frame left as they were, EXC_RETURN still in LR -- so the handler
     * can mend the frame and return through it.
     */
    sp_save(c);
    {
        const bool fp = (excret & 0x10u) == 0u;
        const uint32_t framesize = fp ? 0x68u : 0x20u;
        const bool forcealign = fp || (c->ccr & CCR_STKALIGN) != 0u;
        const uint32_t frame = process ? c->psp : c->msp;
        const bool priv =
            !to_thread || (c->control & ARMV7M_CONTROL_NPRIV) == 0u;
        uint32_t w[8];

        if (!pop_word(c, frame + 0x18u, &w[6], priv) ||
            !pop_word(c, frame + 0x1Cu, &w[7], priv)) {
            unstack_fault(c, excret);
            return OK;
        }
        if (armv7m_is_v6(c)) {
            w[7] &= ARMV6M_XPSR | (1u << 9);
            if (!priv) { /* the frame's exception number is not believed */
                w[7] &= ~ARMV7M_IPSR_MASK;
            }
        }
        c->xpsr = (c->xpsr & ~ARMV7M_APSR_MASK) | (w[7] & ARMV7M_APSR_MASK);
        if (to_thread != ((w[7] & ARMV7M_IPSR_MASK) == 0u)) {
            frame_fault(c, UFSR_INVPC, excret);
            return OK;
        }
        for (uint32_t i = 0u; i < 6u; i++) {
            if (!pop_word(c, frame + 4u * i, &w[i], priv)) {
                unstack_fault(c, excret);
                return OK;
            }
            if (i < 5u) {
                c->r[i < 4u ? i : 12u] = w[i];
            }
        }
        if (fp && (c->fpccr & FPCCR_LSPACT) != 0u) {
            c->fpccr &= ~FPCCR_LSPACT; /* the registers are still live */
        } else if (fp) {
            if (!cp10_on(c, priv)) {
                frame_fault(c, UFSR_NOCP, excret);
                return OK;
            }
            for (uint32_t i = 0u; i < 17u; i++) {
                uint32_t v;

                if (!pop_word(c, frame + 0x20u + 4u * i, &v, priv)) {
                    unstack_fault(c, excret);
                    return OK;
                }
                if (i < 16u) {
                    c->s[i] = v;
                } else {
                    c->fpscr = v & ARMV7M_FPSCR_WRITABLE;
                }
            }
        }
        c->control = (c->control & ~ARMV7M_CONTROL_FPCA) |
                     (fp ? ARMV7M_CONTROL_FPCA : 0u);

        const uint32_t sp = (frame + framesize) |
                            ((forcealign && (w[7] & (1u << 9))) ? 4u : 0u);

        if (process) {
            c->psp = sp;
        } else {
            c->msp = sp;
        }
        c->r[ARMV7M_LR] = w[5];
        c->r[ARMV7M_PC] = w[6] & ~1u;
        c->pc_not_exc_return = (c->r[ARMV7M_PC] & ARMV7M_EXC_RETURN_MASK) ==
                               ARMV7M_EXC_RETURN_MASK;
        /* APSR, IPSR and EPSR from the frame; bit 9 was only the aligner. */
        c->xpsr = w[7] & 0xFF0FFDFFu;
        c->control = (c->control & ~ARMV7M_CONTROL_SPSEL) |
                     (process ? ARMV7M_CONTROL_SPSEL : 0u);
        sp_load(c);
    }
    c->excl_open = false;
#if ARMV7M_UNITS
    if (EMU_UNLIKELY(c->tu.exceptions)) {
        armv7m_tell_exception(c, ARMV7M_TU_RETURN, c->xpsr & ARMV7M_IPSR_MASK);
    }
#endif
    return OK;
}
