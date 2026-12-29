/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_pm.c - the performance counters (R01UH0923EJ0130 3.2.3.9, and
 * R01UH0865EJ0140 3.8 for the modes they count in).
 *
 * Eight channels, each a PMCTRLn that says whether it counts and what, a
 * PMCOUNTn that holds the total and a PMSUBCNDn that narrows two of the
 * events to one channel. What is sourced is what an emulator can report
 * honestly: instructions, its own idea of cycles, which is the same
 * number, and the exceptions it takes. Cache misses, branch predictions
 * and stalls have no counterpart here and stay at 0, which a guest cannot
 * tune against; a plausible figure it could.
 *
 * **Nothing is paid an instruction.** `retired` counts them already, so a
 * counter is brought up to it when something looks or when what it counts
 * by changes: between those the difference is one mode's. A loop over
 * eight channels at every instruction would be the cost the contract
 * forbids, and one flag test at every slice was the resolution before.
 */

#include "g4mh/g4mh_cpu.h"

static void add(g4mh_cpu_t *c, unsigned n, uint64_t k)
{
    uint32_t *const r = c->sr[G4MH_SELID_PM];
    const uint64_t sum = (uint64_t)r[G4MH_SR_PMCOUNT0 + n] + k;

    r[G4MH_SR_PMCOUNT0 + n] = (uint32_t)sum;
    if ((sum >> 32) != 0u) {
        r[G4MH_SR_PMCTRL0 + n] |= G4MH_PMCTRL_OVF;
    }
}

/* CND, if channel `n` counts in the time of `who`, or ~0. */
static uint32_t counts(const g4mh_cpu_t *c, unsigned n, uint32_t who)
{
    const uint32_t ctl = c->sr[G4MH_SELID_PM][G4MH_SR_PMCTRL0 + n];

    return ((ctl & G4MH_PMCTRL_CEN) != 0u && (who == 0u || (ctl & who) != 0u))
               ? (ctl >> G4MH_PMCTRL_CND_SH) & G4MH_PMCTRL_CND_MSK
               : ~0u;
}

uint32_t g4mh_pm_who(const g4mh_cpu_t *c)
{
    switch (c->vm) {
    case G4MH_VM_HOST:
        return G4MH_PMCTRL_HE;
    case G4MH_VM_GUEST:
        return G4MH_PMCTRL_GE(G4MH_PSWH_GPID(c->sr[0][G4MH_SR_PSWH]));
    default:
        return 0u;
    }
}

EMU_NOINLINE void g4mh_pm_settle_at(g4mh_cpu_t *c, uint64_t upto)
{
    const uint32_t who = c->pm_late != 0u ? c->pm_late : g4mh_pm_who(c);

    c->pm_late = 0u;
    if (upto <= c->pm_from) {
        return;
    }
    for (unsigned n = 0u; c->pm_active && n < G4MH_PM_CHANNELS; n++) {
        const uint32_t cnd = counts(c, n, who);

        if (cnd == G4MH_PM_CND_CYCLE || cnd == G4MH_PM_CND_INSN) {
            add(c, n, upto - c->pm_from);
        }
    }
    c->pm_from = upto;
}

void g4mh_pm_settle(g4mh_cpu_t *c)
{
    g4mh_pm_settle_at(c, c->retired);
}

void g4mh_pm_refresh(g4mh_cpu_t *c)
{
    c->pm_active = false;
    for (unsigned n = 0u; n < G4MH_PM_CHANNELS; n++) {
        if ((c->sr[G4MH_SELID_PM][G4MH_SR_PMCTRL0 + n] & G4MH_PMCTRL_CEN) !=
            0u) {
            c->pm_active = true;
        }
    }
}

/* One `event`, of interrupt channel `ch`, in the time of `who`. */
static void event(g4mh_cpu_t *c, uint32_t ev, uint32_t ch, uint32_t who)
{
    for (unsigned n = 0u; n < G4MH_PM_CHANNELS; n++) {
        const uint32_t sub = c->sr[G4MH_SELID_PMSUB][n];

        if (counts(c, n, who) != ev) {
            continue;
        }
        /* "The channel number to be counted is limited" (table 3.93). */
        if ((ev == G4MH_PM_CND_EIINT && (sub & 0x1000u) != 0u &&
             (sub & 0xFFFu) != ch) ||
            (ev == G4MH_PM_CND_FEINT && (sub & 0x10u) != 0u &&
             (sub & 0xFu) != ch)) {
            continue;
        }
        add(c, n, 1u);
    }
}

/*
 * An exception has been entered, in the mode that handles it, which is the
 * one it is billed to (3.8.1.2). Terminating are the interrupts, a system
 * error on the way to a register bank and a refused read of a table; the
 * rest are resumable or pending, HVTRAP among them.
 */
EMU_NOINLINE void g4mh_pm_exception(g4mh_cpu_t *c, uint32_t cause)
{
    const uint32_t code = G4MH_EXC_CODE(cause);
    const uint32_t who = g4mh_pm_who(c);
    const bool ei =
        code >= G4MH_EXC_EIINT_BASE && code < G4MH_EXC_SYSCALL;
    const bool fe = code >= G4MH_EXC_FEINT && code < G4MH_EXC_FEINT + 0x10u;
    const bool bg = G4MH_EXC_IS_BG(code);

    if (ei) {
        event(c, G4MH_PM_CND_EIINT, code - G4MH_EXC_EIINT_BASE, who);
    }
    if (fe) {
        event(c, G4MH_PM_CND_FEINT, code - G4MH_EXC_FEINT, who);
    }
    if (bg) {
        /* The guest it ended, whose GPID PSWH still has, and the one it is
         * an interrupt of. */
        event(c, G4MH_PM_CND_BG_ENDED, 0u,
              G4MH_PMCTRL_GE(G4MH_PSWH_GPID(c->sr[0][G4MH_SR_PSWH])));
        event(c, G4MH_PM_CND_BG_OF, 0u, G4MH_PMCTRL_GE((cause >> 16) & 7u));
    }
    event(c,
          (ei || fe || bg || code == G4MH_EXC_FENMI ||
           code == G4MH_EXC_SYSERR_BANK || G4MH_EXC_IS_MDP_TABLE(code))
              ? G4MH_PM_CND_TERMINATING
              : G4MH_PM_CND_RESUMABLE,
          0u, who);
}
