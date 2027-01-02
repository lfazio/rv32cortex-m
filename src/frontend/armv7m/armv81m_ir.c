/* SPDX-License-Identifier: Apache-2.0 */
/*
 * armv81m_ir.c - what ARMv8.1-M adds, lowered to IR.
 *
 * armv7m_ir.c hands over each instruction armv81m_claims, and gives the
 * interpreter what comes back false: a helper call, after which the block
 * stops if the instruction branched or moved the context (a7_ir_step_ctx).
 *
 * **The state a loop predicates with is the block's context.** LTPSIZE
 * says whether a LE is one at all and how much a LETP takes off lr, so it
 * is known here and not asked at run time (ARMV81M_CTX_LTP), and an
 * instruction that changes it writes the context word beside FPSCR and
 * leaves by a jump, which finds the next block by both.
 */

#include "armv7m/armv7m_ir.h"

#include "armv7m_ir_fp.h"
#include "armv7m_irb.h"

#include "armv81m.h"

#include "emu/emu_jit.h"

#if EMU_HAVE_JIT

#define R_LR 14u

static inline uint32_t bit(uint32_t w, uint32_t n)
{
    return (w >> n) & 1u;
}

static uint32_t ltpsize(const T *t)
{
    return (t->ctx & ARMV81M_CTX_LTP) >> ARMV81M_CTX_LTP_SHIFT;
}

/* ExecuteFPCheck has nothing to do: see the context's FP bit. */
static bool fp_live(const T *t)
{
    return (t->ctx & ARMV7M_CTX_FP) != 0u;
}

/* ------------------------------------------------------------------ */
/* Loops                                                               */
/* ------------------------------------------------------------------ */

/* FPSCR.LTPSIZE = n, and out to `target` in the context that makes. */
static void exit_ltpsize(T *t, uint32_t n, uint32_t target)
{
    B *const b = t->b;

    const uint16_t was =
        emu_ir_emit(b, EMU_IR_FGET, 0u, NOT, NOT, ARMV7M_IR_FPSCR, 0u);

    (void)emu_ir_emit(b, EMU_IR_FPUT, 0u,
                      OP(b, EMU_IR_OR, ANDK(b, was, ~FPS_LTPSIZE_MASK),
                         K(b, n << FPS_LTPSIZE_SHIFT)),
                      NOT, ARMV7M_IR_FPSCR, 0u);
    emu_ir_put(b, R_CTX,
               K(b, (t->ctx & ~ARMV81M_CTX_LTP) | (n << ARMV81M_CTX_LTP_SHIFT)));
    if (!t->counted) {
        retire(t);
    }
    (void)emu_ir_emit(b, EMU_IR_EXIT, EMU_IR_EXIT_JUMP, K(b, target), NOT, 0u, 0u);
    t->ends = true;
}

/*
 * The end of a loop: around again while lr is above `each`, which comes
 * off it. lr is written before the branch as the taken side leaves it and
 * put back after it, so that the side a loop takes has one write.
 */
static void loop_back(T *t, uint32_t each, uint32_t target)
{
    B *const b = t->b;
    const uint16_t n = G(b, R_LR);

    emu_ir_put(b, R_LR, OP(b, EMU_IR_SUB, n, K(b, each)));
    tell(t, ARMV7M_ETM_DIRECT, either(t, CC(b, EMU_IR_C_GTU, n, K(b, each)), target));
    retire(t);
    (void)emu_ir_emit(b, EMU_IR_EXIT_IF, EMU_IR_C_GTU, n, K(b, each), target, 0u);
    emu_ir_put(b, R_LR, n);
}

/* `w0` and `w1` as loops() in armv81m.c reads them, which this follows. */
static bool lower_loop(T *t, uint32_t w0, uint32_t w1)
{
    B *const b = t->b;
    const uint32_t rn = w0 & 15u;
    const uint32_t size = (w0 >> 4) & 3u;
    const bool predicated = bit(w0, 6) == 0u;
    const bool imm = bit(w1, 13) == 0u;
    const uint32_t off = ((w1 & 0x7FEu) << 1) | (bit(w1, 11) << 1);
    const uint32_t next = t->pc + 4u;

    if ((w0 & 0x0780u) != 0u) {
        return true; /* the branch futures */
    }
    if (predicated && rn == 15u) {
        const uint32_t lt = ltpsize(t);

        if (lt > 4u) {
            return false; /* VMSR's: nothing a loop start makes */
        }
        if (!imm) { /* LCTP */
            if (!fp_live(t)) {
                return false;
            }
            exit_ltpsize(t, 4u, next);
        } else if (size == 1u) { /* LETP */
            if (!fp_live(t)) {
                return false;
            }
            loop_back(t, 16u >> lt, next - off);
            if (lt != 4u) {
                exit_ltpsize(t, 4u, next);
            }
        } else if (lt != 4u) {
            return false; /* INVSTATE */
        } else if (size == 0u) { /* LE */
            loop_back(t, 1u, next - off);
        } else { /* the one that loops for ever */
            tell(t, ARMV7M_ETM_DIRECT, K(b, (next - off) | 1u));
            exit_const(t, next - off);
        }
        return true;
    }
    if (armv7m_sp_or_pc(rn) || (predicated && !fp_live(t))) {
        return false;
    }
    {
        const uint16_t n = G(b, rn);

        if (imm) { /* WLS, WLSTP: no iteration at all */
            tell(t, ARMV7M_ETM_DIRECT,
                 either(t, CC(b, EMU_IR_C_EQ, n, K(b, 0u)), next + off));
            retire(t);
            (void)emu_ir_emit(b, EMU_IR_EXIT_IF, EMU_IR_C_EQ, n, K(b, 0u),
                              next + off, 0u);
        }
        if (rn != R_LR) {
            emu_ir_put(b, R_LR, n);
        }
        if (predicated && size != ltpsize(t)) {
            exit_ltpsize(t, size, next);
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* CSEL, CLRM and the long shifts                                      */
/* ------------------------------------------------------------------ */

static bool lower_csel(T *t, uint32_t w0, uint32_t w1)
{
    B *const b = t->b;
    const uint32_t rn = w0 & 15u;
    const uint32_t rm = w1 & 15u;
    const uint32_t op = (w1 >> 12) & 3u;
    const uint32_t rd = (w1 >> 8) & 15u;
    const uint32_t cond = (w1 >> 4) & 15u;
    uint16_t no; /* the value where the condition fails */

    if (armv7m_sp_or_pc(rd) || rn == R_SP || rm == R_SP) {
        return false;
    }
    if (cond >= 14u) { /* always */
        emu_ir_put(b, rd, rn == 15u ? K(b, 0u) : G(b, rn));
        return true;
    }
    if (op == 1u && rn == rm) { /* CSET, CINC: add the opposite condition */
        const uint16_t c = cond01(b, cond ^ 1u);

        emu_ir_put(b, rd, rn == 15u ? c : OP(b, EMU_IR_ADD, G(b, rn), c));
        return true;
    }
    if (op == 2u && rn == 15u && rm == 15u) { /* CSETM */
        emu_ir_put(b, rd,
                   OP(b, EMU_IR_SUB, K(b, 0u), cond01(b, cond ^ 1u)));
        return true;
    }
    t->cond = cond01(b, cond);
    no = rm == 15u ? K(b, 0u) : G(b, rm);
    no = op == 0u   ? no
         : op == 1u ? ADDK(b, no, 1u)
         : op == 2u ? XORK(b, no, 0xFFFFFFFFu)
                    : OP(b, EMU_IR_SUB, K(b, 0u), no);
    emu_ir_put(b, rd, sel(t, rn == 15u ? K(b, 0u) : G(b, rn), no));
    return true;
}

static bool lower_clrm(T *t, uint32_t w1)
{
    if (bit(w1, R_SP) || bit(w1, 15)) {
        return false; /* refused, or the APSR's Q and GE with the rest */
    }
    for (uint32_t i = 0u; i < 15u; i++) {
        if (bit(w1, i)) {
            emu_ir_put(t->b, i, K(t->b, 0u));
        }
    }
    return true;
}

/* A pair of registers shifted by a constant, LSLL, LSRL and ASRL, and the
 * rounding shifts of one. By a register, or saturating: the helper. */
static bool lower_long_shift(T *t, uint32_t w0, uint32_t w1)
{
    B *const b = t->b;
    const uint32_t type = (w1 >> 4) & 3u;
    const uint32_t hi = ((w1 >> 9) & 7u) * 2u + 1u;
    const uint32_t lo = hi == 15u ? w0 & 15u : w0 & 14u;
    uint32_t n = (((w1 >> 12) & 7u) << 2) | ((w1 >> 6) & 3u);
    uint16_t l;
    uint16_t h;

    if ((w1 & 15u) == 13u || armv7m_sp_or_pc(lo) || hi == R_SP || type == 3u) {
        return false;
    }
    n = n == 0u ? 32u : n;
    l = G(b, lo);
    if (hi == 15u) {
        uint16_t v;

        if (type == 0u) {
            return false; /* UQSHL */
        }
        /* URSHR, SRSHR: and one more where the last bit out was set. A
         * signed word rounds to 0 at 32, all of it being sign. */
        v = OP(b, EMU_IR_AND, SHR(b, l, n - 1u), K(b, 1u));
        if (n < 32u) {
            v = OP(b, EMU_IR_ADD, type == 1u ? SHR(b, l, n) : SAR(b, l, n), v);
        } else if (type == 2u) {
            v = K(b, 0u);
        }
        emu_ir_put(b, lo, v);
        return true;
    }
    if (bit(w0, 0) != 0u) {
        return false; /* UQSHLL, URSHRL, SRSHRL */
    }
    h = G(b, hi);
    if (n == 32u) {
        emu_ir_put(b, lo, type == 0u ? K(b, 0u) : h);
        emu_ir_put(b, hi, type == 0u   ? l
                          : type == 1u ? K(b, 0u)
                                       : SAR(b, h, 31u));
        return true;
    }
    if (type == 0u) {
        emu_ir_put(b, lo, SHL(b, l, n));
        emu_ir_put(b, hi, OP(b, EMU_IR_OR, SHL(b, h, n), SHR(b, l, 32u - n)));
    } else {
        emu_ir_put(b, lo, OP(b, EMU_IR_OR, SHR(b, l, n), SHL(b, h, 32u - n)));
        emu_ir_put(b, hi, type == 1u ? SHR(b, h, n) : SAR(b, h, n));
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Vectors                                                             */
/* ------------------------------------------------------------------ */

/*
 * One MVE instruction, in a block whose context has the unit on and no
 * VPT block open -- so that what an instruction may write is the tail of
 * its loop's last turn, or everything.
 *
 * **What the IR has an operation for is the IR's, and the rest a call**
 * (a7_ir_mve) to the interpreter's own function with the decoding done:
 * floating point, whose flushing to zero is no host's, everything that
 * saturates, the gathers.
 */

/* Nothing of a loop's tail is known any more. */
static void tail_forget(T *t)
{
    *t->tail = NOT;
    *t->bytes = NOT;
}

/* A general register, by an instruction whose others may want the lanes
 * lr leaves them. */
static void put_gpr(T *t, uint32_t n, uint16_t v)
{
    if (n == R_LR) {
        tail_forget(t);
    }
    wreg(t, n, v);
}

/* The masks that a VPST, VPT or VCMP has for the block behind it; 0, none. */
static uint32_t vpt_masks(uint32_t insn)
{
    return (bit(insn, 6) << 3) | (insn >> 29);
}

/*
 * How many lanes of 1 << es bytes an instruction writes: all, or in a
 * tail-predicated loop as many as lr has left -- whose count is of
 * LTPSIZE's lanes, so that a wider one may be cut in the middle: NOT, and
 * the interpreter's.
 */
static uint16_t lanes(T *t, uint32_t es)
{
    B *const b = t->b;
    const uint32_t lt = ltpsize(t);

    if (lt == 4u) {
        return K(b, 16u >> es);
    }
    if (lt > 4u || es > lt) {
        return NOT;
    }
    if (*t->tail == NOT) {
        const uint16_t all = K(b, 16u >> lt);
        const uint16_t lr = G(b, R_LR);
        const uint16_t less =
            OP(b, EMU_IR_SUB, K(b, 0u), CC(b, EMU_IR_C_LTU, lr, all));

        *t->tail = OP(b, EMU_IR_XOR, all,
                      OP(b, EMU_IR_AND, OP(b, EMU_IR_XOR, lr, all), less));
    }
    return SHL(b, *t->tail, lt - es);
}

#if EMU_IR_VECTOR

#define VT(n) (ARMV81M_VTMP + (n)) /* 0 to 3; 0 and 1 a group of two */


/* vd = vs2 op vs1, or op the scalar x where it is a temp. */
static bool vop(T *t, uint32_t op, uint32_t es, uint32_t vd, uint32_t vs2,
                uint32_t vs1, uint16_t x, uint32_t rm)
{
    const uint8_t aux = EMU_IR_VOP_AUX(op, es, x != NOT);
    const uint16_t vl = lanes(t, es);

    if (vl == NOT || !emu_ir_can_lower(EMU_IR_VOP, aux)) {
        return false;
    }
    (void)emu_ir_emit(t->b, EMU_IR_VOP, aux, x, vl,
                      EMU_IR_VOP_IMM(vd, vs2, x != NOT ? 0u : vs1, 0u) |
                          EMU_IR_VOP_IMM_RM(rm),
                      0u);
    return true;
}

/* A register of no instruction's = a word over again, wherever a loop is. */
static void vfill(T *t, uint32_t vd, uint32_t lg, uint16_t x)
{
    (void)emu_ir_emit(t->b, EMU_IR_VOP, EMU_IR_VOP_AUX(EMU_IR_V_MV, 2u, true), x,
                      K(t->b, 4u << lg), EMU_IR_VOP_IMM(vd, 0u, 0u, lg), 0u);
}

/* The low lane of a register no instruction can name. */
static void xtov(T *t, uint32_t vd, uint32_t es, uint16_t x)
{
    (void)emu_ir_emit(t->b, EMU_IR_XTOV, EMU_IR_VCMP_AUX(0u, es, false, false), x,
                      K(t->b, 1u), EMU_IR_VOP_IMM(vd, 0u, 0u, 0u), 0u);
}

static uint16_t vtox(T *t, uint32_t vs, uint32_t es)
{
    return emu_ir_emit(t->b, EMU_IR_VTOX, EMU_IR_VCMP_AUX(0u, es, false, false),
                       NOT, NOT, EMU_IR_VOP_IMM(0u, vs, 0u, 0u), 0u);
}

/* vd[0] = vd[0] op every lane a loop leaves of the group at vs. */
static bool vred(T *t, uint32_t op, uint32_t es, uint32_t vd, uint32_t vs,
                 uint32_t lg, uint16_t vl)
{
    const uint8_t aux = EMU_IR_VRED_AUX(op, es, false);

    if (vl == NOT || !emu_ir_can_lower(EMU_IR_VRED, aux)) {
        return false;
    }
    (void)emu_ir_emit(t->b, EMU_IR_VRED, aux, NOT, vl,
                      EMU_IR_VOPM_IMM(vd, vs, vd, lg, 0u), 0u);
    return true;
}

/*
 * VLDR and VSTR of whole vectors, as they are in memory. Two things the
 * IR's access does not do are asked here, and make its count 0, which is
 * always the helper's: lanes that are not aligned, which fault, and a load
 * of a loop's last few, which zeroes the rest of the register. The M55
 * refuses the pc for a base, and sp for one that is written.
 */
static bool lower_vmem(T *t, uint32_t w, uint32_t es)
{
    B *const b = t->b;
    const uint32_t rn = (w >> 16) & 15u;
    const uint32_t imm = (w & 0x7Fu) << es;
    const bool wb = bit(w, 21) != 0u;
    const uint16_t vl = lanes(t, es);
    const bool load = bit(w, 20) != 0u;
    uint16_t base;
    uint16_t moved;
    uint16_t addr;
    uint16_t n = vl;
    uint16_t no = NOT; /* not 0: the helper's */

    if (!b->has_fast || vl == NOT ||
        !emu_ir_can_lower(EMU_IR_VMEM, 0u)) {
        return false;
    }
    base = G(b, rn);
    moved = ADDK(b, base, bit(w, 23) ? imm : 0u - imm);
    addr = bit(w, 24) ? moved : base;
    if (es != 0u) {
        no = ANDK(b, addr, (1u << es) - 1u);
    }
    if (load && ltpsize(t) != 4u) {
        const uint16_t cut = XORK(b, vl, 16u >> es);

        no = no == NOT ? cut : OP(b, EMU_IR_OR, no, cut);
        n = K(b, 16u >> es);
    }
    if (no != NOT) { /* n where it is 0, and 0 where it is not */
        n = OP(b, EMU_IR_AND, n,
               OP(b, EMU_IR_SUB, CC(b, EMU_IR_C_NE, no, K(b, 0u)), K(b, 1u)));
    }
    emu_ir_vmem(b, A7_HELPER_VMEM, addr, n, K(b, t->insn),
                EMU_IR_VMEM_IMM((w >> 13) & 7u, 0u, es, !load));
    if (wb) {
        if (rn == R_LR) {
            tail_forget(t);
        }
        wreg_aligned(t, rn, moved);
    }
    return true;
}

/* Bits, whose lanes are as wide as suits the loop. */
static bool lower_vlogic(T *t, uint32_t w, uint32_t op, uint32_t es)
{
    B *const b = t->b;
    const uint32_t lt = ltpsize(t);
    const uint32_t wide = lt < 2u ? lt : 2u;
    const uint32_t qd = (w >> 13) & 7u;
    const uint32_t qn = (w >> 17) & 7u;
    const uint32_t qm = (w >> 1) & 7u;

    (void)es;
    switch (op) {
    case MVE_VAND:
        return vop(t, EMU_IR_V_AND, wide, qd, qn, qm, NOT, 0u);
    case MVE_VORR:
        return qn == qm ? vop(t, EMU_IR_V_MV, wide, qd, 0u, qm, NOT, 0u)
                        : vop(t, EMU_IR_V_OR, wide, qd, qn, qm, NOT, 0u);
    case MVE_VEOR:
        return vop(t, EMU_IR_V_XOR, wide, qd, qn, qm, NOT, 0u);
    case MVE_VMVN:
        return vop(t, EMU_IR_V_XOR, wide, qd, qm, 0u, K(b, ~0u), 0u);
    case MVE_VBIC:
        return vop(t, EMU_IR_V_XOR, wide, VT(0), qm, 0u, K(b, ~0u), 0u) &&
               vop(t, EMU_IR_V_AND, wide, qd, qn, VT(0), NOT, 0u);
    case MVE_VORN:
        return vop(t, EMU_IR_V_XOR, wide, VT(0), qm, 0u, K(b, ~0u), 0u) &&
               vop(t, EMU_IR_V_OR, wide, qd, qn, VT(0), NOT, 0u);
    default:
        return false;
    }
}

/* VMOV, VMVN, VORR and VBIC of a constant, where a lane holds all of it. */
static bool lower_vimm(T *t, uint32_t w, uint32_t op)
{
    const uint32_t lt = ltpsize(t);
    const uint32_t wide = lt < 2u ? lt : 2u;
    const uint32_t qd = (w >> 13) & 7u;
    const uint64_t v =
        armv81m_expand_imm(bit(w, 5), (w >> 8) & 15u,
                           (bit(w, 28) << 7) | (((w >> 16) & 7u) << 4) | (w & 15u));
    uint32_t k = (uint32_t)v;

    if ((uint32_t)(v >> 32) != k ||
        (wide < 2u && (k >> 16) != (k & 0xFFFFu)) ||
        (wide < 1u && ((k >> 8) & 0xFFu) != (k & 0xFFu))) {
        return false;
    }
    switch (op) {
    case MVE_VMVNI:
        k = ~k;
        /* fall through */
    case MVE_VMOVI:
        return vop(t, EMU_IR_V_MV, wide, qd, 0u, 0u, K(t->b, k), 0u);
    case MVE_VORRI:
        return vop(t, EMU_IR_V_OR, wide, qd, qd, 0u, K(t->b, k), 0u);
    default: /* VBICI */
        return vop(t, EMU_IR_V_AND, wide, qd, qd, 0u, K(t->b, ~k), 0u);
    }
}

/* Every lane into one register. */
static bool lower_vacross(T *t, uint32_t w, uint32_t op, uint32_t es)
{
    B *const b = t->b;
    const bool u = bit(w, 28) != 0u;
    const uint32_t qn = (w >> 17) & 7u;
    const uint32_t qm = (w >> 1) & 7u;
    const uint32_t lo = ((w >> 13) & 7u) * 2u;
    const uint16_t vl = lanes(t, es);
    uint16_t x;

    if (vl == NOT) {
        return false;
    }
    switch (op) {
    case MVE_VMAXV:
    case MVE_VMINV: {
        const uint32_t rda = (w >> 12) & 15u;
        const uint32_t r = op == MVE_VMAXV ? (u ? EMU_IR_R_MAXU : EMU_IR_R_MAX)
                                           : (u ? EMU_IR_R_MINU : EMU_IR_R_MIN);

        xtov(t, VT(0), es, G(b, rda));
        if (!vred(t, r, es, VT(0), qm, 0u, vl)) {
            return false;
        }
        x = vtox(t, VT(0), es);
        put_gpr(t, rda, u && es < 2u ? ANDK(b, x, (1u << (8u << es)) - 1u) : x);
        return true;
    }
    case MVE_VADDV:
        vfill(t, VT(0), 0u, K(b, 0u));
        if (es == 2u) {
            if (!vred(t, EMU_IR_R_SUM, 2u, VT(0), qm, 0u, vl)) {
                return false;
            }
            x = vtox(t, VT(0), 2u);
        } else { /* at twice the width, which holds every sum of a vector */
            if (!vred(t, u ? EMU_IR_R_WSUMU : EMU_IR_R_WSUM, es, VT(0), qm, 0u,
                      vl)) {
                return false;
            }
            x = vtox(t, VT(0), es + 1u);
            if (u && es == 0u) {
                x = ANDK(b, x, 0xFFFFu);
            }
        }
        break;
    case MVE_VMLADAV: {
        const uint32_t s = bit(w, 0); /* VMLSDAV */

        if (s != 0u || bit(w, 12) != 0u) {
            return false;
        }
        if (es == 2u) {
            const uint8_t aux = EMU_IR_VOP_AUX(EMU_IR_V_MUL, 2u, false);

            vfill(t, VT(2), 0u, K(b, 0u));
            if (!emu_ir_can_lower(EMU_IR_VOP, aux)) {
                return false;
            }
            (void)emu_ir_emit(b, EMU_IR_VOP, aux, NOT, vl,
                              EMU_IR_VOP_IMM(VT(0), qm, qn, 0u), 0u);
            if (!vred(t, EMU_IR_R_SUM, 2u, VT(2), VT(0), 0u, vl)) {
                return false;
            }
        } else {
            /* Products at twice the width, in two registers, which one of
             * each cannot overflow; and those summed, at up to a word. */
            const uint8_t aux =
                EMU_IR_VOP_AUX(u ? EMU_IR_V_WMACCU : EMU_IR_V_WMACC, es, false);

            if (!emu_ir_can_lower(EMU_IR_VOP, aux)) {
                return false;
            }
            vfill(t, VT(0), 1u, K(b, 0u));
            vfill(t, VT(2), 0u, K(b, 0u));
            (void)emu_ir_emit(b, EMU_IR_VOP, aux, NOT, vl,
                              EMU_IR_VOP_IMM(VT(0), qm, qn, 0u), 0u);
            if (!vred(t, es == 1u ? EMU_IR_R_SUM
                         : u      ? EMU_IR_R_WSUMU
                                  : EMU_IR_R_WSUM,
                      es + 1u, VT(2), VT(0), 1u, vl)) {
                return false;
            }
        }
        x = vtox(t, VT(2), 2u);
        break;
    }
    default:
        return false;
    }
    put_gpr(t, lo, bit(w, 5) ? OP(b, EMU_IR_ADD, G(b, lo), x) : x);
    return true;
}

/* VCMP of integers: a bit a lane, and from it P0's, one a byte, in `*out`. */
static bool compare(T *t, uint32_t w, uint32_t es, bool scalar, uint16_t *out)
{
    static const uint8_t k_cmp[8] = {
        EMU_IR_VC_EQ,  EMU_IR_VC_NE, EMU_IR_VC_LTU, EMU_IR_VC_GTU,
        EMU_IR_VC_LT,  EMU_IR_VC_LT, EMU_IR_VC_GT,  EMU_IR_VC_LE,
    };
    B *const b = t->b;
    const uint32_t k = armv81m_vcmp_cond(w);
    const bool inverted = k == 2u || k == 4u; /* cs and ge, which VC lacks */
    const uint8_t aux = EMU_IR_VCMP_AUX(k_cmp[k], es, scalar, false);
    const uint32_t rm = w & 15u;
    const uint16_t vl = lanes(t, es);
    uint16_t p;

    if (vl == NOT || (inverted && ltpsize(t) != 4u) ||
        !emu_ir_can_lower(EMU_IR_VCMP, aux)) {
        return false;
    }
    xtov(t, VT(0), 2u, K(b, 0u));
    (void)emu_ir_emit(b, EMU_IR_VCMP, aux,
                      !scalar     ? NOT
                      : rm == 15u ? K(b, 0u)
                                  : G(b, rm),
                      vl,
                      EMU_IR_VOPM_IMM(VT(0), (w >> 17) & 7u,
                                      scalar ? 0u : (w >> 1) & 7u, 0u, 0u),
                      0u);
    p = vtox(t, VT(0), 2u);
    if (inverted) {
        p = XORK(b, p, (1u << (16u >> es)) - 1u);
    }
    if (es == 1u) {
        p = ANDK(b, OP(b, EMU_IR_OR, p, SHL(b, p, 4u)), 0x0F0Fu);
        p = ANDK(b, OP(b, EMU_IR_OR, p, SHL(b, p, 2u)), 0x3333u);
        p = ANDK(b, OP(b, EMU_IR_OR, p, SHL(b, p, 1u)), 0x5555u);
        p = OP(b, EMU_IR_OR, p, SHL(b, p, 1u));
    } else if (es == 2u) {
        p = ANDK(b, OP(b, EMU_IR_OR, p, SHL(b, p, 6u)), 0x0303u);
        p = ANDK(b, OP(b, EMU_IR_OR, p, SHL(b, p, 3u)), 0x1111u);
        p = OP(b, EMU_IR_SUB, SHL(b, p, 4u), p);
    }
    *out = p;
    return true;
}

static bool lower_vpsel(T *t, uint32_t w)
{
    const uint8_t aux = EMU_IR_VOP_AUX(EMU_IR_V_MERGE, 0u, false);
    const uint16_t vl = lanes(t, 0u);

    if (vl == NOT || !emu_ir_can_lower(EMU_IR_VOPM, aux)) {
        return false;
    }
    xtov(t, VT(0), 1u, G(t->b, R_VPR));
    (void)emu_ir_emit(t->b, EMU_IR_VOPM, aux, NOT, vl,
                      EMU_IR_VOPM_IMM((w >> 13) & 7u, (w >> 1) & 7u,
                                      (w >> 17) & 7u, 0u, VT(0)),
                      0u);
    return true;
}

static bool lower_vector(T *t, uint32_t w, mve_insn_t i)
{
    B *const b = t->b;
    const uint32_t op = i.row->op;
    const uint32_t es = i.lane;
    const bool u = bit(w, 28) != 0u;
    const bool scalar = (i.row->flags & F_SC) != 0u;
    const uint32_t qd = (w >> 13) & 7u;
    const uint32_t qn = (w >> 17) & 7u;
    const uint32_t qm = (w >> 1) & 7u;
    const uint32_t bits = 8u << es;
    /* The second operand: a register's low lane, or a vector. */
    const uint16_t x = scalar ? G(b, w & 15u) : NOT;

    switch (op) {
    case MVE_VLDRC:
    case MVE_VSTRC:
        return lower_vmem(t, w, es);

    case MVE_VADD:
        return vop(t, EMU_IR_V_ADD, es, qd, qn, qm, x, 0u);
    case MVE_VSUB:
        return vop(t, EMU_IR_V_SUB, es, qd, qn, qm, x, 0u);
    case MVE_VMUL:
        return vop(t, EMU_IR_V_MUL, es, qd, qn, qm, x, 0u);
    case MVE_VMLA:
        return vop(t, EMU_IR_V_MACC, es, qd, qn, 0u, x, 0u);
    case MVE_VMLAS:
        return vop(t, EMU_IR_V_MUL, es, qd, qd, qn, NOT, 0u) &&
               vop(t, EMU_IR_V_ADD, es, qd, qd, 0u, x, 0u);
    case MVE_VMAX:
        return vop(t, u ? EMU_IR_V_MAXU : EMU_IR_V_MAX, es, qd, qn, qm, NOT, 0u);
    case MVE_VMIN:
        return vop(t, u ? EMU_IR_V_MINU : EMU_IR_V_MIN, es, qd, qn, qm, NOT, 0u);
    case MVE_VABD:
        return vop(t, u ? EMU_IR_V_MAXU : EMU_IR_V_MAX, es, VT(0), qn, qm, NOT,
                   0u) &&
               vop(t, u ? EMU_IR_V_MINU : EMU_IR_V_MIN, es, VT(1), qn, qm, NOT,
                   0u) &&
               vop(t, EMU_IR_V_SUB, es, qd, VT(0), VT(1), NOT, 0u);
    case MVE_VHADD:
        return vop(t, u ? EMU_IR_V_AADDU : EMU_IR_V_AADD, es, qd, qn, qm, x,
                   EMU_IR_RM_RDN);
    case MVE_VRHADD:
        return vop(t, u ? EMU_IR_V_AADDU : EMU_IR_V_AADD, es, qd, qn, qm, x,
                   EMU_IR_RM_RNU);
    case MVE_VNEG:
        return vop(t, EMU_IR_V_RSUB, es, qd, qm, 0u, K(b, 0u), 0u);
    case MVE_VABS: /* the least number is its own, as MAX has it */
        return vop(t, EMU_IR_V_RSUB, es, VT(0), qm, 0u, K(b, 0u), 0u) &&
               vop(t, EMU_IR_V_MAX, es, qd, qm, VT(0), NOT, 0u);
    case MVE_VSHLI:
        return vop(t, EMU_IR_V_SLL, es, qd, qm, 0u,
                   K(b, ((w >> 16) & 63u) - bits), 0u);
    case MVE_VSHR: {
        const uint32_t n = 2u * bits - ((w >> 16) & 63u); /* 1 to bits */

        if (u && n == bits) {
            return vop(t, EMU_IR_V_MV, es, qd, 0u, 0u, K(b, 0u), 0u);
        }
        return vop(t, u ? EMU_IR_V_SRL : EMU_IR_V_SRA, es, qd, qm, 0u,
                   K(b, n == bits ? n - 1u : n), 0u);
    }

    case MVE_VDUP:
        return vop(t, EMU_IR_V_MV, bit(w, 22) ? 0u : bit(w, 5) ? 1u : 2u, qn, 0u,
                   0u, G(b, (w >> 12) & 15u), 0u);
    case MVE_VMOVI:
    case MVE_VMVNI:
    case MVE_VORRI:
    case MVE_VBICI:
        return lower_vimm(t, w, op);

    case MVE_VCMP: { /* no VPT: armv81m_ir_open's */
        uint16_t p;

        if (vpt_masks(t->insn) != 0u || !compare(t, w, es, scalar, &p)) {
            return false;
        }
        emu_ir_put(b, R_VPR, p);
        return true;
    }
    case MVE_VPSEL:
        return lower_vpsel(t, w);

    case MVE_VADDV:
    case MVE_VMLADAV:
    case MVE_VMAXV:
    case MVE_VMINV:
        return lower_vacross(t, w, op, es);

    case MVE_VAND:
    case MVE_VBIC:
    case MVE_VORR:
    case MVE_VORN:
    case MVE_VEOR:
    case MVE_VMVN:
        return lower_vlogic(t, w, op, es);
    default:
        return false;
    }
}
#else
static bool compare(T *t, uint32_t w, uint32_t es, bool x, uint16_t *p)
{
    (void)t;
    (void)w;
    (void)es;
    (void)x;
    (void)p;
    return false;
}

static bool lower_vector(T *t, uint32_t w, mve_insn_t i)
{
    (void)t;
    (void)w;
    (void)i;
    return false;
}
#endif /* EMU_IR_VECTOR */

#define MVE_NATIVE
#include "armv81m_mve.inc"
#undef MVE_NATIVE

/* The bytes of a vector that a loop's last turn leaves: NOT, all of them. */
static uint16_t tail_bytes(T *t)
{
    const uint32_t lt = ltpsize(t);

    if (lt >= 4u) {
        return NOT;
    }
    if (*t->bytes == NOT) {
        const uint16_t n = lanes(t, lt);

        *t->bytes = ADDK(t->b, OP(t->b, EMU_IR_SHL, K(t->b, 1u), SHL(t->b, n, lt)),
                         0xFFFFFFFFu);
    }
    return *t->bytes;
}

/* ...and of those, what the VPT block that this is in lets it have. */
static uint16_t may_write(T *t, uint16_t a)
{
    if (t->vpt == 0u) {
        return a;
    }
    if (t->p0 == NOT) {
        t->p0 = ANDK(t->b, G(t->b, R_VPR), VPR_P0);
    }
    return a == NOT ? t->p0 : OP(t->b, EMU_IR_AND, a, t->p0);
}

/*
 * On a host with the same unit the instruction as it is, for which the block has
 * to say no more than what it may write. P0 is `*p` after a comparison.
 */
static bool as_it_is(T *t, uint32_t w, mve_insn_t i, uint16_t *p)
{
    const uint32_t k = k_native[i.row->op];
    const bool x = (i.row->flags & F_SC) != 0u;
    B *const b = t->b;
    const bool sel = (k & EMU_IR_NATIVE_V_P0) != 0u;
    const bool into = (i.row->flags & F_RA) != 0u;
    const bool cmp = (k & EMU_IR_NATIVE_V_DUP) == EMU_IR_NATIVE_V_CMP ||
                     (k & EMU_IR_NATIVE_V_DUP) == (EMU_IR_NATIVE_V_CMP | EMU_IR_NATIVE_V_X);
    const bool even = i.row->op == MVE_VADDV || i.row->op == MVE_VMLADAV;
    const uint32_t rda = (w >> 12) & (even ? 14u : 15u);
    uint8_t aux = (uint8_t)(k & ~(2u | (x ? EMU_IR_NATIVE_V_M : 0u)));
    uint16_t a;
    uint16_t v;

    if (k == 0u || !emu_ir_can_lower(EMU_IR_NATIVE_V, aux) ||
        (sel && (ltpsize(t) < 4u || t->vpt != 0u))) {
        return false; /* VPSEL with two masks, the last of them */
    }
    a = sel ? G(b, R_VPR) : may_write(t, tail_bytes(t));
    *p = t->p0;
    aux |= x ? EMU_IR_NATIVE_V_X : 0u;
    aux |= ltpsize(t) != 4u ? EMU_IR_NATIVE_LTP : 0u;
    if (cmp) {
        w &= ~0x0040E000u; /* of a VPT the comparison: the masks are the block's */
    }
    if (into) { /* r0, and nothing read where it is not added to */
        w &= even ? ~0xE000u : ~0xF000u;
        v = even && bit(w, 5) == 0u ? NOT : G(b, rda);
    } else if (i.row->op == MVE_VDUP) {
        v = G(b, rda);
    } else {
        v = !x ? NOT : (w & 15u) == 15u ? K(b, 0u) /* a comparison's */ : G(b, w & 15u);
    }
    v = emu_ir_emit(b, EMU_IR_NATIVE_V, aux, a, v, w, 0u);
    if (into) {
        if (rda == R_LR) {
            tail_forget(t);
        }
        put_gpr(t, rda, v);
    } else if (cmp) {
        *p = v;
    }
    return true;
}

/*
 * An access of successive addresses, as it is: VLDR and VSTR, which may widen or
 * narrow, and the interleaved ones, which nothing predicates. One that is not
 * aligned, or not in RAM, is a step.
 */
static bool access(T *t, uint32_t w, mve_insn_t i)
{
    const uint32_t op = i.row->op;
    const bool row = op >= MVE_VLD2 && op <= MVE_VST4;
    const bool widens = op == MVE_VLDRX || op == MVE_VSTRX;
    const uint32_t rn = (w >> 16) & (widens ? 7u : 15u);
    const uint32_t regs = !row ? 1u : bit(w, 0) != 0u ? 4u : 2u;
    const uint32_t imm = (w & 0x7Fu) << (widens ? bit(w, 19) : i.lane);
    B *const b = t->b;
    uint8_t aux = t->vpt != 0u ? A7_HELPER_VMEM_VPT : A7_HELPER_VMEM;
    uint16_t a = NOT;
    uint16_t base;
    uint16_t moved;

    if ((!row && !widens && op != MVE_VLDRC && op != MVE_VSTRC) ||
        ((w >> 13) & 7u) + regs > 8u || !emu_ir_can_lower(EMU_IR_NATIVE_VMEM, aux)) {
        return false;
    }
    aux |= ltpsize(t) != 4u ? EMU_IR_NATIVE_VMEM_LTP : 0u;
    if (!row) {
        a = may_write(t, tail_bytes(t));
    }
    base = G(b, rn);
    moved = row ? ADDK(b, base, 16u * regs) : ADDK(b, base, bit(w, 23) != 0u ? imm : 0u - imm);
    emu_ir_native_vmem(b, aux, !row && bit(w, 24) != 0u ? moved : base, a, K(b, t->insn), w);
    if (bit(w, 21) != 0u) {
        if (rn == R_LR) {
            tail_forget(t);
        }
        wreg_aligned(t, rn, moved);
    }
    return true;
}

/* VMOV between one lane, or two words, and general registers. */
static bool lower_lane(T *t, uint32_t w, uint32_t op)
{
    B *const b = t->b;
    const uint32_t rt = (w >> 12) & 15u;
    const uint32_t word = ((w >> 17) & 7u) * 4u + ((bit(w, 16) << 1) | bit(w, 21));
    const uint32_t size = bit(w, 22) ? 8u : bit(w, 5) ? 16u : 32u;
    const uint32_t at = size == 8u ? ((w >> 5) & 3u) * 8u : size == 16u ? bit(w, 6) * 16u : 0u;
    const uint32_t m = size == 32u ? ~0u : (1u << size) - 1u;
    uint16_t v;

    switch (op) {
    case MVE_VMOVQG:
        v = armv7m_ir_fget(t, word);
        if (size != 32u) {
            v = bit(w, 23) ? ANDK(b, SHR(b, v, at), m)
                           : SAR(b, SHL(b, v, 32u - size - at), 32u - size);
        }
        put_gpr(t, rt, v);
        return true;
    case MVE_VMOVGQ:
        v = G(b, rt);
        if (size != 32u) {
            v = OP(b, EMU_IR_OR, ANDK(b, armv7m_ir_fget(t, word), ~(m << at)),
                   SHL(b, ANDK(b, v, m), at));
        }
        armv7m_ir_fput(t, word, v);
        return true;
    case MVE_VMOVRR:
    case MVE_VMOVQQ: {
        const uint32_t q = ((w >> 13) & 7u) * 4u + bit(w, 4);
        const uint32_t r0 = w & 15u;
        const uint32_t r1 = (w >> 16) & 15u;

        if (op == MVE_VMOVRR) {
            put_gpr(t, r0, armv7m_ir_fget(t, q));
            put_gpr(t, r1, armv7m_ir_fget(t, q + 2u));
        } else {
            armv7m_ir_fput(t, q, G(b, r0));
            armv7m_ir_fput(t, q + 2u, G(b, r1));
        }
        return true;
    }
    default:
        return false;
    }
}

/* ------------------------------------------------------------------ */
/* VPT blocks                                                          */
/* ------------------------------------------------------------------ */

/*
 * A VPT block is made with the block that opens it, as an IT block is, so that
 * which of its members is left of the masks is known here and only P0 is asked
 * when it runs. VPR is written behind each, for an interrupt or a fault to find it
 * as the interpreter has it; one behind another is no store.
 *
 * Entered in the middle -- back from an exception -- each is a call, and
 * the block ends with it (ARMV81M_CTX_VPT).
 */

static void put_vpr(T *t, uint16_t p, uint32_t masks)
{
    emu_ir_put(t->b, R_VPR,
               masks == 0u ? p : OPI(t->b, EMU_IR_ORI, p, masks * 0x00110000u));
}

/* Behind a member: P0 the other way around for an E, and the masks one on. */
static void vpt_next(T *t, uint16_t p)
{
    const uint32_t st = t->vpt;

    if (st != 8u && (st & 8u) != 0u) {
        p = XORK(t->b, p, VPR_P0);
    }
    t->vpt = (uint8_t)((st << 1) & 15u);
    t->p0 = p;
    put_vpr(t, p, t->vpt);
}

/* VCTP and VPNOT: P0, of which a loop's tail leaves what it leaves. */
static bool lower_p0(T *t, uint32_t w, mve_insn_t i)
{
    const uint32_t all = 16u >> i.lane;
    B *const b = t->b;
    uint16_t a;
    uint16_t p;

    if (i.row->op == MVE_VPNOT) {
        p = XORK(b, ANDK(b, G(b, R_VPR), VPR_P0), VPR_P0);
    } else if (i.row->op == MVE_VCTP) { /* as many as there are, at most all */
        const uint16_t n = G(b, (w >> 16) & 15u);
        const uint16_t less = OP(b, EMU_IR_SUB, K(b, 0u), CC(b, EMU_IR_C_LTU, n, K(b, all)));

        p = XORK(b, OP(b, EMU_IR_AND, XORK(b, n, all), less), all);
        p = ADDK(b, OP(b, EMU_IR_SHL, K(b, 1u), SHL(b, p, i.lane)), 0xFFFFFFFFu);
    } else {
        return false;
    }
    a = tail_bytes(t);
    put_vpr(t, a == NOT ? p : OP(b, EMU_IR_AND, p, a), 0u);
    return true;
}

/* One in a VPT block. Whatever this cannot do is the interpreter's. */
static void lower_member(T *t, uint32_t w, mve_insn_t i)
{
    B *const b = t->b;
    const uint32_t after = (t->vpt << 1) & 15u;

    uint16_t p = NOT;

    if (as_it_is(t, w, i, &p)) {
        vpt_next(t, p);
        return;
    }
    if (access(t, w, i)) {
        vpt_next(t, t->p0);
        return;
    }
    tail_forget(t);
    if (i.row->op >= MVE_VLD2) {
        /* A step, which asks whether what the block is for has changed: that is
         * as it will be behind this one. */
        emu_ir_put(b, R_CTX,
                   K(b, t->ctx | (after != 0u ? ARMV81M_CTX_VPT : 0u)));
        (void)emu_ir_emit(b, EMU_IR_HELPER_TRAP, 0u, K(b, t->insn), K(b, t->pc),
                          A7_HELPER_STEP_CTX, 0u);
        if (after != 0u) {
            emu_ir_put(b, R_CTX, K(b, t->ctx));
        }
    } else {
        (void)emu_ir_emit(b, EMU_IR_HELPER_TRAP, 0u, K(b, w),
                          K(b, armv81m_mve_index(i.row) | (i.lane << 8) | A7_MVE_MEMBER),
                          A7_HELPER_MVE, 0u);
    }
    t->called = true;
    t->vpt = (uint8_t)after;
    t->p0 = NOT;
}

bool armv81m_ir_member(uint32_t insn)
{
    const mve_insn_t i = armv81m_mve_decode((insn << 16) | (insn >> 16));

    return i.row != NULL && !i.refused && i.row->op != MVE_VPST &&
           i.row->op != MVE_VCTP && i.row->op != MVE_VMOVGQ &&
           i.row->op != MVE_VMOVQG && i.row->op != MVE_VMOVRR &&
           i.row->op != MVE_VMOVQQ && (i.row->op < MVE_VLD2 || i.row->op > MVE_VST4) &&
           ((i.row->op != MVE_VCMP && i.row->op != MVE_VCMPF) ||
            vpt_masks(insn) == 0u);
}

uint32_t armv81m_ir_opens(const T *t)
{
    const mve_insn_t i = armv81m_mve_decode((t->insn << 16) | (t->insn >> 16));

    if (i.row == NULL || i.refused || !fp_live(t) || (t->ctx & ARMV81M_CTX_VPT) != 0u ||
        (i.row->op != MVE_VPST && i.row->op != MVE_VCMP && i.row->op != MVE_VCMPF)) {
        return 0u;
    }
    return vpt_masks(t->insn);
}

void armv81m_ir_open(T *t)
{
    B *const b = t->b;
    const uint32_t w = (t->insn << 16) | (t->insn >> 16);
    const mve_insn_t i = armv81m_mve_decode(w);
    uint16_t p = NOT;

    if (i.row->op == MVE_VPST) {
        p = ANDK(b, G(b, R_VPR), VPR_P0);
    } else {
        const uint32_t mark = b->count;
        const uint32_t mark_temp = b->next_temp;

        if (emu_ir_native_v_here() || i.row->op != MVE_VCMP ||
            !compare(t, w, i.lane, (i.row->flags & F_SC) != 0u, &p)) {
            b->count = mark;
            b->next_temp = mark_temp;
            tail_forget(t);
            p = NOT;
            (void)as_it_is(t, w, i, &p);
        }
    }
    t->vpt = (uint8_t)vpt_masks(t->insn);
    t->p0 = p;
    if (p != NOT) {
        put_vpr(t, p, t->vpt);
        return;
    }
    (void)emu_ir_emit(b, EMU_IR_HELPER_TRAP, 0u, K(b, w),
                      K(b, armv81m_mve_index(i.row) | (i.lane << 8) | A7_MVE_MEMBER),
                      A7_HELPER_MVE, 0u);
    t->called = true;
}

static bool lower_mve(T *t, uint32_t w)
{
    const mve_insn_t i = armv81m_mve_decode(w);

    if (i.row == NULL) {
        return armv7m_ir_fp(t); /* the scalar unit's */
    }
    if (i.refused || !fp_live(t)) {
        return false;
    }
    if (t->vpt != 0u) {
        lower_member(t, w, i);
        return true;
    }
    if (lower_lane(t, w, i.row->op)) {
        return true;
    }
    if ((t->ctx & ARMV81M_CTX_VPT) == 0u) {
        const uint32_t mark = t->b->count;
        const uint32_t mark_temp = t->b->next_temp;
        uint16_t p = NOT;

        if (!emu_ir_native_v_here()) {
            if (lower_vector(t, w, i)) {
                return true;
            }
            t->b->count = mark;
            t->b->next_temp = mark_temp;
            tail_forget(t); /* taken back with them */
        }
        /* A VPT here is one whose block is not for lower_vpt: it has masks. */
        if (((i.row->op != MVE_VCMP && i.row->op != MVE_VCMPF) ||
             vpt_masks(t->insn) == 0u) &&
            as_it_is(t, w, i, &p)) {
            if (p != NOT) {
                put_vpr(t, p, 0u);
            }
            return true;
        }
        if (lower_p0(t, w, i) || access(t, w, i) || (emu_ir_native_v_here() && lower_vector(t, w, i))) {
            return true;
        }
        t->b->count = mark;
        t->b->next_temp = mark_temp;
        tail_forget(t); /* and a helper may write lr */
    }
    if (i.row->op >= MVE_VLD2) { /* the table's last are its accesses */
        return false; /* one may be refused: a step */
    }
    (void)emu_ir_emit(t->b, EMU_IR_HELPER_TRAP, 0u, K(t->b, w),
                      K(t->b, armv81m_mve_index(i.row) | (i.lane << 8)),
                      A7_HELPER_MVE, 0u);
    t->called = true;
    return true;
}

static const char *const k_mve_names[] = {
#define MVE_OP(o) #o,
#include "armv81m_mve.inc"
#undef MVE_OP
    "v8.1",
};

_Static_assert(A7_STAT_V81(MVE_NOPS) <
                   sizeof(((armv7m_ir_stats_t *)0)->helper_by_op) / 4u,
               "a count for every operation");

uint32_t armv81m_ir_stat(uint32_t insn)
{
    const mve_insn_t i = armv81m_mve_decode((insn << 16) | (insn >> 16));
    armv7m_insn_t d;

    if (i.row != NULL) {
        return A7_STAT_V81(i.row->op);
    }
    armv8m_decode((uint16_t)insn, (uint16_t)(insn >> 16), &d);
    return d.op != ARMV7M_OP_UNDEF ? d.op : A7_STAT_V81(MVE_NOPS);
}

const char *armv81m_ir_stat_name(uint32_t i)
{
    i -= A7_STAT_V81(0u);
    return i <= MVE_NOPS ? k_mve_names[i] : NULL;
}

/* ------------------------------------------------------------------ */

bool armv81m_ir_lower(T *t)
{
    const uint32_t w0 = t->insn & 0xFFFFu;
    const uint32_t w1 = t->insn >> 16;

    if ((w0 & 0xEC00u) == 0xEC00u) {
        return lower_mve(t, (w0 << 16) | w1);
    }
    if ((w0 & 0xF800u) == 0xF000u) {
        if (bit(w1, 11) && (w1 & 0xF000u) == 0xE000u && (w0 & 0x07C0u) == 0u &&
            (w0 & 15u) != 15u) {
            return lower_mve(t, (w0 << 16) | w1); /* VCTP */
        }
        tail_forget(t); /* DLSTP in a loop of its own width: lr's, in one context */
        return lower_loop(t, w0, w1);
    }
    tail_forget(t); /* any of these may write lr */
    if ((w0 & 0xFFDFu) == 0xE89Fu) {
        return lower_clrm(t, w1);
    }
    if (bit(w1, 15) && (w1 & 15u) != 13u) {
        return lower_csel(t, w0, w1);
    }
    /* Which of ORRS's words with a Rm of 13 or 15 are shifts. */
    if ((w1 & 15u) == 13u ? !bit(w1, 4) : !bit(w1, 15)) {
        return lower_long_shift(t, w0, w1);
    }
    return false;
}

#endif /* EMU_HAVE_JIT */
