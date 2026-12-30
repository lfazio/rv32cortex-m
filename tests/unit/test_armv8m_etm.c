/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_armv8m_etm.c - the trace of the Cortex-M33 and the Cortex-M55, by both
 * backends.
 *
 * What their ETMs say was asked of an RP2350 and of an STM32N6, and ctest replays
 * the answers (tests/armv7m-diff/etm8.S). This is what those do not ask: programs
 * long enough to be translated, for which the bytes have to be the interpreter's, and
 * encodings whose should-be bits are wrong, which these two cores run -- **so the
 * bytes have to be those of the instruction written as it should be**. The packets
 * themselves are test_armv7m_tu.c's.
 */
#include "tests.h"

#include "armv7m/armv7m_backend.h"
#include "armv7m/armv7m_cpu.h"
#include "armv7m/armv7m_etm.h"
#include "armv7m/armv7m_tu.h"
#include "emu/emu_bus.h"
#include "emu/emu_jit.h"

#include "../../src/frontend/armv7m/armv8m_tz.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#if ARMV7M_TU && ARMV8M_TZ_ANY

#define RAM_BASE 0x20000000u
#define RAM_SIZE 0x10000u
#define CODE (RAM_BASE + 0x1000u)
#define HANDLER_AT (RAM_BASE + 0x0800u)

#define TPIU_FFCR 0xE0040304u
#define TRCPRGCTLR 0xE0041004u
#define TRCCONFIGR 0xE0041010u
#define TRCTRACEIDR 0xE0041040u
#define TRCVICTLR 0xE0041080u

#define BRANCHES (1u << 3) /* TRCCONFIGR: an address each branch */
#define CYCLES (1u << 4)
#define TIMES (1u << 11)
#define RETURNS (1u << 12)

#define NOP 0xBF00u
#define BKPT 0xBE00u
#define WORDS(a) (sizeof(a) / sizeof((a)[0]))

static uint8_t g_ram[RAM_SIZE];
static armv7m_cpu_t g_cpu;
static emu_bus_t g_bus;
static uint64_t g_began;
static bool g_m55;

static struct {
    uint8_t b[1u << 18];
    uint32_t n;
} g_pin, g_etm;

static void pin(void *ctx, const uint8_t *bytes, uint32_t n)
{
    (void)ctx;
    if (n <= sizeof(g_pin.b) - g_pin.n) {
        memcpy(&g_pin.b[g_pin.n], bytes, n);
        g_pin.n += n;
    }
}

static void poke(uint32_t addr, uint32_t v)
{
    CHECK_EQ(emu_bus_write(&g_bus, addr, 4u, v), EMU_FAULT_NONE);
}

static void put(uint32_t at, const uint16_t *hw, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        CHECK_EQ(emu_bus_write(&g_bus, at + 2u * i, 2u, hw[i]), EMU_FAULT_NONE);
    }
}

/* A core of one of the two, stopped at the program, the trace set up as asked and not
 * yet on. PendSV's handler is a return. */
static void fresh(const uint16_t *hw, uint32_t n, uint32_t configr)
{
    static const uint16_t k_handler[] = {0x3601, 0x4770}; /* adds r6, #1; bx lr */
    armv7m_cpu_t *const c = &g_cpu;

    memset(g_ram, 0, sizeof(g_ram));
    memset(c, 0, sizeof(*c));
    memset(&g_pin, 0, sizeof(g_pin));
    emu_bus_init(&g_bus);
    CHECK(emu_bus_add_ram(&g_bus, "ram", RAM_BASE, g_ram, RAM_SIZE));
    CHECK(emu_bus_add_mmio(&g_bus, "tu", ARMV7M_TU_BASE, ARMV7M_TU_SIZE,
                           &armv7m_tu_ops, c));
    CHECK(emu_bus_add_mmio(&g_bus, "tpiu", ARMV7M_TPIU_BASE, ARMV7M_TPIU_SIZE,
                           &armv7m_tpiu_ops, c));
    CHECK(emu_bus_add_mmio(&g_bus, "scs", ARMV7M_SCS_BASE, ARMV7M_SCS_SIZE,
                           &armv8m_tz_scs_ops, c));
    c->bus = &g_bus;
    c->v8 = true;
    c->v81 = g_m55;
    c->tz = true;
    armv7m_reset_state(c);
    c->state = EMU_STATE_RUNNING;
    c->vtor = RAM_BASE;
    c->cpacr = 0x00F00000u;
    c->r[ARMV7M_SP] = RAM_BASE + 0xF000u;
    c->r[ARMV7M_PC] = CODE;
    c->access_priv = true;
    put(CODE, hw, n);
    put(HANDLER_AT, k_handler, WORDS(k_handler));
    poke(RAM_BASE + 4u * ARMV7M_EXC_PENDSV, HANDLER_AT | 1u);
    armv7m_tu_reset(c);
    armv7m_tu_set_swo(c, true, pin, NULL);
    armv7m_tu_enable(c, true);
    poke(TPIU_FFCR, 0x102u);
    poke(TRCTRACEIDR, 2u);
    poke(TRCVICTLR, 0x201u);
    poke(TRCCONFIGR, configr);
    poke(TRCPRGCTLR, 1u);
    g_began = c->retired;
}

/* What the port's frames hold of the ETM's, in g_etm (IHI 0029, D4.2). */
static void read_frames(void)
{
    uint32_t of = 0u;

    g_etm.n = 0u;
    for (uint32_t at = 0u; at + 16u <= g_pin.n;) {
        const uint8_t *const b = &g_pin.b[at];

        if (b[0] == 0xFFu && b[1] == 0xFFu && b[2] == 0xFFu && b[3] == 0x7Fu) {
            at += 4u;
            continue;
        }
        for (uint32_t i = 0u; i < 16u; i += 2u) {
            const uint32_t low = (uint32_t)(b[15] >> (i / 2u)) & 1u;
            const uint32_t was = of;

            if ((b[i] & 1u) != 0u) {
                of = b[i] >> 1;
            } else if (of == 2u) {
                g_etm.b[g_etm.n++] = (uint8_t)(b[i] | low);
            }
            /* The byte behind a change is still the one before's, if it says so. */
            if (i != 14u && ((b[i] & 1u) != 0u && low != 0u ? was : of) == 2u) {
                g_etm.b[g_etm.n++] = b[i + 1u];
            }
        }
        at += 16u;
    }
}

/* The program to its BKPT, and then all of its trace in g_etm. What was translated,
 * and how much of it was left to the interpreter, in the statistics. */
static void go(bool jit, uint32_t *entered, uint32_t *fell)
{
#if EMU_HAVE_JIT
    const emu_backend_t *const by = jit ? &armv7m_backend_jit : &armv7m_backend_interp;
    emu_jit_stats_t before;
    emu_jit_stats_t after;
#else
    const emu_backend_t *const by = &armv7m_backend_interp;
#endif
    const emu_backend_t *const was = armv7m_backend;
    emu_cpu_t *const cpu = (emu_cpu_t *)(void *)&g_cpu;

    armv7m_backend = by;
#if EMU_HAVE_JIT
    if (jit) {
        CHECK(by->init(cpu));
        by->reset(cpu);
    }
    emu_jit_get_stats(&before);
#endif
    for (uint32_t i = 0u; i < 100u && g_cpu.state == EMU_STATE_RUNNING; i++) {
        uint32_t did = 0u;

        (void)by->run(cpu, i < 4u ? 3u : 1000u, &did);
        armv7m_tu_slice(&g_cpu);
    }
#if EMU_HAVE_JIT
    emu_jit_get_stats(&after);
    *entered = after.block_entries - before.block_entries;
    *fell = after.interp_fallbacks - before.interp_fallbacks;
#else
    (void)jit;
    *entered = *fell = 0u;
#endif
    armv7m_backend = was;
    CHECK_EQ(g_cpu.state, EMU_STATE_HALTED);
    poke(TRCPRGCTLR, 0u);
    poke(TPIU_FFCR, 0x100u);
    read_frames();
}

/*
 * The program by the interpreter, and by blocks: the bytes, the registers and the count
 * are the same. One instruction in `few`, if that is not 0, is the most that a block may
 * have left to the interpreter. What the ETM said is left in g_etm.
 */
static void both(const uint16_t *hw, uint32_t n, uint32_t configr, uint32_t few)
{
    static uint8_t s_want[sizeof(g_etm.b)];
    uint32_t entered;
    uint32_t fell;
    uint32_t r[13];

    fresh(hw, n, configr);
    go(false, &entered, &fell);
    CHECK(g_etm.n > 24u);
#if EMU_HAVE_JIT
    const uint32_t bytes = g_etm.n;
    const uint64_t retired = g_cpu.retired - g_began;

    memcpy(s_want, g_etm.b, bytes);
    memcpy(r, g_cpu.r, sizeof(r));
    fresh(hw, n, configr);
    go(true, &entered, &fell);
    CHECK_EQ(g_etm.n, bytes);
    CHECK(memcmp(g_etm.b, s_want, bytes) == 0);
    CHECK(memcmp(g_cpu.r, r, sizeof(r)) == 0);
    CHECK_EQ(g_cpu.retired - g_began, retired);
    if (few != 0u) {
        CHECK(entered != 0u && fell < retired / few);
    }
#else
    (void)s_want;
    (void)r;
    (void)few;
#endif
}

static const uint32_t k_options[] = {
    0u,      BRANCHES,       CYCLES, TIMES, RETURNS, CYCLES | TIMES,
    BRANCHES | CYCLES | TIMES | RETURNS,
};

/*
 * A branch of every kind, two hundred times. The should-be bits of BX, BLX, TBB and ISB
 * are right the first time and wrong the second, and it is the same trace.
 */
static void test_branches(void)
{
    enum { TBB = 11, BLX = 16, ISB = 21, BX = 29 }; /* where those are, below */
    static const uint16_t hw[] = {
        0x25C8,         /*    movs  r5, #200   */
        0x2001,         /* 1: movs  r0, #1     */
        0xF000, 0xF818, /*    bl    7f         */
        0xB110,         /*    cbz   r0, 2f     */
        0xB908,         /*    cbnz  r0, 2f     */
        NOP, NOP,       /*                     */
        0x2D64,         /* 2: cmp   r5, #100   */
        0xD100,         /*    bne   3f         */
        NOP,            /*                     */
        0xE8DF, 0xF000, /* 3: tbb   [pc, r0]   */
        0x0101,         /*    both to the next */
        0xF20F, 0x031F, /*    adr   r3, 8f + 1 */
        0x4798,         /*    blx   r3         */
        0xE002,         /*    b     6f         */
        NOP, NOP, NOP,  /*                     */
        0xF3BF, 0x8F6F, /* 6: isb              */
        0x3D01,         /*    subs  r5, #1     */
        0xD1E7,         /*    bne   1b         */
        BKPT,           /*                     */
        NOP, NOP,       /*                     */
        0x3201,         /* 7: adds  r2, #1     */
        0x4770,         /*    bx    lr         */
        NOP,            /*                     */
        0xB510,         /* 8: push  {r4, lr}   */
        0x3201,         /*    adds  r2, #1     */
        0xBD10,         /*    pop   {r4, pc}   */
    };
    static uint8_t s_right[sizeof(g_etm.b)];

    for (uint32_t i = 0u; i < WORDS(k_options); i++) {
        uint16_t wrong[WORDS(hw)];

        both(hw, WORDS(hw), k_options[i], 60u);
        CHECK_EQ(g_cpu.r[2], 400u);
        const uint32_t n = g_etm.n;

        memcpy(s_right, g_etm.b, n);
        memcpy(wrong, hw, sizeof(wrong));
        wrong[TBB + 1] = 0x0A00u;
        wrong[BLX] = 0x4799u;
        wrong[ISB] = 0xF3B7u;
        wrong[ISB + 1] = 0x806Fu;
        wrong[BX] = 0x4773u;
        both(wrong, WORDS(wrong), k_options[i], 60u);
        CHECK_EQ(g_cpu.r[2], 400u);
        CHECK_EQ(g_etm.n, n);
        CHECK(memcmp(g_etm.b, s_right, n) == 0);
    }
}

/*
 * What a store raises is taken right behind it, and the trace says where: PendSV, with
 * nothing, a DSB or an ISB behind the store, forty times each.
 */
static void test_raised(void)
{
    static const uint16_t k_behind[][3] = {
        {NOP, NOP, NOP}, {0xF3BF, 0x8F4F, NOP}, {0xF3BF, 0x8F6F, NOP},
    };

    for (uint32_t k = 0u; k < WORDS(k_behind); k++) {
        for (uint32_t i = 0u; i < WORDS(k_options); i++) {
            const uint16_t hw[] = {
                0xF04F, 0x20E0, /*    mov.w r0, #0xE000E000 */
                0xF04F, 0x5480, /*    mov.w r4, #0x10000000 */
                0x2528,         /*    movs  r5, #40         */
                0xF8C0, 0x4D04, /* 1: str.w r4, [r0, #0xD04] */
                k_behind[k][0], k_behind[k][1], k_behind[k][2],
                0x3201,         /*    adds  r2, #1          */
                0x3D01,         /*    subs  r5, #1          */
                0xD1F7,         /*    bne   1b              */
                BKPT,
            };

            both(hw, WORDS(hw), k_options[i], 0u);
            CHECK_EQ(g_cpu.r[6], 40u);
            CHECK_EQ(g_cpu.r[2], 40u);
        }
    }
}

/*
 * What an instruction is to TRCCONFIGR.COND, as test_armv7m_tu.c's test_etm_kinds asks
 * of the M7's: these are what ARMv8-M adds, and the M55. In an IT block, and not made.
 */
enum { LOAD = 1, STORE = 2, OTHER = 4, BRANCH = 8 };

static const struct {
    uint16_t is;
    uint16_t any; /* the bits that may be so or so */
    uint16_t is1;
    uint16_t any1;
    uint8_t kind;
    bool m55;
} k_kinds[] = {
    {0x4700, 0x006B, 0, 0, BRANCH, false},           /* bx, blx, and its last bits */
    {0x4780, 0x006B, 0, 0, BRANCH, false},
    {0xE8D0, 0x0007, 0x0000, 0xFF17, BRANCH, false}, /* tbb, tbh, the same         */
    {0xF3B0, 0x000F, 0x8060, 0x0F0F, BRANCH, false}, /* isb                        */
    {0xF3B0, 0x000F, 0x8040, 0x0F1F, OTHER, false},  /* dsb, dmb                   */
    {0xE840, 0x0007, 0xF200, 0x0DC0, OTHER, false},  /* tt, ttt, tta, ttat         */
    {0xE840, 0x0007, 0x1200, 0x65FF, STORE, false},  /* strex beside them          */
    {0xE8D0, 0x0007, 0x1F8F, 0x6050, LOAD, false},   /* ldab, ldah, ldaexb, ldaexh */
    {0xE8D0, 0x0007, 0x1FAF, 0x6040, LOAD, false},   /* lda, ldaex                 */
    {0xE8C0, 0x0007, 0x1F8F, 0x6010, STORE, false},  /* stlb, stlh                 */
    {0xE8C0, 0x0007, 0x1FAF, 0x6000, STORE, false},  /* stl                        */
    {0xE8C0, 0x0007, 0x1FC8, 0x6013, STORE, false},  /* stlexb, stlexh             */
    {0xE8C0, 0x0007, 0x1FE8, 0x6003, STORE, false},  /* stlex                      */
    {0xE89F, 0x0000, 0x0001, 0x1FFE, OTHER, true},   /* clrm                       */
    {0xF00F, 0x0000, 0xE001, 0x0000, OTHER, true},   /* lctp                       */
};

/* What there is of a trace of conditions behind its beginning: a token, 0x100 and it, or
 * a branch not taken, or nothing. */
static uint32_t outcome(void)
{
    uint32_t i = 12u;

    while (i < g_etm.n && g_etm.b[i] != 0x83u) {
        i++;
    }
    for (i += 6u; i < g_etm.n; i++) {
        const uint8_t v = g_etm.b[i];

        if ((v & 0xF0u) == 0x40u && v != 0x43u) {
            return 0x100u | v;
        }
        if (v == 0xF6u) {
            return BRANCH;
        }
        if ((v & 0xF0u) == 0u) { /* an exception, or the end */
            break;
        }
    }
    return 0u;
}

static void test_kinds(void)
{
    uint32_t seed = 7u;

    for (uint32_t i = 0u; i < WORDS(k_kinds); i++) {
        const bool wide = (k_kinds[i].is & 0xF800u) >= 0xE800u;
        uint32_t asked = 0u;

        for (uint32_t n = 0u; n < 72u && (g_m55 || !k_kinds[i].m55); n++) {
            const uint32_t cond = n % 3u == 2u ? 7u : n % 3u + 1u; /* 1, 2 and 7 */
            uint16_t hw[4] = {0xBF18, 0, 0, BKPT};                 /* it ne      */
            uint32_t entered;
            uint32_t fell;

            if (n % 3u == 0u) { /* none of the bits, all of them, and any */
                seed = seed * 1103515245u + 12345u;
            }
            const uint32_t any = n < 3u ? 0u : n < 6u ? ~0u : (seed >> 8) ^ (seed << 13);

            hw[1] = (uint16_t)(k_kinds[i].is | (k_kinds[i].any & any));
            hw[2] = wide ? (uint16_t)(k_kinds[i].is1 | (k_kinds[i].any1 & (any >> 11)))
                         : BKPT;
            fresh(hw, WORDS(hw), cond << 8);
            g_cpu.xpsr |= ARMV7M_Z;
            go(false, &entered, &fell);
            if (g_cpu.r[ARMV7M_PC] != CODE + (wide ? 6u : 4u)) {
                continue; /* it is refused */
            }
            asked++;
            const uint32_t want = k_kinds[i].kind == BRANCH        ? BRANCH
                                  : (k_kinds[i].kind & cond) != 0u ? 0x148u
                                                                   : 0u;

            if (outcome() != want) {
                printf("  %04X %04X, COND %u\n", hw[1], hw[2], cond);
            }
            CHECK_EQ(outcome(), want);
        }
        CHECK(asked >= 36u || (k_kinds[i].m55 && !g_m55));
    }
}

#if EMU_GUEST_ARCH_ARMV81M_TZ
/* CSEL and its kin have a condition of their own, in no IT block: the trace of all
 * conditions says whether it held, and that of the loads and stores nothing. */
static void test_selects(void)
{
    for (uint32_t n = 0u; n < 16u * 4u * 3u; n++) {
        const uint32_t cond = n & 15u;
        const uint32_t traced = n % 3u == 2u ? 7u : n % 3u + 1u;
        const uint32_t nzcv = (n * 7u + n / 16u) & 15u;
        const uint16_t hw[] = {(uint16_t)(0xEA50u | (n % 13u)),
                               (uint16_t)(0x8000u | (n >> 4 & 3u) << 12 | 0x0200u |
                                          cond << 4 | (n % 11u)),
                               BKPT};
        const bool z = (nzcv & 4u) != 0u;
        const bool c = (nzcv & 2u) != 0u;
        const bool less = ((nzcv & 8u) != 0u) != ((nzcv & 1u) != 0u);
        const bool even[8] = {z, c, (nzcv & 8u) != 0u, (nzcv & 1u) != 0u,
                              c && !z, !less, !z && !less, true};
        const bool holds = cond >= 14u || even[cond >> 1] != ((cond & 1u) != 0u);
        uint32_t entered;
        uint32_t fell;

        fresh(hw, WORDS(hw), traced << 8);
        g_cpu.xpsr |= nzcv << 28;
        go(false, &entered, &fell);
        CHECK_EQ(g_cpu.r[ARMV7M_PC], CODE + 4u);
        CHECK_EQ(outcome(), traced != 7u ? 0u : holds ? 0x149u : 0x148u);
    }
}

/* The atoms of a trace of no option, oldest first, as letters. */
static void letters(char *to, uint32_t room)
{
    uint32_t n = 0u;
    uint32_t i = 12u; /* a synchronization, and then the first address */

    while (i < g_etm.n && g_etm.b[i] != 0x83u) {
        i++;
    }
    for (i += 6u; i < g_etm.n && n + 24u < room; i++) {
        const uint32_t h = g_etm.b[i];
        static const char *const k_four[] = {"NEEE", "NNNN", "NENE", "ENEN"};

        if ((h & 0xFEu) == 0xF6u) {
            to[n++] = (h & 1u) != 0u ? 'E' : 'N';
        } else if ((h & 0xFCu) == 0xD8u || (h & 0xF8u) == 0xF8u) {
            for (uint32_t b = 0u; b < ((h & 0xF8u) == 0xF8u ? 3u : 2u); b++) {
                to[n++] = (h >> b & 1u) != 0u ? 'E' : 'N';
            }
        } else if ((h & 0xFCu) == 0xDCu) {
            memcpy(&to[n], k_four[h & 3u], 4u);
            n += 4u;
        } else if (h == 0xF5u || (h >= 0xD5u && h <= 0xD7u)) {
            memcpy(&to[n], h == 0xF5u   ? "NEEEE"
                           : h == 0xD5u ? "NNNNN"
                           : h == 0xD6u ? "NENEN"
                                        : "ENENE", 5u);
            n += 5u;
        } else if ((h & 0xC0u) == 0xC0u && (h & 0x1Fu) <= 0x14u) {
            for (uint32_t b = 0u; b < (h & 0x1Fu) + 3u; b++) {
                to[n++] = 'E';
            }
            to[n++] = (h & 0x20u) != 0u ? 'N' : 'E';
        } else {
            break;
        }
    }
    to[n] = '\0';
}

/*
 * The low-overhead loops. A loop's end is a branch, taken while there are turns left,
 * and its start one that is taken where there are none; DLS and LCTP are no branches.
 */
static void test_loops(void)
{
    static const struct {
        uint16_t hw[12];
        uint32_t turns; /* r1's, which a turn adds one to */
        const char *atoms;
    } k_loops[] = {
        /* movs r0, #6; dls lr, r0; 1: adds r1, #1; le lr, 1b; bkpt */
        {{0x2006, 0xF040, 0xE001, 0x3101, 0xF00F, 0xC803, BKPT}, 6u, "EEEEEN"},
        /* movs r0, #0; wls lr, r0, 2f; 1: adds r1, #1; le lr, 1b; 2: bkpt */
        {{0x2000, 0xF040, 0xC803, 0x3101, 0xF00F, 0xC803, BKPT}, 0u, "E"},
        {{0x2303, 0xF043, 0xC803, 0x3101, 0xF00F, 0xC803, BKPT}, 3u, "NEEN"},
        /* the same of nine bytes, four a turn: wlstp.32, letp */
        {{0x2009, 0xF020, 0xC803, 0x3101, 0xF01F, 0xC803, BKPT}, 3u, "NEEN"},
        /* dlstp.8 of forty, sixteen a turn, letp */
        {{0x2028, 0xF000, 0xE001, 0x3101, 0xF01F, 0xC803, BKPT}, 3u, "EEN"},
        {{0x2511, 0xF005, 0xE001, 0x3101, 0xF01F, 0xC803, BKPT}, 2u, "EN"},
        {{0x2010, 0xF000, 0xE001, 0x3101, 0xF01F, 0xC803, BKPT}, 1u, "N"},
        /* for ever, and out of it: 1: adds r1, #1; cmp r1, #4; it eq; bkpteq */
        {{0x2100, 0x3101, 0x2904, 0xD001, 0xF02F, 0xC805, BKPT}, 4u, "NENENEE"},
    };
    char got[4096];

    for (uint32_t k = 0u; k < WORDS(k_loops); k++) {
        for (uint32_t i = 0u; i < WORDS(k_options); i++) {
            both(k_loops[k].hw, WORDS(k_loops[k].hw), k_options[i], 0u);
            CHECK_EQ(g_cpu.r[1], k_loops[k].turns);
            if (k_options[i] == 0u) {
                letters(got, sizeof(got));
                CHECK(strcmp(got, k_loops[k].atoms) == 0);
                if (strcmp(got, k_loops[k].atoms) != 0) {
                    fprintf(stderr, "  loop %u: %s for %s\n", (unsigned)k, got,
                            k_loops[k].atoms);
                }
            }
        }
    }

    /* One in another, three hundred turns in all, in translated code. */
    static const uint16_t k_nest[] = {
        0x2532,         /*    movs  r5, #50       */
        0x2006,         /* 1: movs  r0, #6        */
        0xF040, 0xE001, /*    dls   lr, r0        */
        0x3101,         /* 2: adds  r1, #1        */
        0xF00F, 0xC803, /*    le    lr, 2b        */
        0x2014,         /*    movs  r0, #20       */
        0xF000, 0xC803, /*    wlstp.8 lr, r0, 4f  */
        0x3201,         /* 3: adds  r2, #1        */
        0xF01F, 0xC803, /*    letp  lr, 3b        */
        0x3D01,         /* 4: subs  r5, #1        */
        0xD1F1,         /*    bne   1b            */
        BKPT,
    };

    for (uint32_t i = 0u; i < WORDS(k_options); i++) {
        both(k_nest, WORDS(k_nest), k_options[i], 20u);
        CHECK_EQ(g_cpu.r[1], 300u);
        CHECK_EQ(g_cpu.r[2], 100u);
    }
}
#endif

void test_armv8m_etm(void)
{
#if EMU_GUEST_ARCH_ARMV8M_TZ
    g_m55 = false;
    test_branches();
    test_kinds();
    test_raised();
#endif
#if EMU_GUEST_ARCH_ARMV81M_TZ
    g_m55 = true;
    test_branches();
    test_kinds();
    test_selects();
    test_raised();
    test_loops();
#endif
    armv7m_tu_set_swo(&g_cpu, false, NULL, NULL);
}
#else
void test_armv8m_etm(void)
{
}
#endif
