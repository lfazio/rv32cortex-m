/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68040.c - the MC68040's memory: its memory management unit (its User's
 * Manual, section 3), an access through it, and the frame of one that is
 * refused (8.4.6).
 *
 * Tables of three levels and one format, a page of 4 or 8 KB, two registers
 * that let addresses through for data and two for the program. The program
 * is asked for in its own space by the fetch alone: an operand relative to
 * the pc is data, and so is what MOVES asks of a program's space.
 *
 * The part goes on while a write is on its way. A write that is refused is
 * then no longer the instruction's: it is in the frame, the pc is the next
 * instruction's, and who handles the fault makes it. A read that is refused
 * stops the instruction, which RTE runs again. Between the two, as the part
 * is free to: an instruction with more writes than the frame has room for --
 * MOVEM, MOVEP, a floating-point store -- is run again as well, and so is
 * the MOVE16 whose second line has no page, as the manual has it.
 *
 * What is not here: the caches, and with them the push of a line.
 */

#include "m68k/m68k_cpu.h"

#if M68K_020

#define FC_SUPER_DATA (M68K_FC_SUPER | M68K_FC_DATA)

/* The registers' bits that there are. */
#define ROOT_IMPL 0xFFFFFE00u
#define TC_IMPL (M68040_TC_E | M68040_TC_P)
#define TT_IMPL 0xFFFFE364u
#define MMUSR_IMPL 0xFFFFFFF7u

#define RESIDENT 2u /* of a table's descriptor */
#define PDT 3u      /* a page's type: 0 none, 2 elsewhere */
#define PDT_INDIRECT 2u
/* What MMUSR shows of a page's descriptor beside its address. */
#define PAGE_SHOWN 0x7F0u

/* ------------------------------------------------------------------ */
/* The unit                                                            */
/* ------------------------------------------------------------------ */

/* Whether an access can be told anything but its own address: `mapped`. A
 * register that lets through can refuse a write with no tables at all. */
static void see_mapped(m68k_cpu_t *c)
{
    const m68040_mmu_t *const m = &c->ext.mmu40;
    const uint32_t guards = M68040_TT_E | M68040_PAGE_W;

    c->ext.mapped = (m->tc & M68040_TC_E) != 0u || (m->dtt[0] & guards) == guards ||
                    (m->dtt[1] & guards) == guards;
    m68020_directly(&c->ext);
    m68020_remapped(c);
}

static void see_size(m68k_cpu_t *c)
{
    m68030_mmu_t *const m = &c->ext.mmu;
    const uint8_t shift = ((c->ext.mmu40.tc & M68040_TC_P) != 0u) ? 13u : 12u;

    if (shift != m->shift) { /* what is cached is of other pages */
        m->shift = shift;
        m->offset = (1u << shift) - 1u;
        m68030_mmu_flush(m);
    }
}

void m68040_mmu_start(m68k_cpu_t *c)
{
    c->ext.mmu40 = (m68040_mmu_t){0};
    c->ext.mmu.shift = 0u;
    see_size(c);
    see_mapped(c);
}

void m68040_mmu_reset(m68k_cpu_t *c)
{
    m68040_mmu_t *const m = &c->ext.mmu40;

    m->tc &= (uint16_t)~M68040_TC_E;
    for (uint32_t i = 0u; i < 2u; i++) {
        m->dtt[i] &= ~M68040_TT_E;
        m->itt[i] &= ~M68040_TT_E;
    }
    see_mapped(c);
}

static uint32_t *root_or_status(m68040_mmu_t *m, uint32_t n)
{
    return (n == 0x805u) ? &m->mmusr : (n == 0x806u) ? &m->urp : (n == 0x807u) ? &m->srp : NULL;
}

/* 4 and 5 for the program, 6 and 7 for data. */
static uint32_t *through(m68040_mmu_t *m, uint32_t n)
{
    return (n < 6u) ? &m->itt[n - 4u] : &m->dtt[n - 6u];
}

bool m68040_mmu_get(const m68k_cpu_t *c, uint32_t n, uint32_t *v)
{
    m68040_mmu_t m = c->ext.mmu40;
    const uint32_t *const r = root_or_status(&m, n);

    if (n >= 3u && n <= 7u) {
        *v = (n == 3u) ? m.tc : *through(&m, n);
        return true;
    }
    if (r == NULL) {
        return false;
    }
    *v = *r;
    return true;
}

/* Whether the cache of translations has any of the user's. */
static bool user_cached(const m68k_cpu_t *c)
{
    for (uint32_t i = 0u; i < M68030_ATC_SIZE; i++) {
        const m68030_atc_t *const t = &c->ext.mmu.atc[i];

        if (t->page != M68030_ATC_NONE && (t->fc & 4u) == 0u) {
            return true;
        }
    }
    return false;
}

/* None of them empties the cache of translations (3.7.4). */
bool m68040_mmu_set(m68k_cpu_t *c, uint32_t n, uint32_t v)
{
    m68040_mmu_t *const m = &c->ext.mmu40;
    uint32_t *const r = root_or_status(m, n);

    if (n == 3u) {
        m->tc = (uint16_t)(v & TC_IMPL);
        see_size(c);
    } else if (n >= 4u && n <= 7u) {
        *through(m, n) = v & TT_IMPL;
    } else if (r != NULL) {
        *r = v & ((n == 0x805u) ? MMUSR_IMPL : ROOT_IMPL);
        if (n == 0x805u) {
            return true;
        }
        /* The user's code is what the new root says, but for the pages that
         * are cached still: with none, this is all there is to a switch. */
        if (n == 0x806u && !user_cached(c)) {
            m68020_tables(c, M68K_TABLES_USER, 0u);
            return true;
        }
    } else {
        return false;
    }
    see_mapped(c);
    return true;
}

static bool matches(uint32_t tt, uint32_t addr, uint32_t fc)
{
    const uint32_t super = (fc >> 2) & 1u;

    return (tt & M68040_TT_E) != 0u && (((addr ^ tt) >> 24) & ~(tt >> 16) & 0xFFu) == 0u &&
           ((tt & 0x4000u) != 0u || ((tt >> 13) & 1u) == super);
}

/* The register that lets an address through, the first before the second; 0
 * for none, a register that does having its enable set. */
static uint32_t lets_through(const m68040_mmu_t *m, uint32_t addr, uint32_t fc)
{
    const uint32_t *const tt = ((fc & 3u) == M68K_FC_PROGRAM) ? m->itt : m->dtt;

    return matches(tt[0], addr, fc) ? tt[0] : matches(tt[1], addr, fc) ? tt[1] : 0u;
}

/* A descriptor, with U set in it, and M if `modify`: false when the bus
 * refused either. */
static bool descriptor(m68k_cpu_t *c, uint32_t at, uint32_t *d)
{
    return m68020_phys_read(c, at, 4u, FC_SUPER_DATA, d);
}

static bool used(m68k_cpu_t *c, uint32_t at, uint32_t was, uint32_t now)
{
    return was == now || m68020_phys_write(c, at, 4u, FC_SUPER_DATA, now);
}

/*
 * The search of the tables (3.2): what PTEST says of it, 0 where there was no
 * page. It writes the history of what it goes through: U wherever it goes, M
 * for a write that nothing forbids.
 */
static uint32_t search(m68k_cpu_t *c, uint32_t addr, uint32_t fc, bool write)
{
    const m68040_mmu_t *const m = &c->ext.mmu40;
    const uint32_t offset = c->ext.mmu.offset;
    const uint32_t entries = (offset == 0x1FFFu) ? 32u : 64u;
    const uint32_t index[2] = {addr >> 25, (addr >> 18) & 0x7Fu};
    uint32_t table = ((fc & 4u) != 0u) ? m->srp : m->urp;
    uint32_t guarded = 0u;
    uint32_t at;
    uint32_t d;
    uint32_t now;

    c->ext.mmu.searches++;
    for (uint32_t level = 0u; level < 2u; level++) {
        at = table + 4u * index[level];
        if (!descriptor(c, at, &d)) {
            return M68040_MMUSR_B;
        }
        if ((d & RESIDENT) == 0u) {
            return 0u;
        }
        guarded |= d & M68040_PAGE_W;
        if (!used(c, at, d, d | M68040_PAGE_U)) {
            return M68040_MMUSR_B;
        }
        table = d & ((level == 0u) ? ROOT_IMPL : ~(4u * entries - 1u));
    }
    at = table + 4u * ((addr & 0x3FFFFu) / (offset + 1u));
    if (!descriptor(c, at, &d)) {
        return M68040_MMUSR_B;
    }
    if ((d & PDT) == PDT_INDIRECT) {
        at = d & ~3u;
        if (!descriptor(c, at, &d)) {
            return M68040_MMUSR_B;
        }
        if ((d & PDT) == PDT_INDIRECT) {
            return 0u; /* once is all */
        }
    }
    if ((d & PDT) == 0u) {
        return 0u;
    }
    guarded |= d & M68040_PAGE_W;
    now = d | M68040_PAGE_U;
    if (write && guarded == 0u && ((d & M68040_PAGE_S) == 0u || (fc & 4u) != 0u)) {
        now |= M68040_PAGE_M;
    }
    if (!used(c, at, d, now)) {
        return M68040_MMUSR_B;
    }
    return (now & (~offset | PAGE_SHOWN)) | guarded | M68040_MMUSR_R;
}

/* A descriptor as it is in memory, where it is only memory. */
static bool peek(const m68k_cpu_t *c, uint32_t at, uint32_t *d)
{
    const emu_region_t *const r = emu_bus_find(c->bus, at);

    if (r == NULL || r->host == NULL || r->size < 4u || at - r->base > r->size - 4u) {
        return false;
    }
    *d = emu_bswap(emu_host_ld32((const uint8_t *)r->host + (at - r->base)), 4u);
    return true;
}

bool m68040_still(m68k_cpu_t *c, uint32_t page, bool super, uint32_t phys)
{
    const m68040_mmu_t *const m = &c->ext.mmu40;
    const uint32_t offset = c->ext.mmu.offset;
    const uint32_t entries = (offset == 0x1FFFu) ? 32u : 64u;
    const uint32_t tt =
        lets_through(m, page, super ? M68K_FC_SUPER | M68K_FC_PROGRAM : M68K_FC_PROGRAM);
    const uint32_t root = super ? m->srp : m->urp;
    uint32_t d;

    if (tt != 0u || (m->tc & M68040_TC_E) == 0u) {
        return page == phys;
    }
    if (!peek(c, root + 4u * (page >> 25), &d) || (d & RESIDENT) == 0u ||
        (d & M68040_PAGE_U) == 0u ||
        !peek(c, (d & ROOT_IMPL) + 4u * ((page >> 18) & 0x7Fu), &d) ||
        (d & RESIDENT) == 0u || (d & M68040_PAGE_U) == 0u ||
        !peek(c, (d & ~(4u * entries - 1u)) + 4u * ((page & 0x3FFFFu) / (offset + 1u)), &d) ||
        ((d & PDT) == PDT_INDIRECT && !peek(c, d & ~3u, &d))) {
        return false;
    }
    return (d & 1u) != 0u && (d & M68040_PAGE_U) != 0u &&
           (super || (d & M68040_PAGE_S) == 0u) && (d & ~offset) == phys;
}

static const m68030_atc_t *load(m68k_cpu_t *c, uint32_t addr, uint32_t fc, bool write,
                                uint32_t *status)
{
    const uint32_t page = addr & ~c->ext.mmu.offset;
    m68030_atc_t *const t = m68030_atc_at(&c->ext.mmu, page, fc);
    const uint32_t s = search(c, addr, fc, write);

    t->page = page;
    t->fc = (uint8_t)fc;
    t->phys = s & ~c->ext.mmu.offset;
    t->refused = (s & M68040_MMUSR_R) == 0u || ((s & M68040_PAGE_S) != 0u && (fc & 4u) == 0u);
    t->guarded = (s & M68040_PAGE_W) != 0u;
    t->global = (s & M68040_PAGE_G) != 0u;
    t->modified = (s & M68040_PAGE_M) != 0u;
    *status = s;
    return t;
}

/* The spaces that are neither data's nor the program's: MOVES's own cycles,
 * at physical addresses (table 3-2). */
static bool is_alternate(uint32_t fc)
{
    return (fc & 3u) == 0u || (fc & 3u) == 3u;
}

bool m68040_translate(m68k_cpu_t *c, uint32_t addr, uint32_t fc, bool write, uint32_t *phys)
{
    const m68040_mmu_t *const m = &c->ext.mmu40;
    const uint32_t offset = c->ext.mmu.offset;
    const m68030_atc_t *t;
    uint32_t tt;

    *phys = addr;
    if (!c->ext.mapped || is_alternate(fc)) {
        return true;
    }
    tt = lets_through(m, addr, fc);
    if (tt != 0u) {
        return !write || (tt & M68040_PAGE_W) == 0u;
    }
    if ((m->tc & M68040_TC_E) == 0u) {
        return true;
    }
    t = m68030_atc_at(&c->ext.mmu, addr & ~offset, fc);
    if (t->page != (addr & ~offset) || t->fc != fc ||
        (write && !t->modified && !t->guarded && !t->refused)) {
        uint32_t status;

        t = load(c, addr, fc, write, &status);
    }
    if (t->refused || (write && t->guarded)) {
        return false;
    }
    *phys = t->phys | (addr & offset);
    return true;
}

/* `how`, the instruction's bits 4 and 3: all or one page, and the global
 * ones too or not. DFC says whose, of which its S bit alone is looked at. */
void m68040_pflush(m68k_cpu_t *c, uint32_t how, uint32_t addr)
{
    m68030_mmu_t *const m = &c->ext.mmu;
    const bool all = (how & 2u) != 0u;
    const bool global = (how & 1u) != 0u;

    for (uint32_t i = 0u; i < M68030_ATC_SIZE; i++) {
        m68030_atc_t *const t = &m->atc[i];

        if ((all || (t->page == (addr & ~m->offset) && ((t->fc ^ c->ext.dfc) & 4u) == 0u)) &&
            (global || !t->global)) {
            t->page = M68030_ATC_NONE;
        }
    }
    m68020_tables(c, all ? M68K_TABLES_ANY : M68K_TABLES_PAGE, addr);
}

/* With the unit off, and for a space that is neither data's nor a
 * program's, the manual gives no answer; none is one. */
void m68040_ptest(m68k_cpu_t *c, uint32_t addr, bool write)
{
    m68040_mmu_t *const m = &c->ext.mmu40;
    const uint32_t fc = c->ext.dfc;

    m->mmusr = 0u;
    if (is_alternate(fc)) {
        return;
    }
    if (lets_through(m, addr, fc) != 0u) {
        m->mmusr = M68040_MMUSR_T | M68040_MMUSR_R;
    } else if ((m->tc & M68040_TC_E) != 0u) {
        (void)load(c, addr, fc, write, &m->mmusr);
        m68020_tables(c, M68K_TABLES_PAGE, addr);
    }
}

/* ------------------------------------------------------------------ */
/* An access                                                           */
/* ------------------------------------------------------------------ */

static bool refused(m68k_cpu_t *c, m68020_fault_t f)
{
    c->ext.fault = f;
    return false;
}

/* The bytes of an access that are in its first page. */
static uint32_t in_page(const m68k_cpu_t *c, uint32_t addr, uint32_t size)
{
    const uint32_t offset = c->ext.mmu.offset;
    const uint32_t left = offset + 1u - (addr & offset);

    return (c->ext.mapped && left < size) ? left : size;
}

static uint32_t low_bytes(uint32_t v, uint32_t size)
{
    return v & (0xFFFFFFFFu >> (32u - 8u * size));
}

/* Both pages are asked before a byte moves; the fault is of the whole. */
static bool places(m68k_cpu_t *c, uint32_t addr, uint32_t first, uint32_t rest, uint32_t fc,
                   bool write, uint32_t phys[2], m68020_fault_t *f)
{
    f->atc = true;
    if (!m68040_translate(c, addr, fc, write, &phys[0])) {
        return false;
    }
    f->second = rest != 0u;
    if (rest != 0u && !m68040_translate(c, addr + first, fc, write, &phys[1])) {
        return false;
    }
    f->atc = false;
    f->second = false;
    return true;
}

/* The program's spaces are data's to an instruction. */
static uint32_t space_of(uint32_t fc)
{
    return ((fc & 3u) == M68K_FC_PROGRAM) ? fc - 1u : fc;
}

bool m68040_read(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint32_t fc, bool locked,
                 uint32_t *out)
{
    const uint32_t first = in_page(c, addr, size);
    const uint32_t rest = size - first;
    const uint32_t space = space_of(fc);
    m68020_fault_t f = {
        .kind = M68020_FAULT_DATA,
        .size = (uint8_t)size,
        .fc = (uint8_t)space,
        .locked = locked,
        .addr = addr,
    };
    uint32_t phys[2];
    uint32_t v;
    uint32_t low = 0u;

    if (!places(c, addr, first, rest, space, locked, phys, &f) ||
        !m68020_phys_read(c, phys[0], first, space, &v) ||
        (rest != 0u && !m68020_phys_read(c, phys[1], rest, space, &low))) {
        return refused(c, f);
    }
    *out = (rest != 0u) ? (v << (8u * rest)) | low : v;
    return true;
}

bool m68040_write(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint32_t fc, bool locked,
                  uint32_t val)
{
    const uint32_t first = in_page(c, addr, size);
    const uint32_t rest = size - first;
    const uint32_t space = space_of(fc);
    m68020_fault_t f = {
        .kind = M68020_FAULT_DATA,
        .size = (uint8_t)size,
        .fc = (uint8_t)space,
        .write = true,
        .locked = locked,
        .addr = addr,
        .value = low_bytes(val, size),
    };
    uint32_t phys[2];

    if (!places(c, addr, first, rest, space, true, phys, &f) ||
        !m68020_phys_write(c, phys[0], first, space, low_bytes(val >> (8u * rest), first)) ||
        (rest != 0u && !m68020_phys_write(c, phys[1], rest, space, low_bytes(val, rest)))) {
        return refused(c, f);
    }
    return true;
}

#define LINE 16u

/* Each line begins with the long word its address is in. The one that was
 * read is kept, for the frame of a write that is refused. */
bool m68040_move16(m68k_cpu_t *c, uint32_t from, uint32_t to)
{
    const uint32_t fc = m68k_fc(c, M68K_FC_DATA);
    m68020_fault_t f = {
        .kind = M68020_FAULT_DATA,
        .size = LINE,
        .fc = (uint8_t)fc,
        .addr = from,
        .atc = true,
    };
    uint32_t phys;

    if (!m68040_translate(c, from, fc, false, &phys)) {
        return refused(c, f);
    }
    f.atc = false;
    for (uint32_t i = 0u; i < 4u; i++) {
        const uint32_t at = ((from >> 2) + i) & 3u;

        if (!m68020_phys_read(c, (phys & ~(LINE - 1u)) + 4u * at, 4u, fc, &c->ext.line[at])) {
            return refused(c, f);
        }
    }
    f.write = true;
    f.addr = to;
    f.atc = true;
    if (!m68040_translate(c, to, fc, true, &phys)) {
        return refused(c, f);
    }
    f.atc = false;
    for (uint32_t i = 0u; i < 4u; i++) {
        const uint32_t at = ((to >> 2) + i) & 3u;

        if (!m68020_phys_write(c, (phys & ~(LINE - 1u)) + 4u * at, 4u, fc, c->ext.line[at])) {
            return refused(c, f) || m68040_post(c);
        }
    }
    return true;
}

bool m68040_fetch(m68k_cpu_t *c, uint32_t addr, uint16_t *out)
{
    const uint32_t fc = m68k_fc(c, M68K_FC_PROGRAM);
    m68020_fault_t f = {
        .kind = M68020_FAULT_FETCH,
        .size = 4u, /* it asks for long words, whichever half was wanted */
        .fc = (uint8_t)fc,
        .addr = addr & ~3u,
        .atc = true,
    };
    uint32_t phys;

    if (m68040_translate(c, addr, fc, false, &phys)) {
        f.atc = false;
        c->ext.bus_fc = (uint8_t)fc;
        if (emu_bus_fetch16_be(c->bus, phys & c->ext.addr_mask, out) == EMU_FAULT_NONE) {
            return true;
        }
    }
    return refused(c, f);
}

/* ------------------------------------------------------------------ */
/* The access error                                                    */
/* ------------------------------------------------------------------ */

bool m68040_post(m68k_cpu_t *c)
{
    m68020_t *const e = &c->ext;

    if (e->posted_n == M68040_POSTED_MAX) {
        return false;
    }
    e->posted[e->posted_n++] = e->fault;
    e->fault.kind = M68020_FAULT_NONE;
    e->direct = false; /* so that it is looked at at the end */
    return true;
}

/* SIZE, TT and TM, of the frame's status word and of its write-backs': a
 * long word's size is 0 and a line's 3, which is a MOVE16's and TT 1; TT 2
 * is a space of MOVES's own. */
static uint32_t transfer(const m68020_fault_t *f)
{
    if (f->size == LINE) {
        return (3u << 5) | (1u << 3) | f->fc;
    }
    return ((uint32_t)(f->size & 3u) << 5) | (is_alternate(f->fc) ? 2u << 3 : 0u) | f->fc;
}

/* A write as it stands on the bus, each byte on its own lanes (table 8-5). */
static uint32_t on_the_lanes(const m68020_fault_t *f)
{
    const uint32_t v = (f->size > 4u) ? 0u : f->value << (32u - 8u * f->size);
    const uint32_t by = 8u * (f->addr & 3u);

    return (by == 0u) ? v : (v >> by) | (v << (32u - by));
}

/* The frame in long words, and where in it write-back `slot` has its address
 * and its data; its status is in the low half of long word 3 for the third,
 * and in 4 for the two others. The four long words of a line are at the end. */
#define FRAME_LONGS 15u
#define AT_LINE 11u

static void write_back(uint32_t w[FRAME_LONGS], uint32_t slot, const m68020_fault_t *f)
{
    const uint32_t status = M68040_WB_V | transfer(f);

    w[(slot == 3u) ? 3 : 4] |= (slot == 2u) ? status << 16 : status;
    w[12u - 2u * slot] = f->addr;
    w[13u - 2u * slot] = (slot == 1u) ? on_the_lanes(f) : f->value;
}

static void take(m68k_cpu_t *c, uint32_t pc, uint32_t continuation, uint32_t ea)
{
    m68020_t *const e = &c->ext;
    const uint32_t posted = e->posted_n;
    const m68020_fault_t f = (posted != 0u) ? e->posted[0] : e->fault;
    const uint32_t sr = m68k_get_sr(c);
    const uint32_t ssw = continuation | (f.second ? M68040_SSW_MA : 0u) |
                         (f.atc ? M68040_SSW_ATC : 0u) | (f.locked ? M68040_SSW_LK : 0u) |
                         (f.write ? 0u : M68040_SSW_RW) | transfer(&f);
    uint32_t w[FRAME_LONGS] = {
        (sr << 16) | (pc >> 16),
        (pc << 16) | (M68040_FRAME_ACCESS << 12) | (4u * M68K_VEC_BUS_ERROR),
        ea,
        ssw << 16,
        0u,
        f.addr,
    };
    uint32_t sp;
    uint32_t to = 0u;
    bool ok = true;

    if (posted != 0u) {
        /* what nobody answered had left the unit; what had no translation is
         * a step behind it, and a second one behind the first */
        for (uint32_t i = 0u; i < posted; i++) {
            write_back(w, (f.atc ? 2u : 1u) + i, &e->posted[i]);
        }
    } else if (f.write && f.size == LINE) {
        write_back(w, 2u, &f); /* valid, and not to be made: table 8-6 */
    }
    if (f.write && f.size == LINE) {
        for (uint32_t i = 0u; i < 4u; i++) {
            w[AT_LINE + i] = e->line[i];
        }
    }
    e->posted_n = 0u;
    e->redo = (m68020_redo_t){0};
    c->exc_group = 0u;
    m68k_set_sys(c, (c->sr_sys | M68K_SR_S) & ~(M68020_SR_T1 | M68020_SR_T0));
    sp = c->r[M68K_SP] - 4u * FRAME_LONGS;
    for (uint32_t i = FRAME_LONGS; i != 0u && ok; i--) {
        ok = m68040_write(c, sp + 4u * (i - 1u), 4u, FC_SUPER_DATA, false, w[i - 1u]);
    }
    if (ok && m68040_read(c, e->vbr + 4u * M68K_VEC_BUS_ERROR, 4u, FC_SUPER_DATA, false, &to) &&
        (to & 1u) == 0u) {
        c->r[M68K_SP] = sp;
        c->pc = to;
        e->flow = true;
        e->fault.kind = M68020_FAULT_NONE;
        return;
    }
    c->state = EMU_STATE_HALTED;
    c->attn.why.state = 1u;
    c->halt_why = "an access error while taking one";
    c->halt_pc = pc;
}

/* The clock periods from the fault to the handler's first instruction, about
 * what the manual gives the other exceptions. */
#define FAULT_CYCLES 28u

void m68040_take_fault(m68k_cpu_t *c, uint32_t pc)
{
    m68020_t *const e = &c->ext;

    e->posted_n = 0u; /* it is run again, and writes again */
    if (e->fault.kind == (uint8_t)M68020_FAULT_ODD) {
        const uint32_t to = e->fault.addr & ~1u;

        e->redo = (m68020_redo_t){0};
        e->fault.kind = M68020_FAULT_NONE;
        c->exc_group = 0u;
        if (!m68020_exception(c, M68K_VEC_ADDRESS_ERROR, pc, M68020_FRAME_SIX, to)) {
            c->state = EMU_STATE_HALTED;
            c->attn.why.state = 1u;
            c->halt_why = "an access or address error while taking one";
            c->halt_pc = pc;
        }
        return;
    }
    m68k_spend(c, FAULT_CYCLES);
    /* a MOVEM goes on from the address it had worked out */
    if (e->redo.moved != 0u) {
        take(c, pc, M68040_SSW_CM, e->redo.ea);
    } else {
        take(c, pc, 0u, 0u);
    }
}

void m68040_take_late(m68k_cpu_t *c, uint32_t insn_pc, bool traced)
{
    m68k_spend(c, FAULT_CYCLES);
    take(c, c->pc, traced ? M68040_SSW_CT : 0u, traced ? insn_pc : 0u);
}

#endif /* M68K_020 */
