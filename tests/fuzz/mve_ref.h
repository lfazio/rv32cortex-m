/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What EMU_IR_NATIVE_V means to fuzz-ir: a few of Helium's instructions, one or
 * two of each shape that its aux has, written from the architecture's
 * descriptions and beside neither the interpreter's nor anything that a backend
 * calls. What each instruction computes is vecmix.py's to ask; here it is which
 * registers it is given, which bytes it may write, and what becomes of FPSCR.
 */
#ifndef MVE_REF_H
#define MVE_REF_H

#include "vfp_ref.h"

static inline bool mve_denormal(uint32_t a)
{
    return (a << 1) != 0u && (a << 1) < 2u * VFP_TINY;
}

/* An addition by the unit's own rules: denormals are zero, going in and out. */
static inline uint32_t mve_fadd(uint32_t a, uint32_t b, uint32_t *fpscr)
{
    uint32_t r;

    if (mve_denormal(a)) {
        a &= VF_NEG;
        *fpscr |= 0x80u;
    }
    if (mve_denormal(b)) {
        b &= VF_NEG;
        *fpscr |= 0x80u;
    }
    r = vfp_add(a, b, fpscr);
    if (mve_denormal(r)) {
        r &= VF_NEG;
        *fpscr |= 8u;
    }
    return r;
}

/* A word of VQADD.S8, the four bits of `may` its bytes. */
static inline uint32_t mve_qadd(uint32_t a, uint32_t b, uint32_t may, uint32_t *fpscr)
{
    uint32_t r = 0u;

    for (uint32_t i = 0u; i < 4u; i++) {
        const int32_t v = (int32_t)(int8_t)(a >> (8u * i)) + (int32_t)(int8_t)(b >> (8u * i));
        const int32_t c = (v > 127) ? 127 : (v < -128) ? -128 : v;

        if (c != v && ((may >> i) & 1u) != 0u) {
            *fpscr |= 1u << 27; /* QC */
        }
        r |= ((uint32_t)c & 0xFFu) << (8u * i);
    }
    return r;
}

/* ...of VCMP.S16 LT: the bits of its bytes. */
static inline uint32_t mve_lt(uint32_t a, uint32_t b)
{
    return ((int16_t)a < (int16_t)b ? 3u : 0u) |
           ((int16_t)(a >> 16) < (int16_t)(b >> 16) ? 12u : 0u);
}

/*
 * `w` on the file of singles `s`, `p` the bytes that it may write or VPSEL's P0,
 * `x` its general register; *p0, a comparison's answer or a sum's. False: it is
 * none of these.
 */
static inline bool mve_ref(uint32_t w, uint32_t *s, uint32_t *fpscr, uint32_t p, uint32_t x,
                           uint32_t *p0)
{
    uint32_t *const d = &s[4u * ((w >> 13) & 7u)];
    const uint32_t *const n = &s[4u * ((w >> 17) & 7u)];
    const uint32_t *const m = &s[4u * ((w >> 1) & 7u)];

    if ((w & 0xFFFFFFF1u) == 0xEEF90F20u || (w & 0xFFF1FFF1u) == 0xEEF00E20u ||
        (w & 0xFFF1FFF1u) == 0xEEF10E00u) {
        /* VADDVA.S32 and VMLADAVA.S16 into r0, and VMLADAV.S32, which adds to nothing */
        *p0 = (w & 0x20u) != 0u ? x : 0u;
        for (uint32_t i = 0u; i < 8u; i++) {
            const uint32_t a = n[i / 2u] >> (16u * (i % 2u));
            const uint32_t b = m[i / 2u] >> (16u * (i % 2u));

            if (((p >> (2u * i)) & 1u) == 0u) {
                continue;
            }
            if ((w & 0xFFF1FFF1u) == 0xEEF00E20u) {
                *p0 += (uint32_t)((int32_t)(int16_t)a * (int32_t)(int16_t)b);
            } else if (i % 2u == 0u) {
                *p0 += (w & 0x20u) != 0u ? m[i / 2u] : n[i / 2u] * m[i / 2u];
            }
        }
        return true;
    }
    *p0 = 0u;
    for (uint32_t i = 0u; i < 4u; i++) { /* a word; no lane here reads another's */
        const uint32_t may = (p >> (4u * i)) & 15u;
        uint32_t none = 0u;
        uint32_t was = d[i];
        uint32_t bytes = 0u;
        uint32_t r;

        for (uint32_t b = 0u; b < 4u; b++) {
            bytes |= ((may >> b) & 1u) != 0u ? 0xFFu << (8u * b) : 0u;
        }
        if ((w & 0xFFF1FFF0u) == 0xFE210F40u) { /* VCMP.I32 EQ, Rm: no Qd, no VPT */
            *p0 |= (n[i] == x ? may : 0u) << (4u * i);
            continue;
        }
        if ((w & 0xFFF10FFFu) == 0xEEA00B30u) { /* VDUP.16, its Qd where Qn is */
            uint32_t *const e = &s[4u * ((w >> 17) & 7u) + i];

            e[0] = ((x & 0xFFFFu) * 0x10001u & bytes) | (e[0] & ~bytes);
            continue;
        }
        if ((w & 0xFFF1FFF1u) == 0xFE111F80u) { /* VCMP.S16 LT */
            *p0 |= (mve_lt(n[i], m[i]) & may) << (4u * i);
            continue;
        }
        switch (w & 0xFFF11FF1u) {
        case 0xEF200840u: r = n[i] + m[i]; break;                          /* VADD.I32 */
        case 0xEF100150u: r = n[i] & ~m[i]; break;                         /* VBIC */
        case 0xEF000050u: r = mve_qadd(n[i], m[i], may, fpscr); break;     /* VQADD.S8 */
        case 0xEF000D40u:                                                  /* VADD.F32 */
            r = mve_fadd(n[i], m[i], (may & 1u) != 0u ? fpscr : &none);
            break;
        case 0xFE310F01u:                                                  /* VPSEL */
            r = n[i];
            was = m[i];
            break;
        default:
            if ((w & 0xFFFF1FF1u) == 0xFFB005C0u) {                        /* VMVN */
                r = ~m[i];
            } else if ((w & 0xFFFF1FFFu) == 0xFF82045Bu) {                 /* VMOV.I32 */
                r = 0x00AB0000u;
            } else if ((w & 0xFFF11FF0u) == 0xEE210F40u) {                 /* VADD.I32, Rm */
                r = n[i] + x;
            } else if ((w & 0xFFF11FF0u) == 0xEE210E40u) {                 /* VMLA.I32 */
                r = d[i] + n[i] * x;
            } else {
                return false;
            }
            break;
        }
        d[i] = (r & bytes) | (was & ~bytes);
    }
    return true;
}

/* One access of EMU_IR_NATIVE_VMEM's: `bytes` of memory at `off` from its first, and
 * where they go or come from. */
typedef struct {
    uint32_t off;
    uint32_t bytes;
    uint32_t reg;   /* the register's byte, of all of the file's */
    uint32_t lane;  /* how many bytes of it */
    bool sgn;
} mve_piece_t;

/*
 * The k-th of `w`'s, false past the last. VLDR and VSTR in the order of their
 * lanes; VLD2 and VLD4 by what a structure is: element e of the register r is at
 * (e * regs + r) elements from the first, and of those an instruction has the
 * eight-byte pieces that its pattern says.
 */
static inline bool mve_piece(uint32_t w, uint32_t k, mve_piece_t *p)
{
    const uint32_t size = (w >> 7) & 3u;
    const uint32_t qd = ((w >> 13) & 7u) * 16u;

    if ((w >> 24) == 0xFCu) {
        const uint32_t regs = (w & 1u) != 0u ? 4u : 2u;
        const uint32_t pat = (w >> 5) & (regs - 1u);
        const uint32_t n = 8u >> size; /* elements of eight bytes */
        const uint32_t half = k / n;
        /* of each half of the memory, the pattern's eight bytes, one on */
        const uint32_t at = half * 8u * regs + 8u * ((pat + half) & (regs - 1u));
        const uint32_t e = (at >> size) + k % n;

        p->off = e << size;
        p->bytes = 1u << size;
        p->lane = p->bytes;
        p->reg = qd + 16u * (e % regs) + ((e / regs) << size);
        p->sgn = false;
        return half < 2u;
    }

    const bool same = (w & 0x1000u) != 0u;
    const uint32_t ms = same ? size : (w >> 19) & 1u;

    p->off = k << ms;
    p->bytes = 1u << ms;
    p->lane = 1u << size;
    p->reg = qd + (k << size);
    p->sgn = (w & (1u << 28)) == 0u;
    return k < (16u >> size);
}

#endif
