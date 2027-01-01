/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_run.c - the guest execution loop, shared by the firmware and the
 * host runner.
 *
 * Run the guest in slices, advance its clock, service whatever the
 * platform has running beside it, and say why it stopped.
 *
 * Why slices at all: the emulator has other work -- an IP stack that
 * advances only when called, a debugger that may want to interrupt -- and
 * a guest running flat out would never yield. The slice is the whole
 * schedule.
 *
 * **Compare the running total against the cap, never a budget counted
 * down to zero.** A block backend may retire *more* than the slice it was
 * given, because it can only stop between blocks, so a remaining-budget
 * subtraction goes below zero and wraps -- and the guest then runs on
 * correctly while the cap silently stops existing. That was reachable
 * only by the two riscv-tests that depend on the cap to terminate, and
 * was invisible for the life of the project because the interpreter lands
 * on it exactly. It is written once here now, rather than twice.
 */

#include "emu_run.h"
#include "emu_debug.h"
#include "emu_board.h"
#include "emu_console.h"

/*
 * Idle is the end of the run unless a pin can still wake it: with the
 * board's NMI source armed, a core parked in WFI waits for a press. A
 * halted one is finished whatever arrives.
 */
static bool waits_for_nmi(emu_system_t *sys, const emu_run_env_t *env)
{
    emu_cpu_status_t st;

    if (env->nmi_pending == NULL) {
        return false;
    }
    emu_core_status(&sys->core[0], &st);
    return st.state == EMU_STATE_WFI;
}

/*
 * Has a guest asked for a reset that starts it again? A core that has stopped
 * gives its slice back short, so nothing is asked until one has; and where
 * there are several, a system reset has stopped them all.
 */
static bool restarts(emu_system_t *sys)
{
    for (unsigned i = 0; i < sys->ncores; i++) {
        emu_cpu_status_t st;

        emu_core_status(&sys->core[i], &st);
        if (st.reset_by != NULL && st.restarts) {
            return true;
        }
    }
    return false;
}

emu_run_outcome_t emu_run_system(emu_system_t *sys, const emu_run_env_t *env,
                                 uint64_t *retired_total)
{
    /* Once in a run, which a guest's restart goes on with. */
    uint64_t nmi_at = (env->nmi_at > *retired_total) ? env->nmi_at : 0u;

    for (;;) {
        uint32_t did = 0u;
        uint32_t slice = env->slice;
        bool all_idle = false;

        /*
         * Clamp the slice to what is left of the cap, so a run stops near
         * it rather than a whole slice past. It is a bound on overshoot,
         * not the termination test -- that is the `>=` below, and
         * confusing the two is the defect this file's header records.
         */
        if (env->max_insn != 0u) {
            const uint64_t left = (uint64_t)env->max_insn - *retired_total;

            if ((uint64_t)slice > left) {
                slice = (uint32_t)left;
            }
        }
        if (nmi_at != 0u && nmi_at > *retired_total &&
            (uint64_t)slice > nmi_at - *retired_total) {
            slice = (uint32_t)(nmi_at - *retired_total);
        }

        (void)emu_debug_run(sys, slice, &did, &all_idle);
        *retired_total += did;

        /* The NMI pin, once, at the count asked (--nmi-at). */
        if (nmi_at != 0u && *retired_total >= nmi_at) {
            nmi_at = 0u;
            if (!emu_core_set_nmi(&sys->core[0])) {
                emu_console_printf(
                    "emu: --nmi-at: this frontend has no NMI pin\n");
            }
            /* An idle core may now have an interrupt to take. */
            all_idle = false;
        }
        /* And the board's own pin, a press since the last slice. */
        if (env->nmi_pending != NULL && env->nmi_pending()) {
            if (!emu_core_set_nmi(&sys->core[0])) {
                emu_console_printf(
                    "emu: the NMI button: this frontend has no NMI pin\n");
            }
            all_idle = false;
        }

        /*
         * The platform's own work, then the debugger's. Two calls
         * because they are two questions: an IP stack that must be
         * pumped, and a stub that may have a client waiting.
         */
        emu_board_poll();
        emu_debug_poll();

        /*
         * Before an image that arrived in the same slice: what a reset
         * leaves standing is this guest's (emu_cpu_status_t::restarts). And
         * after the cap, or a guest that only resets would never meet it.
         */
        if (did < slice && restarts(sys) &&
            (env->max_insn == 0u || *retired_total < (uint64_t)env->max_insn)) {
            return EMU_RUN_OUTCOME_RESTART;
        }

        /*
         * An image can arrive at any point, and the caller has to rebuild
         * the address space around it -- which is why this is a return
         * rather than something handled here. A reload that only the run
         * loop could see would never happen: a harness uploads *between*
         * runs, when the loop has already exited.
         */
        if (env->take_upload != NULL && env->take_upload()) {
            return EMU_RUN_OUTCOME_RELOAD;
        }

        if ((env->max_insn != 0u && *retired_total >= (uint64_t)env->max_insn) ||
            (env->enough != NULL && env->enough())) {
            return EMU_RUN_OUTCOME_CAPPED;
        }

        if (env->advance_time != NULL) {
            env->advance_time(sys, *retired_total, did);
        }

        /*
         * Idle is the end of the run, and it covers both ways a guest can
         * be finished: halted, or parked in WFI with nothing left that
         * could deliver an interrupt. emu_system_step decides it per core
         * and reports the conjunction, so a multicore guest ends when the
         * last live core does rather than when the first stops.
         */
        if (all_idle && !waits_for_nmi(sys, env)) {
            return EMU_RUN_OUTCOME_HALTED;
        }
    }
}
