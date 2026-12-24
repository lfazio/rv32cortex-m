/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_code.c - the words translated code was made from, and the pages it
 * may reach. m68k_code.h says why.
 */

#include "m68k/m68k_code.h"

#include "m68k/m68k_cpu.h"
#include "m68k/m68k_ir.h"

#include <string.h>

#if EMU_HAVE_JIT

/*
 * A bit for each LINE bytes of SPAN. On a host that is every word of the
 * bus's 16 MB, a megabyte of which only what is touched exists. On a board
 * it is less than the address space, and two addresses can share a bit:
 * the store that hits for the other's sake costs a translation, not a
 * wrong answer.
 */
#if M68K_DTLB
#define M68K_CODE_LINE_SHIFT 1u
#define M68K_CODE_SPAN_SHIFT 24u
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
static uint8_t g_page[PAGES]; /* whether any of a page's is set */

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

static uint32_t page_of(uint32_t a)
{
    return (a >> PAGE_SHIFT) & (PAGES - 1u);
}

static bool marked(uint32_t line)
{
    return ((g_line[line / 32u] >> (line % 32u)) & 1u) != 0u;
}

static void clear_page(uint32_t page)
{
    if (g_page[page] != 0u) {
        g_page[page] = 0u;
        memset(&g_line[page * (LINES_A_PAGE / 32u)], 0, LINES_A_PAGE / 8u);
    }
}

void m68k_code_forget(m68k_cpu_t *c)
{
    for (uint32_t p = 0u; p < PAGES; p++) {
        clear_page(p);
    }
    memset(g_often, 0, sizeof(g_often));
#if M68K_DTLB
    for (uint32_t i = 0u; i < M68K_DTLB_ENTRIES; i++) {
        c->code.dtlb[i].read = EMU_DTLB_NONE;
        c->code.dtlb[i].write = EMU_DTLB_NONE;
    }
#endif
    c->code.on = false;
    c->code.hit = false;
    c->code.in_ram = false;
    c->code.guard = 0u;
    c->code.epoch = c->bus->epoch;
    c->jit_gen++;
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

/*
 * The largest RAM a 68000 can address, as one window. What is past its 24
 * bits is some other core's, and there may be more of that than of the
 * guest's own: the host runner's picture is 3 MB, and for a while it was
 * the window, with every access to RAM a call.
 */
static bool ram_window(const m68k_cpu_t *c, emu_ir_fastmem_t *out)
{
    const emu_region_t *best = NULL;

    for (uint32_t i = 0u; i < c->bus->count; i++) {
        const emu_region_t *const r = &c->bus->regions[i];

        if (r->kind == (uint8_t)EMU_MEM_RAM && r->host != NULL &&
            r->widths == EMU_WANY && r->base <= M68K_ADDR_MASK &&
            r->size - 1u <= M68K_ADDR_MASK - r->base &&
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

void m68k_code_window(m68k_cpu_t *c, emu_ir_block_t *b)
{
#if M68K_DTLB
    if (c->code.in_ram) {
        b->has_dtlb = true;
        b->dtlb.table_offset = (uint32_t)offsetof(m68k_cpu_t, code.dtlb);
        b->dtlb.index_mask = M68K_DTLB_ENTRIES - 1u;
        b->dtlb.store_guard_offset = EMU_IR_NO_GUARD;
        return;
    }
#endif
    b->has_fast = ram_window(c, &b->fast);
    if (b->has_fast && c->code.in_ram) {
        b->fast.store_guard_offset = (uint32_t)offsetof(m68k_cpu_t, code.guard);
    }
}

#if M68K_DTLB
/*
 * The entry for a page is at its number's low eight bits whatever is in
 * the top byte of the address, which the bus does not have and the tag
 * does: a program that keeps something there has an entry of its own for
 * the same page, in the same place.
 */
static void unreach(m68k_cpu_t *c, uint32_t page)
{
    c->code.dtlb[page & (M68K_DTLB_ENTRIES - 1u)].write = EMU_DTLB_NONE;
}

/*
 * **An entry is a promise for two bytes more than its page**: a long word
 * has to be even and no more, so one can start in a page's last two bytes
 * and end in the next page. So there is none for the last page of a
 * region, and none to write where the next page begins with code.
 */
void m68k_code_reach(m68k_cpu_t *c, uint32_t addr, const emu_region_t *r)
{
    const uint32_t vpn = addr >> PAGE_SHIFT;
    const uint32_t at = (addr & M68K_ADDR_MASK) & ~M68K_DTLB_PAGE_MASK;
    const uint32_t page = at >> PAGE_SHIFT;
    emu_dtlb_entry_t *const e = &c->code.dtlb[vpn & (M68K_DTLB_ENTRIES - 1u)];

    if (r == NULL || at < r->base || r->size < PAGE_BYTES + 2u ||
        at - r->base > r->size - (PAGE_BYTES + 2u)) {
        return;
    }
    e->read = vpn; /* m68k_code_plain asked whether it can be */
    e->write =
        (r->kind == (uint8_t)EMU_MEM_RAM && (r->perm & EMU_PERM_W) != 0u &&
         g_page[page] == 0u && !marked(line_of(at + PAGE_BYTES)))
            ? vpn
            : EMU_DTLB_NONE;
    e->addend = (uintptr_t)r->host + (at - r->base) -
                (uintptr_t)(addr & ~M68K_DTLB_PAGE_MASK);
}
#else
void m68k_code_reach(m68k_cpu_t *c, uint32_t addr, const emu_region_t *r)
{
    (void)c;
    (void)addr;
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

void m68k_code_mark(m68k_cpu_t *c, uint32_t lo, uint32_t hi)
{
    c->code.on = true;
    for (uint32_t a = line_start(lo); a < hi; a += 1u << M68K_CODE_LINE_SHIFT) {
        const uint32_t line = line_of(a);

        if (marked(line)) {
            continue;
        }
        g_line[line / 32u] |= 1u << (line % 32u);
#if M68K_DTLB
        if (g_page[page_of(a)] == 0u) {
            unreach(c, a >> PAGE_SHIFT);
        }
        if ((a & M68K_DTLB_PAGE_MASK) == 0u) {
            unreach(c, (a >> PAGE_SHIFT) - 1u); /* its last long */
        }
#endif
        g_page[page_of(a)] = 1u;
    }
}

bool m68k_code_at(const m68k_cpu_t *c, uint32_t a, uint32_t size)
{
    const uint32_t last = (a + size - 1u) >> M68K_CODE_LINE_SHIFT;

    if (!c->code.on) {
        return false;
    }
    for (uint32_t l = a >> M68K_CODE_LINE_SHIFT; l <= last; l++) {
        if (marked(l & (LINES - 1u))) {
            return true;
        }
    }
    return false;
}

EMU_NOINLINE void m68k_code_wrote(m68k_cpu_t *c, uint32_t a, uint32_t size)
{
    a &= M68K_ADDR_MASK;
    if (!m68k_code_at(c, a, size)) {
        return;
    }
    c->code.hit = true;
    for (uint32_t l = line_start(a); l < a + size;
         l += 1u << M68K_CODE_LINE_SHIFT) {
        if (marked(line_of(l))) {
            const uint32_t k = slot_of(l);

            if (g_often[k].at != l) {
                g_often[k].at = l;
                g_often[k].n = 0u;
            }
            g_often[k].n++;
        }
    }
    /* What was made of those pages goes, and their marks with it. */
    m68k_jit_invalidate_range(a & ~M68K_DTLB_PAGE_MASK,
                              (a + size - 1u) | M68K_DTLB_PAGE_MASK);
    for (uint32_t p = a >> PAGE_SHIFT; p <= (a + size - 1u) >> PAGE_SHIFT;
         p++) {
        clear_page(p & (PAGES - 1u));
    }
}

uint32_t m68k_code_restless(uint32_t pc, uint32_t words)
{
    uint32_t which = 0u;

    for (uint32_t i = 0u; i < words; i++) {
        const uint32_t l = line_start(pc + 2u * i);
        const uint32_t k = slot_of(l);

        if (g_often[k].at == l && g_often[k].n >= RESTLESS_AT) {
            which |= 1u << i;
        }
    }
    return which;
}

#endif /* EMU_HAVE_JIT */
