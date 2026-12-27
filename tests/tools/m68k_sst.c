/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_sst.c - the 68000 against SingleStepTests' cases.
 *
 *     m68k-sst [--jit] [--ram] [--show N] [--odd] [--only KIND] FILE.json.bin...
 *     m68k-sst --later 68020|68030|68040 [--show N] FILE.json.bin...
 *
 * scripts/fetch-m68000-tests.sh fetches them: for each instruction, 2,500
 * times the state before it, the state after it, the clock periods it took
 * and what it did on the bus, from a model of the processor's microcode.
 * They come from outside, so no length or count in a file is believed.
 *
 * Each case is one instruction, run by the frontend's own backend. Its
 * words, and nothing else, are memory that can be fetched from: a block of
 * the translator's is that instruction and no more. The rest of the 16 MB
 * is a device, which notes every access -- or, with --ram, memory, which
 * is what the translator reaches by itself.
 *
 * A line a file, and each kind of difference has its column:
 *
 *     regs    a register, a stack pointer or the pc
 *     flags   SR
 *     mem     memory
 *     time    the clock periods
 *     bus     the accesses, their order, size or data
 *     when    their starts, as m68k_access_time has them
 *     held    the words after it that a write comes too late for, as
 *             m68k_words_held has them
 *
 * `x` after a column is the same of the cases that end in an address
 * error, which are counted apart: what a 68000 has done by then, and what
 * it stacks, is its microcode's business.
 *
 * With --jit the line ends with who ran them: `lowered` in a block, `step`
 * by the interpreter called from one that means it to, `whole` from one that
 * could not do what it was made for, and `apart` with no block at all.
 *
 * With --later the same cases go through the later processors' interpreter,
 * registers, flags and memory compared and nothing of time or of the bus. A
 * case is left out where the two processors are not to agree, each for a
 * reason that `apart` has: an address error, which is none there; a word
 * that is another instruction; an index's word with a scale or in the full
 * format; RTE, whose frame has a word more; MOVE from SR by a user; MOVEM
 * storing the register it counts down; LINK of A7, which a 68000 stores as it
 * was and the manual less four; the M and T0 bits set. An exception
 * is compared by where it went and with what SR. What the manual leaves
 * undefined is not looked at: a divide's N and Z when it overflows, and
 * CHK's Z, V and C.
 *
 * Exit status is 0 if every file was read; what is a failure is for
 * tests/m68k-check/sst.py to say.
 */

#include "emu/emu_bus.h"
#include "m68k/m68k_code.h"
#include "m68k/m68k_cpu.h"
#include "m68k_part.h"
#include "m68k/m68k_decode.h"
#include "m68k/m68k_disasm.h"

#if EMU_HAVE_JIT
#include "emu/emu_jit.h"
#include "m68k/m68k_ir.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(EMU_JIT_DIFF)
/* What the platform has in emu_diag.c, which this program is without: a
 * block that disagrees with the reference fails the run. */
static unsigned g_diffs;

void emu_jit_diff_report(uint32_t pc, uint32_t off, uint32_t want,
                         uint32_t got);
void emu_jit_diff_report(uint32_t pc, uint32_t off, uint32_t want,
                         uint32_t got)
{
    if (g_diffs++ < 12u) {
        printf("jit-diff pc 0x%08x +%u want 0x%08x got 0x%08x\n",
               (unsigned)pc, (unsigned)off, (unsigned)want, (unsigned)got);
    }
}
#endif

#define MEM_SIZE (1u << 24)
#define MEM_MASK (MEM_SIZE - 1u)
#define MAX_RAM 128u
#define MAX_BUS 256u

/* D0-D7, A0-A6, USP, SSP, SR, pc, and the two prefetched words. */
enum { S_USP = 15, S_SSP, S_SR, S_PC, S_PF0, S_PF1, S_WORDS };

typedef struct {
    uint32_t v[S_WORDS];
    uint32_t nram;
    struct {
        uint32_t at;
        uint16_t v;
    } ram[MAX_RAM];
} state_t;

typedef struct {
    uint32_t at;
    uint16_t v;
    uint8_t size;
    bool write;
} access_t;

typedef struct {
    char name[96];
    state_t from;
    state_t to;
    uint32_t cycles;
    uint32_t nbus;
    bool odd; /* it ends in an address error */
    struct {
        access_t a;
        bool program;
        uint32_t when; /* its periods from the start */
    } bus[MAX_BUS];
} case_t;

/* ------------------------------------------------------------------ */
/* The file                                                            */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *p;
    size_t left;
    bool bad;
} in_t;

static uint32_t get(in_t *in, uint32_t size)
{
    uint32_t v = 0u;

    if (in->bad || in->left < size) {
        in->bad = true;
        return 0u;
    }
    for (uint32_t i = 0u; i < size; i++) {
        v |= (uint32_t)in->p[i] << (8u * i);
    }
    in->p += size;
    in->left -= size;
    return v;
}

static void magic(in_t *in, uint32_t want)
{
    (void)get(in, 4u); /* how long the part is */
    if (get(in, 4u) != want) {
        in->bad = true;
    }
}

static void read_state(in_t *in, state_t *s)
{
    magic(in, 0x01234567u);
    for (uint32_t i = 0u; i < S_WORDS; i++) {
        s->v[i] = get(in, 4u);
    }
    s->nram = get(in, 4u);
    if (s->nram > MAX_RAM) {
        in->bad = true;
        s->nram = 0u;
    }
    for (uint32_t i = 0u; i < s->nram; i++) {
        s->ram[i].at = get(in, 4u);
        s->ram[i].v = (uint16_t)get(in, 2u);
        if (s->ram[i].at >= MEM_SIZE || (s->ram[i].at & 1u) != 0u) {
            in->bad = true;
            s->ram[i].at = 0u;
        }
    }
}

static void read_case(in_t *in, case_t *k)
{
    uint32_t n;

    magic(in, 0xABC12367u);
    magic(in, 0x89ABCDEFu);
    n = get(in, 4u);
    for (uint32_t i = 0u; i < n && !in->bad; i++) {
        const uint32_t ch = get(in, 1u);

        if (i < sizeof(k->name) - 1u) {
            k->name[i] = (ch >= 0x20u && ch < 0x7Fu) ? (char)ch : '?';
            k->name[i + 1u] = '\0';
        }
    }
    read_state(in, &k->from);
    read_state(in, &k->to);
    magic(in, 0x456789ABu);
    k->cycles = get(in, 4u);
    n = get(in, 4u);
    uint32_t when = 0u;

    k->nbus = 0u;
    k->odd = false;
    for (uint32_t i = 0u; i < n && !in->bad; i++) {
        const uint32_t kind = get(in, 1u);
        uint32_t fc;
        uint32_t at;
        uint32_t v;
        uint32_t high;
        uint32_t low;

        const uint32_t began = when;

        when += get(in, 4u);
        if (kind == 0u) {
            continue;
        }
        fc = get(in, 4u);
        at = get(in, 4u) & MEM_MASK & ~1u;
        v = get(in, 4u) & 0xFFFFu;
        high = get(in, 4u);
        low = get(in, 4u);
        if (kind > 5u || (high | low) == 0u) {
            in->bad = true;
        } else if (kind > 3u) { /* no strobe: nothing sees it */
            k->odd = true;
        } else if (k->nbus + 2u > MAX_BUS) {
            in->bad = true;
        } else {
            access_t a = {.at = (high != 0u) ? at : at | 1u,
                          .size = (high != 0u && low != 0u) ? 2u : 1u,
                          .write = kind == 1u};

            a.v = (uint16_t)((a.size == 2u) ? v
                             : (high != 0u) ? v >> 8
                                            : v & 0xFFu);
            k->bus[k->nbus].program = (fc & 3u) == 2u;
            k->bus[k->nbus].when = began;
            k->bus[k->nbus++].a = a;
        }
    }
}

/* ------------------------------------------------------------------ */
/* The machine                                                         */
/* ------------------------------------------------------------------ */

static uint8_t *g_mem;
static access_t g_log[MAX_BUS];
static uint32_t g_nlog;

static void put16(uint32_t at, uint32_t v)
{
    g_mem[at] = (uint8_t)(v >> 8);
    g_mem[at + 1u] = (uint8_t)v;
}

static uint32_t get16(uint32_t at)
{
    return ((uint32_t)g_mem[at] << 8) | g_mem[at + 1u];
}

static void note(uint32_t at, uint32_t size, uint32_t v, bool write)
{
    if (g_nlog < MAX_BUS) {
        g_log[g_nlog++] = (access_t){
            .at = at, .v = (uint16_t)v, .size = (uint8_t)size, .write = write};
    }
}

/* ctx is where in memory the device starts. */
static emu_fault_t dev_read(void *ctx, uint32_t off, uint32_t size,
                            uint32_t *out)
{
    const uint32_t at = (uint32_t)((const uint8_t *)ctx - g_mem) + off;

    if (size > 2u) {
        return EMU_FAULT_LOAD; /* the core's bus is 16 bits wide */
    }
    *out = (size == 2u) ? get16(at) : g_mem[at];
    note(at, size, *out, false);
    return EMU_FAULT_NONE;
}

static emu_fault_t dev_write(void *ctx, uint32_t off, uint32_t size, uint32_t v)
{
    const uint32_t at = (uint32_t)((const uint8_t *)ctx - g_mem) + off;

    if (size > 2u) {
        return EMU_FAULT_STORE;
    }
    if (size == 2u) {
        put16(at, v);
    } else {
        g_mem[at] = (uint8_t)v;
    }
    note(at, size, v & ((size == 2u) ? 0xFFFFu : 0xFFu), true);
    return EMU_FAULT_NONE;
}

static const emu_dev_ops_t k_dev = {.read = dev_read, .write = dev_write};

static bool part(emu_bus_t *bus, uint32_t from, uint32_t to, bool ram)
{
    if (from >= to) {
        return true;
    }
    return ram ? emu_bus_add_ram(bus, "ram", from, &g_mem[from], to - from)
               : emu_bus_add_mmio(bus, "dev", from, to - from, &k_dev,
                                  &g_mem[from]);
}

/*
 * The instruction's words in RAM, or it and the word before where that is
 * not four bytes; around it what the run asks for. With --ram the four
 * bytes after it stay the device's, which no block can be made of. One
 * that ends in an address error stops the block itself, and may stack the
 * word after it: that is there too.
 */
static bool build(emu_bus_t *bus, uint32_t pc, uint32_t words, bool ram,
                  uint32_t *from, uint32_t *to)
{
    *from = (words == 1u) ? pc - 2u : pc;
    *to = pc + 2u * words;
    if (*from >= MEM_SIZE || *to > MEM_SIZE - 8u || *from < 8u) {
        return false;
    }
    emu_bus_init(bus);
    emu_bus_set_big_endian(bus, true);
    return part(bus, 0u, *from, ram) &&
           emu_bus_add_ram(bus, "code", *from, &g_mem[*from], *to - *from) &&
           part(bus, *to, *to + 4u, false) &&
           part(bus, *to + 4u, MEM_SIZE, ram);
}

/* ------------------------------------------------------------------ */
/* A case                                                              */
/* ------------------------------------------------------------------ */

enum { D_REGS, D_FLAGS, D_MEM, D_TIME, D_BUS, D_WHEN, D_HELD, D_KINDS };
static const char *const k_kind[D_KINDS] = {"regs", "flags", "mem", "time",
                                            "bus",  "when",  "held"};

typedef struct {
    uint32_t ran;
    uint32_t left_out;
    uint32_t odd;
    uint32_t wrong[2][D_KINDS]; /* [ends in an address error] */
    uint32_t any[2];
    uint32_t who[4];
} sum_t;

enum { BY_BLOCK, BY_STEP, BY_WHOLE, BY_NONE };

/* Who has run how many so far. */
static void count(uint64_t n[4])
{
#if EMU_HAVE_JIT
    const m68k_ir_stats_t *const s = m68k_ir_get_stats();
    emu_jit_stats_t j;

    emu_jit_get_stats(&j);
    n[BY_BLOCK] = j.block_entries;
    n[BY_STEP] = s->steps;
    n[BY_WHOLE] = s->whole + s->short_blocks;
    n[BY_NONE] = j.interp_fallbacks;
#else
    memset(n, 0, 4u * sizeof(n[0]));
#endif
}

static uint32_t g_only = 0xFFu; /* the kinds --show shows */
static bool g_only_odd; /* and of which cases       */
static m68k_cpu_t g_cpu;
static emu_bus_t g_bus;

/* The accesses that are the prefetch's, which this core does not model,
 * and those to the instruction's own words, which it does not log. */
static bool expected(const case_t *k, uint32_t i, uint32_t from, uint32_t to)
{
    const access_t *const a = &k->bus[i].a;
    const uint32_t next = (k->to.v[S_PC] - 4u) & MEM_MASK & ~1u;

    if (a->at >= from && a->at < to) {
        return false;
    }
    return !(
        k->bus[i].program && !a->write &&
        ((a->at >= to && a->at < to + 4u) || ((a->at - next) & MEM_MASK) < 4u));
}

static bool same_bus(const case_t *k, uint32_t from, uint32_t to)
{
    uint32_t n = 0u;

    for (uint32_t i = 0u; i < k->nbus; i++) {
        if (!expected(k, i, from, to)) {
            continue;
        }
        if (n == g_nlog || g_log[n].at != k->bus[i].a.at ||
            g_log[n].v != k->bus[i].a.v || g_log[n].size != k->bus[i].a.size ||
            g_log[n].write != k->bus[i].a.write) {
            return false;
        }
        n++;
    }
    return n == g_nlog;
}

/* That m68k_words_held says which of the two words after the instruction had
 * been fetched when it makes each write. */
static bool same_held(const case_t *k, const m68k_insn_t *d, uint32_t pc,
                      uint32_t to)
{
    uint32_t held = (to == pc + 2u) ? 1u : 0u; /* it starts with two */
    uint32_t writes = 0u;

    if (((k->to.v[S_PC] - 4u) & MEM_MASK) != to) {
        return true; /* it has gone somewhere else */
    }
    for (uint32_t i = 0u; i < k->nbus; i++) {
        const access_t *const a = &k->bus[i].a;

        if (a->write) { /* a long that is read first goes low half first */
            if (m68k_words_held(d, writes++ == 0u) != held) {
                return false;
            }
        } else if (k->bus[i].program) {
            held |= (a->at == to) ? 1u : (a->at == to + 2u) ? 2u : 0u;
        }
    }
    return true;
}

/* That m68k_access_time says when each of them starts. */
static bool same_times(const case_t *k, const m68k_insn_t *d, uint32_t from,
                       uint32_t to)
{
    uint32_t nth[2] = {0u, 0u};

    for (uint32_t i = 0u; i < k->nbus; i++) {
        const access_t *const a = &k->bus[i].a;

        if (expected(k, i, from, to) &&
            m68k_access_time(d, a->write, nth[a->write ? 1u : 0u]++) !=
                k->bus[i].when) {
            return false;
        }
    }
    return true;
}

/* The cases' pc is where the next word is fetched from: two words are held
 * already, but for a STOP, which waits before it asks for them. */
static uint32_t pc_of(const m68k_cpu_t *c)
{
    return c->pc + ((c->state == EMU_STATE_WFI) ? 0u : 4u);
}

static void show(const case_t *k, uint32_t kinds, uint32_t pc,
                 const m68k_insn_t *d, uint32_t from, uint32_t to,
                 uint64_t periods)
{
    char text[128];
    uint16_t w[5];
    const m68k_cpu_t *const c = &g_cpu;
    uint32_t mine[S_WORDS];

    for (uint32_t i = 0u; i < 5u; i++) { /* as they were */
        w[i] = 0u;
        for (uint32_t j = 0u; j < k->from.nram; j++) {
            if (k->from.ram[j].at == ((pc + 2u * i) & MEM_MASK)) {
                w[i] = k->from.ram[j].v;
            }
        }
    }
    (void)m68k_disasm_words(text, sizeof(text), pc, w, 5u);
    printf("  %s | %s | from sr %04x:", k->name, text,
           (unsigned)k->from.v[S_SR]);
    for (uint32_t i = 0u; i < D_KINDS; i++) {
        printf("%s", ((kinds >> i) & 1u) != 0u ? " " : "");
        printf("%s", ((kinds >> i) & 1u) != 0u ? k_kind[i] : "");
    }
    printf("\n");
    memcpy(mine, c->r, 15u * sizeof(mine[0]));
    mine[S_USP] = m68k_get_usp(c);
    mine[S_SSP] = (c->sr_sys & M68K_SR_S) != 0u ? c->r[M68K_SP] : c->other_sp;
    mine[S_SR] = m68k_get_sr(c);
    mine[S_PC] = pc_of(c);
    for (uint32_t i = 0u; i <= S_PC; i++) {
        if (mine[i] != k->to.v[i]) {
            printf("    %c%u %08x, wanted %08x, was %08x\n",
                   (i < 8u)    ? 'd'
                   : (i < 15u) ? 'a'
                               : "uscp"[i - 15u],
                   (unsigned)((i < 15u) ? i & 7u : 0u), (unsigned)mine[i],
                   (unsigned)k->to.v[i], (unsigned)k->from.v[i]);
        }
    }
    for (uint32_t i = 0u; i < k->to.nram; i++) {
        if (get16(k->to.ram[i].at) != k->to.ram[i].v) {
            printf("    [%06x] %04x, wanted %04x\n", (unsigned)k->to.ram[i].at,
                   (unsigned)get16(k->to.ram[i].at), (unsigned)k->to.ram[i].v);
        }
    }
    if (periods != k->cycles) {
        printf("    periods %u, wanted %u\n", (unsigned)periods,
               (unsigned)k->cycles);
    }
    if (((kinds >> D_WHEN) & 1u) != 0u) {
        uint32_t nth[2] = {0u, 0u};

        printf("    said, wanted:");
        for (uint32_t i = 0u; i < k->nbus; i++) {
            const bool write = k->bus[i].a.write;

            if (expected(k, i, from, to)) {
                printf(" %s%u,%u", write ? "w" : "r",
                       (unsigned)m68k_access_time(d, write,
                                                  nth[write ? 1u : 0u]++),
                       (unsigned)k->bus[i].when);
            }
        }
        printf("\n");
    }
    if (((kinds >> D_BUS) & 1u) != 0u) {
        printf("    did   ");
        for (uint32_t i = 0u; i < g_nlog; i++) {
            printf(" %s%06x.%c=%x", g_log[i].write ? "w" : "",
                   (unsigned)g_log[i].at, g_log[i].size == 2u ? 'w' : 'b',
                   (unsigned)g_log[i].v);
        }
        printf("\n    wanted");
        for (uint32_t i = 0u; i < k->nbus; i++) {
            if (expected(k, i, from, to)) {
                printf(" %s%06x.%c=%x", k->bus[i].a.write ? "w" : "",
                       (unsigned)k->bus[i].a.at,
                       k->bus[i].a.size == 2u ? 'w' : 'b',
                       (unsigned)k->bus[i].a.v);
            }
        }
        printf("\n");
    }
}

static void run(const case_t *k, const emu_backend_t *by, bool ram,
                uint32_t *to_show, sum_t *sum)
{
    m68k_cpu_t *const c = &g_cpu;
    const uint32_t pc = (k->from.v[S_PC] - 4u) & MEM_MASK;
    const uint32_t sr = k->from.v[S_SR];
    const uint32_t x = k->odd ? 1u : 0u;
    uint32_t kinds = 0u;
    uint32_t from;
    uint32_t to;
    uint32_t did = 0u;
    uint64_t periods;
    uint64_t retired;
    uint64_t before[4];
    uint64_t after[4];
    m68k_insn_t d;

    for (uint32_t i = 0u; i < k->from.nram; i++) {
        put16(k->from.ram[i].at, k->from.ram[i].v);
    }
    if ((pc & 1u) != 0u || pc >= MEM_SIZE - 16u) {
        sum->left_out++;
        return;
    }
    m68k_decode((uint16_t)get16(pc), &d);
    if (!build(&g_bus, pc, d.words + x, ram, &from, &to)) {
        sum->left_out++;
        return;
    }
    m68k_cpu_reset(c, pc);
    /* The whole address: a program sees its top byte in what is stacked. */
    c->pc = k->from.v[S_PC] - 4u;
    m68k_set_sr(c, sr);
    memcpy(c->r, k->from.v, 15u * sizeof(c->r[0]));
    c->r[M68K_SP] = k->from.v[(sr & M68K_SR_S) != 0u ? S_SSP : S_USP];
    c->other_sp = k->from.v[(sr & M68K_SR_S) != 0u ? S_USP : S_SSP];
    /* The case is the instruction, without the trace that would follow. */
    c->attn.why.trace = 0u;
    /* One instruction and no more, whatever a unit is to the backend. */
    c->cycles = 1000u;
    c->deadline = 1001u;
    c->timed = true;
    g_nlog = 0u;
    retired = c->retired;
    count(before);
    (void)by->run((emu_cpu_t *)(void *)c, 1u, &did);
    count(after);
    periods = c->cycles - 1000u;
    for (uint32_t i = BY_NONE + 1u; i-- > 0u;) {
        if (after[i] != before[i]) {
            sum->who[i]++;
            break;
        }
    }

    if (memcmp(c->r, k->to.v, 15u * sizeof(c->r[0])) != 0 ||
        m68k_get_usp(c) != k->to.v[S_USP] ||
        ((c->sr_sys & M68K_SR_S) != 0u ? c->r[M68K_SP] : c->other_sp) !=
            k->to.v[S_SSP] ||
        pc_of(c) != k->to.v[S_PC]) {
        kinds |= 1u << D_REGS;
    }
    if (m68k_get_sr(c) != k->to.v[S_SR]) {
        kinds |= 1u << D_FLAGS;
    }
    for (uint32_t i = 0u; i < k->to.nram; i++) {
        if (get16(k->to.ram[i].at) != k->to.ram[i].v) {
            kinds |= 1u << D_MEM;
        }
    }
    if (periods != k->cycles) {
        kinds |= 1u << D_TIME;
    }
    if (!ram && !same_bus(k, from, to)) {
        kinds |= 1u << D_BUS;
    }
    /* An exception's own accesses are nobody's. */
    if (!k->odd && c->retired != retired && !same_times(k, &d, from, to)) {
        kinds |= 1u << D_WHEN;
    }
    if (!k->odd && !same_held(k, &d, pc, to)) {
        kinds |= 1u << D_HELD;
    }
    sum->ran++;
    sum->odd += x;
    sum->any[x] += (kinds != 0u) ? 1u : 0u;
    for (uint32_t i = 0u; i < D_KINDS; i++) {
        sum->wrong[x][i] += (kinds >> i) & 1u;
    }
    if ((kinds & g_only) != 0u && k->odd == g_only_odd && *to_show != 0u) {
        (*to_show)--;
        show(k, kinds, pc, &d, from, to, periods);
    }
    /* What a case does not list is 0, in the next one too. */
    for (uint32_t i = 0u; i < k->from.nram; i++) {
        put16(k->from.ram[i].at, 0u);
    }
    for (uint32_t i = 0u; i < k->to.nram; i++) {
        put16(k->to.ram[i].at, 0u);
    }
    for (uint32_t i = 0u; i < g_nlog; i++) {
        put16(g_log[i].at & ~1u, 0u);
    }
}

#if M68K_020
static m68k_model_t g_later; /* the 68000 where it is not asked for */

enum { O_ODD, O_OTHER, O_INDEX, O_RTE, O_SR, O_MOVEM, O_LINK, O_MASTER, O_KINDS };
static const char *const k_out[O_KINDS] = {"odd",  "other", "index", "rte",
                                           "sr-user", "movem", "link-a7",
                                           "master"};
typedef struct {
    uint32_t ran, trapped, wrong;
    uint32_t out[O_KINDS];
    uint32_t who[4];
} later_t;

/* The reason the two are not to agree, or O_KINDS. */
static uint32_t apart(const case_t *k, uint32_t pc, const m68k_insn_t *d,
                      const m68k_insn_t *d2)
{
    const uint32_t src = m68k_ea_words(d->src, d->size);
    const uint32_t dst = m68k_ea_words(d->dst, d->size);
    const uint32_t at = pc + 2u * (d->words - src - dst);

    if (k->odd) {
        return O_ODD;
    }
    if (d->op != d2->op || d->size != d2->size || d->src != d2->src) {
        return O_OTHER;
    }
    if (((M68K_EA_MODE(d->src) == 6u || d->src == M68K_EA_PC_INDEX) &&
         (get16(at) & 0x0700u) != 0u) ||
        ((M68K_EA_MODE(d->dst) == 6u || d->dst == M68K_EA_PC_INDEX) &&
         (get16(at + 2u * src) & 0x0700u) != 0u)) {
        return O_INDEX;
    }
    if (d->op == (uint8_t)M68K_OP_RTE) {
        return O_RTE;
    }
    if (d->op == (uint8_t)M68K_OP_MOVE_FROM_SR && (k->from.v[S_SR] & M68K_SR_S) == 0u) {
        return O_SR;
    }
    if (d->op == (uint8_t)M68K_OP_MOVEM_TO_MEM && M68K_EA_MODE(d->dst) == 4u &&
        ((get16(pc + 2u) >> (7u - M68K_EA_REG(d->dst))) & 1u) != 0u) {
        return O_MOVEM;
    }
    if (d->op == (uint8_t)M68K_OP_LINK && d->src == M68K_SP) {
        return O_LINK;
    }
    return O_KINDS;
}

static void run_later(const case_t *k, const emu_backend_t *by, uint32_t *to_show,
                      later_t *sum)
{
    m68k_cpu_t *const c = &g_cpu;
    const uint32_t pc = (k->from.v[S_PC] - 4u) & MEM_MASK;
    const uint32_t sr = k->from.v[S_SR];
    const uint32_t want_sr = k->to.v[S_SR];
    uint32_t kinds = 0u;
    uint32_t why;
    uint32_t flags = 0xFFFFu;
    uint32_t did = 0u;
    uint64_t retired;
    uint64_t before[4];
    uint64_t after[4];
    m68k_insn_t d;
    m68k_insn_t d2;

    for (uint32_t i = 0u; i < k->from.nram; i++) {
        put16(k->from.ram[i].at, k->from.ram[i].v);
    }
    m68k_decode((uint16_t)get16(pc), &d);
    m68020_decode((uint16_t)get16(pc), g_later, &d2);
    why = apart(k, pc, &d, &d2);
    if (why == O_KINDS) {
        m68k_cpu_reset(c, pc);
        c->pc = k->from.v[S_PC] - 4u;
        m68k_set_sr(c, sr);
        memcpy(c->r, k->from.v, 15u * sizeof(c->r[0]));
        c->r[M68K_SP] = k->from.v[(sr & M68K_SR_S) != 0u ? S_SSP : S_USP];
        c->other_sp = k->from.v[(sr & M68K_SR_S) != 0u ? S_USP : S_SSP];
        c->attn.why.trace = 0u;
        retired = c->retired;
#if EMU_HAVE_JIT
        if (by != &m68k_backend_interp) {
            c->cycles = 1000u; /* as run */
            c->deadline = 1001u;
            c->timed = true;
            m68k_code_forget(c);
            count(before);
            (void)by->run((emu_cpu_t *)(void *)c, 1u, &did);
            count(after);
            for (uint32_t i = BY_NONE + 1u; i-- > 0u;) {
                if (after[i] != before[i]) {
                    sum->who[i]++;
                    break;
                }
            }
        } else
#endif
        {
            (void)m68020_run(c, 1u, &did);
        }
        if ((c->sr_sys & (M68020_SR_T0 | M68020_SR_M)) != 0u) {
            why = O_MASTER;
        }
    }
    if (why != O_KINDS) {
        sum->out[why]++;
    } else {
        const bool trapped = c->retired == retired;

        if ((d.op == (uint8_t)M68K_OP_DIVU || d.op == (uint8_t)M68K_OP_DIVS) &&
            (want_sr & 2u) != 0u) {
            flags = 0xFFF3u; /* not N and Z */
        } else if (d.op == (uint8_t)M68K_OP_CHK) {
            flags = 0xFFF8u; /* not Z, V and C */
        }
        if (pc_of(c) != k->to.v[S_PC]) {
            kinds |= 1u << D_REGS;
        }
        if (((m68k_get_sr(c) ^ want_sr) & flags) != 0u) {
            kinds |= 1u << D_FLAGS;
        }
        if (trapped) {
            /* a frame of a word more, or of three */
            const uint32_t sp = c->r[M68K_SP] & MEM_MASK;

            if (memcmp(c->r, k->to.v, 15u * sizeof(c->r[0])) != 0) {
                kinds |= 1u << D_REGS;
            }
            for (uint32_t i = 0u; i < 16u; i++) {
                g_mem[(sp + i) & MEM_MASK] = 0u;
            }
            sum->trapped++;
        } else {
            if (memcmp(c->r, k->to.v, 15u * sizeof(c->r[0])) != 0 ||
                m68k_get_usp(c) != k->to.v[S_USP] ||
                ((c->sr_sys & M68K_SR_S) != 0u ? c->r[M68K_SP] : c->other_sp) !=
                    k->to.v[S_SSP]) {
                kinds |= 1u << D_REGS;
            }
            for (uint32_t i = 0u; i < k->to.nram; i++) {
                if (get16(k->to.ram[i].at) != k->to.ram[i].v) {
                    kinds |= 1u << D_MEM;
                }
            }
        }
        sum->ran++;
        sum->wrong += (kinds != 0u) ? 1u : 0u;
        if (kinds != 0u && *to_show != 0u) {
            (*to_show)--;
            show(k, kinds, pc, &d, 0u, MEM_SIZE, k->cycles);
        }
    }
    for (uint32_t i = 0u; i < k->from.nram; i++) {
        put16(k->from.ram[i].at, 0u);
    }
    for (uint32_t i = 0u; i < k->to.nram; i++) {
        put16(k->to.ram[i].at, 0u);
    }
}
#endif

/* ------------------------------------------------------------------ */

static bool file(const char *path, const emu_backend_t *by, bool ram,
                 uint32_t to_show)
{
    static case_t k;
    const char *const slash = strrchr(path, '/');
    const char *const name = (slash != NULL) ? slash + 1 : path;
    const char *const ext = strstr(name, ".json");
    FILE *const f = fopen(path, "rb");
    uint8_t *all = NULL;
    long size = -1;
    in_t in = {0};
    sum_t sum = {0};
#if M68K_020
    later_t later = {0};
#endif
    uint32_t n;

    if (f != NULL && fseek(f, 0, SEEK_END) == 0) {
        size = ftell(f);
        rewind(f);
    }
    if (size > 0 && size < (256l << 20)) {
        all = malloc((size_t)size);
    }
    if (all == NULL || fread(all, 1u, (size_t)size, f) != (size_t)size) {
        fprintf(stderr, "m68k-sst: cannot read %s\n", path);
        free(all);
        if (f != NULL) {
            (void)fclose(f);
        }
        return false;
    }
    (void)fclose(f);
    in.p = all;
    in.left = (size_t)size;
    if (get(&in, 4u) != 0x1A3F5D71u) {
        in.bad = true;
    }
    n = get(&in, 4u);
    for (uint32_t i = 0u; i < n && !in.bad; i++) {
        read_case(&in, &k);
        if (in.bad) {
            break;
        }
#if M68K_020
        if (g_later != M68K_MODEL_68000) {
            run_later(&k, by, &to_show, &later);
            continue;
        }
#endif
        run(&k, by, ram, &to_show, &sum);
    }
    free(all);
    if (in.bad || in.left != 0u) {
        fprintf(stderr, "m68k-sst: %s is not a file of cases\n", path);
        return false;
    }
#if M68K_020
    if (g_later != M68K_MODEL_68000) {
        printf("%.*s ran %u wrong %u trapped %u",
               (int)((ext != NULL) ? (size_t)(ext - name) : strlen(name)), name,
               (unsigned)later.ran, (unsigned)later.wrong, (unsigned)later.trapped);
        for (uint32_t i = 0u; i < O_KINDS; i++) {
            printf(" %s %u", k_out[i], (unsigned)later.out[i]);
        }
        if (by != &m68k_backend_interp) {
            printf(" lowered %u", (unsigned)later.who[BY_BLOCK]);
        }
        printf("\n");
        return true;
    }
#endif
    printf("%.*s ran %u out %u",
           (int)((ext != NULL) ? (size_t)(ext - name) : strlen(name)), name,
           (unsigned)sum.ran, (unsigned)sum.left_out);
    for (uint32_t x = 0u; x < 2u; x++) {
        printf(" %s %u of %u", x != 0u ? "odd" : "wrong", (unsigned)sum.any[x],
               (unsigned)(x != 0u ? sum.odd : sum.ran - sum.odd));
        for (uint32_t i = 0u; i < D_KINDS; i++) {
            printf(" %s%s %u", k_kind[i], x != 0u ? "x" : "",
                   (unsigned)sum.wrong[x][i]);
        }
    }
    if (by != &m68k_backend_interp) {
        printf(" lowered %u step %u whole %u apart %u",
               (unsigned)sum.who[BY_BLOCK], (unsigned)sum.who[BY_STEP],
               (unsigned)sum.who[BY_WHOLE], (unsigned)sum.who[BY_NONE]);
    }
    printf("\n");
    return true;
}

int main(int argc, char **argv)
{
    const emu_backend_t *by = &m68k_backend_interp;
    uint32_t to_show = 0u;
    bool ram = false;
    bool ok = true;
    int i = 1;

    for (; i < argc && strncmp(argv[i], "--", 2u) == 0; i++) {
        if (strcmp(argv[i], "--ram") == 0) {
            ram = true;
        } else if (strcmp(argv[i], "--show") == 0 && i + 1 < argc) {
            to_show = (uint32_t)strtoul(argv[++i], NULL, 0);
#if M68K_020
        } else if (strcmp(argv[i], "--later") == 0 && i + 1 < argc) {
            g_later = m68k_part(argv[++i]);
#endif
        } else if (strcmp(argv[i], "--odd") == 0) {
            g_only_odd = true;
        } else if (strcmp(argv[i], "--only") == 0 && i + 1 < argc) {
            i++;
            g_only = 0u;
            for (uint32_t k = 0u; k < D_KINDS; k++) {
                g_only |= (strcmp(argv[i], k_kind[k]) == 0) ? 1u << k : 0u;
            }
#if EMU_HAVE_JIT
        } else if (strcmp(argv[i], "--jit") == 0) {
            by = &m68k_backend_jit;
#endif
        } else {
            fprintf(stderr, "m68k-sst: no option %s\n", argv[i]);
            return 2;
        }
    }
    if (i == argc) {
        fprintf(stderr, "usage: m68k-sst [--jit] [--ram] [--show N] FILE...\n");
        return 2;
    }
    g_mem = calloc(1u, MEM_SIZE);
    if (g_mem == NULL) {
        return 2;
    }
    emu_bus_init(&g_bus);
    m68k_cpu_init(&g_cpu, &g_bus);
#if M68K_020
    if (g_later != M68K_MODEL_68000) {
        emu_bus_set_big_endian(&g_bus, true);
        if (!emu_bus_add_ram(&g_bus, "ram", 0u, g_mem, MEM_SIZE)) {
            return 2;
        }
        m68020_set_model(&g_cpu, g_later, M68K_FPU_NONE);
        g_cpu.ext.addr_mask = MEM_MASK;
#if EMU_HAVE_JIT
        m68k_ir_set_block_most(1u);
#endif
    }
#endif
    if (by->init != NULL && !by->init((emu_cpu_t *)(void *)&g_cpu)) {
        fprintf(stderr, "m68k-sst: the %s backend did not start\n", by->name);
        return 2;
    }
    for (; i < argc; i++) {
        ok = file(argv[i], by, ram, to_show) && ok;
    }
#if defined(EMU_JIT_DIFF)
    ok = ok && g_diffs == 0u;
#endif
    return ok ? 0 : 1;
}
