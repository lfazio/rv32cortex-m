/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68030_mmu.c - the MC68030's memory management unit (its User's Manual,
 * section 9): the two transparent registers, the translation cache, the
 * search of the tables, and the four instructions.
 *
 * A table is read and its history written through the bus, at physical
 * addresses. What is not here: cache inhibition, there being no cache.
 */

#include "m68k/m68k_cpu.h"

#if M68K_020

#define DT_INVALID 0u
#define DT_PAGE 1u
#define DT_SHORT 2u
#define DT_LONG 3u

/* A descriptor's first long word, of either format. */
#define DESC_WP 0x004u
#define DESC_U 0x008u
#define DESC_M 0x010u
#define DESC_S 0x100u /* the long format's */

#define MMUSR_IMPL 0xEE47u
#define TC_IMPL 0x83FFFFFFu
#define TT_IMPL 0xFFFF8777u
#define TT_E 0x8000u
#define TT_READ 0x0200u
#define TT_RWM 0x0100u
#define ROOT_HIGH 0xFFFF0003u

void m68030_mmu_flush(m68030_mmu_t *m)
{
    for (uint32_t i = 0u; i < M68030_ATC_SIZE; i++) {
        m->atc[i].page = M68030_ATC_NONE;
    }
}

static void moved(m68k_cpu_t *c)
{
    m68020_remapped(c);
}

void m68030_mmu_reset(m68k_cpu_t *c)
{
    m68030_mmu_t *const m = &c->ext.mmu;

    m->tc &= ~M68030_TC_E;
    m->tt0 &= ~TT_E;
    m->tt1 &= ~TT_E;
    m->shift = 8u;
    m->offset = 0xFFu;
    c->ext.mapped = false;
    m68020_directly(&c->ext);
    m68030_mmu_flush(m);
    moved(c);
}

/* ------------------------------------------------------------------ */
/* Transparent translation                                             */
/* ------------------------------------------------------------------ */

static bool transparent(uint32_t tt, uint32_t addr, uint32_t fc, bool write, bool locked)
{
    if ((tt & TT_E) == 0u ||
        (((addr ^ tt) >> 24) & ~(tt >> 16) & 0xFFu) != 0u ||
        ((fc ^ (tt >> 4)) & ~tt & 7u) != 0u) {
        return false;
    }
    return (tt & TT_RWM) != 0u || (!locked && write == ((tt & TT_READ) == 0u));
}

/* ------------------------------------------------------------------ */
/* The search (UM 9.5)                                                 */
/* ------------------------------------------------------------------ */

typedef struct {
    uint16_t status;  /* as MMUSR has it                        */
    uint32_t phys;    /* the address, where one was found       */
    uint32_t last;    /* the last descriptor's own address      */
} walk_t;

static bool table_read(m68k_cpu_t *c, uint32_t at, uint32_t *v)
{
    return emu_bus_read_be(c->bus, at, 4u, v) == EMU_FAULT_NONE;
}

static bool table_write(m68k_cpu_t *c, uint32_t at, uint32_t v)
{
    if (emu_bus_write_be(c->bus, at, 4u, v) != EMU_FAULT_NONE) {
        return false;
    }
#if EMU_HAVE_JIT
    if (c->code.on) {
        m68k_code_wrote(c, at, 4u);
    }
#endif
    return true;
}

/* An index against the limit of the long descriptor in front of its table. */
static bool out_of_bounds(uint32_t high, uint32_t index)
{
    const uint32_t limit = (high >> 16) & 0x7FFFu;

    return ((high & 0x80000000u) != 0u) ? index < limit : index > limit;
}

/*
 * As far as `levels` tables. `update` is a search for an access, which
 * writes the U bits and, for a write, M; PTEST's does not.
 */
static walk_t search(m68k_cpu_t *c, uint32_t addr, uint32_t fc, bool write, bool update,
                     uint32_t levels)
{
    m68030_mmu_t *const m = &c->ext.mmu;
    const uint32_t tc = m->tc;
    const uint64_t root = ((tc & M68030_TC_SRE) != 0u && (fc & 4u) != 0u) ? m->srp : m->crp;
    walk_t w = {.status = 0u, .phys = 0u, .last = 0u};
    uint32_t high = (uint32_t)(root >> 32); /* of the descriptor in front */
    uint32_t table = (uint32_t)root & ~0xFu;
    uint32_t dt = high & 3u;
    bool limited = true;                              /* it has a limit    */
    uint32_t left = 32u - ((tc >> 16) & 15u);         /* bits not used yet */
    uint32_t field = 12u;                             /* TIA, TIB...: of tc */
    bool by_fc = (tc & M68030_TC_FCL) != 0u;
    uint32_t n = 0u;

    m->searches++;
    c->ext.bus_fc = 5u; /* the supervisor's data, whoever it is for */
    if (dt == DT_INVALID) {
        w.status = M68030_MMUSR_I;
        return w;
    }
    if (dt == DT_PAGE) {
        /* no table at all: the address and this one, added */
        const uint32_t bits = (tc >> 12) & 15u;

        if (bits != 0u && out_of_bounds(high, (addr >> (left - bits)) & ((1u << bits) - 1u))) {
            w.status = M68030_MMUSR_L | M68030_MMUSR_I;
            return w;
        }
        w.phys = addr + table;
        return w;
    }

    while (n < levels) {
        const uint32_t bits = by_fc ? 3u : (field <= 12u) ? (tc >> field) & 15u : 0u;
        const bool indirect = bits == 0u;
        const uint32_t size = (dt == DT_LONG) ? 8u : 4u;
        uint32_t d;
        uint32_t low;

        if (indirect) {
            w.last = table; /* the descriptor itself */
        } else {
            uint32_t index = fc;

            if (!by_fc) {
                index = (addr >> (left - bits)) & ((1u << bits) - 1u);
                left -= bits;
                field -= 4u; /* past TID it is out of range */
                if (limited && out_of_bounds(high, index)) {
                    w.status |= M68030_MMUSR_L | M68030_MMUSR_I;
                    break;
                }
            }
            w.last = table + index * size;
        }
        by_fc = false;
        if (!table_read(c, w.last, &d) || (size == 8u && !table_read(c, w.last + 4u, &low))) {
            w.status |= M68030_MMUSR_B | M68030_MMUSR_I;
            break;
        }
        if (size == 4u) {
            low = d;
        }
        n++;
        limited = size == 8u;
        high = d;
        dt = d & 3u;
        if (dt == DT_INVALID || (indirect && dt != DT_PAGE)) {
            w.status |= M68030_MMUSR_I;
            break;
        }
        if ((d & DESC_WP) != 0u) {
            w.status |= M68030_MMUSR_W;
        }
        if (size == 8u && (d & DESC_S) != 0u && (fc & 4u) == 0u) {
            w.status |= M68030_MMUSR_S;
        }
        if (dt == DT_PAGE && (d & DESC_M) != 0u) {
            w.status |= M68030_MMUSR_M;
        }
        if (update && (w.status & M68030_MMUSR_S) == 0u) {
            uint32_t now = d | DESC_U;

            if (dt == DT_PAGE && write && (w.status & M68030_MMUSR_W) == 0u) {
                now |= DESC_M;
                w.status |= M68030_MMUSR_M;
            }
            if (now != d && !table_write(c, w.last, now)) {
                w.status |= M68030_MMUSR_B | M68030_MMUSR_I;
                break;
            }
        }
        if (dt == DT_PAGE) {
            /* before the last table it stands for all that would be below,
             * and a limit is asked of the index that is not used */
            const uint32_t next = (indirect || field > 12u) ? 0u : (tc >> field) & 15u;

            if (next != 0u && limited &&
                out_of_bounds(d, (addr >> (left - next)) & ((1u << next) - 1u))) {
                w.status |= M68030_MMUSR_L | M68030_MMUSR_I;
                break;
            }
            w.phys = (low & ~0xFFu & ~m->offset) + (addr & ((left >= 32u) ? ~0u : (1u << left) - 1u));
            break;
        }
        /* a table, or, where there is no index left for one, the page's
         * descriptor somewhere else */
        table = (((field > 12u) || ((tc >> field) & 15u) == 0u)) ? (low & ~3u) : (low & ~0xFu);
    }
    w.status = (uint16_t)(w.status | n);
    return w;
}

/* ------------------------------------------------------------------ */
/* The translation cache                                               */
/* ------------------------------------------------------------------ */

static m68030_atc_t *load(m68k_cpu_t *c, uint32_t addr, uint32_t fc, bool write)
{
    m68030_mmu_t *const m = &c->ext.mmu;
    const uint32_t page = addr & ~m->offset;
    m68030_atc_t *const t = m68030_atc_at(m, page, fc);
    const walk_t w = search(c, addr, fc, write, true, 7u);

    t->page = page;
    t->fc = (uint8_t)fc;
    t->phys = w.phys & ~m->offset;
    t->refused = (w.status & (M68030_MMUSR_B | M68030_MMUSR_L | M68030_MMUSR_S |
                              M68030_MMUSR_I)) != 0u;
    t->guarded = (w.status & M68030_MMUSR_W) != 0u;
    /* under a root that is itself the page's there is no M to be set */
    t->modified = (w.status & M68030_MMUSR_M) != 0u ||
                  (write && !t->guarded && !t->refused);
    return t;
}

bool m68030_translate(m68k_cpu_t *c, uint32_t addr, uint32_t fc, bool write, bool locked,
                      uint32_t *phys)
{
    m68030_mmu_t *const m = &c->ext.mmu;
    m68030_atc_t *t;

    if (!c->ext.mapped || transparent(m->tt0, addr, fc, write, locked) ||
        transparent(m->tt1, addr, fc, write, locked)) {
        *phys = addr;
        return true;
    }
    write = write || locked;
    t = m68030_atc_at(m, addr & ~m->offset, fc);
    if (t->page != (addr & ~m->offset) || t->fc != fc ||
        (write && !t->modified && !t->guarded && !t->refused)) {
        t = load(c, addr, fc, write);
    }
    if (t->refused || (write && t->guarded)) {
        return false;
    }
    *phys = t->phys | (addr & m->offset);
    return true;
}

/* ------------------------------------------------------------------ */
/* The instructions                                                    */
/* ------------------------------------------------------------------ */

m68030_mmu_op_t m68030_mmu_decode(uint32_t ext, uint32_t *size)
{
    const uint32_t reg = (ext >> 10) & 7u;
    const uint32_t fc = ext & 0x1Fu;
    const bool fc_ok = fc < 2u || (fc >= 8u && fc < 0x18u);

    *size = 0u;
    switch (ext >> 13) {
    case 0: /* PMOVE of TT0 and TT1 */
        if ((ext & 0xFFu) == 0u && (reg == 2u || reg == 3u) && (ext & 0x0300u) != 0x0300u) {
            *size = 4u;
            return M68030_MMU_PMOVE;
        }
        return M68030_MMU_BAD;
    case 1:
        switch (reg) {
        case 0:
            return ((ext & 0x01E0u) == 0u && fc_ok) ? M68030_MMU_PLOAD : M68030_MMU_BAD;
        case 1:
            return ((ext & 0x03FFu) == 0u) ? M68030_MMU_PFLUSHA : M68030_MMU_BAD;
        case 4:
        case 6:
            return ((ext & 0x0300u) == 0u && fc_ok) ? M68030_MMU_PFLUSH : M68030_MMU_BAD;
        default:
            return M68030_MMU_BAD;
        }
    case 2: /* TC, SRP, CRP */
        if ((ext & 0xFFu) == 0u && (reg == 0u || reg == 2u || reg == 3u) &&
            (ext & 0x0300u) != 0x0300u) {
            *size = (reg == 0u) ? 4u : 8u;
            return M68030_MMU_PMOVE;
        }
        return M68030_MMU_BAD;
    case 3: /* MMUSR */
        if ((ext & 0x1DFFu) == 0u) {
            *size = 2u;
            return M68030_MMU_PMOVE;
        }
        return M68030_MMU_BAD;
    case 4:
        /* an address register is for a search of the tables alone */
        return (fc_ok && ((ext & 0x0100u) != 0u ? reg != 0u : (ext & 0x00E0u) == 0u))
                   ? M68030_MMU_PTEST
                   : M68030_MMU_BAD;
    default:
        return M68030_MMU_BAD;
    }
}

uint64_t m68030_mmu_get(const m68k_cpu_t *c, uint32_t ext)
{
    const m68030_mmu_t *const m = &c->ext.mmu;

    switch (ext >> 10) {
    case 0x02:
        return m->tt0;
    case 0x03:
        return m->tt1;
    case 0x10:
        return m->tc;
    case 0x12:
        return m->srp;
    case 0x13:
        return m->crp;
    default:
        return m->mmusr;
    }
}

/* The fields' sum, up to the first index of no bits, is the address's 32
 * (UM 9.7.5.3). */
static bool consistent(uint32_t tc)
{
    uint32_t sum = ((tc >> 20) & 15u) + ((tc >> 16) & 15u);

    if (((tc >> 20) & 15u) < 8u) {
        return false;
    }
    for (uint32_t at = 16u; at != 0u; at -= 4u) {
        const uint32_t ti = (tc >> (at - 4u)) & 15u;

        if (ti == 0u) {
            break;
        }
        sum += ti;
    }
    return sum == 32u;
}

bool m68030_mmu_set(m68k_cpu_t *c, uint32_t ext, uint64_t v)
{
    m68030_mmu_t *const m = &c->ext.mmu;
    bool ok = true;

    switch (ext >> 10) {
    case 0x02:
        m->tt0 = (uint32_t)v & TT_IMPL;
        break;
    case 0x03:
        m->tt1 = (uint32_t)v & TT_IMPL;
        break;
    case 0x10:
        m->tc = (uint32_t)v & TC_IMPL;
        if ((m->tc & M68030_TC_E) != 0u && !consistent(m->tc)) {
            m->tc &= ~M68030_TC_E;
            ok = false;
        }
        c->ext.mapped = (m->tc & M68030_TC_E) != 0u && !c->ext.mmu_off;
        m68020_directly(&c->ext);
        if (((m->tc >> 20) & 15u) >= 8u) {
            const uint8_t shift = (uint8_t)((m->tc >> 20) & 15u);

            if (shift != m->shift) { /* what is cached is of other pages */
                m->shift = shift;
                m->offset = (1u << shift) - 1u;
                m68030_mmu_flush(m);
            }
        }
        break;
    case 0x12:
    case 0x13: {
        const uint64_t root = v & (((uint64_t)ROOT_HIGH << 32) | 0xFFFFFFF0u);

        if ((ext >> 10) == 0x12u) {
            m->srp = root;
        } else {
            m->crp = root;
        }
        ok = ((root >> 32) & 3u) != DT_INVALID;
        break;
    }
    default:
        m->mmusr = (uint16_t)v & MMUSR_IMPL;
        return true;
    }
    if ((ext & 0x0100u) == 0u) {
        m68030_mmu_flush(m);
    }
    moved(c);
    return ok;
}

void m68030_pflush(m68k_cpu_t *c, uint32_t ext, uint32_t fc, uint32_t addr)
{
    m68030_mmu_t *const m = &c->ext.mmu;
    const uint32_t mask = (ext >> 5) & 7u;
    const bool one = (ext & 0x0800u) != 0u;

    for (uint32_t i = 0u; i < M68030_ATC_SIZE; i++) {
        m68030_atc_t *const t = &m->atc[i];

        if (((t->fc ^ fc) & mask) == 0u && (!one || t->page == (addr & ~m->offset))) {
            t->page = M68030_ATC_NONE;
        }
    }
    moved(c);
}

void m68030_pload(m68k_cpu_t *c, uint32_t ext, uint32_t fc, uint32_t addr)
{
    (void)load(c, addr, fc, (ext & 0x0200u) == 0u);
    moved(c);
}

uint32_t m68030_ptest(m68k_cpu_t *c, uint32_t ext, uint32_t fc, uint32_t addr)
{
    m68030_mmu_t *const m = &c->ext.mmu;
    const uint32_t level = (ext >> 10) & 7u;
    const bool write = (ext & 0x0200u) == 0u;
    walk_t w;

    if (level != 0u) {
        w = search(c, addr, fc, write, false, level);
        m->mmusr = w.status;
        return w.last;
    }
    if (transparent(m->tt0, addr, fc, write, false) ||
        transparent(m->tt1, addr, fc, write, false)) {
        m->mmusr = M68030_MMUSR_T;
    } else {
        const m68030_atc_t *const t = m68030_atc_at(m, addr & ~m->offset, fc);

        if (t->page != (addr & ~m->offset) || t->fc != fc) {
            m->mmusr = M68030_MMUSR_I;
        } else {
            m->mmusr = (uint16_t)((t->refused ? M68030_MMUSR_B | M68030_MMUSR_I : 0u) |
                                  (t->guarded ? M68030_MMUSR_W : 0u) |
                                  (t->modified ? M68030_MMUSR_M : 0u));
        }
    }
    return 0u;
}

#endif /* M68K_020 */
