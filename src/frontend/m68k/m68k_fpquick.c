/* SPDX-License-Identifier: Apache-2.0 */
/* m68k_fpquick.c - see the header. */

#include "m68k_fpquick.h"

#include "m68k_fpu_ops.h"

#include "emu/emu_types.h"

#define TOP (1ull << 63)
#define CC_BITS (M68K_FPSR_N | M68K_FPSR_Z | M68K_FPSR_I | M68K_FPSR_NAN)
#define INEXACT (M68K_FPEXC_INEX2 | 0x08u) /* and what it accrues */

/* A number: `lo` what there is past its 64 bits, the last of which stands for
 * all that follow it. */
typedef struct {
    uint64_t hi;
    uint64_t lo;
    int32_t exp; /* as a register has it */
    uint32_t neg;
} num_t;

typedef enum { NOTHING, MOVE, ABS, NEG, ADD, SUB, MUL, DIV, CMP, TST } quick_t;

/* The two units have these at the same places, and a 68040 the forms above
 * them that say how much is kept. */
static quick_t quick_of(uint32_t op)
{
    switch (op) {
    case 0x00u:
    case 0x40u:
    case 0x44u:
        return MOVE;
    case 0x18u:
    case 0x58u:
    case 0x5Cu:
        return ABS;
    case 0x1Au:
    case 0x5Au:
    case 0x5Eu:
        return NEG;
    case 0x20u:
    case 0x60u:
    case 0x64u:
        return DIV;
    case 0x22u:
    case 0x62u:
    case 0x66u:
        return ADD;
    case 0x23u:
    case 0x63u:
    case 0x67u:
        return MUL;
    case 0x28u:
    case 0x68u:
    case 0x6Cu:
        return SUB;
    case 0x38u:
        return CMP;
    case 0x3Au:
        return TST;
    default:
        return NOTHING;
    }
}

static EMU_ALWAYS_INLINE uint32_t zeros_above(uint64_t v) /* v is not 0 */
{
    const uint32_t hi = (uint32_t)(v >> 32);

    return (hi != 0u) ? (uint32_t)__builtin_clz(hi)
                      : 32u + (uint32_t)__builtin_clz((uint32_t)v);
}

/* A register that has a number in it, and not one too small for its form. */
static EMU_ALWAYS_INLINE bool of_reg(m68k_fpreg_t r, num_t *v)
{
    const uint32_t e = r.se & 0x7FFFu;

    *v = (num_t){r.man, 0u, (int32_t)e, r.se >> 15};
    return e - 1u < 0x7FFEu && (r.man & TOP) != 0u;
}

static EMU_ALWAYS_INLINE bool of_memory(uint32_t fmt, const uint32_t op[3], num_t *v)
{
    int32_t n;
    uint32_t e;

    switch (fmt) {
    case M68K_FPF_D:
        e = (op[0] >> 20) & 0x7FFu;
        *v = (num_t){TOP | ((uint64_t)(op[0] & 0xFFFFFu) << 43) | ((uint64_t)op[1] << 11), 0u,
                     (int32_t)e - 1023 + 16383, op[0] >> 31};
        return e - 1u < 0x7FEu;
    case M68K_FPF_S:
        e = (op[0] >> 23) & 0xFFu;
        *v = (num_t){TOP | ((uint64_t)(op[0] & 0x7FFFFFu) << 40), 0u,
                     (int32_t)e - 127 + 16383, op[0] >> 31};
        return e - 1u < 0xFEu;
    case M68K_FPF_X:
        return of_reg((m68k_fpreg_t){((uint64_t)op[1] << 32) | op[2],
                                     (uint16_t)(op[0] >> 16)}, v);
    case M68K_FPF_L:
        n = (int32_t)op[0];
        break;
    case M68K_FPF_W:
        n = (int16_t)op[0];
        break;
    case M68K_FPF_B:
        n = (int8_t)op[0];
        break;
    default:
        return false;
    }
    if (n == 0) {
        return false;
    }
    {
        const uint32_t mag = (n < 0) ? 0u - (uint32_t)n : (uint32_t)n;
        const uint32_t z = (uint32_t)__builtin_clz(mag);

        *v = (num_t){(uint64_t)(mag << z) << 32, 0u, 16383 + 31 - (int32_t)z,
                     (n < 0) ? 1u : 0u};
    }
    return true;
}

/* y + x, or y - x where `neg` is x's sign turned round; not if nothing is
 * left, whose sign is the rounding mode's. */
static EMU_ALWAYS_INLINE bool sum(num_t y, num_t x, num_t *r)
{
    uint64_t hi;
    uint64_t lo = 0u;
    uint32_t d;

    if (y.exp < x.exp || (y.exp == x.exp && y.hi < x.hi)) {
        const num_t was = y;

        y = x;
        x = was;
    }
    d = (uint32_t)(y.exp - x.exp);
    hi = x.hi;
    if (d >= 64u) {
        lo = (d == 64u)   ? hi
             : (d < 128u) ? (hi >> (d - 64u)) | (((hi << (128u - d)) != 0u) ? 1u : 0u)
                          : 1u;
        hi = 0u;
    } else if (d != 0u) {
        lo = hi << (64u - d);
        hi >>= d;
    }
    r->neg = y.neg;
    r->exp = y.exp;
    if (y.neg == x.neg) {
        hi += y.hi;
        if (hi < y.hi) {
            lo = (lo >> 1) | (lo & 1u) | (hi << 63);
            hi = (hi >> 1) | TOP;
            r->exp++;
        }
    } else {
        uint32_t z;

        hi = y.hi - hi - ((lo != 0u) ? 1u : 0u);
        lo = 0u - lo;
        if (hi == 0u) {
            return false; /* or next to nothing */
        }
        z = zeros_above(hi);
        if (z != 0u) {
            hi = (hi << z) | (lo >> (64u - z));
            lo <<= z;
            r->exp -= (int32_t)z;
        }
    }
    r->hi = hi;
    r->lo = lo;
    return true;
}

static EMU_ALWAYS_INLINE void product(num_t y, num_t x, num_t *r)
{
    const uint64_t yh = y.hi >> 32;
    const uint64_t yl = (uint32_t)y.hi;
    const uint64_t xh = x.hi >> 32;
    const uint64_t xl = (uint32_t)x.hi;
    const uint64_t ll = yl * xl;
    const uint64_t lh = yl * xh;
    const uint64_t hl = yh * xl;
    const uint64_t mid = (ll >> 32) + (uint32_t)lh + (uint32_t)hl;

    r->hi = yh * xh + (lh >> 32) + (hl >> 32) + (mid >> 32);
    r->lo = (mid << 32) | (uint32_t)ll;
    r->exp = y.exp + x.exp - 16383 + 1;
    r->neg = y.neg ^ x.neg;
    if ((r->hi & TOP) == 0u) {
        r->hi = (r->hi << 1) | (r->lo >> 63);
        r->lo <<= 1;
        r->exp--;
    }
}

/* One digit of 32 bits: *rem and the next 32 bits below it by d, whose first
 * bit is 1; *rem is less than d, before and after. */
static EMU_ALWAYS_INLINE uint32_t digit(uint64_t *rem, uint32_t next, uint64_t d)
{
    const uint32_t dh = (uint32_t)(d >> 32);
    const uint32_t dl = (uint32_t)d;
    uint64_t q = *rem / dh;
    uint64_t r = *rem % dh;

    /* too large by two at the most, and seldom at all */
    while ((q >> 32) != 0u || q * dl > ((r << 32) | next)) {
        q--;
        r += dh;
        if ((r >> 32) != 0u) {
            break;
        }
    }
    *rem = ((*rem << 32) | next) - q * d;
    return (uint32_t)q;
}

static void ratio(num_t y, num_t x, num_t *r)
{
    uint64_t rem = y.hi;
    uint32_t next = 0u;
    uint64_t q;

    r->exp = y.exp - x.exp + 16383 - 1;
    if (y.hi >= x.hi) {
        rem = y.hi >> 1;
        next = (uint32_t)(y.hi << 31);
        r->exp++;
    }
    q = (uint64_t)digit(&rem, next, x.hi) << 32;
    q |= digit(&rem, 0u, x.hi);
    r->hi = q;
    r->lo = (rem == 0u) ? 0u : (rem >= x.hi - rem) ? TOP | ((rem != x.hi - rem) ? 1u : 0u) : 1u;
    r->neg = y.neg ^ x.neg;
}

/* What is left of `v` in so many bits, and whether anything went. */
static EMU_ALWAYS_INLINE bool rounded(num_t *v, uint32_t bits, fpw_round_t mode)
{
    const uint32_t off = 64u - bits;
    const uint64_t tail = (off == 0u) ? v->lo : (v->hi << bits) | ((v->lo != 0u) ? 1u : 0u);
    const uint64_t ulp = 1ull << off;
    bool up;

    if (tail == 0u) {
        return false;
    }
    v->hi &= ~(ulp - 1u);
    switch (mode) {
    case FPW_RN:
        up = tail > TOP || (tail == TOP && (v->hi & ulp) != 0u);
        break;
    case FPW_RZ:
        up = false;
        break;
    default:
        up = (v->neg != 0u) == (mode == FPW_RM);
        break;
    }
    if (up) {
        v->hi += ulp;
        if (v->hi == 0u) {
            v->hi = TOP;
            v->exp++;
        }
    }
    return true;
}

/* The mantissa's bits, and the exponents that there are numbers for. */
typedef struct {
    uint8_t bits;
    int16_t least;
    int16_t most;
} room_t;

static const room_t k_room[3] = {
    {64u, 1, 0x7FFE},
    {24u, 16383 - 126, 16383 + 127},
    {53u, 16383 - 1022, 16383 + 1023},
};

/*
 * `v` as there is room for it, and whether it was cut; or false. What was too
 * small before it was rounded has underflowed, whatever it is afterwards, and
 * what is too large afterwards has overflowed.
 */
static EMU_ALWAYS_INLINE bool fitted(const m68k_fpu_t *f, num_t *v, const room_t *room,
                                     fpw_round_t mode, bool *cut)
{
    if (v->exp < room->least) {
        return false;
    }
    *cut = rounded(v, room->bits, mode);
    return v->exp <= room->most &&
           !(*cut && (f->fpcr & (M68K_FPEXC_INEX2 | M68K_FPEXC_INEX1)) != 0u);
}

/* -1, 0 or 1. */
static EMU_ALWAYS_INLINE int32_t compared(const num_t *y, const num_t *x)
{
    int32_t c;

    if (y->neg != x->neg) {
        return (y->neg != 0u) ? -1 : 1;
    }
    c = (y->exp != x->exp) ? ((y->exp > x->exp) ? 1 : -1)
                           : (y->hi > x->hi) - (y->hi < x->hi);
    return (y->neg != 0u) ? -c : c;
}

/* What FPSR keeps of what it had. */
static EMU_ALWAYS_INLINE uint32_t kept(const m68k_fpu_t *f)
{
    return f->fpsr & ~(CC_BITS | M68K_FPU_EXC_BYTE);
}

/* The precision of a result: FPCR's, or a 68040's instruction's own. */
static EMU_ALWAYS_INLINE const room_t *room_of(const m68k_fpu_t *f, uint32_t cmd)
{
    if ((cmd & 0x40u) != 0u) {
        return &k_room[((cmd & 4u) != 0u) ? 2u : 1u];
    }
    return &k_room[((f->fpcr >> 6) & 3u) % 3u]; /* the fourth is the first */
}

static EMU_ALWAYS_INLINE bool into(m68k_fpu_t *f, uint32_t cmd, num_t *r)
{
    m68k_fpreg_t *const fp = &f->fp[(cmd >> 7) & 7u];
    bool cut;

    if (!fitted(f, r, room_of(f, cmd), (fpw_round_t)((f->fpcr >> 4) & 3u), &cut)) {
        return false;
    }
    fp->man = r->hi;
    fp->se = (uint16_t)((r->neg << 15) | (uint32_t)r->exp);
    f->fpsr = kept(f) | ((r->neg != 0u) ? M68K_FPSR_N : 0u) | (cut ? INEXACT : 0u);
    return true;
}

static uint32_t codes(int32_t c, uint32_t neg)
{
    return (c == 0) ? M68K_FPSR_Z | ((neg != 0u) ? M68K_FPSR_N : 0u)
                    : ((c < 0) ? M68K_FPSR_N : 0u);
}

/* An operand that is a number, or nought. */
static bool nought_or_number(uint32_t fmt, const uint32_t op[3], num_t *v, bool *nought)
{
    uint32_t bits = op[0];

    if (of_memory(fmt, op, v)) {
        *nought = false;
        return true;
    }
    *nought = true;
    v->neg = bits >> 31;
    switch (fmt) {
    case M68K_FPF_D:
        return ((bits << 1) | op[1]) == 0u;
    case M68K_FPF_X:
        return ((bits & 0x7FFF0000u) | op[1] | op[2]) == 0u;
    case M68K_FPF_S:
        return (bits << 1) == 0u;
    case M68K_FPF_L:
    case M68K_FPF_W:
    case M68K_FPF_B:
        v->neg = 0u;
        return true; /* or it was a number */
    default:
        return false;
    }
}

/* The same as m68k_fpu_quick where one of the two is a nought, or both are.
 * Not what is infinite, nor a sum of two of them, whose sign is another
 * matter. */
static EMU_NOINLINE bool with_nought(m68k_fpu_t *f, uint32_t cmd, quick_t what,
                                     const uint32_t op[3])
{
    m68k_fpreg_t *const fp = &f->fp[(cmd >> 7) & 7u];
    const uint32_t from = (cmd >> 10) & 7u;
    const uint32_t keep = kept(f);
    bool x0;
    bool y0 = false;
    uint32_t w[3];
    num_t x;
    num_t y = {0};
    bool ok;

    if ((cmd & 0x4000u) == 0u) {
        m68k_fpu_get_reg(f, from, w);
        ok = nought_or_number(M68K_FPF_X, w, &x, &x0);
    } else {
        ok = nought_or_number(from, op, &x, &x0);
    }
    if (what >= ADD && what <= CMP) {
        m68k_fpu_get_reg(f, (cmd >> 7) & 7u, w);
        ok = nought_or_number(M68K_FPF_X, w, &y, &y0) && ok;
    }
    if (!ok) {
        return false;
    }
    switch (what) {
    case CMP: {
        const int32_t c = (x0 && y0) ? 0
                          : x0       ? ((y.neg != 0u) ? -1 : 1)
                                     : ((x.neg != 0u) ? 1 : -1);

        f->fpsr = keep | codes(c, y.neg);
        return true;
    }
    case TST:
        f->fpsr = keep | codes(0, x.neg);
        return true;
    case SUB:
        x.neg ^= 1u;
        return (x0 != y0) && into(f, cmd, x0 ? &y : &x);
    case ADD:
        return (x0 != y0) && into(f, cmd, x0 ? &y : &x);
    case DIV:
        if (x0) {
            return false;
        }
        x.neg ^= y.neg;
        break;
    case MUL:
        x.neg ^= y.neg;
        break;
    default:
        x.neg = (what == MOVE) ? x.neg : (what == NEG) ? x.neg ^ 1u : 0u;
        break;
    }
    fp->man = 0u;
    fp->se = (uint16_t)(x.neg << 15);
    f->fpsr = keep | codes(0, x.neg);
    return true;
}

static EMU_ALWAYS_INLINE bool operate(m68k_fpu_t *f, uint32_t cmd, const uint32_t op[3])
{
    const quick_t what = quick_of(cmd & 0x7Fu);
    const uint32_t from = (cmd >> 10) & 7u;
    num_t x;
    num_t y;
    num_t r;

    if (what == NOTHING) {
        return false;
    }
    if (EMU_UNLIKELY(!(((cmd & 0x4000u) == 0u) ? of_reg(f->fp[from], &x)
                                               : of_memory(from, op, &x)) ||
                     (what >= ADD && what <= CMP && !of_reg(f->fp[(cmd >> 7) & 7u], &y)))) {
        return with_nought(f, cmd, what, op);
    }
    switch (what) {
    case CMP:
        f->fpsr = kept(f) | codes(compared(&y, &x), y.neg);
        return true;
    case TST:
        f->fpsr = kept(f) | ((x.neg != 0u) ? M68K_FPSR_N : 0u);
        return true;
    case SUB:
        x.neg ^= 1u;
        return sum(y, x, &r) && into(f, cmd, &r);
    case ADD:
        return sum(y, x, &r) && into(f, cmd, &r);
    case MUL:
        product(y, x, &r);
        break;
    case DIV:
        ratio(y, x, &r);
        break;
    default:
        r = x;
        r.neg = (what == MOVE) ? x.neg : (what == NEG) ? x.neg ^ 1u : 0u;
        break;
    }
    return into(f, cmd, &r);
}

bool m68k_fpu_quick(m68k_fpu_t *f, uint32_t cmd, const uint32_t op[3])
{
    if (!operate(f, cmd, op)) {
        return false;
    }
    f->command = (uint16_t)cmd;
    return true;
}

/* A number as an integer of so many bits, and not the least there is, which a
 * 68040 has a word to say of. */
static EMU_ALWAYS_INLINE bool whole_number(const m68k_fpu_t *f, const num_t *v, uint32_t bits,
                                           uint32_t *n, bool *cut)
{
    const fpw_round_t mode = (fpw_round_t)((f->fpcr >> 4) & 3u);
    const int32_t e = v->exp - 16383;
    uint64_t tail;

    if (e >= (int32_t)bits - 1) {
        return false;
    }
    *n = (e < 0) ? 0u : (uint32_t)(v->hi >> (63 - e));
    tail = (e >= 0) ? v->hi << (e + 1) : (e == -1) ? v->hi : 1u;
    *cut = tail != 0u;
    if (mode == FPW_RN) {
        *n += (tail > TOP || (tail == TOP && (*n & 1u) != 0u)) ? 1u : 0u;
    } else if (mode != FPW_RZ) {
        *n += (*cut && (v->neg != 0u) == (mode == FPW_RM)) ? 1u : 0u;
    }
    if ((*n >> (bits - 1u)) != 0u) {
        return false;
    }
    *n = ((v->neg != 0u) ? 0u - *n : *n) & (0xFFFFFFFFu >> (32u - bits));
    return !(*cut && (f->fpcr & (M68K_FPEXC_INEX2 | M68K_FPEXC_INEX1)) != 0u);
}

bool m68k_fpu_quick_operand(const m68k_fpu_t *f, uint32_t cmd, uint32_t op[3], bool *was_cut)
{
    const uint32_t fmt = (cmd >> 10) & 7u;
    const m68k_fpreg_t from = f->fp[(cmd >> 7) & 7u];
    const room_t *const room = &k_room[(fmt == M68K_FPF_S) ? 1u : (fmt == M68K_FPF_D) ? 2u : 0u];
    bool cut = false;
    num_t v;

    if (EMU_UNLIKELY(!of_reg(from, &v))) {
        if ((from.se & 0x7FFFu) != 0u || from.man != 0u) {
            return false;
        }
        v.exp = 0; /* and nothing to round */
    }
    switch (fmt) {
    case M68K_FPF_L:
    case M68K_FPF_W:
    case M68K_FPF_B:
        op[0] = 0u;
        if (v.exp != 0 && !whole_number(f, &v, 8u * m68k_fpu_bytes[fmt], op, &cut)) {
            return false;
        }
        break;
    case M68K_FPF_S:
    case M68K_FPF_D:
    case M68K_FPF_X:
        op[0] = (uint32_t)(from.se & 0x8000u) << 16;
        op[1] = 0u;
        op[2] = 0u;
        if (v.exp == 0) {
            break;
        }
        if (!fitted(f, &v, room, (fpw_round_t)((f->fpcr >> 4) & 3u), &cut)) {
            return false;
        }
        if (fmt == M68K_FPF_S) {
            op[0] |= ((uint32_t)(v.exp - 16383 + 127) << 23) |
                     ((uint32_t)(v.hi >> 40) & 0x7FFFFFu);
        } else if (fmt == M68K_FPF_D) {
            op[0] |= ((uint32_t)(v.exp - 16383 + 1023) << 20) |
                     ((uint32_t)(v.hi >> 43) & 0xFFFFFu);
            op[1] = (uint32_t)(v.hi >> 11);
        } else {
            op[0] |= (uint32_t)v.exp << 16;
            op[1] = (uint32_t)(v.hi >> 32);
            op[2] = (uint32_t)v.hi;
        }
        break;
    default:
        return false;
    }
    *was_cut = cut;
    return true;
}

void m68k_fpu_quick_stored(m68k_fpu_t *f, uint32_t cmd, bool was_cut)
{
    if (was_cut) {
        f->exceptional = f->fp[(cmd >> 7) & 7u];
    }
    f->command = (uint16_t)cmd;
    f->fpsr = (f->fpsr & ~M68K_FPU_EXC_BYTE) | (was_cut ? INEXACT : 0u);
}

bool m68k_fpu_quick_store(m68k_fpu_t *f, uint32_t cmd, uint32_t op[3])
{
    bool was_cut;

    if (!m68k_fpu_quick_operand(f, cmd, op, &was_cut)) {
        return false;
    }
    m68k_fpu_quick_stored(f, cmd, was_cut);
    return true;
}
