/* SPDX-License-Identifier: Apache-2.0 */
/*
 * src/backend/thumb2/encode.c - Thumb-2 encoding. See emu_thumb2.h.
 */

#include "emu/emu_thumb2.h"
#include "emu/emu_ir.h"

#if defined(EMU_HOST_JIT_THUMB2)

void t2_emit16(uint16_t h)
{
    emu_jit_emit16(h);
}

/* A 32-bit Thumb-2 instruction is two halfwords, high first. */
void t2_emit32(uint16_t hw1, uint16_t hw2)
{
    t2_emit16(hw1);
    t2_emit16(hw2);
}

/* ------------------------------------------------------------------ */
/* Moves and immediates                                                */
/* ------------------------------------------------------------------ */

/* MOVW/MOVT: any 32-bit constant in two instructions, no literal pool. */
void t2_movw(uint32_t rd, uint16_t imm)
{
    const uint32_t i = (imm >> 11) & 1u;
    const uint32_t imm4 = (imm >> 12) & 0xFu;
    const uint32_t imm3 = (imm >> 8) & 7u;
    const uint32_t imm8 = imm & 0xFFu;

    t2_emit32((uint16_t)(0xF240u | (i << 10) | imm4),
              (uint16_t)((imm3 << 12) | (rd << 8) | imm8));
}

void t2_movt(uint32_t rd, uint16_t imm)
{
    const uint32_t i = (imm >> 11) & 1u;
    const uint32_t imm4 = (imm >> 12) & 0xFu;
    const uint32_t imm3 = (imm >> 8) & 7u;
    const uint32_t imm8 = imm & 0xFFu;

    t2_emit32((uint16_t)(0xF2C0u | (i << 10) | imm4),
              (uint16_t)((imm3 << 12) | (rd << 8) | imm8));
}

static void t2_dp_imm(uint16_t hw1_base, uint32_t rd, uint32_t rn, uint16_t imm12);

/* Writes no flags: MOVW, MOV.W or MVN of a modified immediate, or MOVW and
 * MOVT. */
void t2_imm32(uint32_t rd, uint32_t v)
{
    uint16_t enc;

    if ((v >> 16) != 0u && t2_expand_imm(v, &enc)) {
        t2_dp_imm(0xF040u, rd, 15u, enc); /* MOV.W */
        return;
    }
    if ((v >> 16) != 0u && t2_expand_imm(~v, &enc)) {
        t2_dp_imm(0xF060u, rd, 15u, enc); /* MVN */
        return;
    }
    t2_movw(rd, (uint16_t)v);
    if ((v >> 16) != 0u) {
        t2_movt(rd, (uint16_t)(v >> 16));
    }
}

/*
 * MOV rd, rm. The 16-bit T1 form names any register pair through its D
 * bit and leaves the flags alone, so it is the form for everything but
 * SP and PC, which keep MOV.W.
 *
 * **Not MOVS**: the other 16-bit move (T2, really LSL #0) writes N and
 * Z, and zeroing a register between a VMRS and the IT that tests it
 * destroyed a comparison once already. T1 has no flag form.
 *
 * This was always MOV.W, and the cache is where every byte is paid for:
 * 60.8 bytes per guest instruction on RV32 CoreMark when it was
 * measured, the first time anyone had on this host.
 */
static bool sp_or_pc(uint32_t r)
{
    return r == 13u || r == 15u;
}

void t2_mov(uint32_t rd, uint32_t rm)
{
    if (!sp_or_pc(rd) && !sp_or_pc(rm)) {
        t2_emit16((uint16_t)(0x4600u | ((rd & 8u) << 4) | (rm << 3) |
                             (rd & 7u)));
        return;
    }
    t2_emit32(0xEA4Fu, (uint16_t)((rd << 8) | rm));
}

/* ------------------------------------------------------------------ */
/* Memory: the frame and the cpu struct                                */
/* ------------------------------------------------------------------ */

/*
 * LDR.W / STR.W rt, [rn, #imm12]. The unsigned-offset form reaches 4 KB,
 * which covers both a temp frame and every offset inside the guest state
 * these frontends have.
 */
/*
 * The 16-bit forms, where the operands fit: a low rt, a word offset, and
 * either SP as the base (imm8 words, to 1020) or a low base (imm5 words,
 * to 124). The first is every frame slot a small block has; the second is
 * the head of the guest register file, which every frontend keeps at the
 * start of its state and reaches through T2_CPU, r4.
 */
static bool ldst_short(uint32_t rt, uint32_t rn, uint32_t off, uint16_t sp_op,
                       uint16_t lo_op)
{
    if (rt >= 8u || (off & 3u) != 0u) {
        return false;
    }
    if (rn == 13u && off <= 1020u) {
        t2_emit16((uint16_t)(sp_op | (rt << 8) | (off >> 2)));
        return true;
    }
    if (rn < 8u && off <= 124u) {
        t2_emit16((uint16_t)(lo_op | ((off >> 2) << 6) | (rn << 3) | rt));
        return true;
    }
    return false;
}

void t2_ldr_imm(uint32_t rt, uint32_t rn, uint32_t off)
{
    if (ldst_short(rt, rn, off, 0x9800u, 0x6800u)) {
        return;
    }
    t2_emit32((uint16_t)(0xF8D0u | rn),
              (uint16_t)((rt << 12) | (off & 0xFFFu)));
}

/*
 * LDRB rt, [rn, #off]: 16 bits for low registers and an offset to 31,
 * LDRB.W to 4095 otherwise. For a flag the IR describes as one byte --
 * a word load reads its neighbours too, and need not be aligned.
 */
void t2_ldrb_imm(uint32_t rt, uint32_t rn, uint32_t off)
{
    if (rt < 8u && rn < 8u && off <= 31u) {
        t2_emit16((uint16_t)(0x7800u | (off << 6) | (rn << 3) | rt));
        return;
    }
    t2_emit32((uint16_t)(0xF890u | rn),
              (uint16_t)((rt << 12) | (off & 0xFFFu)));
}

/*
 * LDRH and LDRSH rt, [rn, #off]: LDRH's 16-bit form for low registers
 * and an even offset to 62, otherwise LDRH.W or LDRSH.W (which has no
 * 16-bit immediate form) to 4095. Checked against arm-none-eabi-as.
 */
void t2_ldrh_imm(uint32_t rt, uint32_t rn, uint32_t off, bool sign)
{
    if (!sign && rt < 8u && rn < 8u && off <= 62u && (off & 1u) == 0u) {
        t2_emit16((uint16_t)(0x8800u | ((off >> 1) << 6) | (rn << 3) | rt));
        return;
    }
    t2_emit32((uint16_t)((sign ? 0xF9B0u : 0xF8B0u) | rn),
              (uint16_t)((rt << 12) | (off & 0xFFFu)));
}

/* STRB rt, [rn, #off]: 16 bits for low registers and an offset to 31. */
void t2_strb_imm(uint32_t rt, uint32_t rn, uint32_t off)
{
    if (rt < 8u && rn < 8u && off <= 31u) {
        t2_emit16((uint16_t)(0x7000u | (off << 6) | (rn << 3) | rt));
        return;
    }
    t2_emit32((uint16_t)(0xF880u | rn), (uint16_t)((rt << 12) | (off & 0xFFFu)));
}

/* STRH rt, [rn, #off]: 16 bits for low registers and an even offset to 62. */
void t2_strh_imm(uint32_t rt, uint32_t rn, uint32_t off)
{
    if (rt < 8u && rn < 8u && off <= 62u && (off & 1u) == 0u) {
        t2_emit16((uint16_t)(0x8000u | ((off >> 1) << 6) | (rn << 3) | rt));
        return;
    }
    t2_emit32((uint16_t)(0xF8A0u | rn), (uint16_t)((rt << 12) | (off & 0xFFFu)));
}

void t2_str_imm(uint32_t rt, uint32_t rn, uint32_t off)
{
    if (ldst_short(rt, rn, off, 0x9000u, 0x6000u)) {
        return;
    }
    t2_emit32((uint16_t)(0xF8C0u | rn),
              (uint16_t)((rt << 12) | (off & 0xFFFu)));
}

/* ------------------------------------------------------------------ */
/* Data processing                                                     */
/* ------------------------------------------------------------------ */

/* The 32-bit register data-processing forms: rd = rn <op> rm. */
void t2_dp3(uint16_t hw1_base, uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_emit32((uint16_t)(hw1_base | rn), (uint16_t)((rd << 8) | rm));
}

void t2_add(uint32_t rd, uint32_t rn, uint32_t rm)
{
    /* ADD rdn, rm (T2): any registers, 16 bits, and no flags */
    if (rd == rm && rd != rn) {
        rm = rn;
        rn = rd;
    }
    if (rd == rn && !sp_or_pc(rd) && !sp_or_pc(rm)) {
        t2_emit16((uint16_t)(0x4400u | ((rd & 8u) << 4) | (rm << 3) | (rd & 7u)));
        return;
    }
    t2_dp3(0xEB00u, rd, rn, rm);
}
void t2_sub(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_dp3(0xEBA0u, rd, rn, rm);
}

/*
 * ADD.W rd, rn, rm, LSL #sh -- a scaled index, for the data TLB probe.
 * The shift amount splits imm3:imm2 exactly as in t2_shift_imm, and for
 * the same reason is worth the check: `add.w r0, r4, r0, lsl #4` is
 * eb04 1000 by the assembler, which is what this emits.
 */
/* ADD.W rd, rn, rm, <type> #sh: T2_LSL, T2_LSR, T2_ASR; sh 1-31. */
void t2_add_shifted(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t type,
                    uint32_t sh)
{
    t2_emit32((uint16_t)(0xEB00u | rn),
              (uint16_t)((((sh >> 2) & 7u) << 12) | (rd << 8) |
                         ((sh & 3u) << 6) | ((type & 3u) << 4) | rm));
}

void t2_add_lsl(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t sh)
{
    t2_emit32((uint16_t)(0xEB00u | rn),
              (uint16_t)((((sh >> 2) & 7u) << 12) | (rd << 8) |
                         ((sh & 3u) << 6) | rm));
}

/*
 * The flag-setting forms, which are the same encodings with bit 4 of the
 * first halfword set, and MRS to read what they produced.
 *
 * Verified against the assembler rather than derived and hoped for --
 * `adds.w r2, r0, r1` is eb10 0201, `subs.w r2, r0, r1` is ebb0 0201,
 * `adds.w r2, r0, #0` is f110 0200 and `mrs r12, apsr` is f3ef 8c00.
 * **Including r12 in each position**, because that is the boundary this
 * file has already been caught at twice: a register that did not fit an
 * encoding assembled as a *different valid instruction* rather than
 * failing, and nothing computed a wrong answer where a host could see
 * it.
 */
void t2_adds(uint32_t rd, uint32_t rn, uint32_t rm)
{
    if ((rd | rn | rm) < 8u) {
        t2_emit16((uint16_t)(0x1800u | (rm << 6) | (rn << 3) | rd)); /* T1 */
        return;
    }
    t2_dp3(0xEB10u, rd, rn, rm);
}
void t2_subs(uint32_t rd, uint32_t rn, uint32_t rm)
{
    if ((rd | rn | rm) < 8u) {
        t2_emit16((uint16_t)(0x1A00u | (rm << 6) | (rn << 3) | rd)); /* T1 */
        return;
    }
    t2_dp3(0xEBB0u, rd, rn, rm);
}
/* ANDS, ORRS, EORS: 16 bits where the registers are low and the result goes
 * in one of the two. */
static void t2_logics(uint16_t t1, uint16_t hw1, uint32_t rd, uint32_t rn, uint32_t rm)
{
    if ((rd | rn | rm) < 8u && (rd == rn || rd == rm)) {
        t2_emit16((uint16_t)(t1 | (((rd == rn) ? rm : rn) << 3) | rd));
        return;
    }
    t2_dp3(hw1, rd, rn, rm);
}
void t2_ands(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_logics(0x4000u, 0xEA10u, rd, rn, rm);
}
void t2_orrs(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_logics(0x4300u, 0xEA50u, rd, rn, rm);
}
void t2_eors(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_logics(0x4040u, 0xEA90u, rd, rn, rm);
}
void t2_and(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_dp3(0xEA00u, rd, rn, rm);
}
void t2_orr(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_dp3(0xEA40u, rd, rn, rm);
}
void t2_eor(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_dp3(0xEA80u, rd, rn, rm);
}

/*
 * ORR.W rd, rn, rm, <LSL|LSR> #sh, sh 1 to 31: an amount of 0 is a
 * plain ORR's, and LSR's 0 means 32 (t2_shift_imm). Checked against
 * arm-none-eabi-as: orr.w r2, r2, r0, lsr #12 is EA42 3210, orr.w r2,
 * r2, r0, lsl #4 is EA42 1200.
 */
void t2_orr_shift(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t type, uint32_t sh)
{
    t2_emit32((uint16_t)(0xEA40u | rn),
              (uint16_t)((((sh >> 2) & 7u) << 12) | (rd << 8) | ((sh & 3u) << 6) |
                         ((type & 3u) << 4) | rm));
}

/*
 * ARM's "modified immediate": a byte, rotated, or one of three repeating
 * patterns. Returns false for a constant that has no such form.
 *
 * Worth writing out rather than approximating, because a wrong answer
 * here does not fail to assemble -- it assembles as a *different
 * constant*, which is the same class of defect as the 16-bit CMP that
 * became `CMP r0, r1` and cost this project an interrupt-latency bound.
 * The four cases are the architecture's, in its order:
 *
 *   0000_0000 0000_0000 0000_0000 XYXY_XYXY   imm12 = 0000 XY
 *   0000_0000 XYXY_XYXY 0000_0000 XYXY_XYXY   imm12 = 0001 XY
 *   XYXY_XYXY 0000_0000 XYXY_XYXY 0000_0000   imm12 = 0010 XY
 *   XYXY_XYXY XYXY_XYXY XYXY_XYXY XYXY_XYXY   imm12 = 0011 XY
 *
 * and otherwise an 8-bit value with its top bit set, rotated right by
 * 8..31 -- so the test is that rotating *left* by that amount lands the
 * whole value inside 0x80..0xFF.
 */
bool t2_expand_imm(uint32_t v, uint16_t *out)
{
    const uint32_t b = v & 0xFFu;
    const uint32_t hb = (v >> 8) & 0xFFu;

    if (v < 0x100u) {
        *out = (uint16_t)v;
        return true;
    }
    if (b != 0u && v == ((b << 16) | b)) {
        *out = (uint16_t)(0x100u | b);
        return true;
    }
    if (hb != 0u && v == ((hb << 24) | (hb << 8))) {
        *out = (uint16_t)(0x200u | hb);
        return true;
    }
    if (b != 0u && v == (b * 0x01010101u)) {
        *out = (uint16_t)(0x300u | b);
        return true;
    }
    for (uint32_t rot = 8u; rot < 32u; rot++) {
        const uint32_t r = (v << rot) | (v >> (32u - rot));

        if (r >= 0x80u && r <= 0xFFu) {
            *out = (uint16_t)((rot << 7) | (r & 0x7Fu));
            return true;
        }
    }
    return false;
}

/* The T3 modified-immediate data-processing form: rd = rn <op> #imm. */
static void t2_dp_imm(uint16_t hw1_base, uint32_t rd, uint32_t rn,
                      uint16_t imm12)
{
    const uint32_t i = (imm12 >> 11) & 1u;
    const uint32_t imm3 = (imm12 >> 8) & 7u;
    const uint32_t imm8 = imm12 & 0xFFu;

    t2_emit32((uint16_t)(hw1_base | (i << 10) | rn),
              (uint16_t)((imm3 << 12) | (rd << 8) | imm8));
}

void t2_add_imm(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    t2_dp_imm(0xF100u, rd, rn, imm12);
}
/* ADDS and SUBS with an immediate, low registers, in 16 bits: 0-7 (T1), or
 * 0-255 to the register itself (T2). A modified immediate below 256 is its
 * own value. */
static bool addsub_short(uint16_t t1, uint16_t op2, uint32_t rd, uint32_t rn,
                         uint16_t imm12)
{
    if ((rd | rn) < 8u && imm12 < 8u) {
        t2_emit16((uint16_t)(t1 | ((uint32_t)imm12 << 6) | (rn << 3) | rd));
        return true;
    }
    if (rd < 8u && rd == rn && imm12 < 256u) {
        t2_emit16((uint16_t)(op2 | (rd << 8) | imm12));
        return true;
    }
    return false;
}

/*
 * ADDS with an immediate, whose whole purpose was `#0`: it leaves
 * the value alone, sets N and Z from it, and clears C and V -- which is
 * exactly what a logical operation defines its flags to be, with no
 * special case needed to clear them afterwards.
 */
void t2_adds_imm(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    if (addsub_short(0x1C00u, 0x3000u, rd, rn, imm12)) {
        return;
    }
    t2_dp_imm(0xF110u, rd, rn, imm12);
}

/*
 * MRS <Rd>, APSR -- N at bit 31, Z at 30, C at 29, V at 28.
 *
 * It must follow the flag-setting instruction immediately: anything
 * between them that touches the flags loses them, and the ones this
 * backend emits in between (MOVW/MOVT for a constant) do not, which is
 * a property to keep rather than to rely on silently.
 */
void t2_mrs_apsr(uint32_t rd)
{
    t2_emit32(0xF3EFu, (uint16_t)(0x8000u | (rd << 8)));
}
void t2_sub_imm(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    t2_dp_imm(0xF1A0u, rd, rn, imm12);
}
void t2_subs_imm(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    if (addsub_short(0x1E00u, 0x3800u, rd, rn, imm12)) {
        return;
    }
    t2_dp_imm(0xF1B0u, rd, rn, imm12);
}
/* TST.W rn, #const: ANDS with rd 1111. */
void t2_tst_imm(uint32_t rn, uint16_t imm12)
{
    t2_dp_imm(0xF010u, 15u, rn, imm12);
}
void t2_ands_imm(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    t2_dp_imm(0xF010u, rd, rn, imm12);
}
void t2_orrs_imm(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    t2_dp_imm(0xF050u, rd, rn, imm12);
}
void t2_eors_imm(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    t2_dp_imm(0xF090u, rd, rn, imm12);
}
void t2_bics_imm(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    t2_dp_imm(0xF030u, rd, rn, imm12);
}
void t2_and_imm(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    t2_dp_imm(0xF000u, rd, rn, imm12);
}
void t2_orr_imm(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    t2_dp_imm(0xF040u, rd, rn, imm12);
}
/* UBFX rd, rn, #lsb, #width and BFI rd, rn, #lsb, #width (T1 each). */
void t2_ubfx(uint32_t rd, uint32_t rn, uint32_t lsb, uint32_t width)
{
    t2_emit32((uint16_t)(0xF3C0u | rn),
              (uint16_t)(((lsb >> 2) << 12) | (rd << 8) | ((lsb & 3u) << 6) | (width - 1u)));
}
/* SBFX rd, rn, #lsb, #width: UBFX's field, sign-extended. */
void t2_sbfx(uint32_t rd, uint32_t rn, uint32_t lsb, uint32_t width)
{
    t2_emit32((uint16_t)(0xF340u | rn),
              (uint16_t)(((lsb >> 2) << 12) | (rd << 8) | ((lsb & 3u) << 6) | (width - 1u)));
}
void t2_bfi(uint32_t rd, uint32_t rn, uint32_t lsb, uint32_t width)
{
    t2_emit32((uint16_t)(0xF360u | rn),
              (uint16_t)(((lsb >> 2) << 12) | (rd << 8) | ((lsb & 3u) << 6) |
                         (lsb + width - 1u)));
}
void t2_bic_imm(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    t2_dp_imm(0xF020u, rd, rn, imm12);
}
void t2_orn_imm(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    t2_dp_imm(0xF060u, rd, rn, imm12);
}
void t2_eor_imm(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    t2_dp_imm(0xF080u, rd, rn, imm12);
}
void t2_adc_imm(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    t2_dp_imm(0xF140u, rd, rn, imm12);
}

/*
 * ADDW/SUBW: a plain unsigned 12-bit immediate with no rotation, which
 * reaches every value 0..4095 and so covers most of what a guest adds --
 * displacements, small constants, frame offsets. Separate from the T3
 * forms above because it is a different encoding, not a different
 * immediate: T3 can express 0x00FF0000 and cannot express 4000.
 */
void t2_addw(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    const uint32_t i = (imm12 >> 11) & 1u;
    const uint32_t imm3 = (imm12 >> 8) & 7u;
    const uint32_t imm8 = imm12 & 0xFFu;

    t2_emit32((uint16_t)(0xF200u | (i << 10) | rn),
              (uint16_t)((imm3 << 12) | (rd << 8) | imm8));
}

void t2_subw(uint32_t rd, uint32_t rn, uint16_t imm12)
{
    const uint32_t i = (imm12 >> 11) & 1u;
    const uint32_t imm3 = (imm12 >> 8) & 7u;
    const uint32_t imm8 = imm12 & 0xFFu;

    t2_emit32((uint16_t)(0xF2A0u | (i << 10) | rn),
              (uint16_t)((imm3 << 12) | (rd << 8) | imm8));
}

/* CMP.W rn, rm -- sets the flags and discards the result. */
/*
 * CMP.W Rn, #imm -- SUB with S set and Rd = 1111.
 *
 * The modified-immediate form covers 0..255 with no rotation, which is
 * every value the loop cap is likely to take. Anything wider is
 * materialised into a scratch register by the caller rather than
 * encoded here, because getting ThumbExpandImm's rotations wrong
 * assembles as a *different constant* rather than as an error -- the
 * same shape as the imm5 shift this backend has already been caught by
 * twice.
 */
/*
 * Register-offset memory, for the inlined guest-RAM path.
 *
 * The T2 forms: hw0 selects the operation and names the base, hw1 is
 * Rt<<12 with the index in its low bits and a shift of zero. Verified
 * against the assembler rather than derived -- `ldr.w r5, [ip, r2]`
 * assembles to f85c 5002, which is exactly 0xF850|Rn and Rt<<12|Rm.
 * An encoder whose wrong answers are other valid instructions has to
 * be checked against something that already knows.
 */
bool t2_ld_reg(uint32_t rt, uint32_t rn, uint32_t rm, uint32_t size, bool sign)
{
    return t2_ld_reg_lsl(rt, rn, rm, 0u, size, sign);
}

bool t2_st_reg(uint32_t rt, uint32_t rn, uint32_t rm, uint32_t size)
{
    return t2_st_reg_lsl(rt, rn, rm, 0u, size);
}

/*
 * LDR/STR rt, [rn, rm, LSL #sh], sh 0-3. The shift is what lets the
 * window guard rotate the offset right to fold the alignment test into
 * its bounds compare: the access shifts it back.
 */
bool t2_ld_reg_lsl(uint32_t rt, uint32_t rn, uint32_t rm, uint32_t sh,
                   uint32_t size, bool sign)
{
    uint32_t op;

    switch (size) {
    case 1u:
        op = sign ? 0xF910u : 0xF810u;
        break;
    case 2u:
        op = sign ? 0xF930u : 0xF830u;
        break;
    case 4u:
        op = 0xF850u;
        break;
    default:
        return false;
    }
    if (sh > 3u) {
        return false;
    }
    t2_emit32((uint16_t)(op | rn), (uint16_t)((rt << 12) | (sh << 4) | rm));
    return true;
}

bool t2_st_reg_lsl(uint32_t rt, uint32_t rn, uint32_t rm, uint32_t sh,
                   uint32_t size)
{
    uint32_t op;

    switch (size) {
    case 1u:
        op = 0xF800u;
        break;
    case 2u:
        op = 0xF820u;
        break;
    case 4u:
        op = 0xF840u;
        break;
    default:
        return false;
    }
    if (sh > 3u) {
        return false;
    }
    t2_emit32((uint16_t)(op | rn), (uint16_t)((rt << 12) | (sh << 4) | rm));
    return true;
}

/* MOV.W rd, #<modified immediate> -- no flags, 4 bytes for 0x40000000. */
void t2_mov_imm(uint32_t rd, uint16_t imm12)
{
    t2_dp_imm(0xF040u, rd, 15u, imm12);
}

/* CMP.W rn, #<modified immediate>, imm12 as t2_expand_imm gave it. */
void t2_cmp_imm(uint32_t rn, uint16_t imm12)
{
    t2_dp_imm(0xF1B0u, 15u, rn, imm12);
}

void t2_cmn_imm(uint32_t rn, uint16_t imm12)
{
    t2_dp_imm(0xF110u, 15u, rn, imm12);
}

/*
 * SUB/ADD SP, SP, #imm7*4 -- 16 bits, to 508 bytes, and no flags. The
 * frame is set up at every block entry and given back at every exit, and
 * was MOVW and a 32-bit ADD or SUB each time.
 */
bool t2_sp_adjust(bool sub, uint32_t bytes)
{
    if ((bytes & 3u) != 0u || bytes > 508u) {
        return false;
    }
    t2_emit16((uint16_t)((sub ? 0xB080u : 0xB000u) | (bytes >> 2)));
    return true;
}

/* ADD rd, SP, #imm8*4 -- an address in the frame, 16 bits, low rd. */
bool t2_add_sp_imm(uint32_t rd, uint32_t off)
{
    if (rd >= 8u || (off & 3u) != 0u || off > 1020u) {
        return false;
    }
    t2_emit16((uint16_t)(0xA800u | (rd << 8) | (off >> 2)));
    return true;
}

/*
 * MOVS rd, #imm8 -- **sets N and Z**, which is why it is a function of
 * its own rather than what t2_imm32 does for a small value: a constant
 * materialised between a compare and the instruction that reads its
 * flags would destroy them, and that has happened here once. Only for
 * places where the flags are known dead -- before a call, at a block's
 * entry.
 */
bool t2_movs_imm8(uint32_t rd, uint32_t imm)
{
    if (rd >= 8u || imm > 255u) {
        return false;
    }
    t2_emit16((uint16_t)(0x2000u | (rd << 8) | imm));
    return true;
}

/* TST.W Rn, #imm -- AND with S set and Rd = 1111. */
bool t2_tst_imm8(uint32_t rn, uint32_t imm)
{
    if (imm > 255u) {
        return false;
    }
    t2_emit32((uint16_t)(0xF010u | rn), (uint16_t)(0x0F00u | imm));
    return true;
}

bool t2_cmp_imm8(uint32_t rn, uint32_t imm)
{
    if (imm > 255u) {
        return false;
    }
    if (rn < 8u) {
        t2_emit16((uint16_t)(0x2800u | (rn << 8) | imm)); /* CMP T1 */
        return true;
    }
    t2_emit32((uint16_t)(0xF1B0u | rn), (uint16_t)(0x0F00u | imm));
    return true;
}

/*
 * CMP rn, rm in 16 bits whenever neither is SP or PC -- and in the right
 * one of the two 16-bit encodings, which is the whole difficulty. T1
 * holds two *low* registers in three-bit fields; T2 holds any pair and
 * is UNPREDICTABLE when both are low. The defect this file has already
 * had was T1 handed r8, whose fourth bit landed in rm's field and made
 * `CMP r8, r1` into `CMP r0, r1` -- so the choice is by register, and
 * tests/guest/armv7m/t2exec.c executes every pairing.
 */
void t2_cmp(uint32_t rn, uint32_t rm)
{
    if (rn < 8u && rm < 8u) {
        t2_emit16((uint16_t)(0x4280u | (rm << 3) | rn)); /* T1 */
        return;
    }
    if (!sp_or_pc(rn) && !sp_or_pc(rm)) {
        t2_emit16((uint16_t)(0x4500u | ((rn & 8u) << 4) | (rm << 3) |
                             (rn & 7u))); /* T2 */
        return;
    }
    t2_emit32((uint16_t)(0xEBB0u | rn), (uint16_t)(0x0F00u | rm));
}

/* MVN.W rd, rm and RSB.W rd, rn, #0 (negate). */
void t2_mvn(uint32_t rd, uint32_t rm)
{
    t2_emit32(0xEA6Fu, (uint16_t)((rd << 8) | rm));
}

void t2_neg(uint32_t rd, uint32_t rn)
{
    t2_emit32((uint16_t)(0xF1C0u | rn), (uint16_t)(rd << 8));
}

/* Register-controlled shifts: LSL/LSR/ASR/ROR .W rd, rn, rm. */
void t2_shift_reg(uint32_t kind, uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_emit32((uint16_t)(0xFA00u | (kind << 5) | rn),
              (uint16_t)(0xF000u | (rd << 8) | rm));
}
#define T2_LSL 0u
#define T2_LSR 1u
#define T2_ASR 2u
#define T2_ROR 3u

/* Immediate shifts, as the MOV.W shifted-register form. */
void t2_shift_imm(uint32_t type, uint32_t rd, uint32_t rm, uint32_t amount)
{
    const uint32_t n = amount & 31u;

    /*
     * imm5 == 0 does not mean "no shift" for every type, and only LSL
     * reads it that way. ARM spends the otherwise-useless encoding on
     * the amount imm5 cannot hold: LSR #0 *is* LSR #32, ASR #0 is
     * ASR #32, and ROR #0 is RRX. So a shift by zero -- which RISC-V
     * spells `srli`/`srai rd, rs, 0` and means as a move -- assembled
     * as a shift by 32 and produced zero or a sign extension.
     *
     * Rewriting the type to LSL is what makes a zero shift a move for
     * all four. Do not "fix" this by skipping the emit instead: rd and
     * rm differ, so the move has to happen.
     *
     * Invisible to the x86-64 backend, whose `shr r32, 0` is a genuine
     * no-op, and to every host suite for the same reason. The board
     * found it: I-srli-00 and I-srai-00, which shift by zero 17 and 16
     * times.
     */
    if (n == 0u) {
        type = T2_LSL;
    }

    /*
     * The amount is split imm3:imm2 -- imm3 is the *high* three bits at
     * 14:12 and imm2 the low two at 7:6. Splitting it the other way
     * round encodes a different amount entirely and never faults: a
     * shift by 31 came out as a shift by 0, and only the guest's own
     * slli/srli/srai self-tests noticed.
     */
    t2_emit32(0xEA4Fu, (uint16_t)(((n >> 2) << 12) | (rd << 8) |
                                  ((n & 3u) << 6) | (type << 4) | rm));
}

/* LSLS, LSRS, ASRS #n: N and Z the result's, C the last bit out. 16 bits for
 * low registers (T1). A shift by nothing is LSLS #0, which is MOVS. */
void t2_shifts_imm(uint32_t type, uint32_t rd, uint32_t rm, uint32_t amount)
{
    const uint32_t n = amount & 31u;

    if (n == 0u) {
        type = T2_LSL;
    }
    if ((rd | rm) < 8u && type != T2_ROR) {
        t2_emit16((uint16_t)((type << 11) | (n << 6) | (rm << 3) | rd));
        return;
    }
    t2_emit32(0xEA5Fu, (uint16_t)(((n >> 2) << 12) | (rd << 8) |
                                  ((n & 3u) << 6) | (type << 4) | rm));
}
#define T2_LSL 0u
#define T2_LSR 1u
#define T2_ASR 2u
#define T2_ROR 3u

/* REV, REV16 and CLZ, which is why the bit group is in the IR at all. */
/*
 * The DSP extension's SIMD within a register, for the guest's vector
 * registers (EMU_IR_VOP), from ARM DDI 0403E A6.3.x "Parallel addition
 * and subtraction": FA80 | op1 << 4 | Rn, F000 | Rd << 8 | U << 6 | Rm,
 * op1 000 ADD8, 001 ADD16, 100 SUB8, 101 SUB16; U the unsigned forms.
 * Each sets the GE bits by lane and no other flag. Checked against
 * arm-none-eabi-as, r12 in each position (uadd16 r12, r12, r12 is
 * FA9C FC4C):
 *
 *   uadd8 r0, r0, r1     FA80 F041        usub16 r0, r1, r0   FAD1 F040
 *   ssub8 r2, r0, r12    FAC0 F20C        sel r0, r0, r1      FAA0 F081
 *   smulbb r2, r0, r1    FB10 F201        smultt r0, r0, r12  FB10 F03C
 *   pkhbt r0, r2, r0, lsl #16   EAC2 4000 bic.w r1, r1, r2    EA21 0102
 */
void t2_par(uint32_t op1, bool u, uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_emit32((uint16_t)(0xFA80u | (op1 << 4) | rn),
              (uint16_t)(0xF000u | (rd << 8) | (u ? 0x40u : 0u) | rm));
}

/*
 * The halving forms, op2 10: (rn + rm) >> 1 by lane, signed or not,
 * truncated. Checked against arm-none-eabi-as: uhadd8 r0, r0, r1 is
 * FA80 F061, shadd16 r12, r0, r1 FA90 FC21.
 */
void t2_par_h(uint32_t op1, bool u, uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_emit32((uint16_t)(0xFA80u | (op1 << 4) | rn),
              (uint16_t)(0xF020u | (rd << 8) | (u ? 0x40u : 0u) | rm));
}

/* SEL rd, rn, rm: each byte from rn where its GE bit is set, else rm. */
void t2_sel(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_emit32((uint16_t)(0xFAA0u | rn), (uint16_t)(0xF080u | (rd << 8) | rm));
}

/* SMUL<x><y> rd, rn, rm: halfword by halfword, top (1) or bottom (0). */
void t2_smulxy(uint32_t rd, uint32_t rn, uint32_t rm, bool nt, bool mt)
{
    t2_emit32((uint16_t)(0xFB10u | rn),
              (uint16_t)(0xF000u | (rd << 8) | (nt ? 0x20u : 0u) |
                         (mt ? 0x10u : 0u) | rm));
}

/*
 * QADD rd, rm, rn: rm + rn saturated to a signed word, and QSUB rd, rm,
 * rn: rm - rn -- the operands in the assembler's order, which is not
 * SMUL's (FA80 | rn, F080 or F0A0 | rd << 8 | rm). Both set Q when they
 * saturate, which nothing here reads unless it wrote Q first (the
 * vector clip, the DOT16 kernel). Checked against arm-none-eabi-as.
 */
void t2_qadd(uint32_t rd, uint32_t rm, uint32_t rn)
{
    t2_emit32((uint16_t)(0xFA80u | rn), (uint16_t)(0xF080u | (rd << 8) | rm));
}

void t2_qsub(uint32_t rd, uint32_t rm, uint32_t rn)
{
    t2_emit32((uint16_t)(0xFA80u | rn), (uint16_t)(0xF0A0u | (rd << 8) | rm));
}

/*
 * SMLA<x><y> rd, rn, rm, ra: ra + rn's halfword times rm's, signed.
 * Checked against arm-none-eabi-as: smlatt lr, r0, r12, lr is FB10 EE3C.
 */
void t2_smlaxy(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t ra, bool nt,
               bool mt)
{
    t2_emit32((uint16_t)(0xFB10u | rn),
              (uint16_t)((ra << 12) | (rd << 8) | (nt ? 0x20u : 0u) |
                         (mt ? 0x10u : 0u) | rm));
}

/*
 * SSAT rd, #16, rn: rn saturated to a signed halfword, Q set if it had
 * to be (F300 | rn, rd << 8 | 15). MSR APSR_nzcvq, rn writes N Z C V Q
 * from rn's top bits (F380 | rn, 8800). Checked against
 * arm-none-eabi-as.
 */
void t2_ssat16(uint32_t rd, uint32_t rn)
{
    t2_emit32((uint16_t)(0xF300u | rn), (uint16_t)((rd << 8) | 15u));
}

/*
 * USAT rd, #16, rn: rn, read as signed, saturated to 0..0xFFFF, Q set if
 * it had to be (F380 | rn, rd << 8 | 16) -- MSR's first halfword, told
 * apart by the second's top bit. Checked against arm-none-eabi-as.
 */
void t2_usat16(uint32_t rd, uint32_t rn)
{
    t2_emit32((uint16_t)(0xF380u | rn), (uint16_t)((rd << 8) | 16u));
}

void t2_msr_apsr_nzcvq(uint32_t rn)
{
    t2_emit32((uint16_t)(0xF380u | rn), 0x8800u);
}

/* PKHBT rd, rn, rm, LSL #16: rn's low halfword, rm's low one above it. */
void t2_pkhbt16(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_emit32((uint16_t)(0xEAC0u | rn), (uint16_t)(0x4000u | (rd << 8) | rm));
}

/* PKHTB rd, rn, rm, ASR #16: rn's high halfword, rm's high one below it. */
void t2_pkhtb16(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_emit32((uint16_t)(0xEAC0u | rn), (uint16_t)(0x4020u | (rd << 8) | rm));
}

/* BIC.W rd, rn, rm. */
void t2_bic(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_emit32((uint16_t)(0xEA20u | rn), (uint16_t)((rd << 8) | rm));
}

void t2_orn(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_emit32((uint16_t)(0xEA60u | rn), (uint16_t)((rd << 8) | rm));
}

/* LSRS rd, rm, #1: the bit shifted out in C, any registers. */
void t2_lsrs1(uint32_t rd, uint32_t rm)
{
    if (rd < 8u && rm < 8u) {
        t2_emit16((uint16_t)(0x0840u | (rm << 3) | rd));
    } else {
        t2_emit32(0xEA5Fu, (uint16_t)(0x0050u | (rd << 8) | rm));
    }
}

/* STR, STRH or STRB rt, [rn], #size: rn after it the next element. */
void t2_st_post(uint32_t rt, uint32_t rn, uint32_t size)
{
    const uint32_t op = (size == 4u) ? 0x40u : (size == 2u) ? 0x20u : 0u;

    t2_emit32((uint16_t)(0xF800u | op | rn), (uint16_t)((rt << 12) | 0x0B00u | size));
}

/*
 * LDRD and STRD rt, rt2, [rn, #off]: false, and nothing emitted, for an
 * offset past 1020 or not a multiple of 4. The address must be aligned
 * to 4, which neither instruction forgives on any core.
 */
bool t2_ldrd_imm(uint32_t rt, uint32_t rt2, uint32_t rn, uint32_t off)
{
    if (off > 1020u || (off & 3u) != 0u) {
        return false;
    }
    t2_emit32((uint16_t)(0xE9D0u | rn), (uint16_t)((rt << 12) | (rt2 << 8) | (off >> 2)));
    return true;
}

bool t2_strd_imm(uint32_t rt, uint32_t rt2, uint32_t rn, uint32_t off)
{
    if (off > 1020u || (off & 3u) != 0u) {
        return false;
    }
    t2_emit32((uint16_t)(0xE9C0u | rn), (uint16_t)((rt << 12) | (rt2 << 8) | (off >> 2)));
    return true;
}

/* USAD8 rd, rn, rm: the four bytes' absolute differences, summed. */
void t2_usad8(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_emit32((uint16_t)(0xFB70u | rn), (uint16_t)(0xF000u | (rd << 8) | rm));
}

void t2_rev(uint32_t rd, uint32_t rm)
{
    t2_emit32((uint16_t)(0xFA90u | rm), (uint16_t)(0xF080u | (rd << 8) | rm));
}

void t2_rev16(uint32_t rd, uint32_t rm)
{
    t2_emit32((uint16_t)(0xFA90u | rm), (uint16_t)(0xF090u | (rd << 8) | rm));
}

/* REVSH.W: the low halfword's bytes swapped, sign-extended (a big-endian int16). */
void t2_revsh(uint32_t rd, uint32_t rm)
{
    t2_emit32((uint16_t)(0xFA90u | rm), (uint16_t)(0xF0B0u | (rd << 8) | rm));
}

void t2_rbit(uint32_t rd, uint32_t rm)
{
    t2_emit32((uint16_t)(0xFA90u | rm), (uint16_t)(0xF0A0u | (rd << 8) | rm));
}

void t2_clz(uint32_t rd, uint32_t rm)
{
    t2_emit32((uint16_t)(0xFAB0u | rm), (uint16_t)(0xF080u | (rd << 8) | rm));
}

/* Sign and zero extension. */
void t2_sxtb(uint32_t rd, uint32_t rm)
{
    t2_emit32(0xFA4Fu, (uint16_t)(0xF080u | (rd << 8) | rm));
}
/*
 * The extend-and-add family: rd = rn + extend(rm ROR 8*rot), by `kind`
 * (T2_XTA_*): SXTAH, UXTAH, SXTAB16, UXTAB16 -- the last two two
 * halfword lanes, each adding the byte below it. rn of 15 is the plain
 * extend, which t2_sxth and the rest are.
 */
void t2_xta(uint32_t kind, uint32_t rd, uint32_t rn, uint32_t rm, uint32_t rot)
{
    t2_emit32((uint16_t)(0xFA00u | (kind << 4) | rn),
              (uint16_t)(0xF080u | (rd << 8) | ((rot & 3u) << 4) | rm));
}

void t2_sxth(uint32_t rd, uint32_t rm)
{
    t2_emit32(0xFA0Fu, (uint16_t)(0xF080u | (rd << 8) | rm));
}
void t2_uxtb(uint32_t rd, uint32_t rm)
{
    t2_emit32(0xFA5Fu, (uint16_t)(0xF080u | (rd << 8) | rm));
}
void t2_uxth(uint32_t rd, uint32_t rm)
{
    t2_emit32(0xFA1Fu, (uint16_t)(0xF080u | (rd << 8) | rm));
}

/* ------------------------------------------------------------------ */
/* VFP, single precision                                               */
/* ------------------------------------------------------------------ */

/*
 * Only S0-S2 are used, so the D/N/M bits below are always the low bit of
 * the register number and the V fields the rest. Spelling that out
 * rather than hiding it: every VFP encoding splits a register across two
 * non-adjacent fields, and putting both halves in the wrong place is the
 * failure this file has already had once with a Thumb-2 shift amount --
 * it assembles, and it names a different register.
 */
#define VFP_VD(n) (((n) >> 1) & 0xFu)
#define VFP_D(n) ((n) & 1u)

/* VMOV Sn, Rt (op 0) and VMOV Rt, Sn (op 1). */
void t2_vmov_core(uint32_t sn, uint32_t rt, bool to_core)
{
    t2_emit32((uint16_t)(0xEE00u | (to_core ? 0x10u : 0u) | VFP_VD(sn)),
              (uint16_t)((rt << 12) | 0x0A10u | (VFP_D(sn) << 7)));
}

/*
 * The three-register arithmetic group: VADD, VSUB, VMUL, VDIV .F32.
 * `hi` selects the opcode block and `sub` the bit 6 that separates VADD
 * from VSUB inside it.
 */
/*
 * **The N bit is bit 7 of the *second* halfword.**
 *
 * It carries sn's low bit, and this put it at bit 7 of the *first* --
 * where the encoding has nothing, so the instruction assembled with
 * N clear regardless. Harmless for as long as every caller passed an
 * even `sn`, which both of the original two did (`vadd s0, s0, s1` and
 * friends), and wrong the moment one did not: the fused multiply-add
 * lowering passes `sn = s1` and every FMA read s0 as its multiplicand.
 *
 * Checked against the assembler rather than the manual --
 * `vfma.f32 s0, s1, s2` is `eea0 0a81` and this emitted `eea0 0a01`.
 * That is the whole difference, and it cost a wrong answer on fptest's
 * mixed kernel with four other kernels agreeing.
 *
 * The lesson this file already carries twice, in a third place: an
 * encoder whose wrong answers are other valid instructions has to be
 * tested against the assembler at its *boundary* values, and for a
 * register field that means an odd one.
 *
 * **And it had a fourth, the same mistake the other way round**: the D
 * bit -- sd's low bit -- is bit 6 of the *first* halfword, and this put
 * it at bit 6 of the second, which is `sub`. With an odd sd, VADD
 * became VSUB writing the even register below. Every caller passed s0
 * until the vector lowering wanted more; t2-check-encodings asks for
 * odd registers in all three places now.
 */
void t2_vfp3(uint16_t hi, bool sub, uint32_t sd, uint32_t sn, uint32_t sm)
{
    t2_emit32((uint16_t)(hi | (VFP_D(sd) << 6) | VFP_VD(sn)),
              (uint16_t)((VFP_VD(sd) << 12) | 0x0A00u | (VFP_D(sn) << 7) |
                         (sub ? 0x40u : 0u) | (VFP_D(sm) << 5) | VFP_VD(sm)));
}

/*
 * VLDR and VSTR Sd, [Rn, #off]: off a multiple of 4 below 1024, added
 * (U set) -- what the vector unit's element loop reads and writes.
 */
void t2_vldr(uint32_t sd, uint32_t rn, uint32_t off)
{
    t2_emit32((uint16_t)(0xED90u | (VFP_D(sd) << 6) | rn),
              (uint16_t)((VFP_VD(sd) << 12) | 0x0A00u | ((off >> 2) & 0xFFu)));
}

void t2_vstr(uint32_t sd, uint32_t rn, uint32_t off)
{
    t2_emit32((uint16_t)(0xED80u | (VFP_D(sd) << 6) | rn),
              (uint16_t)((VFP_VD(sd) << 12) | 0x0A00u | ((off >> 2) & 0xFFu)));
}

void t2_vfp1(uint16_t hi, bool b7, uint32_t sd, uint32_t sm)
{
    t2_emit32((uint16_t)(hi | (VFP_D(sd) << 6)),
              (uint16_t)((VFP_VD(sd) << 12) | 0x0A40u | (b7 ? 0x80u : 0u) |
                         (VFP_D(sm) << 5) | VFP_VD(sm)));
}

void t2_vcvt_16(uint32_t sd, bool is_signed)
{
    t2_emit32((uint16_t)((is_signed ? 0xEEBEu : 0xEEBFu) | (VFP_D(sd) << 6)),
              (uint16_t)((VFP_VD(sd) << 12) | 0x0A48u)); /* 16 less no fraction */
}

void t2_vsqrt(uint32_t sd, uint32_t sm)
{
    t2_vfp1(T2_VSQRT_VNEG, true, sd, sm);
}

/* VCMP Sd, Sm, or VCMPE (`e`: invalid for a quiet NaN too), into FPSCR. */
void t2_vcmp(uint32_t sd, uint32_t sm, bool e)
{
    t2_emit32((uint16_t)(0xEEB4u | (VFP_D(sd) << 6)),
              (uint16_t)((VFP_VD(sd) << 12) | 0x0A40u | (e ? 0x80u : 0u) |
                         (VFP_D(sm) << 5) | VFP_VD(sm)));
}

/* VMRS APSR_nzcv, FPSCR: the comparison's flags. */
void t2_vmrs_apsr(void)
{
    t2_emit32(0xEEF1u, 0xFA10u);
}

/*
 * MVE (Helium), Armv8.1-M's 128-bit vectors: Q0-Q7, which are S0-S31 --
 * so Q4-Q7 are the callee-saved S16-S31, and a block uses Q0-Q3 only.
 * A Q register's number is three bits, at 15:13 of the second halfword
 * for the destination, 3:1 of the first for Qn and of the second for
 * Qm; checked against the assembler at Q7 (t2-check-encodings.sh).
 */

/* VLDRW.U32 / VSTRW.32 Qd, [Rn, #off]: off a multiple of 4 in -508..508. */
static void mve_mem(uint16_t lo, bool load, uint32_t qd, uint32_t rn, int32_t off,
                    uint32_t scale)
{
    const uint32_t mag = (uint32_t)((off < 0) ? -off : off) >> scale;

    t2_emit32((uint16_t)(0xED00u | 0x100u | ((off >= 0) ? 0x80u : 0u) |
                         (load ? 0x10u : 0u) | rn),
              (uint16_t)((qd << 13) | lo | (mag & 0x7Fu)));
}

void t2_vldrw(uint32_t qd, uint32_t rn, int32_t off)
{
    mve_mem(0x1F00u, true, qd, rn, off, 2u);
}

void t2_vstrw(uint32_t qd, uint32_t rn, int32_t off)
{
    mve_mem(0x1F00u, false, qd, rn, off, 2u);
}

/* VLDRB.U8 / VSTRB.8 Qd, [Rn, #off]: off in -127..127, any alignment. */
void t2_vldrb(uint32_t qd, uint32_t rn, int32_t off)
{
    mve_mem(0x1E00u, true, qd, rn, off, 0u);
}

void t2_vstrb(uint32_t qd, uint32_t rn, int32_t off)
{
    mve_mem(0x1E00u, false, qd, rn, off, 0u);
}

/* The three-register integer family: `hi` the first halfword's op, U
 * and size, `lo` the second's op. */
void t2_mve3(uint16_t hi, uint16_t lo, uint32_t qd, uint32_t qn, uint32_t qm)
{
    t2_emit32((uint16_t)(hi | (qn << 1)), (uint16_t)((qd << 13) | lo | (qm << 1)));
}

/* VSHL.S/U<size> Qd, Qm, Qn: each lane of Qm by the signed byte at the
 * bottom of Qn's -- left when positive, right when negative. */
void t2_vshl(uint32_t sew, bool u, uint32_t qd, uint32_t qval, uint32_t qshift)
{
    t2_mve3((uint16_t)(0xEF00u | (u ? T2_MVE_U : 0u) | (sew << 4)), 0x0440u, qd,
            qshift, qval);
}

void t2_vneg(uint32_t sew, uint32_t qd, uint32_t qm)
{
    t2_emit32((uint16_t)(0xFFB1u | (sew << 2)), (uint16_t)((qd << 13) | 0x03C0u | (qm << 1)));
}

/* VDUP.<8|16|32> Qd, Rt: B for 8, E for 16. */
void t2_vdup(uint32_t sew, uint32_t qd, uint32_t rt)
{
    t2_emit32((uint16_t)(0xEEA0u | ((sew == 0u) ? 0x40u : 0u) | (qd << 1)),
              (uint16_t)((rt << 12) | 0x0B10u | ((sew == 1u) ? 0x20u : 0u)));
}

/*
 * The widening loads and narrowing stores, element for element in
 * order: VLDRB.<S|U>16 (8 bytes to 8 halfwords) and VLDRH.<S|U>32 (4
 * halfwords to 4 words) for a source element width of 8 or 16; VSTRB.16
 * and VSTRH.32 the other way. Rn r0-r7 only -- a three-bit field -- and
 * off non-negative: bytes for the byte forms, below 128; even, below
 * 256, for the halfword ones.
 */
void t2_vldr_widen(uint32_t sew, bool sign, uint32_t qd, uint32_t rn, uint32_t off)
{
    const uint16_t u = sign ? 0u : 0x1000u;

    if (sew == 0u) {
        t2_emit32((uint16_t)(0xED90u | u | rn), (uint16_t)((qd << 13) | 0x0E80u | (off & 0x7Fu)));
    } else {
        t2_emit32((uint16_t)(0xED98u | u | rn),
                  (uint16_t)((qd << 13) | 0x0F00u | ((off >> 1) & 0x7Fu)));
    }
}

void t2_vstr_narrow(uint32_t sew, uint32_t qd, uint32_t rn, uint32_t off)
{
    if (sew == 0u) {
        t2_emit32((uint16_t)(0xED80u | rn), (uint16_t)((qd << 13) | 0x0E80u | (off & 0x7Fu)));
    } else {
        t2_emit32((uint16_t)(0xED88u | rn),
                  (uint16_t)((qd << 13) | 0x0F00u | ((off >> 1) & 0x7Fu)));
    }
}

/*
 * The Helium dot product's five (emit_dot_inline), each held to the
 * assembler by t2-check-encodings: VLDRH.16 Qd, [Rn, #off] (eight
 * halfwords, off even and below 256); the gather VLDRH.U16 Qd, [Rn, Qm]
 * (eight halfwords at Rn plus each lane's unsigned 16-bit byte offset);
 * VIDUP.U<size> Qd, Rn, #imm (Rn + i * imm; Rn even, imm 1, 2, 4 or 8, and
 * Rn written back); VMUL.I16 Qd, Qn, Rm; VMLAVA.S16 Rda, Qn, Qm (Rda +=
 * the eight products' sum, modulo 2^32; Rda even).
 */
void t2_vldrh16(uint32_t qd, uint32_t rn, uint32_t off)
{
    t2_emit32((uint16_t)(0xED90u | rn), (uint16_t)((qd << 13) | 0x1E80u | ((off >> 1) & 0x7Fu)));
}

void t2_vldrh16_gather(uint32_t qd, uint32_t rn, uint32_t qm)
{
    t2_emit32((uint16_t)(0xFC90u | rn), (uint16_t)((qd << 13) | 0x0E90u | (qm << 1)));
}

void t2_vidup(uint32_t sew, uint32_t qd, uint32_t rn, uint32_t imm)
{
    const uint32_t c = (imm == 8u) ? 3u : (imm == 4u) ? 2u : (imm == 2u) ? 1u : 0u;

    t2_emit32((uint16_t)(0xEE01u | (sew << 4) | (rn & 0xEu)),
              (uint16_t)((qd << 13) | 0x0F6Eu | ((c >> 1) << 7) | (c & 1u)));
}

void t2_vmul16_scalar(uint32_t qd, uint32_t qn, uint32_t rm)
{
    t2_emit32((uint16_t)(0xEE11u | (qn << 1)), (uint16_t)((qd << 13) | 0x1E60u | rm));
}

void t2_vmlava16(uint32_t rda, uint32_t qn, uint32_t qm)
{
    t2_emit32((uint16_t)(0xEEF0u | (qn << 1)), (uint16_t)(((rda >> 1) << 13) | 0x0E20u | (qm << 1)));
}

/* VCMP.I<size> NE, Qn, Qm: P0's bytes set where the lanes differ. */
void t2_vcmp_ne(uint32_t sew, uint32_t qn, uint32_t qm)
{
    t2_emit32((uint16_t)(0xFE01u | (sew << 4) | (qn << 1)), (uint16_t)(0x0F80u | (qm << 1)));
}

/*
 * VCMP.<I|U|S><size> cc, Qn, Qm: P0's bytes set for each lane where the
 * condition holds (T2_VCC_*: bit 2 signed, bit 1 the encoding's bit 7,
 * bit 0 its bit 0). From arm-none-eabi-as -mcpu=cortex-m55: vcmp.i8 eq,
 * q0, q1 is FE01 0F02, vcmp.u8 hi, q0, q1 FE01 0F83, vcmp.s8 le, q0, q1
 * FE01 1F83, vcmp.i32 eq, q3, q1 FE27 0F02.
 */
void t2_vcmp_mve(uint32_t sew, uint32_t cc, uint32_t qn, uint32_t qm)
{
    t2_emit32((uint16_t)(0xFE01u | (sew << 4) | (qn << 1)),
              (uint16_t)(0x0F00u | (((cc >> 2) & 1u) << 12) | (((cc >> 1) & 1u) << 7) |
                         (cc & 1u) | (qm << 1)));
}

/* VCMP.F32 cc, Qn, Qm, by the same bits: vcmp.f32 gt, q1, q0 is EE33 1F01.
 * An operand that is a NaN makes LT and LE true, being "not GE", "not GT". */
void t2_vfcmp_mve(uint32_t cc, uint32_t qn, uint32_t qm)
{
    t2_emit32((uint16_t)(0xEE31u | (qn << 1)),
              (uint16_t)(0x0F00u | (((cc >> 2) & 1u) << 12) | (((cc >> 1) & 1u) << 7) |
                         (cc & 1u) | (qm << 1)));
}

/* VPST: the next instruction predicated on P0. */
void t2_vpst(void)
{
    t2_emit32(0xFE71u, 0x0F4Du);
}

/* The across-vector reductions into Rda: VADDVA (Rda += the lanes'
 * sum, in 32 bits), VMINV and VMAXV (Rda = the extreme of Rda's low
 * element and the lanes). */
void t2_vredv(uint16_t hi, uint16_t lo, uint32_t sew, bool u, uint32_t rda,
              uint32_t qm)
{
    t2_emit32((uint16_t)(hi | (u ? T2_MVE_U : 0u) | (sew << 2)),
              (uint16_t)((rda << 12) | lo | (qm << 1)));
}

/* VCTP.<8|16|32> Rn: P0's first Rn elements' bytes set, the rest clear. */
void t2_vctp(uint32_t sew, uint32_t rn)
{
    t2_emit32((uint16_t)(0xF000u | (sew << 4) | rn), 0xE801u);
}

/* VMSR P0, Rt and VMRS Rt, P0: the predicate, a bit a byte lane. */
void t2_vmsr_p0(uint32_t rt)
{
    t2_emit32(0xEEEDu, (uint16_t)((rt << 12) | 0x0A10u));
}

void t2_vmrs_p0(uint32_t rt)
{
    t2_emit32(0xEEFDu, (uint16_t)((rt << 12) | 0x0A10u));
}

/* USAT Rd, #sat, Rn: Rn clamped to 0..2^sat - 1. */
void t2_usat(uint32_t rd, uint32_t sat, uint32_t rn)
{
    t2_emit32((uint16_t)(0xF380u | rn), (uint16_t)((rd << 8) | (sat & 31u)));
}

/* SSAT Rd, #sat, Rn: the field holds sat - 1, where USAT's holds sat. */
void t2_ssat(uint32_t rd, uint32_t sat, uint32_t rn)
{
    t2_emit32((uint16_t)(0xF300u | rn), (uint16_t)((rd << 8) | ((sat - 1u) & 31u)));
}

/* VMRS Rt, FPSCR and VMSR FPSCR, Rt. */
void t2_vmrs(uint32_t rt)
{
    t2_emit32(0xEEF1u, (uint16_t)((rt << 12) | 0x0A10u));
}

void t2_vmsr(uint32_t rt)
{
    t2_emit32(0xEEE1u, (uint16_t)((rt << 12) | 0x0A10u));
}

/* RBIT Rd, Rm -- reverses all 32 bits; see the flag note in ir_lower.c. */

/* ------------------------------------------------------------------ */
/* Control flow                                                        */
/* ------------------------------------------------------------------ */

/* Condition codes, as the cond field of a Thumb-2 conditional branch. */
uint32_t t2_cond(uint8_t c)
{
    switch ((emu_ir_cond_t)c) {
    case EMU_IR_C_EQ:
        return 0x0u;
    case EMU_IR_C_NE:
        return 0x1u;
    case EMU_IR_C_LTU:
        return 0x3u; /* CC/LO */
    case EMU_IR_C_GEU:
        return 0x2u; /* CS/HS */
    case EMU_IR_C_LT:
        return 0xBu;
    case EMU_IR_C_GE:
        return 0xAu;
    case EMU_IR_C_LE:
        return 0xDu;
    case EMU_IR_C_GT:
        return 0xCu;
    case EMU_IR_C_LEU:
        return 0x9u; /* LS */
    case EMU_IR_C_GTU:
        return 0x8u; /* HI */
    case EMU_IR_C_MI:
        return 0x4u;
    case EMU_IR_C_PL:
        return 0x5u;
    case EMU_IR_C_VS:
        return 0x6u;
    case EMU_IR_C_VC:
        return 0x7u;
    default:
        return 0xEu; /* AL */
    }
}

/*
 * Call an absolute address. BLX takes the target in a register, so the
 * address is materialised into r12 -- the one scratch register AAPCS
 * lets a callee clobber and that is not an argument.
 */
void t2_call(const void *fn)
{
    t2_imm32(T2_R12, (uint32_t)(uintptr_t)fn);
    t2_blx(T2_R12);
}

void t2_blx(uint32_t rm)
{
    t2_emit16((uint16_t)(0x4780u | (rm << 3))); /* BLX rm */
}

/*
 * Forward branches, with the displacement filled in by t2_patch_branch
 * once the target is known.
 */
uint8_t *t2_b_forward(void)
{
    uint8_t *const at = emu_jit_here();

    t2_emit32(0xF000u, 0xB800u); /* B.W  <label>  (T4) */
    return at;
}

uint8_t *t2_bcond_forward(uint32_t cond)
{
    uint8_t *const at = emu_jit_here();

    t2_emit32((uint16_t)(0xF000u | (cond << 6)), 0x8000u); /* B<c>.W (T3) */
    return at;
}

/*
 * The 16-bit forms, for a target known to be close: B<c> T1 reaches
 * -256..+254 bytes and B T2 -2048..+2046. Patched by t2_patch_branch_n,
 * which refuses a target out of reach rather than truncating it.
 */
uint8_t *t2_b_forward_n(void)
{
    uint8_t *const at = emu_jit_here();

    t2_emit16(0xE000u);
    return at;
}

uint8_t *t2_bcond_forward_n(uint32_t cond)
{
    uint8_t *const at = emu_jit_here();

    t2_emit16((uint16_t)(0xD000u | (cond << 8)));
    return at;
}

bool t2_patch_branch_n(uint8_t *at, const uint8_t *target, bool conditional)
{
    uint16_t *const hw = (uint16_t *)(void *)at;
    const int32_t off = (int32_t)(target - (at + 4));

    if ((off & 1) != 0) {
        return false;
    }
    if (conditional) {
        if (off < -256 || off > 254) {
            return false;
        }
        hw[0] = (uint16_t)((hw[0] & 0xFF00u) | (((uint32_t)off >> 1) & 0xFFu));
    } else {
        if (off < -2048 || off > 2046) {
            return false;
        }
        hw[0] = (uint16_t)(0xE000u | (((uint32_t)off >> 1) & 0x7FFu));
    }
    return true;
}

/*
 * LDR.W (literal), T2, with U set: the word at Align(pc, 4) + imm12,
 * where pc reads as the instruction's address plus 4. Forward only,
 * because the literal follows the code that loads it.
 *
 * Align(pc, 4) is why a block must keep its alignment when it moves:
 * shifted by two bytes, a load at an address that is 2 mod 4 would
 * round to a different word and every literal would be off by one
 * halfword. The framework aligns every block start to 4, at
 * translation and at compaction alike.
 */
uint8_t *t2_ldr_literal(uint32_t rt)
{
    uint8_t *const at = emu_jit_here();

    t2_emit32(0xF8DFu, (uint16_t)(rt << 12));
    return at;
}

bool t2_patch_literal(uint8_t *at, const uint8_t *literal)
{
    uint16_t *const hw = (uint16_t *)(void *)at;
    const uintptr_t pc = ((uintptr_t)at + 4u) & ~(uintptr_t)3u;
    const intptr_t off = (intptr_t)((uintptr_t)literal - pc);

    if (((uintptr_t)literal & 3u) != 0u || off < 0 || off > 4095) {
        return false;
    }
    hw[1] = (uint16_t)((hw[1] & 0xF000u) | (uint32_t)off);
    return true;
}

/*
 * Guarded on overflow because `at` may be past the end of a buffer that
 * stopped accepting emissions -- the block is discarded either way, and
 * writing through the pointer would corrupt whatever follows.
 *
 * **For a branch in the block being emitted, and nothing else.** A
 * branch in a block that has already been committed is t2_write_branch:
 * the flag says nothing about that block, and a patch that quietly does
 * not happen there leaves a jump aimed at code that is about to move.
 */
void t2_patch_branch(uint8_t *at, const uint8_t *target, bool conditional)
{
    if (at == NULL || emu_jit_overflowed()) {
        return;
    }
    t2_write_branch(at, target, conditional);
}

void t2_write_branch(uint8_t *at, const uint8_t *target, bool conditional)
{
    uint16_t *const hw = (uint16_t *)(void *)at;
    /* A branch reads pc as its own address plus 4. */
    const uint32_t imm = (uint32_t)(int32_t)(target - (at + 4)) >> 1;

    if (conditional) {
        const uint32_t s = (imm >> 19) & 1u;

        hw[0] =
            (uint16_t)((hw[0] & 0xFBC0u) | (s << 10) | ((imm >> 11) & 0x3Fu));
        hw[1] = (uint16_t)(0x8000u | (((imm >> 18) & 1u) << 11) |
                           (((imm >> 17) & 1u) << 13) | (imm & 0x7FFu));
    } else {
        /* T4: J1 and J2 are stored inverted against S. */
        const uint32_t s = (imm >> 23) & 1u;
        const uint32_t j1 = (~((imm >> 22) ^ s)) & 1u;
        const uint32_t j2 = (~((imm >> 21) ^ s)) & 1u;

        hw[0] = (uint16_t)(0xF000u | (s << 10) | ((imm >> 11) & 0x3FFu));
        hw[1] = (uint16_t)(0x9000u | (j1 << 13) | (j2 << 11) | (imm & 0x7FFu));
    }
}

/*
 * The registers a block may hand to the allocator.
 *
 * r4 and r5 are the cpu pointer and the retired count, r0-r3 and r12 are
 * scratch and the AAPCS argument registers, and sp is the frame -- so
 * these six are the whole of what is callee-saved and free. Low ones
 * first, because a list confined to r0-r7 fits the 16-bit PUSH.
 */
const uint32_t t2_alloc_regs[T2_ALLOC_REGS] = {6u, 7u, 8u, 9u, 10u};

/*
 * PUSH and POP of an explicit register list, taking the 16-bit form when
 * the list fits it.
 *
 * The 16-bit encodings reach r0-r7 plus LR (or PC), which covers the
 * common case here -- three fixed registers and at most two allocated --
 * and saves four bytes a block on the host where bytes are the currency.
 * Anything higher needs the 32-bit form, and handing a high register to
 * the narrow one would not fault: it would push a different register.
 */
void t2_push(uint32_t list)
{
    if ((list & ~0x40FFu) == 0u) {
        t2_emit16(
            (uint16_t)(0xB400u | ((list >> 6) & 0x100u) | (list & 0xFFu)));
        return;
    }
    t2_emit32(0xE92Du, (uint16_t)(list & 0x5FFFu));
}

void t2_pop(uint32_t list)
{
    if ((list & ~0x80FFu) == 0u) {
        t2_emit16(
            (uint16_t)(0xBC00u | ((list >> 7) & 0x100u) | (list & 0xFFu)));
        return;
    }
    t2_emit32(0xE8BDu, (uint16_t)(list & 0xDFFFu));
}

/* MUL.W rd, rn, rm -- the low 32 bits of the product. */
void t2_mul(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_emit32((uint16_t)(0xFB00u | rn), (uint16_t)(0xF000u | (rd << 8) | rm));
}

/*
 * MLA rd, rn, rm, ra  ->  rd = ra + rn * rm
 * MLS rd, rn, rm, ra  ->  rd = ra - rn * rm
 *
 * The same encoding as MUL with the accumulator in the field MUL sets to
 * 0xF -- which is how the architecture spells "no accumulator" -- and
 * bit 4 of the second halfword choosing subtract.
 *
 * Checked against the assembler, since an encoder whose wrong answers
 * are other valid instructions is this project's most-repeated defect:
 *   mla r0, r1, r2, r3  is  fb01 3002
 *   mls r0, r1, r2, r3  is  fb01 3012
 * and `ra` at 0xF turns either back into a plain MUL, silently. Passing
 * r15 here would therefore drop the accumulate rather than fault, so
 * callers must not.
 */
void t2_mla(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t ra, bool sub)
{
    t2_emit32((uint16_t)(0xFB00u | rn),
              (uint16_t)((ra << 12) | (rd << 8) | (sub ? 0x10u : 0u) | rm));
}

/*
 * SMULL / UMULL rdlo, rdhi, rn, rm -- the full 64-bit product.
 *
 * The high-half opcodes need this; MUL.W gives only the low 32 bits.
 * rdlo and rdhi must differ, which is the caller's business.
 */
void t2_mull(bool sign, uint32_t rdlo, uint32_t rdhi, uint32_t rn, uint32_t rm)
{
    t2_emit32((uint16_t)((sign ? 0xFB80u : 0xFBA0u) | rn),
              (uint16_t)((rdlo << 12) | (rdhi << 8) | rm));
}

/*
 * SDIV and UDIV, T1.
 *
 * ARMv7E-M has both, so a Cortex-M3 and above can divide in hardware --
 * which is the whole reason the frontend normalises rather than calling
 * a helper.
 *
 * **They do not fault.** ARM returns zero for a division by zero and
 * INT_MIN for INT_MIN / -1, where x86 raises #DE for both. That is why
 * EMU_IR_DIV* is defined with a precondition instead of a guest's
 * semantics: neither host's answer is RISC-V's, so neither backend is
 * the right place to decide.
 */
void t2_sdiv(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_emit32((uint16_t)(0xFB90u | rn), (uint16_t)(0xF0F0u | (rd << 8) | rm));
}

void t2_udiv(uint32_t rd, uint32_t rn, uint32_t rm)
{
    t2_emit32((uint16_t)(0xFBB0u | rn), (uint16_t)(0xF0F0u | (rd << 8) | rm));
}

/*
 * MLS: rd = ra - rn * rm.
 *
 * There is no remainder instruction, so a remainder is a divide, a
 * multiply and a subtract -- and MLS folds the last two into one.
 */
void t2_mls(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t ra)
{
    t2_emit32((uint16_t)(0xFB00u | rn),
              (uint16_t)((ra << 12) | (rd << 8) | 0x0010u | rm));
}

/* ------------------------------------------------------------------ */
/* Making emitted code fetchable                                        */
/* ------------------------------------------------------------------ */

/*
 * The platform's half, and the *only* `board_*` symbol emucore names.
 *
 * The contract and the documentation are in
 * src/platform/common/board_api.h; the prototype is repeated here because
 * src/emu/ is portable C11 with no platform dependency and so cannot
 * include that header. Two prototypes for one function is a drift risk,
 * and it is bounded: the signature is two arguments and a void return,
 * and a mismatch is a compile error at the definition site rather than
 * anything silent.
 *
 * **It is not weak any more, and that is the point of the move.** A weak
 * no-op here meant a new platform got cache maintenance that silently did
 * nothing -- which on a part with caches is not a wrong answer but
 * arbitrary code, on reuse of the buffer rather than on first write. The
 * Cortex-M55 port was written with no override and linked perfectly.
 * Every board defines this now, answering with nothing where there is
 * nothing to do, which is how board_api.h says a platform declines
 * everything else.
 */
void board_sync_icache(const void *addr, uint32_t len);

void t2_sync_code(const void *addr, uint32_t len)
{
    board_sync_icache(addr, len);

    /*
     * DSB before ISB, and both after the maintenance: the DSB makes the
     * writes (and any cache operations above) complete, the ISB flushes
     * the pipeline so nothing already fetched from these addresses is
     * executed. On a part without caches this pair alone is sufficient
     * and is what the M4 relies on.
     *
     * Guarded on the host architecture, not on EMU_HOST_JIT_THUMB2,
     * because the *encoders* in this file are plain C that writes bytes
     * and scripts/t2-check-encodings.sh compiles them for the build
     * machine to check them against the assembler. The barriers are the
     * one thing here that needs an ARM to exist on.
     */
#if defined(__arm__) || defined(__thumb__)
    __asm__ volatile("dsb 0xF" ::: "memory");
    __asm__ volatile("isb 0xF" ::: "memory");
#endif
}

#endif /* EMU_HOST_JIT_THUMB2 */
