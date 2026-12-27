/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_code.c - the words translated code was made from, and the pages it
 * may reach. m68k_code.h says why.
 */

#include "m68k/m68k_code.h"

#include "emu/emu_jit.h"
#include "m68k/m68k_cpu.h"
#include "m68k/m68k_ir.h"

#include <string.h>

#if EMU_HAVE_JIT

/*
 * A bit for each LINE bytes of SPAN. On a host that is every word of a
 * 68000's 16 MB, a megabyte of which only what is touched exists. On a board,
 * and with 32 bits of address, it is less than there is, and two pages can
 * share their bits: so beside them is which page's they are.
 */
#if M68K_DTLB
#define M68K_CODE_LINE_SHIFT 1u
#define M68K_CODE_SPAN_SHIFT (M68K_020 ? 26u : 24u)
#else
#define M68K_CODE_LINE_SHIFT 4u
#define M68K_CODE_SPAN_SHIFT 18u
#endif

#define PAGE_SHIFT EMU_DTLB_PAGE_SHIFT
#define PAGE_BYTES (1u << PAGE_SHIFT)
#define PAGES (1u << (M68K_CODE_SPAN_SHIFT - PAGE_SHIFT))
#define LINES (1u << (M68K_CODE_SPAN_SHIFT - M68K_CODE_LINE_SHIFT))
#define LINES_A_PAGE (PAGE_BYTES >> M68K_CODE_LINE_SHIFT)

static uint32_t g_line[LINES / 32u];

/* The number of a page, plus one: 0 is none, and MANY is of more than one. */
#if M68K_020
typedef uint32_t page_t;
#else
typedef uint16_t page_t;
#endif
#define MANY ((page_t)~(page_t)0u)

/* Whose bits are set there, and where in the program's addresses that was
 * translated -- which is the same to a 68000. */
static page_t g_page[PAGES];
#if M68K_020
static page_t g_from[PAGES];
#endif

/*
 * How often a line was written over: the ones that matter are a handful,
 * hit once a turn of some loop. By the line and not the word, because it
 * is the line that is marked: its other words would go on being hit.
 */
#define RESTLESS_SLOTS 64u
#define RESTLESS_AT 4u
static struct {
    uint32_t at;
    uint32_t n;
} g_often[RESTLESS_SLOTS];

static uint32_t slot_of(uint32_t at)
{
    return (at * 0x9E3779B1u) >> 26; /* the top six bits: 64 slots */
}

static uint32_t line_start(uint32_t a)
{
    return a & ~((1u << M68K_CODE_LINE_SHIFT) - 1u);
}

static uint32_t line_of(uint32_t a)
{
    return (a >> M68K_CODE_LINE_SHIFT) & (LINES - 1u);
}

static uint32_t slot_of_page(uint32_t page)
{
    return page & (PAGES - 1u);
}

/* Whether any of a page's is set, or may be. */
static bool has_code(uint32_t page)
{
    const page_t of = g_page[slot_of_page(page)];

    return of == (page_t)(page + 1u) || of == MANY;
}

static bool marked(uint32_t a)
{
    const uint32_t line = line_of(a);

    return ((g_line[line / 32u] >> (line % 32u)) & 1u) != 0u && has_code(a >> PAGE_SHIFT);
}

static void clear_page(uint32_t slot)
{
    if (g_page[slot] != 0u) {
        g_page[slot] = 0u;
#if M68K_020
        g_from[slot] = 0u;
#endif
        memset(&g_line[slot * (LINES_A_PAGE / 32u)], 0, LINES_A_PAGE / 8u);
    }
}

#if M68K_020
/*
 * The pages that blocks were made of, and where they were: a 68040's, whose
 * tables say so and may say otherwise after the next PFLUSH. As a rule they do
 * not: of 5,993 times that a Linux says so, from its start to the end of a few
 * programs, 9 had moved any.
 */
#define FROM_MOST (M68K_DTLB ? 2048u : 64u)
static struct {
    uint32_t page;
    uint32_t space; /* m68k_code_space's */
    uint32_t phys;
} g_code[FROM_MOST];
static uint32_t g_codes;
static bool g_none; /* one was asked for where there was no page */
#endif

/* Every block, and the marks that were for them. */
static void discard(m68k_cpu_t *c)
{
    if (c->code.on) {
        for (uint32_t s = 0u; s < PAGES; s++) {
            clear_page(s);
        }
        c->code.on = false;
    }
#if M68K_020
    g_codes = 0u;
    g_none = false;
#endif
    c->jit_gen++;
}

static void reach_none_of(m68k_cpu_t *c, uint32_t table)
{
#if M68K_DTLB
    for (uint32_t i = 0u; i < M68K_DTLB_ENTRIES; i++) {
        c->code.dtlb[table][i].read = EMU_DTLB_NONE;
        c->code.dtlb[table][i].write = EMU_DTLB_NONE;
    }
#else
    (void)c;
    (void)table;
#endif
}

static void reach_nothing(m68k_cpu_t *c)
{
    for (uint32_t t = 0u; t < M68K_DTLB_TABLES; t++) {
        reach_none_of(c, t);
    }
}

#if M68K_020
void m68k_code_remapped(m68k_cpu_t *c)
{
    reach_nothing(c);
    discard(c);
}

uint32_t m68k_code_space(const m68k_cpu_t *c)
{
    if (!m68k_is_later(c)) {
        return 0u;
    }
    if ((c->sr_sys & M68K_SR_S) != 0u) {
        return 1u;
    }
    return (c->ext.model == (uint8_t)M68K_MODEL_68040) ? c->ext.mmu40.urp : 0u;
}

void m68k_code_from(m68k_cpu_t *c, uint32_t pc, uint32_t phys)
{
    const uint32_t offset = c->ext.mmu.offset;
    const uint32_t space = m68k_code_space(c);
    const uint32_t page = pc & ~offset;

    if (!c->ext.mapped || c->ext.model != (uint8_t)M68K_MODEL_68040) {
        return; /* what is said of it is said of all: m68k_code_remapped */
    }
    phys &= ~offset;
    for (uint32_t i = g_codes; i-- != 0u;) {
        if (g_code[i].page == page && g_code[i].space == space) {
            if (g_code[i].phys == phys) {
                return;
            }
            discard(c); /* moved, and nothing said */
            break;
        }
    }
    if (g_codes == FROM_MOST) {
        discard(c);
    }
    g_code[g_codes].page = page;
    g_code[g_codes].space = space;
    g_code[g_codes].phys = phys;
    g_codes++;
}

void m68k_code_none(void)
{
    g_none = true;
}

/* An entry is what a page's address was found to be. */
static void reach_not(m68k_cpu_t *c, uint32_t page, uint32_t bytes)
{
#if M68K_DTLB
    for (uint32_t vpn = page >> PAGE_SHIFT; vpn <= (page + bytes - 1u) >> PAGE_SHIFT; vpn++) {
        for (uint32_t t = 0u; t < M68K_DTLB_TABLES; t++) {
            emu_dtlb_entry_t *const e = &c->code.dtlb[t][vpn & (M68K_DTLB_ENTRIES - 1u)];

            e->read = EMU_DTLB_NONE;
            e->write = EMU_DTLB_NONE;
        }
    }
#else
    (void)c;
    (void)page;
    (void)bytes;
#endif
}

void m68k_code_tables(m68k_cpu_t *c, m68k_tables_t what, uint32_t page)
{
    const uint32_t offset = c->ext.mmu.offset;
    const uint32_t user = c->ext.mmu40.urp;
    bool there = false;

    page &= ~offset;
    if (what == M68K_TABLES_PAGE) {
        reach_not(c, page, offset + 1u);
    } else {
        reach_none_of(c, 0u);
        if (what == M68K_TABLES_ANY && M68K_DTLB_TABLES > 1u) {
            reach_none_of(c, 1u);
        }
    }
    m68k_ir_count_tables(false);
    /* those of a root that is not the user's now are looked at when it is */
    for (uint32_t i = 0u; i < g_codes; i++) {
        const uint32_t space = g_code[i].space;

        if ((space != user && (space != 1u || what == M68K_TABLES_USER)) ||
            (what == M68K_TABLES_PAGE && g_code[i].page != page)) {
            continue;
        }
        there = true;
        if (!m68040_still(c, g_code[i].page, space == 1u, g_code[i].phys)) {
            m68k_ir_count_tables(true);
            discard(c);
            return;
        }
    }
    /* there may be a page now where there was none */
    if (what != M68K_TABLES_PAGE) {
        if (g_none) {
            g_none = false;
            emu_jit_retry_refused();
        }
    } else if (!there) {
        m68k_jit_invalidate_range(page, page | offset);
    }
}
#endif

void m68k_code_forget(m68k_cpu_t *c)
{
    c->code.on = true; /* whoever's the marks are: all of them */
    reach_nothing(c);
    discard(c);
    memset(g_often, 0, sizeof(g_often));
    c->code.hit = false;
    c->code.in_ram = false;
    c->code.guard = 0u;
    c->code.epoch = c->bus->epoch;
}

uint8_t *m68k_code_plain(m68k_cpu_t *c, uint32_t a, uint32_t size, bool store,
                         const emu_region_t **region)
{
    const emu_region_t *r;

    if (a - c->super_base < c->super_size &&
        c->super_size - (a - c->super_base) >= size &&
        (c->sr_sys & M68K_SR_S) != 0u) {
        return c->super_host + (a - c->super_base);
    }
    r = emu_bus_find(c->bus, a);
    if (r == NULL || r->host == NULL || r->size < size ||
        a - r->base > r->size - size ||
        !(r->kind == (uint8_t)EMU_MEM_RAM ||
          (r->kind == (uint8_t)EMU_MEM_ROM && !store)) ||
        (r->perm & (store ? EMU_PERM_W : EMU_PERM_R)) == 0u ||
        r->widths != EMU_WANY) {
        return NULL;
    }
    *region = r;
    return (uint8_t *)r->host + (a - r->base);
}

/* ------------------------------------------------------------------ */
/* What a block may reach                                              */
/* ------------------------------------------------------------------ */

#if M68K_020
#define ADDR_MASK(c) (m68k_is_later(c) ? (c)->ext.addr_mask : M68K_ADDR_MASK)
#define MAPPED(c) ((c)->ext.mapped)
#else
#define ADDR_MASK(c) ((void)(c), M68K_ADDR_MASK)
#define MAPPED(c) ((void)(c), false)
#endif

/*
 * The largest RAM the core can address, as one window. What is past the 24
 * bits of a 68000 is some other core's, and there may be more of that than of
 * the guest's own: the host runner's picture is 3 MB, and for a while it was
 * the window, with every access to RAM a call.
 */
static bool ram_window(const m68k_cpu_t *c, emu_ir_fastmem_t *out)
{
    const uint32_t top = ADDR_MASK(c);
    const emu_region_t *best = NULL;

    for (uint32_t i = 0u; i < c->bus->count; i++) {
        const emu_region_t *const r = &c->bus->regions[i];

        if (r->kind == (uint8_t)EMU_MEM_RAM && r->host != NULL &&
            r->widths == EMU_WANY && r->base <= top && r->size - 1u <= top - r->base &&
            (r->perm & (EMU_PERM_R | EMU_PERM_W)) ==
                (EMU_PERM_R | EMU_PERM_W) &&
            r->size >= 4u && (best == NULL || r->size > best->size)) {
            best = r;
        }
    }
    if (best == NULL) {
        return false;
    }
    out->base = best->base;
    out->size = best->size;
    out->host = best->host;
    out->store_guard_offset = EMU_IR_NO_GUARD;
    return true;
}

#if M68K_DTLB
/* The user's pages, or the supervisor's. */
static uint32_t table_of(const m68k_cpu_t *c)
{
    return (m68k_is_later(c) && (c->sr_sys & M68K_SR_S) != 0u) ? 1u : 0u;
}
#endif

void m68k_code_window(m68k_cpu_t *c, emu_ir_block_t *b)
{
#if M68K_DTLB
    if (c->code.in_ram || MAPPED(c)) {
        b->has_dtlb = true;
        b->dtlb.table_offset =
            (uint32_t)(offsetof(m68k_cpu_t, code.dtlb) +
                       table_of(c) * M68K_DTLB_ENTRIES * sizeof(emu_dtlb_entry_t));
        b->dtlb.index_mask = M68K_DTLB_ENTRIES - 1u;
        b->dtlb.store_guard_offset = EMU_IR_NO_GUARD;
        b->dtlb.within = MAPPED(c);
        return;
    }
#endif
    if (MAPPED(c)) {
        return; /* no window is where it was */
    }
    b->has_fast = ram_window(c, &b->fast);
    if (b->has_fast && c->code.in_ram) {
        b->fast.store_guard_offset = (uint32_t)offsetof(m68k_cpu_t, code.guard);
    }
}

#if M68K_DTLB
/*
 * No block may write to a page by itself any more. The 68000's entry for one
 * is at its number's low eight bits whatever is in the top byte of the
 * address, which the bus does not have and the tag does: a program that keeps
 * something there has an entry of its own for the same page, in the same
 * place. A later part's can be anywhere, and is known by where it goes.
 */
static void unreach(m68k_cpu_t *c, uint32_t page)
{
    const emu_region_t *r;
    uintptr_t host;

    if (!m68k_is_later(c)) {
        c->code.dtlb[0][page & (M68K_DTLB_ENTRIES - 1u)].write = EMU_DTLB_NONE;
        return;
    }
    r = emu_bus_find(c->bus, page << PAGE_SHIFT);
    if (r == NULL || r->host == NULL) {
        return;
    }
    host = (uintptr_t)r->host + ((page << PAGE_SHIFT) - r->base);
    for (uint32_t t = 0u; t < M68K_DTLB_TABLES; t++) {
        for (uint32_t i = 0u; i < M68K_DTLB_ENTRIES; i++) {
            emu_dtlb_entry_t *const e = &c->code.dtlb[t][i];

            if (e->write != EMU_DTLB_NONE &&
                (uintptr_t)(e->write << PAGE_SHIFT) + e->addend == host) {
                e->write = EMU_DTLB_NONE;
            }
        }
    }
}

/*
 * **An entry is a promise for two bytes more than its page**: a long word
 * has to be even and no more, so one can start in a page's last two bytes
 * and end in the next page. So there is none for the last page of a
 * region, and none to write where the next page begins with code.
 *
 * With a memory management unit on, the next page is somewhere else and the
 * promise cannot be made; a block's own test keeps the two bytes inside
 * (emu_ir_dtlb_t::within), and an entry is for what is one page to the unit
 * too. One that lets a block write is made by a write alone, which has been
 * allowed and has set the page's M.
 */
uint8_t *m68k_code_reached(const m68k_cpu_t *c, uint32_t addr, uint32_t bytes, bool store)
{
    const uint32_t vpn = addr >> PAGE_SHIFT;
    const emu_dtlb_entry_t *const e =
        &c->code.dtlb[table_of(c)][vpn & (M68K_DTLB_ENTRIES - 1u)];

    if ((store ? e->write : e->read) != vpn ||
        PAGE_BYTES - (addr & M68K_DTLB_PAGE_MASK) < bytes) {
        return NULL;
    }
    return (uint8_t *)(e->addend + (uintptr_t)addr);
}

void m68k_code_reach(m68k_cpu_t *c, uint32_t addr, uint32_t phys, bool store,
                     const emu_region_t *r)
{
    const uint32_t vpn = addr >> PAGE_SHIFT;
    const uint32_t at = phys & ~M68K_DTLB_PAGE_MASK;
    const uint32_t bytes = PAGE_BYTES + (MAPPED(c) ? 0u : 2u);
    emu_dtlb_entry_t *const e = &c->code.dtlb[table_of(c)][vpn & (M68K_DTLB_ENTRIES - 1u)];
    const bool wrote = store || !MAPPED(c) || (e->read == vpn && e->write == vpn);

    if (r == NULL || at < r->base || r->size < bytes || at - r->base > r->size - bytes) {
        return;
    }
#if M68K_020
    if (MAPPED(c) && c->ext.mmu.offset < PAGE_BYTES - 1u) {
        return;
    }
#endif
    e->read = vpn; /* m68k_code_plain asked whether it can be */
    e->write = (wrote && r->kind == (uint8_t)EMU_MEM_RAM && (r->perm & EMU_PERM_W) != 0u &&
                !has_code(at >> PAGE_SHIFT) && (MAPPED(c) || !marked(at + PAGE_BYTES)))
                   ? vpn
                   : EMU_DTLB_NONE;
    e->addend = (uintptr_t)r->host + (at - r->base) -
                (uintptr_t)(addr & ~M68K_DTLB_PAGE_MASK);
}
#else
uint8_t *m68k_code_reached(const m68k_cpu_t *c, uint32_t addr, uint32_t bytes, bool store)
{
    (void)c;
    (void)addr;
    (void)bytes;
    (void)store;
    return NULL;
}

void m68k_code_reach(m68k_cpu_t *c, uint32_t addr, uint32_t phys, bool store,
                     const emu_region_t *r)
{
    (void)c;
    (void)addr;
    (void)phys;
    (void)store;
    (void)r;
}
#endif

/* ------------------------------------------------------------------ */
/* The marks                                                           */
/* ------------------------------------------------------------------ */

void m68k_code_in_ram(m68k_cpu_t *c)
{
    if (!c->code.in_ram) {
        c->code.in_ram = true;
        c->code.guard = 1u;
        c->jit_gen++; /* the blocks there are store anywhere in it */
    }
}

/* One more page for a place, or the one that is there. */
static page_t with(page_t was, uint32_t page)
{
    const page_t one = (page_t)(page + 1u);

    return (was == 0u || was == one) ? one : MANY;
}

void m68k_code_mark(m68k_cpu_t *c, uint32_t lo, uint32_t hi, uint32_t pc)
{
    c->code.on = true;
    for (uint32_t a = line_start(lo); a < hi; a += 1u << M68K_CODE_LINE_SHIFT) {
        const uint32_t line = line_of(a);
        const uint32_t page = a >> PAGE_SHIFT;
        const uint32_t slot = slot_of_page(page);

#if M68K_020
        g_from[slot] = with(g_from[slot], (pc + (a - lo)) >> PAGE_SHIFT);
#endif
        if (g_page[slot] == (page_t)(page + 1u) &&
            ((g_line[line / 32u] >> (line % 32u)) & 1u) != 0u) {
            continue;
        }
#if M68K_DTLB
        if (g_page[slot] != (page_t)(page + 1u)) {
            unreach(c, page);
        }
        if ((a & M68K_DTLB_PAGE_MASK) == 0u) {
            unreach(c, page - 1u); /* its last long */
        }
#endif
        g_line[line / 32u] |= 1u << (line % 32u);
        g_page[slot] = with(g_page[slot], page);
    }
    (void)pc;
}

bool m68k_code_at(const m68k_cpu_t *c, uint32_t a, uint32_t size)
{
    if (!c->code.on) {
        return false;
    }
    for (uint32_t l = line_start(a); l < a + size; l += 1u << M68K_CODE_LINE_SHIFT) {
        if (marked(l)) {
            return true;
        }
    }
    return false;
}

EMU_NOINLINE void m68k_code_wrote(m68k_cpu_t *c, uint32_t a, uint32_t size)
{
    a &= ADDR_MASK(c);
    if (!m68k_code_at(c, a, size)) {
        return;
    }
    c->code.hit = true;
    for (uint32_t l = line_start(a); l < a + size;
         l += 1u << M68K_CODE_LINE_SHIFT) {
        if (marked(l)) {
            const uint32_t k = slot_of(l);

            if (g_often[k].at != l) {
                g_often[k].at = l;
                g_often[k].n = 0u;
            }
            g_often[k].n++;
        }
    }
    /* What was made of those pages goes, and their marks with it. */
    for (uint32_t p = a >> PAGE_SHIFT; p <= (a + size - 1u) >> PAGE_SHIFT;
         p++) {
        const uint32_t slot = slot_of_page(p);
        uint32_t from = p;

        if (!has_code(p)) {
            continue;
        }
#if M68K_020
        from = (g_from[slot] == MANY) ? UINT32_MAX : g_from[slot] - 1u;
#endif
        if (g_page[slot] == MANY || from == UINT32_MAX) {
            discard(c); /* there is no saying where they are */
            return;
        }
        m68k_jit_invalidate_range(from << PAGE_SHIFT,
                                  (from << PAGE_SHIFT) | M68K_DTLB_PAGE_MASK);
        clear_page(slot);
    }
}

uint32_t m68k_code_restless(uint32_t at, uint32_t words)
{
    uint32_t which = 0u;

    for (uint32_t i = 0u; i < words; i++) {
        const uint32_t l = line_start(at + 2u * i);
        const uint32_t k = slot_of(l);

        if (g_often[k].at == l && g_often[k].n >= RESTLESS_AT) {
            which |= 1u << i;
        }
    }
    return which;
}

#endif /* EMU_HAVE_JIT */
