/* SPDX-License-Identifier: Apache-2.0 */
/*
 * m68k_decode.h - the MC68000's instructions, from the operation word.
 *
 * The operation word decides everything but the values: which
 * instruction, its size, its two addressing modes and how many extension
 * words follow. That is the 68000's own property and not the family's --
 * from the 68020 on an index extension word can ask for more -- and it is
 * what lets one table entry per operation word be a whole decode
 * (m68k_interp.c), and lets the interpreter fetch an instruction before it
 * starts it.
 *
 * Every one of the 65,536 is checked against binutils' disassembler for
 * the 68000, text and length: tests/m68k-check/check.py.
 */
#ifndef M68K_DECODE_H
#define M68K_DECODE_H

#include "m68k_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    M68K_OP_ILLEGAL = 0,
    M68K_OP_LINE_A,
    M68K_OP_LINE_F,
    /* data movement */
    M68K_OP_MOVE,
    M68K_OP_MOVEA,
    M68K_OP_MOVEQ,
    M68K_OP_MOVEM_TO_MEM,
    M68K_OP_MOVEM_TO_REG,
    M68K_OP_MOVEP_TO_MEM,
    M68K_OP_MOVEP_TO_REG,
    M68K_OP_LEA,
    M68K_OP_PEA,
    M68K_OP_LINK,
    M68K_OP_UNLK,
    M68K_OP_EXG,
    M68K_OP_SWAP,
    /* arithmetic and logic: src op dst -> dst */
    M68K_OP_ADD,
    M68K_OP_ADDA,
    M68K_OP_ADDX,
    M68K_OP_SUB,
    M68K_OP_SUBA,
    M68K_OP_SUBX,
    M68K_OP_CMP,
    M68K_OP_CMPA,
    M68K_OP_AND,
    M68K_OP_OR,
    M68K_OP_EOR,
    M68K_OP_MULU,
    M68K_OP_MULS,
    M68K_OP_DIVU,
    M68K_OP_DIVS,
    M68K_OP_ABCD,
    M68K_OP_SBCD,
    /* one operand */
    M68K_OP_NBCD,
    M68K_OP_NEG,
    M68K_OP_NEGX,
    M68K_OP_NOT,
    M68K_OP_CLR,
    M68K_OP_TST,
    M68K_OP_TAS,
    M68K_OP_EXT,
    M68K_OP_SCC,
    /* shifts and rotates: count in src, or 1 on a memory word */
    M68K_OP_ASL,
    M68K_OP_ASR,
    M68K_OP_LSL,
    M68K_OP_LSR,
    M68K_OP_ROXL,
    M68K_OP_ROXR,
    M68K_OP_ROL,
    M68K_OP_ROR,
    /* bits: number in src */
    M68K_OP_BTST,
    M68K_OP_BCHG,
    M68K_OP_BCLR,
    M68K_OP_BSET,
    /* control flow */
    M68K_OP_BCC,
    M68K_OP_BRA,
    M68K_OP_BSR,
    M68K_OP_DBCC,
    M68K_OP_JMP,
    M68K_OP_JSR,
    M68K_OP_RTS,
    M68K_OP_RTR,
    M68K_OP_RTE,
    M68K_OP_CHK,
    M68K_OP_TRAP,
    M68K_OP_TRAPV,
    M68K_OP_NOP,
    /* the status register and the system */
    M68K_OP_MOVE_TO_CCR,
    M68K_OP_MOVE_TO_SR,
    M68K_OP_MOVE_FROM_SR,
    M68K_OP_MOVE_TO_USP,
    M68K_OP_MOVE_FROM_USP,
    M68K_OP_ANDI_CCR,
    M68K_OP_ORI_CCR,
    M68K_OP_EORI_CCR,
    M68K_OP_ANDI_SR,
    M68K_OP_ORI_SR,
    M68K_OP_EORI_SR,
    M68K_OP_STOP,
    M68K_OP_RESET,
#if M68K_020
    /* the later processors' (m68020_decode.c) */
    M68K_OP_BKPT,
    M68K_OP_RTD,
    M68K_OP_EXTB,
    M68K_OP_MOVE_FROM_CCR,
    M68K_OP_MOVEC_FROM,
    M68K_OP_MOVEC_TO,
    M68K_OP_MOVES,
    M68K_OP_MUL_L,
    M68K_OP_DIV_L,
    M68K_OP_CHK2,
    M68K_OP_CAS,
    M68K_OP_CAS2,
    M68K_OP_BFTST,
    M68K_OP_BFEXTU,
    M68K_OP_BFCHG,
    M68K_OP_BFEXTS,
    M68K_OP_BFCLR,
    M68K_OP_BFFFO,
    M68K_OP_BFSET,
    M68K_OP_BFINS,
    M68K_OP_PACK,
    M68K_OP_UNPK,
    M68K_OP_TRAPCC,
    M68K_OP_CP_GEN,
    M68K_OP_CP_SCC,
    M68K_OP_CP_DBCC,
    M68K_OP_CP_TRAPCC,
    M68K_OP_CP_BCC,
    M68K_OP_CP_SAVE,
    M68K_OP_CP_RESTORE,
    /* a 68040's: CINV and CPUSH, and its unit's own two */
    M68K_OP_MOVE16,
    M68K_OP_CACHE,
    M68K_OP_PFLUSH_040,
    M68K_OP_PTEST_040,
#endif
    M68K_OP_COUNT
} m68k_op_t;

/* A switch that has no use for them names them all the same. */
#if M68K_020
#define M68K_020_CASES \
    case M68K_OP_BKPT: case M68K_OP_RTD: case M68K_OP_EXTB:                            \
    case M68K_OP_MOVE_FROM_CCR: case M68K_OP_MOVEC_FROM: case M68K_OP_MOVEC_TO:        \
    case M68K_OP_MOVES: case M68K_OP_MUL_L: case M68K_OP_DIV_L: case M68K_OP_CHK2:     \
    case M68K_OP_CAS: case M68K_OP_CAS2: case M68K_OP_BFTST: case M68K_OP_BFEXTU:      \
    case M68K_OP_BFCHG: case M68K_OP_BFEXTS: case M68K_OP_BFCLR: case M68K_OP_BFFFO:   \
    case M68K_OP_BFSET: case M68K_OP_BFINS: case M68K_OP_PACK: case M68K_OP_UNPK:      \
    case M68K_OP_TRAPCC: case M68K_OP_CP_GEN: case M68K_OP_CP_SCC:                     \
    case M68K_OP_CP_DBCC: case M68K_OP_CP_TRAPCC: case M68K_OP_CP_BCC:                 \
    case M68K_OP_CP_SAVE: case M68K_OP_CP_RESTORE: case M68K_OP_MOVE16:                \
    case M68K_OP_CACHE: case M68K_OP_PFLUSH_040: case M68K_OP_PTEST_040:
#else
#define M68K_020_CASES
#endif

/*
 * An addressing mode is the operation word's own six bits, mode then
 * register. The two that are not one: a count or a displacement that is
 * in the operation word (`quick`), and nothing at all.
 */
#define M68K_EA(mode, reg) ((uint8_t)(((mode) << 3) | (reg)))
#define M68K_EA_MODE(ea) ((uint32_t)(ea) >> 3)
#define M68K_EA_REG(ea) ((uint32_t)(ea) & 7u)
#define M68K_EA_DN(r) M68K_EA(0u, (r))
#define M68K_EA_AN(r) M68K_EA(1u, (r))
#define M68K_EA_ABS_W 0x38u
#define M68K_EA_ABS_L 0x39u
#define M68K_EA_PC_DISP 0x3Au
#define M68K_EA_PC_INDEX 0x3Bu
#define M68K_EA_IMM 0x3Cu
#define M68K_EA_QUICK 0x40u
#define M68K_EA_NONE 0x41u

typedef struct m68k_insn {
    uint16_t raw;  /* the operation word                              */
    uint8_t op;    /* m68k_op_t                                       */
    uint8_t size;  /* 1, 2 or 4; 0 where the instruction has none     */
    uint8_t src;   /* addressing modes, above                         */
    uint8_t dst;
    uint8_t words; /* the whole instruction, 1 to 5                   */
    int8_t quick;  /* MOVEQ's and a short branch's value, ADDQ's and a
                    * shift's 1 to 8, TRAP's number                   */
    uint8_t cond;  /* Bcc, DBcc, Scc                                  */
    uint8_t cycles; /* clock periods, but for what the data adds      */
} m68k_insn_t;

/* Decode an operation word. An instruction this core does not have is
 * M68K_OP_ILLEGAL, or its line's op, and one word long. */
void m68k_decode(uint16_t raw, m68k_insn_t *d);

/* Extension words an addressing mode takes, for an operand of `size`. */
uint32_t m68k_ea_words(uint32_t ea, uint32_t size);
/* Clock periods working out its address takes beside fetching them. */
uint32_t m68k_ea_idle(uint32_t ea);

/*
 * Clock periods to calculate an address and fetch an operand of `size`
 * from it (UM table 8-1). `cycles` above is the whole instruction's, by
 * the tables of UM section 8, and what they leave to the data is added
 * where the data is known: a shift count or a register list that is not
 * in the operation word, a multiplier's bits, and which way a condition
 * went. The divides are charged the manual's maximum, which it says is
 * within 10% of the least.
 */
uint32_t m68k_ea_cycles(uint32_t ea, uint32_t size);

/*
 * Clock periods from the instruction's start to the start of the bus cycle
 * that is its `nth` read of data, or write, a long word being two. It is
 * for a device whose register does something at a moment: an instruction is
 * otherwise done at its start. The manual gives the cycles and not their
 * order, which is SingleStepTests', every access of every case. An
 * exception's frame is not the instruction's.
 */
uint32_t m68k_access_time(const m68k_insn_t *d, bool write, uint32_t nth);

/*
 * Which of the two words after the instruction it has fetched already when it
 * stores: bit 0 the first of them, bit 1 the second. A store there does not
 * change what runs next. `low` is for the low half of a long word, which ADDX
 * and SUBX store on the other side of a fetch from the high one. What goes
 * elsewhere holds nothing of what follows it. SingleStepTests' again.
 */
uint32_t m68k_words_held(const m68k_insn_t *d, bool low);
/* An instruction of one word after which the next is fetched, though it was
 * held: a jump's target, and what follows a change of SR or CCR. */
bool m68k_fetches_anew(const m68k_insn_t *d);

/* The op's name, for reports. */
const char *m68k_op_name(uint32_t op);

#ifdef __cplusplus
}
#endif

#endif /* M68K_DECODE_H */
