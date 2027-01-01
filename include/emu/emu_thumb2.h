/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_thumb2.h - Thumb-2 instruction encoding, for any frontend.
 *
 * The counterpart of emu_x86_64.h: how to spell an instruction on an
 * ARMv7E-M host. Nothing here knows what is being translated.
 *
 * Where a 16-bit form exists it is deliberately *not* used. The register
 * numbers a lowering hands these are frequently above r7, and this
 * project has already been bitten by a 16-bit data-processing encoding
 * silently assembling as a different instruction when given a high
 * register -- nothing faulted, and a loop cap simply stopped applying.
 *
 * Encodings are from ARM DDI 0403E (docs/arm/).
 */
#ifndef EMU_THUMB2_H
#define EMU_THUMB2_H

#include "emu_jit.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the block frame reserves; see src/backend/thumb2/ir_lower.c. */
#define T2_R0 0u
#define T2_R1 1u
#define T2_R2 2u
#define T2_R3 3u
#define T2_CPU 4u
#define T2_CNT 5u
#define T2_RAMB 11u /* the guest RAM window's host address, when a block has one */
#define T2_SP 13u
#define T2_R12 12u

/* Shift types, for the register and immediate forms below. */
#define T2_LSL 0u
#define T2_LSR 1u
#define T2_ASR 2u
#define T2_ROR 3u

void t2_emit16(uint16_t h);
void t2_emit32(uint16_t hw1, uint16_t hw2);

void t2_movw(uint32_t rd, uint16_t imm);
void t2_movt(uint32_t rd, uint16_t imm);
void t2_imm32(uint32_t rd, uint32_t v);
void t2_mov(uint32_t rd, uint32_t rm);

void t2_ldr_imm(uint32_t rt, uint32_t rn, uint32_t off);
void t2_str_imm(uint32_t rt, uint32_t rn, uint32_t off);

void t2_add(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_add_shifted(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t type,
                    uint32_t sh);
void t2_add_lsl(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t sh);
void t2_sub(uint32_t rd, uint32_t rn, uint32_t rm);
/* The flag-setting forms, and MRS to read what they set. */
void t2_adds(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_subs(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_adds_imm(uint32_t rd, uint32_t rn, uint16_t imm12);
/* N and Z are the result's; C is the shifter's or left alone, V left alone. */
void t2_ands(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_orrs(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_eors(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_ands_imm(uint32_t rd, uint32_t rn, uint16_t imm12);
void t2_orrs_imm(uint32_t rd, uint32_t rn, uint16_t imm12);
void t2_eors_imm(uint32_t rd, uint32_t rn, uint16_t imm12);
void t2_bics_imm(uint32_t rd, uint32_t rn, uint16_t imm12);
void t2_shifts_imm(uint32_t type, uint32_t rd, uint32_t rm, uint32_t amount);
void t2_mrs_apsr(uint32_t rd);
void t2_and(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_orr(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_orr_shift(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t type, uint32_t sh);
void t2_eor(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_cmp(uint32_t rn, uint32_t rm);
/* CMP.W Rn, #imm for imm <= 255; false if it will not encode. */
bool t2_cmp_imm8(uint32_t rn, uint32_t imm);
/* TST.W Rn, #imm for imm <= 255; false if it will not encode. */
bool t2_tst_imm8(uint32_t rn, uint32_t imm);

/*
 * Register-offset guest memory, for the inlined RAM path: [Rn, Rm] with
 * no shift. False for a size that is not 1, 2 or 4.
 */
bool t2_ld_reg(uint32_t rt, uint32_t rn, uint32_t rm, uint32_t size, bool sign);
bool t2_st_reg(uint32_t rt, uint32_t rn, uint32_t rm, uint32_t size);
bool t2_ld_reg_lsl(uint32_t rt, uint32_t rn, uint32_t rm, uint32_t sh,
                   uint32_t size, bool sign);
bool t2_st_reg_lsl(uint32_t rt, uint32_t rn, uint32_t rm, uint32_t sh,
                   uint32_t size);
void t2_cmp_imm(uint32_t rn, uint16_t imm12);
/* CMN.W rn, #imm: the flags of rn + imm, a compare with -imm. */
void t2_cmn_imm(uint32_t rn, uint16_t imm12);
void t2_mov_imm(uint32_t rd, uint16_t imm12);
void t2_ldrb_imm(uint32_t rt, uint32_t rn, uint32_t off);
/* LDRH or LDRSH rt, [rn, #off] (to 4095), and STRB rt, [rn, #off]: an
 * element of the guest's vector registers at a time. */
void t2_ldrh_imm(uint32_t rt, uint32_t rn, uint32_t off, bool sign);
void t2_strb_imm(uint32_t rt, uint32_t rn, uint32_t off);
void t2_strh_imm(uint32_t rt, uint32_t rn, uint32_t off);
/* TST.W rn, #const, const an encoded modified immediate (t2_expand_imm). */
void t2_tst_imm(uint32_t rn, uint16_t imm12);
bool t2_sp_adjust(bool sub, uint32_t bytes);
bool t2_add_sp_imm(uint32_t rd, uint32_t off);
bool t2_movs_imm8(uint32_t rd, uint32_t imm);
void t2_mvn(uint32_t rd, uint32_t rm);
void t2_neg(uint32_t rd, uint32_t rn);

void t2_shift_reg(uint32_t kind, uint32_t rd, uint32_t rn, uint32_t rm);
void t2_shift_imm(uint32_t type, uint32_t rd, uint32_t rm, uint32_t amount);

/*
 * ARM's modified immediate: a byte, rotated, or a repeating pattern.
 * False for a constant with no such form, which the caller answers by
 * materialising it and using the register form -- exactly what it would
 * have done had the constant never been folded in.
 */
bool t2_expand_imm(uint32_t v, uint16_t *out);

/* T3 data processing, taking the imm12 t2_expand_imm produced. */
void t2_add_imm(uint32_t rd, uint32_t rn, uint16_t imm12);
void t2_sub_imm(uint32_t rd, uint32_t rn, uint16_t imm12);
void t2_subs_imm(uint32_t rd, uint32_t rn, uint16_t imm12);
void t2_and_imm(uint32_t rd, uint32_t rn, uint16_t imm12);
void t2_orr_imm(uint32_t rd, uint32_t rn, uint16_t imm12);
void t2_eor_imm(uint32_t rd, uint32_t rn, uint16_t imm12);
/* Bitfields: extract width bits at lsb; insert rn's low width bits. */
void t2_ubfx(uint32_t rd, uint32_t rn, uint32_t lsb, uint32_t width);
void t2_bfi(uint32_t rd, uint32_t rn, uint32_t lsb, uint32_t width);
void t2_sbfx(uint32_t rd, uint32_t rn, uint32_t lsb, uint32_t width);
/* AND and ORR with the complement: a mask whose inverse encodes. */
void t2_bic_imm(uint32_t rd, uint32_t rn, uint16_t imm12);
void t2_orn_imm(uint32_t rd, uint32_t rn, uint16_t imm12);
void t2_orn(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_adc_imm(uint32_t rd, uint32_t rn, uint16_t imm12);
void t2_lsrs1(uint32_t rd, uint32_t rm);
void t2_st_post(uint32_t rt, uint32_t rn, uint32_t size);
void t2_usad8(uint32_t rd, uint32_t rn, uint32_t rm);
bool t2_ldrd_imm(uint32_t rt, uint32_t rt2, uint32_t rn, uint32_t off);
bool t2_strd_imm(uint32_t rt, uint32_t rt2, uint32_t rn, uint32_t off);

/*
 * ADDW/SUBW: a plain unsigned 0..4095, no rotation. Not the same
 * immediate as the T3 forms -- it reaches 4000 and cannot reach
 * 0x00FF0000, and they are the other way round.
 */
void t2_addw(uint32_t rd, uint32_t rn, uint16_t imm12);
void t2_subw(uint32_t rd, uint32_t rn, uint16_t imm12);

void t2_mul(uint32_t rd, uint32_t rn, uint32_t rm);

/* MLA/MLS: rd = ra +/- rn * rm. `ra` must not be r15 -- see encode.c. */
void t2_mla(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t ra, bool sub);
void t2_mull(bool sign, uint32_t rdlo, uint32_t rdhi, uint32_t rn, uint32_t rm);
void t2_sdiv(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_udiv(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_mls(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t ra);

void t2_rev(uint32_t rd, uint32_t rm);
void t2_revsh(uint32_t rd, uint32_t rm); /* a big-endian halfword, sign-extended */
/* The DSP extension's SIMD within a register (encode.c). */
#define T2_PAR_ADD8 0u
#define T2_PAR_ADD16 1u
#define T2_PAR_SUB8 4u
#define T2_PAR_SUB16 5u
void t2_par(uint32_t op1, bool u, uint32_t rd, uint32_t rn, uint32_t rm);
void t2_par_h(uint32_t op1, bool u, uint32_t rd, uint32_t rn, uint32_t rm);
void t2_sel(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_smulxy(uint32_t rd, uint32_t rn, uint32_t rm, bool nt, bool mt);
void t2_qadd(uint32_t rd, uint32_t rm, uint32_t rn);
void t2_qsub(uint32_t rd, uint32_t rm, uint32_t rn);
void t2_pkhbt16(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_pkhtb16(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_ssat16(uint32_t rd, uint32_t rn);
void t2_usat16(uint32_t rd, uint32_t rn);
void t2_msr_apsr_nzcvq(uint32_t rn);
void t2_smlaxy(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t ra, bool nt,
               bool mt);
/* MVE, the Helium dot product's (encode.c) */
void t2_vldrh16(uint32_t qd, uint32_t rn, uint32_t off);
void t2_vldrh16_gather(uint32_t qd, uint32_t rn, uint32_t qm);
void t2_vidup(uint32_t sew, uint32_t qd, uint32_t rn, uint32_t imm);
void t2_vmul16_scalar(uint32_t qd, uint32_t qn, uint32_t rm);
void t2_vmlava16(uint32_t rda, uint32_t qn, uint32_t qm);
#define T2_LR 14u
void t2_bic(uint32_t rd, uint32_t rn, uint32_t rm);
void t2_rev16(uint32_t rd, uint32_t rm);
void t2_rbit(uint32_t rd, uint32_t rm);
void t2_clz(uint32_t rd, uint32_t rm);

void t2_sxtb(uint32_t rd, uint32_t rm);
#define T2_XTA_SXTAH 0u
#define T2_XTA_UXTAH 1u
#define T2_XTA_SXTAB16 2u
#define T2_XTA_UXTAB16 3u
void t2_xta(uint32_t kind, uint32_t rd, uint32_t rn, uint32_t rm, uint32_t rot);
void t2_sxth(uint32_t rd, uint32_t rm);
void t2_uxtb(uint32_t rd, uint32_t rm);
void t2_uxth(uint32_t rd, uint32_t rm);

/*
 * Forward branches, with the displacement filled in later. Pair each
 * with t2_patch_branch once the target is known.
 */
uint8_t *t2_b_forward(void);
uint8_t *t2_bcond_forward(uint32_t cond);
uint8_t *t2_b_forward_n(void);
uint8_t *t2_bcond_forward_n(uint32_t cond);
bool t2_patch_branch_n(uint8_t *at, const uint8_t *target, bool conditional);
void t2_patch_branch(uint8_t *at, const uint8_t *target, bool conditional);

/*
 * LDR.W rt, [pc, #imm12]: a word from a literal emitted later, in the
 * same block. Pair with t2_patch_literal once the word's place is known;
 * it refuses a literal behind the load, more than 4095 bytes ahead of
 * it, or not word aligned.
 */
uint8_t *t2_ldr_literal(uint32_t rt);
bool t2_patch_literal(uint8_t *at, const uint8_t *literal);

/*
 * Rewrite a branch in code that is already committed -- a chained exit
 * being linked or unlinked, a retired block's entry becoming a jump.
 *
 * Unconditionally, which is the difference from t2_patch_branch. That
 * one declines while the emitter has overflowed, because its slot may
 * lie past the end of the buffer; this one's slot is in a finished
 * block, and what the emitter is doing has no bearing on it.
 */
void t2_write_branch(uint8_t *at, const uint8_t *target, bool conditional);

/*
 * Call an absolute address. BLX takes its target in a register, so the
 * address is materialised into r12 -- the one scratch register AAPCS
 * lets a callee clobber and that is not an argument.
 */
void t2_call(const void *fn);

/*
 * VFP, single precision. S0-S2 only: a floating-point value lives in an
 * integer temp as its bit pattern and enters the FP unit solely to be
 * operated on, which is what keeps the register allocator out of it.
 */
#define T2_S0 0u
#define T2_S1 1u
#define T2_S2 2u
#define T2_S3 3u

/* First-halfword bases for the three-register group. */
#define T2_VADD 0xEE30u /* with `sub` false */
#define T2_VSUB 0xEE30u /* with `sub` true  */
#define T2_VMUL 0xEE20u
#define T2_VDIV 0xEE80u

/*
 * The fused multiply-accumulates, which round *once* -- as against
 * VMLA/VMLS, which are two roundings and are the wrong instruction here.
 *
 *   VFMA  sd =  sd + sn * sm    0xEEA0, sub=0
 *   VFMS  sd =  sd - sn * sm    0xEEA0, sub=1
 *   VFNMS sd = -sd + sn * sm    0xEE90, sub=0
 *   VFNMA sd = -sd - sn * sm    0xEE90, sub=1
 *
 * **VFNMA is the one that negates both, and it is the sub=1 encoding**
 * -- so the 0xEE90 pair reads backwards from the 0xEEA0 pair, where
 * sub=1 is the *subtract*. Naming the constants after a single
 * instruction each got this wrong on the first attempt and the board
 * computed 0 for a kernel whose answer is 0x49370308; they are named
 * after the pair now, so the `sub` argument has to be thought about
 * rather than implied by the name.
 *
 * Same encoding shape as the others, so t2_vfp3 emits them: the `sub`
 * bit is bit 6 of the second halfword in every one of these.
 *
 * **The accumulator is the destination**, which is what makes RISC-V's
 * four forms reachable from these: the addend has to be moved into `sd`
 * before the instruction, and the sign of the *product* is the `sub`
 * bit rather than a separate negate.
 */
#define T2_VFMA_VFMS 0xEEA0u /* sub=0 VFMA,  sub=1 VFMS  */
#define T2_VFNMS_VFNMA 0xEE90u /* sub=0 VFNMS, sub=1 VFNMA */

void t2_vmov_core(uint32_t sn, uint32_t rt, bool to_core);
void t2_vfp3(uint16_t hi, bool sub, uint32_t sd, uint32_t sn, uint32_t sm);
/*
 * The two-register group: `b7` picks one of the pair each first halfword
 * holds -- VABS and VMOV, VSQRT and VNEG, the conversion's direction of
 * rounding or its signedness.
 */
#define T2_VABS_VMOV 0xEEB0u   /* b7 VABS, else VMOV */
#define T2_VSQRT_VNEG 0xEEB1u  /* b7 VSQRT, else VNEG */
#define T2_VCVT_S32 0xEEBDu    /* from a float: b7 toward zero, else FPSCR's */
#define T2_VCVT_U32 0xEEBCu
#define T2_VCVT_F32 0xEEB8u    /* to a float: b7 signed, else unsigned */
#define T2_VMAXNM_VMINNM 0xFE80u /* t2_vfp3's `sub` picks VMINNM */
void t2_vfp1(uint16_t hi, bool b7, uint32_t sd, uint32_t sm);
void t2_vsqrt(uint32_t sd, uint32_t sm);
/* VCVT.S16.F32 or .U16 Sd, Sd, #0: toward zero, saturating, and a value
 * past the halfword is invalid alone. */
void t2_vcvt_16(uint32_t sd, bool is_signed);
void t2_vcmp(uint32_t sd, uint32_t sm, bool e);
void t2_vmrs_apsr(void);
/* MVE (Helium): Q0-Q3 only in a block -- Q4-Q7 are S16-S31, callee-saved. */
#define T2_MVE_U 0x1000u /* the unsigned form */
#define T2_MVE_SZ(sew) ((uint16_t)((sew) << 4))
/* Each op's two halfwords: the first ORed with T2_MVE_SZ and T2_MVE_U. */
#define T2_MVE_VADD_HI 0xEF00u
#define T2_MVE_VADD_LO 0x0840u
#define T2_MVE_VSUB_HI 0xFF00u
#define T2_MVE_VSUB_LO 0x0840u
#define T2_MVE_VAND_HI 0xEF00u /* no size */
#define T2_MVE_VORR_HI 0xEF20u
#define T2_MVE_VEOR_HI 0xFF00u
#define T2_MVE_VLOGIC_LO 0x0150u
#define T2_MVE_VMIN_HI 0xEF00u
#define T2_MVE_VMIN_LO 0x0650u
#define T2_MVE_VMAX_HI 0xEF00u
#define T2_MVE_VMAX_LO 0x0640u
#define T2_MVE_VMUL_HI 0xEF00u
#define T2_MVE_VMUL_LO 0x0950u
#define T2_MVE_VRHADD_HI 0xEF00u
#define T2_MVE_VRHADD_LO 0x0140u
#define T2_MVE_VHADD_HI 0xEF00u
#define T2_MVE_VHADD_LO 0x0040u
/* VRSHL.S/U: VSHL's operands (t2_mve3(hi, lo, qd, qshift, qval)), rounding */
#define T2_MVE_VRSHL_HI 0xEF00u
#define T2_MVE_VRSHL_LO 0x0540u
/* the across-vector reductions, for t2_vredv */
#define T2_MVE_VADDVA_HI 0xEEF1u
#define T2_MVE_VADDVA_LO 0x0F20u
#define T2_MVE_VADDV_LO 0x0F00u /* VADDVA without the accumulate: Rda = the sum */
#define T2_MVE_VMINV_HI 0xEEE2u
#define T2_MVE_VMINV_LO 0x0F80u
#define T2_MVE_VMAXV_HI 0xEEE2u
#define T2_MVE_VMAXV_LO 0x0F00u
/* VPSEL Qd, Qn, Qm: Qn where P0's bit for the byte is set, Qm where not */
/* Single precision: rounded to nearest and flushed whatever FPSCR says. */
#define T2_MVE_VFADD_HI 0xEF00u
#define T2_MVE_VFSUB_HI 0xEF20u
#define T2_MVE_VFADD_LO 0x0D40u
#define T2_MVE_VFMUL_HI 0xFF00u
#define T2_MVE_VFMUL_LO 0x0D50u
#define T2_MVE_VFMA_HI 0xEF00u /* Qd += Qn * Qm */
#define T2_MVE_VFMS_HI 0xEF20u
#define T2_MVE_VFMA_LO 0x0C50u
#define T2_MVE_VMAXNM_HI 0xFF00u
#define T2_MVE_VMINNM_HI 0xFF20u
#define T2_MVE_VMAXNM_LO 0x0F50u
#define T2_MVE_VBIC_HI 0xEF10u /* Qn & ~Qm */
/* Of one operand, Qn 0. */
#define T2_MVE_VFABS_HI 0xFFB9u
#define T2_MVE_VFABS_LO 0x0740u
#define T2_MVE_VFNEG_LO 0x07C0u
#define T2_MVE_VCVT_HI 0xFFBBu
#define T2_MVE_VCVT_F32_S32 0x0640u
#define T2_MVE_VCVT_F32_U32 0x06C0u
#define T2_MVE_VCVT_S32_F32 0x0740u /* toward zero */
#define T2_MVE_VCVT_U32_F32 0x07C0u
#define T2_MVE_VCVTN_S32_F32 0x0140u /* to nearest */
#define T2_MVE_VCVTN_U32_F32 0x01C0u
#define T2_MVE_VPSEL_HI 0xFE31u
#define T2_MVE_VPSEL_LO 0x0F01u
void t2_vldrw(uint32_t qd, uint32_t rn, int32_t off);
void t2_vstrw(uint32_t qd, uint32_t rn, int32_t off);
void t2_vldrb(uint32_t qd, uint32_t rn, int32_t off);
void t2_vstrb(uint32_t qd, uint32_t rn, int32_t off);
void t2_mve3(uint16_t hi, uint16_t lo, uint32_t qd, uint32_t qn, uint32_t qm);
void t2_vshl(uint32_t sew, bool u, uint32_t qd, uint32_t qval, uint32_t qshift);
void t2_vneg(uint32_t sew, uint32_t qd, uint32_t qm);
void t2_vdup(uint32_t sew, uint32_t qd, uint32_t rt);
void t2_usat(uint32_t rd, uint32_t sat, uint32_t rn);
/* SSAT Rd, #sat, Rn: Rn clamped to -2^(sat-1)..2^(sat-1) - 1, Q set if it was. */
void t2_ssat(uint32_t rd, uint32_t sat, uint32_t rn);
void t2_vctp(uint32_t sew, uint32_t rn);
void t2_vpst(void);
void t2_vldr_widen(uint32_t sew, bool sign, uint32_t qd, uint32_t rn, uint32_t off);
void t2_vstr_narrow(uint32_t sew, uint32_t qd, uint32_t rn, uint32_t off);
void t2_vcmp_ne(uint32_t sew, uint32_t qn, uint32_t qm);
/* VCMP's conditions: EQ, NE (I); CS, HI (U); GE, LT, GT, LE (S) */
#define T2_VCC_EQ 0u
#define T2_VCC_NE 2u
#define T2_VCC_CS 1u
#define T2_VCC_HI 3u
#define T2_VCC_GE 4u
#define T2_VCC_LT 6u
#define T2_VCC_GT 5u
#define T2_VCC_LE 7u
void t2_vcmp_mve(uint32_t sew, uint32_t cc, uint32_t qn, uint32_t qm);
void t2_vfcmp_mve(uint32_t cc, uint32_t qn, uint32_t qm);
void t2_vredv(uint16_t hi, uint16_t lo, uint32_t sew, bool u, uint32_t rda,
              uint32_t qm);
void t2_vmsr_p0(uint32_t rt);
void t2_vmrs_p0(uint32_t rt);
/* VLDR/VSTR Sd, [Rn, #off], off a multiple of 4 below 1024. */
void t2_vldr(uint32_t sd, uint32_t rn, uint32_t off);
void t2_vstr(uint32_t sd, uint32_t rn, uint32_t off);
void t2_vmrs(uint32_t rt);
void t2_vmsr(uint32_t rt);

/* An IR condition as the cond field of a Thumb-2 conditional branch. */
uint32_t t2_cond(uint8_t c);

/*
 * The registers the allocator may use, in the order it takes them: all
 * callee-saved under AAPCS, so a value in one survives a helper call
 * with nothing emitted around it.
 */
#define T2_ALLOC_REGS 5u
extern const uint32_t t2_alloc_regs[T2_ALLOC_REGS];

/*
 * The slow path every LOAD and STORE shares, reached by `BLX r11`. See
 * its definition in ir_lower.c for what it takes and returns.
 */
void t2_mem_stub(void);
void t2_mem_stub_fp(void); /* in the middle of a guest's floating point */

/*
 * Where a computed exit marked EMU_IR_EXIT_JUMP goes (emu_jit_ibtc),
 * reached as r11 plus its distance from t2_mem_stub; and the return it
 * makes when the table has nothing, which an empty entry names too.
 */
void t2_ibtc_stub(void);
void t2_cap_stub(void);
void t2_ibtc_miss(void);

/* BLX to an address in a register. */
void t2_blx(uint32_t rm);

/*
 * PUSH and POP of a register list. LR is bit 14 and PC bit 15; the
 * 16-bit encoding is taken whenever the list fits it.
 */
#define T2_LIST_LR (1u << 14)
#define T2_LIST_PC (1u << 15)
void t2_push(uint32_t list);
void t2_pop(uint32_t list);

/*
 * Make freshly emitted code fetchable.
 *
 * The JIT writes instructions as *data* and then branches to them, which
 * on this host is not free the way it is on x86: the bytes go out through
 * the D-cache while the instruction side fetches through its own, and
 * without maintenance the core executes whatever was at those addresses
 * before. That is not a wrong answer, it is arbitrary code -- and it
 * fires on *reuse* of the buffer rather than on first write, so a short
 * run looks perfectly healthy.
 *
 * The framework calls this through `emu_jit_ops_t.sync` after every
 * translation and after a flush. It was `NULL` for both hosts, carrying a
 * comment that justified it for x86 -- whose caches are coherent with
 * instruction fetch -- from before the macro was shared with Thumb-2.
 *
 * The cache half is a *platform* property, not a host one: a Cortex-M4
 * has no caches and a Cortex-M7 has both, and nothing in the compiler
 * flags tells them apart. So the barriers are here and the maintenance
 * comes from `board_sync_icache` -- declared in
 * src/platform/common/board_api.h with the rest of the board contract,
 * because it is a `board_*` function and this is not the board layer.
 * emucore cannot include that header (src/emu/ knows no platform), so
 * encode.c states the prototype where it calls it and says so.
 */
void t2_sync_code(const void *addr, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif /* EMU_THUMB2_H */
