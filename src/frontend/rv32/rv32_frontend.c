/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv32_frontend.c - The RISC-V frontend's emu_cpu_ops_t.
 *
 * Everything a platform is allowed to know about this frontend. The hart,
 * the CLINT, the APLIC and the backend selection all live behind it, so
 * neither the host runner nor the firmware names rv_hart_t.
 *
 * Nothing here is on a per-instruction path: `run` hands a whole budget to
 * the selected backend and every other entry point is setup or fires on a
 * trap. See the header note in emu/emu_cpu.h -- that is the property that
 * lets this table be indirect at all.
 */

#include "emu/emu_cpu.h"
#include "emu/emu_finisher.h"
#include "emu/emu_gdb.h"
#include "emu/emu_memmap.h"

#include "rv32/rv_aplic.h"
#include "rv32/rv_backend.h"
#include "rv32/rv_clint.h"
#include "rv32/rv_disasm.h"
#include "rv32/rv_hart.h"
#include "rv32/rv_jit.h"
#include "rv32/rv_trace.h"
#include "rv32/rv_memmap.h"
#if EMU_PAIR_STATS
#include "rv32/rv_pairstats.h"
#endif

#include <string.h>

/* ------------------------------------------------------------------ */
/* Identification                                                      */
/* ------------------------------------------------------------------ */

/*
 * The ISA string, assembled from the extensions actually compiled in, so
 * the banner a platform prints cannot drift from what the core implements.
 * B is exactly Zba+Zbb+Zbs, which is what misa reports; Zbc is separate.
 */
#if RV_EXT_M
#define RV32_S_M "M"
#else
#define RV32_S_M ""
#endif
#if RV_EXT_A
#define RV32_S_A "A"
#else
#define RV32_S_A ""
#endif
#if RV_EXT_F
#define RV32_S_F "F"
#else
#define RV32_S_F ""
#endif
/*
 * D, which this string omitted entirely while rv_fpu.c implements it and
 * the configure summary reported it. Widening FLEN to 64 is the change
 * NaN-boxing exists for, so a core with D is not a core with F and the
 * banner claiming otherwise understated it.
 */
#if RV_EXT_D
#define RV32_S_D "D"
#else
#define RV32_S_D ""
#endif
#if RV_EXT_C
#define RV32_S_C "C"
#else
#define RV32_S_C ""
#endif
#if RV_EXT_ZBA && RV_EXT_ZBB && RV_EXT_ZBS
#define RV32_S_B "B"
#else
#define RV32_S_B ""
#endif
#if RV_EXT_ZBC
#define RV32_S_ZBC "_zbc"
#else
#define RV32_S_ZBC ""
#endif
/*
 * The multi-letter extensions, every one of them.
 *
 * **Since the 20191213 spec Zicsr and Zifencei have to be named.**
 * "RV32IMAFC" no longer implies CSR access or FENCE.I -- they were split
 * out of the base, so a string without them describes a core that cannot
 * execute `csrr`, and for a long time this banner claimed exactly that
 * while `boot/rv32-emu.dts` declared them to Linux.
 *
 * It then named three and stopped, with Zicbom, Zicboz, Zacas and Zcb
 * implemented and passing the architecture suite: a string that lists
 * some of what is compiled in reads as a list of all of it. So the rule
 * is that an extension with a gate in rv_config.h has a line here, and
 * the configure summary in CMakeLists.txt -- a second copy, kept by hand
 * -- is held to this one by the `rv32-isa-string` test.
 *
 * Four have no gate and are unconditional, for the same reason each
 * time: there is nothing to switch off. FENCE.I reaches rv_invalidate
 * unguarded; `pause` is a FENCE the base ISA already executes; `ntl.*`
 * are ADDs into x0 and `prefetch.*` are ORIs into x0. Inventing a macro to gate a string would be a flag
 * nothing reads.
 */
#if RV_EXT_ZIC64B
#define RV32_S_ZIC64B "_zic64b"
#else
#define RV32_S_ZIC64B ""
#endif
#if RV_EXT_ZICBOM
#define RV32_S_ZICBOM "_zicbom"
#else
#define RV32_S_ZICBOM ""
#endif
#if RV_EXT_ZICBOZ
#define RV32_S_ZICBOZ "_zicboz"
#else
#define RV32_S_ZICBOZ ""
#endif
#if RV_EXT_ZICNTR
#define RV32_S_ZICNTR "_zicntr"
#else
#define RV32_S_ZICNTR ""
#endif
#if RV_EXT_ZICOND
#define RV32_S_ZICOND "_zicond"
#else
#define RV32_S_ZICOND ""
#endif
#if RV_EXT_ZICSR
#define RV32_S_ZICSR "_zicsr"
#else
#define RV32_S_ZICSR ""
#endif
#define RV32_S_ZIFENCEI "_zifencei"
#define RV32_S_ZIHINT "_zihintntl_zihintpause"
#if RV_EXT_ZIHPM
#define RV32_S_ZIHPM "_zihpm"
#else
#define RV32_S_ZIHPM ""
#endif
#if RV_EXT_A && RV_EXT_ZACAS
#define RV32_S_ZACAS "_zacas"
#else
#define RV32_S_ZACAS ""
#endif
#if RV_EXT_ZALASR
#define RV32_S_ZALASR "_zalasr"
#else
#define RV32_S_ZALASR ""
#endif
#if RV_EXT_ZAWRS
#define RV32_S_ZAWRS "_zawrs"
#else
#define RV32_S_ZAWRS ""
#endif
#if RV_EXT_C && RV_EXT_ZCB
#define RV32_S_ZCB "_zcb"
#else
#define RV32_S_ZCB ""
#endif
#if RV_EXT_ZFH
#define RV32_S_ZFH "_zfh_zfhmin" /* the second is in the first, and is asked for by name */
#else
#define RV32_S_ZFH ""
#endif
#if RV_EXT_ZK
#define RV32_S_ZBK "_zbkb_zbkc_zbkx"
#define RV32_S_ZKN "_zknd_zkne_zknh"
#define RV32_S_ZKS "_zksed_zksh"
#else
#define RV32_S_ZBK ""
#define RV32_S_ZKN ""
#define RV32_S_ZKS ""
#endif
/* Between Zkn and Zks: the canonical order is alphabetical there. */
#if RV_EXT_ZKR
#define RV32_S_ZKR "_zkr"
#else
#define RV32_S_ZKR ""
#endif
#if RV_EXT_ZKT
#define RV32_S_ZKT "_zkt"
#else
#define RV32_S_ZKT ""
#endif
/* Zv after Zk: v comes after k among the single letters. */
#if RV_EXT_ZVE64D
#define RV32_S_ZVE "_zve32f_zve32x_zve64d_zve64f_zve64x_zvl128b"
#elif RV_EXT_ZVE64F
#define RV32_S_ZVE "_zve32f_zve32x_zve64f_zve64x_zvl128b"
#elif RV_EXT_ZVE64X
#define RV32_S_ZVE "_zve32x_zve64x_zvl128b"
#elif RV_EXT_ZVE32F
#define RV32_S_ZVE "_zve32f_zve32x_zvl128b"
#elif RV_EXT_ZVE32X
#define RV32_S_ZVE "_zve32x_zvl128b"
#else
#define RV32_S_ZVE ""
#endif
#if RV_EXT_V
#define RV32_S_V "V"
#else
#define RV32_S_V ""
#endif
#if RV_EXT_SSCOFPMF
#define RV32_S_SSCOFPMF "_sscofpmf"
#else
#define RV32_S_SSCOFPMF ""
#endif
#if RV_EXT_SSTC
#define RV32_S_SSTC "_sstc"
#else
#define RV32_S_SSTC ""
#endif
#if RV_EXT_SVINVAL
#define RV32_S_SVINVAL "_svinval"
#else
#define RV32_S_SVINVAL ""
#endif

/*
 * Canonical order, which is not alphabetical: the single letters, then
 * the Z extensions grouped by the letter after the Z in the order the
 * single letters come in -- i, a, f, c, b, k, v -- and alphabetical inside a
 * group, then the S extensions. It is the order
 * `sail_riscv_sim --print-isa-string` gives for the same machine, which
 * is what it was checked against.
 */
#define RV32_ISA_STRING                                                        \
    "RV32I" RV32_S_M RV32_S_A RV32_S_F RV32_S_D RV32_S_C RV32_S_B RV32_S_V     \
        RV32_S_ZIC64B RV32_S_ZICBOM                                            \
    "_zicbop" RV32_S_ZICBOZ RV32_S_ZICNTR RV32_S_ZICOND RV32_S_ZICSR           \
        RV32_S_ZIFENCEI RV32_S_ZIHINT RV32_S_ZIHPM RV32_S_ZACAS RV32_S_ZALASR  \
            RV32_S_ZAWRS RV32_S_ZFH RV32_S_ZCB RV32_S_ZBC RV32_S_ZBK        \
                RV32_S_ZKN RV32_S_ZKR RV32_S_ZKS RV32_S_ZKT RV32_S_ZVE                \
                    RV32_S_SSCOFPMF RV32_S_SSTC RV32_S_SVINVAL

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

/*
 * The harts there may be, statically allocated, which is what keeps the
 * firmware's footprint known at link time -- there is no allocator on the
 * target and adding one to place a struct whose size is a compile-time
 * constant would be a step backwards. How many there are is the run's.
 *
 * The CLINT and APLIC live here too rather than in the platform: they are
 * part of the RISC-V privileged platform, not of the board, and what they
 * do is write a hart's mip.
 */
static rv_hart_t g_hart[RV_HART_COUNT] EMU_HOT_DATA;
static rv_clint_t g_clint;
static rv_aplic_t g_aplic;
static rv_trace_t g_trace[RV_HART_COUNT]; /* each one's E-Trace encoder, RAM sink */

/*
 * The test finisher, and what asked for the last reset through it, for
 * the status -- a reset stops the run, and the run has to say why.
 */
static emu_finisher_t g_finisher;
static const char *g_reset_by;

/*
 * The machine has been stopped, by whichever hart: exit(), a power off or a
 * reset is the run's end, and a hart parked in WFI waiting for one that will
 * never write again would keep it going. A flag beside the states because a
 * hart in the middle of its slice on another thread may write its own.
 */
static uint8_t g_stopped;

static void stop_every_hart(void)
{
    __atomic_store_n(&g_stopped, 1u, __ATOMIC_RELEASE);
    for (unsigned k = 0u; k < RV_HART_COUNT; k++) {
        __atomic_store_n(&g_hart[k].state, (uint8_t)EMU_STATE_HALTED,
                         __ATOMIC_RELEASE);
    }
}

/*
 * Power off or fail: the platform's exit, as an M-mode exit(code) is --
 * the same recorded status and the same summary line -- through the hook
 * a bare-metal ECALL takes. With no hook, which is a unit test's hart,
 * the hart just stops.
 */
static void rv32_finish(void *ctx, emu_finish_t how, uint32_t code)
{
    rv_hart_t *const h = (rv_hart_t *)ctx;

    if (how == EMU_FINISH_RESET) {
        g_reset_by = "test finisher";
        stop_every_hart();
        return;
    }
#if RV_ENABLE_ECALL_HOOK
    if (h->ecall != NULL) {
        emu_syscall_t sc;

        memset(&sc, 0, sizeof(sc));
        sc.nr = 93; /* exit */
        sc.arg[0] = code;
        if (h->ecall((emu_cpu_t *)(void *)h, &sc, h->ecall_user)) {
            return;
        }
    }
#endif
    (void)code;
    stop_every_hart();
}

static emu_cpu_t *rv32_instance(unsigned index)
{
    return (index < RV_HART_COUNT) ? (emu_cpu_t *)&g_hart[index] : NULL;
}

static EMU_ALWAYS_INLINE rv_hart_t *hart_of(const emu_cpu_t *cpu)
{
    return (rv_hart_t *)(uintptr_t)(const void *)cpu;
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

static void rv32_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid)
{
    rv_hart_t *h = hart_of(cpu);

    rv_hart_init(h, bus, coreid);
#if RV_HART_COUNT > 1u && RV_EXT_A
    rv_hart_join(h);
#endif
    if (coreid != 0u) {
        rv_clint_add_hart(&g_clint, coreid, h);
        rv_aplic_add_hart(&g_aplic, coreid, h);
        return; /* the backend is the machine's, chosen with hart 0 */
    }
    rv_clint_init(&g_clint, h);
    rv_aplic_init(&g_aplic, h);
    g_finisher.finish = rv32_finish;
    g_finisher.ctx = h;

#if EMU_HAVE_JIT
    /*
     * Prefer the JIT when it is compiled in. It declines what it cannot
     * translate and falls back to the interpreter per instruction, so this
     * is a speed choice, not a coverage one.
     */
    rv_backend = &rv_backend_jit;
#endif
    if (rv_backend->init != NULL && !rv_backend->init(cpu)) {
        /* A backend that cannot start (no code buffer, say) is not fatal:
         * the interpreter runs the same guest. */
        rv_backend = &rv_backend_interp;
    }
}

static void rv32_reset(emu_cpu_t *cpu, uint32_t reset_pc)
{
    rv_hart_t *h = hart_of(cpu);
    rv_hart_reset(h, reset_pc);
    if (h->hartid == 0u) {
        g_reset_by = NULL;
        g_stopped = 0u;
    }
    if (rv_backend->reset != NULL) {
        rv_backend->reset(cpu);
    }
}

static void rv32_boot(emu_cpu_t *cpu, const emu_boot_info_t *info)
{
    /*
     * Where the APLIC delivers, decided here because it is a property
     * of the machine and this is where the machine is described.
     *
     * A bare-metal guest runs in M-mode and takes MEIP; Linux runs in
     * S-mode under OpenSBI and never sees MEIP at all. **Getting it
     * wrong is silent**: every register reads correctly, the source
     * shows pending, and the interrupt arrives at a privilege the guest
     * is not running at -- so the driver waits for ever on a queue that
     * already completed.
     *
     * Set on every boot rather than once, because rv_aplic_init runs
     * again on a reload and returns the default.
     */
    rv_aplic_set_smode(&g_aplic, info->supervisor);

    rv_hart_boot(hart_of(cpu), info);
}

const emu_gdb_target_t *rv32_gdb_target(void);

/*
 * Which backend runs, chosen by the runner rather than defaulted.
 * See emu_cpu_ops_t.select_backend.
 */
static bool rv32_select_backend(emu_cpu_t *cpu, bool want_jit)
{
#if EMU_HAVE_JIT
    rv_backend = want_jit ? &rv_backend_jit : &rv_backend_interp;
#else
    /* No JIT compiled in: --jit is accepted and ignored rather than
     * refused, so a script that passes it still runs. */
    (void)want_jit;
    rv_backend = &rv_backend_interp;
#endif
    return rv_backend->init == NULL || rv_backend->init(cpu);
}

/* ------------------------------------------------------------------ */
/* Execution                                                           */
/* ------------------------------------------------------------------ */

static emu_run_reason_t rv32_run(emu_cpu_t *cpu, uint32_t budget,
                                 uint32_t *retired)
{
#if RV_HART_COUNT > 1u
    if (EMU_UNLIKELY(__atomic_load_n(&g_stopped, __ATOMIC_ACQUIRE) != 0u)) {
        hart_of(cpu)->state = EMU_STATE_HALTED;
    }
#endif
    return rv_backend->run(cpu, budget, retired);
}

static void rv32_invalidate(emu_cpu_t *cpu, uint32_t addr, uint32_t len)
{
    if (rv_backend->invalidate != NULL) {
        rv_backend->invalidate(cpu, addr, len);
    }
}

static emu_run_reason_t rv32_step(emu_cpu_t *cpu)
{
    return rv_step(hart_of(cpu));
}

/* ------------------------------------------------------------------ */
/* Platform devices                                                    */
/* ------------------------------------------------------------------ */

/*
 * The CLINT and the APLIC: the two devices a RISC-V guest expects to find
 * because the privileged architecture defines them, as opposed to the ones
 * the board happens to have. The console UART is neither, so the platform
 * places that itself.
 *
 * ACLINT rather than legacy CLINT, in the two pieces a platform may place
 * independently; at these addresses they occupy exactly the legacy window,
 * so guests written for either layout work.
 */
/*
 * The APLIC is the shared one: external interrupts are a system resource
 * and its sources are not per hart.
 */
static bool rv32_add_shared_devices(emu_bus_t *bus)
{
    return emu_bus_add_mmio(bus, "aplic", RV_GUEST_APLIC_BASE, RV_APLIC_SIZE,
                            &rv_aplic_ops, &g_aplic) &&
           emu_bus_add_mmio(bus, "finisher", RV_GUEST_FINISHER_BASE,
                            EMU_FINISHER_SIZE, &emu_finisher_ops, &g_finisher);
}

/*
 * The ACLINT is one device with registers for every hart, on every hart's
 * bus: any of them may write another's msip, which is how one interrupts
 * another. The trace encoder is each hart's own, at one address: a hart
 * reaches the one that traces it, and a debugger none of the others'.
 */
static bool rv32_add_core_devices(emu_cpu_t *cpu, emu_bus_t *bus,
                                  unsigned index)
{
    rv_hart_t *const h = (rv_hart_t *)cpu;

    if (index >= RV_HART_COUNT) {
        return false;
    }
    /* E-Trace: one encoder and one sink a hart (docs/trace.md). */
    rv_trace_t *const tr = &g_trace[index];

    rv_trace_init(tr, h, bus);
    h->etrace = 0u;
    rv_hart_refresh_fetch_guard(h);
    return emu_bus_add_mmio(bus, "aclint-mswi", RV_GUEST_ACLINT_MSWI_BASE,
                            RV_ACLINT_MSWI_SIZE, &rv_aclint_mswi_ops,
                            &g_clint) &&
           emu_bus_add_mmio(bus, "aclint-mtimer", RV_GUEST_ACLINT_MTIMER_BASE,
                            RV_ACLINT_MTIMER_SIZE, &rv_aclint_mtimer_ops,
                            &g_clint) &&
           emu_bus_add_mmio(bus, "trace-encoder", RV_GUEST_TRACE_ENCODER_BASE,
                            RV_TRACE_ENCODER_SIZE, &rv_trace_encoder_ops, tr) &&
           emu_bus_add_mmio(bus, "trace-ram", RV_GUEST_TRACE_RAM_BASE,
                            RV_TRACE_RAM_SIZE, &rv_trace_ram_ops, tr);
}

static void rv32_set_irq(emu_cpu_t *cpu, uint32_t source, bool level)
{
    (void)cpu;
    /*
     * The APLIC has no "lower" operation: a source is cleared by the guest
     * writing CLRIP, or implicitly when it claims the interrupt. Dropping
     * a line is therefore a no-op rather than an error -- a host handler
     * that raises and then clears is describing an edge.
     */
    if (level) {
        rv_aplic_raise(&g_aplic, source);
    }
}

static void rv32_set_unmask_hook(emu_cpu_t *cpu, emu_unmask_fn fn, void *ctx)
{
    (void)cpu;
    rv_aplic_set_eoi(&g_aplic, fn, ctx);
}

static void rv32_advance_time(emu_cpu_t *cpu, uint32_t ticks)
{
    (void)cpu;
    rv_clint_advance(&g_clint, ticks);
}

static void rv32_set_time(emu_cpu_t *cpu, uint64_t now)
{
    (void)cpu;
    rv_clint_set_time(&g_clint, now);
}

/* ------------------------------------------------------------------ */
/* Platform services                                                   */
/* ------------------------------------------------------------------ */

static void rv32_set_syscall(emu_cpu_t *cpu, emu_syscall_fn fn, void *user)
{
#if RV_ENABLE_ECALL_HOOK
    rv_hart_t *h = hart_of(cpu);
    h->ecall = fn;
    h->ecall_user = user;
#else
    (void)cpu;
    (void)fn;
    (void)user;
#endif
}

static void rv32_set_trace(emu_cpu_t *cpu, emu_trace_fn fn, void *user)
{
#if EMU_ENABLE_TRACE
    rv_hart_t *h = hart_of(cpu);
    h->trace = fn;
    h->trace_user = user;
#else
    (void)cpu;
    (void)fn;
    (void)user;
#endif
}

static void rv32_set_cache(emu_cpu_t *cpu, const emu_cache_ops_t *ops)
{
#if RV_EXT_ZICBOM
    hart_of(cpu)->cache = ops;
#else
    (void)cpu;
    (void)ops;
#endif
}

static void rv32_halt(emu_cpu_t *cpu)
{
    (void)cpu;
    stop_every_hart(); /* exit() is the program's end, on whichever hart */
}

/* ------------------------------------------------------------------ */
/* Introspection                                                       */
/* ------------------------------------------------------------------ */

static void rv32_status(const emu_cpu_t *cpu, emu_cpu_status_t *out)
{
    const rv_hart_t *h = hart_of(cpu);

    out->backend = rv_backend->name;
    out->reset_by = (h->hartid == 0u) ? g_reset_by : NULL;
    out->pc = h->pc;
    out->retired = h->minstret;
    out->state = (emu_state_t)h->state;
#if EMU_ENABLE_STATS
    out->traps = h->trap_count;
#else
    out->traps = 0u;
#endif
    /*
     * Parked in WFI with mie empty means nothing can ever wake this hart:
     * the interrupt-enable stack is irrelevant, because WFI resumes on a
     * pending-and-enabled interrupt whether or not MIE is set, but a
     * source that is not enabled at all can never become one.
     */
    out->wakeable = (h->mie != 0u);
#if RV_HART_COUNT > 1u
#if RV_EXT_A
    /* WRS.NTO: another hart's store ends it too. */
    out->wakeable = out->wakeable || h->wrs_wait;
#endif
    if (__atomic_load_n(&g_stopped, __ATOMIC_ACQUIRE) != 0u) {
        out->state = EMU_STATE_HALTED;
    }
#endif
}

static uint32_t rv32_reg_read(const emu_cpu_t *cpu, unsigned r)
{
    return (r < 32u) ? hart_of(cpu)->x[r] : 0u;
}

static void rv32_reg_write(emu_cpu_t *cpu, unsigned r, uint32_t v)
{
    if (r < 32u) {
        rv_hart_t *h = hart_of(cpu);
        h->x[r] = v;
        h->x[0] = 0u; /* x0 stays hardwired */
    }
}

/* ------------------------------------------------------------------ */
/* State dump                                                          */
/* ------------------------------------------------------------------ */

/*
 * Formatted here rather than by the platform because only the frontend
 * knows what its registers are called and which status registers matter
 * after a fault. Written without stdio: the firmware has none, and the two
 * platforms would otherwise need two copies of this.
 */

static const char *cause_name(uint32_t mcause)
{
    if (mcause & RV_CAUSE_INTERRUPT) {
        switch (mcause & ~RV_CAUSE_INTERRUPT) {
        case RV_INT_M_SOFT:
            return "machine software interrupt";
        case RV_INT_M_TIMER:
            return "machine timer interrupt";
        case RV_INT_M_EXT:
            return "machine external interrupt";
        default:
            return "unknown interrupt";
        }
    }
    switch (mcause) {
    case RV_EXC_INSN_MISALIGNED:
        return "instruction address misaligned";
    case RV_EXC_INSN_ACCESS_FAULT:
        return "instruction access fault";
    case RV_EXC_ILLEGAL_INSN:
        return "illegal instruction";
    case RV_EXC_BREAKPOINT:
        return "breakpoint";
    case RV_EXC_LOAD_MISALIGNED:
        return "load address misaligned";
    case RV_EXC_LOAD_ACCESS_FAULT:
        return "load access fault";
    case RV_EXC_STORE_MISALIGNED:
        return "store address misaligned";
    case RV_EXC_STORE_ACCESS_FAULT:
        return "store access fault";
    case RV_EXC_ECALL_U:
        return "environment call from U-mode";
    case RV_EXC_ECALL_S:
        return "environment call from S-mode";
    case RV_EXC_ECALL_M:
        return "environment call from M-mode";
    default:
        return "unknown exception";
    }
}

/* 8 hex digits into a caller-supplied 9-byte buffer. */
static const char *hex32(char buf[9], uint32_t v)
{
    static const char digits[] = "0123456789abcdef";
    for (unsigned i = 0; i < 8u; i++) {
        buf[7u - i] = digits[v & 0xFu];
        v >>= 4;
    }
    buf[8] = '\0';
    return buf;
}

static const char *dec64(char buf[21], uint64_t v)
{
    char *p = buf + 20;
    *p = '\0';
    do {
        *--p = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);
    return p;
}

static void rv32_dump(const emu_cpu_t *cpu, emu_print_fn out, void *ctx)
{
    const rv_hart_t *h = hart_of(cpu);
    char hb[9];
    char db[21];

    out(ctx, "\n  pc      ");
    out(ctx, hex32(hb, h->pc));
    out(ctx, "\n  mcause  ");
    out(ctx, hex32(hb, h->mcause));
    out(ctx, "  (");
    out(ctx, cause_name(h->mcause));
    out(ctx, ")\n  mepc    ");
    out(ctx, hex32(hb, h->mepc));
    out(ctx, "   mtval ");
    out(ctx, hex32(hb, h->mtval));
    out(ctx, "\n  mstatus ");
    out(ctx, hex32(hb, h->mstatus));
    out(ctx, "   mtvec ");
    out(ctx, hex32(hb, h->mtvec));
    out(ctx, "\n  priv    ");
    out(ctx, (h->priv == RV_PRIV_M) ? "M" : (h->priv == RV_PRIV_S) ? "S" : "U");
#if RV_EXT_S
    /*
     * The S bank as well as the M one. Which of the two holds the live
     * trap state depends on delegation, and reading the wrong one is the
     * standard way to misdiagnose a fault on a core with two levels.
     */
    out(ctx, "\n  scause  ");
    out(ctx, hex32(hb, h->scause));
    out(ctx, "   sepc  ");
    out(ctx, hex32(hb, h->sepc));
    out(ctx, "  stval ");
    out(ctx, hex32(hb, h->stval));
    out(ctx, "\n  stvec   ");
    out(ctx, hex32(hb, h->stvec));
    out(ctx, "  medeleg ");
    out(ctx, hex32(hb, h->medeleg));
    out(ctx, "  mideleg ");
    out(ctx, hex32(hb, h->mideleg));
#endif
    out(ctx, "\n");

    for (unsigned i = 0; i < 32u; i++) {
        const char *n = rv_reg_name(i);
        out(ctx, (i % 4u == 0u) ? "  " : "  ");
        out(ctx, n);
        /* Pad the ABI name out to four columns. */
        for (size_t k = strlen(n); k < 4u; k++) {
            out(ctx, " ");
        }
        out(ctx, " ");
        out(ctx, hex32(hb, h->x[i]));
        if (i % 4u == 3u) {
            out(ctx, "\n");
        }
    }

    out(ctx, "  retired ");
    out(ctx, dec64(db, h->minstret));
#if EMU_ENABLE_STATS
    out(ctx, "  traps ");
    out(ctx, dec64(db, h->trap_count));
#endif
    out(ctx, "\n");
}

/*
 * The frontend's own counters, at the end of a run.
 *
 * The data TLB first: it is what every load and store below M goes
 * through, and a fill count of zero on a guest that ran in S-mode means
 * every one of them took the slow path -- which no test result shows,
 * because the slow path is correct. Said only when there was something to
 * fill, so an M-mode guest's report is what it was.
 */
static void rv32_report(emu_print_fn out, void *ctx)
{
#if RV_HAVE_DTLB
    uint64_t fills = 0u;
    uint64_t flushes = 0u;
    uint64_t fetches = 0u;

    for (unsigned k = 0u; k < RV_HART_COUNT; k++) {
        fills += g_hart[k].dtlb_fills;
        flushes += g_hart[k].dtlb_flushes;
        fetches += g_hart[k].itlb_fills;
    }
    if (fills != 0u) {
        char db[21];

        out(ctx, "\n-- dtlb --\n  fills    ");
        out(ctx, dec64(db, fills));
        out(ctx, "  flushes ");
        out(ctx, dec64(db, flushes));
        out(ctx, "  fetch fills ");
        out(ctx, dec64(db, fetches));
        out(ctx, "\n");
    }
#endif
#if EMU_PAIR_STATS
    rv_ext_report(out, ctx); /* which extensions the guest executed */
#endif
    (void)out;
    (void)ctx;
}

/* ------------------------------------------------------------------ */
/* The table                                                           */
/* ------------------------------------------------------------------ */

const emu_cpu_ops_t rv32_frontend = {
    .name = "rv32",
    .desc = RV32_ISA_STRING,
    .elf_machine = EMU_EM_RISCV,

    .instance = rv32_instance,
    .init = rv32_init,
    .reset = rv32_reset,
    .boot = rv32_boot,

    .run = rv32_run,
    .invalidate = rv32_invalidate,
    .step = rv32_step,

    .ncores = 1u,
    .max_cores = RV_HART_COUNT,
    .add_shared_devices = rv32_add_shared_devices,
    .gdb_target = rv32_gdb_target,
    .select_backend = rv32_select_backend,
    .add_core_devices = rv32_add_core_devices,
    .set_irq = rv32_set_irq,
    .set_unmask_hook = rv32_set_unmask_hook,
    .advance_time = rv32_advance_time,
    .set_time = rv32_set_time,

    .set_syscall = rv32_set_syscall,
    .set_trace = rv32_set_trace,
    .set_cache = rv32_set_cache,
    .halt = rv32_halt,

    .report = rv32_report,
    .status = rv32_status,
    .nregs = 32u,
    .reg_name = rv_reg_name,
    .reg_read = rv32_reg_read,
    .reg_write = rv32_reg_write,
    .dump = rv32_dump,
#if RV_ENABLE_DISASM
    .disasm = rv_disasm,
#else
    .disasm = NULL,
#endif
};
