/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_frontend.c - the MC68000 frontend's emu_cpu_ops_t, shaped like the
 * other four. What it is that they are not: a bus of 24 bits, and so a
 * guest map of its own (m68k_memmap.h).
 */

#include "m68k_ops.h"

#include "emu/emu_memmap.h"

#include "m68k/m68k_cpu.h"
#include "m68k/m68k_decode.h"
#include "m68k/m68k_disasm.h"
#include "m68k/m68k_ir.h"
#include "m68k/m68k_memmap.h"
#include "m68k/mc68901.h"

#include <string.h>

static m68k_cpu_t g_cpu EMU_HOT_DATA;

/*
 * The bare board's one device of its own: a multi-function peripheral, so
 * that a guest has a clock and a timer interrupt without an NS16550's idea
 * of either. The time in it is the platform's, in microseconds, brought up
 * once a slice, as the other frontends' timers are.
 */
static mc68901_t g_mfp;
static uint64_t g_now_us;
static bool g_level6; /* the same level, asked for by the platform */

static EMU_ALWAYS_INLINE m68k_cpu_t *cpu_of(const emu_cpu_t *cpu)
{
    return (m68k_cpu_t *)(uintptr_t)(const void *)cpu;
}

emu_cpu_t *m68k_ops_instance(unsigned index)
{
    return (index == 0u) ? (emu_cpu_t *)(void *)&g_cpu : NULL;
}

void m68k_ops_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid)
{
    (void)coreid;
    m68k_cpu_init(cpu_of(cpu), bus);
}

/* After a reset of either machine: what was translated is another run's. */
void m68k_ops_reset_backend(emu_cpu_t *cpu)
{
#if EMU_HAVE_JIT
    m68k_code_forget(cpu_of(cpu));
#endif
    if (m68k_backend->reset != NULL) {
        m68k_backend->reset(cpu);
    }
}

/* Memory was written by something that is not the guest -- a debugger, an
 * upload -- and it may have been code. */
void m68k_ops_invalidate(emu_cpu_t *cpu, uint32_t addr, uint32_t len)
{
#if EMU_HAVE_JIT
    m68k_code_forget(cpu_of(cpu));
#endif
    if (m68k_backend->invalidate != NULL) {
        m68k_backend->invalidate(cpu, addr, len);
    }
}

/* 2.4576 MHz of 1 MHz, exactly: 1536/625. */
static uint64_t mfp_clock(void *ctx)
{
    (void)ctx;
    return g_now_us * (M68K_MFP_HZ / 1600u) / (1000000u / 1600u);
}

static void mfp_irq(void *ctx, bool on)
{
    m68k_set_line(ctx, M68K_MFP_LEVEL, on || g_level6);
}

/* The acknowledge cycle: the peripheral's vector at its level while it is
 * the one asking, and the level's own at any other. */
static uint32_t board_iack(void *ctx, uint32_t level)
{
    (void)ctx;
    return (level == M68K_MFP_LEVEL && g_mfp.irq_on) ? mc68901_iack(&g_mfp)
                                                     : (uint32_t)M68K_VEC_AUTO + level;
}

/* The RESET instruction pulls the pin the devices are on. */
static void board_reset_out(void *ctx)
{
    (void)ctx;
    mc68901_reset(&g_mfp);
}

static bool m68k_add_core_devices(emu_cpu_t *cpu, emu_bus_t *bus, unsigned index)
{
    m68k_cpu_t *const c = cpu_of(cpu);

    (void)index;
    g_level6 = false;
    mc68901_init(&g_mfp);
    g_mfp.clock = mfp_clock;
    g_mfp.irq = mfp_irq;
    g_mfp.ctx = c;
    c->iack = board_iack;
    c->iack_ctx = c;
    c->reset_out = board_reset_out;
    c->reset_ctx = c;
    return emu_bus_add_mmio(bus, "mfp", M68K_GUEST_MFP_BASE, MC68901_SIZE,
                            &mc68901_dev_ops, &g_mfp);
}

static void m68k_ops_set_time(emu_cpu_t *cpu, uint64_t now)
{
    if (cpu_of(cpu)->iack == NULL) {
        return; /* opened without its devices */
    }
    g_now_us = now;
    mc68901_run(&g_mfp);
}

static void m68k_ops_advance_time(emu_cpu_t *cpu, uint32_t ticks)
{
    m68k_ops_set_time(cpu, g_now_us + ticks);
}

static void m68k_ops_reset(emu_cpu_t *cpu, uint32_t reset_pc)
{
    if (cpu_of(cpu)->iack != NULL) {
        mc68901_reset(&g_mfp);
    }
    m68k_cpu_reset(cpu_of(cpu), reset_pc);
    m68k_ops_reset_backend(cpu);
}

/*
 * Where the guest starts. A flat image is a ROM at zero, and starts as the
 * part does: the stack pointer and the pc from its first two vectors. An
 * ELF says where it starts, and a stack pointer at the top of RAM is what
 * it is given -- its own start-up sets one from its link script and loses
 * nothing. The two are told apart by the pc the reset was given: address
 * zero is the vector table, which no program runs. A first vector of zero
 * asks for the loader's stack, as ARMv7-M's guests do: one image then runs
 * where there is a megabyte and where there is a tenth of one.
 */
static void m68k_ops_boot(emu_cpu_t *cpu, const emu_boot_info_t *info)
{
    m68k_cpu_t *const c = cpu_of(cpu);

    if (c->pc == M68K_GUEST_ROM_BASE &&
        (!m68k_cpu_reset_vectors(c) || c->r[M68K_SP] != 0u)) {
        return;
    }
    c->r[M68K_SP] = (info->ram_base + info->ram_size) & ~3u;
}

static emu_run_reason_t m68k_ops_run(emu_cpu_t *cpu, uint32_t budget, uint32_t *retired)
{
    return m68k_backend->run(cpu, budget, retired);
}

static emu_run_reason_t m68k_ops_step(emu_cpu_t *cpu)
{
    return m68k_backend_interp.run(cpu, 1u, NULL);
}

bool m68k_ops_select_backend(emu_cpu_t *cpu, bool want_jit)
{
#if EMU_HAVE_JIT
    m68k_backend = want_jit ? &m68k_backend_jit : &m68k_backend_interp;
#else
    (void)want_jit;
    m68k_backend = &m68k_backend_interp;
#endif
    return m68k_backend->init == NULL || m68k_backend->init(cpu);
}

#if M68K_ATARI_ST || M68K_AMIGA
emu_run_reason_t m68k_ops_until(emu_cpu_t *cpu, uint32_t budget, uint32_t *did, bool step)
{
#if EMU_HAVE_JIT
    if (!step && m68k_backend != &m68k_backend_interp) {
        return m68k_backend->run(cpu, budget, did);
    }
#endif
    (void)step;
#if M68K_020
    if (m68k_is_later(cpu_of(cpu))) {
        return m68020_run_until(cpu_of(cpu), budget, did);
    }
#endif
    return m68k_run_until(cpu_of(cpu), budget, did);
}
#endif

void m68k_ops_halt(emu_cpu_t *cpu)
{
    m68k_cpu_t *const c = cpu_of(cpu);

    c->state = EMU_STATE_HALTED;
    c->attn.why.state = 1u;
}

void m68k_ops_status(const emu_cpu_t *cpu, emu_cpu_status_t *out)
{
    const m68k_cpu_t *const c = cpu_of(cpu);

    out->pc = c->pc;
    out->retired = c->retired;
    out->state = c->state;
    out->backend = m68k_backend->name;
    /* STOP #$2700 is how a program parks for good: nothing here raises
     * the level 7 that would end it. */
    out->wakeable = (c->sr_sys & M68K_SR_I) != M68K_SR_I;
    if (c->halt_why != NULL) {
        out->faulted = true;
        out->fault_pc = c->halt_pc;
        out->fault_why = c->halt_why;
    }
}

static const char *const k_reg_name[M68K_NREGS] = {
    "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7",
    "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7",
};

const char *m68k_ops_reg_name(unsigned r)
{
    return (r < M68K_NREGS) ? k_reg_name[r] : "?";
}

uint32_t m68k_ops_reg_read(const emu_cpu_t *cpu, unsigned r)
{
    return (r < M68K_NREGS) ? cpu_of(cpu)->r[r] : 0u;
}

void m68k_ops_reg_write(emu_cpu_t *cpu, unsigned r, uint32_t v)
{
    if (r < M68K_NREGS) {
        cpu_of(cpu)->r[r] = v;
    }
}

/*
 * A platform's interrupt source. A level, except the console's, whose
 * number the platform chose for all frontends. Any other is a peripheral
 * this guest cannot reach, and is dropped.
 */
static void m68k_ops_set_irq(emu_cpu_t *cpu, uint32_t source, bool level)
{
    if (source == M68K_MFP_LEVEL) {
        g_level6 = level;
        m68k_set_line(cpu_of(cpu), source, level || g_mfp.irq_on);
    } else if (source >= 1u && source <= 7u) {
        m68k_set_line(cpu_of(cpu), source, level);
    } else if (source == M68K_UART_SOURCE) {
        m68k_set_line(cpu_of(cpu), M68K_UART_LEVEL, level);
    }
}

void m68k_ops_set_nmi(emu_cpu_t *cpu)
{
    m68k_set_nmi(cpu_of(cpu));
}

static const char *hex8(char b[9], uint32_t v)
{
    for (unsigned i = 0u; i < 8u; i++) {
        b[i] = "0123456789abcdef"[(v >> (28u - 4u * i)) & 15u];
    }
    b[8] = '\0';
    return b;
}

void m68k_ops_dump(const emu_cpu_t *cpu, emu_print_fn out, void *ctx)
{
    const m68k_cpu_t *const c = cpu_of(cpu);
    const uint32_t sr = m68k_get_sr(c);
    char b[9];

    out(ctx, "\n  pc ");
    out(ctx, hex8(b, c->pc));
    out(ctx, "  sr ");
    out(ctx, &hex8(b, sr)[4]);
    out(ctx, ((sr & M68K_SR_S) != 0u) ? "  supervisor" : "  user");
    out(ctx, ((sr & M68K_SR_T) != 0u) ? ", traced  " : "  ");
    for (unsigned i = 0u; i < 5u; i++) {
        const char f[2] = {((sr >> (4u - i)) & 1u) != 0u ? "XNZVC"[i] : '-', '\0'};

        out(ctx, f);
    }
    out(ctx, ((sr & M68K_SR_S) != 0u) ? "  usp " : "  ssp ");
    out(ctx, hex8(b, c->other_sp));
    for (unsigned i = 0u; i < M68K_NREGS; i++) {
        out(ctx, (i % 4u) == 0u ? "\n  " : "  ");
        out(ctx, k_reg_name[i]);
        out(ctx, " ");
        out(ctx, hex8(b, c->r[i]));
    }
    out(ctx, "\n");
}

void m68k_out_dec(emu_print_fn out, void *ctx, uint64_t v)
{
    char b[21];
    uint32_t i = sizeof(b) - 1u;

    b[i] = '\0';
    do {
        b[--i] = (char)('0' + (char)(v % 10u));
        v /= 10u;
    } while (v != 0u);
    out(ctx, &b[i]);
}

#if EMU_HAVE_JIT
/* What the translator did with each instruction it put in a block: the
 * framework counts a call to the interpreter as a translation. */
static void report_translator(emu_print_fn out, void *ctx)
{
    const m68k_ir_stats_t *const s = m68k_ir_get_stats();
    uint32_t last = UINT32_MAX;
    uint32_t last_op = 0u;

    if (s->native + s->helper == 0u) {
        return;
    }
    out(ctx, "\n-- m68k translator (per instruction translated) --\n  lowered  ");
    m68k_out_dec(out, ctx, s->native);
    out(ctx, "  interpreter ");
    m68k_out_dec(out, ctx, s->helper);
    out(ctx, "  of them written over ");
    m68k_out_dec(out, ctx, s->restless);
    out(ctx, "\n  interpreter ");
    for (uint32_t k = 0u; k < 12u; k++) { /* the most first */
        uint32_t best = 0u;
        uint32_t at = 0u;

        for (uint32_t i = 0u; i < (uint32_t)M68K_OP_COUNT; i++) {
            const uint32_t n = s->helper_by_op[i];

            if (n > best && (n < last || (n == last && i > last_op))) {
                best = n;
                at = i;
            }
        }
        if (best == 0u) {
            break;
        }
        last = best;
        last_op = at;
        out(ctx, " ");
        out(ctx, m68k_op_name(at));
        out(ctx, ":");
        m68k_out_dec(out, ctx, best);
    }
    out(ctx, "\n  devices asked ");
    m68k_out_dec(out, ctx, s->asked);
    out(ctx, "  memory by a call ");
    m68k_out_dec(out, ctx, s->called);
    out(ctx, "  run by the interpreter: stopped at an access ");
    m68k_out_dec(out, ctx, s->whole_insns);
    out(ctx, " in ");
    m68k_out_dec(out, ctx, s->whole);
    out(ctx, "  called for ");
    m68k_out_dec(out, ctx, s->steps);
    out(ctx, "  before a deadline ");
    m68k_out_dec(out, ctx, s->short_insns);
    out(ctx, " in ");
    m68k_out_dec(out, ctx, s->short_blocks);
    out(ctx, "\n  waited out ");
    m68k_out_dec(out, ctx, s->waited);
    if (s->tables != 0u) {
        out(ctx, "  tables looked at again ");
        m68k_out_dec(out, ctx, s->tables);
        out(ctx, ", code moved ");
        m68k_out_dec(out, ctx, s->tables_moved);
    }
    out(ctx, "\n");
}
#endif

/* What a part would have taken, by the manual's clock counts. */
void m68k_ops_report(emu_print_fn out, void *ctx)
{
    const m68k_cpu_t *const c = &g_cpu;
    uint64_t each;

#if EMU_HAVE_JIT
    report_translator(out, ctx);
#endif

    if (c->retired == 0u) {
        return;
    }
    out(ctx, "\n-- m68k --\n  clock periods ");
    m68k_out_dec(out, ctx, c->cycles);
    /* to two decimals; the counts are far from 2^64 / 100 */
    each = c->cycles * 100u / c->retired;
    out(ctx, ", an instruction ");
    m68k_out_dec(out, ctx, each / 100u);
    out(ctx, ((each % 100u) < 10u) ? ".0" : ".");
    m68k_out_dec(out, ctx, each % 100u);
    out(ctx, "\n");
}

static void m68k_set_syscall(emu_cpu_t *cpu, emu_syscall_fn fn, void *user)
{
    m68k_cpu_t *const c = cpu_of(cpu);

    c->syscall = fn;
    c->syscall_user = user;
}

#if EMU_ENABLE_TRACE
void m68k_ops_set_trace(emu_cpu_t *cpu, emu_trace_fn fn, void *user)
{
    m68k_cpu_t *const c = cpu_of(cpu);

    c->trace = fn;
    c->trace_user = user;
}
#endif

static const emu_guest_map_t k_m68k_map = {
    .rom_base = M68K_GUEST_ROM_BASE,
    .ram_base = M68K_GUEST_RAM_BASE,
    .ram_max = M68K_GUEST_RAM_MAX,
    .uart_base = M68K_GUEST_UART_BASE,
};

/* What the three processors' boards have in common: all but the processor. */
#if M68K_ENABLE_DISASM
#define BOARD_DISASM(fn) .disasm = fn,
#else
#define BOARD_DISASM(fn)
#endif
#if EMU_ENABLE_TRACE
#define BOARD_TRACE .set_trace = m68k_ops_set_trace,
#else
#define BOARD_TRACE
#endif

#define BOARD_OPS                                                                            \
    .nregs = M68K_NREGS, .ncores = 1u, .elf_machine = M68K_EM_68K,                           \
    .instance = m68k_ops_instance, .reset = m68k_ops_reset, .boot = m68k_ops_boot,           \
    .halt = m68k_ops_halt, .status = m68k_ops_status, .guest_map = &k_m68k_map,              \
    .add_core_devices = m68k_add_core_devices, .advance_time = m68k_ops_advance_time,        \
    .set_time = m68k_ops_set_time, .invalidate = m68k_ops_invalidate,                        \
    .report = m68k_ops_report, .dump = m68k_ops_dump, .reg_name = m68k_ops_reg_name,         \
    .reg_read = m68k_ops_reg_read, .reg_write = m68k_ops_reg_write,                          \
    .gdb_target = m68k_gdb_target, .set_irq = m68k_ops_set_irq,                              \
    .set_nmi = m68k_ops_set_nmi, .set_syscall = m68k_set_syscall, BOARD_TRACE

const emu_cpu_ops_t m68k_frontend = {
    BOARD_OPS
    BOARD_DISASM(m68k_disasm)
    .name = "m68k",
    .desc = "Motorola MC68000",
    .init = m68k_ops_init,
    .run = m68k_ops_run,
    .step = m68k_ops_step,
    .select_backend = m68k_ops_select_backend,
};

#if M68K_020
/*
 * The later parts, on the same board: their own loop, and the 68000's
 * translator with what they add (m68020_ir.c). Each has a unit for floating
 * point: a 68881 beside the 68020, a 68882 beside the 68030, and in the 68040
 * its own.
 */
static void later_board_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid,
                             m68k_model_t model, m68k_fpu_model_t fpu)
{
    m68k_ops_init(cpu, bus, coreid);
    m68020_set_model(cpu_of(cpu), model, fpu);
    /* the board has 24 address lines, whatever the processor: (xxx).W is
     * then its devices, as on the 68000's */
    cpu_of(cpu)->ext.addr_mask = M68K_ADDR_MASK;
}

static void m68020_board_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid)
{
    later_board_init(cpu, bus, coreid, M68K_MODEL_68020, M68K_FPU_68881);
}

static void m68030_board_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid)
{
    later_board_init(cpu, bus, coreid, M68K_MODEL_68030, M68K_FPU_68882);
}

static void m68040_board_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid)
{
    later_board_init(cpu, bus, coreid, M68K_MODEL_68040, M68K_FPU_68040);
}

emu_run_reason_t m68020_ops_run(emu_cpu_t *cpu, uint32_t budget, uint32_t *retired)
{
#if EMU_HAVE_JIT
    if (m68k_backend == &m68k_backend_jit) {
        return m68k_backend->run(cpu, budget, retired);
    }
#endif
    return m68020_run(cpu_of(cpu), budget, retired);
}

emu_run_reason_t m68020_ops_step(emu_cpu_t *cpu)
{
    return m68020_run(cpu_of(cpu), 1u, NULL);
}

const emu_cpu_ops_t m68020_frontend = {
    BOARD_OPS
    BOARD_DISASM(m68020_disasm)
    .name = "m68020",
    .desc = "Motorola MC68020 with a 68881",
    .init = m68020_board_init,
    .run = m68020_ops_run,
    .step = m68020_ops_step,
    .select_backend = m68k_ops_select_backend,
};

const emu_cpu_ops_t m68030_frontend = {
    BOARD_OPS
    BOARD_DISASM(m68030_disasm)
    .name = "m68030",
    .desc = "Motorola MC68030 with a 68882",
    .init = m68030_board_init,
    .run = m68020_ops_run,
    .step = m68020_ops_step,
    .select_backend = m68k_ops_select_backend,
};

const emu_cpu_ops_t m68040_frontend = {
    BOARD_OPS
    BOARD_DISASM(m68040_disasm)
    .name = "m68040",
    .desc = "Motorola MC68040",
    .init = m68040_board_init,
    .run = m68020_ops_run,
    .step = m68020_ops_step,
    .select_backend = m68k_ops_select_backend,
};
#endif
