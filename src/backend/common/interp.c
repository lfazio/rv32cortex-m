/* SPDX-License-Identifier: Apache-2.0 */
/*
 * src/backend/common/interp.c - Executing IR directly, on any host.
 *
 * The other half of a backend. `jit.c` compiles a block to machine code;
 * this runs the same block without emitting anything, and the two are
 * required to agree.
 *
 * Two jobs, and the second is the one that pays here:
 *
 *   - fallback. A host with no JIT, or a block the lowering declines,
 *     still has to run. Declining costs more than translating badly --
 *     this project measured that ending a block for one untranslatable
 *     instruction fragments hot code -- and an IR interpreter means a
 *     backend never has to decline a whole block, only a compilation.
 *
 *   - a reference. It shares no code with the lowering: this evaluates
 *     the IR in C, that emits x86-64 bytes, and the only thing they have
 *     in common is emu_ir.h. So running a block both ways and comparing
 *     guest state is a differential check between two genuinely
 *     different implementations, which is the same discipline this
 *     project already uses for SoftFloat against VFP. It is how the
 *     lzcnt-decodes-as-bsr bug would have been caught without a
 *     hand-written expectation.
 *
 * Shared rather than one copy per host directory.
 *
 * It started under src/backend/x86_64/ with a note saying nothing in it
 * was x86-specific yet, and that the day a second host copied it would
 * be the moment to ask whether it should be shared. Thumb-2 is that
 * second host, and the answer was yes: this evaluates the IR in C, and
 * C is the same on both. A host that ever does want to specialise it can
 * take its own copy then, with a reason.
 *
 * src/backend/common/ is where that lands: a backend concern rather than
 * an emu one, but not owned by any single host.
 */

#include "emu/emu_crypto.h"
#include "emu/emu_ir.h"

#include <string.h>

/* Where guest register `n` lives inside the frontend's state. */
static uint32_t *reg_ptr(emu_cpu_t *cpu, const emu_ir_target_t *t, uint32_t n)
{
    return (uint32_t *)(void *)((uint8_t *)cpu + t->reg_offset(n));
}

static uint32_t *word_at(emu_cpu_t *cpu, uint32_t off)
{
    return (uint32_t *)(void *)((uint8_t *)cpu + off);
}

/*
 * Derive the guest's flags from a result, exactly as the lowering does
 * from the host's flag register.
 *
 * Only the bits in `live` are touched, and the rest of the flag word is
 * preserved: a guest's condition flags share a register with state that
 * has nothing to do with arithmetic -- G4MH's PSW carries the
 * interrupt-disable and privilege bits -- and clobbering those turns an
 * arithmetic bug into a control-flow one.
 */
static void apply_flags(emu_cpu_t *cpu, const emu_ir_target_t *t,
                        const emu_ir_insn_t *in, const uint32_t *tmp)
{
    const uint8_t live = in->live;
    if (live == 0u) {
        return;
    }

    const uint32_t res = (in->a != EMU_IR_NO_TEMP) ? tmp[in->a] : 0u;
    const uint32_t rhs = (in->b != EMU_IR_NO_TEMP) ? tmp[in->b] : 0u;

    bool z = false, s = false, v = false, c = false;

    switch ((emu_ir_flagsrc_t)in->aux) {
    case EMU_IR_FS_ADD: {
        const uint32_t sum = res + rhs;
        z = (sum == 0u);
        s = (sum & 0x80000000u) != 0u;
        c = (sum < res);
        v = ((~(res ^ rhs) & (res ^ sum) & 0x80000000u) != 0u);
        break;
    }
    case EMU_IR_FS_SUB: {
        const uint32_t d = res - rhs;
        z = (d == 0u);
        s = (d & 0x80000000u) != 0u;
        c = t->flags_arm_carry ? (res >= rhs) : (res < rhs); /* ARM's, or a borrow */
        v = (((res ^ rhs) & (res ^ d) & 0x80000000u) != 0u);
        break;
    }
    case EMU_IR_FS_SHIFT:
        /* Z and S from the result, V cleared, C from bit 0 of `b`. */
        z = (res == 0u);
        s = (res & 0x80000000u) != 0u;
        c = (rhs & 1u) != 0u;
        break;

    case EMU_IR_FS_LOGIC:
    case EMU_IR_FS_ZS:
    default:
        z = (res == 0u);
        s = (res & 0x80000000u) != 0u;
        break;
    }

    const bool val[4] = {z, s, v, c};
    uint32_t *const fw = word_at(cpu, t->flags_offset);
    uint32_t w = *fw;

    for (unsigned f = 0; f < 4u; f++) {
        if ((live & (1u << f)) == 0u || t->flag_bit[f] == 0u) {
            continue;
        }
        w &= ~t->flag_bit[f];
        if (val[f]) {
            w |= t->flag_bit[f];
        }
    }
    *fw = w;
}

/* Compare two values, for the operand-comparing conditions. */
static bool eval_value_cond(uint32_t a, uint32_t b, uint8_t cond)
{
    switch ((emu_ir_cond_t)cond) {
    case EMU_IR_C_EQ:
        return a == b;
    case EMU_IR_C_NE:
        return a != b;
    case EMU_IR_C_LT:
        return (int32_t)a < (int32_t)b;
    case EMU_IR_C_GE:
        return (int32_t)a >= (int32_t)b;
    case EMU_IR_C_LTU:
        return a < b;
    case EMU_IR_C_GEU:
        return a >= b;
    case EMU_IR_C_LE:
        return (int32_t)a <= (int32_t)b;
    case EMU_IR_C_GT:
        return (int32_t)a > (int32_t)b;
    case EMU_IR_C_LEU:
        return a <= b;
    case EMU_IR_C_GTU:
        return a > b;
    case EMU_IR_C_MI:
        return (int32_t)(a - b) < 0;
    case EMU_IR_C_PL:
        return (int32_t)(a - b) >= 0;
    case EMU_IR_C_VS:
        return (((a ^ b) & (a ^ (a - b))) >> 31) != 0u;
    case EMU_IR_C_VC:
        return (((a ^ b) & (a ^ (a - b))) >> 31) == 0u;
    case EMU_IR_C_ALWAYS:
    default:
        return true;
    }
}

static bool eval_cond(emu_cpu_t *cpu, const emu_ir_target_t *t, uint8_t cond)
{
    const uint32_t w = *word_at(cpu, t->flags_offset);
    const bool z = (t->flag_bit[0] != 0u) && ((w & t->flag_bit[0]) != 0u);
    const bool s = (t->flag_bit[1] != 0u) && ((w & t->flag_bit[1]) != 0u);
    const bool v = (t->flag_bit[2] != 0u) && ((w & t->flag_bit[2]) != 0u);
    /* A borrow, as the conditions below read it: ARM's C inverted. */
    const bool c = (t->flag_bit[3] != 0u) &&
                   (((w & t->flag_bit[3]) != 0u) != t->flags_arm_carry);

    switch ((emu_ir_cond_t)cond) {
    case EMU_IR_C_EQ:
        return z;
    case EMU_IR_C_NE:
        return !z;
    case EMU_IR_C_LT:
        return s != v;
    case EMU_IR_C_GE:
        return s == v;
    case EMU_IR_C_LTU:
        return c;
    case EMU_IR_C_GEU:
        return !c;
    case EMU_IR_C_LE:
        return z || (s != v);
    case EMU_IR_C_GT:
        return !z && (s == v);
    case EMU_IR_C_LEU:
        return c || z;
    case EMU_IR_C_GTU:
        return !c && !z;
    case EMU_IR_C_MI:
        return s;
    case EMU_IR_C_PL:
        return !s;
    case EMU_IR_C_VS:
        return v;
    case EMU_IR_C_VC:
        return !v;
    case EMU_IR_C_ALWAYS:
    default:
        return true;
    }
}

/* ------------------------------------------------------------------ */
/* Floating point                                                      */
/* ------------------------------------------------------------------ */

/*
 * Bits to float and back. Through a union rather than a cast, because a
 * pointer cast between the two is a strict-aliasing violation that gcc
 * acts on at -O2: it is entitled to keep the old value in a register and
 * does.
 */
static EMU_ALWAYS_INLINE float b2f(uint32_t v)
{
    union {
        uint32_t u;
        float f;
    } c;
    c.u = v;
    return c.f;
}

static EMU_ALWAYS_INLINE uint32_t f2b(float v)
{
    union {
        uint32_t u;
        float f;
    } c;
    c.f = v;
    return c.u;
}

/*
 * NaN without <math.h>: the core may not call libm, which is the same
 * rule that made the RISC-V frontend's fsqrt a Newton-Raphson rather
 * than a call to sqrt(). A NaN is the only value not equal to itself.
 */
static EMU_ALWAYS_INLINE bool ir_isnan(float v)
{
    return v != v;
}

/*
 * An arithmetic result that is a NaN is the canonical one, whatever the
 * operands were (emu_ir.h). Both lowerings make it so -- x86-64 tests
 * each result, Thumb-2 runs with FPSCR.DN -- and C on x86 does not: 0/0
 * is the "real indefinite" 0xFFC00000 and a NaN operand's payload comes
 * through. fuzz-ir found the reference disagreeing on its first FDIV.
 */
static EMU_ALWAYS_INLINE uint32_t canon(float v)
{
    return ir_isnan(v) ? 0x7FC00000u : f2b(v);
}

/* Round to an integral float under an EMU_IR_FRM_* mode. */
static float ir_round(float v, uint8_t aux)
{
    const float t = (float)(int64_t)v; /* toward zero */

    switch (EMU_IR_FRM(aux)) {
    case EMU_IR_FRM_RTZ:
        return t;
    case EMU_IR_FRM_RDN:
        return (v < 0.0f && t != v) ? t - 1.0f : t;
    case EMU_IR_FRM_RUP:
        return (v > 0.0f && t != v) ? t + 1.0f : t;
    case EMU_IR_FRM_RMM: {
        const float d = v - t;
        if (d >= 0.5f) {
            return t + 1.0f;
        }
        if (d <= -0.5f) {
            return t - 1.0f;
        }
        return t;
    }
    case EMU_IR_FRM_RNE:
    default: {
        const float d = v - t;
        if (d > 0.5f) {
            return t + 1.0f;
        }
        if (d < -0.5f) {
            return t - 1.0f;
        }
        if (d == 0.5f || d == -0.5f) {
            /* Ties to even: keep t if it already is. */
            const float h = t * 0.5f;
            if (h != (float)(int64_t)h) {
                return (d > 0.0f) ? t + 1.0f : t - 1.0f;
            }
        }
        return t;
    }
    }
}

/* The ten-bit classification, which both guests spell identically. */
static uint32_t ir_fclass(uint32_t bits)
{
    const uint32_t exp = (bits >> 23) & 0xFFu;
    const uint32_t frac = bits & 0x7FFFFFu;
    const bool neg = (bits & 0x80000000u) != 0u;

    if (exp == 0xFFu) {
        if (frac == 0u) {
            return neg ? (1u << 0) : (1u << 7);
        }
        return (frac & 0x400000u) ? (1u << 9) : (1u << 8);
    }
    if (exp == 0u) {
        if (frac == 0u) {
            return neg ? (1u << 3) : (1u << 4);
        }
        return neg ? (1u << 2) : (1u << 5);
    }
    return neg ? (1u << 1) : (1u << 6);
}

/* How one pass over the block ended. */
typedef enum {
    IR_RUN_DECLINED, /* something it does not model; nothing changed */
    IR_RUN_DONE,     /* fell off the end, left, or trapped            */
    IR_RUN_LOOP      /* a constant exit to the block's own start      */
} ir_run_t;

static ir_run_t interp_once(const emu_ir_block_t *b, emu_cpu_t *cpu,
                            const emu_ir_target_t *t, uint32_t *retired);

/*
 * A constant exit to the block's own start is a back edge in both
 * lowerings, taken while fewer than EMU_JIT_LOOP_CAP instructions have
 * retired since the block was entered -- so compiled code that closes on
 * itself runs the body again, and a reference that stopped after one
 * pass would disagree with it on every loop. A computed exit is never
 * one: the address is not known when the code is emitted.
 */
bool emu_ir_interp(const emu_ir_block_t *b, emu_cpu_t *cpu,
                   const emu_ir_target_t *t, uint32_t *retired)
{
    uint32_t n = 0u;
    ir_run_t r;

    if (b->overflow) {
        return false;
    }
    do {
        r = interp_once(b, cpu, t, &n);
        if (r == IR_RUN_DECLINED) {
            return false;
        }
    } while (r == IR_RUN_LOOP && n < EMU_JIT_LOOP_CAP);
    if (retired != NULL) {
        *retired = n;
    }
    return true;
}

/*
 * One pass. Declining is decided before anything is written, so a
 * declined block has changed nothing -- which a loop's second pass could
 * not promise, and why everything that declines is found up front.
 */
static bool interp_models(const emu_ir_block_t *b, const emu_ir_target_t *t)
{
    for (uint32_t i = 0; i < b->count; i++) {
        const emu_ir_insn_t *const in = &b->insn[i];

        if (in->dead) {
            continue;
        }
        switch ((emu_ir_op_t)in->op) {
        case EMU_IR_FSQRT:
        case EMU_IR_FMA:
            return false; /* see their cases below */
        case EMU_IR_FGET:
        case EMU_IR_FPUT:
            if (t->freg_offset == NULL) {
                return false;
            }
            break;
        case EMU_IR_LOAD:
            if (t->load == NULL) {
                return false;
            }
            break;
        case EMU_IR_STORE:
            if (t->store == NULL) {
                return false;
            }
            break;
        case EMU_IR_SPAN:
            if (t->span == NULL) {
                return false;
            }
            break;
        case EMU_IR_BITOP_SET:
        case EMU_IR_BITOP_CLR:
        case EMU_IR_BITOP_INV:
        case EMU_IR_BITOP_TST:
            if (t->load == NULL || t->store == NULL) {
                return false;
            }
            break;
        case EMU_IR_HELPER:
        case EMU_IR_HELPER_TRAP:
            if (t->helpers == NULL || in->imm >= t->helper_count) {
                return false;
            }
            break;
        case EMU_IR_NATIVE:
            if (t->native == NULL) {
                return false;
            }
            break;
        case EMU_IR_NATIVE_V:
            if (t->native_v == NULL) {
                return false;
            }
            break;
        case EMU_IR_NATIVE_VMEM:
            if (t->helpers == NULL ||
                (in->aux & ~EMU_IR_NATIVE_VMEM_LTP) >= t->helper_count) {
                return false;
            }
            break;
#if EMU_IR_VECTOR
        case EMU_IR_VMEM:
        case EMU_IR_VMEMS:
            if (t->helpers == NULL || in->aux >= t->helper_count) {
                return false;
            }
            break;
        case EMU_IR_VOP:
        case EMU_IR_VOPM:
        case EMU_IR_VRED:
        case EMU_IR_VCMP:
        case EMU_IR_VMLOG:
        case EMU_IR_VMSCAN:
        case EMU_IR_VIOTA:
        case EMU_IR_VTOX:
        case EMU_IR_XTOV:
            if (t->vreg_offset == NULL) {
                return false;
            }
            break;
        case EMU_IR_VFN:
            if (t->vreg_offset == NULL || in->aux >= EMU_IR_VN_COUNT) {
                return false;
            }
            break;
        case EMU_IR_VFOP:
        case EMU_IR_VFCMP:
        case EMU_IR_VFRED:
            if (t->vreg_offset == NULL || t->vfop == NULL) {
                return false;
            }
            break;
#else
        case EMU_IR_VMEM:
        case EMU_IR_VMEMS:
        case EMU_IR_VOP:
        case EMU_IR_VOPM:
        case EMU_IR_VRED:
        case EMU_IR_VFOP:
        case EMU_IR_VCMP:
        case EMU_IR_VFCMP:
        case EMU_IR_VMLOG:
        case EMU_IR_VMSCAN:
        case EMU_IR_VIOTA:
        case EMU_IR_VFN:
        case EMU_IR_VTOX:
        case EMU_IR_XTOV:
        case EMU_IR_VFRED:
            return false; /* not built: EMU_IR_VECTOR */
#endif
        case EMU_IR_OP_COUNT:
            return false;
        default:
            if (in->op >= (uint8_t)EMU_IR_OP_COUNT) {
                return false;
            }
            break;
        }
    }
    return true;
}

/*
 * The helper convention, which is the lowerings' and not a guess: both
 * pass the cpu, the two operands and, when it is non-zero, `aux`, and
 * take the result from the return register (x86-64 rdi, esi, edx, ecx
 * -> eax; Thumb-2 r0, r1, r2, r3 -> r0). A helper declared with fewer
 * parameters ignores the rest under both conventions, as it does when
 * compiled code calls it.
 */
/* EMU_IR_VMEM's helper: (cpu, c, address, vl). */
typedef uint32_t (*ir_vmem_fn)(emu_cpu_t *cpu, uint32_t c, uint32_t addr,
                               uint32_t vl);
typedef uint32_t (*ir_helper_fn)(emu_cpu_t *cpu, uint32_t a, uint32_t b,
                                 uint32_t aux);

static ir_run_t interp_once(const emu_ir_block_t *b, emu_cpu_t *cpu,
                            const emu_ir_target_t *t, uint32_t *retired)
{
    static uint32_t tmp[EMU_IR_MAX_TEMPS];
    uint8_t *span = NULL; /* EMU_IR_SPAN's, which is one at a time */

    if (!interp_models(b, t)) {
        return IR_RUN_DECLINED;
    }

    for (uint32_t i = 0; i < b->count; i++) {
        const emu_ir_insn_t *const in = &b->insn[i];
        if (in->dead) {
            continue;
        }

        const uint32_t a = (in->a != EMU_IR_NO_TEMP) ? tmp[in->a] : 0u;
        const uint32_t bv = (in->b != EMU_IR_NO_TEMP) ? tmp[in->b] : 0u;
        uint32_t r = 0u;

        switch ((emu_ir_op_t)in->op) {
        case EMU_IR_NOP:
            continue;
        /* `imm` instructions, 0 meaning 1: pass_merge_retire folds runs. */
        case EMU_IR_RETIRE:
            *retired += (in->imm != 0u) ? in->imm : 1u;
            continue;

#if defined(EMU_IR_LOOP_SHAPE) && EMU_IR_LOOP_SHAPE
        case EMU_IR_KERNEL:
            *retired += emu_ir_kernel_run(cpu, in->imm, *retired);
            continue;
#endif

        case EMU_IR_GET:
            r = (t->reg_is_zero != NULL && t->reg_is_zero(in->imm))
                    ? 0u
                    : *reg_ptr(cpu, t, in->imm);
            break;

        case EMU_IR_PUT:
            if (t->reg_is_zero == NULL || !t->reg_is_zero(in->imm)) {
                *reg_ptr(cpu, t, in->imm) = a;
            }
            continue;

        case EMU_IR_CONST:
            r = in->imm;
            break;
        case EMU_IR_MOV:
            r = a;
            break;

        case EMU_IR_ADD:
            r = a + bv;
            break;
        case EMU_IR_SUB:
            r = a - bv;
            break;
        case EMU_IR_AND:
            r = a & bv;
            break;
        /*
         * The immediate forms, the rotates and the multiplies were
         * missing here, so every block holding one -- an ADDI is most
         * blocks -- was declined, and EMU_JIT_DIFF checked what was left.
         */
        case EMU_IR_ADDI:
            r = a + in->imm;
            break;
        case EMU_IR_ANDI:
            r = a & in->imm;
            break;
        case EMU_IR_ORI:
            r = a | in->imm;
            break;
        case EMU_IR_XORI:
            r = a ^ in->imm;
            break;
        case EMU_IR_ROTL: {
            const uint32_t k = bv & 31u;
            r = (k == 0u) ? a : ((a << k) | (a >> (32u - k)));
            break;
        }
        case EMU_IR_ROTLI: {
            const uint32_t k = in->imm & 31u;
            r = (k == 0u) ? a : ((a << k) | (a >> (32u - k)));
            break;
        }
        case EMU_IR_MUL:
            r = a * bv;
            break;
        case EMU_IR_MULHS:
            r = (uint32_t)((uint64_t)((int64_t)(int32_t)a *
                                      (int64_t)(int32_t)bv) >> 32);
            break;
        case EMU_IR_MULHU:
            r = (uint32_t)(((uint64_t)a * (uint64_t)bv) >> 32);
            break;
        case EMU_IR_SMUL16: {
            const int32_t x = (int16_t)(((in->aux & EMU_IR_SMUL16_AT) != 0u) ? a >> 16 : a);
            const int32_t y = (int16_t)(((in->aux & EMU_IR_SMUL16_BT) != 0u) ? bv >> 16 : bv);

            r = (uint32_t)(x * y);
            break;
        }
        case EMU_IR_QADD:
        case EMU_IR_QSUB: {
            const int64_t s = (in->op == (uint8_t)EMU_IR_QADD)
                                  ? (int64_t)(int32_t)a + (int64_t)(int32_t)bv
                                  : (int64_t)(int32_t)a - (int64_t)(int32_t)bv;

            r = (s > INT32_MAX) ? 0x7FFFFFFFu : (s < INT32_MIN) ? 0x80000000u : (uint32_t)s;
            break;
        }
        case EMU_IR_MAC: {
            const uint32_t c = (in->c != EMU_IR_NO_TEMP) ? tmp[in->c] : 0u;
            r = ((in->aux & EMU_IR_MAC_SUB) != 0u) ? c - a * bv : c + a * bv;
            break;
        }
        /*
         * The divides carry a precondition -- non-zero divisor, and no
         * INT_MIN / -1 -- which the frontend guarantees by substituting
         * the divisor. Both are still handled here rather than assumed,
         * because this is the *reference* the differential checker
         * compares emitted code against, and a reference that invokes
         * undefined behaviour on an input it believes cannot arrive is
         * worth nothing on the day it does.
         */
        case EMU_IR_DIVS:
            r = (bv == 0u || (a == 0x80000000u && bv == 0xFFFFFFFFu))
                    ? a
                    : (uint32_t)((int32_t)a / (int32_t)bv);
            break;
        case EMU_IR_DIVU:
            r = (bv == 0u) ? a : (a / bv);
            break;
        case EMU_IR_REMS:
            r = (bv == 0u || (a == 0x80000000u && bv == 0xFFFFFFFFu))
                    ? 0u
                    : (uint32_t)((int32_t)a % (int32_t)bv);
            break;
        case EMU_IR_REMU:
            r = (bv == 0u) ? 0u : (a % bv);
            break;
        case EMU_IR_OR:
            r = a | bv;
            break;
        case EMU_IR_XOR:
            r = a ^ bv;
            break;

        /* The architectures agree that only the low five bits count. */
        case EMU_IR_SHL:
            r = a << (bv & 31u);
            break;
        case EMU_IR_SHR:
            r = a >> (bv & 31u);
            break;
        case EMU_IR_SAR:
            r = (uint32_t)((int32_t)a >> (bv & 31u));
            break;
        case EMU_IR_SHLI:
            r = a << (in->imm & 31u);
            break;
        case EMU_IR_SHRI:
            r = a >> (in->imm & 31u);
            break;
        case EMU_IR_SARI:
            r = (uint32_t)((int32_t)a >> (in->imm & 31u));
            break;

        case EMU_IR_NEG:
            r = 0u - a; /* not -(int32_t)a, undefined for INT_MIN (fuzz-ir) */
            break;
        case EMU_IR_NOT:
            r = ~a;
            break;

        case EMU_IR_BSWAP32:
            r = __builtin_bswap32(a);
            break;
        case EMU_IR_BSWAP16:
            r = ((a & 0x00FF00FFu) << 8) | ((a & 0xFF00FF00u) >> 8);
            break;
        case EMU_IR_HSWAP:
            r = (a << 16) | (a >> 16);
            break;

        /*
         * Defined for a zero input, which is the whole reason the IR
         * specifies it: the natural host instruction on x86 is not, and
         * a lowering built on bsr silently returns something else.
         */
        case EMU_IR_CLZ:
            r = (a == 0u) ? 32u : (uint32_t)__builtin_clz(a);
            break;
        case EMU_IR_CTZ:
            r = (a == 0u) ? 32u : (uint32_t)__builtin_ctz(a);
            break;
        case EMU_IR_POPCNT:
            r = (uint32_t)__builtin_popcount(a);
            break;
        case EMU_IR_CLMUL: {
            const uint64_t p = emu_clmul64(a, bv);

            r = (in->aux == 0u)   ? (uint32_t)p
                : (in->aux == 1u) ? (uint32_t)(p >> 32)
                                  : (uint32_t)(p >> 31);
            break;
        }
        case EMU_IR_AESSB:
            r = emu_aes_sbox(a, in->aux != 0u);
            break;
        case EMU_IR_SM4SB:
            r = emu_sm4_sbox(a);
            break;

        case EMU_IR_BEXT:
            r = (a >> (bv & 31u)) & 1u;
            break;
        case EMU_IR_BSET:
            r = a | (1u << (bv & 31u));
            break;
        case EMU_IR_BCLR:
            r = a & ~(1u << (bv & 31u));
            break;
        case EMU_IR_BINV:
            r = a ^ (1u << (bv & 31u));
            break;

        /* ---- floating point ---------------------------------- */
        /*
         * Computed in `float`, deliberately. The host's own single
         * precision is the reference the compiled code will use, so
         * doing it in double here and rounding once at the end would
         * make the differential harness compare two different
         * computations and call the difference a lowering bug.
         */
        /*
         * EMU_IR_FP_BOX is the NaN box, and the halves are addressed
         * separately rather than as a uint64_t: freg_offset names the
         * low half wherever the frontend put it, and the register file
         * is not guaranteed to be 8-aligned inside emu_cpu_t.
         */
        case EMU_IR_FGET: {
            const uint8_t *const p =
                (const uint8_t *)cpu + t->freg_offset(in->imm);

            r = *(const uint32_t *)p;
            if ((in->aux & EMU_IR_FP_BOX) != 0u &&
                *(const uint32_t *)(p + 4) != 0xFFFFFFFFu) {
                r = 0x7FC00000u;
            }
            break;
        }

        case EMU_IR_FPUT: {
            uint8_t *const p = (uint8_t *)cpu + t->freg_offset(in->imm);

            *(uint32_t *)p = a;
            if ((in->aux & EMU_IR_FP_BOX) != 0u) {
                *(uint32_t *)(p + 4) = 0xFFFFFFFFu;
            }
            continue;
        }

        case EMU_IR_FADD:
            r = canon(b2f(a) + b2f(bv));
            break;
        case EMU_IR_FSUB:
            r = canon(b2f(a) - b2f(bv));
            break;
        case EMU_IR_FMUL:
            r = canon(b2f(a) * b2f(bv));
            break;
        case EMU_IR_FDIV:
            r = canon(b2f(a) / b2f(bv));
            break;
        /*
         * Square root is declined here, not approximated.
         *
         * This file is the reference the differential harness compares
         * compiled code against, and it may not call libm -- the same
         * rule that made the RISC-V frontend's fsqrt a Newton-Raphson.
         * An approximation would disagree with a host `sqrtss`, which is
         * correctly rounded, in the last bit for some inputs, and the
         * harness would report a lowering bug that was really an error
         * in the thing doing the checking. A backend may still lower it
         * natively; blocks containing one simply go unchecked, exactly
         * as blocks containing a store already do.
         */
        case EMU_IR_FSQRT:
            return IR_RUN_DECLINED; /* interp_models said so first */

        /*
         * The fused multiply-adds, declined for the same reason and with
         * more force.
         *
         * The whole content of an FMA is that it rounds *once*, and
         * computing it here as `a * b + c` rounds twice -- so this file
         * would disagree with a correct native lowering in the last bit,
         * and the differential harness would report the backend as
         * broken. Getting it right needs fmaf(), which is libm, which
         * this file may not call.
         *
         * The frontend's own rv_hart_fp does it with 2Product/2Sum for
         * exactly this reason; that is where a checked answer comes
         * from. Blocks containing an FMA simply go unchecked, as blocks
         * with a store or a square root already do.
         */
        case EMU_IR_FMA:
            return IR_RUN_DECLINED; /* likewise */

        /*
         * A NaN operand gives the *other* operand, which is what both
         * guests define and what no host instruction of this name does.
         * Two NaNs give the canonical one.
         */
        case EMU_IR_FMIN:
        case EMU_IR_FMAX: {
            const float x = b2f(a), y = b2f(bv);
            const bool xn = ir_isnan(x), yn = ir_isnan(y);

            if (xn && yn) {
                r = 0x7FC00000u;
            } else if (xn) {
                r = bv;
            } else if (yn) {
                r = a;
            } else if (x == y) {
                r = (in->op == (uint8_t)EMU_IR_FMIN) ? (a | bv) : (a & bv);
            } else if (in->op == (uint8_t)EMU_IR_FMIN) {
                r = (x < y) ? a : bv;
            } else {
                r = (x > y) ? a : bv;
            }
            break;
        }

        case EMU_IR_FSGNJ: {
            const uint32_t sign =
                (in->aux == EMU_IR_FSGNJ_N)   ? (~bv & 0x80000000u)
                : (in->aux == EMU_IR_FSGNJ_X) ? ((a ^ bv) & 0x80000000u)
                                              : (bv & 0x80000000u);
            r = (a & 0x7FFFFFFFu) | sign;
            break;
        }

        /* Unordered is false for all three, which is why EQ is not SETCC. */
        case EMU_IR_FCMP: {
            const float x = b2f(a), y = b2f(bv);

            r = (ir_isnan(x) || ir_isnan(y))        ? 0u
                : (in->aux == (uint8_t)EMU_IR_C_EQ) ? (x == y)
                : (in->aux == (uint8_t)EMU_IR_C_LT) ? (x < y)
                                                    : (x <= y);
            break;
        }

        case EMU_IR_FCVT_TO_I: {
            /*
             * Saturation and the NaN result are the guest's rule, not
             * the host's -- C leaves an out-of-range conversion
             * undefined, so the bounds are tested before converting
             * rather than after.
             */
            const float x = b2f(a);
            const bool uns = (in->aux & EMU_IR_F_UNSIGNED) != 0u;

            if (ir_isnan(x)) {
                r = uns ? 0xFFFFFFFFu : 0x7FFFFFFFu;
            } else if (uns) {
                r = (x <= 0.0f)            ? 0u
                    : (x >= 4294967296.0f) ? 0xFFFFFFFFu
                                           : (uint32_t)ir_round(x, in->aux);
            } else {
                r = (x <= -2147483648.0f) ? 0x80000000u
                    : (x >= 2147483648.0f)
                        ? 0x7FFFFFFFu
                        : (uint32_t)(int32_t)ir_round(x, in->aux);
            }
            break;
        }

        case EMU_IR_FCVT_FROM_I:
            r = ((in->aux & EMU_IR_F_UNSIGNED) != 0u) ? f2b((float)a)
                                                      : f2b((float)(int32_t)a);
            break;

        case EMU_IR_FCLASS:
            r = ir_fclass(a);
            break;

        case EMU_IR_SEXT8:
            r = (uint32_t)(int32_t)(int8_t)a;
            break;
        case EMU_IR_SEXT16:
            r = (uint32_t)(int32_t)(int16_t)a;
            break;
        case EMU_IR_ZEXT8:
            r = a & 0xFFu;
            break;
        case EMU_IR_ZEXT16:
            r = a & 0xFFFFu;
            break;

        case EMU_IR_SETF:
            apply_flags(cpu, t, in, tmp);
            continue;

        case EMU_IR_SETCC:
            r = eval_value_cond(a, bv, in->aux) ? 1u : 0u;
            break;

        case EMU_IR_CMP3:
            r = eval_value_cond(a, bv, (in->aux == (uint8_t)EMU_IR_C_LTU) ? EMU_IR_C_LTU
                                                                          : EMU_IR_C_LT)
                    ? 8u
                : (a == bv) ? 2u
                            : 4u;
            break;

        case EMU_IR_GETCOND:
            r = eval_cond(cpu, t, in->aux) ? 1u : 0u;
            break;

        case EMU_IR_SELECT:
            r = eval_cond(cpu, t, in->aux) ? a : bv;
            break;

        case EMU_IR_SETPC:
            *word_at(cpu, t->pc_offset) =
                (in->a != EMU_IR_NO_TEMP) ? a : in->imm;
            continue;

        case EMU_IR_EXIT:
            *word_at(cpu, t->pc_offset) =
                (in->a != EMU_IR_NO_TEMP) ? a : in->imm;
            return (emu_ir_exit_is_const(in) && in->imm == b->start_pc)
                       ? IR_RUN_LOOP
                       : IR_RUN_DONE;

        case EMU_IR_EXIT_IF:
            /*
             * Compares its two operands directly; it does not consult
             * the guest's flags.
             *
             * This is the shape a flagless guest needs -- a RISC-V
             * branch has no flags to read -- and it is what every
             * lowering emits: a compare of a against b, then a
             * conditional exit to `imm`. An earlier version of this
             * evaluated the *flag* condition instead and took the pc
             * from `a`, which for RV32 read four flag bits that are all
             * defined as absent and then jumped to whatever operand
             * happened to be in `a`.
             *
             * Nothing caught it, because nothing ran the two against
             * each other until the differential harness did.
             */
            if (eval_value_cond(a, bv, in->aux)) {
                *word_at(cpu, t->pc_offset) = in->imm;
                return (in->imm == b->start_pc) ? IR_RUN_LOOP : IR_RUN_DONE;
            }
            continue;

        /*
         * A predicate that is zero skips the access whole. The result is
         * unspecified; zero here, so a reference run is repeatable.
         */
        case EMU_IR_LOAD:
            if (in->c != EMU_IR_NO_TEMP && tmp[in->c] == 0u) {
                break;
            }
            if (t->load(cpu, a + in->imm, in->aux, &r) != 0u) {
                return IR_RUN_DONE; /* trapped; pc is in the handler */
            }
            break;

        case EMU_IR_STORE:
            if (in->c != EMU_IR_NO_TEMP && tmp[in->c] == 0u) {
                continue;
            }
            if (t->store(cpu, a + in->imm, in->aux, bv) != 0u) {
                return IR_RUN_DONE;
            }
            continue;

        case EMU_IR_SPAN:
            span = (uint8_t *)t->span(cpu, a, in->imm);
            if (span == NULL) {
                return IR_RUN_DONE;
            }
            r = 0u; /* the temp has no meaning of its own */
            break;
        case EMU_IR_SPAN_LD:
            r = 0u;
            memcpy(&r, span + in->imm, EMU_IR_MEM_SIZE(in->aux));
            if ((in->aux & EMU_IR_MEM_SIGNED) != 0u) {
                r = (uint32_t)emu_sext(r, 8u * EMU_IR_MEM_SIZE(in->aux));
            }
            break;
        case EMU_IR_SPAN_ST:
            memcpy(span + in->imm, &bv, EMU_IR_MEM_SIZE(in->aux));
            continue;

        /*
         * One access as far as the guest is concerned: read the byte,
         * report the bit as it was in Z, write back unless this is the
         * test-only form. Z alone moves.
         */
        case EMU_IR_BITOP_SET:
        case EMU_IR_BITOP_CLR:
        case EMU_IR_BITOP_INV:
        case EMU_IR_BITOP_TST: {
            const uint32_t adr = a + in->imm;
            const uint32_t mask = 1u << (bv & 7u);
            const uint32_t spec = EMU_IR_MEM_AUX(1u, 0u);
            uint32_t token = 0u;

            if (t->load(cpu, adr, spec, &token) != 0u) {
                return IR_RUN_DONE;
            }

            uint32_t *const fw = word_at(cpu, t->flags_offset);
            if ((token & mask) != 0u) {
                *fw &= ~t->flag_bit[0];
            } else {
                *fw |= t->flag_bit[0];
            }

            if (in->op == (uint8_t)EMU_IR_BITOP_TST) {
                continue;
            }
            uint32_t out = token;
            if (in->op == (uint8_t)EMU_IR_BITOP_SET) {
                out |= mask;
            } else if (in->op == (uint8_t)EMU_IR_BITOP_CLR) {
                out &= ~mask;
            } else {
                out ^= mask;
            }
            if (t->store(cpu, adr, spec, out) != 0u) {
                return IR_RUN_DONE;
            }
            continue;
        }

        /*
         * Called as the lowerings call it (ir_helper_fn). A non-zero
         * return from the trapping form means the helper entered a trap,
         * and the block stops there, its result unwritten.
         */
        case EMU_IR_HELPER:
        case EMU_IR_HELPER_TRAP:
            r = ((ir_helper_fn)(uintptr_t)t->helpers[in->imm])(cpu, a, bv,
                                                               in->aux);
            if (in->op == (uint8_t)EMU_IR_HELPER_TRAP && r != 0u) {
                return IR_RUN_DONE;
            }
            break;

        case EMU_IR_NATIVE:
            if (in->c == EMU_IR_NO_TEMP || tmp[in->c] != 0u) {
                t->native(cpu, in->imm);
            }
            continue;

        case EMU_IR_NATIVE_V:
            r = t->native_v(cpu, in->imm, (in->a != EMU_IR_NO_TEMP) ? a : 0xFFFFu, bv);
            break;

        case EMU_IR_NATIVE_VMEM: /* always the helper */
            if (((ir_vmem_fn)(uintptr_t)
                     t->helpers[in->aux & ~EMU_IR_NATIVE_VMEM_LTP])(
                    cpu, (in->c != EMU_IR_NO_TEMP) ? tmp[in->c] : 0u, a,
                    (in->b != EMU_IR_NO_TEMP) ? bv : 0xFFFFu) != 0u) {
                return IR_RUN_DONE;
            }
            continue;

        /*
         * The registers are bytes in the cpu, and each operand is the
         * first register of its group: emu_ir_vop_ref reads them where
         * they are, which is where the lowerings read them too.
         */
#if EMU_IR_VECTOR
        /* Always the helper: the inline copy is the same access. */
        case EMU_IR_VMEM: {
            const uint32_t cv = (in->c != EMU_IR_NO_TEMP) ? tmp[in->c] : 0u;

            if (((ir_vmem_fn)(uintptr_t)t->helpers[in->aux])(cpu, cv, a, bv) !=
                0u) {
                return IR_RUN_DONE;
            }
            continue;
        }

        case EMU_IR_VMEMS: /* the helper too, given imm */
            if (((ir_vmem_fn)(uintptr_t)t->helpers[in->aux])(cpu, in->imm, a,
                                                             bv) != 0u) {
                return IR_RUN_DONE;
            }
            continue;

        case EMU_IR_VFOP: /* the guest's own arithmetic, element by element */
            emu_ir_vfop_call(cpu, t, in->aux, in->imm, a, bv);
            continue;

        case EMU_IR_VRED: {
            uint8_t *const base = (uint8_t *)cpu;

            emu_ir_vred_ref(base + t->vreg_offset(EMU_IR_VOP_VD(in->imm)),
                            base + t->vreg_offset(EMU_IR_VOP_VS2(in->imm)),
                            base + t->vreg_offset(EMU_IR_VOP_VS1(in->imm)),
                            EMU_IR_VRED_MASKED(in->aux)
                                ? base + t->vreg_offset(EMU_IR_VOP_MREG(in->imm))
                                : NULL,
                            in->aux, EMU_IR_VOP_NREGS(in->imm), bv);
            continue;
        }

        case EMU_IR_VCMP: {
            uint8_t *const base = (uint8_t *)cpu;

            emu_ir_vcmp_ref(base + t->vreg_offset(EMU_IR_VOP_VD(in->imm)),
                            base + t->vreg_offset(EMU_IR_VOP_VS2(in->imm)),
                            base + t->vreg_offset(EMU_IR_VOP_VS1(in->imm)),
                            EMU_IR_VCMP_MASKED(in->aux)
                                ? base + t->vreg_offset(EMU_IR_VOP_MREG(in->imm))
                                : NULL,
                            a, in->aux, EMU_IR_VOP_NREGS(in->imm), bv);
            continue;
        }

        case EMU_IR_VFCMP: {
            uint32_t fl = 0u;

            emu_ir_vfcmp_ref(t, (uint8_t *)cpu, in->aux, in->imm, a, bv, &fl);
            if (fl != 0u && t->fp_flags != NULL) {
                t->fp_flags(cpu, fl);
            }
            continue;
        }

        case EMU_IR_VMLOG: {
            uint8_t *const base = (uint8_t *)cpu;

            emu_ir_vmlog_ref(base + t->vreg_offset(EMU_IR_VOP_VD(in->imm)),
                             base + t->vreg_offset(EMU_IR_VOP_VS2(in->imm)),
                             base + t->vreg_offset(EMU_IR_VOP_VS1(in->imm)),
                             EMU_IR_VCMP_OP(in->aux),
                             (EMU_IR_VREG_BYTES * EMU_IR_VOP_NREGS(in->imm)) >>
                                 EMU_IR_VCMP_SEW(in->aux),
                             bv);
            continue;
        }

        case EMU_IR_VMSCAN: {
            const uint8_t *const base = (const uint8_t *)cpu;

            r = emu_ir_vmscan_ref(base + t->vreg_offset(EMU_IR_VOP_VS2(in->imm)),
                                  EMU_IR_VCMP_MASKED(in->aux)
                                      ? base + t->vreg_offset(EMU_IR_VOP_MREG(in->imm))
                                      : NULL,
                                  EMU_IR_VCMP_OP(in->aux),
                                  (EMU_IR_VREG_BYTES * EMU_IR_VOP_NREGS(in->imm)) >>
                                      EMU_IR_VCMP_SEW(in->aux),
                                  bv);
            break;
        }

        case EMU_IR_VIOTA: {
            uint8_t *const base = (uint8_t *)cpu;

            emu_ir_viota_ref(base + t->vreg_offset(EMU_IR_VOP_VD(in->imm)),
                             base + t->vreg_offset(EMU_IR_VOP_VS2(in->imm)),
                             EMU_IR_VCMP_MASKED(in->aux)
                                 ? base + t->vreg_offset(EMU_IR_VOP_MREG(in->imm))
                                 : NULL,
                             EMU_IR_VCMP_SEW(in->aux), EMU_IR_VOP_NREGS(in->imm), bv);
            continue;
        }

        case EMU_IR_VFN:
            emu_ir_vfn[in->aux]((uint8_t *)cpu + t->vreg_offset(0u), in->imm, a, bv);
            continue;

        case EMU_IR_VTOX: {
            const uint32_t sew = EMU_IR_VCMP_SEW(in->aux);
            uint32_t e = 0u;

            memcpy(&e, (const uint8_t *)cpu + t->vreg_offset(EMU_IR_VOP_VS2(in->imm)),
                   (size_t)1u << sew);
            r = (sew == 0u)   ? (uint32_t)(int32_t)(int8_t)e
                : (sew == 1u) ? (uint32_t)(int32_t)(int16_t)e
                              : e;
            break;
        }

        case EMU_IR_XTOV:
            if (bv != 0u) {
                memcpy((uint8_t *)cpu + t->vreg_offset(EMU_IR_VOP_VD(in->imm)), &a,
                       (size_t)1u << EMU_IR_VCMP_SEW(in->aux));
            }
            continue;

        case EMU_IR_VFRED:
            emu_ir_vfred_call(cpu, t, in->aux, in->imm, bv);
            continue;

        case EMU_IR_VOPM: {
            uint8_t *const base = (uint8_t *)cpu;

            if (emu_ir_vopm_ref(base + t->vreg_offset(EMU_IR_VOP_VD(in->imm)),
                                base + t->vreg_offset(EMU_IR_VOP_VS2(in->imm)),
                                base + t->vreg_offset(EMU_IR_VOP_VS1(in->imm)),
                                base + t->vreg_offset(EMU_IR_VOP_MREG(in->imm)), a,
                                in->aux, EMU_IR_VOP_NREGS(in->imm), bv,
                                EMU_IR_VOP_RM(in->imm))) {
                const uint32_t one = 1u;

                memcpy(base + t->vsat_offset, &one, sizeof(one));
            }
            continue;
        }

        case EMU_IR_VOP: {
            uint8_t *const base = (uint8_t *)cpu;

            if (EMU_IR_V_IS_NARROW(EMU_IR_VOP_OP(in->aux))) {
                if (emu_ir_vop_narrow_ref(
                        base + t->vreg_offset(EMU_IR_VOP_VD(in->imm)),
                        base + t->vreg_offset(EMU_IR_VOP_VS2(in->imm)),
                        base + t->vreg_offset(EMU_IR_VOP_VS1(in->imm)), NULL, a,
                        in->aux, EMU_IR_VOP_NREGS(in->imm), bv,
                        EMU_IR_VOP_RM(in->imm))) {
                    const uint32_t one = 1u;

                    memcpy(base + t->vsat_offset, &one, sizeof(one));
                }
                continue;
            }

            emu_ir_vop_ref(base + t->vreg_offset(EMU_IR_VOP_VD(in->imm)),
                           base + t->vreg_offset(EMU_IR_VOP_VS2(in->imm)),
                           base + t->vreg_offset(EMU_IR_VOP_VS1(in->imm)), a,
                           in->aux, EMU_IR_VOP_NREGS(in->imm), bv,
                           EMU_IR_VOP_RM(in->imm));
            continue;
        }

#endif /* EMU_IR_VECTOR */

        default:
            return IR_RUN_DECLINED; /* interp_models said so first */
        }

        if (in->dst != EMU_IR_NO_TEMP && in->dst < EMU_IR_MAX_TEMPS) {
            tmp[in->dst] = r;
        }
    }
    return IR_RUN_DONE;
}
