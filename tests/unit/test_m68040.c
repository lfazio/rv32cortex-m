/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_m68040.c - the MC68040 where it is not a 68030: its memory management
 * unit, the frame of an access that is refused, MOVE16, and what it traces.
 *
 * What an instruction computes is tests/m68k-check/later.py's to ask, with
 * faults at any of its accesses. The words here are the assembler's, held to
 * it by tests/m68k-check/words.py, and the expected values the MC68040 User's
 * Manual's, sections 3 and 8.
 */

#include "m68k_bench.h"

#include "m68k/m68k_decode.h"

/* A table of 64 pages of 4 KB, which is every one there is, for the user and
 * the supervisor alike; each page on itself but for the few that are named. */
#define ROOT TREE
#define POINTERS (TREE + 0x200u)
#define PAGES (TREE + 0x400u)
#define PAGE(n) (PAGES + 4u * (n))
#define ABSENT 0x9000u
#define GUARDED 0xB000u
#define NOBODY 0xC000u /* there, and no memory at it */
#define SUPER 0xD000u
#define ROM 0xE000u /* the bus refuses a write of it */
#define ROM_AT 0x40000u

static uint8_t g_rom[0x1000];

static void tables(m68k_cpu_t *c)
{
    for (uint32_t i = 0u; i < 128u; i++) {
        put(ROOT + 4u * i, 4u, POINTERS | 2u);
        put(POINTERS + 4u * i, 4u, PAGES | 2u);
    }
    for (uint32_t i = 0u; i < 64u; i++) {
        put(PAGE(i), 4u, (i << 12) | 1u);
    }
    put(PAGE(9u), 4u, 0u);
    put(PAGE(11u), 4u, GUARDED | 5u);
    put(PAGE(12u), 4u, HOLE | 1u);
    put(PAGE(13u), 4u, SUPER | 0x81u);
    put(PAGE(14u), 4u, ROM_AT | 1u);
    CHECK(emu_bus_add_rom(&g_bus, "rom", ROM_AT, g_rom, sizeof(g_rom)));
    CHECK(m68040_mmu_set(c, 0x806u, ROOT));
    CHECK(m68040_mmu_set(c, 0x807u, ROOT));
    CHECK(m68040_mmu_set(c, 3u, 0x8000u));
}

/* ------------------------------------------------------------------ */
/* The registers                                                       */
/* ------------------------------------------------------------------ */

static void test_registers(void)
{
    static const struct {
        insn_t to;
        insn_t from;
        uint32_t ones; /* what is left of them */
    } k[] = {
        {{"movec %d0,%tc", 2u, {0x4E7Bu, 0x0003u}},
         {"movec %tc,%a1", 2u, {0x4E7Au, 0x9003u}},
         0x0000C000u},
        {{"movec %d0,%itt0", 2u, {0x4E7Bu, 0x0004u}},
         {"movec %itt0,%a1", 2u, {0x4E7Au, 0x9004u}},
         0xFFFFE364u},
        {{"movec %d0,%itt1", 2u, {0x4E7Bu, 0x0005u}},
         {"movec %itt1,%a1", 2u, {0x4E7Au, 0x9005u}},
         0xFFFFE364u},
        {{"movec %d0,%dtt0", 2u, {0x4E7Bu, 0x0006u}},
         {"movec %dtt0,%a1", 2u, {0x4E7Au, 0x9006u}},
         0xFFFFE364u},
        {{"movec %d0,%dtt1", 2u, {0x4E7Bu, 0x0007u}},
         {"movec %dtt1,%a1", 2u, {0x4E7Au, 0x9007u}},
         0xFFFFE364u},
        {{"movec %d0,%mmusr", 2u, {0x4E7Bu, 0x0805u}},
         {"movec %mmusr,%a1", 2u, {0x4E7Au, 0x9805u}},
         0xFFFFFFF7u},
        {{"movec %d0,%urp", 2u, {0x4E7Bu, 0x0806u}},
         {"movec %urp,%a1", 2u, {0x4E7Au, 0x9806u}},
         0xFFFFFE00u},
        {{"movec %d0,%srp", 2u, {0x4E7Bu, 0x0807u}},
         {"movec %srp,%a1", 2u, {0x4E7Au, 0x9807u}},
         0xFFFFFE00u},
        {{"movec %d0,%cacr", 2u, {0x4E7Bu, 0x0002u}},
         {"movec %cacr,%a1", 2u, {0x4E7Au, 0x9002u}},
         0x80008000u},
        {{"movec %d0,%sfc", 2u, {0x4E7Bu, 0x0000u}},
         {"movec %sfc,%a1", 2u, {0x4E7Au, 0x9000u}},
         7u},
        {{"movec %d0,%dfc", 2u, {0x4E7Bu, 0x0001u}},
         {"movec %dfc,%a1", 2u, {0x4E7Au, 0x9001u}},
         7u},
    };
    static const uint16_t none[] = {0x0802u, 0x0008u, 0x0009u, 0x0808u, 0x0FFFu};

    /* each keeps its own: all are written, and then all are read */
    {
        m68k_cpu_t *const c = fresh(M68K_MODEL_68040);

        m68040_mmu_set(c, 4u, 0u);
        for (unsigned n = 1u; n < sizeof(k) / sizeof(k[0]); n++) {
            (void)code(CODE, &k[n].to);
            c->r[0] = 0x01010100u * (n + 1u);
            c->pc = CODE;
            CHECK_EQ(go(1u), 1u);
            CHECK_EQ(c->pc, CODE + 4u);
        }
        for (unsigned n = 1u; n < sizeof(k) / sizeof(k[0]); n++) {
            (void)code(CODE, &k[n].from);
            c->pc = CODE;
            CHECK_EQ(go(1u), 1u);
            CHECK_EQ(c->r[9], 0x01010100u * (n + 1u) & k[n].ones);
        }
    }
    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        m68k_cpu_t *const c = fresh(M68K_MODEL_68040);

        tables(c); /* with TC's E the program goes on being where it is */
        (void)code(code(CODE, &k[n].to), &k[n].from);
        c->r[0] = 0xFFFFFFFFu;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, CODE + 4u);
        c->ext.mapped = false;
        c->ext.mmu40.tc = (n == 0u) ? c->ext.mmu40.tc : 0u;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->r[9], k[n].ones);
    }
    for (unsigned n = 0u; n < sizeof(none) / sizeof(none[0]); n++) {
        for (uint32_t to = 0u; to < 2u; to++) {
            m68k_cpu_t *const c = fresh(M68K_MODEL_68040);

            put(CODE, 2u, 0x4E7Au + to);
            put(CODE + 2u, 2u, none[n]);
            CHECK_EQ(go(1u), 1u);
            CHECK_EQ(c->pc, HANDLER(4u));
            CHECK_EQ(get(ISP - 6u, 4u), CODE);
        }
    }
    /* and the 68030 has none of them */
    for (unsigned n = 0u; n < 8u; n++) {
        m68k_cpu_t *const c = fresh(M68K_MODEL_68030);

        (void)code(CODE, &k[n].to);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(4u));
    }
}

/* A reset turns the unit off and leaves the rest as it was (3.7.3). */
static void test_reset(void)
{
    static const uint32_t at[] = {3u, 4u, 5u, 6u, 7u, 0x805u, 0x806u, 0x807u};
    static const uint32_t after[] = {0x4000u,     0x12342364u, 0x12342364u, 0x12342364u,
                                     0x12342364u, 0x1234A364u, 0x1234A200u, 0x1234A200u};
    m68k_cpu_t *const c = fresh(M68K_MODEL_68040);
    uint32_t v = 0u;

    for (uint32_t i = 0u; i < 8u; i++) {
        CHECK(m68040_mmu_set(c, at[i], (i == 0u) ? 0xC000u : 0x1234A364u));
    }
    c->ext.cacr = 0x80008000u;
    c->ext.posted_n = 1u;
    m68k_cpu_reset(c, CODE);
    for (uint32_t i = 0u; i < 8u; i++) {
        CHECK(m68040_mmu_get(c, at[i], &v));
        CHECK_EQ(v, after[i]);
    }
    CHECK_EQ(c->ext.cacr, 0u);
    CHECK_EQ(c->ext.vbr, 0u);
    CHECK_EQ(c->ext.posted_n, 0u);
    CHECK_EQ(m68k_get_sr(c), 0x2700u);
    CHECK(!c->ext.mapped);
    CHECK(m68040_translate(c, 0x12345678u, 5u, true, &v));
    CHECK_EQ(v, 0x12345678u);
}

/* ------------------------------------------------------------------ */
/* The tables                                                          */
/* ------------------------------------------------------------------ */

/*
 * The search as 3.2.1 to 3.2.5 tell it, for the core's to be held to: which
 * descriptors there are for an address, and then what each has to say.
 */
typedef struct {
    uint32_t status; /* MMUSR after PTEST */
    uint32_t phys;
    bool ok; /* for this space, and to write if that is asked */
} found_t;

static bool there(uint32_t at)
{
    return at <= RAM_SIZE - 4u;
}

static found_t reference(uint32_t root, uint32_t page, uint32_t addr, bool super, bool write)
{
    const uint32_t name = addr / page; /* the page's number, */
    const uint32_t per_table = 0x40000u / page;
    const uint32_t steps[3] = {name / per_table / 128u, name / per_table % 128u,
                               name % per_table}; /* in three parts */
    const uint32_t aligned[3] = {512u, 4u * per_table, 1u};
    uint32_t at = root + 4u * steps[0];
    uint32_t d;
    bool guarded = false;
    found_t f = {0u, 0u, false};

    for (uint32_t level = 0u; level < 2u; level++) {
        if (!there(at)) {
            f.status = 0x800u;
            return f;
        }
        d = get(at, 4u);
        if (d % 4u < 2u) {
            return f; /* UDT says invalid */
        }
        guarded = guarded || (d & 4u) != 0u;
        put(at, 4u, d | 8u);
        at = d / aligned[level] * aligned[level] + 4u * steps[level + 1u];
    }
    for (uint32_t hop = 0u;; hop++) {
        if (!there(at)) {
            f.status = 0x800u;
            return f;
        }
        d = get(at, 4u);
        if (d % 4u != 2u) {
            break;
        }
        if (hop == 1u) {
            return f; /* an indirect one to an indirect one */
        }
        at = d - 2u;
    }
    if (d % 4u == 0u) {
        return f;
    }
    guarded = guarded || (d & 4u) != 0u;
    d |= 8u;
    if (write && !guarded && (super || (d & 0x80u) == 0u)) {
        d |= 0x10u;
    }
    put(at, 4u, d);
    f.phys = d / page * page + addr % page;
    f.status = d / page * page + (d & 0x7F0u) + (guarded ? 4u : 0u) + 1u;
    f.ok = (super || (d & 0x80u) == 0u) && !(write && guarded);
    return f;
}

/* A descriptor of a table or of a page, for whichever it is taken. */
static uint32_t descriptor(void)
{
    const uint32_t k = draw(32u);
    const uint32_t type = (k == 0u) ? 0u : (k < 6u) ? 1u : (k < 10u) ? 2u : 3u;
    const uint32_t where = (draw(40u) == 0u) ? HOLE + 16u * draw(0x1000000u)
                                             : TREE + 4u * draw((RAM_SIZE - TREE) / 4u);

    return (where & ~0x1Fu) | ((draw(6u) == 0u) ? 4u : 0u) | (draw(4u) << 3) | type;
}

static void test_searches(void)
{
    static const insn_t k_ptest[2] = {{"ptestr (%a0)", 1u, {0xF568u}},
                                      {"ptestw (%a0)", 1u, {0xF548u}}};
    static uint8_t was[RAM_SIZE - TREE];
    static uint8_t after[RAM_SIZE - TREE];
    uint32_t good = 0u;
    uint32_t seen = 0u;
    uint32_t none = 0u;
    uint32_t still = 0u;
    m68k_cpu_t *c = NULL;

    for (uint32_t n = 0u; n < 60000u; n++) {
        const bool super = draw(2u) != 0u;
        const bool write = draw(2u) != 0u;
        /* a program's space is data's, and either the root's of its user */
        const uint32_t fc = (super ? 5u : 1u) + draw(2u);
        const uint32_t addr = draw(0x8000000u) * 32u + draw(32u);
        uint32_t root;
        uint32_t page;
        uint32_t phys = 0u;
        uint32_t before;
        found_t want;

        if (n % 64u == 0u) {
            c = fresh(M68K_MODEL_68040);
            for (uint32_t at = TREE; at < RAM_SIZE; at += 4u) {
                put(at, 4u, descriptor());
            }
            CHECK(m68040_mmu_set(c, 0x806u, TREE + 0x200u * draw(64u)));
            CHECK(m68040_mmu_set(c, 0x807u, TREE + 0x200u * draw(64u)));
            CHECK(m68040_mmu_set(c, 3u, (draw(2u) != 0u) ? 0xC000u : 0x8000u));
        }
        root = super ? c->ext.mmu40.srp : c->ext.mmu40.urp;
        page = ((c->ext.mmu40.tc & 0x4000u) != 0u) ? 8192u : 4096u;

        /* PTEST as an instruction, whose code is not in these tables */
        memcpy(was, &g_ram[TREE], sizeof(was));
        want = reference(root, page, addr, super, write);
        memcpy(after, &g_ram[TREE], sizeof(after));
        memcpy(&g_ram[TREE], was, sizeof(was));
        m68030_mmu_flush(&c->ext.mmu);
        if (!write) {
            /* asked without one, it is where a search would find it that has
             * nothing to write, and nowhere else */
            const bool same = memcmp(was, after, sizeof(was)) == 0;
            const uint32_t at = want.phys & ~(page - 1u);

            CHECK_EQ(m68040_still(c, addr & ~(page - 1u), super, at), want.ok && same);
            CHECK(memcmp(was, &g_ram[TREE], sizeof(was)) == 0);
            CHECK(!m68040_still(c, addr & ~(page - 1u), super, at ^ page));
            still += (want.ok && same) ? 1u : 0u;
        }
        c->ext.dfc = (uint8_t)fc;
        c->ext.mapped = false;
        m68020_directly(&c->ext);
        {
            const uint32_t reg = n & 7u; /* any of them, and no other's address */
            insn_t ask = k_ptest[write ? 1 : 0];

            ask.w[0] = (uint16_t)(ask.w[0] | reg);
            (void)code(CODE, &ask);
            for (uint32_t i = 0u; i < 8u; i++) {
                c->r[8u + i] = addr ^ ((i == reg) ? 0u : 0x00FF0000u << i % 3u);
            }
        }
        c->pc = CODE;
        c->r[0] = 0u;
        CHECK_EQ(go(1u), 1u);
        c->ext.mapped = true;
        m68020_directly(&c->ext);
        CHECK_EQ(c->pc, CODE + 2u);
        CHECK_EQ(c->ext.mmu40.mmusr, want.status);
        CHECK(memcmp(after, &g_ram[TREE], sizeof(after)) == 0); /* its history */

        /* the access finds what PTEST left in the cache */
        before = (uint32_t)c->ext.mmu.searches;
        CHECK_EQ(m68040_translate(c, addr, fc, write, &phys), want.ok);
        CHECK_EQ((uint32_t)c->ext.mmu.searches, before);
        if (want.ok) {
            CHECK_EQ(phys, want.phys);
            CHECK(m68040_translate(c, addr ^ 0xF1u, fc, write, &phys));
            CHECK_EQ(phys, want.phys ^ 0xF1u);
            good++;
        }
        /* and a write after a read has the page marked before it is done,
         * unless nothing is to be written */
        if (!write) {
            const uint32_t is = c->ext.mmu.offset;

            memcpy(&g_ram[TREE], after, sizeof(after));
            want = reference(root, page, addr, super, true);
            memcpy(was, &g_ram[TREE], sizeof(was));
            memcpy(&g_ram[TREE], after, sizeof(after));
            CHECK_EQ(is, page - 1u);
            CHECK_EQ(m68040_translate(c, addr, fc, true, &phys), want.ok);
            CHECK(memcmp(was, &g_ram[TREE], sizeof(was)) == 0);
        }
        seen |= want.status;
        none += (want.status == 0u) ? 1u : 0u;
    }
    /* each of the outcomes has been met, and a good many found their page */
    CHECK_EQ(seen & 0xFF5u, 0xFF5u);
    CHECK(good > 6000u);
    CHECK(none > 600u);
    CHECK(still > 300u);
}

/*
 * Whether a page is where it was, asked of the tables and nothing else: one
 * chain that is right, and each of its descriptors wrong in turn, for a reader
 * that would go on from there to the same page.
 */
static void test_still(void)
{
    static uint8_t high[0x100u]; /* the pages', at the very end of a memory */
    const uint32_t base = 0x80000u;
    const uint32_t page = 0x12340000u | 0x3F000u;
    const uint32_t at[4] = {TREE + 4u * (page >> 25), TREE + 0x200u + 4u * ((page >> 18) & 0x7Fu),
                            base + 0xFCu, TREE + 0x400u};
    const uint32_t good[4] = {(TREE + 0x200u) | 0xAu, base | 0xAu, (TREE + 0x400u) | 2u,
                              0x5009u};
    m68k_cpu_t *const c = fresh(M68K_MODEL_68040);
    uint32_t left = 0u;

    CHECK(emu_bus_add_ram(&g_bus, "high", base, high, sizeof(high)));
    CHECK(m68040_mmu_set(c, 0x806u, TREE));
    CHECK(m68040_mmu_set(c, 0x807u, TREE + 0x1000u));
    CHECK(m68040_mmu_set(c, 3u, 0x8000u));
    for (uint32_t bad = 0u; bad < 4u; bad++) {
        const uint32_t bits[3] = {good[bad] & ~3u,                       /* no table */
                                  (good[bad] & ~3u) | (bad < 2u ? 1u : 2u), /* nor is this */
                                  good[bad] & ~8u};                      /* not used yet */

        for (uint32_t how = 0u; how < 4u; how++) {
            for (uint32_t i = 0u; i < 4u; i++) {
                const uint32_t d = (i == bad && how != 0u) ? bits[how - 1u] : good[i];

                if (at[i] >= base) {
                    for (uint32_t b = 0u; b < 4u; b++) {
                        high[at[i] - base + b] = (uint8_t)(d >> (24u - 8u * b));
                    }
                } else {
                    put(at[i], 4u, d);
                }
            }
            /* one that sends on has no such bit, and is right without */
            CHECK_EQ(m68040_still(c, page, false, 0x5000u),
                     how == 0u || (bad == 2u && how >= 2u));
            CHECK(!m68040_still(c, page, true, 0x5000u));
            left++;
        }
    }
    CHECK_EQ(left, 16u);
    CHECK(m68040_still(c, page, false, 0x5000u) == false); /* the last of them */
    put(at[3], 4u, good[3]);
    CHECK(m68040_still(c, page, false, 0x5000u));
    put(at[3], 4u, good[3] | 0x80u); /* the supervisor's alone */
    CHECK(!m68040_still(c, page, false, 0x5000u));
    CHECK(m68040_mmu_set(c, 0x807u, TREE));
    CHECK(m68040_still(c, page, true, 0x5000u));
    put(at[0], 4u, HOLE | 0xAu); /* tables where nothing is */
    CHECK(!m68040_still(c, page, true, 0x5000u));
    put(at[0], 4u, DEV | 0xAu); /* and where a device would be asked */
    g_reads = 0u;
    CHECK(!m68040_still(c, 0x12000000u, true, 0x5000u));
    CHECK_EQ(g_reads, 0u);

    /* where an address is let through it is its own, for whom it is */
    CHECK(m68040_mmu_set(c, 4u, 0x1200A000u)); /* ITT0: the supervisor's */
    CHECK(m68040_still(c, page, true, page));
    CHECK(!m68040_still(c, page, true, 0x5000u));
    CHECK(!m68040_still(c, page, false, page));
    CHECK(m68040_mmu_set(c, 4u, 0x12008000u)); /* the user's */
    CHECK(m68040_still(c, page, false, page));
    CHECK(!m68040_still(c, page, true, page));
    CHECK(m68040_mmu_set(c, 4u, 0u));
    CHECK(m68040_mmu_set(c, 6u, 0x1200C000u)); /* DTT0, for data */
    CHECK(!m68040_still(c, page, true, page));
    CHECK(m68040_mmu_set(c, 6u, 0u));
    CHECK(m68040_mmu_set(c, 3u, 0u)); /* and with no translation at all */
    CHECK(m68040_still(c, page, false, page));
    CHECK(!m68040_still(c, page, false, 0x5000u));
}

/* A descriptor that the bus will not have marked is a search that failed. */
static void test_search_in_rom(void)
{
    static const uint32_t unused[3] = {POINTERS | 2u, PAGES | 2u, 0x5001u};

    for (uint32_t level = 0u; level < 3u; level++) {
        for (uint32_t used = 0u; used < 3u; used++) {
            m68k_cpu_t *const c = fresh(M68K_MODEL_68040);
            const uint32_t d = unused[level] | ((used != 0u) ? 8u : 0u) |
                               ((level == 2u && used == 2u) ? 0x10u : 0u);
            const bool write = used != 0u; /* which wants M as well */
            const bool ok = used == 2u || (used == 1u && level != 2u);

            tables(c);
            for (uint32_t i = 0u; i < sizeof(g_rom); i += 4u) {
                g_rom[i] = (uint8_t)(d >> 24);
                g_rom[i + 1u] = (uint8_t)(d >> 16);
                g_rom[i + 2u] = (uint8_t)(d >> 8);
                g_rom[i + 3u] = (uint8_t)d;
            }
            if (level == 0u) {
                CHECK(m68040_mmu_set(c, 0x806u, ROM_AT));
            } else {
                put((level == 1u) ? ROOT : POINTERS, 4u, ROM_AT | 2u);
            }
            c->ext.dfc = 1u;
            m68040_ptest(c, 0x5000u, write);
            CHECK_EQ(c->ext.mmu40.mmusr, ok ? 0x5001u | (write ? 0x10u : 0u) : 0x800u);
        }
    }
    memset(g_rom, 0, sizeof(g_rom));
}

/* What the two pairs of registers let through (3.1.3), the tables having
 * nothing at the address. */
static void test_transparent(void)
{
    static const struct {
        uint32_t tt;
        uint32_t addr;
        uint32_t fc;
        bool through;
        bool to_write;
    } k[] = {
        {0x00008000u, 0x00009000u, 1u, true, true},
        {0x00000000u, 0x00009000u, 1u, false, false}, /* E */
        {0x00008000u, 0x01009000u, 1u, false, false},
        {0x00018000u, 0x01009000u, 1u, true, true}, /* a bit that is not looked at */
        {0x00018000u, 0x03009000u, 1u, false, false},
        {0x40018000u, 0x41009000u, 1u, true, true},
        {0x80408000u, 0xC0009000u, 1u, true, true},
        {0x80408000u, 0x40009000u, 1u, false, false},
        {0x00FF8000u, 0xFF009000u, 1u, true, true},
        {0x00008000u, 0x00009000u, 5u, false, false}, /* a user's alone */
        {0x0000A000u, 0x00009000u, 1u, false, false}, /* a supervisor's */
        {0x0000A000u, 0x00009000u, 5u, true, true},
        {0x0000C000u, 0x00009000u, 1u, true, true}, /* either's */
        {0x0000C000u, 0x00009000u, 5u, true, true},
        {0x0000E000u, 0x00009000u, 1u, true, true},
        {0x0000E000u, 0x00009000u, 5u, true, true},
        {0x0000C004u, 0x00009000u, 5u, true, false}, /* W */
        {0x0000C360u, 0x00009000u, 5u, true, true},  /* what is of its caches */
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        for (uint32_t which = 0u; which < 4u; which++) {
            m68k_cpu_t *const c = fresh(M68K_MODEL_68040);
            const uint32_t own = (which < 2u) ? k[n].fc + 1u : k[n].fc;
            const uint32_t other = (which < 2u) ? k[n].fc : k[n].fc + 1u;
            uint32_t phys = 0u;

            tables(c);
            CHECK(m68040_mmu_set(c, 4u + which, k[n].tt));
            CHECK_EQ(m68040_translate(c, k[n].addr, own, false, &phys), k[n].through);
            CHECK_EQ(phys, k[n].addr);
            CHECK_EQ(m68040_translate(c, k[n].addr, own, true, &phys), k[n].to_write);
            CHECK(!m68040_translate(c, k[n].addr, other, false, &phys));
            for (uint32_t write = 0u; write < 2u; write++) {
                c->ext.dfc = (uint8_t)own;
                m68040_ptest(c, k[n].addr, write != 0u);
                CHECK_EQ(c->ext.mmu40.mmusr, k[n].through ? 3u : 0u);
            }
        }
    }
    {
        /* with the tables off a register can still refuse a write, and the
         * first of two that match is the one */
        for (uint32_t which = 0u; which < 2u; which++) {
            m68k_cpu_t *const c = fresh(M68K_MODEL_68040);
            uint32_t phys;

            CHECK(m68040_mmu_set(c, 6u + which, 0x0100C004u));
            CHECK(m68040_translate(c, 0x01000000u, 5u, false, &phys));
            CHECK(!m68040_translate(c, 0x01000000u, 5u, true, &phys));
            CHECK(m68040_translate(c, 0x02000000u, 5u, true, &phys));
            CHECK(m68040_mmu_set(c, 7u - which, 0x0100C000u));
            CHECK_EQ(m68040_translate(c, 0x01000000u, 5u, true, &phys), which == 1u);
            CHECK(m68040_mmu_set(c, 6u + which, 0x01004004u)); /* and off */
            CHECK(m68040_translate(c, 0x01000000u, 5u, true, &phys));
        }
    }
    {
        /* the spaces that are no program's and no data's are not translated,
         * and there is nothing to say of them */
        for (uint32_t fc = 0u; fc < 8u; fc++) {
            m68k_cpu_t *const c = fresh(M68K_MODEL_68040);
            const bool own = fc % 4u == 0u || fc % 4u == 3u;
            uint32_t phys;

            tables(c);
            CHECK_EQ(m68040_translate(c, ABSENT + 4u, fc, true, &phys), own);
            CHECK_EQ(phys, ABSENT + 4u);
            c->ext.dfc = (uint8_t)fc;
            m68040_ptest(c, 0x5000u, false);
            CHECK_EQ(c->ext.mmu40.mmusr, own ? 0u : 0x5001u);
        }
    }
}

/* The four flushes: what each leaves is what the tables no longer say. */
static void test_flushes(void)
{
    static const struct {
        insn_t i;
        bool all;
        bool global;
    } k[] = {
        {{"pflushn (%a0)", 1u, {0xF500u}}, false, false},
        {{"pflush (%a0)", 1u, {0xF508u}}, false, true},
        {{"pflushan", 1u, {0xF510u}}, true, false},
        {{"pflusha", 1u, {0xF518u}}, true, true},
        {{"nop", 1u, {0x4E71u}}, false, false},
        {{"movec %d0,%srp", 2u, {0x4E7Bu, 0x0807u}}, false, false},
        {{"movec %d0,%urp", 2u, {0x4E7Bu, 0x0806u}}, false, false},
    };
    static const uint32_t fcs[4] = {1u, 2u, 5u, 6u};

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        for (uint32_t dfc = 1u; dfc < 7u; dfc += (dfc == 2u) ? 3u : 1u) {
            m68k_cpu_t *const c = fresh(M68K_MODEL_68040);
            uint32_t phys;

            tables(c);
            put(PAGE(15u), 4u, 0xF401u); /* global */
            put(PAGE(16u), 4u, 0x10001u);
            put(PAGE(17u), 4u, 0x11401u);
            for (uint32_t i = 0u; i < 16u; i++) {
                CHECK(m68040_translate(c, 0xE000u + 0x1000u * (i / 4u), fcs[i % 4u], false,
                                       &phys));
            }
            for (uint32_t i = 14u; i < 18u; i++) {
                put(PAGE(i), 4u, 0x1000u | (get(PAGE(i), 4u) & 0x400u) | 1u);
            }
            insn_t i_at = k[n].i;
            const uint32_t reg = (n < 2u) ? dfc : 0u; /* and in any register */
            const uint32_t at = 0xFABCu + ((dfc & 1u) != 0u ? 0x1000u : 0u); /* one of two */

            i_at.w[0] = (uint16_t)(i_at.w[0] | reg);
            (void)code(CODE, &i_at);
            c->ext.dfc = (uint8_t)dfc;
            for (uint32_t i = 8u; i < 16u; i++) {
                c->r[i] = (i == 8u + reg) ? at : 0xE000u;
            }
            c->r[0] = ROOT;
            CHECK_EQ(go(1u), 1u);
            CHECK_EQ(c->pc, CODE + 2u * k[n].i.n);
            for (uint32_t i = 0u; i < 16u; i++) {
                const uint32_t page = 0xE000u + 0x1000u * (i / 4u);
                const uint32_t fc = fcs[i % 4u];
                const bool global = i / 4u == 1u || i / 4u == 3u;
                const bool gone =
                    n < 4u && (k[n].global || !global) &&
                    (k[n].all || (page == (at & ~0xFFFu) && (fc > 3u) == (dfc > 3u)));

                CHECK(m68040_translate(c, page + 8u, fc, false, &phys));
                CHECK_EQ(phys, gone ? 0x1008u : (i / 4u == 0u) ? ROM_AT + 8u : page + 8u);
            }
        }
    }
    {
        /* pages of another size are none of those */
        m68k_cpu_t *const c = fresh(M68K_MODEL_68040);
        uint32_t phys;

        tables(c);
        put(PAGE(14u), 4u, 0xE001u);
        CHECK(m68040_translate(c, 0xE008u, 5u, false, &phys));
        CHECK_EQ(phys, 0xE008u);
        put(PAGE(7u), 4u, 0x4001u); /* E000 in pages of 8 KB */
        CHECK(m68040_mmu_set(c, 3u, 0xC000u));
        CHECK(m68040_translate(c, 0xF008u, 5u, false, &phys));
        CHECK_EQ(phys, 0x5008u);
        CHECK(m68040_translate(c, 0xE008u, 5u, false, &phys));
        CHECK_EQ(phys, 0x4008u);
        CHECK(m68040_mmu_set(c, 3u, 0x8000u));
        CHECK(m68040_translate(c, 0xE008u, 5u, false, &phys));
        CHECK_EQ(phys, 0xE008u);
    }
}

/* The page the program is in is put elsewhere, and the instruction that says
 * so is the last from the old one. */
static void test_moving_code(void)
{
    static const insn_t k[] = {
        {"pflusha", 1u, {0xF518u}},
        {"pflushn (%a0)", 1u, {0xF500u}},
        {"movec %d1,%itt0", 2u, {0x4E7Bu, 0x1004u}},
        {"movec %d1,%itt1", 2u, {0x4E7Bu, 0x1005u}},
        {"movec %d2,%tc", 2u, {0x4E7Bu, 0x2003u}},
        {"ptestr (%a0)", 1u, {0xF568u}},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        m68k_cpu_t *const c = fresh(M68K_MODEL_68040);
        const bool tables_first = n == 0u || n == 1u || n == 5u;

        tables(c);
        put(PAGE(5u), 4u, 0x5001u);
        for (uint32_t p = 0u; p < 2u; p++) {
            const uint32_t at = 0x5000u + 0x1000u * p;

            put(at, 2u, 0x4E71u);
            put(at + 4u, 2u, 0x4E71u);
            (void)code(at + 2u, &k[n]);
            put(at + 6u, 2u, 0x7001u + p); /* moveq #1 or #2,d0 */
        }
        /* where the tables have 5000 at 6000 from the start, a register or
         * the unit put off shows the other */
        c->r[1] = 0x0000C000u;
        c->r[2] = 0u;
        c->r[8] = 0x5000u;
        c->ext.dfc = 6u;
        c->pc = 0x5000u;
        if (!tables_first) {
            put(PAGE(5u), 4u, 0x6001u);
        }
        CHECK_EQ(go(1u), 1u);
        if (tables_first) {
            put(PAGE(5u), 4u, 0x6001u);
        }
        CHECK_EQ(go((k[n].n == 1u) ? 3u : 2u), (k[n].n == 1u) ? 3u : 2u);
        CHECK_EQ(c->pc, 0x5008u);
        CHECK_EQ(c->r[0], tables_first ? 2u : 1u);
        if (c->r[0] != (tables_first ? 2u : 1u)) {
            printf("  after `%s`\n", k[n].what);
        }
    }
}

/* ------------------------------------------------------------------ */
/* The access error                                                    */
/* ------------------------------------------------------------------ */

/* The frame's long words, by their names in the manual. */
typedef struct {
    uint32_t pc, ea, ssw, wb3s, wb2s, wb1s, fa, wb3a, wb3d, wb2a, wb2d, wb1a, pd0, pd1, pd2, pd3;
    uint32_t flags; /* what the instruction set in the status register */
} frame_t;

/* All of it, below `top`, and nothing around it. */
static void check_frame(uint32_t top, uint32_t sr, const frame_t *f)
{
    const uint32_t sp = top - 60u;
    const uint32_t want[15] = {
        (sr << 16) | (f->pc >> 16),
        (f->pc << 16) | 0x7008u,
        f->ea,
        (f->ssw << 16) | f->wb3s,
        (f->wb2s << 16) | f->wb1s,
        f->fa,
        f->wb3a,
        f->wb3d,
        f->wb2a,
        f->wb2d,
        f->wb1a,
        f->pd0,
        f->pd1,
        f->pd2,
        f->pd3,
    };

    CHECK_EQ(g_cpu.pc, HANDLER(2u));
    CHECK_EQ(g_cpu.r[M68K_SP], sp);
    for (uint32_t i = 0u; i < 15u; i++) {
        CHECK_EQ(get(sp + 4u * i, 4u), want[i]);
        if (get(sp + 4u * i, 4u) != want[i]) {
            printf("  at +$%02X\n", (unsigned)(4u * i));
        }
    }
    CHECK_EQ(get(sp - 4u, 4u), 0xA5A5A5A5u);
    CHECK_EQ(get(top, 4u), 0xA5A5A5A5u);
}

static m68k_cpu_t *paged(void)
{
    m68k_cpu_t *const c = fresh(M68K_MODEL_68040);

    tables(c);
    memset(&g_ram[ISP - 0x200u], 0xA5, 0x300u);
    memset(&g_ram[MSP - 0x200u], 0xA5, 0x300u);
    c->r[0] = 0xAAAAAAAAu;
    c->r[1] = 0x12345678u;
    return c;
}

/* One instruction, its register a0 at `at`: what the frame has of it. */
static void test_frames(void)
{
    static const struct {
        insn_t i;
        uint32_t sr;
        uint32_t at;
        uint32_t after; /* a0 */
        frame_t f;
    } k[] = {
        /* read: it has not happened */
        {{"move.b (%a0),%d0", 1u, {0x1010u}},
         0x2000u,
         ABSENT + 2u,
         ABSENT + 2u,
         {.pc = CODE, .ssw = 0x0525u, .fa = ABSENT + 2u}},
        {{"move.w (%a0)+,%d0", 1u, {0x3018u}},
         0x2700u,
         ABSENT + 1u,
         ABSENT + 1u,
         {.pc = CODE, .ssw = 0x0545u, .fa = ABSENT + 1u}},
        {{"move.l -(%a0),%d0", 1u, {0x2020u}},
         0x0000u,
         ABSENT + 4u,
         ABSENT + 4u,
         {.pc = CODE, .ssw = 0x0501u, .fa = ABSENT}},
        {{"move.l (%a0)+,%d0", 1u, {0x2018u}}, /* the second of its pages */
         0x2000u,
         ABSENT - 1u,
         ABSENT - 1u,
         {.pc = CODE, .ssw = 0x0D05u, .fa = ABSENT - 1u}},
        {{"move.l (%a0)+,%d0", 1u, {0x2018u}}, /* the first */
         0x2000u,
         ABSENT + 0xFFEu,
         ABSENT + 0xFFEu,
         {.pc = CODE, .ssw = 0x0505u, .fa = ABSENT + 0xFFEu}},
        {{"move.w (%a0),%d0", 1u, {0x3010u}},
         0x0000u,
         SUPER,
         SUPER,
         {.pc = CODE, .ssw = 0x0541u, .fa = SUPER}},
        {{"move.w (%a0),%d0", 1u, {0x3010u}}, /* no answer to it */
         0x2000u,
         NOBODY,
         NOBODY,
         {.pc = CODE, .ssw = 0x0145u, .fa = NOBODY}},
        {{"move.l (%a0),%d0", 1u, {0x2010u}}, /* the second of its pages */
         0x2000u,
         NOBODY - 2u,
         NOBODY - 2u,
         {.pc = CODE, .ssw = 0x0105u, .fa = NOBODY - 2u}},
        {{"pea (%a0,%d0.l*4)", 2u, {0x4870u, 0x0C00u}}, /* which reads nothing */
         0x3000u,
         0x55555558u,
         0x55555558u,
         {.pc = 0u}},
        /* written: it has */
        {{"move.b %d1,(%a0)", 1u, {0x1081u}},
         0x2000u,
         ABSENT + 3u,
         ABSENT + 3u,
         {.pc = CODE + 2u,
          .ssw = 0x0425u,
          .wb2s = 0xA5u,
          .fa = ABSENT + 3u,
          .wb2a = ABSENT + 3u,
          .wb2d = 0x78u}},
        {{"move.w %d1,(%a0)+", 1u, {0x30C1u}},
         0x0000u,
         GUARDED + 2u,
         GUARDED + 4u,
         {.pc = CODE + 2u,
          .ssw = 0x0441u,
          .wb2s = 0xC1u,
          .fa = GUARDED + 2u,
          .wb2a = GUARDED + 2u,
          .wb2d = 0x5678u}},
        {{"move.l %d1,-(%a0)", 1u, {0x2101u}},
         0x2000u,
         GUARDED + 1u,
         GUARDED - 3u,
         {.pc = CODE + 2u,
          .ssw = 0x0C05u,
          .wb2s = 0x85u,
          .fa = GUARDED - 3u,
          .wb2a = GUARDED - 3u,
          .wb2d = 0x12345678u}},
        {{"move.l %d1,-(%a0)", 1u, {0x2101u}},
         0x0000u,
         ROM + 8u,
         ROM + 4u,
         {.pc = CODE + 2u,
          .ssw = 0x0001u,
          .wb1s = 0x81u,
          .fa = ROM + 4u,
          .wb1a = ROM + 4u,
          .pd0 = 0x12345678u}},
        /* what is read and written at once is asked as a write, and a read */
        {{"tas (%a0)", 1u, {0x4AD0u}},
         0x2000u,
         GUARDED,
         GUARDED,
         {.pc = CODE, .ssw = 0x0725u, .fa = GUARDED}},
        {{"tas (%a0)", 1u, {0x4AD0u}},
         0x2000u,
         NOBODY,
         NOBODY,
         {.pc = CODE, .ssw = 0x0325u, .fa = NOBODY}},
        {{"tas (%a0)", 1u, {0x4AD0u}},
         0x2000u,
         ROM + 2u,
         ROM + 2u,
         {.pc = CODE + 2u,
          .ssw = 0x0225u,
          .wb1s = 0xA5u,
          .fa = ROM + 2u,
          .wb1a = ROM + 2u,
          .pd0 = 0x8000u,
          .flags = 4u}},
        /* two writes: the second is behind the first */
        {{"bfset (%a0){#4:#32}", 2u, {0xEED0u, 0x0100u}},
         0x2000u,
         GUARDED,
         GUARDED,
         {.pc = CODE + 4u,
          .ssw = 0x0405u,
          .wb3s = 0xA5u,
          .wb2s = 0x85u,
          .fa = GUARDED,
          .wb3a = GUARDED + 4u,
          .wb3d = 0xF0u,
          .wb2a = GUARDED,
          .wb2d = 0x0FFFFFFFu,
          .flags = 4u}},
        {{"bfset (%a0){#4:#32}", 2u, {0xEED0u, 0x0100u}},
         0x2000u,
         ROM + 1u,
         ROM + 1u,
         {.pc = CODE + 4u,
          .ssw = 0x0005u,
          .wb2s = 0xA5u,
          .wb1s = 0x85u,
          .fa = ROM + 1u,
          .wb2a = ROM + 5u,
          .wb2d = 0xF0u,
          .wb1a = ROM + 1u,
          .pd0 = 0xFF0FFFFFu,
          .flags = 4u}},
        /* more writes than there is room for are all made again */
        {{"movep.l %d1,0(%a0)", 2u, {0x03C8u, 0x0000u}},
         0x2000u,
         GUARDED,
         GUARDED,
         {.pc = CODE, .ssw = 0x0425u, .fa = GUARDED}},
        {{"movep.l %d1,0(%a0)", 2u, {0x03C8u, 0x0000u}},
         0x2000u,
         GUARDED - 4u,
         GUARDED - 4u,
         {.pc = CODE, .ssw = 0x0425u, .fa = GUARDED}},
        {{"movem.l %d0-%d1,(%a0)", 2u, {0x48D0u, 0x0003u}},
         0x2000u,
         GUARDED - 4u,
         GUARDED - 4u,
         {.pc = CODE, .ea = GUARDED - 4u, .ssw = 0x1405u, .fa = GUARDED}},
        {{"movem.w %d0-%d1,-(%a0)", 2u, {0x48A0u, 0xC000u}},
         0x0000u,
         ROM + 4u,
         ROM + 4u,
         {.pc = CODE, .ea = ROM + 4u, .ssw = 0x1041u, .fa = ROM + 2u}},
        {{"movem.l (%a0)+,%d0/%a0", 2u, {0x4CD8u, 0x0101u}},
         0x2000u,
         ABSENT - 6u,
         ABSENT - 6u,
         {.pc = CODE, .ea = ABSENT - 6u, .ssw = 0x1D05u, .fa = ABSENT - 2u}},
        /* a space that MOVES names */
        {{"moves.w %d1,(%a0)", 2u, {0x0E50u, 0x1800u}}, /* 2: a user's data */
         0x2000u,
         SUPER,
         SUPER,
         {.pc = CODE + 4u,
          .ssw = 0x0441u,
          .wb2s = 0xC1u,
          .fa = SUPER,
          .wb2a = SUPER,
          .wb2d = 0x5678u}},
        {{"moves.l (%a0)+,%d1", 2u, {0x0E98u, 0x1000u}}, /* 3: its own */
         0x2000u,
         HOLE,
         HOLE,
         {.pc = CODE, .ssw = 0x0113u, .fa = HOLE}},
        /* a line, of its long words in their places */
        {{"move16 (%a0)+,0xB014.l", 3u, {0xF600u, 0x0000u, 0xB014u}},
         0x2000u,
         0xA004u,
         0xA004u,
         {.pc = CODE,
          .ssw = 0x046Du,
          .wb2s = 0xEDu,
          .fa = 0xB014u,
          .wb2a = 0xB014u,
          .pd0 = 0x11110000u,
          .pd1 = 0x22220000u,
          .pd2 = 0x33330000u,
          .pd3 = 0x44440000u}},
        {{"move16 (%a0)+,0xE014.l", 3u, {0xF600u, 0x0000u, 0xE014u}},
         0x0000u,
         0xA004u,
         0xA014u,
         {.pc = CODE + 6u,
          .ssw = 0x0069u,
          .wb1s = 0xE9u,
          .fa = 0xE014u,
          .wb1a = 0xE014u,
          .pd0 = 0x11110000u,
          .pd1 = 0x22220000u,
          .pd2 = 0x33330000u,
          .pd3 = 0x44440000u}},
        {{"move16 (%a0)+,0xA000.l", 3u, {0xF600u, 0x0000u, 0xA000u}},
         0x2000u,
         ABSENT + 8u,
         ABSENT + 8u,
         {.pc = CODE, .ssw = 0x056Du, .fa = ABSENT + 8u}},
        {{"move16 0xC008.l,(%a0)+", 3u, {0xF608u, 0x0000u, 0xC008u}},
         0x2000u,
         0xA000u,
         0xA000u,
         {.pc = CODE, .ssw = 0x016Du, .fa = 0xC008u}},
        /* and of the program: a long word, by its address */
        {{"move.l #0x12345678,%d0", 3u, {0x203Cu, 0x1234u, 0x5678u}},
         0x2000u,
         0u,
         0u,
         {.pc = ABSENT - 4u, .ssw = 0x0506u, .fa = ABSENT}},
        {{"move.w #0x1234,%d0", 2u, {0x303Cu, 0x1234u}},
         0x0000u,
         0u,
         0u,
         {.pc = ABSENT - 2u, .ssw = 0x0502u, .fa = ABSENT}},
        {{"move.l %d1,%d2", 1u, {0x2401u}},
         0x0000u,
         0u,
         0u,
         {.pc = SUPER + 2u, .ssw = 0x0502u, .fa = SUPER}},
        {{"move.l %d1,%d2", 1u, {0x2401u}},
         0x2000u,
         0u,
         0u,
         {.pc = NOBODY + 6u, .ssw = 0x0106u, .fa = NOBODY + 4u}},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        m68k_cpu_t *const c = paged();
        const bool in_code = k[n].f.pc >= ABSENT - 4u;
        const uint32_t at = in_code ? k[n].f.pc : CODE;
        const int before = g_failures;
        uint32_t left[M68K_NREGS];

        if (k[n].f.pc == 0u) {
            continue; /* there for its words */
        }
        if (at < ABSENT) {
            (void)code(at, &k[n].i);
        }
        for (uint32_t i = 0u; i < 4u; i++) {
            put(0xA000u + 4u * i, 4u, 0x11110000u * (i + 1u));
        }
        c->pc = at;
        c->r[8] = k[n].at;
        c->ext.dfc = 2u;
        c->ext.sfc = 3u;
        m68k_set_sr(c, k[n].sr);
        c->r[2] = 0x22222222u;
        memcpy(left, c->r, sizeof(left));
        CHECK_EQ(go(1u), 1u);
        check_frame(ISP, k[n].sr | k[n].f.flags, &k[n].f);
        CHECK_EQ(m68k_get_sr(c) & 0xFF00u, 0x2000u | (k[n].sr & 0x700u));
        CHECK_EQ(c->r[8], k[n].after);
        CHECK_EQ(memcmp(left, c->r, 8u * sizeof(left[0])), 0);
        /* RTE takes it, and there is nothing left over */
        put(HANDLER(2u), 2u, 0x4E73u);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, k[n].f.pc);
        CHECK_EQ(m68k_get_sr(c), k[n].sr | k[n].f.flags);
        CHECK_EQ(m68020_get_isp(c), ISP);
        CHECK_EQ(c->ext.posted_n, 0u);
        CHECK_EQ(c->ext.fault.kind, 0u);
        if (g_failures != before) {
            printf("  in `%s`, the row %u\n", k[n].i.what, n);
        }
    }
}

/* A write as the bus had it: table 8-5, of 12345678. */
static void test_lanes(void)
{
    static const uint32_t k[3][4] = {
        {0x78000000u, 0x00780000u, 0x00007800u, 0x00000078u},
        {0x56780000u, 0x00567800u, 0x00005678u, 0x78000056u},
        {0x12345678u, 0x78123456u, 0x56781234u, 0x34567812u},
    };
    static const uint16_t op[3] = {0x1081u, 0x3081u, 0x2081u};
    static const uint32_t status[3] = {0xA5u, 0xC5u, 0x85u};
    static const uint32_t value[3] = {0x78u, 0x5678u, 0x12345678u};

    for (uint32_t size = 0u; size < 3u; size++) {
        for (uint32_t by = 0u; by < 4u; by++) {
            m68k_cpu_t *c = paged();
            const frame_t bus = {.pc = CODE + 2u,
                                 .ssw = status[size] - 0x80u,
                                 .wb1s = status[size],
                                 .fa = NOBODY + 8u + by,
                                 .wb1a = NOBODY + 8u + by,
                                 .pd0 = k[size][by]};
            const frame_t page = {.pc = CODE + 2u,
                                  .ssw = 0x380u + status[size],
                                  .wb2s = status[size],
                                  .fa = ABSENT + 8u + by,
                                  .wb2a = ABSENT + 8u + by,
                                  .wb2d = value[size]};

            put(CODE, 2u, op[size]);
            c->r[8] = NOBODY + 8u + by;
            CHECK_EQ(go(1u), 1u);
            check_frame(ISP, 0x2000u, &bus);
            c = paged();
            put(CODE, 2u, op[size]);
            c->r[8] = ABSENT + 8u + by;
            CHECK_EQ(go(1u), 1u);
            check_frame(ISP, 0x2000u, &page);
        }
    }
}

/* The trace of an instruction whose write was refused is taken by RTE, whose
 * frame is the trace's from then on; and so is one whose own frame, or
 * vector, was what was refused. */
static void test_trace_after(void)
{
    static const insn_t store = {"move.b %d1,(%a0)", 1u, {0x1081u}};
    static const insn_t load = {"move.b (%a0),%d1", 1u, {0x1210u}};

    for (uint32_t sr = 0x4000u; sr <= 0x8000u; sr += 0x4000u) {
        m68k_cpu_t *const c = paged();
        const bool t1 = sr == 0x8000u;
        const frame_t f = {.pc = CODE + 2u,
                           .ea = t1 ? CODE : 0u,
                           .ssw = t1 ? 0x2425u : 0x0425u,
                           .wb2s = 0xA5u,
                           .fa = ABSENT,
                           .wb2a = ABSENT,
                           .wb2d = 0x78u};

        (void)code(CODE, &store);
        put(HANDLER(2u), 2u, 0x4E73u);
        c->r[8] = ABSENT;
        m68k_set_sr(c, sr | 0x2000u);
        CHECK_EQ(go(1u), 1u);
        check_frame(ISP, sr | 0x2000u, &f);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, t1 ? HANDLER(9u) : CODE + 2u);
        CHECK_EQ(c->r[M68K_SP], t1 ? ISP - 12u : ISP);
        CHECK_EQ(m68k_get_sr(c), t1 ? 0x2000u : 0x6000u);
        if (t1) {
            CHECK_EQ(get(ISP - 12u, 2u), 0xA000u);
            CHECK_EQ(get(ISP - 10u, 4u), CODE + 2u);
            CHECK_EQ(get(ISP - 6u, 2u), 0x2024u);
            CHECK_EQ(get(ISP - 4u, 4u), CODE);
        }
    }
    {
        /* a read's has nothing to trace yet */
        m68k_cpu_t *const c = paged();
        const frame_t f = {.pc = CODE, .ssw = 0x0525u, .fa = ABSENT};

        (void)code(CODE, &load);
        c->r[8] = ABSENT;
        m68k_set_sr(c, 0xA000u);
        CHECK_EQ(go(1u), 1u);
        check_frame(ISP, 0xA000u, &f);
    }
    {
        /* the vector of the trace in a page there is not */
        m68k_cpu_t *const c = paged();
        const frame_t f = {
            .pc = CODE + 2u, .ea = CODE, .ssw = 0x2505u, .fa = ABSENT + 4u};

        (void)code(CODE, &load);
        put(ABSENT - 0x18u, 4u, HANDLER(2u));
        put(HANDLER(2u), 2u, 0x4E73u);
        c->ext.vbr = ABSENT - 0x20u;
        c->r[8] = DATA;
        put(DATA, 1u, 0x99u);
        m68k_set_sr(c, 0xA000u);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->r[1], 0x12345699u); /* it has been done */
        memset(&g_ram[ISP - 64u], 0xA5, 4u); /* where the trace's own had begun */
        check_frame(ISP, 0xA008u, &f); /* N, of what it read */
        put(PAGE(9u), 4u, 0x9001u);
        put(ABSENT + 4u, 4u, HANDLER(9u));
        m68030_mmu_flush(&c->ext.mmu);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(9u));
        CHECK_EQ(get(ISP - 4u, 4u), CODE);
        CHECK_EQ(c->r[1], 0x12345699u);
    }
}

/* What T0 traces of a 68040's (8.2.6), which is more than of a 68030's. */
static void test_trace(void)
{
    static const struct {
        insn_t i;
        bool here;
        bool before;
    } k[] = {
        {{"nop", 1u, {0x4E71u}}, true, false},
        {{"move %a0,%usp", 1u, {0x4E60u}}, true, false},
        {{"move %usp,%a1", 1u, {0x4E69u}}, true, false},
        {{"movec %d0,%vbr", 2u, {0x4E7Bu, 0x0801u}}, true, false},
        {{"movec %vbr,%d0", 2u, {0x4E7Au, 0x0801u}}, true, false},
        {{"moves.l %d0,(%a0)", 2u, {0x0E90u, 0x0800u}}, true, false},
        {{"moves.l (%a0),%d0", 2u, {0x0E90u, 0x0000u}}, true, false},
        {{"cas.l %d0,%d1,(%a0)", 2u, {0x0ED0u, 0x0040u}}, true, false},
        {{"cas2.w %d0:%d0,%d1:%d1,(%a0):(%a0)", 3u, {0x0CFCu, 0x8040u, 0x8040u}}, true, false},
        {{"cinva %bc", 1u, {0xF4D8u}}, true, false},
        {{"cinvl %dc,(%a0)", 1u, {0xF448u}}, true, false},
        {{"cpushp %ic,(%a0)", 1u, {0xF4B0u}}, true, false},
        {{"pflusha", 1u, {0xF518u}}, true, false},
        {{"ptestr (%a0)", 1u, {0xF568u}}, true, false},
        {{"andi.w #0xFFFF,%sr", 2u, {0x027Cu, 0xFFFFu}}, true, true},
        {{"eori.w #0,%sr", 2u, {0x0A7Cu, 0x0000u}}, true, true},
        {{"moveq #1,%d0", 1u, {0x7001u}}, false, false},
        {{"move.l %d0,(%a0)", 1u, {0x2080u}}, false, false},
        {{"tas (%a0)", 1u, {0x4AD0u}}, false, false},
        {{"move16 (%a0)+,(%a1)+", 2u, {0xF620u, 0x9000u}}, false, false},
        {{"movem.l %d0-%d1,(%a0)", 2u, {0x48D0u, 0x0003u}}, false, false},
        {{"move.w %sr,%d0", 1u, {0x40C0u}}, false, false},
        {{"beq.b .+8", 1u, {0x6706u}}, false, false},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        for (uint32_t later = 0u; later < 2u; later++) {
            m68k_cpu_t *const c = fresh((later != 0u) ? M68K_MODEL_68040 : M68K_MODEL_68030);
            const bool traced = (later != 0u) ? k[n].here : k[n].before;

            if (later == 0u && k[n].i.w[0] >> 12 == 15u) {
                continue; /* a 68030 has another unit */
            }
            (void)code(CODE, &k[n].i);
            c->r[0] = VBR;
            c->r[1] = VBR;
            c->r[8] = DATA;
            c->r[9] = DATA;
            c->ext.sfc = 5u;
            c->ext.dfc = 5u;
            m68k_set_sr(c, 0x6000u);
            CHECK_EQ(go(1u), 1u);
            CHECK_EQ(c->pc, traced ? HANDLER(9u) : CODE + 2u * k[n].i.n);
            if (traced) {
                CHECK_EQ(c->r[M68K_SP], ISP - 12u);
                CHECK_EQ(get(ISP - 10u, 4u), CODE + 2u * k[n].i.n);
                CHECK_EQ(get(ISP - 6u, 2u), 0x2024u);
                CHECK_EQ(get(ISP - 4u, 4u), CODE);
            }
            if (c->pc != (traced ? HANDLER(9u) : CODE + 2u * k[n].i.n)) {
                printf("  `%s` on a %s\n", k[n].i.what, (later != 0u) ? "68040" : "68030");
            }
        }
    }
}

/* An odd address to go on at: six words and the address with its bit 0 clear;
 * and there is no other error of an address. */
static void test_odd(void)
{
    static const insn_t k[] = {
        {"jmp 1(%a0)", 2u, {0x4EE8u, 0x0001u}},
        {"jsr 1(%a0)", 2u, {0x4EA8u, 0x0001u}},
        {"trap #3", 1u, {0x4E43u}},
        {"rts", 1u, {0x4E75u}},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        m68k_cpu_t *const c = paged();

        (void)code(CODE, &k[n]);
        c->r[8] = DATA;
        put(VBR + 4u * 35u, 4u, DATA + 1u);
        put(ISP, 4u, DATA + 1u);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(3u));
        CHECK_EQ(c->r[M68K_SP], ISP - 12u);
        CHECK_EQ(get(ISP - 12u, 2u), 0x2000u);
        CHECK_EQ(get(ISP - 10u, 4u), CODE);
        CHECK_EQ(get(ISP - 6u, 2u), 0x200Cu);
        CHECK_EQ(get(ISP - 4u, 4u), DATA);
    }
}

/* A fault while taking one stops the processor, and only then. */
static void test_double(void)
{
    static const insn_t load = {"move.b (%a0),%d1", 1u, {0x1210u}};
    static const insn_t trap = {"trap #3", 1u, {0x4E43u}};

    for (uint32_t why = 0u; why < 6u; why++) {
        m68k_cpu_t *const c = paged();

        (void)code(CODE, (why < 4u) ? &load : &trap);
        c->r[8] = ABSENT;
        if (why == 0u) {
            m68020_set_isp(c, ABSENT + 16u); /* some of it could be */
        } else if (why == 1u) {
            put(VBR + 8u, 4u, HANDLER(2u) + 1u);
        } else if (why == 2u) {
            c->ext.vbr = ABSENT;
        } else if (why == 3u) {
            m68020_set_isp(c, GUARDED + 0x100u);
        } else if (why == 4u) {
            m68020_set_isp(c, ABSENT + 16u); /* the trap's, and then its fault's */
        } else {
            put(VBR + 12u, 4u, HANDLER(3u) + 1u); /* an odd vector's own is odd */
            put(VBR + 4u * 35u, 4u, 1u);
        }
        CHECK_EQ(go(3u), 1u);
        CHECK_EQ(c->state, EMU_STATE_HALTED);
        CHECK_EQ(c->halt_pc, CODE);
    }
    {
        /* a user's TRAP whose vector is refused is run again */
        m68k_cpu_t *const c = paged();
        const frame_t f = {.pc = CODE, .ssw = 0x0505u, .fa = ABSENT + 0x6Cu};

        (void)code(CODE, &trap);
        put(ABSENT - 0x18u, 4u, HANDLER(2u));
        c->ext.vbr = ABSENT - 0x20u;
        m68k_set_sr(c, 0u);
        CHECK_EQ(go(1u), 1u);
        memset(&g_ram[ISP - 64u], 0xA5, 4u);
        check_frame(ISP, 0u, &f);
    }
    {
        /* and the master's stack is where its fault goes */
        m68k_cpu_t *const c = paged();
        const frame_t f = {.pc = CODE, .ssw = 0x0525u, .fa = ABSENT};

        (void)code(CODE, &load);
        c->r[8] = ABSENT;
        m68k_set_sr(c, 0x3000u);
        CHECK_EQ(go(1u), 1u);
        check_frame(MSP, 0x3000u, &f);
        CHECK_EQ(m68020_get_isp(c), ISP);
        CHECK_EQ(m68k_get_sr(c), 0x3000u);
    }
}

/* A MOVEM goes on from the address in its frame where the register may have
 * been written over, and from its registers elsewhere (8.4.6.2). */
static void test_movem_again(void)
{
    static const struct {
        insn_t i;
        bool from_frame;
    } k[] = {
        {{"movem.l (%a0,%d0.l),%d0-%d1", 3u, {0x4CF0u, 0x0003u, 0x0800u}}, true},
        {{"movem.l %d1-%d2,(%a0,%d0.l)", 3u, {0x48F0u, 0x0006u, 0x0800u}}, true},
        {{"movem.l (%a0),%d0-%d1", 2u, {0x4CD0u, 0x0003u}}, false},
        {{"movem.l (%a0)+,%d0-%d1", 2u, {0x4CD8u, 0x0003u}}, false},
        {{"movem.l 4(%a0),%d0-%d1", 3u, {0x4CE8u, 0x0003u, 0x0004u}}, false},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        m68k_cpu_t *const c = paged();
        const uint32_t from = ABSENT - 4u;

        (void)code(CODE, &k[n].i);
        c->r[0] = 0u;
        c->r[1] = 0x1111u;
        c->r[2] = 0x2222u;
        c->r[8] = from - ((n == 4u) ? 4u : 0u);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(2u));
        CHECK_EQ(get(ISP - 52u, 4u), from);
        CHECK_EQ(c->r[0], 0u);
        /* the page comes, and both the register and the frame are changed */
        put(PAGE(9u), 4u, 0x9001u);
        m68030_mmu_flush(&c->ext.mmu);
        put(HANDLER(2u), 2u, 0x4E73u);
        for (uint32_t i = 0u; i < 0x40u; i += 4u) {
            put(0xA000u + i, 4u, 0xA0000000u + i);
            put(0xF000u + i, 4u, 0xF0000000u + i);
        }
        c->r[8] = (n == 4u) ? 0xF00Cu : 0xF010u;
        put(ISP - 52u, 4u, 0xA010u);
        CHECK_EQ(go(2u), 2u);
        CHECK_EQ(c->pc, CODE + 2u * k[n].i.n);
        if (n == 1u) {
            CHECK_EQ(get(0xA010u, 4u), 0x1111u);
            CHECK_EQ(get(0xA014u, 4u), 0x2222u);
            CHECK_EQ(get(0xF010u, 4u), 0xF0000010u);
        } else {
            CHECK_EQ(c->r[0], k[n].from_frame ? 0xA0000010u : 0xF0000010u);
            CHECK_EQ(c->r[1], k[n].from_frame ? 0xA0000014u : 0xF0000014u);
            CHECK_EQ(c->r[8], (n == 3u) ? 0xF018u : (n == 4u) ? 0xF00Cu : 0xF010u);
        }
        CHECK_EQ(c->ext.redo.moved, 0u);
    }
}

/* One whose own words end on a page that is not there has no address yet, and
 * its frame says nothing of one: it kept what it made of half of it. */
static void test_movem_word_absent(void)
{
    static const struct {
        insn_t i;
        uint32_t missing; /* of its words */
    } k[] = {
        {{"movem.l 4(%a0),%d0-%d1", 3u, {0x4CE8u, 0x0003u, 0x0004u}}, 1u},
        {{"movem.l %d1-%d2,4(%a0)", 3u, {0x48E8u, 0x0006u, 0x0004u}}, 1u},
        {{"movem.l 0x12340(%a0,%d0.l),%d0-%d1",
          5u,
          {0x4CF0u, 0x0003u, 0x0930u, 0x0001u, 0x2340u}},
         1u},
        {{"movem.l 0xf010,%d0-%d1", 4u, {0x4CF9u, 0x0003u, 0x0000u, 0xF010u}}, 1u},
        {{"movem.l (%a0),%d0-%d1", 2u, {0x4CD0u, 0x0003u}}, 1u},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        m68k_cpu_t *const c = paged();
        const uint32_t from = ABSENT - 2u * (k[n].i.n - k[n].missing);
        const uint32_t at = 0xF010u;

        (void)code(from, &k[n].i);
        c->pc = from;
        c->r[0] = 0u;
        c->r[1] = 0x1111u;
        c->r[2] = 0x2222u;
        c->r[8] = (n < 2u) ? at - 4u : (n == 2u) ? at - 0x12340u : at;
        put(at, 4u, 0xF0000010u);
        put(at + 4u, 4u, 0xF0000014u);
        CHECK_EQ(go(1u), 1u);
        check_frame(ISP, 0x2000u, &(frame_t){.pc = from, .ssw = 0x0506u, .fa = ABSENT});
        CHECK_EQ(c->ext.redo.moved, 0u);
        put(PAGE(9u), 4u, 0x9001u);
        m68030_mmu_flush(&c->ext.mmu);
        put(HANDLER(2u), 2u, 0x4E73u);
        CHECK_EQ(go(2u), 2u);
        CHECK_EQ(c->pc, from + 2u * k[n].i.n);
        CHECK_EQ(c->r[M68K_SP], ISP);
        if (n == 1u) {
            CHECK_EQ(get(at, 4u), 0x1111u);
            CHECK_EQ(get(at + 4u, 4u), 0x2222u);
        } else {
            CHECK_EQ(c->r[0], 0xF0000010u);
            CHECK_EQ(c->r[1], 0xF0000014u);
        }
    }
}

/* What LINK writes may be over its own displacement, which it has read. */
static void test_link_over_itself(void)
{
    static const insn_t k[] = {
        {"link.w %a0,#-32", 2u, {0x4E50u, 0xFFE0u}},
        {"link.l %a0,#-32", 3u, {0x4808u, 0xFFFFu, 0xFFE0u}},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        for (uint32_t model = M68K_MODEL_68020; model <= M68K_MODEL_68040; model++) {
            m68k_cpu_t *const c = fresh((uint8_t)model);

            (void)code(CODE, &k[n]);
            c->r[8] = 0x12345678u;
            c->r[M68K_SP] = CODE + 6u;
            CHECK_EQ(go(1u), 1u);
            CHECK_EQ(c->pc, CODE + 2u * k[n].n);
            CHECK_EQ(c->r[8], CODE + 2u);
            CHECK_EQ(c->r[M68K_SP], CODE + 2u - 32u);
            CHECK_EQ(get(CODE + 2u, 4u), 0x12345678u);
        }
    }
}

/* RTE takes the frames there are, in whole, and refuses the rest. */
static void test_rte_formats(void)
{
    static const uint8_t length[16] = {8u, 0xFFu, 12u, 12u, 0u, 0u, 0u, 60u};

    for (uint32_t f = 0u; f < 16u; f++) {
        m68k_cpu_t *const c = fresh(M68K_MODEL_68040);
        const uint32_t sp = ISP - 0x100u;

        if (f == 1u) {
            continue;
        }
        put(CODE, 2u, 0x4E73u);
        m68020_set_isp(c, sp);
        put(sp, 2u, 0x0014u);
        put(sp + 2u, 4u, DATA);
        put(sp + 6u, 2u, (f << 12) | 0x123u);
        CHECK_EQ(go(1u), 1u);
        if (length[f] != 0u) {
            CHECK_EQ(c->pc, DATA);
            CHECK_EQ(m68k_get_sr(c), 0x0014u);
            CHECK_EQ(m68020_get_isp(c), sp + length[f]);
        } else {
            CHECK_EQ(c->pc, HANDLER(14u));
            CHECK_EQ(m68020_get_isp(c), sp - 8u);
            CHECK_EQ(get(sp - 6u, 4u), CODE);
            CHECK_EQ(get(sp - 2u, 2u), 4u * 14u);
            CHECK_EQ(get(sp + 2u, 4u), DATA);
        }
    }
    {
        /* by the throwaway frame of an interrupt, back to the master's */
        m68k_cpu_t *const c = fresh(M68K_MODEL_68040);

        put(CODE, 2u, 0x4E71u);
        put(HANDLER(29u), 2u, 0x4E73u);
        m68k_set_sr(c, 0x3104u);
        m68k_set_line(c, 5u, true);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(29u));
        CHECK_EQ(m68k_get_sr(c), 0x2504u);
        CHECK_EQ(get(ISP - 2u, 2u), 0x1074u);
        CHECK_EQ(get(MSP - 2u, 2u), 0x0074u);
        m68k_set_line(c, 5u, false);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, CODE);
        CHECK_EQ(m68k_get_sr(c), 0x3104u);
        CHECK_EQ(c->r[M68K_SP], MSP);
        CHECK_EQ(m68020_get_isp(c), ISP);
    }
}

/* ------------------------------------------------------------------ */
/* MOVE16                                                              */
/* ------------------------------------------------------------------ */

/* Its forms, of addresses inside of a line; and that a device sees four long
 * words, the one that was named first (table 7-3). */
static void test_move16(void)
{
    static const struct {
        insn_t i;
        uint32_t a0, a1;
        uint32_t from, to;
        uint32_t after0, after1;
    } k[] = {
        {{"move16 (%a0)+,(%a1)+", 2u, {0xF620u, 0x9000u}},
         0x3007u, 0x3123u, 0x3000u, 0x3120u, 0x3017u, 0x3133u},
        {{"move16 (%a0)+,(%a0)+", 2u, {0xF620u, 0x8000u}},
         0x3007u, 0x3123u, 0x3000u, 0x3000u, 0x3017u, 0x3123u},
        {{"move16 (%a0)+,0x312F", 3u, {0xF600u, 0x0000u, 0x312Fu}},
         0x3000u, 0u, 0x3000u, 0x3120u, 0x3010u, 0u},
        {{"move16 0x3001,(%a0)+", 3u, {0xF608u, 0x0000u, 0x3001u}},
         0x3129u, 0u, 0x3000u, 0x3120u, 0x3139u, 0u},
        {{"move16 (%a0),0x3120", 3u, {0xF610u, 0x0000u, 0x3120u}},
         0x300Fu, 0u, 0x3000u, 0x3120u, 0x300Fu, 0u},
        {{"move16 0x300F,(%a0)", 3u, {0xF618u, 0x0000u, 0x300Fu}},
         0x3121u, 0u, 0x3000u, 0x3120u, 0x3121u, 0u},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        m68k_cpu_t *const c = fresh(M68K_MODEL_68040);

        for (uint32_t i = 0u; i < 0x200u; i++) {
            g_ram[0x3000u + i] = (uint8_t)(i * 7u + 1u);
        }
        (void)code(CODE, &k[n].i);
        c->r[8] = k[n].a0;
        c->r[9] = k[n].a1;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, CODE + 2u * k[n].i.n);
        CHECK_EQ(c->r[8], k[n].after0);
        CHECK_EQ(c->r[9], k[n].after1);
        for (uint32_t i = 0u; i < 0x200u; i++) {
            const bool line = (0x3000u + i) / 16u == k[n].to / 16u;
            const uint32_t from = line ? k[n].from + i % 16u - 0x3000u : i;

            CHECK_EQ(g_ram[0x3000u + i], (uint8_t)(from * 7u + 1u));
        }
    }
    {
        m68k_cpu_t *const c = fresh(M68K_MODEL_68040);

        (void)code(CODE, &k[0].i);
        CHECK(emu_bus_add_mmio(&g_bus, "port", 0xFFE00000u, 0x100u, &k_port, NULL));
        g_ncycles = 0u;
        c->r[8] = 0xFFE00028u;
        c->r[9] = 0xFFE00044u;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(g_ncycles, 12u); /* four reads, and four writes with their data */
        for (uint32_t i = 0u; i < 4u; i++) {
            const uint32_t from = 0x20u + ((8u + 4u * i) & 15u);
            const uint32_t to = (4u + 4u * i) & 15u;

            CHECK_EQ(g_cycles[i], 0x04000000u | from);
            CHECK_EQ(g_cycles[4u + 2u * i], 0x04000040u | to);
            CHECK_EQ(g_cycles[5u + 2u * i], 0x20212223u + 0x01010101u * to);
        }
    }
}

/* The stack frame of a coprocessor's exception is ten words, which RTE takes
 * back; only 12 bytes of it were written once, and the stack went up. */
static void test_ten_words(void)
{
    static const insn_t store = {"fmove.w %fp0,(%a0)", 2u, {0xF210u, 0x7000u}};
    static const uint32_t k_large[3] = {0x401D0000u, 0x80000000u, 0u};

    for (uint32_t later = 0u; later < 2u; later++) {
        m68k_cpu_t *const c = fresh((later != 0u) ? M68K_MODEL_68030 : M68K_MODEL_68020);

        memset(&g_ram[ISP - 0x40u], 0xA5, 0x80u);
        (void)code(CODE, &store);
        put(HANDLER(52u), 2u, 0x4E73u);
        c->r[8] = DATA;
        c->ext.fpu.fpcr = 0x2000u; /* OPERR, of a number too large for a word */
        m68k_fpu_set_reg(&c->ext.fpu, 0u, k_large);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, HANDLER(52u));
        CHECK_EQ(c->r[M68K_SP], ISP - 20u);
        CHECK_EQ(get(ISP - 20u, 2u), 0x2000u);
        CHECK_EQ(get(ISP - 18u, 4u), CODE + 4u);
        CHECK_EQ(get(ISP - 14u, 2u), 0x90D0u);
        CHECK_EQ(get(ISP - 12u, 4u), CODE);
        CHECK_EQ(get(ISP - 8u, 4u), 0u); /* the processor's own business */
        CHECK_EQ(get(ISP - 4u, 4u), 0u);
        CHECK_EQ(get(ISP - 24u, 4u), 0xA5A5A5A5u);
        CHECK_EQ(get(ISP, 4u), 0xA5A5A5A5u);
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ(c->pc, CODE + 4u);
        CHECK_EQ(c->r[M68K_SP], ISP);
    }
}

/* Sections 10.3 to 10.7.2: the longer of an instruction's two stages, where
 * what is said here is what is said there. FNOP is a branch's two and one. */
static void test_times(void)
{
    static const struct {
        insn_t i;
        uint32_t clocks;
    } k[] = {
        {{"move.l %d1,%d0", 1u, {0x2001u}}, 1u},
        {{"move.l (%a0),%d0", 1u, {0x2010u}}, 1u},
        {{"move.l %d0,(%a0)", 1u, {0x2080u}}, 1u},
        {{"move.l (%a0)+,(%a1)+", 1u, {0x22D8u}}, 2u},
        {{"move.l 4(%a0),8(%a1)", 3u, {0x2368u, 0x0004u, 0x0008u}}, 2u},
        {{"move.l 8(%pc),%d0", 2u, {0x203Au, 0x0008u}}, 3u},
        {{"move.l (8,%a0,%d1.l),%d0", 2u, {0x2030u, 0x1808u}}, 3u},
        {{"move.l (8,%pc,%d1.l),%d0", 2u, {0x203Bu, 0x1808u}}, 5u},
        {{"move.l %d0,(8,%a0,%d1.l)", 2u, {0x2180u, 0x1808u}}, 3u},
        {{"move.l #5,(%a0)", 3u, {0x20BCu, 0x0000u, 0x0005u}}, 1u},
        {{"moveq #1,%d0", 1u, {0x7001u}}, 1u},
        {{"add.l %d1,%d0", 1u, {0xD081u}}, 1u},
        {{"add.l (%a0),%d0", 1u, {0xD090u}}, 1u},
        {{"add.l %d0,(%a0)", 1u, {0xD190u}}, 1u},
        {{"addq.l #1,%d0", 1u, {0x5280u}}, 1u},
        {{"cmp.l (%a0),%d0", 1u, {0xB090u}}, 1u},
        {{"andi.l #1,(%a0)", 3u, {0x0290u, 0x0000u, 0x0001u}}, 1u},
        {{"cmpi.l #1,(%a0)", 3u, {0x0C90u, 0x0000u, 0x0001u}}, 1u},
        {{"cmpm.l (%a0)+,(%a1)+", 1u, {0xB388u}}, 3u},
        {{"addx.l %d0,%d1", 1u, {0xD380u}}, 1u},
        {{"addx.l -(%a0),-(%a1)", 1u, {0xD388u}}, 3u},
        {{"subx.l %d0,%d1", 1u, {0x9380u}}, 1u},
        {{"subx.l -(%a0),-(%a1)", 1u, {0x9388u}}, 3u},
        {{"abcd %d0,%d1", 1u, {0xC300u}}, 3u},
        {{"abcd -(%a0),-(%a1)", 1u, {0xC308u}}, 4u},
        {{"sbcd %d0,%d1", 1u, {0x8300u}}, 3u},
        {{"sbcd -(%a0),-(%a1)", 1u, {0x8308u}}, 4u},
        {{"nbcd %d0", 1u, {0x4800u}}, 3u},
        {{"nbcd (%a0)", 1u, {0x4810u}}, 2u},
        {{"asl.l #1,%d0", 1u, {0xE380u}}, 3u},
        {{"asr.l #1,%d0", 1u, {0xE280u}}, 2u},
        {{"lsl.l #1,%d0", 1u, {0xE388u}}, 2u},
        {{"lsr.l #1,%d0", 1u, {0xE288u}}, 2u},
        {{"rol.l #1,%d0", 1u, {0xE398u}}, 3u},
        {{"ror.l #1,%d0", 1u, {0xE298u}}, 3u},
        {{"roxl.l #1,%d0", 1u, {0xE390u}}, 5u},
        {{"roxr.l #1,%d0", 1u, {0xE290u}}, 5u},
        {{"asl.w (%a0)", 1u, {0xE1D0u}}, 3u},
        {{"asr.w (%a0)", 1u, {0xE0D0u}}, 2u},
        {{"lsl.w (%a0)", 1u, {0xE3D0u}}, 2u},
        {{"lsr.w (%a0)", 1u, {0xE2D0u}}, 2u},
        {{"rol.w (%a0)", 1u, {0xE7D0u}}, 3u},
        {{"ror.w (%a0)", 1u, {0xE6D0u}}, 3u},
        {{"roxl.w (%a0)", 1u, {0xE5D0u}}, 2u},
        {{"roxr.w (%a0)", 1u, {0xE4D0u}}, 2u},
        {{"btst #1,%d0", 2u, {0x0800u, 0x0001u}}, 1u},
        {{"bchg #1,%d0", 2u, {0x0840u, 0x0001u}}, 3u},
        {{"bclr #1,(%a0)", 2u, {0x0890u, 0x0001u}}, 3u},
        {{"bset #1,(%a0)", 2u, {0x08D0u, 0x0001u}}, 3u},
        {{"bftst %d0{#1:#3}", 2u, {0xE8C0u, 0x0043u}}, 3u},
        {{"bfextu %d0{#1:#3},%d1", 2u, {0xE9C0u, 0x1043u}}, 4u},
        {{"bfexts %d0{#1:#3},%d1", 2u, {0xEBC0u, 0x1043u}}, 4u},
        {{"bfins %d1,%d0{#1:#3}", 2u, {0xEFC0u, 0x1043u}}, 5u},
        {{"bfffo %d0{#1:#3},%d1", 2u, {0xEDC0u, 0x1043u}}, 6u},
        {{"bfchg %d0{#1:#3}", 2u, {0xEAC0u, 0x0043u}}, 6u},
        {{"bfclr %d0{#1:#3}", 2u, {0xECC0u, 0x0043u}}, 6u},
        {{"bfset %d0{#1:#3}", 2u, {0xEEC0u, 0x0043u}}, 6u},
        {{"bftst (%a0){#1:#3}", 2u, {0xE8D0u, 0x0043u}}, 9u},
        {{"bfextu (%a0){#1:#3},%d1", 2u, {0xE9D0u, 0x1043u}}, 9u},
        {{"bfexts (%a0){#1:#3},%d1", 2u, {0xEBD0u, 0x1043u}}, 9u},
        {{"bfins %d1,(%a0){#1:#3}", 2u, {0xEFD0u, 0x1043u}}, 9u},
        {{"bfffo (%a0){#1:#3},%d1", 2u, {0xEDD0u, 0x1043u}}, 11u},
        {{"bfchg (%a0){#1:#3}", 2u, {0xEAD0u, 0x0043u}}, 10u},
        {{"bfclr (%a0){#1:#3}", 2u, {0xECD0u, 0x0043u}}, 10u},
        {{"bfset (%a0){#1:#3}", 2u, {0xEED0u, 0x0043u}}, 10u},
        {{"chk.w %d0,%d1", 1u, {0x4380u}}, 8u},
        {{"chk2.l (%a0),%d1", 2u, {0x04D0u, 0x1800u}}, 11u},
        {{"cas.l %d0,%d1,(%a0)", 2u, {0x0ED0u, 0x0040u}}, 37u},
        {{"cas2.w %d0:%d0,%d1:%d1,(%a0):(%a0)", 3u, {0x0CFCu, 0x8040u, 0x8040u}}, 56u},
        {{"clr.l (%a0)", 1u, {0x4290u}}, 1u},
        {{"clr.l (8,%a0,%d1.l)", 2u, {0x42B0u, 0x1808u}}, 3u},
        {{"divu.w %d0,%d1", 1u, {0x82C0u}}, 27u},
        {{"divs.w %d0,%d1", 1u, {0x83C0u}}, 27u},
        {{"divu.l %d0,%d1", 2u, {0x4C40u, 0x1001u}}, 44u},
        {{"mulu.w %d0,%d1", 1u, {0xC2C0u}}, 14u},
        {{"muls.w %d0,%d1", 1u, {0xC3C0u}}, 16u},
        {{"mulu.l %d0,%d1", 2u, {0x4C00u, 0x1000u}}, 20u},
        {{"jmp (%a0)", 1u, {0x4ED0u}}, 3u},
        {{"jmp 4(%a0)", 2u, {0x4EE8u, 0x0004u}}, 4u},
        {{"jmp 4(%pc)", 2u, {0x4EFAu, 0x0004u}}, 6u},
        {{"jmp 0x3000", 2u, {0x4EF8u, 0x3000u}}, 3u},
        {{"jmp (8,%a0,%d1.l)", 2u, {0x4EF0u, 0x1808u}}, 6u},
        {{"jsr (%a0)", 1u, {0x4E90u}}, 3u},
        {{"jsr 4(%a0)", 2u, {0x4EA8u, 0x0004u}}, 4u},
        {{"jsr 4(%pc)", 2u, {0x4EBAu, 0x0004u}}, 6u},
        {{"jsr 0x3000", 2u, {0x4EB8u, 0x3000u}}, 3u},
        {{"jsr (8,%a0,%d1.l)", 2u, {0x4EB0u, 0x1808u}}, 6u},
        {{"lea (%a0),%a1", 1u, {0x43D0u}}, 1u},
        {{"lea 4(%a0),%a1", 2u, {0x43E8u, 0x0004u}}, 2u},
        {{"lea 4(%pc),%a1", 2u, {0x43FAu, 0x0004u}}, 4u},
        {{"lea 0x3000,%a1", 2u, {0x43F8u, 0x3000u}}, 1u},
        {{"lea (8,%a0,%d1.l),%a1", 2u, {0x43F0u, 0x1808u}}, 4u},
        {{"pea (%a0)", 1u, {0x4850u}}, 2u},
        {{"pea 4(%a0)", 2u, {0x4868u, 0x0004u}}, 2u},
        {{"pea 4(%pc)", 2u, {0x487Au, 0x0004u}}, 4u},
        {{"pea (8,%a0,%d1.l)", 2u, {0x4870u, 0x1808u}}, 4u},
        {{"pea (8,%pc,%d1.l)", 2u, {0x487Bu, 0x1808u}}, 6u},
        {{"move.w %ccr,%d0", 1u, {0x42C0u}}, 2u},
        {{"move.w %d0,%ccr", 1u, {0x44C0u}}, 2u},
        {{"move.w %sr,%d0", 1u, {0x40C0u}}, 3u},
        {{"move.w %d0,%sr", 1u, {0x46C0u}}, 9u},
        {{"andi.b #1,%ccr", 2u, {0x023Cu, 0x0001u}}, 4u},
        {{"ori.b #1,%ccr", 2u, {0x003Cu, 0x0001u}}, 4u},
        {{"eori.b #1,%ccr", 2u, {0x0A3Cu, 0x0001u}}, 4u},
        {{"andi.w #1,%sr", 2u, {0x027Cu, 0x0001u}}, 9u},
        {{"ori.w #1,%sr", 2u, {0x007Cu, 0x0001u}}, 9u},
        {{"eori.w #1,%sr", 2u, {0x0A7Cu, 0x0001u}}, 9u},
        {{"movec %d0,%vbr", 2u, {0x4E7Bu, 0x0801u}}, 7u},
        {{"movec %vbr,%d0", 2u, {0x4E7Au, 0x0801u}}, 11u},
        {{"movep.w %d0,4(%a0)", 2u, {0x0188u, 0x0004u}}, 11u},
        {{"movep.l %d0,4(%a0)", 2u, {0x01C8u, 0x0004u}}, 13u},
        {{"movep.w 4(%a0),%d0", 2u, {0x0108u, 0x0004u}}, 7u},
        {{"movep.l 4(%a0),%d0", 2u, {0x0148u, 0x0004u}}, 10u},
        {{"moves.l %d0,(%a0)", 2u, {0x0E90u, 0x0800u}}, 13u},
        {{"neg.l %d0", 1u, {0x4480u}}, 1u},
        {{"neg.l (%a0)", 1u, {0x4490u}}, 1u},
        {{"st %d0", 1u, {0x50C0u}}, 2u},
        {{"tas %d0", 1u, {0x4AC0u}}, 2u},
        {{"tas (%a0)", 1u, {0x4AD0u}}, 26u},
        {{"swap %d0", 1u, {0x4840u}}, 2u},
        {{"ext.w %d0", 1u, {0x4880u}}, 2u},
        {{"ext.l %d0", 1u, {0x48C0u}}, 1u},
        {{"extb.l %d0", 1u, {0x49C0u}}, 1u},
        {{"exg %d0,%d1", 1u, {0xC141u}}, 1u},
        {{"link.w %a0,#-4", 2u, {0x4E50u, 0xFFFCu}}, 3u},
        {{"unlk %a0", 1u, {0x4E58u}}, 2u},
        {{"move.l %usp,%a0", 1u, {0x4E68u}}, 3u},
        {{"move.l %a0,%usp", 1u, {0x4E60u}}, 7u},
        {{"move16 (%a0)+,(%a1)+", 2u, {0xF620u, 0x9000u}}, 8u},
        {{"move16 (%a0)+,0x3000", 3u, {0xF600u, 0x0000u, 0x3000u}}, 7u},
        {{"move16 0x3000,(%a0)+", 3u, {0xF608u, 0x0000u, 0x3000u}}, 8u},
        {{"move16 (%a0),0x3000", 3u, {0xF610u, 0x0000u, 0x3000u}}, 7u},
        {{"move16 0x3000,(%a0)", 3u, {0xF618u, 0x0000u, 0x3000u}}, 7u},
        {{"pack %d0,%d1,#0", 2u, {0x8340u, 0x0000u}}, 3u},
        {{"pack -(%a0),-(%a1),#0", 2u, {0x8348u, 0x0000u}}, 5u},
        {{"unpk %d0,%d1,#0", 2u, {0x8380u, 0x0000u}}, 4u},
        {{"unpk -(%a0),-(%a1),#0", 2u, {0x8388u, 0x0000u}}, 6u},
        {{"pflusha", 1u, {0xF518u}}, 11u},
        {{"pflushan", 1u, {0xF510u}}, 27u},
        {{"pflush (%a0)", 1u, {0xF508u}}, 11u},
        {{"pflushn (%a0)", 1u, {0xF500u}}, 11u},
        {{"ptestr (%a0)", 1u, {0xF568u}}, 25u},
        {{"ptestw (%a0)", 1u, {0xF548u}}, 25u},
        {{"cinva %bc", 1u, {0xF4D8u}}, 9u},
        {{"cinvl %bc,(%a0)", 1u, {0xF4C8u}}, 9u},
        {{"cpushl %bc,(%a0)", 1u, {0xF4E8u}}, 6u},
        {{"nop", 1u, {0x4E71u}}, 8u},
        {{"rts", 1u, {0x4E75u}}, 5u},
        {{"rtd #4", 2u, {0x4E74u, 0x0004u}}, 6u},
        {{"rtr", 1u, {0x4E77u}}, 7u},
        {{"rte", 1u, {0x4E73u}}, 13u},
        {{"trapf", 1u, {0x51FCu}}, 5u},
        {{"trapv", 1u, {0x4E76u}}, 5u},
        {{"bra.s .+4", 1u, {0x6002u}}, 2u},
        {{"bsr.s .+4", 1u, {0x6102u}}, 2u},
        {{"bne.s .+4", 1u, {0x6602u}}, 2u},
        {{"dbf %d0,.", 2u, {0x51C8u, 0xFFFEu}}, 3u},
        {{"fnop", 2u, {0xF280u, 0x0000u}}, 7u},
        {{"fdbf %d0,.", 3u, {0xF248u, 0x0000u, 0xFFFCu}}, 11u},
        {{"ftrapf", 2u, {0xF27Cu, 0x0000u}}, 6u},
        {{"fst %d0", 2u, {0xF240u, 0x000Fu}}, 6u},
        {{"fsave (%a0)", 1u, {0xF310u}}, 12u},
        {{"frestore (%a0)", 1u, {0xF350u}}, 13u},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        m68k_insn_t d;

        m68020_decode(k[n].i.w[0], M68K_MODEL_68040, &d);
        CHECK_EQ(d.cycles, k[n].clocks);
        if (d.cycles != k[n].clocks) {
            printf("  `%s`\n", k[n].i.what);
        }
    }
}

/* What is added as an instruction runs: a MOVEM's registers, FMOVEM's, and an
 * access error's own time, after nothing or after an instruction. */
static void test_times_running(void)
{
    static const struct {
        insn_t i;
        uint32_t at;
        uint32_t clocks;
    } k[] = {
        {{"movem.l %d0-%d2,(%a0)", 2u, {0x48D0u, 0x0007u}}, DATA, 5u},
        {{"movem.l (%a0)+,%d0-%d2", 2u, {0x4CD8u, 0x0007u}}, DATA, 6u},
        {{"fmovem.x %fp0-%fp1,(%a0)", 2u, {0xF210u, 0xF0C0u}}, DATA, 20u},
        {{"fmovem.x (%a0)+,%fp0", 2u, {0xF218u, 0xD080u}}, DATA, 17u},
        {{"fmove.l %d0,%fpcr", 2u, {0xF200u, 0x9000u}}, DATA, 3u},
        {{"move.l (%a0),%d0", 1u, {0x2010u}}, ABSENT, 28u},
        {{"move.l %d0,(%a0)", 1u, {0x2080u}}, ABSENT, 29u},
        {{"jmp (%a0)", 1u, {0x4ED0u}}, CODE + 1u, 20u},
        {{"reset", 1u, {0x4E70u}}, DATA, 521u},
        {{"stop #0x2700", 2u, {0x4E72u, 0x2700u}}, DATA, 8u},
        {{"move16 (%a0)+,(%a1)+", 2u, {0xF620u, 0x9000u}}, DATA, 8u},
        /* a page of lines, or all there are, against one */
        {{"cinvl %dc,(%a0)", 1u, {0xF448u}}, DATA, 9u},
        {{"cinvp %dc,(%a0)", 1u, {0xF450u}}, DATA, 266u},
        {{"cinva %dc", 1u, {0xF458u}}, DATA, 9u},
        {{"cpushl %dc,(%a0)", 1u, {0xF468u}}, DATA, 6u},
        {{"cpushp %dc,(%a0)", 1u, {0xF470u}}, DATA, 266u},
        {{"cpusha %dc", 1u, {0xF478u}}, DATA, 266u},
        {{"cinvp %ic,(%a1)", 1u, {0xF491u}}, DATA, 266u},
        {{"cpusha %bc", 1u, {0xF4F8u}}, DATA, 266u},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        m68k_cpu_t *const c = paged();

        (void)code(CODE, &k[n].i);
        c->r[8] = k[n].at;
        c->r[9] = DATA + 0x20u;
        c->cycles = 0u;
        c->retired = 0u;
        CHECK_EQ(go(1u), 1u);
        CHECK_EQ64(c->cycles, k[n].clocks);
        /* one that is refused has not happened, but for a store's */
        CHECK_EQ(c->retired, (k[n].at == DATA || k[n].i.w[0] == 0x2080u) ? 1u : 0u);
        if (c->cycles != k[n].clocks) {
            printf("  `%s`\n", k[n].i.what);
        }
    }
    /* and which register it is, an instruction of its own does not mind */
    for (uint32_t w = 0xF400u; w < 0xF640u; w++) {
        m68k_insn_t d;
        m68k_insn_t first;

        m68020_decode((uint16_t)w, M68K_MODEL_68040, &d);
        m68020_decode((uint16_t)(w & ~7u), M68K_MODEL_68040, &first);
        CHECK_EQ(d.cycles, first.cycles);
        CHECK_EQ(d.op, first.op);
        CHECK_EQ(d.words, first.words);
    }
}

/* What the unit does begins with the instruction after the one that says so,
 * for data as for the program; and a page of the other size is another. */
static void test_turned_on(void)
{
    static const insn_t on = {"movec %d2,%tc", 2u, {0x4E7Bu, 0x2003u}};
    static const insn_t load = {"move.l (%a0),%d0", 1u, {0x2010u}};
    m68k_cpu_t *c;
    uint32_t v = 0u;

    for (uint32_t to = 0u; to < 2u; to++) {
        c = fresh(M68K_MODEL_68040);
        tables(c);
        put(PAGE(5u), 4u, 0x6001u);
        put(0x5000u, 4u, 0x55555555u);
        put(0x6000u, 4u, 0x66666666u);
        CHECK(m68040_mmu_set(c, 3u, (to != 0u) ? 0u : 0x8000u));
        (void)code(code(CODE, &on), &load);
        c->r[2] = (to != 0u) ? 0x8000u : 0u;
        c->r[8] = 0x5000u;
        CHECK_EQ(go(2u), 2u);
        CHECK_EQ(c->r[0], (to != 0u) ? 0x66666666u : 0x55555555u);
    }
    c = fresh(M68K_MODEL_68040);
    tables(c);
    CHECK(m68040_translate(c, 0x4000u, 5u, false, &v));
    CHECK_EQ(v, 0x4000u);
    CHECK(m68040_mmu_set(c, 3u, 0xC000u)); /* of which 4000 is the third */
    CHECK(m68040_translate(c, 0x4000u, 5u, false, &v));
    CHECK_EQ(v, 0x2000u);
    CHECK(m68040_mmu_set(c, 3u, 0x8000u));
    CHECK(m68040_translate(c, 0x4000u, 5u, false, &v));
    CHECK_EQ(v, 0x4000u);
    /* PTEST with the unit off finds nothing, and looks for nothing */
    CHECK(m68040_mmu_set(c, 3u, 0u));
    put(PAGE(5u), 4u, 0x5001u);
    c->ext.dfc = 5u;
    m68040_ptest(c, 0x5000u, true);
    CHECK_EQ(c->ext.mmu40.mmusr, 0u);
    CHECK_EQ(get(PAGE(5u), 4u), 0x5001u);
}

/* One that is made again on the same state has nothing of the last; and an
 * access with the unit off is whole, though a register guards some. */
static void test_started_again(void)
{
    static const uint32_t at[] = {3u, 4u, 5u, 6u, 7u, 0x805u, 0x806u, 0x807u};
    static const insn_t load = {"move.l (%a0),%d0", 1u, {0x2010u}};
    m68k_cpu_t *const c = fresh(M68K_MODEL_68040);
    uint32_t v = 0u;

    for (uint32_t i = 0u; i < 8u; i++) {
        CHECK(m68040_mmu_set(c, at[i], (i == 0u) ? 0xC000u : 0x1234A364u));
    }
    m68020_set_model(c, M68K_MODEL_68040, M68K_FPU_68040);
    for (uint32_t i = 0u; i < 8u; i++) {
        CHECK(m68040_mmu_get(c, at[i], &v));
        CHECK_EQ(v, 0u);
    }
    CHECK(!c->ext.mapped);
    CHECK(emu_bus_add_mmio(&g_bus, "port", 0xFFE00000u, 0x100u, &k_port, NULL));
    CHECK(m68040_mmu_set(c, 6u, 0x1200A004u)); /* no write of 12xxxxxx */
    (void)code(CODE, &load);
    c->r[8] = 0xFFE00020u;
    g_ncycles = 0u;
    CHECK_EQ(go(1u), 1u);
    CHECK_EQ(c->r[0], 0x20212223u);
    CHECK_EQ(g_ncycles, 1u);
    CHECK_EQ(g_cycles[0], 0x04000020u);
}

/* The words of an instruction in the page behind, wherever that is: which is
 * one that is not to be written, and is not marked as if it had been. */
static void test_words_in_two_pages(void)
{
    static const insn_t i = {"move.l #0x12345678,%d0", 3u, {0x203Cu, 0x1234u, 0x5678u}};
    m68k_cpu_t *const c = paged();

    put(PAGE(5u), 4u, 0xF005u);
    put(PAGE(6u), 4u, 0x3005u);
    put(0xFFFCu, 2u, i.w[0]);
    put(0xFFFEu, 2u, i.w[1]);
    put(0x3000u, 2u, i.w[2]);
    put(0x3002u, 2u, 0x7201u); /* moveq #1,d1 */
    c->pc = 0x5FFCu;
    CHECK_EQ(go(2u), 2u);
    CHECK_EQ(c->pc, 0x6004u);
    CHECK_EQ(c->r[0], 0x12345678u);
    CHECK_EQ(c->r[1], 1u);
    CHECK_EQ(get(PAGE(5u), 4u), 0xF00Du);
    CHECK_EQ(get(PAGE(6u), 4u), 0x300Du);
}

/* The frame of a program far up, in a space of nobody's; and a vector in a
 * page that is not to be written, which it is not. */
static void test_far_frames(void)
{
    static const insn_t load = {"move.b (%a0),%d0", 1u, {0x1010u}};
    static const insn_t store = {"moves.l %d1,(%a0)", 2u, {0x0E90u, 0x1800u}};
    static const insn_t from = {"moves.w (%a0),%d2", 2u, {0x0E50u, 0x2000u}};
    static const uint32_t k_fc[] = {0u, 3u, 4u, 7u};
    m68k_cpu_t *c = paged();

    (void)code(CODE, &load);
    put(PAGE(1u), 4u, 0x1005u);
    c->pc = 0x12340000u + CODE;
    c->r[8] = ABSENT;
    CHECK_EQ(go(1u), 1u);
    check_frame(ISP, 0x2000u,
                &(frame_t){.pc = 0x12340000u + CODE, .ssw = 0x0525u, .fa = ABSENT});
    CHECK_EQ(get(PAGE(1u), 4u), 0x100Du);
    for (uint32_t i = 0u; i < 4u; i++) {
        const uint32_t fc = k_fc[i];

        c = paged();
        (void)code(CODE, &store);
        c->r[8] = HOLE;
        c->ext.dfc = (uint8_t)fc;
        CHECK_EQ(go(1u), 1u);
        check_frame(ISP, 0x2000u,
                    &(frame_t){.pc = CODE + 4u,
                               .ssw = 0x10u | fc,
                               .wb1s = 0x90u | fc,
                               .fa = HOLE,
                               .wb1a = HOLE,
                               .pd0 = 0x12345678u});
        c = paged();
        (void)code(CODE, &from);
        c->r[8] = HOLE;
        c->ext.sfc = (uint8_t)fc;
        CHECK_EQ(go(1u), 1u);
        check_frame(ISP, 0x2000u,
                    &(frame_t){.pc = CODE, .ssw = 0x150u | fc, .fa = HOLE});
    }
}

/* An operand in two pages that are nowhere near each other. */
static void test_two_pages(void)
{
    static const insn_t k[] = {
        {"move.l (%a0),%d0", 1u, {0x2010u}},
        {"move.w (%a0),%d0", 1u, {0x3010u}},
        {"move.l %d1,(%a0)", 1u, {0x2081u}},
        {"move.w %d1,(%a0)", 1u, {0x3081u}},
    };

    for (unsigned n = 0u; n < sizeof(k) / sizeof(k[0]); n++) {
        const uint32_t size = (n % 2u == 0u) ? 4u : 2u;

        for (uint32_t first = 1u; first < size; first++) {
            m68k_cpu_t *const c = paged();

            put(PAGE(5u), 4u, 0xF001u);
            put(PAGE(6u), 4u, 0x3001u);
            put(0xFFF8u, 4u, 0xA0A1A2A3u);
            put(0xFFFCu, 4u, 0xA4A5A6A7u);
            put(0x3000u, 4u, 0xB0B1B2B3u);
            (void)code(CODE, &k[n]);
            c->r[8] = 0x6000u - first;
            CHECK_EQ(go(1u), 1u);
            CHECK_EQ(c->pc, CODE + 2u);
            for (uint32_t i = 0u; i < 8u; i++) {
                const bool in_first = i >= 8u - first;
                const bool in_second = i < size - first;
                const uint32_t v = 0x12345678u;

                if (n < 2u) {
                    continue;
                }
                CHECK_EQ(get(0xFFF8u + i, 1u),
                         in_first ? (v >> (8u * (size - 1u - (i - (8u - first))))) & 0xFFu
                                  : 0xA0u + i);
                CHECK_EQ(get(0x3000u + i, 1u),
                         in_second ? (v >> (8u * (size - 1u - first - i))) & 0xFFu
                                   : (i < 4u) ? 0xB0u + i : 0u);
            }
            if (n >= 2u) {
                continue;
            }
            for (uint32_t i = 0u; i < size; i++) {
                CHECK_EQ((c->r[0] >> (8u * (size - 1u - i))) & 0xFFu,
                         (i < first) ? 0xA8u - first + i : 0xB0u + i - first);
            }
        }
    }
}

static void every_test(void)
{
    test_times();
    test_times_running();
    test_turned_on();
    test_started_again();
    test_words_in_two_pages();
    test_far_frames();
    test_two_pages();
    test_registers();
    test_reset();
    test_searches();
    test_still();
    test_search_in_rom();
    test_transparent();
    test_flushes();
    test_moving_code();
    test_frames();
    test_lanes();
    test_trace_after();
    test_trace();
    test_odd();
    test_double();
    test_movem_again();
    test_movem_word_absent();
    test_link_over_itself();
    test_rte_formats();
    test_move16();
    test_ten_words();
}

void test_m68040(void)
{
    by_both(every_test);
}
