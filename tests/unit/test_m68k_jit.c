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
static uint8_t g_code[CODE_SIZE];
static uint8_t g_init[RAM_SIZE];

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

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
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
    (void)go(&g_i, n);
    (void)go(&g_j, n);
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
 * it is at the edge of one and some addresses are odd. The extension words
 * are such that an absolute address is somewhere too.
 */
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
     {0x0002u, 0x7001u, 0x0007u, 0x5FFEu},
     false},
};

static uint32_t every_word(const round_t *r, uint32_t *stopped, uint32_t *asked)
{
    uint32_t tried = 0u;
    uint32_t wrong = 0u;

    machines();
    for (uint32_t w = 0u; w < 0x10000u; w++) {
        put16(&g_code[w * SLOT], w);
        for (uint32_t i = 0u; i < 4u; i++) {
            put16(&g_code[w * SLOT + 2u + 2u * i], r->ext[i]);
        }
    }
    for (uint32_t w = 0u; w < 0x10000u; w++) {
        side_t *const at[2] = {&g_i, &g_j};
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
        tried++;
        *asked += (g_i.asked != 0u) ? 1u : 0u;
        if (g_i.cpu.state != EMU_STATE_WFI || g_j.cpu.state != EMU_STATE_WFI) {
            continue; /* a branch to itself */
        }
        ++*stopped;
        if (!same() && ++wrong <= 3u) {
            show(r->what, w);
        }
    }
    CHECK_EQ(wrong, 0u);
    return tried;
}

static void test_every_word(void)
{
    for (uint32_t i = 0u; i < sizeof(k_rounds) / sizeof(k_rounds[0]); i++) {
        const m68k_ir_stats_t before = *m68k_ir_get_stats();
        uint32_t stopped = 0u;
        uint32_t asked = 0u;
        const uint32_t tried = every_word(&k_rounds[i], &stopped, &asked);

        /* there are 41,000 instructions, and most have a lowering */
        CHECK(tried > 40000u);
        CHECK(stopped > tried - 600u);
        CHECK(m68k_ir_get_stats()->native - before.native > 100000u);
        if (k_rounds[i].a >= DEV - 8u) {
            CHECK(asked > 30000u);
            CHECK(m68k_ir_get_stats()->asked - before.asked > 15000u);
        }
    }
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

/* A long word half in RAM and half in the device, and then a store that is
 * refused: the interpreter does the instruction again, but for the device's
 * half -- though RAM's, which the bus had to look for the first time, it
 * finds without asking. */
static void test_device_half(void)
{
    static const uint16_t k[] = {
        0x2298u, /* movel %a0@+,%a1@ */
        STOP, 0x2700u,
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

        machines();
        start(at);
        ram_code(at, k[i].w, k[i].n);
        ram_code(end, loop, 7u);
        g_i.cpu.r[7] = g_j.cpu.r[7] = 99u;
        g_i.cpu.r[1] = g_j.cpu.r[1] = 4u;
        g_i.cpu.r[9] = g_j.cpu.r[9] = RAM + 0x3000u;
        steps = m68k_ir_get_stats()->steps;
        both(k[i].what, 5000u);
        CHECK_EQ(get(&g_j, moved, 2u), (k[i].w[k[i].word] + 200u) & 0xFFFFu);
        steps = m68k_ir_get_stats()->steps - steps;
        /* one for the STOP */
        CHECK(k[i].steps ? steps > 60u : steps < 8u);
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
        CHECK_EQ(g_j.cpu.r[2], 0x01234567u * 5u + 8u);
    }
}

/* A long word stored across the end of a page, into one that has code in
 * its first word: found, though the store began where there is none. */
static void test_page_edge(void)
{
    const uint32_t at = RAM + 0x1000u; /* a page's start */
    static const uint16_t k_far[] = {
        0x5281u, /* addql #1,%d1 */
        0x4E75u, /* rts          */
    };
    static const uint16_t k_near[] = {
        0x2080u, /* movel %d0,%a0@       */
        0x4E91u, /* jsr %a1@             */
        0x51CFu, 0xFFFAu, /* dbf %d7,.-4          */
        0xC141u, /* exg %d0,%d1's place  */
        STOP,    0x2700u,
    };

    machines();
    for (uint32_t turn = 0u; turn < 2u; turn++) {
        start(CODE);
        rom_code(CODE, k_near, 7u);
        ram_code(at, k_far, 2u);
        m68k_code_forget(&g_j.cpu);
        g_i.cpu.r[8] = g_j.cpu.r[8] = at - 2u;
        g_i.cpu.r[9] = g_j.cpu.r[9] = at;
        g_i.cpu.r[7] = g_j.cpu.r[7] = 20u;
        /* the same word again, then another: addql #2,%d2 */
        g_i.cpu.r[0] = g_j.cpu.r[0] = (turn == 0u) ? 0x12345281u : 0x12345482u;
        both("a long word into the next page's code", 1000u);
        CHECK_EQ(g_j.cpu.r[2], 0x01234567u * 5u + ((turn == 0u) ? 0u : 42u));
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

void test_m68k_jit(void)
{
    const emu_backend_t *const was = m68k_backend;

    CHECK(m68k_backend_jit.init((emu_cpu_t *)(void *)&g_j.cpu));
    /* A buffer that has filled up once makes new code wait before it is
     * translated, and the interpreter would be held to itself. After
     * test_jit, whose buffer this then is, it fills up again and again. */
    emu_jit_set_hot_threshold(1u);
    test_every_word();
    test_device_interrupts();
    test_device_half();
    test_device_polled();
    test_supervisors_memory();
    test_operand_rewritten();
    test_writes_ahead();
    test_page_edge();
    test_every_deadline();
    test_deadline_moved();
    test_trace();
    test_usp();
    emu_jit_set_hot_threshold(EMU_JIT_HOT_THRESHOLD);
    m68k_backend = was;
}

#else

void test_m68k_jit(void) {}

#endif /* EMU_HAVE_JIT */
