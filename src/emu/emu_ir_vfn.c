/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_ir_vfn.c - EMU_IR_VFN's functions: the vector operations called in
 * C with their decoding done at translation (emu_ir.h).
 *
 * **Why C and not emitted code.** A compiler turns ordinary loops into
 * gathers, slides, extensions and widening adds far more than into what
 * the lowerings covered (tests/guest/vloops.c), and none of these has a
 * host instruction on an M7: the work is a load and a store an element
 * either way. What the frontend's helper paid was finding out, element
 * by element, what the translator had known all along -- so each kind and
 * width is a loop of its own here, and a call is 24 bytes of the code
 * cache where the same loop unrolled is 200.
 *
 * Elements are little-endian, as every host here holds them. Every loop
 * goes up: a widening destination whose highest registers hold its
 * source, a narrowing one that is its source's first registers, and a
 * slide down in place, read each element before anything writes over it.
 */

#include "emu/emu_ir.h"

#if EMU_IR_VECTOR

typedef uint8_t u8_t;
typedef int8_t i8_t;
typedef uint16_t __attribute__((may_alias)) u16_t;
typedef int16_t __attribute__((may_alias)) i16_t;
typedef uint32_t __attribute__((may_alias)) u32_t;
typedef int32_t __attribute__((may_alias)) i32_t;

/* The register each field of imm names, and the mask or NULL. */
#define VD(imm) (v + EMU_IR_VREG_BYTES * EMU_IR_VOP_VD(imm))
#define VS2(imm) (v + EMU_IR_VREG_BYTES * EMU_IR_VOP_VS2(imm))
#define VS1(imm) (v + EMU_IR_VREG_BYTES * EMU_IR_VOP_VS1(imm))
#define MASK(imm)                                                              \
    (EMU_IR_VFN_MASKED(imm) ? v + EMU_IR_VREG_BYTES * EMU_IR_VOP_MREG(imm) : NULL)

#define BIT(m, i) ((((uint32_t)(m)[(i) >> 3]) >> ((i) & 7u)) & 1u)

/* STMT for each active element i below vl, the mask asked once if none. */
#define EACH(m, vl, STMT)                                                      \
    do {                                                                       \
        if ((m) == NULL) {                                                     \
            for (uint32_t i = 0u; i < (vl); i++) {                             \
                STMT;                                                          \
            }                                                                  \
        } else {                                                               \
            for (uint32_t i = 0u; i < (vl); i++) {                             \
                if (BIT(m, i) != 0u) {                                         \
                    STMT;                                                      \
                }                                                              \
            }                                                                  \
        }                                                                      \
    } while (0)

/* --- extensions, and the widening and high-half arithmetic ----------- */

#define EXT(NAME, S8, S16)                                                     \
    static void NAME(uint8_t *v, uint32_t imm, uint32_t x, uint32_t vl)        \
    {                                                                          \
        const uint8_t *const m = MASK(imm);                                    \
        const uint32_t f = EMU_IR_VOP_VS1(imm);                                \
                                                                               \
        (void)x;                                                               \
        if (EMU_IR_VFN_SEW(imm) == 1u) {                                       \
            u16_t *const d = (u16_t *)(void *)VD(imm);                         \
            const S8 *const s = (const S8 *)VS2(imm);                          \
                                                                               \
            EACH(m, vl, d[i] = (uint16_t)s[i]);                                \
        } else if (f == 1u) {                                                  \
            u32_t *const d = (u32_t *)(void *)VD(imm);                         \
            const S16 *const s = (const S16 *)(void *)VS2(imm);                \
                                                                               \
            EACH(m, vl, d[i] = (uint32_t)s[i]);                                \
        } else {                                                               \
            u32_t *const d = (u32_t *)(void *)VD(imm);                         \
            const S8 *const s = (const S8 *)VS2(imm);                          \
                                                                               \
            EACH(m, vl, d[i] = (uint32_t)s[i]);                                \
        }                                                                      \
    }

EXT(vn_zext, u8_t, u16_t)
EXT(vn_sext, i8_t, i16_t)

/*
 * d[i] at twice SEW = A[i] OP B[i], SEW 8 or 16; B the scalar by a
 * stride of 0 over one element of it. The A types are vs2's: SEW's, or
 * twice it for the .w forms.
 */
#define WIDE(NAME, A8, A16, B8, B16, SET, OP)                                      \
    static void NAME(uint8_t *v, uint32_t imm, uint32_t x, uint32_t vl)        \
    {                                                                          \
        const uint8_t *const m = MASK(imm);                                    \
        const uint32_t step = EMU_IR_VFN_VX(imm) ? 0u : 1u;                    \
                                                                               \
        if (EMU_IR_VFN_SEW(imm) == 0u) {                                       \
            u16_t *const d = (u16_t *)(void *)VD(imm);                         \
            const A8 *const a = (const A8 *)(void *)VS2(imm);                  \
            const B8 *const b = (const B8 *)(step != 0u ? (void *)VS1(imm)     \
                                                        : (void *)&x);         \
                                                                               \
            EACH(m, vl, d[i] SET (uint16_t)((uint32_t)a[i] OP                  \
                                            (uint32_t)b[i * step]));           \
        } else {                                                               \
            u32_t *const d = (u32_t *)(void *)VD(imm);                         \
            const A16 *const a = (const A16 *)(void *)VS2(imm);                \
            const B16 *const b = (const B16 *)(step != 0u ? (void *)VS1(imm)   \
                                                          : (void *)&x);       \
                                                                               \
            EACH(m, vl, d[i] SET (uint32_t)a[i] OP (uint32_t)b[i * step]);     \
        }                                                                      \
    }

WIDE(vn_waddu, u8_t, u16_t, u8_t, u16_t, =, +)
WIDE(vn_wadd, i8_t, i16_t, i8_t, i16_t, =, +)
WIDE(vn_wsubu, u8_t, u16_t, u8_t, u16_t, =, -)
WIDE(vn_wsub, i8_t, i16_t, i8_t, i16_t, =, -)
WIDE(vn_waddu_w, u16_t, u32_t, u8_t, u16_t, =, +)
WIDE(vn_wadd_w, u16_t, u32_t, i8_t, i16_t, =, +)
WIDE(vn_wsubu_w, u16_t, u32_t, u8_t, u16_t, =, -)
WIDE(vn_wsub_w, u16_t, u32_t, i8_t, i16_t, =, -)
WIDE(vn_wmulu, u8_t, u16_t, u8_t, u16_t, =, *)
WIDE(vn_wmulsu, i8_t, i16_t, u8_t, u16_t, =, *)
WIDE(vn_wmul, i8_t, i16_t, i8_t, i16_t, =, *)
WIDE(vn_wmaccu, u8_t, u16_t, u8_t, u16_t, +=, *)
WIDE(vn_wmacc, i8_t, i16_t, i8_t, i16_t, +=, *)
WIDE(vn_wmaccus, i8_t, i16_t, u8_t, u16_t, +=, *)
WIDE(vn_wmaccsu, u8_t, u16_t, i8_t, i16_t, +=, *)

/* d[i] at SEW = A[i] at twice it, shifted right as A's type is. */
#define NSHR(NAME, A8, A16)                                                    \
    static void NAME(uint8_t *v, uint32_t imm, uint32_t x, uint32_t vl)        \
    {                                                                          \
        const uint8_t *const m = MASK(imm);                                    \
        const uint32_t step = EMU_IR_VFN_VX(imm) ? 0u : 1u;                    \
        const void *const p = (step != 0u) ? (void *)VS1(imm) : (void *)&x;    \
                                                                               \
        if (EMU_IR_VFN_SEW(imm) == 0u) {                                       \
            u8_t *const d = VD(imm);                                           \
            const A8 *const a = (const A8 *)(void *)VS2(imm);                  \
            const u8_t *const b = (const u8_t *)p;                             \
                                                                               \
            EACH(m, vl, d[i] = (uint8_t)(a[i] >> (b[i * step] & 15u)));        \
        } else {                                                               \
            u16_t *const d = (u16_t *)(void *)VD(imm);                         \
            const A16 *const a = (const A16 *)(void *)VS2(imm);                \
            const u16_t *const b = (const u16_t *)p;                           \
                                                                               \
            EACH(m, vl, d[i] = (uint16_t)(a[i] >> (b[i * step] & 31u)));       \
        }                                                                      \
    }

NSHR(vn_nsrl, u16_t, u32_t)
NSHR(vn_nsra, i16_t, i32_t)

/* The high half at SEW of a product of 2 * SEW. */
#define HIGH(NAME, A8, B8, P8, A16, B16, P16, A32, B32, P32)                   \
    static void NAME(uint8_t *v, uint32_t imm, uint32_t x, uint32_t vl)        \
    {                                                                          \
        const uint8_t *const m = MASK(imm);                                    \
        const uint32_t step = EMU_IR_VFN_VX(imm) ? 0u : 1u;                    \
        const void *const p = (step != 0u) ? (void *)VS1(imm) : (void *)&x;    \
                                                                               \
        switch (EMU_IR_VFN_SEW(imm)) {                                         \
        case 0u: {                                                             \
            u8_t *const d = VD(imm);                                           \
            const A8 *const a = (const A8 *)VS2(imm);                          \
            const B8 *const b = (const B8 *)p;                                 \
                                                                               \
            EACH(m, vl, d[i] = (uint8_t)((P8)a[i] * (P8)b[i * step] >> 8));    \
            break;                                                             \
        }                                                                      \
        case 1u: {                                                             \
            u16_t *const d = (u16_t *)(void *)VD(imm);                         \
            const A16 *const a = (const A16 *)(void *)VS2(imm);                \
            const B16 *const b = (const B16 *)p;                               \
                                                                               \
            EACH(m, vl, d[i] = (uint16_t)((P16)a[i] * (P16)b[i * step] >> 16)); \
            break;                                                             \
        }                                                                      \
        default: {                                                             \
            u32_t *const d = (u32_t *)(void *)VD(imm);                         \
            const A32 *const a = (const A32 *)(void *)VS2(imm);                \
            const B32 *const b = (const B32 *)p;                               \
                                                                               \
            EACH(m, vl, d[i] = (uint32_t)((P32)a[i] * (P32)b[i * step] >> 32)); \
            break;                                                             \
        }                                                                      \
        }                                                                      \
    }

HIGH(vn_mulhu, u8_t, u8_t, uint32_t, u16_t, u16_t, uint32_t, u32_t, u32_t, uint64_t)
HIGH(vn_mulhsu, i8_t, u8_t, int32_t, i16_t, u16_t, int32_t, i32_t, u32_t, int64_t)
HIGH(vn_mulh, i8_t, i8_t, int32_t, i16_t, i16_t, int32_t, i32_t, i32_t, int64_t)

/* --- the permutations ------------------------------------------------ */

/*
 * n bytes up from s to d, a word at a time and then what is left: into
 * another group, or down within one. Not memcpy, whose idiom GCC would
 * make of it: the N6 links the size-optimised one, a byte a turn.
 */
#if defined(__clang__)
#define NO_LIBCALL
#else
#define NO_LIBCALL __attribute__((optimize("no-tree-loop-distribute-patterns")))
#endif
EMU_NOINLINE NO_LIBCALL static void copy_up(uint8_t *d, const uint8_t *s,
                                            uint32_t n)
{
    typedef uint32_t __attribute__((may_alias, aligned(1))) word_t;
    uint32_t k = 0u;

    for (; k + 4u <= n; k += 4u) {
        *(word_t *)(void *)(d + k) = *(const word_t *)(const void *)(s + k);
    }
    for (; k < n; k++) {
        d[k] = s[k];
    }
}

static uint32_t get(const uint8_t *p, uint32_t i, uint32_t sew)
{
    return (sew == 0u)   ? p[i]
           : (sew == 1u) ? ((const u16_t *)(const void *)p)[i]
                         : ((const u32_t *)(const void *)p)[i];
}

static void put(uint8_t *p, uint32_t i, uint32_t sew, uint32_t x)
{
    if (sew == 0u) {
        p[i] = (uint8_t)x;
    } else if (sew == 1u) {
        ((u16_t *)(void *)p)[i] = (uint16_t)x;
    } else {
        ((u32_t *)(void *)p)[i] = x;
    }
}

static void vn_slideup(uint8_t *v, uint32_t imm, uint32_t x, uint32_t vl)
{
    const uint8_t *const m = MASK(imm);
    const uint32_t sew = EMU_IR_VFN_SEW(imm);
    uint8_t *const d = VD(imm);
    const uint8_t *const s = VS2(imm);

    if (x >= vl) {
        return;
    }
    if (m == NULL) {
        copy_up(d + (x << sew), s, (vl - x) << sew);
        return;
    }
    for (uint32_t i = x; i < vl; i++) {
        if (BIT(m, i) != 0u) {
            put(d, i, sew, get(s, i - x, sew));
        }
    }
}

static void vn_slidedown(uint8_t *v, uint32_t imm, uint32_t x, uint32_t vl)
{
    const uint8_t *const m = MASK(imm);
    const uint32_t sew = EMU_IR_VFN_SEW(imm);
    const uint32_t vlmax = EMU_IR_VFN_VLMAX(imm);
    uint8_t *const d = VD(imm);
    const uint8_t *const s = VS2(imm);
    const uint32_t have = (x < vlmax) ? vlmax - x : 0u; /* not past the end */
    const uint32_t n = (vl < have) ? vl : have;

    if (m == NULL) {
        copy_up(d, s + (n != 0u ? x << sew : 0u), n << sew);
        for (uint32_t i = n; i < vl; i++) {
            put(d, i, sew, 0u);
        }
        return;
    }
    for (uint32_t i = 0u; i < vl; i++) {
        if (BIT(m, i) != 0u) {
            put(d, i, sew, (i < n) ? get(s, i + x, sew) : 0u);
        }
    }
}

static void vn_slide1up(uint8_t *v, uint32_t imm, uint32_t x, uint32_t vl)
{
    const uint8_t *const m = MASK(imm);
    const uint32_t sew = EMU_IR_VFN_SEW(imm);
    uint8_t *const d = VD(imm);

    if (vl == 0u) {
        return;
    }
    if (m == NULL || BIT(m, 0u) != 0u) {
        put(d, 0u, sew, x);
    }
    vn_slideup(v, imm, 1u, vl);
}

static void vn_slide1down(uint8_t *v, uint32_t imm, uint32_t x, uint32_t vl)
{
    const uint8_t *const m = MASK(imm);
    const uint32_t sew = EMU_IR_VFN_SEW(imm);
    uint8_t *const d = VD(imm);

    if (vl == 0u) {
        return;
    }
    vn_slidedown(v, imm, 1u, vl - 1u);
    if (m == NULL || BIT(m, vl - 1u) != 0u) {
        put(d, vl - 1u, sew, x);
    }
}

/* d[i] = s[ix[i]], or 0 for an index past the end: the types d's, ix's. */
#define PICK(T, IX)                                                            \
    do {                                                                       \
        T *const d = (T *)(void *)VD(imm);                                     \
        const T *const s = (const T *)(const void *)VS2(imm);                  \
        const IX *const ix = (const IX *)(const void *)VS1(imm);               \
                                                                               \
        EACH(m, vl, {                                                          \
            const uint32_t k = ix[i];                                          \
                                                                               \
            d[i] = (k < vlmax) ? s[k] : 0u;                                    \
        });                                                                    \
    } while (0)

static void vn_gather(uint8_t *v, uint32_t imm, uint32_t x, uint32_t vl)
{
    const uint8_t *const m = MASK(imm);
    const uint32_t sew = EMU_IR_VFN_SEW(imm);
    const uint32_t vlmax = EMU_IR_VFN_VLMAX(imm);

    if (EMU_IR_VFN_VX(imm)) {
        const uint32_t e = (x < vlmax) ? get(VS2(imm), x, sew) : 0u;

        if (sew == 0u) {
            u8_t *const d = VD(imm);

            EACH(m, vl, d[i] = (uint8_t)e);
        } else if (sew == 1u) {
            u16_t *const d = (u16_t *)(void *)VD(imm);

            EACH(m, vl, d[i] = (uint16_t)e);
        } else {
            u32_t *const d = (u32_t *)(void *)VD(imm);

            EACH(m, vl, d[i] = e);
        }
        return;
    }
    if (sew == 0u) {
        PICK(u8_t, u8_t);
    } else if (sew == 1u) {
        PICK(u16_t, u16_t);
    } else {
        PICK(u32_t, u32_t);
    }
}

static void vn_gather16(uint8_t *v, uint32_t imm, uint32_t x, uint32_t vl)
{
    const uint8_t *const m = MASK(imm);
    const uint32_t sew = EMU_IR_VFN_SEW(imm);
    const uint32_t vlmax = EMU_IR_VFN_VLMAX(imm);

    (void)x;
    if (sew == 0u) {
        PICK(u8_t, u16_t);
    } else if (sew == 1u) {
        PICK(u16_t, u16_t);
    } else {
        PICK(u32_t, u16_t);
    }
}

static void vn_compress(uint8_t *v, uint32_t imm, uint32_t x, uint32_t vl)
{
    const uint8_t *const pick = VS1(imm);
    const uint32_t sew = EMU_IR_VFN_SEW(imm);
    uint8_t *const d = VD(imm);
    const uint8_t *const s = VS2(imm);
    uint32_t n = 0u;

    (void)x;
    for (uint32_t i = 0u; i < vl; i++) {
        if (BIT(pick, i) != 0u) {
            put(d, n++, sew, get(s, i, sew));
        }
    }
}

/* --- masks, and whole registers -------------------------------------- */

/*
 * A word of the mask at a time, `s` its active set bits: before the
 * first of them (s - 1) & ~s, up to it s ^ (s - 1), it alone s & -s --
 * all ones, all ones and none where s is 0 and the first is still to
 * come; and once it has been, none of any. Only active bits are written.
 */
static void first_bits(uint8_t *v, uint32_t imm, uint32_t vl, uint32_t kind)
{
    u32_t *const d = (u32_t *)(void *)VD(imm);
    const u32_t *const s2 = (const u32_t *)(const void *)VS2(imm);
    const u32_t *const m = (const u32_t *)(const void *)MASK(imm);
    bool seen = false;

    for (uint32_t j = 0u; 32u * j < vl; j++) {
        const uint32_t left = vl - 32u * j;
        uint32_t act = (left >= 32u) ? 0xFFFFFFFFu : (1u << left) - 1u;
        uint32_t r = 0u;

        if (m != NULL) {
            act &= m[j];
        }
        const uint32_t s = s2[j] & act;

        if (!seen) {
            r = (kind == EMU_IR_VN_MSBF)   ? (s - 1u) & ~s
                : (kind == EMU_IR_VN_MSOF) ? s & (0u - s)
                                           : s ^ (s - 1u);
            seen = s != 0u;
        }
        d[j] = (d[j] & ~act) | (r & act);
    }
}

static void vn_msbf(uint8_t *v, uint32_t imm, uint32_t x, uint32_t vl)
{
    (void)x;
    first_bits(v, imm, vl, EMU_IR_VN_MSBF);
}

static void vn_msof(uint8_t *v, uint32_t imm, uint32_t x, uint32_t vl)
{
    (void)x;
    first_bits(v, imm, vl, EMU_IR_VN_MSOF);
}

static void vn_msif(uint8_t *v, uint32_t imm, uint32_t x, uint32_t vl)
{
    (void)x;
    first_bits(v, imm, vl, EMU_IR_VN_MSIF);
}

static void vn_mvr(uint8_t *v, uint32_t imm, uint32_t x, uint32_t vl)
{
    (void)x;
    (void)vl;
    if (EMU_IR_VOP_VD(imm) != EMU_IR_VOP_VS2(imm)) {
        copy_up(VD(imm), VS2(imm), EMU_IR_VREG_BYTES * EMU_IR_VOP_NREGS(imm));
    }
}

const emu_ir_vfn_t emu_ir_vfn[EMU_IR_VN_COUNT] = {
    [EMU_IR_VN_ZEXT] = vn_zext,
    [EMU_IR_VN_SEXT] = vn_sext,
    [EMU_IR_VN_WADDU] = vn_waddu,
    [EMU_IR_VN_WADD] = vn_wadd,
    [EMU_IR_VN_WSUBU] = vn_wsubu,
    [EMU_IR_VN_WSUB] = vn_wsub,
    [EMU_IR_VN_WADDU_W] = vn_waddu_w,
    [EMU_IR_VN_WADD_W] = vn_wadd_w,
    [EMU_IR_VN_WSUBU_W] = vn_wsubu_w,
    [EMU_IR_VN_WSUB_W] = vn_wsub_w,
    [EMU_IR_VN_WMULU] = vn_wmulu,
    [EMU_IR_VN_WMULSU] = vn_wmulsu,
    [EMU_IR_VN_WMUL] = vn_wmul,
    [EMU_IR_VN_WMACCU] = vn_wmaccu,
    [EMU_IR_VN_WMACC] = vn_wmacc,
    [EMU_IR_VN_WMACCUS] = vn_wmaccus,
    [EMU_IR_VN_WMACCSU] = vn_wmaccsu,
    [EMU_IR_VN_NSRL] = vn_nsrl,
    [EMU_IR_VN_NSRA] = vn_nsra,
    [EMU_IR_VN_MULHU] = vn_mulhu,
    [EMU_IR_VN_MULHSU] = vn_mulhsu,
    [EMU_IR_VN_MULH] = vn_mulh,
    [EMU_IR_VN_SLIDEUP] = vn_slideup,
    [EMU_IR_VN_SLIDEDOWN] = vn_slidedown,
    [EMU_IR_VN_SLIDE1UP] = vn_slide1up,
    [EMU_IR_VN_SLIDE1DOWN] = vn_slide1down,
    [EMU_IR_VN_GATHER] = vn_gather,
    [EMU_IR_VN_GATHER16] = vn_gather16,
    [EMU_IR_VN_COMPRESS] = vn_compress,
    [EMU_IR_VN_MSBF] = vn_msbf,
    [EMU_IR_VN_MSOF] = vn_msof,
    [EMU_IR_VN_MSIF] = vn_msif,
    [EMU_IR_VN_MVR] = vn_mvr,
};

#define MASKED(NAME, T)                                                        \
    static void NAME(uint8_t *dp, const uint8_t *sp, uint32_t n,               \
                     const uint8_t *m)                                         \
    {                                                                          \
        typedef T __attribute__((may_alias, aligned(1))) el_t;                 \
        el_t *const d = (el_t *)(void *)dp;                                    \
        const el_t *const s = (const el_t *)(const void *)sp;                  \
                                                                               \
        for (uint32_t i = 0u; i < n / sizeof(T); i++) {                        \
            if (BIT(m, i) != 0u) {                                             \
                d[i] = s[i];                                                   \
            }                                                                  \
        }                                                                      \
    }

MASKED(masked8, uint8_t)
MASKED(masked16, uint16_t)
MASKED(masked32, uint32_t)

const emu_ir_vmem_masked_t emu_ir_vmem_masked[3] = {masked8, masked16, masked32};

#endif /* EMU_IR_VECTOR */
