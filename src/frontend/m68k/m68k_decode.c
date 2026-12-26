/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_decode.c - the operation word (PRM section 8), for the plain 68000.
 *
 * One function a line -- the word's top four bits -- because that is how
 * the encoding is laid out, and inside a line the exceptions first: a
 * 68000 encoding is often another instruction's with an addressing mode
 * that instruction may not take. `OR Dn,<ea>` to a data register is SBCD,
 * `EOR Dn,(An)+`'s neighbour is CMPM, ADDQ of the size that is not one is
 * Scc, and Scc of an address register is DBcc. So a mode a line refuses is
 * asked about before it is refused, and what is left over is illegal by
 * name and never by falling through.
 */

#include "m68k_ea.h"

uint32_t m68k_ea_words(uint32_t ea, uint32_t size)
{
    switch (M68K_EA_MODE(ea)) {
    case 5:
    case 6:
        return 1u;
    case 7:
        if (ea == M68K_EA_ABS_L) {
            return 2u;
        }
        if (ea == M68K_EA_IMM) {
            return (size == 4u) ? 2u : 1u; /* a byte takes a word */
        }
        return 1u;
    default:
        return 0u; /* registers, (An) and its two, quick and none */
    }
}

/* A byte of an address register does not exist. */
static uint32_t all_but_an_byte(uint32_t size)
{
    return (size == 1u) ? (EM_ALL & ~EM_AN) : EM_ALL;
}

/* Bit operations, MOVEP and the immediates. */
static void line_0(uint32_t w, m68k_insn_t *d)
{
    static const uint8_t k_bit[4] = {M68K_OP_BTST, M68K_OP_BCHG, M68K_OP_BCLR,
                                     M68K_OP_BSET};
    const uint32_t ea = w & 0x3Fu;
    const uint32_t reg = (w >> 9) & 7u;
    const uint32_t ss = (w >> 6) & 3u;
    const bool dynamic = (w & 0x0100u) != 0u;

    if (dynamic && M68K_EA_MODE(ea) == 1u) {
        /* the bit number's register with an address register: MOVEP */
        const uint32_t mem = M68K_EA(5u, M68K_EA_REG(ea));
        const uint32_t size = ((ss & 1u) != 0u) ? 4u : 2u;

        if ((ss & 2u) != 0u) {
            set(d, M68K_OP_MOVEP_TO_MEM, size, M68K_EA_DN(reg), mem);
        } else {
            set(d, M68K_OP_MOVEP_TO_REG, size, mem, M68K_EA_DN(reg));
        }
        return;
    }
    if (dynamic || reg == 4u) {
        /* BTST alone takes a source that cannot be written; an immediate
         * only with the number in a register. */
        const uint32_t may = (ss != 0u)  ? EM_DATA_ALT
                             : dynamic ? EM_DATA
                                         : (EM_DATA & ~EM_IMM);

        if (ea_in(ea, may)) {
            const uint32_t size = (M68K_EA_MODE(ea) == 0u) ? 4u : 1u;

            set(d, (m68k_op_t)k_bit[ss], size, dynamic ? M68K_EA_DN(reg) : M68K_EA_IMM,
                ea);
            if (!dynamic) {
                /* the number is a word whatever the operand's size */
                d->words = (uint8_t)(2u + m68k_ea_words(ea, size));
            }
        }
        return;
    }
    if (ss == 3u) {
        return; /* CMP2, CHK2, CAS: later parts' */
    }
    {
        static const uint8_t k_imm[8] = {M68K_OP_OR,      M68K_OP_AND, M68K_OP_SUB,
                                         M68K_OP_ADD,     M68K_OP_ILLEGAL,
                                         M68K_OP_EOR,     M68K_OP_CMP,
                                         M68K_OP_ILLEGAL /* MOVES */};
        const uint32_t size = k_size[ss];

        if (ea == M68K_EA_IMM && ss < 2u && (reg == 0u || reg == 1u || reg == 5u)) {
            /* the immediate as a destination: the condition codes for a
             * byte, the status register for a word */
            const m68k_op_t ccr = (reg == 0u)   ? M68K_OP_ORI_CCR
                                  : (reg == 1u) ? M68K_OP_ANDI_CCR
                                                : M68K_OP_EORI_CCR;
            const m68k_op_t sr = (reg == 0u)   ? M68K_OP_ORI_SR
                                 : (reg == 1u) ? M68K_OP_ANDI_SR
                                               : M68K_OP_EORI_SR;

            set(d, (ss == 0u) ? ccr : sr, size, M68K_EA_IMM, M68K_EA_NONE);
            return;
        }
        if (k_imm[reg] != (uint8_t)M68K_OP_ILLEGAL && ea_in(ea, EM_DATA_ALT)) {
            set(d, (m68k_op_t)k_imm[reg], size, M68K_EA_IMM, ea);
        }
    }
}

/* MOVE: the destination's mode and register are the other way round. */
static void line_move(uint32_t w, m68k_insn_t *d)
{
    static const uint8_t k_move_size[4] = {0u, 1u, 4u, 2u};
    const uint32_t size = k_move_size[(w >> 12) & 3u];
    const uint32_t src = w & 0x3Fu;
    const uint32_t dst = M68K_EA((w >> 6) & 7u, (w >> 9) & 7u);

    if (!ea_in(src, all_but_an_byte(size))) {
        return;
    }
    if (M68K_EA_MODE(dst) == 1u) {
        if (size != 1u) {
            set(d, M68K_OP_MOVEA, size, src, dst);
        }
    } else if (ea_in(dst, EM_DATA_ALT)) {
        set(d, M68K_OP_MOVE, size, src, dst);
    }
}

/* One word and no addressing mode: $4E40 to $4E7F. */
static void line_4_system(uint32_t w, m68k_insn_t *d)
{
    const uint32_t an = M68K_EA_AN(w & 7u);

    switch ((w >> 3) & 7u) {
    case 0:
    case 1:
        set(d, M68K_OP_TRAP, 0u, M68K_EA_QUICK, M68K_EA_NONE);
        d->quick = (int8_t)(w & 15u);
        return;
    case 2:
        set(d, M68K_OP_LINK, 2u, an, M68K_EA_IMM);
        return;
    case 3:
        set(d, M68K_OP_UNLK, 0u, an, M68K_EA_NONE);
        return;
    case 4:
        set(d, M68K_OP_MOVE_TO_USP, 4u, an, M68K_EA_NONE);
        return;
    case 5:
        set(d, M68K_OP_MOVE_FROM_USP, 4u, M68K_EA_NONE, an);
        return;
    case 6: {
        static const uint8_t k_sys[8] = {M68K_OP_RESET,   M68K_OP_NOP,
                                         M68K_OP_STOP,    M68K_OP_RTE,
                                         M68K_OP_ILLEGAL, /* RTD */
                                         M68K_OP_RTS,     M68K_OP_TRAPV,
                                         M68K_OP_RTR};
        const m68k_op_t op = (m68k_op_t)k_sys[w & 7u];

        if (op == M68K_OP_STOP) {
            set(d, op, 2u, M68K_EA_IMM, M68K_EA_NONE);
        } else {
            set(d, op, 0u, M68K_EA_NONE, M68K_EA_NONE);
        }
        return;
    }
    default:
        return; /* MOVEC and nothing */
    }
}

static void line_4(uint32_t w, m68k_insn_t *d)
{
    const uint32_t ea = w & 0x3Fu;
    const uint32_t mode = M68K_EA_MODE(ea);
    const uint32_t reg = (w >> 9) & 7u;
    const uint32_t ss = (w >> 6) & 3u;
    const uint32_t size = k_size[ss];

    if ((w & 0x01C0u) == 0x01C0u) {
        if (ea_in(ea, EM_CTRL)) {
            set(d, M68K_OP_LEA, 4u, ea, M68K_EA_AN(reg));
        }
        return;
    }
    if ((w & 0x01C0u) == 0x0180u) {
        if (ea_in(ea, EM_DATA)) {
            set(d, M68K_OP_CHK, 2u, ea, M68K_EA_DN(reg));
        }
        return;
    }
    if ((w & 0x0100u) != 0u) {
        return; /* CHK.L, EXTB: the 68020's */
    }
    switch (reg) {
    case 0: /* $40: NEGX, MOVE from SR */
        if (ea_in(ea, EM_DATA_ALT)) {
            set(d, (ss == 3u) ? M68K_OP_MOVE_FROM_SR : M68K_OP_NEGX,
                (ss == 3u) ? 2u : size, M68K_EA_NONE, ea);
        }
        return;
    case 1: /* $42: CLR; MOVE from CCR is the 68010's */
        if (ss != 3u && ea_in(ea, EM_DATA_ALT)) {
            set(d, M68K_OP_CLR, size, M68K_EA_NONE, ea);
        }
        return;
    case 2: /* $44: NEG, MOVE to CCR */
    case 3: /* $46: NOT, MOVE to SR  */
        if (ss == 3u) {
            if (ea_in(ea, EM_DATA)) {
                set(d, (reg == 2u) ? M68K_OP_MOVE_TO_CCR : M68K_OP_MOVE_TO_SR, 2u, ea,
                    M68K_EA_NONE);
            }
        } else if (ea_in(ea, EM_DATA_ALT)) {
            set(d, (reg == 2u) ? M68K_OP_NEG : M68K_OP_NOT, size, M68K_EA_NONE, ea);
        }
        return;
    case 4: /* $48: NBCD, SWAP and PEA, EXT and MOVEM to memory */
        if (ss == 0u) {
            if (ea_in(ea, EM_DATA_ALT)) {
                set(d, M68K_OP_NBCD, 1u, M68K_EA_NONE, ea);
            }
        } else if (ss == 1u) {
            if (mode == 0u) {
                set(d, M68K_OP_SWAP, 4u, M68K_EA_NONE, ea);
            } else if (ea_in(ea, EM_CTRL)) {
                set(d, M68K_OP_PEA, 4u, ea, M68K_EA_NONE);
            }
        } else if (mode == 0u) {
            set(d, M68K_OP_EXT, (ss == 2u) ? 2u : 4u, M68K_EA_NONE, ea);
        } else if (ea_in(ea, EM_CTRL_ALT | EM_PRE)) {
            set(d, M68K_OP_MOVEM_TO_MEM, (ss == 2u) ? 2u : 4u, M68K_EA_NONE, ea);
            d->words++; /* the register list */
        }
        return;
    case 5: /* $4A: TST, TAS, ILLEGAL */
        if (ea_in(ea, EM_DATA_ALT)) {
            set(d, (ss == 3u) ? M68K_OP_TAS : M68K_OP_TST, (ss == 3u) ? 1u : size,
                M68K_EA_NONE, ea);
        }
        return; /* $4AFC, ILLEGAL, is what it is called */
    case 6: /* $4C: MOVEM from memory */
        if (ss >= 2u && ea_in(ea, EM_CTRL | EM_POST)) {
            set(d, M68K_OP_MOVEM_TO_REG, (ss == 2u) ? 2u : 4u, ea, M68K_EA_NONE);
            d->words++;
        }
        return;
    default: /* $4E */
        if (ss == 1u) {
            line_4_system(w, d);
        } else if (ss >= 2u && ea_in(ea, EM_CTRL)) {
            set(d, (ss == 2u) ? M68K_OP_JSR : M68K_OP_JMP, 0u, ea, M68K_EA_NONE);
        }
        return;
    }
}

/* ADDQ, SUBQ, Scc and DBcc. */
static void line_5(uint32_t w, m68k_insn_t *d)
{
    const uint32_t ea = w & 0x3Fu;
    const uint32_t size = k_size[(w >> 6) & 3u];

    if (size == 0u) {
        if (M68K_EA_MODE(ea) == 1u) {
            set(d, M68K_OP_DBCC, 2u, M68K_EA_DN(M68K_EA_REG(ea)), M68K_EA_IMM);
        } else if (ea_in(ea, EM_DATA_ALT)) {
            set(d, M68K_OP_SCC, 1u, M68K_EA_NONE, ea);
        } else {
            return;
        }
        d->cond = (uint8_t)((w >> 8) & 15u);
        return;
    }
    if (ea_in(ea, EM_DATA_ALT | ((size == 1u) ? 0u : EM_AN))) {
        const bool sub = (w & 0x0100u) != 0u;
        const uint32_t n = (w >> 9) & 7u;
        const bool an = M68K_EA_MODE(ea) == 1u;

        /* to an address register it is ADDA: all 32 bits, no flags */
        set(d, sub ? (an ? M68K_OP_SUBA : M68K_OP_SUB) : (an ? M68K_OP_ADDA : M68K_OP_ADD),
            size, M68K_EA_QUICK, ea);
        d->quick = (int8_t)((n == 0u) ? 8u : n);
    }
}

static void line_6(uint32_t w, m68k_insn_t *d)
{
    const uint32_t cond = (w >> 8) & 15u;
    const m68k_op_t op = (cond == 0u)   ? M68K_OP_BRA
                         : (cond == 1u) ? M68K_OP_BSR
                                        : M68K_OP_BCC;
    const bool word = (w & 0xFFu) == 0u;

    /* $FF is a displacement of -1 here, and an address error; it is the
     * 68020 that reads it as "a long word follows". */
    set(d, op, word ? 2u : 1u, word ? M68K_EA_IMM : M68K_EA_QUICK, M68K_EA_NONE);
    d->quick = (int8_t)(w & 0xFFu);
    d->cond = (uint8_t)cond;
}

/*
 * Lines 8, 9, B, C and D: `<ea>,Dn` in opmodes 0 to 2, `Dn,<ea>` in 4 to
 * 6, and in 3 and 7 a word by itself -- the multiplies, the divides and
 * the address-register forms.
 */
static void line_arith(uint32_t w, m68k_insn_t *d)
{
    const uint32_t line = w >> 12;
    const uint32_t ea = w & 0x3Fu;
    const uint32_t mode = M68K_EA_MODE(ea);
    const uint32_t reg = (w >> 9) & 7u;
    const uint32_t ss = (w >> 6) & 3u;
    const uint32_t size = k_size[ss];
    const bool to_ea = (w & 0x0100u) != 0u;
    const bool has_an = line == 9u || line == 0xBu || line == 0xDu;
    const m68k_op_t op = (line == 8u)     ? M68K_OP_OR
                         : (line == 9u)   ? M68K_OP_SUB
                         : (line == 0xBu) ? M68K_OP_CMP
                         : (line == 0xCu) ? M68K_OP_AND
                                          : M68K_OP_ADD;

    if (ss == 3u) {
        if (has_an) {
            const m68k_op_t a = (line == 9u)     ? M68K_OP_SUBA
                                : (line == 0xBu) ? M68K_OP_CMPA
                                                 : M68K_OP_ADDA;

            if (ea_in(ea, EM_ALL)) {
                set(d, a, to_ea ? 4u : 2u, ea, M68K_EA_AN(reg));
            }
        } else if (ea_in(ea, EM_DATA)) {
            const m68k_op_t m = (line == 8u) ? (to_ea ? M68K_OP_DIVS : M68K_OP_DIVU)
                                             : (to_ea ? M68K_OP_MULS : M68K_OP_MULU);

            set(d, m, 2u, ea, M68K_EA_DN(reg));
        }
        return;
    }
    if (!to_ea) {
        if (ea_in(ea, has_an ? all_but_an_byte(size) : EM_DATA)) {
            set(d, op, size, ea, M68K_EA_DN(reg));
        }
        return;
    }
    if (line == 0xBu) {
        if (mode == 1u) {
            set(d, M68K_OP_CMP, size, M68K_EA(3u, M68K_EA_REG(ea)), M68K_EA(3u, reg));
        } else if (ea_in(ea, EM_DATA_ALT)) {
            set(d, M68K_OP_EOR, size, M68K_EA_DN(reg), ea);
        }
        return;
    }
    if (mode < 2u) {
        /* `Dn,<ea>` to a register would be the form above over again, so
         * the encoding is something else's: register to register, or
         * -(Ay),-(Ax). */
        const uint32_t from = (mode == 0u) ? ea : M68K_EA(4u, M68K_EA_REG(ea));
        const uint32_t to = (mode == 0u) ? M68K_EA_DN(reg) : M68K_EA(4u, reg);

        if (line == 9u) {
            set(d, M68K_OP_SUBX, size, from, to);
        } else if (line == 0xDu) {
            set(d, M68K_OP_ADDX, size, from, to);
        } else if (ss == 0u) {
            set(d, (line == 8u) ? M68K_OP_SBCD : M68K_OP_ABCD, 1u, from, to);
        } else if (line == 0xCu && ss == 1u) {
            set(d, M68K_OP_EXG, 4u, (mode == 0u) ? M68K_EA_DN(reg) : M68K_EA_AN(reg), ea);
        } else if (line == 0xCu && mode == 1u) {
            set(d, M68K_OP_EXG, 4u, M68K_EA_DN(reg), ea);
        }
        return; /* line 8's other two are PACK and UNPK, the 68020's */
    }
    if (ea_in(ea, EM_MEM_ALT)) {
        set(d, op, size, M68K_EA_DN(reg), ea);
    }
}

static void line_e(uint32_t w, m68k_insn_t *d)
{
    static const uint8_t k_shift[2][4] = {
        {M68K_OP_ASR, M68K_OP_LSR, M68K_OP_ROXR, M68K_OP_ROR},
        {M68K_OP_ASL, M68K_OP_LSL, M68K_OP_ROXL, M68K_OP_ROL},
    };
    const uint32_t left = (w >> 8) & 1u;
    const uint32_t size = k_size[(w >> 6) & 3u];
    const uint32_t n = (w >> 9) & 7u;

    if (size == 0u) {
        /* a word in memory, by one; bit 11 set is the 68020's bit fields */
        if ((w & 0x0800u) == 0u && ea_in(w & 0x3Fu, EM_MEM_ALT)) {
            set(d, (m68k_op_t)k_shift[left][n & 3u], 2u, M68K_EA_QUICK, w & 0x3Fu);
            d->quick = 1;
        }
        return;
    }
    if ((w & 0x20u) != 0u) {
        set(d, (m68k_op_t)k_shift[left][(w >> 3) & 3u], size, M68K_EA_DN(n),
            M68K_EA_DN(w & 7u));
    } else {
        set(d, (m68k_op_t)k_shift[left][(w >> 3) & 3u], size, M68K_EA_QUICK,
            M68K_EA_DN(w & 7u));
        d->quick = (int8_t)((n == 0u) ? 8u : n);
    }
}

/* ------------------------------------------------------------------ */
/* Clock periods (UM section 8)                                        */
/* ------------------------------------------------------------------ */

uint32_t m68k_ea_cycles(uint32_t ea, uint32_t size)
{
    static const uint8_t k_mode[8] = {0u, 0u, 4u, 4u, 6u, 8u, 10u, 0u};
    static const uint8_t k_seven[8] = {8u, 12u, 8u, 10u, 4u, 0u, 0u, 0u};
    const uint32_t mode = M68K_EA_MODE(ea);
    const uint32_t n = (mode > 7u)    ? 0u /* quick, none */
                       : (mode == 7u) ? k_seven[M68K_EA_REG(ea)]
                                      : k_mode[mode];

    /* the second word of a long operand */
    return (n != 0u && size == 4u) ? n + 4u : n;
}

/* In a register: nothing to read and nothing to write back. */
static bool in_reg(uint32_t ea)
{
    return M68K_EA_MODE(ea) < 2u;
}

/*
 * The two-operand instructions, tables 8-4 and 8-5, which are one rule:
 * the operand fetches, then 4 clocks for the operation and 4 more a word
 * written, or 2 more for a long in a register -- 4 when the other operand
 * was no memory cycle to do it behind (footnote **). A word to an address
 * register is a long's work and takes 8; of ADDQ.W and SUBQ.W to one,
 * table 8-5 gives that to SUBQ alone, and they are one adder.
 */
static uint32_t two_operand(const m68k_insn_t *d)
{
    const bool l = d->size == 4u;
    const uint32_t ea = m68k_ea_cycles(d->src, d->size);

    if (!in_reg(d->dst)) {
        return ea + m68k_ea_cycles(d->dst, d->size) + (l ? 12u : 8u);
    }
    if (l) {
        /* table 8-5 has 14 for ANDI.L and 16 for the others: it is 16 */
        const bool wait = in_reg(d->src) || d->src == M68K_EA_IMM ||
                          d->src == M68K_EA_QUICK;

        return ea + (wait ? 8u : 6u);
    }
    return ea + ((M68K_EA_MODE(d->dst) == 1u) ? 8u : 4u);
}

/* An address and no operand: LEA's and JMP's times, table 8-10. PEA is
 * LEA and a push, JSR is JMP and a push. */
static uint32_t address_only(uint32_t ea, bool jump)
{
    /* (An), d16(An), d8(An,Xn), xxx.W, xxx.L, d16(PC), d8(PC,Xn) */
    static const uint8_t k_lea[7] = {4u, 8u, 12u, 8u, 12u, 8u, 12u};
    static const uint8_t k_jmp[7] = {8u, 10u, 14u, 10u, 12u, 10u, 14u};
    const uint32_t mode = M68K_EA_MODE(ea);
    const uint32_t i = (mode == 2u)   ? 0u
                       : (mode == 7u) ? 3u + M68K_EA_REG(ea)
                                      : mode - 4u;

    return jump ? k_jmp[i] : k_lea[i];
}

static uint32_t cycles_of(const m68k_insn_t *d)
{
    const bool l = d->size == 4u;
    const bool reg = in_reg(d->dst);
    const uint32_t src = m68k_ea_cycles(d->src, d->size);
    const uint32_t dst = m68k_ea_cycles(d->dst, d->size);

    switch ((m68k_op_t)d->op) {
    case M68K_OP_MOVE:
    case M68K_OP_MOVEA:
        /* a destination's predecrement is done behind the fetch */
        return 4u + src + dst - ((M68K_EA_MODE(d->dst) == 4u) ? 2u : 0u);

    case M68K_OP_ADD:
    case M68K_OP_ADDA:
    case M68K_OP_SUB:
    case M68K_OP_SUBA:
    case M68K_OP_AND:
    case M68K_OP_OR:
    case M68K_OP_EOR:
        return two_operand(d);
    case M68K_OP_CMP: /* CMPM too, and CMPI to memory */
        return src + dst + ((l && reg) ? 6u : 4u);
    case M68K_OP_CMPA:
        return src + 6u;
    case M68K_OP_ADDX:
    case M68K_OP_SUBX:
        return reg ? (l ? 8u : 4u) : (l ? 30u : 18u);
    case M68K_OP_ABCD:
    case M68K_OP_SBCD:
        return reg ? 6u : 18u;
    case M68K_OP_MULU:
    case M68K_OP_MULS:
        return src + 38u; /* and 2 a one, or a change of bit */
    case M68K_OP_DIVU: /* and 10 to 136 */
    case M68K_OP_DIVS: /* and 16 to 156 */
        return src;

    case M68K_OP_NEG:
    case M68K_OP_NEGX:
    case M68K_OP_NOT:
    case M68K_OP_CLR: /* which reads what it clears */
        return reg ? (l ? 6u : 4u) : dst + (l ? 12u : 8u);
    case M68K_OP_NBCD:
    case M68K_OP_MOVE_FROM_SR:
        return reg ? 6u : dst + 8u;
    case M68K_OP_TST:
        return dst + 4u;
    case M68K_OP_TAS:
        /* Table 8-6 has 14(2/1)+, whose two reads are the next
         * instruction's and the operand's, and the + would be the operand's
         * again: every other line of it has one. The read-modify-write
         * cycle is ten clocks (figure 5-9), four of them that read. */
        return reg ? 4u : dst + 10u;
    case M68K_OP_SCC:
        return reg ? 4u : dst + 8u; /* a register's: 2 more when true */

    case M68K_OP_ASL:
    case M68K_OP_ASR:
    case M68K_OP_LSL:
    case M68K_OP_LSR:
    case M68K_OP_ROXL:
    case M68K_OP_ROXR:
    case M68K_OP_ROL:
    case M68K_OP_ROR:
        if (!reg) {
            return dst + 8u;
        }
        /* and 2 a place: here for a count in the word */
        return (l ? 8u : 6u) +
               ((d->src == M68K_EA_QUICK) ? 2u * (uint32_t)d->quick : 0u);

    case M68K_OP_BTST:
    case M68K_OP_BCHG:
    case M68K_OP_BCLR:
    case M68K_OP_BSET: {
        const uint32_t number = (d->src == M68K_EA_IMM) ? 4u : 0u;
        const bool test = d->op == (uint8_t)M68K_OP_BTST;

        if (d->dst == M68K_EA_IMM) {
            return 10u; /* where table 8-8 would have 8 */
        }
        if (!reg) {
            return number + dst + (test ? 4u : 8u);
        }
        /* and 2 where the bit is one of the high sixteen */
        return number + (test ? 6u : (d->op == (uint8_t)M68K_OP_BCLR) ? 8u : 6u);
    }

    case M68K_OP_BCC: /* and 2 taken, or 4 to step over a word */
        return 8u;
    case M68K_OP_BRA:
    case M68K_OP_DBCC: /* taken; 12 on the condition, 14 at the end */
        return 10u;
    case M68K_OP_BSR:
        return 18u;
    case M68K_OP_JMP:
        return address_only(d->src, true);
    case M68K_OP_JSR:
        return address_only(d->src, true) + 8u;
    case M68K_OP_LEA:
        return address_only(d->src, false);
    case M68K_OP_PEA:
        return address_only(d->src, false) + 8u;
    case M68K_OP_MOVEM_TO_REG: /* and 4 or 8 a register */
        return m68k_ea_cycles(d->src, 2u) + 8u;
    case M68K_OP_MOVEM_TO_MEM:
        return m68k_ea_cycles(d->dst, 2u) + ((M68K_EA_MODE(d->dst) == 4u) ? 2u : 4u);
    case M68K_OP_MOVEP_TO_MEM:
    case M68K_OP_MOVEP_TO_REG:
        return l ? 24u : 16u;

    case M68K_OP_CHK:
        return src + 10u;
    case M68K_OP_MOVE_TO_CCR:
    case M68K_OP_MOVE_TO_SR:
        return src + 12u;
    case M68K_OP_ANDI_CCR:
    case M68K_OP_ORI_CCR:
    case M68K_OP_EORI_CCR:
    case M68K_OP_ANDI_SR:
    case M68K_OP_ORI_SR:
    case M68K_OP_EORI_SR:
    case M68K_OP_RTE:
    case M68K_OP_RTR:
        return 20u;
    case M68K_OP_EXG:
        return 6u;
    case M68K_OP_LINK:
    case M68K_OP_RTS:
        return 16u;
    case M68K_OP_UNLK:
        return 12u;
    case M68K_OP_RESET:
        return 132u;

    case M68K_OP_MOVEQ:
    case M68K_OP_EXT:
    case M68K_OP_SWAP:
    case M68K_OP_NOP:
    case M68K_OP_STOP:
    case M68K_OP_TRAPV:
    case M68K_OP_MOVE_TO_USP:
    case M68K_OP_MOVE_FROM_USP:
        return 4u;

    case M68K_OP_TRAP: /* an exception's, all of it (m68k_cpu.c) */
    case M68K_OP_ILLEGAL:
    case M68K_OP_LINE_A:
    case M68K_OP_LINE_F:
    case M68K_OP_COUNT:
        M68K_020_CASES /* m68020_interp.c's */
        break;
    }
    return 0u;
}

/* ------------------------------------------------------------------ */
/* The order of an instruction's bus cycles                            */
/* ------------------------------------------------------------------ */

static bool in_memory(uint32_t ea)
{
    return M68K_EA_MODE(ea) >= 2u && ea < M68K_EA_IMM;
}

uint32_t m68k_ea_idle(uint32_t ea)
{
    const uint32_t mode = M68K_EA_MODE(ea);

    return (mode == 4u || mode == 6u || ea == M68K_EA_PC_INDEX) ? 2u : 0u;
}

static uint32_t read_time(const m68k_insn_t *d, uint32_t nth)
{
    const uint32_t src = 4u * m68k_ea_words(d->src, d->size) + m68k_ea_idle(d->src);

    switch ((m68k_op_t)d->op) {
    case M68K_OP_MOVEM_TO_REG: /* the mask is fetched first */
        return 4u + src + 4u * nth;
    default:
        break;
    }
    return (in_memory(d->src)
                ? src
                : src + 4u * m68k_ea_words(d->dst, d->size) + m68k_ea_idle(d->dst)) +
           4u * nth;
}

static uint32_t write_time(const m68k_insn_t *d, uint32_t nth)
{
    const uint32_t words = (d->size == 4u) ? 2u : 1u;

    switch ((m68k_op_t)d->op) {
    case M68K_OP_MOVE: {
        uint32_t at = m68k_ea_cycles(d->src, d->size) +
                      4u * m68k_ea_words(d->dst, d->size) + m68k_ea_idle(d->dst);

        if (M68K_EA_MODE(d->dst) == 4u) {
            at += 2u; /* behind the next instruction's fetch */
        } else if (d->dst == M68K_EA_ABS_L && in_memory(d->src)) {
            at -= 4u; /* the address's second word is fetched after */
        }
        return at + 4u * nth;
    }
    case M68K_OP_MOVEM_TO_MEM:
        return 4u + 4u * m68k_ea_words(d->dst, d->size) +
               ((M68K_EA_MODE(d->dst) == 4u) ? 0u : m68k_ea_idle(d->dst)) + 4u * nth;
    case M68K_OP_MOVEP_TO_MEM:
        return 4u + 4u * nth;
    case M68K_OP_ADDX: /* a long's halves are the fetch apart */
    case M68K_OP_SUBX:
        return (words == 2u) ? d->cycles - 12u + 8u * nth : d->cycles - 4u;
    case M68K_OP_TAS: /* in one cycle with the read */
        return d->cycles - 8u;
    case M68K_OP_JSR:
    case M68K_OP_LINK:
        return d->cycles - 12u + 4u * nth;
    case M68K_OP_BSR:
        return d->cycles - 16u + 4u * nth;
    case M68K_OP_PEA: /* behind the fetch, or in front if it is absolute */
        return d->cycles -
               ((M68K_EA_MODE(d->src) == 7u && d->src <= M68K_EA_ABS_L) ? 12u
                                                                        : 8u) +
               4u * nth;
    default: /* what was read, worked on: the last thing done */
        return d->cycles - 4u * words + 4u * nth;
    }
}

uint32_t m68k_access_time(const m68k_insn_t *d, bool write, uint32_t nth)
{
    return write ? write_time(d, nth) : read_time(d, nth);
}

uint32_t m68k_words_held(const m68k_insn_t *d, bool low)
{
    switch ((m68k_op_t)d->op) {
    case M68K_OP_MOVE:
        if (M68K_EA_MODE(d->dst) == 4u) {
            return 3u;
        }
        /* the address's second word is fetched after the store, and all
         * there is behind it */
        return (d->dst == M68K_EA_ABS_L && in_memory(d->src)) ? 0u : 1u;
    case M68K_OP_PEA:
        return (d->src == M68K_EA_ABS_W || d->src == M68K_EA_ABS_L) ? 1u : 3u;
    case M68K_OP_ADDX:
    case M68K_OP_SUBX:
        return (d->size == 4u && low) ? 1u : 3u;
    case M68K_OP_MOVEM_TO_MEM:
    case M68K_OP_MOVEP_TO_MEM:
    case M68K_OP_LINK:
    case M68K_OP_TAS:
        return 1u;
    case M68K_OP_BSR:
    case M68K_OP_JSR:
        return 0u;
    default: /* what was read, worked on: the last thing done */
        return 3u;
    }
}

bool m68k_fetches_anew(const m68k_insn_t *d)
{
    switch ((m68k_op_t)d->op) {
    case M68K_OP_BRA:
    case M68K_OP_BSR:
    case M68K_OP_JMP:
    case M68K_OP_JSR:
    case M68K_OP_RTS:
    case M68K_OP_RTR:
    case M68K_OP_RTE:
    case M68K_OP_MOVE_TO_CCR:
    case M68K_OP_MOVE_TO_SR:
        return true;
    default:
        return false;
    }
}

void m68k_decode(uint16_t raw, m68k_insn_t *d)
{
    const uint32_t w = raw;

    *d = (m68k_insn_t){.raw = raw,
                       .op = M68K_OP_ILLEGAL,
                       .src = M68K_EA_NONE,
                       .dst = M68K_EA_NONE,
                       .words = 1u};
    switch (w >> 12) {
    case 0x0:
        line_0(w, d);
        break;
    case 0x1:
    case 0x2:
    case 0x3:
        line_move(w, d);
        break;
    case 0x4:
        line_4(w, d);
        break;
    case 0x5:
        line_5(w, d);
        break;
    case 0x6:
        line_6(w, d);
        break;
    case 0x7:
        if ((w & 0x0100u) == 0u) {
            set(d, M68K_OP_MOVEQ, 4u, M68K_EA_QUICK, M68K_EA_DN((w >> 9) & 7u));
            d->quick = (int8_t)(w & 0xFFu);
        }
        break;
    case 0xA:
        d->op = M68K_OP_LINE_A;
        break;
    case 0xE:
        line_e(w, d);
        break;
    case 0xF:
        d->op = M68K_OP_LINE_F;
        break;
    default: /* 8, 9, B, C, D */
        line_arith(w, d);
        break;
    }
    d->cycles = (uint8_t)cycles_of(d);
}

const char *m68k_op_name(uint32_t op)
{
    static const char *const k[M68K_OP_COUNT] = {
        [M68K_OP_ILLEGAL] = "illegal",
        [M68K_OP_LINE_A] = "line-a",
        [M68K_OP_LINE_F] = "line-f",
        [M68K_OP_MOVE] = "move",
        [M68K_OP_MOVEA] = "movea",
        [M68K_OP_MOVEQ] = "moveq",
        [M68K_OP_MOVEM_TO_MEM] = "movem-to-mem",
        [M68K_OP_MOVEM_TO_REG] = "movem-to-reg",
        [M68K_OP_MOVEP_TO_MEM] = "movep-to-mem",
        [M68K_OP_MOVEP_TO_REG] = "movep-to-reg",
        [M68K_OP_LEA] = "lea",
        [M68K_OP_PEA] = "pea",
        [M68K_OP_LINK] = "link",
        [M68K_OP_UNLK] = "unlk",
        [M68K_OP_EXG] = "exg",
        [M68K_OP_SWAP] = "swap",
        [M68K_OP_ADD] = "add",
        [M68K_OP_ADDA] = "adda",
        [M68K_OP_ADDX] = "addx",
        [M68K_OP_SUB] = "sub",
        [M68K_OP_SUBA] = "suba",
        [M68K_OP_SUBX] = "subx",
        [M68K_OP_CMP] = "cmp",
        [M68K_OP_CMPA] = "cmpa",
        [M68K_OP_AND] = "and",
        [M68K_OP_OR] = "or",
        [M68K_OP_EOR] = "eor",
        [M68K_OP_MULU] = "mulu",
        [M68K_OP_MULS] = "muls",
        [M68K_OP_DIVU] = "divu",
        [M68K_OP_DIVS] = "divs",
        [M68K_OP_ABCD] = "abcd",
        [M68K_OP_SBCD] = "sbcd",
        [M68K_OP_NBCD] = "nbcd",
        [M68K_OP_NEG] = "neg",
        [M68K_OP_NEGX] = "negx",
        [M68K_OP_NOT] = "not",
        [M68K_OP_CLR] = "clr",
        [M68K_OP_TST] = "tst",
        [M68K_OP_TAS] = "tas",
        [M68K_OP_EXT] = "ext",
        [M68K_OP_SCC] = "scc",
        [M68K_OP_ASL] = "asl",
        [M68K_OP_ASR] = "asr",
        [M68K_OP_LSL] = "lsl",
        [M68K_OP_LSR] = "lsr",
        [M68K_OP_ROXL] = "roxl",
        [M68K_OP_ROXR] = "roxr",
        [M68K_OP_ROL] = "rol",
        [M68K_OP_ROR] = "ror",
        [M68K_OP_BTST] = "btst",
        [M68K_OP_BCHG] = "bchg",
        [M68K_OP_BCLR] = "bclr",
        [M68K_OP_BSET] = "bset",
        [M68K_OP_BCC] = "bcc",
        [M68K_OP_BRA] = "bra",
        [M68K_OP_BSR] = "bsr",
        [M68K_OP_DBCC] = "dbcc",
        [M68K_OP_JMP] = "jmp",
        [M68K_OP_JSR] = "jsr",
        [M68K_OP_RTS] = "rts",
        [M68K_OP_RTR] = "rtr",
        [M68K_OP_RTE] = "rte",
        [M68K_OP_CHK] = "chk",
        [M68K_OP_TRAP] = "trap",
        [M68K_OP_TRAPV] = "trapv",
        [M68K_OP_NOP] = "nop",
        [M68K_OP_MOVE_TO_CCR] = "move-to-ccr",
        [M68K_OP_MOVE_TO_SR] = "move-to-sr",
        [M68K_OP_MOVE_FROM_SR] = "move-from-sr",
        [M68K_OP_MOVE_TO_USP] = "move-to-usp",
        [M68K_OP_MOVE_FROM_USP] = "move-from-usp",
        [M68K_OP_ANDI_CCR] = "andi-ccr",
        [M68K_OP_ORI_CCR] = "ori-ccr",
        [M68K_OP_EORI_CCR] = "eori-ccr",
        [M68K_OP_ANDI_SR] = "andi-sr",
        [M68K_OP_ORI_SR] = "ori-sr",
        [M68K_OP_EORI_SR] = "eori-sr",
        [M68K_OP_STOP] = "stop",
        [M68K_OP_RESET] = "reset",
#if M68K_020
        [M68K_OP_BKPT] = "bkpt",
        [M68K_OP_RTD] = "rtd",
        [M68K_OP_EXTB] = "extb",
        [M68K_OP_MOVE_FROM_CCR] = "move-from-ccr",
        [M68K_OP_MOVEC_FROM] = "movec-from",
        [M68K_OP_MOVEC_TO] = "movec-to",
        [M68K_OP_MOVES] = "moves",
        [M68K_OP_MUL_L] = "mul-l",
        [M68K_OP_DIV_L] = "div-l",
        [M68K_OP_CHK2] = "chk2",
        [M68K_OP_CAS] = "cas",
        [M68K_OP_CAS2] = "cas2",
        [M68K_OP_BFTST] = "bftst",
        [M68K_OP_BFEXTU] = "bfextu",
        [M68K_OP_BFCHG] = "bfchg",
        [M68K_OP_BFEXTS] = "bfexts",
        [M68K_OP_BFCLR] = "bfclr",
        [M68K_OP_BFFFO] = "bfffo",
        [M68K_OP_BFSET] = "bfset",
        [M68K_OP_BFINS] = "bfins",
        [M68K_OP_PACK] = "pack",
        [M68K_OP_UNPK] = "unpk",
        [M68K_OP_TRAPCC] = "trapcc",
        [M68K_OP_CP_GEN] = "cp-gen",
        [M68K_OP_CP_SCC] = "cp-scc",
        [M68K_OP_CP_DBCC] = "cp-dbcc",
        [M68K_OP_CP_TRAPCC] = "cp-trapcc",
        [M68K_OP_CP_BCC] = "cp-bcc",
        [M68K_OP_CP_SAVE] = "cp-save",
        [M68K_OP_CP_RESTORE] = "cp-restore",
        [M68K_OP_MOVE16] = "move16",
        [M68K_OP_CACHE] = "cinv-cpush",
        [M68K_OP_PFLUSH_040] = "pflush",
        [M68K_OP_PTEST_040] = "ptest",
#endif
    };

    return (op < (uint32_t)M68K_OP_COUNT && k[op] != NULL) ? k[op] : "?";
}
