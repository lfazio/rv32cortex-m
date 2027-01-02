/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_debug.c - debug events, and who takes them (armv7m_debug.h).
 *
 * The registers and the rules are the ARMv7-M ARM's, chapters C1.5, C1.6 and C1.11, and
 * the ARMv8-M ARM's, B13 and C2; and what each core does of what they leave open is what
 * an STM32F746, an RP2350 and an STM32N657 answered (tests/armv7m-diff/dbg.c):
 *
 *   - a breakpoint that DebugMonitor cannot take is a HardFault on the M7, and nothing at
 *     all on the other two, which then execute the instruction;
 *   - BKPT is a HardFault then on all three, and only the M7 says DFSR.BKPT with it;
 *   - a watchpoint that cannot be taken is lost;
 *   - a step is of one instruction, or of an exception's entry.
 *
 * **BKPT with DEMCR.MON_EN clear is the emulator's own "stop here"**, as it was before
 * there was any of this, and not the HardFault that the parts have.
 *
 * Not modelled: DCRSR, by which a probe has the core's registers, since the gdb stub has
 * them; DHCSR's C_HALT, C_STEP and C_MASKINTS as a debugger would use them, for the same
 * reason; VC_CORERESET; and ARMv8.1-M's unprivileged debug but for UMON_EN.
 */
#include "armv7m/armv7m_cpu.h"

#include "armv7m_exc.h"
#include "armv8m_tz.h"

#include <string.h>

#if ARMV7M_TU

/* DEMCR */
#define VC_MMERR (1u << 4)
#define VC_NOCPERR (1u << 5)
#define VC_CHKERR (1u << 6)
#define VC_STATERR (1u << 7)
#define VC_BUSERR (1u << 8)
#define VC_INTERR (1u << 9)
#define VC_HARDERR (1u << 10)
#define VC_SFERR (1u << 11)
#define VC_ALL 0x7F1u /* and VC_CORERESET, bit 0; of an M33 and an M55 VC_SFERR too */
#define MON_EN (1u << 16)
#define MON_PEND (1u << 17)
#define MON_STEP (1u << 18)
#define MON_REQ (1u << 19)
#define SDME (1u << 20)
#define UMON_EN (1u << 21)
#define MONPRKEY (1u << 23)
#define TRCENA (1u << 24)
#define MON_KEPT (MON_EN | MON_STEP | MON_REQ | UMON_EN)

/* DFSR */
#define HALTED 1u
#define BKPT 2u
#define DWTTRAP 4u
#define VCATCH 8u
#define PMU 32u

/* DHCSR */
#define C_DEBUGEN 1u
#define C_HALT 2u
#define C_STEP 4u
#define C_MASKINTS 8u
#define C_SNAPSTALL (1u << 5)
#define S_REGRDY (1u << 16)
#define S_HALT (1u << 17)
#define S_LOCKUP (1u << 19)
#define S_SDE (1u << 20)
#define S_FPD (1u << 23)
#define S_RETIRE_ST (1u << 24)
#define S_RESTART_ST (1u << 26) /* ARMv8-M's, and gone once read */

/* DAUTHCTRL */
#define SPIDENSEL 1u
#define INTSPIDEN 2u
#define SPNIDENSEL 4u
#define INTSPNIDEN 8u
#define FSDMA (1u << 8)

/* The System Control Space's */
#define DFSR 0xD30u
#define DHCSR 0xDF0u
#define DCRDR 0xDF8u
#define DEMCR 0xDFCu
#define DAUTHCTRL 0xE04u
#define DSCSR 0xE08u
#define DAUTHSTATUS 0xFB8u
#define DEVARCH 0xFBCu

/* ------------------------------------------------------------------ */
/* Who takes an event                                                  */
/* ------------------------------------------------------------------ */

/* DebugMonitor, active or pending: what it was then is what it is. */
static bool busy(const armv7m_cpu_t *c)
{
    return (((c->active[0] | c->pending[0]) >> ARMV7M_EXC_DEBUGMON) & 1u) != 0u;
}

static bool in_secure(const armv7m_cpu_t *c)
{
#if ARMV8M_TZ_ANY
    return armv7m_is_tz(c) && c->secure;
#else
    (void)c;
    return false;
#endif
}

/* SecureHaltingDebugAllowed: nothing outside of the core forbids it here. */
static bool secure_allowed(const armv7m_cpu_t *c)
{
    return (c->dbg.dauth & (SPIDENSEL | INTSPIDEN)) != SPIDENSEL;
}

bool armv7m_dbg_sdme(const armv7m_cpu_t *c)
{
    if (!armv7m_is_tz(c)) {
        return false;
    }
    return busy(c) ? c->dbg.sdme
                   : (c->dbg.dauth & FSDMA) != 0u || secure_allowed(c);
}

bool armv7m_dbg_blind(const armv7m_cpu_t *c)
{
    return in_secure(c) && !secure_allowed(c) &&
           (c->dbg.dauth & (SPNIDENSEL | INTSPNIDEN)) == SPNIDENSEL;
}

static uint32_t monitor_of(const armv7m_cpu_t *c)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_target(c, ARMV7M_EXC_DEBUGMON, true);
    }
#endif
    return ARMV7M_EXC_DEBUGMON;
}

/* Is what the core does of a lower priority than DebugMonitor? */
static bool outranks(const armv7m_cpu_t *c)
{
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        return tz_prio(c, monitor_of(c), true) < tz_exec_priority(c);
    }
#endif
    return (int32_t)(c->prio[ARMV7M_EXC_DEBUGMON] & ~((2u << c->prigroup) - 1u)) <
           armv7m_exec_priority(c);
}

static bool enabled(const armv7m_cpu_t *c)
{
    const bool user = armv7m_is_v81(c) && !armv7m_privileged(c);

    return (c->dbg.demcr & (MON_EN | (user ? UMON_EN : 0u))) != 0u;
}

bool armv7m_dbg_ready(const armv7m_cpu_t *c)
{
    return (c->dbg.demcr & MON_EN) != 0u && outranks(c);
}

/* CanPendMonitorOnEvent, but for the priority, for an event of the state in use. */
bool armv7m_dbg_wanted(const armv7m_cpu_t *c)
{
    return c->dbg.debugger ||
           (enabled(c) && (!in_secure(c) || armv7m_dbg_sdme(c)));
}

static bool taken(const armv7m_cpu_t *c)
{
    return armv7m_dbg_wanted(c) && outranks(c);
}

static void pend(armv7m_cpu_t *c, bool on)
{
    c->dbg.sdme = armv7m_dbg_sdme(c);
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        tz_pend(c, monitor_of(c), on);
        return;
    }
#endif
    armv7m_set_pending(c, ARMV7M_EXC_DEBUGMON, on);
}

static void event(armv7m_cpu_t *c, uint32_t what)
{
    c->dbg.dfsr |= what;
    if (c->dbg.debugger) {
        c->dbg.stop = true;
    } else {
        pend(c, true);
    }
}

bool armv7m_dbg_watchpoint(armv7m_cpu_t *c)
{
    if (!c->dbg.debugger && !taken(c)) {
        return false;
    }
    event(c, DWTTRAP);
    return true;
}

/* PMU_HandleOverflow, which asks nothing about the priority: it waits. A debugger has
 * it only if it has asked for that, with a bit that there is not here. */
void armv7m_dbg_overflow(armv7m_cpu_t *c)
{
    if (!c->dbg.debugger && (c->dbg.demcr & MON_EN) != 0u) {
        event(c, PMU);
    }
}

/* ------------------------------------------------------------------ */
/* Breakpoints                                                         */
/* ------------------------------------------------------------------ */

bool armv7m_dbg_bkpt(armv7m_cpu_t *c)
{
    if (c->dbg.debugger) { /* to whom it is a stop like another: armv7m_dbg_why */
        event(c, BKPT);
        return false;
    }
    return enabled(c);
}

uint32_t armv7m_dbg_raised(armv7m_cpu_t *c)
{
    armv7m_dbg_t *const d = &c->dbg;

    if (taken(c)) {
        d->sdme = armv7m_dbg_sdme(c);
        /* Of a step an M33 says both. */
        d->dfsr |= BKPT | (d->armed && armv7m_is_v8(c) && !armv7m_is_v81(c) ? HALTED : 0u);
        return ARMV7M_EXC_DEBUGMON;
    }
    if (!armv7m_is_v8(c) && enabled(c)) {
        d->dfsr |= BKPT;
    }
    c->hfsr |= HFSR_DEBUGEVT;
    return ARMV7M_EXC_HARDFAULT;
}

static bool compared(const armv7m_cpu_t *c, uint32_t at)
{
    for (uint32_t n = 0u; n < ARMV7M_FPB_CODE; n++) {
        if (c->dbg.fp_comp[n] == (at | 1u)) {
            return true;
        }
    }
    return false;
}

/*
 * Is there one at the instruction about to be made? By either half of it, whatever an
 * IT block makes of it; but not before an exception that comes first, nor of what cannot
 * be fetched.
 */
static bool at_breakpoint(armv7m_cpu_t *c, uint32_t pc)
{
    const bool whole = compared(c, pc);
    uint16_t hw = 0u;
    bool preempts = false;

    if (!whole && !compared(c, pc + 2u)) {
        return false;
    }
    if ((c->xpsr & ARMV7M_T) == 0u || (armv7m_is_v8(c) && !taken(c) && !c->dbg.debugger)) {
        return false;
    }
    if (c->pending_any) {
        (void)armv7m_pending_exc(c, &preempts);
    }
    if (preempts) {
        return false;
    }
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        uint16_t w1;
        uint32_t len;

        return tz_fetch_insn(c, pc, &hw, &w1, &len) == ARMV7M_X_NONE &&
               (whole || len == 4u);
    }
#endif
    return armv7m_mem_fetch16(c, pc, &hw) == ARMV7M_X_NONE &&
           (whole || armv7m_insn_len(hw) == 4u);
}

/* ------------------------------------------------------------------ */
/* The core, a step at a time                                          */
/* ------------------------------------------------------------------ */

void armv7m_dbg_look(armv7m_cpu_t *c, bool events, bool pcs)
{
    armv7m_dbg_t *const d = &c->dbg;
    const uint32_t en = MON_EN | (armv7m_is_v81(c) ? UMON_EN : 0u);
    const bool monitor = !d->debugger && (d->demcr & en) != 0u;
    bool any = false;

    for (uint32_t n = 0u; n < ARMV7M_FPB_CODE; n++) {
        any = any || (d->fp_comp[n] & 1u) != 0u;
    }
    /* Without DebugMonitor one is a HardFault, or nothing. */
    d->fpb = d->fp_on && any && (monitor || d->debugger || !armv7m_is_v8(c));
    d->each = d->fpb || d->wanted || (monitor && (pcs || (d->demcr & MON_STEP) != 0u)) ||
              (d->debugger && (events || d->stop ||
                               (d->demcr & ((VC_ALL & ~1u) | VC_SFERR)) != 0u));
}

void armv7m_dbg_landed(armv7m_cpu_t *c, bool entered)
{
    c->dbg.entered = c->dbg.entered || entered;
    if (c->dbg.running && c->state == EMU_STATE_RUNNING) {
        c->dbg.paused = true;
        c->state = EMU_STATE_HELD; /* for the loop, until this unit is over */
    }
}

/* One instruction, one exception's entry, or one return. */
static emu_run_reason_t unit(armv7m_cpu_t *c, uint32_t *n)
{
    armv7m_dbg_t *const d = &c->dbg;
    emu_run_reason_t why;

    d->paused = false;
    d->entered = false;
    d->running = true;
    if (c->tu.own) {
        why = armv7m_tu_run(c, 1u, n);
    } else {
        c->tu.watching = true;
        why = armv7m_run(c, 1u, n);
        c->tu.watching = false;
    }
    d->running = false;
    if (c->state == EMU_STATE_HELD) {
        c->state = EMU_STATE_RUNNING;
    }
    return why;
}

/* Vector catch: has a handler been entered that the debugger wants to see? Which bit asks
 * for which of a fault's causes is a table of each manual's (v7-M B1.5, v8-M B3.18). */
static bool caught(const armv7m_cpu_t *c)
{
    static const struct {
        uint8_t exc;
        uint16_t wants;
        uint32_t status;
    } k_of[] = {
        {ARMV7M_EXC_MEMMANAGE, VC_MMERR, MMFSR_IACCVIOL | MMFSR_DACCVIOL},
        {ARMV7M_EXC_MEMMANAGE, VC_INTERR, MMFSR_MUNSTKERR | MMFSR_MSTKERR | MMFSR_MLSPERR},
        {ARMV7M_EXC_BUSFAULT, VC_BUSERR, BFSR_IBUSERR | BFSR_PRECISERR | BFSR_IMPRECISERR},
        {ARMV7M_EXC_BUSFAULT, VC_INTERR, BFSR_UNSTKERR | BFSR_STKERR | BFSR_LSPERR},
        {ARMV7M_EXC_USAGEFAULT, VC_STATERR, UFSR_UNDEFINSTR | UFSR_INVSTATE | UFSR_INVPC},
        {ARMV7M_EXC_USAGEFAULT, VC_NOCPERR, UFSR_NOCP},
        {ARMV7M_EXC_USAGEFAULT, VC_INTERR, UFSR_STKOF},
        {ARMV7M_EXC_USAGEFAULT, VC_CHKERR, UFSR_UNALIGNED | UFSR_DIVBYZERO},
    };
    const uint32_t want = c->dbg.demcr;
    const uint32_t exc = c->xpsr & ARMV7M_IPSR_MASK;

    if (exc == ARMV7M_EXC_HARDFAULT) {
        return ((want & VC_HARDERR) != 0u &&
                (c->hfsr & (HFSR_FORCED | HFSR_DEBUGEVT)) != 0u) ||
               ((want & VC_INTERR) != 0u && (c->hfsr & HFSR_VECTTBL) != 0u);
    }
#if ARMV8M_TZ_ANY
    if (exc == ARMV8M_EXC_SECUREFAULT && armv7m_is_tz(c)) {
        return (want & VC_SFERR) != 0u;
    }
#endif
    for (uint32_t i = 0u; i < sizeof(k_of) / sizeof(k_of[0]); i++) {
        if (k_of[i].exc == exc && (want & k_of[i].wants) != 0u &&
            (c->cfsr & k_of[i].status) != 0u) {
            return true;
        }
    }
    return false;
}

emu_run_reason_t armv7m_dbg_run(armv7m_cpu_t *c, uint32_t budget, uint32_t *retired)
{
    armv7m_dbg_t *const d = &c->dbg;
    emu_run_reason_t why = EMU_RUN_BUDGET;
    uint32_t done = 0u;

    while (done < budget && d->each && why == EMU_RUN_BUDGET) {
        const uint32_t pc = c->r[ARMV7M_PC];
        const bool returns = armv7m_is_exc_return(c, pc) && armv7m_handler_mode(c);
        uint32_t n = 0u;

        if (d->stop) {
            why = EMU_RUN_BREAKPOINT;
            break;
        }
        if (d->fpb && !returns && at_breakpoint(c, pc)) {
            if (d->debugger) {
                event(c, BKPT);
                continue;
            }
            armv7m_tu_before(c, pc);
            armv7m_raise(c, ARMV7M_X_DEBUG, pc);
            if (c->state == EMU_STATE_HALTED) {
                why = EMU_RUN_HALTED;
            }
            continue;
        }
        d->armed = d->armed || ((d->demcr & MON_STEP) != 0u && !d->debugger && taken(c));
        why = unit(c, &n);
        done += n;
        if (d->armed || (returns && d->entered)) {
            const uint32_t to = c->r[ARMV7M_PC];

            /* To an EXC_RETURN is not anywhere yet. */
            if (!armv7m_is_exc_return(c, to) || !armv7m_handler_mode(c)) {
                d->armed = false;
                /* Made where it may be, whoever's the next is: an SG's event comes in
                 * the Secure state. */
                if ((d->demcr & MON_STEP) != 0u && !d->debugger && enabled(c) &&
                    outranks(c)) {
                    event(c, HALTED);
                }
            }
        }
        if (d->debugger && d->entered && caught(c)) {
            event(c, VCATCH);
        }
        if (n == 0u && !d->paused) {
            break; /* it does not run at all */
        }
    }
    if (d->stop && why == EMU_RUN_BUDGET) {
        why = EMU_RUN_BREAKPOINT;
    }
    if (done < budget && !d->each && why == EMU_RUN_BUDGET) {
        uint32_t n = 0u;

        why = armv7m_run(c, budget - done, &n); /* and no longer has to be */
        done += n;
    }
    if (retired != NULL) {
        *retired = done;
    }
    return why;
}

/* ------------------------------------------------------------------ */
/* The debugger                                                        */
/* ------------------------------------------------------------------ */

void armv7m_dbg_debugger(armv7m_cpu_t *c, bool there)
{
    c->dbg.stop = false;
    if (c->dbg.debugger != there || c->dbg.each) {
        c->dbg.debugger = there;
        c->dbg.armed = false;
        armv7m_tu_look(c);
    }
}

emu_run_reason_t armv7m_dbg_why(armv7m_cpu_t *c, emu_run_reason_t why)
{
    if (!c->dbg.stop) {
        return why;
    }
    c->dbg.stop = false;
    if (c->lockup) {
        return why;
    }
    if (c->state == EMU_STATE_HALTED) { /* at a BKPT, and can go on from it */
        c->state = EMU_STATE_RUNNING;
    }
    /* Or the last of a budget asked for it. */
    return EMU_RUN_BREAKPOINT;
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

void armv7m_dbg_reset(armv7m_cpu_t *c, bool cold)
{
    armv7m_dbg_t *const d = &c->dbg;
    const bool debugger = d->debugger;

    if (cold) {
        memset(d, 0, sizeof(*d));
        d->debugger = debugger;
        return;
    }
    d->demcr &= ~MON_KEPT;
    d->dhcsr = 0u;
    d->armed = false;
    d->stop = false;
}

/* PIDR4 to 7, 0 to 3 and CIDR0 to 3, of the M7's two parts, and of an ARMv8-M's one. */
static uint32_t id_register(const armv7m_cpu_t *c, uint32_t r, uint32_t m7)
{
    const uint32_t part = armv7m_is_v81(c) ? 0xBD22u : armv7m_is_v8(c) ? 0xBD21u : m7;
    const uint8_t k_id[12] = {4u,    0u, 0u,    0u, (uint8_t)part, (uint8_t)(part >> 8),
                              0x0Bu, 0u, 0x0Du, armv7m_is_v8(c) ? 0x90u : 0xE0u, 0x05u,
                              0xB1u};

    return r < 0xFD0u ? 0u : k_id[(r - 0xFD0u) >> 2];
}

/* What there is of the Secure state's is for that state, and for a debugger. */
static bool shown(const armv7m_cpu_t *c)
{
    return armv7m_is_tz(c) && (in_secure(c) || c->tu.mode == ARMV7M_TU_OUT);
}

/*
 * What of DEMCR is not the Non-secure state's where DebugMonitor is the Secure one's:
 * all that has to do with it by the manual, MON_EN by an M55, and nothing by an M33
 * (tz_dbg.c).
 */
static uint32_t withheld(const armv7m_cpu_t *c)
{
    return armv7m_is_tz(c) && armv7m_is_v81(c) && !in_secure(c) &&
                   c->tu.mode != ARMV7M_TU_OUT && armv7m_dbg_sdme(c)
               ? MON_EN | UMON_EN
               : 0u;
}

static uint32_t demcr(const armv7m_cpu_t *c)
{
    return (c->dbg.demcr & ~withheld(c)) | (armv7m_tu_enabled() ? TRCENA : 0u) |
           (armv7m_dbg_sdme(c) ? SDME : 0u) |
           (bit_get(c->pending, ARMV7M_EXC_DEBUGMON) ? MON_PEND : 0u);
}

static void demcr_write(armv7m_cpu_t *c, uint32_t v)
{
    uint32_t kept = VC_ALL | (armv7m_is_v8(c) ? VC_SFERR : 0u) |
                    ((MON_EN | MON_STEP | (armv7m_is_v81(c) ? UMON_EN : 0u)) & ~withheld(c));

    if (!armv7m_is_v81(c) || (v & MONPRKEY) == 0u) {
        kept |= MON_REQ;
        pend(c, (v & MON_PEND) != 0u);
    }
    c->dbg.demcr = (c->dbg.demcr & ~kept) | (v & kept);
    armv7m_tu_enable(c, (v & TRCENA) != 0u);
}

static uint32_t dhcsr(armv7m_cpu_t *c)
{
    const bool out = c->tu.mode == ARMV7M_TU_OUT;
    const uint32_t kept = c->dbg.dhcsr;

    c->dbg.dhcsr &= ~S_RESTART_ST;

    /* An M33 has no transfer ready for who has not asked for one. */
    return kept | (c->dbg.debugger ? C_DEBUGEN : 0u) |
           (c->dbg.debugger && out ? S_HALT : 0u) |
           (!armv7m_is_v8(c) || armv7m_is_v81(c) || out ? S_REGRDY : 0u) |
           (c->lockup ? S_LOCKUP : 0u) |
           (armv7m_is_tz(c) && secure_allowed(c) ? S_SDE : 0u) |
           (armv7m_is_v81(c) && !(armv7m_is_tz(c) && secure_allowed(c)) ? S_FPD : 0u) | S_RETIRE_ST;
}

static void dhcsr_write(armv7m_cpu_t *c, uint32_t v)
{
    const uint32_t stall = armv7m_is_tz(c) && secure_allowed(c) ? C_SNAPSTALL : 0u;

    if ((v >> 16) != 0xA05Fu) {
        return;
    }
    /* Without a debugger, which would be one to keep C_DEBUGEN, each core keeps its own
     * of the three. */
    c->dbg.dhcsr = (v & (armv7m_is_v81(c)  ? C_HALT
                         : armv7m_is_v8(c) ? C_HALT | C_STEP | C_MASKINTS | stall
                                           : C_MASKINTS)) |
                   (armv7m_is_v8(c) && (c->dbg.dhcsr & ~v & C_HALT) != 0u ? S_RESTART_ST : 0u);
    if (c->dbg.debugger && (v & C_HALT) != 0u && c->tu.mode != ARMV7M_TU_OUT) {
        event(c, HALTED);
        armv7m_tu_look(c);
    }
}

/* What an M33 and an M55 say that a debugger may do, which is everything but what
 * DAUTHCTRL has taken back. */
static uint32_t dauthstatus(const armv7m_cpu_t *c)
{
    uint32_t v = 0x0Fu;

    if (armv7m_is_tz(c)) {
        const bool all = secure_allowed(c);

        v |= (all ? 3u : 2u) << 4 |
             /* Who may stop it may look: an M33 says so, and an M55 each by itself. */
             ((all && !armv7m_is_v81(c)) ||
                      (c->dbg.dauth & (SPNIDENSEL | INTSPNIDEN)) != SPNIDENSEL
                  ? 3u
                  : 2u)
                 << 6;
    }
    return armv7m_is_v81(c) ? v << 16 | v : v;
}

bool armv7m_dbg_waits(const armv7m_cpu_t *c, uint32_t r)
{
    return r == DEMCR || (r == DHCSR && c->dbg.debugger);
}

bool armv7m_dbg_read(armv7m_cpu_t *c, uint32_t r, uint32_t *out)
{
    switch (r) {
    case DFSR:
        *out = c->dbg.dfsr;
        return true;
    case DHCSR:
        *out = dhcsr(c);
        return true;
    case DCRDR:
        *out = c->dbg.dcrdr;
        return true;
    case DEMCR:
        *out = demcr(c);
        return true;
    case DAUTHCTRL:
        *out = shown(c) ? c->dbg.dauth : 0u;
        return true;
    case DSCSR: /* CDSKEY, and CDS: whose the core is. A debugger's alone */
        *out = !armv7m_is_tz(c) || c->tu.mode != ARMV7M_TU_OUT ? 0u
               : in_secure(c)                                 ? 0x00030000u
                                                              : 0x00020000u;
        return true;
    case DAUTHSTATUS:
        *out = armv7m_is_v8(c) ? dauthstatus(c) : 0u;
        return true;
    default: /* DDEVARCH is with the processor's own (armv7m_nvic.c) */
        if (r < 0xFD0u || (r & 3u) != 0u) {
            return false;
        }
        *out = id_register(c, r, 0xB00Cu);
        return true;
    }
}

bool armv7m_dbg_write(armv7m_cpu_t *c, uint32_t r, uint32_t v)
{
    switch (r) {
    case DFSR:
        c->dbg.dfsr &= ~v;
        return true;
    case DHCSR:
        dhcsr_write(c, v);
        return true;
    case DCRDR:
        c->dbg.dcrdr = v;
        return true;
    case DEMCR:
        demcr_write(c, v);
        return true;
    case DAUTHCTRL:
        if (shown(c)) {
            c->dbg.sdme = armv7m_dbg_sdme(c);
            c->dbg.dauth = v & (armv7m_is_v81(c) ? 0x70Fu : 0x0Fu);
        }
        return true;
    case DSCSR:
        return true;
    default:
        return false;
    }
}

uint32_t armv7m_fpb_read(const armv7m_cpu_t *c, uint32_t r)
{
    const uint32_t n = (r - 0x008u) >> 2;

    if (r == 0u) { /* version 2, and eight of them: no literals, and nothing remapped */
        return 0x10000080u | (c->dbg.fp_on ? 1u : 0u);
    }
    if (r >= 0x008u && n < ARMV7M_FPB_CODE) {
        /* Its address is an M7's only with the bit that turns it on. */
        return armv7m_is_v8(c) || (c->dbg.fp_comp[n] & 1u) != 0u ? c->dbg.fp_comp[n] : 0u;
    }
    if (r == 0xFB4u) {
        return armv7m_is_v8(c) || c->tu.mode == ARMV7M_TU_OUT ? 0u : c->dbg.fp_locked ? 3u : 1u;
    }
    if (r == DEVARCH) {
        return armv7m_is_v8(c) ? 0x47701A03u : 0u;
    }
    return id_register(c, r, 0xB00Eu);
}

void armv7m_fpb_write(armv7m_cpu_t *c, uint32_t r, uint32_t v)
{
    const uint32_t n = (r - 0x008u) >> 2;

    if (r == 0xFB0u) { /* an M7's lock, which a program has and a debugger has not */
        c->dbg.fp_locked = !armv7m_is_v8(c) && v != 0xC5ACCE55u;
        return;
    }
    if (c->dbg.fp_locked && c->tu.mode != ARMV7M_TU_OUT) {
        return;
    }
    if (r == 0u) {
        if ((v & 2u) != 0u) { /* KEY */
            c->dbg.fp_on = (v & 1u) != 0u;
        }
    } else if (r >= 0x008u && n < ARMV7M_FPB_CODE) {
        c->dbg.fp_comp[n] = v;
    }
    armv7m_tu_look(c);
}

#endif /* ARMV7M_TU */
