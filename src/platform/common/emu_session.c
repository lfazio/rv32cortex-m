/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_session.c - see emu_session.h for why the middle of the two runners
 * is one file and their two ends are not.
 */

#include "emu_session.h"
#include "emu_board.h"
#include "emu_console.h"

#include "board.h"

#if EMU_NET
#include "emu_net.h"
#endif

#include "emu/emu_elf.h"
#include "emu/emu_ir.h"
#include "emu/emu_ir_bytes.h"
#include "emu/emu_jit.h"
#include "emu/emu_memmap.h"

#if EMU_PAIR_STATS
#include "emu/emu_pairstats.h"
#endif

/*
 * Its own conditional, not the one above. Tucking this inside
 * EMU_PAIR_STATS made the declaration depend on an unrelated option
 * being on, so the build failed on an implicit declaration in exactly
 * the configuration the header was added for.
 */
#if EMU_JIT_HOT_REG_STATS
#include "emu/emu_regstats.h"
#endif

#include <string.h>

static void fail(const emu_session_cfg_t *cfg, const char *msg,
                 const char *detail)
{
    if (cfg->fail != NULL) {
        cfg->fail(msg, detail);
    }
}

/*
 * Place the image, and say where the guest starts.
 *
 * Three cases, and the third is the one that reads as doing nothing:
 *
 *   ELF            placed by its program headers, entry from e_entry.
 *                  emu_elf_map rather than emu_elf_load when the caller
 *                  gave a RAM window, so a board maps its flash-resident
 *                  text instead of copying 345 KiB into 243 KiB.
 *
 *   flat, moved    written into the bus. A guest linked to run from RAM
 *                  needs this, and riscv-tests are exactly that -- they
 *                  also write to their own image, which the read-only
 *                  window would fault.
 *
 *   flat, in place nothing to do: the window at the map's rom_base *is*
 *                  this buffer, so the bytes are already where the guest
 *                  will fetch them.
 */
static bool place_image(emu_system_t *sys, const emu_session_cfg_t *cfg,
                        uint32_t *entry_out)
{
    const uint32_t rom = emu_guest_map()->rom_base;
    const uint32_t load = (cfg->load_addr != 0u) ? cfg->load_addr : rom;
    uint32_t entry = cfg->entry;
    emu_bus_t *const bus = sys->core[0].bus;

    if (emu_elf_is_elf(cfg->image, cfg->image_size)) {
        uint32_t e = 0u;
        const char *err;

        if (cfg->ram_size != 0u && load == rom) {
            /*
             * On every core's bus: what is mapped and not copied is a region
             * of its own, and a core whose table lacks it faults at its
             * first fetch. What goes to RAM is copied again, the same bytes
             * to the one RAM there is, before anything runs.
             */
            err = NULL;
            for (unsigned i = 0; i < sys->ncores && err == NULL; i++) {
                err = emu_elf_map(sys->core[i].bus, cfg->image, cfg->image_size,
                                  cfg->ops->elf_machine, cfg->ops->elf_machine_alt,
                                  cfg->ram_base, cfg->ram_size, &e, NULL);
            }
        } else {
            err = emu_elf_load(bus, cfg->image, cfg->image_size,
                               cfg->ops->elf_machine, cfg->ops->elf_machine_alt,
                               &e, NULL);
        }
        if (err != NULL) {
            fail(cfg, "elf", err);
            return false;
        }
        if (entry == 0u) {
            entry = e;
        }
    } else if (load != rom) {
        if (!emu_bus_load(bus, load, cfg->image, cfg->image_size)) {
            fail(cfg, "image does not fit at the load address", NULL);
            return false;
        }
        if (entry == 0u) {
            entry = load;
        }
    } else if (entry == 0u) {
        entry = load;
    }

    *entry_out = entry;
    return true;
}

/*
 * The frontend's own devices, onto every core's bus.
 *
 * Not emu_system_open, which also *opens* the cores: a reload replaces
 * the guest and not the machine, and re-opening would take the cores out
 * from under the gdb stub that is pointed at them.
 */
static bool add_devices(emu_system_t *sys, const emu_session_cfg_t *cfg)
{
    const emu_cpu_ops_t *const ops = sys->ops;

    for (unsigned i = 0; i < sys->ncores; i++) {
        emu_bus_t *const bus = &cfg->buses[i];

        if (ops->set_image != NULL) {
            ops->set_image(cfg->image, cfg->image_size);
        }
        if ((ops->add_shared_devices != NULL &&
             !ops->add_shared_devices(bus)) ||
            (ops->add_core_devices != NULL &&
             !ops->add_core_devices(sys->core[i].cpu, bus, i))) {
            fail(cfg, "the frontend's devices do not fit on the bus", NULL);
            return false;
        }
    }
    return true;
}

/*
 * Clear RAM, place the image, reset and boot: the half of a reload that
 * a first start also does.
 *
 * Split from add_devices because emu_system_open *already* adds them --
 * calling both is how this first went wrong, and it presents as "the
 * frontend's devices do not fit on the bus" with seven of sixteen regions
 * used, which reads as a size problem and is a duplicate one.
 */
static uint32_t g_entry; /* where the image that runs was started */

static bool begin(emu_system_t *sys, const emu_session_cfg_t *cfg);

static bool finish(emu_system_t *sys, const emu_session_cfg_t *cfg)
{
    /* Before the image, because an ELF's segments and its .bss land in
     * here and zeroing afterwards would erase them. */
    if (cfg->ram_host != NULL && cfg->ram_size != 0u) {
        memset(cfg->ram_host, 0, cfg->ram_size);
    }

    if (!place_image(sys, cfg, &g_entry)) {
        return false;
    }
    return begin(sys, cfg);
}

/* Reset and boot what is in memory: a start's second half, and all of a
 * restart. */
static bool begin(emu_system_t *sys, const emu_session_cfg_t *cfg)
{

    /*
     * Cleared *before* the image is placed would be wrong -- an ELF's
     * segments land in it -- so this is here, between the two.
     */
    emu_system_reset(sys, g_entry);

    /*
     * The device tree goes at the top of RAM, below which the frontend
     * puts the stack. Aligned to 8: the FDT header requires it, and a
     * misaligned blob is rejected by every parser with a message about
     * a bad magic rather than about alignment.
     */
    emu_boot_info_t boot = {
        .ram_base = cfg->ram_base,
        .ram_size = cfg->ram_size,
        .dtb = 0u,
        .supervisor = cfg->supervisor,
        .image = cfg->image,
        .image_size = cfg->image_size,
    };

    if (cfg->dtb != NULL && cfg->dtb_size != 0u && cfg->ram_size != 0u) {
        emu_bus_t *const bus = sys->core[0].bus;
        const uint32_t at =
            ((cfg->ram_base + cfg->ram_size) - cfg->dtb_size) & ~7u;

        if (at < cfg->ram_base) {
            fail(cfg, "dtb", "does not fit in guest RAM");
            return false;
        }
        for (uint32_t i = 0; i < cfg->dtb_size; i++) {
            if (emu_bus_write(bus, at + i, 1u, cfg->dtb[i]) != EMU_FAULT_NONE) {
                fail(cfg, "dtb", "could not be written to guest RAM");
                return false;
            }
        }
        boot.dtb = at;
    }

    emu_system_boot(sys, &boot);

    /*
     * Every translation is stale: a new image at the same guest
     * addresses is precisely the case a JIT cannot detect for itself.
     * Reset already flushes on both backends, and this covers a frontend
     * whose reset does not.
     */
    emu_system_invalidate(sys, 0u, 0xFFFFFFFFu);
    return true;
}

/*
 * A reload rebuilds the buses, so the frontend's devices have to go back
 * on -- emu_bus_init cleared the table. The cores are *not* re-opened:
 * the guest changes, the machine does not, and re-opening would take them
 * out from under the gdb stub that is pointed at them.
 */
bool emu_session_reload(emu_system_t *sys, const emu_session_cfg_t *cfg)
{
    return add_devices(sys, cfg) && finish(sys, cfg);
}

/*
 * The guest asked for a system reset (emu_cpu_status_t::restarts).
 *
 * **Memory stays as it was**, which is what a reset means to a program: a
 * count of starts in RAM that no crt0 clears, a boot loader's message to the
 * application. So nothing is placed again either, and a guest whose .data was
 * loaded where it runs, with no copy to start from, finds it as it left it --
 * as on a part. The buses and what is on them stay; the devices that the
 * platform has are put back as a reset finds them.
 */
bool emu_session_restart(emu_system_t *sys, const emu_session_cfg_t *cfg)
{
    if (cfg->uart != NULL) {
        emu_uart_reset(cfg->uart);
    }
    return begin(sys, cfg);
}

/*
 * The console, kept so the run loop can poll it for input without every
 * caller having to hold the pointer. See emu_session_poll_uart.
 */
static emu_uart_t *g_uart;

/*
 * Look for an arriving byte, and raise the receive interrupt if one has.
 *
 * The transport is polled, so this is the only thing that ever notices;
 * a guest that enables the receive interrupt and waits is waiting for
 * something nothing else can cause.
 */
void emu_session_poll_uart(void)
{
    if (g_uart != NULL) {
        emu_uart_poll(g_uart);
    }
}

#if EMU_JIT_DUMP
#if defined(EMU_PC_PROFILE) && EMU_PC_PROFILE
extern volatile uint32_t g_pc_profile_n; /* the tick's sample count */
#define JIT_DUMP_SAMPLES() ((unsigned)g_pc_profile_n)
#define JIT_DUMP_SAMPLES_SET(n) (g_pc_profile_n = (n))
#else
#define JIT_DUMP_SAMPLES() 0u
#define JIT_DUMP_SAMPLES_SET(n) ((void)(n))
#endif
/*
 * Every resident block, for scripts/board-jit-dump.py: at the end of the
 * run and just before every compaction and flush (emu_jit_dump_hook),
 * each snapshot tagged with the PC profile's sample count, so that a
 * sample is put in the code that was there when it was taken. The tick
 * samples the print too, at 921600 baud seconds of it: those samples
 * are dropped (the count put back), or a 96 KB buffer's snapshot fills
 * the profile with the UART. A newline first, for a guest's line cut.
 */
static void jit_dump_snapshot(void)
{
    const unsigned samples = JIT_DUMP_SAMPLES();
    uint32_t pc;
    const uint8_t *code;
    uint32_t len;
    uint32_t insns;

    emu_console_printf("\njitdump %u\n", samples);
    for (uint32_t i = 0; emu_jit_block_info(i, &pc, &code, &len, &insns); i++) {
        if (code == NULL) {
            continue;
        }
        emu_console_printf("block %08x %08x %u %u\n", (unsigned)pc,
                           (unsigned)(uintptr_t)code, (unsigned)len, (unsigned)insns);
        for (uint32_t k = 0; k < len; k++) {
            emu_console_printf("%02x%s", (unsigned)code[k],
                               (k % 32u == 31u || k + 1u == len) ? "\n" : "");
        }
    }
    emu_console_printf("jitdump-end\n");
    JIT_DUMP_SAMPLES_SET(samples);
}
#endif

bool emu_session_start(emu_system_t *sys, const emu_session_cfg_t *cfg)
{
#if EMU_JIT_DUMP
    emu_jit_dump_hook = jit_dump_snapshot;
#endif
    const emu_cpu_ops_t *const ops =
        (cfg->ops != NULL) ? cfg->ops : emu_frontend_default();

    if (cfg->uart != NULL && cfg->uart_tx != NULL) {
        emu_uart_init(cfg->uart, cfg->uart_tx, cfg->uart_rx, NULL);
        /* After init, which clears it. See emu_session_cfg_t::uart_irq. */
        emu_uart_set_irq(cfg->uart, cfg->uart_irq, NULL);
    }
    g_uart = cfg->uart;

    if (!emu_system_open(sys, ops, cfg->buses, cfg->ncores)) {
        fail(cfg, "could not bring the cores up", NULL);
        return false;
    }

    /*
     * Which backend, before anything runs. A frontend prefers its JIT
     * wherever one is compiled in, which is right for firmware and wrong
     * for a runner that has to be able to say "the suite passes
     * interpreted" and "the suite passes translated" as separate claims.
     */
    if (ops->select_backend != NULL &&
        !ops->select_backend(sys->core[0].cpu, cfg->want_jit)) {
        fail(cfg, "backend init failed", NULL);
        return false;
    }

    for (unsigned i = 0; i < sys->ncores; i++) {
        emu_cpu_t *const cpu = sys->core[i].cpu;

        if (ops->set_syscall != NULL && cfg->syscall_fn != NULL) {
            ops->set_syscall(cpu, cfg->syscall_fn, cfg->syscall_ctx);
        }
        if (ops->set_cache != NULL && cfg->cache_ops != NULL) {
            ops->set_cache(cpu, cfg->cache_ops);
        }
        if (ops->set_unmask_hook != NULL && cfg->unmask_fn != NULL) {
            ops->set_unmask_hook(cpu, cfg->unmask_fn, cfg->unmask_ctx);
        }
#if EMU_ENABLE_TRACE
        /*
         * Always, in a build that has tracing -- not "if the platform
         * passed one". A trace is the same question on every platform and
         * the board simply did not have one, which is backwards: it is
         * where a guest is hardest to observe.
         */
        if (ops->set_trace != NULL) {
            ops->set_trace(cpu, emu_trace_insn, (void *)(uintptr_t)ops);
        }
#endif
    }

    /* No add_devices: emu_system_open did it. */
    return finish(sys, cfg);
}

/* ------------------------------------------------------------------ */
/* Reporting                                                           */
/* ------------------------------------------------------------------ */

void emu_session_report(emu_system_t *sys, uint64_t retired,
                        uint64_t host_cycles, bool capped, bool dump_state)
{
    if (capped) {
        /*
         * On its own line and before the numbers, so a harness reading
         * the console can tell "did not terminate" from "ran and failed"
         * without parsing them.
         */
        emu_console_printf("\nemu: instruction cap reached, guest did not "
                           "halt\n");
    }

    /*
     * Why the core stopped, when it stopped on an instruction it could
     * not execute.
     *
     * **Before the numbers, because a fault makes them meaningless.**
     * Every frontend here has at some point halted or wandered on an
     * unimplemented encoding, and the expensive part was never the
     * missing instruction -- it was that the run looked like a run. This
     * turns "the output stops mid-line" into an address and an encoding,
     * which objdump resolves in one step.
     */
    for (unsigned i = 0; i < sys->ncores; i++) {
        emu_cpu_status_t fs;

        emu_core_status(&sys->core[i], &fs);
        if (fs.faulted && fs.fault_why != NULL) {
            emu_console_printf("\nemu: core %u stopped: %s\n"
                               "     pc %08x\n",
                               i, fs.fault_why, (unsigned)fs.fault_pc);
        } else if (fs.faulted) {
            emu_console_printf("\nemu: core %u stopped on an instruction it "
                               "could not execute\n"
                               "     pc %08x  encoding %08x\n",
                               i, (unsigned)fs.fault_pc,
                               (unsigned)fs.fault_insn);
        }
        if (fs.reset_by != NULL) {
            emu_console_printf("\nemu: core %u stopped: system reset by %s"
                               ", pc %08x\n",
                               i, fs.reset_by, (unsigned)fs.pc);
        }
    }

    emu_print_run_summary(retired, host_cycles);

    if (sys->ncores > 1u) {
        /* Per core, because that is what a determinism check compares
         * between two runs of a multicore guest. */
        for (unsigned i = 0; i < sys->ncores; i++) {
            emu_cpu_status_t st;

            emu_core_status(&sys->core[i], &st);
            emu_console_printf("  core %u  %u retired\n", i,
                               (unsigned)st.retired);
        }
    }

    /*
     * No #if on a JIT macro. emu_print_jit_stats answers "is there one
     * here" from the framework's own code_size, which is the only fact
     * that decides it -- and the capability macro that used to guard this
     * was read in a file that did not include what defines it, so the
     * whole block silently stopped printing.
     */
    (void)emu_print_jit_stats();

    /*
     * Peripheral accesses the bus served -- every one the interpreter
     * made and every one a translated block left to the helper. A JIT
     * inlines the window once this passes EMU_JIT_PT_ARM_AT, after which
     * it should stop growing: that is what says the inlined path ran.
     */
    {
        uint32_t pt = 0u;

        for (unsigned i = 0; i < sys->ncores; i++) {
            pt += sys->core[i].bus->pt_accesses;
        }
        if (pt != 0u) {
            emu_console_printf("  passthru %u accesses through the bus\n",
                               (unsigned)pt);
        }
    }

    /*
     * What the IR optimiser did. Reported because a pass that never fires
     * and a pass that does not pay are indistinguishable otherwise: these
     * counters had no reader at all until a fusion pass needed proving,
     * and it was a 17% regression twice before it was a 17% win.
     */
    {
        emu_ir_opt_stats_t o;

        emu_ir_opt_totals(&o);
        if (o.blocks != 0u) {
            /*
             * A line a call: emu_console_printf formats into 192 bytes, and
             * the whole report as one format string passed that once it
             * grew -- the last line, then the fused counts, cut off.
             */
            emu_console_printf("\n-- ir --\n  blocks   %u optimised\n", (unsigned)o.blocks);
            emu_console_printf("  elided   gets %u (zero %u)  puts %u  setpc %u  flags %u"
                               "  dead %u  retire %u\n",
                               (unsigned)o.gets_removed, (unsigned)o.zero_gets,
                               (unsigned)o.puts_removed, (unsigned)o.setpcs_removed,
                               (unsigned)o.flags_removed, (unsigned)o.dead_removed,
                               (unsigned)o.retires_merged);
            emu_console_printf("  fused    const->imm %u  addr %u  identities %u  mac %u"
                               "  cond %u  branch %u\n",
                               (unsigned)o.folded, (unsigned)o.addr_folded,
                               (unsigned)o.identities, (unsigned)o.macs,
                               (unsigned)o.conds_forwarded, (unsigned)o.branch_folded);
            emu_console_printf("  tail     %u exits\n", (unsigned)o.tail_exits);
        }

        uint8_t op = 0u;
        uint8_t aux = 0u;
        const uint32_t unkept = emu_ir_unkept(&op, &aux);

        if (unkept != 0u) {
            /* The op's number in emu_ir_op_t: the names are a stats
             * build's (emu_ir_bytes.c), and the N6 has no room for them. */
            emu_console_printf("  unkept   %u refused after emu_ir_can_lower "
                               "promised them (first op %u aux %u)\n",
                               (unsigned)unkept, (unsigned)op, (unsigned)aux);
        }
    }
    emu_print_loop_stats(retired);

#if EMU_JIT_DUMP
    jit_dump_snapshot(); /* and one before every compaction and flush */
#endif

#if EMU_JIT_BYTE_STATS
    /*
     * Where the emitted bytes went. On the console, not stderr, because
     * the board is where code size is paid for -- see emu_ir_bytes.h.
     */
    {
        emu_ir_bytes_totals_t tot;
        emu_ir_bytes_row_t rows[16];
        const uint32_t n = emu_ir_bytes_report(&tot, rows, 16u);

        if (tot.blocks != 0u && tot.guest != 0u) {
            emu_console_printf(
                "\n-- bytes --\n"
                "  %u blocks, %u guest insns, %u bytes, %u.%02u each\n"
                "  %-12s %9s %9s %6s %6s\n",
                (unsigned)tot.blocks, (unsigned)tot.guest,
                (unsigned)tot.bytes, (unsigned)(tot.bytes / tot.guest),
                (unsigned)(tot.bytes * 100u / tot.guest % 100u), "op",
                "count", "bytes", "share", "each");
            for (uint32_t i = 0; i < n; i++) {
                emu_console_printf(
                    "  %-12s %9u %9u %5u%% %6u\n", rows[i].name,
                    (unsigned)rows[i].count, (unsigned)rows[i].bytes,
                    (unsigned)(rows[i].bytes * 100u / tot.bytes),
                    (unsigned)(rows[i].bytes / rows[i].count));
            }
            emu_console_printf("  %-12s %9s %9u %5u%%\n", "(frame)", "",
                               (unsigned)tot.frame,
                               (unsigned)(tot.frame * 100u / tot.bytes));
        }
        /* What a new block shared with the resident ones, in guest bytes. */
        if (tot.span != 0u) {
            emu_console_printf(
                "  overlap      %u of %u blocks share guest code with a "
                "resident one, %u began inside one;\n",
                (unsigned)tot.overlapped, (unsigned)tot.spanned,
                (unsigned)tot.partway);
            emu_console_printf(
                "               %u of %u guest bytes, about %u host bytes\n",
                (unsigned)tot.dup, (unsigned)tot.span, (unsigned)tot.dup_code);
        }
    }
#endif

    emu_report_frontend(sys->ops);

#if EMU_PAIR_STATS
    emu_pair_report(40u);
#endif

#if EMU_JIT_HOT_REG_STATS
    emu_reg_report();
#endif

    /*
     * Instructions per second, from the part's own clock.
     *
     * Not a platform's job: it is retired against elapsed against
     * board_clock_hz(), and every platform has all three. A runner
     * reports 0 host cycles and gets no line, which is the same rule that
     * suppresses the ratio.
     */
    if (retired != 0u && host_cycles != 0u && board_clock_hz() != 0u) {
        const uint32_t kips =
            (uint32_t)((uint64_t)retired * (board_clock_hz() / 1000u) /
                       host_cycles);

        emu_console_printf("  speed    %u KIPS\n", (unsigned)kips);
    }

    if (dump_state) {
        emu_report_states(sys);
    }

#if EMU_NET
    /*
     * Only when there is a link. A build that *can* do networking is not
     * a run that did: a host without --ppp would otherwise report "rx
     * drops 0  tftp reclaims 0" about a wire it never opened, which is a
     * measurement of nothing wearing the shape of one.
     *
     * Bytes the wire delivered and nothing collected, next to the guest's
     * own numbers because it is the one failure that makes *those*
     * untrustworthy without looking wrong: a dropped byte is a dropped
     * frame, which is a retransmission at best and a truncated image at
     * worst.
     */
    if (emu_net_active()) {
        emu_console_printf("\n-- net --\n  rx drops %u  tftp reclaims %u\n",
                           (unsigned)emu_net_rx_drops(),
                           (unsigned)emu_net_tftp_reclaims());
    }
#endif
}
