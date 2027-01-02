/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_frontend.c - the ARMv7E-M frontend's emu_cpu_ops_t.
 *
 * Everything a platform is allowed to know about this frontend. Shaped
 * like rv32_frontend.c, g4mh_frontend.c and ppc_frontend.c, because the
 * fourth one being the same file with different contents is the property
 * that says the contract is right.
 *
 * No backend selection here yet: there is only an interpreter. When a
 * JIT arrives it goes through `select_backend` as the other three do,
 * and *not* by assigning a global in init -- that arrangement is what
 * made a G4MH-only build reject `--jit` while running translated
 * anyway, so the interpreter it was supposedly being compared against
 * had never run.
 */

#include "armv7m/armv7m_backend.h"
#include "armv7m/armv7m_cpu.h"
#include "armv7m/armv7m_disasm.h"
#include "armv7m/armv7m_ir.h"
#include "armv7m/armv7m_memmap.h"

#include "armv6m.h"
#include "armv7m_mp.h"
#include "armv81m_pmu.h"
#include "armv8m_tz.h"
#include "emu/emu_cpu.h"
#include "emu/emu_gdb.h"
#include "emu/emu_memmap.h"

#include <string.h>

const emu_gdb_target_t *armv7m_gdb_target(void);
#if ARMV6M_ANY
const emu_gdb_target_t *armv6m_gdb_target(void);
#endif

static armv7m_cpu_t g_cpu[ARMV7M_CORE_COUNT] EMU_HOT_DATA;

/* ------------------------------------------------------------------ */
/* Backends                                                            */
/* ------------------------------------------------------------------ */

static emu_run_reason_t interp_run(emu_cpu_t *cpu, uint32_t budget,
                                   uint32_t *retired)
{
    return armv7m_run((armv7m_cpu_t *)(void *)cpu, budget, retired);
}

const emu_backend_t armv7m_backend_interp = {
    .name = "interp",
    .run = interp_run,
};

const emu_backend_t *armv7m_backend = &armv7m_backend_interp;

/*
 * A store landed in the range translated code was built from.
 *
 * The bitmap is what keeps this from being "any store near code": a
 * program loaded into RAM has its data within a few pages of its text,
 * and discarding every translation on every such store would be a
 * correctness-preserving way to have no JIT.
 */
void armv7m_smc_hit(armv7m_cpu_t *c, uint32_t addr)
{
#if ARMV7M_CORE_COUNT > 1
    if (c->mp) {
        armv7m_mp_hit(c, addr);
        return;
    }
#endif
    const uint32_t page = (addr - c->smc_base) >> 12;

    if (!c->smc_wide && page < 32u * (uint32_t)(sizeof(c->smc_bits) /
                                                 sizeof(c->smc_bits[0])) &&
        (c->smc_bits[page >> 5] & (1u << (page & 31u))) == 0u) {
        return;
    }
    c->smc_span = 0u;
    c->smc_wide = false;
    c->smc_watch = 0u;
    c->smc_stop = true; /* for a store from inside a block */
    memset(c->smc_bits, 0, sizeof(c->smc_bits));
    if (armv7m_backend->invalidate != NULL) {
        armv7m_backend->invalidate((emu_cpu_t *)c, addr, 4u);
    }
}

static EMU_ALWAYS_INLINE armv7m_cpu_t *cpu_of(const emu_cpu_t *cpu)
{
    return (armv7m_cpu_t *)(uintptr_t)(const void *)cpu;
}

static emu_cpu_t *armv7m_instance(unsigned index)
{
    return (index < ARMV7M_CORE_COUNT) ? (emu_cpu_t *)&g_cpu[index] : NULL;
}

static void armv7m_ops_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid)
{
    armv7m_cpu_t *const c = cpu_of(cpu);

    memset(c, 0, sizeof(*c));
    c->bus = bus;
    c->coreid = coreid;
#if ARMV7M_CORE_COUNT > 1
    if (coreid < ARMV7M_CORE_COUNT && c == &g_cpu[coreid]) {
        armv7m_mp_join(c);
    }
#endif
    armv7m_reset_state(c);
    c->access_priv = true;
    c->state = EMU_STATE_RUNNING;
}

#if EMU_GUEST_ARCH_ARMV6M
static void armv6m_ops_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid)
{
    armv7m_ops_init(cpu, bus, coreid);
    /* Then the reset again: its values are the model's. */
    cpu_of(cpu)->v6 = true;
    armv7m_reset_state(cpu_of(cpu));
}
#endif

#if EMU_GUEST_ARCH_ARMV8M
static void armv8m_ops_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid)
{
    armv7m_ops_init(cpu, bus, coreid);
    cpu_of(cpu)->v8 = true;
    armv7m_reset_state(cpu_of(cpu));
}
#endif

#if EMU_GUEST_ARCH_ARMV81M
static void armv81m_ops_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid)
{
    armv7m_ops_init(cpu, bus, coreid);
    cpu_of(cpu)->v8 = true;
    cpu_of(cpu)->v81 = true;
    armv7m_reset_state(cpu_of(cpu));
}
#endif

#if EMU_GUEST_ARCH_ARMV8M_TZ
static void armv8m_tz_ops_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid)
{
    armv7m_ops_init(cpu, bus, coreid);
    cpu_of(cpu)->v8 = true;
    cpu_of(cpu)->tz = true;
    armv7m_reset_state(cpu_of(cpu));
}
#endif

#if EMU_GUEST_ARCH_ARMV81M_TZ
static void armv81m_tz_ops_init(emu_cpu_t *cpu, emu_bus_t *bus,
                                uint32_t coreid)
{
    armv7m_ops_init(cpu, bus, coreid);
    cpu_of(cpu)->v8 = true;
    cpu_of(cpu)->v81 = true;
    cpu_of(cpu)->tz = true;
    armv7m_reset_state(cpu_of(cpu));
}
#endif

static void armv7m_ops_reset(emu_cpu_t *cpu, uint32_t reset_pc)
{
    armv7m_cpu_t *const c = cpu_of(cpu);

    armv7m_reset_state(c);
    c->access_priv = true;
    c->state = EMU_STATE_RUNNING;
    c->r[ARMV7M_PC] = reset_pc;
    c->smc_span = 0u;
    c->smc_wide = false;
    c->smc_watch = 0u;
    memset(c->smc_bits, 0, sizeof(c->smc_bits));
    /* A new guest earns the image and peripheral windows afresh. */
    c->rom_armed = false;
    c->rom_reads = 0u;
    c->pt_armed = false;
    if (armv7m_backend->reset != NULL) {
        armv7m_backend->reset(cpu);
    }

    /*
     * VTOR follows the image, and **not the architecture's reset value
     * of zero**.
     *
     * On real silicon the vector table is at address 0 because that is
     * where the part aliases its flash at boot. Here a guest is linked at
     * the flash's own address (armv7m_memmap.h) and 0 is the ITCM, empty
     * at reset, so taking the architectural default would read a table of
     * zeroes, fall back to the loader's entry point, and begin executing
     * at the *table* -- whose first word is a stack pointer. That decodes
     * as whatever the address happens to look like, which is the
     * silent-wrong-answer shape rather than a fault. An F746 program sets
     * VTOR to its flash in SystemInit for the same reason.
     */
    c->vtor = reset_pc;
#if ARMV7M_CORE_COUNT > 1
    armv7m_mp_reset(c); /* the second of two waits, whatever it was given */
#endif
}

/*
 * The reset sequence, which on this architecture is a *table read* and
 * not a jump.
 *
 * Offset 0 of the vector table is the initial stack pointer and offset 4
 * is the reset address, with its low bit set because every branch target
 * in Thumb state carries it. A guest linked by any ARM toolchain
 * provides both, and reading them is what makes an ordinary `.bin` run
 * without the loader knowing where main is.
 *
 * **The low bit has to be masked off the pc.** It selects the
 * instruction set on a real core and is not part of the address; leaving
 * it in makes every fetch misaligned by one, which presents as garbage
 * instructions rather than as a bad branch.
 *
 * If the table is unreadable -- a guest loaded somewhere else, a bus
 * with no memory at VTOR -- the fall-back is the entry point the loader
 * gave us, and the stack goes to the top of RAM. That keeps a flat
 * `.bin` with no table runnable, which is what the other three
 * frontends' guests are.
 */
/*
 * For an ELF: its entry point, and the base of the PT_LOAD segment that
 * holds it -- which is where every ARM toolchain puts the vector table,
 * and where a `.bin` of the same program is loaded. False for anything
 * that is not a little-endian ELF32 with such a segment.
 */
static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static bool elf_table_base(const void *image, uint32_t size, uint32_t *base,
                           uint32_t *entry)
{
    const uint8_t *const e = (const uint8_t *)image;

    if (e == NULL || size < 52u || e[0] != 0x7Fu || e[1] != 'E' ||
        e[2] != 'L' || e[3] != 'F' || e[4] != 1u /* ELF32 */ ||
        e[5] != 1u /* little-endian */) {
        return false;
    }
    const uint32_t phoff = le32(e + 28);
    const uint32_t phentsize = (uint32_t)e[42] | ((uint32_t)e[43] << 8);
    const uint32_t phnum = (uint32_t)e[44] | ((uint32_t)e[45] << 8);
    const uint32_t at = le32(e + 24) & ~1u;

    for (uint32_t i = 0; i < phnum; i++) {
        const uint64_t ph = (uint64_t)phoff + (uint64_t)i * phentsize;

        if (phentsize < 32u || ph + 32u > size) {
            return false;
        }
        const uint8_t *const h = e + ph;
        const uint32_t vaddr = le32(h + 8);
        const uint32_t memsz = le32(h + 20);

        if (le32(h) == 1u /* PT_LOAD */ && at >= vaddr &&
            (uint64_t)at < (uint64_t)vaddr + memsz) {
            *base = vaddr;
            *entry = le32(e + 24);
            return true;
        }
    }
    return false;
}

static void armv7m_ops_boot(emu_cpu_t *cpu, const emu_boot_info_t *info)
{
    armv7m_cpu_t *const c = cpu_of(cpu);
    uint32_t sp = 0u;
    uint32_t entry = 0u;
    uint32_t elf_base = 0u;
    uint32_t elf_entry = 0u;
    const bool is_elf =
        elf_table_base(info->image, info->image_size, &elf_base, &elf_entry);

    /*
     * **An ELF's entry point is not its vector table.** reset() points
     * VTOR at the reset pc, which for a `.bin` is the load address --
     * the table -- and for an ELF is e_entry: the reset *handler*, with
     * the Thumb bit set. So every ELF read its "table" from an odd
     * address in the middle of its own code, took a stack pointer and a
     * reset vector from instruction bytes, and ran 0 to 2 instructions
     * from an address that changed with the build (0x0442914a,
     * 0x4b600120). Nothing noticed because ctest runs these guests as
     * `.bin`; gdb, which needs the ELF for its symbols, did.
     */
    if (is_elf) {
        c->vtor = elf_base;
    }

    c->r[ARMV7M_SP] = (info->ram_base + info->ram_size) & ~7u;

    /*
     * The two words are read separately. A reset vector is honoured on
     * its own; an initial stack pointer of **zero** means the loader's
     * -- the top of whatever RAM this machine has, set just above --
     * which is what this tree's guests put there, because the same image
     * runs on a host with a megabyte and a board with a fifth of it. A
     * real core would load zero and fault on the first push, which tells
     * nobody anything a test guest could act on.
     */
    if (emu_bus_read(c->bus, c->vtor, 4u, &sp) != EMU_FAULT_NONE) {
        sp = 0u;
    }
    if (emu_bus_read(c->bus, c->vtor + 4u, 4u, &entry) == EMU_FAULT_NONE &&
        entry != 0u) {
        if (sp != 0u) {
            c->r[ARMV7M_SP] = sp & ~3u;
        }
        c->r[ARMV7M_PC] = entry & ~1u;
        /* EPSR.T comes from the reset vector's low bit, as on silicon. */
        c->xpsr = (c->xpsr & ~ARMV7M_T) | ((entry & 1u) ? ARMV7M_T : 0u);
    }
    /*
     * And where the ELF names an entry its table does not -- no table at
     * the segment base, or one whose reset vector is elsewhere -- the
     * ELF is the authority on where it starts.
     */
    if (is_elf && entry != elf_entry) {
        c->r[ARMV7M_PC] = elf_entry & ~1u;
        c->xpsr = (c->xpsr & ~ARMV7M_T) | ((elf_entry & 1u) ? ARMV7M_T : 0u);
    }
    /* The main stack is the one reset selects, and r13 mirrors it. */
    c->msp = c->r[ARMV7M_SP];
#if ARMV7M_TU
    if (armv7m_has_tu(c)) {
        armv7m_tu_started(c);
    }
#endif
}

#if ARMV7M_TU
/* The ITM and the DWT; and behind an M55's, its performance counters. */
static uint32_t tu_size(const armv7m_cpu_t *c)
{
#if ARMV81M_PMU
    if (armv7m_is_v81(c)) {
        return ARMV81M_PAGES;
    }
#endif
    (void)c;
    return ARMV7M_TU_SIZE;
}
#endif

/*
 * The SysTick and NVIC block, which every Cortex-M puts at the same
 * address -- so it is the frontend's device and not a platform's.
 *
 * add_core_devices rather than add_shared_devices: the SCS is banked per
 * core on a multi-core part, and getting that wrong on a single-core
 * frontend would be invisible now and wrong the moment there are two.
 */
static bool armv7m_add_core_devices(emu_cpu_t *cpu, emu_bus_t *bus,
                                    unsigned index)
{
    (void)index;
#if ARMV7M_CORE_COUNT > 1
    if (!armv7m_mp_devices(cpu_of(cpu), bus)) {
        return false;
    }
#endif
#if ARMV7M_TU
    if (armv7m_has_tu(cpu_of(cpu)) &&
        !(emu_bus_add_mmio(bus, "itm-dwt", ARMV7M_TU_BASE, tu_size(cpu_of(cpu)),
                           &armv7m_tu_ops, cpu_of(cpu)) &&
          emu_bus_add_mmio(bus, "tpiu", ARMV7M_TPIU_BASE, ARMV7M_TPIU_SIZE,
                           &armv7m_tpiu_ops, cpu_of(cpu)))) {
        return false;
    }
#endif
#if ARMV81M_PMU
    if (armv7m_is_v81(cpu_of(cpu)) &&
        !emu_bus_add_mmio(bus, "m55", ARMV81M_OWN_BASE, ARMV81M_OWN_SIZE,
                          &armv81m_own_ops, cpu_of(cpu))) {
        return false;
    }
#endif
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(cpu_of(cpu))) { /* the state's own, and the other's */
        return emu_bus_add_mmio(bus, "scs", ARMV7M_SCS_BASE, ARMV7M_SCS_SIZE,
                                &armv8m_tz_scs_ops, cpu_of(cpu)) &&
               emu_bus_add_mmio(bus, "scs-ns", ARMV8M_SCS_NS_BASE,
                                ARMV7M_SCS_SIZE, &armv8m_tz_scs_ns_ops,
                                cpu_of(cpu));
    }
#endif
#if ARMV6M_MTB
    if (armv7m_is_v6(cpu_of(cpu)) &&
        !emu_bus_add_mmio(bus, "mtb", ARMV6M_MTB_BASE, ARMV6M_MTB_SIZE,
                          &armv6m_mtb_ops, cpu_of(cpu))) {
        return false;
    }
#endif
#if ARMV6M_ANY
    if (armv7m_is_v6(cpu_of(cpu))) {
        return emu_bus_add_mmio(bus, "scs", ARMV7M_SCS_BASE, ARMV7M_SCS_SIZE,
                                &armv6m_scs_ops, cpu_of(cpu));
    }
#endif
    return emu_bus_add_mmio(bus, "scs", ARMV7M_SCS_BASE, ARMV7M_SCS_SIZE,
                            &armv7m_scs_ops, cpu_of(cpu));
}

/* Who listens to the trace pin, or to the port (docs/trace.md). */
static bool armv7m_ops_set_swo(emu_cpu_t *cpu, bool parallel, emu_swo_fn fn, void *ctx)
{
#if ARMV7M_TU
    if (armv7m_has_tu(cpu_of(cpu))) {
        armv7m_tu_set_swo(cpu_of(cpu), parallel, fn, ctx);
        return true;
    }
#endif
    (void)cpu;
    (void)parallel;
    (void)fn;
    (void)ctx;
    return false;
}

/* Nothing runs now, and whoever looks at the units has the time. */
static void trace_units_rest(armv7m_cpu_t *c)
{
#if ARMV7M_TU
    if (armv7m_has_tu(c)) {
        armv7m_tu_slice(c);
    }
#endif
#if ARMV7M_UNITS
    c->tu.mode = ARMV7M_TU_OUT;
#else
    (void)c;
#endif
}

/*
 * A device raising its line. Source numbers are external IRQ numbers --
 * 0 is exception 16 -- which is the numbering a guest's NVIC_ISER bit
 * positions use, so a platform does not have to add the offset.
 */
static void armv7m_ops_set_irq(emu_cpu_t *cpu, uint32_t source, bool level)
{
#if ARMV7M_CORE_COUNT > 1
    if (cpu_of(cpu)->mp) { /* wired to both, as on the RP2350 */
        armv7m_mp_line(source, level);
        return;
    }
#endif
    armv7m_set_irq(cpu_of(cpu), source, level);
}

/* The NMI pin: the exception pended, as ICSR.NMIPENDSET does. */
static void armv7m_ops_set_nmi(emu_cpu_t *cpu)
{
    armv7m_set_pending(cpu_of(cpu), ARMV7M_EXC_NMI, true);
}

static emu_run_reason_t armv7m_ops_run(emu_cpu_t *cpu, uint32_t budget,
                                       uint32_t *retired)
{
    emu_run_reason_t why;

#if ARMV7M_CORE_COUNT > 1
    if (cpu_of(cpu)->mp) {
        armv7m_mp_begin(cpu_of(cpu));
        why = armv7m_backend->run(cpu, budget, retired);
        armv7m_mp_end(cpu_of(cpu), *retired < budget ? budget - *retired : 0u);
    } else
#endif
    {
        why = armv7m_backend->run(cpu, budget, retired);
    }

    /*
     * Whatever ran, xPSR is whole again before anything outside looks:
     * the status line, a state dump, a debugger. A no-op after the
     * interpreter, which never leaves the flags anywhere else.
     */
    armv7m_flags_pack(cpu_of(cpu));
    trace_units_rest(cpu_of(cpu));
    return why;
}

/*
 * The platform says which backend it wants, as it does for the other
 * frontends. On a host that is a statement about coverage: "the cases
 * match the board interpreted" and "they match through translated code"
 * are different claims, and a runner that inherited a default could make
 * neither honestly.
 */
static bool armv7m_select_backend(emu_cpu_t *cpu, bool want_jit)
{
#if EMU_HAVE_JIT
    armv7m_backend = want_jit ? &armv7m_backend_jit : &armv7m_backend_interp;
#else
    (void)want_jit;
    armv7m_backend = &armv7m_backend_interp;
#endif
    return armv7m_backend->init == NULL || armv7m_backend->init(cpu);
}

static void armv7m_ops_invalidate(emu_cpu_t *cpu, uint32_t addr, uint32_t len)
{
    if (armv7m_backend->invalidate != NULL) {
        armv7m_backend->invalidate(cpu, addr, len);
    }
}

/*
 * One instruction whatever the backend; see emu_backend_t::step. This
 * one always called the interpreter, which was exact and was correct
 * here only because a7_bind re-derives everything the JIT keeps on its
 * next entry -- PowerPC's does not, and the framework's step is what all
 * four use now. Packed on the way out as run is.
 */
static emu_run_reason_t armv7m_ops_step(emu_cpu_t *cpu)
{
    uint32_t n = 0u;
    emu_run_reason_t why;

#if ARMV7M_CORE_COUNT > 1
    if (cpu_of(cpu)->mp) {
        armv7m_mp_begin(cpu_of(cpu));
    }
#endif
    if (armv7m_backend->step != NULL) {
        why = armv7m_backend->step(cpu);
    } else {
        why = armv7m_run(cpu_of(cpu), 1u, &n);
    }
#if ARMV7M_CORE_COUNT > 1
    if (cpu_of(cpu)->mp) {
        armv7m_mp_end(cpu_of(cpu), 0u);
    }
#endif
    armv7m_flags_pack(cpu_of(cpu));
    trace_units_rest(cpu_of(cpu));
    return why;
}

static void armv7m_ops_halt(emu_cpu_t *cpu)
{
    cpu_of(cpu)->state = EMU_STATE_HALTED;
}

static void armv7m_ops_set_trace(emu_cpu_t *cpu, emu_trace_fn fn, void *user)
{
#if EMU_ENABLE_TRACE
    armv7m_cpu_t *const c = cpu_of(cpu);

    c->trace = fn;
    c->trace_user = user;
#else
    (void)cpu;
    (void)fn;
    (void)user;
#endif
}

static void armv7m_ops_status(const emu_cpu_t *cpu, emu_cpu_status_t *out)
{
    const armv7m_cpu_t *const c = cpu_of(cpu);

    memset(out, 0, sizeof(*out));
    out->pc = c->r[ARMV7M_PC];
    out->retired = c->retired;
    out->state = c->state;
    out->backend = armv7m_backend->name;
    out->faulted = c->faulted;
    out->fault_pc = c->fault_pc;
    out->fault_insn = c->fault_insn;
    out->fault_why =
        c->lockup ? "lockup, a fault at a priority that cannot take one" : NULL;
    out->reset_by = c->reset_by;
    out->restarts = c->reset_by != NULL;
#if ARMV7M_CORE_COUNT > 1
    if (c->mp) {
        out->wakeable = armv7m_mp_wakeable(c);
        if (armv7m_mp_over(c)) {
            out->state = EMU_STATE_HALTED;
        }
    }
#endif
}

/*
 * The names AAPCS uses, because they are what a disassembly of any
 * compiled guest prints and what a person reading `info registers`
 * expects. r12 is ip, r13 sp, r14 lr, r15 pc.
 */
static const char *hex8(char *b, uint32_t v)
{
    for (int i = 7; i >= 0; i--) {
        b[7 - i] = "0123456789abcdef"[(v >> (4 * i)) & 0xFu];
    }
    b[8] = '\0';
    return b;
}

/*
 * The words of the System Control Space that say what a fault did, as the
 * core itself would read them, privileged: what is pending and active is in
 * no field of the core's.
 */
static void dump_scs(armv7m_cpu_t *c, const struct emu_dev_ops *scs,
                     const char *whose, emu_print_fn out, void *ctx)
{
    static const struct {
        const char *name;
        uint32_t off;
    } k_words[] = {
        {"icsr ", 0xD04u},   {"  shcsr ", 0xD24u}, {"  cfsr ", 0xD28u},
        {"  hfsr ", 0xD2Cu}, {"  mmfar ", 0xD34u}, {"  bfar ", 0xD38u},
    };
    const bool priv = c->access_priv;
    char b[9];

    c->access_priv = true;
    out(ctx, whose);
    for (unsigned i = 0u; i < sizeof(k_words) / sizeof(k_words[0]); i++) {
        uint32_t v = 0u;

        (void)scs->read(c, k_words[i].off, 4u, &v);
        out(ctx, k_words[i].name);
        out(ctx, hex8(b, v));
    }
    c->access_priv = priv;
}

/*
 * The state a fault leaves behind, in the order one reads it: where the
 * core is and in what mode, then the registers, then the stacks, the
 * masks, and the fault status that says why. CFSR is printed whole and
 * MMFAR/BFAR beside it, because which of the two addresses is valid is a
 * CFSR bit -- reading the wrong one is the classic misdiagnosis.
 */
static void armv7m_dump(const emu_cpu_t *cpu, emu_print_fn out, void *ctx)
{
    const armv7m_cpu_t *const c = cpu_of(cpu);
    char b[9];

    out(ctx, "\n  pc   ");
    out(ctx, hex8(b, c->r[ARMV7M_PC]));
    out(ctx, "  xpsr ");
    out(ctx, hex8(b, c->xpsr));
    out(ctx, "  ipsr ");
    out(ctx, hex8(b, c->xpsr & ARMV7M_IPSR_MASK));
    out(ctx, c->lockup ? "  LOCKUP" : "");
    for (unsigned i = 0u; i < 13u; i++) {
        static const char *const names[13] = {
            "r0  ", "r1  ", "r2  ", "r3  ", "r4  ", "r5  ", "r6  ",
            "r7  ", "r8  ", "r9  ", "r10 ", "r11 ", "r12 ",
        };

        out(ctx, (i % 4u) == 0u ? "\n  " : "  ");
        out(ctx, names[i]);
        out(ctx, hex8(b, c->r[i]));
    }
    out(ctx, "\n  sp   ");
    out(ctx, hex8(b, c->r[ARMV7M_SP]));
    out(ctx, "  lr   ");
    out(ctx, hex8(b, c->r[ARMV7M_LR]));
    out(ctx, "  msp  ");
    out(ctx, hex8(b, c->msp));
    out(ctx, "  psp  ");
    out(ctx, hex8(b, c->psp));
    out(ctx, "\n  control ");
    out(ctx, hex8(b, c->control));
    out(ctx, "  primask ");
    out(ctx, hex8(b, c->primask));
    out(ctx, "  faultmask ");
    out(ctx, hex8(b, c->faultmask));
    out(ctx, "  basepri ");
    out(ctx, hex8(b, c->basepri));
    out(ctx, "\n  cfsr ");
    out(ctx, hex8(b, c->cfsr));
    out(ctx, "  hfsr ");
    out(ctx, hex8(b, c->hfsr));
    out(ctx, "  mmfar, bfar ");
    out(ctx, hex8(b, c->far));
    /* What a lazy save left: LSPACT and the RDY bits of its reservation. */
    out(ctx, "\n  fpccr ");
    out(ctx, hex8(b, c->fpccr));
    out(ctx, "  fpcar ");
    out(ctx, hex8(b, c->fpcar));
#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c)) {
        /* What is above is the state in use's; the same of the other's. */
        out(ctx, c->secure ? "\n  Secure state;  sfsr "
                           : "\n  Non-secure state;  sfsr ");
        out(ctx, hex8(b, c->sfsr));
        out(ctx, "  the other's address ");
        out(ctx, hex8(b, c->o.far));
        out(ctx, "  bfsr ");
        out(ctx, hex8(b, c->tz_bfsr));
        out(ctx, "\n  the other:  msp ");
        out(ctx, hex8(b, c->o.msp));
        out(ctx, "  psp ");
        out(ctx, hex8(b, c->o.psp));
        out(ctx, "  control ");
        out(ctx, hex8(b, c->o.control));
        out(ctx, "  cfsr ");
        out(ctx, hex8(b, c->o.cfsr));
    }
#endif
    if (!armv7m_is_v6(c)) {
        armv7m_cpu_t *const w = (armv7m_cpu_t *)(uintptr_t)cpu;

#if ARMV8M_TZ_ANY
        if (armv7m_is_tz(c)) {
            const bool secure = c->secure;

            if (!secure) { /* the one that sees both */
                tz_bank_swap(w);
            }
            dump_scs(w, &armv8m_tz_scs_ops, "\n  S:  ", out, ctx);
            dump_scs(w, &armv8m_tz_scs_ns_ops, "\n  NS: ", out, ctx);
            {
                uint32_t far = 0u;

                (void)armv8m_tz_scs_ops.read(w, 0xDE8u, 4u, &far);
                out(ctx, "  sfsr ");
                out(ctx, hex8(b, c->sfsr));
                out(ctx, "  sfar ");
                out(ctx, hex8(b, far));
            }
            if (!secure) {
                tz_bank_swap(w);
            }
        } else
#endif
        {
            dump_scs(w, &armv7m_scs_ops, "\n  SCS: ", out, ctx);
        }
    }
    out(ctx, "\n  last fault at ");
    out(ctx, hex8(b, c->fault_pc));
    out(ctx, " encoding ");
    out(ctx, hex8(b, c->fault_insn));
    out(ctx, "\n");
}

static const char *armv7m_reg_name(unsigned r)
{
    static const char *const k[ARMV7M_NREGS] = {
        "r0", "r1", "r2",  "r3",  "r4", "r5", "r6", "r7",
        "r8", "r9", "r10", "r11", "ip", "sp", "lr", "pc",
    };
    return (r < ARMV7M_NREGS) ? k[r] : "?";
}

static uint32_t armv7m_reg_read(const emu_cpu_t *cpu, unsigned r)
{
    return (r < ARMV7M_NREGS) ? cpu_of(cpu)->r[r] : 0u;
}

static void armv7m_reg_write(emu_cpu_t *cpu, unsigned r, uint32_t v)
{
    if (r < ARMV7M_NREGS) {
        cpu_of(cpu)->r[r] = v;
    }
}

#if EMU_HAVE_JIT
/*
 * How the translator handled what it was given: lowered, handed to the
 * interpreter from inside a block, or declined. Counted per instruction
 * *translated*, not per instruction executed -- so it says what the
 * translator met, and a loop counts once however often it runs.
 */
static void put_dec(emu_print_fn out, void *ctx, uint64_t v)
{
    char buf[24];
    unsigned i = sizeof(buf);

    buf[--i] = '\0';
    do {
        buf[--i] = (char)('0' + (unsigned)(v % 10u));
        v /= 10u;
    } while (v != 0u && i > 0u);
    out(ctx, &buf[i]);
}

static void put_top(emu_print_fn out, void *ctx, const char *title,
                    const uint32_t *by_op)
{
#if ARMV81M_ANY
    static const uint32_t nops = 512u;
#else
    static const uint32_t nops = (uint32_t)ARMV7M_OP_COUNT;
#endif
    bool used[512] = {false};

    out(ctx, title);
    for (unsigned k = 0u; k < 16u; k++) {
        uint32_t best = 0u;
        uint32_t at = 0u;

        for (uint32_t op = 0u; op < nops; op++) {
            if (!used[op] && by_op[op] > best) {
                best = by_op[op];
                at = op;
            }
        }
        if (best == 0u) {
            break;
        }
        used[at] = true;
        out(ctx, " ");
#if ARMV81M_ANY
        out(ctx, at >= (uint32_t)ARMV7M_OP_COUNT ? armv81m_ir_stat_name(at)
                                                 : armv7m_op_name(at));
#else
        out(ctx, armv7m_op_name(at));
#endif
        out(ctx, ":");
        put_dec(out, ctx, best);
    }
    out(ctx, "\n");
}

static void armv7m_report(emu_print_fn out, void *ctx)
{
    const armv7m_ir_stats_t *const s = armv7m_ir_get_stats();

    if (s->native + s->helper + s->declined == 0u) {
        return;
    }
    out(ctx, "\n-- armv7m translator (per instruction translated) --\n"
             "  lowered  ");
    put_dec(out, ctx, s->native);
    out(ctx, "  helper ");
    put_dec(out, ctx, s->helper);
    out(ctx, "  declined ");
    put_dec(out, ctx, s->declined);
    out(ctx, "\n");
    put_top(out, ctx, "  helper  ", s->helper_by_op);
    put_top(out, ctx, "  declined", s->declined_by_op);
}
#endif

/*
 * What the two models share, which is every hook but init: one core, one
 * register file, one pair of backends. A_* are where they differ.
 */
#if ARMV7M_ENABLE_DISASM
#define A_DISASM(fn) fn
#else
#define A_DISASM(fn) NULL
#endif
#if EMU_HAVE_JIT
#define A_REPORT .report = armv7m_report,
#else
#define A_REPORT
#endif

/* EM_ARM. A Thumb-2 image is an ARM ELF; the instruction set is recorded
 * in the entry point's low bit and in attributes, not in e_machine --
 * and nor is the architecture's version, so an ELF for an M33 is given
 * to the first of the two and `--frontend armv8m` says otherwise. */
#define ARMVXM_FRONTEND(a_name, a_desc, a_map, a_init, a_disasm, a_gdb, a_part) \
    {                                                                         \
        .name = a_name, .desc = a_desc, .nregs = ARMV7M_NREGS, .ncores = 1u,  \
        .max_cores = ARMV7M_CORE_COUNT,                                       \
        .elf_machine = 40u, .guest_map = a_map, .instance = armv7m_instance,  \
        .init = a_init, .reset = armv7m_ops_reset, .boot = armv7m_ops_boot,   \
        .run = armv7m_ops_run, .step = armv7m_ops_step,                       \
        .halt = armv7m_ops_halt, .set_trace = armv7m_ops_set_trace,           \
        .select_backend = armv7m_select_backend,                              \
        .invalidate = armv7m_ops_invalidate, .status = armv7m_ops_status,     \
        .add_core_devices = armv7m_add_core_devices,                          \
        .set_irq = armv7m_ops_set_irq, .set_nmi = armv7m_ops_set_nmi,         \
        .set_swo = armv7m_ops_set_swo,                                        \
        .dump = armv7m_dump, .reg_name = armv7m_reg_name,                     \
        .reg_read = armv7m_reg_read, .reg_write = armv7m_reg_write,           \
        .gdb_target = a_gdb, .disasm = A_DISASM(a_disasm), .set_part = a_part, \
        A_REPORT                                                              \
    }

#if EMU_GUEST_ARCH_ARMV7M
/* The M7's map, as the F746 has it: armv7m_memmap.h. */
static const emu_guest_map_t k_armv7m_map = {
    .rom_base = ARMV7M_GUEST_FLASH_BASE,
    .ram_base = ARMV7M_GUEST_RAM_BASE,
    .tcm_base = ARMV7M_GUEST_ITCM_BASE,
    .tcm_size = ARMV7M_GUEST_ITCM_SIZE,
};

const emu_cpu_ops_t armv7m_frontend =
    ARMVXM_FRONTEND("armv7m", "ARM Cortex-M (ARMv7E-M, Thumb-2)",
                    &k_armv7m_map, armv7m_ops_init, armv7m_disasm,
                    armv7m_gdb_target, NULL);
#endif

#if EMU_GUEST_ARCH_ARMV6M
/* An STM32G0's, and every small STM32's: the same two addresses again. */
static const emu_guest_map_t k_armv6m_map = {
    .rom_base = ARMV7M_GUEST_FLASH_BASE,
    .ram_base = ARMV7M_GUEST_RAM_BASE,
};

const emu_cpu_ops_t armv6m_frontend =
    ARMVXM_FRONTEND("armv6m", "ARM Cortex-M0+ (ARMv6-M)", &k_armv6m_map,
                    armv6m_ops_init, armv6m_disasm, armv6m_gdb_target, NULL);
#endif

#if EMU_GUEST_ARCH_ARMV8M
/* An STM32 M33's: the same flash and RAM, and no TCM (armv7m_memmap.h). */
static const emu_guest_map_t k_armv8m_map = {
    .rom_base = ARMV7M_GUEST_FLASH_BASE,
    .ram_base = ARMV7M_GUEST_RAM_BASE,
};

const emu_cpu_ops_t armv8m_frontend =
    ARMVXM_FRONTEND("armv8m", "ARM Cortex-M33 (ARMv8-M Mainline)",
                    &k_armv8m_map, armv8m_ops_init, armv8m_disasm,
                    armv7m_gdb_target, NULL);
#endif

#if EMU_GUEST_ARCH_ARMV8M_TZ
/* And with its Security Extension: the same image runs, in the Secure
 * state. How memory divides is the guest's to say, to the SAU. */
static const emu_guest_map_t k_armv8m_tz_map = {
    .rom_base = ARMV7M_GUEST_FLASH_BASE,
    .ram_base = ARMV7M_GUEST_RAM_BASE,
};

const emu_cpu_ops_t armv8m_tz_frontend =
    ARMVXM_FRONTEND("armv8m-tz", "ARM Cortex-M33 with TrustZone",
                    &k_armv8m_tz_map, armv8m_tz_ops_init, armv8m_disasm,
                    armv7m_gdb_target, tz_set_part);
#endif

#if EMU_GUEST_ARCH_ARMV81M
/* The same addresses, where every Cortex-M image may be linked: the N6's
 * own are its boot ROM's, and it has no flash to give (armv7m_memmap.h). */
static const emu_guest_map_t k_armv81m_map = {
    .rom_base = ARMV7M_GUEST_FLASH_BASE,
    .ram_base = ARMV7M_GUEST_RAM_BASE,
};

const emu_cpu_ops_t armv81m_frontend =
    ARMVXM_FRONTEND("armv81m", "ARM Cortex-M55 (ARMv8.1-M, MVE)",
                    &k_armv81m_map, armv81m_ops_init, armv81m_disasm,
                    armv7m_gdb_target, NULL);
#endif

#if EMU_GUEST_ARCH_ARMV81M_TZ
/* And that core with its Security Extension, as the M33 with its own. */
static const emu_guest_map_t k_armv81m_tz_map = {
    .rom_base = ARMV7M_GUEST_FLASH_BASE,
    .ram_base = ARMV7M_GUEST_RAM_BASE,
};

const emu_cpu_ops_t armv81m_tz_frontend =
    ARMVXM_FRONTEND("armv81m-tz", "ARM Cortex-M55 with TrustZone",
                    &k_armv81m_tz_map, armv81m_tz_ops_init, armv81m_disasm,
                    armv7m_gdb_target, NULL);
#endif
