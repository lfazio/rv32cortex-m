/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_bench.h - a later processor with a little memory round it, for the
 * unit tests of what is not in its instructions: test_m68020.c and
 * test_m68040.c. An instruction is a name and its words, which are held to
 * the assembler by tests/m68k-check/words.py.
 */
#ifndef M68K_BENCH_H
#define M68K_BENCH_H

#include "tests.h"

#include "emu/emu_cpu.h"
#include "emu/emu_jit.h"
#include "m68k/m68k_code.h"
#include "m68k/m68k_cpu.h"
#include "m68k/m68k_ir.h"

#include <string.h>

#ifndef RAM_SIZE /* or less, for who compares it often */
#define RAM_SIZE 0x20000u
#endif
#define VBR 0x1000u
#define CODE 0x2000u
#define DATA 0x3000u
#define ISP 0x8000u
#define MSP 0x7000u
#define USP 0x6000u
#define TREE 0x10000u
#define HOLE 0x20000u
#define DEV 0xFFF00000u /* past any table: test_searches */
#define HANDLER(n) (0x4000u + 16u * (uint32_t)(n))

static uint8_t g_ram[RAM_SIZE];
static emu_bus_t g_bus;
static m68k_cpu_t g_cpu;
static uint32_t g_reads;

static inline emu_fault_t dev_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    (void)ctx;
    (void)size;
    g_reads++;
    *out = 0x40u + off;
    return EMU_FAULT_NONE;
}

static inline emu_fault_t dev_write(void *ctx, uint32_t off, uint32_t size, uint32_t val)
{
    (void)ctx;
    (void)off;
    (void)size;
    (void)val;
    return EMU_FAULT_NONE;
}

static const emu_dev_ops_t k_dev = {dev_read, dev_write, NULL};

/* A port of 16 bits and one of 8, which keep what they were asked: a byte
 * reads as its offset, and a cycle is `size` in the top byte. */
static uint32_t g_cycles[16];
static uint32_t g_ncycles;

static inline void cycle(uint32_t what)
{
    if (g_ncycles < sizeof(g_cycles) / sizeof(g_cycles[0])) {
        g_cycles[g_ncycles++] = what;
    }
}

static inline emu_fault_t port_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    (void)ctx;
    cycle((size << 24) | off);
    *out = (size == 1u) ? off : (size == 2u) ? (off << 8) | (off + 1u)
                                             : (off << 24) | ((off + 1u) << 16) |
                                                   ((off + 2u) << 8) | (off + 3u);
    return EMU_FAULT_NONE;
}

static inline emu_fault_t port_write(void *ctx, uint32_t off, uint32_t size, uint32_t val)
{
    (void)ctx;
    cycle((size << 24) | off);
    cycle(val);
    return EMU_FAULT_NONE;
}

static const emu_dev_ops_t k_port = {port_read, port_write, NULL};

/* And one that is there and answers nobody. */
static inline emu_fault_t deaf_read(void *ctx, uint32_t off, uint32_t size, uint32_t *out)
{
    (void)ctx;
    (void)off;
    (void)size;
    (void)out;
    return EMU_FAULT_LOAD;
}

static inline emu_fault_t deaf_write(void *ctx, uint32_t off, uint32_t size, uint32_t val)
{
    (void)ctx;
    (void)off;
    (void)size;
    (void)val;
    return EMU_FAULT_STORE;
}

static const emu_dev_ops_t k_deaf = {deaf_read, deaf_write, NULL};

static uint32_t g_seed = 1u;

static inline uint32_t draw(uint32_t n)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return (g_seed >> 5) % n;
}

static inline void put(uint32_t at, uint32_t size, uint32_t v)
{
    for (uint32_t i = 0u; i < size; i++) {
        g_ram[at + i] = (uint8_t)(v >> (8u * (size - 1u - i)));
    }
}

static inline uint32_t get(uint32_t at, uint32_t size)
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
    uint16_t w[6];
} insn_t;

static inline uint32_t code(uint32_t at, const insn_t *i)
{
    for (unsigned k = 0u; k < i->n; k++) {
        put(at + 2u * k, 2u, i->w[k]);
    }
    return at + 2u * i->n;
}

/* Whether `go` has them translated, each in a block of its own; and how many
 * blocks have been run. */
#if EMU_HAVE_JIT
static bool g_translated;
static uint32_t g_blocks;
#endif

/* In supervisor mode at CODE, on the interrupt stack, the vectors at VBR. */
static inline m68k_cpu_t *fresh(m68k_model_t model)
{
    m68k_cpu_t *const c = &g_cpu;

    memset(g_ram, 0, sizeof(g_ram));
    g_reads = 0u;
    for (uint32_t i = 0u; i < 256u; i++) {
        put(VBR + 4u * i, 4u, HANDLER(i));
    }
    emu_bus_init(&g_bus);
    emu_bus_set_big_endian(&g_bus, true);
    CHECK(emu_bus_add_ram(&g_bus, "ram", 0u, g_ram, RAM_SIZE));
    CHECK(emu_bus_add_mmio(&g_bus, "dev", DEV, 0x100u, &k_dev, NULL));
    memset(c, 0, sizeof(*c));
    m68k_cpu_init(c, &g_bus);
#if EMU_HAVE_JIT
    if (g_translated) { /* its count of what makes a block stale is anew */
        m68k_backend_jit.reset((emu_cpu_t *)(void *)c);
    }
#endif
    m68020_set_model(c, model, (model == M68K_MODEL_68040)   ? M68K_FPU_68040
                               : (model == M68K_MODEL_68030) ? M68K_FPU_68882
                                                             : M68K_FPU_68881);
    m68k_cpu_reset(c, CODE);
    c->ext.vbr = VBR;
    m68k_set_sr(c, 0x2000u);
    m68k_set_usp(c, USP);
    m68020_set_isp(c, ISP);
    m68020_set_msp(c, MSP);
    return c;
}

#if EMU_HAVE_JIT
static inline uint32_t entered(void)
{
    emu_jit_stats_t j;

    emu_jit_get_stats(&j);
    return j.block_entries;
}
#endif

static inline uint32_t go(uint32_t n)
{
    uint32_t done = 0u;

#if EMU_HAVE_JIT
    if (g_translated) {
        const uint32_t before = entered();

        m68k_code_forget(&g_cpu); /* the test writes where it likes */
        g_cpu.timed = true;
        while (done < n && g_cpu.state == EMU_STATE_RUNNING) {
            uint32_t did = 0u;

            g_cpu.deadline = g_cpu.cycles + 1u;
            (void)m68k_backend_jit.run((emu_cpu_t *)(void *)&g_cpu, n - done, &did);
            done += did;
            if (did == 0u) {
                break;
            }
        }
        g_blocks += entered() - before;
        return done;
    }
#endif
    (void)m68020_run(&g_cpu, n, &done);
    return done;
}

/* The tests of a file, by the interpreter and then by the translator. */
static inline void by_both(void (*tests)(void))
{
    g_seed = 1u;
    tests();
#if EMU_HAVE_JIT
    const uint32_t hot = emu_jit_hot_threshold();

    CHECK(m68k_backend_jit.init((emu_cpu_t *)(void *)&g_cpu));
    emu_jit_set_hot_threshold(1u);
    m68k_ir_set_block_most(1u);
    g_translated = true;
    g_blocks = 0u;
    g_seed = 1u;
    tests();
    CHECK(g_blocks > 100u);
    g_translated = false;
    m68k_ir_set_block_most(0u);
    emu_jit_set_hot_threshold(hot);
#endif
}

#endif /* M68K_BENCH_H */
