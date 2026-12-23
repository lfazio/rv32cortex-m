/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fuzz_m68k_jit.c - the 68000's interpreter against the x86-64 JIT.
 *
 * The input is a configuration word and a program. Its first four bytes
 * (little-endian) choose the state the core starts in and the machine it is
 * in; the rest is 68000 code, copied to the start of a region that is
 * otherwise STOP, and both backends run it from there on cores and buses
 * built identically.
 *
 * How every run ends at the same instruction on both sides:
 *
 *   - STOP #$2700 in supervisor mode waits for an interrupt that nothing
 *     here can raise: the emulator's "this guest is done". In user mode it
 *     is a privilege violation, and that handler is one too.
 *   - The vectors are in ROM at 0. A bus error, an address error, a
 *     privilege violation -- and an illegal instruction, unless the
 *     configuration has it stepped over -- come to a STOP of their own, an
 *     address a vector, so the comparison of the pc says which came. The
 *     traps, the trace exception and every interrupt count themselves in
 *     RAM and return.
 *   - A bus error while one is being taken halts the core.
 *
 * **Nothing is set aside.** The frontend's claim (m68k_ir.c) is that both
 * backends do the same instructions at the same clock periods, so there is
 * no interrupt here that may come late and no store that may go unseen: a
 * device's register is read and written at the same time on both sides, an
 * interrupt that a store raises is taken before the instruction after it,
 * and a program written over is run as it is then. All of it is compared.
 *
 * Two machines. The plain one has no deadline. With CFG_TIMED there is one
 * after another, as the Atari ST has -- a pseudo-random number of clock
 * periods apart -- and at each the core's whole state is noted, a line may
 * rise, and it goes on. Those notes are compared as far as both sides came,
 * so a program that never ends is compared too.
 *
 * With CFG_SMC the program is in RAM, a copy on each side; some registers
 * point into it, and it is compared as memory. A 68000 has no instruction
 * that announces a change of code.
 *
 * Memory is code, RAM, a device and a little RAM that answers the
 * supervisor alone, as the ST's first 2 KB does, with nothing between
 * them, so an access at an edge is half one and half the other.
 *
 * Built only with -DEMU_FUZZ=ON; see scripts/fuzz.sh, docs/fuzzing.md
 * and fuzz_harness.h.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "emu/emu_bus.h"
#include "m68k/m68k_code.h"
#include "m68k/m68k_cpu.h"
#include "m68k/m68k_decode.h"
#include "m68k/m68k_disasm.h"

#include "fuzz_harness.h"

#define LOW_SIZE 0xC00u /* the vectors, then eight bytes a handler */
#define HANDLERS 0x400u
#define CODE_BASE 0x10000u
#define CODE_SIZE 0x1000u
#define RAM_BASE (CODE_BASE + CODE_SIZE)
#define RAM_SIZE 0x4000u
#define DEV_BASE (RAM_BASE + RAM_SIZE)
#define DEV_SIZE 0x100u
#define DEV_REGS 0x80u /* past them it answers with a bus error */
#define DEV_LINE 0x10u /* a level to raise, with CFG_IRQ                 */
#define DEV_SOON 0x20u /* periods until the next deadline, with CFG_TIMED */

#define SUPER_BASE (DEV_BASE + DEV_SIZE)
#define SUPER_SIZE 0x100u

#define SSP_INIT (RAM_BASE + 0x1000u)
#define USP_INIT (RAM_BASE + 0x2000u)
#define COUNTER (RAM_BASE + 0x3F00u)

#define STOP_WORD 0x4E72u

/* The configuration word: the input's first four bytes. */
#define CFG_USER (1u << 0)
#define CFG_TRACE (1u << 1)
#define CFG_MASK_SHIFT 2 /* three bits: the interrupt mask */
#define CFG_ROUND (1u << 5) /* bus cycles start on four clocks, as the ST's */
#define CFG_TIMED (1u << 6)
#define CFG_IRQ (1u << 7) /* deadlines and the device raise lines */
#define CFG_CCR_SHIFT 8 /* five bits */
#define CFG_SKIP (1u << 13) /* what is no instruction is stepped over */
#define CFG_SMC (1u << 14) /* the program in RAM */
#define CFG_FAR (1u << 15) /* deadlines a thousand periods apart, not 60 */
#define CFG_SEED_SHIFT 16 /* of the deadlines */

#define NOTES 512u

/* The core at a deadline. */
typedef struct {
    uint32_t pc;
    uint32_t hash; /* the registers, SR and the other stack pointer */
    uint64_t cycles;
    uint64_t retired;
} note_t;

typedef struct side {
    fz_side_t run;
    m68k_cpu_t cpu;
    emu_bus_t bus;
    uint32_t dev_hash; /* every access: where, how wide, what and when */
    uint32_t dev_count;
    uint32_t irqs;
    uint32_t events;
    uint32_t prng;
    note_t note[NOTES];
    uint8_t ram[RAM_SIZE];
    uint8_t code[CODE_SIZE];
    uint8_t super[SUPER_SIZE];
} side_t;

static uint8_t g_low[LOW_SIZE];
static uint8_t g_code[CODE_SIZE];
static uint8_t g_ram_init[RAM_SIZE];
static size_t g_len;
static uint32_t g_cfg;

static side_t g_interp;
static side_t g_jit;

static side_t *side_of(const void *cpu)
{
    return (cpu == (const void *)&g_interp.cpu) ? &g_interp : &g_jit;
}

static uint32_t mix(uint32_t h, uint32_t v)
{
    h = (h ^ v) * 0x01000193u;
    return h ^ (h >> 15);
}

/* ------------------------------------------------------------------ */
/* The machine                                                         */
/* ------------------------------------------------------------------ */

static emu_fault_t dev_access(side_t *sd, uint32_t off, uint32_t size,
                              uint32_t what)
{
    sd->run.device_accesses++;
    if (off >= DEV_REGS) {
        return EMU_FAULT_LOAD;
    }
    sd->dev_count++;
    sd->dev_hash = mix(mix(mix(sd->dev_hash, off | (size << 16)), what),
                       (uint32_t)sd->cpu.cycles);
    return EMU_FAULT_NONE;
}

static emu_fault_t dev_read(void *ctx, uint32_t off, uint32_t size,
                            uint32_t *out)
{
    side_t *const sd = (side_t *)ctx;
    const emu_fault_t f = dev_access(sd, off, size, 0u);

    if (f == EMU_FAULT_NONE) {
        *out = sd->dev_hash & (0xFFFFFFFFu >> (32u - 8u * size));
    }
    return f;
}

static emu_fault_t dev_write(void *ctx, uint32_t off, uint32_t size,
                             uint32_t val)
{
    side_t *const sd = (side_t *)ctx;
    const emu_fault_t f = dev_access(sd, off, size, val ^ 0x5A5A0000u);

    if (f != EMU_FAULT_NONE) {
        return f;
    }
    if ((off & ~1u) == DEV_LINE && (g_cfg & CFG_IRQ) != 0u) {
        m68k_set_line(&sd->cpu, 1u + (val & 0xFFu) % 6u, true);
    }
    if ((off & ~1u) == DEV_SOON && (g_cfg & CFG_TIMED) != 0u) {
        const uint64_t at = sd->cpu.cycles + (val & 0xFFu);

        if (at < sd->cpu.deadline) {
            sd->cpu.deadline = at;
        }
    }
    return EMU_FAULT_NONE;
}

static const emu_dev_ops_t k_dev = {.read = dev_read, .write = dev_write};

static emu_fault_t super_read(void *ctx, uint32_t off, uint32_t size,
                              uint32_t *out)
{
    const side_t *const sd = (const side_t *)ctx;
    uint32_t v = 0u;

    if ((sd->cpu.sr_sys & M68K_SR_S) == 0u) {
        return EMU_FAULT_LOAD;
    }
    for (uint32_t i = 0u; i < size; i++) {
        v = (v << 8) | sd->super[off + i];
    }
    *out = v;
    return EMU_FAULT_NONE;
}

static emu_fault_t super_write(void *ctx, uint32_t off, uint32_t size,
                               uint32_t val)
{
    side_t *const sd = (side_t *)ctx;

    if ((sd->cpu.sr_sys & M68K_SR_S) == 0u) {
        return EMU_FAULT_STORE;
    }
    for (uint32_t i = size; i-- != 0u; val >>= 8) {
        sd->super[off + i] = (uint8_t)val;
    }
    return EMU_FAULT_NONE;
}

static const emu_dev_ops_t k_super = {.read = super_read, .write = super_write};

/* The device lets go of the line as it answers, with a vector of its own
 * on the odd levels. */
static uint32_t iack(void *ctx, uint32_t level)
{
    side_t *const sd = (side_t *)ctx;

    sd->irqs++;
    m68k_set_line(&sd->cpu, level, false);
    return ((level & 1u) != 0u ? (uint32_t)M68K_VEC_USER
                               : (uint32_t)M68K_VEC_AUTO) +
           level;
}

/* A deadline has come: what the core is, and the next. */
static void event(side_t *sd)
{
    m68k_cpu_t *const c = &sd->cpu;
    const uint32_t r = fz_prng(&sd->prng);

    if (sd->events < NOTES) {
        note_t *const n = &sd->note[sd->events];
        uint32_t h = 0x811C9DC5u;

        for (uint32_t i = 0u; i < M68K_NREGS; i++) {
            h = mix(h, c->r[i]);
        }
        h = mix(mix(h, m68k_get_sr(c)), c->other_sp);
        *n = (note_t){
            .pc = c->pc, .hash = h, .cycles = c->cycles, .retired = c->retired};
    }
    sd->events++;
    c->deadline =
        c->cycles + 1u + (r & 0xFFFFu) % ((g_cfg & CFG_FAR) ? 2000u : 120u);
    if ((g_cfg & CFG_IRQ) != 0u && ((r >> 16) & 3u) == 0u) {
        m68k_set_line(c, 1u + ((r >> 18) & 0xFFu) % 7u, true);
    }
}

typedef emu_run_reason_t (*go_fn)(emu_cpu_t *cpu, uint32_t budget,
                                  uint32_t *did);

/* st_machine.c's st_run, but for the devices. */
static emu_run_reason_t run_timed(emu_cpu_t *cpu, uint32_t budget,
                                  uint32_t *retired, go_fn go)
{
    side_t *const sd = side_of(cpu);
    m68k_cpu_t *const c = &sd->cpu;
    emu_run_reason_t reason = EMU_RUN_BUDGET;
    uint32_t done = 0u;

    while (done < budget) {
        uint32_t did = 0u;

        reason = go(cpu, budget - done, &did);
        done += did;
        if (reason == EMU_RUN_HALTED) {
            break;
        }
        if (reason == EMU_RUN_WFI && c->state == EMU_STATE_WFI &&
            c->cycles < c->deadline) {
            if ((g_cfg & CFG_IRQ) == 0u ||
                (c->sr_sys & M68K_SR_I) == M68K_SR_I) {
                break; /* nothing wakes it */
            }
            c->cycles = (c->deadline + c->bus_round) & ~(uint64_t)c->bus_round;
        }
        reason = EMU_RUN_BUDGET;
        if (c->cycles >= c->deadline) {
            event(sd);
        }
    }
    *retired = done;
    return reason;
}

static emu_run_reason_t interp_until(emu_cpu_t *cpu, uint32_t budget,
                                     uint32_t *did)
{
    return m68k_run_until((m68k_cpu_t *)(void *)cpu, budget, did);
}

static emu_run_reason_t interp_run(emu_cpu_t *cpu, uint32_t budget,
                                   uint32_t *retired)
{
    return (g_cfg & CFG_TIMED) ? run_timed(cpu, budget, retired, interp_until)
                               : m68k_backend_interp.run(cpu, budget, retired);
}

static emu_run_reason_t jit_run(emu_cpu_t *cpu, uint32_t budget,
                                uint32_t *retired)
{
    return (g_cfg & CFG_TIMED)
               ? run_timed(cpu, budget, retired, m68k_backend_jit.run)
               : m68k_backend_jit.run(cpu, budget, retired);
}

/* m68k_ops_reset_backend. */
static void jit_reset(emu_cpu_t *cpu)
{
    m68k_code_forget((m68k_cpu_t *)(void *)cpu);
    m68k_backend_jit.reset(cpu);
}

static const emu_backend_t k_interp = {.name = "interp", .run = interp_run};
static const emu_backend_t k_jit = {
    .name = "jit", .run = jit_run, .reset = jit_reset};

static side_t g_interp = {.run = {.name = "interp", .backend = &k_interp}};
static side_t g_jit = {.run = {.name = "jit", .backend = &k_jit}};

static void dump_program(void);

static const fz_target_t g_target = {
    .name = "fuzz-m68k-jit",
    .active = &m68k_backend,
    .budget = 20000u,
    .slice = 1024u,
    .dump = dump_program,
};

/* ------------------------------------------------------------------ */
/* Building it                                                         */
/* ------------------------------------------------------------------ */

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v >> 16);
    put16(p + 2, v);
}

static bool returns(uint32_t v)
{
    return v == M68K_VEC_ZERO_DIVIDE || v == M68K_VEC_CHK ||
           v == M68K_VEC_TRAPV || v == M68K_VEC_TRACE ||
           (v >= M68K_VEC_AUTO && v < M68K_VEC_TRAP + 16u) ||
           (v >= M68K_VEC_USER && v < M68K_VEC_USER + 8u);
}

static void handlers(void)
{
    for (uint32_t v = 0u; v < 256u; v++) {
        const uint32_t at = HANDLERS + 8u * v;
        uint8_t *const p = &g_low[at];

        put32(&g_low[4u * v], at);
        if (returns(v)) {
            put16(p, 0x5239u); /* addq.b #1,COUNTER */
            put32(p + 2, COUNTER);
            put16(p + 6, 0x4E73u); /* rte */
        } else if ((g_cfg & CFG_SKIP) != 0u &&
                   (v == M68K_VEC_ILLEGAL || v == M68K_VEC_LINE_A ||
                    v == M68K_VEC_LINE_F)) {
            put32(p, 0x54AF0002u); /* addq.l #2,2(sp) */
            put16(p + 4, 0x4E73u);
        } else {
            put32(p, (STOP_WORD << 16) | 0x2700u);
        }
    }
    put32(&g_low[0], SSP_INIT);
}

static void once(void)
{
    static bool done;

    if (done) {
        return;
    }
    done = true;
    fz_fill(g_ram_init, RAM_SIZE, 0x9E3779B9u);
    g_interp.run.cpu = (emu_cpu_t *)(void *)&g_interp.cpu;
    g_jit.run.cpu = (emu_cpu_t *)(void *)&g_jit.cpu;
    fz_start(&g_target, &m68k_backend_jit, g_jit.run.cpu);
}

/* The same machine on each side, from the same state. */
static void build(side_t *sd)
{
    static const uint32_t k_data[8] = {
        0u,          1u,          0xFFFFFFFFu, 0x8000u,
        0x7FFFFFFFu, 0x00120034u, 31u,         0x80000001u,
    };
    const bool smc = (g_cfg & CFG_SMC) != 0u;
    const emu_region_t ram = {
        .base = RAM_BASE,
        .size = RAM_SIZE,
        .host = sd->ram,
        .name = "ram",
        .kind = EMU_MEM_RAM,
        .perm = EMU_PERM_RWX,
        .widths = EMU_WANY,
    };
    const emu_region_t code = {
        .base = CODE_BASE,
        .size = CODE_SIZE,
        .host = sd->code,
        .name = "code",
        .kind = EMU_MEM_RAM,
        .perm = EMU_PERM_RWX,
        .widths = EMU_WANY,
    };
    m68k_cpu_t *const c = &sd->cpu;
    uint32_t sr;

    emu_bus_init(&sd->bus);
    memcpy(sd->ram, g_ram_init, RAM_SIZE);
    memcpy(sd->code, g_code, CODE_SIZE);
    memcpy(sd->super, g_ram_init, SUPER_SIZE);
    if (!emu_bus_add(&sd->bus, &ram) ||
        !(smc ? emu_bus_add(&sd->bus, &code)
              : emu_bus_add_rom(&sd->bus, "code", CODE_BASE, g_code,
                                CODE_SIZE)) ||
        !emu_bus_add_rom(&sd->bus, "low", 0u, g_low, LOW_SIZE) ||
        !emu_bus_add_mmio(&sd->bus, "dev", DEV_BASE, DEV_SIZE, &k_dev, sd) ||
        !emu_bus_add_mmio(&sd->bus, "super", SUPER_BASE, SUPER_SIZE, &k_super,
                          sd)) {
        fprintf(stderr, "%s: could not build the bus\n", g_target.name);
        abort();
    }
    sd->dev_hash = 0x811C9DC5u;
    sd->dev_count = 0u;
    sd->irqs = 0u;
    sd->events = 0u;
    sd->prng = 0x9E3779B9u ^ (g_cfg >> CFG_SEED_SHIFT);

    m68k_cpu_init(c, &sd->bus);
    m68k_cpu_reset(c, CODE_BASE);
    c->iack = iack;
    c->iack_ctx = sd;
    c->bus_round = (g_cfg & CFG_ROUND) ? 3u : 0u;
    c->timed = (g_cfg & CFG_TIMED) != 0u;
    c->deadline = 100u;
    c->super_host = sd->super;
    c->super_base = SUPER_BASE;
    c->super_size = SUPER_SIZE;
    memcpy(c->r, k_data, sizeof(k_data));
    for (uint32_t i = 0u; i < 7u; i++) {
        c->r[8u + i] = RAM_BASE + 0x800u + i * 0x300u;
    }
    /* A device, the last words of RAM, the supervisor's and, where it can be
     * written over, the program. A byte of junk on top, which no bus
     * carries. */
    c->r[8u + 3u] = DEV_BASE;
    c->r[8u + 4u] = 0x5A000000u | (DEV_BASE - 16u);
    c->r[8u + 5u] = SUPER_BASE;
    if (smc) {
        c->r[8u + 0u] = CODE_BASE;
        c->r[8u + 1u] = CODE_BASE + 32u;
        c->r[8u + 2u] = CODE_BASE + 96u;
        c->r[0] = 0x4E714E71u; /* two NOPs, to write there */
        c->r[1] = 0x52425242u; /* two ADDQ.W #1,D2 */
    }
    c->r[M68K_SP] = SSP_INIT;
    m68k_set_usp(c, USP_INIT);
    sr = ((g_cfg & CFG_USER) ? 0u : M68K_SR_S) |
         ((g_cfg & CFG_TRACE) ? M68K_SR_T : 0u) |
         (((g_cfg >> CFG_MASK_SHIFT) & 7u) << M68K_SR_I_SHIFT) |
         ((g_cfg >> CFG_CCR_SHIFT) & 0x1Fu);
    m68k_set_sr(c, sr);
}

static void dump_program(void)
{
    char buf[96];

    fprintf(stderr, "  (ram[n] is the word at 0x%08x + 4n)\n", RAM_BASE);
    fprintf(stderr, "  config 0x%08x; program, %zu bytes at 0x%08x:\n", g_cfg,
            g_len, CODE_BASE);
    for (size_t off = 0; off < g_len;) {
        uint16_t w[5];
        m68k_insn_t d;

        for (uint32_t i = 0u; i < 5u; i++) {
            w[i] = (off + 2u * i + 1u < CODE_SIZE)
                       ? (uint16_t)((g_code[off + 2u * i] << 8) |
                                    g_code[off + 2u * i + 1u])
                       : 0u;
        }
        m68k_decode(w[0], &d);
        m68k_disasm_words(buf, sizeof(buf), CODE_BASE + (uint32_t)off, w,
                          d.words);
        fprintf(stderr, "    %08x:", CODE_BASE + (unsigned)off);
        for (uint32_t i = 0u; i < 5u; i++) {
            if (i < d.words) {
                fprintf(stderr, " %04x", w[i]);
            } else {
                fprintf(stderr, "     ");
            }
        }
        fprintf(stderr, "  %s\n", buf);
        off += 2u * d.words;
    }
}

/* ------------------------------------------------------------------ */
/* The comparison                                                      */
/* ------------------------------------------------------------------ */

#define SAME(field)                                                            \
    fz_diff(&g_target, #field, 0u, g_interp.cpu.field, g_jit.cpu.field)

/* The deadlines both sides came to, whether or not either finished. */
static void compare_notes(void)
{
    uint32_t n =
        (g_interp.events < g_jit.events) ? g_interp.events : g_jit.events;

    if (n > NOTES) {
        n = NOTES;
    }
    for (uint32_t i = 0u; i < n; i++) {
        const note_t *const a = &g_interp.note[i];
        const note_t *const b = &g_jit.note[i];

        if (a->pc != b->pc || a->hash != b->hash || a->cycles != b->cycles ||
            a->retired != b->retired) {
            fz_diffs = 0u;
            fz_diff(&g_target, "event pc", i, a->pc, b->pc);
            fz_diff(&g_target, "event regs", i, a->hash, b->hash);
            fz_diff(&g_target, "event time", i, a->cycles, b->cycles);
            fz_diff(&g_target, "event count", i, a->retired, b->retired);
            fz_verdict(&g_target, &g_interp.run, &g_jit.run);
        }
    }
}

static void compare(void)
{
    fz_diff(&g_target, "reason", 0u, g_interp.run.reason, g_jit.run.reason);
    for (unsigned i = 0; i < M68K_NREGS; i++) {
        fz_diff(&g_target, "r", i, g_interp.cpu.r[i], g_jit.cpu.r[i]);
    }
    SAME(pc);
    fz_diff(&g_target, "sr", 0u, m68k_get_sr(&g_interp.cpu),
            m68k_get_sr(&g_jit.cpu));
    SAME(other_sp);
    SAME(state);
    SAME(retired);
    SAME(cycles);
    SAME(in_group0);
    SAME(exc_group);
    SAME(nmi);
    for (unsigned i = 0; i < 8u; i++) {
        fz_diff(&g_target, "line", i, g_interp.cpu.line[i], g_jit.cpu.line[i]);
    }
    fz_diff(&g_target, "events", 0u, g_interp.events, g_jit.events);
    fz_diff(&g_target, "dev count", 0u, g_interp.dev_count, g_jit.dev_count);
    fz_diff(&g_target, "dev hash", 0u, g_interp.dev_hash, g_jit.dev_hash);
    /* what the slices of a run came to, an exception counted */
    fz_diff(&g_target, "charged", 0u, g_interp.run.retired, g_jit.run.retired);
    fz_diff_mem(&g_target, "ram", g_interp.ram, g_jit.ram, RAM_SIZE);
    fz_diff_mem(&g_target, "super", g_interp.super, g_jit.super, SUPER_SIZE);
    if (g_cfg & CFG_SMC) {
        fz_diff_mem(&g_target, "code", g_interp.code, g_jit.code, CODE_SIZE);
    }
    fz_verdict(&g_target, &g_interp.run, &g_jit.run);
    if (g_interp.irqs != 0u) {
        fz_took_interrupt();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    bool finished;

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
    g_len = (size < CODE_SIZE - 8u) ? size & ~(size_t)1 : CODE_SIZE - 8u;
    for (uint32_t i = 0; i < CODE_SIZE; i += 4u) {
        put32(&g_code[i], (STOP_WORD << 16) | 0x2700u);
    }
    memcpy(g_code, data, g_len);
    /* movew %sr,-(%sp) and then the STOP, which has flags of its own */
    put16(&g_code[g_len], 0x40E7u);
    put32(&g_code[g_len + 2u], (STOP_WORD << 16) | 0x2700u);
    handlers();

    build(&g_interp);
    build(&g_jit);
    finished = fz_pair(&g_target, &g_interp.run, &g_jit.run);
    compare_notes();
    if (finished) {
        compare();
    }
    return 0;
}
