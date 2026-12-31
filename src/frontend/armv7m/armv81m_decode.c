/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv81m_decode.c - which MVE instruction a word is.
 *
 * The table scripts/mve-table.py writes, those of its rows that five bits
 * of the word leave looked through in order, and what of an encoding a mask
 * and a value cannot say. On its own, for the disassembler's sake: it needs
 * no core.
 */

#include "armv81m.h"

/* ------------------------------------------------------------------ */
/* The table                                                           */
/* ------------------------------------------------------------------ */

enum {
    SZ_B,
    SZ_H,
    SZ_W,
    SZ_Z20,
    SZ_Z18,
    SZ_Z7,
    SZ_F20,
    SZ_F28,
    SZ_S20,
    SZ_S28,
    SZ_S16,
    SZ_S9,
    SZ_P,
    SZ_SH,
    SZ_SN,
    SZ_SL
};

/* Where a general register is that sp and pc may not be. */
enum { CORE_0, CORE_M, CORE_D, CORE_N, CORE_MN, CORE_K, CORE_G, CORE_B };

static const mve_row_t k_rows[] = {
#if ARMV7M_ENABLE_DISASM
#define MVE_ROW(m, v, o, s, c, f, t) {m, v, (uint16_t)(f), MVE_##o, s, c, t},
#else
#define MVE_ROW(m, v, o, s, c, f, t) {m, v, (uint16_t)(f), MVE_##o, s, c},
#endif
#include "armv81m_mve.inc"
#undef MVE_ROW
};

#define MVE_KEYS
#include "armv81m_mve.inc"
#undef MVE_KEYS

#define NROWS (sizeof k_rows / sizeof k_rows[0])
#define RESERVED 4u

static inline uint32_t bit(uint32_t w, uint32_t n)
{
    return (w >> n) & 1u;
}

/* log2 of the lane's bytes, or RESERVED. */
static uint32_t lane_of(const mve_row_t *r, uint32_t w)
{
    uint32_t z;

    switch (r->size) {
    case SZ_B:
    case SZ_H:
    case SZ_W:
        return r->size;
    case SZ_Z20:
        z = (w >> 20) & 3u;
        break;
    case SZ_Z18:
        z = (w >> 18) & 3u;
        break;
    case SZ_Z7:
        z = (w >> 7) & 3u;
        break;
    case SZ_F20:
        return 2u - bit(w, 20);
    case SZ_F28:
        return 2u - bit(w, 28);
    case SZ_S20:
        return 1u + bit(w, 20);
    case SZ_S28:
        return 1u + bit(w, 28);
    case SZ_S16:
        return 1u + bit(w, 16);
    case SZ_S9:
        return 1u + bit(w, 9);
    case SZ_P:
        return bit(w, 28);
    case SZ_SH:
        return bit(w, 21) ? 2u : bit(w, 20) ? 1u : bit(w, 19) ? 0u : RESERVED;
    default: /* SZ_SN, SZ_SL: the narrower lane */
        return bit(w, 20) ? 1u : bit(w, 19) ? 0u : RESERVED;
    }
    return (r->flags & (F_N0 << z)) != 0u ? RESERVED : z;
}

/* What the mask and value of a row cannot say. mve-table.py's matches()
 * is this, and test_mve_decode holds the two together. */
static bool row_takes(const mve_row_t *r, uint32_t w, uint32_t lane)
{
    const uint32_t f = r->flags;

    if ((f & (F_RD | F_RN | F_PW | F_UX | F_LN | F_SG)) != 0u) {
        const bool u = bit(w, 28) != 0u;

        if (((f & F_RD) != 0u && (w & 15u) == 13u) ||
            ((f & F_RN) != 0u && ((w >> 16) & 15u) == 15u) ||
            ((f & F_PW) != 0u && !bit(w, 24) && !bit(w, 21)) ||
            ((f & F_UX) != 0u && u && bit(w, 12))) {
            return false;
        }
        if ((f & F_LN) != 0u && !bit(w, 22) && !bit(w, 5) &&
            (bit(w, 6) || (r->op == MVE_VMOVQG && bit(w, 23)))) {
            return false; /* x0x10, and an unsigned word */
        }
        if ((f & F_SG) != 0u && !u &&
            (r->op == MVE_VLDRD || (f & F_WW) != 0u ||
             lane == ((f & F_WH) != 0u ? 1u : 0u))) {
            return false;
        }
    }
    if (r->op == MVE_VCVTFX && !bit(w, 9) && !bit(w, 20)) {
        return false; /* more fraction than a halfword has bits */
    }
    if (r->op == MVE_VDUP && bit(w, 22) && bit(w, 5)) {
        return false;
    }
    return true;
}

/*
 * What the manual leaves CONSTRAINED UNPREDICTABLE and a Cortex-M55 says
 * is UNDEFINED, asked of an STM32N6's (tests/armv7m-diff/mvegen.py): a
 * destination that is a source still to be read, a list of registers past
 * q7, an offset of bytes scaled, the scalar compares with a condition the
 * vector ones do not have, and sp and pc as anything but the base of an
 * address -- pc not there either, nor sp where it would be written back.
 */
static bool sp_or_pc(const mve_row_t *r, uint32_t w)
{
    const uint32_t m = (w & 15u) | 2u;
    const uint32_t d = ((w >> 12) & 15u) | 2u;
    const uint32_t n = ((w >> 16) & 15u) | 2u;

    switch (r->core) {
    case CORE_M:
        return m == 15u;
    case CORE_D:
        return d == 15u;
    case CORE_N:
        return n == 15u;
    case CORE_MN:
        return m == 15u || n == 15u;
    case CORE_K:
        return (w & 12u) == 12u;
    case CORE_G:
        return ((w >> 20) & 6u) == 6u;
    case CORE_B:
        return n == 15u && (bit(w, 17) || bit(w, 21));
    default:
        return false;
    }
}

static bool m55_refuses(const mve_row_t *r, uint32_t w, uint32_t lane)
{
    const uint32_t d = (w >> 13) & 7u;
    const uint32_t n = (w >> 17) & 7u;
    const uint32_t m = (w >> 1) & 7u;
    const bool sc = (r->flags & F_SC) != 0u;

    if (sp_or_pc(r, w)) {
        return true;
    }
    switch (r->op) {
    case MVE_VCMP: /* where pc is a zero, and sp is nothing */
        return sc && (w & 15u) == 13u;
    case MVE_VCMPF:
        return sc && ((w & 15u) == 13u || (!bit(w, 12) && bit(w, 5)));
    case MVE_VLDRG:
    case MVE_VSTRG:
    case MVE_VLDRD:
    case MVE_VSTRD:
        if (((r->flags & F_WB) != 0u && bit(w, 0)) ||
            ((w >> 16) & 15u) == 15u) {
            return true;
        }
        return (r->op == MVE_VLDRG || r->op == MVE_VLDRD) && d == m;
    case MVE_VLDRVW:
    case MVE_VLDRVD:
        return d == n;
    case MVE_VLD2:
    case MVE_VST2:
        return d > 6u;
    case MVE_VLD4:
    case MVE_VST4:
        return d > 4u;
    case MVE_VREV64:
        return d == m;
    case MVE_VMOVRR:
        return (w & 15u) == ((w >> 16) & 15u);
    case MVE_VCADD:
    case MVE_VHCADD:
    case MVE_VCADDF:
        return lane == 2u && d == m;
    case MVE_VCMLA:
    case MVE_VCMUL:
    case MVE_VMULL:
    case MVE_VQDMULL:
        return lane == 2u && (d == n || (!sc && d == m));
    default:
        return false;
    }
}

/*
 * The should-be bits of ARMv8-M's own instructions, from an STM32N6's
 * answers to tests/armv7m-diff/forms.py: every one the Cortex-M33 ignores,
 * and these four, which it refuses.
 */
bool armv81m_canonical(uint16_t *pw0, uint16_t *pw1)
{
    const uint16_t w0 = *pw0;
    const uint16_t w1 = *pw1;

    if ((w0 & 0xFB00u) == 0xF300u && (w1 & 0x8000u) == 0u) {
        *pw0 = (uint16_t)(w0 & ~0x0400u); /* bitfields and saturations */
        *pw1 = (uint16_t)(w1 & ~0x0020u);
    } else if ((w0 & 0xFF80u) == 0xF380u && (w1 & 0xD000u) == 0x8000u) {
        *pw1 = (uint16_t)(w1 & ~0x2000u); /* the system instructions */
    } else if ((w0 & 0xFE00u) == 0xEA00u && (w0 & 0x01E0u) != 0x0040u) {
        *pw1 = (uint16_t)(w1 & ~0x8000u); /* a shifted register; not ORR */
    } else if ((w0 & 0xFF80u) == 0xFA00u && (w1 & 0xF080u) == 0xF080u) {
        *pw1 = (uint16_t)(w1 & ~0x0040u); /* the extends */
    }
    return armv8m_canonical(pw0, pw1) || *pw0 != w0 || *pw1 != w1;
}

static mve_insn_t decode_slow(uint32_t w)
{
    mve_insn_t d = {NULL, 0u, false};

    const uint32_t key = MVE_KEY(w);

    for (uint32_t i = k_first[key]; i < k_first[key + 1u]; i++) {
        const mve_row_t *const r = &k_rows[k_order[i]];

        if ((w & r->mask) == r->value) {
            const uint32_t lane = lane_of(r, w);

            if (lane != RESERVED && row_takes(r, w, lane)) {
                d.row = r;
                d.lane = lane;
                d.refused = m55_refuses(r, w, lane);
                break;
            }
        }
    }
    return d;
}

uint32_t armv81m_mve_index(const mve_row_t *row)
{
    return (uint32_t)(row - k_rows);
}

const mve_row_t *armv81m_mve_row(uint32_t i)
{
    return &k_rows[i];
}
_Static_assert(NROWS <= 256u, "a row's number is a byte to a7_ir_mve");

uint32_t armv81m_mve_count(void)
{
    return NROWS;
}

/*
 * Rows are looked at once an instruction word, and then it is remembered:
 * what a word is depends on nothing else. The word is the key, so one
 * table serves every core, and a thread has its own.
 */
#ifndef ARMV81M_DECODE_CACHE
#if defined(__arm__)
#define ARMV81M_DECODE_CACHE 64u
#else
#define ARMV81M_DECODE_CACHE 1024u
#endif
#endif

mve_insn_t armv81m_mve_decode(uint32_t w)
{
    static EMU_PER_CORE struct {
        uint32_t word; /* 0 is no MVE instruction: an empty slot */
        mve_insn_t d;
    } g_seen[ARMV81M_DECODE_CACHE];
    const uint32_t i =
        (w * 0x9E3779B1u) >> 16 & (ARMV81M_DECODE_CACHE - 1u);

    if (g_seen[i].word != w || w == 0u) {
        g_seen[i].d = decode_slow(w);
        g_seen[i].word = w;
    }
    return g_seen[i].d;
}
