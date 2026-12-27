/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_armv7m_jit.c - the ARMv7-M interpreter against the x86-64 JIT.
 *
 * The input is a configuration word and a program. Its first four bytes
 * (little-endian) choose the state the core starts in -- privilege,
 * stack, the CCR traps, the FPU's modes, Handler mode, the masks --
 * because nothing in this machine lets a program change CCR or CPACR,
 * and a block baked under one value of them is exactly what to check.
 * The rest is Thumb code, copied to the start of a read-only region
 * that is otherwise BKPT, and both backends run it from there on cores
 * and buses built identically.
 *
 * The interpreter is the reference: it is what tests/armv7m-diff holds
 * to a Cortex-M7, case by case.
 *
 * How every run ends at the same instruction on both sides:
 *
 *   - BKPT stops the core; it is the emulator's "this guest is done".
 *   - VTOR points at a table in ROM whose every vector -- reset,
 *     faults, SVCall, every interrupt -- is a BKPT. So any exception
 *     is taken, stacks its frame into RAM, and stops at the handler's
 *     first instruction. A fault nothing can take is a lockup, which
 *     stops the core too.
 *   - lr starts at that BKPT as well, so `bx lr` ends a program that
 *     reads like a function.
 *   - Code is ROM and data RAM is not executable, for the reasons the
 *     RV32 target gives: a jump into data must fault rather than run
 *     what the program wrote. **Unless the configuration says
 *     CFG_SMC**: then the program is in RAM that is writable and
 *     executable, a copy on each side, r0-r5 point into it, and it is
 *     compared as memory. ARMv7-M has no instruction that announces
 *     self-modifying code, and the frontend detects a store into a page
 *     translated code came from (`smc_*`); the architecture would let a
 *     store's next instructions run stale until an ISB, but the
 *     interpreter never does, and the JIT is held to it.
 *   - The System Control Space is mapped, through fz_dev_t, so a
 *     program can enable, prioritise and pend interrupts, move VTOR,
 *     set CCR and the MPU. Three kinds of write are allowed to come out
 *     differently on the two backends, and set the run aside
 *     (fuzz_harness.h): one after which an exception preempts at once,
 *     which the interpreter takes at the next instruction and the JIT
 *     at a block boundary; SYSRESETREQ, which is asynchronous too; and
 *     one that moves the JIT's generation -- CCR's trap bits, the MPU --
 *     whose effect the architecture defers to an ISB. SysTick cannot be
 *     enabled: the JIT ticks it once a block, by design. An exception
 *     made to preempt by an *instruction* -- CPSIE, MSR, an exception
 *     return -- is compared, since the translator declines those and
 *     the interpreter takes it at the same boundary on both sides.
 *
 * fuzz_armv8m_jit.c is this file for an ARMv8-M core (FUZZ_ARMV8M),
 * whose interpreter is held to a Cortex-M33: with a limit under either
 * stack, too, a frame and a half below where it starts.
 *
 * fuzz_armv8m_tz_jit.c is that with the Security Extension (FUZZ_ARMV8M_TZ):
 * a machine in two halves (tz_build()). The program starts in the state the
 * configuration says, and from its CFG_SPLITth 32 bytes on belongs to the
 * other, the Secure side's 32 at the border a gate; RAM is Secure up to
 * somewhere among what r0 to r7 point at; each state has its stacks and its
 * vectors; and the Non-secure one can have been called, lr FNC_RETURN and
 * the frame where BLXNS leaves it.
 *
 * fuzz_armv81m_jit.c is it again for a Cortex-M55 (FUZZ_ARMV81M, whose
 * interpreter is held to an STM32N6's), with a loop's tail predication, a
 * VPT block and a small lr in the configuration. Random words are hardly
 * ever vector instructions, so with CFG_ROWS the program is a list of
 * five-byte records -- a row of the decoder's table, and the bits it
 * leaves free -- with the loops and the moves to VPR and FPSCR after the
 * table's rows, and any word at all after those (expand()).
 *
 * fuzz_armv81m_tz_jit.c is both, and has two configuration words: the first
 * is fuzz_armv8m_tz_jit.c's, the second what only fuzz_armv81m_jit.c's has.
 *
 * fuzz_armv6m_jit.c is it for a Cortex-M0+ (FUZZ_ARMV6M), which has none of
 * what most of the word sets: no trap to turn on or off in CCR, no FPU, no
 * FAULTMASK, BASEPRI or SHCSR. An unaligned access always faults there, and
 * every fault is HardFault.
 *
 * Built only with -DEMU_FUZZ=ON; see scripts/fuzz.sh, docs/fuzzing.md
 * and fuzz_harness.h.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "armv7m/armv7m_backend.h"
#include "armv7m/armv7m_cpu.h"
#include "armv7m/armv7m_decode.h"
#include "armv7m/armv7m_disasm.h"
#include "emu/emu_bus.h"

#include "fuzz_harness.h"

#ifndef FUZZ_ARMV6M
#define FUZZ_ARMV6M 0
#endif
#ifndef FUZZ_ARMV8M
#define FUZZ_ARMV8M 0
#endif
#ifndef FUZZ_ARMV81M
#define FUZZ_ARMV81M 0
#endif
#ifndef FUZZ_ARMV8M_TZ
#define FUZZ_ARMV8M_TZ 0
#endif
#if FUZZ_ARMV8M_TZ
#include "../../src/frontend/armv7m/armv8m_tz.h"
#endif
#if FUZZ_ARMV81M
#include "../../src/frontend/armv7m/armv81m.h"
#endif
#if FUZZ_ARMV6M
#include "../../src/frontend/armv7m/armv6m.h"
#endif

/*
 * The M7's map, as an ARMv7-M guest has it (armv7m/armv7m_memmap.h): code
 * at the flash, where the JIT's image window looks, and RAM from the
 * DTCM's address. It was the shared map's 0x2000_0000 and 0x8000_0000
 * until ARMv7-M guests were given the part's.
 */
#define CODE_BASE 0x08000000u
#define CODE_SIZE 0x1000u /* the program, then BKPTs */
#define VEC_BASE 0x08010000u
#define VEC_STUB 0x400u /* offset of the BKPT every vector names */
#define VEC_NS (FUZZ_ARMV8M_TZ ? 0x800u : 0u) /* the other state's, after it */
#define VEC_SIZE (0x800u + VEC_NS)
#define RAM_BASE 0x20000000u
#define RAM_SIZE 0x4000u
#define REG_BASE (RAM_BASE + 0x2000u) /* r0-r12 start pointing here */
#define MSP_INIT (RAM_BASE + 0x1000u)
#define PSP_INIT (RAM_BASE + 0x1800u)

#define NS_RAM_BASE REG_BASE /* and CFG_EDGE: up to 1 KB from the end */
#define NS_RAM_SIZE 0x1C00u
#define MSP_NS_INIT (RAM_BASE + 0x3000u)
#define PSP_NS_INIT (RAM_BASE + 0x3800u)

#define BKPT 0xBE00u

/* The configuration word: the input's first four bytes. */
#define CFG_NPRIV (1u << 0) /* Thread mode unprivileged          */
#define CFG_SPSEL (1u << 1) /* Thread mode on the process stack  */
#define CFG_UNALIGN (1u << 2) /* CCR.UNALIGN_TRP                   */
#define CFG_DIV0 (1u << 3) /* CCR.DIV_0_TRP                     */
#define CFG_NOFPU (1u << 4) /* CPACR denies CP10/11              */
#define CFG_RMODE_SHIFT 5 /* FPSCR.RMode, two bits             */
#define CFG_FZ (1u << 7) /* FPSCR.FZ                          */
#define CFG_DN (1u << 8) /* FPSCR.DN                          */
#define CFG_HANDLER (1u << 9) /* in SVCall's handler, with it active */
#define CFG_PRIMASK (1u << 10) /* PRIMASK set                       */
#define CFG_FAULTMASK (1u << 11)
#define CFG_BASEPRI (1u << 12) /* BASEPRI 0x40                      */
#define CFG_FAULTS                                                             \
    (1u << 13) /* SHCSR: MemManage, BusFault and
                                  UsageFault enabled, not escalated */
#define CFG_SMC (1u << 14) /* the program in RAM, written as it runs */

/* FUZZ_ARMV8M: a limit under the stack, with room for a whole frame. */
#define CFG_MSPLIM (1u << 15)
#define CFG_PSPLIM (1u << 16)
#define LIMIT_BELOW 0xA0u

/* FUZZ_ARMV81M: how the program is written, and where a loop and a VPT
 * block had got to. In a word of its own beside FUZZ_ARMV8M_TZ. */
#define CFG_WORDS ((FUZZ_ARMV81M && FUZZ_ARMV8M_TZ) ? 2u : 1u)
#define g_cfg81 g_cfgs[CFG_WORDS - 1u]
#define CFG_ROWS (1u << 17)
#define CFG_LTPSIZE(c) ((((c) >> 18) & 7u) ^ 4u) /* 0 is 4, no predication */
#define CFG_LR (1u << 21) /* lr a number of lanes, in the next four */
#define CFG_LR_LANES(c) (((c) >> 22) & 15u)
#define CFG_VPT (1u << 26)
#define CFG_VPR(c) ((c) >> 27)

/* FUZZ_ARMV8M_TZ: whose the program is, and what the two halves have. */
#define CFG_NS (1u << 17) /* it starts in the Non-secure state */
#define CFG_CALLED (1u << 18) /* and that from a BLXNS */
#define CFG_SPLIT(c) ((((c) >> 19) & 15u) * 32u) /* 0: all of it one state's */
#define CFG_EDGE(c) ((((c) >> 23) & 7u) * 32u)
#define CFG_GATE (1u << 26) /* the Secure 32 bytes at the split are NSC */
#define CFG_NSACR (1u << 27) /* no FPU for the Non-secure state */
#define CFG_TS (1u << 28) /* FPCCR.TS: all of it is Secure */
#define CFG_BFHFNMINS (1u << 29)
#define CFG_PRIS (1u << 30)
#define CFG_OTHER (1u << 31) /* the other state unprivileged, on its PSP,
                                limits under its stacks, faults enabled */

#define CCR_UNALIGN_TRP (1u << 3)
#define CCR_DIV_0_TRP (1u << 4)
#define SHCSR_FAULT_ENABLES 0x00070000u
#define CPACR_CP10_CP11 0x00F00000u

typedef struct side {
    fz_side_t run;
    armv7m_cpu_t cpu;
    fz_dev_t scs_dev;
#if FUZZ_ARMV8M_TZ
    fz_dev_t scs_ns_dev;
#endif
    uint32_t scs_gen; /* jit_gen before the write in progress */
    emu_bus_t bus;
    uint8_t ram[RAM_SIZE];
    uint8_t code[CODE_SIZE]; /* CFG_SMC: this side's copy of the program */
} side_t;

static uint8_t g_code[CODE_SIZE];
static size_t g_len;
static uint32_t g_cfgs[2];
#define g_cfg g_cfgs[0]
static uint8_t g_vec[VEC_SIZE];
static uint8_t g_ram_init[RAM_SIZE];

static side_t g_interp = {
    .run = {.name = "interp", .backend = &armv7m_backend_interp}};
static side_t g_jit = {.run = {.name = "jit", .backend = &armv7m_backend_jit}};

static void dump_program(void);

/*
 * Translated code keeps N, Z, C and V in four words of their own and
 * xPSR's copy stale; the frontend's run op packs them on the way out,
 * and this does what it does, so the comparison reads one xPSR.
 */
static void after_run(emu_cpu_t *cpu)
{
    armv7m_flags_pack((armv7m_cpu_t *)(void *)cpu);
}

static const fz_target_t g_target = {
    .name = CFG_WORDS == 2u  ? "fuzz-armv81m-tz-jit"
            : FUZZ_ARMV81M   ? "fuzz-armv81m-jit"
            : FUZZ_ARMV8M_TZ ? "fuzz-armv8m-tz-jit"
            : FUZZ_ARMV8M    ? "fuzz-armv8m-jit"
            : FUZZ_ARMV6M    ? "fuzz-armv6m-jit"
                             : "fuzz-armv7m-jit",
    .active = &armv7m_backend,
    .budget = 20000u,
    .slice = 1024u,
    .after_run = after_run,
    .dump = dump_program,
};

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, (uint16_t)v);
    put16(p + 2, (uint16_t)(v >> 16));
}

static void once(void)
{
    static bool done;

    if (done) {
        return;
    }
    done = true;
    for (uint32_t at = 0u; at < VEC_SIZE; at += 0x800u) {
        put32(&g_vec[at], (at != 0u) ? MSP_NS_INIT : MSP_INIT);
        for (uint32_t i = 1; i < ARMV7M_NEXC; i++) {
            put32(&g_vec[at + i * 4u], (VEC_BASE + at + VEC_STUB) | 1u);
        }
        for (uint32_t i = VEC_STUB; i < 0x800u; i += 2u) {
            put16(&g_vec[at + i], BKPT);
        }
    }
    fz_fill(g_ram_init, RAM_SIZE, 0x9E3779B9u);
    g_interp.run.cpu = (emu_cpu_t *)(void *)&g_interp.cpu;
    g_jit.run.cpu = (emu_cpu_t *)(void *)&g_jit.cpu;
    fz_start(&g_target, &armv7m_backend_jit, g_jit.run.cpu);
}

#define SYST_CSR 0x010u /* SysTick's control word, in the SCS */
#define SCS_SIDE(d) ((side_t *)(void *)(d)->side) /* `run` is its first */

/* SysTick's ENABLE never reaches the device; see the header. */
static void scs_filter(fz_dev_t *d, uint32_t off, uint32_t size, uint32_t *val)
{
    if (off <= SYST_CSR && SYST_CSR < off + size) {
        *val &= ~(1u << (8u * (SYST_CSR - off)));
    }
    SCS_SIDE(d)->scs_gen = SCS_SIDE(d)->cpu.jit_gen;
}

static unsigned scs_after_write(fz_dev_t *d, uint32_t off, uint32_t size)
{
    side_t *const sd = SCS_SIDE(d);
    const armv7m_cpu_t *const c = &sd->cpu;
    bool preempts = false;
    unsigned why = 0u;

    (void)off;
    (void)size;
    (void)armv7m_pending_exc(c, &preempts);
    if (preempts || c->state == EMU_STATE_HALTED) {
        why |= FZ_ASIDE_ASYNC; /* taken, or reset, at a block boundary */
    }
    if (c->jit_gen != sd->scs_gen) {
        why |= FZ_ASIDE_UNSYNC; /* in force from the next ISB */
    }
    return why;
}

#if FUZZ_ARMV8M_TZ
static void sau(armv7m_cpu_t *c, uint32_t r, uint32_t base, uint32_t size,
                bool nsc)
{
    if (size != 0u) {
        c->sau_rbar[r] = base;
        c->sau_rlar[r] = ((base + size - 1u) & ~0x1Fu) | (nsc ? 3u : 1u);
    }
}

/*
 * The core's other half: what build() set is the state's the program starts
 * in, and this is the other state's, and whose memory is whose.
 */
static void tz_build(side_t *sd)
{
    armv7m_cpu_t *const c = &sd->cpu;
    const bool ns = (g_cfg & CFG_NS) != 0u;
    const bool other = (g_cfg & CFG_OTHER) != 0u;
    const uint32_t split = CFG_SPLIT(g_cfg);
    const uint32_t gate = (g_cfg & CFG_GATE) && split != 0u ? 32u : 0u;

    c->secure = !ns;
    c->sau_ctrl = 1u;
    if (ns) { /* up to the split, and a gate after it */
        sau(c, 0u, CODE_BASE, (split != 0u) ? split : CODE_SIZE, false);
        sau(c, 1u, CODE_BASE + split, gate, true);
    } else if (split != 0u) { /* after it, and a gate before it */
        sau(c, 0u, CODE_BASE + split, CODE_SIZE - split, false);
        sau(c, 1u, CODE_BASE + split - gate, gate, true);
    }
    sau(c, 2u, NS_RAM_BASE + CFG_EDGE(g_cfg), NS_RAM_SIZE - CFG_EDGE(g_cfg),
        false);
    sau(c, 3u, VEC_BASE + VEC_NS, 0x800u, false);
    tz_windows_drop(c);

    c->nsacr = (g_cfg & CFG_NSACR) ? 0u : 0xC00u;
    c->tz_fpccr |= (g_cfg & CFG_TS) ? FPCCR_TS : 0u;
    c->tz_aircr = ((g_cfg & CFG_BFHFNMINS) ? AIRCR_BFHFNMINS : 0u) |
                  ((g_cfg & CFG_PRIS) ? AIRCR_PRIS : 0u);
    c->itns[0] = 0xAAAAAAAAu;
    c->tz_shcsr = (g_cfg & CFG_FAULTS) ? SHCSR_SECUREFAULTENA | (1u << 17) : 0u;
    c->shcsr &= ~(1u << 17); /* BusFault's is not banked */

    c->vtor = VEC_BASE + (ns ? VEC_NS : 0u);
    c->o.vtor = VEC_BASE + (ns ? 0u : VEC_NS);
    c->msp = ns ? MSP_NS_INIT : MSP_INIT;
    c->psp = ns ? PSP_NS_INIT : PSP_INIT;
    c->o.msp = ns ? MSP_INIT : MSP_NS_INIT;
    c->o.psp = ns ? PSP_INIT : PSP_NS_INIT;
    c->msplim = (g_cfg & CFG_MSPLIM) ? c->msp - LIMIT_BELOW : 0u;
    c->psplim = (g_cfg & CFG_PSPLIM) ? c->psp - LIMIT_BELOW : 0u;
    c->o.cpacr = CPACR_CP10_CP11;
    if (other) {
        c->o.control = ARMV7M_CONTROL_NPRIV | ARMV7M_CONTROL_SPSEL;
        c->o.msplim = c->o.msp - LIMIT_BELOW;
        c->o.psplim = c->o.psp - LIMIT_BELOW;
        c->o.shcsr = SHCSR_FAULT_ENABLES & ~(1u << 17);
    }
    if (ns) {
#if FUZZ_ARMV81M
        if (!(g_cfg81 & CFG_LR))
#endif
            c->r[ARMV7M_LR] = (VEC_BASE + VEC_NS + VEC_STUB) | 1u;
        if ((g_cfg & (CFG_HANDLER | CFG_CALLED)) == CFG_HANDLER) {
            c->active[0] &= ~(1u << ARMV7M_EXC_SVCALL);
            c->active_ns |= 1u << ARMV7M_EXC_SVCALL;
        }
    }
    if (ns && (g_cfg & CFG_CALLED)) {
        uint32_t *const sp =
            (other && !(g_cfg & CFG_HANDLER)) ? &c->o.psp : &c->o.msp;

        *sp -= 8u;
        put32(&sd->ram[*sp - RAM_BASE],
              ((split != 0u) ? CODE_BASE + split : VEC_BASE + VEC_STUB) | 1u);
        put32(&sd->ram[*sp - RAM_BASE + 4u],
              (g_cfg & CFG_HANDLER) ? ARMV7M_EXC_SVCALL : 0u);
        c->r[ARMV7M_LR] = ARMV8M_FNC_RETURN | 1u;
        if (g_cfg & CFG_HANDLER) {
            c->xpsr = (c->xpsr & ~ARMV7M_IPSR_MASK) | 1u;
        }
    }
}
#endif

/* The same machine on each side, from the same state. */
static void build(side_t *sd)
{
    const emu_region_t ram = {
        .base = RAM_BASE,
        .size = RAM_SIZE,
        .host = sd->ram,
        .name = "ram",
        .kind = EMU_MEM_RAM,
        .perm = EMU_PERM_RW, /* not X: see the header */
        .widths = EMU_WANY,
    };
    armv7m_cpu_t *c = &sd->cpu;

    const emu_region_t code = {
        .base = CODE_BASE,
        .size = CODE_SIZE,
        .host = sd->code,
        .name = "code",
        .kind = EMU_MEM_RAM,
        .perm = EMU_PERM_RWX, /* CFG_SMC: see the header */
        .widths = EMU_WANY,
    };
    const bool smc = (g_cfg & CFG_SMC) != 0u;

    emu_bus_init(&sd->bus);
    memcpy(sd->ram, g_ram_init, RAM_SIZE);
    memcpy(sd->code, g_code, CODE_SIZE);
    if (!emu_bus_add(&sd->bus, &ram) ||
        !(smc ? emu_bus_add(&sd->bus, &code)
              : emu_bus_add_rom(&sd->bus, "code", CODE_BASE, g_code,
                                CODE_SIZE)) ||
        !emu_bus_add_rom(&sd->bus, "vectors", VEC_BASE, g_vec, VEC_SIZE) ||
        !emu_bus_add_mmio(&sd->bus, "scs", ARMV7M_SCS_BASE, ARMV7M_SCS_SIZE,
                          &fz_dev_ops, &sd->scs_dev)
#if FUZZ_ARMV8M_TZ
        || !emu_bus_add_mmio(&sd->bus, "scs-ns", ARMV8M_SCS_NS_BASE,
                             ARMV7M_SCS_SIZE, &fz_dev_ops, &sd->scs_ns_dev)
#endif
    ) {
        fprintf(stderr, "%s: could not build the bus\n", g_target.name);
        abort();
    }

    /* What armv7m_ops_init and armv7m_ops_reset do, on our own core. */
    memset(c, 0, sizeof(*c));
    c->bus = &sd->bus;
#if FUZZ_ARMV8M
    c->v8 = true;
#endif
#if FUZZ_ARMV81M
    c->v81 = true;
#endif
#if FUZZ_ARMV8M_TZ
    c->tz = true;
#endif
#if FUZZ_ARMV6M
    c->v6 = true;
#endif
    armv7m_reset_state(c);
    c->access_priv = true;
    c->state = EMU_STATE_RUNNING;
    c->vtor = VEC_BASE;
    sd->scs_dev = (fz_dev_t){
        .ops = &armv7m_scs_ops,
        .ctx = c,
        .side = &sd->run,
        .filter = scs_filter,
        .after_write = scs_after_write,
    };
#if FUZZ_ARMV8M_TZ
    sd->scs_ns_dev = sd->scs_dev;
    sd->scs_dev.ops = &armv8m_tz_scs_ops;
    sd->scs_ns_dev.ops = &armv8m_tz_scs_ns_ops;
#endif
#if FUZZ_ARMV6M
    sd->scs_dev.ops = &armv6m_scs_ops;
#endif

    for (uint32_t i = 0; i < 13u; i++) {
        c->r[i] = REG_BASE + i * 32u;
    }
    /* Where a store rewrites the program: its own first 192 bytes. */
    if (smc) {
        for (uint32_t i = 0; i < 6u; i++) {
            c->r[i] = CODE_BASE + i * 32u;
        }
    }
    c->r[ARMV7M_LR] = (VEC_BASE + VEC_STUB) | 1u;
    c->r[ARMV7M_PC] = CODE_BASE;
    for (uint32_t i = 0; i < 32u; i++) {
        const float f = (float)((int)i - 8) * 1.5f;

        memcpy(&c->s[i], &f, 4u);
    }

    c->control = ((g_cfg & CFG_NPRIV) ? ARMV7M_CONTROL_NPRIV : 0u) |
                 ((g_cfg & CFG_SPSEL) ? ARMV7M_CONTROL_SPSEL : 0u);
    c->ccr |= ((g_cfg & CFG_UNALIGN) ? CCR_UNALIGN_TRP : 0u) |
              ((g_cfg & CFG_DIV0) ? CCR_DIV_0_TRP : 0u);
    c->cpacr = (g_cfg & CFG_NOFPU) ? 0u : CPACR_CP10_CP11;
    c->fpscr = (((g_cfg >> CFG_RMODE_SHIFT) & 3u) << 22) |
               ((g_cfg & CFG_FZ) ? (1u << 24) : 0u) |
               ((g_cfg & CFG_DN) ? (1u << 25) : 0u);
#if FUZZ_ARMV81M
    c->fpscr |= CFG_LTPSIZE(g_cfg81) << 16;
    c->vpr = (CFG_VPR(g_cfg81) * 0x9E37u) & 0xFFFFu;
    if (g_cfg81 & CFG_VPT) {
        c->vpr |= ((CFG_VPR(g_cfg81) % 15u) + 1u) * 0x00110000u;
    }
    if (g_cfg81 & CFG_LR) {
        c->r[ARMV7M_LR] = CFG_LR_LANES(g_cfg81);
    }
    /* A vector instruction to finish, or a state nothing leaves. */
    if ((g_cfg81 & CFG_VPT) && !(g_cfg & CFG_FAULTMASK) &&
        (g_cfg & CFG_PRIMASK)) {
        c->xpsr |= (CFG_VPR(g_cfg81) & 7u) << ECI_SHIFT;
    }
    /* In use already, as in all but a program's first vector block. */
    if ((g_cfg81 & CFG_ROWS) && !(g_cfg & CFG_DIV0)) {
        c->control |= ARMV7M_CONTROL_FPCA;
#if FUZZ_ARMV8M_TZ
        c->control |= (g_cfg & CFG_NS) ? 0u : ARMV8M_CONTROL_SFPA;
#endif
    }
    /* Q4 to Q7: offsets a gather can use, by the byte and by the word. */
    for (uint32_t i = 0; i < 8u; i++) {
        c->s[16u + i] = i * 12u;
        c->s[24u + i] = 0x03020100u * (i & 1u) + 0x08040201u * i;
    }
#endif
    c->primask = (g_cfg & CFG_PRIMASK) ? 1u : 0u;
    c->faultmask = (g_cfg & CFG_FAULTMASK) ? 1u : 0u;
    c->basepri = (g_cfg & CFG_BASEPRI) ? 0x40u : 0u;
    c->shcsr = (g_cfg & CFG_FAULTS) ? SHCSR_FAULT_ENABLES : 0u;
    if (g_cfg & CFG_HANDLER) {
        c->xpsr |= ARMV7M_EXC_SVCALL;
        c->active[ARMV7M_EXC_SVCALL / 32u] |= 1u << (ARMV7M_EXC_SVCALL % 32u);
    }

    /* r13 mirrors whichever bank is active. */
    c->msp = MSP_INIT;
    c->psp = PSP_INIT;
#if FUZZ_ARMV8M
    c->msplim = (g_cfg & CFG_MSPLIM) ? MSP_INIT - LIMIT_BELOW : 0u;
    c->psplim = (g_cfg & CFG_PSPLIM) ? PSP_INIT - LIMIT_BELOW : 0u;
#endif
#if FUZZ_ARMV8M_TZ
    tz_build(sd);
#endif
    c->r[ARMV7M_SP] =
        (!armv7m_handler_mode(c) && (c->control & ARMV7M_CONTROL_SPSEL))
            ? c->psp
            : c->msp;
}

#define SAME(field)                                                            \
    fz_diff(&g_target, #field, 0u, g_interp.cpu.field, g_jit.cpu.field)
#define SAME_AT(field, i)                                                      \
    fz_diff(&g_target, #field, (unsigned)(i), g_interp.cpu.field[i],           \
            g_jit.cpu.field[i])

static void dump_program(void)
{
    char buf[96];

    fprintf(stderr, "  (ram[n] is the word at 0x%08x + 4n)\n", RAM_BASE);
    fprintf(stderr, "  config 0x%08x 0x%08x; program, %zu bytes at 0x%08x:\n",
            g_cfg, g_cfg81, g_len, CODE_BASE);
    for (size_t off = 0; off < g_len;) {
        const uint16_t hw = (uint16_t)(g_code[off] | (g_code[off + 1] << 8));
        const unsigned n = armv7m_insn_len(hw);
        const uint16_t w1 =
            (n == 4u) ? (uint16_t)(g_code[off + 2] | (g_code[off + 3] << 8))
                      : 0u;

#if FUZZ_ARMV6M
        armv6m_disasm(buf, sizeof(buf), CODE_BASE + (uint32_t)off,
                      (uint64_t)hw | ((uint64_t)w1 << 16), n);
#elif FUZZ_ARMV81M
        armv81m_disasm(buf, sizeof(buf), CODE_BASE + (uint32_t)off,
                       (uint64_t)hw | ((uint64_t)w1 << 16), n);
#else
        armv7m_disasm(buf, sizeof(buf), CODE_BASE + (uint32_t)off,
                      (uint64_t)hw | ((uint64_t)w1 << 16), n);
#endif
        if (n == 4u) {
            fprintf(stderr, "    %08x: %04x %04x  %s\n",
                    CODE_BASE + (unsigned)off, hw, w1, buf);
        } else {
            fprintf(stderr, "    %08x: %04x       %s\n",
                    CODE_BASE + (unsigned)off, hw, buf);
        }
        off += n;
    }
}

#if FUZZ_ARMV8M_TZ
static void tz_compare(void)
{
    SAME(secure);
    SAME(o.msp);
    SAME(o.psp);
    SAME(o.control);
    SAME(o.primask);
    SAME(o.faultmask);
    SAME(o.basepri);
    SAME(o.msplim);
    SAME(o.psplim);
    SAME(o.vtor);
    SAME(o.prigroup);
    SAME(o.scr);
    SAME(o.ccr);
    SAME(o.shcsr);
    SAME(o.cfsr);
    SAME(o.far);
    SAME(o.cpacr);
    SAME(o.fpccr);
    SAME(o.fpcar);
    SAME(o.fpdscr);
    SAME(o.systick_ctrl);
    SAME(o.systick_reload);
    SAME(o.systick_value);
    SAME(o.systick_countflag);
    SAME(o.mpu_ctrl);
    SAME(o.mpu_rnr);
    for (unsigned i = 0; i < ARMV7M_MPU_REGIONS; i++) {
        SAME_AT(o.mpu_rbar, i);
        SAME_AT(o.mpu_rasr, i);
    }
    SAME_AT(o.mpu_mair, 0);
    SAME_AT(o.mpu_mair, 1);
    SAME(pending_ns);
    SAME(active_ns);
    for (unsigned i = 0; i < 16u; i++) {
        SAME_AT(prio_ns, i);
    }
    for (unsigned i = 0; i < ARMV7M_NIRQ / 32u; i++) {
        SAME_AT(itns, i);
    }
    SAME(tz_aircr);
    SAME(tz_scr);
    SAME(tz_ccr);
    SAME(tz_shcsr);
    SAME(tz_bfsr);
    SAME(tz_fpccr);
    SAME(nsacr);
    SAME(sfsr);
    SAME(sau_ctrl);
    SAME(sau_rnr);
    for (unsigned i = 0; i < ARMV8M_TZ_SAU_REGIONS; i++) {
        SAME_AT(sau_rbar, i);
        SAME_AT(sau_rlar, i);
    }
}
#endif

static void compare(void)
{
    fz_diff(&g_target, "reason", 0u, g_interp.run.reason, g_jit.run.reason);
    for (unsigned i = 0; i < ARMV7M_NREGS; i++) {
        SAME_AT(r, i);
    }
    SAME(xpsr);
    SAME(state);
    SAME(msp);
    SAME(psp);
    SAME(control);
    SAME(primask);
    SAME(faultmask);
    SAME(basepri);
    for (unsigned i = 0; i < ARMV7M_NEXC_WORDS; i++) {
        SAME_AT(pending, i);
        SAME_AT(active, i);
    }
    for (unsigned i = 0; i < ARMV7M_NIRQ / 32u; i++) {
        SAME_AT(enabled, i);
        SAME_AT(line, i);
    }
    for (unsigned i = 0; i < ARMV7M_NEXC; i++) {
        SAME_AT(prio, i);
    }
    SAME(prigroup);
    SAME(scr);
    SAME(systick_ctrl);
    SAME(systick_reload);
    SAME(systick_value);
    SAME(systick_countflag);
#if FUZZ_ARMV8M
    SAME(msplim);
    SAME(psplim);
    SAME_AT(mpu_mair, 0);
    SAME_AT(mpu_mair, 1);
#endif
    SAME(mpu_ctrl);
    SAME(mpu_rnr);
    for (unsigned i = 0; i < ARMV7M_MPU_REGIONS; i++) {
        SAME_AT(mpu_rbar, i);
        SAME_AT(mpu_rasr, i);
    }
    SAME(fpdscr);
    SAME(vtor);
    SAME(ccr);
    SAME(shcsr);
    SAME(cfsr);
    SAME(hfsr);
    SAME(far);
    SAME(cpacr);
    SAME(excl_open);
    for (unsigned i = 0; i < 32u; i++) {
        SAME_AT(s, i);
    }
    SAME(fpscr);
#if FUZZ_ARMV81M
    SAME(vpr);
#endif
    SAME(fpccr);
    SAME(fpcar);
#if FUZZ_ARMV8M_TZ
    tz_compare();
#endif
    /*
     * The core's own count, which SysTick counts down: architectural
     * once SysTick is on, so the two backends must agree on it even
     * while nothing here can turn SysTick on.
     */
    SAME(retired);
    SAME(faulted);
    SAME(lockup);
    fz_diff_mem(&g_target, "ram", g_interp.ram, g_jit.ram, RAM_SIZE);
    if (g_cfg & CFG_SMC) {
        fz_diff_mem(&g_target, "code", g_interp.code, g_jit.code, CODE_SIZE);
    }
    fz_verdict(&g_target, &g_interp.run, &g_jit.run);
    /* Stopped in PendSV's, SysTick's or an external interrupt's handler. */
    if ((g_interp.cpu.xpsr & 0x1FFu) >= ARMV7M_EXC_PENDSV) {
        fz_took_interrupt();
    }
}

#if FUZZ_ARMV81M
/*
 * What a vector program is made of beside its vector instructions, and the
 * vector instructions it is mostly made of: a table of two hundred rows
 * drawn evenly has three plain loads. **And every kind that writes lr,
 * writing lr**: the lanes a loop leaves are read from it once and kept
 * until something writes it, which one register in sixteen seldom was.
 */
static const struct {
    uint32_t mask, value;
} k_more[] = {
    {0xFE481E00u, 0xEC001E00u}, /* VLDR and VSTR, r0 to r7   */
    {0xFE581E00u, 0xEC101E00u}, /* the loads                 */
    {0xFE4F1E00u, 0xEC0D1E00u}, /* by sp                     */
    {0xFE4F1E00u, 0xEC0E1E00u}, /* by lr                     */
    {0xFFC1EF70u, 0xFE010F00u}, /* VCMP Qn, Qm               */
    {0xFFC1EF50u, 0xFE010F40u}, /* VCMP Qn, Rm               */
    {0xEFC01FF1u, 0xEF800050u}, /* VSHR                      */
    {0xEF811F51u, 0xEF000840u}, /* VADD                      */
    {0xFFFFFFF0u, 0xF2400E00u}, /* MOVW lr, a few            */
    {0xFFF0FF00u, 0xF1000E00u}, /* ADD lr, Rn, #imm8         */
    {0xFFFFFFF0u, 0xF1AE0E00u}, /* SUB lr, lr, a few         */
    {0xFFFF6000u, 0xE89F4000u}, /* CLRM with lr              */
    {0xFFF0CF00u, 0xEA508E00u}, /* CSEL and its kind, lr     */
    {0xEFF3FF71u, 0xEEE2EF00u}, /* VMAXV, VMINV lr           */
    {0xEFF3FFD1u, 0xEEF1EF00u}, /* VADDV lr                  */
    {0xFF90FF90u, 0xEE10EB10u}, /* VMOV lr, Qn[i]            */
    {0xFFF0C000u, 0xEA508000u}, /* CSEL and its kind         */
    {0xFBF08000u, 0xF2C00000u}, /* MOVT, for lr past 2^31    */
    {0xFFC0FFFFu, 0xF000E001u}, /* DLSTP.<size> lr, Rn       */
    {0xFFC0F001u, 0xF000C001u}, /* WLSTP.<size> lr, Rn, on   */
    {0xFFFFF001u, 0xF01FC001u}, /* LETP lr, back             */
    {0xFFFFF7F1u, 0xF01FC001u}, /* the same, not far         */
    {0xFFFFF7F1u, 0xF00FC001u}, /* LE lr, back               */
    {0xFFFFF000u, 0xF2400000u}, /* MOVW Rd, a small number   */
    {0xFFF0F000u, 0xF1000000u}, /* ADD Rd, Rn, #imm8         */
    {0xFFFF0FFFu, 0xEEEC0A10u}, /* VMSR VPR, Rt              */
    {0xFFFF0FFFu, 0xEEED0A10u}, /* VMSR P0, Rt               */
    {0xFFFF0FFFu, 0xEEFC0A10u}, /* VMRS Rt, VPR              */
    {0xFFFF0FFFu, 0xEEE10A10u}, /* VMSR FPSCR, Rt            */
    {0xFFFF0FFFu, 0xEEE20A10u}, /* VMSR FPSCR_nzcvqc, Rt     */
    {0xFF000000u, 0xBF000000u}, /* IT, or a hint; a halfword */
    {0xFF000F00u, 0xEE000A00u}, /* scalar floating point     */
    {0xFE000F00u, 0xEC000A00u}, /* and its loads and stores  */
    {0xFFE08000u, 0xEA400000u}, /* the long shifts           */
};

/* The program from CFG_ROWS's records; its length in bytes. */
static size_t expand(uint8_t *to, size_t room, const uint8_t *data, size_t size)
{
    const uint32_t rows = armv81m_mve_count();
    size_t n = 0u;

    for (; size >= 5u && n + 4u <= room; data += 5, size -= 5u, n += 4u) {
        uint32_t w = (uint32_t)data[1] | ((uint32_t)data[2] << 8) |
                     ((uint32_t)data[3] << 16) | ((uint32_t)data[4] << 24);

        if (data[0] < rows) {
            const mve_row_t *const r = armv81m_mve_row(data[0]);

            w = (w & ~r->mask) | r->value;
        } else if (data[0] != 0xFFu) { /* 255: any word at all */
            const uint32_t i =
                (data[0] - rows) % (uint32_t)(sizeof k_more / sizeof k_more[0]);

            w = (w & ~k_more[i].mask) | k_more[i].value;
        }
        put16(&to[n], (uint16_t)(w >> 16));
        put16(&to[n + 2u], (uint16_t)w);
    }
    return n;
}
#endif

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    once();
    for (unsigned i = 0; i < CFG_WORDS; i++) {
        g_cfgs[i] = 0u;
        if (size >= 4u) {
            g_cfgs[i] = (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
                        ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
            data += 4;
            size -= 4u;
        } else {
            size = 0u;
        }
    }
#if FUZZ_ARMV6M /* what the core has of it */
    g_cfg = (g_cfg & (CFG_NPRIV | CFG_SPSEL | CFG_HANDLER | CFG_PRIMASK |
                      CFG_SMC)) |
            CFG_NOFPU;
#endif
    g_len = (size < CODE_SIZE - 4u) ? size & ~(size_t)1 : CODE_SIZE - 4u;
    for (uint32_t i = 0; i < CODE_SIZE; i += 2u) {
        put16(&g_code[i], BKPT);
    }
#if FUZZ_ARMV81M
    if (g_cfg81 & CFG_ROWS) {
        g_len = expand(g_code, CODE_SIZE - 4u, data, size);
    } else
#endif
        memcpy(g_code, data, g_len);

    build(&g_interp);
    build(&g_jit);
    if (fz_pair(&g_target, &g_interp.run, &g_jit.run)) {
        compare();
    }
    return 0;
}
