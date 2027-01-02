/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vfp_shape.h - what there is to know of a VFP data-processing instruction before it
 * is run as it is (EMU_IR_NATIVE): its registers, and whether this unit has it. Words
 * as ARMv7-M has them, the first halfword above. tests/unit/test_vfp_shape.c asks it
 * on a host, of units that no board here has too.
 */
#ifndef VFP_SHAPE_H
#define VFP_SHAPE_H

#include <stdbool.h>
#include <stdint.h>

/* Of a VFP data-processing instruction: which of its three registers it reads,
 * whether it writes the first, and which are doubles. */
typedef struct {
    bool d, n, m;
    bool wd;
    bool dd, nd, md;
} vfp_shape_t;

static inline vfp_shape_t vfp_shape(uint32_t w)
{
    const bool dbl = ((w >> 8) & 3u) == 3u;
    const uint32_t o1 = ((w >> 21) & 4u) | ((w >> 20) & 3u);
    const bool t = ((w >> 28) & 1u) != 0u;
    vfp_shape_t s = {.m = true, .wd = true, .dd = dbl, .nd = dbl, .md = dbl};

    if (o1 != 7u) {
        s.n = true;
        s.d = !t && (o1 < 2u || o1 > 4u); /* the accumulating ones */
        return s;
    }
    if (t) { /* VRINTA..M, VCVTA..M */
        s.dd = dbl && ((w >> 16) & 15u) < 12u;
        return s;
    }
    switch ((w >> 16) & 15u) {
    case 2u: /* from a half */
    case 8u: /* from an integer */
        s.md = false;
        break;
    case 3u: /* to a half, the other one kept */
        s.d = true;
        s.dd = false;
        break;
    case 4u: /* VCMP */
        s.d = true;
        s.wd = false;
        break;
    case 5u: /* ...with zero */
        s.d = true;
        s.m = false;
        s.wd = false;
        break;
    case 7u:
        if (((w >> 6) & 3u) == 3u) { /* between a single and a double */
            s.dd = !dbl;
        }
        break;
    case 10u:
    case 11u:
    case 14u:
    case 15u: /* fixed point, in place: Vm is its fraction */
        s.d = true;
        s.m = false;
        break;
    case 12u:
    case 13u: /* to an integer */
        s.dd = false;
        break;
    default:
        break;
    }
    return s;
}

/* Has a unit whose MVFR0 to MVFR2 are `fr` the instruction? */
static inline bool vfp_has(const uint32_t fr[3], uint32_t w)
{
    const uint32_t cp = (w >> 8) & 3u;
    const uint32_t opc2 = (w >> 16) & 15u;
    const bool one = ((w >> 20) & 0xBu) == 0xBu;
    const bool t = ((w >> 28) & 1u) != 0u;
    const bool dbl = ((fr[0] >> 8) & 15u) >= 2u;
    const uint32_t hp = (fr[1] >> 24) & 15u;

    if ((cp == 3u && !dbl) || cp == 0u ||
        (cp == 1u && ((fr[1] >> 20) & 15u) == 0u)) {
        return false;
    }
    if (t || (one && (opc2 == 6u || (opc2 == 7u && (w & 0x80u) == 0u)))) {
        return ((fr[2] >> 4) & 15u) >= 4u; /* VMAXNM, VRINT, VCVTA: FPv5's */
    }
    if (one && opc2 == 7u) {
        return dbl;
    }
    if (one && opc2 >= 10u && (opc2 & 6u) != 4u && (w & 0x80u) == 0u &&
        (((w & 15u) << 1) | ((w >> 5) & 1u)) > 16u) {
        return false; /* more bits of fraction than the 16 there are: no answer */
    }
    if (one && (opc2 == 2u || opc2 == 3u)) {
        return hp >= (cp == 3u ? 2u : 1u);
    }
    return true;
}

#endif /* VFP_SHAPE_H */
