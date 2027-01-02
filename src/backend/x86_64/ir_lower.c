/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_ir_x86_64.c - Lowering the IR to x86-64.
 *
 * The backend half of frontend -> IR -> optimisation -> backend. It knows
 * the host and nothing about any guest: which registers exist, how to
 * spell an add, what the calling convention wants. Everything guest-
 * specific arrives through emu_ir_target_t, filled in once by the
 * frontend.
 *
 * Every temp has a home in a stack frame, and the four callee-saved
 * registers System V leaves free are handed out on top of that by
 * emu_ir_regalloc. A temp with a register never touches its slot; a temp
 * without one behaves exactly as everything did before there was an
 * allocator, which is what keeps the two homes from ever disagreeing.
 *
 * Four is not many, and the frame is the reason that is survivable: a
 * value that misses out is still correct and merely costs eight bytes an
 * access instead of three. Three mechanisms now sit on top of each other
 * and their domains are deliberately disjoint --
 *
 *   allocation   a value read more than once, or read far from its
 *                definition, lives in a register for its whole range
 *   reload       a value still in T0 from the previous instruction is
 *   elision      not reloaded at all, register or not
 *   dead store   a value whose single reader is the next instruction is
 *                never written anywhere
 *
 * -- and the allocator declines precisely the temps the dead-store rule
 * claims, so the two cannot both fire on one value.
 */

#include <string.h>
#include "emu/emu_crypto.h" /* emu_sm4_affine */
#include "emu/emu_ir.h"
#include "emu/emu_ir_bytes.h"
#include "emu/emu_x86_64.h"

#include <stdlib.h> /* getenv: EMU_HOST_CRYPTO */
#include <sys/mman.h> /* the memory stubs' page, MAP_32BIT */

#if defined(EMU_HOST_JIT_X86_64)

/*
 * Scratch registers. rbx and rbp are taken by the framework (cpu pointer
 * and retired count) and rsp is the frame, so these three are what is
 * left that no helper call needs preserved across it -- which is the
 * point: everything live is in the frame, so a call clobbers nothing.
 */
#define T0 X86_EAX
#define T1 X86_ECX
#define T2 X86_EDX

/* Where temp `n` lives, as a displacement from rsp. */
static uint32_t slot(uint16_t n)
{
    return (uint32_t)n * 4u;
}

/*
 * Two slots past the block's temps, for the memory operations: a call
 * clobbers every scratch register, so an address that has to survive one
 * needs somewhere the call cannot reach.
 */
static EMU_PER_CORE uint16_t g_ntemps;
static EMU_PER_CORE uint32_t g_stats_elided;

/*
 * A store that need not be emitted.
 *
 * The frame round trip is a store *and* a load. The reload elision above
 * takes the load; this takes the store, in the one case where it is
 * provably never read: the value has exactly one reader, that reader is
 * the very next instruction, and that instruction takes its left operand
 * from T0 -- which the elision will hand over directly.
 *
 * Both halves of the condition are needed. `uses == 1` alone is not
 * enough, because the single reader might be further down the block with
 * other instructions clobbering T0 in between; "the next instruction"
 * alone is not enough, because a second reader later would find an
 * empty slot.
 *
 * uses is counted after every pass that deletes code, so a reader that
 * is itself about to be swept does not keep a store alive.
 */
static EMU_PER_CORE uint16_t g_dead_store;

/* Ops whose first operand load is `a`, so the elision reaches it. */
static bool reads_a_in_t0(uint8_t op)
{
    switch ((emu_ir_op_t)op) {
    case EMU_IR_MOV:
    case EMU_IR_ADD:
    case EMU_IR_SUB:
    case EMU_IR_AND:
    case EMU_IR_OR:
    case EMU_IR_XOR:
    case EMU_IR_SHL:
    case EMU_IR_SHR:
    case EMU_IR_SAR:
    case EMU_IR_ROTL:
    case EMU_IR_SHLI:
    case EMU_IR_SHRI:
    case EMU_IR_SARI:
    case EMU_IR_ADDI:
    case EMU_IR_ANDI:
    case EMU_IR_ORI:
    case EMU_IR_XORI:
    case EMU_IR_NOT:
    case EMU_IR_NEG:
    case EMU_IR_BSWAP32:
    case EMU_IR_BSWAP16:
    case EMU_IR_HSWAP:
    case EMU_IR_CLZ:
    case EMU_IR_CTZ:
    case EMU_IR_POPCNT:
    case EMU_IR_SEXT8:
    case EMU_IR_SEXT16:
    case EMU_IR_ZEXT8:
    case EMU_IR_ZEXT16:
    case EMU_IR_PUT:
        return true;
    default:
        return false;
    }
}

/* Emits nothing that reads a temp or writes T0. */
static bool leaves_t0(const emu_ir_insn_t *in)
{
    return in->dead || in->op == (uint8_t)EMU_IR_CONST ||
           in->op == (uint8_t)EMU_IR_RETIRE ||
           (in->op == (uint8_t)EMU_IR_SETPC && in->a == EMU_IR_NO_TEMP);
}

/* Is `cc`, which one instruction reads, what the access `in` is made on? */
static bool is_pred(const emu_ir_insn_t *cc, const emu_ir_insn_t *in)
{
    return cc->op == (uint8_t)EMU_IR_SETCC &&
           cc->aux != (uint8_t)EMU_IR_C_ALWAYS &&
           (in->op == (uint8_t)EMU_IR_LOAD ||
            in->op == (uint8_t)EMU_IR_STORE) &&
           in->c == cc->dst;
}

#define SCRATCH_ADDR ((uint16_t)(g_ntemps))
#define SCRATCH_VAL ((uint16_t)(g_ntemps + 1u))
/* Two more for MXCSR: the caller's, and the one this block runs under. */
#define SCRATCH_MXOLD ((uint16_t)(g_ntemps + 2u))
#define SCRATCH_MXCUR ((uint16_t)(g_ntemps + 3u))
/* And two for one address, where a span is that has no register. */
#define SCRATCH_SPAN ((uint16_t)(g_ntemps + 4u))

/*
 * MXCSR's sticky exception bits, mapped to EMU_IR_FE_*.
 *
 * A table because the two orders share no shift: x86 is
 * IE,DE,ZE,OE,UE,PE from bit 0 and the IR is NX,UF,OF,DZ,NV, so the
 * permutation is 0->4, 2->3, 3->2, 4->1, 5->0. Emitting that inline is
 * about twenty instructions on a path taken once per block; a lookup is
 * five. DE, the denormal flag, has no counterpart and is dropped -- both
 * guests define subnormals as ordinary values.
 *
 * Filled once rather than written out, because sixty-four hand-computed
 * constants is exactly the sort of table that is wrong in one entry.
 */
static EMU_PER_CORE uint8_t g_fe_map[64];
static EMU_PER_CORE bool g_fe_map_ready;
static EMU_PER_CORE bool g_has_fp;
/* the check past the cap (cap_stub): no count events for this target */
static EMU_PER_CORE bool g_cap_ok;

static void fe_map_init(void)
{
    if (g_fe_map_ready) {
        return;
    }
    for (unsigned i = 0; i < 64u; i++) {
        uint8_t v = 0u;

        if ((i & (1u << 0)) != 0u) {
            v |= EMU_IR_FE_INVALID;
        }
        if ((i & (1u << 2)) != 0u) {
            v |= EMU_IR_FE_DIVBYZERO;
        }
        if ((i & (1u << 3)) != 0u) {
            v |= EMU_IR_FE_OVERFLOW;
        }
        if ((i & (1u << 4)) != 0u) {
            v |= EMU_IR_FE_UNDERFLOW;
        }
        if ((i & (1u << 5)) != 0u) {
            v |= EMU_IR_FE_INEXACT;
        }
        g_fe_map[i] = v;
    }
    g_fe_map_ready = true;
}

/*
 * Replace a NaN result with the canonical one, in `reg`, given the same
 * value still in `xmm`.
 *
 * Both guests have exactly one NaN: an operation that produces one
 * produces 0x7FC00000, whatever the operands were. x86 has the other
 * convention -- it propagates an operand's payload, and *quietens* a
 * signalling operand rather than replacing it -- so every arithmetic
 * result has to be checked. SQRTSS is the case that makes it concrete:
 * the square root of a negative gives the real indefinite 0xFFC00000,
 * which differs from what RISC-V wants in the sign bit alone.
 *
 * `ucomiss r, r` is the test, and it is the *unordered* compare on
 * purpose: COMISS raises invalid for a quiet NaN and would manufacture a
 * flag the operation did not raise, where UCOMISS raises it only for a
 * signalling one -- which x86 arithmetic never produces. So this reads
 * the result without disturbing the flags the block is accumulating.
 *
 * A branch rather than the branchless CMPUNORDSS/blend because the taken
 * side is three instructions the common case never executes, against a
 * blend paid by every FP instruction in the block; code size is what
 * sets performance here.
 */
static void canonicalise_nan(int reg, int xmm)
{
    x86_ucomiss(xmm, xmm);
    uint8_t *const ok = x86_jcc32(X86_CC_NP);

    x86_mov_imm32(reg, 0x7FC00000u);
    x86_patch_rel32(ok, emu_jit_here());
}

/*
 * Where the allocator put each temp, and how many registers that took.
 *
 * A temp with a register never touches its frame slot at all: the slot
 * still exists and is simply unused, which is what keeps the two homes
 * from ever disagreeing. Reaching one costs three bytes against the
 * eight a `[rsp + disp32]` access needs, and on this backend code size
 * is what the IR path has been losing on.
 */
static EMU_PER_CORE uint8_t g_reg[EMU_IR_MAX_TEMPS];
static EMU_PER_CORE uint32_t g_nsaved;

/*
 * The physical register holding temp `n`, or -1 for one that lives in
 * the frame. The bound is not paranoia: SCRATCH_ADDR and SCRATCH_VAL are
 * slots past the end of the block's temps, so they index past what the
 * allocator filled in and must always answer "in the frame".
 */
static int phys(uint16_t n)
{
    if (n >= g_ntemps || n >= EMU_IR_MAX_TEMPS) {
        return -1;
    }
    return (g_reg[n] == EMU_IR_NO_REG) ? -1 : x86_alloc_regs[g_reg[n]];
}

/*
 * What a temp that is a constant is, or NULL. A constant has no home: it
 * is an immediate wherever it is read, which is one instruction there and
 * none where it was made.
 */
static EMU_PER_CORE const uint32_t *g_const[EMU_IR_MAX_TEMPS];

static const uint32_t *known(uint16_t n)
{
    return (n < g_ntemps && n < EMU_IR_MAX_TEMPS) ? g_const[n] : NULL;
}

static void ld_slot(int reg, uint16_t n)
{
    x86_ld_rsp(reg, slot(n));
}

/*
 * What T0 still holds from the previous instruction, if anything.
 *
 * With every value in a frame slot, a dependent pair emits a store and
 * then an immediate reload of the same slot -- and a quarter to a third
 * of adjacent instruction pairs in this project's guests are dependent.
 * This declines to emit that reload when the value is already in the
 * register.
 *
 * It is not a register allocator and does not pretend to be one. The
 * store still happens, so every slot stays valid and no liveness
 * analysis is needed; only the load is saved. What it costs is nothing:
 * there is no setup instruction and no extra register held across a
 * call, which is what sank the guest-register cache this project tried
 * on ARM and measured 15.5% slower.
 *
 * The window is one instruction and closes at the first emission of the
 * next, because after that T0's contents are whatever that instruction
 * put there. Anything reached by a branch, and anything after a call,
 * starts with nothing held -- both fall out of clearing at the top of
 * every instruction and only re-establishing it at a final store.
 */
/* set by a store, read by the next load */
static EMU_PER_CORE uint16_t g_t0_holds;
/* what was held when this insn started */
static EMU_PER_CORE uint16_t g_t0_avail;
/* still before this insn's first load? */
static EMU_PER_CORE bool g_t0_first;

static void st_slot(int reg, uint16_t n)
{
    const int p = phys(n);

    if (p >= 0) {
        /*
         * The register is this temp's home, so the write has to happen
         * even when a dead-store test would otherwise skip it -- a later
         * instruction reads the register, not the slot. In practice the
         * two never collide, because the allocator declines exactly the
         * temps the dead-store rule claims; the ordering here is what
         * makes that a coincidence rather than a dependency.
         */
        if (p != reg) {
            x86_mov_rr(p, reg);
        }
        if (reg == T0) {
            g_t0_holds = n;
        }
        return;
    }
    if (reg == T0 && n == g_dead_store) {
        /* Nothing will read the slot; the value stays in T0. */
        g_t0_holds = n;
        g_stats_elided++;
        return;
    }
    x86_st_rsp(reg, slot(n));

    if (reg == T0) {
        g_t0_holds = n;
    } else if (n == g_t0_holds) {
        /* The slot was rewritten from elsewhere; T0 is stale for it. */
        g_t0_holds = EMU_IR_NO_TEMP;
    }
}

/*
 * Where to compute a result: its own register when it has one, else the
 * scratch. The st_slot that follows becomes a no-op in the first case,
 * which is the whole saving -- three bytes an instruction, against the
 * five that reaching the register rather than the slot already saved.
 *
 * Only for lowerings whose emitters take a register. Several here are
 * written in terms of eax specifically -- the setcc and movzx pair, the
 * bit-search sequence, the one-operand multiply -- and stay that way.
 */
static int dst_reg(uint16_t n)
{
    const int p = phys(n);

    return (p >= 0) ? p : T0;
}

/* Load an operand, tolerating EMU_IR_NO_TEMP so callers need not check. */
static void ld_operand(int reg, uint16_t n)
{
    /*
     * The elision is consulted before the allocation, because a value
     * that is both in a register and still in T0 is cheaper taken from
     * T0 -- nothing at all, or a three-byte mov, against a slot load.
     *
     * It fires only on an instruction's *first* operand load, whatever
     * register that goes to. The restriction is what makes delivering
     * into a register other than T0 safe: several lowerings write T0
     * partway through -- emit_mem_call materialises the callee there --
     * so a window still open at the second load would hand over a
     * function pointer. Being first means nothing in this instruction
     * has run yet.
     */
    if (g_t0_first) {
        g_t0_first = false;
        if (n != EMU_IR_NO_TEMP && n == g_t0_avail) {
            g_stats_elided++;
            if (reg != T0) {
                x86_mov_rr(reg, T0);
            }
            return;
        }
    }

    const int p = phys(n);

    if (p >= 0) {
        if (p != reg) {
            x86_mov_rr(reg, p);
        }
        return;
    }
    if (n == EMU_IR_NO_TEMP) {
        x86_mov_imm32(reg, 0u);
        return;
    }
    if (known(n) != NULL) {
        x86_mov_imm32(reg, *known(n));
        return;
    }
    ld_slot(reg, n);
}

/*
 * The register an operand is already in, or T0 with it loaded: for an
 * instruction that only reads it. Only for an instruction's first operand
 * -- a second might load T0 over the first.
 */
static int src_reg(uint16_t n)
{
    const int p = phys(n);

    if (p >= 0 && !(g_t0_first && n == g_t0_avail)) {
        g_t0_first = false;
        return p;
    }
    ld_operand(T0, n);
    return T0;
}

/*
 * dst = a * b. The operand T0 still holds goes first, as only the first
 * can come from there: a value read once by the instruction after it has
 * no register, and second it was stored in its slot and loaded again --
 * the sample a multiply has just loaded.
 */
static void mul_operands(int dst, uint16_t a, uint16_t b)
{
    if (g_t0_first && b != EMU_IR_NO_TEMP && b == g_t0_avail) {
        const uint16_t t = a;

        a = b;
        b = t;
    }
    ld_operand(dst, a);

    const int p = phys(b);

    if (p >= 0) {
        x86_imul_rr(dst, p);
    } else {
        ld_operand(T1, b);
        x86_imul_rr(dst, T1);
    }
}

/*
 * dst <op>= b, from wherever b is: an immediate, its register, its slot.
 * `ext` is the operation's number in the immediate group. CMP sets the
 * flags and leaves dst.
 */
static void alu_operand(uint8_t op, unsigned ext, int dst, uint16_t b)
{
    const int p = phys(b);

    g_t0_first = false;
    if (p >= 0) {
        x86_alu_rr(op, dst, p);
    } else if (b == EMU_IR_NO_TEMP) {
        x86_alu_imm32(ext, dst, 0u);
    } else if (known(b) != NULL) {
        x86_alu_imm32(ext, dst, *known(b));
    } else {
        x86_alu_slot(op, dst, slot(b));
    }
}

/* cmp a, b. */
static void cmp_operands(uint16_t a, uint16_t b)
{
    alu_operand(X86_CMP, X86_X_CMP, src_reg(a), b);
}

/* ------------------------------------------------------------------ */
/* Flags                                                               */
/* ------------------------------------------------------------------ */

/* Where SETO and LAHF leave each of the IR's four flags in eax. */
static const uint8_t k_src_bit[4] = {
    14u, /* Z <- ZF, AH's bit 6 */
    15u, /* S <- SF, AH's bit 7 */
    0u, /* V <- OF, from the SETO */
    8u /* C <- CF, AH's bit 0 */
};

/*
 * The same flags moved to the guest's places in one multiplication. Each
 * bit of the snapshot has to go up by a distance of its own, and adding
 * the snapshot to itself at each of those distances is a multiplication
 * by a constant: the wanted bits land where they are wanted, the others
 * beside them, and an AND keeps the four. It is right only where no two
 * land in one place, since they would carry; that is worked out here, and
 * false sends an odd layout to emit_setf's way.
 *
 * After a logical operation V and C are 0, Z and S go up by one distance
 * where they are neighbours, and it is a shift.
 *
 * What it replaced took each flag out and put it back by itself: 26
 * instructions, of the 66 that a MOVE of a long word was on the 68000.
 */
static bool emit_setf_gathered(const emu_ir_insn_t *in,
                               const emu_ir_target_t *t)
{
    const bool sub = in->aux == (uint8_t)EMU_IR_FS_SUB;
    const bool arith = sub || in->aux == (uint8_t)EMU_IR_FS_ADD;
    uint32_t from = 0u;
    uint32_t to = 0u;
    uint32_t mul = 0u;
    uint32_t defined = 0u;
    uint32_t every = 0u;
    uint32_t lands = 0u;
    uint32_t carry = 0u;

    for (unsigned f = 0; f < 4u; f++) {
        const uint32_t bit = t->flag_bit[f];

        every |= bit;
        if ((in->live & (1u << f)) == 0u || bit == 0u) {
            continue;
        }
        defined |= bit;
        if (f == 3u && in->aux == (uint8_t)EMU_IR_FS_SHIFT) {
            carry = bit; /* `b`'s */
            continue;
        }
        if (f >= 2u && !arith) {
            continue; /* 0, and the word below has it so */
        }
        if (bit < (1u << k_src_bit[f])) {
            return false;
        }
        from |= 1u << k_src_bit[f];
        to |= bit;
        mul |= bit >> k_src_bit[f];
    }
    for (uint32_t s = from; s != 0u; s &= s - 1u) {
        for (uint32_t m = mul; m != 0u; m &= m - 1u) {
            const uint32_t at =
                (uint32_t)__builtin_ctz(s) + (uint32_t)__builtin_ctz(m);

            if (at < 32u && (lands & (1u << at)) != 0u) {
                return false;
            }
            lands |= (at < 32u) ? (1u << at) : 0u;
        }
    }

    if (from == 0u) {
        x86_mov_imm32(T0, 0u);
    } else {
        if (sub) {
            cmp_operands(in->a, in->b);
        } else if (arith) {
            ld_operand(T0, in->a);
            alu_operand(X86_ADD, X86_X_ADD, T0, in->b);
        } else {
            const int r = src_reg(in->a);

            x86_alu_rr(X86_TEST, r, r);
        }
        if ((from & 1u) != 0u) {
            x86_seto_al(); /* first: it leaves the flags LAHF reads */
        }
        x86_lahf();
        x86_alu_imm32(X86_X_AND, T0, from);
        if (sub && t->flags_arm_carry && (from & (1u << k_src_bit[3])) != 0u) {
            /* CF is a borrow; ARM's C is not */
            x86_alu_imm32(X86_X_XOR, T0, 1u << k_src_bit[3]);
        }
        if ((mul & (mul - 1u)) == 0u) {
            x86_shift_imm(T0, X86_SHL, (uint32_t)__builtin_ctz(mul));
        } else {
            x86_imul_imm32(T0, mul);
        }
        if (lands != to) {
            x86_alu_imm32(X86_X_AND, T0, to);
        }
    }
    if (carry != 0u) {
        g_t0_first = false;
        ld_operand(T1, in->b);
        x86_and_imm8(T1, 1);
        x86_shift_imm(T1, X86_SHL, (uint32_t)__builtin_ctz(carry));
        x86_alu_rr(X86_OR, T0, T1);
    }
    /*
     * A flag word that is the flags alone is written whole, as Thumb-2
     * does; any other is read first, for what it has beside them.
     */
    if (!t->flags_alone || defined != every) {
        x86_ld_cpu(T1, t->flags_offset);
        x86_alu_imm32(X86_X_AND, T1, ~defined);
        x86_alu_rr(X86_OR, T0, T1);
    }
    x86_st_cpu(T0, t->flags_offset);
    return true;
}

/*
 * Materialise the guest's flag word from an x86 result.
 *
 * Only the flags in `live` are computed. That is the payoff of the
 * dead-flag pass: on a guest that sets four flags per arithmetic
 * instruction, most SETFs are gone entirely and the survivors often want
 * only Z.
 *
 * Confined to eax/ecx/edx. An earlier hand-written version of this
 * sequence in the G4MH backend clobbered esi and the failure was a wrong
 * value several instructions later, which is why the register set here
 * is stated rather than assumed.
 */
static void emit_setf(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const uint8_t live = in->live;

    if (live == 0u) {
        return;
    }

    if (emit_setf_gathered(in, t)) {
        return;
    }

    /* The result, and for ADD/SUB the operands that decide V and C. */
    ld_operand(T0, in->a);

    /*
     * Recompute the operation for its flags rather than trying to have
     * kept them from the original: the value-producing instruction is a
     * separate IR instruction and anything could sit between them, so the
     * host flags from it are long gone.
     */
    switch ((emu_ir_flagsrc_t)in->aux) {
    case EMU_IR_FS_ADD:
    case EMU_IR_FS_SUB:
        ld_operand(T1, in->b);
        /* cmp/add sets CF and OF as the guest defines them. */
        x86_alu_rr(in->aux == (uint8_t)EMU_IR_FS_ADD ? X86_ADD : X86_SUB, T0,
                   T1);
        break;
    case EMU_IR_FS_LOGIC:
    case EMU_IR_FS_ZS:
    case EMU_IR_FS_SHIFT:
    default:
        /* test sets ZF and SF and clears CF and OF, which is exactly the
         * logical-operation definition -- and for a shift it is right for
         * Z, S and V, with C supplied separately from `b` below. */
        x86_alu_rr(X86_TEST, T0, T0);
        break;
    }

    /*
     * Read the flag word, clear the bits being redefined, OR in the new
     * ones. Read-modify-write because a guest's flag word holds more than
     * these four bits -- G4MH's PSW carries the interrupt-disable and
     * privilege state in the same register, and clobbering those would
     * be a control-flow bug rather than a wrong arithmetic result.
     */
    /*
     * Capture the x86 flags *once*, before anything else runs.
     *
     * This used to emit one `setcc` per guest flag, folding each into an
     * accumulator with `shl` and `or` -- and both of those write ZF, SF,
     * CF and OF. So only the first flag in the loop ever saw the
     * operation's real flags; every later one read the previous `or`'s.
     * A G4MH `cmp 8, r2` with r2 == 0 came out with S and CY clear, which
     * made `blt` fall through and a `for (i = 0; i < 8; i++)` loop
     * execute zero times. The old comment claimed the opposite -- that
     * the sequence "still sees the x86 flags the operation above left" --
     * which is exactly the kind of claim to distrust when the code below
     * it is a loop.
     *
     * `seto` first because it does not disturb the flags `lahf` then
     * reads. Afterwards eax holds OF in bit 0 and SF/ZF/CF in AH, so
     * every guest flag is a shift and a mask away and nothing downstream
     * needs the real flags again.
     */
    x86_seto_al();
    x86_lahf();
    x86_mov_rr(T1, T0); /* keep the snapshot    */

    /*
     * Where each guest flag sits in the snapshot. AH lands in bits 15:8,
     * so ZF (AH bit 6) is bit 14 and SF (AH bit 7) is bit 15.
     *
     * S is the sign of the *result*, which is SF -- not `setl`, which is
     * SF != OF and so disagrees on exactly the overflowing cases. The IR
     * interpreter computes `d & 0x80000000`, and it is the reference.
     */
    uint32_t clear = 0u;
    for (unsigned f = 0; f < 4u; f++) {
        if ((live & (1u << f)) != 0u) {
            clear |= t->flag_bit[f];
        }
    }

    x86_mov_imm32(T2, 0u); /* the accumulator      */
    for (unsigned f = 0; f < 4u; f++) {
        if ((live & (1u << f)) == 0u || t->flag_bit[f] == 0u) {
            continue;
        }
        /*
         * A shift's C does not come from the host flags at all -- the
         * TEST above deliberately cleared CF, and the bit the guest
         * wants was shifted out by an instruction that has long since
         * retired. It arrives as an ordinary value in `b`.
         *
         * Taken here rather than by emitting a second flag-producing
         * instruction before the snapshot, because anything that writes
         * CF also writes ZF and SF, and this sequence has already been
         * wrong once in exactly that way: an earlier version folded each
         * flag with `shl`/`or` and so every flag after the first read
         * the accumulator's flags instead of the operation's.
         */
        if (in->aux == (uint8_t)EMU_IR_FS_SHIFT && f == 3u) {
            ld_operand(T0, in->b);
        } else {
            x86_mov_rr(T0, T1);
            if (k_src_bit[f] != 0u) {
                x86_shift_imm(T0, X86_SHR, k_src_bit[f]);
            }
        }
        x86_and_imm8(T0, 1);
        if (f == 3u && in->aux == (uint8_t)EMU_IR_FS_SUB && t->flags_arm_carry) {
            x86_alu_imm32(X86_X_XOR, T0, 1u); /* CF is a borrow; ARM's C is not */
        }
        x86_shift_imm(T0, X86_SHL, (uint32_t)__builtin_ctz(t->flag_bit[f]));
        x86_alu_rr(X86_OR, T2, T0);
    }

    /*
     * Read-modify-write, because a guest's flag word holds more than
     * these four bits -- G4MH's PSW carries the interrupt-disable and
     * privilege state in the same register, and clobbering those would be
     * a control-flow bug rather than a wrong arithmetic result.
     */
    x86_ld_cpu(T1, t->flags_offset);
    x86_mov_imm32(T0, ~clear);
    x86_alu_rr(X86_AND, T1, T0);
    x86_alu_rr(X86_OR, T1, T2);
    x86_st_cpu(T1, t->flags_offset);
}

/*
 * One guest flag, as 0 or 1, from the flag word already in `src`.
 *
 * A flag the frontend does not have reads as false rather than as
 * whatever sits at bit 0 -- RISC-V declares all four absent, and a
 * condition that consulted them would otherwise be reading the low bit
 * of an unrelated word.
 */
static void flag_bit_to(int dst, int src, const emu_ir_target_t *t, unsigned f)
{
    if (t->flag_bit[f] == 0u) {
        x86_mov_imm32(dst, 0u);
        return;
    }
    x86_mov_rr(dst, src);
    const uint32_t sh = (uint32_t)__builtin_ctz(t->flag_bit[f]);

    if (sh != 0u) {
        x86_shift_imm(dst, X86_SHR, sh);
    }
    x86_and_imm8(dst, 1);
}

/* C as the conditions read it, a borrow: ARM's inverted (flags_arm_carry). */
static void carry_as_borrow(int reg, const emu_ir_target_t *t)
{
    if (t->flags_arm_carry && t->flag_bit[3] != 0u) {
        x86_alu_imm32(X86_X_XOR, reg, 1u);
    }
}

/*
 * EMU_IR_GETCOND: a guest condition, evaluated against the *guest's*
 * flag word.
 *
 * **It used to emit a bare `setcc`, which reads the host's EFLAGS.** By
 * the time this runs those hold whatever the previously emitted
 * instruction happened to leave -- an address computation, a spill --
 * so the answer had nothing to do with the guest at all. SETCC directly
 * below is the one that may use `setcc`, because it does its own `cmp`
 * first; this one has no compare to read.
 *
 * Nothing caught it because **no frontend emitted GETCOND**. RISC-V has
 * no flags and uses SETCC; G4MH had no branches lowered. It surfaced the
 * moment G4MH's Bcond was translated, as a guest that looped for ever
 * where the interpreter halted in 846 instructions -- which is the only
 * way an unexercised path ever does surface.
 *
 * The derivations are eval_cond's in src/backend/common/interp.c, which
 * is the reference: LT is s != v, LEU is c || z, and so on.
 */
static void emit_getcond(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const emu_ir_cond_t c = (emu_ir_cond_t)in->aux;

    if (c == EMU_IR_C_ALWAYS) {
        x86_mov_imm32(T0, 1u);
        return;
    }

    x86_ld_cpu(T1, t->flags_offset);

    switch (c) {
    case EMU_IR_C_EQ:
    case EMU_IR_C_NE:
        flag_bit_to(T0, T1, t, 0); /* Z */
        break;

    case EMU_IR_C_LTU:
    case EMU_IR_C_GEU:
        flag_bit_to(T0, T1, t, 3); /* C */
        carry_as_borrow(T0, t);
        break;

    case EMU_IR_C_LT:
    case EMU_IR_C_GE:
        flag_bit_to(T0, T1, t, 1); /* S */
        flag_bit_to(T2, T1, t, 2); /* V */
        x86_alu_rr(X86_XOR, T0, T2); /* signed less: S != V */
        break;

    case EMU_IR_C_LE:
    case EMU_IR_C_GT:
        flag_bit_to(T0, T1, t, 1);
        flag_bit_to(T2, T1, t, 2);
        x86_alu_rr(X86_XOR, T0, T2);
        flag_bit_to(T2, T1, t, 0);
        x86_alu_rr(X86_OR, T0, T2); /* Z || (S != V) */
        break;

    case EMU_IR_C_LEU:
    case EMU_IR_C_GTU:
        flag_bit_to(T0, T1, t, 3);
        carry_as_borrow(T0, t);
        flag_bit_to(T2, T1, t, 0);
        x86_alu_rr(X86_OR, T0, T2); /* C || Z */
        break;

    case EMU_IR_C_MI:
    case EMU_IR_C_PL:
        flag_bit_to(T0, T1, t, 1); /* S */
        break;

    case EMU_IR_C_VS:
    case EMU_IR_C_VC:
        flag_bit_to(T0, T1, t, 2); /* V */
        break;

    default:
        x86_mov_imm32(T0, 1u);
        return;
    }

    /*
     * The seven negated forms are the positive one with bit 0 flipped,
     * which is exact because everything above is already 0 or 1.
     */
    if (c == EMU_IR_C_NE || c == EMU_IR_C_GEU || c == EMU_IR_C_GE ||
        c == EMU_IR_C_GT || c == EMU_IR_C_GTU || c == EMU_IR_C_PL ||
        c == EMU_IR_C_VC) {
        x86_alu_imm32(X86_X_XOR, T0, 1u);
    }
}

/* ------------------------------------------------------------------ */
/* Lowering                                                            */
/* ------------------------------------------------------------------ */

/*
 * Sites that need patching to the block epilogue.
 *
 * A trapping helper and a taken EXIT_IF both leave the block early, and
 * neither knows where the end is when it is emitted. Collected here and
 * patched once the frame teardown has been placed -- which it must be,
 * because every path out of the block has to undo the same rsp
 * adjustment or the return address is read from the wrong place.
 */
#define IR_MAX_EXITS 64u
static EMU_PER_CORE uint8_t *g_exits[IR_MAX_EXITS];
static EMU_PER_CORE uint32_t g_nexits;

/*
 * Where this block's instruction stream begins, and the guest address it
 * begins at -- the two halves of recognising a loop that closes on the
 * block itself.
 *
 * **This is what a dispatch round trip costs, avoided.** Without it
 * every exit returns to the dispatcher: epilogue, state and generation
 * checks, a hash lookup, a mispredicted indirect call and a prologue,
 * for a block averaging five guest instructions. Measured at about 230
 * cycles against roughly 20 of actual work.
 *
 * Jumping back into the body is safe because a block's temporaries are
 * recomputed from the guest register file each time round -- nothing in
 * a temp outlives an iteration -- and the pc has already been written by
 * the exit that got here.
 */
/*
 * The guest-RAM window this block may access without calling a helper,
 * and whether there is one. Asked once per block; see
 * emu_ir_target_t::fast_mem for when the frontend says no.
 */
static EMU_PER_CORE emu_ir_fastmem_t g_fast;
static EMU_PER_CORE bool g_has_fast;

/* Or the data TLB it may probe instead -- see emu_ir_dtlb_t. */
static EMU_PER_CORE emu_ir_dtlb_t g_dtlb;
static EMU_PER_CORE bool g_has_dtlb;
/* What an access of `size` has to be aligned by (emu_ir_target_t). */
static EMU_PER_CORE uint32_t g_align_max;

static uint32_t align_of(uint32_t size)
{
    return (g_align_max != 0u && g_align_max < size) ? g_align_max : size;
}

/* And the image, for loads that miss the RAM window: emu_ir_rom_window. */
static EMU_PER_CORE emu_ir_fastmem_t g_rom;
static EMU_PER_CORE bool g_has_rom;

static EMU_PER_CORE uint8_t *g_body;
static EMU_PER_CORE uint32_t g_start_pc;
static EMU_PER_CORE bool g_has_start_pc;

/*
 * Set when an exit could not be recorded, and it makes emu_ir_lower
 * refuse the block.
 *
 * An exit is emitted as a jump with no displacement and patched to the
 * epilogue once that exists. One that is not recorded is never patched
 * -- and a jump with a zero displacement is a jump to the next
 * instruction, so the exit quietly does not leave: a taken branch runs
 * on into the code after it, and a faulting load's trap exit carries on
 * with what the fault should have stopped. This used to drop the 65th
 * exit and say nothing. A block with that many is rare and losing it to
 * the interpreter costs little; emitting it wrong costs a guest.
 */
static EMU_PER_CORE bool g_exits_lost;

/*
 * Set when a two-byte branch could not reach its target, and it makes
 * emu_ir_lower refuse the block too. A guarded access's branches are
 * short because its slow path is the next thing emitted; if that ever
 * stops being true, the answer is a declined block, never a branch
 * patched to land somewhere else.
 */
static EMU_PER_CORE bool g_short_lost;

static void patch_short(uint8_t *slot, const uint8_t *target)
{
    if (!x86_patch_rel8(slot, target)) {
        g_short_lost = true;
    }
}

/*
 * A guard's branches go to the slow path: out of the way of the block, or
 * the next thing emitted, and two bytes long then.
 */
static EMU_PER_CORE bool g_guard_far;

static uint8_t *guard_jcc(uint8_t cc)
{
    return g_guard_far ? x86_jcc32(cc) : x86_jcc8(cc);
}

/*
 * The slow paths of a block's accesses, emitted after it. An access is one
 * move of memory in all but a few of its runs, and what it does in those
 * had been in the way of all of them: a jump over the call each time, and
 * before it every write of guest state that only a fault could show
 * (emu_ir_sink).
 */
typedef struct {
    uint8_t *from[4]; /* the guard's branches; the first is the window's */
    uint8_t *back; /* where the access goes on */
    uint16_t insn;
    uint16_t unretired; /* g_unretired there */
    uint8_t nfrom;
    bool inlined; /* there is a guard, and esi has the address */
    bool t0_only; /* a load's value: nothing reads its slot */
} far_t;

static EMU_PER_CORE far_t g_far[IR_MAX_EXITS]; /* each is an exit too */
static EMU_PER_CORE uint32_t g_nfar;
static EMU_PER_CORE emu_ir_sink_t g_sink;

/*
 * Instructions retired and not yet added to the count. Only what leaves
 * the block reads it, so one addition there does for all of them.
 */
static EMU_PER_CORE uint32_t g_unretired;

static void count_out(uint32_t n)
{
    if (n == 1u) {
        x86_count_one();
    } else if (n != 0u) {
        x86_alu_imm32(X86_X_ADD, X86_CNT, n);
    }
}

static void note_exit(uint8_t *slot)
{
    if (g_nexits < IR_MAX_EXITS) {
        g_exits[g_nexits++] = slot;
    } else {
        g_exits_lost = true;
    }
}

/*
 * Exits that have already torn the frame down.
 *
 * A chained exit must undo its own frame before jumping into the next
 * block, which establishes its own -- otherwise the stack grows by a
 * frame per link and never comes back. So when it *cannot* jump (the
 * budget is spent, or the edge is unlinked) it has to rejoin the
 * epilogue past the teardown rather than at the top of it.
 */
static EMU_PER_CORE uint8_t *g_exits_nf[IR_MAX_EXITS];
static EMU_PER_CORE uint32_t g_nexits_nf;

static void note_exit_nf(uint8_t *slot)
{
    if (g_nexits_nf < IR_MAX_EXITS) {
        g_exits_nf[g_nexits_nf++] = slot;
    } else {
        g_exits_lost = true;
    }
}

/* The frame this block reserves, needed at every chained exit. */
static EMU_PER_CORE uint32_t g_frame;

/* Where this block's code begins, so a patch site can be an offset. */
static EMU_PER_CORE uint8_t *g_block_start;

/*
 * Emit a chained exit to a statically known target.
 *
 * Nothing is linked here: the target usually has not been translated
 * yet. The jump is left pointing at this block's own tail and the
 * framework patches it once both blocks exist and the edge has actually
 * been taken.
 */
static uint8_t *cap_stub(void);
static void emit_cap_call_x86(uint8_t *stub);

static bool chain_exit(uint32_t target_pc)
{
    if (!emu_jit_layout.chainable) {
        return false;
    }
    /* A site's offset is fifteen bits (EMU_JIT_LINKED), with room for
     * what precedes the jump. */
    if (emu_jit_layout.nlink >= EMU_JIT_MAX_CHAIN ||
        (uint32_t)(emu_jit_here() - g_block_start) > EMU_JIT_SITE_MAX - 64u) {
        emu_jit_note_no_chain_slot();
        return false;
    }
    if (g_frame != 0u) {
        emu_jit_emit8(0x48);
        emu_jit_emit8(0x81);
        emu_jit_emit8(0xC4);
        emu_jit_emit32(g_frame); /* add rsp, frame */
    }
    /*
     * The bound, for the same reason the self-loop has one: a chain
     * never reaches the dispatcher, so nothing checks for a pending
     * interrupt or tests the caller's budget.
     */
    x86_alu_imm32(7u, X86_CNT, EMU_JIT_LOOP_CAP); /* cmp ebp, cap */
    {
        uint8_t *const stub = g_cap_ok ? cap_stub() : NULL;

        if (stub != NULL) {
            emit_cap_call_x86(stub); /* past the cap, the check: on, or back from the stub */
        } else {
            note_exit_nf(x86_jcc32(X86_CC_AE));
        }
    }

    /*
     * The *slot*, not the instruction. x86_jmp32 returns the address of
     * the four-byte displacement, which is what x86_patch_rel32 takes;
     * recording where the opcode starts instead patches one byte early
     * and rewrites the jump into something else entirely.
     */
    uint8_t *const slot = x86_jmp32();

    emu_jit_layout.link_pc[emu_jit_layout.nlink] = target_pc;
    emu_jit_layout.link_site[emu_jit_layout.nlink] =
        (uint16_t)(slot - g_block_start);
    emu_jit_layout.nlink++;
    /* Aimed at the unlinked epilogue once it exists: see emu_ir_lower. */
    return true;
}

/*
 * Emit a back edge to this block's own body, bounded by the retired
 * count. Returns false if the target is not this block's start, in which
 * case the caller emits an ordinary exit.
 */
#if defined(EMU_JIT_LOOP_CENSUS) && EMU_JIT_LOOP_CENSUS
/* `inc qword [counter]` through rax, which is free between instructions. */
static void census_inc(uint64_t *counter)
{
    x86_mov_imm64(T0, (uint64_t)(uintptr_t)counter);
    emu_jit_emit8(0x48);
    emu_jit_emit8(0xFF);
    emu_jit_emit8(0x00); /* inc qword [rax] */
}

/*
 * The same, between any two instructions of a body: rax may carry a
 * value into the next one (g_dead_store) and the flags may be live, so
 * both are kept -- push, the add by LEA, pop.
 */
static void census_count(uint64_t *counter)
{
    emu_jit_emit8(0x50); /* push rax */
    emu_jit_emit8(0x51); /* push rcx */
    x86_mov_imm64(T0, (uint64_t)(uintptr_t)counter);
    emu_jit_emit8(0x48);
    emu_jit_emit8(0x8B);
    emu_jit_emit8(0x08); /* mov rcx, [rax] */
    emu_jit_emit8(0x48);
    emu_jit_emit8(0x8D);
    emu_jit_emit8(0x49);
    emu_jit_emit8(0x01); /* lea rcx, [rcx + 1] */
    emu_jit_emit8(0x48);
    emu_jit_emit8(0x89);
    emu_jit_emit8(0x08); /* mov [rax], rcx */
    emu_jit_emit8(0x59); /* pop rcx */
    emu_jit_emit8(0x58); /* pop rax */
}
#endif

static bool loop_back(uint32_t target_pc)
{
    if (!g_has_start_pc || g_body == NULL || target_pc != g_start_pc) {
        return false;
    }
    /*
     * The bound is not optional. A chained loop never reaches the
     * dispatcher, so without it nothing checks for a pending interrupt
     * or tests the caller's budget, and a guest spinning on a flag
     * another device sets would hang for ever. The count is already in
     * a register because it is the return value.
     */
    x86_cmp_imm32(X86_CNT, EMU_JIT_LOOP_CAP);
#if defined(EMU_JIT_LOOP_CENSUS) && EMU_JIT_LOOP_CENSUS
    if (emu_ir_census_cur != NULL) {
        uint8_t *const below = x86_jcc32(X86_CC_B);

        census_inc(&emu_ir_census_cur->caps);
        note_exit(x86_jmp32());
        x86_patch_rel32(below, emu_jit_here());
        census_inc(&emu_ir_census_cur->iters);
        x86_patch_rel32(x86_jmp32(), g_body);
        return true;
    }
#endif
    {
        uint8_t *const stub = (g_has_fp || !g_cap_ok) ? NULL : cap_stub();

        /*
         * Past the cap, the check, with the frame given back -- nothing
         * in it lives across the back edge but MXCSR's slots, and a block
         * that owns MXCSR must leave through its tail.
         */
        if (stub != NULL) {
            x86_patch_rel32(x86_jcc32(X86_CC_B), g_body);
            if (g_frame != 0u) {
                emu_jit_emit8(0x48);
                emu_jit_emit8(0x81);
                emu_jit_emit8(0xC4);
                emu_jit_emit32(g_frame); /* add rsp, frame */
            }
            x86_mov_imm32(X86_EAX, (uint32_t)(uintptr_t)stub);
            x86_call_rax();
            if (g_frame != 0u) {
                emu_jit_emit8(0x48);
                emu_jit_emit8(0x81);
                emu_jit_emit8(0xEC);
                emu_jit_emit32(g_frame); /* sub rsp, frame */
            }
            x86_patch_rel32(x86_jmp32(), g_body);
            return true;
        }
    }
    note_exit(x86_jcc32(X86_CC_AE));
    x86_patch_rel32(x86_jmp32(), g_body);
    return true;
}

/* lea rcx, [rsp + disp] -- the out-pointer a load writes through. */
static void lea_rcx_slot(uint16_t n)
{
    emu_jit_emit8(0x48);
    emu_jit_emit8(0x8D);
    emu_jit_emit8(0x8C);
    emu_jit_emit8(0x24);
    emu_jit_emit32(slot(n));
}

/*
 * Guard the inlined access: leave the offset from the window's base in
 * EDX and branch to the slow path on anything unusual.
 *
 * Returns the patch sites to aim at the helper, and how many. One
 * unsigned compare covers both ends of the window -- an address below
 * the base wraps to a huge offset -- and the alignment test is the
 * other half of what the helper would have decided, because a
 * misaligned access either faults or has to be split and neither is a
 * single instruction.
 */
static uint32_t emit_window_guard(const emu_ir_fastmem_t *w, int addr_reg,
                                  uint32_t size, uint8_t **out)
{
    uint32_t n = 0u;

    x86_mov_rr(X86_EDX, addr_reg);
    x86_alu_imm32(5u, X86_EDX, w->base); /* sub edx, base */
    /*
     * size - 1 subtracted from the limit so the *last* byte is in the
     * window too. An access of 4 at base+size-1 must not be inlined.
     */
    x86_alu_imm32(7u, X86_EDX, w->size - size); /* cmp */
    out[n++] = guard_jcc(X86_CC_A);

    if (size > 1u) {
        x86_test8_imm(addr_reg, (uint8_t)(align_of(size) - 1u));
        out[n++] = guard_jcc(X86_CC_NE);
    }
    return n;
}

/* The RAM window's guard; out[0] is always the out-of-range branch. */
static uint32_t emit_fast_guard(int addr_reg, uint32_t size, uint8_t **out)
{
    return emit_window_guard(&g_fast, addr_reg, size, out);
}

/*
 * Everything an inlined access decides before the move, by whichever
 * means this block has: leave the host base in RAX and the register to
 * index it by in *index, and return the branches to aim at the helper --
 * three at most.
 *
 * The window is a range test and a constant base, indexed by the offset
 * in EDX. The data TLB is a probe -- the page number is both the index
 * and the tag, so one shift gives the two -- and its "base" is the
 * entry's addend, indexed by the guest address itself:
 *
 *     test sil, size-1 ; jne slow                       4+2
 *     (store) cmp byte [rbx + guard], 0 ; jne slow      7+2
 *     mov edx, esi ; shr edx, 12 ; movzx eax, dl         2+3+3
 *     shl eax, 4                                         3
 *     cmp edx, [rbx + rax + table + tag] ; jne slow      7+2
 *     mov rax, [rbx + rax + table + addend]              8
 *
 * 34 bytes for a load before the access, where the first version took
 * 55: it formed the entry's address with an add, tested alignment
 * through a copy, branched with rel32, and moved the address into RDX
 * to index by. The reservation guard is a byte compare in place for
 * the window as well.
 */
static uint8_t *emit_dtlb_probe(int addr_reg, uint32_t size, bool store);

static uint32_t emit_inline_guard(int addr_reg, uint32_t size, bool store,
                                  uint8_t **out, int *index)
{
    uint32_t n;
    uint32_t guard;

    if (g_has_fast) {
        n = emit_fast_guard(addr_reg, size, out);
        guard = g_fast.store_guard_offset;
        *index = X86_EDX;
    } else {
        n = 0u;
        if (size > 1u) {
            x86_test8_imm(addr_reg, (uint8_t)(align_of(size) - 1u));
            out[n++] = guard_jcc(X86_CC_NE);
        }
        guard = g_dtlb.store_guard_offset;
        /* A 32-bit write zero-extends, so the address is an index. */
        *index = addr_reg;
    }

    /*
     * A store to the reserved word must break an LR/SC reservation,
     * which an inlined one would not -- so decline while one is
     * outstanding rather than replicating the address compare. It is
     * outstanding only between an LR and its SC.
     */
    if (store && guard != EMU_IR_NO_GUARD) {
        x86_cmp8_cpu_imm(guard, 0u);
        out[n++] = guard_jcc(X86_CC_NE);
    }

    if (g_has_fast) {
        x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)g_fast.host);
        return n;
    }
    out[n++] = emit_dtlb_probe(addr_reg, size, store);
    return n;
}

/* rax = the addend of the page `addr_reg` is in, or the branch returned. */
static uint8_t *emit_dtlb_probe(int addr_reg, uint32_t size, bool store)
{
    /* What an address that may be this misaligned has past its page. */
    const uint32_t past = g_dtlb.within ? size - align_of(size) : 0u;
    uint8_t *miss;

    x86_mov_rr(X86_EDX, addr_reg);
    if (past != 0u) {
        /* The entry of the first byte's page, and the last one's number:
         * a crossing finds neither its own nor another that fits. */
        x86_mov_rr(X86_EAX, addr_reg);
        x86_shift_imm(X86_EAX, X86_SHR, EMU_DTLB_PAGE_SHIFT);
        x86_alu_imm32(X86_X_AND, X86_EAX, g_dtlb.index_mask);
        x86_alu_imm32(X86_X_ADD, X86_EDX, past);
    }
    x86_shift_imm(X86_EDX, X86_SHR, EMU_DTLB_PAGE_SHIFT);
    if (past != 0u) {
        /* already */
    } else if (g_dtlb.index_mask == 0xFFu) {
        x86_movzx8(X86_EAX, X86_EDX); /* the mask, in three bytes */
    } else {
        x86_mov_rr(X86_EAX, X86_EDX);
        if (g_dtlb.index_mask <= 0x7Fu) {
            x86_and_imm8(X86_EAX, (int8_t)g_dtlb.index_mask);
        } else {
            x86_alu_imm32(X86_X_AND, X86_EAX, g_dtlb.index_mask);
        }
    }
    x86_shift_imm(X86_EAX, X86_SHL, 4u); /* sizeof(emu_dtlb_entry_t) */
    x86_cmp_cpu_idx(X86_EDX, X86_EAX,
                    g_dtlb.table_offset +
                        (store ? EMU_DTLB_OFF_WRITE : EMU_DTLB_OFF_READ));
    miss = guard_jcc(X86_CC_NE);
    x86_ld64_cpu_idx(X86_EAX, X86_EAX,
                     g_dtlb.table_offset + EMU_DTLB_OFF_ADDEND);
    return miss;
}

/*
 * EMU_IR_SPAN: the one guard of many accesses, and rax where they are.
 * As emit_inline_guard's, for all the bytes at once -- which in a TLB's
 * page have to end there -- and the slow path the target's `span`, which
 * answers with an address too.
 */
static void lower_span(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const uint32_t bytes = EMU_IR_SPAN_BYTES(in->imm);
    const uint32_t al = EMU_IR_SPAN_ALIGN(in->imm);
    const bool store = EMU_IR_SPAN_STORE(in->imm);
    const uint32_t guard =
        g_has_fast ? g_fast.store_guard_offset : g_dtlb.store_guard_offset;
    const int pd = phys(in->dst);
    uint8_t *slow[4];
    uint32_t n = 0u;
    uint8_t *done = NULL;

    ld_operand(X86_ESI, in->a);
    if (g_has_dtlb || (g_has_fast && g_fast.size >= bytes)) {
        x86_mov_rr(X86_EDX, X86_ESI);
        if (g_has_fast) {
            x86_alu_imm32(X86_X_SUB, X86_EDX, g_fast.base);
            x86_alu_imm32(X86_X_CMP, X86_EDX, g_fast.size - bytes);
        } else {
            x86_alu_imm32(X86_X_AND, X86_EDX, (1u << EMU_DTLB_PAGE_SHIFT) - 1u);
            x86_alu_imm32(X86_X_CMP, X86_EDX, (1u << EMU_DTLB_PAGE_SHIFT) - bytes);
        }
        slow[n++] = x86_jcc8(X86_CC_A);
        if (al > 1u) {
            x86_test8_imm(X86_ESI, (uint8_t)(al - 1u));
            slow[n++] = x86_jcc8(X86_CC_NE);
        }
        if (store && guard != EMU_IR_NO_GUARD) {
            x86_cmp8_cpu_imm(guard, 0u);
            slow[n++] = x86_jcc8(X86_CC_NE);
        }
        if (g_has_fast) {
            x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)g_fast.host);
            x86_add64_rr(X86_EAX, X86_EDX);
        } else {
            slow[n++] = emit_dtlb_probe(X86_ESI, 1u, store); /* it ends here */
            x86_add64_rr(X86_EAX, X86_ESI);
        }
        done = x86_jmp8();
        for (uint32_t k = 0; k < n; k++) {
            patch_short(slow[k], emu_jit_here());
        }
    }
    x86_mov64_rr(X86_EDI, X86_CPU);
    x86_mov_imm32(X86_EDX, in->imm);
    x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)t->span);
    x86_call_rax();
    x86_test64_rr(X86_EAX, X86_EAX);
    note_exit(x86_jcc32(X86_CC_E));
    if (done != NULL) {
        patch_short(done, emu_jit_here());
    }
    if (pd >= 0) {
        x86_mov64_rr(pd, X86_EAX);
    } else {
        x86_st_disp(X86_EAX, X86_ESP, slot(SCRATCH_SPAN), 8u);
    }
}

/* The register that says where span `n` is. */
static int span_base(uint16_t n)
{
    const int p = phys(n);

    if (p >= 0) {
        return p;
    }
    x86_ld_disp(X86_EAX, X86_ESP, slot(SCRATCH_SPAN), 8u, false);
    return X86_EAX;
}

/* What a compare of a and b leaves true for each EMU_IR_C_*. */
static const uint8_t k_setcc[] = {
    [EMU_IR_C_EQ] = X86_CC_E,   [EMU_IR_C_NE] = X86_CC_NE,
    [EMU_IR_C_LT] = X86_CC_L,   [EMU_IR_C_GE] = X86_CC_GE,
    [EMU_IR_C_LTU] = X86_CC_B,  [EMU_IR_C_GEU] = X86_CC_AE,
    [EMU_IR_C_LE] = X86_CC_LE,  [EMU_IR_C_GT] = X86_CC_G,
    [EMU_IR_C_LEU] = X86_CC_BE, [EMU_IR_C_GTU] = X86_CC_A,
    [EMU_IR_C_MI] = X86_CC_S,   [EMU_IR_C_PL] = X86_CC_NS,
    [EMU_IR_C_VS] = X86_CC_O,   [EMU_IR_C_VC] = X86_CC_NO,
};

/* Address of a memory operation: operand `a` plus the displacement. */
static void emit_addr(const emu_ir_insn_t *in, int dst)
{
    if (known(in->a) != NULL) {
        g_t0_first = false;
        x86_mov_imm32(dst, *known(in->a) + in->imm);
        return;
    }
    ld_operand(dst, in->a);
    if (in->imm != 0u) {
        x86_alu_imm32(X86_X_ADD, dst, in->imm);
    }
}

/*
 * A predicated access (emu_ir_mem_if): branch round all of it while the
 * predicate is zero. After the address, so the reload elision still
 * reaches operand `a`; eax is free until the access loads the host base
 * into it.
 */
static uint8_t emit_pred(const emu_ir_insn_t *in);

/* The SETCC that is the next access's predicate and nothing else. */
static EMU_PER_CORE const emu_ir_insn_t *g_pred;

static uint8_t *emit_pred_skip(const emu_ir_insn_t *in)
{
    if (in->c == EMU_IR_NO_TEMP) {
        return NULL;
    }
    return x86_jcc32((uint8_t)(emit_pred(in) ^ 1u));
}

/* Compare the predicate, and say on which condition the access happens. */
static uint8_t emit_pred(const emu_ir_insn_t *in)
{
    const emu_ir_insn_t *const cc = g_pred;

    g_pred = NULL;
    if (cc != NULL) { /* its compare, left for here */
        cmp_operands(cc->a, cc->b);
        return k_setcc[cc->aux];
    }
    ld_operand(T0, in->c);
    x86_alu_rr(X86_TEST, T0, T0);
    return X86_CC_NE;
}

/*
 * Call the target's load or store and leave the block if it trapped.
 * System V: (cpu, addr, spec, out-or-value); esi already holds the
 * address and ecx the fourth argument.
 */
/*
 * A memory access's slow path through a stub every block shares --
 *
 *     mov rdi, rbx ; mov edx, spec ; movabs rax, fn ; jmp rax
 *
 * twenty bytes written once, where each access used to carry them; the
 * block does `mov eax, stub ; call rax`, seven, and the accessor returns
 * straight to the block, so the stack is as it was with the full call.
 * One stub per (accessor, spec), found by a search at translation.
 *
 * **The call is absolute, and the stubs live below 4 GB** (a mapping of
 * this backend's own, MAP_32BIT, per core as the code buffer is), so a
 * stub's address is an imm32. A `call rel32` would have been two bytes
 * shorter and wrong: compaction moves a block within the buffer, and a
 * relative call moved with it lands elsewhere. That version passed every
 * suite and every fuzzer -- none of which compacts at the host's 64 MB --
 * and crashed a Linux boot at 4 MB (the matrix's `host-evict` row asks
 * now). With no such mapping, or no room in it, the call is emitted in
 * full.
 */
#define MEM_STUBS 64u
#define MEM_STUB_BYTES 4096u

static EMU_PER_CORE struct {
    const void *fn;
    uint32_t spec;
    uint8_t *at;
} g_mem_stub[MEM_STUBS];
static EMU_PER_CORE unsigned g_mem_stubs;
static EMU_PER_CORE uint8_t *g_mem_stub_page;
static EMU_PER_CORE bool g_mem_stub_tried;

/* The page the stubs live in, mapped on first use; NULL if it cannot be. */
static uint8_t *stub_page(void)
{
    if (!g_mem_stub_tried) {
        g_mem_stub_tried = true;
#ifdef MAP_32BIT
        void *const p = mmap(NULL, MEM_STUB_BYTES,
                             PROT_READ | PROT_WRITE | PROT_EXEC,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);

        if (p != MAP_FAILED && (uintptr_t)p + MEM_STUB_BYTES <= 0xFFFFFFFFu) {
            g_mem_stub_page = (uint8_t *)p;
        }
#endif
    }
    return g_mem_stub_page;
}

static uint8_t *mem_stub(const void *fn, uint32_t spec)
{
    for (unsigned i = 0u; i < g_mem_stubs; i++) {
        if (g_mem_stub[i].fn == fn && g_mem_stub[i].spec == spec) {
            return g_mem_stub[i].at;
        }
    }
    if (stub_page() == NULL || g_mem_stubs == MEM_STUBS) {
        return NULL;
    }
    uint8_t *const s = g_mem_stub_page + 20u * g_mem_stubs;
    const uint64_t a = (uint64_t)(uintptr_t)fn;

    s[0] = 0x48u; /* mov rdi, rbx */
    s[1] = 0x89u;
    s[2] = 0xDFu;
    s[3] = 0xBAu; /* mov edx, imm32 */
    for (unsigned i = 0u; i < 4u; i++) {
        s[4u + i] = (uint8_t)(spec >> (8u * i));
    }
    s[8] = 0x48u; /* movabs rax, imm64 */
    s[9] = 0xB8u;
    for (unsigned i = 0u; i < 8u; i++) {
        s[10u + i] = (uint8_t)(a >> (8u * i));
    }
    s[18] = 0xFFu; /* jmp rax */
    s[19] = 0xE0u;
    g_mem_stub[g_mem_stubs].fn = fn;
    g_mem_stub[g_mem_stubs].spec = spec;
    g_mem_stub[g_mem_stubs].at = s;
    g_mem_stubs++;
    return s;
}

/*
 * The computed exits' stub (emu_jit_ibtc), in the same page past the
 * memory stubs' 64 x 20 bytes: entered with the target pc in eax, the
 * core in rbx, the count in ebp and the block's frame given back --
 *
 *     movabs rsi, state ; cmp ebp, CAP ; jae miss
 *     mov edx, eax ; imul edx, edx, K ; shr edx, 32 - BITS ; shl edx, 5
 *     movabs rcx, table ; add rcx, rdx ; cmp [rcx], eax ; jne miss
 *     mov edx, [rsi + 8] ; mov rdx, [rbx + rdx]
 *     cmp rdx, [rcx + 8] ; jne miss
 *     mov rdx, [rcx + 24] ; add word [rdx], 1 ; sbb word [rdx], 0
 *     mov edx, [rcx + 4] ; mov [rsi], edx ; inc dword [rsi + 4]
 *     jmp [rcx + 16]
 *   miss: mov dword [rsi + 12], 1 ; the epilogue every block ends with
 *
 * -- written once a core, and entered with the pc in eax. The table and
 * the state are that core's: the page is too. The epilogue is any block's,
 * because every block pushes the same registers (x86_prologue's uniform
 * save set).
 */
#define IBTC_STUB_AT 2048u

_Static_assert(offsetof(emu_jit_ibtc_t, block) == 4u &&
                   offsetof(emu_jit_ibtc_t, context) == 8u &&
                   offsetof(emu_jit_ibtc_t, entry) == 16u &&
                   offsetof(emu_jit_ibtc_t, hits) == 24u &&
                   sizeof(emu_jit_ibtc_t) == (1u << EMU_JIT_IBTC_SHIFT),
               "the stub's offsets into an entry");
_Static_assert(offsetof(emu_jit_ibtc_state_t, hits) == 4u &&
                   offsetof(emu_jit_ibtc_state_t, ctx_off) == 8u &&
                   offsetof(emu_jit_ibtc_state_t, missed) == 12u,
               "the stub's offsets into the state");
_Static_assert(MEM_STUBS * 20u <= IBTC_STUB_AT, "stubs overlap");

static EMU_PER_CORE uint8_t *g_ibtc_stub;
static EMU_PER_CORE bool g_ibtc_stub_tried;

static uint8_t *ibtc_stub(void)
{
    if (g_ibtc_stub_tried) {
        return g_ibtc_stub;
    }
    g_ibtc_stub_tried = true;
    if (stub_page() == NULL) {
        return NULL;
    }

    uint8_t *const s = g_mem_stub_page + IBTC_STUB_AT;
    uint32_t n = 0u;
    uint32_t to_miss[5];
    uint32_t nmiss = 0u;
#define B(x) (s[n++] = (uint8_t)(x))
#define B32(x)                                                                 \
    do {                                                                       \
        const uint32_t v_ = (uint32_t)(x);                                     \
        for (unsigned i_ = 0u; i_ < 4u; i_++) {                                \
            B(v_ >> (8u * i_));                                                \
        }                                                                      \
    } while (0)
#define B64(x)                                                                 \
    do {                                                                       \
        const uint64_t v_ = (uint64_t)(x);                                     \
        for (unsigned i_ = 0u; i_ < 8u; i_++) {                                \
            B(v_ >> (8u * i_));                                                \
        }                                                                      \
    } while (0)
#define TO_MISS()                                                              \
    do {                                                                       \
        to_miss[nmiss++] = n;                                                  \
        B32(0u);                                                               \
    } while (0)

    B(0x48); B(0xBE); B64((uintptr_t)&emu_jit_ibtc_state); /* movabs rsi */
    B(0x81); B(0xFD); B32(EMU_JIT_LOOP_CAP);             /* cmp ebp, CAP */
    B(0x0F); B(0x83);                                    /* jae: the check, out of line */
    const uint32_t to_check = n;
    B32(0u);
    const uint32_t lookup = n;
    B(0x89); B(0xC2);                                    /* mov edx, eax */
    B(0x69); B(0xD2); B32(0x9E3779B1u);                  /* imul edx, K */
    B(0xC1); B(0xEA); B(32u - EMU_JIT_IBTC_BITS);        /* shr edx, n */
    B(0xC1); B(0xE2); B(EMU_JIT_IBTC_SHIFT);             /* shl edx, 5 */
    B(0x48); B(0xB9); B64((uintptr_t)emu_jit_ibtc);      /* movabs rcx */
    B(0x48); B(0x01); B(0xD1);                           /* add rcx, rdx */
    B(0x39); B(0x01);                                    /* cmp [rcx], eax */
    B(0x0F); B(0x85); TO_MISS();                         /* jne miss */
    B(0x8B); B(0x56); B(0x08);                           /* mov edx, [rsi+8] */
    B(0x48); B(0x8B); B(0x14); B(0x13);                  /* mov rdx, [rbx+rdx] */
    B(0x48); B(0x3B); B(0x51); B(0x08);                  /* cmp rdx, [rcx+8] */
    B(0x0F); B(0x85); TO_MISS();                         /* jne miss */
    B(0x48); B(0x8B); B(0x51); B(0x18);                  /* mov rdx, [rcx+24] */
    B(0x66); B(0x83); B(0x02); B(0x01);                  /* add word [rdx], 1 */
    B(0x66); B(0x83); B(0x1A); B(0x00);                  /* sbb word [rdx], 0 */
    B(0x8B); B(0x51); B(0x04);                           /* mov edx, [rcx+4] */
    B(0x89); B(0x16);                                    /* mov [rsi], edx */
    B(0xFF); B(0x46); B(0x04);                           /* inc dword [rsi+4] */
    B(0xFF); B(0x61); B(0x10);                           /* jmp [rcx+16] */

    /* cap_stub's check (emu_jit_cap_state): on, back to the lookup; or miss */
    {
        const uint32_t rel = n - (to_check + 4u);

        for (unsigned k = 0u; k < 4u; k++) {
            s[to_check + k] = (uint8_t)(rel >> (8u * k));
        }
    }
    B(0x48); B(0xB9); B64((uintptr_t)&emu_jit_cap_state); /* movabs rcx */
    B(0x48); B(0x8B); B(0x11);                           /* mov rdx, [rcx] */
    B(0x80); B(0x3A); B(0x00);                           /* cmp byte [rdx], 0 */
    B(0x0F); B(0x85); TO_MISS();                         /* jne miss */
    B(0x8B); B(0x51); B(0x0C);                           /* mov edx, [rcx+12] */
    B(0x01); B(0xEA);                                    /* add edx, ebp */
    B(0x3B); B(0x51); B(0x08);                           /* cmp edx, [rcx+8] */
    B(0x0F); B(0x83); TO_MISS();                         /* jae miss */
    B(0x89); B(0x51); B(0x0C);                           /* mov [rcx+12], edx */
    B(0xFF); B(0x41); B(0x10);                           /* inc dword [rcx+16] */
    B(0x31); B(0xED);                                    /* xor ebp, ebp */
    B(0xE9);                                             /* jmp lookup */
    {
        const uint32_t rel = lookup - (n + 4u);

        B32(rel);
    }

    const uint32_t miss = n;

    for (uint32_t i = 0u; i < nmiss; i++) {
        const uint32_t rel = miss - (to_miss[i] + 4u);

        for (unsigned k = 0u; k < 4u; k++) {
            s[to_miss[i] + k] = (uint8_t)(rel >> (8u * k));
        }
    }
    B(0xC7); B(0x46); B(0x0C); B32(1u);           /* mov dword [rsi+12], 1 */
    /* x86_epilogue(X86_ALLOC_REGS), byte for byte. */
    for (uint32_t i = X86_ALLOC_REGS; i-- > 0u;) {
        if (x86_alloc_regs[i] >= 8) {
            B(0x41);
        }
        B(0x58u + ((unsigned)x86_alloc_regs[i] & 7u));
    }
    B(0x89); B(0xE8);                                    /* mov eax, ebp */
    B(0x48); B(0x83); B(0xC4); B(0x08);                  /* add rsp, 8 */
    B(0x5D);                                             /* pop rbp */
    B(0x5B);                                             /* pop rbx */
    B(0xC3);                                             /* ret */
#undef B
#undef B32
#undef B64
#undef TO_MISS

    g_ibtc_stub = s;
    emu_jit_ibtc_set_miss(s + miss);
    return s;
}

/*
 * The check past EMU_JIT_LOOP_CAP (emu_jit_cap_state), called where a
 * chained exit or a self-loop's back edge meets the cap: the pc stored,
 * the frame given back, rbx the core and ebp the count; rax, rcx and rdx
 * free. On: the count moved into `carried`, ebp 0, back to the block.
 * Not -- an interrupt pending, or the count at the limit -- the call's
 * return address dropped and the block's frameless epilogue, as the
 * computed jumps' miss returns for it.
 */
#define CAP_STUB_AT 3072u
_Static_assert(offsetof(emu_jit_cap_state_t, limit) == 8u &&
                   offsetof(emu_jit_cap_state_t, carried) == 12u &&
                   offsetof(emu_jit_cap_state_t, passed) == 16u,
               "the cap stub's offsets");

static EMU_PER_CORE uint8_t *g_cap_stub;
static EMU_PER_CORE bool g_cap_stub_tried;

static uint8_t *cap_stub(void)
{
    if (g_cap_stub_tried) {
        return g_cap_stub;
    }
    g_cap_stub_tried = true;
    if (stub_page() == NULL || ibtc_stub() == NULL) {
        return NULL;
    }

    uint8_t *const s = g_mem_stub_page + CAP_STUB_AT;
    uint32_t n = 0u;
    uint32_t jne_at, jae_at;
#define B(x) (s[n++] = (uint8_t)(x))
    B(0x48); B(0xB9);                                    /* movabs rcx, &state */
    for (unsigned i = 0u; i < 8u; i++) {
        B((uint64_t)(uintptr_t)&emu_jit_cap_state >> (8u * i));
    }
    B(0x48); B(0x8B); B(0x11);                           /* mov rdx, [rcx] */
    B(0x80); B(0x3A); B(0x00);                           /* cmp byte [rdx], 0 */
    B(0x75); jne_at = n; B(0);                           /* jne stop */
    B(0x8B); B(0x51); B(0x0C);                           /* mov edx, [rcx+12] */
    B(0x01); B(0xEA);                                    /* add edx, ebp */
    B(0x3B); B(0x51); B(0x08);                           /* cmp edx, [rcx+8] */
    B(0x73); jae_at = n; B(0);                           /* jae stop */
    B(0x89); B(0x51); B(0x0C);                           /* mov [rcx+12], edx */
    B(0xFF); B(0x41); B(0x10);                           /* inc dword [rcx+16] */
    B(0x31); B(0xED);                                    /* xor ebp, ebp */
    B(0xC3);                                             /* ret */
    s[jne_at] = (uint8_t)(n - (jne_at + 1u));
    s[jae_at] = (uint8_t)(n - (jae_at + 1u));
    B(0x48); B(0x83); B(0xC4); B(0x08);                  /* add rsp, 8: the call's */
    /* x86_epilogue(X86_ALLOC_REGS), byte for byte, as the miss's. */
    for (uint32_t i = X86_ALLOC_REGS; i-- > 0u;) {
        if (x86_alloc_regs[i] >= 8) {
            B(0x41);
        }
        B(0x58u + ((unsigned)x86_alloc_regs[i] & 7u));
    }
    B(0x89); B(0xE8);                                    /* mov eax, ebp */
    B(0x48); B(0x83); B(0xC4); B(0x08);                  /* add rsp, 8 */
    B(0x5D);                                             /* pop rbp */
    B(0x5B);                                             /* pop rbx */
    B(0xC3);                                             /* ret */
#undef B
    g_cap_stub = s;
    return s;
}

/* jb over it; mov eax, stub; call rax -- seven bytes the jb skips. */
static void emit_cap_call_x86(uint8_t *stub)
{
    emu_jit_emit8(0x72);
    emu_jit_emit8(7u); /* jb: under the cap, on */
    x86_mov_imm32(X86_EAX, (uint32_t)(uintptr_t)stub); /* the page is below 4 GB */
    x86_call_rax();
}

static void emit_mem_fn(const void *fn, uint32_t spec)
{
    uint8_t *const s = mem_stub(fn, spec);

    if (s != NULL) {
        x86_mov_imm32(X86_EAX, (uint32_t)(uintptr_t)s); /* zero-extends */
        x86_call_rax();
    } else {
        emu_jit_emit8(0x48);
        emu_jit_emit8(0x89);
        emu_jit_emit8(0xDF); /* mov rdi, rbx (the cpu) */
        x86_mov_imm32(X86_EDX, spec);
        x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)fn);
        x86_call_rax();
    }
}

/* And leave the block if it says so. */
static void emit_mem_call(const void *fn, uint32_t spec)
{
    emit_mem_fn(fn, spec);
    x86_alu_rr(X86_TEST, X86_EAX, X86_EAX);
    note_exit(x86_jcc32(X86_CC_NE));
}

/*
 * What this backend will emit for the floating-point class.
 *
 * The rounding mode is half the question. Arithmetic runs under the
 * MXCSR this block sets, which is round-to-nearest -- so any other mode
 * would need the control word changed around the operation and is
 * declined instead. Conversion to an integer has two encodings, a
 * truncating one that ignores MXCSR and one that obeys it, which covers
 * RTZ and RNE and nothing else.
 *
 * FMIN, FMAX and FCLASS are declined for a different reason: minss and
 * maxss return their *second* operand for a NaN where both guests return
 * the other operand, and getting that right is fifteen instructions each
 * against a helper call. The unsigned conversions are declined because
 * x86-64 without AVX-512 has no unsigned form at all and the workaround
 * is a range test and a bias.
 */
/*
 * The crypto instructions this CPU has, asked once per thread: AES-NI for
 * EMU_IR_AESSB and PCLMULQDQ for EMU_IR_CLMUL. Not a build option, as FMA3
 * is (see EMU_IR_FMA below), because a host runner built here may run on
 * another machine and these are worth asking for at run time: they are
 * what makes RISC-V's aes32 one AESENCLAST instead of a 256-entry masked
 * scan. EMU_HOST_CRYPTO=0 in the environment answers no, so the helper
 * the frontend falls back to is testable on a CPU that has both.
 */
#define HOST_AES 1u
#define HOST_PCLMUL 2u
#define HOST_SSSE3 4u /* PSHUFB, for SM4's affine maps around AES's S-box */

static unsigned host_crypto(void)
{
    static EMU_PER_CORE int known = -1;

    if (known < 0) {
        const char *const env = getenv("EMU_HOST_CRYPTO");
        unsigned m = 0u;

        if (env == NULL || env[0] != '0') {
            m |= __builtin_cpu_supports("aes") ? HOST_AES : 0u;
            m |= __builtin_cpu_supports("pclmul") ? HOST_PCLMUL : 0u;
            m |= __builtin_cpu_supports("ssse3") ? HOST_SSSE3 : 0u;
        }
        known = (int)m;
    }
    return (unsigned)known;
}

/*
 * a * b + c of singles, rounded once, to nearest, with what every x86-64 has
 * -- FMA3 came with Haswell. Called from a block, in the MXCSR that it has made
 * its own: each flag raised here is the instruction's, and none is that the
 * instruction would not raise.
 *
 * The product is exact in double and the sum is not always. Rounded again to
 * a single it would be rounded twice, so what the sum lost is worked out
 * (2Sum) and its last bit made odd where that was something, which the second
 * rounding then sees. An infinity has no such remainder, and asking for one
 * would be an invalid operation.
 */
static uint32_t fma_single(uint32_t a, uint32_t b, uint32_t c)
{
    float fa, fb, fc, r;
    uint64_t bits;

    memcpy(&fa, &a, sizeof(fa));
    memcpy(&fb, &b, sizeof(fb));
    memcpy(&fc, &c, sizeof(fc));

    /* volatile: a compiler that has an FMA may not make one of this */
    const volatile double product = (double)fa * (double)fb;
    const double p = product;
    const double q = (double)fc;
    double s = p + q;

    memcpy(&bits, &s, sizeof(bits));
    if (((bits >> 52) & 0x7FFu) != 0x7FFu) {
        const double v = s - p;
        const double lost = (p - (s - v)) + (q - v);

        if (lost != 0.0 && (bits & 1u) == 0u) {
            bits = ((lost < 0.0) == (s < 0.0)) ? bits + 1u : bits - 1u;
            memcpy(&s, &bits, sizeof(s));
        }
    } else if ((bits << 12) != 0u) {
        return 0x7FC00000u;
    }
    r = (float)s;
    memcpy(&a, &r, sizeof(a));
    return a;
}

#if EMU_IR_VECTOR
/*
 * The SIMD this CPU has for EMU_IR_VOP, asked once per thread: SSE2,
 * which every x86-64 has, and SSE4.1 for the 32-bit multiply and the
 * minimum and maximum SSE2 lacks. EMU_HOST_SIMD in the environment
 * narrows it -- 0 for none, so every vector operation keeps the
 * frontend's helper, 2 for SSE2 alone -- which is how the fallbacks are
 * tested on a CPU that has everything.
 */
#define HOST_SIMD_SSE2 1u
#define HOST_SIMD_SSE41 2u
#define HOST_SIMD_POPCNT 4u /* a flag of its own, though it came with SSE4.2 */

static unsigned host_simd(void)
{
    static EMU_PER_CORE int known = -1;

    if (known < 0) {
        const char *const env = getenv("EMU_HOST_SIMD");
        unsigned m = HOST_SIMD_SSE2;

        if (env != NULL && env[0] == '0') {
            m = 0u;
        } else if (env == NULL || env[0] != '2') {
            m |= __builtin_cpu_supports("sse4.1") ? HOST_SIMD_SSE41 : 0u;
            m |= __builtin_cpu_supports("popcnt") ? HOST_SIMD_POPCNT : 0u;
        }
        known = (int)m;
    }
    return (unsigned)known;
}

/*
 * EMU_IR_VFOP in SSE's packed singles: under round-to-nearest-even, the
 * mode this backend's blocks run every FP operation in, and not the
 * fused forms -- a multiply and an add round twice, a double's exact
 * product plus the addend then rounded to single rounds twice too, and
 * FMA3, which would do it once, is absent on this project's x86 host (an
 * Ivy Bridge): a lowering of it could not be run here, let alone
 * checked. Everything else is emu_ir_vfop_call, the guest's arithmetic
 * in C -- a call per instruction, not the helper's decode and dispatch,
 * and the frontend's operation mapping run under the JIT on this host.
 */
static bool vfop_native(uint8_t aux)
{
    const uint32_t op = EMU_IR_VFOP_OP(aux);

    return (host_simd() & HOST_SIMD_SSE2) != 0u && op < EMU_IR_VF_COUNT &&
           op <= EMU_IR_VF_SQRT && EMU_IR_VFOP_RM(aux) == EMU_IR_FRM_RNE;
}

/*
 * Which EMU_IR_VOP forms this host lowers. SSE2 has the adds, the
 * logic, an 8-bit unsigned and a 16-bit signed minimum and maximum, a
 * 16-bit multiply and the shifts by one count -- at 8 bits a word's
 * shift and a mask, or for the arithmetic one each byte widened
 * (vop_shift8); SSE4.1 the rest of the minimum and maximum, a 32-bit
 * multiply, and the shifts by a vector of counts, an element at a time
 * through a general register and PINSRB or PINSRD (vop_shift_elems):
 * SSE has one count for every lane, AVX2 a count a lane at 32 bits only.
 * Not here: an 8-bit multiply, which x86 has no lane for -- the helper.
 */
static bool vop_lowerable(uint8_t aux)
{
    const unsigned simd = host_simd();
    const uint32_t sew = EMU_IR_VOP_SEW(aux);
    const bool sse41 = (simd & HOST_SIMD_SSE41) != 0u;

    if ((simd & HOST_SIMD_SSE2) == 0u || sew > 2u) {
        return false;
    }
    switch (EMU_IR_VOP_OP(aux)) {
    case EMU_IR_V_ADD:
    case EMU_IR_V_SUB:
    case EMU_IR_V_RSUB:
    case EMU_IR_V_AND:
    case EMU_IR_V_OR:
    case EMU_IR_V_XOR:
    case EMU_IR_V_MV:
    case EMU_IR_V_ID:
        return true;
    case EMU_IR_V_MINU:
    case EMU_IR_V_MAXU:
        return sew == 0u || sse41;
    case EMU_IR_V_MIN:
    case EMU_IR_V_MAX:
        return sew == 1u || sse41;
    case EMU_IR_V_MUL:
        return sew == 1u || (sew == 2u && sse41);
    case EMU_IR_V_SLL:
    case EMU_IR_V_SRL:
    case EMU_IR_V_SRA:
        return EMU_IR_VOP_VX(aux) || sse41;
    case EMU_IR_V_AADDU:
    case EMU_IR_V_AADD:
        return true;
    case EMU_IR_V_MACC:
    case EMU_IR_V_NMSAC:
    case EMU_IR_V_MADD:
    case EMU_IR_V_NMSUB: /* as the multiply */
        return sew == 1u || (sew == 2u && sse41);
    /*
     * Widening: from bytes, every sign, the lanes extended and PMULLW's
     * low half exact; from halfwords, PMULLW with PMULHW or PMULHUW,
     * which have no mixed-sign form.
     */
    case EMU_IR_V_WMACCU:
    case EMU_IR_V_WMACC:
        return sew <= 1u;
    case EMU_IR_V_WMACCSU:
    case EMU_IR_V_WMACCUS:
        return sew == 0u;
    /*
     * Narrowing. By one count, SSE2's shifts, which take it from a
     * register; by a vector of counts (.wv), which is AVX2's, a lane at
     * a time in a general register, inserted by PINSRW or PINSRD -- the
     * second SSE4.1's (vop_narrow_shift_elems). The unsigned clip clamps
     * with PMINUD or PMINUW before packing, which are SSE4.1's.
     */
    case EMU_IR_V_NSRL:
    case EMU_IR_V_NSRA:
    case EMU_IR_V_NCLIP:
        return sew <= 1u && (EMU_IR_VOP_VX(aux) || sse41);
    case EMU_IR_V_NCLIPU:
        return sew <= 1u && sse41;
    default:
        return false;
    }
}

/* What each single-width reduction combines with, as an EMU_IR_V_* op. */
static const uint8_t k_vred_vop[8] = {
    EMU_IR_V_ADD,  EMU_IR_V_AND, EMU_IR_V_OR,   EMU_IR_V_XOR,
    EMU_IR_V_MINU, EMU_IR_V_MIN, EMU_IR_V_MAXU, EMU_IR_V_MAX,
};

/*
 * SSE2 for the sums and the logic, an 8-bit unsigned and a 16-bit
 * signed minimum and maximum; SSE4.1 the rest of those, as EMU_IR_VOP.
 * The widening sums from bytes and halfwords.
 */
static bool vred_lowerable(uint8_t aux)
{
    const uint32_t rop = EMU_IR_VRED_OP(aux);
    const uint32_t sew = EMU_IR_VRED_SEW(aux);

    if ((host_simd() & HOST_SIMD_SSE2) == 0u || sew > 2u ||
        rop >= EMU_IR_R_COUNT) {
        return false;
    }
    if (EMU_IR_R_IS_WIDE(rop)) {
        return sew <= 1u;
    }
    return vop_lowerable(EMU_IR_VOP_AUX(k_vred_vop[rop], sew, false));
}

#endif /* EMU_IR_VECTOR */

/* The processor's own flag, whatever this was compiled for. */
static bool can_popcnt(void)
{
    static int8_t has = -1;

    if (has < 0) {
        has = __builtin_cpu_supports("popcnt") ? 1 : 0;
    }
    return has != 0;
}

bool emu_ir_x86_mac; /* emu_x86_64.h */

bool emu_ir_native_v_here(void)
{
    return false;
}

bool emu_ir_can_lower(emu_ir_op_t op, uint8_t aux)
{
    switch (op) {
    case EMU_IR_POPCNT:
        return can_popcnt();
    case EMU_IR_ROTL:
        return true;
#if EMU_IR_VECTOR
    case EMU_IR_VOP:
        return vop_lowerable(aux);
    case EMU_IR_VOPM: /* every form as unmasked, and the merge */
        if (EMU_IR_VOP_OP(aux) == EMU_IR_V_MERGE) {
            return EMU_IR_VOP_SEW(aux) <= 2u && (host_simd() & HOST_SIMD_SSE2) != 0u;
        }
        return vop_lowerable(aux);
    case EMU_IR_VMEM: /* SSE2 moves; without a window, the helper alone */
        return (host_simd() & HOST_SIMD_SSE2) != 0u;
    case EMU_IR_VRED:
        return vred_lowerable(aux);
    case EMU_IR_VCMP: /* SSE2's compares, packs and PMOVMSKB, every form */
    case EMU_IR_VMLOG:
    case EMU_IR_VIOTA: /* its prefix sums SSE2's shifts and adds */
        return EMU_IR_VCMP_SEW(aux) <= 2u && (host_simd() & HOST_SIMD_SSE2) != 0u;
    case EMU_IR_VMSCAN: /* the count POPCNT's, the first BSF's */
        return EMU_IR_VCMP_SEW(aux) <= 2u &&
               (host_simd() & ((EMU_IR_VCMP_OP(aux) == EMU_IR_VS_CPOP)
                                   ? HOST_SIMD_POPCNT
                                   : HOST_SIMD_SSE2)) != 0u;
    case EMU_IR_VFCMP: /* CMPPS */
        return EMU_IR_VCMP_OP(aux) < EMU_IR_VFC_COUNT &&
               EMU_IR_VCMP_SEW(aux) == 2u && (host_simd() & HOST_SIMD_SSE2) != 0u;
    case EMU_IR_VMEMS: /* a loop of moves; without a window, the helper */
        return true;
    case EMU_IR_VFOP: /* natively or by emu_ir_vfop_call */
        return (EMU_IR_VFOP_OP(aux) < EMU_IR_VF_COUNT ||
                EMU_IR_VF_IS_NARROW(EMU_IR_VFOP_OP(aux))) &&
               EMU_IR_VFOP_RM(aux) <= EMU_IR_FRM_RMM;
    case EMU_IR_VFRED: /* emu_ir_vfred_call */
        return EMU_IR_VFOP_OP(aux) < EMU_IR_VFR_COUNT &&
               EMU_IR_VFOP_RM(aux) <= EMU_IR_FRM_RMM;
    case EMU_IR_VFN: /* a call */
        return aux < EMU_IR_VN_COUNT;
    case EMU_IR_VTOX:
    case EMU_IR_XTOV:
        return EMU_IR_VCMP_SEW(aux) <= 2u;
#else
    case EMU_IR_VOP:
    case EMU_IR_VOPM:
    case EMU_IR_VMEM:
    case EMU_IR_VRED:
    case EMU_IR_VMEMS:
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
        return false;
#endif
    /*
     * The immediate ALU forms, which pass_fuse asks about before
     * rewriting a register operation into one. Answering the FP class
     * alone was right while only frontends asked -- they ask about what
     * a host may lack -- and became a *wrong* answer the moment an IR
     * pass started asking, because `default: return false` says "this
     * host cannot" for every operation nobody has thought to list.
     *
     * A false negative here costs a fusion. A false positive costs the
     * block: emu_ir.h calls answering true a promise, and lowering
     * returning false for something this said it could do discards work
     * already done.
     */
    case EMU_IR_ADDI:
    case EMU_IR_ANDI:
    case EMU_IR_ORI:
    case EMU_IR_XORI:
    case EMU_IR_SHLI:
    case EMU_IR_SHRI:
    case EMU_IR_SARI:
        return true;

    case EMU_IR_DIVS:
    case EMU_IR_DIVU:
    case EMU_IR_REMS:
    case EMU_IR_REMU:
        return true;

    case EMU_IR_CMP3:
        return aux == (uint8_t)EMU_IR_C_LT || aux == (uint8_t)EMU_IR_C_LTU;

    case EMU_IR_SPAN: /* and what is in it */
    case EMU_IR_SPAN_LD:
    case EMU_IR_SPAN_ST:
        return true;

#if defined(EMU_IR_LOOP_SHAPE) && EMU_IR_LOOP_SHAPE
    case EMU_IR_KERNEL:
        return true;
#endif

    case EMU_IR_CLMUL:
        return aux <= 2u && (host_crypto() & HOST_PCLMUL) != 0u;
    case EMU_IR_AESSB:
        return aux <= 1u && (host_crypto() & HOST_AES) != 0u;
    case EMU_IR_SM4SB:
        return aux == 0u &&
               (host_crypto() & (HOST_AES | HOST_SSSE3)) == (HOST_AES | HOST_SSSE3);

    case EMU_IR_FGET:
    case EMU_IR_FPUT:
    case EMU_IR_FSGNJ:
    case EMU_IR_FCMP:
    case EMU_IR_NATIVE: /* calls: no guest's instruction is this host's */
    case EMU_IR_NATIVE_V:
    case EMU_IR_NATIVE_VMEM:
        return true;

    case EMU_IR_FADD:
    case EMU_IR_FSUB:
    case EMU_IR_FMUL:
    case EMU_IR_FDIV:
    case EMU_IR_FSQRT:
        return EMU_IR_FRM(aux) == EMU_IR_FRM_RNE;

    /*
     * A call (fma_single): a multiply and an add would round twice, and FMA3 is
     * not in every x86-64. This said no, and so nothing here ever asked what a
     * frontend hands over: RV32's double multiply-adds were given to the boards
     * as singles (isatest, `fmadd.d`).
     */
    case EMU_IR_FMA:
        return EMU_IR_FRM(aux) == EMU_IR_FRM_RNE;

    /*
     * An IMUL and an ADD, which is what the MUL and the ADD were, with
     * the multiply's operands kept until the add: lowered, and offered
     * only to the tests. Offered to every block, G4MH CoreMark took 1.1%
     * more host instructions and nothing took fewer.
     */
    case EMU_IR_MAC:
        return emu_ir_x86_mac;

    case EMU_IR_FCVT_FROM_I:
        return (aux & EMU_IR_F_UNSIGNED) == 0u &&
               EMU_IR_FRM(aux) == EMU_IR_FRM_RNE;

    case EMU_IR_FCVT_TO_I:
        return (aux & EMU_IR_F_UNSIGNED) == 0u &&
               (EMU_IR_FRM(aux) == EMU_IR_FRM_RTZ ||
                EMU_IR_FRM(aux) == EMU_IR_FRM_RNE);

    /*
     * `default` here is false, so an operation lower_one handles has to
     * be named or the answer is a lie in the safe direction -- the
     * frontend routes to a helper an operation the backend would have
     * lowered.
     */
    case EMU_IR_ROTLI:
        return true;

    /*
     * The same lie, found the same way and four more times over: each
     * of these has had a case in lower_one for as long as it has
     * existed, and none was named here, so every frontend that asked
     * first was told no and sent the instruction to a helper. The
     * ARMv7-M frontend asks before CLZ; the PowerPC one asks before
     * every load and store, because a big-endian guest's access is a
     * byte swap -- and its first translated run showed 165 loads going
     * to the interpreter out of 1,332 instructions, with every test
     * passing. Declining is always correct, which is why no test can
     * see it; the translator's own report could.
     */
    case EMU_IR_BSWAP32:
    case EMU_IR_BSWAP16:
    case EMU_IR_HSWAP:
    case EMU_IR_CLZ:
    case EMU_IR_CTZ:
    case EMU_IR_MULHS:
    case EMU_IR_MULHU:
        return true;

    /*
     * A sixth, found when G4MH started asking: the memory bit operations
     * have been lowered here since the IR had them.
     */
    case EMU_IR_BITOP_SET:
    case EMU_IR_BITOP_CLR:
    case EMU_IR_BITOP_INV:
    case EMU_IR_BITOP_TST:
        return true;

    /*
     * A seventh: MUL, lowered since the first IR, and asked about by no
     * frontend until PowerPC's SPE multiplies (lower_ev_mh) -- every
     * other emits it without asking. The answer was no, and every
     * halfword multiply-accumulate went to the helper on this host
     * alone, its output the same.
     */
    case EMU_IR_MUL:
        return true;

    /* The DSP's, for the SPE's halfword multiply-accumulates: lowered
     * below as a sign extension or shift and imul, an add or sub and a
     * cmovo. */
    case EMU_IR_SMUL16:
    case EMU_IR_QADD:
    case EMU_IR_QSUB:
        (void)aux;
        return true;

    case EMU_IR_FMIN:
    case EMU_IR_FMAX:
    case EMU_IR_FCLASS:
    default:
        return false;
    }
}

/*
 * One of SM4's affine maps on T0's low byte, into xmm0's lane 0: the low
 * nibble and the high looked up in the two 16-byte tables at T1 + off
 * and T1 + off + 16 with PSHUFB, and XORed. T0 and T2 are clobbered,
 * and xmm2 to xmm4: every live value is in the frame.
 */
static void sm4_affine(uint8_t off)
{
    x86_mov_rr(T2, T0);
    x86_alu_imm32(4u, T0, 0x0Fu);            /* and eax, 0xf  */
    x86_shift_imm(T2, X86_SHR, 4u);          /* shr edx, 4    */
    x86_alu_imm32(4u, T2, 0x0Fu);            /* and edx, 0xf  */
    x86_movd_to_xmm(X86_XMM2, T0);
    x86_movd_to_xmm(X86_XMM3, T2);
    x86_movdqu_load(X86_XMM0, T1, off);
    x86_movdqu_load(X86_XMM4, T1, (uint8_t)(off + 16u));
    x86_sse_0f38(X86_PSHUFB, X86_XMM0, X86_XMM2);
    x86_sse_0f38(X86_PSHUFB, X86_XMM4, X86_XMM3);
    x86_pxor(X86_XMM0, X86_XMM4);
}

#if EMU_IR_VECTOR
/*
 * 128 bytes of ones then 128 of zeros: sixteen bytes from 128 - k on
 * are the mask of a register's first k bytes -- none for k <= 0, all for
 * k >= 16 -- for k from -112 to 128, which is every register of a group
 * of up to eight against a vl of up to the group's elements.
 */
#define VOP_ONES16                                                             \
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,      \
        0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu
static const uint8_t k_vop_window[256] = {
    VOP_ONES16, VOP_ONES16, VOP_ONES16, VOP_ONES16,
    VOP_ONES16, VOP_ONES16, VOP_ONES16, VOP_ONES16,
};

/* 66 0F xx or, with 0x100 set, 66 0F 38 xx, by operation and width. */
static uint32_t vop_opcode(uint32_t op, uint32_t sew)
{
    static const uint16_t k[EMU_IR_V_COUNT][3] = {
        [EMU_IR_V_ADD] = {0xFC, 0xFD, 0xFE},  /* padd b/w/d */
        [EMU_IR_V_SUB] = {0xF8, 0xF9, 0xFA},  /* psub */
        [EMU_IR_V_RSUB] = {0xF8, 0xF9, 0xFA},
        [EMU_IR_V_AND] = {0xDB, 0xDB, 0xDB},  /* pand */
        [EMU_IR_V_OR] = {0xEB, 0xEB, 0xEB},   /* por */
        [EMU_IR_V_XOR] = {0xEF, 0xEF, 0xEF},  /* pxor */
        [EMU_IR_V_MINU] = {0xDA, 0x13A, 0x13B}, /* pminub; pminuw, pminud */
        [EMU_IR_V_MIN] = {0x138, 0xEA, 0x139},  /* pminsb; pminsw; pminsd */
        [EMU_IR_V_MAXU] = {0xDE, 0x13E, 0x13F}, /* pmaxub; pmaxuw, pmaxud */
        [EMU_IR_V_MAX] = {0x13C, 0xEE, 0x13D},  /* pmaxsb; pmaxsw; pmaxsd */
        [EMU_IR_V_MUL] = {0, 0xD5, 0x140},      /* pmullw; pmulld */
        [EMU_IR_V_SLL] = {0, 0xF1, 0xF2},       /* psll w/d by xmm */
        [EMU_IR_V_SRL] = {0, 0xD1, 0xD2},       /* psrl */
        [EMU_IR_V_SRA] = {0, 0xE1, 0xE2},       /* psra */
        /* the averaging adds and multiply-adds: vop_special */
    };

    return k[op][sew];
}

static void vop_apply(uint32_t code, int dst, int src);

/* EMU_IR_V_ID: a group's element indices, at each width. */
#define VID4(n) (n), (n) + 1u, (n) + 2u, (n) + 3u
#define VID16(n) VID4(n), VID4((n) + 4u), VID4((n) + 8u), VID4((n) + 12u)
static const uint8_t k_vid8[128] = {VID16(0u),  VID16(16u), VID16(32u), VID16(48u),
                                    VID16(64u), VID16(80u), VID16(96u), VID16(112u)};
static const uint16_t k_vid16[64] = {VID16(0u), VID16(16u), VID16(32u), VID16(48u)};
static const uint32_t k_vid32[32] = {VID16(0u), VID16(16u)};

/* Each lane's own bit, by width: what a broadcast mask is tested by. */
static const uint8_t k_vop_bit8[16] = {1, 2, 4, 8, 16, 32, 64, 128,
                                       1, 2, 4, 8, 16, 32, 64, 128};
static const uint8_t k_vop_bit16[16] = {1, 0, 2, 0, 4, 0, 8, 0,
                                        16, 0, 32, 0, 64, 0, 128, 0};
static const uint8_t k_vop_bit32[16] = {1, 0, 0, 0, 2, 0, 0, 0,
                                        4, 0, 0, 0, 8, 0, 0, 0};

/*
 * xmm5 = all ones in each lane of register r of the group whose mask bit
 * is set: the register's bits from the mask register (a nibble, a byte
 * or a halfword of it), broadcast to every lane, ANDed with each lane's
 * own bit and compared equal to it. xmm7 for the lanes' bits.
 */
static void vop_elem_mask(const emu_ir_target_t *t, uint32_t mreg, uint32_t sew,
                          uint32_t r)
{
    const uint32_t moff = t->vreg_offset(mreg);

    if (sew == 2u) { /* 4 lanes: a nibble */
        x86_movzx_cpu(T0, moff + r / 2u, false);
        if ((r & 1u) != 0u) {
            x86_shift_imm(T0, X86_SHR, 4u);
        }
        x86_movd_to_xmm(X86_XMM5, T0);
        x86_pshufd(X86_XMM5, X86_XMM5, 0x00u);
    } else if (sew == 1u) { /* 8 lanes: a byte */
        x86_movzx_cpu(T0, moff + r, false);
        x86_imul_imm32(T0, 0x00010001u);
        x86_movd_to_xmm(X86_XMM5, T0);
        x86_pshufd(X86_XMM5, X86_XMM5, 0x00u);
    } else { /* 16 lanes: a halfword, its low byte to lanes 0-7 */
        x86_movzx_cpu(T0, moff + 2u * r, true);
        x86_movd_to_xmm(X86_XMM5, T0);
        x86_sse_66(0x60u, X86_XMM5, X86_XMM5); /* punpcklbw */
        x86_sse_66(0x61u, X86_XMM5, X86_XMM5); /* punpcklwd */
        x86_sse_66(0x62u, X86_XMM5, X86_XMM5); /* punpckldq */
    }
    x86_mov_imm64(T0, (uint64_t)(uintptr_t)((sew == 2u)   ? k_vop_bit32
                                            : (sew == 1u) ? k_vop_bit16
                                                          : k_vop_bit8));
    x86_movdqu_ld_reg(X86_XMM7, T0);
    x86_sse_66(0xDBu, X86_XMM5, X86_XMM7);                       /* pand */
    x86_sse_66((sew == 2u) ? 0x76u : (sew == 1u) ? 0x75u : 0x74u, /* pcmpeq */
               X86_XMM5, X86_XMM7);
}

/* Sixteen 0x80 bytes, and eight 0x8000 halfwords: the sign bias. */
static const uint8_t k_vop_bias8[16] = {
    0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u,
    0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u,
};
static const uint8_t k_vop_bias16[16] = {
    0x00u, 0x80u, 0x00u, 0x80u, 0x00u, 0x80u, 0x00u, 0x80u,
    0x00u, 0x80u, 0x00u, 0x80u, 0x00u, 0x80u, 0x00u, 0x80u,
};

static const uint8_t k_vop_one8[16] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
static const uint8_t k_vop_one32[16] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
static const uint8_t k_vop_one16[16] = {1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0};
static const uint8_t k_vop_max16[16] = {0xFF, 0xFF, 0, 0, 0xFF, 0xFF, 0, 0,
                                        0xFF, 0xFF, 0, 0, 0xFF, 0xFF, 0, 0};
static const uint8_t k_vop_max8[16] = {0xFF, 0, 0xFF, 0, 0xFF, 0, 0xFF, 0,
                                       0xFF, 0, 0xFF, 0, 0xFF, 0, 0xFF, 0};

static void vop_const(int xmm, const uint8_t *k)
{
    x86_mov_imm64(T0, (uint64_t)(uintptr_t)k);
    x86_movdqu_ld_reg(xmm, T0);
}

/*
 * An 8-bit shift by one count, on xmm0: a word's shift, the bits that
 * cross into a byte cleared by xmm6, each byte's 0xFF >> c (lower_vop
 * makes it) -- before a left shift, after a right one. The arithmetic
 * one has no word form to borrow: each byte widened to the top of a word
 * by unpacking it with itself, PSRAW by c + 8 (lower_vop adds the 8),
 * and packed back by PACKSSWB, which cannot saturate what fits a byte.
 */
static void vop_shift8(uint32_t op)
{
    if (op == EMU_IR_V_SLL) {
        x86_sse_66(0xDBu, X86_XMM0, X86_XMM6); /* pand */
        x86_sse_66(0xF1u, X86_XMM0, X86_XMM1); /* psllw */
    } else if (op == EMU_IR_V_SRL) {
        x86_sse_66(0xD1u, X86_XMM0, X86_XMM1); /* psrlw */
        x86_sse_66(0xDBu, X86_XMM0, X86_XMM6);
    } else {
        x86_sse_66(0x6Fu, X86_XMM4, X86_XMM0); /* movdqa */
        x86_sse_66(0x60u, X86_XMM4, X86_XMM4); /* punpcklbw */
        x86_sse_66(0x68u, X86_XMM0, X86_XMM0); /* punpckhbw */
        x86_sse_66(0xE1u, X86_XMM4, X86_XMM1); /* psraw */
        x86_sse_66(0xE1u, X86_XMM0, X86_XMM1);
        x86_sse_66(0x63u, X86_XMM4, X86_XMM0); /* packsswb */
        x86_sse_66(0x6Fu, X86_XMM0, X86_XMM4);
    }
}

/*
 * A shift by a vector of counts into xmm0, an element at a time: vs2's
 * at o2 into eax, sign-extended for the arithmetic shift and
 * zero-extended otherwise, shifted by cl, the low byte of vs1's element
 * at o1 -- masked to the element's bits at 8 and 16, where the 32-bit
 * shift's own mask of 5 bits is too wide -- and put in its lane.
 */
static void vop_shift_elems(uint32_t op, uint32_t sew, uint32_t o2, uint32_t o1)
{
    const uint32_t size = 1u << sew;
    const unsigned ext = (op == EMU_IR_V_SLL)   ? X86_SHL
                         : (op == EMU_IR_V_SRL) ? X86_SHR
                                                : X86_SAR;

    for (uint32_t k = 0; k < 16u / size; k++) {
        if (sew == 2u) {
            x86_ld_cpu(T0, o2 + 4u * k);
        } else {
            x86_movzx_cpu(T0, o2 + size * k, sew == 1u);
            if (op == EMU_IR_V_SRA) {
                if (sew == 1u) {
                    x86_movsx16(T0, T0);
                } else {
                    x86_movsx8(T0, T0);
                }
            }
        }
        x86_movzx_cpu(T1, o1 + size * k, false);
        if (sew != 2u) {
            x86_alu_imm32(4u, T1, (8u << sew) - 1u); /* and */
        }
        x86_shift_cl(T0, ext);
        x86_pinsr(size, X86_XMM0, T0, (uint8_t)k);
    }
}

/*
 * The averaging adds and the multiply-adds, on xmm0 (s2), xmm1 (s1) and
 * xmm2 (d as it was), into xmm0, xmm3 and xmm4 free. Round-to-nearest-up
 * is PAVGB and PAVGW for unsigned bytes and halfwords, and for signed
 * ones the same with the sign bit flipped in, which maps the signed
 * order onto the unsigned; at 32 bits, (a | b) - ((a ^ b) >> 1), the
 * shift arithmetic for the signed form.
 */
static void vop_special(uint32_t op, uint32_t sew, uint32_t rm)
{
    const uint32_t mul = vop_opcode(EMU_IR_V_MUL, sew);
    const uint32_t add = vop_opcode(EMU_IR_V_ADD, sew);
    const uint32_t subc = vop_opcode(EMU_IR_V_SUB, sew);

    switch (op) {
    case EMU_IR_V_AADDU:
    case EMU_IR_V_AADD:
        /*
         * Every mode from the rnu result, the ceiling: the floor is it
         * less the lost bit, lb = (a ^ b) & 1 by lane, in xmm6; then rne
         * adds lb & floor, rdn is the floor, rod ORs lb in.
         */
        if (rm != EMU_IR_RM_RNU) {
            x86_sse_66(0x6Fu, X86_XMM6, X86_XMM0);
            x86_sse_66(0xEFu, X86_XMM6, X86_XMM1);
            vop_const(X86_XMM3, (sew == 0u) ? k_vop_one8
                                : (sew == 1u) ? k_vop_one16 : k_vop_one32);
            x86_sse_66(0xDBu, X86_XMM6, X86_XMM3);
        }
        if (sew == 2u) {
            x86_sse_66(0x6Fu, X86_XMM4, X86_XMM0);
            x86_sse_66(0xEFu, X86_XMM4, X86_XMM1); /* a ^ b */
            x86_sse_shift_imm(0x72u, (op == EMU_IR_V_AADD) ? 4u : 2u,
                              X86_XMM4, 1u); /* psrad / psrld */
            x86_sse_66(0xEBu, X86_XMM0, X86_XMM1); /* a | b */
            x86_sse_66(0xFAu, X86_XMM0, X86_XMM4); /* psubd */
        } else if (op == EMU_IR_V_AADD) {
            x86_mov_imm64(T0, (uint64_t)(uintptr_t)((sew == 0u) ? k_vop_bias8
                                                               : k_vop_bias16));
            x86_movdqu_ld_reg(X86_XMM3, T0);
            x86_sse_66(0xEFu, X86_XMM0, X86_XMM3);
            x86_sse_66(0x6Fu, X86_XMM4, X86_XMM1);
            x86_sse_66(0xEFu, X86_XMM4, X86_XMM3);
            x86_sse_66((sew == 0u) ? 0xE0u : 0xE3u, X86_XMM0, X86_XMM4);
            x86_sse_66(0xEFu, X86_XMM0, X86_XMM3);
        } else {
            x86_sse_66((sew == 0u) ? 0xE0u : 0xE3u, X86_XMM0, X86_XMM1); /* pavg */
        }
        if (rm != EMU_IR_RM_RNU) {
            vop_apply(subc, X86_XMM0, X86_XMM6); /* the floor */
            if (rm == EMU_IR_RM_RNE) {
                x86_sse_66(0x6Fu, X86_XMM4, X86_XMM6);
                x86_sse_66(0xDBu, X86_XMM4, X86_XMM0);
                vop_apply(add, X86_XMM0, X86_XMM4);
            } else if (rm == EMU_IR_RM_ROD) {
                x86_sse_66(0xEBu, X86_XMM0, X86_XMM6);
            }
        }
        break;
    case EMU_IR_V_MACC: /* d + s1 * s2 */
    case EMU_IR_V_NMSAC: /* d - s1 * s2 */
        x86_sse_66(0x6Fu, X86_XMM4, X86_XMM0);
        vop_apply(mul, X86_XMM4, X86_XMM1);
        x86_sse_66(0x6Fu, X86_XMM0, X86_XMM2);
        vop_apply((op == EMU_IR_V_MACC) ? add : subc, X86_XMM0, X86_XMM4);
        break;
    case EMU_IR_V_MADD: /* s1 * d + s2 */
        x86_sse_66(0x6Fu, X86_XMM4, X86_XMM2);
        vop_apply(mul, X86_XMM4, X86_XMM1);
        vop_apply(add, X86_XMM0, X86_XMM4);
        break;
    default: /* EMU_IR_V_NMSUB: s2 - s1 * d */
        x86_sse_66(0x6Fu, X86_XMM4, X86_XMM2);
        vop_apply(mul, X86_XMM4, X86_XMM1);
        vop_apply(subc, X86_XMM0, X86_XMM4);
        break;
    }
}

static void vop_apply(uint32_t code, int dst, int src)
{
    if (code >= 0x100u) {
        x86_sse_0f38((uint8_t)code, dst, src);
    } else {
        x86_sse_66((uint8_t)code, dst, src);
    }
}

static void vop_elem_mask(const emu_ir_target_t *t, uint32_t mreg, uint32_t sew,
                          uint32_t r);

/*
 * xmm0 = (new & mask) | (old & ~mask) for vd's register j, old in `old`,
 * the window's mask through rax and xmm `tmp`; then the store. Under a
 * mask register (mreg below 32) the window's mask is ANDed with its
 * elements' bits at vd's width dsew first (xmm5, xmm7).
 */
static void vop_keep_store(const emu_ir_target_t *t, uint32_t vreg, uint32_t j,
                           int nw, int old, int tmp, uint32_t mreg, uint32_t dsew)
{
    if (mreg < 32u) {
        vop_elem_mask(t, mreg, dsew, j);
    }
    x86_mov_imm64(T0, (uint64_t)(uintptr_t)(k_vop_window + 128u + 16u * j));
    x86_sub64_rr(T0, T2);
    x86_movdqu_ld_reg(tmp, T0);
    if (mreg < 32u) {
        x86_sse_66(0xDBu, tmp, X86_XMM5);
    }
    x86_sse_66(0xDBu, nw, tmp);  /* pand */
    x86_sse_66(0xDFu, tmp, old); /* pandn */
    x86_sse_66(0xEBu, nw, tmp);  /* por */
    x86_movdqu_st_cpu(t->vreg_offset(vreg), nw);
}

/* dst = src's low (hi false) or high bytes as halfwords, extended. */
static void vop_widen8(int dst, int src, bool hi, bool sign)
{
    x86_sse_66(0x6Fu, dst, src);
    if (sign) {
        x86_sse_66(hi ? 0x68u : 0x60u, dst, dst); /* punpck[hl]bw: b b */
        x86_sse_shift_imm(0x71u, 4u, dst, 8u);   /* psraw 8 */
    } else {
        x86_sse_66(hi ? 0x68u : 0x60u, dst, X86_XMM5); /* with zero */
    }
}

/*
 * The widening multiply-adds, a source register at a time: its products
 * go to vd's registers 2r and 2r + 1, each kept past vl by its own mask
 * (edx holds vl in vd's bytes). From halfwords: PMULLW and PMULHW (or
 * PMULHUW) interleaved by PUNPCK[LH]WD into 32-bit products. From bytes:
 * each half extended to halfwords, then PMULLW, exact in the 16 bits
 * kept.
 */
static void lower_vop_wide(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const uint32_t op = EMU_IR_VOP_OP(in->aux);
    const uint32_t sew = EMU_IR_VOP_SEW(in->aux);
    const bool vx = EMU_IR_VOP_VX(in->aux);
    const uint32_t nregs = EMU_IR_VOP_NREGS(in->imm);
    const uint32_t vd = EMU_IR_VOP_VD(in->imm);
    const uint32_t vs2 = EMU_IR_VOP_VS2(in->imm);
    const uint32_t vs1 = EMU_IR_VOP_VS1(in->imm);
    const bool sign_a = op == EMU_IR_V_WMACC || op == EMU_IR_V_WMACCUS;
    const bool sign_b = op == EMU_IR_V_WMACC || op == EMU_IR_V_WMACCSU;
    /* under a mask: each of vd's elements, at its own width, by its bit */
    const uint32_t mreg =
        (in->op == (uint8_t)EMU_IR_VOPM) ? EMU_IR_VOP_MREG(in->imm) : 32u;

    ld_operand(T2, in->b);
    x86_shift_imm(T2, X86_SHL, sew + 1u); /* vl in vd's bytes */
    if (vx) {
        ld_operand(T0, in->a);
        if (sew == 0u) {
            x86_alu_imm32(4u, T0, 0xFFu);
            x86_imul_imm32(T0, 0x01010101u);
        } else {
            x86_alu_imm32(4u, T0, 0xFFFFu);
            x86_imul_imm32(T0, 0x00010001u);
        }
        x86_movd_to_xmm(X86_XMM1, T0);
        x86_pshufd(X86_XMM1, X86_XMM1, 0x00u);
    }
    for (uint32_t r = 0; r < nregs; r++) {
        x86_movdqu_ld_cpu(X86_XMM0, t->vreg_offset(vs2 + r));
        if (!vx) {
            x86_movdqu_ld_cpu(X86_XMM1, t->vreg_offset(vs1 + r));
        }
        if (sew == 1u) {
            x86_sse_66(0x6Fu, X86_XMM2, X86_XMM0);
            x86_sse_66(0xD5u, X86_XMM2, X86_XMM1); /* pmullw: low halves */
            x86_sse_66(0x6Fu, X86_XMM3, X86_XMM0);
            x86_sse_66(sign_a ? 0xE5u : 0xE4u, X86_XMM3, X86_XMM1); /* pmulh(u)w */
            x86_sse_66(0x6Fu, X86_XMM4, X86_XMM2);
            x86_sse_66(0x61u, X86_XMM4, X86_XMM3); /* punpcklwd: lanes 0-3 */
            x86_sse_66(0x69u, X86_XMM2, X86_XMM3); /* punpckhwd: lanes 4-7 */
            x86_sse_66(0x6Fu, X86_XMM3, X86_XMM2); /* the high products */
            x86_sse_66(0x6Fu, X86_XMM2, X86_XMM4); /* the low ones */
        } else {
            x86_sse_66(0xEFu, X86_XMM5, X86_XMM5); /* zero */
            vop_widen8(X86_XMM2, X86_XMM0, false, sign_a);
            vop_widen8(X86_XMM3, X86_XMM0, true, sign_a);
            vop_widen8(X86_XMM4, X86_XMM1, false, sign_b);
            x86_sse_66(0xD5u, X86_XMM2, X86_XMM4); /* pmullw */
            vop_widen8(X86_XMM4, X86_XMM1, true, sign_b);
            x86_sse_66(0xD5u, X86_XMM3, X86_XMM4);
        }
        /* xmm2: the products for vd + 2r, xmm3 for vd + 2r + 1 */
        const uint8_t add = (sew == 1u) ? 0xFEu : 0xFDu; /* paddd / paddw */

        x86_movdqu_ld_cpu(X86_XMM4, t->vreg_offset(vd + 2u * r));
        x86_sse_66(add, X86_XMM2, X86_XMM4);
        vop_keep_store(t, vd + 2u * r, 2u * r, X86_XMM2, X86_XMM4, X86_XMM0, mreg,
                       sew + 1u);
        x86_movdqu_ld_cpu(X86_XMM4, t->vreg_offset(vd + 2u * r + 1u));
        x86_sse_66(add, X86_XMM3, X86_XMM4);
        vop_keep_store(t, vd + 2u * r + 1u, 2u * r + 1u, X86_XMM3, X86_XMM4,
                       X86_XMM0, mreg, sew + 1u);
    }
}

/* Per-lane constants: 1, and the unsigned maximum, by width. */

/*
 * One source register of a narrowing operation, in xmm `x`: shifted by
 * the count in xmm6, and for a clip rounded up -- ((x << 1) >> sh) & 1,
 * the bit shifted out last, and 0 for a shift of 0 -- with xmm2 for the
 * rounding bit and xmm7 holding the lanes' 1.
 */
static void vop_narrow_shift(uint32_t op, uint32_t sew, int x, uint32_t rm)
{
    /* sew is d's: the source lanes are 32 bits (sew 1) or 16 (sew 0) */
    const uint8_t grp = (sew == 1u) ? 0x72u : 0x71u; /* psXd / psXw imm */
    const uint8_t srl = (sew == 1u) ? 0xD2u : 0xD1u; /* by xmm */
    const uint8_t sra = (sew == 1u) ? 0xE2u : 0xE1u;
    const uint8_t sll = (sew == 1u) ? 0xF2u : 0xF1u;
    const uint8_t add = (sew == 1u) ? 0xFEu : 0xFDu;
    const bool sign = op == EMU_IR_V_NSRA || op == EMU_IR_V_NCLIP;
    const bool clip = op == EMU_IR_V_NCLIP || op == EMU_IR_V_NCLIPU;

    const uint8_t cmpeq = (sew == 1u) ? 0x76u : 0x75u;

    if (clip && (rm == EMU_IR_RM_RNU || rm == EMU_IR_RM_RNE)) {
        x86_sse_66(0x6Fu, X86_XMM2, x);
        x86_sse_shift_imm(grp, 6u, X86_XMM2, 1u); /* << 1 */
        x86_sse_66(srl, X86_XMM2, X86_XMM6);
        x86_sse_66(0xDBu, X86_XMM2, X86_XMM7); /* & 1: v[d-1] */
    }
    if (clip && (rm == EMU_IR_RM_RNE || rm == EMU_IR_RM_ROD)) {
        /*
         * xmm4 = 1 where the bits below -- v[d-2:0] for rne, v[d-1:0] for
         * rod -- are not all 0: esi's mask of d bits, by lane.
         */
        x86_movd_to_xmm(X86_XMM4, X86_ESI);
        x86_pshufd(X86_XMM4, X86_XMM4, 0x00u);
        if (rm == EMU_IR_RM_RNE) {
            x86_sse_shift_imm(grp, 2u, X86_XMM4, 1u); /* d - 1 bits */
        }
        x86_sse_66(0xDBu, X86_XMM4, x);
        x86_pxor(X86_XMM5, X86_XMM5);
        x86_sse_66(cmpeq, X86_XMM4, X86_XMM5);
        x86_sse_66(0xDFu, X86_XMM4, X86_XMM7); /* pandn: 1 where not 0 */
    }
    (void)sll;
    x86_sse_66(sign ? sra : srl, x, X86_XMM6);
    if (clip && rm == EMU_IR_RM_RNU) {
        x86_sse_66(add, x, X86_XMM2);
    } else if (clip && rm == EMU_IR_RM_RNE) {
        /* v[d-1] and (below or v[d]), v[d] being the shifted bit 0 */
        x86_sse_66(0x6Fu, X86_XMM5, x);
        x86_sse_66(0xDBu, X86_XMM5, X86_XMM7);
        x86_sse_66(0xEBu, X86_XMM4, X86_XMM5);
        x86_sse_66(0xDBu, X86_XMM2, X86_XMM4);
        x86_sse_66(add, x, X86_XMM2);
    } else if (clip && rm == EMU_IR_RM_ROD) {
        /* jam: v[d] set already, or set by the OR -- either way odd */
        x86_sse_66(0xEBu, x, X86_XMM4);
    }
}

/*
 * eq = all ones in each lane of x that narrows exactly, into `eq`: a
 * signed value against its low half sign-extended back, an unsigned one
 * against its clamp to d's maximum (xmm7 then holds the maximum).
 */
static void vop_narrow_exact(uint32_t op, uint32_t sew, int x, int eq)
{
    const uint8_t grp = (sew == 1u) ? 0x72u : 0x71u;
    const uint8_t cmp = (sew == 1u) ? 0x76u : 0x75u; /* pcmpeqd / w */

    x86_sse_66(0x6Fu, eq, x);
    if (op == EMU_IR_V_NCLIP) {
        const uint8_t half = (sew == 1u) ? 16u : 8u;

        x86_sse_shift_imm(grp, 6u, eq, half); /* << half */
        x86_sse_shift_imm(grp, 4u, eq, half); /* >> half, arithmetic */
    } else {
        x86_sse_0f38((sew == 1u) ? 0x3Bu : 0x3Au, eq, X86_XMM7); /* pminu */
    }
    x86_sse_66(cmp, eq, x);
}

/*
 * Whether any bit of `r` is set, as 0 or 1 in `r`: the top bit of
 * r | -r, which is set for every non-zero 32-bit value. `tmp` is lost.
 */
static void nonzero01(int r, int tmp)
{
    x86_mov_rr(tmp, r);
    x86_unary(X86_NEG, tmp);
    x86_alu_rr(X86_OR, r, tmp);
    x86_shift_imm(r, X86_SHR, 31u);
}

/*
 * The .wv form's shift, which SSE has no per-lane count for: each of xmm
 * x's wide lanes in turn, built in eax -- s2's element at `o2`, extended
 * as the operation reads it -- shifted by its own count, vs1's element at
 * d's width (`o1`, from element k0), modulo 2 * SEW, and for a clip
 * rounded as vop_narrow_shift does it, then inserted by PINSRD or
 * PINSRW. Every lane is written, so x need not be loaded first; what
 * follows is the .wx form's, unchanged. The round bit, v[c-1], is
 * ((v << 1) >> c) & 1 in r8, 0 for a count of 0; r9 the bits below it
 * (rne) or below c (rod), from (1 << c) - 1; ecx the count, edx, which
 * holds vl, untouched.
 */
static void vop_narrow_shift_elems(uint32_t op, uint32_t sew, uint32_t rm, int x,
                                   uint32_t o2, uint32_t o1, uint32_t k0)
{
    const uint32_t wide = 2u << sew; /* a source lane's bytes */
    const bool sign = op == EMU_IR_V_NSRA || op == EMU_IR_V_NCLIP;
    const bool clip = op == EMU_IR_V_NCLIP || op == EMU_IR_V_NCLIPU;

    for (uint32_t k = 0; k < 16u / wide; k++) {
        if (sew == 1u) {
            x86_ld_cpu(T0, o2 + 4u * k);
        } else {
            x86_movzx_cpu(T0, o2 + 2u * k, true);
            if (sign) {
                x86_movsx16(T0, T0);
            }
        }
        x86_movzx_cpu(T1, o1 + (1u << sew) * (k0 + k), sew == 1u);
        x86_alu_imm32(X86_X_AND, T1, (16u << sew) - 1u); /* mod 2 * SEW */
        if (clip && rm != EMU_IR_RM_RDN) {
            x86_mov_rr(X86_R8, T0);
            x86_alu_rr(X86_ADD, X86_R8, X86_R8); /* << 1 */
            x86_shift_cl(X86_R8, X86_SHR);
            x86_alu_imm32(X86_X_AND, X86_R8, 1u);
        }
        if (clip && (rm == EMU_IR_RM_RNE || rm == EMU_IR_RM_ROD)) {
            x86_mov_imm32(X86_R9, 1u);
            x86_shift_cl(X86_R9, X86_SHL);
            x86_alu_imm32(X86_X_SUB, X86_R9, 1u);
            if (rm == EMU_IR_RM_RNE) {
                x86_shift_imm(X86_R9, X86_SHR, 1u); /* below v[c-1] */
            }
            x86_alu_rr(X86_AND, X86_R9, T0);
            nonzero01(X86_R9, X86_R10);
        }
        x86_shift_cl(T0, sign ? X86_SAR : X86_SHR);
        if (clip && rm == EMU_IR_RM_RNU) {
            x86_alu_rr(X86_ADD, T0, X86_R8);
        } else if (clip && rm == EMU_IR_RM_RNE) {
            /* v[c-1] and (below or v[c]), v[c] the result's bit 0 */
            x86_mov_rr(X86_R10, T0);
            x86_alu_imm32(X86_X_AND, X86_R10, 1u);
            x86_alu_rr(X86_OR, X86_R9, X86_R10);
            x86_alu_rr(X86_AND, X86_R8, X86_R9);
            x86_alu_rr(X86_ADD, T0, X86_R8);
        } else if (clip && rm == EMU_IR_RM_ROD) {
            x86_alu_rr(X86_OR, T0, X86_R9); /* jam */
        }
        x86_pinsr(wide, x, T0, (uint8_t)k);
    }
}

/*
 * The narrowing operations, a register of vd at a time from s2's two:
 * each shifted (and for a clip rounded) as wide lanes, then packed --
 * PACKSS for the signed clip, which saturates as it should; the unsigned
 * one clamped first and packed by PACKUS, exactly; a plain shift's low
 * halves sign-extended first so PACKSS cannot saturate. A clip's
 * saturated lanes are those that did not narrow exactly, packed to d's
 * lanes, kept to the active ones by the tail mask and gathered by
 * PMOVMSKB into ecx: non-zero at the end sets the saturation word.
 */
static void lower_vop_narrow(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const uint32_t op = EMU_IR_VOP_OP(in->aux);
    const uint32_t sew = EMU_IR_VOP_SEW(in->aux);
    const bool vx = EMU_IR_VOP_VX(in->aux);
    const uint32_t nregs = EMU_IR_VOP_NREGS(in->imm);
    const uint32_t vd = EMU_IR_VOP_VD(in->imm);
    const uint32_t vs2 = EMU_IR_VOP_VS2(in->imm);
    const uint32_t vs1 = EMU_IR_VOP_VS1(in->imm);
    const bool clip = op == EMU_IR_V_NCLIP || op == EMU_IR_V_NCLIPU;
    const uint8_t packs = (sew == 1u) ? 0x6Bu : 0x63u; /* packssdw / packsswb */
    const uint32_t rm = EMU_IR_VOP_RM(in->imm);

    ld_operand(T2, in->b);
    if (sew != 0u) {
        x86_shift_imm(T2, X86_SHL, sew); /* vl in d's bytes */
    }
    if (vx) {
        ld_operand(T0, in->a);
        x86_alu_imm32(4u, T0, (16u << sew) - 1u); /* the count, mod 2 * SEW */
        x86_movd_to_xmm(X86_XMM6, T0);
    }
    if (vx && clip && (rm == EMU_IR_RM_RNE || rm == EMU_IR_RM_ROD)) {
        /* esi = (1 << count) - 1, in each 16-bit half for 16-bit lanes */
        x86_mov_rr(X86_ECX, T0);
        x86_mov_imm32(X86_ESI, 1u);
        x86_shift_cl(X86_ESI, X86_SHL);
        x86_alu_imm32(X86_X_SUB, X86_ESI, 1u);
        if (sew == 0u) {
            x86_imul_imm32(X86_ESI, 0x00010001u);
        }
    }
    if (clip) {
        /* the saturated lanes, gathered: in edi, as .wv's lanes need ecx */
        x86_mov_imm32(X86_EDI, 0u);
    }
    for (uint32_t r = 0; r < nregs; r++) {
        if (vx) {
            x86_movdqu_ld_cpu(X86_XMM0, t->vreg_offset(vs2 + 2u * r));
            x86_movdqu_ld_cpu(X86_XMM1, t->vreg_offset(vs2 + 2u * r + 1u));
            if (clip) {
                vop_const(X86_XMM7, (sew == 1u) ? k_vop_one32 : k_vop_one16);
            }
            vop_narrow_shift(op, sew, X86_XMM0, rm);
            vop_narrow_shift(op, sew, X86_XMM1, rm);
        } else {
            const uint32_t half = 8u >> sew; /* wide lanes an xmm holds */

            vop_narrow_shift_elems(op, sew, rm, X86_XMM0, t->vreg_offset(vs2 + 2u * r),
                                   t->vreg_offset(vs1 + r), 0u);
            vop_narrow_shift_elems(op, sew, rm, X86_XMM1,
                                   t->vreg_offset(vs2 + 2u * r + 1u),
                                   t->vreg_offset(vs1 + r), half);
        }
        if (clip) {
            if (op == EMU_IR_V_NCLIPU) {
                vop_const(X86_XMM7, (sew == 1u) ? k_vop_max16 : k_vop_max8);
            }
            vop_narrow_exact(op, sew, X86_XMM0, X86_XMM4);
            vop_narrow_exact(op, sew, X86_XMM1, X86_XMM5);
            x86_sse_66(packs, X86_XMM4, X86_XMM5); /* exact, by d's lane */
        }
        if (op == EMU_IR_V_NCLIPU) {
            const uint8_t minu = (sew == 1u) ? 0x3Bu : 0x3Au;

            x86_sse_0f38(minu, X86_XMM0, X86_XMM7);
            x86_sse_0f38(minu, X86_XMM1, X86_XMM7);
            if (sew == 1u) {
                x86_sse_0f38(0x2Bu, X86_XMM0, X86_XMM1); /* packusdw */
            } else {
                x86_sse_66(0x67u, X86_XMM0, X86_XMM1); /* packuswb */
            }
        } else {
            if (op != EMU_IR_V_NCLIP) {
                const uint8_t grp = (sew == 1u) ? 0x72u : 0x71u;
                const uint8_t half = (sew == 1u) ? 16u : 8u;

                x86_sse_shift_imm(grp, 6u, X86_XMM0, half);
                x86_sse_shift_imm(grp, 4u, X86_XMM0, half);
                x86_sse_shift_imm(grp, 6u, X86_XMM1, half);
                x86_sse_shift_imm(grp, 4u, X86_XMM1, half);
            }
            x86_sse_66(packs, X86_XMM0, X86_XMM1);
        }
        /*
         * The mask of d's register r -- under a mask register, only its
         * set elements: xmm5 and xmm7 are dead here -- then the keep and
         * the store. A masked-off clip element cannot set vxsat.
         */
        if (in->op == (uint8_t)EMU_IR_VOPM) {
            vop_elem_mask(t, EMU_IR_VOP_MREG(in->imm), sew, r);
        }
        x86_mov_imm64(T0, (uint64_t)(uintptr_t)(k_vop_window + 128u + 16u * r));
        x86_sub64_rr(T0, T2);
        x86_movdqu_ld_reg(X86_XMM3, T0);
        if (in->op == (uint8_t)EMU_IR_VOPM) {
            x86_sse_66(0xDBu, X86_XMM3, X86_XMM5);
        }
        if (clip) {
            x86_sse_66(0xDFu, X86_XMM4, X86_XMM3); /* pandn: inexact & active */
            x86_pmovmskb(X86_EAX, X86_XMM4);
            x86_alu_rr(X86_OR, X86_EDI, X86_EAX);
        }
        x86_movdqu_ld_cpu(X86_XMM2, t->vreg_offset(vd + r));
        x86_sse_66(0xDBu, X86_XMM0, X86_XMM3);
        x86_sse_66(0xDFu, X86_XMM3, X86_XMM2);
        x86_sse_66(0xEBu, X86_XMM0, X86_XMM3);
        x86_movdqu_st_cpu(t->vreg_offset(vd + r), X86_XMM0);
    }
    if (clip) {
        x86_alu_rr(X86_TEST, X86_EDI, X86_EDI);
        uint8_t *const none = x86_jcc8(X86_CC_E);

        x86_st_cpu_imm32(t->vsat_offset, 1u);
        (void)x86_patch_rel8(none, emu_jit_here());
    }
}

/*
 * EMU_IR_VOP, a register of the group at a time: vs2 into xmm0, the
 * second operand in xmm1 (vs1's register, or the scalar in every lane --
 * a shift's count in its low quadword), the operation into xmm0, then
 * vd's old bytes kept past vl through the window's mask in xmm3:
 * (new & mask) | (old & ~mask), stored. vl's bytes stay in edx for the
 * whole group. RSUB works in xmm4 so the scalar survives to the next
 * register.
 */
static void lower_vop(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const uint32_t op = EMU_IR_VOP_OP(in->aux);
    const uint32_t sew = EMU_IR_VOP_SEW(in->aux);
    const bool vx = EMU_IR_VOP_VX(in->aux);
    const uint32_t nregs = EMU_IR_VOP_NREGS(in->imm);
    const uint32_t vd = EMU_IR_VOP_VD(in->imm);
    const uint32_t vs2 = EMU_IR_VOP_VS2(in->imm);
    const uint32_t vs1 = EMU_IR_VOP_VS1(in->imm);
    const bool shift =
        op == EMU_IR_V_SLL || op == EMU_IR_V_SRL || op == EMU_IR_V_SRA;
    const uint32_t code = vop_opcode(op, sew);
    const bool masked = in->op == (uint8_t)EMU_IR_VOPM;

    if (EMU_IR_V_IS_WIDE(op)) {
        lower_vop_wide(in, t);
        return;
    }
    if (EMU_IR_V_IS_NARROW(op)) {
        lower_vop_narrow(in, t);
        return;
    }
    ld_operand(T2, in->b);
    if (sew != 0u) {
        x86_shift_imm(T2, X86_SHL, sew); /* vl in bytes */
    }
    if (vx) {
        ld_operand(T0, in->a);
        if (shift) {
            x86_alu_imm32(4u, T0, (8u << sew) - 1u); /* and: the count */
            if (sew == 0u && op == EMU_IR_V_SRA) {
                x86_alu_imm32(0u, T0, 8u); /* add: vop_shift8's words */
            }
            x86_movd_to_xmm(X86_XMM1, T0);
            if (sew == 0u && op != EMU_IR_V_SRA) {
                /* xmm6 = 0xFF >> c a byte, for vop_shift8 */
                x86_sse_66(0x75u, X86_XMM6, X86_XMM6);      /* pcmpeqw */
                x86_sse_shift_imm(0x71u, 2u, X86_XMM6, 8u); /* psrlw */
                x86_sse_66(0xD1u, X86_XMM6, X86_XMM1);      /* psrlw by c */
                x86_sse_66(0x67u, X86_XMM6, X86_XMM6);      /* packuswb */
            }
        } else {
            if (sew == 0u) {
                x86_alu_imm32(4u, T0, 0xFFu);
                x86_imul_imm32(T0, 0x01010101u);
            } else if (sew == 1u) {
                x86_alu_imm32(4u, T0, 0xFFFFu);
                x86_imul_imm32(T0, 0x00010001u);
            }
            x86_movd_to_xmm(X86_XMM1, T0);
            x86_pshufd(X86_XMM1, X86_XMM1, 0x00u);
        }
    }
    for (uint32_t r = 0; r < nregs; r++) {
        const uint32_t od = t->vreg_offset(vd + r);

        /* vd as it was: the multiply-adds read it, and the tail keeps it */
        x86_movdqu_ld_cpu(X86_XMM2, od);
        if (!vx && op != EMU_IR_V_ID) {
            x86_movdqu_ld_cpu(X86_XMM1, t->vreg_offset(vs1 + r));
        }
        if (masked) {
            vop_elem_mask(t, EMU_IR_VOP_MREG(in->imm), sew, r);
        }
        if (op == EMU_IR_V_MERGE) {
            /* s1 where the bit is set, s2 where not */
            x86_movdqu_ld_cpu(X86_XMM0, t->vreg_offset(vs2 + r));
            x86_sse_66(0x6Fu, X86_XMM4, X86_XMM5);
            x86_sse_66(0xDBu, X86_XMM4, X86_XMM1); /* pand: s1 & m */
            x86_sse_66(0xDFu, X86_XMM5, X86_XMM0); /* pandn: s2 & ~m */
            x86_sse_66(0xEBu, X86_XMM4, X86_XMM5);
            x86_sse_66(0x6Fu, X86_XMM0, X86_XMM4);
        } else if (op == EMU_IR_V_MV) {
            x86_sse_66(0x6Fu, X86_XMM0, X86_XMM1); /* movdqa */
        } else if (op == EMU_IR_V_ID) {
            const uint8_t *const ids = (sew == 0u)   ? k_vid8
                                       : (sew == 1u) ? (const uint8_t *)k_vid16
                                                     : (const uint8_t *)k_vid32;

            x86_mov_imm64(T0, (uint64_t)(uintptr_t)(ids + 16u * r));
            x86_movdqu_ld_reg(X86_XMM0, T0);
        } else if (shift && !vx) {
            vop_shift_elems(op, sew, t->vreg_offset(vs2 + r), t->vreg_offset(vs1 + r));
        } else if (shift && sew == 0u) {
            x86_movdqu_ld_cpu(X86_XMM0, t->vreg_offset(vs2 + r));
            vop_shift8(op);
        } else {
            x86_movdqu_ld_cpu(X86_XMM0, t->vreg_offset(vs2 + r));
            if (op == EMU_IR_V_RSUB) {
                x86_sse_66(0x6Fu, X86_XMM4, X86_XMM1);
                vop_apply(code, X86_XMM4, X86_XMM0);
                x86_sse_66(0x6Fu, X86_XMM0, X86_XMM4);
            } else if (op >= EMU_IR_V_AADDU) {
                vop_special(op, sew, EMU_IR_VOP_RM(in->imm));
            } else {
                vop_apply(code, X86_XMM0, X86_XMM1);
            }
        }
        /* The mask of this register's first (vl bytes - 16r) bytes. */
        x86_mov_imm64(T0, (uint64_t)(uintptr_t)(k_vop_window + 128u + 16u * r));
        x86_sub64_rr(T0, T2);
        x86_movdqu_ld_reg(X86_XMM3, T0);
        if (masked && op != EMU_IR_V_MERGE) {
            x86_sse_66(0xDBu, X86_XMM3, X86_XMM5); /* and only the set bits */
        }
        x86_sse_66(0xDBu, X86_XMM0, X86_XMM3); /* pand */
        x86_sse_66(0xDFu, X86_XMM3, X86_XMM2); /* pandn: old & ~mask */
        x86_sse_66(0xEBu, X86_XMM0, X86_XMM3); /* por */
        x86_movdqu_st_cpu(od, X86_XMM0);
    }
}

/*
 * EMU_IR_VMEM. The inline copy when the block has a RAM window that can
 * hold the group: vl's bytes against the group's, the address's offset
 * in the window against its size less the group's -- one unsigned
 * compare for both ends -- and for a store the reservation guard; then
 * 16 bytes at a time between [rax] and the registers. A vl short of the
 * group but not 0 -- the last trip of a strip-mined loop -- is the
 * strided access's element loop with the element's size for its stride,
 * when its bytes lie in the window. Anything else falls through to the
 * helper, called as EMU_IR_HELPER_TRAP's are: rdi the cpu, then c, the
 * address and vl.
 */
static void emit_vmem_loop(uint32_t eew, bool store, uint32_t voff);

static void lower_vmem(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const uint32_t bytes = EMU_IR_VMEM_BYTES(in->imm);
    const uint32_t eew = EMU_IR_VMEM_EEW(in->imm);
    const bool store = EMU_IR_VMEM_STORE(in->imm);
    const uint32_t vd = EMU_IR_VMEM_VD(in->imm);
    const bool masked = EMU_IR_VMEM_MASKED(in->imm);
    uint8_t *slow[7];
    uint32_t ns = 0u;
    uint8_t *done = NULL;
    uint8_t *done_part = NULL;

    if (g_has_fast && g_fast.size >= bytes) {
        ld_operand(T2, in->b);
        if (eew != 0u) {
            x86_shift_imm(T2, X86_SHL, eew);
        }
        /*
         * Under a mask there is no whole group to copy: every length is
         * the out-of-line path below, its call another function's.
         */
        uint8_t *part = NULL;

        if (!masked) {
            x86_alu_imm32(7u, T2, bytes); /* cmp: the whole group? */
            part = x86_jcc32(X86_CC_NE);

            ld_operand(T1, in->a);
            x86_mov_rr(T2, T1);
            x86_alu_imm32(5u, T2, g_fast.base); /* sub: the offset */
            x86_alu_imm32(7u, T2, g_fast.size - bytes);
            slow[ns++] = x86_jcc32(X86_CC_A);
            if (store && g_fast.store_guard_offset != EMU_IR_NO_GUARD) {
                x86_cmp8_cpu_imm(g_fast.store_guard_offset, 0u);
                slow[ns++] = x86_jcc32(X86_CC_NE);
            }
            x86_mov_imm64(T0, (uint64_t)(uintptr_t)g_fast.host);
            x86_add64_rr(T0, T2);
            /* A fractional group, 2 to 8 bytes: by the word, or a halfword. */
            for (uint32_t k = 0; bytes < EMU_IR_VREG_BYTES && k < bytes; k += 4u) {
                const uint32_t sz = (bytes == 2u) ? 2u : 4u;

                x86_mov_imm32(X86_EDI, k);
                x86_mov_imm32(X86_ESI, t->vreg_offset(vd) + k);
                if (store) {
                    (void)x86_ld_idx(X86_R8, X86_CPU, X86_ESI, sz, false);
                    (void)x86_st_idx(X86_R8, T0, X86_EDI, sz);
                } else {
                    (void)x86_ld_idx(X86_R8, T0, X86_EDI, sz, false);
                    (void)x86_st_idx(X86_R8, X86_CPU, X86_ESI, sz);
                }
            }
            for (uint32_t r = 0; r < bytes / EMU_IR_VREG_BYTES; r++) {
                const uint32_t off = t->vreg_offset(vd + r);

                if (store) {
                    x86_movdqu_ld_cpu(X86_XMM0, off);
                    x86_movdqu_store(T0, (uint8_t)(16u * r), X86_XMM0);
                } else {
                    x86_movdqu_load(X86_XMM0, T0, (uint8_t)(16u * r));
                    x86_movdqu_st_cpu(off, X86_XMM0);
                }
            }
            done = x86_jmp32();
        }

        /*
         * Part of the group, if vl is not 0 and its bytes lie in the
         * window: memcpy, out of line. edx is vl's bytes here, and
         * memcpy's third argument already.
         */
        if (part != NULL) {
            x86_patch_rel32(part, emu_jit_here());
        }
        x86_alu_rr(X86_TEST, T2, T2);
        slow[ns++] = x86_jcc32(X86_CC_E); /* vl 0: the helper's */
        ld_operand(T1, in->a);
        x86_alu_imm32(X86_X_SUB, T1, g_fast.base);
        x86_alu_imm32(X86_X_CMP, T1, g_fast.size);
        slow[ns++] = x86_jcc32(X86_CC_A); /* starting outside */
        x86_mov_rr(T0, T1);
        x86_alu_rr(X86_ADD, T0, T2);
        x86_alu_imm32(X86_X_CMP, T0, g_fast.size);
        slow[ns++] = x86_jcc32(X86_CC_A); /* ending outside */
        if (store && g_fast.store_guard_offset != EMU_IR_NO_GUARD) {
            x86_cmp8_cpu_imm(g_fast.store_guard_offset, 0u);
            slow[ns++] = x86_jcc32(X86_CC_NE);
        }
        {
            /* memcpy(rdi, rsi, rdx): RAM and the registers, by direction */
            const int ram = store ? X86_EDI : X86_ESI;
            const int reg = store ? X86_ESI : X86_EDI;

            x86_mov_imm64(ram, (uint64_t)(uintptr_t)g_fast.host);
            x86_add64_rr(ram, T1);
            x86_mov_imm64(reg, t->vreg_offset(vd));
            x86_add64_rr(reg, X86_CPU);
            if (masked) { /* and rcx the mask */
                x86_mov_imm64(X86_ECX, t->vreg_offset(EMU_IR_VMEM_MREG(in->imm)));
                x86_add64_rr(X86_ECX, X86_CPU);
            }
            x86_mov_imm64(X86_EAX, masked ? (uint64_t)(uintptr_t)emu_ir_vmem_masked[eew]
                                          : (uint64_t)(uintptr_t)memcpy);
            x86_call_rax();
        }
        done_part = x86_jmp32();
        for (uint32_t i = 0; i < ns; i++) {
            x86_patch_rel32(slow[i], emu_jit_here());
        }
    }
    ld_operand(X86_ECX, in->b);
    ld_operand(X86_EDX, in->a);
    ld_operand(X86_ESI, in->c);
    emu_jit_emit8(0x48);
    emu_jit_emit8(0x89);
    emu_jit_emit8(0xDF); /* mov rdi, rbx */
    x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)t->helpers[in->aux]);
    x86_call_rax();
    x86_alu_rr(X86_TEST, X86_EAX, X86_EAX);
    note_exit(x86_jcc32(X86_CC_NE));
    if (done != NULL) {
        x86_patch_rel32(done, emu_jit_here());
    }
    if (done_part != NULL) {
        x86_patch_rel32(done_part, emu_jit_here());
    }
}

/* The signed maximum and minimum of a lane, by width: MIN's and MAX's
 * identities. */
static const uint8_t k_vred_smax[3][16] = {
    {0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F,
     0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F},
    {0xFF, 0x7F, 0xFF, 0x7F, 0xFF, 0x7F, 0xFF, 0x7F,
     0xFF, 0x7F, 0xFF, 0x7F, 0xFF, 0x7F, 0xFF, 0x7F},
    {0xFF, 0xFF, 0xFF, 0x7F, 0xFF, 0xFF, 0xFF, 0x7F,
     0xFF, 0xFF, 0xFF, 0x7F, 0xFF, 0xFF, 0xFF, 0x7F},
};
static const uint8_t k_vred_smin[3][16] = {
    {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
     0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80},
    {0x00, 0x80, 0x00, 0x80, 0x00, 0x80, 0x00, 0x80,
     0x00, 0x80, 0x00, 0x80, 0x00, 0x80, 0x00, 0x80},
    {0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x80,
     0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x80},
};

/*
 * EMU_IR_VRED. A register of vs2's group at a time into xmm0, its
 * inactive elements -- past vl, or with their mask bit clear -- replaced
 * by the operation's identity in xmm2 (for a widening sum, by 0, before
 * each half is extended), and combined into the accumulator xmm6 lane by
 * lane; then the lanes folded into lane 0 by shifting the register right
 * by half, a quarter, ... of itself; then vs1's element 0; then lane 0
 * written into vd past the window's mask of the result's bytes -- unless
 * vl is 0, which writes nothing. Every source is read before vd is.
 */
static void lower_vred(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const uint32_t rop = EMU_IR_VRED_OP(in->aux);
    const uint32_t sew = EMU_IR_VRED_SEW(in->aux);
    const bool masked = EMU_IR_VRED_MASKED(in->aux);
    const bool wide = EMU_IR_R_IS_WIDE(rop);
    const uint32_t rsew = wide ? sew + 1u : sew; /* the result's width */
    const uint32_t nregs = EMU_IR_VOP_NREGS(in->imm);
    const uint32_t vd = EMU_IR_VOP_VD(in->imm);
    const uint32_t vs2 = EMU_IR_VOP_VS2(in->imm);
    const uint32_t vs1 = EMU_IR_VOP_VS1(in->imm);
    const uint32_t code = vop_opcode(wide ? EMU_IR_V_ADD : k_vred_vop[rop], rsew);

    ld_operand(T2, in->b);
    if (sew != 0u) {
        x86_shift_imm(T2, X86_SHL, sew); /* vl in bytes */
    }
    if (wide) {
        x86_pxor(X86_XMM6, X86_XMM6);
    } else {
        switch (rop) {
        case EMU_IR_R_AND:
        case EMU_IR_R_MINU:
            x86_sse_66(0x74u, X86_XMM2, X86_XMM2); /* pcmpeqb: all ones */
            break;
        case EMU_IR_R_MIN:
            x86_mov_imm64(T0, (uint64_t)(uintptr_t)k_vred_smax[sew]);
            x86_movdqu_ld_reg(X86_XMM2, T0);
            break;
        case EMU_IR_R_MAX:
            x86_mov_imm64(T0, (uint64_t)(uintptr_t)k_vred_smin[sew]);
            x86_movdqu_ld_reg(X86_XMM2, T0);
            break;
        default: /* the sum, OR, XOR, the unsigned maximum */
            x86_pxor(X86_XMM2, X86_XMM2);
            break;
        }
        x86_sse_66(0x6Fu, X86_XMM6, X86_XMM2); /* movdqa */
    }
    for (uint32_t r = 0; r < nregs; r++) {
        x86_movdqu_ld_cpu(X86_XMM0, t->vreg_offset(vs2 + r));
        /* The mask of this register's first (vl bytes - 16r) bytes. */
        x86_mov_imm64(T0, (uint64_t)(uintptr_t)(k_vop_window + 128u + 16u * r));
        x86_sub64_rr(T0, T2);
        x86_movdqu_ld_reg(X86_XMM3, T0);
        if (masked) {
            vop_elem_mask(t, EMU_IR_VOP_MREG(in->imm), sew, r);
            x86_sse_66(0xDBu, X86_XMM3, X86_XMM5); /* pand */
        }
        x86_sse_66(0xDBu, X86_XMM0, X86_XMM3); /* pand: the active */
        if (!wide) {
            x86_sse_66(0xDFu, X86_XMM3, X86_XMM2); /* pandn: identity */
            x86_sse_66(0xEBu, X86_XMM0, X86_XMM3); /* por */
            vop_apply(code, X86_XMM6, X86_XMM0);
            continue;
        }
        /* Each half extended to twice the width, then both added. */
        x86_sse_66(0x6Fu, X86_XMM1, X86_XMM0);
        if (rop == EMU_IR_R_WSUMU) {
            x86_pxor(X86_XMM4, X86_XMM4);
            x86_sse_66((sew == 0u) ? 0x60u : 0x61u, X86_XMM0, X86_XMM4);
            x86_sse_66((sew == 0u) ? 0x68u : 0x69u, X86_XMM1, X86_XMM4);
        } else {
            x86_sse_66((sew == 0u) ? 0x60u : 0x61u, X86_XMM0, X86_XMM0);
            x86_sse_66((sew == 0u) ? 0x68u : 0x69u, X86_XMM1, X86_XMM1);
            /* psraw 8 or psrad 16: the high copy's sign */
            x86_sse_shift_imm((sew == 0u) ? 0x71u : 0x72u, 4u, X86_XMM0,
                              (uint8_t)(8u << sew));
            x86_sse_shift_imm((sew == 0u) ? 0x71u : 0x72u, 4u, X86_XMM1,
                              (uint8_t)(8u << sew));
        }
        vop_apply(code, X86_XMM6, X86_XMM0);
        vop_apply(code, X86_XMM6, X86_XMM1);
    }
    /* The lanes into lane 0: psrldq by 8, 4, ... down to the width. */
    for (uint32_t step = 8u; step >= (1u << rsew); step >>= 1) {
        x86_sse_66(0x6Fu, X86_XMM4, X86_XMM6);
        x86_sse_shift_imm(0x73u, 3u, X86_XMM4, (uint8_t)step);
        vop_apply(code, X86_XMM6, X86_XMM4);
    }
    x86_movdqu_ld_cpu(X86_XMM1, t->vreg_offset(vs1));
    vop_apply(code, X86_XMM6, X86_XMM1);

    x86_alu_rr(X86_TEST, T2, T2);
    uint8_t *const none = x86_jcc32(X86_CC_E); /* vl 0: vd as it was */

    x86_movdqu_ld_cpu(X86_XMM2, t->vreg_offset(vd));
    x86_mov_imm64(T0, (uint64_t)(uintptr_t)(k_vop_window + 128u - (1u << rsew)));
    x86_movdqu_ld_reg(X86_XMM3, T0);
    x86_sse_66(0xDBu, X86_XMM6, X86_XMM3); /* pand */
    x86_sse_66(0xDFu, X86_XMM3, X86_XMM2); /* pandn: the rest of vd */
    x86_sse_66(0xEBu, X86_XMM6, X86_XMM3); /* por */
    x86_movdqu_st_cpu(t->vreg_offset(vd), X86_XMM6);
    x86_patch_rel32(none, emu_jit_here());
}

/*
 * The end of a register's compare, lower_vcmp's and lower_vfcmp's: xmm0
 * the lanes' answers and xmm3 the lanes it may write, into vd's bits as
 * lower_vcmp says. eax and ecx gone.
 */
static void vcmp_put(const emu_ir_insn_t *in, const emu_ir_target_t *t,
                     uint32_t sew, uint32_t r)
{
    const uint32_t nregs = EMU_IR_VOP_NREGS(in->imm);
    const uint32_t per = EMU_IR_VREG_BYTES >> sew; /* bits a register */
    const uint32_t pos = (per * r) & 31u;

    x86_sse_66(0xDBu, X86_XMM0, X86_XMM3);
    if (sew == 2u) {
        x86_sse_66(0x6Bu, X86_XMM0, X86_XMM0); /* packssdw */
        x86_sse_66(0x6Bu, X86_XMM3, X86_XMM3);
    }
    if (sew != 0u) {
        x86_sse_66(0x63u, X86_XMM0, X86_XMM0); /* packsswb */
        x86_sse_66(0x63u, X86_XMM3, X86_XMM3);
    }
    x86_pmovmskb(T0, X86_XMM0);
    x86_pmovmskb(T1, X86_XMM3);
    if (sew != 0u) {
        x86_alu_imm32(4u, T0, (1u << per) - 1u); /* and: one copy */
        x86_alu_imm32(4u, T1, (1u << per) - 1u);
    }
    if (pos != 0u) {
        x86_shift_imm(T0, X86_SHL, pos);
        x86_shift_imm(T1, X86_SHL, pos);
    }
    x86_alu_rr(X86_OR, X86_EDI, T0);
    x86_alu_rr(X86_OR, X86_ESI, T1);
    /* a word of vd complete, or the group's last */
    if (pos + per == 32u || r + 1u == nregs) {
        const uint32_t od =
            t->vreg_offset(EMU_IR_VOP_VD(in->imm)) + 4u * ((per * r) / 32u);

        x86_ld_cpu(T0, od);
        x86_unary(X86_NOT, X86_ESI);
        x86_alu_rr(X86_AND, T0, X86_ESI);
        x86_alu_rr(X86_OR, T0, X86_EDI);
        x86_st_cpu(T0, od);
        if (r + 1u != nregs) {
            x86_alu_rr(X86_XOR, X86_EDI, X86_EDI);
            x86_alu_rr(X86_XOR, X86_ESI, X86_ESI);
        }
    }
}

/*
 * EMU_IR_VCMP. A register of vs2's group at a time into xmm0, compared
 * lane by lane with vs1's register or the broadcast scalar (xmm1) into a
 * lane mask: PCMPEQ, or PCMPGT -- signed, or for an unsigned comparison
 * on both operands biased by the sign bit -- one way round or the other,
 * and inverted for NE and LE (a <= b is not a > b). The lanes it may
 * write, xmm3: below vl, from the window at the element's width, and
 * under a mask only those whose bit is set (vop_elem_mask). Both packed
 * to a byte a lane (PACKSSDW, PACKSSWB: all ones or none, which nothing
 * saturates) and read as bits by PMOVMSKB into the current word of vd,
 * edi the comparisons and esi the bits they may set; each word of vd is
 * written once its elements are read -- vd at either source's first
 * register reads them first (emu_ir.h) -- (old & ~esi) | (edi & esi).
 */
static void lower_vcmp(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const uint32_t cmp = EMU_IR_VCMP_OP(in->aux);
    const uint32_t sew = EMU_IR_VCMP_SEW(in->aux);
    const bool vx = EMU_IR_VCMP_VX(in->aux);
    const bool masked = EMU_IR_VCMP_MASKED(in->aux);
    const uint32_t nregs = EMU_IR_VOP_NREGS(in->imm);
    const uint32_t vs2 = EMU_IR_VOP_VS2(in->imm);
    const uint32_t vs1 = EMU_IR_VOP_VS1(in->imm);
    const bool unsig = cmp == EMU_IR_VC_LTU || cmp == EMU_IR_VC_LEU ||
                       cmp == EMU_IR_VC_GTU;
    const bool eq = cmp == EMU_IR_VC_EQ || cmp == EMU_IR_VC_NE;
    const bool neg = cmp == EMU_IR_VC_NE || cmp == EMU_IR_VC_LEU ||
                     cmp == EMU_IR_VC_LE;
    const bool swap = cmp == EMU_IR_VC_LTU || cmp == EMU_IR_VC_LT; /* b > a */
    const uint8_t pcmpeq = (uint8_t)(0x74u + sew);
    const uint8_t pcmpgt = (uint8_t)(0x64u + sew);

    ld_operand(T2, in->b);
    if (sew != 0u) {
        x86_shift_imm(T2, X86_SHL, sew); /* vl in bytes */
    }
    if (unsig && !eq) {
        vop_const(X86_XMM6, k_vred_smin[sew]); /* the sign bias */
    }
    if (vx) {
        ld_operand(T0, in->a);
        if (sew == 0u) {
            x86_alu_imm32(4u, T0, 0xFFu);
            x86_imul_imm32(T0, 0x01010101u);
        } else if (sew == 1u) {
            x86_alu_imm32(4u, T0, 0xFFFFu);
            x86_imul_imm32(T0, 0x00010001u);
        }
        x86_movd_to_xmm(X86_XMM1, T0);
        x86_pshufd(X86_XMM1, X86_XMM1, 0x00u);
        if (unsig && !eq) {
            x86_sse_66(0xEFu, X86_XMM1, X86_XMM6); /* pxor */
        }
    }
    x86_alu_rr(X86_XOR, X86_EDI, X86_EDI);
    x86_alu_rr(X86_XOR, X86_ESI, X86_ESI);
    for (uint32_t r = 0; r < nregs; r++) {
        x86_movdqu_ld_cpu(X86_XMM0, t->vreg_offset(vs2 + r));
        if (!vx) {
            x86_movdqu_ld_cpu(X86_XMM1, t->vreg_offset(vs1 + r));
            if (unsig && !eq) {
                x86_sse_66(0xEFu, X86_XMM1, X86_XMM6);
            }
        }
        if (unsig && !eq) {
            x86_sse_66(0xEFu, X86_XMM0, X86_XMM6);
        }
        if (eq) {
            x86_sse_66(pcmpeq, X86_XMM0, X86_XMM1);
        } else if (swap) {
            x86_sse_66(0x6Fu, X86_XMM4, X86_XMM1); /* movdqa */
            x86_sse_66(pcmpgt, X86_XMM4, X86_XMM0);
            x86_sse_66(0x6Fu, X86_XMM0, X86_XMM4);
        } else {
            x86_sse_66(pcmpgt, X86_XMM0, X86_XMM1);
        }
        if (neg) {
            x86_sse_66(0x74u, X86_XMM4, X86_XMM4); /* pcmpeqb: all ones */
            x86_sse_66(0xEFu, X86_XMM0, X86_XMM4);
        }
        /* the lanes it may write: below vl, and under a mask, set */
        if (masked) {
            vop_elem_mask(t, EMU_IR_VOP_MREG(in->imm), sew, r);
        }
        x86_mov_imm64(T0, (uint64_t)(uintptr_t)(k_vop_window + 128u + 16u * r));
        x86_sub64_rr(T0, T2);
        x86_movdqu_ld_reg(X86_XMM3, T0);
        if (masked) {
            x86_sse_66(0xDBu, X86_XMM3, X86_XMM5); /* pand */
        }
        vcmp_put(in, t, sew, r);
    }
}

/*
 * EMU_IR_VFCMP, as lower_vcmp with CMPPS: EQ and NEQ quiet, LT and LE
 * raising invalid for any NaN, GT and GE those with the operands
 * exchanged. The lanes it may not write are made 0.0 in both operands
 * first, so that they raise nothing. The flags stay in MXCSR, as
 * lower_vfop's do.
 */
static void lower_vfcmp(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    static const uint8_t k_pred[EMU_IR_VFC_COUNT] = {0u, 4u, 1u, 2u, 1u, 2u};
    const uint32_t cmp = EMU_IR_VCMP_OP(in->aux);
    const bool vf = EMU_IR_VCMP_VX(in->aux);
    const bool masked = EMU_IR_VCMP_MASKED(in->aux);
    const bool swap = cmp == EMU_IR_VFC_GT || cmp == EMU_IR_VFC_GE;
    const uint32_t nregs = EMU_IR_VOP_NREGS(in->imm);
    const uint32_t vs2 = EMU_IR_VOP_VS2(in->imm);
    const uint32_t vs1 = EMU_IR_VOP_VS1(in->imm);

    ld_operand(T2, in->b);
    x86_shift_imm(T2, X86_SHL, 2u); /* vl in bytes */
    if (vf) {
        ld_operand(T0, in->a);
        x86_movd_to_xmm(X86_XMM6, T0);
        x86_pshufd(X86_XMM6, X86_XMM6, 0x00u);
    }
    x86_alu_rr(X86_XOR, X86_EDI, X86_EDI);
    x86_alu_rr(X86_XOR, X86_ESI, X86_ESI);
    for (uint32_t r = 0; r < nregs; r++) {
        if (masked) {
            vop_elem_mask(t, EMU_IR_VOP_MREG(in->imm), 2u, r);
        }
        x86_mov_imm64(T0, (uint64_t)(uintptr_t)(k_vop_window + 128u + 16u * r));
        x86_sub64_rr(T0, T2);
        x86_movdqu_ld_reg(X86_XMM3, T0);
        if (masked) {
            x86_sse_66(0xDBu, X86_XMM3, X86_XMM5); /* pand */
        }
        x86_movdqu_ld_cpu(X86_XMM0, t->vreg_offset(vs2 + r));
        if (vf) {
            x86_sse_66(0x6Fu, X86_XMM1, X86_XMM6); /* movdqa */
        } else {
            x86_movdqu_ld_cpu(X86_XMM1, t->vreg_offset(vs1 + r));
        }
        x86_sse_66(0xDBu, X86_XMM0, X86_XMM3);
        x86_sse_66(0xDBu, X86_XMM1, X86_XMM3);
        if (swap) {
            x86_cmpps(X86_XMM1, X86_XMM0, k_pred[cmp]);
            x86_sse_66(0x6Fu, X86_XMM0, X86_XMM1);
        } else {
            x86_cmpps(X86_XMM0, X86_XMM1, k_pred[cmp]);
        }
        vcmp_put(in, t, 2u, r);
    }
}

/*
 * The first vl bits of a mask register: a row for vl's low three bits,
 * sixteen bytes of ones, the partial byte and zeros, read at 16 - vl / 8.
 */
#define VBITS_ROW(k)                                                           \
    {VOP_ONES16, (uint8_t)((1u << (k)) - 1u)}
static const uint8_t k_vbits_window[8][40] = {
    VBITS_ROW(0), VBITS_ROW(1), VBITS_ROW(2), VBITS_ROW(3),
    VBITS_ROW(4), VBITS_ROW(5), VBITS_ROW(6), VBITS_ROW(7),
};

/* xmm3 = that, vl in edx; eax, ecx and edx gone. */
static void vbits_window(void)
{
    x86_mov_rr(T0, T2);
    x86_alu_imm32(X86_X_AND, T0, 7u);
    x86_imul_imm32(T0, (uint32_t)sizeof(k_vbits_window[0]));
    x86_shift_imm(T2, X86_SHR, 3u);
    x86_mov_imm64(T1, (uint64_t)(uintptr_t)(k_vbits_window[0] + 16u));
    x86_add64_rr(T1, T0);
    x86_sub64_rr(T1, T2);
    x86_movdqu_ld_reg(X86_XMM3, T1);
}

/* EMU_IR_VMLOG: the whole registers at once, vd's bits past vl kept. */
static void lower_vmlog(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const uint32_t op = EMU_IR_VCMP_OP(in->aux);
    const uint32_t od = t->vreg_offset(EMU_IR_VOP_VD(in->imm));
    const bool not_s1 = op == EMU_IR_VM_ANDN || op == EMU_IR_VM_ORN;
    const bool not_d = op >= EMU_IR_VM_NAND;
    uint8_t alu;

    switch (op) {
    case EMU_IR_VM_ANDN:
    case EMU_IR_VM_AND:
    case EMU_IR_VM_NAND: alu = 0xDBu; break; /* pand */
    case EMU_IR_VM_OR:
    case EMU_IR_VM_ORN:
    case EMU_IR_VM_NOR: alu = 0xEBu; break; /* por */
    default: alu = 0xEFu; break;            /* pxor: XOR, XNOR */
    }
    ld_operand(T2, in->b);
    vbits_window();
    x86_movdqu_ld_cpu(X86_XMM0, t->vreg_offset(EMU_IR_VOP_VS2(in->imm)));
    x86_movdqu_ld_cpu(X86_XMM1, t->vreg_offset(EMU_IR_VOP_VS1(in->imm)));
    x86_movdqu_ld_cpu(X86_XMM2, od);
    if (not_s1 || not_d) {
        x86_sse_66(0x74u, X86_XMM4, X86_XMM4); /* pcmpeqb: all ones */
    }
    if (not_s1) {
        x86_sse_66(0xEFu, X86_XMM1, X86_XMM4);
    }
    x86_sse_66(alu, X86_XMM0, X86_XMM1);
    if (not_d) {
        x86_sse_66(0xEFu, X86_XMM0, X86_XMM4);
    }
    x86_sse_66(0xDBu, X86_XMM0, X86_XMM3); /* pand */
    x86_sse_66(0xDFu, X86_XMM3, X86_XMM2); /* pandn: old & ~mask */
    x86_sse_66(0xEBu, X86_XMM0, X86_XMM3); /* por */
    x86_movdqu_st_cpu(od, X86_XMM0);
}

/* EMU_IR_VMSCAN: the active bits in rax and rcx, counted or scanned. */
static void lower_vmscan(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    ld_operand(T2, in->b);
    vbits_window();
    x86_movdqu_ld_cpu(X86_XMM0, t->vreg_offset(EMU_IR_VOP_VS2(in->imm)));
    x86_sse_66(0xDBu, X86_XMM0, X86_XMM3);
    if (EMU_IR_VCMP_MASKED(in->aux)) {
        x86_movdqu_ld_cpu(X86_XMM1, t->vreg_offset(EMU_IR_VOP_MREG(in->imm)));
        x86_sse_66(0xDBu, X86_XMM0, X86_XMM1);
    }
    x86_movq_from_xmm(T0, X86_XMM0);
    x86_sse_shift_imm(0x73u, 3u, X86_XMM0, 8u); /* psrldq */
    x86_movq_from_xmm(T1, X86_XMM0);
    if (EMU_IR_VCMP_OP(in->aux) == EMU_IR_VS_CPOP) {
        x86_popcnt64(T0, T0);
        x86_popcnt64(T1, T1);
        x86_alu_rr(X86_ADD, T0, T1);
    } else {
        x86_bsf64(T2, T0);
        uint8_t *const low = x86_jcc32(X86_CC_NE);

        x86_bsf64(T2, T1);
        uint8_t *const none = x86_jcc32(X86_CC_E);

        x86_alu_imm32(X86_X_ADD, T2, 64u);
        uint8_t *const high = x86_jmp32();

        x86_patch_rel32(none, emu_jit_here());
        x86_mov_imm32(T2, 0xFFFFFFFFu);
        x86_patch_rel32(low, emu_jit_here());
        x86_patch_rel32(high, emu_jit_here());
        x86_mov_rr(T0, T2);
    }
    st_slot(T0, in->dst);
}

/*
 * EMU_IR_VIOTA, a register of vd's group at a time: the active set bits
 * as 1 a lane (vop_elem_mask, twice under a mask), moved up a lane so
 * each sees only those below it, and summed by doubling -- the register
 * added to itself moved up one lane, two, four, eight -- with the count
 * of the registers before, xmm6 in every lane. Elements past vl count
 * too, and nothing after them is written.
 */
static void lower_viota(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const uint32_t sew = EMU_IR_VCMP_SEW(in->aux);
    const bool masked = EMU_IR_VCMP_MASKED(in->aux);
    const uint32_t mreg = EMU_IR_VOP_MREG(in->imm);
    const uint32_t vd = EMU_IR_VOP_VD(in->imm);
    const uint32_t nregs = EMU_IR_VOP_NREGS(in->imm);
    const uint32_t w = 1u << sew;
    const uint32_t add = vop_opcode(EMU_IR_V_ADD, sew);

    ld_operand(T2, in->b);
    if (sew != 0u) {
        x86_shift_imm(T2, X86_SHL, sew); /* vl in bytes */
    }
    x86_pxor(X86_XMM6, X86_XMM6);
    for (uint32_t r = 0; r < nregs; r++) {
        vop_elem_mask(t, EMU_IR_VOP_VS2(in->imm), sew, r);
        x86_sse_66(0x6Fu, X86_XMM1, X86_XMM5); /* movdqa */
        if (masked) {
            vop_elem_mask(t, mreg, sew, r);
            x86_sse_66(0xDBu, X86_XMM1, X86_XMM5);
        }
        x86_pxor(X86_XMM4, X86_XMM4);
        vop_apply(vop_opcode(EMU_IR_V_SUB, sew), X86_XMM4, X86_XMM1);
        x86_sse_66(0x6Fu, X86_XMM0, X86_XMM4);
        x86_sse_shift_imm(0x73u, 7u, X86_XMM0, (uint8_t)w); /* pslldq */
        for (uint32_t step = w; step < 16u; step <<= 1) {
            x86_sse_66(0x6Fu, X86_XMM2, X86_XMM0);
            x86_sse_shift_imm(0x73u, 7u, X86_XMM2, (uint8_t)step);
            vop_apply(add, X86_XMM0, X86_XMM2);
        }
        vop_apply(add, X86_XMM0, X86_XMM6);
        if (r + 1u != nregs) {
            /* the last lane and its own bit, to every lane */
            vop_apply(add, X86_XMM4, X86_XMM0);
            x86_sse_shift_imm(0x73u, 3u, X86_XMM4, (uint8_t)(16u - w));
            x86_movd_from_xmm(T0, X86_XMM4);
            if (sew != 2u) {
                x86_imul_imm32(T0, (sew == 0u) ? 0x01010101u : 0x00010001u);
            }
            x86_movd_to_xmm(X86_XMM6, T0);
            x86_pshufd(X86_XMM6, X86_XMM6, 0x00u);
        }
        x86_movdqu_ld_cpu(X86_XMM2, t->vreg_offset(vd + r));
        vop_keep_store(t, vd + r, r, X86_XMM0, X86_XMM2, X86_XMM3,
                       masked ? mreg : 32u, sew);
    }
}

/*
 * The element loop both inline vector accesses share: ecx the first
 * element's offset in the RAM window, esi the stride, edx vl -- not 0,
 * and every element in the window, both checked by the caller. r9 the
 * window's host address, edi the element's offset in the cpu, edx where
 * that stops, r8 the element.
 */
static void emit_vmem_loop(uint32_t eew, bool store, uint32_t voff)
{
    const uint32_t esz = 1u << eew;

    x86_mov_imm64(X86_R9, (uint64_t)(uintptr_t)g_fast.host);
    x86_mov_imm32(X86_EDI, voff);
    if (eew != 0u) {
        x86_shift_imm(T2, X86_SHL, eew);
    }
    x86_alu_imm32(X86_X_ADD, T2, voff); /* the end, in the cpu */

    uint8_t *const loop = emu_jit_here();

    if (store) {
        (void)x86_ld_idx(X86_R8, X86_CPU, X86_EDI, esz, false);
        (void)x86_st_idx(X86_R8, X86_R9, X86_ECX, esz);
    } else {
        (void)x86_ld_idx(X86_R8, X86_R9, X86_ECX, esz, false);
        (void)x86_st_idx(X86_R8, X86_CPU, X86_EDI, esz);
    }
    x86_alu_rr(X86_ADD, X86_ECX, X86_ESI);
    x86_alu_imm32(X86_X_ADD, X86_EDI, esz);
    x86_alu_rr(X86_CMP, X86_EDI, T2);
    (void)x86_patch_rel8(x86_jcc8(X86_CC_NE), loop);
}

/*
 * EMU_IR_VMEMS. Inline when vl is not 0, the stride is under
 * EMU_IR_VMEMS_STRIDE_MAX, and the first and last elements both lie in
 * the RAM window -- and so every one between, the addresses being in a
 * line -- as offsets: the first against the window's size less an
 * element, the last, first + (vl - 1) * stride, the same way as an
 * unsigned word, which a stride that small cannot carry past 2^32 the
 * wrong way. Then a loop: ecx the element's offset in the window, r9 the
 * window's host address, edi the element's offset in the cpu, edx where
 * it stops, r8 the element. Otherwise the helper, rdi the cpu and then
 * imm, the address and vl.
 */
static void lower_vmems(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const uint32_t eew = EMU_IR_VMEM_EEW(in->imm);
    const uint32_t esz = 1u << eew;
    const bool store = EMU_IR_VMEM_STORE(in->imm);
    const uint32_t voff = t->vreg_offset(EMU_IR_VMEM_VD(in->imm));
    uint8_t *slow[4];
    uint32_t ns = 0u;
    uint8_t *done[2];
    uint32_t nd = 0u;

    if (g_has_fast && g_fast.size >= esz) {
        const uint32_t lim = g_fast.size - esz;

        ld_operand(T2, in->b);
        x86_alu_rr(X86_TEST, T2, T2);
        done[nd++] = x86_jcc32(X86_CC_E); /* vl 0: nothing moves */
        ld_operand(X86_ESI, in->c);
        x86_mov_rr(T0, X86_ESI);
        x86_alu_imm32(X86_X_ADD, T0, EMU_IR_VMEMS_STRIDE_MAX);
        x86_alu_imm32(X86_X_CMP, T0, 2u * EMU_IR_VMEMS_STRIDE_MAX);
        slow[ns++] = x86_jcc32(X86_CC_AE); /* a stride too large */
        ld_operand(T1, in->a);
        x86_alu_imm32(X86_X_SUB, T1, g_fast.base);
        x86_alu_imm32(X86_X_CMP, T1, lim);
        slow[ns++] = x86_jcc32(X86_CC_A); /* the first element outside */
        x86_mov_rr(T0, T2);
        x86_alu_imm32(X86_X_SUB, T0, 1u);
        x86_imul_rr(T0, X86_ESI);
        x86_alu_rr(X86_ADD, T0, T1);
        x86_alu_imm32(X86_X_CMP, T0, lim);
        slow[ns++] = x86_jcc32(X86_CC_A); /* the last element outside */
        if (store && g_fast.store_guard_offset != EMU_IR_NO_GUARD) {
            x86_cmp8_cpu_imm(g_fast.store_guard_offset, 0u);
            slow[ns++] = x86_jcc32(X86_CC_NE);
        }
        emit_vmem_loop(eew, store, voff);
        done[nd++] = x86_jmp32();
        for (uint32_t i = 0; i < ns; i++) {
            x86_patch_rel32(slow[i], emu_jit_here());
        }
    }
    ld_operand(X86_ECX, in->b);
    ld_operand(X86_EDX, in->a);
    x86_mov_imm32(X86_ESI, in->imm);
    emu_jit_emit8(0x48);
    emu_jit_emit8(0x89);
    emu_jit_emit8(0xDF); /* mov rdi, rbx */
    x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)t->helpers[in->aux]);
    x86_call_rax();
    x86_alu_rr(X86_TEST, X86_EAX, X86_EAX);
    note_exit(x86_jcc32(X86_CC_NE));
    for (uint32_t i = 0; i < nd; i++) {
        x86_patch_rel32(done[i], emu_jit_here());
    }
}

/* EMU_IR_VFN: emu_ir_vfn[aux](vfile, imm, scalar, vl). */
static void lower_vfn(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const uint32_t base = t->vreg_offset(0u);

    if (in->a != EMU_IR_NO_TEMP) {
        ld_operand(T0, in->a);
        x86_mov_rr(X86_EDX, T0);
    }
    ld_operand(T0, in->b);
    x86_mov_rr(X86_ECX, T0);
    x86_mov_imm32(X86_ESI, in->imm);
    emu_jit_emit8(0x48);
    emu_jit_emit8(0x8D);
    emu_jit_emit8(0xBB); /* lea rdi, [rbx + base] */
    emu_jit_emit32(base);
    x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)emu_ir_vfn[in->aux]);
    x86_call_rax();
}

/* EMU_IR_VTOX: element 0 loaded, its sign with it. */
static void lower_vtox(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const uint32_t sew = EMU_IR_VCMP_SEW(in->aux);

    x86_ld_cpu(T0, t->vreg_offset(EMU_IR_VOP_VS2(in->imm)));
    if (sew == 0u) {
        x86_movsx8(T0, T0);
    } else if (sew == 1u) {
        x86_movsx16(T0, T0);
    }
    st_slot(T0, in->dst);
}

/* EMU_IR_XTOV: element 0 replaced in its word, unless vl is 0. */
static void lower_xtov(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const uint32_t sew = EMU_IR_VCMP_SEW(in->aux);
    const uint32_t off = t->vreg_offset(EMU_IR_VOP_VD(in->imm));

    ld_operand(T0, in->a);
    ld_operand(T1, in->b);
    x86_alu_rr(X86_TEST, T1, T1);

    uint8_t *const none = x86_jcc32(X86_CC_E);

    if (sew != 2u) {
        const uint32_t keep = (sew == 0u) ? 0xFFFFFF00u : 0xFFFF0000u;

        x86_ld_cpu(T1, off);
        x86_alu_imm32(X86_X_AND, T1, keep);
        x86_alu_imm32(X86_X_AND, T0, ~keep);
        x86_alu_rr(X86_OR, T0, T1);
    }
    x86_st_cpu(T0, off);
    x86_patch_rel32(none, emu_jit_here());
}

/* EMU_IR_VFRED: emu_ir_vfred_call(cpu, t, aux, imm, vl). */
static void lower_vfred(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    ld_operand(T0, in->b);
    x86_mov_rr(X86_R8, T0);
    x86_mov_imm32(X86_ECX, in->imm);
    x86_mov_imm32(X86_EDX, in->aux);
    x86_mov_imm64(X86_ESI, (uint64_t)(uintptr_t)t);
    emu_jit_emit8(0x48);
    emu_jit_emit8(0x89);
    emu_jit_emit8(0xDF); /* mov rdi, rbx */
    x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)emu_ir_vfred_call);
    x86_call_rax();
}

/* Four lanes of 1.0f, and of the canonical NaN. */
static const uint8_t k_vf_one[16] = {0, 0, 0x80, 0x3F, 0, 0, 0x80, 0x3F,
                                     0, 0, 0x80, 0x3F, 0, 0, 0x80, 0x3F};
static const uint8_t k_vf_nan[16] = {0, 0, 0xC0, 0x7F, 0, 0, 0xC0, 0x7F,
                                     0, 0, 0xC0, 0x7F, 0, 0, 0xC0, 0x7F};

/*
 * EMU_IR_VFOP, a register of the group at a time: vs2 into xmm0, vs1 or
 * the scalar (broadcast once into xmm6) into xmm1; the lanes past vl or
 * masked off made 1.0 in each, so that they raise no flag -- 1 + 1,
 * 1 * 1, 1 / 1 and sqrt 1 are all exact; the operation; a NaN lane made the
 * canonical NaN, CMPUNORDPS finding it without a flag of its own; then
 * vd's old lanes kept outside the active ones, from memory again. The
 * block's MXCSR is round-to-nearest with every flag sticky, harvested at
 * its end as the scalar FP's are.
 */
static void lower_vfop(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const uint32_t op = EMU_IR_VFOP_OP(in->aux);
    const uint32_t nregs = EMU_IR_VOP_NREGS(in->imm);
    const uint32_t vd = EMU_IR_VOP_VD(in->imm);
    const uint32_t vs2 = EMU_IR_VOP_VS2(in->imm);
    const uint32_t vs1 = EMU_IR_VOP_VS1(in->imm);
    const bool masked = EMU_IR_VFOP_MASKED(in->imm) != 0u;
    const bool vf = EMU_IR_VFOP_VF(in->imm) != 0u;

    if (!vfop_native(in->aux)) {
        /* emu_ir_vfop_call(cpu, t, aux, imm, scalar, vl) */
        if (in->a != EMU_IR_NO_TEMP) {
            ld_operand(T0, in->a);
            x86_mov_rr(X86_R8, T0);
        }
        ld_operand(T0, in->b);
        x86_mov_rr(X86_R9, T0);
        x86_mov_imm32(X86_ECX, in->imm);
        x86_mov_imm32(X86_EDX, in->aux);
        x86_mov_imm64(X86_ESI, (uint64_t)(uintptr_t)t);
        emu_jit_emit8(0x48);
        emu_jit_emit8(0x89);
        emu_jit_emit8(0xDF); /* mov rdi, rbx */
        x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)emu_ir_vfop_call);
        x86_call_rax();
        return;
    }
    ld_operand(T2, in->b);
    x86_shift_imm(T2, X86_SHL, 2u); /* vl in bytes */
    if (vf) {
        ld_operand(T0, in->a);
        x86_movd_to_xmm(X86_XMM6, T0);
        x86_pshufd(X86_XMM6, X86_XMM6, 0x00u);
    }
    for (uint32_t r = 0; r < nregs; r++) {
        const uint32_t od = t->vreg_offset(vd + r);

        x86_movdqu_ld_cpu(X86_XMM0, t->vreg_offset(vs2 + r));
        if (vf) {
            x86_sse_66(0x6Fu, X86_XMM1, X86_XMM6);
        } else if (op != EMU_IR_VF_SQRT) {
            x86_movdqu_ld_cpu(X86_XMM1, t->vreg_offset(vs1 + r));
        }
        /* the active lanes, xmm3: past vl and masked-off ones clear */
        x86_mov_imm64(T0, (uint64_t)(uintptr_t)(k_vop_window + 128u + 16u * r));
        x86_sub64_rr(T0, T2);
        x86_movdqu_ld_reg(X86_XMM3, T0);
        if (masked) {
            vop_elem_mask(t, EMU_IR_VOP_MREG(in->imm), 2u, r);
            x86_sse_66(0xDBu, X86_XMM3, X86_XMM5);
        }
        /* inactive lanes 1.0: xmm4 = 1.0 & ~active */
        vop_const(X86_XMM7, k_vf_one);
        x86_sse_66(0x6Fu, X86_XMM4, X86_XMM3);
        x86_sse_66(0xDFu, X86_XMM4, X86_XMM7);
        x86_sse_66(0xDBu, X86_XMM0, X86_XMM3);
        x86_sse_66(0xEBu, X86_XMM0, X86_XMM4);
        if (op != EMU_IR_VF_SQRT) {
            x86_sse_66(0xDBu, X86_XMM1, X86_XMM3);
            x86_sse_66(0xEBu, X86_XMM1, X86_XMM4);
        }
        switch (op) {
        case EMU_IR_VF_ADD: x86_sse_ps(0x58u, X86_XMM0, X86_XMM1); break;
        case EMU_IR_VF_SUB: x86_sse_ps(0x5Cu, X86_XMM0, X86_XMM1); break;
        case EMU_IR_VF_MUL: x86_sse_ps(0x59u, X86_XMM0, X86_XMM1); break;
        case EMU_IR_VF_DIV: x86_sse_ps(0x5Eu, X86_XMM0, X86_XMM1); break;
        case EMU_IR_VF_RSUB:
        case EMU_IR_VF_RDIV:
            x86_sse_ps((op == EMU_IR_VF_RSUB) ? 0x5Cu : 0x5Eu, X86_XMM1, X86_XMM0);
            x86_sse_66(0x6Fu, X86_XMM0, X86_XMM1);
            break;
        default: x86_sse_ps(0x51u, X86_XMM0, X86_XMM0); break; /* SQRT */
        }
        /* NaN lanes to the canonical NaN */
        x86_sse_66(0x6Fu, X86_XMM4, X86_XMM0);
        x86_cmpps(X86_XMM4, X86_XMM4, 3u); /* unordered: all ones */
        vop_const(X86_XMM7, k_vf_nan);
        x86_sse_66(0xDBu, X86_XMM7, X86_XMM4);
        x86_sse_66(0xDFu, X86_XMM4, X86_XMM0);
        x86_sse_66(0xEBu, X86_XMM4, X86_XMM7);
        /* the active lanes kept, vd's old ones elsewhere */
        x86_movdqu_ld_cpu(X86_XMM2, od);
        x86_sse_66(0xDBu, X86_XMM4, X86_XMM3);
        x86_sse_66(0xDFu, X86_XMM3, X86_XMM2);
        x86_sse_66(0xEBu, X86_XMM4, X86_XMM3);
        x86_movdqu_st_cpu(od, X86_XMM4);
    }
}

#endif /* EMU_IR_VECTOR */

/* The IR instruction being lowered, and its block's: g_insns[g_at]. */
static EMU_PER_CORE const emu_ir_insn_t *g_insns;
static EMU_PER_CORE uint32_t g_at;

/* No access of this one can be the inlined move: it is known to be odd. */
static bool known_misaligned(const emu_ir_insn_t *in)
{
    const uint32_t *const a = known(in->a);

    return a != NULL &&
           ((*a + in->imm) & (align_of(EMU_IR_MEM_SIZE(in->aux)) - 1u)) != 0u;
}

/*
 * LOAD and STORE: the guard and one move of memory here, and all the rest
 * in far_path, after the block. Roughly 40% of a guest's instructions are
 * an access, and nearly all of them end here.
 *
 * Both ways leave a load's value in the same places -- its register; or T0,
 * and its slot unless only the next instruction reads it -- so that what
 * follows need not know which it was. A predicated one has a third way
 * round, which leaves nothing: its value goes in its slot alone.
 */
static bool lower_access(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    const bool store = in->op == (uint8_t)EMU_IR_STORE;
    const uint32_t sz = EMU_IR_MEM_SIZE(in->aux);
    const int pd = store ? -1 : phys(in->dst);
    const bool inlined = (g_has_fast || g_has_dtlb) && !known_misaligned(in);
    far_t *const f = &g_far[g_nfar];
    uint8_t *skip = NULL;

    if (store ? (t->store == NULL) : (t->load == NULL)) {
        return false;
    }
    if (g_nfar == IR_MAX_EXITS) {
        g_exits_lost = true;
        return true;
    }
    g_nfar++;
    f->insn = (uint16_t)g_at;
    f->unretired = (uint16_t)g_unretired;
    f->nfrom = 0u;
    f->inlined = inlined;
    f->t0_only = false;

    if (!inlined) {
        f->from[f->nfrom++] =
            (in->c == EMU_IR_NO_TEMP) ? x86_jmp32() : x86_jcc32(emit_pred(in));
    } else {
        int value = X86_ECX;
        int idx;

        emit_addr(in, X86_ESI);
        if (store) {
            value = phys(in->b);
            if (value < 0) {
                value = X86_ECX;
                ld_operand(value, in->b);
            }
        }
        skip = emit_pred_skip(in);
        g_guard_far = true;
        f->nfrom = (uint8_t)emit_inline_guard(X86_ESI, sz, store, f->from, &idx);
        g_guard_far = false;
        if (store) {
            if (!x86_st_idx(value, X86_EAX, idx, sz)) {
                return false;
            }
        } else if (!x86_ld_idx((pd >= 0) ? pd : T0, X86_EAX, idx, sz,
                               (in->aux & EMU_IR_MEM_SIGNED) != 0u)) {
            return false;
        }
    }
    if (!store && pd < 0) {
        if (in->c != EMU_IR_NO_TEMP) {
            g_dead_store = EMU_IR_NO_TEMP;
        }
        f->t0_only = in->dst == g_dead_store;
        if (inlined) {
            st_slot(T0, in->dst);
        }
        g_t0_holds = in->dst;
    }
    f->back = emu_jit_here();
    if (in->c != EMU_IR_NO_TEMP) {
        if (skip != NULL) {
            x86_patch_rel32(skip, emu_jit_here());
        }
        g_t0_holds = EMU_IR_NO_TEMP;
    }
    return true;
}

static bool lower_sunk(uint32_t at, const emu_ir_target_t *t);

static bool lower_one(const emu_ir_insn_t *in, const emu_ir_target_t *t)
{
    /*
     * Open the window on what the previous instruction left in T0, and
     * close the record of it: only a store below re-establishes it.
     */
    g_t0_avail = g_t0_holds;
    g_t0_holds = EMU_IR_NO_TEMP;
    g_t0_first = true;

    switch ((emu_ir_op_t)in->op) {
    case EMU_IR_NOP:
        break;

    case EMU_IR_GET: {
        const int rd = dst_reg(in->dst);

        if (t->reg_is_zero != NULL && t->reg_is_zero(in->imm)) {
            x86_mov_imm32(rd, 0u);
        } else {
            x86_ld_cpu(rd, t->reg_offset(in->imm));
        }
        st_slot(rd, in->dst);
        break;
    }

    case EMU_IR_PUT:
        if (t->reg_is_zero != NULL && t->reg_is_zero(in->imm)) {
            break; /* writes discarded */
        }
        if (known(in->a) != NULL) {
            x86_st_cpu_imm32(t->reg_offset(in->imm), *known(in->a));
            g_t0_holds = g_t0_avail; /* untouched */
        } else {
            const int r = src_reg(in->a);

            x86_st_cpu(r, t->reg_offset(in->imm));
            g_t0_holds = (r == T0) ? in->a : g_t0_avail;
        }
        break;

    case EMU_IR_CONST: /* where it is read */
        g_t0_holds = g_t0_avail;
        break;

    case EMU_IR_MOV: {
        const int rd = dst_reg(in->dst);

        ld_operand(rd, in->a);
        st_slot(rd, in->dst);
        break;
    }

    case EMU_IR_ADD:
    case EMU_IR_SUB:
    case EMU_IR_AND:
    case EMU_IR_OR:
    case EMU_IR_XOR: {
        static const uint8_t k_alu[] = {
            [EMU_IR_ADD - EMU_IR_ADD] = X86_ADD,
            [EMU_IR_SUB - EMU_IR_ADD] = X86_SUB,
            [EMU_IR_AND - EMU_IR_ADD] = X86_AND,
            [EMU_IR_OR - EMU_IR_ADD] = X86_OR,
            [EMU_IR_XOR - EMU_IR_ADD] = X86_XOR,
        };
        const uint8_t alu = k_alu[in->op - (uint8_t)EMU_IR_ADD];
        static const uint8_t k_x[] = {
            [EMU_IR_ADD - EMU_IR_ADD] = X86_X_ADD,
            [EMU_IR_SUB - EMU_IR_ADD] = X86_X_SUB,
            [EMU_IR_AND - EMU_IR_ADD] = X86_X_AND,
            [EMU_IR_OR - EMU_IR_ADD] = X86_X_OR,
            [EMU_IR_XOR - EMU_IR_ADD] = X86_X_XOR,
        };
        const int rd = dst_reg(in->dst);

        /*
         * x86 is two-address, so the destination has to be loaded with
         * the left operand first -- which makes computing in place worth
         * one mov rather than the three instructions it saves on the
         * three-address host.
         *
         * `rd` cannot collide with b's register: b is read here, so the
         * allocator's strictly-before expiry cannot have handed its
         * register to this instruction's destination.
         */
        ld_operand(rd, in->a);
        /*
         * The right operand is taken where it already is: one instruction
         * instead of two. TEST is not in this table, so the direction-bit
         * form the slot encoding relies on always applies.
         */
        alu_operand(alu, k_x[in->op - (uint8_t)EMU_IR_ADD], rd, in->b);
        st_slot(rd, in->dst);
        break;
    }

    case EMU_IR_SHL:
    case EMU_IR_SHR:
    case EMU_IR_SAR:
    case EMU_IR_ROTL: {
        static const uint8_t k_sh[] = {
            [EMU_IR_SHL - EMU_IR_SHL] = X86_SHL,
            [EMU_IR_SHR - EMU_IR_SHL] = X86_SHR,
            [EMU_IR_SAR - EMU_IR_SHL] = X86_SAR,
            [EMU_IR_ROTL - EMU_IR_SHL] = X86_ROL,
        };
        const int rd = dst_reg(in->dst);

        ld_operand(rd, in->a);
        ld_operand(T1, in->b); /* count must be in cl */
        x86_shift_cl(rd, k_sh[in->op - (uint8_t)EMU_IR_SHL]);
        st_slot(rd, in->dst);
        break;
    }

    /*
     * The immediate ALU forms. x86 has them directly -- `add r32, imm32`
     * -- so the alternative the IR would otherwise force is materialising
     * the constant into a temp and doing a register add: one more
     * instruction, one more frame slot, and a register the allocator
     * could have spent on something live.
     *
     * Absent until pass_fuse had somewhere to put its output. The IR has
     * carried these opcodes since it existed and the IR interpreter has
     * always run them; no backend lowered them, so nothing ever emitted
     * one.
     */
    case EMU_IR_ADDI:
    case EMU_IR_ANDI:
    case EMU_IR_ORI:
    case EMU_IR_XORI: {
        static const uint8_t k_x[] = {
            [EMU_IR_ADDI - EMU_IR_ADDI] = X86_X_ADD,
            [EMU_IR_ANDI - EMU_IR_ADDI] = X86_X_AND,
            [EMU_IR_ORI - EMU_IR_ADDI] = X86_X_OR,
            [EMU_IR_XORI - EMU_IR_ADDI] = X86_X_XOR,
        };
        const int rd = dst_reg(in->dst);

        ld_operand(rd, in->a);
        x86_alu_imm32(k_x[in->op - (uint8_t)EMU_IR_ADDI], rd, in->imm);
        st_slot(rd, in->dst);
        break;
    }

    case EMU_IR_SHLI:
    case EMU_IR_SHRI:
    case EMU_IR_SARI: {
        static const uint8_t k_sh[] = {
            [EMU_IR_SHLI - EMU_IR_SHLI] = X86_SHL,
            [EMU_IR_SHRI - EMU_IR_SHLI] = X86_SHR,
            [EMU_IR_SARI - EMU_IR_SHLI] = X86_SAR,
        };
        const int rd = dst_reg(in->dst);

        ld_operand(rd, in->a);
        x86_shift_imm(rd, k_sh[in->op - (uint8_t)EMU_IR_SHLI], in->imm);
        st_slot(rd, in->dst);
        break;
    }

    case EMU_IR_NOT:
    case EMU_IR_NEG: {
        const int rd = dst_reg(in->dst);

        ld_operand(rd, in->a);
        x86_unary((in->op == (uint8_t)EMU_IR_NOT) ? X86_NOT : X86_NEG, rd);
        st_slot(rd, in->dst);
        break;
    }

    /*
     * The bit and byte group, which is why these are IR operations
     * rather than open-coded shift sequences: each is one host
     * instruction here, and would be four to six emitted bytes of shift
     * and mask if the IR had made the frontend spell it out.
     */
    case EMU_IR_BSWAP32: {
        const int rd = dst_reg(in->dst);

        ld_operand(rd, in->a);
        x86_bswap(rd);
        st_slot(rd, in->dst);
        break;
    }

    case EMU_IR_BSWAP16: {
        /* The bytes of each halfword: all four turned round, and then the
         * halves put back. */
        const int rd = dst_reg(in->dst);

        ld_operand(rd, in->a);
        x86_bswap(rd);
        x86_shift_imm(rd, X86_ROR, 16u);
        st_slot(rd, in->dst);
        break;
    }

    case EMU_IR_HSWAP: {
        const int rd = dst_reg(in->dst);

        ld_operand(rd, in->a);
        x86_shift_imm(rd, X86_ROR, 16u);
        st_slot(rd, in->dst);
        break;
    }

    case EMU_IR_CLZ:
    case EMU_IR_CTZ:
        /*
         * bsr/bsf plus a cmov, not lzcnt/tzcnt.
         *
         * lzcnt is the obvious encoding and it is a trap: it is
         * `F3 0F BD`, and on a CPU without ABM the F3 is *ignored* and
         * the instruction executes as bsr. It does not fault, it returns
         * a different answer -- the index of the set bit instead of the
         * count of leading zeros, and for a zero input it leaves the
         * destination alone where lzcnt would give 32. Caught here by
         * running it: CLZ(0x00100000) came back 20 instead of 11, and
         * CLZ(0) came back 0 instead of 32.
         *
         * bsr and bsf are baseline x86-64. Both set ZF for a zero input
         * and leave the destination undefined, so the zero case is
         * supplied by a cmov -- placed immediately after, because
         * anything else in between would clobber the flags it reads.
         *
         *   clz:  edx = -1; bsr ecx, eax; cmovz ecx, edx
         *         eax = 31; sub eax, ecx      -> 32 for a zero input
         *   ctz:  edx = 32; bsf ecx, eax; cmovz ecx, edx; eax = ecx
         */
        ld_operand(T0, in->a);
        x86_mov_imm32(T2, (in->op == (uint8_t)EMU_IR_CLZ) ? 0xFFFFFFFFu : 32u);
        emu_jit_emit8(0x0F);
        emu_jit_emit8((in->op == (uint8_t)EMU_IR_CLZ) ? 0xBDu : 0xBCu);
        emu_jit_emit8(0xC8); /* bsr/bsf ecx, eax  */
        emu_jit_emit8(0x0F);
        emu_jit_emit8(0x44);
        emu_jit_emit8(0xCA); /* cmovz ecx, edx    */
        if (in->op == (uint8_t)EMU_IR_CLZ) {
            x86_mov_imm32(T0, 31u);
            x86_alu_rr(X86_SUB, T0, T1);
        } else {
            x86_mov_rr(T0, T1);
        }
        st_slot(T0, in->dst);
        break;

    case EMU_IR_BEXT:
    case EMU_IR_BSET:
    case EMU_IR_BCLR:
    case EMU_IR_BINV: {
        /*
         * x86 has bt/bts/btr/btc with a register bit index, which is
         * exactly this and handles the index modulo 32 the same way the
         * guests do.
         */
        static const uint8_t k_bt[] = {
            [EMU_IR_BEXT - EMU_IR_BEXT] = 0xA3, /* bt  */
            [EMU_IR_BSET - EMU_IR_BEXT] = 0xAB, /* bts */
            [EMU_IR_BCLR - EMU_IR_BEXT] = 0xB3, /* btr */
            [EMU_IR_BINV - EMU_IR_BEXT] = 0xBB, /* btc */
        };
        ld_operand(T0, in->a);
        ld_operand(T1, in->b);
        emu_jit_emit8(0x0F);
        emu_jit_emit8(k_bt[in->op - (uint8_t)EMU_IR_BEXT]);
        emu_jit_emit8(0xC8); /* ..., eax, ecx */
        if (in->op == (uint8_t)EMU_IR_BEXT) {
            /* The bit went to CF; turn it back into a 0 or 1. */
            x86_setcc_eax(X86_CC_B);
        }
        st_slot(T0, in->dst);
        break;
    }

    /*
     * The source stays eax: with a REX prefix present, byte-operand
     * encodings 4..7 mean SPL/BPL/SIL/DIL rather than AH/CH/DH/BH, and
     * al is encoding 0 under any prefix. Only the destination varies.
     */
    case EMU_IR_SEXT8:
    case EMU_IR_SEXT16:
    case EMU_IR_ZEXT8:
    case EMU_IR_ZEXT16: {
        const int rd = dst_reg(in->dst);

        ld_operand(T0, in->a);
        switch ((emu_ir_op_t)in->op) {
        case EMU_IR_SEXT8:
            x86_movsx8(rd, T0);
            break;
        case EMU_IR_SEXT16:
            x86_movsx16(rd, T0);
            break;
        case EMU_IR_ZEXT8:
            x86_movzx8(rd, T0);
            break;
        default:
            x86_movzx16(rd, T0);
            break;
        }
        st_slot(rd, in->dst);
        break;
    }

    /* ---- floating point ----------------------------------------- */
    case EMU_IR_FGET: {
        if (t->freg_offset == NULL) {
            return false;
        }
        const int rd = dst_reg(in->dst);

        x86_ld_cpu(rd, t->freg_offset(in->imm));
        if ((in->aux & EMU_IR_FP_BOX) != 0u) {
            /*
             * An unboxed register is not a single-precision value and
             * reads as the canonical NaN. rd is either T0 or one of
             * r12-r15, so T1 and T2 are free here whichever it is.
             */
            x86_ld_cpu(T1, t->freg_offset(in->imm) + 4u);
            x86_mov_imm32(T2, 0xFFFFFFFFu);
            x86_alu_rr(X86_CMP, T1, T2);
            uint8_t *const boxed = x86_jcc32(X86_CC_E);

            x86_mov_imm32(rd, 0x7FC00000u);
            x86_patch_rel32(boxed, emu_jit_here());
        }
        st_slot(rd, in->dst);
        break;
    }

    case EMU_IR_FPUT:
        if (t->freg_offset == NULL) {
            return false;
        }
        ld_operand(T0, in->a);
        x86_st_cpu(T0, t->freg_offset(in->imm));
        if ((in->aux & EMU_IR_FP_BOX) != 0u) {
            x86_mov_imm32(T1, 0xFFFFFFFFu);
            x86_st_cpu(T1, t->freg_offset(in->imm) + 4u);
        }
        break;

    case EMU_IR_FADD:
    case EMU_IR_FSUB:
    case EMU_IR_FMUL:
    case EMU_IR_FDIV: {
        static const uint8_t k_ss[] = {
            [EMU_IR_FADD - EMU_IR_FADD] = X86_ADDSS,
            [EMU_IR_FSUB - EMU_IR_FADD] = X86_SUBSS,
            [EMU_IR_FMUL - EMU_IR_FADD] = X86_MULSS,
            [EMU_IR_FDIV - EMU_IR_FADD] = X86_DIVSS,
        };
        if (!emu_ir_can_lower((emu_ir_op_t)in->op, in->aux)) {
            return false;
        }
        ld_operand(T0, in->a);
        ld_operand(T1, in->b);
        x86_movd_to_xmm(X86_XMM0, T0);
        x86_movd_to_xmm(X86_XMM1, T1);
        x86_ss_op(k_ss[in->op - (uint8_t)EMU_IR_FADD], X86_XMM0, X86_XMM1);
        x86_movd_from_xmm(T0, X86_XMM0);
        canonicalise_nan(T0, X86_XMM0);
        st_slot(T0, in->dst);
        break;
    }

    case EMU_IR_FMA:
        if (!emu_ir_can_lower((emu_ir_op_t)in->op, in->aux)) {
            return false;
        }
        ld_operand(X86_EDI, in->a);
        ld_operand(X86_ESI, in->b);
        ld_operand(X86_EDX, in->c);
        if ((in->aux & EMU_IR_FMA_NEG_MUL) != 0u) {
            x86_alu_imm32(X86_X_XOR, X86_EDI, 0x80000000u);
        }
        if ((in->aux & EMU_IR_FMA_NEG_ADD) != 0u) {
            x86_alu_imm32(X86_X_XOR, X86_EDX, 0x80000000u);
        }
        x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)fma_single);
        x86_call_rax();
        st_slot(T0, in->dst);
        break;

    case EMU_IR_FSQRT:
        if (!emu_ir_can_lower((emu_ir_op_t)in->op, in->aux)) {
            return false;
        }
        ld_operand(T0, in->a);
        x86_movd_to_xmm(X86_XMM0, T0);
        x86_ss_op(X86_SQRTSS, X86_XMM0, X86_XMM0);
        x86_movd_from_xmm(T0, X86_XMM0);
        canonicalise_nan(T0, X86_XMM0);
        st_slot(T0, in->dst);
        break;

    case EMU_IR_FSGNJ:
        /*
         * Bit manipulation, so it never reaches the FP unit -- which is
         * also why it is exact for a NaN operand, where anything routed
         * through xmm would risk quietening one.
         */
        ld_operand(T0, in->a);
        ld_operand(T1, in->b);
        if (in->aux == EMU_IR_FSGNJ_X) {
            x86_alu_rr(X86_XOR, T1, T0);
        }
        x86_mov_imm32(T2, 0x80000000u);
        x86_alu_rr(X86_AND, T1, T2);
        if (in->aux == EMU_IR_FSGNJ_N) {
            x86_alu_rr(X86_XOR, T1, T2);
        }
        x86_mov_imm32(T2, 0x7FFFFFFFu);
        x86_alu_rr(X86_AND, T0, T2);
        x86_alu_rr(X86_OR, T0, T1);
        st_slot(T0, in->dst);
        break;

    case EMU_IR_FCMP:
        /*
         * Unordered is false for all three, which the operand order
         * does most of the work for: `ucomiss b, a` sets CF and ZF for
         * unordered, and `seta`/`setae` both want CF clear.
         *
         * Equality cannot be had that way -- unordered sets ZF, so
         * `sete` alone is true for a NaN -- so it takes the parity flag
         * as well. That is the case a test using ordinary numbers never
         * reaches.
         */
        ld_operand(T0, in->a);
        ld_operand(T1, in->b);
        x86_movd_to_xmm(X86_XMM0, T0);
        x86_movd_to_xmm(X86_XMM1, T1);
        if (in->aux == (uint8_t)EMU_IR_C_EQ) {
            x86_ucomiss(X86_XMM0, X86_XMM1);
            emu_jit_emit8(0x0F);
            emu_jit_emit8(0x9B);
            emu_jit_emit8(0xC0); /* setnp al  */
            emu_jit_emit8(0x0F);
            emu_jit_emit8(0x94);
            emu_jit_emit8(0xC1); /* sete  cl  */
            emu_jit_emit8(0x20);
            emu_jit_emit8(0xC8); /* and al,cl */
            x86_movzx8(T0, T0);
        } else {
            x86_ucomiss(X86_XMM1, X86_XMM0);
            x86_setcc_eax((in->aux == (uint8_t)EMU_IR_C_LT) ? X86_CC_A
                                                            : X86_CC_AE);
        }
        st_slot(T0, in->dst);
        break;

    case EMU_IR_FCVT_FROM_I:
        if (!emu_ir_can_lower((emu_ir_op_t)in->op, in->aux)) {
            return false;
        }
        ld_operand(T0, in->a);
        x86_cvt_from_i(X86_XMM0, T0);
        x86_movd_from_xmm(T0, X86_XMM0);
        st_slot(T0, in->dst);
        break;

    case EMU_IR_FCVT_TO_I: {
        if (!emu_ir_can_lower((emu_ir_op_t)in->op, in->aux)) {
            return false;
        }
        /*
         * x86 reports every input it cannot represent -- NaN, either
         * infinity, out of range -- as the single value 0x80000000, the
         * "integer indefinite". The guests distinguish three outcomes
         * there: a NaN gives the *maximum*, a large positive gives the
         * maximum, and a large negative gives the minimum, which is the
         * one case x86 already has right.
         *
         * So the fixup is only on that one value, and it is the input
         * that decides. Testing the result and then re-examining the
         * operand is the only way round: nothing in the flags survives
         * the conversion to say which case it was.
         */
        ld_operand(T0, in->a);
        x86_movd_to_xmm(X86_XMM0, T0);
        x86_mov_rr(T2, T0); /* keep the bit pattern */
        x86_cvt_to_i(T0, X86_XMM0, EMU_IR_FRM(in->aux) == EMU_IR_FRM_RTZ);
        x86_mov_imm32(T1, 0x80000000u);
        x86_alu_rr(X86_CMP, T0, T1);
        uint8_t *const ok = x86_jcc32(X86_CC_NE);

        /* Indefinite. A NaN, or a positive out of range, gives INT_MAX. */
        x86_ucomiss(X86_XMM0, X86_XMM0);
        uint8_t *const nan = x86_jcc32(0x8Au); /* jp */
        x86_alu_rr(X86_TEST, T2, T1); /* sign bit of the input */
        uint8_t *const neg = x86_jcc32(X86_CC_NE);
        x86_patch_rel32(nan, emu_jit_here());
        x86_mov_imm32(T0, 0x7FFFFFFFu);
        x86_patch_rel32(neg, emu_jit_here());
        x86_patch_rel32(ok, emu_jit_here());
        st_slot(T0, in->dst);
        break;
    }

    case EMU_IR_SETF:
        emit_setf(in, t);
        break;

    case EMU_IR_GETCOND:
        emit_getcond(in, t);
        st_slot(T0, in->dst);
        break;

    case EMU_IR_CMP3: {
        /*
         * cmp; 2; cmovl 8; cmovg 4 -- MOV leaves the flags, so both
         * conditional moves read the one compare. CMOVcc is 0F 40+cc,
         * cc the low nibble of the Jcc's second byte (X86_CC_*).
         */
        const bool u = in->aux == (uint8_t)EMU_IR_C_LTU;

        ld_operand(T0, in->a);
        ld_operand(T1, in->b);
        x86_alu_rr(X86_CMP, T0, T1);
        x86_mov_imm32(T0, 2u);
        x86_mov_imm32(T1, 8u);
        emu_jit_emit8(0x0F);
        emu_jit_emit8((uint8_t)(0x40u | ((u ? X86_CC_B : X86_CC_L) & 0x0Fu)));
        emu_jit_emit8(0xC1); /* cmovl/b eax, ecx */
        x86_mov_imm32(T1, 4u);
        emu_jit_emit8(0x0F);
        emu_jit_emit8((uint8_t)(0x40u | ((u ? X86_CC_A : X86_CC_G) & 0x0Fu)));
        emu_jit_emit8(0xC1); /* cmovg/a eax, ecx */
        st_slot(T0, in->dst);
        break;
    }

    case EMU_IR_SETCC: {
        if (in->aux == (uint8_t)EMU_IR_C_ALWAYS) {
            x86_mov_imm32(T0, 1u);
        } else {
            cmp_operands(in->a, in->b);
            x86_setcc_eax(k_setcc[in->aux]);
        }
        st_slot(T0, in->dst);
        break;
    }

#if defined(EMU_IR_LOOP_SHAPE) && EMU_IR_LOOP_SHAPE
    case EMU_IR_KERNEL:
        /*
         * emu_ir_kernel_run(cpu, imm), and its retired instructions
         * added to the count. Lowered ahead of the body (emu_ir_lower),
         * so a back edge does not run it again.
         */
        x86_mov_imm32(X86_ESI, in->imm);
        emu_jit_emit8(0x89);
        emu_jit_emit8(0xEA); /* mov edx, ebp: the count so far */
        emu_jit_emit8(0x48);
        emu_jit_emit8(0x89);
        emu_jit_emit8(0xDF); /* mov rdi, rbx */
        x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)emu_ir_kernel_run);
        x86_call_rax();
        x86_alu_rr(X86_ADD, X86_CNT, X86_EAX);
        break;
#endif

    case EMU_IR_HELPER:
    case EMU_IR_HELPER_TRAP: {
        /*
         * System V: the cpu pointer in rdi, two arguments after it, and
         * `aux` in ecx when it is non-zero (emu_ir.h). rbx holds the cpu
         * pointer and is callee-saved, so it survives the call; every
         * live value is in the frame, so nothing else needs preserving.
         */
        if (t->helpers == NULL || in->imm >= t->helper_count) {
            return false;
        }
        ld_operand(X86_EDX, in->b); /* arg2 */
        ld_operand(X86_ESI, in->a); /* arg1 */
        if (in->aux != 0u) {
            x86_mov_imm32(X86_ECX, in->aux); /* arg3 */
        }
        emu_jit_emit8(0x48);
        emu_jit_emit8(0x89);
        emu_jit_emit8(0xDF); /* mov rdi, rbx */
        x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)t->helpers[in->imm]);
        x86_call_rax();

        if (in->op == (uint8_t)EMU_IR_HELPER_TRAP) {
            /*
             * Non-zero means the helper entered a trap: pc is already in
             * the handler, so the rest of the block must not run.
             */
            x86_alu_rr(X86_TEST, X86_EAX, X86_EAX);
            note_exit(x86_jcc32(X86_CC_NE));
        }
        if (in->dst != EMU_IR_NO_TEMP) {
            st_slot(X86_EAX, in->dst);
        }
        break;
    }

    case EMU_IR_NATIVE: {
        if (t->native == NULL) {
            return false;
        }
        uint8_t *const skip = emit_pred_skip(in);

        x86_mov_imm32(X86_ESI, in->imm);
        emu_jit_emit8(0x48);
        emu_jit_emit8(0x89);
        emu_jit_emit8(0xDF); /* mov rdi, rbx */
        x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)t->native);
        x86_call_rax();
        if (skip != NULL) {
            x86_patch_rel32(skip, emu_jit_here());
        }
        break;
    }

    case EMU_IR_NATIVE_V:
        if (t->native_v == NULL) {
            return false;
        }
        if (in->a == EMU_IR_NO_TEMP) {
            ld_operand(X86_ECX, in->b);
            x86_mov_imm32(X86_EDX, 0xFFFFu);
        } else {
            ld_operand(X86_EDX, in->a);
            ld_operand(X86_ECX, in->b);
        }
        x86_mov_imm32(X86_ESI, in->imm);
        emu_jit_emit8(0x48);
        emu_jit_emit8(0x89);
        emu_jit_emit8(0xDF); /* mov rdi, rbx */
        x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)t->native_v);
        x86_call_rax();
        if (in->dst != EMU_IR_NO_TEMP) {
            st_slot(X86_EAX, in->dst);
        }
        break;

    case EMU_IR_NATIVE_VMEM: {
        const uint32_t h = in->aux & ~EMU_IR_NATIVE_VMEM_LTP;

        if (t->helpers == NULL || h >= t->helper_count) {
            return false;
        }
        ld_operand(X86_EDX, in->a);
        if (in->b == EMU_IR_NO_TEMP) {
            x86_mov_imm32(X86_ECX, 0xFFFFu);
        } else {
            ld_operand(X86_ECX, in->b);
        }
        ld_operand(X86_ESI, in->c);
        emu_jit_emit8(0x48);
        emu_jit_emit8(0x89);
        emu_jit_emit8(0xDF); /* mov rdi, rbx */
        x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)t->helpers[h]);
        x86_call_rax();
        x86_alu_rr(X86_TEST, X86_EAX, X86_EAX);
        note_exit(x86_jcc32(X86_CC_NE));
        break;
    }

    case EMU_IR_EXIT_IF: {
        static const uint8_t k_cc[] = {
            [EMU_IR_C_EQ] = X86_CC_E,   [EMU_IR_C_NE] = X86_CC_NE,
            [EMU_IR_C_LT] = X86_CC_L,   [EMU_IR_C_GE] = X86_CC_GE,
            [EMU_IR_C_LTU] = X86_CC_B,  [EMU_IR_C_GEU] = X86_CC_AE,
            [EMU_IR_C_LE] = X86_CC_LE,  [EMU_IR_C_GT] = X86_CC_G,
            [EMU_IR_C_LEU] = X86_CC_BE, [EMU_IR_C_GTU] = X86_CC_A,
            [EMU_IR_C_MI] = X86_CC_S,   [EMU_IR_C_PL] = X86_CC_NS,
            [EMU_IR_C_VS] = X86_CC_O,   [EMU_IR_C_VC] = X86_CC_NO,
        };
        /*
         * `a` and `b` are compared directly rather than through the
         * guest's flags: a branch on a flagless guest has no flags to
         * consult, and one on a flag machine can use EMU_IR_GETCOND into
         * a temp first.
         */
        cmp_operands(in->a, in->b);
        uint8_t *const not_taken = x86_jcc32((uint8_t)(k_cc[in->aux] ^ 1u));
        if (g_sink.outs && !lower_sunk((uint32_t)(in - g_insns), t)) {
            return false;
        }
        x86_st_cpu_imm32(t->pc_offset, in->imm);
        if (!loop_back(in->imm) && !chain_exit(in->imm)) {
            note_exit(x86_jmp32());
        }
        x86_patch_rel32(not_taken, emu_jit_here());
        break;
    }

    case EMU_IR_RETIRE:
        g_unretired += (in->imm <= 1u) ? 1u : in->imm;
        g_t0_holds = g_t0_avail;
        break;

    case EMU_IR_SETPC:
        if (in->a != EMU_IR_NO_TEMP) {
            const int r = src_reg(in->a);

            x86_st_cpu(r, t->pc_offset);
            g_t0_holds = (r == T0) ? in->a : g_t0_avail;
        } else {
            x86_st_cpu_imm32(t->pc_offset, in->imm);
            g_t0_holds = g_t0_avail;
        }
        break;

    case EMU_IR_EXIT:
        /*
         * Writes pc and *leaves*. Sharing a case with SETPC above -- on
         * the reasoning that both just write pc -- meant a JAL wrote its
         * target and then fell into the pc-after-this-instruction store
         * that follows every instruction, so every jump went to pc + 4.
         * The guest ran, retired instructions and printed nothing.
         */
        if (in->a != EMU_IR_NO_TEMP) {
            ld_operand(T0, in->a); /* and stays there: ibtc_stub's pc */
            x86_st_cpu(T0, t->pc_offset);
        } else {
            x86_st_cpu_imm32(t->pc_offset, in->imm);
        }
        /*
         * A computed target cannot be matched against the block's start
         * at translation time, so only the constant form chains.
         */
        /*
         * A computed one goes to the stub, which finds most of them a
         * block to jump to (emu_jit_ibtc). Only from a block that can
         * chain: one that cannot must leave through its tail.
         */
        if (!emu_ir_exit_is_const(in) && (in->aux & EMU_IR_EXIT_JUMP) != 0u &&
            emu_jit_layout.chainable && ibtc_stub() != NULL) {
            if (g_frame != 0u) {
                emu_jit_emit8(0x48);
                emu_jit_emit8(0x81);
                emu_jit_emit8(0xC4);
                emu_jit_emit32(g_frame); /* add rsp, frame */
            }
            emu_jit_emit8(0xB9); /* mov ecx, stub: below 4 GB */
            emu_jit_emit32((uint32_t)(uintptr_t)ibtc_stub());
            emu_jit_emit8(0xFF);
            emu_jit_emit8(0xE1); /* jmp rcx */
            break;
        }
        if (!emu_ir_exit_is_const(in) ||
            (!loop_back(in->imm) && !chain_exit(in->imm))) {
            note_exit(x86_jmp32());
        }
        break;

    /*
     * Not lowered here. Each needs either a helper call with the host
     * calling convention set up, or a branch whose target is only known
     * once the rest of the block is emitted -- both real work, and both
     * better added with the frontend that first needs them than guessed
     * at now. Returning false discards the block, which the framework
     * already treats exactly as it treats a declined translation.
     */
    /*
     * The memory bit ops need the guest's address translated, which on
     * this emulator means a call to the frontend's load/store helpers --
     * a guest address is not a host address. x86 could otherwise do each
     * of these in a single bts/btr/btc with a memory operand.
     */
    case EMU_IR_LOAD:
    case EMU_IR_STORE:
        return lower_access(in, t);

    case EMU_IR_SPAN:
        if (t->span == NULL) {
            return false;
        }
        lower_span(in, t);
        break;

    case EMU_IR_SPAN_LD: {
        const int pd = phys(in->dst);
        const int rd = (pd >= 0) ? pd : T0;

        x86_ld_disp(rd, span_base(in->a), in->imm, EMU_IR_MEM_SIZE(in->aux),
                    (in->aux & EMU_IR_MEM_SIGNED) != 0u);
        st_slot(rd, in->dst);
        break;
    }

    case EMU_IR_SPAN_ST:
        ld_operand(X86_ECX, in->b); /* T0 may hold it: first */
        x86_st_disp(X86_ECX, span_base(in->a), in->imm, EMU_IR_MEM_SIZE(in->aux));
        break;

    /*
     * The memory bit ops: one IR instruction, three host steps. Read the
     * byte, report the bit *as it was* in Z, write back unless this is
     * the test-only form.
     *
     * The address is spilled because the load call clobbers every
     * scratch register. Z alone moves -- CY, OV and S keep whatever the
     * previous instruction left, which is unlike almost everything else
     * a guest does -- so the flag word is read-modify-written rather
     * than rebuilt.
     */
    case EMU_IR_BITOP_SET:
    case EMU_IR_BITOP_CLR:
    case EMU_IR_BITOP_INV:
    case EMU_IR_BITOP_TST: {
        if (t->load == NULL || t->store == NULL || t->flag_bit[0] == 0u) {
            return false;
        }
        const uint32_t spec = EMU_IR_MEM_AUX(1u, 0u);

        emit_addr(in, X86_ESI);
        st_slot(X86_ESI, SCRATCH_ADDR);
        lea_rcx_slot(SCRATCH_VAL);
        emit_mem_call((const void *)t->load, spec);

        /* edx = 1 << (bit & 7) */
        ld_operand(T1, in->b);
        x86_and_imm8(T1, 7);
        x86_mov_imm32(T2, 1u);
        emu_jit_emit8(0xD3);
        emu_jit_emit8(0xE2); /* shl edx, cl */

        ld_slot(T0, SCRATCH_VAL);
        x86_alu_rr(X86_TEST, T0, T2);
        /*
         * setz, not setnz: Z reports the bit having been *clear*.
         * Computing it from the result instead would make SET1 always
         * clear Z and CLR1 always set it, with the right byte in memory
         * either way.
         */
        emu_jit_emit8(0x0F);
        emu_jit_emit8(0x94);
        emu_jit_emit8(0xC1); /* setz cl */
        x86_movzx8(T1, T1);
        x86_shift_imm(T1, X86_SHL, (uint32_t)__builtin_ctz(t->flag_bit[0]));

        x86_ld_cpu(X86_ESI, t->flags_offset);
        x86_mov_imm32(X86_EDI, ~t->flag_bit[0]);
        x86_alu_rr(X86_AND, X86_ESI, X86_EDI);
        x86_alu_rr(X86_OR, X86_ESI, T1);
        x86_st_cpu(X86_ESI, t->flags_offset);

        if (in->op == (uint8_t)EMU_IR_BITOP_TST) {
            break; /* no write-back, no store fault */
        }

        ld_slot(T0, SCRATCH_VAL);
        if (in->op == (uint8_t)EMU_IR_BITOP_SET) {
            x86_alu_rr(X86_OR, T0, T2);
        } else if (in->op == (uint8_t)EMU_IR_BITOP_INV) {
            x86_alu_rr(X86_XOR, T0, T2);
        } else {
            emu_jit_emit8(0xF7);
            emu_jit_emit8(0xD2); /* not edx */
            x86_alu_rr(X86_AND, T0, T2);
        }
        x86_mov_rr(X86_ECX, T0);
        ld_slot(X86_ESI, SCRATCH_ADDR);
        emit_mem_call((const void *)t->store, spec);
        break;
    }

    case EMU_IR_SELECT: {
        /*
         * Reads the guest's flags, so they have to be brought back into
         * the host's. Only Z is reconstructed: a guest without flags has
         * none to consult and should use EMU_IR_SETCC instead, which is
         * what the flagless frontend does.
         */
        if (in->aux == (uint8_t)EMU_IR_C_ALWAYS) {
            ld_operand(T0, in->a);
            st_slot(T0, in->dst);
            break;
        }
        if (t->flag_bit[0] == 0u || (in->aux != (uint8_t)EMU_IR_C_EQ &&
                                     in->aux != (uint8_t)EMU_IR_C_NE)) {
            return false;
        }
        ld_operand(T0, in->b); /* the false value */
        ld_operand(T1, in->a); /* the true value  */
        x86_ld_cpu(T2, t->flags_offset);
        x86_mov_imm32(X86_ESI, t->flag_bit[0]);
        x86_alu_rr(X86_TEST, T2, X86_ESI);
        emu_jit_emit8(0x0F);
        emu_jit_emit8(in->aux == (uint8_t)EMU_IR_C_EQ ? 0x45u : 0x44u);
        emu_jit_emit8(0xC1); /* cmovnz/cmovz eax, ecx */
        st_slot(T0, in->dst);
        break;
    }

    /*
     * popcnt is SSE4.2 and, unlike lzcnt, has no benign degradation:
     * without the feature `F3 0F B8` is a different encoding, not a
     * slower spelling of the same thing. Declining is correct until
     * something needs it enough to justify a CPUID check or the SWAR
     * sequence.
     */
    case EMU_IR_SMUL16:
        /* each halfword sign-extended, then the two-operand imul */
        ld_operand(T0, in->a);
        ld_operand(T1, in->b);
        if ((in->aux & EMU_IR_SMUL16_AT) != 0u) {
            x86_shift_imm(T0, X86_SAR, 16u);
        } else {
            x86_movsx16(T0, T0);
        }
        if ((in->aux & EMU_IR_SMUL16_BT) != 0u) {
            x86_shift_imm(T1, X86_SAR, 16u);
        } else {
            x86_movsx16(T1, T1);
        }
        emu_jit_emit8(0x0F);
        emu_jit_emit8(0xAF);
        emu_jit_emit8(0xC1); /* imul eax, ecx */
        st_slot(T0, in->dst);
        break;

    /*
     * The two-operand imul, in the destination as ADD is: b and c are read
     * here, so neither can have had its register given to it. The
     * subtraction is c less the product, so there it is c that goes in the
     * destination, and the product in T0.
     */
    case EMU_IR_MUL: {
        const int rd = dst_reg(in->dst);

        mul_operands(rd, in->a, in->b);
        st_slot(rd, in->dst);
        break;
    }

    case EMU_IR_MAC: {
        const bool sub = (in->aux & EMU_IR_MAC_SUB) != 0u;
        int rd = dst_reg(in->dst);

        if (!sub) {
            mul_operands(rd, in->a, in->b);
            alu_operand(X86_ADD, X86_X_ADD, rd, in->c);
        } else {
            mul_operands(T0, in->a, in->b);
            rd = (rd == T0) ? T1 : rd;
            ld_operand(rd, in->c);
            x86_alu_rr(X86_SUB, rd, T0);
        }
        st_slot(rd, in->dst);
        break;
    }

    case EMU_IR_QADD:
    case EMU_IR_QSUB:
        /*
         * The sum or difference, and where it overflowed the bound on a's
         * side: a sum overflows only with both signs a's, a difference
         * only with b's the other, so either way the result saturates
         * towards a's sign -- (a >> 31) ^ 0x7FFFFFFF, 0x80000000 for a
         * negative a. Computed first: the add's OF is what cmovo reads,
         * and nothing may come between.
         */
        ld_operand(T0, in->a);
        ld_operand(T1, in->b);
        x86_mov_rr(T2, T0);
        x86_shift_imm(T2, X86_SAR, 31u);
        x86_alu_imm32(X86_X_XOR, T2, 0x7FFFFFFFu);
        x86_alu_rr((in->op == (uint8_t)EMU_IR_QADD) ? X86_ADD : X86_SUB, T0, T1);
        emu_jit_emit8(0x0F);
        emu_jit_emit8(0x40);
        emu_jit_emit8(0xC2); /* cmovo eax, edx */
        st_slot(T0, in->dst);
        break;

    case EMU_IR_MULHS:
    case EMU_IR_MULHU: {
        /*
         * The one-operand form: it multiplies eax by the operand and
         * writes the full 64-bit product to edx:eax. The two-operand imul
         * gives only the low half, which is MUL's.
         */
        ld_operand(T0, in->a);
        ld_operand(T1, in->b);
        emu_jit_emit8(0xF7);
        emu_jit_emit8((uint8_t)((in->op == (uint8_t)EMU_IR_MULHU)
                                    ? 0xE1u /* mul  ecx */
                                    : 0xE9u)); /* imul ecx */
        x86_mov_rr(T0, T2); /* the high half */
        st_slot(T0, in->dst);
        break;
    }

    case EMU_IR_DIVS:
    case EMU_IR_DIVU:
    case EMU_IR_REMS:
    case EMU_IR_REMU: {
        /*
         * The same shape as the multiplies above, and the same fixed
         * pair: the one-operand form divides edx:eax by the operand and
         * leaves the quotient in eax and the remainder in edx.
         *
         * **The dividend's upper half has to be set up, and the two
         * signednesses do it differently.** CDQ sign-extends eax into
         * edx, which is what idiv needs; div needs edx zeroed outright.
         * Getting that wrong does not compute a wrong answer, it raises
         * #DE for a quotient that does not fit.
         *
         * Nothing here guards the divisor. EMU_IR_DIV* are defined as
         * host divides with the precondition that the divisor is
         * non-zero and the signed case is not INT_MIN / -1 -- the
         * frontend normalises, once, rather than each backend doing it
         * again.
         */
        const bool sgn =
            (in->op == (uint8_t)EMU_IR_DIVS || in->op == (uint8_t)EMU_IR_REMS);

        ld_operand(T0, in->a);
        ld_operand(T1, in->b);
        if (sgn) {
            emu_jit_emit8(0x99); /* cdq */
        } else {
            x86_alu_rr(0x31u, T2, T2); /* xor edx, edx */
        }
        emu_jit_emit8(0xF7);
        emu_jit_emit8((uint8_t)(sgn ? 0xF9u /* idiv ecx */
                                    : 0xF1u)); /* div  ecx */
        if (in->op == (uint8_t)EMU_IR_REMS || in->op == (uint8_t)EMU_IR_REMU) {
            x86_mov_rr(T0, T2); /* the remainder */
        }
        st_slot(T0, in->dst);
        break;
    }

    /*
     * Rotate left by a constant. x86 has ROL, so this is one
     * instruction -- and unlike ARM there is no boundary to get wrong:
     * the count is masked to five bits for a 32-bit operand, so a
     * rotation by zero is a genuine no-op rather than ARM's RRX. The
     * move that puts the source in rd has already happened.
     *
     * Worth doing because the guest that executes rotations executes a
     * lot of them: SHA-256's Sigma functions are three `rori` each, and
     * tests/guest/crypto.c retires 21,710 of them in a 500k window --
     * 4.34%, the eighth most common instruction, and larger than
     * CoreMark's entire multiply share. Every one of them declined the
     * whole block before this.
     */
    case EMU_IR_ROTLI: {
        const int rd = dst_reg(in->dst);

        ld_operand(rd, in->a);
        x86_shift_imm(rd, X86_ROL, in->imm & 31u);
        st_slot(rd, in->dst);
        break;
    }

#if EMU_IR_VECTOR
    case EMU_IR_VOP:
    case EMU_IR_VOPM:
        if (!emu_ir_can_lower((emu_ir_op_t)in->op, in->aux) ||
            t->vreg_offset == NULL) {
            return false;
        }
        lower_vop(in, t);
        break;

    case EMU_IR_VMEM:
        if (t->vreg_offset == NULL || t->helpers == NULL ||
            in->aux >= t->helper_count) {
            return false;
        }
        lower_vmem(in, t);
        break;

    case EMU_IR_VRED:
        if (!emu_ir_can_lower(EMU_IR_VRED, in->aux) || t->vreg_offset == NULL) {
            return false;
        }
        lower_vred(in, t);
        break;

    case EMU_IR_VCMP:
        if (!emu_ir_can_lower(EMU_IR_VCMP, in->aux) || t->vreg_offset == NULL) {
            return false;
        }
        lower_vcmp(in, t);
        break;

    case EMU_IR_VFCMP:
        if (!emu_ir_can_lower(EMU_IR_VFCMP, in->aux) || t->vreg_offset == NULL) {
            return false;
        }
        lower_vfcmp(in, t);
        break;

    case EMU_IR_VMLOG:
        if (!emu_ir_can_lower(EMU_IR_VMLOG, in->aux) || t->vreg_offset == NULL) {
            return false;
        }
        lower_vmlog(in, t);
        break;

    case EMU_IR_VMSCAN:
        if (!emu_ir_can_lower(EMU_IR_VMSCAN, in->aux) || t->vreg_offset == NULL) {
            return false;
        }
        lower_vmscan(in, t);
        break;

    case EMU_IR_VIOTA:
        if (!emu_ir_can_lower(EMU_IR_VIOTA, in->aux) || t->vreg_offset == NULL) {
            return false;
        }
        lower_viota(in, t);
        break;

    case EMU_IR_VMEMS:
        if (t->vreg_offset == NULL || t->helpers == NULL ||
            in->aux >= t->helper_count) {
            return false;
        }
        lower_vmems(in, t);
        break;

    case EMU_IR_VFOP:
        if (!emu_ir_can_lower(EMU_IR_VFOP, in->aux) || t->vreg_offset == NULL ||
            t->vfop == NULL) {
            return false;
        }
        lower_vfop(in, t);
        break;

    case EMU_IR_VFRED:
        if (!emu_ir_can_lower(EMU_IR_VFRED, in->aux) || t->vreg_offset == NULL ||
            t->vfop == NULL) {
            return false;
        }
        lower_vfred(in, t);
        break;

    case EMU_IR_VFN: /* the file's registers one after another */
        if (!emu_ir_can_lower(EMU_IR_VFN, in->aux) || t->vreg_offset == NULL ||
            t->vreg_offset(31u) != t->vreg_offset(0u) + 31u * EMU_IR_VREG_BYTES) {
            return false;
        }
        lower_vfn(in, t);
        break;

    case EMU_IR_VTOX:
    case EMU_IR_XTOV:
        if (!emu_ir_can_lower((emu_ir_op_t)in->op, in->aux) || t->vreg_offset == NULL) {
            return false;
        }
        if (in->op == (uint8_t)EMU_IR_VTOX) {
            lower_vtox(in, t);
        } else {
            lower_xtov(in, t);
        }
        break;
#endif

    /*
     * The AES S-box: the byte in all sixteen lanes, then AESENCLAST (or
     * AESDECLAST) with a zero round key. A state that is one byte
     * everywhere is its own ShiftRows, so every lane comes out as the
     * S-box of that byte, and lane 0 is read back. Constant time, as AES-NI
     * is -- which is what RISC-V's Zkt asks of aes32.
     */
    case EMU_IR_AESSB:
        if (!emu_ir_can_lower(EMU_IR_AESSB, in->aux)) {
            return false;
        }
        ld_operand(T0, in->a);
        x86_alu_imm32(4u, T0, 0xFFu); /* and eax, 0xff */
        x86_imul_imm32(T0, 0x01010101u); /* the byte in all four */
        x86_movd_to_xmm(X86_XMM0, T0);
        x86_pshufd(X86_XMM0, X86_XMM0, 0x00u); /* ...and all sixteen */
        x86_pxor(X86_XMM1, X86_XMM1); /* the round key */
        x86_sse_0f38((in->aux != 0u) ? X86_AESDECLAST : X86_AESENCLAST,
                     X86_XMM0, X86_XMM1);
        x86_movd_from_xmm(T0, X86_XMM0);
        x86_alu_imm32(4u, T0, 0xFFu);
        st_slot(T0, in->dst);
        break;

    /*
     * SM4's S-box: AES's between two affine maps (emu_sm4_affine,
     * scripts/sm4-affine.py), each the byte's two nibbles looked up with
     * PSHUFB and XORed -- a shuffle within a register, not a load at an
     * address the byte chose, so the time is the same for every byte
     * (Zkt). Lane 0 is all that is read: AES's ShiftRows leaves it where
     * it is, and the other lanes' table[0] and junk go unread.
     */
    case EMU_IR_SM4SB:
        if (!emu_ir_can_lower(EMU_IR_SM4SB, in->aux)) {
            return false;
        }
        ld_operand(T0, in->a);
        x86_mov_imm64(T1, (uint64_t)(uintptr_t)emu_sm4_affine);
        sm4_affine(0u);
        x86_pxor(X86_XMM1, X86_XMM1); /* the round key */
        x86_sse_0f38(X86_AESENCLAST, X86_XMM0, X86_XMM1);
        x86_movd_from_xmm(T0, X86_XMM0);
        sm4_affine(32u);
        x86_movd_from_xmm(T0, X86_XMM0);
        x86_alu_imm32(4u, T0, 0xFFu);
        st_slot(T0, in->dst);
        break;

    /* The 64-bit carry-less product, and the 32 bits aux names. */
    case EMU_IR_CLMUL:
        if (!emu_ir_can_lower(EMU_IR_CLMUL, in->aux)) {
            return false;
        }
        ld_operand(T0, in->a);
        ld_operand(T1, in->b);
        x86_movd_to_xmm(X86_XMM0, T0);
        x86_movd_to_xmm(X86_XMM1, T1);
        x86_pclmulqdq(X86_XMM0, X86_XMM1, 0x00u);
        x86_movq_from_xmm(T0, X86_XMM0);
        if (in->aux != 0u) {
            x86_shr64_imm(T0, (in->aux == 1u) ? 32u : 31u);
        }
        /*
         * mov eax, eax: the upper half to zero. st_slot may leave the
         * value in rax for the next instruction, and a temp's register
         * is read whole wherever an address is formed from it.
         */
        x86_mov_rr(T0, T0);
        st_slot(T0, in->dst);
        break;

    case EMU_IR_POPCNT: {
        const int rd = dst_reg(in->dst);

        if (!can_popcnt()) {
            return false;
        }
        /* 64 bits of it, the high half zero as every 32-bit load leaves it */
        ld_operand(T0, in->a);
        x86_popcnt64(rd, T0);
        st_slot(rd, in->dst);
        break;
    }

    case EMU_IR_FMIN:
    case EMU_IR_FMAX:
    case EMU_IR_FCLASS:
    default:
        return false;
    }
    return true;
}

/*
 * Out of insn `at`, an access's slow path or an exit that is taken, the
 * writes that were kept for it (emu_ir_sink), in the block's order.
 */
static bool lower_sunk(uint32_t at, const emu_ir_target_t *t)
{
    g_t0_holds = EMU_IR_NO_TEMP;
    for (uint32_t i = 0; i < at; i++) {
        if (emu_ir_sunk(&g_sink, i) && g_sink.until[i] >= at &&
            !lower_one(&g_insns[i], t)) {
            return false;
        }
    }
    g_t0_first = false;
    g_t0_holds = EMU_IR_NO_TEMP; /* what they loaded, on that path alone */
    return true;
}

/*
 * The slow path of an access: the image, where the block is armed for it
 * and the RAM window's bound sent it here; or the target's function, before
 * which the guest's state is made what it is at this instruction.
 */
static bool far_path(const far_t *f, const emu_ir_target_t *t)
{
    const emu_ir_insn_t *const in = &g_insns[f->insn];
    const bool store = in->op == (uint8_t)EMU_IR_STORE;
    const uint32_t sz = EMU_IR_MEM_SIZE(in->aux);
    const int pd = store ? -1 : phys(in->dst);
    uint32_t k = 0u;

    g_dead_store = EMU_IR_NO_TEMP;
    if (g_has_rom && !store && f->inlined) {
        /*
         * Not guest RAM: the image. Only the window's branch comes here --
         * a misaligned access is misaligned in the image too. Under the TLB
         * there is no RAM window and so no image window either: see
         * emu_ir_rom_window.
         */
        uint8_t *miss[2];

        x86_patch_rel32(f->from[0], emu_jit_here());
        k = 1u;

        const uint32_t n = emit_window_guard(&g_rom, X86_ESI, sz, miss);

        x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)g_rom.host);
        if (!x86_ld_idx((pd >= 0) ? pd : T0, X86_EAX, X86_EDX, sz,
                        (in->aux & EMU_IR_MEM_SIGNED) != 0u)) {
            return false;
        }
        if (pd < 0 && !f->t0_only) {
            x86_st_rsp(T0, slot(in->dst));
        }
        x86_patch_rel32(x86_jmp32(), f->back);
        for (uint32_t m = 0; m < n; m++) {
            patch_short(miss[m], emu_jit_here());
        }
    }
    for (; k < f->nfrom; k++) {
        x86_patch_rel32(f->from[k], emu_jit_here());
    }

    if (!lower_sunk(f->insn, t)) {
        return false;
    }
    emit_addr(in, X86_ESI);
    if (store) {
        ld_operand(X86_ECX, in->b);
        emit_mem_fn((const void *)t->store, in->aux);
    } else {
        lea_rcx_slot((pd >= 0) ? SCRATCH_VAL : in->dst);
        emit_mem_fn((const void *)t->load, in->aux);
    }
    x86_alu_rr(X86_TEST, X86_EAX, X86_EAX);
    if (f->unretired == 0u) {
        note_exit(x86_jcc32(X86_CC_NE));
    } else {
        uint8_t *const on = x86_jcc8(X86_CC_E);

        count_out(f->unretired);
        note_exit(x86_jmp32());
        patch_short(on, emu_jit_here());
    }
    if (!store) {
        ld_slot((pd >= 0) ? pd : T0, (pd >= 0) ? SCRATCH_VAL : in->dst);
    }
    x86_patch_rel32(x86_jmp32(), f->back);
    return true;
}

bool emu_ir_lower(const emu_ir_block_t *b, const emu_ir_target_t *t)
{
    if (b->overflow) {
        return false;
    }

    /*
     * Reserve the frame. System V wants rsp 16-byte aligned at a call,
     * and x86_prologue has already brought it there, so the reservation
     * has to keep it aligned -- getting this wrong does not fault in the
     * emitted code, it faults inside whatever libc routine a helper
     * eventually reaches that uses an aligned SSE store.
     */
    g_ntemps = (uint16_t)b->next_temp;
    g_t0_holds = EMU_IR_NO_TEMP;
    g_dead_store = EMU_IR_NO_TEMP;
    g_cap_ok = (!t->count_events || t->count_horizon != NULL) &&
               emu_jit_code_bytes() >= emu_jit_cap_min;

    /*
     * **A uniform save set, so a chained block's epilogue matches
     * whichever block's prologue actually ran.** A chain enters the
     * successor past its prologue, so the pops at the end undo pushes
     * made by a *different* block, and a variable count would leave the
     * stack out of step by however much the two disagreed.
     *
     * Set here, before the frame is sized, because the frame's
     * alignment pad is chosen from this count: computing the pad from
     * the allocator's number and then pushing a different one misaligns
     * rsp by 8, which does not fault in the emitted code -- it faults
     * inside whatever libc routine a helper reaches that uses an
     * aligned SSE store.
     */
    (void)emu_ir_sink(b, t, true, &g_sink);
    (void)emu_ir_regalloc(b, X86_ALLOC_REGS, false, &g_sink, g_reg);
    g_nfar = 0u;
    g_unretired = 0u;
    for (uint32_t n = 0; n < g_ntemps && n < EMU_IR_MAX_TEMPS; n++) {
        g_const[n] = NULL;
    }
    for (uint32_t i = 0; i < b->count; i++) {
        const emu_ir_insn_t *const in = &b->insn[i];

        if (!in->dead && in->op == (uint8_t)EMU_IR_CONST &&
            in->dst < EMU_IR_MAX_TEMPS) {
            g_const[in->dst] = &in->imm;
        }
    }
    g_nsaved = X86_ALLOC_REGS;

    /*
     * Does this block touch the FP unit? Asked once, because everything
     * MXCSR costs -- saving it, clearing the sticky bits, reading them
     * back and handing them to the frontend -- is paid per block and
     * must not be paid by the blocks that never look at a float.
     */
    g_has_fp = false;
    /*
     * Found here, before the prologue decides whether the block may
     * chain -- which it may not, since every exit must pass through the
     * flag accumulation in the tail.
     *
     * An FPUT alone does not count: it is a register write, and needs
     * neither MXCSR nor the tail. It used to, when the tail's fp_flags
     * call was how RV32 marked FS Dirty, and so blocks that only moved
     * floats could not chain (fuzz-rv32-jit, on c.flw then jal: one
     * that did skipped the call). RV32 marks FS in the block itself now,
     * at its first f write (`fput` in rv_ir.c).
     */
    for (uint32_t i = 0; i < b->count; i++) {
        if (b->insn[i].dead) {
            continue;
        }
        if ((b->insn[i].op >= (uint8_t)EMU_IR_FADD &&
             b->insn[i].op <= (uint8_t)EMU_IR_FCLASS) ||
            b->insn[i].op == (uint8_t)EMU_IR_VFOP ||
            b->insn[i].op == (uint8_t)EMU_IR_VFCMP ||
            b->insn[i].op == (uint8_t)EMU_IR_VFRED) {
            g_has_fp = true;
        }
    }
    if (g_has_fp && (t->fp_flags == NULL || t->freg_offset == NULL)) {
        return false;
    }
    if (g_has_fp) {
        fe_map_init();
    }

    /*
     * The frame, with the pad an odd number of saved registers needs.
     *
     * x86_prologue pushes them after its own alignment adjustment, so
     * each one moves rsp by 8 and an odd count leaves it 8 out of step
     * with what System V wants at a call. Getting this wrong does not
     * fault in the emitted code -- it faults inside whatever libc
     * routine a helper eventually reaches that uses an aligned SSE
     * store, which is a long way from the cause.
     */
    uint32_t frame = (((b->next_temp + 6u) * 4u) + 15u) & ~15u;

    if ((g_nsaved & 1u) != 0u) {
        frame += 8u;
    }

    g_nexits = 0u;
    g_exits_lost = false;
    g_short_lost = false;
    g_has_fast = b->has_fast;
    g_fast = b->fast;
    g_has_dtlb = !b->has_fast && b->has_dtlb;
    g_align_max = t->align_max;
    g_dtlb = b->dtlb;
    g_has_rom = b->has_fast && b->has_rom;
    g_rom = b->rom;
    g_block_start = emu_jit_here();
    g_nexits_nf = 0u;
    /*
     * The links are this function's output: a caller that lowers block
     * after block without the framework's reset (test_ir, fuzz-ir) must
     * not have the last block's sites patched into this one.
     */
    emu_jit_layout.nlink = 0u;
    emu_jit_layout.unlinked = 0u;
    g_body = NULL;
    g_start_pc = b->start_pc;
    g_has_start_pc = true;

    /*
     * The block prologue belongs here rather than in the caller, so that
     * jit.c names no host at all. It was the last thing in the pipeline
     * that did.
     */
    x86_prologue(g_nsaved);
    g_frame = frame;
    /*
     * Where a predecessor jumps in: past the prologue, at this block's
     * own frame setup. Blocks that touch the FP unit are not chainable,
     * because every exit of theirs must pass through the flag
     * accumulation in the tail and a chained one would skip it.
     */
    emu_jit_layout.chain_entry = (uint32_t)(emu_jit_here() - g_block_start);
    emu_jit_layout.chainable = !g_has_fp;

    if (frame != 0u) {
        emu_jit_emit8(0x48);
        emu_jit_emit8(0x81);
        emu_jit_emit8(0xEC);
        emu_jit_emit32(frame); /* sub rsp, imm32 */
    }

    if (g_has_fp) {
        /*
         * Take ownership of MXCSR for the length of the block: keep the
         * caller's, and run under one this backend *states* rather than
         * derives. 0x1F80 is every field the guests have a rule about:
         *
         *   sticky bits clear. The guest's flags are sticky too, so
         *       re-reporting one is idempotent -- but a guest that
         *       clears its own and then runs an operation raising none
         *       would still see the host's leftovers, and there is no
         *       other point at which they get cleared.
         *   RC nearest. emu_ir_can_lower promises this backend emits
         *       arithmetic only for round-to-nearest, and that is a
         *       promise only if the block sets it rather than hoping.
         *   FTZ and DAZ clear. Both guests define subnormals as ordinary
         *       values, exactly as the Thumb-2 backend's FZ note says;
         *       flushing would turn the smallest results into zero and
         *       raise the wrong flag doing it.
         *   the masks set, so nothing emitted here can trap.
         *
         * Deriving it from the caller's got the first two right and left
         * the other two to whatever the process happened to be running
         * under -- which is 0x1F80 for a plain C program and is not for
         * one linked against a library that has set FTZ. A default that
         * holds only while nobody exercises it is not a default.
         */
        x86_stmxcsr(slot(SCRATCH_MXOLD));
        x86_mov_imm32(T0, 0x1F80u);
        x86_st_rsp(T0, slot(SCRATCH_MXCUR));
        x86_ldmxcsr(slot(SCRATCH_MXCUR));
    }

    /*
     * The body starts here: after the frame and any mode setup, before
     * the first guest instruction. A back edge jumps to this, not to the
     * block's entry, because the frame is already established and
     * re-running the prologue would push it a second time.
     */
#if defined(EMU_JIT_LOOP_CENSUS) && EMU_JIT_LOOP_CENSUS
    if (emu_ir_census_cur != NULL) {
        census_inc(&emu_ir_census_cur->entries); /* past the chain entry */
    }
#endif
    /*
     * A loop kernel goes ahead of the body: run once an entry, not at
     * every back edge (EMU_IR_KERNEL).
     */
    uint32_t first = 0u;

    while (first < b->count && b->insn[first].op == (uint8_t)EMU_IR_KERNEL) {
        if (!lower_one(&b->insn[first], t)) {
            return false;
        }
        first++;
    }
    g_body = emu_jit_here();

    bool ends_in_exit = false;

    g_insns = b->insn;
    g_pred = NULL;
    for (uint32_t i = first; i < b->count; i++) {
        if (b->insn[i].dead || emu_ir_sunk(&g_sink, i)) {
            continue; /* a sunk one is far_path's */
        }
        g_at = i;
        ends_in_exit = b->insn[i].op == (uint8_t)EMU_IR_EXIT;
        if (g_sink.until[i] == EMU_IR_SINK_BARRIER) {
            count_out(g_unretired);
            g_unretired = 0u;
        }
        /*
         * Decide before lowering whether this instruction's store can be
         * skipped: its value must have exactly one reader, and that
         * reader must be the next live instruction taking it in T0.
         */
        g_dead_store = EMU_IR_NO_TEMP;
        if (b->insn[i].dst != EMU_IR_NO_TEMP && b->insn[i].uses == 1u) {
            uint32_t j = i + 1u;

            while (j < b->count &&
                   (leaves_t0(&b->insn[j]) || emu_ir_sunk(&g_sink, j))) {
                j++;
            }
            if (j < b->count && is_pred(&b->insn[i], &b->insn[j])) {
                g_pred = &b->insn[i]; /* the access compares */
                continue;
            }
            if (j < b->count && b->insn[j].a == b->insn[i].dst &&
                reads_a_in_t0(b->insn[j].op)) {
                g_dead_store = b->insn[i].dst;
            }
        }

#if defined(EMU_JIT_LOOP_CENSUS) && EMU_JIT_LOOP_CENSUS
        if (emu_ir_swap_slot[i] != NULL) {
            census_count(emu_ir_swap_slot[i]);
        }
#endif
#if EMU_JIT_BYTE_STATS
        uint8_t *const at = emu_jit_here();
#endif
        if (!lower_one(&b->insn[i], t)) {
            emu_ir_note_refused(b->insn[i].op, b->insn[i].aux);
            return false;
        }
#if EMU_JIT_BYTE_STATS
        emu_ir_bytes_op(b->insn[i].op, (uint32_t)(emu_jit_here() - at));
#endif
        if (emu_jit_overflowed()) {
            return false;
        }
    }

    /* A block that ends with no exit falls into the tail, past these. */
    count_out(g_unretired);
    if (g_nfar != 0u && !ends_in_exit) {
        note_exit(x86_jmp32());
    }
    for (uint32_t i = 0; i < g_nfar; i++) {
        if (!far_path(&g_far[i], t)) {
            return false;
        }
    }

    /*
     * Every early exit lands here, *before* the frame teardown, so all
     * paths undo the same rsp adjustment. Jumping straight to the
     * caller's epilogue instead would leave rsp low and return to
     * whatever the frame happened to contain.
     */
    for (uint32_t i = 0; i < g_nexits; i++) {
        x86_patch_rel32(g_exits[i], emu_jit_here());
    }

    if (g_has_fp) {
        /*
         * One accumulation of the block's flags, on the single path
         * every exit takes -- which is why the early exits are patched
         * to land above this rather than at the return.
         *
         * ebp holds the retired count and is callee-saved, so it
         * survives the call; eax is loaded from it afterwards by
         * x86_epilogue.
         */
        x86_stmxcsr(slot(SCRATCH_MXCUR));
        ld_slot(T0, SCRATCH_MXCUR);
        x86_and_imm8(T0, 0x3F);
        x86_mov_imm64(X86_ECX, (uint64_t)(uintptr_t)g_fe_map);
        x86_movzx8_idx(X86_ESI, X86_ECX, T0);
        emu_jit_emit8(0x48);
        emu_jit_emit8(0x89);
        emu_jit_emit8(0xDF); /* mov rdi, rbx */
        x86_mov_imm64(X86_EAX, (uint64_t)(uintptr_t)t->fp_flags);
        x86_call_rax();
        x86_ldmxcsr(slot(SCRATCH_MXOLD));
    }

    if (frame != 0u) {
        emu_jit_emit8(0x48);
        emu_jit_emit8(0x81);
        emu_jit_emit8(0xC4);
        emu_jit_emit32(frame); /* add rsp, imm32 */
    }
    /*
     * Past the teardown: where an exit that has already undone its own
     * frame rejoins, and what the framework aims a chained jump back at
     * when it unlinks one.
     *
     * Leaving this out is not a subtle failure. The chained exits'
     * jumps are never patched at all, so they carry whatever
     * displacement the buffer happened to hold -- every JIT test
     * segfaulted immediately.
     */
    emu_jit_layout.tail = (uint32_t)(emu_jit_here() - g_block_start);
    for (uint32_t i = 0; i < g_nexits_nf; i++) {
        x86_patch_rel32(g_exits_nf[i], emu_jit_here());
    }
    x86_epilogue(g_nsaved);

    /*
     * Where an exit not yet linked goes: the same return, with
     * EMU_JIT_RET_UNLINKED in the count, so that the dispatcher looks for
     * an exit to link after this return and no other.
     */
    if (emu_jit_layout.nlink != 0u) {
        uint8_t *const tail = g_block_start + emu_jit_layout.tail;
        uint8_t *const unlinked = emu_jit_here();

        x86_alu_imm32(1u, X86_CNT, EMU_JIT_RET_UNLINKED); /* or ebp, flag */
        x86_patch_rel32(x86_jmp32(), tail);
        emu_jit_layout.unlinked = (uint16_t)(unlinked - tail);
        for (uint32_t k = 0; k < emu_jit_layout.nlink; k++) {
            x86_patch_rel32(g_block_start + emu_jit_layout.link_site[k],
                            unlinked);
        }
    }
    return !emu_jit_overflowed() && !g_exits_lost && !g_short_lost;
}

#endif /* EMU_HOST_JIT_X86_64 */
