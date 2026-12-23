/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_disasm.c - the instruction as objdump prints it. The decode is
 * m68k_decode's own, so what is compared with binutils is that; this file
 * only spells it.
 */

#include "m68k/m68k_disasm.h"
#include "m68k/m68k_decode.h"

#if M68K_ENABLE_DISASM

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    const uint16_t *w;
    unsigned n;  /* words given            */
    unsigned at; /* the next one to read   */
    uint32_t pc;
} out_t;

static void ch(out_t *o, char c)
{
    if (o->len + 1u < o->cap) {
        o->buf[o->len] = c;
        o->len++;
    }
}

static void str(out_t *o, const char *s)
{
    while (*s != '\0') {
        ch(o, *s++);
    }
}

static void hex(out_t *o, uint32_t v, unsigned digits)
{
    for (unsigned i = digits; i-- > 0u;) {
        ch(o, "0123456789abcdef"[(v >> (4u * i)) & 15u]);
    }
}

/* 0x and no leading zeros, as addresses are printed. */
static void addr(out_t *o, uint32_t v)
{
    unsigned digits = 1u;

    while (digits < 8u && (v >> (4u * digits)) != 0u) {
        digits++;
    }
    str(o, "0x");
    hex(o, v, digits);
}

static void dec(out_t *o, int32_t v)
{
    char t[12];
    unsigned n = 0u;
    uint32_t u = (v < 0) ? 0u - (uint32_t)v : (uint32_t)v;

    if (v < 0) {
        ch(o, '-');
    }
    do {
        t[n++] = (char)('0' + (char)(u % 10u));
        u /= 10u;
    } while (u != 0u);
    while (n > 0u) {
        ch(o, t[--n]);
    }
}

/* The next extension word; false once the caller gave no more. */
static bool next(out_t *o, uint32_t *v)
{
    if (o->at < o->n) {
        *v = o->w[o->at++];
        return true;
    }
    o->at++;
    return false;
}

static void reg(out_t *o, uint32_t r)
{
    static const char *const k[M68K_NREGS] = {
        "%d0", "%d1", "%d2", "%d3", "%d4", "%d5", "%d6", "%d7",
        "%a0", "%a1", "%a2", "%a3", "%a4", "%a5", "%fp", "%sp",
    };

    str(o, k[r & 15u]);
}

static void immediate(out_t *o, uint32_t size)
{
    uint32_t v;
    uint32_t lo;

    ch(o, '#');
    if (!next(o, &v)) {
        str(o, "????");
        return;
    }
    if (size == 1u) {
        dec(o, emu_sext(v & 0xFFu, 8u));
    } else if (size == 2u) {
        dec(o, emu_sext(v, 16u));
    } else if (next(o, &lo)) {
        dec(o, (int32_t)((v << 16) | lo));
    } else {
        str(o, "0x");
        hex(o, v, 4u);
        str(o, "????");
    }
}

/* The base is in the text already; what an index adds to it. */
static void indexed(out_t *o, bool is_pc)
{
    const uint32_t at = o->pc + 2u * o->at;
    uint32_t e;

    str(o, "@(");
    if (!next(o, &e)) {
        str(o, "????");
        ch(o, ')');
        return;
    }
    if (is_pc) {
        addr(o, at + (uint32_t)emu_sext(e & 0xFFu, 8u));
    } else {
        dec(o, emu_sext(e & 0xFFu, 8u));
    }
    ch(o, ',');
    reg(o, e >> 12);
    str(o, (e & 0x0800u) != 0u ? ":l)" : ":w)");
}

static void operand(out_t *o, const m68k_insn_t *d, uint32_t ea)
{
    const uint32_t r = M68K_EA_REG(ea);
    uint32_t v;
    uint32_t lo;

    switch (M68K_EA_MODE(ea)) {
    case 0:
        reg(o, r);
        return;
    case 1:
        reg(o, M68K_A0 + r);
        return;
    case 2:
        reg(o, M68K_A0 + r);
        ch(o, '@');
        return;
    case 3:
        reg(o, M68K_A0 + r);
        str(o, "@+");
        return;
    case 4:
        reg(o, M68K_A0 + r);
        str(o, "@-");
        return;
    case 5:
        reg(o, M68K_A0 + r);
        str(o, "@(");
        if (next(o, &v)) {
            dec(o, emu_sext(v, 16u));
        } else {
            str(o, "????");
        }
        ch(o, ')');
        return;
    case 6:
        reg(o, M68K_A0 + r);
        indexed(o, false);
        return;
    case 7:
        break;
    default: /* quick; "none" prints nothing and is not asked */
        ch(o, '#');
        dec(o, d->quick);
        return;
    }
    switch (ea) {
    case M68K_EA_ABS_W:
        if (next(o, &v)) {
            addr(o, (uint32_t)emu_sext(v, 16u));
        } else {
            str(o, "0x????");
        }
        return;
    case M68K_EA_ABS_L:
        if (!next(o, &v)) {
            str(o, "0x????????");
        } else if (next(o, &lo)) {
            addr(o, (v << 16) | lo);
        } else {
            str(o, "0x");
            hex(o, v, 4u);
            str(o, "????");
        }
        return;
    case M68K_EA_PC_DISP: {
        const uint32_t at = o->pc + 2u * o->at;

        str(o, "%pc@(");
        if (next(o, &v)) {
            addr(o, at + (uint32_t)emu_sext(v, 16u));
        } else {
            str(o, "????");
        }
        ch(o, ')');
        return;
    }
    case M68K_EA_PC_INDEX:
        str(o, "%pc");
        indexed(o, true);
        return;
    default:
        immediate(o, d->size);
        return;
    }
}

/* MOVEM's list: runs, broken between the data and address registers. */
static void reg_list(out_t *o, uint32_t mask)
{
    bool first = true;

    if (mask == 0u) {
        str(o, "#0");
        return;
    }
    for (uint32_t r = 0u; r < M68K_NREGS; r++) {
        uint32_t end = r;

        if (((mask >> r) & 1u) == 0u) {
            continue;
        }
        while (end + 1u < M68K_NREGS && end != 7u && ((mask >> (end + 1u)) & 1u) != 0u) {
            end++;
        }
        if (!first) {
            ch(o, '/');
        }
        first = false;
        reg(o, r);
        if (end != r) {
            ch(o, '-');
            reg(o, end);
        }
        r = end;
    }
}

/* -(An) stores its list from A7 down, and numbers the bits so. */
static uint32_t reversed(uint32_t mask)
{
    uint32_t v = 0u;

    for (uint32_t i = 0u; i < M68K_NREGS; i++) {
        v |= ((mask >> i) & 1u) << (15u - i);
    }
    return v;
}

static const char k_cond[16][3] = {"t",  "f",  "hi", "ls", "cc", "cs", "ne", "eq",
                                   "vc", "vs", "pl", "mi", "ge", "lt", "gt", "le"};

static void branch_target(out_t *o, uint32_t at)
{
    uint32_t v;

    if (next(o, &v)) {
        addr(o, at + (uint32_t)emu_sext(v, 16u));
    } else {
        str(o, "????");
    }
}

/* What objdump calls it, less the size letter. */
static const char *mnemonic(const m68k_insn_t *d)
{
    switch ((m68k_op_t)d->op) {
    case M68K_OP_MOVEM_TO_MEM:
    case M68K_OP_MOVEM_TO_REG:
        return "movem";
    case M68K_OP_MOVEP_TO_MEM:
    case M68K_OP_MOVEP_TO_REG:
        return "movep";
    case M68K_OP_MOVE_TO_CCR:
    case M68K_OP_MOVE_TO_SR:
    case M68K_OP_MOVE_FROM_SR:
    case M68K_OP_MOVE_TO_USP:
    case M68K_OP_MOVE_FROM_USP:
        return "move";
    case M68K_OP_ANDI_CCR:
    case M68K_OP_ANDI_SR:
        return "andi";
    case M68K_OP_ORI_CCR:
    case M68K_OP_ORI_SR:
        return "ori";
    case M68K_OP_EORI_CCR:
    case M68K_OP_EORI_SR:
        return "eori";
    case M68K_OP_ADD:
    case M68K_OP_ADDA:
    case M68K_OP_SUB:
    case M68K_OP_SUBA:
    case M68K_OP_CMP:
    case M68K_OP_AND:
    case M68K_OP_OR:
    case M68K_OP_EOR:
        break; /* the immediate, quick and memory forms: below */
    default:
        return m68k_op_name(d->op);
    }
    if (d->src == M68K_EA_QUICK) {
        return (d->op == M68K_OP_ADD || d->op == M68K_OP_ADDA) ? "addq" : "subq";
    }
    if ((d->raw >> 12) == 0u) {
        switch ((m68k_op_t)d->op) {
        case M68K_OP_ADD:
            return "addi";
        case M68K_OP_SUB:
            return "subi";
        case M68K_OP_CMP:
            return "cmpi";
        case M68K_OP_AND:
            return "andi";
        case M68K_OP_OR:
            return "ori";
        default:
            return "eori";
        }
    }
    if (d->op == M68K_OP_CMP && M68K_EA_MODE(d->dst) == 3u) {
        return "cmpm";
    }
    return m68k_op_name(d->op);
}

/* These carry no size letter: it is implied, or there is none. */
static bool sizeless(uint32_t op)
{
    switch ((m68k_op_t)op) {
    case M68K_OP_MOVEQ:
    case M68K_OP_LEA:
    case M68K_OP_PEA:
    case M68K_OP_EXG:
    case M68K_OP_SWAP:
    case M68K_OP_ABCD:
    case M68K_OP_SBCD:
    case M68K_OP_NBCD:
    case M68K_OP_TAS:
    case M68K_OP_BTST:
    case M68K_OP_BCHG:
    case M68K_OP_BCLR:
    case M68K_OP_BSET:
    case M68K_OP_STOP:
        return true;
    default:
        return false;
    }
}

size_t m68k_disasm_words(char *buf, size_t buflen, uint32_t pc, const uint16_t *w,
                         unsigned nwords)
{
    out_t out = {.buf = buf, .cap = buflen, .w = w, .n = nwords, .at = 1u, .pc = pc};
    out_t *const o = &out;
    m68k_insn_t d;

    if (buflen == 0u) {
        return 0u;
    }
    if (nwords == 0u) {
        buf[0] = '\0';
        return 0u;
    }
    m68k_decode(w[0], &d);
    switch ((m68k_op_t)d.op) {
    case M68K_OP_ILLEGAL:
    case M68K_OP_LINE_A:
    case M68K_OP_LINE_F:
        if (d.raw == 0x4AFCu) {
            str(o, "illegal");
        } else {
            str(o, ".short 0x");
            hex(o, d.raw, 4u);
        }
        goto done;
    case M68K_OP_BRA:
    case M68K_OP_BSR:
    case M68K_OP_BCC:
        ch(o, 'b');
        str(o, (d.op == M68K_OP_BRA)   ? "ra"
               : (d.op == M68K_OP_BSR) ? "sr"
                                       : k_cond[d.cond]);
        ch(o, (d.size == 1u) ? 's' : 'w');
        ch(o, ' ');
        if (d.size == 1u) {
            addr(o, pc + 2u + (uint32_t)d.quick);
        } else {
            branch_target(o, pc + 2u);
        }
        goto done;
    case M68K_OP_DBCC:
        str(o, "db");
        str(o, k_cond[d.cond]);
        ch(o, ' ');
        operand(o, &d, d.src);
        ch(o, ',');
        branch_target(o, pc + 2u);
        goto done;
    case M68K_OP_SCC:
        ch(o, 's');
        str(o, k_cond[d.cond]);
        ch(o, ' ');
        operand(o, &d, d.dst);
        goto done;
    default:
        break;
    }

    str(o, mnemonic(&d));
    if (d.size != 0u && !sizeless(d.op)) {
        ch(o, (d.size == 1u) ? 'b' : (d.size == 2u) ? 'w' : 'l');
    }

    switch ((m68k_op_t)d.op) {
    case M68K_OP_MOVEM_TO_MEM:
    case M68K_OP_MOVEM_TO_REG: {
        const bool store = d.op == M68K_OP_MOVEM_TO_MEM;
        const uint32_t ea = store ? d.dst : d.src;
        uint32_t mask = 0u;
        const bool have = next(o, &mask); /* before the mode's own words */

        ch(o, ' ');
        if (!store) {
            operand(o, &d, ea);
            ch(o, ',');
        }
        if (have) {
            reg_list(o, (M68K_EA_MODE(ea) == 4u) ? reversed(mask) : mask);
        } else {
            str(o, "????");
        }
        if (store) {
            ch(o, ',');
            operand(o, &d, ea);
        }
        goto done;
    }
    case M68K_OP_BTST:
    case M68K_OP_BCHG:
    case M68K_OP_BCLR:
    case M68K_OP_BSET:
        ch(o, ' ');
        if (d.src == M68K_EA_IMM) {
            immediate(o, 1u); /* the low byte of a word, whatever the operand */
        } else {
            operand(o, &d, d.src);
        }
        ch(o, ',');
        operand(o, &d, d.dst);
        goto done;
    case M68K_OP_MOVE_TO_CCR:
    case M68K_OP_ANDI_CCR:
    case M68K_OP_ORI_CCR:
    case M68K_OP_EORI_CCR:
        ch(o, ' ');
        operand(o, &d, d.src);
        str(o, ",%ccr");
        goto done;
    case M68K_OP_MOVE_TO_SR:
    case M68K_OP_ANDI_SR:
    case M68K_OP_ORI_SR:
    case M68K_OP_EORI_SR:
        ch(o, ' ');
        operand(o, &d, d.src);
        str(o, ",%sr");
        goto done;
    case M68K_OP_MOVE_FROM_SR:
        str(o, " %sr,");
        operand(o, &d, d.dst);
        goto done;
    case M68K_OP_MOVE_TO_USP:
        ch(o, ' ');
        operand(o, &d, d.src);
        str(o, ",%usp");
        goto done;
    case M68K_OP_MOVE_FROM_USP:
        str(o, " %usp,");
        operand(o, &d, d.dst);
        goto done;
    default:
        break;
    }
    if (d.src != M68K_EA_NONE || d.dst != M68K_EA_NONE) {
        ch(o, ' ');
    }
    if (d.src != M68K_EA_NONE &&
        !((d.raw >> 12) == 0xEu && ((d.raw >> 6) & 3u) == 3u)) { /* by one, unsaid */
        operand(o, &d, d.src);
        if (d.dst != M68K_EA_NONE) {
            ch(o, ',');
        }
    }
    if (d.dst != M68K_EA_NONE) {
        operand(o, &d, d.dst);
    }
done:
    buf[o->len] = '\0';
    return o->len;
}

#else

size_t m68k_disasm_words(char *buf, size_t buflen, uint32_t pc, const uint16_t *w,
                         unsigned nwords)
{
    (void)pc;
    (void)w;
    (void)nwords;
    if (buflen != 0u) {
        buf[0] = '\0';
    }
    return 0u;
}

#endif

size_t m68k_disasm(char *buf, size_t buflen, uint32_t pc, uint64_t insn, unsigned len)
{
    const uint16_t w[4] = {(uint16_t)insn, (uint16_t)(insn >> 16), (uint16_t)(insn >> 32),
                           (uint16_t)(insn >> 48)};
    const unsigned n = len / 2u;

    return m68k_disasm_words(buf, buflen, pc, w, (n > 4u) ? 4u : n);
}
