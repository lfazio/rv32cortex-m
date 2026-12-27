/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68020_interp.c - what each instruction of a 68020, a 68030 and a 68040
 * does, and the loop that runs them.
 *
 * A loop beside the 68000's and not a longer one of it: there an
 * instruction's length is in its operation word, an access is even and a
 * refused one is the end of the instruction. Here an extension word can ask
 * for four more, an access may be anywhere, and the instruction whose access
 * is refused is one that has not happened: what it had put in the registers
 * is taken back, and RTE runs it again. A 68040's goes on without the writes
 * that were refused, which are then in the frame (m68040.c).
 */

#include "m68k/m68k_cpu.h"

#if M68K_020

#include "m68k/m68k_fpcir.h"

#include "m68040_fpu.h"
#include "m68k_alu.h"

#include <string.h>

/* One instruction being executed. */
typedef struct {
    m68k_cpu_t *c;
    const m68k_insn_t *d;
    const uint8_t *p; /* its words, where they are in the host     */
    uint32_t avail;   /* and how many there are                    */
    uint32_t at;      /* the next extension word                   */
    uint32_t pc;      /* of the instruction                        */
    uint32_t nth;     /* accesses to data so far                   */
    uint32_t brief;   /* of those, the reads made the short way, a bit each */
    bool bad;         /* a word of it was refused: nothing it does
                       * from here on is to count                  */
} ex_t;

static EMU_ALWAYS_INLINE uint32_t next_pc(const ex_t *x)
{
    return x->pc + 2u * x->at;
}

static EMU_ALWAYS_INLINE bool is_040(const m68k_cpu_t *c)
{
    return c->ext.model == (uint8_t)M68K_MODEL_68040;
}

/* ------------------------------------------------------------------ */
/* The instruction's words                                             */
/* ------------------------------------------------------------------ */

/* The next access does not go the short way, and may be refused: what the
 * reads before it were given is for the frame. */
static EMU_NOINLINE void own_up(ex_t *x)
{
    m68k_cpu_t *const c = x->c;

    for (uint32_t n = 1u; n <= x->nth && !is_040(c); n++) {
        if (((x->brief >> n) & 1u) != 0u) {
            m68020_was_read(c, n, c->ext.brief[n % M68020_REDO_MAX]);
        }
    }
    x->brief = 0u;
}

/* Past the end of the window: one at a time, and the first that is refused
 * is the instruction's fault. */
static EMU_NOINLINE uint32_t ext_late(ex_t *x)
{
    uint16_t w = 0u;

    if (!x->bad && !m68020_fetch(x->c, x->pc + 2u * x->at, &w)) {
        x->bad = true;
        x->c->ext.direct = false; /* and no access after it goes the short way */
    }
    x->at++;
    return w;
}

static EMU_ALWAYS_INLINE uint32_t ext16(ex_t *x)
{
    if (EMU_LIKELY(x->at < x->avail)) {
        return emu_bswap(emu_host_ld16(&x->p[2u * x->at++]), 2u);
    }
    return ext_late(x);
}

static EMU_ALWAYS_INLINE uint32_t ext32(ex_t *x)
{
    const uint32_t hi = ext16(x);

    return (hi << 16) | ext16(x);
}

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

static EMU_ALWAYS_INLINE bool rd(ex_t *x, uint32_t addr, uint32_t size, uint32_t space,
                                 uint32_t *v)
{
    m68k_cpu_t *const c = x->c;

    x->nth++;
    if (EMU_LIKELY(c->ext.direct) &&
        EMU_LIKELY(emu_bus_read_be_hit(c->bus, addr & c->ext.addr_mask, size, v))) {
        x->brief |= 1u << x->nth;
        c->ext.brief[x->nth % M68020_REDO_MAX] = *v;
        return true;
    }
    own_up(x);
    return !x->bad && m68020_read(c, addr, size, m68k_fc(c, space), false, x->nth, v);
}

/* A write that has just been refused: a 68040 goes on without it, but for
 * the instructions that may have more of them than its frame has room for. */
static EMU_COLD_NOINLINE bool leave(ex_t *x)
{
    switch ((m68k_op_t)x->d->op) {
    case M68K_OP_MOVEM_TO_MEM:
    case M68K_OP_MOVEP_TO_MEM:
    case M68K_OP_CP_GEN:
    case M68K_OP_CP_SAVE:
        return false;
    default:
        return is_040(x->c) && m68040_post(x->c);
    }
}

/* Any write that is not a move and no more. */
static EMU_NOINLINE bool wr_as(ex_t *x, uint32_t addr, uint32_t size, uint32_t fc,
                               bool locked, uint32_t v)
{
    own_up(x);
    return !x->bad &&
           (m68020_write(x->c, addr, size, fc, locked, x->nth, v) || leave(x));
}

static EMU_ALWAYS_INLINE bool wr(ex_t *x, uint32_t addr, uint32_t size, uint32_t v)
{
    m68k_cpu_t *const c = x->c;

    x->nth++;
    if (EMU_LIKELY(c->ext.direct) &&
        EMU_LIKELY(emu_bus_write_be_hit(c->bus, addr & c->ext.addr_mask, size, v))) {
#if EMU_HAVE_JIT
        if (EMU_UNLIKELY(c->code.on)) {
            m68k_code_wrote(c, addr, size);
        }
#endif
        return true;
    }
    return wr_as(x, addr, size, m68k_fc(c, M68K_FC_DATA), false, v);
}

/* A read-modify-write's two cycles, which are asked about as writes. */
static bool rd_locked(ex_t *x, uint32_t addr, uint32_t size, uint32_t *v)
{
    x->nth++;
    own_up(x);
    return !x->bad && m68020_read(x->c, addr, size, m68k_fc(x->c, M68K_FC_DATA), true,
                                  x->nth, v);
}

static bool wr_locked(ex_t *x, uint32_t addr, uint32_t size, uint32_t v)
{
    x->nth++;
    return wr_as(x, addr, size, m68k_fc(x->c, M68K_FC_DATA), true, v);
}

static bool push32(ex_t *x, uint32_t v)
{
    const uint32_t sp = x->c->r[M68K_SP] - 4u;

    if (!wr(x, sp, 4u, v)) {
        return false;
    }
    x->c->r[M68K_SP] = sp;
    return true;
}

static bool pop(ex_t *x, uint32_t size, uint32_t *v)
{
    if (!rd(x, x->c->r[M68K_SP], size, M68K_FC_DATA, v)) {
        return false;
    }
    x->c->r[M68K_SP] += size;
    return true;
}

/* ------------------------------------------------------------------ */
/* Exceptions of an instruction's own                                  */
/* ------------------------------------------------------------------ */

static bool user(const m68k_cpu_t *c)
{
    return (c->sr_sys & M68K_SR_S) == 0u;
}

/* In the instruction's place: its own address is stacked. */
static EMU_COLD_NOINLINE bool refuse(ex_t *x, uint32_t vector)
{
    if (!x->bad) {
        x->c->exc_group = 1u;
        (void)m68020_exception(x->c, vector, x->pc, M68020_FRAME_FOUR, 0u);
    }
    return false;
}

/* After it: the next one's, and in a frame of six words its own too. */
static EMU_COLD_NOINLINE bool trap(ex_t *x, uint32_t vector, uint32_t format)
{
    if (!x->bad) {
        x->c->exc_group = 2u;
        (void)m68020_exception(x->c, vector, next_pc(x), format, x->pc);
    }
    return false;
}

/* Go on at `to`: an odd one is this instruction's fault. */
static EMU_ALWAYS_INLINE bool jump(ex_t *x, uint32_t to)
{
    if (EMU_UNLIKELY((to & 1u) != 0u)) {
        if (!x->bad) {
            x->c->ext.fault = (m68020_fault_t){
                .kind = M68020_FAULT_ODD,
                .size = 2u,
                .fc = (uint8_t)m68k_fc(x->c, M68K_FC_PROGRAM),
                .addr = to,
            };
        }
        return false;
    }
    x->c->pc = to;
    x->c->ext.flow = true;
    return true;
}

/* ------------------------------------------------------------------ */
/* Addressing modes                                                    */
/* ------------------------------------------------------------------ */

static uint32_t index_of(const ex_t *x, uint32_t e)
{
    const uint32_t xn = x->c->r[e >> 12];

    return (((e & 0x0800u) != 0u) ? xn : (uint32_t)emu_sext(xn & 0xFFFFu, 16u))
           << ((e >> 9) & 3u);
}

/* Nothing, a word or a long word, by the two low bits of its size field. */
static uint32_t displacement(ex_t *x, uint32_t size)
{
    return (size == 2u) ? (uint32_t)emu_sext(ext16(x), 16u) : (size == 3u) ? ext32(x) : 0u;
}

/*
 * The full format (PRM 2.3): any of base, index and displacements left out,
 * and a pointer in memory read on the way, before the index or after it.
 * The combinations the manual reserves are read as those without what they
 * do not say.
 */
static EMU_NOINLINE bool full_format(ex_t *x, uint32_t e, uint32_t base, uint32_t space,
                                     uint32_t *addr)
{
    const uint32_t how = e & 7u;
    const uint32_t xn = ((e & 0x40u) != 0u) ? 0u : index_of(x, e);
    uint32_t a = ((e & 0x80u) != 0u) ? 0u : base;

    a += displacement(x, (e >> 4) & 3u);
    if ((how & 3u) == 0u) {
        *addr = a + xn;
        return true;
    }
    {
        const bool after = (how & 4u) != 0u;
        /* fetched before the pointer is read: it is a word of the program */
        const uint32_t outer = displacement(x, how & 3u);
        uint32_t pointer;

        if (!rd(x, after ? a : a + xn, 4u, space, &pointer)) {
            return false;
        }
        *addr = pointer + outer + (after ? xn : 0u);
        return true;
    }
}

static EMU_ALWAYS_INLINE bool indexed(ex_t *x, uint32_t base, uint32_t space, uint32_t *addr)
{
    const uint32_t e = ext16(x);

    if (EMU_LIKELY((e & 0x0100u) == 0u)) {
        *addr = base + (uint32_t)emu_sext(e & 0xFFu, 8u) + index_of(x, e);
        return true;
    }
    return full_format(x, e, base, space, addr);
}

/*
 * A memory operand's address, and its address register moved already: an
 * instruction that is refused takes it back. False when a pointer on the way
 * was refused.
 */
static EMU_ALWAYS_INLINE bool ea_addr(ex_t *x, uint32_t ea, uint32_t step, uint32_t *space,
                                      uint32_t *addr)
{
    uint32_t *const an = &x->c->r[M68K_A0 + M68K_EA_REG(ea)];

    *space = M68K_FC_DATA;
    switch (M68K_EA_MODE(ea)) {
    case 2:
        *addr = *an;
        return true;
    case 3:
        *addr = *an;
        *an += step;
        return true;
    case 4:
        *an -= step;
        *addr = *an;
        return true;
    case 5:
        *addr = *an + (uint32_t)emu_sext(ext16(x), 16u);
        return true;
    case 6:
        return indexed(x, *an, M68K_FC_DATA, addr);
    default:
        if (ea == M68K_EA_ABS_W) {
            *addr = (uint32_t)emu_sext(ext16(x), 16u);
        } else if (ea == M68K_EA_ABS_L) {
            *addr = ext32(x);
        } else {
            /* the pc a displacement is from is its own word's */
            const uint32_t base = next_pc(x);

            *space = M68K_FC_PROGRAM;
            if (ea == M68K_EA_PC_DISP) {
                *addr = base + (uint32_t)emu_sext(ext16(x), 16u);
            } else {
                return indexed(x, base, M68K_FC_PROGRAM, addr);
            }
        }
        return true;
    }
}

/* An address and nothing at it: LEA, PEA, the jumps, the bit fields. */
static bool address(ex_t *x, uint32_t ea, uint32_t *addr)
{
    uint32_t space;

    return ea_addr(x, ea, 0u, &space, addr);
}

/* A source operand, zero-extended to 32 bits. */
static EMU_ALWAYS_INLINE bool src(ex_t *x, uint32_t ea, uint32_t size, uint32_t *v)
{
    uint32_t space;
    uint32_t addr;

    if (M68K_EA_MODE(ea) < 2u) {
        *v = x->c->r[ea] & mask_of(size); /* Dn is 0 to 7, An 8 to 15 */
        return true;
    }
    if (ea == M68K_EA_IMM) {
        *v = (size == 4u) ? ext32(x) : (ext16(x) & mask_of(size));
        return true;
    }
    if (ea == M68K_EA_QUICK) {
        *v = (uint32_t)x->d->quick & mask_of(size);
        return true;
    }
    return ea_addr(x, ea, step_of(M68K_EA_REG(ea), size), &space, &addr) &&
           rd(x, addr, size, space, v);
}

static EMU_ALWAYS_INLINE void set_dn(m68k_cpu_t *c, uint32_t n, uint32_t size, uint32_t v)
{
    const uint32_t m = mask_of(size);

    c->r[n] = (c->r[n] & ~m) | (v & m);
}

/* A destination that is read, computed on and written: its value, and where
 * it goes. */
static EMU_ALWAYS_INLINE bool rmw_read(ex_t *x, uint32_t ea, uint32_t size, uint32_t *addr,
                                       uint32_t *v)
{
    uint32_t space;

    if (M68K_EA_MODE(ea) == 0u) {
        *v = x->c->r[ea] & mask_of(size);
        return true;
    }
    return ea_addr(x, ea, step_of(M68K_EA_REG(ea), size), &space, addr) &&
           rd(x, *addr, size, space, v);
}

static EMU_ALWAYS_INLINE bool rmw_write(ex_t *x, uint32_t ea, uint32_t size, uint32_t addr,
                                        uint32_t v)
{
    if (M68K_EA_MODE(ea) == 0u) {
        set_dn(x->c, ea, size, v);
        return true;
    }
    return wr(x, addr, size, v);
}

/* A destination that is only written. */
static EMU_ALWAYS_INLINE bool put(ex_t *x, uint32_t ea, uint32_t size, uint32_t v)
{
    uint32_t space;
    uint32_t addr;

    if (M68K_EA_MODE(ea) == 0u) {
        set_dn(x->c, ea, size, v);
        return true;
    }
    return ea_addr(x, ea, step_of(M68K_EA_REG(ea), size), &space, &addr) &&
           wr(x, addr, size, v);
}

/* ------------------------------------------------------------------ */
/* Multiplies and divides                                              */
/* ------------------------------------------------------------------ */

/* MULU.L and MULS.L: 32 bits of the product, or 64 in two registers. */
static EMU_NOINLINE bool multiply_long(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const uint32_t e = ext16(x);
    const uint32_t dl = (e >> 12) & 7u;
    const bool sgn = (e & 0x0800u) != 0u;
    uint64_t p;
    uint32_t s;
    uint32_t over = 0u;

    if (!src(x, x->d->src, 4u, &s)) {
        return false;
    }
    p = sgn ? (uint64_t)((int64_t)(int32_t)s * (int32_t)c->r[dl])
            : (uint64_t)s * c->r[dl];
    if ((e & 0x0400u) != 0u) {
        c->r[e & 7u] = (uint32_t)(p >> 32);
        c->ccr = ((uint32_t)(p >> 32) & M68K_F_N) | ((p == 0u) ? M68K_F_Z : 0u);
    } else {
        if (sgn ? (int64_t)p != (int32_t)(uint32_t)p : (p >> 32) != 0u) {
            over = M68K_F_V;
        }
        c->ccr = flags_nz((uint32_t)p, 4u) | over;
    }
    c->r[dl] = (uint32_t)p; /* over the high half, where they are one */
    return true;
}

/* An overflow leaves the registers, and sets V; N and Z, which the manual
 * leaves undefined, stay as they were. */
static void overflowed(m68k_cpu_t *c)
{
    c->ccr = (c->ccr & (M68K_F_N | M68K_F_Z)) | M68K_F_V;
}

static EMU_NOINLINE bool divide_long(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const uint32_t e = ext16(x);
    const uint32_t dq = (e >> 12) & 7u;
    const uint32_t dr = e & 7u;
    const bool wide = (e & 0x0400u) != 0u;
    uint32_t s;
    uint32_t q;
    uint32_t rem;

    if (!src(x, x->d->src, 4u, &s)) {
        return false;
    }
    if (s == 0u) {
        c->ccr &= ~M68K_F_C;
        return trap(x, M68K_VEC_ZERO_DIVIDE, M68020_FRAME_SIX);
    }
    if ((e & 0x0800u) != 0u) {
        const int64_t n = wide ? (int64_t)(((uint64_t)c->r[dr] << 32) | c->r[dq])
                               : (int64_t)(int32_t)c->r[dq];
        const int64_t by = (int32_t)s;
        /* $8000000000000000 by -1 is not to be computed */
        const int64_t qq = (by == -1) ? (int64_t)(0u - (uint64_t)n) : n / by;

        if (qq != (int32_t)(uint32_t)(uint64_t)qq || (by == -1 && n == INT64_MIN)) {
            overflowed(c);
            return true;
        }
        q = (uint32_t)(uint64_t)qq;
        rem = (uint32_t)((uint64_t)n - (uint64_t)qq * (uint64_t)by);
    } else {
        const uint64_t n = wide ? (((uint64_t)c->r[dr] << 32) | c->r[dq]) : c->r[dq];

        if ((n / s) >> 32 != 0u) {
            overflowed(c);
            return true;
        }
        q = (uint32_t)(n / s);
        rem = (uint32_t)(n % s);
    }
    c->r[dr] = rem;
    c->r[dq] = q; /* the quotient alone, where they are one */
    c->ccr = flags_nz(q, 4u);
    return true;
}

/* A long word by a word: the quotient below, the remainder above. */
static bool divide_word(ex_t *x, bool sgn, uint32_t s)
{
    m68k_cpu_t *const c = x->c;
    uint32_t *const dn = &c->r[M68K_EA_REG(x->d->dst)];
    uint32_t q;
    uint32_t rem;
    bool fits;

    if (s == 0u) {
        c->ccr &= ~M68K_F_C;
        return trap(x, M68K_VEC_ZERO_DIVIDE, M68020_FRAME_SIX);
    }
    if (sgn) {
        const int64_t n = (int32_t)*dn;
        const int64_t by = emu_sext(s, 16u);
        const int64_t qq = n / by;

        fits = qq >= -32768 && qq <= 32767;
        q = (uint32_t)(uint64_t)qq;
        rem = (uint32_t)(uint64_t)(n % by);
    } else {
        q = *dn / s;
        rem = *dn % s;
        fits = q <= 0xFFFFu;
    }
    if (!fits) {
        overflowed(c);
        return true;
    }
    *dn = (rem << 16) | (q & 0xFFFFu);
    c->ccr = flags_nz(q, 2u);
    return true;
}

/* ------------------------------------------------------------------ */
/* Bit fields                                                          */
/* ------------------------------------------------------------------ */

/* The bytes of a field that is in memory, one to five, at the bottom of the
 * value; and back. */
static bool field_read(ex_t *x, uint32_t addr, uint32_t bytes, uint32_t space, uint64_t *v)
{
    uint64_t all = 0u;

    while (bytes != 0u) {
        const uint32_t n = (bytes >= 4u) ? 4u : (bytes >= 2u) ? 2u : 1u;
        uint32_t part;

        if (!rd(x, addr, n, space, &part)) {
            return false;
        }
        all = (all << (8u * n)) | part;
        addr += n;
        bytes -= n;
    }
    *v = all;
    return true;
}

static bool field_write(ex_t *x, uint32_t addr, uint32_t bytes, uint64_t v)
{
    while (bytes != 0u) {
        const uint32_t n = (bytes >= 4u) ? 4u : (bytes >= 2u) ? 2u : 1u;

        bytes -= n;
        if (!wr(x, addr, n, (uint32_t)(v >> (8u * bytes)) & mask_of(n))) {
            return false;
        }
        addr += n;
    }
    return true;
}

static EMU_NOINLINE bool bit_field(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const uint32_t op = x->d->op;
    const uint32_t ea = x->d->dst;
    const uint32_t e = ext16(x);
    const uint32_t dn = (e >> 12) & 7u;
    const uint32_t offset = ((e & 0x0800u) != 0u) ? c->r[(e >> 6) & 7u] : (e >> 6) & 31u;
    const uint32_t w = ((e & 0x20u) != 0u) ? c->r[e & 7u] & 31u : e & 31u;
    const uint32_t width = (w == 0u) ? 32u : w;
    const uint32_t mask = 0xFFFFFFFFu >> (32u - width);
    const bool reg = M68K_EA_MODE(ea) == 0u;
    uint64_t all;
    uint32_t down; /* bits to the right of the field */
    uint32_t bytes = 0u;
    uint32_t addr = 0u;
    uint32_t field;
    uint32_t now;

    if (reg) {
        /* a register is a ring */
        const uint32_t o = offset & 31u;
        const uint32_t v = c->r[ea];

        all = (o == 0u) ? v : (v << o) | (v >> (32u - o));
        down = 32u - width;
    } else {
        uint32_t space;

        if (!ea_addr(x, ea, 0u, &space, &addr)) {
            return false;
        }
        addr += (uint32_t)((int32_t)offset >> 3);
        bytes = ((offset & 7u) + width + 7u) / 8u;
        if (!field_read(x, addr, bytes, space, &all)) {
            return false;
        }
        down = 8u * bytes - (offset & 7u) - width;
    }
    field = (uint32_t)(all >> down) & mask;
    now = field;

    switch (op) {
    case M68K_OP_BFEXTU:
        c->r[dn] = field;
        break;
    case M68K_OP_BFEXTS:
        c->r[dn] = (uint32_t)emu_sext(field, width);
        break;
    case M68K_OP_BFFFO:
        c->r[dn] = offset + ((field == 0u) ? width
                                           : (uint32_t)__builtin_clz(field) - (32u - width));
        break;
    case M68K_OP_BFCHG:
        now = ~field & mask;
        break;
    case M68K_OP_BFCLR:
        now = 0u;
        break;
    case M68K_OP_BFSET:
        now = mask;
        break;
    case M68K_OP_BFINS:
        now = c->r[dn] & mask;
        field = now; /* its flags are what went in */
        break;
    default: /* BFTST */
        break;
    }
    if (op == M68K_OP_BFCHG || op == M68K_OP_BFCLR || op == M68K_OP_BFSET ||
        op == M68K_OP_BFINS) {
        all = (all & ~((uint64_t)mask << down)) | ((uint64_t)now << down);
        if (reg) {
            const uint32_t o = offset & 31u;
            const uint32_t v = (uint32_t)all;

            c->r[ea] = (o == 0u) ? v : (v >> o) | (v << (32u - o));
        } else if (!field_write(x, addr, bytes, all)) {
            return false;
        }
    }
    c->ccr = ((field << (32u - width)) & M68K_F_N) | ((field == 0u) ? M68K_F_Z : 0u);
    return true;
}

/* ------------------------------------------------------------------ */
/* Compare and swap, bounds                                            */
/* ------------------------------------------------------------------ */

static uint32_t compared(uint32_t s, uint32_t d, uint32_t size)
{
    return flags_sub(s, d, d - s, size);
}

static bool compare_and_swap(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const uint32_t size = x->d->size;
    const uint32_t e = ext16(x);
    const uint32_t ea = x->d->dst;
    uint32_t space;
    uint32_t addr;
    uint32_t v;

    if (!ea_addr(x, ea, step_of(M68K_EA_REG(ea), size), &space, &addr) ||
        !rd_locked(x, addr, size, &v)) {
        return false;
    }
    c->ccr = compared(c->r[e & 7u] & mask_of(size), v, size);
    if ((c->ccr & M68K_F_Z) == 0u) {
        set_dn(c, e & 7u, size, v);
        return true;
    }
    return wr_locked(x, addr, size, c->r[(e >> 6) & 7u] & mask_of(size));
}

static bool compare_and_swap_two(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const uint32_t size = x->d->size;
    const uint32_t e[2] = {ext16(x), ext16(x)};
    const uint32_t at[2] = {c->r[e[0] >> 12], c->r[e[1] >> 12]};
    uint32_t v[2];

    if (!rd_locked(x, at[0], size, &v[0]) || !rd_locked(x, at[1], size, &v[1])) {
        return false;
    }
    c->ccr = compared(c->r[e[0] & 7u] & mask_of(size), v[0], size);
    if ((c->ccr & M68K_F_Z) != 0u) {
        c->ccr = compared(c->r[e[1] & 7u] & mask_of(size), v[1], size);
    }
    if ((c->ccr & M68K_F_Z) == 0u) {
        /* the first over the second, where one register is both's */
        set_dn(c, e[1] & 7u, size, v[1]);
        set_dn(c, e[0] & 7u, size, v[0]);
        return true;
    }
    return wr_locked(x, at[0], size, c->r[(e[0] >> 6) & 7u] & mask_of(size)) &&
           wr_locked(x, at[1], size, c->r[(e[1] >> 6) & 7u] & mask_of(size));
}

/*
 * CMP2 and CHK2: outside of [lower, upper], which are signed or not as they
 * compare with each other -- one adder's carries, and no bit of the
 * instruction. N and V are the manual's to leave, and are left.
 */
static bool bounds(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const uint32_t size = x->d->size;
    const uint32_t e = ext16(x);
    const uint32_t rn = e >> 12;
    uint32_t v = c->r[rn];
    uint32_t space;
    uint32_t addr;
    uint32_t low;
    uint32_t high;
    bool out;

    if (!ea_addr(x, x->d->src, 0u, &space, &addr) || !rd(x, addr, size, space, &low) ||
        !rd(x, addr + size, size, space, &high)) {
        return false;
    }
    if (rn >= M68K_A0) {
        low = sext_of(low, size);
        high = sext_of(high, size);
    } else {
        v &= mask_of(size);
    }
    out = (low <= high) ? (v < low || v > high) : (v < low && v > high);
    c->ccr = (c->ccr & (M68K_F_N | M68K_F_V)) |
             ((v == low || v == high) ? M68K_F_Z : 0u) | (out ? M68K_F_C : 0u);
    if (out && (e & 0x0800u) != 0u) {
        return trap(x, M68K_VEC_CHK, M68020_FRAME_SIX);
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* MOVEM, MOVEP, PACK                                                  */
/* ------------------------------------------------------------------ */

/*
 * A refused MOVEM does not begin again: what it had loaded may have been
 * what its address came from. How many it had moved, and where it was, are
 * in the frame, and the registers stay as it left them (m68020_redo_t).
 *
 * A 68040's does begin again, with the address that is in its frame -- in the
 * modes where that could have come from anything but one register.
 */
static bool movem(ex_t *x, bool store)
{
    m68k_cpu_t *const c = x->c;
    m68020_redo_t *const redo = &c->ext.redo;
    const uint32_t size = x->d->size;
    const uint32_t ea = store ? x->d->dst : x->d->src;
    const uint32_t an = M68K_A0 + M68K_EA_REG(ea);
    const bool down = M68K_EA_MODE(ea) == 4u;
    const uint32_t list = ext16(x);
    const bool whole = is_040(c);
    const uint32_t before = whole ? 0u : redo->moved;
    uint32_t moved = 0u;
    uint32_t space = M68K_FC_DATA;
    uint32_t addr = c->r[an];
    uint32_t from;

    if (!down && M68K_EA_MODE(ea) != 3u && !ea_addr(x, ea, 0u, &space, &addr)) {
        return false;
    }
    if (x->bad) {
        return false; /* its own words are not all there: no address to keep */
    }
    if (redo->moved != 0u && (!whole || M68K_EA_MODE(ea) == 6u || ea == M68K_EA_PC_DISP ||
                              ea == M68K_EA_PC_INDEX)) {
        addr = redo->ea;
    }
    from = addr;
    for (uint32_t i = 0u; i < M68K_NREGS; i++) {
        uint32_t v;
        bool ok;

        if (((list >> i) & 1u) == 0u) {
            continue;
        }
        if (++moved <= before) {
            x->nth++;
            continue;
        }
        if (down) {
            const uint32_t n = 15u - i;

            /* its own register less one operand (PRM, MOVEM) */
            v = (n == an) ? c->r[an] - size : c->r[n];
            ok = wr(x, addr - size, size, v & mask_of(size));
        } else if (store) {
            ok = wr(x, addr, size, c->r[i] & mask_of(size));
        } else {
            ok = rd(x, addr, size, space, &v);
            if (ok) {
                c->r[i] = sext_of(v, size); /* a word fills a data register too */
            }
        }
        if (!ok) {
            redo->moved = whole ? 1u : (uint8_t)(moved - 1u);
            redo->ea = whole ? from : addr;
            return false;
        }
        addr += down ? 0u - size : size;
        c->cycles += whole ? 1u : 2u;
    }
    if (down || M68K_EA_MODE(ea) == 3u) {
        c->r[an] = addr; /* over what was loaded */
    }
    return true;
}

/* A register's bytes to every other address, the high one first. */
static bool movep(ex_t *x, bool store)
{
    m68k_cpu_t *const c = x->c;
    const uint32_t size = x->d->size;
    const uint32_t dn = M68K_EA_REG(store ? x->d->src : x->d->dst);
    uint32_t addr;
    uint32_t v = 0u;

    if (!address(x, store ? x->d->dst : x->d->src, &addr)) {
        return false;
    }
    for (uint32_t i = 0u; i < size; i++) {
        const uint32_t sh = 8u * (size - 1u - i);
        uint32_t b;

        if (store ? !wr(x, addr + 2u * i, 1u, (c->r[dn] >> sh) & 0xFFu)
                  : !rd(x, addr + 2u * i, 1u, M68K_FC_DATA, &b)) {
            return false;
        }
        if (!store) {
            v |= b << sh;
        }
    }
    if (!store) {
        set_dn(c, dn, size, v);
    }
    return true;
}

static bool pack(ex_t *x, bool unpack)
{
    const uint32_t adjustment = ext16(x);
    uint32_t v;

    if (!src(x, x->d->src, unpack ? 1u : 2u, &v)) {
        return false;
    }
    if (unpack) {
        v = (((v & 0xF0u) << 4) | (v & 0x0Fu)) + adjustment;
        return put(x, x->d->dst, 2u, v & 0xFFFFu);
    }
    v += adjustment;
    return put(x, x->d->dst, 1u, ((v >> 4) & 0xF0u) | (v & 0x0Fu));
}

/* ------------------------------------------------------------------ */
/* The status register, the control registers and the traps            */
/* ------------------------------------------------------------------ */

/* TRAP, whose #0 is the platform's first, as the 68000's is. */
static EMU_NOINLINE bool do_trap(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const uint32_t n = (uint32_t)x->d->quick;

    if (n == 0u && c->syscall != NULL && !user(c)) {
        emu_syscall_t sc = {
            .nr = c->r[0],
            .arg = {c->r[1], c->r[2], c->r[3], c->r[4]},
            .ret = 0u,
        };

        c->pc = next_pc(x);
        if (c->syscall((emu_cpu_t *)c, &sc, c->syscall_user)) {
            c->r[0] = sc.ret;
            return true;
        }
    }
    return trap(x, M68K_VEC_TRAP + n, M68020_FRAME_FOUR);
}

/* The bits of CACR that stay: those that clear something are read as 0. */
#define CACR_68020 0x0003u
#define CACR_68030 0x3313u
#define CACR_68040 0x80008000u

static bool control_read(const m68k_cpu_t *c, uint32_t n, uint32_t *v)
{
    const m68020_t *const e = &c->ext;

    if (is_040(c) && (n == 0x802u || m68040_mmu_get(c, n, v))) {
        return n != 0x802u; /* it has no cache address register */
    }
    switch (n) {
    case 0x000:
        *v = e->sfc;
        return true;
    case 0x001:
        *v = e->dfc;
        return true;
    case 0x002:
        *v = e->cacr;
        return true;
    case 0x800:
        *v = m68k_get_usp(c);
        return true;
    case 0x801:
        *v = e->vbr;
        return true;
    case 0x802:
        *v = e->caar;
        return true;
    case 0x803:
        *v = m68020_get_msp(c);
        return true;
    case 0x804:
        *v = m68020_get_isp(c);
        return true;
    default:
        return false;
    }
}

static bool control_write(m68k_cpu_t *c, uint32_t n, uint32_t v)
{
    m68020_t *const e = &c->ext;

    if (is_040(c) && (n == 0x802u || m68040_mmu_set(c, n, v))) {
        return n != 0x802u;
    }
    switch (n) {
    case 0x000:
        e->sfc = (uint8_t)(v & 7u);
        return true;
    case 0x001:
        e->dfc = (uint8_t)(v & 7u);
        return true;
    case 0x002:
        e->cacr = v & (is_040(c)                                ? CACR_68040
                       : (e->model == (uint8_t)M68K_MODEL_68030) ? CACR_68030
                                                                 : CACR_68020);
        return true;
    case 0x800:
        m68k_set_usp(c, v);
        return true;
    case 0x801:
        e->vbr = v;
        return true;
    case 0x802:
        e->caar = v;
        return true;
    case 0x803:
        m68020_set_msp(c, v);
        return true;
    case 0x804:
        m68020_set_isp(c, v);
        return true;
    default:
        return false;
    }
}

/* The function code an extension word names: itself, a data register's, or
 * one of the two registers there are for it. */
static uint32_t named_fc(const m68k_cpu_t *c, uint32_t e)
{
    if ((e & 0x10u) != 0u) {
        return e & 7u;
    }
    if ((e & 0x08u) != 0u) {
        return c->r[e & 7u] & 7u;
    }
    return ((e & 1u) != 0u) ? c->ext.dfc : c->ext.sfc;
}

static bool moves(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const uint32_t size = x->d->size;
    const uint32_t e = ext16(x);
    const uint32_t rn = e >> 12;
    const uint32_t ea = x->d->dst;
    uint32_t space;
    uint32_t addr;
    uint32_t v;

    if (!ea_addr(x, ea, step_of(M68K_EA_REG(ea), size), &space, &addr) || x->bad) {
        return false;
    }
    x->nth++;
    if ((e & 0x0800u) != 0u) {
        /* its own address register as it is after the step */
        return wr_as(x, addr, size, c->ext.dfc, false, c->r[rn] & mask_of(size));
    }
    own_up(x);
    if (!m68020_read(c, addr, size, c->ext.sfc, false, x->nth, &v)) {
        return false;
    }
    if (rn >= M68K_A0) {
        c->r[rn] = sext_of(v, size);
    } else {
        set_dn(c, rn, size, v);
    }
    return true;
}

/* The line that one register has the address of, or a long word of the
 * instruction; the two registers of the other form go on by one line, and
 * one that is both by one alone. */
static EMU_NOINLINE bool move16(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const uint32_t ea[2] = {x->d->src, x->d->dst};
    uint32_t addr[2];
    uint32_t next[2];
    uint32_t an[2];

    if (ea[1] == M68K_EA_NONE) {
        an[0] = M68K_A0 + M68K_EA_REG(ea[0]);
        an[1] = M68K_A0 + ((ext16(x) >> 12) & 7u);
        for (uint32_t i = 0u; i < 2u; i++) {
            addr[i] = c->r[an[i]];
            next[i] = addr[i] + 16u;
        }
    } else {
        const uint32_t reg = (ea[0] == M68K_EA_ABS_L) ? 1u : 0u;

        an[0] = M68K_A0 + M68K_EA_REG(ea[reg]);
        an[1] = an[0];
        addr[reg] = c->r[an[0]];
        addr[1u - reg] = ext32(x);
        next[0] = addr[reg] + ((M68K_EA_MODE(ea[reg]) == 3u) ? 16u : 0u);
        next[1] = next[0];
    }
    if (x->bad || !m68040_move16(c, addr[0], addr[1])) {
        return false;
    }
    c->r[an[0]] = next[0];
    c->r[an[1]] = next[1];
    c->pc = next_pc(x);
    return true;
}

/* What needs the supervisor. */
static EMU_NOINLINE bool system_op(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const m68k_insn_t *const d = x->d;
    uint32_t v = 0u;

    if (user(c)) {
        return refuse(x, M68K_VEC_PRIVILEGE);
    }
    switch ((m68k_op_t)d->op) {
    case M68K_OP_MOVE_TO_SR:
        if (!src(x, d->src, 2u, &v)) {
            return false;
        }
        break;
    case M68K_OP_MOVE_FROM_SR:
        if (!put(x, d->dst, 2u, m68k_get_sr(c))) {
            return false;
        }
        c->pc = next_pc(x);
        return true;
    case M68K_OP_ANDI_SR:
        v = m68k_get_sr(c) & ext16(x);
        break;
    case M68K_OP_ORI_SR:
        v = m68k_get_sr(c) | ext16(x);
        break;
    case M68K_OP_EORI_SR:
        v = m68k_get_sr(c) ^ ext16(x);
        break;
    case M68K_OP_MOVE_TO_USP:
        m68k_set_usp(c, c->r[d->src]);
        c->pc = next_pc(x);
        return true;
    case M68K_OP_MOVE_FROM_USP:
        c->r[d->dst] = m68k_get_usp(c);
        c->pc = next_pc(x);
        return true;
    case M68K_OP_MOVES:
        if (!moves(x)) {
            return false;
        }
        c->pc = next_pc(x);
        return true;
    case M68K_OP_MOVEC_FROM:
    case M68K_OP_MOVEC_TO: {
        const uint32_t e = ext16(x);
        uint32_t *const rn = &c->r[e >> 12];

        if (x->bad) {
            return false;
        }
        if ((d->op == (uint8_t)M68K_OP_MOVEC_TO) ? !control_write(c, e & 0xFFFu, *rn)
                                                 : !control_read(c, e & 0xFFFu, rn)) {
            return refuse(x, M68K_VEC_ILLEGAL);
        }
        c->pc = next_pc(x);
        return true;
    }
    case M68K_OP_CACHE: /* there are none: a page's lines are only a time */
        if ((d->raw & 0x18u) == 0x10u || (d->raw & 0x38u) == 0x38u) {
            c->cycles += 257u;
        }
        c->pc = next_pc(x);
        return true;
    case M68K_OP_PFLUSH_040:
        m68040_pflush(c, (d->raw >> 3) & 3u, c->r[M68K_A0 + (d->raw & 7u)]);
        c->pc = next_pc(x);
        return true;
    case M68K_OP_PTEST_040:
        m68040_ptest(c, c->r[M68K_A0 + (d->raw & 7u)], (d->raw & 0x20u) == 0u);
        c->pc = next_pc(x);
        return true;
    case M68K_OP_STOP:
        v = ext16(x);
        if (x->bad) {
            return false;
        }
        c->state = EMU_STATE_WFI;
        c->attn.why.state = 1u;
        c->attn.why.irq = 1u; /* a line already up is taken by this mask, or not */
        break;
    case M68K_OP_RESET:
        if (c->reset_out != NULL) {
            /* the word after it, which these have fetched too: an Amiga is
             * started again by a RESET and a jump side by side, wherever they
             * are, and its ROM is at 0 from the first of them */
            const uint32_t next = next_pc(x);
            const m68020_fault_t was = c->ext.fault;
            uint16_t w;
            const bool ok = m68020_fetch(c, next, &w);

            c->ext.fault = was;
            c->reset_out(c->reset_ctx);
            if (ok) {
                m68k_keep_next(c, next, w);
                m68020_code_moved(&c->ext); /* so that it is asked for */
            }
        }
        c->cycles += (is_040(c) ? 521u : 512u) - 255u;
        c->pc = next_pc(x);
        return true;
    default: /* RTE */
        return m68020_rte(c, x->pc);
    }
    if (x->bad) {
        return false;
    }
    m68k_set_sr(c, v);
    c->ext.flow = true;
    c->pc = next_pc(x);
    return true;
}

/* ------------------------------------------------------------------ */
/* The 68030's memory management instructions                          */
/* ------------------------------------------------------------------ */

static bool mmu_op(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const uint32_t ea = x->d->dst;
    const uint32_t e = ext16(x);
    uint32_t size;
    const m68030_mmu_op_t op = m68030_mmu_decode(e, &size);
    const uint32_t mode = M68K_EA_MODE(ea);
    uint32_t space;
    uint32_t addr = 0u;

    if (user(c)) {
        return refuse(x, M68K_VEC_PRIVILEGE);
    }
    if (op == M68030_MMU_BAD) {
        return refuse(x, M68K_VEC_LINE_F);
    }
    if (op == M68030_MMU_PFLUSHA || (op == M68030_MMU_PFLUSH && (e & 0x0800u) == 0u)) {
        if (ea != 0u) {
            return refuse(x, M68K_VEC_LINE_F);
        }
    } else {
        /* control alterable, for all of them */
        if (mode < 2u || mode == 3u || mode == 4u || ea > M68K_EA_ABS_L) {
            return refuse(x, M68K_VEC_LINE_F);
        }
        if (!ea_addr(x, ea, 0u, &space, &addr) || x->bad) {
            return false;
        }
    }
    if (x->bad) {
        return false;
    }
    switch (op) {
    case M68030_MMU_PMOVE:
        if ((e & 0x0200u) != 0u) {
            const uint64_t v = m68030_mmu_get(c, e);

            return (size == 8u) ? wr(x, addr, 4u, (uint32_t)(v >> 32)) &&
                                      wr(x, addr + 4u, 4u, (uint32_t)v)
                                : wr(x, addr, size, (uint32_t)v);
        } else {
            uint32_t v;
            uint32_t low = 0u;
            uint64_t all;

            if (!rd(x, addr, (size == 8u) ? 4u : size, M68K_FC_DATA, &v) ||
                (size == 8u && !rd(x, addr + 4u, 4u, M68K_FC_DATA, &low))) {
                return false;
            }
            all = (size == 8u) ? ((uint64_t)v << 32) | low : v;
            if (!m68030_mmu_set(c, e, all)) {
                return trap(x, M68K_VEC_MMU_CONFIG, M68020_FRAME_SIX);
            }
        }
        break;
    case M68030_MMU_PFLUSHA:
        m68030_mmu_flush(&c->ext.mmu);
        m68020_remapped(c);
        break;
    case M68030_MMU_PFLUSH:
        m68030_pflush(c, e, named_fc(c, e), addr);
        break;
    case M68030_MMU_PLOAD:
        m68030_pload(c, e, named_fc(c, e), addr);
        break;
    default: { /* PTEST */
        const uint32_t last = m68030_ptest(c, e, named_fc(c, e), addr);

        if ((e & 0x0100u) != 0u) {
            c->r[M68K_A0 + ((e >> 5) & 7u)] = last;
        }
        break;
    }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* The floating-point coprocessor                                      */
/* ------------------------------------------------------------------ */

/*
 * The two parts talk through registers no program sees (MC68881 User's
 * Manual section 7, m68k_fpcir.c, which a 68000 must work by hand); here the
 * instruction is done and the talk is not, but for the order in which it asks
 * for things: what an earlier instruction left is reported first.
 */

static bool fp_modes(uint32_t ea, bool out, uint32_t bytes)
{
    const uint32_t mode = M68K_EA_MODE(ea);

    if (mode == 0u) {
        return bytes <= 4u;
    }
    if (mode == 1u) {
        return false;
    }
    return ea <= (out ? M68K_EA_ABS_L : M68K_EA_IMM);
}

/* An operand of the coprocessor's, `bytes` long: where it is. */
static bool fp_address(ex_t *x, uint32_t ea, uint32_t bytes, uint32_t *space, uint32_t *addr)
{
    return ea_addr(x, ea, (bytes == 1u) ? step_of(M68K_EA_REG(ea), 1u) : bytes, space, addr);
}

/* `*at` is its address, or zero for a register's. */
static bool fp_operand_in(ex_t *x, uint32_t ea, uint32_t bytes, uint32_t op[3], uint32_t *at)
{
    uint32_t space;
    uint32_t addr;

    *at = 0u;
    if (M68K_EA_MODE(ea) == 0u) {
        op[0] = x->c->r[ea] & mask_of(bytes);
        return true;
    }
    if (ea == M68K_EA_IMM) {
        *at = next_pc(x);
        for (uint32_t i = 0u; i < bytes; i += 4u) {
            op[i / 4u] = (bytes < 4u) ? ext16(x) & mask_of(bytes) : ext32(x);
        }
        return !x->bad;
    }
    if (!fp_address(x, ea, bytes, &space, &addr)) {
        return false;
    }
    for (uint32_t i = 0u; i < bytes; i += 4u) {
        if (!rd(x, addr + i, (bytes < 4u) ? bytes : 4u, space, &op[i / 4u])) {
            return false;
        }
    }
    *at = addr;
    return true;
}

/* The same the other way. With no operand there is an address all the same,
 * and its register has moved. */
static bool fp_operand_out(ex_t *x, uint32_t ea, uint32_t bytes, const uint32_t *op,
                           uint32_t *at)
{
    uint32_t space;
    uint32_t addr;

    *at = 0u;
    if (M68K_EA_MODE(ea) == 0u) {
        if (op != NULL) {
            set_dn(x->c, ea, bytes, op[0]);
        }
        return true;
    }
    if (!fp_address(x, ea, bytes, &space, &addr)) {
        return false;
    }
    *at = addr;
    if (op == NULL) {
        return true;
    }
    for (uint32_t i = 0u; i < bytes; i += 4u) {
        if (!wr(x, addr + i, (bytes < 4u) ? bytes : 4u, op[i / 4u])) {
            return false;
        }
    }
    return true;
}

/* FMOVEM of the data registers: the list's bits from the left are FP0 first,
 * or FP7 first for a predecrement, and memory is FP0 lowest either way. */
static bool fp_movem(ex_t *x, uint32_t cmd)
{
    m68k_cpu_t *const c = x->c;
    m68k_fpu_t *const f = &c->ext.fpu;
    const uint32_t ea = x->d->dst;
    const uint32_t mode = M68K_EA_MODE(ea);
    const bool out = (cmd & 0x2000u) != 0u;
    const bool up = (cmd & 0x1000u) != 0u;
    const uint32_t list = ((cmd & 0x0800u) != 0u ? c->r[(cmd >> 4) & 7u] : cmd) & 0xFFu;
    const uint32_t bytes = 12u * (uint32_t)__builtin_popcount(list);
    /* its progress is kept as MOVEM's is, a register at a time */
    m68020_redo_t *const redo = &c->ext.redo;
    const uint32_t before = redo->moved;
    const uint32_t an = M68K_A0 + M68K_EA_REG(ea);
    const uint32_t was = c->r[an];
    uint32_t moved = 0u;
    uint32_t space;
    uint32_t addr;

    if (mode < 2u || mode == (out ? 3u : 4u) || ea > (out ? M68K_EA_ABS_L : M68K_EA_PC_INDEX)) {
        return refuse(x, M68K_VEC_LINE_F);
    }
    if (!ea_addr(x, ea, bytes, &space, &addr) || x->bad) {
        return false;
    }
    if (before != 0u) {
        addr = redo->ea;
    }
    for (uint32_t n = 0u; n < 8u; n++) {
        uint32_t w[3];

        if (((list >> (up ? 7u - n : n)) & 1u) == 0u) {
            continue;
        }
        if (++moved <= before) {
            x->nth += 3u;
            continue;
        }
        if (out) {
            m68k_fpu_get_reg(f, n, w);
        }
        for (uint32_t i = 0u; i < 3u; i++) {
            if (out ? !wr(x, addr + 4u * i, 4u, w[i])
                    : !rd(x, addr + 4u * i, 4u, space, &w[i])) {
                c->r[an] = was;
                if (!is_040(c)) { /* which begins it again (8.4.6.1) */
                    redo->moved = (uint8_t)(moved - 1u);
                    redo->ea = addr;
                }
                return false;
            }
        }
        if (!out) {
            m68k_fpu_set_reg(f, n, w);
        }
        addr += 12u;
        c->cycles += is_040(c) ? 3u : 12u;
    }
    if (is_040(c)) {
        c->cycles += 13u; /* 17 for one, 3 for each other (10.7.2) */
    }
    return true;
}

/* FMOVE and FMOVEM of the control registers, always in the one order. */
static bool fp_control(ex_t *x, uint32_t cmd)
{
    m68k_fpu_t *const f = &x->c->ext.fpu;
    const uint32_t ea = x->d->dst;
    const uint32_t mode = M68K_EA_MODE(ea);
    const bool out = (cmd & 0x2000u) != 0u;
    const uint32_t select = (cmd >> 10) & 7u;
    const uint32_t which = (select == 0u) ? 1u : select;
    const uint32_t bytes = 4u * (uint32_t)__builtin_popcount(which);
    uint32_t w[3] = {0u, 0u, 0u};
    uint32_t n = 0u;
    uint32_t at;

    if (is_040(x->c)) {
        x->c->cycles += bytes / 2u; /* 2 for each, and the instruction's 1 */
    }
    if ((mode < 2u && bytes != 4u) || (mode == 1u && which != 1u) ||
        ea > (out ? M68K_EA_ABS_L : M68K_EA_IMM)) {
        return refuse(x, M68K_VEC_LINE_F);
    }
    if (out) {
        for (uint32_t bit = 4u; bit != 0u; bit >>= 1) {
            if ((which & bit) != 0u) {
                w[n++] = m68k_fpu_get_control(f, bit);
            }
        }
        if (mode < 2u) {
            x->c->r[ea] = w[0];
            return true;
        }
        return fp_operand_out(x, ea, bytes, w, &at);
    }
    if (mode < 2u) {
        w[0] = x->c->r[ea];
    } else if (!fp_operand_in(x, ea, bytes, w, &at)) {
        return false;
    }
    if (x->bad) {
        return false;
    }
    for (uint32_t bit = 4u; bit != 0u; bit >>= 1) {
        if ((which & bit) != 0u) {
            m68k_fpu_set_control(f, bit, w[n++]);
        }
    }
    return true;
}

/* After the instruction, in a 68040's frame that has its operand's address.
 * It is not traced: that is the handler's to see to (8.4.6.2). */
static EMU_COLD_NOINLINE bool trap_040(ex_t *x, uint32_t vector, uint32_t format, uint32_t at)
{
    x->c->exc_group = 1u;
    (void)m68020_exception(x->c, vector, next_pc(x), format, at);
    return false;
}

/* The same instructions in a 68040, which has its own unit and does the
 * commoner ones (m68040_fpu.c). */
static bool fp_arithmetic_040(ex_t *x, uint32_t cmd)
{
    m68k_cpu_t *const c = x->c;
    m68k_fpu_t *const f = &c->ext.fpu;
    const uint32_t ea = x->d->dst;
    const bool store = (cmd >> 13) == M68K_FPC_STORE;
    const bool constant = m68k_fpu_is_constant(cmd);
    const uint32_t bytes = m68k_fpu_bytes[(cmd >> 10) & 7u];
    const uint32_t vector = m68040_fpu_report(f);
    m68040_fp_t has = M68040_FP_NATIVE;
    uint32_t op[3] = {0u, 0u, 0u};
    uint32_t at = 0u;

    if (vector != 0u) {
        return refuse(x, vector);
    }
    if (!store) {
        has = ((cmd >> 13) == M68K_FPC_UNDEFINED) ? M68040_FP_ILLEGAL : m68040_fpu_has(cmd);
    }
    if (has == M68040_FP_ILLEGAL || (constant && ea != 0u) ||
        ((store || (cmd >> 13) == M68K_FPC_EA) && !constant && !fp_modes(ea, store, bytes))) {
        return refuse(x, M68K_VEC_LINE_F);
    }
    if (store) {
        const m68k_fpu_t was = *f;
        bool stored;
        uint32_t after;

        m68k_fpu_set_control(f, 1u, x->pc);
        after = m68040_fpu_store(f, cmd, op, &stored);
        if (!fp_operand_out(x, ea, bytes, stored ? op : NULL, &at) || x->bad) {
            *f = was;
            return false;
        }
        c->cycles += m68040_fpu_cycles(cmd);
        return after == 0u || trap_040(x, after, M68040_FRAME_POST, at);
    }
    if ((cmd >> 13) == M68K_FPC_EA && !constant && !fp_operand_in(x, ea, bytes, op, &at)) {
        return false;
    }
    if (x->bad) {
        return false;
    }
    m68k_fpu_set_control(f, 1u, x->pc);
    if (has == M68040_FP_MISSING) {
        m68040_fpu_missing(f, cmd, op);
        return trap_040(x, M68K_VEC_LINE_F, M68020_FRAME_SIX, at);
    }
    m68040_fpu_operate(f, cmd, op);
    c->cycles += m68040_fpu_cycles(cmd);
    return true;
}

static EMU_NOINLINE bool fp_general(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    m68k_fpu_t *const f = &c->ext.fpu;
    const uint32_t ea = x->d->dst;
    const uint32_t cmd = ext16(x);
    const uint32_t class = cmd >> 13;
    const uint32_t format = (cmd >> 10) & 7u;
    const uint32_t bytes = m68k_fpu_bytes[format];
    uint32_t op[3] = {0u, 0u, 0u};
    uint32_t vector;
    uint32_t at;

    if (x->bad) {
        return false;
    }
    if (class >= M68K_FPC_CR_IN) {
        if (is_040(c)) {
            c->ext.flow = true; /* which a 68040 traces with T0 (8.2.6) */
        }
        if (!((class >= M68K_FPC_MOVEM_IN) ? fp_movem(x, cmd) : fp_control(x, cmd))) {
            return false;
        }
        f->null = false; /* a store of a register too: "nonconditional" (9.8) */
        return true;
    }
    if (is_040(c)) {
        return fp_arithmetic_040(x, cmd);
    }
    vector = m68k_fpu_report(f);
    if (vector != 0u) {
        return refuse(x, vector);
    }
    if (class == M68K_FPC_UNDEFINED ||
        (class <= M68K_FPC_EA && !m68k_fpu_is_constant(cmd) && (cmd & 0x40u) != 0u)) {
        return refuse(x, M68K_VEC_LINE_F);
    }
    if (class != M68K_FPC_REG && !m68k_fpu_is_constant(cmd) &&
        !fp_modes(ea, class == M68K_FPC_STORE, bytes)) {
        return refuse(x, M68K_VEC_LINE_F);
    }
    if (class == M68K_FPC_STORE) {
        const m68k_fpu_t was = *f;

        if ((f->fpcr & M68K_FPEXC_ARITHMETIC) != 0u) {
            m68k_fpu_set_control(f, 1u, x->pc);
        }
        vector = m68k_fpu_store(f, cmd,
                                (format == M68K_FPF_PD) ? c->r[(cmd >> 4) & 7u] : 0u, op);
        if (!fp_operand_out(x, ea, bytes, op, &at) || x->bad) {
            *f = was;
            return false;
        }
        c->cycles += m68k_fpu_periods(cmd);
        return (vector == 0u) || trap(x, vector, M68020_FRAME_MID);
    }
    if (class == M68K_FPC_EA && !m68k_fpu_is_constant(cmd) &&
        !fp_operand_in(x, ea, bytes, op, &at)) {
        return false;
    }
    if (x->bad) {
        return false;
    }
    if ((f->fpcr & M68K_FPEXC_ARITHMETIC) != 0u) {
        m68k_fpu_set_control(f, 1u, x->pc);
    }
    (void)m68k_fpu_operate(f, cmd, op);
    c->cycles += m68k_fpu_periods(cmd);
    return true;
}

/* A predicate asked; false when the answer is an exception. */
static bool fp_condition(ex_t *x, uint32_t predicate, bool *yes)
{
    m68k_fpu_t *const f = &x->c->ext.fpu;
    uint32_t vector;

    if (x->bad) {
        return false;
    }
    vector = m68k_fpu_report(f);
    if (vector == 0u && (predicate & 0x20u) != 0u) {
        vector = M68K_VEC_LINE_F;
    }
    if (vector == 0u) {
        vector = m68k_fpu_condition(f, predicate & 0x1Fu, yes);
    }
    if (vector != 0u) {
        return refuse(x, vector);
    }
    return true;
}

static bool fp_save(ex_t *x)
{
    m68k_fpu_t *const f = &x->c->ext.fpu;
    const uint32_t ea = x->d->dst;
    const m68k_fpu_t was = *f;
    uint32_t w[M68K_FPU_FRAME_WORDS];
    const uint32_t n = m68k_fpu_save(f, w);
    uint32_t space;
    uint32_t addr;
    bool ok = ea_addr(x, ea, 4u * n, &space, &addr);

    for (uint32_t i = 0u; i < n && ok; i++) {
        ok = wr(x, addr + 4u * i, 4u, w[i]);
    }
    if (!ok || x->bad) {
        *f = was;
        return false;
    }
    return true;
}

static bool fp_restore(ex_t *x)
{
    m68k_fpu_t *const f = &x->c->ext.fpu;
    const uint32_t ea = x->d->src;
    uint32_t w[M68K_FPU_FRAME_WORDS];
    int32_t n;
    uint32_t space;
    uint32_t addr;

    if (!ea_addr(x, ea, 0u, &space, &addr) || !rd(x, addr, 4u, space, &w[0])) {
        return false;
    }
    n = m68k_fpu_frame_words(f, w[0]);
    if (n < 0) {
        return refuse(x, M68K_VEC_FORMAT_ERROR);
    }
    for (uint32_t i = 1u; i <= (uint32_t)n; i++) {
        if (!rd(x, addr + 4u * i, 4u, space, &w[i])) {
            return false;
        }
    }
    if (x->bad) {
        return false;
    }
    if (M68K_EA_MODE(ea) == 3u) {
        x->c->r[M68K_A0 + M68K_EA_REG(ea)] = addr + 4u * ((uint32_t)n + 1u);
    }
    m68k_fpu_restore(f, w);
    return true;
}

/* The F-line: which coprocessor, and what kind of instruction. */
static EMU_NOINLINE bool coprocessor(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const m68k_insn_t *const d = x->d;
    bool yes = false;

    if ((d->raw & 0x0E00u) == 0u) {
        if (!mmu_op(x)) {
            return false;
        }
        c->pc = next_pc(x);
        return !x->bad;
    }
    if (c->ext.fpu.model == (uint8_t)M68K_FPU_NONE) {
        return refuse(x, M68K_VEC_LINE_F);
    }
    switch ((m68k_op_t)d->op) {
    case M68K_OP_CP_GEN:
        if (!fp_general(x)) {
            return false;
        }
        break;
    case M68K_OP_CP_SCC:
        if (!fp_condition(x, ext16(x), &yes) || !put(x, d->dst, 1u, yes ? 0xFFu : 0u)) {
            return false;
        }
        break;
    case M68K_OP_CP_DBCC: {
        const uint32_t predicate = ext16(x);
        const uint32_t from = next_pc(x);
        const uint32_t to = from + (uint32_t)emu_sext(ext16(x), 16u);

        if (!fp_condition(x, predicate, &yes)) {
            return false;
        }
        if (!yes) {
            const uint32_t n = (c->r[d->src] - 1u) & 0xFFFFu;

            set_dn(c, d->src, 2u, n);
            if (n != 0xFFFFu) {
                return jump(x, to);
            }
        }
        break;
    }
    case M68K_OP_CP_TRAPCC: {
        const uint32_t predicate = ext16(x);

        for (uint32_t i = 2u; i < d->words; i++) {
            (void)ext16(x);
        }
        if (!fp_condition(x, predicate, &yes)) {
            return false;
        }
        if (yes) {
            return trap(x, M68K_VEC_TRAPV, M68020_FRAME_SIX);
        }
        break;
    }
    case M68K_OP_CP_BCC: {
        const uint32_t from = next_pc(x);
        const uint32_t to =
            from + ((d->size == 4u) ? ext32(x) : (uint32_t)emu_sext(ext16(x), 16u));

        if (!fp_condition(x, d->raw & 0x3Fu, &yes)) {
            return false;
        }
        if (yes) {
            return jump(x, to);
        }
        break;
    }
    default:
        if (user(c)) {
            return refuse(x, M68K_VEC_PRIVILEGE);
        }
        if (!((d->op == (uint8_t)M68K_OP_CP_SAVE) ? fp_save(x) : fp_restore(x))) {
            return false;
        }
        break;
    }
    c->pc = next_pc(x);
    return true;
}

/* ------------------------------------------------------------------ */
/* One instruction                                                     */
/* ------------------------------------------------------------------ */

static EMU_ALWAYS_INLINE bool exec(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const m68k_insn_t *const d = x->d;
    const uint32_t size = d->size;
    uint32_t addr = 0u;
    uint32_t s;
    uint32_t v;
    uint32_t r;

    switch ((m68k_op_t)d->op) {
    case M68K_OP_MOVE:
        if (!src(x, d->src, size, &v) || !put(x, d->dst, size, v)) {
            return false;
        }
        c->ccr = flags_nz(v, size);
        break;
    case M68K_OP_MOVEA:
        if (!src(x, d->src, size, &v)) {
            return false;
        }
        c->r[d->dst] = sext_of(v, size);
        break;
    case M68K_OP_MOVEQ:
        v = (uint32_t)(int32_t)d->quick;
        c->r[d->dst] = v;
        c->ccr = flags_nz(v, 4u);
        break;
    case M68K_OP_MOVEM_TO_MEM:
    case M68K_OP_MOVEM_TO_REG:
        if (!movem(x, d->op == (uint8_t)M68K_OP_MOVEM_TO_MEM)) {
            return false;
        }
        break;
    case M68K_OP_MOVEP_TO_MEM:
    case M68K_OP_MOVEP_TO_REG:
        if (!movep(x, d->op == (uint8_t)M68K_OP_MOVEP_TO_MEM)) {
            return false;
        }
        break;
    case M68K_OP_LEA:
        if (!address(x, d->src, &addr)) {
            return false;
        }
        c->r[d->dst] = addr;
        break;
    case M68K_OP_PEA:
        if (!address(x, d->src, &addr) || !push32(x, addr)) {
            return false;
        }
        break;
    case M68K_OP_LINK:
        /* its displacement has been fetched before what is written may be
         * over it; and A7 is stored less four, when it is the register */
        v = (size == 4u) ? ext32(x) : (uint32_t)emu_sext(ext16(x), 16u);
        c->r[M68K_SP] -= 4u;
        if (!wr(x, c->r[M68K_SP], 4u, c->r[d->src])) {
            return false;
        }
        c->r[d->src] = c->r[M68K_SP];
        c->r[M68K_SP] += v;
        break;
    case M68K_OP_UNLK:
        c->r[M68K_SP] = c->r[d->src];
        if (!pop(x, 4u, &v)) {
            return false;
        }
        c->r[d->src] = v;
        break;
    case M68K_OP_EXG:
        v = c->r[d->src];
        c->r[d->src] = c->r[d->dst];
        c->r[d->dst] = v;
        break;
    case M68K_OP_SWAP:
        v = (c->r[d->dst] >> 16) | (c->r[d->dst] << 16);
        c->r[d->dst] = v;
        c->ccr = flags_nz(v, 4u);
        break;

    case M68K_OP_ADD:
        if (!src(x, d->src, size, &s) || !rmw_read(x, d->dst, size, &addr, &v)) {
            return false;
        }
        r = v + s;
        if (!rmw_write(x, d->dst, size, addr, r & mask_of(size))) {
            return false;
        }
        set_with_x(c, flags_add(s, v, r, size));
        break;
    case M68K_OP_SUB:
        if (!src(x, d->src, size, &s) || !rmw_read(x, d->dst, size, &addr, &v)) {
            return false;
        }
        r = v - s;
        if (!rmw_write(x, d->dst, size, addr, r & mask_of(size))) {
            return false;
        }
        set_with_x(c, flags_sub(s, v, r, size));
        break;
    case M68K_OP_CMP:
        if (!src(x, d->src, size, &s) || !src(x, d->dst, size, &v)) {
            return false;
        }
        c->ccr = flags_sub(s, v, v - s, size);
        break;
    case M68K_OP_ADDA:
    case M68K_OP_SUBA:
        if (!src(x, d->src, size, &v)) {
            return false;
        }
        v = sext_of(v, size);
        c->r[d->dst] += (d->op == (uint8_t)M68K_OP_ADDA) ? v : 0u - v;
        break;
    case M68K_OP_CMPA:
        if (!src(x, d->src, size, &s)) {
            return false;
        }
        s = sext_of(s, size);
        v = c->r[d->dst];
        c->ccr = flags_sub(s, v, v - s, 4u);
        break;
    case M68K_OP_ADDX:
    case M68K_OP_SUBX: {
        const bool sub = d->op == (uint8_t)M68K_OP_SUBX;

        if (!src(x, d->src, size, &s) || !rmw_read(x, d->dst, size, &addr, &v)) {
            return false;
        }
        r = sub ? v - s - c->x : v + s + c->x;
        if (!rmw_write(x, d->dst, size, addr, r & mask_of(size))) {
            return false;
        }
        set_extended(c, sub ? flags_sub(s, v, r, size) : flags_add(s, v, r, size));
        break;
    }
    case M68K_OP_NEG:
    case M68K_OP_NEGX: {
        const bool ext = d->op == (uint8_t)M68K_OP_NEGX;
        uint32_t f;

        if (!rmw_read(x, d->dst, size, &addr, &v)) {
            return false;
        }
        r = 0u - v - (ext ? c->x : 0u);
        if (!rmw_write(x, d->dst, size, addr, r & mask_of(size))) {
            return false;
        }
        f = flags_sub(v, 0u, r, size);
        if (ext) {
            set_extended(c, f);
        } else {
            set_with_x(c, f);
        }
        break;
    }
    case M68K_OP_MULU:
    case M68K_OP_MULS:
        if (!src(x, d->src, 2u, &s)) {
            return false;
        }
        v = c->r[d->dst];
        r = (d->op == (uint8_t)M68K_OP_MULU)
                ? s * (v & 0xFFFFu)
                : (uint32_t)((int32_t)emu_sext(s, 16u) * (int32_t)emu_sext(v & 0xFFFFu, 16u));
        c->r[d->dst] = r;
        c->ccr = flags_nz(r, 4u);
        break;
    case M68K_OP_DIVU:
    case M68K_OP_DIVS:
        if (!src(x, d->src, 2u, &s) || !divide_word(x, d->op == (uint8_t)M68K_OP_DIVS, s)) {
            return false;
        }
        break;
    case M68K_OP_MUL_L:
        if (!multiply_long(x)) {
            return false;
        }
        break;
    case M68K_OP_DIV_L:
        if (!divide_long(x)) {
            return false;
        }
        break;
    case M68K_OP_ABCD:
    case M68K_OP_SBCD:
        if (!src(x, d->src, 1u, &s) || !rmw_read(x, d->dst, 1u, &addr, &v)) {
            return false;
        }
        r = (d->op == (uint8_t)M68K_OP_ABCD) ? bcd_add(c, s, v) : bcd_sub(c, s, v);
        if (!rmw_write(x, d->dst, 1u, addr, r)) {
            return false;
        }
        break;
    case M68K_OP_NBCD:
        if (!rmw_read(x, d->dst, 1u, &addr, &v)) {
            return false;
        }
        r = bcd_sub(c, v, 0u);
        if (!rmw_write(x, d->dst, 1u, addr, r)) {
            return false;
        }
        break;
    case M68K_OP_EXT:
        v = sext_of(c->r[d->dst] & mask_of(size / 2u), size / 2u);
        set_dn(c, d->dst, size, v);
        c->ccr = flags_nz(v & mask_of(size), size);
        break;
    case M68K_OP_EXTB:
        v = sext_of(c->r[d->dst] & 0xFFu, 1u);
        c->r[d->dst] = v;
        c->ccr = flags_nz(v, 4u);
        break;

    case M68K_OP_AND:
    case M68K_OP_OR:
    case M68K_OP_EOR:
        if (!src(x, d->src, size, &s) || !rmw_read(x, d->dst, size, &addr, &v)) {
            return false;
        }
        v = (d->op == (uint8_t)M68K_OP_AND)  ? (v & s)
            : (d->op == (uint8_t)M68K_OP_OR) ? (v | s)
                                             : (v ^ s);
        if (!rmw_write(x, d->dst, size, addr, v)) {
            return false;
        }
        c->ccr = flags_nz(v, size);
        break;
    case M68K_OP_NOT:
        if (!rmw_read(x, d->dst, size, &addr, &v)) {
            return false;
        }
        v = ~v & mask_of(size);
        if (!rmw_write(x, d->dst, size, addr, v)) {
            return false;
        }
        c->ccr = flags_nz(v, size);
        break;
    case M68K_OP_CLR:
        if (!put(x, d->dst, size, 0u)) {
            return false;
        }
        c->ccr = M68K_F_Z;
        break;
    case M68K_OP_TST:
        if (!src(x, d->dst, size, &v)) {
            return false;
        }
        c->ccr = flags_nz(v, size);
        break;
    case M68K_OP_TAS:
        if (M68K_EA_MODE(d->dst) == 0u) {
            v = c->r[d->dst] & 0xFFu;
            c->r[d->dst] |= 0x80u;
        } else {
            uint32_t space;

            if (!ea_addr(x, d->dst, step_of(M68K_EA_REG(d->dst), 1u), &space, &addr) ||
                !rd_locked(x, addr, 1u, &v) || !wr_locked(x, addr, 1u, v | 0x80u)) {
                return false;
            }
        }
        c->ccr = flags_nz(v, 1u);
        break;
    case M68K_OP_SCC:
        if (!put(x, d->dst, 1u, m68k_cond(c, d->cond) ? 0xFFu : 0u)) {
            return false;
        }
        break;

    case M68K_OP_ASL:
    case M68K_OP_ASR:
    case M68K_OP_LSL:
    case M68K_OP_LSR:
    case M68K_OP_ROXL:
    case M68K_OP_ROXR:
    case M68K_OP_ROL:
    case M68K_OP_ROR: {
        const uint32_t n =
            (d->src == M68K_EA_QUICK) ? (uint32_t)d->quick : (c->r[d->src] & 63u);

        if (!rmw_read(x, d->dst, size, &addr, &v)) {
            return false;
        }
        r = shift(c, d->op, v, n, size);
        if (!rmw_write(x, d->dst, size, addr, r)) {
            return false;
        }
        break;
    }

    case M68K_OP_BTST:
    case M68K_OP_BCHG:
    case M68K_OP_BCLR:
    case M68K_OP_BSET: {
        /* the number is a word's, or a register's, modulo the operand */
        const uint32_t n = (d->src == M68K_EA_IMM) ? ext16(x) : c->r[d->src];
        const uint32_t bit = 1u << (n & (8u * size - 1u));

        if (d->op == (uint8_t)M68K_OP_BTST) {
            if (!src(x, d->dst, size, &v)) {
                return false;
            }
        } else {
            if (!rmw_read(x, d->dst, size, &addr, &v)) {
                return false;
            }
            r = (d->op == (uint8_t)M68K_OP_BCHG)   ? (v ^ bit)
                : (d->op == (uint8_t)M68K_OP_BCLR) ? (v & ~bit)
                                                   : (v | bit);
            if (!rmw_write(x, d->dst, size, addr, r)) {
                return false;
            }
        }
        c->ccr = (c->ccr & ~M68K_F_Z) | (((v & bit) == 0u) ? M68K_F_Z : 0u);
        break;
    }
    case M68K_OP_BFTST:
    case M68K_OP_BFEXTU:
    case M68K_OP_BFCHG:
    case M68K_OP_BFEXTS:
    case M68K_OP_BFCLR:
    case M68K_OP_BFFFO:
    case M68K_OP_BFSET:
    case M68K_OP_BFINS:
        if (!bit_field(x)) {
            return false;
        }
        break;

    case M68K_OP_BCC:
        if (!m68k_cond(c, d->cond)) {
            if (d->src == M68K_EA_IMM) {
                x->at += size / 2u;
            }
            break;
        }
        /* fall through */
    case M68K_OP_BRA: {
        const uint32_t from = next_pc(x);

        return jump(x, from + ((d->src == M68K_EA_QUICK) ? (uint32_t)(int32_t)d->quick
                               : (size == 4u) ? ext32(x)
                                              : (uint32_t)emu_sext(ext16(x), 16u)));
    }
    case M68K_OP_BSR: {
        const uint32_t from = next_pc(x);
        const uint32_t by = (d->src == M68K_EA_QUICK) ? (uint32_t)(int32_t)d->quick
                            : (size == 4u)            ? ext32(x)
                                                      : (uint32_t)emu_sext(ext16(x), 16u);

        return push32(x, next_pc(x)) && jump(x, from + by);
    }
    case M68K_OP_DBCC: {
        const uint32_t from = next_pc(x);
        const uint32_t by = (uint32_t)emu_sext(ext16(x), 16u);

        if (!m68k_cond(c, d->cond)) {
            const uint32_t n = (c->r[d->src] - 1u) & 0xFFFFu;

            set_dn(c, d->src, 2u, n);
            if (n != 0xFFFFu) {
                return jump(x, from + by);
            }
        }
        break;
    }
    case M68K_OP_JMP:
        return address(x, d->src, &addr) && jump(x, addr);
    case M68K_OP_JSR:
        return address(x, d->src, &addr) && push32(x, next_pc(x)) && jump(x, addr);
    case M68K_OP_RTS:
        return pop(x, 4u, &v) && jump(x, v);
    case M68K_OP_RTD: {
        const uint32_t by = (uint32_t)emu_sext(ext16(x), 16u);

        if (!pop(x, 4u, &v)) {
            return false;
        }
        c->r[M68K_SP] += by;
        return jump(x, v);
    }
    case M68K_OP_RTR:
        if (!pop(x, 2u, &s) || !pop(x, 4u, &v)) {
            return false;
        }
        m68k_set_ccr(c, s);
        return jump(x, v);
    case M68K_OP_CHK: {
        if (!src(x, d->src, size, &s)) {
            return false;
        }
        v = c->r[d->dst] & mask_of(size);
        if ((v & msb_of(size)) != 0u ||
            (int32_t)sext_of(v, size) > (int32_t)sext_of(s, size)) {
            /* Z, V and C are undefined; N says which it was */
            c->ccr = ((v & msb_of(size)) != 0u) ? M68K_F_N : 0u;
            return trap(x, M68K_VEC_CHK, M68020_FRAME_SIX);
        }
        c->ccr = (v == 0u) ? M68K_F_Z : 0u;
        break;
    }
    case M68K_OP_CHK2:
        if (!bounds(x)) {
            return false;
        }
        break;
    case M68K_OP_CAS:
        if (!compare_and_swap(x)) {
            return false;
        }
        break;
    case M68K_OP_CAS2:
        if (!compare_and_swap_two(x)) {
            return false;
        }
        break;
    case M68K_OP_PACK:
    case M68K_OP_UNPK:
        if (!pack(x, d->op == (uint8_t)M68K_OP_UNPK)) {
            return false;
        }
        break;
    case M68K_OP_TRAP:
        if (!do_trap(x)) {
            return false;
        }
        break;
    case M68K_OP_TRAPV:
        if ((c->ccr & M68K_F_V) != 0u) {
            return trap(x, M68K_VEC_TRAPV, M68020_FRAME_SIX);
        }
        break;
    case M68K_OP_TRAPCC:
        x->at = d->words; /* the operand is the handler's to look at */
        if (m68k_cond(c, d->cond)) {
            return trap(x, M68K_VEC_TRAPV, M68020_FRAME_SIX);
        }
        break;
    case M68K_OP_NOP:
        break;

    case M68K_OP_MOVE_TO_CCR:
        if (!src(x, d->src, 2u, &v)) {
            return false;
        }
        m68k_set_ccr(c, v);
        break;
    case M68K_OP_MOVE_FROM_CCR:
        if (!put(x, d->dst, 2u, m68k_get_ccr(c))) {
            return false;
        }
        break;
    case M68K_OP_ANDI_CCR:
        m68k_set_ccr(c, m68k_get_ccr(c) & ext16(x));
        break;
    case M68K_OP_ORI_CCR:
        m68k_set_ccr(c, m68k_get_ccr(c) | ext16(x));
        break;
    case M68K_OP_EORI_CCR:
        m68k_set_ccr(c, m68k_get_ccr(c) ^ ext16(x));
        break;
    case M68K_OP_MOVE_FROM_SR:
    case M68K_OP_MOVE_TO_SR:
    case M68K_OP_ANDI_SR:
    case M68K_OP_ORI_SR:
    case M68K_OP_EORI_SR:
    case M68K_OP_MOVE_TO_USP:
    case M68K_OP_MOVE_FROM_USP:
    case M68K_OP_MOVEC_FROM:
    case M68K_OP_MOVEC_TO:
    case M68K_OP_MOVES:
    case M68K_OP_STOP:
    case M68K_OP_RESET:
    case M68K_OP_RTE:
    case M68K_OP_CACHE:
    case M68K_OP_PFLUSH_040:
    case M68K_OP_PTEST_040:
        return system_op(x);
    case M68K_OP_MOVE16:
        return move16(x);

    case M68K_OP_CP_GEN:
    case M68K_OP_CP_SCC:
    case M68K_OP_CP_DBCC:
    case M68K_OP_CP_TRAPCC:
    case M68K_OP_CP_BCC:
    case M68K_OP_CP_SAVE:
    case M68K_OP_CP_RESTORE:
        return coprocessor(x);

    case M68K_OP_LINE_A:
        return refuse(x, M68K_VEC_LINE_A);
    case M68K_OP_LINE_F:
        return refuse(x, M68K_VEC_LINE_F);
    case M68K_OP_BKPT: /* nobody answers the breakpoint's cycle */
    case M68K_OP_ILLEGAL:
    case M68K_OP_COUNT:
        return refuse(x, M68K_VEC_ILLEGAL);
    }
    c->pc = next_pc(x);
    return true;
}

/* ------------------------------------------------------------------ */
/* Run loop                                                            */
/* ------------------------------------------------------------------ */

/* Decoded operation words, as the 68000's: of one model at a time. */
#define DECODE_CACHE 2048u
static m68k_insn_t g_dc[DECODE_CACHE];
static uint8_t g_dc_model;

static EMU_ALWAYS_INLINE const m68k_insn_t *decoded(uint32_t w, uint32_t model)
{
    m68k_insn_t *const e = &g_dc[(w ^ (w >> 6)) & (DECODE_CACHE - 1u)];

    if (EMU_UNLIKELY(e->raw != w || e->words == 0u)) {
        m68020_decode((uint16_t)w, (m68k_model_t)model, e);
    }
    return e;
}

/* What an instruction that is refused leaves behind it: nothing. */
typedef struct {
    uint32_t r[M68K_NREGS];
    uint32_t ccr, x, sr_sys, other_sp, third_sp;
} before_t;

static EMU_ALWAYS_INLINE void remember(const m68k_cpu_t *c, before_t *b)
{
    memcpy(b->r, c->r, sizeof(b->r));
    b->ccr = c->ccr;
    b->x = c->x;
    b->sr_sys = c->sr_sys;
    b->other_sp = c->other_sp;
    b->third_sp = c->ext.third_sp;
}

/* What a 68040 traces with T0 beside what goes elsewhere: whatever makes it
 * fetch again, or wait for what is on its way (8.2.6). */
static EMU_NOINLINE bool also_traced(const m68k_insn_t *d)
{
    switch ((m68k_op_t)d->op) {
    case M68K_OP_CAS:
    case M68K_OP_CAS2:
    case M68K_OP_CACHE:
    case M68K_OP_PFLUSH_040:
    case M68K_OP_PTEST_040:
    case M68K_OP_MOVE_TO_USP:
    case M68K_OP_MOVE_FROM_USP:
    case M68K_OP_MOVEC_FROM:
    case M68K_OP_MOVEC_TO:
    case M68K_OP_MOVES:
    case M68K_OP_NOP:
    case M68K_OP_CP_DBCC:
    case M68K_OP_CP_SAVE:
    case M68K_OP_CP_RESTORE:
        return true;
    default:
        return false;
    }
}

/* The trace of the instruction at `insn_pc`, and a fault of its frame: the
 * instruction has been done, which a 68040's says. */
static EMU_COLD_NOINLINE void traced(m68k_cpu_t *c, uint32_t insn_pc)
{
    if (m68020_exception(c, M68K_VEC_TRACE, c->pc, M68020_FRAME_SIX, insn_pc)) {
        return;
    }
    if (is_040(c)) {
        m68040_take_late(c, insn_pc, true);
    } else {
        m68020_take_fault(c, c->pc);
    }
}

/* The faults of an instruction, and of the exception it was taking. */
static EMU_COLD_NOINLINE void refused(m68k_cpu_t *c, const before_t *b, uint32_t pc,
                                      bool keep_registers)
{
    if (c->sr_sys != b->sr_sys) {
        m68k_set_sys(c, b->sr_sys);
    }
    if (!keep_registers) {
        memcpy(c->r, b->r, sizeof(b->r));
    }
    c->ccr = b->ccr;
    c->x = b->x;
    c->other_sp = b->other_sp;
    c->ext.third_sp = b->third_sp;
    if (c->state == EMU_STATE_WFI) { /* a STOP that was not all there */
        c->state = EMU_STATE_RUNNING;
        c->attn.why.state = 0u;
    }
    c->pc = pc;
    m68020_take_fault(c, pc);
}

#if EMU_ENABLE_TRACE
/* The instruction as the hooks are given it: its first four words, the first
 * in the low bits, and its whole length. A word that is not there is a zero
 * to them, and the instruction's own to find out about. */
static uint64_t hook_insn(m68k_cpu_t *c, const m68k_insn_t *d, uint32_t pc, uint32_t *len)
{
    const m68020_fault_t was = c->ext.fault;
    uint16_t w[12] = {d->raw};
    uint64_t all = d->raw;

    for (uint32_t i = 1u; i < 12u; i++) {
        if (!m68020_fetch(c, pc + 2u * i, &w[i])) {
            break;
        }
        if (i < 4u) {
            all |= (uint64_t)w[i] << (16u * i);
        }
    }
    c->ext.fault = was;
    *len = 2u * m68020_length(d, w);
    return (*len < 8u) ? all & (((uint64_t)1u << (8u * *len)) - 1u) : all;
}
#endif

/* The word a RESET left, if this is it: it runs once, and no later. Nobody
 * asks while the code is where it was, which it is not after that. */
static EMU_NOINLINE bool kept_word(m68k_cpu_t *c, uint32_t pc, uint16_t *w)
{
    const bool is = c->attn.why.held != 0u && c->held[(pc >> 1) & 1u].at == pc;

    *w = c->held[(pc >> 1) & 1u].w;
    c->attn.why.held = 0u;
    return is;
}

static EMU_ALWAYS_INLINE emu_run_reason_t run_loop(m68k_cpu_t *c, uint32_t budget,
                                                   uint32_t *retired, bool timed)
{
    m68020_t *const e = &c->ext;
    emu_run_reason_t reason = EMU_RUN_BUDGET;
    uint32_t done = 0u;

    if (g_dc_model != e->model) {
        memset(g_dc, 0, sizeof(g_dc));
        g_dc_model = e->model;
    }
    /* the host may have been at the registers, or the memory's map */
    m68020_code_moved(e);
    m68020_directly(e);

    while (done < budget && (!timed || c->cycles < c->deadline)) {
        ex_t x = {.c = c, .at = 1u};
        bool ok;
        before_t before;
        uint32_t off;
        uint32_t w;
        uint32_t tracing = 0u;
        uint16_t first;
        bool kept = false;

        if (EMU_UNLIKELY(c->attn.any != 0u) && EMU_LIKELY(!m68020_redoing(&e->redo))) {
            const m68k_look_t l = m68k_look(c);

            if (l == M68K_LOOK_STOP) {
                reason = (c->state == EMU_STATE_WFI) ? EMU_RUN_WFI : EMU_RUN_HALTED;
                break;
            }
            if (l == M68K_LOOK_TOOK) {
                done++;
                continue;
            }
        }
        if (EMU_UNLIKELY(c->attn.why.trace != 0u)) {
            tracing = c->sr_sys & (M68020_SR_T1 | M68020_SR_T0);
            e->flow = false;
        }

        x.pc = c->pc;
        off = x.pc - e->code_from;
        if (EMU_UNLIKELY(off >= e->code_span)) {
            kept = kept_word(c, x.pc, &first);
            if (!kept) {
                m68020_find_code(c, x.pc);
                off = x.pc - e->code_from;
            }
        }
        if (EMU_LIKELY(off < e->code_span)) {
            /* the span is a byte short of the memory */
            x.avail = (e->code_span + 1u - off) / 2u;
            x.p = e->code_host + off;
            w = emu_bswap(emu_host_ld16(x.p), 2u);
        } else {
            x.avail = 0u;
            x.p = NULL;
            if (!kept && !m68020_fetch(c, x.pc, &first)) {
                m68020_take_fault(c, x.pc);
                done++;
                continue;
            }
            w = first;
        }
        x.d = decoded(w, e->model);

#if EMU_ENABLE_TRACE
        if (c->trace != NULL) {
            uint32_t len;
            const uint64_t insn = hook_insn(c, x.d, x.pc, &len);

            c->trace((emu_cpu_t *)c, x.pc, insn, len, c->trace_user);
        }
#endif

        remember(c, &before);
        ok = exec(&x) && !x.bad;
        if (EMU_LIKELY(ok)) {
            c->retired++;
            m68k_spend(c, x.d->cycles);
            if (EMU_UNLIKELY(tracing != 0u)) {
                if (c->state == EMU_STATE_WFI) { /* the trace ends the wait */
                    c->state = EMU_STATE_RUNNING;
                    c->attn.why.state = 0u;
                }
                if (is_040(c) && also_traced(x.d)) {
                    e->flow = true;
                }
                if (((tracing & M68020_SR_T1) == 0u && !e->flow) ||
                    c->state != EMU_STATE_RUNNING) {
                    tracing = 0u;
                } else if (e->posted_n == 0u) {
                    traced(c, x.pc);
                }
            }
        } else if (e->fault.kind != (uint8_t)M68020_FAULT_NONE) {
            own_up(&x); /* it may have been no access: an odd pc, a word */
            refused(c, &before, x.pc, e->redo.moved != 0u && !is_040(c));
        } else if (EMU_UNLIKELY(tracing != 0u) && c->exc_group == 2u) {
            traced(c, x.pc);
        }
        if (EMU_UNLIKELY(!e->direct)) {
            if (e->posted_n != 0u) {
                m68040_take_late(c, x.pc, tracing != 0u);
            }
            /* done with, unless it is RTE that has just asked for it */
            if (x.d->op != (uint8_t)M68K_OP_RTE || !ok) {
                e->redo = (m68020_redo_t){0};
            }
            m68020_directly(e);
        }
        done++;
    }

    if (retired != NULL) {
        *retired = done;
    }
    return reason;
}

/* Not EMU_INTERP_TEXT: with all it has inlined, one of these is larger than
 * the F746's ITCM. */
emu_run_reason_t m68020_run(m68k_cpu_t *c, uint32_t budget, uint32_t *retired)
{
    return run_loop(c, budget, retired, false);
}

emu_run_reason_t m68020_run_until(m68k_cpu_t *c, uint32_t budget, uint32_t *retired)
{
    return run_loop(c, budget, retired, true);
}

#endif /* M68K_020 */
