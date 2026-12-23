/* SPDX-License-Identifier: Apache-2.0 */
/*
 * vec-overlap.S - a mask and a group of wider elements over one
 * another, against Spike (rv_vec.c): what is reserved is refused.
 *
 * probe-march: rv32imac_zicsr_zve32x
 * probe-models: spike
 * probe-spike-isa: rv32imac_zicsr_zve32x_zvl128b
 * probe-regs: s1 s3 s4 a1
 *
 * viota.m's vd may not take vs2 in at all. A compare's mask may be the
 * first register of a source group and not another. The interpreter
 * refused viota.m only where vd was vs2 itself, and no compare.
 *
 *   s1  a bit a case, in order: 1 where it trapped
 *   s3  mcause and the instruction of each trap, mixed
 *   s4  vd's group after every case, mixed
 *   a1  set once every case has run
 */
    .option norvc
    .section .text.init
    .globl rvtest_entry_point
rvtest_entry_point:
    la   t0, mtrap
    csrw mtvec, t0
    li   t0, (1 << 9)           /* mstatus.VS Initial: Spike resets it Off */
    csrs mstatus, t0
    li   s0, 1                  /* the case's bit */
    li   s1, 0
    li   s3, 0
    li   s4, 0
    li   a1, 0

/* acc = (rotl(acc, 5) ^ x) * an odd constant: not linear over XOR. */
.macro MIX acc, x
    slli t3, \acc, 5
    srli \acc, \acc, 27
    or   \acc, \acc, t3
    xor  \acc, \acc, \x
    li   t3, 0x9E3779B1
    mul  \acc, \acc, t3
.endm

/* v0 to v31 = bytes of a pattern; then the case, and all of it folded. */
.macro CASE vt, insn:vararg
    la   t0, pattern
    vsetvli t1, zero, e8, m8, ta, ma
    vle8.v v0, (t0)
    vle8.v v8, (t0)
    vle8.v v16, (t0)
    vle8.v v24, (t0)
    vsetvli t1, zero, \vt, tu, mu
    \insn
    slli s0, s0, 1
    la   t0, out
    vs8r.v v8, (t0)
    addi t0, t0, 128
    vs8r.v v16, (t0)
    addi t0, t0, 128
    vs8r.v v24, (t0)
    la   t5, out
    li   t6, 96
1:  lw   t4, 0(t5)
    MIX  s4, t4
    addi t5, t5, 4
    addi t6, t6, -1
    bnez t6, 1b
.endm

    CASE "e8, m4", viota.m v8, v7
    CASE "e8, m4", viota.m v8, v8           /* refused: 1 to 4 */
    CASE "e8, m4", viota.m v8, v9
    CASE "e8, m4", viota.m v8, v10
    CASE "e8, m4", viota.m v8, v11
    CASE "e8, m4", viota.m v8, v12
    CASE "e16, m2", viota.m v8, v9, v0.t    /* refused */
    CASE "e16, m2", viota.m v8, v0, v0.t
    CASE "e32, m1", viota.m v8, v9
    CASE "e8, mf2", viota.m v9, v9          /* refused */
    CASE "e8, m4", vmseq.vv v8, v8, v16
    CASE "e8, m4", vmseq.vv v9, v8, v16     /* refused */
    CASE "e8, m4", vmsltu.vv v16, v8, v16
    CASE "e8, m4", vmsltu.vv v19, v8, v16   /* refused */
    CASE "e8, m2", vmsgt.vx v9, v8, s0      /* refused */
    CASE "e8, m2", vmsgt.vx v10, v8, s0

    li   a1, 1
done:
    la   t0, tohost
    li   t1, 1
1:  sw   t1, 0(t0)
    j    1b

/* The case's bit, the cause and the word; then past the instruction. */
    .balign 4
mtrap:
    or   s1, s1, s0
    csrr t0, mcause
    MIX  s3, t0
    csrr t1, mepc
    lw   t0, 0(t1)
    MIX  s3, t0
    addi t1, t1, 4
    csrw mepc, t1
    mret

    .section .data
    .align 6
    .globl tohost
tohost: .quad 0
    .globl fromhost
fromhost: .quad 0
    .align 4
pattern:
    .set i, 0
    .rept 128
    .byte (i * 37 + 11) & 0xFF
    .set i, i + 1
    .endr
    .balign 16
out:
    .space 384
