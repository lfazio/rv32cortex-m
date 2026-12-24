/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_x86_64.h - x86-64 instruction encoding, for any frontend.
 *
 * The third axis of a JIT, after "which guest ISA" and "the framework":
 * how to spell an instruction on this host. Nothing here knows what is
 * being translated, which is what lets the RV32 and G4MH backends share
 * it -- they emit the same `mov`, `add` and `jcc`, and only differ in
 * which guest register those refer to.
 *
 * Encodings follow Intel SDM Vol 2A/2B (docs/x86_64/). All sixteen
 * registers are encodable: the emitters add a REX prefix when, and only
 * when, one is needed. A redundant 0x40 is legal but costs a byte on
 * every instruction, and on the target that shares its code cache with
 * the guest, bytes are the currency.
 *
 * The System V ABI is the other thing this file owns, because getting it
 * wrong does not fault in the emitted code -- it faults much later inside
 * whatever libc routine a helper eventually reaches and uses an aligned
 * SSE store.
 */
#ifndef EMU_X86_64_H
#define EMU_X86_64_H

#include "emu_jit.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    X86_EAX = 0,
    X86_ECX = 1,
    X86_EDX = 2,
    X86_EBX = 3,
    X86_ESP = 4,
    X86_EBP = 5,
    X86_ESI = 6,
    X86_EDI = 7,
    /*
     * The extended registers. Reaching these costs a REX prefix, which
     * the encoders emit only when one is actually required -- but they
     * are the only registers a future allocator can use here, since rbx,
     * rbp and rsp are all spoken for.
     */
    X86_R8 = 8,
    X86_R9 = 9,
    X86_R10 = 10,
    X86_R11 = 11,
    X86_R12 = 12,
    X86_R13 = 13,
    X86_R14 = 14,
    X86_R15 = 15
};

/*
 * Where a translated block keeps its two live values.
 *
 * rbx holds the emu_cpu_t pointer and rbp the retired count, and both are
 * callee-saved in System V -- which is the whole reason they were chosen:
 * they survive a call to a helper without the block saving them.
 */
#define X86_CPU X86_EBX
#define X86_CNT X86_EBP

/* ALU opcodes for the r/m32, r32 direction (dst op= src). */
#define X86_ADD 0x01u
#define X86_OR 0x09u
#define X86_AND 0x21u
#define X86_SUB 0x29u
#define X86_XOR 0x31u
#define X86_CMP 0x39u
#define X86_TEST 0x85u

/*
 * The same operations as a /digit for the 0x81 group -- ALU r/m32,
 * imm32. A different encoding space from the byte above, which is why
 * these are separate constants rather than a shift of those: 0x81 /0 is
 * ADD and 0x01 is also ADD, and nothing in the numbers says so.
 */
#define X86_X_ADD 0u
#define X86_X_OR 1u
#define X86_X_AND 4u
#define X86_X_SUB 5u
#define X86_X_XOR 6u
#define X86_X_CMP 7u

/* Shift extensions for the /n field: 4 shl, 5 shr, 7 sar. */
#define X86_SHL 4u
#define X86_SHR 5u
#define X86_SAR 7u

/* Condition codes, as the second byte of a 0x0F-prefixed jcc/setcc. */
#define X86_CC_E 0x84u
#define X86_CC_NE 0x85u
#define X86_CC_L 0x8Cu
#define X86_CC_GE 0x8Du
#define X86_CC_B 0x82u
#define X86_CC_AE 0x83u
#define X86_CC_LE 0x8Eu
#define X86_CC_G 0x8Fu
#define X86_CC_O 0x80u
#define X86_CC_NO 0x81u
#define X86_CC_S 0x88u
#define X86_CC_NS 0x89u
#define X86_CC_BE 0x86u
#define X86_CC_A 0x87u
/* Parity, which after a ucomiss is set exactly for an unordered compare. */
#define X86_CC_P 0x8Au
#define X86_CC_NP 0x8Bu
/*
 * setcc from the matching jcc: `jcc rel32` is 0F 80+cc and `setcc r/m8` is
 * 0F 90+cc, so the conversion *adds* 0x10. Subtracting instead turns setl
 * into 0F 7C, which is not a jump or a set but an SSE encoding -- the
 * emitted block dies on SIGILL rather than computing the wrong answer,
 * which at least fails loudly.
 */
#define X86_SET(cc) (uint8_t)((cc) + 0x10u)

/* --- memory, relative to the cpu pointer -------------------------- */

void x86_ld_cpu(int dst, uint32_t disp); /* mov r32, [rbx + disp] */
void x86_st_cpu(int src, uint32_t disp); /* mov [rbx + disp], r32 */

/* --- registers and immediates ------------------------------------- */

void x86_mov_rr(int dst, int src);
void x86_mov_imm32(int dst, uint32_t imm);
void x86_mov_imm64(int dst, uint64_t imm); /* helper addresses only */

void x86_alu_rr(uint8_t op, int dst, int src);
/* dst <op>= [rsp + disp]; see the note in encode.c on the direction bit. */
void x86_alu_slot(uint8_t op, int dst, uint32_t disp);

/* The temp frame: mov reg, [rsp + disp32] and back. */
void x86_ld_rsp(int reg, uint32_t disp);
void x86_st_rsp(int reg, uint32_t disp);

/*
 * SSE, for the floating-point class. Scalar single only, and only
 * xmm0/xmm1 -- an FP value lives in an integer temp as its bit pattern
 * and comes into a register solely to be operated on.
 */
#define X86_XMM0 0
#define X86_XMM1 1
#define X86_XMM2 2
#define X86_XMM3 3
#define X86_XMM4 4
#define X86_XMM5 5
#define X86_XMM6 6
#define X86_XMM7 7

/* F3 0F xx opcodes for the scalar-single group. */
#define X86_ADDSS 0x58u
#define X86_MULSS 0x59u
#define X86_SUBSS 0x5Cu
#define X86_DIVSS 0x5Eu
#define X86_SQRTSS 0x51u

void x86_movd_to_xmm(int xmm, int gpr);
void x86_movd_from_xmm(int gpr, int xmm);

/*
 * AES-NI and PCLMULQDQ, and what they need around them -- emitted only
 * where the CPU has them (EMU_IR_AESSB, EMU_IR_CLMUL).
 */
#define X86_PSHUFB 0x00 /* 66 0F 38 00 */
#define X86_AESENCLAST 0xDDu
#define X86_AESDECLAST 0xDFu
void x86_sse_0f38(uint8_t op, int dst, int src);
void x86_pclmulqdq(int dst, int src, uint8_t imm);
void x86_pshufd(int dst, int src, uint8_t imm);
void x86_pxor(int dst, int src);
void x86_movdqu_load(int xmm, int base, uint8_t disp);
void x86_movq_from_xmm(int gpr, int xmm);
void x86_movdqu_ld_cpu(int xmm, uint32_t disp);
void x86_movdqu_st_cpu(uint32_t disp, int xmm);
void x86_movdqu_ld_reg(int xmm, int base);
void x86_sse_66(uint8_t op, int dst, int src);
void x86_pinsr(uint32_t bytes, int xmm, int gpr, uint8_t lane);
void x86_sub64_rr(int dst, int src);
void x86_movdqu_store(int base, uint8_t disp, int xmm);
void x86_add64_rr(int dst, int src);
void x86_movzx_cpu(int dst, uint32_t disp, bool word);
void x86_pmovmskb(int gpr, int xmm);
void x86_popcnt64(int dst, int src);
void x86_bsf64(int dst, int src);
void x86_st_cpu_imm32(uint32_t disp, uint32_t imm);
void x86_sse_shift_imm(uint8_t op2, unsigned ext, int xmm, uint8_t imm);
void x86_imul_imm32(int r, uint32_t imm);
void x86_imul_rr(int dst, int src);
void x86_sse_ps(uint8_t op, int dst, int src);
void x86_cmpps(int dst, int src, uint8_t pred);
void x86_shr64_imm(int r, uint8_t n);
void x86_ss_op(uint8_t op2, int dst, int src);
void x86_ucomiss(int a, int b);
void x86_cvt_to_i(int gpr, int xmm, bool truncate);
void x86_cvt_from_i(int xmm, int gpr);
void x86_stmxcsr(uint32_t disp);
void x86_ldmxcsr(uint32_t disp);
void x86_movzx8_idx(int dst, int base, int index);

/*
 * Indexed guest-memory access: base + index, no displacement, for the
 * inlined RAM path. False when the encoding cannot be built -- an index
 * above r7 needs REX.X, which these do not model.
 */
bool x86_ld_idx(int dst, int base, int index, uint32_t size, bool sign);
bool x86_st_idx(int src, int base, int index, uint32_t size);
/*
 * [base + disp32], base any register, for a span and what is in it. Eight
 * bytes too, and four sign-extended to nothing more: a value is 32 bits.
 * A byte stored has to be in a register below 4 or above 7.
 */
void x86_ld_disp(int dst, int base, uint32_t disp, uint32_t size, bool sign);
void x86_st_disp(int src, int base, uint32_t disp, uint32_t size);
void x86_mov64_rr(int dst, int src);
void x86_test64_rr(int a, int b);

/*
 * The two-byte branches, for a forward branch known to land within 127
 * bytes: a guarded access's slow path is the next thing emitted. `cc` is
 * the X86_CC_* constant, the second byte of the long form. The patch
 * returns false, writing nothing, when the target is out of reach -- the
 * caller must then refuse the block rather than run a branch to nowhere.
 */
uint8_t *x86_jcc8(uint8_t cc);
uint8_t *x86_jmp8(void);
bool x86_patch_rel8(uint8_t *slot, const uint8_t *target);

/* test r8, imm8, of the low byte of `reg` -- sil and dil take a REX. */
void x86_test8_imm(int reg, uint8_t imm);
/* cmp byte [rbx + disp32], imm8 */
void x86_cmp8_cpu_imm(uint32_t disp, uint8_t imm);
/*
 * The data TLB probe's two: a 32-bit compare and a 64-bit load at
 * [rbx + idx + disp32], so an entry is reached from its index without
 * forming its address first. `idx` below r8.
 */
void x86_cmp_cpu_idx(int reg, int idx, uint32_t disp);
void x86_ld64_cpu_idx(int dst, int idx, uint32_t disp);


/* The F7 group -- /2 not, /3 neg -- and bswap, for any register. */
void x86_unary(unsigned ext, int reg);
void x86_bswap(int reg);
#define X86_NOT 2u
#define X86_NEG 3u
#define X86_ROL 0u
#define X86_ROR 1u
void x86_add_imm8(int dst, int8_t imm);
void x86_and_imm8(int dst, int8_t imm);

/*
 * ALU with a full 32-bit immediate: `ext` is an X86_X_* /digit.
 *
 * Uses the sign-extended imm8 form when the value fits, which is three
 * bytes rather than six and is most of them -- guest constants cluster
 * hard around small displacements and masks.
 */
void x86_alu_imm32(unsigned ext, int dst, uint32_t imm);

void x86_shift_cl(int dst, unsigned ext);
void x86_shift_imm(int dst, unsigned ext, uint32_t amount);

/*
 * setcc al; movzx eax, al -- a flag turned back into a 0 or 1 in eax.
 * The shortest way to do it that does not branch.
 */
void x86_seto_al(void);
void x86_lahf(void);
void x86_setcc_eax(uint8_t cc);

/* Sign- and zero-extend the low byte or halfword of a register. */
void x86_movsx8(int dst, int src);
void x86_movsx16(int dst, int src);
void x86_movzx8(int dst, int src);
void x86_movzx16(int dst, int src);

/* --- control flow -------------------------------------------------- */

/*
 * Emit a jump with a displacement to be filled in later, and return the
 * address of the four-byte slot. Pair with x86_patch_rel32 once the target
 * is known.
 */
uint8_t *x86_jcc32(uint8_t cc);
uint8_t *x86_jmp32(void);
void x86_patch_rel32(uint8_t *slot, const uint8_t *target);

/*
 * Rewrite the displacement of a jump in code that is already committed
 * -- a chained exit being linked or unlinked, a retired block's entry.
 *
 * Unconditionally. x86_patch_rel32 declines while the emitter has
 * overflowed, because its slot may lie past the end of the buffer; this
 * one's slot is in a finished block, and a patch that quietly does not
 * happen there leaves a jump aimed at code that is about to move.
 */
void x86_write_rel32(uint8_t *slot, const uint8_t *target);

/* call rax, having loaded it with x86_mov_imm64. */
void x86_call_rax(void);

/* --- block frame --------------------------------------------------- */

/*
 * A block is uint32_t (*)(emu_cpu_t *) and returns the guest instructions
 * it retired -- not always the number it contains, since a trapping
 * helper returns early.
 *
 * The stack adjustment is not padding: System V wants rsp 16-byte aligned
 * at a call, entry leaves it 8 past, and two pushes bring it back to 8, so
 * one more 8 is needed before any helper call can be made.
 *
 * `nsaved` names how many of x86_alloc_regs the block uses; they are
 * pushed after that adjustment, so an odd count moves rsp back out of
 * step and the caller's frame reservation has to make it up.
 */
void x86_prologue(uint32_t nsaved);
void x86_epilogue(uint32_t nsaved);

/*
 * The registers the allocator may use, in the order it takes them: all
 * callee-saved, so a value in one survives a helper call with nothing
 * emitted around it.
 */
#define X86_ALLOC_REGS 4u
extern const int x86_alloc_regs[X86_ALLOC_REGS];

/* Add one to the retired count. */
/* cmp reg, imm32 -- for bounding a chained loop against the retired count. */
void x86_cmp_imm32(int reg, uint32_t imm);

void x86_count_one(void);

/*
 * Whether x86-64 says it lowers EMU_IR_MAC. It can, and gains nothing by
 * it, so it says no -- and what the host declines no host test sees:
 * pass_mac ran on the boards alone until 2026-12-24. fuzz-ir and the unit
 * tests set this.
 */
extern bool emu_ir_x86_mac;

#ifdef __cplusplus
}
#endif

#endif /* EMU_X86_64_H */
