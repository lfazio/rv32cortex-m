/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_m68k.c - the MC68000 frontend.
 *
 * The instructions are the assembler's (m68k-linux-gnu-as -m68000), each
 * with its source beside it, and the expected values are worked out from
 * the PRM's descriptions and the User's Manual's exception chapter -- by
 * hand in the tables, and where a whole operand space is walked, by a
 * reference written the way the manual states the rule: a shift one bit at
 * a time, an overflow as a result that does not fit, decimal as decimal.
 * The decoder has a test of its own, against binutils over every operation
 * word (tests/m68k-check/check.py).
 */

#include "tests.h"

#include "emu/emu_cpu.h"
#include "emu/emu_gdb.h"
#include "m68k/m68k_cpu.h"
#include "m68k/m68k_decode.h"
#include "m68k/m68k_disasm.h"
#include "m68k/m68k_memmap.h"
#include "m68k/m68k_pairstats.h"

#include <string.h>

#define X M68K_CCR_X
#define N M68K_CCR_N
#define Z M68K_CCR_Z
#define V M68K_CCR_V
#define C M68K_CCR_C

/*
 * RAM from zero, so the vectors can be written, with a hole above it for
 * bus errors and a device past that. The handler of vector n is at
 * HANDLER(n) and is never run: where the pc went is the question.
 */
#define RAM_SIZE 0x10000u
#define CODE 0x2000u
#define DATA 0x3000u
#define SSP 0x8000u
#define USP 0x7000u
#define HOLE 0x20000u
#define DEV 0x30000u
#define ROM 0x40000u
#define HANDLER(n) (0x4000u + 16u * (uint32_t)(n))

static uint8_t g_ram[RAM_SIZE];
static uint8_t g_rom[0x100];
static emu_bus_t g_bus;
static emu_core_t g_core;

/* The device: what was done to it, in order. */
static struct {
    uint32_t n;
    struct {
        bool write;
        uint32_t off;
        uint32_t size;
        uint32_t val;
    } log[8];
} g_dev;

static emu_fault_t dev_note(bool write, uint32_t off, uint32_t size, uint32_t val)
{
    if (g_dev.n < 8u) {
        g_dev.log[g_dev.n].write = write;
        g_dev.log[g_dev.n].off = off;
        g_dev.log[g_dev.n].size = size;
        g_dev.log[g_dev.n].val = val;
    }
    g_dev.n++;
    return EMU_FAULT_NONE;
}

static emu_fault_t dev_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    (void)ctx;
    *out = 0x5Au;
    return dev_note(false, off, size, 0u);
}

static emu_fault_t dev_write(void *ctx, uint32_t off, uint32_t size, uint32_t val)
{
    (void)ctx;
    return dev_note(true, off, size, val);
}

static const emu_dev_ops_t k_dev = {dev_read, dev_write, NULL};

static m68k_cpu_t *core(void)
{
    return (m68k_cpu_t *)(void *)g_core.cpu;
}

static void put(uint32_t at, uint32_t size, uint32_t v)
{
    for (uint32_t i = 0u; i < size; i++) {
        g_ram[at + i] = (uint8_t)(v >> (8u * (size - 1u - i)));
    }
}

static uint32_t get(uint32_t at, uint32_t size)
{
    uint32_t v = 0u;

    for (uint32_t i = 0u; i < size; i++) {
        v = (v << 8) | g_ram[at + i];
    }
    return v;
}

typedef struct {
    const char *what;
    unsigned n;
    uint16_t w[5];
} insn_t;

static void code(uint32_t at, const insn_t *i)
{
    for (unsigned k = 0u; k < i->n; k++) {
        put(at + 2u * k, 2u, i->w[k]);
    }
}

/* Supervisor at CODE with an empty memory and every vector its own. */
static m68k_cpu_t *fresh(void)
{
    m68k_cpu_t *c;

    memset(g_ram, 0, sizeof(g_ram));
    memset(&g_dev, 0, sizeof(g_dev));
    for (uint32_t i = 0u; i < 256u; i++) {
        put(4u * i, 4u, HANDLER(i));
    }
    emu_bus_init(&g_bus);
    CHECK(emu_bus_add_ram(&g_bus, "ram", 0u, g_ram, RAM_SIZE));
    CHECK(emu_bus_add_mmio(&g_bus, "dev", DEV, 0x100u, &k_dev, NULL));
    for (uint32_t i = 0u; i < sizeof(g_rom); i++) {
        g_rom[i] = (uint8_t)(0x91u + i);
    }
    CHECK(emu_bus_add_rom(&g_bus, "rom", ROM, g_rom, sizeof(g_rom)));
    CHECK(emu_core_open(&g_core, emu_frontend_find("m68k"), &g_bus, 0u));
    emu_core_reset(&g_core, CODE);
    c = core();
    c->r[M68K_SP] = SSP;
    c->other_sp = USP;
    return c;
}

static uint32_t go(uint32_t n)
{
    uint32_t done = 0u;

    (void)emu_core_run(&g_core, n, &done);
    return done;
}

static void fail_at(const char *what)
{
    printf("  in `%s`\n", what);
}

/* ------------------------------------------------------------------ */
/* Arithmetic, logic and shifts: D1 and D0 to D0 and the flags         */
/* ------------------------------------------------------------------ */

static void test_alu_table(void)
{
    static const struct {
        insn_t i;
        uint32_t ccr;
        uint32_t d1;
        uint32_t d0;
        uint32_t want;
        uint32_t flags;
    } k[] = {
        /* the part of the register the size leaves is untouched */
        {{"add.b %d1,%d0", 1u, {0xD001u}}, 0, 0x01, 0x123456FF, 0x12345600, X | Z | C},
        {{"add.b %d1,%d0", 1u, {0xD001u}}, 0x1F, 0x01, 0x7F, 0x80, N | V},
        {{"add.b %d1,%d0", 1u, {0xD001u}}, 0, 0x80, 0x80, 0x00, X | Z | V | C},
        {{"add.w %d1,%d0", 1u, {0xD041u}}, 0, 0x00000001, 0xAAAA7FFF, 0xAAAA8000, N | V},
        {{"add.l %d1,%d0", 1u, {0xD081u}}, 0, 0x00000001, 0xFFFFFFFF, 0, X | Z | C},
        {{"add.l %d1,%d0", 1u, {0xD081u}}, 0, 0x80000000, 0x80000000, 0, X | Z | V | C},
        {{"add.l %d1,%d0", 1u, {0xD081u}}, 0, 0x7FFFFFFF, 0x7FFFFFFF, 0xFFFFFFFE, N | V},
        {{"addq.l #8,%d0", 1u, {0x5080u}}, 0x1F, 0, 0xFFFFFFF8, 0, X | Z | C},
        {{"subq.w #1,%d0", 1u, {0x5340u}}, 0, 0, 0xAAAA0000, 0xAAAAFFFF, X | N | C},
        {{"addi.b #-1,%d0", 2u, {0x0600u, 0xFFFFu}}, 0, 0, 0x11, 0x10, X | C},
        {{"subi.l #0x12345678,%d0", 3u, {0x0480u, 0x1234u, 0x5678u}}, 0, 0, 0x12345678, 0, Z},

        {{"sub.b %d1,%d0", 1u, {0x9001u}}, 0, 0x01, 0x00, 0xFF, X | N | C},
        {{"sub.b %d1,%d0", 1u, {0x9001u}}, 0, 0x01, 0x80, 0x7F, V},
        {{"sub.b %d1,%d0", 1u, {0x9001u}}, 0, 0x80, 0x7F, 0xFF, X | N | V | C},
        {{"sub.w %d1,%d0", 1u, {0x9041u}}, 0x1B, 0x1234, 0xAAAA1234, 0xAAAA0000, Z},
        {{"sub.l %d1,%d0", 1u, {0x9081u}}, 0, 0x80000000, 0, 0x80000000, X | N | V | C},

        /* CMP is SUB with the result and X left alone */
        {{"cmp.b %d1,%d0", 1u, {0xB001u}}, 0, 0x01, 0x00, 0x00, N | C},
        {{"cmp.b %d1,%d0", 1u, {0xB001u}}, X, 0x01, 0x80, 0x80, X | V},
        {{"cmp.w %d1,%d0", 1u, {0xB041u}}, 0x1F, 0xBBBB1234, 0xAAAA1234, 0xAAAA1234, X | Z},
        {{"cmp.l %d1,%d0", 1u, {0xB081u}}, 0, 0xFFFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF, N | V | C},
        {{"cmpi.w #-1,%d0", 2u, {0x0C40u, 0xFFFFu}}, 0, 0, 0xFFFE, 0xFFFE, N | C},

        /* the extended forms leave a Z that was there and never set one */
        {{"addx.b %d1,%d0", 1u, {0xD101u}}, X | Z, 0x00, 0xFF, 0x00, X | Z | C},
        {{"addx.b %d1,%d0", 1u, {0xD101u}}, X, 0x00, 0xFF, 0x00, X | C},
        {{"addx.b %d1,%d0", 1u, {0xD101u}}, X | Z, 0x01, 0x01, 0x03, 0},
        {{"addx.w %d1,%d0", 1u, {0xD141u}}, X | Z, 0xFFFF, 0xFFFF, 0xFFFF, X | N | C},
        {{"addx.l %d1,%d0", 1u, {0xD181u}}, X, 0, 0x7FFFFFFF, 0x80000000, N | V},
        {{"subx.b %d1,%d0", 1u, {0x9101u}}, X | Z, 0x00, 0x00, 0xFF, X | N | C},
        {{"subx.b %d1,%d0", 1u, {0x9101u}}, Z, 0x05, 0x05, 0x00, Z},
        {{"subx.l %d1,%d0", 1u, {0x9181u}}, X, 0x7FFFFFFF, 0x80000000, 0, V},
        {{"negx.b %d0", 1u, {0x4000u}}, X | Z, 0, 0x00, 0xFF, X | N | C},
        {{"negx.b %d0", 1u, {0x4000u}}, Z, 0, 0x00, 0x00, Z},
        {{"negx.w %d0", 1u, {0x4040u}}, X, 0, 0x8000, 0x7FFF, X | C},
        {{"negx.b %d0", 1u, {0x4000u}}, X, 0, 0xFF, 0x00, X | C},
        {{"neg.b %d0", 1u, {0x4400u}}, 0, 0, 0x80, 0x80, X | N | V | C},
        {{"neg.l %d0", 1u, {0x4480u}}, X, 0, 0, 0, Z},
        {{"neg.w %d0", 1u, {0x4440u}}, 0x1F, 0, 0xAAAA0000, 0xAAAA0000, Z},
        {{"neg.l %d0", 1u, {0x4480u}}, 0, 0, 1, 0xFFFFFFFF, X | N | C},

        /* logic clears V and C and leaves X */
        {{"not.w %d0", 1u, {0x4640u}}, X | V | C, 0, 0xFFFFFFFF, 0xFFFF0000, X | Z},
        {{"clr.b %d0", 1u, {0x4200u}}, 0x1B, 0, 0x12345678, 0x12345600, X | Z},
        {{"tst.l %d0", 1u, {0x4A80u}}, X | V | C, 0, 0x80000000, 0x80000000, X | N},
        {{"and.b %d1,%d0", 1u, {0xC001u}}, 0x1F, 0x0F, 0x123456F0, 0x12345600, X | Z},
        {{"or.w %d1,%d0", 1u, {0x8041u}}, V | C, 0x8000, 0x00010001, 0x00018001, N},
        {{"eor.l %d1,%d0", 1u, {0xB380u}}, X, 0xFFFFFFFF, 0x7FFFFFFF, 0x80000000, X | N},
        {{"ext.w %d0", 1u, {0x4880u}}, 0x1F, 0, 0x12340080, 0x1234FF80, X | N},
        {{"ext.l %d0", 1u, {0x48C0u}}, 0, 0, 0x12348000, 0xFFFF8000, N},
        {{"swap %d0", 1u, {0x4840u}}, 0, 0, 0x00018000, 0x80000001, N},
        {{"moveq #-128,%d0", 1u, {0x7080u}}, 0x1F, 0, 0, 0xFFFFFF80, X | N},
        {{"tas %d0", 1u, {0x4AC0u}}, 0x1F, 0, 0x00, 0x80, X | Z},
        {{"tas %d0", 1u, {0x4AC0u}}, V | C, 0, 0x55FF, 0x55FF, N},

        {{"mulu.w %d1,%d0", 1u, {0xC0C1u}}, 0, 0xFFFF, 0xAAAAFFFF, 0xFFFE0001, N},
        {{"mulu.w %d1,%d0", 1u, {0xC0C1u}}, 0x1F, 0xBBBB0000, 0xAAAAFFFF, 0, X | Z},
        {{"muls.w %d1,%d0", 1u, {0xC1C1u}}, V | C, 0xFFFF, 0xFFFF, 1, 0},
        {{"muls.w %d1,%d0", 1u, {0xC1C1u}}, 0, 0x8000, 0x8000, 0x40000000, 0},
        {{"muls.w %d1,%d0", 1u, {0xC1C1u}}, 0, 0x8000, 0x7FFF, 0xC0008000, N},

        /* remainder above, quotient below; an overflow writes nothing */
        {{"divu.w %d1,%d0", 1u, {0x80C1u}}, 0x1F, 2, 0x00010005, 0x00018002, X | N},
        {{"divu.w %d1,%d0", 1u, {0x80C1u}}, 0, 2, 0x00020000, 0x00020000, N | V},
        {{"divu.w %d1,%d0", 1u, {0x80C1u}}, C, 0xFFFF, 0xFFFE0001, 0x0000FFFF, N},
        {{"divs.w %d1,%d0", 1u, {0x81C1u}}, 0, 2, 0xFFFFFFF9, 0xFFFFFFFD, N},
        {{"divs.w %d1,%d0", 1u, {0x81C1u}}, 0, 0xFFFE, 7, 0x0001FFFD, N},
        {{"divs.w %d1,%d0", 1u, {0x81C1u}}, X, 0xFFFF, 0x80000000, 0x80000000, X | N | V},
        {{"divs.w %d1,%d0", 1u, {0x81C1u}}, 0, 1, 0xFFFF8000, 0x00008000, N},
        {{"divs.w %d1,%d0", 1u, {0x81C1u}}, 0, 1, 0x00008000, 0x00008000, N | V},
        {{"divs.w %d1,%d0", 1u, {0x81C1u}}, 0, 0xFFFF, 0x00008000, 0x00008000, N},
        {{"divs.w %d1,%d0", 1u, {0x81C1u}}, 0, 3, 2, 0x00020000, Z},
        {{"divs.w %d1,%d0", 1u, {0x81C1u}}, 0, 1, 0x00007FFF, 0x00007FFF, 0},
        /* and N is set and Z clear, which the PRM leaves undefined */
        {{"divs.w %d1,%d0", 1u, {0x81C1u}}, 0x1F, 1, 0x00008000, 0x00008000, X | N | V},
        /* of SingleStepTests: one that fits, one that does not, a side */
        {{"divu.w %d1,%d0", 1u, {0x80C1u}}, 0x1D, 0x5F9464B2, 0x52C8434E, 0x39F4D275, X | N},
        {{"divu.w %d1,%d0", 1u, {0x80C1u}}, 0x1C, 0x2C85451D, 0x6BE81EC0, 0x6BE81EC0, X | N | V},
        {{"divs.w %d1,%d0", 1u, {0x81C1u}}, 0x1D, 0xFC1D869F, 0x06470657, 0x2D3AF2C3, X | N},
        {{"divs.w %d1,%d0", 1u, {0x81C1u}}, 0x05, 0x708BEE80, 0x7C8259CF, 0x7C8259CF, N | V},
        {{"divs.w %d1,%d0", 1u, {0x81C1u}}, 0x0D, 0x7F675925, 0x462A588A, 0x462A588A, N | V},
        /* CHK is a test of its register even where it does not trap */
        {{"chk %d1,%d0", 1u, {0x4181u}}, 0x12, 0x1CDC6F78, 0x2524573B, 0x2524573B, X},

        /* a count of zero clears C and leaves X; ROXd's C is X */
        {{"asl.l %d1,%d0", 1u, {0xE3A0u}}, X | V | C, 0, 0x80000000, 0x80000000, X | N},
        {{"asl.w %d1,%d0", 1u, {0xE360u}}, 0x1F, 64, 0xAAAA0000, 0xAAAA0000, X | Z},
        {{"roxl.b %d1,%d0", 1u, {0xE330u}}, X, 0, 0, 0, X | Z | C},
        {{"asl.b #1,%d0", 1u, {0xE300u}}, 0, 0, 0x40, 0x80, N | V},
        {{"asl.b #8,%d0", 1u, {0xE100u}}, 0, 0, 0x01, 0x00, X | Z | V | C},
        {{"asl.b #7,%d0", 1u, {0xEF00u}}, 0, 0, 0xFF, 0x80, X | N | C},
        {{"asl.b %d1,%d0", 1u, {0xE320u}}, X, 9, 0x01, 0x00, Z | V},
        {{"asl.l %d1,%d0", 1u, {0xE3A0u}}, 0, 32, 1, 0, X | Z | V | C},
        {{"lsr.l %d1,%d0", 1u, {0xE2A8u}}, 0, 32, 0x80000000, 0, X | Z | C},
        {{"lsr.l %d1,%d0", 1u, {0xE2A8u}}, X, 33, 0x80000000, 0, Z},
        {{"asr.l %d1,%d0", 1u, {0xE2A0u}}, 0, 63, 0x80000000, 0xFFFFFFFF, X | N | C},
        {{"ror.b #8,%d0", 1u, {0xE018u}}, X, 0, 0x81, 0x81, X | N | C},
        {{"roxr.l %d1,%d0", 1u, {0xE2B0u}}, X, 33, 0x1234, 0x1234, X | C},

        /* a bit number is mod 32 in a register, and only Z moves */
        {{"btst %d1,%d0", 1u, {0x0300u}}, 0x1B, 33, 0x2, 0x2, 0x1B},
        {{"btst #31,%d0", 2u, {0x0800u, 0x001Fu}}, 0x1B, 0, 0x7FFFFFFF, 0x7FFFFFFF, 0x1F},
        {{"bset %d1,%d0", 1u, {0x03C0u}}, 0, 31, 0, 0x80000000, Z},
        {{"bclr #0,%d0", 2u, {0x0880u, 0x0000u}}, Z, 0, 0xFFFFFFFF, 0xFFFFFFFE, 0},
        {{"bchg #16,%d0", 2u, {0x0840u, 0x0010u}}, 0, 0, 0, 0x00010000, Z},
        {{"bchg #16,%d0", 2u, {0x0840u, 0x0010u}}, Z, 0, 0x00030000, 0x00020000, 0},

        {{"seq %d0", 1u, {0x57C0u}}, Z, 0, 0x12345678, 0x123456FF, Z},
        {{"sne %d0", 1u, {0x56C0u}}, Z, 0, 0x12345678, 0x12345600, Z},
        {{"exg %d1,%d0", 1u, {0xC340u}}, 0x1F, 5, 6, 5, 0x1F},
        {{"move.w %d1,%d0", 1u, {0x3001u}}, X | V | C, 0xBBBB8000, 0xAAAA0000, 0xAAAA8000, X | N},
        {{"move.w %sr,%d0", 1u, {0x40C0u}}, 0x15, 0, 0xAAAA0000, 0xAAAA2715, 0x15},
        {{"move.w %d1,%ccr", 1u, {0x44C1u}}, 0, 0xFFFF, 0, 0, 0x1F},
        {{"andi.b #0x11,%ccr", 2u, {0x023Cu, 0x0011u}}, 0x1F, 0, 0, 0, X | C},
        {{"ori.b #0xE4,%ccr", 2u, {0x003Cu, 0x00E4u}}, X, 0, 0, 0, X | Z},
        {{"eori.b #0x1F,%ccr", 2u, {0x0A3Cu, 0x001Fu}}, X | C, 0, 0, 0, N | Z | V},
    };

    for (unsigned i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const int was = g_failures;
        m68k_cpu_t *const c = fresh();

        code(CODE, &k[i].i);
        c->r[0] = k[i].d0;
        c->r[1] = k[i].d1;
        m68k_set_ccr(c, k[i].ccr);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->r[0], k[i].want);
        CHECK_EQ(m68k_get_sr(c), 0x2700u | k[i].flags);
        CHECK_EQ(c->pc, CODE + 2u * k[i].i.n);
        CHECK_EQ(c->retired, 1u);
        if (g_failures != was) {
            fail_at(k[i].i.what);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Whole operand spaces, against the rule as it is stated              */
/* ------------------------------------------------------------------ */

/* One `op.size D1,D0` through the core's own semantics. */
static uint32_t exec1(m68k_cpu_t *c, const insn_t *i, uint32_t d1, uint32_t d0,
                      uint32_t ccr)
{
    m68k_insn_t d;

    m68k_decode(i->w[0], &d);
    c->r[1] = d1;
    c->r[0] = d0;
    m68k_set_ccr(c, ccr);
    CHECK(m68k_exec(c, &d, i->w, CODE));
    return c->r[0];
}

static void compare(const insn_t *i, uint32_t a, uint32_t b, uint32_t ccr, uint32_t got,
                    uint32_t want, uint32_t f, uint32_t want_f, unsigned *bad)
{
    if (got != want || f != want_f) {
        if (*bad < 4u) {
            printf("  %s  s=%x d=%x ccr=%x: %x/%x, want %x/%x\n", i->what, (unsigned)a,
                   (unsigned)b, (unsigned)ccr, (unsigned)got, (unsigned)f,
                   (unsigned)want, (unsigned)want_f);
        }
        (*bad)++;
    }
}

/* Every pair of bytes: V is a signed result that does not fit and C an
 * unsigned one, which is what the PRM says and not how it is computed. */
static void test_bytes_exhaustive(void)
{
    static const insn_t k[] = {{"add.b %d1,%d0", 1u, {0xD001u}},  {"sub.b %d1,%d0", 1u, {0x9001u}},  {"cmp.b %d1,%d0", 1u, {0xB001u}},
                               {"addx.b %d1,%d0", 1u, {0xD101u}}, {"subx.b %d1,%d0", 1u, {0x9101u}}};
    m68k_cpu_t *const c = fresh();
    unsigned bad = 0u;

    for (unsigned op = 0u; op < 5u; op++) {
        const bool sub = op == 1u || op == 2u || op == 4u;
        const bool ext = op >= 3u;

        for (uint32_t n = 0u; n < 0x40000u; n++) {
            const uint32_t s = n & 0xFFu;
            const uint32_t d = (n >> 8) & 0xFFu;
            const uint32_t x = (n >> 16) & 1u;
            const uint32_t ccr = (x ? X : 0u) | ((n >> 17) ? Z : 0u);
            const int in = ext ? (int)x : 0;
            const int us = (int)s;
            const int ud = (int)d;
            const int ss = us - ((us > 127) ? 256 : 0);
            const int sd = ud - ((ud > 127) ? 256 : 0);
            const int u = sub ? ud - us - in : ud + us + in;
            const int v = sub ? sd - ss - in : sd + ss + in;
            const uint32_t r = (uint32_t)u & 0xFFu;
            const bool cy = u < 0 || u > 255;
            uint32_t f = (cy ? C : 0u) | ((v < -128 || v > 127) ? V : 0u) |
                         ((r & 0x80u) ? N : 0u);

            f |= (r != 0u) ? 0u : ext ? (ccr & Z) : Z;
            f |= (op == 2u) ? (ccr & X) : cy ? X : 0u;
            {
                const uint32_t got = exec1(c, &k[op], s, 0x5500u | d, ccr);

                compare(&k[op], s, d, ccr, got, 0x5500u | ((op == 2u) ? d : r),
                        m68k_get_ccr(c), f, &bad);
            }
        }
    }
    CHECK_EQ(bad, 0u);
}

/*
 * Decimal, over every pair of two-digit numbers, X and Z. The PRM's
 * "undefined" N and V are this core's, by the rule the parts are known to
 * follow: N the result's top bit, V a top bit the decimal correction made
 * (ABCD) or took away (SBCD) from the binary result.
 */
static void test_decimal_exhaustive(void)
{
    static const insn_t k[] = {{"abcd %d1,%d0", 1u, {0xC101u}}, {"sbcd %d1,%d0", 1u, {0x8101u}}, {"nbcd %d0", 1u, {0x4800u}}};
    m68k_cpu_t *const c = fresh();
    unsigned bad = 0u;

    for (unsigned op = 0u; op < 3u; op++) {
        for (uint32_t n = 0u; n < 40000u; n++) {
            const int s = (int)(n % 100u);
            const int d = (int)((n / 100u) % 100u);
            const uint32_t ccr = ((n / 10000u) & 1u ? X : 0u) | (n / 20000u ? Z : 0u);
            const int in = (ccr & X) ? 1 : 0;
            int r = (op == 0u) ? d + s + in : (op == 1u) ? d - s - in : 0 - d - in;
            const bool cy = r < 0 || r > 99;
            uint32_t f = cy ? (X | C) : 0u;
            uint32_t got;

            const int bs = (s / 10) * 16 + s % 10;
            const int bd = (d / 10) * 16 + d % 10;
            const int bin = (op == 0u) ? bd + bs + in : (op == 1u) ? bd - bs - in : 0 - bd - in;
            const bool top_was = (bin & 0x80) != 0;

            r = (r + 100) % 100;
            f |= (r == 0) ? (ccr & Z) : 0u;
            f |= (r >= 80) ? N : 0u;
            f |= ((op == 0u) ? !top_was && r >= 80 : top_was && r < 80) ? V : 0u;
            got = exec1(c, &k[op], (uint32_t)bs, (uint32_t)bd, ccr);
            compare(&k[op], (uint32_t)s, (uint32_t)d, ccr, got,
                    (uint32_t)((r / 10) * 16 + r % 10), m68k_get_ccr(c), f,
                    &bad);
        }
    }
    CHECK_EQ(bad, 0u);
}

/* The PRM's shift, one place at a time. */
static uint32_t shift_ref(unsigned op, uint32_t v, unsigned count, unsigned bits,
                          uint32_t ccr, uint32_t *f_out)
{
    const uint32_t top = 1u << (bits - 1u);
    const uint32_t mask = top | (top - 1u);
    uint32_t x = (ccr & X) ? 1u : 0u;
    uint32_t c = (op == 4u || op == 5u) ? x : 0u; /* ROXd by zero */
    bool over = false;

    for (unsigned i = 0u; i < count; i++) {
        const uint32_t was = v;
        const bool left = (op & 1u) == 0u;
        uint32_t in = 0u;

        c = left ? ((v & top) != 0u) : (v & 1u);
        switch (op >> 1) {
        case 0: /* ASL, ASR */
            in = left ? 0u : ((v & top) != 0u);
            break;
        case 1: /* LSL, LSR */
            in = 0u;
            break;
        case 2: /* ROXL, ROXR */
            in = x;
            break;
        default: /* ROL, ROR */
            in = c;
            break;
        }
        v = left ? ((v << 1) | in) & mask : (v >> 1) | (in ? top : 0u);
        if (op == 0u && ((was ^ v) & top) != 0u) {
            over = true;
        }
        if (op < 6u) {
            x = c; /* not the plain rotates */
        }
    }
    *f_out = (x ? X : 0u) | ((v & top) ? N : 0u) | (v == 0u ? Z : 0u) | (over ? V : 0u) |
             (c ? C : 0u);
    return v;
}

static void test_shifts_exhaustive(void)
{
    static const insn_t k[3][8] = {
        {{"asl.b %d1,%d0", 1u, {0xE320u}}, {"asr.b %d1,%d0", 1u, {0xE220u}}, {"lsl.b %d1,%d0", 1u, {0xE328u}}, {"lsr.b %d1,%d0", 1u, {0xE228u}},
         {"roxl.b %d1,%d0", 1u, {0xE330u}}, {"roxr.b %d1,%d0", 1u, {0xE230u}}, {"rol.b %d1,%d0", 1u, {0xE338u}}, {"ror.b %d1,%d0", 1u, {0xE238u}}},
        {{"asl.w %d1,%d0", 1u, {0xE360u}}, {"asr.w %d1,%d0", 1u, {0xE260u}}, {"lsl.w %d1,%d0", 1u, {0xE368u}}, {"lsr.w %d1,%d0", 1u, {0xE268u}},
         {"roxl.w %d1,%d0", 1u, {0xE370u}}, {"roxr.w %d1,%d0", 1u, {0xE270u}}, {"rol.w %d1,%d0", 1u, {0xE378u}}, {"ror.w %d1,%d0", 1u, {0xE278u}}},
        {{"asl.l %d1,%d0", 1u, {0xE3A0u}}, {"asr.l %d1,%d0", 1u, {0xE2A0u}}, {"lsl.l %d1,%d0", 1u, {0xE3A8u}}, {"lsr.l %d1,%d0", 1u, {0xE2A8u}},
         {"roxl.l %d1,%d0", 1u, {0xE3B0u}}, {"roxr.l %d1,%d0", 1u, {0xE2B0u}}, {"rol.l %d1,%d0", 1u, {0xE3B8u}}, {"ror.l %d1,%d0", 1u, {0xE2B8u}}},
    };
    /* 0, ones, each end, and patterns with runs of every length */
    static const uint32_t k_val[] = {
        0u,          0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, 1u,          0xFFFFFFFEu,
        0x80000001u, 0x00008000u, 0x00007FFFu, 0xC0000000u, 0x3FFFFFFFu, 0xFFFF0000u,
        0x0000C000u, 0x12345678u, 0xA5A5A5A5u, 0xFF00FF00u, 0xE0001000u, 0x00012345u,
    };
    m68k_cpu_t *const c = fresh();
    unsigned bad = 0u;

    for (unsigned sz = 0u; sz < 3u; sz++) {
        const unsigned bits = 8u << sz;
        const uint32_t mask = 0xFFFFFFFFu >> (32u - bits);
        const uint32_t nv = (sz == 0u) ? 256u : (uint32_t)(sizeof(k_val) / 4u);

        for (unsigned op = 0u; op < 8u; op++) {
            for (uint32_t j = 0u; j < nv * 128u; j++) {
                const uint32_t v = ((sz == 0u) ? j / 128u : k_val[j / 128u]) & mask;
                const uint32_t n = j & 63u;
                const uint32_t ccr = (j & 64u) ? 0x1Fu : 0u;
                const uint32_t keep = 0x5A5A5A5Au & ~mask;
                uint32_t f;
                const uint32_t want = shift_ref(op, v, n, bits, ccr, &f);
                /* the count is the low six bits of the register */
                const uint32_t got = exec1(c, &k[sz][op], 0xFFFFFFC0u | n, keep | v, ccr);

                compare(&k[sz][op], n, v, ccr, got, keep | want, m68k_get_ccr(c), f,
                        &bad);
            }
        }
    }
    CHECK_EQ(bad, 0u);
}

/* PRM table 3-19, as it is printed. */
static void test_conditions(void)
{
    m68k_cpu_t *const c = fresh();

    for (uint32_t f = 0u; f < 16u; f++) {
        const bool n = (f & N) != 0u;
        const bool z = (f & Z) != 0u;
        const bool v = (f & V) != 0u;
        const bool cy = (f & C) != 0u;
        const bool want[16] = {
            true,
            false,
            !cy && !z,
            cy || z,
            !cy,
            cy,
            !z,
            z,
            !v,
            v,
            !n,
            n,
            (n && v) || (!n && !v),
            (n && !v) || (!n && v),
            (n && v && !z) || (!n && !v && !z),
            z || (n && !v) || (!n && v),
        };

        m68k_set_ccr(c, f);
        for (uint32_t cc = 0u; cc < 16u; cc++) {
            CHECK_EQ(m68k_cond(c, cc), want[cc]);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Addressing                                                          */
/* ------------------------------------------------------------------ */

static void test_addressing(void)
{
    /* D0 loaded through each mode, from memory where every long word is
     * its own address, so the value says what was addressed. A0 is DATA. */
    static const struct {
        insn_t i;
        uint32_t want;
        uint32_t a0;
    } k[] = {
        {{"move.l (%a0),%d0", 1u, {0x2010u}}, DATA, DATA},
        {{"move.l (%a0)+,%d0", 1u, {0x2018u}}, DATA, DATA + 4u},
        {{"move.l -(%a0),%d0", 1u, {0x2020u}}, DATA - 4u, DATA - 4u},
        {{"move.l (-8,%a0),%d0", 2u, {0x2028u, 0xFFF8u}}, DATA - 8u, DATA},
        {{"move.l (-128,%a0,%d2.l),%d0", 2u, {0x2030u, 0x2880u}}, DATA - 128u + 0x100u, DATA},
        /* a word index is sign extended: D3 is $1234FFF0 */
        {{"move.l (16,%a0,%d3.w),%d0", 2u, {0x2030u, 0x3010u}}, DATA, DATA},
        {{"move.l (4,%a0,%a1.w),%d0", 2u, {0x2030u, 0x9004u}}, DATA + 4u + 0x40u, DATA},
        {{"move.l 0x3010.w,%d0", 2u, {0x2038u, 0x3010u}}, 0x3010u, DATA},
        {{"move.l 0x3014.l,%d0", 3u, {0x2039u, 0x0000u, 0x3014u}}, 0x3014u, DATA},
        /* from the extension word's own address */
        {{"move.l (0x100,%pc),%d0", 2u, {0x203Au, 0x0100u}}, CODE + 2u + 0x100u, DATA},
        {{"move.l (0x20,%pc,%d2.l),%d0", 2u, {0x203Bu, 0x2820u}}, CODE + 2u + 0x20u + 0x100u, DATA},
        {{"move.l #0x89ABCDEF,%d0", 3u, {0x203Cu, 0x89ABu, 0xCDEFu}}, 0x89ABCDEFu, DATA},
        {{"lea (-2,%a0),%a2", 2u, {0x45E8u, 0xFFFEu}}, 0u, DATA},
    };

    for (unsigned i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const int was = g_failures;
        m68k_cpu_t *const c = fresh();

        for (uint32_t a = CODE; a < DATA + 0x1000u; a += 4u) {
            put(a, 4u, a);
        }
        /* $2102 and $2122 are not on a long boundary from CODE */
        put(CODE + 0x102u, 4u, CODE + 0x102u);
        put(CODE + 0x122u, 4u, CODE + 0x122u);
        code(CODE, &k[i].i);
        c->r[8] = DATA;
        c->r[9] = 0x00000040u;
        c->r[2] = 0x00000100u;
        c->r[3] = 0x1234FFF0u;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->r[0], k[i].want);
        CHECK_EQ(c->r[8], k[i].a0);
        CHECK_EQ(c->pc, CODE + 2u * k[i].i.n);
        if (g_failures != was) {
            fail_at(k[i].i.what);
        }
    }
    CHECK_EQ(core()->r[10], DATA - 2u); /* the LEA */
}

/* The awkward pairs: one register in both modes, the stack pointer's
 * bytes, an address register's own value stored through it. */
static void test_addressing_pairs(void)
{
    m68k_cpu_t *c = fresh();

    /* the source's step is over before the destination is worked out */
    code(CODE, &(insn_t){"move.b (%a0)+,(%a0)+", 1u, {0x10D8u}});
    put(DATA, 2u, 0xAB00u);
    c->r[8] = DATA;
    go(1u);
    CHECK_EQ(get(DATA, 2u), 0xABABu);
    CHECK_EQ(c->r[8], DATA + 2u);

    c = fresh();
    code(CODE, &(insn_t){"move.w (%a0)+,-(%a0)", 1u, {0x3118u}});
    put(DATA, 4u, 0x12345678u);
    c->r[8] = DATA;
    go(1u);
    CHECK_EQ(get(DATA, 4u), 0x12345678u);
    CHECK_EQ(c->r[8], DATA);

    /* a byte moves the stack pointer by two, and is the word's high byte */
    c = fresh();
    code(CODE, &(insn_t){"move.b %d0,-(%sp)", 1u, {0x1F00u}});
    code(CODE + 2u, &(insn_t){"move.b (%sp)+,%d1", 1u, {0x121Fu}});
    put(SSP - 2u, 2u, 0xFFFFu);
    c->r[0] = 0x55u;
    go(1u);
    CHECK_EQ(c->r[15], SSP - 2u);
    CHECK_EQ(get(SSP - 2u, 2u), 0x55FFu);
    go(1u);
    CHECK_EQ(c->r[15], SSP);
    CHECK_EQ(c->r[1], 0x55u);

    /* PRM, MOVE's -(An): the register as it was */
    c = fresh();
    code(CODE, &(insn_t){"move.l %a0,-(%a0)", 1u, {0x2108u}});
    c->r[8] = DATA;
    go(1u);
    CHECK_EQ(get(DATA - 4u, 4u), DATA);
    CHECK_EQ(c->r[8], DATA - 4u);

    /* MOVEA and the other address forms: 32 bits, and no flags */
    c = fresh();
    code(CODE, &(insn_t){"movea.w #-2,%a0", 2u, {0x307Cu, 0xFFFEu}});
    code(CODE + 4u, &(insn_t){"adda.w #-2,%a0", 2u, {0xD0FCu, 0xFFFEu}});
    code(CODE + 8u, &(insn_t){"subq.w #1,%a0", 1u, {0x5348u}});
    m68k_set_ccr(c, 0x15u);
    go(3u);
    CHECK_EQ(c->r[8], 0xFFFFFFFBu);
    CHECK_EQ(m68k_get_ccr(c), 0x15u);
    /* and CMPA compares 32 with the word extended */
    code(CODE + 10u, &(insn_t){"cmpa.w #-5,%a0", 2u, {0xB0FCu, 0xFFFBu}});
    go(1u);
    CHECK_EQ(m68k_get_ccr(c), X | Z);

    /* the bus is 24 bits wide and the register 32 */
    c = fresh();
    code(CODE, &(insn_t){"move.w %d0,(%a0)+", 1u, {0x30C0u}});
    c->r[0] = 0xCAFEu;
    c->r[8] = 0xFF000000u + DATA;
    go(1u);
    CHECK_EQ(get(DATA, 2u), 0xCAFEu);
    CHECK_EQ(c->r[8], 0xFF000002u + DATA);
}

static void test_movem_movep(void)
{
    m68k_cpu_t *c = fresh();

    /* down from A7, and the base as it was before */
    code(CODE, &(insn_t){"movem.l %d0/%d7/%a0/%a6,-(%a0)", 2u, {0x48E0u, 0x8182u}});
    c->r[0] = 0x11111111u;
    c->r[7] = 0x77777777u;
    c->r[14] = 0xEEEEEEEEu;
    c->r[8] = DATA;
    m68k_set_ccr(c, 0x1Fu);
    go(1u);
    CHECK_EQ(get(DATA - 4u, 4u), 0xEEEEEEEEu);
    CHECK_EQ(get(DATA - 8u, 4u), DATA);
    CHECK_EQ(get(DATA - 12u, 4u), 0x77777777u);
    CHECK_EQ(get(DATA - 16u, 4u), 0x11111111u);
    CHECK_EQ(c->r[8], DATA - 16u);
    CHECK_EQ(m68k_get_ccr(c), 0x1Fu);

    /* a word load fills the register, and a base in the list ends as the
     * address and not as what was read */
    c = fresh();
    code(CODE, &(insn_t){"movem.w (%a0)+,%d1/%a0-%a1", 2u, {0x4C98u, 0x0302u}});
    put(DATA, 2u, 0x8001u);
    put(DATA + 2u, 2u, 0x1234u);
    put(DATA + 4u, 2u, 0x7FFFu);
    c->r[8] = DATA;
    go(1u);
    CHECK_EQ(c->r[1], 0xFFFF8001u);
    CHECK_EQ(c->r[9], 0x00007FFFu);
    CHECK_EQ(c->r[8], DATA + 6u);

    /* on A7, as every function has it */
    c = fresh();
    code(CODE, &(insn_t){"movem.l %d0-%d1,-(%sp)", 2u, {0x48E7u, 0xC000u}});
    code(CODE + 4u, &(insn_t){"movem.l (%sp)+,%d2-%d3", 2u, {0x4CDFu, 0x000Cu}});
    c->r[0] = 0x11111111u;
    c->r[1] = 0x22222222u;
    go(1u);
    CHECK_EQ(c->r[15], SSP - 8u);
    go(1u);
    CHECK_EQ(c->r[2], 0x11111111u);
    CHECK_EQ(c->r[3], 0x22222222u);
    CHECK_EQ(c->r[15], SSP);

    /* the list comes before the mode's own word */
    c = fresh();
    code(CODE, &(insn_t){"movem.w %d0-%d1,(4,%a0)", 3u, {0x48A8u, 0x0003u, 0x0004u}});
    c->r[0] = 0xAAAA1111u;
    c->r[1] = 0xBBBB2222u;
    c->r[8] = DATA;
    go(1u);
    CHECK_EQ(get(DATA + 4u, 4u), 0x11112222u);
    CHECK_EQ(c->pc, CODE + 6u);

    c = fresh();
    code(CODE, &(insn_t){"movep.l %d0,(1,%a0)", 2u, {0x01C8u, 0x0001u}});
    code(CODE + 4u, &(insn_t){"movep.w (1,%a0),%d1", 2u, {0x0308u, 0x0001u}});
    memset(&g_ram[DATA], 0xFF, 10u);
    c->r[0] = 0x12345678u;
    c->r[1] = 0xAAAAAAAAu;
    c->r[8] = DATA;
    go(2u);
    CHECK_EQ(get(DATA, 4u), 0xFF12FF34u);
    CHECK_EQ(get(DATA + 4u, 4u), 0xFF56FF78u);
    CHECK_EQ(get(DATA + 8u, 1u), 0xFFu);
    CHECK_EQ(c->r[1], 0xAAAA1234u);
}

/* Any list, both ways and at both sizes: the registers it names, lowest
 * at the lowest address, nothing past them, and no other loaded. */
static void test_movem_lists(void)
{
    static const insn_t k[] = {{"movem.w %d0-%a7,(%a0)", 2u, {0x4890u, 0xFFFFu}}, {"movem.l %d0-%a7,(%a0)", 2u, {0x48D0u, 0xFFFFu}},
                               {"movem.w %d0-%a7,-(%a0)", 2u, {0x48A0u, 0xFFFFu}}, {"movem.l %d0-%a7,-(%a0)", 2u, {0x48E0u, 0xFFFFu}},
                               {"movem.w (%a0),%d0-%a7", 2u, {0x4C90u, 0xFFFFu}}, {"movem.l (%a0),%d0-%a7", 2u, {0x4CD0u, 0xFFFFu}}};
    m68k_cpu_t *const c = fresh();

    for (uint32_t n = 0u; n < 6u * 200u; n++) {
        const insn_t *const i = &k[n % 6u];
        const bool load = n % 6u >= 4u;
        const bool down = n % 6u == 2u || n % 6u == 3u;
        const uint32_t size = (n & 1u) ? 4u : 2u;
        const uint32_t list = (n < 6u) ? 0u : (n < 12u) ? 0xFFFFu : ((n * 0x9E3779B9u) >> 16);
        const uint16_t w[2] = {i->w[0], (uint16_t)list};
        uint32_t before[16];
        uint32_t at = DATA;
        m68k_insn_t d;
        unsigned count = 0u;

        for (uint32_t j = 0u; j < 16u; j++) {
            /* bit 15 of each half set in some and not in others */
            c->r[j] = 0x10203040u * (j + 1u) + 0x8000u * (j & 1u);
            count += (list >> (down ? 15u - j : j)) & 1u;
        }
        for (uint32_t j = 0u; j < 80u; j += 2u) {
            put(DATA + j, 2u, 0x7F00u + 0x1111u * (j & 15u));
        }
        c->r[8] = down ? DATA + size * count : DATA;
        memcpy(before, c->r, sizeof(before));
        m68k_decode(w[0], &d);
        CHECK(m68k_exec(c, &d, w, CODE));
        for (uint32_t j = 0u; j < 16u; j++) {
            const bool in = ((list >> (down ? 15u - j : j)) & 1u) != 0u;

            if (in) {
                const uint32_t v = get(at, size);
                const uint32_t ext = (size == 2u && (v & 0x8000u)) ? 0xFFFF0000u : 0u;

                CHECK_EQ(load ? c->r[j] : (before[j] & (0xFFFFFFFFu >> (32u - 8u * size))),
                         load ? (v | ext) : v);
                at += size;
            }
            if (!load || !in) {
                CHECK_EQ(c->r[j], (j == 8u && down) ? DATA : before[j]);
            }
        }
        CHECK_EQ(get(at, 2u), (0x7F00u + 0x1111u * ((at - DATA) & 15u)) & 0xFFFFu);
    }
}

/* The word operands of what is not one of the sizes: by how far they move
 * an address. */
static void test_word_operands(void)
{
    static const struct {
        insn_t i;
        int32_t by;
    } k[] = {
        {{"mulu.w (%a0)+,%d0", 1u, {0xC0D8u}}, 2},     {{"divu.w (%a0)+,%d0", 1u, {0x80D8u}}, 2},
        {{"divs.w -(%a0),%d0", 1u, {0x81E0u}}, -2},    {{"chk (%a0)+,%d1", 1u, {0x4398u}}, 2},
        {{"move.w (%a0)+,%ccr", 1u, {0x44D8u}}, 2},    {{"move.w (%a0)+,%sr", 1u, {0x46D8u}}, 2},
        {{"move.w %sr,(%a0)+", 1u, {0x40D8u}}, 2},     {{"move.w %sr,-(%a0)", 1u, {0x40E0u}}, -2},
        {{"tas (%a0)+", 1u, {0x4AD8u}}, 1},            {{"st -(%a0)", 1u, {0x50E0u}}, -1},
        {{"nbcd (%a0)+", 1u, {0x4818u}}, 1},           {{"btst %d0,(%a0)+", 1u, {0x0118u}}, 1},
        {{"bset #1,-(%a0)", 2u, {0x08E0u, 0x0001u}}, -1},       {{"roxr.w (%a0)+", 1u, {0xE4D8u}}, 2},
        {{"tas (%a7)+", 1u, {0x4ADFu}}, 0},
    };

    for (unsigned i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const int was = g_failures;
        m68k_cpu_t *const c = fresh();

        code(CODE, &k[i].i);
        put(DATA - 2u, 4u, 0x27002700u);
        c->r[8] = DATA;
        go(1u);
        CHECK_EQ(c->r[8], DATA + (uint32_t)k[i].by);
        CHECK_EQ(c->r[15], SSP + ((k[i].by == 0) ? 2u : 0u)); /* kept even */
        CHECK_EQ(c->retired, 1u);
        if (g_failures != was) {
            fail_at(k[i].i.what);
        }
    }
}

/* What a device sees: a long word as two words, the high one first, and
 * the read the 68000 makes before a CLR (PRM, CLR's note). */
static void test_bus_cycles(void)
{
    m68k_cpu_t *c = fresh();

    code(CODE, &(insn_t){"move.l %d0,(%a0)", 1u, {0x2080u}});
    code(CODE + 2u, &(insn_t){"clr.b (%a0)", 1u, {0x4210u}});
    c->r[0] = 0x12345678u;
    c->r[8] = DEV + 4u;
    go(2u);
    CHECK_EQ(g_dev.n, 4u);
    CHECK(g_dev.log[0].write && g_dev.log[1].write);
    CHECK_EQ(g_dev.log[0].size, 2u);
    CHECK_EQ(g_dev.log[0].off, 4u);
    CHECK_EQ(g_dev.log[0].val, 0x1234u);
    CHECK_EQ(g_dev.log[1].off, 6u);
    CHECK_EQ(g_dev.log[1].val, 0x5678u);
    CHECK(!g_dev.log[2].write);
    CHECK(g_dev.log[3].write);
    CHECK_EQ(g_dev.log[3].val, 0u);

    c = fresh();
    code(CODE, &(insn_t){"move.l (%a0),%d0", 1u, {0x2010u}});
    c->r[8] = DEV + 4u;
    go(1u);
    CHECK_EQ(g_dev.n, 2u);
    CHECK_EQ(g_dev.log[0].size, 2u);
    CHECK_EQ(g_dev.log[0].off, 4u);
    CHECK_EQ(g_dev.log[1].off, 6u);
    CHECK_EQ(c->r[0], 0x005A005Au);
}

/* Which half of a long word goes first, and what is read or stacked in what
 * order: only a device can tell, and the PRM does not. The offsets are the
 * tests/m68k-check model's. */
static void test_bus_order(void)
{
    static const struct {
        insn_t i;
        uint8_t a0; /* where in the device; A1 is 10H further */
        uint8_t n;
        uint8_t writes; /* of them, the last ones */
        uint8_t off[7];
    } k[] = {
        /* what was read goes back low half first */
        {{"add.l %d0,(%a0)", 1u, {0xD190u}}, 4u, 4u, 2u, {4u, 6u, 6u, 4u}},
        {{"addq.l #1,(%a0)", 1u, {0x5290u}}, 4u, 4u, 2u, {4u, 6u, 6u, 4u}},
        {{"clr.l (%a0)", 1u, {0x4290u}}, 4u, 4u, 2u, {4u, 6u, 6u, 4u}},
        /* and all that is under a stack pointer */
        {{"move.l %d0,-(%a0)", 1u, {0x2100u}}, 8u, 2u, 2u, {6u, 4u}},
        {{"move.l %d0,(%a0)+", 1u, {0x20C0u}}, 4u, 2u, 2u, {4u, 6u}},
        {{"move.l -(%a0),%d0", 1u, {0x2020u}}, 8u, 2u, 0u, {4u, 6u}},
        {{"movem.l %d0-%d1,-(%a0)", 2u, {0x48E0u, 0xC000u}}, 12u, 4u, 4u, {10u, 8u, 6u, 4u}},
        {{"movem.l %d0-%d1,(%a0)", 2u, {0x48D0u, 0x0003u}}, 4u, 4u, 4u, {4u, 6u, 8u, 10u}},
        {{"addx.l -(%a0),-(%a1)", 1u, {0xD388u}}, 8u, 6u, 2u, {6u, 4u, 22u, 20u, 22u, 20u}},
        {{"subx.l -(%a0),-(%a1)", 1u, {0x9388u}}, 8u, 6u, 2u, {6u, 4u, 22u, 20u, 22u, 20u}},
        /* but for a push that is not MOVE's */
        {{"pea (%a0)", 1u, {0x4850u}}, 0u, 2u, 2u, {28u, 30u}},
        {{"link %a0,#0", 2u, {0x4E50u, 0u}}, 0u, 2u, 2u, {28u, 30u}},
        /* one word more than it was asked for */
        {{"movem.w (%a0),%d0-%d1", 2u, {0x4C90u, 0x0003u}}, 4u, 3u, 0u, {4u, 6u, 8u}},
        {{"movem.l (%a0)+,%d0", 2u, {0x4CD8u, 0x0001u}}, 4u, 3u, 0u, {4u, 6u, 8u}},
        /* the frames: the pc's low half, SR, its high half */
        {{"trap #0", 1u, {0x4E40u}}, 0u, 3u, 3u, {30u, 26u, 28u}},
        {{"tst.w (%a0)", 1u, {0x4A50u}}, 1u, 7u, 7u, {30u, 26u, 28u, 24u, 22u, 18u, 20u}},
    };

    for (unsigned i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const int was = g_failures;
        m68k_cpu_t *const c = fresh();

        code(CODE, &k[i].i);
        c->r[0] = 0x12345678u;
        c->r[8] = DEV + k[i].a0;
        c->r[9] = DEV + k[i].a0 + 16u;
        c->r[15] = DEV + 32u;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(g_dev.n, k[i].n);
        for (uint32_t j = 0u; j < k[i].n; j++) {
            CHECK_EQ(g_dev.log[j].off, k[i].off[j]);
            CHECK_EQ(g_dev.log[j].size, 2u);
            CHECK_EQ(g_dev.log[j].write, j >= (uint32_t)k[i].n - k[i].writes);
        }
        if (i == 0u) { /* and each half where it belongs */
            CHECK_EQ(g_dev.log[2].val, 0x56D2u);
            CHECK_EQ(g_dev.log[3].val, 0x128Eu);
        }
        if (g_failures != was) {
            fail_at(k[i].i.what);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Control flow                                                        */
/* ------------------------------------------------------------------ */

static void test_flow(void)
{
    m68k_cpu_t *c = fresh();

    code(CODE, &(insn_t){"bsr.w .+0x100", 2u, {0x6100u, 0x00FEu}});
    go(1u);
    CHECK_EQ(c->pc, CODE + 0x100u);
    CHECK_EQ(c->r[15], SSP - 4u);
    CHECK_EQ(get(SSP - 4u, 4u), CODE + 4u);
    code(CODE + 0x100u, &(insn_t){"rts", 1u, {0x4E75u}});
    go(1u);
    CHECK_EQ(c->pc, CODE + 4u);
    CHECK_EQ(c->r[15], SSP);

    /* a branch not taken goes past its extension word */
    c = fresh();
    code(CODE, &(insn_t){"beq.w .+0x100", 2u, {0x6700u, 0x00FEu}});
    code(CODE + 4u, &(insn_t){"bne.s .-0x10", 1u, {0x66EEu}});
    go(1u);
    CHECK_EQ(c->pc, CODE + 4u);
    go(1u);
    CHECK_EQ(c->pc, CODE + 4u - 0x10u);

    /* DBcc: condition true falls through without counting; the count is a
     * word and the high half is another's */
    c = fresh();
    code(CODE, &(insn_t){"dbeq %d0,.-0x20", 2u, {0x57C8u, 0xFFDEu}});
    c->r[0] = 0xAAAA0001u;
    go(1u);
    CHECK_EQ(c->pc, CODE - 0x20u);
    CHECK_EQ(c->r[0], 0xAAAA0000u);
    c->pc = CODE;
    go(1u);
    CHECK_EQ(c->pc, CODE + 4u);
    CHECK_EQ(c->r[0], 0xAAAAFFFFu);
    c->pc = CODE;
    c->r[0] = 5u;
    m68k_set_ccr(c, Z);
    go(1u);
    CHECK_EQ(c->pc, CODE + 4u);
    CHECK_EQ(c->r[0], 5u);

    /* backwards */
    c = fresh();
    code(CODE, &(insn_t){"dbf %d0,.-0x100", 2u, {0x51C8u, 0xFEFEu}});
    c->r[0] = 1u;
    go(1u);
    CHECK_EQ(c->pc, CODE - 0x100u);
    c = fresh();
    code(CODE, &(insn_t){"bsr.w .-0x100", 2u, {0x6100u, 0xFEFEu}});
    go(1u);
    CHECK_EQ(c->pc, CODE - 0x100u);
    CHECK_EQ(get(SSP - 4u, 4u), CODE + 4u);
    CHECK_EQ(c->retired, 1u);

    /* JSR through a table: the return address is past the extension */
    c = fresh();
    code(CODE, &(insn_t){"jsr (2,%a0,%d0.w)", 2u, {0x4EB0u, 0x0002u}});
    c->r[8] = DATA;
    c->r[0] = 0xFFFEu;
    go(1u);
    CHECK_EQ(c->pc, DATA);
    CHECK_EQ(get(SSP - 4u, 4u), CODE + 4u);
    CHECK_EQ(c->retired, 1u);

    c = fresh();
    code(CODE, &(insn_t){"link %a6,#-8", 2u, {0x4E56u, 0xFFF8u}});
    code(CODE + 4u, &(insn_t){"unlk %a6", 1u, {0x4E5Eu}});
    c->r[14] = 0x12345678u;
    go(1u);
    CHECK_EQ(get(SSP - 4u, 4u), 0x12345678u);
    CHECK_EQ(c->r[14], SSP - 4u);
    CHECK_EQ(c->r[15], SSP - 12u);
    go(1u);
    CHECK_EQ(c->r[14], 0x12345678u);
    CHECK_EQ(c->r[15], SSP);
    /* LINK of the stack pointer stores it as it was, not as the PRM has it */
    c = fresh();
    code(CODE, &(insn_t){"link %a7,#0", 2u, {0x4E57u, 0x0000u}});
    go(1u);
    CHECK_EQ(get(SSP - 4u, 4u), SSP);
    CHECK_EQ(c->r[15], SSP - 4u);

    c = fresh();
    code(CODE, &(insn_t){"rtr", 1u, {0x4E77u}});
    c->r[15] = SSP - 6u;
    put(SSP - 6u, 2u, 0xFFFFu);
    put(SSP - 4u, 4u, DATA);
    go(1u);
    CHECK_EQ(c->pc, DATA);
    CHECK_EQ(m68k_get_sr(c), 0x271Fu); /* the condition codes and no more */
    CHECK_EQ(c->r[15], SSP);
}

/*
 * The same instruction on a register and in memory, each operation the
 * tables above hold on a register: the result, the flags, and nothing
 * else in memory. (A bit's number is modulo 8 in memory and a shift is by
 * one, so those are asked where that is the same thing.)
 */
static void test_memory_forms(void)
{
    static const struct {
        insn_t reg; /* D1 and D0 to D0 */
        insn_t mem; /* the same, D0 at (A0) or -(A0), D1 at -(A1)      */
        uint32_t size;
    } k[] = {
        {{"add.b %d1,%d0", 1u, {0xD001u}}, {"add.b %d1,(%a0)", 1u, {0xD310u}}, 1u},
        {{"add.l %d1,%d0", 1u, {0xD081u}}, {"add.l %d1,-(%a0)", 1u, {0xD3A0u}}, 4u},
        {{"sub.w %d1,%d0", 1u, {0x9041u}}, {"sub.w %d1,(%a0)", 1u, {0x9350u}}, 2u},
        {{"addx.b %d1,%d0", 1u, {0xD101u}}, {"addx.b -(%a1),-(%a0)", 1u, {0xD109u}}, 1u},
        {{"addx.l %d1,%d0", 1u, {0xD181u}}, {"addx.l -(%a1),-(%a0)", 1u, {0xD189u}}, 4u},
        {{"subx.w %d1,%d0", 1u, {0x9141u}}, {"subx.w -(%a1),-(%a0)", 1u, {0x9149u}}, 2u},
        {{"abcd %d1,%d0", 1u, {0xC101u}}, {"abcd -(%a1),-(%a0)", 1u, {0xC109u}}, 1u},
        {{"sbcd %d1,%d0", 1u, {0x8101u}}, {"sbcd -(%a1),-(%a0)", 1u, {0x8109u}}, 1u},
        {{"nbcd %d0", 1u, {0x4800u}}, {"nbcd (%a0)", 1u, {0x4810u}}, 1u},
        {{"neg.w %d0", 1u, {0x4440u}}, {"neg.w (%a0)", 1u, {0x4450u}}, 2u},
        {{"negx.l %d0", 1u, {0x4080u}}, {"negx.l -(%a0)", 1u, {0x40A0u}}, 4u},
        {{"and.w %d1,%d0", 1u, {0xC041u}}, {"and.w %d1,(%a0)", 1u, {0xC350u}}, 2u},
        {{"or.b %d1,%d0", 1u, {0x8001u}}, {"or.b %d1,-(%a0)", 1u, {0x8320u}}, 1u},
        {{"eor.l %d1,%d0", 1u, {0xB380u}}, {"eor.l %d1,(%a0)", 1u, {0xB390u}}, 4u},
        {{"not.b %d0", 1u, {0x4600u}}, {"not.b (%a0)", 1u, {0x4610u}}, 1u},
        {{"clr.l %d0", 1u, {0x4280u}}, {"clr.l (%a0)", 1u, {0x4290u}}, 4u},
        {{"tst.w %d0", 1u, {0x4A40u}}, {"tst.w -(%a0)", 1u, {0x4A60u}}, 2u},
        {{"tas %d0", 1u, {0x4AC0u}}, {"tas (%a0)", 1u, {0x4AD0u}}, 1u},
        {{"smi %d0", 1u, {0x5BC0u}}, {"smi -(%a0)", 1u, {0x5BE0u}}, 1u},
        {{"asl.w #1,%d0", 1u, {0xE340u}}, {"asl.w (%a0)", 1u, {0xE1D0u}}, 2u},
        {{"asr.w #1,%d0", 1u, {0xE240u}}, {"asr.w -(%a0)", 1u, {0xE0E0u}}, 2u},
        {{"lsl.w #1,%d0", 1u, {0xE348u}}, {"lsl.w (%a0)", 1u, {0xE3D0u}}, 2u},
        {{"lsr.w #1,%d0", 1u, {0xE248u}}, {"lsr.w (%a0)", 1u, {0xE2D0u}}, 2u},
        {{"roxl.w #1,%d0", 1u, {0xE350u}}, {"roxl.w (%a0)", 1u, {0xE5D0u}}, 2u},
        {{"roxr.w #1,%d0", 1u, {0xE250u}}, {"roxr.w -(%a0)", 1u, {0xE4E0u}}, 2u},
        {{"rol.w #1,%d0", 1u, {0xE358u}}, {"rol.w (%a0)", 1u, {0xE7D0u}}, 2u},
        {{"ror.w #1,%d0", 1u, {0xE258u}}, {"ror.w (%a0)", 1u, {0xE6D0u}}, 2u},
        {{"btst #5,%d0", 2u, {0x0800u, 0x0005u}}, {"btst #13,(%a0)", 2u, {0x0810u, 0x000Du}}, 1u},
        {{"bchg #0,%d0", 2u, {0x0840u, 0x0000u}}, {"bchg #8,-(%a0)", 2u, {0x0860u, 0x0008u}}, 1u},
        {{"bset #7,%d0", 2u, {0x08C0u, 0x0007u}}, {"bset #7,(%a0)", 2u, {0x08D0u, 0x0007u}}, 1u},
        {{"bclr #3,%d0", 2u, {0x0880u, 0x0003u}}, {"bclr #3,(%a0)", 2u, {0x0890u, 0x0003u}}, 1u},
        {{"move.w %sr,%d0", 1u, {0x40C0u}}, {"move.w %sr,(%a0)", 1u, {0x40D0u}}, 2u},
    };
    static const uint32_t v[] = {0u, 1u, 0x01234567u, 0x7FFF7F7Fu, 0x80008080u,
                                 0x99999999u, 0x55AA4545u, 0xFFFFFFFFu};
    const uint32_t nv = sizeof(v) / sizeof(v[0]);

    for (unsigned i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const int was = g_failures;
        const uint32_t size = k[i].size;
        const uint32_t mask = 0xFFFFFFFFu >> (32u - 8u * size);
        const uint32_t moved = (strstr(k[i].mem.what, "-(%a0)") != NULL) ? size : 0u;
        const uint32_t moved1 = (strstr(k[i].mem.what, "-(%a1)") != NULL) ? size : 0u;
        m68k_cpu_t *const c = fresh();

        for (uint32_t n = 0u; n < nv * nv * 32u && g_failures == was; n++) {
            const uint32_t s = v[n % nv];
            const uint32_t d = v[(n / nv) % nv];
            const uint32_t ccr = n / (nv * nv);
            const uint32_t want = exec1(c, &k[i].reg, s, d, ccr) & mask;
            const uint32_t f = m68k_get_ccr(c);

            put(DATA - 4u, 4u, 0xA5A5A5A5u);
            put(DATA + size, 4u, 0x5A5A5A5Au);
            put(DATA, size, d);
            put(DATA + 0x100u, size, s);
            c->r[8] = DATA + moved;
            c->r[9] = DATA + 0x100u + moved1;
            c->r[1] = s;
            c->r[0] = d;
            m68k_set_ccr(c, ccr);
            {
                m68k_insn_t in;

                m68k_decode(k[i].mem.w[0], &in);
                CHECK(m68k_exec(c, &in, k[i].mem.w, CODE));
            }
            CHECK_EQ(get(DATA, size), want);
            CHECK_EQ(m68k_get_ccr(c), f);
            CHECK_EQ(c->r[0], d);
            CHECK_EQ(c->r[8], DATA);
            CHECK_EQ(c->r[9], DATA + 0x100u);
            CHECK_EQ(get(DATA - 4u, 4u), 0xA5A5A5A5u);
            CHECK_EQ(get(DATA + size, 4u), 0x5A5A5A5Au);
        }
        if (g_failures != was) {
            fail_at(k[i].mem.what);
        }
    }
}

/* Every bit number a register can hold, in a long word and in a byte. */
static void test_bits(void)
{
    static const insn_t k[4][2] = {
        {{"btst %d1,%d0", 1u, {0x0300u}}, {"btst %d1,(%a0)", 1u, {0x0310u}}},
        {{"bchg %d1,%d0", 1u, {0x0340u}}, {"bchg %d1,(%a0)", 1u, {0x0350u}}},
        {{"bclr %d1,%d0", 1u, {0x0380u}}, {"bclr %d1,(%a0)", 1u, {0x0390u}}},
        {{"bset %d1,%d0", 1u, {0x03C0u}}, {"bset %d1,(%a0)", 1u, {0x03D0u}}},
    };
    m68k_cpu_t *const c = fresh();
    unsigned bad = 0u;

    for (unsigned op = 0u; op < 4u; op++) {
        for (uint32_t n = 0u; n < 256u; n++) {
            const uint32_t was = (n & 64u) ? 0xFFFFFFFFu : 0x5A5A5A5Au;
            const uint32_t ccr = (n & 128u) ? 0x1Fu : 0u;
            const uint32_t s = 0x100u + (n & 63u);

            for (unsigned mem = 0u; mem < 2u; mem++) {
                const unsigned bits = mem ? 8u : 32u;
                uint32_t want = 0u;
                bool set = false;
                uint32_t got;

                for (unsigned b = 0u; b < bits; b++) {
                    bool on = ((was >> b) & 1u) != 0u;

                    if (b == (n & 63u) % bits) {
                        set = on;
                        on = (op == 0u) ? on : (op == 1u) ? !on : op == 3u;
                    }
                    want += on ? 1u << b : 0u;
                }
                put(DATA, 1u, was);
                c->r[8] = DATA;
                got = exec1(c, &k[op][mem], s, was, ccr);
                compare(&k[op][mem], s, was, ccr, mem ? get(DATA, 1u) : got, want,
                        m68k_get_ccr(c), (ccr & ~Z) | (set ? 0u : Z), &bad);
            }
        }
    }
    CHECK_EQ(bad, 0u);
}

/* ------------------------------------------------------------------ */
/* Exceptions                                                          */
/* ------------------------------------------------------------------ */

/* A six-byte frame at the supervisor stack's top, and where it went. */
static void check_frame(uint32_t vector, uint32_t sp, uint32_t sr, uint32_t pc)
{
    const m68k_cpu_t *const c = core();

    CHECK_EQ(c->pc, HANDLER(vector));
    CHECK_EQ(c->r[15], sp - 6u);
    CHECK_EQ(get(sp - 6u, 2u), sr);
    CHECK_EQ(get(sp - 4u, 4u), pc);
    CHECK_EQ(c->sr_sys & (M68K_SR_S | M68K_SR_T), M68K_SR_S);
}

static void test_exceptions(void)
{
    /* From user state with flags set. `next`: the pc stacked is the one
     * after, which is how UM 6.3 tells a trap from a refusal. */
    static const struct {
        insn_t i;
        uint32_t vector;
        bool next;
        uint32_t ccr; /* going in, and what the frame holds */
        uint32_t ccr_out;
    } k[] = {
        {{"trap #0", 1u, {0x4E40u}}, 32u, true, 0x1Fu, 0x1Fu},
        {{"trap #15", 1u, {0x4E4Fu}}, 47u, true, 0u, 0u},
        {{"trapv", 1u, {0x4E76u}}, 7u, true, V, V},
        {{"divu.w %d5,%d0", 1u, {0x80C5u}}, 5u, true, X | C, X},
        /* CHK: N says which end; D0 is 5, D6 -1, D7 6 */
        {{"chk %d6,%d0", 1u, {0x4186u}}, 6u, true, N, 0u},
        {{"chk %d0,%d6", 1u, {0x4D80u}}, 6u, true, 0u, N},
        {{"chk %d0,%d7", 1u, {0x4F80u}}, 6u, true, N, 0u},
        /* and the other three are cleared, which the PRM leaves undefined */
        {{"chk %d0,%d6", 1u, {0x4D80u}}, 6u, true, 0x17u, X | N},
        {{"illegal", 1u, {0x4AFCu}}, 4u, false, 0u, 0u},
        {{"a 68020's `extb.l %d0`", 1u, {0x49C0u}}, 4u, false, 0u, 0u},
        {{"a 68010's `move.w %ccr,%d0`", 1u, {0x42C0u}}, 4u, false, 0u, 0u},
        {{"0xA000", 1u, {0xA000u}}, 10u, false, 0u, 0u},
        {{"0xF000", 1u, {0xF200u}}, 11u, false, 0u, 0u},
        {{"move.w %d0,%sr", 1u, {0x46C0u}}, 8u, false, C, C},
        {{"andi.w #0,%sr", 2u, {0x027Cu, 0x0000u}}, 8u, false, 0u, 0u},
        {{"ori.w #0,%sr", 2u, {0x007Cu, 0x0000u}}, 8u, false, 0u, 0u},
        {{"eori.w #0,%sr", 2u, {0x0A7Cu, 0x0000u}}, 8u, false, 0u, 0u},
        {{"move.l %a0,%usp", 1u, {0x4E60u}}, 8u, false, 0u, 0u},
        {{"move.l %usp,%a0", 1u, {0x4E68u}}, 8u, false, 0u, 0u},
        {{"rte", 1u, {0x4E73u}}, 8u, false, 0u, 0u},
        {{"stop #0x2000", 2u, {0x4E72u, 0x2000u}}, 8u, false, 0u, 0u},
        {{"reset", 1u, {0x4E70u}}, 8u, false, 0u, 0u},
    };

    for (unsigned i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const int was = g_failures;
        m68k_cpu_t *const c = fresh();

        code(CODE, &k[i].i);
        c->r[0] = 5u;
        c->r[6] = 0xFFFFFFFFu;
        c->r[7] = 6u;
        m68k_set_sr(c, k[i].ccr);
        CHECK_EQ(c->r[15], USP);
        CHECK_EQ(go(1u), 1u);
        check_frame(k[i].vector, SSP, k[i].ccr_out, CODE + (k[i].next ? 2u : 0u) +
                                                        (k[i].next ? 2u * k[i].i.n - 2u : 0u));
        CHECK_EQ(c->other_sp, USP);
        CHECK_EQ(c->retired, 0u);
        CHECK_EQ(c->r[0], 5u);
        /* and back */
        code(HANDLER(k[i].vector), &(insn_t){"rte", 1u, {0x4E73u}});
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(m68k_get_sr(c), k[i].ccr_out);
        CHECK_EQ(c->r[15], USP);
        CHECK_EQ(c->other_sp, SSP);
        if (g_failures != was) {
            fail_at(k[i].i.what);
        }
    }

    /* What does not trap: CHK at its bounds, TRAPV without V */
    {
        m68k_cpu_t *const c = fresh();

        code(CODE, &(insn_t){"chk %d1,%d0", 1u, {0x4181u}});
        code(CODE + 2u, &(insn_t){"chk %d1,%d2", 1u, {0x4581u}});
        code(CODE + 4u, &(insn_t){"trapv", 1u, {0x4E76u}});
        c->r[0] = 0xAAAA0007u;
        c->r[1] = 7u;
        go(3u);
        CHECK_EQ(c->pc, CODE + 6u);
        CHECK_EQ(c->retired, 3u);
    }
}

/* The fourteen bytes of a bus or address error (UM figure 6-7), under `sp`.
 * The word that says what was refused is made over the instruction's. */
static void check_group0(uint32_t vector, uint32_t sp, uint32_t access, uint32_t addr,
                         uint32_t raw, uint32_t sr, uint32_t pc)
{
    const m68k_cpu_t *const c = core();

    CHECK_EQ(c->pc, HANDLER(vector));
    CHECK_EQ(c->r[15], sp - 14u);
    CHECK_EQ(get(sp - 14u, 2u), (raw & 0xFFE0u) | access);
    CHECK_EQ(get(sp - 12u, 4u), addr);
    CHECK_EQ(get(sp - 8u, 2u), raw);
    CHECK_EQ(get(sp - 6u, 2u), sr);
    CHECK_EQ(get(sp - 4u, 4u), pc);
}

/*
 * `past` is how far beyond the instruction the pc in the frame is, which the
 * manual has as "unpredictable", 2 to 10 bytes; `periods` what the whole of
 * it took; `ccr` the condition codes stacked. For an address error they are
 * what SingleStepTests has for that addressing mode; it has no bus error,
 * and those are the same rules, which is a guess.
 */
static void test_group0(void)
{
    static const struct {
        insn_t i;
        uint32_t a0;
        bool user;
        uint32_t vector;
        uint32_t access;
        uint32_t addr;
        int32_t moved; /* A0, by this much */
        uint32_t past;
        uint32_t ccr;
        uint32_t periods;
    } k[] = {
        /* a word or a long word at an odd address, and a byte is neither */
        {{"move.w (%a0)+,%d0", 1u, {0x3018u}}, DATA + 1u, false, 3u, 0x15u, DATA + 1u, 2, 2u, 0x15u, 58u},
        {{"move.l (%a0)+,%d0", 1u, {0x2018u}}, DATA + 1u, false, 3u, 0x15u, DATA + 1u, 0, 2u, 0x15u, 58u},
        {{"tst.w -(%a0)", 1u, {0x4A60u}}, DATA + 1u, false, 3u, 0x15u, DATA - 1u, -2, 4u, 0x15u, 60u},
        {{"tst.l -(%a0)", 1u, {0x4AA0u}}, DATA + 1u, false, 3u, 0x15u, DATA - 3u, -4, 2u, 0x15u, 60u},
        {{"tst.w (4,%a0)", 2u, {0x4A68u, 0x0004u}}, DATA + 1u, false, 3u, 0x15u, DATA + 5u, 0, 2u, 0x15u, 62u},
        {{"tst.w 0x3001.l", 3u, {0x4A79u, 0x0000u, 0x3001u}}, 0u, false, 3u, 0x15u, 0x3001u, 0, 6u, 0x15u, 66u},
        {{"clr.w (%a0)", 1u, {0x4250u}}, DATA + 1u, false, 3u, 0x15u, DATA + 1u, 0, 2u, 0x15u, 58u},
        {{"unlk %a0", 1u, {0x4E58u}}, DATA + 1u, false, 3u, 0x15u, DATA + 1u, 0, 4u, 0x15u, 58u},
        /* MOVE's store: its flags first, and of a long as far as it was */
        {{"move.w %d0,(%a0)", 1u, {0x3080u}}, DATA + 1u, true, 3u, 0x01u, DATA + 1u, 0, 4u, X, 58u},
        {{"move.l %d0,(%a0)", 1u, {0x2080u}}, DATA + 1u, false, 3u, 0x05u, DATA + 1u, 0, 4u, 0x15u, 58u},
        {{"move.l %d0,(4,%a0)", 2u, {0x2140u, 0x0004u}}, DATA + 1u, false, 3u, 0x05u, DATA + 5u, 0, 4u, X | C, 62u},
        {{"move.l %d0,0x3001.l", 3u, {0x23C0u, 0x0000u, 0x3001u}}, 0u, false, 3u, 0x05u, 0x3001u, 0, 6u, X, 66u},
        {{"move.l %d0,-(%a0)", 1u, {0x2100u}}, DATA + 1u, false, 3u, 0x05u, DATA - 1u, 0, 4u, X, 62u},
        {{"tst.w (4,%a0,%d2.w)", 2u, {0x4A70u, 0x2004u}}, DATA + 1u, false, 3u, 0x15u, DATA + 5u, 0, 2u, 0x15u, 64u},
        /* both of two operands, and of a long word the low half first */
        {{"addx.w -(%a1),-(%a0)", 1u, {0xD149u}}, DATA + 1u, false, 3u, 0x15u, DATA - 1u, -2, 4u, 0x15u, 64u},
        {{"addx.l -(%a0),-(%a1)", 1u, {0xD388u}}, DATA + 1u, false, 3u, 0x15u, DATA - 1u, 0, 4u, 0x15u, 60u},
        {{"addx.l -(%a1),-(%a0)", 1u, {0xD189u}}, DATA + 1u, false, 3u, 0x15u, DATA - 1u, 0, 4u, 0x15u, 68u},
        {{"cmpm.l (%a0)+,(%a1)+", 1u, {0xB388u}}, DATA + 1u, false, 3u, 0x15u, DATA + 1u, 2, 4u, 0x15u, 58u},
        {{"movem.w (%a0),%d0-%d1", 2u, {0x4C90u, 0x0003u}}, DATA + 1u, false, 3u, 0x15u, DATA + 1u, 0, 6u, 0x15u, 62u},
        {{"movem.l %d0-%d1,-(%a0)", 2u, {0x48E0u, 0xC000u}}, DATA + 1u, false, 3u, 0x05u, DATA - 1u, 0, 6u, 0x15u, 62u},
        /* nothing there */
        {{"move.b (%a0)+,%d0", 1u, {0x1018u}}, HOLE + 1u, false, 2u, 0x15u, HOLE + 1u, 1, 2u, 0x15u, 58u},
        {{"move.b %d0,(%a0)", 1u, {0x1080u}}, HOLE, true, 2u, 0x01u, HOLE, 0, 4u, X, 58u},
        {{"tst.w (%a0)", 1u, {0x4A50u}}, HOLE, true, 2u, 0x11u, HOLE, 0, 2u, 0x1Fu, 58u},
        /* a program-space read: PC-relative data */
        {{"move.w (1,%pc,%d2.w),%d0", 2u, {0x303Bu, 0x2001u}}, 0u, false, 3u, 0x16u, CODE + 3u, 0, 2u, 0x15u, 64u},
        {{"move.w (1,%pc),%d0", 2u, {0x303Au, 0x0001u}}, 0u, false, 3u, 0x16u, CODE + 3u, 0, 2u, 0x15u, 62u},
        /* a jump to an odd address, from the instruction that jumps, with
         * nothing pushed or counted */
        {{"jmp (%a0)", 1u, {0x4ED0u}}, DATA + 1u, true, 3u, 0x12u, DATA + 1u, 0, 2u, 0x1Fu, 58u},
        {{"jsr (%a0)", 1u, {0x4E90u}}, DATA + 1u, false, 3u, 0x16u, DATA + 1u, 0, 2u, 0x15u, 58u},
        {{"jsr (4,%a0)", 2u, {0x4EA8u, 0x0004u}}, DATA + 1u, false, 3u, 0x16u, DATA + 5u, 0, 4u, 0x15u, 60u},
        {{"jsr 0x3001.l", 3u, {0x4EB9u, 0x0000u, 0x3001u}}, 0u, false, 3u, 0x16u, 0x3001u, 0, 6u, 0x15u, 62u},
        {{"jmp (4,%a0,%d2.w)", 2u, {0x4EF0u, 0x2004u}}, DATA + 1u, false, 3u, 0x16u, DATA + 5u, 0, 2u, 0x15u, 64u},
        {{"jmp 0x3001.w", 2u, {0x4EF8u, 0x3001u}}, 0u, false, 3u, 0x16u, 0x3001u, 0, 2u, 0x15u, 60u},
        {{"jmp (5,%pc)", 2u, {0x4EFAu, 0x0005u}}, 0u, false, 3u, 0x16u, CODE + 7u, 0, 2u, 0x15u, 60u},
        {{"jmp (5,%pc,%d2.w)", 2u, {0x4EFBu, 0x2005u}}, 0u, false, 3u, 0x16u, CODE + 7u, 0, 2u, 0x15u, 64u},
        {{"bra.s .+3", 1u, {0x6001u}}, 0u, false, 3u, 0x16u, CODE + 3u, 0, 2u, 0x15u, 60u},
        {{"beq.s .+3", 1u, {0x6701u}}, 0u, false, 3u, 0x16u, CODE + 3u, 0, 2u, 0x15u, 60u},
        {{"dbf %d0,.+3", 2u, {0x51C8u, 0x0001u}}, 0u, false, 3u, 0x16u, CODE + 3u, 0, 4u, 0x15u, 60u},
    };

    for (unsigned i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const int was = g_failures;
        m68k_cpu_t *const c = fresh();
        const uint32_t sys = k[i].user ? 0u : 0x2700u;

        code(CODE, &k[i].i);
        c->r[8] = k[i].a0;
        c->r[9] = DATA + 0x100u;
        c->r[0] = 0x55u;
        m68k_set_sr(c, k[i].user ? 0x001Fu : 0x2715u);
        CHECK_EQ(go(1u), 1u);
        check_group0(k[i].vector, SSP, k[i].access, k[i].addr, k[i].i.w[0],
                     sys | k[i].ccr, CODE + k[i].past);
        CHECK_EQ(c->r[8], k[i].a0 + (uint32_t)k[i].moved);
        CHECK_EQ(c->r[9], DATA + 0x100u - ((k[i].i.w[0] == 0xD149u)   ? 2u
                                           : (k[i].i.w[0] == 0xD189u) ? 4u
                                                                      : 0u));
        CHECK_EQ(c->r[0], 0x55u);
        CHECK_EQ(c->retired, 0u);
        CHECK_EQ64(c->cycles, k[i].periods);
        if (g_failures != was) {
            fail_at(k[i].i.what);
        }
    }

    /* A MOVE from memory, whose store comes after a load; A1's operand is a
     * long word with nothing in its low half, and that half is what a store
     * that has no word of its own to fetch has tested. */
    {
        static const struct {
            insn_t i;
            uint32_t a0;
            uint32_t a1;
            uint32_t addr;
            int32_t moved0;
            int32_t moved1;
            bool write;
            uint32_t past;
            uint32_t ccr;
            uint32_t periods;
        } m[] = {
            {{"move.l (%a1),(%a0)", 1u, {0x2091u}}, DATA + 1u, DATA, DATA + 1u, 0, 0, true, 4u, X | Z, 66u},
            {{"move.l (%a1),(%a0)+", 1u, {0x20D1u}}, DATA + 1u, DATA, DATA + 1u, 0, 0, true, 4u, X | Z, 66u},
            {{"move.l (%a1),(4,%a0)", 2u, {0x2151u, 0x0004u}}, DATA + 1u, DATA, DATA + 5u, 0, 0, true, 4u, X | N, 70u},
            {{"move.l (%a1),0x3001.w", 2u, {0x21D1u, 0x3001u}}, 0u, DATA, 0x3001u, 0, 0, true, 4u, X | N, 70u},
            {{"move.l (%a1),0x3001.l", 3u, {0x23D1u, 0x0000u, 0x3001u}}, 0u, DATA, 0x3001u, 0, 0, true, 4u, X | Z, 70u},
            {{"move.w (%a1)+,0x3001.l", 3u, {0x33D9u, 0x0000u, 0x3001u}}, 0u, DATA, 0x3001u, 0, 2, true, 4u, X | N, 66u},
            {{"move.w -(%a1),(%a0)", 1u, {0x30A1u}}, DATA + 1u, DATA + 2u, DATA + 1u, 0, -2, true, 4u, X | N, 64u},
            {{"move.w (2,%a1),(4,%a0)", 3u, {0x3169u, 0x0002u, 0x0004u}}, DATA + 1u, DATA, DATA + 5u, 0, 0, true, 6u, X | Z, 70u},
            /* and with another register than A0 */
            {{"move.w (%a0),(%a1)+", 1u, {0x32D0u}}, DATA, DATA + 1u, DATA + 1u, 0, 0, true, 4u, X | N, 62u},
            {{"tst.w (%a1)+", 1u, {0x4A59u}}, 0u, DATA + 1u, DATA + 1u, 0, 2, false, 2u, 0x15u, 58u},
            {{"tst.w -(%a1)", 1u, {0x4A61u}}, 0u, DATA + 1u, DATA - 1u, 0, -2, false, 4u, 0x15u, 60u},
        };

        for (unsigned i = 0u; i < sizeof(m) / sizeof(m[0]); i++) {
            const int was = g_failures;
            m68k_cpu_t *const c = fresh();

            code(CODE, &m[i].i);
            put(DATA, 4u, 0x80000000u);
            c->r[8] = m[i].a0;
            c->r[9] = m[i].a1;
            m68k_set_sr(c, 0x2715u);
            CHECK_EQ(go(1u), 1u);
            check_group0(3u, SSP, m[i].write ? 0x05u : 0x15u, m[i].addr, m[i].i.w[0],
                         0x2700u | m[i].ccr, CODE + m[i].past);
            CHECK_EQ(c->r[8], m[i].a0 + (uint32_t)m[i].moved0);
            CHECK_EQ(c->r[9], m[i].a1 + (uint32_t)m[i].moved1);
            CHECK_EQ64(c->cycles, m[i].periods);
            if (g_failures != was) {
                fail_at(m[i].i.what);
            }
        }
    }
    /* MOVE.W to -(An) stores behind the fetch of the instruction after it,
     * and that is the one its frame has */
    {
        m68k_cpu_t *const c = fresh();

        code(CODE, &(insn_t){"move.w %d0,-(%a1); nop", 2u, {0x3300u, 0x4E71u}});
        c->r[9] = DATA + 1u;
        CHECK_EQ(go(1u), 1u);
        check_group0(3u, SSP, 0x05u, DATA - 1u, 0x4E71u, 0x2704u, CODE + 4u);
        CHECK_EQ(c->r[9], DATA - 1u);
        CHECK_EQ64(c->cycles, 62u);
    }
    /* What has pushed or popped before it goes to an odd address */
    {
        m68k_cpu_t *c = fresh();

        code(CODE, &(insn_t){"bsr.s .+3", 1u, {0x6101u}});
        CHECK_EQ(go(1u), 1u);
        check_group0(3u, SSP - 4u, 0x16u, CODE + 3u, 0x6101u, 0x2700u, CODE + 3u);
        CHECK_EQ(get(SSP - 4u, 4u), CODE + 2u);
        CHECK_EQ64(c->cycles, 68u);

        c = fresh();
        code(CODE, &(insn_t){"rts", 1u, {0x4E75u}});
        put(SSP, 4u, DATA + 1u);
        CHECK_EQ(go(1u), 1u);
        check_group0(3u, SSP + 4u, 0x16u, DATA + 1u, 0x4E75u, 0x2700u, CODE + 2u);
        CHECK_EQ64(c->cycles, 66u);

        c = fresh();
        code(CODE, &(insn_t){"rtr", 1u, {0x4E77u}});
        put(SSP, 2u, 0x1Fu);
        put(SSP + 2u, 4u, DATA + 1u);
        CHECK_EQ(go(1u), 1u);
        check_group0(3u, SSP + 6u, 0x16u, DATA + 1u, 0x4E77u, 0x271Fu, CODE + 2u);
        CHECK_EQ64(c->cycles, 70u);
    }

    /* A long word whose second half is in the hole: the first is stored */
    {
        m68k_cpu_t *const c = fresh();

        code(CODE, &(insn_t){"move.l %d0,(%a0)", 1u, {0x2080u}});
        c->r[0] = 0x12345678u;
        c->r[8] = RAM_SIZE - 2u;
        go(1u);
        CHECK_EQ(c->pc, HANDLER(2));
        CHECK_EQ(get(RAM_SIZE - 2u, 2u), 0x1234u);
        CHECK_EQ(get(SSP - 12u, 4u), RAM_SIZE);
    }
    /* and is not where the second half goes first */
    {
        m68k_cpu_t *const c = fresh();

        code(CODE, &(insn_t){"move.l %d0,-(%a0)", 1u, {0x2100u}});
        c->r[0] = 0x12345678u;
        c->r[8] = RAM_SIZE + 2u;
        go(1u);
        CHECK_EQ(c->pc, HANDLER(2));
        CHECK_EQ(get(RAM_SIZE - 2u, 2u), 0u);
        CHECK_EQ(get(SSP - 12u, 4u), RAM_SIZE);
    }
    /* MOVEM's word too many, where there is none: loaded, and refused */
    {
        m68k_cpu_t *const c = fresh();

        code(CODE, &(insn_t){"movem.w (%a0)+,%d0", 2u, {0x4C98u, 0x0001u}});
        c->r[8] = RAM_SIZE - 2u;
        put(RAM_SIZE - 2u, 2u, 0x1234u);
        go(1u);
        CHECK_EQ(c->pc, HANDLER(2));
        CHECK_EQ(c->r[0], 0x1234u);
        CHECK_EQ(c->r[8], RAM_SIZE - 2u);
        CHECK_EQ(get(SSP - 12u, 4u), RAM_SIZE);
    }
    /* A fetch from the hole: a program read, and the pc is there */
    {
        m68k_cpu_t *const c = fresh();

        c->pc = HOLE;
        go(1u);
        CHECK_EQ(c->pc, HANDLER(2));
        CHECK_EQ(get(SSP - 14u, 2u) & 0x1Fu, 0x16u);
        CHECK_EQ(get(SSP - 12u, 4u), HOLE);
    }
}

/*
 * An access refused in every instruction that makes one: the vector, no
 * instruction retired, and what the instruction had not reached untouched
 * -- registers, memory and flags. What it had is the address registers of
 * two -(An), and MOVE's flags. From user state, so that the frame has a
 * stack where the instruction's own is the hole.
 *
 * `store`: again with the operand in ROM, where the load is let through
 * and the store refused.
 */
static void test_every_access_refused(void)
{
    static const struct {
        insn_t i;
        bool store;
    } k[] = {
        {{"move.w (%a0),%d0", 1u, {0x3010u}}, false},
        {{"move.w %d1,(%a0)", 1u, {0x3081u}}, true},
        {{"movea.w (%a0),%a1", 1u, {0x3250u}}, false},
        {{"movem.l %d0-%d7,(%a0)", 2u, {0x48D0u, 0x00FFu}}, true},
        {{"movem.l %d0-%d7,-(%a0)", 2u, {0x48E0u, 0xFF00u}}, true},
        {{"movem.l (%a0),%d0-%d7", 2u, {0x4CD0u, 0x00FFu}}, false},
        {{"movep.w %d0,(0,%a0)", 2u, {0x0188u, 0x0000u}}, true},
        {{"movep.l (0,%a0),%d0", 2u, {0x0148u, 0x0000u}}, false},
        {{"pea (%a1)", 1u, {0x4851u}}, false},
        {{"link %a1,#4", 2u, {0x4E51u, 0x0004u}}, false},
        {{"unlk %a0", 1u, {0x4E58u}}, false},
        {{"bsr.s .+4", 1u, {0x6102u}}, false},
        {{"jsr (%a1)", 1u, {0x4E91u}}, false},
        {{"rts", 1u, {0x4E75u}}, false},
        {{"rtr", 1u, {0x4E77u}}, false},
        {{"add.w %d1,(%a0)", 1u, {0xD350u}}, true},
        {{"add.w (%a0),%d0", 1u, {0xD050u}}, false},
        {{"sub.w %d1,(%a0)", 1u, {0x9350u}}, true},
        {{"sub.w (%a0),%d0", 1u, {0x9050u}}, false},
        {{"cmp.w (%a0),%d0", 1u, {0xB050u}}, false},
        {{"adda.w (%a0),%a1", 1u, {0xD2D0u}}, false},
        {{"cmpa.w (%a0),%a1", 1u, {0xB2D0u}}, false},
        {{"addx.w -(%a0),-(%a1)", 1u, {0xD348u}}, false},
        {{"subx.w -(%a1),-(%a0)", 1u, {0x9149u}}, true},
        {{"negx.w (%a0)", 1u, {0x4050u}}, true},
        {{"neg.w (%a0)", 1u, {0x4450u}}, true},
        {{"mulu.w (%a0),%d0", 1u, {0xC0D0u}}, false},
        {{"divs.w (%a0),%d0", 1u, {0x81D0u}}, false},
        {{"abcd -(%a0),-(%a1)", 1u, {0xC308u}}, false},
        {{"sbcd -(%a1),-(%a0)", 1u, {0x8109u}}, true},
        {{"nbcd (%a0)", 1u, {0x4810u}}, true},
        {{"and.w %d1,(%a0)", 1u, {0xC350u}}, true},
        {{"or.w (%a0),%d0", 1u, {0x8050u}}, false},
        {{"eor.w %d1,(%a0)", 1u, {0xB350u}}, true},
        {{"not.w (%a0)", 1u, {0x4650u}}, true},
        {{"clr.w (%a0)", 1u, {0x4250u}}, true},
        {{"tst.w (%a0)", 1u, {0x4A50u}}, false},
        {{"tas (%a0)", 1u, {0x4AD0u}}, true},
        {{"st (%a0)", 1u, {0x50D0u}}, true},
        {{"roxl.w (%a0)", 1u, {0xE5D0u}}, true},
        {{"btst #0,(%a0)", 2u, {0x0810u, 0x0000u}}, false},
        {{"bchg #0,(%a0)", 2u, {0x0850u, 0x0000u}}, true},
        {{"chk (%a0),%d0", 1u, {0x4190u}}, false},
        {{"move.w (%a0),%ccr", 1u, {0x44D0u}}, false},
        {{"move.w %sr,(%a0)", 1u, {0x40D0u}}, true},
    };

    for (unsigned n = 0u; n < 2u * sizeof(k) / sizeof(k[0]); n++) {
        const unsigned i = n / 2u;
        const bool rom = (n & 1u) != 0u;
        const int was = g_failures;
        m68k_cpu_t *c;
        uint32_t r[16];

        if (rom && !k[i].store) {
            continue;
        }
        c = fresh();
        code(CODE, &k[i].i);
        for (uint32_t j = 0u; j < 15u; j++) {
            c->r[j] = 0x11111111u * j;
        }
        c->r[8] = (rom ? ROM : HOLE) + 0x40u;
        c->r[9] = DATA + 0x40u;
        m68k_set_sr(c, X | V);
        c->r[15] = HOLE + 0x80u;
        memcpy(r, c->r, sizeof(r));
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(2));
        CHECK_EQ(c->retired, 0u);
        CHECK_EQ(c->r[15], SSP - 14u);
        CHECK_EQ(get(SSP - 14u, 2u) & 0x18u, rom ? 0u : (get(SSP - 14u, 2u) & 0x10u));
        CHECK_EQ(get(SSP - 6u, 2u), (k[i].i.w[0] == 0x3081u) ? X : (X | V));
        CHECK_EQ(c->other_sp, HOLE + 0x80u);
        if (k[i].i.w[0] == 0x4851u || k[i].i.w[0] == 0x6102u) {
            /* a push: no test has one, and the pc is the instruction after */
            CHECK_EQ(get(SSP - 4u, 4u), CODE + 2u * k[i].i.n);
        }
        for (uint32_t j = 0u; j < 15u; j++) {
            /* A0 has moved for the read refused; A1 for the one before */
            const bool two = strstr(k[i].i.what, "),-(%a") != NULL;
            const bool read = strstr(k[i].i.what, " -(%a1),") != NULL;
            const uint32_t by = (strstr(k[i].i.what, "x.w ") != NULL) ? 2u : 1u;

            CHECK_EQ(c->r[j],
                     r[j] - (((j == 9u && read) || (j == 8u && two && !rom)) ? by : 0u));
        }
        for (uint32_t j = 0u; j < sizeof(g_rom); j++) {
            CHECK(g_rom[j] == (uint8_t)(0x91u + j));
        }
        if (g_failures != was) {
            fail_at(k[i].i.what);
        }
    }

    /* RTE has only the supervisor's stack to read: the status word is its
     * last, and the frame of the fault goes over it */
    {
        m68k_cpu_t *const c = fresh();

        code(CODE, &(insn_t){"rte", 1u, {0x4E73u}});
        c->r[15] = RAM_SIZE - 2u;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(2));
        CHECK_EQ(c->retired, 0u);
        CHECK_EQ(get(RAM_SIZE - 12u, 4u), RAM_SIZE);
    }
    /* and MOVE to SR, which is privileged */
    {
        m68k_cpu_t *const c = fresh();

        code(CODE, &(insn_t){"move.w (%a0),%sr", 1u, {0x46D0u}});
        c->r[8] = HOLE;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(2));
        CHECK_EQ(c->retired, 0u);
        CHECK_EQ(m68k_get_sr(c), 0x2700u);
    }
}

/* A fetch refused in the middle: an instruction at the end of RAM. */
static void test_fetch_refused(void)
{
    m68k_cpu_t *c = fresh();

    /* move.l #0x1234....,%d0, whose last word is not there */
    put(RAM_SIZE - 4u, 4u, 0x203C1234u);
    c->pc = RAM_SIZE - 4u;
    m68k_set_sr(c, 0u);
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->pc, HANDLER(2));
    CHECK_EQ(c->retired, 0u);
    CHECK_EQ(c->r[0], 0u);
    CHECK_EQ(get(SSP - 14u, 2u) & 0x1Fu, 0x12u); /* the user's program */
    CHECK_EQ(get(SSP - 12u, 4u), RAM_SIZE);
    CHECK_EQ(get(SSP - 8u, 2u), 0x203Cu);
    CHECK_EQ(get(SSP - 4u, 4u), RAM_SIZE + 2u);

    /* the operation word itself: none to report */
    c = fresh();
    c->pc = HOLE;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(get(SSP - 8u, 2u), 0u);
    CHECK_EQ(get(SSP - 4u, 4u), HOLE + 2u);
}

/* A bus error taking a bus error stops the part for good (UM 6.3.9.1). */
static void test_double_fault(void)
{
    m68k_cpu_t *c = fresh();
    emu_cpu_status_t st;

    code(CODE, &(insn_t){"tst.w (%a0)", 1u, {0x4A50u}});
    c->r[8] = HOLE;
    c->r[15] = HOLE + 0x100u;
    CHECK_EQ(go(5u), 1u);
    CHECK_EQ(c->state, EMU_STATE_HALTED);
    emu_core_status(&g_core, &st);
    CHECK(st.faulted && st.fault_why != NULL);
    CHECK_EQ(c->pc, CODE); /* where it stopped, and no further */
    CHECK_EQ(go(5u), 0u);
    /* an interrupt does not wake it */
    m68k_set_nmi(c);
    CHECK_EQ(go(5u), 0u);
    CHECK_EQ(c->state, EMU_STATE_HALTED);

    /* and an odd vector is an address error of the exception's: I/N is 1,
     * and the stacked status the trap's own */
    c = fresh();
    code(CODE, &(insn_t){"illegal", 1u, {0x4AFCu}});
    put(4u * 4u, 4u, DATA + 1u);
    go(1u);
    CHECK_EQ(c->pc, HANDLER(3));
    CHECK_EQ(c->r[15], SSP - 6u - 14u);
    CHECK_EQ(get(SSP - 20u, 2u) & 0x1Fu, 0x1Eu);
    CHECK_EQ(get(SSP - 18u, 4u), DATA + 1u);
    CHECK_EQ(c->state, EMU_STATE_RUNNING);
}

/* ------------------------------------------------------------------ */
/* Tracing, interrupts and STOP                                        */
/* ------------------------------------------------------------------ */

static void test_trace_mode(void)
{
    m68k_cpu_t *c = fresh();

    /* after the instruction, with T in the frame and off in the handler */
    code(CODE, &(insn_t){"moveq #1,%d0", 1u, {0x7001u}});
    m68k_set_sr(c, 0x8000u);
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->r[0], 1u);
    CHECK_EQ(c->retired, 1u);
    check_frame(M68K_VEC_TRACE, SSP, 0x8000u, CODE + 2u);

    /* the bit as it was when the instruction began: setting it traces from
     * the next, and clearing it is still traced (UM 6.3.8) */
    c = fresh();
    code(CODE, &(insn_t){"ori.w #0x8000,%sr", 2u, {0x007Cu, 0x8000u}});
    code(CODE + 4u, &(insn_t){"andi.w #0x7FFF,%sr", 2u, {0x027Cu, 0x7FFFu}});
    go(1u);
    CHECK_EQ(c->pc, CODE + 4u);
    go(1u);
    check_frame(M68K_VEC_TRACE, SSP, 0x2700u, CODE + 8u);

    /* a traced trap: its frame, then the trace's, whose pc is the trap's
     * handler -- and a refused instruction is not traced, not having run */
    c = fresh();
    code(CODE, &(insn_t){"trap #3", 1u, {0x4E43u}});
    m68k_set_sr(c, 0x8000u);
    go(1u);
    CHECK_EQ(c->pc, HANDLER(M68K_VEC_TRACE));
    CHECK_EQ(c->r[15], SSP - 12u);
    CHECK_EQ(get(SSP - 4u, 4u), CODE + 2u);
    CHECK_EQ(get(SSP - 6u, 2u), 0x8000u);
    CHECK_EQ(get(SSP - 10u, 4u), HANDLER(35));
    CHECK_EQ(get(SSP - 12u, 2u), 0x2000u);
    c = fresh();
    code(CODE, &(insn_t){"illegal", 1u, {0x4AFCu}});
    m68k_set_sr(c, 0x8000u);
    go(1u);
    check_frame(M68K_VEC_ILLEGAL, SSP, 0x8000u, CODE);
}

static uint32_t g_iack_level;

static uint32_t iack_64(void *ctx, uint32_t level)
{
    (void)ctx;
    g_iack_level = level;
    return 64u + level;
}

static void test_interrupts(void)
{
    m68k_cpu_t *c = fresh();
    const emu_cpu_ops_t *const ops = g_core.ops;

    /* at the mask it waits, above it, it is taken; the mask becomes the
     * level and the frame holds the old one */
    code(CODE, &(insn_t){"moveq #1,%d0", 1u, {0x7001u}});
    code(CODE + 2u, &(insn_t){"andi.w #0xF4FF,%sr", 2u, {0x027Cu, 0xF4FFu}});
    m68k_set_sr(c, 0x2500u);
    ops->set_irq(g_core.cpu, 5u, true);
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->pc, CODE + 2u);
    go(1u); /* the mask to 4 */
    CHECK_EQ(m68k_get_sr(c), 0x2400u);
    CHECK_EQ(go(1u), 1u);
    check_frame(M68K_VEC_AUTO + 5u, SSP, 0x2400u, CODE + 6u);
    CHECK_EQ(m68k_get_sr(c), 0x2500u);
    CHECK_EQ(c->retired, 2u);

    /* still asserted when the handler returns: again, without an
     * instruction of the program between */
    code(HANDLER(M68K_VEC_AUTO + 5u), &(insn_t){"rte", 1u, {0x4E73u}});
    go(2u);
    check_frame(M68K_VEC_AUTO + 5u, SSP, 0x2400u, CODE + 6u);
    /* and dropped, the program goes on */
    ops->set_irq(g_core.cpu, 5u, false);
    code(CODE + 6u, &(insn_t){"moveq #2,%d1", 1u, {0x7202u}});
    go(2u);
    CHECK_EQ(c->r[1], 2u);
    CHECK_EQ(c->pc, CODE + 8u);

    /* the highest of several, and the device's vector */
    c = fresh();
    c->iack = iack_64;
    m68k_set_sr(c, 0x2000u);
    ops->set_irq(g_core.cpu, 2u, true);
    ops->set_irq(g_core.cpu, 6u, true);
    go(1u);
    CHECK_EQ(g_iack_level, 6u);
    check_frame(70u, SSP, 0x2000u, CODE);
    CHECK_EQ(m68k_get_sr(c), 0x2600u);
    c->iack = NULL;

    /* level 7 is an edge: through a mask of 7, once */
    c = fresh();
    code(CODE, &(insn_t){"nop", 1u, {0x4E71u}});
    code(HANDLER(M68K_VEC_AUTO + 7u), &(insn_t){"rte", 1u, {0x4E73u}});
    ops->set_irq(g_core.cpu, 7u, true);
    go(1u);
    check_frame(M68K_VEC_AUTO + 7u, SSP, 0x2700u, CODE);
    go(2u);
    CHECK_EQ(c->pc, CODE + 2u);
    /* held up and raised again it is not another; dropped and raised it is */
    ops->set_irq(g_core.cpu, 7u, true);
    code(CODE + 2u, &(insn_t){"move.w #0x2000,%sr", 2u, {0x46FCu, 0x2000u}});
    go(1u);
    CHECK_EQ(c->pc, CODE + 6u);
    ops->set_irq(g_core.cpu, 7u, false);
    ops->set_irq(g_core.cpu, 7u, true);
    ops->set_irq(g_core.cpu, 7u, false);
    go(2u); /* taken and returned from, and nothing more to take */
    CHECK_EQ(c->pc, CODE + 6u);
    code(CODE + 6u, &(insn_t){"nop", 1u, {0x4E71u}});
    go(1u);
    CHECK_EQ(c->pc, CODE + 8u);

    /* a traced instruction with one pending: the trace is taken, then the
     * interrupt before the trace handler's first instruction */
    c = fresh();
    code(CODE, &(insn_t){"nop", 1u, {0x4E71u}});
    m68k_set_sr(c, 0xA300u);
    go(1u);
    check_frame(M68K_VEC_TRACE, SSP, 0xA300u, CODE + 2u);
    ops->set_irq(g_core.cpu, 4u, true);
    go(1u);
    check_frame(M68K_VEC_AUTO + 4u, SSP - 6u, 0x2300u, HANDLER(M68K_VEC_TRACE));

    /* the console's, whose number is the platform's */
    c = fresh();
    m68k_set_sr(c, 0x2000u);
    ops->set_irq(g_core.cpu, M68K_UART_SOURCE, true);
    go(1u);
    CHECK_EQ(c->pc, HANDLER(M68K_VEC_AUTO + M68K_UART_LEVEL));
}

static void test_stop(void)
{
    m68k_cpu_t *c = fresh();
    emu_cpu_status_t st;

    code(CODE, &(insn_t){"stop #0x2300", 2u, {0x4E72u, 0x2300u}});
    CHECK_EQ(go(10u), 1u);
    CHECK_EQ(c->state, EMU_STATE_WFI);
    CHECK_EQ(emu_core_run(&g_core, 10u, NULL), EMU_RUN_WFI);
    CHECK_EQ(m68k_get_sr(c), 0x2300u);
    emu_core_status(&g_core, &st);
    CHECK(st.wakeable && !st.faulted);
    /* a level it masks does not wake it */
    m68k_set_line(c, 3u, true);
    CHECK_EQ(go(10u), 0u);
    CHECK_EQ(c->state, EMU_STATE_WFI);
    m68k_set_line(c, 4u, true);
    CHECK_EQ(go(1u), 1u);
    check_frame(M68K_VEC_AUTO + 4u, SSP, 0x2300u, CODE + 4u);
    CHECK_EQ(c->state, EMU_STATE_RUNNING);

    /* parked for good, which a runner may stop at */
    c = fresh();
    code(CODE, &(insn_t){"stop #0x2700", 2u, {0x4E72u, 0x2700u}});
    go(2u);
    emu_core_status(&g_core, &st);
    CHECK(!st.wakeable);

    /* traced, it does not wait (PRM, STOP) */
    c = fresh();
    code(CODE, &(insn_t){"stop #0x2300", 2u, {0x4E72u, 0x2300u}});
    m68k_set_sr(c, 0xA700u);
    go(1u);
    check_frame(M68K_VEC_TRACE, SSP, 0x2300u, CODE + 4u);
    CHECK_EQ(c->state, EMU_STATE_RUNNING);

    /* into user state: the stack is the user's from here */
    c = fresh();
    code(CODE, &(insn_t){"stop #0x0000", 2u, {0x4E72u, 0x0000u}});
    go(1u);
    CHECK_EQ(c->r[15], USP);
    m68k_set_line(c, 1u, true);
    go(1u);
    check_frame(M68K_VEC_AUTO + 1u, SSP, 0x0000u, CODE + 4u);
}

static unsigned g_resets;

static void count_reset(void *ctx)
{
    (void)ctx;
    g_resets++;
}

/* What only supervisor state may do, from it. */
static void test_supervisor(void)
{
    static const struct {
        insn_t i;
        uint32_t sr;
        uint32_t want;
    } k[] = {
        {{"andi.w #0xF31F,%sr", 2u, {0x027Cu, 0xF31Fu}}, 0x2715u, 0x2315u},
        {{"ori.w #0x0408,%sr", 2u, {0x007Cu, 0x0408u}}, 0x2311u, 0x2719u},
        {{"eori.w #0x0711,%sr", 2u, {0x0A7Cu, 0x0711u}}, 0x2310u, 0x2401u},
        {{"move.w %d1,%sr", 1u, {0x46C1u}}, 0x2700u, 0x2015u},
    };
    m68k_cpu_t *c;

    for (unsigned i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        c = fresh();
        code(CODE, &k[i].i);
        c->r[1] = 0xBBBB58F5u & 0xFFFF7FFFu; /* bits the 68000 has none for */
        m68k_set_sr(c, k[i].sr);
        go(1u);
        if (i == 3u) {
            CHECK_EQ(m68k_get_sr(c), 0x0015u); /* 0x58F5: no S */
            CHECK_EQ(c->r[15], USP);
        } else {
            CHECK_EQ(m68k_get_sr(c), k[i].want);
            CHECK_EQ(c->r[15], SSP);
        }
        CHECK_EQ(c->retired, 1u);
        CHECK_EQ(c->pc, CODE + 2u * k[i].i.n);
    }

    c = fresh();
    code(CODE, &(insn_t){"move.l %a0,%usp", 1u, {0x4E60u}});
    code(CODE + 2u, &(insn_t){"move.l %usp,%a1", 1u, {0x4E69u}});
    c->r[8] = 0x1234u;
    go(2u);
    CHECK_EQ(c->other_sp, 0x1234u);
    CHECK_EQ(c->r[9], 0x1234u);
    CHECK_EQ(c->r[15], SSP);
    /* asked from outside, whichever stack is in A7 */
    CHECK_EQ(m68k_get_usp(c), 0x1234u);
    m68k_set_usp(c, 0x1236u);
    CHECK_EQ(c->other_sp, 0x1236u);
    m68k_set_sr(c, 0u);
    CHECK_EQ(m68k_get_usp(c), 0x1236u);
    m68k_set_usp(c, 0x1238u);
    CHECK_EQ(c->r[15], 0x1238u);
    CHECK_EQ(c->other_sp, SSP);

    /* RESET is a pin: the machine's to act on, the core unchanged */
    c = fresh();
    code(CODE, &(insn_t){"reset", 1u, {0x4E70u}});
    code(CODE + 2u, &(insn_t){"reset", 1u, {0x4E70u}});
    c->reset_out = count_reset;
    g_resets = 0u;
    go(1u);
    CHECK_EQ(g_resets, 1u);
    c->reset_out = NULL;
    go(1u);
    CHECK_EQ(g_resets, 1u);
    CHECK_EQ(c->pc, CODE + 4u);
    CHECK_EQ(c->retired, 2u);
}

/* Which exceptions an instruction makes itself, to a trace: the frame of
 * the one, then the trace's, whose pc is the handler's. A refusal has none. */
static void test_traced_traps(void)
{
    static const struct {
        insn_t i;
        uint32_t vector;
        bool traced;
    } k[] = {
        {{"illegal", 1u, {0x4AFCu}}, 4u, false},
        {{"divu.w %d5,%d0", 1u, {0x80C5u}}, 5u, true},
        {{"chk %d1,%d0", 1u, {0x4181u}}, 6u, true},
        {{"trapv", 1u, {0x4E76u}}, 7u, true},
        {{"reset", 1u, {0x4E70u}}, 8u, false},
        {{"0xA000", 1u, {0xA000u}}, 10u, false},
        {{"0xF000", 1u, {0xF000u}}, 11u, false},
        {{"trap #0", 1u, {0x4E40u}}, 32u, true},
        {{"trap #15", 1u, {0x4E4Fu}}, 47u, true},
        {{"tst.w (%a0)", 1u, {0x4A50u}}, 2u, false},
    };

    for (unsigned i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        const int was = g_failures;
        m68k_cpu_t *const c = fresh();

        code(CODE, &k[i].i);
        c->r[0] = 0x8000u;
        c->r[8] = HOLE;
        m68k_set_sr(c, 0x8300u | V);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, k[i].traced ? HANDLER(M68K_VEC_TRACE) : HANDLER(k[i].vector));
        CHECK_EQ(c->sr_sys, 0x2300u);
        CHECK_EQ(c->retired, 0u);
        if (k[i].traced) {
            CHECK_EQ(get(SSP - 10u, 4u), HANDLER(k[i].vector));
            CHECK_EQ(c->r[15], SSP - 12u);
        }
        if (g_failures != was) {
            fail_at(k[i].i.what);
        }
    }
}

/* What a reset leaves of a core that was in the middle of everything. */
static void test_reset(void)
{
    m68k_cpu_t *c = fresh();
    const emu_cpu_ops_t *const ops = g_core.ops;
    uint32_t done = 9u;

    CHECK(g_bus.big_endian);
    for (uint32_t i = 0u; i < 16u; i++) {
        c->r[i] = 0xFFFFFFFFu;
    }
    m68k_set_sr(c, 0x801Fu);
    c->r[15] = 0xFFFFFFFFu;
    c->exc_group = 2u;
    for (uint32_t i = 1u; i < 8u; i++) {
        ops->set_irq(g_core.cpu, i, true);
    }
    m68k_set_nmi(c);
    emu_core_reset(&g_core, CODE + 1u);
    for (uint32_t i = 0u; i < 16u; i++) {
        CHECK_EQ(c->r[i], 0u);
    }
    CHECK_EQ(c->other_sp, 0u);
    CHECK_EQ(m68k_get_sr(c), 0x2700u);
    CHECK_EQ(c->pc, CODE);
    CHECK_EQ(c->exc_group, 0u);
    code(CODE, &(insn_t){"move.w #0x2000,%sr", 2u, {0x46FCu, 0x2000u}});
    code(CODE + 4u, &(insn_t){"nop", 1u, {0x4E71u}});
    c->r[15] = SSP;
    CHECK_EQ(go(2u), 2u);
    CHECK_EQ(c->pc, CODE + 6u); /* no line, no NMI and no trace left */

    /* The vectors, then an odd pc, and none there to read */
    c = fresh();
    put(0u, 4u, SSP - 2u);
    put(4u, 4u, DATA);
    CHECK(m68k_cpu_reset_vectors(c));
    CHECK_EQ(c->r[15], SSP - 2u);
    CHECK_EQ(c->pc, DATA);
    c = fresh();
    put(0u, 4u, SSP);
    put(4u, 4u, DATA + 1u);
    CHECK(!m68k_cpu_reset_vectors(c));
    CHECK_EQ(c->state, EMU_STATE_HALTED);
    CHECK_EQ(emu_core_run(&g_core, 5u, &done), EMU_RUN_HALTED);
    CHECK_EQ(done, 0u);
    c = fresh();
    emu_bus_init(&g_bus);
    emu_bus_set_big_endian(&g_bus, true);
    CHECK(emu_bus_add_ram(&g_bus, "ram", DATA, g_ram, 0x100u));
    CHECK(!m68k_cpu_reset_vectors(c));
    CHECK_EQ(c->state, EMU_STATE_HALTED);
}

/*
 * A vector the bus refuses, in a table that is not all there: an access of
 * the exception's own, supervisor data, and in the middle of an
 * instruction only for the ones an instruction makes (UM 6.3.9.1).
 */
static void test_vector_refused(void)
{
    static const struct {
        insn_t i;
        uint32_t vector;
        uint32_t access;
        uint32_t odd; /* and when the vector is there and is odd */
    } k[] = {
        {{"trap #4", 1u, {0x4E44u}}, 36u, 0x15u, 0x16u},
        {{"trap #15", 1u, {0x4E4Fu}}, 47u, 0x15u, 0x16u},
        {{"nop", 1u, {0x4E71u}}, 68u, 0x1Du, 0x1Eu}, /* an interrupt's */
    };

    for (unsigned n = 0u; n < 6u; n++) {
        const unsigned i = n / 2u;
        const bool odd = (n & 1u) != 0u;
        const int was = g_failures;
        m68k_cpu_t *const c = fresh();

        code(CODE, &k[i].i);
        if (odd) {
            put(4u * k[i].vector, 4u, DATA + 1u);
        } else {
            emu_bus_init(&g_bus);
            emu_bus_set_big_endian(&g_bus, true);
            CHECK(emu_bus_add_ram(&g_bus, "low", 0u, g_ram, 0x90u));
            CHECK(emu_bus_add_ram(&g_bus, "ram", 0x200u, g_ram + 0x200u,
                                  RAM_SIZE - 0x200u));
        }
        if (i == 2u) {
            c->iack = iack_64;
            m68k_set_sr(c, 0x2000u);
            m68k_set_line(c, 4u, true);
        }
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(odd ? 3 : 2));
        CHECK_EQ(c->r[15], SSP - 20u);
        CHECK_EQ(get(SSP - 20u, 2u), odd ? k[i].odd : k[i].access);
        CHECK_EQ(get(SSP - 18u, 4u), odd ? DATA + 1u : 4u * k[i].vector);
        CHECK_EQ(get(SSP - 14u, 2u), 0u);
        c->iack = NULL;
        if (g_failures != was) {
            fail_at(k[i].i.what);
        }
    }
}

/* ------------------------------------------------------------------ */
/* The frontend's own edges                                            */
/* ------------------------------------------------------------------ */

static unsigned g_sys_n;
static emu_syscall_t g_sys;

static bool sys_hook(emu_cpu_t *cpu, emu_syscall_t *sc, void *user)
{
    (void)cpu;
    (void)user;
    g_sys = *sc;
    g_sys_n++;
    sc->ret = 0x1234u;
    return true;
}

static char g_text[1024];

static void collect(void *ctx, const char *t)
{
    (void)ctx;
    strncat(g_text, t, sizeof(g_text) - strlen(g_text) - 1u);
}

#if EMU_ENABLE_TRACE /* build-matrix.sh's host-m68k is the row that has it */
static struct {
    unsigned n;
    uint32_t pc;
    uint64_t raw;
    uint32_t bytes;
} g_seen;

static void seen(emu_cpu_t *cpu, uint32_t pc, uint64_t raw, uint32_t bytes, void *user)
{
    (void)cpu;
    (void)user;
    g_seen.n++;
    g_seen.pc = pc;
    g_seen.raw = raw;
    g_seen.bytes = bytes;
}

/* What the trace hook is given: the words, the first lowest, as the
 * disassembler wants them. */
static void test_trace_hook(void)
{
    m68k_cpu_t *const c = fresh();

    code(CODE, &(insn_t){"nop", 1u, {0x4E71u}});
    code(CODE + 2u, &(insn_t){"move.l #0x12345678,(0x3000).l", 5u, {0x23FCu, 0x1234u, 0x5678u, 0x0000u, 0x3000u}});
    g_core.ops->set_trace(g_core.cpu, seen, NULL);
    memset(&g_seen, 0, sizeof(g_seen));
    go(1u);
    CHECK_EQ(g_seen.n, 1u);
    CHECK_EQ64(g_seen.raw, 0x4E71u);
    CHECK_EQ(g_seen.bytes, 2u);
    go(1u);
    CHECK_EQ(g_seen.pc, CODE + 2u);
    CHECK_EQ64(g_seen.raw, 0x00005678123423FCull);
    CHECK_EQ(g_seen.bytes, 10u);
    g_core.ops->set_trace(g_core.cpu, NULL, NULL);
    CHECK_EQ(c->retired, 2u);
}
#endif

/* The register dump and the accessors under it, whole. */
static void test_dump(void)
{
    m68k_cpu_t *const c = fresh();
    const emu_cpu_ops_t *const ops = g_core.ops;

    for (uint32_t i = 0u; i < 16u; i++) {
        ops->reg_write(g_core.cpu, i, 0x01234567u + i);
        CHECK_EQ(ops->reg_read(g_core.cpu, i), 0x01234567u + i);
    }
    ops->reg_write(g_core.cpu, 16u, 9u);
    CHECK_EQ(ops->reg_read(g_core.cpu, 16u), 0u);
    CHECK_EQ(c->other_sp, USP);
    CHECK(strcmp(ops->reg_name(0u), "d0") == 0 && strcmp(ops->reg_name(15u), "a7") == 0);
    CHECK(strcmp(ops->reg_name(16u), "?") == 0);

    c->pc = 0x89ABCDEEu;
    m68k_set_sr(c, 0xA000u | X | V);
    g_text[0] = '\0';
    ops->dump(g_core.cpu, collect, NULL);
    CHECK(strcmp(g_text, "\n  pc 89abcdee  sr a012  supervisor, traced  X--V-  usp 00007000"
                         "\n  d0 01234567  d1 01234568  d2 01234569  d3 0123456a"
                         "\n  d4 0123456b  d5 0123456c  d6 0123456d  d7 0123456e"
                         "\n  a0 0123456f  a1 01234570  a2 01234571  a3 01234572"
                         "\n  a4 01234573  a5 01234574  a6 01234575  a7 01234576\n") == 0);
    m68k_set_sr(c, N | Z | C);
    g_text[0] = '\0';
    ops->dump(g_core.cpu, collect, NULL);
    CHECK(strstr(g_text, "  sr 000d  user  -NZ-C  ssp 01234576\n") != NULL);
    CHECK(strstr(g_text, "a7 00007000\n") != NULL);
}

static void test_frontend(void)
{
    m68k_cpu_t *c = fresh();
    const emu_cpu_ops_t *const ops = g_core.ops;
    const emu_gdb_target_t *const gdb = ops->gdb_target();
    emu_boot_info_t boot = {.ram_base = 0x4000u, .ram_size = 0x3000u};

    CHECK_EQ(ops->elf_machine, 4u);
    CHECK(emu_frontend_for_elf(4u) == ops);
    CHECK(ops->guest_map != NULL);
    CHECK_EQ(emu_guest_ram_size(ops->guest_map, 0x01000000u), 0x7F0000u);
    CHECK_EQ(emu_guest_ram_size(ops->guest_map, 0x10000u), 0x10000u);

    /* TRAP #0 is the platform's from supervisor state, D0 and D1 up */
    code(CODE, &(insn_t){"trap #0", 1u, {0x4E40u}});
    ops->set_syscall(g_core.cpu, sys_hook, NULL);
    g_sys_n = 0u;
    c->r[0] = 64u;
    c->r[1] = 1u;
    c->r[2] = 2u;
    c->r[3] = 3u;
    c->r[4] = 4u;
    go(1u);
    CHECK_EQ(g_sys_n, 1u);
    CHECK_EQ(g_sys.nr, 64u);
    CHECK_EQ(g_sys.arg[0], 1u);
    CHECK_EQ(g_sys.arg[1], 2u);
    CHECK_EQ(g_sys.arg[2], 3u);
    CHECK_EQ(g_sys.arg[3], 4u);
    CHECK_EQ(c->r[0], 0x1234u);
    CHECK_EQ(c->pc, CODE + 2u);
    CHECK_EQ(c->retired, 1u);
    /* and the guest's kernel's from user state */
    c->pc = CODE;
    m68k_set_sr(c, 0u);
    go(1u);
    CHECK_EQ(g_sys_n, 1u);
    CHECK_EQ(c->pc, HANDLER(32));
    ops->set_syscall(g_core.cpu, NULL, NULL);

    /* a flat image starts from its vectors, an ELF from its entry */
    c = fresh();
    put(0u, 4u, 0x5000u);
    put(4u, 4u, DATA);
    emu_core_reset(&g_core, 0u);
    emu_core_boot(&g_core, &boot);
    CHECK_EQ(c->pc, DATA);
    CHECK_EQ(c->r[15], 0x5000u);
    emu_core_reset(&g_core, CODE);
    emu_core_boot(&g_core, &boot);
    CHECK_EQ(c->pc, CODE);
    CHECK_EQ(c->r[15], 0x7000u);

    /* a first vector of zero is the loader's stack, on a long word */
    c = fresh();
    put(0u, 4u, 0u);
    put(4u, 4u, DATA);
    boot.ram_size = 0x3007u;
    emu_core_reset(&g_core, 0u);
    emu_core_boot(&g_core, &boot);
    CHECK_EQ(c->pc, DATA);
    CHECK_EQ(c->r[15], 0x7004u);
    /* and a vector that cannot be one stops it there */
    put(4u, 4u, DATA + 1u);
    emu_core_reset(&g_core, 0u);
    emu_core_boot(&g_core, &boot);
    CHECK_EQ(c->state, EMU_STATE_HALTED);
    CHECK_EQ(c->r[15], 0u);

    /* one instruction a step, and none of a core halted from outside */
    c = fresh();
    code(CODE, &(insn_t){"nop", 1u, {0x4E71u}});
    code(CODE + 2u, &(insn_t){"nop", 1u, {0x4E71u}});
    (void)ops->step(g_core.cpu);
    CHECK_EQ(c->pc, CODE + 2u);
    ops->halt(g_core.cpu);
    CHECK_EQ(go(1u), 0u);
    CHECK_EQ(c->pc, CODE + 2u);

    /* the sources a platform may raise: levels, the console, no other */
    for (uint32_t i = 0u; i < 64u; i++) {
        const uint32_t level = (i == M68K_UART_SOURCE) ? M68K_UART_LEVEL : (i < 8u) ? i : 0u;

        c = fresh();
        m68k_set_sr(c, 0x2000u);
        code(CODE, &(insn_t){"nop", 1u, {0x4E71u}});
        ops->set_irq(g_core.cpu, i, true);
        go(1u);
        CHECK_EQ(c->pc, level ? HANDLER(M68K_VEC_AUTO + level) : CODE + 2u);
    }
    c = fresh();
    ops->set_nmi(g_core.cpu);
    go(1u);
    CHECK_EQ(c->pc, HANDLER(M68K_VEC_AUTO + 7u));

    /* gdb: SR through `ps` moves the stacks, and the pc stays even */
    c = fresh();
    CHECK_EQ(gdb->nregs, 18u);
    gdb->reg_set(g_core.cpu, 16u, 0x0015u);
    CHECK_EQ(gdb->reg_get(g_core.cpu, 15u), USP);
    CHECK_EQ(gdb->reg_get(g_core.cpu, 16u), 0x15u);
    gdb->reg_set(g_core.cpu, 17u, DATA + 1u);
    CHECK_EQ(gdb->pc_get(g_core.cpu), DATA);
    CHECK_EQ(gdb->reg_get(g_core.cpu, 17u), DATA);
    CHECK_EQ(gdb->reg_get(g_core.cpu, 18u), 0u);

    /* a RAM the code changes under the decode cache: an entry is the
     * operation word's, wherever it is */
    c = fresh();
    code(CODE, &(insn_t){"moveq #1,%d0", 1u, {0x7001u}});
    go(1u);
    code(CODE, &(insn_t){"moveq #2,%d0", 1u, {0x7002u}});
    c->pc = CODE;
    go(1u);
    CHECK_EQ(c->r[0], 2u);

    /* what the last word of a five-word instruction prints as */
    {
        char b[64];

        (void)m68k_disasm(b, sizeof(b), 0u, 0x56781234000023FCull, 10u);
        CHECK(strcmp(b, "movel #4660,0x5678????") == 0);
        (void)m68k_disasm(b, sizeof(b), 0x100u, 0x4E71u, 2u);
        CHECK(strcmp(b, "nop") == 0);
    }
    for (uint32_t i = 0u; i < (uint32_t)M68K_OP_COUNT; i++) {
        CHECK(strcmp(m68k_op_name(i), "?") != 0);
    }
}

/* ------------------------------------------------------------------ */
/* Clock periods, against the User's Manual's section 8                */
/* ------------------------------------------------------------------ */

/* Tables 8-2 and 8-3 as they are printed: a row a source, a column a
 * destination, both in the order of the modes' encodings. */
static void test_cycles_move(void)
{
    /* Dn An (An) (An)+ -(An) d16(An) d8(An,Xn) xxx.W xxx.L */
    static const uint8_t k_word[12][9] = {
        {4, 4, 8, 8, 8, 12, 14, 12, 16},          /* Dn */
        {4, 4, 8, 8, 8, 12, 14, 12, 16},          /* An */
        {8, 8, 12, 12, 12, 16, 18, 16, 20},       /* (An) */
        {8, 8, 12, 12, 12, 16, 18, 16, 20},       /* (An)+ */
        {10, 10, 14, 14, 14, 18, 20, 18, 22},     /* -(An) */
        {12, 12, 16, 16, 16, 20, 22, 20, 24},     /* d16(An) */
        {14, 14, 18, 18, 18, 22, 24, 22, 26},     /* d8(An,Xn) */
        {12, 12, 16, 16, 16, 20, 22, 20, 24},     /* xxx.W */
        {16, 16, 20, 20, 20, 24, 26, 24, 28},     /* xxx.L */
        {12, 12, 16, 16, 16, 20, 22, 20, 24},     /* d16(PC) */
        {14, 14, 18, 18, 18, 22, 24, 22, 26},     /* d8(PC,Xn) */
        {8, 8, 12, 12, 12, 16, 18, 16, 20},       /* #<data> */
    };
    /* its d16(PC) to xxx.L is printed 32(5/2), which is six reads */
    static const uint8_t k_long[12][9] = {
        {4, 4, 12, 12, 12, 16, 18, 16, 20},
        {4, 4, 12, 12, 12, 16, 18, 16, 20},
        {12, 12, 20, 20, 20, 24, 26, 24, 28},
        {12, 12, 20, 20, 20, 24, 26, 24, 28},
        {14, 14, 22, 22, 22, 26, 28, 26, 30},
        {16, 16, 24, 24, 24, 28, 30, 28, 32},
        {18, 18, 26, 26, 26, 30, 32, 30, 34},
        {16, 16, 24, 24, 24, 28, 30, 28, 32},
        {20, 20, 28, 28, 28, 32, 34, 32, 36},
        {16, 16, 24, 24, 24, 28, 30, 28, 32},
        {18, 18, 26, 26, 26, 30, 32, 30, 34},
        {12, 12, 20, 20, 20, 24, 26, 24, 28},
    };
    static const uint8_t k_size[3] = {1u, 3u, 2u}; /* byte, word, long */

    for (uint32_t z = 0u; z < 3u; z++) {
        for (uint32_t s = 0u; s < 12u; s++) {
            for (uint32_t to = 0u; to < 9u; to++) {
                const uint32_t from = (s < 7u) ? (s << 3) | 1u : 0x38u | (s - 7u);
                const uint32_t into = (to < 7u) ? (2u << 3) | to : ((to - 7u) << 3) | 7u;
                const uint32_t w = ((uint32_t)k_size[z] << 12) | (into << 6) | from;
                m68k_insn_t d;

                if (z == 0u && (s == 1u || to == 1u)) {
                    continue; /* no byte in an address register */
                }
                m68k_decode((uint16_t)w, &d);
                CHECK(d.op == (uint8_t)((to == 1u) ? M68K_OP_MOVEA : M68K_OP_MOVE));
                if (d.cycles != ((z == 2u) ? k_long : k_word)[s][to]) {
                    printf("  %04x: %u clocks, the table has %u\n", (unsigned)w,
                           d.cycles, ((z == 2u) ? k_long : k_word)[s][to]);
                    CHECK(false);
                }
            }
        }
    }
}

/* Table 8-1, through every instruction that is "+ the address": one row
 * an addressing mode. */
static void test_cycles_address(void)
{
    static const struct {
        uint16_t ea;
        uint8_t word;
        uint8_t l;
    } k[] = {
        {0x10u, 4, 8},   {0x18u, 4, 8},   {0x20u, 6, 10}, {0x28u, 8, 12},
        {0x30u, 10, 14}, {0x38u, 8, 12},  {0x39u, 12, 16},
        {0x3Au, 8, 12},  {0x3Bu, 10, 14}, {0x3Cu, 4, 8},
    };
    /* the operation words, with the time in front of the +, and the size */
    static const struct {
        uint16_t w;
        uint8_t base;
        bool l;
        bool alterable; /* no PC-relative or immediate operand */
    } op[] = {
        {0xD040u, 4, false, false},   /* add.w <ea>,d0 */
        {0xD080u, 6, true, false},    /* add.l <ea>,d0 */
        {0xD0C0u, 8, false, false},   /* adda.w <ea>,a0 */
        {0xD1C0u, 6, true, false},    /* adda.l <ea>,a0 */
        {0xD140u, 8, false, true},    /* add.w d0,<ea> */
        {0xD180u, 12, true, true},    /* add.l d0,<ea> */
        {0x9000u, 4, false, false},   /* sub.b <ea>,d0 */
        {0x9180u, 12, true, true},    /* sub.l d0,<ea> */
        {0xC040u, 4, false, false},   /* and.w <ea>,d0 */
        {0x8180u, 12, true, true},    /* or.l d0,<ea> */
        {0xB140u, 8, false, true},    /* eor.w d0,<ea> */
        {0xB040u, 4, false, false},   /* cmp.w <ea>,d0 */
        {0xB080u, 6, true, false},    /* cmp.l <ea>,d0 */
        {0xB0C0u, 6, false, false},   /* cmpa.w <ea>,a0 */
        {0xB1C0u, 6, true, false},    /* cmpa.l <ea>,a0 */
        {0x80C0u, 0, false, false},   /* divu, and what the data takes */
        {0x81C0u, 0, false, false},   /* divs */
        {0xC0C0u, 38, false, false},  /* mulu, and 2n */
        {0xC1C0u, 38, false, false},  /* muls */
        {0x0640u, 12, false, true},   /* addi.w */
        {0x0680u, 20, true, true},    /* addi.l */
        {0x0280u, 20, true, true},    /* andi.l */
        {0x0C40u, 8, false, true},    /* cmpi.w */
        {0x0C80u, 12, true, true},    /* cmpi.l */
        {0x5240u, 8, false, true},    /* addq.w */
        {0x5380u, 12, true, true},    /* subq.l */
        {0x4240u, 8, false, true},    /* clr.w */
        {0x4280u, 12, true, true},    /* clr.l */
        {0x4800u, 8, false, true},    /* nbcd */
        {0x4440u, 8, false, true},    /* neg.w */
        {0x4080u, 12, true, true},    /* negx.l */
        {0x4640u, 8, false, true},    /* not.w */
        {0x57C0u, 8, false, true},    /* seq */
        {0x4AC0u, 10, false, true},   /* tas; the manual's 14, see decode */
        {0x4A40u, 4, false, true},    /* tst.w */
        {0x4A80u, 4, true, true},     /* tst.l */
        {0xE1C0u, 8, false, true},    /* asl.w <ea> */
        {0xE4C0u, 8, false, true},    /* roxr.w <ea> */
        {0x0140u, 8, false, true},    /* bchg d0,<ea> */
        {0x0180u, 8, false, true},    /* bclr */
        {0x01C0u, 8, false, true},    /* bset */
        {0x0840u, 12, false, true},   /* bchg #n,<ea> */
        {0x0880u, 12, false, true},   /* bclr */
        {0x0800u, 8, false, true},    /* btst #n,<ea> */
        {0x0100u, 4, false, true},    /* btst d0,<ea> */
        {0x4180u, 10, false, false},  /* chk */
        {0x40C0u, 8, false, true},    /* move sr,<ea> */
        {0x44C0u, 12, false, false},  /* move <ea>,ccr */
        {0x46C0u, 12, false, false},  /* move <ea>,sr */
    };

    for (uint32_t o = 0u; o < sizeof(op) / sizeof(op[0]); o++) {
        for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
            const uint16_t w = (uint16_t)(op[o].w | k[i].ea);
            uint32_t want = op[o].base + (op[o].l ? k[i].l : k[i].word);
            m68k_insn_t d;

            if (op[o].alterable && k[i].ea > 0x39u) {
                continue;
            }
            /* **: 8 for a long whose operand is immediate */
            if (k[i].ea == 0x3Cu && (w == 0xD0BCu || w == 0xD1FCu)) {
                want += 2u;
            }
            m68k_decode(w, &d);
            CHECK(d.op != (uint8_t)M68K_OP_ILLEGAL);
            if (d.cycles != want) {
                printf("  %04x: %u clocks, the tables have %u\n", w, d.cycles,
                       (unsigned)want);
                CHECK(false);
            }
        }
    }
}

/* What the data decides, and everything without an operand in memory:
 * run, and the clock read. */
static void test_cycles_run(void)
{
    static const struct {
        insn_t i;
        uint32_t d0;
        uint32_t d1;
        uint32_t ccr;
        uint16_t cycles;
    } k[] = {
        /* table 8-4, registers; ** a long's 8 */
        {{"add.w %d1,%d0", 1u, {0xD041u}}, 0, 0, 0, 4},
        {{"add.l %d1,%d0", 1u, {0xD081u}}, 0, 0, 0, 8},
        {{"adda.w %d1,%a0", 1u, {0xD0C1u}}, 0, 0, 0, 8},
        {{"adda.l %d1,%a0", 1u, {0xD1C1u}}, 0, 0, 0, 8},
        {{"and.l %d1,%d0", 1u, {0xC081u}}, 0, 0, 0, 8},
        {{"cmp.l %d1,%d0", 1u, {0xB081u}}, 0, 0, 0, 6},
        {{"cmpa.w %d1,%a0", 1u, {0xB0C1u}}, 0, 0, 0, 6},
        {{"eor.w %d1,%d0", 1u, {0xB340u}}, 0, 0, 0, 4},
        {{"eor.l %d1,%d0", 1u, {0xB380u}}, 0, 0, 0, 8},
        {{"or.b %d1,%d0", 1u, {0x8001u}}, 0, 0, 0, 4},
        /* 38 + 2n: the ones, and the changes of bit from a 0 below */
        {{"mulu %d1,%d0", 1u, {0xC0C1u}}, 0, 0xFFFF0000, 0, 38},
        {{"mulu %d1,%d0", 1u, {0xC0C1u}}, 0xFFFF, 0xFFFF, 0, 70},
        {{"mulu %d1,%d0", 1u, {0xC0C1u}}, 0, 0x8001, 0, 42},
        {{"muls %d1,%d0", 1u, {0xC1C1u}}, 0, 0, 0, 38},
        {{"muls %d1,%d0", 1u, {0xC1C1u}}, 0, 0x5555, 0, 70},
        {{"muls %d1,%d0", 1u, {0xC1C1u}}, 0, 0xFFFF, 0, 40},
        {{"muls %d1,%d0", 1u, {0xC1C1u}}, 0, 0x8000, 0, 40},
        {{"muls %d1,%d0", 1u, {0xC1C1u}}, 0, 0x7FFF, 0, 42},
        /* the table's 140 and 158 are the most; these are SingleStepTests' */
        {{"divu %d1,%d0", 1u, {0x80C1u}}, 0x52C8434E, 0x64B2, 0, 120},
        {{"divu %d1,%d0", 1u, {0x80C1u}}, 0x660BE3BB, 0xD1EB, 0, 104},
        {{"divu %d1,%d0", 1u, {0x80C1u}}, 0x6C2186D9, 0x9030, 0, 90},
        {{"divu %d1,%d0", 1u, {0x80C1u}}, 0x6BE81EC0, 0x451D, 0, 10},
        {{"divs %d1,%d0", 1u, {0x81C1u}}, 0x06470657, 0x869F, 0, 138},
        {{"divs %d1,%d0", 1u, {0x81C1u}}, 0x012A692C, 0x0281, 0, 132},
        {{"divs %d1,%d0", 1u, {0x81C1u}}, 0xE8854A82, 0x425A, 0, 140},
        {{"divs %d1,%d0", 1u, {0x81C1u}}, 0xE9F123BA, 0xBEA8, 0, 138},
        {{"divs %d1,%d0", 1u, {0x81C1u}}, 0xA0D3273D, 0x7902, 0, 142},
        {{"divs %d1,%d0", 1u, {0x81C1u}}, 0x7C8259CF, 0xEE80, 0, 16},
        {{"divs %d1,%d0", 1u, {0x81C1u}}, 0x906FD3AB, 0x4078, 0, 18},
        /* and the ends of the range: all zeros, all ones */
        {{"divu %d1,%d0", 1u, {0x80C1u}}, 0, 1, 0, 136},
        {{"divu %d1,%d0", 1u, {0x80C1u}}, 0xFFFEFFFF, 0xFFFF, 0, 76},
        {{"divs %d1,%d0", 1u, {0x81C1u}}, 0, 1, 0, 150},
        {{"divs %d1,%d0", 1u, {0x81C1u}}, 0xFFFFFFFF, 0x7FFF, 0, 156},
        {{"divs %d1,%d0", 1u, {0x81C1u}}, 0xFFFF0001, 1, 0, 126},
        /* a subtraction that leaves nothing, and the first that is early */
        {{"divu %d1,%d0", 1u, {0x80C1u}}, 2, 1, 0, 134},
        {{"divs %d1,%d0", 1u, {0x81C1u}}, 0x00010000, 1, 0, 16},
        /* table 8-5 */
        {{"addi.w #1,%d0", 2u, {0x0640u, 0x0001u}}, 0, 0, 0, 8},
        {{"addi.l #1,%d0", 3u, {0x0680u, 0x0000u, 0x0001u}}, 0, 0, 0, 16},
        {{"andi.b #1,%d0", 2u, {0x0200u, 0x0001u}}, 0, 0, 0, 8},
        {{"andi.l #1,%d0", 3u, {0x0280u, 0x0000u, 0x0001u}}, 0, 0, 0, 16}, /* not 14 */
        {{"cmpi.w #1,%d0", 2u, {0x0C40u, 0x0001u}}, 0, 0, 0, 8},
        {{"cmpi.l #1,%d0", 3u, {0x0C80u, 0x0000u, 0x0001u}}, 0, 0, 0, 14},
        {{"eori.l #1,%d0", 3u, {0x0A80u, 0x0000u, 0x0001u}}, 0, 0, 0, 16},
        {{"ori.l #1,%d0", 3u, {0x0080u, 0x0000u, 0x0001u}}, 0, 0, 0, 16},
        {{"subi.l #1,%d0", 3u, {0x0480u, 0x0000u, 0x0001u}}, 0, 0, 0, 16},
        {{"moveq #1,%d0", 1u, {0x7001u}}, 0, 0, 0, 4},
        {{"addq.w #1,%d0", 1u, {0x5240u}}, 0, 0, 0, 4},
        {{"addq.l #1,%d0", 1u, {0x5280u}}, 0, 0, 0, 8},
        {{"subq.w #1,%a0", 1u, {0x5348u}}, 0, 0, 0, 8},
        {{"addq.l #1,%a0", 1u, {0x5288u}}, 0, 0, 0, 8},
        /* table 8-6 */
        {{"clr.w %d0", 1u, {0x4240u}}, 0, 0, 0, 4},
        {{"clr.l %d0", 1u, {0x4280u}}, 0, 0, 0, 6},
        {{"nbcd %d0", 1u, {0x4800u}}, 0, 0, 0, 6},
        {{"neg.b %d0", 1u, {0x4400u}}, 0, 0, 0, 4},
        {{"negx.l %d0", 1u, {0x4080u}}, 0, 0, 0, 6},
        {{"not.l %d0", 1u, {0x4680u}}, 0, 0, 0, 6},
        {{"seq %d0", 1u, {0x57C0u}}, 0, 0, 0, 4},
        {{"seq %d0", 1u, {0x57C0u}}, 0, 0, Z, 6},
        {{"seq 0x3000.w", 2u, {0x57F8u, 0x3000u}}, 0, 0, 0, 16},
        {{"seq 0x3000.w", 2u, {0x57F8u, 0x3000u}}, 0, 0, Z, 16},
        {{"tas %d0", 1u, {0x4AC0u}}, 0, 0, 0, 4},
        {{"tst.l %d0", 1u, {0x4A80u}}, 0, 0, 0, 4},
        /* table 8-7: the count of 8, of a register, and what of it counts */
        {{"asl.w #1,%d0", 1u, {0xE340u}}, 0, 0, 0, 8},
        {{"lsr.b #8,%d0", 1u, {0xE008u}}, 0, 0, 0, 22},
        {{"ror.l #8,%d0", 1u, {0xE098u}}, 0, 0, 0, 24},
        {{"roxl.w %d1,%d0", 1u, {0xE370u}}, 0, 0, 0, 6},
        {{"asr.l %d1,%d0", 1u, {0xE2A0u}}, 0, 63, 0, 134},
        {{"rol.w %d1,%d0", 1u, {0xE378u}}, 0, 0xFFFFFF43, 0, 12},
        /* table 8-8 */
        {{"bchg %d1,%d0", 1u, {0x0340u}}, 0, 31, 0, 8},
        {{"bclr %d1,%d0", 1u, {0x0380u}}, 0, 31, 0, 10},
        {{"bset %d1,%d0", 1u, {0x03C0u}}, 0, 31, 0, 8},
        {{"btst %d1,%d0", 1u, {0x0300u}}, 0, 31, 0, 6},
        {{"bchg #31,%d0", 2u, {0x0840u, 0x001Fu}}, 0, 0, 0, 12},
        {{"bclr #31,%d0", 2u, {0x0880u, 0x001Fu}}, 0, 0, 0, 14},
        {{"bset #31,%d0", 2u, {0x08C0u, 0x001Fu}}, 0, 0, 0, 12},
        {{"btst #31,%d0", 2u, {0x0800u, 0x001Fu}}, 0, 0, 0, 10},
        /* which has the most: a bit of the low half takes 2 fewer */
        {{"bchg %d1,%d0", 1u, {0x0340u}}, 0, 15, 0, 6},
        {{"bchg %d1,%d0", 1u, {0x0340u}}, 0, 48, 0, 8},
        {{"bclr %d1,%d0", 1u, {0x0380u}}, 0, 32, 0, 8},
        {{"bset %d1,%d0", 1u, {0x03C0u}}, 0, 15, 0, 6},
        {{"btst %d1,%d0", 1u, {0x0300u}}, 0, 15, 0, 6},
        {{"bchg #15,%d0", 2u, {0x0840u, 0x000Fu}}, 0, 0, 0, 10},
        {{"bclr #47,%d0", 2u, {0x0880u, 0x002Fu}}, 0, 0, 0, 12},
        {{"bset #16,%d0", 2u, {0x08C0u, 0x0010u}}, 0, 0, 0, 12},
        {{"btst %d1,#85", 2u, {0x033Cu, 0x0055u}}, 0, 0, 0, 10}, /* not 8 */
        /* table 8-9 */
        {{"beq.s .+0x10", 1u, {0x670Eu}}, 0, 0, Z, 10},
        {{"beq.s .+0x10", 1u, {0x670Eu}}, 0, 0, 0, 8},
        {{"beq.w .+0x100", 2u, {0x6700u, 0x00FEu}}, 0, 0, Z, 10},
        {{"beq.w .+0x100", 2u, {0x6700u, 0x00FEu}}, 0, 0, 0, 12},
        {{"bra.s .+0x10", 1u, {0x600Eu}}, 0, 0, 0, 10},
        {{"bra.w .+0x100", 2u, {0x6000u, 0x00FEu}}, 0, 0, 0, 10},
        {{"bsr.s .+0x10", 1u, {0x610Eu}}, 0, 0, 0, 18},
        {{"bsr.w .+0x100", 2u, {0x6100u, 0x00FEu}}, 0, 0, 0, 18},
        {{"dbeq %d0,.+0x10", 2u, {0x57C8u, 0x000Eu}}, 5, 0, Z, 12},
        {{"dbeq %d0,.+0x10", 2u, {0x57C8u, 0x000Eu}}, 5, 0, 0, 10},
        {{"dbeq %d0,.+0x10", 2u, {0x57C8u, 0x000Eu}}, 0, 0, 0, 14},
        /* table 8-10 */
        {{"jmp (%a0)", 1u, {0x4ED0u}}, 0, 0, 0, 8},
        {{"jmp (4,%a0)", 2u, {0x4EE8u, 0x0004u}}, 0, 0, 0, 10},
        {{"jmp (4,%a0,%d1.w)", 2u, {0x4EF0u, 0x1004u}}, 0, 0, 0, 14},
        {{"jmp 0x3000.w", 2u, {0x4EF8u, 0x3000u}}, 0, 0, 0, 10},
        {{"jmp 0x3000.l", 3u, {0x4EF9u, 0x0000u, 0x3000u}}, 0, 0, 0, 12},
        {{"jmp (4,%pc)", 2u, {0x4EFAu, 0x0004u}}, 0, 0, 0, 10},
        {{"jmp (4,%pc,%d1.w)", 2u, {0x4EFBu, 0x1004u}}, 0, 0, 0, 14},
        {{"jsr (%a0)", 1u, {0x4E90u}}, 0, 0, 0, 16},
        {{"jsr (4,%a0)", 2u, {0x4EA8u, 0x0004u}}, 0, 0, 0, 18},
        {{"jsr (4,%a0,%d1.w)", 2u, {0x4EB0u, 0x1004u}}, 0, 0, 0, 22},
        {{"jsr 0x3000.w", 2u, {0x4EB8u, 0x3000u}}, 0, 0, 0, 18},
        {{"jsr 0x3000.l", 3u, {0x4EB9u, 0x0000u, 0x3000u}}, 0, 0, 0, 20},
        {{"jsr (4,%pc)", 2u, {0x4EBAu, 0x0004u}}, 0, 0, 0, 18},
        {{"jsr (4,%pc,%d1.w)", 2u, {0x4EBBu, 0x1004u}}, 0, 0, 0, 22},
        {{"lea (%a0),%a1", 1u, {0x43D0u}}, 0, 0, 0, 4},
        {{"lea (4,%a0),%a1", 2u, {0x43E8u, 0x0004u}}, 0, 0, 0, 8},
        {{"lea (4,%a0,%d1.w),%a1", 2u, {0x43F0u, 0x1004u}}, 0, 0, 0, 12},
        {{"lea 0x3000.w,%a1", 2u, {0x43F8u, 0x3000u}}, 0, 0, 0, 8},
        {{"lea 0x3000.l,%a1", 3u, {0x43F9u, 0x0000u, 0x3000u}}, 0, 0, 0, 12},
        {{"lea (4,%pc),%a1", 2u, {0x43FAu, 0x0004u}}, 0, 0, 0, 8},
        {{"lea (4,%pc,%d1.w),%a1", 2u, {0x43FBu, 0x1004u}}, 0, 0, 0, 12},
        {{"pea (%a0)", 1u, {0x4850u}}, 0, 0, 0, 12},
        {{"pea (4,%a0)", 2u, {0x4868u, 0x0004u}}, 0, 0, 0, 16},
        {{"pea (4,%a0,%d1.w)", 2u, {0x4870u, 0x1004u}}, 0, 0, 0, 20},
        {{"pea 0x3000.w", 2u, {0x4878u, 0x3000u}}, 0, 0, 0, 16},
        {{"pea 0x3000.l", 3u, {0x4879u, 0x0000u, 0x3000u}}, 0, 0, 0, 20},
        {{"pea (4,%pc,%d1.w)", 2u, {0x487Bu, 0x1004u}}, 0, 0, 0, 20},
        {{"movem.w (%a0),%d0-%d2", 2u, {0x4C90u, 0x0007u}}, 0, 0, 0, 24},
        {{"movem.l (%a0)+,%d0-%d2", 2u, {0x4CD8u, 0x0007u}}, 0, 0, 0, 36},
        {{"movem.w (4,%a0),%d0-%d2", 3u, {0x4CA8u, 0x0007u, 0x0004u}}, 0, 0, 0, 28},
        {{"movem.l (4,%a0,%d1.w),%d0-%d2", 3u, {0x4CF0u, 0x0007u, 0x1004u}}, 0, 0, 0, 42},
        {{"movem.w 0x3000.w,%d0-%d2", 3u, {0x4CB8u, 0x0007u, 0x3000u}}, 0, 0, 0, 28},
        {{"movem.l 0x3000.l,%d0-%d7/%a0-%a6", 4u, {0x4CF9u, 0x7FFFu, 0x0000u, 0x3000u}}, 0, 0, 0, 140},
        {{"movem.l (4,%pc),%d0-%d2", 3u, {0x4CFAu, 0x0007u, 0x0004u}}, 0, 0, 0, 40},
        {{"movem.w (4,%pc,%d1.w),%d0-%d2", 3u, {0x4CBBu, 0x0007u, 0x1004u}}, 0, 0, 0, 30},
        {{"movem.w %d0-%d2,(%a0)", 2u, {0x4890u, 0x0007u}}, 0, 0, 0, 20},
        {{"movem.l %d0-%d2,-(%a0)", 2u, {0x48E0u, 0xE000u}}, 0, 0, 0, 32},
        {{"movem.w %d0-%d2,(4,%a0)", 3u, {0x48A8u, 0x0007u, 0x0004u}}, 0, 0, 0, 24},
        {{"movem.l %d0-%d2,(4,%a0,%d1.w)", 3u, {0x48F0u, 0x0007u, 0x1004u}}, 0, 0, 0, 38},
        {{"movem.w %d0-%d2,0x3000.w", 3u, {0x48B8u, 0x0007u, 0x3000u}}, 0, 0, 0, 24},
        {{"movem.l %d0-%d2,0x3000.l", 4u, {0x48F9u, 0x0007u, 0x0000u, 0x3000u}}, 0, 0, 0, 40},
        /* table 8-11 */
        {{"addx.w %d1,%d0", 1u, {0xD141u}}, 0, 0, 0, 4},
        {{"addx.l %d1,%d0", 1u, {0xD181u}}, 0, 0, 0, 8},
        {{"addx.w -(%a0),-(%a1)", 1u, {0xD348u}}, 0, 0, 0, 18},
        {{"subx.l -(%a0),-(%a1)", 1u, {0x9388u}}, 0, 0, 0, 30},
        {{"cmpm.w (%a0)+,(%a1)+", 1u, {0xB348u}}, 0, 0, 0, 12},
        {{"cmpm.l (%a0)+,(%a1)+", 1u, {0xB388u}}, 0, 0, 0, 20},
        {{"abcd %d1,%d0", 1u, {0xC101u}}, 0, 0, 0, 6},
        {{"sbcd -(%a0),-(%a1)", 1u, {0x8308u}}, 0, 0, 0, 18},
        /* tables 8-12 and 8-13 */
        {{"andi #0,%ccr", 2u, {0x023Cu, 0x0000u}}, 0, 0, 0, 20},
        {{"ori #0,%sr", 2u, {0x007Cu, 0x0000u}}, 0, 0, 0, 20},
        {{"eori #0,%sr", 2u, {0x0A7Cu, 0x0000u}}, 0, 0, 0, 20},
        {{"chk %d1,%d0", 1u, {0x4181u}}, 1, 2, 0, 10},
        {{"move %sr,%d0", 1u, {0x40C0u}}, 0, 0, 0, 6},
        {{"move %d0,%ccr", 1u, {0x44C0u}}, 0, 0, 0, 12},
        {{"exg %d0,%d1", 1u, {0xC141u}}, 0, 0, 0, 6},
        {{"ext.w %d0", 1u, {0x4880u}}, 0, 0, 0, 4},
        {{"ext.l %d0", 1u, {0x48C0u}}, 0, 0, 0, 4},
        {{"link %a0,#-4", 2u, {0x4E50u, 0xFFFCu}}, 0, 0, 0, 16},
        {{"move %usp,%a0", 1u, {0x4E68u}}, 0, 0, 0, 4},
        {{"move %a0,%usp", 1u, {0x4E60u}}, 0, 0, 0, 4},
        {{"nop", 1u, {0x4E71u}}, 0, 0, 0, 4},
        {{"reset", 1u, {0x4E70u}}, 0, 0, 0, 132},
        {{"rte", 1u, {0x4E73u}}, 0, 0, 0, 20},
        {{"rtr", 1u, {0x4E77u}}, 0, 0, 0, 20},
        {{"rts", 1u, {0x4E75u}}, 0, 0, 0, 16},
        {{"stop #0x2700", 2u, {0x4E72u, 0x2700u}}, 0, 0, 0, 4},
        {{"swap %d0", 1u, {0x4840u}}, 0, 0, 0, 4},
        {{"trapv", 1u, {0x4E76u}}, 0, 0, 0, 4},
        {{"unlk %a0", 1u, {0x4E58u}}, 0, 0, 0, 12},
        {{"movep.w %d0,(4,%a0)", 2u, {0x0188u, 0x0004u}}, 0, 0, 0, 16},
        {{"movep.l (4,%a0),%d0", 2u, {0x0148u, 0x0004u}}, 0, 0, 0, 24},
        /* table 8-14: the exceptions an instruction makes */
        {{"chk %d1,%d0", 1u, {0x4181u}}, 3, 2, 0, 38}, /* not 40 */
        {{"chk %d1,%d0", 1u, {0x4181u}}, 0x8DC1, 0xDEBA, 0, 40},
        {{"chk %d1,%d0", 1u, {0x4181u}}, 0xCDBF, 0xBCD8, 0, 38},
        {{"chk 0x3000.w,%d0", 2u, {0x41B8u, 0x3000u}}, 0x8000, 0, 0, 46},
        {{"chk 0x3000.w,%d0", 2u, {0x41B8u, 0x3000u}}, 0xFFFF, 0, 0, 48},
        {{"divu %d1,%d0", 1u, {0x80C1u}}, 3, 0, 0, 38},
        {{"divs 0x3000.w,%d0", 2u, {0x81F8u, 0x3000u}}, 3, 0, 0, 46},
        {{"illegal", 1u, {0x4AFCu}}, 0, 0, 0, 34},
        {{"0xA000", 1u, {0xA000u}}, 0, 0, 0, 34},
        {{"trap #3", 1u, {0x4E43u}}, 0, 0, 0, 34},
        {{"trapv", 1u, {0x4E76u}}, 0, 0, V, 34},
        /* 50, the access refused, and what was before it */
        {{"tst.w 0x3001.w", 2u, {0x4A78u, 0x3001u}}, 0, 0, 0, 62},
        {{"tst.w 0x20000.l", 3u, {0x4A79u, 0x0002u, 0x0000u}}, 0, 0, 0, 66},
    };

    for (uint32_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        for (uint32_t round = 0u; round < 4u; round += 3u) {
            m68k_cpu_t *const c = fresh();
            const uint32_t want = (k[i].cycles + round) & ~round;
            const int was = g_failures;

            code(CODE, &k[i].i);
            m68k_set_sr(c, 0x2700u | k[i].ccr);
            put(SSP, 2u, 0x2700u); /* a frame of zeros below it, for RTE */
            c->r[0] = k[i].d0;
            c->r[1] = k[i].d1;
            c->r[M68K_A0] = DATA;
            c->r[M68K_A0 + 1u] = DATA + 0x100u;
            c->bus_round = round;
            CHECK_EQ64(c->cycles, 0u);
            CHECK_EQ(go(1u), 1u);
            CHECK_EQ64(c->cycles, want);
            if (g_failures != was) {
                fail_at(k[i].i.what);
            }
        }
    }
}

/* An interrupt's 44, a trace's 34, the reset's 40; STOP's wait is not the
 * core's to count; and the loop left when it is asked, not before the
 * budget and not twice. */
static void test_cycles_between(void)
{
    m68k_cpu_t *c = fresh();
    const insn_t nop = {"nop", 1u, {0x4E71u}};

    for (uint32_t i = 0u; i < 32u; i++) {
        code(CODE + 2u * i, &nop);
    }
    m68k_set_sr(c, 0x2000u);
    m68k_set_line(c, 3u, true);
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->pc, HANDLER(M68K_VEC_AUTO + 3u));
    CHECK_EQ64(c->cycles, 44u);

    c = fresh();
    for (uint32_t i = 0u; i < 32u; i++) {
        code(CODE + 2u * i, &nop);
    }
    m68k_set_sr(c, 0xA700u);
    go(1u);
    CHECK_EQ(c->pc, HANDLER(M68K_VEC_TRACE));
    CHECK_EQ64(c->cycles, 4u + 34u);

    c = fresh();
    for (uint32_t i = 0u; i < 32u; i++) {
        code(CODE + 2u * i, &nop);
    }
    CHECK(m68k_cpu_reset_vectors(c));
    CHECK_EQ64(c->cycles, 40u);
    c->pc = CODE;
#if M68K_ATARI_ST
    {
        uint32_t did;

        /* none that starts at the deadline: 40, 44 and 48 */
        c->deadline = 50u;
        CHECK_EQ((uint32_t)m68k_run_until(c, 10u, &did), (uint32_t)EMU_RUN_BUDGET);
        CHECK_EQ(did, 3u);
        CHECK_EQ64(c->cycles, 52u);
        CHECK_EQ((uint32_t)m68k_run_until(c, 10u, &did), (uint32_t)EMU_RUN_BUDGET);
        CHECK_EQ(did, 0u);
        c->deadline = 56u;
        m68k_run_until(c, 10u, &did);
        CHECK_EQ(did, 1u);
        c->deadline = UINT64_MAX;
        m68k_run_until(c, 6u, &did);
        CHECK_EQ(did, 6u);
        CHECK_EQ(c->pc, CODE + 20u);
        CHECK_EQ64(c->cycles, 80u);
    }
#endif
}

#if EMU_PAIR_STATS /* build-matrix.sh's host-pairs is the row that has it */
/*
 * What the pair histogram is told of an instruction, against the PRM's
 * encodings by hand. D(n) and A(n) are the biased numbers it uses.
 */
static void test_pair_table(void)
{
#define D(n) (1u + (n))
#define A(n) (9u + (n))
#define NO EMU_PAIR_NO_REG
    static const struct {
        uint16_t w[4];
        const char *name;
        uint32_t rd;
        uint32_t rs1;
        uint32_t rs2;
        bool mem;
        bool alu;
    } k[] = {
        {{0x2001}, "move.l d,d", D(0), D(1), NO, false, false},
        /* a word leaves the high half: it is read */
        {{0x3001}, "move.w d,d", D(0), D(1), D(0), false, false},
        {{0xD001}, "add.b d,d", D(0), D(1), D(0), false, true},
        {{0xB69A}, "cmp.l (a)+,d", A(2), A(2), D(3), true, false},
        {{0x2519}, "move.l (a)+,-(a)", A(2), A(1), A(2), true, false},
        /* 4(a0,d1.w),d2 and #$12345678,4(a0,a1.l): the index is in a word
         * whose place depends on what comes before it */
        {{0x1430, 0x1004}, "move.b d(a,x),d", D(2), A(0), D(1), true, false},
        {{0x21BC, 0x1234, 0x5678, 0x9804}, "move.l #,d(a,x)", 0, A(0), A(1), true, false},
        {{0x203B, 0x4800}, "move.l d(pc,x),d", D(0), D(4), NO, false, false},
        /* d2-d3/a4: from A7 down onto the stack, so A4 first; back up D2 */
        {{0x48E7, 0x3008}, "movem-to-mem.l -(a)", A(7), A(7), A(4), true, false},
        {{0x4CDF, 0x100C}, "movem-to-reg.l (a)+", D(2), A(7), NO, true, false},
        {{0x41EB, 0x0008}, "lea.l d(a),a", A(0), A(3), NO, false, true},
        {{0x4E92}, "jsr (a)", A(7), A(2), A(7), false, false},
        {{0x4E75}, "rts", A(7), A(7), NO, false, false},
        {{0x4E56, 0xFFFC}, "link.w a,#", A(6), A(6), NO, false, false},
        {{0x4E5E}, "unlk a", A(6), A(6), NO, false, false},
        {{0x51CD, 0xFFFC}, "dbf", D(5), D(5), NO, false, false},
        {{0x6702}, "beq.b", 0, NO, NO, false, false},
        {{0x56C1}, "sne d", D(1), D(1), NO, false, false},
        {{0xC189}, "exg.l d,a", A(1), D(0), A(1), false, false},
        {{0xE5AB}, "lsl.l d,d", D(3), D(2), D(3), false, true},
        {{0x0800, 0x0004}, "btst.l #,d", 0, D(0), NO, false, false},
        {{0x4A80}, "tst.l d", 0, D(0), NO, false, false},
        {{0x5888}, "adda.l #q,a", A(0), A(0), NO, false, true},
        {{0x4E71}, "nop", 0, NO, NO, false, false},
    };
#undef D
#undef A
#undef NO

    for (uint32_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        const uint64_t insn = (uint64_t)k[i].w[0] | ((uint64_t)k[i].w[1] << 16) |
                              ((uint64_t)k[i].w[2] << 32) | ((uint64_t)k[i].w[3] << 48);
        const uint32_t kind = m68k_pair_ops.kind(insn);
        char name[24];

        m68k_pair_ops.kind_name(kind, name, sizeof(name));
        if (strcmp(name, k[i].name) != 0) {
            printf("  pair table: %04x is \"%s\"\n", k[i].w[0], name);
        }
        CHECK(strcmp(name, k[i].name) == 0);
        CHECK_EQ(m68k_pair_ops.rd(insn), k[i].rd);
        CHECK_EQ(m68k_pair_ops.rs1(insn), k[i].rs1);
        CHECK_EQ(m68k_pair_ops.rs2(insn), k[i].rs2);
        CHECK_EQ((uint32_t)m68k_pair_ops.kind_is_mem(kind), (uint32_t)k[i].mem);
        CHECK_EQ((uint32_t)m68k_pair_ops.kind_is_alu(kind), (uint32_t)k[i].alu);
    }
    /* the registers are not in the kind; the condition is */
    CHECK_EQ(m68k_pair_ops.kind(0x2001u), m68k_pair_ops.kind(0x2E06u));
    CHECK(m68k_pair_ops.kind(0x6702u) != m68k_pair_ops.kind(0x6602u));
    /* every name fits the report's column, cut nowhere */
    for (uint32_t w = 0; w < 0x10000u; w++) {
        char full[64];
        char name[24];
        const uint32_t kind = m68k_pair_ops.kind(w);

        m68k_pair_ops.kind_name(kind, full, sizeof(full));
        m68k_pair_ops.kind_name(kind, name, sizeof(name));
        CHECK(strcmp(full, name) == 0);
    }
}
#endif

/*
 * Who writes near the program and is not the processor, asked directly: at
 * each address round it, of each size, at each period round the times that
 * decide. Between two instructions the word that runs next was fetched by 8
 * periods before and the one behind it by 4; inside one, the word that follows
 * it alone, 4 periods later for each word that the instruction has.
 */
static void test_dma_near(void)
{
    enum { P = CODE + 0x100, NOW = 1000 };
    static const uint16_t k_insn[3][3] = {{0x7001u, 0u, 0u}, /* moveq #1,d0 */
                                          {0x363Cu, 0x1234u, 0u}, /* move.w #,d3 */
                                          {0x263Cu, 0x1234u, 0x5678u}}; /* .l */

    for (uint32_t words = 0u; words < 4u; words++) { /* 0: between two */
        for (uint32_t size = 1u; size <= 4u; size *= 2u) {
            for (uint32_t addr = P - 6u; addr < P + 14u; addr++) {
                for (uint32_t when = NOW - 14u; when < NOW + 8u; when++) {
                    m68k_cpu_t *const c = fresh();
                    uint32_t got = 0u, want = 0u, wrong = 0u;

                    for (uint32_t i = 0u; i < 8u; i++) {
                        put(P + 2u * i, 2u, 0x7100u + i);
                    }
                    for (uint32_t i = 0u; i < words; i++) {
                        put(P + 2u * i, 2u, k_insn[words - 1u][i]);
                    }
                    c->pc = P;
                    c->cycles = NOW;
                    c->rested = words == 0u ? NOW : 0u;
                    for (uint32_t twice = 0u; twice < 2u; twice++) {
                        m68k_dma_writes(c, addr, size, when);
                        for (uint32_t i = 0u; i < size; i++) { /* and it does */
                            put(addr + i, 1u, 0xEEu);
                        }
                    }
                    for (uint32_t i = 0u; i < 5u; i++) {
                        const uint32_t at = P + 2u * i;

                        if (c->attn.why.held != 0u && c->held[(at >> 1) & 1u].at == at) {
                            got |= 1u << i;
                            wrong += c->held[(at >> 1) & 1u].w != 0x7100u + i;
                        }
                        if (addr <= at + 1u && addr + size - 1u >= at &&
                            ((words == 0u && i == 0u && when >= NOW - 8u) ||
                             (words == 0u && i == 1u && when >= NOW - 4u) ||
                             (words != 0u && i == words && when >= NOW - 8u + 4u * words))) {
                            want |= 1u << i;
                        }
                    }
                    CHECK_EQ(got, want);
                    CHECK_EQ(wrong, 0u);
                }
            }
        }
    }
    /* One byte of its own first word, either of them, and then the word behind
     * it: how long it is was read before. */
    for (uint32_t words = 1u; words < 4u; words++) {
        for (uint32_t byte = 0u; byte < 2u; byte++) {
            m68k_cpu_t *const c = fresh();
            const uint32_t at = P + 2u * words;

            for (uint32_t i = 0u; i < 8u; i++) {
                put(P + 2u * i, 2u, 0x7100u + i);
            }
            for (uint32_t i = 0u; i < words; i++) {
                put(P + 2u * i, 2u, k_insn[words - 1u][i]);
            }
            c->pc = P;
            c->cycles = NOW;
            c->rested = 0u;
            m68k_dma_writes(c, P + byte, 1u, NOW + 7u);
            put(P + byte, 1u, k_insn[words % 3u][0] >> (8u - 8u * byte));
            m68k_dma_writes(c, at, 2u, NOW + 7u);
            CHECK_EQ(c->held[(at >> 1) & 1u].at, at);
            CHECK_EQ(c->held[(at >> 1) & 1u].w, 0x7100u + words);

            /* And another there, after a RESET: not the length of the last. */
            m68k_keep_next(c, P + 0x20u, 0x4E71u);
            put(P, 2u, k_insn[words % 3u][0]);
            put(P + 2u * (words % 3u + 1u), 2u, 0x7200u);
            m68k_dma_writes(c, P + 2u * (words % 3u + 1u), 2u, NOW + 7u);
            CHECK_EQ(c->held[(words % 3u + 1u) & 1u].at, P + 2u * (words % 3u + 1u));
            CHECK_EQ(c->held[(words % 3u + 1u) & 1u].w, 0x7200u);

            /* Nor after those have run, and it is there again: two writes, of
             * which the first is not of its own word. */
            put(P, 2u, k_insn[words - 1u][0]);
            c->attn.why.held = 0u;
            m68k_dma_writes(c, P, 2u, NOW + 7u);
            put(P, 2u, k_insn[words % 3u][0]);
            c->attn.why.held = 0u;
            m68k_dma_writes(c, P + 2u * (words % 3u + 1u), 1u, NOW + 7u);
            c->held[(words % 3u + 1u) & 1u].at = 1u;
            m68k_dma_writes(c, P + 2u * (words % 3u + 1u), 2u, NOW + 7u);
            CHECK_EQ(c->held[(words % 3u + 1u) & 1u].at, P + 2u * (words % 3u + 1u));
        }
    }
#if defined(M68K_020) && M68K_020
    { /* what the younger ones hold is their cache's to say */
        m68k_cpu_t *const c = fresh();

        c->ext.model = (uint8_t)M68K_MODEL_68020;
        c->pc = P;
        c->cycles = c->rested = NOW;
        m68k_dma_writes(c, P, 4u, NOW);
        CHECK_EQ(c->attn.why.held, 0u);
        (void)fresh();
    }
#endif
}

void test_m68k(void)
{
    test_dma_near();
    test_alu_table();
    test_bytes_exhaustive();
    test_decimal_exhaustive();
    test_shifts_exhaustive();
    test_conditions();
    test_addressing();
    test_addressing_pairs();
    test_movem_movep();
    test_movem_lists();
    test_word_operands();
    test_bus_cycles();
    test_bus_order();
    test_flow();
    test_memory_forms();
    test_bits();
    test_exceptions();
    test_group0();
    test_every_access_refused();
    test_fetch_refused();
    test_double_fault();
    test_trace_mode();
    test_interrupts();
    test_stop();
    test_supervisor();
    test_traced_traps();
    test_reset();
    test_vector_refused();
    test_dump();
    test_cycles_move();
    test_cycles_address();
    test_cycles_run();
    test_cycles_between();
#if EMU_ENABLE_TRACE
    test_trace_hook();
#endif
#if EMU_PAIR_STATS
    test_pair_table();
#endif
    test_frontend();
}
