/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68020_cpu.c - the later processors' state outside an instruction: three
 * stack pointers, the bus at any alignment, and exceptions with their frames
 * (MC68030 User's Manual section 8; the 68020's is the same but for the
 * memory management unit's). A 68040's memory, and its fault's frame, are
 * m68040.c's.
 */

#include "m68k/m68k_cpu.h"

#include "m68040_fpu.h"

#if M68K_020

#define FC_SUPER_DATA (M68K_FC_SUPER | M68K_FC_DATA)

/* Of a fault's frame, in bytes: what the manual names, and what this core
 * keeps in the words it calls internal. */
#define FRAME_LONG_WORDS 46u
#define AT_SSW 0x0Au
#define AT_FAULT 0x10u
#define AT_OUTPUT 0x18u
#define AT_STAGE_B 0x24u
#define AT_INPUT 0x2Cu
#define AT_VERSION 0x36u
#define AT_WRITTEN 0x08u
#define AT_PART 0x38u   /* which bus cycle was refused   */
#define AT_REDO_N 0x3Au /* and what was to be redone then */
#define AT_REDO_EA 0x3Cu
#define AT_REDO_WAS 0x40u /* a word and a long word each   */
#define VERSION 0x1000u
/* and of a 68040's, what RTE looks at */
#define AT_EA_040 0x08u
#define AT_SSW_040 0x0Cu

/* ------------------------------------------------------------------ */
/* Lifecycle and the registers                                         */
/* ------------------------------------------------------------------ */

void m68020_set_model(m68k_cpu_t *c, m68k_model_t model, m68k_fpu_model_t fpu)
{
    c->ext.model = (uint8_t)model;
    c->ext.addr_mask = (model == M68K_MODEL_68EC020) ? M68K_ADDR_MASK : 0xFFFFFFFFu;
    c->ext.fpu.model = (uint8_t)fpu;
    if (model == M68K_MODEL_68040) {
        m68040_mmu_start(c);
    }
}

static EMU_ALWAYS_INLINE bool is_040(const m68k_cpu_t *c)
{
    return c->ext.model == (uint8_t)M68K_MODEL_68040;
}

void m68020_reset(m68k_cpu_t *c)
{
    m68020_t *const e = &c->ext;

    e->third_sp = 0u;
    e->vbr = 0u;
    e->cacr = 0u;
    e->caar = 0u;
    e->sfc = 0u;
    e->dfc = 0u;
    e->flow = false;
    e->fault.kind = M68020_FAULT_NONE;
    e->redo = (m68020_redo_t){0};
    e->posted_n = 0u;
    e->bus_epoch = c->bus->epoch;
    /* and `direct` */
    if (is_040(c)) {
        m68040_mmu_reset(c);
    } else {
        m68030_mmu_reset(c);
    }
    m68k_fpu_reset(&e->fpu);
}

/*
 * r[15] is the pointer of the mode the core is in, other_sp the other mode's,
 * and third_sp whichever of the interrupt stack's and the master's neither of
 * them is.
 */
void m68020_sp_follow(m68k_cpu_t *c, uint32_t was, uint32_t now)
{
    uint32_t *const super = ((was & M68K_SR_S) != 0u) ? &c->r[M68K_SP] : &c->other_sp;

    if (((was ^ now) & M68020_SR_M) != 0u) {
        const uint32_t sp = *super;

        *super = c->ext.third_sp;
        c->ext.third_sp = sp;
    }
    if (((was ^ now) & M68K_SR_S) != 0u) {
        const uint32_t sp = c->r[M68K_SP];

        c->r[M68K_SP] = c->other_sp;
        c->other_sp = sp;
        m68020_code_moved(&c->ext);
    }
}

static uint32_t *stack_of(m68k_cpu_t *c, bool master)
{
    if (((c->sr_sys & M68020_SR_M) != 0u) != master) {
        return &c->ext.third_sp;
    }
    return ((c->sr_sys & M68K_SR_S) != 0u) ? &c->r[M68K_SP] : &c->other_sp;
}

uint32_t m68020_get_msp(const m68k_cpu_t *c)
{
    return *stack_of((m68k_cpu_t *)(uintptr_t)c, true);
}

uint32_t m68020_get_isp(const m68k_cpu_t *c)
{
    return *stack_of((m68k_cpu_t *)(uintptr_t)c, false);
}

void m68020_set_msp(m68k_cpu_t *c, uint32_t v)
{
    *stack_of(c, true) = v;
}

void m68020_set_isp(m68k_cpu_t *c, uint32_t v)
{
    *stack_of(c, false) = v;
}

static void halt(m68k_cpu_t *c, const char *why, uint32_t pc)
{
    c->state = EMU_STATE_HALTED;
    c->attn.why.state = 1u;
    c->halt_why = why;
    c->halt_pc = pc;
}

/* ------------------------------------------------------------------ */
/* The bus                                                             */
/* ------------------------------------------------------------------ */

/* The largest piece of what is left that is aligned and that the port takes:
 * the parts ask each port its width as they go (UM 7.2.1). */
static uint32_t piece_of(const emu_region_t *r, uint32_t addr, uint32_t left)
{
    const uint32_t widths = r->widths;

    if (left >= 4u && (addr & 3u) == 0u && (widths & EMU_W32) != 0u) {
        return 4u;
    }
    if (left >= 2u && (addr & 1u) == 0u && (widths & (EMU_W32 | EMU_W16)) != 0u) {
        return 2u;
    }
    return 1u;
}

/* One to four bytes: three are what a page's end leaves of a long word, which
 * the bus's own cache has no access of. */
static bool cycles_read(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint32_t *out)
{
    uint32_t v = 0u;

    if (size != 3u && emu_bus_read_be_hit(c->bus, addr, size, out)) {
        return true;
    }
    while (size != 0u) {
        const emu_region_t *const r = emu_bus_find(c->bus, addr);
        uint32_t n;
        uint32_t part;

        if (r == NULL) {
            return false;
        }
        n = piece_of(r, addr, size);
        if (emu_bus_read_slow(c->bus, addr, n, &part) != EMU_FAULT_NONE) {
            return false;
        }
        v = (n == 4u) ? part : ((v << (8u * n)) | part);
        addr = (addr + n) & c->ext.addr_mask;
        size -= n;
    }
    *out = v;
    return true;
}

static bool cycles_write(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint32_t v)
{
    if (size != 3u && emu_bus_write_be_hit(c->bus, addr, size, v)) {
        return true;
    }
    while (size != 0u) {
        const emu_region_t *const r = emu_bus_find(c->bus, addr);
        uint32_t n;

        if (r == NULL) {
            return false;
        }
        n = piece_of(r, addr, size);
        size -= n;
        if (emu_bus_write_slow(c->bus, addr, n,
                               (v >> (8u * size)) & (0xFFFFFFFFu >> (32u - 8u * n))) !=
            EMU_FAULT_NONE) {
            return false;
        }
        addr = (addr + n) & c->ext.addr_mask;
    }
    return true;
}

/* A device may have changed what is where, or raised the MMU's walls. */
static void after_device(m68k_cpu_t *c)
{
    if (c->ext.bus_epoch != c->bus->epoch) {
        c->ext.bus_epoch = c->bus->epoch;
        m68020_code_moved(&c->ext);
    }
}

bool m68020_phys_read(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint32_t fc,
                      uint32_t *out)
{
    bool ok;

    c->ext.bus_fc = (uint8_t)fc;
    ok = cycles_read(c, addr & c->ext.addr_mask, size, out);
    after_device(c);
    return ok;
}

bool m68020_phys_write(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint32_t fc,
                       uint32_t v)
{
    bool ok;

    c->ext.bus_fc = (uint8_t)fc;
    ok = cycles_write(c, addr & c->ext.addr_mask, size, v);
#if EMU_HAVE_JIT
    if (c->code.on && ok) {
        m68k_code_wrote(c, addr, size);
    }
#endif
    after_device(c);
    return ok;
}

void m68020_remapped(m68k_cpu_t *c)
{
    m68020_code_moved(&c->ext);
#if EMU_HAVE_JIT
    m68k_code_remapped(c);
#endif
}

void m68020_tables(m68k_cpu_t *c, uint32_t what, uint32_t page)
{
    m68020_code_moved(&c->ext);
#if EMU_HAVE_JIT
    m68k_code_tables(c, (m68k_tables_t)what, page);
#else
    (void)what;
    (void)page;
#endif
}

static bool refused(m68k_cpu_t *c, uint32_t kind, uint32_t addr, uint32_t size, uint32_t fc,
                    bool write, bool locked, uint32_t part, uint32_t value)
{
    c->ext.fault = (m68020_fault_t){
        .kind = (uint8_t)kind,
        .size = (uint8_t)size,
        .fc = (uint8_t)fc,
        .write = write,
        .locked = locked,
        .addr = addr,
        .value = value,
        .part = part,
    };
    return false;
}

/* Where an access's bytes are kept. */
static uint32_t kept(m68020_redo_t *redo, uint32_t nth)
{
    uint32_t i = 0u;

    while (i < redo->n && redo->was[i].nth != nth) {
        i++;
    }
    if (i == M68020_REDO_MAX) {
        /* the oldest is made again */
        for (i = 1u; i < M68020_REDO_MAX; i++) {
            redo->was[i - 1u] = redo->was[i];
        }
        i = --redo->n;
    }
    if (i == redo->n) {
        redo->was[i].nth = (uint8_t)nth;
        redo->was[i].parts = 0u;
        redo->was[i].value = 0u;
        redo->n++;
    }
    return i;
}

/* One more bus cycle that a handler has made: of a read, `value` is its
 * bytes. */
static void note(m68020_redo_t *redo, uint32_t part, bool write, uint32_t value)
{
    const uint32_t nth = part & 0xFFu;
    const uint32_t second = (part >> 8) & 1u;
    uint32_t i;

    if (write && nth < 8u) {
        redo->written |= (uint16_t)(1u << (2u * nth + second));
        return;
    }
    i = kept(redo, nth);
    redo->was[i].parts |= (uint8_t)(1u << second);
    redo->was[i].value |= value << (8u * ((part >> 12) & 3u));
}

/* What has already been made of an access: its parts, and what they read. */
static uint32_t redone(const m68k_cpu_t *c, uint32_t nth, uint32_t *value)
{
    const m68020_redo_t *const g = &c->ext.redo;
    uint32_t parts = 0u;

    *value = 0u;
    if (nth < 8u) {
        parts = ((uint32_t)g->written >> (2u * nth)) & 3u;
    }
    for (uint32_t i = 0u; i < g->n; i++) {
        if (g->was[i].nth == nth) {
            *value = g->was[i].value;
            return parts | g->was[i].parts;
        }
    }
    return parts;
}

/* The bytes of an access that are in its first page. */
static uint32_t in_page(const m68k_cpu_t *c, uint32_t addr, uint32_t size)
{
    const uint32_t offset = c->ext.mmu.offset;
    const uint32_t left = offset + 1u - (addr & offset);

    return (c->ext.mapped && left < size) ? left : size;
}

static EMU_ALWAYS_INLINE uint32_t low_bytes(uint32_t v, uint32_t size)
{
    return v & (0xFFFFFFFFu >> (32u - 8u * size));
}

/* A part of a read, in one page. */
static bool read_part(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint32_t fc, bool locked,
                      uint32_t part, uint32_t *out)
{
    uint32_t phys;

    return (fc != 7u && m68030_translate(c, addr, fc, false, locked, &phys) &&
            m68020_phys_read(c, phys, size, fc, out)) ||
           refused(c, M68020_FAULT_DATA, addr, size, fc, false, locked, part, 0u);
}

/* A write after it may be refused and made by the handler, and then this is
 * not what is there. */
void m68020_was_read(m68k_cpu_t *c, uint32_t nth, uint32_t value)
{
    const uint32_t i = kept(&c->ext.redo, nth);

    c->ext.redo.was[i].parts = 3u;
    c->ext.redo.was[i].value = value;
    c->ext.direct = false; /* so that it is forgotten at the end */
}

bool m68020_read(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint32_t fc, bool locked,
                 uint32_t nth, uint32_t *out)
{
    if (is_040(c)) {
        return m68040_read(c, addr, size, fc, locked, out);
    }

    const uint32_t first = in_page(c, addr, size);
    const uint32_t rest = size - first;
    uint32_t given;
    const uint32_t had = redone(c, nth, &given);
    uint32_t v = given >> (8u * rest);
    uint32_t low = 0u;

    if ((had & 1u) == 0u &&
        !read_part(c, addr, first, fc, locked, M68020_PART(nth, 0u, rest), &v)) {
        return false;
    }
    if (rest != 0u) {
        low = low_bytes(given, rest);
        if ((had & 2u) == 0u &&
            !read_part(c, addr + first, rest, fc, locked, M68020_PART(nth, 1u, 0u), &low)) {
            return false;
        }
        v = (v << (8u * rest)) | low;
    }
    if (nth != 0u) {
        m68020_was_read(c, nth, v);
    }
    *out = v;
    return true;
}

bool m68020_write(m68k_cpu_t *c, uint32_t addr, uint32_t size, uint32_t fc, bool locked,
                  uint32_t nth, uint32_t val)
{
    if (is_040(c)) {
        return m68040_write(c, addr, size, fc, locked, val);
    }

    const uint32_t first = in_page(c, addr, size);
    const uint32_t rest = size - first;
    const uint32_t high = low_bytes(val >> (8u * rest), first);
    const uint32_t low = (rest != 0u) ? low_bytes(val, rest) : 0u;
    uint32_t given;
    const uint32_t had = redone(c, nth, &given);
    const bool do_first = (had & 1u) == 0u;
    const bool do_rest = rest != 0u && (had & 2u) == 0u;
    uint32_t phys = 0u;
    uint32_t phys2 = 0u;

    /* both pages are asked before either is written */
    if (do_first && (fc == 7u || !m68030_translate(c, addr, fc, true, locked, &phys))) {
        return refused(c, M68020_FAULT_DATA, addr, first, fc, true, locked,
                       M68020_PART(nth, 0u, rest), high);
    }
    if (do_rest && !m68030_translate(c, addr + first, fc, true, locked, &phys2)) {
        return refused(c, M68020_FAULT_DATA, addr + first, rest, fc, true, locked,
                       M68020_PART(nth, 1u, 0u), low);
    }
    if (do_first && !m68020_phys_write(c, phys, first, fc, high)) {
        return refused(c, M68020_FAULT_DATA, addr, first, fc, true, locked,
                       M68020_PART(nth, 0u, rest), high);
    }
    if (do_rest && !m68020_phys_write(c, phys2, rest, fc, low)) {
        return refused(c, M68020_FAULT_DATA, addr + first, rest, fc, true, locked,
                       M68020_PART(nth, 1u, 0u), low);
    }
    return true;
}

bool m68020_fetch(m68k_cpu_t *c, uint32_t addr, uint16_t *out)
{
    const uint32_t fc = m68k_fc(c, M68K_FC_PROGRAM);
    uint32_t phys;

    if (is_040(c)) {
        return m68040_fetch(c, addr, out);
    }
    if (m68030_translate(c, addr, fc, false, false, &phys)) {
        c->ext.bus_fc = (uint8_t)fc;
        if (emu_bus_fetch16_be(c->bus, phys & c->ext.addr_mask, out) == EMU_FAULT_NONE) {
            return true;
        }
    }
    return refused(c, M68020_FAULT_FETCH, addr, 2u, fc, false, false, 0u, 0u);
}

void m68020_find_code(m68k_cpu_t *c, uint32_t pc)
{
    m68020_t *const e = &c->ext;
    const emu_bus_t *const bus = c->bus;
    const uint32_t fc = m68k_fc(c, M68K_FC_PROGRAM);
    uint32_t phys;
    uint16_t w;
    uint32_t off;

    e->code_span = 0u;
    e->bus_epoch = bus->epoch;
    if (is_040(c) ? !m68040_translate(c, pc, fc, false, &phys)
                  : !m68030_translate(c, pc, fc, false, false, &phys)) {
        return;
    }
    phys &= e->addr_mask;
    e->bus_fc = (uint8_t)fc;
    if (emu_bus_fetch16_be(c->bus, phys, &w) != EMU_FAULT_NONE) {
        return;
    }
    off = phys - bus->fetch_be_base;
    if (off >= bus->fetch_be_span) {
        return; /* a device: a word at a time, and each time */
    }
    /* fetch_be_span is one byte short of the memory's size */
    if (!e->mapped) {
        e->code_from = pc - off;
        e->code_span = bus->fetch_be_span;
        e->code_host = bus->fetch_be_host;
    } else {
        /* of the page, what is inside this memory */
        const uint32_t in = phys & e->mmu.offset;
        const uint32_t before = (in < off) ? in : off;
        const uint32_t room = bus->fetch_be_span - (off - before);

        e->code_from = pc - before;
        e->code_span = (room < e->mmu.offset) ? room : e->mmu.offset;
        e->code_host = bus->fetch_be_host + (off - before);
    }
}

/* ------------------------------------------------------------------ */
/* Exceptions                                                          */
/* ------------------------------------------------------------------ */

/* The supervisor's own accesses, on the stack and in the vectors. They are
 * no instruction's: none is what a handler made. */
static bool push16(m68k_cpu_t *c, uint32_t at, uint32_t v)
{
    return m68020_write(c, at, 2u, FC_SUPER_DATA, false, 0u, v & 0xFFFFu);
}

static bool push32(m68k_cpu_t *c, uint32_t at, uint32_t v)
{
    return m68020_write(c, at, 4u, FC_SUPER_DATA, false, 0u, v);
}

static bool pop32(m68k_cpu_t *c, uint32_t at, uint32_t *v)
{
    return m68020_read(c, at, 4u, FC_SUPER_DATA, false, 0u, v);
}

static bool pop16(m68k_cpu_t *c, uint32_t at, uint32_t *v)
{
    return m68020_read(c, at, 2u, FC_SUPER_DATA, false, 0u, v);
}

/* A frame's first four words, at `sp`. */
static bool push_head(m68k_cpu_t *c, uint32_t sp, uint32_t sr, uint32_t pc,
                      uint32_t format, uint32_t vector)
{
    return push16(c, sp + 6u, (format << 12) | (4u * vector)) && push32(c, sp + 2u, pc) &&
           push16(c, sp, sr);
}

static bool vector_to(m68k_cpu_t *c, uint32_t vector)
{
    uint32_t pc;

    if (!pop32(c, c->ext.vbr + 4u * vector, &pc)) {
        return false;
    }
    if ((pc & 1u) != 0u) {
        return refused(c, M68020_FAULT_ODD, pc, 2u, M68K_FC_SUPER | M68K_FC_PROGRAM, false,
                       false, 0u, 0u);
    }
    c->pc = pc;
    c->ext.flow = true;
    return true;
}

/*
 * The clock periods, those of the manual's table 11-... with everything in
 * the cache: a handful more or less by the exception, and one figure here.
 */
#define EXCEPTION_CYCLES 20u
#define FAULT_CYCLES 60u

/* A frame's length in bytes. Of the ten words of a coprocessor's, the last
 * four are the processor's own business, and nothing here. */
static uint32_t frame_length(uint32_t format)
{
    return (format == M68020_FRAME_FOUR)  ? 8u
           : (format == M68020_FRAME_MID) ? 20u
                                          : 12u;
}

/* One that is not a fault; the core is left as it was if it cannot be. */
bool m68020_exception(m68k_cpu_t *c, uint32_t vector, uint32_t ret_pc, uint32_t format,
                      uint32_t insn_pc)
{
    const uint32_t sr = m68k_get_sr(c);
    const uint32_t was = c->sr_sys;
    const uint32_t length = frame_length(format);
    uint32_t sp;
    bool ok = true;

    m68k_set_sys(c, (was | M68K_SR_S) & ~(M68020_SR_T1 | M68020_SR_T0));
    sp = c->r[M68K_SP] - length;
    for (uint32_t at = length - 4u; at > 8u && ok; at -= 4u) {
        ok = push32(c, sp + at, 0u);
    }
    if (!ok || (length > 8u && !push32(c, sp + 8u, insn_pc)) ||
        !push_head(c, sp, sr, ret_pc, format, vector) || !vector_to(c, vector)) {
        m68k_set_sys(c, was);
        return false;
    }
    c->r[M68K_SP] = sp;
    m68k_spend(c, EXCEPTION_CYCLES);
    return true;
}

/* The interrupt's: the mask rises, and from the master stack it goes on to
 * the interrupt stack with a second frame that says so (UM 8.1.9). */
void m68020_interrupt(m68k_cpu_t *c, uint32_t level, uint32_t vector)
{
    const uint32_t pc = c->pc;
    const uint32_t sr = m68k_get_sr(c);
    const uint32_t was = c->sr_sys;
    const bool master = (was & M68020_SR_M) != 0u;
    const uint32_t now = M68K_SR_S | (level << M68K_SR_I_SHIFT);
    const uint32_t stack[3] = {c->r[M68K_SP], c->other_sp, c->ext.third_sp};
    uint32_t sp;
    bool ok;

    m68k_set_sys(c, now | (was & M68020_SR_M));
    sp = c->r[M68K_SP] - 8u;
    ok = push_head(c, sp, sr, pc, M68020_FRAME_FOUR, vector);
    if (ok && master) {
        const uint32_t isp = c->ext.third_sp - 8u;

        /* M as it was, which takes RTE back to the master stack: the 68040's
         * manual has it clear in 8.3 and set in 8.4.2 */
        ok = push_head(c, isp, sr | M68K_SR_S, pc, M68020_FRAME_THROWAWAY, vector);
        if (ok) {
            c->r[M68K_SP] = sp;
            m68k_set_sys(c, now);
            sp = isp;
        }
    }
    if (ok) {
        c->r[M68K_SP] = sp;
        ok = vector_to(c, vector);
    }
    m68k_spend(c, EXCEPTION_CYCLES);
    if (!ok) {
        /* as if it had not come yet; the line that asked still does */
        m68k_set_sys(c, was);
        c->r[M68K_SP] = stack[0];
        c->other_sp = stack[1];
        c->ext.third_sp = stack[2];
        m68020_take_fault(c, pc);
    }
}

static uint32_t ssw_of(const m68020_fault_t *f)
{
    if (f->kind != M68020_FAULT_DATA) {
        return (f->kind == M68020_FAULT_FETCH)
                   ? M68020_SSW_FB | M68020_SSW_RB | f->fc
                   : M68020_SSW_RC | M68020_SSW_RB | f->fc;
    }
    /* SIZE: 1 a byte, 2 a word, 3 three bytes, 0 a long word */
    return M68020_SSW_DF | (f->locked ? M68020_SSW_RM : 0u) |
           (f->write ? 0u : M68020_SSW_READ) | ((uint32_t)(f->size & 3u) << 4) | f->fc;
}

void m68020_take_fault(m68k_cpu_t *c, uint32_t pc)
{
    m68020_t *const e = &c->ext;
    const m68020_fault_t f = e->fault;
    const m68020_redo_t redo = e->redo;
    const uint32_t vector =
        (f.kind == M68020_FAULT_ODD) ? M68K_VEC_ADDRESS_ERROR : M68K_VEC_BUS_ERROR;
    const uint32_t sr = m68k_get_sr(c);
    uint32_t sp;
    bool ok;

    if (is_040(c)) {
        m68040_take_fault(c, pc);
        return;
    }
    e->redo = (m68020_redo_t){0};
    c->exc_group = 0u;
    m68k_spend(c, FAULT_CYCLES);
    m68k_set_sys(c, (c->sr_sys | M68K_SR_S) & ~(M68020_SR_T1 | M68020_SR_T0));
    sp = c->r[M68K_SP] - 2u * FRAME_LONG_WORDS;

    ok = true;
    /* from the top down, as a stack grows, zeros where there is nothing */
    for (uint32_t at = 2u * FRAME_LONG_WORDS - 4u; at >= 8u && ok; at -= 4u) {
        ok = push32(c, sp + at, 0u);
    }
    ok = ok && push16(c, sp + AT_SSW, ssw_of(&f)) &&
         push32(c, sp + AT_FAULT, (f.kind == M68020_FAULT_DATA) ? f.addr : 0u) &&
         push32(c, sp + AT_OUTPUT, f.write ? f.value : 0u) &&
         push32(c, sp + AT_STAGE_B, (f.kind == M68020_FAULT_DATA) ? pc + 4u : f.addr) &&
         push16(c, sp + AT_VERSION, VERSION) && push16(c, sp + AT_PART, f.part) &&
         push16(c, sp + AT_WRITTEN, redo.written) &&
         push16(c, sp + AT_REDO_N, ((uint32_t)redo.moved << 8) | redo.n) &&
         push32(c, sp + AT_REDO_EA, redo.ea);
    for (uint32_t i = 0u; i < redo.n && ok; i++) {
        ok = push16(c, sp + AT_REDO_WAS + 6u * i,
                    ((uint32_t)redo.was[i].parts << 8) | redo.was[i].nth) &&
             push32(c, sp + AT_REDO_WAS + 6u * i + 2u, redo.was[i].value);
    }
    if (ok && push_head(c, sp, sr, pc, M68020_FRAME_LONG_FAULT, vector)) {
        c->r[M68K_SP] = sp;
        if (vector_to(c, vector)) {
            e->fault.kind = M68020_FAULT_NONE;
            return;
        }
    }
    {
        uint32_t phys;
        const bool lost = e->mapped && !m68030_translate(c, e->fault.addr, e->fault.fc,
                                                         false, false, &phys);

        halt(c,
             (lost && e->lost_why != NULL) ? e->lost_why
                                           : "a bus or address error while taking one",
             pc);
    }
}

/* A fault's frame, given back: the instruction is run again, but for the
 * access its handler has made, which is what DF at zero says. */
static bool restore_fault(m68k_cpu_t *c, uint32_t sp, m68020_redo_t *redo)
{
    uint32_t ssw;
    uint32_t part;
    uint32_t n;
    uint32_t written;
    uint32_t input;

    if (!pop16(c, sp + AT_SSW, &ssw) || !pop16(c, sp + AT_PART, &part) ||
        !pop16(c, sp + AT_REDO_N, &n) || !pop32(c, sp + AT_REDO_EA, &redo->ea) ||
        !pop16(c, sp + AT_WRITTEN, &written) || !pop32(c, sp + AT_INPUT, &input)) {
        return false;
    }
    redo->moved = (uint8_t)(n >> 8);
    redo->written = (uint16_t)written;
    redo->n = (uint8_t)(n & 0xFFu);
    if (redo->n > M68020_REDO_MAX) {
        redo->n = 0u; /* not a frame this core wrote */
    }
    for (uint32_t i = 0u; i < redo->n; i++) {
        uint32_t which;

        if (!pop16(c, sp + AT_REDO_WAS + 6u * i, &which) ||
            !pop32(c, sp + AT_REDO_WAS + 6u * i + 2u, &redo->was[i].value)) {
            return false;
        }
        redo->was[i].nth = (uint8_t)which;
        redo->was[i].parts = (uint8_t)(which >> 8);
    }
    if ((ssw & M68020_SSW_DF) == 0u && (part & 0xFFu) != 0u) {
        const uint32_t size = (ssw >> 4) & 3u;

        note(redo, part, (ssw & M68020_SSW_READ) == 0u,
             low_bytes(input, (size == 0u) ? 4u : size));
    }
    return true;
}

bool m68020_rte(m68k_cpu_t *c, uint32_t pc)
{
    /* a frame's length in bytes, by its format; 0 is none of them */
    static const uint8_t k_length[2][16] = {
        {8u, 8u, 12u, 0u, 0u, 0u, 0u, 0u, 0u, 20u, 32u, 92u, 0u, 0u, 0u, 0u},
        {8u, 8u, 12u, 12u, 0u, 0u, 0u, 60u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u},
    };
    m68020_redo_t redo = {0};
    uint32_t ssw = 0u;
    uint32_t ea = 0u;

    for (;;) {
        const uint32_t sp = c->r[M68K_SP];
        uint32_t sr;
        uint32_t to;
        uint32_t format;
        uint32_t version;
        uint32_t last;
        uint32_t length;

        if (!pop16(c, sp, &sr) || !pop32(c, sp + 2u, &to) || !pop16(c, sp + 6u, &format)) {
            return false;
        }
        length = k_length[is_040(c) ? 1 : 0][format >> 12];
        if (length == 92u) {
            if (!pop16(c, sp + AT_VERSION, &version)) {
                return false;
            }
            if ((version & 0xF000u) != VERSION) {
                length = 0u;
            }
        }
        if (length == 0u) {
            c->ext.fault.kind = M68020_FAULT_NONE;
            (void)m68020_exception(c, M68K_VEC_FORMAT_ERROR, pc, M68020_FRAME_FOUR, 0u);
            return false;
        }
        /* the whole frame is there before any of it is taken; of a 68040's
         * fault, what it looks at: a frame for the exception it came before
         * is what is left of this one */
        if (!pop16(c, sp + ((length == 60u) ? AT_SSW_040 : length - 2u), &last) ||
            (length == 60u && !pop32(c, sp + AT_EA_040, &ea)) ||
            ((format >> 12) == M68040_FRAME_POST && !pop32(c, sp + 8u, &ea)) ||
            (length == 92u && !restore_fault(c, sp, &redo))) {
            return false;
        }
        if ((format >> 12) == M68020_FRAME_THROWAWAY) {
            /* and on, from the stack its status register names */
            c->r[M68K_SP] = sp + length;
            m68k_set_sr(c, sr);
            continue;
        }
        if ((to & 1u) != 0u) {
            return refused(c, M68020_FAULT_ODD, to, 2u, m68k_fc(c, M68K_FC_PROGRAM), false,
                           false, 0u, 0u);
        }
        if (length == 60u) {
            ssw = last;
        }
        c->r[M68K_SP] = sp + length;
        m68k_set_sr(c, sr);
        c->pc = to;
        if ((ssw & M68040_SSW_CT) != 0u) {
            return m68020_exception(c, M68K_VEC_TRACE, to, M68020_FRAME_SIX, ea);
        }
        if ((ssw & M68040_SSW_CU) != 0u) {
            return m68020_exception(c, M68K_VEC_LINE_F, to, M68020_FRAME_SIX, ea);
        }
        if ((ssw & M68040_SSW_CP) != 0u || (format >> 12) == M68040_FRAME_POST) {
            const uint32_t vector = m68040_fpu_after(&c->ext.fpu);

            if (vector != 0u) {
                return m68020_exception(c, vector, to, M68040_FRAME_POST, ea);
            }
        }
        if ((ssw & M68040_SSW_CM) != 0u) {
            redo.moved = 1u;
            redo.ea = ea;
        }
        c->ext.redo = redo;
        m68020_directly(&c->ext);
        c->ext.flow = true;
        return true;
    }
}

#endif /* M68K_020 */
