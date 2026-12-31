/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv_vec.c - the vector unit: VLEN 128 (Zvl128b), and ELEN 32 (Zve32x,
 * Zve32f) or 64 (Zve64x, Zve64f, Zve64d and V).
 *
 * Off by default (RV_EXT_ZVE32X), and named in the ISA string when on:
 * docs/frontend/rv32-vector.md. Both backends reach this file: the
 * interpreter for every vector instruction, and the JIT through its
 * helper for what it does not lower.
 *
 * The arithmetic is in rv_vec_el.inc, included here once for elements of
 * 32 bits and less and, where ELEN is 64, once more for those of 64: a
 * 32-bit host does the first in one register, and pays for the second
 * only where a guest asks for it.
 *
 * The semantics are RVV 1.0's as Spike implements them, which is what
 * the probes compare against (tests/arch-test/probes/vec-*.S): vset's
 * three AVL rules, vill with vl 0 for a vtype this unit cannot hold,
 * elements from vstart to vl, and tail and masked-off elements left
 * undisturbed -- which the agnostic policies permit too. A fault at an
 * element leaves vstart at it, and the instruction restarts there.
 */

#include "rv32/rv_vec.h"

#include "rv32/rv_csr.h"

#include "emu/emu_bus.h"

#include <string.h>

#if RV_EXT_ZVE32X

#define VILL 0x80000000u

static rv_exc_t illegal(uint32_t insn, uint32_t *tval)
{
    *tval = insn;
    return RV_EXC_ILLEGAL_INSN;
}

static void vs_dirty(rv_hart_t *h)
{
    h->mstatus |= MSTATUS_VS_MASK;
}

static void xset(rv_hart_t *h, uint32_t rd, uint32_t v)
{
    if (rd != 0u) {
        h->x[rd] = v;
    }
}

/* ------------------------------------------------------------------ */
/* vtype                                                               */
/* ------------------------------------------------------------------ */

static uint32_t sew_of(uint32_t vt)
{
    return 8u << ((vt >> 3) & 7u);
}

/* log2 of LMUL: -3..3, or 4 for the reserved encoding. */
static int32_t lmul_log2(uint32_t vt)
{
    const int32_t m = (int32_t)(vt & 7u);

    return (m >= 4) ? m - 8 : m;
}

/*
 * VLMAX, or 0 for a vtype this unit cannot hold: reserved bits, SEW
 * beyond ELEN, LMUL 1/16 (the reserved encoding), or a fractional LMUL
 * too small for SEW -- LMUL must be at least SEW / ELEN, so with ELEN 32
 * mf2 holds SEW 16, mf4 SEW 8, and mf8 nothing, and with ELEN 64 mf2 holds
 * SEW 32 and mf8 SEW 8, and 1/16 not even that. Spike's rule.
 */
static uint32_t vlmax_of(uint32_t vt)
{
    const uint32_t vsew = (vt >> 3) & 7u;
    const int32_t lg = lmul_log2(vt);

    if ((vt >> 8) != 0u || (8u << vsew) > RV_ELEN) {
        return 0u;
    }
    const uint32_t sew = 8u << vsew;

    if (lg >= 0) {
        return (RV_VLEN / sew) << lg;
    }
    if (sew > (RV_ELEN >> (uint32_t)(-lg))) {
        return 0u;
    }
    return (RV_VLEN / sew) >> (uint32_t)(-lg);
}

uint32_t rv_vec_vlmax(uint32_t vtype)
{
    return vlmax_of(vtype);
}

static rv_exc_t vsetvl(rv_hart_t *h, uint32_t insn, uint32_t *tval)
{
    const uint32_t rd = (insn >> 7) & 31u;
    const uint32_t rs1 = (insn >> 15) & 31u;
    const uint32_t rs2 = (insn >> 20) & 31u;
    uint32_t vt;
    bool imm = false;

    if ((insn >> 31) == 0u) { /* vsetvli */
        vt = (insn >> 20) & 0x7FFu;
    } else if ((insn >> 30) == 3u) { /* vsetivli: the AVL in rs1's field */
        vt = (insn >> 20) & 0x3FFu;
        imm = true;
    } else if ((insn >> 25) == 0x40u) { /* vsetvl */
        vt = h->x[rs2];
    } else {
        return illegal(insn, tval);
    }

    uint32_t vlmax = vlmax_of(vt);

    /*
     * rs1 and rd both x0 keep vl, and a new SEW/LMUL ratio would change
     * VLMAX under it: the specification reserves that and lets vill be
     * set, which Spike does -- and so this, as the probes compare.
     */
    if (!imm && rs1 == 0u && rd == 0u && vt != h->vtype &&
        vlmax != vlmax_of(h->vtype)) {
        vlmax = 0u;
    }
    if (vlmax == 0u) {
        h->vtype = VILL;
        h->vl = 0u;
    } else {
        uint32_t avl;

        h->vtype = vt;
        if (imm) {
            avl = rs1;
        } else if (rs1 != 0u) {
            avl = h->x[rs1];
        } else if (rd != 0u) {
            avl = UINT32_MAX;
        } else {
            avl = h->vl; /* keep vl: VLMAX is the same, or vill above */
        }
        h->vl = (avl < vlmax) ? avl : vlmax;
    }
    h->vstart = 0u;
    xset(h, rd, h->vl);
    vs_dirty(h);
    return RV_EXC_NONE;
}

/* ------------------------------------------------------------------ */
/* Elements                                                            */
/* ------------------------------------------------------------------ */

/*
 * Element i of the group at register vr, eb (1, 2, 4 or 8) bytes wide,
 * little-endian -- which is the host's order on every host this runs on
 * (emu_bus.h), so an element is one load. A byte loop was most of what
 * a vector instruction cost.
 *
 * **Through the register file as one array of bytes**, never v[vr][k]
 * with k past 15: a group's elements run on into the next registers,
 * and an index past a row is undefined, which -O3 used -- the unit test's
 * reference helper, written that way, computed the wrong group in the
 * Release build and the right one at -O2. Any object may be read as
 * bytes, so (uint8_t *)h->v reaches all 512.
 */
static uint8_t *vfile(rv_hart_t *h)
{
    return (uint8_t *)h->v;
}

static uint8_t *el_ptr(rv_hart_t *h, uint32_t vr, uint32_t i, uint32_t eb)
{
    return vfile(h) + vr * RV_VLENB + i * eb;
}

/* Mask bit i of register vr. */
static bool m_get(const rv_hart_t *h, uint32_t vr, uint32_t i)
{
    return ((h->v[vr][i >> 3] >> (i & 7u)) & 1u) != 0u;
}

static void m_set(rv_hart_t *h, uint32_t vr, uint32_t i, bool b)
{
    const uint8_t bit = (uint8_t)(1u << (i & 7u));

    if (b) {
        h->v[vr][i >> 3] |= bit;
    } else {
        h->v[vr][i >> 3] &= (uint8_t)~bit;
    }
}

/* Registers in a group of LMUL 2^lg: a fractional one is one register. */
static uint32_t group_of(int32_t lg)
{
    return (lg > 0) ? (1u << (uint32_t)lg) : 1u;
}

/* Whether the groups of an registers at a and bn at b share one. */
static bool overlaps(uint32_t a, uint32_t an, uint32_t b, uint32_t bn)
{
    return a < b + bn && b < a + an;
}

/*
 * Whether a mask written at vd overlaps a source group in a way the
 * specification reserves: anywhere but at its first register. vs1's only
 * where the form has one. Spike's VI_CHECK_MSS.
 */
static bool overlaps_mask(uint32_t vd, uint32_t vs2, bool vv, uint32_t vs1,
                          uint32_t grp)
{
    return (vd != vs2 && overlaps(vd, 1u, vs2, grp)) ||
           (vv && vd != vs1 && overlaps(vd, 1u, vs1, grp));
}

/*
 * Whether a destination of a wider EEW overlaps a narrower source in a
 * way the specification reserves: anything but the source being the
 * highest-numbered part of the destination's group -- and, for a source
 * of fractional EMUL, anything at all. Spike's is_overlapped_widen.
 */
static bool overlaps_widen(uint32_t d, uint32_t dn, uint32_t s, uint32_t sn,
                           bool frac)
{
    if (!frac && d < s && overlaps(d, dn, s, sn) &&
        !overlaps(d, dn, s + sn, sn)) {
        return false;
    }
    return overlaps(d, dn, s, sn);
}

/*
 * The rounding increment for v shifted right by d (< 64) bits under
 * vxrm: the specification's r in roundoff_unsigned and roundoff_signed,
 * read from v's two's-complement bits either way.
 */
static uint64_t rnd(uint64_t v, uint32_t d, uint32_t vxrm)
{
    if (d == 0u) {
        return 0u;
    }
    const uint64_t half = (v >> (d - 1u)) & 1u;
    const bool low = (v & ((UINT64_C(1) << (d - 1u)) - 1u)) != 0u;
    const uint64_t lsb = (v >> d) & 1u;

    switch (vxrm & 3u) {
    case 0u: /* rnu: to nearest, ties up */
        return half;
    case 1u: /* rne: to nearest, ties to even */
        return half & ((low ? 1u : 0u) | lsb);
    case 2u: /* rdn: truncate */
        return 0u;
    default: /* rod: jam what was lost into the lsb */
        return (lsb ^ 1u) & ((half != 0u || low) ? 1u : 0u);
    }
}

/* An OP-V instruction's fields, and the vtype it runs under. */
typedef struct {
    uint32_t f6;
    uint32_t vs2;
    uint32_t r1;   /* vs1, rs1 or the immediate */
    uint32_t vd;
    uint32_t form; /* 1 .vv, 2 .vx, 4 .vi */
    bool vm;       /* unmasked */
    uint32_t sew;
    uint32_t eb;   /* bytes an element */
    int32_t lg;    /* log2 LMUL */
    uint32_t grp;  /* registers a group */
    uint32_t vl;
    uint32_t vlmax;
} vop_t;

static vop_t vop_of(const rv_hart_t *h, uint32_t insn, uint32_t f3)
{
    vop_t o;

    o.f6 = insn >> 26;
    o.vm = ((insn >> 25) & 1u) != 0u;
    o.vs2 = (insn >> 20) & 31u;
    o.r1 = (insn >> 15) & 31u;
    o.vd = (insn >> 7) & 31u;
    o.form = (f3 == 0u || f3 == 2u) ? 1u : (f3 == 4u || f3 == 6u) ? 2u : 4u;
    o.sew = sew_of(h->vtype);
    o.eb = o.sew / 8u;
    o.lg = lmul_log2(h->vtype);
    o.grp = group_of(o.lg);
    o.vl = h->vl;
    o.vlmax = vlmax_of(h->vtype);
    return o;
}

/* Whether element i takes part: unmasked, or its v0 bit set. */
static bool active(const rv_hart_t *h, const vop_t *o, uint32_t i)
{
    return o->vm || m_get(h, 0u, i);
}

/*
 * Whether vs2's group of twice LMUL and vd's of LMUL are ones a narrowing
 * operation may have: aligned, no v0 under a mask, and vd clear of vs2's
 * group or at its first register.
 */
static bool narrows(const vop_t *o)
{
    const uint32_t wg = group_of(o->lg + 1);

    return o->lg <= 2 && o->vs2 % wg == 0u && o->vd % o->grp == 0u &&
           (o->vm || o->vd != 0u) &&
           (o->vd == o->vs2 || !overlaps(o->vd, o->grp, o->vs2, wg));
}

/*
 * And a widening one: vd's group of twice LMUL, vs2's too if it is wide
 * already (the .w forms), and vs1's where the form has one. A narrow
 * source may only be the highest-numbered part of vd's group.
 */
static bool widens(const vop_t *o, bool wide2, bool vv)
{
    const uint32_t wg = group_of(o->lg + 1);
    const bool frac = o->lg < 0;

    return o->lg <= 2 && o->vd % wg == 0u && (o->vm || o->vd != 0u) &&
           o->vs2 % (wide2 ? wg : o->grp) == 0u &&
           (wide2 || !overlaps_widen(o->vd, wg, o->vs2, o->grp, frac)) &&
           (!vv || (o->r1 % o->grp == 0u &&
                    !overlaps_widen(o->vd, wg, o->r1, o->grp, frac)));
}

/* Which of .vv (1), .vx (2) and .vi (4) each funct6 has; 0: not here. */
static uint8_t opi_forms(uint32_t f6)
{
    switch (f6) {
    case 0x00u: /* vadd */
    case 0x09u: /* vand */
    case 0x0Au: /* vor */
    case 0x0Bu: /* vxor */
    case 0x17u: /* vmerge, vmv.v */
    case 0x18u: /* vmseq */
    case 0x19u: /* vmsne */
    case 0x1Cu: /* vmsleu */
    case 0x1Du: /* vmsle */
    case 0x25u: /* vsll */
    case 0x28u: /* vsrl */
    case 0x29u: /* vsra */
        return 7u;
    case 0x02u: /* vsub */
    case 0x04u: /* vminu */
    case 0x05u: /* vmin */
    case 0x06u: /* vmaxu */
    case 0x07u: /* vmax */
    case 0x1Au: /* vmsltu */
    case 0x1Bu: /* vmslt */
        return 3u;
    case 0x03u: /* vrsub */
    case 0x1Eu: /* vmsgtu */
    case 0x1Fu: /* vmsgt */
        return 6u;
    default:
        return 0u;
    }
}

/*
 * vmv1r.v, vmv2r.v, vmv4r.v, vmv8r.v: whole registers, whatever vl --
 * the count is the immediate plus one, a power of two, and both groups
 * aligned to it.
 */
static rv_exc_t vmvnr(rv_hart_t *h, const vop_t *o, uint32_t insn,
                      uint32_t *tval)
{
    const uint32_t n = o->r1 + 1u;

    if (!o->vm || (n & (n - 1u)) != 0u || n > 8u || o->vd % n != 0u ||
        o->vs2 % n != 0u) {
        return illegal(insn, tval);
    }
    if (o->vd != o->vs2) {
        memcpy(vfile(h) + o->vd * RV_VLENB, vfile(h) + o->vs2 * RV_VLENB,
               n * RV_VLENB);
    }
    return RV_EXC_NONE;
}

#if RV_EXT_ZVE64X
/*
 * a * b in 128 bits, the low half returned: each signed or not. By four
 * products of 32 bits, no 32-bit host having a type for it.
 */
static uint64_t mul128(uint64_t a, uint64_t b, bool sa, bool sb, uint64_t *hi)
{
    const uint64_t al = (uint32_t)a;
    const uint64_t ah = a >> 32;
    const uint64_t bl = (uint32_t)b;
    const uint64_t bh = b >> 32;
    const uint64_t ll = al * bl;
    const uint64_t lh = al * bh;
    const uint64_t hl = ah * bl;
    const uint64_t mid = (ll >> 32) + (uint32_t)lh + (uint32_t)hl;
    uint64_t h = ah * bh + (lh >> 32) + (hl >> 32) + (mid >> 32);

    /* a negative one is 2^64 less than it was taken for */
    if (sa && (a >> 63) != 0u) {
        h -= b;
    }
    if (sb && (b >> 63) != 0u) {
        h -= a;
    }
    *hi = h;
    return a * b;
}
#endif

/* ------------------------------------------------------------------ */
/* OP-V's arithmetic, for elements of up to 32 bits and of up to 64     */
/* ------------------------------------------------------------------ */

#define VE_BITS 32
#include "rv_vec_el.inc"
#undef VE_BITS

#if RV_EXT_ZVE64X
#define VE_BITS 64
#include "rv_vec_el.inc"
#undef VE_BITS
#endif

/* ------------------------------------------------------------------ */
/* Loads and stores                                                    */
/* ------------------------------------------------------------------ */

/*
 * The host address of guest byte lo, where every byte an access can
 * touch -- [lo, hi), one at least -- is ordinary RAM that nothing can
 * refuse: no PMP and no translation (data_guard), no trigger, the region's
 * permission for the direction. NULL otherwise, and the elements go one at a
 * time through rv_hart_load and rv_hart_store, which say what refused and
 * where. Inside one RAM region with nothing armed, an element access is
 * the bytes and nothing else, which is what the per-element path cost
 * most of a vector loop to establish again for every element.
 *
 * A store breaks an LR reservation on any word of the range, as
 * rv_hart_store breaks one on the word it writes -- at most more often,
 * which only makes an SC fail that could have succeeded, as SC may.
 */
static uint8_t *vmem_direct(rv_hart_t *h, uint64_t lo, uint64_t hi, bool load)
{
    if (h->data_guard || h->bus == NULL || hi > UINT64_C(0x100000000)) {
        return NULL;
    }
#if RV_EXT_SDTRIG
    if (h->trig_active) {
        return NULL;
    }
#endif
    emu_region_t *const r = emu_bus_find(h->bus, (uint32_t)lo);

    if (r == NULL || r->kind != (uint8_t)EMU_MEM_RAM || r->host == NULL ||
        (r->perm & (load ? EMU_PERM_R : EMU_PERM_W)) == 0u ||
        hi - r->base > r->size) {
        return NULL;
    }
#if RV_EXT_A
#if RV_HART_COUNT > 1u
    if (!load && h->resv_guard != 0u) {
        rv_resv_break(h, (uint32_t)lo, (uint32_t)(hi - lo), true);
    }
#else
    if (!load && h->resv_valid && (uint64_t)h->resv_addr + 4u > lo &&
        h->resv_addr < hi) {
        h->resv_valid = false;
    }
#endif
#endif
    return (uint8_t *)r->host + ((uint32_t)lo - r->base);
}

/* An element of eb bytes, 1, 2, 4 or 8, at any address: a load and a store,
 * where memcpy of a size it is told at run time is a call. */
static inline void el_copy(uint8_t *d, const uint8_t *s, uint32_t eb)
{
    if (eb == 1u) {
        *d = *s;
    } else if (eb == 2u) {
        memcpy(d, s, 2u);
#if RV_ELEN == 64
    } else if (eb == 8u) {
        memcpy(d, s, 8u);
#endif
    } else {
        memcpy(d, s, 4u);
    }
}

/*
 * One field's elements between its group at `reg` and memory from `mem`,
 * `stride` bytes apart, each active one below `n`. By width, so that an
 * element is a load and a store: asked for each of them which width it
 * was, a three-field load of bytes (`gray`, vloops.c) spent 37% of its
 * time here on the F746.
 */
#define FIELD(T)                                                               \
    do {                                                                       \
        typedef T __attribute__((may_alias, aligned(1))) mem_t;                \
        typedef T __attribute__((may_alias)) reg_t;                            \
        reg_t *const r = (reg_t *)(void *)reg;                                 \
                                                                               \
        if (load && m == NULL) {                                               \
            for (; i < n; i++, mem += stride) {                                \
                r[i] = *(const mem_t *)(void *)mem;                            \
            }                                                                  \
        } else {                                                               \
            for (; i < n; i++, mem += stride) {                                \
                if (m != NULL && ((m[i >> 3] >> (i & 7u)) & 1u) == 0u) {       \
                    continue;                                                  \
                }                                                              \
                if (load) {                                                    \
                    r[i] = *(const mem_t *)(void *)mem;                        \
                } else {                                                       \
                    *(mem_t *)(void *)mem = r[i];                              \
                }                                                              \
            }                                                                  \
        }                                                                      \
    } while (0)

static void vmem_field(uint8_t *reg, uint8_t *mem, int32_t stride, uint32_t i,
                       uint32_t n, uint32_t eb, const uint8_t *m, bool load)
{
    if (eb == 1u) {
        FIELD(uint8_t);
    } else if (eb == 2u) {
        FIELD(uint16_t);
#if RV_ELEN == 64
    } else if (eb == 8u) {
        FIELD(uint64_t);
#endif
    } else {
        FIELD(uint32_t);
    }
}

/*
 * The commonest indexed access, one field and no mask, by both widths:
 * elements from i while each is within `lim` of the RAM at `host`, whose
 * offset an index and `delta` make. The first not done.
 */
#define INDEXED(IT, DT)                                                        \
    do {                                                                       \
        typedef DT __attribute__((may_alias, aligned(1))) mem_t;               \
        typedef DT __attribute__((may_alias)) reg_t;                           \
        const IT *const x = (const IT *)(const void *)index;                   \
        reg_t *const r = (reg_t *)(void *)reg;                                 \
                                                                               \
        for (; i < n; i++) {                                                   \
            const uint32_t off = (uint32_t)x[i] + delta;                       \
                                                                               \
            if (off > lim || (!RV_MISALIGNED_OK && off % sizeof(DT) != 0u)) {  \
                break;                                                         \
            }                                                                  \
            if (load) {                                                        \
                r[i] = *(const mem_t *)(void *)(host + off);                   \
            } else {                                                           \
                *(mem_t *)(void *)(host + off) = r[i];                         \
            }                                                                  \
        }                                                                      \
    } while (0)

#if RV_ELEN == 64
#define INDEXED_64(IT) INDEXED(IT, uint64_t)
#else
#define INDEXED_64(IT) (void)0
#endif

#define INDEXED_BY(IT)                                                         \
    do {                                                                       \
        if (eb == 1u) {                                                        \
            INDEXED(IT, uint8_t);                                              \
        } else if (eb == 2u) {                                                 \
            INDEXED(IT, uint16_t);                                             \
        } else if (eb == 8u) {                                                 \
            INDEXED_64(IT);                                                    \
        } else {                                                               \
            INDEXED(IT, uint32_t);                                             \
        }                                                                      \
    } while (0)

typedef uint16_t __attribute__((may_alias)) index16_t;
typedef uint32_t __attribute__((may_alias)) index32_t;

static uint32_t vmem_indexed1(uint8_t *reg, const uint8_t *index, uint8_t *host,
                              uint32_t delta, uint32_t lim, uint32_t i, uint32_t n,
                              uint32_t eb, uint32_t ib, bool load)
{
    if (ib == 1u) {
        INDEXED_BY(uint8_t);
    } else if (ib == 2u) {
        INDEXED_BY(index16_t);
    } else {
        INDEXED_BY(index32_t);
    }
    return i;
}

/*
 * An indexed access's elements for as long as they lie in the RAM its
 * first one does: true, all of them done, or false with vstart at the
 * first that does not -- from where one at a time goes on, and says what
 * refused it. In order, which is what the specification asks of vloxei
 * and vsoxei, and lets vluxei and vsuxei have. A store while an LR
 * reservation stands is all one at a time.
 */
static bool vmem_indexed(rv_hart_t *h, uint32_t vd, uint32_t vs2, uint32_t base,
                         uint32_t evl, uint32_t eb, uint32_t ib, uint32_t fields,
                         uint32_t fstep, bool vm, bool load)
{
    const uint32_t span = fields * eb;
    uint32_t i = h->vstart;

    if (i >= evl) {
        return false;
    }
#if RV_EXT_A
    if (!load && h->RV_RESV_GUARD) {
        return false;
    }
#endif
    const uint32_t first = base + el_get_32(h, vs2, i, ib);
    uint8_t *const at = vmem_direct(h, first, (uint64_t)first + 1u, load);

    if (at == NULL) {
        return false;
    }
    const emu_region_t *const r = emu_bus_find(h->bus, first);
    uint8_t *const host = (uint8_t *)r->host;

    if (r->size < span || (r->base & (RV_ELEN / 8u - 1u)) != 0u) {
        return false;
    }
    if (vm && fields == 1u) {
        i = vmem_indexed1(el_ptr(h, vd, 0u, eb), el_ptr(h, vs2, 0u, ib), host,
                          base - r->base, r->size - span, i, evl, eb, ib, load);
        h->vstart = (i < evl) ? i : 0u;
        return i >= evl;
    }
    for (; i < evl; i++) {
        if (!vm && !m_get(h, 0u, i)) {
            continue;
        }
        const uint32_t a = base + el_get_32(h, vs2, i, ib);
        const uint32_t off = a - r->base;

#if RV_MISALIGNED_OK
        if (off > r->size - span) {
#else
        if (off > r->size - span || a % eb != 0u) {
#endif
            h->vstart = i;
            return false;
        }
        for (uint32_t f = 0u; f < fields; f++) {
            uint8_t *const reg = el_ptr(h, vd + f * fstep, i, eb);
            uint8_t *const mem = host + off + f * eb;

            el_copy(load ? reg : mem, load ? mem : reg, eb);
        }
    }
    h->vstart = 0u;
    return true;
}

/* Unit-stride and strided accesses the same: all of it, or nothing. */
static bool vmem_strided(rv_hart_t *h, uint32_t vd, uint32_t base, int64_t stride,
                         uint32_t evl, uint32_t eb, uint32_t fields, uint32_t fstep,
                         bool vm, bool load)
{
    const uint32_t sb = fields * eb; /* bytes a segment */
    const int64_t first = (int64_t)base + (int64_t)h->vstart * stride;
    const int64_t last = (int64_t)base + (int64_t)(evl - 1u) * stride;
    const int64_t lo = (first < last) ? first : last;
    const int64_t hi = ((first < last) ? last : first) + (int64_t)sb;

#if !RV_MISALIGNED_OK
    if ((base % eb) != 0u || (stride % (int64_t)eb) != 0) {
        return false;
    }
#endif
    uint8_t *const mem =
        (lo >= 0) ? vmem_direct(h, (uint64_t)lo, (uint64_t)hi, load) : NULL;

    if (mem == NULL) {
        return false;
    }
    if (vm && fields == 1u && stride == (int64_t)eb) {
        uint8_t *const reg = el_ptr(h, vd, h->vstart, eb);
        const size_t n = (size_t)(evl - h->vstart) * eb;

        if (load) {
            memcpy(reg, mem, n);
        } else {
            memcpy(mem, reg, n);
        }
    } else if (load || fields == 1u || stride >= (int64_t)sb || stride <= -(int64_t)sb) {
        /* a field at a time: no segment meets another */
        for (uint32_t f = 0u; f < fields; f++) {
            vmem_field(el_ptr(h, vd + f * fstep, 0u, eb), mem + (first - lo) + f * eb,
                       (int32_t)stride, h->vstart, evl, eb, vm ? NULL : vfile(h), load);
        }
    } else {
        for (uint32_t i = h->vstart; i < evl; i++) {
            if (!vm && !m_get(h, 0u, i)) {
                continue;
            }
            uint8_t *const seg = mem + ((int64_t)base + (int64_t)i * stride - lo);

            for (uint32_t f = 0u; f < fields; f++) {
                el_copy(seg + f * eb, el_ptr(h, vd + f * fstep, i, eb), eb);
            }
        }
    }
    h->vstart = 0u;
    return true;
}

bool rv_hart_vec_plain(rv_hart_t *h, uint32_t insn, uint32_t shape)
{
    const bool load = (insn & 0x7Fu) == 0x07u;
    const uint32_t eb = shape & 15u;
    const uint32_t ib = (shape >> 4) & 15u;
    const uint32_t fields = (shape >> 8) & 15u;
    const uint32_t fstep = (shape >> 12) & 15u;
    const uint32_t vd = (insn >> 7) & 31u;
    const uint32_t r2 = (insn >> 20) & 31u; /* the indices, or the stride's */
    const uint32_t base = h->x[(insn >> 15) & 31u];
    const uint32_t vl = h->vl;

    if (h->vstart != 0u || vl == 0u) {
        return false;
    }
    if (ib != 0u) {
        if (!vmem_indexed(h, vd, r2, base, vl, eb, ib, fields, fstep, true, load)) {
            return false;
        }
    } else if (!vmem_strided(h, vd, base,
                             ((insn >> 26) & 3u) == 2u ? (int64_t)(int32_t)h->x[r2]
                                                       : (int64_t)(fields * eb),
                             vl, eb, fields, fstep, true, load)) {
        return false;
    }
    vs_dirty(h);
    return true;
}

/*
 * Element i of the group at vr from memory and to it, by the accesses
 * that say what refused one; *at is left the address of it. Eight bytes
 * are one access, as FLD's are.
 */
static rv_exc_t el_load(rv_hart_t *h, uint32_t vr, uint32_t i, uint32_t eb,
                        uint32_t addr, uint32_t *at)
{
    uint32_t v = 0u;
    rv_exc_t e;

#if RV_ELEN == 64
    if (eb == 8u) {
        uint64_t d = 0u;

        e = rv_hart_load64(h, addr, &d, at);
        if (e == RV_EXC_NONE) {
            el_set_64(h, vr, i, 8u, d);
        }
        return e;
    }
#endif
    (void)at;
    e = rv_hart_load(h, addr, eb, false, &v);
    if (e == RV_EXC_NONE) {
        el_set_32(h, vr, i, eb, v);
    }
    return e;
}

static rv_exc_t el_store(rv_hart_t *h, uint32_t vr, uint32_t i, uint32_t eb,
                         uint32_t addr, uint32_t *at)
{
#if RV_ELEN == 64
    if (eb == 8u) {
        return rv_hart_store64(h, addr, el_get_64(h, vr, i, 8u), at);
    }
#endif
    (void)at;
    return rv_hart_store(h, addr, eb, el_get_32(h, vr, i, eb));
}

static rv_exc_t vmem(rv_hart_t *h, uint32_t insn, uint32_t *tval)
{
    const bool load = (insn & 0x7Fu) == 0x07u;
    const uint32_t width = (insn >> 12) & 7u;
    const uint32_t nf = insn >> 29;
    const bool mew = ((insn >> 28) & 1u) != 0u;
    const uint32_t mop = (insn >> 26) & 3u;
    const bool vm = ((insn >> 25) & 1u) != 0u;
    const uint32_t umop = (insn >> 20) & 31u; /* lumop/sumop, or rs2/vs2 */
    const uint32_t rs1 = (insn >> 15) & 31u;
    const uint32_t vd = (insn >> 7) & 31u; /* vs3 for a store */
    const uint32_t eew = (width == 0u) ? 8u : (8u << (width - 4u));
    const uint32_t base = h->x[rs1];

    /* an index is no wider than XLEN: RVV 1.0's rule for RV32 */
    if (mew || eew > RV_ELEN || ((mop & 1u) != 0u && eew > 32u)) {
        return illegal(insn, tval);
    }

    const bool unit = mop == 0u;
    const bool whole = unit && umop == 0x08u;
    const bool mask = unit && umop == 0x0Bu;
    const bool ff = unit && load && umop == 0x10u;
    const bool indexed = (mop & 1u) != 0u;

    if (unit && umop != 0u && !whole && !mask && !ff) {
        return illegal(insn, tval);
    }
    /* nf is a segment's fields less one, and for whole registers their
     * count less one; a mask access has neither. */
    if (nf != 0u && mask) {
        return illegal(insn, tval);
    }

    uint32_t evl; /* elements, or segments */
    uint32_t eb; /* bytes an element */
    uint32_t ib = 0u; /* bytes an index, indexed only */
    uint32_t fields = 1u; /* a segment's */
    uint32_t fstep = 0u; /* registers from one field's group to the next */

    if (whole) {
        const uint32_t nreg = nf + 1u;

        /* Whole registers ignore vtype -- even vill -- and vl. */
        if ((nreg & (nreg - 1u)) != 0u || vd % nreg != 0u || !vm ||
            (!load && width != 0u)) {
            return illegal(insn, tval);
        }
        eb = eew / 8u;
        evl = nreg * RV_VLENB / eb;
    } else {
        if ((h->vtype & VILL) != 0u) {
            return illegal(insn, tval);
        }
        const uint32_t sew = sew_of(h->vtype);
        const int32_t lg = lmul_log2(h->vtype);
        /* log2(EEW / SEW * LMUL), the group this access's data takes: no
         * vtype makes it less than 1/8 */
        int32_t emul = lg;
        uint32_t e = eew;
        uint32_t s = sew;

        while (e > s) {
            emul++;
            e >>= 1;
        }
        while (s > e) {
            emul--;
            s >>= 1;
        }
        if (mask) {
            if (eew != 8u || !vm) {
                return illegal(insn, tval);
            }
            eb = 1u;
            evl = (h->vl + 7u) / 8u;
        } else if (indexed) {
            /* The data at SEW and LMUL, the index vector at EEW. */
            const uint32_t dg = group_of(lg);
            const uint32_t ig = group_of(emul);

            fields = nf + 1u;
            fstep = dg;
            if (emul > 3 || vd % dg != 0u || umop % ig != 0u ||
                fields * dg > 8u || vd + fields * dg > 32u ||
                (load && !vm && vd == 0u)) {
                return illegal(insn, tval);
            }
            /*
             * A load's destination may overlap the indices only as the
             * EEW rules allow, and not at all with more than one field:
             * Spike's VI_CHECK_LD_INDEX.
             */
            for (uint32_t f = 0u; load && f < fields; f++) {
                const uint32_t seg = vd + f * dg;

                if ((eew > sew && seg != umop && overlaps(seg, dg, umop, ig)) ||
                    (eew < sew &&
                     overlaps_widen(seg, dg, umop, ig, emul < 0)) ||
                    (fields >= 2u && overlaps(seg, dg, umop, ig))) {
                    return illegal(insn, tval);
                }
            }
            eb = sew / 8u;
            ib = eew / 8u;
            evl = h->vl;
        } else {
            const uint32_t dg = group_of(emul);

            fields = nf + 1u;
            fstep = dg;
            /* (more than eight registers, and so EMUL past 8) */
            if (vd % dg != 0u || fields * dg > 8u || vd + fields * dg > 32u ||
                (load && !vm && vd == 0u)) {
                return illegal(insn, tval);
            }
            eb = eew / 8u;
            evl = h->vl;
        }
    }

    /*
     * Unit-stride and strided accesses whose bytes all lie in plain RAM
     * go straight to it: one copy where the elements are contiguous and
     * all active, an element at a time where not. Nothing in RAM can
     * fault, so what is left of the semantics is which bytes move.
     * Indexed accesses ask it of their first element, and each other
     * whether it is in the same RAM (vmem_indexed).
     */
    if (indexed && vmem_indexed(h, vd, umop, base, evl, eb, ib, fields, fstep, vm, load)) {
        return RV_EXC_NONE;
    }
    if (!indexed && h->vstart < evl &&
        vmem_strided(h, vd, base,
                     (mop == 2u) ? (int64_t)(int32_t)h->x[umop] : (int64_t)(fields * eb),
                     evl, eb, fields, fstep, vm, load)) {
        return RV_EXC_NONE;
    }

    /*
     * Segment i's field f goes to element i of the group f groups past
     * vd. A fault leaves vstart at its segment, with the fields before
     * it in that segment written, as Spike leaves them.
     */
    for (uint32_t i = h->vstart; i < evl; i++) {
        if (!vm && !m_get(h, 0u, i)) {
            continue;
        }
        for (uint32_t f = 0u; f < fields; f++) {
            const uint32_t reg = vd + f * fstep;
            uint32_t addr;

            if (indexed) {
                addr = base + el_get_32(h, umop, i, ib) + f * eb;
            } else if (mop == 2u) { /* strided: rs2 holds the stride */
                addr = base + i * h->x[umop] + f * eb;
            } else {
                addr = base + (i * fields + f) * eb;
            }

            uint32_t at = addr;
            rv_exc_t exc;

            if (load) {
                exc = el_load(h, reg, i, eb, addr, &at);
                if (exc == RV_EXC_NONE) {
                    continue;
                }
                /* Fault-only-first: a fault past segment 0 shortens vl. */
                if (ff && i > 0u) {
                    h->vl = i;
                    h->vstart = 0u;
                    return RV_EXC_NONE;
                }
            } else {
                exc = el_store(h, reg, i, eb, addr, &at);
                if (exc == RV_EXC_NONE) {
                    continue;
                }
            }
            h->vstart = i;
            *tval = at;
            return exc;
        }
    }
    h->vstart = 0u;
    return RV_EXC_NONE;
}

#if RV_EXT_ZVE32F
/* ------------------------------------------------------------------ */
/* Floating point: OPFVV and OPFVF                                      */
/* ------------------------------------------------------------------ */

#if RV_EXT_ZVE64X
/*
 * A conversion of VFUNARY0's from 64 bits or to them: rv_vf_cvt's `op`,
 * vs2's elements `sb` bytes wide and vd's `db`. The group checks are the
 * caller's.
 */
static rv_exc_t fcvt64(rv_hart_t *h, const vop_t *o, rv_vf_cvt_t op, uint32_t sb,
                       uint32_t db, uint32_t rm, uint32_t *flags)
{
    for (uint32_t i = 0u; i < o->vl; i++) {
        if (active(h, o, i)) {
            el_set_64(h, o->vd, i, db,
                      rv_vf_cvt(op, el_get_64(h, o->vs2, i, sb), rm, flags));
        }
    }
    return RV_EXC_NONE;
}

/*
 * What of VFUNARY0 has 64 bits on a side, its operation by vs1: the
 * conversions within SEW 64, and at SEW 32 to 64 bits and from them.
 * RV_VF_CVT_NONE where there is none: a double on either side is Zve64d's,
 * and a single to a 64-bit integer or from one is Zve64f's too.
 */
static rv_vf_cvt_t cvt64_of(uint32_t k, uint32_t sew)
{
    static const uint8_t k_same[8] = {RV_VF_F64_U64, RV_VF_F64_I64, RV_VF_U64_F64,
                                      RV_VF_I64_F64, RV_VF_CVT_NONE, RV_VF_CVT_NONE,
                                      RV_VF_F64_U64, RV_VF_F64_I64};
    static const uint8_t k_widen[8] = {RV_VF_F32_U64, RV_VF_F32_I64, RV_VF_U32_F64,
                                       RV_VF_I32_F64, RV_VF_F32_F64, RV_VF_CVT_NONE,
                                       RV_VF_F32_U64, RV_VF_F32_I64};
    static const uint8_t k_narrow[8] = {RV_VF_F64_U32, RV_VF_F64_I32, RV_VF_U64_F32,
                                        RV_VF_I64_F32, RV_VF_F64_F32, RV_VF_F64_F32_ROD,
                                        RV_VF_F64_U32, RV_VF_F64_I32};
    const uint8_t *const t = (k < 0x08u)   ? k_same
                             : (k < 0x10u) ? k_widen
                                           : k_narrow;

    if (k > 0x17u || (sew == 64u) != (k < 0x08u)) {
        return RV_VF_CVT_NONE;
    }
    const rv_vf_cvt_t op = (rv_vf_cvt_t)t[k & 7u];

    return (!RV_EXT_ZVE64D && op >= RV_VF_CVT_DOUBLE) ? RV_VF_CVT_NONE : op;
}
#endif

/*
 * The conversions (VFUNARY0, vs1 the operation): within SEW, to twice it
 * and from twice it. Zve32f has those within SEW 32 and, at SEW 16, the
 * widening int16-to-float and the narrowing float-to-int16; what has 64
 * bits on a side is fcvt64's, and a half is nobody's. Spike's checks.
 */
static rv_exc_t fcvt(rv_hart_t *h, const vop_t *o, uint32_t frm,
                     uint32_t *flags, uint32_t insn, uint32_t *tval)
{
    const uint32_t k = o->r1;
    const uint32_t rm = ((k & 6u) == 6u) ? FRM_RTZ : frm; /* vfcvt.rtz.* */

#if RV_EXT_ZVE64X
    const rv_vf_cvt_t c64 = (o->sew >= 32u) ? cvt64_of(k, o->sew) : RV_VF_CVT_NONE;
#endif

    if (k <= 0x07u) { /* single-width */
        if (o->vd % o->grp != 0u || o->vs2 % o->grp != 0u ||
            (!o->vm && o->vd == 0u)) {
            return illegal(insn, tval);
        }
#if RV_EXT_ZVE64X
        if (c64 != RV_VF_CVT_NONE) {
            return fcvt64(h, o, c64, 8u, 8u, rm, flags);
        }
#endif
        if (o->sew != 32u || k == 0x04u || k == 0x05u) {
            return illegal(insn, tval);
        }
        for (uint32_t i = 0u; i < o->vl; i++) {
            if (!active(h, o, i)) {
                continue;
            }
            const uint32_t a = el_get_32(h, o->vs2, i, 4u);
            static const uint8_t k_op[8] = {RV_VF_TO_U32, RV_VF_TO_I32, RV_VF_FROM_U32,
                                            RV_VF_FROM_I32, 0, 0, RV_VF_TO_U32,
                                            RV_VF_TO_I32};

            el_set_32(h, o->vd, i, 4u,
                      rv_vf32((rv_vf_op_t)k_op[k], a, 0u, 0u, rm, flags));
        }
        return RV_EXC_NONE;
    }
    if (k <= 0x0Fu) { /* to twice SEW */
        if (!widens(o, false, false)) {
            return illegal(insn, tval);
        }
#if RV_EXT_ZVE64X
        if (c64 != RV_VF_CVT_NONE) {
            return fcvt64(h, o, c64, 4u, 8u, rm, flags);
        }
#endif
        if (o->sew != 16u || (k != 0x0Au && k != 0x0Bu)) {
            return illegal(insn, tval); /* vfwcvt.f.xu.v, vfwcvt.f.x.v alone */
        }
        for (uint32_t i = 0u; i < o->vl; i++) {
            if (!active(h, o, i)) {
                continue;
            }
            const uint32_t a = el_get_32(h, o->vs2, i, 2u);
            /* exact: every 16-bit integer is a single */
            const uint32_t r = (k == 0x0Bu)
                                   ? rv_vf32(RV_VF_FROM_I32, (uint32_t)sx_32(a, 16u),
                                             0u, 0u, frm, flags)
                                   : rv_vf32(RV_VF_FROM_U32, a, 0u, 0u, frm, flags);

            el_set_32(h, o->vd, i, 4u, r);
        }
        return RV_EXC_NONE;
    }
    if (k > 0x17u || !narrows(o)) { /* from twice SEW */
        return illegal(insn, tval);
    }
#if RV_EXT_ZVE64X
    if (c64 != RV_VF_CVT_NONE) {
        return fcvt64(h, o, c64, 8u, 4u, rm, flags);
    }
#endif
    if (o->sew != 16u || (k >= 0x12u && k <= 0x15u)) {
        return illegal(insn, tval);
    }
    /* vfncvt.xu.f.w, vfncvt.x.f.w and their rtz forms */
    const bool sgn = (k & 1u) != 0u;

    if (rm == FRM_RTZ && o->vm) { /* C's cast */
        rv_vf_trunc16(el_ptr(h, o->vd, 0u, 2u), el_ptr(h, o->vs2, 0u, 4u), o->vl,
                      sgn, flags);
        return RV_EXC_NONE;
    }
    for (uint32_t i = 0u; i < o->vl; i++) {
        if (!active(h, o, i)) {
            continue;
        }
        const uint32_t a = el_get_32(h, o->vs2, i, 4u);

        el_set_32(h, o->vd, i, 2u,
                  rv_vf32(sgn ? RV_VF_TO_I16 : RV_VF_TO_U16, a, 0u, 0u, rm, flags));
    }
    return RV_EXC_NONE;
}

#if RV_EXT_ZVE64D
/*
 * The widening arithmetic, singles to doubles: vfwadd, vfwsub and their
 * .w forms, vfwmul, the four multiply-adds, and vfwredusum and
 * vfwredosum, whose sum is a double in one register. Each single is
 * converted first, which is exact and raises invalid for a signalling
 * NaN, and the operation is the double's.
 */
static rv_exc_t fwiden(rv_hart_t *h, const vop_t *o, uint32_t scalar, uint32_t frm,
                       uint32_t *flags, uint32_t insn, uint32_t *tval)
{
    const uint32_t f6 = o->f6;
    const bool vv = o->form == 1u;
    const uint64_t ng = UINT64_C(0x8000000000000000);

    if (o->sew != 32u) {
        return illegal(insn, tval);
    }
    if (f6 == 0x31u || f6 == 0x33u) { /* the sums, each in element order */
        if (!vv || o->vs2 % o->grp != 0u) {
            return illegal(insn, tval);
        }
        if (o->vl == 0u) {
            return RV_EXC_NONE;
        }
        uint64_t acc = el_get_64(h, o->r1, 0u, 8u);

        for (uint32_t i = 0u; i < o->vl; i++) {
            if (active(h, o, i)) {
                const uint64_t e = rv_vf_cvt(
                    RV_VF_F32_F64, el_get_64(h, o->vs2, i, 4u), frm, flags);

                acc = rv_vf64(RV_VF_ADD, acc, e, 0u, frm, flags);
            }
        }
        el_set_64(h, o->vd, 0u, 8u, acc);
        return RV_EXC_NONE;
    }

    const bool wide2 = f6 == 0x34u || f6 == 0x36u; /* the .w forms */
    const bool fma = f6 >= 0x3Cu;

    if ((!wide2 && !fma && f6 != 0x30u && f6 != 0x32u && f6 != 0x38u) ||
        !widens(o, wide2, vv)) {
        return illegal(insn, tval);
    }
    for (uint32_t i = 0u; i < o->vl; i++) {
        if (!active(h, o, i)) {
            continue;
        }
        const uint64_t a = wide2 ? el_get_64(h, o->vs2, i, 8u)
                                 : rv_vf_cvt(RV_VF_F32_F64,
                                             el_get_64(h, o->vs2, i, 4u), frm, flags);
        const uint64_t b =
            rv_vf_cvt(RV_VF_F32_F64, vv ? el_get_64(h, o->r1, i, 4u) : scalar, frm,
                      flags);
        uint64_t r;

        if (fma) { /* vd = +-(vs1 * vs2) +- vd */
            const uint64_t d = el_get_64(h, o->vd, i, 8u);
            const bool np = f6 == 0x3Du || f6 == 0x3Fu; /* vfwnmacc, vfwnmsac */
            const bool nd = f6 == 0x3Du || f6 == 0x3Eu; /* vfwnmacc, vfwmsac */

            r = rv_vf64(RV_VF_FMA, np ? b ^ ng : b, a, nd ? d ^ ng : d, frm, flags);
        } else {
            r = rv_vf64((f6 == 0x38u)            ? RV_VF_MUL
                        : ((f6 & 2u) != 0u) ? RV_VF_SUB
                                            : RV_VF_ADD,
                        a, b, 0u, frm, flags);
        }
        el_set_64(h, o->vd, i, 8u, r);
    }
    return RV_EXC_NONE;
}
#endif

static rv_exc_t opf(rv_hart_t *h, uint32_t insn, uint32_t f3, uint32_t *tval)
{
    vop_t o = vop_of(h, insn, f3);
    const uint32_t frm = (h->fcsr >> 5) & 7u;
    uint32_t flags = 0u;
    rv_exc_t e;

    o.form = (f3 == 1u) ? 1u : 2u;
    /*
     * FS off, or an invalid frm, refuses every one -- vfmv.f.s and
     * vfmv.s.f too, which round nothing: Spike's rule (probes/vec-fp.S).
     */
    if ((h->mstatus & MSTATUS_FS_MASK) == 0u || frm > FRM_RMM) {
        return illegal(insn, tval);
    }
    if (o.f6 == 0x12u && f3 == 1u) { /* VFUNARY0: the conversions */
        e = fcvt(h, &o, frm, &flags, insn, tval);
#if RV_EXT_ZVE64D
    } else if (o.f6 >= 0x30u) {
        e = fwiden(h, &o, rv_vf32_reg(h, o.r1), frm, &flags, insn, tval);
    } else if (o.sew == 64u) {
        e = opf_64(h, &o, rv_vf64_reg(h, o.r1), frm, &flags, insn, tval);
#endif
    } else if (o.sew == 32u) {
        e = opf_32(h, &o, rv_vf32_reg(h, o.r1), frm, &flags, insn, tval);
    } else {
        return illegal(insn, tval);
    }
    if (e == RV_EXC_NONE) {
        rv_vf32_accrue(h, flags);
    }
    return e;
}
#endif /* RV_EXT_ZVE32F */

/* ------------------------------------------------------------------ */

/*
 * OP-V's integers, by the instance that holds the widest element there is
 * in the instruction: 64 bits at SEW 64, and at SEW 32 where a source or
 * the result is twice that -- the widening operations, the narrowing
 * shifts and clips, and the widening sums.
 */
static rv_exc_t opiv(rv_hart_t *h, uint32_t insn, uint32_t f3, uint32_t *tval)
{
    const bool opm = f3 == 2u || f3 == 6u;

#if RV_EXT_ZVE64X
    const uint32_t f6 = insn >> 26;
    const uint32_t vsew = (h->vtype >> 3) & 7u;
    const bool wide = opm ? f6 >= 0x30u : f6 >= 0x2Cu;

    if (vsew == 3u || (vsew == 2u && wide)) {
        return opm ? opm_64(h, insn, f3, tval) : opi_64(h, insn, f3, tval);
    }
#endif
    return opm ? opm_32(h, insn, f3, tval) : opi_32(h, insn, f3, tval);
}

rv_exc_t rv_hart_vec(rv_hart_t *h, uint32_t insn, uint32_t *tval)
{
    const uint32_t op = insn & 0x7Fu;

    const uint32_t f3 = (insn >> 12) & 7u;
    rv_exc_t e;

    if ((h->mstatus & MSTATUS_VS_MASK) == 0u) {
        return illegal(insn, tval);
    }
    if (op == 0x07u || op == 0x27u) {
        e = vmem(h, insn, tval);
    } else if (op != 0x57u) {
        return illegal(insn, tval);
    } else if (f3 == 7u) {
        return vsetvl(h, insn, tval);
    } else if ((h->vtype & VILL) != 0u || h->vstart != 0u) {
        /*
         * Arithmetic from a nonzero vstart is refused, which the
         * specification permits and Spike does: only an access can be
         * stopped part way, so only an access resumes.
         */
        return illegal(insn, tval);
    } else {
        switch (f3) {
        case 0u: /* OPIVV */
        case 2u: /* OPMVV */
        case 3u: /* OPIVI */
        case 4u: /* OPIVX */
        case 6u: /* OPMVX */
            e = opiv(h, insn, f3, tval);
            break;
#if RV_EXT_ZVE32F
        case 1u: /* OPFVV */
        case 5u: /* OPFVF */
            e = opf(h, insn, f3, tval);
            break;
#endif
        default: /* OPFVV, OPFVF without Zve32f */
            return illegal(insn, tval);
        }
    }
    /*
     * Whatever ran wrote vstart, to 0 or to the element that faulted, and
     * so marks VS Dirty -- a store and a scalar result included. Spike's
     * rule, which the probes compare.
     */
    if (e != RV_EXC_ILLEGAL_INSN) {
        vs_dirty(h);
    }
    return e;
}

#endif /* RV_EXT_ZVE32X */
