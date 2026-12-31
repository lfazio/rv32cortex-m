/* SPDX-License-Identifier: Apache-2.0 */
/*
 * g4mh_frontend.c - The RH850 G4MH frontend's emu_cpu_ops_t.
 *
 * The counterpart of rv32_frontend.c, and deliberately shaped the same
 * way: everything a platform is allowed to know about this frontend, with
 * the core, the interrupt controller and the backend selection behind it.
 *
 * Nothing here is on a per-instruction path -- `run` hands a whole budget
 * to the backend and every other entry point is setup or fires on a trap.
 */

#include "emu/emu_cpu.h"
#include "emu/emu_gdb.h"
#include "emu/emu_memmap.h"

#include "g4mh/g4mh_cpu.h"
#include "g4mh/g4mh_backend.h"
#include "emu/emu_jit.h"
#include "g4mh/g4mh_decode.h"
#include "g4mh/g4mh_disasm.h"
#include "g4mh/g4mh_boot.h"
#include "g4mh/g4mh_clock.h"
#include "g4mh/g4mh_intc.h"
#include "g4mh/g4mh_intercpu.h"
#include "g4mh/g4mh_memmap.h"
#include "g4mh/g4mh_ecm.h"
#include "g4mh/g4mh_kcrc.h"
#include "g4mh/g4mh_ltsc.h"
#include "g4mh/g4mh_option.h"
#include "g4mh/g4mh_ostm.h"
#include "g4mh/g4mh_port.h"
#include "g4mh/g4mh_wdtb.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

/*
 * The processing elements, statically allocated -- G4MH_PE_COUNT of them,
 * 3 on a host and 1 on the firmware, where 64 KiB of local RAM per core
 * does not fit in 128 KiB of SRAM.
 *
 * INTC1 is per PE and INTC2 is shared, which the register layout already
 * says: EICn is one 16-bit register at base + 0x02 * n in both units, so
 * channels 0-31 are answered by a core's own INTC1 and the rest by the one
 * INTC2. The state is one g4mh_intc_t per core for the local half plus a
 * shared one for the global half; see docs/host/g4mh/multicore.md.
 */
static g4mh_cpu_t g_cpu[G4MH_PE_COUNT] EMU_HOT_DATA;
static g4mh_intc_t g_intc[G4MH_PE_COUNT];
static g4mh_intc2_t g_intc2; /* INTC2: channels 32 and up, for every PE */

/*
 * The inter-CPU peripherals: one state each for the whole system, and
 * one port per core naming which PE is looking, because every one of
 * them has a self region. The ports are what the bus regions bind to.
 */
static g4mh_barrier_t g_barr;
static g4mh_boot_t g_boot;
static g4mh_ipir_t g_ipir;
static g4mh_tptm_t g_tptm;
/* Shared, not per-PE: one counter is the point of a system timebase. */
static g4mh_ltsc_t g_ltsc;
static g4mh_kcrc_t g_kcrc[G4MH_KCRC_COUNT];
static g4mh_ostm_t g_ostm[G4MH_OSTM_COUNT];
static g4mh_wdtb_t g_wdtb[G4MH_WDTB_COUNT];
static g4mh_ecm_t g_ecm;
static g4mh_port_t g_port;
/* What each of those counts, and the words a reset starts them by. */
static g4mh_clock_t g_clock;
static uint32_t g_option[G4MH_OPTION_WORDS];

static void g4mh_wdtb_to_ecm(void *ctx, unsigned unit)
{
    (void)ctx;
    g4mh_ecm_error(&g_ecm, G4MH_WDTB_ECM_ERROR(unit));
}

/*
 * An internal reset, by the ECM. It stops every core: there is no restart
 * here, as on the other frontends, and the run says what asked for it.
 */
static void g4mh_ecm_reset(void *ctx, unsigned error)
{
    const char *by = "ECM";

    (void)ctx;
    switch (error) {
    case G4MH_ECM_ERR_DELAY:
        by = "ECM delay timer";
        break;
    case G4MH_ECM_ERR_OSTM(1u):
        by = "OSTM1";
        break;
    case G4MH_ECM_ERR_OSTM(2u):
        by = "OSTM2";
        break;
    case G4MH_ECM_ERR_WDTB(0u):
        by = "WDTB0";
        break;
    case G4MH_ECM_ERR_WDTB(1u):
        by = "WDTB1";
        break;
    case G4MH_ECM_ERR_WDTB(2u):
        by = "WDTB2";
        break;
    default:
        break;
    }
    g_cpu[0].reset_by = by;
    for (unsigned pe = 0u; pe < G4MH_PE_COUNT; pe++) {
        __atomic_store_n(&g_cpu[pe].state, (uint8_t)EMU_STATE_HALTED,
                         __ATOMIC_RELEASE);
    }
}

static void g4mh_ecm_to_port(void *ctx)
{
    (void)ctx;
    g4mh_port_ecm(&g_port);
}

static g4mh_intercpu_port_t g_barr_port[G4MH_PE_COUNT];
static g4mh_intercpu_port_t g_ipir_port[G4MH_PE_COUNT];
/* PE [i]'s way to the INTC1 of PE [j], by its absolute address. */
static g4mh_intc1_port_t g_intc1_port[G4MH_PE_COUNT][G4MH_PE_COUNT];
static g4mh_intercpu_port_t g_tptm_port[G4MH_PE_COUNT];

/*
 * What time it is, and whether a timer runs that would say something by
 * itself: an interrupt, an error, OSTM0's wave.
 *
 * With none running the devices are brought to the time when one of them is
 * next looked at, and not before. The platform says the time once a slice,
 * and ten devices and their four clocks were 1,100 cycles of it on an M7,
 * 2.3% of CoreMark translated, for a guest that runs no timer or only the
 * one it reads.
 */
static uint64_t g_told;
static bool g_counting;

static void devices_to(uint64_t now);

static bool something_counts(void)
{
    bool counts =
        g4mh_tptm_counts(&g_tptm) || (g_ecm.delay && !g_ecm.delay_done);

    for (unsigned i = 0u; i < G4MH_OSTM_COUNT; i++) {
        counts = counts || g_ostm[i].running;
    }
    for (unsigned i = 0u; i < G4MH_WDTB_COUNT; i++) {
        counts = counts || (g_wdtb[i].running && !g_wdtb[i].failed);
    }
    return counts;
}

bool g4mh_counting(void)
{
    return g_counting;
}

static void devices_now(void)
{
    if (g_clock.now != g_told) {
        devices_to(g_told);
    }
}

/*
 * Every shared device is reached through a twin of its ops, here, once,
 * rather than inside each device's two handlers: one that holds
 * g4mh_sys_lock for the access, which only an SMP host has, and for those
 * that count, one that has first brought them to the time.
 */
#define G4MH_TWIN_OPS(inner, BEFORE, AFTER)                                    \
    static emu_fault_t inner##_twin_rd(void *ctx, uint32_t off, uint32_t size, \
                                       uint32_t *out)                          \
    {                                                                          \
        emu_lock(&g4mh_sys_lock);                                              \
        BEFORE;                                                                \
        const emu_fault_t f = inner.read(ctx, off, size, out);                 \
        emu_unlock(&g4mh_sys_lock);                                            \
        return f;                                                              \
    }                                                                          \
    static emu_fault_t inner##_twin_wr(void *ctx, uint32_t off, uint32_t size, \
                                       uint32_t val)                           \
    {                                                                          \
        emu_lock(&g4mh_sys_lock);                                              \
        BEFORE;                                                                \
        const emu_fault_t f = inner.write(ctx, off, size, val);                \
        AFTER;                                                                 \
        emu_unlock(&g4mh_sys_lock);                                            \
        return f;                                                              \
    }                                                                          \
    static const emu_dev_ops_t inner##_twin = {inner##_twin_rd,                \
                                               inner##_twin_wr, NULL};
#define G4MH_TIMED_OPS(inner)                                                  \
    G4MH_TWIN_OPS(inner, devices_now(), g_counting = something_counts())
G4MH_TIMED_OPS(g4mh_ostm_ops)
G4MH_TIMED_OPS(g4mh_tptm_ops)
G4MH_TIMED_OPS(g4mh_ltsc_ops)
G4MH_TIMED_OPS(g4mh_wdtb_ops)
G4MH_TIMED_OPS(g4mh_ecm_ops)
G4MH_TIMED_OPS(g4mh_clock_iso_ops)
G4MH_TIMED_OPS(g4mh_clock_awo_ops)
#define TIMED_OPS(ops) (&ops##_twin)
#if EMU_SMP
#define G4MH_LOCKED_OPS(inner) G4MH_TWIN_OPS(inner, (void)0, (void)0)
G4MH_LOCKED_OPS(g4mh_intc1_ops)
G4MH_LOCKED_OPS(g4mh_intc1_port_ops)
G4MH_LOCKED_OPS(g4mh_intc2_ops)
G4MH_LOCKED_OPS(g4mh_intif_ops)
G4MH_LOCKED_OPS(g4mh_boot_ops)
G4MH_LOCKED_OPS(g4mh_barrier_ops)
G4MH_LOCKED_OPS(g4mh_ipir_ops)
G4MH_LOCKED_OPS(g4mh_kcrc_ops)
G4MH_LOCKED_OPS(g4mh_fenc_ops)
G4MH_LOCKED_OPS(g4mh_port_ops)
G4MH_LOCKED_OPS(g4mh_jport_ops)
#define SHARED_OPS(ops) (&ops##_twin)
#else
#define SHARED_OPS(ops) (&ops)
#endif

static emu_cpu_t *g4mh_instance(unsigned index)
{
    return (index < G4MH_PE_COUNT) ? (emu_cpu_t *)&g_cpu[index] : NULL;
}

static EMU_ALWAYS_INLINE g4mh_cpu_t *cpu_of(const emu_cpu_t *cpu)
{
    return (g4mh_cpu_t *)(uintptr_t)(const void *)cpu;
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

/*
 * The devices' reset, a core's own with each core and the shared ones with
 * PE0. Every reset and not the first alone: a reload keeps the cores and
 * replaces the guest, and a watchdog the last one left counting would stop
 * the next.
 *
 * **Where the image starts says which reset it is.** In code flash it is
 * the part's, which reads the option bytes and starts from the internal
 * oscillator, a quarter as fast. In RAM something has loaded it, and what
 * loads a program on the part has geared the clocks up first: so has this.
 * Everything else a loader might have set is as the reset leaves it, the
 * watchdogs' clock among it.
 */
static void devices_reset(uint32_t coreid, uint32_t reset_pc)
{
    g4mh_cpu_t *const c = &g_cpu[coreid];
    const emu_unmask_fn unmask = g_intc[coreid].unmask;
    void *const unmask_ctx = g_intc[coreid].unmask_ctx;
    g4mh_options_t opts;

    g4mh_option_read(g_option, &opts);

    /* PE0's instance holds the shared INTC2 half; the others point at it. */
    g4mh_intc_init(&g_intc[coreid], c, (coreid == 0u) ? NULL : &g_intc[0],
                   &g_intc2);
    g4mh_intc_set_unmask(&g_intc[coreid], unmask, unmask_ctx);

    if (coreid == 0u) {
        devices_now(); /* a reset is at a time too */
        opts.clock.geared_up = reset_pc - G4MH_FLASH_BASE >= G4MH_FLASH_SIZE;
        g4mh_clock_reset(&g_clock, &opts.clock);
        g4mh_barrier_init(&g_barr);
        g4mh_ipir_init(&g_ipir);
        g4mh_tptm_init(&g_tptm);
        g4mh_ltsc_init(&g_ltsc);
        for (unsigned i = 0u; i < G4MH_KCRC_COUNT; i++) {
            g4mh_kcrc_init(&g_kcrc[i]);
        }
        /*
         * INTC2 channels, so the controller they go to is the global
         * one -- and through it whichever core EIBD names.
         */
        for (unsigned i = 0u; i < G4MH_OSTM_COUNT; i++) {
            g4mh_ostm_init(&g_ostm[i], &g_intc[0], G4MH_OSTM_CHANNEL(i));
        }
        g4mh_ecm_init(&g_ecm, &g_ostm[0], g4mh_ecm_reset, NULL);
        g4mh_ecm_tell(&g_ecm, g4mh_ecm_to_port, NULL);
        g4mh_port_reset(&g_port);
        for (unsigned i = 1u; i < G4MH_OSTM_COUNT; i++) {
            g4mh_ostm_set_ecm(&g_ostm[i], &g_ecm, G4MH_ECM_ERR_OSTM(i));
        }
        /* WDTBn is CPUn's, interrupting on its INTC1. */
        for (unsigned i = 0u; i < G4MH_WDTB_COUNT; i++) {
            g4mh_wdtb_init(&g_wdtb[i], i,
                           (i < G4MH_PE_COUNT) ? &g_intc[i] : NULL,
                           &opts.wdtb[i], g4mh_wdtb_to_ecm, NULL);
        }
        g4mh_boot_init(&g_boot, opts.disabled);
        g_counting = something_counts();
    }
    /*
     * BOOTCTRL needs every core, because PE0 writing it is what takes
     * PE1 and PE2 out of EMU_STATE_HELD. Attached per core as they are
     * created rather than looked up later, so the table cannot be half
     * filled when the first write arrives.
     */
    g4mh_boot_attach(&g_boot, coreid, c);
    g4mh_ipir_bind(&g_ipir, coreid, &g_intc[coreid]);
    g4mh_tptm_bind(&g_tptm, coreid, &g_intc[coreid]);
    g4mh_ecm_attach(&g_ecm, coreid, &g_intc[coreid]);
    c->ecm = &g_ecm;

    /*
     * Virtualized or not, as OPBT9 has it for this PE: a part is shipped
     * with the bit set for PE0 to PE2, and a program that wants the
     * conventional operation clears HVCFG.HVE and IHVCFG.IHVE itself.
     */
    if (((opts.hve >> coreid) & 1u) != 0u) {
        g_intc[coreid].ihvcfg = G4MH_IHVCFG_IHVE;
        g4mh_hv_enable(c, true);
    }
}

static void g4mh_ops_init(emu_cpu_t *cpu, emu_bus_t *bus, uint32_t coreid)
{
    g4mh_cpu_t *c = cpu_of(cpu);

    /*
     * Unreachable today -- emu_core_open takes the cpu from instance(),
     * which hands out G4MH_PE_COUNT of them, before it calls this -- and
     * stated, because g_intc[coreid] is otherwise bounded by nothing in
     * this function. GCC said so on every build with one PE ("memset
     * writing 1096 bytes into a region of size 0"), as a warning.
     *
     * A three-PE build still reports it, at offset 3288 inside
     * g4mh_ops_init.part.0 -- after this test, and even with the index
     * taken modulo the count, which cannot reach 3. That one is GCC's
     * partial inlining losing the range, not this code.
     */
    if (coreid >= G4MH_PE_COUNT) {
        return;
    }
    g4mh_cpu_init(c, bus, coreid);
    if (coreid == 0u) {
        memset(&g_clock, 0, sizeof(g_clock));
        g_told = 0u;
        g4mh_option_ship(g_option);
        g4mh_port_init(&g_port, &g_ecm);
    }
    g4mh_intc_set_unmask(&g_intc[coreid], NULL, NULL);
    devices_reset(coreid, EMU_GUEST_RAM_BASE);
    /* Join the cross-core reservation tracker, so this core's LDL.W can be
     * broken by another core's store. */
    g4mh_ll_register(c);

#if EMU_HAVE_JIT
    /*
     * Prefer the JIT where it exists. It translates what it can and hands
     * everything else to the interpreter per instruction, so this is a
     * speed choice rather than a coverage one -- but see the host
     * platform, which states which backend it wants rather than
     * inheriting this, because for it the difference *is* coverage.
     */
    g4mh_backend = &g4mh_backend_jit;
#endif
    if (g4mh_backend->init != NULL && !g4mh_backend->init(cpu)) {
        g4mh_backend = &g4mh_backend_interp;
    }
}

static void g4mh_ops_reset(emu_cpu_t *cpu, uint32_t reset_pc)
{
    g4mh_cpu_reset(cpu_of(cpu), reset_pc);
    if (cpu_of(cpu)->coreid < G4MH_PE_COUNT) {
        devices_reset(cpu_of(cpu)->coreid, reset_pc);
    }
    if (g4mh_backend->reset != NULL) {
        g4mh_backend->reset(cpu);
    }
}

static void g4mh_ops_boot(emu_cpu_t *cpu, const emu_boot_info_t *info)
{
    g4mh_cpu_boot(cpu_of(cpu), info->ram_base, info->ram_size);
}

const emu_gdb_target_t *g4mh_gdb_target(void);

/*
 * As RV32's, and for a sharper reason: this frontend has no reference
 * model, so the interpreter is the only statement of what an answer
 * should be. A run that silently translated cannot be diffed against one
 * that did not -- and for a while --jit reached only RV32, which left the
 * G4MH interpreter unreachable from the host altogether.
 */
static bool g4mh_select_backend(emu_cpu_t *cpu, bool want_jit)
{
#if EMU_HAVE_JIT
    g4mh_backend = want_jit ? &g4mh_backend_jit : &g4mh_backend_interp;
#else
    (void)want_jit;
    g4mh_backend = &g4mh_backend_interp;
#endif
    return g4mh_backend->init == NULL || g4mh_backend->init(cpu);
}

/* ------------------------------------------------------------------ */
/* Execution                                                           */
/* ------------------------------------------------------------------ */

static emu_run_reason_t g4mh_ops_run(emu_cpu_t *cpu, uint32_t budget,
                                     uint32_t *retired)
{
    g4mh_cpu_t *c = cpu_of(cpu);

    /*
     * The performance counters are advanced here, from the retired
     * delta, rather than in the interpreter's retire path.
     *
     * Ticking per instruction in the interpreter was the obvious place
     * and was wrong: it counts only *interpreted* instructions, and
     * under the JIT that is a small and arbitrary subset. Measured on a
     * seven-instruction program, the interpreter counted 5 and the JIT
     * counted 2 -- and 2 is the worse answer, because it is plausible.
     * This is the failure mode this project keeps recording: a side
     * effect added to the interpreter that the translated path bypasses.
     *
     * `retired` is maintained by both backends because the status line
     * needs it, so what it has moved by is the one quantity that is already
     * correct either way, and taking it here costs nothing per instruction.
     *
     * And wherever a guest could tell: before STSR reads a counter, LDSR
     * writes one, or the core goes from a guest to the host (g4mh_pm.c).
     */
    const emu_run_reason_t why = g4mh_backend->run(cpu, budget, retired);

    /*
     * Whatever ran, PSW is whole again before anything outside looks --
     * the status line, a state dump, a debugger, a platform writing it.
     * A no-op after the interpreter, which never splits the flags.
     */
    g4mh_flags_pack(c);

    if (EMU_UNLIKELY(c->pm_active)) {
        g4mh_pm_settle(c);
    }
    return why;
}

static void g4mh_ops_invalidate(emu_cpu_t *cpu, uint32_t addr, uint32_t len)
{
    if (g4mh_backend->invalidate != NULL) {
        g4mh_backend->invalidate(cpu, addr, len);
    }
}

static emu_run_reason_t g4mh_ops_step(emu_cpu_t *cpu)
{
    return g4mh_step(cpu_of(cpu));
}

/* ------------------------------------------------------------------ */
/* Platform devices                                                    */
/* ------------------------------------------------------------------ */

/*
 * INTC1 is mapped twice on purpose: once at the SELF alias, which is how
 * core-local code reaches its own controller without knowing its PE
 * number, and once at PE0's absolute base, which is how another core or a
 * debugger reaches it. Both are the same registers, so both get the same
 * device and the same state.
 */
/*
 * INTC2 and the OS timer: one object, mapped into every core's bus at the
 * same address, so all cores see the same global controller.
 */
/*
 * Backing memory for the map above -- and note what is *not* here.
 *
 * Code flash is not allocated. It is where code is executed from, so on a
 * target it is the host part's own flash holding the guest image, exposed
 * read-only and costing no RAM at all; that is exactly what the RV32 side
 * does with its ROM region, and `g4mh_set_flash` is how a platform says
 * so. Backing the architectural 3 MiB with .bss meant this frontend could
 * not link as firmware: 3 MiB of flash plus 384 KiB of cluster RAM plus
 * 64 KiB per PE is 3.44 MiB of .bss on a part with 320 KiB of SRAM.
 *
 * What is left is sized by G4MH_CRAM_KIB and G4MH_LRAM_KIB, because on a
 * microcontroller every byte of it is a byte the guest does not get.
 */
static uint8_t g_cram[G4MH_CRAM_BACKED];
static uint8_t g_lram[G4MH_PE_COUNT][G4MH_LRAM_BACKED];

/* Where code flash is backed, if a platform has said. */
static const void *g_flash_ptr;
static uint32_t g_flash_len;
static bool g_flash_rw;

#if G4MH_FLASH_BACKED > 0u
/*
 * The fallback arena, for a platform that does not supply flash -- the
 * host runner, whose ELF loader writes the image straight into it, so it
 * has to be writable. Firmware sets G4MH_FLASH_KIB=0 and this disappears.
 */
static uint8_t g_flash_arena[G4MH_FLASH_BACKED];
#endif

void g4mh_set_flash(const void *base, uint32_t size, bool writable)
{
    g_flash_ptr = base;
    g_flash_len = size;
    g_flash_rw = writable;
}

/*
 * The emu_cpu_ops_t hook: a guest image published by the runner is this
 * architecture's code flash, read-only because it is the host part's own
 * flash and a guest has no flash sequencer to write it with.
 *
 * Separate from g4mh_set_flash because that one still has to exist for
 * the host runner's writable arena, which its ELF loader writes into.
 */
static void g4mh_ops_set_image(const void *base, uint32_t size)
{
    g4mh_set_flash(base, size, false);
}

static bool g4mh_ops_add_shared_devices(emu_bus_t *bus)
{
    /*
     * Code flash and cluster RAM are one memory the whole cluster shares,
     * so every core's bus points at the same backing store -- which is
     * what makes a store from one PE visible to the next.
     */
    const void *fp = g_flash_ptr;
    uint32_t fl = g_flash_len;
    bool rw = g_flash_rw;

#if G4MH_FLASH_BACKED > 0u
    if (fp == NULL) {
        fp = g_flash_arena;
        fl = (uint32_t)sizeof(g_flash_arena);
        rw = true;
    }
#endif

    /*
     * Writable flash is a simplification, not a model: there is no flash
     * sequencer here, and a guest writing its own code is doing something
     * a real part would refuse. A platform serving the image out of its
     * own flash passes writable=false and gets the refusal for free.
     */
    if (fp != NULL && fl != 0u) {
        const bool ok =
            rw ? emu_bus_add_ram(bus, "flash", G4MH_FLASH_BASE,
                                 (void *)(uintptr_t)fp, fl)
               : emu_bus_add_rom(bus, "flash", G4MH_FLASH_BASE, fp, fl);
        if (!ok) {
            return false;
        }
    }

    /*
     * The option bytes: as shipped, for the image that is placed next to
     * fill. A guest reads them and cannot write them.
     */
    const emu_region_t option = {
        .base = G4MH_OPTION_BASE,
        .size = G4MH_OPTION_SIZE,
        .host = g_option,
        .name = "option",
        .kind = EMU_MEM_RAM,
        .perm = EMU_PERM_R,
        .widths = EMU_WANY,
    };

    g4mh_option_ship(g_option);

    return emu_bus_add(bus, &option) &&
           emu_bus_add_ram(bus, "cram", G4MH_CRAM_BASE, g_cram,
                           (uint32_t)sizeof(g_cram)) &&
           /* The clock controller, half of it in the always-on area. */
           emu_bus_add_mmio(bus, "clock", G4MH_CLK_ISO_BASE, G4MH_CLK_ISO_SIZE,
                            TIMED_OPS(g4mh_clock_iso_ops), &g_clock) &&
           emu_bus_add_mmio(bus, "clock-awo", G4MH_CLK_AWO_BASE,
                            G4MH_CLK_AWO_SIZE, TIMED_OPS(g4mh_clock_awo_ops),
                            &g_clock) &&
           emu_bus_add_mmio(bus, "intc2", G4MH_INTC2_BASE, G4MH_INTC2_SIZE,
                            SHARED_OPS(g4mh_intc2_ops), &g_intc[0]) &&
           /* OSTM0..2, at the manual's addresses in two bus groups. */
           emu_bus_add_mmio(bus, "ostm0", G4MH_OSTM_BASE(0u), G4MH_OSTM_SIZE,
                            TIMED_OPS(g4mh_ostm_ops), &g_ostm[0]) &&
           emu_bus_add_mmio(bus, "ostm1", G4MH_OSTM_BASE(1u), G4MH_OSTM_SIZE,
                            TIMED_OPS(g4mh_ostm_ops), &g_ostm[1]) &&
           emu_bus_add_mmio(bus, "ostm2", G4MH_OSTM_BASE(2u), G4MH_OSTM_SIZE,
                            TIMED_OPS(g4mh_ostm_ops), &g_ostm[2]) &&
           /* WDTB0..2: one per PE, shared regions like the timers. */
           emu_bus_add_mmio(bus, "wdtb0", G4MH_WDTB_BASE(0u), G4MH_WDTB_SIZE,
                            TIMED_OPS(g4mh_wdtb_ops), &g_wdtb[0]) &&
           emu_bus_add_mmio(bus, "wdtb1", G4MH_WDTB_BASE(1u), G4MH_WDTB_SIZE,
                            TIMED_OPS(g4mh_wdtb_ops), &g_wdtb[1]) &&
           emu_bus_add_mmio(bus, "wdtb2", G4MH_WDTB_BASE(2u), G4MH_WDTB_SIZE,
                            TIMED_OPS(g4mh_wdtb_ops), &g_wdtb[2]) &&
           /* What the watchdogs report to, and what it does of it. */
           emu_bus_add_mmio(bus, "ecm", G4MH_ECM_BASE, G4MH_ECM_SIZE,
                            TIMED_OPS(g4mh_ecm_ops), &g_ecm) &&
           /* The ports, and the debug interface's. */
           emu_bus_add_mmio(bus, "port", G4MH_PORT_BASE, G4MH_PORT_SIZE,
                            SHARED_OPS(g4mh_port_ops), &g_port) &&
           emu_bus_add_mmio(bus, "jport", G4MH_JPORT_BASE, G4MH_JPORT_SIZE,
                            SHARED_OPS(g4mh_jport_ops), &g_port) &&
           /*
            * INTIF, for TPTMSEL. One register for the whole system, so
            * it binds to the global INTC instance like INTC2 does.
            */
           emu_bus_add_mmio(bus, "intif", G4MH_INTIF_BASE, G4MH_INTIF_SIZE,
                            SHARED_OPS(g4mh_intif_ops), &g_intc[0]) &&
           /* FENC, one for the system, and each PE's FEINC. */
           emu_bus_add_mmio(bus, "fenc", G4MH_FENC_BASE, G4MH_FENC_SIZE,
                            SHARED_OPS(g4mh_fenc_ops), &g_intc[0]) &&
           /*
            * BOOTCTRL: which PEs are running. Shared rather than per
            * core, because it is one register describing the whole
            * system and PE0 writes it to start the others.
            */
           emu_bus_add_mmio(bus, "bootctrl", G4MH_BOOTCTRL_BASE,
                            G4MH_BOOTCTRL_SIZE, SHARED_OPS(g4mh_boot_ops),
                            &g_boot) &&
           /* KCRC0..3: shared, stateful between writes, raise nothing. */
           emu_bus_add_mmio(bus, "kcrc0", G4MH_KCRC_BASE(0u), G4MH_KCRC_SIZE,
                            SHARED_OPS(g4mh_kcrc_ops), &g_kcrc[0]) &&
           emu_bus_add_mmio(bus, "kcrc1", G4MH_KCRC_BASE(1u), G4MH_KCRC_SIZE,
                            SHARED_OPS(g4mh_kcrc_ops), &g_kcrc[1]) &&
           emu_bus_add_mmio(bus, "kcrc2", G4MH_KCRC_BASE(2u), G4MH_KCRC_SIZE,
                            SHARED_OPS(g4mh_kcrc_ops), &g_kcrc[2]) &&
           emu_bus_add_mmio(bus, "kcrc3", G4MH_KCRC_BASE(3u), G4MH_KCRC_SIZE,
                            SHARED_OPS(g4mh_kcrc_ops), &g_kcrc[3]);
}

/*
 * INTC1, twice, and this is the whole reason each core has its own bus:
 *
 *   the SELF alias at 0xFFFC_0000 resolves to *this* core's INTC1, so the
 *   same guest address means different memory on each core;
 *   the absolute window at 0xFFFC_4000 + 0x4000 * n resolves to PE n's,
 *   whichever core is looking.
 *
 * With one shared bus the first of those could not be expressed without an
 * indirection on every access or mutable global state. With a bus per core
 * it is two ordinary regions pointing at different objects, and the access
 * path never learns that multicore exists.
 */
static bool g4mh_ops_add_core_devices(emu_cpu_t *cpu, emu_bus_t *bus,
                                      unsigned index)
{
    (void)cpu;

    if (!emu_bus_add_mmio(bus, "intc1-self", G4MH_INTC1_SELF_BASE,
                          G4MH_INTC1_SIZE, SHARED_OPS(g4mh_intc1_ops),
                          &g_intc[index])) {
        return false;
    }

    /*
     * Local RAM, mapped twice for the same reason INTC1 is: once at the
     * SELF alias, which on this core means *this* core's RAM, and once at
     * every PE's absolute address, which means the same memory whichever
     * core is looking. One image linked against the SELF window therefore
     * runs on any PE and gets its own copy of everything.
     *
     * The absolute windows descend from PE0, so PE n is at
     * PE0_BASE - n * STRIDE -- see the note in g4mh_memmap.h.
     */
    if (!emu_bus_add_ram(bus, "lram-self", G4MH_LRAM_SELF_BASE, g_lram[index],
                         (uint32_t)sizeof(g_lram[0]))) {
        return false;
    }
    for (unsigned pe = 0; pe < G4MH_PE_COUNT; pe++) {
        static const char *const lnm[3] = {"lram-pe0", "lram-pe1", "lram-pe2"};
        if (!emu_bus_add_ram(bus, lnm[pe], G4MH_LRAM_PE_BASE(pe), g_lram[pe],
                             (uint32_t)sizeof(g_lram[0]))) {
            return false;
        }
    }
    for (unsigned pe = 0; pe < G4MH_PE_COUNT; pe++) {
        static const char *const nm[3] = {"intc1-pe0", "intc1-pe1",
                                          "intc1-pe2"};
        g4mh_intc1_port_t *const port = &g_intc1_port[index][pe];

        /* Another PE's, but in this one's mode: see g4mh_intc.h. */
        *port = (g4mh_intc1_port_t){&g_intc[pe], &g_cpu[index]};
        if (!emu_bus_add_mmio(
                bus, nm[pe], G4MH_INTC1_PE0_BASE + pe * G4MH_INTC1_PE_STRIDE,
                G4MH_INTC1_SIZE, SHARED_OPS(g4mh_intc1_port_ops), port)) {
            return false;
        }
    }

    /*
     * BARR, IPIR and TPTM. One region each, per core -- not because the
     * state is per core (it is not; all three are shared) but because
     * each has a *self* region whose meaning is "the PE doing the
     * access". The port carries that PE, so the device never has to ask
     * who is calling and the access path stays a plain region lookup.
     *
     * This is the third use of that arrangement, after INTC1-self and
     * LRAM-self, and it is the whole reason a bus per core pays for
     * itself.
     */
    g_barr_port[index].state = &g_barr;
    g_barr_port[index].pe = index;
    g_ipir_port[index].state = &g_ipir;
    g_ipir_port[index].pe = index;
    g_tptm_port[index].state = &g_tptm;
    g_tptm_port[index].pe = index;

    return emu_bus_add_mmio(bus, "barr", G4MH_BARR_BASE, G4MH_BARR_SIZE,
                            SHARED_OPS(g4mh_barrier_ops),
                            &g_barr_port[index]) &&
           emu_bus_add_mmio(bus, "ipir", G4MH_IPIR_BASE, G4MH_IPIR_SIZE,
                            SHARED_OPS(g4mh_ipir_ops), &g_ipir_port[index]) &&
           emu_bus_add_mmio(bus, "tptm", G4MH_TPTM_BASE, G4MH_TPTM_SIZE,
                            TIMED_OPS(g4mh_tptm_ops), &g_tptm_port[index]) &&
           /*
            * No port wrapper, unlike its three neighbours: those answer
            * differently depending on which PE is asking, and a system
            * timebase that did would not be one. Every core sees the
            * same counter, which is the entire purpose.
            */
           emu_bus_add_mmio(bus, "ltsc", G4MH_LTSC_BASE, G4MH_LTSC_SIZE,
                            TIMED_OPS(g4mh_ltsc_ops), &g_ltsc);
}

static void g4mh_ops_set_irq(emu_cpu_t *cpu, uint32_t source, bool level)
{
    (void)cpu;
    /*
     * Lowering is a no-op: a channel's request bit is cleared by the guest
     * writing it, or by the core acknowledging the interrupt. A host
     * handler that raises and then clears is describing an edge.
     */
    if (level) {
        g4mh_intc_raise(&g_intc[0], source);
    }
}

/* The NMI pin: FENC's NMIF set and every PE asked (6.2.2). */
static void g4mh_ops_set_nmi(emu_cpu_t *cpu)
{
    (void)cpu;
    g4mh_intc_raise_nmi(&g_intc[0]);
}

static struct emu_pins *g4mh_ops_pins(void)
{
    return &g_port.pins;
}

static void g4mh_ops_set_unmask_hook(emu_cpu_t *cpu, emu_unmask_fn fn,
                                     void *ctx)
{
    (void)cpu;
    g4mh_intc_set_unmask(&g_intc[0], fn, ctx);
}

/*
 * The platform's time, and with it every device by what its own clock has
 * counted since the reset.
 *
 * **Both hooks of the contract come here.** A platform calls one of them,
 * and a device wired to the other alone never moves: the LTSC was, and
 * DOOM waited for it through two billion instructions; the TPTM was after
 * it, on every platform there is, with its tests calling the other.
 *
 * The ECM's clock goes first, for an error that another raises at this
 * time to be stamped with it.
 */
static void devices_to(uint64_t now)
{
    g4mh_clock_set_time(&g_clock, now);

    const uint64_t hsb = g4mh_clock_counts(&g_clock, G4MH_CLK_HSB);
    const uint64_t wdtb = g4mh_clock_counts(&g_clock, G4MH_CLK_WDTB);

    g4mh_ecm_set_time(&g_ecm, g4mh_clock_counts(&g_clock, G4MH_CLK_ECMCNT));
    for (unsigned i = 0u; i < G4MH_OSTM_COUNT; i++) {
        g4mh_ostm_set_time(&g_ostm[i], hsb);
    }
    for (unsigned i = 0u; i < G4MH_WDTB_COUNT; i++) {
        g4mh_wdtb_set_time(&g_wdtb[i], wdtb);
    }
    g4mh_tptm_set_time(&g_tptm, g4mh_clock_counts(&g_clock, G4MH_CLK_CPU));
    g4mh_ltsc_set_time(&g_ltsc, hsb);
    /* ERROROUT_C can be OSTM0's wave, which nothing says has turned. */
    g4mh_port_ecm(&g_port);
    g_counting = something_counts();
}

static void say_time(uint64_t now)
{
    emu_lock(&g4mh_sys_lock);
    if (now > g_told) {
        g_told = now;
        if (g_counting) {
            devices_to(now);
        }
    }
    emu_unlock(&g4mh_sys_lock);
}

static void g4mh_ops_advance_time(emu_cpu_t *cpu, uint32_t ticks)
{
    (void)cpu;
    say_time(g_told + ticks);
}

static void g4mh_ops_set_time(emu_cpu_t *cpu, uint64_t now)
{
    (void)cpu;
    say_time(now);
}

/* ------------------------------------------------------------------ */
/* Platform services                                                   */
/* ------------------------------------------------------------------ */

static void g4mh_ops_set_syscall(emu_cpu_t *cpu, emu_syscall_fn fn, void *user)
{
    g4mh_cpu_t *c = cpu_of(cpu);
    c->syscall = fn;
    c->syscall_user = user;
}

static void g4mh_ops_set_trace(emu_cpu_t *cpu, emu_trace_fn fn, void *user)
{
#if EMU_ENABLE_TRACE
    g4mh_cpu_t *c = cpu_of(cpu);
    c->trace = fn;
    c->trace_user = user;
#else
    (void)cpu;
    (void)fn;
    (void)user;
#endif
}

static void g4mh_ops_set_cache(emu_cpu_t *cpu, const emu_cache_ops_t *ops)
{
    cpu_of(cpu)->cache = ops;
}

static void g4mh_ops_halt(emu_cpu_t *cpu)
{
    cpu_of(cpu)->state = EMU_STATE_HALTED;
}

/* ------------------------------------------------------------------ */
/* Introspection                                                       */
/* ------------------------------------------------------------------ */

static void g4mh_ops_status(const emu_cpu_t *cpu, emu_cpu_status_t *out)
{
    const g4mh_cpu_t *c = cpu_of(cpu);

    out->backend = g4mh_backend->name;
    out->pc = c->pc;
    out->retired = c->retired;
    /* Atomic: BOOTCTRL, on another core's thread, is what moves a held
     * core to running (g4mh_boot.c). */
    out->state = (emu_state_t)__atomic_load_n(&c->state, __ATOMIC_ACQUIRE);
#if EMU_ENABLE_STATS
    out->traps = c->exc_count;
#else
    out->traps = 0u;
#endif
    /*
     * Parked in HALT with every channel masked means nothing can ever wake
     * this core. PSW.ID is not part of the test: HALT resumes on a pending
     * request whether or not interrupts are enabled, but a channel that is
     * masked at the controller can never become one.
     *
     * Asked of a parked core alone, for which alone it is read: it looks at
     * every channel there is, and at each slice of a core that runs it was
     * 11% of CoreMark under the JIT on a host.
     */
    out->wakeable = out->state != EMU_STATE_WFI ||
                    g4mh_intc_wakeable(&g_intc[c->coreid], c->coreid);
    out->reset_by = c->reset_by;
}

static uint32_t g4mh_ops_reg_read(const emu_cpu_t *cpu, unsigned r)
{
    return (r < 32u) ? cpu_of(cpu)->r[r] : 0u;
}

static void g4mh_ops_reg_write(emu_cpu_t *cpu, unsigned r, uint32_t v)
{
    if (r < 32u) {
        g4mh_cpu_t *c = cpu_of(cpu);
        c->r[r] = v;
        c->r[0] = 0u; /* r0 stays hardwired */
    }
}

/* ------------------------------------------------------------------ */
/* State dump                                                          */
/* ------------------------------------------------------------------ */

static const char *cause_name(uint32_t cause)
{
    cause = G4MH_EXC_CODE(cause); /* MIP and MDP carry detail above */
    if (cause >= G4MH_EXC_EIINT_BASE && cause < G4MH_EXC_SYSCALL) {
        return "external interrupt";
    }
    if (cause >= G4MH_EXC_TRAP0 && cause < G4MH_EXC_TRAP0 + 0x10u) {
        return "trap 0-15";
    }
    if (cause >= G4MH_EXC_TRAP1 && cause < G4MH_EXC_TRAP1 + 0x10u) {
        return "trap 16-31";
    }
    if (cause > G4MH_EXC_FETRAP && cause < G4MH_EXC_FETRAP + 0x10u) {
        return "fetrap";
    }
    if (cause == G4MH_EXC_FENMI) {
        return "FENMI, the non-maskable interrupt";
    }
    if (cause == G4MH_EXC_SYSERR_FETCH) {
        return "system error, fetching where there is nothing";
    }
    if (cause == G4MH_EXC_SYSERR_BANK) {
        return "system error, saving to a register bank";
    }
    if (cause == G4MH_EXC_SYSERR_RESBANK) {
        return "system error, RESBANK with no bank in use";
    }
    if (G4MH_EXC_IS_SYSERR(cause)) {
        return "system error";
    }
    if (G4MH_EXC_IS_HVTRAP(cause)) {
        return "hypervisor call";
    }
    if (G4MH_EXC_IS_BG(cause)) {
        return "another guest's interrupt";
    }
    switch (cause) {
    case G4MH_EXC_MIP:
        return "instruction-fetch protection";
    case G4MH_EXC_MIP | G4MH_EXC_BY_HOST:
        return "instruction-fetch protection, the host's";
    case G4MH_EXC_MDP:
        return "data protection";
    case G4MH_EXC_MDP | G4MH_EXC_BY_HOST:
        return "data protection, the host's";
    case G4MH_EXC_MDP_TABLE:
        return "data protection, interrupt table";
    case G4MH_EXC_MDP_TABLE | G4MH_EXC_BY_HOST:
        return "data protection, interrupt table, the host's";
    case G4MH_EXC_RIE:
        return "reserved instruction";
    case G4MH_EXC_MAE:
        return "misaligned access";
    case G4MH_EXC_FPP:
        return "floating-point operation";
    case G4MH_EXC_FXE:
        return "extended floating-point operation";
    case G4MH_EXC_UCPOP:
    case G4MH_EXC_UCPOP + 1u:
    case G4MH_EXC_UCPOP + 2u:
        return "coprocessor unusable";
    case G4MH_EXC_PIE:
        return "privileged instruction";
    default:
        return "none or unknown";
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

static void g4mh_ops_dump(const emu_cpu_t *cpu, emu_print_fn out, void *ctx)
{
    const g4mh_cpu_t *c = cpu_of(cpu);
    char hb[9];
    char db[21];

    /*
     * Both save-register pairs are printed, because which one holds the
     * live return state depends on PSW.NP and reading the wrong one is the
     * classic way to misdiagnose an RH850 fault.
     */
    out(ctx, "\n  pc      ");
    out(ctx, hex32(hb, c->pc));
    out(ctx, "\n  psw     ");
    out(ctx, hex32(hb, c->psw));
    if (c->vm != G4MH_VM_OFF) { /* else nothing is virtualized */
        out(ctx, c->vm == G4MH_VM_HOST ? "   host   pswh " : "   guest  pswh ");
        out(ctx, hex32(hb, c->sr[0][G4MH_SR_PSWH]));
    }
    out(ctx, "\n  eiic    ");
    out(ctx, hex32(hb, c->sr[0][G4MH_SR_EIIC]));
    out(ctx, "  (");
    out(ctx, cause_name(c->sr[0][G4MH_SR_EIIC]));
    out(ctx, ")\n  eipc    ");
    out(ctx, hex32(hb, c->sr[0][G4MH_SR_EIPC]));
    out(ctx, "   eipsw ");
    out(ctx, hex32(hb, c->sr[0][G4MH_SR_EIPSW]));
    out(ctx, "\n  feic    ");
    out(ctx, hex32(hb, c->sr[0][G4MH_SR_FEIC]));
    out(ctx, "  (");
    out(ctx, cause_name(c->sr[0][G4MH_SR_FEIC]));
    out(ctx, ")\n  fepc    ");
    out(ctx, hex32(hb, c->sr[0][G4MH_SR_FEPC]));
    out(ctx, "   fepsw ");
    out(ctx, hex32(hb, c->sr[0][G4MH_SR_FEPSW]));
    out(ctx, "\n  rbase   ");
    out(ctx, hex32(hb, c->sr[1][G4MH_SR_RBASE]));
    out(ctx, "   mea   ");
    out(ctx, hex32(hb, c->sr[2][G4MH_SR_MEA]));
    out(ctx, "\n");

    for (unsigned i = 0; i < 32u; i++) {
        const char *n = g4mh_reg_name(i);
        out(ctx, "  ");
        out(ctx, n);
        for (size_t k = strlen(n); k < 4u; k++) {
            out(ctx, " ");
        }
        out(ctx, " ");
        out(ctx, hex32(hb, c->r[i]));
        if (i % 4u == 3u) {
            out(ctx, "\n");
        }
    }

    out(ctx, "  retired ");
    out(ctx, dec64(db, c->retired));
#if EMU_ENABLE_STATS
    out(ctx, "  exceptions ");
    out(ctx, dec64(db, c->exc_count));
#endif
    if (c->access_errors != 0u) { /* no exception: only the ECM is told */
        out(ctx, "\n  data access errors ");
        out(ctx, dec64(db, c->access_errors));
        out(ctx, ", the last at ");
        out(ctx, hex32(hb, c->access_error_at));
    }
    out(ctx, "\n");
}

/* ------------------------------------------------------------------ */
/* The table                                                           */
/* ------------------------------------------------------------------ */

const emu_cpu_ops_t g4mh_frontend = {
    .name = "g4mh",
    .desc = "Renesas RH850 G4MH",
    .elf_machine = EMU_EM_V850,
    .elf_machine_alt = EMU_EM_V800,

    .instance = g4mh_instance,
    .init = g4mh_ops_init,
    .reset = g4mh_ops_reset,
    .boot = g4mh_ops_boot,

    .run = g4mh_ops_run,
    .invalidate = g4mh_ops_invalidate,
    .step = g4mh_ops_step,

    .ncores = G4MH_PE_COUNT,
    .add_shared_devices = g4mh_ops_add_shared_devices,
    .set_image = g4mh_ops_set_image,
    .gdb_target = g4mh_gdb_target,
    .select_backend = g4mh_select_backend,
    .add_core_devices = g4mh_ops_add_core_devices,
    .set_irq = g4mh_ops_set_irq,
    .set_nmi = g4mh_ops_set_nmi,
    .pins = g4mh_ops_pins,
    .set_unmask_hook = g4mh_ops_set_unmask_hook,
    .advance_time = g4mh_ops_advance_time,
    .set_time = g4mh_ops_set_time,

    .set_syscall = g4mh_ops_set_syscall,
    .set_trace = g4mh_ops_set_trace,
    .set_cache = g4mh_ops_set_cache,
    .halt = g4mh_ops_halt,

    .status = g4mh_ops_status,
    .nregs = 32u,
    .reg_name = g4mh_reg_name,
    .reg_read = g4mh_ops_reg_read,
    .reg_write = g4mh_ops_reg_write,
    .dump = g4mh_ops_dump,
#if G4MH_ENABLE_DISASM
    .disasm = g4mh_disasm,
#else
    .disasm = NULL,
#endif
};
