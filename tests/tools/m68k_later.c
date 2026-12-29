/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_later.c - one instruction of a 68020, a 68030 or a 68040, a line at a
 * time.
 *
 *     m68k-later [--jit] 68020|68030|68040 [SEED] < cases
 *
 * Each input line is, in hex, SR, the user's, the interrupt's and the
 * master's stack pointers, D0-D7, A0-A6, the pc and the instruction's words.
 * Memory is 64 KB, whatever address is used (the other lines are not
 * connected), its bytes a function of their addresses, with the vectors at
 * E000, each to an even address of its own. Each output line is SR, the
 * three stack pointers, D0-D7, A0-A6 and the pc after it, then the bytes that
 * changed as address:value, and of the coprocessor's registers those that did
 * as n=value. Before, FPn is a number of the magnitude of 8 to the n, from Dn
 * and A(n mod 7), of n's parity for a sign, and the control registers are 0.
 *
 * With a seed after the processor, a 68030's or a 68040's is run in a storm:
 * the memory management unit is on, with pages of 256 bytes or of 4 KB that
 * are absent or guarded at random, and each fault is answered as a system
 * would, by what its frame says and nothing else: the page is put there, or
 * the refused cycle is made in the processor's place -- a 68040's writes
 * always are, for the instruction is over -- and RTE goes back. The answers
 * must be the same, so the cases have to be a user's; the supervisor's stack
 * and its vectors are in memory of their own.
 *
 * With --jit each is translated, in a block of its own, and what is printed is
 * what that did; the interpreter has done it before, and a line begins with
 * "time" where the two do not agree on the clock periods. The last line is then
 * who ran them: `jit`, then how many in translated code alone, by a call of
 * the interpreter from it, by the interpreter instead of it, and with none.
 *
 * tests/m68k-check/later.py makes the cases and has the answers.
 */

#include "emu/emu_bus.h"
#include "emu/emu_jit.h"
#include "m68k/m68k_code.h"
#include "m68k/m68k_cpu.h"
#include "m68k/m68k_ir.h"
#include "m68k_part.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(EMU_JIT_DIFF)
/* What the platform has in emu_diag.c, which this program is without. A line
 * that no case is written as, so later.py stops at it. */
void emu_jit_diff_report(uint32_t pc, uint32_t off, uint32_t want,
                         uint32_t got);
void emu_jit_diff_report(uint32_t pc, uint32_t off, uint32_t want,
                         uint32_t got)
{
    printf("jit-diff pc 0x%08x +%u want 0x%08x got 0x%08x\n", (unsigned)pc,
           (unsigned)off, (unsigned)want, (unsigned)got);
}
#endif

#define SIZE 0x10000u
#define VBR 0xE000u

/* In a storm: the supervisor's stack, its vectors and program, the tables. */
#define STACK 0x10000u
#define SYSTEM 0x20000u
#define TABLES 0x30000u
#define ALL 0x40000u
#define AT_FC TABLES
#define AT_USER (TABLES + 0x100u)
#define AT_STACK (TABLES + 0x200u)
#define AT_PROGRAM (TABLES + 0x300u)
#define AT_PAGES (TABLES + 0x1000u) /* 512 for each of the three */
#define TT_BYTE 0x5Au               /* no stack is there: later.py */

static m68k_cpu_t g_cpu;
static emu_bus_t g_bus;
static uint8_t g_mem[ALL];
static uint8_t g_was[SIZE];

static uint32_t get(uint32_t at, uint32_t size)
{
    uint32_t v = 0u;

    for (uint32_t i = 0u; i < size; i++) {
        v = (v << 8) | g_mem[at + i];
    }
    return v;
}

static void put(uint32_t at, uint32_t size, uint32_t v)
{
    for (uint32_t i = 0u; i < size; i++) {
        g_mem[at + i] = (uint8_t)(v >> (8u * (size - 1u - i)));
    }
}

static uint32_t g_draw = 0x2545F491u;

static uint32_t draw(void)
{
    g_draw ^= g_draw << 13;
    g_draw ^= g_draw >> 17;
    g_draw ^= g_draw << 5;
    return g_draw >> 7;
}

/* ------------------------------------------------------------------ */
/* By whom                                                             */
/* ------------------------------------------------------------------ */

static bool g_jit;

/* What is in memory, or where it is, has been written by nobody the core
 * knows. */
static void anew(m68k_cpu_t *c)
{
    m68030_mmu_flush(&c->ext.mmu);
#if EMU_HAVE_JIT
    if (g_jit) {
        m68k_code_forget(c);
    }
#endif
}

#if EMU_HAVE_JIT
static uint32_t g_who[4];

static void count(uint64_t n[4])
{
    const m68k_ir_stats_t *const s = m68k_ir_get_stats();
    emu_jit_stats_t j;

    emu_jit_get_stats(&j);
    n[0] = j.block_entries;
    n[1] = s->steps;
    n[2] = s->whole + s->short_blocks;
    n[3] = j.interp_fallbacks;
}
#endif

static void one(m68k_cpu_t *c)
{
    uint32_t did = 0u;

#if EMU_HAVE_JIT
    if (g_jit) {
        uint64_t before[4];
        uint64_t after[4];

        count(before);
        c->deadline = c->cycles + 1u;
        (void)m68k_backend_jit.run((emu_cpu_t *)(void *)c, 1u, &did);
        count(after);
        for (uint32_t i = 4u; i-- > 0u;) {
            if (after[i] != before[i]) {
                g_who[i]++;
                break;
            }
        }
        return;
    }
#endif
    (void)m68020_run(c, 1u, &did);
}

/* ------------------------------------------------------------------ */
/* The storm                                                           */
/* ------------------------------------------------------------------ */

static uint32_t g_mapped[2], g_made[2], g_fetched, g_parts, g_most;

/* Fifteen bits of an address ignored, four for the first table, whose
 * descriptors are long ones, five for the second, and eight in a page. */
static void storm_tables(uint32_t seed)
{
    static const uint32_t space[8] = {0u,       AT_USER,  AT_USER,    0u,
                                      0u,       AT_STACK, AT_PROGRAM, 0u};

    for (uint32_t i = 0u; i < (seed & 0xFFu); i++) {
        (void)draw();
    }
    for (uint32_t i = 0u; i < 8u; i++) {
        put(AT_FC + 4u * i, 4u, (space[i] != 0u) ? space[i] | 3u : 0u);
    }
    for (uint32_t t = 0u; t < 3u; t++) {
        const uint32_t pages = AT_PAGES + 0x800u * t;

        for (uint32_t i = 0u; i < 16u; i++) {
            put(AT_USER + 0x100u * t + 8u * i, 4u, 0x7FFFFC02u);
            put(AT_USER + 0x100u * t + 8u * i + 4u, 4u, pages + 0x80u * i);
        }
        for (uint32_t i = 0u; i < 512u; i++) {
            put(pages + 4u * i, 4u, (SIZE * t) | ((i & 0xFFu) << 8) | 1u);
        }
    }
    for (uint32_t n = 0u; n < SIZE; n++) {
        g_mem[SYSTEM + n] = g_was[n];
    }
    put(SYSTEM + 0x1000u + 32u * M68K_VEC_BUS_ERROR, 2u, 0x4E73u); /* RTE */
}

/* A user's page: there, guarded or absent, at random. */
static void storm_page(uint32_t i)
{
    const uint32_t at = AT_PAGES + 4u * i;
    const uint32_t k = draw() % 8u;

    put(at, 4u, (get(at, 4u) & ~7u) | ((k < 3u) ? 0u : (k < 5u) ? 5u : 1u));
}

static void storm_map(uint32_t addr, bool write)
{
    const uint32_t at = AT_PAGES + 4u * ((addr >> 8) & 0x1FFu);

    put(at, 4u, (get(at, 4u) & ~(write ? 7u : 3u)) | 1u);
}

/* The bus error's handler, but for its RTE. False when what is in the frame
 * is not so. */
static bool storm_handle(m68k_cpu_t *c, uint32_t *made)
{
    const uint32_t sp = c->r[M68K_SP];
    uint8_t f[92];
    uint32_t ssw;
    bool ok = true;

    for (uint32_t i = 0u; i < sizeof(f); i++) {
        f[i] = g_mem[STACK + ((sp + i) & 0xFFFFu)];
    }
#define F16(at) (((uint32_t)f[at] << 8) | f[(at) + 1u])
#define F32(at) ((F16(at) << 16) | F16((at) + 2u))
    ssw = F16(0x0Au);
    if (F16(6u) != 0xB008u) {
        printf("frame %x ", (unsigned)F16(6u));
        ok = false;
    }
    if ((ssw & M68020_SSW_DF) != 0u) {
        const uint32_t addr = F32(0x10u);
        const uint32_t code = (ssw >> 4) & 3u;
        const uint32_t size = (code == 0u) ? 4u : code;
        const bool read = (ssw & M68020_SSW_READ) != 0u;
        const bool locked = (ssw & M68020_SSW_RM) != 0u;

        if (((ssw & 7u) != 1u && (ssw & 7u) != 2u) || (addr & 0xFFu) + size > 256u) {
            printf("cycle %x %x ", (unsigned)ssw, (unsigned)addr);
            ok = false;
        }
        if ((draw() & 1u) != 0u) {
            /* a read of a locked pair is refused as a write is */
            storm_map(addr, !read || locked);
            g_mapped[read ? 0u : 1u]++;
        } else {
            const uint32_t at = addr & 0xFFFFu;

            if (read) {
                const uint32_t v = get(at, size);

                f[0x2C] = (uint8_t)(v >> 24);
                f[0x2D] = (uint8_t)(v >> 16);
                f[0x2E] = (uint8_t)(v >> 8);
                f[0x2F] = (uint8_t)v;
            } else {
                put(at, size, F32(0x18u));
            }
            f[0x0A] = (uint8_t)(f[0x0A] & ~1u); /* DF */
            g_made[read ? 0u : 1u]++;
            (*made)++;
            g_parts += (size == 3u) ? 1u : 0u;
        }
    } else if ((ssw & M68020_SSW_FB) != 0u) {
        storm_map(F32(0x24u), false);
        g_fetched++;
    } else {
        printf("ssw %x ", (unsigned)ssw);
        ok = false;
    }
    for (uint32_t i = 0u; i < sizeof(f); i++) {
        g_mem[STACK + ((sp + i) & 0xFFFFu)] = f[i];
    }
    if (draw() % 8u == 0u) {
        storm_page(draw() & 0x1FFu); /* and another goes */
    }
    anew(c);
    return ok;
}

static bool in_handler(const m68k_cpu_t *c)
{
    return c->pc == 0x1000u + 32u * M68K_VEC_BUS_ERROR && (c->sr_sys & M68K_SR_S) != 0u &&
           c->state == EMU_STATE_RUNNING;
}

static void storm(m68k_cpu_t *c)
{
    uint32_t faults = 0u;
    uint32_t made = 0u;
    const uint32_t pc = c->pc;
    const uint32_t sr = m68k_get_sr(c);

    for (uint32_t i = 0u; i < 512u; i++) {
        storm_page(i);
    }
    c->ext.vbr = ((uint32_t)TT_BYTE << 24) | SYSTEM | VBR;
    c->ext.mmu.crp = ((uint64_t)0x7FFF0002u << 32) | AT_FC;
    (void)m68030_mmu_set(c, 2u << 10, ((uint32_t)TT_BYTE << 24) | 0x8150u); /* TT0 */
    if (!m68030_mmu_set(c, 0x4000u, 0x818F4500u)) {
        printf("tc ");
    }
    one(c);
    while (in_handler(c) && faults < 400u) {
        faults++;
        if (!storm_handle(c, &made)) {
            break;
        }
        one(c); /* its RTE */
        if (c->pc != pc || m68k_get_sr(c) != sr) {
            printf("return ");
            break;
        }
        one(c);
    }
    if (made > g_most) {
        g_most = made;
    }
    if (faults == 400u) {
        printf("endless ");
    }
}

/* ------------------------------------------------------------------ */
/* The 68040's storm                                                   */
/* ------------------------------------------------------------------ */

/* 128 descriptors of the one table of 128 of the one of 64 pages, which are
 * the 64 KB four times: a user's, and the supervisor's, whose pages are all
 * there. */
#define AT_ROOT(super) (TABLES + 0x1000u * (super))
#define AT_POINTER(super) (AT_ROOT(super) + 0x200u)
#define AT_PAGES_040(super) (AT_ROOT(super) + 0x400u)
#define PAGE_040 0x1000u

static void storm_tables_040(void)
{
    for (uint32_t s = 0u; s < 2u; s++) {
        for (uint32_t i = 0u; i < 128u; i++) {
            put(AT_ROOT(s) + 4u * i, 4u, AT_POINTER(s) | 2u);
            put(AT_POINTER(s) + 4u * i, 4u, AT_PAGES_040(s) | 2u);
        }
        for (uint32_t i = 0u; i < 64u; i++) {
            put(AT_PAGES_040(s) + 4u * i, 4u, (s * STACK) | (PAGE_040 * (i % 16u)) | 1u);
        }
    }
}

static uint32_t page_at_040(uint32_t addr)
{
    return AT_PAGES_040(0u) + 4u * ((addr / PAGE_040) & 63u);
}

static void storm_page_040(uint32_t i)
{
    const uint32_t at = page_at_040(PAGE_040 * i);
    const uint32_t k = draw() % 8u;

    /* neither used nor written, whatever it was */
    put(at, 4u, (get(at, 4u) & ~0x1Fu) | ((k < 3u) ? 0u : (k < 5u) ? 5u : 1u));
}

/* The page of a refused access, which has to have been one to refuse. */
static bool storm_map_040(uint32_t addr, bool write)
{
    const uint32_t at = page_at_040(addr);
    const uint32_t d = get(at, 4u);
    const bool refuses = (d & 3u) == 0u || (write && (d & M68040_PAGE_W) != 0u);

    put(at, 4u, (d & ~(write ? 7u : 3u)) | 1u);
    if (!refuses) {
        printf("page %x:%x ", (unsigned)addr, (unsigned)d);
    }
    return refuses;
}

static uint32_t f32(const uint8_t *f, uint32_t at)
{
    return ((uint32_t)f[at] << 24) | ((uint32_t)f[at + 1u] << 16) |
           ((uint32_t)f[at + 2u] << 8) | f[at + 3u];
}

/* SIZE, of the status word or of a write-back's; the last is a line. */
static uint32_t size_040(uint32_t status)
{
    static const uint8_t k_size[4] = {4u, 1u, 2u, 16u};

    return k_size[(status >> 5) & 3u];
}

/* As storm_handle; `*over` if the instruction has nothing left to do. */
static bool storm_handle_040(m68k_cpu_t *c, bool *over)
{
    const uint32_t sp = c->r[M68K_SP];
    uint8_t f[60];
    uint32_t ssw;
    uint32_t fa;
    uint32_t size;
    uint32_t wb[2];
    bool ok;

    for (uint32_t i = 0u; i < sizeof(f); i++) {
        f[i] = g_mem[STACK + ((sp + i) & 0xFFFFu)];
    }
    ssw = f32(f, 0x0Cu) >> 16;
    wb[0] = f32(f, 0x10u) >> 16; /* 2, the refused write's */
    wb[1] = f32(f, 0x0Cu) & 0xFFFFu;
    fa = f32(f, 0x14u);
    size = size_040(ssw);
    /* never write-back 1, which is a bus error's; the others a write's alone */
    ok = (f32(f, 6u) >> 16) == 0x7008u && (ssw & M68040_SSW_ATC) != 0u &&
         ((ssw & 7u) == 1u || (ssw & 7u) == 2u) && (f32(f, 0x12u) >> 16) == 0u &&
         ((ssw & M68040_SSW_RW) == 0u || ((wb[0] | wb[1]) & M68040_WB_V) == 0u);
    if (!ok) {
        printf("frame %x %x %x %x ", (unsigned)(f32(f, 6u) >> 16), (unsigned)ssw,
               (unsigned)wb[0], (unsigned)wb[1]);
        return false;
    }
    /* the page of the access that was refused, by MA; a locked read is one of
     * a write's */
    ok = storm_map_040(((ssw & M68040_SSW_MA) != 0u) ? fa + size - 1u : fa,
                       (ssw & M68040_SSW_RW) == 0u || (ssw & M68040_SSW_LK) != 0u);
    if ((ssw & 7u) == 2u) {
        g_fetched++;
    } else {
        g_mapped[((ssw & M68040_SSW_RW) != 0u) ? 0u : 1u]++;
    }
    g_parts += ((ssw & M68040_SSW_MA) != 0u) ? 1u : 0u;
    *over = false;
    for (uint32_t i = 0u; i < 2u; i++) {
        if ((wb[i] & M68040_WB_V) == 0u || ((wb[i] >> 3) & 3u) == 1u) {
            continue; /* no write, or a MOVE16's, which is made again */
        }
        *over = true;
        g_made[i]++;
        size = size_040(wb[i]);
        for (uint32_t k = 0u; k < size; k++) { /* over the end of memory too */
            g_mem[(f32(f, 0x20u - 8u * i) + k) & 0xFFFFu] =
                (uint8_t)(f32(f, 0x24u - 8u * i) >> (8u * (size - 1u - k)));
        }
    }
    if (draw() % 8u == 0u) {
        storm_page_040(draw() & 63u);
    }
    anew(c);
    return ok;
}

static void storm_040(m68k_cpu_t *c)
{
    const uint32_t sr = m68k_get_sr(c);
    uint32_t faults = 0u;
    bool over = false;

    for (uint32_t i = 0u; i < 64u; i++) {
        storm_page_040(i);
    }
    put(STACK + 0x1000u + 32u * M68K_VEC_BUS_ERROR, 2u, 0x4E73u); /* RTE */
    c->ext.vbr = ((uint32_t)TT_BYTE << 24) | SYSTEM | VBR;
    (void)m68040_mmu_set(c, 0x806u, AT_ROOT(0u));
    (void)m68040_mmu_set(c, 0x807u, AT_ROOT(1u));
    (void)m68040_mmu_set(c, 6u, ((uint32_t)TT_BYTE << 24) | 0xA000u); /* the supervisor's */
    (void)m68040_mmu_set(c, 3u, M68040_TC_E);
    anew(c);
    one(c);
    while (in_handler(c) && faults < 400u) {
        faults++;
        if (!storm_handle_040(c, &over)) {
            break;
        }
        one(c); /* its RTE */
        if ((m68k_get_sr(c) & ~31u) != (sr & ~31u)) {
            printf("return ");
            break;
        }
        if (over) {
            break;
        }
        one(c);
    }
    if (faults > g_most) {
        g_most = faults;
    }
    if (faults == 400u) {
        printf("endless ");
    }
}

/* What an exception left on the supervisor's stack, where a processor with
 * one memory has it: `top` is where that was. */
static void as_one_memory(const m68k_cpu_t *c, uint32_t top)
{
    const uint32_t from = c->r[M68K_SP];

    if ((c->sr_sys & M68K_SR_S) == 0u) {
        return;
    }
    for (uint32_t i = 0u; i < top - from && i < 32u; i++) {
        g_mem[(from + i) & 0xFFFFu] = g_mem[STACK + ((from + i) & 0xFFFFu)];
    }
}

static void fp_before(const m68k_cpu_t *c, uint32_t n, uint32_t w[3])
{
    w[0] = ((n & 1u) << 31) | ((0x3FFFu + 3u * n) << 16);
    w[1] = 0x80000000u | c->r[n];
    w[2] = c->r[M68K_A0 + n % 7u];
}

/* A case, from its line's `n` numbers; the periods it took. */
static uint64_t run(m68k_cpu_t *c, m68k_model_t model, bool stormy, const uint32_t *v,
                    uint32_t n, uint32_t fp[8][3])
{
    memcpy(g_mem, g_was, SIZE);
    for (uint32_t i = 20u; i < n; i++) {
        const uint32_t at = v[19] + 2u * (i - 20u);

        g_mem[at & (SIZE - 1u)] = (uint8_t)(v[i] >> 8);
        g_mem[(at + 1u) & (SIZE - 1u)] = (uint8_t)v[i];
    }
    m68k_cpu_reset(c, v[19]);
    c->ext.vbr = VBR;
    m68k_set_sr(c, M68K_SR_S);
    m68k_set_usp(c, v[1]);
    m68020_set_isp(c, v[2]);
    m68020_set_msp(c, v[3]);
    m68k_set_sr(c, v[0]);
    memcpy(c->r, &v[4], 15u * sizeof(c->r[0]));
    for (uint32_t i = 0u; i < 8u; i++) {
        fp_before(c, i, fp[i]);
        m68k_fpu_set_reg(&c->ext.fpu, i, fp[i]);
    }

    if (stormy) {
        if (model == M68K_MODEL_68040) {
            storm_040(c);
        } else {
            storm(c);
        }
        as_one_memory(c, ((v[0] & M68020_SR_M) != 0u) ? v[3] : v[2]);
    } else {
        one(c);
    }
    return c->cycles;
}

int main(int argc, char **argv)
{
    static char line[1024];
    m68k_cpu_t *const c = &g_cpu;
    const bool jit = argc > 1 && strcmp(argv[1], "--jit") == 0;
    const int first = jit ? 2 : 1;
    const char *const seed = (argc > first + 1) ? argv[first + 1] : NULL;
    const m68k_model_t model = m68k_part((argc > first) ? argv[first] : "68020");

    for (uint32_t a = 0u; a < SIZE; a++) {
        g_was[a] = (uint8_t)(a * 167u + (a >> 8) * 13u + 91u);
    }
    for (uint32_t n = 0u; n < 256u; n++) {
        const uint32_t to = 0x1000u + 32u * n;

        g_was[VBR + 4u * n] = 0u;
        g_was[VBR + 4u * n + 1u] = 0u;
        g_was[VBR + 4u * n + 2u] = (uint8_t)(to >> 8);
        g_was[VBR + 4u * n + 3u] = (uint8_t)to;
    }
    emu_bus_init(&g_bus);
    emu_bus_set_big_endian(&g_bus, true);
    if (!emu_bus_add_ram(&g_bus, "ram", 0u, g_mem, (seed != NULL) ? ALL : SIZE)) {
        return 2;
    }
    m68k_cpu_init(c, &g_bus);
    m68020_set_model(c, model, (model == M68K_MODEL_68040)   ? M68K_FPU_68040
                               : (model == M68K_MODEL_68030) ? M68K_FPU_68882
                                                             : M68K_FPU_68881);
    c->ext.addr_mask = (seed != NULL) ? ALL - 1u : SIZE - 1u;
#if EMU_HAVE_JIT
    if (jit) {
        c->timed = true; /* so that one instruction is all there is time for */
        m68k_ir_set_block_most(1u);
        if (!m68k_backend_jit.init((emu_cpu_t *)(void *)c)) {
            return 2;
        }
    }
#else
    if (jit) {
        fprintf(stderr, "m68k-later: there is no translator in this build\n");
        return 2;
    }
#endif
    if (seed != NULL) {
        storm_tables((uint32_t)strtoul(seed, NULL, 0));
        if (model == M68K_MODEL_68040) {
            storm_tables_040();
        }
    }

    while (fgets(line, sizeof(line), stdin) != NULL) {
        char *p = line;
        uint32_t v[32];
        uint32_t fp[8][3];
        uint32_t n = 0u;

        while (n < 32u) {
            char *end;
            const unsigned long x = strtoul(p, &end, 16);

            if (end == p) {
                break;
            }
            v[n++] = (uint32_t)x;
            p = end;
        }
        if (n < 21u) {
            return 2;
        }
#if EMU_HAVE_JIT
        if (jit) { /* the interpreter first, for what it takes */
            const uint32_t drawn = g_draw;
            uint64_t took;

            g_jit = false;
            took = run(c, model, seed != NULL, v, n, fp);
            g_draw = drawn;
            g_jit = true;
            if (run(c, model, seed != NULL, v, n, fp) != took) {
                printf("time ");
            }
        } else
#endif
        {
            (void)run(c, model, seed != NULL, v, n, fp);
        }

        printf("%x %x %x %x", (unsigned)m68k_get_sr(c), (unsigned)m68k_get_usp(c),
               (unsigned)m68020_get_isp(c), (unsigned)m68020_get_msp(c));
        for (uint32_t i = 0u; i < 15u; i++) {
            printf(" %x", (unsigned)c->r[i]);
        }
        printf(" %x", (unsigned)c->pc);
        if (c->state == EMU_STATE_HALTED) {
            printf(" halted");
        }
        for (uint32_t a = 0u; a < SIZE; a++) {
            uint8_t before = g_was[a];

            if (((a - v[19]) & (SIZE - 1u)) < 2u * (n - 20u)) {
                const uint32_t i = (a - v[19]) & (SIZE - 1u);

                before = (uint8_t)(v[20u + i / 2u] >> (((i & 1u) != 0u) ? 0u : 8u));
            }
            if (g_mem[a] != before) {
                printf(" %x:%x", (unsigned)a, g_mem[a]);
            }
        }
        for (uint32_t i = 0u; i < 8u; i++) {
            uint32_t w[3];

            m68k_fpu_get_reg(&c->ext.fpu, i, w);
            if (memcmp(w, fp[i], sizeof(w)) != 0) {
                printf(" %u=%08x%08x%08x", (unsigned)i, (unsigned)w[0], (unsigned)w[1],
                       (unsigned)w[2]);
            }
        }
        for (uint32_t i = 1u; i <= 4u; i <<= 1) {
            const uint32_t w = m68k_fpu_get_control(&c->ext.fpu, i);

            if (w != 0u) {
                printf(" %u=%x", (unsigned)(8u + i), (unsigned)w);
            }
        }
        printf("\n");
        c->state = EMU_STATE_RUNNING;
    }
    if (seed != NULL) {
        printf("storm %u %u %u %u %u %u %u\n", (unsigned)g_mapped[0], (unsigned)g_mapped[1],
               (unsigned)g_made[0], (unsigned)g_made[1], (unsigned)g_fetched,
               (unsigned)g_parts, (unsigned)g_most);
    }
#if EMU_HAVE_JIT
    if (jit) {
        printf("jit %u %u %u %u\n", (unsigned)g_who[0], (unsigned)g_who[1],
               (unsigned)g_who[2], (unsigned)g_who[3]);
    }
#endif
    return 0;
}
