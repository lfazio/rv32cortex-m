/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_pairstats.c - what the pair histogram needs to know about the
 * MC68000.
 *
 * A table over m68k_decode, as PowerPC's and ARMv7-M's are over theirs:
 * the operation, its size and its two addressing modes, which is what an
 * instruction is here once its registers are taken away.
 *
 * **Register numbers are biased by one**, for the reason those two's are:
 * the histogram reads a destination of 0 as "writes nothing", and D0 is an
 * ordinary register. So 1 to 8 are D0 to D7 and 9 to 16 are A0 to A7.
 *
 * A byte or a word written to a data register keeps the rest of it, so it
 * is reported as reading that register: it is a round trip, as an addition
 * to it would be.
 *
 * **What it approximates:**
 *
 *   - the condition codes are not a register here, so `cmp` then `bcc`
 *     reads as independent, as on ARMv7-M;
 *   - two sources are kept, the registers that make an address before the
 *     ones that hold a value: `move.l d0,(a0,d1.w)` loses its D0;
 *   - an instruction that writes two registers reports one: its result and
 *     not the address register it moved, and of the stack instructions
 *     LINK's and UNLK's An and not the stack pointer; EXG reports its
 *     second; MOVEM the first of its list.
 *
 * All of these under-count dependence, so the share is a lower bound.
 */

#include "m68k/m68k_pairstats.h"

#if EMU_PAIR_STATS

#include "m68k/m68k_decode.h"

#include <stdio.h>

/* ------------------------------------------------------------------ */
/* The kind                                                            */
/* ------------------------------------------------------------------ */

/*
 *   6:0    operation (m68k_op_t)
 *   8:7    size: none, .b, .w, .l
 *   12:9   source's addressing mode, below
 *   16:13  destination's
 *   20:17  condition: Bcc, DBcc, Scc
 */
_Static_assert(M68K_OP_COUNT <= 128, "an operation has seven bits here");

#define K_OP(k) ((k) & 0x7Fu)
#define K_SIZE(k) (((k) >> 7) & 3u)
#define K_SRC(k) (((k) >> 9) & 15u)
#define K_DST(k) (((k) >> 13) & 15u)
#define K_COND(k) (((k) >> 17) & 15u)

/* An addressing mode without its register: 0 to 6, mode 7's five, and
 * the two that are not modes. */
static const char *const k_mode[] = {
    "d",     "a",     "(a)",   "(a)+",    "-(a)", "d(a)", "d(a,x)",
    "abs.w", "abs.l", "d(pc)", "d(pc,x)", "#",    "#q",   "",
};
#define MODE_QUICK 12u
#define MODE_NONE 13u

static uint32_t mode_of(uint32_t ea)
{
    if (ea == M68K_EA_QUICK) {
        return MODE_QUICK;
    }
    if (ea == M68K_EA_NONE) {
        return MODE_NONE;
    }
    return (M68K_EA_MODE(ea) < 7u) ? M68K_EA_MODE(ea) : 7u + M68K_EA_REG(ea);
}

static uint32_t pair_kind(uint64_t insn)
{
    m68k_insn_t d;

    m68k_decode((uint16_t)insn, &d);
    return d.op | (((d.size == 4u) ? 3u : d.size) << 7) |
           (mode_of(d.src) << 9) | (mode_of(d.dst) << 13) |
           ((uint32_t)d.cond << 17);
}

static void pair_kind_name(uint32_t k, char *buf, unsigned n)
{
    static const char k_cond[16][3] = {"t",  "f",  "hi", "ls", "cc", "cs",
                                       "ne", "eq", "vc", "vs", "pl", "mi",
                                       "ge", "lt", "gt", "le"};
    static const char *const k_size[4] = {"", ".b", ".w", ".l"};
    const char *const src = k_mode[K_SRC(k)];
    const char *const dst = k_mode[K_DST(k)];
    const char *const cond = k_cond[K_COND(k)];

    switch ((m68k_op_t)K_OP(k)) {
    case M68K_OP_BCC:
        (void)snprintf(buf, n, "b%s%s", cond, k_size[K_SIZE(k)]);
        return;
    case M68K_OP_BRA:
    case M68K_OP_BSR:
        (void)snprintf(buf, n, "%s%s", m68k_op_name(K_OP(k)),
                       k_size[K_SIZE(k)]);
        return;
    case M68K_OP_DBCC:
        (void)snprintf(buf, n, "db%s", cond);
        return;
    case M68K_OP_SCC:
        (void)snprintf(buf, n, "s%s %s", cond, dst);
        return;
    default:
        (void)snprintf(buf, n, "%s%s%s%s%s%s", m68k_op_name(K_OP(k)),
                       k_size[K_SIZE(k)],
                       (src[0] != '\0' || dst[0] != '\0') ? " " : "", src,
                       (src[0] != '\0' && dst[0] != '\0') ? "," : "", dst);
        return;
    }
}

/* ------------------------------------------------------------------ */
/* The registers                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t rd;
    uint32_t n;
    uint32_t rs[2];
} regs_t;

static uint32_t word_of(uint64_t insn, uint32_t i)
{
    return (uint32_t)(insn >> (16u * i)) & 0xFFFFu;
}

static void reads(regs_t *x, uint32_t r)
{
    if (x->n < 2u) {
        x->rs[x->n++] = r + 1u;
    }
}

/* What a memory operand's address is made of; its extension word is the
 * instruction's `at`-th word. */
static void address(regs_t *x, uint64_t insn, uint32_t ea, uint32_t at)
{
    const uint32_t mode = M68K_EA_MODE(ea);

    if (mode >= 2u && mode <= 6u) {
        reads(x, M68K_A0 + M68K_EA_REG(ea));
    }
    if (mode == 6u || ea == M68K_EA_PC_INDEX) {
        reads(x, word_of(insn, at) >> 12);
    }
}

/* (An)+ and -(An) */
static bool moves(uint32_t ea)
{
    return M68K_EA_MODE(ea) == 3u || M68K_EA_MODE(ea) == 4u;
}

static regs_t regs_of(uint64_t insn)
{
    regs_t x = {.rd = 0u, .n = 0u, .rs = {EMU_PAIR_NO_REG, EMU_PAIR_NO_REG}};
    const uint32_t list = word_of(insn, 1u);
    m68k_insn_t d;
    bool in = true; /* a destination register is read       */
    bool out = true; /* and written                          */
    bool stack = false;

    m68k_decode((uint16_t)insn, &d);
    switch ((m68k_op_t)d.op) {
    case M68K_OP_MOVE:
    case M68K_OP_MOVEA:
    case M68K_OP_MOVEQ:
    case M68K_OP_MOVEP_TO_REG:
    case M68K_OP_LEA:
    case M68K_OP_CLR:
    case M68K_OP_SCC:
    case M68K_OP_MOVE_FROM_SR:
    case M68K_OP_MOVE_FROM_USP:
        in = d.size != 4u && M68K_EA_MODE(d.dst) == 0u; /* the rest of it */
        break;
    case M68K_OP_CMP:
    case M68K_OP_CMPA:
    case M68K_OP_CHK:
    case M68K_OP_TST:
    case M68K_OP_BTST:
        out = false;
        break;
    case M68K_OP_PEA:
    case M68K_OP_JSR:
    case M68K_OP_BSR:
    case M68K_OP_RTS:
    case M68K_OP_RTR:
    case M68K_OP_RTE:
        stack = true;
        break;
    default:
        break;
    }

    /* the registers of the two addresses, then the values */
    address(&x, insn, d.src, (d.op == (uint8_t)M68K_OP_MOVEM_TO_REG) ? 2u : 1u);
    address(&x, insn, d.dst,
            (d.op == (uint8_t)M68K_OP_MOVEM_TO_MEM)
                ? 2u
                : 1u + m68k_ea_words(d.src, d.size));
    if (stack) {
        reads(&x, M68K_SP);
    }
    if (M68K_EA_MODE(d.src) < 2u) {
        reads(&x, d.src);
    }
    if (M68K_EA_MODE(d.dst) < 2u && in) {
        reads(&x, d.dst);
    }
    if (d.op == (uint8_t)M68K_OP_MOVEM_TO_MEM && list != 0u) {
        const uint32_t bit = (uint32_t)__builtin_ctz(list);

        reads(&x, (M68K_EA_MODE(d.dst) == 4u) ? 15u - bit : bit);
    }

    if (stack) {
        x.rd = M68K_SP + 1u;
    } else if (d.op == (uint8_t)M68K_OP_MOVEM_TO_REG && list != 0u) {
        x.rd = (uint32_t)__builtin_ctz(list) + 1u;
    } else if (d.op == (uint8_t)M68K_OP_LINK || d.op == (uint8_t)M68K_OP_UNLK ||
               d.op == (uint8_t)M68K_OP_DBCC) {
        x.rd = d.src + 1u;
    } else if (out && M68K_EA_MODE(d.dst) < 2u) {
        x.rd = d.dst + 1u;
    } else if (moves(d.dst)) {
        x.rd = M68K_A0 + M68K_EA_REG(d.dst) + 1u;
    } else if (moves(d.src)) {
        x.rd = M68K_A0 + M68K_EA_REG(d.src) + 1u;
    }
    return x;
}

static uint32_t pair_rd(uint64_t insn)
{
    return regs_of(insn).rd;
}

static uint32_t pair_rs1(uint64_t insn)
{
    return regs_of(insn).rs[0];
}

static uint32_t pair_rs2(uint64_t insn)
{
    return regs_of(insn).rs[1];
}

/* ------------------------------------------------------------------ */
/* What makes an address, and what uses one                            */
/* ------------------------------------------------------------------ */

static bool pair_kind_is_mem(uint32_t k)
{
    switch ((m68k_op_t)K_OP(k)) {
    case M68K_OP_LEA: /* an address, and nothing done with it */
    case M68K_OP_PEA:
    case M68K_OP_JMP:
    case M68K_OP_JSR:
        return false;
    default:
        return (K_SRC(k) >= 2u && K_SRC(k) <= 6u) ||
               (K_DST(k) >= 2u && K_DST(k) <= 6u);
    }
}

static bool pair_kind_is_alu(uint32_t k)
{
    const uint32_t op = K_OP(k);

    if (K_DST(k) > 1u) {
        return false;
    }
    switch ((m68k_op_t)op) {
    case M68K_OP_LEA:
    case M68K_OP_SWAP:
    case M68K_OP_ADD:
    case M68K_OP_ADDA:
    case M68K_OP_ADDX:
    case M68K_OP_SUB:
    case M68K_OP_SUBA:
    case M68K_OP_SUBX:
    case M68K_OP_AND:
    case M68K_OP_OR:
    case M68K_OP_EOR:
    case M68K_OP_MULU:
    case M68K_OP_MULS:
    case M68K_OP_NEG:
    case M68K_OP_NEGX:
    case M68K_OP_NOT:
    case M68K_OP_EXT:
        return true;
    default:
        return op >= (uint32_t)M68K_OP_ASL && op <= (uint32_t)M68K_OP_ROR;
    }
}

const emu_pair_ops_t m68k_pair_ops = {
    .kind = pair_kind,
    .rd = pair_rd,
    .rs1 = pair_rs1,
    .rs2 = pair_rs2,
    .kind_name = pair_kind_name,
    .kind_is_mem = pair_kind_is_mem,
    .kind_is_alu = pair_kind_is_alu,
};

#endif /* EMU_PAIR_STATS */
