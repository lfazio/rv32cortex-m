/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ppc_spe2.c - what SPE 2.1 adds to SPE 1.1 (ppc_spe.c): the byte and
 * halfword lanes, the dot products, the permutations and packs, and the
 * modify forms of the loads and stores, some 780 instructions.
 *
 * Chapter 6 of the e200z760n3's manual (docs/ppc/, "e200z7 Core
 * Reference Manual, Rev. 2") says which there are and how the addresses
 * go; what each computes is in the interface manual alone
 * (docs/nxp/SPE2PIM.pdf, "PIM" below). Neither part has run any of it
 * here.
 *
 * Seven hundred functions would be a hundred kilobytes, and seven
 * hundred cases as many chances to slip, so an instruction is a row:
 * its encoding, one of the families below, and that family's parameters
 * (ppc_spe2.def). A family is written from the prose of its pages, and
 * tests/ppc-check/spe2.py holds every row to the pages' pseudo-code,
 * which it executes: what the two share is the book, whose own mistakes
 * are listed with what shows each (spe2pim.py, ERRATA).
 *
 * Bits and lanes are numbered as the manual does, 0 the most
 * significant; OVH is for what overflows in the upper word and OV for
 * the lower, or for a doubleword.
 */

#include "ppc/ppc_cpu.h"
#include "ppc/ppc_decode.h"
#include "ppc/ppc_spe2.h"

#include "emu/emu_bus.h"

#if PPC_SPE2

/* ------------------------------------------------------------------ */
/* The rows                                                            */
/* ------------------------------------------------------------------ */

enum {
    F_MAC16, /* sums of products of bytes or halfwords */
    F_MAC32, /* ... of words                            */
    F_ADD,
    F_WIDEN,
    F_ABSDIF,
    F_AVG,
    F_MINMAX,
    F_PAIR,
    F_MAXMAG,
    F_SHIFT,
    F_SHUF,
    F_SPLAT,
    F_SEL,
    F_PERM,
    F_LVS,
    F_SET,
    F_CMPD,
    F_NARROW,
    F_UNARY,
    F_INSX,
    F_CLR,
    F_MAR,
    F_SPLATI,
    F_CIRC,
    F_DIV,
    F_LOAD,
    F_STORE,
};

/*
 * Lane widths by their log, a byte's 0. The macros of a family are
 * beside it here and nowhere else: a row is typed with them, and the
 * family below reads the same bits.
 */
#define WB 0u
#define WH 1u
#define WW 2u
#define WD 3u

/* Products: which (k_pat), of what kind, and what becomes of the sum. */
#define M_PAT(p) (p)            /* 0:4  */
#define M_U (0u << 5)           /* unsigned by unsigned */
#define M_S (1u << 5)           /* signed by signed     */
#define M_SU (2u << 5)          /* signed by unsigned   */
#define M_F (3u << 5)           /* fractions, so doubled */
#define M_KIND(a) (((a) >> 5) & 3u)
#define M_A (1u << 7)           /* the result to ACC too  */
#define M_AA (2u << 7)          /* ACC and the sum        */
#define M_AN (3u << 7)          /* ACC less the sum       */
#define M_AA3 (4u << 7)         /* rD and the sum         */
#define M_AN3 (5u << 7)         /* rD less the sum        */
#define M_ACC(a) (((a) >> 7) & 7u)
#define M_SAT (1u << 10)
#define M_RND (1u << 11)        /* rounded as SPEFSCR[RM] has it     */
#define M_HALF (1u << 12)       /* half a unit added, whatever RM is */
#define M_LOW (1u << 13)        /* a product's low word is what counts */
#define M_HIGH (1u << 14)       /* its high half                     */
#define M_FRAC (1u << 15)       /* the sum's high word, ACC beside it */
#define M_GUARD (1u << 16)      /* a sum of 17.47: 16 bits dropped   */
#define M_ONES (1u << 17)       /* no rB: every element times one    */

/* Sums and differences, a lane at a time. */
#define A_W(w) (w)              /* 0:1 */
#define A_S (1u << 2)           /* saturated, signed   */
#define A_U (1u << 3)           /* ... unsigned        */
#define A_XA (1u << 4)          /* rA's pairs trade places */
#define A_XB (1u << 5)
#define A_ACC (1u << 6)         /* ACC for rB, and the result to it */
#define A_IMM (1u << 7)         /* the rA field is the operand      */
#define A_NEG(m) ((uint32_t)(m) << 8) /* a bit a lane: rB less rA  */

/* The same after widening: lanes W from FROM on, to twice the width. */
#define W_W(w) (w)
#define W_FROM(n) ((uint32_t)(n) << 2)
#define W_S (1u << 5)
#define W_NEG (1u << 6)
#define W_B (1u << 7)           /* rB's lanes and rA's; else rA's */
#define W_SHL(n) ((uint32_t)(n) << 8)

#define D_W(w) (w)
#define D_S (1u << 2)
#define D_SUM (1u << 3)
#define D_A (1u << 4)
#define D_AA (2u << 4)

#define V_W(w) (w)
#define V_S (1u << 2)
#define V_R (1u << 3)

#define X_W(w) (w)
#define X_S (1u << 2)
#define X_MAX (1u << 3)

#define S_W(w) (w)
#define S_SL (0u << 2)
#define S_SRU (1u << 2)
#define S_SRS (2u << 2)
#define S_RL (3u << 2)
#define S_IMM (1u << 4)
#define S_OCT (1u << 5)         /* the immediate counts bytes */

#define C_W(w) (w)
#define C_S (1u << 2)
#define C_GT (0u << 3)
#define C_LT (1u << 3)
#define C_EQ (2u << 3)
#define C_RC (1u << 5)

/*
 * One lane made narrower: rounded off below bit K, held to DW bits, and
 * put back at SHL in a lane of width TO.
 */
#define N_W(w) (w)              /* 0:1 */
#define N_SS (1u << 2)          /* the source is signed */
#define N_K(k) ((uint32_t)(k) << 3) /* 3:8 */
#define N_UP (1u << 9)          /* half a unit added    */
#define N_EVEN (2u << 9)        /* the nearest, a tie to even */
#define N_RM (3u << 9)          /* either, as SPEFSCR[RM] has it */
#define N_ROUND(a) (((a) >> 9) & 3u)
#define N_DW(n) ((uint32_t)(n) << 11) /* 11:16 */
#define N_DS (1u << 17)         /* the result is signed */
#define N_SAT (1u << 18)
#define N_TO(w) ((uint32_t)(w) << 19) /* 19:20 */
#define N_SHL(n) ((uint32_t)(n) << 21) /* 21:26 */
#define N_AB (1u << 27)         /* rA's lanes and then rB's */
#define N_ILV (1u << 28)        /* ... in turn */

#define U_W(w) (w)
#define U_ABS (0u << 2)
#define U_NEG (1u << 2)
#define U_EXTS (2u << 2)
#define U_EXTZ (3u << 2)
#define U_CLZ (4u << 2)
#define U_CLS (5u << 2)
#define U_POP (6u << 2)
#define U_SAT (1u << 5)
#define U_ODD (1u << 6)         /* the even lanes as they are */
#define U_FROM(n) ((uint32_t)(n) << 8)

#define I_W(w) (w)
#define I_ALL (0u << 2)
#define I_EVEN (1u << 2)
#define I_ODD (2u << 2)
#define I_F (1u << 4)
#define I_A (1u << 5)

/* An access: its bytes in all, an element's, and where each goes. */
#define L_SIZE(n) (n)           /* 0:3 */
#define L_EL(n) ((uint32_t)(n) << 4) /* 4:7 */
#define L_MAP(m) ((uint32_t)(m) << 8) /* 8:12 */
#define L_X (1u << 13)          /* rA|0 + rB */
#define L_U (1u << 14)          /* rA takes the address, or its update */

/* A product's pattern, M_PAT's (k_pat), and an access's, L_MAP's (k_map). */
enum {
    P_H, P_HS, P_HI, P_LO, P_B, P_4H, P_4HS, P_4HX, P_4HXS, /* of dot products */
    P_W, P_WS, P_WX, P_WXS, P_WC,
    P_HE, P_HO, P_BE, P_BO, P_HH, P_WW, P_WE, P_WO, /* one product a lane */
    P_2HI, P_2HID, /* evsum2his and evdiff2his: across the words */
};

/* Where each byte goes, 0-7 of what was read and 8 for a zero. */
enum {
    LM_ALL, LM_HHE, LM_HHH, LM_HHO, LM_WHE, LM_WWW, LM_WHO, LM_WHH, LM_BBB,
    LM_WBE, LM_WBO, LM_HHOS, LM_WHOS, LM_WBOS,
    /* the stores', the byte of rS that each one written is */
    SM_ALL, SM_HE, SM_BE, SM_HO, SM_BO, SM_WE, SM_WO, SM_H,
};

typedef struct {
    uint32_t key; /* xo 31:21, the rB field's value 20:16 and mask 15:11 */
    uint32_t arg;
} row_t;

#define KEY(xo, val, mask, fam)                                                \
    (((uint32_t)(xo) << 21) | ((uint32_t)(val) << 16) | ((uint32_t)(mask) << 11) | (fam))
#define K_XO(k) ((k) >> 21)
#define K_VAL(k) (((k) >> 16) & 31u)
#define K_MASK(k) (((k) >> 11) & 31u)
#define K_FAM(k) ((k) & 31u)

/* Sorted by xo (test_ppc_spe2 asserts it). */
static const row_t k_row[] = {
#define S2(xo, val, mask, name, fam, arg) {KEY(xo, val, mask, F_##fam), (arg)},
#include "ppc_spe2.def"
#undef S2
};

#define ROWS ((uint32_t)(sizeof(k_row) / sizeof(k_row[0])))

int32_t ppc_spe2_find(uint32_t w)
{
    const uint32_t xo = w & 0x7FFu;
    const uint32_t rb = (w >> 11) & 31u;
    uint32_t lo = 0u;
    uint32_t hi = ROWS;

    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2u;

        if (K_XO(k_row[mid].key) < xo) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    if (lo == ROWS || K_XO(k_row[lo].key) != xo) {
        return -1;
    }
    for (; lo < ROWS && K_XO(k_row[lo].key) == xo; lo++) {
        const uint32_t k = k_row[lo].key;

        if ((rb & K_MASK(k)) != K_VAL(k)) {
            continue;
        }
        /* The doubleword compares are the others' with 01 under crfD. */
        if (K_FAM(k) == F_CMPD && ((w >> 21) & 3u) != 1u) {
            break;
        }
        /*
         * "Instruction encodings with rA = 0 are reserved ... and treated
         * as illegal", of the update and the modify forms, and so are
         * "scaled immediate values of 0" (6.2.9.2, 6.2.9.3).
         */
        if ((K_FAM(k) == F_LOAD || K_FAM(k) == F_STORE) &&
            (k_row[lo].arg & L_U) != 0u &&
            (((w >> 16) & 31u) == 0u || ((k_row[lo].arg & L_X) == 0u && rb == 0u))) {
            break;
        }
        /* evmar names one register, and "e200 generates an illegal
         * instruction exception if a reserved field is non-zero"
         * (3.16.4): its rA is one. */
        if (K_FAM(k) == F_MAR && ((w >> 16) & 31u) != 0u) {
            break;
        }
        return (int32_t)lo;
    }
    return PPC_SPE2_RESERVED;
}

#if PPC_ENABLE_DISASM
/* The names, one after the other: a pointer each would be 3 KB more. */
static const char k_names[] =
#define S2(xo, val, mask, name, fam, arg) name "\0"
#include "ppc_spe2.def"
#undef S2
    ;

const char *ppc_spe2_name(uint32_t row)
{
    const char *p = k_names;

    if (row >= ROWS) {
        return "?";
    }
    while (row-- != 0u) {
        while (*p++ != '\0') {
        }
    }
    return p;
}

const char *ppc_spe2_form(uint32_t row)
{
    const uint32_t arg = k_row[row].arg;

    switch (K_FAM(k_row[row].key)) {
    case F_MAC16:
    case F_MAC32:
        return ((arg & M_ONES) != 0u) ? "da" : "dab";
    case F_ADD:
        if ((arg & A_IMM) != 0u) {
            return ((arg >> 8) != 0u) ? "dAb" : "dbA";
        }
        return ((arg & A_ACC) != 0u) ? "da" : "dab";
    case F_WIDEN:
        return ((arg & W_B) != 0u) ? "dab" : "da";
    case F_NARROW:
        return ((arg & N_AB) != 0u) ? "dab" : "da";
    case F_SHIFT:
        return ((arg & S_IMM) != 0u) ? "dak" : "dab";
    case F_PAIR:
    case F_UNARY:
        return "da";
    case F_SPLAT:
        return "daj";
    case F_INSX:
        return "daij";
    case F_CLR:
        return "dak";
    case F_MAR:
        return "d";
    case F_SPLATI:
        return "dS";
    case F_CMPD:
        return "cab";
    case F_LOAD:
    case F_STORE:
        return ((arg & L_X) != 0u) ? "dab" : "dm";
    case F_SHUF: /* evxtrd's are the only slots of the kind down there */
        return (K_XO(k_row[row].key) - 0x259u < 7u) ? "dabx" : "dab";
    default:
        return "dab";
    }
}

int32_t ppc_spe2_operand(uint32_t row, uint32_t w, char letter)
{
    const uint32_t rb = (w >> 11) & 31u;

    switch (letter) {
    case 'd':
        return (int32_t)((w >> 21) & 31u);
    case 'a':
    case 'A':
        return (int32_t)((w >> 16) & 31u);
    case 'S':
        return (int32_t)(((w >> 16) & 31u) ^ 16u) - 16;
    case 'b':
        return (int32_t)rb;
    case 'k':
        return (int32_t)(rb & ~K_MASK(k_row[row].key));
    case 'i':
        return (int32_t)((rb & 3u) | (k_row[row].arg & 4u));
    case 'j':
        return (int32_t)(rb >> 2);
    case 'x':
        return (int32_t)(w & 7u);
    case 'c':
        return (int32_t)((w >> 23) & 7u);
    default: /* m */
        return (int32_t)(rb * (k_row[row].arg & 15u));
    }
}
#endif

uint32_t ppc_spe2_rows(void)
{
    return ROWS;
}

/* ------------------------------------------------------------------ */
/* Lanes                                                               */
/* ------------------------------------------------------------------ */

static uint64_t reg(const ppc_cpu_t *c, uint32_t n)
{
    return ((uint64_t)c->gprh[n] << 32) | c->r[n];
}

static uint64_t acc_of(const ppc_cpu_t *c)
{
    return c->acc;
}

/* Lane i of width w, at most a word. */
static uint32_t lane(uint64_t v, uint32_t w, uint32_t i)
{
    return (uint32_t)(v >> (64u - w * (i + 1u))) & (0xFFFFFFFFu >> (32u - w));
}

static int32_t slane(uint64_t v, uint32_t w, uint32_t i)
{
    const uint32_t up = 32u - w;

    return (int32_t)(lane(v, w, i) << up) >> up;
}

/* The same lane made of x's low bits, the rest clear. */
static uint64_t at(uint32_t x, uint32_t w, uint32_t i)
{
    return (uint64_t)(x & (0xFFFFFFFFu >> (32u - w))) << (64u - w * (i + 1u));
}

/* Overflows found: bit 1 for the upper word's lanes, bit 0 the lower's. */
static uint32_t ov_at(uint32_t w, uint32_t i)
{
    return (w * i < 32u && w < 64u) ? 2u : 1u;
}

/* v held to w bits, 8 to 32. */
static uint32_t clamp(int64_t v, uint32_t w, bool s, bool *over)
{
    const int64_t lo = s ? -((int64_t)1 << (w - 1u)) : 0;
    const int64_t hi = ((int64_t)1 << (s ? w - 1u : w)) - 1;

    if (v < lo) {
        *over = true;
        return (uint32_t)lo;
    }
    if (v > hi) {
        *over = true;
        return (uint32_t)hi;
    }
    return (uint32_t)v;
}

/* ------------------------------------------------------------------ */
/* Products                                                            */
/* ------------------------------------------------------------------ */

/*
 * Which elements a result's lane is made of: `n` products each, of rA's
 * element and rB's, added or taken away. The names' letters: h, w, b, 4h
 * the elements; "x" exchanged; "hihc" and "lohc" a complex product of
 * the upper or the lower halfwords, "c" of the words; e and o.
 */
#define T(a, b) (uint8_t)((a) | ((b) << 3))
#define N(a, b) (uint8_t)(T(a, b) | 0x40u)

static const struct {
    uint8_t s, d, n; /* an element's width, a result's, products a result */
    uint8_t t[8];
} k_pat[] = {
    [P_H] = {16u, 32u, 2u, {T(0, 0), T(1, 1), T(2, 2), T(3, 3)}},
    [P_HS] = {16u, 32u, 2u, {T(0, 0), N(1, 1), T(2, 2), N(3, 3)}},
    [P_HI] = {16u, 32u, 2u, {T(0, 0), N(1, 1), T(1, 0), T(0, 1)}},
    [P_LO] = {16u, 32u, 2u, {T(2, 2), N(3, 3), T(3, 2), T(2, 3)}},
    [P_B] = {8u, 32u, 4u,
             {T(0, 0), T(1, 1), T(2, 2), T(3, 3), T(4, 4), T(5, 5), T(6, 6), T(7, 7)}},
    [P_4H] = {16u, 64u, 4u, {T(0, 0), T(1, 1), T(2, 2), T(3, 3)}},
    [P_4HS] = {16u, 64u, 4u, {T(0, 0), N(1, 1), T(2, 2), N(3, 3)}},
    [P_4HX] = {16u, 64u, 4u, {T(1, 0), T(0, 1), T(3, 2), T(2, 3)}},
    [P_4HXS] = {16u, 64u, 4u, {T(1, 0), N(0, 1), T(3, 2), N(2, 3)}},
    [P_W] = {32u, 64u, 2u, {T(0, 0), T(1, 1)}},
    [P_WS] = {32u, 64u, 2u, {T(0, 0), N(1, 1)}},
    [P_WX] = {32u, 64u, 2u, {T(1, 0), T(0, 1)}},
    [P_WXS] = {32u, 64u, 2u, {T(1, 0), N(0, 1)}},
    [P_WC] = {32u, 32u, 2u, {T(0, 0), N(1, 1), T(1, 0), T(0, 1)}},
    [P_HE] = {16u, 32u, 1u, {T(0, 0), T(2, 2)}},
    [P_HO] = {16u, 32u, 1u, {T(1, 1), T(3, 3)}},
    [P_BE] = {8u, 16u, 1u, {T(0, 0), T(2, 2), T(4, 4), T(6, 6)}},
    [P_BO] = {8u, 16u, 1u, {T(1, 1), T(3, 3), T(5, 5), T(7, 7)}},
    [P_HH] = {16u, 16u, 1u, {T(0, 0), T(1, 1), T(2, 2), T(3, 3)}},
    [P_WW] = {32u, 32u, 1u, {T(0, 0), T(1, 1)}},
    [P_WE] = {32u, 64u, 1u, {T(0, 0)}},
    [P_WO] = {32u, 64u, 1u, {T(1, 1)}},
    [P_2HI] = {16u, 32u, 2u, {T(0, 0), T(2, 2), T(1, 1), T(3, 3)}},
    [P_2HID] = {16u, 32u, 2u, {T(0, 0), N(2, 2), T(1, 1), N(3, 3)}},
};

/* What an accumulating form starts from. */
static uint64_t base_of(const ppc_cpu_t *c, uint32_t rd, uint32_t arg)
{
    switch (arg & (7u << 7)) {
    case M_AA:
    case M_AN:
        return acc_of(c);
    case M_AA3:
    case M_AN3:
        return reg(c, rd);
    default:
        return 0u;
    }
}

static bool from_acc(uint32_t arg)
{
    return (arg & (7u << 7)) == M_AN || (arg & (7u << 7)) == M_AN3;
}

/* x with its low k bits rounded off, and k zeros in their place. */
static int64_t rounded(int64_t x, uint32_t k, bool even)
{
    const int64_t unit = (int64_t)1 << k;
    const int64_t low = x & (unit - 1);
    int64_t r = x - low;

    if (low > unit / 2 || (low == unit / 2 && (!even || (r & unit) != 0))) {
        r += unit;
    }
    return r;
}

/* The rB of a form that has none, which only adds: 1 in every element. */
static uint64_t ones(uint32_t arg)
{
    switch (k_pat[arg & 31u].s) {
    case 8u:
        return 0x0101010101010101u;
    case 16u:
        return 0x0001000100010001u;
    default:
        return 0x0000000100000001u;
    }
}

/*
 * Bytes and halfwords, whose sums fit 64 bits whatever they are. A
 * saturating fraction's -1.0 squared is the greatest positive value and
 * an overflow by itself, before anything is added.
 */
static uint64_t mac16(ppc_cpu_t *c, uint64_t a, uint64_t b, uint32_t rd, uint32_t arg)
{
    const uint32_t p = arg & 31u;
    const uint32_t s = k_pat[p].s;
    const uint32_t w = k_pat[p].d;
    const uint32_t kind = arg & (3u << 5);
    const bool sat = (arg & M_SAT) != 0u;
    const bool even = (c->spefscr & PPC_SPEFSCR_RM) != 0u;
    const uint64_t base = base_of(c, rd, arg);
    const uint8_t *t = k_pat[p].t;
    uint64_t r = 0u;
    uint32_t over = 0u;

    for (uint32_t i = 0u; i < 64u / w; i++) {
        int64_t sum = 0;
        bool ov = false;

        for (uint32_t n = k_pat[p].n; n != 0u; n--, t++) {
            const uint32_t x = *t & 7u;
            const uint32_t y = (*t >> 3) & 7u;
            int64_t v;

            if (kind == M_U) {
                v = (int64_t)((uint64_t)lane(a, s, x) * lane(b, s, y));
            } else if (kind == M_SU) {
                v = (int64_t)slane(a, s, x) * (int64_t)lane(b, s, y);
            } else {
                v = (int64_t)slane(a, s, x) * slane(b, s, y);
            }
            if (kind == M_F) {
                v *= 2;
                if (sat && v == (int64_t)1 << 31) {
                    v = 0x7FFFFFFF;
                    ov = true;
                } else if ((arg & M_HALF) != 0u) {
                    v += 0x8000;
                }
            }
            if ((arg & M_HIGH) != 0u) {
                v >>= 16;
            }
            sum += ((*t & 0x40u) != 0u) ? -v : v;
        }
        if (w == 64u) {
            /* evdotp4h*: exact, and the accumulator modulo 2^64. */
            r = base + (uint64_t)sum;
            break;
        }
        if (from_acc(arg)) {
            sum = -sum;
        }
        sum += (kind == M_U) ? (int64_t)lane(base, w, i) : (int64_t)slane(base, w, i);
        if ((arg & M_RND) != 0u) {
            sum = rounded(sum, 16u, even);
        }
        if (sat) {
            bool hit = false;
            uint32_t v = clamp(sum, w, kind != M_U, &hit);

            if (hit && (arg & M_RND) != 0u) {
                v &= 0xFFFF0000u;
            }
            r |= at(v, w, i);
            if (hit || ov) {
                over |= ov_at(w, i);
            }
        } else {
            r |= at((uint32_t)sum, w, i);
        }
    }
    if (sat) {
        ppc_spe_overflow(c, (over & 2u) != 0u, (over & 1u) != 0u);
    }
    return r;
}

/* A sum of 64-bit products and an accumulator: 96 bits, two's complement. */
typedef struct {
    int32_t h;
    uint64_t l;
} wide_t;

static wide_t w_s64(int64_t v)
{
    return (wide_t){(int32_t)(v >> 63), (uint64_t)v};
}

static wide_t w_neg(wide_t x)
{
    return (wide_t){(x.l == 0u) ? -x.h : ~x.h, 0u - x.l};
}

static wide_t w_add(wide_t x, wide_t y)
{
    const uint64_t l = x.l + y.l;

    return (wide_t){x.h + y.h + ((l < y.l) ? 1 : 0), l};
}

/* Down by k bits, 1 to 63, after rounding there if `rnd`. */
static wide_t w_down(wide_t x, uint32_t k, bool rnd, bool even)
{
    wide_t r;

    if (rnd) {
        const uint64_t half = (uint64_t)1 << (k - 1u);
        const bool tie = (x.l & (2u * half - 1u)) == half;

        x = w_add(x, (wide_t){0, half});
        if (tie && even) {
            x.l &= ~(2u * half);
        }
    }
    r.l = (x.l >> k) | ((uint64_t)(int64_t)x.h << (64u - k));
    r.h = (int32_t)((int64_t)x.h >> k); /* k is 16 or 32: of 96 bits */
    return r;
}

static uint64_t w_clamp(wide_t x, uint32_t w, bool s, bool *over)
{
    if (s ? x.h != (int32_t)((int64_t)x.l >> 63) : x.h != 0) {
        *over = true;
        if (w == 32u) {
            return clamp((x.h < 0) ? INT64_MIN : INT64_MAX, 32u, s, over);
        }
        if (!s) {
            return (x.h < 0) ? 0u : ~(uint64_t)0;
        }
        return (x.h < 0) ? (uint64_t)INT64_MIN : (uint64_t)INT64_MAX;
    }
    if (w == 64u) {
        return x.l;
    }
    if (!s && x.l > (uint64_t)INT64_MAX) {
        *over = true;
        return 0xFFFFFFFFu;
    }
    return clamp((int64_t)x.l, 32u, s, over);
}

static uint64_t mac32(ppc_cpu_t *c, uint64_t a, uint64_t b, uint32_t rd, uint32_t arg)
{
    const uint32_t p = arg & 31u;
    const uint32_t w = k_pat[p].d;
    const uint32_t kind = arg & (3u << 5);
    const bool sat = (arg & M_SAT) != 0u;
    const bool even = (c->spefscr & PPC_SPEFSCR_RM) != 0u;
    const bool rnd = (arg & M_RND) != 0u;
    const uint64_t base = base_of(c, rd, arg);
    const uint8_t *t = k_pat[p].t;
    uint64_t r = 0u;
    uint32_t over = 0u;

    for (uint32_t i = 0u; i < 64u / w; i++) {
        wide_t sum = {0, 0u};
        wide_t acc;
        bool ov = false;
        uint64_t v;

        for (uint32_t n = k_pat[p].n; n != 0u; n--, t++) {
            const uint32_t x = *t & 7u;
            const uint32_t y = (*t >> 3) & 7u;
            wide_t q;

            if (kind == M_U) {
                q = (wide_t){0, (uint64_t)lane(a, 32u, x) * lane(b, 32u, y)};
            } else if (kind == M_SU) {
                q = w_s64((int64_t)slane(a, 32u, x) * (int64_t)lane(b, 32u, y));
            } else {
                q = w_s64((int64_t)slane(a, 32u, x) * slane(b, 32u, y));
            }
            if (kind == M_F) {
                if (sat && q.l == (uint64_t)1 << 62) {
                    /* evmwhssfraaw3 and its anw3 have a word of ones and
                     * a word of noughts, which they then round. */
                    q.l = ((arg & M_FRAC) != 0u && k_pat[p].n == 1u)
                              ? 0x7FFFFFFF00000000u
                              : (uint64_t)INT64_MAX;
                    ov = true;
                } else {
                    q.l <<= 1; /* 65 bits, of which h has the sign */
                    if ((arg & M_HALF) != 0u) {
                        q = w_add(q, (wide_t){0, (uint64_t)1 << 31});
                    }
                }
            }
            if ((arg & M_HIGH) != 0u) {
                q = w_down(q, 32u, false, false);
            }
            if ((arg & M_LOW) != 0u) {
                q = (kind == M_U) ? (wide_t){0, (uint32_t)q.l}
                                  : w_s64((int32_t)(uint32_t)q.l);
            }
            sum = w_add(sum, ((*t & 0x40u) != 0u) ? w_neg(q) : q);
        }
        if ((arg & M_GUARD) != 0u) {
            /* 17.47: rounded by itself, and then accumulated modulo. */
            sum = w_down(sum, 16u, rnd, even);
        }
        if (from_acc(arg)) {
            sum = w_neg(sum);
        }
        if (w == 64u) {
            acc = (kind == M_U) ? (wide_t){0, base} : w_s64((int64_t)base);
        } else if (kind == M_U) {
            acc = (wide_t){0, lane(base, 32u, i)};
        } else {
            acc = w_s64(slane(base, 32u, i));
        }
        if ((arg & M_FRAC) != 0u) {
            /* The accumulator is among what is rounded. */
            acc.l <<= 32;
        }
        sum = w_add(sum, acc);
        if ((arg & M_FRAC) != 0u) {
            sum = w_down(sum, 32u, rnd, even);
        }
        if (sat) {
            v = w_clamp(sum, w, kind != M_U, &ov);
            if (ov) {
                over |= ov_at(w, i);
            }
        } else {
            v = sum.l;
        }
        r |= (w == 64u) ? v : at((uint32_t)v, 32u, i);
    }
    if (sat) {
        ppc_spe_overflow(c, (over & 2u) != 0u, (over & 1u) != 0u);
    }
    return r;
}

/* ------------------------------------------------------------------ */
/* Sums and differences                                                */
/* ------------------------------------------------------------------ */

static uint64_t add64(ppc_cpu_t *c, uint64_t a, uint64_t b, uint32_t arg)
{
    const bool neg = (arg >> 8) != 0u;
    const uint64_t r = neg ? b - a : b + a;
    bool ov = false;
    uint64_t v = r;

    if ((arg & A_S) != 0u) {
        /* Of one sign and the sum of the other; or, less, of two signs. */
        ov = (((neg ? b ^ a : ~(b ^ a)) & (b ^ r)) >> 63) != 0u;
        if (ov) {
            v = ((b >> 63) != 0u) ? (uint64_t)INT64_MIN : (uint64_t)INT64_MAX;
        }
    } else if ((arg & A_U) != 0u) {
        ov = neg ? a > b : r < a;
        if (ov) {
            v = neg ? 0u : ~(uint64_t)0;
        }
    }
    if ((arg & (A_S | A_U)) != 0u) {
        ppc_spe_overflow(c, false, ov);
    }
    return v;
}

static uint64_t add(ppc_cpu_t *c, uint32_t ra, uint32_t rb, uint32_t arg)
{
    const uint32_t w = 8u << (arg & 3u);
    const uint64_t b = ((arg & A_ACC) != 0u) ? acc_of(c) : reg(c, rb);
    const uint64_t a = reg(c, ra);
    const uint32_t xa = ((arg & A_XA) != 0u) ? 1u : 0u;
    const uint32_t xb = ((arg & A_XB) != 0u) ? 1u : 0u;
    const bool s = (arg & A_S) != 0u;
    uint64_t r = 0u;
    uint32_t over = 0u;

    if (w == 64u) {
        return add64(c, a, b, arg);
    }
    for (uint32_t i = 0u; i < 64u / w; i++) {
        int64_t x = s ? slane(a, w, i ^ xa) : (int64_t)lane(a, w, i ^ xa);
        const int64_t y = s ? slane(b, w, i ^ xb) : (int64_t)lane(b, w, i ^ xb);

        if ((arg & A_IMM) != 0u) {
            x = ra;
        }
        x = (((arg >> 8) >> i) & 1u) ? y - x : y + x;
        if ((arg & (A_S | A_U)) != 0u) {
            bool ov = false;

            x = clamp(x, w, s, &ov);
            if (ov) {
                over |= ov_at(w, i);
            }
        }
        r |= at((uint32_t)x, w, i);
    }
    if ((arg & (A_S | A_U)) != 0u) {
        ppc_spe_overflow(c, (over & 2u) != 0u, (over & 1u) != 0u);
    }
    return r;
}

/* evunpk*, evaddhhiuw, evaddwegsf and their kin: no overflow is kept. */
static uint64_t widen(uint64_t a, uint64_t b, uint32_t arg)
{
    const uint32_t w = 8u << (arg & 3u);
    const uint32_t from = (arg >> 2) & 7u;
    const uint32_t up = (arg >> 8) & 63u;
    const bool s = (arg & W_S) != 0u;
    uint64_t r = 0u;

    for (uint32_t i = 0u; i < 32u / w; i++) {
        int64_t v = s ? slane(a, w, from + i) : (int64_t)lane(a, w, from + i);

        if ((arg & W_NEG) != 0u) {
            v = -v;
        }
        if ((arg & W_B) != 0u) {
            v += s ? slane(b, w, from + i) : (int64_t)lane(b, w, from + i);
        }
        v = (int64_t)((uint64_t)v << up);
        r |= (w == 32u) ? (uint64_t)v : at((uint32_t)v, 2u * w, i);
    }
    return r;
}

/* |rB - rA| a lane, or those of a word added up, or of the whole. */
static uint64_t absdif(const ppc_cpu_t *c, uint64_t a, uint64_t b, uint32_t arg)
{
    const uint32_t w = 8u << (arg & 3u);
    const uint32_t each = ((arg & 3u) == WW) ? 2u : 32u / w;
    const uint64_t base = ((arg & (3u << 4)) == D_AA) ? acc_of(c) : 0u;
    uint64_t r = 0u;
    uint64_t sum = 0u;

    for (uint32_t i = 0u; i < 64u / w; i++) {
        int64_t v = ((arg & D_S) != 0u) ? (int64_t)slane(b, w, i) - slane(a, w, i)
                                        : (int64_t)lane(b, w, i) - lane(a, w, i);

        if (v < 0) {
            v = -v;
        }
        if ((arg & D_SUM) == 0u) {
            r |= at((uint32_t)v, w, i);
            continue;
        }
        sum += (uint64_t)v;
        if (i % each == each - 1u) {
            if (w == 32u) {
                return base + sum;
            }
            r |= at((uint32_t)sum + lane(base, 32u, i / each), 32u, i / each);
            sum = 0u;
        }
    }
    return r;
}

/* (a + b) / 2, down, or up for the "r" forms: one bit more than a lane. */
static uint64_t average(uint64_t a, uint64_t b, uint32_t arg)
{
    const uint32_t w = 8u << (arg & 3u);
    const uint32_t up = ((arg & V_R) != 0u) ? 1u : 0u;
    uint64_t r = 0u;

    if (w == 64u) {
        const uint64_t odd = (up != 0u) ? (a | b) & 1u : (a & b) & 1u;

        if ((arg & V_S) != 0u) {
            return (uint64_t)((int64_t)a >> 1) + (uint64_t)((int64_t)b >> 1) + odd;
        }
        return (a >> 1) + (b >> 1) + odd;
    }
    for (uint32_t i = 0u; i < 64u / w; i++) {
        const int64_t v = ((arg & V_S) != 0u) ? (int64_t)slane(a, w, i) + slane(b, w, i)
                                              : (int64_t)lane(a, w, i) + lane(b, w, i);

        r |= at((uint32_t)((v + up) >> 1), w, i);
    }
    return r;
}

/* ------------------------------------------------------------------ */
/* Comparisons                                                         */
/* ------------------------------------------------------------------ */

static uint64_t minmax(uint64_t a, uint64_t b, uint32_t arg)
{
    const uint32_t w = 8u << (arg & 3u);
    const bool s = (arg & X_S) != 0u;
    const bool max = (arg & X_MAX) != 0u;
    uint64_t r = 0u;

    if (w == 64u) {
        const bool gt = s ? (int64_t)a > (int64_t)b : a > b;

        return (gt == max) ? a : b;
    }
    for (uint32_t i = 0u; i < 64u / w; i++) {
        const uint32_t x = lane(a, w, i);
        const uint32_t y = lane(b, w, i);
        const bool gt = s ? slane(a, w, i) > slane(b, w, i) : x > y;

        r |= at((gt == max) ? x : y, w, i);
    }
    return r;
}

/* The greater or lesser of each pair of rA's, widened to the pair. */
static uint64_t pairwise(uint64_t a, uint32_t arg)
{
    const uint32_t w = 8u << (arg & 3u);
    const bool s = (arg & X_S) != 0u;
    const bool max = (arg & X_MAX) != 0u;
    uint64_t r = 0u;

    for (uint32_t i = 0u; i < 32u / w; i++) {
        const int64_t x = s ? slane(a, w, 2u * i) : (int64_t)lane(a, w, 2u * i);
        const int64_t y = s ? slane(a, w, 2u * i + 1u) : (int64_t)lane(a, w, 2u * i + 1u);
        const int64_t v = ((x > y) == max) ? x : y;

        r |= (w == 32u) ? (uint64_t)v : at((uint32_t)v, 2u * w, i);
    }
    return r;
}

/* The one of greater magnitude, and of two alike the positive one. */
static uint64_t maxmag(uint64_t a, uint64_t b)
{
    uint64_t r = 0u;

    for (uint32_t i = 0u; i < 2u; i++) {
        const int64_t x = slane(a, 32u, i);
        const int64_t y = slane(b, 32u, i);
        const int64_t mx = (x < 0) ? -x : x;
        const int64_t my = (y < 0) ? -y : y;

        r |= at((uint32_t)((mx > my || (mx == my && x > 0)) ? x : y), 32u, i);
    }
    return r;
}

/*
 * evset*: all ones where it holds. The record forms' CR0 is the upper
 * word's answer -- any of its lanes and all of them, or for words the
 * upper's and the lower's -- and then any of all and all of all.
 */
static uint64_t set(ppc_cpu_t *c, uint64_t a, uint64_t b, uint32_t arg)
{
    const uint32_t w = 8u << (arg & 3u);
    const uint32_t n = 64u / w;
    const uint32_t all = (1u << n) - 1u;
    const uint32_t upper = (1u << (n / 2u)) - 1u;
    uint32_t hit = 0u;
    uint64_t r = 0u;

    for (uint32_t i = 0u; i < n; i++) {
        const int64_t x = ((arg & C_S) != 0u) ? slane(a, w, i) : (int64_t)lane(a, w, i);
        const int64_t y = ((arg & C_S) != 0u) ? slane(b, w, i) : (int64_t)lane(b, w, i);
        const uint32_t op = arg & (3u << 3);

        if ((op == C_GT) ? x > y : (op == C_LT) ? x < y : x == y) {
            r |= at(0xFFFFFFFFu, w, i);
            hit |= 1u << i;
        }
    }
    if ((arg & C_RC) != 0u) {
        const uint32_t c1 = (w == 32u) ? hit >> 1 : ((hit & upper) == upper) ? 1u : 0u;

        c->crf[0] = (((hit & upper) != 0u) ? 8u : 0u) | (c1 << 2) |
                    ((hit != 0u) ? 2u : 0u) | ((hit == all) ? 1u : 0u);
    }
    return r;
}

/* ------------------------------------------------------------------ */
/* Shifts, and what moves bits about                                   */
/* ------------------------------------------------------------------ */

static uint64_t shift1(uint64_t v, uint32_t w, uint32_t n, uint32_t op)
{
    /* v at the top of 64 bits, so that every width is one shift. */
    switch (op) {
    case S_SL:
        return (n >= w) ? 0u : v << n;
    case S_SRU:
        return (n >= w) ? 0u : v >> n;
    case S_SRS:
        return (uint64_t)((int64_t)v >> ((n >= w) ? w - 1u : n));
    default:
        return (n == 0u) ? v : (v << n) | (v >> (w - n));
    }
}

/*
 * A count a lane, of its low bits, one more than the width needs (a
 * rotate's none); or one for all, where the rB field is: 0 to 31 even of
 * a doubleword, and for the "o" forms whole bytes.
 */
static uint64_t shift(uint64_t a, uint64_t b, uint32_t rb, uint32_t arg)
{
    const uint32_t w = 8u << (arg & 3u);
    const uint32_t op = arg & (3u << 2);
    const uint32_t m = (op == S_RL) ? w - 1u : 2u * w - 1u;
    const uint64_t top = ~(uint64_t)0 << (64u - w);
    uint64_t r = 0u;

    if ((arg & S_OCT) != 0u) {
        rb = (rb & 7u) * 8u;
    }
    for (uint32_t i = 0u; i < 64u / w; i++) {
        const uint32_t n = ((arg & S_IMM) != 0u)
                               ? rb
                               : (uint32_t)(b >> (64u - w * (i + 1u))) & m;

        r |= (shift1((a << (w * i)) & top, w, n, op) & top) >> (w * i);
    }
    return r;
}

/* Eight bytes chosen by eight nibbles: 0-7 rA's, 8-15 rB's. */
static uint64_t shuffle(uint64_t a, uint64_t b, uint32_t sel)
{
    uint64_t r = 0u;

    for (uint32_t i = 0u; i < 8u; i++, sel <<= 4) {
        const uint32_t n = sel >> 28;

        r = (r << 8) | (((n < 8u) ? a : b) >> (56u - 8u * (n & 7u)) & 0xFFu);
    }
    return r;
}

/*
 * evperm: the bytes of rA that rB's name, and beyond 7 a constant, FF if
 * the selector's own top bit is set. evperm2 and evperm3: of sixteen,
 * and 0 beyond.
 */
static uint64_t permute(uint64_t x, uint64_t y, uint64_t sel, bool one)
{
    uint64_t r = 0u;

    for (uint32_t i = 0u; i < 8u; i++) {
        const uint32_t n = lane(sel, 8u, i);
        uint32_t v = (one && n >= 0x80u) ? 0xFFu : 0u;

        if (n < 8u) {
            v = lane(x, 8u, n);
        } else if (n < 16u && !one) {
            v = lane(y, 8u, n - 8u);
        }
        r = (r << 8) | v;
    }
    return r;
}

/* evinsb, evinsh, evxtrb, evxtrh: one lane of rA's into rD's, or zeros'. */
static uint64_t insert(uint64_t a, uint64_t d, uint32_t from, uint32_t to, uint32_t w)
{
    return (d & ~at(0xFFFFFFFFu, w, to)) | at(lane(a, w, from), w, to);
}

/* ------------------------------------------------------------------ */
/* One lane at a time                                                  */
/* ------------------------------------------------------------------ */

static uint64_t narrow(ppc_cpu_t *c, uint64_t a, uint64_t b, uint32_t arg)
{
    const uint32_t w = 8u << (arg & 3u);
    const uint32_t k = (arg >> 3) & 63u;
    const uint32_t dw = (arg >> 11) & 63u;
    const uint32_t to = 8u << ((arg >> 19) & 3u);
    const uint32_t up = (arg >> 21) & 63u;
    const bool ds = (arg & N_DS) != 0u;
    const bool even = N_ROUND(arg) == N_ROUND(N_EVEN) ||
                      (N_ROUND(arg) == N_ROUND(N_RM) &&
                       (c->spefscr & PPC_SPEFSCR_RM) != 0u);
    const uint32_t n = 64u / w;
    const uint32_t both = ((arg & N_AB) != 0u) ? 2u * n : n;
    uint64_t r = 0u;
    uint32_t over = 0u;

    for (uint32_t i = 0u; i < both; i++) {
        const uint64_t src = (i < n) ? a : b;
        const uint32_t j = (i < n) ? i : i - n;
        /* rA's to 0 and 2, rB's to 1 and 3; or each where it was. */
        const uint32_t t = ((arg & N_ILV) != 0u) ? 2u * j + ((i < n) ? 0u : 1u) : i;
        uint64_t x = src;
        int64_t v;
        bool ov = false;

        if (w != 64u) {
            x = ((arg & N_SS) != 0u) ? (uint64_t)(int64_t)slane(src, w, j)
                                     : lane(src, w, j);
        }
        if ((arg & N_SS) != 0u) {
            v = (int64_t)x >> k;
        } else {
            /* A doubleword past any result there is stays past them all. */
            v = (k == 0u && (x >> 63) != 0u) ? INT64_MAX : (int64_t)(x >> k);
        }
        if (k != 0u) {
            const uint64_t half = (uint64_t)1 << (k - 1u);
            const uint64_t low = x & (2u * half - 1u);

            if (low > half || (low == half && (!even || (v & 1) != 0))) {
                v++;
            }
        }
        if ((arg & N_SAT) != 0u) {
            const int64_t hi = ((int64_t)1 << (ds ? dw - 1u : dw)) - 1;
            const int64_t lo = ds ? -hi - 1 : 0;

            ov = v < lo || v > hi;
            v = (v < lo) ? lo : (v > hi) ? hi : v;
            if (ov) {
                over |= ov_at(to, t);
            }
        }
        v = (int64_t)((uint64_t)v << up);
        r |= (to == 64u) ? (uint64_t)v : at((uint32_t)v, to, t);
    }
    if ((arg & N_SAT) != 0u) {
        ppc_spe_overflow(c, (over & 2u) != 0u, (over & 1u) != 0u);
    }
    return r;
}

static uint32_t count(uint32_t x, uint32_t w, uint32_t op)
{
    uint32_t n = 0u;

    if (op == U_POP) {
        for (; x != 0u; x &= x - 1u) {
            n++;
        }
        return n;
    }
    if (op == U_CLS && ((x >> (w - 1u)) & 1u) != 0u) {
        x = ~x;
    }
    while (n < w && ((x >> (w - 1u - n)) & 1u) == 0u) {
        n++;
    }
    return n;
}

static uint64_t unary(ppc_cpu_t *c, uint64_t a, uint32_t arg)
{
    const uint32_t w = 8u << (arg & 3u);
    const uint32_t op = arg & (7u << 2);
    const uint32_t from = (arg >> 8) & 63u;
    uint64_t r = 0u;
    uint32_t over = 0u;

    for (uint32_t i = 0u; i < 64u / w; i++) {
        if ((arg & U_ODD) != 0u && (i & 1u) == 0u) {
            r |= a & at(0xFFFFFFFFu, w, i);
            continue;
        }
        if (w == 64u) {
            /* evabsd[s], evnegd[s], evextsw */
            if (op == U_EXTS) {
                return (uint64_t)(int64_t)(int32_t)(uint32_t)a;
            }
            r = (op == U_NEG || (a >> 63) != 0u) ? 0u - a : a;
            if ((arg & U_SAT) != 0u && a == (uint64_t)INT64_MIN) {
                over = 1u;
                r = (uint64_t)INT64_MAX;
            }
            break;
        }
        const int64_t x = slane(a, w, i);
        int64_t v = x;

        switch (op) {
        case U_ABS:
            v = (x < 0) ? -x : x;
            break;
        case U_NEG:
            v = -x;
            break;
        case U_EXTS:
            v = (int32_t)((uint32_t)x << (32u - from)) >> (32u - from);
            break;
        case U_EXTZ:
            v = x & (int64_t)(0xFFFFFFFFu >> (32u - from));
            break;
        default:
            v = count(lane(a, w, i), w, op);
            break;
        }
        if ((arg & U_SAT) != 0u) {
            bool ov = false;

            v = clamp(v, w, true, &ov);
            if (ov) {
                over |= ov_at(w, i);
            }
        }
        r |= at((uint32_t)v, w, i);
    }
    if ((arg & U_SAT) != 0u) {
        ppc_spe_overflow(c, (over & 2u) != 0u, (over & 1u) != 0u);
    }
    return r;
}

/*
 * Five signed bits to every lane, to the even or to the odd, zeros to
 * the rest; at the top of the lane for a fraction.
 */
static uint64_t splat_imm(uint32_t field, uint32_t arg)
{
    const uint32_t w = 8u << (arg & 3u);
    const uint32_t which = arg & (3u << 2);
    const int64_t v = (int64_t)((field ^ 16u)) - 16;
    const uint64_t x = ((arg & I_F) != 0u) ? (uint64_t)v << (w - 5u) : (uint64_t)v;
    uint64_t r = 0u;

    if (w == 64u) {
        return x;
    }
    for (uint32_t i = 0u; i < 64u / w; i++) {
        if (which == I_ALL || (which == I_EVEN) == ((i & 1u) == 0u)) {
            r |= at((uint32_t)x, w, i);
        }
    }
    return r;
}

/*
 * evdivs and evdivu, 64 by 64; evdivwsf and evdivwuf, a word's fraction
 * by another's. What does not fit is the nearest there is, and so is a
 * division by zero, by the dividend's sign: 0/0 is positive.
 */
static uint64_t divide(ppc_cpu_t *c, uint64_t a, uint64_t b, uint32_t arg)
{
    uint64_t r = 0u;
    uint32_t over = 0u;

    if (arg == 0u) {
        if (b == 0u || (a == (uint64_t)INT64_MIN && b == ~(uint64_t)0)) {
            over = 1u;
            r = (b == 0u && (a >> 63) != 0u) ? (uint64_t)INT64_MIN : (uint64_t)INT64_MAX;
        } else {
            r = (uint64_t)((int64_t)a / (int64_t)b);
        }
    } else if (arg == 1u) {
        over = (b == 0u) ? 1u : 0u;
        r = (b == 0u) ? ~(uint64_t)0 : a / b;
    } else {
        for (uint32_t i = 0u; i < 2u; i++) {
            const uint32_t x = lane(a, 32u, i);
            const uint32_t y = lane(b, 32u, i);
            uint32_t q;
            bool ov;

            if (arg == 3u) {
                ov = x >= y; /* and y may be 0 */
                q = ov ? 0xFFFFFFFFu : (uint32_t)(((uint64_t)x << 32) / y);
            } else {
                const bool neg = ((x ^ y) >> 31) != 0u;
                const uint32_t mx = ((x >> 31) != 0u) ? 0u - x : x;
                const uint32_t my = ((y >> 31) != 0u) ? 0u - y : y;

                /* -1.0 there is, and 1.0 there is not. */
                ov = my == 0u || (neg ? mx > my : mx >= my);
                if (ov) {
                    q = neg ? 0x80000000u : 0x7FFFFFFFu;
                } else {
                    q = (uint32_t)(((uint64_t)mx << 31) / my);
                    q = neg ? 0u - q : q;
                }
            }
            r |= at(q, 32u, i);
            if (ov) {
                over |= ov_at(32u, i);
            }
        }
    }
    ppc_spe_overflow(c, (over & 2u) != 0u, (over & 1u) != 0u);
    return r;
}

/* ------------------------------------------------------------------ */
/* Circular and bit-reversed addresses                                 */
/* ------------------------------------------------------------------ */

/* An index moved on by a signed offset, in a buffer whose last is `last`. */
static uint32_t circular(uint32_t index, int32_t offset, uint32_t last)
{
    const uint32_t next = index + (uint32_t)offset;

    if (offset >= 0 && next > last) {
        return next - last - 1u;
    }
    if (offset < 0 && (int32_t)next < 0) {
        return next + last + 1u;
    }
    return next;
}

static uint32_t rev16(uint32_t v)
{
    uint32_t r = 0u;

    for (uint32_t i = 0u; i < 16u; i++, v >>= 1) {
        r = (r << 1) | (v & 1u);
    }
    return r;
}

/*
 * What a modify form leaves in rA (6.2.9.3), by the mode in rA's top
 * four bits: the sum, a step round a circular buffer, or the next index
 * in bit-reversed order. False for a reserved mode.
 */
static bool modified(const ppc_cpu_t *c, uint32_t ra, uint32_t rb, uint32_t *out)
{
    const uint32_t ctl = c->gprh[ra];
    const uint32_t index = c->r[ra];

    switch (ctl >> 28) {
    case 0u:
        *out = index + c->r[rb];
        return true;
    case 8u:
        *out = circular(index, (int8_t)(ctl >> 16), ctl & 0xFFFFu);
        return true;
    case 10u: {
        const uint32_t mask = ctl & 0xFFFFu;
        const uint32_t a = index & 0xFFFFu;
        const uint32_t d = rev16(1u + rev16(a | (~mask & 0xFFFFu)));

        *out = (index & 0xFFFF0000u) | (a & ~mask) | (d & mask);
        return true;
    }
    default:
        return false;
    }
}

/* ------------------------------------------------------------------ */
/* Loads and stores                                                    */
/* ------------------------------------------------------------------ */

static const uint32_t k_map[] = {
    [LM_ALL] = 0x01234567u,  [LM_HHE] = 0x01880188u,  [LM_HHH] = 0x01010101u,
    [LM_HHO] = 0x88018801u,  [LM_WHE] = 0x01882388u,  [LM_WWW] = 0x01230123u,
    [LM_WHO] = 0x88018823u,  [LM_WHH] = 0x01012323u,  [LM_BBB] = 0x00000000u,
    [LM_WBE] = 0x08182838u,  [LM_WBO] = 0x80818283u,  [LM_HHOS] = 0x88018801u,
    [LM_WHOS] = 0x88018823u, [LM_WBOS] = 0x80818283u, [SM_ALL] = 0x01234567u,
    [SM_HE] = 0x01450000u,   [SM_BE] = 0x02460000u,   [SM_HO] = 0x23670000u,
    [SM_BO] = 0x13570000u,   [SM_WE] = 0x01230000u,   [SM_WO] = 0x45670000u,
    [SM_H] = 0x67000000u,
};

static bool load(ppc_cpu_t *c, uint32_t rd, uint32_t ea, uint32_t pc, uint32_t arg)
{
    const uint32_t size = arg & 15u;
    const uint32_t el = (arg >> 4) & 15u;
    const uint32_t width = (el == 8u) ? 4u : el;
    const uint32_t map = (arg >> 8) & 31u;
    uint64_t raw = 0u;
    uint64_t v;
    bool le = false;

    if (!ppc_spe_aligned(c, pc, ea, size, el, false)) {
        return false;
    }
    if (el == 8u && !ppc_spe_page(c, pc, ea, &le)) {
        return false;
    }
    for (uint32_t i = 0u; i < size; i += width) {
        uint32_t x;
        const ppc_exc_t e = ppc_load(c, ea + i, width, false, &x);

        if (e != PPC_EXC_NONE) {
            return ppc_spe_fault(c, pc, false, (ppc_ivor_t)e);
        }
        raw |= (uint64_t)x << (64u - 8u * (i + width));
    }
    if (le) {
        /* One element of eight bytes, reversed whole. */
        raw = (raw << 32) | (raw >> 32);
    }
    v = shuffle(raw, 0u, k_map[map]);
    if (map == LM_HHOS || map == LM_WHOS) {
        v = at((uint32_t)slane(v, 16u, 1u), 32u, 0u) | at((uint32_t)slane(v, 16u, 3u), 32u, 1u);
    } else if (map == LM_WBOS) {
        v |= ((v >> 7) & 0x0001000100010001u) * 0xFF00u;
    }
    c->gprh[rd] = (uint32_t)(v >> 32);
    c->r[rd] = (uint32_t)v;
    return true;
}

static bool store(ppc_cpu_t *c, uint32_t rs, uint32_t ea, uint32_t pc, uint32_t arg)
{
    const uint32_t size = arg & 15u;
    const uint32_t el = (arg >> 4) & 15u;
    const uint32_t width = (el == 8u) ? 4u : el;
    uint64_t v = shuffle(reg(c, rs), 0u, k_map[(arg >> 8) & 31u]);
    bool le = false;

    if (!ppc_spe_aligned(c, pc, ea, size, el, true)) {
        return false;
    }
    if (!ppc_spe_store_ok(c, pc, ea, size, width, &le)) {
        return false;
    }
    if (el == 8u && le) {
        v = (v << 32) | (v >> 32);
    }
    for (uint32_t i = 0u; i < size; i += width) {
        const ppc_exc_t e = ppc_store(c, ea + i, width, (uint32_t)(v >> (64u - 8u * width)));

        if (e != PPC_EXC_NONE) {
            return ppc_spe_fault(c, pc, true, (ppc_ivor_t)e);
        }
        v <<= 8u * width;
    }
    return true;
}

static bool access(ppc_cpu_t *c, uint32_t op, uint32_t pc, bool st)
{
    const uint32_t arg = k_row[op & 0x3FFu].arg;
    const uint32_t rd = (op >> 10) & 31u;
    const uint32_t ra = (op >> 15) & 31u;
    const uint32_t rb = (op >> 20) & 31u;
    const uint32_t base = (ra == 0u) ? 0u : c->r[ra];
    const bool x = (arg & L_X) != 0u;
    /* An immediate counts accesses, evlwhe's words and evldb's eights. */
    const uint32_t ea = base + (x ? c->r[rb] : rb * (arg & 15u));
    uint32_t next = ea;

    if (x && (arg & L_U) != 0u) {
        if (!modified(c, ra, rb, &next)) {
            /* "reserved, and either result in an unimplemented instruction
             * exception, or a boundedly undefined result" */
            ppc_cpu_raise(c, PPC_IVOR_PROGRAM, pc, PPC_ESR_PUO);
            return false;
        }
        /* 6.2.9.3.2: a circular buffer starts at a doubleword and is a
         * number of them, "or an alignment error will be generated". */
        if ((c->gprh[ra] >> 28) == 8u &&
            ((c->r[rb] & 7u) != 0u || (c->gprh[ra] & 7u) != 7u)) {
            c->dear = ea;
            return ppc_spe_fault(c, pc, st, PPC_IVOR_ALIGNMENT);
        }
    }
    /* rD and then rA, the order of the pages: where they are one register,
     * its lower word is the address. */
    if (st ? !store(c, rd, ea, pc, arg) : !load(c, rd, ea, pc, arg)) {
        return false;
    }
    if ((arg & L_U) != 0u) {
        c->r[ra] = next;
    }
    return true;
}

uint32_t ppc_spe2_dword(uint32_t op)
{
    const row_t *const q = &k_row[op & 0x3FFu];
    const uint32_t arg = q->arg;
    const bool st = K_FAM(q->key) == F_STORE;

    if ((!st && K_FAM(q->key) != F_LOAD) || (arg & 15u) != 8u ||
        (arg & (L_X | L_U)) == (L_X | L_U)) {
        return 0u;
    }
    return PPC_SPE2_DW | (st ? PPC_SPE2_DW_STORE : 0u) |
           ((arg & L_X) != 0u ? PPC_SPE2_DW_X : 0u) |
           ((arg & L_U) != 0u ? PPC_SPE2_DW_U : 0u) |
           (((arg >> 4) & 15u) == 1u ? PPC_SPE2_DW_B : 0u);
}

/* ------------------------------------------------------------------ */
/* One instruction                                                     */
/* ------------------------------------------------------------------ */

static uint64_t bits(uint64_t mask, uint64_t one, uint64_t zero)
{
    return (mask & one) | (~mask & zero);
}

EMU_NOINLINE bool ppc_spe2_exec(ppc_cpu_t *c, uint32_t op, uint32_t pc)
{
    const row_t *const q = &k_row[op & 0x3FFu];
    const uint32_t arg = q->arg;
    const uint32_t rd = (op >> 10) & 31u;
    const uint32_t ra = (op >> 15) & 31u;
    const uint32_t rb = (op >> 20) & 31u;
    const uint64_t a = reg(c, ra);
    const uint64_t b = reg(c, rb);
    uint64_t v;
    bool acc = false;

    switch (K_FAM(q->key)) {
    case F_MAC16:
        v = mac16(c, a, ((arg & M_ONES) != 0u) ? ones(arg) : b, rd, arg);
        acc = M_ACC(arg) != 0u;
        break;
    case F_MAC32:
        v = mac32(c, a, ((arg & M_ONES) != 0u) ? ones(arg) : b, rd, arg);
        acc = M_ACC(arg) != 0u;
        break;
    case F_ADD:
        v = add(c, ra, rb, arg);
        acc = (arg & A_ACC) != 0u;
        break;
    case F_WIDEN:
        v = widen(a, b, arg);
        break;
    case F_ABSDIF:
        v = absdif(c, a, b, arg);
        acc = (arg & (3u << 4)) != 0u;
        break;
    case F_AVG:
        v = average(a, b, arg);
        break;
    case F_MINMAX:
        v = minmax(a, b, arg);
        break;
    case F_PAIR:
        v = pairwise(a, arg);
        break;
    case F_MAXMAG:
        v = maxmag(a, b);
        break;
    case F_SHIFT:
        v = shift(a, b, rb, arg);
        break;
    case F_SHUF:
        v = shuffle(a, b, arg);
        break;
    case F_SPLAT: /* evsplatb, evsplath: the lane is in the field's top */
        v = (arg == WB) ? lane(a, 8u, rb >> 2) * 0x0101010101010101u
                        : lane(a, 16u, rb >> 2) * 0x0001000100010001u;
        break;
    case F_SEL:
        /* evselbit chooses by rD, the others by rA between it and rB. */
        v = (arg == 0u) ? bits(reg(c, rd), b, a)
                        : bits(a, (arg == 1u) ? reg(c, rd) : b, (arg == 1u) ? b : reg(c, rd));
        break;
    case F_PERM:
        v = (arg == 1u)   ? permute(a, 0u, b, true)
            : (arg == 2u) ? permute(a, b, reg(c, rd), false)
                          : permute(reg(c, rd), b, a, false);
        break;
    case F_LVS: {
        /* The selectors that evperm2 aligns a stream by. */
        const uint32_t n = (((ra == 0u) ? 0u : c->r[ra]) + c->r[rb]) & 7u;

        v = 0x0001020304050607u + ((arg == 0u) ? n : 8u - n) * 0x0101010101010101u;
        break;
    }
    case F_SET:
        v = set(c, a, b, arg);
        break;
    case F_CMPD: {
        const bool s = (arg & C_S) != 0u;
        const bool gt = s ? (int64_t)a > (int64_t)b : a > b;
        const uint32_t o = arg & (3u << 3);

        /* One comparison: high, low, either and both are its answer. */
        c->crf[rd >> 2] =
            ((o == C_EQ) ? a == b : (o == C_GT) ? gt : !gt && a != b) ? 15u : 0u;
        return true;
    }
    case F_NARROW:
        v = narrow(c, a, b, arg);
        break;
    case F_UNARY:
        v = unary(c, a, arg);
        break;
    case F_INSX: {
        /* evinsb and evxtrb have three bits of each lane, one of them xo's. */
        const uint32_t w = 8u << (arg & 3u);
        const uint32_t to = (rb & 3u) | (arg & 4u);

        v = insert(a, ((arg & 8u) != 0u) ? 0u : reg(c, rd), rb >> 2, to, w);
        break;
    }
    case F_CLR: {
        /* The bytes, or halfwords, whose mask bits are set become zero. */
        uint64_t m = 0u;

        for (uint32_t i = 0u; i < 4u; i++) {
            if (((rb >> (3u - i)) & 1u) != 0u) {
                m |= at(arg, 16u, i);
            }
        }
        v = a & ~m;
        break;
    }
    case F_MAR:
        v = acc_of(c);
        break;
    case F_SPLATI:
        v = splat_imm(ra, arg);
        acc = (arg & I_A) != 0u;
        break;
    case F_CIRC:
        /* circinc: the low word alone, as brinc's. */
        c->r[rd] = circular((uint32_t)a, (int16_t)b, (uint32_t)(a >> 32) & 0xFFFFu);
        return true;
    case F_DIV:
        v = divide(c, a, b, arg);
        break;
    case F_LOAD:
        return access(c, op, pc, false);
    case F_STORE:
        return access(c, op, pc, true);
    default:
        return true;
    }
    c->gprh[rd] = (uint32_t)(v >> 32);
    c->r[rd] = (uint32_t)v;
    if (acc) {
        c->acc = v;
    }
    return true;
}

#endif /* PPC_SPE2 */
