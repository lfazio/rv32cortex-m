/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fp-words.S - every word there is of OP-FP and of the four fused
 * multiply-adds, by their function fields: which are instructions, and what
 * those do to the flags and to the register they write.
 *
 * probe-march: rv32imafd_zfhmin_zicsr_zifencei
 * probe-models: spike
 * probe-spike-isa: rv32imafd_zfhmin_zicsr_zifencei
 * probe-max-insn: 4000000
 * probe-regs: s1 s2 s3 s4 s5 s6 s7 s8 s9 a1
 *
 * A suite of instructions has none of the words that are not. 272 of these
 * ran, until 2026-12-30: FSQRT.S whatever its rs2, and with a rounding mode
 * that is reserved the square roots, FMADD.S and its three, and most of the
 * conversions. Sail gives the same ten registers, in 65 seconds: it is asked
 * with `sail spike` in the line above.
 *
 *   s1-s4  OP-FP's funct7 0-31, 32-63, 64-95 and 96-127, each with the eight
 *          rm and the 32 of rs2, with x10 or f10 for rs1 and 28 for rd: the
 *          words that trapped, and of the others fflags, x28 and f28
 *   s5     how many of them trapped
 *   s6     FMADD, FMSUB, FNMSUB and FNMADD in the four formats and eight rm
 *   s7     how many of those trapped
 *   s8     both again with frm 5, which is reserved, for rm 7 alone
 *   s9     how many trapped there
 *   a1     set once all of it is done
 */
    .option norvc
    .section .text.init
    .globl rvtest_entry_point
rvtest_entry_point:
    la   t0, mtrap
    csrw mtvec, t0
    li   t0, (3 << 13)          /* mstatus.FS Dirty */
    csrs mstatus, t0
    /* x and f registers that are a rs2: each its own, some boxed singles */
    la   t0, values
    .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    fld  f\n, ((\n & 7) * 8)(t0)
    .endr
    li   s1, 0
    li   s2, 0
    li   s3, 0
    li   s4, 0
    li   s5, 0
    li   s6, 0
    li   s7, 0
    li   s8, 0
    li   s9, 0
    li   a1, 0
    la   s10, stub
    la   s11, values

/* acc = (rotl(acc, 5) ^ x) * an odd constant: not linear over XOR. */
.macro MIX acc, x
    slli t3, \acc, 5
    srli \acc, \acc, 27
    or   \acc, \acc, t3
    xor  \acc, \acc, \x
    li   t3, 0x9E3779B1
    mul  \acc, \acc, t3
.endm

/* The word in a2 run, and what it did into acc; a trap into count too. */
.macro ONE acc, count
    sw   a2, 0(s10)
    fence.i
    fld  f10, 0(s11)
    fld  f28, 8(s11)
    li   x10, 0x4B000001
    li   x28, 0x1234
    li   a7, 0                  /* set to 1 by the handler */
    csrwi fflags, 0
    jalr s0, s10, 0
    mv   a6, x28
    add  \count, \count, a7
    MIX  \acc, a7
    MIX  \acc, a6
    csrr t4, fflags
    MIX  \acc, t4
    fsd  f28, 64(s11)
    lw   t4, 64(s11)
    MIX  \acc, t4
    lw   t4, 68(s11)
    MIX  \acc, t4
.endm

/* OP-FP: a3 counts rs2, rm and funct7 from the lowest up, to a4. */
.macro OPFP acc, from
    li   a3, (\from * 256)
    li   a4, ((\from + 32) * 256)
1:  andi t0, a3, 31
    slli a2, t0, 20             /* rs2 */
    srli t0, a3, 5
    andi t0, t0, 7
    slli t0, t0, 12             /* rm */
    or   a2, a2, t0
    srli t0, a3, 8
    slli t0, t0, 25             /* funct7 */
    or   a2, a2, t0
    li   t0, (10 << 15) | (28 << 7) | 0x53
    or   a2, a2, t0
    ONE  \acc, s5
    addi a3, a3, 1
    blt  a3, a4, 1b
.endm

    OPFP s1, 0
    OPFP s2, 32
    OPFP s3, 64
    OPFP s4, 96

/* The fused: a3's low 3 bits rm, 2 the format, 2 which. */
    li   a3, 0
2:  andi t0, a3, 7
    slli a2, t0, 12
    srli t0, a3, 3
    andi t0, t0, 3
    slli t0, t0, 25
    or   a2, a2, t0
    srli t0, a3, 5
    slli t0, t0, 2
    or   a2, a2, t0
    li   t0, (13 << 27) | (11 << 20) | (10 << 15) | (28 << 7) | 0x43
    or   a2, a2, t0
    ONE  s6, s7
    addi a3, a3, 1
    li   t0, 128
    blt  a3, t0, 2b

/* rm 7 with frm 5: every OP-FP word whose rm is 7, and the fused */
    csrwi frm, 5
    li   a3, 0
3:  andi t0, a3, 31
    slli a2, t0, 20
    srli t0, a3, 5
    slli t0, t0, 25
    or   a2, a2, t0
    li   t0, (10 << 15) | (7 << 12) | (28 << 7) | 0x53
    or   a2, a2, t0
    ONE  s8, s9
    addi a3, a3, 1
    li   t0, 4096
    blt  a3, t0, 3b
    li   a3, 0
4:  andi t0, a3, 3
    slli a2, t0, 25
    srli t0, a3, 2
    slli t0, t0, 2
    or   a2, a2, t0
    li   t0, (13 << 27) | (11 << 20) | (10 << 15) | (7 << 12) | (28 << 7) | 0x43
    or   a2, a2, t0
    ONE  s8, s9
    addi a3, a3, 1
    li   t0, 16
    blt  a3, t0, 4b

    li   a1, 1
    la   t0, tohost
    li   t1, 1
    sw   t1, 0(t0)
5:  j    5b

    .align 2
mtrap:
    li   a7, 1
    csrr t5, mcause
    addi t5, t5, -2             /* an illegal instruction, or it shows */
    add  a7, a7, t5
    csrr t5, mepc
    addi t5, t5, 4
    csrw mepc, t5
    mret

    .data
    .align 6
    .globl tohost
tohost: .quad 0
    .globl fromhost
fromhost: .quad 0
    .align 3
values:
    .dword 0x3ff8000000000000   /* 1.5 */
    .dword 0xffffffff40490fdb   /* a boxed single, pi */
    .dword 0xc1e0000000200000   /* below the least 32-bit integer */
    .dword 0x7ff0000000000001   /* a signalling NaN */
    .dword 0xffffffff7f800000   /* a boxed infinity */
    .dword 0x0000000000000001   /* the least subnormal */
    .dword 0xffffffff80000000   /* a boxed minus zero */
    .dword 0x4028b0a3d70a3d71
    .dword 0
    .align 4
stub:
    .word 0
    jalr zero, s0, 0
