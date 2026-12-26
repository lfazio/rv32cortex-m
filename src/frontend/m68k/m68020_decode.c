/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68020_decode.c - the operation word (PRM section 8) for a 68020, a 68030
 * and a 68040: the 68000's decoder, then what they have in its holes.
 *
 * `words` counts what the operation word shows: an index's extension word
 * may ask for four more, and MOVEM's and the coprocessor's operands have
 * theirs. The interpreter fetches as it goes, so nothing but a listing needs
 * the whole length (m68020_length).
 */

#include "m68k/m68k_cpu.h"

#if M68K_020

#include "m68k_ea.h"

/* Operands after one more word that says which: a bit field's, a long
 * multiply's, CAS's. */
static void set_ext(m68k_insn_t *d, m68k_op_t op, uint32_t size, uint32_t src, uint32_t dst)
{
    set(d, op, size, src, dst);
    d->words++;
}

/* $00C0: CMP2 and CHK2; $08C0: CAS; $0E00: MOVES; CMPI against the program. */
static void line_0(uint32_t w, m68k_insn_t *d)
{
    static const uint8_t k_cas_size[4] = {0u, 1u, 2u, 4u};
    const uint32_t ea = w & 0x3Fu;
    const uint32_t ss = (w >> 9) & 3u;

    if ((w & 0xF9C0u) == 0x00C0u) {
        if (ss < 3u && ea_in(ea, EM_CTRL)) {
            set_ext(d, M68K_OP_CHK2, k_size[ss], ea, M68K_EA_NONE);
        }
    } else if ((w & 0xF9C0u) == 0x08C0u && ss != 0u) {
        if (ea == M68K_EA_IMM && ss != 1u) {
            set(d, M68K_OP_CAS2, k_cas_size[ss], M68K_EA_NONE, M68K_EA_NONE);
            d->words = 3u;
        } else if (ea_in(ea, EM_MEM_ALT)) {
            set_ext(d, M68K_OP_CAS, k_cas_size[ss], M68K_EA_NONE, ea);
        }
    } else if ((w & 0xFF00u) == 0x0E00u && (w & 0xC0u) != 0xC0u) {
        if (ea_in(ea, EM_MEM_ALT)) {
            set_ext(d, M68K_OP_MOVES, k_size[(w >> 6) & 3u], M68K_EA_NONE, ea);
        }
    } else if ((w & 0xFF00u) == 0x0C00u && (w & 0xC0u) != 0xC0u && ea_in(ea, EM_PC)) {
        set(d, M68K_OP_CMP, k_size[(w >> 6) & 3u], M68K_EA_IMM, ea);
    }
}

static void line_4(uint32_t w, m68k_insn_t *d)
{
    const uint32_t ea = w & 0x3Fu;
    const uint32_t reg = w & 7u;

    if ((w & 0xF1C0u) == 0x4100u) {
        if (ea_in(ea, EM_DATA)) {
            set(d, M68K_OP_CHK, 4u, ea, M68K_EA_DN((w >> 9) & 7u));
        }
        return;
    }
    switch (w & 0xFFC0u) {
    case 0x42C0u:
        if (ea_in(ea, EM_DATA_ALT)) {
            set(d, M68K_OP_MOVE_FROM_CCR, 2u, M68K_EA_NONE, ea);
        }
        return;
    case 0x4800u:
        if ((w & 0x38u) == 0x08u) {
            set(d, M68K_OP_LINK, 4u, M68K_EA_AN(reg), M68K_EA_IMM);
        }
        return;
    case 0x4840u:
        if ((w & 0x38u) == 0x08u) {
            set(d, M68K_OP_BKPT, 0u, M68K_EA_QUICK, M68K_EA_NONE);
            d->quick = (int8_t)reg;
        }
        return;
    case 0x49C0u:
        if ((w & 0x38u) == 0u) {
            set(d, M68K_OP_EXTB, 4u, M68K_EA_NONE, ea);
        }
        return;
    case 0x4A00u:
    case 0x4A40u:
    case 0x4A80u: {
        const uint32_t size = k_size[(w >> 6) & 3u];

        if (ea_in(ea, (size == 1u) ? EM_DATA : EM_ALL)) {
            set(d, M68K_OP_TST, size, M68K_EA_NONE, ea);
        }
        return;
    }
    case 0x4C00u:
    case 0x4C40u:
        if (ea_in(ea, EM_DATA)) {
            set_ext(d, ((w & 0x40u) != 0u) ? M68K_OP_DIV_L : M68K_OP_MUL_L, 4u, ea,
                    M68K_EA_NONE);
        }
        return;
    case 0x4E40u:
        if (w == 0x4E74u) {
            set(d, M68K_OP_RTD, 2u, M68K_EA_IMM, M68K_EA_NONE);
        } else if ((w & ~1u) == 0x4E7Au) {
            set(d, ((w & 1u) != 0u) ? M68K_OP_MOVEC_TO : M68K_OP_MOVEC_FROM, 4u,
                M68K_EA_NONE, M68K_EA_NONE);
            d->words = 2u;
        }
        return;
    default:
        return;
    }
}

static void line_e(uint32_t w, m68k_insn_t *d)
{
    static const uint8_t k_field[8] = {M68K_OP_BFTST,  M68K_OP_BFEXTU, M68K_OP_BFCHG,
                                       M68K_OP_BFEXTS, M68K_OP_BFCLR,  M68K_OP_BFFFO,
                                       M68K_OP_BFSET,  M68K_OP_BFINS};
    const uint32_t ea = w & 0x3Fu;
    const uint32_t what = (w >> 8) & 7u;
    /* those that only look: TST, EXTU, EXTS, FFO */
    const bool looks = ((0x2Bu >> what) & 1u) != 0u;

    if ((w & 0x08C0u) == 0x08C0u && ea_in(ea, EM_DN | (looks ? EM_CTRL : EM_CTRL_ALT))) {
        set_ext(d, (m68k_op_t)k_field[what], 0u, M68K_EA_NONE, ea);
    }
}

/* A 68040's own: MOVE16, whose ways are the last two bits of its mode, the
 * caches' and its memory management unit's. */
static void line_f_040(uint32_t w, m68k_insn_t *d)
{
    const uint32_t reg = w & 7u;

    if ((w & 0xFFF8u) == 0xF620u) {
        /* the other register is in the next word */
        set_ext(d, M68K_OP_MOVE16, 0u, M68K_EA(3u, reg), M68K_EA_NONE);
    } else if ((w & 0xFFE0u) == 0xF600u) {
        const uint32_t an = M68K_EA(((w & 0x10u) != 0u) ? 2u : 3u, reg);
        const bool from_an = (w & 8u) == 0u;

        set(d, M68K_OP_MOVE16, 0u, from_an ? an : M68K_EA_ABS_L, from_an ? M68K_EA_ABS_L : an);
    } else if ((w & 0xFF00u) == 0xF400u) {
        const uint32_t scope = (w >> 3) & 3u;

        set(d, (scope == 0u) ? M68K_OP_ILLEGAL : M68K_OP_CACHE, 0u, M68K_EA_NONE,
            (scope == 1u || scope == 2u) ? M68K_EA(2u, reg) : M68K_EA_NONE);
    } else if ((w & 0xFFE0u) == 0xF500u) {
        set(d, M68K_OP_PFLUSH_040, 0u, M68K_EA_NONE,
            ((w & 0x10u) == 0u) ? M68K_EA(2u, reg) : M68K_EA_NONE);
    } else if ((w & 0xFFD8u) == 0xF548u) {
        set(d, M68K_OP_PTEST_040, 0u, M68K_EA_NONE, M68K_EA(2u, reg));
    }
}

/* The coprocessors': number 1 is the floating-point one, and 0 a 68030's own
 * memory management unit, of which the general type is all there is. */
static void line_f(uint32_t w, m68k_model_t model, m68k_insn_t *d)
{
    const uint32_t ea = w & 0x3Fu;
    const uint32_t id = (w >> 9) & 7u;
    const uint32_t type = (w >> 6) & 7u;

    if (id != 1u) {
        if (model == M68K_MODEL_68040) {
            line_f_040(w, d);
        } else if (id == 0u && type == 0u && model == M68K_MODEL_68030) {
            set_ext(d, M68K_OP_CP_GEN, 0u, M68K_EA_NONE, M68K_EA_NONE);
            d->dst = (uint8_t)ea;
        }
        return;
    }
    switch (type) {
    case 0:
        /* what its operand is, the command word says */
        set_ext(d, M68K_OP_CP_GEN, 0u, M68K_EA_NONE, M68K_EA_NONE);
        d->dst = (uint8_t)ea;
        return;
    case 1:
        if (M68K_EA_MODE(ea) == 1u) {
            set_ext(d, M68K_OP_CP_DBCC, 2u, M68K_EA_DN(M68K_EA_REG(ea)), M68K_EA_IMM);
        } else if (ea >= 0x3Au && ea <= 0x3Cu) {
            set_ext(d, M68K_OP_CP_TRAPCC, 0u, M68K_EA_NONE, M68K_EA_NONE);
            d->words = (uint8_t)(d->words + ((ea == 0x3Au) ? 1u : (ea == 0x3Bu) ? 2u : 0u));
        } else if (ea_in(ea, EM_DATA_ALT)) {
            set_ext(d, M68K_OP_CP_SCC, 1u, M68K_EA_NONE, ea);
        }
        return;
    case 2:
    case 3:
        set(d, M68K_OP_CP_BCC, (type == 2u) ? 2u : 4u, M68K_EA_IMM, M68K_EA_NONE);
        return;
    case 4:
        if (ea_in(ea, EM_CTRL_ALT | EM_PRE)) {
            set(d, M68K_OP_CP_SAVE, 0u, M68K_EA_NONE, ea);
        }
        return;
    case 5:
        if (ea_in(ea, EM_CTRL | EM_POST)) {
            set(d, M68K_OP_CP_RESTORE, 0u, ea, M68K_EA_NONE);
        }
        return;
    default:
        return;
    }
}

/* ------------------------------------------------------------------ */
/* Clock periods                                                       */
/* ------------------------------------------------------------------ */

/*
 * What an instruction takes with itself in the cache and its data a two-clock
 * cycle away (MC68030 User's Manual 11.6, the I-cache case), to about a
 * clock: the overlap of one instruction with the next, the fetches and a
 * 68020's three-clock cycles are not counted. It is the time a machine's
 * devices see go by, and no program can be timed by it.
 */
static uint32_t ea_fetch(uint32_t ea, uint32_t size)
{
    static const uint8_t k_mode[8] = {0u, 0u, 3u, 3u, 4u, 4u, 6u, 0u};
    static const uint8_t k_seven[8] = {4u, 4u, 4u, 6u, 2u, 0u, 0u, 0u};
    const uint32_t mode = M68K_EA_MODE(ea);

    if (ea == M68K_EA_IMM && size == 4u) {
        return 4u;
    }
    return (mode > 7u) ? 0u : (mode == 7u) ? k_seven[M68K_EA_REG(ea)] : k_mode[mode];
}

static uint32_t cycles_of(const m68k_insn_t *d)
{
    static const uint8_t k_own[M68K_OP_COUNT] = {
        [M68K_OP_LEA] = 2u,       [M68K_OP_PEA] = 4u,        [M68K_OP_LINK] = 4u,
        [M68K_OP_UNLK] = 6u,      [M68K_OP_EXG] = 4u,        [M68K_OP_SWAP] = 4u,
        [M68K_OP_MULU] = 28u,     [M68K_OP_MULS] = 28u,      [M68K_OP_DIVU] = 44u,
        [M68K_OP_DIVS] = 56u,     [M68K_OP_MUL_L] = 44u,     [M68K_OP_DIV_L] = 78u,
        [M68K_OP_ABCD] = 4u,      [M68K_OP_SBCD] = 4u,       [M68K_OP_NBCD] = 6u,
        [M68K_OP_EXT] = 4u,       [M68K_OP_EXTB] = 4u,       [M68K_OP_SCC] = 4u,
        [M68K_OP_TAS] = 12u,      [M68K_OP_ASL] = 8u,        [M68K_OP_ASR] = 6u,
        [M68K_OP_LSL] = 4u,       [M68K_OP_LSR] = 4u,        [M68K_OP_ROL] = 8u,
        [M68K_OP_ROR] = 8u,       [M68K_OP_ROXL] = 12u,      [M68K_OP_ROXR] = 12u,
        [M68K_OP_BTST] = 4u,      [M68K_OP_BCHG] = 6u,       [M68K_OP_BCLR] = 6u,
        [M68K_OP_BSET] = 6u,      [M68K_OP_BCC] = 6u,        [M68K_OP_BRA] = 6u,
        [M68K_OP_BSR] = 6u,       [M68K_OP_DBCC] = 6u,       [M68K_OP_JMP] = 4u,
        [M68K_OP_JSR] = 6u,       [M68K_OP_RTS] = 10u,       [M68K_OP_RTR] = 14u,
        [M68K_OP_RTE] = 20u,      [M68K_OP_RTD] = 10u,       [M68K_OP_CHK] = 8u,
        [M68K_OP_CHK2] = 18u,     [M68K_OP_CAS] = 13u,       [M68K_OP_CAS2] = 24u,
        [M68K_OP_BFTST] = 6u,     [M68K_OP_BFEXTU] = 8u,     [M68K_OP_BFCHG] = 12u,
        [M68K_OP_BFEXTS] = 8u,    [M68K_OP_BFCLR] = 12u,     [M68K_OP_BFFFO] = 18u,
        [M68K_OP_BFSET] = 12u,    [M68K_OP_BFINS] = 10u,     [M68K_OP_PACK] = 6u,
        [M68K_OP_UNPK] = 8u,      [M68K_OP_TRAPCC] = 4u,     [M68K_OP_MOVEC_FROM] = 6u,
        [M68K_OP_MOVEC_TO] = 10u, [M68K_OP_MOVES] = 7u,      [M68K_OP_MOVE_TO_SR] = 8u,
        [M68K_OP_ANDI_SR] = 12u,  [M68K_OP_ORI_SR] = 12u,    [M68K_OP_EORI_SR] = 12u,
        [M68K_OP_MOVEP_TO_MEM] = 14u,                        [M68K_OP_MOVEP_TO_REG] = 14u,
        [M68K_OP_STOP] = 8u,      [M68K_OP_RESET] = 255u,    [M68K_OP_CP_GEN] = 12u,
        [M68K_OP_CP_SCC] = 14u,   [M68K_OP_CP_DBCC] = 16u,   [M68K_OP_CP_TRAPCC] = 14u,
        [M68K_OP_CP_BCC] = 12u,   [M68K_OP_CP_SAVE] = 20u,   [M68K_OP_CP_RESTORE] = 20u,
        [M68K_OP_MOVEM_TO_MEM] = 6u,                         [M68K_OP_MOVEM_TO_REG] = 8u,
    };
    const uint32_t own = (k_own[d->op] != 0u) ? k_own[d->op] : 2u;
    const bool stores = M68K_EA_MODE(d->dst) >= 2u && M68K_EA_MODE(d->dst) <= 7u;
    uint32_t n = own + ea_fetch(d->src, d->size) + ea_fetch(d->dst, d->size);

    if (stores && d->op != (uint8_t)M68K_OP_MOVE && d->op != (uint8_t)M68K_OP_CMP &&
        d->op != (uint8_t)M68K_OP_TST) {
        n += 2u; /* it goes back */
    }
    return (n > 255u) ? 255u : n;
}

/*
 * A 68040's (its User's Manual, sections 10.4 to 10.6), of its two stages the
 * one that takes the longer, with what it asks for in the caches. A page of
 * 256 lines is more than there is room for here, and its instruction's to add.
 */
static uint32_t ea_040(uint32_t ea)
{
    static const uint8_t k_mode[8] = {0u, 0u, 0u, 0u, 0u, 0u, 2u, 0u};
    static const uint8_t k_seven[8] = {0u, 0u, 2u, 4u, 0u, 0u, 0u, 0u};
    const uint32_t mode = M68K_EA_MODE(ea);

    return (mode > 7u) ? 0u : (mode == 7u) ? k_seven[M68K_EA_REG(ea)] : k_mode[mode];
}

/* What is its own; its operands' addresses are beside. */
static uint32_t own_040(const m68k_insn_t *d, bool memory)
{
    static const uint8_t k_own[M68K_OP_COUNT] = {
        [M68K_OP_JMP] = 3u,        [M68K_OP_JSR] = 3u,         [M68K_OP_RTS] = 5u,
        [M68K_OP_RTD] = 6u,        [M68K_OP_RTR] = 7u,         [M68K_OP_RTE] = 13u,
        [M68K_OP_BRA] = 2u,        [M68K_OP_BSR] = 2u,         [M68K_OP_BCC] = 2u,
        [M68K_OP_DBCC] = 3u,       [M68K_OP_LINK] = 3u,        [M68K_OP_UNLK] = 2u,
        [M68K_OP_MULU] = 14u,      [M68K_OP_MULS] = 16u,       [M68K_OP_MUL_L] = 20u,
        [M68K_OP_DIVU] = 27u,      [M68K_OP_DIVS] = 27u,       [M68K_OP_DIV_L] = 44u,
        [M68K_OP_ABCD] = 3u,       [M68K_OP_SBCD] = 3u,        [M68K_OP_LEA] = 1u,
        [M68K_OP_SWAP] = 2u,       [M68K_OP_SCC] = 2u,         [M68K_OP_PEA] = 2u,
        [M68K_OP_ASL] = 3u,        [M68K_OP_ASR] = 2u,         [M68K_OP_LSL] = 2u,
        [M68K_OP_LSR] = 2u,        [M68K_OP_ROL] = 3u,         [M68K_OP_ROR] = 3u,
        [M68K_OP_BCHG] = 3u,       [M68K_OP_BCLR] = 3u,        [M68K_OP_BSET] = 3u,
        [M68K_OP_CHK] = 8u,        [M68K_OP_CHK2] = 11u,       [M68K_OP_CAS] = 37u,
        [M68K_OP_CAS2] = 56u,      [M68K_OP_MOVES] = 13u,      [M68K_OP_MOVEC_TO] = 7u,
        [M68K_OP_TRAPCC] = 5u,     [M68K_OP_TRAPV] = 5u,       [M68K_OP_MOVEC_FROM] = 11u,
        [M68K_OP_MOVE_TO_SR] = 9u, [M68K_OP_ANDI_SR] = 9u,     [M68K_OP_ORI_SR] = 9u,
        [M68K_OP_EORI_SR] = 9u,    [M68K_OP_MOVE_TO_CCR] = 2u, [M68K_OP_ANDI_CCR] = 4u,
        [M68K_OP_ORI_CCR] = 4u,    [M68K_OP_EORI_CCR] = 4u,    [M68K_OP_MOVE_FROM_CCR] = 2u,
        [M68K_OP_MOVE_FROM_SR] = 3u,                           [M68K_OP_MOVE_TO_USP] = 7u,
        [M68K_OP_MOVE_FROM_USP] = 3u,                          [M68K_OP_MOVEM_TO_MEM] = 2u,
        [M68K_OP_MOVEM_TO_REG] = 3u,                           [M68K_OP_NOP] = 8u,
        [M68K_OP_STOP] = 8u,       [M68K_OP_RESET] = 255u,     [M68K_OP_PTEST_040] = 25u,
        [M68K_OP_CP_SCC] = 6u,     [M68K_OP_CP_DBCC] = 11u,    [M68K_OP_CP_TRAPCC] = 6u,
        [M68K_OP_CP_BCC] = 7u,     [M68K_OP_CP_SAVE] = 12u,    [M68K_OP_CP_RESTORE] = 13u,
    };

    switch ((m68k_op_t)d->op) {
    case M68K_OP_CACHE: /* the push of a line, and the rest */
        return ((d->raw & 0x18u) == 0x08u && (d->raw & 0x20u) != 0u) ? 6u : 9u;
    case M68K_OP_PFLUSH_040: /* of all that are not global */
        return ((d->raw & 0x18u) == 0x10u) ? 27u : 11u;
    case M68K_OP_MOVE16: /* with an address, both are said to be in memory */
        return ((d->raw & 0x20u) != 0u) ? 8u : ((d->raw & 0x18u) == 0x08u) ? 7u : 6u;
    case M68K_OP_BFTST:
        return memory ? 9u : 3u;
    case M68K_OP_BFEXTU:
    case M68K_OP_BFEXTS:
        return memory ? 9u : 4u;
    case M68K_OP_BFINS:
        return memory ? 9u : 5u;
    case M68K_OP_BFFFO:
        return memory ? 11u : 6u;
    case M68K_OP_BFCHG:
    case M68K_OP_BFCLR:
    case M68K_OP_BFSET:
        return memory ? 10u : 6u;
    case M68K_OP_TAS:
        return memory ? 26u : 2u;
    case M68K_OP_NBCD:
        return memory ? 2u : 3u;
    case M68K_OP_ROXL:
    case M68K_OP_ROXR:
        return memory ? 2u : 5u;
    case M68K_OP_EXT:
        return (d->size == 4u) ? 1u : 2u;
    case M68K_OP_ADDX:
    case M68K_OP_SUBX:
        return memory ? 2u : 1u;
    case M68K_OP_PACK:
        return memory ? 4u : 3u;
    case M68K_OP_UNPK:
        return memory ? 5u : 4u;
    case M68K_OP_MOVEP_TO_MEM:
        return (d->size == 4u) ? 13u : 11u;
    case M68K_OP_MOVEP_TO_REG:
        return (d->size == 4u) ? 10u : 7u;
    default:
        return (k_own[d->op] != 0u) ? k_own[d->op] : 1u;
    }
}

static uint32_t cycles_of_040(const m68k_insn_t *d)
{
    const bool from_memory = M68K_EA_MODE(d->src) >= 2u && d->src < M68K_EA_IMM;
    const bool to_memory = M68K_EA_MODE(d->dst) >= 2u && d->dst < M68K_EA_IMM;
    uint32_t n = own_040(d, from_memory || to_memory) + ea_040(d->src) + ea_040(d->dst);

    if (from_memory && to_memory) {
        n += (d->op == (uint8_t)M68K_OP_CMP) ? 2u : 1u; /* CMPM waits for both */
    }
    if (d->op == (uint8_t)M68K_OP_LEA || d->op == (uint8_t)M68K_OP_JMP ||
        d->op == (uint8_t)M68K_OP_JSR) {
        /* of what they go to nothing is read, and a displacement shows */
        if (M68K_EA_MODE(d->src) == 5u || M68K_EA_MODE(d->src) == 6u ||
            d->src == M68K_EA_PC_DISP || d->src == M68K_EA_PC_INDEX) {
            n++;
        }
    }
    return n;
}

void m68020_decode(uint16_t raw, m68k_model_t model, m68k_insn_t *d)
{
    const uint32_t w = raw;

    m68k_decode(raw, d);
    switch (w >> 12) {
    case 0x0:
        line_0(w, d);
        break;
    case 0x4:
        line_4(w, d);
        break;
    case 0x5:
        if ((w & 0xF8u) == 0xF8u && (w & 7u) >= 2u && (w & 7u) <= 4u) {
            set(d, M68K_OP_TRAPCC, 0u, M68K_EA_NONE, M68K_EA_NONE);
            d->words = ((w & 7u) == 2u) ? 2u : ((w & 7u) == 3u) ? 3u : 1u;
            d->cond = (uint8_t)((w >> 8) & 15u);
        }
        break;
    case 0x6:
        if ((w & 0xFFu) == 0xFFu) {
            d->size = 4u;
            d->src = M68K_EA_IMM;
            d->words = 3u;
        }
        break;
    case 0x8:
        if ((w & 0x01F0u) == 0x0140u || (w & 0x01F0u) == 0x0180u) {
            const bool pack = (w & 0x0040u) != 0u;
            const uint32_t mode = ((w & 8u) != 0u) ? 4u : 0u;

            set_ext(d, pack ? M68K_OP_PACK : M68K_OP_UNPK, pack ? 2u : 1u,
                    M68K_EA(mode, w & 7u), M68K_EA(mode, (w >> 9) & 7u));
        }
        break;
    case 0xE:
        line_e(w, d);
        break;
    case 0xF:
        line_f(w, model, d);
        break;
    default:
        break;
    }
    d->cycles = (uint8_t)((model == M68K_MODEL_68040) ? cycles_of_040(d) : cycles_of(d));
}

/* ------------------------------------------------------------------ */
/* An instruction's length                                             */
/* ------------------------------------------------------------------ */

/* The words an addressing mode has, its first at `w`. */
static uint32_t ea_length(uint32_t ea, uint32_t size, const uint16_t *w)
{
    static const uint8_t k_base[4] = {0u, 0u, 1u, 2u};
    static const uint8_t k_outer[8] = {0u, 0u, 1u, 2u, 0u, 0u, 1u, 2u};

    if (M68K_EA_MODE(ea) == 6u || ea == M68K_EA_PC_INDEX) {
        return ((*w & 0x0100u) == 0u) ? 1u : 1u + k_base[(*w >> 4) & 3u] + k_outer[*w & 7u];
    }
    return m68k_ea_words(ea, size);
}

uint32_t m68020_length(const m68k_insn_t *d, const uint16_t *w)
{
    uint32_t n = d->words - m68k_ea_words(d->src, d->size) - m68k_ea_words(d->dst, d->size);

    if (d->op == (uint8_t)M68K_OP_CP_GEN) {
        uint32_t size = 0u;

        n = 2u;
        if ((d->raw & 0x0E00u) != 0u) {
            const uint32_t class = w[1] >> 13;

            if (class == M68K_FPC_REG || class == M68K_FPC_UNDEFINED ||
                (class == M68K_FPC_EA && m68k_fpu_is_constant(w[1]))) {
                return n;
            }
            if (d->dst == M68K_EA_IMM) {
                /* in bytes, an even number of them */
                if (class == M68K_FPC_EA) {
                    size = (m68k_fpu_bytes[(w[1] >> 10) & 7u] + 1u) & ~1u;
                } else {
                    size = 4u * (uint32_t)__builtin_popcount(w[1] & 0x1C00u);
                }
                return n + size / 2u;
            }
        }
        return n + ea_length(d->dst, 4u, &w[n]);
    }
    /* the source's, then the destination's, after what is the word's own */
    n += ea_length(d->src, d->size, &w[n]);
    return n + ea_length(d->dst, d->size, &w[n]);
}

#endif /* M68K_020 */
