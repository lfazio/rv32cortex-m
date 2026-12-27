/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68040_fpu.c - see m68040_fpu.h, and section 9 of the MC68040 User's
 * Manual (M68040UM/AD).
 *
 * The manual draws the state frames and says which fields are defined for
 * which exception (table 9-16). What it leaves out -- the bits that say
 * which exception it is, what happens to a frame that is given back -- is
 * what the package's own source reads and writes, and is taken from there:
 * the names below are its fpsp.h's. Of the pipeline nothing is left: an
 * instruction is over before the next, so the exceptions of two are never
 * in one frame, as they can be in the part's.
 */
#include "m68040_fpu.h"

#if M68K_020

#include "m68k_fpquick.h"
#include "m68k_fpu_ops.h"

#include <string.h>

/* The long words of a busy frame, less its header. An unimplemented
 * instruction's has the last twelve of them. */
enum {
    AT_SAVEPC = 1,
    AT_WBTEMP = 5,
    AT_FPSR = 8,
    AT_FPIAR = 9,
    AT_CMD3 = 12,
    AT_WHY = 13,  /* NMNEXC and NMCEXC                               */
    AT_STAG = 14, /* and the write-back's guard, round and sticky     */
    AT_CMD1 = 15,
    AT_DTAG = 16, /* and the write-back's sixteenth exponent bit      */
    AT_FLAGS = 17,
    AT_FPTEMP = 18,
    AT_ETEMP = 21,
};
#define BUSY_WORDS 24u
#define SHORT_WORDS 12u

#define HEAD_IDLE 0x41000000u
#define HEAD_SHORT 0x41300000u
#define HEAD_BUSY 0x41600000u

#define SAVEPC_GO_ON 0xFEu

/* AT_WHY */
#define NMN_OVFL 0x00400000u
#define NMN_UNFL 0x00200000u
#define NMC_UNSUPP 0x00100000u
#define NMC_SNAN 0x00080000u
#define NMC_OPERR 0x00040000u
#define NMC_OVFL 0x00020000u
#define NMC_UNFL 0x00010000u

/* AT_STAG, AT_DTAG */
#define TAG_SHIFT 29
#define E15 0x10000000u
#define WB_GUARD 0x02000000u
#define WB_ROUND 0x01000000u
#define WB_STICKY 0x00800000u
#define WB_E15 0x00100000u

/* AT_FLAGS */
#define E1 0x04000000u
#define E3 0x02000000u
#define UFLAG 0x00200000u
#define TFLAG 0x00100000u

typedef enum { FRAME_NONE, FRAME_SHORT, FRAME_BUSY } frame_t;

#define CC_BITS (M68K_FPSR_N | M68K_FPSR_Z | M68K_FPSR_I | M68K_FPSR_NAN)

/* ------------------------------------------------------------------ */
/* Operands                                                            */
/* ------------------------------------------------------------------ */

typedef enum {
    TAG_NORMAL,
    TAG_ZERO,
    TAG_INF,
    TAG_NAN,
    TAG_ODD,   /* denormalized or unnormalized, extended              */
    TAG_SHORT, /* denormalized, a single or a double                  */
} tag_t;

/* As it is in a frame: an extended number whose exponent has a sixteenth
 * bit of its own. That one says the exponent is below 4000H, which tells one
 * that has wrapped down from one that has wrapped up. */
typedef struct {
    uint64_t man;
    uint16_t se;
    uint8_t tag; /* tag_t */
    bool e15;
} operand_t;

static operand_t of_reg(m68k_fpreg_t r)
{
    const uint32_t e = r.se & 0x7FFFu;
    operand_t o = {.man = r.man, .se = r.se, .tag = TAG_NORMAL, .e15 = e < 0x4000u};

    if (e == 0x7FFFu) {
        o.tag = ((r.man << 1) == 0u) ? TAG_INF : TAG_NAN;
    } else if (r.man == 0u) {
        o.tag = TAG_ZERO;
    } else if ((r.man & M68K_FPU_INTEGER) == 0u) {
        o.tag = TAG_ODD;
    }
    return o;
}

static operand_t of_memory(uint32_t fmt, const uint32_t op[3])
{
    uint32_t none = 0u;

    switch (fmt) {
    case M68K_FPF_X:
        return of_reg((m68k_fpreg_t){((uint64_t)op[1] << 32) | op[2],
                                     (uint16_t)(op[0] >> 16)});
    case M68K_FPF_S:
        if ((op[0] & 0x7F800000u) == 0u && (op[0] << 9) != 0u) {
            return (operand_t){.man = (uint64_t)(op[0] & 0x007FFFFFu) << 40,
                               .se = (uint16_t)((op[0] >> 16) & 0x8000u),
                               .tag = TAG_SHORT,
                               .e15 = true};
        }
        break;
    case M68K_FPF_D:
        if ((op[0] & 0x7FF00000u) == 0u && ((op[0] << 12) | op[1]) != 0u) {
            return (operand_t){
                .man = ((uint64_t)(op[0] & 0x000FFFFFu) << 43) | ((uint64_t)op[1] << 11),
                .se = (uint16_t)((op[0] >> 16) & 0x8000u),
                .tag = TAG_SHORT,
                .e15 = true};
        }
        break;
    default:
        break;
    }
    return of_reg(m68k_fpu_to_reg(m68k_fpu_from_memory(fmt, op, FPW_RN, &none)));
}

/* A result on its way, whatever its exponent. */
static operand_t of_value(fpw_t v)
{
    operand_t o = {.man = v.hi, .tag = TAG_NORMAL};
    const int32_t e = v.exp + 16383;

    if (v.cls != FPW_NUM) {
        return of_reg(m68k_fpu_to_reg(v));
    }
    o.se = (uint16_t)(((uint32_t)v.neg << 15) | ((uint32_t)e & 0x7FFFu));
    o.e15 = e < 0x4000;
    return o;
}

static bool is_unsupported(const operand_t *o)
{
    return o->tag >= TAG_ODD;
}

static fpw_t value_of(const operand_t *o)
{
    const uint32_t neg = o->se >> 15;
    int32_t e = o->se & 0x7FFF;
    fpw_t v = {0u, 0u, 0, FPW_ZERO, neg};

    switch ((tag_t)o->tag) {
    case TAG_ZERO:
        return v;
    case TAG_INF:
        v.cls = FPW_INF;
        return v;
    case TAG_NAN:
        v.cls = FPW_NAN;
        v.hi = o->man;
        return v;
    default:
        break;
    }
    if (o->e15 && e >= 0x4000) {
        e -= 0x8000;
    } else if (!o->e15 && e < 0x4000) {
        e += 0x8000;
    }
    return fpw_from_u64(o->man, neg != 0u, e - 16383 - 63);
}

static void put(uint32_t *b, uint32_t at, uint32_t tag_at, const operand_t *o)
{
    b[at] = (uint32_t)o->se << 16;
    b[at + 1u] = (uint32_t)(o->man >> 32);
    b[at + 2u] = (uint32_t)o->man;
    b[tag_at] |= ((uint32_t)o->tag << TAG_SHIFT) | (o->e15 ? E15 : 0u);
}

static operand_t get(const uint32_t *b, uint32_t at, uint32_t tag_at)
{
    return (operand_t){
        .man = ((uint64_t)b[at + 1u] << 32) | b[at + 2u],
        .se = (uint16_t)(b[at] >> 16),
        .tag = (uint8_t)(b[tag_at] >> TAG_SHIFT),
        .e15 = (b[tag_at] & E15) != 0u,
    };
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */

typedef enum {
    NOBODYS,
    ELSEWHERE,
    FMOVE,
    FSQRT,
    FABS,
    FNEG,
    FDIV,
    FADD,
    FMUL,
    FSGLDIV,
    FSGLMUL,
    FSUB,
    FCMP,
    FTST,
} what_t;

/* Those section 9 has as native, and the PRM's rest. Above 40H the
 * precision is the instruction's: single, or double with bit 2. */
static const uint8_t k_what[0x80] = {
    [0x00] = FMOVE,     [0x01] = ELSEWHERE, [0x02] = ELSEWHERE, [0x03] = ELSEWHERE,
    [0x04] = FSQRT,     [0x06] = ELSEWHERE, [0x08] = ELSEWHERE, [0x09] = ELSEWHERE,
    [0x0A] = ELSEWHERE, [0x0C] = ELSEWHERE, [0x0D] = ELSEWHERE, [0x0E] = ELSEWHERE,
    [0x0F] = ELSEWHERE, [0x10] = ELSEWHERE, [0x11] = ELSEWHERE, [0x12] = ELSEWHERE,
    [0x14] = ELSEWHERE, [0x15] = ELSEWHERE, [0x16] = ELSEWHERE, [0x18] = FABS,
    [0x19] = ELSEWHERE, [0x1A] = FNEG,      [0x1C] = ELSEWHERE, [0x1D] = ELSEWHERE,
    [0x1E] = ELSEWHERE, [0x1F] = ELSEWHERE, [0x20] = FDIV,      [0x21] = ELSEWHERE,
    [0x22] = FADD,      [0x23] = FMUL,      [0x24] = FSGLDIV,   [0x25] = ELSEWHERE,
    [0x26] = ELSEWHERE, [0x27] = FSGLMUL,   [0x28] = FSUB,      [0x30] = ELSEWHERE,
    [0x31] = ELSEWHERE, [0x32] = ELSEWHERE, [0x33] = ELSEWHERE, [0x34] = ELSEWHERE,
    [0x35] = ELSEWHERE, [0x36] = ELSEWHERE, [0x37] = ELSEWHERE, [0x38] = FCMP,
    [0x3A] = FTST,      [0x40] = FMOVE,     [0x41] = FSQRT,     [0x44] = FMOVE,
    [0x45] = FSQRT,     [0x58] = FABS,      [0x5A] = FNEG,      [0x5C] = FABS,
    [0x5E] = FNEG,      [0x60] = FDIV,      [0x62] = FADD,      [0x63] = FMUL,
    [0x64] = FDIV,      [0x66] = FADD,      [0x67] = FMUL,      [0x68] = FSUB,
    [0x6C] = FSUB,
};

static bool is_dyadic(what_t w)
{
    return w >= FDIV && w <= FCMP;
}

/* The operations the conversion unit does by itself, beside those that need
 * the adder: their exceptions are E1's. */
static bool is_a_move(what_t w)
{
    return w == FMOVE || w == FABS || w == FNEG;
}

m68040_fp_t m68040_fpu_has(uint32_t cmd)
{
    const uint32_t w = k_what[cmd & 0x7Fu];

    if (m68k_fpu_is_constant(cmd)) {
        return M68040_FP_MISSING;
    }
    return (w == NOBODYS)     ? M68040_FP_ILLEGAL
           : (w == ELSEWHERE) ? M68040_FP_MISSING
                              : M68040_FP_NATIVE;
}

static bool is_packed(uint32_t cmd)
{
    return (cmd >> 10) == ((M68K_FPC_EA << 3) | M68K_FPF_P);
}

uint32_t m68040_fpu_cycles(uint32_t cmd)
{
    static const uint8_t k_cycles[] = {
        [FMOVE] = 2u,   [FSQRT] = 103u,  [FABS] = 2u,    [FNEG] = 2u, [FDIV] = 38u,
        [FADD] = 3u,    [FMUL] = 5u,     [FSGLDIV] = 38u, [FSGLMUL] = 5u,
        [FSUB] = 3u,    [FCMP] = 3u,     [FTST] = 2u,
    };
    const uint32_t fmt = (cmd >> 10) & 7u;
    const bool whole = fmt == M68K_FPF_L || fmt == M68K_FPF_W || fmt == M68K_FPF_B;

    if ((cmd >> 13) == M68K_FPC_STORE) {
        return whole ? 9u : (fmt == M68K_FPF_X) ? 4u : 3u;
    }
    return k_cycles[k_what[cmd & 0x7Fu]] +
           (((cmd >> 13) == M68K_FPC_EA && whole) ? 9u : 0u);
}

/* ------------------------------------------------------------------ */
/* Exceptions                                                          */
/* ------------------------------------------------------------------ */

/* Everything of an exception of the conversion unit's: what the rest of
 * them have, or have moved elsewhere. The manual says such a frame is a short
 * one or a busy one and not when; the package grows those of a signalling NaN
 * and of an FMOVE it has made itself, whatever they are (x_snan.sa,
 * gen_except.sa), so they are the short one, for want of anything in the half
 * it leaves out. That of an unsupported type is a busy one by the manual. */
static uint32_t *post(m68k_fpu_t *f, uint32_t cmd, const operand_t *src,
                      const operand_t *dst, uint32_t why)
{
    uint32_t *const b = f->frame;

    (void)memset(b, 0, sizeof f->frame);
    f->frame_kind = ((why & NMC_UNSUPP) != 0u) ? FRAME_BUSY : FRAME_SHORT;
    b[AT_FPSR] = f->fpsr;
    b[AT_FPIAR] = f->fpiar;
    b[AT_WHY] = why;
    /* the one operation whose code is not the instruction's (9.8) */
    b[AT_CMD1] = (((cmd & 0xA07Fu) == 0x0004u) ? cmd | 1u : cmd) << 16;
    b[AT_FLAGS] = E1;
    put(b, AT_ETEMP, AT_STAG, src);
    put(b, AT_FPTEMP, AT_DTAG, dst);
    return b;
}

/* The operand that no field is for: three long words in two halves. */
static void put_packed(uint32_t *b, const uint32_t op[3])
{
    b[AT_ETEMP] = 0u;
    b[AT_ETEMP + 1] = op[1];
    b[AT_ETEMP + 2] = op[2];
    b[AT_FPTEMP] = 0u;
    b[AT_FPTEMP + 1] = 0u;
    b[AT_FPTEMP + 2] = op[0];
}

/* A result to 64 bits, and what of it the exception asks for: an overflow's
 * is rounded to where it was going, the others' is not rounded at all. */
static fpw_t on_its_way(fpw_t r, uint32_t exc, const fpw_format_t *fmt, fpw_round_t mode)
{
    if ((exc & M68K_FPEXC_OVFL) != 0u) {
        const fpw_format_t wide = {fmt->bits, -0x40000, 0x40000};
        uint32_t none = 0u;

        r = fpw_finish(r, &wide, mode, &none);
    }
    return r;
}

/* The write-back unit's command, from the conversion unit's: figure 9-11. */
static uint32_t command_3(uint32_t cmd)
{
    return (cmd & 0x3C3u) | ((cmd & 4u) << 3) | ((cmd >> 1) & 0x1Cu);
}

static void post_result(m68k_fpu_t *f, uint32_t cmd, const operand_t *src,
                        const operand_t *dst, fpw_t r, uint32_t exc)
{
    operand_t o = of_value(r);
    uint32_t *b;

    if (is_a_move((what_t)k_what[cmd & 0x7Fu])) {
        operand_t s = *src;

        s.se = (uint16_t)((s.se & 0x7FFFu) | (o.se & 0x8000u));
        (void)post(f, cmd, &s, &o,
                   ((exc & M68K_FPEXC_OVFL) != 0u)   ? NMC_OVFL
                   : ((exc & M68K_FPEXC_UNFL) != 0u) ? NMC_UNFL
                                                     : 0u);
        return;
    }
    b = post(f, cmd, src, dst,
             ((exc & M68K_FPEXC_OVFL) != 0u)   ? NMN_OVFL
             : ((exc & M68K_FPEXC_UNFL) != 0u) ? NMN_UNFL
                                               : 0u);
    f->frame_kind = FRAME_BUSY;
    b[AT_FLAGS] = E3;
    b[AT_CMD3] = command_3(b[AT_CMD1] >> 16) << 16;
    b[AT_WBTEMP] = (uint32_t)o.se << 16;
    b[AT_WBTEMP + 1] = (uint32_t)(o.man >> 32);
    b[AT_WBTEMP + 2] = (uint32_t)o.man;
    b[AT_DTAG] |= o.e15 ? WB_E15 : 0u;
    if (r.cls == FPW_NUM) {
        b[AT_STAG] |= (((r.lo >> 63) != 0u) ? WB_GUARD : 0u) |
                      (((r.lo << 1) >> 63 != 0u) ? WB_ROUND : 0u) |
                      (((r.lo << 2) != 0u) ? WB_STICKY : 0u);
    }
}

uint32_t m68040_fpu_report(m68k_fpu_t *f)
{
    const uint32_t *const b = f->frame;
    const uint32_t flags = b[AT_FLAGS];
    const uint32_t why = b[AT_WHY];
    uint32_t v;

    if (EMU_LIKELY(f->frame_kind == FRAME_NONE) || (flags & (E1 | E3)) == 0u ||
        (flags & UFLAG) != 0u) {
        return 0u;
    }
    if ((flags & E3) != 0u) {
        v = ((why & NMN_OVFL) != 0u)   ? M68K_VEC_FP_OVFL
            : ((why & NMN_UNFL) != 0u) ? M68K_VEC_FP_UNFL
                                       : 0u;
    } else {
        v = ((why & NMC_UNSUPP) != 0u)  ? M68K_VEC_FP_UNSUPP
            : ((why & NMC_SNAN) != 0u)  ? M68K_VEC_FP_SNAN
            : ((why & NMC_OPERR) != 0u) ? M68K_VEC_FP_OPERR
            : ((why & NMC_OVFL) != 0u)  ? M68K_VEC_FP_OVFL
            : ((why & NMC_UNFL) != 0u)  ? M68K_VEC_FP_UNFL
                                        : 0u;
    }
    if (v == 0u) {
        v = m68k_fpu_vector_of(f);
    }
    if (v == 0u) {
        f->frame_kind = FRAME_NONE; /* nobody asks for it any more */
    }
    return v;
}

uint32_t m68040_fpu_after(m68k_fpu_t *f)
{
    return ((f->frame[AT_FLAGS] & TFLAG) != 0u) ? m68040_fpu_report(f) : 0u;
}

/* ------------------------------------------------------------------ */
/* Operations                                                          */
/* ------------------------------------------------------------------ */

/* An operation that rounds nothing can still be of an operand that was: a
 * packed one, whose INEX1 the package has put in FPSR before it. */
static void ask_inexact(m68k_fpu_t *f, uint32_t cmd, const operand_t *src,
                        const operand_t *dst)
{
    if (EMU_UNLIKELY(m68k_fpu_vector_of(f) != 0u)) {
        (void)post(f, cmd, src, dst, 0u);
    }
}

/* What FPSR has already it keeps: a packed operand's inexact conversion is
 * the package's, and this the rest of the instruction. An exception that is
 * enabled leaves the register, and the codes of what it would have had: the
 * package does so where it answers for the part (kernel_ex.sa). */
static void execute(m68k_fpu_t *f, uint32_t cmd, const operand_t *src,
                    const operand_t *dst)
{
    const fpw_round_t mode = (fpw_round_t)((f->fpcr >> 4) & 3u);
    const uint32_t n = (cmd >> 7) & 7u;
    const what_t what = (what_t)k_what[cmd & 0x7Fu];
    const bool compares = what == FCMP || what == FTST;
    const fpw_format_t *fmt = ((cmd & 0x40u) == 0u) ? m68k_fpu_precision(f)
                              : ((cmd & 4u) != 0u)  ? &fpw_double
                                                    : &fpw_single;
    const fpw_t w_zero = {0u, 0u, 0, FPW_ZERO, 0u};
    uint32_t exc = 0u;
    uint32_t e = 0u;
    fpw_t x;
    fpw_t y;
    fpw_t r;
    fpw_t v;

    f->frame_kind = FRAME_NONE;
    if (EMU_UNLIKELY(is_unsupported(src) || (is_dyadic(what) && is_unsupported(dst)))) {
        (void)post(f, cmd, src, dst, NMC_UNSUPP);
        return;
    }
    x = value_of(src);
    y = is_dyadic(what) ? value_of(dst) : w_zero;
    f->fpsr &= ~CC_BITS;

    if (EMU_UNLIKELY(x.cls == FPW_NAN || y.cls == FPW_NAN)) {
        if ((x.cls == FPW_NAN && (x.hi & M68K_FPU_QUIET) == 0u) ||
            (y.cls == FPW_NAN && (y.hi & M68K_FPU_QUIET) == 0u)) {
            exc = M68K_FPEXC_SNAN;
        }
        r = (y.cls == FPW_NAN) ? y : x;
        r.hi |= M68K_FPU_QUIET;
        m68k_fpu_raise(f, exc);
        m68k_fpu_set_cc(f, r);
        if ((exc & f->fpcr) != 0u) {
            (void)post(f, cmd, src, dst, NMC_SNAN);
            return;
        }
        if (!compares) {
            f->fp[n] = m68k_fpu_to_reg(r);
        }
        ask_inexact(f, cmd, src, dst);
        return;
    }
    switch (what) {
    case FCMP:
        m68k_fpu_compare(f, y, x);
        ask_inexact(f, cmd, src, dst);
        return;
    case FTST:
        m68k_fpu_set_cc(f, x);
        ask_inexact(f, cmd, src, dst);
        return;
    case FSQRT:
        r = m68k_fpu_square_root(x, &exc);
        break;
    case FDIV:
        r = m68k_fpu_divide(y, x, &exc);
        break;
    case FMUL:
        r = m68k_fpu_multiply(y, x, &exc);
        break;
    case FSUB:
        x.neg ^= 1u;
        r = m68k_fpu_add(y, x, mode, &exc);
        break;
    case FADD:
        r = m68k_fpu_add(y, x, mode, &exc);
        break;
    case FSGLDIV:
        r = m68k_fpu_divide(m68k_fpu_cut24(y), m68k_fpu_cut24(x), &exc);
        fmt = &fpw_sgl;
        break;
    case FSGLMUL:
        r = m68k_fpu_multiply(m68k_fpu_cut24(y), m68k_fpu_cut24(x), &exc);
        fmt = &fpw_sgl;
        break;
    default:
        r = x;
        if (what != FMOVE) {
            r.neg = (what == FNEG) ? x.neg ^ 1u : 0u;
        }
        break;
    }
    if (EMU_UNLIKELY(exc != 0u)) {
        m68k_fpu_raise(f, exc);
        if ((exc & f->fpcr) != 0u) {
            m68k_fpu_set_cc(f, r);
            (void)post(f, cmd, src, dst, ((exc & M68K_FPEXC_OPERR) != 0u) ? NMC_OPERR : 0u);
            return;
        }
    }
    v = fpw_finish(r, fmt, mode, &e);
    exc = m68k_fpu_from_finish(e);
    m68k_fpu_raise(f, exc);
    if (EMU_LIKELY((exc & (M68K_FPEXC_OVFL | M68K_FPEXC_UNFL)) == 0u)) {
        f->fp[n] = m68k_fpu_to_reg(v);
        m68k_fpu_set_cc(f, v);
        if (EMU_LIKELY(m68k_fpu_vector_of(f) == 0u)) {
            return;
        }
    }
    post_result(f, cmd, src, dst, on_its_way(r, exc, fmt, mode), exc);
}

static operand_t source_of(const m68k_fpu_t *f, uint32_t cmd, const uint32_t op[3])
{
    const uint32_t from = (cmd >> 10) & 7u;

    return ((cmd >> 13) == M68K_FPC_REG) ? of_reg(f->fp[from]) : of_memory(from, op);
}

void m68040_fpu_operate(m68k_fpu_t *f, uint32_t cmd, const uint32_t op[3])
{
    operand_t dst;

    f->null = false;
    if (EMU_LIKELY(m68k_fpu_quick(f, cmd, op))) {
        f->frame_kind = FRAME_NONE;
        return;
    }
    dst = of_reg(f->fp[(cmd >> 7) & 7u]);
    f->fpsr &= ~M68K_FPU_EXC_BYTE;
    if (is_packed(cmd)) {
        const operand_t nothing = {0};

        put_packed(post(f, cmd, &nothing, &dst, NMC_UNSUPP), op);
    } else {
        const operand_t src = source_of(f, cmd, op);

        execute(f, cmd, &src, &dst);
    }
}

void m68040_fpu_missing(m68k_fpu_t *f, uint32_t cmd, const uint32_t op[3])
{
    const operand_t dst = of_reg(f->fp[(cmd >> 7) & 7u]);
    const bool packed = is_packed(cmd);
    operand_t src = {.tag = TAG_ZERO};
    uint32_t *b;

    f->null = false;
    f->fpsr &= ~M68K_FPU_EXC_BYTE;
    if (!packed && !m68k_fpu_is_constant(cmd)) {
        src = source_of(f, cmd, op);
    }
    b = post(f, cmd, &src, &dst, 0u);
    if (packed) {
        b[AT_STAG] = 0u;
        put_packed(b, op);
    }
    b[AT_FLAGS] = UFLAG | (packed ? E1 : 0u);
}

/* ------------------------------------------------------------------ */
/* To memory                                                           */
/* ------------------------------------------------------------------ */

/* The most negative integer there is, for which the part reports an operand
 * error all the same; and what the package knows it by (x_operr.sa). */
static operand_t mistaken(uint32_t n)
{
    return (operand_t){.man = 0xFFFFFFFF00000000ull | n, .se = 0xC000u, .tag = TAG_NORMAL};
}

static uint32_t after(m68k_fpu_t *f, uint32_t cmd, const operand_t *src,
                      const operand_t *dst, uint32_t why, uint32_t vector)
{
    post(f, cmd, src, dst, why)[AT_FLAGS] |= TFLAG;
    return vector;
}

uint32_t m68040_fpu_store(m68k_fpu_t *f, uint32_t cmd, uint32_t op[3], bool *stored)
{
    const fpw_round_t mode = (fpw_round_t)((f->fpcr >> 4) & 3u);
    const uint32_t fmt = (cmd >> 10) & 7u;
    const operand_t src = of_reg(f->fp[(cmd >> 7) & 7u]);
    const operand_t nothing = {0};
    const fpw_format_t *to = &fpw_extended;
    operand_t o;
    uint32_t exc = 0u;
    uint32_t vector;
    fpw_t x;

    f->null = false;
    f->frame_kind = FRAME_NONE;
    *stored = m68k_fpu_quick_store(f, cmd, op);
    if (EMU_LIKELY(*stored)) {
        return 0u;
    }
    f->fpsr &= ~M68K_FPU_EXC_BYTE;
    if (fmt == M68K_FPF_P || fmt == M68K_FPF_PD || is_unsupported(&src)) {
        return after(f, cmd, &src, &nothing, NMC_UNSUPP, M68K_VEC_FP_UNSUPP);
    }
    x = value_of(&src);
    if (x.cls == FPW_NAN && (x.hi & M68K_FPU_QUIET) == 0u) {
        exc = M68K_FPEXC_SNAN;
    }
    if (fmt == M68K_FPF_L || fmt == M68K_FPF_W || fmt == M68K_FPF_B) {
        const uint32_t bits = 8u * m68k_fpu_bytes[fmt];
        const uint32_t least = 0u - (1u << (bits - 1u));
        const uint32_t n = m68k_fpu_to_integer(x, bits, mode, &exc);
        const bool wrong = (exc & (M68K_FPEXC_SNAN | M68K_FPEXC_OPERR)) == 0u && n == least;

        m68k_fpu_raise(f, exc);
        if ((exc & M68K_FPEXC_SNAN) != 0u) {
            return after(f, cmd, &src, &src, NMC_SNAN, M68K_VEC_FP_SNAN);
        }
        if (wrong || (exc & M68K_FPEXC_OPERR) != 0u) {
            o = wrong ? mistaken(n) : src;
            return after(f, cmd, &src, &o, NMC_OPERR, M68K_VEC_FP_OPERR);
        }
        op[0] = n & (0xFFFFFFFFu >> (32u - bits));
        o = src;
    } else {
        uint32_t e = 0u;
        fpw_t v = x;

        if (fmt != M68K_FPF_X) {
            to = (fmt == M68K_FPF_S) ? &fpw_single : &fpw_double;
        }
        if (exc != 0u) {
            v.hi |= M68K_FPU_QUIET;
        } else {
            v = fpw_finish(x, to, mode, &e);
            exc = m68k_fpu_from_finish(e);
        }
        m68k_fpu_raise(f, exc);
        if ((exc & f->fpcr & M68K_FPEXC_SNAN) != 0u) {
            /* the package writes no such operand, "the results are the same
             * as for trap disabled" (x_snan.sa): it is there already */
            m68k_fpu_to_memory(fmt, v, op);
            *stored = true;
            return after(f, cmd, &src, &src, NMC_SNAN, M68K_VEC_FP_SNAN);
        }
        o = of_value(on_its_way(x, exc, to, mode));
        if ((exc & M68K_FPEXC_OVFL) != 0u) {
            return after(f, cmd, &src, &o, NMC_OVFL, M68K_VEC_FP_OVFL);
        }
        if ((exc & M68K_FPEXC_UNFL) != 0u) {
            return after(f, cmd, &src, &o, NMC_UNFL, M68K_VEC_FP_UNFL);
        }
        m68k_fpu_to_memory(fmt, v, op);
    }
    *stored = true;
    vector = m68k_fpu_vector_of(f);
    return (vector == 0u) ? 0u : after(f, cmd, &src, &o, 0u, vector);
}

/* ------------------------------------------------------------------ */
/* Frames                                                              */
/* ------------------------------------------------------------------ */

uint32_t m68040_fpu_save(m68k_fpu_t *f, uint32_t w[M68K_FPU_FRAME_WORDS])
{
    const uint32_t kind = f->frame_kind;

    f->frame_kind = FRAME_NONE;
    if (f->null) {
        w[0] = 0u;
        return 1u;
    }
    if (kind == FRAME_NONE) {
        w[0] = HEAD_IDLE;
        return 1u;
    }
    if (kind == FRAME_SHORT) {
        w[0] = HEAD_SHORT;
        (void)memcpy(&w[1], &f->frame[BUSY_WORDS - SHORT_WORDS], 4u * SHORT_WORDS);
        return 1u + SHORT_WORDS;
    }
    w[0] = HEAD_BUSY;
    (void)memcpy(&w[1], f->frame, 4u * BUSY_WORDS);
    return 1u + BUSY_WORDS;
}

int32_t m68040_fpu_frame_words(uint32_t first)
{
    if ((first >> 24) == 0u) {
        return 0;
    }
    switch (first & 0xFFFF0000u) {
    case HEAD_IDLE:
        return 0;
    case HEAD_SHORT:
        return (int32_t)SHORT_WORDS;
    case HEAD_BUSY:
        return (int32_t)BUSY_WORDS;
    default:
        return -1;
    }
}

/*
 * An exception given back waits again. A busy frame without one, whose
 * micro-pc the package has set, is an instruction to be done: it has put its
 * operands into a form this unit takes, and has the instruction made with
 * them (res_func.sa).
 */
void m68040_fpu_restore(m68k_fpu_t *f, const uint32_t *w)
{
    uint32_t *const b = f->frame;

    if ((w[0] >> 24) == 0u) {
        m68k_fpu_reset(f);
        return;
    }
    f->null = false;
    f->frame_kind = FRAME_NONE;
    if (m68040_fpu_frame_words(w[0]) == 0) {
        return;
    }
    if ((w[0] & 0xFFFF0000u) == HEAD_SHORT) {
        (void)memset(b, 0, sizeof f->frame);
        (void)memcpy(&b[BUSY_WORDS - SHORT_WORDS], &w[1], 4u * SHORT_WORDS);
        f->frame_kind = FRAME_SHORT;
        return;
    }
    (void)memcpy(b, &w[1], 4u * BUSY_WORDS);
    f->frame_kind = FRAME_BUSY;
    if ((b[AT_FLAGS] & (E1 | E3)) == 0u) {
        uint32_t cmd = b[AT_CMD1] >> 16;

        f->frame_kind = FRAME_NONE;
        if ((cmd & 0x7Fu) == 0x05u) {
            cmd ^= 1u;
        }
        if ((b[AT_SAVEPC] >> 24) == SAVEPC_GO_ON && (cmd & 0xA000u) == 0u &&
            k_what[cmd & 0x7Fu] > ELSEWHERE) {
            const operand_t src = get(b, AT_ETEMP, AT_STAG);
            const operand_t dst = get(b, AT_FPTEMP, AT_DTAG);

            execute(f, cmd, &src, &dst);
        }
    }
}

#endif /* M68K_020 */
