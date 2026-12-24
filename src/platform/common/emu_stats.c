/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_stats.c - the run summary and the JIT statistics, shared.
 *
 * **Neither of these is a frontend's or a platform's.** The counters
 * come from the dispatch loop in src/emu/emu_jit.c, which every frontend
 * and every host share, so a copy of the printing in each platform was
 * two copies of one thing -- and the F746's was guarded on the RV32
 * frontend, so a G4MH firmware ran a Thumb-2 JIT and reported nothing
 * about it. That is the frontend with no reference model, where "is
 * translation being exercised at all" is the number that matters most.
 *
 * What stays with the platform is the *frontend-specific* half: the
 * RV32 backend's helper-call counts, its passthrough arming, and its
 * hot-register histogram have no framework equivalent, because no other
 * backend has them.
 */

#include "emu_console.h"

#include "emu/emu_ir.h"
#include "emu/emu_jit.h"

void emu_print_run_summary(uint64_t retired, uint64_t host_cycles)
{
    {
        char n[21];

        emu_console_printf("\n-- done --\n  retired  %s instructions\n",
                           emu_u64_str(n, (unsigned long long)retired));
    }

    /*
     * A host with no cycle counter worth quoting passes 0, and gets
     * neither line rather than "0 cycles" and a ratio of 0.00 -- a
     * number that looks measured and is not.
     */
    if (host_cycles == 0u || retired == 0u) {
        return;
    }

    {
        char n[21];

        emu_console_printf("  host     %s cycles\n",
                           emu_u64_str(n, (unsigned long long)host_cycles));
    }

    /*
     * Host cycles per emulated guest instruction, x100 so the fractional
     * part survives integer division -- picolibc is built without float
     * formatting, which is right on a part whose FPU is single precision
     * and whose guest owns it.
     */
    const uint32_t x100 = (uint32_t)(host_cycles * 100u / retired);

    emu_console_printf("  ratio    %u.%02u host cycles per guest instruction\n",
                       (unsigned)(x100 / 100u), (unsigned)(x100 % 100u));
}

bool emu_print_jit_stats(void)
{
    emu_jit_stats_t js;

    emu_jit_get_stats(&js);

    /*
     * `code_size` is the test for "there is a JIT here": the framework
     * only has a buffer once a backend initialised one, and it is zero
     * on an interpreter build -- so this needs to name no backend.
     */
    /*
     * Nothing translated and no block entered: either there is no JIT
     * here or it was never asked to do anything, and a block of zeros
     * says neither. code_size alone is not the test -- a backend
     * allocates its buffer at init, so an interpreter run reports a
     * cache size and nothing in it.
     */
    if (js.translations == 0u && js.block_entries == 0u) {
        return false;
    }

    emu_console_printf("\n-- jit --\n"
                       "  blocks   %u\n"
                       "  code     %u/%u bytes\n"
                       "  blks/xlat %u\n"
                       "  compact  %u (%u evicted)\n"
                       "  flushes  %u\n",
                       (unsigned)js.blocks, (unsigned)js.code_used,
                       (unsigned)js.code_size, (unsigned)js.translations,
                       (unsigned)js.compactions, (unsigned)js.evictions,
                       (unsigned)js.flushes);

    /*
     * Read this before believing a passing test. A backend that declines
     * everything and falls back passes every suite while proving nothing
     * about the translator -- `interp` against the retired count is what
     * says whether translation is being exercised.
     *
     * declined and overflowed stay apart: "nothing translatable here" and
     * "the buffer filled" are different outcomes needing different
     * recoveries, and conflating them once cost 65% of all host cycles
     * with every test still passing.
     */
    /*
     * `links` beside the entries on purpose: the two are the whole
     * story of chaining. An exit patched to jump straight into its
     * successor removes a dispatch, so entries falling while links rise
     * is what the optimisation doing its job looks like -- and a
     * chaining that never fires looks exactly like one that does not
     * pay unless both numbers are in front of you.
     */
    /*
     * `cached` beside `declined` for the same reason `links` sits beside
     * the entries: it is the negative cache's whole story. A translation
     * attempt that produced nothing was the largest term in a Linux run,
     * so `declined` falling while `cached` rises is what the fix working
     * looks like -- and a cache that never hits is indistinguishable
     * from one that does not pay unless both are printed.
     */
    /*
     * A line a call: the console's buffer holds 191 characters, and these
     * three were one call until a long run's counts cut its last newline
     * and glued the thrash line onto the blk entr line
     * (scripts/check-console-width.py).
     */
    emu_console_printf("  interp   %u instructions fell back (cold %u)\n",
                       (unsigned)js.interp_fallbacks, (unsigned)js.cold);
    emu_console_printf("  declined %u (cached %u) overflow %u\n",
                       (unsigned)js.declined, (unsigned)js.declined_cached,
                       (unsigned)js.overflowed);
    emu_console_printf("  blk entr %u  links %u (missed %u, no slot %u)  "
                       "entry stops %u  ibtc %u  caps %u\n",
                       (unsigned)js.block_entries, (unsigned)js.links,
                       (unsigned)js.link_missed, (unsigned)js.no_chain_slot,
                       (unsigned)js.entry_stops, (unsigned)js.ibtc_hits,
                       (unsigned)js.cap_continues);
    /*
     * The thrash fallback, beside the same counts for a declined pc: a
     * hot set larger than the buffer shows as pcs given up on and their
     * dispatches interpreted, where it used to show only as compactions.
     */
    emu_console_printf("  thrash   %u (cached %u, retries %u)\n",
                       (unsigned)js.thrashed, (unsigned)js.thrash_cached,
                       (unsigned)js.thrash_retries);

#ifdef EMU_JIT_DIFF
    /*
     * Both, because "declined everything" and "agreed with everything"
     * are the same silence. The line went missing when the board's and
     * the host's reports became one (8f55ed0), and the documents went on
     * saying it was here.
     */
    emu_console_printf("  jit-diff checked %u declined %u\n",
                       (unsigned)js.diff_checked, (unsigned)js.diff_declined);
#endif

#ifdef EMU_JIT_PROFILE
    /*
     * Host cycles by phase, and the framework's rather than a frontend's:
     * translation reaching 65% of all host cycles is a defect this tree
     * has actually had, and no frontend could have reported it.
     */
    emu_console_printf("  cyc xlat %u compact %u\n", (unsigned)js.cyc_translate,
                       (unsigned)js.cyc_compact);
#endif
    return true;
}

void emu_print_loop_stats(uint64_t retired)
{
#if defined(EMU_IR_LOOP_SHAPE) && EMU_IR_LOOP_SHAPE
    emu_ir_opt_stats_t o;
    emu_ir_kernel_stats_t k;
    uint32_t loops = 0u, shaped = 0u;
    uint64_t in = 0u;
    char n[21];

    emu_ir_opt_totals(&o);
    emu_ir_kernel_stats(&k);
    for (uint32_t i = 0; i < EMU_IR_LOOP_KINDS; i++) {
        loops += o.loop_shape[i];
        if (i < EMU_IR_LOOP_AFFINE) {
            shaped += o.loop_shape[i];
            in += k.insns[i];
        }
    }
    if (loops == 0u) {
        return;
    }
    /* A loop translated again is counted again, as the blocks are above. */
    emu_console_printf("\n-- autovectorisation --\n"
                       "  loops    %u translated, %u with a kernel\n",
                       (unsigned)loops, (unsigned)o.kernels);
    /*
     * The rest by the first thing that kept each scalar, in the order
     * emu_ir_loop_shape asks. `shape`: a kernel's, but of a kind that is
     * off, without a RAM window, or of a form no kernel has.
     */
    emu_console_printf("  scalar   shape %u  affine %u  call %u  fp %u  side exit %u"
                       "  carried %u  address %u  exit %u  flags %u\n",
                       (unsigned)(shaped - o.kernels),
                       (unsigned)o.loop_shape[EMU_IR_LOOP_AFFINE],
                       (unsigned)o.loop_shape[EMU_IR_LOOP_NO_CALL],
                       (unsigned)o.loop_shape[EMU_IR_LOOP_NO_FP],
                       (unsigned)o.loop_shape[EMU_IR_LOOP_NO_SIDE],
                       (unsigned)o.loop_shape[EMU_IR_LOOP_NO_CARRIED],
                       (unsigned)o.loop_shape[EMU_IR_LOOP_NO_ADDR],
                       (unsigned)o.loop_shape[EMU_IR_LOOP_NO_EXIT],
                       (unsigned)o.loop_shape[EMU_IR_LOOP_NO_FLAGS]);
    if (k.full != 0u) {
        emu_console_printf("  full     %u loops left scalar: the table holds %u\n",
                           (unsigned)k.full, (unsigned)EMU_IR_KERNELS);
    }
    if (k.kernels == 0u) {
        return;
    }
    emu_console_printf("  kernels  %u: dot16 %u  dot16-f %u  copy-nul %u  copy %u  fill %u\n",
                       (unsigned)k.kernels, (unsigned)k.made[EMU_IR_LOOP_DOT16],
                       (unsigned)k.made[EMU_IR_LOOP_DOT16_F],
                       (unsigned)k.made[EMU_IR_LOOP_COPY_NUL],
                       (unsigned)k.made[EMU_IR_LOOP_COPY],
                       (unsigned)k.made[EMU_IR_LOOP_FILL]);
    /* A kernel that never runs reads 0 here. */
    emu_console_printf("  called   %s iterations, in %u of %u calls\n",
                       emu_u64_str(n, (unsigned long long)k.iters), (unsigned)k.runs,
                       (unsigned)k.calls);
    emu_console_printf("  inline   %s iterations, in loops emitted in their block\n",
                       emu_u64_str(n, (unsigned long long)k.inline_iters));
    /*
     * The figure to read first: the instructions those iterations stand
     * for, and their share. None is given where it could not be one --
     * the counts here outlive a reload, and `retired` does not.
     */
    emu_console_printf("  covered  %s instructions", emu_u64_str(n, (unsigned long long)in));
    if (retired != 0u && in <= retired) {
        const uint32_t x100 = (uint32_t)(in * 10000u / retired);

        emu_console_printf(", %u.%02u%% of the run", (unsigned)(x100 / 100u),
                           (unsigned)(x100 % 100u));
    }
    emu_console_printf("\n");
#else
    (void)retired;
#endif
}
