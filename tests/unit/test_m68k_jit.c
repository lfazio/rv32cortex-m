/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_m68k_jit.c - the 68000's translator against its interpreter.
 *
 * The frontend's claim is that both backends do the same instructions at
 * the same clock periods: the same accesses to devices, the same
 * interrupts before the same instructions. tests/fuzz/fuzz_m68k_jit.c asks
 * it of random programs. Here it is asked of every operation word, and of
 * the cases the translator has code for and a random program seldom comes
 * to: an operand written over in a loop, a deadline at every point of a
 * block, a long word at a page's end.
 *
 * There are two machines, alike but for the backend.
 */

#include "tests.h"

#include "emu/emu_bus.h"
#include "emu/emu_jit.h"
#include "m68k/m68k_code.h"
#include "m68k/m68k_cpu.h"
#include "m68k/m68k_decode.h"
#include "m68k/m68k_ir.h"

#include <string.h>

#if EMU_HAVE_JIT

/*
 *   000000  ROM: the vectors, then a STOP for each, 16 bytes apart
 *   002000  RAM, four pages
 *   006000  a device, which answers the first 256 bytes of its page
 *   007000  RAM that answers the supervisor alone
 *   100000  ROM for programs
 *
 * and nothing else.
 */
#define LOW_SIZE 0x1400u
#define HANDLER(n) (0x400u + 16u * (uint32_t)(n))
#define RAM 0x2000u
#define RAM_SIZE 0x4000u
#define DEV 0x6000u
#define DEV_SIZE 0x1000u
#define DEV_REGS 0x100u
#define DEV_LINE 0x80u /* a write here raises a level */
#define DEV_SOON 0x90u /* ... or brings the deadline this much nearer */
#define DEV_ZERO 0x98u /* a read here is 0, until the first of RAM is not */
#define DEV_COPY 0xA0u /* ... or writes itself into RAM, at COPY_AT */
#define DEV_MAP 0xB0u /* ... or puts other memory at address 0 */
#define DEV_WAITS 0xC0u /* ... or keeps the processor waiting, a read too */
#define COPY_AT (RAM + 0x1802u)
#define OWN 0x7000u
#define OWN_SIZE 0x800u
#define CODE 0x100000u
#define SLOT 32u
#define CODE_SIZE (65536u * SLOT)

#define SSP (RAM + 0x0C00u)
#define USP (RAM + 0x0E00u)

#define STOP 0x4E72u

typedef struct {
    m68k_cpu_t cpu;
    emu_bus_t bus;
    const emu_backend_t *by;
    uint8_t ram[RAM_SIZE];
    uint8_t own[OWN_SIZE];
    uint32_t asked; /* the device's accesses, and what they were */
    uint32_t hash;
    uint32_t irqs;
    bool refuses; /* the device, everything */
} side_t;

static side_t g_i = {.by = &m68k_backend_interp};
static side_t g_j = {.by = &m68k_backend_jit};
static uint8_t g_low[LOW_SIZE];
static uint8_t g_low_other[LOW_SIZE];
static uint8_t g_code[CODE_SIZE];
static uint8_t g_init[RAM_SIZE];

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static uint32_t mix(uint32_t h, uint32_t v)
{
    h = (h ^ v) * 0x01000193u;
    return h ^ (h >> 15);
}

static emu_fault_t dev(side_t *s, uint32_t off, uint32_t size, uint32_t what)
{
    if (off >= DEV_REGS || s->refuses) {
        return EMU_FAULT_LOAD;
    }
    s->asked++;
    s->hash = mix(mix(mix(s->hash, off | (size << 16)), what),
                  (uint32_t)s->cpu.cycles);
    return EMU_FAULT_NONE;
}

static emu_fault_t dev_read(void *ctx, uint32_t off, uint32_t size,
                            uint32_t *out)
{
    side_t *const s = ctx;
    const emu_fault_t f = dev(s, off, size, 0u);

    *out = s->hash & (0xFFFFFFFFu >> (32u - 8u * size));
    if (off == DEV_ZERO) {
        *out = s->ram[0];
    }
    if ((off & ~3u) == DEV_WAITS) {
        s->cpu.cycles += 6u + (s->hash & 0x1Eu);
    }
    return f;
}

static emu_fault_t dev_write(void *ctx, uint32_t off, uint32_t size,
                             uint32_t val)
{
    side_t *const s = ctx;
    const emu_fault_t f = dev(s, off, size, val ^ 0x5A5A0000u);

    if (f == EMU_FAULT_NONE && (off & ~1u) == DEV_LINE) {
        m68k_set_line(&s->cpu, 1u + val % 6u, true);
    }
    if (f == EMU_FAULT_NONE && (off & ~1u) == DEV_SOON) {
        s->cpu.deadline = s->cpu.cycles + (val & 0xFFu);
    }
    if (f == EMU_FAULT_NONE && (off & ~3u) == DEV_WAITS) {
        s->cpu.cycles += 2u + (val & 0x3Eu);
    }
    if (f == EMU_FAULT_NONE && off == DEV_COPY) {
        put16(&s->ram[COPY_AT - RAM], val);
        m68k_code_wrote(&s->cpu, COPY_AT, 2u);
    }
    if (f == EMU_FAULT_NONE && off == DEV_MAP) {
        emu_bus_remove(&s->bus, 0u);
        CHECK(emu_bus_add_rom(&s->bus, "other", 0u, g_low_other, LOW_SIZE));
    }
    return f;
}

static const emu_dev_ops_t k_dev = {.read = dev_read, .write = dev_write};

static emu_fault_t own_read(void *ctx, uint32_t off, uint32_t size,
                            uint32_t *out)
{
    const side_t *const s = ctx;

    if ((s->cpu.sr_sys & M68K_SR_S) == 0u) {
        return EMU_FAULT_LOAD;
    }
    *out = (size == 1u) ? s->own[off]
                        : ((uint32_t)s->own[off] << 8) | s->own[off + 1u];
    return EMU_FAULT_NONE;
}

static emu_fault_t own_write(void *ctx, uint32_t off, uint32_t size, uint32_t v)
{
    side_t *const s = ctx;

    if ((s->cpu.sr_sys & M68K_SR_S) == 0u) {
        return EMU_FAULT_STORE;
    }
    if (size != 1u) {
        s->own[off++] = (uint8_t)(v >> 8);
    }
    s->own[off] = (uint8_t)v;
    return EMU_FAULT_NONE;
}

static const emu_dev_ops_t k_own = {.read = own_read, .write = own_write};

static uint32_t iack(void *ctx, uint32_t level)
{
    side_t *const s = ctx;

    s->irqs++;
    m68k_set_line(&s->cpu, level, false);
    return M68K_VEC_AUTO + level;
}

static uint32_t get(const side_t *s, uint32_t at, uint32_t size)
{
    uint32_t v = 0u;

    for (uint32_t i = 0u; i < size; i++) {
        v = (v << 8) | s->ram[at - RAM + i];
    }
    return v;
}

static void build(side_t *s)
{
    m68k_cpu_t *const c = &s->cpu;

    emu_bus_init(&s->bus);
    CHECK(emu_bus_add_rom(&s->bus, "low", 0u, g_low, LOW_SIZE));
    CHECK(emu_bus_add_ram(&s->bus, "ram", RAM, s->ram, RAM_SIZE));
    CHECK(emu_bus_add_mmio(&s->bus, "dev", DEV, DEV_SIZE, &k_dev, s));
    CHECK(emu_bus_add_mmio(&s->bus, "own", OWN, OWN_SIZE, &k_own, s));
    CHECK(emu_bus_add_rom(&s->bus, "code", CODE, g_code, CODE_SIZE));
    m68k_cpu_init(c, &s->bus);
    c->iack = iack;
    c->iack_ctx = s;
    c->super_host = s->own;
    c->super_base = OWN;
    c->super_size = OWN_SIZE;
}

/* Both machines, with nothing translated and no code but the vectors'. */
static void machines(void)
{
    for (uint32_t v = 0u; v < 256u; v++) {
        put16(&g_low[4u * v], 0u);
        put16(&g_low[4u * v + 2u], HANDLER(v));
        put16(&g_low[HANDLER(v)], STOP);
        put16(&g_low[HANDLER(v) + 2u], 0x2700u);
    }
    for (uint32_t i = 0u; i < CODE_SIZE; i += 4u) {
        put16(&g_code[i], STOP);
        put16(&g_code[i + 2u], 0x2700u);
    }
    for (uint32_t i = 0u; i < RAM_SIZE; i++) {
        g_init[i] = (uint8_t)((i * 0x9E3779B1u) >> 23);
    }
    build(&g_i);
    build(&g_j);
    m68k_code_forget(&g_j.cpu);
    m68k_backend_jit.reset((emu_cpu_t *)(void *)&g_j.cpu);
}

/* A program somewhere in the ROM, or in RAM. */
static void rom_code(uint32_t at, const uint16_t *w, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        put16(&g_code[at - CODE + 2u * i], w[i]);
    }
}

static void ram_code(uint32_t at, const uint16_t *w, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        put16(&g_i.ram[at - RAM + 2u * i], w[i]);
        put16(&g_j.ram[at - RAM + 2u * i], w[i]);
    }
}

/* The supervisor at `pc`, its registers a pattern, its memory as built. */
static void start(uint32_t pc)
{
    side_t *const both[2] = {&g_i, &g_j};

    for (uint32_t k = 0u; k < 2u; k++) {
        side_t *const s = both[k];
        m68k_cpu_t *const c = &s->cpu;

        m68k_cpu_reset(c, pc);
        memcpy(s->ram, g_init, RAM_SIZE);
        memcpy(s->own, g_init, OWN_SIZE);
        s->asked = 0u;
        s->hash = 0x811C9DC5u;
        s->irqs = 0u;
        c->deadline = UINT64_MAX;
        c->timed = false;
        c->bus_round = 0u;
        for (uint32_t i = 0u; i < 8u; i++) {
            c->r[i] = 0x01234567u * (2u * i + 1u);
            c->r[8u + i] = RAM + 0x100u * i;
        }
        c->r[M68K_SP] = SSP;
        c->other_sp = USP;
    }
}

/* `n` units, or until it stops: how many it was. */
static uint32_t go(side_t *s, uint32_t n)
{
    uint32_t done = 0u;

    while (done < n) {
        uint32_t did = 0u;
        const emu_run_reason_t why =
            s->by->run((emu_cpu_t *)(void *)&s->cpu, n - done, &did);

        done += did;
        if (why != EMU_RUN_BUDGET) {
            break;
        }
    }
    return done;
}

static bool same(void)
{
    const m68k_cpu_t *const a = &g_i.cpu;
    const m68k_cpu_t *const b = &g_j.cpu;

    return memcmp(a->r, b->r, sizeof(a->r)) == 0 && a->pc == b->pc &&
           m68k_get_sr(a) == m68k_get_sr(b) && a->other_sp == b->other_sp &&
           a->state == b->state && a->cycles == b->cycles &&
           a->retired == b->retired && g_i.asked == g_j.asked &&
           g_i.hash == g_j.hash && g_i.irqs == g_j.irqs &&
           memcmp(g_i.ram, g_j.ram, RAM_SIZE) == 0 &&
           memcmp(g_i.own, g_j.own, OWN_SIZE) == 0;
}

static void show(const char *what, uint32_t n)
{
    const m68k_cpu_t *const a = &g_i.cpu;
    const m68k_cpu_t *const b = &g_j.cpu;

    printf("  %s %04x: interpreted, then translated\n", what, (unsigned)n);
    for (uint32_t i = 0u; i < M68K_NREGS; i++) {
        if (a->r[i] != b->r[i]) {
            printf("    r%u %08x %08x\n", (unsigned)i, (unsigned)a->r[i],
                   (unsigned)b->r[i]);
        }
    }
    printf("    pc %06x %06x sr %04x %04x periods %u %u retired %u %u "
           "asked %u %u hash %08x %08x irqs %u %u\n",
           (unsigned)a->pc, (unsigned)b->pc, (unsigned)m68k_get_sr(a),
           (unsigned)m68k_get_sr(b), (unsigned)a->cycles, (unsigned)b->cycles,
           (unsigned)a->retired, (unsigned)b->retired, (unsigned)g_i.asked,
           (unsigned)g_j.asked, (unsigned)g_i.hash, (unsigned)g_j.hash,
           (unsigned)g_i.irqs, (unsigned)g_j.irqs);
}

/* Run both to a stop, `n` units at most, and hold them to each other. */
static void both(const char *what, uint32_t n)
{
    const uint32_t units = go(&g_i, n);

    CHECK_EQ(go(&g_j, n), units);
    CHECK_EQ(g_i.cpu.state, EMU_STATE_WFI); /* or it is no comparison */
    CHECK(same());
    if (!same()) {
        show(what, 0u);
    }
}

/* ------------------------------------------------------------------ */
/* Every operation word                                                */
/* ------------------------------------------------------------------ */

/*
 * Once with its operands in memory, once in a device, once where some of
 * it is at the edge of one and some addresses are odd, and once with
 * counts that are 0 and displacements that go back. The extension words are
 * such that an absolute address is somewhere too.
 *
 * SR is stored after it: a STOP writes over the flags, and without the
 * store this test passed with those of every MULU and MOVEQ left out.
 */
#define SR_AT (RAM + RAM_SIZE - 2u)

typedef struct {
    const char *what;
    uint32_t a; /* A0 to A6 are this and `by` more each time */
    uint32_t by;
    uint32_t d; /* and the data registers, which are indices and counts */
    uint16_t ext[4];
    bool irq;
} round_t;

static const round_t k_rounds[] = {
    {"memory",
     RAM + 0x800u,
     0x40u,
     3u,
     {0x0000u, 0x2A10u, 0x0000u, 0x2A20u},
     false},
    {"device",
     DEV + 0x20u,
     0x08u,
     2u,
     {0x0000u, 0x6010u, 0x0000u, 0x6018u},
     false},
    {"interrupts",
     DEV + DEV_LINE - 8u,
     0x04u,
     4u,
     {0x6080u, 0x6080u, 0x6080u, 0x6080u},
     true},
    {"edges",
     DEV - 5u,
     0x03u,
     0xFFFFFFFEu,
     {0x0003u, 0x7001u, 0x0007u, 0x5FFEu},
     false},
    {"back",
     RAM + 0x800u,
     0x40u,
     0u,
     {0xFFC0u, 0xFFE0u, 0xFFC2u, 0xFFE2u},
     false},
};

/* What is the interpreter's, called from a block: of ROXL and ROXR the
 * counts that are not 1, of a branch an odd displacement, of DBcc the one
 * that never counts. */
static const uint8_t k_steps[] = {
    M68K_OP_ILLEGAL,      M68K_OP_LINE_A,       M68K_OP_LINE_F,
    M68K_OP_MOVEP_TO_MEM, M68K_OP_MOVEP_TO_REG, M68K_OP_DIVU,
    M68K_OP_DIVS,         M68K_OP_ABCD,         M68K_OP_SBCD,
    M68K_OP_NBCD,         M68K_OP_ROXL,         M68K_OP_ROXR,
    M68K_OP_BCC,          M68K_OP_BRA,          M68K_OP_BSR,
    M68K_OP_DBCC,         M68K_OP_RTR,          M68K_OP_RTE,
    M68K_OP_CHK,          M68K_OP_TRAP,         M68K_OP_TRAPV,
    M68K_OP_MOVE_TO_CCR,  M68K_OP_MOVE_TO_SR,   M68K_OP_MOVE_FROM_SR,
    M68K_OP_ANDI_CCR,     M68K_OP_ORI_CCR,      M68K_OP_EORI_CCR,
    M68K_OP_ANDI_SR,      M68K_OP_ORI_SR,       M68K_OP_EORI_SR,
    M68K_OP_STOP,         M68K_OP_RESET,
};

typedef struct {
    uint32_t tried;
    uint32_t stopped; /* where they could be compared  */
    uint32_t asked; /* the device was                */
    uint32_t given_up; /* by a block, with no exception to show for it */
} seen_t;

/* An instruction in its own slot of the ROM, then the store and a STOP. */
static void place(uint32_t w, const m68k_insn_t *d, const uint16_t ext[4])
{
    uint8_t *const p = &g_code[w * SLOT];

    put16(p, w);
    for (uint32_t i = 1u; i < d->words; i++) {
        put16(p + 2u * i, ext[i - 1u]);
    }
    put16(p + 2u * d->words, 0x40F9u); /* movew %sr,SR_AT */
    put16(p + 2u * d->words + 2u, SR_AT >> 16);
    put16(p + 2u * d->words + 4u, SR_AT & 0xFFFFu);
    put16(p + 2u * d->words + 6u, STOP);
    put16(p + 2u * d->words + 8u, 0x2700u);
}

static seen_t every_word(const round_t *r)
{
    seen_t n = {0};
    uint32_t wrong = 0u;

    machines();
    for (uint32_t w = 0u; w < 0x10000u; w++) {
        m68k_insn_t d;

        m68k_decode((uint16_t)w, &d);
        place(w, &d, r->ext);
    }
    for (uint32_t w = 0u; w < 0x10000u; w++) {
        side_t *const at[2] = {&g_i, &g_j};
        const uint64_t whole = m68k_ir_get_stats()->whole;
        m68k_insn_t d;

        m68k_decode((uint16_t)w, &d);
        if ((d.op == (uint8_t)M68K_OP_ILLEGAL ||
             d.op == (uint8_t)M68K_OP_LINE_A ||
             d.op == (uint8_t)M68K_OP_LINE_F) &&
            (w & 0x3Fu) != 0u) {
            continue; /* a few will do */
        }
        start(CODE + w * SLOT);
        for (uint32_t k = 0u; k < 2u; k++) {
            m68k_cpu_t *const c = &at[k]->cpu;

            for (uint32_t i = 0u; i < 8u; i++) {
                c->r[i] = r->d * (i + 1u) + (i << 16);
            }
            for (uint32_t i = 0u; i < 7u; i++) {
                c->r[8u + i] = r->a + r->by * i;
            }
            m68k_set_ccr(c, w & 0x1Fu);
            if (r->irq) {
                c->sr_sys = M68K_SR_S;
            }
        }
        (void)go(&g_i, 64u);
        (void)go(&g_j, 64u);
        n.tried++;
        n.asked += (g_i.asked != 0u) ? 1u : 0u;
        if (m68k_ir_get_stats()->whole != whole && g_i.cpu.pc >= LOW_SIZE) {
            n.given_up++;
        }
        if (g_i.cpu.state != EMU_STATE_WFI || g_j.cpu.state != EMU_STATE_WFI) {
            continue; /* a branch to itself */
        }
        n.stopped++;
        if (!same() && ++wrong <= 3u) {
            show(r->what, w);
        }
    }
    CHECK_EQ(wrong, 0u);
    return n;
}

static void test_every_word(void)
{
    for (uint32_t i = 0u; i < sizeof(k_rounds) / sizeof(k_rounds[0]); i++) {
        const m68k_ir_stats_t before = *m68k_ir_get_stats();
        const seen_t n = every_word(&k_rounds[i]);

        /* there are 46,083 instructions, and most have a lowering */
        CHECK(n.tried > 40000u);
        CHECK(n.stopped > n.tried - 600u);
        CHECK(m68k_ir_get_stats()->native - before.native > 40000u);
        if (k_rounds[i].a >= DEV - 8u) {
            CHECK(n.asked > 12000u);
            CHECK(m68k_ir_get_stats()->asked - before.asked > 15000u);
            /* most of them the long words a device has low half first */
            CHECK(n.given_up < 4500u);
            continue;
        }
        /* Whatever a block is not sure of is the interpreter's to do, and
         * right: a mistake here may show in nothing but the time. What is
         * written over is the stack, which a JMP had run as a program. */
        CHECK_EQ(m68k_ir_get_stats()->asked - before.asked, 0u);
        CHECK(n.given_up <= 4u);
        for (uint32_t op = 0u; op < (uint32_t)M68K_OP_COUNT; op++) {
            const uint32_t stepped =
                m68k_ir_get_stats()->helper_by_op[op] - before.helper_by_op[op];

            CHECK(stepped == 0u ||
                  memchr(k_steps, (int)op, sizeof(k_steps)) != NULL);
            CHECK(op != (uint32_t)M68K_OP_ROXL || stepped == 360u);
            CHECK(op != (uint32_t)M68K_OP_BCC || stepped < 2000u);
            CHECK(op != (uint32_t)M68K_OP_BSR || stepped < 200u);
            CHECK(op != (uint32_t)M68K_OP_BRA || stepped < 200u);
        }
    }
}

/*
 * And the ones that work on a register, on memory or on both, given what
 * their results turn on: every pair of these, with X and without. Above,
 * the registers are small, for being counts and indices too, and X is a
 * bit of the word: it was never set in an ADDX.
 */
static void test_values(void)
{
    static const uint32_t k_val[] = {
        0x00000000u, 0x00000001u, 0x0000007Fu, 0x12340080u, 0x000000FFu,
        0x43217FFFu, 0x00008000u, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu,
    };
    static const uint16_t k_ext[4] = {0x8080u, 0x00FFu, 0x8080u, 0x00FFu};
    static const uint8_t k_goes[] = {
        M68K_OP_BCC,  M68K_OP_BRA,     M68K_OP_BSR,    M68K_OP_DBCC,
        M68K_OP_JMP,  M68K_OP_JSR,     M68K_OP_RTS,    M68K_OP_RTR,
        M68K_OP_RTE,  M68K_OP_TRAP,    M68K_OP_STOP,   M68K_OP_RESET,
        M68K_OP_LINK, M68K_OP_ILLEGAL, M68K_OP_LINE_A, M68K_OP_LINE_F,
    };
    const uint32_t a0 = RAM + 0x800u;
    const uint32_t a1 = RAM + 0x900u;
    uint32_t words = 0u;
    uint32_t wrong = 0u;

    machines();
    for (uint32_t w = 0u; w < 0x10000u; w++) {
        const uint32_t line = w >> 12;
        const uint32_t mode = (w >> 3) & 7u;
        m68k_insn_t d;

        m68k_decode((uint16_t)w, &d);
        /* one register each, but where those bits are the operation; and
         * the line of shifts has theirs where the mode is */
        if ((w & 7u) != 0u || (mode > 4u && line != 0xEu) ||
            (line != 0u && line != 4u && ((w >> 9) & 7u) != 1u) ||
            memchr(k_goes, d.op, sizeof(k_goes)) != NULL) {
            continue;
        }
        words++;
        place(w, &d, k_ext);
        for (uint32_t i = 0u; i < 200u; i++) {
            const uint32_t x = k_val[i % 10u];
            const uint32_t y = k_val[i / 10u % 10u];

            start(CODE + w * SLOT);
            for (uint32_t k = 0u; k < 2u; k++) {
                side_t *const s = (k == 0u) ? &g_i : &g_j;

                /* on both sides of the address: one form counts down */
                for (uint32_t j = 0u; j < 2u; j++) {
                    put16(&s->ram[a0 - RAM - 4u + 4u * j], x >> 16);
                    put16(&s->ram[a0 - RAM - 2u + 4u * j], x);
                    put16(&s->ram[a1 - RAM - 4u + 4u * j], y >> 16);
                    put16(&s->ram[a1 - RAM - 2u + 4u * j], y);
                }
                s->cpu.r[0] = x;
                s->cpu.r[1] = y;
                s->cpu.r[8] = a0;
                s->cpu.r[9] = a1;
                m68k_set_ccr(&s->cpu, (i >= 100u) ? 0x1Fu : 0u);
                (void)go(s, 10u);
            }
            if (!same() && ++wrong <= 3u) {
                show("values", w);
                printf("    of %08x and %08x\n", (unsigned)x, (unsigned)y);
            }
        }
    }
    CHECK_EQ(wrong, 0u);
    CHECK(words > 500u);
}

/* An index is a register or its low half with a sign, and a displacement
 * that is odd is one bit away from the bit that says which. */
static void test_index(void)
{
    static const uint16_t k[] = {
        0x43F0u, 0x1003u, /* leal %a0@(3,%d1:w),%a1  */
        0x45F0u, 0x1803u, /* leal %a0@(3,%d1:l),%a2  */
        0x47F0u, 0xC0FDu, /* leal %a0@(-3,%a4:w),%a3 */
        0x4BF0u, 0xC8FDu, /* leal %a0@(-3,%a4:l),%a5 */
        STOP,    0x2700u,
    };

    machines();
    rom_code(CODE, k, 10u);
    start(CODE);
    g_i.cpu.r[8] = g_j.cpu.r[8] = 0x2000u;
    g_i.cpu.r[1] = g_j.cpu.r[1] = 0x0012FFF0u;
    g_i.cpu.r[12] = g_j.cpu.r[12] = 0x00348000u;
    both("an index", 100u);
    CHECK_EQ(g_j.cpu.r[9], 0x1FF3u);
    CHECK_EQ(g_j.cpu.r[10], 0x131FF3u);
    CHECK_EQ(g_j.cpu.r[11], 0xFFFF9FFDu);
    CHECK_EQ(g_j.cpu.r[13], 0x349FFDu);
}

/* A shift by a register: every count, and from the 32nd on what is left is
 * not what the host's own shift leaves. */
static void test_shift_counts(void)
{
    static const uint32_t k_val[] = {0x80000001u, 0x7FFF8000u, 0x55AAC37Fu,
                                     0xFFFFFFFFu};

    machines();
    for (uint32_t how = 0u; how < 24u; how++) {
        /* kind, left or right, and size: %d1,%d0 */
        const uint16_t k[] = {
            (uint16_t)(0xE220u | ((how & 3u) << 3) | ((how & 4u) << 6) |
                       ((how >> 3) << 6)),
            0x40F9u,
            SR_AT >> 16,
            SR_AT & 0xFFFFu,
            STOP,
            0x2700u,
        };

        rom_code(CODE + how * SLOT, k, 6u);
        for (uint32_t i = 0u; i < 4u * 2u * 66u; i++) {
            start(CODE + how * SLOT);
            g_i.cpu.r[0] = g_j.cpu.r[0] = k_val[i & 3u];
            g_i.cpu.r[1] = g_j.cpu.r[1] = 0xABCDEF00u + (i >> 3);
            m68k_set_ccr(&g_i.cpu, ((i & 4u) != 0u) ? 0x1Fu : 0u);
            m68k_set_ccr(&g_j.cpu, ((i & 4u) != 0u) ? 0x1Fu : 0u);
            (void)go(&g_i, 10u);
            (void)go(&g_j, 10u);
            CHECK(same());
            if (!same()) {
                show("a shift", (how << 8) | (i >> 3));
                return;
            }
        }
    }
}

/* BCHG, BCLR and BSET of a register, by an immediate: every bit number,
 * whose value is two of the periods, and those past the 31st. */
static void test_bit_numbers(void)
{
    static const uint8_t k_least[4] = {10u, 10u, 12u, 10u}; /* btst bchg bclr bset */

    machines();
    for (uint32_t i = 0u; i < 4u * 64u; i++) {
        const uint16_t k[] = {
            (uint16_t)(0x0800u | ((i >> 6) << 6)), (uint16_t)(i & 63u), STOP, 0x2700u};

        rom_code(CODE + i * SLOT, k, 4u);
        start(CODE + i * SLOT);
        both("a bit", 10u);
        CHECK_EQ(g_i.cpu.cycles, /* and STOP's 4 */
                 4u + k_least[i >> 6] + ((i < 64u) ? 0u : ((i >> 3) & 2u)));
    }
}

/* A return to an odd address, which is what was on the stack. */
static void test_odd_return(void)
{
    static const uint16_t k[] = {
        0x5281u, /* addql #1,%d1 */
        0x4E75u, /* rts          */
    };

    machines();
    rom_code(CODE, k, 2u);
    for (uint32_t odd = 0u; odd < 2u; odd++) {
        start(CODE);
        for (uint32_t i = 0u; i < 2u; i++) {
            side_t *const s = (i == 0u) ? &g_i : &g_j;

            put16(&s->ram[SSP - RAM], CODE >> 16);
            put16(&s->ram[SSP - RAM + 2u], 0x100u + odd);
        }
        both("a return", 10u);
        CHECK_EQ(g_j.cpu.pc, (odd != 0u) ? HANDLER(M68K_VEC_ADDRESS_ERROR) + 4u
                                         : CODE + 0x104u);
    }
}

/* A pc past the bus's 24 bits is the same code by another name, and a
 * store to it would not find a block of that name. */
static void test_long_pc(void)
{
    static const uint16_t k[] = {0x5281u, 0x5281u, STOP, 0x2700u};

    machines();
    rom_code(CODE, k, 4u);
    start(0xAB000000u + CODE);
    both("a pc with something above", 10u);
    CHECK_EQ(g_j.cpu.r[1], 0x01234567u * 3u + 2u);
}

/* An instruction whose second word is past the end of its memory: here
 * that is the device's, and so the interpreter's to ask for. */
static void test_end_of_memory(void)
{
    static const uint16_t k[] = {0x5281u, 0x303Cu /* movew #.,%d0 */};

    machines();
    start(RAM + RAM_SIZE - 4u);
    ram_code(RAM + RAM_SIZE - 4u, k, 2u);
    g_i.refuses = g_j.refuses = true;
    both("an instruction half in memory", 10u);
    g_i.refuses = g_j.refuses = false;
    CHECK_EQ(g_j.cpu.pc, HANDLER(M68K_VEC_BUS_ERROR) + 4u);
}

/* ------------------------------------------------------------------ */
/* What a device's answer brings about                                 */
/* ------------------------------------------------------------------ */

/* An interrupt raised by the first of two accesses comes after the
 * instruction, and the device is asked for each once. */
static void test_device_interrupts(void)
{
    static const uint16_t k[] = {
        0x4E71u, /* nop                                  */
        0x20C0u, /* movel %d0,%a0@+: raises, then more   */
        0x5281u, /* addql #1,%d1                         */
        0x5281u, STOP, 0x2700u,
    };

    machines();
    rom_code(CODE, k, 6u);
    start(CODE);
    g_i.cpu.sr_sys = g_j.cpu.sr_sys = M68K_SR_S;
    g_i.cpu.r[8] = g_j.cpu.r[8] = DEV + DEV_LINE;
    g_i.cpu.r[0] = g_j.cpu.r[0] = 0x00010002u;
    both("a line raised in a long word's first half", 100u);
    CHECK_EQ(g_j.asked, 2u);
    CHECK_EQ(g_j.irqs, 1u);
    CHECK_EQ(g_j.cpu.r[8], DEV + DEV_LINE + 4u); /* it was finished */
    CHECK_EQ(g_j.cpu.r[1], g_i.cpu.r[1]);
}

/* What a block gave the interpreter is given once: the next instruction
 * that writes the same register writes it. */
static void test_device_told_twice(void)
{
    static const uint16_t k[] = {
        0x2080u, /* movel %d0,%a0@: the deadline moved, so stopped */
        0x4250u, /* clrw %a0@: the interpreter's own: it reads too */
        0x30BCu, 0x0000u, /* movew #0,%a0@                                  */
        0x0188u, 0x0000u, /* movepw %d0,%a0@(0): so is this                 */
        STOP,    0x2700u,
    };

    machines();
    rom_code(CODE, k, 8u);
    start(CODE);
    g_i.cpu.r[0] = g_j.cpu.r[0] = 0u;
    g_i.cpu.r[8] = g_j.cpu.r[8] = DEV + DEV_SOON;
    both("a register written again", 100u);
    CHECK_EQ(g_j.asked, 7u);
}

/* A long word half in RAM and half in the device, and then a store that is
 * refused: the interpreter does the instruction again, but for the device's
 * half -- though RAM's, which the bus had to look for the first time, it
 * finds without asking. */
static void test_device_half(void)
{
    static const uint16_t k[] = {
        0x2298u, /* movel %a0@+,%a1@ */
        STOP,
        0x2700u,
    };

    machines();
    rom_code(CODE, k, 3u);
    start(CODE);
    g_i.cpu.r[8] = g_j.cpu.r[8] = DEV - 2u;
    g_i.cpu.r[9] = g_j.cpu.r[9] = 0x40000u; /* nothing is there */
    both("a long word half in a device", 100u);
    CHECK_EQ(g_j.asked, 1u);
    CHECK_EQ(g_j.cpu.pc, HANDLER(M68K_VEC_BUS_ERROR) + 4u);
}

/* A device that writes over the block that asked it, as a disk's does. */
static void test_device_writes_code(void)
{
    static const uint16_t k[] = {
        0x3080u, /* movew %d0,%a0@: COPY_AT is the next */
        0x5281u, /* addql #1,%d1                        */
        0x5281u, 0xC142u, /* exg %d0,%d2                         */
        0x51CFu, 0xFFF6u, /* dbf %d7,k                           */
        STOP,    0x2700u,
    };

    machines();
    start(COPY_AT - 2u);
    ram_code(COPY_AT - 2u, k, 8u);
    g_i.cpu.r[8] = g_j.cpu.r[8] = DEV + DEV_COPY;
    g_i.cpu.r[0] = g_j.cpu.r[0] = 0x5483u; /* addql #2,%d3 */
    g_i.cpu.r[2] = g_j.cpu.r[2] = 0x5881u; /* addql #4,%d1 */
    g_i.cpu.r[7] = g_j.cpu.r[7] = 9u;
    both("a device writing the next instruction", 1000u);
    CHECK_EQ(g_j.cpu.r[1], 0x01234567u * 3u + 10u + 5u * 4u);
    CHECK_EQ(g_j.cpu.r[3], 0x01234567u * 7u + 5u * 2u);
}

/* A device that changes what is mapped where: seen by the block's next
 * instruction, though the one before it was in that page. */
static void test_device_maps(void)
{
    static const uint16_t k[] = {
        0x2210u, /* movel %a0@,%d1 */
        0x2410u, /* movel %a0@,%d2 */
        0x3280u, /* movew %d0,%a1@ */
        0xD290u, /* addl %a0@,%d1  */
        0xD490u, /* addl %a0@,%d2  */
        STOP,    0x2700u,
    };

    machines();
    memcpy(g_low_other, g_low, LOW_SIZE);
    put16(&g_low[0x200u], 0x1111u);
    put16(&g_low_other[0x200u], 0x2222u);
    /* in RAM: only then is the page in the table */
    start(RAM + 0x1800u);
    ram_code(RAM + 0x1800u, k, 7u);
    g_i.cpu.r[8] = g_j.cpu.r[8] = 0x200u;
    g_i.cpu.r[9] = g_j.cpu.r[9] = DEV + DEV_MAP;
    both("other memory in the same place", 100u);
    CHECK_EQ(g_j.cpu.r[1] >> 16, 0x3333u);
    CHECK_EQ(g_j.cpu.r[2] >> 16, 0x3333u);
}

/* A register read in a loop leaves neither the block nor the chain. */
static void test_device_polled(void)
{
    static const uint16_t k[] = {
        0x1010u, /* moveb %a0@,%d0       */
        0x0801u, 0x0000u, /* btst #0,%d1          */
        0x0810u, 0x0003u, /* btst #3,%a0@         */
        0x51CFu, 0xFFF4u, /* dbf %d7,.-10         */
        STOP,    0x2700u,
    };
    uint64_t whole;
    uint64_t asked;

    machines();
    rom_code(CODE, k, 9u);
    start(CODE);
    g_i.cpu.r[8] = g_j.cpu.r[8] = DEV + 4u;
    g_i.cpu.r[7] = g_j.cpu.r[7] = 999u;
    whole = m68k_ir_get_stats()->whole;
    asked = m68k_ir_get_stats()->asked;
    both("a register polled", 10000u);
    CHECK_EQ(g_j.asked, 2000u);
    /* the first time round is another block, and ends early */
    CHECK(m68k_ir_get_stats()->asked - asked > 1900u);
    CHECK_EQ(m68k_ir_get_stats()->whole - whole, 0u);
}

/* The supervisor's memory, from one block, by each mode in turn: the
 * user's access is a bus error, whatever the supervisor's was. */
static void test_supervisors_memory(void)
{
    static const uint16_t k[] = {
        0x2010u, /* movel %a0@,%d0       */
        0x5280u, /* addql #1,%d0         */
        0x2080u, /* movel %d0,%a0@       */
        0x51CFu, 0xFFF8u, /* dbf %d7,.-6          */
        STOP,    0x2700u,
    };

    machines();
    rom_code(CODE, k, 7u);
    for (uint32_t user = 0u; user < 2u; user++) {
        const uint64_t whole = m68k_ir_get_stats()->whole;

        start(CODE);
        if (user != 0u) {
            m68k_set_sr(&g_i.cpu, 0u);
            m68k_set_sr(&g_j.cpu, 0u);
        }
        g_i.cpu.r[8] = g_j.cpu.r[8] = OWN + 0x10u;
        g_i.cpu.r[7] = g_j.cpu.r[7] = 9u;
        both("the supervisor's memory", 1000u);
        CHECK_EQ(g_j.cpu.pc,
                 (user != 0u) ? HANDLER(M68K_VEC_BUS_ERROR) + 4u : CODE + 14u);
        CHECK_EQ(m68k_ir_get_stats()->whole - whole, user);
    }
    start(CODE); /* half of it past the end: nothing is there */
    g_i.cpu.r[8] = g_j.cpu.r[8] = OWN + OWN_SIZE - 2u;
    both("the end of the supervisor's memory", 1000u);
    CHECK_EQ(g_j.cpu.pc, HANDLER(M68K_VEC_BUS_ERROR) + 4u);
}

/* ------------------------------------------------------------------ */
/* Code that is written over                                           */
/* ------------------------------------------------------------------ */

/*
 * A loop that moves one of its own operands on, as the 68000's fastest
 * copies and every sample player do. It is the same loop for each kind of
 * operand: what differs is the instruction and which of its words moves.
 */
static void test_operand_rewritten(void)
{
    static const struct {
        const char *what;
        uint32_t n;
        uint16_t w[4];
        uint32_t word; /* the one that moves on */
        bool steps; /* the interpreter's: it is not an operand alone */
    } k[] = {
        {"addl #n,%d0", 3u, {0xD0BCu, 0x1234u, 0x5678u}, 2u, false},
        {"addl #n,%d0, its high half",
         3u,
         {0xD0BCu, 0x1234u, 0x5678u},
         1u,
         false},
        {"addw #n,%d0", 2u, {0xD07Cu, 0x1234u}, 1u, false},
        {"addib #n,%d0", 2u, {0x0600u, 0x0012u}, 1u, false},
        {"movew #n,%a1@", 2u, {0x32BCu, 0x1234u}, 1u, false},
        {"movel n.l,%d0", 3u, {0x2039u, 0x0000u, 0x2800u}, 2u, false},
        {"addw n.w,%d0", 2u, {0xD078u, 0x2800u}, 1u, false},
        {"movew %a2@(n),%d0", 2u, {0x302Au, 0x0010u}, 1u, false},
        {"movew #7,%a1@(n)", 3u, {0x337Cu, 0x0007u, 0x0010u}, 2u, false},
        {"movew #n,%a1@(16)", 3u, {0x337Cu, 0x0007u, 0x0010u}, 1u, false},
        {"movel n.l,%a1@(16)",
         4u,
         {0x2379u, 0x0000u, 0x2800u, 0x0010u},
         2u,
         false},
        {"leal n.l,%a3", 3u, {0x47F9u, 0x0000u, 0x2800u}, 2u, false},
        {"movew %a2@(n,%d1:w),%d0", 2u, {0x3032u, 0x1010u}, 1u, true},
        {"moveml n,%a1@", 2u, {0x48D1u, 0x0001u}, 1u, true},
        {"btst #n,%d1", 2u, {0x0801u, 0x0001u}, 1u, true},
        {"moveq #n,%d0", 1u, {0x7010u}, 0u, true},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const uint32_t at = RAM + 0x1800u;
        const uint32_t moved = at + 2u * k[i].word;
        const uint32_t end = at + 2u * k[i].n;
        const uint16_t loop[] = {
            0xDA80u, /* addl %d0,%d5   */
            0x5478u, (uint16_t)moved, /* addqw #2,moved */
            0x51CFu, (uint16_t)(at - (end + 8u)), /* dbf %d7,at */
            STOP,    0x2700u,
        };
        uint64_t steps;
        uint64_t whole;

        machines();
        start(at);
        ram_code(at, k[i].w, k[i].n);
        ram_code(end, loop, 7u);
        g_i.cpu.r[7] = g_j.cpu.r[7] = 99u;
        g_i.cpu.r[1] = g_j.cpu.r[1] = 4u;
        g_i.cpu.r[9] = g_j.cpu.r[9] = RAM + 0x3000u;
        steps = m68k_ir_get_stats()->steps;
        whole = m68k_ir_get_stats()->whole;
        both(k[i].what, 5000u);
        CHECK_EQ(get(&g_j, moved, 2u), (k[i].w[k[i].word] + 200u) & 0xFFFFu);
        steps = m68k_ir_get_stats()->steps - steps;
        /* a store into a translation, each time there still is one */
        whole = m68k_ir_get_stats()->whole - whole;
        CHECK_EQ(whole, 4u);
#if M68K_DTLB
        /* One for the STOP. As a board marks code the first word is in the
         * operand's line, and all of these are the interpreter's. */
        CHECK(k[i].steps ? steps > 60u : steps < 8u);
#else
        CHECK(steps > 60u);
#endif
    }
}

/* A block writes over what comes after in it, near and far. */
static void test_writes_ahead(void)
{
    for (uint32_t ahead = 0u; ahead < 12u; ahead++) {
        const uint32_t at = RAM + 0x1000u;
        uint16_t w[17];

        w[0] = 0x3080u; /* movew %d0,%a0@ */
        for (uint32_t i = 1u; i < 13u; i++) {
            w[i] = 0x5281u; /* addql #1,%d1 */
        }
        w[13] = 0x51CFu; /* dbf %d7,at */
        w[14] = (uint16_t)(0u - 28u);
        w[15] = STOP;
        w[16] = 0x2700u;
        machines();
        start(at);
        ram_code(at, w, 17u);
        g_i.cpu.r[0] = g_j.cpu.r[0] = 0x5482u; /* addql #2,%d2 */
        g_i.cpu.r[8] = g_j.cpu.r[8] = at + 2u + 2u * ahead;
        g_i.cpu.r[7] = g_j.cpu.r[7] = 3u;
        both("an instruction written ahead", 1000u);
        /* the next one has been fetched, and runs as it was the first time */
        CHECK_EQ(g_j.cpu.r[2], 0x01234567u * 5u + ((ahead == 0u) ? 6u : 8u));
    }
}

/*
 * The two words after a store, some of which the 68000 has fetched before it:
 * which, for each kind of store, is SingleStepTests' order of the accesses.
 * They run once as they were, and every time after as they are.
 *
 * What is written over is ADDQ.L #k,Dk, k one to five, and what comes of a
 * store is another of them, or adds a register to itself: a model of so
 * little says what the registers are to be.
 */
typedef enum { H_PUT, H_ADD, H_TAS, H_MOVEP } held_kind_t;

typedef struct {
    const char *what;
    uint16_t w[3];
    uint32_t n;
    held_kind_t kind;
    uint32_t bytes; /* that it stores */
    uint32_t v;
    bool down; /* its address register is left there, and starts past it */
    uint32_t has; /* a bit a word: fetched when it stores */
} held_t;

static void held_store(const held_t *f, uint8_t *p)
{
    uint32_t v = f->v;

    switch (f->kind) {
    case H_TAS:
        p[0] |= 0x80u;
        break;
    case H_MOVEP:
        p[0] = (uint8_t)(v >> 8);
        p[2] = (uint8_t)v;
        break;
    case H_ADD:
        for (uint32_t i = f->bytes; i-- > 0u;) {
            v += p[i];
            p[i] = (uint8_t)v;
            v >>= 8;
        }
        break;
    case H_PUT:
    default:
        for (uint32_t i = 0u; i < f->bytes; i++) { /* 8: twice the same */
            p[i] = (uint8_t)(v >> (8u * ((f->bytes - 1u - i) & 3u)));
        }
        break;
    }
}

static void held_run(uint32_t r[8], uint32_t w)
{
    if (w == 0xD281u) { /* addl %d1,%d1 */
        r[1] *= 2u;
    } else { /* addql #k,%dn */
        CHECK_EQ(w & 0xF1F8u, 0x5080u);
        r[w & 7u] += (w >> 9) & 7u;
    }
}

#define LONG_2 0x54825482u /* two of addql #2,%d2 */
static void test_words_held(void)
{
    static const held_t k[] = {
        {"moveb %d0,%a0@", {0x1080u}, 1u, H_PUT, 1u, 0x82u, false, 1u},
        {"movew %d0,%a0@", {0x3080u}, 1u, H_PUT, 2u, 0x5482u, false, 1u},
        {"movel %d0,%a0@", {0x2080u}, 1u, H_PUT, 4u, LONG_2, false, 1u},
        {"movew %d0,%a0@-", {0x3100u}, 1u, H_PUT, 2u, 0x5482u, true, 3u},
        {"movel %d0,%a0@-", {0x2100u}, 1u, H_PUT, 4u, LONG_2, true, 3u},
        {"movew %d0,n.l", {0x33C0u, 0u, 1u}, 3u, H_PUT, 2u, 0x5482u, false, 1u},
        {"movew %a4@,n.l", {0x33D4u, 0u, 1u}, 3u, H_PUT, 2u, 0x5482u, false, 0u},
        {"movel %a4@,n.l", {0x23D4u, 0u, 1u}, 3u, H_PUT, 4u, LONG_2, false, 0u},
        {"movew #n,%a0@", {0x30BCu, 0x5482u}, 2u, H_PUT, 2u, 0x5482u, false, 1u},
        {"addw %d0,%a0@", {0xD150u}, 1u, H_ADD, 2u, 0x0201u, false, 3u},
        {"addl %d0,%a0@", {0xD190u}, 1u, H_ADD, 4u, 0x02010201u, false, 3u},
        {"addqb #1,%a0@", {0x5210u}, 1u, H_ADD, 1u, 1u, false, 3u},
        {"addxl %a2@-,%a0@-", {0xD18Au}, 1u, H_ADD, 4u, 0x02010201u, true, 3u},
        {"tas %a0@", {0x4AD0u}, 1u, H_TAS, 1u, 0u, false, 1u},
        {"moveml %d0/%d6,%a0@", {0x48D0u, 0x0041u}, 2u, H_PUT, 8u, LONG_2, false, 1u},
        {"movepw %d0,%a0@(0)", {0x0188u, 0u}, 2u, H_MOVEP, 1u, 0x5454u, false, 1u},
        {"pea %a4@", {0x4854u}, 1u, H_PUT, 4u, LONG_2, true, 3u},
        {"pea n.l", {0x4879u, 0x5482u, 0x5482u}, 3u, H_PUT, 4u, LONG_2, true, 1u},
        {"link %a6,#0", {0x4E56u, 0u}, 2u, H_PUT, 4u, LONG_2, true, 1u},
    };

    for (uint32_t i = 0u; i < 5u * sizeof(k) / sizeof(k[0]); i++) {
        const held_t *const f = &k[i / 5u];
        const uint32_t byte = i % 5u; /* the first it stores */
        const uint32_t at = RAM + 0x1000u;
        const uint32_t next = at + 8u + 2u * f->n;
        const bool addx = f->w[0] == 0xD18Au;
        uint32_t base = next + byte + (f->down ? f->bytes : 0u);
        uint32_t want[8] = {0u};
        uint8_t mem[16];
        uint16_t w[20];
        uint32_t n = 0u;

        if ((f->bytes != 1u || f->kind == H_MOVEP) && (byte & 1u) != 0u) {
            continue;
        }
        if ((f->kind == H_TAS || f->kind == H_MOVEP) && (byte & 1u) != 0u) {
            continue; /* it has that bit */
        }
        if (f->bytes == 1u && f->kind != H_TAS && f->kind != H_MOVEP &&
            (byte & 1u) == 0u) {
            continue; /* another instruction than those */
        }
        w[n++] = 0x2E4Du; /* movel %a5,%sp */
        w[n++] = 0x2049u; /* moveal %a1,%a0 */
        w[n++] = 0x244Bu; /* moveal %a3,%a2 */
        w[n++] = 0x2C46u; /* moveal %d6,%a6 */
        for (uint32_t j = 0u; j < f->n; j++) {
            w[n++] = f->w[j];
        }
        if (f->w[1] == 0u && f->w[2] == 1u) { /* where, itself */
            w[n - 2u] = (uint16_t)(base >> 16);
            w[n - 1u] = (uint16_t)base;
        }
        for (uint32_t j = 0u; j < 8u; j++) {
            w[n++] = 0x5281u; /* addql #1,%d1 */
            put16(&mem[2u * j], 0x5281u);
        }
        w[n] = 0x51CFu; /* dbf %d7,at */
        w[n + 1u] = (uint16_t)(0u - 2u * (n + 1u));
        w[n + 2u] = STOP;
        w[n + 3u] = 0x2700u;

        for (uint32_t turn = 0u; turn < 5u; turn++) {
            uint8_t was[16];

            memcpy(was, mem, sizeof(was));
            held_store(f, &mem[byte]);
            for (uint32_t j = 0u; j < 8u; j++) {
                /* ADDX stores the low half before it fetches */
                const uint32_t has = (addx && 2u * j >= byte + 2u) ? 1u : f->has;
                const uint8_t *const p =
                    ((has >> j) & 1u) != 0u ? &was[2u * j] : &mem[2u * j];

                held_run(want, ((uint32_t)p[0] << 8) | p[1]);
            }
        }

        machines();
        start(at);
        ram_code(at, w, n + 4u);
        put16(&g_i.ram[0x3000u], 0x5482u);
        put16(&g_j.ram[0x3000u], 0x5482u);
        put16(&g_i.ram[0x3002u], 0x5482u);
        put16(&g_j.ram[0x3002u], 0x5482u);
        for (uint32_t s = 0u; s < 2u; s++) {
            m68k_cpu_t *const c = (s == 0u) ? &g_i.cpu : &g_j.cpu;

            memset(c->r, 0, 6u * sizeof(c->r[0]));
            c->r[0] = f->v;
            c->r[6] = f->v;
            c->r[7] = 4u;
            c->r[9] = base;
            c->r[11] = RAM + 0x3004u;
            c->r[12] = (f->w[0] == 0x4854u) ? f->v : RAM + 0x3000u;
            c->r[13] = f->down ? base : SSP;
            c->r[14] = f->v;
            if (addx) { /* what it adds */
                uint8_t *const p = (s == 0u) ? g_i.ram : g_j.ram;

                put16(&p[0x3000u], f->v >> 16);
                put16(&p[0x3002u], f->v);
            }
        }
        both(f->what, 1000u);
        for (uint32_t r = 1u; r < 6u; r++) {
            CHECK_EQ(g_i.cpu.r[r], want[r]);
        }
        if (memcmp(&g_i.cpu.r[1], &want[1], 20u) != 0) {
            printf("    %s, the byte %u after it\n", f->what, (unsigned)byte);
        }
    }
}

/* The second word after a store, when the first is an instruction that has it
 * fetched again or not, or when an operand of the first is the second. */
static void test_held_past_one(void)
{
    static const struct {
        const char *what;
        uint16_t w;
        bool again; /* the store is seen */
    } k[] = {
        {"nop", 0x4E71u, false},
        {"addql #1,%d1", 0x5281u, false},
        {"beqs, not taken", 0x6702u, false},
        {"movew %d3,%a2@", 0x3483u, false},
        {"jmp %a4@", 0x4ED4u, true},
        {"movew %d3,%ccr", 0x44C3u, true},
        {"movew %d5,%sr", 0x46C5u, true},
        {"rts", 0x4E75u, true},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const uint32_t at = RAM + 0x1000u;
        const uint16_t w[] = {
            0xD150u, /* addw %d0,%a0@ */
            k[i].w,  0x5281u, /* and what it stores over: addql #1,%d1 */
            0x5281u, STOP,    0x2700u,
        };

        machines();
        start(at);
        ram_code(at, w, 6u);
        for (uint32_t s = 0u; s < 2u; s++) {
            m68k_cpu_t *const c = (s == 0u) ? &g_i.cpu : &g_j.cpu;
            uint8_t *const p = (s == 0u) ? g_i.ram : g_j.ram;

            memset(c->r, 0, 7u * sizeof(c->r[0]));
            c->r[0] = 0x0201u;
            c->r[5] = 0x2700u;
            c->r[8] = at + 4u;
            c->r[12] = at + 4u;
            put16(&p[SSP - 4u - RAM], (at + 4u) >> 16);
            put16(&p[SSP - 2u - RAM], at + 4u);
            c->r[M68K_SP] = SSP - 4u;
        }
        both(k[i].what, 100u);
        CHECK_EQ(g_i.cpu.r[2], k[i].again ? 2u : 0u);
        CHECK_EQ(get(&g_i, at + 4u, 2u), 0x5482u);
    }
}

/* The same by the instructions a block hands to the interpreter, which find
 * their block written over when it comes back. */
static void test_step_writes_ahead(void)
{
    static const struct {
        const char *what;
        uint16_t w[2];
        uint32_t n;
    } k[] = {
        /* what is there is 0x5281, addql #1,%d1; decimal 5281 plus 01.. */
        {"movepw %d0,%a0@(0)", {0x0188u, 0x0000u}, 2u},
        {"nbcd %a0@", {0x4810u, 0x4E71u}, 1u},
        {"sbcd %a1@-,%a0@-", {0x8109u, 0x4E71u}, 1u},
        {"abcd %a1@-,%a0@-", {0xC109u, 0x4E71u}, 1u},
        {"roxlw %a0@", {0xE5D0u, 0x4E71u}, 1u},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        for (uint32_t byte = 0u; byte < 8u; byte++) {
            const uint32_t at = RAM + 0x1000u;
            uint16_t w[10];

            for (uint32_t j = 0u; j < 8u; j++) {
                w[j] = 0x5281u; /* addql #1,%d1 */
            }
            w[0] = k[i].w[0];
            if (k[i].n == 2u) {
                w[1] = k[i].w[1];
            }
            w[8] = STOP;
            w[9] = 0x2700u;
            machines();
            start(at);
            ram_code(at, w, 10u);
            /* only an ADDQ's register and its size, if that */
            g_i.cpu.r[0] = g_j.cpu.r[0] = 0x5282u;
            g_i.cpu.r[8] = g_j.cpu.r[8] = at + 4u + byte;
            g_i.cpu.r[9] = g_j.cpu.r[9] = RAM + 0x2001u;
            (void)go(&g_i, 100u);
            (void)go(&g_j, 100u);
            CHECK(same());
            if (!same()) {
                show(k[i].what, byte);
            }
        }
    }
}

/* A routine one of whose operands moves on, and then its first word does:
 * the operand is read as it is and not marked, and the word before it is.
 * It is run once between the last of the one and the first of the other,
 * so that there is a translation to be left behind. */
static void test_opcode_by_an_operand(void)
{
    const uint32_t at = RAM + 0x1800u;
    static const uint16_t f[] = {
        0x0640u,
        0x0001u, /* addiw #1,%d0 */
        0x4E75u, /* rts          */
    };
    static const uint16_t k[] = {
        0x4E90u, /* jsr %a0@              */
        0x5268u, 0x0002u, /* addqw #1,%a0@(2)      */
        0x51CFu, 0xFFF8u, /* dbf %d7,k             */
        0x4E90u, /* jsr %a0@              */
        0x30BCu, 0x0440u, /* movew #subiw's,%a0@   */
        0x4E90u, /* jsr %a0@              */
        STOP,    0x2700u,
    };

    machines();
    rom_code(CODE, k, 11u);
    start(CODE);
    ram_code(at, f, 3u);
    g_i.cpu.r[0] = g_j.cpu.r[0] = 0u;
    g_i.cpu.r[8] = g_j.cpu.r[8] = at;
    g_i.cpu.r[7] = g_j.cpu.r[7] = 9u;
    both("an opcode beside an operand", 5000u);
    /* 1 to 10, then 11 and less 11 */
    CHECK_EQ(g_j.cpu.r[0], 55u);
}

/*
 * A page written before there is code in it, or after: what lets a block
 * store there by itself is taken back when code is found there, and not
 * given while there is some. The store that changes the routine is a long
 * word, whose second half is the routine's first word: in the same page,
 * or from the end of the one before.
 */
static void test_page_before_code(void)
{
    static const uint16_t f[] = {
        0x5281u, /* addql #1,%d1 */
        0x4E75u, /* rts          */
    };
    static const uint16_t k_first = 0x4E95u; /* jsr %a5@ */
    static const uint16_t k_rts = 0x4E75u;
    static const uint16_t k[2][9] = {
        {
            0x2480u, /* movel %d0,%a2@: somewhere in the page */
            0x4E91u, /* jsr %a1@                              */
            0x2683u, /* movel %d3,%a3@: over the routine      */
            0x4E91u,
            0xC744u, /* exg %d3,%d4                    */
            0x51CFu,
            0xFFF4u, /* dbf %d7,k                      */
            STOP,
            0x2700u,
        },
        {0x4E91u, 0x2480u, 0x2683u, 0x4E91u, 0xC744u, 0x51CFu, 0xFFF4u, STOP,
         0x2700u},
    };

    for (uint32_t which = 0u; which < 4u; which++) {
        const uint32_t page = RAM + 0x1000u;
        const uint32_t at = page + (((which & 1u) != 0u) ? 0x1000u : 0x40u);
        const uint32_t other = RAM + 0x3000u;

        machines();
        rom_code(CODE, &k_first, 1u);
        rom_code(CODE + 2u, k[which >> 1], 9u);
        start(CODE);
        ram_code(at, f, 2u);
        /* blocks go by the table of pages once there is code in RAM */
        ram_code(other, &k_rts, 1u);
        g_i.cpu.r[3] = g_j.cpu.r[3] = 0x4E715482u; /* addql #2,%d2 */
        g_i.cpu.r[4] = g_j.cpu.r[4] = 0x4E715281u;
        g_i.cpu.r[9] = g_j.cpu.r[9] = at;
        g_i.cpu.r[10] = g_j.cpu.r[10] = page + 0x800u;
        g_i.cpu.r[11] = g_j.cpu.r[11] = at - 2u;
        g_i.cpu.r[13] = g_j.cpu.r[13] = other;
        g_i.cpu.r[7] = g_j.cpu.r[7] = 9u;
        both("a page written, then run", 1000u);
        CHECK_EQ(g_j.cpu.r[1], 0x01234567u * 3u + 10u);
        CHECK_EQ(g_j.cpu.r[2], 0x01234567u * 5u + 20u);
    }
}

/*
 * Two routines so far apart that a board, whose marks are for less than the
 * address space, has one bit for both. A store over the first takes that
 * back; the second, stored over then, has to be found out all the same.
 */
static void test_same_mark_twice(void)
{
    static uint8_t far_ram[2][0x1000];
    static const uint16_t f[] = {
        0x5281u, /* addql #1,%d1 */
        0x4E75u, /* rts          */
    };
    static const uint16_t k[] = {
        0x4E91u, /* k: jsr %a1@          */
        0x4E92u, /* jsr %a2@             */
        0x3280u, /* movew %d0,%a1@       */
        0x3480u, /* movew %d0,%a2@       */
        0x4E91u, 0x4E92u,
        0x3283u, /* movew %d3,%a1@       */
        0x3483u, /* movew %d3,%a2@       */
        0x51CFu, 0xFFEEu, /* dbf %d7,k   */
        STOP,    0x2700u,
    };
    side_t *const s[2] = {&g_i, &g_j};
    const uint32_t near = RAM + 0x1000u;
    const uint32_t far = near + 0x40000u;

    machines();
    rom_code(CODE, k, 12u);
    start(CODE);
    ram_code(near, f, 2u);
    for (uint32_t i = 0u; i < 2u; i++) {
        m68k_cpu_t *const c = &s[i]->cpu;

        CHECK(emu_bus_add_ram(&s[i]->bus, "far", far, far_ram[i], 0x1000u));
        put16(far_ram[i], f[0]);
        put16(far_ram[i] + 2u, f[1]);
        c->r[0] = 0x5481u; /* addql #2,%d1 */
        c->r[1] = 0u;
        c->r[3] = 0x5281u;
        c->r[7] = 9u;
        c->r[9] = near;
        c->r[10] = far;
    }
    both("two routines with one mark", 1000u);
    CHECK_EQ(g_j.cpu.r[1], 10u * 6u);
}

/*
 * A MOVEM whose memory is not all alike: its first word or its last in
 * translated code -- its own block's, or a routine's that is then run
 * again -- in a device, or past the end; and the word MOVEM reads too many
 * where there is none. Seven registers each, both ways and both sizes, and
 * warm: the block has run six times with all of it in plain RAM.
 */
static void test_movem_partly(void)
{
    enum { ROUTINE = 0x1800u, PLAIN = 0x3000u };
    static const uint16_t op[6] = {
        0x48D0u, /* moveml ..,%a0@  */
        0x48E0u, /* moveml ..,%a0@- */
        0x4890u, /* movemw ..,%a0@  */
        0x4CD8u, /* moveml %a0@+,.. */
        0x4C98u, /* movemw %a0@+,.. */
        0x4CD0u, /* moveml %a0@,..  */
    };

    uint16_t f[33];

    for (uint32_t i = 0u; i < 32u; i++) {
        f[i] = 0x5282u; /* addql #1,%d2 */
    }
    f[32] = 0x4E75u; /* rts, which nothing here writes over */
    for (uint32_t i = 0u; i < 6u; i++) {
        const uint32_t size = (i == 2u || i == 4u) ? 2u : 4u;
        const uint32_t bytes = 7u * size;
        const bool down = i == 1u;
        /* d0, d3-d6, a3, a4; the other way round for -(a0) */
        const uint16_t k[] = {
            0x4E91u, /* jsr %a1@        */
            op[i], down ? 0x9E18u : 0x1879u,
            0x4E91u, /* jsr %a1@        */
            0x204Au, /* moveal %a2,%a0  */
            0x51CFu, 0xFFF4u, /* dbf %d7,k       */
            0x244Du, /* moveal %a5,%a2  */
            0x204Du, /* moveal %a5,%a0  */
            0x7E02u, /* moveq #2,%d7    */
            0x51C9u, 0xFFEAu, /* dbf %d1,k: once */
            STOP,    0x2700u,
        };
        const uint32_t where[] = {
            RAM + ROUTINE - bytes,          /* up to the routine  */
            RAM + ROUTINE - bytes + 2u,     /* its first word     */
            RAM + ROUTINE - bytes + 4u,     /* its second         */
            RAM + ROUTINE + 2u,             /* all but its first  */
            RAM + ROUTINE + 0x42u,          /* just past it       */
            RAM + 0x2000u - 10u,            /* across a page      */
            RAM + RAM_SIZE - bytes,         /* no word more       */
            RAM + RAM_SIZE - bytes - 2u,    /* one word more      */
            RAM + RAM_SIZE - bytes + 2u,    /* a word short       */
            RAM - 2u,                       /* the first is not   */
            DEV,                            /* a device           */
            RAM + PLAIN + 1u,               /* odd                */
            CODE,                           /* its own block, ROM */
        };

        for (uint32_t j = 0u; j < sizeof(where) / sizeof(where[0]); j++) {
            const uint32_t back = down ? bytes : 0u;

            machines();
            rom_code(CODE, k, 14u);
            start(CODE);
            ram_code(RAM + ROUTINE, f, 33u);
            for (uint32_t s = 0u; s < 2u; s++) {
                m68k_cpu_t *const c = (s == 0u) ? &g_i.cpu : &g_j.cpu;

                /* what is stored is code that can be run */
                c->r[0] = c->r[3] = c->r[4] = c->r[5] = 0x52825482u;
                c->r[6] = c->r[11] = c->r[12] = 0x54825282u;
                c->r[1] = 1u;
                c->r[7] = 5u;
                c->r[8] = c->r[10] = RAM + PLAIN + back;
                c->r[9] = RAM + ROUTINE;
                c->r[13] = where[j] + back;
            }
            both("movem, partly", 2000u);
            if (!same()) {
                printf("    op %04x at %06x\n", (unsigned)op[i], (unsigned)where[j]);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Deadlines                                                           */
/* ------------------------------------------------------------------ */

/* Both machines to the first instruction boundary at or after every
 * period: the pc there, and what time it is, are the same. */
static void test_every_deadline(void)
{
    static const uint16_t k[] = {
        0x2200u, /* movel %d0,%d1        4 */
        0xC2C2u, /* muluw %d2,%d1   38 + 2n */
        0x2081u, /* movel %d1,%a0@      12 */
        0xE2B9u, /* rorl %d1,%d1    8 + 2n */
        0xB290u, /* cmpl %a0@,%d1       14 */
        0x6602u, /* bnes .+4       10 or 8 */
        0x5283u, /* addql #1,%d3         8 */
        0x48E7u, 0xFF00u, /* moveml %d0-%d7,%sp@- */
        0x4CDFu, 0x00FFu, /* moveml %sp@+,%d0-%d7 */
        0x40C4u, /* movew %sr,%d4   stepped */
        0x5280u, /* addql #1,%d0           */
        0x51CFu, 0xFFE6u, /* dbf %d7,k              */
        STOP,    0x2700u,
    };
    uint64_t fell = m68k_ir_get_stats()->short_blocks;

    for (uint32_t round = 0u; round < 2u; round++) {
        machines(); /* the rounding is in the translated code */
        rom_code(CODE, k, 17u);
        for (uint32_t first = 1u; first < 700u; first += 1u + round) {
            start(CODE);
            g_i.cpu.timed = g_j.cpu.timed = true;
            g_i.cpu.bus_round = g_j.cpu.bus_round = 3u * round;
            g_i.cpu.r[7] = g_j.cpu.r[7] = 2u;
            for (uint64_t d = first; d < 3000u; d += 331u) {
                uint32_t did;

                g_i.cpu.deadline = g_j.cpu.deadline = d;
                (void)m68k_run_until(&g_i.cpu, 1000u, &did);
                (void)m68k_backend_jit.run((emu_cpu_t *)(void *)&g_j.cpu, 1000u,
                                           &did);
                CHECK(same());
                if (!same()) {
                    show("a deadline", (uint32_t)d);
                    return;
                }
            }
        }
    }
    CHECK_EQ(g_j.cpu.state, EMU_STATE_WFI);
    /* and it was not the interpreter's work */
    fell = m68k_ir_get_stats()->short_blocks - fell;
    CHECK(fell > 700u && fell < 12000u);
}

/* A device that keeps the processor waiting, as a bus with others on it does:
 * the time is the instruction's, at the first of two accesses and at the
 * second, and what comes after it starts later. */
static void test_device_waits(void)
{
    static const uint16_t k[] = {
        0x2200u, /* movel %d0,%d1 */
        0x3210u, /* movew %a0@,%d1 */
        0x5283u, /* addql #1,%d3 */
        0x2210u, /* movel %a0@,%d1: twice */
        0xD681u, /* addl %d1,%d3 */
        0x3081u, /* movew %d1,%a0@ */
        0x5283u, 0x2081u, /* movel %d1,%a0@ */
        0x5280u, 0x51CFu, 0xFFECu, /* dbf %d7,k */
        STOP,    0x2700u,
    };
    uint64_t slow = 0u;

    for (uint32_t round = 0u; round < 2u; round++) {
        machines();
        rom_code(CODE, k, 13u);
        for (uint32_t first = 1u; first < 1200u; first += 1u + round) {
            start(CODE);
            g_i.cpu.timed = g_j.cpu.timed = true;
            g_i.cpu.bus_round = g_j.cpu.bus_round = 3u * round;
            g_i.cpu.r[7] = g_j.cpu.r[7] = 3u;
            g_i.cpu.r[8] = g_j.cpu.r[8] = DEV + DEV_WAITS;
            for (uint64_t d = first; d < 3000u; d += 397u) {
                uint32_t did;

                g_i.cpu.deadline = g_j.cpu.deadline = d;
                (void)m68k_run_until(&g_i.cpu, 1000u, &did);
                (void)m68k_backend_jit.run((emu_cpu_t *)(void *)&g_j.cpu, 1000u, &did);
                CHECK(same());
                if (!same()) {
                    show("a device that waits", (uint32_t)d);
                    return;
                }
            }
            CHECK_EQ(g_j.asked, 4u * 6u);
            slow = g_j.cpu.cycles;
        }
    }
    CHECK_EQ(g_j.cpu.state, EMU_STATE_WFI);
    CHECK(slow > 4u * 120u + 24u * 8u); /* the waits are in it */
}

/*
 * A loop that waits is made at once as far as the deadline (wait_turns),
 * and where that leaves the machine is where the interpreter's turns do:
 * at every deadline from the first instruction's, and then at some far
 * enough for hundreds of turns, until the word it waits for changes. And
 * the ones that do more than wait -- a device asked, whose every answer
 * and the time it was given are in the hash; a register moved on; a flag
 * read that the turn before left -- are made turn by turn.
 */
static void test_waiting(void)
{
    static const struct {
        const char *what;
        uint16_t w[8];
        uint32_t n;
        bool at_once;
    } k[] = {
        {"tstw %a0@, beq", {0x4A50u, 0x67FCu}, 2u, true},
        {"cmpl abs, beq", {0xB0B9u, RAM >> 16, RAM & 0xFFFFu, 0x67F8u}, 4u, true},
        {"btst #3,%a0@, beq", {0x0810u, 3u, 0x67FAu}, 3u, true},
        {"movel %a0@,%d1, beq", {0x2210u, 0x67FCu}, 2u, true},
        {"two words", {0x4A50u, 0x6606u, 0x4A68u, 2u, 0x67F6u}, 5u, true},
        {"bra .", {0x60FEu}, 1u, true},
        {"tstw %a0@, bne out, bra", {0x4A50u, 0x6602u, 0x60FAu}, 3u, true},
        {"tstb a device, beq", {0x4A11u, 0x67FCu}, 2u, false},
        {"one of the two a device", {0x4A50u, 0x6604u, 0x4A11u, 0x67F8u}, 4u, false},
        {"bclr %d3, its time in a register", {0x2410u, 0x0782u, 0x67FAu}, 3u, false},
        {"tstw %a0@+, beq", {0x4A58u, 0x67FCu}, 2u, false},
        {"addql, tstw, beq", {0x5282u, 0x4A50u, 0x67FAu}, 3u, false},
        {"bmi out, tstw, beq", {0x6B04u, 0x4A50u, 0x67FAu}, 3u, false},
        {"movew %d1,%a0@(8), tstw", {0x3141u, 8u, 0x4A50u, 0x67F8u}, 4u, false},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        for (uint32_t round = 0u; round < 2u; round++) {
            const uint64_t before = m68k_ir_get_stats()->waited;
            uint64_t d = 0u;

            machines(); /* the rounding is in the translated code */
            rom_code(CODE, k[i].w, k[i].n);
            start(CODE);
            for (uint32_t s = 0u; s < 2u; s++) {
                side_t *const m = (s == 0u) ? &g_i : &g_j;

                m->cpu.timed = true;
                m->cpu.bus_round = 3u * round;
                m->cpu.r[0] = 0u;
                m->cpu.r[1] = 0x00010000u;
                m->cpu.r[3] = 21u; /* two periods more than under 16 */
                m->cpu.r[8] = RAM;
                m->cpu.r[9] = DEV + DEV_ZERO;
                m->hash = 0u;
                memset(m->ram, 0, 0x4000u);
            }
            for (uint32_t step = 0u; step < 400u; step++) {
                uint32_t did;

                d += (step < 300u) ? 1u : 1u + 37u * (step - 300u);
                if (step == 390u) { /* what it waited for */
                    g_i.ram[1] = g_j.ram[1] = 8u;
                    g_i.ram[0] = g_j.ram[0] = 8u;
                }
                g_i.cpu.deadline = g_j.cpu.deadline = d;
                (void)m68k_run_until(&g_i.cpu, 100000u, &did);
                (void)m68k_backend_jit.run((emu_cpu_t *)(void *)&g_j.cpu,
                                           100000u, &did);
                CHECK(same());
                if (!same()) {
                    show(k[i].what, (uint32_t)d);
                    return;
                }
            }
            if ((m68k_ir_get_stats()->waited != before) != k[i].at_once) {
                printf("  %s: %u instructions at once\n", k[i].what,
                       (unsigned)(m68k_ir_get_stats()->waited - before));
            }
            CHECK((m68k_ir_get_stats()->waited != before) == k[i].at_once);
        }
    }
}

/*
 * What a block allows for an instruction whose time its data decides is
 * the most it can take: given data that takes it, every deadline from the
 * first to past the end is kept by the three instructions after it.
 */
static void test_longest(void)
{
    static const struct {
        const char *what;
        uint16_t w[2];
        uint32_t n;
    } k[] = {
        {"mulu", {0xC2C2u}, 1u},
        {"mulu %a0@", {0xC2D0u}, 1u},
        {"muls", {0xC3C5u}, 1u},
        {"rorl", {0xE8B9u}, 1u},
        {"aslw", {0xE961u}, 1u},
        {"lsrb", {0xE829u}, 1u},
        {"roxll", {0xE9B1u}, 1u},
        {"divu", {0x82C6u}, 1u},
        {"divs", {0x83C6u}, 1u},
        {"st", {0x50C1u}, 1u},
        {"moveml", {0x48D0u, 0xFFFFu}, 2u},
        {"moveml", {0x4CD0u, 0x00FFu}, 2u},
        {"bclr", {0x0981u}, 1u},
        {"bset %a0@", {0x09D0u}, 1u},
        {"chk", {0x4384u}, 1u},
        {"nbcd", {0x4810u}, 1u},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        uint16_t w[12];
        uint32_t n = 0u;

        w[n++] = 0x5283u; /* addql #1,%d3 */
        for (uint32_t j = 0u; j < k[i].n; j++) {
            w[n++] = k[i].w[j];
        }
        for (uint32_t j = 0u; j < 3u; j++) {
            w[n++] = 0x5283u;
        }
        w[n++] = STOP;
        w[n++] = 0x2700u;
        for (uint32_t d = 1u; d < 2u * 260u; d++) {
            const uint32_t round = (d >= 260u) ? 3u : 0u;
            uint32_t did;

            if (d == 1u || d == 260u) {
                machines(); /* the rounding is in the translated code */
                rom_code(CODE, w, n);
            }
            start(CODE);
            for (uint32_t s = 0u; s < 2u; s++) {
                m68k_cpu_t *const c = (s == 0u) ? &g_i.cpu : &g_j.cpu;

                c->timed = true;
                c->bus_round = round;
                c->deadline = (d >= 260u) ? d - 259u : d;
                c->r[1] = 0x00001234u;
                c->r[2] = 0xFFFFu; /* sixteen ones            */
                c->r[4] = 63u; /* the longest count       */
                c->r[5] = 0x5555u; /* sixteen changes         */
                c->r[6] = 0x7FFFu;
                memset(((s == 0u) ? &g_i : &g_j)->ram + 0x100u, 0xFF, 2u);
                c->r[8] = RAM + 0x100u;
            }
            (void)m68k_run_until(&g_i.cpu, 100u, &did);
            (void)m68k_backend_jit.run((emu_cpu_t *)(void *)&g_j.cpu, 100u,
                                       &did);
            CHECK(same());
            if (!same()) {
                show(k[i].what, d);
                break;
            }
        }
    }
}

/* One a device brings nearer, to now and to after a few instructions. */
static void test_deadline_moved(void)
{
    static const uint16_t k[] = {
        0x5281u, /* addql #1,%d1 */
        0x1080u, /* moveb %d0,%a0@ */
        0x5281u, 0x5281u, 0x5281u, 0x5281u, 0x5281u, 0x5281u, STOP, 0x2700u,
    };

    machines();
    rom_code(CODE, k, 10u);
    for (uint32_t in = 0u; in < 60u; in++) {
        uint32_t did;

        start(CODE);
        g_i.cpu.timed = g_j.cpu.timed = true;
        g_i.cpu.deadline = g_j.cpu.deadline = 100000u;
        g_i.cpu.r[0] = g_j.cpu.r[0] = in;
        g_i.cpu.r[8] = g_j.cpu.r[8] = DEV + DEV_SOON;
        (void)m68k_run_until(&g_i.cpu, 100u, &did);
        (void)m68k_backend_jit.run((emu_cpu_t *)(void *)&g_j.cpu, 100u, &did);
        CHECK(same());
        CHECK_EQ(g_j.asked, 1u);
        CHECK(g_j.cpu.r[8] == DEV + DEV_SOON && g_j.cpu.cycles >= 16u);
        if (!same()) {
            show("a deadline moved to", in);
            return;
        }
    }
}

/* ------------------------------------------------------------------ */
/* The interpreter's alone                                             */
/* ------------------------------------------------------------------ */

/* Traced, every instruction is followed by its exception; and a trace
 * turned on by a block's own MOVE to SR starts with the one after. */
static void test_trace(void)
{
    static const uint16_t k[] = {
        0x5281u, /* addql #1,%d1      */
        0x46FCu, 0xA700u, /* movew #0xA700,%sr */
        0x5281u, 0x5281u, STOP, 0x2700u,
    };

    machines();
    rom_code(CODE, k, 7u);
    start(CODE);
    both("trace turned on", 100u);
    CHECK_EQ(g_j.cpu.pc, HANDLER(M68K_VEC_TRACE) + 4u);
    CHECK_EQ(g_j.cpu.r[1], 0x01234567u * 3u + 2u);
}

/* MOVE USP is the supervisor's, and a block of it is for either mode. */
static void test_usp(void)
{
    static const uint16_t k[] = {
        0x4E68u, /* movel %usp,%a0 */
        0x5488u, /* addql #2,%a0   */
        0x4E60u, /* movel %a0,%usp */
        0x51CFu, 0xFFF8u, /* dbf %d7,k      */
        STOP,    0x2700u,
    };

    machines();
    rom_code(CODE, k, 7u);
    for (uint32_t user = 0u; user < 2u; user++) {
        const uint64_t steps = m68k_ir_get_stats()->steps;

        start(CODE);
        if (user != 0u) {
            m68k_set_sr(&g_i.cpu, 0u);
            m68k_set_sr(&g_j.cpu, 0u);
        }
        g_i.cpu.r[7] = g_j.cpu.r[7] = 9u;
        both("the user's stack pointer", 1000u);
        CHECK_EQ(g_j.cpu.pc,
                 (user != 0u) ? HANDLER(M68K_VEC_PRIVILEGE) + 4u : CODE + 14u);
        CHECK_EQ(m68k_get_usp(&g_j.cpu), USP + ((user != 0u) ? 0u : 20u));
        /* a STOP, here or in the handler */
        CHECK_EQ(m68k_ir_get_stats()->steps - steps, 1u);
    }
}

/*
 * The bus has more RAM than the guest's, where no 68000 can ask for it: the
 * host's picture. What a block reaches by itself is still the guest's.
 */
static void test_memory_past_the_bus(void)
{
    static uint8_t picture[2u * RAM_SIZE];
    static const uint16_t k[] = {
        0x20D9u, /* k: movel %a1@+,%a0@+ */
        0x51C8u,
        0xFFFCu, /* dbf %d0,k            */
        STOP,
        0x2700u,
    };
    uint64_t before;

    machines();
    CHECK(emu_bus_add_ram(&g_i.bus, "past", 0x30000000u, picture,
                          sizeof(picture)));
    CHECK(emu_bus_add_ram(&g_j.bus, "past", 0x30000000u, picture,
                          sizeof(picture)));
    rom_code(CODE, k, 5u);
    start(CODE);
    g_i.cpu.r[0] = g_j.cpu.r[0] = 49u;
    g_i.cpu.r[8] = g_j.cpu.r[8] = RAM + 0x400u;
    g_i.cpu.r[9] = g_j.cpu.r[9] = RAM + 0x800u;
    before = m68k_ir_get_stats()->called;
    both("RAM past 24 bits", 1000u);
    CHECK_EQ(g_j.cpu.r[8], RAM + 0x400u + 200u);
    CHECK_EQ64(m68k_ir_get_stats()->called - before, 0u);
}

void test_m68k_jit(void)
{
    const emu_backend_t *const was = m68k_backend;

    CHECK(m68k_backend_jit.init((emu_cpu_t *)(void *)&g_j.cpu));
    /* A buffer that has filled up once makes new code wait before it is
     * translated, and the interpreter would be held to itself. After
     * test_jit, whose buffer this then is, it fills up again and again. */
    emu_jit_set_hot_threshold(1u);
    test_every_word();
    test_values();
    test_index();
    test_shift_counts();
    test_bit_numbers();
    test_odd_return();
    test_long_pc();
    test_end_of_memory();
    test_device_interrupts();
    test_device_told_twice();
    test_device_half();
    test_device_polled();
    test_device_writes_code();
    test_device_maps();
    test_supervisors_memory();
    test_memory_past_the_bus();
    test_operand_rewritten();
    test_writes_ahead();
    test_words_held();
    test_held_past_one();
    test_step_writes_ahead();
    test_opcode_by_an_operand();
    test_page_before_code();
    test_same_mark_twice();
    test_movem_partly();
    test_every_deadline();
    test_device_waits();
    test_waiting();
    test_longest();
    test_deadline_moved();
    test_trace();
    test_usp();
    emu_jit_set_hot_threshold(EMU_JIT_HOT_THRESHOLD);
    m68k_backend = was;
}

#else

void test_m68k_jit(void) {}

#endif /* EMU_HAVE_JIT */
