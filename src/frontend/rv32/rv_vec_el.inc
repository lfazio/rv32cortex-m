/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rv_vec_el.inc - OP-V's arithmetic on elements of up to VE_BITS bits.
 *
 * rv_vec.c includes this with VE_BITS 32, and where ELEN is 64 (Zve64x)
 * once more with 64. **The rules are written once** -- which forms there
 * are, which register groups may meet, what a masked or a tail element
 * keeps -- and only the type an element is worked in changes: a build
 * with 64-bit elements computes its 8-, 16- and 32-bit ones as one
 * without them does, in one register of a 32-bit host. rv_hart_vec sends
 * an instruction to the instance that holds its widest element, so that
 * the instance for 64 bits only ever has SEW 64, or SEW 32 where a source
 * or the result is twice that; what is past VE_BITS is refused here.
 */

#define EL__(name, bits) name##_##bits
#define EL_(name, bits) EL__(name, bits)
#define EL(name) EL_(name, VE_BITS)

#if VE_BITS == 64
#define UE uint64_t
#define SE int64_t
#define VF rv_vf64
#define VF_SET_REG rv_vf64_set_reg
#define VF_SIGN UINT64_C(0x8000000000000000)
#else
#define UE uint32_t
#define SE int32_t
#define VF rv_vf32
#define VF_SET_REG rv_vf32_set_reg
#define VF_SIGN 0x80000000u
#endif

/* ------------------------------------------------------------------ */
/* Elements                                                            */
/* ------------------------------------------------------------------ */

/* Element i of the group at vr, eb bytes wide: see el_ptr. */
static UE EL(el_get)(const rv_hart_t *h, uint32_t vr, uint32_t i, uint32_t eb)
{
    const uint8_t *p = (const uint8_t *)h->v + vr * RV_VLENB + i * eb;

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if (eb == 1u) {
        return p[0];
    }
    if (eb == 2u) {
        uint16_t v;

        memcpy(&v, p, 2u);
        return v;
    }
#if VE_BITS == 64
    if (eb == 8u) {
        uint64_t v;

        memcpy(&v, p, 8u);
        return v;
    }
#endif
    uint32_t v;

    memcpy(&v, p, 4u);
    return v;
#else
    UE v = 0u;

    for (uint32_t k = eb; k-- > 0u;) {
        v = (v << 8) | p[k];
    }
    return v;
#endif
}

static void EL(el_set)(rv_hart_t *h, uint32_t vr, uint32_t i, uint32_t eb, UE v)
{
    uint8_t *p = el_ptr(h, vr, i, eb);

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if (eb == 1u) {
        p[0] = (uint8_t)v;
    } else if (eb == 2u) {
        const uint16_t w = (uint16_t)v;

        memcpy(p, &w, 2u);
#if VE_BITS == 64
    } else if (eb == 8u) {
        memcpy(p, &v, 8u);
#endif
    } else {
        const uint32_t w = (uint32_t)v;

        memcpy(p, &w, 4u);
    }
#else
    for (uint32_t k = 0u; k < eb; k++) {
        p[k] = (uint8_t)(v >> (8u * k));
    }
#endif
}

static SE EL(sx)(UE v, uint32_t bits)
{
    return (bits >= VE_BITS) ? (SE)v
                             : (SE)(v << (VE_BITS - bits)) >> (VE_BITS - bits);
}

static UE EL(smask_of)(uint32_t sew)
{
    return (sew >= VE_BITS) ? ~(UE)0u : (((UE)1u << sew) - 1u);
}

/* x[r] as an element, sign-extended where SEW is past XLEN. */
static UE EL(x_el)(const rv_hart_t *h, uint32_t r, UE sm)
{
    return (UE)(SE)(int32_t)h->x[r] & sm;
}

/* An immediate of five bits, signed, as an element. */
static UE EL(simm5)(uint32_t r1, UE sm)
{
    return (UE)(SE)((int32_t)(r1 << 27) >> 27) & sm;
}

/* v clipped to SEW's signed range; *sat set if it had to be. */
static UE EL(clip_s)(SE v, uint32_t sew, bool *sat)
{
    const SE max = (SE)(EL(smask_of)(sew) >> 1);

    if (v > max) {
        *sat = true;
        return (UE)max;
    }
    if (v < -max - 1) {
        *sat = true;
        return (UE)(-max - 1);
    }
    return (UE)v;
}

/* ------------------------------------------------------------------ */
/* Carry, fixed point, narrowing: the rest of OPIVV, OPIVX, OPIVI      */
/* ------------------------------------------------------------------ */

/*
 * vadc, vmadc, vsbc, vmsbc. vadc and vsbc take v0 as the carry and must
 * be written so (vm 0); vmadc and vmsbc take it as one when vm is 0 and
 * have none when it is 1. Every element below vl takes part, and the
 * mask forms write a bit an element.
 */
static rv_exc_t EL(carry)(rv_hart_t *h, const vop_t *o, uint32_t insn,
                          uint32_t *tval)
{
    const bool sub = o->f6 >= 0x12u;
    const bool mask_out = (o->f6 & 1u) != 0u;
    const bool vv = o->form == 1u;
    const UE sm = EL(smask_of)(o->sew);

    if ((sub && o->form == 4u) || (!mask_out && o->vm) ||
        o->vs2 % o->grp != 0u || (vv && o->r1 % o->grp != 0u)) {
        return illegal(insn, tval);
    }
    if (mask_out) {
        if (overlaps_mask(o->vd, o->vs2, vv, o->r1, o->grp)) {
            return illegal(insn, tval);
        }
    } else if (o->vd == 0u || o->vd % o->grp != 0u) {
        return illegal(insn, tval);
    }

    const UE b0 = (o->form == 2u) ? EL(x_el)(h, o->r1, sm) : EL(simm5)(o->r1, sm);

    for (uint32_t i = 0u; i < o->vl; i++) {
        const bool c = !o->vm && m_get(h, 0u, i);
        const UE a = EL(el_get)(h, o->vs2, i, o->eb);
        const UE b = vv ? EL(el_get)(h, o->r1, i, o->eb) : b0;
        const UE r = (sub ? a - b - (c ? 1u : 0u) : a + b + (c ? 1u : 0u)) & sm;

        if (mask_out) { /* the carry, or the borrow, out of SEW bits */
            const UE x = sub ? a : r;
            const UE y = sub ? b : a;

            m_set(h, o->vd, i, c ? x <= y : x < y);
        } else {
            EL(el_set)(h, o->vd, i, o->eb, r);
        }
    }
    return RV_EXC_NONE;
}

/* vsmul: (a * b) >> (SEW - 1), rounded; -1.0 squared saturates. */
static UE EL(smul)(UE a, UE b, uint32_t sew, uint32_t xrm, bool *sat)
{
    const UE min = (UE)1u << (sew - 1u);

    if (a == min && b == min) {
        *sat = true;
        return min - 1u;
    }
#if VE_BITS == 64
    uint64_t hi; /* SEW is 64 here */
    const uint64_t lo = mul128(a, b, true, true, &hi);

    return ((hi << 1) | (lo >> 63)) + rnd(lo, 63u, xrm);
#else
    const int64_t p = (int64_t)EL(sx)(a, sew) * EL(sx)(b, sew);

    return (UE)((uint64_t)(p >> (sew - 1u)) + rnd((uint64_t)p, sew - 1u, xrm));
#endif
}

/*
 * The averages: vaaddu, vaadd, vasubu, vasub. The sum or the difference
 * has SEW + 1 bits, and its half is had without the one that UE may not
 * hold: a + b is 2 * (a & b) + (a ^ b), and a - b is (a ^ b) - 2 * (~a & b),
 * whose last bit, the one lost, is a's and b's exclusive or.
 */
static UE EL(average)(uint32_t f6, UE a, UE b, uint32_t sew, uint32_t xrm)
{
    const bool sgn = (f6 & 1u) != 0u;
    const UE x = sgn ? (UE)EL(sx)(a, sew) : a;
    const UE y = sgn ? (UE)EL(sx)(b, sew) : b;
    const UE half = sgn ? (UE)((SE)(x ^ y) >> 1) : (x ^ y) >> 1;
    const UE r = (f6 <= 0x09u) ? (x & y) + half : half - (~x & y);

    return r + (UE)rnd(((uint64_t)r << 1) | ((x ^ y) & 1u), 1u, xrm);
}

/*
 * The single-width fixed-point operations: vsaddu, vsadd, vssubu,
 * vssub, vsmul, vssrl, vssra here, and OPM's averaging vaaddu, vaadd,
 * vasubu, vasub. vxsat is set by any element that saturated, and never
 * cleared.
 */
static rv_exc_t EL(fixed)(rv_hart_t *h, const vop_t *o, bool opm, uint32_t insn,
                          uint32_t *tval)
{
    const uint32_t f6 = o->f6;
    const bool vv = o->form == 1u;
    const UE sm = EL(smask_of)(o->sew);
    uint8_t forms;

    if (opm) {
        forms = 3u; /* vaaddu, vaadd, vasubu, vasub */
    } else if (f6 == 0x20u || f6 == 0x21u || f6 == 0x2Au || f6 == 0x2Bu) {
        forms = 7u;
    } else {
        forms = 3u; /* vssubu, vssub, vsmul */
    }
    if ((forms & o->form) == 0u || (!o->vm && o->vd == 0u) ||
        o->vd % o->grp != 0u || o->vs2 % o->grp != 0u ||
        (vv && o->r1 % o->grp != 0u) ||
        (!opm && f6 == 0x27u && o->sew == 64u && !RV_EXT_V)) {
        return illegal(insn, tval); /* vsmul's 128-bit product is V's alone */
    }

    const uint32_t xrm = h->vxrm;
    const bool shift = !opm && (f6 == 0x2Au || f6 == 0x2Bu);
    const UE sign = (UE)1u << (o->sew - 1u);
    const UE b0 = (o->form == 2u)            ? EL(x_el)(h, o->r1, sm)
                  : (o->form == 4u && shift) ? o->r1
                                             : EL(simm5)(o->r1, sm);
    bool sat = false;

    for (uint32_t i = 0u; i < o->vl; i++) {
        if (!active(h, o, i)) {
            continue;
        }
        const UE a = EL(el_get)(h, o->vs2, i, o->eb);
        const UE b = vv ? EL(el_get)(h, o->r1, i, o->eb) : b0;
        const uint32_t sh = (uint32_t)b & (o->sew - 1u);
        UE r;

        if (opm) {
            r = EL(average)(f6, a, b, o->sew, xrm);
        } else {
            switch (f6) {
            case 0x20u: /* vsaddu */
                r = (a + b) & sm;
                if (r < a) {
                    sat = true;
                    r = sm;
                }
                break;
            case 0x21u: /* vsadd: a sum whose sign is neither one's */
                r = a + b;
                if (((a ^ r) & (b ^ r) & sign) != 0u) {
                    sat = true;
                    r = ((a & sign) != 0u) ? sign : sign - 1u;
                }
                break;
            case 0x22u: /* vssubu */
                sat = sat || a < b;
                r = (a < b) ? 0u : a - b;
                break;
            case 0x23u: /* vssub */
                r = a - b;
                if (((a ^ b) & (a ^ r) & sign) != 0u) {
                    sat = true;
                    r = ((a & sign) != 0u) ? sign : sign - 1u;
                }
                break;
            case 0x27u: /* vsmul */
                r = EL(smul)(a, b, o->sew, xrm, &sat);
                break;
            case 0x2Au: /* vssrl */
                r = (a >> sh) + (UE)rnd(a, sh, xrm);
                break;
            default: /* 0x2B, vssra */
                r = (UE)(EL(sx)(a, o->sew) >> sh) + (UE)rnd(a, sh, xrm);
                break;
            }
        }
        EL(el_set)(h, o->vd, i, o->eb, r & sm);
    }
    if (sat) {
        h->vxsat = 1u;
    }
    return RV_EXC_NONE;
}

/*
 * vnsrl, vnsra, vnclipu, vnclip: vs2 is 2 * SEW wide in a group twice
 * LMUL, vd SEW wide, and the shift is taken modulo 2 * SEW. vd may be
 * the lowest-numbered register of vs2's group, not any other.
 */
static rv_exc_t EL(narrow)(rv_hart_t *h, const vop_t *o, uint32_t insn,
                           uint32_t *tval)
{
    const uint32_t wsew = o->sew * 2u;
    const bool vv = o->form == 1u;
    const UE sm = EL(smask_of)(o->sew);

    if (wsew > VE_BITS || !narrows(o) || (vv && o->r1 % o->grp != 0u)) {
        return illegal(insn, tval);
    }

    const uint32_t xrm = h->vxrm;
    const uint32_t b0 = (o->form == 2u) ? h->x[o->r1] : o->r1;
    bool sat = false;

    for (uint32_t i = 0u; i < o->vl; i++) {
        if (!active(h, o, i)) {
            continue;
        }
        const UE w = EL(el_get)(h, o->vs2, i, 2u * o->eb);
        const SE sw = EL(sx)(w, wsew);
        const uint32_t sh =
            (vv ? (uint32_t)EL(el_get)(h, o->r1, i, o->eb) : b0) & (wsew - 1u);
        UE r;

        /* a value rounded up has been shifted, and has room for it */
        switch (o->f6) {
        case 0x2Cu: /* vnsrl */
            r = w >> sh;
            break;
        case 0x2Du: /* vnsra */
            r = (UE)(sw >> sh);
            break;
        case 0x2Eu: /* vnclipu */
            r = (w >> sh) + (UE)rnd(w, sh, xrm);
            if (r > sm) {
                sat = true;
                r = sm;
            }
            break;
        default: /* 0x2F, vnclip */
            r = EL(clip_s)((sw >> sh) + (SE)rnd(w, sh, xrm), o->sew, &sat);
            break;
        }
        EL(el_set)(h, o->vd, i, o->eb, r & sm);
    }
    if (sat) {
        h->vxsat = 1u;
    }
    return RV_EXC_NONE;
}

/*
 * vrgather (.vv, .vx, .vi), vrgatherei16.vv, vslideup and vslidedown
 * (.vx, .vi), and OPM's vslide1up, vslide1down and vcompress. An index
 * or offset is unsigned and as wide as it comes: an index at or past
 * VLMAX reads 0, as does vslidedown past the group's end.
 */
static rv_exc_t EL(permute)(rv_hart_t *h, const vop_t *o, bool opm, uint32_t insn,
                            uint32_t *tval)
{
    const uint32_t f6 = o->f6;
    const bool vv = o->form == 1u;

    if ((!o->vm && o->vd == 0u) || o->vd % o->grp != 0u ||
        o->vs2 % o->grp != 0u) {
        return illegal(insn, tval);
    }

    if (opm && f6 == 0x17u) { /* vcompress.vm: vs1 is the selecting mask */
        uint32_t pos = 0u;

        if (!vv || !o->vm || o->vd == o->vs2 ||
            overlaps(o->vd, o->grp, o->r1, 1u)) {
            return illegal(insn, tval);
        }
        for (uint32_t i = 0u; i < o->vl; i++) {
            if (m_get(h, o->r1, i)) {
                EL(el_set)(h, o->vd, pos++, o->eb,
                           EL(el_get)(h, o->vs2, i, o->eb));
            }
        }
        return RV_EXC_NONE;
    }
    if (opm) { /* vslide1up.vx (0x0E), vslide1down.vx (0x0F) */
        const UE x = EL(x_el)(h, o->r1, EL(smask_of)(o->sew));

        if (o->form != 2u || (f6 == 0x0Eu && o->vd == o->vs2)) {
            return illegal(insn, tval);
        }
        for (uint32_t i = 0u; i < o->vl; i++) {
            if (!active(h, o, i)) {
                continue;
            }
            UE v;

            if (f6 == 0x0Eu) {
                v = (i == 0u) ? x : EL(el_get)(h, o->vs2, i - 1u, o->eb);
            } else {
                v = (i == o->vl - 1u) ? x : EL(el_get)(h, o->vs2, i + 1u, o->eb);
            }
            EL(el_set)(h, o->vd, i, o->eb, v);
        }
        return RV_EXC_NONE;
    }

    const uint32_t off = (o->form == 2u) ? h->x[o->r1] : o->r1;

    if (f6 == 0x0Cu || (f6 == 0x0Eu && vv)) { /* vrgather, vrgatherei16 */
        const bool ei16 = f6 == 0x0Eu;
        uint32_t ib = o->eb; /* bytes an index */
        uint32_t ig = o->grp; /* registers the indices take */

        if (ei16) {
            /* Indices at EEW 16: EMUL = 16 / SEW * LMUL. */
            const int32_t emul = o->lg + ((o->sew == 8u)    ? 1
                                          : (o->sew == 16u) ? 0
                                          : (o->sew == 32u) ? -1
                                                            : -2);

            if (emul < -3 || emul > 3) {
                return illegal(insn, tval);
            }
            ib = 2u;
            ig = group_of(emul);
        }
        if (o->vd == o->vs2 ||
            (vv && (o->r1 % ig != 0u || overlaps(o->vd, o->grp, o->r1, ig)))) {
            return illegal(insn, tval);
        }
        for (uint32_t i = 0u; i < o->vl; i++) {
            if (!active(h, o, i)) {
                continue;
            }
            const UE idx = vv ? EL(el_get)(h, o->r1, i, ib) : off;

            EL(el_set)(h, o->vd, i, o->eb,
                       (idx >= o->vlmax)
                           ? 0u
                           : EL(el_get)(h, o->vs2, (uint32_t)idx, o->eb));
        }
        return RV_EXC_NONE;
    }
    if (vv || (f6 == 0x0Eu && o->vd == o->vs2)) {
        return illegal(insn, tval);
    }
    if (f6 == 0x0Eu) { /* vslideup: below the offset is left alone */
        for (uint32_t i = off; i < o->vl; i++) {
            if (active(h, o, i)) {
                EL(el_set)(h, o->vd, i, o->eb,
                           EL(el_get)(h, o->vs2, i - off, o->eb));
            }
        }
    } else { /* vslidedown, which may run in place: ascending reads ahead */
        for (uint32_t i = 0u; i < o->vl; i++) {
            if (active(h, o, i)) {
                const uint64_t src = (uint64_t)i + off;

                EL(el_set)(h, o->vd, i, o->eb,
                           (src < o->vlmax)
                               ? EL(el_get)(h, o->vs2, (uint32_t)src, o->eb)
                               : 0u);
            }
        }
    }
    return RV_EXC_NONE;
}

/*
 * vwredsumu, vwredsum: vd[0] at 2 * SEW is vs1[0] at 2 * SEW plus every
 * active element of vs2, zero- or sign-extended.
 */
static rv_exc_t EL(wreduce)(rv_hart_t *h, const vop_t *o, uint32_t insn,
                            uint32_t *tval)
{
    const uint32_t wsew = o->sew * 2u;

    if (o->form != 1u || wsew > VE_BITS || o->vs2 % o->grp != 0u) {
        return illegal(insn, tval);
    }
    if (o->vl == 0u) {
        return RV_EXC_NONE;
    }
    UE acc = EL(el_get)(h, o->r1, 0u, 2u * o->eb);

    for (uint32_t i = 0u; i < o->vl; i++) {
        if (active(h, o, i)) {
            const UE e = EL(el_get)(h, o->vs2, i, o->eb);

            acc += (o->f6 == 0x31u) ? (UE)EL(sx)(e, o->sew) : e;
        }
    }
    EL(el_set)(h, o->vd, 0u, 2u * o->eb, acc & EL(smask_of)(wsew));
    return RV_EXC_NONE;
}

static rv_exc_t EL(opi_more)(rv_hart_t *h, uint32_t insn, uint32_t f3,
                             uint32_t *tval)
{
    const vop_t o = vop_of(h, insn, f3);

    switch (o.f6) {
    case 0x0Cu: /* vrgather */
    case 0x0Eu: /* vrgatherei16, vslideup */
    case 0x0Fu: /* vslidedown */
        return EL(permute)(h, &o, false, insn, tval);
    case 0x10u: /* vadc */
    case 0x11u: /* vmadc */
    case 0x12u: /* vsbc */
    case 0x13u: /* vmsbc */
        return EL(carry)(h, &o, insn, tval);
    case 0x20u: /* vsaddu */
    case 0x21u: /* vsadd */
    case 0x22u: /* vssubu */
    case 0x23u: /* vssub */
    case 0x2Au: /* vssrl */
    case 0x2Bu: /* vssra */
        return EL(fixed)(h, &o, false, insn, tval);
    case 0x27u: /* vsmul; .vi is vmv<n>r.v */
        return (o.form == 4u) ? vmvnr(h, &o, insn, tval)
                              : EL(fixed)(h, &o, false, insn, tval);
    case 0x2Cu: /* vnsrl */
    case 0x2Du: /* vnsra */
    case 0x2Eu: /* vnclipu */
    case 0x2Fu: /* vnclip */
        return EL(narrow)(h, &o, insn, tval);
    case 0x30u: /* vwredsumu */
    case 0x31u: /* vwredsum */
        return EL(wreduce)(h, &o, insn, tval);
    default:
        return illegal(insn, tval);
    }
}

/* ------------------------------------------------------------------ */
/* Integer arithmetic: OPIVV, OPIVX, OPIVI                             */
/* ------------------------------------------------------------------ */

static rv_exc_t EL(opi)(rv_hart_t *h, uint32_t insn, uint32_t f3, uint32_t *tval)
{
    const uint32_t f6 = insn >> 26;
    const bool vm = ((insn >> 25) & 1u) != 0u;
    const uint32_t vs2 = (insn >> 20) & 31u;
    const uint32_t r1 = (insn >> 15) & 31u;
    const uint32_t vd = (insn >> 7) & 31u;
    const uint32_t form = (f3 == 0u) ? 1u : (f3 == 4u) ? 2u : 4u;
    const uint32_t sew = sew_of(h->vtype);
    const uint32_t eb = sew / 8u;
    const UE sm = EL(smask_of)(sew);
    const uint32_t grp = group_of(lmul_log2(h->vtype));
    const bool cmp = f6 >= 0x18u && f6 <= 0x1Fu;
    const bool merge = f6 == 0x17u;
    const bool shift = f6 == 0x25u || f6 == 0x28u || f6 == 0x29u;

    if ((opi_forms(f6) & form) == 0u) {
        return EL(opi_more)(h, insn, f3, tval);
    }
    /*
     * Register groups aligned to LMUL; a masked operation may not write
     * v0, which holds its mask -- vmerge's selector included -- unless
     * it produces a mask, which may be a source's first register and
     * not another; vmv.v has vs2 0.
     */
    if ((!cmp && vd % grp != 0u) || vs2 % grp != 0u ||
        (form == 1u && r1 % grp != 0u) || (!vm && vd == 0u && !cmp) ||
        (merge && vm && vs2 != 0u) ||
        (cmp && overlaps_mask(vd, vs2, form == 1u, r1, grp))) {
        return illegal(insn, tval);
    }

    const UE scalar = (form == 2u)   ? EL(x_el)(h, r1, sm)
                      : (form == 4u) ? EL(simm5)(r1, sm)
                                     : 0u;

    for (uint32_t i = h->vstart; i < h->vl; i++) {
        const UE b = (form == 1u)            ? EL(el_get)(h, r1, i, eb)
                     : (shift && form == 4u) ? r1
                                             : scalar;

        if (merge) {
            const UE v = (vm || m_get(h, 0u, i)) ? b : EL(el_get)(h, vs2, i, eb);

            EL(el_set)(h, vd, i, eb, v);
            continue;
        }
        if (!vm && !m_get(h, 0u, i)) {
            continue;
        }

        const UE a = EL(el_get)(h, vs2, i, eb);
        const SE sa = EL(sx)(a, sew);
        const SE sb = EL(sx)(b, sew);
        const uint32_t sh = (uint32_t)b & (sew - 1u);
        UE r = 0u;
        bool m = false;

        switch (f6) {
        case 0x00u: r = a + b; break;
        case 0x02u: r = a - b; break;
        case 0x03u: r = b - a; break;
        case 0x04u: r = (a < b) ? a : b; break;
        case 0x05u: r = (sa < sb) ? a : b; break;
        case 0x06u: r = (a > b) ? a : b; break;
        case 0x07u: r = (sa > sb) ? a : b; break;
        case 0x09u: r = a & b; break;
        case 0x0Au: r = a | b; break;
        case 0x0Bu: r = a ^ b; break;
        case 0x18u: m = a == b; break;
        case 0x19u: m = a != b; break;
        case 0x1Au: m = a < b; break;
        case 0x1Bu: m = sa < sb; break;
        case 0x1Cu: m = a <= b; break;
        case 0x1Du: m = sa <= sb; break;
        case 0x1Eu: m = a > b; break;
        case 0x1Fu: m = sa > sb; break;
        case 0x25u: r = a << sh; break;
        case 0x28u: r = a >> sh; break;
        default: /* 0x29u */ r = (UE)(sa >> sh); break;
        }
        if (cmp) {
            m_set(h, vd, i, m);
        } else {
            EL(el_set)(h, vd, i, eb, r & sm);
        }
    }
    h->vstart = 0u;
    vs_dirty(h);
    return RV_EXC_NONE;
}

/* ------------------------------------------------------------------ */
/* Widening, extension and the rest of OPMVV and OPMVX                 */
/* ------------------------------------------------------------------ */

/*
 * vwaddu ... vwsub.w, vwmulu, vwmulsu, vwmul, vwmaccu, vwmacc,
 * vwmaccus, vwmaccsu: vd at 2 * SEW in a group twice LMUL; vs2 too for
 * the .w forms. A narrow source may overlap vd only as its
 * highest-numbered part.
 */
static rv_exc_t EL(widen)(rv_hart_t *h, const vop_t *o, uint32_t insn,
                          uint32_t *tval)
{
    const uint32_t f6 = o->f6;
    const uint32_t wsew = o->sew * 2u;
    const bool vv = o->form == 1u;
    const bool wide2 = f6 >= 0x34u && f6 <= 0x37u; /* the .w forms */

    if (f6 == 0x39u || (f6 == 0x3Eu && vv) || wsew > VE_BITS ||
        !widens(o, wide2, vv)) {
        return illegal(insn, tval);
    }

    const uint32_t web = 2u * o->eb;
    const UE wm = EL(smask_of)(wsew);
    const UE b0 = EL(x_el)(h, o->r1, EL(smask_of)(o->sew));

    for (uint32_t i = 0u; i < o->vl; i++) {
        if (!active(h, o, i)) {
            continue;
        }
        /* extended to UE, whose arithmetic is right in its low 2 * SEW bits */
        const UE ua = EL(el_get)(h, o->vs2, i, wide2 ? web : o->eb);
        const UE ub = vv ? EL(el_get)(h, o->r1, i, o->eb) : b0;
        const UE sa = (UE)EL(sx)(ua, wide2 ? wsew : o->sew);
        const UE sb = (UE)EL(sx)(ub, o->sew);
        UE r;

        switch (f6) {
        case 0x30u: case 0x34u: r = ua + ub; break; /* vwaddu */
        case 0x31u: case 0x35u: r = sa + sb; break; /* vwadd */
        case 0x32u: case 0x36u: r = ua - ub; break; /* vwsubu */
        case 0x33u: case 0x37u: r = sa - sb; break; /* vwsub */
        case 0x38u: r = ua * ub; break; /* vwmulu */
        case 0x3Au: r = sa * ub; break; /* vwmulsu: vs2 signed */
        case 0x3Bu: r = sa * sb; break; /* vwmul */
        default: {
            const UE d = EL(el_get)(h, o->vd, i, web);

            switch (f6) {
            case 0x3Cu: r = d + ua * ub; break; /* vwmaccu */
            case 0x3Du: r = d + sa * sb; break; /* vwmacc */
            case 0x3Eu: r = d + ub * sa; break; /* vwmaccus: rs1 unsigned */
            default: r = d + sb * ua; break; /* 0x3F, vwmaccsu: vs1 signed */
            }
            break;
        }
        }
        EL(el_set)(h, o->vd, i, web, r & wm);
    }
    return RV_EXC_NONE;
}

/*
 * vzext.vf2/vf4/vf8, vsext.vf2/vf4/vf8 (VXUNARY0, vs1 2-7): vs2 at
 * SEW / f in a group LMUL / f, extended to SEW.
 */
static rv_exc_t EL(extend)(rv_hart_t *h, const vop_t *o, uint32_t insn,
                           uint32_t *tval)
{
    if (o->form != 1u || o->r1 < 2u || o->r1 > 7u) {
        return illegal(insn, tval);
    }
    const uint32_t lf = 4u - (o->r1 >> 1); /* log2 f: vf8 3, vf4 2, vf2 1 */
    const bool sign = (o->r1 & 1u) != 0u;
    const uint32_t from = o->sew >> lf;
    const int32_t slg = o->lg - (int32_t)lf;

    if (from < 8u || slg < -3 || o->vd == o->vs2 || (!o->vm && o->vd == 0u) ||
        o->vd % o->grp != 0u || o->vs2 % group_of(slg) != 0u ||
        overlaps_widen(o->vd, o->grp, o->vs2, group_of(slg), slg < 0)) {
        return illegal(insn, tval);
    }
    for (uint32_t i = 0u; i < o->vl; i++) {
        if (active(h, o, i)) {
            const UE e = EL(el_get)(h, o->vs2, i, from / 8u);

            EL(el_set)(h, o->vd, i, o->eb,
                       sign ? (UE)EL(sx)(e, from) & EL(smask_of)(o->sew) : e);
        }
    }
    return RV_EXC_NONE;
}

static rv_exc_t EL(opm_more)(rv_hart_t *h, uint32_t insn, uint32_t f3,
                             uint32_t *tval)
{
    const vop_t o = vop_of(h, insn, f3);

    if (o.f6 >= 0x08u && o.f6 <= 0x0Bu) { /* vaaddu, vaadd, vasubu, vasub */
        return EL(fixed)(h, &o, true, insn, tval);
    }
    if (o.f6 == 0x0Eu || o.f6 == 0x0Fu || o.f6 == 0x17u) {
        return EL(permute)(h, &o, true, insn, tval);
    }
    if (o.f6 == 0x12u) {
        return EL(extend)(h, &o, insn, tval);
    }
    if (o.f6 >= 0x30u) {
        return EL(widen)(h, &o, insn, tval);
    }
    return illegal(insn, tval);
}

/* ------------------------------------------------------------------ */
/* OPMVV and OPMVX                                                     */
/* ------------------------------------------------------------------ */

/* The product's high half: vs2 signed or not, and the other. */
static UE EL(mul_hi)(UE a, UE b, uint32_t sew, bool sa, bool sb)
{
#if VE_BITS == 64
    uint64_t hi; /* SEW is 64 here */

    (void)sew;
    (void)mul128(a, b, sa, sb, &hi);
    return hi;
#else
    const int64_t x = sa ? (int64_t)EL(sx)(a, sew) : (int64_t)a;
    const int64_t y = sb ? (int64_t)EL(sx)(b, sew) : (int64_t)b;

    return (UE)(((uint64_t)x * (uint64_t)y) >> sew);
#endif
}

static UE EL(divide)(uint32_t f6, UE a, UE b, uint32_t sew)
{
    const SE sa = EL(sx)(a, sew);
    const SE sb = EL(sx)(b, sew);
    const SE min = EL(sx)((UE)1u << (sew - 1u), sew);

    switch (f6) {
    case 0x20u: /* vdivu */
        return (b == 0u) ? EL(smask_of)(sew) : a / b;
    case 0x21u: /* vdiv */
        if (b == 0u) {
            return EL(smask_of)(sew);
        }
        if (sa == min && sb == -1) {
            return a; /* overflow: the dividend */
        }
        return (UE)(sa / sb);
    case 0x22u: /* vremu */
        return (b == 0u) ? a : a % b;
    default: /* 0x23u, vrem */
        if (b == 0u) {
            return a;
        }
        if (sa == min && sb == -1) {
            return 0u;
        }
        return (UE)(sa % sb);
    }
}

static rv_exc_t EL(opm)(rv_hart_t *h, uint32_t insn, uint32_t f3, uint32_t *tval)
{
    const uint32_t f6 = insn >> 26;
    const bool vm = ((insn >> 25) & 1u) != 0u;
    const uint32_t vs2 = (insn >> 20) & 31u;
    const uint32_t r1 = (insn >> 15) & 31u;
    const uint32_t vd = (insn >> 7) & 31u;
    const bool vv = (f3 == 2u);
    const uint32_t sew = sew_of(h->vtype);
    const uint32_t eb = sew / 8u;
    const UE sm = EL(smask_of)(sew);
    const uint32_t grp = group_of(lmul_log2(h->vtype));
    const uint32_t vl = h->vl;

    /* --- the scalar moves and the mask counts (VWXUNARY0, VRXUNARY0) */
    if (f6 == 0x10u) {
        if (vv && r1 == 0x00u && vm) { /* vmv.x.s: element 0, whatever vl,
                                        * and of a wider one its low word */
            xset(h, vd, (uint32_t)EL(sx)(EL(el_get)(h, vs2, 0u, eb), sew));
            h->vstart = 0u;
            return RV_EXC_NONE;
        }
        if (vv && (r1 == 0x10u || r1 == 0x11u)) { /* vcpop.m, vfirst.m */
            uint32_t n = 0u;
            uint32_t first = UINT32_MAX;

            if (h->vstart != 0u) {
                return illegal(insn, tval);
            }
            for (uint32_t i = 0u; i < vl; i++) {
                if ((vm || m_get(h, 0u, i)) && m_get(h, vs2, i)) {
                    n++;
                    if (first == UINT32_MAX) {
                        first = i;
                    }
                }
            }
            xset(h, vd, (r1 == 0x10u) ? n : first);
            return RV_EXC_NONE;
        }
        if (!vv && vs2 == 0u && vm) { /* vmv.s.x */
            if (vl > 0u && h->vstart < vl) {
                EL(el_set)(h, vd, 0u, eb, EL(x_el)(h, r1, sm));
            }
            h->vstart = 0u;
            vs_dirty(h);
            return RV_EXC_NONE;
        }
        return illegal(insn, tval);
    }

    /* --- vmsbf, vmsof, vmsif, viota, vid (VMUNARY0) ----------------- */
    if (f6 == 0x14u && vv) {
        if (r1 == 0x11u) { /* vid.v */
            if (vs2 != 0u || vd % grp != 0u || (!vm && vd == 0u)) {
                return illegal(insn, tval);
            }
            for (uint32_t i = h->vstart; i < vl; i++) {
                if (vm || m_get(h, 0u, i)) {
                    EL(el_set)(h, vd, i, eb, i & sm);
                }
            }
        } else if (r1 == 0x10u) { /* viota.m */
            uint32_t n = 0u;

            if (h->vstart != 0u || vd % grp != 0u || (!vm && vd == 0u) ||
                overlaps(vd, grp, vs2, 1u)) {
                return illegal(insn, tval);
            }
            for (uint32_t i = 0u; i < vl; i++) {
                if (vm || m_get(h, 0u, i)) {
                    EL(el_set)(h, vd, i, eb, n & sm);
                    n += m_get(h, vs2, i) ? 1u : 0u;
                }
            }
        } else if (r1 >= 1u && r1 <= 3u) { /* vmsbf, vmsof, vmsif */
            bool seen = false;

            if (h->vstart != 0u || vd == vs2 || (!vm && vd == 0u)) {
                return illegal(insn, tval);
            }
            for (uint32_t i = 0u; i < vl; i++) {
                if (!vm && !m_get(h, 0u, i)) {
                    continue;
                }
                const bool s = m_get(h, vs2, i);
                bool r;

                if (r1 == 1u) {
                    r = !seen && !s; /* before the first */
                } else if (r1 == 2u) {
                    r = !seen && s; /* only the first */
                } else {
                    r = !seen; /* up to and including it */
                }
                seen = seen || s;
                m_set(h, vd, i, r);
            }
        } else {
            return illegal(insn, tval);
        }
        h->vstart = 0u;
        vs_dirty(h);
        return RV_EXC_NONE;
    }

    /* --- mask logical: vl bits, unmasked ---------------------------- */
    if (f6 >= 0x18u && f6 <= 0x1Fu && vv) {
        if (!vm) {
            return illegal(insn, tval);
        }
        for (uint32_t i = h->vstart; i < vl; i++) {
            const bool a = m_get(h, vs2, i);
            const bool b = m_get(h, r1, i);
            bool r;

            switch (f6) {
            case 0x18u: r = a && !b; break; /* vmandn */
            case 0x19u: r = a && b; break; /* vmand */
            case 0x1Au: r = a || b; break; /* vmor */
            case 0x1Bu: r = a != b; break; /* vmxor */
            case 0x1Cu: r = a || !b; break; /* vmorn */
            case 0x1Du: r = !(a && b); break; /* vmnand */
            case 0x1Eu: r = !(a || b); break; /* vmnor */
            default: r = a == b; break; /* vmxnor */
            }
            m_set(h, vd, i, r);
        }
        h->vstart = 0u;
        vs_dirty(h);
        return RV_EXC_NONE;
    }

    /* --- single-width reductions ------------------------------------ */
    if (f6 <= 0x07u && vv) {
        if (h->vstart != 0u || vs2 % grp != 0u) {
            return illegal(insn, tval);
        }
        if (vl == 0u) {
            return RV_EXC_NONE;
        }
        UE acc = EL(el_get)(h, r1, 0u, eb);

        for (uint32_t i = 0u; i < vl; i++) {
            if (!vm && !m_get(h, 0u, i)) {
                continue;
            }
            const UE e = EL(el_get)(h, vs2, i, eb);

            switch (f6) {
            case 0x00u: acc = (acc + e) & sm; break; /* vredsum */
            case 0x01u: acc &= e; break; /* vredand */
            case 0x02u: acc |= e; break; /* vredor */
            case 0x03u: acc ^= e; break; /* vredxor */
            case 0x04u: acc = (e < acc) ? e : acc; break; /* vredminu */
            case 0x05u: acc = (EL(sx)(e, sew) < EL(sx)(acc, sew)) ? e : acc; break;
            case 0x06u: acc = (e > acc) ? e : acc; break; /* vredmaxu */
            default: acc = (EL(sx)(e, sew) > EL(sx)(acc, sew)) ? e : acc; break;
            }
        }
        EL(el_set)(h, vd, 0u, eb, acc);
        vs_dirty(h);
        return RV_EXC_NONE;
    }

    /* --- multiply, divide, multiply-add: .vv and .vx ---------------- */
    const bool muldiv = f6 >= 0x20u && f6 <= 0x27u;
    const bool fma = f6 == 0x29u || f6 == 0x2Bu || f6 == 0x2Du || f6 == 0x2Fu;

    if (!muldiv && !fma) {
        return EL(opm_more)(h, insn, f3, tval);
    }
    if (vd % grp != 0u || vs2 % grp != 0u || (vv && r1 % grp != 0u) ||
        (!vm && vd == 0u)) {
        return illegal(insn, tval);
    }
    if (!RV_EXT_V && sew == 64u && (f6 == 0x24u || f6 == 0x26u || f6 == 0x27u)) {
        return illegal(insn, tval); /* a 128-bit product's high half: V's alone */
    }
    for (uint32_t i = h->vstart; i < vl; i++) {
        if (!vm && !m_get(h, 0u, i)) {
            continue;
        }
        const UE a = EL(el_get)(h, vs2, i, eb);
        const UE b = vv ? EL(el_get)(h, r1, i, eb) : EL(x_el)(h, r1, sm);
        UE r;

        switch (f6) {
        case 0x24u: r = EL(mul_hi)(a, b, sew, false, false); break; /* vmulhu */
        case 0x25u: r = a * b; break; /* vmul */
        case 0x26u: r = EL(mul_hi)(a, b, sew, true, false); break; /* vmulhsu */
        case 0x27u: r = EL(mul_hi)(a, b, sew, true, true); break; /* vmulh */
        case 0x29u: r = b * EL(el_get)(h, vd, i, eb) + a; break; /* vmadd */
        case 0x2Bu: r = a - b * EL(el_get)(h, vd, i, eb); break; /* vnmsub */
        case 0x2Du: r = b * a + EL(el_get)(h, vd, i, eb); break; /* vmacc */
        case 0x2Fu: r = EL(el_get)(h, vd, i, eb) - b * a; break; /* vnmsac */
        default: r = EL(divide)(f6, a, b, sew); break;
        }
        EL(el_set)(h, vd, i, eb, r & sm);
    }
    h->vstart = 0u;
    vs_dirty(h);
    return RV_EXC_NONE;
}

#if (VE_BITS == 32 && RV_EXT_ZVE32F) || (VE_BITS == 64 && RV_EXT_ZVE64D)
/* ------------------------------------------------------------------ */
/* Floating point: OPFVV and OPFVF on elements of VE_BITS              */
/* ------------------------------------------------------------------ */

/*
 * Everything but the conversions and the widening forms, SEW being
 * VE_BITS: rv_vec.c's opf has asked about FS, frm and that, and takes the
 * flags. `scalar` is f[rs1] where the form has one.
 */
static rv_exc_t EL(opf)(rv_hart_t *h, const vop_t *o, UE scalar, uint32_t frm,
                        uint32_t *flags, uint32_t insn, uint32_t *tval)
{
    const uint32_t f6 = o->f6;
    const bool vv = o->form == 1u;
    const uint32_t eb = VE_BITS / 8u;

    if (f6 == 0x10u) { /* VWFUNARY0, VRFUNARY0 */
        if (vv && o->r1 == 0u && o->vm) { /* vfmv.f.s: element 0, whatever vl */
            VF_SET_REG(h, o->vd, EL(el_get)(h, o->vs2, 0u, eb));
            return RV_EXC_NONE;
        }
        if (!vv && o->vs2 == 0u && o->vm) { /* vfmv.s.f */
            if (o->vl > 0u && h->vstart < o->vl) {
                EL(el_set)(h, o->vd, 0u, eb, scalar);
            }
            return RV_EXC_NONE;
        }
        return illegal(insn, tval);
    }

    /* --- the reductions (vfredusum, vfredosum, vfredmin, vfredmax) --- */
    if (f6 <= 0x07u && (f6 & 1u) != 0u) {
        if (!vv || o->vs2 % o->grp != 0u) {
            return illegal(insn, tval);
        }
        if (o->vl == 0u) {
            return RV_EXC_NONE;
        }
        UE acc = EL(el_get)(h, o->r1, 0u, eb);

        for (uint32_t i = 0u; i < o->vl; i++) {
            if (!active(h, o, i)) {
                continue;
            }
            const UE e = EL(el_get)(h, o->vs2, i, eb);

            switch (f6) {
            case 0x05u: acc = VF(RV_VF_MIN, acc, e, 0u, frm, flags); break;
            case 0x07u: acc = VF(RV_VF_MAX, acc, e, 0u, frm, flags); break;
            default: acc = VF(RV_VF_ADD, acc, e, 0u, frm, flags); break;
            }
        }
        EL(el_set)(h, o->vd, 0u, eb, acc);
        return RV_EXC_NONE;
    }

    /* --- vfslide1up.vf, vfslide1down.vf ------------------------------ */
    if (f6 == 0x0Eu || f6 == 0x0Fu) {
        if (vv || o->vd % o->grp != 0u || o->vs2 % o->grp != 0u ||
            (!o->vm && o->vd == 0u) ||
            (f6 == 0x0Eu && overlaps(o->vd, o->grp, o->vs2, o->grp))) {
            return illegal(insn, tval);
        }
        for (uint32_t i = h->vstart; i < o->vl; i++) {
            if (!active(h, o, i)) {
                continue;
            }
            UE v;

            if (f6 == 0x0Eu) {
                v = (i == 0u) ? scalar : EL(el_get)(h, o->vs2, i - 1u, eb);
            } else {
                v = (i == o->vl - 1u) ? scalar : EL(el_get)(h, o->vs2, i + 1u, eb);
            }
            EL(el_set)(h, o->vd, i, eb, v);
        }
        return RV_EXC_NONE;
    }

    /* --- vfmerge.vfm, vfmv.v.f --------------------------------------- */
    if (f6 == 0x17u) {
        if (vv || o->vd % o->grp != 0u || o->vs2 % o->grp != 0u ||
            (!o->vm && o->vd == 0u) || (o->vm && o->vs2 != 0u)) {
            return illegal(insn, tval);
        }
        for (uint32_t i = h->vstart; i < o->vl; i++) {
            EL(el_set)(h, o->vd, i, eb,
                       (o->vm || m_get(h, 0u, i)) ? scalar
                                                  : EL(el_get)(h, o->vs2, i, eb));
        }
        return RV_EXC_NONE;
    }

    /* --- the compares into a mask ------------------------------------ */
    if (f6 == 0x18u || f6 == 0x19u || f6 == 0x1Bu || f6 == 0x1Cu ||
        f6 == 0x1Du || f6 == 0x1Fu) {
        if ((vv && (f6 == 0x1Du || f6 == 0x1Fu)) || o->vs2 % o->grp != 0u ||
            (vv && o->r1 % o->grp != 0u) ||
            overlaps_mask(o->vd, o->vs2, vv, o->r1, o->grp)) {
            return illegal(insn, tval);
        }
        for (uint32_t i = h->vstart; i < o->vl; i++) {
            if (!active(h, o, i)) {
                continue;
            }
            const UE a = EL(el_get)(h, o->vs2, i, eb);
            const UE b = vv ? EL(el_get)(h, o->r1, i, eb) : scalar;
            bool r;

            switch (f6) {
            case 0x18u: r = VF(RV_VF_EQ, a, b, 0u, frm, flags) != 0u; break;
            case 0x19u: r = VF(RV_VF_LE, a, b, 0u, frm, flags) != 0u; break;
            case 0x1Bu: r = VF(RV_VF_LT, a, b, 0u, frm, flags) != 0u; break;
            case 0x1Cu: r = VF(RV_VF_EQ, a, b, 0u, frm, flags) == 0u; break;
            case 0x1Du: r = VF(RV_VF_LT, b, a, 0u, frm, flags) != 0u; break; /* vmfgt */
            default: r = VF(RV_VF_LE, b, a, 0u, frm, flags) != 0u; break;    /* vmfge */
            }
            m_set(h, o->vd, i, r);
        }
        return RV_EXC_NONE;
    }

    /* --- single-width arithmetic ------------------------------------- */
    const bool unary = f6 == 0x13u;

    switch (f6) {
    case 0x00u: case 0x02u: case 0x04u: case 0x06u: /* add, sub, min, max */
    case 0x08u: case 0x09u: case 0x0Au:             /* the sign injections */
    case 0x20u: case 0x24u:                         /* div, mul */
    case 0x28u: case 0x29u: case 0x2Au: case 0x2Bu: /* the multiply-adds */
    case 0x2Cu: case 0x2Du: case 0x2Eu: case 0x2Fu:
        break;
    case 0x21u: case 0x27u: /* vfrdiv, vfrsub: .vf only */
        if (vv) {
            return illegal(insn, tval);
        }
        break;
    case 0x13u: /* VFUNARY1: sqrt, rsqrt7, rec7, class */
        if (!vv || (o->r1 != 0x00u && o->r1 != 0x04u && o->r1 != 0x05u &&
                    o->r1 != 0x10u)) {
            return illegal(insn, tval);
        }
        break;
    default:
        return illegal(insn, tval);
    }
    if (o->vd % o->grp != 0u || o->vs2 % o->grp != 0u ||
        (vv && !unary && o->r1 % o->grp != 0u) || (!o->vm && o->vd == 0u)) {
        return illegal(insn, tval);
    }
    for (uint32_t i = h->vstart; i < o->vl; i++) {
        if (!active(h, o, i)) {
            continue;
        }
        const UE a = EL(el_get)(h, o->vs2, i, eb);
        const UE b = vv ? EL(el_get)(h, o->r1, i, eb) : scalar;
        const UE d = EL(el_get)(h, o->vd, i, eb);
        const UE ng = VF_SIGN;
        UE r;

        switch (f6) {
        case 0x00u: r = VF(RV_VF_ADD, a, b, 0u, frm, flags); break;
        case 0x02u: r = VF(RV_VF_SUB, a, b, 0u, frm, flags); break;
        case 0x27u: r = VF(RV_VF_SUB, b, a, 0u, frm, flags); break; /* vfrsub */
        case 0x04u: r = VF(RV_VF_MIN, a, b, 0u, frm, flags); break;
        case 0x06u: r = VF(RV_VF_MAX, a, b, 0u, frm, flags); break;
        case 0x08u: r = (a & ~ng) | (b & ng); break;  /* vfsgnj */
        case 0x09u: r = (a & ~ng) | (~b & ng); break; /* vfsgnjn */
        case 0x0Au: r = a ^ (b & ng); break;          /* vfsgnjx */
        case 0x20u: r = VF(RV_VF_DIV, a, b, 0u, frm, flags); break;
        case 0x21u: r = VF(RV_VF_DIV, b, a, 0u, frm, flags); break; /* vfrdiv */
        case 0x24u: r = VF(RV_VF_MUL, a, b, 0u, frm, flags); break;
        /* vd = +-(vs1 * vd) +- vs2 */
        case 0x28u: r = VF(RV_VF_FMA, b, d, a, frm, flags); break;           /* vfmadd */
        case 0x29u: r = VF(RV_VF_FMA, b ^ ng, d, a ^ ng, frm, flags); break; /* vfnmadd */
        case 0x2Au: r = VF(RV_VF_FMA, b, d, a ^ ng, frm, flags); break;      /* vfmsub */
        case 0x2Bu: r = VF(RV_VF_FMA, b ^ ng, d, a, frm, flags); break;      /* vfnmsub */
        /* vd = +-(vs1 * vs2) +- vd */
        case 0x2Cu: r = VF(RV_VF_FMA, b, a, d, frm, flags); break;           /* vfmacc */
        case 0x2Du: r = VF(RV_VF_FMA, b ^ ng, a, d ^ ng, frm, flags); break; /* vfnmacc */
        case 0x2Eu: r = VF(RV_VF_FMA, b, a, d ^ ng, frm, flags); break;      /* vfmsac */
        case 0x2Fu: r = VF(RV_VF_FMA, b ^ ng, a, d, frm, flags); break;      /* vfnmsac */
        default: /* 0x13u, VFUNARY1 */
            switch (o->r1) {
            case 0x00u: r = VF(RV_VF_SQRT, a, 0u, 0u, frm, flags); break;
            case 0x04u: r = VF(RV_VF_RSQRT7, a, 0u, 0u, frm, flags); break;
            case 0x05u: r = VF(RV_VF_REC7, a, 0u, 0u, frm, flags); break;
            default: r = VF(RV_VF_CLASS, a, 0u, 0u, frm, flags); break;
            }
            break;
        }
        EL(el_set)(h, o->vd, i, eb, r);
    }
    return RV_EXC_NONE;
}
#endif

#undef VF_SIGN
#undef VF_SET_REG
#undef VF
#undef SE
#undef UE
#undef EL
#undef EL_
#undef EL__
