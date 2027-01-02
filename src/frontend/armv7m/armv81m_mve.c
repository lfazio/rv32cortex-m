/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv81m_mve.c - the vector instructions of ARMv8.1-M (MVE, "Helium").
 *
 * **A whole vector at a time.** The manual executes four beats, and says
 * what a program may see between them: an exception between two beats
 * leaves the beats done in EPSR.ECI, and the instruction is finished on
 * return. This core takes an exception between instructions -- so ECI is
 * set by it only where a load or store faults halfway -- and honours what
 * ECI it finds, a frame having been written by somebody else.
 *
 * What an instruction may write is a mask of sixteen bits, one a byte:
 * the VPT block's, the last iteration of a tail-predicated loop's, and
 * the beats not yet done. Lanes are taken out of the register into 64-bit
 * integers, computed on, and put back under that mask: one path for the
 * three widths, and none of the arithmetic below can overflow it except
 * where it says so.
 */

#include "armv81m.h"

#include "armv7m_exc.h"

#include <string.h>

typedef armv7m_exc_t X;
#define OK ARMV7M_X_NONE

static inline uint32_t bit(uint32_t w, uint32_t n)
{
    return (w >> n) & 1u;
}

/* ------------------------------------------------------------------ */
/* Lanes                                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    int64_t v[16];
} lanes_t;

static void get_s(const armv7m_cpu_t *c, uint32_t q, uint32_t es, lanes_t *l)
{
    const uint8_t *const p = (const uint8_t *)&c->s[q * 4u];

    switch (es) {
    case 0u:
        for (uint32_t i = 0u; i < 16u; i++) {
            l->v[i] = (int8_t)p[i];
        }
        break;
    case 1u:
        for (uint32_t i = 0u; i < 8u; i++) {
            int16_t h;

            memcpy(&h, p + 2u * i, 2u);
            l->v[i] = h;
        }
        break;
    default:
        for (uint32_t i = 0u; i < 4u; i++) {
            l->v[i] = (int32_t)c->s[q * 4u + i];
        }
        break;
    }
}

static void get_u(const armv7m_cpu_t *c, uint32_t q, uint32_t es, lanes_t *l)
{
    const int64_t m = (int64_t)(0xFFFFFFFFu >> (32u - (8u << es)));

    get_s(c, q, es, l);
    for (uint32_t i = 0u; i < (16u >> es); i++) {
        l->v[i] &= m;
    }
}

static void get(const armv7m_cpu_t *c, uint32_t q, uint32_t es, bool u,
                lanes_t *l)
{
    if (u) {
        get_u(c, q, es, l);
    } else {
        get_s(c, q, es, l);
    }
}

/* Sixteen bytes into Qd, those of `mask`. */
static void put_bytes(armv7m_cpu_t *c, uint32_t q, const uint8_t *b,
                      uint32_t mask)
{
    uint8_t *const p = (uint8_t *)&c->s[q * 4u];

    if (mask == 0xFFFFu) {
        memcpy(p, b, 16u);
        return;
    }
    for (uint32_t i = 0u; i < 16u; i++) {
        if (((mask >> i) & 1u) != 0u) {
            p[i] = b[i];
        }
    }
}

/* Lanes of 1 << es bytes, 8 among them, from the low bits of each. */
static void put(armv7m_cpu_t *c, uint32_t q, uint32_t es, const lanes_t *l,
                uint32_t mask)
{
    uint8_t b[16];
    const uint32_t n = 1u << es;

    for (uint32_t i = 0u; i < (16u >> es); i++) {
        const uint64_t v = (uint64_t)l->v[i];

        memcpy(b + (size_t)i * n, &v, n); /* little-endian, as every host */
    }
    put_bytes(c, q, b, mask);
}

/* ------------------------------------------------------------------ */
/* Predication                                                         */
/* ------------------------------------------------------------------ */

static const uint8_t k_beats_done[16] = {
    [ECI_A0] = 1u, [ECI_A0A1] = 3u, [ECI_A0A1A2] = 7u, [ECI_A0A1A2B0] = 7u};

static inline uint32_t beats_to_bytes(uint32_t beats)
{
    return (beats & 1u) * 0xFu | (beats & 2u) * 0x78u | (beats & 4u) * 0x3C0u |
           (beats & 8u) * 0x1E00u;
}

/* Bytes a tail-predicated loop lets an instruction write... */
static uint32_t tail_mask(const armv7m_cpu_t *c)
{
    const uint32_t lt = armv81m_ltpsize(c);
    uint32_t m = 0xFFFFu;

    if (lt < 4u) {
        const uint32_t lr = c->r[ARMV7M_LR];

        if (lr <= (16u >> lt)) {
            m &= (1u << (lr << lt)) - 1u;
        }
    }
    return m;
}

/* ...and what a VPT block's predicate leaves of that. */
static uint32_t element_mask(const armv7m_cpu_t *c)
{
    const uint32_t vpr = c->vpr;
    uint32_t m = tail_mask(c);

    if ((vpr & VPR_MASK01) != 0u) {
        m &= vpr | 0xFF00u;
    }
    if ((vpr & VPR_MASK23) != 0u) {
        m &= vpr | 0x00FFu;
    }
    return m;
}

uint32_t armv81m_mve_mask(const armv7m_cpu_t *c)
{
    return element_mask(c);
}

/* VPTAdvance, for the beats of an instruction: `beats` a mask of them. */
static void vpt_advance(armv7m_cpu_t *c, uint32_t beats)
{
    uint32_t vpr = c->vpr;

    if ((vpr & VPR_MASK) == 0u) {
        return;
    }
    for (uint32_t pair = 0u; pair < 2u; pair++) {
        const uint32_t sh = 16u + 4u * pair;
        const uint32_t st = (vpr >> sh) & 15u;
        const uint32_t two = (beats >> (2u * pair)) & 3u;

        if (st == 0u || two == 0u) {
            continue;
        }
        if (st != 8u && (st & 8u) != 0u) {
            vpr ^= beats_to_bytes(two << (2u * pair));
        }
        if ((two & 2u) != 0u) { /* the mask itself on the odd beat */
            vpr = (vpr & ~(15u << sh)) |
                  ((st == 8u ? 0u : (st << 1) & 15u) << sh);
        }
    }
    c->vpr = vpr;
}

/* ------------------------------------------------------------------ */
/* Arithmetic                                                          */
/* ------------------------------------------------------------------ */

/* To `bits` bits, signed or not, and whether that changed it. */
static int64_t sat(int64_t v, uint32_t bits, bool u, bool *q)
{
    const int64_t hi =
        u ? (int64_t)((1ull << bits) - 1u) : (int64_t)((1ull << (bits - 1u)) - 1u);
    const int64_t lo = u ? 0 : -hi - 1;

    if (v > hi) {
        *q = true;
        return hi;
    }
    if (v < lo) {
        *q = true;
        return lo;
    }
    return v;
}

/* v shifted left by n, right where it is negative: |v| < 2^32. A right
 * shift rounds where asked, a left one saturates where asked. */
static int64_t shl(int64_t v, int32_t n, uint32_t bits, bool u, bool rnd,
                   bool saturate, bool *q)
{
    if (n < 0) {
        const uint32_t s = (uint32_t)-n;

        if (s > 40u) {
            return (rnd || v >= 0) ? 0 : -1;
        }
        return (v + (rnd ? (int64_t)1 << (s - 1u) : 0)) >> s;
    }
    if ((uint32_t)n >= bits) {
        if (!saturate || v == 0) {
            return 0;
        }
        return sat(v < 0 ? INT64_MIN : INT64_MAX, bits, u, q);
    }
    v = (int64_t)((uint64_t)v << n);
    return saturate ? sat(v, bits, u, q) : v;
}

static uint32_t clz_lane(uint32_t v, uint32_t bits)
{
    return v == 0u ? bits : (uint32_t)__builtin_clz(v) - (32u - bits);
}

static uint32_t rbit(uint32_t v)
{
    v = ((v >> 1) & 0x55555555u) | ((v & 0x55555555u) << 1);
    v = ((v >> 2) & 0x33333333u) | ((v & 0x33333333u) << 2);
    v = ((v >> 4) & 0x0F0F0F0Fu) | ((v & 0x0F0F0F0Fu) << 4);
    return __builtin_bswap32(v);
}

/* AdvSIMDExpandImm. */
uint64_t armv81m_expand_imm(uint32_t op, uint32_t cmode, uint32_t imm8)
{
    uint32_t w;

    switch (cmode >> 1) {
    case 0u:
    case 1u:
    case 2u:
    case 3u:
        w = imm8 << (8u * (cmode >> 1));
        break;
    case 4u:
        w = imm8 * 0x00010001u;
        break;
    case 5u:
        w = imm8 * 0x01000100u;
        break;
    case 6u:
        w = (cmode & 1u) != 0u ? (imm8 << 16) | 0xFFFFu : (imm8 << 8) | 0xFFu;
        break;
    default:
        if ((cmode & 1u) != 0u) {
            w = (uint32_t)fpx_expand_imm(FMT_S, imm8);
        } else if (op == 0u) {
            w = imm8 * 0x01010101u;
        } else {
            uint64_t v = 0u;

            for (uint32_t i = 0u; i < 8u; i++) {
                v |= ((imm8 >> i) & 1u) != 0u ? 0xFFull << (8u * i) : 0u;
            }
            return v;
        }
        break;
    }
    return ((uint64_t)w << 32) | w;
}

/*
 * The conditions of VCMP and VPT, as their three bits spell them: eq, ne;
 * cs, hi, which compare unsigned; ge, lt, gt, le.
 */
uint32_t armv81m_vcmp_cond(uint32_t w)
{
    const uint32_t fc = bit(w, 7);

    if (bit(w, 12) == 0u) {
        const bool cs = bit(w, 6) ? bit(w, 5) != 0u : bit(w, 0) != 0u;

        return (cs ? 2u : 0u) | fc;
    }
    return 4u | ((bit(w, 6) ? bit(w, 5) : bit(w, 0)) << 1) | fc;
}

static bool int_cond(uint32_t k, int64_t a, int64_t b)
{
    switch (k) {
    case 0u:
        return a == b;
    case 1u:
        return a != b;
    case 2u:
    case 4u:
        return a >= b;
    case 3u:
    case 6u:
        return a > b;
    case 5u:
        return a < b;
    default:
        return a <= b;
    }
}

/* The same on FPCompare's flags, NZCV in the low bits. */
static bool flags_cond(uint32_t k, uint32_t f)
{
    const bool n = (f & 8u) != 0u;
    const bool z = (f & 4u) != 0u;
    const bool cy = (f & 2u) != 0u;
    const bool v = (f & 1u) != 0u;

    switch (k) {
    case 0u:
        return z;
    case 1u:
        return !z;
    case 2u:
        return cy;
    case 3u:
        return cy && !z;
    case 4u:
        return n == v;
    case 5u:
        return n != v;
    case 6u:
        return !z && n == v;
    default:
        return z || n != v;
    }
}

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

/* One element. An MVE access is aligned to its element, whatever
 * CCR.UNALIGN_TRP says. */
static X ld(armv7m_cpu_t *c, uint32_t addr, uint32_t size, uint32_t *v)
{
    if ((addr & (size - 1u)) != 0u) {
        return ARMV7M_X_UNALIGNED;
    }
    return armv7m_mem_read(c, addr, size, false, v);
}

static X st(armv7m_cpu_t *c, uint32_t addr, uint32_t size, uint32_t v)
{
    if ((addr & (size - 1u)) != 0u) {
        return ARMV7M_X_UNALIGNED;
    }
    return armv7m_mem_write(c, addr, size, false, v);
}

/*
 * Two beats at a time, as a Cortex-M55 does them, or one where each beat
 * has two addresses of its own: a fault finds the first `n` done and says
 * so in ECI, which the exception stacks.
 */
static void beats_done(armv7m_cpu_t *c, uint32_t n)
{
    static const uint8_t k_eci[4] = {ECI_NONE, ECI_A0, ECI_A0A1, ECI_A0A1A2};

    if (n != 0u) {
        c->xpsr = (c->xpsr & ~ECI_MASK) | ((uint32_t)k_eci[n] << ECI_SHIFT);
    }
}

/* What the DWT has as one access: half a vector, or an element that has an address of
 * its own. */
static void together(armv7m_cpu_t *c, uint32_t addr, uint32_t bytes, uint32_t size,
                     bool load)
{
#if ARMV7M_TU
    if (EMU_UNLIKELY(c->tu.data)) {
        armv7m_tu_vector(c, addr, bytes, size, !load);
    }
#else
    (void)c;
    (void)addr;
    (void)bytes;
    (void)size;
    (void)load;
#endif
}

static uint32_t extend(uint32_t v, uint32_t bytes, bool u)
{
    if (u || bytes == 4u) {
        return v;
    }
    return bytes == 1u ? (uint32_t)(int32_t)(int8_t)v
                       : (uint32_t)(int32_t)(int16_t)v;
}

/* VLDR and VSTR of every kind: `lane` is the register's, 1 << ms bytes a
 * memory element, and each lane's address base + offset. */
static X mem_op(armv7m_cpu_t *c, uint32_t w, uint32_t op, uint32_t flags,
                uint32_t lane, uint32_t mask, uint32_t done)
{
    const uint32_t qd = (w >> 13) & 7u;
    const bool load = bit(w, 20) != 0u;
    const bool u = bit(w, 28) != 0u;
    uint32_t ms = (flags & F_WB) ? 0u : (flags & F_WH) ? 1u : 2u;
    uint32_t addr[16];
    uint32_t wb_reg = 16u;
    uint32_t wb_val = 0u;
    uint32_t qm = 8u; /* a vector of addresses to write back */
    uint32_t tick = 2u; /* beats done together */
    uint32_t unit = 0u; /* elements the DWT has together, where they are not in a row */

    switch (op) {
    case MVE_VLDRX: /* contiguous, widening or narrowing */
    case MVE_VSTRX:
    case MVE_VLDRC: /* contiguous, as it is */
    case MVE_VSTRC: {
        const bool x = op == MVE_VLDRX || op == MVE_VSTRX;
        const uint32_t rn = (w >> 16) & (x ? 7u : 15u);
        const uint32_t base = c->r[rn];
        uint32_t imm;
        uint32_t a;

        if (!x) {
            ms = lane;
        }
        imm = (w & 0x7Fu) << ms;
        a = bit(w, 23) ? base + imm : base - imm;
        if (bit(w, 21)) {
            wb_reg = rn;
            wb_val = a;
        }
        if (!bit(w, 24)) {
            a = base;
        }
        for (uint32_t i = 0u; i < (16u >> lane); i++) {
            addr[i] = a + (i << ms);
        }
        break;
    }
    case MVE_VLDRG: /* a base and a vector of offsets */
    case MVE_VSTRG: {
        const uint32_t base = c->r[(w >> 16) & 15u];
        lanes_t o;

        if (lane != 2u) {
            tick = 1u;
        }
        get_u(c, (w >> 1) & 7u, lane, &o);
        for (uint32_t i = 0u; i < (16u >> lane); i++) {
            addr[i] = base + ((uint32_t)o.v[i] << (bit(w, 0) ? ms : 0u));
        }
        unit = 1u;
        break;
    }
    case MVE_VLDRD: /* the same of doublewords, two words each */
    case MVE_VSTRD: {
        const uint32_t base = c->r[(w >> 16) & 15u];
        const uint32_t *const o = &c->s[((w >> 1) & 7u) * 4u];

        for (uint32_t i = 0u; i < 4u; i++) {
            addr[i] = base + (o[i & 2u] << (bit(w, 0) ? 3u : 0u)) + (i & 1u) * 4u;
        }
        unit = 2u;
        lane = 2u;
        break;
    }
    default: { /* a vector of bases and an immediate */
        const bool dbl = op == MVE_VLDRVD || op == MVE_VSTRVD;
        const uint32_t imm = (w & 0x7Fu) << (dbl ? 3u : 2u);
        const uint32_t *const b = &c->s[((w >> 17) & 7u) * 4u];

        for (uint32_t i = 0u; i < 4u; i++) {
            const uint32_t v = b[dbl ? (i & 2u) : i];

            addr[i] = (bit(w, 23) ? v + imm : v - imm) + (dbl ? (i & 1u) * 4u : 0u);
        }
        unit = dbl ? 2u : 1u;
        if (bit(w, 21)) {
            qm = (w >> 17) & 7u;
            wb_val = dbl ? 5u : 15u; /* the lanes that hold a base */
        }
        lane = 2u;
        break;
    }
    }

    for (uint32_t beat = 0u; beat < 4u; beat += tick) {
        const uint32_t beats = ((tick == 2u ? 3u : 1u) << beat) & ~done;
        uint8_t b[16];

        if (beats == 0u) {
            continue;
        }
        memset(b, 0, sizeof b);
        if (unit == 0u) {
            together(c, addr[(4u * beat) >> lane], ((4u * tick) >> lane) << ms, 1u << ms,
                     load);
        }
        for (uint32_t i = (4u * beat) >> lane; i < (4u * (beat + tick)) >> lane;
             i++) {
            const uint32_t at = i << lane;
            X x;

            if (unit != 0u && i % unit == 0u) {
                together(c, addr[i], unit << ms, 1u << ms, load);
            }
            if (((mask >> at) & 1u) == 0u) {
                continue;
            }
            if (load) {
                uint32_t v = 0u;

                x = ld(c, addr[i], 1u << ms, &v);
                v = extend(v, 1u << ms, u);
                memcpy(b + at, &v, (size_t)1u << lane);
            } else {
                uint32_t v = 0u;

                memcpy(&v, (const uint8_t *)&c->s[qd * 4u] + at,
                       (size_t)1u << lane);
                x = st(c, addr[i], 1u << ms, v);
            }
            if (x != OK) {
                vpt_advance(c, ((1u << beat) - 1u) & ~done);
                beats_done(c, beat);
                return x;
            }
        }
        if (load) { /* what is not active reads as zero */
            put_bytes(c, qd, b, beats_to_bytes(beats));
        }
        if (qm != 8u) {
            for (uint32_t i = beat; i < beat + tick; i++) {
                if (((beats >> i) & 1u) != 0u && ((wb_val >> i) & 1u) != 0u) {
                    c->s[qm * 4u + i] = addr[i];
                }
            }
        }
    }
    if (wb_reg != 16u) {
        c->r[wb_reg] = wb_val;
    }
    return OK;
}

/*
 * VLD2, VLD4 and their stores: one of the two, or four, instructions that
 * together move a structure's registers. Each does two words of memory in
 * each half of it, at an offset `pat` chooses, and is not predicated. A
 * load refused in a half of it leaves that half's lanes alone.
 */
static X interleaved(armv7m_cpu_t *c, uint32_t w, uint32_t op, uint32_t es,
                     uint32_t done)
{
    const uint32_t qd = (w >> 13) & 7u;
    const uint32_t rn = (w >> 16) & 15u;
    const bool four = op == MVE_VLD4 || op == MVE_VST4;
    const bool load = bit(w, 20) != 0u;
    const uint32_t pat = (w >> 5) & (four ? 3u : 1u);
    const uint32_t base = c->r[rn];
    uint32_t q[32];

    memcpy(q, c->s, sizeof q);
    for (uint32_t beat = 0u; beat < 4u; beat++) {
        const uint32_t hi = beat >> 1;
        const uint32_t lo = beat & 1u;
        const uint32_t word =
            four ? (hi << 3) | (((hi + pat) & 3u) << 1) | lo
                 : (hi << 2) | (((hi + pat) & 1u) << 1) | lo;
        const uint32_t p0 = pat & 1u;
        const uint32_t xb =
            four ? (hi << 1) | ((pat >> 1) ^ (p0 & hi)) : (hi << 1) | (p0 ^ hi);

        if (beat == 2u) {
            memcpy(c->s, q, sizeof q);
        }
        if (((done >> beat) & 1u) != 0u) {
            continue;
        }
        if (lo == 0u) {
            together(c, base + 4u * word, 8u, 1u << es, load);
        }
        for (uint32_t e = 0u; e < (4u >> es); e++) {
            const uint32_t addr = base + 4u * word + (e << es);
            uint32_t y;
            uint32_t xe;
            uint8_t *p;
            uint32_t v = 0u;
            X x;

            if (four) {
                y = es == 0u ? e : es == 1u ? (lo << 1) | e : ((p0 ^ hi) << 1) | lo;
                xe = es == 0u ? ((p0 ^ hi) << 1) | lo : es == 1u ? p0 ^ hi : 0u;
            } else {
                y = es == 2u ? lo : e & 1u;
                xe = es == 0u ? (lo << 1) | (e >> 1) : es == 1u ? lo : 0u;
            }
            /* Past q7 there is no register: UNPREDICTABLE. */
            p = (uint8_t *)&q[((qd + y) & 7u) * 4u + xb] + (xe << es);
            if (load) {
                x = ld(c, addr, 1u << es, &v);
                if (x == OK) {
                    memcpy(p, &v, (size_t)1u << es);
                }
            } else {
                memcpy(&v, p, (size_t)1u << es);
                x = st(c, addr, 1u << es, v);
            }
            if (x != OK) {
                beats_done(c, 2u * hi);
                return x;
            }
        }
    }
    memcpy(c->s, q, sizeof q);
    if (bit(w, 21)) {
        c->r[rn] = base + (four ? 64u : 32u);
    }
    return OK;
}

/* ------------------------------------------------------------------ */
/* Floating point                                                      */
/* ------------------------------------------------------------------ */

/* Lane by lane, the flags of a lane that is not active thrown away. */
typedef struct {
    uint32_t live;
    uint32_t dead;
    uint32_t mode;
} vfp_t;

static uint32_t *fp_lane(vfp_t *f, uint32_t mask, uint32_t at)
{
    f->dead = f->mode;
    return ((mask >> at) & 1u) != 0u ? &f->live : &f->dead;
}

static bool fp_op(armv7m_cpu_t *c, uint32_t w, uint32_t op, uint32_t es,
                  uint32_t flags, uint32_t mask)
{
    const uint32_t qd = (w >> 13) & 7u;
    const uint32_t n = 16u >> es;
    const uint64_t sign = fpx_sign(es);
    vfp_t f;
    lanes_t a;
    lanes_t b;
    lanes_t d;
    lanes_t r;

    f.mode = fpx_standard(c->fpscr);
    f.live = f.mode;
    get_u(c, (w >> 17) & 7u, es, &a);
    get_u(c, qd, es, &d);
    if ((flags & F_SC) != 0u) {
        const uint32_t rm = w & 15u;
        const uint32_t v = c->r[rm] & (es == 1u ? 0xFFFFu : 0xFFFFFFFFu);

        for (uint32_t i = 0u; i < n; i++) {
            b.v[i] = v;
        }
    } else {
        get_u(c, (w >> 1) & 7u, es, &b);
    }

    for (uint32_t i = 0u; i < n; i++) {
        uint32_t *const fs = fp_lane(&f, mask, i << es);
        const uint64_t x = (uint64_t)a.v[i];
        const uint64_t y = (uint64_t)b.v[i];
        const uint64_t z = (uint64_t)d.v[i];
        const uint32_t odd = i & 1u;
        uint64_t v;

        switch (op) {
        case MVE_VADDF:
            v = fpx_binop(fs, es, FPX_ADD, x, y);
            break;
        case MVE_VSUBF:
            v = fpx_binop(fs, es, FPX_SUB, x, y);
            break;
        case MVE_VMULF:
            v = fpx_binop(fs, es, FPX_MUL, x, y);
            break;
        case MVE_VABDF:
            v = fpx_binop(fs, es, FPX_SUB, x, y) & ~sign;
            break;
        case MVE_VFMA:
        case MVE_VFMAR:
            v = fpx_muladd(fs, es, z, x, y);
            break;
        case MVE_VFMS:
            v = fpx_muladd(fs, es, z, x ^ sign, y);
            break;
        case MVE_VFMASR:
            v = fpx_muladd(fs, es, y, x, z);
            break;
        case MVE_VMAXNM:
            v = fpx_maxmin(fs, es, x, y, true);
            break;
        case MVE_VMINNM:
            v = fpx_maxmin(fs, es, x, y, false);
            break;
        case MVE_VMAXNMA:
            v = fpx_maxmin(fs, es, z & ~sign, y & ~sign, true);
            break;
        case MVE_VMINNMA:
            v = fpx_maxmin(fs, es, z & ~sign, y & ~sign, false);
            break;
        case MVE_VCADDF: /* a + b turned by 90 or 270 degrees */
            v = fpx_binop(fs, es, (bit(w, 24) ^ odd) != 0u ? FPX_ADD : FPX_SUB,
                          x, (uint64_t)b.v[i ^ 1u]);
            break;
        case MVE_VCMLA:
        case MVE_VCMUL: {
            const uint32_t rot = op == MVE_VCMLA ? (w >> 23) & 3u
                                                 : (bit(w, 12) << 1) | bit(w, 0);
            const bool turned = (rot & 1u) != 0u;
            const uint32_t even = i & ~1u;
            uint64_t m1 = (uint64_t)b.v[turned ? i ^ 1u : i];
            const uint64_t n1 = (uint64_t)a.v[even + (turned ? 1u : 0u)];
            const bool neg = odd != 0u ? rot >= 2u : rot == 1u || rot == 2u;

            if (neg) {
                m1 ^= sign;
            }
            v = op == MVE_VCMLA ? fpx_muladd(fs, es, z, n1, m1)
                                : fpx_binop(fs, es, FPX_MUL, n1, m1);
            break;
        }
        case MVE_VABSF:
            v = y & ~sign;
            break;
        case MVE_VNEGF:
            v = y ^ sign;
            break;
        case MVE_VRINT: {
            static const uint8_t k_rm[8] = {FPR_RN, FPR_RN, FPR_RA, FPR_RZ,
                                            0,      FPR_RM, 0,      FPR_RP};
            const uint32_t o = (w >> 7) & 7u;

            v = fpx_round_int(fs, es, y, k_rm[o], o == 1u);
            break;
        }
        case MVE_VCVTI:
            v = bit(w, 8) ? fpx_to_fixed(fs, es, y, 8u << es, 0u,
                                         bit(w, 7) != 0u, FPR_RZ)
                          : fpx_from_fixed(fs, es, (uint32_t)y, 8u << es, 0u,
                                           bit(w, 7) != 0u, FPR_RN);
            break;
        case MVE_VCVTD: {
            static const uint8_t k_rm[4] = {FPR_RA, FPR_RN, FPR_RP, FPR_RM};

            v = fpx_to_fixed(fs, es, y, 8u << es, 0u, bit(w, 7) != 0u,
                             k_rm[(w >> 8) & 3u]);
            break;
        }
        case MVE_VCVTFX: {
            const uint32_t fb = 64u - ((w >> 16) & 63u);

            v = bit(w, 8) ? fpx_to_fixed(fs, es, y, 8u << es, fb,
                                         bit(w, 28) != 0u, FPR_RZ)
                          : fpx_from_fixed(fs, es, (uint32_t)y, 8u << es, fb,
                                           bit(w, 28) != 0u, FPR_RN);
            break;
        }
        default:
            return false;
        }
        r.v[i] = (int64_t)v;
    }
    put(c, qd, es, &r, mask);
    c->fpscr |= f.live & FPS_FLAGS;
    return true;
}

/* VCVTT and VCVTB: half precision in one half of each word. */
static void fp_half(armv7m_cpu_t *c, uint32_t w, bool to_half, uint32_t mask)
{
    const uint32_t qd = (w >> 13) & 7u;
    const uint32_t *const m = &c->s[((w >> 1) & 7u) * 4u];
    const uint32_t top = bit(w, 12);
    vfp_t f;
    uint32_t r[4];

    f.mode = fpx_standard(c->fpscr);
    f.live = f.mode;
    for (uint32_t i = 0u; i < 4u; i++) {
        if (to_half) {
            uint32_t *const fs = fp_lane(&f, mask, 4u * i);
            const uint32_t h = (uint32_t)fpx_convert(fs, FMT_H, FMT_S, m[i]);
            const uint32_t old = c->s[qd * 4u + i];

            r[i] = top ? (old & 0xFFFFu) | (h << 16) : (old & 0xFFFF0000u) | h;
        } else {
            uint32_t *const fs = fp_lane(&f, mask, 4u * i + 2u * top);

            r[i] = (uint32_t)fpx_convert(fs, FMT_S, FMT_H,
                                         (m[i] >> (16u * top)) & 0xFFFFu);
        }
    }
    put_bytes(c, qd, (const uint8_t *)r, mask);
    c->fpscr |= f.live & FPS_FLAGS;
}

/* VMAXNMV and its kind: across the vector, into a general register. */
static void fp_across(armv7m_cpu_t *c, uint32_t w, uint32_t op, uint32_t es,
                      uint32_t mask)
{
    const uint32_t rda = (w >> 12) & 15u;
    const bool max = op == MVE_VMAXNMV || op == MVE_VMAXNMAV;
    const bool mag = op == MVE_VMAXNMAV || op == MVE_VMINNMAV;
    uint32_t fs = fpx_standard(c->fpscr);
    uint64_t r = c->r[rda] & (es == 1u ? 0xFFFFu : 0xFFFFFFFFu);
    lanes_t m;

    get_u(c, (w >> 1) & 7u, es, &m);
    for (uint32_t i = 0u; i < (16u >> es); i++) {
        if (((mask >> (i << es)) & 1u) != 0u) {
            uint64_t v = (uint64_t)m.v[i];

            r = fpx_convert_nan(&fs, es, r);
            v = fpx_convert_nan(&fs, es, v);
            if (mag) {
                v &= ~fpx_sign(es);
            }
            r = fpx_maxmin(&fs, es, v, r, max);
        }
    }
    c->r[rda] = (uint32_t)r;
    c->fpscr |= fs & FPS_FLAGS;
}

/* ------------------------------------------------------------------ */
/* Integers, lane by lane                                              */
/* ------------------------------------------------------------------ */

/* What the forms with two sources and a destination of one width do; a
 * the Qn lane, b the Qm lane or the scalar, d the destination's. */
static bool int_op(armv7m_cpu_t *c, uint32_t w, uint32_t op, uint32_t es,
                   uint32_t flags, uint32_t mask)
{
    const uint32_t qd = (w >> 13) & 7u;
    const uint32_t bits = 8u << es;
    const uint32_t n = 16u >> es;
    const bool u = bit(w, 28) != 0u;
    const int64_t half = (int64_t)1 << (bits - 1u);
    bool qc = false;
    lanes_t a;
    lanes_t b;
    lanes_t d;
    lanes_t r;
    bool un = u;       /* how the lanes are read */
    int32_t count = 0; /* of the shifts by an immediate or a register */

    switch (op) {
    case MVE_VHADD:
    case MVE_VRHADD:
    case MVE_VHSUB:
    case MVE_VQADD:
    case MVE_VQSUB:
    case MVE_VMAX:
    case MVE_VMIN:
    case MVE_VABD:
    case MVE_VSHLV:
    case MVE_VRSHLV:
    case MVE_VQSHLV:
    case MVE_VQRSHLV:
    case MVE_VMULH:
    case MVE_VRMULH:
        break;
    case MVE_VSHLR:
    case MVE_VRSHLR:
    case MVE_VQSHLR:
    case MVE_VQRSHLR:
        count = (int8_t)c->r[w & 15u];
        break;
    case MVE_VSHR:
    case MVE_VRSHR:
    case MVE_VSRI:
        un = u || op == MVE_VSRI;
        count = (int32_t)((w >> 16) & 63u) - (int32_t)(2u * bits);
        break;
    case MVE_VSHLI:
    case MVE_VSLI:
    case MVE_VQSHLI:
    case MVE_VQSHLU:
        un = op != MVE_VQSHLU && u;
        count = (int32_t)((w >> 16) & 63u) - (int32_t)bits;
        break;
    default:
        un = false;
        break;
    }
    get(c, (w >> 17) & 7u, es, un, &a);
    if ((flags & F_SC) != 0u) {
        const uint32_t v = c->r[w & 15u];
        int64_t s = es == 0u ? (int8_t)v : es == 1u ? (int16_t)v : (int32_t)v;

        if (un) {
            s &= (int64_t)((1ull << bits) - 1u);
        }
        for (uint32_t i = 0u; i < n; i++) {
            b.v[i] = s;
        }
    } else {
        get(c, (w >> 1) & 7u, es, un, &b);
    }
    get(c, qd, es, un, &d);

    for (uint32_t i = 0u; i < n; i++) {
        const int64_t x = a.v[i];
        const int64_t y = b.v[i];
        const int64_t z = d.v[i];
        bool q = false;
        int64_t v;

        switch (op) {
        case MVE_VADD:
            v = x + y;
            break;
        case MVE_VSUB:
            v = x - y;
            break;
        case MVE_VMUL:
            v = x * y;
            break;
        case MVE_VMLA:
            v = x * y + z;
            break;
        case MVE_VMLAS:
            v = x * z + y;
            break;
        case MVE_VHADD:
            v = (x + y) >> 1;
            break;
        case MVE_VRHADD:
            v = (x + y + 1) >> 1;
            break;
        case MVE_VHSUB:
            v = (x - y) >> 1;
            break;
        case MVE_VQADD:
            v = sat(x + y, bits, u, &q);
            break;
        case MVE_VQSUB:
            v = sat(x - y, bits, u, &q);
            break;
        case MVE_VMAX:
            v = x > y ? x : y;
            break;
        case MVE_VMIN:
            v = x < y ? x : y;
            break;
        case MVE_VABD:
            v = x > y ? x - y : y - x;
            break;
        case MVE_VMULH:
            v = u ? (int64_t)((uint64_t)x * (uint64_t)y >> bits) : (x * y) >> bits;
            break;
        case MVE_VRMULH:
            v = u ? (int64_t)(((uint64_t)x * (uint64_t)y + (uint64_t)half) >> bits)
                  : (x * y + half) >> bits;
            break;
        /* The doubling multiplies: 2xy, and its rounding, are halved and
         * shifted by one less, which is exact and stays in 64 bits. */
        case MVE_VQDMULH:
            v = sat((x * y) >> (bits - 1u), bits, false, &q);
            break;
        case MVE_VQRDMULH:
            v = sat((x * y + half / 2) >> (bits - 1u), bits, false, &q);
            break;
        case MVE_VQDMLAH:
            v = sat((x * y + z * half) >> (bits - 1u), bits, false, &q);
            break;
        case MVE_VQRDMLAH:
            v = sat((x * y + z * half + half / 2) >> (bits - 1u), bits, false, &q);
            break;
        case MVE_VQDMLASH:
            v = sat((x * z + y * half) >> (bits - 1u), bits, false, &q);
            break;
        case MVE_VQRDMLASH:
            v = sat((x * z + y * half + half / 2) >> (bits - 1u), bits, false, &q);
            break;
        case MVE_VSHLV:
            v = shl(y, (int8_t)x, bits, u, false, false, &q);
            break;
        case MVE_VRSHLV:
            v = shl(y, (int8_t)x, bits, u, true, false, &q);
            break;
        case MVE_VQSHLV:
            v = shl(y, (int8_t)x, bits, u, false, true, &q);
            break;
        case MVE_VQRSHLV:
            v = shl(y, (int8_t)x, bits, u, true, true, &q);
            break;
        case MVE_VSHLR:
            v = shl(z, count, bits, u, false, false, &q);
            break;
        case MVE_VRSHLR:
            v = shl(z, count, bits, u, true, false, &q);
            break;
        case MVE_VQSHLR:
            v = shl(z, count, bits, u, false, true, &q);
            break;
        case MVE_VQRSHLR:
            v = shl(z, count, bits, u, true, true, &q);
            break;
        case MVE_VSHR:
        case MVE_VSHLI:
            v = shl(y, count, bits, u, false, false, &q);
            break;
        case MVE_VRSHR:
            v = shl(y, count, bits, u, true, false, &q);
            break;
        case MVE_VQSHLI:
            v = shl(y, count, bits, u, false, true, &q);
            break;
        case MVE_VQSHLU:
            v = shl(y, count, bits, true, false, true, &q);
            break;
        case MVE_VSRI: {
            const uint32_t keep = (uint32_t)-count;
            const uint64_t m = (2ull * (uint64_t)half - 1u) >> keep;

            v = (int64_t)(((uint64_t)z & ~m) | ((uint64_t)y >> keep));
            break;
        }
        case MVE_VSLI: {
            const uint64_t m = (1ull << count) - 1u;

            v = (int64_t)(((uint64_t)z & m) | ((uint64_t)y << count));
            break;
        }
        case MVE_VCADD: /* a + b turned by 90 or 270 degrees */
            v = (bit(w, 12) ^ (i & 1u)) != 0u ? x + b.v[i ^ 1u] : x - b.v[i ^ 1u];
            break;
        case MVE_VHCADD:
            v = ((bit(w, 12) ^ (i & 1u)) != 0u ? x + b.v[i ^ 1u]
                                               : x - b.v[i ^ 1u]) >> 1;
            break;
        case MVE_VQDMLADH:
        case MVE_VQRDMLADH:
        case MVE_VQDMLSDH:
        case MVE_VQRDMLSDH: {
            const uint32_t ex = bit(w, 12);
            const bool rnd = op == MVE_VQRDMLADH || op == MVE_VQRDMLSDH;
            const bool sub = op == MVE_VQDMLSDH || op == MVE_VQRDMLSDH;
            int64_t p;
            int64_t s;

            if ((i & 1u) != ex) {
                v = z; /* the half of the pair that is not written */
                break;
            }
            p = ex ? x * b.v[i - 1u] : x * y;
            s = ex ? a.v[i - 1u] * y : a.v[i + 1u] * b.v[i + 1u];
            if (sub) {
                s = -s;
            }
            if (__builtin_add_overflow(p, s, &s)) {
                q = true; /* two products of the least number */
                v = half - 1;
                break;
            }
            v = sat((s + (rnd ? half / 2 : 0)) >> (bits - 1u), bits, false, &q);
            break;
        }
        case MVE_VCLS:
            v = clz_lane((uint32_t)(y < 0 ? ~y : y), bits) - 1u;
            break;
        case MVE_VCLZ:
            v = clz_lane((uint32_t)y & (uint32_t)(2u * (uint64_t)half - 1u), bits);
            break;
        case MVE_VABS:
            v = y < 0 ? -y : y;
            break;
        case MVE_VNEG:
            v = -y;
            break;
        case MVE_VQABS:
            v = sat(y < 0 ? -y : y, bits, false, &q);
            break;
        case MVE_VQNEG:
            v = sat(-y, bits, false, &q);
            break;
        case MVE_VMAXA:
        case MVE_VMINA: {
            const int64_t m = y < 0 ? -y : y;
            const int64_t t = z & (2 * half - 1);

            v = op == MVE_VMAXA ? (t > m ? t : m) : (t < m ? t : m);
            break;
        }
        case MVE_VBRSR: {
            const uint32_t k = c->r[w & 15u] & 0xFFu;
            const uint32_t m = k > bits ? bits : k;

            v = m == 0u ? 0 : (int64_t)(rbit((uint32_t)x) >> (32u - m));
            break;
        }
        default:
            return false;
        }
        if (q && ((mask >> (i << es)) & 1u) != 0u) {
            qc = true;
        }
        r.v[i] = v;
    }
    put(c, qd, es, &r, mask);
    if (qc) {
        c->fpscr |= FPS_QC;
    }
    return true;
}

/* A result twice as wide as its sources: lane e from lane 2e + top. */
static bool long_op(armv7m_cpu_t *c, uint32_t w, uint32_t op, uint32_t es,
                    uint32_t flags, uint32_t mask)
{
    const uint32_t bits = 8u << es;
    const uint32_t top = bit(w, 12);
    const bool u = bit(w, 28) != 0u && op != MVE_VQDMULL && op != MVE_VMULLP;
    bool qc = false;
    lanes_t a;
    lanes_t b;
    lanes_t r;

    get(c, (w >> 17) & 7u, es, u || op == MVE_VMULLP, &a);
    get(c, (w >> 1) & 7u, es, u || op == MVE_VMULLP, &b);
    for (uint32_t e = 0u; e < (8u >> es); e++) {
        const uint32_t i = 2u * e + top;
        const int64_t x = a.v[i];
        int64_t y = b.v[i];

        switch (op) {
        case MVE_VMULL:
            r.v[e] = (int64_t)((uint64_t)x * (uint64_t)y);
            break;
        case MVE_VMULLP: {
            uint32_t p = 0u;

            for (uint32_t k = 0u; k < bits; k++) {
                p ^= ((y >> k) & 1) != 0 ? (uint32_t)x << k : 0u;
            }
            r.v[e] = p;
            break;
        }
        case MVE_VQDMULL:
            if ((flags & F_SC) != 0u) {
                const uint32_t v = c->r[w & 15u];

                y = es == 1u ? (int16_t)v : (int32_t)v;
            }
            if (es == 2u && x == INT32_MIN && y == INT32_MIN) {
                r.v[e] = INT64_MAX;
                qc |= (mask & (0x11u << (8u * e))) != 0u;
            } else {
                bool q = false;

                r.v[e] = 2 * x * y;
                if (es == 1u) {
                    r.v[e] = sat(r.v[e], 32u, false, &q);
                    qc |= q && ((mask >> (i << es)) & 1u) != 0u;
                }
            }
            break;
        case MVE_VSHLLI: /* VMOVL where the shift is 0 */
            r.v[e] = (int64_t)((uint64_t)y << (((w >> 16) & 31u) - bits));
            break;
        case MVE_VSHLLT:
            r.v[e] = (int64_t)((uint64_t)y << bits);
            break;
        default:
            return false;
        }
    }
    put(c, (w >> 13) & 7u, es + 1u, &r, mask);
    if (qc) {
        c->fpscr |= FPS_QC;
    }
    return true;
}

/* A result half as wide: lane e into lane 2e + top, the others kept. */
static bool narrow_op(armv7m_cpu_t *c, uint32_t w, uint32_t op, uint32_t es,
                      uint32_t mask)
{
    const uint32_t qd = (w >> 13) & 7u;
    const uint32_t bits = 8u << es;
    const uint32_t top = bit(w, 12);
    const uint32_t s = 2u * bits - ((w >> 16) & 31u);
    bool u = bit(w, 28) != 0u;
    bool rnd = false;
    bool to_u = u;
    bool saturate = true;
    bool shift = true;
    bool qc = false;
    lanes_t m;
    lanes_t r;

    switch (op) {
    case MVE_VRSHRN:
        rnd = true;
        saturate = false;
        break;
    case MVE_VSHRN:
        saturate = false;
        break;
    case MVE_VQRSHRN:
        rnd = true;
        break;
    case MVE_VQSHRN:
        break;
    case MVE_VQRSHRUN:
        rnd = true;
        u = false;
        to_u = true;
        break;
    case MVE_VQSHRUN:
        u = false;
        to_u = true;
        break;
    case MVE_VMOVN:
        shift = false;
        saturate = false;
        break;
    case MVE_VQMOVN:
        shift = false;
        break;
    case MVE_VQMOVUN:
        shift = false;
        u = false;
        to_u = true;
        break;
    default:
        return false;
    }
    get(c, (w >> 1) & 7u, es + 1u, u, &m);
    get_u(c, qd, es, &r);
    for (uint32_t e = 0u; e < (8u >> es); e++) {
        const uint32_t i = 2u * e + top;
        int64_t v = m.v[e];
        bool q = false;

        if (shift) {
            v = (v + (rnd ? (int64_t)1 << (s - 1u) : 0)) >> s;
        }
        if (saturate) {
            v = sat(v, bits, to_u, &q);
            qc |= q && ((mask >> (i << es)) & 1u) != 0u;
        }
        r.v[i] = v;
    }
    put(c, qd, es, &r, mask);
    if (qc) {
        c->fpscr |= FPS_QC;
    }
    return true;
}

/* The accumulations into one general register, or a pair of them. */
static bool across_op(armv7m_cpu_t *c, uint32_t w, uint32_t op, uint32_t es,
                      uint32_t mask, uint32_t done)
{
    const uint32_t bits = 8u << es;
    const uint32_t n = 16u >> es;
    const bool u = bit(w, 28) != 0u;
    const bool ex = bit(w, 12) != 0u;
    const bool pair = op == MVE_VADDLV || op == MVE_VMLALDAV || op == MVE_VRMLALDAVH;
    const bool sub = bit(w, 0) != 0u; /* VMLSDAV and its kind */
    const uint32_t lo = ((w >> 13) & 7u) * 2u;
    const uint32_t hi = ((w >> 20) & 7u) * 2u + 1u;
    lanes_t a;
    lanes_t b;
    uint64_t r;

    switch (op) {
    case MVE_VABAV: {
        const uint32_t rda = (w >> 12) & 15u;

        get(c, (w >> 17) & 7u, es, u, &a);
        get(c, (w >> 1) & 7u, es, u, &b);
        r = c->r[rda];
        for (uint32_t i = 0u; i < n; i++) {
            if (((mask >> (i << es)) & 1u) != 0u) {
                const int64_t t = a.v[i] - b.v[i];

                r += (uint64_t)(t < 0 ? -t : t);
            }
        }
        c->r[rda] = (uint32_t)r;
        return true;
    }
    case MVE_VMAXV:
    case MVE_VMINV:
    case MVE_VMAXAV:
    case MVE_VMINAV: {
        const uint32_t rda = (w >> 12) & 15u;
        const bool mag = op == MVE_VMAXAV || op == MVE_VMINAV;
        const bool max = op == MVE_VMAXV || op == MVE_VMAXAV;
        const uint32_t v = c->r[rda];
        int64_t t = es == 0u ? (int8_t)v : es == 1u ? (int16_t)v : (int32_t)v;

        if (u || mag) {
            t &= (int64_t)((1ull << bits) - 1u);
        }
        get(c, (w >> 1) & 7u, es, u && !mag, &b);
        for (uint32_t i = 0u; i < n; i++) {
            if (((mask >> (i << es)) & 1u) != 0u) {
                const int64_t m = mag && b.v[i] < 0 ? -b.v[i] : b.v[i];

                if (max ? m > t : m < t) {
                    t = m;
                }
            }
        }
        c->r[rda] = (uint32_t)t;
        return true;
    }
    case MVE_VADDV:
    case MVE_VADDLV:
    case MVE_VMLADAV:
    case MVE_VMLALDAV:
    case MVE_VRMLALDAVH:
        break;
    default:
        return false;
    }

    r = 0u;
    if (bit(w, 5) || done != 0u) {
        r = pair ? ((uint64_t)c->r[hi] << 32) | c->r[lo] : c->r[lo];
    }
    get(c, (w >> 1) & 7u, es, u && !sub, &b);
    if (op == MVE_VADDV || op == MVE_VADDLV) {
        for (uint32_t i = 0u; i < n; i++) {
            if (((mask >> (i << es)) & 1u) != 0u) {
                r += (uint64_t)b.v[i];
            }
        }
    } else {
        get(c, (w >> 17) & 7u, es, u && !sub, &a);
        for (uint32_t i = 0u; i < n; i++) {
            uint64_t p;

            if (((mask >> (i << es)) & 1u) == 0u) {
                continue;
            }
            p = (uint64_t)a.v[ex ? i ^ 1u : i] * (uint64_t)b.v[i];
            if (sub && (i & 1u) != 0u) {
                p = 0u - p;
            }
            if (op == MVE_VRMLALDAVH) {
                /* Of 72 bits the registers hold the top 64, so the low
                 * eight are rounded off at every beat. */
                p += 0x80u;
                p = u && !sub ? p >> 8 : (uint64_t)((int64_t)p >> 8);
            }
            r += p;
        }
    }
    c->r[lo] = (uint32_t)r;
    if (pair) {
        c->r[hi] = (uint32_t)(r >> 32);
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* One instruction                                                     */
/* ------------------------------------------------------------------ */

/* P0's new bits, for the beats that are to be done. */
static void set_p0(armv7m_cpu_t *c, uint32_t p, uint32_t todo)
{
    c->vpr = (c->vpr & ~todo) | (p & todo);
}

static uint32_t compare(armv7m_cpu_t *c, uint32_t w, uint32_t op, uint32_t es,
                        uint32_t flags, uint32_t mask)
{
    const uint32_t k = armv81m_vcmp_cond(w);
    const uint32_t lane = (1u << (1u << es)) - 1u;
    /* A scalar pc reads as zero: `vcmp ..., zr`. */
    const uint32_t rm = w & 15u;
    const uint32_t sv = rm == 15u ? 0u : c->r[rm];
    uint32_t p = 0u;
    lanes_t a;
    lanes_t b;

    if (op == MVE_VCMPF) {
        vfp_t f;

        f.mode = fpx_standard(c->fpscr);
        f.live = f.mode;
        get_u(c, (w >> 17) & 7u, es, &a);
        get_u(c, (w >> 1) & 7u, es, &b);
        for (uint32_t i = 0u; i < (16u >> es); i++) {
            const uint64_t y = (flags & F_SC) != 0u
                                   ? sv & (es == 1u ? 0xFFFFu : 0xFFFFFFFFu)
                                   : (uint64_t)b.v[i];
            const uint32_t nzcv = fpx_compare(fp_lane(&f, mask, i << es), es,
                                              (uint64_t)a.v[i], y, true);

            if (flags_cond(k, nzcv)) {
                p |= lane << (i << es);
            }
        }
        c->fpscr |= f.live & FPS_FLAGS;
    } else {
        const bool u = k < 4u;

        get(c, (w >> 17) & 7u, es, u, &a);
        get(c, (w >> 1) & 7u, es, u, &b);
        for (uint32_t i = 0u; i < (16u >> es); i++) {
            int64_t y = b.v[i];

            if ((flags & F_SC) != 0u) {
                y = es == 0u ? (int8_t)sv : es == 1u ? (int16_t)sv : (int32_t)sv;
                if (u) {
                    y &= (int64_t)((1ull << (8u << es)) - 1u);
                }
            }
            if (int_cond(k, a.v[i], y)) {
                p |= lane << (i << es);
            }
        }
    }
    return p & mask;
}

/* The mask a VPT or VPST gives its block; 0 where it is a VCMP. */
static uint32_t block_mask(uint32_t w)
{
    return (bit(w, 22) << 3) | ((w >> 13) & 7u);
}

/* VMOV's lane, h:op1:op2: its byte in the register, and its size. */
static uint32_t lane_at(uint32_t w, uint32_t *size)
{
    const uint32_t beat = (bit(w, 16) << 1) | bit(w, 21);
    const uint32_t op2 = (w >> 5) & 3u;

    if (bit(w, 22)) {
        *size = 1u;
        return 4u * beat + op2;
    }
    if ((op2 & 1u) != 0u) {
        *size = 2u;
        return 4u * beat + (op2 & 2u);
    }
    *size = 4u;
    return 4u * beat;
}

static bool logic(armv7m_cpu_t *c, uint32_t w, uint32_t op, uint32_t es,
                  uint32_t mask)
{
    const uint32_t qd = (w >> 13) & 7u;
    const uint32_t *const n = &c->s[((w >> 17) & 7u) * 4u];
    const uint32_t *const m = &c->s[((w >> 1) & 7u) * 4u];
    const uint32_t *const d = &c->s[qd * 4u];
    const uint64_t imm =
        armv81m_expand_imm(bit(w, 5), (w >> 8) & 15u,
                   (bit(w, 28) << 7) | (((w >> 16) & 7u) << 4) | (w & 15u));
    uint32_t r[4];

    for (uint32_t i = 0u; i < 4u; i++) {
        const uint32_t k = (uint32_t)(imm >> (32u * (i & 1u)));

        switch (op) {
        case MVE_VAND:
            r[i] = n[i] & m[i];
            break;
        case MVE_VBIC:
            r[i] = n[i] & ~m[i];
            break;
        case MVE_VORR:
            r[i] = n[i] | m[i];
            break;
        case MVE_VORN:
            r[i] = n[i] | ~m[i];
            break;
        case MVE_VEOR:
            r[i] = n[i] ^ m[i];
            break;
        case MVE_VMVN:
            r[i] = ~m[i];
            break;
        case MVE_VORRI:
            r[i] = d[i] | k;
            break;
        case MVE_VBICI:
            r[i] = d[i] & ~k;
            break;
        case MVE_VMOVI:
            r[i] = k;
            break;
        case MVE_VMVNI:
            r[i] = ~k;
            break;
        case MVE_VREV64: {
            const uint32_t v = m[i ^ 1u];

            r[i] = es == 0u ? __builtin_bswap32(v) : es == 1u ? (v >> 16) | (v << 16) : v;
            break;
        }
        case MVE_VREV32:
            r[i] = es == 0u ? __builtin_bswap32(m[i]) : (m[i] >> 16) | (m[i] << 16);
            break;
        case MVE_VREV16:
            r[i] = ((m[i] >> 8) & 0x00FF00FFu) | ((m[i] & 0x00FF00FFu) << 8);
            break;
        case MVE_VPSEL: {
            const uint32_t p = c->vpr >> (4u * i);
            uint32_t k4 = 0u;

            for (uint32_t b = 0u; b < 4u; b++) {
                k4 |= ((p >> b) & 1u) != 0u ? 0xFFu << (8u * b) : 0u;
            }
            r[i] = (n[i] & k4) | (m[i] & ~k4);
            break;
        }
        default:
            return false;
        }
    }
    put_bytes(c, qd, (const uint8_t *)r, mask);
    return true;
}

/* VADC, VSBC and VSHLC: a carry from beat to beat. */
static void carry_op(armv7m_cpu_t *c, uint32_t w, uint32_t op, uint32_t mask,
                     uint32_t done)
{
    const uint32_t qd = (w >> 13) & 7u;
    uint32_t r[4];

    if (op == MVE_VSHLC) {
        const uint32_t rdm = w & 15u;
        const uint32_t s = (w >> 16) & 31u;

        for (uint32_t i = 0u; i < 4u; i++) {
            const uint32_t v = c->s[qd * 4u + i];
            const uint32_t in = c->r[rdm];

            r[i] = s == 0u ? in : (v << s) | (in & ((1u << s) - 1u));
            if (((mask >> (4u * i)) & 1u) != 0u) {
                c->r[rdm] = s == 0u ? v : v >> (32u - s);
            }
        }
    } else {
        const uint32_t *const n = &c->s[((w >> 17) & 7u) * 4u];
        const uint32_t *const m = &c->s[((w >> 1) & 7u) * 4u];
        const uint32_t inv = op == MVE_VSBC ? 0xFFFFFFFFu : 0u;

        if (bit(w, 12) && (done & 1u) == 0u) {
            c->fpscr &= ~FPS_NZCV;
            c->fpscr |= op == MVE_VSBC ? FPS_C : 0u;
        }
        for (uint32_t i = 0u; i < 4u; i++) {
            const uint64_t t = (uint64_t)n[i] + (m[i] ^ inv) +
                               ((c->fpscr & FPS_C) != 0u ? 1u : 0u);

            r[i] = (uint32_t)t;
            if (((mask >> (4u * i)) & 1u) != 0u) {
                c->fpscr = (c->fpscr & ~FPS_NZCV) | ((t >> 32) != 0u ? FPS_C : 0u);
            }
        }
    }
    put_bytes(c, qd, (const uint8_t *)r, mask);
}

/*
 * VIDUP, VDDUP and the two that wrap: a ramp of numbers.
 *
 * The manual leaves an offset that is no multiple of the step, or past the end,
 * unpredictable, and the M55 then answers by how it makes the ramp: half of it at
 * once, from the offset that half begins at. `left` is how many steps there are
 * to the end, in sixteens; the size comes off at that one, and again each time
 * there is a whole size more, which is given up where the offset was past the end
 * and the end is near. What an offset in the buffer gives is the manual's.
 */
typedef struct {
    uint32_t size;
    uint32_t shift; /* of the step */
    bool down;
    bool wrap;
} ramp_t;

/* The next `n` from `*v` into `r`, and where the half behind them begins. */
static void ramp_half(const ramp_t *t, uint32_t n, uint32_t *v, uint32_t *r)
{
    const uint32_t from = *v;
    const uint32_t steps = t->size >> t->shift;
    const int64_t at = (from >> 31) != 0u && (t->size >> 31) == 0u && !t->down
                           ? (int64_t)(int32_t)from
                           : (int64_t)from;
    /* to the end, and for VDWDUP to below 0 */
    const int64_t far = t->down ? (at >> t->shift) + 1
                                : (int64_t)steps - (at >> t->shift);
    const uint32_t left = !t->wrap || far > 15 ? 0u : (uint32_t)far & 15u;
    const bool again = steps != 0u && (left <= steps || left > n / 2u);
    uint32_t next = left != 0u ? left : n + 1u;
    uint32_t off = 0u;
    uint32_t wraps = 0u;

    for (uint32_t k = 0u; k <= n; k++) {
        if (k == next && !(k == n && !t->down &&
                           (int64_t)t->size - at > (int64_t)(n << t->shift))) {
            off += wraps == 0u ? t->size : steps << t->shift;
            wraps++;
            next = again ? next + steps : n + 1u;
        }

        const uint32_t by = (k << t->shift) - off;
        const uint32_t x = t->down ? from - by : from + by;

        if (k < n) {
            r[k] = x;
        } else {
            *v = wraps > 1u ? x & 0xFFu : x;
        }
    }
}

static void ramp(armv7m_cpu_t *c, uint32_t w, bool down, uint32_t es,
                 uint32_t mask, uint32_t todo)
{
    const uint32_t rn = ((w >> 17) & 7u) * 2u;
    const uint32_t rm3 = (w >> 1) & 7u;
    const ramp_t t = {.size = c->r[rm3 * 2u + 1u],
                      .shift = (bit(w, 7) << 1) | bit(w, 0),
                      .down = down,
                      .wrap = rm3 != 7u};
    const uint32_t half = 8u >> es;
    uint32_t v = c->r[rn];
    lanes_t r;

    memset(&r, 0, sizeof r);
    for (uint32_t i = 0u; i < 2u * half;) {
        if (((todo >> (i << es)) & 1u) == 0u) {
            i++; /* of a beat done before: rn has moved past it */
            continue;
        }

        const uint32_t n = half - i % half;
        uint32_t x[8];

        ramp_half(&t, n, &v, x);
        for (uint32_t k = 0u; k < n; k++) {
            r.v[i++] = x[k];
        }
    }
    put(c, (w >> 13) & 7u, es, &r, mask);
    c->r[rn] = v;
}

armv7m_exc_t armv81m_mve_exec(armv7m_cpu_t *c, uint32_t w, mve_insn_t d)
{
    const mve_row_t *const row = d.row;
    const uint32_t op = row->op;
    const uint32_t es = d.lane;
    const uint32_t fl = row->flags;
    const uint32_t eci = (c->xpsr & (ARMV7M_IT_LO_MASK | (3u << 10))) == 0u
                             ? (c->xpsr >> ECI_SHIFT) & 15u
                             : 0u; /* in an IT block those bits are its own */
    const uint32_t done = k_beats_done[eci];
    const uint32_t todo = 0xFFFFu & ~beats_to_bytes(done);
    const uint32_t mask = element_mask(c) & todo;
    uint32_t block = 0u;
    bool advances = true;

    switch (op) {
    case MVE_VLDRX:
    case MVE_VSTRX:
    case MVE_VLDRC:
    case MVE_VSTRC:
    case MVE_VLDRG:
    case MVE_VSTRG:
    case MVE_VLDRD:
    case MVE_VSTRD:
    case MVE_VLDRVW:
    case MVE_VLDRVD:
    case MVE_VSTRVW:
    case MVE_VSTRVD: {
        const X x = mem_op(c, w, op, fl, es, mask, done);

        if (x != OK) {
            return x;
        }
        break;
    }
    case MVE_VLD2:
    case MVE_VLD4:
    case MVE_VST2:
    case MVE_VST4: {
        const X x = interleaved(c, w, op, es, done);

        if (x != OK) {
            return x;
        }
        advances = false;
        break;
    }
    case MVE_VPST:
        block = block_mask(w);
        break;
    case MVE_VCMP:
    case MVE_VCMPF:
        /* A VPT in a VPT block, which should not be, is not predicated
         * by it on a Cortex-M55. */
        block = block_mask(w);
        set_p0(c,
               compare(c, w, op, es, fl,
                       block != 0u ? tail_mask(c) & todo : mask),
               todo);
        break;
    case MVE_VPNOT:
        set_p0(c, ~c->vpr & mask, todo);
        break;
    case MVE_VCTP: {
        const uint32_t k = c->r[(w >> 16) & 15u];
        const uint32_t all = 16u >> es;

        set_p0(c, (k <= all ? (1u << (k << es)) - 1u : 0xFFFFu) & mask, todo);
        break;
    }
    case MVE_VCVTSH:
    case MVE_VCVTHS:
        fp_half(c, w, op == MVE_VCVTSH, mask);
        break;
    case MVE_VMAXNMV:
    case MVE_VMINNMV:
    case MVE_VMAXNMAV:
    case MVE_VMINNMAV:
        fp_across(c, w, op, es, mask);
        break;
    case MVE_VADC:
    case MVE_VSBC:
    case MVE_VSHLC:
        carry_op(c, w, op, mask, done);
        break;
    case MVE_VIDUP:
    case MVE_VDDUP:
        ramp(c, w, op == MVE_VDDUP, es, mask, todo);
        break;
    case MVE_VDUP: {
        const uint32_t v = c->r[(w >> 12) & 15u];
        uint32_t r[4];

        r[0] = bit(w, 22) ? (v & 0xFFu) * 0x01010101u
               : bit(w, 5) ? (v & 0xFFFFu) * 0x00010001u
                           : v;
        r[1] = r[2] = r[3] = r[0];
        put_bytes(c, (w >> 17) & 7u, (const uint8_t *)r, mask);
        break;
    }
    case MVE_VMOVGQ: {
        uint32_t size;
        const uint32_t at = lane_at(w, &size);

        memcpy((uint8_t *)&c->s[((w >> 17) & 7u) * 4u] + at,
               &c->r[(w >> 12) & 15u], size);
        advances = false;
        break;
    }
    case MVE_VMOVQG: {
        uint32_t size;
        const uint32_t at = lane_at(w, &size);
        uint32_t v = 0u;

        memcpy(&v, (const uint8_t *)&c->s[((w >> 17) & 7u) * 4u] + at, size);
        c->r[(w >> 12) & 15u] = extend(v, size, bit(w, 23) != 0u);
        advances = false;
        break;
    }
    case MVE_VMOVRR: {
        const uint32_t *const q = &c->s[((w >> 13) & 7u) * 4u + bit(w, 4)];

        c->r[w & 15u] = q[0];
        c->r[(w >> 16) & 15u] = q[2];
        advances = false;
        break;
    }
    case MVE_VMOVQQ: {
        uint32_t *const q = &c->s[((w >> 13) & 7u) * 4u + bit(w, 4)];

        q[0] = c->r[w & 15u];
        q[2] = c->r[(w >> 16) & 15u];
        advances = false;
        break;
    }
    default:
        if (!int_op(c, w, op, es, fl, mask) && !logic(c, w, op, es, mask) &&
            !fp_op(c, w, op, es, fl, mask) &&
            !long_op(c, w, op, es, fl, mask) &&
            !narrow_op(c, w, op, es, mask) &&
            !across_op(c, w, op, es, mask, done)) {
            return ARMV7M_X_UNDEF; /* no row of the table comes here */
        }
        break;
    }
    if (block != 0u) {
        c->vpr = (c->vpr & ~VPR_MASK) | (block << 16) | (block << 20);
    } else if (advances) {
        /* The moves to and from a general register and the interleaved
         * loads and stores do not belong in a VPT block: a Cortex-M55
         * runs them there unpredicated, and the block stays where it is. */
        vpt_advance(c, 15u & ~done);
    }
    if (eci != 0u) {
        /* The one after has its first beat done where this one ended with
         * it overlapped. */
        c->xpsr = (c->xpsr & ~ECI_MASK) |
                  (eci == ECI_A0A1A2B0 ? ECI_A0 << ECI_SHIFT : 0u);
    }
    return OK;
}

/*
 * One that only computes, with what predicates it handed over in place of VPR's and
 * a loop's: `p` the bytes that it may write, and P0 for VPSEL, `x` its general
 * register. What is left of P0 is the answer, or the register that it wrote.
 */
uint32_t armv81m_mve_native(emu_cpu_t *cpu, uint32_t w, uint32_t p, uint32_t x)
{
    armv7m_cpu_t *const c = (armv7m_cpu_t *)cpu;
    const mve_insn_t d = armv81m_mve_decode(w);
    const uint32_t vpr = c->vpr;
    const uint32_t lt = c->fpscr & FPS_LTPSIZE_MASK;
    const bool into = d.row != NULL && (d.row->flags & F_RA) != 0u;
    const bool dup = d.row != NULL && d.row->op == MVE_VDUP;
    const uint32_t rm = into ? 0u : dup ? (w >> 12) & 15u : w & 15u;
    const uint32_t was = c->r[rm];
    uint32_t out;

    if (d.row == NULL) {
        return 0u;
    }
    c->vpr = (p & VPR_P0) | (d.row->op == MVE_VPSEL ? 0u : 0x00880000u);
    c->fpscr = (c->fpscr & ~FPS_LTPSIZE_MASK) | (4u << FPS_LTPSIZE_SHIFT);
    if (dup || (d.row->flags & (F_SC | F_RA)) != 0u) {
        c->r[rm] = x;
    }
    (void)armv81m_mve_exec(c, w, d);
    out = into ? c->r[0] : c->vpr & VPR_P0;
    c->vpr = vpr;
    c->fpscr = (c->fpscr & ~FPS_LTPSIZE_MASK) | lt;
    c->r[rm] = was;
    return out;
}
