/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv7m_irb.h - what the Cortex-M translators are written with.
 *
 * armv7m_ir.c lowers the instructions every Cortex-M here has, and
 * armv81m_ir.c those only ARMv8.1-M does; this is the instruction being
 * lowered, the guest's registers as the IR names them, and the few
 * shapes both build. Included by the two and by nobody else.
 */
#ifndef ARMV7M_IRB_H
#define ARMV7M_IRB_H

#include "armv7m/armv7m_cpu.h"
#include "armv7m/armv7m_decode.h"
#include "armv7m/armv7m_etm.h"

#include "emu/emu_ir.h"

/* Guest "registers" beyond r0-r15. */
#define R_SP 13u
#define R_PC 15u
#define R_XPSR 16u
#define R_CTX 17u /* the low word of jit_ctx */
#define R_FLAGS 18u /* jit_nzcv: N, Z, C and V where the APSR has them */
#define R_VPR 19u /* ARMv8.1-M's */

/* The first of the vectors no instruction can name (armv7m_cpu_t::vtmp),
 * and what a7_ir_helpers holds for armv81m_ir.c. */
#define ARMV81M_VTMP 8u
#define A7_HELPER_STEP 0u
#define A7_HELPER_STEP_CTX 1u
#define A7_HELPER_VMEM 2u
#define A7_HELPER_VMEM_VPT 6u /* ...in a VPT block */
#define A7_HELPER_MVE 3u
#define A7_MVE_MEMBER (1u << 16) /* HELPER_MVE's: in a VPT block, or opening it */
#define A7_HELPER_FENCE 4u /* two cores as threads: a DMB, and an ISB */
#define A7_HELPER_ISB 5u
#define A7_HELPER_ETM 7u /* and on: one a kind of branch, ARMV7M_ETM_* */

/* Frontend-private bits in a LOAD or STORE's spec: MemA, not MemU; and no
 * access at all but this instruction, stepped (guard_fnc_return). */
#define A7_MEM_ALIGNED (1u << 4)
#define A7_MEM_STEP (1u << 5)

#define NOT EMU_IR_NO_TEMP

typedef emu_ir_block_t B;
typedef armv7m_insn_t I;

typedef struct {
    B *b;
    armv7m_cpu_t *c;
    uint32_t pc;   /* of the instruction being lowered            */
    uint32_t len;
    uint32_t insn; /* w0 | w1 << 16                               */
    uint32_t ctx;  /* what the block is being built for           */
    /*
     * Inside an IT block: `cond` is this instruction's condition as a
     * 0/1 value, and every register and flag write becomes a choice
     * between the new value and the old. `last` says a branch is legal.
     */
    bool in_it;
    bool it_last;
    uint16_t cond;
    uint16_t cmask; /* 0 or ~0 from `cond`, made on first use      */
    /*
     * ITSTATE for this member, and xPSR as it was just before its
     * access -- with ITSTATE zero, since no block begins inside one and
     * every access puts it back. What a member that accesses memory
     * needs to make a fault stack the right state; see it_access.
     */
    uint32_t itstate;
    uint16_t it_xpsr;
    /*
     * ARMv8.1-M's: the lanes of LTPSIZE's width a tail-predicated loop
     * leaves an instruction, a temp the vector instructions of a block
     * share until one writes lr or the interpreter runs; NOT before.
     */
    uint16_t *tail;
    uint16_t *bytes; /* and the bytes that is of a vector          */
    /* A VPT block's masks before this member of it, 0 outside of one, and P0
     * then: a temp, or NOT where it is in VPR alone. */
    uint8_t vpt;
    uint16_t p0;
    bool ends;      /* the instruction left the block              */
    bool counted;   /* ...or emitted its own RETIRE                */
    bool called;    /* lowered to a call of the interpreter's own  */
    bool told;      /* ...or it tells the ETM where it goes        */
} T;

static inline uint16_t K(B *b, uint32_t v)
{
    return emu_ir_const(b, v);
}

static inline uint16_t G(B *b, uint32_t r)
{
    return emu_ir_get(b, r);
}

static inline uint16_t OP(B *b, emu_ir_op_t op, uint16_t x, uint16_t y)
{
    return emu_ir_alu(b, op, x, y);
}

static inline uint16_t OPI(B *b, emu_ir_op_t op, uint16_t x, uint32_t imm)
{
    return emu_ir_emit(b, op, 0u, x, NOT, imm, 0u);
}

static inline uint16_t CC(B *b, emu_ir_cond_t cond, uint16_t x, uint16_t y)
{
    return emu_ir_emit(b, EMU_IR_SETCC, (uint8_t)cond, x, y, 0u, 0u);
}

/* Constants as operands: the fusion pass makes immediates of them where
 * the host has the form, which is not this file's business to know. */
static inline uint16_t ANDK(B *b, uint16_t x, uint32_t k)
{
    return OP(b, EMU_IR_AND, x, K(b, k));
}

static inline uint16_t XORK(B *b, uint16_t x, uint32_t k)
{
    return OP(b, EMU_IR_XOR, x, K(b, k));
}

static inline uint16_t ADDK(B *b, uint16_t x, uint32_t k)
{
    return (k == 0u) ? x : OP(b, EMU_IR_ADD, x, K(b, k));
}

/* Shifts by a constant 0..31; the IR masks the count, so 32 is not this. */
static inline uint16_t SHL(B *b, uint16_t x, uint32_t n)
{
    return (n == 0u) ? x : OPI(b, EMU_IR_SHLI, x, n);
}

static inline uint16_t SHR(B *b, uint16_t x, uint32_t n)
{
    return (n == 0u) ? x : OPI(b, EMU_IR_SHRI, x, n);
}

static inline uint16_t SAR(B *b, uint16_t x, uint32_t n)
{
    return (n == 0u) ? x : OPI(b, EMU_IR_SARI, x, n);
}

static inline void retire(T *t)
{
    (void)emu_ir_emit(t->b, EMU_IR_RETIRE, 0u, NOT, NOT, 0u, 0u);
    t->counted = true;
}

/* pc as an operand is this instruction's address plus four. */
static inline uint16_t rreg(T *t, uint32_t n)
{
    return (n == R_PC) ? K(t->b, t->pc + 4u) : G(t->b, n);
}

/* cond ? nv : ov, without a branch: the IR has none inside a block. */
static inline uint16_t sel(T *t, uint16_t nv, uint16_t ov)
{
    B *const b = t->b;

    if (t->cmask == NOT) {
        t->cmask = OP(b, EMU_IR_SUB, K(b, 0u), t->cond);
    }
    return OP(b, EMU_IR_XOR, ov,
              OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, nv, ov), t->cmask));
}

/* A register write that cannot be sp, or is sp plus a multiple of four. */
static inline void wreg_aligned(T *t, uint32_t n, uint16_t v)
{
    if (t->in_it) {
        v = sel(t, v, G(t->b, n));
    }
    emu_ir_put(t->b, n, v);
}

/*
 * **sp's bits [1:0] are always zero on the M7**, whatever instruction
 * writes it (the interpreter's sp_write): masked here, at translation,
 * so a block pays one AND where it writes sp and nothing elsewhere.
 * Push, pop, LDM/STM and LDRD/STRD writebacks, and sp plus or minus a
 * multiple of four, go through wreg_aligned instead.
 */
static inline void wreg(T *t, uint32_t n, uint16_t v)
{
    if (n == R_SP) {
        v = OP(t->b, EMU_IR_AND, v, K(t->b, ~3u));
    }
    wreg_aligned(t, n, v);
}

/*
 * Around a memory access: the predicate it runs under, and ITSTATE made
 * real for the length of it.
 *
 * Everything else in an IT block is computed and then selected, so
 * ITSTATE never has to exist at run time. An access is not -- it is
 * predicated instead (emu_ir_mem_if) -- and it can fault, which is the
 * one way a member is observed part way: the exception stacks xPSR, and
 * the handler returns into the rest of the block by the ITSTATE it
 * finds there. So xPSR carries this member's ITSTATE across the access
 * and gets its old value back straight after. Between two accesses the
 * dead-put pass drops the restore; a block with one access pays two
 * stores.
 *
 * Outside an IT block both are free: no predicate, no xPSR traffic.
 *
 * **xPSR as it is at this access, not as the block found it.** An
 * earlier member can have written it -- SMLABT, QADD and SSAT set Q --
 * and a value read once at the IT instruction put the old one back
 * around every later access, so Q set inside an IT block was lost as
 * soon as a load or a store followed it there. fuzz-armv7m-jit, with
 * the device dictionary: `smlabtcs` then `ldrhcs` that faulted, the
 * exception stacking xPSR without Q
 * (armv7m-jit/q-set-in-it-lost-at-access).
 */
static inline uint16_t it_access(T *t)
{
    if (!t->in_it) {
        return NOT;
    }
    t->it_xpsr = G(t->b, R_XPSR);
    emu_ir_put(t->b, R_XPSR,
               OP(t->b, EMU_IR_OR, t->it_xpsr,
                  K(t->b, armv7m_it_put(0u, t->itstate))));
    return t->cond;
}

static inline void it_access_done(T *t)
{
    if (t->in_it) {
        emu_ir_put(t->b, R_XPSR, t->it_xpsr);
    }
}

/*
 * An address for a MemA access -- LDRD, LDM, PUSH and the rest -- that
 * an inlined access cannot be allowed to perform if it is misaligned.
 *
 * The inlined path checks that an address is inside the window and
 * nothing else, so a misaligned LDRD into RAM would simply load, where
 * the architecture requires a fault. There is no branch to put in front
 * of it. Instead a misaligned address has its top four bits set, which
 * takes it out of any window and so to the checked path -- and that
 * tests the low bits, which are untouched, before it looks at the rest.
 * UNALIGNED records no address, so the bits set here are never seen.
 *
 * Four operations per instruction, not per access: the alignment of
 * every word a PUSH writes is the alignment of its base.
 */
static inline uint16_t aligned_to(T *t, uint16_t base, uint32_t size)
{
    B *const b = t->b;

    if (!b->has_fast) {
        return base;
    }
    return OP(b, EMU_IR_OR, base,
              ANDK(b, OP(b, EMU_IR_SUB, K(b, 0u), ANDK(b, base, size - 1u)),
                   0xF0000000u));
}

static inline uint16_t aligned_base(T *t, uint16_t base)
{
    return aligned_to(t, base, 4u);
}

/* ARM's condition as the IR's, under flags_arm_carry: CS is GEU. */
static inline emu_ir_cond_t ir_cond(uint32_t cond)
{
    static const uint8_t k[14] = {
        EMU_IR_C_EQ,  EMU_IR_C_NE,  EMU_IR_C_GEU, EMU_IR_C_LTU, EMU_IR_C_MI,
        EMU_IR_C_PL,  EMU_IR_C_VS,  EMU_IR_C_VC,  EMU_IR_C_GTU, EMU_IR_C_LEU,
        EMU_IR_C_GE,  EMU_IR_C_LT,  EMU_IR_C_GT,  EMU_IR_C_LE,
    };

    return (cond < 14u) ? (emu_ir_cond_t)k[cond] : EMU_IR_C_ALWAYS;
}

/*
 * A condition as a 0/1 value.
 *
 * The eight base conditions; an odd condition number is the inverse of
 * the even one below it, which is how the architecture numbers them. So
 * each case spells both senses and nothing is inverted afterwards.
 */
static inline uint16_t cond01(B *b, uint32_t cond)
{
    const emu_ir_cond_t c = ir_cond(cond);

    if (c == EMU_IR_C_ALWAYS) {
        return K(b, 1u);
    }
    /*
     * From the flag word. After a compare in the same block,
     * pass_cond_forward makes it the compare of its operands, and after a
     * logical operation EQ, NE, MI and PL the result against zero.
     */
    return emu_ir_emit(b, EMU_IR_GETCOND, (uint8_t)c, NOT, NOT, 0u, 0u);
}

static inline void exit_const(T *t, uint32_t target)
{
    retire(t);
    (void)emu_ir_emit(t->b, EMU_IR_EXIT, 0u, NOT, NOT, target, 0u);
    t->ends = true;
}

/* Leave if a 0/1 value is set; fall through otherwise. */
static inline void exit_if(T *t, uint16_t c01, uint32_t target)
{
    retire(t);
    (void)emu_ir_emit(t->b, EMU_IR_EXIT_IF, EMU_IR_C_NE, c01, K(t->b, 0u),
                      target, 0u);
}

#if ARMV7M_TU
static inline bool traced(const T *t)
{
    return (t->ctx & ARMV7M_CTX_TRACED) != 0u;
}

/*
 * A block that is traced tells the ETM of the branch that it is about to
 * make, `to` with bit 0 as armv7m_etm_branch has it. Before the exit, and
 * behind all of the instruction that may fault. A macro, so that `to` is not
 * even built for a block that is not.
 */
#define tell(t, kind, to)                                                   \
    do {                                                                    \
        if (traced(t)) {                                                    \
            tell_etm((t), (kind), (to));                                    \
        }                                                                   \
    } while (0)

static inline void tell_etm(T *t, uint32_t kind, uint16_t to)
{
    (void)emu_ir_emit(t->b, EMU_IR_HELPER, 0u, K(t->b, t->pc), to,
                      A7_HELPER_ETM + kind, 0u);
    t->told = true;
}

/* Where a branch goes that is taken if a 0/1 value is set. */
static inline uint16_t either(T *t, uint16_t c01, uint32_t target)
{
    B *const b = t->b;
    const uint32_t next = t->pc + t->len;

    return OP(b, EMU_IR_ADD, K(b, next),
              ANDK(b, OP(b, EMU_IR_SUB, K(b, 0u), c01), (target | 1u) - next));
}

/*
 * Is there something in this instruction that the ETM is not told of? It has an
 * atom and is none of the branches above, or it leaves the block for somewhere
 * that nobody knows here: the interpreter's, with armv7m_tu_run to watch it.
 */
static inline bool untold(const T *t)
{
    return traced(t) && !t->told &&
           (t->ends || armv7m_etm_atom(t->c, (uint16_t)t->insn,
                                       (uint16_t)(t->insn >> 16)));
}
#else
#define tell(t, kind, to) ((void)0)
#define untold(t) false
#endif

#if ARMV81M_ANY
/*
 * One instruction armv81m_claims, not inside an IT block (armv81m_ir.c).
 * False where the interpreter is to run it, with whatever was emitted for
 * the caller to discard.
 */
bool armv81m_ir_lower(T *t);

/* The masks that `insn` gives a VPT block, 0 where it opens none or what it does is
 * not for translated code; the block opened, with t->vpt and t->p0 as its first
 * member finds them; and may `insn` be in one? */
uint32_t armv81m_ir_opens(const T *t);
void armv81m_ir_open(T *t);
bool armv81m_ir_member(uint32_t insn);

/* Where the statistics count one that came to a call: armv7m_op_t where
 * ARMv8-M has it, after those a MVE operation's, and the last for a scalar
 * one of ARMv8.1-M's. */
#define A7_STAT_V81(op) ((uint32_t)ARMV7M_OP_COUNT + (op))
uint32_t armv81m_ir_stat(uint32_t insn);
#endif

#endif /* ARMV7M_IRB_H */
