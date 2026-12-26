/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_disasm.c - the instruction as objdump prints it. The decode is
 * m68k_decode's own, so what is compared with binutils is that; this file
 * only spells it.
 */

#include "m68k/m68k_disasm.h"
#include "m68k/m68k_decode.h"
#if M68K_020
#include "m68k/m68k_cpu.h"
#include "m68k/m68k_fpcir.h"
#endif

#if M68K_ENABLE_DISASM

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    const uint16_t *w;
    unsigned n;  /* words given            */
    unsigned at; /* the next one to read   */
    uint32_t pc;
    uint32_t model; /* 0, the 68000 (m68k_model_t) */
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

/* An index register, its size and, where there is one, its scale. */
static void index_reg(out_t *o, uint32_t e)
{
    ch(o, ',');
    reg(o, e >> 12);
    str(o, (e & 0x0800u) != 0u ? ":l" : ":w");
    if (o->model != 0u && (e & 0x0600u) != 0u) {
        ch(o, ':');
        ch(o, (char)('0' + (char)(1u << ((e >> 9) & 3u))));
    }
}

/* None, a word or a long word, by a size field; its value, or what is said
 * where the caller has not given it. */
static bool displacement(out_t *o, uint32_t size, uint32_t *v)
{
    uint32_t lo;

    *v = 0u;
    if (size < 2u) {
        return true;
    }
    if (!next(o, v)) {
        return false;
    }
    if (size == 2u) {
        *v = (uint32_t)emu_sext(*v, 16u);
        return true;
    }
    if (!next(o, &lo)) {
        return false;
    }
    *v = (*v << 16) | lo;
    return true;
}

/* The full format (PRM 2.3): the parts left out are not printed, but for a
 * displacement, which is 0. */
static void full_format(out_t *o, uint32_t base, bool is_pc, uint32_t at, uint32_t e)
{
    const bool index = (e & 0x40u) == 0u;
    const bool bare = (e & 0x80u) != 0u;
    uint32_t v;
    const bool have = displacement(o, (e >> 4) & 3u, &v);

    if (is_pc) {
        str(o, bare ? "%zpc" : "%pc");
    } else if (!bare) {
        reg(o, M68K_A0 + base);
    }
    str(o, "@(");
    if (!have) {
        str(o, "????");
    } else if (is_pc && !bare) {
        addr(o, at + v);
    } else {
        dec(o, (int32_t)v);
    }
    if (index && (e & 4u) == 0u) {
        index_reg(o, e);
    }
    if ((e & 7u) != 0u) {
        const bool all = displacement(o, e & 3u, &v);

        str(o, ")@(");
        if (all) {
            dec(o, (int32_t)v);
        } else {
            str(o, "????");
        }
        if (index && (e & 4u) != 0u) {
            index_reg(o, e);
        }
    }
    ch(o, ')');
}

/* A base and an index. */
static void indexed(out_t *o, uint32_t base, bool is_pc)
{
    const uint32_t at = o->pc + 2u * o->at;
    uint32_t e = 0u;
    const bool have = next(o, &e);

    if (have && o->model != 0u && (e & 0x0100u) != 0u) {
        full_format(o, base, is_pc, at, e);
        return;
    }
    if (is_pc) {
        str(o, "%pc");
    } else {
        reg(o, M68K_A0 + base);
    }
    str(o, "@(");
    if (!have) {
        str(o, "????");
        ch(o, ')');
        return;
    }
    if (is_pc) {
        addr(o, at + (uint32_t)emu_sext(e & 0xFFu, 8u));
    } else {
        dec(o, emu_sext(e & 0xFFu, 8u));
    }
    index_reg(o, e);
    ch(o, ')');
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
        indexed(o, r, false);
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
        indexed(o, 0u, true);
        return;
    default:
        immediate(o, d->size);
        return;
    }
}

/* MOVEM's list, in runs: %d7-%a0 is one, to objdump. */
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
        while (end + 1u < M68K_NREGS && ((mask >> (end + 1u)) & 1u) != 0u) {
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

static void branch_target(out_t *o, uint32_t at, uint32_t size)
{
    uint32_t v;

    if (displacement(o, (size == 4u) ? 3u : 2u, &v)) {
        addr(o, at + v);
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

#if M68K_020

static void comma(out_t *o)
{
    ch(o, ',');
}

static void size_letter(out_t *o, uint32_t size)
{
    ch(o, (size == 1u) ? 'b' : (size == 2u) ? 'w' : 'l');
}

/* A bit field's offset or width: a number, or a data register. */
static void field(out_t *o, uint32_t v, bool in_reg)
{
    comma(o);
    if (in_reg) {
        reg(o, v & 7u);
    } else {
        dec(o, (int32_t)v);
    }
}

/* The function code of the memory management instructions. */
static void function_code(out_t *o, uint32_t e)
{
    if ((e & 0x10u) != 0u) {
        ch(o, '#');
        dec(o, (int32_t)(e & 7u));
    } else if ((e & 0x08u) != 0u) {
        reg(o, e & 7u);
    } else {
        str(o, ((e & 1u) != 0u) ? "%dfc" : "%sfc");
    }
}

static void control_reg(out_t *o, uint32_t n)
{
    static const char *const k_low[8] = {"%sfc",  "%dfc",  "%cacr", "%tc",
                                         "%itt0", "%itt1", "%dtt0", "%dtt1"};
    static const char *const k_high[8] = {"%usp", "%vbr",   "%caar", "%msp",
                                          "%isp", "%mmusr", "%urp",  "%srp"};
    const bool is_040 = o->model == (uint32_t)M68K_MODEL_68040;

    if (n < (is_040 ? 8u : 3u)) {
        str(o, k_low[n]);
    } else if (n >= 0x800u && n < (is_040 ? 0x808u : 0x805u) && !(is_040 && n == 0x802u)) {
        str(o, k_high[n - 0x800u]);
    } else {
        str(o, "0x");
        hex(o, n, 3u);
    }
}

static void mmu(out_t *o, const m68k_insn_t *d, uint32_t e)
{
    static const char *const k_preg[8] = {"%tc", "", "%srp", "%crp", "", "", "", ""};
    uint32_t size;
    const m68030_mmu_op_t op = m68030_mmu_decode(e, &size);

    switch (op) {
    case M68030_MMU_PMOVE: {
        const bool out = (e & 0x0200u) != 0u;
        const uint32_t kind = e >> 13;
        const char *const name = (kind == 3u)   ? "%psr"
                                 : (kind == 2u) ? k_preg[(e >> 10) & 7u]
                                 : ((e & 0x0400u) != 0u) ? "%tt1"
                                                         : "%tt0";

        str(o, ((e & 0x0100u) != 0u) ? "pmovefd " : "pmove ");
        if (out) {
            str(o, name);
            comma(o);
        }
        operand(o, d, d->dst);
        if (!out) {
            comma(o);
            str(o, name);
        }
        return;
    }
    case M68030_MMU_PFLUSHA:
        str(o, "pflusha");
        return;
    case M68030_MMU_PFLUSH:
        str(o, "pflush ");
        function_code(o, e);
        str(o, ",#");
        dec(o, (int32_t)((e >> 5) & 7u));
        if ((e & 0x0800u) != 0u) {
            comma(o);
            operand(o, d, d->dst);
        }
        return;
    case M68030_MMU_PLOAD:
        str(o, ((e & 0x0200u) != 0u) ? "ploadr " : "ploadw ");
        function_code(o, e);
        comma(o);
        operand(o, d, d->dst);
        return;
    case M68030_MMU_PTEST:
        str(o, ((e & 0x0200u) != 0u) ? "ptestr " : "ptestw ");
        function_code(o, e);
        comma(o);
        operand(o, d, d->dst);
        comma(o);
        dec(o, (int32_t)((e >> 10) & 7u));
        if ((e & 0x0100u) != 0u) {
            comma(o);
            reg(o, M68K_A0 + ((e >> 5) & 7u));
        }
        return;
    default:
        str(o, ".short 0x");
        hex(o, d->raw, 4u);
        return;
    }
}

static void fp_reg(out_t *o, uint32_t n)
{
    str(o, "%fp");
    ch(o, (char)('0' + (char)(n & 7u)));
}

/* The coprocessor's data registers, FP0's bit the leftmost of eight. */
static void fp_list(out_t *o, uint32_t mask)
{
    bool first = true;

    if (mask == 0u) {
        str(o, "#0");
        return;
    }
    for (uint32_t r = 0u; r < 8u; r++) {
        uint32_t end = r;

        if (((mask >> (7u - r)) & 1u) == 0u) {
            continue;
        }
        while (end < 7u && ((mask >> (6u - end)) & 1u) != 0u) {
            end++;
        }
        if (!first) {
            ch(o, '/');
        }
        first = false;
        fp_reg(o, r);
        if (end != r) {
            ch(o, '-');
            fp_reg(o, end);
        }
        r = end;
    }
}

static void fp_control_list(out_t *o, uint32_t select)
{
    bool first = true;

    for (uint32_t bit = 1u; bit <= 4u; bit <<= 1) {
        if ((select & bit) != 0u) {
            if (!first) {
                ch(o, '/');
            }
            first = false;
            str(o, (bit == 1u) ? "%fpiar" : (bit == 2u) ? "%fpsr" : "%fpcr");
        }
    }
}

/* An operand of the coprocessor's, whose immediate has its format's length. */
static void fp_operand(out_t *o, const m68k_insn_t *d, uint32_t bytes, bool number)
{
    if (d->dst != M68K_EA_IMM) {
        operand(o, d, d->dst);
    } else if (number) {
        immediate(o, bytes);
    } else {
        str(o, "#0x");
        for (uint32_t i = 0u; i < bytes; i += 2u) {
            uint32_t v;

            if (next(o, &v)) {
                hex(o, v, 4u);
            } else {
                str(o, "????");
            }
        }
    }
}

/* What each operation is called; one the coprocessor does not name has no
 * spelling. */
static const char *fp_name(uint32_t op, uint32_t model)
{
    static const char *const k[0x3B] = {
        [0x00] = "fmove",   [0x01] = "fint",    [0x02] = "fsinh",   [0x03] = "fintrz",
        [0x04] = "fsqrt",   [0x06] = "flognp1", [0x08] = "fetoxm1", [0x09] = "ftanh",
        [0x0A] = "fatan",   [0x0C] = "fasin",   [0x0D] = "fatanh",  [0x0E] = "fsin",
        [0x0F] = "ftan",    [0x10] = "fetox",   [0x11] = "ftwotox", [0x12] = "ftentox",
        [0x14] = "flogn",   [0x15] = "flog10",  [0x16] = "flog2",   [0x18] = "fabs",
        [0x19] = "fcosh",   [0x1A] = "fneg",    [0x1C] = "facos",   [0x1D] = "fcos",
        [0x1E] = "fgetexp", [0x1F] = "fgetman", [0x20] = "fdiv",    [0x21] = "fmod",
        [0x22] = "fadd",    [0x23] = "fmul",    [0x24] = "fsgldiv", [0x25] = "frem",
        [0x26] = "fscale",  [0x27] = "fsglmul", [0x28] = "fsub",    [0x30] = "fsincos",
        [0x31] = "fsincos", [0x32] = "fsincos", [0x33] = "fsincos", [0x34] = "fsincos",
        [0x35] = "fsincos", [0x36] = "fsincos", [0x37] = "fsincos", [0x38] = "fcmp",
        [0x3A] = "ftst",
    };
    /* a 68040's, whose result is rounded to one format whatever FPCR says */
    static const char *const k_rounded[0x40] = {
        [0x00] = "fsmove", [0x01] = "fssqrt", [0x04] = "fdmove", [0x05] = "fdsqrt",
        [0x18] = "fsabs",  [0x1A] = "fsneg",  [0x1C] = "fdabs",  [0x1E] = "fdneg",
        [0x20] = "fsdiv",  [0x22] = "fsadd",  [0x23] = "fsmul",  [0x24] = "fddiv",
        [0x26] = "fdadd",  [0x27] = "fdmul",  [0x28] = "fssub",  [0x2C] = "fdsub",
    };

    if (op >= 0x40u && op < 0x80u && model == (uint32_t)M68K_MODEL_68040) {
        return k_rounded[op - 0x40u];
    }
    return (op < 0x3Bu) ? k[op] : NULL;
}

/* Whether an operand of that length can be read there. */
static bool fp_reads(uint32_t ea, uint32_t bytes)
{
    return (M68K_EA_MODE(ea) == 0u) ? bytes <= 4u
                                    : M68K_EA_MODE(ea) != 1u && ea <= M68K_EA_IMM;
}

static void fp_general(out_t *o, const m68k_insn_t *d, uint32_t cmd)
{
    static const char k_format[8] = {'l', 's', 'x', 'p', 'w', 'd', 'b', 'p'};
    const uint32_t class = cmd >> 13;
    const uint32_t from = (cmd >> 10) & 7u;
    const uint32_t to = (cmd >> 7) & 7u;
    const bool number = from == 0u || from == 4u || from == 6u; /* an integer */

    switch (class) {
    case M68K_FPC_REG:
    case M68K_FPC_EA: {
        const uint32_t op = cmd & 0x7Fu;
        const char *const name = fp_name(op, o->model);

        if (m68k_fpu_is_constant(cmd)) {
            if (d->dst != 0u) {
                break;
            }
            str(o, "fmovecrx #");
            dec(o, (int32_t)op);
            comma(o);
            fp_reg(o, to);
            return;
        }
        if (name == NULL ||
            (class == M68K_FPC_EA && !fp_reads(d->dst, m68k_fpu_bytes[from]))) {
            break;
        }
        str(o, name);
        ch(o, (class == M68K_FPC_REG) ? 'x' : k_format[from]);
        ch(o, ' ');
        if (class == M68K_FPC_REG) {
            fp_reg(o, from);
        } else {
            fp_operand(o, d, m68k_fpu_bytes[from], number);
        }
        if (op == 0x3Au) {
            return; /* a test has one operand */
        }
        if (op >= 0x30u && op < 0x38u) {
            comma(o);
            fp_reg(o, op);
        }
        comma(o);
        fp_reg(o, to);
        return;
    }
    case M68K_FPC_STORE:
        if (!fp_reads(d->dst, m68k_fpu_bytes[from]) || d->dst > M68K_EA_ABS_L) {
            break;
        }
        str(o, "fmove");
        ch(o, k_format[from]);
        ch(o, ' ');
        fp_reg(o, to);
        comma(o);
        operand(o, d, d->dst);
        if (from == 3u) {
            str(o, "{#");
            dec(o, emu_sext(cmd & 0x7Fu, 7u));
            ch(o, '}');
        } else if (from == 7u) {
            comma(o);
            reg(o, (cmd >> 4) & 7u);
        }
        return;
    case M68K_FPC_CR_IN:
    case M68K_FPC_CR_OUT: {
        const uint32_t select = (from == 0u) ? 1u : from;
        const uint32_t n = (uint32_t)__builtin_popcount(select);

        str(o, (n > 1u) ? "fmoveml " : "fmovel ");
        if (class == M68K_FPC_CR_OUT) {
            fp_control_list(o, select);
            comma(o);
            operand(o, d, d->dst);
        } else {
            fp_operand(o, d, 4u * n, n == 1u);
            comma(o);
            fp_control_list(o, select);
        }
        return;
    }
    case M68K_FPC_MOVEM_IN:
    case M68K_FPC_MOVEM_OUT: {
        const bool out = class == M68K_FPC_MOVEM_OUT;
        uint32_t list = cmd & 0xFFu;

        if ((cmd & 0x1000u) == 0u) { /* FP7's bit the leftmost */
            uint32_t v = 0u;

            for (uint32_t i = 0u; i < 8u; i++) {
                v |= ((list >> i) & 1u) << (7u - i);
            }
            list = v;
        }
        str(o, "fmovemx ");
        for (uint32_t side = 0u; side < 2u; side++) {
            if ((side == 0u) != out) {
                operand(o, d, d->dst);
            } else if ((cmd & 0x0800u) != 0u) {
                reg(o, (cmd >> 4) & 7u);
            } else {
                fp_list(o, list);
            }
            if (side == 0u) {
                comma(o);
            }
        }
        return;
    }
    default:
        break;
    }
    str(o, ".short 0x");
    hex(o, d->raw, 4u);
}

static const char k_fp_cond[32][5] = {
    "f",  "eq",  "ogt", "oge", "olt", "ole", "ogl", "or",  "un",  "ueq", "ugt",
    "uge", "ult", "ule", "ne",  "t",   "sf",  "seq", "gt",  "ge",  "lt",  "le",
    "gl", "gle", "ngle", "ngl", "nle", "nlt", "nge", "ngt", "sne", "st"};

/* Those with a word that says more before any operand's own. */
static bool has_second(uint32_t op)
{
    switch ((m68k_op_t)op) {
    case M68K_OP_BKPT:
    case M68K_OP_RTD:
    case M68K_OP_EXTB:
    case M68K_OP_MOVE_FROM_CCR:
    case M68K_OP_TRAPCC:
    case M68K_OP_CP_BCC:
    case M68K_OP_CP_SAVE:
    case M68K_OP_CP_RESTORE:
    case M68K_OP_MOVE16:
    case M68K_OP_CACHE:
    case M68K_OP_PFLUSH_040:
    case M68K_OP_PTEST_040:
        return false;
    default:
        return true;
    }
}

/* A 68040's own. */
static void own_040(out_t *o, const m68k_insn_t *d)
{
    static const char *const k_flush[4] = {"pflushn ", "pflush ", "pflushan", "pflusha"};
    static const char *const k_cache[4] = {"nc", "dc", "ic", "bc"};
    uint32_t e = 0u;

    switch ((m68k_op_t)d->op) {
    case M68K_OP_MOVE16:
        str(o, "move16 ");
        operand(o, d, d->src);
        comma(o);
        if (d->dst != M68K_EA_NONE) {
            operand(o, d, d->dst);
        } else if (next(o, &e)) {
            operand(o, d, M68K_EA(3u, (e >> 12) & 7u));
        } else {
            str(o, "????");
        }
        return;
    case M68K_OP_CACHE:
        str(o, ((d->raw & 0x20u) != 0u) ? "cpush" : "cinv");
        ch(o, " lpa"[(d->raw >> 3) & 3u]);
        ch(o, ' ');
        str(o, k_cache[(d->raw >> 6) & 3u]);
        if (d->dst != M68K_EA_NONE) {
            comma(o);
        }
        break;
    case M68K_OP_PFLUSH_040:
        str(o, k_flush[(d->raw >> 3) & 3u]);
        break;
    default:
        str(o, ((d->raw & 0x20u) != 0u) ? "ptestr " : "ptestw ");
        break;
    }
    if (d->dst != M68K_EA_NONE) {
        operand(o, d, d->dst);
    }
}

/* The instructions a 68000 has not got. False for one it has. */
static bool later(out_t *o, const m68k_insn_t *d, uint32_t pc)
{
    uint32_t e = 0u;

    if (d->op < (uint8_t)M68K_OP_BKPT) {
        return false;
    }
    if (has_second(d->op) && !next(o, &e)) {
        str(o, m68k_op_name(d->op));
        str(o, " ????");
        return true;
    }
    switch ((m68k_op_t)d->op) {
    case M68K_OP_BKPT:
        str(o, "bkpt ");
        dec(o, d->quick);
        break;
    case M68K_OP_RTD:
        str(o, "rtd ");
        immediate(o, 2u);
        break;
    case M68K_OP_EXTB:
        str(o, "extbl ");
        reg(o, d->dst);
        break;
    case M68K_OP_MOVE_FROM_CCR:
        str(o, "movew %ccr,");
        operand(o, d, d->dst);
        break;
    case M68K_OP_MOVEC_FROM:
        str(o, "movec ");
        control_reg(o, e & 0xFFFu);
        comma(o);
        reg(o, e >> 12);
        break;
    case M68K_OP_MOVEC_TO:
        str(o, "movec ");
        reg(o, e >> 12);
        comma(o);
        control_reg(o, e & 0xFFFu);
        break;
    case M68K_OP_MOVES: {
        const bool store = (e & 0x0800u) != 0u;

        str(o, "moves");
        size_letter(o, d->size);
        ch(o, ' ');
        if (store) {
            reg(o, e >> 12);
            comma(o);
        }
        operand(o, d, d->dst);
        if (!store) {
            comma(o);
            reg(o, e >> 12);
        }
        break;
    }
    case M68K_OP_MUL_L:
    case M68K_OP_DIV_L: {
        const bool wide = (e & 0x0400u) != 0u;
        const bool div = d->op == (uint8_t)M68K_OP_DIV_L;

        str(o, div ? "div" : "mul");
        str(o, ((e & 0x0800u) != 0u) ? "sl" : "ul");
        str(o, (div && !wide) ? "l " : " ");
        operand(o, d, d->src);
        if (div || wide) {
            comma(o);
            reg(o, e & 7u);
        }
        comma(o);
        reg(o, (e >> 12) & 7u);
        break;
    }
    case M68K_OP_CHK2:
        str(o, ((e & 0x0800u) != 0u) ? "chk2" : "cmp2");
        size_letter(o, d->size);
        ch(o, ' ');
        operand(o, d, d->src);
        comma(o);
        reg(o, e >> 12);
        break;
    case M68K_OP_CAS:
        str(o, "cas");
        size_letter(o, d->size);
        ch(o, ' ');
        reg(o, e & 7u);
        comma(o);
        reg(o, (e >> 6) & 7u);
        comma(o);
        operand(o, d, d->dst);
        break;
    case M68K_OP_CAS2: {
        uint32_t e2 = 0u;

        str(o, "cas2");
        size_letter(o, d->size);
        ch(o, ' ');
        (void)next(o, &e2);
        reg(o, e & 7u);
        comma(o);
        reg(o, e2 & 7u);
        comma(o);
        reg(o, (e >> 6) & 7u);
        comma(o);
        reg(o, (e2 >> 6) & 7u);
        comma(o);
        for (uint32_t i = 0u; i < 2u; i++) {
            const uint32_t rn = ((i == 0u) ? e : e2) >> 12;

            if (i != 0u) {
                comma(o);
            }
            if (rn >= M68K_A0) {
                reg(o, rn);
                ch(o, '@');
            } else {
                str(o, "@(");
                reg(o, rn);
                ch(o, ')');
            }
        }
        break;
    }
    case M68K_OP_BFTST:
    case M68K_OP_BFEXTU:
    case M68K_OP_BFCHG:
    case M68K_OP_BFEXTS:
    case M68K_OP_BFCLR:
    case M68K_OP_BFFFO:
    case M68K_OP_BFSET:
    case M68K_OP_BFINS:
        str(o, m68k_op_name(d->op));
        ch(o, ' ');
        if (d->op == (uint8_t)M68K_OP_BFINS) {
            reg(o, (e >> 12) & 7u);
            comma(o);
        }
        operand(o, d, d->dst);
        field(o, (e >> 6) & 31u, (e & 0x0800u) != 0u);
        field(o, e & 31u, (e & 0x0020u) != 0u);
        if (d->op == (uint8_t)M68K_OP_BFEXTU || d->op == (uint8_t)M68K_OP_BFEXTS ||
            d->op == (uint8_t)M68K_OP_BFFFO) {
            comma(o);
            reg(o, (e >> 12) & 7u);
        }
        break;
    case M68K_OP_PACK:
    case M68K_OP_UNPK:
        str(o, (d->op == (uint8_t)M68K_OP_PACK) ? "pack " : "unpk ");
        operand(o, d, d->src);
        comma(o);
        operand(o, d, d->dst);
        str(o, ",#");
        dec(o, emu_sext(e, 16u));
        break;
    case M68K_OP_TRAPCC:
        str(o, "trap");
        str(o, k_cond[d->cond]);
        if (d->words > 1u) {
            size_letter(o, 2u * (d->words - 1u));
            ch(o, ' ');
            immediate(o, 2u * (d->words - 1u));
        }
        break;
    case M68K_OP_CP_GEN:
        if ((d->raw & 0x0E00u) == 0u) {
            mmu(o, d, e);
        } else {
            fp_general(o, d, e);
        }
        break;
    case M68K_OP_CP_SCC:
        str(o, "fs");
        str(o, k_fp_cond[e & 31u]);
        ch(o, ' ');
        operand(o, d, d->dst);
        break;
    case M68K_OP_CP_DBCC:
        str(o, "fdb");
        str(o, k_fp_cond[e & 31u]);
        ch(o, ' ');
        reg(o, d->src);
        comma(o);
        branch_target(o, pc + 4u, 2u);
        break;
    case M68K_OP_CP_TRAPCC:
        str(o, "ftrap");
        str(o, k_fp_cond[e & 31u]);
        if (d->words > 2u) {
            size_letter(o, 2u * (d->words - 2u));
            ch(o, ' ');
            immediate(o, 2u * (d->words - 2u));
        }
        break;
    case M68K_OP_CP_BCC:
        if (d->raw == 0xF280u && o->n > 1u && o->w[1] == 0u) {
            o->at++;
            str(o, "fnop");
            break;
        }
        if ((d->raw & 0x20u) != 0u) { /* no such predicate */
            str(o, ".short 0x");
            hex(o, d->raw, 4u);
            break;
        }
        str(o, "fb");
        str(o, k_fp_cond[d->raw & 31u]);
        str(o, (d->size == 4u) ? "l " : " ");
        branch_target(o, pc + 2u, d->size);
        break;
    case M68K_OP_MOVE16:
    case M68K_OP_CACHE:
    case M68K_OP_PFLUSH_040:
    case M68K_OP_PTEST_040:
        own_040(o, d);
        break;
    default:
        str(o, (d->op == (uint8_t)M68K_OP_CP_SAVE) ? "fsave " : "frestore ");
        operand(o, d, (d->op == (uint8_t)M68K_OP_CP_SAVE) ? d->dst : d->src);
        break;
    }
    return true;
}

#endif /* M68K_020 */

static size_t disasm(char *buf, size_t buflen, uint32_t pc, const uint16_t *w, unsigned nwords,
                     uint32_t model)
{
    out_t out = {.buf = buf, .cap = buflen, .w = w, .n = nwords, .at = 1u, .pc = pc,
                 .model = model};
    out_t *const o = &out;
    m68k_insn_t d;

    if (buflen == 0u) {
        return 0u;
    }
    if (nwords == 0u) {
        buf[0] = '\0';
        return 0u;
    }
#if M68K_020
    if (model != 0u) {
        m68020_decode(w[0], (m68k_model_t)model, &d);
        if (later(o, &d, pc)) {
            goto done;
        }
    } else
#endif
    {
        m68k_decode(w[0], &d);
    }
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
        ch(o, (d.size == 1u) ? 's' : (d.size == 2u) ? 'w' : 'l');
        ch(o, ' ');
        if (d.size == 1u) {
            addr(o, pc + 2u + (uint32_t)d.quick);
        } else {
            branch_target(o, pc + 2u, d.size);
        }
        goto done;
    case M68K_OP_DBCC:
        str(o, "db");
        str(o, k_cond[d.cond]);
        ch(o, ' ');
        operand(o, &d, d.src);
        ch(o, ',');
        branch_target(o, pc + 2u, 2u);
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

static size_t disasm(char *buf, size_t buflen, uint32_t pc, const uint16_t *w, unsigned nwords,
                     uint32_t model)
{
    (void)model;
    (void)pc;
    (void)w;
    (void)nwords;
    if (buflen != 0u) {
        buf[0] = '\0';
    }
    return 0u;
}

#endif

size_t m68k_disasm_words(char *buf, size_t buflen, uint32_t pc, const uint16_t *w,
                         unsigned nwords)
{
    return disasm(buf, buflen, pc, w, nwords, 0u);
}

/* The four words a hook is given. */
static size_t hooked(char *buf, size_t buflen, uint32_t pc, uint64_t insn, unsigned len,
                     uint32_t model)
{
    const uint16_t w[4] = {(uint16_t)insn, (uint16_t)(insn >> 16), (uint16_t)(insn >> 32),
                           (uint16_t)(insn >> 48)};
    const unsigned n = len / 2u;

    return disasm(buf, buflen, pc, w, (n > 4u) ? 4u : n, model);
}

size_t m68k_disasm(char *buf, size_t buflen, uint32_t pc, uint64_t insn, unsigned len)
{
    return hooked(buf, buflen, pc, insn, len, 0u);
}

#if M68K_020
size_t m68020_disasm_words(char *buf, size_t buflen, uint32_t pc, const uint16_t *w,
                           unsigned nwords, m68k_model_t model)
{
    return disasm(buf, buflen, pc, w, nwords, (uint32_t)model);
}

size_t m68020_disasm(char *buf, size_t buflen, uint32_t pc, uint64_t insn, unsigned len)
{
    return hooked(buf, buflen, pc, insn, len, M68K_MODEL_68020);
}

size_t m68030_disasm(char *buf, size_t buflen, uint32_t pc, uint64_t insn, unsigned len)
{
    return hooked(buf, buflen, pc, insn, len, M68K_MODEL_68030);
}

size_t m68040_disasm(char *buf, size_t buflen, uint32_t pc, uint64_t insn, unsigned len)
{
    return hooked(buf, buflen, pc, insn, len, M68K_MODEL_68040);
}
#endif
