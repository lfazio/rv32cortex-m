/* SPDX-License-Identifier: Apache-2.0 */
/*
 * emu_x86_64.c - x86-64 encoding. See emu_x86_64.h.
 */

#include "emu/emu_x86_64.h"

#include <stddef.h>
#include <string.h>

#if defined(__x86_64__)

/*
 * REX, emitted only when it is needed.
 *
 * 0100WRXB: W widens the operation to 64 bits, R extends the ModRM reg
 * field and B the rm field. Omitting it when no bit is set matters --
 * a redundant 0x40 is legal but costs a byte on every instruction, and
 * on the target that shares a code cache with the guest, bytes are the
 * currency.
 *
 * One trap this opens: with a REX prefix present, encodings 4..7 of a
 * *byte* operand mean SPL/BPL/SIL/DIL rather than AH/CH/DH/BH. Nothing
 * here takes a byte operand above al, so the question does not arise --
 * but it is the reason the byte helpers below are written in terms of
 * eax specifically rather than a parameter.
 */
static void emit_rex(unsigned w, unsigned reg, unsigned rm)
{
    const unsigned bits = (w != 0u ? 8u : 0u) |
                          (((unsigned)reg >> 3) & 1u) << 2 |
                          (((unsigned)rm >> 3) & 1u);

    if (bits != 0u) {
        emu_jit_emit8((uint8_t)(0x40u | bits));
    }
}

/* ModRM for [rbx + disp]: a byte of it for the guest's registers, four past
 * them. */
static void modrm_cpu(int reg, uint32_t disp)
{
    const uint8_t m = (uint8_t)((((unsigned)reg & 7u) << 3) | (X86_CPU & 7u));

    if (disp < 128u) {
        emu_jit_emit8((uint8_t)(0x40u | m));
        emu_jit_emit8((uint8_t)disp);
        return;
    }
    emu_jit_emit8((uint8_t)(0x80u | m));
    emu_jit_emit32(disp);
}

/* [rsp + disp], a frame slot: rsp as a base needs the SIB byte. */
static void modrm_rsp(int reg, uint32_t disp)
{
    const uint8_t m = (uint8_t)((((unsigned)reg & 7u) << 3) | 4u);

    if (disp < 128u) {
        emu_jit_emit8((uint8_t)(0x40u | m));
        emu_jit_emit8(0x24);
        emu_jit_emit8((uint8_t)disp);
        return;
    }
    emu_jit_emit8((uint8_t)(0x80u | m));
    emu_jit_emit8(0x24);
    emu_jit_emit32(disp);
}

/* mod=11: register-direct. */
static void modrm_rr(int reg, int rm)
{
    emu_jit_emit8(
        (uint8_t)(0xC0u | (((unsigned)reg & 7u) << 3) | ((unsigned)rm & 7u)));
}

void x86_ld_cpu(int dst, uint32_t disp)
{
    emit_rex(0u, (unsigned)dst, X86_CPU);
    emu_jit_emit8(0x8B);
    modrm_cpu(dst, disp);
}

void x86_st_cpu(int src, uint32_t disp)
{
    emit_rex(0u, (unsigned)src, X86_CPU);
    emu_jit_emit8(0x89);
    modrm_cpu(src, disp);
}

void x86_mov_rr(int dst, int src)
{
    emit_rex(0u, (unsigned)src, (unsigned)dst);
    emu_jit_emit8(0x89);
    modrm_rr(src, dst);
}

void x86_mov_imm32(int dst, uint32_t imm)
{
    emit_rex(0u, 0u, (unsigned)dst);
    emu_jit_emit8((uint8_t)(0xB8u + ((unsigned)dst & 7u)));
    emu_jit_emit32(imm);
}

void x86_mov_imm64(int dst, uint64_t imm)
{
    emit_rex(1u, 0u, (unsigned)dst); /* REX.W, and .B if needed */
    emu_jit_emit8((uint8_t)(0xB8u + ((unsigned)dst & 7u)));
    emu_jit_emit64(imm);
}

/*
 * dst <op>= [rsp + disp] -- an ALU instruction reading its right operand
 * straight out of a frame slot.
 *
 * Every IR value lives in a slot, so the alternative is a `mov` into a
 * scratch register followed by the operation: two instructions and four
 * more bytes on *every* binary op with two temps. On the target that
 * shares its code cache with the guest, that is the difference between
 * a working set that fits and one that compacts.
 *
 * The op constants name the `r/m32, r32` direction, where the
 * destination is the memory side. Setting bit 1 selects the `r32, r/m32`
 * form, which is the one that reads memory and writes the register --
 * so `add` 0x01 becomes 0x03, `sub` 0x29 becomes 0x2B, and so on
 * uniformly.
 */
void x86_alu_slot(uint8_t op, int dst, uint32_t disp)
{
    emit_rex(0u, (unsigned)dst, 0u);
    emu_jit_emit8((uint8_t)(op | 0x02u));
    modrm_rsp(dst, disp);
}

/*
 * mov reg, [rsp + disp] and its inverse -- the temp frame.
 *
 * rsp as a base needs the SIB byte, and a register above r7 needs REX.B,
 * which is why these are here rather than open-coded at the call site:
 * they were, and `mov r12d, [rsp+n]` came out as `mov esp, [rsp+n]`. The
 * ModRM reg field is three bits, so the fourth silently went nowhere and
 * the block wrote its stack pointer with a guest value. It did not fault
 * until the return.
 */
void x86_ld_rsp(int reg, uint32_t disp)
{
    emit_rex(0u, (unsigned)reg, 0u);
    emu_jit_emit8(0x8B);
    modrm_rsp(reg, disp);
}

void x86_st_rsp(int reg, uint32_t disp)
{
    emit_rex(0u, (unsigned)reg, 0u);
    emu_jit_emit8(0x89);
    modrm_rsp(reg, disp);
}

void x86_alu_rr(uint8_t op, int dst, int src)
{
    emit_rex(0u, (unsigned)src, (unsigned)dst);
    emu_jit_emit8(op);
    modrm_rr(src, dst);
}

/* The F7 group: /2 not, /3 neg, /4 mul, /5 imul. */
void x86_unary(unsigned ext, int reg)
{
    emit_rex(0u, 0u, (unsigned)reg);
    emu_jit_emit8(0xF7);
    modrm_rr((int)ext, reg);
}

void x86_bswap(int reg)
{
    emit_rex(0u, 0u, (unsigned)reg);
    emu_jit_emit8(0x0F);
    emu_jit_emit8((uint8_t)(0xC8u + ((unsigned)reg & 7u)));
}

void x86_add_imm8(int dst, int8_t imm)
{
    emit_rex(0u, 0u, (unsigned)dst);
    emu_jit_emit8(0x83);
    modrm_rr(0, dst);
    emu_jit_emit8((uint8_t)imm);
}

void x86_and_imm8(int dst, int8_t imm)
{
    emit_rex(0u, 0u, (unsigned)dst);
    emu_jit_emit8(0x83);
    modrm_rr(4, dst);
    emu_jit_emit8((uint8_t)imm);
}

void x86_alu_imm32(unsigned ext, int dst, uint32_t imm)
{
    const int32_t sx = (int32_t)imm;

    emit_rex(0u, 0u, (unsigned)dst);
    if (sx >= -128 && sx <= 127) {
        emu_jit_emit8(0x83); /* ALU r/m32, imm8 sign-extended */
        modrm_rr((int)ext, dst);
        emu_jit_emit8((uint8_t)(int8_t)sx);
        return;
    }
    emu_jit_emit8(0x81); /* ALU r/m32, imm32 */
    modrm_rr((int)ext, dst);
    emu_jit_emit32(imm);
}

void x86_shift_cl(int dst, unsigned ext)
{
    emit_rex(0u, 0u, (unsigned)dst);
    emu_jit_emit8(0xD3);
    emu_jit_emit8((uint8_t)(0xC0u | (ext << 3) | ((unsigned)dst & 7u)));
}

void x86_shift_imm(int dst, unsigned ext, uint32_t amount)
{
    emit_rex(0u, 0u, (unsigned)dst);
    emu_jit_emit8(0xC1);
    emu_jit_emit8((uint8_t)(0xC0u | (ext << 3) | ((unsigned)dst & 7u)));
    emu_jit_emit8((uint8_t)(amount & 31u));
}

/* seto al, and LAHF: ah = SF ZF 0 AF 0 PF 1 CF. */
void x86_seto_al(void)
{
    emu_jit_emit8(0x0F);
    emu_jit_emit8(0x90);
    emu_jit_emit8(0xC0);
}

void x86_lahf(void)
{
    emu_jit_emit8(0x9F);
}

void x86_setcc_eax(uint8_t cc)
{
    emu_jit_emit8(0x0F);
    emu_jit_emit8(X86_SET(cc));
    emu_jit_emit8(0xC0); /* setcc al       */
    emu_jit_emit8(0x0F);
    emu_jit_emit8(0xB6);
    emu_jit_emit8(0xC0); /* movzx eax, al  */
}

static void ext_rr(uint8_t op2, int dst, int src)
{
    emit_rex(0u, (unsigned)dst, (unsigned)src);
    emu_jit_emit8(0x0F);
    emu_jit_emit8(op2);
    modrm_rr(dst, src);
}

void x86_movsx8(int dst, int src)
{
    ext_rr(0xBE, dst, src);
}
void x86_movsx16(int dst, int src)
{
    ext_rr(0xBF, dst, src);
}
void x86_movzx8(int dst, int src)
{
    ext_rr(0xB6, dst, src);
}
void x86_movzx16(int dst, int src)
{
    ext_rr(0xB7, dst, src);
}

uint8_t *x86_jcc32(uint8_t cc)
{
    emu_jit_emit8(0x0F);
    emu_jit_emit8(cc);
    uint8_t *const slot = emu_jit_here();
    emu_jit_emit32(0u);
    return slot;
}

uint8_t *x86_jmp32(void)
{
    emu_jit_emit8(0xE9);
    uint8_t *const slot = emu_jit_here();
    emu_jit_emit32(0u);
    return slot;
}

void x86_patch_rel32(uint8_t *slot, const uint8_t *target)
{
    /*
     * Guarded because the slot may be past the end of an overflowed
     * buffer: emu_jit_here() keeps returning the end pointer once emitting
     * has stopped, and writing through it would corrupt whatever follows.
     * The block is discarded either way, so the patch simply does not
     * happen.
     */
    if (slot == NULL || emu_jit_overflowed()) {
        return;
    }
    x86_write_rel32(slot, target);
}

void x86_write_rel32(uint8_t *slot, const uint8_t *target)
{
    const int32_t rel = (int32_t)(target - (slot + 4));

    memcpy(slot, &rel, sizeof(rel));
}

void x86_call_rax(void)
{
    emu_jit_emit8(0xFF);
    emu_jit_emit8(0xD0);
}

/*
 * The registers a block may hand to the allocator.
 *
 * All four are callee-saved in System V, which is the property that
 * matters: a value in one of them survives a helper call with nothing
 * emitted around it. rbx and rbp are the other two and are already the
 * cpu pointer and the retired count, and rsp is the frame -- so this is
 * the whole of what is available, and why the allocator had to wait for
 * REX support before it could exist at all.
 */
const int x86_alloc_regs[X86_ALLOC_REGS] = {X86_R12, X86_R13, X86_R14, X86_R15};

/* push/pop of a 64-bit register; the operand size is already 64. */
static void x86_push(int reg)
{
    if (reg >= 8) {
        emu_jit_emit8(0x41); /* REX.B        */
    }
    emu_jit_emit8((uint8_t)(0x50u + ((unsigned)reg & 7u)));
}

static void x86_pop(int reg)
{
    if (reg >= 8) {
        emu_jit_emit8(0x41);
    }
    emu_jit_emit8((uint8_t)(0x58u + ((unsigned)reg & 7u)));
}

/*
 * `nsaved` of x86_alloc_regs are pushed, lowest index first, and popped
 * in the mirror order.
 *
 * They land *after* the sub rsp, 8, which matters for alignment: an odd
 * number of them moves rsp 8 out of step with what a call needs, and it
 * is the frame reservation in emu_ir_lower that compensates. Splitting
 * that reasoning across two files is unfortunate; putting the pushes
 * before the pad instead would mean this function had to know the frame
 * size, which is worse.
 */
/* ------------------------------------------------------------------ */
/* SSE, for the floating-point class                                   */
/* ------------------------------------------------------------------ */

/*
 * Only xmm0 and xmm1 are used, so the SSE half never needs REX -- but
 * the *other* operand of a movd is a general register and may be r12 or
 * above, which does. The 0x66/0xF3 mandatory prefix comes before REX,
 * which is the one ordering rule these encodings can get wrong without
 * assembling into nothing: 66 REX 0F is a movd, REX 66 0F is a REX
 * prefix followed by an instruction that ignores it.
 */
static void sse_rr(uint8_t pfx, uint8_t op2, unsigned reg, unsigned rm)
{
    if (pfx != 0u) {
        emu_jit_emit8(pfx);
    }
    emit_rex(0u, reg, rm);
    emu_jit_emit8(0x0F);
    emu_jit_emit8(op2);
    emu_jit_emit8((uint8_t)(0xC0u | ((reg & 7u) << 3) | (rm & 7u)));
}

void x86_movd_to_xmm(int xmm, int gpr)
{
    sse_rr(0x66u, 0x6Eu, (unsigned)xmm, (unsigned)gpr);
}

void x86_movd_from_xmm(int gpr, int xmm)
{
    sse_rr(0x66u, 0x7Eu, (unsigned)xmm, (unsigned)gpr);
}

/*
 * The cryptographic group: AES-NI and PCLMULQDQ, with what they need
 * around them. 66 0F 38 xx and 66 0F 3A xx ib -- the prefix, then REX,
 * then the escape bytes, the order SSE requires.
 */
void x86_sse_0f38(uint8_t op, int dst, int src)
{
    emu_jit_emit8(0x66);
    emit_rex(0u, (unsigned)dst, (unsigned)src);
    emu_jit_emit8(0x0F);
    emu_jit_emit8(0x38);
    emu_jit_emit8(op);
    modrm_rr(dst, src);
}

void x86_pclmulqdq(int dst, int src, uint8_t imm)
{
    emu_jit_emit8(0x66);
    emit_rex(0u, (unsigned)dst, (unsigned)src);
    emu_jit_emit8(0x0F);
    emu_jit_emit8(0x3A);
    emu_jit_emit8(0x44);
    modrm_rr(dst, src);
    emu_jit_emit8(imm);
}

/*
 * pinsrb, pinsrw, pinsrd xmm, r32, imm8: an element of `bytes` from a
 * general register into lane `lane` -- 66 0F 3A 20 and 66 0F 3A 22 /r ib
 * (SSE4.1), 66 0F C4 /r ib (SSE2).
 */
void x86_pinsr(uint32_t bytes, int xmm, int gpr, uint8_t lane)
{
    emu_jit_emit8(0x66);
    emit_rex(0u, (unsigned)xmm, (unsigned)gpr);
    emu_jit_emit8(0x0F);
    if (bytes == 2u) {
        emu_jit_emit8(0xC4);
    } else {
        emu_jit_emit8(0x3A);
        emu_jit_emit8((bytes == 1u) ? 0x20 : 0x22);
    }
    modrm_rr(xmm, gpr);
    emu_jit_emit8(lane);
}

/* pshufd xmm, xmm, imm8: 66 0F 70 /r ib. */
void x86_pshufd(int dst, int src, uint8_t imm)
{
    sse_rr(0x66u, 0x70u, (unsigned)dst, (unsigned)src);
    emu_jit_emit8(imm);
}

/* pxor xmm, xmm: 66 0F EF /r. */
void x86_pxor(int dst, int src)
{
    sse_rr(0x66u, 0xEFu, (unsigned)dst, (unsigned)src);
}

/*
 * movdqu xmm, [base + disp8]: F3 0F 6F /r, mod 01. Not for rsp or r12 as
 * the base, whose rm field means a SIB byte follows; the callers pass a
 * scratch register.
 */
void x86_movdqu_load(int xmm, int base, uint8_t disp)
{
    emu_jit_emit8(0xF3);
    emit_rex(0u, (unsigned)xmm, (unsigned)base);
    emu_jit_emit8(0x0F);
    emu_jit_emit8(0x6F);
    emu_jit_emit8((uint8_t)(0x40u | (((unsigned)xmm & 7u) << 3) |
                            ((unsigned)base & 7u)));
    emu_jit_emit8(disp);
}

/*
 * The guest's vector registers, in the cpu state: movdqu xmm, [rbx +
 * disp32] (F3 0F 6F /r) and its store (F3 0F 7F /r), and movdqu xmm,
 * [base] with no displacement (mod 00, so not rsp, rbp, r12 or r13 as
 * the base -- the callers pass rax).
 */
void x86_movdqu_ld_cpu(int xmm, uint32_t disp)
{
    emu_jit_emit8(0xF3);
    emit_rex(0u, (unsigned)xmm, X86_CPU);
    emu_jit_emit8(0x0F);
    emu_jit_emit8(0x6F);
    modrm_cpu(xmm, disp);
}

void x86_movdqu_st_cpu(uint32_t disp, int xmm)
{
    emu_jit_emit8(0xF3);
    emit_rex(0u, (unsigned)xmm, X86_CPU);
    emu_jit_emit8(0x0F);
    emu_jit_emit8(0x7F);
    modrm_cpu(xmm, disp);
}

void x86_movdqu_ld_reg(int xmm, int base)
{
    emu_jit_emit8(0xF3);
    emit_rex(0u, (unsigned)xmm, (unsigned)base);
    emu_jit_emit8(0x0F);
    emu_jit_emit8(0x6F);
    emu_jit_emit8((uint8_t)((((unsigned)xmm & 7u) << 3) | ((unsigned)base & 7u)));
}

/* The SSE2 integer group, 66 0F op /r, xmm to xmm. */
void x86_sse_66(uint8_t op, int dst, int src)
{
    sse_rr(0x66u, op, (unsigned)dst, (unsigned)src);
}

/* A packed-single op, no prefix: addps 58, mulps 59, subps 5C, ... */
void x86_sse_ps(uint8_t op, int dst, int src)
{
    sse_rr(0u, op, (unsigned)dst, (unsigned)src);
}

/* cmpps dst, src, pred: 0F C2 /r ib. */
void x86_cmpps(int dst, int src, uint8_t pred)
{
    sse_rr(0u, 0xC2u, (unsigned)dst, (unsigned)src);
    emu_jit_emit8(pred);
}


/* movdqu [base + disp8], xmm: F3 0F 7F /r, mod 01; base not rsp or r12. */
void x86_movdqu_store(int base, uint8_t disp, int xmm)
{
    emu_jit_emit8(0xF3);
    emit_rex(0u, (unsigned)xmm, (unsigned)base);
    emu_jit_emit8(0x0F);
    emu_jit_emit8(0x7F);
    emu_jit_emit8((uint8_t)(0x40u | (((unsigned)xmm & 7u) << 3) |
                            ((unsigned)base & 7u)));
    emu_jit_emit8(disp);
}

/* The SSE2 shifts by an immediate: 66 0F 71/72/73 /ext ib. */
void x86_sse_shift_imm(uint8_t op2, unsigned ext, int xmm, uint8_t imm)
{
    sse_rr(0x66u, op2, ext, (unsigned)xmm);
    emu_jit_emit8(imm);
}

/* popcnt r64, r64: F3 REX.W 0F B8 /r, the destination in reg. */
void x86_popcnt64(int dst, int src)
{
    emu_jit_emit8(0xF3);
    emit_rex(1u, (unsigned)dst, (unsigned)src);
    emu_jit_emit8(0x0F);
    emu_jit_emit8(0xB8);
    modrm_rr(dst, src);
}

/* bsf r64, r64: REX.W 0F BC /r. ZF set, and dst undefined, for 0. */
void x86_bsf64(int dst, int src)
{
    emit_rex(1u, (unsigned)dst, (unsigned)src);
    emu_jit_emit8(0x0F);
    emu_jit_emit8(0xBC);
    modrm_rr(dst, src);
}

/* pmovmskb r32, xmm: 66 0F D7 /r, the gpr in reg. */
void x86_pmovmskb(int gpr, int xmm)
{
    sse_rr(0x66u, 0xD7u, (unsigned)gpr, (unsigned)xmm);
}

/* mov dword [rbx + disp], imm32: C7 /0 id. */
void x86_st_cpu_imm32(uint32_t disp, uint32_t imm)
{
    emu_jit_emit8(0xC7);
    modrm_cpu(0, disp);
    emu_jit_emit32(imm);
}

/* movzx r32, byte or word [rbx + disp]: 0F B6 / 0F B7 /r. */
void x86_movzx_cpu(int dst, uint32_t disp, bool word)
{
    emit_rex(0u, (unsigned)dst, X86_CPU);
    emu_jit_emit8(0x0F);
    emu_jit_emit8(word ? 0xB7 : 0xB6);
    modrm_cpu(dst, disp);
}

/* add r64, r64: REX.W 01 /r. */
void x86_add64_rr(int dst, int src)
{
    emit_rex(1u, (unsigned)src, (unsigned)dst);
    emu_jit_emit8(0x01);
    modrm_rr(src, dst);
}

/* sub r64, r64: REX.W 29 /r. */
void x86_sub64_rr(int dst, int src)
{
    emit_rex(1u, (unsigned)src, (unsigned)dst);
    emu_jit_emit8(0x29);
    modrm_rr(src, dst);
}

/* movq r64, xmm: 66 REX.W 0F 7E /r -- the xmm in reg, the gpr in rm. */
void x86_movq_from_xmm(int gpr, int xmm)
{
    emu_jit_emit8(0x66);
    emit_rex(1u, (unsigned)xmm, (unsigned)gpr);
    emu_jit_emit8(0x0F);
    emu_jit_emit8(0x7E);
    modrm_rr(xmm, gpr);
}

/* imul r32, r32, imm32: 69 /r id, the register by itself. */
void x86_imul_imm32(int r, uint32_t imm)
{
    emit_rex(0u, (unsigned)r, (unsigned)r);
    emu_jit_emit8(0x69);
    modrm_rr(r, r);
    emu_jit_emit32(imm);
}

/* imul dst, src: 0F AF /r, the low 32 bits of the product. */
void x86_imul_rr(int dst, int src)
{
    emit_rex(0u, (unsigned)dst, (unsigned)src);
    emu_jit_emit8(0x0F);
    emu_jit_emit8(0xAF);
    modrm_rr(dst, src);
}

/* shr r64, imm8: REX.W C1 /5 ib. */
void x86_shr64_imm(int r, uint8_t n)
{
    emit_rex(1u, 0u, (unsigned)r);
    emu_jit_emit8(0xC1);
    modrm_rr(5, r);
    emu_jit_emit8(n);
}

/* The scalar-single arithmetic group: F3 0F xx, xmm to xmm. */
void x86_ss_op(uint8_t op2, int dst, int src)
{
    sse_rr(0xF3u, op2, (unsigned)dst, (unsigned)src);
}

/* ucomiss: no prefix, and it sets ZF/PF/CF rather than a result. */
void x86_ucomiss(int a, int b)
{
    sse_rr(0u, 0x2Eu, (unsigned)a, (unsigned)b);
}

void x86_cvt_to_i(int gpr, int xmm, bool truncate)
{
    sse_rr(0xF3u, truncate ? 0x2Cu : 0x2Du, (unsigned)gpr, (unsigned)xmm);
}

void x86_cvt_from_i(int xmm, int gpr)
{
    sse_rr(0xF3u, 0x2Au, (unsigned)xmm, (unsigned)gpr);
}

/* stmxcsr / ldmxcsr [rsp + disp32] -- 0F AE /3 and /2. */
static void mxcsr_rsp(unsigned ext, uint32_t disp)
{
    emu_jit_emit8(0x0F);
    emu_jit_emit8(0xAE);
    emu_jit_emit8((uint8_t)(0x84u | (ext << 3)));
    emu_jit_emit8(0x24);
    emu_jit_emit32(disp);
}

void x86_stmxcsr(uint32_t disp)
{
    mxcsr_rsp(3u, disp);
}
void x86_ldmxcsr(uint32_t disp)
{
    mxcsr_rsp(2u, disp);
}

/* movzx r32, byte [base + index] -- the flag-map lookup. */
void x86_movzx8_idx(int dst, int base, int index)
{
    emit_rex(0u, (unsigned)dst, (unsigned)base);
    emu_jit_emit8(0x0F);
    emu_jit_emit8(0xB6);
    emu_jit_emit8((uint8_t)(((unsigned)dst & 7u) << 3 | 0x04u));
    emu_jit_emit8(
        (uint8_t)((((unsigned)index & 7u) << 3) | ((unsigned)base & 7u)));
}

/*
 * Indexed memory, for the inlined guest-RAM path.
 *
 * mod=00 with rm=100 selects a SIB byte, and a SIB with scale 0 is
 * simply base+index -- which is what a guest access becomes once the
 * offset from the window's base is in a register and the window's host
 * address is in another. No displacement, so the encoding is the same
 * length whatever the addresses are.
 *
 * REX carries the high bit of *both* registers. Leaving it out for a
 * register above 7 does not fail: the field wraps and the instruction
 * addresses a different register, which this backend has already been
 * caught by once with a hand-built ModRM.
 */
static void mem_idx(unsigned reg, unsigned base, unsigned index, bool op66,
                    bool two_byte, uint8_t op)
{
    if (op66) {
        emu_jit_emit8(0x66);
    }
    emit_rex(0u, reg, base);
    /*
     * The index's high bit lives in REX.X, which emit_rex does not
     * model. The callers here only ever use low registers for the
     * index, and this asserts that rather than assuming it.
     */
    if (two_byte) {
        emu_jit_emit8(0x0F);
    }
    emu_jit_emit8(op);
    emu_jit_emit8((uint8_t)(((reg & 7u) << 3) | 0x04u));
    emu_jit_emit8((uint8_t)(((index & 7u) << 3) | (base & 7u)));
}

bool x86_ld_idx(int dst, int base, int index, uint32_t size, bool sign)
{
    if (index >= 8) {
        return false; /* would need REX.X */
    }
    switch (size) {
    case 1u:
        mem_idx((unsigned)dst, (unsigned)base, (unsigned)index, false, true,
                sign ? 0xBEu : 0xB6u);
        return true;
    case 2u:
        mem_idx((unsigned)dst, (unsigned)base, (unsigned)index, false, true,
                sign ? 0xBFu : 0xB7u);
        return true;
    case 4u:
        mem_idx((unsigned)dst, (unsigned)base, (unsigned)index, false, false,
                0x8Bu);
        return true;
    default:
        return false;
    }
}

bool x86_st_idx(int src, int base, int index, uint32_t size)
{
    if (index >= 8) {
        return false;
    }
    switch (size) {
    case 1u:
        mem_idx((unsigned)src, (unsigned)base, (unsigned)index, false, false,
                0x88u);
        return true;
    case 2u:
        mem_idx((unsigned)src, (unsigned)base, (unsigned)index, true, false,
                0x89u);
        return true;
    case 4u:
        mem_idx((unsigned)src, (unsigned)base, (unsigned)index, false, false,
                0x89u);
        return true;
    default:
        return false;
    }
}

/*
 * mod=10 and a SIB byte with no index, whatever the base: rsp and r12
 * need one, and at mod=10 rbp and r13 are themselves.
 */
static void mem_disp(unsigned w, unsigned reg, unsigned base, uint32_t disp,
                     bool op66, bool two_byte, uint8_t op)
{
    if (op66) {
        emu_jit_emit8(0x66);
    }
    emit_rex(w, reg, base);
    if (two_byte) {
        emu_jit_emit8(0x0F);
    }
    emu_jit_emit8(op);
    emu_jit_emit8((uint8_t)(0x80u | ((reg & 7u) << 3) | 0x04u));
    emu_jit_emit8((uint8_t)(0x20u | (base & 7u)));
    emu_jit_emit32(disp);
}

void x86_ld_disp(int dst, int base, uint32_t disp, uint32_t size, bool sign)
{
    const bool narrow = size < 4u;
    const uint8_t op = (size == 1u)   ? (sign ? 0xBEu : 0xB6u)
                       : (size == 2u) ? (sign ? 0xBFu : 0xB7u)
                                      : 0x8Bu;

    mem_disp((size == 8u) ? 1u : 0u, (unsigned)dst, (unsigned)base, disp, false,
             narrow, op);
}

void x86_st_disp(int src, int base, uint32_t disp, uint32_t size)
{
    mem_disp((size == 8u) ? 1u : 0u, (unsigned)src, (unsigned)base, disp,
             size == 2u, false, (size == 1u) ? 0x88u : 0x89u);
}

/* mov r64, r64: REX.W 89 /r. */
void x86_mov64_rr(int dst, int src)
{
    emit_rex(1u, (unsigned)src, (unsigned)dst);
    emu_jit_emit8(0x89);
    modrm_rr(src, dst);
}

/* test r64, r64: REX.W 85 /r. */
void x86_test64_rr(int a, int b)
{
    emit_rex(1u, (unsigned)b, (unsigned)a);
    emu_jit_emit8(0x85);
    modrm_rr(b, a);
}

uint8_t *x86_jcc8(uint8_t cc)
{
    emu_jit_emit8((uint8_t)(0x70u | (cc & 0x0Fu))); /* 0F 8x -> 7x */
    uint8_t *const slot = emu_jit_here();
    emu_jit_emit8(0u);
    return slot;
}

uint8_t *x86_jmp8(void)
{
    emu_jit_emit8(0xEB);
    uint8_t *const slot = emu_jit_here();
    emu_jit_emit8(0u);
    return slot;
}

bool x86_patch_rel8(uint8_t *slot, const uint8_t *target)
{
    /* As x86_patch_rel32: past an overflowed end there is nothing to
     * patch, and the block is discarded anyway. */
    if (slot == NULL || emu_jit_overflowed()) {
        return true;
    }
    const ptrdiff_t rel = target - (slot + 1);

    if (rel < -128 || rel > 127) {
        return false;
    }
    *slot = (uint8_t)(int8_t)rel;
    return true;
}

void x86_test8_imm(int reg, uint8_t imm)
{
    /*
     * Without a REX, byte registers 4-7 are ah, ch, dh and bh: `test sil`
     * written without one tests dh. So the prefix is emitted for them
     * even when it carries no bits.
     */
    if (reg >= 4) {
        emu_jit_emit8((uint8_t)(0x40u | (((unsigned)reg >> 3) & 1u)));
    }
    emu_jit_emit8(0xF6); /* test r/m8, imm8 */
    modrm_rr(0, reg);
    emu_jit_emit8(imm);
}

void x86_cmp8_cpu_imm(uint32_t disp, uint8_t imm)
{
    emu_jit_emit8(0x80); /* cmp r/m8, imm8 */
    modrm_cpu(7, disp);
    emu_jit_emit8(imm);
}

/* ModRM and SIB for [rbx + idx + disp32]: mod=10, rm=100, scale 1. */
static void modrm_cpu_idx(unsigned reg, unsigned idx, uint32_t disp)
{
    emu_jit_emit8((uint8_t)(0x84u | ((reg & 7u) << 3)));
    emu_jit_emit8((uint8_t)(((idx & 7u) << 3) | (X86_CPU & 7u)));
    emu_jit_emit32(disp);
}

void x86_cmp_cpu_idx(int reg, int idx, uint32_t disp)
{
    emit_rex(0u, (unsigned)reg, X86_CPU);
    emu_jit_emit8(0x3B); /* cmp r32, r/m32 */
    modrm_cpu_idx((unsigned)reg, (unsigned)idx, disp);
}

void x86_ld64_cpu_idx(int dst, int idx, uint32_t disp)
{
    emit_rex(1u, (unsigned)dst, X86_CPU);
    emu_jit_emit8(0x8B); /* mov r64, r/m64 */
    modrm_cpu_idx((unsigned)dst, (unsigned)idx, disp);
}

void x86_prologue(uint32_t nsaved)
{
    emu_jit_emit8(0x53); /* push rbx     */
    emu_jit_emit8(0x55); /* push rbp     */
    emu_jit_emit8(0x48);
    emu_jit_emit8(0x83);
    emu_jit_emit8(0xEC);
    emu_jit_emit8(0x08); /* sub rsp, 8   */
    emu_jit_emit8(0x48);
    emu_jit_emit8(0x89);
    emu_jit_emit8(0xFB); /* mov rbx, rdi */
    emu_jit_emit8(0x31);
    emu_jit_emit8(0xED); /* xor ebp, ebp */

    for (uint32_t i = 0; i < nsaved && i < X86_ALLOC_REGS; i++) {
        x86_push(x86_alloc_regs[i]);
    }
}

void x86_epilogue(uint32_t nsaved)
{
    for (uint32_t i = (nsaved < X86_ALLOC_REGS) ? nsaved : X86_ALLOC_REGS;
         i-- > 0;) {
        x86_pop(x86_alloc_regs[i]);
    }
    emu_jit_emit8(0x89);
    emu_jit_emit8(0xE8); /* mov eax, ebp */
    emu_jit_emit8(0x48);
    emu_jit_emit8(0x83);
    emu_jit_emit8(0xC4);
    emu_jit_emit8(0x08); /* add rsp, 8   */
    emu_jit_emit8(0x5D); /* pop rbp      */
    emu_jit_emit8(0x5B); /* pop rbx      */
    emu_jit_emit8(0xC3); /* ret          */
}

void x86_cmp_imm32(int reg, uint32_t imm)
{
    if (reg >= 8) {
        emu_jit_emit8(0x41); /* REX.B */
    }
    emu_jit_emit8(0x81);
    emu_jit_emit8((uint8_t)(0xF8u | ((uint32_t)reg & 7u))); /* /7 = cmp */
    emu_jit_emit32(imm);
}

void x86_count_one(void)
{
    x86_add_imm8(X86_CNT, 1);
}

#endif /* __x86_64__ */
