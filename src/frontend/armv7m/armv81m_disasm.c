/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv81m_disasm.c - what armv81m.c and armv81m_mve.c execute, as text.
 *
 * The vector instructions' text is in their table, each row a format whose
 * letters are fields of the encoding (`letter` below); what is scalar is
 * spelled here; and whatever ARMv7-M or ARMv8-M has already, single
 * precision with it, is armv7m_disasm.c's.
 */

#include "armv81m.h"

#include "armv7m/armv7m_disasm.h"

#if ARMV7M_ENABLE_DISASM

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
} out_t;

static void put(out_t *o, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (o->len + 1u >= o->cap) {
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(o->buf + o->len, o->cap - o->len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        o->len += (size_t)n;
        if (o->len >= o->cap) {
            o->len = o->cap - 1u;
        }
    }
}

static const char *const k_reg[16] = {
    "r0", "r1", "r2",  "r3",  "r4",  "r5", "r6", "r7",
    "r8", "r9", "r10", "r11", "r12", "sp", "lr", "pc",
};

static const char *const k_cond[16] = {
    "eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
    "hi", "ls", "ge", "lt", "gt", "le", "",   "",
};

static uint32_t bit(uint32_t w, uint32_t n)
{
    return (w >> n) & 1u;
}

static uint32_t field(uint32_t w, uint32_t lo, uint32_t n)
{
    return (w >> lo) & ((1u << n) - 1u);
}

/* Which block a VPT opened, instruction by instruction: a letter each. */
typedef struct {
    uint32_t mask;
    bool inverted;
} vpt_t;

static void vpt_next(vpt_t *v)
{
    if (v->mask == 8u) {
        v->mask = 0u;
    } else if (v->mask != 0u) {
        v->inverted ^= (v->mask & 8u) != 0u;
        v->mask = (v->mask << 1) & 15u;
    }
}

static uint32_t block_mask(uint32_t w)
{
    return (bit(w, 22) << 3) | field(w, 13, 3);
}

static void block_letters(out_t *o, uint32_t w)
{
    vpt_t v = {block_mask(w), false};

    for (vpt_next(&v); v.mask != 0u; vpt_next(&v)) {
        put(o, "%c", v.inverted ? 'e' : 't');
    }
}

/* [base, #imm]!, [base], #imm or [base, #imm]. */
static void indexed(out_t *o, const char *base, uint32_t w, uint32_t imm)
{
    const char *const sign = bit(w, 23) ? "" : "-";

    if (!bit(w, 24)) {
        put(o, "[%s], #%s%u", base, sign, (unsigned)imm);
    } else if (imm == 0u && bit(w, 23) && !bit(w, 21)) {
        put(o, "[%s]", base);
    } else {
        put(o, "[%s, #%s%u]%s", base, sign, (unsigned)imm, bit(w, 21) ? "!" : "");
    }
}

/* VFPExpandImm in decimal, exactly: (16 + n) / 16 * 2^e, e from -3 to 4. */
static void fp_imm(out_t *o, uint32_t imm8)
{
    const uint32_t e = ((imm8 >> 4) & 7u) ^ 4u; /* 0 is 2^-3, 7 is 2^4 */
    const uint32_t v128 = (16u + (imm8 & 15u)) << e;
    char t[16];
    int n = snprintf(t, sizeof t, "%07u", (unsigned)((v128 & 127u) * 78125u));

    while (n > 1 && t[n - 1] == '0') {
        t[--n] = '\0';
    }
    put(o, "%s%u.%s", (imm8 & 0x80u) != 0u ? "-" : "", (unsigned)(v128 >> 7), t);
}

/* AdvSIMDExpandImm's value, as the assembler writes it for its type. */
static void simd_imm(out_t *o, uint32_t w)
{
    const uint32_t imm8 = (bit(w, 28) << 7) | (field(w, 16, 3) << 4) | (w & 15u);
    const uint32_t cmode = field(w, 8, 4);

    if (cmode < 8u) {
        put(o, "0x%x", (unsigned)(imm8 << (8u * (cmode >> 1))));
    } else if (cmode < 12u) {
        put(o, "0x%x", (unsigned)(imm8 << (8u * ((cmode >> 1) & 1u))));
    } else if (cmode < 14u) {
        put(o, "0x%x", cmode == 12u ? (unsigned)((imm8 << 8) | 0xFFu)
                                    : (unsigned)((imm8 << 16) | 0xFFFFu));
    } else if (cmode == 15u) {
        fp_imm(o, imm8);
    } else if (bit(w, 5)) {
        put(o, "0x");
        for (uint32_t i = 8u; i-- > 0u;) {
            put(o, "%s", ((imm8 >> i) & 1u) != 0u ? "ff" : "00");
        }
    } else {
        put(o, "0x%x", (unsigned)imm8);
    }
}

static void lane_name(out_t *o, uint32_t w)
{
    const uint32_t beat = (bit(w, 16) << 1) | bit(w, 21);
    const uint32_t op2 = field(w, 5, 2);
    const uint32_t i = bit(w, 22)      ? 4u * beat + op2
                       : (op2 & 1u) != 0u ? 2u * beat + (op2 >> 1)
                                          : beat;

    put(o, "q%u[%u]", (unsigned)field(w, 17, 3), (unsigned)i);
}

/* One letter of a row's format. */
static void letter(out_t *o, char ch, uint32_t w, uint32_t lane, uint32_t flags)
{
    static const char *const k_cc[8] = {"eq", "ne", "cs", "hi",
                                        "ge", "lt", "gt", "le"};
    const uint32_t bits = 8u << lane;
    const uint32_t ms = (flags & F_WB)   ? 0u
                        : (flags & F_WH) ? 1u
                        : (flags & F_WW) ? 2u
                                         : 3u;
    char base[8];

    switch (ch) {
    case 'd':
        put(o, "q%u", (unsigned)field(w, 13, 3));
        break;
    case 'n':
        put(o, "q%u", (unsigned)field(w, 17, 3));
        break;
    case 'm':
        put(o, "q%u", (unsigned)field(w, 1, 3));
        break;
    case 'r':
        put(o, "%s", k_reg[w & 15u]);
        break;
    case 't':
        put(o, "%s", k_reg[field(w, 12, 4)]);
        break;
    case 'N':
        put(o, "%s", k_reg[field(w, 16, 4)]);
        break;
    case 'D':
        put(o, "%s", k_reg[2u * field(w, 13, 3)]);
        break;
    case 'g':
        put(o, "%s", k_reg[2u * field(w, 20, 3) + 1u]);
        break;
    case 'f':
        put(o, "%s", k_reg[2u * field(w, 17, 3)]);
        break;
    case 'k':
        put(o, "%s", k_reg[2u * field(w, 1, 3) + 1u]);
        break;
    case 'z':
        put(o, "%u", (unsigned)bits);
        break;
    case 'y':
        put(o, "%u", (unsigned)(2u * bits));
        break;
    case 'u':
    case 'v':
    case 'w':
        put(o, "%c", bit(w, 28) ? 'u' : 's');
        break;
    case 'T':
        put(o, "%c", bit(w, 12) ? 't' : 'b');
        break;
    case 'a':
        put(o, "%s", bit(w, 24) ? "270" : "90");
        break;
    case 'b':
        put(o, "%s", bit(w, 12) ? "270" : "90");
        break;
    case 'A':
        put(o, "%u", (unsigned)(90u * field(w, 23, 2)));
        break;
    case 'E':
        put(o, "%u", (unsigned)(90u * ((bit(w, 12) << 1) | bit(w, 0))));
        break;
    case 'x':
        put(o, "%u",
            (unsigned)(2u * bits - (bit(w, 23) ? field(w, 16, 6) : field(w, 16, 5))));
        break;
    case 'X':
        put(o, "%u", (unsigned)(field(w, 16, 6) - bits));
        break;
    case 'h': { /* VSHLL, and VMOVL where it shifts by nothing */
        const uint32_t n = field(w, 16, 5) - bits;

        put(o, "%s%c.%c%u q%u, q%u", n == 0u ? "vmovl" : "vshll",
            bit(w, 12) ? 't' : 'b', bit(w, 28) ? 'u' : 's', (unsigned)bits,
            (unsigned)field(w, 13, 3), (unsigned)field(w, 1, 3));
        if (n != 0u) {
            put(o, ", #%u", (unsigned)n);
        }
        break;
    }
    case 'c':
        put(o, "%u", (unsigned)(64u - field(w, 16, 6)));
        break;
    case 'S':
        put(o, "%u", (unsigned)(field(w, 16, 5) == 0u ? 32u : field(w, 16, 5)));
        break;
    case 'q':
    case 'V': {
        const char i = (ch == 'q' ? bit(w, 7) : bit(w, 28)) != 0u ? 'u' : 's';

        if (bit(w, 8)) {
            put(o, "%c%u.f%u", i, (unsigned)bits, (unsigned)bits);
        } else {
            put(o, "f%u.%c%u", (unsigned)bits, i, (unsigned)bits);
        }
        break;
    }
    case 'Q':
        put(o, "%c.%c%u", "anpm"[field(w, 8, 2)], bit(w, 7) ? 'u' : 's',
            (unsigned)bits);
        break;
    case 'I':
        simd_imm(o, w);
        break;
    case 'i':
        put(o, "%s", bit(w, 12) ? "i" : "");
        break;
    case 'B':
        put(o, "%s", bit(w, 22) ? "8" : bit(w, 5) ? "16" : "32");
        break;
    case 'W':
        if (block_mask(w) == 0u) {
            put(o, "vcmp");
            break;
        }
        put(o, "vpt");
        block_letters(o, w);
        break;
    case 'M':
        block_letters(o, w);
        break;
    case 'K': {
        const uint32_t lo = bit(w, 6) ? bit(w, 5) : bit(w, 0);

        put(o, "%s", k_cc[(bit(w, 12) << 2) | (lo << 1) | bit(w, 7)]);
        break;
    }
    case 'Z':
        put(o, "%s", bit(w, 5) ? "a" : "");
        break;
    case 'Y':
        put(o, "%s", bit(w, 12) ? "x" : "");
        break;
    case 'e': {
        const uint32_t size = bit(w, 22) ? 8u : bit(w, 5) ? 16u : 32u;

        if (bit(w, 20) && size != 32u) {
            put(o, "%c", bit(w, 23) ? 'u' : 's');
        }
        put(o, "%u", (unsigned)size);
        break;
    }
    case 'L':
        lane_name(o, w);
        break;
    case 'P':
        put(o, "q%u[%u], q%u[%u]", (unsigned)field(w, 13, 3),
            (unsigned)(2u + bit(w, 4)), (unsigned)field(w, 13, 3),
            (unsigned)bit(w, 4));
        break;
    case 'j':
        put(o, "%u", (unsigned)(1u << ((bit(w, 7) << 1) | bit(w, 0))));
        break;
    case 'p':
        put(o, "%u", (unsigned)(bit(w, 0) ? field(w, 5, 2) : bit(w, 5)));
        break;
    case 'l': {
        const uint32_t q = field(w, 13, 3);

        put(o, "{q%u", (unsigned)q);
        for (uint32_t i = 1u; i < (bit(w, 0) ? 4u : 2u); i++) {
            put(o, ", q%u", (unsigned)(q + i));
        }
        put(o, "}, [%s]%s", k_reg[field(w, 16, 4)], bit(w, 21) ? "!" : "");
        break;
    }
    case 'o':
        indexed(o, k_reg[field(w, 16, 3)], w, field(w, 0, 7) << ms);
        break;
    case 'O':
        indexed(o, k_reg[field(w, 16, 4)], w, field(w, 0, 7) << lane);
        break;
    case 'G':
        put(o, "[%s, q%u", k_reg[field(w, 16, 4)], (unsigned)field(w, 1, 3));
        if (bit(w, 0)) {
            put(o, ", uxtw #%u", (unsigned)ms);
        }
        put(o, "]");
        break;
    case 'H':
        (void)snprintf(base, sizeof base, "q%u", (unsigned)field(w, 17, 3));
        indexed(o, base, w | (1u << 24), field(w, 0, 7) << (bit(w, 8) ? 3u : 2u));
        break;
    default:
        put(o, "?%c", ch);
        break;
    }
}

static void vector(out_t *o, uint32_t w, mve_insn_t d)
{
    for (const char *p = d.row->fmt; *p != '\0'; p++) {
        if (*p == '%') {
            p++;
            letter(o, *p, w, d.lane, d.row->flags);
        } else {
            put(o, "%c", *p);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Scalars                                                             */
/* ------------------------------------------------------------------ */

static bool loops(out_t *o, uint32_t w0, uint32_t w1, uint32_t pc)
{
    const uint32_t rn = w0 & 15u;
    const bool tp = !bit(w0, 6);
    const unsigned size = 8u << field(w0, 4, 2);
    const uint32_t off = ((w1 & 0x7FEu) << 1) | (bit(w1, 11) << 1);

    if ((w0 & 0x0780u) != 0u) {
        put(o, "bf"); /* the branch futures, which may be ignored */
    } else if (tp && rn == 15u) {
        const unsigned to = (unsigned)(pc + 4u - off);

        if (bit(w1, 13)) {
            put(o, "lctp");
        } else if (size == 32u) {
            put(o, "le 0x%08x", to);
        } else {
            put(o, "%s lr, 0x%08x", size == 16u ? "letp" : "le", to);
        }
    } else {
        const char *const name = bit(w1, 13) ? "dls" : "wls";

        if (tp) {
            put(o, "%stp.%u lr, %s", name, size, k_reg[rn]);
        } else {
            put(o, "%s lr, %s", name, k_reg[rn]);
        }
        if (!bit(w1, 13)) {
            put(o, ", 0x%08x", (unsigned)(pc + 4u + off));
        }
    }
    return true;
}

static bool shifts(out_t *o, uint32_t w0, uint32_t w1)
{
    static const char *const k_imm[2][4] = {{"lsll", "lsrl", "asrl", NULL},
                                            {"uqshll", "urshrl", "srshrl", "sqshll"}};
    static const char *const k_one[4] = {"uqshl", "urshr", "srshr", "sqshl"};
    static const char *const k_by[2][4] = {{"lsll", NULL, "asrl", NULL},
                                           {"uqrshll", NULL, "sqrshrl", NULL}};
    const uint32_t t = field(w1, 4, 2);
    const uint32_t hi = 2u * field(w1, 9, 3) + 1u;
    const uint32_t lo = w0 & 14u;
    const uint32_t s = bit(w0, 0);
    const uint32_t n = (field(w1, 12, 3) << 2) | field(w1, 6, 2);
    const bool by = (w1 & 15u) == 13u;
    const char *const name = hi == 15u ? (by ? (t == 0u ? "uqrshl" : "sqrshr") : k_one[t])
                                       : (by ? k_by : k_imm)[s][t];

    if (name == NULL || !bit(w1, 8)) {
        return false;
    }
    if (hi == 15u) {
        put(o, "%s %s, ", name, k_reg[w0 & 15u]);
    } else {
        put(o, "%s %s, %s, ", name, k_reg[lo], k_reg[hi]);
        if (by && s != 0u) {
            put(o, "#%u, ", bit(w1, 7) ? 48u : 64u);
        }
    }
    if (by) {
        put(o, "%s", k_reg[field(w1, 12, 4)]);
    } else {
        put(o, "#%u", (unsigned)(n == 0u ? 32u : n));
    }
    return true;
}

static void clrm(out_t *o, uint32_t w1)
{
    const char *sep = "";

    put(o, "clrm {");
    for (uint32_t i = 0u; i < 16u; i++) {
        if (bit(w1, i) && i != 13u) {
            put(o, "%s%s", sep, i == 15u ? "apsr" : k_reg[i]);
            sep = ", ";
        }
    }
    put(o, "}");
}

static const char *sysreg(uint32_t r)
{
    static const char *const k[16] = {
        [1] = "fpscr", [2] = "fpscr_nzcvqc", [12] = "vpr",
        [13] = "p0",   [14] = "fpcxtns",     [15] = "fpcxts"};

    return k[r & 15u];
}

static void fp_reg(out_t *o, uint32_t fmt, uint32_t v, uint32_t b)
{
    if (fmt == FMT_D) {
        put(o, "d%u", (unsigned)((b << 4) | v));
    } else {
        put(o, "s%u", (unsigned)((v << 1) | b));
    }
}

/* Half and double precision, whose single forms armv7m_disasm.c has. */
static bool fp_dp(out_t *o, uint32_t w0, uint32_t w1)
{
    static const char *const k_three[2][8][2] = {
        {{"vmla", "vmls"}, {"vnmls", "vnmla"}, {"vmul", "vnmul"},
         {"vadd", "vsub"}, {"vdiv", NULL}, {"vfnms", "vfnma"},
         {"vfma", "vfms"}, {NULL, NULL}},
        {{"vseleq", NULL}, {"vselvs", NULL}, {"vselge", NULL},
         {"vselgt", NULL}, {"vmaxnm", "vminnm"}, {NULL, NULL},
         {NULL, NULL}, {NULL, NULL}}};
    const uint32_t t = bit(w0, 12);
    const uint32_t fmt = field(w1, 8, 2);
    const uint32_t f = fmt == FMT_D ? 64u : fmt == FMT_H ? 16u : 32u;
    const uint32_t o1 = (bit(w0, 7) << 2) | field(w0, 4, 2);
    const uint32_t opc2 = w0 & 15u;
    const uint32_t opc3 = field(w1, 6, 2);
    const uint32_t vd = field(w1, 12, 4);
    const uint32_t vm = w1 & 15u;
    const uint32_t d = bit(w0, 6);
    const uint32_t m = bit(w1, 5);
    const char *name;
    uint32_t from = fmt;
    uint32_t to = fmt;

    if (o1 != 7u) {
        name = k_three[t][o1][opc3 & 1u];
        if (name == NULL) {
            return false;
        }
        put(o, "%s.f%u ", name, (unsigned)f);
        fp_reg(o, fmt, vd, d);
        put(o, ", ");
        fp_reg(o, fmt, opc2, bit(w1, 7));
        put(o, ", ");
        fp_reg(o, fmt, vm, m);
        return true;
    }
    if ((opc3 & 1u) == 0u) {
        if (t != 0u) {
            return false;
        }
        put(o, "vmov.f%u ", (unsigned)f);
        fp_reg(o, fmt, vd, d);
        put(o, ", #");
        fp_imm(o, (opc2 << 4) | vm);
        return true;
    }
    if (t != 0u) {
        if ((opc2 & 12u) == 8u) {
            put(o, "vrint%c.f%u ", "anpm"[opc2 & 3u], (unsigned)f);
        } else if ((opc2 & 12u) == 12u) {
            put(o, "vcvt%c.%c32.f%u ", "anpm"[opc2 & 3u],
                (opc3 & 2u) ? 's' : 'u', (unsigned)f);
            to = FMT_S;
        } else if (opc2 == 0u && fmt == FMT_S) {
            put(o, "%s.f16 ", (opc3 & 2u) ? "vins" : "vmovx");
        } else {
            return false;
        }
    } else {
        switch (opc2) {
        case 0u:
            put(o, "%s.f%u ", opc3 == 3u ? "vabs" : "vmov", (unsigned)f);
            break;
        case 1u:
            put(o, "%s.f%u ", opc3 == 3u ? "vsqrt" : "vneg", (unsigned)f);
            break;
        case 2u:
            put(o, "vcvt%c.f%u.f16 ", (opc3 & 2u) ? 't' : 'b', (unsigned)f);
            from = FMT_S;
            break;
        case 3u:
            put(o, "vcvt%c.f16.f%u ", (opc3 & 2u) ? 't' : 'b', (unsigned)f);
            to = FMT_S;
            break;
        case 4u:
        case 5u:
            put(o, "vcmp%s.f%u ", (opc3 & 2u) ? "e" : "", (unsigned)f);
            break;
        case 6u:
            put(o, "vrint%c.f%u ", (opc3 & 2u) ? 'z' : 'r', (unsigned)f);
            break;
        case 7u:
            if (opc3 == 3u) {
                to = fmt == FMT_D ? FMT_S : FMT_D;
                put(o, "vcvt.f%u.f%u ", fmt == FMT_D ? 32u : 64u, (unsigned)f);
            } else {
                put(o, "vrintx.f%u ", (unsigned)f);
            }
            break;
        case 8u:
            put(o, "vcvt.f%u.%c32 ", (unsigned)f, (opc3 & 2u) ? 's' : 'u');
            from = FMT_S;
            break;
        case 10u:
        case 11u:
        case 14u:
        case 15u: {
            const uint32_t size = (opc3 & 2u) ? 32u : 16u;
            const char i = (opc2 & 1u) ? 'u' : 's';

            if ((opc2 & 4u) != 0u) {
                put(o, "vcvt.%c%u.f%u ", i, (unsigned)size, (unsigned)f);
            } else {
                put(o, "vcvt.f%u.%c%u ", (unsigned)f, i, (unsigned)size);
            }
            fp_reg(o, fmt, vd, d);
            put(o, ", ");
            fp_reg(o, fmt, vd, d);
            put(o, ", #%d", (int)size - (int)((vm << 1) | m));
            return true;
        }
        case 12u:
        case 13u:
            put(o, "vcvt%s.%c32.f%u ", (opc3 & 2u) ? "" : "r",
                (opc2 & 1u) ? 's' : 'u', (unsigned)f);
            to = FMT_S;
            break;
        default:
            return false;
        }
    }
    fp_reg(o, to, vd, d);
    put(o, ", ");
    if (t == 0u && opc2 == 5u) {
        put(o, "#0.0");
    } else {
        fp_reg(o, from, vm, m);
    }
    return true;
}

static bool scalar_fp(out_t *o, uint32_t w0, uint32_t w1)
{
    const uint32_t cp = field(w1, 8, 4);
    const uint32_t rn = w0 & 15u;

    if ((w1 & 0x1F80u) == 0x0F80u && (w0 & 0x0E00u) == 0x0C00u &&
        (w0 & 0x0120u) != 0u) {
        const char *const s = sysreg((bit(w0, 6) << 3) | field(w1, 13, 3));

        if (s == NULL) {
            return false;
        }
        put(o, "%s %s, ", bit(w0, 4) ? "vldr" : "vstr", s);
        indexed(o, k_reg[rn], (uint32_t)w0 << 16, (w1 & 0x7Fu) << 2);
        return true;
    }
    if (cp < 9u || cp > 11u) {
        return false;
    }
    if ((w0 & 0xEF00u) == 0xEE00u && !bit(w1, 4)) {
        return fp_dp(o, w0, w1);
    }
    if ((w0 & 0xFFE0u) == 0xEE00u && cp == 9u) {
        const unsigned sn = (rn << 1) | bit(w1, 7);
        const char *const rt = k_reg[field(w1, 12, 4)];

        if (bit(w0, 4)) {
            put(o, "vmov.f16 %s, s%u", rt, sn);
        } else {
            put(o, "vmov.f16 s%u, %s", sn, rt);
        }
        return true;
    }
    if ((w0 & 0xFFE0u) == 0xEEE0u && cp == 10u) {
        const char *const s = sysreg(rn);
        const char *const rt = k_reg[field(w1, 12, 4)];

        if (s == NULL) {
            return false;
        }
        if (bit(w0, 4)) {
            put(o, "vmrs %s, %s", field(w1, 12, 4) == 15u ? "APSR_nzcv" : rt, s);
        } else {
            put(o, "vmsr %s, %s", s, rt);
        }
        return true;
    }
    if ((w0 & 0xFF20u) == 0xED00u && cp == 9u) {
        put(o, "%s.16 ", bit(w0, 4) ? "vldr" : "vstr");
        fp_reg(o, FMT_H, field(w1, 12, 4), bit(w0, 6));
        put(o, ", ");
        indexed(o, k_reg[rn], (uint32_t)w0 << 16, 2u * (w1 & 0xFFu));
        return true;
    }
    return false;
}

/* The mnemonic's condition or predicate goes before its first dot. */
static size_t with_suffix(char *buf, size_t cap, const char *text,
                          const char *suffix)
{
    const size_t n = strcspn(text, ". ");
    out_t o = {buf, cap, 0u};

    put(&o, "%.*s%s%s", (int)n, text, suffix, text + n);
    return o.len;
}

size_t armv81m_disasm(char *buf, size_t buflen, uint32_t pc, uint64_t insn,
                      unsigned len)
{
    static EMU_PER_CORE uint32_t s_next_pc;
    static EMU_PER_CORE vpt_t s_vpt;
    const uint32_t w0 = (uint32_t)(insn & 0xFFFFu);
    const uint32_t w1 = (uint32_t)((insn >> 16) & 0xFFFFu);
    const uint32_t it = armv7m_disasm_itstate(pc);
    const char *cc = (it & 15u) != 0u ? k_cond[it >> 4] : "";
    /* First, for the text of what it knows and for its own count of an
     * IT block, which every instruction moves on. */
    size_t n = armv8m_disasm(buf, buflen, pc, insn, len);
    char text[96];
    out_t o = {text, sizeof text, 0u};
    const vpt_t block = pc == s_next_pc ? s_vpt : (vpt_t){0u, false};
    bool mine;

    s_vpt = block;
    vpt_next(&s_vpt);
    s_next_pc = pc + len;
    if (len != 4u || !armv81m_claims(w0, w1)) {
        return n;
    }
    text[0] = '\0';
    if ((w0 & 0xEC00u) == 0xEC00u) {
        const uint32_t w = (w0 << 16) | w1;
        const mve_insn_t d = armv81m_mve_decode(w);

        mine = d.row != NULL;
        if (mine) {
            vector(&o, w, d);
            if (block.mask != 0u) {
                cc = block.inverted ? "e" : "t";
            }
            if ((d.row->op == MVE_VCMP || d.row->op == MVE_VCMPF ||
                 d.row->op == MVE_VPST) &&
                block_mask(w) != 0u) {
                s_vpt = (vpt_t){block_mask(w), false};
            }
        } else {
            mine = buf[0] == '.' && scalar_fp(&o, w0, w1);
        }
    } else if ((w0 & 0xFFDFu) == 0xE89Fu) {
        clrm(&o, w1);
        mine = true;
    } else if ((w0 & 0xF800u) == 0xF000u) {
        const uint32_t w = (w0 << 16) | w1;
        const mve_insn_t d = armv81m_mve_decode(w);

        if (d.row != NULL) { /* VCTP */
            vector(&o, w, d);
            mine = true;
        } else {
            mine = loops(&o, w0, w1, pc);
        }
    } else if (bit(w1, 15) && (w1 & 15u) != 13u) {
        static const char *const k_sel[4] = {"csel", "csinc", "csinv", "csneg"};
        const uint32_t rn = w0 & 15u;
        const uint32_t rm = w1 & 15u;

        put(&o, "%s %s, %s, %s, %s", k_sel[field(w1, 12, 2)],
            k_reg[field(w1, 8, 4)], rn == 15u ? "zr" : k_reg[rn],
            rm == 15u ? "zr" : k_reg[rm], k_cond[field(w1, 4, 4)]);
        mine = true;
    } else {
        mine = shifts(&o, w0, w1);
    }
    return mine ? with_suffix(buf, buflen, text, cc) : n;
}

#endif /* ARMV7M_ENABLE_DISASM */
