/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_interp.c - what each MC68000 instruction does (PRM section 4), and
 * the loop that runs them.
 *
 * An instruction is whole before it starts: its length follows from the
 * operation word, so every extension word is fetched first and m68k_exec
 * is given them. An access that faults inside it leaves what was already
 * done done -- the 68000 cannot restart an instruction, and neither can a
 * handler here -- and each address register an access moves is written
 * once that access has succeeded.
 *
 * The condition codes the PRM calls undefined, the order of the two halves
 * of a long word and what a refused access leaves are a 68000's as a model
 * of its microcode has them (tests/m68k-check/sst.py), or are given a value
 * and not left to chance; which is at each of them and in
 * docs/frontend/m68k.md.
 */

#include "m68k/m68k_cpu.h"
#include "m68k/m68k_decode.h"
#include "m68k/m68k_pairstats.h"

/* One instruction being executed. */
typedef struct {
    m68k_cpu_t *c;
    const m68k_insn_t *d;
    const uint16_t *w; /* its words                    */
    uint32_t at;       /* the next extension word      */
    uint32_t pc;       /* of the instruction           */
} ex_t;

static EMU_ALWAYS_INLINE uint32_t mask_of(uint32_t size)
{
    return 0xFFFFFFFFu >> (32u - 8u * size);
}

static EMU_ALWAYS_INLINE uint32_t msb_of(uint32_t size)
{
    return 1u << (8u * size - 1u);
}

static EMU_ALWAYS_INLINE uint32_t sext_of(uint32_t v, uint32_t size)
{
    return (uint32_t)emu_sext(v, 8u * size);
}

static EMU_ALWAYS_INLINE uint32_t next_pc(const ex_t *x)
{
    return x->pc + 2u * x->d->words;
}

static EMU_ALWAYS_INLINE uint32_t ext16(ex_t *x)
{
    return x->w[x->at++];
}

static EMU_ALWAYS_INLINE uint32_t ext32(ex_t *x)
{
    const uint32_t hi = ext16(x);

    return (hi << 16) | ext16(x);
}

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

/* What an access is to its instruction: a long's low word goes first; the
 * second of two operands in memory. */
#define A_DOWN 1u
#define A_SECOND 2u

/*
 * A refused access. The manual leaves the stacked pc "unpredictable",
 * within 2 to 10 bytes of the instruction. It is how far the 68000 had
 * fetched, a rule for each addressing mode, and so are the address
 * registers already moved and the time gone by. The rules below are
 * SingleStepTests' 55,606 address errors, every one of them; a bus error is
 * the same microcode, and none of theirs.
 *
 * `past` is the stacked pc, from the instruction; `spent` the periods
 * before the access that was refused.
 */
static bool raise0(ex_t *x, uint32_t addr, uint32_t size, uint32_t how,
                   uint32_t access, uint32_t past, uint32_t spent, uint32_t raw)
{
    const bool odd = size != 1u && (addr & 1u) != 0u;

    if (size == 4u) {
        addr += !odd ? x->c->refused_at : ((how & A_DOWN) != 0u) ? 2u : 0u;
    }
    x->c->cycles += spent + 8u; /* the access itself, and its refusal */
    m68k_group0(x->c, odd ? M68K_VEC_ADDRESS_ERROR : M68K_VEC_BUS_ERROR, addr,
                access, raw, x->pc + past);
    return false;
}

/* What working out an address takes beside fetching its words. */
static uint32_t ea_idle(uint32_t ea)
{
    const uint32_t mode = M68K_EA_MODE(ea);

    return (mode == 4u || mode == 6u || ea == M68K_EA_PC_INDEX) ? 2u : 0u;
}

/* The step of (An)+ and -(An): a byte through the stack pointer moves it
 * by two, so that it stays even (PRM 2.2.4). */
static EMU_ALWAYS_INLINE uint32_t step_of(uint32_t reg, uint32_t size)
{
    return (size == 1u && reg == 7u) ? 2u : size;
}

static EMU_COLD_NOINLINE bool rd_refused(ex_t *x, uint32_t addr, uint32_t size,
                                         uint32_t space, uint32_t ea, uint32_t how)
{
    const m68k_insn_t *const d = x->d;
    const m68k_op_t op = (m68k_op_t)d->op;
    const uint32_t mode = M68K_EA_MODE(ea);
    const uint32_t access = M68K_G0_READ | m68k_fc(x->c, space);
    uint32_t *const an = &x->c->r[M68K_A0 + M68K_EA_REG(ea)];
    uint32_t spent = 4u * (x->at - 1u) + ea_idle(ea);
    uint32_t past = 2u * x->at;

    if (op == M68K_OP_MOVEM_TO_REG || op == M68K_OP_UNLK) {
        past += 2u;
    } else if (M68K_EA_MODE(d->src) == mode && M68K_EA_MODE(d->dst) == mode &&
               (mode == 3u || mode == 4u) && op != M68K_OP_MOVE) {
        /* CMPM, and the extended and decimal forms' -(An),-(An) */
        const bool second = (how & A_SECOND) != 0u;

        past = 4u;
        spent += second ? ((size == 4u) ? 8u : 4u) : 0u;
        if (mode == 3u && !second) {
            *an += (size == 4u) ? 2u : step_of(M68K_EA_REG(ea), size);
        } else if (mode == 4u && size != 4u) {
            *an -= step_of(M68K_EA_REG(ea), size);
        }
    } else if (mode == 3u) {
        *an += (size == 4u) ? 0u : step_of(M68K_EA_REG(ea), size);
    } else if (mode == 4u) {
        *an -= step_of(M68K_EA_REG(ea), size);
        past += (size == 4u) ? 0u : 2u;
    } else if (mode == 5u || mode == 6u || ea == M68K_EA_PC_DISP ||
               ea == M68K_EA_PC_INDEX) {
        past -= 2u; /* the word in its place is on its way */
    }
    return raise0(x, addr, size, how, access, past, spent, d->raw);
}

/* N and Z of what a MOVE.L was storing: the low half's, then all of it, and
 * how far it had come is the addressing modes'. */
static void half_moved(m68k_cpu_t *c, uint32_t v, uint32_t to, bool from_mem);

static EMU_COLD_NOINLINE bool wr_refused(ex_t *x, uint32_t addr, uint32_t size,
                                         uint32_t v, uint32_t ea, uint32_t how)
{
    m68k_cpu_t *const c = x->c;
    const m68k_insn_t *const d = x->d;
    const uint32_t mode = M68K_EA_MODE(ea);
    const uint32_t access = m68k_fc(c, M68K_FC_DATA);
    uint32_t spent = 4u * (x->at - 1u) + ea_idle(ea);
    uint32_t past = 2u * x->at + 2u;
    uint32_t raw = d->raw;

    if (d->op == (uint8_t)M68K_OP_MOVE) {
        const bool from_mem = M68K_EA_MODE(d->src) >= 2u && d->src != M68K_EA_IMM;
        const bool far = ea == M68K_EA_ABS_L;

        spent += ea_idle(d->src) + (from_mem ? ((size == 4u) ? 8u : 4u) : 0u);
        if (mode == 4u) {
            spent += 2u;
            if (size != 4u) { /* stored behind the fetch of the next one */
                uint16_t w;

                if (emu_bus_fetch16_be(c->bus, next_pc(x) & M68K_ADDR_MASK, &w) ==
                    EMU_FAULT_NONE) {
                    raw = w;
                }
                c->r[M68K_A0 + M68K_EA_REG(ea)] -= step_of(M68K_EA_REG(ea), size);
            }
        } else if (mode >= 5u) {
            past -= 2u;
            if (far && from_mem) { /* its second word is fetched after */
                past -= 2u;
                spent -= 4u;
            }
        }
        if (size == 4u) {
            half_moved(c, v, ea, from_mem);
        } else {
            half_moved(c, (uint32_t)emu_sext(v, 8u * size), M68K_EA_ABS_W, true);
        }
    } else if (d->op != (uint8_t)M68K_OP_MOVEM_TO_MEM) {
        /* Not asked: a store after a load, whose address is even by then,
         * and a push. The next instruction's, as after a trap. */
        past = 2u * d->words;
    } else if (mode == 4u) {
        spent -= 2u;
    }
    return raise0(x, addr, size, how, access, past, spent, raw);
}

static EMU_ALWAYS_INLINE bool rd_in(ex_t *x, uint32_t addr, uint32_t size,
                                    uint32_t space, uint32_t ea, uint32_t how,
                                    uint32_t *v)
{
    if (EMU_UNLIKELY(size != 1u && (addr & 1u) != 0u)) {
        return rd_refused(x, addr, size, space, ea, how);
    }
    if (EMU_LIKELY(emu_bus_read_be_hit(x->c->bus, addr & M68K_ADDR_MASK, size, v)) ||
        ((size == 4u && (how & A_DOWN) != 0u) ? m68k_bus_read_down(x->c, addr, v)
                                              : m68k_bus_read(x->c, addr, size, v))) {
        return true;
    }
    return rd_refused(x, addr, size, space, ea, how);
}

static EMU_ALWAYS_INLINE bool wr(ex_t *x, uint32_t addr, uint32_t size, uint32_t v,
                                 uint32_t ea, uint32_t how)
{
    if (EMU_UNLIKELY(size != 1u && (addr & 1u) != 0u)) {
        return wr_refused(x, addr, size, v, ea, how);
    }
    if (EMU_LIKELY(emu_bus_write_be_hit(x->c->bus, addr & M68K_ADDR_MASK, size, v)) ||
        ((size == 4u && (how & A_DOWN) != 0u)
             ? m68k_bus_write_down(x->c, addr, v)
             : m68k_bus_write(x->c, addr, size, v))) {
#if EMU_HAVE_JIT
        if (EMU_UNLIKELY(x->c->code.on)) {
            m68k_code_wrote(x->c, addr, size);
        }
#endif
        return true;
    }
    return wr_refused(x, addr, size, v, ea, how);
}

static bool push32(ex_t *x, uint32_t v)
{
    const uint32_t sp = x->c->r[M68K_SP] - 4u;

    if (!wr(x, sp, 4u, v, M68K_EA_NONE, 0u)) {
        return false;
    }
    x->c->r[M68K_SP] = sp;
    return true;
}

static bool pop(ex_t *x, uint32_t size, uint32_t *v)
{
    if (!rd_in(x, x->c->r[M68K_SP], size, M68K_FC_DATA, M68K_EA_NONE, 0u, v)) {
        return false;
    }
    x->c->r[M68K_SP] += size;
    return true;
}

/*
 * Go on at `to`. The 68000 fetches the target before the instruction is
 * over, so an odd one is this instruction's address error and not the
 * next one's: its frame names the jump, and only BSR has pushed anything.
 */
static EMU_COLD_NOINLINE bool jump_refused(ex_t *x, uint32_t to)
{
    /* (An), d16(An), d8(An,Xn), xxx.W, xxx.L, d16(PC), d8(PC,Xn) */
    static const uint8_t k_spent[7] = {0u, 2u, 6u, 2u, 4u, 2u, 6u};
    const uint32_t ea = x->d->src;
    const uint32_t mode = M68K_EA_MODE(ea);
    uint32_t past = 2u;
    uint32_t spent = 0u;

    switch ((m68k_op_t)x->d->op) {
    case M68K_OP_JSR:
        past = 2u * x->at;
        /* fall through */
    case M68K_OP_JMP:
        spent = k_spent[(mode == 2u) ? 0u : (mode == 7u) ? 3u + M68K_EA_REG(ea)
                                                         : mode - 4u];
        break;
    case M68K_OP_BSR:
        past = to - x->pc;
        spent = 10u;
        break;
    case M68K_OP_BRA:
        spent = 2u; /* a Bcc has them already */
        break;
    case M68K_OP_DBCC:
        past = 4u;
        spent = 2u;
        break;
    case M68K_OP_RTS:
        spent = 8u;
        break;
    case M68K_OP_RTR:
    case M68K_OP_RTE:
        spent = 12u;
        break;
    default:
        break;
    }
    return raise0(x, to, 2u, 0u, M68K_G0_READ | m68k_fc(x->c, M68K_FC_PROGRAM), past,
                  spent, x->d->raw);
}

static EMU_ALWAYS_INLINE bool jump(ex_t *x, uint32_t to)
{
    if (EMU_UNLIKELY((to & 1u) != 0u)) {
        return jump_refused(x, to);
    }
    x->c->pc = to;
    return true;
}

/* ------------------------------------------------------------------ */
/* Addressing modes                                                    */
/* ------------------------------------------------------------------ */

/* A memory operand: where, in which space, and what becomes of its
 * address register once the access has been made. */
typedef struct {
    uint32_t addr;
    uint32_t space;
    uint32_t an; /* index in r[], or M68K_NREGS for none */
    uint32_t an_new;
} mem_t;

/* d8(base,Xn): the brief extension word. Bits 10 to 8 are not looked at
 * (PRM 2.4): a scale is the 68020's. */
static uint32_t indexed(ex_t *x, uint32_t base)
{
    const uint32_t e = ext16(x);
    const uint32_t xn = x->c->r[e >> 12];

    return base + (uint32_t)emu_sext(e & 0xFFu, 8u) +
           (((e & 0x0800u) != 0u) ? xn : (uint32_t)emu_sext(xn & 0xFFFFu, 16u));
}

static EMU_ALWAYS_INLINE mem_t ea_mem(ex_t *x, uint32_t ea, uint32_t size)
{
    const uint32_t reg = M68K_EA_REG(ea);
    const uint32_t an = M68K_A0 + reg;
    const uint32_t v = x->c->r[an];
    mem_t m = {.addr = v, .space = M68K_FC_DATA, .an = M68K_NREGS, .an_new = 0u};

    switch (M68K_EA_MODE(ea)) {
    case 2:
        break;
    case 3:
        m.an = an;
        m.an_new = v + step_of(reg, size);
        break;
    case 4:
        m.an = an;
        m.an_new = v - step_of(reg, size);
        m.addr = m.an_new;
        break;
    case 5:
        m.addr = v + (uint32_t)emu_sext(ext16(x), 16u);
        break;
    case 6:
        m.addr = indexed(x, v);
        break;
    default:
        if (ea == M68K_EA_ABS_W) {
            m.addr = (uint32_t)emu_sext(ext16(x), 16u);
        } else if (ea == M68K_EA_ABS_L) {
            m.addr = ext32(x);
        } else {
            /* the pc a displacement is from is its own word's */
            const uint32_t base = x->pc + 2u * x->at;

            m.space = M68K_FC_PROGRAM;
            m.addr = (ea == M68K_EA_PC_DISP) ? base + (uint32_t)emu_sext(ext16(x), 16u)
                                             : indexed(x, base);
        }
        break;
    }
    return m;
}

static EMU_ALWAYS_INLINE void commit(ex_t *x, const mem_t *m)
{
    if (m->an != M68K_NREGS) {
        x->c->r[m->an] = m->an_new;
    }
}

/* A source operand, zero-extended to 32 bits. */
static EMU_ALWAYS_INLINE bool src_as(ex_t *x, uint32_t ea, uint32_t size, uint32_t how,
                                     uint32_t *v)
{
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
    {
        const mem_t m = ea_mem(x, ea, size);

        if (!rd_in(x, m.addr, size, m.space, ea, how, v)) {
            return false;
        }
        commit(x, &m);
        return true;
    }
}

static EMU_ALWAYS_INLINE bool src(ex_t *x, uint32_t ea, uint32_t size, uint32_t *v)
{
    return src_as(x, ea, size, 0u, v);
}

static EMU_ALWAYS_INLINE void set_dn(m68k_cpu_t *c, uint32_t n, uint32_t size, uint32_t v)
{
    const uint32_t m = mask_of(size);

    c->r[n] = (c->r[n] & ~m) | (v & m);
}

/* A destination that is read, computed on and written: its value, and
 * where it goes. */
static EMU_ALWAYS_INLINE bool rmw_read_as(ex_t *x, uint32_t ea, uint32_t size, mem_t *m,
                                          uint32_t how, uint32_t *v)
{
    if (M68K_EA_MODE(ea) == 0u) {
        *v = x->c->r[ea] & mask_of(size);
        return true;
    }
    *m = ea_mem(x, ea, size);
    return rd_in(x, m->addr, size, M68K_FC_DATA, ea, how, v);
}

static EMU_ALWAYS_INLINE bool rmw_read(ex_t *x, uint32_t ea, uint32_t size, mem_t *m,
                                       uint32_t *v)
{
    return rmw_read_as(x, ea, size, m, A_SECOND, v);
}

static EMU_ALWAYS_INLINE bool write_as(ex_t *x, uint32_t ea, uint32_t size,
                                       const mem_t *m, uint32_t how, uint32_t v)
{
    if (M68K_EA_MODE(ea) == 0u) {
        set_dn(x->c, ea, size, v);
        return true;
    }
    if (!wr(x, m->addr, size, v, ea, how)) {
        return false;
    }
    commit(x, m);
    return true;
}

/* A long goes back with its low half first. */
static EMU_ALWAYS_INLINE bool rmw_write(ex_t *x, uint32_t ea, uint32_t size,
                                        const mem_t *m, uint32_t v)
{
    return write_as(x, ea, size, m, A_DOWN, v);
}

/* The two halves of the condition codes (m68k_cpu_t). */
typedef struct {
    uint32_t ccr;
    uint32_t x;
} flags_t;

/*
 * The same where the flags came with the result: they are the
 * instruction's only once the store is made, and a store refused stacks
 * the ones there were. `was` is those.
 */
static bool rmw_write_flags(ex_t *x, uint32_t ea, uint32_t size, const mem_t *m,
                            uint32_t v, flags_t was)
{
    m68k_cpu_t *const c = x->c;
    const flags_t now = {.ccr = c->ccr, .x = c->x};

    c->ccr = was.ccr;
    c->x = was.x;
    if (!rmw_write(x, ea, size, m, v)) {
        return false;
    }
    c->ccr = now.ccr;
    c->x = now.x;
    return true;
}

/* A destination that is only written, which is MOVE's: the high half first
 * but for -(An). */
static EMU_ALWAYS_INLINE bool put(ex_t *x, uint32_t ea, uint32_t size, uint32_t v)
{
    mem_t m = {0};

    if (M68K_EA_MODE(ea) != 0u) {
        m = ea_mem(x, ea, size);
    }
    return write_as(x, ea, size, &m, (M68K_EA_MODE(ea) == 4u) ? A_DOWN : 0u, v);
}

/* ------------------------------------------------------------------ */
/* Condition codes                                                     */
/* ------------------------------------------------------------------ */

/* The top bit of a value of `size`, at the top of the word. */
static EMU_ALWAYS_INLINE uint32_t to_top(uint32_t v, uint32_t size)
{
    return v << (32u - 8u * size);
}

static EMU_ALWAYS_INLINE uint32_t flags_nz(uint32_t v, uint32_t size)
{
    const uint32_t top = to_top(v, size);

    return (top & M68K_F_N) | ((top == 0u) ? M68K_F_Z : 0u);
}

static void half_moved(m68k_cpu_t *c, uint32_t v, uint32_t to, bool from_mem)
{
    const uint32_t mode = M68K_EA_MODE(to);

    if (mode == 2u || mode == 3u || to == M68K_EA_ABS_L) {
        if (from_mem) {
            c->ccr = flags_nz(v & 0xFFFFu, 2u);
            return;
        }
        if (mode != 7u) {
            return; /* nothing yet */
        }
    }
    /* V and C are cleared after N and Z */
    c->ccr = flags_nz(v, 4u) | ((!from_mem && (mode == 5u || mode == 6u))
                                    ? (c->ccr & (M68K_F_V | M68K_F_C))
                                    : 0u);
}

/* d + s (+ carry in) = r: the carry and the overflow out of the top bit. */
static EMU_ALWAYS_INLINE uint32_t flags_add(uint32_t s, uint32_t d, uint32_t r,
                                            uint32_t size)
{
    const uint32_t c = to_top((s & d) | (~r & (s | d)), size);
    const uint32_t v = to_top((s ^ r) & (d ^ r), size);

    return flags_nz(r, size) | ((c >> 2) & M68K_F_C) | ((v >> 3) & M68K_F_V);
}

/* d - s (- borrow in) = r. */
static EMU_ALWAYS_INLINE uint32_t flags_sub(uint32_t s, uint32_t d, uint32_t r,
                                            uint32_t size)
{
    const uint32_t c = to_top((s & ~d) | (r & (s | ~d)), size);
    const uint32_t v = to_top((s ^ d) & (d ^ r), size);

    return flags_nz(r, size) | ((c >> 2) & M68K_F_C) | ((v >> 3) & M68K_F_V);
}

static EMU_ALWAYS_INLINE void set_with_x(m68k_cpu_t *c, uint32_t f)
{
    c->ccr = f;
    c->x = (f >> 29) & 1u;
}

/* The extended forms clear Z for a result that is not zero and otherwise
 * leave it, so that a chain of them says whether the whole is zero. */
static EMU_ALWAYS_INLINE void set_extended(m68k_cpu_t *c, uint32_t f)
{
    set_with_x(c, (f & ~M68K_F_Z) | (f & c->ccr & M68K_F_Z));
}

bool m68k_cond(const m68k_cpu_t *c, uint32_t cc)
{
    const uint32_t f = c->ccr;
    const bool cf = (f & M68K_F_C) != 0u;
    const bool vf = (f & M68K_F_V) != 0u;
    const bool zf = (f & M68K_F_Z) != 0u;
    const bool nf = (f & M68K_F_N) != 0u;
    bool r;

    /* in pairs, the odd one the even one's opposite */
    switch ((cc >> 1) & 7u) {
    case 0:
        r = true; /* T, F */
        break;
    case 1:
        r = !cf && !zf; /* HI, LS */
        break;
    case 2:
        r = !cf; /* CC, CS */
        break;
    case 3:
        r = !zf; /* NE, EQ */
        break;
    case 4:
        r = !vf; /* VC, VS */
        break;
    case 5:
        r = !nf; /* PL, MI */
        break;
    case 6:
        r = nf == vf; /* GE, LT */
        break;
    default:
        r = nf == vf && !zf; /* GT, LE */
        break;
    }
    return r != ((cc & 1u) != 0u);
}

/* ------------------------------------------------------------------ */
/* Decimal                                                             */
/* ------------------------------------------------------------------ */

/*
 * Two digits a byte. The PRM defines X, C and Z, for digits that are
 * digits; N, V and what a nibble past 9 gives are "undefined". What is
 * computed is the chip's adder as it has been worked out from the outside:
 * a binary sum, then 6 added to each digit that carried or passed 9, with
 * N and V those of the correction. For valid digits it is the decimal
 * result by any reading.
 */
static uint32_t bcd_add(m68k_cpu_t *c, uint32_t s, uint32_t d)
{
    const uint32_t ss = s + d + c->x;
    const uint32_t bc = ((s & d) | (~ss & (s | d))) & 0x88u;
    const uint32_t dc = (((ss + 0x66u) ^ ss) & 0x110u) >> 1;
    const uint32_t fix = (bc | dc) - ((bc | dc) >> 2);
    const uint32_t r = ss + fix;

    set_extended(c, flags_nz(r, 1u) | (((bc | (ss & ~r)) << 22) & M68K_F_C) |
                        (((~ss & r) << 21) & M68K_F_V));
    return r & 0xFFu;
}

static uint32_t bcd_sub(m68k_cpu_t *c, uint32_t s, uint32_t d)
{
    const uint32_t dd = d - s - c->x;
    const uint32_t bc = ((~d & s) | (dd & (~d | s))) & 0x88u;
    const uint32_t r = dd - (bc - (bc >> 2));

    set_extended(c, flags_nz(r, 1u) | (((bc | (~dd & r)) << 22) & M68K_F_C) |
                        (((dd & ~r) << 21) & M68K_F_V));
    return r & 0xFFu;
}

/* ------------------------------------------------------------------ */
/* Shifts and rotates                                                  */
/* ------------------------------------------------------------------ */

/*
 * `n` is 0 to 63, a count register's low six bits. By zero, C is cleared
 * -- except by ROXd, which gives it X -- and X is left alone; a rotate
 * without X never touches X.
 */
static uint32_t shift(m68k_cpu_t *c, uint32_t op, uint32_t v, uint32_t n, uint32_t size)
{
    const uint32_t bits = 8u * size;
    const uint32_t m = mask_of(size);
    const uint32_t top = msb_of(size);
    uint32_t r = v;
    uint32_t carry = 0u;
    uint32_t over = 0u;
    bool x_too = n != 0u;

    switch ((m68k_op_t)op) {
    case M68K_OP_LSL:
    case M68K_OP_ASL:
        if (n != 0u) {
            r = (n < bits) ? (v << n) & m : 0u;
            carry = (n <= bits) ? (v >> (bits - n)) & 1u : 0u;
        }
        if (op == (uint32_t)M68K_OP_ASL && n != 0u) {
            /* V: the sign was not the same all the way. The bits that pass
             * through it are the top n + 1, and once the zeros shifted in
             * are among them every bit counts and a zero with it. */
            if (n < bits) {
                /* in two steps: n + 1 is 32 for a long by 31 */
                const uint32_t seen = m & ~((m >> n) >> 1);

                over = (v & seen) != 0u && (v & seen) != seen;
            } else {
                over = v != 0u;
            }
        }
        break;
    case M68K_OP_LSR:
        if (n != 0u) {
            r = (n < bits) ? v >> n : 0u;
            carry = (n <= bits) ? (v >> (n - 1u)) & 1u : 0u;
        }
        break;
    case M68K_OP_ASR:
        if (n != 0u) {
            const int32_t sv = (int32_t)sext_of(v, size);
            const uint32_t k = (n < 32u) ? n : 31u;

            r = (uint32_t)(sv >> k) & m;
            carry = ((uint32_t)(sv >> ((n <= 32u) ? n - 1u : 31u))) & 1u;
        }
        break;
    case M68K_OP_ROL:
        x_too = false;
        if (n != 0u) {
            const uint32_t k = n & (bits - 1u);

            r = (k != 0u) ? ((v << k) | (v >> (bits - k))) & m : v;
            carry = r & 1u;
        }
        break;
    case M68K_OP_ROR:
        x_too = false;
        if (n != 0u) {
            const uint32_t k = n & (bits - 1u);

            r = (k != 0u) ? ((v >> k) | (v << (bits - k))) & m : v;
            carry = (r & top) != 0u;
        }
        break;
    default: { /* ROXL, ROXR: X is one more bit of the ring */
        const uint32_t k = n % (bits + 1u);
        uint64_t ring = ((uint64_t)c->x << bits) | v;

        if (k != 0u) {
            const uint32_t left = (op == (uint32_t)M68K_OP_ROXL) ? k : bits + 1u - k;
            const uint64_t all = ((uint64_t)1u << (bits + 1u)) - 1u;

            ring = ((ring << left) | (ring >> (bits + 1u - left))) & all;
        }
        r = (uint32_t)ring & m;
        carry = (uint32_t)(ring >> bits) & 1u;
        c->x = carry;
        x_too = false;
        break;
    }
    }
    c->ccr = flags_nz(r, size) | (carry << 29) | (over << 28);
    if (x_too) {
        c->x = carry;
    }
    return r;
}

/* ------------------------------------------------------------------ */
/* Divides                                                             */
/* ------------------------------------------------------------------ */

/* What the loop of a DIVU that fits adds: nothing for a bit carried out of
 * the top, which is a 1 at once, else 2 for a 1 and 4 for a 0. */
static uint32_t divu_steps(uint32_t n, uint32_t by)
{
    uint32_t spent = 0u;

    by <<= 16;
    for (uint32_t i = 0u; i < 15u; i++) {
        const bool out = (n >> 31) != 0u;

        n <<= 1;
        if (out) {
            n -= by;
        } else if (n >= by) {
            n -= by;
            spent += 2u;
        } else {
            spent += 4u;
        }
    }
    return spent;
}

/*
 * A 32-bit dividend by a word: the quotient below and the remainder above.
 * An overflow leaves the register and sets V; the PRM leaves N and Z
 * undefined then, and N is set and Z clear. False when it raised.
 *
 * It is a loop in the 68000 that shifts and subtracts, and its time is how
 * often it did: for DIVU 2 more a bit of the quotient that is 0, and 2
 * where the subtraction had to be tried; for DIVS 2 a bit that is 0, and
 * the signs. An overflow the high halves show is found before the loop.
 */
static bool divide(ex_t *x, bool sgn, uint32_t s)
{
    m68k_cpu_t *const c = x->c;
    uint32_t *const dn = &c->r[M68K_EA_REG(x->d->dst)];
    uint32_t q;
    uint32_t rem;
    bool fits;

    if (s == 0u) {
        c->ccr &= ~M68K_F_C; /* always cleared; the rest undefined */
        c->cycles += m68k_ea_cycles(x->d->src, 2u);
        m68k_exception(c, M68K_VEC_ZERO_DIVIDE, next_pc(x));
        return false;
    }
    if (sgn) {
        /* in 64 bits, for $80000000 by -1 */
        const int64_t n = (int32_t)*dn;
        const int64_t by = emu_sext(s, 16u);
        const int64_t qq = n / by;

        const uint32_t un = (n < 0) ? 0u - *dn : *dn;
        const uint32_t uby = (by < 0) ? 0u - (uint32_t)by : (uint32_t)by;

        fits = qq >= -32768 && qq <= 32767;
        q = (uint32_t)(uint64_t)qq;
        rem = (uint32_t)(uint64_t)(n % by); /* the dividend's sign */
        c->cycles += (n < 0) ? 18u : 16u;
        if ((un >> 16) < uby) {
            /* of the quotient's low sixteen, all but the last */
            const uint32_t ones =
                (uint32_t)__builtin_popcount((un / uby) & 0xFFFEu);

            c->cycles += 104u + 2u * (15u - ones);
            c->cycles += (by < 0) ? 2u : (n < 0) ? 4u : 0u;
        }
    } else {
        q = *dn / s;
        rem = *dn % s;
        fits = q <= 0xFFFFu;
        c->cycles += fits ? 76u + divu_steps(*dn, s) : 10u;
    }
    if (!fits) {
        c->ccr = M68K_F_N | M68K_F_V;
        return true;
    }
    *dn = (rem << 16) | (q & 0xFFFFu);
    c->ccr = flags_nz(q, 2u);
    return true;
}

/* ------------------------------------------------------------------ */
/* MOVEM and MOVEP                                                     */
/* ------------------------------------------------------------------ */

static bool movem_to_mem(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const uint32_t size = x->d->size;
    const uint32_t ea = x->d->dst;
    const uint32_t list = ext16(x);

    if (M68K_EA_MODE(ea) == 4u) {
        /* Down from A7, bit 0 first. The base is written at the end, so
         * its own register is stored as it was -- the 68000's rule and
         * the 68010's, not the 68020's (PRM, MOVEM). */
        const uint32_t an = M68K_A0 + M68K_EA_REG(ea);
        uint32_t addr = c->r[an];

        for (uint32_t i = 0u; i < M68K_NREGS; i++) {
            if (((list >> i) & 1u) != 0u) {
                addr -= size;
                if (!wr(x, addr, size, c->r[15u - i] & mask_of(size), ea, A_DOWN)) {
                    return false;
                }
            }
        }
        c->r[an] = addr;
        return true;
    }
    {
        uint32_t addr = ea_mem(x, ea, size).addr;

        for (uint32_t i = 0u; i < M68K_NREGS; i++) {
            if (((list >> i) & 1u) != 0u) {
                if (!wr(x, addr, size, c->r[i] & mask_of(size), ea, 0u)) {
                    return false;
                }
                addr += size;
            }
        }
    }
    return true;
}

static bool movem_to_reg(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const uint32_t size = x->d->size;
    const uint32_t ea = x->d->src;
    const uint32_t list = ext16(x);
    const mem_t m = ea_mem(x, ea, size);
    uint32_t addr = m.addr;
    uint32_t v;

    for (uint32_t i = 0u; i < M68K_NREGS; i++) {
        if (((list >> i) & 1u) == 0u) {
            continue;
        }
        if (!rd_in(x, addr, size, m.space, ea, 0u, &v)) {
            return false;
        }
        c->r[i] = sext_of(v, size); /* a word fills a data register too */
        addr += size;
    }
    /* and one word more, which it has no use for */
    if (!rd_in(x, addr, 2u, m.space, ea, 0u, &v)) {
        return false;
    }
    if (M68K_EA_MODE(ea) == 3u) {
        c->r[M68K_A0 + M68K_EA_REG(ea)] = addr; /* over what was loaded */
    }
    return true;
}

/* A register's bytes to every other address, the high one first. */
static bool movep(ex_t *x, bool store)
{
    m68k_cpu_t *const c = x->c;
    const uint32_t size = x->d->size;
    const uint32_t dn = M68K_EA_REG(store ? x->d->src : x->d->dst);
    const uint32_t addr = ea_mem(x, store ? x->d->dst : x->d->src, 1u).addr;
    uint32_t v = 0u;

    for (uint32_t i = 0u; i < size; i++) {
        const uint32_t sh = 8u * (size - 1u - i);
        uint32_t b;

        if (store) {
            if (!wr(x, addr + 2u * i, 1u, (c->r[dn] >> sh) & 0xFFu, x->d->dst, 0u)) {
                return false;
            }
        } else {
            if (!rd_in(x, addr + 2u * i, 1u, M68K_FC_DATA, x->d->src, 0u, &b)) {
                return false;
            }
            v |= b << sh;
        }
    }
    if (!store) {
        set_dn(c, dn, size, v);
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* The status register and the traps                                   */
/* ------------------------------------------------------------------ */

static bool user(const m68k_cpu_t *c)
{
    return (c->sr_sys & M68K_SR_S) == 0u;
}

/* An illegal or privileged instruction: its own address is stacked. */
static EMU_COLD_NOINLINE bool refuse(ex_t *x, uint32_t vector)
{
    m68k_exception(x->c, vector, x->pc);
    return false;
}

static EMU_COLD_NOINLINE bool trap(ex_t *x, uint32_t vector)
{
    m68k_exception(x->c, vector, next_pc(x));
    return false;
}

/*
 * TRAP. The platform's hook gets first refusal of #0, with the system
 * call convention Linux/m68k uses -- D0 the number, D1 on the arguments,
 * D0 the answer -- and only from supervisor state: a user program's
 * belongs to the kernel its guest brought (the RV32 frontend's lesson).
 */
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
    return trap(x, M68K_VEC_TRAP + n);
}

/* What writes the whole status register, and what else needs supervisor
 * state. */
static EMU_NOINLINE bool system_op(ex_t *x)
{
    m68k_cpu_t *const c = x->c;
    const m68k_insn_t *const d = x->d;
    uint32_t v;

    if (user(c)) {
        return refuse(x, M68K_VEC_PRIVILEGE);
    }
    switch ((m68k_op_t)d->op) {
    case M68K_OP_MOVE_TO_SR:
        if (!src(x, d->src, 2u, &v)) {
            return false;
        }
        m68k_set_sr(c, v);
        break;
    case M68K_OP_ANDI_SR:
        m68k_set_sr(c, m68k_get_sr(c) & ext16(x));
        break;
    case M68K_OP_ORI_SR:
        m68k_set_sr(c, m68k_get_sr(c) | ext16(x));
        break;
    case M68K_OP_EORI_SR:
        m68k_set_sr(c, m68k_get_sr(c) ^ ext16(x));
        break;
    case M68K_OP_MOVE_TO_USP:
        m68k_set_usp(c, c->r[d->src]);
        break;
    case M68K_OP_MOVE_FROM_USP:
        c->r[d->dst] = m68k_get_usp(c);
        break;
    case M68K_OP_STOP:
        m68k_set_sr(c, ext16(x));
        c->state = EMU_STATE_WFI;
        c->attn.why.state = 1u;
        /* a line already up is taken by this mask, or not */
        c->attn.why.irq = 1u;
        break;
    case M68K_OP_RESET:
        if (c->reset_out != NULL) {
            c->reset_out(c->reset_ctx);
        }
        break;
    default: { /* RTE */
        uint32_t sr;
        uint32_t to;

        if (!pop(x, 2u, &sr) || !pop(x, 4u, &to)) {
            return false;
        }
        m68k_set_sr(c, sr);
        return jump(x, to);
    }
    }
    c->pc = next_pc(x);
    return true;
}

/* ------------------------------------------------------------------ */
/* One instruction                                                     */
/* ------------------------------------------------------------------ */

bool m68k_exec(m68k_cpu_t *c, const m68k_insn_t *d, const uint16_t *w, uint32_t pc)
{
    ex_t ex = {.c = c, .d = d, .w = w, .at = 1u, .pc = pc};
    ex_t *const x = &ex;
    const uint32_t size = d->size;
    uint32_t *const r = c->r;
    mem_t m = {0};
    uint32_t s;
    uint32_t v;
    uint32_t res;

    switch ((m68k_op_t)d->op) {
    /* --- data movement -------------------------------------------- */
    case M68K_OP_MOVE:
        if (!src(x, d->src, size, &s) || !put(x, d->dst, size, s)) {
            return false;
        }
        c->ccr = flags_nz(s, size);
        break;
    case M68K_OP_MOVEA:
        if (!src(x, d->src, size, &s)) {
            return false;
        }
        r[d->dst] = sext_of(s, size);
        break;
    case M68K_OP_MOVEQ:
        s = (uint32_t)(int32_t)d->quick;
        r[d->dst] = s;
        c->ccr = flags_nz(s, 4u);
        break;
    case M68K_OP_MOVEM_TO_MEM:
        if (!movem_to_mem(x)) {
            return false;
        }
        c->cycles += 2u * size * (uint32_t)__builtin_popcount(w[1]);
        break;
    case M68K_OP_MOVEM_TO_REG:
        if (!movem_to_reg(x)) {
            return false;
        }
        c->cycles += 2u * size * (uint32_t)__builtin_popcount(w[1]);
        break;
    case M68K_OP_MOVEP_TO_MEM:
    case M68K_OP_MOVEP_TO_REG:
        if (!movep(x, d->op == (uint8_t)M68K_OP_MOVEP_TO_MEM)) {
            return false;
        }
        break;
    case M68K_OP_LEA:
        r[d->dst] = ea_mem(x, d->src, 4u).addr;
        break;
    case M68K_OP_PEA:
        if (!push32(x, ea_mem(x, d->src, 4u).addr)) {
            return false;
        }
        break;
    case M68K_OP_LINK: {
        /* LINK A7 stores the stack pointer as it was, though the PRM has
         * SP - 4 to SP before An to (SP): An is read first. */
        const uint32_t sp = r[M68K_SP] - 4u;

        if (!push32(x, r[d->src])) {
            return false;
        }
        r[d->src] = sp;
        r[M68K_SP] = sp + (uint32_t)emu_sext(ext16(x), 16u);
        break;
    }
    case M68K_OP_UNLK:
        if (!rd_in(x, r[d->src], 4u, M68K_FC_DATA, M68K_EA_NONE, 0u, &v)) {
            return false;
        }
        r[M68K_SP] = r[d->src] + 4u;
        r[d->src] = v; /* last, so UNLK A7 loads it */
        break;
    case M68K_OP_EXG:
        v = r[d->src];
        r[d->src] = r[d->dst];
        r[d->dst] = v;
        break;
    case M68K_OP_SWAP:
        v = r[d->dst];
        v = (v << 16) | (v >> 16);
        r[d->dst] = v;
        c->ccr = flags_nz(v, 4u);
        break;

    /* --- arithmetic ------------------------------------------------ */
    case M68K_OP_ADD:
        if (!src(x, d->src, size, &s) || !rmw_read(x, d->dst, size, &m, &v)) {
            return false;
        }
        res = (v + s) & mask_of(size);
        if (!rmw_write(x, d->dst, size, &m, res)) {
            return false;
        }
        set_with_x(c, flags_add(s, v, res, size));
        break;
    case M68K_OP_SUB:
        if (!src(x, d->src, size, &s) || !rmw_read(x, d->dst, size, &m, &v)) {
            return false;
        }
        res = (v - s) & mask_of(size);
        if (!rmw_write(x, d->dst, size, &m, res)) {
            return false;
        }
        set_with_x(c, flags_sub(s, v, res, size));
        break;
    case M68K_OP_CMP:
        if (!src(x, d->src, size, &s) || !src_as(x, d->dst, size, A_SECOND, &v)) {
            return false;
        }
        c->ccr = flags_sub(s, v, (v - s) & mask_of(size), size);
        break;
    case M68K_OP_ADDA:
    case M68K_OP_SUBA:
        if (!src(x, d->src, size, &s)) {
            return false;
        }
        s = sext_of(s, size);
        r[d->dst] = (d->op == (uint8_t)M68K_OP_ADDA) ? r[d->dst] + s : r[d->dst] - s;
        break;
    case M68K_OP_CMPA:
        if (!src(x, d->src, size, &s)) {
            return false;
        }
        s = sext_of(s, size);
        v = r[d->dst];
        c->ccr = flags_sub(s, v, v - s, 4u);
        break;
    case M68K_OP_ADDX:
    case M68K_OP_SUBX:
        if (!src_as(x, d->src, size, A_DOWN, &s) ||
            !rmw_read_as(x, d->dst, size, &m, A_DOWN | A_SECOND, &v)) {
            return false;
        }
        res = (d->op == (uint8_t)M68K_OP_ADDX) ? v + s + c->x : v - s - c->x;
        res &= mask_of(size);
        if (!rmw_write(x, d->dst, size, &m, res)) {
            return false;
        }
        set_extended(c, (d->op == (uint8_t)M68K_OP_ADDX) ? flags_add(s, v, res, size)
                                                         : flags_sub(s, v, res, size));
        break;
    case M68K_OP_NEG:
    case M68K_OP_NEGX:
        if (!rmw_read(x, d->dst, size, &m, &s)) {
            return false;
        }
        res = (0u - s - ((d->op == (uint8_t)M68K_OP_NEGX) ? c->x : 0u)) & mask_of(size);
        if (!rmw_write(x, d->dst, size, &m, res)) {
            return false;
        }
        if (d->op == (uint8_t)M68K_OP_NEGX) {
            set_extended(c, flags_sub(s, 0u, res, size));
        } else {
            set_with_x(c, flags_sub(s, 0u, res, size));
        }
        break;
    case M68K_OP_MULU:
    case M68K_OP_MULS:
        if (!src(x, d->src, 2u, &s)) {
            return false;
        }
        v = r[d->dst] & 0xFFFFu;
        if (d->op == (uint8_t)M68K_OP_MULU) {
            res = v * s;
        } else {
            res = (uint32_t)(emu_sext(v, 16u) * emu_sext(s, 16u));
            s = (s ^ (s << 1)) & 0xFFFFu; /* its changes of bit, from a 0 */
        }
        c->cycles += 2u * (uint32_t)__builtin_popcount(s);
        r[d->dst] = res;
        c->ccr = flags_nz(res, 4u);
        break;
    case M68K_OP_DIVU:
    case M68K_OP_DIVS:
        if (!src(x, d->src, 2u, &s) || !divide(x, d->op == (uint8_t)M68K_OP_DIVS, s)) {
            return false;
        }
        break;
    case M68K_OP_ABCD:
    case M68K_OP_SBCD:
        if (!src(x, d->src, 1u, &s) || !rmw_read(x, d->dst, 1u, &m, &v)) {
            return false;
        }
        {
            const flags_t was = {.ccr = c->ccr, .x = c->x};

            res = (d->op == (uint8_t)M68K_OP_ABCD) ? bcd_add(c, s, v) : bcd_sub(c, s, v);
            if (!rmw_write_flags(x, d->dst, 1u, &m, res, was)) {
                return false;
            }
        }
        break;
    case M68K_OP_NBCD:
        if (!rmw_read(x, d->dst, 1u, &m, &s)) {
            return false;
        }
        {
            const flags_t was = {.ccr = c->ccr, .x = c->x};

            res = bcd_sub(c, s, 0u);
            if (!rmw_write_flags(x, d->dst, 1u, &m, res, was)) {
                return false;
            }
        }
        break;
    case M68K_OP_EXT:
        v = (size == 2u) ? sext_of(r[d->dst], 1u) : sext_of(r[d->dst], 2u);
        set_dn(c, d->dst, size, v);
        c->ccr = flags_nz(v, size);
        break;

    /* --- logic ----------------------------------------------------- */
    case M68K_OP_AND:
    case M68K_OP_OR:
    case M68K_OP_EOR:
        if (!src(x, d->src, size, &s) || !rmw_read(x, d->dst, size, &m, &v)) {
            return false;
        }
        res = (d->op == (uint8_t)M68K_OP_AND)  ? (v & s)
              : (d->op == (uint8_t)M68K_OP_OR) ? (v | s)
                                               : (v ^ s);
        if (!rmw_write(x, d->dst, size, &m, res)) {
            return false;
        }
        c->ccr = flags_nz(res, size);
        break;
    case M68K_OP_NOT:
        if (!rmw_read(x, d->dst, size, &m, &v)) {
            return false;
        }
        res = ~v & mask_of(size);
        if (!rmw_write(x, d->dst, size, &m, res)) {
            return false;
        }
        c->ccr = flags_nz(res, size);
        break;
    case M68K_OP_CLR:
        /* The 68000 reads what it is about to clear (PRM, CLR: "in the
         * MC68000 and MC68008 a memory location is read before it is
         * cleared"), which a device can see. */
        if (!rmw_read(x, d->dst, size, &m, &v) || !rmw_write(x, d->dst, size, &m, 0u)) {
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
        if (!rmw_read(x, d->dst, 1u, &m, &v) ||
            !rmw_write(x, d->dst, 1u, &m, v | 0x80u)) {
            return false;
        }
        c->ccr = flags_nz(v, 1u); /* of what was there */
        break;
    case M68K_OP_SCC:
        /* read first, as CLR is */
        res = m68k_cond(c, d->cond) ? 0xFFu : 0u;
        if (!rmw_read(x, d->dst, 1u, &m, &v) ||
            !rmw_write(x, d->dst, 1u, &m, res)) {
            return false;
        }
        if (M68K_EA_MODE(d->dst) == 0u) {
            c->cycles += res & 2u;
        }
        break;

    /* --- shifts ---------------------------------------------------- */
    case M68K_OP_ASL:
    case M68K_OP_ASR:
    case M68K_OP_LSL:
    case M68K_OP_LSR:
    case M68K_OP_ROXL:
    case M68K_OP_ROXR:
    case M68K_OP_ROL:
    case M68K_OP_ROR:
        if (d->src == M68K_EA_QUICK) {
            s = (uint32_t)d->quick;
        } else {
            s = r[d->src] & 63u;
            c->cycles += 2u * s;
        }
        if (M68K_EA_MODE(d->dst) == 0u) {
            v = r[d->dst] & mask_of(size);
            set_dn(c, d->dst, size, shift(c, d->op, v, s, size));
        } else {
            if (!rmw_read(x, d->dst, size, &m, &v)) {
                return false;
            }
            const flags_t was = {.ccr = c->ccr, .x = c->x};

            res = shift(c, d->op, v, s, size);
            if (!rmw_write_flags(x, d->dst, size, &m, res, was)) {
                return false;
            }
        }
        break;

    /* --- bits ------------------------------------------------------ */
    case M68K_OP_BTST:
        s = (d->src == M68K_EA_IMM) ? ext16(x) : r[d->src];
        if (!src(x, d->dst, size, &v)) {
            return false;
        }
        c->ccr = (c->ccr & ~M68K_F_Z) |
                 ((((v >> (s & (8u * size - 1u))) & 1u) == 0u) ? M68K_F_Z : 0u);
        break;
    case M68K_OP_BCHG:
    case M68K_OP_BCLR:
    case M68K_OP_BSET: {
        uint32_t bit;

        s = (d->src == M68K_EA_IMM) ? ext16(x) : r[d->src];
        if (!rmw_read(x, d->dst, size, &m, &v)) {
            return false;
        }
        s &= 8u * size - 1u;
        c->cycles += (s >> 3) & 2u; /* a register's high half */
        bit = 1u << s;
        res = (d->op == (uint8_t)M68K_OP_BCHG)   ? (v ^ bit)
              : (d->op == (uint8_t)M68K_OP_BCLR) ? (v & ~bit)
                                                 : (v | bit);
        if (!rmw_write(x, d->dst, size, &m, res)) {
            return false;
        }
        c->ccr = (c->ccr & ~M68K_F_Z) | (((v & bit) == 0u) ? M68K_F_Z : 0u);
        break;
    }

    /* --- control flow ---------------------------------------------- */
    case M68K_OP_BCC:
        if (!m68k_cond(c, d->cond)) {
            c->cycles += 4u * (d->words - 1u);
            break;
        }
        c->cycles += 2u;
        return jump(x, pc + 2u + ((size == 1u) ? (uint32_t)(int32_t)d->quick
                                               : (uint32_t)emu_sext(w[1], 16u)));
    case M68K_OP_BRA:
        return jump(x, pc + 2u + ((size == 1u) ? (uint32_t)(int32_t)d->quick
                                               : (uint32_t)emu_sext(w[1], 16u)));
    case M68K_OP_BSR:
        if (!push32(x, next_pc(x))) {
            return false;
        }
        return jump(x, pc + 2u + ((size == 1u) ? (uint32_t)(int32_t)d->quick
                                               : (uint32_t)emu_sext(w[1], 16u)));
    case M68K_OP_DBCC:
        if (!m68k_cond(c, d->cond)) {
            v = (r[d->src] - 1u) & 0xFFFFu;
            if (v != 0xFFFFu) {
                /* counted once it has gone back */
                if (!jump(x, pc + 2u + (uint32_t)emu_sext(w[1], 16u))) {
                    return false;
                }
                set_dn(c, d->src, 2u, v);
                return true;
            }
            set_dn(c, d->src, 2u, v);
            c->cycles += 2u;
        }
        c->cycles += 2u;
        break;
    case M68K_OP_JMP:
        return jump(x, ea_mem(x, d->src, 4u).addr);
    case M68K_OP_JSR:
        /* The first fetch of the target comes before the push, so an odd
         * one faults with nothing stacked. */
        v = ea_mem(x, d->src, 4u).addr;
        if ((v & 1u) != 0u) {
            return jump(x, v);
        }
        if (!push32(x, next_pc(x))) {
            return false;
        }
        c->pc = v;
        return true;
    case M68K_OP_RTS:
        return pop(x, 4u, &v) && jump(x, v);
    case M68K_OP_RTR:
        if (!pop(x, 2u, &s) || !pop(x, 4u, &v)) {
            return false;
        }
        m68k_set_ccr(c, s);
        return jump(x, v);
    case M68K_OP_CHK:
        if (!src(x, d->src, 2u, &s)) {
            return false;
        }
        v = r[d->dst] & 0xFFFFu;
        /* The PRM defines N, when it traps: the register's sign. It is a
         * test of the register in full, trap or none. */
        c->ccr = flags_nz(v, 2u);
        if (emu_sext(v, 16u) < 0 || emu_sext(v, 16u) > emu_sext(s, 16u)) {
            /* The upper bound is a subtraction and a look at N and V, so a
             * difference that is out of range passes for past it. */
            const int32_t left = emu_sext(s, 16u) - emu_sext(v, 16u);

            c->cycles += m68k_ea_cycles(d->src, 2u) +
                         ((left >= 0 && left <= 32767) ? 2u : 0u);
            return trap(x, M68K_VEC_CHK);
        }
        break;
    case M68K_OP_TRAP:
        if (!do_trap(x)) {
            return false;
        }
        break;
    case M68K_OP_TRAPV:
        if ((c->ccr & M68K_F_V) != 0u) {
            return trap(x, M68K_VEC_TRAPV);
        }
        break;
    case M68K_OP_NOP:
        break;

    /* --- the status register --------------------------------------- */
    case M68K_OP_MOVE_TO_CCR:
        if (!src(x, d->src, 2u, &s)) {
            return false;
        }
        m68k_set_ccr(c, s);
        break;
    case M68K_OP_MOVE_FROM_SR:
        /* not privileged on a 68000, and read first, as CLR is */
        if (!rmw_read(x, d->dst, 2u, &m, &v) ||
            !rmw_write(x, d->dst, 2u, &m, m68k_get_sr(c))) {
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
    case M68K_OP_MOVE_TO_SR:
    case M68K_OP_ANDI_SR:
    case M68K_OP_ORI_SR:
    case M68K_OP_EORI_SR:
    case M68K_OP_MOVE_TO_USP:
    case M68K_OP_MOVE_FROM_USP:
    case M68K_OP_STOP:
    case M68K_OP_RESET:
    case M68K_OP_RTE:
        return system_op(x);

    case M68K_OP_LINE_A:
        return refuse(x, M68K_VEC_LINE_A);
    case M68K_OP_LINE_F:
        return refuse(x, M68K_VEC_LINE_F);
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

/*
 * Decoded operation words. An entry is a function of the word alone, so it
 * is right wherever the word is met and nothing has to be told that code
 * changed: what is stored is never an address. Indexed by the word's own
 * bits, the line folded over the register fields.
 */
#ifndef M68K_DECODE_CACHE /* a power of two, of ten bytes each */
#if defined(__x86_64__) || defined(__aarch64__)
#define M68K_DECODE_CACHE 1024u
#else
#define M68K_DECODE_CACHE 256u
#endif
#endif

static m68k_insn_t g_dc[M68K_DECODE_CACHE];

static EMU_ALWAYS_INLINE const m68k_insn_t *decoded(uint32_t w)
{
    /* Which bits meet which decides how many of a program's 500 to 900
     * different words share an entry. Of thirteen ways tried on CoreMark's
     * and crypto's, this one misses 7% and 14% of the time at 256 entries
     * and 2% and 1% at 1024, where >> 7 missed 10% and 18%, 5% and 6%. */
    m68k_insn_t *const e = &g_dc[(w ^ (w >> 6)) & (M68K_DECODE_CACHE - 1u)];

    /* an entry never filled has no length */
    if (EMU_UNLIKELY(e->raw != w || e->words == 0u)) {
        m68k_decode((uint16_t)w, e);
    }
    return e;
}

/* A fetch the bus refused: the frame says so in the function code. */
static EMU_COLD_NOINLINE void fetch_fault(m68k_cpu_t *c, uint32_t at, uint32_t raw)
{
    m68k_group0(c, M68K_VEC_BUS_ERROR, at,
                M68K_G0_READ | m68k_fc(c, M68K_FC_PROGRAM), raw, at + 2u);
}

#if EMU_ENABLE_TRACE || EMU_PAIR_STATS
/* The instruction as the hooks are given it: its words, the first in the
 * low bits, but for the fifth of one that has five. */
static uint64_t hook_insn(const m68k_insn_t *d, const uint16_t *w)
{
    uint64_t all = 0u;

    for (uint32_t i = 0u; i < d->words && i < 4u; i++) {
        all |= (uint64_t)w[i] << (16u * i);
    }
    return all;
}
#endif

static EMU_ALWAYS_INLINE emu_run_reason_t run_loop(m68k_cpu_t *c, uint32_t budget,
                                                   uint32_t *retired, bool timed)
{
    emu_run_reason_t reason = EMU_RUN_BUDGET;
    uint32_t done = 0u;

    while (done < budget && (!timed || c->cycles < c->deadline)) {
        const m68k_insn_t *d;
        uint16_t w[5];
        uint32_t pc;
        bool traced = false;

        if (EMU_UNLIKELY(c->attn.any != 0u)) {
            const m68k_look_t l = m68k_look(c);

            if (l == M68K_LOOK_STOP) {
                reason = (c->state == EMU_STATE_WFI) ? EMU_RUN_WFI : EMU_RUN_HALTED;
                break;
            }
            if (l == M68K_LOOK_TOOK) {
                done++;
                continue;
            }
            traced = l == M68K_LOOK_TRACE;
        }

        pc = c->pc;
        if (EMU_UNLIKELY(emu_bus_fetch16_be(c->bus, pc & M68K_ADDR_MASK, &w[0]) !=
                         EMU_FAULT_NONE)) {
            fetch_fault(c, pc, 0u);
            done++;
            continue;
        }
        d = decoded(w[0]);
        if (d->words > 1u) {
            uint32_t i = 1u;

            do {
                if (EMU_UNLIKELY(emu_bus_fetch16_be(c->bus,
                                                    (pc + 2u * i) & M68K_ADDR_MASK,
                                                    &w[i]) != EMU_FAULT_NONE)) {
                    break;
                }
                i++;
            } while (i < d->words);
            if (EMU_UNLIKELY(i != d->words)) {
                fetch_fault(c, pc + 2u * i, w[0]);
                done++;
                continue;
            }
        }

#if EMU_ENABLE_TRACE
        if (c->trace != NULL) {
            c->trace((emu_cpu_t *)c, pc, hook_insn(d, w), 2u * d->words, c->trace_user);
        }
#endif
#if EMU_PAIR_STATS
        emu_pair_note(&m68k_pair_ops, pc, hook_insn(d, w), 2u * d->words);
#endif

        if (EMU_LIKELY(m68k_exec(c, d, w, pc))) {
            c->retired++;
            m68k_spend(c, d->cycles);
            if (EMU_UNLIKELY(traced)) {
                /* STOP too: the trace is what ends the wait (PRM, STOP) */
                if (c->state == EMU_STATE_WFI) {
                    c->state = EMU_STATE_RUNNING;
                    c->attn.why.state = 0u;
                }
                if (c->state == EMU_STATE_RUNNING) {
                    m68k_exception(c, M68K_VEC_TRACE, c->pc);
                }
            }
        } else if (EMU_UNLIKELY(traced) && c->exc_group == 2u) {
            /* a trap the instruction itself makes: first that, then this,
             * so the trace's frame names the trap's handler */
            m68k_exception(c, M68K_VEC_TRACE, c->pc);
        }
        done++;
    }

    if (retired != NULL) {
        *retired = done;
    }
    return reason;
}

static EMU_INTERP_TEXT emu_run_reason_t m68k_run(emu_cpu_t *cpu, uint32_t budget,
                                                 uint32_t *retired)
{
    return run_loop((m68k_cpu_t *)(void *)cpu, budget, retired, false);
}

#if M68K_ATARI_ST
EMU_INTERP_TEXT emu_run_reason_t m68k_run_until(m68k_cpu_t *c, uint32_t budget,
                                                uint32_t *retired)
{
    return run_loop(c, budget, retired, true);
}
#endif

const emu_backend_t m68k_backend_interp = {
    .name = "interp",
    .run = m68k_run,
};

const emu_backend_t *m68k_backend = &m68k_backend_interp;
