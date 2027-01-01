/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_rv32_jit.c - the RV32 interpreter against the x86-64 JIT, on
 * whatever bytes libFuzzer hands over.
 *
 * The input is a configuration word and a program. The word's first four
 * bytes (little-endian) say whether the program may rewrite itself
 * (CFG_SMC) and nothing else yet; the program's bytes are copied to the
 * start of a code region and both backends run it from there, each on
 * its own hart and bus, from identical state. When both stop the same
 * way, every register, every CSR this compares, the retired count and
 * the whole of data RAM must agree; when they do not, the harness
 * prints both sides and aborts, and libFuzzer keeps the input.
 *
 * The interpreter is the reference. It is what both architecture
 * suites and every board test run against, and the JIT is meant to be
 * the same machine faster -- so a difference is a JIT defect until the
 * interpreter is shown wrong. Nothing here consults a GPL emulator.
 *
 * Every run has to end at the same instruction on both sides, and that
 * is what the layout is for:
 *
 *   - Code is ROM. A store into it faults on both backends alike;
 *     self-modifying code without FENCE.I is allowed to differ between
 *     an interpreter and a translator, and is the one thing that would.
 *     **Unless the configuration says CFG_SMC**: then the program is in
 *     RAM that is writable and executable, a copy on each side, a0-a5
 *     point into it, and it is compared as memory. FENCE.I is the sync:
 *     a run that executes a byte changed since the last one is set aside
 *     (fz_smc_t, fuzz_harness.h), and every other must agree.
 *   - Data RAM is readable and writable and not executable, so a jump
 *     into data faults rather than running bytes the program wrote.
 *   - mtvec points at a table of ECALLs in ROM, and the ECALL hook
 *     halts the hart. Any trap or interrupt, vectored or not, an ECALL in
 *     the program, and falling off its end (the rest of the code region
 *     is ECALLs) all stop the run there.
 *   - The CLINT is mapped where the frontend puts it (0x0200_0000), so a
 *     program can raise a software interrupt and set mtimecmp; mie starts
 *     with both enabled and mstatus.MIE clear. mtime does not advance,
 *     so `rdtime` reads the same on both and a timer interrupt comes
 *     only from a write. A write that makes an interrupt deliverable at
 *     once sets the run aside (fuzz_harness.h); one made deliverable by
 *     a CSR write or an MRET is compared, because the translator declines
 *     both and the interpreter takes it at the same boundary on each side.
 *
 * A run that has not finished at the budget is not compared; the rule,
 * the run loop and the report are in fuzz_harness.h, which every
 * frontend's target shares.
 *
 * With FZ_SPIKE the same machine and the same inputs make another target,
 * fuzz-rv32-spike: the interpreter beside a hart of Spike's, an
 * instruction at a time, for what both backends have wrong alike. Two
 * things are set otherwise in it: an ECALL raises its exception, where
 * the hook would halt, and data RAM may be executed, Spike's memory having
 * no such permission. The rest is rv32_spike.h.
 *
 * Built only with -DEMU_FUZZ=ON, by clang, on the host; see
 * scripts/fuzz.sh and docs/fuzzing.md.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "emu/emu_bus.h"
#include "rv32/rv_backend.h"
#include "rv32/rv_clint.h"
#include "rv32/rv_decode.h"
#include "rv32/rv_disasm.h"
#include "rv32/rv_hart.h"
#include "rv32/rv_jit.h"
#include "rv32/rv_memmap.h"

#include "fuzz_harness.h"

#ifndef FZ_SPIKE
#define FZ_SPIKE 0
#endif

#define CODE_BASE 0x20000000u
#define CODE_SIZE 0x1000u /* the program, then ECALLs */
#define TRAP_BASE 0x20010000u
#define TRAP_WORDS 16u /* vectored: base + 4 * cause, up to 11 */
#define RAM_BASE 0x80000000u
#define RAM_SIZE 0x4000u
#define REG_BASE (RAM_BASE + 0x2000u) /* registers start pointing here */

#define ECALL 0x00000073u
#define FS_INITIAL 0x00002000u

/* The configuration word: the input's first four bytes. Bit 14 because
 * that is CFG_SMC in every target. */
#define CFG_SMC (1u << 14) /* the program in RAM, written as it runs */

typedef struct side {
    fz_side_t run;
    rv_hart_t hart;
    rv_clint_t clint;
    fz_dev_t clint_dev;
    emu_bus_t bus;
    uint8_t ram[RAM_SIZE];
    uint8_t code[CODE_SIZE]; /* CFG_SMC: this side's copy of the program */
} side_t;

static uint8_t g_code[CODE_SIZE];
static size_t g_len;
static uint32_t g_cfg;
static uint32_t g_trap[TRAP_WORDS];
static uint8_t g_ram_init[RAM_SIZE];
#define MTIME_INIT 0x0000000123456789ull

static side_t g_interp = {
    .run = {.name = "interp", .backend = &rv_backend_interp}};
#if !FZ_SPIKE
static side_t g_jit = {.run = {.name = "jit", .backend = &rv_backend_jit}};
#endif

static void dump_program(void);

/*
 * What the hart executes next, for fz_smc_t. A paged pc is not one: a
 * program can set satp and MRET below M.
 */
static void next_insn(const fz_side_t *sd, const emu_cpu_t *cpu, fz_next_t *out)
{
    const rv_hart_t *const h = (const rv_hart_t *)cpu;
    uint8_t b[4];
    uint32_t w;

    fz_smc_bytes(sd->smc, h->pc, b, 4u);
    memcpy(&w, b, 4u);
    out->pc = h->pc;
    out->len = rv_insn_len((uint16_t)w);
    out->sync = (w & 0x707Fu) == 0x100Fu; /* FENCE.I, whatever its fields */
    out->uncertain = rv_hart_pending_irq(h) != RV_EXC_NONE ||
                     (h->priv != RV_PRIV_M && (h->satp >> 31) != 0u);
    out->parked = h->state == EMU_STATE_WFI;
}

static const fz_target_t g_target = {
    .name = "fuzz-rv32-jit",
    .active = &rv_backend,
    .budget = 20000u,
    .slice = 1024u,
    .after_run = NULL,
    .dump = dump_program,
    .next = next_insn,
};

#if !FZ_SPIKE
static bool halt_hook(emu_cpu_t *cpu, emu_syscall_t *sc, void *user)
{
    (void)sc;
    (void)user;
    ((rv_hart_t *)cpu)->state = EMU_STATE_HALTED;
    return true;
}
#endif

static void once(void)
{
    static bool done;

    if (done) {
        return;
    }
    done = true;
    for (uint32_t i = 0; i < TRAP_WORDS; i++) {
        g_trap[i] = ECALL;
    }
    fz_fill(g_ram_init, RAM_SIZE, 0x9E3779B9u);
    g_interp.run.cpu = (emu_cpu_t *)&g_interp.hart;
#if FZ_SPIKE
    fz_show = getenv("FUZZ_SHOW") != NULL;
#else
    g_jit.run.cpu = (emu_cpu_t *)&g_jit.hart;
    /* The JIT's code buffer is per process; map it once. */
    fz_start(&g_target, &rv_backend_jit, g_jit.run.cpu);
#endif
}

/*
 * After a write to the CLINT: whether the hart would now take an
 * interrupt before its next instruction. See fuzz_harness.h.
 */
static unsigned clint_after_write(fz_dev_t *d, uint32_t off, uint32_t size)
{
    const rv_clint_t *const c = (const rv_clint_t *)d->ctx;

    (void)off;
    (void)size;
    return (rv_hart_pending_irq(c->hart[0]) != RV_EXC_NONE) ? FZ_ASIDE_ASYNC : 0u;
}

/* The same machine on each side, from the same state. */
static void build(side_t *sd)
{
    const emu_region_t ram = {
        .base = RAM_BASE,
        .size = RAM_SIZE,
        .host = sd->ram,
        .name = "ram",
        .kind = EMU_MEM_RAM,
        /* Not X, but for Spike: see the header. */
        .perm = FZ_SPIKE ? EMU_PERM_RWX : EMU_PERM_RW,
        .widths = EMU_WANY,
    };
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
    rv_hart_t *h = &sd->hart;

    emu_bus_init(&sd->bus);
    memcpy(sd->ram, g_ram_init, RAM_SIZE);
    memcpy(sd->code, g_code, CODE_SIZE);
    if (!emu_bus_add(&sd->bus, &ram) ||
        !(smc ? emu_bus_add(&sd->bus, &code)
              : emu_bus_add_rom(&sd->bus, "code", CODE_BASE, g_code,
                                CODE_SIZE)) ||
        !emu_bus_add_rom(&sd->bus, "trap", TRAP_BASE, g_trap, sizeof(g_trap)) ||
        !emu_bus_add_mmio(&sd->bus, "clint", RV_GUEST_CLINT_BASE, RV_CLINT_SIZE,
                          &fz_dev_ops, &sd->clint_dev)) {
        fprintf(stderr, "fuzz-rv32-jit: could not build the bus\n");
        abort();
    }

    rv_hart_init(h, &sd->bus, 0u);
    rv_hart_reset(h, CODE_BASE);
    for (uint32_t i = 1; i < 32u; i++) {
        h->x[i] = REG_BASE + i * 32u;
    }
    /* Where a store rewrites the program: its own first 192 bytes. */
    if (smc) {
        for (uint32_t i = 0; i < 6u; i++) {
            h->x[10u + i] = CODE_BASE + i * 32u;
        }
    }
    for (uint32_t i = 0; i < 32u; i++) {
        /* Odd registers hold boxed singles, even ones doubles. */
        const float fs = (float)((int)i - 8) * 1.5f;
        const double fd = (double)((int)i - 16) * 0.3125;
        uint32_t s32;
        uint64_t d64;

        memcpy(&s32, &fs, 4u);
        memcpy(&d64, &fd, 8u);
        h->f[i] = (i & 1u) ? (0xFFFFFFFF00000000ull | s32) : d64;
    }
    h->mstatus |= FS_INITIAL;
#if RV_EXT_ZVE32X
    /*
     * Every vector register a pattern no operation leaves behind, so a
     * tail or a masked-off element written over shows; VS is Initial
     * from reset, and vtype vill until a vset.
     */
    for (uint32_t r = 0; r < 32u; r++) {
        for (uint32_t k = 0; k < RV_VLENB; k++) {
            h->v[r][k] = (uint8_t)(0x5Au ^ (r * 17u) ^ (k * 29u));
        }
    }
#endif
    h->mtvec = TRAP_BASE;
    h->mie = (1u << RV_INT_M_SOFT) | (1u << RV_INT_M_TIMER);
    rv_clint_init(&sd->clint, h); /* and points h->mtime at its mtime */
    sd->clint.mtime = MTIME_INIT;
    sd->clint_dev = (fz_dev_t){
        .ops = &rv_clint_ops,
        .ctx = &sd->clint,
        .side = &sd->run,
        .after_write = clint_after_write,
    };
#if FZ_SPIKE
    h->ecall = NULL;
#else
    h->ecall = halt_hook;
#endif
    h->ecall_user = NULL;
}

#if !FZ_SPIKE
#define SAME(field)                                                            \
    fz_diff(&g_target, #field, 0u, g_interp.hart.field, g_jit.hart.field)
#define SAME_AT(field, i)                                                      \
    fz_diff(&g_target, #field, (unsigned)(i), g_interp.hart.field[i],          \
            g_jit.hart.field[i])
#endif

static void dump_program(void)
{
    const size_t len = g_len;
    char buf[96];

    fprintf(stderr, "  (ram[n] is the word at 0x%08x + 4n)\n", RAM_BASE);
    fprintf(stderr, "  config 0x%08x%s; program, %zu bytes at 0x%08x:\n",
            g_cfg, (g_cfg & CFG_SMC) ? " (rewrites itself)" : "", len,
            CODE_BASE);
    for (size_t off = 0; off < len;) {
        uint32_t w = 0;
        unsigned n;

        memcpy(&w, &g_code[off], (len - off >= 4u) ? 4u : len - off);
        n = ((w & 3u) == 3u) ? 4u : 2u;
        if (n == 2u) {
            w &= 0xFFFFu;
        }
        /* The disassembler takes RVC already expanded, as the decoder
         * hands it over; 0 is the expansion of a reserved encoding. */
        rv_disasm(buf, sizeof(buf), CODE_BASE + (uint32_t)off,
                  (n == 2u) ? rv_decode_expand_c((uint16_t)w) : w, n);
        fprintf(stderr, "    %08x: %*s%0*x  %s\n", CODE_BASE + (unsigned)off,
                (n == 2u) ? 4 : 0, "", (int)(n * 2u), w, buf);
        off += n;
    }
}

#if FZ_SPIKE
#include "rv32_spike.h"
#else
static void compare(void)
{
    const rv_hart_t *a = &g_interp.hart;

    fz_diff(&g_target, "reason", 0u, g_interp.run.reason, g_jit.run.reason);
    /*
     * Not the run's own count. That is budget bookkeeping, and the two
     * backends keep it differently -- the interpreter charges a trapped
     * instruction to the budget and the JIT framework does not when a
     * block traps on its first instruction, which is why isatest
     * reports 95,812 interpreted and 95,924 translated. minstret is the
     * architectural count, and it is compared below.
     */
    SAME(pc);
    for (unsigned i = 1; i < 32u; i++) {
        SAME_AT(x, i);
    }
    for (unsigned i = 0; i < 32u; i++) {
        SAME_AT(f, i);
    }
    SAME(fcsr);
#if RV_EXT_ZVE32X
    /*
     * The vector unit: its registers a word at a time, and its CSRs.
     * Lowered inline under the JIT (EMU_IR_VOP, an inline vsetvli) and
     * run by rv_vec.c under the interpreter, so a lowering's tail, its
     * masks of the scalar and its vl are all on this side.
     */
    for (unsigned r = 0; r < 32u; r++) {
        for (unsigned w = 0; w < RV_VLENB / 4u; w++) {
            uint32_t vi;
            uint32_t vj;

            memcpy(&vi, &g_interp.hart.v[r][w * 4u], 4u);
            memcpy(&vj, &g_jit.hart.v[r][w * 4u], 4u);
            fz_diff(&g_target, "v (register * 4 + word)", r * 4u + w, vi, vj);
        }
    }
    SAME(vl);
    SAME(vtype);
    SAME(vstart);
    SAME(vxrm);
    SAME(vxsat);
#endif
    SAME(priv);
    SAME(state);
    SAME(trap_count);
    /*
     * mstatus whole, FS included. FS was allowed to be dirtier under the
     * JIT, because the spec permits tracking it imprecisely and the JIT
     * marked every block holding an FP operation Dirty on every exit.
     * A program that clears one FS bit then sees Clean against Off, and
     * from there FP traps that differ -- so both backends now mark it
     * where the state changes, an f register written or fflags changed
     * (rv_fpu.c f_accrue, rv_ir.c fput), and it is compared exactly.
     * SD is computed on read, from FS.
     */
    SAME(mstatus);
    SAME(mie);
    SAME(mip);
    SAME(mtvec);
    SAME(mscratch);
    SAME(mepc);
    SAME(mcause);
    SAME(mtval);
    SAME(mcountinhibit);
    SAME(minstret);
    SAME(mcycle);
    SAME(mcounteren);
    SAME(menvcfg);
#if RV_EXT_SSTC
    SAME(menvcfgh);
    SAME(stimecmp);
#endif
    SAME(senvcfg);
    SAME(stvec);
    SAME(sscratch);
    SAME(sepc);
    SAME(scause);
    SAME(stval);
    SAME(scounteren);
    SAME(medeleg);
    SAME(mideleg);
    SAME(satp);
    SAME(tselect);
    for (unsigned i = 0; i < RV_TRIG_COUNT; i++) {
        SAME_AT(tdata1, i);
        SAME_AT(tdata2, i);
    }
    for (unsigned i = 0; i < RV_PMP_ENTRIES / 4u; i++) {
        SAME_AT(pmpcfg, i);
    }
    for (unsigned i = 0; i < RV_PMP_ENTRIES; i++) {
        SAME_AT(pmpaddr, i);
    }
    SAME(resv_valid);
    if (a->resv_valid) {
        SAME(resv_addr);
    }
    for (unsigned i = 0; i < RV_HPM_COUNT; i++) {
        SAME_AT(mhpmcounter, i);
        SAME_AT(mhpmevent, i);
    }
    fz_diff(&g_target, "clint.msip", 0u, g_interp.clint.msip[0], g_jit.clint.msip[0]);
    fz_diff(&g_target, "clint.mtimecmp", 0u, g_interp.clint.mtimecmp[0],
            g_jit.clint.mtimecmp[0]);
    fz_diff(&g_target, "clint.mtime", 0u, g_interp.clint.mtime,
            g_jit.clint.mtime);
    fz_diff_mem(&g_target, "ram", g_interp.ram, g_jit.ram, RAM_SIZE);
    if (g_cfg & CFG_SMC) {
        fz_diff_mem(&g_target, "code", g_interp.code, g_jit.code, CODE_SIZE);
    }
    fz_verdict(&g_target, &g_interp.run, &g_jit.run);
    /* mcause says so, unless the program wrote it: near enough to count. */
    if ((a->mcause & RV_CAUSE_INTERRUPT) != 0u) {
        fz_took_interrupt();
    }
}
#endif /* FZ_SPIKE */

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    once();
    g_cfg = 0u;
    if (size >= 4u) {
        g_cfg = (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
                ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
        data += 4;
        size -= 4u;
    } else {
        size = 0u;
    }
    g_len = (size < CODE_SIZE - 4u) ? size : CODE_SIZE - 4u;
    for (uint32_t i = 0; i < CODE_SIZE; i += 4u) {
        memcpy(&g_code[i], &(uint32_t){ECALL}, 4u);
    }
    memcpy(g_code, data, g_len);

#if FZ_SPIKE
    spk_input();
#else
    build(&g_interp);
    build(&g_jit);
    g_interp.run.smc = (g_cfg & CFG_SMC)
                           ? fz_smc_start(g_interp.code, CODE_BASE, CODE_SIZE)
                           : NULL;
    if (fz_pair(&g_target, &g_interp.run, &g_jit.run)) {
        compare();
    }
#endif
    return 0;
}
