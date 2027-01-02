/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv81m.h - what an ARMv8.1-M core executes that ARMv8-M does not.
 *
 * armv81m.c has the scalar instructions -- the low-overhead loops, the
 * conditional selects, the long shifts, and a floating-point unit of
 * three widths -- and armv81m_mve.c the vector ones, decoded from the
 * table scripts/mve-table.py writes. The interpreter hands both what
 * armv81m_claims says is theirs.
 */
#ifndef ARMV81M_H
#define ARMV81M_H

#include "armv7m/armv7m_cpu.h"
#include "armv7m/armv7m_decode.h"

#include "armv7m/armv7m_disasm.h" /* ARMV7M_ENABLE_DISASM */

#include "armv81m_fp.h"

/* The operations of the table. */
typedef enum {
#define MVE_OP(o) MVE_##o,
#include "armv81m_mve.inc"
#undef MVE_OP
    MVE_NOPS
} mve_op_t;

/* One encoding. `mask` and `value` pick it out, the first that matches;
 * `size` says where its lane size is, `core` its general registers, and
 * `flags` what else it asks. */
typedef struct {
    uint32_t mask;
    uint32_t value;
    uint16_t flags;
    uint8_t op;
    uint8_t size : 4;
    uint8_t core : 4;
#if ARMV7M_ENABLE_DISASM
    const char *fmt;
#endif
} mve_row_t;

/* mve_row_t::flags. */
enum {
    F_N0 = 1 << 0, /* the lane sizes that are not this instruction */
    F_N1 = 1 << 1,
    F_N2 = 1 << 2,
    F_N3 = 1 << 3,
    F_SC = 1 << 4, /* the last operand is a general register */
    F_UX = 1 << 5, /* unsigned and exchanged: UNDEFINED */
    F_RD = 1 << 6, /* Rm 13 is another encoding */
    F_RN = 1 << 7, /* Rn 15 is another encoding */
    F_LN = 1 << 8, /* a lane's number, with holes */
    F_PW = 1 << 9, /* neither indexed nor written back: another */
    F_SG = 1 << 10, /* a load whose signed form must widen */
    F_WB = 1 << 11, /* what memory holds: bytes, */
    F_WH = 1 << 12, /* halfwords, */
    F_WW = 1 << 13, /* words */
    F_RA = 1 << 14  /* into one general register, all of a vector */
};

/* A decoded instruction: the row, and log2 of its lane's bytes. */
typedef struct {
    const mve_row_t *row; /* NULL: no MVE instruction */
    uint32_t lane;
    bool refused; /* one it is, and that a Cortex-M55 will not run */
} mve_insn_t;

/* VPR: P0, a bit a byte of the vector, and the two VPT masks. */
#define VPR_P0 0x0000FFFFu
#define VPR_MASK01 0x000F0000u
#define VPR_MASK23 0x00F00000u
#define VPR_MASK (VPR_MASK01 | VPR_MASK23)

/* EPSR.ECI: which beats of the instruction at the pc have been done. It
 * is in the bits of an IT block's condition, whose own mask is then 0. */
#define ECI_SHIFT 12
#define ECI_MASK (0xFu << ECI_SHIFT)
enum { ECI_NONE = 0, ECI_A0 = 1, ECI_A0A1 = 2, ECI_A0A1A2 = 4, ECI_A0A1A2B0 = 5 };

/* LTPSIZE(): 4, which is no tail predication, unless the current context
 * has floating-point state -- the Secure one's its own. */
static inline uint32_t armv81m_ltpsize(const armv7m_cpu_t *c)
{
    uint32_t mine = ARMV7M_CONTROL_FPCA;

#if ARMV8M_TZ_ANY
    if (armv7m_is_tz(c) && c->secure) {
        mine |= ARMV8M_CONTROL_SFPA;
    }
#endif
    return (c->control & mine) == mine ? (c->fpscr >> 16) & 7u : 4u;
}

/* Whether a 32-bit encoding is one armv81m_exec decides about. */
static inline bool armv81m_claims(uint32_t w0, uint32_t w1)
{
    return (w0 & 0xEC00u) == 0xEC00u || /* the coprocessor space */
           ((w0 & 0xF800u) == 0xF000u && (w1 & 0xD001u) == 0xC001u) ||
           ((w0 & 0xFFF0u) == 0xEA50u &&
            ((w1 & 0x8000u) != 0u || (w1 & 0x000Du) == 0x000Du)) ||
           (w0 & 0xFFDFu) == 0xE89Fu; /* CLRM */
}

/* Whether a Cortex-M55 refuses one in an IT block, and it does so where the condition
 * does not hold too: UNDEFINED, of all that ARM leaves UNPREDICTABLE there. */
bool armv81m_not_in_it(uint32_t w0, uint32_t w1);
/* CSDB's second halfword, behind F3AF: the one of those that is not claimed. */
#define ARMV81M_CSDB 0x8014u

/* What a Cortex-M55 runs a refused encoding as, or false: more should-be
 * bits that it does not look at than armv8m_canonical's Cortex-M33. */
bool armv81m_canonical(uint16_t *pw0, uint16_t *pw1);

/* An exception returned here with EPSR.ECI or ICI set: is this something
 * that can be resumed partway? INVSTATE otherwise. */
bool armv81m_continues(const armv7m_cpu_t *c, uint16_t w0, uint16_t w1,
                       uint32_t len);

/* Decode by the table; row NULL where it is no MVE instruction. */
mve_insn_t armv81m_mve_decode(uint32_t w);
/* A row by its place in the table, for a caller that keeps a byte of it. */
uint32_t armv81m_mve_index(const mve_row_t *row);
const mve_row_t *armv81m_mve_row(uint32_t i);
uint32_t armv81m_mve_count(void);

/* AdvSIMDExpandImm, and which of eq ne cs hi ge lt gt le a VCMP asks. */
uint64_t armv81m_expand_imm(uint32_t op, uint32_t cmode, uint32_t imm8);
uint32_t armv81m_vcmp_cond(uint32_t w);

/* One of the scalar unit's that computes, 1110 1110 ... 0 and 1111 1110 ... 0. */
armv7m_exc_t armv81m_fp_dp(armv7m_cpu_t *c, uint32_t w0, uint32_t w1);

/* One claimed instruction, r[15] already past it. */
armv7m_exc_t armv81m_exec(armv7m_cpu_t *c, uint16_t w0, uint16_t w1,
                          uint32_t pc);
/* One MVE instruction, the unit known to be on and the context's own. */
armv7m_exc_t armv81m_mve_exec(armv7m_cpu_t *c, uint32_t w, mve_insn_t d);

/* EMU_IR_NATIVE_V's meaning. */
uint32_t armv81m_mve_native(emu_cpu_t *cpu, uint32_t w, uint32_t p, uint32_t x);

/* What can be written of an M55's ACTLR (tz_v81.c `tz81-own`): none of it does
 * anything here. */
#if ARMV8M_TZ_ANY
#define ARMV81M_ACTLR_WRITABLE(c)                                                       \
    (armv7m_is_tz(c) && (c)->secure ? 0x0803FCFCu : 0x0803DCFCu)
#else
#define ARMV81M_ACTLR_WRITABLE(c) 0x0803DCFCu
#endif

/* The bytes of a vector that a loop's tail and a VPT block let an instruction at
 * the pc write. */
uint32_t armv81m_mve_mask(const armv7m_cpu_t *c);

/* What armv7m_interp.c lends: APSR conditions, and the accesses. */
bool armv81m_cond_holds(const armv7m_cpu_t *c, uint32_t cond);

#endif /* ARMV81M_H */
